#! /usr/bin/env python3
# 基準出力の構文検査
# 入力が処理系の構文検査を通る物に限り，期待出力も通る事を確かめる
# 基準出力の比較は tree-sitter の構文木に依る為，パーサーの読違で壊れた出力（Ruby の `p(not -x)` 等）を期待値として固定し得る
# 処理系の無い言語 (Java / C# / Rust) と HTML は対象外とし，手元に無い処理系の言語は飛ばす
# Kotlin は処理系が有っても対象外とする：`kotlinc` に構文だけを見る選択肢が無く，未定義の名前等の意味のエラーと区別出来ない
# （区別には出力の文面で濾す事に為るが，文面はバージョンで変わり，濾せなく為った時にエラーが無いと読めて検査が黙って効かなく為る）
# 使方：`python3 tools/verify_golden_syntax.py [言語 ...]`
# 言語を指定すると其の言語だけを検査する
from __future__ import annotations

from golden_settings import read_settings

import json
import os
import shutil
import subprocess
import sys
import tempfile
import concurrent.futures

from pathlib import Path

# 検査のパスと実行設定
ROOT: Path = Path(__file__).resolve().parent.parent
GOLDEN: Path = ROOT / "test_data/golden"
# 同時に走らせる処理系の数（`tools/golden_test.sh` と同じ `SHAVEFMT_JOBS`，既定・上限は２）
JOBS: int = min(max(int(os.environ.get("SHAVEFMT_JOBS", "2")), 1), 2)
BATCH: int = 100 # 処理系の１度の起動へ渡すファイル数の上限
# 言語毎の処理系の起動（`{}` は検査するファイル）
# 拡張子は処理系が言語を決める為に付ける
# 言語のバージョンは最新の規格の指定（整形仕様 3.2, `c2x`, `c++2b` は CI の処理系も受ける C23, C++23 の綴り）
C_CHECK: list[str] = ["clang", "-fsyntax-only", "-x", "c", "-std=c2x", "{}"]
CPP_CHECK: list[str] = ["clang", "-fsyntax-only", "-x", "c++", "-std=c++2b", "{}"]

# 言語毎のテストケースの拡張子と構文の照合に使う処理系
COMMANDS: dict[str, tuple[str, list[list[str]]]] = {
	"c": (".c", [C_CHECK]),
	"cpp": (".cpp", [CPP_CHECK]),
	"h": (".h", [CPP_CHECK]),
	"go": (".go", [["gofmt", "-e", "{}"]]),
	"swift": (".swift", [["swiftc", "-frontend", "-parse", "-enable-bare-slash-regex", "{}"]]),
	"php": (".php", [["php", "-l", "{}"]]),
	"ruby": (".rb", [["ruby", "-c", "{}"], ["ruby", "--parser=parse.y", "-c", "{}"]]),
	"css": (".css", [["sass", "--no-source-map", "{}"]]),
	"scss": (".scss", [["sass", "--no-source-map", "{}"]])
}

# 構文エラーの無いファイルのパスを出力する Ruby の処理
RUBY_RUNNER: str = """
ARGV.each do |path|
	RubyVM::InstructionSequence.compile_file(path)
	puts path
rescue SyntaxError
end
"""

# TypeScript のパーサーで読む言語と其の種別（JSX を持てる JavaScript は JSX として読む）
SCRIPT_KINDS: dict[str, str] = {"javascript": "JSX", "javascriptreact": "JSX", "typescript": "TS", "typescriptreact": "TSX"}

# テストケース毎の TypeScript の構文診断を返す子プロセス
# TypeScript は古典スクリプトの名前の `await` を演算子と読む為，JavaScript は Node.js の処理系が受理する物にも診断を返さない
RUNNER: str = r"""
const ts = require(process.argv[1]);
const vm = require("node:vm");
const cases = JSON.parse(require("node:fs").readFileSync(0, "UTF-8"));
const results = cases.map(
	([name, kind, source]) => {
		const tree = ts.createSourceFile(name, source, ts.ScriptTarget.Latest, true, ts.ScriptKind[kind]);
		if(tree.parseDiagnostics.length && kind === "JSX") {
			try {
				new vm.Script(source);
				// 古典スクリプトとして受理された事の返戻
				return [];
			} catch(Exception) {
				if(!(Exception instanceof SyntaxError)) throw Exception;
			}
		}
		// 構文診断の返戻
		return tree.parseDiagnostics.map(d => ts.flattenDiagnosticMessageText(d.messageText, " "));
	}
);
console.log(JSON.stringify(results));
"""

