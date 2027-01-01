#! /usr/bin/env python3
"""行幅の要約と計数の実装を，手で転記した SMT のモデルと有限のテストで検査する
実装の定義は毎回ソースから切り出し，モデルに控えた定義と違えばモデルの見直しを求めて失敗する
使方：`python3 tools/verify_line_width_model.py`（`z3` と C++23 の `c++` を使う）
"""

from cpp_lex import cpp_code, cpp_source, logical_tokens
from verify_design_invariants import closing_delimiter

import hashlib
import re
import shutil
import subprocess
import sys

from pathlib import Path
from tempfile import TemporaryDirectory
from typing import Callable

ROOT: Path = Path(__file__).resolve().parent.parent

# モデル毎の，問合せの順の期待する判定（`sat` は例の存在，`unsat` は反例の不在）
VERDICTS: dict[str, tuple[str, ...]] = {
	"line-width-join.smt2": ("sat", "unsat", "unsat", "unsat", "unsat", "sat"),
	"line-width-measure.smt2": ("sat", "unsat", "unsat", "unsat", "unsat", "unsat")
}

# 有限のテストの出力と，其の命題
FINITE_TESTS: dict[str, str] = {
	"joins 166375": "幅０~４の要約の３つ組 166,375 件で，Join は結合の順に依らず，各行の文字数を並べて求めた幅と一致する",
	"scalars 1112064": "全ての Unicode スカラー値 1,112,064 件で，MeasureLines の幅は一般カテゴリー Cc の文字だけが０である",
	"overflow 4294967294 4294967295": "幅の和が 32 ビットを超えると，Join の Max が結合の順で 4294967294 と 4294967295 に分かれる"
}

# 検査が確かめて居ない前提
ASSUMPTIONS: tuple[str, ...] = (
	"モデルの式が実装の定義と同じ意味を持つ（照合は定義の字だけを比べる）",
	"Fits が受け取る左右の文脈と中央の要約が，実際の行の幅に等しい",
	"製品が受理する入力で，幅の和が 32 ビットに収まる",
	"MeasureLines の入力が正しい UTF-8 であり，１文字毎の処理から，ループの後の確定を含む全体の幅が従う",
	"Z3 とコンパイラーの結果が正しい"
)

# モデルが控える定義の行（ファイル，名前，SHA-256）
BINDING: re.Pattern[str] = re.compile(r"^; (src/\S+) (\w+) ([0-9a-f]{64})$", re.M)
# 定義の前の境界（文の終わり，波括弧，アクセスの節見出，ディレクティブの行）
EDGE: re.Pattern[str] = re.compile(r"[;{}]|\b(?:public|private|protected)\s*:|^[ \t]*#.*$", re.M)
# モデルの問合せの命題
QUESTION: re.Pattern[str] = re.compile(r"^\(echo \"([^\"]*)\"\)$", re.M)

def cpp_definition(text: str, name: str) -> str:
	"""C++ の原文から，名前と括弧の対で唯１つの構造体又は関数の定義を切り出す
	原文の文字数 L に対して最悪 O(L²)
	引数：
		text: C++ の原文
		name: 構造体又は関数の名前
	戻値：
		定義の見出から本体の閉じ迄の，行連結後の原文
	送出例外：
		RuntimeError: 定義が無いか，複数在る場合
		ValueError: 括弧の対応を確認出来ない場合
	"""
	# 非コード領域を伏せたコードと，定義の前の境界の準備
	source: str = cpp_source(text, can_splice_after_spaces=True).text
	code: str = cpp_code(text)
	found: list[str] = []
	for match in re.finditer(rf"\bstruct\s+{name}\b[^;{{()]*\{{|\b{name}\s*\(", code):
		opening: int = match.end() - 1
		if code[opening] == "(":
			# 仮引数の後に本体が無い呼出と宣言は定義でない
			if not (head := re.compile(r"[\w\s]*\{").match(code, closing_delimiter(code, opening, "(", ")") + 1)):
				continue
			opening = head.end() - 1
		start: int = max((edge.end() for edge in EDGE.finditer(code, 0, match.start())), default=0)
		found.append(source[start:closing_delimiter(code, opening, "{", "}") + 1])
	if len(found) != 1:
		raise RuntimeError(f"expected exactly one definition of {name}, found {len(found)}")
	# 唯１つの定義の返戻
	return found[0]

