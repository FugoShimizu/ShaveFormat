#! /usr/bin/env python3
"""経路の分離・コメント非依存・空行の不変性の検査（整形仕様 2.2, 12.1）
観測付のフォーマッターは常に，構文・中間表現・選択・アンカーの対応・配置の観測を標準エラーへ出す
`[layout]` のテキストはバイト毎の１６進で表す
此の観測は整形結果・検証・分類を変えない
コメントを変えた入力は此処で用意し，観測付の同じ入口を通して中核の出力を比べる
各テストケースに就いて次を確かめる
中核工程へコメントノードが渡った不具合の失敗と，空行の不変性の違反が無い
通常コメントを除き，構文の属性を残した入力でも，同じ中核の出力に為る
独立した行コメントの本文を長くした入力でも中核の出力が変わらない
行末・文中のコメントの直前・直後のコメントでないトークンが入力と出力で対応し，整形仕様 8.5 が定める位置へだけ動く（独立コメントは `verify_case_variants.py` が照合する）
トークンの対応だけで決まらない位置は，入力の構文から整形仕様 8.1, 8.2, 8.5.3, 8.6 が定める位置を求めて照らす
加えて，次の行に作用するディレクティブ・ドキュメント化のタグ・エンコーディング宣言・フォーマッター向のタグを普通の注記と入れ替えた雛形で，中核の出力が一致し，整形結果は其れへ空でないコメントの行を足しただけである事を確かめる
使方：`python3 tools/verify_comment_separation.py [フォーマッター]`
"""

from __future__ import annotations

from format_batch import format_batch, Formatted
from golden_settings import read_settings, REJECTIONS

from semantic_core import (
	AUXILIARY_PARSERS,
	AuxiliaryParser,
	AuxiliaryUnconfirmed,
	dump_ast,
	is_comment,
	is_inline_comment_placeable,
	line_end_comment_problem,
	Node,
	parse_dump,
	source_leaves,
	SPEC_DECLARATORS,
	tree_parents,
	UNCHECKED_POSITIONS,
	unlabeled_start
)

from semantic_tables import DOC_BODIES, EMPTY_STATEMENT_LISTS, HEADED_STATEMENTS, LANGS, TRANSFORM_SEQUENCES
from verify_case_variants import BATCH, blocked_lines, JOBS, OPENERS, quoted_key, Region, regions, Token, token_sentence_keys

import difflib
import functools
import itertools
import json
import re
import subprocess
import sys
import concurrent.futures

from bisect import bisect_left, bisect_right
from pathlib import Path
from typing import Iterator, NamedTuple
from collections.abc import Callable
from html.parser import HTMLParser

# 検査のパスと実行設定
ROOT: Path = Path(__file__).resolve().parent.parent
GOLDEN: Path = ROOT / "test_data/golden"
LAYOUT_PREFIX: str = "[layout] "
# 前又は後のトークンへ空白無で接する囲みと，括弧の内側へ区切の空白１つを置いて接する囲み（除くとトークンが繋がる境界へ置いたコメント，整形仕様 5.3.3，5.6，8.5.3）
JOINT_COMMENT: re.Pattern[bytes] = re.compile(rb"(?:\S|[(\[{] )/\*(?:[^*]|\*(?!/))*\*/|/\*(?:[^*]|\*(?!/))*\*/(?:\S| [)\]}])")
# 改行を含む囲みが直ぐ後に続く `await`（JavaScript 系では囲みの中の改行も行の終わりで，囲みを除くと `await` の読みが変わる）
AWAIT_LINE_BREAK: re.Pattern[bytes] = re.compile(rb"\bawait[ \t]*/\*(?:[^*\n]|\*(?!/))*\n")
# 行コメントの記号（本文を長くする変異に使う，行コメントを持つ言語だけ）
LINE_MARKERS: dict[str, bytes] = {lang: openers[0].encode() for lang, openers in OPENERS.items() if openers[0] in ("#", "//")}
# HTML の子の JavaScript に使う行コメントの記号
LINE_MARKERS["html"] = b"//"
# 整形が補い又は除く区切・括弧のトークン（整形仕様 6.2，6.4，6.5，コメントの直前・直後の照合に使わない）
UNSTABLE_TOKENS: tuple[str, ...] = ",", ";", "(", ")", "[", "]", "{", "}"
# 文中コメントの後に在れば，アンカーを直前のトークンで終わる構文とする区切・閉じのトークン（整形仕様 8.2）
CLOSING_TOKENS: tuple[str, ...] = "#endif", ")", ",", ";", "]", "end", "}"
# 文・宣言を並べる構文
STATEMENT_LISTS: frozenset[str] = DOC_BODIES | EMPTY_STATEMENT_LISTS | TRANSFORM_SEQUENCES
# 本文へ足す語（行幅を超える長さでコードの折返がコメントに依らない事も確かめる）
SUFFIX: bytes = b" variant" * 20

# 行幅を超える本体（コメントが折返・インデントを動かさない事を確かめる，短い本体では折返が起きず検査を擦り抜ける）
LONG_JS: str = (
	"const value = computeSomethingWithAVeryDescriptiveName(1111111, 2222222, 3333333, 4444444, "
	"5555555, 6666666, 7777777, 8888888, 999);"
)

LONG_C: str = (
	"int compute(int aaaaaaaa, int bbbbbbbb, int cccccccc, int dddddddd, int eeeeeeee, int ffffffff, " "int gggggggg) { return 0; }"
)

# 言語・本体の雛形（`{}` へコメントを差し込む）・差し込むコメントの並び
# 各注記列の先頭を基準の配置と比較する為に内側の順を保つ
CONTENT_GROUPS: tuple[tuple[str, str, tuple[str, ...]], ...] = (
	("c", "{}\n#include <stdio.h>\nint   x;\nint   y;\n", ("// note", "//go:build linux", "/* note */", "/** doc */")),
	("c", "{}\n" + LONG_C.replace("{", "{{").replace("}", "}}") + "\n", ("// note", "/* note */", "/** doc */")),
	("cpp", "{}\n#include <cstdio>\nint   x;\n", ("// note", "//go:build linux", "/** doc */")),
	("csharp", "{}\nclass C {{ int F() {{ return 1; }} }}\n", ("// note", "/// <summary>x</summary>")),
	("java", "{}\nclass C {{ int f() {{ return 1; }} }}\n", ("// note", "/** doc */")),
	("go", "{}\npackage p\n\nfunc f() int {{ return 1 }}\n", ("// note", "//go:build linux", "//go:embed x", "//go:generate cmd")),
	(
		"rust",
		"{}\nfn f() -> i32 {{ 1 }}\n",
		("// note", "/* note */", "/// note", "//! note", "/** note */", "/*! note */", "//// note", "/*** note */")
	),
	("swift", "{}\nfunc f() -> Int {{ return 1 }}\n", ("// note", "/// doc")),
	("php", "<?php\n{}\n$a = 1;\n$b = 2;\n", ("// note", "/* note */", "/** doc */", "# note")),
	("javascript", "{}\nconst a = 1;\nfunction f() {{ return a; }}\n", ("// note", "// @ts-ignore", "/*#__PURE__*/")),
	("javascript", "{}\n" + LONG_JS + "\n", ("// note", "/* note */", "/*#__PURE__*/")),
	(
		"typescript",
		"{}\nconst a = 1;\nfunction f() {{ return a; }}\n",
		("// note", "// @ts-ignore", "// @ts-expect-error", "/*#__PURE__*/", "/** @type {{number}} */")
	),
	("typescript", "{}\n" + LONG_JS + "\n", ("// note", "/* note */", "// @ts-ignore", "// @ts-expect-error", "/*#__PURE__*/")),
	("ruby", "{}\nx = 1\ny = 2\n", ("# note", "# frozen_string_literal: true", "# encoding: utf-8")),
	("python", "{}\nx = 1\ny = 2\n", ("# note", "# type: ignore", "# -*- coding: utf-8 -*-"))
)

# 埋込の対照入力と，入力の値から手で定めた JavaScript の結果（整形したテキストの期待値ではない）
class EmbeddedCase(NamedTuple):
	name: str
	plain: str
	commented: str
	marker: str
	expected: str|None # JavaScript の JSON 値（CSS と空の子は `None`）

# 同じ投影済の構文を持つ対だけを比較し，コメント内の改行で文境界の異なる物は別の対とする
EMBEDDED_GROUPS: tuple[EmbeddedCase, ...] = (
	EmbeddedCase("empty-script", "<script></script>", "<script>// 子注記\n</script>", "子注記", None),
	EmbeddedCase("empty-style", "<style></style>", "<style>/* 子注記 */</style>", "子注記", None),
	EmbeddedCase(
		"inline",
		"<script>globalThis.result=1+2;</script>",
		"<script>globalThis.result=1/* 文中 */+2;\t\t// 行末\n</script>",
		"文中",
		"3"
	),
	EmbeddedCase(
		"document",
		"<script>const o={value:7};globalThis.result=o.value;</script>",
		"<script>const o={\n/** 値の意味 */\nvalue:7};globalThis.result=o.value;</script>",
		"値の意味",
		"7"
	),
	EmbeddedCase(
		"verbatim-tab",
		"<div><script>const s=String.raw`A\n\tB  \n`;globalThis.result=Array.from(s,c=>c.codePointAt(0));</script></div>",
		"<div><script>// 逐語注記\nconst s=String.raw`A\n\tB  \n`;globalThis.result=Array.from(s,c=>c.codePointAt(0));</script></div>",
		"逐語注記",
		"[65,10,9,66,32,32,10]"
	),
	EmbeddedCase(
		"nested-depth-blank",
		"<div><section><script>function f(){return 3;}const n=3;globalThis.result=f()+n;</script></section></div>",
		"<div><section><script>function f(){return 3;\n// 閉境界\n}const n=3;"
		"globalThis.result=f()+n;\n// 子末尾\n</script></section></div>",
		"閉境界",
		"6"
	),
	EmbeddedCase(
		"wide-call",
		"<script>globalThis.result=Math.max(1111111,2222222,3333333,4444444,5555555,6666666);</script>",
		"<script>globalThis.result=Math.max(1111111,/* 幅注記 */2222222,3333333,4444444,5555555,6666666);</script>",
		"幅注記",
		"6666666"
	),
	EmbeddedCase(
		"return-newline",
		"<script>function f(){return;7;}globalThis.result=f()===undefined;</script>",
		"<script>function f(){return/* 改行注記\n*/7;}globalThis.result=f()===undefined;</script>",
		"改行注記",
		"true"
	),
	EmbeddedCase(
		"return-inline",
		"<script>function f(){return 7;}globalThis.result=f()===undefined;</script>",
		"<script>function f(){return/* 同行注記 */7;}globalThis.result=f()===undefined;</script>",
		"同行注記",
		"false"
	),
	EmbeddedCase(
		"strict-syntax",
		"<script>\"use strict\";globalThis.result=(function(){return this;})()===undefined;</script>",
		"<script>/* 構文注記 */\"use strict\";globalThis.result=(function(){return this;})()===undefined;</script>",
		"構文注記",
		"true"
	),
	EmbeddedCase(
		"same-line-close",
		"<script>let a=1;globalThis.result=a;</script>",
		"<script>let a=1;globalThis.result=a;// 同行注記</script>",
		"同行注記",
		"1"
	),
	EmbeddedCase(
		"between-statements",
		"<script>let a=1;globalThis.result=a;</script>",
		"<script>let a=1;\n// 文間注記\nglobalThis.result=a;</script>",
		"文間注記",
		"1"
	),
	EmbeddedCase("css-declaration", "<style>.a{color:red;}</style>", "<style>.a{/* 宣言前 */color:red;}</style>", "宣言前", None),
	EmbeddedCase("css-compound", "<style>.a.b{color:red;}</style>", "<style>.a/* 選択注記 */.b{color:red;}</style>", "選択注記", None),
	EmbeddedCase("css-descendant", "<style>.a .b{color:red;}</style>", "<style>.a /* 選択注記 */.b{color:red;}</style>", "選択注記", None)
)

