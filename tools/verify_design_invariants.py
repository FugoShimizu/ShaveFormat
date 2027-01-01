#! /usr/bin/env python3
"""設計の不変条件の検査（整形仕様 4 の設計要件）
整形仕様 4 は「必要としないクラスへは型と依存関係の段階で渡さない」を設計の基本原則とする
此処では其の内，依存関係で機械的に確かめれる条件を取出の上で検査する
検査する条件：
1. 行幅 (`MaxChars`) を読むのは `LineBreaker` だけ（`Canonicalizer` を含む他の工程は行幅を受け取らない）
2. 中核の工程が，コメントの記録・配置・記法の型と，文法に依存するプロファイル・構文木の型を参照しない
3. コメントの経路と静的解析が構文木を書き換えない（整形仕様 4 の権限の表）
4. コメントの配置計画は配置枠とコメント行の列だけを持ち，空行・コードの変更を表せない（整形仕様 4.2）
5. 変更不能なコードの出力は `CodeLayout` だけが構築し，最終テキストは `OutputFinalizer::Finalize` がコードと配置計画と出力のエンコーディングの３入力だけから作る
6. コメントの本文構造は `CommentNormalizer::Inspect` だけが読取専用のビューから判定し，変更不能な結果を返す（整形仕様 4.3）
ビューは記法とドキュメント形式及び其の定義，本文，記録の順序と所属だけを持つ
同期・配置・静的解析は其の結果を共有し，投影は間隙の共通判定 (`IsCommentGap`) と記法・アンカー・側の照合で所属を記録する
7. 所有領域は確定した子のコードだけを親の中核へ渡す
8. 条件演算子・論理演算子と同じ式に `co_await` を置かない
9. 文書とソースのコメントが引用する型とメンバーに宣言が在る
此の検査は宣言・別名・明示した参照を照合する静的解析であり，C++ の完全な型解決・値の流れ・寿命・実行時の意味保存は証明しない
テキストの解析失敗は確認不能として報告し，検査結果と設計準拠の独立した監査を区別する
違反は零に成った為，`golden_test.sh` へ組み込んで退行の検出器として使う
条件を満たせなく為る変更を入れる時は，実装でなく整形仕様 4 の設計要件を先に見直す
使方：`python3 tools/verify_design_invariants.py`
"""

from __future__ import annotations

from cpp_lex import cpp_code, cpp_lex_self_check, cpp_source, cpp_tokens, CppSource
from semantic_core import dump_ast, Node, parse_dump

import os
import re
import sys

from bisect import bisect_right
from functools import lru_cache
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import NamedTuple, TypeAlias

MethodContract: TypeAlias = tuple[str, tuple[tuple[str, ...], ...], tuple[str, ...], tuple[str, ...]] # 名前・仮引数型・後置修飾・返戻型
# 検査のパスと実行設定
ROOT: Path = Path(__file__).resolve().parent.parent
SRC: Path = ROOT / "src"
# 列挙の本体の列挙子の名前
ENUMERATOR: re.Pattern[str] = re.compile(r"(?:^|,)\s*([A-Za-z_]\w*)")

class NameRule(NamedTuple):
	"""実装ファイルで使っては為らない形"""

	path: re.Pattern[str] # 対象のファイル（`src` からの相対パスの先頭から照合する）
	form: re.Pattern[str] # 使っては為らない形（コメントとリテラルを除き，引用符の取込の名前を残したコードと照合する）
	message: str # 違反の説明

# 中核の工程で使っては為らない形
CORE_RULE: NameRule = NameRule(
	re.compile(r"Core/(?:Canonicalizer|CodeLayout|FormatIR|LineBreaker|SignatureExtractor|SyntaxModel|SyntaxNormalizer)"),
	re.compile(r"\b(?:Comment(?:Normalizer|Placer|PlacementPlan|Record|Repository)|GrammarProfile|Lang|ParsedTree|TSNode)\b"),
	"中核の工程がコメント又は文法に依存する型を参照して居る"
)

# 権限と情報の境界を越える形
NAME_RULES: tuple[NameRule, ...] = (
	CORE_RULE,
	NameRule(re.compile(r"(?!Core/LineBreaker|Main\.)"), re.compile(r"\b\w*MaxChars\w*"), "行幅を `LineBreaker` の外で読んで居る"),
	NameRule(
		re.compile(r"Core/(?:CommentPlacer|DocComment)|Util/CommentNormalizer|Lint/"),
		re.compile(r"(?<!const )(?<!::)\b(?:Core::)?SyntaxModel\s*[&*]"),
		"コメントの経路又は静的解析が構文木を書き換えれる"
	),
	NameRule(re.compile(r"Core/CommentRepository"), re.compile(r"\bmutable\b"), "読取時に変更可能な状態を持って居る"),
	NameRule(
		re.compile(r"Core/CommentPlacer"),
		re.compile(r"\bDocCommentReader\s*::\s*(?:GetDocTargets|PlacedTargets)\s*\("),
		"説明対象を再評価して居る"
	),
	NameRule(re.compile(r"Lint/"), re.compile(r"\bDocCommentSynchronizer\b"), "静的解析がドキュメント同期の操作又は取込へ依存して居る"),
	NameRule(re.compile(r"Core/Canonicalizer"), re.compile(r"\b(?:IsWord|HasWordChild|IsSpelling)\s*\("), "語の綴りを再照合して居る"),
	NameRule(
		re.compile(r"Formatter"),
		re.compile(r"\b(?:GetNodeCount|GetRegionOf|GetNode|GetChildrenOf)\s*\("),
		"ノード表を探索して子の所有経路の対応を復元して居る"
	),
	NameRule(
		re.compile(r"Util/OutputFinalizer"),
		re.compile(
			r"\b(?:SyntaxModel|SyntaxNode|OwnedRegion|GetRegionOf|GetNode|GetNodeCount|GetChildrenOf)\b|(?:\.|->)\s*Syntax\b|"
			r"\.\s*(?:replace|erase|insert)\s*\("
		),
		"出力の確定が構文・子のテキスト又はコードの書換を扱って居る"
	),
	NameRule(
		re.compile(r"Util/OutputFinalizer"),
		re.compile(
			r"\b(?:extern|thread_local)\b|\bstatic\b(?!\s+(?:constexpr|std::string\s+Finalize)\b)|"
			r'#\s*include\s*"(?!(?:OutputFinalizer|FormatLimitExceeded|LayoutTypes|SourceEncoding)\.hpp")'
		),
		"出力の確定が３入力の外の状態又は処理へ依存して居る"
	)
)

# 引用符の取込の行
QUOTED_INCLUDE: re.Pattern[str] = re.compile(r'^[ \t]*#[ \t]*include[ \t]*"([^"\n]*)"', re.M)

# 工程毎に共有する，コメントの判定の呼出
SHARED_READS: tuple[tuple[str, re.Pattern[str]], ...] = (
	("SourceProjector", re.compile(r"\bCommentNormalizer\s*::\s*IsCommentGap\s*\(")),
	("DocCommentSynchronizer", re.compile(r"\bCommentNormalizer\s*::\s*Inspect\s*\(")),
	("CommentPlacer", re.compile(r"\bGetPlacementTargets\s*\(")),
	("LintAnalyzer", re.compile(r"\bGetOutputStructure\s*\("))
)

# 選ばない側・短絡した側を持つ演算子
SHORT_CIRCUITS: frozenset[str] = frozenset({"&&", "and", "or", "||"})

def sources() -> list[Path]:
	"""実装ファイルのパスを探して整列した一覧を返す
	走査したパスの数 P・対象ファイル数 F に対して O(P+F log F)
	戻値：
		整列した実装ファイルのパスの一覧
	"""
	# 実装ファイルの一覧の返戻
	return sorted(list(SRC.rglob("*.cpp")) + list(SRC.rglob("*.hpp")))