def cases(lang: str) -> list[tuple[Path, Path]]:
	"""見送の無い基準入力と期待出力の組を集める
	対象ファイル数 F に対して O(F log F)
	引数：
		lang: 対象言語
	戻値：
		入力と期待出力の組
	送出例外：
		OSError: テストケースの一覧を読めない場合
		UnicodeDecodeError: テストケースの一覧を UTF-8 として読めない場合
		ValueError: テストケースの一覧に不正な行が在る場合
	"""
	# テストケース毎の期待の読込
	settings: dict[Path, dict[str, str]] = read_settings(GOLDEN)
	# 見送の物は期待出力が入力と同じ為に除いた組の返戻
	return [
		(src, src.with_suffix(".out")) for src in sorted((GOLDEN / lang).glob("*.in")) if src.with_suffix(".out").exists() and
		"skip" not in settings.get(src, {})
	]

def is_available(command: list[str]) -> bool:
	"""処理系が手元に在り，其の選択肢を受け付けるか判定する
	処理系の起動時間 T に対して O(T)
	引数：
		command: 処理系の起動引数
	戻値：
		利用可能か
	送出例外：
		OSError: 参照するファイルの読み書き又は子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
	"""
	# 処理系の実行ファイルの確認
	if not shutil.which(command[0]):
		# 処理系が無い事の返戻
		return False
	if command[0] != "ruby":
		# `ruby` 以外は処理系が在れば使える事の返戻
		return True
	# 空の原文で選択肢を試した結果の返戻
	return not subprocess.run([*command[:-1], "-e", ""], capture_output=True, timeout=120).returncode

def accepted_together(command: list[str], paths: list[Path]) -> set[Path]:
	"""複数のファイルを受ける処理系を１度だけ起動し，構文エラーが無いと示されたファイルを集める
	ファイル数 F・原文の総バイト数 B・処理系の起動時間 T に対して O(F+B+T)
	引数：
		command: 処理系の起動引数
		paths: 検査するファイル
	戻値：
		構文エラーが無いと示されたファイル（１つずつ受ける処理系では空）
	送出例外：
		OSError: 子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
	"""
	# 処理系毎の起動
	outputs: dict[Path, Path] = {path: path.with_name(f"{path.name}.accepted") for path in paths}
	names: list[str] = [str(path) for path in paths]
	arguments: list[str]
	match command[0]:
		case "sass":
			arguments = [*command[:-1], "--no-error-css", *[f"{path}:{output}" for path, output in outputs.items()]]
		case "php":
			arguments = [*command[:-1], *names]
		case "ruby":
			arguments = [*command[:-2], "-e", RUBY_RUNNER, *names]
		case _:
			# １つずつ受ける処理系の空の結果の返戻
			return set()
	shown: set[str] = set(subprocess.run(arguments, capture_output=True, timeout=600).stdout.decode(errors="replace").splitlines())
	# エラーの無いファイルの返戻
	return {
		path for path, output in outputs.items() if output.exists() or str(path) in shown or
		f"No syntax errors detected in {path}" in shown
	}

def command_errors(command: list[str], path: Path) -> str|None:
	"""ファイルを処理系で検査する
	原文のバイト数 B・処理系の起動時間 T に対して O(B+T)
	引数：
		command: 処理系の起動引数
		path: 検査するファイル（処理系が言語を決める拡張子を付ける）
	戻値：
		構文エラーの内容（エラーが無ければ `None`）
	送出例外：
		OSError: 子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
	"""
	# ファイルの構文検査
	result: subprocess.CompletedProcess[bytes] = (
		subprocess.run([str(path) if part == "{}" else part for part in command], capture_output=True, timeout=120)
	)
	# エラーが無ければ `None`，有れば処理系の出力の返戻
	return None if not result.returncode else (result.stderr or result.stdout).decode(errors="replace").strip()