# 完成した子を変更せず `Script` として実行する（先頭の削除・インデントの除去・文の追記を行わない）
EMBEDDED_NATIVE: str = r"""
const fs = require("node:fs"), vm = require("node:vm");
const sources = JSON.parse(fs.readFileSync(0, "UTF-8"));
const results = sources.map(source => {
	const context = vm.createContext(Object.create(null));
	try {
		new vm.Script(source).runInContext(context, { timeout: 1000 });
		// 観測した値の返戻
		return { value: JSON.stringify(context.result) };
	} catch(e) {
		// 構文又は実行の失敗の返戻
		return { error: String(e) };
	}
}
);
console.log(JSON.stringify(results));
"""

class EmbeddedParser(HTMLParser):
	"""テストケースの `script` / `style` の本文を，空白・文字参照を変更せず取得する
	テストケースは明示した閉タグを持ち，本文に終了タグの綴りや HTML のエスケープ状態を含まない
	"""

	def handle_data(self: EmbeddedParser, data: str) -> None:
		"""現在の子の本文を控える
		O(1)（テキストを複写せず断片を控える）
		引数：
			self: 本文の断片を保持するパーサー
			data: パーサーが読んだ本文の断片
		"""
		# 子の本文の断片の収集
		if self.tag:
			self.parts.append(data)
		# 終了
		return

	def handle_starttag(self: EmbeddedParser, tag: str, attrs: list[tuple[str, str|None]]) -> None:
		"""埋込の開始タグを控える
		O(1)
		引数：
			self: 埋込の開始を控えるパーサー
			tag: 開始タグの名前
			attrs: パーサーが読んだ属性（本文抽出には用いない）
		"""
		# 埋込の開始タグの登録
		if tag in ("script", "style"):
			self.tag: str = tag
			self.parts: list[str] = []
		# 終了
		return

	def handle_endtag(self: EmbeddedParser, tag: str) -> None:
		"""終了した子の本文を取得列へ加える
		子の本文の文字数 L に対して O(L)
		引数：
			self: 埋込の本文を確定するパーサー
			tag: 終了タグの名前
		"""
		# 閉じた埋込の本文の確定
		if tag == self.tag:
			self.children.append((tag, "".join(self.parts)))
			self.tag: str = ""
		# 終了
		return

	def __init__(self: EmbeddedParser) -> None:
		"""本文を保持するパーサーを初期化する
		O(1)
		引数：
			self: 初期化するパーサー
		"""
		# メンバーの初期化
		super().__init__(convert_charrefs=False)
		self.children: list[tuple[str, str]] = []
		self.tag: str = ""
		self.parts: list[str] = []
		# 終了
		return

def embedded_child(src: bytes) -> tuple[str, str]:
	"""単一の所有領域を持つ HTML テストケースから子の種類と本文を得る
	入力の文字数 L に対して O(L)
	引数：
		src: 原入力又は完成した HTML
	戻値：
		所有するタグの名前と，加工して居ない本文
	送出例外：
		ValueError: 閉じない子，又は子の個数が１でない場合
	"""
	# 完成 HTML からの子の抽出
	parser: EmbeddedParser = EmbeddedParser()
	parser.feed(src.decode("UTF-8"))
	parser.close()
	if parser.tag or len(parser.children) != 1:
		raise ValueError("the embedded child was lost, duplicated or left unclosed")
	# 子の返戻
	return parser.children[0]

def empty_child_problems(child: str, layout: str, marker: str, tag: str) -> list[str]:
	"""空の子へ通常注記だけを置き，注記が独立行に在り，コードの境界と空行が変わらないか調べる
	子の文字数 L に対して O(L)
	引数：
		child: 完成 HTML 内の子の本文
		layout: 同じ子の `CodeOnly` の本文
		marker: 通常注記の本文に置いた識別語
		tag: 所有するタグの名前
	戻値：
		配置又は境界の違反の列
	"""
	# 空のコードと既存の独立行境界の確認（整形仕様 4.2, 8.5, 8.6）
	if layout.strip():
		# コードを持った違反の返戻
		return ["the empty child acquired code"]
	if marker not in child:
		# LF の有無だけでは合法な配置枠を確認出来ない為，通常注記の脱落だけでは違反としない
		# 脱落後のコード不変性の返戻
		return [] if child == layout else ["dropping the ordinary comment changed the empty child"]
	# 開閉のタグが同じ行に在る子では，独立の注記が開始タグの行を終えてから始まる
	if "\n" in layout:
		prefix: str = layout[:layout.rfind("\n") + 1]
		suffix: str = layout.rsplit("\n", 1)[-1]
		if not child.startswith(prefix) or not child.endswith(suffix):
			# 既存の境界が変わった違反の返戻
			return ["the empty child comment changed the existing tag boundaries"]
		child = child[len(prefix):len(child) - len(suffix) if suffix else len(child)]
	elif not child.startswith("\n"):
		# 独立の注記を開始タグの行へ置いた違反の返戻
		return ["the empty child comment stayed on the start tag line"]
	else:
		child = child[1:]
	lines: list[str] = child.splitlines()
	if any(not line.strip() for line in lines):
		# 空行を足した違反の返戻
		return ["the empty child comment introduced a blank line"]
	if child.count(marker) != 1 or len(lines) != 1:
		# 注記の個数又は論理行が変わった違反の返戻
		return ["the empty child comment was duplicated or split"]
	# 此の２テストケースでは，後続する所有要素の閉タグの深さは０
	# 同じ独立種別の合法な記法と，行を終える改行だけの確認
	# 違反の返戻
	return (
		[] if
		re.fullmatch(r"// [^\r\n]+\n" if tag == "script" else r"/\* [^\r\n]+ \*/\n", child) else
		["the empty child has no legal independent comment line"]
	)

def embedded_shape_problems(case: EmbeddedCase, child: str, layout: str, width: str, has_comment: bool) -> list[str]:
	"""確定済の子の境界に対して記法・深さ・空行・幅の契約を照合する
	子の文字数 L に対して最悪 O(L²)（正規表現の照合を含む）
	引数：
		case: 入力から定めた受入条件
		child: 完成 HTML 内の子の本文
		layout: 同じ子の `CodeOnly` の本文
		width: フォーマッターへ指定した幅
		has_comment: テスト側で注記を加えた入力か
	戻値：
		記法・深さ・空行・幅の違反の列
	"""
	# 完成した子の構造の照合の準備
	problems: list[str] = []
	match case.name:
		case "empty-script" | "empty-style":
			if not has_comment:
				# 注記を持たない対照に行を追加しない事の返戻
				return [] if child == layout else ["the empty control changed during composition"]
			# 空の子の保持又は通常注記の合法な脱落の返戻
			return empty_child_problems(child, layout, case.marker, "script" if case.name == "empty-script" else "style")
		# ドキュメントは通常記法へ変換しても脱落を許さず，所有領域の外へ移さない（整形仕様 8.4, 8.5, 9.1）
		case "document" if has_comment:
			if child.count(case.marker) != 1:
				problems.append("the recognised document was lost or duplicated")
			if (
				any("const o" in line and "value" in line for line in layout.split("\n")) and
				not re.search(r"\n(?P<depth>\t*)// 値の意味[^\n]*\n(?P=depth)const o\b", child)
			):
				problems.append("the inline member document was not moved before its owning code line")
		# 文中種別と行末のタブ数（空白を一括削除して比べない）
		case "inline" if has_comment:
			if case.marker in child and not re.search(r"/\* " + case.marker + r"[^*]*\*/", child):
				problems.append("the inline comment changed kind")
			if not re.search(r"\t\t// 行末(?:\n|$)", child) or child.count("行末") != 1:
				problems.append("the trailing comment or its two separating tabs changed")
		# 原入力のネストと後続コード行から定まる絶対深さと，関数・宣言の構文境界に在る１行の空行
		# 関数の閉波括弧は深さ３，所有要素の閉タグは深さ２
		case "nested-depth-blank":
			if not re.search(r"\n\t{3}\}\n\n\t{3}const n\b", child):
				problems.append("the function/declaration blank boundary or its depth changed")
			if has_comment:
				if not re.search(r"\n\t{3}// 閉境界[^\n]*\n\t{3}\}", child) or child.count("閉境界") != 1:
					problems.append("the closing-boundary comment has the wrong depth or owner")
				if not re.search(r"\n\t{2}// 子末尾\n\t{2}$", child) or child.count("子末尾") != 1:
					problems.append("the child-end comment has the wrong depth or owner")
		# コメント無のコードで，狭い幅の折返と無制限を含む同行形を区別する
		case "wide-call":
			if (len([line for line in layout.split("\n") if line.strip()]) > 1) != (width == "32"):
				problems.append("the call did not use the required width-dependent form")
		# 此の２テストケースのセレクターには文字列・エスケープ・囲みのネストが無い為，CSS のコメントトークンだけを読み飛ばす
		# `CodeOnly` 比較には適用しない（整形仕様 5.3，12.1），ブラウザーでの意味は未検証
		case "css-compound" | "css-descendant":
			expected: str = ".a.b" if case.name == "css-compound" else ".a .b"
			for text in child, layout:
				selector: str = re.sub(r"/\*.*?\*/", "", text.partition("{")[0], flags=re.DOTALL)
				if " ".join(selector.split()) != expected:
					problems.append("the compound/descendant selector boundary changed")
	# 違反の返戻
	return problems

def embedded_native_problems(cases: list[tuple[str, str, str]]) -> list[str]:
	"""入力の子と完成 HTML の子を実際の処理系で実行し，入力から定めた結果へ照合する
	テストケース数 F・文字数の和 L・処理系の実行時間 T に対して O(L+FT)
	引数：
		cases: 原入力と完成候補の順に並べた識別名・子の本文・期待する JSON 値
	戻値：
		処理系の失敗又は値の不一致の列
	"""
	# 処理系での子の実行
	# 処理系の失敗も検査失敗として報告し，未実施を成功へ読み替えない
	try:
		result: subprocess.CompletedProcess[str] = subprocess.run(
			["node", "-e", EMBEDDED_NATIVE],
			input=json.dumps([src for _, src, _ in cases]),
			text=True,
			encoding="UTF-8",
			capture_output=True,
			timeout=60, # 処理系での子の実行の上限の秒数
			check=True
		)
		vals: list[dict[str, str]] = json.loads(result.stdout)
	except (OSError, subprocess.SubprocessError, ValueError) as e:
		# 診断を失わない失敗の返戻
		return [f"native JavaScript did not complete: {e}; stderr={getattr(e, 'stderr', None)!r}"]
	if not isinstance(vals, list) or len(vals) != len(cases) or any(not isinstance(val, dict) for val in vals):
		# 不完全な結果の違反の返戻
		return ["native JavaScript returned an incomplete result list"]
	# 手で定めた値の照合に依り，入力と完成候補の双方の意味を確認する
	problems: list[str] = [
		f"{label}: native result {actual!r}, expected {expected}" for (label, _, expected), actual in zip(cases, vals) if actual.get(
			"value"
		) != expected
	]
	for (label, _, _), original, changed in zip(cases[1::2], vals[0::2], vals[1::2]):
		if original.get("value") != changed.get("value"):
			problems.append(f"{label}: native result differs from the input child")
	# 違反の返戻
	return problems

def observations(errors: str) -> tuple[str, ...]:
	"""通知から中核の観測の全行を抜き出す
	通知の長さ B に対して O(B)
	引数：
		errors: フォーマッターの通知
	戻値：
		構文・中間表現・選択・アンカー・配置を含む観測
	"""
	# 中核の観測の通知の抽出
	prefixes: tuple[str, ...] = (
		"[anchors]",
		"[broken]",
		"[embedded]",
		"[ending]",
		"[facts]",
		"[following]",
		"[form]",
		"[format-root]",
		"[format]",
		"[forms]",
		"[fragment]",
		"[kind]",
		"[laidout]",
		"[layout]",
		"[owned-end]",
		"[owned]",
		"[part]",
		"[partition]",
		"[piece]",
		"[placement]",
		"[selection]",
		"[separator]",
		"[syntax]"
	)
	# 中核の観測の返戻
	return tuple(line for line in errors.splitlines() if line.startswith(prefixes))