def core_input_violations(root: Path) -> list[str]:
	"""中核の工程が引用符の取込で直接・間接に読むファイルの内，コメント・文法・言語識別を定義する物を列挙する
	読むファイルの総文字数 L・走査したパスの数 P に対して O(L+P log P)
	引数：
		root: 実装ファイルの根
	戻値：
		違反の説明の一覧
	送出例外：
		OSError: ファイルを読めない場合
		UnicodeDecodeError: ファイルを UTF-8 として読めない場合
	"""
	# 中核の工程を起点とする取込の探索
	origins: dict[Path, Path] = {}
	waiting: list[tuple[Path, Path]] = [
		(path, path) for path in sorted(root.rglob("*.[ch]pp")) if CORE_RULE.path.match(path.relative_to(root).as_posix())
	]
	while waiting:
		path, origin = waiting.pop()
		if path not in origins and path.is_file():
			origins[path] = origin
			waiting += [
				(Path(os.path.normpath(path.parent / name)), path) for name in QUOTED_INCLUDE.findall(path.read_text(encoding="UTF-8"))
			]
	# 取り込むファイルを添えた違反の返戻
	return [
		f"src/{origin.relative_to(root).as_posix()}: 中核の工程が `{path.name}` を取り込んで居る" for path, origin in
		sorted(origins.items()) if CORE_RULE.form.fullmatch(path.stem)
	]

def name_rule_violations(path: str, text: str) -> list[str]:
	"""権限と情報の境界を越える形を列挙する
	文字数 L・規則の数 R に対して O(LR)
	引数：
		path: `src` からの相対パス
		text: 原文
	戻値：
		違反の説明の一覧
	"""
	# 対象の規則の選択と，取込の名前を残したコードの組立
	rules: list[NameRule] = [rule for rule in NAME_RULES if rule.path.match(path)]
	source: CppSource = cpp_source(text, can_splice_after_spaces=True)
	code: str = cpp_code(text)
	for include in QUOTED_INCLUDE.finditer(source.text):
		# コメントの中の取込は，コードに `#` が残らない事で除く
		if "#" in code[include.start():include.end()]:
			code = code[:include.start()] + include[0] + code[include.end():]
	starts: list[int] = [0, *(match.end() for match in re.finditer("\n", text))]
	# 原文の行を添えた違反の返戻
	return [
		f"src/{path}:{bisect_right(starts, source.offsets[match.start()])}: {rule.message} ({match[0].strip()})" for rule in
		rules for match in rule.form.finditer(code)
	]

def name_rule_self_check() -> list[str]:
	"""権限と情報の境界の規則が，禁止の形だけを検出するかを手書の正誤の対で照合する
	固定した入力の総文字数 L に対して O(L)
	戻値：
		期待と異なる入力の一覧
	"""
	# 規則毎の正誤の対の照合
	cases: tuple[tuple[str, str, int], ...] = (
		("Core/Canonicalizer.cpp", "int A = Config.MaxChars;", 1),
		("Core/Canonicalizer.cpp", "// MaxChars\nauto A = \"MaxChars\";", 0),
		("Core/LineBreaker.cpp", "int A = Config.MaxChars;", 0),
		("Core/CanonicalizerFlat.cpp", "auto R = Repo.GetRecords()[0];\nCommentRecord B;", 1),
		("Core/CodeLayout.cpp", "#include \"CommentRepository.hpp\"", 1),
		("Core/CodeLayout.cpp", "// #include \"CommentRepository.hpp\"", 0),
		("Core/SyntaxNormalizer.cpp", "void F(const Profile::GrammarProfile &P);", 1),
		("Core/CommentPlacer.cpp", "void F(const Core::SyntaxModel &A, const SyntaxModel *B);", 0),
		("Core/CommentPlacer.cpp", "void F(Core::SyntaxModel &A, SyntaxModel *B);", 2),
		("Lint/LintAnalyzer.hpp", "void F(SyntaxModel &A);", 1),
		("Core/CommentRepository.hpp", "mutable int A;", 1),
		("Core/CommentPlacer.cpp", "auto A = DocCommentReader /* a */ :: GetDocTargets(B);", 1),
		("Lint/LintAnalyzer.cpp", "#include \"../Core/DocCommentSynchronizer.hpp\"", 1),
		("Core/Canonicalizer.cpp", "if(IsWord(A)) return;", 1),
		("Formatter.cpp", "auto A = Model.GetNode(B);", 1),
		("Util/OutputFinalizer.cpp", "Text.erase(0);", 1),
		("Util/OutputFinalizer.cpp", "static constexpr int A = 1; static int B;", 1),
		("Util/OutputFinalizer.cpp", "#include \"LayoutTypes.hpp\"\n#include \"../Core/SyntaxModel.hpp\"", 2)
	)
	found: list[str] = [f"{path}: {text}" for path, text, expected in cases if len(name_rule_violations(path, text)) != expected]
	# 間接の取込の照合
	with TemporaryDirectory(prefix="shavefmt-core-inputs-") as directory:
		root: Path = Path(directory)
		(root / "Core").mkdir()
		(root / "Util").mkdir()
		for name, text in (
			("Core/CodeLayout.cpp", "#include \"../Util/Alpha.hpp\"\n"),
			("Core/CommentPlacer.cpp", "#include \"../Util/ParsedTree.hpp\"\n"),
			("Util/Alpha.hpp", "#include \"Lang.hpp\"\n"),
			("Util/Lang.hpp", ""),
			("Util/ParsedTree.hpp", "")
		):
			(root / name).write_text(text, encoding="UTF-8")
		if (problems := core_input_violations(root)) != ["src/Util/Alpha.hpp: 中核の工程が `Lang.hpp` を取り込んで居る"]:
			found.append(f"中核の工程の取込の照合が違う: {problems}")
	# 期待と異なる入力の返戻
	return found

def closing_delimiter(code: str, start: int, opening: str, closing: str) -> int:
	"""対応する閉記号の位置を得る
	テキストの文字数 L に対して O(L)
	引数：
		code: コメントとリテラルを除いたテキスト
		start: 開きの位置
		opening: 開きの記号
		closing: 閉じの記号
	戻値：
		対応する閉じの位置
	送出例外：
		ValueError: 開き又は対応する閉じを確認出来ない場合
	"""
	# 指定した開きと閉じの対応の検査
	if start >= len(code) or code[start] != opening:
		raise ValueError("opening delimiter is missing")
	depth: int = 0
	for pos, char in enumerate(code[start:], start):
		depth += char == opening
		depth -= char == closing
		if not depth:
			# 対応する閉じの返戻
			return pos
	raise ValueError("closing delimiter is missing")

def class_body(text: str, name: str) -> str:
	"""ヘッダーで指定名のクラス・構造体の本体を返す
	見付からなければ空文字列を返す
	ヘッダーの文字数 L に対して最悪 O(L²)
	引数：
		text: クラス・構造体を含むヘッダーの全文
		name: 取得する型の名前
	戻値：
		指定した型の本体，見付からなければ空文字列
	送出例外：
		ValueError: 型の本体の波括弧が閉じない場合
	"""
	# 論理ソースとコードの位置の共有
	# 行連結後の本文とコードで位置を共有する
	text = cpp_source(text, can_splice_after_spaces=True).text
	code: str = cpp_code(text)
	match: re.Match[str]|None = re.search(rf"^[ \t]*(?:class|struct)\s+{re.escape(name)}\b[^{{;]*\{{", code, re.M)
	if not match:
		# 定義が無い場合の空文字列の返戻
		return ""
	# ネストした型の閉じで打ち切らない本体のテキストの返戻
	return text[match.end():closing_delimiter(code, match.end() - 1, "{", "}")]

