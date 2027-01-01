#! /usr/bin/env python3
"""テストケースの変種での性質の検査（整形仕様 2.3, 2.5, 8.5, 11.3）
`golden_test.sh` はテストケース毎に定めた１つの幅と原文の儘の入力でしか整形しない
此処では整形を拒むテストケース（一覧の `fail` / `skip`）を除く各テストケースを分割の無い幅と複数の狭い幅で整形し，次を確かめる
何れの幅でも整形を拒まれず見送られない（正常な入力の整形の拒否は整形仕様 2.5 に反する）
２巡目が１巡目と一致する（冪等性は行幅に依らず成り立つ，整形仕様 2.3）
各行幅の整形結果と期待する出力 (`.out`) で，独立コメントが後続の文をアンカーとする規則を満たす（整形仕様 8.5）
同じ出力から消えた通常コメントの数が，落とした事の通知の数を超えない（整形仕様 8.6，11.3）
深さは後続のコード行（閉括弧・節の見出を含む）の深さに一致し，後続が無ければ最上位（埋込の領域は親の閉タグのコード行）の深さに在り，タブでインデントする
原文でコメントの後に在ったトークンを追い越さず，原文でコメントの前に在ったトークンを持つ後の行より前へ遡らない
行頭へ置けない行（JSX の要素の中・Rust の複数行リテラルの継続行）がアンカーの行なら，其の領域の始まる行の前を許す（整形仕様 8.5, 8.6）
ドキュメントは統合・項目同期（整形仕様 8.4）と，同じ定義の見出への対応に従ってアンカーを検査する
加えて各行の末尾へ空白とタブを足した入力でも，終了コードが契約（整形仕様 11.3 の `0` / `1` / `2`）に収まる事を確かめる
逐語の領域の空白だけの行は行頭の空白の数が行末を越える形に為り，位置の計算を符号無で行うと反転する
使方：`python3 tools/verify_case_variants.py [フォーマッター]`
"""

from __future__ import annotations

from cpp_lex import CPP_NUMBER, CPP_RAW_HEAD, cpp_source
from format_batch import format_batch, Formatted
from golden_settings import read_settings, REJECTIONS

from semantic_core import (
	classic_script_source,
	cpp_semantic_parens,
	DIRECTIVE_NOTATIONS,
	DOC_DOXYGEN_LANGS,
	doc_records,
	DocIndex,
	dump_ast,
	error_spans,
	has_error,
	is_markup_script,
	JS_FUNCTION_SCOPES,
	LINE_LITERAL_LANGS,
	literal_ranges,
	Node,
	outer_header_comments,
	parse_dump,
	parser_ext,
	source_leaves,
	split_statement_spans,
	terminated_function,
	tree_parents
)

from semantic_tables import LANGS, TRANSFORM_FUNCTIONS

import ast
import contextlib
import heapq
import io
import itertools
import os
import re
import sys
import tokenize
import unicodedata
import concurrent.futures

from bisect import bisect_left, bisect_right
from collections import Counter, deque, OrderedDict
from functools import lru_cache
from html import unescape
from pathlib import Path
from typing import NamedTuple
from collections.abc import Callable, Iterator, Sequence
from html.entities import name2codepoint

# 検査のパスと実行設定
ROOT: Path = Path(__file__).resolve().parent.parent
GOLDEN: Path = ROOT / "test_data/golden"
# 同時に走らせる検査のプロセスの数（`tools/golden_test.sh` と同じ `SHAVEFMT_JOBS`，既定は２）
JOBS: int = max(1, int(os.environ.get("SHAVEFMT_JOBS", "2")))
# １回の起動で整形するテストケースの数
BATCH: int = 64
# 何も分割されない幅
WIDE: str = "1000000"
# 掃引する狭い行幅（テストケース毎の幅での冪等性は `golden_test.sh` が確かめる）
WIDTHS: tuple[str, ...] = "12", "40"

# 言語毎の独立コメントの開始のテキスト（行コメントの記号を先に置き，プリプロセッサーディレクティブ・属性・私有名等の `#` をコメントと見做さない）
# `verify_comment_separation.py` も此の表から行コメントの記号を引く
OPENERS: dict[str, tuple[str, ...]] = {
	"c": ("//", "/*"),
	"cpp": ("//", "/*"),
	"h": ("//", "/*"),
	"csharp": ("//", "/*"),
	"java": ("//", "/*"),
	"go": ("//", "/*"),
	"rust": ("//", "/*"),
	"kotlin": ("//", "/*"),
	"swift": ("//", "/*"),
	"php": ("//", "/*", "# "),
	"javascript": ("//", "/*"),
	"javascriptreact": ("//", "/*"),
	"typescript": ("//", "/*"),
	"typescriptreact": ("//", "/*"),
	"ruby": ("#", "=begin"),
	"python": ("#",),
	"json": ("//", "/*"),
	"jsonc": ("//", "/*"),
	"html": ("<!--",),
	"css": ("/*",),
	"scss": ("//", "/*")
}

# HTML の埋込の領域の要素と中身の言語
EMBEDDED: dict[str, str] = {"script": "javascript", "style": "css"}
# 引用属性内の > を開始タグの終端としない
EMBEDDED_TAG: re.Pattern[str] = re.compile(r"""<(script|style)(?=[\s/>])((?:[^>'"]|'[^']*'|"[^"]*")*)>""", re.I)
# 属性を値ごと読み，名前の一部分や別の属性の引用値を `type` と見做さない
ATTRIBUTE: re.Pattern[str] = re.compile(r"""([^\s/=<>]+)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>]+)))?""")
EMBEDDED_CLOSE: dict[str, re.Pattern[str]] = {name: re.compile(rf"</{name}\s*>", re.I) for name in EMBEDDED}

SCRIPT_TYPES: set[str] = {
	"application/ecmascript",
	"application/javascript",
	"application/x-ecmascript",
	"application/x-javascript",
	"text/ecmascript",
	"text/javascript",
	"text/javascript1.0",
	"text/javascript1.1",
	"text/javascript1.2",
	"text/javascript1.3",
	"text/javascript1.4",
	"text/javascript1.5",
	"text/jscript",
	"text/livescript",
	"text/x-ecmascript",
	"text/x-javascript"
}

# 囲みの記法の開始と終端（終端迄の継続行はコードの行でない）
BLOCKS: dict[str, str] = {"/*": "*/", "<!--": "-->", "=begin": "=end"}
# ネストのブロックコメントを持つ言語と開始・終端のトークン
NESTED_COMMENT_LANGS: tuple[str, ...] = "rust", "kotlin", "swift"
COMMENT_DELIMITERS: re.Pattern[str] = re.compile(r"/\*|\*/")
# 三重の引用符の文字列を持つ言語（中の記号をコメントと見做さない）
TRIPLE_QUOTE_LANGS: tuple[str, ...] = "python",
# Unicode の空白 (Zs) をトークンの間の空白と読む言語と，其の字
UNICODE_SPACE_LANGS: tuple[str, ...] = "csharp", "javascript", "javascriptreact", "typescript", "typescriptreact"
UNICODE_SPACES: str = "\u00a0\u1680\u2000\u2001\u2002\u2003\u2004\u2005\u2006\u2007\u2008\u2009\u200a\u202f\u205f\u3000"
# トークンの前に Unicode のエスケープを読む言語（Java 言語仕様 3.3）
UNICODE_ESCAPE_LANGS: tuple[str, ...] = "java",
UNICODE_ESCAPE: re.Pattern[str] = re.compile(r"\\u+([0-9A-Fa-f]{4})")
# ヒアドキュメント（開始の行の次の行から終端の語の行迄が本文）を持つ言語
HEREDOC_LANGS: tuple[str, ...] = "ruby",
HEREDOC_START: re.Pattern[str] = re.compile(r"<<[~-]?(['\"`]?)([A-Za-z_]\w*)\1")
# PHP の地の文を終え，コードを始めるタグ（短い形を含み，`<?php` は空白・改行又は入力の終わりが続く物だけ）
PHP_OPEN: re.Pattern[str] = re.compile(r"<\?(?!php)|<\?php(?=\s|\Z)", re.I)
# 行頭（桁０）を必須とする記法（インデントしない為に深さを比べない，終端も行頭の物だけ）
COLUMN_ZERO: tuple[str, ...] = "=begin",
# 要素・文の区切（正規化で増減する為にアンカーの照合に用いない）
SEPARATORS: tuple[str, ...] = ",", ";"

# 正規化で増減し，又は綴りの変わる記号と語（トークンの対応の区分に用いない）
ADJUSTED_TOKENS: frozenset[str] = (
	frozenset(("(", ")", ",", ";", "[", "]", "const", "final", "let", "mut", "return", "val", "var", "{", "}"))
)

# 丸括弧の後に本体（空文の `;` を含む）が続く節の語
CLAUSE_WORDS: tuple[str, ...] = "catch", "elseif", "fixed", "for", "foreach", "if", "lock", "switch", "using", "while", "with"
# ドキュメントの開始のテキスト（見出の中の宣言の部分へ付く物は其の部分に保ち，定義へ付く物だけを同期する，整形仕様 8.1，8.4）
DOCUMENTS: tuple[str, ...] = "/*!", "/**", "//!", "///"

# 引用属性を含む XML タグと，同期で補う空のタグ・Markdown の見出と項目の骨格（引用内の記号・改行はタグの境界でない）
DOCUMENT_MARKUP: re.Pattern[str] = re.compile(
	r"""</?[A-Za-z](?:[^<>"']|"[^"]*"|'[^']*')*>|"""
	r"""(?m:^[^\S\n]*(?:@(?:(?:param|template|tparam|typeparam)(?:[^\S\n]+<[^>\n]+>|[^\S\n]+\w+)|return|returns)|"""
	r"""\#+[^\S\n]+(?:Arguments|Returns)|[*-][^\S\n]+`[^`\n]+`)[^\S\n]*$)"""
)

# ドキュメントを通常のコメントと同じ記法で書く言語の，ドキュメントを付ける定義の語（整形仕様 8.1）
LINE_DOCUMENT_HEADS: dict[str, tuple[str, ...]] = {"go": ("const", "func", "type", "var"), "ruby": ("class", "def", "module")}
# 引用符の無い `url()` の引数を１つのトークンとする言語（中の `//`，`/*` はコメントでない，トークン間空白仕様 3.3）
URL_LANGS: tuple[str, ...] = "css", "scss"
# 本体の開きの記号（持たない本体の前のコメントは，見出の部品が後に続く物だけが見出の中に在る）
BODY_OPENINGS: tuple[str, ...] = "{", "="
# ECMAScript の文法を読む言語
SCRIPT_LANGS: tuple[str, ...] = "javascript", "javascriptreact", "typescript", "typescriptreact"
# 言語の表と名前の異なる言語の，構文木を読むキー（`.h` は C++ の文法，整形仕様 3.1）
TREE_LANGS: dict[str, str] = {"h": "cpp", "javascriptreact": "javascript", "typescriptreact": "tsx"}
# JSX を書ける言語
MARKUP_LANGS: tuple[str, ...] = "javascript", "javascriptreact", "typescriptreact"
# JSX の要素を始める `<` の前に置ける語（其の他の語・閉括弧の後の `<` は比較か型引数）
MARKUP_LEADS: tuple[str, ...] = "await", "case", "default", "return", "yield"
# JSX の要素の中の文脈（行頭へ独立コメントを置けない）
MARKUP_INSIDE: tuple[str, ...] = "children", "close", "self", "tag"
# 識別子・数値のトークン
WORD: re.Pattern[str] = re.compile(r"[\w$@]+")
# 出力から消えた通常コメントの照合で，本文と見做さない XML のタグ
MARKUP_TAG: re.Pattern[str] = re.compile(r"</?[A-Za-z][^<>]*>")
# 対象の仮引数が無い為に，ドキュメントへの統合の後で除く項目（整形仕様 8.4）
PARAMETER_ITEM: re.Pattern[str] = re.compile(r"[@\\\\]t?param")
# C 系の行の継続（後に空白の在る物とトライグラフを含む）
LINE_SPLICE: re.Pattern[str] = re.compile(r"(?:\\|\?\?/)[ \t]*\n")
# コメントを落とした事の通知
DROP_NOTICE: str = "comment dropped ("
# 論理行の頭と，本文の無い末尾に積んだ記号（区切子として読んだ `!` の後に残る `<` を含み，何れも本文の字でない，整形仕様 8.3，8.5.5）
STACKED_MARKS: dict[str, tuple[str, str]] = {"//": (r"//(?:[/!]<?(?=[ \t]|$))?", r"//[/!]?<?"), "#": ("#", "#")}

# 言語毎の行形式の記号だけを読む，頭と末尾の照合（其の言語の記号でない `#`・`<`・`*` は本文の字であり，末尾の記号の前の空白は，全角の記号の後では整形で除く）
STACKED: dict[str, tuple[re.Pattern[str], re.Pattern[str]]] = {
	lang: (
		re.compile(rf"(?:(?:{'|'.join(head for head, _ in marks) or '(?!)'})[ \t]*)+"),
		re.compile(rf"(?:(?:[ \t]+|(?<=[^\w\x00-\x7F]))(?:{'|'.join(tail for _, tail in marks) or '(?!)'}))+[ \t]*$")
	) for lang, marks in (
		(lang, [marks for mark, marks in STACKED_MARKS.items() if mark in map(str.rstrip, openers)]) for lang, openers in
		{"": ("//",), **OPENERS}.items()
	)
}

# 言語毎の，行頭・空白・区切子の後と，前の空白を整形で除いた全角の記号の後の末尾に積んだ，前のメンバーのドキュメントの記号（`//` を行形式の記号としない言語は無し，整形仕様 8.5.5）
STACKED_MEMBER: dict[str, re.Pattern[str]] = {
	lang: re.compile(
		r"(?:(?<![^ \t\n\u3000．。！？!?])|(?<=[^\w\x00-\x7F])(?=//!<[ \t]*$))//!<(?=[ \t]|$)" if
		"//" in map(str.rstrip, openers) else
		r"(?!)",
		re.MULTILINE
	) for lang, openers in {"": ("//",), **OPENERS}.items()
}

# 言語毎の行コメントの開始記号の並び（行形式の無い言語では，本文を繋ぐ時に添える `//` を読む）
LINE_OPENINGS: dict[str, re.Pattern[str]] = {
	lang:
	re.compile("|".join(rf"\A{mark}+ ?" for mark in map(str.rstrip, openers) if mark in STACKED_MARKS) or r"\A//+ ?") for lang,
	openers in {"": ("//",), **OPENERS}.items()
}

# 囲みのドキュメントの継続行の頭の `*` を，処理系が行毎に除く言語と其の綴り（其の他は全ての継続行に在る時だけ１つを除く）
DECORATIONS: dict[str, str] = {
	**dict.fromkeys(("c", "cpp", "h", "java", "kotlin"), r"\*+"),
	**dict.fromkeys(("swift", "php", "javascript", "javascriptreact", "typescript", "typescriptreact"), r"\*")
}

# 行頭の空白（本文を複写せず，改行を越えない）
LINE_INDENT: re.Pattern[str] = re.compile(r"[^\S\n]*")
TAB_INDENT: re.Pattern[str] = re.compile(r"\t*")

# 正規表現又は区切付リテラルを読むパーサーの拡張子
REGEX_EXTS: dict[str, str] = {
	"csharp": "cs",
	"java": "java",
	"rust": "rs",
	"kotlin": "kt",
	"swift": "swift",
	"javascript": "js",
	"javascriptreact": "jsx",
	"typescript": "ts",
	"typescriptreact": "tsx",
	"ruby": "rb",
	"css": "css",
	"scss": "scss"
}

# Rust の生文字列の開き
RAW_STRING_HEAD: re.Pattern[str] = re.compile(r'(?:b|c)?r#*"')

# Rust の文字リテラルは１文字又は規定のエスケープだけを囲み，ライフタイム・ラベルを取り込まない
RUST_CHAR_LITERAL: re.Pattern[str] = (
	re.compile(r"'([^'\\\n\r\t]|\\(?:[\"'\\nrt0]|x[0-7][0-9A-Fa-f]|u\{(?:[0-9A-Fa-f]_*){1,6}\}))'")
)

# バイト文字は非 ASCII の字と Unicode エスケープを含まず，１６進の全てのバイトを許す
RUST_BYTE_CHAR_LITERAL: re.Pattern[str] = re.compile(r"'([^'\\\n\r\t\x80-\U0010FFFF]|\\(?:[\"'\\nrt0]|x[0-9A-Fa-f]{2}))'")
# Swift の拡張の区切の文字列・正規表現の開き
RAW_LITERAL_HEAD: re.Pattern[str] = re.compile(r'#+["/]')
# 各行の末尾へ足す字（空白とタブの双方を１回の変異で通す）
SUFFIX: bytes = b" \t"

# 条文から定めたコメント分類・深さ・区切の正誤対
# 各組は名前・言語・テキスト・実際のコメント本文・深さの違反数・区切の違反数
SELF_CHECK_CASES: list[tuple[str, str, str, tuple[str, ...], int, int]] = [
	("連結後のコメント", "cpp", "/\\\n/ note\nx();\n", ("// note",), 0, 0),
	("生文字列内の連結取消", "cpp", "const char *s=R\"(a)\\\n\" // hidden\nb)\";\n// real\nx();\n", ("// real",), 0, 0),
	("C++ の桁区切の後のコメント", "cpp", "int n=1'000; // note\n", ("// note",), 0, 0),
	("C++ の数値と文字リテラル", "cpp", "int n=0xAB'CD; char c='\"'; // note\n", ("// note",), 0, 0),
	("前置のバイト順記号", "c", "\ufeffg(); // real\n", ("// real",), 0, 0),
	("C++ のネストしない囲み", "cpp", "void f(){\n\t/* outer /* inner */\n\tx();\n}\n", ("/* outer /* inner */",), 0, 0),
	("生文字列の注記記号", "cpp", "const char *s = R\"tag(\n\t// literal\n)tag\";\n// real\nx();\n", ("// real",), 0, 0),
	("生文字列の外の深さ違反", "cpp", "const char *s = u8R\"tag(\n\t// literal\n)tag\";\n\t// real\nx();\n", ("// real",), 1, 0),
	("Java のテキストブロック", "java", "class A { String s = \"\"\"\n\t// literal\n\"\"\"; }\n", (), 0, 0),
	(
		"Rust のネストしたコメントの深さ1",
		"rust",
		"fn f() {\n/*! outer /* inner */ tail */\n\tx();\n}\n",
		("/*! outer /* inner */ tail */",),
		1,
		0
	),
	(
		"Rust のネストしたコメントの深さ0",
		"rust",
		"fn f() {\n\t/*! outer /* inner */ tail */\n\tx();\n}\n",
		("/*! outer /* inner */ tail */",),
		0,
		0
	),
	("Rust の生文字列", "rust", "const S: &str = r#\"\n\t// literal\n\"#;\n", (), 0, 0),
	(
		"Kotlin のネストしたコメントの深さ1",
		"kotlin",
		"fun f() {\n/*! outer /* inner */ tail */\n\tx();\n}\n",
		("/*! outer /* inner */ tail */",),
		1,
		0
	),
	(
		"Kotlin のネストしたコメントの深さ0",
		"kotlin",
		"fun f() {\n\t/*! outer /* inner */ tail */\n\tx();\n}\n",
		("/*! outer /* inner */ tail */",),
		0,
		0
	),
	("Kotlin の複数行文字列", "kotlin", "val s = \"\"\"\n\t// literal\n\"\"\"\n", (), 0, 0),
	("Kotlin の補間内の実コメント", "kotlin", "val s = \"\"\"\n${f(\n// real\n1)}\n\"\"\"\n", ("// real",), 0, 0),
	(
		"Swift のネストしたコメントの深さ1",
		"swift",
		"func f() {\n/*! outer /* inner */ tail */\n\tx();\n}\n",
		("/*! outer /* inner */ tail */",),
		1,
		0
	),
	(
		"Swift のネストしたコメントの深さ0",
		"swift",
		"func f() {\n\t/*! outer /* inner */ tail */\n\tx();\n}\n",
		("/*! outer /* inner */ tail */",),
		0,
		0
	),
	("拡張の正規表現", "swift", "let r=#/[//]/# // real\n", ("// real",), 0, 0),
	("Swift の複数行文字列", "swift", "let s = \"\"\"\n\t// literal\n\"\"\"\n", (), 0, 0),
	("Swift の補間内の実コメント", "swift", "let s = \"\"\"\n\\(f(\n// real\n1))\n\"\"\"\n", ("// real",), 0, 0),
	("Swift の拡張の区切の複数行文字列", "swift", "let s = #\"\"\"\n  // literal\n  \"\"\"#\n// real\nx()\n", ("// real",), 0, 0),
	("Swift の拡張の区切の後の深さ違反", "swift", "let s = #\"\"\"\n  // literal\n  \"\"\"#\n  // real\nx()\n", ("// real",), 1, 0),
	("Swift の拡張の区切の補間内の実コメント", "swift", "let s = #\"\"\"\n\\#(f(\n// real\n1))\n  // literal\n\"\"\"#\n", ("// real",), 0, 0),
	("閉じ波括弧の深さ", "javascript", "if(x){\n\tg();\n// close\n}\n", ("// close",), 0, 0),
	("閉じ波括弧より深い物", "javascript", "if(x){\n\tg();\n\t// close\n}\n", ("// close",), 1, 0),
	("正規表現の文字集合", "javascript", "const r=/[//]/; // real\n", ("// real",), 0, 0),
	("正規表現の後の区切違反", "javascript", "const r=/[//]/;  // real\n", ("// real",), 0, 1),
	("除算の後の区切", "javascript", "value / divisor; // real\n", ("// real",), 0, 0),
	("除算の後の区切違反", "javascript", "value / divisor;  // real\n", ("// real",), 0, 1),
	("文頭の正規表現", "javascript", "if(x) /[//]/.test(y); // real\n", ("// real",), 0, 0),
	("式本体の後の除算", "javascript", "const r=function(){} / divisor; // real\n", ("// real",), 0, 0),
	("独立した複数のコメント", "javascript", "\t/* first */ // second\n\tg();\n", ("/* first */", "// second"), 0, 0),
	("囲みの後の行末コメント", "javascript", "g(); /* first */ // second\n", ("/* first */", "// second"), 0, 0),
	("行末へ積むタブの区切", "javascript", "g();\t// first\t// second\n", ("// first\t// second",), 0, 0),
	("Unicode の前置区切", "javascript", "g();\u00a0// real\n", ("// real",), 0, 1),
	("JSX の正規表現", "javascriptreact", "const r=<p>{/[//]/.test(x)}</p>; // real\n", ("// real",), 0, 0),
	("正規表現のエスケープとフラグ", "typescript", "const r=/[\\/]/g; // real\n", ("// real",), 0, 0),
	("後置増減の後の除算", "typescript", "value++ / divisor; // real\n", ("// real",), 0, 0),
	("TSX の正規表現", "typescriptreact", "const r=<p>{/[//]/.test(x)}</p>; // real\n", ("// real",), 0, 0),
	("JSX の本文の開始記号", "javascriptreact", "const e=<p>a /* b</p>; // real\n", ("// real",), 0, 0),
	("TSX の本文の行コメントの記号", "typescriptreact", "const e=<p>a // b</p>; // real\n", ("// real",), 0, 0),
	("括弧の中の記号の前の空白", "javascript", "g(); // (a\t // b)\n", ("// (a\t // b)",), 0, 0),
	("括弧の後へ積んだ記号の区切違反", "javascript", "g(); // (a)  // b\n", ("// (a)  // b",), 0, 1),
	("対応の無い開括弧の後へ積んだ記号の区切違反", "javascript", "g(); // (a  // b\n", ("// (a  // b",), 0, 1),
	("積んだ記号の前の全角スペース", "python", "g() # a\u3000# b\n", ("# a\u3000# b",), 0, 1),
	("短縮補間の開始記号", "ruby", "a=\"#@alpha #@@alpha #$alpha\"\nb=`#@alpha`\nc=%Q[#@alpha]\nd=/#@alpha/\n# real\n", ("# real",), 0, 0),
	("正規表現内の井桁", "ruby", "r=/#/ # real\n", ("# real",), 0, 0),
	("正規表現の後の区切違反", "ruby", "r=/#/  # real\n", ("# real",), 0, 1),
	("通常の除算", "ruby", "r=a / b / c # real\n", ("# real",), 0, 0),
	("正規表現の実引数", "ruby", "puts /#/ # real\n", ("# real",), 0, 0),
	("区切付文字列", "ruby", "r=%q{#} # real\n", ("# real",), 0, 0),
	("正規表現の補間内のコメント", "ruby", "r=%r{#{x # real\n}}\n", ("# real",), 0, 0),
	("文字列の補間内のコメント", "ruby", "s=\"head\n#{f(1,\n# real\n2)}\"\n", ("# real",), 0, 0),
	("補間後の逐語の本文", "ruby", "c=`head#{x}\n# data\ntail`\n# real\nf()\n", ("# real",), 0, 0),
	("区切付正規表現", "ruby", "r=%r{[#]} # real\n", ("# real",), 0, 0),
	("行頭の垂直タブ", "python", "\v# c\n", ("# c",), 0, 0),
	("末尾の閉じタグの深さ０", "html", "<script>\n\tf();\n// tail\n</script>\n", ("// tail",), 0, 0),
	("末尾の閉じタグより深い物", "html", "<script>\n\tf();\n\t// tail\n</script>\n", ("// tail",), 1, 0),
	("ネストの閉じタグの深さ１", "html", "<div>\n\t<style>\n\t\tp{}\n\t/* tail */\n\t</style>\n</div>\n", ("/* tail */",), 0, 0),
	("ネストの閉じタグより深い物", "html", "<div>\n\t<style>\n\t\tp{}\n\t\t/* tail */\n\t</style>\n</div>\n", ("/* tail */",), 1, 0),
	("末尾より前のコードの深さ", "html", "<script>\n\t// head\n\tf();\n</script>\n", ("// head",), 0, 0),
	("末尾でないコメントの深さ", "html", "<script>\n// head\n\tf();\n</script>\n", ("// head",), 1, 0),
	("埋込の正規表現", "html", "<script>\n\tconst r=/[//]/; // real\n</script>\n", ("// real",), 0, 0),
	("完全な属性名", "html", "<script data-type=\"application/json\">\n\t// c\nx();\n</script>\n", ("// c",), 1, 0),
	("属性の等号の空白", "html", "<script type = \"text/javascript\">\n\t// c\nx();\n</script>\n", ("// c",), 1, 0),
	("空の型は既定", "html", "<script type=\"\">\n// c\nx();\n</script>\n", ("// c",), 0, 0),
	("型の部分一致を拒む", "html", "<script type=\"text/javascript-extra\">\n// c\nx();\n</script>\n", (), 0, 0),
	("別属性の値に型名", "html", "<script title='type=\"application/json\">'>\n// c\nx();\n</script>\n", ("// c",), 0, 0),
	("型の文字参照", "html", "<script type=\"text&#47;javascript\">\n// c\nx();\n</script>\n", ("// c",), 0, 0),
	("未対応の様式の型", "html", "<style type=\"text/less\">\n\t/* c */\np{}\n</style>\n", (), 0, 0),
	("HTML 風コメントの閉じの深さ", "html", "<script>\n\ts();\n\t--> x\n</script>\n", ("//  x",), 1, 0),
	("外来内容の親のコメントの閉じ", "html", "<svg><script>\n\t<!--\n\ts();\n\t-->\n</script></svg>\n", (), 0, 0),
	("外来内容の JavaScript のコメントの深さ", "html", "<svg><script>\n\t<!--\n\ts();\n\t-->\n\t// c\n</script></svg>\n", ("// c",), 1, 0),
	(
		"HTML の統合点の中の閉じの深さ",
		"html",
		"<svg><foreignObject><script>\n\ts();\n\t--> x\n</script></foreignObject></svg>\n",
		("//  x",),
		1,
		0
	),
	(
		"XHTML の親のコメントの閉じ",
		"html",
		"<html xmlns=\"http://www.w3.org/1999/xhtml\">\n<script>\n\t<!--\n\ts();\n\t-->\n</script>\n</html>\n",
		(),
		0,
		0
	),
	("Java の展開で開く引用符", "java", "String s=\\u0022// literal\\u0022; // real\n", ("// real",), 0, 0),
	("Java の偶数個のバックスラッシュ", "java", r'String s="\\u0022// literal"; // real' + "\n", ("// real",), 0, 0),
	("Java のサロゲート対のリテラル", "java", "String s=\"\\uD83D\\uDE00// literal\"; // real\n", ("// real",), 0, 0),
	("埋込のタグだけが先行する独立コメント", "html", "<script>// note\nf();\n</script>\n", ("// note",), 0, 0),
	("CRLF の開始タグと正規表現", "html", "<script\r\n>/[//]/.test(x); // note\n</script>\n", ("// note",), 0, 0),
	("CRLF の開始タグと不正な区切", "html", "<script\r\n>/[//]/.test(x);// note\n</script>\n", ("// note",), 0, 1),
	("SCSS の値とコメントの区別", "scss", ".a{background: url(//Z1);\nbackground: blue; // Z2\n}\n", ("// Z2",), 0, 0),
	("閉じない引用符の中の記号と後の区切違反", "kotlin", "val s=\"a  // b\nval u = 2  // c\n", ("// c",), 0, 1),
	("地の文の中の記号と後の区切違反", "php", "<p>// a</p>\n<?php f();  // b\n?>\n<p>// c</p>\n", ("// b",), 0, 1),
	("短い開始タグの後の区切違反", "php", "<p>// a</p>\n<? f();  // b\n?>\n", ("// b",), 0, 1),
	("空白の続かない開始タグ", "php", "<?php// a\nf();\n", (), 0, 0),
	("文字列の補間の中の記号と後の区切違反", "scss", ".a{width: \"#{/* \" */1}\"; height: \"#{// }\n1}\";  // b\n}\n", ("// b",), 0, 1)
]