def syntax_lexemes(errors: str) -> tuple[str, ...]:
	"""通知の構文の観測からトークンの綴りの並びを抜き出す
	通知の長さ B に対して O(B)
	引数：
		errors: フォーマッターの通知
	戻値：
		綴りを持つ構文のノードの綴り（１６進）の並び
	"""
	# 構文の観測の行の最後のフィールド（綴りの無いノードは空）の抽出
	fields: list[list[str]] = [line.split(" ") for line in errors.splitlines() if line.startswith("[syntax]")]
	# 綴りの並びの返戻
	return tuple(field[-1] for field in fields if field[-1])

def is_subsequence(part: bytes, whole: bytes) -> bool:
	"""空白を除いた字の並びが，他方の空白を除いた字の並びの部分列かを返す
	バイト数 B に対して O(B)
	引数：
		part: 部分列か調べる並び
		whole: 元の並び
	戻値：
		部分列なら真
	"""
	# 空白を除いた字の照合
	rest: Iterator[int] = iter(bytes(byte for byte in whole if not chr(byte).isspace()))
	# 部分列かの返戻
	return all(byte in rest for byte in part if not chr(byte).isspace())

class Observation(NamedTuple):
	"""１つの入力の整形と中核の観測"""

	status: int # 失敗なら非零
	output: bytes # 整形結果
	layout: bytes # コメントを置かない中核の出力
	errors: str # 通知と観測の行

def read_observation(result: Formatted) -> Observation:
	"""整形の結果から，中核の出力の観測を取り出す
	出力・通知のバイト数 B に対して O(B)
	引数：
		result: 観測付のフォーマッターの結果
	戻値：
		整形と中核の観測
	送出例外：
		ValueError: 中核の出力の観測の行が１６進のテキストでない場合
	"""
	# 通知からの中核出力の抽出
	lines: list[bytes] = []
	is_embedded: bool = False
	for line in result.messages:
		if line.startswith("[embedded] "):
			is_embedded = line.endswith(" begin")
		elif not is_embedded and line.startswith(LAYOUT_PREFIX):
			lines.append(bytes.fromhex(line[len(LAYOUT_PREFIX):]))
	# 整形結果が改行で終わらず，其の最後の行が中核の出力の最後の行を持つ場合は，中核の出力の最後の行も改行で終えない（末尾改行数を保持する言語の入力の終わりを変えない）
	# 整形結果の最後の行がコメントだけの場合は，中核の出力の最後の行は其の前の改行で終わる行の為に改行を保つ
	layout: bytes = b"".join(line + b"\n" for line in lines)
	if lines and not result.output.endswith(b"\n") and is_subsequence(lines[-1], result.output.rsplit(b"\n", 1)[-1]):
		layout = layout[:-1]
	# 観測の返戻
	return Observation(
		int(any(line.startswith("Error: ") for line in result.messages)),
		result.output,
		layout,
		"\n".join(result.messages)
	)

def observe(binary: str, texts: list[bytes], lang: str, width: tuple[str, ...]) -> list[Observation]:
	"""言語と行幅の同じ入力を纏めて整形し，入力毎の観測を返す
	入力・出力のバイト数 B・フォーマッターの実行時間 T に対して O(B+T)
	引数：
		binary: フォーマッターのパス
		texts: テスト側で用意した入力
		lang: 入力の言語
		width: 行幅の指定を表す引数列
	戻値：
		入力の順の観測
	送出例外：
		OSError: フォーマッターを起動出来ない場合
		ValueError: 中核の出力の観測の行が１６進のテキストでない場合
	"""
	# 入力毎の観測の返戻
	return [read_observation(result) for result in format_batch(binary, texts, lang, ("--no-lint", *width))]

def line_changes(code: list[bytes], lines: list[bytes], marker: bytes) -> tuple[int, list[tuple[int, bytes|None]]]:
	"""既知のコード列へ加えた行と行末コメントを，原文順に１度ずつ対応させる
	両列の総バイト数 B に対して O(B)
	引数：
		code: コメントの無いコードの行列
		lines: コメントの配置後の行列
		marker: 許す行末コメントの記号（空なら行の追加だけ）
	戻値：
		未対応のコード行数と，追加・行末の変更の位置と元行（追加なら `None`）
	"""
	# コード行を消費する前進だけの照合
	pos: int = 0
	changes: list[tuple[int, bytes|None]] = []
	for idx, line in enumerate(lines):
		if pos < len(code) and line == code[pos]:
			pos += 1
		elif (
			marker and pos < len(code) and (original := code[pos].rstrip(b" \t")) and line.startswith(original) and
			line[len(original):].lstrip(b" \t").startswith(marker)
		):
			changes.append((idx, original))
			pos += 1
		else:
			changes.append((idx, None))
	# 対応の残りと追加・変更の返戻
	return len(code) - pos, changes

def lengthen_comments(output: bytes, layout: bytes, marker: bytes) -> bytes|None:
	"""コード列を変えずに，識別した行コメントの本文を長くした入力を返す
	入力・出力のバイト数 B・行数 R に対して最悪 O(B+R²)
	引数：
		output: 通常の出力
		layout: 同じ整形時に観測した `CodeOnly`
		marker: 行コメントの開始記号
	戻値：
		本文を長くした再入力，又は対象の無い場合は `None`
	"""
	# コメントの本文の変異
	# 逐語のコード行との一致を先に扱い，本文中のコメント記号を変異しない
	code: list[bytes] = layout.split(b"\n")
	lines: list[bytes] = output.split(b"\n")
	remaining: int
	changes: list[tuple[int, bytes|None]]
	remaining, changes = line_changes(code, lines, marker)
	if remaining:
		# 文中のコメントを持つ行は元のコード行と一致しない為，一致する行の並びの間毎に対応させ，其の後のコード行をコメントと読まない
		changes = []
		code_pos: int = 0
		line_pos: int = 0
		for block in difflib.SequenceMatcher(None, code, lines, autojunk=False).get_matching_blocks():
			changes.extend(
				(line_pos + idx, original) for idx, original in line_changes(code[code_pos:block.a], lines[line_pos:block.b], marker)[1]
			)
			code_pos, line_pos = block.a + block.size, block.b + block.size
	has_changed: bool = False
	for idx, original in changes:
		# 行末のバックスラッシュは次の行を繋ぐ為に本文を足さない
		if (original is not None or lines[idx].lstrip(b" \t").startswith(marker)) and not lines[idx].endswith(b"\\"):
			lines[idx] += SUFFIX
			has_changed = True
	# 変異した入力の返戻
	return b"\n".join(lines) if has_changed else None

def mutation_self_check() -> list[str]:
	"""逐語内容・行連結の保護と，行末・独立コメントの変異を正誤対で照合する
	正誤対の総バイト数 B に対して O(B)
	戻値：
		条文と入力から定めた期待と違うケースの一覧
	"""
	# 反復行・逐語行・挿入・行末の各経路の独立した期待
	found: list[str] = []
	for output, layout, expected in (
		(b"// note\nx();\nx();\n", b"x();\nx();\n", b"// note" + SUFFIX + b"\nx();\nx();\n"),
		(b"x(); // note\ny();\n", b"x();\ny();\n", b"x(); // note" + SUFFIX + b"\ny();\n"),
		(b"R\"(\n// literal\n)\";\n", b"R\"(\n// literal\n)\";\n", None),
		(b"// note\\\nx();\n", b"x();\n", None),
		(b"x();\n", b"x();\n", None),
		(b"m! {\n/* note */ x\n/// y\n}\n// note\n", b"m! {\nx\n/// y\n}\n", b"m! {\n/* note */ x\n/// y\n}\n// note" + SUFFIX + b"\n"),
		(b"m! {\n/* a\n * b */ x\n/// y\n}\n", b"m! {\nx\n/// y\n}\n", None),
		(b"// note\nx(); // tail\n", b"x();\n", b"// note" + SUFFIX + b"\nx(); // tail" + SUFFIX + b"\n")
	):
		if lengthen_comments(output, layout, b"//") != expected:
			found.append(repr(output))
	# コード列を消す不正候補と，追加だけの正常候補の区別
	for lines, should_preserve in ([b"x();", b"// note", b"x();"], True), ([b"x();", b"// note"], False):
		remaining: int
		changes: list[tuple[int, bytes|None]]
		remaining, changes = line_changes([b"x();", b"x();"], lines, b"")
		if (not remaining and all(lines[idx].strip() for idx, _ in changes)) != should_preserve:
			found.append(repr(lines))
	# 囲みを除いてトークンの分方だけが変わる物と，綴りの変わる物・囲みの接しない物・囲みの数より多く変わる物の区別
	for output, first, stripped, should_split in (
		(b"#define F(a) f(/* c */ a)\n", ("f(", "a)"), ("f(a)",), True),
		(b"#define F(a) f(/* c */ a)\n", ("f(", "a)"), ("f(b)",), False),
		(b"#define F(a) f( /* c */ a)\n", ("f(", "a)"), ("f(a)",), True),
		(b"#define F(a) f(a /* c */ )\n", ("f(a", ")"), ("f(a)",), True),
		(b"#define F(a) f( /* c */ a)\n", ("f(", "a)"), ("f(b)",), False),
		(b"#define F(a) f(a /* c */ b)\n", ("f(a", "b)"), ("f(ab)",), False),
		(b"#define F(a) f(  /* c */ a)\n", ("f(", "a)"), ("f(a)",), False),
		(b"#define F(a) f(/* c */ a) b\n", ("f(", "a)", "b"), ("f(a)b",), False),
		(b"#define F(a) f(/* c */ a)\n", ("f(a)",), ("f(a)",), False)
	):
		if is_boundary_split(output, first, stripped) != should_split:
			found.append(repr((output, first, stripped)))
	# 変異の食違の返戻
	return found

def is_boundary_split(output: bytes, first: tuple[str, ...], stripped: tuple[str, ...]) -> bool:
	"""トークンの繋がる境界の囲みを除くと，綴りの並びが同じ儘，其の囲みの数迄の境界でトークンの分方だけが変わるかを返す
	出力のバイト数 B・綴りの文字数 L に対して O(B+L)
	引数：
		output: 整形結果
		first: 元の入力の構文の綴りの並び
		stripped: コメントを除いた入力の構文の綴りの並び
	戻値：
		分方だけが変われば真
	"""
	# 綴りの終わりの位置の違いの照合
	cuts: list[set[int]] = [set(itertools.accumulate(map(len, lexemes))) for lexemes in (first, stripped)]
	# 分方だけの違いかの返戻
	return (
		"".join(first) == "".join(stripped) and cuts[0] != cuts[1] and not len(cuts[0] ^ cuts[1]) > len(JOINT_COMMENT.findall(output))
	)

def is_region_moved(first: Observation, stripped: Observation) -> bool:
	"""部分整形の入力からコメントを除くと，コードの字の並びが同じ儘，パーサーが読めない領域の切目だけが変わるかを返す
	観測のバイト数 B に対して O(B)
	引数：
		first: 元の入力の観測
		stripped: コメントを除いた入力の観測
	戻値：
		切目だけが変われば真
	"""
	# 字の並びと構文の綴りの分方の照合の返戻
	return (
		"formatting is partial" in first.errors and b"".join(first.layout.split()) == b"".join(stripped.layout.split()) and
		syntax_lexemes(first.errors) != syntax_lexemes(stripped.errors)
	)