def cpp_decls(body: str) -> list[str]:
	"""型の直下の宣言を，ネストした型と関数本体を除いて得る
	本文の文字数 L に対して O(L)，インデックスの再取得は O(1)
	引数：
		body: コメントとリテラルを除いた型の本文
	戻値：
		メンバー宣言と関数の見出の列
	送出例外：
		ValueError: 波括弧の対応を確認出来ない場合
	"""
	# 保持済の宣言又はテキストからの宣言の取得
	if isinstance(body, CppBody):
		# 共有する宣言の返戻
		return body.declarations
	# 宣言の領域の探索
	found: list[str] = []
	start: int = 0
	pos: int = 0
	while pos < len(body):
		if body[pos] == "{":
			end: int = closing_delimiter(body, pos, "{", "}")
			if re.search(r"\b(?:struct|class|enum)\b", head := body[start:pos].strip()) or ")" in head:
				if ")" in head:
					found.append(head + ";")
				pos = end + 1
				start = pos
				continue
			pos = end
		elif body[pos] == ";":
			decl: str
			if (
				(decl := re.sub(r"\b(?:public|private|protected)\s*:", "", body[start:pos]).strip()) and
				not decl.startswith(("friend ", "typedef ", "using "))
			):
				found.append(decl)
			start = pos + 1
		pos += 1
	# メンバー宣言の返戻
	return found

def cpp_fields(body: str) -> list[tuple[str, str]]:
	"""メンバーの名前と型のテキストを取り出す
	本文の文字数 L に対して O(L)，インデックスの再取得は O(1)
	引数：
		body: コメントとリテラルを除いた型の本文
	戻値：
		単純なデータメンバーの名前と型の列（関数は含めない）
	送出例外：
		ValueError: 波括弧の対応を確認出来ない場合
	"""
	# 保持済のフィールド又は宣言からのフィールドの取得
	if isinstance(body, CppBody) and hasattr(body, "fields"):
		# 共有するフィールドの返戻
		return body.fields
	# メンバーの型と名前の収集
	found: list[tuple[str, str]] = []
	for decl in cpp_decls(body):
		head: str = decl.split("=", 1)[0].split("{", 1)[0].strip()
		if "(" in head or re.search(r"\boperator\b", head):
			continue
		match: re.Match[str]|None
		if match := re.fullmatch(r"(.+?[\s*&])([A-Za-z_]\w*)(?:\s*\[[^]]*\])?", head, re.S):
			found.append((match.group(2), match.group(1).strip()))
	# 名前と型の返戻
	return found

def type_names(code: str) -> set[str]:
	"""型のテキストに在る識別子を得る（名前空間の別名も保守的に照合する）
	テキストの文字数 L に対して O(L)
	引数：
		code: 型又はメンバー宣言のテキスト
	戻値：
		識別子の集合
	"""
	# 型の識別子の返戻
	return set(re.findall(r"\b[A-Za-z_]\w*\b", code))

def cpp_args(code: str) -> list[str]:
	"""ネストの外のカンマだけで引数又は仮引数を分ける
	テキストの文字数 L に対して O(L)
	引数：
		code: コメントとリテラルを除いた括弧の内容
	戻値：
		空でない各項目のテキスト
	送出例外：
		ValueError: 囲みの対応を確認出来ない場合
	"""
	# 実引数の区切の探索
	items: list[str] = []
	stack: list[str] = []
	pairs: dict[str, str] = {"(": ")", "<": ">", "[": "]", "{": "}"}
	start: int = 0
	for pos, char in enumerate(code):
		if char in pairs:
			stack.append(pairs[char])
		elif stack and char == stack[-1]:
			stack.pop()
		elif char == "," and not stack:
			items.append(code[start:pos].strip())
			start = pos + 1
	if stack:
		raise ValueError("argument nesting is not understood")
	tail: str
	if tail := code[start:].strip():
		items.append(tail)
	# 分割した項目の返戻
	return items

def decl_types(decl: str) -> set[str]:
	"""メンバー宣言から，メンバー名・仮引数名を除いた型の識別子を得る
	宣言の文字数 L に対して最悪 O(L²)
	引数：
		decl: コメントとリテラルを除いたメンバー宣言
	戻値：
		メンバー型，又は関数の戻値と仮引数型の識別子
	送出例外：
		ValueError: 関数の仮引数の囲みを確認出来ない場合
	"""
	# 宣言が参照する型の抽出
	opening: int = decl.find("(")
	if opening == -1:
		members: list[tuple[str, str]] = cpp_fields(decl + ";")
		# データメンバーの型の返戻
		return set().union(*(type_names(val) for _, val in members))
	end: int = closing_delimiter(decl, opening, "(", ")")
	head: str = re.sub(r"\b(?:operator\b.*|[A-Za-z_]\w*)$", "", decl[:opening]).strip()
	found: set[str] = type_names(head)
	for arg in cpp_args(decl[opening + 1:end]):
		members = cpp_fields(arg + ";")
		found.update(type_names(members[0][1] if members else arg))
	if "->" in decl[end + 1:]:
		found.update(type_names(decl[end + 1:].split("->", 1)[1]))
	# 関数の型の返戻
	return found

def cpp_delimiters(code: str) -> dict[int, int]:
	"""コメントとリテラルを除いたコードの，同種の括弧の対応を１度の走査で求める
	文字数 L に対して O(L)
	引数：
		code: コメントとリテラルを除いたテキスト
	戻値：
		対応した開きの位置から閉じの位置への対応（未対応の開きは含まない）
	"""
	# 対応する区切の走査状態の準備
	pending: dict[str, list[int]] = {"(": [], "[": [], "{": []}
	closers: dict[str, str] = {")": "(", "]": "[", "}": "{"}
	pairs: dict[int, int] = {}
	for pos, char in enumerate(code):
		if char in pending:
			pending[char].append(pos)
		elif char in closers and pending[closers[char]]:
			pairs[pending[closers[char]].pop()] = pos
	# 囲みの対応の返戻
	return pairs

def cpp_type_idx(codes: dict[Path, str]) -> tuple[dict[str, list[tuple[Path, str]]], dict[str, str], dict[str, set[str]]]:
	"""補助型の名前を固定せず，宣言と別名から型の到達関係を控える
	同名の型・別名は統合して保守的に調べ，名前空間の同名異型を同一と証明しない
	総文字数 L・型数 V に対して O(L+V)
	引数：
		codes: 対象ファイルとコメント・リテラルを除いたテキスト
	戻値：
		型の定義位置と本文，別名の定義，型の到達関係
	送出例外：
		ValueError: 型の本体の終わりを確認出来ない場合
	"""
	# 型の本体と別名のインデックスの構築
	bodies: dict[str, list[tuple[Path, str]]] = {}
	aliases: dict[str, str] = {}
	bases: dict[str, set[str]] = {}
	for path, code in codes.items():
		pairs: dict[int, int] = cpp_delimiters(code)
		# 範囲は原文順に重ならない部分だけを各所有型へ渡す
		name: str
		owner: str
		limit: int
		cursor: int
		ranges: list[tuple[int, int]]
		stack: list[tuple[str, int, int, list[tuple[int, int]]]] = []
		for match in re.finditer(r"\b(?:struct|class)\s+(\w+)(?:\s+final)?(?:\s*:\s*[^;{}]+)?\s*\{", code):
			if re.search(r"\benum\s*$", code[max(0, match.start() - 16):match.start()]):
				continue
			while stack and stack[-1][1] < match.start():
				name, end, cursor, ranges = stack.pop()
				ranges.append((cursor, end))
				bodies.setdefault(name, []).append((path, CppBody(code, ranges)))
			end: int = pairs.get(match.end() - 1, -1)
			if end < 0:
				raise ValueError("型の本体の閉じが無い")
			if stack:
				owner, limit, cursor, ranges = stack[-1]
				ranges.append((cursor, match.end()))
				# 子の宣言の見出と閉じだけを親へ残す
				stack[-1] = owner, limit, end, ranges
			bases.setdefault(match.group(1), set()).update(type_names(match.group().partition(":")[2]))
			stack.append((match.group(1), end, match.end(), []))
		while stack:
			name, end, cursor, ranges = stack.pop()
			ranges.append((cursor, end))
			bodies.setdefault(name, []).append((path, CppBody(code, ranges)))
		for match in re.finditer(r"\busing\s+(\w+)\s*=\s*([^;]+);", code):
			aliases[match.group(1)] = aliases.get(match.group(1), "") + " " + match.group(2)
		for match in re.finditer(r"\btypedef\s+([^;{}]+?)\s+(\w+)\s*;", code):
			aliases[match.group(2)] = aliases.get(match.group(2), "") + " " + match.group(1)
	graph: dict[str, set[str]] = {name: type_names(val) for name, val in aliases.items()}
	for name, entries in bodies.items():
		edges: set[str] = graph.setdefault(name, set())
		edges.update(bases.get(name, set()))
		for _, body in entries:
			for decl in cpp_decls(body):
				edges.update(decl_types(decl))
	# 型のインデックスと到達関係の返戻
	return bodies, aliases, graph