# 条文から手で定めたアンカーと前置区切の移動の正誤対（整形仕様 8.1, 8.5, 8.6）
# 各組は名前・言語・原文・候補・アンカーの違反数・前置区切の記録の違反数
TRANSFER_CHECK_CASES: list[tuple[str, str, str, str, int, int]] = [
	(
		"空の兄弟の終端とラッパーの除去及び返戻の補完",
		"javascript",
		"function f(){if(a){x();}try{g();}catch{\n// catch\n}\n{\n// bare\n}const o={};}\n",
		"function f(){\n\tif(a)x();\n\ttry{\n\t\tg();\n\t// catch\n\t}catch{}\n\t// bare\n\t{}\n\tconst o={};\n\treturn;\n}\n",
		0,
		0
	),
	(
		"同名の定義毎の宣言の統合と分割",
		"cpp",
		"// one\nvoid F(){const int A=1;const int B=2;}\n// two\nvoid F(){const int A=1,B=2;}\n",
		"/** one */\nvoid F(){\n\tconst int A=1,B=2;\n\treturn;\n}\n"
		"/** two */\nvoid F(){\n\tconst int A=1;\n\tconst int B=2;\n\treturn;\n}\n",
		0,
		0
	),
	(
		"宣言の統合と分割で別の定義へ移した説明",
		"cpp",
		"// one\nvoid F(){const int A=1;const int B=2;}\n// two\nvoid F(){const int A=1,B=2;}\n",
		"/** two */\nvoid F(){\n\tconst int A=1,B=2;\n\treturn;\n}\n"
		"/** one */\nvoid F(){\n\tconst int A=1;\n\tconst int B=2;\n\treturn;\n}\n",
		2,
		0
	),
	(
		"除いた本体の終端の後続節と閉じの同行",
		"javascript",
		"if(a){for(;;){x();y();}\n// note\n}else{z();w();}\n",
		"if(a) for(;;){\n\tx();\n\ty();\n// note\n} else {\n\tz();\n\tw();\n}\n",
		0,
		0
	),
	(
		"終端の前の文へ移したコメント",
		"javascript",
		"if(a){for(;;){x();y();}\n// note\n}else{z();w();}\n",
		"if(a) for(;;){\n\tx();\n\t// note\n\ty();\n} else {\n\tz();\n\tw();\n}\n",
		1,
		0
	),
	(
		"終端の後続節を越えて移したコメント",
		"javascript",
		"if(a){for(;;){x();y();}\n// note\n}else{z();w();}\n",
		"if(a) for(;;){\n\tx();\n\ty();\n} else {\n\t// note\n\tz();\n\tw();\n}\n",
		1,
		0
	),
	("複数行ブロックの行末への変換", "c", "x();\t/* One\n Two */\ny();\n", "x();\t// One // Two\ny();\n", 0, 0),
	("ブロックの追加行へのタブの複製", "c", "x();\t/* One\n Two */\ny();\n", "x();\t// One\t// Two\ny();\n", 0, 1),
	("本文末尾のバックスラッシュ", "c", "x();\t/* C:\\\n Next */\ny();\n", "x();\t/* C: \\ */ // Next\ny();\n", 0, 0),
	("コメントに吸われる継続行", "c", "x();\t// note \\\ny();\nz();\n", "x();\t// note y();\nz();\n", 0, 0),
	("継続行の原文のタブの消失", "c", "x();\t// note \\\ny();\nz();\n", "x(); // note y();\nz();\n", 0, 1),
	("プリプロセッサーの後のコメント", "c", "#/* Continued.\n*/\\\n\nx();\n", "# // Continued\nx();\n", 0, 0),
	("単独 CR の行境界", "c", "x();\t// One\ry();\n", "x();\t// One\ny();\n", 0, 0),
	("前のメンバーのドキュメントの頭の区切子", "c", "int x; // a\nint y; //!< ; a\n", "int x; // a\nint y; //!< a\n", 0, 0),
	("前のメンバーのドキュメントの前置区切のタブの消失", "c", "int x; // a\nint y;\t//!< ; a\n", "int x; // a\nint y; //!< a\n", 0, 1),
	("本文の先頭の積んだ記号", "c", "int x; // 1\nint y; ///< ///< 1. a\n", "int x; // 1\nint y; ///< 1. a\n", 0, 0),
	("括弧の中の記号の前の空白の除去", "c", "x(); // b ( // c )\ny();\n", "x(); // b (// c)\ny();\n", 0, 0),
	("括弧の中の記号を持つ記録のタブの消失", "c", "x();\t// b ( // c )\ny();\n", "x(); // b (// c)\ny();\n", 0, 1),
	("括弧の中の記号の前へ移したタブ", "c", "x();\t// b ( // c )\ny();\n", "x(); // b (\t// c)\ny();\n", 0, 2),
	("括弧の中へ繋いだ行末コメント", "javascript", "f(a, // ( b\nd // c )\n);\n", "f(a, d); // (b // c)\n", 0, 0),
	("括弧の中へ繋いだ記録の先頭のタブの増加", "javascript", "f(a, // ( b\nd // c )\n);\n", "f(a, d);\t// (b // c)\n", 0, 1),
	("括弧の中へ繋いだ記録の間のタブの増加", "javascript", "f(a, // ( b\nd // c )\n);\n", "f(a, d); // (b\t// c)\n", 0, 1),
	("括弧の中へ繋いだ記録の間の連続するスペース", "javascript", "f(a, // ( b\nd // c )\n);\n", "f(a, d); // (b  // c)\n", 0, 1),
	("括弧の中へ繋いだ記録の間のタブの保持", "javascript", "f(a, // ( b\nd\t \t// c )\n);\n", "f(a, d); // (b\t\t// c)\n", 0, 0),
	("括弧の中へ繋いだ記録の間のタブの消失", "javascript", "f(a, // ( b\nd\t \t// c )\n);\n", "f(a, d); // (b // c)\n", 0, 1),
	("括弧の中の記号の前の空白の整理", "javascript", "x(); // (a  // b\u3000// c\t // d)\n", "x(); // (a // b // c\t // d)\n", 0, 0),
	("括弧の中の記号の前の連続するスペース", "javascript", "x(); // (a  // b)\n", "x(); // (a  // b)\n", 0, 1),
	("括弧の中の記号の前の全角スペース", "javascript", "x(); // (a\u3000// b)\n", "x(); // (a\u3000// b)\n", 0, 1),
	("括弧の中の記号の前のタブの増加", "javascript", "x(); // (a // b)\n", "x(); // (a\t// b)\n", 0, 1),
	("保持範囲の中の記号の前の空白", "javascript", "x(); // `a  // b`\n", "x(); // `a  // b`\n", 0, 0),
	("保持範囲の中の記号の前の空白の変更", "javascript", "x(); // `a  // b`\n", "x(); // `a // b`\n", 0, 1),
	("全角スペースの後の積んだ記号", "python", "x() # 甲\u3000# 「乙」\ny()\n", "x() # 甲 # 「乙」\ny()\n", 0, 0),
	("全角スペースの後の積んだ記号のタブの増加", "python", "x() # 甲\u3000# 「乙」\ny()\n", "x() # 甲\t# 「乙」\ny()\n", 0, 1),
	("独立から全角スペースの後の積んだ記号への変化", "python", "# 甲\n# 「乙」\nx()\n", "x() # 甲\u3000# 「乙」\n", 2, 0),
	("Unicode の行境界", "csharp", "x();\t// One\u2028y();\n", "x();\t// One\ny();\n", 0, 0),
	("Unicode の行境界のタブの消失", "javascript", "x();\t// One\u2029y();\n", "x(); // One\ny();\n", 0, 1),
	("PHP の閉じタグの境界", "php", "<?php x();\t// One. Next.\n?>text\n", "<?php x();\t// One // Next ?>text\n", 0, 0),
	("PHP の閉じタグの前のタブの消失", "php", "<?php x();\t// One. Next.\n?>text\n", "<?php x(); // One // Next ?>text\n", 0, 1),
	("埋込の開始行の記録", "html", "<script>x();\t// One\ny();</script>\n", "<script>\n\tx();\t// One\n\ty();\n</script>\n", 0, 0),
	("埋込の開始行のタブの消失", "html", "<script>x();\t// One\ny();</script>\n", "<script>\n\tx(); // One\n\ty();\n</script>\n", 0, 1),
	("テンプレートの行末の移動", "javascript", "const s=`a${x\t// One\n}b`;\n", "const s=`a${x}b`;\t// One\n", 0, 0),
	("テンプレートの移動でのタブの消失", "javascript", "const s=`a${x\t// One\n}b`;\n", "const s=`a${x}b`; // One\n", 0, 1),
	("逐語補間の行末の移動", "csharp", "var s=$@\"{x\t// One\n}b\";\n", "var s=$@\"{x}b\";\t// One\n", 0, 0),
	("逐語補間の移動でのタブの消失", "csharp", "var s=$@\"{x\t// One\n}b\";\n", "var s=$@\"{x}b\"; // One\n", 0, 1),
	("Kotlin の補間の行末の移動", "kotlin", "val s=\"\"\"a${x\t// One\n}b\"\"\"\n", "val s=\"\"\"a${x}b\"\"\"\t// One\n", 0, 0),
	("Kotlin の補間のタブの消失", "kotlin", "val s=\"\"\"a${x\t// One\n}b\"\"\"\n", "val s=\"\"\"a${x}b\"\"\" // One\n", 0, 1),
	("見出と本体の間の説明の統合", "c", "int f(int x)\n// note\n{return x;}\n", "/** note */\nint f(int x) {return x;}\n", 0, 0),
	(
		"別の定義へ移した見出の説明",
		"c",
		"int f(int x)\n// note\n{return x;}\nint g(){return 0;}\n",
		"int f(int x){return x;}\n/** note */\nint g(){return 0;}\n",
		1,
		0
	),
	("前置デコレーターを越えた所属", "typescript", "class A{@dec\n/** note */\nm(){}}\n", "class A{\n/** note */\n@dec\nm(){}}\n", 0, 0),
	(
		"タグ骨格を説明の出現に数えない",
		"typescript",
		"/** first */\nfunction f(){}\n/** second\n * @return\n */\nfunction g(){}\n",
		"/** first\n * @return\n */\nfunction f(){}\n/** second\n * @return\n */\nfunction g(){}\n",
		0,
		0
	),
	(
		"XML の説明項目の並替",
		"csharp",
		"/// <returns>result</returns><summary>note</summary>\nint F(){return 1;}\n",
		"/**\n * <summary>note</summary>\n * <returns>result</returns>\n */\nint F(){return 1;}\n",
		0,
		0
	),
	(
		"XML の引用属性の継続と概要への統合",
		"csharp",
		"class Earlier {\n/// <summary>First</summary>\nvoid E() {}\n}\n"
		"class A {\n// Before\n/// <summary data=\"a\n/// >b\">First</summary>\n/// <summary data='/>'>Second</summary>\n// After\nvoid F() {}\n}\n",
		"class Earlier {\n/** <summary>First</summary> */\nvoid E() {}\n}\n"
		"class A {\n/**\n * <summary data=\"a\n * >b\">Before\n * First</summary>\n * <summary data='/>'>Second\n * After</summary>\n */\nvoid F() {}\n}\n",
		0,
		0
	),
	(
		"XML の継続属性を持つ説明の再使用",
		"csharp",
		"/// <summary data=\"a\n/// >b\">First</summary>\nvoid F() {}\n",
		"/**\n * <summary data=\"a\n * >b\">First\n * First</summary>\n */\nvoid F() {}\n",
		1,
		0
	),
	(
		"XML の引用属性を持つ別の定義への説明の移動",
		"csharp",
		"/// <summary data=\"/>\">First</summary>\nvoid F() {}\n/// <summary data='/>'>Second</summary>\nvoid G() {}\n",
		"/** <summary data=\"/>\">Second</summary> */\nvoid F() {}\n/** <summary data='/>'>First</summary> */\nvoid G() {}\n",
		2,
		0
	),
	(
		"XML タグの外の記録毎の文境界",
		"cpp",
		"// (Read.\n// Return. Close.) Next.\nint A;\n/// (Read.\n/// Return. Close.) Next.\nint B;\n",
		"// (Read\n// Return Close) Next\nint A;\n/**\n * (Read\n * Return Close) Next\n */\nint B;\n",
		0,
		0
	),
	("タグに似たコード片の出現", "cpp", "/** `<T>` */\nf();\n/** `<U>` */\ng();\n", "/** `<T>` */\nf();\n/** `<U>` */\ng();\n", 0, 0),
	("タグに似たコード片の出現の再使用", "cpp", "/** `<T>` */\nf();\n/** `<U>` */\ng();\n", "/** `<T>` */\nf();\n/** `<T>` */\ng();\n", 1, 0),
	("フェンスの物理行毎の出現", "javascript", "/*\n * ```\n * note\n */\nf();\n", "// ```\n// note\nf();\n", 0, 0),
	("フェンス本文の出現の再使用", "javascript", "/*\n * ```\n * note\n */\nf();\n", "// ```\n// note\n// note\nf();\n", 1, 0),
	("同じアンカーの別の出現", "cpp", "// note\n// note\nf();\n", "// note\n// note\nf();\n", 0, 0),
	("同じアンカーの出現の超過", "cpp", "// note\n// note\nf();\n", "// note\n// note\n// note\nf();\n", 1, 0),
	("１記録の同じ文の各出現", "cpp", "// One. One. One.\nf();\n", "// One\n// One\n// One\nf();\n", 0, 0),
	("１記録の同じ文の超過", "cpp", "// One. One. One.\nf();\n", "// One\n// One\n// One\n// One\nf();\n", 1, 0),
	("異なる本文の出現とアンカー", "cpp", "// One\nf();\n// Two\ng();\n", "// One\nf();\n// Two\ng();\n", 0, 0),
	("別の本文の出現を流用", "cpp", "// One\nf();\n// Two\ng();\n", "// One\nf();\n// One\ng();\n", 1, 0),
	("独立と行末の同じ本文", "cpp", "// note\nf(); // note\n", "// note\nf(); // note\n", 0, 0),
	("独立だけの本文の行末化", "cpp", "// note\nf();\n", "f(); // note\n", 1, 0),
	("同じ本文の別アンカー", "javascript", "a();\n// note\nb();\n// note\nc();\n", "a();\n// note\nb();\n// note\nc();\n", 0, 0),
	("同じ出現の前方への再使用", "javascript", "a();\n// note\nb();\n// note\nc();\n", "a();\n// note\n// note\nb();\nc();\n", 1, 0),
	("同じ出現の後方への再使用", "javascript", "a();\n// note\nb();\n// note\nc();\n", "a();\nb();\n// note\n// note\nc();\n", 1, 0),
	("文の分割の各出現", "javascript", "// One. Two.\na();\n", "// One\n// Two\na();\n", 0, 0),
	("同じ文の分割の各出現", "javascript", "// One. One.\na();\n", "// One\n// One\na();\n", 0, 0),
	("ドキュメントへの統合", "javascript", "// One\n// Two\nfunction f(){}\n", "/**\n * One\n * Two\n */\nfunction f(){}\n", 0, 0),
	("疑問の文末のタブ", "javascript", "x();\t// First? Second\n", "x();\t// First? // Second\n", 0, 0),
	("疑問の文末のタブの消失", "javascript", "x();\t// First? Second\n", "x(); // First? // Second\n", 0, 1),
	("感嘆の文末のタブ", "javascript", "x();\t// First! Second\n", "x();\t// First! // Second\n", 0, 0),
	("感嘆の追加行へのタブの複製", "javascript", "x();\t// First! Second\n", "x();\t// First!\t// Second\n", 0, 1),
	("囲んだコードの文末記号", "javascript", "x();\t// `x?! y` End\n", "x();\t// `x?! y` End\n", 0, 0),
	("引用を閉じる文末", "javascript", "x();\t// \"First?\" Second\n", "x();\t// \"First?\" Second\n", 0, 0),
	("括弧内の文の非分割", "javascript", "x();\t// (First? Second)\n", "x();\t// (First? Second)\n", 0, 0),
	("囲みの外の追加行のタブ", "javascript", "x();\t// (First? Second). Next\n", "x();\t// (First? Second)\t// Next\n", 0, 1),
	("引用内の文の非分割", "javascript", "x();\t// \"First? Second\"\n", "x();\t// \"First? Second\"\n", 0, 0),
	(
		"行内タグの中の文の非分割",
		"java",
		"/** {@link A First. (Second. Third.)} */\nclass B {}\n",
		"/** {@link A First (Second Third)} */\nclass B {}\n",
		0,
		0
	),
	("括弧内の記号の例", "javascript", "x();\t// (?) End\n", "x();\t// (?) End\n", 0, 0),
	("連続する文末記号", "javascript", "x();\t// First? ! Second\n", "x();\t// First? ! // Second\n", 0, 0),
	("列挙番号の点", "javascript", "x();\t// 1. First\n", "x();\t// 1. First\n", 0, 0),
	("照合出来ない行末の本文", "javascript", "x();\t// First\n", "x(); // Other\n", 0, 1),
	(
		"同じ本文を持つ２つの JSX の行末記録",
		"typescriptreact",
		"const a=<A>\n{x&&( // show\n<B/>\n)}</A>;\nconst b=<A>{x&&( // show\n<B/>\n)}</A>;\n",
		"const a=<A>{x&&(<B/>)}</A>; // show\nconst b=<A>{x&&(<B/>)}</A>; // show\n",
		0,
		0
	),
	(
		"JSX の原文のタブの保持違反",
		"typescriptreact",
		"const a=<A>\n{x&&(\t// show\n<B/>\n)}</A>;\n",
		"const a=<A>{x&&(<B/>)}</A>; // show\n",
		0,
		1
	),
	("同行へ畳んだ実引数", "ruby", "r=foo(1,\n# c\n2)\n", "# c\nr=foo(1,2)\n", 0, 0),
	("実引数のアンカーの追越", "ruby", "r=foo(1,\n# c\n2)\nf()\n", "r=foo(1,2)\n# c\nf()\n", 1, 0),
	("正規表現の補間の同行化", "ruby", "r=/a#{foo(1,\n# c\n2)}/\n", "# c\nr=/a#{foo(1,2)}/\n", 0, 0),
	("記号の補間の同行化", "ruby", "s=:\"a#{foo(1,\n# c\n2)}\"\n", "# c\ns=:\"a#{foo(1,2)}\"\n", 0, 0),
	("複数行リテラルの外の独立行", "ruby", "s=\"head\n#{foo(1,\n# c\n2)}\"\n", "# c\ns=\"head\n#{foo(1,2)}\"\n", 0, 0),
	("複数行リテラルより前の別の文の追越", "ruby", "g()\ns=\"head\n#{foo(1,\n# c\n2)}\"\n", "# c\ng()\ns=\"head\n#{foo(1,2)}\"\n", 1, 0),
	(
		"消した括弧のアンカーの行",
		"ruby",
		"def v(o,p)\n(o*p)..\n# note\n((o+1)*p-1)\nend\n",
		"def v(o,p)\n\treturn o *\n\t# note\n\tp..(o + 1) *\n\tp - 1\nend\n",
		0,
		0
	),
	(
		"消した括弧のアンカーより前の行",
		"ruby",
		"def v(o,p)\n(o*p)..\n# note\n((o+1)*p-1)\nend\n",
		"def v(o,p)\n\t# note\n\treturn o *\n\tp..(o + 1) *\n\tp - 1\nend\n",
		1,
		0
	),
	(
		"Java の展開で閉じた引用符",
		"java",
		"class A{String x=\"\\u0022; // boundary\\u000aint y;\n}\n",
		"class A {\n\tString x = \"\\u0022; // boundary\n\tint y;\n}\n",
		0,
		0
	),
	(
		"Java の展開後の前置タブの増加",
		"java",
		"class A{String x=\"\\u0022; // boundary\\u000aint y;\n}\n",
		"class A {\n\tString x = \"\\u0022;\t// boundary\n\tint y;\n}\n",
		0,
		1
	),
	("独立コメントの無い反復", "javascript", "x();\n" * 32, "x();\n" * 32, 0, 0),
	(
		"Java の展開した復帰の前置タブの増加",
		"java",
		"class A{String x=\"\\u0022; // boundary\\u000dint y;\n}\n",
		"class A {\n\tString x = \"\\u0022;\t// boundary\n\tint y;\n}\n",
		0,
		1
	)
]

# 括弧の除去・前置化・返戻の補完は，原文の後続の所属を保つ
TRANSFER_CHECK_CASES.extend(
	[
		("前置化と返戻の補完", "cpp", "void F(int &x){\n// note\n(x)++;\n}\n", "void F(int &x){\n// note\n++x;\nreturn;\n}\n", 0, 0),
		("前置化で後続を追越", "cpp", "void F(int &x){\n// note\n(x)++;\n}\n", "void F(int &x){\n++x;\n// note\nreturn;\n}\n", 1, 0),
		("宣言の統合と返戻の補完", "cpp", "void F(){int a=1;\n// note\nint b=2;}\n", "void F(){int a=1,\n// note\nb=2;return;}\n", 0, 0),
		(
			"同名のローカル型の宣言の分割",
			"java",
			"class X{void F(){class A{int c=1,\n// first\nd=2;}}\nvoid G(){class A{int c=1,\n// second\nd=2;}}}\n",
			"class X{void F(){class A{int c=1;\n// first\nint d=2;}}\nvoid G(){class A{int c=1;\n// second\nint d=2;}}}\n",
			0,
			0
		),
		("値を包む返戻の前への移譲", "rust", "fn f()->i32{\n// note\nx+y\n}\n", "fn f()->i32{\n// note\nreturn (\nx+y\n);\n}\n", 0, 0),
		("値を包む返戻の中へ移した先行コメント", "rust", "fn f()->i32{\n// note\nx+y\n}\n", "fn f()->i32{\nreturn (\n// note\nx+y\n);\n}\n", 1, 0),
		(
			"引用符と束縛と返戻の補完",
			"javascript",
			"function f(){\n// note\nlet s='x';\n}\n",
			"function f(){\n// note\nconst s=\"x\";\nreturn;\n}\n",
			0,
			0
		),
		(
			"同じ条件の後置化と記号列の折返",
			"ruby",
			"def f\nunless check(%i[a b])\nfirst\nend\n# note\nunless ready(%i[c d])\nsecond\nend\nend\n",
			"def f\nfirst unless check(%i[a b])\n# note\nsecond unless ready(%i[\nc\nd\n])\nend\n",
			0,
			0
		),
		("引用符と返戻の補完", "ruby", "def f\n# note\n'value'\nend\n", "def f\n# note\nreturn \"value\"\nend\n", 0, 0),
		(
			"条件の後置化と返戻の前への移譲",
			"ruby",
			"def f\n# note\nunless ready\nvalue\nend\nend\n",
			"def f\n# note\nreturn (\nvalue unless ready\n)\nend\n",
			0,
			0
		),
		(
			"除いた丸括弧の閉じの前のコメントを，後置化した本体の行の前へ置く形",
			"ruby",
			"if (\n\tready && valid\n\t# note\n)\n\tvalue()\nend\n",
			"# note\nvalue() if ready && valid\n",
			0,
			0
		),
		(
			"除いた丸括弧の閉じの前のコメントを，後置化した本体の行の後へ移すエラー",
			"ruby",
			"if (\n\tready && valid\n\t# note\n)\n\tvalue()\nend\n",
			"value() if ready && valid\n# note\n",
			1,
			0
		),
		(
			"後置化した条件の前のコメントを返戻の中へ移すエラー",
			"ruby",
			"def f\n# note\nunless ready\nvalue\nend\nend\n",
			"def f\nreturn (\n# note\nvalue unless ready\n)\nend\n",
			1,
			0
		),
		(
			"後置化した本体の前のコメントの保持",
			"ruby",
			"def f\nunless ready\n# note\nvalue\nend\nend\n",
			"def f\nreturn (\n# note\nvalue unless ready\n)\nend\n",
			0,
			0
		),
		(
			"後置化した本体の前のコメントを返戻の外へ移すエラー",
			"ruby",
			"def f\nunless ready\n# note\nvalue\nend\nend\n",
			"def f\n# note\nreturn (\nvalue unless ready\n)\nend\n",
			1,
			0
		),
		("返戻で包んだ既存の括弧の内側の保持", "ruby", "def f\n(\n# note\nvalue\n)\nend\n", "def f\nreturn (\n# note\nvalue\n)\nend\n", 0, 0),
		("返戻で包んだ既存の括弧の内側を外へ移すエラー", "ruby", "def f\n(\n# note\nvalue\n)\nend\n", "def f\n# note\nreturn (\nvalue\n)\nend\n", 1, 0),
		(
			"テンプレートの型のドキュメント",
			"cpp",
			"template<class T>\n/** alpha */\nstruct Box {};\n",
			"/** alpha */\ntemplate<\nclass T\n> struct Box {};\n",
			0,
			0
		),
		(
			"テンプレートの関数へ同期した通常コメント",
			"cpp",
			"template<class T>\n// alpha\nT alpha(T count){return count;}\n",
			"/** alpha */\ntemplate<\nclass T\n> T alpha(T count){return count;}\n",
			0,
			0
		),
		(
			"`.h` のテンプレートのドキュメント",
			"h",
			"template<class T>\n/** alpha */\nstruct Box {};\n",
			"/** alpha */\ntemplate<\nclass T\n> struct Box {};\n",
			0,
			0
		),
		(
			"テンプレートの関数のドキュメント",
			"cpp",
			"template<class T>\n/** alpha */\nT alpha(T count){return count;}\n",
			"/** alpha */\ntemplate<\nclass T\n> T alpha(T count){return count;}\n",
			0,
			0
		),
		(
			"連続したテンプレートの頭部",
			"cpp",
			"template<class T> template<class U>\n/** alpha */\nU Box<T>::alpha(U count){return count;}\n",
			"/** alpha */\ntemplate<\nclass T\n> template<\nclass U\n> U Box<T>::alpha(U count){return count;}\n",
			0,
			0
		),
		(
			"型の既定値と比較を持つテンプレートの頭部",
			"cpp",
			"template<class T=Box<int>,int count=(1<2)>\n/** alpha */\nstruct Box {};\n",
			"/** alpha */\ntemplate<\nclass T=Box<int>,\nint count=(1<2)\n> struct Box {};\n",
			0,
			0
		),
		(
			"テンプレートの本体からの追出",
			"cpp",
			"template<class T> void alpha(){\n/** beta */\ncount();\n}\n",
			"/** beta */\ntemplate<\nclass T\n> void alpha(){count();}\n",
			1,
			0
		),
		(
			"後続の宣言からテンプレートの前への遡行",
			"cpp",
			"template<class T> struct Box {};\n/** alpha */\nint count;\n",
			"/** alpha */\ntemplate<\nclass T\n> struct Box {};\nint count;\n",
			1,
			0
		)
	]
)

# 統合の後の読み・節の本体・積んだ記号・保護した見出・ヒアドキュメント・加えた項目の正誤対（整形仕様 5.4, 5.6, 8.1, 8.2, 8.4, 8.5）
TRANSFER_CHECK_CASES.extend(
	[
		(
			"統合の後のドキュメントで初めてタグと読む本文",
			"rust",
			"/* m <i\n   a  b j>k. n. */\nfn e() {}\nfn f() {}\n",
			"/**\n * m <i\n * a  b j>k\n * n\n */\nfn e() {}\nfn f() {}\n",
			0,
			0
		),
		(
			"統合の後のドキュメントの別の定義への移動",
			"rust",
			"/* m <i\n   a  b j>k. n. */\nfn e() {}\nfn f() {}\n",
			"fn e() {}\n/**\n * m <i\n * a  b j>k\n * n\n */\nfn f() {}\n",
			3,
			0
		),
		(
			"初期化子の前のドキュメントの統合",
			"cpp",
			"class Cask {\n\tCask()\n\t///< wqa\n\t: brew(1) {}\n\tvoid gild() {}\n};\n",
			"class Cask {\n\t/**\n\t * wqa\n\t */\n\tCask() :\n\tbrew(1) {}\n\tvoid gild() {}\n};\n",
			0,
			0
		),
		(
			"初期化子の前のドキュメントの別の定義への移動",
			"cpp",
			"class Cask {\n\tCask()\n\t///< wqa\n\t: brew(1) {}\n\tvoid gild() {}\n};\n",
			"class Cask {\n\tCask() :\n\tbrew(1) {}\n\t/**\n\t * wqa\n\t */\n\tvoid gild() {}\n};\n",
			1,
			0
		),
		(
			"統合しない物の本体の開きの行の前への移動",
			"cpp",
			"int wine(int pear)\n/** @code wqa */\n{ return pear; }\n",
			"int wine(\n\tint pear\n// @code wqa\n) {\n\treturn pear;\n}\n",
			0,
			0
		),
		(
			"統合しない物の定義の頭への遡行",
			"cpp",
			"int wine(int pear)\n/** @code wqa */\n{ return pear; }\n",
			"// @code wqa\nint wine(\n\tint pear\n) {\n\treturn pear;\n}\n",
			1,
			0
		),
		(
			"節の本体の空文の前のコメント",
			"java",
			"class A {\n\tvoid f() {\n\t\twhile (x)\n\t\t// 甲\n\t\t;\n\t\tb();\n\t}\n}\n",
			"class A {\n\tvoid f() {\n\t\t// 甲\n\t\twhile (x);\n\t\tb();\n\t}\n}\n",
			0,
			0
		),
		(
			"節の本体の空文の後への追越",
			"java",
			"class A {\n\tvoid f() {\n\t\twhile (x)\n\t\t// 甲\n\t\t;\n\t\tb();\n\t}\n}\n",
			"class A {\n\tvoid f() {\n\t\twhile (x);\n\t\t// 甲\n\t\tb();\n\t}\n}\n",
			1,
			0
		),
		(
			"文を終えるセミコロンの前のコメント",
			"java",
			"class A {\n\tvoid f() {\n\t\ta()\n\t\t// 甲\n\t\t;\n\t\tb();\n\t}\n}\n",
			"class A {\n\tvoid f() {\n\t\t// 甲\n\t\ta();\n\t\tb();\n\t}\n}\n",
			0,
			0
		),
		(
			"文を終えるセミコロンの前から次の文の前への移動",
			"java",
			"class A {\n\tvoid f() {\n\t\ta()\n\t\t// 甲\n\t\t;\n\t\tb();\n\t}\n}\n",
			"class A {\n\tvoid f() {\n\t\ta();\n\t\t// 甲\n\t\tb();\n\t}\n}\n",
			1,
			0
		),
		(
			"本体の無い宣言を終えるセミコロンの前のコメント",
			"java",
			"interface A {\n\tvoid f()\n\t// 甲\n\t;\n\tvoid g();\n}\n",
			"interface A {\n\t// 甲\n\tvoid f();\n\tvoid g();\n}\n",
			0,
			0
		),
		(
			"本体の無い宣言を終えるセミコロンの前から次の宣言への移動",
			"java",
			"interface A {\n\tvoid f()\n\t// 甲\n\t;\n\tvoid g();\n}\n",
			"interface A {\n\tvoid f();\n\t// 甲\n\tvoid g();\n}\n",
			1,
			0
		),
		(
			"語で包む本体の無い宣言の後のコメント",
			"typescript",
			"declare function f(): void\n// 甲\n;\ng();\n",
			"// 甲\ndeclare function f(): void;\ng();\n",
			0,
			0
		),
		(
			"語で包む本体の無い宣言の後から次の文への移動",
			"typescript",
			"declare function f(): void\n// 甲\n;\ng();\n",
			"declare function f(): void;\n// 甲\ng();\n",
			1,
			0
		),
		("囲みの本文の積んだ記号", "c", "int x; /* 甲 /// 乙 */\n", "int x; // 甲 /// 乙\n", 0, 0),
		("囲みの本文の積んだ記号のタブの消失", "c", "int x;\t/* 甲 /// 乙 */\n", "int x; // 甲 /// 乙\n", 0, 1),
		("本文の先頭の積んだ記号のタブの消失", "c", "int x; // 1\nint y;\t///< ///< 1. a\n", "int x; // 1\nint y; ///< 1. a\n", 0, 1),
		("独立コメントの本文の記号", "c", "// （甲） // 乙\ng();\nh();\n", "// （甲）// 乙\ng();\nh();\n", 0, 0),
		("本文に記号を持つ独立コメントの追越", "c", "// （甲） // 乙\ng();\nh();\n", "g();\n// （甲）// 乙\nh();\n", 1, 0),
		(
			"エラーを持つ見出の後のコメント",
			"c",
			"Box\ngamma(\n int alpha int beta\n )\n/* 甲 */\n{ delta(); }\n",
			"// 甲\nBox\ngamma(\n int alpha int beta\n ) { delta(); }\n",
			0,
			0
		),
		(
			"本体も保護した定義の開きの前のコメント",
			"c",
			"Box\ngamma(\n int alpha int beta\n )\n/* 甲 */\n{ delta(); }\n",
			"Box\ngamma(\n int alpha int beta\n )\n/* 甲 */\n{ delta(); }\n",
			0,
			0
		),
		(
			"エラーを持つ見出の中への差込",
			"c",
			"Box\ngamma(\n int alpha int beta\n )\n/* 甲 */\n{ delta(); }\n",
			"Box\ngamma(\n int alpha int beta\n// 甲\n ) { delta(); }\n",
			1,
			0
		),
		(
			"ヒアドキュメントの補間の独立コメント",
			"php",
			"<?php\n$a = 1;\n$b = <<<EOT\nx {$c->d(\n// 甲\n$e)} y\nEOT;\n",
			"<?php\n$a = 1;\n// 甲\n$b = <<<EOT\nx {$c->d($e)} y\nEOT;\n",
			0,
			0
		),
		(
			"ヒアドキュメントの前の文への遡行",
			"php",
			"<?php\n$a = 1;\n$b = <<<EOT\nx {$c->d(\n// 甲\n$e)} y\nEOT;\n",
			"<?php\n// 甲\n$a = 1;\n$b = <<<EOT\nx {$c->d($e)} y\nEOT;\n",
			1,
			0
		),
		("地の文への移動", "php", "<?php\n// 甲\nf();\n", "// 甲\n<?php\nf();\n", 1, 0),
		("終了タグの後の地の文への移動", "php", "a <?php f(); // 甲\n?> b\n", "a <?php f(); ?> // 甲\n b\n", 1, 0),
		(
			"開きの記号の無い本体の先頭のコメント",
			"ruby",
			"def f(a)\n\t# 甲\n\tg()\nend\n",
			"#\n# @param a\n# @return\ndef f(a)\n\t# 甲\n\tg()\nend\n",
			0,
			0
		),
		("本体の先頭から定義の説明への遡行", "ruby", "def f(a)\n\t# 甲\n\tg()\nend\n", "# 甲\n# @param a\n# @return\ndef f(a)\n\tg()\nend\n", 1, 0),
		(
			"見出の部品の間のコメントの統合",
			"ruby",
			"def f(a,\n\t# 甲\n\tb)\n\tg()\nend\n",
			"# 甲\n# @param a\n# @param b\n# @return\ndef f(a, b)\n\tg()\nend\n",
			0,
			0
		),
		(
			"同期で加える説明の無い項目",
			"ruby",
			"#\n# @return\ndef f = 1\n\ndef g = 2\nh()\n",
			"#\n# @return\ndef f = 1\n\n#\n# @return\ndef g = 2\nh()\n",
			0,
			0
		),
		(
			"定義でない文の前の項目",
			"ruby",
			"#\n# @return\ndef f = 1\n\ndef g = 2\nh()\n",
			"#\n# @return\ndef f = 1\n\ndef g = 2\n#\n# @return\nh()\n",
			1,
			0
		)
	]
)

# 補った括弧で包む文の前と，本体の波括弧の有無で記号の並びの一意な場所が変わる文の前の独立コメントの正誤対（整形仕様 8.1.1, 8.2, 8.5.4）
TRANSFER_CHECK_CASES.extend(
	("補った括弧で包む文：" + label, "python", "def f(d):\n\twhile d:\n\t\ta + b\n\t\t# c\n\ta + b\n", output, errors, 0) for label,
	output,
	errors in (
		("包む括弧の前", "def f(d):\n\twhile d:\n\t\t(\n\t\t\ta +\n\t\t\tb\n\t\t)\n\t# c\n\t(\n\t\ta +\n\t\tb\n\t)\n\treturn\n", 0),
		("包む括弧の内", "def f(d):\n\twhile d:\n\t\t(\n\t\t\ta +\n\t\t\tb\n\t\t)\n\t(\n\t\t# c\n\t\ta +\n\t\tb\n\t)\n\treturn\n", 1),
		("前の文の前", "def f(d):\n\twhile d:\n\t\t# c\n\t\t(\n\t\t\ta +\n\t\t\tb\n\t\t)\n\t(\n\t\ta +\n\t\tb\n\t)\n\treturn\n", 1),
		("後の文の前", "def f(d):\n\twhile d:\n\t\t(\n\t\t\ta +\n\t\t\tb\n\t\t)\n\t(\n\t\ta +\n\t\tb\n\t)\n\t# c\n\treturn\n", 1)
	)
)

TRANSFER_CHECK_CASES.extend(
	(
		"本体の波括弧の有無の変わる文：" + label,
		"kotlin",
		"fun f(g: Boolean) {\n\tif(g) a() else { b() }\n\tfor(i in j) { a(); b() }\n\t// c\n\t{ a() }\n\twhen(g) { true -> a(); else -> b() }\n}\n",
		"fun f(g: Boolean) {\n\tif(g) {\n\t\ta()\n\t} else {\n\t\tb()\n\t}\n" + output +
		"\twhen(g) {\n\t\ttrue ->\n\t\ta()\n\t\telse ->\n\t\tb()\n\t}\n\treturn\n}\n",
		errors,
		0
	) for label, output, errors in (
		("後の文の前", "\tfor(i in j) {\n\t\ta()\n\t\tb()\n\t};\n\t// c\n\t{\n\t\ta()\n\t}\n", 0),
		("前の文の前", "\t// c\n\tfor(i in j) {\n\t\ta()\n\t\tb()\n\t};\n\t{\n\t\ta()\n\t}\n", 1),
		("前の本体の内", "\tfor(i in j) {\n\t\t// c\n\t\ta()\n\t\tb()\n\t};\n\t{\n\t\ta()\n\t}\n", 1),
		("後の文の波括弧の内", "\tfor(i in j) {\n\t\ta()\n\t\tb()\n\t};\n\t{\n\t\t// c\n\t\ta()\n\t}\n", 1),
		("後の文の後", "\tfor(i in j) {\n\t\ta()\n\t\tb()\n\t};\n\t{\n\t\ta()\n\t}\n\t// c\n", 1)
	)
)

class Token(NamedTuple):
	"""トークン（コードのトークン又はコメント）"""

	text: str # 分類用にエスケープを読替済のテキスト
	src_text: str # 物理行・位置の照合に使う原文のテキスト
	line: int # 始まる行（０から）
	is_comment: bool
	is_standalone: bool # 前後に同じ行のコードの無いコメントか
	indent: str # 始まる行の行頭のインデント（行毎に共有）
	col: int # 始まる行の行頭からトークン迄の桁数
	separator: str # トークンの直前の空白
	literal_line: int # 最外の Ruby リテラルの始まる行（外側は -1）
	logical_line: int # エスケープの展開後の開始行
	logical_end_line: int # エスケープの展開後の終端行
	is_held: bool = False # 前置区切を原文の儘とする保護領域の境界の行末コメントか
	is_row_held: bool = False # 行の先頭から保護領域の中に在る行末コメントか

	@property
	def has_preceding_text(self: Token) -> bool:
		"""同じ行の前に空白以外のテキストを持つかを返す
		O(1)
		引数：
			self: 行頭と開始位置を持つトークン
		戻値：
		空白以外のテキストが先行するなら真
		"""
		# 行頭の空白以外の先行テキストの判定の返戻
		return self.col > len(self.indent)

class Region(NamedTuple):
	"""字句解析済の検査領域"""

	tokens: list[Token] # 領域のトークン
	base: int # 後続コードの無い時の深さ（埋込は親の閉タグのコード行）
	lang: str # 領域内の言語
	tag_line: int # 埋込の開始タグの行（其れ以外は -1）
	semantic_parens: tuple[tuple[str, ...], ...] = () # 型の取得・推論に作用する括弧の記録
	prose: tuple[str, ...] = () # PHP の地の文の内容（コードの範囲毎に分かれる）

class EmbeddedRegion(NamedTuple):
	"""HTML 内の埋込領域と本文の範囲"""

	lang: str # 本文の言語
	body: str # 開始タグの行頭（前の領域の後）から閉タグの手前迄
	first_line: int # 本文の開始行
	base: int # 後続する閉タグのコード行の深さ（タグが無ければ所有要素の深さ）
	content_start: int # 開始タグの直後
	content_end: int # 閉タグの直前
	should_inspect: bool # 本文を埋込言語として検査するか

# 改定した整形仕様 8.3 と 12.2 の文区切の例（表の対象順で照合する）
LOGICAL_LINE_CASES: tuple[tuple[str, tuple[str, ...]], ...] = (
	("café's result. Next.", ("café's result", "Next")),
	("'café's result. Return.' Next.", ("'café's result Return' Next",)),
	("Ａ'Ｂ result. Next.", ("Ａ'Ｂ result", "Next")),
	("𝔄'𝔅 result. Next.", ("𝔄'𝔅 result", "Next")),
	("１２. First. Next.", ("１２. First", "Next")),
	("1１. First. Next.", ("1１", "First", "Next")),
	("Ａ. First. Next.", ("Ａ. First", "Next")),
	("漢. First. Next.", ("漢", "First", "Next")),
	("読む。 Return.", ("読む", "Return")),
	("Read. Return.", ("Read", "Return")),
	("Read　. Next.", ("Read", "Next")),
	("Read.　Next.", ("Read", "Next")),
	("Read?　Next!", ("Read?", "Next!")),
	("(Read.　Return.)", ("(Read Return)",)),
	("\"Read.　Return.\"", ("\"Read Return\"",)),
	("'Read.　Return.'", ("'Read Return'",)),
	("Read　.", ("Read",)),
	("`Read.　Return.`", ("`Read.　Return.`",)),
	("Read.\u00a0Next.\u2009Finish.", ("Read", "Next", "Finish")),
	("Read (once). Return.", ("Read (once)", "Return")),
	("Dr. Smith reads.", ("Dr", "Smith reads")),
	("処理する .結果を返す.", ("処理する .結果を返す",)),
	("1. Read. Return.", ("1. Read", "Return")),
	("A. Read. Return.", ("A. Read", "Return")),
	("(Read. Return.)", ("(Read Return)",)),
	("(Read. Return.). Next.", ("(Read Return)", "Next")),
	("(Read. \"Return? Next!\" Done.) End.", ("(Read \"Return? Next!\" Done) End",)),
	("don't stop. Next.", ("don't stop", "Next")),
	("users' choices. Next.", ("users' choices", "Next")),
	("'users' choices. Next.", ("'users' choices", "Next")),
	(r'"Read\". Return." Next.', (r'"Read\" Return" Next',)),
	(r'"Read\\". Next.', (r'"Read\\"', "Next")),
	("('a.'b.'x.'c)", ("('a 'b.'x 'c)",)),
	("Read? Return! Next.", ("Read?", "Return!", "Next")),
	("Read?Return!Next.", ("Read?Return!Next",)),
	("読む？返す！次。", ("読む？", "返す！", "次")),
	("Read?! Next.", ("Read?!", "Next")),
	("First? ! Second.", ("First? !", "Second")),
	("？！読む。", ("読む",)),
	("(Read? Return!) Next.", ("(Read? Return!) Next",)),
	("\"Read. Return.\" Next.", ("\"Read Return\" Next",)),
	("Read. \"Quote.\" Done.", ("Read", "\"Quote\" Done")),
	("{@link A First. (Second. Third.)}", ("{@link A First (Second Third)}",)),
	("`f(x).v?!` Read. Next.", ("`f(x).v?!` Read", "Next")),
	("`0.25 + 1.0` equals `1.25`.", ("`0.25 + 1.0` equals `1.25`",)),
	("``x`?! . y`` Done.", ("``x`?! . y`` Done",)),
	("```\nx. y?!\n```\nDone.", ("```", "x. y?!", "```", "Done")),
	("処理.. 続行.", ("処理", "続行")),
	("処理.。", ("処理",)),
	("処理 ..結果.", ("処理 ..結果",)),
	("Read． Return。", ("Read", "Return")),
	(r'(\."Read. Return.")', (r'(\."Read Return")',)),
	("[Read. {Return? Next!}] End.", ("[Read {Return? Next!}] End",)),
	("「読む。『返す？次！』終る。」続行。", ("「読む『返す？次！』終る」続行",)),
	("〔Read. ＜Return. Next.＞ Done.〕 End.", ("〔Read＜Return Next＞Done〕End",)),
	(r"`x\`. Next.", (r"`x\`", "Next")),
	("... operator", ("operator",)),
	("Read ...", ("Read",)),
	("(... see)", ("(see)",)),
	("protoc --go_out=. foo.proto. Next.", ("protoc --go_out=", "foo.proto", "Next")),
	("cd .. then clean ./gen/.", ("cd", "then clean ./gen/")),
	("Path b:. Next.", ("Path b:", "Next")),
	("Use 50%. Then stop.", ("Use 50%", "Then stop")),
	("Read it. . Next.", ("Read it", "Next")),
	("(Read it. . Next.)", ("(Read it Next)",)),
	("Read . Next.", ("Read", "Next")),
	("Use -I. here.", ("Use -I", "here")),
	("Call f(.) now.", ("Call f(.) now",)),
	("Run [..] now.", ("Run [..] now",)),
	("Set x =。. Next.", ("Set x =", "Next")),
	("Set x =。.", ("Set x =",)),
	("設定を読む。.NET を使う。", ("設定を読む", ".NET を使う")),
	("設定を読む．..Next を使う．", ("設定を読む", "..Next を使う")),
	("処理 .？次", ("処理 .？", "次")),
	("甲。？,乙", ("甲", "乙")),
	("全角？?次", ("全角？?", "次")),
	("本当です。!?次の文です", ("本当です!?", "次の文です")),
	("甲?乙", ("甲?", "乙")),
	("甲?,x", ("甲?,", "x")),
	("甲,?乙", ("甲,?", "乙")),
	("a?乙", ("a?", "乙")),
	("甲：?x", ("甲：?", "x")),
	("abc?乙", ("abc?", "乙")),
	("甲?！x", ("甲?！", "x")),
	("abc:def", ("abc:def",)),
	("甲 (a, b)?乙", ("甲 (a, b)?", "乙")),
	("Read. ) Next", ("Read", ") Next")),
	("Read.) Next", ("Read.) Next",)),
	("Done. :)", ("Done", ")")),
	("Xa ？ Next", ("Xa ？", "Next")),
	("第１章 ！.", ("第１章！",)),
	("第１章 。.", ("第１章",)),
	("第１節 ！.", ("第１節！",)),
	("第１章 （乙）. Next. More", ("第１章（乙）", "Next", "More")),
	("第１章 「総則」. Next. More", ("第１章「総則」", "Next", "More")),
	("第１章 総則. Next", ("第１章総則", "Next")),
	("第１章 〜 第３章", ("第１章〜第３章",)),
	("第１章 ）. Next", ("第１章）", "Next")),
	("甲 → （乙）. Next. More", ("甲→（乙）", "Next", "More")),
	("（ → 乙）. Next", ("（→乙）", "Next")),
	("処理 → 続行. Next", ("処理→続行", "Next")),
	("Read (a. Next. More", ("Read (a", "Next", "More")),
	("Read ( a. Next", ("Read ( a", "Next")),
	("a ( b", ("a ( b",)),
	("a ( b ) c", ("a (b) c",)),
	("say « a » b", ("say«a»b",)),
	("x ‚ y ‛ z ‟ w 〞 v", ("x‚y‛z‟w〞v",)),
	("第１章 » x", ("第１章»x",)),
	("a ＜b＞ c", ("a＜b＞c",)),
	("第１章 ＞", ("第１章＞",)),
	("Say „a. b“. Next. More", ("Say„a", "b“", "Next", "More")),
	("甲 「 乙", ("甲「乙",)),
	("Say 〝 a 〟 b", ("Say〝a〟b",)),
	("Say ‘I don’t. Know’. Next. More", ("Say‘I don’t Know’", "Next", "More")),
	("x ‘ab.’c d’. Next. More", ("x‘ab ’c d’", "Next", "More")),
	("x ‘ab.’ c’. Next. More", ("x‘ab’ c’", "Next", "More")),
	("‘my users’ files. x’. Next. More", ("‘my users’ files", "x’", "Next", "More")),
	("users’ files. Next. More", ("users’ files", "Next", "More")),
	("Say 《a. b》. Next. More", ("Say《a b》", "Next", "More")),
	("Say “a “b. c” d”. Next. More", ("Say“a“b c”d”", "Next", "More")),
	("Xa ！.", ("Xa ！",)),
	("Read ！ . Next", ("Read ！", "Next")),
	("A ( B [ C ). D ]. E. F", ("A (B [ C)", "D ]", "E", "F")),
	("……。次", ("……", "次")),
	("). Next", (")", "Next")),
	("-！ Next", ("-！", "Next")),
	("！ Next", ("Next",)),
	("甲　！.", ("甲！",)),
	("甲\t！.", ("甲\t！",)),
	("甲\t！. 次", ("甲\t！", "次")),
	("Read\tNext.", ("Read\tNext",)),
	("甲\u2002！.", ("甲\u2002！",)),
	("It is 5\" long. Next. More", ("It is 5\" long", "Next", "More")),
	("Read [a). Next. More", ("Read [a)", "Next", "More")),
	("Read a). Next", ("Read a)", "Next")),
	("Read (\"a). Next. More", ("Read (\"a)", "Next", "More")),
	("甲。……。次", ("甲", "……", "次")),
	("甲・ . Next", ("甲・", "Next")),
	("甲） .NET を使う", ("甲）.NET を使う",)),
	("（甲） .5", ("（甲）.5",)),
	("「甲」 .NET", ("「甲」.NET",)),
	("甲 ) .", ("甲 )",)),
	("甲。 . 次", ("甲", "次")),
	("Done. :) ok.", ("Done", ") ok")),
	("Read. ...", ("Read",)),
	("甲。.-", ("甲", ".-")),
	("甲 ！.", ("甲！",)),
	("甲 ！. 次", ("甲！", "次")),
	("Xa） ! Next", ("Xa）!", "Next")),
	("Read 「x」 ? Next", ("Read「x」?", "Next")),
	("甲） .", ("甲）",)),
	("Read . Next", ("Read", "Next")),
	("Last.)", ("Last.)",)),
	("Last.). Next.", ("Last.)", "Next")),
	("甲。）乙", ("甲", "）乙")),
	("Wait ... next.", ("Wait", "next")),
	("Wait... next.", ("Wait", "next")),
	("Uses C++. Uses C#.", ("Uses C++", "Uses C#")),
	("sh -c test $? -eq 0", ("sh -c test $?", "-eq 0")),
	("sh -c ! test -f x", ("sh -c !", "test -f x")),
	("Use x ? y here.", ("Use x ?", "y here")),
	("Wait?.. Continue.", ("Wait?", "Continue")),
	("Wait!. Continue.", ("Wait!", "Continue")),
	("Wait …?! Continue.", ("Wait …?!", "Continue")),
	(" ( Read .  Return. ) ", ("(Read Return)",)),
	("\" Read.  Return. \"", ("\" Read Return \"",)),
	("`Read .  Next.`  Done.", ("`Read .  Next.` Done",)),
	("(処理.. 続行.)", ("(処理続行)",)),
	("(Set a。. next)", ("(Set a next)",)),
	("(Set a．. next)", ("(Set a next)",)),
	("Say \"Set a。.\" now", ("Say \"Set a\" now",)),
	("[(x)。. y]", ("[(x) y]",)),
	("Set a。.", ("Set a",)),
	("a。.? b", ("a", ".?", "b")),
	("全角？. 次", ("全角？", "次")),
	("=？. 次", ("=？", "次")),
	("処理.。次", ("処理", "次")),
	("(処理 .。次)", ("(処理 .次)",)),
	("Wait..?! Continue.", ("Wait..?!", "Continue")),
	("Use cafe\u0301. Next", ("Use cafe\u0301", "Next")),
	("Updates count_. Next", ("Updates count_", "Next")),
	("Read the users'. Next.", ("Read the users'", "Next")),
	("Returns `nil`. Next", ("Returns `nil`", "Next")),
	("Say 'no'. Then", ("Say 'no'", "Then")),
	("x². Next", ("x²", "Next")),
	("{@link A 処理.. 続行.}", ("{@link A 処理続行}",)),
	("処理 続行", ("処理続行",)),
	("Read.. 続行", ("Read", "続行")),
	("(Read.. 続行)", ("(Read 続行)",)),
	("Read 続行", ("Read 続行",)),
	("Read ， Next ： Done ； End", ("Read，Next：Done；End",)),
	("Read （ Next ） Done", ("Read（Next）Done",)),
	("Read ・ Next × Done ÷ End", ("Read・Next×Done÷End",)),
	("Read , Next : Done ; End", ("Read, Next: Done; End",)),
	("Read < Next > Done", ("Read < Next > Done",)),
	("<b x. y>z. Next", ("<b x", "y>z", "Next")),
	("a \"<b x. y>\" c", ("a \"<b x y>\" c",)),
	("Read ( once ) , ( Next )", ("Read (once),(Next)",)),
	("第１章 基本方針", ("第１章基本方針",)),
	("処理 → 続行 ↔ 戻る — 終る", ("処理→続行↔戻る—終る",)),
	("α 処理 Я 続行 한 終る", ("α 処理 Я 続行 한 終る",)),
	("50% 処理 30° 続行 ¥ 終る", ("50% 処理 30° 続行 ¥ 終る",)),
	("Ａ 処理", ("Ａ処理",)),
	("処理 `続行  戻る` 終る", ("処理 `続行  戻る` 終る",)),
	(r"（\。“読む。返す。”）", (r"（\ “読む返す”）",)),
	("(alpha=3。beta=7)", ("(alpha=3 beta=7)",)),
	(r"(\。.。’)", (r"(\.’)",)),
	("(甲。 .乙。.)", ("(甲 .乙)",)),
	("Read ※ Next", ("Read ※ Next",)),
	("Next.\n", ("Next",))
)