def is_owned(
	result: list[Token],
	blocked: dict[int, int],
	token: Token,
	end: int,
	gap: int,
	neighbors: tuple[int|None, int|None],
	is_line_comment: bool
) -> bool:
	"""出力の行末・文中のコメントが，入力の直前・直後のトークンに対応する位置に在るかを返す
	トークンの間に在る物の他，整形仕様 8.5 がコメントを動かすと定める位置を許す
	出力のコードのトークン数 N・行数 R に対して O(N+R)
	引数：
		result: 出力のコードのトークン
		blocked: 出力の行頭へ独立コメントを置けない行と，其の行を含む領域の始まる行の対応
		token: 出力のコメント
		end: 出力のコメントに同じ行で続くコメントの並びの終わる行
		gap: 出力でコメントより前に在るコードのトークンの数
		neighbors: 入力の直前・直後のトークンに対応する出力の位置（無ければ `None`）
		is_line_comment: 行末迄を本文とする行コメントか
	戻値：
		対応する位置に在れば真
	"""
	# 直前と直後の間
	prev: int|None
	following: int|None
	prev, following = neighbors
	if (prev is None or prev < gap) and (following is None or gap <= following):
		# 間に在る事の返戻
		return True
	# 後に同じ行のコードが続く行コメントは其の行のコードの領域の終わり（PHP の閉タグ）の前に在り，行末の物と同じく扱う（整形仕様 8.6）
	is_line_end: bool = gap == len(result) or result[gap].line > end or is_line_comment
	# 行末の物はアンカーの在る行の行末へ置き，其の行末がリテラル・JSX の本文の中に在れば其の領域の終わる行末を使う（整形仕様 8.5，8.6）
	if is_line_end and prev is not None and prev < gap:
		line: int = result[prev].line + result[prev].src_text.count("\n")
		for item in result[prev + 1:gap]:
			while blocked.get(line + 1, line + 1) <= line:
				line += 1
			if item.line <= line:
				line = max(line, item.line + item.src_text.count("\n"))
		while blocked.get(line + 1, line + 1) <= line:
			line += 1
		# 行末に在るか否かの返戻
		return line == token.line
	if is_line_end:
		# 直前の無い行末の物の返戻
		return False
	# 文中の物は同じ行の中で，アンカーを終える区切・閉トークンの前，又はアンカーの直前へ置く（整形仕様 8.5）
	if following is not None and following < gap:
		# 区切・閉トークンの前に在るか否かの返戻
		return result[gap].text in UNSTABLE_TOKENS and all(item.line == end for item in result[following:gap])
	# アンカーの直前に在るか否かの返戻
	return prev is not None and all(item.line == end for item in result[gap:prev + 1])

def comment_run_ends(tokens: list[Token]) -> list[int]:
	"""トークン毎の終わる行を返す（同じ行で続くコメントは，後に続く同じ行のコードの有無を並びの全体で決める為，並びの終わる行とする，整形仕様 8.1.1）
	トークンの総文字数 B に対して O(B)
	引数：
		tokens: 領域のトークン
	戻値：
		トークンの順の，終わる行
	"""
	# 後のコメントからの並びの終わりの引継
	ends: list[int] = [token.line + token.src_text.count("\n") for token in tokens]
	for idx in range(len(tokens) - 1, 0, -1):
		if tokens[idx].is_comment and tokens[idx - 1].is_comment and tokens[idx].line == ends[idx - 1]:
			ends[idx - 1] = ends[idx]
	# 終わる行の返戻
	return ends

def parse_text(text: str, lang: str) -> list[Node]:
	"""テキストを領域の言語のパーサーで読む
	パーサーの費用 P に対して O(P)
	引数：
		text: 照合するテキスト
		lang: 領域の言語
	戻値：
		構文木の根
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
		subprocess.SubprocessError: パーサーが制限時間内に終了しない場合
		ValueError: パーサーの出力が不正な場合
	"""
	key: str = {"javascriptreact": "javascript", "typescriptreact": "tsx"}.get(lang, lang)
	# 構文木の返戻
	return parse_dump(dump_ast(text, LANGS.get(key, (key, "json" if key == "jsonc" else "cpp" if key == "h" else key))[1]), text)

def join_tokens(tokens: list[Token]) -> tuple[str, list[int]]:
	"""トークンから，行と直前の空白を保つ領域の原文を組み直す
	トークンの総文字数 B と行数 R に対して O(B+R)
	引数：
		tokens: 領域のトークン
	戻値：
		原文と，トークン毎の始まりの位置
	"""
	parts: list[str] = []
	starts: list[int] = []
	line: int = 0
	length: int = 0
	for token in tokens:
		gap: str = "\n" * max(0, token.line - line) + token.separator
		parts += [gap, token.src_text]
		starts.append(length + len(gap))
		length = starts[-1] + len(token.src_text)
		line = token.line + token.src_text.count("\n")
	# 原文と位置の返戻
	return "".join(parts), starts

class CodeSyntax:
	"""領域のコードのトークンと，其れを含む構文木の葉の対応"""

	code: list[Token] # コードのトークン
	source: str # 組み直した原文
	starts: list[int] # コードのトークンの始まりの位置
	leaves: list[Node] # コメントでない葉
	leaf_starts: list[int] # 葉の始まりの位置
	parents: dict[Node, Node] # 子毎の親
	previous: dict[Node, Node] # 同じ親の直前のコメントでない兄弟

	def leaf_at(self: CodeSyntax, idx: int) -> Node|None:
		"""トークンの始まりを含む葉を返す
		葉の数 N に対して O(log(N+1))
		引数：
			self: 引く対応
			idx: コードのトークンの番号
		戻値：
			葉（構文木に無いトークンは `None`）
		"""
		pos: int = bisect_right(self.leaf_starts, self.starts[idx]) - 1
		# 葉の返戻
		return self.leaves[pos] if pos > -1 and self.starts[idx] < self.leaves[pos].end else None

	def index_at(self: CodeSyntax, pos: int) -> int:
		"""位置以後に始まる最初のトークンの番号を返す
		トークン数 N に対して O(log(N+1))
		引数：
			self: 引く対応
			pos: 原文の位置
		戻値：
			コードのトークンの番号
		"""
		# トークンの番号の返戻
		return bisect_left(self.starts, pos)

	def is_empty_statement(self: CodeSyntax, idx: int) -> bool:
		"""トークンが，文の並びの中で `;` だけの文（整形仕様 6.2 が除く空文）を成すかを返す
		葉の数 N に対して O(log(N+1))
		引数：
			self: 引く対応
			idx: コードのトークンの番号
		戻値：
			空文を成せば真
		"""
		leaf: Node|None = self.leaf_at(idx)
		statement: Node|None = self.parents.get(leaf) if leaf is not None and leaf.text == ";" else None
		owner: Node|None = self.parents.get(statement) if statement is not None else None
		# 空文かの返戻
		return statement is not None and statement.text == ";" and owner is not None and owner.type in STATEMENT_LISTS

	def scope_start(self: CodeSyntax, leaf: Node) -> int:
		"""葉を含む最小の文・宣言（前処理の指示は文でない為に数えない，無ければ所有領域）の最初のトークンの番号を返す
		木の深さ D・トークン数 N に対して O(D+log(N+1))
		引数：
			self: 引く対応
			leaf: アンカーの葉
		戻値：
			コードのトークンの番号
		"""
		node: Node|None = leaf
		while node is not None and (
			(owner := self.parents.get(node)) is None or owner.type not in STATEMENT_LISTS or node.kind == "U" or node.text.startswith("#")
		):
			node = owner
		# 文・宣言又は所有領域の始まりの返戻
		return 0 if node is None else self.index_at(node.start)

	def __init__(self: CodeSyntax, tokens: list[Token], lang: str) -> None:
		"""領域の原文を組み直して読む
		トークンの総文字数 B・ノード数 V・パーサーの費用 P に対して O(B+V+P)
		引数：
			self: 初期化する対応
			tokens: 領域のトークン
			lang: 領域の言語
		送出例外：
			OSError: パーサーを起動出来ない場合
			RuntimeError: パーサーが失敗した場合
			subprocess.SubprocessError: パーサーが制限時間内に終了しない場合
			ValueError: パーサーの出力が不正な場合
		"""
		starts: list[int]
		self.source, starts = join_tokens(tokens)
		roots: list[Node] = parse_text(self.source, lang)
		self.code = [token for token in tokens if not token.is_comment]
		self.starts = [start for start, token in zip(starts, tokens) if not token.is_comment]
		self.leaves = [leaf for leaf, _, _ in source_leaves(roots) if not is_comment(leaf.type)]
		self.leaf_starts = [leaf.start for leaf in self.leaves]
		self.parents = tree_parents(roots, True, False)
		self.previous = {}
		for parent in dict.fromkeys(self.parents.values()):
			prior: Node|None = None
			for child in parent.children:
				if is_comment(child.type):
					continue
				if prior is not None:
					self.previous[child] = prior
				prior = child
		# 終了
		return

def shared_gap(before: CodeSyntax, after: CodeSyntax, mapping: dict[int, int], idx: int) -> int|None:
	"""複数の名前の後に続く共有する指定のトークンの，分割した最初の宣言のコピーの番号を返す（整形仕様 8.2）
	木の深さ D・名前の数 C・指定のトークン数 K・トークン数 N に対して O(D+C+K+log(N+1))
	引数：
		before: 入力の構文
		after: 出力の構文
		mapping: 入力と出力のコードのトークンの対応
		idx: 入力の共有する指定のトークンの番号
	戻値：
		出力の最初の宣言の同じトークンの番号（分割した宣言の共有する指定でなければ `None`）
	"""
	leaf: Node|None = before.leaf_at(idx)
	spec: Node|None = leaf
	while spec is not None and spec.type not in SPEC_DECLARATORS:
		spec = before.parents.get(spec)
	if leaf is None or spec is None:
		# 共有する指定でないトークンの返戻
		return None
	names: list[int] = [
		before.index_at(child.start) for child in spec.children if child.type == "identifier" and child.start < leaf.start
	]
	if len(names) < 2 or names[-1] == idx or names[0] not in mapping:
		# 複数の名前の後に無いトークンの返戻
		return None
	first: int = mapping[names[0]]
	place: int = first + idx - names[-1]
	# 最初の名前の後に，最後の名前の後と同じ指定が続く時の番号の返戻
	return (
		place if
		[token.text for token in after.code[first + 1:place + 1]] == [token.text for token in before.code[names[-1] + 1:idx + 1]] else
		None
	)

def merged_declarator(before: CodeSyntax, idx: int) -> int:
	"""関数の中の宣言の始まりのトークンが，同じ指定を持つ直前の宣言へ統合する宣言の物なら，其の最初の宣言子の始まりの番号を返す（整形仕様 6.7）
	木の深さ D・宣言の子の数 K・トークン数 N に対して O(D+K+log(N+1))
	引数：
		before: 入力の構文
		idx: 入力の文中コメントの後のコードのトークンの番号
	戻値：
		最初の宣言子の始まりのトークンの番号（統合する宣言の始まりでなければ，与えた番号）
	"""
	node: Node|None = before.leaf_at(idx)
	while node is not None and (parent := before.parents.get(node)) is not None and parent.type not in STATEMENT_LISTS:
		node = parent
	owner: Node|None = before.parents.get(node) if node is not None else None
	if node is None or owner is None or owner not in before.parents or before.index_at(node.start) != idx:
		# 本体の宣言の始まりでないトークンの返戻
		return idx
	prior: Node|None = before.previous.get(node)
	heads: list[tuple[list[str], int]] = []
	for item in prior, node:
		declarator: Node|None = (
			next((child for child in item.children if child.type.endswith("declarator")), None) if item is not None else None
		)
		if item is None or declarator is None:
			# 宣言子を持たない文の返戻
			return idx
		heads.append(
			([child.text for child in item.children if child.start < declarator.start and not is_comment(child.type)], declarator.start)
		)
	# 共有する指定が同じ宣言の，残る宣言子の始まりの返戻
	return before.index_at(heads[1][1]) if prior is not None and prior.type == node.type and heads[0][0] == heads[1][0] else idx

