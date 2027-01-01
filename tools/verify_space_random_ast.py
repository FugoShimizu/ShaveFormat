#! /usr/bin/env python3
# 構文木の不変条件付の空白変異の退行検査
# トークン間の空白・改行・空行を変異させ，構文木の親子関係とトークン値が元と一致したケースだけ採用する
# プリプロセッサーディレクティブの行内は空白の量だけを変異させ，コメント・文字列・先頭インデントは変更しない
# 使方：
# python3 tools/verify_space_random_ast.py # 全言語
# python3 tools/verify_space_random_ast.py typescript tsx ruby # 言語の指定
from __future__ import annotations

from cpp_lex import CPP_NUMBER
from dump_batch import dump_source
from format_batch import format_batch, Formatted
from semantic_core import DUMPAST, FMT, has_error, Node, parse_dump, ROOT
from verify_case_variants import match_rust_char_literal

import ast
import json
import random
import re
import subprocess
import sys

from pathlib import Path
from typing import TypeAlias

# 空白変異テストの実行条件
WIDTHS: tuple[str, ...] = "64", "0" # 比べる行幅（`0` は無制限）
TARGET_OK: int = 20
MAX_ATTEMPTS: int = 2000
SEED: int = 20260423
Fingerprint: TypeAlias = tuple[str, str, str | None, int]

# １行の要求毎に，構文木の種別の並びを１行で返す Node.js の処理（構文エラーが在れば空の行）
SHAPE_SERVER: str = r"""
const ts = require("./vscode-extension/node_modules/typescript");
const KINDS = { ".js": ts.ScriptKind.JS, ".ts": ts.ScriptKind.TS, ".tsx": ts.ScriptKind.TSX };
require("node:readline").createInterface({ input: process.stdin }).on(
	"line",
	line => {
		const { code, ext } = JSON.parse(line);
		const tree = ts.createSourceFile("input" + ext, code, ts.ScriptTarget.Latest, true, KINDS[ext]);
		const parts = [];
		const pending = tree.parseDiagnostics.length ? [] : [tree];
		while(pending.length) {
			const node = pending.pop();
			const children = node.getChildren(tree);
			parts.push(node.kind + ":" + children.length);
			for(let i = children.length - 1; i > -1; --i) pending.push(children[i]);
		}
		process.stdout.write(parts.join(" ") + "\n");
	}
);
"""

# 共通の乱数ジェネレーターを全テストケースで継続して使う為にテストケースの順を保つ
CASES: list[tuple[str, str, str, str]] = [
	("c", ".c", "c_like", "int f(int a, int b) { int x = a + b; if(x > 10) return x; return x * 2; }\n"),
	(
		"cpp",
		".cpp",
		"c_like",
		"#include <vector>\nstruct A : B { int f(const std::vector<int> &v) { if(v.empty()) return 0; return v[0] + 1; } };\n"
	),
	(
		"csharp",
		".cs",
		"c_like",
		"using System; class C { static string F(object x) { if(x is int y) return y.ToString(); return (x as string) ?? \"\"; } }\n"
	),
	("java", ".java", "c_like", "class C { static int f(int a, int b) { if(a > b) return a + b; return a - b; } }\n"),
	("go", ".go", "go", "package p\nfunc f(a int, b int) []int { if a > b { return []int{a + b} }\nreturn []int{a - b} }\n"),
	("rust", ".rs", "rust", "fn f(a: i32, b: i32) -> Option<i32> { if a > b { Some(a + b) } else { None } }\n"),
	("kotlin", ".kt", "c_like", "fun f(a: Int, b: Int): Int { return if(a > b) a + b else a - b }\n"),
	("kotlin-ctor", ".kt", "c_like", "class A(val constructorName: String)\nclass B : A(\"x\")\n"),
	("ruby", ".rb", "hash_line", "def f(a, b)\n  x = a + b\n  if x > 10 then x else x * 2 end\nend\n"),
	("ruby-not", ".rb", "hash_line", "x = not (a and b)\ny = defined? (a)\nclass << obj\nend\n"),
	("python", ".py", "hash_line", "def f(a: int, b: int) -> int:\n    x = a + b\n    return x if x > 10 else x * 2\n"),
	("javascript", ".js", "js_like", "function f(a, b) { const x = a + b; return x > 10 ? x : x * 2; }\n"),
	("typescript", ".ts", "js_like", "function f<T>(x: T | null, y: number): T | number { return (x as T) ?? y; }\n"),
	(
		"tsx",
		".tsx",
		"js_like",
		"export default function C(props: { x: string | null }): JSX.Element { return <div>{props.x ?? \"\"}</div>; }\n"
	),
	("json", ".json", "json", "{\"a\": [1, 2, 3], \"b\": {\"c\": true, \"d\": null}}\n"),
	("html", ".html", "html", "<div class=\"x\"><span data-x=\"1\"></span><br /></div>\n"),
	(
		"css",
		".css",
		"css",
		".a, .b { color: red; margin: 0 auto; } @media screen and (min-width: 10px) { .a { padding: 1px 2px; } }\n"
	),
	("swift", ".swift", "c_like", "func Sum(_ x: Int, _ y: Int) -> Int { return (x + y) * 2 }\n"),
	("php", ".php", "c_like", "<?php\nfunction Sum($x, $y) { return ($x + $y) * 2; }\n"),
	("scss", ".scss", "css", "$c: red; .a { color: $c; margin: 0 auto; }\n"),
	("c-directive", ".c", "c_like", "#define S(x) # x\n#define J(a, b) a ## b\n# if defined(A) && B > 1\nint n;\n#endif\n"),
	("cpp-directive", ".cpp", "c_like", "#define S(...) # __VA_ARGS__\n#define F(x) S(x) + x\n"),
	("csharp-directive", ".cs", "c_like", "#region # a b\nclass C { int x; }\n#endregion # a b\n")
]