def line_end(text: str, idx: int) -> int:
	"""テキストの指定位置以後で最初の改行の位置を返す
	改行が無ければテキストの長さを返す
	指定位置以後の文字数 L に対して O(L)
	引数：
		text: 照合又は解析するテキスト
		idx: テキストの開始位置
	戻値：
		最初の改行の位置（無ければテキストの長さ）
	"""
	# 後続の改行の探索
	end: int = text.find("\n", idx)
	# 行の終わりの返戻
	return len(text) if end < 0 else end

def decode_unicode_escapes(text: str) -> tuple[str, list[int]]:
	"""トークン化前に Unicode のエスケープを展開し，引用符・コメントの境界を読むテキストを返す
	文字数 L に対して O(L)
	引数：
		text: 照合又は解析するテキスト
	戻値：
		エスケープを展開したテキストと，各境界の原文での位置
	"""
	# エスケープをデコードするテキストの組立
	pieces: list[str] = []
	positions: list[int] = [0]
	# 引用符の内外を区別しないトークン化前の展開
	idx: int = 0
	backslashes: int = 0
	while idx < len(text):
		escape: re.Match[str]|None
		# 前に奇数個のバックスラッシュが続くバックスラッシュはエスケープを始めない（`\\u000a` は字の儘）
		if (escape := UNICODE_ESCAPE.match(text, idx)) and not backslashes % 2:
			value: int = int(escape.group(1), 16)
			end: int = escape.end()
			low: re.Match[str]|None
			# UTF-16 のサロゲート対は１文字とし，未対応のサロゲートは原文を保つ
			if 0XD7FF < value < 0XDC00 and (low := UNICODE_ESCAPE.match(text, end)):
				if 0XDBFF < (low_value := int(low.group(1), 16)) < 0XE000:
					value = (value << 10) + low_value - 0X35FDC00 # サロゲートの上位・下位の基点と補助面の基点を相殺する
					end = low.end()
			if 0XD7FF < value < 0XE000:
				pieces.append(text[idx:end])
				positions.extend(range(idx + 1, end + 1))
			else:
				pieces.append("\n" if value == 0XD else chr(value))
				positions.append(end)
			idx = end
			backslashes = 0
			continue
		pieces.append("\n" if text[idx] == "\r" else text[idx])
		backslashes = backslashes + 1 if text[idx] == "\\" else 0
		idx += 1
		positions.append(idx)
	# 読み替えたテキストと物理位置の返戻
	return "".join(pieces), positions

def match_rust_char_literal(text: str, start: int) -> re.Match[str]|None:
	"""１文字又は規定のエスケープで完結する Rust の文字・バイト文字の記法を返す
	エスケープの文字数 L に対して O(L+1)
	引数：
		text: 読取対象のテキスト
		`start`: 単引用符の位置（0 ≤ `start` < `len(text)`）
	戻値：
		完結する文字リテラルの一致，ライフタイム・ラベル等なら `None`
	送出例外：
		MemoryError: 文字リテラルの一致の確保が失敗する場合
	"""
	# バイト文字と通常の文字のエスケープの照合範囲の選択
	pattern: re.Pattern[str] = RUST_BYTE_CHAR_LITERAL if start and text[start - 1] == "b" else RUST_CHAR_LITERAL
	# 閉じの単引用符を含む１文字の一致の返戻
	return pattern.match(text, start)

def quote_ends(text: str, quote: str) -> dict[int, int]:
	"""各引用符から読む終端を後方走査で対応付ける
	未閉なら開始直後へ戻る既存の回復を保持する
	文字数 L に対して O(L)
	引数：
		text: 読取対象の本文
		quote: 引用符
	戻値：
		各開始位置から終端直後への対応
	"""
	# 終端位置の対応表の準備
	found: dict[int, int] = {}
	next_end: int = 0
	escaped_end: int = 0
	for idx, char in zip(reversed(range(len(text))), reversed(text)):
		end: int = next_end
		if char == quote:
			found[idx] = next_end or idx + 1
			end = idx + 1
		elif char == "\\":
			end = escaped_end
		elif char == "\n" and quote != "`":
			end = 0
		next_end, escaped_end = end, next_end
	# 全開始位置の終端の返戻
	return found

def php_prose_end(text: str, start: int) -> int:
	"""PHP の地の文が終わり，コードを始めるタグの位置を返す
	地の文の文字数 L に対して O(L)
	引数：
		text: PHP のテキスト
		start: 地の文の開始位置
	戻値：
		次のコードを始めるタグの位置，無ければテキストの終わり
	"""
	# コードを始めるタグの探索
	opening: re.Match[str]|None = PHP_OPEN.search(text, start)
	# 地の文の終わりの返戻
	return opening.start() if opening else len(text)

def php_prose(text: str, tokens: list[Token]) -> tuple[str, ...]:
	"""PHP の地の文の内容を原文の順に返す（整形仕様 5.6）
	テキストの文字数 L・トークン数 N に対して O(L+N)
	引数：
		text: PHP のテキスト
		tokens: 同じテキストのトークン列
	戻値：
		先頭と，終了タグの後の地の文の内容
	"""
	# 先頭と，終了タグの直後の位置
	line_starts: list[int] = [0, *(match.end() for match in re.finditer("\n", text))]
	starts: list[int] = [0, *(line_starts[token.line] + token.col + len(token.src_text) for token in tokens if token.text == "?>")]
	# 各位置から，次のコードを始めるタグ迄の返戻
	return tuple(text[start:php_prose_end(text, start)] for start in starts)

def lex(text: str, lang: str, first_line: int = 0, code_start: int = 0) -> list[Token]:
	"""指定言語のコメント開始記号に従い，テキストをコードのトークンとコメントへ分ける
	文字列・正規表現・ヒアドキュメント・引用符の無い `url()`・JSX の本文の中の記号はコメントと見做さない
	行番号は指定の開始行を基準とする
	テキストの文字数 L・リテラルインデックスの構築費用 P に対して O(L+P)
	引数：
		text: 照合又は解析するテキスト
		lang: テストケースの言語
		first_line: 領域の開始行
		code_start: 埋込本文の開始位置（其れより前のタグはリテラルの解析対象・コードのトークンでない）
	戻値：
		コードとコメントのトークンの並び
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: リテラルの解析又は原文との対応付が失敗する場合
		ValueError: パーサーの出力が不正な場合
		json.JSONDecodeError: パーサーのノード値が有効な JSON でない場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 言語毎の記法とトークン走査の準備
	openers: tuple[str, ...] = OPENERS.get(lang, ())
	spaces: str = " \t" + (UNICODE_SPACES if lang in UNICODE_SPACE_LANGS else "")
	src: str = text
	positions: list[int]|range = range(len(text) + 1)
	if lang in UNICODE_ESCAPE_LANGS:
		text, positions = decode_unicode_escapes(text)
	elif lang in ("c", "cpp", "h"):
		text, positions = cpp_source(text, can_splice_after_spaces=lang != "c")
	# 読取前の改行と C / C++ の行連結の対応
	boundaries: str = r"\r\n|\n" if lang in ("go", "rust", "ruby") else r"\r\n?|\n"
	if lang == "csharp":
		boundaries += r"|[\x85\u2028\u2029]"
	elif lang in UNICODE_SPACE_LANGS:
		boundaries += r"|[\u2028\u2029]"
	parts: list[str] = []
	mapped: list[int] = []
	start: int = 0
	for boundary in re.finditer(boundaries, text):
		parts.append(text[start:boundary.start()])
		mapped.extend(positions[start:boundary.start()])
		parts.append("\n")
		mapped.append(positions[boundary.start()])
		start = boundary.end()
	parts.append(text[start:])
	mapped.extend(positions[start:])
	text, positions = "".join(parts), mapped
	code_start = bisect_right(positions, code_start - 1)
	found: list[Token] = []
	code_lines: set[int] = set()
	physical_cursor: int = 0
	logical_cursor: int = 0
	logical_line: int = first_line
	# 開始行に続く本文を読み飛ばすヒアドキュメントの終端の語
	heredocs: deque[str] = deque()
	idx: int = 0
	line: int = first_line
	line_start: int = 0
	gap_start: int = 0
	indent: str = ""
	has_line_token: bool = False
	# リテラルに為り得る境界で１度だけ構築する解析インデックス
	protected: dict[int, int] = {}
	enclosures: dict[int, int] = {}
	literal_end: int = 0
	literal_line: int = -1
	has_literal_idx: bool = False
	quotes: dict[str, dict[int, int]] = {}
	# PHP の地の文の終わり（地の文の中の記号はコメント・引用符でない，整形仕様 5.6）
	prose_end: int = php_prose_end(text, 0) if lang == "php" else 0
	while idx < len(text):
		# 行・桁・インデントはエスケープの展開で増えた改行を数えず，物理の原文から得る
		logical_line += text.count("\n", logical_cursor, idx)
		logical_cursor = idx
		pos: int = positions[idx]
		line += src.count("\n", physical_cursor, pos)
		if (newline := src.rfind("\n", physical_cursor, pos)) > -1:
			line_start = newline + 1
			has_line_token = False
		physical_cursor = pos
		char: str = text[idx]
		# 空白とヒアドキュメント本文の読飛し
		if char == "\n" and idx not in protected:
			idx += 1
			while heredocs and idx < len(text):
				end: int = line_end(text, idx)
				if text[idx:end].strip() == heredocs[0]:
					heredocs.popleft()
				idx = min(end + 1, len(text))
			gap_start = idx
			continue
		if (char in spaces or char in "\r\ufeff") and idx not in protected:
			if char not in spaces:
				gap_start = idx + 1
			idx += 1
			continue
		# コメントや引用形の内部を越えた実際の区切記号（JSX の要素の開きを含む）での解析
		if not has_literal_idx and lang in REGEX_EXTS and idx > code_start - 1 and (
			char == "/" and not text.startswith(("/*", "//", "/="), idx) or lang in MARKUP_LANGS and char == "<" or
			lang == "ruby" and (char in "%\"'`" or text.startswith((":\"", ":'"), idx)) or
			lang == "swift" and (char == "\"" or char == "#" and RAW_LITERAL_HEAD.match(text, idx)) or
			lang in ("csharp", "java", "kotlin") and char in "\"$@" or char == "`" or
			lang == "rust" and (RAW_STRING_HEAD.match(text, idx) or text.startswith(("///", "//!", "/**", "/*!"), idx)) or
			lang == "scss" and (char in "\"'" or text.startswith("//", idx)) or lang in URL_LANGS and char in "uU\\"
		):
			protected, enclosures = literal_ranges(text, REGEX_EXTS[lang], code_start)
			has_literal_idx = True
		# 最外のリテラルの始まる行の共有（補間内の独立コメントの安全な行への移動に使用）
		if idx in enclosures:
			literal_end, literal_line = enclosures[idx], line
		elif idx > literal_end - 1:
			literal_line = -1
		# 行毎に共有するインデントと，トークンの直前の区切の取得
		if not has_line_token:
			indent = LINE_INDENT.match(src, line_start).group()
			has_line_token = True
		separator: str = src[positions[gap_start]:pos]
		# １６進のエスケープは後の空白１つを終わりに含む為，直前のトークンの末尾の空白を区切とする（CSS Syntax の consume an escaped code point）
		if not separator and lang in ("css", "scss") and found:
			separator = found[-1].src_text[len(found[-1].src_text.rstrip(" \t")):]
		col: int = pos - line_start
		is_comment: bool = False
		# 地の文と，引用形・区切付リテラルの保護
		if idx < prose_end:
			word: re.Match[str]|None = WORD.match(text, idx)
			end = min(word.end() if word else idx + 1, prose_end)
		elif lang in ("c", "cpp", "h") and (char.isdigit() or char == "." and text[idx + 1:idx + 2].isdigit()):
			end = CPP_NUMBER.match(text, idx).end()
		elif lang in ("cpp", "h") and (raw := CPP_RAW_HEAD.match(text, idx)):
			raw_end: str = ")" + raw.group(1) + "\""
			close: int = text.find(raw_end, raw.end())
			end = len(text) if close < 0 else close + len(raw_end)
		elif lang in HEREDOC_LANGS and (heredoc := HEREDOC_START.match(text, idx)):
			heredocs.append(heredoc.group(2))
			end = heredoc.end()
		elif idx in protected:
			end = protected[idx]
		elif lang in TRIPLE_QUOTE_LANGS and text.startswith(("\"\"\"", "'''"), idx):
			close = text.find(text[idx:idx + 3], idx + 3)
			end = len(text) if close < 0 else close + 3
		elif lang == "csharp" and text.startswith(("$@\"", "@\"", "@$\""), idx):
			end = idx + (3 if text.startswith(("$@\"", "@$\""), idx) else 2)
			while end < len(text):
				if text.startswith("\"\"", end):
					end += 2
				elif text[end] == "\"":
					end += 1
					break
				else:
					end += 1
		elif lang == "php" and text.startswith("?>", idx):
			end = idx + 2
			prose_end = php_prose_end(text, end)
		else:
			# コメント開始記号と本文の抽出
			opener: str = next((opener for opener in openers if text.startswith(opener, idx)), "")
			if lang in HEREDOC_LANGS and text.startswith("#{", idx) or opener in COLUMN_ZERO and col:
				opener = ""
			if opener:
				is_comment = True
				if opener in COLUMN_ZERO:
					closer: re.Match[str]|None = re.compile(rf"^{re.escape(BLOCKS[opener])}\b", re.M).search(text, idx)
					end = line_end(text, closer.start()) if closer else len(text)
				elif opener == "/*" and lang in NESTED_COMMENT_LANGS:
					depth: int = 1
					end = len(text)
					for delimiter in COMMENT_DELIMITERS.finditer(text, idx + len(opener)):
						depth += 1 if delimiter.group() == "/*" else -1
						if not depth:
							end = delimiter.end()
							break
					# 閉じの無い囲みは原文の終わり迄の保護領域の一部で，配置するコメントでない（整形仕様 5.4）
					is_comment = not depth
				elif opener in BLOCKS:
					close = text.find(BLOCKS[opener], idx + len(opener))
					end = len(text) if close < 0 else close + len(BLOCKS[opener])
					# 閉じの無い囲みは原文の終わり迄の保護領域の一部で，配置するコメントでない（整形仕様 5.4）
					is_comment = close > -1
				else:
					end = line_end(text, idx)
					if lang == "php" and (close := text.find("?>", idx, end)) > -1:
						end = close
			elif lang == "rust" and char == "'":
				# 次の単引用符迄探さず，文字リテラルの完結する記法だけを１つに読む
				literal: re.Match[str]|None = match_rust_char_literal(text, idx)
				end = literal.end() if literal else idx + 1
			elif char in "\"'`":
				# 同じ引用符の終端を１度だけ求め，未閉の引用符は記号として回復する
				if char not in quotes:
					quotes[char] = quote_ends(text, char)
				end = quotes[char][idx]
				# 行を跨げないリテラルの閉じない引用符の内容は，行の終わりで終わる（整形仕様 5.4）
				if end == idx + 1 and char != "`" and lang in LINE_LITERAL_LANGS:
					end = line_end(text, idx)
			else:
				word = WORD.match(text, idx)
				end = word.end() if word else idx + 1
		# トークンの共通の記録と行・式境界の更新
		end = min(end, len(text))
		# 埋込の開始タグは子のコードのトークンに含めない
		if is_comment or idx > code_start - 1:
			body: str = text[idx:end]
			end_line: int = logical_line + body.count("\n")
			found.append(
				Token(body, src[pos:positions[end]], line, is_comment, False, indent, col, separator, literal_line, logical_line, end_line)
			)
			if not is_comment:
				code_lines.update(range(logical_line, end_line + 1))
		idx, gap_start = end, end
	# 同じ行で続くコメントの並びは，改行を含む囲みも読み飛ばして１つに見る（整形仕様 8.1.1）
	head: int = 0
	for idx, token in enumerate(found):
		if not token.is_comment:
			head = idx + 1
			continue
		if idx > head and found[idx - 1].logical_end_line != token.logical_line:
			head = idx
		following: Token|None = found[idx + 1] if idx + 1 < len(found) else None
		if following is not None and following.is_comment and following.logical_line == token.logical_end_line:
			continue
		# 並びの両端の行にコードの無い物を独立とする
		is_standalone: bool = found[head].logical_line not in code_lines and token.logical_end_line not in code_lines
		for pos in range(head, idx + 1):
			found[pos] = found[pos]._replace(is_standalone=is_standalone)
	# 分類したトークン列の返戻
	return found

def markup_script_starts(text: str) -> set[int]:
	"""内容の `<!--` から `-->` 迄が親のコメントと為り，JavaScript の字でない `<script>` の開始位置を返す（整形仕様 5.3.2）
	解析費用 P・ノード数 N・祖先の開始タグの文字数の和 B に対して O(P+N+B)
	引数：
		text: HTML のテキスト
	戻値：
		外来内容と XHTML の `<script>` の開始位置
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗した場合
		ValueError: 位置のダンプが不正な場合
		subprocess.TimeoutExpired: 解析が制限時間内に完了しない場合
	"""
	# 祖先を伴う要素の探索
	found: set[int] = set()
	ancestors: list[Node] = []
	pending: list[tuple[Node, int]] = [(root, 0) for root in reversed(parse_dump(dump_ast(text, "html"), text))]
	while pending:
		node, depth = pending.pop()
		del ancestors[depth:]
		if node.type == "script_element":
			if is_markup_script(ancestors, node):
				found.add(node.start)
			continue
		ancestors.append(node)
		pending.extend((child, depth + 1) for child in reversed(node.children))
	# 開始位置の返戻
	return found

def embedded(text: str) -> list[EmbeddedRegion]:
	"""HTML の埋込領域毎の言語・テキスト・行・深さ・本文の範囲を返す
	文字数 L・埋込の領域数 E・解析費用 P に対して O(L+E log L+P)
	引数：
		text: 照合又は解析するテキスト
	戻値：
		埋込領域毎の言語・本文・位置の一覧
	"""
	# 埋込要素と閉要素の対応付
	found: list[EmbeddedRegion] = []
	line_starts: list[int] = [0, *(match.end() for match in re.finditer("\n", text))]
	line_tabs: list[int] = [TAB_INDENT.match(text, start).end() - start for start in line_starts]
	markup_scripts: set[int] = markup_script_starts(text) if "<!--" in text or "-->" in text else set()
	prev_end: int = 0
	for tag in EMBEDDED_TAG.finditer(text):
		if tag.start() < prev_end:
			continue
		name: str = tag.group(1).lower()
		close: re.Match[str]|None = EMBEDDED_CLOSE[name].search(text, tag.end())
		content_end: int = len(text) if close is None else close.start()
		kind: str = unescape(
			next(
				(
					next((val for val in attr.groups()[1:] if val is not None), "") for attr in list(ATTRIBUTE.finditer(tag.group(2))) if attr
					.group(1).lower() == "type"
				),
				""
			)
		).strip().lower()
		should_inspect: bool = (
			not kind or (kind == "module" or kind.split(";", 1)[0].strip() in SCRIPT_TYPES if name == "script" else kind == "text/css")
		)
		close_line: int = bisect_right(line_starts, content_end) - 1
		# 開始の要素の在る行の先頭から読み，同じ行の中身を独立した行の物と見誤らない
		first_line: int = bisect_right(line_starts, tag.start()) - 1
		body_start: int = max(line_starts[first_line], prev_end)
		content: str = text[tag.end():content_end]
		if name == "script" and should_inspect and kind != "module" and tag.start() not in markup_scripts:
			content = classic_script_source(content, True)
		found.append(
			EmbeddedRegion(
				EMBEDDED[name],
				text[body_start:tag.end()] + content,
				first_line,
				line_tabs[close_line if close else first_line],
				tag.end(),
				content_end,
				should_inspect
			)
		)
		prev_end = len(text) if close is None else close.end()
	# 埋込の領域の返戻
	return found

def regions(text: str, lang: str) -> list[Region]:
	"""指定言語で検査する領域毎のトークンと最上位の深さと領域の言語を返す
	HTML では本体と埋込の JavaScript, CSS を別の領域とする
	文字数 L・埋込の領域数 E・リテラルインデックスの構築費用 P に対して O((E+1)L+P)
	引数：
		text: 照合又は解析するテキスト
		lang: テストケースの言語
	戻値：
		トークン・最上位の深さ・言語を持つ領域の一覧
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: リテラルの解析又は原文との対応付が失敗する場合
		ValueError: パーサーの出力が不正な場合
		json.JSONDecodeError: パーサーのノード値が有効な JSON でない場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# HTML 以外の領域の選択
	if lang != "html":
		# 全体を１つの領域とする事の返戻
		tokens: list[Token] = lex(classic_script_source(text) if lang in ("javascript", "javascriptreact") else text, lang)
		parens: tuple[tuple[str, ...], ...] = (
			cpp_semantic_parens(text) if
			lang in ("cpp", "h") and any(token.text == "decltype" for token in tokens if not token.is_comment) else
			()
		)
		# 本文のトークンと型に作用する括弧の記録と地の文の返戻
		return [Region(tokens, 0, lang, -1, parens, php_prose(text, tokens) if lang == "php" else ())]
	# 埋込領域を除いた HTML 本体の構築
	sections: list[EmbeddedRegion] = embedded(text)
	parts: list[str] = []
	start: int = 0
	for section in sections:
		parts.append(text[start:section.content_start])
		parts.append(re.sub(r"[^\n]", " ", text[section.content_start:section.content_end]))
		start = section.content_end
	parts.append(text[start:])
	# 埋込の本文をトークンと見做さず，HTML 本体の行番号とインデントを保持する
	# HTML の本体と各埋込の領域の返戻
	return [
		Region(lex("".join(parts), "html"), 0, "html", -1),
		*[
			Region(
				lex(section.body, section.lang, section.first_line, section.content_start + len(section.body) - section.content_end),
				section.base,
				section.lang,
				section.first_line
			) for section in sections if section.should_inspect
		]
	]

def depth_mismatches(parsed: list[Region], text: str) -> list[str]:
	"""指定言語の独立コメントの深さとインデントの違反を行順に返す
	深さは後続のコード行，無ければ領域の終端に対応する深さと比較する
	文字数 L・トークン数 N に対して O(L+N log N)
	引数：
		parsed: 解析済の領域の一覧
		text: 照合又は解析するテキスト
	戻値：
		独立コメントの深さとインデントの違反の一覧
	"""
	# 行の深さの照合の準備
	depths: list[int] = [len(line) - len(line.lstrip("\t")) for line in text.split("\n")]
	# 行と違反の組
	found: list[tuple[int, str]] = []
	# 後続コード行の深さの追跡
	for tokens, base, *_ in parsed:
		# 後続のコード行の深さ（末尾から遡って求める）
		following: int = base
		for token in reversed(tokens):
			if not token.is_comment:
				# 終端が行の先頭に残るのは保護領域に接する改行の後だけで，其の行のインデントは原文の儘である（整形仕様 5.4）
				if token.text != ";" or token.has_preceding_text:
					following = depths[token.line]
				continue
			if not token.is_standalone or token.has_preceding_text:
				continue
			if token.indent.strip("\t"):
				found.append((token.line, f"{token.line + 1} 行目の {token.text[:40]}：タブでなくインデントした"))
			elif len(token.indent) != following and not token.text.startswith(COLUMN_ZERO):
				found.append((token.line, f"{token.line + 1} 行目の {token.text[:40]}：深さ {len(token.indent)}，後続のコード行の深さ {following}"))
			elif not token.text.startswith(COLUMN_ZERO):
				# 継続行が全て `*` で始まる囲みは，其の行を開始の行と同じ深さに半角スペース１つを置いて揃える（記号の無い本文の行を持つ物は逐語の儘）
				rests: list[str] = token.src_text.split("\n")[1:]
				for offset, rest in enumerate(rests if all(rest.lstrip(" \t").startswith("*") for rest in rests) else [], 1):
					if rest[:len(rest) - len(rest.lstrip(" \t"))] != token.indent + " ":
						found.append((token.line + offset, f"{token.line + offset + 1} 行目の {rest.strip()[:40]}：囲みの継続行の深さが開始の行と違う"))
	# 食違の一覧（行の順）の返戻
	return [problem for _, problem in sorted(found)]

def blocked_lines(tokens: list[Token], lang: str) -> dict[int, int]:
	"""行頭へ独立コメントを置けない出力の行と，其の行を含む領域の始まる行の対応を返す（整形仕様 8.5, 8.6）
	領域は Ruby のリテラル，Rust の複数行リテラル，PHP のヒアドキュメント，コードの文脈で始まる JSX の要素と，CSS のセレクターの並びの要素とし，領域の始まる行自身は置ける
	コードのトークン数 N・テキストの文字数 L に対して O(N+L)
	引数：
		tokens: コードのトークンの並び
		lang: テストケースの言語
	戻値：
		独立コメントを置けない行と領域の開始行の対応
	"""
	# 独立コメントを置けない行の収集
	found: dict[int, int] = {}
	# 字句解析と共有した Ruby の最外のリテラルの境界
	if lang == "ruby":
		for token in tokens:
			if token.literal_line < 0:
				continue
			for line in range(max(token.line, token.literal_line + 1), token.line + token.src_text.count("\n") + 1):
				found.setdefault(line, token.literal_line)
	# Rust では複数行リテラルの内部だけを保護し，マクロのコード行は通常のアンカーとして扱う
	elif lang == "rust":
		for token in tokens:
			if token.is_comment:
				continue
			for line in range(token.line + 1, token.line + token.src_text.count("\n") + 1):
				found.setdefault(line, token.line)
	# PHP のヒアドキュメントは，開始の行の後から終端の語の行の前迄を本文とする
	elif lang == "php":
		label: str = ""
		start: int = 0
		for idx, token in enumerate(tokens):
			if label:
				if token.text == label and tokens[idx - 1].line < token.line:
					label = ""
				else:
					found.setdefault(token.line, start)
			elif WORD.fullmatch(name := token.text.strip("'\"")) and [part.text for part in tokens[max(0, idx - 3):idx]] == ["<", "<", "<"]:
				label, start = name, token.line
	# CSS のセレクターの途中の物は，其れを含む並びの要素の前へ置く（整形仕様 8.2）
	elif lang in ("css", "scss"):
		item_line: int = -1
		nest: int = 0
		inner_lines: dict[int, int] = {}
		for idx, token in enumerate(tokens):
			prev: str = tokens[idx - 1].text if idx else ";"
			if not nest and prev in ("{", "}", ";", ","):
				item_line = token.line
			elif token.line != tokens[idx - 1].line:
				inner_lines.setdefault(token.line, item_line)
			# 規則の本体の前だけをセレクターとし，補間の波括弧は囲みに数える
			is_interpolation: bool = token.text == "{" and prev == "#"
			if token.text in ("(", "[") or is_interpolation:
				nest += 1
			elif nest and token.text in (")", "]", "}"):
				nest -= 1
			elif token.text in ("{", "}", ";"):
				if token.text == "{":
					found.update(inner_lines)
				inner_lines = {}
	# JSX の要素領域の走査
	elif lang in MARKUP_LANGS:
		# 文脈の積（コードの `"code"`，`"brace"`，`"container"`，タグの中の `"tag"`，`"self"`，本文の `"children"`，閉じのタグの `"close"`）と，コードの文脈で始めた要素の始まる行の積
		contexts: list[str] = ["code"]
		starts: list[int] = []
		# タグ名に続く型引数の括弧は，開始タグの終端と区別する（関数型のアローの > も閉じにしない）
		type_ends: list[str] = []
		type_brackets: dict[str, str] = {"(": ")", "<": ">", "[": "]", "{": "}"}
		for idx, token in enumerate(tokens):
			if (not idx or token.line != tokens[idx - 1].line) and contexts[-1] in MARKUP_INSIDE and starts:
				found.setdefault(token.line, starts[-1])
			following: str = tokens[idx + 1].text if idx + 1 < len(tokens) else ""
			prev: str = tokens[idx - 1].text if idx else ""
			if contexts[-1] in MARKUP_INSIDE:
				if contexts[-1] == "tag" and (type_ends or token.text == "<"):
					if token.text in type_brackets:
						type_ends.append(type_brackets[token.text])
					elif token.text == type_ends[-1] and not (token.text == ">" and prev == "="):
						type_ends.pop()
				elif contexts[-1] == "children" and token.text == "<":
					contexts.append("close" if following == "/" else "tag")
				elif contexts[-1] in ("children", "tag") and token.text == "{":
					contexts.append("brace" if contexts[-1] == "tag" else "container")
				elif contexts[-1] == "tag" and token.text == "/" and following == ">":
					contexts[-1] = "self"
				elif contexts[-1] == "tag" and token.text == ">":
					contexts[-1] = "children"
				elif contexts[-1] in ("close", "self") and token.text == ">":
					# 閉じのタグは其の要素の本文も閉じ，コードの文脈へ戻れば領域を終える
					if contexts.pop() == "close":
						contexts.pop()
					if contexts[-1] not in MARKUP_INSIDE:
						starts.pop()
			elif (
				token.text == "<" and (WORD.fullmatch(following) or following == ">") and
				(not (WORD.fullmatch(prev) or prev in (")", "]")) or prev in MARKUP_LEADS)
			):
				starts.append(token.line)
				contexts.append("tag")
			elif token.text == "{":
				contexts.append("brace")
			elif token.text == "}" and len(contexts) > 1:
				contexts.pop()
	# 置けない行と領域の始まる行の対応の返戻
	return found

def goal_spans(roots: list[Node], text: str, ext: str) -> list[tuple[int, int]]:
	"""古典スクリプトとモジュールの両方の文法で読める原文の，関数の外の `await` に依ってトークンの異なる範囲を返す（整形仕様 3.1）
	名前の読みは同じ長さの別の名前，単項演算子の読みは同じ長さの `void ` へ換えて解析する
	ノード数 N・`await` の数 A・原文量 B・解析費用 P に対して O(N+AB+P)
	引数：
		roots: 原文の木
		text: 原文
		ext: パーサーに渡す ECMAScript の言語の拡張子
	戻値：
		読みの異なるトークンの範囲，片方の文法でしか読めない原文は空の一覧
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		ValueError: パーサーの出力が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 関数の外の `await` の収集
	words: set[int] = set()
	pending: list[Node] = list(roots)
	while pending:
		node: Node = pending.pop()
		if node.type in ("export_statement", "import_statement", "meta_property"):
			# モジュールだけの構文を持つ原文の返戻
			return []
		if not node.children and node.text == "await":
			words.add(node.start)
		elif node.type not in JS_FUNCTION_SCOPES:
			pending.extend(node.children)
	if not words:
		# 読みの分かれない原文の返戻
		return []
	# 両方の読みのトークンの比較
	readings: list[set[tuple[int, int, str]]] = []
	for word in "Await", "void ":
		trial: str = text
		for start in words:
			trial = trial[:start] + word + trial[start + len(word):]
		reading: list[Node] = parse_dump(dump_ast(trial, ext), trial)
		if has_error(reading):
			# 片方の文法でしか読めない原文の返戻
			return []
		readings.append({(start, end, node.type) for node, start, end in source_leaves(reading) if start not in words})
	# 片方の読みだけに在るトークンの範囲の返戻
	return [(start, end) for start, end, _ in readings[0] ^ readings[1]]

def mark_held(parsed: list[Region], text: str, lang: str) -> list[Region]:
	"""保護領域と読みの分かれる範囲の中，又は其れに接するトークン境界に在る，規定の形でない前置区切の行末コメントへマーカーを付ける（整形仕様 5.4, 5.6）
	規定の形でない前置区切の無い出力は構文木を読まない
	トークン数 N・マーカーの候補の数 C・範囲の数 K・原文量 B・解析費用 P に対して O(N+K(B+C)+P)
	引数：
		parsed: 出力の解析済の領域
		text: 出力のテキスト
		lang: テストケースの言語
	戻値：
		マーカーを付けた領域
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		ValueError: パーサーの出力が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# マーカーの候補の選別
	candidates: set[int] = {
		idx for region in parsed if region.lang == lang != "html" for idx, token in enumerate(region.tokens) if token.is_comment and
		not token.is_standalone and token.separator != " " and (not token.separator or token.separator.strip("\t"))
	}
	if not candidates:
		# 候補の無い領域の返戻
		return parsed
	# 原文の儘とする範囲の収集
	# 条件の組が分ける文は，パーサーが其の前後の文迄をエラーにしない様に，同じ長さの空文へ換えて読む
	spans: list[tuple[int, int]] = (
		[(start, end) for start, end, _, _ in split_statement_spans(lang, text)] if lang in ("c", "cpp", "h") else []
	)
	source: str = text
	for start, end in spans:
		source = source[:start] + ";".ljust(end - start) + source[end:]
	ext: str = parser_ext(TREE_LANGS.get(lang, lang))
	roots: list[Node] = parse_dump(dump_ast(source, ext), source)
	spans += error_spans(roots)
	if lang in SCRIPT_LANGS:
		spans += goal_spans(roots, text, ext)
	# コメントの前後のコードの境界と範囲の照合
	line_starts: list[int] = [0, *(match.end() for match in re.finditer("\n", text))]
	tokens: list[Token] = parsed[0].tokens
	starts: list[int] = [line_starts[token.line] + token.col for token in tokens]
	code: list[tuple[int, int]] = [
		(0, 0),
		*((start, start + len(token.src_text)) for start, token in zip(starts, tokens) if not token.is_comment),
		(len(text), len(text))
	]
	marked: list[Token] = []
	pos: int = 0
	for idx, token in enumerate(tokens):
		if not token.is_comment:
			pos += 1
		elif idx in candidates:
			token = token._replace(
				is_held=any(first <= code[pos + 1][0] and code[pos][1] <= last for first, last in spans),
				is_row_held=any(first <= line_starts[token.line] + len(token.indent) and starts[idx] <= last for first, last in spans)
			)
		marked.append(token)
	# マーカーを付けた領域の返戻
	return [parsed[0]._replace(tokens=marked)]