def ended_syntax(parents: dict[Node, Node], leaf: Node) -> int:
	"""トークンで終わる最も外側の構文（後の文中コメントのアンカー，並びの全体と，ラベル・節見出で始まる物を除く，整形仕様 8.2）の始まりを返す
	木の深さ D と，トークンの後に親が含むコメントの数 C と，ラベルの付いた構文の子の数 L に対して O(C+D+L)
	引数：
		parents: 子毎の親
		leaf: トークン
	戻値：
		トークンで終わる最も外側の構文の，ラベルとコロンの後の始まりの位置
	"""
	node: Node = leaf
	while (parent := parents.get(node)) is not None and parent in parents and parent.type not in HEADED_STATEMENTS:
		# 親の最後のコメントと，枝が自身に含む区切のカンマは，構文の終わりに数えない
		last: Node = (
			next(child for child in reversed(parent.children) if child is node or not is_comment(child.type) and child.text != ",")
		)
		if last is not node:
			break
		node = parent
	# ラベルとコロンの後の始まりの返戻
	return unlabeled_start(node)

def has_confirmed_parser(lang: str) -> bool:
	"""言語に登録した補助の処理系が，此の環境に確認済のバージョンで在るかを返す
	引数：
		lang: 言語キー
	戻値：
		登録が無いか，確認済のバージョンで在れば真
	"""
	parser: AuxiliaryParser|None = AUXILIARY_PARSERS.get(lang)
	# 登録と実行環境の照合の返戻
	return parser is None or parser.get_version() is not None and parser.is_version_supported()

def inline_place(
	before: CodeSyntax,
	after: CodeSyntax,
	mapping: dict[int, int],
	images: dict[int, int],
	gap: int,
	texts: list[str],
	lang: str
) -> list[int]:
	"""文中コメントを置く位置を，入力の構文から求める（整形仕様 8.2，8.5.3，8.6）
	確認済の補助の処理系の無い環境では，置けるかを確かめれない位置を候補に残して，確かめれる位置迄を求める
	トークン数 N・木の深さ D・辿る隙間の数 T・コメント数 C・再解析の費用 P に対して最悪 O(N+D+T²CP)
	引数：
		before: 入力の構文
		after: コメントを除いた出力の構文
		mapping: 入力と出力のコードのトークンの対応
		images: 出力から入力への逆引
		gap: 入力でコメントより前に在るコードのトークンの数
		texts: 出力のコメントと，入力で同じ隙間に続く後の文中コメント（順を保つ為に，同じ位置か其れより後に置ける事を要する）の原文
		lang: 領域の言語
	戻値：
		コメントの直後に来る出力のコードのトークンの番号の候補（全て確かめれる環境では最大１つ），定めれなければ空
	送出例外：
		AuxiliaryUnconfirmed: 登録した補助の処理系が出力の構造を返さない場合
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
		subprocess.SubprocessError: パーサーが制限時間内に終了しない場合
		ValueError: パーサーの出力が不正な場合
	"""
	result: list[Token] = after.code
	def can_hold(place: int, text: str) -> bool|None:
		"""出力のトークンの前に，文中コメントを置けるかを返す
		再解析の費用 P に対して O(P)
		引数：
			place: 出力のコードのトークンの番号
			text: コメントの原文
		戻値：
			置ければ真，置けなければ偽，確認済の補助の処理系が無く確かめれなければ `None`
		"""
		# コード行の先頭は其のトークンの前，行の途中は前のトークンの後を，置く位置とする
		is_head: bool = not place or result[place - 1].line + result[place - 1].src_text.count("\n") < result[place].line
		position: int = after.starts[place] if is_head else after.starts[place - 1] + len(result[place - 1].src_text)
		try:
			# 置けるかの返戻
			return is_inline_comment_placeable(lang, after.source, position, after.starts[place], text)
		except AuxiliaryUnconfirmed:
			# 確認済の補助の処理系が原文を読めない事は，環境の不足と扱わない
			if has_confirmed_parser(lang):
				raise
			# 確かめれない事の返戻
			return None
	# 残る前後のトークンの探索
	following: int = gap
	while following < len(before.code) and before.is_empty_statement(following):
		following += 1
	anchor: Node|None = before.leaf_at(following) if following < len(before.code) else None
	origin: int|None
	place: int|None
	if following == len(before.code) or before.code[following].text in CLOSING_TOKENS or anchor is not None and (
		anchor.text in CLOSING_TOKENS or
		anchor.text == ">" and (angle := before.parents.get(anchor)) is not None and "<" in [child.text for child in angle.children[:2]]
	):
		# 後続が区切・閉じの物は，除いた末尾の区切を越えた直前のトークンで終わる最も外側の構文の直後，直後が行の最後なら区切の前，区切が無ければ其の構文の直前とする
		previous: int = gap - 1
		while (
			previous > -1 and before.code[previous].text in (",", ";") and
			(previous not in mapping or before.code[previous].text == ";" and before.is_empty_statement(previous))
		):
			previous -= 1
		anchor = before.leaf_at(previous) if previous > -1 else None
		# 同じ閉じが続く内の１つを除いた時は，残る閉じの何れに対応しても同じ列の為，続く閉じの対応を使う
		closer: int = previous
		while (
			-1 < closer < len(before.code) - 1 and closer not in mapping and before.code[closer].text == before.code[closer + 1].text == "}"
		):
			closer += 1
		if anchor is None or closer not in mapping:
			# アンカーの構文を定めれない事の返戻
			return []
		last: Token = result[mapping[closer]]
		origin = place = mapping[closer] + 1
		if place == len(result) or result[place].line > last.line + last.src_text.count("\n"):
			head: int = before.index_at(ended_syntax(before.parents, anchor))
			# SCSS の `@else if` へ纏めた `@if` の前の物は，条件の前へ置く（整形仕様 6.5.1，8.5.3）
			place = mapping.get(head + 1 if lang == "scss" and before.code[head].text == "@if" and head not in mapping else head)
	else:
		# 其の他は，残る後続のトークンの直前とし，前の宣言へ統合する宣言の共有する指定は残らない（整形仕様 6.7，8.2）
		following = merged_declarator(before, following)
		place = shared_gap(before, after, mapping, following)
		if place is None:
			place = mapping.get(following)
		origin = place
	if place is None or origin is None or anchor is None:
		# 出力の位置を定めれない事の返戻
		return []
	# 其の位置に置けない時の候補は，原文の位置から，同じ文・宣言の内で，残る括弧と自身の在る枝の見出を越えず，並びの全体を越える条件付前処理の枝へは入らずに前へ辿る位置とする
	spots: list[int] = [origin] if place == origin else []
	lowest: int = mapping.get(before.scope_start(anchor), 0)
	depth: int = 0
	for spot in range(origin - 1, lowest - 1, -1):
		crossed: Node|None = after.leaf_at(spot)
		original: Node|None = before.leaf_at(images[spot]) if spot in images else None
		owner: Node|None = before.parents.get(original) if original is not None else None
		directive: re.Match[str]|None = re.match(r"#(el|end|if)", crossed.text) if crossed is not None else None
		if directive and (depth or directive[1] == "end"):
			depth += {"el": 0, "end": 1, "if": -1}[directive[1]]
			continue
		if depth:
			continue
		if (
			result[spot].text in ("(", ")", "[", "]") or
			result[spot].text in ("{", "}") and (owner is None or owner.type not in STATEMENT_LISTS) or directive
		):
			break
		spots.append(spot)
	found: list[int] = []
	for choice in place, *spots:
		later: list[int] = [choice, *(spot for spot in spots if spot > choice)]
		is_confirmed: bool = True
		for idx, text in enumerate(texts):
			# 置ける位置が１つでも在れば，確かめれない位置は見ない
			states: set[bool|None] = set()
			for spot in later if idx else (choice,):
				states.add(can_hold(spot, text))
				if True in states:
					break
			if states == {False}:
				break
			is_confirmed = is_confirmed and True in states
		else:
			found.append(choice)
			if is_confirmed:
				break
	# 種別の定める位置か，条件を満たす最も近い位置迄の候補の返戻
	return found