def expanded_type(aliases: dict[str, str], code: str) -> str:
	"""型の別名を展開し，循環する別名は未展開のテキストとして残す
	参照した別名の定義と入力の総文字数 L に対して O(L)
	引数：
		aliases: 別名の定義
		code: 型のテキスト
	戻値：
		参照した別名を各々１回展開した型のテキスト
	"""
	# 参照する型の到達関係の走査
	# 同じ定義を展開して複写せず，参照の DAG を明示した作業列で辿る
	seen: set[str] = set()
	parts: list[str] = []
	text: str
	is_literal: bool
	pending: list[tuple[str, bool]] = [(code, False)]
	while pending:
		text, is_literal = pending.pop()
		if is_literal:
			parts.append(text)
			continue
		fragments: list[tuple[str, bool]] = []
		start: int = 0
		for match in re.finditer(r"\b[A-Za-z_]\w*\b", text):
			fragments.append((text[start:match.start()], True))
			if (name := match.group()) in aliases and name not in seen:
				seen.add(name)
				fragments.append((aliases[name], False))
			else:
				# 循環と重複する参照は型名として残し，証明出来ない契約を許可しない
				fragments.append((name, True))
			start = match.end()
		fragments.append((text[start:], True))
		pending.extend(reversed(fragments))
	# 所属毎に展開した別名の返戻
	return "".join(parts)

def contract_tokens(text: str) -> tuple[str, ...]:
	"""契約の宣言と呼出を，コメント・空白・行の配置と区別して読む
	原文の文字数 L に対して O(L)
	引数：
		text: 契約の宣言又は呼出
	戻値：
		コメントと余白を除いたトークンの列
	"""
	# コメントと余白を除いた契約のトークンの返戻
	return tuple(token.text for token in cpp_tokens(text, can_splice_after_spaces=True) if token.kind not in ("comment", "space"))

def contract_methods(text: str) -> list[MethodContract]:
	"""直属の関数の型・引数・修飾を，仮引数名や空白の綴りから分ける
	直接の宣言の文字数 L に対して O(L)
	引数：
		text: コメントとリテラルを除いた直接の宣言
	戻値：
		名前・仮引数の型の列・後置修飾・返戻型の列
	送出例外：
		ValueError: 仮引数又は本体の囲みの対応を確認出来ない場合
	"""
	# 契約を持つメソッドの収集
	found: list[MethodContract] = []
	for decl in cpp_decls(text):
		opening: int = decl.find("(")
		if opening < 0:
			continue
		end: int = closing_delimiter(decl, opening, "(", ")")
		name: re.Match[str]|None = re.search(r"(operator\s*=|[A-Za-z_]\w*)\s*$", decl[:opening])
		if name is None:
			continue
		args: list[tuple[str, ...]] = []
		for arg in cpp_args(decl[opening + 1:end]):
			part: str = arg.partition("=")[0].strip()
			members: list[tuple[str, str]] = cpp_fields(part + ";")
			args.append(contract_tokens(members[0][1] if members else part))
		found.append(
			(re.sub(r"\s+", "", name.group()), tuple(args), contract_tokens(decl[end + 1:]), contract_tokens(decl[:name.start()]))
		)
	# 直接の関数の契約の一覧の返戻
	return found

def owner_self_check() -> list[str]:
	"""循環する別名と型・呼出の契約の正誤対を照合する
	テストケースの総文字数 L と追跡費用 P に対して O(L+P)
	戻値：
		手書の契約の期待と違うケースの一覧
	"""
	# 所有者の自己検査の準備
	found: list[str] = []
	if expanded_type({"A": "B", "B": "A"}, "A") != "A":
		found.append("循環する別名を展開し続けた")
	# 偶然の空白・仮引数名は契約の差とせず，`const` の除去を区別する
	for text, expected in (
		("static Result Inspect ( const View & Renamed );", ("const", "View", "&")),
		("static Result Inspect ( View & Renamed );", ("View", "&"))
	):
		if len(methods := contract_methods(text)) != 1 or methods[0][1] != (expected,):
			found.append("関数の型の契約を仮引数名又は空白で誤読した")
	# 所有者の不一致の返戻
	return found

def fields(body: str) -> list[str]:
	"""クラス・構造体の本体が宣言するフィールドの名前を返す
	関数・型の宣言とコメントは除く
	本体の文字数 L に対して最悪 O(L²)
	引数：
		body: クラス・構造体の波括弧の内側のソース
	戻値：
		宣言されたフィールド名の列（関数・型の宣言とコメントを除く）
	"""
	# 行の畳方でなく，直属の宣言から名前を読む
	return [name for name, _ in cpp_fields(cpp_code(body))]

def placement_plan_violations() -> list[str]:
	"""配置計画が整形仕様 4.2 の定めるフィールドの外のフィールドを持つ箇所を列挙する
	対象ヘッダーの文字数 L に対して最悪 O(L²)
	戻値：
		設計の不変条件への違反の一覧
	送出例外：
		OSError: 参照するファイルの読書き又は子プロセスの起動が失敗する場合
		UnicodeDecodeError: 読み込んだファイルを指定の文字コードで解釈出来ない場合
	"""
	# 配置計画の許可フィールドと実際のフィールドの照合（`Slot` は記法を検査済の配置枠，`NeedsLineEnd`，`HasLineHeadNotation` は確認済の記法の終端条件，`Record` は元の記録の識別子，`CommentByteCount` は出力コメントの合計バイト数，`LineStarts` は最終テキストの行頭の位置表だけ）
	path: Path = SRC / "Util/LayoutTypes.hpp"
	text: str = path.read_text(encoding="UTF-8")
	allowed: dict[str, list[str]] = {
		"CommentBlock": ["Lines", "Slot", "NeedsLineEnd", "HasLineHeadNotation"],
		"CommentInsertion": ["Slot", "Comment", "Record"],
		"CommentPlacementPlan": ["Owner", "Insertions", "CommentByteCount", "LineStarts"]
	}
	found: list[str] = []
	for name, expected in allowed.items():
		actual: list[str]
		if (actual := fields(class_body(text, name))) != expected:
			found.append(f"{path.relative_to(ROOT)}: {name} のフィールドが {actual} で，整形仕様 4.2 の定めるフィールドだけでない")
	# 違反の一覧の返戻
	return found