def stacked_marks(text: str, marker: str, should_include_enclosed: bool = False) -> list[tuple[int, int, str, str]]:
	"""行末コメントの積んだ記号毎の開始・終了の位置，前の空白，其の整形後の綴りを順に返す
	空白（スペース・タブ・全角スペース）の後に在り，括弧・クォートと保持範囲の外に在る物だけを論理行の区切とする（整形仕様 8.5.5）
	囲みの中の記号の前は，本文の空白として全角スペースと連続するスペースを整え，タブと保持範囲の字は変えない（整形仕様 8.3.2）
	本文の文字数 B に対して O(B)
	引数：
		text: コメントのテキスト又は本文
		marker: 後の半角スペースを除いた記号の正規表現
		should_include_enclosed: 記録を繋いだ出力との照合の為に，囲みの中の記号も収集するか
	戻値：
		前の空白の開始と記号の後の半角スペースの終了の位置，前の空白，整形後の前の空白の並び
	"""
	# 記号の候補の収集
	found: list[tuple[int, int, str, str]] = []
	matches: list[re.Match[str]] = [
		match for match in re.finditer(rf"([ \t\u3000]*){marker}(?=( ?))", text) if should_include_enclosed or match[1] and match[2]
	]
	if not matches:
		# 記号の無い本文の空の結果の返戻
		return found
	inside: bytearray
	protected: bytearray
	inside, protected = comment_enclosures(text)
	for match in matches:
		mark: int = match.end() - 1
		is_enclosed: bool = bool(inside[mark] or protected[mark])
		if not (should_include_enclosed if is_enclosed else match[1] and match[2]):
			continue
		# 括弧類に接する空白の除去の有無は，保持範囲の外では区別しない
		gap: str = match[1] or ("" if protected[mark] else " ")
		expected: str = gap
		if not is_enclosed:
			expected = "\t" * gap.count("\t") or " "
		elif not protected[mark]:
			expected = re.sub(" +", " ", gap.replace("\u3000", " "))
		found.append((match.start(), match.end(2), gap, expected))
	# 収集した記号の返戻
	return found

def comment_rows(tokens: list[Token]) -> Iterator[tuple[Token, str]]:
	"""行末コメントと，其の行の先頭からコメントの終端迄の綴りの組を順に返す
	トークン数 N・本文量 B・１行のコメントの数の最大 M に対して O(N+BM)
	引数：
		tokens: 行の順のトークン
	戻値：
		行末コメントと綴りの組の並び
	"""
	# 前のトークンの始まる行と，行の先頭からの綴り
	line: int = -1
	row: list[str] = []
	for token in tokens:
		if token.line != line or not token.has_preceding_text:
			row = [token.src_text]
		else:
			row += [token.separator, token.src_text]
		line = token.line
		if token.is_comment and token.has_preceding_text:
			yield token, "".join(row)

def separator_mismatches(parsed: list[Region], before: Sequence[Region] = ()) -> list[str]:
	"""指定言語の行末コメントの前置区切の違反を行順に返す（整形仕様 8.5）
	行末コメントは同じ行の前にコード又はコメントが在り，同じ行にコードが続かない物とし，前置区切はタブだけ又は半角スペース１つとする
	行末へ積んだ記号の前の区切も同じ規則で検査し，テキストを保つ領域 (JSX) の物は除く
	保護領域の境界の物は，原文の同じ記録と，前置区切と綴りがバイト一致する事を求める（整形仕様 5.4）
	行の先頭から保護領域の中に在る物は，行の先頭からのトークンと其の間の空白もバイト一致する事を求める
	領域数 E・トークン数 N・全トークンの本文量 B・１行のコメントの数の最大 M に対して O(E+N+B (M+log(B+1)))
	引数：
		parsed: 解析済の領域の一覧
		before: 原文の解析済の領域の一覧
	戻値：
		行末コメントの前置区切の違反の一覧
	"""
	# 原文の記録の前置区切と綴りの出現数と，行の先頭からの並びの出現数
	originals: Counter[tuple[str, str]] = (
		Counter((token.separator, token.src_text) for region in before for token in region.tokens if token.is_comment)
	)
	rows: Counter[str] = Counter(row for region in before for _, row in comment_rows(region.tokens))
	# 行と違反の組
	found: list[tuple[int, str]] = []
	for tokens, _, inner, tag_line, *_ in parsed:
		if inner == "html":
			continue
		blocked: dict[int, int] = blocked_lines(tokens, inner)
		# 後に続くコードのトークンの始まる行（末尾から遡って求め，無ければ最終行の後）
		following: int = tokens[-1].logical_end_line + 1 if tokens else 0
		held_rows: dict[Token, str] = {token: row for token, row in comment_rows(tokens) if token.is_row_held}
		for token in reversed(tokens):
			if not token.is_comment:
				following = token.logical_line + (inner == "php" and token.text == "?>")
				continue
			if (
				token.is_standalone or token.line in blocked or token.line == tag_line or not token.has_preceding_text or
				following <= token.logical_end_line
			):
				continue
			if token.is_held and originals[token.separator, token.src_text] and (token not in held_rows or rows[held_rows[token]]):
				originals[token.separator, token.src_text] -= 1
				continue
			# 行末へ積んだ記号の前の区切も同じ規則とし，囲みの中の記号の前は本文の空白の規定で照らす
			opener: str = next(opener for opener in OPENERS[inner] if token.text.startswith(opener))
			gaps: list[tuple[str, str]] = [(token.separator, "\t" * token.separator.count("\t") or " ")]
			if opener not in BLOCKS:
				gaps += [(gap, expected) for _, _, gap, expected in stacked_marks(token.text[len(opener):], re.escape(opener), True)]
			for gap, expected in gaps:
				if gap != expected:
					found.append((token.line, f"{token.line + 1} 行目の {token.text[:40]}：前置区切り {gap!r}"))
	# 違反の一覧（行の順）の返戻
	return [problem for _, problem in sorted(found)]

def document_opening(text: str) -> str:
	"""ドキュメントの開始記号を返す（４つ以上の `/` で始まる行は通常コメント，整形仕様 4.2.3）
	O(1)
	引数：
		text: コメントのテキスト
	戻値：
		開始記号（ドキュメントでなければ空）
	"""
	# 開始記号の返戻
	return "" if text.startswith("////") else next((opening for opening in DOCUMENTS if text.startswith(opening)), "")

def undecorated_body(body: str, mark: str|None = None) -> str:
	"""囲みの本文から，継続行の頭の装飾の `*` を除く
	装飾は，最初の `*` で始まる継続行（`*` だけの行を除く）で `*` の後に空白が在る時だけとし，密着する `*` は本文の字である
	本文の文字数 B に対して O(B)
	引数：
		body: 開始記号と終端記号を除いた本文
		mark: 処理系が行毎に除く綴り（無ければ全ての空でない継続行に在る時だけ１つを除く）
	戻値：
		装飾を除いた本文
	"""
	# 継続行の頭の空白の除去
	first, *rest = body.split("\n")
	rows: list[str] = [row.lstrip(" \t\u3000") for row in rest]
	# `*` だけの行は，行毎に続く全てを除く処理系でも１つだけを装飾とする
	star: str = rf"(?:{mark or '[*]'}(?=[^*])|[*])"
	leading: str|None = next((row for row in rows if row.startswith("*") and (row == "*" or row.strip("*"))), None)
	if (
		leading is None or re.match(rf"{star}(?:[ \t\u3000]|$)", leading) is None or
		mark is None and any(row and not row.startswith("*") for row in rows)
	):
		# 装飾の無い本文の返戻
		return body
	# 装飾を除いた本文の返戻
	return "\n".join([first, *(re.sub(rf"^{star}[ \t\u3000]?", "", row) for row in rows)])

def comment_body(text: str, lang: str) -> str:
	"""記号と継続行の装飾を除いたコメント本文を返す
	テキストの文字数 B に対して O(B)
	引数：
		text: コメントのテキスト又は本文
		lang: ドキュメント形式を決める言語
	戻値：
		正規化の対象の本文
	"""
	# 本文の `!` と区別したドキュメントの開始記号の除去（整形仕様 4.2）
	opening: str = document_opening(text)
	# C 系の前のメンバーのドキュメントの頭 `<` は記号の一部で，本文の字でない（整形仕様 8.5）
	if opening and lang in DOC_DOXYGEN_LANGS and text.startswith("<", len(opening)):
		opening += "<"
	# 整形仕様 5.3 の記法は名前迄を記号とし，記号を除いた本文で照合する（記号は記録毎のキーへ加える）
	if (pattern := DIRECTIVE_NOTATIONS.get(lang)) is not None and (directive := pattern.match(text)) is not None:
		text = text[directive.end():]
		if directive.group().startswith("/*"):
			text = undecorated_body(text.removesuffix("*/"))
		# 記号と本文の区切空白を除いた本文の返戻
		return text[1:] if text.startswith((" ", "\t")) else text
	if text.startswith(("/*", "<!--")):
		closing: str = "-->" if text.startswith("<!--") else "*/"
		opening = opening or ("<!--" if text.startswith("<!--") else "/*")
		if text.endswith(closing):
			text = text[:-len(closing)]
		text = text[len(opening):]
		if document_opening(opening):
			# ドキュメントの終端記号の前に離れて置く `*` は，飾りの終端 (`**/`) の一部である
			text = undecorated_body(re.sub(r"(?<=\s)\*\Z", "", text), DECORATIONS.get(lang))
		else:
			text = undecorated_body(text)
	elif opening:
		text = text[len(opening):]
	else:
		text = LINE_OPENINGS[lang].sub("", text, count=1)
	# 本文の返戻
	return text

def trailing_separators(parsed: list[Region], should_include_blocked: bool = False) -> list[tuple[str, str, tuple[int, int]]]:
	"""指定言語の行末へ積んだ記号毎の本文・前置区切・コード境界を返す
	行末コメントは同じ行の前にコード又はコメントが在り，同じ行にコードが続かない物とする
	括弧・クォートと保持範囲の中の記号でも分け，別の記録を囲みの中へ繋いだ出力も元の記録と対応させる
	原文では移動前の記録も収集して前置区切を整形後の綴りで返し，出力ではテキストを保つ領域と保護領域の境界の物を除く
	領域数 E・トークン数 N・全トークンの本文量 B に対して O(E+N+B log(B+1))
	引数：
		parsed: 解析済の領域の一覧
		should_include_blocked: 移動前の原文の記録として差込禁止領域の物も収集するか
	戻値：
		行末の記号毎の本文・前置区切・領域とコードの境界の一覧
	"""
	# 行末コメントの区切の収集
	found: list[tuple[int, int, int, str, str, tuple[int, int]]] = []
	for region_idx, (tokens, _, inner, *_) in enumerate(parsed):
		if inner == "html":
			continue
		blocked: dict[int, int] = blocked_lines(tokens, inner)
		# 後に続くコードのトークンの始まる行（末尾から遡って求め，無ければ最終行の後）
		code_pos: int = sum(not token.is_comment for token in tokens)
		following: int = tokens[-1].logical_end_line + 1 if tokens else 0
		for token in reversed(tokens):
			if not token.is_comment:
				code_pos -= 1
				following = token.logical_line + (inner == "php" and token.text == "?>")
				continue
			if (
				token.is_standalone or not should_include_blocked and (token.line in blocked or token.is_held) or
				not token.has_preceding_text or following <= token.logical_end_line
			):
				continue
			# 最初の記録の開始記号は，行・囲み共に文キーで記法を識別する迄保つ
			# 積んだ記号の記法（`///`, `//!`, `//!<` 等）は，最初の記録と違う物も区切とする
			# 開始記号の後の空白に続く記号と，囲みの本文の行形式の記号も，論理行の区切である（整形仕様 8.5.5）
			opener: str = next(opener for opener in OPENERS[inner] if token.text.startswith(opener))
			marker: str = OPENERS[inner][0] if opener in BLOCKS else opener
			content: str = token.text.removesuffix(BLOCKS[opener]).rstrip() if opener in BLOCKS else token.text
			parts: list[str] = []
			last: int = 0
			for start, end, gap, expected in stacked_marks(content, re.escape(marker) + "[/!]?<?", True) if marker not in BLOCKS else []:
				parts += [content[last:start], expected if should_include_blocked else gap]
				last = end
			parts.append(content[last:])
			# 本文の無い先頭の論理行は除かれ，記録の前置区切は残る最初の論理行に付く（整形仕様 8.1.1, 8.3.2, 8.5.5）
			head: int = 0
			while head + 2 < len(parts) and not sentence_keys(parts[head], inner):
				head += 2
			leading_gap: str = "\t" * token.separator.count("\t") or " " if should_include_blocked else token.separator
			for part, preceding_gap in zip(parts[head::2], [leading_gap, *parts[head + 1::2]]):
				body: str = part if should_include_blocked else part.split("\n", 1)[0]
				found.append((token.line, token.col, len(found), body, preceding_gap, (region_idx, code_pos)))
	# 本文と前置区切の組の一覧（原文の順）の返戻
	return [(body, gap, anchor) for _, _, _, body, gap, anchor in sorted(found)]

# 行頭の区切子の除去で除く字（整形仕様 8.3.2）
LEADING_SEPARATORS: str = ",，、:：;；?？!！.．。"

# 説明文の括弧・引用の対（開き，閉じ）
# 製品の `SentenceBrackets` と同じ組を仕様から定める（製品から読まない）
SENTENCE_BRACKETS: dict[str, str] = {
	"(": ")",
	"[": "]",
	"{": "}",
	"‘": "’",
	"“": "”",
	"〈": "〉",
	"《": "》",
	"「": "」",
	"『": "』",
	"【": "】",
	"〔": "〕",
	"〖": "〗",
	"〘": "〙",
	"〚": "〛",
	"（": "）",
	"＜": "＞",
	"［": "］",
	"｛": "｝"
}

def comment_alnum_kind(char: str) -> str:
	"""説明文の英数字の種類の取得
	英字はラテン文字と其の互換形とし，仮名・漢字は含めない
	製品の表を参照せず，Unicode の数字・文字名・互換分解から判定する
	固定した Unicode の分解長の上限に対し O(1)
	引数：
		char: 判定する１文字（境界の外側は空の文字列）
	戻値：
		英字は L，数字は N，其の他は空の文字列
	"""
	# 境界の外側の判定
	if not char:
		# 境界の外側の返戻
		return ""
	if unicodedata.category(char).startswith("N"):
		if (
			unicodedata.east_asian_width(char) == "W" and
			not any(part.isascii() and part.isalnum() for part in unicodedata.normalize("NFKD", char))
		):
			# 英数字の互換形でない和文の漢数字の返戻
			return ""
		# 数字の種類の返戻
		return "N"
	# ラテン文字・互換形の英字の種類の返戻
	return (
		"L" if char.isalpha() and any("LATIN" in unicodedata.name(letter, "") for letter in unicodedata.normalize("NFKD", char)) else ""
	)

def is_phonetic_char(char: str) -> bool:
	"""表音文字と其の結合文字かを返す（整形仕様 8.3.3 の英数字）
	文字種と文字名で字母・音節・合字と其の結合文字を読み，全角形・仮名・漢字を除く（ハングルは全角の幅属性を持つが含める）
	製品の表を参照せず，Unicode の文字種・名前・互換形から判定する
	Unicode の文字名の固定長に対し O(1)
	引数：
		char: 判定する１文字（境界の外側は空の文字列）
	戻値：
		表音文字又は其の結合文字なら真
	"""
	# 境界の外側の判定
	if len(char) != 1:
		# 境界の外側の返戻
		return False
	category: str = unicodedata.category(char)
	name: str = unicodedata.name(char, "")
	width: str = unicodedata.east_asian_width(char)
	is_letter: bool = category in ("Ll", "Lt", "Lu") or category[0] == "M" or char.isalpha() and (
		name.startswith("HANGUL ") or any(
			unicodedata.category(part) in ("Ll", "Lt", "Lu") or
			any(kind in unicodedata.name(part, "") for kind in ("LETTER", "LIGATURE", "SYLLAB")) for part in
			unicodedata.normalize("NFKD", char)
		)
	)
	# 字母・音節・合字の種類から，全角形・仮名・漢字を除いた判定の返戻
	return is_letter and width != "F" and (name.startswith("HANGUL ") or width != "W" and "KATAKANA" not in name)

def is_alphanumeric_char(char: str) -> bool:
	"""英数字（表音文字と数字）かを返す（整形仕様 8.3）
	O(1)
	引数：
		char: 判定する１文字（境界の外側は空の文字列）
	戻値：
		表音文字又は数字なら真
	"""
	# 表音文字又は数字かの返戻
	return is_phonetic_char(char) or comment_alnum_kind(char) == "N"

def char_end(chars: Sequence[str], pos: int) -> int:
	"""位置から始まる字の終わりを返す（整形仕様 8.3，記号・字の直後の字は其の字の終わりから読む）
	O(1)
	引数：
		chars: １文字ずつの並び
		pos: 字の始まり
	戻値：
		字の終わり
	"""
	# 字の終わりの返戻
	return pos + 1

def char_base(chars: Sequence[str], end: int) -> str:
	"""位置の直前の字を返す（整形仕様 8.3）
	O(1)
	引数：
		chars: １文字ずつの並び
		end: 直前の字を読む位置
	戻値：
		直前の字（先頭では空の文字列）
	"""
	# 直前の字の返戻
	return chars[end - 1] if end else ""

def is_body_space(char: str) -> bool:
	"""本文で正規化する空白かを返す（整形仕様 8.3，タブと全角スペース以外の Zs は整えない）
	O(1)
	引数：
		char: 判定する文字
	戻値：
		整える空白なら真
	"""
	# ASCII のタブ以外の空白と全角スペースかの返戻
	return char.isspace() and (char.isascii() and char != "\t" or char == "　")

def scan_enclosures(body: str, opens: set[int], closes: set[int], is_pairing: bool) -> tuple[bytearray, bytearray]:
	"""本文の囲み・コード片の読みを走査する
	対応を決める走査では `opens`, `closes` へ対応した開閉記号を記録し，其の後の走査では対応した開閉記号だけで囲みを数える
	本文の文字数 B に対して O(B)
	引数：
		body: コメントの本文
		opens: 対応した開記号の位置（対応を決める走査で記録する）
		closes: 対応した閉記号の位置（同上）
		is_pairing: 対応を決める走査か
	戻値：
		囲みの内部，コードの保護の各位置の配列
	"""
	# 囲み・コード片の元の読みの確定
	inside: bytearray = bytearray(len(body))
	protected: bytearray = bytearray(len(body))
	# 開いて居る開記号の閉記号と位置，閉記号毎の開いて居る数
	pending: list[tuple[str, int]] = []
	counts: Counter[str] = Counter()
	depth: int = 0
	backticks: int = 0
	slashes: int = 0
	pos: int = 0
	# 同じ長さの次のバッククォート列と対応する列だけをコードスパンとし，対応の無い列は本文の字とする（タグの行で区切る）
	openers: set[int] = set()
	latest: dict[int, int] = {}
	for run in re.finditer(r"`+|\n(?=[@\\][A-Za-z])", body):
		if run[0] == "\n":
			latest.clear()
		else:
			if len(run[0]) in latest:
				openers.add(latest[len(run[0])])
			latest[len(run[0])] = run.start()
	while pos < len(body):
		char: str = body[pos]
		inside[pos] = bool(depth)
		is_escaped: bool = bool(slashes % 2)
		if char == "`" and (backticks or not is_escaped and pos in openers):
			end: int = pos + 1
			while end < len(body) and body[end] == "`":
				end += 1
			protected[pos:end] = b"\1" * (end - pos)
			if not backticks:
				backticks = end - pos
				# 行単位のコード例（同じ行に逆引用符を持たない３つ以上の並びで開く物）の行は対応を跨がせない（整形仕様 8.3.3）
				line_end: int = body.find("\n", end)
				if backticks > 2 and "`" not in body[end:len(body) if line_end < 0 else line_end]:
					pending.clear()
					counts.clear()
			elif backticks == end - pos:
				backticks = 0
			slashes = 0
			pos = end
			continue
		if backticks:
			protected[pos] = 1
		else:
			is_apostrophe: bool = (
				char in "'’" and bool(pos) and char_end(body, pos) < len(body) and is_alphanumeric_char(char_base(body, pos)) and
				is_alphanumeric_char(body[char_end(body, pos)])
			)
			if not is_apostrophe and (not is_escaped or char not in "\"'‘’“”"):
				is_opening: bool = (
					char in SENTENCE_BRACKETS or char in "\"'" and not (char == "'" and pos and is_alphanumeric_char(char_base(body, pos)))
				)
				if is_pairing:
					if counts[char]:
						# 同じ種類の開記号迄の降ろしと対応の記録
						while True:
							closer, start = pending.pop()
							counts[closer] -= 1
							if closer == char:
								opens.add(start)
								closes.add(pos)
								break
					elif is_opening:
						pending.append((SENTENCE_BRACKETS.get(char, char), pos))
						counts[SENTENCE_BRACKETS.get(char, char)] += 1
				elif pos in closes:
					depth -= 1
				elif pos in opens:
					depth += 1
		slashes = slashes + 1 if char == "\\" else 0
		pos += 1
	# 各位置の保持条件の返戻
	return inside, protected

def comment_pairs(body: str) -> tuple[set[int], set[int]]:
	"""本文の括弧・クォートの開閉の対応を確定する
	閉記号は同じ種類の開いて居る開記号と対応し，間の開記号は対応の無い開記号とする（整形仕様 8.3）
	本文の文字数 B に対して O(B)
	引数：
		body: コメントの本文
	戻値：
		対応した開記号の位置と閉記号の位置の組
	"""
	# 対応を決める走査
	opens: set[int] = set()
	closes: set[int] = set()
	scan_enclosures(body, opens, closes, True)
	# 対応した開閉記号の位置の返戻
	return opens, closes

def comment_enclosures(body: str) -> tuple[bytearray, bytearray]:
	"""本文の各位置に，囲みの内部・コードの保護を対応付ける
	開閉の対応を先に確定し，対応の無い開閉記号は囲みを開閉しない（整形仕様 8.3）
	本文の文字数 B に対して O(B)
	引数：
		body: コメントの本文
	戻値：
		囲みの内部，コードの保護の各位置の配列
	"""
	opens: set[int]
	closes: set[int]
	opens, closes = comment_pairs(body)
	# 対応した開閉記号だけで数えた読みの返戻
	return scan_enclosures(body, opens, closes, False)

def comment_character_kind(char: str) -> tuple[bool, bool]:
	"""全角文字と，全角の区切・括弧・連結記号かを返す
	文字の対応表は追加せず，Unicode の文字種・名前・互換形から判定する
	O(1)
	引数：
		char: 判定する文字
	戻値：
		全角文字か，隣接空白を除く全角記号かの組
	"""
	# Unicode の属性に依る表音文字・単位・通貨と全角形の区別
	category: str = unicodedata.category(char)
	name: str = unicodedata.name(char, "")
	width: str = unicodedata.east_asian_width(char)
	is_phonetic: bool = is_phonetic_char(char)
	is_unit: bool = name == "DEGREE SIGN" or name == "DOUBLE PRIME" or name == "PER MILLE SIGN" or name == "PRIME"
	is_wide: bool = width == "F" or not (char.isascii() or char.isspace() or category in ("Cf", "Sc") or is_phonetic or is_unit)
	# 括弧・引用・ハイフン・演算子と区切子の分類（参照記号等の独立した記号へ禁止を広げず，空白整理の条の無い疑問・感嘆の記号も含めない）
	# 括弧類は対応の有無に依らず全角の字の内の一般カテゴリー Ps, Pe, Pi, Pf の字とする（整形仕様 8.3）
	is_mark: bool = char in "＂＇" or is_wide and (
		category in ("Pd", "Pe", "Pf", "Pi", "Ps", "Sm") or name.endswith("COLON") or name.endswith("COMMA") or
		name.endswith("FULL STOP") or name.endswith("MIDDLE DOT") or unicodedata.normalize("NFKC", char) in "&*/"
	)
	# 幅と隣接空白の禁止条件の返戻
	return is_wide, is_mark

# ドキュメントの本文の HTML のコメント・処理命令・CDATA・宣言
RAW_MARKUP: re.Pattern[str] = re.compile(r"<!--.*?-->|<\?.*?\?>|<!\[CDATA\[.*?\]\]>|<![A-Za-z][^>]*>")
# Markdown が `\` でエスケープする字（ASCII の記号）の内，文字種の選択で変わらない物
MARKDOWN_ESCAPES: str = "\"#$%&'()*+-./<=>@[\\]^_`{|}~"

def stays_apart(
	left: Sequence[str],
	left_end: int,
	right: Sequence[str],
	right_start: int,
	skips_spaces: bool,
	escapes: str = ""
) -> bool:
	"""隣り合うとエスケープ・アポストロフィの読みが変わる２字かを返す（整形仕様 8.3.2 の離す２字）
	続く `\\` と空白の字数 R に対して O(R)
	引数：
		left: 前の字で終わる並び（除いた字は空の文字列）
		left_end: 前の字の終わり
		right: 後の字を含む並び（同上）
		right_start: 後の字の始まり
		skips_spaces: 単引用符の反対側の隣の字を，空白を跨いで読むか（空白整理）
		escapes: クォートの他に，形式の記法が `\\` でエスケープする字
	戻値：
		離す２字なら真
	"""
	def is_word_beyond(chars: Sequence[str], pos: int, step: int) -> bool:
		"""単引用符の反対側の隣の字が英数字かを返す
		跨ぐ空白の字数 R に対して O(R)
		引数：
			chars: 調べる並び
			pos: 調べ始める位置
			step: 進む向き
		戻値：
			隣の字が英数字なら真
		"""
		# 跨ぐ空白の読飛し
		while skips_spaces and -1 < pos < len(chars) and (not chars[pos] or chars[pos] != "\n" and is_body_space(chars[pos])):
			pos += step
		# 隣の字の種類の返戻
		return -1 < pos < len(chars) and is_alphanumeric_char(chars[pos])
	# 隣り合う２字の取得
	before: str = left[left_end - 1]
	after: str = right[right_start]
	if before == "\\" and (after in "\"'‘’“”" or after in escapes):
		slashes: int = 0
		while slashes < left_end and left[left_end - slashes - 1] == "\\":
			slashes += 1
		if slashes % 2:
			# クォート又は形式の記法の字をエスケープする２字の返戻
			return True
	# アポストロフィに変わる２字かの返戻
	return (
		before in "'’" and is_alphanumeric_char(after) and is_word_beyond(left, left_end - 2, -1) or
		after in "'’" and is_alphanumeric_char(before) and is_word_beyond(right, right_start + 1, 1)
	)

def is_comment_space_removable(left: str, right: str, is_left_plain: bool = False, is_right_plain: bool = False) -> bool:
	"""全角文字同士の間や記号に接する，不要な本文の空白かを返す
	コードと引用の保持条件は呼出側で先に確かめる
	O(1)
	引数：
		left: 空白の前の文字
		right: 空白の後の文字
		is_left_plain: 空白の前の字が対応の無い半角の括弧か
		is_right_plain: 空白の後の字が対応の無い半角の括弧か
	戻値：
		空白を除く隣接なら真
	"""
	is_wide_left: bool
	is_mark_left: bool
	is_wide_left, is_mark_left = comment_character_kind(left)
	is_wide_right: bool
	is_mark_right: bool
	is_wide_right, is_mark_right = comment_character_kind(right)
	# 半角の括弧の外側でも，隣が括弧又は区切子なら空白を置かない（対応の無い半角の括弧と半角の `<`，`>` は括弧類でない）
	is_left_boundary: bool = left in ",:;" or unicodedata.category(left) in ("Pe", "Ps") and not is_left_plain
	is_right_boundary: bool = right in ",:;" or unicodedata.category(right) in ("Pe", "Ps") and not is_right_plain
	# 語や数値の一部である半角の点を区切子としない判定の返戻
	return (
		right in ",:;" or is_wide_left and is_wide_right or is_mark_left or is_mark_right or is_left_boundary and is_right_boundary
	)

def reference_reading(lang: str) -> str:
	"""ドキュメント形式が説明文の文字参照を読む種類を返す（整形仕様 8.3.2）
	Doxygen は HTML Commands の表の名前，C# の XML は定義済の５つの名前と数値，従来の Javadoc・本文を Markdown で読む形式・JSDoc は HTML の名前と数値の参照を読み，Go doc と YARD は読まない
	O(1)
	引数：
		lang: ドキュメントの言語
	戻値：
		`"doxygen"`・`"xml"`・`"html"`・`"markdown"`（HTML の参照を読み，本文を Markdown で読む形式）の何れか（参照を読まない形式は空文字列）
	"""
	# 形式毎の読む参照の返戻
	return (
		"doxygen" if lang in ("c", "cpp", "h") else "xml" if lang == "csharp" else "markdown" if
		lang in ("rust", "kotlin", "swift", "php") else
		"html" if lang in ("java", "javascript", "typescript", "tsx") else ""
	)

# Doxygen が HTML 4 の名前に加えて読む名前の参照（整形仕様 8.3.2）
DOXYGEN_REFERENCES: dict[str, str] = {"apos": "'", "tm": "\u2122"}
# C# の XML の定義済の名前の参照
XML_REFERENCES: dict[str, str] = {"amp": "&", "apos": "'", "gt": ">", "lt": "<", "quot": "\""}

def read_reference(text: str, pos: int, references: str) -> str:
	"""形式が読む文字参照の表す字を返す（整形仕様 8.3.2）
	参照の文字数 L に対して O(L)
	引数：
		text: 本文
		pos: 参照の候補の始まり
		references: 読む参照の種類（`reference_reading` の値，空なら読まない）
	戻値：
		参照の表す字（形式が読む参照でなければ空文字列）
	"""
	# 参照の綴りの照合
	match: re.Match[str]|None = (
		re.compile(r"&(#[0-9]+|#[xX][0-9A-Fa-f]+|[A-Za-z][A-Za-z0-9]*);").match(text, pos) if references else None
	)
	if not match:
		# 参照の形でない綴りの返戻
		return ""
	name: str = match[1]
	if references == "doxygen":
		# HTML 4 の名前と Doxygen が加えた名前だけの返戻（数値の参照は読まない）
		return chr(name2codepoint[name]) if name in name2codepoint else DOXYGEN_REFERENCES.get(name, "")
	if references == "xml":
		if not name.startswith("#"):
			# 定義済の名前の返戻
			return XML_REFERENCES.get(name, "")
		if name.startswith("#X"):
			# XML の大文字の X の数値の参照でない綴りの返戻
			return ""
		point: int = int(name[2:], 16) if name.startswith("#x") else int(name[1:])
		# XML が許す字だけの返戻
		return (
			chr(point) if point in (9, 10, 13) or 0X1F < point < 0XD800 or 0XDFFF < point < 0XFFFE or 0XFFFF < point < 0X110000 else ""
		)
	decoded: str = unescape(match[0])
	# HTML の名前と数値の参照の返戻
	return "" if decoded == match[0] else decoded

def strip_leading_separators(text: str, references: str = "", is_closer: Callable[[int], bool]|None = None) -> str:
	"""論理行の本文頭の区切子と空白の最長の列を除いた本文を返す（整形仕様 8.3.2）
	半角の `.` は，点列（文字参照を含めない）の直後の字（形式が読む文字参照は表す字）が空白（スペース・タブ・全角スペース）・行末・閉じの物と，点列の中で右に全角の句点が在る物だけを列に含める
	閉じは対応した閉記号と保持範囲を終える字だけとする（整形仕様 8.3.3）
	文字参照は列に含めず，列は参照の前で終わる
	論理行の文字数 L に対して O(L)
	引数：
		text: 文区切の後の論理行
		references: 形式が読む文字参照の種類（`reference_reading` の値，空なら字の儘読む）
		is_closer: 論理行の位置が閉じかの判定（省略時は論理行の中だけで対応を決める）
	戻値：
		行頭の区切子の列を除いた論理行
	"""
	# 閉じの判定の既定値
	if is_closer is None:
		closes: set[int] = comment_pairs(text)[1]
		is_closer = lambda at: at in closes
	# 区切子の列の走査
	pos: int = 0
	end: int = 0
	while pos < len(text):
		if text[pos] in " \t\u3000":
			pos += 1
			continue
		if text[pos] == ".":
			# 点列の終わりと，点列の最後の全角の句点の終わり
			dots: int = pos
			limit: int = pos
			while dots < len(text) and text[dots] in ".．。":
				dots += 1
				limit = limit if text[dots - 1] == "." else dots
			if dots == len(text) or (read_reference(text, dots, references) or text[dots]) in (" ", "\t", "\u3000") or is_closer(dots):
				limit = dots
			if limit == pos:
				break
			pos = end = limit
			continue
		if text[pos] not in LEADING_SEPARATORS:
			break
		pos += 1
		end = pos
	# 区切子の列と其の後ろの空白を除いた論理行の返戻
	return text[pos:] if end else text

def tag_body_start(body: str, pos: int, protected: bytearray, param_sigil: str) -> int:
	"""ドキュメントの論理行がタグで始まる時に，タグの見出（仮引数のタグは仮引数名迄）の後の項目の本文の頭を返す（整形仕様 8.3.2，8.4）
	読む字数 M に対して O(M)
	引数：
		body: ドキュメントの本文
		pos: 論理行の空白の後の位置
		protected: 本文の字毎の保持範囲か
		param_sigil: 仮引数名を始める記号（裸の型を前置するドキュメント形式だけ，其の他は空）
	戻値：
		項目の本文の頭の位置（タグで始まらなければ元の位置）
	"""
	# タグの判定
	if (
		body[pos:pos + 1] not in ("@", "\\") or not body[pos + 1:pos + 2].isascii() or not body[pos + 1:pos + 2].isalpha() or
		protected[pos]
	):
		# タグで始まらない論理行の返戻
		return pos
	end: int = pos + 1
	while end < len(body) and (body[end].isascii() and body[end].isalnum() or body[end] in "_-"):
		end += 1
	is_param: bool = body[pos + 1:end] in ("param", "arg", "argument")
	pos = end
	if is_param:
		# 入出力の指定と型の括弧の後の仮引数名の読飛し
		for opener, closer in ("[", "]"), ("{", "}"):
			while pos < len(body) and body[pos] in " \t":
				pos += 1
			if body[pos:pos + 1] == opener and (close := body.find(closer, pos)) > -1 and "\n" not in body[pos:close]:
				pos = close + 1
		while pos < len(body) and body[pos] in " \t":
			pos += 1
		# 仮引数名を始める記号の前の裸の型の読飛し
		if param_sigil and (sigil := re.compile(r"\S+[ \t]+(?:&|\.\.\.)?" + re.escape(param_sigil)).match(body, pos)):
			pos = sigil.end() - len(param_sigil)
		while pos < len(body) and not body[pos].isspace():
			pos += 1
	while pos < len(body) and body[pos] in " \t" and not protected[pos]:
		pos += 1
	# 項目の本文の頭の返戻
	return pos