def is_word(char: str) -> bool:
	"""英数字又は下線か判定する
	引数：
		char: 対象文字
	戻値：
		語の構成文字か
	"""
	# 単語文字判定の返戻
	return char.isalnum() or char == "_"

def mutate_run(
	rng: random.Random,
	text: str,
	i: int,
	is_newline_terminated: bool,
	is_directive: bool,
	is_css: bool
) -> tuple[str, int]:
	"""指定位置から続く空白と改行を変異させる
	指定位置以後の文字数 L に対して O(L)
	引数：
		rng: 乱数ジェネレーター
		text: 原文
		i: 開始位置
		is_newline_terminated: 改行で文が終わる言語か
		is_directive: 改行で終わるディレクティブの行内か
		is_css: 語に接する開き括弧が関数のトークンに為る CSS か
	戻値：
		変異後の文字列と並びの終端位置
	"""
	# 連続空白の終端と両端トークンの取得
	j: int = i
	while j < len(text) and text[j] in " \t\n":
		j += 1
	prev: str = text[i - 1] if i else ""
	following: str = text[j] if j < len(text) else ""
	# ディレクティブのトークン間の空白の有無は保つ対象の為，量だけを変える
	count: int = (
		rng.randint(1, 3) if
		is_directive or prev and following and is_word(prev) and (is_word(following) or is_css and following == "(") else
		rng.randint(0, 3)
	)
	# ディレクティブの行内と，自動のセミコロンを生むトークンの後へは元に無い改行を加えず，文の区切を変えない
	breaks: list[str] = (
		[] if
		is_directive or
		is_newline_terminated and "\n" not in text[i:j] and (is_word(prev) or prev in ")]}\"'`" or text[i - 2:i] in ("++", "--")) else
		["\n", "\n\n", "\n\t"]
	)
	# 乱数の添字に対応する候補の順を保った，変異後の文字列と終端位置の返戻
	return rng.choice(12 * [text[i:j] if "\n" in text[i:j] else " " * count] + breaks), j