def construction_violations() -> list[str]:
	"""変更不能な出力を定めた工程の外で構築出来る箇所を列挙する
	走査したパスの数 P・対象ファイル数 F・総文字数 L に対して最悪 O(P+F log F+L²)
	戻値：
		設計の不変条件への違反の一覧
	送出例外：
		OSError: 参照するファイルの読書き又は子プロセスの起動が失敗する場合
		UnicodeDecodeError: 読み込んだファイルを指定の文字コードで解釈出来ない場合
	"""
	# 出力の構築の所有者の違反の収集
	path: Path = SRC / "Util/LayoutTypes.hpp"
	# コンストラクターと友の宣言の検査
	text: str = cpp_code(path.read_text(encoding="UTF-8"))
	found: list[str] = []
	body: str = class_body(text, "LaidOutCode")
	# コンストラクターは非公開の領域だけに置く
	sections: list[str] = re.split(r"\bpublic\s*:", body)
	if (
		not any(method == "LaidOutCode" for method, _, _, _ in contract_methods(sections[0])) or
		len(sections) > 1 and any(method == "LaidOutCode" for method, _, _, _ in contract_methods(sections[-1]))
	):
		found.append(f"{path.relative_to(ROOT)}: LaidOutCode のコンストラクターが非公開でない")
	if re.findall(r"\bfriend\s+class\s+([\w:]+)\s*;", body) != ["Core::CodeLayout"]:
		found.append(f"{path.relative_to(ROOT)}: LaidOutCode の友が定めた工程だけでない")
	# 出力の確定の入口は，変更不能なコードと配置計画と出力のエンコーディングの３入力だけとする
	path = SRC / "Util/OutputFinalizer.hpp"
	methods: list[MethodContract] = [
		method for method in
		contract_methods(class_body(cpp_code(path.read_text(encoding="UTF-8")), "OutputFinalizer")) if "delete" not in method[2]
	]
	if (
		[method[:2] for method in methods] !=
		[("Finalize", tuple(contract_tokens(f"const {val} &") for val in ("LaidOutCode", "CommentPlacementPlan", "OutputEncoding")))]
	):
		found.append(f"{path.relative_to(ROOT)}: OutputFinalizer の公開が３入力の Finalize だけでない")
	# 違反の一覧の返戻
	return found

class CppBody(str):
	"""ネストした型を分離した直属の範囲と，１度抽出した宣言のインデックス"""

	def __new__(cls: type[CppBody], source: str, ranges: list[tuple[int, int]]) -> CppBody:
		"""重ならない範囲だけをコピーし，宣言のインデックスを共有する
		直接の範囲の文字数 L に対して O(L)
		引数：
			cls: 構築する本体の型
			source: 範囲の所有者である原文
			ranges: 子の本体を除いた直接の範囲
		戻値：
			宣言とフィールドのインデックスを伴う本体
		送出例外：
			ValueError: 直接の宣言の囲みの対応を確認出来ない場合
		"""
		# 参照範囲からの本体の生成
		result: CppBody = super().__new__(cls, "".join(source[start:end] for start, end in ranges))
		result.ranges: tuple[tuple[int, int], ...] = tuple(ranges)
		result.declarations: list[str] = cpp_decls(str(result))
		result.fields: list[tuple[str, str]] = cpp_fields(result)
		# 直属の宣言のインデックスの返戻
		return result

def reachable_types(graph: dict[str, set[str]], start: str, stops: tuple[str, ...] = ()) -> set[str]:
	"""型からメンバー・公開の型・別名を辿って到達する名前を得る
	型数 V・到達関係の総数 E に対して O(V+E)
	引数：
		graph: 型の到達関係
		start: 調べる型
		stops: 到達だけを記録して其の先へ進まない型
	戻値：
		起点を含む到達する型名
	"""
	# 到達可能な型の収集
	found: set[str] = set()
	pending: list[str] = [start]
	while pending:
		name: str = pending.pop()
		if name in found:
			continue
		found.add(name)
		if name not in stops:
			pending.extend(graph.get(name, set()) - found)
	# 到達する型名の返戻
	return found

def is_immutable_code_type(code: str) -> bool:
	"""子のコード型の参照先に `const` が在るかを判定する
	展開済の型の文字数 L に対して O(L)
	引数：
		code: 別名を展開した型のテキスト
	戻値：
		`LaidOutCode` の前又は後に `const` が在るか
	"""
	# 変更不能なコード型かの判定の返戻
	return bool(re.search(r"\bconst\s+(?:\w+::)*LaidOutCode\b|\bLaidOutCode\s+const\b", code))

def owned_type_violations(
	bodies: dict[str, list[tuple[Path, str]]],
	aliases: dict[str, str],
	graph: dict[str, set[str]]
) -> list[str]:
	"""所有領域から子の最終テキスト・コメントへ到達出来る型を検出する
	型数 V・到達関係 E・総文字数 L・別名数 A に対して最悪 O(V+E+(V+A+1)L²)
	引数：
		bodies: 型の定義位置と本文
		aliases: 別名の定義
		graph: 型の到達関係
	戻値：
		コード経路又は情報境界の違反の列
	送出例外：
		ValueError: 型の本文の波括弧の対応を確認出来ない場合
	"""
	# 所有する型の違反の収集
	found: list[str] = []
	if "OwnedRegion" not in bodies and "OwnedRegion" not in aliases:
		# 所有領域を確認出来なかった違反の返戻
		return ["OwnedRegion の定義が無く，情報境界を確認出来ない"]
	forbidden: set[str] = {"CommentBlock", "CommentPlacementPlan", "CommentRecord", "CommentRepository", "GrammarProfile", "TSNode"}
	for name in sorted(reachable_types(graph, "OwnedRegion") & forbidden):
		found.append(f"OwnedRegion から {name} へ型を介して到達出来る")
	outer: set[str] = reachable_types(graph, "OwnedRegion", ("LaidOutCode",))
	if "LaidOutCode" not in outer:
		found.append("OwnedRegion が確定した LaidOutCode の型付き経路を持たない")
	if outer & {"any", "char", "function", "string", "string_view"}:
		found.append("OwnedRegion のコード出力以外の経路がテキスト又は型を隠す任意の値を公開する")
	for name in sorted(outer - {"LaidOutCode"}):
		for path, body in bodies.get(name, []):
			for field, val in cpp_fields(body):
				expanded: str = expanded_type(aliases, val)
				if re.search(r"\bvoid\s*\*", expanded):
					found.append(f"{path.relative_to(ROOT)}: {name}.{field} が型を隠すポインターを持つ")
				if "LaidOutCode" in type_names(expanded) and not is_immutable_code_type(expanded):
					found.append(f"{path.relative_to(ROOT)}: {name}.{field} が変更不能な子のコードでない")
	# 型の違反の返戻
	return found

@lru_cache(maxsize=1)
def source_index() -> tuple[dict[Path, str], dict[str, list[tuple[Path, str]]], dict[str, str], dict[str, set[str]]]:
	"""全ての実装ファイルのコードと型のインデックスを１度だけ作る
	総文字数 L・型数 V に対して O(L+V)，再取得は O(1)
	戻値：
		ファイル毎のコード，型の本文，別名の定義，型の到達関係
	送出例外：
		OSError: 対象ソースを読めない場合
		UnicodeDecodeError: 読み込んだファイルを指定の文字コードで解釈出来ない場合
		ValueError: 型の本体の終わりを確認出来ない場合
	"""
	codes: dict[Path, str] = {path: cpp_code(path.read_text(encoding="UTF-8")) for path in sources()}
	# コードとインデックスの返戻
	return codes, *cpp_type_idx(codes)

def owned_region_violations() -> list[str]:
	"""所有領域の型を仕様の情報境界で検査する
	走査したパスの数 P・ファイル数 F・総文字数 L・型数 V・別名数 A・到達関係 E に対して最悪 O(P+F log F+(V+A+1)L²+E)
	戻値：
		違反及び機械的に確認出来なかった条件の列
	送出例外：
		OSError: 対象ソースを読めない場合（検査を成功とせず終了する）
		UnicodeDecodeError: 読み込んだファイルを指定の文字コードで解釈出来ない場合
	"""
	# 実装の情報境界の検査
	# 実装のテキストを確認し，コメントに書いた設計の説明だけで成功にしない
	try:
		# 情報境界の違反の返戻
		return owned_type_violations(*source_index()[1:])
	except ValueError as e:
		# テキストを読めない検査を成功へ変えず，確認不能の違反の返戻
		return [f"所有領域の情報境界を確認出来ない: {e}"]