def logical_line_rows(
	body: str,
	is_document: bool = False,
	param_sigil: str = "",
	reads_tags: bool|None = None,
	references: str = ""
) -> list[tuple[str, int]]:
	"""囲みを保持し，句点を除いたコメント本文の論理行と，其の論理行が始まる本文の物理行を返す
	囲みの対応を先に確定し，句点は後ろから１度だけ読み，除去後の隣接を次の判定へ渡す（整形仕様 8.3）
	除いた句点の位置へ置く空白と空白整理で保つ空白は離す２字の条文から決め，全角文字同士の間と括弧の内側の余白を除く
	論理行は物理行を跨がない為，物理行の番号で元の記録へ対応付けれる
	本文の文字数 B に対して O(B)
	引数：
		body: コメントの本文
		is_document: ドキュメントの本文か（タグの見出の後を項目の本文の頭とする）
		param_sigil: 仮引数名を始める記号（裸の型を前置するドキュメント形式だけ，其の他は空）
		reads_tags: タグを読むか（省略時は `is_document` で，通常コメントは読まない）
		references: 形式が読む文字参照の種類（`reference_reading` の値，空なら字の儘読む）
	戻値：
		元の順の論理行と，其の物理行（０から）の組の一覧
	"""
	# 文区切・句点除去・空白整理で共有する囲みの読取
	inside: bytearray
	protected: bytearray
	inside, protected = comment_enclosures(body)
	# 保持範囲の外の入力の論理行は，行頭の区切子の除去の後の形で読む（本文が空に為る行は其の儘，整形仕様 8.3.2）
	lines: list[str] = body.split("\n")
	line_start: int = 0
	input_closes: set[int] = comment_pairs(body)[1]
	is_kept_from: Callable[[int], Callable[[int], bool]] = (
		lambda start: lambda at: start + at in input_closes or
		bool(protected[start + at]) and body[start + at] == "`" and (start + at + 1 == len(body) or not protected[start + at + 1])
	)
	for idx, line in enumerate(lines):
		head: int = len(line) - len(line.lstrip(" \t"))
		start: int = line_start + head
		if head < len(line) and not protected[start] and (stripped := strip_leading_separators(line[head:], "", is_kept_from(start))):
			lines[idx] = line[:head] + stripped
			# タグの行は，見出の後の項目の本文の頭でも同じ区切子を除く
			end: int = line_start + len(line)
			start = end - len(stripped)
			first: int = tag_body_start(body, start, protected, param_sigil) if is_document else start
			if (
				start < first < end and not protected[first] and (rest := strip_leading_separators(body[first:end], "", is_kept_from(first)))
			):
				lines[idx] = line[:head] + body[start:first] + rest
		line_start += len(line) + 1
	if (settled := "\n".join(lines)) != body:
		body = settled
		inside, protected = comment_enclosures(body)
	def enumeration_dot(pos: int) -> int:
		"""入力の論理行の本文頭の数字列又は英大文字１字に続く列挙番号の点の位置を返す
		ドキュメントのタグで始まる時は，タグの見出（仮引数のタグは仮引数名迄）の後を項目の本文の頭とする（整形仕様 8.3, 8.4）
		読む字数 M に対して O(M)
		引数：
			pos: 入力の論理行の始まり
		戻値：
			列挙番号の点の位置（無ければ -1）
		"""
		while pos < len(body) and body[pos] in " \t" and not protected[pos]:
			pos += 1
		if is_document:
			pos = tag_body_start(body, pos, protected, param_sigil)
		kind: str = comment_alnum_kind(body[pos:pos + 1])
		if kind == "N":
			# 半角・全角の境は語の境で（整形仕様 8.3.2），其れを跨ぐ数字の並びは１つの番号としない
			is_half: bool = body[pos].isascii()
			while pos < len(body) and comment_alnum_kind(body[pos]) == "N" and body[pos].isascii() == is_half:
				pos = char_end(body, pos)
		elif re.compile(r"[A-ZＡ-Ｚ]").match(body, pos):
			pos = char_end(body, pos)
		# 列挙番号の点の位置の返戻
		return pos if kind and body[pos:pos + 1] == "." else -1
	# 入力の論理行の本文頭の列挙番号の点は句点として除かない（文区切で論理行の頭に出た番号の点は句点とする，整形仕様 8.3.4）
	kept_dots: set[int] = {pos for match in re.finditer(r"(?m)^[ \t]*", body) if (pos := enumeration_dot(match.start())) > -1}
	# 閉じ：対応した括弧・クォートの閉記号と，保持したコード片の終わりの字（整形仕様 8.3，対応の無い閉記号と `users'` の `'` は閉じでない）
	opens: set[int]
	closes: set[int]
	opens, closes = comment_pairs(body)
	# 括弧類としない対応の無い半角の括弧（半角の括弧の内側は対応する閉括弧迄とする，整形仕様 8.3.3）
	is_plain_at: Callable[[int], bool] = (
		lambda pos: body[pos] in "()[]{}" and not protected[pos] and pos not in opens and pos not in closes
	)
	is_closer_at: Callable[[int], bool] = (
		lambda pos: pos in closes or
		bool(protected[pos]) and (char_end(body, pos) == len(body) or not protected[char_end(body, pos)]) and body[pos] == "`"
	)
	# タグの字は文末の記号として読まず，境界の前では本文の字に数えず，閉タグと自己閉タグの `>` だけを本文の字とする（整形仕様 8.3 の文区切）
	# タグは保持範囲の外の `<` 又は `</` と ASCII の名前で始まり，名前の後に空白・`/`・`>`・行末が続き，同じ行の中の引用の外の `>` で閉じる物だけとする
	# 通常コメントの ASCII の `<`，`>` は括弧類でもタグでもない為，タグはドキュメントの本文でだけ読む（整形仕様 8.3.3，8.3.4）
	reads_markup: bool = is_document if reads_tags is None else reads_tags
	# `\` の後ろへ隣り合うと記法のエスケープに為る字（整形仕様 8.3.2 の離す２字）
	escapes: str = MARKDOWN_ESCAPES if references == "markdown" else ""
	tag_chars: set[int] = set()
	pos = 0 if reads_markup else len(body)
	while pos < len(body):
		line_end: int = body.find("\n", pos)
		line_end = len(body) if line_end < 0 else line_end
		if body[pos] == "<" and pos + 1 < line_end and (not protected[pos] or body[pos + 1] == "/"):
			start: int = pos + (2 if body[pos + 1] == "/" else 1)
			end: int = start
			if start < line_end and (body[start].isascii() and body[start].isalpha() or body[start] == "_"):
				while end < line_end and (body[end].isascii() and body[end].isalnum() or body[end] in "_:-"):
					end += 1
				if end == line_end or body[end] in " \t\n\v\f\r/>":
					# 引用の外の閉じの `>` の位置（閉じなければ負，記法の変換で行毎の記録に分かれる本文として同じ行の中だけで探す）
					close: int = -1
					quote: str = ""
					for at in range(end, line_end):
						if quote:
							quote = "" if body[at] == quote else quote
						elif body[at] in "\"'":
							quote = body[at]
						elif body[at] in "<>":
							close = at if body[at] == ">" else -1
							break
					if close > -1:
						# 閉タグと自己閉タグは其れだけでも本文を持つ論理行に為る（整形仕様 8.3.4）
						tag_chars.update(range(pos, close if body[pos + 1] == "/" or body[close - 1] == "/" else close + 1))
						pos = close + 1
						continue
		pos += 1
	# 文字参照を表す字で読んだ本文（参照の綴りの各位置を表す字とする，整形仕様 8.3.2）
	read: list[str] = list(body)
	for match in re.finditer("&", body if references else ""):
		start: int = match.start()
		if not protected[start] and (char := read_reference(body, start, references)):
			close: int = body.index(";", start) + 1
			read[start:close] = [char[0]] * (close - start)
	# 同じ論理行で対応した括弧・クォートの間が区切子の字と空白だけの時の其の字（記号の名指し，句点・区切子としない，整形仕様 8.3.2）
	named: set[int] = set()
	stack: list[int] = []
	for pos in range(len(body)):
		if pos in closes and stack:
			opener: int = stack.pop()
			inner: str = "".join(read[opener + 1:pos])
			if "\n" not in inner and inner.strip(" \t　") and all(char in LEADING_SEPARATORS + " \t　" for char in inner):
				named.update(at for at in range(opener + 1, pos) if read[at] in LEADING_SEPARATORS)
		elif pos in opens:
			stack.append(pos)
	# 文末記号・句点を表す文字参照の始まり毎の終わりと表す字（参照の字は除かず変えず，参照の句点は句点とせず点列と連なりに含めない，整形仕様 8.3.2）
	referred: dict[int, tuple[int, str]] = {
		pos: (body.index(";", pos) + 1, char) for pos, mark in enumerate(body) if references and mark == "&" and not protected[pos] and
		(char := read_reference(body, pos, references)) in tuple(".。．!?！？")
	}
	referred_chars: set[int] = {at for pos, (end, _) in referred.items() for at in range(pos, end)}
	# 点列は後ろから１度処理し，右側の句点除去・文区切を反映した直後の文字又は行末で半角の記号を判定する
	# 全角の記号と，全角の記号に連なる半角の疑問符・感嘆符は常に，半角の記号は後ろに空白・行末又は閉じが続く場合に文末記号・句点とし，連続する文末記号は１つの境界とする
	marks: list[tuple[int, int]] = []
	for pos, char in enumerate(body):
		if (
			(char in ".。．!?！？" or pos in referred and referred[pos][1] in "!?！？") and not protected[pos] and pos not in tag_chars and
			pos not in named
		):
			marks.append((pos, referred[pos][0] if pos in referred else char_end(body, pos)))
	# 文字参照を表す字で読む本文の字の取得
	read_char: Callable[[int], str] = lambda pos: referred[pos][1] if pos in referred else body[pos]
	# 連続した文末の記号（間に字を挟まない記号の並び）が全角の記号を含むか（連続した区切子は１つの区切子）
	has_wide_run: list[bool] = [False] * len(marks)
	first: int = 0
	while first < len(marks):
		last: int = first
		while last + 1 < len(marks) and marks[last + 1][0] == marks[last][1]:
			last += 1
		has_wide_run[first:last + 1] = [any(read_char(pos) in "。．！？" for pos, _ in marks[first:last + 1])] * (last - first + 1)
		first = last + 1
	ending_marks: set[int] = set()
	removed: set[int] = set()
	boundaries: bytearray = bytearray(len(body))
	right_pos: int = len(body)
	right_next: int = len(body)
	has_right_break: bool = False
	has_right_end: bool = False
	for (pos, end), is_wide_run in zip(reversed(marks), reversed(has_wide_run)):
		is_adjacent: bool = end == right_pos
		following: int = right_next if is_adjacent else end
		is_kept: bool = read_char(pos) in "!?！？"
		is_end: bool = pos not in kept_dots and (
			is_wide_run and read_char(pos) != "." or is_adjacent and (has_right_break or has_right_end and is_kept) or
			following == len(body) or body[following].isspace() or is_closer_at(following)
		)
		is_period: bool = is_end and not is_kept
		if is_end:
			ending_marks.update(range(pos, end))
			boundaries[pos] = not inside[pos]
		if is_period:
			removed.update(range(pos, end))
		right_next = following if is_period else pos
		has_right_break = is_period and (is_adjacent and has_right_break or not inside[pos])
		has_right_end = is_end
		right_pos = pos
	# 疑問符・感嘆符を含む区切子の連なりは，区切子か・文字種・文境界を連なり毎に１度だけ決め，変換後の連なりから文末かを決める（整形仕様 8.3.4）
	def is_separator_char(pos: int) -> bool:
		"""保持範囲の外の読点・区切子の字か調べる
		O(1)
		引数：
			pos: 調べる位置
		戻値：
			疑問符・感嘆符・コロン・セミコロン・読点の字なら真
		"""
		# 区切子の字かの返戻
		return (
			-1 < pos < len(body) and not protected[pos] and pos not in tag_chars and pos not in named and pos not in referred_chars and
			body[pos] in ",，、:：;；?？!！"
		)
	def is_wide_char(char: str) -> bool:
		"""製品の全角の字（ASCII・表音文字・空白でない字）か調べる
		O(1)
		引数：
			char: 調べる字
		戻値：
			全角の字なら真
		"""
		# 全角の字かの返戻
		return (
			ord(char) > 0XA0 and not char.isspace() and
			not (unicodedata.category(char).startswith("L") and unicodedata.east_asian_width(char) not in ("W", "F"))
		)
	def is_wide_before(start: int) -> bool:
		"""連なりの前の一区切（前の区切子・文境界の句点・行頭・対応の無い開括弧の内側から）が全角の字を含むか調べる
		閉じた括弧の中の区切子は外側の一区切を区切らない
		一区切の文字数 S に対して O(S)
		引数：
			start: 連なりの始まり
		戻値：
			全角の字を含めば真
		"""
		# 一区切の遡及
		depth: int = 0
		is_adjacent_mark: bool = True
		pos: int = start
		while pos:
			pos -= 1
			char: str = body[pos]
			if char == "\n":
				break
			if protected[pos]:
				is_adjacent_mark = False
				continue
			# 連なりに接する句点は除かれ，連なりは其の前の文の終わりに残る
			if is_adjacent_mark and char in ".。．":
				continue
			is_adjacent_mark = False
			if not depth and (is_separator_char(pos) or pos in removed):
				break
			if char in SENTENCE_BRACKETS.values() and SENTENCE_BRACKETS.get(char) != char:
				depth += 1
			elif char in SENTENCE_BRACKETS:
				if not depth:
					break
				depth -= 1
			if is_wide_char(char):
				# 全角の一区切の返戻
				return True
		# 全角の字の無い一区切の返戻
		return False
	# 連なり毎の文境界の決定
	mark_set: set[int] = {pos for pos, _ in marks}
	run_tails: set[int] = set()
	for pos, end in marks:
		if read_char(pos) not in "?!？！":
			continue
		# 区切子が隙間無く又は空白（スペース・タブ・全角スペース）を挟んで続く最長の列を１つの連なりとする（整形仕様 8.3.2）
		start: int = pos
		while True:
			before: int = start - 1
			while before > -1 and body[before] in " \t\u3000" and not protected[before]:
				before -= 1
			if not is_separator_char(before) and before not in removed:
				break
			start = before
		run_end: int = end
		while True:
			after: int = run_end
			while after < len(body) and body[after] in " \t\u3000" and not protected[after]:
				after += 1
			if not is_separator_char(after) and after not in removed:
				break
			run_end = char_end(body, after)
		run: str = "".join(
			read_char(at) for at in range(start, run_end) if at in referred or at not in referred_chars and body[at] not in " \t\u3000"
		)
		follow: str = body[run_end] if run_end < len(body) else ""
		# 句点と全角の字を含まず前の一区切も半角の字だけで後ろに語の字が続く連なりは区切子でない（整形仕様 8.3.2）
		is_wide: bool = is_wide_before(start)
		if (follow.isascii() and follow.isalnum() or follow == "_") and all(char in ",:;?!" for char in run) and not is_wide:
			# 区切子としない連なりの字には文境界を置かない
			ending_marks.difference_update(range(pos, end))
			boundaries[pos] = 0
			continue
		ending_marks.update(range(pos, next((at for at in range(end, run_end) if at in mark_set), run_end)))
		# 連なりの文末記号・句点でない区切子（文境界の後ろの区間を文末記号・句点と空白だけにしない字）
		run_tails.update(at for at in range(start, run_end) if body[at] not in ".。．!?！？ \t　" and at not in referred_chars)
		# 区切子とした連なりの後ろは，後ろの字に依らず文境界とし，連なりの区切子を境界の前の区間に数える（整形仕様 8.3.4）
		boundaries[pos] = 0
		boundaries[run_end - 1] = not inside[pos]
	def makes_markup(start: int, end: int) -> bool:
		"""間の字を除くと，ドキュメントの本文の HTML の宣言・コメント・処理命令・CDATA の範囲が前後の字を跨いで出来るかを返す（整形仕様 8.3.2 の離す２字）
		論理行の文字数 L に対して O(L)
		引数：
			start: 除く字の始まり
			end: 除く字の終わり
		戻値：
			範囲が出来るなら真
		"""
		# 除いた後の論理行の組立
		head: int = body.rfind("\n", 0, start) + 1
		tail: int = body.find("\n", end)
		joined: str = body[head:start] + body[end:tail if tail > -1 else len(body)]
		# 前後の字を跨ぐ範囲の有無の返戻
		return reads_markup and any(match.start() < start - head < match.end() for match in RAW_MARKUP.finditer(joined))
	parts: list[str] = list(body)
	# 隙間無く又は空白を挟んで続く除く句点を纏めて１つとし，論理行を分けない物の位置へ，前後の字から空白を置く（整形仕様 8.3.2）
	group: int = -1
	for pos in sorted(removed):
		parts[pos] = ""
		group = pos if group < 0 else group
		end: int = pos + 1
		while end < len(body) and is_body_space(body[end]) and body[end] != "\n" and not protected[end]:
			end += 1
		if not boundaries[pos]:
			if end in removed:
				continue
			# 前後の字は参照の表す字で読み，後の空白整理が整えない参照の隣には，空白整理が除く種類の空白を置かない
			if group and end == pos + 1 < len(body) and not read[group - 1].isspace() and not read[end].isspace() and (
				stays_apart(read, group, read, end, False) or stays_apart(body, group, body, end, False, escapes) or makes_markup(group, end) or
				(bool(protected[group - 1]) or read[group - 1] not in LEADING_SEPARATORS) and
				(bool(protected[end]) or read[end] not in LEADING_SEPARATORS) and group - 1 not in opens and end not in closes and
				not ((read[group - 1] != body[group - 1] or read[end] != body[end]) and is_comment_space_removable(read[group - 1], read[end]))
			):
				parts[pos] = " "
		group = -1
	# 連続する文末記号を同じ行へ残し，記号だけの追加行は作らない
	found: list[tuple[str, int]] = []
	line: list[str] = []
	# 組立中の論理行の各片が閉じか
	line_closers: list[bool] = []
	def finish_line() -> str:
		"""組立中の論理行の頭の区切子を除いた本文を返す（整形仕様 8.3.2）
		論理行の文字数 L に対して O(L)
		戻値：
			頭の区切子の列を除いた論理行
		"""
		# 閉じの位置の集計
		joined: str = "".join(line)
		closer_offsets: set[int] = set()
		offset: int = 0
		for piece, is_closer in zip(line, line_closers):
			if is_closer:
				closer_offsets.add(offset)
			offset += len(piece)
		lead: int = len(joined) - len(joined.lstrip())
		# 頭の区切子を除いた論理行の返戻
		return strip_leading_separators(joined.strip(), references, lambda at: at + lead in closer_offsets)
	# 処理中の物理行と，組立中の論理行が始まった物理行
	row: int = 0
	line_row: int = 0
	has_text: bool = False
	should_separate: bool = False
	has_space: bool = False
	is_after_open: bool = False
	is_last_plain: bool = False
	is_last_protected: bool = False
	def is_body_part(pos: int, is_before: bool) -> bool:
		"""文末の記号の外の字（保持範囲の字を含む）か調べる
		O(1)
		引数：
			pos: 調べる位置
			is_before: 境界の前の字か
		戻値：
			空白・改行・文末の記号と，境界の前のタグの字（閉タグと自己閉タグの `>` を除く）でない字なら真
		"""
		# 本文の字（文末記号・句点としない記号の字を含む，整形仕様 8.3.2）かの返戻
		return (
			bool(parts[pos]) and not parts[pos].isspace() and not (is_before and pos in tag_chars) and
			(bool(protected[pos]) or parts[pos] not in ".。．!?！？" and pos not in referred_chars or pos not in ending_marks)
		)
	def has_run_tail(pos: int) -> bool:
		"""文境界の後ろの文末記号・句点の並びが，文末記号・句点でない連なりの字へ続くか調べる（整形仕様 8.3.2 の文末記号・句点と空白だけの区間）
		調べる範囲の文字数 M に対して O(M)
		引数：
			pos: 文末記号の位置
		戻値：
			連なりの区切子へ続けば真
		"""
		# 記号の並びの読飛し
		while pos < len(parts) and parts[pos] != "\n":
			if pos in run_tails:
				# 連なりの区切子へ続く事の返戻
				return True
			if parts[pos] and not parts[pos].isspace() and pos not in ending_marks:
				# 本文の字へ続く事の返戻
				return False
			pos += 1
		# 行末迄文末記号・句点と空白だけである事の返戻
		return False
	def symbols_end(pos: int) -> int:
		"""本文の字を含まない範囲が次の文境界又は行末迄続く場合に，其の範囲の終わりを返す
		調べる範囲の文字数 M に対して O(M)
		引数：
			pos: 調べ始める位置
		戻値：
			本文の字が在れば -1，無ければ調べた範囲の終わり
		"""
		# 本文でない字の読飛し
		while pos < len(parts) and parts[pos] != "\n":
			if is_body_part(pos, False):
				# 本文の字が在る事の返戻
				return -1
			if boundaries[pos]:
				break
			pos += 1
		# 記号だけの範囲の終わりの返戻
		return pos
	symbols_until: int = 0 # 本文の字が無いと分かった範囲の終わり（各位置を１度だけ調べる）
	for pos, part in enumerate(parts):
		# 文境界の後は，空白だけを挟んで続く文末記号・句点を除き，閉じを含めて次の論理行の先頭とする（整形仕様 8.3）
		# 次の境界又は行末迄に本文の字が無ければ，記号だけの論理行を作らない為に其の境界を置かない
		is_break: bool = (
			should_separate and bool(part) and not part.isspace() and
			(pos not in ending_marks or (part in ".。．!?！？" or pos in referred) and has_run_tail(pos))
		)
		if is_break and pos >= symbols_until:
			symbols_until = max(symbols_end(pos), pos)
		is_break = is_break and pos >= symbols_until
		if part == "\n" or is_break:
			if text := finish_line():
				found.append((text, line_row))
			row += part == "\n"
			line_row = row
			line.clear()
			line_closers.clear()
			has_text = False
			should_separate = False
			has_space = False
			is_after_open = False
			is_last_plain = False
			is_last_protected = False
		# コードの隣と離す２字の間のスペースを残し，全角文字同士の間と括弧の内側等の余白を除く（タブと全角スペース以外の Zs は整えず本文の字として残す，整形仕様 8.3）
		if part and part != "\n":
			if is_body_space(part) and not protected[pos]:
				has_space = True
			else:
				is_plain: bool = is_plain_at(pos)
				# 半角のクォートは括弧類でなく，保持したコード片の字は半角の字として読む（整形仕様 8.3.2，8.3.3）
				if has_space and line and (
					stays_apart(line, len(line), parts, pos, True, escapes) or
					not is_after_open and not (pos in closes and part not in "\"'") and not is_comment_space_removable(
						"x" if is_last_protected else char_base(line, len(line)),
						"x" if protected[pos] else part,
						is_last_plain,
						is_plain
					)
				):
					line.append(" ")
					line_closers.append(False)
				has_space = False
				line.append(part)
				line_closers.append(is_closer_at(pos))
				is_last_protected = bool(protected[pos])
				is_after_open = pos in opens and part not in "\"'"
				is_last_plain = is_plain
			# 文末の記号の外の字が在れば本文とする（記号だけの論理行を作らない）
			if is_body_part(pos, True):
				has_text = True
		if boundaries[pos] and has_text:
			should_separate = True
	if text := finish_line():
		found.append((text, line_row))
	# 非空の論理行と物理行の返戻
	return found

def logical_lines(body: str, is_document: bool = False, reads_tags: bool|None = None, references: str = "") -> list[str]:
	"""囲みを保持し，句点を除いたコメント本文の論理行を返す
	本文の文字数 B に対して O(B)
	引数：
		body: コメントの本文
		is_document: ドキュメントの本文か（タグの見出の後を項目の本文の頭とする）
		reads_tags: タグを読むか（省略時は `is_document` で，通常コメントは読まない）
		references: 形式が読む文字参照の種類（`reference_reading` の値，空なら字の儘読む）
	戻値：
		元の順の論理行の一覧
	"""
	# 論理行のテキストの返戻
	return [text for text, _ in logical_line_rows(body, is_document, "", reads_tags, references)]

def separator_key(char: str) -> str:
	"""照合キーの字を返す（区切子は文字種を一区切で選び直すので，疑問符・感嘆符・コロン・セミコロンは互換分解の半角の字とする）
	O(1)
	引数：
		char: 本文の字
	戻値：
		照合キーの字
	"""
	# 互換分解の字の取得
	folded: str = unicodedata.normalize("NFKC", char)
	# 区切子の半角の字か，其の儘の字の返戻
	return folded if folded in (":", ";", "?", "!") else char

@lru_cache(maxsize=4096) # 各行幅の照合が共有する入力側の記録
def sentence_key_rows(body: str, lang: str = "") -> tuple[tuple[str, int], ...]:
	"""論理行毎に空白とコメントの記号を除いた照合キーと，其の論理行が始まる本文の物理行を返す
	物理行はドキュメントでない本文で元の記録へ対応付ける為に使う（ドキュメントはタグの分離で行が変わり得る）
	本文の文字数 B に対して O(B)
	引数：
		body: コメントの本文
		lang: ドキュメント形式を決める言語
	戻値：
		重複した出現も保持したキーと物理行の組の並び
	"""
	# 記法の装飾と同期で補う空のタグを本文と取り違えない識別
	is_document: bool = bool(document_opening(body))
	body = comment_body(body, lang)
	if is_document:
		# 同義タグと項目の記法だけを揃え，説明・型・名前・コード例は保持する
		lines: list[str] = body.split("\n")
		_, protected = comment_enclosures(body)
		offset: int = 0
		is_in_parameters: bool = False
		for idx, line in enumerate(lines):
			first: int = offset + len(line) - len(line.lstrip())
			is_protected: bool = first < offset + len(line) and bool(protected[first])
			offset += len(line) + 1
			if is_protected:
				continue
			if lang in ("javascript", "javascriptreact", "typescript", "typescriptreact"):
				lines[idx] = re.sub(
					r"^(\s*)@(arg|argument|returns)\b",
					lambda match: match[1] + ("@return" if match[2] == "returns" else "@param"),
					line
				)
			elif lang == "swift":
				if re.fullmatch(r"\s*-\s*Parameters:\s*", line):
					is_in_parameters = True
					lines[idx] = ""
				elif is_in_parameters:
					if re.match(r"\s*-\s+[^:]+:", line) and not re.match(r"\s*-\s+Parameter\s", line):
						lines[idx] = re.sub(r"^(\s*-\s+)", r"\1Parameter ", line)
					elif line.strip() and not line[:1].isspace():
						is_in_parameters = False
		body = "\n".join(lines)
		# バッククォートのコード例を保持し，其の外のタグと空の骨格だけを分離する
		protected: bytearray
		_, protected = comment_enclosures(body)
		code: memoryview = memoryview(protected)
		# タグを改行へ置き換え，置き換えた後の各物理行が始まる元の物理行を記録する
		pieces: list[str] = []
		origins: list[int] = [0]
		origin: int = 0
		last: int = 0
		for match in DOCUMENT_MARKUP.finditer(body):
			if code[match.start()]:
				continue
			kept: str = body[last:match.start()]
			pieces.append(kept)
			for _ in range(kept.count("\n")):
				origin += 1
				origins.append(origin)
			pieces.append("\n")
			origin += match.group().count("\n")
			origins.append(origin)
			last = match.end()
		pieces.append(body[last:])
		origins.extend(origin + count for count in range(1, body.count("\n", last) + 1))
		body = "".join(pieces)
	# ドキュメントでない本文の各物理行は其の儘の物理行とする
	if not is_document:
		origins = list(range(body.count("\n") + 1))
	if STACKED_MEMBER[lang].search(body):
		# 積んだ `//!<` の `<` は記号の字である為，`!` を区切子と読む前に除く（囲みの中の綴りは本文の字とする）
		inside: bytearray
		inside, protected = comment_enclosures(body)
		body = STACKED_MEMBER[lang].sub(
			lambda match: match.group() if inside[match.start()] or protected[match.start()] else "//!",
			body
		)
	# フェンス内でも物理行毎の出現を保持する照合キーの返戻
	rows: list[tuple[str, int]] = [
		(part, origins[row]) for part, row in
		logical_line_rows(body, is_document, "$" if lang == "php" else "", references=reference_reading(lang) if is_document else "")
	]
	_, protected = comment_enclosures("\n".join(part for part, _ in rows))
	found: list[tuple[str, int]] = []
	pos: int = 0
	for part, row in rows:
		head: int = marks.end() if part and not protected[pos] and (marks := STACKED[lang][0].match(part)) else 0
		tail: int = (
			marks.start() if part and not protected[pos + len(part) - 1] and (marks := STACKED[lang][1].search(part, head)) else len(part)
		)
		if key := "".join(
			char if protected[pos + idx] else separator_key(char) for idx, char in enumerate(part) if head <= idx < tail and
			(protected[pos + idx] or not (char.isspace() or char in "、，,"))
		):
			found.append((key, row))
		pos += len(part) + 1
	# 論理行毎のキーと物理行の返戻
	return tuple(found)

def sentence_keys(body: str, lang: str = "") -> list[str]:
	"""論理行毎に空白とコメントの記号を除いた照合キーを返す
	本文の文字数 B に対して O(B)
	引数：
		body: コメントの本文
		lang: ドキュメント形式を決める言語
	戻値：
		重複した出現も保持したキーの並び
	"""
	# 照合キーの返戻
	return [key for key, _ in sentence_key_rows(body, lang)]

def unstacked_text(token: Token, is_merged: bool = False) -> str|None:
	"""行形式の行末コメントの，積んだ記号（括弧・クォートの外の空白の後の `// ` 等）を論理行の区切（改行）へ置き換えたテキストを返す（整形仕様 8.3, 8.5.5）
	テキストの文字数 B に対して O(B)
	引数：
		token: コメントのトークン
		is_merged: ドキュメントの説明へ統合する独立コメントとして読むか
	戻値：
		積んだ記号を改行へ置き換えたテキスト（独立コメント・囲みの記法・ドキュメント・積んだ記号の無い記録は `None`）
	"""
	text: str = token.text
	marker: str = "// " if text.startswith("//") else "# " if text.startswith("#") else ""
	if token.is_standalone and not is_merged or not marker or document_opening(text) or marker not in text[1:]:
		# 積む記号を読まない記録の返戻
		return None
	parts: list[str] = []
	last: int = 0
	for start, end, _, _ in stacked_marks(text, re.escape(marker.rstrip())):
		if start and text[start - 1] != "\n":
			parts.append(text[last:start])
			parts.append("\n")
			last = end
	parts.append(text[last:])
	# 積んだ論理行を改行で分けたテキストの返戻
	return "".join(parts)

def merged_comment_lines(tokens: list[Token], lang: str) -> set[int]:
	"""同期が前のドキュメントの説明へ統合する通常コメントの始まる行を，照合と同じ所属の読みで返す（整形仕様 8.4）
	原文量 B・構文解析費用 P・ドキュメントの照会費用 D に対し O(B+P+D)
	引数：
		tokens: 領域のトークン
		lang: 構文解析と言語の記法の指定
	戻値：
		統合する通常コメントの始まる行（０から）
	"""
	if lang not in LANGS:
		# 構文を読めない言語の空の結果の返戻
		return set()
	parts: list[str] = []
	line: int = 0
	for token in tokens:
		parts.append("\n" * max(0, token.line - line) + token.separator + token.src_text)
		line = token.line + token.src_text.count("\n")
	source: str = "".join(parts)
	roots: list[Node] = parse_dump(dump_ast(source, LANGS[lang][1]), source)
	index: DocIndex = DocIndex(lang, roots)
	doc_records(lang, roots, index=index)
	# 統合する通常コメントの始まる行の返戻
	return {source.count("\n", 0, comment.start) for comment in index.merged_plain_comments}

def token_sentence_keys(tokens: list[Token], lang: str) -> list[list[str]]:
	"""行形式のドキュメントを跨ぐ XML タグを分離し，トークン毎の本文キーを返す
	引用属性の読取だけを継続行と共有し，タグの外の本文は元の記録毎に照合する
	トークン数 N・本文の総文字数 B，同期が統合する通常コメントの判定に要る構文解析の費用 P に対して O(N+B+P)
	引数：
		tokens: 領域のトークンの並び
		lang: ドキュメント形式を決める言語
	戻値：
		トークンと同じ長さのキーの並び
	"""
	# トークン毎の文の記録の準備
	found: list[list[str]] = [[] for _ in tokens]
	# 同期が統合する通常コメントの行（必要に為った時に１度だけ読む）
	merged_lines: set[int]|None = None
	idx: int = 0
	while idx < len(tokens):
		token: Token = tokens[idx]
		if not token.is_comment:
			idx += 1
			continue
		end: int = idx + 1
		# コードを挟まずに続くコメント（間の空行を含めて続く独立行のコメントと，同じ行に並ぶ行末・文中のコメント）は記法に依らず１つの単位とし，括弧・クォートの対応を本文全体で行を跨いで決める（整形仕様 8.3）
		# 行末のコメントと次の行の独立行のコメントはアンカーが異なる為に纏めない
		if not document_opening(token.text):
			while (
				end < len(tokens) and tokens[end].is_comment and not document_opening(tokens[end].text) and
				(tokens[end].is_standalone and tokens[end - 1].is_standalone or tokens[end].logical_line == tokens[end - 1].logical_end_line)
			):
				end += 1
			if end > idx + 1:
				# 各物理行の論理行の照合キーを，本文全体の読みから其の物理行を含む記録へ割り当てる
				bodies: list[str] = [
					comment_body(part.text if (unstacked := unstacked_text(part)) is None else unstacked, lang) for part in tokens[idx:end]
				]
				owners: list[int] = [idx + offset for offset, body in enumerate(bodies) for _ in range(body.count("\n") + 1)]
				opening: str = OPENERS[lang][0]
				for key, row in sentence_key_rows(f"{'//' if opening in BLOCKS else opening} " + "\n".join(bodies), lang):
					found[owners[row]].append(key)
				idx = end
				continue
		if token.is_standalone and token.text.startswith(("//!", "///")):
			while (
				end < len(tokens) and tokens[end].is_standalone and tokens[end].text.startswith(token.text[:3]) and
				tokens[end].logical_line == tokens[end - 1].logical_end_line + 1
			):
				end += 1
			# 後に続く独立行の通常コメントの内，同期が説明へ統合する物は同期の後の種別で同じ単位とする（整形仕様 8.3，8.4）
			while (
				end < len(tokens) and tokens[end].is_comment and tokens[end].is_standalone and tokens[end].text.startswith("//") and
				not document_opening(tokens[end].text) and tokens[end].logical_line == tokens[end - 1].logical_end_line + 1
			):
				if merged_lines is None:
					merged_lines = merged_comment_lines(tokens, lang)
				if tokens[end].line not in merged_lines:
					break
				end += 1
		if end == idx + 1:
			found[idx] = sentence_keys(token.text if (unstacked := unstacked_text(token)) is None else unstacked, lang)
		elif not any("<" in part.text for part in tokens[idx:end]):
			# 行形式のドキュメントの続く行も１つのグループとし，本文全体の読みのキーを其の物理行の記録へ割り当てる（整形仕様 8.3）
			bodies = [comment_body(part.text, lang) for part in tokens[idx:end]]
			owners = [idx + offset for offset, body in enumerate(bodies) for _ in range(body.count("\n") + 1)]
			for key, row in sentence_key_rows(token.text[:3] + "\n".join(bodies), lang):
				found[owners[row]].append(key)
		else:
			parts: list[str] = [comment_body(part.text, lang) for part in tokens[idx:end]]
			body: str = "\n".join(parts)
			_, protected = comment_enclosures(body)
			# 複数行のタグ内の文字だけを除き，記録と論理行の境界を動かさない
			body = DOCUMENT_MARKUP.sub(
				lambda match: "\n" * match.group().count("\n") if "\n" in match.group() and not protected[match.start()] else match.group(),
				body
			)
			lines: list[str] = body.split("\n")
			line: int = 0
			for part_idx, part in enumerate(parts):
				count: int = part.count("\n") + 1
				found[idx + part_idx] = sentence_keys(token.text[:3] + "\n".join(lines[line:line + count]), lang)
				line += count
		idx = end
	# ディレクティブ記法の記録は統合・纏めでも記号を保ち説明の本文に為らない為，記号を含めたキーで照合する（整形仕様 8.4，8.5）
	if (pattern := DIRECTIVE_NOTATIONS.get(lang)) is not None:
		for idx, token in enumerate(tokens):
			if token.is_comment and (directive := pattern.match(token.text)) is not None:
				found[idx] = [f"{directive.group()}\0{key}" for key in found[idx]]
	# 記録毎の本文キーの返戻
	return found

def has_same_code(before: list[Region], after: list[Region]) -> bool:
	"""対応する領域のコードのトークン列が一致するかを返す
	領域数 E・トークン数 N・テキスト量 B に対して O(E+N+B)
	引数：
		before: 原文の領域
		after: 出力の領域
	戻値：
		コードの並びが一致するなら真
	"""
	# 原文と出力のコードの一致の返戻
	return len(before) == len(after) and all(
		src.lang == output.lang and [token.text for token in src.tokens if not token.is_comment] ==
		[token.text for token in output.tokens if not token.is_comment] for src, output in zip(before, after)
	)

def separator_record_mismatches(before: list[Region], after: list[Region]) -> list[str]:
	"""出力の行末コメントの前置区切を，同じ本文の原文の記録の何れかの整形後の前置区切と照合する（整形仕様 8.1, 8.5）
	並替・統合後も各出現を１度だけ対応させ，原文の記録から分けた追加の論理行は半角スペース１つと照合する
	領域数 E・トークン数 N・全トークンの本文量 B に対して O(E+N+B)
	引数：
		before: 入力の解析済の領域又はトークンの並び
		after: 出力の解析済の領域又はトークンの並び
	戻値：
		原文と出力の前置区切の違反の一覧
	"""
	# 本文毎の原文の記録の，整形後の前置区切の数
	recorded: dict[str, Counter[str]] = {}
	source_records: list[tuple[str, str, tuple[int, int]]] = trailing_separators(before, True)
	output_records: list[tuple[str, str, tuple[int, int]]] = trailing_separators(after)
	can_match_order: bool|None = None
	for body, gap, (region_idx, _) in source_records:
		# 元の１記録を文毎に分けた追加の記号は半角スペース１つの記録として扱う
		for idx, part in enumerate(sentence_keys(body, before[region_idx].lang)):
			recorded.setdefault(part, Counter())[gap if not idx else " "] += 1
	found: list[str] = []
	for record_idx, (body, gap, anchor) in enumerate(output_records):
		for piece_idx, key in enumerate(sentence_keys(body, after[anchor[0]].lang)):
			if key not in recorded:
				if can_match_order is None:
					can_match_order = len(source_records) == len(output_records) and has_same_code(before, after)
				# コードと出現順が同じなら，本文に依存せず記録の前置区切を照合する
				if can_match_order and source_records[record_idx][2] == anchor:
					if gap != (expected := source_records[record_idx][1] if not piece_idx else " "):
						found.append(f"{key[:40]}：前置区切り {gap!r}，対応する原文の記録の前置区切り {expected!r}")
				# 本文も記録の対応も識別出来ない場合だけの検査の見送
				continue
			if not recorded[key][gap]:
				found.append(f"{key[:40]}：前置区切り {gap!r}，原文の記録の前置区切りと残数 {dict(recorded[key])}")
			else:
				recorded[key][gap] -= 1
	# 食違の一覧の返戻
	return found

def template_declaration_starts(tokens: list[Token], lang: str) -> dict[int, int]:
	"""テンプレートが包む宣言の開始を，独立した構文木から頭部の開始へ対応付ける
	トークン数 T・原文量 B・構文解析費用 P・ノード数 N に対して O(T+B+P+N)
	引数：
		tokens: 原文のコメントを含むトークン列
		lang: 構文解析の言語
	戻値：
		テンプレートの直属の見出の開始位置と，外側の頭部のコードトークン位置の対応
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		ValueError: パーサーの出力が不正な場合
		json.JSONDecodeError: ノード値が有効な JSON でない場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 山括弧の綴りから比較・既定値・ネストを推測せず，宣言のラッパーだけを読む
	if lang not in ("cpp", "h") or not any(not token.is_comment and token.text == "template" for token in tokens):
		# テンプレート宣言の無い入力の空の対応の返戻
		return {}
	parts: list[str] = []
	positions: dict[int, int] = {}
	line: int = 0
	offset: int = 0
	pos: int = 0
	for token in tokens:
		prefix: str = "\n" * max(0, token.line - line) + token.separator
		parts.append(prefix)
		offset += len(prefix)
		if not token.is_comment:
			positions[offset] = pos
			pos += 1
		parts.append(token.src_text)
		offset += len(token.src_text)
		line = token.line + token.src_text.count("\n")
	source: str = "".join(parts)
	pending: list[tuple[Node, int|None]] = [(root, None) for root in reversed(parse_dump(dump_ast(source, "cpp"), source))]
	starts: dict[int, int] = {}
	while pending:
		node: Node
		header: int|None
		node, header = pending.pop()
		if header is not None and node.start in positions:
			starts[positions[node.start]] = header
		if node.type == "template_declaration" and node.start in positions:
			start: int = positions[node.start]
			head: int = starts.get(start, start)
			for child in node.children:
				if child.kind == "N" and child.field != "parameters" and child.start in positions:
					starts[positions[child.start]] = head
			pending.extend((child, head if child.field == "parameters" else header) for child in reversed(node.children))
		else:
			pending.extend((child, header) for child in reversed(node.children))
	# 同じ見出をコメント毎に解析し直さない対応の返戻
	return starts

def header_starts(tokens: list[Token], lang: str) -> tuple[dict[int, int], set[int], set[int]]:
	"""定義の見出の中のコメントの後続トークンから，其の定義の頭への対応を，独立した構文木から返す（整形仕様 8.4.5, 8.4.6, 8.5.3）
	通常コメントは，説明へ統合する関数の定義の見出の物だけを対応付ける
	エラーを持つ見出は保護領域で，中へ差し込めない（整形仕様 5.4）
	トークン数 T・原文量 B・構文解析費用 P・ドキュメントの照会費用 D・見出の中のコメントの数 C・其の定義の見出のノード数 K に対して O(T log(T+1)+B+P+D+CK)
	引数：
		tokens: 原文のコメントを含むトークン列
		lang: 構文解析の言語
	戻値：
		見出の中のコメントの後続トークンの位置と定義の最初のトークンの位置の対応
		エラーを持つ見出の直後の本体の開きの位置
		前にコメントの在る，本体の無い関数の宣言を終える `;` の位置
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		ValueError: パーサーの出力が不正な場合
		json.JSONDecodeError: ノード値が有効な JSON でない場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 構文木を読む言語の選別
	lang = TREE_LANGS.get(lang, lang)
	if lang not in LANGS:
		# 構文を読めない言語の空の対応の返戻
		return {}, set(), set()
	parts: list[str] = []
	positions: list[int] = []
	texts: list[str] = [token.text for token in tokens if not token.is_comment]
	line: int = 0
	offset: int = 0
	for token in tokens:
		prefix: str = "\n" * max(0, token.line - line) + token.separator
		if not token.is_comment:
			positions.append(offset + len(prefix))
		parts.append(prefix + token.src_text)
		offset += len(parts[-1])
		line = token.line + token.src_text.count("\n")
	source: str = "".join(parts)
	roots: list[Node] = parse_dump(dump_ast(source, LANGS[lang][1]), source)
	index: DocIndex = DocIndex(lang, roots)
	comments: set[Node] = set(index.comments)
	functions: set[str] = TRANSFORM_FUNCTIONS.get(lang, set())
	found: dict[int, int] = {}
	for target, (start, notes) in outer_header_comments(roots).items():
		if target.type in functions and not has_error([target]):
			found.update((bisect_left(positions, note.end), bisect_left(positions, start)) for note in notes if note in comments)
	held: set[int] = set()
	for comment in index.comments:
		owner: Node|None = index.containing[comment]
		if owner is None or not document_opening(comment.text) and owner.type not in functions:
			continue
		body: Node|None = index.body_of[owner]
		# 開きの記号の無い本体（Ruby・Python）の前の物は，見出の部品が後に続かなければ本体に属する
		if body is not None and (
			comment.end > body.start or not body.text.startswith(BODY_OPENINGS) and
			not any(comment.end < child.end and child.start < body.start for child in owner.children if child not in comments)
		):
			continue
		start: int = bisect_left(positions, comment.end)
		# エラーを持つ見出は説明の統合を行わず，本体の開きの直前の物の行だけが見出の頭から始まる（整形仕様 5.4，8.4.8）
		if has_error([child for child in owner.children if body is None or child.start < body.start]):
			if body is None or start != bisect_left(positions, body.start):
				continue
			held.add(start)
		found.setdefault(start, bisect_left(positions, owner.start))
	# 本体の無い宣言は全体が見出の為，終端の `;` の前の物も其の宣言に属する
	ended: set[int] = set()
	parents: dict[Node, Node] = tree_parents(roots, True)
	for comment in index.comments:
		start: int = bisect_left(positions, comment.end)
		if start < len(texts) and texts[start] == ";" and (target := terminated_function(comment, parents)) is not None:
			found[start] = bisect_left(positions, target.start)
			ended.add(start)
	# 見出の中の位置の対応の返戻
	return found, held, ended