def text_errors(command: list[str], suffix: str, texts: list[bytes]) -> dict[bytes, str|None]:
	"""異なるテキストを処理系で検査する
	纏めて受理を確かめ，其処で示されなかった物だけを１つずつ検査する
	テキスト数 F・総バイト数 B・処理系の起動時間 T に対して O(B+FT)
	引数：
		command: 処理系の起動引数
		suffix: 処理系が言語を決める拡張子
		texts: 検査するテキスト
	戻値：
		テキストから構文エラーの内容（エラーが無ければ `None`）への対応
	送出例外：
		OSError: 参照するファイルの読み書き又は子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
	"""
	# 一時ファイルへの書込
	unique: list[bytes] = list(dict.fromkeys(texts))
	with tempfile.TemporaryDirectory(prefix="shaveformat-golden-syntax-") as temp:
		paths: list[Path] = [Path(temp) / f"case{index}{suffix}" for index in range(len(unique))]
		for path, text in zip(paths, unique):
			path.write_bytes(text)
		# 纏めた検査と，残りの検査
		accepted: set[Path] = set()
		for start in range(0, len(paths), BATCH):
			accepted |= accepted_together(command, paths[start:start + BATCH])
		with concurrent.futures.ThreadPoolExecutor(max_workers=JOBS) as pool:
			errors: list[str|None] = list(pool.map(lambda path: None if path in accepted else command_errors(command, path), paths))
	# テキスト毎の結果の返戻
	return dict(zip(unique, errors))

def verify_commands(langs: list[str], failures: list[str]) -> int:
	"""処理系を起動する言語の出力を検査する
	対象テストケース数 F・テキストの総バイト数 B・処理系の最大起動時間 T に対して O(B+FT)
	引数：
		langs: 対象言語
		failures: 失敗の追記先
	戻値：
		検査した数
	送出例外：
		OSError: 参照するファイルの読み書き又は子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
	"""
	# 言語と処理系の組毎の検査
	checked: int = 0
	for lang in langs:
		suffix: str
		commands: list[list[str]]
		suffix, commands = COMMANDS[lang]
		pairs: list[tuple[Path, bytes, bytes]] = [(expected, src.read_bytes(), expected.read_bytes()) for src, expected in cases(lang)]
		for command in commands:
			if not is_available(command):
				print(f"{lang}: {command[0]} is not available")
				continue
			# 入力が構文検査を通る物だけの期待出力の検査
			src_errors: dict[bytes, str|None] = text_errors(command, suffix, [src for _, src, _ in pairs])
			readable: list[tuple[Path, bytes]] = [(expected, text) for expected, src, text in pairs if src_errors[src] is None]
			errors: dict[bytes, str|None] = (
				src_errors | text_errors(command, suffix, [text for _, text in readable if text not in src_errors])
			)
			checked += len(readable)
			for expected, text in readable:
				if (found := errors[text]) is not None:
					failures.append(f'{expected.relative_to(ROOT)} ({" ".join(command[:-1])}): {(found.splitlines() or [""])[0]}')
	# 検査した組の数の返戻
	return checked

def script_text(path: Path) -> str:
	"""TypeScript のパーサーへ渡す本文を，Node.js がソースのファイルを読むのと同じ置換付の UTF-8 の読みで得る
	宣言も無く UTF-8 として不正なバイトは U+FFFD の１字に読む為，文字列・コメントの中のバイトは構文の境界を変えず，名前の中のバイトは構文エラーに為る
	ファイルのバイト数 B に対して O(B)
	引数：
		path: 入力又は期待出力のパス
	戻値：
		パーサーへ渡す本文
	送出例外：
		OSError: ファイルを読み込めない場合
	"""
	# 処理系と同じ読みの本文の返戻
	return path.read_bytes().decode("UTF-8", errors="replace")

def verify_scripts(langs: list[str], failures: list[str]) -> int:
	"""TypeScript のパーサーで JavaScript / TypeScript の出力を検査する
	対象テストケース数 F・構文解析の実行時間 T に対して O(F+T)
	引数：
		langs: 対象言語
		failures: 失敗の追記先
	戻値：
		検査した数
	送出例外：
		OSError: 参照するファイルの読み書き又は子プロセスの起動が失敗する場合
		json.JSONDecodeError: 読み込んだ内容が有効な JSON でない場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
	"""
	# パーサーへの入力と期待出力の集約
	typescript: Path = ROOT / "vscode-extension/node_modules/typescript"
	if not typescript.exists() or not shutil.which("node"):
		# パーサーが無ければ検査しない事の返戻
		return 0
	pairs: list[tuple[str, Path, Path]] = [(SCRIPT_KINDS[lang], src, expected) for lang in langs for src, expected in cases(lang)]
	payload: list[list[str]] = []
	for kind, src, expected in pairs:
		# 各組は入力と期待出力を並べる
		payload += [[src.name, kind, script_text(src)], [str(expected.relative_to(ROOT)), kind, script_text(expected)]]
	results: list[list[str]] = json.loads(
		subprocess.run(
			["node", "-e", RUNNER, str(typescript)],
			input=json.dumps(payload),
			capture_output=True,
			encoding="UTF-8",
			check=True,
			timeout=600 # TypeScript の一括構文検査を待つ上限の秒数
		).stdout
	)
	checked: int = 0
	for (kind, _, expected), src_errors, errors in zip(pairs, results[0::2], results[1::2]):
		# 入力が構文検査を通る物だけの期待出力の検査
		if src_errors:
			continue
		checked += 1
		if errors:
			failures.append(f"{expected.relative_to(ROOT)} (typescript {kind}): {errors[0]}")
	# 検査した数の返戻
	return checked