def mutate_spaces(rng: random.Random, text: str, mode: str) -> tuple[str, int]:
	"""トークン間の空白と改行を変異させる
	原文の長さ N に対し O(N)
	引数：
		rng: 乱数ジェネレーター
		text: 原文
		mode: 変異方法
	戻値：
		変異後の原文と変異数
	"""
	# トークン状態と変異数の初期化
	output: list[str] = []
	i: int = 0
	n: int = len(text)
	changes: int = 0
	state: str = "code"
	quote: str = ""
	line_end: int = -1
	indent_end: int = 0
	is_preproc: bool = False
	while i < n:
		# 飛び越えた行も１度だけ読み，改行文字は其の前の行へ所属させる
		while i > line_end:
			line_start: int = line_end + 1
			line_end = text.find("\n", line_start)
			if line_end < 0:
				line_end = n
			indent_end = line_start
			while indent_end < line_end and text[indent_end] in " \t":
				indent_end += 1
			is_preproc = mode == "c_like" and indent_end < line_end and text[indent_end] == "#"
		char: str = text[i]
		next_char: str = text[i + 1] if i + 1 < n else ""
		# 現在のトークン状態に応じた変異
		match state:
			case "code":
				# 前処理行の終端と行頭インデントの保持
				if (
					is_preproc and char == "\n" or
					mode in {"c_like", "css", "go", "hash_line", "html", "js_like", "json", "rust"} and char == " " and i < indent_end
				):
					output.append(char)
					i += 1
					continue
				# 桁区切を引用符と読まず，数値を１度で通過する
				if mode in {"c_like", "go", "rust"} and (char.isdigit() or char == "." and next_char.isdigit()):
					end: int = CPP_NUMBER.match(text, i).end()
					output.append(text[i:end])
					i = end
					continue
				# コメントと文字列への遷移
				if mode in {"c_like", "go", "js_like", "rust"} and char == "/" and next_char == "/":
					state = "line_comment"
					output += [char, next_char]
					i += 2
					continue
				if mode in {"c_like", "css", "go", "js_like", "rust"} and char == "/" and next_char == "*":
					state = "block_comment"
					output += [char, next_char]
					i += 2
					continue
				if mode == "hash_line" and char == "#":
					state = "line_comment"
					output.append(char)
					i += 1
					continue
				if mode == "html" and text.startswith("<!--", i):
					state = "html_comment"
					output += list("<!--")
					i += 4
					continue
				# ライフタイム・ラベルの開始は引用状態へ移らず，後続のコメントを保護する
				if mode == "rust" and char == "'" and not match_rust_char_literal(text, i):
					output.append(char)
					i += 1
					continue
				if char in ("\"", "'"):
					quote = char
					state = "string"
					output.append(char)
					i += 1
					continue
				# 通常空白列の変異
				if char in " \t\n":
					replacement: str
					j: int
					replacement, j = mutate_run(rng, text, i, mode == "go", is_preproc, mode == "css")
					output.append(replacement)
					if replacement != text[i:j]:
						changes += 1
					i = j
					continue
				output.append(char)
				i += 1
				continue
			case "line_comment":
				# 行コメント終端でのコード状態復帰
				output.append(char)
				i += 1
				if char == "\n":
					state = "code"
				continue
			# ブロックコメント終端でのコード状態復帰
			case "block_comment":
				output.append(char)
				i += 1
				if char == "*" and next_char == "/":
					output.append(next_char)
					i += 1
					state = "code"
				continue
			# HTML コメント終端でのコード状態復帰
			case "html_comment":
				output.append(char)
				i += 1
				if text.startswith("-->", i - 1):
					output += list(text[i:i + 2])
					i += 2
					state = "code"
				continue
			# 文字列終端でのコード状態復帰
			case "string":
				output.append(char)
				i += 1
				if char == "\\" and i < n:
					output.append(text[i])
					i += 1
					continue
				if char == quote:
					state = "code"
				continue
	# 変換後テキストと変更数の返戻
	return "".join(output), changes

def space_mutation_self_check() -> list[str]:
	"""保護領域・行の切替と変異の結果を確かめる
	ケースの本文の総文字数 B に対して O(B)
	戻値：
		本文・変異数が契約と食い違うケース
	"""
	# 同じ本文と変異した本文の区別
	cases: list[tuple[str, str, str, int]] = [
		("c_like", "   x;", "   x;", 0),
		("c_like", "  #define X \"a b\"\n  x;", "  #define  X \"a b\"\n  x;", 1),
		("c_like", "  /* a\n b */x;", "  /* a\n b */x;", 0),
		("c_like", "  \"a b\\\" c\";// d e\n", "  \"a b\\\" c\";// d e\n", 0),
		("hash_line", "  # a b\n  x;", "  # a b\n  x;", 0),
		("html", "  <!-- a\n b -->x;", "  <!-- a\n b -->x;", 0),
		("js_like", "  // a b\n  x;", "  // a b\n  x;", 0),
		("c_like", "  x y", "  x\ny", 1),
		("go", "  x y", "  x  y", 1),
		("rust", "<'a>// it's kept\n", "<'a>// it's kept\n", 0),
		("rust", "<'a>x y", "<'a>x\ny", 1),
		("rust", "b' ';// it's kept\n", "b' ';// it's kept\n", 0),
		("css", "and (a)", "and\n(a)", 1)
	]
	found: list[str] = []
	for mode, text, expected, count in cases:
		if mutate_spaces(random.Random(0), text, mode) != (expected, count):
			found.append(f"{mode}: 保護領域・行の切替・変異が変わった")
	# 不一致の返戻
	return found