def declared_symbols(
	codes: dict[Path, str],
	bodies: dict[str, list[tuple[Path, str]]],
	aliases: dict[str, str]
) -> tuple[set[str], set[str]]:
	"""宣言した型と，所有型で修飾したメンバー・列挙子の名前を得る
	総文字数 L・型数 V に対して O(L+V)
	引数：
		codes: ファイル毎のコード
		bodies: 型の本文
		aliases: 別名の定義
	戻値：
		型の名前と，所有型で修飾したメンバー・列挙子の名前の集合
	"""
	# 型の直下の宣言と列挙子の収集
	types: set[str] = set(bodies) | set(aliases)
	members: set[str] = set()
	for owner, entries in bodies.items():
		for _, body in entries:
			members.update(f"{owner}::{name}" for name, _ in cpp_fields(body))
			# 直下の型の名前と，囲む型にも属する有効範囲無の列挙子
			members.update(
				f"{owner}::{name}" for name in re.findall(r"\b(?:enum(?:\s+(?:class|struct))?|class|struct)\s+([A-Za-z_]\w*)", body)
			)
			for values in re.findall(r"\benum\s+(?!class\b|struct\b)\w*[^;{}]*\{([^}]*)\}", body):
				members.update(f"{owner}::{name}" for name in re.findall(ENUMERATOR, values))
			# 関数の本体の呼出でなく，直接の宣言の見出だけから名前を読む
			for decl in cpp_decls(body):
				depth: int = 0
				for pos, char in enumerate(decl):
					if char in "={" or char == "(" and not depth:
						if match := re.search(r"\b([A-Za-z_]\w*)\s*$", decl[:pos]) if char == "(" else None:
							members.add(f"{owner}::{match.group(1)}")
						break
					depth += (char == "<") - (char == ">")
	for code in codes.values():
		for owner, body in re.findall(r"\benum\s+(?:class\s+|struct\s+)?([A-Za-z_]\w*)[^;{}]*\{([^}]*)\}", code):
			types.add(owner)
			members.update(f"{owner}::{name}" for name in re.findall(ENUMERATOR, body))
	# 宣言に基付く名前の返戻
	return types, members

def citation_violations() -> list[str]:
	"""文書とソースのコメントが引用する型とメンバーの内，宣言の無い物を列挙する
	関数を別の型へ移した時に，古い所属を示す説明が残るのを防ぐ
	文書とソースの総文字数 L・型数 V に対して O(L+V)
	戻値：
		宣言の無い引用の一覧
	送出例外：
		OSError: 参照するファイルを読めない場合
		UnicodeDecodeError: 読み込んだファイルを指定の文字コードで解釈出来ない場合
		ValueError: 型の本体の終わりを確認出来ない場合
	"""
	# 仕様の責務の表とクラス図が定める型
	codes: dict[Path, str]
	bodies: dict[str, list[tuple[Path, str]]]
	aliases: dict[str, str]
	codes, bodies, aliases, _ = source_index()
	types: set[str]
	members: set[str]
	types, members = declared_symbols(codes, bodies, aliases)
	found: list[str] = []
	spec: str = (ROOT / "docs/formatter_spec.md").read_text(encoding="UTF-8")
	section: re.Match[str]|None = re.search(r"^## [0-9.]+ 責務の分担と情報境界\n(.*?)^## ", spec, re.M | re.S)
	named: set[str] = set(re.findall(r"^\| `([A-Za-z]\w*)` \|", section.group(1), re.M)) if section else set()
	if not named:
		found.append("docs/formatter_spec.md: 責務の表から型を読めない")
	for diagram in re.findall(r"^```mermaid\n(.*?)^```", spec, re.M | re.S):
		named.update(re.findall(r"^\s*class ([A-Za-z]\w*)", diagram, re.M))
	found += [f"docs/formatter_spec.md: {name} は仕様上の型だが実装に宣言が無い" for name in sorted(named - types)]
	# 修飾した名前の引用
	for path in [*sorted((ROOT / "docs").rglob("*.md")), ROOT / "README.md", *codes]:
		for line, text in enumerate(path.read_text(encoding="UTF-8").split("\n"), 1):
			found += [
				f"{path.relative_to(ROOT)}:{line}: `{name}` を引用して居るが宣言が無い" for name in
				re.findall(r"`([A-Za-z]\w*::[A-Za-z_]\w*)`", text) if name not in members and not name.startswith("std::")
			]
	# 宣言の無い引用の返戻
	return found

def declared_symbol_self_check() -> list[str]:
	"""宣言した型とメンバーの読取を手書きの正誤対で照合する
	正誤対の数 F・最大解析費用 P に対して O(FP)
	戻値：
		欠落の見逃し又は宣言の誤拒否の一覧
	送出例外：
		ValueError: 宣言の囲みを確認出来ない場合
	"""
	# コメント・リテラル・呼出と，実際の宣言の区別
	found: list[str] = []
	for text, has_type, has_member in (
		("struct Actual {};", False, False),
		("/\\\n/ struct Missing { int Value; };", False, False),
		("struct Mis\\\nsing { int Val\\\nue; };", True, True),
		("/* struct Missing { int Value; }; */", False, False),
		("struct Missing {}; // Missing::Value", True, False),
		("struct Missing {}; const char *s = \"Missing::Value\";", True, False),
		("struct Missing {}; void f(){Missing::Value();}", True, False),
		("struct Missing { int x = Value(); };", True, False),
		("struct Missing { int x{Other::Value()}; };", True, False),
		("struct Missing { std::function<void()> x; };", True, False),
		("struct Missing { void f(){Other::Value();} };", True, False),
		("struct Missing { int Value; };", True, True),
		("struct Missing { struct Nested { int Value; }; };", True, False),
		("struct Missing { struct Nested { int Child; }; int Value; };", True, True),
		("constexpr int A=1'000;\nstruct Missing { int Value; };\nconstexpr int B=2'000;", True, True),
		("constexpr int A=1'000; const char *s=\"struct Missing { int Value; };\";", False, False),
		("struct Missing { static void Value() {} };", True, True),
		("enum class Missing : int { First, Value };", True, True),
		("enum class Missing { First = 1 }; int Value;", True, False),
		("struct Missing { enum Kind { First, Value }; };", True, True),
		("struct Missing { enum class Value { First }; };", True, True),
		("struct Missing { enum class Kind { Value }; };", True, False)
	):
		codes: dict[Path, str] = {Path("case.cpp"): cpp_code(text)}
		types: set[str]
		members: set[str]
		types, members = declared_symbols(codes, *cpp_type_idx(codes)[:2])
		if ("Missing" in types) != has_type or ("Missing::Value" in members) != has_member:
			found.append(text)
	# 正誤対の食違の返戻
	return found