def verify_bindings(model: str, sources: dict[str, str]) -> dict[str, str]:
	"""モデルに控えた定義と，今の実装の定義を照合する
	控えた定義の数 D と原文の文字数 L に対して最悪 O(D L²)
	引数：
		model: モデルの全文
		sources: 実装のファイルのパスと原文
	戻値：
		定義の名前と，切り出した定義
	送出例外：
		RuntimeError: 控えた定義が無いか，今の定義が控えと違う場合
		ValueError: 括弧の対応を確認出来ない場合
	"""
	# コメントと空白を除いたトークンの列の照合
	definitions: dict[str, str] = {}
	for path, name, expected in BINDING.findall(model):
		definitions[name] = cpp_definition(sources[path], name)
		tokens: list[str] = [token.text for token in logical_tokens(definitions[name]) if token.kind not in ("comment", "space")]
		if (actual := hashlib.sha256("\n".join(tokens).encode()).hexdigest()) != expected:
			raise RuntimeError(f"{path}: {name} differs from the definition the model was written for; review the model ({actual})")
	if not definitions:
		raise RuntimeError("the model names no definition")
	# 照合した定義の返戻
	return definitions

def find_tool(name: str, requirement: str, path: str|None = None) -> str:
	"""検査に要る実行ファイルを探す
	引数：
		name: 実行ファイルの名前
		requirement: 無い場合に示す，要る物
		path: 探すディレクトリーの列，既定の `None` は環境変数 `PATH`
	戻値：
		実行ファイルのパス
	送出例外：
		RuntimeError: 実行ファイルが無い場合
	"""
	# 実行ファイルの探索
	if not (tool := shutil.which(name, path=path)):
		raise RuntimeError(f"{name} was not found on PATH; {requirement}")
	# 実行ファイルのパスの返戻
	return tool

def read_verdicts(model: str, output: str) -> dict[str, str]:
	"""Z3 の出力を，モデルの命題と判定の組として読む
	モデルと出力の文字数 L に対して O(L)
	引数：
		model: モデルの全文
		output: Z3 の標準出力
	戻値：
		問合せの順の命題と判定
	送出例外：
		RuntimeError: 問合せが無いか，命題と `sat`・`unsat` の組以外の出力が在る場合
	"""
	# 命題と判定の交互の並びの照合
	questions: list[str] = QUESTION.findall(model)
	lines: list[str] = output.splitlines()
	if not questions or lines[::2] != questions or len(lines) != 2 * len(questions) or set(lines[1::2]) - {"sat", "unsat"}:
		raise RuntimeError(f"Z3 did not answer every question with sat or unsat: {output!r}")
	# 命題毎の判定の返戻
	return dict(zip(questions, lines[1::2]))

def verdicts_of(z3: str, model: str) -> dict[str, str]:
	"""モデルを Z3 で判定する
	引数：
		z3: Z3 の実行ファイル
		model: モデルの全文
	戻値：
		問合せの順の命題と判定
	送出例外：
		OSError: Z3 を起動出来ない場合
		RuntimeError: 判定の揃わない場合
		subprocess.TimeoutExpired: Z3 が６０秒以内に終了しない場合
	"""
	# Z3 の実行と判定の返戻
	return read_verdicts(
		model,
		subprocess.run([z3, "-in", "-smt2"], input=model, capture_output=True, encoding="UTF-8", timeout=60).stdout
	)

def verify_finite_tests(definitions: list[str]) -> None:
	"""切り出した定義と実装のファイルで有限のテストを構築し，全件の実行を確かめる
	引数：
		definitions: 行幅の要約の定義の列
	送出例外：
		OSError: 一時ファイルの操作又はコンパイラーの起動が失敗する場合
		RuntimeError: コンパイラーが無いか，テストの結果又は件数が期待と違う場合
		subprocess.SubprocessError: 構築又は実行が失敗するか，時間切に為る場合
	"""
	# 切り出した定義のヘッダーと実行ファイルの構築
	compiler: str = find_tool("c++", "a C++23 compiler is required")
	with TemporaryDirectory(prefix="shavefmt-line-width-") as directory:
		binary: Path = Path(directory) / "verify_line_width_model"
		header: str = "#pragma once\n\n#include <algorithm>\n#include <cstdint>\n\n" + "".join(text + ";\n" for text in definitions)
		(Path(directory) / "LineWidthDefinitions.hpp").write_text(header, encoding="UTF-8")
		command: list[str] = [compiler, "-std=c++23", "-O2", "-I", str(ROOT / "src"), "-I", directory]
		for path in "tools/VerifyLineWidthModel.cpp", "src/Util/TextMetrics.cpp":
			command.append(str(ROOT / path))
		subprocess.run([*command, "-o", str(binary)], check=True, timeout=120)
		output: str = subprocess.run([str(binary)], check=True, stdout=subprocess.PIPE, text=True, timeout=60).stdout
	if output.splitlines() != list(FINITE_TESTS):
		raise RuntimeError(f"the finite tests did not cover the expected cases: {output!r}")
	# 終了
	return