def run_fmt(contents: list[str], ext: str, width: str) -> list[str]:
	"""同じ拡張子の原文を１回の起動で整形する
	原文の総文字数 L・フォーマッターの実行時間 T に対して O(L+T)
	引数：
		contents: 原文の並び
		ext: 拡張子
		width: 行幅
	戻値：
		原文の順の整形結果
	送出例外：
		RuntimeError: フォーマッターが見送か失敗を通知した場合
		OSError: フォーマッターを起動出来ない場合
	"""
	# 指定した拡張子での整形と通知の確認
	results: list[Formatted] = format_batch(
		str(FMT),
		[content.encode() for content in contents],
		"typescriptreact" if ext == ".tsx" else ext.lstrip("."),
		["--chars", width, "--no-lint", "--fail-on-skip"]
	)
	for result in results:
		if any(message.startswith(("Error: ", "[skip]")) for message in result.messages):
			raise RuntimeError(f"format failed {ext}: {result.messages}")
	# 整形結果の返戻
	return [result.output.decode() for result in results]

def fingerprint(roots: list[Node]) -> tuple[Fingerprint, ...]:
	"""全ノードの親子関係と葉のテキストを先行順の指紋へ変える
	子の数を含め，ネストした組の比較で呼出スタックを使わない
	１つの葉と為るディレクティブの本体は，空白の量の違いを除く
	ノード数 N に対して O(N)
	引数：
		roots: 最上位のノードの並び
	戻値：
		構造と葉のテキストを保持した指紋
	"""
	# ノードの親子関係と葉のテキストの指紋化
	pending: list[Node] = list(reversed(roots))
	parts: list[tuple[str, str, str|None, int]] = []
	while pending:
		node: Node = pending.pop()
		text: str|None = None if node.children else node.text
		if text and (node.type == "preproc_arg" or node.type.startswith("#")):
			text = " ".join(text.split())
		parts.append((node.kind, node.type, text, len(node.children)))
		pending.extend(reversed(node.children))
	# 子の数を含めて構造を保持した先行順の指紋の返戻
	return tuple(parts)

def ast_types(content: str, ext: str) -> tuple[Fingerprint, ...]:
	"""全ノードの親子関係とトークン値を保持した指紋を得る
	外部解析を除き，ダンプ文字数 B とノード数 N に対し O(B + N)
	引数：
		content: 原文
		ext: 拡張子
	戻値：
		構文木の指紋
	送出例外：
		RuntimeError: dumpast が異常終了した場合
		ValueError: AST ダンプが不正な場合
		OSError: dumpast を起動出来ない場合
		json.JSONDecodeError: 読み込んだ内容が有効な JSON でない場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
	"""
	# 構文木の取得と解析エラーの除外
	roots: list[Node] = parse_dump(dump_source(DUMPAST, (), content, ext.lstrip(".")))
	if has_error(roots):
		# 不正構文を採用しない事の返戻
		return ()
	# 構文木の指紋の返戻
	return fingerprint(roots)

def typescript_shape(server: subprocess.Popen[str], content: str, ext: str) -> str:
	"""TypeScript の処理系で構文木の種別の並びを得る
	外部解析を除き，ノード数 N に対して O(N)
	引数：
		server: 続けて要求を受ける `SHAPE_SERVER` のプロセス
		content: 原文
		ext: 拡張子
	戻値：
		先行順の種別と子の数の並び（構文エラーが在れば空）
	送出例外：
		RuntimeError: 処理系が応答せずに終わった場合
		OSError: 処理系へ書き込めない場合
	"""
	# １行の要求と応答
	server.stdin.write(json.dumps({"code": content, "ext": ext}) + "\n")
	server.stdin.flush()
	if not (shape := server.stdout.readline()):
		raise RuntimeError("TypeScript parser stopped")
	# 種別の並びの返戻
	return shape.strip()