def comment_structure_violations() -> list[str]:
	"""本文構造の判定の入口・ビュー・結果の形と，工程間の共有を外れる箇所を列挙する
	走査したパスの数 P・対象ファイル数 F・総文字数 L に対して最悪 O(P+F log F+L²)
	戻値：
		設計の不変条件への違反の一覧
	送出例外：
		OSError: 参照するファイルの読書き又は子プロセスの起動が失敗する場合
		UnicodeDecodeError: 読み込んだファイルを指定の文字コードで解釈出来ない場合
	"""
	# 読取専用のビューのフィールドと公開関数の照合
	path: Path = SRC / "Util/CommentNormalizer.hpp"
	text: str = cpp_code(path.read_text(encoding="UTF-8"))
	found: list[str] = []
	# ビューは判定する記録と選択したグループの位置と記録毎のドキュメントか・グループの所属を読取専用で持ち，記法とドキュメント形式の定義（コード例の書式）・本文・順序・所属だけを読取専用の関数で公開する
	view: str = class_body(text, "ReadOnlyCommentView")
	actual_fields: list[tuple[str, tuple[str, ...]]] = [(name, contract_tokens(value)) for name, value in cpp_fields(view)]
	header: str = cpp_code((SRC / "Core/CommentRepository.hpp").read_text(encoding="UTF-8"))
	alias: re.Match[str]|None = re.search(r"using\s+BoolView\s*=([^;]+);", header)
	if not alias or contract_tokens(alias[1]) != contract_tokens("std::ranges::subrange<std::vector<bool>::const_iterator>"):
		found.append("src/Core/CommentRepository.hpp: BoolView が真偽値の列の読取専用の範囲でない")
	if actual_fields != (
		expected_fields := [
			("Records", contract_tokens("std::span<const CommentRecord>")),
			("Selection", contract_tokens("std::span<const size_t>")),
			("HasDocForm", contract_tokens("BoolView")),
			("Groups", contract_tokens("std::span<const Core::CommentGroupId>"))
		]
	):
		found.append(f"{path.relative_to(ROOT)}: ReadOnlyCommentView のフィールドが読取専用の記録の並びと選択位置と所属だけでない")
	getters: list[tuple[str, bool]] = [
		(name, "const" in suffix) for name, _, suffix, _ in contract_methods(re.split(r"\bpublic\s*:", view)[-1]) if name !=
		"ReadOnlyCommentView"
	]
	if (
		sorted(getters) != (expected := [(name, True) for name in ("GetCodeExamples", "GetGroup", "GetOrder", "GetSize", "GetText")])
	):
		found.append(f"{path.relative_to(ROOT)}: ReadOnlyCommentView の公開が記法・本文・順序・所属の読取だけでない")
	# 結果は判定だけが構築し，公開の関数は全て読取専用とする
	result: str = class_body(text, "CommentStructure")
	# 判定結果の構築権と読取専用性の照合
	if re.findall(r"\bfriend\s+class\s+([\w:]+)\s*;", result) != ["CommentNormalizer"]:
		found.append(f"{path.relative_to(ROOT)}: CommentStructure の友が判定の工程だけでない")
	methods: list[MethodContract] = contract_methods(re.split(r"\bpublic\s*:", result)[-1])
	operands: tuple[tuple[str, ...], tuple[str, ...]] = (
		contract_tokens("const CommentStructure &"),
		contract_tokens("CommentStructure &&")
	)
	constructors: list[tuple[tuple[str, ...], ...]] = [args for name, args, _, _ in methods if name == "CommentStructure"]
	if not any(
		name == "CommentStructure" and not args for name, args, _, _ in contract_methods(re.split(r"\bpublic\s*:", result)[0])
	) or constructors != [(operand,) for operand in operands]:
		found.append(f"{path.relative_to(ROOT)}: CommentStructure の構築権が判定の工程に限定されて居ない")
	for operand in operands:
		if not any(name == "operator=" and args == (operand,) and "delete" in suffix for name, args, suffix, _ in methods):
			found.append(f"{path.relative_to(ROOT)}: CommentStructure の代入が削除されて居ない")
	for name, _, suffix, _ in methods:
		if name not in ("CommentStructure", "operator=") and "const" not in suffix:
			found.append(f"{path.relative_to(ROOT)}: CommentStructure の公開関数 `{name}` が読取専用でない")
	# 判定の入口は仮引数名でなく，ビュー・結果・修飾の型で照合する
	inspections: list[MethodContract] = [
		item for item in contract_methods(class_body(text, "CommentNormalizer")) if item[0] == "Inspect"
	]
	view_arg: tuple[str, ...] = contract_tokens("const ReadOnlyCommentView &")
	prior_arg: tuple[str, ...] = contract_tokens("const CommentStructure *")
	if (
		len(inspections) != 1 or inspections[0][1] not in ((view_arg,), (view_arg, prior_arg)) or
		inspections[0][3] != ("static", "CommentStructure")
	):
		found.append(f"{path.relative_to(ROOT)}: Inspect が読取専用のビューだけを受ける判定の入口でない")
	# 投影・同期・配置・静的解析は同じ判定を共有する（投影は `Inspect` が読むグループの所属に要る間隙を同じ判定で照合する）
	for stage, read in SHARED_READS:
		if not any(read.search(cpp_code(src.read_text(encoding="UTF-8"))) for src in sources() if src.stem.startswith(stage)):
			found.append(f"{stage} がコメントの判定を共有して居ない ({read.pattern})")
	# 違反の一覧の返戻
	return found

def is_short_circuit(node: Node) -> bool:
	"""ノードが条件演算子又は論理演算子の式かを返す
	子の数 C に対して O(C)
	引数：
		node: C++ の構文木のノード
	戻値：
		選ばない側・短絡した側を持つ式なら真
	"""
	# 式の種類の判定の返戻
	return (
		node.type == "conditional_expression" or
		node.type == "binary_expression" and any(child.kind == "U" and child.type in SHORT_CIRCUITS for child in node.children)
	)

def conditional_await_offsets(code: str) -> list[int]:
	"""条件演算子・論理演算子と同じ式に置いた `co_await` の位置を返す
	GCC は其の式の `co_await` を選ばない側・短絡した側でも評価し，組立を重ねる
	制御文の条件の外の本文の `co_await` は，条件の演算子と別の式として扱う
	`co_await` の被演算子の初期化子・実引数の中の演算子は，待機より先に評価される為に対象外とする
	ソースの文字数 L・ノード数 N に対して O(L+N)（パーサーの実行時間を除く）
	引数：
		code: C++ のソース
	戻値：
		違反する `co_await` の位置の一覧
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		ValueError: 構文木に構文のエラーが在り，条件の範囲を確認出来ない場合
		subprocess.TimeoutExpired: 解析が制限時間内に完了しない場合
	"""
	# 外側の短絡の有無を伴う走査（式の中の文はラムダの本体だけで，本体は外側の式と別に評価する）
	found: list[int] = []
	pending: list[tuple[Node, bool]] = [(root, False) for root in reversed(parse_dump(dump_ast(code, "cpp"), code))]
	while pending:
		node: Node
		is_guarded: bool
		node, is_guarded = pending.pop()
		if node.type in ("ERROR", "MISSING"):
			raise ValueError(f"syntax error at {node.start}")
		if node.type == "compound_statement":
			is_guarded = False
		if node.type == "co_await_expression":
			# 括弧だけを挟んで待機する条件式も，待機と同じ式に含める
			operand: Node = Node.get_named_children(node)[-1]
			while operand.type == "parenthesized_expression":
				operand = Node.get_named_children(operand)[0]
			if is_guarded or is_short_circuit(operand):
				found.append(node.start)
		is_guarded = is_guarded or is_short_circuit(node)
		pending.extend((child, is_guarded) for child in reversed(node.children))
	# 違反する待機の位置の返戻
	return found

def conditional_await_self_check() -> list[str]:
	"""条件式の中の `co_await` の判定を，手で定めた正誤の組で照合する
	固定の入力の総文字数 L に対して O(L)（パーサーの実行時間を除く）
	戻値：
		期待と異なる入力の一覧
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		ValueError: 固定の入力に構文のエラーが在る場合
		subprocess.TimeoutExpired: 解析が制限時間内に完了しない場合
	"""
	# 文と，其の中の違反する `co_await` の順番の一覧
	cases: tuple[tuple[str, list[int]], ...] = (
		("Piece = IsNamed ? co_await Take(State, Child) : co_await Leaf(Child);", [0, 1]),
		("Expand = Expand || Named(Child) && (co_await Get(State, Child))->HasBreak;", [0]),
		("bool X = Ready and co_await Task;", [0]),
		("bool X = co_await Task or Ready;", [0]),
		("bool X = co_await (Ready ? First() : Second());", [0]),
		("co_return co_await Generic(State, Id, A || B, C ? D : E);", []),
		("bool X = co_await Tasks[Ready ? Good : Bad];", []),
		("bool X = co_await Box{Ready && Flag};", []),
		("if(A && (co_await Get(State, Child))->HasBreak) return;", [0]),
		("if(A && B) Piece = co_await Take(State, Child); else Piece = co_await Leaf(Child);", []),
		("if(auto X = co_await Get(); X && Ready) Use(X);", []),
		("if(auto X = co_await Get() && Ready; X) Use(X);", [0]),
		("for(auto X = co_await Get(); X && Ready; ++X) Use(X);", []),
		("for(; Ready; X = co_await Task || Check()) Use(X);", [0]),
		("bool X = Ready && Box{co_await Task}.Value;", [0]),
		("bool X = Box{Ready && Flag}.Value + co_await Task;", []),
		("bool X = Ready && Box{[]{ return co_await First; }}.Value + co_await Second;", [1]),
		("auto F = []{ return co_await Task && Ready; };", [0]),
		("bool X = Ready && [Value = Box{co_await Task}]{ return Value; }();", [0])
	)
	# 起動を１度に纏める為，全ての文を１つの関数に置いた解析と，違反の位置の照合
	code: str = "void F(){\n" + "\n".join(text for text, _ in cases) + "\n}\n"
	actual: set[int] = set(conditional_await_offsets(code))
	found: list[str] = []
	start: int = code.index("\n") + 1
	for text, expected in cases:
		if [idx for idx, match in enumerate(re.finditer("co_await", text)) if start + match.start() in actual] != expected:
			found.append(text)
		start += len(text) + 1
	# 期待と異なる入力の返戻
	return found