def clause_terminators(tokens: list[Token]) -> set[int]:
	"""節の本体の空文の `;` の位置を返す（文を終える `;` は含めない，整形仕様 8.1.1, 8.2）
	トークン数 N に対して O(N)
	引数：
		tokens: コメントを除くコードのトークン列
	戻値：
		節の本体の空文の位置
	"""
	# 開き毎の節の語かと，波括弧毎の `while` を待つ `do` の数
	openings: list[bool] = []
	loops: list[int] = [0]
	is_clause: bool = False
	found: set[int] = set()
	for idx, token in enumerate(tokens):
		previous: str = tokens[idx - 1].text if idx else ""
		if token.text == "(":
			is_loop_end: bool = previous == "while" and bool(loops[-1]) and idx > 1 and tokens[idx - 2].text in (";", "}")
			loops[-1] -= is_loop_end
			openings.append(previous in CLAUSE_WORDS and not is_loop_end)
		elif token.text == ")":
			is_clause = bool(openings) and openings.pop()
		elif token.text == "{":
			loops.append(0)
		elif token.text == "}" and len(loops) > 1:
			loops.pop()
		elif token.text == "do":
			loops[-1] += 1
		elif token.text == ";" and (previous in ("do", "else") or previous == ")" and is_clause):
			found.add(idx)
	# 節の本体の位置の返戻
	return found

def ends_directive(tokens: list[Token], idx: int) -> bool:
	"""プリプロセッサーディレクティブの行の最後のトークンかを返す
	同じ行のトークン数 L に対して O(L)
	引数：
		tokens: コメントを除くコードのトークン列
		idx: 調べるトークンの位置
	戻値：
		`#` で始まる行の最後のトークンなら真
	"""
	if idx + 1 < len(tokens) and tokens[idx + 1].line == tokens[idx].line:
		# 同じ行の後続が在る場合の偽の返戻
		return False
	head: int = idx
	while head and tokens[head - 1].line == tokens[idx].line:
		head -= 1
	# 行の先頭が `#` かの返戻
	return tokens[head].text == "#"

def documentation_start(tokens: list[Token], pos: int, template_starts: dict[int, int]) -> int:
	"""定義の見出と前置デコレーターから統合先の開始位置を返す
	見出のトークン数 H に対して O(H)
	引数：
		tokens: コメントを除くコードのトークン列
		pos: 原文の後続トークンの位置
		template_starts: 原文から共有するテンプレートの頭部への対応
	戻値：
		ドキュメントの統合先の開始位置
	"""
	# 空の本体の中のコメントは，本体の開きの位置から定義の行へ畳まれた見出の中の物として探す（整形仕様 8.2，8.4）
	if pos and pos < len(tokens) and tokens[pos].text == "}" and tokens[pos - 1].text == "{":
		pos -= 1
	# 本体の開きの直前の見出の識別
	start: int = pos
	if pos > 1 and tokens[pos - 2].text == "=" and tokens[pos - 1].text == ">":
		start -= 2
	elif pos and tokens[pos - 1].text in ("=", "=>"):
		start -= 1
	is_expression: bool = start < pos
	# 本体を条件付前処理の枝で選ぶ定義は，其の条件の開始を本体の開きとする（整形仕様 8.4.5）
	opens_branch: bool = (
		start + 1 < len(tokens) and tokens[start].text == "#" and tokens[start + 1].text in ("if", "ifdef", "ifndef")
	)
	if start < len(tokens) and (tokens[start].text in ("=", "=>", "{") or opens_branch) and start and tokens[start - 1].text == ")":
		depth: int = 0
		while start:
			start -= 1
			depth += (tokens[start].text == ")") - (tokens[start].text == "(")
			if not depth:
				break
		if (
			not start or tokens[start - 1].text in CLAUSE_WORDS or is_expression and not re.fullmatch(r"[\w$]+|>", tokens[start - 1].text)
		):
			# 定義の見出でない場合の元の位置の返戻
			return pos
		while start and tokens[start - 1].text not in (";", "{", "}") and not ends_directive(tokens, start - 1):
			start -= 1
	elif is_expression:
		# 仮引数列を持たない式の通常コメントは元の後続を保つ
		return pos
	# 定義の前置デコレーターとの同一所属
	while start and tokens[start - 1].text.startswith("@"):
		start -= 1
	# 見出の開始の返戻
	return template_starts.get(start, start)

def subsequence_mapping(before: list[str], after: list[str]) -> dict[int, int]|None:
	"""一方が他方の部分列なら，原文順を保った右端の対応を１度の走査で返す
	双方のトークン数の和 N に対して O(N)
	引数：
		before: 対応元のトークンの綴り
		after: 対応先のトークンの綴り
	戻値：
		右側を優先した位置の対応
		部分列でない場合は `None`
	"""
	# 部分列の対応表の準備
	found: dict[int, int] = {}
	pos: int = len(after) - 1
	for idx, text in zip(reversed(range(len(before))), reversed(before)):
		while pos > -1 and text != after[pos]:
			pos -= 1
		if pos < 0:
			# 部分列でない事の返戻
			return None
		found[idx] = pos
		pos -= 1
	# 右端の対応の返戻
	return found

def quoted_key(text: str, lang: str) -> str:
	"""引用符だけが異なる通常の文字列を値で対応付け，補間・専用リテラルは保つ
	テキストの文字数 B に対して O(B)
	引数：
		text: トークンの綴り
		lang: 言語キー
	戻値：
		安全にデコードした値のキー又は変更しない綴り
	"""
	# 埋込の言語キーの共通化
	lang = {"javascriptreact": "javascript", "typescriptreact": "typescript"}.get(lang, lang)
	if (
		lang not in ("php", "javascript", "typescript", "ruby", "python") or len(text) < 2 or text[0] not in "\"'" or
		text[-1] != text[0] or text.startswith(("'''", "\"\"\""))
	):
		# 専用の記法の返戻
		return text
	if lang == "python":
		try:
			value: object = ast.literal_eval(text)
		except (SyntaxError, ValueError):
			# デコード出来ない綴りの返戻
			return text
		# 通常の文字列だけの値の返戻
		return "\0string:" + value if isinstance(value, str) else text
	parts: list[str] = []
	escapes: dict[str, str] = {"b": "\b", "f": "\f", "n": "\n", "r": "\r", "t": "\t", "v": "\v"}
	if lang == "php":
		del escapes["b"]
	if lang in ("php", "ruby"):
		escapes["e"] = "\x1b"
	if lang == "ruby":
		escapes.update({"a": "\a", "s": " "})
	idx: int = 1
	while idx < len(text) - 1:
		piece: str
		if (piece := text[idx]) == "\\":
			idx += 1
			if idx > len(text) - 2:
				# 不正なエスケープの綴りの返戻
				return text
			piece = text[idx]
			if piece in (text[0], "\\") or lang in ("javascript", "typescript") and piece in "\"'":
				parts.append(piece)
			elif lang in ("php", "ruby") and text[0] == "'":
				parts.append("\\")
				continue
			elif piece in escapes:
				parts.append(escapes[piece])
			elif piece == "$" and lang == "php" or piece == "#" and lang == "ruby":
				parts.append(piece)
			elif lang in ("javascript", "typescript") and piece in "xu":
				start: int = idx + 1
				end: int = start + (2 if piece == "x" else 4)
				is_braced: bool = piece == "u" and text[start:start + 1] == "{"
				if is_braced:
					start += 1
					end = text.find("}", start)
				if end < start + 1 or end > len(text) - 1 or is_braced and end - start > 6:
					# 未対応のエスケープの返戻
					return text
				try:
					value = int(text[start:end], 16)
				except ValueError:
					# 不正な数値エスケープの返戻
					return text
				if value > 0X10FFFF:
					# 範囲外のコードポイントの返戻
					return text
				parts.append(chr(value))
				idx = end - (not is_braced)
			elif lang in ("javascript", "typescript") and piece == "0" and not text[idx + 1:idx + 2].isdigit():
				parts.append("\0")
			elif lang in ("javascript", "typescript") and piece in "\r\n":
				if piece == "\r" and text[idx + 1:idx + 2] == "\n":
					idx += 1
			elif lang in ("javascript", "typescript") and not piece.isdigit():
				parts.append(piece)
			elif lang == "php" and piece not in "xu" and not piece.isdigit():
				parts.extend(("\\", piece))
			else:
				# 値を確定出来ない記法の返戻
				return text
		else:
			if text[0] == "\"" and (
				lang == "ruby" and piece == "#" and text[idx + 1:idx + 2] in ("{", "@", "$") or lang == "php" and piece == "$" and
				(text[idx + 1:idx + 2].isalpha() or text[idx + 1:idx + 2] in ("_", "{") or text[idx + 1:idx + 2] and ord(text[idx + 1]) > 127)
			):
				# 補間を値の文字列へ読み替えない事の返戻
				return text
			parts.append(piece)
		idx += 1
	value = "".join(parts)
	if lang in ("javascript", "typescript"):
		value = value.encode("UTF-16LE", errors="surrogatepass").hex()
	# 引用符に依存しない通常の値のキーの返戻
	return "\0string:" + value

def definition_fences(texts: list[str]) -> dict[tuple[str, ...], list[tuple[int, ...]]]:
	"""C 系の関数の見出と本体の閉じを，同じ見出の出現順で区分する
	文の終端と括弧の対から見出を読み，宣言の分割・統合で変わる本体をキーへ含めない
	トークン数 N・見出の綴りの文字数 B に対して O(N+B)
	引数：
		texts: コメントを除くコードのトークンのキー
	戻値：
		見出毎の，見出の全位置と本体の閉じの位置
	"""
	# 括弧の対と，見出を開始出来る文の境界の収集
	stack: list[int] = []
	pairs: dict[int, int] = {}
	starts: list[int] = []
	start: int = 0
	for idx, text in enumerate(texts):
		starts.append(start)
		if text in ("(", "{"):
			stack.append(idx)
		elif text in (")", "}") and stack and texts[stack[-1]] == ("(" if text == ")" else "{"):
			opening: int = stack.pop()
			pairs[opening], pairs[idx] = idx, opening
		if text in (";", "{", "}"):
			start = idx + 1
	found: dict[tuple[str, ...], list[tuple[int, ...]]] = {}
	# 制御の見出と，名前を持つ関数の定義の区別
	for idx, text in enumerate(texts):
		if text != "{" or not idx or texts[idx - 1] != ")" or idx not in pairs:
			continue
		opening = pairs.get(idx - 1, 0)
		if not opening or not WORD.fullmatch(texts[opening - 1]) or texts[opening - 1] in CLAUSE_WORDS:
			continue
		start = starts[opening - 1]
		# 空の仮引数の `void` は，省いた見出と同じ定義を表す為に見出のキーと位置から除く（整形仕様 6.2）
		heads: list[int] = [
			pos for pos in range(start, idx + 1) if pos == start or texts[pos] != "void" or texts[pos - 1] != "(" or texts[pos + 1] != ")"
		]
		found.setdefault(tuple(texts[pos] for pos in heads[:-1]), []).append((*heads, pairs[idx]))
	# 本体の変換に依らない所属の返戻
	return found

def map_brace_pairs(before: list[str], after: list[str], mapping: dict[int, int]) -> None:
	"""対応済の内容を同じ対で囲む波括弧だけを追加する
	除いた外側のラッパーの閉じを，残る内側の本体の閉じへ片側だけ対応させない
	双方のトークン数の和 N に対して O(N)
	引数：
		before: 原文のトークンのキー
		after: 出力のトークンのキー
		mapping: 内容の対応と，追加する対の格納先
	"""
	# 補完したトークンを除く対の内部の共通内容の収集
	groups: list[dict[tuple[bool, int, int], list[tuple[int, int]]]] = []
	for texts, links in (before, mapping), (after, {target: start for start, target in mapping.items()}):
		previous: list[int] = []
		following: list[int] = [len(after)] * (len(texts) + 1)
		last: int = -1
		for idx, text in enumerate(texts):
			previous.append(last)
			if idx in links and text not in ("{", "}"):
				last = mapping[idx] if texts is before else idx
		for idx, text in zip(reversed(range(len(texts))), reversed(texts)):
			following[idx] = (mapping[idx] if texts is before else idx) if idx in links and text not in ("{", "}") else following[idx + 1]
		stack: list[int] = []
		pairs: dict[tuple[bool, int, int], list[tuple[int, int]]] = {}
		for idx, text in enumerate(texts):
			if text == "{":
				stack.append(idx)
			elif text == "}" and stack:
				opening: int = stack.pop()
				first: int = following[opening + 1]
				last = previous[idx]
				# 内容が無い対は，直前と直後の対応済の境界で所属を区別する
				key: tuple[bool, int, int] = (False, first, last) if first <= last else (True, previous[opening], following[idx + 1])
				pairs.setdefault(key, []).append((opening, idx))
		groups.append(pairs)
	# 同じ内容のネストを推測せず，空の兄弟は同じ数の出現順で対応付ける
	for key, pairs in groups[0].items():
		targets: list[tuple[int, int]] = groups[1].get(key, [])
		if (
			len(pairs) != len(targets) or len(pairs) != 1 and
			(not key[0] or not all(left[1] < right[0] for items in (pairs, targets) for left, right in zip(items, items[1:])))
		):
			continue
		for pair, target_pair in zip(pairs, targets):
			for start, target in zip(pair, target_pair):
				mapping.setdefault(start, target)
	# 終了
	return

def token_mapping(before: list[str], after: list[str], lang: str = "") -> dict[int, int]|None:
	"""定義の見出と一意の連続トークンで区分し，各区間を右から１度だけ対応付ける
	所属の無い反復の並替は推測せず，照合不能とする
	トークン数 N・綴りの文字数 B に対して平均 O(N+B)
	引数：
		before: 原文のトークンのキー
		after: 出力のトークンのキー
		lang: 言語キー
	戻値：
		原文順を保つ位置の対応
	所属を決めれない混在は `None`
	"""
	# 同じトークン列の判定
	if before == after:
		# 同じ位置の対応の返戻
		return {idx: idx for idx in range(len(before))}
	if (insertions := subsequence_mapping(before, after)) is not None:
		# 追加だけの対応の返戻
		return insertions
	if (deletions := subsequence_mapping(after, before)) is not None:
		# 除去だけの対応の返戻
		return {src: output for output, src in deletions.items()}
	left_counts: Counter[str] = Counter(before)
	right_counts: Counter[str] = Counter(after)
	is_permuted: bool = False
	if left_counts == right_counts:
		kept: list[list[str]] = []
		for texts in before, after:
			words: list[str] = []
			idx: int = 0
			while idx < len(texts):
				if idx + 1 < len(texts) and texts[idx] in ("+", "-") and texts[idx + 1] == texts[idx]:
					idx += 2
					continue
				if texts[idx] not in ("(", ")", ";", "[", "]", "const", "{", "}"):
					words.append(texts[idx])
				idx += 1
			kept.append(words)
		is_permuted = kept[0] != kept[1]
	owners: list[dict[tuple[str, str], list[int]]] = []
	for texts in before, after:
		heads: dict[tuple[str, str], list[int]] = {}
		for idx, (text, following) in enumerate(zip(texts, itertools.islice(texts, 1, None))):
			if text in ("class", "def", "enum", "fn", "fun", "func", "function", "import", "interface", "struct"):
				heads.setdefault((text, following), []).append(idx)
		owners.append(heads)
	owned: dict[int, int] = {}
	for key, starts in owners[0].items():
		if len(starts) == len(ends := owners[1].get(key, [])):
			for start, end in zip(starts, ends):
				owned[start], owned[start + 1] = end, end + 1
	if lang in ("c", "cpp", "h"):
		left_fences: dict[tuple[str, ...], list[tuple[int, ...]]] = definition_fences(before)
		right_fences: dict[tuple[str, ...], list[tuple[int, ...]]] = definition_fences(after)
		for key, heads in left_fences.items():
			if len(heads) == len(targets := right_fences.get(key, [])):
				for head, target in zip(heads, targets):
					owned.update(zip(head, target))
	if not owned and (is_permuted or not any(count == 1 and right_counts[text] == 1 for text, count in left_counts.items())):
		# 独立した所属を持たない反復の混在の返戻
		return None
	next_owner: list[int]
	def refresh_owners() -> None:
		"""原文の位置毎の，其の位置以後で最初の区分の出力の位置を求め直す
		トークン数 N に対して O(N)
		"""
		nonlocal next_owner
		next_owner = [len(after)] * (len(before) + 3)
		limit: int = len(after)
		for idx in range(len(before) - 1, -1, -1):
			limit = owned.get(idx, limit)
			next_owner[idx] = limit
		# 終了
		return
	refresh_owners()
	key: tuple[str, ...]
	# 整形が補い又は除く記号を除いて続く一意の３語（`{ a() } else` と `a() else` の様に，記号の有無で綴りの一意な場所が両側でずれる物を区分に使わない為）
	runs: list[dict[tuple[str, ...], tuple[int, ...]|None]] = []
	for texts in before, after:
		words: list[int] = [idx for idx, text in enumerate(texts) if text not in ADJUSTED_TOKENS]
		places: dict[tuple[str, ...], tuple[int, ...]|None] = {}
		for run in zip(words, itertools.islice(words, 1, None), itertools.islice(words, 2, None)):
			key = tuple(texts[idx] for idx in run)
			places[key] = None if key in places else run
		runs.append(places)
	last: tuple[int, int] = -1, -1
	for key, run in runs[0].items():
		if (
			run is not None and (targets := runs[1].get(key)) is not None and run[0] > last[0] and targets[0] > last[1] and
			targets[2] < next_owner[run[2] + 1] and not any(idx in owned for idx in run)
		):
			last = run[2], targets[2]
			owned.update(zip(run, targets))
	refresh_owners()
	positions: dict[tuple[str, ...], int] = {}
	for idx, key in enumerate(zip(after, itertools.islice(after, 1, None), itertools.islice(after, 2, None))):
		positions[key] = idx if key not in positions else -1
	counts: Counter[tuple[str, ...]] = Counter(zip(before, itertools.islice(before, 1, None), itertools.islice(before, 2, None)))
	boundaries: list[tuple[int, int]] = [(-1, -1)]
	for idx in range(len(before)):
		if idx in owned:
			point: int = owned[idx]
			if idx > boundaries[-1][0] and point > boundaries[-1][1]:
				boundaries.append((idx, point))
			continue
		if idx > len(before) - 3:
			continue
		key = tuple(before[idx:idx + 3])
		point = positions.get(key, -1)
		if (
			counts[key] == 1 and point > -1 and point + 2 < next_owner[idx + 3] and idx > boundaries[-1][0] and
			point > boundaries[-1][1] and not any(idx + offset in owned for offset in (1, 2))
		):
			# 波括弧は連続した綴りが一意でも，開閉の対を確認してから対応させる
			boundaries.extend((idx + offset, point + offset) for offset in range(3) if before[idx + offset] not in ("{", "}"))
	boundaries.append((len(before), len(after)))
	imports: list[bool] = []
	is_import: bool = False
	for text in before:
		# 名前付の指定子を並べるインポート（整形仕様 6.7）の宣言の中
		if (
			text == "import" and lang in ("javascript", "javascriptreact", "typescript", "typescriptreact") or
			text == "use" and lang in ("php", "rust")
		):
			is_import = True
		elif text in (";", "from"):
			is_import = False
		imports.append(is_import)
	found: dict[int, int] = {}
	for (left, start), (right, end) in zip(boundaries, boundaries[1:]):
		words: list[list[str]] = []
		for texts, begin, stop in (before, left + 1, right), (after, start + 1, end):
			kept_words: list[str] = []
			idx = begin
			while idx < stop:
				if idx + 1 < stop and texts[idx] in ("+", "-") and texts[idx + 1] == texts[idx]:
					idx += 2
					continue
				if texts[idx] not in ADJUSTED_TOKENS:
					kept_words.append(texts[idx])
				idx += 1
			words.append(kept_words)
		if words[0] != words[1] and Counter(words[0]) == Counter(words[1]) and not imports[left + 1]:
			# 同じ所属内でも意味を持つトークンの並替を推測しない事の返戻
			return None
		if left > -1:
			found[left] = start
		queues: dict[str, list[int]] = {}
		# 波括弧の数が変わらない区間では，波括弧を後続のトークンが越えない境界にだけ使う（本体の末尾へ補った文へ内側の本体のトークンを対応させない）
		is_braced: bool = all(before[left + 1:right].count(char) == after[start + 1:end].count(char) for char in ("{", "}"))
		for idx in range(start + 1, end):
			# 本体の波括弧は，内外の対を崩す片側だけの貪欲な対応へ使わない
			if after[idx] not in ("{", "}") or is_braced:
				queues.setdefault(after[idx], []).append(idx)
		limit: int = end
		for idx in range(right - 1, left, -1):
			queue: list[int] = queues.get(before[idx], [])
			while queue and queue[-1] >= limit:
				queue.pop()
			if queue:
				point = queue.pop()
				if before[idx] not in ("{", "}"):
					found[idx] = point
				limit = point
	map_brace_pairs(before, after, found)
	# 境界の間で確定した対応の返戻
	return found

def parenthesis_pairs(texts: list[str]) -> dict[int, int]:
	"""丸括弧の開きの位置から，対応する閉じの位置を求める
	トークン数 N に対して O(N)
	引数：
		texts: トークンの綴りの列
	戻値：
		開きの位置と閉じの位置の対応（片側だけの物は含まない）
	"""
	# 開きの積み重ねからの対応の収集
	found: dict[int, int] = {}
	stack: list[int] = []
	for idx, text in enumerate(texts):
		if text == "(":
			stack.append(idx)
		elif text == ")" and stack:
			found[stack.pop()] = idx
	# 対応の返戻
	return found

def modifier_headers(tokens: list[Token]) -> dict[tuple[str, ...], list[tuple[bool, int, int]]]:
	"""Ruby の先行条件と後置条件を，条件の綴りと出現順で対応付ける
	トークン数 N・綴りの文字数 B に対して O(N+B)
	引数：
		tokens: コメントを除くコードのトークン列
	戻値：
		条件毎の先行形の有無と範囲の出現列
	"""
	# 修飾語の見出の記録の準備
	found: dict[tuple[str, ...], list[tuple[bool, int, int]]] = {}
	idx: int = 0
	while idx < len(tokens):
		token: Token = tokens[idx]
		if token.text not in ("if", "unless", "until", "while"):
			idx += 1
			continue
		is_head: bool = not idx or tokens[idx - 1].logical_end_line < token.logical_line or tokens[idx - 1].text in (";", "do", "then")
		start: int = idx
		idx += 1
		depth: int = 0
		line: int = token.logical_end_line
		while idx < len(tokens):
			part: Token = tokens[idx]
			# 条件は，演算子で続かない別の行の始まり・区切・次の後置の条件・条件を囲む括弧の閉じの前で終わる
			if not depth and (
				part.logical_line > line and not re.fullmatch(r"[-&|+*/%<>=,.!^~]+", tokens[idx - 1].text) or
				part.text in (";", ")", "]", "do", "if", "then", "unless", "until", "while", "}")
			):
				break
			depth += (part.text in ("(", "[", "{")) - (part.text in (")", "]", "}"))
			line = part.logical_end_line
			idx += 1
		values: list[str] = []
		for part in tokens[start:idx]:
			text: str = part.text
			if text.startswith(("%i[", "%w[")) and "\\" not in text:
				text = text[:3] + " ".join(text[3:-1].split()) + text[-1]
			values.append(text)
		# 条件の全体を包む丸括弧は，除かれる物が在る為，綴りに含めない（整形仕様 6.4.1）
		pairs: dict[int, int] = parenthesis_pairs(values)
		outer: int = 0
		while pairs.get(outer + 1) == len(values) - 1 - outer:
			outer += 1
		values[1:] = values[outer + 1:len(values) - outer]
		found.setdefault(tuple(values), []).append((is_head, start, idx))
	# 同じ条件に属する範囲の返戻
	return found

def anchor_limits(
	source: list[Token],
	output: list[Token],
	mapping: dict[int, int],
	following: list[int],
	modifier_heads: dict[int, int],
	wrappers: dict[int, int],
	heads: dict[int, int]
) -> list[tuple[int, int]]:
	"""トークンの出現数と原文順から，全アンカーの許される位置の範囲を共有する
	トークン数 N に対して O(N log(N+2))
	引数：
		source: 原文のコードのトークン
		output: 出力のコードのトークン
		mapping: 原文順を保つ位置の対応
		following: 各位置から続く対応済の非区切トークン
		modifier_heads: 後置化した条件の位置と原文の構文の始端
		wrappers: 返戻で包んだ原文の始端と出力の先行境界の格納先
		heads: 行の先頭に補った `(` で始まる構文の最初の対応済のトークンの出力の位置と，其の `(` の位置の格納先
	戻値：
		各原文位置の追越・遡行・補完に依る下限と上限（両端を含む）
	"""
	# 補完・除去の無い列の許可範囲の決定
	if len(source) == len(output) and all(mapping.get(idx) == idx for idx in range(len(source))):
		previous: list[int] = []
		last: int = -1
		line_start: int = 0
		line: int = -1
		prior_line: int = -1
		last_line_start: int = 0
		for idx, token in enumerate(output):
			if token.line != line:
				line_start = idx
				prior_line = last
				line = token.line
			previous.append(prior_line + 1)
			if token.text not in SEPARATORS:
				last = idx
				last_line_start = line_start
		# 同じコード列の許可範囲の収集
		limits: list[tuple[int, int]] = [
			(previous[next_idx], next_idx) if next_idx < len(output) else (last_line_start, len(output)) for next_idx in following
		]
		# 許可範囲の返戻
		return limits
	positions: dict[str, list[int]] = {}
	mapped: dict[str, list[tuple[int, int]]] = {}
	line_starts: dict[int, int] = {}
	line_ends: dict[int, int] = {}
	unmatched: list[int] = []
	inverse: dict[int, int] = {target: start for start, target in mapping.items()}
	parentheses: list[tuple[int, int]] = []
	for idx, token in enumerate(output):
		positions.setdefault(token.text, []).append(idx)
		line_starts.setdefault(token.line, idx)
		line_ends[token.line] = idx + 1
		if idx not in inverse and token.text not in SEPARATORS:
			unmatched.append(idx)
		# 対応する値を包む返戻の先行境界と，元から括弧の内側に在る境界を区別する
		if token.text == "(":
			parentheses.append((idx, len(source)))
		if parentheses:
			opening: int
			first: int
			opening, first = parentheses[-1]
			parentheses[-1] = opening, min(first, inverse.get(idx, len(source)), modifier_heads.get(idx, len(source)))
		if token.text == ")" and parentheses:
			opening, first = parentheses.pop()
			if parentheses:
				parent: int
				parent_first: int
				parent, parent_first = parentheses[-1]
				parentheses[-1] = parent, min(parent_first, first)
			if first < len(source) and opening and output[opening - 1].text == "return" and opening - 1 not in inverse:
				wrappers[first] = line_starts[output[opening - 1].line]
	for idx in inverse:
		head: int = idx
		while head and head - 1 not in inverse and output[head - 1].text == "(":
			head -= 1
		# 行の先頭の `(` で包んだ構文は，其の `(` から始まる（整形仕様 8.5.4）
		if head < idx and line_starts[output[head].line] == head:
			heads[idx] = head
	for start in sorted(mapping):
		if source[start].text not in SEPARATORS:
			mapped.setdefault(source[start].text, []).append((start, mapping[start]))
	totals: Counter[str] = Counter(token.text for token in source)
	prefix: Counter[str] = Counter()
	cursors: dict[str, int] = {text: 0 for text in mapped}
	visible: dict[str, int] = {}
	versions: Counter[str] = Counter()
	upper: list[tuple[int, str, int]] = []
	lower: list[tuple[int, str, int]] = []
	ending: list[tuple[int, str, int]] = []
	# 名前毎に変わる候補だけを更新し，失効した候補は先頭に来た時に除く
	def refresh(text: str) -> None:
		"""同じテキストの計数と，前後の対応が決める位置を更新する
		引数：
			text: 更新するトークンの綴り
		"""
		# 未対応のテキストの選別
		if text not in mapped:
			# 対応の無い名前を除く返戻
			return
		versions[text] += 1
		version: int = versions[text]
		occurrences: list[int] = positions[text]
		links: list[tuple[int, int]] = mapped[text]
		count: int = prefix[text]
		cursor: int = cursors[text]
		bound: int = (
			max(links[cursor][1], occurrences[count]) + 1 if cursor < len(links) and count < len(occurrences) else len(output) + 1
		)
		heapq.heappush(upper, (bound, text, version))
		suffix_idx: int = len(occurrences) + count - totals[text] - 1
		excess: int = occurrences[suffix_idx] if suffix_idx > -1 else -1
		heapq.heappush(lower, (-min(visible.get(text, -1), excess), text, version))
		heapq.heappush(ending, (-min(line_starts[output[links[-1][1]].line] - 1, excess), text, version))
		# 終了
		return
	for text in mapped:
		refresh(text)
	ordered: list[tuple[int, str]] = (
		sorted((target, source[start].text) for start, target in mapping.items() if source[start].text not in SEPARATORS)
	)
	visible_cursor: int = 0
	unmatched_lines: list[int] = [output[idx].line for idx in unmatched]
	limits: list[tuple[int, int]] = []
	for start in range(len(source) + 1):
		next_idx: int = following[start]
		if next_idx in mapping:
			line: int = output[heads.get(mapping[next_idx], mapping[next_idx])].line
			while visible_cursor < len(ordered) and output[ordered[visible_cursor][0]].line < line:
				target: int
				text: str
				target, text = ordered[visible_cursor]
				visible[text] = target
				refresh(text)
				visible_cursor += 1
			left_heap: list[tuple[int, str, int]] = lower
			unmatched_cursor: int = bisect_left(unmatched_lines, line)
			inserted: int = unmatched[unmatched_cursor - 1] if unmatched_cursor else -1
		else:
			left_heap = ending
			inserted = unmatched[-1] if unmatched else -1
		for queue in upper, left_heap:
			while queue and queue[0][2] != versions[queue[0][1]]:
				heapq.heappop(queue)
		left: int = max(-left_heap[0][0] if left_heap else -1, inserted) + 1
		right: int = upper[0][0] - 1 if upper else len(output)
		if next_idx in mapping and mapping.get(next_idx + 1) == mapping[next_idx] + 1:
			right = min(right, line_ends[output[mapping[next_idx]].line] - 1)
		if next_idx in mapping:
			right = min(right, heads.get(mapping[next_idx], right))
		limits.append((wrappers[start], wrappers[start]) if start in wrappers else (left, right))
		if start < len(source):
			text = source[start].text
			prefix[text] += 1
			if text in cursors and start in mapping:
				cursors[text] += 1
			refresh(text)
	# 原文位置毎の許可範囲の返戻
	return limits

class AnchorCandidates:
	"""位置が単調に進む出力へ，許される範囲の原文の出現だけを渡す"""

	def add(self: AnchorCandidates, key: str, anchor: tuple[int, bool], first: int, last: int) -> None:
		"""両端を含む許可範囲を登録する
		引数：
			self: 候補のインデックス
			key: 本文の照合キー
			anchor: 原文のアンカーと囲内かの組
			first: 許される最初の位置
			last: 許される最後の位置
		"""
		# 空でない許可範囲の選別
		if first < last + 1:
			self.events.append((first, 1, key, anchor))
			self.events.append((last + 1, -1, key, anchor))
		# 終了
		return

	def advance(self: AnchorCandidates, pos: int) -> None:
		"""出力が進んだ範囲の開始・終了だけを反映する
		引数：
			self: 候補のインデックス
			pos: 出力のコード位置
		"""
		# 前進量の準備
		delta: int
		key: str
		anchor: tuple[int, bool]
		while self.cursor < len(self.events) and self.events[self.cursor][0] <= pos:
			_, delta, key, anchor = self.events[self.cursor]
			self.active[key, anchor] += delta
			if delta == 1:
				heapq.heappush(self.queues.setdefault(key, []), anchor)
			self.cursor += 1
		# 終了
		return

	def first(self: AnchorCandidates, key: str, remaining: OrderedDict[tuple[int, bool], int]) -> tuple[int, bool]|None:
		"""許可範囲の中の未消費の最初の出現を返す
		引数：
			self: 候補のインデックス
			key: 本文の照合キー
			remaining: 原文順の出現と残数
		戻値：
		対応する最初の出現
		無ければ `None`
		"""
		# 候補の出現順のキューの取得
		queue: list[tuple[int, bool]] = self.queues.get(key, [])
		while queue and (not self.active[key, queue[0]] or not remaining.get(queue[0], 0)):
			heapq.heappop(queue)
		# 最初の未消費の出現の返戻
		return queue[0] if queue else None

	def __init__(self: AnchorCandidates) -> None:
		"""範囲の開始・終了と，本文毎の未消費の候補を初期化する
		引数：
			self: 初期化する候補のインデックス
		"""
		# 対応候補のイベントの準備
		self.events: list[tuple[int, int, str, tuple[int, bool]]] = []
		self.active: Counter[tuple[str, tuple[int, bool]]] = Counter()
		self.queues: dict[str, list[tuple[int, bool]]] = {}
		self.cursor: int = 0
		# 終了
		return

def root_document_keys(tokens: list[Token], lang: str) -> Counter[str]:
	"""内側の記法と構文上の所属で，ファイルを説明するドキュメントの本文キーを返す
	マクロの未展開の列も，独立した構文木が確定する所属で扱う
	原文量 B・構文解析費用 P・ドキュメントの照会費用 D に対し O(B+P+D)
	引数：
		tokens: 原文のトークン
		lang: 構文解析と言語の記法の指定
	戻値：
		ファイルの内側ドキュメントへ同期する本文の出現数
	"""
	# 根のドキュメントの計数表の準備
	found: Counter[str] = Counter()
	if lang not in LANGS or not any(token.is_comment and token.text.startswith(("//!", "/*!")) for token in tokens):
		# 内側ドキュメントの候補を持たない入力の空の結果の返戻
		return found
	parts: list[str] = []
	line: int = 0
	for token in tokens:
		parts.append("\n" * max(0, token.line - line) + token.separator + token.src_text)
		line = token.line + token.src_text.count("\n")
	source: str = "".join(parts)
	roots: list[Node] = parse_dump(dump_ast(source, LANGS[lang][1]), source)
	index: DocIndex = DocIndex(lang, roots)
	for target, items in doc_records(lang, roots, index=index).items():
		if not target.endswith("|inner") or index.owners.get(index.targets[target]) is not None:
			continue
		for _, _, description in items:
			for line in description:
				found.update(sentence_keys(line, lang))
	# 独立した所属で確定した本文の返戻
	return found

def interpolated_literals(code: list[Token]) -> dict[int, int]:
	"""コメントを含む為に，中をトークンへ分けた Python の書式付のリテラルの範囲を返す
	トークン数 N に対して O(N)
	引数：
		code: コメントを除くトークン
	戻値：
		引用符の間に在るトークンの番号毎の，リテラルの接頭辞の番号
	"""
	found: dict[int, int] = {}
	opening: int = -1
	for idx, token in enumerate(code):
		if token.text in ("\"", "'") and opening > -1 and token.text == code[opening].text:
			opening = -1
		elif (
			opening < 0 and token.text in ("\"", "'") and idx and re.fullmatch(r"(?i)[ft]r?|r[ft]", code[idx - 1].text) and
			code[idx - 1].line == token.line
		):
			opening = idx
		elif opening > -1:
			found[idx] = opening - 1
	# 範囲の返戻
	return found