def verify_python(failures: list[str]) -> int:
	"""Python の出力を此の処理系で翻訳して検査する
	対象テストケースの総バイト数 B に対して O(B)
	引数：
		failures: 失敗の追記先
	戻値：
		検査した数
	送出例外：
		OSError: 参照するファイルの読み書き又は子プロセスの起動が失敗する場合
	"""
	# Python の入力と期待出力の構文検査
	checked: int = 0
	for src, expected in cases("python"):
		try:
			compile(src.read_bytes(), str(src), "exec")
		except SyntaxError:
			continue
		checked += 1
		try:
			compile(expected.read_bytes(), str(expected), "exec")
		except SyntaxError as e:
			failures.append(f"{expected.relative_to(ROOT)} (python): {e.msg} (line {e.lineno})")
	# 検査した数の返戻
	return checked

def verify_json(failures: list[str]) -> int:
	"""JSON の出力を厳密な構文で検査する
	対象テストケースの総バイト数 B に対して O(B)
	引数：
		failures: 失敗の追記先
	戻値：
		検査した数
	送出例外：
		OSError: 参照するファイルの読み書き又は子プロセスの起動が失敗する場合
	"""
	# JSON の入力と期待出力の構文検査
	checked: int = 0
	for src, expected in cases("json"):
		try:
			json.loads(src.read_bytes())
		except ValueError:
			continue
		checked += 1
		try:
			json.loads(expected.read_bytes())
		except ValueError as e:
			failures.append(f"{expected.relative_to(ROOT)} (json): {e}")
	# 検査した数の返戻
	return checked

def known_languages() -> list[str]:
	"""利用可能な検査の対象を固定の言語順で返す
	戻値：
		各検査が対応する言語キーの新しい一覧
	"""
	return [
		"c",
		"cpp",
		"h",
		"go",
		"swift",
		"php",
		"javascript",
		"javascriptreact",
		"typescript",
		"typescriptreact",
		"ruby",
		"python",
		"json",
		"css",
		"scss"
	]

def main() -> int:
	"""指定の言語（既定は全て）の基準出力を検査する
	対象テストケース数 F・各検査の最大時間 T に対して O(FT)
	戻値：
		終了コード
	送出例外：
		OSError: 参照するファイルの読み書き又は子プロセスの起動が失敗する場合
		json.JSONDecodeError: 読み込んだ内容が有効な JSON でない場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
	"""
	# 対象言語の指定の確認
	known: list[str] = known_languages()
	langs: list[str] = sys.argv[1:] or known
	if unknown := [lang for lang in langs if lang not in known]:
		print("unknown language:", *unknown, file=sys.stderr)
		# 綴エラーの言語を検査０件の成功と読ませない事の返戻
		return 2
	failures: list[str] = []
	# 利用可能な処理系への検査の振分
	checked: int = verify_commands([lang for lang in langs if lang in COMMANDS], failures)
	checked += verify_scripts([lang for lang in langs if lang in SCRIPT_KINDS], failures)
	if "python" in langs:
		checked += verify_python(failures)
	if "json" in langs:
		checked += verify_json(failures)
	# 違反と検査数の報告
	for failure in failures:
		print("FAIL", failure)
	print(f"golden syntax: {checked} checks, {len(failures)} failed")
	# 失敗の有無の返戻（処理系が１つも無く何も検査しなかった場合も失敗とする）
	return 1 if failures or not checked else 0

if __name__ == "__main__":
	sys.exit(main())