def region_owner_problems(
	before: list[Token],
	after: list[Token],
	lang: str,
	literals: Callable[[], dict[int, int]]
) -> list[str]:
	"""入力と出力で同じ本文のコメントを対応させ，直前・直後のコメントでないトークンの対応を照合する
	トークン数 N・行数 R・コメントの論理行数 C・本文の総文字数 B と，トークンの対応で決まらない位置を構文で照らす費用 S に対して最悪 O(B+N²+C²+C(N+R+S))
	引数：
		before: 入力の領域のトークン
		after: 出力の領域のトークン
		lang: 領域の言語
		literals: 出力の複数行に亘るトークンの続きの行と，其のトークンの始まる行の対応を求める関数
	戻値：
		コメントの持ち主の違反の列
	"""
	# コメント毎の前に在るコードのトークンの数
	code: list[list[Token]] = [[token for token in tokens if not token.is_comment] for tokens in (before, after)]
	comments: list[list[tuple[str, int, Token, int]]] = []
	for tokens, parts in zip((before, after), code):
		gap: int = 0
		found: list[tuple[str, int, Token, int]] = []
		for token, end, keys in zip(tokens, comment_run_ends(tokens), token_sentence_keys(tokens, lang)):
			if not token.is_comment:
				gap += 1
				continue
			# 整形は種別（独立・行末・文中）を保つ為（整形仕様 8.5），同じ種別の物同士を対応させる
			kind: str = "own" if token.is_standalone else "inline" if gap < len(parts) and parts[gap].line == end else "trailing"
			# 論理行毎に対応させ，記録の分割・統合（整形仕様 8.3，8.5）に依らず，空のコメントは置かない為に対応させない（整形仕様 8.6）
			found.extend((kind + "\0" + key, gap, token, end) for key in keys)
		comments.append(found)
	if all(key.startswith("own\0") for key, _, _, _ in comments[0]):
		# 行末・文中のコメントの無い領域の空の結果の返戻
		return []
	# コメントでないトークンの対応（最長の一致を順に対応させ，補い又は除いたトークンと並べ替えた部分は対応させない）
	mapping: dict[int, int] = {
		block.a + offset: block.b + offset for block in difflib.SequenceMatcher(
			None,
			[quoted_key(token.text, lang) for token in code[0]],
			[quoted_key(token.text, lang) for token in code[1]],
			autojunk=False
		).get_matching_blocks() for offset in range(block.size)
	}
	# 整形が補い又は除く区切・括弧（整形仕様 6.2, 6.4, 6.5）は対応が一意に決まらない為，其の他の対応したトークンを直前・直後とする
	stable_tokens: list[int] = [idx for idx, token in enumerate(code[0]) if token.text not in UNSTABLE_TOKENS]
	mapped: list[int] = [idx for idx in stable_tokens if idx in mapping]
	blocked: dict[int, int] = literals() | blocked_lines(code[1], lang)
	problems: list[str] = []
	matcher: difflib.SequenceMatcher[str] = (
		difflib.SequenceMatcher(None, [part[0] for part in comments[0]], [part[0] for part in comments[1]], autojunk=False)
	)
	# トークンの対応で決まらない位置を照らす，入力とコメントを除いた出力の構文と，行末の物が全てアンカーの行末に在るか（要る時だけ求める）
	syntaxes: list[CodeSyntax] = []
	images: dict[int, int] = {}
	line_ends: list[bool] = []
	def is_syntax_placed(first: int, output_gap: int) -> bool:
		"""トークンの対応で決まらないコメントが，入力の構文から整形仕様 8.1.1, 8.2, 8.5.3, 8.6 が定める位置に在るかを返す
		領域の構文と意味の比較の費用 S・同じ隙間に続くコメント数 C に対して O(S+C)
		引数：
			first: 入力のコメントの番号
			output_gap: 出力でコメントより前に在るコードのトークンの数
		戻値：
			定めた位置に在れば真（構文を読めない時と，位置を定めれない時は偽）
		"""
		key: str
		gap: int
		key, gap, _, _ = comments[0][first]
		try:
			if key.startswith("trailing\0"):
				if not line_ends:
					count: int = len(UNCHECKED_POSITIONS)
					problem: str = line_end_comment_problem(lang, *(parse_text(join_tokens(tokens)[0], lang) for tokens in (before, after)))
					line_ends.append(not problem and len(UNCHECKED_POSITIONS) == count)
				# 行末の物がアンカーの在る行の行末に在るかの返戻
				return line_ends[0]
			if not syntaxes:
				syntaxes.extend((CodeSyntax(before, lang), CodeSyntax(code[1], lang)))
				images.update((image, idx) for idx, image in mapping.items())
			# コメントは原文順の為，同じ隙間の終わりで止める
			texts: list[str] = []
			for idx in range(first, len(comments[0])):
				other, src_gap, item, _ = comments[0][idx]
				if src_gap != gap:
					break
				if other.startswith("inline\0"):
					texts.append(item.src_text)
			# SCSS の `@else if` は１つの固定綴の為，語の前と間に定まる物は，条件の前に置く（整形仕様 6.5.1，8.5.3）
			is_joined: bool = lang == "scss" and [token.text for token in code[1][max(output_gap - 2, 0):output_gap]] == ["@else", "if"]
			# 文中の物が定めた位置に在るかの返戻
			return any(
				output_gap - 2 * is_joined <= place <= output_gap for place in
				inline_place(syntaxes[0], syntaxes[1], mapping, images, gap, list(dict.fromkeys(texts)), lang)
			)
		except (AuxiliaryUnconfirmed, OSError, RuntimeError, ValueError, subprocess.SubprocessError):
			# 構文で確かめれない事の返戻
			return False
	for block in matcher.get_matching_blocks():
		for offset in range(block.size):
			src_key, src_gap, src_token, _ = comments[0][block.a + offset]
			_, output_gap, token, end = comments[1][block.b + offset]
			# 独立の物は `verify_case_variants.py` が後続境界のアンカーとドキュメントの同期（整形仕様 8.4，8.5）に従って照合する
			if token.is_standalone:
				continue
			# 入力で直前・直後に在り出力にも残るトークン（両端は無）を，区切・括弧を除いた物と其れ等を含む隣接の物で照合する
			cursor: int = bisect_left(mapped, src_gap)
			stable: tuple[int|None, int|None] = (
				mapping[mapped[cursor - 1]] if cursor else None,
				mapping[mapped[cursor]] if cursor < len(mapped) else None
			)
			adjacent: tuple[int|None, int|None] = mapping.get(src_gap - 1, stable[0]) if src_gap else None, mapping.get(src_gap, stable[1])
			# 区切・括弧を除いた直前・直後のトークンが出力に無い物は，アンカーの移譲（整形仕様 8.2）に従い，トークンの対応から位置を決めれない
			stable_cursor: int = bisect_left(stable_tokens, src_gap)
			is_line_comment: bool = token.text.startswith(LINE_MARKERS.get(lang, b"").decode() or "\0")
			# 同じ綴りの構文を共有・複製した宣言（整形仕様 8.2）は位置の対応が一意でない為，直前・直後の綴りが同じ物を許す
			spellings: list[tuple[str|None, str|None]] = [
				(
					quoted_key(parts[gap - 1].text, lang) if gap else None,
					quoted_key(parts[gap].text, lang) if gap < len(parts) else None
				) for parts, gap in zip(code, (src_gap, output_gap))
			]
			# 出力に無い，中身を持つ括弧の開きの直後の行末の物は，括弧の除去のアンカーの移譲（整形仕様 8.2）で中身の最初のトークンの行末へ移り，前の文へは移らない
			is_unwrapped: bool = (
				src_key.startswith("trailing\0") and bool(src_gap) and src_gap < len(code[0]) and code[0][src_gap - 1].text == "(" and
				code[0][src_gap].text != ")" and src_gap - 1 not in mapping
			)
			if (
				stable[1] is not None and is_owned(code[1], blocked, token, end, output_gap, (stable[1], stable[1]), is_line_comment) if
				is_unwrapped else
				spellings[0] == spellings[1] or stable_cursor and stable_tokens[stable_cursor - 1] not in mapping or
				stable_cursor < len(stable_tokens) and stable_tokens[stable_cursor] not in mapping or
				is_owned(code[1], blocked, token, end, output_gap, stable, is_line_comment) or
				is_owned(code[1], blocked, token, end, output_gap, adjacent, is_line_comment)
			) or is_syntax_placed(block.a + offset, output_gap):
				continue
			problem: str = f"入力の {src_token.line + 1} 行目・出力の {token.line + 1} 行目の {token.src_text[:40]!r}：直前・直後のトークンが変わった"
			# 複数の論理行を持つコメントの違反は１度だけ報告する
			if not problems or problems[-1] != problem:
				problems.append(problem)
	# 違反の返戻
	return problems

def literal_lines(text: str, lang: str) -> dict[int, int]:
	"""複数行に亘るトークンの続きの行と，其のトークンの始まる行の対応を返す（行末が其のトークンの中に在る行の次の行を引く）
	字句解析が引用の中を分けるトークンも，構文解析の葉で１つのトークンとする
	文字数 L・ノード数 V・構文解析の費用 P に対して O(L+P+V log(L+2))
	引数：
		text: 出力
		lang: テストケースの言語
	戻値：
		続きの行と始まる行の対応（構文解析出来ない時は空）
	"""
	# 構文解析の葉の収集
	found: dict[int, int] = {}
	try:
		pending: list[Node] = parse_text(text, lang)
	except (OSError, RuntimeError, ValueError, subprocess.SubprocessError):
		# 構文解析出来ない出力の空の対応の返戻
		return found
	# 埋込の子の位置は埋込の本文の中の位置の為，行は葉の原文で数え，埋込の本文の始まる行を足す
	# 値へ置き換えた葉（CSS の文字列等）は原文を持たず，親と同じ原文の位置を持つ
	newlines: dict[str, list[int]] = {}
	walk: list[tuple[Node, int, str]] = [(node, 0, text) for node in pending]
	leaves: list[tuple[Node, str, int]] = []
	while walk:
		node, base, source = walk.pop()
		source = source if node.source is None else node.source
		if source not in newlines:
			newlines[source] = [idx for idx, char in enumerate(source) if char == "\n"]
		if node.children:
			inner: int = base + bisect_left(newlines[source], node.start) if node.type.startswith("embedded:") else base
			walk.extend((child, inner, source) for child in reversed(node.children))
		elif not is_comment(node.type):
			leaves.append((node, source, base))
	for (prior, prior_source, _), (node, source, base) in zip([(None, "", 0), *leaves], leaves):
		if "\n" not in source[node.start:node.end - 1]:
			continue
		starts: list[int] = newlines[source]
		# 改行で始まり前のトークンに続かない物（ヒアドキュメントの本文）は前の行の行末を含まない
		first: int = (
			base + bisect_left(starts, node.start) +
			(source[node.start] == "\n" and (prior is None or prior_source is not source or prior.end != node.start))
		)
		for line in range(first + 1, base + bisect_left(starts, node.end - 1) + 1):
			found.setdefault(line, first)
	# 続きの行の対応の返戻
	return found

def owner_problems(src: bytes, output: bytes, lang: str) -> list[str]:
	"""入力と出力の各コメントの直前・直後のコメントでないトークンを照合する（整形仕様 8.1, 8.2, 8.5）
	領域の照合費用の和 A・字句解析の費用 X・続きの行を求める費用 Q に対して O(A+X+Q)
	引数：
		src: 入力
		output: 出力
		lang: テストケースの言語
	戻値：
		コメントの持ち主の違反の列
	"""
	# 領域毎の照合
	before: list[Region]
	after: list[Region]
	text: str = output.decode(errors="replace")
	before, after = regions(src.decode(errors="replace"), lang), regions(text, lang)
	literals: Callable[[], dict[int, int]] = functools.cache(lambda: literal_lines(text, lang))
	# 違反の返戻
	return [
		problem for source, result in zip(before, after) for problem in
		region_owner_problems(source.tokens, result.tokens, result.lang, literals)
	]

# トークンの対応だけで決まらない位置の正誤対（言語・入力・出力・条文の位置か，正しい物の後へ故意に位置を変えた物を続ける）
SYNTAX_PLACES: tuple[tuple[str, str, str, bool], ...] = (
	# 後続が区切・閉じで，直前のトークンで終わる構文の直後が行の最後に為る文中の物は，其の構文の直前へ置く（整形仕様 8.2，8.5.3）
	("swift", "if a { b(); c() } /* d */; e()\n", "/* d */ if a {\n\tb()\n\tc()\n}\ne()\n", True),
	("swift", "if a { b(); c() } /* d */; e()\n", "if a {\n\t/* d */ b()\n\tc()\n}\ne()\n", False),
	("java", "class A {{ a(); b(); } /* c */ }\n", "class A {\n\t/* c */ {\n\t\ta();\n\t\tb();\n\t}\n}\n", True),
	("java", "class A {{ a(); b(); } /* c */ }\n", "class A /* c */ {\n\t{\n\t\ta();\n\t\tb();\n\t}\n}\n", False),
	# ラベルは構文に含めず，除かれる空文の `;` は読み飛ばす
	("rust", "fn f() { 'a: loop { b(); c(); } /* d */ }\n", "fn f() {\n\t'a: /* d */ loop {\n\t\tb();\n\t\tc();\n\t}\n}\n", True),
	("rust", "fn f() { 'a: loop { b(); c(); } /* d */ }\n", "fn f() {\n\t/* d */ 'a: loop {\n\t\tb();\n\t\tc();\n\t}\n}\n", False),
	("javascript", "{ if(a) { b(); c(); }; /* d */ }\n", "{\n\t/* d */ if(a) {\n\t\tb();\n\t\tc();\n\t}\n}\n", True),
	("javascript", "{ if(a) { b(); c(); }; /* d */ }\n", "/* d */ {\n\tif(a) {\n\t\tb();\n\t\tc();\n\t}\n}\n", False),
	# 前の宣言へ統合した宣言の指定は残らず，行幅で再び分けても残る宣言子の前に置く（整形仕様 6.7，8.2）
	(
		"javascript",
		"function f() {\n\t/* a */ var b = c();\n\t/* d */ var e = g();\n}\n",
		"function f() {\n\t/* a */ var b = c();\n\tvar /* d */ e = g();\n}\n",
		True
	),
	(
		"javascript",
		"function f() {\n\t/* a */ var b = c();\n\t/* d */ var e = g();\n}\n",
		"function f() {\n\t/* a */ var b = c();\n\tvar e /* d */ = g();\n}\n",
		False
	),
	(
		"javascript",
		"function f() {\n\t/* a */ let b = c();\n\t/* d */ var e = g();\n}\n",
		"function f() {\n\t/* a */ let b = c();\n\tvar /* d */ e = g();\n}\n",
		False
	),
	# 分割した宣言が共有する指定の物は，最初の宣言だけへ移す（整形仕様 8.2）
	("go", "package p\nvar a, b /* c */ int\n", "package p\nvar a /* c */ int\nvar b int\n", True),
	("go", "package p\nvar a, b /* c */ int\n", "package p\nvar /* c */ a int\nvar b int\n", False),
	# 置けない指示の行からは，条件付前処理の枝に入らずに，前の最も近い行内の位置へ移す（整形仕様 8.5.3，8.6）
	(
		"csharp",
		"class A { void B() {\nc();\n#if D\ne();\n#endif\n/* f */ ;\n} }\n",
		"class A {\n\tvoid B() {\n\t\tc() /* f */;\n\t\t#if D\n\t\te();\n\t\t#endif\n\t}\n}\n",
		True
	),
	(
		"csharp",
		"class A { void B() {\nc();\n#if D\ne();\n#endif\n/* f */ ;\n} }\n",
		"class A {\n\tvoid B() {\n\t\tc();\n\t\t#if D\n\t\te() /* f */;\n\t\t#endif\n\t}\n}\n",
		False
	),
	(
		"csharp",
		"class A { void B() {\nc();\n#if D\ne();\n#endif\n/* f */ ;\n} }\n",
		"class A {\n\tvoid B() /* f */ {\n\t\tc();\n\t\t#if D\n\t\te();\n\t\t#endif\n\t}\n}\n",
		False
	),
	# 改行を含む囲みと並ぶ文中の物も，並びの後に同じ行のコードが続くかで種別を決める（整形仕様 8.1.1，8.2）
	(
		"javascript",
		"function f() {\n\ta();\n\treturn (/* b */ /* c\nd */ e) + g;\n}\n",
		"function f() {\n\ta();\n\t/* b */ /* c\n\t * d */ return e + g;\n}\n",
		True
	),
	(
		"javascript",
		"function f() {\n\ta();\n\treturn (/* b */ /* c\nd */ e) + g;\n}\n",
		"function f() {\n\t/* b */ a();\n\t/* c\n\t * d */ return e + g;\n}\n",
		False
	),
	# 構文の直前に置けない物は，原文の位置の前の最も近い行内の位置へ置く（整形仕様 8.5.3，8.6）
	("swift", "func f() -> Int { return (g() + x/* a\nb */) }\n", "func f() -> Int {\n\treturn g() + /* a\n\t * b */ x\n}\n", True),
	("swift", "func f() -> Int { return (g() + x/* a\nb */) }\n", "func f() -> Int /* a\n * b */ {\n\treturn g() + x\n}\n", False),
	# １行の物は構文の直前の儘とし，後の改行を含む物だけを移す
	(
		"swift",
		"func f() -> Int { return (g() + x/* a *//* b\nc */) }\n",
		"func f() -> Int {\n\treturn /* a */ g() + /* b\n\t * c */ x\n}\n",
		True
	),
	(
		"swift",
		"func f() -> Int { return (g() + x/* a *//* b\nc */) }\n",
		"func f() -> Int {\n\t/* a */ return g() + /* b\n\t * c */ x\n}\n",
		False
	),
	# 前で折る参照の記号の後の行末の物は，参照の前のトークンの行末へ置く（整形仕様 8.1.1）
	("typescript", "a();\nb?.// d\n\tc();\ne();\n", "a();\nb // d\n\t?.c();\ne();\n", True),
	("typescript", "a();\nb?.// d\n\tc();\ne();\n", "a(); // d\nb\n\t?.c();\ne();\n", False),
	# 除かれる空の括弧の中の行末の物は，前に残る最後のトークンの行末へ置く（整形仕様 8.2）
	("php", "<?php\na();\nnew B(// c\n);\nd();\n", "<?php\na();\nnew B; // c\nd();\n", True),
	("php", "<?php\na();\nnew B(// c\n);\nd();\n", "<?php\na(); // c\nnew B;\nd();\n", False),
	("php", "<?php\na();\nnew B(// c\n);\nd();\n", "<?php\na();\nnew B;\nd(); // c\n", False),
	# 複数行のリテラルの中の行末の物は，其の領域の終わる行末へ置く（整形仕様 8.6）
	("php", "<?php\n$a = <<<B\nc {$d # e\n} f\nB;\ng();\n", "<?php\n$a = <<<B\nc {$d} f\nB; // e\ng();\n", True),
	("php", "<?php\n$a = <<<B\nc {$d # e\n} f\nB;\ng();\n", "<?php\n$a = <<<B\nc {$d} f\nB;\ng(); // e\n", False),
	# 同じ本文の行末の物が並び，本文の並びの対応が別の物へずれる時も，其々のアンカーの行末に在る事を求める
	(
		"javascript",
		"if(a) // '{ b\n{ // }' c\n\td();\n\te();\n}\nif(a) { // '{ b\n\td(); // }' c\n\te();\n}\nf(a, // '{ b\n`g\nh`, // }' c\ni);\n",
		"if(a) { // '{b //}' c\n\td();\n\te();\n}\nif(a) { // '{ b\n\td(); // }' c\n\te();\n}\nf(a, `g\nh`, i); // '{b //}' c\n",
		True
	),
	(
		"javascript",
		"if(a) // '{ b\n{ // }' c\n\td();\n\te();\n}\nif(a) { // '{ b\n\td(); // }' c\n\te();\n}\nf(a, // '{ b\n`g\nh`, // }' c\ni);\n",
		"if(a) { // '{b //}' c\n\td();\n\te();\n}\nif(a) { // '{ b\n\td();\n\te(); // }' c\n}\nf(a, `g\nh`, i); // '{b //}' c\n",
		False
	)
)