def anchor_region_mismatches(before: list[Token], after: list[Token], lang: str) -> list[str]:
	"""原文と出力の独立コメントのアンカーに反する物を列挙する
	指定のコメント開始記号が無ければ空の一覧を返す
	トークンの追加又は除去だけなら部分列を１度で照合し，混在する列は定義と一意の連続トークンから対応を決める
	後続トークンの追越と，アンカーの行（原文で後に続いたトークンの在る行）より前への遡行を検査する
	アンカーの行が行頭へ置けない領域の中なら其の領域の始まる行の前を許し，括弧の中のドキュメントは定義のドキュメントの同期に従う為に除く
	本文キーのインデックスは原文順に持ち，対応済の出現だけを除いて別の出力へ再使用しない
	本文の総文字数 B・コード対応費用 T・構文解析費用 P・コード数 N・コメント数 C に対して O(B+T+P+(N+C) log(N+C+2))
	引数：
		before: 入力の解析済の領域又はトークンの並び
		after: 出力の解析済の領域又はトークンの並び
		lang: テストケースの言語
	戻値：
		指定言語の独立コメントのアンカーの違反の一覧
	"""
	# 独立コメントの検査対象の選別
	if lang not in OPENERS or not any(token.is_standalone for token in before):
		# 記法の無い言語と，原文に独立コメントが無い場合の空の一覧の返戻
		return []
	# 原文と出力のコードトークンの対応付
	code: list[list[Token]] = []
	for tokens in before, after:
		parts: list[Token] = []
		is_tail: bool = False
		for token in tokens:
			if token.is_comment:
				continue
			if lang == "php" and token.text.lower() == "__halt_compiler":
				is_tail = True
			key: str = token.text if is_tail else quoted_key(token.text, lang)
			parts.append(token if key == token.text else token._replace(text=key))
		code.append(parts)
	src_code: list[Token]
	output_code: list[Token]
	src_code, output_code = code
	# キー毎に原文順のアンカーと出現の残数を保持し，消費した先頭を次の走査で辿らない
	# 同じキー・アンカー・括弧内の条件を持つ出現は判定が等しい為，残数だけを合算する
	remaining: dict[str, OrderedDict[tuple[int, bool], int]] = {}
	empty: OrderedDict[tuple[int, bool], int] = OrderedDict()
	standalone_keys: set[str] = set()
	# 原文の独立でないコメント（行末・文中）の照合用の本文（種別の変化を検査する）
	attached_keys: set[str] = set()
	attached_docs: Counter[tuple[int, bool, bool]] = Counter()
	root_keys: Counter[str] = root_document_keys(before, lang)
	template_starts: dict[int, int] = template_declaration_starts(before, lang)
	root_starts: dict[str, set[tuple[int, bool]]] = {}
	# 同期で説明へ統合する通常コメントは，ドキュメントの読みで初めて出るキーも，説明の置場だけに対応付ける（整形仕様 8.3.4，8.4.4）
	merged_keys: list[tuple[str, tuple[int, bool]]] = []
	# 囲みの外の独立したコメントのアンカー・照合キーと，ドキュメントか
	standalones: list[tuple[int, list[str], bool]] = []
	merged_tokens: list[Token] = [
		token._replace(text=(body := unstacked_text(token, True) or token.text)[:2] + body[1:]) if
		token.is_standalone and token.text.startswith(("//", "/*")) and not document_opening(token.text) else
		token for token in before
	]
	pos: int = 0
	depth: int = 0
	# 名前に続く山括弧の型の引数・型仮引数も宣言の部分とし（整形仕様 8.1），比較の不対応の `<` は文・本体の区切で閉じる
	angles: int = 0
	previous: str = ""
	for token, keys, doc_keys in zip(before, token_sentence_keys(before, lang), token_sentence_keys(merged_tokens, lang)):
		if not token.is_comment:
			pos += 1
			depth += (token.text in ("(", "[")) - (token.text in (")", "]"))
			if token.text in (";", "{", "}"):
				angles = 0
			elif token.text == "<" and re.fullmatch(r"[\w$]+", previous):
				angles += 1
			elif angles and re.fullmatch(r">+", token.text):
				angles = max(0, angles - len(token.text))
			previous = token.text
		elif token.is_standalone:
			# `depth` は不対応の閉じで負に為り得る為，正の値だけを囲みの内部とする
			anchor: tuple[int, bool] = pos, depth > 0 or bool(angles)
			standalone_keys.update(keys)
			if not anchor[1]:
				standalones.append((pos, keys, bool(document_opening(token.text))))
			merged_keys.extend((key, anchor) for key in doc_keys if key not in keys)
			if token.text.startswith(("//!", "/*!")):
				for key in keys:
					if root_keys[key]:
						root_keys[key] -= 1
						root_starts.setdefault(key, set()).add(anchor)
			for key in keys:
				if key not in remaining:
					remaining[key] = OrderedDict()
				occurrences: OrderedDict[tuple[int, bool], int] = remaining[key]
				occurrences[anchor] = occurrences.get(anchor, 0) + 1
		else:
			attached_keys.update(keys)
			if document_opening(token.text):
				attached_docs[pos, token.has_preceding_text, pos < len(src_code) and src_code[pos].logical_line == token.logical_end_line] += 1
	# コメントを除くトークンの並びの対応（整形で補い又は除いたトークンは対応しない）
	src_texts: list[str] = [token.text for token in src_code]
	output_texts: list[str] = [token.text for token in output_code]
	omitted: list[set[int]] = [set(), set()]
	modifier_heads: dict[int, int] = {}
	if lang == "ruby":
		left_headers: dict[tuple[str, ...], list[tuple[bool, int, int]]] = modifier_headers(src_code)
		right_headers: dict[tuple[str, ...], list[tuple[bool, int, int]]] = modifier_headers(output_code)
		for key, headers in left_headers.items():
			targets: list[tuple[bool, int, int]] = right_headers.get(key, [])
			if len(headers) != len(targets):
				continue
			for (is_head, start, end), (is_target_head, target_start, target_end) in zip(headers, targets):
				if is_head and not is_target_head:
					omitted[0].update(range(start, end))
					omitted[1].update(range(target_start, target_end))
					modifier_heads[target_start] = start
	indices: list[list[int]] = [[idx for idx in range(len(parts)) if idx not in skipped] for parts, skipped in zip(code, omitted)]
	mapping: dict[int, int]|None = (
		token_mapping([src_texts[idx] for idx in indices[0]], [output_texts[idx] for idx in indices[1]], lang)
	)
	if mapping is None:
		# 独立した所属から対応を確定出来ない混在の返戻
		return ["コードの追加と除去の所属を決めれず，コメントのアンカーを照合不能"]
	mapping = {indices[0][start]: indices[1][end] for start, end in mapping.items()}
	inverse: dict[int, int] = {val: key for key, val in mapping.items()}
	# 後続の同じ綴りを補った場合は，次の対応迄の未対応の出現へ右寄せし，原文の後続と区別する
	output_positions: dict[str, list[int]] = {}
	for idx, text in enumerate(output_texts):
		output_positions.setdefault(text, []).append(idx)
	limit: int = len(output_code)
	for src_idx in sorted(mapping, reverse=True):
		target: int = mapping[src_idx]
		positions: list[int] = output_positions[output_texts[target]]
		candidate: int = bisect_left(positions, limit) - 1
		if (moved := positions[candidate] if candidate > -1 and positions[candidate] > target else target) != target:
			del inverse[target]
			mapping[src_idx], inverse[moved] = moved, src_idx
		limit = mapping[src_idx]
	# 片側だけが対応する丸括弧は，除いた物と補った物の綴りが重なっただけの為，対応から除く（語を繰り返して分けた宣言の囲みは，最初の開きと最後の閉じが対応する）
	partners: list[dict[int, int]] = [parenthesis_pairs(texts) for texts in (src_texts, output_texts)]
	openings: dict[int, int] = {end: start for start, end in partners[1].items()}
	for start, end in partners[0].items():
		opening: int = openings.get(mapping.get(end, -1), -1)
		if (
			partners[1].get(mapping.get(start, -1), -1) != mapping.get(end, -1) and
			not (lang == "go" and start and opening > 0 and opening not in inverse and src_texts[start - 1] == output_texts[opening - 1])
		):
			for idx in start, end:
				if idx in mapping:
					del inverse[mapping.pop(idx)]
	# 同期で本文が変わる行内のドキュメントは，両側のコード境界と配置種別で各出現を対応付ける
	doc_boundaries: Counter[tuple[int, int, bool, bool]] = Counter()
	# 同じ行に始まるドキュメントの在る，出力の開き波括弧の位置
	opened_docs: set[int] = set()
	for (start, has_prefix, has_suffix), count in attached_docs.items():
		left: int|None = mapping.get(start - 1) if start else -1
		right: int|None = mapping.get(start) if start < len(src_code) else len(output_code)
		if left is not None and right is not None:
			if has_prefix and not has_suffix and src_code[start - 1].text == "{":
				# 開き波括弧と同じ行に始まる物は，後に定義が続けば其の前の独立行へ移る（整形仕様 8.1.2，8.5.2）
				has_prefix, has_suffix = False, True
				opened_docs.add(left)
			doc_boundaries[left, right, has_prefix, has_suffix] += count
	# 原文の後続トークンをアンカー毎に探さない
	following_tokens: list[int] = [len(src_code)] * (len(src_code) + 1)
	# 残る文の区切も含めた，原文の後続トークン
	kept_tokens: list[int] = list(following_tokens)
	clause_ends: set[int] = clause_terminators(src_code)
	for idx, token in zip(reversed(range(len(src_code))), reversed(src_code)):
		is_anchor: bool = idx in mapping and (token.text not in SEPARATORS or idx in clause_ends)
		following_tokens[idx] = idx if is_anchor else following_tokens[idx + 1]
		kept_tokens[idx] = idx if idx in mapping else kept_tokens[idx + 1]
	blocked: dict[int, int] = blocked_lines(output_code, lang)
	document_heads: tuple[str, ...] = LINE_DOCUMENT_HEADS.get(lang, ())
	wrappers: dict[int, int] = {}
	heads: dict[int, int] = {}
	limits: list[tuple[int, int]] = anchor_limits(src_code, output_code, mapping, following_tokens, modifier_heads, wrappers, heads)
	ordinary: AnchorCandidates = AnchorCandidates()
	documents: AnchorCandidates = AnchorCandidates()
	root_documents: AnchorCandidates = AnchorCandidates()
	inside: dict[str, deque[tuple[int, bool]]] = {}
	ending: dict[str, deque[tuple[int, bool]]] = {}
	line_ranges: dict[int, list[int]] = {}
	for idx, token in enumerate(output_code):
		line_ranges.setdefault(token.line, [idx, idx])[1] = idx
	doc_starts: dict[int, int] = {}
	headers: dict[int, int]
	held_headers: set[int]
	ended_headers: set[int]
	headers, held_headers, ended_headers = header_starts(before, lang)
	literals: dict[int, int] = interpolated_literals(src_code) if lang == "python" else {}
	def document_start(start: int) -> int:
		"""アンカーを見出に含む定義の頭（ドキュメントを置くトークン）を返す
		引数：
			start: 原文のアンカー
		戻値：
			定義の頭（見出の中でなければアンカー自身）
		"""
		if start not in doc_starts:
			# トークンから読む見出と構文木の見出の内，外側の物
			head: int = headers.get(start, start)
			doc_starts[start] = min(documentation_start(src_code, start, template_starts), template_starts.get(head, head))
		# 定義の頭の返戻
		return doc_starts[start]
	def add_document(key: str, anchor: tuple[int, bool]) -> None:
		"""同期するドキュメントの説明として許す置場を登録する
		引数：
			key: 本文の照合キー
			anchor: 原文のアンカーと囲内かの組
		"""
		# 囲みの内側の物は，出力の順に取り出す
		start: int
		is_inside: bool
		start, is_inside = anchor
		if is_inside:
			inside.setdefault(key, deque()).append(anchor)
		elif (head := document_start(start)) in mapping:
			documents.add(key, anchor, mapping[head], mapping[head])
		# 終了
		return
	# 見出の中で後にドキュメントが続くコメントは，統合せずに定義の頭へ原文の順で置ける（整形仕様 8.4.5，8.4.6）
	documented_heads: set[int] = set()
	for start, keys, is_doc in reversed(standalones):
		head: int = document_start(start)
		if head == start:
			continue
		if is_doc:
			documented_heads.add(head)
		elif head in documented_heads and head in mapping:
			for key in keys:
				ordinary.add(key, (start, False), mapping[head], mapping[head])
	for key, starts in remaining.items():
		for anchor in starts:
			start: int = anchor[0]
			# 本体の開きの行は保護した見出の頭から始まる為，其の前か，本体も保護した時の開きの直前だけへ置く（整形仕様 5.4, 8.2, 8.5.4）
			if start in held_headers and headers[start] in mapping:
				for idx in headers[start], start:
					if idx in mapping:
						ordinary.add(key, anchor, mapping[idx], mapping[idx])
				continue
			# 補間の中の物は，リテラルの始まる行の前へ置く（整形仕様 8.2，8.5.4）
			if (literal := mapping.get(literals.get(start, -1))) is not None:
				point: int = line_ranges[output_code[literal].line][0]
				ordinary.add(key, anchor, point, point)
				continue
			# 本体の無い宣言と終端の間の物は，其の宣言の前だけへ置く（整形仕様 8.2，8.4.5）
			if start in ended_headers and (head := document_start(start)) in mapping:
				ordinary.add(key, anchor, mapping[head], mapping[head])
				add_document(key, anchor)
				continue
			# 残る終端・カンマの前の物は，其のトークンの在るコード行の前へ置く（整形仕様 8.2，8.5.4）
			# 補ったトークンと綴りが同じ為，直前のトークンの対応から求め，区切だけの空文は後続の規則に従う
			mark: str = src_code[start].text if 0 < start < len(src_code) else ""
			if mark in {",", ";"} and src_code[start - 1].text != ";":
				end: int = mapping[start - 1] + 1 if start - 1 in mapping else mapping.get(start, len(output_code))
				if end < len(output_code) and output_code[end].text == mark:
					point = line_ranges[output_code[end].line][0]
					ordinary.add(key, anchor, point, point)
					# 終端の前の物は，他の位置を許さない
					if mark == ";":
						add_document(key, anchor)
						continue
			ordinary.add(key, anchor, *limits[start])
			if anchor in root_starts.get(key, ()):
				root_documents.add(key, anchor, 0, 0)
			if start in mapping and start not in wrappers:
				point = heads.get(mapping[start], mapping[start])
				ordinary.add(key, anchor, point, point)
			# 除いたトークンの前の物は，後に続くトークンが行の途中へ来れば，其のコード行の前へ置く（整形仕様 8.2，8.5.4）
			if start not in mapping and start not in wrappers and (next_idx := kept_tokens[start]) in mapping:
				point = line_ranges[output_code[mapping[next_idx]].line][0]
				ordinary.add(key, anchor, point, point)
			if (next_idx := following_tokens[start]) in mapping:
				if blocked.get(line := output_code[mapping[next_idx]].line) in line_ranges:
					ordinary.add(key, anchor, *line_ranges[blocked[line]])
			else:
				ending.setdefault(key, deque()).append(anchor)
			add_document(key, anchor)
	for key, anchor in merged_keys:
		occurrences = remaining.setdefault(key, OrderedDict())
		# 通常の読みの出現と同じ位置の物は，其の出現の許可範囲に含まれる
		if anchor not in occurrences:
			occurrences[anchor] = 1
			add_document(key, anchor)
	ordinary.events.sort()
	documents.events.sort()
	root_documents.events.sort()
	found: list[str] = []
	pos = 0
	for token, keys in zip(after, token_sentence_keys(after, lang)):
		if not token.is_comment:
			pos += 1
			continue
		ordinary.advance(pos)
		documents.advance(pos)
		root_documents.advance(pos)
		# 行の最初のコードの前の行内のドキュメントは，複数の論理行に為ると開始・終端記号を独立行に置く為に其の行の前へ移る（整形仕様 8.5）
		if document_opening(token.text) and (not token.is_standalone or "\n" in token.text):
			if doc_boundaries[
				(
					boundary := (
						pos - 1,
						pos,
						token.has_preceding_text and pos - 1 not in opened_docs,
						token.is_standalone or pos - 1 in opened_docs or
						pos < len(output_code) and output_code[pos].logical_line == token.logical_end_line
					)
				)
			]:
				doc_boundaries[boundary] -= 1
				continue
		for key in keys:
			is_standalone_src: bool = key in standalone_keys
			if not token.is_standalone:
				if is_standalone_src and key not in attached_keys:
					found.append(f"{token.line + 1} 行目の {token.text[:40]}：原文で独立した物が行末・文中へ変わった")
				continue
			starts: OrderedDict[tuple[int, bool], int] = remaining.get(key, empty)
			candidates: list[tuple[int, bool]] = []
			if (anchor := ordinary.first(key, starts)) is not None:
				candidates.append(anchor)
			# 全ての説明を通常コメントの記法で書く言語では，宣言の直前の物がドキュメント
			is_document: bool = bool(document_opening(token.text)) or pos < len(output_code) and output_code[pos].text in document_heads
			root_anchor: tuple[int, bool]|None = root_documents.first(key, starts) if token.text.startswith(("//!", "/*!")) else None
			for anchor in root_anchor, documents.first(key, starts) if is_document else None:
				if anchor is not None:
					candidates.append(anchor)
			for (
				queues,
				is_allowed
			) in (inside, is_document), (ending, pos < len(output_code) and blocked.get(output_code[pos].line) == output_code[pos].line):
				if not is_allowed or key not in queues:
					continue
				queue: deque[tuple[int, bool]] = queues[key]
				while queue and not starts.get(queue[0], 0):
					queue.popleft()
				if queue:
					candidates.append(queue[0])
			if not candidates:
				# 通常コメントの記法のドキュメントへ同期で加える説明の無い項目は，原文の出現に対応しない（整形仕様 8.4.2）
				if is_document and DOCUMENT_MARKUP.fullmatch(comment_body(token.text, lang)):
					continue
				if starts:
					found.append(f"{token.line + 1} 行目の {token.text[:40]}：原文のアンカーの許可範囲へ置かれて居ない")
				elif is_standalone_src:
					found.append(f"{token.line + 1} 行目の {token.text[:40]}：原文の同じ出現を再使用した")
				continue
			matched: tuple[int, bool] = min(candidates)
			starts[matched] -= 1
			if not starts[matched]:
				del starts[matched]
	# 食違の一覧の返戻
	return found

def unclosed_block_mismatches(before: list[Region], after: list[Region]) -> list[str]:
	"""閉じの無い囲みのコメントの開きが入力より増えた物を返す（整形仕様 5.4, 8.5）
	閉じの無い囲みは保護領域の一部で原文の儘写る為，入力より多い物は閉じの脱落である
	領域数 E・トークン数 N に対して O(E+N)
	引数：
		before: 入力の解析済の領域
		after: 出力の解析済の領域
	戻値：
		増えた閉じの無い開きの一覧
	"""
	# 閉じの無い開きの数（コメントとして読まない囲みの開きで始まるトークン）
	def count(parsed: list[Region]) -> int:
		"""閉じの無い囲みの開きの数を返す
		トークン数 N に対して O(N)
		引数：
			parsed: 解析済の領域
		戻値：
			閉じの無い囲みの開きの数
		"""
		# 開きで始まるコメントでないトークンの数の返戻
		return sum(not token.is_comment and token.text.startswith(tuple(BLOCKS)) for tokens, *_ in parsed for token in tokens)
	# 入力より増えた分の返戻
	return [f"閉じの無い囲みのコメントが {count(after) - count(before)} 個増えた"] if count(after) > count(before) else []

def readable_text(data: bytes, lang: str) -> str:
	"""コメントの範囲を言語の処理系と同じく読める様に，デコードして改行を揃えたテキストを返す
	入力のバイト数 B に対して O(B)
	引数：
		data: 入力又は出力
		lang: テストケースの言語
	戻値：
		テキスト
	"""
	# Python は宣言した文字コードで読み，CSS と SCSS は改ページを改行と読む
	encoding: str = "UTF-8"
	if lang == "python":
		# 宣言を読めない場合は UTF-8 と見做す
		with contextlib.suppress(SyntaxError):
			encoding = tokenize.detect_encoding(io.BytesIO(data).readline)[0]
	text: str = data.decode(encoding, errors="replace")
	# 改行を揃えたテキストの返戻
	return text.replace("\f", "\n") if lang in URL_LANGS else text

def plain_key(key: str) -> str:
	"""本文の照合キーから，ディレクティブ記法・XML のタグ・末尾の行コメントの記号を除き，文字参照を読む
	キーの長さ L に対して O(L)
	引数：
		key: 本文の照合キー
	戻値：
		記号を含む本文
	"""
	# ディレクティブ記法は `\0` で本文と分かれる
	return MARKUP_TAG.sub("", unescape(key.rsplit("\0", 1)[-1])).rstrip("/")

def letters(key: str) -> str:
	"""本文の照合キーから記号を除いた文字の並びを返す
	キーの長さ L に対して O(L)
	引数：
		key: 本文の照合キー
	戻値：
		小文字へ揃えた文字と数字の並び
	"""
	# 文字と数字の並びの返戻
	return "".join(char for char in plain_key(key).casefold() if char.isalnum())

def lost_comments(before: list[Region], after: list[Region]) -> list[str]:
	"""本文の文字が出力に残らないか，同じ文字の本文の記号が変わった通常コメントを返す
	統合・分割した本文は，増えた本文の一部と為るか，増えた本文へ分かれる為，残ったと見做す
	キーの総数 K・本文の総文字数 B に対して最悪 O(KB)
	引数：
		before: 入力の解析済の領域
		after: 出力の解析済の領域
	戻値：
		消えたか本文の変わったコメントのテキストの一覧
	"""
	# 本文の増減と，入力の通常コメント毎の本文の収集
	comments: list[tuple[str, list[str]]] = []
	missing: Counter[str] = Counter()
	kept: Counter[str] = Counter()
	ordinary: set[str] = set()
	documents: list[str] = []
	for parsed, total in (before, missing), (after, kept):
		for region in parsed:
			for token, keys in zip(region.tokens, token_sentence_keys(region.tokens, region.lang)):
				total.update(keys)
				is_document: bool = token.is_comment and bool(document_opening(token.text))
				if total is kept and is_document:
					documents.append(re.sub(r"[\s*]+", "", token.text))
				elif total is kept:
					ordinary.update(keys)
				elif total is missing and token.is_comment and not is_document and not token.text.startswith("=begin"):
					comments.append((token.src_text, keys))
	added_keys: list[str] = list((kept - missing).elements())
	added: list[str] = [letters(key) for key in added_keys]
	words: set[str] = {letters(key) for key in kept}
	missing -= kept
	found: list[str] = []
	for text, keys in comments:
		is_lost: bool = False
		for key in keys:
			if not missing[key]:
				continue
			missing[key] -= 1
			body: str = letters(key)
			# 記号だけの本文と，統合の後で除く項目と，タグの一部又は見出としてドキュメントに残る本文を除く
			if not body or PARAMETER_ITEM.match(key) or (key != body or len(key) > 2) and any(key in document for document in documents):
				continue
			# 増えた本文の一部と為った本文
			if (owner := next((idx for idx, part in enumerate(added) if body in part), None)) is not None:
				# 積んだ記号と行の継続を含む本文は，読みが記法に依って変わる為，記号を比べない
				if (other := added_keys[owner]) in ordinary and not text.startswith("////") and not LINE_SPLICE.search(text):
					# 同じ文字の本文の記号の違いと，ディレクティブ記法の崩れ
					is_lost |= (
						added[owner] == body and plain_key(other) != plain_key(key) or "\0" in key and letters(other) == letters(key.replace("\0", ""))
					)
				added[owner] = added[owner].replace(body, "\0", 1)
				continue
			# 増えた本文へ分かれた本文
			for idx, part in enumerate(added):
				if part and part in body:
					body = body.replace(part, "\0", 1)
					added[idx] = ""
			is_lost |= "\0" not in body or any(part and part not in words for part in body.split("\0"))
		if is_lost:
			found.append(text)
	# 消えたコメントの返戻
	return found

def lost_comment_mismatches(before: list[Region], after: list[Region], messages: Sequence[str]) -> list[str]:
	"""落とした事の通知の数を超えて消えた通常コメントを返す（整形仕様 8.6，11.3）
	キーの総数 K・本文の総文字数 B に対して最悪 O(KB)
	引数：
		before: 入力の解析済の領域
		after: 出力の解析済の領域
		messages: 整形の通知
	戻値：
		違反の一覧
	"""
	# 消えたコメントの数と通知の数の照合
	lost: list[str] = lost_comments(before, after)
	noted: int = sum(DROP_NOTICE in line for line in messages)
	# 違反の返戻
	return [f"通知 {noted} 件に対し，{len(lost)} 個のコメントが消えたか，本文が変わった：{', '.join(map(repr, lost[:4]))}"] if len(lost) > noted else []

def anchor_mismatches(before: list[Region], after: list[Region]) -> list[str]:
	"""解析済の領域の独立コメントのアンカーに反する物を列挙する
	領域数 E と各領域の照合費用 A に対して O(EA)
	引数：
		before: 入力の解析済の領域又はトークンの並び
		after: 出力の解析済の領域又はトークンの並び
	戻値：
		領域毎の独立コメントのアンカーの違反の一覧
	"""
	# 型の取得に作用する括弧の保持の照合
	protected: list[str] = [
		"型の取得・推論に作用する括弧が変わった" for source, output in zip(before, after) if source.semantic_parens != output.semantic_parens
	]
	# 地の文へ移ったコメントは本文の字に為り，トークンの列に現れない（整形仕様 5.6，8.6）
	protected += ["地の文の内容が変わった" for source, output in zip(before, after) if source.prose != output.prose]
	# HTML 本体のコメントはソース側に保持する為，埋込の領域だけアンカーのトークンを照合する
	return protected + [
		problem for src_region, output_region in zip(before, after) if src_region.lang != "html" for problem in
		anchor_region_mismatches(src_region.tokens, output_region.tokens, output_region.lang)
	]

def comment_blank_variants(parsed: list[Region], text: str) -> list[bytes]:
	"""コメント内の空の論理行を除いた入力と，重ねた入力を返す
	リテラル・地の文・コメント外の空行と，同じ行のコードは変更しない
	入力長 N・トークンの総長 T に対して O(N+T)
	引数：
		parsed: 元の入力から得たコメントの範囲
		text: 元の入力
	戻値：
		空の論理行を持つ時は２つの変種，其の他は空の列
	"""
	# 独立コメント内の物理行の選択
	# トークンの行番号と同じく LF だけで行を数える（囲みの中の CR は行を分けない）
	lines: list[str] = text.split("\n")
	blanks: set[int] = set()
	for region in parsed:
		if region.lang == "html":
			continue
		for token in region.tokens:
			if not token.is_comment or not token.is_standalone or token.has_preceding_text:
				continue
			rows: list[str] = token.src_text.split("\n")
			for idx, row in enumerate(rows):
				# 改行を表す Unicode エスケープの後に同じ物理行のコードが続く行を除く
				if lines[token.line + idx].strip() != row.strip():
					continue
				# 囲みの開始・終端の行を含めず，本文を持たない行だけを選ぶ
				# TypeScript は `<` の続かない `///` を，本文 `/` の行コメントとして読む（整形仕様 4.2.3）
				symbol: str = r"//!?|#" if region.lang.startswith("typescript") else r"//[/!]?|#"
				if re.fullmatch(rf"[ \t]*(?:{symbol})[ \t\r]*", row) or idx and idx + 1 < len(rows) and re.fullmatch(r"[ \t]*\*?[ \t\r]*", row):
					blanks.add(token.line + idx)
	# 既存の空の論理行の削除・重複だけを行い，入力の内容から変種を作る
	# 空の論理行を持たない時の空の列の返戻
	if not blanks:
		# 空の列の返戻
		return []
	# 空の論理行を除いた入力と重ねた入力の返戻
	return [
		"\n".join(line for idx, line in enumerate(lines) if idx not in blanks).encode(),
		"\n".join(line for idx, line in enumerate(lines) for _ in range(2 if idx in blanks else 1)).encode()
	]

class Case(NamedTuple):
	"""１つのテストケースと変種の整形の結果"""

	path: Path # 入力のパス
	text: bytes # 入力
	rounds: list[tuple[Formatted, Formatted]] # 行幅の順の１巡目と２巡目の結果
	padded: Formatted # 各行末へ空白とタブを足した変種の結果

def format_options(width: str) -> tuple[str, ...]:
	"""警告を省いて指定した行幅で整形する実引数を返す
	O(1)
	引数：
		width: 整形の行幅
	戻値：
		フォーマッターの実引数
	"""
	# 実引数の返戻
	return "--no-lint", "--chars", width

def format_cases(binary: str, sources: list[Path], lang: str) -> list[Case]:
	"""言語の同じテストケースを，各行幅での２巡と，各行末へ空白とタブを足した変種で整形する
	入出力の総バイト数 B とフォーマッターの実行時間 T に対して O(B+T)
	引数：
		binary: フォーマッターの実行ファイル
		sources: 言語の同じ入力のパス
		lang: テストケースの言語
	戻値：
		テストケース毎の整形の結果
	送出例外：
		OSError: 参照するファイルの読書き又は子プロセスの起動が失敗する場合
	"""
	# 各行幅での２巡と変種の整形
	texts: list[bytes] = [src.read_bytes() for src in sources]
	rounds: list[list[tuple[Formatted, Formatted]]] = [[] for _ in sources]
	for width in WIDE, *WIDTHS:
		first: list[Formatted] = format_batch(binary, texts, lang, format_options(width))
		second: list[Formatted] = format_batch(binary, [result.output for result in first], lang, format_options(width))
		for case, pair in zip(rounds, zip(first, second)):
			case.append(pair)
	padded: list[Formatted] = format_batch(
		binary,
		[b"\n".join(line + SUFFIX if line else line for line in text.split(b"\n")) for text in texts],
		lang,
		("--no-lint",)
	)
	# テストケース毎の結果の返戻
	return list(map(Case, sources, texts, rounds, padded))

def inspect(binary: str, case: Case) -> tuple[int, list[str]]:
	"""テストケースの変種の整形の結果を調べ，比べた幅の数と違反を返す
	フォーマッターの実行時間の和 T と各検査の実行時間の和 V に対して O(T+V)
	引数：
		binary: フォーマッターの実行ファイル
		case: テストケースと整形の結果
	戻値：
		比較した幅の数と違反の一覧
	送出例外：
		OSError: 参照するファイルの読書き又は子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
		RuntimeError: リテラルの解析又は原文との対応付が失敗する場合
		ValueError: パーサーの出力が不正な場合
		json.JSONDecodeError: パーサーのノード値が有効な JSON でない場合
	"""
	# 原文と期待出力の注記配置の照合
	src: Path = case.path
	lang: str = src.parent.name
	original: str = case.text.decode(errors="replace")
	before: list[Region] = regions(original, lang)
	source: str = readable_text(case.text, lang)
	readable_before: list[Region] = before if source == original else regions(source, lang)
	checked: int = 0
	expected_data: bytes = src.with_suffix(".out").read_bytes()
	inspected: set[bytes] = {expected_data}
	expected: str = expected_data.decode(errors="replace")
	expected_regions: list[Region] = mark_held(regions(expected, lang), expected, lang)
	problems: list[str] = [
		f"期待する出力の{problem}" for problem in
		depth_mismatches(expected_regions, expected) + separator_mismatches(expected_regions, before) +
		separator_record_mismatches(before, expected_regions) + anchor_mismatches(before, expected_regions) +
		unclosed_block_mismatches(before, expected_regions) + lost_comment_mismatches(
			readable_before,
			expected_regions if source == original else regions(readable_text(expected_data, lang), lang),
			case.rounds[0][0].messages
		)
	]
	# コメントが空の論理行を持つ入力では，其の有無への非依存も照合する
	variants: list[bytes] = comment_blank_variants(before, original)
	# 各行幅での冪等性と注記配置の照合
	for width, (first, second) in zip((WIDE, *WIDTHS), case.rounds):
		others: list[Formatted] = format_batch(binary, variants, lang, format_options(width)) if variants else []
		# 見送は原文を返して一致として通る為，通知で区別する
		if refused := [
			line for result in (first, *others, second) for line in result.messages if line.startswith(("Error: ", "[skip]"))
		]:
			problems.append(f"幅 {width} で整形を拒否：{refused[0]}")
			continue
		checked += 1
		# 部分整形は読めない領域と同期を止めた定義の空の論理行を原文の儘保つ為，比べない（整形仕様 5.4）
		is_partial: bool = any("formatting is partial" in line for line in first.messages)
		if not is_partial and any(result.output != first.output for result in others):
			problems.append(f"幅 {width} でコメント内の空の論理行の有無に依って出力が異なる")
		if second.output != first.output:
			problems.append(f"幅 {width} で２巡目が１巡目と異なる")
		# 既に照合した出力と同じ物は判定も同じに為る為，照合し直さない
		if first.output in inspected:
			continue
		inspected.add(first.output)
		output: str = first.output.decode(errors="replace")
		output_regions: list[Region] = mark_held(regions(output, lang), output, lang)
		problems += [
			f"幅 {width} の{problem}" for problem in depth_mismatches(output_regions, output) + separator_mismatches(output_regions, before) +
			separator_record_mismatches(before, output_regions) + anchor_mismatches(before, output_regions) +
			unclosed_block_mismatches(before, output_regions) + lost_comment_mismatches(
				readable_before,
				output_regions if source == original else regions(readable_text(first.output, lang), lang),
				first.messages
			)
		]
	# 行末の空白で読めなく為る入力（ヒアドキュメントの終端・継続行等）が在る為，見送は許して失敗だけを報告する
	problems += [f"各行の末尾へ空白とタブを足すと整形に失敗：{line}" for line in case.padded.messages if line.startswith("Error: ")]
	# 比べた幅の数と違反の返戻
	return checked, problems

def inspect_group(binary: str, sources: list[Path]) -> tuple[int, list[str]]:
	"""言語の同じテストケースを整形して調べ，比べた幅の数と，入力のパスを付けた違反を返す
	フォーマッターの実行時間の和 T と各検査の実行時間の和 V に対して O(T+V)
	引数：
		binary: フォーマッターの実行ファイル
		sources: 入力のパス
	戻値：
		比較した幅の数と違反の一覧
	送出例外：
		OSError: 参照するファイルの読書き又は子プロセスの起動が失敗する場合
		RuntimeError: リテラルの解析又は原文との対応付が失敗する場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
		ValueError: パーサーの出力が不正な場合
		json.JSONDecodeError: パーサーのノード値が有効な JSON でない場合
	"""
	# テストケース毎の結果の集計
	checked: int = 0
	found: list[str] = []
	for case in format_cases(binary, sources, sources[0].parent.name):
		widths, problems = inspect(binary, case)
		checked += widths
		found += [f"{case.path.relative_to(ROOT)}: {problem}" for problem in problems]
	# 集計の返戻
	return checked, found