def select_mutations(
	rng: random.Random,
	case: tuple[str, str, str, str],
	server: subprocess.Popen[str]
) -> tuple[list[str], int]:
	"""構文木が元と一致する空白変異を，決まった数だけ集める
	各試行の最大回数 A・解析の最大時間 T に対して O(AT)
	引数：
		rng: 乱数ジェネレーター
		case: 名前・拡張子・変異の方法・原文の組
		server: 続けて要求を受ける `SHAPE_SERVER` のプロセス
	戻値：
		採用した変異と，除いた変異の数
	送出例外：
		RuntimeError: 基準入力が不正，又は外部解析が失敗した場合
		ValueError: AST ダンプが不正な場合
		OSError: 外部処理の起動が失敗した場合
	"""
	# 基準の構文木の取得
	name, ext, mode, src = case
	is_script: bool = ext in {".js", ".ts", ".tsx"}
	baseline: tuple[Fingerprint, ...] = ast_types(src, ext)
	shape: str = typescript_shape(server, src, ext) if is_script else ""
	if not baseline or is_script and not shape:
		raise RuntimeError(f"invalid baseline: {name}")
	accepted: list[str] = []
	skipped: int = 0
	for _ in range(MAX_ATTEMPTS):
		if len(accepted) == TARGET_OK:
			break
		mutated: str
		changes: int
		mutated, changes = mutate_spaces(rng, src, mode)
		# 構文木が変わった変異と，処理系が拒む変異，自動のセミコロンで文の区切が変わった JavaScript 系の変異の除外
		if (
			changes and not (name == "python" and has_python_error(mutated)) and
			not (name == "swift" and has_lopsided_operator(mutated)) and ast_types(mutated, ext) == baseline and
			(not is_script or typescript_shape(server, mutated, ext) == shape)
		):
			accepted.append(mutated)
		else:
			skipped += 1
	# 採用した変異と除いた数の返戻
	return accepted, skipped

def has_python_error(content: str) -> bool:
	"""Python の処理系が原文を拒むか判定する
	原文の文字数 L に対して O(L)
	引数：
		content: 原文
	戻値：
		構文エラーの有無
	"""
	# 処理系の構文解析
	try:
		ast.parse(content)
	except SyntaxError:
		# 拒む事の返戻
		return True
	# 受理する事の返戻
	return False

def has_lopsided_operator(content: str) -> bool:
	"""Swift の二項演算子の片側だけに空白が在るか判定する
	言語の規則で，片側だけに空白の在る演算子は前置・後置の演算子と為り，処理系は二項式として受理しない
	原文の文字数 L に対して O(L)
	引数：
		content: 原文
	戻値：
		片側だけに空白の在る `+`・`*` の有無
	"""
	# 演算子の両側の空白の有無の比較結果の返戻
	return any((before == "") != (after == "") for before, after in re.findall(r"(\s*)[+*](\s*)", content))

def main() -> int:
	"""全言語のスペースランダム化回帰テストを実行する
	言語数 F・各試行の最大回数 A・解析と整形の最大時間 T に対して O(FAT)
	戻値：
		終了コード
	送出例外：
		RuntimeError: 基準入力が不正，又は外部解析・整形が失敗した場合
		ValueError: AST ダンプが不正な場合
		OSError: 外部処理の起動が失敗した場合
	"""
	# 必要な実行ファイルと対象指定の確認
	if not FMT.is_file():
		print(f"missing formatter: {FMT}", file=sys.stderr)
		# 異常終了コードの返戻
		return 1
	if not DUMPAST.is_file():
		print(f"missing dumpast: {DUMPAST}", file=sys.stderr)
		# 異常終了コードの返戻
		return 1
	filters: set[str] = set(sys.argv[1:])
	if filters - {case[0] for case in CASES}:
		print("unknown language filter", file=sys.stderr)
		# 不明な言語選択の失敗の返戻
		return 1
	for failure in space_mutation_self_check():
		print(f"FAIL space lexer self-check: {failure}", file=sys.stderr)
		# 数値・引用の読取の失敗の返戻
		return 1
	rng: random.Random = random.Random(SEED)
	is_all_ok: bool = True
	with subprocess.Popen(
		["node", "-e", SHAPE_SERVER],
		stdin=subprocess.PIPE,
		stdout=subprocess.PIPE,
		text=True,
		encoding="UTF-8",
		cwd=ROOT
	) as server:
		for case in CASES:
			name, ext, _, src = case
			if filters and name not in filters:
				continue
			accepted, skipped = select_mutations(rng, case, server)
			print(f"{name}: accepted={len(accepted)} skipped={skipped}")
			is_all_ok = is_all_ok and len(accepted) == TARGET_OK
			# 行幅毎の，基準の原文と採用した変異の整形結果の比較
			for width in WIDTHS:
				expected, *outputs = run_fmt([src, *accepted], ext, width)
				for mutated, output in zip(accepted, outputs):
					if output != expected:
						print(f"NG chars={width}\ninput: {mutated!r}\nexpected: {expected!r}\ngot: {output!r}")
						is_all_ok = False
	print("ALL_OK" if is_all_ok else "FAILED")
	# 終了コードの返戻
	return 0 if is_all_ok else 1

if __name__ == "__main__":
	sys.exit(main())