def is_rejected(reason: str, check: Callable[..., object], *args: object) -> bool:
	"""検査が指定した理由で失敗するかを確かめる
	引数：
		reason: 失敗の文に必須のテキスト
		check: 検査の関数
		args: 検査の引数
	戻値：
		指定した理由で失敗すれば真
	"""
	# 検査の失敗の理由の照合
	try:
		check(*args)
	except RuntimeError as e:
		# 理由の一致の返戻
		return reason in str(e)
	# 失敗しなかった事の返戻
	return False

def binding_self_check(models: dict[str, str], sources: dict[str, str]) -> list[str]:
	"""実装だけを変えた時に，照合が変えた定義を示して失敗する事を確かめる
	変異の数 M・控えた定義の数 D・原文の文字数 L に対して最悪 O(M D L²)
	引数：
		models: モデルのファイル名と全文
		sources: 実装のファイルのパスと原文
	戻値：
		検出出来なかった変異の一覧
	"""
	# 定義毎の実装の変異の照合
	found: list[str] = []
	join, measure = VERDICTS
	breaker: str = "src/Core/LineBreaker.cpp"
	metrics: str = "src/Util/TextMetrics.cpp"
	for model, path, name, old, new in (
		(join, breaker, "WidthSummary", "uint32_t Max", "uint16_t Max"),
		(join, breaker, "Join", "Left.Tail + Right.Head", "Left.Head + Right.Head"),
		(join, breaker, "Line", "{Width, Width, Width,", "{Width, Width, 0,"),
		(join, breaker, "Edge", "Tail, 0, true", "Tail, Tail, true"),
		(join, breaker, "Fits", "return Whole.Max <= MaxChars", "return Whole.Max < MaxChars"),
		(measure, "src/Util/TextMetrics.hpp", "LineSummary", "uint32_t Max", "uint16_t Max"),
		(measure, metrics, "MeasureLines", "Byte < 0XA0", "Byte < 0X9F")
	):
		definition: str = cpp_definition(sources[path], name)
		mutated: str = sources[path].replace(definition, definition.replace(old, new))
		if definition.count(old) != 1 or sources[path].count(definition) != 1:
			found.append(f"{name}: {old} is not unique")
		elif not is_rejected(f"{path}: {name} differs", verify_bindings, models[model], {**sources, path: mutated}):
			found.append(f"{name}: {old} -> {new}")
	# コメントと空白だけの変更は，モデルの見直しを求めない
	verify_bindings(models[join], {breaker: sources[breaker].replace("\t", "  ").replace("{\n", "{ // 注記\n")})
	# 検出出来なかった変異の返戻
	return found