def coroutine_condition_violations() -> list[str]:
	"""実装の全てのコルーチンで，条件演算子・論理演算子と同じ式に置いた `co_await` を列挙する
	対象ファイル数 F・総文字数 L に対して O(F log F+L)（パーサーの実行時間を除く）
	戻値：
		違反の位置の一覧
	送出例外：
		OSError: 対象ソースを読めないか，パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		UnicodeDecodeError: 読み込んだファイルを指定の文字コードで解釈出来ない場合
		subprocess.TimeoutExpired: 解析が制限時間内に完了しない場合
	"""
	# コルーチンの条件式の検査
	found: list[str] = []
	for path in sources():
		text: str = path.read_text(encoding="UTF-8")
		if "co_await" not in cpp_code(text):
			continue
		where: Path = path.relative_to(ROOT)
		try:
			found += [
				f"{where}:{text.count(chr(10), 0, offset) + 1}: 条件式の co_await（GCC は選ばない側も評価する）" for offset in conditional_await_offsets(text)
			]
		except ValueError as e:
			found.append(f"{where}: 条件の範囲を確認出来ない: {e}")
	# 違反の位置の返戻
	return found

def reference_fact_sources(root: Path) -> list[str]:
	"""基準側の分岐を持つソースと，別に翻訳する CMake の一覧を照合する
	総ソース長 L・ファイル数 F に対して O(L + F log F)
	引数：
		root: ソースと CMake の登録を持つ作業木
	戻値：
		未登録・不要な登録・重複又は確定不能な一覧の説明
	送出例外：
		OSError: ソース又は CMake の登録を読めない場合
		UnicodeDecodeError: ファイルを UTF-8 として読めない場合
	"""
	# 構築設定に登録した翻訳単位の抽出
	text: str = re.sub(r"(?m)#[^\n]*", "", (root / "CMakeLists.txt").read_text(encoding="UTF-8"))
	lists: list[str] = re.findall(r"\bset\s*\(\s*SHAVEFMT_FACT_SOURCES\b([^)]*)\)", text)
	if len(lists) != 1:
		# 一覧を確定出来ない登録の拒否の返戻
		return ["SHAVEFMT_FACT_SOURCES の定義が１つでない"]
	registered: list[str] = [token.strip("\"") for token in re.split(r"[\s;]+", lists[0].strip()) if token]
	actual: set[str] = {
		path.relative_to(root).as_posix() for path in sorted((root / "src").rglob("*")) if path.suffix in (".cpp", ".hpp") and
		re.search(r"\bShaveFormatRefFacts\b", cpp_code(path.read_text(encoding="UTF-8")))
	}
	found: list[str] = []
	if len(registered) != len(set(registered)):
		found.append("SHAVEFMT_FACT_SOURCES に同じ翻訳単位が重複して居る")
	found.extend("基準側の分岐の翻訳が未登録: " + path for path in sorted(actual - set(registered)))
	found.extend("基準側の分岐を持たない翻訳単位が登録されて居る: " + path for path in sorted(set(registered) - actual))
	# 両側の独立した読取の不一致の返戻
	return found

def reference_sources_self_check() -> list[str]:
	"""翻訳対象の欠落・不要な追加・重複と，コメント・文字列の対照を照合する
	固定したテストケースの総ソース長 L に対して O(L)
	戻値：
		手記述した正誤と異なる入力の一覧
	送出例外：
		OSError: 一時作業木又は登録・ソースを準備出来ない場合
	"""
	# 基準側の翻訳対象の自己検査
	found: list[str] = []
	with TemporaryDirectory(prefix="shavefmt-reference-sources-") as directory:
		root: Path = Path(directory)
		(root / "src").mkdir()
		(root / "src/Fact.cpp").write_text("#if defined(ShaveFormatRefFacts)\nint x;\n#endif\n", encoding="UTF-8")
		(root / "src/Common.cpp").write_text("// ShaveFormatRefFacts\nconst char *x=\"ShaveFormatRefFacts\";\n", encoding="UTF-8")
		for declaration, should_match in (
			("set(SHAVEFMT_FACT_SOURCES src/Fact.cpp)", True),
			("set(SHAVEFMT_FACT_SOURCES \"src/Fact.cpp\")", True),
			("set(SHAVEFMT_FACT_SOURCES)", False),
			("set(SHAVEFMT_FACT_SOURCES src/Common.cpp)", False),
			("set(SHAVEFMT_FACT_SOURCES src/Fact.cpp src/Common.cpp)", False),
			("set(SHAVEFMT_FACT_SOURCES src/Fact.cpp src/Fact.cpp)", False),
			("# set(SHAVEFMT_FACT_SOURCES src/Fact.cpp)", False),
			("set(SHAVEFMT_FACT_SOURCES src/Fact.cpp)\nset(SHAVEFMT_FACT_SOURCES src/Fact.cpp)", False)
		):
			(root / "CMakeLists.txt").write_text(declaration, encoding="UTF-8")
			if bool(reference_fact_sources(root)) == should_match:
				found.append("基準側の翻訳対象の判定が違う: " + declaration)
	# 読取と集合の照合の結果の返戻
	return found

def main() -> int:
	"""設計の不変条件を検査し，違反が有れば非零で終える
	各検査の実行時間の和 T に対して O(T)
	戻値：
		成功なら０，違反又は失敗が有れば非零の終了値
	送出例外：
		OSError: 参照するファイルの読書き又は子プロセスの起動が失敗する場合
		UnicodeDecodeError: 読み込んだファイルを指定の文字コードで解釈出来ない場合
	"""
	# 不変条件の検査と違反の集計
	checks: tuple[tuple[str, list[str]], ...] = (
		("C++ のトークンの読取", cpp_lex_self_check()),
		("型と関数の契約の読取", owner_self_check()),
		("基準側の翻訳対象の自己検査", reference_sources_self_check()),
		("基準側の翻訳対象", reference_fact_sources(ROOT)),
		("条件式の co_await の自己検査", conditional_await_self_check()),
		("条件式の co_await", coroutine_condition_violations()),
		("権限と情報の境界の自己検査", name_rule_self_check()),
		(
			"権限と情報の境界",
			[
				problem for path in sources() for problem in
				name_rule_violations(path.relative_to(SRC).as_posix(), path.read_text(encoding="UTF-8"))
			]
		),
		("中核の工程の取込", core_input_violations(SRC)),
		("配置計画の権限", placement_plan_violations()),
		("出力の構築経路", construction_violations()),
		("所有領域のコメントの分離", owned_region_violations()),
		("本文構造の共通判定", comment_structure_violations()),
		("宣言した名前の読取", declared_symbol_self_check()),
		("引用した名前の宣言", citation_violations())
	)
	total: int = 0
	for name, failures in checks:
		total += len(failures)
		for failure in failures:
			print(f"FAIL design invariant [{name}]: {failure}", file=sys.stderr)
	print(f"design invariants: {len(checks)} checks, {total} violations")
	# 違反が有れば非零の返戻
	return 1 if total else 0

if __name__ == "__main__":
	sys.exit(main())