def owner_self_check() -> list[str]:
	"""コメントの持ち主の照合を，条文と入力から定めた正誤対で確かめる
	正誤対の総文字数 B・字句解析と構文解析の費用 P に対して O(B+P)
	戻値：
		期待と違う対の一覧
	"""
	# 本体の文の行末に残る物と，外側の要素の閉じの後へ移った物・行を結合した行末へ移った物と，後の文へ移った物・除いた括弧の中身の行末へ移った物と，前・後の文へ移った物
	# HTML の埋込の行を結合した行末へ積んだ物と，後の文へ移った物（埋込の続きの行は HTML の全文の行で数える）
	found: list[str] = []
	body: str = "const a = <div>\n\t{\n\t\t() => {\n\t\t\tconst c = 1;"
	tail: str = "\n\t\t\tf(c);\n\t\t}\n\t}\n</div>;"
	element: str = "const a = <div>{() => {\n  const c = 1; // note\n  f(c);\n}}</div>;\n"
	script: str = (
		"<script>\nalpha.beta = (function() {\n\treturn gamma || // A\n\t\tdelta || // B\n\t\tfunction(callback) { // F\n"
		"\t\t\tepsilon(callback);\n\t\t};\n})();\n</script>\n"
	)
	joined: str = "<script>\n\talpha.beta = (function() {\n\t\treturn gamma || delta || function(callback) {"
	inner: str = "\n\t\t\tepsilon(callback);"
	closing: str = "\n\t\t};\n\t})();\n</script>\n"
	for lang, src, output, should_pass in (
		("typescriptreact", element, body + " // note" + tail + "\n", True),
		("typescriptreact", element, body + tail + " // note\n", False),
		("javascript", "f(a, // note\n\tb);\ng();\n", "f(a, b); // note\ng();\n", True),
		("javascript", "f(a, // note\n\tb);\ng();\n", "f(a, b);\ng(); // note\n", False),
		("c", "int x; // a\nint y; //!< b\nint z; //!< ; a\n", "int x; // a\nint y; //!< b\nint z; //!< a\n", True),
		("c", "int x; // a\nint y; //!< b\nint z; //!< ; c\n", "int x; // a\nint y; //!< b //!< c\nint z;\n", False),
		("c", "int x; //!< ; a\nint y;\n", "int x;\nint y; //!< a\n", False),
		("c", "int x; // a//! < b\nint y;\n", "int x; // a//! // < b\nint y;\n", True),
		("c", "int x; // a//! < b\nint y;\n", "int x; // a//!\nint y; // < b\n", False),
		("javascript", "x;\n(// note\n\ta, b);\n", "x;\na, b; // note\n", True),
		("javascript", "x;\n(// note\n\ta, b);\n", "x; // note\na, b;\n", False),
		("javascript", "x;\n(// note\n\ta, b);\ny;\n", "x;\na, b;\ny; // note\n", False),
		("html", script, joined + " // A // B // F" + inner + closing, True),
		("html", script, joined + inner + " // A // B // F" + closing, False),
		*SYNTAX_PLACES
	):
		is_passed: bool = not owner_problems(src.encode(), output.encode(), lang)
		if is_passed != should_pass:
			found.append(f"{lang}: {output!r}")
	# 埋込の複数行のトークン（値へ置き換えた CSS の文字列を含む）の続きの行は，HTML の全文の行で引く
	page: str = (
		"<p>alpha</p>\n<style>\n.alpha {\n\tcontent: \"beta gamma\";\n\tbackground: url('delta\\\nepsilon.png');\n}\n</style>\n"
		"<script>\nbeta(`gamma\ndelta`);\n</script>\n"
	)
	if (lines := literal_lines(page, "html")) != {5: 4, 10: 9}:
		found.append(f"html: {lines!r}")
	# 食違の返戻
	return found

class Case(NamedTuple):
	"""１つのテストケースと変異の観測"""

	path: Path # 入力のパス
	source: bytes # 入力
	first: Observation # 入力の観測
	stripped: Observation|None # 出力からコメントを除いた入力の観測（コメントを含まない出力は除く物が無く，其の再整形は基準テストケースの２巡目の検査と同じ為に省く）
	variant: Observation|None # 出力の行コメントの本文を長くした入力の観測（行コメントが無ければ省く）

def observe_cases(binary: str, sources: list[Path], lang: str, width: tuple[str, ...]) -> list[Case]:
	"""言語と行幅の同じテストケースと，其の出力から作る変異を観測する
	入力・出力のバイト数 B・総実行時間 T に対して O(B+T)
	引数：
		binary: フォーマッターのパス
		sources: 入力のパス
		lang: 入力の言語
		width: 行幅の指定を表す引数列
	戻値：
		テストケースの観測
	送出例外：
		OSError: テストケースを読めないか，フォーマッターを起動出来ない場合
		ValueError: 中核の出力の観測の行が１６進のテキストでない場合
	"""
	# 入力の観測と，出力から作る変異の観測
	texts: list[bytes] = [src.read_bytes() for src in sources]
	firsts: list[Observation] = observe(binary, texts, lang, width)
	marker: bytes|None = LINE_MARKERS.get(lang)
	mutations: list[tuple[int, int, bytes]] = []
	for idx, first in enumerate(firsts):
		if first.layout != first.output:
			mutations.append((idx, 0, first.layout))
		if marker and (variant := lengthen_comments(first.output, first.layout, marker)) is not None:
			mutations.append((idx, 1, variant))
	found: dict[tuple[int, int], Observation] = {
		(idx, kind): result for (idx, kind, _), result in zip(mutations, observe(binary, [text for *_, text in mutations], lang, width))
	} if mutations else {}
	# テストケースの観測の返戻
	return [
		Case(src, text, first, found.get((idx, 0)), found.get((idx, 1))) for idx, (src, text, first) in
		enumerate(zip(sources, texts, firsts))
	]

def inspect(case: Case) -> list[str]:
	"""１つのテストケースの違反の並びを返す
	入力・出力のバイト数 B に対して O(B)
	引数：
		case: テストケースと変異の観測
	戻値：
		観測・コメント非依存の違反の列
	"""
	# 中核へのコメント混入と見送の確認
	first: Observation = case.first
	problems: list[str] = []
	if "comment nodes reach the core passes" in first.errors:
		problems.append("comment nodes reach the core passes")
	if first.status:
		problems.append(f"the formatter exited with status {first.status}")
	if "[skip]" in first.errors:
		problems.append("unexpected skip")
	if problems:
		# 呼出側が期待する見送・失敗のテストケースを除いて居る為，此処へ到達した失敗を違反とする一覧の返戻
		return problems
	# コメントの持ち主の照合
	problems += owner_problems(case.source, first.output, case.path.parent.name)
	stripped_errors: str = first.errors
	if (stripped := case.stripped) is not None:
		stripped_errors = stripped.errors
		# 保護領域を持つ入力からコメントを除き，保護が入力全体に及んだ入力理由の見送（整形仕様 10.1）は中核の表現を作らず，比べる対象が無い
		is_input_skip: bool = (
			"formatting is partial" in first.errors and not stripped.status and
			re.search(r"^\[skip\] <stdin>(:[0-9]+:[0-9]+)?: parser could not read the source$", stripped_errors, re.M) is not None
		)
		if is_input_skip:
			stripped_errors = first.errors
		elif stripped.status or "[skip]" in stripped_errors:
			problems.append("the comment-free input was not formatted")
		# 出力から除いたテキストは行分割が選んだ表現を含み，原文と投影後の構文が異なる為，配置のテキストだけを照合する
		elif stripped.layout != first.layout:
			# コメントの改行に由来する文境界を消す変異，部分整形で読めない領域の切目を変える変異，囲みを除いた前後の字が繋がってトークンの分方の変わる変異は，配置を比べる対象でない（整形仕様 5.3.3，12.1）
			if (
				AWAIT_LINE_BREAK.search(first.output) is None and not is_region_moved(first, stripped) and
				not is_boundary_split(first.output, syntax_lexemes(first.errors), syntax_lexemes(stripped_errors))
			):
				problems.append("removing the comments changes the code")
			stripped_errors = first.errors
		# 出力でトークンの繋がる境界の囲みを持ち，其のコメントを除くとトークンの分方が変わる入力は，除去が意味を持つトークン境界を変える変異の為に比べず，元の入力の観測と比べる（整形仕様 5.3.3，12.1）
		elif (
			JOINT_COMMENT.search(first.output) is not None and
			is_boundary_split(first.output, syntax_lexemes(first.errors), syntax_lexemes(stripped_errors))
		):
			stripped_errors = first.errors
	# 独立コメントの本文変更に依る配置の照合
	if (variant := case.variant) is not None:
		if variant.status or "[skip]" in variant.errors:
			problems.append("the comment variant was not formatted")
		# 部分整形はパーサーが読めない領域の切目がコメントのトークンで変わり，投影後の構文が揃わない為，構文を照合しない
		# コメントが領域の内外の何方に入るかも変わる為，配置のテキストが違う時は，足した本文を除いた出力を照合する（整形仕様 12.1）
		elif (
			variant.layout != first.layout and variant.output.replace(SUFFIX, b"") != first.output if
			"formatting is partial" in first.errors else
			variant.layout != first.layout or
			variant.errors != stripped_errors and observations(variant.errors) != observations(stripped_errors)
		):
			problems.append("comment content changes the code")
	# 違反の返戻
	return problems