def model_self_check(z3: str, models: dict[str, str]) -> list[str]:
	"""モデルだけを変えた時に，変えた式を問う判定が期待と違う事を確かめる
	引数：
		z3: Z3 の実行ファイル
		models: モデルのファイル名と全文
	戻値：
		検出出来なかった変異の一覧
	送出例外：
		OSError: Z3 を起動出来ない場合
		RuntimeError: 判定の揃わない場合
		subprocess.TimeoutExpired: Z3 が６０秒以内に終了しない場合
	"""
	# 問合せ毎のモデルの変異の照合
	found: list[str] = []
	join, measure = VERDICTS
	for name, idx, old, new in (
		(join, 0, "Int 4294967296", "Int 1"),
		(join, 1, "(mk w w w false false)", "(mk w 0 w false false)"),
		(join, 2, "(mk (add32 (h x) (ite (nl x) 0 (h y)))", "(mk (add32 (h x) 0)"),
		(join, 3, "(imax (imax (m x) (m y))", "(imax (m x)"),
		(join, 4, "(+ (t b) r)", "(t b)"),
		(join, 5, "(- s lim)", "s"),
		(measure, 0, "(<= cp4 1114111)", "(<= cp4 65535)"),
		(measure, 1, "(st 0 0 false 0 false)", "(st 1 0 false 0 false)"),
		(measure, 2, "(> b 31)", "(> b 30)"),
		(measure, 4, "(> b 191)", "(> b 224)"),
		(measure, 5, "(> b 191)", "(and (> b 191) (< b 240))")
	):
		if models[name].count(old) != 1:
			found.append(f"{name}: {old} is not unique")
		elif tuple(verdicts_of(z3, models[name].replace(old, new)).values())[idx] == VERDICTS[name][idx]:
			found.append(f"{name}: {old} -> {new}")
	# C2 の後の継続バイトの上端は，２バイトの文字の判定だけを変える
	broken: str = models[measure].replace("(< b 160)", "(< b 159)")
	if tuple(verdicts_of(z3, broken).values()) != ("sat", "unsat", "unsat", "sat", "unsat", "unsat"):
		found.append(f"{measure}: the C1 upper bound changed another verdict")
	# 検出出来なかった変異の返戻
	return found

def answer_self_check() -> list[str]:
	"""Z3 の無い環境と，揃わない判定を失敗と扱う事を確かめる
	戻値：
		成功と誤認したケースの一覧
	"""
	# 実行ファイルの欠落と，正常な組と違う出力の照合
	found: list[str] = []
	if not is_rejected("install z3-solver", find_tool, "z3", "install z3-solver", ""):
		found.append("missing z3")
	model: str = "(echo \"A\")\n(check-sat)\n(echo \"B\")\n(check-sat)\n"
	if read_verdicts(model, "A\nsat\nB\nunsat\n") != {"A": "sat", "B": "unsat"}:
		found.append("complete answers")
	for questions, output in (
		(model, "A\nsat\nB\nunknown\n"),
		(model, "A\nsat\nB\n"),
		(model, "A\nsat\n(error \"line 1\")\nunsat\n"),
		(model, ""),
		("", "")
	):
		if not is_rejected("did not answer", read_verdicts, questions, output):
			found.append(repr(output))
	# 誤認したケースの返戻
	return found

def main() -> int:
	"""定義の照合・モデルの判定・有限のテスト・自己テストを順に実行する
	戻値：
		全ての検査が通れば０，自己テストが失敗すれば１
	送出例外：
		OSError: ファイルの読取又は子プロセスの起動が失敗する場合
		RuntimeError: 検査が失敗するか，要る実行ファイルが無い場合
		subprocess.SubprocessError: 有限のテストの構築又は子プロセスの実行が失敗する場合
		ValueError: 実装の括弧の対応を確認出来ない場合
	"""
	# モデルと実装の原文の読取
	z3: str = find_tool("z3", "install z3-solver 4.13.3.0 with pip")
	models: dict[str, str] = {name: (ROOT / "tools" / name).read_text(encoding="UTF-8") for name in VERDICTS}
	sources: dict[str, str] = {
		path: (ROOT / path).read_text(encoding="UTF-8") for model in models.values() for path, _, _ in BINDING.findall(model)
	}
	definitions: dict[str, str] = {}
	for model in models.values():
		definitions.update(verify_bindings(model, sources))
	verdicts: dict[str, str] = {}
	for name, model in models.items():
		answers: dict[str, str] = verdicts_of(z3, model)
		if (actual := tuple(answers.values())) != VERDICTS[name]:
			raise RuntimeError(f"{name}: expected {' '.join(VERDICTS[name])}, got {' '.join(actual)}")
		verdicts.update(answers)
	verify_finite_tests([definitions[name] for name in ("WidthSummary", "Join", "Line", "Edge")])
	if failures := [*binding_self_check(models, sources), *model_self_check(z3, models), *answer_self_check()]:
		for failure in failures:
			print(f"FAIL line width model self-check: {failure}", file=sys.stderr)
		# 自己テストの失敗の返戻
		return 1
	for label, claims in ("model", verdicts), ("finite test", FINITE_TESTS.values()), ("not verified", ASSUMPTIONS):
		for claim in claims:
			print(f"{label}: {claim}")
	# 全ての検査の成功の返戻
	return 0

if __name__ == "__main__":
	sys.exit(main())