def self_check() -> list[str]:
	"""手書の正誤対でコメント検査の誤検出と見逃を返す
	フォーマッターの出力でなく，条文から定めた分類・深さ・区切と照合する
	正誤対の数 F・１対の最大検査費用 P に対して O(FP)
	戻値：
		分類・深さ・区切が期待と食い違う正誤対の一覧
	送出例外：
		OSError: 仕様の読込又はパーサーの起動が失敗する場合
		UnicodeDecodeError: 仕様を指定の文字コードで読めない場合
		StopIteration: 通知の契約の行が仕様に無い場合
		RuntimeError: リテラルの解析又は原文との対応付が失敗する場合
		ValueError: パーサーの出力が不正な場合
		json.JSONDecodeError: パーサーのノード値が有効な JSON でない場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 独立した正誤対の準備
	found: list[str] = []
	# 変種の期待も手で定め，コメント外の空行と値を保つ事を確かめる
	for language, source, expected in (
		("cpp", "/** A\n *\n * B\n */\nint x;\n", [b"/** A\n * B\n */\nint x;\n", b"/** A\n *\n *\n * B\n */\nint x;\n"]),
		# インデントのコード例の前の空行と，囲みのコード例の中の空行も空のコメント行として除く（整形仕様 8.3）
		(
			"cpp",
			"/** A\n *\n *     b();\n */\nint x;\n",
			[b"/** A\n *     b();\n */\nint x;\n", b"/** A\n *\n *\n *     b();\n */\nint x;\n"]
		),
		(
			"cpp",
			"/** A\n * ```\n * b();\n *\n * c();\n * ```\n */\nint x;\n",
			[b"/** A\n * ```\n * b();\n * c();\n * ```\n */\nint x;\n", b"/** A\n * ```\n * b();\n *\n *\n * c();\n * ```\n */\nint x;\n"]
		),
		(
			"go",
			"package p\n\n// A\n//\n// B\ntype T int\n",
			[b"package p\n\n// A\n// B\ntype T int\n", b"package p\n\n// A\n//\n//\n// B\ntype T int\n"]
		),
		("rust", "//! A\n//!\n//! B\nstruct T;\n", [b"//! A\n//! B\nstruct T;\n", b"//! A\n//!\n//!\n//! B\nstruct T;\n"]),
		(
			"ruby",
			"=begin\nA\n\nB\n=end\nclass C end\n",
			[b"=begin\nA\nB\n=end\nclass C end\n", b"=begin\nA\n\n\nB\n=end\nclass C end\n"]
		),
		("python", "value = \"\"\"A\n\nB\"\"\"\n", []),
		("html", "<!-- A\n\nB -->\n<p>C</p>\n", [])
	):
		if comment_blank_variants(regions(source, language), source) != expected:
			found.append(f"空の論理行の変種が手期待と異なる：{language}")
	# 宣言子を式と誤認せず，型の取得と未確定のマクロの式の括弧は保つ
	for source, output, is_allowed in (
		("void f(){int (first), (second);}", "void f(){int first;int second;}", True),
		(
			"using T=int;void f(){T *p,(value),(array)[2],(*fp)(int);}",
			"using T=int;void f(){T *p;T value;T array[2];T (*fp)(int);}",
			True
		),
		("int value;decltype((value)) ref=value;", "int value;decltype(value) ref=value;", False),
		("int value;decltype(auto) f(){return (value);}", "int value;decltype(auto) f(){return value;}", False),
		("void f(){RAW_CALL((1+2));}", "void f(){RAW_CALL(1+2);}", True),
		("void f(){g((a<b),(a<b),(c>d));}", "void f(){g((a<b),(a<b),c>d);}", True),
		("void f(){G((a<b),(a<b),(c>d));}", "void f(){G((a<b),(a<b),c>d);}", True),
		("void f(){G((a<b),(a<b),(c>d));}", "void f(){G(a<b,a<b,c>d);}", False),
		("void f(){g((a<b),h(c>d));}", "void f(){g(a<b,h(c>d));}", True),
		("void f(){g((1<b),(c>d));}", "void f(){g(1<b,c>d);}", True),
		("void f(){g((h()<b),(c>d));}", "void f(){g(h()<b,c>d);}", True),
		("#define lower(x) x\nvoid f(){lower((1+2));}", "#define lower(x) x\nvoid f(){lower(1+2);}", False),
		(
			"#define lower(x) x\n#define UPPER lower\nvoid f(){UPPER((1+2));}",
			"#define lower(x) x\n#define UPPER lower\nvoid f(){UPPER(1+2);}",
			False
		),
		(
			"#define lower(x) x\n#define UPPER lower\n#undef lower\nvoid f(){UPPER((1+2));}",
			"#define lower(x) x\n#define UPPER lower\n#undef lower\nvoid f(){UPPER(1+2);}",
			True
		),
		("#define CALL Handler\nvoid f(){CALL((1+2));}", "#define CALL Handler\nvoid f(){CALL(1+2);}", True),
		("#include \"unread.h\"\nvoid f(){lower((1));}", "#include \"unread.h\"\nvoid f(){lower(1);}", False),
		(
			"#include \"unread.h\"\n#undef lower\nvoid f(){lower((1));}",
			"#include \"unread.h\"\n#undef lower\nvoid f(){lower(1);}",
			True
		),
		("#define lower(x) x\nvoid f(){(lower)((1+2));}", "#define lower(x) x\nvoid f(){(lower)(1+2);}", True),
		(
			"#include \"unread.h\"\n#undef CALL\nvoid f(){Api::CALL((1+2));}",
			"#include \"unread.h\"\n#undef CALL\nvoid f(){Api::CALL(1+2);}",
			True
		),
		("#define VALUE a+b\nint f(){return 2*(VALUE);}", "#define VALUE a+b\nint f(){return 2*VALUE;}", False),
		("using T=int;void f(int T){T*(value);}", "using T=int;void f(int T){T*value;}", False)
	):
		if (cpp_semantic_parens(source) == cpp_semantic_parens(output)) != is_allowed:
			found.append("宣言子と意味を持つ式の括弧を混同した：" + source)
	# ライフタイム・ラベルの単引用符で，後続のコメントと前置区切の記録を隠さない
	source: str = "// café's result. Next.\nint First;\nint Second;\n"
	correct: str = "// café's result\n// Next\nint First;\nint Second;\n"
	wrong: str = "// café's result\nint First;\n// Next\nint Second;\n"
	before: list[Region] = regions(source, "cpp")
	if anchor_mismatches(before, regions(correct, "cpp")) or separator_record_mismatches(before, regions(correct, "cpp")):
		found.append("英数字のアポストロフィから分けた文の正しいアンカーを拒んだ")
	if not anchor_mismatches(before, regions(wrong, "cpp")):
		found.append("英数字のアポストロフィから分けた文の別のアンカーへの移動を見逃した")
	for source in (
		"fn f<'a>() { // it's kept\n}\n",
		"fn f<'a: 'b, 'b>() { // it's kept\n}\n",
		"fn f(x: &'static i32) { // it's kept\n}\n",
		"fn f(x: &'_ i32) { // it's kept\n}\n",
		"fn f() { 'outer: loop { // it's kept\nbreak 'outer; } }\n"
	):
		before: list[Region] = regions(source.replace(" //", "   //"), "rust")
		after: list[Region] = regions(source, "rust")
		wrong: list[Region] = regions(source.replace(" //", "\t\t //"), "rust")
		if (
			[token.text for region in before for token in region.tokens if token.is_comment] != ["// it's kept"] or
			separator_mismatches(after) or separator_record_mismatches(before, after) or len(separator_mismatches(wrong)) != 1 or
			len(separator_record_mismatches(before, wrong)) != 1
		):
			found.append(f"Rust: ライフタイム・ラベル後のコメント又は前置区切を読違えた：{source!r}")
	# マクロ内も後続のトークンの行へ置き，外へ移したコメントを許さない
	source: str = "m!(\n\t// value\n\tx\n);\n"
	output: str = "// value\nm!(\n\tx\n);\n"
	if blocked_lines(lex(source, "rust"), "rust") or not anchor_mismatches(regions(source, "rust"), regions(output, "rust")):
		found.append("Rust のマクロ内のアンカーを逐語領域として見逃した")
	# マクロのトークン列の中のドキュメントコメントは，照合に使うトークンで，配置を照らすコメントでない（整形仕様 5.6）
	source: str = "/// value\nmacro_rules! m { () => {\n/// value\nx // note\n}; }\n"
	if [token.text for token in lex(source, "rust") if token.is_comment] != ["/// value", "// note"]:
		found.append("Rust のマクロ内のドキュメントコメントのトークンをコメントと読違えた")
	# 内側ドキュメントは確定した説明対象にだけ同期する
	for source, output, should_accept in (
		("//! crate\nfn f() {}\n", "/*! crate */\nfn f() {}\n", True),
		("mod m {\n//! module\nfn f() {}\n}\n", "/*! module */\nmod m {\nfn f() {}\n}\n", False)
	):
		if bool(anchor_mismatches(regions(source, "rust"), regions(output, "rust"))) == should_accept:
			found.append("内側ドキュメントの説明対象をアンカーに反映出来なかった")
	# 同じ行の複数のライフタイム間も，コメントだけを記録する
	source: str = "struct S<'a /* keep */, 'b> { x: &'a i32, y: &'b i32 }\n"
	if [token.text for token in lex(source, "rust") if token.is_comment] != ["/* keep */"]:
		found.append("Rust: ライフタイム仮引数間のブロックコメントを読違えた")
	# 文字・バイト文字と其のエスケープは，ライフタイムの扱いでも分割しない
	for literal in "'/'", "'\\\"'", "'\\''", "'\\\\'", "'\\n'", "'\\u{1_f600}'", "'\\x2f'", "'a'", "'語'":
		for prefix in ("", "b") if literal != "'語'" and "u{" not in literal else ("",):
			source = "fn f() { let x = " + prefix + literal + "; // it's kept\n}\n"
			tokens: list[Token] = lex(source, "rust")
			if literal not in [token.text for token in tokens] or [token.text for token in tokens if token.is_comment] != ["// it's kept"]:
				found.append(f"Rust: 文字リテラルと後続のコメントを読違えた：{literal!r}")
	if match_rust_char_literal(literal := "'\\x80'", 0) is not None or match_rust_char_literal("b" + literal, 1) is None:
		found.append(f"Rust: 文字とバイト文字の１６進エスケープの範囲を混同した：{literal!r}")
	for literal in "'語'", "'\\u{2f}'":
		if match_rust_char_literal("b" + literal, 1) is not None:
			found.append(f"Rust: バイト文字へ Unicode の字又はエスケープを取り込んだ：{literal!r}")
	# 条文の文区切と句点除去の期待を，初回の変換及び再読取で照合する
	for lang in "css", "scss":
		for text in r".x{background:url(a//b)}", r".x{background:u\72l(a//b)}", r"$m:(x:url(a//b));", r"$m:(x:u\72l(a//b));":
			if any(token.is_comment for region in regions(text, lang) for token in region.tokens):
				found.append("引用符の無い URL の本文をコメントと誤認した")
	# SCSS の補間を持つ URL も，斜線と補間の内部の括弧を本文として読む
	for text in r".x{src:URL(//cdn/#{$img}/x.woff2);}", r".x{src:url(//cdn/#{f(1)}/x.woff2);}":
		if any(token.is_comment for region in regions(text, "scss") for token in region.tokens):
			found.append("補間を持つ URL の本文をコメントと誤認した")
	for body, expected in LOGICAL_LINE_CASES:
		if tuple(logical_lines(body)) != expected or tuple(logical_lines("\n".join(expected))) != expected:
			found.append(f"文区切・句点除去が条文と違う：{body!r}")
	# ドキュメントのタグの中は文区切・句点除去をせず，通常コメントの `<`，`>` は本文の字とする（整形仕様 8.3.3，8.3.4）
	for body, expected in ("<b x. y>z. Next", ("<b x. y>z", "Next")), ("a \"<b x. y>\" c", ("a \"<b x. y>\" c",)):
		if tuple(logical_lines(body, reads_tags=True)) != expected:
			found.append(f"ドキュメントのタグの文区切・句点除去が条文と違う：{body!r}")
	# 形式が読む文字参照は表す字で判定し，参照の字は除かず変えない（整形仕様 8.3.2）
	for body, references, expected in (
		(".&#65311;乙", "html", (".&#65311;", "乙")),
		("&#65311;乙", "html", ("&#65311;乙",)),
		("甲&#12290;乙", "html", ("甲&#12290;乙",)),
		("甲&#46;乙", "html", ("甲&#46;乙",)),
		("&#46;。乙", "html", ("&#46;", "乙")),
		("&#65311;,b", "html", ("&#65311;,", "b")),
		(".&#12290;乙", "html", (".&#12290;乙",)),
		("「。&#46;」甲", "html", ("「。&#46;」甲",)),
		("(a。&#46;b)", "html", ("(a&#46;b)",)),
		("（&#30002;。a）", "html", ("（&#30002; a）",)),
		# 隣り合うと Markdown のエスケープ・クォートのエスケープに為る２字（整形仕様 8.3.2 の離す２字）
		("(a\\。&#65292;b)", "markdown", ("(a\\ &#65292;b)",)),
		("(a\\。&#65292;b)", "html", ("(a\\&#65292;b)",)),
		("(a\\\\。&#65292;b)", "markdown", ("(a\\\\&#65292;b)",)),
		("(a\\。&rdquo;)", "html", ("(a\\ &rdquo;)",)),
		("(a\\。)", "markdown", ("(a\\ )",)),
		("(a\\。)", "html", ("(a\\)",)),
		("甲&#65311;乙", "doxygen", ("甲&#65311;乙",)),
		(".？乙", "", (".？", "乙")),
		(".，乙", "", (".，乙",)),
		(".。.乙", "", (".乙",)),
		(". 乙", "", ("乙",))
	):
		if tuple(logical_lines(body, True, references=references)) != expected:
			found.append(f"文字参照の文区切が条文と違う：{body!r}")
	# 記法・配置に依らず同じ論理行を識別し，ブロックコメントの終端を囲みの閉じと混同しない
	for body, expected in (
		("// Read. Return.", ("Read", "Return")),
		("// `f(a,b)`", ("`f(a,b)`",)),
		("// `f(ab)`", ("`f(ab)`",)),
		("// `a b`", ("`a b`",)),
		("// `ab`", ("`ab`",)),
		("/**\n * ```\n * f(a, b)\n * ```\n */", ("```", "f(a, b)", "```")),
		("// (処理.. 続行.)", ("(処理続行)",)),
		("/** {@link A 処理.. 続行.} */", ("{@linkA処理続行}",)),
		("// Read.. 続行", ("Read", "続行")),
		("//!doxygenStays", ("doxygenStays",)),
		("///doxygenStays", ("doxygenStays",)),
		("/*!doxygenStays*/", ("doxygenStays",)),
		("// !doxygenStays", ("doxygenStays",)),
		("/*! !doxygenStays */", ("doxygenStays",)),
		("/* Read. Return. */", ("Read", "Return")),
		("/** Read. Return. */", ("Read", "Return")),
		# 入力の論理行を始めるタグの見出（仮引数のタグは仮引数名迄）の後は本文の頭で，文区切で行頭に為るタグの後は本文の頭でない（整形仕様 8.3.4）
		("/** @param value 1. First choice. */", ("@paramvalue1.Firstchoice",)),
		("/** @return 2. Second. Next. */", ("@return2.Second", "Next")),
		("/** Doc. @param v 1. First. */", ("Doc", "@paramv1", "First")),
		("/** (Doc. @param v 1. First.) */", ("(Doc@paramv1First)",)),
		("// Doc. @param v 1. First.", ("Doc", "@paramv1", "First")),
		("<!-- Read. Return. -->", ("Read", "Return")),
		("/* Read.Next */", ("Read.Next",)),
		("/**\n * ```\n * x.y!\n *\n * ```\n */", ("```", "x.y!", "```")),
		("/** <summary data=\"/>\">First</summary> */", ("First",)),
		("/** <summary data='/>'>Second</summary> */", ("Second",)),
		("/**\n * <summary data=\"a\n * >b\">First</summary>\n */", ("First",)),
		("/**\n * <summary data='a\n * >b'>Second</summary>\n */", ("Second",)),
		("/** <summary data=\"`x` <y>\">First</summary> */", ("First",)),
		("/** `<summary data=\"/>\">` */", ("`<summary data=\"/>\">`",)),
		("/** <summary data=\"/ >\" /> */", ())
	):
		if tuple(sentence_keys(body)) != expected:
			found.append(f"記法の異なる本文の論理行が条文と違う：{body!r}")
	# C 系の前のメンバーのドキュメントの頭は記号の一部で，後の区切子は論理行の頭に在る（整形仕様 8.3.2，8.5，他の言語の `<` は本文の字）
	for lang, body, expected in (
		("c", "//!< ; a", ("a",)),
		("cpp", "/**< :, b */", ("b",)),
		("c", "//!< 1. a", ("1.a",)),
		("c", "///< ///< 1. a", ("1", "a")),
		("rust", "//!< ; a", ("<;a",))
	):
		if tuple(sentence_keys(body, lang)) != expected:
			found.append(f"{lang}: 前のメンバーのドキュメントの頭の読みが条文と違う：{body!r}")
	# 本文の頭の `*`・`#`・`<` は本文の字とし，其の言語の行形式の記号と，揃った継続行の装飾だけを除く（整形仕様 8.3，8.5）
	for lang, body, expected in (
		("go", "// *ptr", ("*ptr",)),
		("go", "// #alpha", ("#alpha",)),
		("go", "// < x", ("<x",)),
		("go", "// // b", ("b",)),
		("go", "// a! < x", ("a!", "<x")),
		("c", "//!< b //!< c", ("b", "c")),
		("c", "// a //! < x", ("a", "<x")),
		("c", "// a//! < x", ("a//!", "<x")),
		("c", "// a//!< x", ("a//!", "<x")),
		("c", "// é//!< x", ("é//!", "<x")),
		("c", "// é //!< x", ("é", "x")),
		("c", "// あ．//!< x", ("あ", "x")),
		("c", "// あ//", ("あ//",)),
		("c", "// `a //!< x`", ("`a //!< x`",)),
		("python", "# a //! < x", ("a//!", "<x")),
		("php", "// # a", ("a",)),
		("ruby", "# // a", ("//a",)),
		("python", "# *a", ("*a",)),
		("css", "/* #a */", ("#a",)),
		("go", "/* a\n * b\n *c\n */", ("a", "b", "c")),
		("go", "/* a\n *b\n * c\n */", ("a", "*b", "*c")),
		("go", "/* a\n * b\n c\n */", ("a", "*b", "c")),
		("go", "/*line b\n * c */", ("b", "c")),
		("c", "/** a **/", ("a",)),
		("c", "/* a **/", ("a*",)),
		("c", "/**\n * a\n *****\n */", ("a", "****")),
		("cpp", "/**\n *\u3000*a\n *\t**b\n */", ("*a", "**b")),
		("java", "/** a\n ** b\n c\n */", ("a", "b", "c")),
		("cpp", "/** a\n*p\n**q\n*/", ("a", "*p", "**q")),
		("php", "/** a\n * *b\n c\n */", ("a", "*b", "c")),
		("rust", "/** a\n * b\n c\n */", ("a", "*b", "c"))
	):
		if tuple(sentence_keys(body, lang)) != expected:
			found.append(f"{lang}: 本文の頭の記号と装飾の読みが条文と違う：{body!r} {sentence_keys(body, lang)!r}")
	# 通常の値と補間・専用記法を区別する
	for lang, left, right, is_equal in (
		("ruby", "'value'", "\"value\"", True),
		("ruby", "'#{x}'", "\"#{x}\"", False),
		("ruby", "'#@x'", "\"#@x\"", False),
		("ruby", "'#$x'", "\"#$x\"", False),
		("php", "'$x'", "\"$x\"", False),
		("javascript", "'a'", "\"b\"", False),
		("cpp", "'a'", "\"a\"", False),
		("rust", "r#\"a\"#", "\"a\"", False)
	):
		if (quoted_key(left, lang) == quoted_key(right, lang)) != is_equal:
			found.append(f"{lang}: 値又は補間の異なる引用符を同じキーにした")
	# 所属の無い反復の混在は，最長一致の推測をせず照合不能とする
	for count in 1, 16, 1024:
		for prefix, suffix in ([], []), (["begin"], ["end"]):
			if token_mapping(prefix + ["a", "b"] * count + suffix, prefix + ["b", "a"] * count + suffix) is not None:
				found.append("所属の無い反復の混在を推測で対応付けた")
	for count in 16, 1024:
		left: list[str] = ["function", "f", "(", ")", "{"] + ["a", "(", ")", ";", "b", "(", ")", ";"] * count + ["}"]
		if token_mapping(
			left,
			right := ["function", "f", "(", ")", "{"] + ["b", "(", ")", ";", "a", "(", ")", ";"] * count + ["return", ";", "}"],
			"javascript"
		) is not None:
			found.append("同じ所属内の反復の並替を返戻の補完と誤認した")
	# 右側の同じトークンを補った時も，元の後続と補完した物を区別する
	for before, after, expected in (
		(["x", ";"], ["x", ";", "x", ";"], {0: 2, 1: 3}),
		(["x", ";"], ["return", "x", ";"], {0: 1, 1: 2}),
		(["x", ";"], ["x"], None)
	):
		if subsequence_mapping(before, after) != expected:
			found.append("補完だけのトークン列の原文順又は右端の対応が違う")
	for output, expected in ("x();\t// same\ny(); // same\n", 0), ("x();\t// same\ny();\t// same\n", 1):
		before = regions("x();\t// same\ny(); // same\n", "c")
		if len(separator_record_mismatches(before, regions(output, "c"))) != expected:
			found.append("同じ本文の前置区切の出現を再使用した")
	for source, output, expected in (
		("// same\nx();\n", "return;\n// same\nx();\n", 0),
		("// same\nx();\n", "// same\nreturn;\nx();\n", 1),
		("return;\n// same\nx();\n", "// same\nx();\n", 0),
		("// same\nx();\n// same\ny();\n", "// same\n// same\nx();\ny();\n", 1),
		("x(); /* k\n*/ // n\ny();\n", "x(); // k // n\ny();\n", 0),
		("x();\n/* k\n*/ // n\ny();\n", "x(); // k // n\ny();\n", 2)
	):
		if len(anchor_mismatches(regions(source, "c"), regions(output, "c"))) != expected:
			found.append("アンカーの許可範囲又は原文順の消費が違う")
	# 型引数付の要素を閉じた後は別の要素の開始行を使い，前の宣言への移動を許さない
	for markup_type in "T", "Array<(x: T) => {value: U}>":
		prefix: str = f"const first = <A<{markup_type}> p={{1}} />;\n"
		for markup_source, markup_output in (
			("<B p={[1,\n// note\n2]} />", "<B\n\tp={[1, 2]}\n/>"),
			("<B p={f(1,\n// note\n2)} />", "<B\n\tp={f(1, 2)}\n/>"),
			("<B p={{a: 1,\n// note\nb: 2}} />", "<B\n\tp={{a: 1, b: 2}}\n/>"),
			("<B p={<C p={1\n// note\n} />} />", "<B\n\tp={<C p={1} />}\n/>"),
			("<><B p={1\n// note\n} /></>", "<>\n\t<B p={1} />\n</>")
		):
			source: str = prefix + "const second = " + markup_source + ";\n"
			output: str = prefix + "const second =\n// note\n" + markup_output + ";\n"
			wrong: str = "// note\n" + prefix + "const second =\n" + markup_output + ";\n"
			if anchor_mismatches(regions(source, "typescriptreact"), regions(output, "typescriptreact")):
				found.append("型引数付の JSX の後の要素の前への移動を拒んだ")
			if not anchor_mismatches(regions(source, "typescriptreact"), regions(wrong, "typescriptreact")):
				found.append("型引数付の JSX の前の宣言への移動を見逃した")
		# 属性の式の内部に安全なコード行が在れば，其の行をアンカーとし，要素の前へ遡らない
		for inner_source, inner_output in (
			("[1,\n// note\n2]", "[\n\t\t1,\n\t\t// note\n\t\t2\n\t]"),
			("f(1,\n// note\n2)", "f(\n\t\t1,\n\t\t// note\n\t\t2\n\t)"),
			("{a:1,\n// note\nb:2}", "{\n\t\ta:1,\n\t\t// note\n\t\tb:2\n\t}")
		):
			source = prefix + "const second = <B p={" + inner_source + "} />;\n"
			output = prefix + "const second =\n<B\n\tp={\n\t" + inner_output + "\n\t}\n/>;\n"
			wrong = output.replace("const second =\n", "const second =\n// note\n").replace("\t\t// note\n", "")
			if anchor_mismatches(regions(source, "typescriptreact"), regions(output, "typescriptreact")):
				found.append("属性の式の内部の安全なコード行のアンカーを拒んだ")
			if not anchor_mismatches(regions(source, "typescriptreact"), regions(wrong, "typescriptreact")):
				found.append("属性の式の内部の安全な行から要素の前へ移したコメントを見逃した")
		# 要素を閉じた後の通常コードは差込禁止領域でなく，後続のコード行へ置く
		for markup_lang in MARKUP_LANGS:
			code_prefix: str = prefix if markup_lang == "typescriptreact" else "const first = <A p={1} />;\n"
			source = code_prefix + "g();\n// note\nh();\n"
			if anchor_mismatches(regions(source, markup_lang), regions(source, markup_lang)):
				found.append("型引数付の JSX の後の通常コードのアンカーを拒んだ")
			if not anchor_mismatches(regions(source, markup_lang), regions("// note\n" + code_prefix + "g();\nh();\n", markup_lang)):
				found.append("閉じた JSX の前へ移した通常コードのコメントを見逃した")
	# 同期した本文を他の独立コメントの出現と混同せず，行内の種別と両側の境界を保つ
	prefix: str = "/** @return 値 */\nint other(){return 0;}\n"
	for label, source, output, is_allowed in (
		("行頭の文中ドキュメント", "/** @returns 値 */ int f(){return 1;}", "/** @return 値 */ int f(){return 1;}", True),
		("見出内のドキュメント", "int /** @returns 値 */ f(){return 1;}", "int /** @return 値 */ f(){return 1;}", True),
		("行末のドキュメント", "int f() /** @returns 値 */\n{return 1;}", "int f() /** @return 値 */\n{return 1;}", True),
		("複数行の文中ドキュメント", "/**\n * @returns 値\n */ int f(){return 1;}", "/**\n * @return 値\n */ int f(){return 1;}", True),
		(
			"同じ境界の複数の出現",
			"int /** @returns 値 */ /** @returns 値 */ f(){return 1;}",
			"int /** @return 値 */ /** @return 値 */ f(){return 1;}",
			True
		),
		("独立から文中への移動", "/** @return 値 */\nint f(){return 1;}", "/** @return 値 */ int f(){return 1;}", False),
		("独立から行末への移動", "/** @return 値 */\nint f(){return 1;}", "int f(){return 1;} /** @return 値 */", False),
		("別の境界への移動", "/** @returns 値 */ int f(){return 1;}", "int /** @return 値 */ f(){return 1;}", False),
		("同じ境界で行頭を変更", "int\n/** @returns 値 */ f(){return 1;}", "int /** @return 値 */ f(){return 1;}", False),
		("同じ境界で後続コード行を変更", "int /** @returns 値 */ f(){return 1;}", "int /** @return 値 */\nf(){return 1;}", False),
		("通常コメントを同期扱いにしない", "/* @returns 値 */ int f(){return 1;}", "/** @return 値 */ int f(){return 1;}", False),
		("同じ境界の出現を再使用", "int /** @returns 値 */ f(){return 1;}", "int /** @return 値 */ /** @return 値 */ f(){return 1;}", False),
		(
			"別の宣言への移動",
			"/** @returns 値 */ int f(){return 1;}\nint g(){return 2;}",
			"int f(){return 1;}\n/** @return 値 */ int g(){return 2;}",
			False
		)
	):
		if bool(problems := anchor_mismatches(regions(prefix + source, "cpp"), regions(prefix + output, "cpp"))) == is_allowed:
			found.append("同期した文中ドキュメントの配置：" + label)
	# 記法の正規化で異なる項目を混同せず，重複した説明は消費済として検出する
	for lang, source, output in (
		(
			"javascript",
			"/** Summary\n * @arg {{x: number}} o Options\n */\nfunction f(o){}\n",
			"/** Summary\n * @param {{x: number}} o Options\n */\nfunction f(o){}\n"
		),
		(
			"javascript",
			"/** Summary\n * @returns {{x: number}}\n */\nfunction f(){}\n",
			"/** Summary\n * @return {{x: number}}\n */\nfunction f(){}\n"
		),
		(
			"swift",
			"/** Summary\n * - Parameters:\n *   - 数: Value\n */\nfunc f(数: Int){}\n",
			"/** Summary\n * - Parameter 数: Value\n */\nfunc f(数: Int){}\n"
		)
	):
		if anchor_mismatches(regions(source, lang), regions(output, lang)):
			found.append("ドキュメントの同義タグ又は項目記法を拒否した")
		duplicated: str = output.replace("Summary", "Summary\n * Summary", 1)
		if not anchor_mismatches(regions(source, lang), regions(duplicated, lang)):
			found.append("正規化したドキュメントの重複を見逃した")
	# 別の定義の見出と同じ綴りの補完骨格は，其の定義の説明の出現を消費しない
	before: str = "/// Left\nfn f()->i32{1}\n/// Right\n/// # Returns\n/// Value\nfn g()->i32{2}\n"
	after: str = (
		"/** Left\n * # Returns\n */\nfn f()->i32{return 1;}\n/** Right\n * # Returns\n * Value\n */\nfn g()->i32{return 2;}\n"
	)
	if anchor_mismatches(regions(before, "rust"), regions(after, "rust")):
		found.append("補完した Markdown の見出を別の定義の説明の出現とした")
	wrong: str = after.replace("Left", "Value", 1).replace(" * Value", " * Left", 1)
	if not anchor_mismatches(regions(before, "rust"), regions(wrong, "rust")):
		found.append("Markdown の骨格と共に別の定義へ移した説明を見逃した")
	# 同じ説明の別のブロックに同義の綴りが混在しても，原文の各出現を１度だけ使う
	for lang, first, other, definitions in (
		("javascript", "@param {{x: number}} o Options", "@arg {{x: number}} o Options", ("function f(o){}", "function g(o){}")),
		("javascript", "@return {{x: number}}", "@returns {{x: number}}", ("function f(){}", "function g(){}")),
		("swift", "- Parameter 数: Value", "- Parameters:\n *   - 数: Value", ("func f(数: Int){}", "func g(数: Int){}"))
	):
		head: str = "/** Summary\n * "
		tail: str = "\n */\n"
		source: str = head + first + tail + definitions[0] + "\n" + head + other + tail + definitions[1] + "\n"
		output: str = head + first + tail + definitions[0] + "\n" + head + first + tail + definitions[1] + "\n"
		if anchor_mismatches(regions(source, lang), regions(output, lang)):
			found.append("同義の項目の別の原文の出現を再使用とした")
		if not anchor_mismatches(regions(source, lang), regions(output + head + first + tail, lang)):
			found.append("別のブロックとして重ねたドキュメントを見逃した")
	# 開き波括弧と同じ行に始まるドキュメントは，後の定義の前へ移り，他の定義の前へは移らない（整形仕様 8.1.2，8.5.2）
	document: str = "/**\n * Summary\n * @param a\n */\n"
	following: str = "class B {\n" + document + "void f(int a) {}\n}\n"
	before = regions("class A {" + document + "void f(int a) {}\nvoid g(int a) {}\n}\n" + following, "java")
	if anchor_mismatches(before, regions("class A {\n" + document + "void f(int a) {}\nvoid g(int a) {}\n}\n" + following, "java")):
		found.append("開き波括弧と同じ行のドキュメントを，後の定義の前へ移せない")
	if not anchor_mismatches(
		before,
		regions("class A {\nvoid f(int a) {}\n" + document + "void g(int a) {}\n}\n" + following, "java")
	):
		found.append("開き波括弧と同じ行のドキュメントを，他の定義の前へ移した事を見逃した")
	# 前置の属性の後のコメントは，定義の頭へ移り，定義の後へは移らない（整形仕様 8.4.5，8.4.6）
	for lang, prefix, definition, suffix in (
		("cpp", "[[a]]\n", "void f() {}\n", ""),
		("rust", "#[a]\n", "fn f() {}\n", ""),
		("typescript", "@R(A(2))\n@B\n", "f() {}\n", "}\n")
	):
		opening: str = "class C {\n" if suffix else ""
		for notes in "// One\n// Two\n/** Three */\n", "/** One */\n// Two\n/** One */\n":
			before: list[Region] = regions(opening + prefix + notes + definition + suffix, lang)
			for output, is_allowed in (notes + prefix + definition, True), (prefix + definition + notes, False):
				if bool(anchor_mismatches(before, regions(opening + output + suffix, lang))) == is_allowed:
					found.append("前置の属性の後のコメントの配置：" + lang)
	for lang, body, other in (
		("cpp", "/** @arg o Options */", "/** @param o Options */"),
		("javascript", "/** `@arg o Options` */", "/** `@param o Options` */")
	):
		if sentence_keys(body, lang) == sentence_keys(other, lang):
			found.append("別の形式又はコード例を同義タグとして統一した")
	# 同じ本文でもドキュメントの原文の出現を１回ずつ消費し，行末の収集でも記法を剥がす
	for lang in "c", "cpp", "rust":
		src: str = "///doxygenStays\n//!doxygenStays\n"
		output: str = "/** doxygenStays */\n/** doxygenStays */\n"
		before: list[Region] = regions(src, lang)
		if (
			anchor_mismatches(before, after := regions(output, lang)) or
			len(anchor_mismatches(before, regions(output + "/** doxygenStays */\n", lang))) != 1
		):
			found.append(f"{lang}: ドキュメントの記法と出現の消費が条文と違う")
		if (
			[sentence_keys(body) for body, _, _ in trailing_separators(regions("x();\t/*!//!doxygenStays*/\ny();\n", lang), True)] !=
			[["!doxygenStays"]]
		):
			found.append(f"{lang}: 行末の囲みの本文を二度剥がした")
		for notation in "//!", "/*!":
			src = "x();\t" + notation + "doxygenStays" + (" */" if notation == "/*!" else "") + "\ny();\n"
			before = regions(src, lang)
			after = regions("x();\t/** doxygenStays */\ny();\n", lang)
			wrong: list[Region] = regions("x();\t\t/** doxygenStays */\ny();\n", lang)
			if separator_record_mismatches(before, after) or len(separator_record_mismatches(before, wrong)) != 1:
				found.append(f"{lang} {notation}: 行末のドキュメントの記法と前置区切の対応が条文と違う")
	# 照合キーでも囲み・非句点・保護したコード・保持する文末記号の差を消さない
	for before, after in (
		("// config.json", "// configjson"),
		("// `x.y!`", "// `xy`"),
		("// `f(a,b)`", "// `f(ab)`"),
		("// `a b`", "// `ab`"),
		("// Read!", "// Read"),
		("// a/b", "// ab"),
		("// a - b", "// a b"),
		("// x<y", "// x>y"),
		("// a //! b", "// a ! b"),
		("// (Read Return)", "// (Read) // (Return)")
	):
		if sentence_keys(before) == sentence_keys(after):
			found.append(f"保持対象の異なる本文を同じキーにした：{before!r}")
	# 記号の数と記法だけが異なる通常コメントは同じ本文とし，４つ以上の `/` をドキュメントと読まない（整形仕様 4.2.3，8.3）
	for (
		before,
		after
	) in ("//// }", "// // }"), ("//// // }", "// // // }"), ("// 甲; //!", "// 甲；//!"), ("// 甲（乙） //!<", "// 甲（乙）//!<"):
		if sentence_keys(before) != sentence_keys(after):
			found.append(f"記号だけの異なる本文を別のキーにした：{before!r}")
	# 後続の文の異なるコメントの入替は，本文の記号と記法だけが違う組でも見逃さない（整形仕様 8.1.1，8.5.3）
	for first, second in (
		("// a/b", "// ab"),
		("// x<y", "// x>y"),
		("//go:fix inline", "// go:fix inline"),
		("//go:generate echo */", "//go:generate echo")
	):
		sources: list[str] = [
			f"package p\n\nfunc f() {{\n\t{head}\n\tf()\n\t{tail}\n\tg()\n}}\n" for head, tail in ((first, second), (second, first))
		]
		if len(anchor_mismatches(regions(sources[0], "go"), regions(sources[1], "go"))) != 2:
			found.append(f"後続の文の異なるコメントの入替を見逃した：{first!r}")
	# 通常コメントの消失・本文の文字の欠落を見付け，統合・分割と，通知した消失を認める（整形仕様 8.6，11.3）
	for src, output, expected in (
		("a(); // 甲\nb();\n", "a();\nb();\n", 1),
		("a(); // alpha beta\n", "a(); // alpha bta\n", 1),
		("// 甲。乙\na();\n", "// 甲\n// 乙\na();\n", 0),
		("a(); // `x\n// y`\nb();\n", "a(); // `x // y`\nb();\n", 0),
		("// 甲\nfunction f() {}\n", "/**\n * 甲\n */\nfunction f() {}\n", 0),
		("a(); /* 甲 */ // 甲\n", "a(); // 甲\n", 1),
		("a(); // alpha - beta\n", "a(); // alpha beta\n", 1)
	):
		lost: list[str] = lost_comments(regions(src, "javascript"), regions(output, "javascript"))
		if len(lost) != expected:
			found.append(f"消えたコメントの数が条文と違う：{src!r} → {output!r}：{lost}")
	# コメントの実体と，後続行・前置区切の独立した照合
	for label, lang, text, expected_comments, expected_depth, expected_separator in SELF_CHECK_CASES:
		parsed: list[Region] = regions(text, lang)
		if (
			(comments := tuple(token.text for region in parsed for token in region.tokens if token.is_comment)) != expected_comments or
			len(depth_mismatches(parsed, text)) != expected_depth or len(separator_mismatches(parsed)) != expected_separator
		):
			found.append(f"{lang} {label}: コメントの分類・深さ・区切が条文と違う")
	# 同行化と差込禁止領域からの移動で，アンカー及び原文の記録を失わない事の照合
	for label, lang, src, output, anchor_errors, record_errors in TRANSFER_CHECK_CASES:
		before: list[Region] = regions(src, lang)
		if (
			len(anchor_mismatches(before, after := regions(output, lang))) != anchor_errors or
			len(separator_record_mismatches(before, after)) != record_errors
		):
			found.append(f"{lang} {label}: コメントのアンカー・前置区切の記録が条文と違う")
	# 保護領域と読みの分かれる範囲の境界だけで，原文とバイト一致する前置区切を認める（整形仕様 3.1，5.4）
	for label, lang, src, output, expected in (
		("保護領域の境界", "javascript", "f(  1 );\nlet//`\nd`\n", "f(1);\n\nlet//`\nd`\n", 0),
		("React の保護領域の境界", "javascriptreact", "f(  1 );\nlet//`\nd`\n", "f(1);\n\nlet//`\nd`\n", 0),
		("TSX の保護領域に接しない境界", "typescriptreact", "f(1);// 甲\ng();\nlet//`\nd`\n", "f(1);// 甲\ng();\n\nlet//`\nd`\n", 1),
		("ヘッダーの区切", "h", "int a;  // 甲\n", "int a;  // 甲\n", 1),
		("JSON の区切", "json", "[\n\t1  // 甲\n]\n", "[\n\t1  // 甲\n]\n", 1),
		("コメント付の JSON の区切", "jsonc", "[\n\t1  // 甲\n]\n", "[\n\t1  // 甲\n]\n", 1),
		("保護領域の境界の区切の変化", "javascript", "f(  1 );\nlet//`\nd`\n", "f(1);\n\nlet  //`\nd`\n", 1),
		("保護領域に接しない境界", "javascript", "f(1);// 甲\ng();\nlet//`\nd`\n", "f(1);// 甲\ng();\n\nlet//`\nd`\n", 1),
		(
			"条件の組が分ける文",
			"c",
			"void f() {\n#if A\n\tif (a) {  // 甲\n#else\n\t{\n#endif\n\t\tg();\n\t}\n}\n",
			"void f() {\n#if A\n\tif (a) {  // 甲\n#else\n\t{\n#endif\n\t\tg();\n\t}\n}\n",
			0
		),
		(
			"条件の組が分ける文の外",
			"c",
			"void f() {\n#if A\n\tif (a) {  // 甲\n#else\n\t{\n#endif\n\t\tg();\n\t}\n\th();  // 乙\n}\n",
			"void f() {\n#if A\n\tif (a) {  // 甲\n#else\n\t{\n#endif\n\t\tg();\n\t}\n\th();  // 乙\n}\n",
			1
		),
		(
			"エラーの範囲の中の整えた行",
			"c",
			"#if A\nextern  \"C\"  {  // 甲\n#endif\nvoid g();\n#if A\n}\n#endif\n",
			"#if A\nextern \"C\" {  // 甲\n#endif\nvoid g();\n#if A\n}\n#endif\n",
			1
		),
		(
			"エラーの範囲の中の原文の儘の行",
			"c",
			"#if A\nextern  \"C\"  {  // 甲\n#endif\nvoid g();\n#if A\n}\n#endif\n",
			"#if A\nextern  \"C\"  {  // 甲\n#endif\nvoid g();\n#if A\n}\n#endif\n",
			0
		),
		("読みの分かれる範囲", "javascript", "let r = await /x//c // k\n+1;\n", "let r = await /x//c // k\n+ 1;\n", 0),
		("読みの分かれない範囲", "javascript", "let r = x//c // k\n+1;\n", "let r = x//c // k\n+ 1;\n", 1)
	):
		before = regions(src, lang)
		after = mark_held(regions(output, lang), output, lang)
		if len(separator_mismatches(after, before)) != expected:
			found.append(f"{lang} {label}: 前置区切の照合が条文と違う")
	# 名前付の式本体の見出と，ラムダ・通常の文の先頭を区別する
	for source, head in (
		("class Box { [Mark] void Alpha() => Beta(); }", "["),
		("class Box { [Mark] void Alpha<T>() => Beta(); }", "["),
		("class Box { void Alpha() { Box beta = () => Beta(); } }", "Beta"),
		("class Box { void Alpha() { Beta(); } }", "Beta")
	):
		tokens: list[Token] = lex(source, "csharp")
		pos: int = next(idx for idx, token in enumerate(tokens) if token.text == "Beta")
		expected: int = next(idx for idx, token in enumerate(tokens) if token.text == head)
		if documentation_start(tokens, pos, {}) != expected:
			found.append("式本体の見出又はラムダ・通常の文の境界を誤った")
	# 自己検査の食違の返戻
	return found

def main() -> int:
	"""テストケースの変種を整形して突合し，違反が有れば非零で終える
	テストケース数 F・１テストケースの整形と検査に許す最大時間 T に対して O(FT+F log F)
	戻値：
		成功なら０，違反又は失敗が有れば非零の終了値
	送出例外：
		OSError: 入力・仕様の読取又はパーサー・検査工程の起動が失敗する場合
		UnicodeDecodeError: 仕様を指定の文字コードで読めない場合
		StopIteration: 通知の契約の行が仕様に無い場合
		RuntimeError: リテラルの解析又は原文との対応付が失敗する場合
		ValueError: パーサーの出力又は検査の設定値が不正な場合
		json.JSONDecodeError: パーサーのノード値が有効な JSON でない場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 基準テストケースとフォーマッターの準備
	binary: str = sys.argv[1] if len(sys.argv) > 1 else str(ROOT / "build/shavefmt")
	# 整形を拒む事を期待するテストケースは変種でも拒否が期待と為る為に除く
	settings: dict[Path, dict[str, str]] = read_settings(GOLDEN)
	batches: list[list[Path]] = []
	for dir in sorted(path for path in GOLDEN.iterdir() if path.is_dir()):
		sources: list[Path] = [src for src in sorted(dir.glob("*.in")) if not settings.get(src, {}).keys() & REJECTIONS]
		batches += [sources[start:start + BATCH] for start in range(0, len(sources), BATCH)]
	checked: int = 0
	failures: list[str] = self_check()
	# 纏まり毎の整形と検査は互いに独立な為，同時に走らせるプロセスの数 (`SHAVEFMT_JOBS`) で分ける（結果はテストケースの順に集める）
	with concurrent.futures.ProcessPoolExecutor(max_workers=JOBS) as pool:
		for widths, problems in pool.map(inspect_group, itertools.repeat(binary), batches):
			checked += widths
			failures += problems
	# テストケースの違反の報告
	for failure in failures:
		print(f"FAIL case variants: {failure}", file=sys.stderr)
	print(f"case variants: {checked} cases, {len(failures)} failed")
	# 違反が有れば非零の返戻
	return 1 if failures else 0

if __name__ == "__main__":
	sys.exit(main())