def inspect_group(binary: str, sources: list[Path], width: tuple[str, ...]) -> list[str]:
	"""言語と行幅の同じテストケースを観測し，入力のパスを付けた違反の並びを返す
	入力・出力のバイト数 B・総実行時間 T に対して O(B+T)
	引数：
		binary: フォーマッターのパス
		sources: 入力のパス
		width: 行幅の指定を表す引数列
	戻値：
		違反の列
	送出例外：
		OSError: テストケースを読めないか，フォーマッターを起動出来ない場合
		ValueError: 中核の出力の観測の行が１６進のテキストでない場合
	"""
	# 違反の返戻
	return [
		f"{case.path.relative_to(ROOT)}: {problem}" for case in
		observe_cases(binary, sources, sources[0].parent.name, width) for problem in inspect(case)
	]

def content_problems(binary: str) -> tuple[int, list[str]]:
	"""内容だけが違うコメントを雛形へ差し込み，比べた数と違反の並びを返す
	入力・出力の総文字数 B・総実行時間 T に対して O(B+T)
	引数：
		binary: フォーマッターのパス
	戻値：
		比べた入力数・違反の列
	送出例外：
		OSError: フォーマッターを起動出来ない場合
		subprocess.TimeoutExpired: 整形が所要時間の上限を超えた場合
		ValueError: 中核の出力の観測の行が１６進のテキストでない場合
	"""
	# 雛形とコメントの組合せの観測
	checked: int = 0
	problems: list[str] = []
	for lang, body, texts in CONTENT_GROUPS:
		base: list[str]|None = None
		base_observations: tuple[str, ...]|None = None
		for (
			text,
			(status, output, layout, errors)
		) in zip(texts, observe(binary, [body.format(text).encode() for text in texts], lang, ())):
			checked += 1
			# 見送は原文を返し，比べる整形結果を持たない
			if status or "[skip]" in errors:
				problems.append(f"{lang}: {text}: not formatted (status {status})")
				continue
			# 雛形は全てコードを持つ為，観測の欠けた空の配置同士の一致を認めない
			if not layout.strip():
				problems.append(f"{lang}: {text}: the core layout observation is missing or empty")
				continue
			code: list[str]
			normal: list[str]
			code, normal = layout.decode(errors="surrogateescape").split("\n"), output.decode(errors="surrogateescape").split("\n")
			base = base or code
			current_observations: tuple[str, ...] = observations(errors)
			if base_observations is None:
				base_observations = current_observations
			elif current_observations != base_observations:
				problems.append(f"{lang}: {text}: core observations differ from the first variant")
			# コメントの内容で配置が変わらない事（中核の出力はディレクティブコメントも含めて全てのコメントを置かない，整形仕様 2.2）
			if code != base:
				problems.append(f"{lang}: {text}: layout differs from the first variant")
			# 通常の出力は配置の行を変えず，空でないコメントの行だけを足す事
			remaining: int
			changes: list[tuple[int, bytes|None]]
			remaining, changes = line_changes([line.encode() for line in code], [line.encode() for line in normal], b"")
			if remaining or any(not normal[idx].strip() for idx, _ in changes):
				problems.append(f"{lang}: {text}: output does not preserve code lines with nonempty comment insertions")
	# 比べた数と違反の返戻
	return checked, problems

def embedded_problems(binary: str) -> tuple[int, list[str]]:
	"""埋込の対照・通常注記・長い本文の親の中核と，完成した子の契約を照合する
	テストケース数 F・幅数 W・最大の入出力文字数 L・実行時間 T に対して最悪 O(FW(L²+T))
	引数：
		binary: フォーマッターのパス
	戻値：
		整形を試みた入力数と違反の列
	"""
	# 埋込の対照入力の準備
	# 原入力を基に本文だけを長くし，出力を変異入力又は期待テキストに転用しない
	checked: int = 0
	problems: list[str] = []
	native_cases: list[tuple[str, str, str]] = []
	ext: str = "補足" * 80 # 注記の本文へ足す語（行幅を超える長さで，本文の切詰も検出する）
	for case in EMBEDDED_GROUPS:
		if case.commented.count(case.marker) != 1:
			problems.append(f"embedded {case.name}: the fixture has no unique comment marker")
			continue
		variants: tuple[str, ...] = case.plain, case.commented, case.commented.replace(case.marker, case.marker + ext, 1)
		for width in "128", "32", "0":
			base: bytes|None = None
			base_observations: tuple[str, ...]|None = None
			results: list[Observation] = observe(binary, [src.encode() for src in variants], "html", ("--chars", width))
			for variant, (src, (status, output, layout, errors)) in enumerate(zip(variants, results)):
				checked += 1
				label: str = f"embedded {case.name}, width {width}, variant {variant}"
				try:
					current_observations: tuple[str, ...] = observations(errors)
					if base_observations is None:
						base_observations = current_observations
					elif current_observations != base_observations:
						problems.append(f"{label}: core observations differ from the first variant")
					# 無変更の原文返戻・見送・部分整形を，通常のテストケースの検証成功にしない
					if status or any(
						reason in errors for reason in
						("[skip]", "Embedded code was left as is", "formatting is partial", "comment nodes reach the core passes")
					):
						problems.append(f"{label}: a variant was not completely formatted: status={status}; {errors}")
						continue
					# 空の子でも親にはタグが在り，観測無の空文字列同士の一致を認めない
					if not layout.strip():
						problems.append(f"{label}: the parent layout observation is missing or empty")
						continue
					if not variant:
						base = layout
					elif base is None or base != layout:
						problems.append(f"{label}: child comments changed the parent CodeOnly output or the control failed")
					original_tag: str
					original_child: str
					tag: str
					child: str
					layout_tag: str
					code_child: str
					original_tag, original_child = embedded_child(src.encode())
					tag, child = embedded_child(output)
					layout_tag, code_child = embedded_child(layout)
					if original_tag != tag or tag != layout_tag:
						problems.append(f"{label}: the owning element changed")
					# 此の非空テストケースは全てタグとコードを同行に詰めた入力で，原文返戻では必要な本体配置を満たさない
					if case.name not in ("empty-script", "empty-style") and output == src.encode():
						problems.append(f"{label}: the compact original was returned without formatting")
					if case.marker in layout.decode("UTF-8"):
						problems.append(f"{label}: child comment text reached the parent CodeOnly output")
					if output.decode("UTF-8").count(case.marker) != child.count(case.marker):
						problems.append(f"{label}: a child comment escaped its owning element")
					# 保持した注記の本文を切り詰めて幅検査を擦り抜けない事の確認
					if variant and case.marker in child and case.marker + (ext if variant == 2 else "") not in child:
						problems.append(f"{label}: the retained comment body was truncated or changed")
					problems += [f"{label}: {problem}" for problem in embedded_shape_problems(case, child, code_child, width, bool(variant))]
					# 行末空白やタブを含む完成した子を其の儘実行し，入力と手で定めた値の双方へ照合する
					if case.expected is not None:
						native_cases.extend(((label + " input", original_child, case.expected), (label + " output", child, case.expected)))
				except (OSError, subprocess.SubprocessError, ValueError) as e:
					problems.append(f"{label}: the observation failed: {e}; stderr={getattr(e, 'stderr', None)!r}")
	# 完成 HTML から取得した子の処理系での判定（CSS はトークン境界だけを確認する）
	if native_cases:
		problems += embedded_native_problems(native_cases)
	else:
		problems.append("embedded: no native JavaScript cases were prepared")
	print(f"embedded contracts: {checked} inputs, {len(native_cases)} native candidates; CSS native semantics not checked")
	# 入力数と違反の返戻
	return checked, problems

def main() -> int:
	"""テストケースの中核の出力を比べ，違反が有れば非零で終える
	テストケース数 F・総入出力文字数 B・実行時間 T に対して最悪 O(B²+FT+F log F)
	戻値：
		全検査に成功した場合は０，其の他は１
	送出例外：
		OSError: 参照するファイルの読書き又は子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
		ValueError: 読み込んだ値が呼出先の受け入れる形式でない場合
	"""
	# 基準テストケースとフォーマッターの準備
	product: Path = Path(sys.argv[1]).absolute() if len(sys.argv) > 1 else ROOT / "build/shavefmt"
	binary: str = str(product.with_name("shavefmt_observed" + product.suffix))
	groups: dict[tuple[str, tuple[str, ...]], list[Path]] = {}
	settings: dict[Path, dict[str, str]] = read_settings(GOLDEN)
	for src in sorted(GOLDEN.glob("*/*.in")):
		own: dict[str, str] = settings.get(src, {})
		if not own.keys() & REJECTIONS:
			width: tuple[str, ...] = ("--chars", own["chars"]) if "chars" in own else ()
			groups.setdefault((src.parent.name, width), []).append(src)
	failures: list[str] = mutation_self_check() + owner_self_check()
	# 観測は量が多い為，１回の起動の入力を区切り，纏まり毎に照合迄を終える
	batches: list[tuple[list[Path], tuple[str, ...]]] = [
		(sources[start:start + BATCH], width) for (_, width), sources in groups.items() for start in range(0, len(sources), BATCH)
	]
	# 纏まり毎の観測は互いに独立な為，同時に走らせるプロセスの数 (`SHAVEFMT_JOBS`) で分ける（結果はテストケースの順に集める）
	with concurrent.futures.ProcessPoolExecutor(max_workers=JOBS) as pool:
		for problems in pool.map(inspect_group, itertools.repeat(binary), *zip(*batches)):
			failures += problems
	# テストケースの違反の報告
	for failure in failures:
		print(f"FAIL comment separation: {failure}", file=sys.stderr)
	print(f"comment separation: {sum(map(len, groups.values()))} cases, {len(failures)} failed")
	# 確認済の補助の処理系が無く，文法の読みだけで位置を確かめた言語の表示
	for lang, parser in AUXILIARY_PARSERS.items():
		if not has_confirmed_parser(lang):
			print(f"comment separation: {lang} positions not confirmed by {parser.get_identity()}")
	# 内容差のテストケースの照合と報告
	contents: int
	problems: list[str]
	contents, problems = content_problems(binary)
	embedded_count: int
	embedded_failures: list[str]
	embedded_count, embedded_failures = embedded_problems(binary)
	problems += embedded_failures
	contents += embedded_count
	for problem in problems:
		print(f"FAIL comment content: {problem}", file=sys.stderr)
	print(f"comment content: {contents} cases, {len(problems)} failed")
	# 違反が有れば非零の返戻
	return 1 if failures or problems else 0

if __name__ == "__main__":
	sys.exit(main())
