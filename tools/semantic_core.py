#! /usr/bin/env python3
# 整形前後の意味等価の検証の中核
# 構文木の読込・意味正規形への変換・許可した変換の判定を持ち，言語毎の表は `semantic_tables.py` に置く
# 自己検査は `semantic_self_check.py`，既存の候補の照合は `semantic_golden.py`，入口は `verify_semantic_preservation.py`
from __future__ import annotations

from cpp_lex import CPP_RAW_HEAD, cpp_source, cpp_tokens, CppSource, CppToken, logical_tokens

from semantic_tables import (
	ARRAY_LANGS,
	ARRAY_LISTS,
	BINDING_SCOPES,
	BODY_BLOCKS,
	BUILTIN_TYPE_WORDS,
	C_ERROR_UNIT_READINGS,
	C_ERROR_UNITS,
	C_FAMILY_WORDS,
	CONTENT_HINTS,
	CONTROL_BODIES,
	CPP_ERROR_UNITS,
	CSHARP_BELOW_TYPE_TEST,
	DECLARATION_MACRO_DECLARATORS,
	DECLARATION_MACRO_OWNERS,
	DECLARATION_SEQUENCES,
	DIRECTIVE_FUNCTIONS,
	DOC_BODIES,
	DOC_CONTAINERS,
	DOC_DEFINITION_EXTRAS,
	DOC_DEFINITIONS,
	DOC_FRAMES,
	DOC_NOTATION_LANGS,
	DOC_OTHER_PATHS,
	EMPTY_LIST_OWNERS,
	EMPTY_LISTS,
	EMPTY_STATEMENT_LISTS,
	EMPTY_STATEMENT_TYPES,
	EXPR_BINDINGS,
	IMPORT_ERROR_UNITS,
	LANGS,
	LINE_DOC_FORM_LANGS,
	LOOP_SCOPES,
	NESTED_BLOCK_LANGS,
	NUMERIC_HINTS,
	OPTIONAL_BODY_LANGS,
	PARAM_LISTS,
	PARAM_WRAPPERS,
	PREPROCESSOR_BRANCHES,
	PYTHON_TUPLES,
	RUBY_CONDITION_OWNERS,
	RUBY_LOGICAL_OPERATORS,
	RUBY_MODIFIER_SCOPES,
	RUBY_NEGATIONS,
	RUST_REGISTERED_MACROS,
	RUST_TOKEN_TREES,
	SCRIPT_TYPES,
	SPECIFIER_LIST_HOSTS,
	SPECIFIER_LISTS,
	SWIFT_BINARY,
	SWIFT_DUMP_VOID_ACCESSORS,
	SWIFT_PRECEDENCE,
	TAG_BODIES,
	TRANSFORM_ANONYMOUS_FUNCTIONS,
	TRANSFORM_BODIES,
	TRANSFORM_DECLARATORS,
	TRANSFORM_FUNCTIONS,
	TRANSFORM_RETURNS,
	TRANSFORM_SEQUENCES,
	TRANSFORM_TYPE_BODIES,
	TRANSPARENT_WRAPPERS,
	VISIBILITY_CALLS
)

from tree_work import evaluate, Work

import ast

from bisect import bisect_left, bisect_right
from collections import Counter, deque
from dataclasses import dataclass
from functools import lru_cache

import hashlib

from html import unescape

import json
import os

from pathlib import Path

import re

from shutil import which

import subprocess
import sys

from types import GeneratorType
from typing import Any, Callable, Collection, Iterator, TypeAlias
from unicodedata import category, normalize as unicode_normalize

import warnings

from xml.etree import ElementTree

# 仮引数の名前の前の参照・可変長・変数の記号の組（PHP の `&...$alpha`）
DOC_NAME_SIGIL: re.Pattern[str] = re.compile(r"&?(?:\.\.\.)?\$?")

# 製品が規約の表（各言語の行が項目の綴りを示す物）の綴りへ揃える同義のタグと揃える先（`GrammarProfile` の `DocTagSynonyms` の `IsUnified` の物，整形仕様 8.5.2）
# 大文字・小文字を区別しない形式（`DOC_FOLDED_TAGS` を持つ言語）のキーは小文字の綴りとする
DOC_C_UNIFIED_TAGS: dict[str, str] = {
	"@result": "@return",
	"@returns": "@return",
	"\\param": "@param",
	"\\result": "@return",
	"\\return": "@return",
	"\\returns": "@return"
}

DOC_JS_UNIFIED_TAGS: dict[str, str] = {
	"@arg": "@param",
	"@argument": "@param",
	"@exception": "@throws",
	"@returns": "@return"
}

DOC_UNIFIED_TAGS: dict[str, dict[str, str]] = {
	"c": DOC_C_UNIFIED_TAGS,
	"h": DOC_C_UNIFIED_TAGS,
	"cpp": DOC_C_UNIFIED_TAGS | { tag: "@throws" for tag in ("@exception", "@throw", "\\exception", "\\throw", "\\throws") } |
	{ "\\tparam": "@tparam" },
	"java": { "@exception": "@throws" },
	"kotlin": { "@exception": "@throws" },
	"javascript": DOC_JS_UNIFIED_TAGS,
	"typescript": DOC_JS_UNIFIED_TAGS,
	"tsx": DOC_JS_UNIFIED_TAGS
}

# 大文字・小文字を区別しない形式で，製品が規約の表の小文字の綴りへ揃えるタグ（整形仕様 8.4.1，8.5.2）
DOC_JS_FOLDED_TAGS: tuple[str, ...] = "@template", "@param", "@return", "@throws"

DOC_FOLDED_TAGS: dict[str, tuple[str, ...]] = {
	"javascript": DOC_JS_FOLDED_TAGS,
	"typescript": DOC_JS_FOLDED_TAGS,
	"tsx": DOC_JS_FOLDED_TAGS,
	"kotlin": ("@param", "@return", "@throws", "@property"),
	"php": ("@param", "@return", "@throws"),
	"ruby": ("@param", "@return", "@raise")
}

# 製品が型仮引数の項目として読むタグの語（`GrammarProfile` の `TypeParamTag`，PHP の `@template` は表の型仮引数の位置に在る其の他の項目）
# 其の他の言語の `@template`，`@tparam` は寄せの順に無い種類の項目とする
DOC_TYPEPARAM_TAGS: dict[str, str] = {
	"c": "tparam",
	"cpp": "tparam",
	"h": "tparam",
	"javascript": "template",
	"javascriptreact": "template",
	"php": "template",
	"tsx": "template",
	"typescript": "template",
	"typescriptreact": "template"
}

# 整形仕様 8.4.9 の表（其の表に無い形式は規約の表）が形式毎に挙げる説明項目の種類の順（`doc_item_spans` の項目の種類，製品の `GrammarProfile` の `DocItemOrder`）
# 此の表に無い形式は，規約の表が其の形式に挙げる種類の順とする
# 組は１つの種類に纏まる項目の並びを，集合は並びを持たない同じ種類の見出（Rust の `# Errors` / `# Panics`）を表す
DOC_DOXYGEN_ITEM_ORDER: tuple[str, ...] = (
	"attention",
	"typeparam",
	"param",
	"return",
	"retval",
	"throws",
	"deprecated",
	"warning",
	"note"
)

DOC_JS_ITEM_ORDER: tuple[str, ...] = "deprecated", "typeparam", "param", "return", "throws", "since", "version", "author", "see"

# C# の XML で項目を成すブロックの要素の内，概要・仮引数・型仮引数・戻値の外の物（整形仕様 8.4.4，其の他の最上位の要素は項目を始めず説明の中の位置に置く）
DOC_XML_ITEM_ELEMENTS: frozenset[str] = (
	frozenset(("remarks", "value", "exception", "example", "seealso", "permission", "include", "inheritdoc"))
)

DOC_ITEM_ORDER: dict[str, tuple[str|tuple[str, ...]|frozenset[str], ...]] = {
	"c": DOC_DOXYGEN_ITEM_ORDER,
	"cpp": DOC_DOXYGEN_ITEM_ORDER,
	"csharp": ("xml:remarks", "typeparam", "param", "return", "xml:value", "xml:exception"),
	"h": DOC_DOXYGEN_ITEM_ORDER,
	"java": (
		"deprecated",
		"typeparam",
		"param",
		"return",
		"throws",
		"since",
		"version",
		"author",
		"see",
		"apiNote",
		"implSpec",
		"implNote"
	),
	"javascript": DOC_JS_ITEM_ORDER,
	# KDoc の型仮引数は規約の表の `@param` の項目で，シグネチャの順に値の仮引数の前へ並ぶ
	"kotlin": (("typeparam", "param"), "return", "throws", "property"),
	"php": (
		"deprecated",
		"param",
		"return",
		"throws",
		"see",
		"link",
		"since",
		"version",
		"author",
		"copyright",
		"uses",
		"used-by",
		"typeparam"
	),
	# `# Arguments` と `- Parameter` の項目も，型仮引数の名前の物はシグネチャの順に値の仮引数の前へ並ぶ
	"rust": (("typeparam", "param"), "return", frozenset(("heading:Errors", "heading:Panics"))),
	"swift": (("typeparam", "param"), "return", "throws"),
	"tsx": DOC_JS_ITEM_ORDER,
	"typescript": DOC_JS_ITEM_ORDER
}

# 言語毎のドキュメントの採用記法の開始記号（規約の表の記法の列，其の記号の候補のコメントは入力のドキュメントを採用形式へ揃えた物で有り得る，整形仕様 8.5.2）
DOC_ADOPTED_NOTATIONS: dict[str, tuple[str, ...]] = {
	"c": ("/**",),
	"cpp": ("/**",),
	"csharp": ("/**",),
	"go": ("//",),
	"h": ("/**",),
	"java": ("/**",),
	"javascript": ("/**",),
	"kotlin": ("/**",),
	"php": ("/**",),
	"python": ("\"\"\"",),
	"ruby": ("#",),
	"rust": ("/**", "/*!"),
	"swift": ("/**",),
	"tsx": ("/**",),
	"typescript": ("/**",)
}

# 一覧の語・見出の題で項目を表す形式の，揃える語の形 (`list`, `heading`) と照合で同じ物と為る語の綴りへの揃え先（製品の `FindDocItemWordSpelling`，整形仕様 8.4.1，8.5.2）
DOC_ITEM_WORDS: dict[str, tuple[str, dict[str, str]]] = {
	"swift": ("list", { "parameter": "Parameter", "returns": "Returns", "throws": "Throws" }),
	"rust": ("heading", { "arguments": "Arguments", "returns": "Returns", "errors": "Errors", "panics": "Panics" })
}

def is_doc_table_item(kind: str) -> bool:
	"""説明項目の種類が寄せの対象の項目か調べる（概要と，C# の項目を始めない最上位の要素は説明の中の位置に置く，整形仕様 8.4.4, 8.4.9）
	種類の文字数 B に対して O(B)
	引数：
		kind: 項目の種類
	戻値：
		寄せの対象の項目か
	"""
	# 概要でなく，XML の要素なら項目を成すブロックの要素かの返戻
	return kind != "summary" and not (kind.startswith("xml:") and kind[4:] not in DOC_XML_ITEM_ELEMENTS)

def doc_table_rank(order: tuple[str|tuple[str, ...]|frozenset[str], ...], kind: str) -> tuple[int, int]:
	"""説明項目の種類の，寄せの順の中の位置と，同じ種類に纏まる項目の種類の中の並びの位置を返す
	順の種類の数 K に対して O(K)
	引数：
		order: 言語の寄せの順（同じ種類に纏まる項目の種類は，並びを持てば組，持たなければ集合とする）
		kind: 項目の種類
	戻値：
		順の位置（其の順に無い種類は順の長さ）と，組の中の位置
	"""
	for rank, entry in enumerate(order):
		if entry == kind or isinstance(entry, (tuple, frozenset)) and kind in entry:
			# 寄せの順に在る種類の位置の返戻
			return rank, entry.index(kind) if isinstance(entry, tuple) else 0
	# 寄せの順に無い種類の位置の返戻
	return len(order), 0

def doc_unified_head(lang: str, line: str) -> str:
	"""説明の論理行の頭の項目の記法を，製品が揃える採用形式の表の綴りへ読み替える（揃えの表は此の関数だけが読む，整形仕様 8.5.2）
	論理行の文字数 B に対して O(B)
	引数：
		lang: 言語キー
		line: 説明の論理行
	戻値：
		頭のタグ・一覧の語・見出の題を揃えた論理行（揃える物が無ければ其の儘）
	"""
	# 頭の空白の後のタグ
	start: int = len(line) - len(line.lstrip(" \t"))
	view: str = line[start:]
	# タグは後に空白か行末が続く語とし，`@returns:` 等のトークンを含めない（製品の `DocTagWordLength` の区切）
	if tag := re.match(r"[@\\]\w+(?=\s|$)", view):
		key: str = tag[0].lower() if lang in DOC_FOLDED_TAGS else tag[0]
		unified: str|None = DOC_UNIFIED_TAGS.get(lang, {}).get(key) or (key if key in DOC_FOLDED_TAGS.get(lang, ()) else None)
		# 揃えるタグを揃えた論理行の返戻
		return line[:start] + unified + view[tag.end():] if unified is not None else line
	if lang not in DOC_ITEM_WORDS:
		# 一覧の語・見出の題の表を持たない形式の返戻
		return line
	form, words = DOC_ITEM_WORDS[lang]
	word: re.Match[str]|None = (
		re.match(r"[-*+][ \t]+([A-Za-z]+)", view) if form == "list" else re.match(r"#[ \t]+(.*?)[ \t]*$", view)
	)
	if word is None or (spelling := words.get(word[1].lower())) is None:
		# 表が綴りを示す語の無い論理行の返戻
		return line
	# 語を表の綴りへ揃えた論理行の返戻
	return line[:start + word.start(1)] + spelling + line[start + word.end(1):]

# Doxygen の対のコマンドの開始と終了（開始と終了が同じコマンドの物は各開始の後で最初の同じコマンドを終了とする，整形仕様 8.4.8）
DOXYGEN_PAIRED_COMMANDS: dict[str, str] = {
	"link": "endlink",
	"code": "endcode",
	"verbatim": "endverbatim",
	"dot": "enddot",
	"msc": "endmsc",
	"startuml": "enduml",
	"htmlonly": "endhtmlonly",
	"latexonly": "endlatexonly",
	"xmlonly": "endxmlonly",
	"rtfonly": "endrtfonly",
	"manonly": "endmanonly",
	"docbookonly": "enddocbookonly",
	"f$": "f$",
	"f(": "f)",
	"f[": "f]",
	"f{": "f}"
}

# Doxygen の公式の文書 Special Commands が定める，行頭で項目又は節を始めるコマンド
# 此の表に無い綴りは，項目・節を始めず説明の本文に残る（整形仕様 8.4.4）
DOXYGEN_SECTION_COMMANDS: frozenset[str] = frozenset(
	(
		"addtogroup",
		"attention",
		"author",
		"authors",
		"brief",
		"bug",
		"callergraph",
		"callgraph",
		"category",
		"class",
		"collaborationgraph",
		"concept",
		"cond",
		"copybrief",
		"copydetails",
		"copydoc",
		"copyright",
		"date",
		"def",
		"defgroup",
		"deprecated",
		"dir",
		"directorygraph",
		"else",
		"elseif",
		"endcond",
		"endif",
		"endinternal",
		"endparblock",
		"enum",
		"example",
		"exception",
		"extends",
		"field",
		"file",
		"fn",
		"groupgraph",
		"headerfile",
		"hidecallergraph",
		"hidecallgraph",
		"hidecollaborationgraph",
		"hidedirectorygraph",
		"hideenumvalues",
		"hidegroupgraph",
		"hideincludedbygraph",
		"hideincludegraph",
		"hideinheritancegraph",
		"hideinitializer",
		"hideinlinesource",
		"hiderefby",
		"hiderefs",
		"idlexcept",
		"if",
		"ifnot",
		"implements",
		"important",
		"includedbygraph",
		"includedoc",
		"includegraph",
		"ingroup",
		"inheritancegraph",
		"interface",
		"internal",
		"invariant",
		"mainpage",
		"memberof",
		"module",
		"name",
		"namespace",
		"noop",
		"nosubgrouping",
		"note",
		"overload",
		"package",
		"page",
		"par",
		"paragraph",
		"param",
		"parblock",
		"post",
		"pre",
		"private",
		"privatesection",
		"property",
		"protected",
		"protectedsection",
		"protocol",
		"public",
		"publicsection",
		"pure",
		"qualifier",
		"raisewarning",
		"record",
		"related",
		"relatedalso",
		"relates",
		"relatesalso",
		"remark",
		"remarks",
		"requirement",
		"result",
		"return",
		"returns",
		"retval",
		"sa",
		"satisfies",
		"section",
		"see",
		"short",
		"showenumvalues",
		"showinitializer",
		"showinlinesource",
		"showrefby",
		"showrefs",
		"since",
		"snippetdoc",
		"static",
		"struct",
		"subparagraph",
		"subsection",
		"subsubparagraph",
		"subsubsection",
		"tableofcontents",
		"test",
		"throw",
		"throws",
		"todo",
		"tparam",
		"typedef",
		"union",
		"var",
		"verifies",
		"version",
		"warning",
		"weakgroup",
		"xrefitem"
	)
)

def doxygen_commands(body: str) -> Iterator[tuple[int, str]]:
	"""Doxygen のコメントの走査がコマンドと読む綴りを，位置と名前（`\\`, `@` の後の綴り）の組で原文の順に返す（整形仕様 1.3, 8.4.8）
	`\\`, `@` に特別な字 (`\\`, `@`, `<`, `>`, `&`, `$`, `#`, `%`, `~`, `"`, `.`, `+`, `=`, `|`, `!`, `?`, `-`) が続く物は字のエスケープで，２字を本文とする
	語の中の `@`（メールアドレス `user@code.org` 等）も，コメントの走査がコマンドの開始と読み，コード例等の範囲を始める
	`{` と空白の後の `@link` に空白が続く物は Javadoc 互換のリンク（`}` で閉じる別のトークン）で，`\\link` でない
	本文の文字数 B に対して O(B)
	引数：
		body: ドキュメントの本文
	戻値：
		コマンドの位置と名前の組
	"""
	# コマンド・字のエスケープ・Javadoc 互換のリンクの走査
	for match in DOXYGEN_TOKEN.finditer(body):
		if match[1] is not None or match[2] is not None:
			continue
		yield match.start(), match[3]

# Doxygen の Javadoc 互換のリンク，字のエスケープ，コマンドのトークン
DOXYGEN_TOKEN: re.Pattern[str] = (
	re.compile(r"(\{[ \t]*@link(?=\s)[^}]*\}?)|[\\@](?:([\\@<>&$#%~\".+=|!?-])|(f[$()\[\]{}]|[a-z]+))")
)

def is_code_example_open(text: str, is_open: bool) -> bool:
	"""ドキュメントの行の後でコード例（行頭の `\\code` から，其の後で最初の `\\endcode` 迄）が開いて居るかを返す（整形仕様 8.4.8）
	同じ行の `\\endcode` で閉じたコード例は後の行へ続けない（Doxygen 1.18.0 は `\\code x \\endcode` の後の行を本文として読む）
	コード例の中は逐語の範囲で，字のエスケープを読まずに終了の綴りを探す（`\\code x \\\\endcode` の `\\endcode` は終了）
	行の文字数 B に対して O(B)
	引数：
		text: 頭の空白を除いた行
		is_open: 前の行の後でコード例が開いて居るか
	戻値：
		此の行の後でコード例が開いて居れば真
	"""
	start: int = 0
	if not is_open:
		if next(doxygen_commands(text), None) != (0, "code"):
			# 行頭でコード例を開かない行の返戻
			return False
		start = len("\\code")
	# 開始の後で最初の終了の有無の返戻
	return re.search(r"[\\@]endcode(?![a-z])", text[start:]) is None

def markdown_code_masked(body: str) -> str:
	"""Markdown のコード例（囲みの記号の間）とコードの範囲（逆引用符の間）を除いた本文を返す
	本文の文字数 B に対して O(B)
	引数：
		body: ドキュメントの本文
	戻値：
		コード例とコードの範囲を除いた本文
	"""
	# コード例とコードの範囲を除いた本文の返戻
	return re.sub(
		r"(`+)[^`]*?\1",
		"",
		re.sub(r"(?m)^[ \t]*(?:\*[ \t]*)?(`{3,}|~{3,})[\s\S]*?(?:^[ \t]*(?:\*[ \t]*)?\1|\Z)", "", body)
	)

def is_doc_unreadable(lang: str, body: str, is_markdown: bool = False) -> bool:
	"""ドキュメントが其の形式として読めないか調べる（整形仕様 8.4.8 の第３項）
	Markdown の形式と Doxygen は，コード例（囲みの記号の間）とコードの範囲（逆引用符の間）で記法を読まない
	本文の文字数 B に対して O(B)
	引数：
		lang: 言語キー
		body: ドキュメントの本文
		is_markdown: 本文を Markdown で読む形式（Java の Markdown 形式）か
	戻値：
		C# の XML が整形式でない，`{@` の波括弧の対応が無い，Doxygen の対のコマンドに終了が無い時は真
	"""
	if lang == "csharp":
		# XML の整形式の判定の返戻
		return not is_xml_content(body)
	if lang in DOC_BRACE_READ_LANGS:
		if is_markdown:
			body = markdown_code_masked(body)
		# `{@` にネストした波括弧の対応の判定の返戻
		return has_unclosed_brace(body)
	if lang not in DOC_DOXYGEN_LANGS:
		# 読めない条件を持たない形式の返戻
		return False
	# Doxygen も本文を Markdown で読み，コード例（囲みの記号の間）とコードの範囲（逆引用符の間）でコマンドを読まない
	body = markdown_code_masked(body)
	# 開始の後で其の終了を待つ対のコマンドの走査
	# リンクの他の対のコマンドの中は逐語の範囲で，字のエスケープを読まずに終了の綴りを探す（`\code x \\endcode` の後の `\endcode` は終了）
	position: int = 0
	while (match := DOXYGEN_TOKEN.search(body, position)) is not None:
		position = match.end()
		if match[3] is None or match[3] not in DOXYGEN_PAIRED_COMMANDS:
			continue
		end: str = DOXYGEN_PAIRED_COMMANDS[match[3]]
		if match[3] == "link":
			found: re.Match[str]|None = next((command for command in DOXYGEN_TOKEN.finditer(body, position) if command[3] == end), None)
		else:
			found = re.compile(r"[\\@]" + re.escape(end) + (r"(?![a-z])" if end.isalpha() else "")).search(body, position)
		if found is None:
			# 終了の無い対のコマンドの在る事の返戻
			return True
		position = found.end()
	# 全ての対のコマンドが終了を持つ事の返戻
	return False

# ドキュメントを Doxygen の形式で読む言語（整形仕様 8.4.8）
DOC_DOXYGEN_LANGS: frozenset[str] = frozenset({ "c", "cpp", "h" })
# `{@` の波括弧の対応で項目へ読めるかを決める形式の言語（整形仕様 8.4.8）
DOC_BRACE_READ_LANGS: frozenset[str] = frozenset({ "java", "javascript", "typescript", "tsx", "php" })

# 囲みのドキュメントの継続行の `*` を行毎に除く処理系（Doxygen・Javadoc・KDoc・Swift のドキュメント用マークアップ・PHPDoc・JSDoc）の言語
# 其の他（C# の XML の区切られたドキュメントコメント・rustdoc 等）は，全ての継続行に在る時だけ除く
DOC_MARK_PER_LINE_LANGS: frozenset[str] = (
	frozenset({ "c", "cpp", "h", "java", "javascript", "kotlin", "php", "swift", "tsx", "typescript" })
)

# 囲みのドキュメントの継続行の頭に続く `*` を全て除く処理系（Doxygen の `scanner.l`・Javadoc の Leading Asterisks・KDoc の `KDoc.flex`）の言語
# 其の他の行毎に除く処理系（JSDoc・PHPDoc・Swift のドキュメント用マークアップ）は１つだけを除き，続く `*` を本文とする
DOC_MARK_RUN_LANGS: frozenset[str] = frozenset({ "c", "cpp", "h", "java", "kotlin" })
# 属性を値毎読み，名前の一部分や別の属性の引用値を `type` と見做さない
ATTRIBUTE: re.Pattern[str] = re.compile(r"""([^\s/=<>]+)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>]+)))?""")

def embedded_language(name: str, attributes: str) -> str|None:
	"""完全な属性名と MIME の値から，単独と同じ規則で読む子の言語を選ぶ
	属性の文字数 L に対して O(L)
	引数：
		name: 埋込要素の名前
		attributes: 開タグの属性の原文
	戻値：
		単独で解析する言語
		未対応の形式なら `None`
	"""
	# 埋込属性の読取
	kind: str = unescape(
		next(
			(
				next((value for value in attr.groups()[1:] if value is not None), "") for attr in ATTRIBUTE.finditer(attributes) if attr.group(
					1
				).lower() == "type"
			),
			""
		)
	).strip().lower()
	if name == "script" and (not kind or kind == "module" or kind.split(";", 1)[0].strip() in SCRIPT_TYPES):
		# 単独の JavaScript と同じ子の言語の返戻
		return "javascript"
	if name == "script" and kind in ("application/json", "application/ld+json", "importmap", "speculationrules"):
		# JSON の独立した子の言語の返戻
		return "json"
	if name == "style" and kind in ("", "text/css"):
		# 単独の CSS と同じ子の言語の返戻
		return "css"
	# 単独の子の言語を選べない事の返戻
	return None

# 検査対象のパスと実行ファイル
ROOT: Path = Path(__file__).resolve().parent.parent
# Windows の実行ファイルは拡張子を持つ
EXE: str = ".exe" if sys.platform == "win32" else ""

# フォーマッターと AST ツールは同じ構築先から選び，文法の世代を揃える
FMT: Path = Path(
	os.environ.get("SHAVEFMT_BIN") or
	(ROOT / f"build/shavefmt{EXE}" if (ROOT / f"build/shavefmt{EXE}").is_file() else ROOT / f"bin/shavefmt{EXE}")
)

# AST ツールと子プロセスの応答期限
DUMPAST: Path = FMT.with_name(f"dumpast{EXE}")
COMMAND_TIMEOUT: int = 120 # 子プロセスの応答期限（秒）
AUXILIARY_TIMEOUT: int = 30 # 補助処理系の応答期限（秒）

def is_comment(node_type: str) -> bool:
	"""コメントノードか判定する
	型名の文字数 L に対して O(L)
	引数：
		node_type: ノード型
	戻値：
		コメントノードなら `True`
	"""
	# コメントと，整形仕様 4.2 の `#!` の記法の行の判定の返戻
	return "comment" in node_type or node_type in ("hash_bang_line", "shebang", "shebang_directive", "shebang_line")

class Node:
	"""`dumpast` の罫線の木を解析した生ノード（型・名前付の区分・テキスト・子）"""

	# 属性の宣言・初期化の区分に対応する為，フィールドの順を保持
	__slots__: tuple[str, ...] = "kind", "type", "_text", "children", "source", "start", "end", "field", "comment_text"
	kind: str # 名前付は N，無名は U
	type: str
	children: list[Node]

	@property
	def text(self: Node) -> str:
		"""共有する原文の範囲から必要な本文だけを読む
		引数：
			self: 原文上の範囲又は手書の本文を持つノード
		戻値：
			原文上の開始・終端の間のテキスト，原文が無い場合は保存した本文
		"""
		# 共有する原文又は手書の本文の返戻
		return self._text if self.source is None else self.source[self.start:self.end]

	@staticmethod
	def get_named_children(node: Node) -> list[Node]:
		"""コメントを除いた名前付の子の一覧を返す
		直下の子の数 N に対して O(N)
		引数：
			node: 対象ノード
		戻値：
			コメント以外の名前付子
		"""
		# 名前付の子の一覧の返戻
		return [child for child in node.children if child.kind == "N" and not is_comment(child.type)]

	@staticmethod
	def has_comma(node: Node) -> bool:
		"""直下にカンマのトークンを持つか判定する
		直下の子の数 N に対して O(N)
		引数：
			node: 対象ノード
		戻値：
			カンマを持てば `True`
		"""
		# カンマのトークンの有無の返戻
		return any(child.kind == "U" and child.text.strip() == "," for child in node.children)

	@staticmethod
	def is_empty_list(node: Node, cache: dict[Node, bool]|None = None) -> bool:
		"""区切以外の無名トークンも含め，仮引数・実引数の内容が空か判定する
		未計数の部分木のノード数 N・トークンの本文長 B に対して O(N+B)，再取得は O(1)
		引数：
			node: 対象ノード
			cache: 同じ正規化で共有する計数結果，未指定なら此の呼出内だけで使う
		戻値：
			空の並びなら真
		"""
		# 空の仮引数と実引数の照合
		# 子から親へ結果を控え，非空の末端を毎回再探索しない
		if cache is None:
			cache = {}
		item: Node
		contents: list[Node]|None
		pending: list[tuple[Node, list[Node]|None]] = [(node, None)]
		while pending:
			item, contents = pending.pop()
			if item in cache:
				continue
			if contents is not None:
				cache[item] = all(cache[child] for child in contents)
				continue
			if item.type not in EMPTY_LISTS or not item.children:
				cache[item] = False
				continue
			contents = [
				child for child in item.children if not is_comment(child.type) and
				not (child.kind == "U" and child.text.strip() in ("", "(", ")"))
			]
			pending.append((item, contents))
			pending.extend((child, None) for child in reversed(contents))
		# 此の呼出の対象の結果の返戻
		return cache[node]

	@staticmethod
	def has_unscoped_binding(node: Node) -> bool:
		"""単一文が其のラッパーの有効範囲へ名前を導入するかを返す
		内側で束縛を完結する本体・関数・ループ見出は外へ移さない
		対象部分木のノード数 N に対して O(N)
		引数：
			node: ラッパー内の単一文又は其の子
		戻値：
			ラッパーに依存する束縛を導入するなら真
		"""
		# 所属の要約を子から親へ１度投影する
		return TreeFacts([node]).binding[node]

	@text.setter
	def text(self: Node, value: str) -> None:
		"""手書の木又は本文を直接持つダンプのテキストを保持する
		引数：
			self: 本文を設定するノード
			value: 原文の範囲に代わって保持するテキスト
		"""
		# 本文の設定
		self._text: str = value
		self.source: str|None = None
		self.comment_text: str|None = None
		# 終了
		return

	def __init__(self: Node, text: str, kind: str, type_: str) -> None:
		"""生ノードを種別 (N / U)・型・テキストで初期化する
		引数：
			self: 初期化する生ノード
			text: ノードの原文
			kind: 名前付の区分 (N / U)
			type_: ノード型
		"""
		# ノードの属性の初期化
		self.source: str|None = None
		self.field: str = ""
		self.start: int = -1
		self.end: int = -1
		self.kind: str = kind
		self.type: str = type_
		self.text: str = text
		self.children: list[Node] = []
		# 終了
		return

# 行から「マーカーの前の接頭辞」「N / U 区分」「型」「テキスト」を抽出する正規表現
_LINE: re.Pattern[str] = re.compile(r"^((?:\t|│\t)*)(?:├─|└─)\[([NU]):")

class AstDump(str):
	"""位置だけのダンプと，共有する原文の組"""

	def __new__(cls: type[AstDump], text: str, source: str) -> AstDump:
		"""既存の文字列の入口を保って原文を渡す
		引数：
			cls: 構築するダンプの型
			text: 位置を出したダンプの文字列
			source: 範囲の所有者である原文
		戻値：
			原文を伴うダンプの文字列
		"""
		# 原文を保持するダンプの生成
		result: AstDump = super().__new__(cls, text)
		result.source: str = source
		# 原文を伴う位置のダンプの返戻
		return result

def parse_spans(src: str, dump_text: str) -> list[Node]:
	"""バイト範囲を１度文字位置へ投影して，共有する原文の木を作る
	原文のバイト数 B とノード数 N に対して O(B+N)
	引数：
		src: ノードが共有する原文
		dump_text: 階層・種別・範囲・子の役割を持つ JSON の行
	戻値：
		原文を共有する最上位のノード
	送出例外：
		ValueError: 範囲又は階層が不正な場合
	"""
	# バイト位置と文字位置の対応の構築
	positions: dict[int, int] = { 0: 0 }
	byte: int = 0
	for idx, char in enumerate(src):
		byte += len(char.encode("utf-8"))
		positions[byte] = idx + 1
	roots: list[Node] = []
	stack: list[Node] = []
	depth: int
	kind: str
	name: str
	begin: int
	end: int
	field: str
	for line in dump_text.splitlines():
		depth, kind, name, begin, end, field = json.loads(line)
		if (
			not isinstance(depth, int) or depth < 0 or not depth < len(stack) + 1 or kind not in ("N", "U") or not isinstance(name, str) or
			not isinstance(field, str) or begin not in positions or end not in positions or end < begin
		):
			raise ValueError("invalid AST span")
		del stack[depth:]
		node: Node = Node("", kind, name)
		node.source, node.start, node.end = src, positions[begin], positions[end]
		node.field: str = field
		if stack:
			parent: Node = stack[-1]
			if node.start < parent.start or parent.end < node.end or parent.children and parent.children[-1].end > node.start:
				raise ValueError("AST span is outside its owner")
			parent.children.append(node)
		else:
			roots.append(node)
		stack.append(node)
	if len(roots) == 1:
		roots[0].start, roots[0].end = 0, len(src)
	# パーサーが補間の閉じのトークンへ取り込んだ前の空白（C# の外部スキャナー）は，トークンの綴りに含めず補間の中の空白とする（整形仕様 5.3）
	pending: list[Node] = list(roots)
	while pending:
		node = pending.pop()
		pending.extend(node.children)
		if node.type != "interpolation" or not node.children or node.children[-1].children:
			continue
		closing: Node = node.children[-1]
		text: str = closing.text
		if (body := text.lstrip(" \t\r\n")) != text and body and not body.strip("}"):
			closing.start += len(text) - len(body)
	# 原文を共有する根の列の返戻
	return roots

@lru_cache(maxsize=256) # 共有するダンプは最大２５６件
def dump_ast(code: str, ext: str) -> str:
	"""`dumpast` で完全な構文木の文字列を得る
	原文の文字数 L・パーサーの実行時間 T に対して O(L+T)
	引数：
		code: 解析するソース
		ext: 入力言語の拡張子
	戻値：
		`dumpast` の標準出力
	送出例外：
		RuntimeError: `dumpast` が失敗した場合
		OSError: 参照するファイルの読書き又は子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
	"""
	# パーサーに依る構文木の取得
	completed: subprocess.CompletedProcess[str] = subprocess.run(
		[str(DUMPAST), "--spans", "-", ext],
		input=code,
		capture_output=True,
		text=True,
		timeout=COMMAND_TIMEOUT,
		encoding="utf-8"
	)
	if completed.returncode:
		raise RuntimeError(f"dumpast failed ext={ext}: {completed.stderr}")
	# 構文木の文字列の返戻
	return AstDump(completed.stdout, code)

def css_identifier(text: str) -> str:
	"""CSS の識別子のエスケープを解き，関数名の所属を比較する
	識別子の文字数 L に対して O(L)
	引数：
		text: 識別子の原文
	戻値：
		エスケープを解いた識別子
	"""
	# CSS のエスケープのデコード
	# １６進の最大桁数と，其の直後の区切空白を１回で消費する
	parts: list[str] = []
	start: int = 0
	for match in re.finditer(r"\\(?:([0-9A-Fa-f]{1,6})(?:\r\n|[ \t\r\n\f])?|([^\r\n\f]))", text):
		parts.append(text[start:match.start()])
		if match.group(1):
			value: int = int(match.group(1), 16)
			parts.append(chr(value) if bool(value) and value < 0X110000 and not 0XD7FF < value < 0XE000 else "\ufffd") # Unicode の範囲外とサロゲートは置換文字とする
		else:
			parts.append(match.group(2))
		start = match.end()
	parts.append(text[start:])
	# 解いた識別子の返戻
	return "".join(parts)

def scss_interpolation_end(text: str, start: int) -> int|None:
	"""引用とコメントの中の閉じを除き，補間の対応する閉じの後を返す
	補間の長さ B に対して O(B)
	引数：
		text: 原文
		start: 開きの位置
	戻値：
		閉じの後の位置
		閉じを欠く場合又はコメントが閉じを取り込む場合は `None`
	"""
	# 補間の閉記号の走査
	depth: int = 1
	pos: int = start + 2
	while pos < len(text):
		if text[pos] == "\\":
			pos += 2
		elif text[pos] in "\"'":
			quote: str = text[pos]
			pos += 1
			while pos < len(text) and text[pos] != quote:
				pos += 2 if text[pos] == "\\" else 1
			pos += 1
		elif text.startswith("/*", pos):
			end: int = text.find("*/", pos + 2)
			if end < 0:
				# 閉じを欠くコメントの返戻
				return None
			pos = end + 2
		elif text.startswith("//", pos):
			end = text.find("\n", pos + 2)
			if end < 0:
				# コメントに閉じを取り込まれた補間の返戻
				return None
			pos = end
		else:
			if text[pos] == "{":
				depth += 1
			elif text[pos] == "}":
				depth -= 1
				if not depth:
					# 対応する閉じの後の位置の返戻
					return pos + 1
			pos += 1
	# 閉じを欠く補間の返戻
	return None

def css_value_source(
	lang: str,
	text: str,
	should_mask_expressions: bool = False,
	comments: list[str]|None = None
) -> tuple[str, dict[int, tuple[int, str, str]]]:
	"""引用符と URL の本文を独立に読み，外側の構文を解析する為のソースを返す
	ソース長 B に対して O(B)
	引数：
		lang: CSS 又は SCSS
		text: 原文
		should_mask_expressions: 行配置の照合で，補間の式も本文として覆うか（式の意味を比較する場合は偽）
		comments: 同じ走査で取得するコメント記録の格納先，不要なら `None`
	戻値：
		本文をマスクしたソースと，原文の開始・終端・種別・値
	"""
	# 引用と URL の保護範囲の収集
	masked: list[str] = list(text)
	values: dict[int, tuple[int, str, str]] = {}
	function: re.Pattern[str] = re.compile(r"(?:[-\w]|\\(?:[0-9A-Fa-f]{1,6}[ \t\r\n\f]?|[^\r\n\f]))+\(", re.ASCII)
	interpolation: re.Pattern[str] = re.compile(r"#\{\$[-A-Za-z_][-A-Za-z_0-9]*\}")
	line_end: re.Pattern[str] = re.compile(r"[\r\n\f]")
	pos: int = 0
	while pos < len(text):
		if (
			(call := function.match(text, pos) if not pos or not (text[pos - 1].isalnum() or text[pos - 1] in "_-.\\") else None) is not
			None and css_identifier(call.group()[:-1]).lower() == "url"
		):
			start: int = pos
			body_start: int = call.end()
			end: int = body_start
			while end < len(text) and text[end].isspace():
				end += 1
			if end < len(text) and text[end] in "\"'":
				pos = end
				continue
			body: list[str] = []
			part: int = body_start
			while end < len(text) and text[end] != ")":
				if lang == "scss" and text.startswith("#{", end):
					next_end: int|None = scss_interpolation_end(text, end)
					if next_end is None:
						# 閉じを欠く本文を保護せず，残りを繰り返して走査しない事の返戻
						return "".join(masked), values
					body.extend((text[part:end], "x"))
					part = end = next_end
				else:
					end += 2 if text[end] == "\\" else 1
			if end < len(text) and text[end] == ")" and (
				lang == "scss" or
				re.fullmatch(r'(?:\\[^\r\n\f]|[^\s"\'()\\])*', ("".join(body) + text[part:end] if body else text[body_start:end]).strip())
			):
				values[start] = end + 1, "css_url", text[body_start:end]
				masked[body_start:end] = "x" * (end - body_start)
				pos = end + 1
				continue
		interpolation_end: int|None = None
		if lang == "scss" and text.startswith("#{", pos):
			if should_mask_expressions:
				interpolation_end = scss_interpolation_end(text, pos)
				if interpolation_end is None:
					# 閉じを欠く補間を保護せず，残りを繰り返して走査しない事の返戻
					return "".join(masked), values
			elif match := interpolation.match(text, pos):
				interpolation_end = match.end()
		if interpolation_end is not None:
			end = interpolation_end
			values[pos] = end, "scss_interpolation", text[pos:end]
			masked[pos:end] = "x" * (end - pos)
			pos = end
			continue
		if text.startswith("/*", pos):
			end: int = text.find("*/", pos + 2)
			end = len(text) if end < 0 else end + 2
			if comments is not None:
				comments.append(text[pos:end])
			pos = end
			continue
		if lang == "scss" and text.startswith("//", pos):
			closing: re.Match[str]|None = line_end.search(text, pos + 2)
			end = closing.start() if closing is not None else len(text)
			if comments is not None:
				comments.append(text[pos:end])
			pos = end
			continue
		if text[pos] not in "\"'":
			if text[pos] == "\f":
				masked[pos] = "\n"
			pos += 1
			continue
		start: int = pos
		quote: str = text[pos]
		pos += 1
		part = pos
		string_parts: list[tuple[str, str]] = []
		while pos < len(text) and text[pos] != quote:
			if text[pos] == "\\":
				pos += 3 if text.startswith("\r\n", pos + 1) else 2
			elif lang == "scss" and text.startswith("#{", pos):
				interpolation_end = scss_interpolation_end(text, pos)
				if interpolation_end is None:
					break
				string_parts.extend(
					(("text", css_identifier(re.sub(r"\\(?:\r\n|[\r\n\f])", "", text[part:pos]))), ("expression", text[pos:interpolation_end]))
				)
				part = pos = interpolation_end
			elif text[pos] in "\r\n\f":
				break
			else:
				pos += 1
		if pos >= len(text) or text[pos] != quote:
			continue
		pos += 1
		kind: str = "css_string"
		if string_parts:
			string_parts.append(("text", css_identifier(re.sub(r"\\(?:\r\n|[\r\n\f])", "", text[part:pos - 1]))))
			value: str = json.dumps(string_parts, ensure_ascii=False)
			kind: str = "scss_string"
		else:
			body: str = text[start + 1:pos - 1]
			value: str = css_identifier(re.sub(r"\\(?:\r\n|[\r\n\f])", "", body))
		values[start] = pos, kind, value
		masked[start:pos] = "\"" + "x" * (pos - start - 2) + "\""
	# 保護本文の値と位置の返戻
	return "".join(masked), values

def css_empty_values(roots: list[Node]) -> list[Node]:
	"""閉波括弧の直前の空のカスタム値を，偽の欠落から空の値へ対応付ける
	ノード数 N と空白・コメントの長さ B に対して O(N+B)
	引数：
		roots: CSS の構文木
	戻値：
		実際のエラーを保持し，空の値だけを対応付けた木
	"""
	# 空のカスタム値の照合
	pending: list[Node] = list(roots)
	while pending:
		node: Node = pending.pop()
		if node.type == "block":
			for declaration, closing in zip(node.children, node.children[1:]):
				if declaration.type != "declaration" or closing.type != "}":
					continue
				if (
					len(parts := [child for child in declaration.children if not is_comment(child.type)]) == 3 and
					parts[0].type == "property_name" and css_identifier(parts[0].text).startswith("--") and
					len(css_identifier(parts[0].text)) > 2 and parts[1].type == ":" and parts[2].type == "MISSING" and
					parts[1].end <= parts[2].start <= closing.start and parts[2].start == parts[2].end and node.source is not None and
					re.fullmatch(r"(?:[ \t\r\n\f]|/\*[\s\S]*?\*/)*", node.source[parts[1].end:closing.start])
				):
					# セミコロンの在る空の値と同じ構造にし，値の空白は原文で照合する
					parts[2].type: str = "integer_value"
		pending.extend(node.children)
	# 対応付済の木の返戻
	return roots

def has_error(roots: list[Node]) -> bool:
	"""木グループ内に `ERROR` ノードが存在するか判定する
	O(n)（n は木グループのノード数）
	引数：
		roots: 最上位ノードの一覧
	戻値：
		`ERROR` 又は `MISSING` が有れば `True`
	"""
	# 木グループのエラーノードの走査
	pending: list[Node] = list(reversed(roots))
	while pending:
		node: Node = pending.pop()
		if node.type in ("ERROR", "MISSING"):
			# エラーを検出した事の返戻
			return True
		pending.extend(reversed(node.children))
	# エラーが無い事の返戻
	return False

def grammar_ext(lang: str) -> str:
	"""C 系の言語キーから，解析に使う `dumpast` の拡張子を返す
	引数：
		lang: C 系の言語キー
	戻値：
		`.h` は C++ の文法（整形仕様 3.1），其の他は言語キーの儘の拡張子
	"""
	# 言語キーの文法の拡張子の返戻
	return "cpp" if lang == "h" else lang

def parser_ext(lang: str) -> str:
	"""言語キーから，入力と候補の原文を読み直す `dumpast` の拡張子を返す（`.h` は C++ の文法）
	引数：
		lang: 言語キー
	戻値：
		`dumpast` の拡張子
	"""
	# 言語の表の拡張子又は C 系の文法の拡張子の返戻
	return "cpp" if lang == "h" else LANGS[lang][1] if lang in LANGS else grammar_ext(lang)

def css_syntax_source(lang: str, roots: list[Node], text: str) -> str:
	"""特殊な序数の記法とマップの区切を，生のパーサーが読める同値な表記へ揃える
	引用本文・URL・値の内側の空白を変更せず，マップの全要素のキー値を確認する
	ソース長 B・ノード数 N・囲みの深さ D に対して O(BD+N)
	引数：
		lang: CSS 又は SCSS
		roots: 独立した木
		text: 原文
	戻値：
		序数とマップの区切の空白だけを詰めたソース
	"""
	# 序数とマップの区切の収集
	removed: set[int] = set()
	spaced: set[int] = set()
	pending: list[Node] = list(roots)
	ordinal_names: set[str] = { "nth-child", "nth-last-child", "nth-last-of-type", "nth-of-type" }
	# 序数の間隙は空白・改行と，処理系が空白と同じく読み飛ばすコメント
	gap: str = r"(?:[ \t\r\n\f]|/\*[\s\S]*?\*/|//[^\r\n]*)*" if lang == "scss" else r"(?:[ \t\r\n\f]|/\*[\s\S]*?\*/)*"
	ordinal: re.Pattern[str] = re.compile(rf"\s*\(([+-]?[0-9]*[nN])({gap})([+-])({gap})([0-9]+)({gap})\)")
	while pending:
		node: Node = pending.pop()
		if (
			node.type in ("pseudo_class_selector", "pseudo_element_selector") and
			(name := next((child for child in node.children if child.type == "class_name"), None)) is not None and
			css_identifier(name.text).lower() in ordinal_names and (match := ordinal.match(text, name.end)) is not None
		):
			for group in 2, 4: # 序数の係数と定数項の空白の捕捉
				removed.update(range(match.start(group), match.end(group)))
			# 整数に密着したコメントは，詰めた値へ本文ごと繋がらない様に空白で区切る
			if match.group(6).startswith("/"):
				spaced.add(match.start(6))
		pending.extend(node.children)
	if lang == "scss":
		masked, _ = css_value_source(lang, text)
		pattern: re.Pattern[str] = (
			re.compile(r'/\*[\s\S]*?(?:\*/|$)|//[^\r\n]*|"(?:\\[\s\S]|[^"\\])*(?:"|$)|\'(?:\\[\s\S]|[^\'\\])*(?:\'|$)|\\[\s\S]|.')
		)
		stack: list[tuple[str, int, list[int], list[int]]] = []
		for token in pattern.finditer(masked):
			char: str = token.group()
			pos: int = token.start()
			if char in ("(", "[", "{"):
				stack.append((char, pos, [], []))
			elif char in (")", "]", "}") and stack:
				opening, begin, commas, colons = stack.pop()
				if (opening, char) not in (("(", ")"), ("[", "]"), ("{", "}")):
					continue
				previous: str = masked[begin - 1] if begin else ""
				if opening != "(" or previous and (previous.isalnum() or previous in "_-\\."):
					continue
				items: list[tuple[int, int]] = [
					(first, last) for first, last in zip([begin + 1, *(comma + 1 for comma in commas)], [*commas, pos]) if masked[first:last]
					.strip()
				]
				if len(items) != len(colons):
					continue
				pairs: list[tuple[int, int, int]] = []
				for (first, last), colon in zip(items, colons):
					if not first <= colon < last or not masked[first:colon].strip() or not masked[colon + 1:last].strip():
						pairs = []
						break
					pairs.append((first, colon, last))
				for first, colon, last in pairs:
					for start, end in (first, colon), (colon + 1, last):
						while start < end and masked[start].isspace():
							removed.add(start)
							start += 1
						while end > start and masked[end - 1].isspace():
							end -= 1
							removed.add(end)
			elif stack and char == ",":
				stack[-1][2].append(pos)
			elif stack and char == ":":
				stack[-1][3].append(pos)
	# 保護する本文を原文の儘に残したソースの返戻
	return "".join((" " if pos in spaced else "") + char for pos, char in enumerate(text) if pos not in removed)

def css_url_body(node: Node) -> str|None:
	"""通常のトークン列へ分解しない，引用符の無い URL の引数を返す
	直下の子の数 C・関数名と引数の文字数 B に対して O(C+B)
	引数：
		node: 関数呼出のノード
	戻値：
		保護する引数全体
		URL 又は引用符の無い引数でなければ `None`
	"""
	# URL の引数の境界の照合
	if node.type != "call_expression":
		# URL の形でない事の返戻
		return None
	named: list[Node] = Node.get_named_children(node)
	if len(named) != 2 or css_identifier(named[0].text.rsplit(":", 1)[-1]).strip().lower() != "url":
		# URL の関数でない事の返戻
		return None
	body: str = named[1].text if named[1].type == "css_url" else named[1].text[1:-1]
	# 引用形は通常の文字列の保護へ渡す
	# 引用形を通常の文字列へ渡す URL 本文の返戻
	return None if body.lstrip().startswith(("\"", "'")) else body.strip(" \t\r\n\f")

def parse_dump(dump_text: str, src: str|None = None) -> list[Node]:
	"""`dumpast` の全出力を解析し最上位の木グループを返す
	O(n)（n は入力文字数）
	引数：
		dump_text: `dumpast` の出力
		src: 物理位置の比較用の原文（構文木が含めない先頭空白も保つ）
	戻値：
		最上位ノードの一覧
	送出例外：
		ValueError: 出力の行又はノード値が不正な場合
		json.JSONDecodeError: 読み込んだ内容が有効な JSON でない場合
	"""
	# ダンプの行の解析
	if src is None:
		src = getattr(dump_text, "source", None)
	if dump_text.startswith("["):
		if src is None:
			raise ValueError("AST spans require their source")
		# 保護データと埋込の所属を投影した木の返戻
		return prepare_roots(parse_spans(src, dump_text), src)
	# 構文木のテキストの読取の準備
	roots: list[Node] = []
	stack: list[tuple[int, Node]] = []
	# 構文木の各行からのノードの復元
	for line in dump_text.split("\n"):
		if not line.strip():
			continue
		matched: re.Match[str]|None = _LINE.match(line)
		if not matched:
			raise ValueError(f"invalid AST dump line: {line!r}")
		depth: int = matched.group(1).count("\t")
		tail: str = line[matched.end():]
		node_type: object
		end: int
		node_type, end = json.JSONDecoder().raw_decode(tail)
		if tail[end:end + 2] != "] ":
			raise ValueError(f"invalid AST node type: {line!r}")
		text: object = json.loads(tail[end + 2:])
		if not isinstance(node_type, str) or not isinstance(text, str):
			raise ValueError("AST node type and text must be strings")
		# 親子関係と根の構築
		node: Node = Node(text, matched.group(2), node_type)
		while stack and stack[-1][0] >= depth:
			stack.pop()
		if stack:
			stack[-1][1].children.append(node)
		else:
			roots.append(node)
		stack.append((depth, node))
	# 根の範囲から省かれた先頭空白を位置の比較へ戻す
	if src is not None and len(roots) == 1:
		roots[0].text: str = src
	# 木グループの返戻
	return roots

def prepare_roots(roots: list[Node], src: str) -> list[Node]:
	"""停止ディレクティブのデータと，解析出来る埋込の子を所属へ投影する
	親子の解析費用 P・ノード数 N・本文の文字数 L に対して O(P+N+L)
	引数：
		roots: 原文の範囲を持つ構文木
		src: 親の原文
	戻値：
		保護データと埋込の子の所属を分けた同じ根の列
	送出例外：
		RuntimeError: 埋込のパーサーが失敗した場合
		OSError: パーサーを起動出来ない場合
		ValueError: 子の位置のダンプが不正な場合
		subprocess.TimeoutExpired: 子の解析が制限時間内に完了しない場合
	"""
	# 停止ディレクティブと埋込内容の投影
	if len(roots) == 1 and roots[0].type == "program" and any(child.type == "php_tag" for child in roots[0].children):
		root: Node = roots[0]
		for idx, statement in enumerate(root.children):
			if statement.type != "expression_statement":
				continue
			calls: list[Node] = Node.get_named_children(statement)
			if (len(calls) != 1 or calls[0].type != "function_call_expression") or (
				len(parts := Node.get_named_children(calls[0])) != 2 or parts[0].type != "name" or parts[0].text.lower() != "__halt_compiler" or
				parts[1].type != "arguments" or Node.get_named_children(parts[1]) or not any(child.text == ";" for child in statement.children)
			):
				continue
			tail: Node = Node("", "N", "protected_php_tail")
			tail.source, tail.start, tail.end = src, statement.end, len(src)
			# エラー一般を免除せず，停止位置より後だけを未解析データとして分ける
			root.children[idx + 1:] = [tail]
			break
	pending: list[Node] = list(reversed(roots))
	while pending:
		node: Node = pending.pop()
		if node.type in ("script_element", "style_element"):
			if (start := next((child for child in node.children if child.type == "start_tag"), None)) is not None:
				name: str = "script" if node.type == "script_element" else "style"
				lang: str|None = embedded_language(name, start.text[len(name) + 1:-1])
				for child in node.children:
					if child.type == "raw_text" and lang is not None:
						body: str = child.text
						if body[(prefix := len(body) - len(body.lstrip(" \t\r\n"))):prefix + 1] == "\ufeff":
							body = body[:prefix] + " " + body[prefix + 1:]
						child.children: list[Node] = parse_dump(dump_ast(body, LANGS.get(lang, (lang, lang))[1]), body)
						if lang in ("css", "scss"):
							child.children: list[Node] = css_comparison_roots(lang, child.children)
						if lang == "javascript" and unescape(
							next(
								(
									next((value for value in attr.groups()[1:] if value is not None), "") for attr in
									ATTRIBUTE.finditer(start.text[len(name) + 1:-1]) if attr.group(1).lower() == "type"
								),
								""
							)
						).strip().lower() == "module":
							child.children[0].type: str = "module"
						child.type: str = "embedded:" + lang
			continue
		pending.extend(reversed(node.children))
	# 原文を共有する根の列の返戻
	return roots

def css_comparison_roots(lang: str, roots: list[Node]) -> list[Node]:
	"""文字列と非引用 URL を独立に読み，本文の誤読を外側の構造へ伝えない
	ソース長 B・ノード数 N・囲みの深さ D と再解析費用 P に対して O(BD+N+P)
	引数：
		lang: CSS 又は SCSS
		roots: 独立した原文の木
	戻値：
		本文を値として保持し，同値なソースを再解析した木
	"""
	# CSS の解析用ソースの取得
	text: str = "".join(root.text for root in roots)
	if (logical := css_syntax_source(lang, roots, text)) != text:
		text = logical
		roots = parse_dump(dump_ast(text, LANGS[lang][1]), text)
	logical, values = css_value_source(lang, text)
	masked: list[str] = list(logical)
	has_empty_include: bool = False
	if lang == "scss":
		pending_includes: list[Node] = list(roots)
		while pending_includes:
			node: Node = pending_includes.pop()
			if node.type in ("include_statement", "mixin_statement"):
				for child in node.children:
					if child.type in ("ERROR", "arguments", "parameters") and re.fullmatch(r"\([ \t\r\n\f]*\)", child.text):
						masked[child.start:child.end] = " " * (child.end - child.start)
						has_empty_include = True
			pending_includes.extend(node.children)
	if not values and not has_empty_include and logical == text:
		# 文字列と空の `include` の引数を持たない原文の返戻
		return css_empty_values(scss_argument_roots(text, roots) if lang == "scss" else roots)
	logical: str = "".join(masked)
	result: list[Node] = parse_dump(dump_ast(logical, LANGS[lang][1]), logical)
	if lang == "scss":
		result = scss_argument_roots(logical, result)
	pending: list[Node] = list(result)
	while pending:
		node: Node = pending.pop()
		node.source: str|None = text
		if (
			node.type in ("call_expression", "plain_value", "string_value") and node.start in values and node.end == values[node.start][0]
		):
			_, node.type, node.text = values[node.start]
			node.children: list[Node] = []
		else:
			if css_url_body(node) is not None:
				head, arguments = Node.get_named_children(node)
				start: int = head.start + head.text.rfind(":") + 1
				while start < head.end and text[start].isspace():
					start += 1
				if start in values and node.end == values[start][0]:
					_, arguments.type, arguments.text = values[start]
					arguments.children: list[Node] = []
			pending.extend(child for child in node.children if child.type != "css_url")
	# デコード値と外側の構造を保持した木の返戻
	return css_empty_values(result)

def scss_argument_roots(text: str, roots: list[Node]) -> list[Node]:
	"""閉丸括弧前の空白で誤読した実引数列を，原文の位置へ対応付ける
	ソース長 B・ノード数 N と高々２回の再解析費用 P に対して O(B+N+P)
	引数：
		text: 解析用のソース
		roots: 同じソースの独立した木
	戻値：
		完全な実引数列だけを修復し，残るエラーの原文を保持した木
	"""
	# SCSS の実引数の原文位置の照合
	if not has_error(roots):
		# エラーの無い木の返戻
		return roots
	closers: set[int] = set()
	pending: list[Node] = list(roots)
	while pending:
		node: Node = pending.pop()
		if node.type == ")" and node.text == ")":
			closers.add(node.start)
		pending.extend(node.children)
	if not closers:
		# 実在する閉丸括弧を持たない木の返戻
		return roots
	# 引用・コメント・エスケープを先に読み，行コメントの終端改行も保持する
	pattern: re.Pattern[str] = re.compile(
		r"\\[\s\S]|/\*[\s\S]*?(?:\*/|$)|//[^\r\n]*(?:\r\n|[\r\n]|$)[ \t\r\n\f]*"
		r"|\"(?:\\[\s\S]|[^\"\\])*(?:\"|$)|'(?:\\[\s\S]|[^'\\])*(?:'|$)|[ \t\r\n\f]+"
	)
	gaps: dict[int, int] = {
		match.end(): match.start() for match in pattern.finditer(text) if match.end() in closers and match.group().isspace()
	}
	if not gaps:
		# 修復する空白を持たない木の返戻
		return roots
	# 試読と，試読で確認出来た空白だけの再読を順に行う
	for _ in range(2):
		positions: list[int] = []
		begin: int = 0
		for end, start in gaps.items():
			positions.extend(range(begin, start))
			begin = end
		positions.extend(range(begin, len(text)))
		logical: str = "".join(text[pos] for pos in positions)
		result: list[Node] = parse_dump(dump_ast(logical, "scss"), logical)
		confirmed: set[int] = set()
		work: list[Node] = list(result)
		while work:
			node = work.pop()
			if node.type in ("ERROR", "MISSING"):
				continue
			if node.type == "include_statement":
				for child in node.children:
					if (
						child.type == "arguments" and not has_error([child]) and child.children and (closing := child.children[-1]).type == ")" and
						closing.text == ")"
					):
						confirmed.add(positions[closing.start])
			work.extend(node.children)
		if not set(gaps).issubset(confirmed):
			gaps = { end: start for end, start in gaps.items() if end in confirmed }
			if not gaps:
				# 完全な実引数列を確認出来ない木の返戻
				return roots
			continue
		# 半開区間の両端を別々に戻し，保護本文に含まれる空白を失わない
		work = list(result)
		while work:
			node = work.pop()
			start: int = node.start
			end: int = node.end
			node.start: int = positions[start] if start < len(positions) else len(text)
			node.end: int = positions[end - 1] + 1 if start < end else node.start
			node.source: str|None = text
			work.extend(node.children)
		for root in result:
			root.start: int = 0
			root.end: int = len(text)
		# 原文の位置へ戻した木の返戻
		return result
	# 対応を確定出来ない場合は元の保護領域を維持する
	# 対応を確定出来ない場合の元の保護領域の返戻
	return roots

def is_paren_wrapper(node_type: str) -> bool:
	"""括弧ラッパーのノード（`parenthesized_expression` / `_statements` 等）か判定する
	型名の文字数 L に対して O(L)
	引数：
		node_type: ノード型
	戻値：
		括弧ラッパーなら `True`
	"""
	# 括弧ラッパーの判定の返戻
	return "parenthe" in node_type

def source_leaves(roots: list[Node]) -> list[tuple[Node, int, int]]:
	"""コメントを分解せず，原文に対応する葉と範囲を返す
	ノード数 N・原文の文字数 L に対して O(N+L)
	引数：
		roots: 原文を持つ構文木
	戻値：
		原文順の葉と開始・終端の位置
	送出例外：
		RuntimeError: ノードの本文を所有範囲に対応付けれない場合
	"""
	# 原文に対応する葉の収集
	found: list[tuple[Node, int, int]] = []
	pending: list[Node] = list(reversed(roots))
	while pending:
		if is_comment((node := pending.pop()).type) or node.type.startswith("embedded:") or not node.children:
			if node.start < 0:
				raise RuntimeError("AST source positions are required")
			found.append((node, node.start, node.end))
		else:
			pending.extend(reversed(node.children))
	# 先行順の葉は原文順なので，再照合も整列も行わない
	# 原文順に取得した葉の返戻
	return found

# 正規形ノード＝（型，葉のテキスト又は `None`，子のタプル）
NormNode: TypeAlias = tuple[str, str | None, tuple["NormNode", ...]]

def is_numeric_literal(node_type: str) -> bool:
	"""数値リテラルノードか判定する（表記揺正規化の対象）
	型名の文字数 L に対して O(L)
	引数：
		node_type: ノード型
	戻値：
		数値リテラルなら `True`
	"""
	# 数値の種別名の照合
	lowered: str = node_type.lower()
	if "string" in lowered or "char" in lowered or "symbol" in lowered:
		# 値を保持すべき文字列系を対象外とする事の返戻
		return False
	# 数値ヒントに該当するかの返戻
	return any(hint in lowered for hint in NUMERIC_HINTS)

def is_content_leaf(node_type: str) -> bool:
	"""空白も値の一部と為る内容の葉（文字列・ヒアドキュメントの本文等）か判定する
	型名の文字数 L に対して O(L)
	引数：
		node_type: ノード型
	戻値：
		内容の葉なら `True`
	"""
	# 本文の葉の種別名の照合
	lowered: str = node_type.lower()
	# 内容の葉に当たるかの返戻
	return any(hint in lowered for hint in CONTENT_HINTS)

def is_content_body(node_type: str) -> bool:
	"""文字列・ヒアドキュメントの本文（区切記号を除く実内容）ノードか判定する
	型名の文字数 L に対して O(L)
	引数：
		node_type: ノード型
	戻値：
		内容本文ノードなら `True`
	"""
	# 本文のコンテナーの種別名の照合
	lowered: str = node_type.lower()
	# 本文ノード（`string_content` / `heredoc_content` / `string_fragment` 等，区切記号は除外）に該当するかの返戻
	return "content" in lowered or "fragment" in lowered

def active_macros(ancestors: Ancestors, node: Node, names: set[str], lang: str) -> set[str]:
	"""原文の位置で有効又は条件付のマクロ名を，共有する履歴から求める
	初回は木のノード数 N と履歴数 M に対して O(N+M log M)，照会は名前数 K に対して O(K log M)
	引数：
		ancestors: 原文の文脈
		node: 照会位置
		names: 照会する名前
		lang: 言語キー
	戻値：
		置換の可能性を除外出来ない名前
	"""
	# マクロの有効履歴の取得
	facts: TreeFacts = ancestors.get_facts()
	facts.prepare_macro_events(ancestors, lang)
	active: set[str] = set()
	for name in names:
		events: list[tuple[int, bool]] = facts.macro_events.get(name, [])
		if (position := bisect_right(events, (node.start, True)) - 1) > -1 and events[position][1]:
			active.add(name)
	# 条件分岐の中の取消を確定としない履歴の返戻
	return active

def comparison_paren_nodes(facts: TreeFacts, parents: dict[Node, Node|None], ordered: list[Node]) -> set[Node]:
	"""実引数の比較が，後続の閉じと型引数の並びへ結合し得る括弧を求める
	必須の丸括弧を持つ呼出の中の比較は外の閉じへ数えず，実引数列毎に右から１度だけ読む
	ノード数 N に対して O(N)
	引数：
		facts: 原文の子とラッパーの共有要約
		parents: 原文の直接の親
		ordered: 原文順のノード
	戻値：
		型引数の開きへ結合し得る比較の最外のラッパー
	"""
	# 型引数と比較の境界の収集
	found: set[Node] = set()
	for args in ordered:
		call: Node|None = parents[args]
		if args.type != "argument_list" or call is None or call.type != "call_expression":
			continue
		has_close: bool = False
		for part in reversed(facts.named[args]):
			inner: Node|None = facts.inner[part]
			if inner is None or inner.type != "binary_expression":
				continue
			operator: Node|None = next((child for child in inner.children if child.field == "operator"), None)
			if operator is None:
				continue
			if operator.text in (">", ">>"):
				has_close = True
			elif has_close and operator.text == "<" and part.type == "parenthesized_expression":
				left: Node|None = next((child for child in inner.children if child.field == "left"), None)
				while left is not None and left.children:
					left = next((child for child in reversed(left.children) if not is_comment(child.type)), None)
				if left is not None and left.type in ("field_identifier", "identifier", "type_identifier"):
					found.add(part)
	# 同じ実引数列の開きの候補だけを残し，通常の比較の閉じを意味のマーカーへ数えない結果の返戻
	return found

def cpp_token_role(text: str) -> str:
	"""前処理の代替記号を役割へ対応付け，原文の綴りとは分ける
	引数：
		text: 前処理トークンの綴り
	戻値：
		同じ働きを持つ基本記号
	"""
	# 綴りを観測する文字列化へは此の対応を適用しない
	return { "%:": "#", "%:%:": "##" }.get(text, text)

def cpp_phase_tokens(text: str) -> Iterator[CppToken]:
	"""論理行を読み，`include` のヘッダー名の内部をコメントへ読み替えない
	ソース長 N に対して O(N)
	引数：
		text: 行継続を結合したソース
	戻値：
		指示のヘッダー名を独立させたトークン列
	"""
	# 前処理トークンの走査
	pos: int = 0
	is_line_start: bool = True
	is_command: bool = False
	should_expect_header: bool = False
	while pos < len(text):
		token: CppToken = next(logical_tokens(text, pos))
		if token.kind == "punct" and text.startswith("%:", pos):
			end: int = pos + (4 if text.startswith("%:%:", pos) else 2)
			token = CppToken("punct", pos, end, text[pos:end])
		if (
			should_expect_header and token.text == "<" and -1 < (end := text.find(">", pos + 1)) and
			not any(char in "\r\n" for char in text[pos:end])
		):
			token = CppToken("header", pos, end + 1, text[pos:end + 1])
		pos = token.end
		if token.kind == "space":
			if "\n" in token.text or "\r" in token.text:
				is_line_start = True
				is_command = False
				should_expect_header = False
		elif token.kind != "comment":
			should_expect_header = is_command and token.text in ("import", "include", "include_next")
			is_command = is_line_start and cpp_token_role(token.text) == "#"
			is_line_start = False
		yield token

def cpp_directive_source(text: str) -> str:
	"""代替記号の指示の開始だけを，同じ長さの解析用表記へ対応付ける
	原文長 L に対して O(L)
	引数：
		text: 論理行のソース
	戻値：
		引用と置換本文を保持した解析用ソース
	"""
	# 指示の開始記号の照合
	if "%:" not in text:
		# 対応を要しない原文の返戻
		return text
	chars: list[str] = list(text)
	is_start: bool = True
	for token in cpp_phase_tokens(text):
		if token.kind == "space":
			if "\n" in token.text or "\r" in token.text:
				is_start = True
		elif token.kind != "comment":
			if is_start and token.text == "%:":
				chars[token.start:token.end] = "# "
			is_start = False
	# 位置を保った指示の表記の返戻
	return "".join(chars)

def preprocessor_paths(node: Node, is_conditional: bool, is_inactive: bool) -> list[tuple[Node, bool, bool]]:
	"""整数定数の条件だけを確定し，枝毎の前処理の状態を子へ渡す
	直接の子数 N と条件の文字数 B に対して O(N+B)
	引数：
		node: 前処理の枝又は通常の構文
		is_conditional: 外側の未確定条件
		is_inactive: 外側の不成立の枝
	戻値：
		子と，未確定・不成立の状態の列
	"""
	# 前処理の枝の分類
	if node.type not in ("preproc_elif", "preproc_elifdef", "preproc_if", "preproc_ifdef"):
		# 通常の構文と `else` は，外側の状態を其の儘引き継ぐ
		# 外側の前処理の状態を引き継ぐ子の返戻
		return [(child, is_conditional, is_inactive) for child in node.children]
	condition: Node|None = next((child for child in node.children if child.field == "condition"), None)
	value: str = condition.text.strip() if condition is not None else ""
	is_known: bool = bool(re.fullmatch(r"(?:0[xX][0-9a-fA-F]+|0[0-7]*|[1-9][0-9]*)", value))
	is_selected: bool = is_known and any(char != "0" for char in (value[2:] if value.startswith(("0X", "0x")) else value))
	# 確定した枝だけを有効とし，未知の条件は何方の枝も未確定として渡す
	# 確定した枝だけを有効とする子の返戻
	return [
		(
			child,
			is_conditional or not is_known,
			is_inactive or
			is_known and (is_selected if child.type in ("preproc_elif", "preproc_elifdef", "preproc_else") else not is_selected)
		) for child in node.children
	]

# 関数形式マクロの名前の後で，空白・行継続・コメントを挟んだ開括弧（展開の条件）
CPP_INVOCATION_OPEN: re.Pattern[str] = re.compile(r"(?:\s|\\\r?\n|/\*[\s\S]*?\*/|//[^\n]*\n)*\(")

class DeclaredExpansions:
	"""入力中の定義・取消から，使用位置で名前が取り得る全ての展開が外側の演算子と結合しない１つの項かを求める（整形仕様 6.4）
	条件の枝を問わず使用位置より前の全ての定義・取消を取り得る状態とし，取消の後と定義の無い名前は１つの語とする
	別名と呼出だけの置換は，其の名前の使用位置での展開で判定する（マクロは使用位置で展開する為）
	名前と，使用位置より前の定義・取消の数の組毎に，初回は其の名前の定義の数 M に対して O(M log(M+1))，再利用は O(log(M+1))
	"""

	def is_atomic(self: DeclaredExpansions, alias: str, position: int) -> bool:
		"""使用位置で名前が取り得る全ての展開が，外側の演算子と結合しない１つの項か
		使用位置より前の定義・取消の数の組毎に，辿る名前の定義の総数 M に対して初回 O(M log(M+1))，再利用は O(log(M+1))
		引数：
			self: 展開の判定
			alias: 使用する名前
			position: 使用位置
		戻値：
			全ての展開が１つの項なら真（循環する別名は偽）
		"""
		# 使用位置より前の全ての定義・取消を，別名の判定を先に済ませる作業列で辿る
		epoch: int = bisect_right(self.epochs, position)
		# 名前と，再開する定義の番号に１を足した値（０は初回）
		pending: list[tuple[str, int]] = [(alias, 0)]
		while pending:
			name, resume = pending.pop()
			key: tuple[str, int] = name, epoch
			if not resume:
				if key in self.cache:
					continue
				# 判定中の名前へ戻る循環は確定しない
				self.cache[key] = False
			events: list[tuple[int, str, bool, Node|None]] = (
				self.definitions.get(name, [])[:bisect_right(self.positions.get(name, []), position)]
			)
			is_atomic: bool|None = True
			for idx in range(max(resume - 1, 0), len(events)):
				start, replacement, is_function_like, _ = events[idx]
				if (
					start in self.undefinitions or replacement.startswith(("(", "\"", "'")) or
					re.fullmatch(r"[0-9][A-Za-z_0-9.]*|[A-Za-z_]\w*(?:\[[0-9]+\])+", replacement) is not None
				):
					continue
				callee: re.Match[str]|None = None if is_function_like else re.match(r"[A-Za-z_]\w*(?=\(|$)", replacement)
				if callee is not None and (callee[0], epoch) not in self.cache:
					# 別名を判定してから此の定義を再開する
					pending.extend(((name, idx + 1), (callee[0], 0)))
					is_atomic = None
					break
				if callee is None or not self.cache[callee[0], epoch]:
					is_atomic = False
					break
			if is_atomic is not None:
				self.cache[key] = is_atomic
		# 判定結果の返戻
		return self.cache[alias, epoch]

	def __init__(
		self: DeclaredExpansions,
		definitions: dict[str, list[tuple[int, str, bool, Node|None]]],
		positions: dict[str, list[int]],
		undefinitions: set[int]
	) -> None:
		"""名前毎の定義・取消の記録を共有する
		引数：
			self: 構築する展開の判定
			definitions: 名前毎の原文順の定義・取消（位置・置換・関数形式か・囲む条件の枝）
			positions: 名前毎の定義・取消の原文順の位置
			undefinitions: 取消の位置
		"""
		# 記録と判定結果の共有
		self.definitions: dict[str, list[tuple[int, str, bool, Node|None]]] = definitions
		self.positions: dict[str, list[int]] = positions
		self.undefinitions: set[int] = undefinitions
		self.epochs: list[int] = sorted(position for events in positions.values() for position in events)
		self.cache: dict[tuple[str, int], bool] = {}
		# 終了
		return

def macro_paren_nodes(ancestors: Ancestors, lang: str) -> set[Node]:
	"""原文の前処理・束縛・実引数の構造から，括弧の端を意味比較へ残すノードを投影する
	重なるラッパーの外層だけを比較し，実引数の文字列化は独立した観測検査へ任せる
	ノード数 N・履歴数 M・本文長 B・木の深さ D・別名の総照会数 Q・定義・取消とインクルードの数 E に対して O(B+ND+(N+Q+M)log(M+1)+QED)
	引数：
		ancestors: 同じ原文の木と意味の要約を持つ，空でない文脈
		lang: C 系の言語キー
	戻値：
		非マクロの事実が無い単独名，又はマクロの結合・型引数との区別を保護する最外のラッパー
	送出例外：
		ValueError: 原文の木を持たない所属を渡した場合
		IndexError: 空の文脈を渡した場合
		RuntimeError: 祖先の親リンクが宣言した深さと矛盾する場合
	"""
	# マクロと束縛の位置の収集
	facts: TreeFacts = ancestors.get_facts()
	root: Node = ancestors[-len(ancestors)]
	definitions: dict[str, list[tuple[int, str, bool|None]]] = {}
	declared_definitions: dict[str, list[tuple[int, str, bool, Node|None]]] = {}
	# 到達しない枝の中の定義・取消と，其の内の取消の位置
	inactive_definitions: dict[str, list[tuple[int, str, bool, Node|None]]] = {}
	inactive_undefinitions: set[int] = set()
	# 到達しない枝の中のノードと，インクルードの位置・枝・到達しない枝に在るか
	dead: set[Node] = set()
	boundaries: list[tuple[int, Node|None, bool]] = []
	# 取消の位置
	undefinitions: set[int] = set()
	includes: list[int] = []
	parents: dict[Node, Node|None] = {}
	scopes: dict[Node, Node] = {}
	outer_scopes: dict[Node, Node|None] = { root: None }
	bindings: dict[Node, dict[str, int]] = { root: {} }
	scalar_bindings: dict[Node, set[str]] = { root: set() }
	# 有効範囲毎の，其の範囲を囲む最も内側の条件分岐の枝（無ければ `None`）
	scope_branches: dict[Node, Node|None] = { root: None }
	# ノード自身又は其の祖先で最も内側の条件分岐の枝（無ければ `None`）
	branches: dict[Node, Node|None] = {}
	ordered: list[Node] = []
	pending: list[tuple[Node, Node|None, Node, bool, bool]] = [(root, None, root, False, False)]
	while pending:
		part, parent, scope, is_conditional, is_inactive = pending.pop()
		parents[part] = parent
		# 此のノードを囲む最も内側の条件分岐の枝
		enclosing: Node|None = branches[parent] if parent is not None else None
		branches[part] = part if part.type in PREPROCESSOR_BRANCHES else enclosing
		if part is not root and part.type in (
			"compound_statement",
			"field_declaration_list",
			"for_range_loop",
			"for_statement",
			"function_definition",
			"lambda_expression",
			"namespace_definition",
			"template_declaration"
		):
			outer_scopes[part] = scope
			bindings[part] = {}
			scalar_bindings[part] = set()
			scope_branches[part] = enclosing
			scope: Node|None = part
		scopes[part] = scope
		ordered.append(part)
		if is_inactive:
			dead.add(part)
		if part.type == "preproc_include":
			if not is_inactive:
				includes.append(part.start)
			# 未読のインクルードは，其の後の使用でマクロの状態を確定しない境界とする（整形仕様 5.7.2）
			include_branch: Node|None = parent
			while include_branch is not None and include_branch.type not in PREPROCESSOR_BRANCHES:
				include_branch = parents[include_branch]
			boundaries.append((part.start, include_branch, is_inactive))
		if part.type in ("preproc_call", "preproc_def", "preproc_function_def") and (
			match := re.match(
				r"#\s*(define|undef)\s+([A-Za-z_]\w*)",
				cpp_directive_source(cpp_source(part.text, lang in ("cpp", "h")).text)
			)
		) is not None:
			body: str = ""
			declared_body: str = ""
			if (
				part.type in ("preproc_def", "preproc_function_def") and
				(value := next((item for item in part.children if item.type == "preproc_arg"), None)) is not None
			):
				replacement: list[CppToken] = [
					item for item in cpp_tokens(value.text, lang in ("cpp", "h")) if item.kind not in ("comment", "space")
				]
				# 置換の頭から始まる囲みの閉じの位置（囲みで始まらなければ -1）
				group_end: int = -1
				head: int = 1 if len(replacement) > 2 and replacement[0].kind == "identifier" and replacement[1].text == "(" else 0
				if len(replacement) > head + 1 and replacement[head].text == "(":
					depth: int = 0
					for position in range(head, len(replacement)):
						depth += (replacement[position].text in ("(", "[", "{")) - (replacement[position].text in (")", "]", "}"))
						if not depth:
							group_end = position
							break
				if len(replacement) == 1 and replacement[0].kind in ("identifier", "literal", "number"):
					declared_body = replacement[0].text
				elif (
					group_end == len(replacement) - 1 or re.fullmatch(r"[A-Za-z_]\w*(?:\[[0-9]+\])+", "".join(item.text for item in replacement))
				):
					# 全体を１対の括弧で包む置換と，其の形の関数形式マクロの呼出だけの置換は，外側の演算子と結合しない
					declared_body = "".join(item.text for item in replacement)
				if part.type == "preproc_def" and not head:
					body = declared_body
			# 条件の枝の中の定義は，同じ枝の中の使用だけが其の置換を確定する
			branch: Node|None = parent
			while branch is not None and branch.type not in PREPROCESSOR_BRANCHES:
				branch = parents[branch]
			if is_inactive:
				# 到達しない枝の中の定義・取消は，其の枝の中の後の使用だけの状態とする（整形仕様 5.7.2 の条件分岐毎の記録）
				inactive_definitions.setdefault(match[2], []).append((part.start, declared_body, part.type == "preproc_function_def", branch))
				if match[1] == "undef":
					inactive_undefinitions.add(part.start)
			else:
				if match[1] == "undef":
					undefinitions.add(part.start)
				declared_definitions.setdefault(match[2], []).append((part.start, declared_body, part.type == "preproc_function_def", branch))
				definitions.setdefault(match[2], []).append(
					(part.start, "" if is_conditional else body, None if is_conditional else part.type == "preproc_function_def")
				)
		if not is_inactive and part.type in (
			"alias_declaration",
			"declaration",
			"enumerator",
			"field_declaration",
			"function_definition",
			"optional_parameter_declaration",
			"parameter_declaration",
			"type_definition",
			"variadic_parameter_declaration"
		):
			for child in part.children:
				if child.field not in ("declarator", "name"):
					continue
				decl: Node|None = child
				# パックの宣言子 `...x` も括弧の宣言子と同じく，名前付の子が導入名を持つ
				while decl is not None and decl.type not in ("field_identifier", "identifier", "type_identifier"):
					decl = next(
						(
							item for item in decl.children if item.field == "declarator" or
							item.kind == "N" and (is_paren_wrapper(decl.type) or decl.type == "variadic_declarator")
						),
						None
					)
				owner: Node = outer_scopes[scope] or scope if part.type == "function_definition" else scope
				# 未確定の条件分岐の中の宣言は，同じ枝の中で開いた有効範囲の使用だけを束縛し，枝の外の使用へ束縛を推定しない（整形仕様 5.7）
				if decl is not None and (not is_conditional or enclosing is not None and scope_branches.get(owner) is enclosing):
					bindings[owner].setdefault(decl.text, decl.start)
					if child is decl and any(item.field == "type" and item.type == "primitive_type" for item in part.children):
						scalar_bindings[owner].add(decl.text)
		paths: list[tuple[Node, bool, bool]] = preprocessor_paths(part, is_conditional, is_inactive)
		if part.type == "preproc_ifdef" and not is_conditional and not is_inactive and not includes:
			# 未読のインクルードと定義の前の `#ifdef` / `#ifndef` は，名前が未定義の状態で枝を確定する（整形仕様 5.7.2）
			name: Node|None = next((child for child in part.children if child.field == "name"), None)
			if (
				name is not None and name.text not in definitions and
				(keyword := part.children[0].type if part.children else "") in ("#ifdef", "#ifndef")
			):
				paths = [
					(child, False, (child.type in ("preproc_elif", "preproc_elifdef", "preproc_else")) == (keyword == "#ifndef")) for child, _, _ in
					paths
				]
		pending.extend((child, part, scope, branch, dead) for child, branch, dead in reversed(paths))
	includes.sort()
	for events in definitions.values():
		events.sort()
	declared_positions: dict[str, list[int]] = {}
	for name, declared_events in declared_definitions.items():
		declared_events.sort(key=lambda event: event[0])
		declared_positions[name] = [event[0] for event in declared_events]
	declared_expansions: DeclaredExpansions = DeclaredExpansions(declared_definitions, declared_positions, undefinitions)
	def is_in_arm(branch: Node|None, node: Node) -> bool:
		"""条件分岐の腕の中の定義が，使用と同じ腕に在るか調べる（同じ指示の別の腕 `#elif`, `#else` は其の指示のノードの子孫に為る）
		木の深さ D に対して O(D)
		引数：
			branch: 定義を囲む最も内側の条件分岐の枝（無ければ `None`）
			node: 使用
		戻値：
			使用が定義と同じ腕に在れば真
		"""
		# 使用から枝迄の親の経路と，枝の直下の子の照合
		arm: Node = node
		ancestor: Node|None = parents[node]
		while ancestor is not None and ancestor is not branch:
			arm, ancestor = ancestor, parents[ancestor]
		# 枝に着き，其の直下の子が別の腕でない事の返戻
		return ancestor is branch and (branch is None or arm.type not in ("preproc_elif", "preproc_elifdef", "preproc_else"))
	def is_applicable(branch: Node|None, is_event_inactive: bool, node: Node) -> bool|None:
		"""条件分岐の枝の中の事象が，使用の状態を決めるか，変えないか，確定させないかを調べる（整形仕様 5.7.2）
		木の深さ D に対して O(D)
		引数：
			branch: 事象を囲む最も内側の条件分岐の枝（無ければ `None`）
			is_event_inactive: 事象が到達しない枝に在るか
			node: 使用
		戻値：
			使用と同じ腕の事象は真，同じ指示の別の腕と使用が到達する時の到達しない枝の事象は偽，其の他（閉じた条件の中の事象）は `None`
		"""
		# 同じ腕，別の腕，到達しない枝，閉じた条件の順の判定
		if is_in_arm(branch, node):
			# 使用の状態を決める事象の返戻
			return True
		ancestor: Node|None = parents[node]
		while ancestor is not None and ancestor is not branch:
			ancestor = parents[ancestor]
		# 別の腕又は到達しない枝の事象と，確定させない事象の返戻
		return False if ancestor is not None or is_event_inactive and node not in dead else None
	# 名前毎の，到達する枝と到達しない枝の定義・取消の原文の順の列（位置，置換，関数形式か，枝，到達しない枝か，取消か）
	branch_events: dict[str, list[tuple[int, str, bool, Node|None, bool, bool]]] = {}
	for event_name in { *declared_definitions, *inactive_definitions }:
		branch_events[event_name] = sorted(
			[(*event, False, event[0] in undefinitions) for event in declared_definitions.get(event_name, [])] +
			[(*event, True, event[0] in inactive_undefinitions) for event in inactive_definitions.get(event_name, [])],
			key=lambda event: event[0]
		)
	event_positions: dict[str, list[int]] = {
		event_name: [event[0] for event in found] for event_name, found in branch_events.items()
	}
	# 名前毎の履歴を既存の共有履歴へ１度投影する
	active_macros(ancestors, root, set(), lang)
	root_text: str = root.text
	possible: dict[Node, bool] = {}
	# 入力中の定義から置換を除外出来ない名前（未読のインクルードだけに依る未確定を含めない）
	declared: dict[Node, bool] = {}
	macro_calls: dict[Node, bool] = {}
	nonmacro: dict[Node, bool] = {}
	scalar_prefix: dict[Node, bool] = {}
	atomic: dict[str, tuple[int, int, bool, bool, Node|None]] = {}
	# 到達する枝の定義の位置毎の，其の定義を囲む最も内側の条件分岐の枝
	definition_branches: dict[int, Node|None] = { event[0]: event[3] for found in declared_definitions.values() for event in found }
	for part in ordered:
		if part.type not in ("field_identifier", "identifier", "qualified_identifier", "type_identifier"):
			continue
		name: str = part.text
		scope: Node|None = scopes[part]
		is_bound: bool = False
		is_scalar: bool = False
		while scope is not None:
			if (position := bindings[scope].get(name)) is not None and position <= part.start:
				is_bound = True
				is_scalar = name in scalar_bindings[scope]
				break
			scope = outer_scopes[scope]
		is_declared_macro: bool = bool(active_macros(ancestors, part, { name }, lang))
		is_macro: bool = is_declared_macro
		scalar_prefix[part] = is_scalar and not is_declared_macro
		include_position: int = bisect_right(includes, part.start)
		last_include: int = includes[include_position - 1] if include_position else -1
		if include_position:
			# 未読ヘッダーの後は，当該名の確定した取消が在る時だけ未定義とする
			events: list[tuple[int, bool]] = facts.macro_events.get(name, []) if facts.macro_events is not None else []
			position: int = bisect_right(events, (part.start, True)) - 1
			is_macro |= position < 0 or events[position][0] < last_include or events[position][1]
		# 定義済の別名が最終的に１つのリテラルへ展開する時は，式の結合を変えない
		alias: str = name
		seen: set[str] = set()
		path: list[tuple[str, int]] = []
		is_atomic: bool = False
		is_macro_call: bool = False
		until: int = includes[include_position] if include_position < len(includes) else root.end + 1
		while is_macro and alias not in seen:
			seen.add(alias)
			if (cached := atomic.get(alias)) is not None and cached[0] <= part.start < cached[1] and cached[4] is branches.get(part):
				until = min(until, cached[1])
				is_atomic = cached[2]
				is_macro_call = cached[3]
				break
			candidates: list[tuple[int, str, bool|None]] = definitions.get(alias, [])
			selected: int = bisect_right(candidates, (part.start, chr(0X10FFFF))) - 1 # Unicode の最後のコードポイントを検索の上界にする
			# 同じ指示の別の腕の定義は，使用の状態を変えない（整形仕様 5.7.2）
			while selected > -1 and is_applicable(definition_branches.get(candidates[selected][0]), False, part) is False:
				selected -= 1
			next_event: int = candidates[selected + 1][0] if selected + 1 < len(candidates) else root.end + 1
			path.append((alias, next_event))
			if selected < 0:
				is_macro_call = last_include > -1
				break
			definition: int
			replacement_text: str
			is_function_like: bool|None
			definition, replacement_text, is_function_like = candidates[selected]
			if definition < last_include or is_function_like is not False:
				is_macro_call = True
				break
			if not replacement_text:
				break
			if not re.fullmatch(r"[A-Za-z_]\w*", replacement_text):
				is_atomic = True
				break
			alias = replacement_text
		else:
			if is_macro:
				is_macro_call = True
				until = min(until, min(next_event for _, next_event in path[next(idx for idx, (item, _) in enumerate(path) if item == alias):]))
		# 別名の依存先の次の変更迄だけ共有し，無関係な定義で再走査しない
		for alias, next_event in reversed(path):
			until = min(until, next_event)
			atomic[alias] = part.start, until, is_atomic, is_macro_call, branches.get(part)
		possible[part] = is_macro and not is_atomic
		# 演算子を持つ式の判定は，未読のインクルードに依らず入力中の定義の置換を辿る（整形仕様 5.7.2）
		is_declared_atomic: bool = is_atomic
		declared_alias: str = name
		declared_seen: set[str] = set()
		# 入力に定義・取消の在る名前は，マクロでない状態でも其の後の未読のインクルード等で確定しない事を照合する
		is_input_macro: bool = is_declared_macro or bool(bisect_right(event_positions.get(name, []), part.start))
		while is_input_macro and not is_declared_atomic and declared_alias not in declared_seen:
			declared_seen.add(declared_alias)
			# 使用に至る経路の事象を使用に近い方から選び，同じ指示の別の腕と到達しない枝（使用が到達する時）の事象は飛ばす（整形仕様 5.7.2）
			candidates: list[tuple[int, str, bool, Node|None, bool, bool]] = branch_events.get(declared_alias, [])
			candidate_idx: int = bisect_right(event_positions.get(declared_alias, []), part.start) - 1
			event: tuple[int, str, bool, Node|None, bool, bool]|None = None
			is_skipped: bool = False
			is_uncertain: bool = False
			while candidate_idx > -1:
				applicable: bool|None = is_applicable(candidates[candidate_idx][3], candidates[candidate_idx][4], part)
				if applicable:
					event = candidates[candidate_idx]
					break
				if applicable is None:
					# 閉じた条件の中の事象は，使用の状態を確定させない
					is_uncertain = True
					break
				is_skipped = True
				candidate_idx -= 1
			# 事象から使用迄の経路の未読のインクルードは，状態を確定させない（後続のインクルードが無い時だけ定義・取消の状態が継続する）
			is_uncertain |= any(
				(event[0] if event is not None else -1) < start < part.start and
				is_applicable(branch, is_include_inactive, part) is not False for start, branch, is_include_inactive in boundaries
			)
			if is_uncertain:
				break
			if event is None:
				# 入力に定義の無い名前で終わる置換と，経路に定義の無い名前（別の腕・到達しない枝だけに定義が在る物）は１つの語である
				is_declared_atomic = declared_alias != name or is_skipped
				break
			if event[5]:
				# 後続の定義・インクルード・条件の無い有効な取消の後の名前は置換されない１つの語である（整形仕様 5.7.2）
				is_declared_atomic = True
				break
			is_inactive_event: bool = event[4] or is_skipped
			declared_text: str
			declared_function_like: bool
			declared_branch: Node|None
			_, declared_text, declared_function_like, declared_branch, _, _ = event
			# 入力中に定義の無い名前の `#ifndef` の枝は，インクルードに依らず成立する
			while (
				declared_branch is not None and declared_branch.type == "preproc_ifdef" and declared_branch.children and
				declared_branch.children[0].type == "#ifndef" and
				not any(child.type in ("preproc_elif", "preproc_elifdef", "preproc_else") for child in declared_branch.children) and
				(guard := next((child for child in declared_branch.children if child.field == "name"), None)) is not None and
				not any(event[0] < declared_branch.start for event in declared_definitions.get(guard.text, []))
			):
				declared_branch = parents[declared_branch]
				while declared_branch is not None and declared_branch.type not in PREPROCESSOR_BRANCHES:
					declared_branch = parents[declared_branch]
			if (
				declared_function_like and declared_alias == name and not CPP_INVOCATION_OPEN.match(root_text, part.end) or
				not is_inactive_event and declared_expansions.is_atomic(declared_alias, part.start)
			):
				# 括弧を要する名前の非呼出と，全ての枝で外へ結合しない置換の確定
				is_declared_atomic = True
				break
			if not declared_text or not is_in_arm(declared_branch, part):
				break
			if declared_function_like or declared_text.startswith("("):
				# 括弧で包む置換は１つの項であり，関数形式マクロは其の形の置換だけを１つの項とする
				is_declared_atomic = declared_text.startswith("(")
				break
			if (callee := re.match(r"[A-Za-z_]\w*(?=\()", declared_text)) is not None:
				# 関数形式マクロの呼出だけの置換は，呼出先の置換で判定する
				declared_alias = callee[0]
				continue
			if not re.fullmatch(r"[A-Za-z_]\w*", declared_text):
				is_declared_atomic = True
				break
			declared_alias = declared_text
		declared[part] = is_input_macro and not is_declared_atomic
		macro_calls[part] = is_macro_call
		nonmacro[part] = is_bound and not is_macro
	# 式全体の展開と，呼出先の末尾のトークンの状態を別々に集約
	for part in reversed(ordered):
		possible[part] = possible.get(part, False) or any(possible[child] for child in part.children)
		# 括弧・添字・実引数の中の展開は，其の囲みの外の演算子と結合しない（`defined` の対象は展開しない）
		declared[part] = part.type != "preproc_defined" and (
			declared.get(part, False) or any(
				declared[child] for child in part.children if child.type not in
				("argument_list", "initializer_list", "parenthesized_expression", "subscript_argument_list") and
				not (part.type == "subscript_expression" and child.field == "index")
			)
		)
		if part.type == "unary_expression" and len(facts.named[part]) == 1:
			scalar_prefix[part] = bool(
				any(child.field == "operator" and child.text == "+" for child in part.children) and
				scalar_prefix.get(facts.named[part][0], False)
			)
		last: Node|None = next((child for child in reversed(part.children) if not is_comment(child.type)), None)
		macro_calls[part] = macro_calls[last] if last is not None else macro_calls.get(part, False)
	found: set[Node] = set()
	for part in ordered:
		if part.type != "parenthesized_expression" or len(facts.named[part]) != 1:
			continue
		parent: Node|None = parents[part]
		if parent is None or is_paren_wrapper(parent.type):
			continue
		inner: Node|None = facts.inner[part]
		if (
			inner is None or parent.type == "unary_expression" and inner.type == "unary_expression" and scalar_prefix.get(inner, False) and
			any(child.field == "operator" and child.text == "+" for child in parent.children)
		):
			# 宣言したスカラーの前置の正符号は，密着を避けるラッパーの有無で評価の木を変えない
			continue
		# 単独名だけが非マクロの事実を要し，演算子を持つ式は入力中の定義の展開で判定する（整形仕様 5.7.2）
		if (
			inner.type == "identifier" and not nonmacro.get(inner, False) or inner.type != "identifier" and declared[inner] and not (
				parent.type in ("co_return_statement", "expression_statement", "return_statement") or
				parent.type == "for_statement" and part.field == "update" or parent.type == "init_declarator" and part.field == "value"
			) or parent.type == "argument_list" and (call := parents[parent]) is not None and call.type == "call_expression" and
			facts.named[call] and macro_calls[facts.named[call][0]]
		):
			# 値全体の返戻・捨てる文・反復の更新では，括弧を越える結合先が無い
			found.add(part)
	if lang in ("cpp", "h"):
		found.update(comparison_paren_nodes(facts, parents, ordered))
	# 原文の束縛・前処理から確定した保護対象の返戻
	return found

def inner_declarator(node: Node) -> Node|None:
	"""宣言子の包みを１つ外し，宣言する名前へ近付く子を読む
	直属の子の数 C に対して O(C)
	引数：
		node: 宣言子
	戻値：
		内側の宣言子又は名前，内側が無ければ `None`
	"""
	# 名前へ近付く子の返戻
	return next(
		(
			child for child in Node.get_named_children(node) if child.field == "declarator" or is_paren_wrapper(node.type) or
			node.type in ("attributed_declarator", "reference_declarator")
		),
		None
	)

def split_qualified_name(node: Node) -> tuple[list[str], Node]:
	"""C++ の修飾名を，外側から並べた所属の名前と末尾の名前へ分ける
	修飾の深さ D・本文長 B に対して O(D+B)
	引数：
		node: 名前のノード
	戻値：
		所属の名前の列（大域の修飾は空文字列）と，末尾の名前のノード
	"""
	# 構文木のネストに沿った所属の収集
	qualifiers: list[str] = []
	while node.type == "qualified_identifier":
		name: Node|None = next((child for child in node.children if child.field == "name"), None)
		if name is None:
			break
		qualifiers.append(next((child.text for child in node.children if child.field == "scope"), ""))
		node = name
	# 所属と末尾の名前の返戻
	return qualifiers, node

def is_unread_import(node: Node) -> bool:
	"""他のファイルの宣言とマクロを取り込む構文か判定する
	前処理行の長さ B に対して O(B)
	引数：
		node: 調べるノード
	戻値：
		取込先の本文を読まずに，後続の束縛を確定出来ない場合は真
	"""
	# 取込の構文の判定の返戻
	return (
		node.type in ("import_declaration", "preproc_include") or node.type == "preproc_call" and
		re.match(r"#\s*(?:import|include|include_next)\b", cpp_directive_source(cpp_source(node.text, True).text)) is not None
	)

def builtin_update_references(root: Node, facts: TreeFacts|None = None) -> frozenset[Node]:
	"""宣言の有効位置・所属・型の別名を辿り，組込型へ解決する参照を集める
	真偽の値と増減は同じ束縛の引当を使う
	名前を宣言し得る物の全ては見えない範囲に着いた名前は不明とし，其の外側の束縛へ進まない
	ノード数 N・祖先の深さ D・同名宣言数 B・`using` ディレクティブの数 U に対して O(N(D(U+1)+B))
	引数：
		root: 原文の根
		facts: マクロの履歴を共有する要約
	戻値：
		組込型である事を確認した参照
	"""
	# 有効範囲と宣言の位置の収集
	classes: frozenset[str] = frozenset(("class_specifier", "struct_specifier", "union_specifier"))
	parents: dict[Node, Node|None] = { root: None }
	owners: dict[Node, Node] = {}
	members: dict[Node, dict[str, Node|None]] = { root: {} }
	spaces: set[Node] = { root }
	bindings: dict[Node, dict[str, list[tuple[int, Node|None, Node|None, str]]]] = { root: {} }
	barriers: set[Node] = set()
	headers: list[int] = []
	openings: dict[Node, int] = {}
	imports: dict[Node, list[tuple[int, Node|None]]] = {}
	ordered: list[Node] = []
	parameter_owners: dict[Node, Node] = {}
	qualified: list[tuple[Node, list[str], str]] = []
	replacements: dict[str, set[str]] = {}
	contexts: dict[Node, Ancestors] = { root: Ancestors() }
	contexts[root].facts = facts
	branches: dict[Node, Node|None] = {}
	outer_branches: dict[Node, Node|None] = {}
	pending: list[tuple[Node, Node, Node|None]] = [(root, root, None)]
	while pending:
		part, scope, branch = pending.pop()
		if part.type in PREPROCESSOR_BRANCHES:
			outer_branches[
				part
			] = outer_branches.get(branch) if part.type in ("preproc_elif", "preproc_elifdef", "preproc_else") else branch
			branch = part
		branches[part] = branch
		ordered.append(part)
		if part is not root and part.type == "namespace_definition":
			# 無名と `inline` の名前空間の名前は，囲む名前空間にも現れる
			steps: list[tuple[str, Node, bool]] = []
			is_inline: bool = False
			names: list[Node] = list(reversed(part.children))
			while names:
				name: Node = names.pop()
				if name.type == "nested_namespace_specifier":
					names.extend(reversed(name.children))
				elif name.type == "inline":
					is_inline = True
				elif name.type == "namespace_identifier":
					steps.append((name.text, name, is_inline))
					is_inline = False
			if not steps:
				steps.append(("", part, True))
			# 最も内側の名前空間は，定義のノードで表す
			steps[-1] = steps[-1][0], part, steps[-1][2]
			for text, holder, is_transparent in steps:
				space: Node|None = members[scope].get(text)
				if space is None:
					space = holder
					members[scope][text] = space
					parents[space] = scope
					bindings[space] = {}
					members[space] = {}
					spaces.add(space)
					if is_transparent:
						imports.setdefault(scope, []).append((part.start, space))
				scope = space
		elif part is not root and part.type in (
			"catch_clause",
			"class_specifier",
			"compound_statement",
			"enum_specifier",
			"for_range_loop",
			"for_statement",
			"function_definition",
			"if_statement",
			"lambda_expression",
			"requires_expression",
			"struct_specifier",
			"switch_statement",
			"template_declaration",
			"union_specifier",
			"while_statement"
		):
			parents[part] = scope
			bindings[part] = {}
			members[part] = {}
			if part.type in classes:
				if (name := next((child for child in part.children if child.field == "name"), None)) is None:
					if part.type != "class_specifier":
						barriers.add(scope)
				elif any(child.field == "body" for child in part.children):
					# 本体を持つ指定だけが，メンバーを読める所属を作る
					qualifiers, last = split_qualified_name(name)
					if qualifiers:
						qualified.append((part, qualifiers, last.text))
					else:
						target: Node = scope
						while target is not root and target.type == "template_declaration":
							target = parents[target]
						members[target][last.text] = None if last.text in members[target] else part
			scope = part
			if any(child.type == "base_class_clause" for child in part.children):
				barriers.add(scope)
		if part.type in ("function_definition", "init_declarator"):
			# 修飾した宣言子の後の名前は，宣言元の所属から探索する
			name: Node|None = next((child for child in part.children if child.field == "declarator"), None)
			parameters: Node|None = None
			while name is not None and name.type not in (
				"destructor_name",
				"field_identifier",
				"identifier",
				"operator_cast",
				"operator_name",
				"qualified_identifier",
				"template_function"
			):
				inner: Node|None = inner_declarator(name)
				if name.type == "function_declarator":
					parameters = next((child for child in name.children if child.field == "parameters"), None)
					if inner is not None and inner.type == "function_declarator":
						# 関数を返す関数の宣言は無く，マクロの呼出の形である
						inner = None
				name = inner
			qualifiers, last = ([], None) if name is None else split_qualified_name(name)
			if part.type == "function_definition":
				if parameters is not None:
					parameter_owners[parameters] = scope
				if last is None or parameters is None and last.type != "operator_cast":
					# 宣言する名前と仮引数を構文から確定出来ない定義である
					barriers.add(scope)
			elif qualifiers:
				parents[part] = scope
				bindings[part] = {}
				members[part] = {}
				scope = part
			if qualifiers:
				qualified.append((part, qualifiers, ""))
		owners[part] = scope
		if is_unread_import(part):
			headers.append(part.start)
			target: Node = scope
			while target is not root and target.type == "enum_specifier":
				target = parents[target]
			openings.setdefault(target, part.start)
		if part.type in ("preproc_def", "preproc_function_def"):
			macro: str = next((child.text for child in part.children if child.field == "name"), "")
			for child in part.children:
				if child.type == "preproc_arg":
					replacements.setdefault(macro, set()).update(re.findall(r"[A-Za-z_]\w*", child.text))
		if part.type == "using_declaration" and any(child.type == "namespace" for child in part.children):
			for child in Node.get_named_children(part):
				qualifiers, last = split_qualified_name(child)
				qualified.append((part, [*qualifiers, last.text], ""))
		if part.type in ("catch_clause", "requires_expression"):
			for child in part.children:
				if child.type == "parameter_list":
					parameter_owners[child] = scope
		if part.type == "lambda_expression":
			for declarator in part.children:
				if declarator.field == "declarator":
					parameter_owners.update((child, scope) for child in declarator.children if child.field == "parameters")
		child_context: Ancestors = Ancestors(contexts[part], part)
		for child in reversed(part.children):
			contexts[child] = child_context
			pending.append((child, scope, branch))
	# 名前を宣言する構文の束縛の収集
	for part in ordered:
		scope: Node = owners[part]
		if part.type in classes or part.type == "enum_specifier":
			if (name := next((child for child in part.children if child.field == "name"), None)) is not None:
				owner: Node = parents[scope] or scope
				while owner is not root and owner.type == "template_declaration":
					owner = parents[owner]
				text: str = split_qualified_name(name)[1].text.split("<", 1)[0].rstrip()
				bindings[owner].setdefault(text, []).append((name.start, None, None, ""))
		if part.type == "namespace_alias_definition":
			for name in part.children:
				if name.field == "name":
					bindings[scope].setdefault(name.text, []).append((name.start, None, None, ""))
		if part.type.endswith("type_parameter_declaration"):
			for name in part.children:
				if name.type == "type_identifier" and name.field not in ("default_type", "type"):
					bindings[scope].setdefault(name.text, []).append((name.start, None, None, ""))
		if part.type == "call_expression":
			if (
				(callee := next((child for child in part.children if child.field == "function"), None)) is not None and
				active_macros(contexts[part], part, { callee.text }, "cpp")
			):
				arguments: list[Node] = [child for child in part.children if child.field == "arguments"]
				while arguments:
					argument: Node = arguments.pop()
					if argument.type == "identifier":
						bindings[scope].setdefault(argument.text, []).append((part.end, None, None, ""))
					arguments.extend(argument.children)
		if (
			part.type in
			("declaration", "field_declaration", "function_definition", "optional_parameter_declaration", "parameter_declaration")
		):
			names: set[str] = {
				name for child in part.children if child.field == "type" or child.type == "attribute_specifier" for name in
				re.findall(r"[A-Za-z_]\w*", child.text)
			}
			if macros := active_macros(contexts[part], part, names, "cpp"):
				# 型と指定子の位置のマクロは，置換本体と実引数の名前を宣言し得る
				words: set[str] = {
					name for child in part.children if child.type == "abstract_function_declarator" for name in
					re.findall(r"[A-Za-z_]\w*", child.text)
				}
				expanded: set[str] = set()
				while macros:
					macro: str = macros.pop()
					if macro not in expanded:
						expanded.add(macro)
						words.update(replacements.get(macro, ()))
						macros.update(replacements.get(macro, set()) & replacements.keys())
				for word in words:
					bindings[parents[part] if scope is part else scope].setdefault(word, []).append((part.start, None, None, ""))
		if part.type == "parameter_list":
			for child in part.children:
				if child.type in ("optional_parameter_declaration", "parameter_declaration"):
					owners[child] = parameter_owners.get(part, part)
			if part not in parameter_owners:
				parents[part] = scope
				bindings[part] = {}
				members[part] = {}
		if part.type == "using_declaration":
			if any(child.type == "enum" for child in part.children):
				barriers.add(scope)
			elif not any(child.type == "namespace" for child in part.children):
				for child in Node.get_named_children(part):
					bindings[scope].setdefault(child.text.rsplit("::", 1)[-1], []).append((part.start, None, None, child.text))
		if (
			part.type == "enumerator" and (name := next((child for child in part.children if child.field == "name"), None)) is not None and
			not any(child.type in ("class", "struct") for child in scope.children)
		):
			owner: Node = parents[scope] or scope
			bindings[owner].setdefault(name.text, []).append((name.start, None, None, ""))
		if (
			part.type == "lambda_capture_initializer" and
			(name := next((child for child in part.children if child.field == "left"), None)) is not None
		):
			bindings[scope].setdefault(name.text, []).append((name.start, None, None, ""))
		if part.type not in (
			"alias_declaration",
			"declaration",
			"field_declaration",
			"for_range_loop",
			"optional_parameter_declaration",
			"parameter_declaration",
			"type_definition"
		):
			continue
		type_node: Node|None = next((child for child in part.children if child.field == "type"), None)
		declarators: list[Node] = [
			child for child in part.children if child.field == "declarator" or part.type == "alias_declaration" and child.field == "name"
		]
		for declarator in declarators:
			if active_macros(contexts[declarator], declarator, set(re.findall(r"[A-Za-z_]\w*", declarator.text)), "cpp"):
				barriers.add(scope)
			name: Node|None = declarator
			while name is not None and name.type not in ("field_identifier", "identifier", "qualified_identifier", "type_identifier"):
				if name.type == "structured_binding_declarator":
					for child in Node.get_named_children(name):
						bindings[scope].setdefault(child.text, []).append((child.start, None, None, ""))
					break
				name = inner_declarator(name)
			if name is not None and name.type in ("field_identifier", "identifier", "qualified_identifier", "type_identifier"):
				bindings[scope].setdefault(name.text, []).append((name.start, type_node, declarator, ""))
	# 束縛の原文の順への整列
	for values in bindings.values():
		for events in values.values():
			events.sort(key=lambda event: event[0])
	def is_open(scope: Node, position: int) -> bool:
		"""見えて居る物の他にも，使用位置で有効な名前を宣言し得る範囲か判定する
		O(1)
		引数：
			scope: 調べる範囲
			position: 使用位置
		戻値：
			読めない宣言を持つ，又は未読の取込が開き直し得る場合は真
		"""
		# 前の取込は名前空間を開き直せ，取り込んだマクロはクラスの本体へ宣言を足せる
		# 他の範囲へは，直に含む取込だけが宣言を足す
		start: int|None = next(iter(headers), None) if scope in spaces or scope.type in classes else None
		# 見えない宣言の有無の返戻
		return (
			scope in barriers or start is not None and start < position or
			scope in openings and (openings[scope] < position or scope.type in classes)
		)
	def is_bound(scope: Node, name: str, position: int) -> bool:
		"""範囲が直に宣言した名前か判定する
		同名の宣言数 B に対して O(B)
		引数：
			scope: 調べる範囲
			name: 調べる名前
			position: 使用位置
		戻値：
			使用位置で有効な宣言が在る場合は真
		"""
		# クラスの後続のメンバーも含む，有効な宣言の有無の返戻
		return any(event[0] <= position or scope.type in classes for event in bindings[scope].get(name, []))
	def visible_scopes(scope: Node|None, position: int) -> Iterator[tuple[Node, list[Node|None]]]:
		"""使用の所属から外側へ，範囲と，其の範囲に名前が現れる `using` ディレクティブの導入元を並べる
		スコープの深さ D・`using` ディレクティブの数 U に対して O(D(U+1))
		引数：
			scope: 使用の所属
			position: 使用位置
		戻値：
			範囲と導入元の組の列（引当出来ない導入元は `None`）
		"""
		# 導入元の名前は，`using` ディレクティブと導入元の双方を囲む最も近い名前空間に現れる
		nominated: dict[Node, list[Node|None]] = {}
		current: Node|None = scope
		while current is not None:
			sources: list[Node] = [current]
			seen: set[Node|None] = set()
			while sources:
				for start, source in imports.get(sources.pop(), []):
					if start > position or source in seen:
						continue
					seen.add(source)
					outer: set[Node] = set(spaces) if source is None else set()
					space: Node|None = source
					while space is not None:
						outer.add(space)
						space = parents[space]
					target: Node = current
					while target not in outer:
						target = parents[target]
					nominated.setdefault(target, []).append(source)
					if source is not None:
						sources.append(source)
			yield current, nominated.get(current, [])
			current = parents[current]
		# 終了
		return
	def locate(names: list[str], scope: Node|None, position: int) -> Node|None:
		"""所属の先頭の名前を最も近い範囲から引き当て，其の先は指定した所属の中だけで辿る
		スコープの深さ D・修飾の深さ Q・`using` ディレクティブの数 U に対して O(D(U+1)+Q)
		引数：
			names: 外側から並べた所属の名前
			scope: 使用の所属
			position: 使用位置
		戻値：
			本体を読める所属，確定出来なければ `None`
		"""
		# 先頭の名前の引当
		found: Node|None = None
		if names[0] == "":
			found = root
		else:
			for current, sources in visible_scopes(scope, position):
				places: list[Node] = [current, *(source for source in sources if source is not None)]
				if hits := [members[place][names[0]] for place in places if names[0] in members[place]]:
					found = hits[0] if len(set(hits)) == 1 else None
					break
				if (
					None in sources or
					any(is_open(place, position) or is_bound(place, names[0].split("<", 1)[0].rstrip(), position) for place in places)
				):
					break
		for name in names[1:]:
			found = None if found is None else members[found].get(name)
		# 確定した所属又は不明の返戻
		return found
	# 宣言元の所属と導入元の，原文の順の引当
	for part, names, text in qualified:
		if part.type == "using_declaration":
			imports.setdefault(owners[part], []).append((part.start, locate(names, owners[part], part.start)))
			continue
		target: Node = part
		while (outer := parents[target]) is not None and outer.type == "template_declaration":
			target = outer
		owner: Node|None = locate(names, parents[target], part.start)
		if owner is None:
			barriers.add(part)
			continue
		# テンプレートの仮引数の範囲は，宣言元の所属の内側に残す
		parents[target] = owner
		if text:
			members[owner][text] = None if text in members[owner] else part
	def resolve(
		name: str,
		scope: Node,
		position: int,
		seen: frozenset[tuple[Node, str]],
		visible_branches: set[Node|None],
		is_qualified: bool = False
	) -> bool:
		"""最も近い可視の宣言を辿り，別名と導入元を解決する
		スコープの深さ D・同名の宣言数 B・`using` ディレクティブの数 U に対して O(D(U+1)+B)
		引数：
			name: 調べる名前
			scope: 使用の所属
			position: 使用位置
			seen: 循環する別名の防止
			visible_branches: 使用が所属する前処理の枝
			is_qualified: 指定した所属の中だけを調べるか
		戻値：
			組込型へ解決した場合は真
		"""
		# 指定した所属からの修飾名の読取
		if "::" in name:
			*names, name = name.split("::")
			selected: Node|None = locate(names, scope, position)
			if selected is None:
				# 保存条件を確認出来ない場合の偽の返戻
				return False
			scope = selected
			is_qualified = True
		if (scope, name) in seen:
			# 保存条件を確認出来ない場合の偽の返戻
			return False
		seen |= { (scope, name) }
		for current, sources in visible_scopes(scope, position):
			if candidates := [event for event in bindings[current].get(name, []) if event[0] <= position or current.type in classes]:
				start, type_node, declarator, imported = candidates[-1]
				if bisect_left(headers, min(start, position)) < bisect_left(headers, max(start, position)):
					# 宣言と使用の間の未読の取込は，名前と型の意味を変え得る
					# 未読の取込を挟む宣言の偽の返戻
					return False
				if imported:
					# 保存条件から選んだ判定の返戻
					return resolve(imported, current, position, seen, visible_branches)
				if (
					type_node is None or declarator is None or branches[type_node] not in visible_branches or
					active_macros(contexts[type_node], type_node, set(re.findall(r"[A-Za-z_]\w*", type_node.text)), "cpp")
				):
					# 保存条件を確認出来ない場合の偽の返戻
					return False
				parts: list[Node] = [declarator, type_node]
				while parts:
					part: Node = parts.pop()
					if part.type in ("abstract_pointer_declarator", "array_declarator", "pointer_declarator"):
						# 組込型を確認した結果の返戻
						return True
					parts.extend(child for child in part.children if child.field in ("declarator", "type") or is_paren_wrapper(part.type))
				if type_node.type in ("primitive_type", "sized_type_specifier"):
					# 組込型を確認した結果の返戻
					return True
				if type_node.type == "type_descriptor":
					type_node = next((child for child in type_node.children if child.field == "type"), type_node)
					if type_node.type in ("primitive_type", "sized_type_specifier"):
						# 組込型を確認した結果の返戻
						return True
				# 保存条件から選んだ判定の返戻
				return type_node.type == "type_identifier" and resolve(type_node.text, current, declarator.start - 1, seen, visible_branches)
			for source in sources:
				if source is not None and is_bound(source, name, position):
					# 保存条件から選んだ判定の返戻
					return resolve(name, source, position, seen, visible_branches, True)
			if is_qualified or any(source is None or is_open(source, position) for source in (current, *sources)):
				# 見えない宣言が名前を持ち得る場合の偽の返戻
				return False
		# 可視の型が無い名前の返戻
		return False
	# 組込型へ解決する参照の収集
	found: set[Node] = set()
	for part in ordered:
		if part.type not in ("identifier", "qualified_identifier"):
			continue
		visible: set[Node|None] = { None }
		branch: Node|None = branches[part]
		while branch is not None:
			visible.add(branch)
			branch = outer_branches[branch]
		if resolve(part.text, owners[part], part.start, frozenset(), visible):
			found.add(part)
	# 可視の枝と宣言に依る参照の返戻
	return frozenset(found)

def ruby_capture_names(node: Node) -> set[str]:
	"""静的な正規表現の捕捉を，エスケープ・文字クラス・コメント・拡張モードから区別する
	正規表現の長さ L に対して O(L)
	引数：
		node: 左辺の正規表現リテラル
	戻値：
		ローカル変数を導入する名前付捕捉の名前
	"""
	# 正規表現の捕捉名の収集
	names: set[str] = set()
	if len(node.children) < 2 or any(child.type == "interpolation" for child in node.children):
		# 動的な正規表現はローカル変数を導入しない
		# 動的な正規表現の場合の空の導入名の返戻
		return names
	text: str = node.text[node.children[0].end - node.start:node.children[-1].start - node.start]
	modes: list[bool] = ["x" in node.children[-1].text[1:]]
	options: re.Pattern[str] = re.compile(r"\(\?([imx]*)(?:-([imx]+))?([:)])")
	capture: re.Pattern[str] = re.compile(r"\(\?(?:<([^\W\d]\w*)>|'([^\W\d]\w*)')")
	position: int = 0
	depth: int = 0
	while position < len(text):
		char: str = text[position]
		if char == "\\":
			position += 2
			continue
		if char == "[":
			depth += 1
			position += 2 if text.startswith("[^", position) else 1
			if text.startswith("]", position):
				position += 1
			continue
		if depth:
			if char == "]":
				depth -= 1
			position += 1
			continue
		if char == "#" and modes[-1]:
			newline: int = text.find("\n", position)
			position = len(text) if newline < 0 else newline + 1
			continue
		if text.startswith("(?#", position):
			position += 3 # 拡張モードのコメントの開始記号 `(?#` を飛ばす
			while position < len(text) and text[position] != ")":
				position += 2 if text[position] == "\\" else 1
			position += 1
			continue
		if char == "(":
			if (mode := options.match(text, position)) is not None:
				is_extended: bool = (modes[-1] or "x" in mode[1]) and "x" not in (mode[2] or "")
				if mode[3] == ":":
					modes.append(is_extended)
				else:
					modes[-1] = is_extended
				position = mode.end()
				continue
			modes.append(modes[-1])
			if (match := capture.match(text, position)) is not None:
				names.add(match[1] or match[2])
				position = match.end()
				continue
		elif char == ")" and len(modes) > 1:
			modes.pop()
		position += 1
	# 捕捉の構文として読んだ名前の返戻
	return names

class TreeFacts:
	"""直属の子・括弧の中身・束縛・返戻位置を１回の走査で共有する"""

	def prepare_macro_parens(self: TreeFacts, ancestors: Ancestors, lang: str) -> None:
		"""マクロの括弧の要約を必要時に１度構築する
		初回はノード数 N・履歴数 M・本文長 B・照会深さ D・別名の総照会数 Q に対して O(B+ND+(N+Q+M)log(M+1))，構築済なら O(1)
		引数：
			self: 共有する意味の要約
			ancestors: 原文の文脈
			lang: 言語キー
		"""
		# マクロの括弧の要約の構築
		if self.macro_parens is None:
			self.macro_parens: set[Node]|None = macro_paren_nodes(ancestors, lang)
		# 終了
		return

	def prepare_macro_events(self: TreeFacts, ancestors: Ancestors, lang: str) -> None:
		"""マクロの有効履歴を必要時に１度構築する
		初回はノード数 N・前処理の本文長 B・履歴数 M に対して O(N+B+M log(M+1))，構築済なら O(1)
		引数：
			self: 共有する意味の要約
			ancestors: 原文の文脈
			lang: 言語キー
		"""
		# マクロの有効履歴の構築
		if self.macro_events is None:
			self.macro_events: dict[str, list[tuple[int, bool]]] = {}
			pending: list[tuple[Node, bool, bool]] = [(ancestors[-len(ancestors)], False, False)]
			while pending:
				part, is_conditional, is_inactive = pending.pop()
				if not is_inactive and part.type in ("preproc_call", "preproc_def", "preproc_function_def") and (
					match := re.match(
						r"#\s*(define|undef)\s+([A-Za-z_]\w*)",
						cpp_directive_source(cpp_source(part.text, lang in ("cpp", "h")).text)
					)
				) is not None:
					self.macro_events.setdefault(match[2], []).append((part.start, match[1] == "define" or is_conditional))
				pending.extend(preprocessor_paths(part, is_conditional, is_inactive))
			for events in self.macro_events.values():
				events.sort()
		# 終了
		return

	def prepare_update_names(self: TreeFacts, root: Node) -> None:
		"""真偽の値と増減で共有する組込型の参照を必要時に１度構築する
		初回はノード数 N・祖先の深さ D・同名宣言数 B・using ディレクティブの数 U に対して O(N(D(U+1)+B))，構築済なら O(1)
		引数：
			self: 共有する意味の要約
			root: 原文の根
		"""
		# 組込の増減の参照の構築
		if root not in self.update_names:
			self.update_names[root] = builtin_update_references(root, self)
		# 終了
		return

	def prepare_go_true(self: TreeFacts, ancestors: Ancestors) -> None:
		"""Go の組込名の遮蔽を必要時に１度構築する
		初回は木のノード数 N に対して O(N)，構築済なら O(1)
		引数：
			self: 共有する意味の要約
			ancestors: 原文の文脈
		"""
		# Go の組込名の遮蔽の構築
		if self.go_true is None:
			self.go_true: dict[Node, bool] = {}
			bindings: set[Node] = set()
			targets: set[Node] = set()
			for part in self.named:
				self.go_work += 1
				if part.type in ("range_clause", "receive_statement", "short_var_declaration", "type_switch_statement"):
					if not any(child.type == ":=" for child in part.children):
						continue
					for child in part.children:
						if child.field in ("alias", "left"):
							targets.update(name for name in child.children if name.type in ("identifier", "true") and name.text == "true")
							if any(name in targets for name in child.children):
								bindings.add(part)
				elif part.type in (
					"const_spec",
					"function_declaration",
					"import_spec",
					"parameter_declaration",
					"type_alias",
					"type_parameter_declaration",
					"type_spec",
					"var_spec",
					"variadic_parameter_declaration"
				):
					for child in part.children:
						if child.field == "name" and child.text == "true":
							targets.add(child)
							bindings.add(part)
			root: Node = ancestors[-len(ancestors)]
			header: list[Node] = list(root.children)
			is_global_true: bool = False
			while header:
				part: Node = header.pop()
				self.go_work += 1
				is_global_true |= part in bindings
				if part.type in ("const_declaration", "import_declaration", "import_spec_list", "type_declaration", "var_declaration"):
					header.extend(part.children)
			pending: list[tuple[Node, list[bool], bool]] = [(root, [is_global_true], False)]
			while pending:
				entry: tuple[Node, list[bool], bool] = pending.pop()
				part: Node = entry[0]
				scope: list[bool] = entry[1]
				self.go_work += 1
				if entry[2]:
					# 初期化子・反復対象・受信を評価した後だけ，後続へ導入を渡す
					scope[0] = True
					continue
				if part.type in (
					"block",
					"communication_case",
					"default_case",
					"expression_case",
					"expression_switch_statement",
					"for_statement",
					"func_literal",
					"function_declaration",
					"if_statement",
					"method_declaration",
					"type_case",
					"type_switch_statement"
				):
					scope = [scope[0]]
				if part.type == "true":
					self.go_true[part] = scope[0] or part in targets
				if (
					part in bindings and
					part.type in ("const_spec", "range_clause", "receive_statement", "short_var_declaration", "type_alias", "type_spec", "var_spec")
				):
					pending.append((part, scope, True))
				has_parameter_binding: bool = part.type in ("func_literal", "function_declaration", "method_declaration") and any(
					parameter in bindings for child in part.children if child.type in ("parameter_list", "type_parameter_list") for parameter in
					child.children
				)
				for child in reversed(part.children):
					child_scope: list[bool] = (
						[True] if
						has_parameter_binding and child.field == "body" or
						part.type == "type_switch_statement" and part in bindings and child.type in ("default_case", "type_case") else
						scope
					)
					pending.append((child, child_scope, False))
		# 終了
		return

	def prepare_constant_booleans(self: TreeFacts, ancestors: Ancestors, node: Node, lang: str) -> None:
		"""真偽の定数名の解決を必要時に１度構築する
		初回は木のノード数 N・本文長 B に対して O(N+B)，構築済なら O(1)
		引数：
			self: 共有する意味の要約
			ancestors: 原文の文脈
			node: 照会する参照
			lang: C 系の言語
		"""
		# 真偽の定数名の解決の構築
		if self.constant_booleans is None:
			self.constant_booleans: set[Node] = set()
			root: Node = ancestors[-len(ancestors)] if ancestors else node
			# リテラルとコメントの内部を前処理行として読まない
			mask: str = "".join(
				re.sub(r"[^\r\n]", " " if token.kind == "comment" else "x", token.text) if
				token.kind in ("comment", "literal") else
				token.text for token in cpp_phase_tokens(root.source or root.text)
			)
			directives: Iterator[re.Match[str]] = iter(re.finditer(r"(?m)^[ \t]*#[ \t]*(\w+)[ \t]*([^\n]*)", mask))
			directive: re.Match[str]|None = next(directives, None)
			# 最新の C (C23) と C++ では真偽値は予約語で，取消の後も予約語を表す（整形仕様 3.2）
			state: tuple[bool|None, bool|None] = True, True
			branches: list[tuple[tuple[bool|None, bool|None], tuple[bool|None, bool|None]|None, bool]] = []
			entry: tuple[bool|None, bool|None]
			joined: tuple[bool|None, bool|None]|None
			has_else: bool
			for part in self.named:
				if part.type not in ("false", "identifier", "true") or part.text not in ("false", "true"):
					continue
				while directive is not None and directive.start() < part.start:
					command, body = directive.groups()
					match command:
						case "if" | "ifdef" | "ifndef":
							branches.append((state, None, False))
						case "elif" | "else" if branches:
							entry, joined, _ = branches[-1]
							joined = (
								state if joined is None else (joined[0] if joined[0] == state[0] else None, joined[1] if joined[1] == state[1] else None)
							)
							branches[-1] = entry, joined, command == "else"
							state = entry
						case "endif" if branches:
							entry, joined, has_else = branches.pop()
							if joined is not None:
								state = state[0] if state[0] == joined[0] else None, state[1] if state[1] == joined[1] else None
							if not has_else:
								state = state[0] if state[0] == entry[0] else None, state[1] if state[1] == entry[1] else None
						case "import" | "include" | "include_next" if command != "include" or body.strip() != "<stdbool.h>":
							state = None, None
						case "define" | "undef" if (definition := re.match(r"(true|false)\b(.*)", body)) is not None:
							is_standard: bool = command == "undef" or definition[2].strip() == ("1" if definition[1] == "true" else "0")
							state = (is_standard, state[1]) if definition[1] == "true" else (state[0], is_standard)
					directive = next(directives, None)
				if state[part.text == "false"] is True:
					self.constant_booleans.add(part)
		# 終了
		return

	def prepare_ruby_scopes(self: TreeFacts, ancestors: Ancestors, node: Node) -> None:
		"""Ruby の束縛と有効範囲を必要時に１度構築する
		初回は木のノード数 N・正規表現長 B に対して O(N+B)，構築済なら O(1)
		引数：
			self: 共有する意味の要約
			ancestors: 原文の文脈
			node: 照会する参照
		"""
		# Ruby の束縛と有効範囲の構築
		if not self.ruby_scopes:
			pending: list[tuple[Node, Node|None, bool]] = [(ancestors[-len(ancestors)] if ancestors else node, None, False)]
			while pending:
				part, scope, is_binding = pending.pop()
				self.ruby_work += 1
				outer_scope: Node|None = scope
				if (
					scope is None or
					part.type in ("block", "class", "do_block", "lambda", "method", "module", "singleton_class", "singleton_method")
				):
					self.ruby_parents[part] = None if part.type in ("class", "method", "module", "singleton_class", "singleton_method") else scope
					scope: Node|None = part
					self.ruby_bindings[scope] = {}
				self.ruby_scopes[part] = scope
				bindings: dict[str, int] = self.ruby_bindings[scope]
				if is_binding and part.type == "identifier":
					bindings.setdefault(part.text, part.start)
				if is_binding and part.type == "keyword_pattern" and not any(child.field == "value" for child in part.children):
					for child in part.children:
						if child.type == "hash_key_symbol":
							bindings.setdefault(child.text, child.start)
				if (
					part.type == "binary" and any(child.type == "=~" for child in part.children) and
					(left := next((child for child in part.children if child.field == "left"), None)) is not None and left.type == "regex"
				):
					self.ruby_work += len(left.text)
					for capture_name in ruby_capture_names(left):
						bindings.setdefault(capture_name, part.start)
				for child in reversed(part.children):
					# 対象のパターンだけを辿り，受手・添字・既定値の参照を導入へ混ぜない
					has_binding: bool = (
						part.type in ("assignment", "operator_assignment") and child.field == "left" or
						part.type in ("for", "in_clause", "match_pattern", "test_pattern") and child.field == "pattern" or
						part.type in ("block_parameters", "exception_variable", "lambda_parameters", "method_parameters") or is_binding and (
							part.type in (
								"array_pattern",
								"as_pattern",
								"destructured_left_assignment",
								"destructured_parameter",
								"find_pattern",
								"hash_pattern",
								"left_assignment_list",
								"rest_assignment"
							) or part.type == "keyword_pattern" and child.field == "value" or
							part.type in ("block_parameter", "hash_splat_parameter", "keyword_parameter", "optional_parameter", "splat_parameter") and
							child.field == "name"
						)
					)
					# クラスの継承元と特異定義の受手は，定義の本体でなく外側で評価する
					child_scope: Node|None = (
						outer_scope if
						part.type in ("class", "singleton_class", "singleton_method") and child.field in ("object", "superclass", "value") else
						scope
					)
					pending.append((child, child_scope, has_binding))
		# 終了
		return

	def prepare_ruby_modifiers(self: TreeFacts) -> None:
		"""前置と後置の比較で使う部分木の事実と名前の出現位置を共有する
		初回はノード数 N・正規表現長 B に対して O(N+B)，再取得は O(1)
		引数：
			self: 対象の木と共有する事実
		"""
		# 部分木の範囲と条件名・導入名の１度の収集
		if self.ruby_modifier_ranges:
			# 構築済の事実の早期返戻
			return
		position: int = 0
		pending: list[tuple[Node, bool, bool, int]] = [(node, False, False, -1) for node in reversed(self.ruby_roots)]
		while pending:
			part, is_ready, is_left, scope = pending.pop()
			if is_ready:
				begin, _, reference, _ = self.ruby_modifier_ranges[part]
				self.ruby_modifier_ranges[part] = begin, position, reference, len(self.ruby_modifier_references)
				if part.type == "begin" or any(child in self.ruby_modifier_begins for child in part.children):
					self.ruby_modifier_begins.add(part)
				# 本体側ではネストした有効範囲の中の `begin` を評価順の変更に数えない
				if (
					part.type == "begin" or
					any(child in self.ruby_modifier_local_begins and child.type not in RUBY_MODIFIER_SCOPES for child in part.children)
				):
					self.ruby_modifier_local_begins.add(part)
				if "assignment" in part.type or any(child in self.ruby_modifier_assignments for child in part.children):
					self.ruby_modifier_assignments.add(part)
				continue
			self.ruby_modifier_ranges[part] = position, 0, len(self.ruby_modifier_references), 0
			if part.type == "identifier":
				self.ruby_modifier_references.append(part.text)
				if is_left:
					self.ruby_modifier_introductions.setdefault(part.text, []).append((position, scope))
			if part.type == "regex":
				for first, second in re.findall(r"\(\?<([^>]+)>|\(\?'([^']+)'", part.text):
					self.ruby_modifier_introductions.setdefault(first or second, []).append((position, scope))
			inner: int = position if part.type in RUBY_MODIFIER_SCOPES else scope
			position += 1
			pending.append((part, True, is_left, scope))
			# 呼出・添字の代入先の中の名前は導入に数えない
			pending.extend(
				(
					child,
					False,
					is_left and part.type not in ("call", "element_reference") or "assignment" in part.type and child.field == "left",
					inner
				) for child in reversed(part.children)
			)
		# 終了
		return

	def __init__(self: TreeFacts, roots: list[Node]) -> None:
		"""子から親へ意味の要約を投影する
		ノード数 N・ラベルの本文長 B に対して O(N+B)
		引数：
			self: 構築する意味の要約
			roots: 要約を共有する木の根
		"""
		# 意味の要約の初期化
		self.named: dict[Node, list[Node]] = {}
		self.commas: set[Node] = set()
		self.optional_scss_commas: set[Node] = set()
		self.empty_statements: set[Node] = set()
		self.local_patterns: set[Node] = set()
		self.removable_empty: set[Node] = set()
		self.omissible: dict[tuple[Node, Ancestors], bool] = {}
		self.inner: dict[Node, Node|None] = {}
		self.binary_heads: dict[Node, Node] = {}
		self.binding: dict[Node, bool] = {}
		self.optional: dict[Node, bool] = {}
		self.decl_auto: dict[Node, bool] = {}
		self.decl_initial: set[Node] = set()
		self.ruby_roots: list[Node] = roots
		self.ruby_modifier_ranges: dict[Node, tuple[int, int, int, int]] = {}
		self.ruby_modifier_references: list[str] = []
		self.ruby_modifier_introductions: dict[str, list[tuple[int, int]]] = {}
		self.ruby_modifier_begins: set[Node] = set()
		self.ruby_modifier_local_begins: set[Node] = set()
		self.ruby_modifier_assignments: set[Node] = set()
		self.ruby_tail: dict[Node, Node|None] = {}
		self.ruby_scopes: dict[Node, Node] = {}
		self.ruby_parents: dict[Node, Node|None] = {}
		self.ruby_bindings: dict[Node, dict[str, int]] = {}
		self.ruby_work: int = 0
		self.go_true: dict[Node, bool]|None = None
		self.go_work: int = 0
		self.update_names: dict[Node, frozenset[Node]] = {}
		self.loop_barriers: set[Node] = set()
		self.rust_uncertain: set[Node] = set()
		self.rust_discarded: set[Node] = set()
		self.rust_unit_functions: set[Node] = set()
		self.macro_events: dict[str, list[tuple[int, bool]]]|None = None
		self.macro_parens: set[Node]|None = None
		self.constant_booleans: set[Node]|None = None
		self.directive_strings: set[Node] = set()
		# 意味の比較の対応を引く時だけ，正規形のノード毎 (`id`) の原文のノード（複数の原文から共有される物は `None`）を記録する
		self.sources: dict[int, tuple[NormNode, Node|None]]|None = None
		node: Node
		is_ready: bool
		rust_loop: Node|None = None
		rust_labels: dict[str, list[Node]] = {}
		rust_scopes: list[tuple[Node|None, dict[str, list[Node]]]] = []
		rust_boundaries: tuple[str, ...] = "async_block", "closure_expression", "function_item", "gen_block"
		rust_loops: tuple[str, ...] = "for_expression", "loop_expression", "while_expression"
		pending: list[tuple[Node, bool]] = [(root, False) for root in reversed(roots)]
		while pending:
			node, is_ready = pending.pop()
			if not is_ready:
				self.named[node] = Node.get_named_children(node)
				label: Node|None = (
					next((child for child in self.named[node] if child.type == "label"), None) if
					node.type in rust_loops or node.type == "block" or node.type == "break_expression" else
					None
				)
				if node.type in rust_boundaries or node.type in rust_loops or node.type == "block" and label is not None:
					rust_scopes.append((rust_loop, rust_labels))
					if node.type in rust_boundaries:
						rust_loop, rust_labels = None, {}
					else:
						if node.type in rust_loops:
							rust_loop = node
						if label is not None:
							rust_labels.setdefault(label.text, []).append(node)
				elif node.type == "break_expression" and any(child.type != "label" for child in self.named[node]):
					if (target := rust_labels.get(label.text, [None])[-1] if label is not None else rust_loop) is not None:
						self.loop_barriers.add(target)
					else:
						self.rust_uncertain.add(node)
				pending.append((node, True))
				pending.extend((child, False) for child in reversed(node.children))
				continue
			named: list[Node] = self.named[node]
			if (
				node.type not in rust_boundaries and
				(node.type == "macro_invocation" or any(child in self.rust_uncertain for child in node.children))
			):
				self.rust_uncertain.add(node)
			label: Node|None = (
				next((child for child in named if child.type == "label"), None) if node.type in rust_loops or node.type == "block" else None
			)
			if node.type in rust_boundaries or node.type in rust_loops or node.type == "block" and label is not None:
				if node.type not in rust_boundaries and label is not None:
					rust_labels[label.text].pop()
					if not rust_labels[label.text]:
						del rust_labels[label.text]
				rust_loop, rust_labels = rust_scopes.pop()
			# SCSS 専用の並びだけを対象とし，CSS 関数の空のフォールバックは透過しない
			comma_lists: list[Node] = (
				[child for child in node.children if child.type == "arguments"] if
				node.type == "include_statement" else
				[node] if node.type in ("parameters", "list_value") else []
			)
			for comma_list in comma_lists:
				code: list[Node] = [child for child in comma_list.children if not is_comment(child.type)]
				if (
					len(code) > 2 and code[-1].kind == "U" and code[-1].text == ")" and code[-2].kind == "U" and code[-2].text == "," and
					(comma_list.type != "list_value" or len(self.named[comma_list]) > 1)
				):
					self.optional_scss_commas.add(code[-2])
			# 種別と直属のトークンを両方確認し，式の終端を空文へ読み替えない
			if node.type in EMPTY_STATEMENT_TYPES and (
				bool(node.children) and all(
					is_comment(child.type) or child.type == ";" and child.kind == "U" or child in self.empty_statements for child in node.children
				) or not node.children and node.text == ";"
			):
				self.empty_statements.add(node)
			if node.type in CONTROL_BODIES and node.type != "do_statement":
				code: list[Node] = [child for child in node.children if not is_comment(child.type)]
				if code and code[-1].kind == "U" and code[-1].type == ";":
					# 名前付の空文でなく無名トークンで読まれる必須の本体も識別する
					self.empty_statements.add(code[-1])
			if (
				node.type in EMPTY_STATEMENT_LISTS or
				node.type == "case_statement" and any(child.field != "value" and child not in self.empty_statements for child in named)
			):
				# 文・宣言の並びの直下の前処理の枝の中も，同じ並びの空文として扱う（制御本体等の必須の位置の枝は除く）
				# 前処理の枝の `alternative` は後続の枝（`#else` 等）で，同じ並びの続きとして辿る
				members: list[tuple[Node, bool]] = [(child, False) for child in named]
				while members:
					child: Node
					is_branch_part: bool
					child, is_branch_part = members.pop()
					if (
						child.field in ("alternative", "body", "condition", "consequence", "initializer", "update") and
						not (is_branch_part and child.field == "alternative" and child.type in PREPROCESSOR_BRANCHES)
					):
						continue
					if child in self.empty_statements:
						self.removable_empty.add(child)
					elif child.type in PREPROCESSOR_BRANCHES:
						members.extend((part, True) for part in child.children if part.kind == "N" and not is_comment(part.type))
				if is_paren_wrapper(node.type):
					# 除ける空文だけの括弧を単一式の冗長な括弧と読まず，空の括弧の値を保つ
					named = self.named[node] = [child for child in named if child not in self.removable_empty]
			if Node.has_comma(node):
				self.commas.add(node)
			if node.type == "binary_expression" and node.children:
				self.binary_heads[node] = self.binary_heads.get(node.children[0], node.children[0])
			self.inner[node] = (
				node if
				not (is_paren_wrapper(node.type) or node.type in PYTHON_TUPLES) else
				self.inner[named[0]] if len(named) == 1 and node not in self.commas else None
			)
			# JavaScript の `var` は関数の有効範囲へ束縛し，本体の波括弧の有無で束縛先を変えない
			is_function_var: bool = node.type == "variable_declaration" and bool(node.children) and node.children[0].type == "var"
			self.binding[node] = (
				False if node.type in BINDING_SCOPES or is_function_var else self.binding[named[-1]] if
				(node.type in LOOP_SCOPES or node.type in ("enhanced_for_statement", "fixed_statement", "using_statement")) and named else
				True if
				node.type in EXPR_BINDINGS or node.type == "declaration" or node.type.endswith("_declaration") or
				node.type == "instanceof_expression" and len(named) > 2 else
				any(self.binding[child] for child in named)
			)
			if (
				node.type == "instanceof_expression" and len(named) > 2 or
				is_paren_wrapper(node.type) and len(named) == 1 and named[0] in self.local_patterns or (
					node.type == "ternary_expression" or node.type == "binary_expression" and any(child.type == "&&" for child in node.children)
				) and any(child in self.local_patterns for child in named) and
				all(not self.binding[child] or child in self.local_patterns for child in named)
			):
				self.local_patterns.add(node)
			if (
				node.type in ("return_statement", "throw_statement") and
				all(not self.binding[child] or child in self.local_patterns for child in named)
			):
				self.binding[node] = False
			if node.type == "if_statement" and not any(child.field == "alternative" for child in named):
				condition: Node|None = next((self.inner[child] for child in named if child.field == "condition"), None)
				if condition in self.local_patterns:
					self.binding[node] = any(self.binding[child] for child in named if child.field != "condition")
			self.optional[node] = bool(
				node.type in ("call_expression", "member_expression", "non_null_expression", "subscript_expression") and
				(any(child.type in ("?.", "optional_chain") for child in node.children) or named and self.optional[named[0]])
			)
			self.decl_auto[node] = bool(
				node.type == "decltype" and any(child.type == "auto" for child in node.children) or
				any(self.decl_auto[child] for child in node.children if child.type not in ("compound_statement", "parameter_list"))
			)
			if any(child.field == "type" and child.type == "placeholder_type_specifier" and self.decl_auto[child] for child in named):
				for child in named:
					values: list[Node] = self.named[child] if child.type == "init_declarator" else [child]
					for value in values:
						if value.field in ("default_value", "value"):
							if value.type == "argument_list" and len(self.named[value]) == 1:
								self.decl_initial.add(self.named[value][0])
							else:
								self.decl_initial.add(value)
			# 除ける空文と，其の行の文が開始したヒアドキュメントの本文は，並びの最後の文に数えない
			tails: list[Node] = [
				child for child in named if child not in self.removable_empty and child.type != "heredoc_body" and
				(node.type != "body_statement" or child.type not in ("ensure", "rescue"))
			]
			self.ruby_tail[node] = tails[-1] if tails else None
			if node.type == "block":
				self.rust_discarded.update([child for child in named if child not in self.empty_statements][:-1])
			if node.type == "function_item":
				result_type: Node|None = next((child for child in named if child.field == "return_type"), None)
				if result_type is None or result_type.type == "unit_type":
					self.rust_unit_functions.add(node)
		# 指示文列は直属の文字列だけの文から読み，式の値と所属を混同しない
		for node, named in self.named.items():
			containers: list[Node] = (
				[node] if node.type == "program" else [child for child in named if child.field == "body" and child.type == "statement_block"] if
				node.type in DIRECTIVE_FUNCTIONS else
				[]
			)
			for container in containers:
				for statement in self.named[container]:
					if is_comment(statement.type):
						continue
					expressions: list[Node] = self.named[statement]
					if statement.type != "expression_statement" or len(expressions) != 1 or expressions[0].type != "string":
						break
					self.directive_strings.add(expressions[0])
		# 終了
		return

class Ancestors:
	"""コピーせず共有する祖先の親リンク"""

	__slots__: tuple[str, ...] = (
		"depth",
		"directive_boundary",
		"empty_lists",
		"facts",
		"function",
		"html_root",
		"is_decltype_owner",
		"is_directive_ready",
		"is_in_macro_tokens",
		"named",
		"node",
		"outer",
		"transparent_outer",
		"transparent_receiver"
	)

	def __len__(self: Ancestors) -> int:
		"""保持する祖先の数を返す
		引数：
			self: 祖先の親リンク
		戻値：
			祖先の個数
		"""
		# 照合結果の返戻
		return self.depth

	def __getitem__(self: Ancestors, index: int) -> Node:
		"""負の添字で指定した近い祖先を返す
		添字の絶対値 K に対して O(K)
		引数：
			self: 祖先の親リンク
			index: 直近を `-1` とする負の添字
		戻値：
			指定した祖先
		送出例外：
			IndexError: 添字が保持する範囲外の場合
			RuntimeError: 祖先の親リンク又はノードが宣言した深さと矛盾する場合
		"""
		# 祖先の添字の検査
		if not -self.depth <= index < 0:
			raise IndexError(index)
		current: Ancestors = self
		for _ in range(-index - 1):
			if current.outer is None:
				raise RuntimeError("ancestor link ended before its declared depth")
			current = current.outer
		if current.node is None:
			raise RuntimeError("ancestor link has no node at its declared depth")
		# 照合結果の返戻
		return current.node

	def __reversed__(self: Ancestors) -> Iterator[Node]:
		"""直近の親から外側へ祖先を辿る
		祖先の深さ D に対して O(D)
		引数：
			self: 祖先の親リンク
		戻値：
			親から根へ辿る反復子
		"""
		# 祖先の親リンクの走査
		current: Ancestors = self
		while current.node is not None:
			yield current.node
			if current.outer is None:
				break
			current = current.outer

	def get_facts(self: Ancestors) -> TreeFacts:
		"""外側の根に属する要約を共有し，明示した祖先の入口でも１度だけ作る
		未投影の木のノード数 N・祖先の深さ D に対して O(N+D)，再取得は O(1)
		引数：
			self: 現在の祖先の所属
		戻値：
			所属の木と祖先の間で共有する意味の要約
		送出例外：
			ValueError: 木を持たない空の所属から要約を求めた場合
		"""
		# 共有する意味の要約の取得
		if self.facts is None:
			contexts: list[Ancestors] = []
			outer: Ancestors|None = self
			while outer is not None and outer.node is not None:
				contexts.append(outer)
				outer = outer.outer
			if not contexts:
				raise ValueError("AST facts require their owner")
			facts: TreeFacts = TreeFacts([contexts[-1].node])
			is_decltype_owner: bool = False
			for context in reversed(contexts):
				context.facts: TreeFacts|None = facts
				if context.node.type in ("function_definition", "lambda_expression"):
					is_decltype_owner = facts.decl_auto[context.node]
				context.is_decltype_owner: bool = is_decltype_owner
		# 所属に共有する意味の要約の返戻
		return self.facts

	def get_directive_boundary(self: Ancestors) -> Node|None:
		"""コンテナーの最初の非ディレクティブ文を１度取得して共有する
		初回は子の数 N に対して O(N)，再取得は O(1)
		引数：
			self: ディレクティブの境界を共有するコンテナーの所属
		戻値：
			文字列の括弧の除去でディレクティブに変わり得る最初の文
			ディレクティブに変わり得ない文が無い場合は `None`
		"""
		# ディレクティブの境界の取得
		if not self.is_directive_ready:
			self.is_directive_ready: bool = True
			statements: list[Node] = (
				self.named if self.named is not None else Node.get_named_children(self.node) if self.node is not None else []
			)
			for statement in statements:
				if statement.type == "hash_bang_line":
					continue
				expressions: list[Node] = Node.get_named_children(statement)
				if statement.type != "expression_statement" or len(expressions) != 1 or expressions[0].type != "string":
					self.directive_boundary: Node|None = statement
					break
		# 同じコンテナーの子の間で共有する境界の返戻
		return self.directive_boundary

	def set_facts(self: Ancestors, facts: TreeFacts) -> None:
		"""所属する木の意味の要約を設定する
		引数：
			self: 設定する祖先の所属
			facts: 共有する意味の要約
		"""
		# 共有する要約の設定
		self.facts: TreeFacts|None = facts
		# 終了
		return

	def __init__(self: Ancestors, outer: Ancestors|None = None, node: Node|None = None, named: list[Node]|None = None) -> None:
		"""直近の祖先と外側のリンクを保持する
		開始タグの子の数 N と属性の文字数 L に対して O(N+L)
		引数：
			self: 構築する祖先の親リンク
			outer: 更に外側のリンク，最外では `None`
			node: 直近の祖先，空のリンクでは `None`
			named: 呼出元が取得済の名前付子，未取得なら `None`
		"""
		# 祖先の状態の初期化
		self.facts: TreeFacts|None = outer.facts if outer is not None else None
		self.function: Node|None = (
			node if
			node is not None and node.type in ("function_definition", "lambda_expression") else
			outer.function if outer is not None else None
		)
		self.is_decltype_owner: bool = (
			bool(self.facts and self.facts.decl_auto[node]) if
			node is not None and node.type in ("function_definition", "lambda_expression") else
			bool(outer and outer.is_decltype_owner)
		)
		self.transparent_outer: Ancestors|None = self
		self.transparent_receiver: Node|None = node
		if node is not None and outer is not None and (is_paren_wrapper(node.type) or node.type == "non_null_expression"):
			self.transparent_outer: Ancestors|None = outer.transparent_outer
			self.transparent_receiver: Node|None = outer.transparent_receiver if outer.transparent_outer is not outer else node
		self.empty_lists: dict[Node, bool] = outer.empty_lists if outer is not None else {}
		self.node: Node|None = node
		self.outer: Ancestors|None = outer
		self.depth: int = (len(outer) if outer else 0) + bool(node)
		self.named: list[Node]|None = named
		self.is_directive_ready: bool = False
		self.directive_boundary: Node|None = None
		self.is_in_macro_tokens: bool = bool(outer and outer.is_in_macro_tokens or node and node.type in RUST_TOKEN_TREES)
		# HTML の要素を読む名前空間は，最も外側の祖先から文書の順に求める（外来内容を抜けた後の兄弟も HTML の名前空間で読む為）
		self.html_root: Node|None = outer.html_root if outer is not None and outer.html_root is not None else node
		# 終了
		return

# HTML の構文解析で，外来内容（統合点の外の `svg`，`math` の中）を抜けて HTML の要素と為る開始タグ
HTML_BREAKOUT_TAGS: frozenset[str] = frozenset(
	(
		"b",
		"big",
		"blockquote",
		"body",
		"br",
		"center",
		"code",
		"dd",
		"div",
		"dl",
		"dt",
		"em",
		"embed",
		"h1",
		"h2",
		"h3",
		"h4",
		"h5",
		"h6",
		"head",
		"hr",
		"i",
		"img",
		"li",
		"listing",
		"menu",
		"meta",
		"nobr",
		"ol",
		"p",
		"pre",
		"ruby",
		"s",
		"small",
		"span",
		"strong",
		"strike",
		"sub",
		"sup",
		"table",
		"tt",
		"u",
		"ul",
		"var"
	)
)

# 木の組毎の HTML の要素を読む名前空間（新しい物から高々４つを保つ）
HTML_NAMESPACES: list[tuple[Node, dict[Node, str]]] = []

def html_namespaces(root: Node) -> dict[Node, str]:
	"""HTML の構文解析が各要素（と其の開始タグ）を読む名前空間を，文書の順に１度だけ求める（外来内容・統合点と外来内容を抜ける規則）
	外来内容の中で，HTML の要素と為る開始タグ（`b`, `p`, `table` 等，`color`, `face`, `size` の属性を持つ `font`）と，`br`, `p` の終了タグに会うと，統合点・HTML の要素迄の外来内容の要素を閉じ，其の後の内容を HTML の名前空間で読む
	初回はノード数 N と開始タグの文字数の和 B に対して O(N+B)，以降は O(1)
	引数：
		root: 木の根
	戻値：
		要素と其の開始タグ毎の，其の要素を読む名前空間
	"""
	for cached_root, cached in HTML_NAMESPACES:
		if cached_root is root:
			# 求めた名前空間の返戻
			return cached
	found: dict[Node, str] = {}
	# 深さ毎の，次の子を読む名前空間（文書の順に辿る為，外来内容を抜けた後の兄弟は書き換えた名前空間で読む）
	frames: list[str] = ["html"]
	pending: list[tuple[Node, int]] = [(root, 0)]
	while pending:
		node, depth = pending.pop()
		del frames[depth + 1:]
		namespace: str = frames[depth]
		tag: str = ""
		if node.type == "element" and node.children:
			start: Node = node.children[0]
			tag = next((child.text.lower() for child in start.children if child.type == "tag_name"), "")
			is_breaking: bool = (
				tag in HTML_BREAKOUT_TAGS or tag == "font" and
				any(attribute.group(1).lower() in ("color", "face", "size") for attribute in ATTRIBUTE.finditer(start.text[len(tag) + 1:-1]))
			)
		else:
			is_breaking = (
				node.type == "erroneous_end_tag" and
				any(child.type == "erroneous_end_tag_name" and child.text.lower() in ("br", "p") for child in node.children)
			)
		if is_breaking and namespace in ("math", "svg"):
			# 統合点・HTML の要素迄の外来内容の要素を閉じた物として，其の後の内容を HTML の名前空間で読む
			level: int = depth
			while level > -1 and frames[level] in ("math", "svg"):
				frames[level] = "html"
				level -= 1
			namespace = "html"
		if not tag:
			frames.append(namespace)
		else:
			found[node] = found[node.children[0]] = namespace
			frames.append(html_child_namespace(namespace, node))
		pending.extend((child, depth + 1) for child in reversed(node.children) if not child.type.startswith("embedded:"))
	HTML_NAMESPACES.insert(0, (root, found))
	del HTML_NAMESPACES[4:]
	# 要素毎の名前空間の返戻
	return found

def html_child_namespace(namespace: str, element: Node) -> str:
	"""HTML の構文解析が要素の子を読む名前空間を，要素を読んだ名前空間と其の開始タグから求める（外来内容と HTML の統合点）
	開始タグの文字数 B に対して O(B)
	引数：
		namespace: 要素を読んだ名前空間（`html`・`svg`・`math`・MathML の本文の統合点の中の `math_text`）
		element: 開始タグを最初の子に持つ要素
	戻値：
		子を読む名前空間
	"""
	start: Node = element.children[0]
	tag: str = next((child.text.lower() for child in start.children if child.type == "tag_name"), "")
	if namespace == "math_text":
		namespace = "math" if tag in ("malignmark", "mglyph") else "html"
	if namespace == "html" and tag in ("math", "svg"):
		namespace = tag
	match namespace:
		case "svg" if tag in ("desc", "foreignobject", "title"):
			namespace = "html"
		case "math" if tag in ("mi", "mn", "mo", "ms", "mtext"):
			namespace = "math_text"
		case "math" if tag == "annotation-xml":
			for attribute in ATTRIBUTE.finditer(start.text[len(tag) + 1:-1]):
				if (
					attribute.group(1).lower() == "encoding" and
					unescape(next((value for value in attribute.groups()[1:] if value is not None), "")).lower() in
					("application/xhtml+xml", "text/html")
				):
					namespace = "html"
					break
	# 子を読む名前空間の返戻
	return namespace

def has_semantic_parens(ancestors: Ancestors, node: Node, lang: str) -> bool:
	"""マクロ・型・ディレクティブ・短絡の意味を変える最外のラッパーかを返す
	重なったラッパーの数でなく，裸の名前と括弧付の式の区別を保持する
	初回のマクロ投影の費用 P・参照する構文のノード数 N・祖先の深さ D に対して O(P+N+D)
	引数：
		ancestors: 直近の祖先から外側へ辿るリンク
		node: 単一要素を包むノード
		lang: 言語キー
	戻値：
		意味の比較へラッパーのマーカーを残すなら真
	送出例外：
		RuntimeError: ディレクティブを持つコンテナーの親リンクが欠ける場合
	"""
	# 括弧の文脈の取得
	if not ancestors:
		# 外側の構文が無い事の返戻
		return False
	facts: TreeFacts = ancestors.get_facts()
	parent: Node = ancestors[-1]
	if lang in ("c", "cpp", "h"):
		facts.prepare_macro_parens(ancestors, lang)
		if node in facts.macro_parens:
			# マクロの展開・呼出抑止・型引数との区別を保持したラッパーの返戻
			return True
	if lang in ("typescript", "tsx") and node.type == "parenthesized_type":
		inner: Node|None = facts.inner[node]
		# 同種の交差型も，明示したグループ毎の簡約で型が変わり得る
		# 重なる括弧の外層だけを残し，型全体又は原子型のラッパーとは区別する
		# 最外層の交差型を保護する判定の返戻
		return parent.type == "intersection_type" and inner is not None and inner.type == parent.type
	if lang in ("css", "scss") and node.type == "parenthesized_query":
		# メディア・サポートの問合せの最外の括弧は，特徴の問合せ `(color)` と媒体の型の名前 `color` を区別する為に残し，重なった内側は冗長とする
		# 問合せの最外の括弧かの返戻
		return parent.type != "parenthesized_query"
	postfix: tuple[str, ...] = "call_expression", "member_expression", "new_expression", "subscript_expression"
	if lang == "cpp":
		if parent.type not in ("decltype", "return_statement") and node not in facts.decl_initial:
			# 型の取得規則へ作用しない文脈では内側を走査しない
			# 型の取得規則へ作用しない場合の偽の返戻
			return False
	elif lang == "python":
		if (
			not (parent.type == "assignment" and facts.named[parent][0] is node) or not any(child.type == ":" for child in parent.children)
		):
			# アノテーション付代入の対象以外では内側を走査しない
			# アノテーション付代入の対象でない場合の偽の返戻
			return False
	elif lang in ARRAY_LANGS:
		# `!` は実行時に受手を変えない為，其の外側の後置演算迄を見る
		receiver: Node = node
		outer: Ancestors|None = ancestors
		if parent.type == "non_null_expression":
			receiver = ancestors.transparent_receiver
			outer = ancestors.transparent_outer
			if not outer:
				# 意味の区別を追加しない事の返戻
				return False
			parent = outer[-1]
		if parent.type != "expression_statement" and (
			parent.type not in postfix or facts.named[parent][0] is not receiver or
			any(child.type in ("?.", "optional_chain") for child in parent.children)
		):
			# 文又は短絡を継続する受手以外では内側を走査しない
			# 文又は短絡を継続する受手でない場合の偽の返戻
			return False
	else:
		# 意味を持つラッパーを比較する言語の対象外である事の返戻
		return False
	inner: Node|None = facts.inner[node]
	if inner is None:
		# 意味の区別を追加しない事の返戻
		return False
	if lang == "python":
		# アノテーション付代入の裸の名前との区別の返戻
		return inner.type == "identifier"
	if lang in ARRAY_LANGS:
		if parent.type == "expression_statement":
			if (
				(inner.type != "string" or len(ancestors) < 2) or (container := ancestors[-2]).type != "program" and
				not (container.type == "statement_block" and len(ancestors) > 2 and ancestors[-3].type in DIRECTIVE_FUNCTIONS)
			):
				# 保存条件を満たさない場合の偽の返戻
				return False
			if ancestors.outer is None:
				raise RuntimeError("directive container has no ancestor link")
			# 子一覧と境界を共有するコンテナーのリンクから，ディレクティブに為り得る位置かの返戻
			return ancestors.outer.get_directive_boundary() is parent
		# 実引数・添字の中へ入らず，受手の連続に在る省略可能チェーンだけを調べる
		# 受手の連続に属する短絡の要約だけを読む
		# 受手の連続に属する短絡の要約の返戻
		return facts.optional[inner]
	if inner.type not in ("field_expression", "identifier", "qualified_identifier", "template_function"):
		# 括弧の有無で型の取得規則が変わらない式の返戻
		return False
	if parent.type == "decltype" or node in facts.decl_initial:
		# 型の取得と初期値の値・参照の区別の返戻
		return True
	# 最内の関数の見出だけから投影した返戻型を読む
	# 最内の関数の返戻型の要約の返戻
	return ancestors.is_decltype_owner

def is_kotlin_value_discarded(ancestors: Ancestors, node: Node) -> bool:
	"""枝と末尾式の値を外側へ辿り，値の破棄を確認する
	祖先の深さ D と其の直下の子の総数 N に対して O(D+N)
	引数：
		ancestors: 外側の構文
		node: 値の使用を調べる式
	戻値：
		値を捨てる文脈へ達した場合は真
	"""
	# 値の受手の走査
	outer: Node = node
	for parent in reversed(ancestors):
		match parent.type:
			case "statements":
				if (statements := Node.get_named_children(parent)) and outer is not statements[-1]:
					# 末尾以外の文の値は本体の値に為らない
					return True
			case "function_body":
				# 式本体の返戻値を，波括弧付の本体の末尾文と区別する
				return any(child.type == "{" for child in parent.children)
			case "do_while_statement" | "for_statement" | "while_statement":
				# 条件と反復対象の値は使い，本体の値だけを捨てる
				return outer.type == "control_structure_body"
			case "finally_block":
				# `finally` の本体の値は `try` の式の値に為らず捨てる（Kotlin の言語仕様の try-expression）
				return True
			case _ if not (
				is_paren_wrapper(parent.type) or parent.type == "control_structure_body" or
				parent.type in ("if_expression", "when_entry") and outer.type == "control_structure_body" or
				parent.type == "when_expression" and outer.type == "when_entry" or
				# `try` の本体と `catch` の本体の末尾の値は `try` の式の値と為り，外側の文脈で使われ方を決める
				parent.type in ("try_expression", "catch_block") and outer.type in ("statements", "catch_block")
			):
				# 初期化子・実引数・返戻・ラムダ等では，値の破棄を推測しない
				# 値の破棄を確認出来ない場合の偽の返戻
				return False
		outer = parent
	# 値を捨てる文脈が見付からない結果の返戻
	return False

def is_discarded_update(lang: str, ancestors: Ancestors, node: Node) -> bool:
	"""増減の値を捨てる文脈と，前後の形式が同じ更新を行う対象を確認する
	束縛の準備費用 S・祖先の深さ D・増減の本文長 B に対して O(S+D+B)
	引数：
		lang: 対象言語
		ancestors: 外側の構文と共有事実
		node: 増減のノード
	戻値：
		前置・後置の選択だけを比較から除ける場合は真
	"""
	# 増減の利用文脈の照合
	if (
		node.type not in
		("postfix_expression", "postfix_unary_expression", "prefix_expression", "prefix_unary_expression", "update_expression") or
		not ancestors
	):
		# 更新の等価性を確定出来ない結果の返戻
		return False
	if lang == "kotlin":
		# 同じ増減演算の値を捨てる場合だけ，前後の形式を揃える
		# 値を捨てる組込の増減かの判定の返戻
		return any(child.type in ("++", "--") for child in node.children) and is_kotlin_value_discarded(ancestors, node)
	outer: Node = node
	parent: Node|None = None
	is_left_operand: bool = False
	# 値を捨てるカンマ式の被演算子も，其のカンマ式の値と同じく捨てる
	for candidate in reversed(ancestors):
		if not is_paren_wrapper(candidate.type) and candidate.type not in ("comma_expression", "sequence_expression"):
			parent = candidate
			break
		if candidate.type in ("comma_expression", "sequence_expression") and Node.get_named_children(candidate)[-1:] != [outer]:
			# カンマ式の最後でない被演算子の値は，カンマ式の値の使途に依らず捨てる
			is_left_operand = True
			break
		outer = candidate
	if not is_left_operand and (
		parent is None or
		not (parent.type == "expression_statement" or parent.type == "for_statement" and outer.field in ("increment", "update"))
	):
		# 更新の等価性を確定出来ない結果の返戻
		return False
	if lang in ("csharp", "java", "javascript", "php", "typescript", "tsx"):
		# 多重定義の前置・後置を別々に選ばない言語の返戻
		return True
	if lang not in ("c", "cpp", "h"):
		# 更新の等価性を確定出来ない結果の返戻
		return False
	named: list[Node] = Node.get_named_children(node)
	if len(named) != 1:
		# 更新の等価性を確定出来ない結果の返戻
		return False
	facts: TreeFacts = ancestors.get_facts()
	macro_names: set[str] = (
		set(re.findall(r"[A-Za-z_]\w*", node.text)) |
		{ "char", "char16_t", "char32_t", "double", "float", "int", "long", "short", "signed", "unsigned", "wchar_t" }
	)
	if active_macros(ancestors, node, macro_names, lang):
		# 対象名又は組込型の置換を，宣言型だけで打ち消さない
		# 対象名又は組込型が置換された場合の偽の返戻
		return False
	if lang == "c":
		# C の組込の更新の返戻
		return True
	while len(named) == 1 and is_paren_wrapper(named[0].type):
		named = Node.get_named_children(named[0])
	if len(named) != 1 or named[0].type != "identifier":
		# 更新の等価性を確定出来ない結果の返戻
		return False
	root: Node = ancestors[-len(ancestors)]
	# ラムダの中も，其の中で宣言した組込型の名前だけを確定する
	facts.prepare_update_names(root)
	# 翻訳単位で共有する束縛から確定した対象の返戻
	return named[0] in facts.update_names[root]

def is_go_true_bound(ancestors: Ancestors, node: Node) -> bool:
	"""導入の位置と有効範囲を１度収集し，Go の真の組込名の遮蔽を調べる
	初回はノード数 N に対して O(N)，以後の照会は O(1)
	引数：
		ancestors: 条件を囲む構文
		node: 条件のノード
	戻値：
		組込名を遮蔽する導入が見える場合は真
	"""
	# Go の組込名の遮蔽の照合
	if not ancestors:
		# 宣言を持たない単独のリテラルの返戻
		return False
	facts: TreeFacts = ancestors.get_facts()
	facts.prepare_go_true(ancestors)
	# 使用位置へ投影した遮蔽の返戻
	return facts.go_true.get(node, False)

def c_bitfield_roots(lang: str, roots: list[Node]) -> list[Node]:
	"""ビットフィールドの幅と初期化子を分け，旧パーサーの誤読から独立に照合する
	ソース長 B・ノード数 N と２回の解析費用 P に対して O(B+N+P)
	引数：
		lang: C 系の言語
		roots: 独立した構文木
	戻値：
		型・宣言名・幅・初期化を保持した木
	"""
	# ビットフィールドの宣言の収集
	text: str = "".join(root.text for root in roots)
	bodies: set[int] = set()
	names: set[int] = set()
	unnamed: set[int] = set()
	attributes: dict[int, list[Node]] = {}
	pending: list[Node] = list(roots)
	while pending:
		node: Node = pending.pop()
		if node.type == "field_declaration_list":
			bodies.add(node.start)
		if node.type == "field_identifier" and node.field == "declarator":
			names.add(node.end)
		if node.type == "field_declaration":
			declarator: Node|None = None
			local_attributes: list[Node] = []
			has_type: bool = False
			for child in node.children:
				if child.field == "type":
					has_type = True
				elif child.type == ",":
					declarator = None
					local_attributes = []
				elif child.type == "attribute_declaration" and has_type:
					local_attributes.append(child)
				elif child.type == "bitfield_clause":
					# 欠けた名前は直後の幅だけに属し，同じ宣言の別の名前を消さない
					if (
						declarator is None or declarator.type == "MISSING" or
						declarator.type == "attributed_declarator" and any(part.type == "MISSING" for part in declarator.children)
					):
						unnamed.add(child.start)
						attributes[child.start] = (
							local_attributes +
							([part for part in declarator.children if part.type == "attribute_declaration"] if declarator is not None else [])
						)
				elif child.field == "declarator":
					declarator = child
					# 拡張文法の無名の宣言子も，同じ幅・属性の比較単位へ渡す
					if child.type == "attributed_declarator":
						for part in child.children:
							if part.type == "bitfield_clause":
								unnamed.add(part.start)
								attributes[part.start] = [item for item in child.children if item.type == "attribute_declaration"]
		pending.extend(node.children)
	if not bodies or not names and not unnamed:
		# ビットフィールドの候補が無い木では，トークン列を追加で構築しない
		# ビットフィールドの候補が無い場合の元の木の返戻
		return roots
	tokens: list[CppToken] = [token for token in cpp_tokens(text, lang in ("cpp", "h")) if token.kind not in ("comment", "space")]
	pairs: dict[int, int] = {}
	stack: list[int] = []
	for idx, token in enumerate(tokens):
		if token.text in ("(", "[", "{"):
			stack.append(idx)
		elif (
			token.text in (")", "]", "}") and stack and
			(tokens[opening := stack.pop()].text, token.text) in (("(", ")"), ("[", "]"), ("{", "}"))
		):
			pairs[opening] = idx
	clauses: dict[int, tuple[int, int, int, int, str]] = {}
	for opening, closing in pairs.items():
		if tokens[opening].start not in bodies:
			continue
		pos: int = opening + 1
		while pos < closing:
			if tokens[pos].text != ":" or not pos or tokens[pos - 1].end not in names and tokens[pos].start not in unnamed:
				pos = pairs.get(pos, pos) + 1
				continue
			colon: int = pos
			name_end: int = tokens[pos + 1].start + 1 if tokens[pos].start in unnamed else tokens[pos - 1].end
			pos += 1
			width_begin: int = pos
			width_end: int = -1
			initializer: int = -1
			has_conditional: bool = False
			while pos < closing and tokens[pos].text not in (",", ";"):
				mark: str = tokens[pos].text
				if mark == "?":
					has_conditional = True
				if width_end < 0 and (mark == "{" or mark == "=" and not has_conditional):
					width_end = pos
					initializer = pos + (mark == "=")
				pos = pairs.get(pos, pos) + 1
			if pos >= closing or pos == width_begin:
				# 不完全な宣言の境界を正常なビットフィールドとして修復しない
				# 宣言の境界が不完全な場合の元の木の返戻
				return roots
			if width_end < 0:
				width_end = pos
			if tokens[colon].start in unnamed and initializer > -1:
				# 無名のビットフィールドへ初期化子を付けた不正な入力を修復しない
				# 無名のビットフィールドへ初期化子が付く場合の元の木の返戻
				return roots
			clauses[name_end] = (
				tokens[colon].start,
				tokens[width_begin].start,
				tokens[width_end - 1].end,
				tokens[pos - 1].end,
				text[tokens[initializer].start:tokens[pos - 1].end] if initializer > -1 else ""
			)
			pos += 1
	if not clauses:
		# 幅の境界を独立に得れない場合は，生の木の保持検査を続ける
		# 幅の境界を確認出来ない場合の元の木の返戻
		return roots
	masked: list[str] = list(text)
	expressions: list[str] = []
	for begin, width_begin, width_end, end, initializer in clauses.values():
		masked[begin:end] = re.sub(r"[^\r\n]", " ", text[begin:end])
		if begin in unnamed:
			masked[width_begin] = "a"
			for attribute in attributes[begin]:
				masked[attribute.start:attribute.end] = re.sub(r"[^\r\n]", " ", text[attribute.start:attribute.end])
		expressions.extend(("int alpha=(" + text[width_begin:width_end] + ");", "int beta=" + (initializer or "0") + ";"))
	logical: str = "".join(masked)
	result: list[Node] = parse_dump(dump_ast(logical, lang), logical)
	probe: str = "void alpha(){" + "".join(expressions) + "}"
	parsed: list[Node] = parse_dump(dump_ast(probe, lang), probe)
	if has_error(result) or has_error(parsed):
		# 適応で別の構文のエラーを隠さず，未確認の入力は元の検査へ渡す
		# 別の構文のエラーを含む場合の元の木の返戻
		return roots
	values: list[Node] = []
	pending = list(reversed(parsed))
	while pending:
		if (node := pending.pop()).field == "value":
			values.append(node)
		else:
			pending.extend(reversed(node.children))
	if len(values) != len(clauses) << 1:
		# 幅・初期化子の欠落又は追加を，解析の成功だけで受理しない
		# 幅又は初期化子の個数が異なる場合の元の木の返戻
		return roots
	positions: dict[int, tuple[Node, Node]] = {
		position: (values[idx << 1], values[(idx << 1) + 1]) for idx, position in enumerate(clauses)
	}
	attached: int = 0
	width: Node
	initializer_node: Node
	begin: int
	end: int
	initializer: str
	part: Node
	start: int
	pending = list(result)
	while pending:
		node = pending.pop()
		node.source: str|None = text
		if node.type == "field_identifier" and node.end in positions:
			attached += 1
			width, initializer_node = positions[node.end]
			begin, width_begin, width_end, end, initializer = clauses[node.end]
			for part, start in (width, width_begin - 1), (initializer_node, end - len(initializer)):
				delta: int = start - part.start
				inner: list[Node] = [part]
				while inner:
					child: Node = inner.pop()
					child.text: str = child.text
					child.start += delta
					child.end += delta
					child.source: str|None = None
					inner.extend(child.children)
			name: Node = Node("" if begin in unnamed else node.text, node.kind, "unnamed_bitfield" if begin in unnamed else node.type)
			name.start, name.end, name.source = node.start, node.end, None if begin in unnamed else text
			node.type: str = "bitfield_declarator"
			node.children: list[Node] = [*attributes.get(begin, []), name, width]
			if initializer:
				node.children.append(initializer_node)
			node.end: int = end
			continue
		pending.extend(node.children)
	if attached != len(clauses):
		# 全ての幅・初期化子の所属を確認出来ない適応は採用しない
		# 全ての所属を確認出来ない場合の元の木の返戻
		return roots
	# 幅と初期化子の構造を，宣言子の所有範囲に保持した木の返戻
	return result

def cpp_template_roots(roots: list[Node]) -> list[Node]:
	"""記録された名前空間のクラステンプレートの型引数の閉じを分離する
	ノード数 N・本文長 B と必要時の再解析費用 P に対して O(N+B+P)
	引数：
		roots: C++ の独立した構文木
	戻値：
		既知の型だけから成る宣言の，閉記号を分けた木
	"""
	# 名前空間と型名の収集
	types: set[tuple[str, ...]] = set()
	templates: set[tuple[str, ...]] = set()
	pending: list[tuple[Node, tuple[str, ...], bool]] = [(root, (), False) for root in roots]
	while pending:
		node, namespace, is_template = pending.pop()
		match node.type:
			case "function_definition" | "lambda_expression":
				continue
			case "namespace_definition":
				name: Node|None = next((child for child in node.children if child.field == "name"), None)
				if name is None:
					continue
				namespace: tuple[str, ...] = *namespace, name.text
			case "class_specifier" | "struct_specifier":
				if (
					(name := next((child for child in node.children if child.field == "name"), None)) is not None and name.type == "type_identifier"
				):
					types.add((*namespace, name.text))
					if is_template:
						templates.add((*namespace, name.text))
				continue
		pending.extend((child, namespace, is_template or node.type == "template_declaration") for child in node.children)
	text: str = "".join(root.text for root in roots)
	tokens: list[CppToken] = [token for token in logical_tokens(text) if token.kind not in ("space", "comment")]
	marks: set[int] = set()
	def read_type(position: int, depth: int) -> int:
		"""既知の修飾型と，型だけの実引数列の直後を求める
		読むトークンの数 T に対して O(T)
		引数：
			position: 有意トークン列の読始
			depth: 型引数のネストの深さ
		戻値：
			確認した型の直後の位置，未知の型・欠落した区切又は６４段超のネストなら `-1`
		"""
		# 型のネストと終端の照合
		if depth > 64: # 型のネストを調べる上限
			# 過剰なネストを未確認とする結果の返戻
			return -1
		if position + 1 < len(tokens) and tokens[position].text == tokens[position + 1].text == ":":
			position += 2
		name: list[str] = []
		while position < len(tokens) and tokens[position].kind == "identifier":
			name.append(tokens[position].text)
			position += 1
			if position + 2 > len(tokens) or tokens[position].text != ":" or tokens[position + 1].text != ":":
				break
			position += 2
		if tuple(name) not in types:
			# 既知の型へ解決出来ない結果の返戻
			return -1
		if position < len(tokens) and tokens[position].text == "<" and tuple(name) in templates:
			while True:
				position = read_type(position + 1, depth + 1)
				if position < 0 or position >= len(tokens):
					# 型引数を読めない結果の返戻
					return -1
				if tokens[position].text != ",":
					break
			if tokens[position].text != ">":
				# 閉記号の欠落を示す結果の返戻
				return -1
			position += 1
		# 型の直後の位置の返戻
		return position
	for idx, token in enumerate(tokens):
		# 値の比較やシフトの途中から型として読み始めない
		if idx and tokens[idx - 1].text not in ("{", ";", "}"):
			continue
		end: int = read_type(idx, 0)
		if end < 0 or end + 2 > len(tokens) or tokens[end].kind != "identifier" or tokens[end + 1].text != ";":
			continue
		for pos in range(idx + 1, end):
			if tokens[pos - 1].text == tokens[pos].text == ">" and tokens[pos - 1].end == tokens[pos].start:
				marks.add(tokens[pos].start)
	if not marks:
		# 閉記号の分離が不要な木の返戻
		return roots
	parts: list[str] = []
	previous: int = 0
	for position in sorted(marks):
		parts.extend((text[previous:position], " "))
		previous = position
	parts.append(text[previous:])
	logical: str = "".join(parts)
	# 既知のテンプレートの型引数だけを，文法上同じ区切で読む木の返戻
	return parse_dump(dump_ast(logical, "cpp"), logical)

def has_rebound_empty_method(node: Node) -> bool:
	"""空の初期化子と誤読されたメソッドを，宣言子の束縛先から識別する
	直属の子と宣言子の連鎖の総数 N に対して O(N)
	引数：
		node: 独立に解析した宣言
	戻値：
		空の本体を持つ関数定義として読替えた場合は真
	"""
	# 複数の宣言子・代入・値を持つ初期化子を除外する
	if node.type != "field_declaration":
		# 読替の対象外の返戻
		return False
	declarators: list[Node] = [child for child in node.children if child.field == "declarator"]
	bodies: list[Node] = [child for child in node.children if child.type == "initializer_list"]
	if (
		len(declarators) != 1 or len(bodies) != 1 or any(child.type in (",", "=") for child in node.children) or
		[child.type for child in bodies[0].children if not is_comment(child.type)] != ["{", "}"]
	):
		# 関数の空の本体と確認出来ない宣言の返戻
		return False
	# 名前に最も近い演算が関数を宣言するかを確認する
	is_function: bool = False
	declarator: Node|None = declarators[0]
	while declarator is not None:
		if declarator.type == "function_declarator":
			is_function = True
		elif declarator.type in ("array_declarator", "pointer_declarator", "reference_declarator"):
			is_function = False
		declarator = next(
			(
				child for child in declarator.children if child.field == "declarator" or
				declarator.type == "parenthesized_declarator" and child.kind == "N" and not is_comment(child.type)
			),
			None
		)
	if not is_function:
		# 関数ポインター等の値の初期化を保持する返戻
		return False
	node.type: str = "function_definition"
	bodies[0].type: str = "compound_statement"
	bodies[0].field: str = "body"
	# 入力と候補を別々の構文事実で識別した結果の返戻
	return True

def c_cast_roots(lang: str, roots: list[Node]) -> list[Node]:
	"""型の束縛を独立に読み，曖昧な演算子を前置専用の解析用トークンで解析する
	ノード数 N・原文長 B，束縛の収集・照会の総費用 Q と再解析費用 P に対して O(N+B+Q+P)
	引数：
		lang: C 系の言語
		roots: 同じ原文の木
	戻値：
		原文の位置・演算子を保持した型変換の木
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		ValueError: パーサーの位置表が不正な場合
		json.JSONDecodeError: ノード値が有効な JSON でない場合
		subprocess.TimeoutExpired: パーサーが制限時間内に終了しない場合
	"""
	# 原文順のトークン境界から，括弧の直後と更新記号の後続を取得する
	text: str = "".join(root.text for root in roots)
	leaves: list[Node] = [part for part, _, _ in source_leaves(roots) if not is_comment(part.type)]
	following: dict[int, Node] = { left.end: right for left, right in zip(leaves, leaves[1:]) }
	repairs: dict[int, tuple[int, str]] = {}
	rebound_names: set[Node] = set()
	scopes: list[dict[str, bool]] = [{}]
	owners: list[str] = ["translation_unit"]
	bindings: dict[Node, tuple[dict[str, bool], bool]] = {}
	qualified: dict[str, bool] = {}
	prefix: list[str] = []
	ordered: list[Node] = []
	pending: list[tuple[Node, bool, str]] = [(root, False, "") for root in reversed(roots)]
	while pending:
		node, is_exit, parent_type = pending.pop()
		is_scope: bool = node.type in (
			"compound_statement",
			"field_declaration_list",
			"for_range_loop",
			"for_statement",
			"function_definition",
			"lambda_expression",
			"namespace_definition",
			"template_declaration"
		)
		if is_exit:
			if is_scope:
				scopes.pop()
				owners.pop()
			if node.type == "namespace_definition":
				prefix.pop()
			continue
		ordered.append(node)
		if is_scope:
			scopes.append({})
			owners.append(node.type)
		if node.type == "namespace_definition":
			prefix.append(next((child.text for child in node.children if child.field == "name"), ""))
		# 宣言子の葉を束縛の開始点とし，型名を遮蔽する値と仮引数も同じ表へ記録する
		if (
			node.type in ("alias_declaration", "declaration", "function_definition", "type_definition") or
			node.type == "parameter_declaration" and owners[-1] in ("function_definition", "lambda_expression")
		):
			is_type: bool = node.type in ("alias_declaration", "type_definition")
			for child in node.children:
				if child.field not in ("declarator", "name"):
					continue
				decl: Node|None = child
				while decl is not None and decl.type not in ("identifier", "type_identifier"):
					decl = next(
						(part for part in decl.children if part.field == "declarator" or part.kind == "N" and is_paren_wrapper(decl.type)),
						None
					)
				if decl is not None:
					bindings[decl] = scopes[-2] if node.type == "function_definition" else scopes[-1], is_type
		if node in bindings:
			scope, is_type = bindings[node]
			scope[node.text] = is_type
			if scope is scopes[0] or scope is scopes[-1] and owners[-1] == "namespace_definition":
				qualified["::".join((*prefix, node.text))] = is_type
		if (
			node.type == "parenthesized_expression" and node.text.startswith("(") and node.text.endswith(")") and
			parent_type in ("binary_expression", "cast_expression", "pointer_expression", "unary_expression", "update_expression") and
			len(named := Node.get_named_children(node)) == 1
		):
			name: Node = named[0]
			is_type_name: bool|None = None
			if name.type == "identifier":
				is_type_name = next((scope[name.text] for scope in reversed(scopes) if name.text in scope), None)
			elif name.type == "qualified_identifier":
				is_type_name = qualified.get(re.sub(r"\s+", "", name.text).removeprefix("::"))
			if (
				is_type_name is True and (operator := following.get(node.end)) is not None and operator.text in ("&", "*", "+", "++", "-", "--")
			):
				operand: Node|None = following.get(operator.end)
				if (
					operator.text not in ("++", "--") or
					operand is not None and (operand.kind == "N" or operand.text in ("!", "&", "(", "*", "+", "++", "-", "--", "~"))
				):
					repairs[operator.start] = operator.end, "~" if operator.text in ("+", "-") else "`" + operator.text
					type_parts: list[Node] = [name]
					while type_parts:
						part: Node = type_parts.pop()
						rebound_names.add(part)
						type_parts.extend(part.children)
		pending.append((node, True, parent_type))
		pending.extend((child, False, node.type) for child in reversed(node.children))
	if not repairs:
		# 型変換の読みを確定する必要の無い木の返戻
		return roots
	# 他の入力適応が確定した構造は，修復する演算子を含まない範囲で共有する
	affected: dict[Node, bool] = {}
	for node in reversed(ordered):
		is_rebound: bool = node in rebound_names or node.kind == "U" and node.start in repairs
		affected[node] = is_rebound or any(affected[child] for child in node.children)
	unchanged: dict[tuple[int, int, str], Node] = {}
	for node in ordered:
		if not affected[node]:
			unchanged.setdefault((node.start, node.end, node.field), node)
	# 解析用の綴りだけを置き換え，文字毎の元位置を同じ走査で保持する
	parts: list[str] = []
	origins: list[int] = []
	position: int = 0
	while position < len(text):
		if position in repairs:
			end, replacement = repairs[position]
			parts.append(replacement)
			origins.extend([position] * (len(replacement) - (end - position)))
			origins.extend(range(position, end))
			position = end
		else:
			parts.append(text[position])
			origins.append(position)
			position += 1
	origins.append(len(text))
	logical: str = "".join(parts)
	result: list[Node] = parse_dump(dump_ast(logical, grammar_ext(lang)), logical)
	work: list[list[Node]] = [result]
	while work:
		children: list[Node] = work.pop()
		for idx, node in enumerate(children):
			node.start, node.end = origins[node.start], origins[node.end]
			node.source: str|None = text
			if (original := unchanged.get((node.start, node.end, node.field))) is not None:
				children[idx] = original
			else:
				if node.kind == "U" and node.start in repairs:
					node.type: str = node.text
				work.append(node.children)
	# マーカーを含まず，元の綴りと同じ位置を持つ木の返戻
	return result

def c_binding_roots(lang: str, roots: list[Node]) -> list[Node]:
	"""既知の型・値を文頭の曖昧な構文へ渡し，宣言子を独立に読み直す
	ノード数 N・スコープ深さ D と必要な宣言の再解析費用 P に対して O(ND+P)
	引数：
		lang: C 系の言語
		roots: 同じ原文から求めた木
	戻値：
		名前の所属と原文の範囲を保持した木
	"""
	# 型と値の束縛の収集
	if lang == "cpp" or grammar_ext(lang) == "cpp":
		roots = cpp_template_roots(roots)
	roots = c_bitfield_roots(grammar_ext(lang), roots)
	text: str = "".join(root.text for root in roots)
	macro_names: set[str] = set(re.findall(r"(?m)^\s*#\s*(?:define|undef)\s+([A-Za-z_]\w*)", text))
	has_changed: bool = False
	pending: list[tuple[Node, dict[str, bool]]] = [(root, {}) for root in reversed(roots)]
	while pending:
		node, scope = pending.pop()
		if has_rebound_empty_method(node):
			has_changed = True
		if node.type in (
			"compound_statement",
			"field_declaration_list",
			"namespace_definition",
			"function_definition",
			"for_statement",
			"for_range_loop",
			"lambda_expression",
			"template_declaration"
		):
			scope: dict[str, bool] = dict(scope)
		if node.type == "template_declaration":
			parameters: list[Node] = [child for child in node.children if child.type == "template_parameter_list"]
			while parameters:
				if (
					(part := parameters.pop()).type in
					("type_parameter_declaration", "optional_type_parameter_declaration", "variadic_type_parameter_declaration")
				):
					for child in part.children:
						if child.type == "type_identifier":
							scope[child.text] = True
				else:
					parameters.extend(part.children)
		if node.type == "function_definition":
			parameters: list[Node] = [child for child in node.children if child.field == "declarator"]
			while parameters:
				if (part := parameters.pop()).type in ("parameter_declaration", "optional_parameter_declaration"):
					decl: Node|None = next((child for child in part.children if child.field == "declarator"), None)
					while decl is not None and decl.type != "identifier":
						decl = next(
							(child for child in decl.children if child.field == "declarator" or child.kind == "N" and is_paren_wrapper(decl.type)),
							None
						)
					if decl is not None:
						scope[decl.text] = False
				else:
					parameters.extend(part.children)
		if node.type in ("using_declaration", "using_directive"):
			scope.clear()
		if node.type in ("type_definition", "alias_declaration"):
			for child in node.children:
				if child.field in ("declarator", "name") and child.type == "type_identifier":
					scope[child.text] = True
		if (
			node.type in ("declaration", "expression_statement") and
			(match := re.match(r"([A-Za-z_]\w*)\s*(.*)", node.text, re.S)) is not None
		):
			name, rest = match.groups()
			is_builtin: bool = (
				name in ("char", "double", "float", "int", "long", "short", "signed", "unsigned", "void") or
				name == "bool" and lang in ("cpp", "h") or name == "_Bool" and lang == "c"
			)
			is_type_name: bool|None = None if name in macro_names else True if is_builtin else scope.get(name)
			if is_type_name is False and node.type == "declaration" and rest.startswith(("*", "&")):
				prefix: str = "void __scope(void){"
				logical: str = prefix + "(" + name + ")" + node.text[len(name):] + "}"
				parsed: list[Node] = parse_dump(dump_ast(logical, "cpp" if lang == "cpp" else "c"), logical)
				function: Node|None = next((child for child in parsed[0].children if child.type == "function_definition"), None)
				body: Node|None = next((child for child in function.children if child.field == "body"), None) if function is not None else None
				if (
					len((items := Node.get_named_children(body) if body is not None else [])) == 1 and items[0].type == "expression_statement" and
					not has_error(parsed)
				):
					work: list[Node] = [items[0]]
					while work:
						part: Node = work.pop()
						start, end = part.start - len(prefix), part.end - len(prefix)
						part.start: int = node.start + max(0, start - (2 if start > len(name) + 1 else 1))
						part.end: int = node.start + max(0, end - (2 if end > len(name) + 1 else 1))
						part.source: str|None = text
						work.extend(part.children)
					node.type: str = "expression_statement"
					node.children: list[Node] = items[0].children
					has_changed = True
			if (
				is_type_name is True and rest.startswith(("(", "*")) and (rest.startswith("(") or node.type == "expression_statement") and
				"#" not in node.text
			):
				logical: str = "int" + node.text[len(name):]
				if lang == "cpp":
					logical = re.sub(r"^int(\s*\(\s*)&(?!&)", r"int\1*", logical)
				parsed: list[Node] = parse_dump(dump_ast(logical, "c"), logical)
				if (
					len((items := Node.get_named_children(parsed[0]) if len(parsed) == 1 else [])) == 1 and items[0].type == "declaration" and
					not has_error(parsed)
				):
					declared: Node = items[0]
					work: list[Node] = [declared]
					while work:
						part: Node = work.pop()
						start, end = part.start, part.end
						part.start: int = node.start + (start + len(name) - 3 if start > 2 else start) # 補助ソースの `int` の３文字を元の型名の長さへ戻す
						part.end: int = node.start + (end + len(name) - 3 if end > 2 else end) # 補助ソースの `int` の３文字を元の型名の長さへ戻す
						part.source: str|None = text
						if lang == "cpp" and part.type == "*" and part.text == "&":
							part.type: str = "&"
						if lang == "cpp" and part.type == "pointer_declarator" and part.text.lstrip().startswith("&"):
							part.type: str = "reference_declarator"
						if not start and part.type == "primitive_type":
							part.type: str = "primitive_type" if is_builtin else "type_identifier"
						work.extend(part.children)
					node.type: str = "declaration"
					node.children: list[Node] = declared.children
					has_changed = True
		if node.type == "declaration":
			for child in node.children:
				if child.field != "declarator":
					continue
				decl = child
				while decl is not None and decl.type != "identifier":
					decl = next(
						(part for part in decl.children if part.field == "declarator" or part.kind == "N" and is_paren_wrapper(decl.type)),
						None
					)
				if decl is not None:
					scope[decl.text] = False
		for child in reversed(node.children):
			child_scope: dict[str, bool] = scope
			if node.type == "for_range_loop" and child.field == "body":
				child_scope = dict(scope)
				work = [part for part in node.children if part.field == "declarator"]
				while work:
					part: Node = work.pop()
					if part.type == "identifier":
						child_scope[part.text] = False
					work.extend(part.children)
			pending.append((child, child_scope))
	# 再投影した事を呼出元へ伝え，正規形と共有事実も作り直す
	# 再投影の有無を伝える木の返戻
	return c_cast_roots(lang, list(roots) if has_changed else roots)

def cpp_comment_source(
	text: str,
	is_logical: bool = False,
	should_preserve_comments: bool = False,
	can_splice_after_spaces: bool = False
) -> str:
	"""行継続とコードの改行を正規化し，通常の構造照合ではコメントを空白へ置き換える
	原文長 N に対して O(N)
	引数：
		text: 独立した入力又は候補
		is_logical: 行継続を既に１度読んだテキストか
		should_preserve_comments: 不透明な保護本文を照合する為にコメントを残すか
		can_splice_after_spaces: バックスラッシュと改行の間の水平空白を行継続に含めるか（C++23 の翻訳段階２）
	戻値：
		用途に従ってコメントを除去又は保持した翻訳段階のテキスト
	"""
	# コメントとリテラルの分類
	# 行コメントの終端の改行は別トークンとして保持する
	return "".join(
		" " if
		token.kind == "comment" and not should_preserve_comments else
		token.text if token.kind in ("comment", "literal") else token.text.replace("\r\n", "\n").replace("\r", "\n") for token in
		cpp_phase_tokens(text if is_logical else cpp_source(text, can_splice_after_spaces).text)
	)

def c_preprocessor_roots(lang: str, text: str, roots: list[Node], is_physical: bool = False) -> list[Node]:
	"""前処理行の引用内のコメント記号と生文字列内の改行を隠し，解析後に元の本文を戻す
	本文長 B・ノード数 N と必要時の再解析費用 P に対して O(B+N+P)
	引数：
		lang: C 系の言語
		text: 論理行の原文（`is_physical` なら行連結前の物理行の原文）
		roots: 原文の木
		is_physical: 行連結前の原文か（直後に改行の続くバックスラッシュは行連結であり，論理行の末尾の残存記号でない）
	戻値：
		前処理トークンの綴りと範囲を保持した木
	"""
	# 引用の誤読と，行継続後の残存記号を別々に判定する
	should_mask_quotes: bool = has_error(roots)
	line_end: re.Pattern[str] = re.compile(r"[ \t\f\v]*(?:\r\n?|\n|$)")
	chars: list[str] = list(text)
	is_directive: bool = False
	is_start: bool = True
	# 指示の名前の後の最初のトークン（取込のヘッダー名は引用の誤読の対象でない）
	directive_words: list[str] = []
	for token in cpp_phase_tokens(text):
		if token.kind == "space":
			# 指示の行末の空白は翻訳段階で意味を持たないが，パーサーは其の後の行を指示の実引数へ取り込む為，同じ長さの儘で改行の後へ移す
			if is_directive and (trailing := re.match(r"[ \t\f\v]+(\r?\n)", token.text)):
				chars[token.start:token.start + trailing.end()] = trailing[1] + trailing[0][:trailing.start(1)]
			if "\n" in token.text:
				is_start, is_directive = True, False
			continue
		if is_start and token.text == "#":
			is_directive = True
			directive_words = []
		is_header: bool = (
			is_directive and token.kind == "literal" and len(directive_words) == 2 and
			directive_words[1] in ("import", "include", "include_next")
		)
		if is_directive and token.kind != "comment":
			directive_words.append(token.text)
		# 閉じた引用でコメント記号を含まない物はパーサーも同じ境界で読む為，隠さずに指示の実引数として読ませる
		is_plain_literal: bool = (
			token.kind == "literal" and "//" not in token.text and "/*" not in token.text and
			bool(re.fullmatch(r"(?:u8|[uUL])?(?:\"(?:[^\"\\\r\n]|\\.)*\"|'(?:[^'\\\r\n]|\\.)+')", token.text))
		)
		# 生文字列内の物理改行はディレクティブを閉じず，本文は原文から独立に照合する
		if is_directive and token.kind == "literal" and CPP_RAW_HEAD.match(token.text) and any(char in token.text for char in "\r\n"):
			chars[token.start:token.end] = "x" * len(token.text)
		elif is_directive and should_mask_quotes and token.kind in ("comment", "literal") and not is_header and not is_plain_literal:
			chars[token.start:token.end] = re.sub(r"[^\r\n]", " " if token.kind == "comment" else "x", token.text)
		# 論理行の末尾に残ったバックスラッシュを，パーサーに再び行継続として読ませない（保護本文の照合で残す行コメントの末尾も同じ）
		if (
			token.text.endswith("\\") and
			(token.kind in ("comment", "punct") or token.kind == "literal" and token.text.startswith(("'", "\""))) and
			line_end.match(text, token.end) and not (is_physical and text.startswith(("\n", "\r"), token.end))
		):
			chars[token.end - 1] = "\x01"
		if token.kind != "comment":
			is_start = False
	logical: str = "".join(chars)
	# 行継続後の最終ディレクティブを閉じる，解析用の改行の補完
	if is_directive and logical and not logical.endswith("\n"):
		logical += "\n"
	if logical == "".join(root.text for root in roots):
		# 解析に必要な引用の置換が無い木の返戻
		return roots
	result: list[Node] = parse_dump(dump_ast(logical, grammar_ext(lang)), logical)
	pending: list[Node] = list(result)
	while pending:
		node: Node = pending.pop()
		# 解析用に補った末尾の改行は原文に無い為，範囲を原文の内に収める
		node.source: str|None = text
		node.start, node.end = min(node.start, len(text)), min(node.end, len(text))
		pending.extend(node.children)
	# 内容の比較には置換前の引用・コメントを使う木の返戻
	return result

def ruby_comparison_roots(roots: list[Node]) -> list[Node]:
	"""Ruby の行頭ディレクティブの厳密な終端を，コメント本文から区別する
	ソース長 B・ノード数 N・誤読した終端候補 K と解析費用 P に対して O(K(B+N+P))
	引数：
		roots: 独立した原文の木
	戻値：
		原文の範囲を保持し，偽の終端を通常の本文として読んだ木
	"""
	# Ruby の行頭ディレクティブの走査
	text: str = "".join(root.text for root in roots)
	masked: list[str] = list(text)
	result: list[Node] = roots
	while True:
		has_changed: bool = False
		pending: list[Node] = list(result)
		while pending:
			node: Node = pending.pop()
			if node.type == "uninterpreted" and node.start > 6: # 直前に７文字の `__END__` を置ける位置
				start: int = node.start - 7 # 逐語データの直前の `__END__` の開始位置へ戻す
				line_end: int = text.find("\n", node.start)
				if text[node.start:line_end if line_end > -1 else len(text)] not in ("", "\r") or start and text[start - 1] != "\n":
					masked[start] = "a"
					has_changed = True
			elif (
				is_comment(node.type) and node.text.startswith("=begin") and
				(end := re.search(r"(?m)^=end(?=[ \t\r\n\f\v]|$)", text[node.start + 6:])) is not None # `=begin` の６文字の後から探す
			):
				for false_end in re.finditer(r"=end", text[node.start:node.start + end.start() + 6]): # 本当の終端記号の前迄
					if masked[position := node.start + false_end.end() - 4] == "=": # 見掛の終端記号 `=end` の開始位置
						masked[position:position + 4] = "xxxx" # 見掛の終端記号の４文字を伏せる
						has_changed = True
			pending.extend(node.children)
		if not has_changed:
			break
		logical: str = "".join(masked)
		result = parse_dump(dump_ast(logical, "rb"), logical)
	pending = list(result)
	while pending:
		node = pending.pop()
		node.source: str|None = text
		pending.extend(node.children)
	# マーカーの本文も原文へ戻した木の返戻
	return result

def java_unicode_source(text: str, origins: list[int]|None = None) -> str:
	"""Java の字句解析に先行する Unicode エスケープを，適格な位置だけで解く
	ソース長 N に対して O(N)
	引数：
		text: 翻訳前のソース
		origins: 翻訳後の各文字の原文位置と終端の格納先
	戻値：
		論理ソース
	"""
	# Unicode エスケープの走査
	parts: list[str] = []
	pos: int = 0
	slashes: int = 0
	pattern: re.Pattern[str] = re.compile(r"\\u+([0-9A-Fa-f]{4})")
	while pos < len(text):
		if (match := pattern.match(text, pos) if text[pos] == "\\" and not slashes % 2 else None) is not None:
			value: int = int(match[1], 16)
			decoded: str = "\\u" + f"{value:04X}" if 0XD7FF < value < 0XE000 else chr(value)
			parts.append(decoded)
			if origins is not None:
				origins.extend([pos] * len(decoded))
			pos = match.end()
			slashes = 0
		else:
			parts.append(text[pos])
			if origins is not None:
				origins.append(pos)
			slashes = slashes + 1 if text[pos] == "\\" else 0
			pos += 1
	if origins is not None:
		origins.append(len(text))
	# 翻訳段階を１度だけ適用したソースの返戻
	return "".join(parts)

def c_trigraph_source(text: str) -> str:
	"""C17 の三連字を，行連結より前に１度だけ展開する
	文字数 N に対して O(N)
	引数：
		text: 物理ソース
	戻値：
		翻訳の第１段階を済ませたテキスト
	"""
	# 標準の９組を独立した定義で照合し，置換で出来た綴りは再読しない
	replacements: dict[str, str] = { "!": "|", "'": "^", "(": "[", ")": "]", "-": "~", "/": "\\", "<": "{", "=": "#", ">": "}" }
	# 各三連字を同じ翻訳段階のトークンへ置く返戻
	return re.sub(r"\?\?([!'()\-/<=>])", lambda match: replacements[match[1]], text)

def c_documentation_roots(lang: str, roots: list[Node]) -> list[Node]:
	"""ドキュメントの照合に使う木を，構造の照合と同じ C17 の三連字の展開と，空行へ繋ぐ行連結の読直を済ませたソースから読む
	関数の本体の中の前のメンバーのドキュメントには，頭の `<` を除いた本文を記録する
	本文長 B・ノード数 V・パーサーの実行時間 T に対して O(B+V+T)
	引数：
		lang: 言語キー
		roots: 翻訳前のソースを保持する木
	戻値：
		三連字を展開し，空行へ繋ぐ行連結を空白と読んだソースの木（読み直す物が無ければ元の木）
	"""
	if lang not in ("c", "cpp", "h"):
		# C 系でない言語の木の返戻
		return roots
	text: str = "".join(root.text for root in roots)
	translated: str = c_trigraph_source(text) if lang == "c" and "??" in text else text
	# 行末のバックスラッシュの後が空白だけの行なら，行連結は空の行を繋ぐだけで論理行は其の行で終わる（翻訳の第２段階）
	# パーサーは次の空でない行迄（行末の空白の後も同じ）を指示の本文へ取り込む為，前の空白とバックスラッシュを同じ長さの改行と空白と読ませる
	chars: list[str] = list(translated)
	for token in cpp_phase_tokens(translated):
		if token.kind == "punct" and token.text == "\\" and re.match(r"\r?\n[ \t\f\v]*(?:\r?\n|$)", translated[token.end:]):
			start: int = token.start
			while start and translated[start - 1] in " \t\f\v":
				start -= 1
			chars[start:token.end] = "\n" + " " * (token.end - start - 1)
	translated_roots: list[Node] = (
		roots if (logical := "".join(chars)) == text else parse_dump(dump_ast(logical, grammar_ext(lang)), logical)
	)
	# 関数の本体の中（ローカルの型の本体を除く）の前のメンバーのドキュメントは何処にも所属しない通常コメントであり，記号へ密着する頭の `<` と其の後の空白１つを除いた本文を読む（整形仕様 8.1）
	pending: list[tuple[Node, bool]] = [(root, False) for root in translated_roots]
	while pending:
		node, is_in_body = pending.pop()
		if is_in_body and is_comment(node.type) and node.text[3:4] == "<" and is_doc_notation(lang, node.text):
			node.comment_text = doc_body(lang, node.text).removeprefix("<").removeprefix(" ")
		for child in node.children:
			is_child_in_body: bool = (
				(is_in_body or child.type == "compound_statement" and node.type in ("function_definition", "lambda_expression")) and
				child.type not in ("field_declaration_list", "enumerator_list")
			)
			pending.append((child, is_child_in_body))
	# 構造の照合と同じ翻訳の第１段階と，空行へ繋ぐ行連結の読直を済ませた木（読み直す物が無ければ元の木）の返戻
	return translated_roots

def is_doc_notation(lang: str, raw: str) -> bool:
	"""コメントの開始記号がドキュメントの記法か調べる
	O(1)
	引数：
		lang: 言語キー
		raw: コメントの原文
	戻値：
		ドキュメントの記法なら真
	"""
	# ３個以上の星で始まる囲み・空の囲みと４個以上のスラッシュの行は飾り・通常のコメントであり，ドキュメントの記法でない
	if (
		raw.startswith(("/***", "/**/", "////")) or
		raw.startswith(("///", "//!", "/*!", "/**")) and lang not in DOC_NOTATION_LANGS[raw[:3]]
	):
		# 飾りの記法と，其の記法を持たない言語の `///`，`//!`，`/*!`，`/**` の偽の返戻
		return False
	# ドキュメントの開始記号の判定の返戻
	return raw.startswith(("/**", "/*!", "///", "//!", "=begin"))

def doc_body(lang: str, raw: str, unit: tuple[bytearray, bytearray, int]|None = None, should_split: bool = True) -> str:
	"""記法と継続行の装飾だけを除き，本文のコードの記号を保持する
	記録の文字数 B に対して O(B)
	引数：
		lang: 採用する記法の言語
		raw: １つのコメント記録
		unit: 同じ単位（整形仕様 8.3.3）の本文全体の囲みの内部とコードの保護の各位置の配列と，其の中の此の記録の本文の始まり（`None` なら記録だけの本文の保護範囲の外の全ての積んだ記号で分ける）
		should_split: 積んだ記号を論理行の区切として読むか（積んだ記号は行末コメントの段落の規定で，行末コメントでない物の ` // ` は本文，整形仕様 8.5.5）
	戻値：
		記法枠を除いた本文
	"""
	# 積んだ記号は行形式の開始記号で，`#` の行形式のコメントでは `#` も其の記号とする（整形仕様 8.5.5）
	stacked: str = r"(?://|#)" if raw.startswith("#") else "//"
	# 整形仕様 5.3 の名前迄を記号とする記法は，通常コメントと同じく記号の後の本文だけを読む（整形仕様 8.4 の統合は本文だけを加える）
	if (pattern := DIRECTIVE_NOTATIONS.get(lang)) is not None and (directive := pattern.match(raw)) is not None:
		raw = raw[:2] + raw[3 if raw.startswith("///") else directive.end():]
	# ドキュメントは製品が行末へ積む記録でなく，本文中の `//` も本文（コード例の行末コメント等）
	# 囲みの後へ積むコメントは囲みと別の記録である為，行形式・囲みの何方の記法でも同じ本文に読む（整形仕様 8.5 の記法の変換）
	is_doc: bool = is_doc_notation(lang, raw)
	# 物理行コメントの継続（全てのバージョン・処理系が読む，継続記法の直後の改行）を１度だけ読み，ブロックの本文のバックスラッシュは保持する
	if lang in ("c", "cpp", "h") and raw.startswith("//"):
		splice: str = r"(?:\\|\?\?/)(?:\r\n?|\n)" if lang == "c" else r"\\(?:\r\n?|\n)"
		raw = re.sub(splice, "", raw)
	# コメントの記法枠の読取
	if raw.startswith("=begin"):
		# 埋込ドキュメントの本文の返戻
		return re.sub(r"^=begin ?|\n=end(?:[ \t]|$)", "\n", raw).strip("\n")
	if raw.startswith("/*"):
		# `/**` をドキュメントの記法として読む囲みか（其れ以外の言語の `/*` の直後の `*` は本文）
		is_star_doc: bool = lang not in ("go", "css") and is_doc_notation(lang, raw)
		opening: str = r"^/\*+" if is_star_doc else r"^/\*"
		raw = re.sub(opening + r"|\*/$", "", raw)
		# `/*!` を記法に持たない言語では，`!` で始まる本文の一般の囲み（整形仕様 4.2 の `StarBangBlock`）
		if lang in DOC_NOTATION_LANGS["/*!"] and raw.startswith("!"):
			raw = raw[1:]
		physical: list[str] = raw.splitlines()
		# 継続行の `*` は，ドキュメントの記法の処理系（Javadoc・KDoc・Doxygen・JSDoc・PHPDoc・Swift のドキュメント用マークアップ）が行毎に除き，其の他（C# の XML・rustdoc と通常コメント）は全ての継続行に在る時だけ除く（整形仕様 1.3 の各ドキュメント形式の処理系の仕様）
		is_mark_per_line: bool = is_star_doc and lang in DOC_MARK_PER_LINE_LANGS
		# 行毎に除く処理系では `*` で始まらない継続行は他の行の読みを変えず，最初の `*` の継続行の `*` が本文と密着する囲みは，`*` を本文とする（`*` だけが２つ以上並ぶ行は区切の有無を示さない為に除いて最初の行を選ぶ）
		marked: list[str] = [line for line in physical[1:] if line.strip() and (not is_mark_per_line or re.match(r"^\s*\*", line))]
		# 続く `*` を全て除く処理系では，`*` だけの行（罫線）でない継続行の頭の `*` の並びを１つの記号とする（整形仕様 1.3，8.4.6）
		mark: str = r"^\s*(?:\*(?=\**\s*$)|\*+)" if is_mark_per_line and lang in DOC_MARK_RUN_LANGS else r"^\s*\*"
		if (
			marked and all(re.match(r"^\s*\*", line) for line in marked) and
			re.match(mark + r"(?:[^\S\r\n]|$)", next((line for line in marked if not re.fullmatch(r"\s*\*{2,}", line)), ""))
		):
			raw = "\n".join(
				# 先頭行の `*` の並び（罫線）は区切の空白の後でも本文とし，単独の `*` だけを装飾とする
				# `/**` を記法に持たない囲みの先頭行の `*` は，開始記号の後の本文（継続行の `*` は行の形の記号，整形仕様 8.5 の囲みの合成）
				re.sub(mark + " ?" if idx else r"^\s*\*(?!\*) ?", "", line) if
				idx or not line.startswith("**") and is_star_doc else
				line for idx, line in enumerate(physical)
			)
	else:
		# `#` に続く `#` は本文とする（`HashLine` は `#` だけを記号とする）
		# 行形式のドキュメントの記法を持たない言語の `///`，`//!` は，`//` の後の本文とする
		raw = re.sub(r"^(?://[!/]?|#) ?" if is_doc_notation(lang, raw) or not raw.startswith("//") else r"^// ?", "", raw)
	from verify_case_variants import comment_enclosures
	# 原文順に行末へ積んだ論理行の再分離（括弧・クォートの対応は同じ単位の通常コメントの本文全体で取る，整形仕様 8.3.3）
	matches: list[re.Match[str]] = (
		list(re.finditer(r"(?<=[^ \t\n])[ \t]+" + stacked + r"[ \t]+", raw)) if not is_doc and should_split else []
	)
	if not matches:
		# 分ける記号の無い本文の返戻
		return raw
	enclosed, protected, shift = unit if unit is not None else (*comment_enclosures(raw), 0)
	# 本文の行頭の `//` は積んだ記録の区切でなく本文とする
	# 積んだ記号は開始記号と其の後の半角スペースで，空白の続かない行末の `//` と，括弧・クォートと保持範囲の中の物は本文とする（整形仕様 8.5.5）
	pieces: list[str] = []
	cursor: int = 0
	for match in matches:
		if not (unit is not None and enclosed[shift + match.start()]) and not any(protected[shift + match.start():shift + match.end()]):
			pieces += [raw[cursor:match.start()], "\n"]
			cursor = match.end()
	# 装飾だけを除き，積んだ記号を改行へ置き換えた本文の返戻
	return "".join(pieces) + raw[cursor:]

def stacked_comment_context(lang: str, roots: list[Node]) -> bool:
	"""通常コメントの列で，括弧・クォート（前のコメントから開いた物を含む）の中の積んだ記号を区切としない本文を記録する
	括弧・クォートの対応は，記法に依らず同じアンカーの同じ側にコードを挟まずに続く通常コメントの本文全体で取る（整形仕様 8.3.3, 8.5.5）
	ノード数 N と本文の文字数 B に対して O(N+B)
	引数：
		lang: 言語キー
		roots: 入力又は候補の木
	戻値：
		括弧・クォートの対応に依り本文の読みを改めた記録が在れば真
	"""
	from verify_case_variants import comment_enclosures
	is_changed: bool = False
	pending: list[list[Node]] = [roots]
	while pending:
		siblings: list[Node] = pending.pop()
		# コードとドキュメントで区切る通常コメントの列（単位）毎に，本文全体の括弧・クォートの対応を１度だけ求めて各記録で引く
		units: list[list[Node]] = [[]]
		for node in siblings:
			if node.children:
				pending.append(node.children)
			if not is_comment(node.type) or is_doc_notation(lang, node.text):
				# コードとドキュメントは通常コメントの列を区切る
				units.append([])
				continue
			units[-1].append(node)
		for unit in units:
			records: list[bool] = [
				node.comment_text is None and bool(re.search(r"[^ \t\n][ \t]+(?://|#)[ \t]", node.text)) for node in unit
			]
			if not any(records):
				continue
			# 単位の本文全体は，各記録の記法枠を除いた本文（積んだ記号で分ける前の物）を改行で繋いだ物とする
			bodies: list[str] = [doc_body(lang, node.text, None, False) for node in unit]
			enclosed, protected = comment_enclosures("\n".join(bodies))
			shift: int = 0
			for node, is_record, raw in zip(unit, records, bodies):
				if is_record and (body := doc_body(lang, node.text, (enclosed, protected, shift))) != doc_body(lang, node.text):
					node.comment_text = body
					is_changed = True
				shift += len(raw) + 1
	# 読みを改めた記録の有無の返戻
	return is_changed

def doc_bracket_end(text: str, start: int, stop: int|None = None) -> int:
	"""引用・エスケープ・ネストを保って項目の型又は既定値の終端を返す
	開記号から閉じ（閉じなければ範囲の終わり）迄の文字数 B に対して O(B)
	引数：
		text: 項目の本文
		start: 開記号の位置
		stop: 読む範囲の終わり（`None` なら本文の終端）
	戻値：
		閉じの直後
		閉じなければ範囲の終わり
	"""
	# 項目の囲みの走査
	stack: list[str] = []
	quote: str = ""
	is_escaped: bool = False
	pairs: dict[str, str] = { "(": ")", "[": "]", "{": "}" }
	limit: int = len(text) if stop is None else stop
	for pos in range(start, limit):
		char: str = text[pos]
		if is_escaped:
			is_escaped = False
		elif char == "\\":
			is_escaped = True
		elif quote:
			if char == quote:
				quote = ""
		elif char in "\"'`":
			quote = char
		elif char in pairs:
			stack.append(pairs[char])
		elif stack and char == stack[-1]:
			stack.pop()
			if not stack:
				# 項目の囲みの終端の返戻
				return pos + 1
	# 未完の囲みの範囲の終わりの返戻
	return limit

def java_document_mask(body: str) -> bytearray:
	"""引用・HTML・インラインタグ内のコードの範囲を返す
	本文の文字数 B に対して O(B)
	引数：
		body: 翻訳後のドキュメント本文
	戻値：
		コードを保持する各位置の標識
	"""
	# コード例と参照の保持範囲の読取
	from verify_case_variants import comment_enclosures
	_, protected = comment_enclosures(body)
	pattern: str = r"<(/?)(code|pre)(?=[\s/>])(?:[^>\"']|\"[^\"]*\"|'[^']*')*>"
	stack: list[str] = []
	begin: int = 0
	for match in re.finditer(pattern, body, re.I):
		if match[1]:
			if stack and stack[-1] == match[2].lower():
				stack.pop()
				if not stack:
					protected[begin:match.end()] = b"\1" * (match.end() - begin)
		elif not match[0].endswith("/>"):
			if not stack:
				begin = match.start()
			stack.append(match[2].lower())
	if stack:
		protected[begin:] = b"\1" * (len(body) - begin)
	position: int = 0
	inline: re.Pattern[str] = re.compile(r"\{@[A-Za-z]\w*\b")
	while match := inline.search(body, position):
		begin = match.start()
		end: int = doc_bracket_end(body, begin)
		protected[begin:end] = b"\1" * (end - begin)
		position = end
	# 説明のデコードを適用しない範囲の返戻
	return protected

def java_document_body(raw: str) -> str:
	"""物理行の装飾と，エスケープが作る行の装飾をコード例と区別して読む
	本文の文字数 B に対して O(B)
	引数：
		raw: 元の物理行を保持したドキュメントコメント
	戻値：
		コードの内容を保持し，装飾だけを除いた翻訳後の本文
	"""
	# 物理行の装飾の読取
	physical: str = doc_body("java", raw)
	origins: list[int] = []
	body: str = java_unicode_source(physical, origins)
	protected: bytearray = java_document_mask(body)
	parts: list[str] = []
	position: int = 0
	for line in body.splitlines(keepends=True):
		if (
			position and physical[origins[position - 1]] == "\\" and (mark := re.match(r"[ \t]*\* ?", line)) is not None and
			not any(protected[position:position + mark.end()])
		):
			parts.append(line[mark.end():])
		else:
			parts.append(line)
		position += len(line)
	# 翻訳後のコードへ物理行の装飾の除去を再適用しない本文の返戻
	return "".join(parts)

def declaration_boundary_roots(lang: str, roots: list[Node], is_physical: bool = False) -> list[Node]:
	"""行頭の未知の名前の行と，次の行のアクセス指定の間へ解析用の終端を補って読み直す
	入力側は其の名前の行を未知の行として保護し，後続を独立したアクセス指定とする為，同じ読みで構造と保護領域を求める
	組込型で始まる宣言の前の名前は，改行に依らず宣言の修飾語として読む（整形仕様 5.2）為，此処では区切らない
	原文長 B・ノード数 N と解析費用 P に対して O(B+N+P)
	引数：
		lang: C 系の言語
		roots: 論理行の木（`is_physical` なら物理行の木）
		is_physical: 行連結前の原文の木か
	戻値：
		名前の後へ `;` を補った本文の木（対象が無ければ元の木）
	"""
	# 名前の行の直後の位置の収集
	text: str = "".join(root.text for root in roots)
	positions: list[int] = []
	pending: list[tuple[Node, Node|None]] = [(root, None) for root in reversed(roots)]
	while pending:
		node, parent = pending.pop()
		pending.extend((child, node) for child in reversed(node.children))
		parts: list[Node] = [child for child in node.children if not is_comment(child.type)]
		if (
			parent is not None and parent.type not in DECLARATION_SEQUENCES or len(parts) < 2 or
			parts[0].type not in ("macro_type_specifier", "type_identifier") or "\n" not in text[parts[0].end:parts[1].start]
		):
			continue
		if lang in ("cpp", "h") and parts[1].text in ("private", "protected", "public"):
			positions.append(parts[0].end)
	if not positions:
		# 補う位置の無い入力の返戻
		return roots
	pieces: list[str] = []
	previous: int = 0
	for position in sorted(set(positions)):
		pieces.extend((text[previous:position], ";"))
		previous = position
	pieces.append(text[previous:])
	# 前処理行の保護と同じ読みで，名前の行を独立させた本文の木の返戻
	return c_preprocessor_roots(lang, "".join(pieces), roots, is_physical)

def declaration_macro_words(roots: list[Node]) -> list[Node]:
	"""エラーを含む宣言で，前置・後置の属性と読む未知の名前を求める
	入力側の宣言の修飾語の読取と同じく，型の前・関数宣言子の後・確定した型と宣言子の間の名前だけを対象とする
	ノード数 N に対して O(N)
	引数：
		roots: C 系の構文木
	戻値：
		属性として読む名前の原文順の列
	"""
	# エラーの直接の文脈から得る，修飾語の候補
	found: list[Node] = []
	pending: list[tuple[Node, Node|None]] = [(root, None) for root in reversed(roots)]
	while pending:
		node, parent = pending.pop()
		if not has_error([node]):
			# エラーの無い部分木は候補を持たない
			continue
		children: list[Node] = Node.get_named_children(node)
		if node.type != "ERROR":
			pending.extend((child, node) for child in reversed(children))
			continue
		# 型と仮引数の後の名前を，宣言全体を包んだエラーでも後置の修飾語として読む
		has_type: bool = False
		can_have_suffix: bool = False
		suffix_begin: int = 0
		words: list[Node] = []
		for child in node.children:
			has_type = has_type or child.field == "type"
			if is_comment(child.type):
				continue
			if can_have_suffix:
				if child.type in ("identifier", "type_identifier") and not has_error([child]):
					words.append(child)
				else:
					del words[suffix_begin:]
					can_have_suffix = False
			if not has_type or child.type != "function_declarator":
				continue
			begin: int = len(words)
			has_parameters: bool = False
			is_suffix: bool = True
			for part in (item for item in child.children if not is_comment(item.type)):
				if not has_parameters:
					has_parameters = part.type == "parameter_list" and not has_error([part])
					continue
				if part.type != "identifier" or has_error([part]):
					is_suffix = False
					break
				words.append(part)
			if not is_suffix:
				del words[begin:]
			can_have_suffix = has_parameters and is_suffix
			suffix_begin = begin
		found.extend(words)
		if parent is None or parent.type not in (*DECLARATION_MACRO_OWNERS, *DECLARATION_MACRO_DECLARATORS):
			# 宣言の直接子以外のエラーの内側の探索
			pending.extend((child, node) for child in reversed(children))
			continue
		words = []
		function: Node|None = None
		is_candidate: bool = True
		for child in (item for item in node.children if not is_comment(item.type)):
			if function is None and not words and child.type == "function_declarator":
				params: Node|None = next((part for part in child.children if part.field == "parameters"), None)
				if params is None or has_error([params]):
					is_candidate = False
					break
				function = child
				continue
			if function is not None or child.type != "identifier" or has_error([child]):
				is_candidate = False
				break
			words.append(child)
		if not is_candidate:
			# 名前以外を含むエラーの内側の探索
			pending.extend((child, node) for child in reversed(children))
			continue
		if not words and function is None:
			continue
		siblings: list[Node] = [child for child in parent.children if not is_comment(child.type)]
		index: int = next(idx for idx, child in enumerate(siblings) if child is node)
		previous: Node|None = siblings[index - 1] if index else None
		following: Node|None = siblings[index + 1] if index + 1 < len(siblings) else None
		if function is not None:
			# 関数宣言子の直後の名前を後置の修飾語とし，関数宣言子の内側も探索する
			if following is not None and following.type in ("field_identifier", "identifier") and not has_error([following]):
				found.append(following)
			pending.extend((child, node) for child in reversed(children))
			continue
		if parent.type in DECLARATION_MACRO_DECLARATORS:
			# 宣言子の内側では，関数宣言子と後置語の回復だけを扱う
			pending.extend((child, node) for child in reversed(children))
			continue
		inner: Node|None = previous
		while inner is not None and inner.type in DECLARATION_MACRO_DECLARATORS:
			inner = next(
				(
					part for part in inner.children if part.field == "declarator" or
					inner.type == "reference_declarator" and part.kind == "N" and not is_comment(part.type)
				),
				None
			)
		type_node: Node|None = next((part for part in parent.children if part.field == "type"), None)
		if inner is not None and inner.type == "function_declarator":
			found.extend(words)
		elif previous is not None and previous.type == "type_identifier" and following is not None:
			# 先頭の未知の型の直後に型の語が余る宣言だけ，先頭を前置属性として読む
			if type_node is previous:
				found.append(previous)
		elif previous is not None and following is not None:
			# 確定した型と宣言子の間に余る語も，同じ宣言の属性位置で読む
			declarator: Node|None = next((part for part in parent.children if part.field == "declarator"), None)
			if type_node is previous and declarator is following:
				found.extend(words)
	# 予約語を未知のマクロへ読み替えず，重ならない名前を原文順に並べる
	unique: dict[int, Node] = { word.start: word for word in reversed(found) if word.text and word.text not in C_FAMILY_WORDS }
	# 原文順の候補の返戻
	return [unique[start] for start in sorted(unique)]

def declaration_macro_roots(lang: str, roots: list[Node], is_physical: bool = False) -> list[Node]:
	"""前置・後置の属性と読む名前を，解析用の属性の記法で包んで読み直す
	入力側はエラーを含む宣言の未知の修飾語を可逆な属性として読み直す為，同じ読みで構造と保護領域を求める
	原文長 B・ノード数 N と解析費用 P に対して O(B+N+P)
	引数：
		lang: C 系の言語
		roots: 論理行の木（`is_physical` なら物理行の木）
		is_physical: 行連結前の原文の木か（ドキュメントの照合は物理行の位置で説明対象を求める）
	戻値：
		名前を `__attribute__((名前))` で包んだ本文の木（対象が無ければ元の木）
	"""
	# 修飾語の候補の収集
	if not has_error(roots):
		# エラーの無い入力の返戻
		return roots
	roots = declaration_boundary_roots(lang, roots, is_physical)
	words: list[Node] = declaration_macro_words(roots)
	if not words:
		# 修飾語の候補の無い入力の返戻
		return roots
	text: str = "".join(root.text for root in roots)
	pieces: list[str] = []
	position: int = 0
	for word in words:
		pieces.extend((text[position:word.start], "__attribute__((", word.text, "))"))
		position = word.end
	pieces.append(text[position:])
	# 前処理行の保護と同じ読みで，解析用の属性で包んだ本文の木の返戻
	return c_preprocessor_roots(lang, "".join(pieces), roots, is_physical)

def comparison_roots(lang: str, roots: list[Node], should_preserve_comments: bool = False) -> list[Node]:
	"""C / C++ の翻訳段階の行連結を独立した比較にも適用する
	ソース長 N と必要時の再解析費用 P に対して O(N+P)
	引数：
		lang: 対象言語
		roots: 物理ソースから得た木
		should_preserve_comments: C 系の保護本文の照合でコメントを不透明な内容に含めるか
	戻値：
		同じ入力の論理行から得た木
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
		ValueError: パーサーの位置表が不正な場合
		json.JSONDecodeError: パーサーの JSON が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に終了しない場合
	"""
	# 言語に応じた独立した解析の選択
	match lang:
		case "ruby":
			# Ruby のコメントとデータの境界を適応した木の返戻
			return ruby_comparison_roots(roots)
		case "java":
			text: str = "".join(root.text for root in roots)
			if "\\u" not in text and "\r" not in text:
				# 展開又は改行の変換を必要としない木の返戻
				return roots
			origins: list[int] = []
			logical: str = java_unicode_source(text, origins)
			if "\r" in logical:
				positions: list[int] = [
					idx for idx, char in enumerate(logical) if char != "\r" or idx + 1 == len(logical) or logical[idx + 1] != "\n"
				]
				logical = "".join("\n" if logical[idx] == "\r" else logical[idx] for idx in positions)
				origins = [*(origins[idx] for idx in positions), len(text)]
			if logical == text:
				# 翻訳段階で境界と本文が変わらない入力の返戻
				return roots
			# 引用内の NUL は同じ値の８進エスケープで渡し，パーサーの文字列終端と区別
			if "\0" in logical:
				parts: list[str] = []
				positions: list[int] = []
				for token in re.finditer(r'/\*[\s\S]*?\*/|//[^\n]*|"(?:[^"\\]|\\[\s\S])*"|\'(?:[^\'\\]|\\[\s\S])*\'|[^/"\']+|.', logical):
					for idx in range(token.start(), token.end()):
						value: str = "\\000" if logical[idx] == "\0" and token[0].startswith(("\"", "\'")) else logical[idx]
						parts.append(value)
						positions.extend([origins[idx]] * len(value))
				logical = "".join(parts)
				origins = [*positions, len(text)]
			result: list[Node] = parse_dump(dump_ast(logical, "java"), logical)
			pending: list[Node] = list(result)
			while pending:
				node: Node = pending.pop()
				if is_comment(node.type) and node.text.startswith("/**") and not node.text.startswith("/***"):
					raw: str = "/**" + text[origins[node.start + 3]:origins[node.end - 2]] + "*/"
					# 物理行の装飾を先に読み，エスケープが作るコード内の改行と区別する
					node.comment_text: str|None = java_document_body(raw)
				pending.extend(node.children)
			# Java の字句解析に先行する変換を適用した木の返戻
			return result
		case "css" | "scss":
			# CSS の文字列と URL の境界を適応した木の返戻
			return css_comparison_roots(lang, roots)
	if lang not in ("c", "cpp", "h"):
		# 翻訳段階の異なる言語の返戻
		return roots
	text: str = "".join(root.text for root in roots)
	# コメントの本文の NUL はパーサーが入力の終わりと読む為，コメントを読む翻訳段階を通す（整形仕様 5.2）
	if (
		"\\" not in text and "\r" not in text and "\0" not in text and "#" not in text and "%:" not in text and
		(lang != "c" or "??" not in text)
	):
		# 行連結も物理改行の変更も無い木の返戻
		return c_binding_roots(lang, declaration_macro_roots(lang, roots))
	logical: str = cpp_directive_source(
		cpp_comment_source(
			c_trigraph_source(text) if lang == "c" else text,
			should_preserve_comments=should_preserve_comments,
			can_splice_after_spaces=lang in ("cpp", "h")
		)
	)
	# 空のディレクティブは処理を持たない
	# 文字列中の # は対象にしない
	mask: str = "".join(
		re.sub(r"[^\r\n]", " " if token.kind == "comment" else "x", token.text) if
		token.kind in ("comment", "literal") else
		token.text for token in cpp_phase_tokens(logical)
	)
	chars: list[str] = list(logical)
	for match in re.finditer(r"(?m)^[ \t]*#[ \t]*(?=\r?$)", mask):
		chars[mask.index("#", match.start(), match.end())] = " "
	logical = "".join(chars)
	# 翻訳済の本文をパーサー用に保護し，行継続を再適用せず１度読む木の返戻
	return c_binding_roots(lang, declaration_macro_roots(lang, c_preprocessor_roots(lang, logical, roots)))

def has_ruby_binding_before(ancestors: Ancestors, node: Node, name: str) -> bool:
	"""有効範囲と初出位置を１度記録し，対象より前の導入を照会する
	初回は木のノード数 N・正規表現長 B に対して O(N+B)，照会はブロックの深さ D に対して O(D)
	引数：
		ancestors: 対象の祖先
		node: 原文上の対象
		name: 照会する名前
	戻値：
		対象の有効範囲で先行する導入が在れば真
	"""
	# Ruby の束縛の取得
	facts: TreeFacts = ancestors.get_facts()
	facts.prepare_ruby_scopes(ancestors, node)
	scope: Node|None = facts.ruby_scopes[node]
	while scope is not None:
		facts.ruby_work += 1
		if facts.ruby_bindings[scope].get(name, node.start) < node.start:
			# 初出位置を確認した導入の返戻
			return True
		scope = facts.ruby_parents[scope]
	# 対象より前の導入が無い結果の返戻
	return False

def is_ruby_modifier_equivalent(ancestors: Ancestors, node: Node) -> bool:
	"""後置への移動で条件内の名前の解釈が変わらない単一文を確認する
	共有表の初回構築は O(N+B)，照会は条件名数 R・導入数 I・本体内の導入数 K・ブロックの深さ D に対し O(R log(I+1)+K+RD)
	引数：
		ancestors: 外側の有効範囲
		node: 前置の条件又は反復
	戻値：
		導入順と反復の開始を保持する場合は真
	"""
	# 修飾子形式の保存条件の照合
	condition: Node|None = next((child for child in node.children if child.field == "condition"), None)
	body: Node|None = next((child for child in node.children if child.field in ("body", "consequence")), None)
	if condition is None or body is None:
		# 条件又は本体の対応が無い結果の返戻
		return False
	facts: TreeFacts = ancestors.get_facts()
	facts.prepare_ruby_modifiers()
	if (
		condition in facts.ruby_modifier_begins or condition in facts.ruby_modifier_assignments or
		body.type not in RUBY_MODIFIER_SCOPES and body in facts.ruby_modifier_local_begins
	):
		# 評価順又は条件の導入順を変える候補の偽の返戻
		return False
	begin, end, _, _ = facts.ruby_modifier_ranges[body]
	_, _, first, last = facts.ruby_modifier_ranges[condition]
	# 条件の名前だけを調べ，本体の子孫を再走査しない
	for name in set(facts.ruby_modifier_references[first:last]):
		introductions: list[tuple[int, int]] = facts.ruby_modifier_introductions.get(name, [])
		at: int = bisect_left(introductions, (begin, -1))
		# 本体の中のネストした有効範囲に閉じた導入は条件名の読みを変えない
		while at < len(introductions) and introductions[at][0] < end and introductions[at][1] >= begin:
			at += 1
		if at < len(introductions) and introductions[at][0] < end and not has_ruby_binding_before(ancestors, node, name):
			# 本体での先行導入に依り条件名の読みが変わる場合の偽の返戻
			return False
	# 条件名と本体の導入の順を保持する結果の返戻
	return True

def is_html_void_element(ancestors: Ancestors, node: Node) -> bool:
	"""HTML の名前空間の空要素かを確認する
	開タグの子数 C とタグ名の長さ B に対して O(C+B)
	引数：
		ancestors: 名前空間の境界を共有する祖先の文脈
		node: 開タグ又は其れを持つ要素
	戻値：
		HTML の空要素なら真，外来内容なら偽
	"""
	# 名前空間とタグ名の照合
	start: Node = node.children[0] if node.type == "element" and node.children else node
	tag: str = next((child.text.lower() for child in start.children if child.type == "tag_name"), "")
	# 公式の空要素を，SVG，MathML の同名のタグと区別した結果の返戻
	return (
		ancestors.html_root is not None and html_namespaces(ancestors.html_root).get(node, "html") in ("html", "math_text") and
		tag in ("area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "param", "source", "track", "wbr")
	)

def loop_form(lang: str, ancestors: Ancestors, source: Node, node: NormNode) -> NormNode:
	"""副作用の無い定数真の条件だけを，初期化・更新の無い反復へ揃える
	見出の子数 N に対して O(N)
	引数：
		lang: 対象言語
		ancestors: 原文の所属
		source: 正規化前のノード
		node: 正規化した反復又は其の他のノード
	戻値：
		本体・脱出先・`else` 節を保持した反復
	"""
	# 反復の種類と本体の照合
	kind: str
	text: str|None
	children: tuple[NormNode, ...]
	kind, text, children = node
	if lang in ("c", "cpp", "h") and kind in ("for_statement", "while_statement") and active_macros(
		ancestors,
		source,
		{ child.text for child in source.children if child.kind != "N" and child.text.isidentifier() },
		lang
	):
		# マクロで置換する見出を反復と確定出来ない場合のノードの返戻
		return node
	if lang == "rust" and kind in ("loop_expression", "while_expression"):
		# `loop` は種類を保持し，`while` だけを結果型と脱出の事実に従って対応付ける
		if kind == "loop_expression":
			# 発散型と値付の脱出を保つ専用の反復の返戻
			return node
		facts: TreeFacts = ancestors.get_facts()
		if (
			len(ancestors) < 2 or ancestors[-1].type != "expression_statement" or ancestors[-2].type != "block" or
			source in facts.loop_barriers or source in facts.rust_uncertain or not (
				ancestors[-1] in facts.rust_discarded or
				len(ancestors) > 2 and ancestors[-2].field == "body" and ancestors[-3] in facts.rust_unit_functions
			)
		):
			# 型又は脱出値の同一性を確認出来ない反復の返戻
			return node
		prefix: tuple[NormNode, ...] = children[:2] if children and children[0][0] == "label" else ()
		if (
			len(body := children[len(prefix):]) > 2 and body[0][0] == "while" and
			body[1] == ("boolean_literal", None, (("true", "true", ()),))
		):
			# 確認した単位型と同じラベル・本体を持つ専用の反復の返戻
			return "loop_expression", None, prefix + (("loop", "loop", ()),) + body[-1:]
		# 真の定数でない条件を保持する反復の返戻
		return node
	if lang == "ruby" and kind in ("while", "while_modifier"):
		# 後置形との照合の為，反復の種類と本体を保持する
		# 種類と本体を保持した反復の返戻
		return kind, text, children
	if kind in ("for_statement", "for_expression") and len(children) > 1:
		header: tuple[NormNode, ...] = children[1][2] if children[1][0] == "for_clause" else children[1:4]
		if (
			len(header) == 3 and header[0] == ("initializer", None, ()) and header[2] == ("update", None, ()) and
			(header[1] == ("condition", None, ()) or header[1] == ("condition", None, (("true", "true", ()),)))
		):
			# 初期化・更新が無く，空又は真偽値の真である前判定の条件だけを除いた反復の返戻
			return "infinite_loop", None, children[2:] if children[1][0] == "for_clause" else children[4:]
	if kind in ("while", "while_statement", "while_expression") and len(children) > 1:
		condition: NormNode = children[1]
		while condition[0] in ("boolean_literal", "condition_clause") and len(condition[2]) == 1:
			condition = condition[2][0]
		if condition[0] in ("boolean", "true") and condition[1] in ("True", "true"):
			# 定数の真偽だけを省いた反復の返戻
			return "infinite_loop", None, tuple(child for child in children[2:] if child[0] != ":")
	if (
		lang == "go" and kind == "for_statement" and len(children) == 3 and children[1] in
		(("true", "true", ()), ("for_clause", None, (("initializer", None, ()), ("condition", None, ()), ("update", None, ()))))
	):
		# 明示した真の条件も，専用の無条件反復と同じ本体を持つ
		# 明示した真の条件を省いた無条件反復の返戻
		return "infinite_loop", None, children[2:]
	if lang == "go" and kind == "for_statement" and len(children) == 2 and children[1][0] == "block":
		# Go の専用の無条件反復の返戻
		return "infinite_loop", None, children[1:]
	# 其の他の見出と評価を保持するノードの返戻
	return node

def boolean_initializer(lang: str, ancestors: Ancestors, node: Node) -> str:
	"""組込の真偽値の直接の初期値だけを，利用可能な真偽値リテラルへ対応付ける
	直属の宣言・初期化子列の子数 C・祖先深度 D・先行ソース長 B と前処理の履歴照会費用 M に対して O(C+D+B+M)
	引数：
		lang: C 系の言語
		ancestors: 初期化の文脈
		node: 数値のノード
	戻値：
		対応するリテラル
	"""
	# 初期値の言語と型の照合（基数・桁区切・整数の接尾辞に依らず値が０又は１の整数）
	unit: str = numeric_unit(node.text, lang)
	if not unit or not ancestors:
		# 真偽値の直接の初期化でない結果の返戻
		return ""
	# 初期化の値だけを外へ辿り，演算・呼出・指示先のインデックスを透過しない
	value: Node = node
	parents: Ancestors = ancestors
	lists: list[Node] = []
	while parents.node is not None:
		parent: Node = parents.node
		match parent.type:
			case "initializer_list" | "parenthesized_expression":
				if parent.type == "initializer_list":
					lists.append(parent)
			case "argument_list":
				if parents.outer is None or parents.outer.node is None or parents.outer.node.type != "init_declarator":
					# 通常の呼出の実引数の除外の返戻
					return ""
				lists.append(parent)
			case "initializer_pair" if value.field == "value":
				pass
			case _:
				break
		value = parent
		if parents.outer is None:
			# 宣言の外へ達した結果の返戻
			return ""
		parents = parents.outer
	if parents.node is None:
		# 初期化先の宣言へ達しない結果の返戻
		return ""
	parent = parents.node
	declaration: Node|None = None
	declarator: Node|None = None
	if parent.type == "init_declarator" and value.field == "value" and parents.outer is not None:
		declaration = parents.outer.node
		declarator = next((child for child in parent.children if child.field == "declarator"), None)
	elif parent.type in ("field_declaration", "optional_parameter_declaration") and value.field == "default_value":
		declaration = parent
		for child in parent.children:
			if child is value:
				break
			if child.field == "declarator":
				declarator = child
	is_array: bool = False
	while declarator is not None and declarator.type in ("array_declarator", "parenthesized_declarator"):
		is_array |= declarator.type == "array_declarator"
		declarator = next(iter(Node.get_named_children(declarator)), None)
	if (
		declaration is None or
		declarator is not None and declarator.type not in ("field_identifier", "identifier", "qualified_identifier") or
		declarator is None and parent.type != "optional_parameter_declaration" or
		is_array and parent.type == "optional_parameter_declaration" or
		not is_array and any(len(Node.get_named_children(part)) != 1 for part in lists)
	):
		# 実効型が真偽値と確定する初期化でない結果の返戻
		return ""
	type_name: str = next((child.text for child in declaration.children if child.field == "type"), "")
	if type_name not in ("_Bool", "bool"):
		# 真偽値型でない結果の返戻
		return ""
	literal: str = "true" if unit == "1" else "false"
	if lang == "c":
		prefix: str = cpp_source(ancestors[-len(ancestors)].text[:node.start]).text
		# 最新の C (C23) では `bool`，`true`，`false` は予約語で，`<stdbool.h>` は其の名前を定義しない（整形仕様 3.2）
		keywords: dict[str, str] = { "bool": "_Bool", "false": "0", "true": "1" }
		known: dict[str, str] = dict(keywords)
		depth: int = 0
		for line in prefix.splitlines():
			match: re.Match[str]|None = re.match(r"\s*#\s*(\w+)\s*(.*)", line)
			if match is None:
				continue
			command, body = match.groups()
			match command:
				case "if" | "ifdef" | "ifndef":
					depth += 1
				case "endif":
					depth = max(0, depth - 1)
				case "include" | "include_next" | "import" if body.strip() != "<stdbool.h>":
					known.clear()
				case "define" if (parts := body.split(None, 1)):
					known[parts[0]] = parts[1].strip() if not depth and len(parts) == 2 else ""
				case "undef" if (parts := body.split(None, 1)):
					known[parts[0]] = keywords.get(parts[0], "") if not depth else ""
		if known.get(literal) != unit or type_name == "bool" and known.get("bool") != "_Bool":
			# 標準の値を証明出来ない結果の返戻
			return ""
	elif active_macros(ancestors, node, { type_name, literal }, lang):
		# マクロの置換を持つ対象の見送の返戻
		return ""
	# 値・直接の宣言型・リテラルの可用性が一致した結果の返戻
	return literal

def jsx_text_value(text: str) -> str:
	"""JSX の本文の行境界と文字参照を，表示される文字列へ対応付ける
	本文長 N に対して O(N)
	引数：
		text: 式又は要素の境界で区切った本文
	戻値：
		行端の ASCII 空白だけを除いた本文
	"""
	# JSX 本文の行境界の正規化
	lines: list[str] = re.split(r"\r\n|[\r\n]", text)
	parts: list[str] = []
	line: str
	for idx, line in enumerate(lines):
		if idx:
			line = line.lstrip(" \t")
		if idx + 1 < len(lines):
			line = line.rstrip(" \t")
		if line:
			parts.append(line)
	# 文字参照の空白を行端のインデントへ読み替えない値の返戻
	return unescape(" ".join(parts))

def quoted_value(lang: str, node: Node) -> str|None:
	"""通常の引用文字列を，区切とエスケープから値へデコードする
	補間・正規表現・未知のエスケープは此の経路で解釈しない
	本文長 N に対して O(N)
	引数：
		lang: 対象言語
		node: 文字列候補のノード
	戻値：
		型の区分を含む値
		完結した通常の引用文字列でない場合，又は言語が値を定めないエスケープを持つ場合は `None`
	"""
	# 引用文字列の形式の照合
	kinds: tuple[str, ...] = "encapsed_string", "interpreted_string_literal", "string", "string_literal"
	if node.type not in kinds:
		# 文字列でないノードの返戻
		return None
	text: str = node.text
	if lang == "python":
		try:
			value: object = quiet_python(ast.literal_eval, text)
		except (SyntaxError, ValueError):
			# 補間や未対応の構文の返戻
			return None
		# `bytes` と文字列を区別した値の返戻
		return repr(value) if isinstance(value, (str, bytes)) else None
	if (
		lang not in ("c", "cpp", "go", "javascript", "php", "ruby", "typescript", "tsx") or
		any(child.type in ("interpolation", "string_interpolation", "variable_name") for child in node.children) or
		lang == "php" and node.type == "encapsed_string" and any(child.type == "{" for child in node.children)
	):
		# 未登録の言語又は評価する式を持つ文字列の返戻
		return None
	prefix: str = ""
	if lang in ("c", "cpp"):
		match: re.Match[str]|None = re.match(r'(u8|u|U|L)?(".*")$', text, re.S)
		if match is None:
			# 通常の C 文字列でない場合の返戻
			return None
		prefix, text = match[1] or "", match[2]
	elif lang == "php" and text.startswith(("b'", "b\"", "B'", "B\"")):
		text = text[1:]
	if len(text) < 2 or text[0] not in "\"'" or text[-1] != text[0]:
		# 完結した引用文字列でない場合の返戻
		return None
	quote: str = text[0]
	body: str = text[1:-1]
	decoded: list[str] = []
	pos: int = 0
	while pos < len(body):
		char: str = body[pos]
		pos += 1
		if char != "\\":
			decoded.append(char)
			continue
		if pos == len(body):
			# 終端して居ないエスケープの返戻
			return None
		char = body[pos]
		pos += 1
		if lang in ("javascript", "typescript", "tsx") and char in "\n\r\u2028\u2029":
			if char == "\r" and pos < len(body) and body[pos] == "\n":
				pos += 1
			continue
		if quote == "'" and lang in ("php", "ruby"):
			decoded.append(char if char in "\\'" else "\\" + char)
		elif char in "\\\"" or char == "'" and lang != "php" or lang == "php" and char == "$" or lang == "ruby" and char == "#":
			decoded.append(char)
		elif char == "0" and lang in ("javascript", "typescript", "tsx") and not (pos < len(body) and body[pos].isdigit()):
			# 数字が続かない `\0` は NUL（ECMAScript の EscapeSequence）
			decoded.append("\0")
		elif lang in ("javascript", "typescript", "tsx") and char.isdigit():
			# 厳格モードで拒まれる８進・１０進のエスケープ（付録 B）は値へ読み替えず，綴りの儘の別の値とする
			end: int = pos
			while end < len(body) and body[end].isdigit():
				end += 1
			decoded.append("\uffff\\" + char + body[pos:end])
			pos = end
		elif lang in ("javascript", "typescript", "tsx") and char not in "bfnrtuvx\u2028\u2029":
			# 規定の文字・数字・`x`・`u`・行終端以外のエスケープは其の文字自身（ECMAScript の NonEscapeCharacter）
			decoded.append(char)
		elif char in "abefnrtv":
			if char in "ae" and lang not in ("c", "cpp", "ruby", "php") or lang == "php" and char in "ab":
				# 言語が値を定めないエスケープの返戻
				return None
			decoded.append(dict(zip("abefnrtv", "\a\b\x1b\f\n\r\t\v"))[char])
		elif char == "\n" and lang not in ("go", "php"):
			continue
		elif char == "\r" and pos < len(body) and body[pos] == "\n" and lang not in ("go", "php"):
			pos += 1
		elif (
			(char == "x" or char == "u" and lang != "php") and (width := 2 if char == "x" else 4) and
			re.fullmatch(r"[0-9a-fA-F]+", body[pos:pos + width]) and len(body[pos:pos + width]) == width
		):
			if lang in ("c", "cpp") and char == "x" and pos + width < len(body) and body[pos + width] in "0123456789abcdefABCDEF":
				# 桁を切り捨てず，未対応の長いエスケープの返戻
				return None
			codepoint: int = int(body[pos:pos + width], 16)
			if codepoint > 127 and lang in ("c", "cpp", "go", "php", "ruby"): # ASCII の範囲外
				# バイトと文字の対応を，実行時のエンコーディング無で決めない
				# 言語が値を定めないエスケープの返戻
				return None
			decoded.append(chr(codepoint))
			pos += width
		else:
			# 不明な規則を値の一致へ読み替えない結果の返戻
			return None
	# 接頭辞に依る型を保つ値の返戻
	return prefix + repr("".join(decoded))

def control_header_parts(node: Node) -> tuple[tuple[str, ...], list[list[Node]], list[Node], list[Node]]|None:
	"""繰返と Go の選択の見出を，空の位置も保持して役割毎に分ける
	文・宣言を終えるセミコロンだけを区切とする
	直下の子と其の直下の子の総数 N に対して O(N)
	引数：
		node: 制御文又は見出のノード
	戻値：
		役割・部分・見出の前・見出の後の並び，対象外の見出なら `None`
	"""
	# 反復と選択の見出の分離
	# 評価順に意味が在る為，初期化・条件・更新の順を保つ
	roles: tuple[str, ...] = "initializer", "condition", "update"
	match node.type:
		case "for_clause":
			start: int = 0
			end: int = len(node.children)
		case "for_statement":
			start = next((idx + 1 for idx, child in enumerate(node.children) if child.kind == "U" and child.text == "("), -1)
			end = next((idx for idx, child in enumerate(node.children) if child.kind == "U" and child.text == ")"), -1)
			if start < 0 or end < start:
				# ３つの位置を括弧で囲まない見出の返戻
				return None
		case "expression_switch_statement":
			start = 1
			end = next((idx for idx, child in enumerate(node.children) if child.kind == "U" and child.text == "{"), -1)
			if end < start:
				# 選択本体の境界を持たない形の返戻
				return None
			# 選択対象の省略も役割として保持し，初期化へ移した式と区別する
			roles = "initializer", "selector"
		case _:
			# 同期する見出以外の返戻
			return None
	parts: list[list[Node]] = [[]]
	for child in node.children[start:end]:
		if child.kind == "U" and child.text == ";":
			parts.append([])
		else:
			parts[-1].append(child)
			if child.kind == "N" and any(part.kind == "U" and part.text == ";" for part in child.children):
				parts.append([])
	if node.type == "expression_switch_statement" and len(parts) == 1:
		parts.insert(0, [])
	if len(parts) != len(roles):
		# 所定の位置の数と一致しない見出の返戻
		return None
	# 空の位置を含む，意味を持つ境界を保持した見出の返戻
	return roles, parts, node.children[:start], node.children[end:]

def numeric_spelling(text: str) -> str:
	"""値・接尾辞・基数を保持し，小数点に隣接する省略済の０だけを補う
	テキスト長 N に対して O(N)
	引数：
		text: 数値トークンの綴り
	戻値：
		字形と小数点の０を揃えた綴り
	"""
	# 数値の綴りの正規化
	value: str = text.lower().replace("_", "")
	value = re.sub(r"^([+-]?(?:0x)?)\.", r"\g<1>0.", value)
	pattern: str = r"\.(?=(?:p[+-]?[0-9]+)?[dfl]*$)" if "0x" in value else r"\.(?=(?:e[+-]?[0-9]+)?[flmd]*$)"
	# 値と型の識別を残した綴りの返戻
	return re.sub(pattern, ".0", value)

# 接尾辞と値域から選ぶ整数のリテラルの型の候補（接尾辞，非負の上限，単項の負の演算子の直後の絶対値の上限，型）
NUMERIC_INT_TYPES: dict[str, tuple[tuple[str, int, int, str], ...]] = {
	"csharp": (
		("", 2 ** 31 - 1, 2 ** 31, "int"),
		("", 2 ** 32 - 1, 2 ** 32 - 1, "uint"),
		("", 2 ** 63 - 1, 2 ** 63, "long"),
		("", 2 ** 64 - 1, 2 ** 64 - 1, "ulong"),
		("L", 2 ** 63 - 1, 2 ** 63, "long"),
		("L", 2 ** 64 - 1, 2 ** 64 - 1, "ulong"),
		("U", 2 ** 32 - 1, 2 ** 32 - 1, "uint"),
		("U", 2 ** 64 - 1, 2 ** 64 - 1, "ulong"),
		("UL", 2 ** 64 - 1, 2 ** 64 - 1, "ulong")
	)
}

# 単項の負の演算子の直後で整数の型の上限が変わる綴りの基数（C# の言語仕様の特例は１０進のリテラルだけ）
NUMERIC_NEGATED_BASE: dict[str, int] = { "csharp": 10 }
# 成分を浮動小数で持つ虚数の接尾辞
NUMERIC_IMAGINARY: dict[str, str] = { "python": "J" }

def numeric_unit(text: str, lang: str) -> str:
	"""数値の綴りが値０又は１の整数を表すかを，基数・桁区切・整数の接尾辞に依らず読む
	テキスト長 N に対して O(N)
	引数：
		text: 数値トークンの綴り
		lang: 言語キー
	戻値：
		値が０なら "0"，１なら "1"，其の他（符号付・整数以外・読めない綴り）は空
	"""
	# 整数の読取
	reading: tuple[int, str, str]|None = numeric_integer(text, lang)
	# 値０又は１の整数の返戻
	return reading[2] if reading and reading[2] in ("0", "1") else ""

def numeric_integer(text: str, lang: str) -> tuple[int, str, str]|None:
	"""符号の無い整数のリテラルの綴りを，基数・大文字の接尾辞・値の桁へ落とす
	テキスト長 N に対して O(N)
	引数：
		text: 数値トークンの綴り
		lang: 言語キー
	戻値：
		基数，大文字の接尾辞，先行する０を除いた大文字の桁の組（整数でない綴りは `None`）
	"""
	# 桁区切を除いた本体
	body: str = text.replace("_", "").replace("'", "")
	base: int = 10
	prefix: re.Match[str]|None = re.match(r"0([xXbBoO]|[dD](?=[0-9]))", body)
	if prefix and not (prefix.group(1) in "dD" and lang != "ruby"):
		base = { "x": 16, "b": 2, "o": 8, "d": 10 }[prefix.group(1).lower()]
		body = body[2:]
	parts: re.Match[str]|None = re.fullmatch(
		r"([0-9a-fA-F]+)((?:[g-oq-zG-OQ-Z][a-zA-Z]*)?)" if base == 16 else r"([0-9]+)((?:[a-df-zA-DF-Z][a-zA-Z]*)?)",
		body
	)
	if (
		not parts or any(int(digit, 16) >= base for digit in parts.group(1)) or parts.group(2).upper() == NUMERIC_IMAGINARY.get(lang)
	):
		# 整数でない綴りの返戻
		return None
	# 基数・接尾辞・値の組の返戻
	return base, parts.group(2).upper(), parts.group(1).lstrip("0").upper() or "0"

def csharp_generic_expression_parts(node: Node) -> list[Node]|None:
	"""C# の型として読まれた名前の内，型引数付の名前又は `::` の限定を含み式の文法にも適う物の部品を並べる
	C# 言語仕様 12.8.4 の型引数付の単純名と，14.8.1 の `::` の限定を左端に置いた 12.8.7 のメンバーアクセスだけを受理する（`::` の限定だけの名前は式でない）
	名前のノード数 N に対して O(N)
	引数：
		node: 括弧内の型として読まれたノード
	戻値：
		名前とドットを交互に原文の順で並べた部品，対象外なら `None`
	"""
	# 名前の構成部品を，原文の順に確認する
	parts: list[Node] = []
	pending: list[Node] = [node]
	while pending:
		part: Node = pending.pop()
		if is_comment(part.type):
			continue
		if part.type == "qualified_name":
			pending.extend(reversed(part.children))
		elif part.type in (".", "identifier", "generic_name", "alias_qualified_name"):
			parts.append(part)
		else:
			# 型だけの構文を，値の名前として読まない事の返戻
			return None
	if (
		not parts or not len(parts) % 2 or any((part.type == ".") != bool(idx % 2) for idx, part in enumerate(parts)) or
		any(part.type == "alias_qualified_name" for part in parts[1:]) or parts[0].type == "alias_qualified_name" and len(parts) == 1
	):
		# 式の名前の文法を満たさない事の返戻
		return None
	# 式の名前の部品の返戻
	return parts

def csharp_expression_name(node: Node) -> NormNode|None:
	"""C# の型と式の両方の文法に適う名前を，値のメンバー参照として読む
	ジェネリック・エイリアス修飾は此の読替に含めない
	名前のノード数 N に対して O(N)
	引数：
		node: 括弧内の型として読まれたノード
	戻値：
		単独名又はドットで限定した値の参照，対象外なら `None`
	"""
	# 名前の構成トークンを，原文の順に確認する
	parts: list[NormNode] = []
	pending: list[Node] = [node]
	while pending:
		part: Node = pending.pop()
		if is_comment(part.type):
			continue
		if part.type == "qualified_name":
			pending.extend(reversed(part.children))
		elif part.type in (".", "identifier"):
			parts.append((part.type, part.text, ()))
		else:
			# 型だけの構文を，値の名前として読まない事の返戻
			return None
	# 名前とドットの交互の並びだけを受理する
	if not parts or not len(parts) % 2 or any(part[0] != ("." if idx % 2 else "identifier") for idx, part in enumerate(parts)):
		# 名前の文法を満たさない事の返戻
		return None
	value: NormNode = parts[0]
	for idx in range(1, len(parts), 2):
		value = "member_access_expression", None, (value, parts[idx], parts[idx + 1])
	# 値としての構造を保持した名前の返戻
	return value

def initial_macro(name: str) -> frozenset[MacroDefinition]:
	"""翻訳開始時の定義候補を与える（標準のアサーションは未読のインクルードで導入し得る候補とする，整形仕様 5.6, 5.7）
	引数：
		name: マクロ名
	戻値：
		初期の定義候補
		全ての名前で `None`
	"""
	# 照合結果の返戻
	return frozenset({ None })

def cpp_argument_ranges(text: str, work: list[int], can_splice_after_spaces: bool) -> dict[int, list[tuple[int, int]]]:
	"""全ての丸括弧の直接のカンマ境界を１度収集する
	ソース長 L と生文字列数 R に対して O(L+R log(L+1))，本文は複写しない
	引数：
		text: 原文
		work: 読取文字数・完成した括弧対数・観測本文長の格納先
		can_splice_after_spaces: バックスラッシュと改行の間の水平空白を行継続に含めるか（C++23 の翻訳段階２）
	戻値：
		開括弧位置毎の実引数範囲
	"""
	# 実引数の区切の収集
	ranges: dict[int, list[tuple[int, int]]] = {}
	frames: list[tuple[int, int, list[tuple[int, int]]]] = []
	work[0] += len(text)
	for token in cpp_tokens(text, can_splice_after_spaces):
		if token.kind != "punct":
			continue
		if token.text == "(":
			frames.append((token.start, token.end, []))
		elif frames and token.text in (",", ")"):
			opening, start, args = frames.pop()
			args.append((start, token.start))
			if token.text == ",":
				frames.append((opening, token.end, args))
			else:
				ranges[opening] = args
				work[1] += 1
	# 原文位置だけを持つ境界の返戻
	return ranges

def stringized_text(text: str, can_splice_after_spaces: bool) -> str:
	"""文字列化で観測するトークンと，内部の空白の有無を返す
	実引数の文字数 L に対して O(L)
	引数：
		text: 文字列化する実引数の原文
		can_splice_after_spaces: バックスラッシュと改行の間の水平空白を行継続に含めるか（C++23 の翻訳段階２）
	戻値：
		端の空白を除き，連続する空白とコメントを１空白にしたテキスト
	"""
	# 翻訳段階の行連結と文字列化時の空白の集約
	parts: list[str] = []
	has_space: bool = False
	for token in cpp_tokens(text, can_splice_after_spaces):
		if token.kind in ("comment", "space"):
			has_space = bool(parts)
			continue
		if has_space:
			parts.append(" ")
		parts.append(token.text)
		has_space = False
	# 文字列化で観測するテキストの返戻
	return "".join(parts)

def pasted_text(text: str, is_tail: bool, can_splice_after_spaces: bool) -> str:
	"""トークン連結で隣のトークンと結合する，実引数の端のトークンを返す
	実引数の文字数 L に対して O(L)
	引数：
		text: 連結する実引数の原文
		is_tail: 後ろのトークンと結合する末尾を読むか
		can_splice_after_spaces: バックスラッシュと改行の間の水平空白を行継続に含めるか（C++23 の翻訳段階２）
	戻値：
		端のトークンの綴り，実引数が空なら空文字列
	"""
	# 端のトークンの読取
	tokens: list[CppToken] = [
		token for token in cpp_tokens(text, can_splice_after_spaces) if token.kind not in ("comment", "space")
	]
	if not tokens:
		# 空の実引数の返戻
		return ""
	token: CppToken = tokens[-1 if is_tail else 0]
	if is_tail and token.kind == "number":
		# 数値の英字の大小と小数点の前の `0` は，後ろに接尾辞を連結しても値を変えない
		# 綴りの差を揃えた数値の返戻
		return re.sub(r"^\.", "0.", token.text.upper())
	# 連結する綴りの返戻
	return token.text

# マクロの定義と条件枝の状態
MacroDefinition: TypeAlias = tuple[tuple[str, ...], str] | None
MacroState: TypeAlias = dict[str, frozenset[MacroDefinition]]

def observed_macro_slots(
	macros: MacroState,
	name: str,
	count: int,
	cache: MacroCache|None = None,
	dependencies: set[str]|None = None,
	forwardings: list[tuple[str, list[set[int]]]]|None = None,
	pastings: set[tuple[int, bool]]|None = None
) -> set[tuple[int, ...]]:
	"""使用位置で有効な定義と転送先から，文字列化する実引数の番号を得る
	転送状態数 S・置換本体の総文字数 L・実引数数 A に対して最悪 O(S(L+A+1)(A+1) log(A+2))
	引数：
		macros: 使用位置のマクロ定義（取消は `None`）
		name: 呼出名
		count: 呼出の実引数数
		cache: 共有するトークン列と作業計数
		dependencies: 実際に照会した名前の格納先
		forwardings: 直接の転送先の格納先，指定時は下位を此処で解決しない
		pastings: トークン連結の被演算子に為る実引数の番号と，其の末尾を連結するかの組の格納先
	戻値：
		直接又は転送先で文字列化する実引数の番号列の集合
	"""
	# マクロの実引数の観測の取得
	# マクロの別名と仮引数の転送を明示した作業列で辿る
	pending: list[tuple[str, list[set[int]]]] = [(name, [{ idx } for idx in range(count)])]
	seen: set[tuple[str, tuple[tuple[int, ...], ...]]] = set()
	found: set[tuple[int, ...]] = set()
	while pending:
		callee: str
		bindings: list[set[int]]
		callee, bindings = pending.pop()
		key: tuple[str, tuple[tuple[int, ...], ...]] = callee, tuple(tuple(sorted(binding)) for binding in bindings)
		if key in seen:
			continue
		seen.add(key)
		if dependencies is not None:
			dependencies.add(callee)
		if cache is not None:
			cache.work[1] += 1
		for definition in macros.get(callee, initial_macro(callee)):
			if definition is None:
				continue
			params: tuple[str, ...]
			body: str
			params, body = definition
			tokens: tuple[str, ...] = (
				cache.get_tokens(body) if
				cache is not None else
				tuple(cpp_token_role(token.text) for token in cpp_phase_tokens(cpp_source(body).text) if token.kind not in ("comment", "space"))
			)
			if not params and len(tokens) == 1 and tokens[0].isidentifier():
				(pending if forwardings is None else forwardings).append((tokens[0], bindings))
				continue
			mapped: dict[str, set[int]] = { param: binding for param, binding in zip(params, bindings) }
			if params and params[-1] == "__VA_ARGS__":
				mapped[params[-1]] = set().union(*bindings[len(params) - 1:])
			# ネストした呼出を閉じる時にだけ，直接の実引数から親へ束縛を渡す
			frames: list[tuple[str, list[set[int]]]] = []
			for idx, piece in enumerate(tokens):
				if piece == "#" and idx + 1 < len(tokens) and (observed := mapped.get(tokens[idx + 1])):
					found.add(tuple(sorted(observed)))
				if piece == "##" and pastings is not None and idx and idx + 1 < len(tokens):
					pastings.update((slot, True) for slot in mapped.get(tokens[idx - 1], ()))
					if tokens[idx - 1] != ",":
						# `,` と結合したトークンは無く，`, ##__VA_ARGS__` は空の可変長引数の前の `,` を除くだけである（GNU の拡張）
						pastings.update((slot, False) for slot in mapped.get(tokens[idx + 1], ()))
				match piece:
					case "(":
						previous: str = tokens[idx - 1] if idx else ""
						frames.append((previous if previous.isidentifier() and previous not in mapped else "", [set()]))
					case ")" if frames:
						forward_name: str
						forwarded: list[set[int]]
						forward_name, forwarded = frames.pop()
						if forward_name:
							(pending if forwardings is None else forwardings).append((forward_name, forwarded))
						if frames:
							frames[-1][1][-1].update(set().union(*forwarded))
					case "," if frames:
						frames[-1][1].append(set())
					case _ if frames and piece in mapped:
						frames[-1][1][-1].update(mapped[piece])
	# 文字列化する実引数の番号の返戻
	return found

class MacroCache:
	"""不変の置換トークンと，参照した定義だけに依存する観測結果を共有する"""

	def get_tokens(self: MacroCache, body: str) -> tuple[str, ...]:
		"""同じ置換本文を１度だけトークン化する
		未読の本文の長さ L に対して O(L)，共有済なら辞書照会だけ
		引数：
			self: ソース毎の共有結果
			body: 置換本文
		戻値：
			変更不能な有意トークン列
		"""
		# 置換本文のトークンの取得
		if body not in self.tokens:
			logical: str = cpp_source(body, self.can_splice_after_spaces).text
			roles: tuple[str, ...] = (
				tuple(cpp_token_role(token.text) for token in cpp_phase_tokens(logical) if token.kind not in ("comment", "space"))
			)
			self.tokens[body] = roles
			self.work[0] += 1
		# 共有した置換トークンの返戻
		return self.tokens[body]

	def invalidate(self: MacroCache, name: str) -> None:
		"""変更する名前から直接の依存辺だけを辿り，使用側へ失効を伝播する
		失効する状態数 S・直接の依存辺 E に対して O(S+E+1)
		引数：
			self: ソース毎の共有結果
			name: 定義の候補が変わる名前
		"""
		# 依存するマクロの失効
		pending: list[str] = [name]
		seen: set[str] = set()
		invalid: set[tuple[str, int]] = set()
		while pending:
			dependency: str = pending.pop()
			if dependency in seen:
				continue
			seen.add(dependency)
			for key in self.users.get(dependency, ()):
				if key not in invalid:
					invalid.add(key)
					pending.append(key[0])
		for key in invalid:
			for dependency in self.dependencies.pop(key):
				users: set[tuple[str, int]] = self.users[dependency]
				users.remove(key)
				if not users:
					del self.users[dependency]
			for child in { (target, len(bindings)) for target, bindings in self.forwardings.pop(key) }:
				parents: set[tuple[str, int]] = self.parents[child]
				parents.discard(key)
				if not parents:
					del self.parents[child]
			del self.slots[key]
			del self.pastings[key]
			self.work[2] += 1
		# 終了
		return

	def lookup(self: MacroCache, macros: MacroState, name: str, count: int) -> set[tuple[int, ...]]:
		"""直接の転送辺と解決済の下位結果を共有し，循環も増えた観測だけを伝播する
		新しい転送状態 S・直接の辺 E・観測の合成費用 P に対して O(S+E+P)
		引数：
			self: ソース毎の共有結果
			macros: 使用位置の定義候補
			name: 呼出名
			count: 実引数の数
		戻値：
			文字列化する実引数の番号列の集合（呼出側は変更しない）
		"""
		# 転送先と観測の照会
		key: tuple[str, int] = name, count
		if key in self.slots:
			# 有効な下位の解決を再走査しない結果の返戻
			return self.slots[key]
		callee: str
		arity: int
		pending: list[tuple[str, int]] = [key]
		created: list[tuple[str, int]] = []
		while pending:
			current: tuple[str, int] = pending.pop()
			if current in self.slots:
				continue
			callee, arity = current
			forwardings: list[tuple[str, list[set[int]]]] = []
			dependencies: set[str] = { callee }
			self.pastings[current] = set()
			self.slots[current] = observed_macro_slots(macros, callee, arity, self, dependencies, forwardings, self.pastings[current])
			self.forwardings[current] = forwardings
			created.append(current)
			for target, bindings in forwardings:
				child: tuple[str, int] = target, len(bindings)
				dependencies.add(target)
				self.parents.setdefault(child, set()).add(current)
				pending.append(child)
			self.dependencies[current] = dependencies
			for dependency in dependencies:
				self.users.setdefault(dependency, set()).add(current)
		# 各辺の束縛を合成し，変わった下位結果だけを直接の使用側へ通知する
		queue: deque[tuple[str, int]] = deque(reversed(created))
		queued: set[tuple[str, int]] = set(created)
		while queue:
			current = queue.popleft()
			queued.remove(current)
			found: set[tuple[int, ...]] = self.slots[current]
			pastings: set[tuple[int, bool]] = self.pastings[current]
			previous: int = len(found) + len(pastings)
			for target, bindings in self.forwardings[current]:
				for slots in tuple(self.slots[target, len(bindings)]):
					if observed := set().union(*(bindings[idx] for idx in slots if idx < len(bindings))):
						found.add(tuple(sorted(observed)))
				for idx, is_tail in tuple(self.pastings[target, len(bindings)]):
					pastings.update((slot, is_tail) for slot in bindings[idx])
			if len(found) + len(pastings) != previous:
				for parent in self.parents.get(current, ()):
					if parent not in queued:
						queue.append(parent)
						queued.add(parent)
		# 使用位置で有効な観測結果の返戻
		return self.slots[key]

	def lookup_pastings(self: MacroCache, macros: MacroState, name: str, count: int) -> set[tuple[int, bool]]:
		"""文字列化と同じ転送の解決から，トークン連結の被演算子に為る実引数を得る
		新しい転送状態 S・直接の辺 E・観測の合成費用 P に対して O(S+E+P)
		引数：
			self: ソース毎の共有結果
			macros: 使用位置の定義候補
			name: 呼出名
			count: 実引数の数
		戻値：
			連結する実引数の番号と，其の末尾を連結するかの組の集合（呼出側は変更しない）
		"""
		# 転送先の解決と連結の照会
		self.lookup(macros, name, count)
		# 使用位置で有効な連結の返戻
		return self.pastings[name, count]

	def __init__(self: MacroCache, can_splice_after_spaces: bool = False) -> None:
		"""１つのソースのマクロの照会・依存・作業計数を初期化する
		引数：
			self: 初期化する共有結果
			can_splice_after_spaces: バックスラッシュと改行の間の水平空白を行継続に含めるか（C++23 の翻訳段階２）
		"""
		# マクロのキャッシュの初期化
		self.can_splice_after_spaces: bool = can_splice_after_spaces
		self.tokens: dict[str, tuple[str, ...]] = {}
		self.slots: dict[tuple[str, int], set[tuple[int, ...]]] = {}
		self.pastings: dict[tuple[str, int], set[tuple[int, bool]]] = {}
		self.dependencies: dict[tuple[str, int], set[str]] = {}
		self.forwardings: dict[tuple[str, int], list[tuple[str, list[set[int]]]]] = {}
		self.parents: dict[tuple[str, int], set[tuple[str, int]]] = {}
		self.users: dict[str, set[tuple[str, int]]] = {}
		self.work: list[int] = [0, 0, 0]
		# 終了
		return

class MacroBranch:
	"""条件枝で変更した名前だけを控え，開始時の状態と枝の結果を合流する"""

	def assign(self: MacroBranch, macros: MacroState, name: str, value: frozenset[MacroDefinition]) -> None:
		"""同じ枝の最初の変更だけを控え，使用位置の定義を置き換える
		引数：
			self: 現在の分岐の作業
			macros: 使用位置の定義
			name: 変更する名前
			value: 新しい定義候補
		"""
		# 枝内の定義の記録
		if name not in self.undo:
			self.undo[name] = macros.get(name)
			self.base.setdefault(name, macros.get(name, initial_macro(name)))
		macros[name] = value
		# 終了
		return

	def finish_arm(self: MacroBranch, macros: MacroState) -> None:
		"""変更した名前の結果だけを収集し，次の枝の開始状態を復元する
		変更した名前の数 K に対して O(K)
		引数：
			self: 現在の分岐の作業
			macros: 使用位置の定義
		"""
		# 条件枝の変更の収集
		for name, previous in self.undo.items():
			self.results.setdefault(name, set()).update(macros[name])
			self.writes[name] = self.writes.get(name, 0) + 1
			if previous is None:
				del macros[name]
			else:
				macros[name] = previous
		self.undo.clear()
		# 終了
		return

	def __init__(self: MacroBranch, count: int) -> None:
		"""暗黙の不成立の枝を含む枝数と，変更する名前の作業列を初期化する
		引数：
			self: 初期化する分岐の作業
			count: 合流する枝数
		"""
		# 条件枝の作業状態の初期化
		self.count: int = count
		self.base: MacroState = {}
		self.undo: dict[str, frozenset[MacroDefinition]|None] = {}
		self.results: dict[str, set[MacroDefinition]] = {}
		self.writes: dict[str, int] = {}
		# 終了
		return

def source_observation_signature(
	roots: list[Node],
	lang: str,
	work: list[int]|None = None,
	argument_work: list[int]|None = None,
	observed_ranges: list[tuple[int, int]]|None = None
) -> tuple[str, ...]:
	"""C / C++ の文字列化・トークン連結のマクロと標準のアサーションの観測値を収集する
	通常の式の正規化から独立して括弧と意味の在る空白を比較する
	無条件の定義・取消は置き換え，未確定の条件分岐の後では枝毎の定義候補を合流する
	原文長 L・ノード数 N・分岐費用 S・解析と解決の費用 P・観測本文長 B に対して O(L+N+S+P+B)
	引数：
		roots: 原文を持つ構文木の根
		lang: 言語キー
		work: トークン化・転送状態の照会・結果の失効の回数の格納先
		argument_work: 境界走査の文字数・括弧対数・観測本文長の格納先
		observed_ranges: 文字列化される実引数の原文範囲の格納先
	戻値：
		有効な定義に束縛された実引数の文字列化結果と，連結する端のトークン
	"""
	# 定義・取消・呼出を原文順に処理する走査
	if lang not in ("c", "cpp", "h"):
		# 観測対象の無い言語の空の列の返戻
		return ()
	text: str = "".join(root.text for root in roots)
	logical: str = text
	source_offsets: list[int]|None = None
	if "\\" in text:
		joined: CppSource = cpp_source(text, lang in ("cpp", "h"))
		logical = joined.text
		if observed_ranges is not None:
			source_offsets = joined.offsets
	prepared: str = cpp_directive_source(logical)
	# 指示の論理行の中のコメントは空白１個と同じで（翻訳段階３），指示の本文をコードとして読ませない
	masked: list[str] = list(prepared)
	is_directive: bool = False
	is_start: bool = True
	for token in cpp_phase_tokens(prepared):
		if token.kind == "space":
			if "\n" in token.text or "\r" in token.text:
				is_start, is_directive = True, False
			continue
		if is_start and cpp_token_role(token.text) == "#":
			is_directive = True
		if is_directive and token.kind == "comment":
			masked[token.start:token.end] = re.sub(r"[^\r\n]", " ", token.text)
		if token.kind != "comment":
			is_start = False
	prepared = "".join(masked)
	if prepared != text or any(root.source is None for root in roots):
		roots = parse_spans(prepared, str(dump_ast(prepared, "cpp" if lang == "h" else lang)))
		# マスク後の文字位置を保持した，元のコメント本文の参照の復元
		restored: list[Node] = list(roots)
		while restored:
			part: Node = restored.pop()
			part.source: str|None = logical
			restored.extend(part.children)
		text = logical
	ranges: dict[int, dict[int, list[tuple[int, int]]]] = {}
	argument_counts: list[int] = [0, 0, 0]
	macros: MacroState = {}
	found: list[str] = []
	cache: MacroCache = MacroCache(lang in ("cpp", "h"))
	# 枝の控えは変更した名前だけを持ち，状態の全列を複写しない
	frames: list[MacroBranch] = []
	pending: list[Node|tuple[str, MacroBranch]] = list(reversed(roots))
	while pending:
		node: Node|tuple[str, MacroBranch] = pending.pop()
		if isinstance(node, tuple):
			action: str
			frame: MacroBranch
			action, frame = node
			if action == "arm":
				for name, previous in frame.undo.items():
					if macros[name] != (initial_macro(name) if previous is None else previous):
						cache.invalidate(name)
				frame.finish_arm(macros)
			else:
				frames.pop()
				for name, definitions in frame.results.items():
					if frame.writes[name] < frame.count:
						definitions.update(frame.base[name])
					value: frozenset[MacroDefinition] = frozenset(definitions)
					if macros.get(name, initial_macro(name)) != value:
						cache.invalidate(name)
					if frames:
						frames[-1].assign(macros, name, value)
					else:
						macros[name] = value
			continue
		if node.type in ("preproc_if", "preproc_ifdef"):
			arms: list[list[Node]] = []
			arm: Node|None = node
			has_else: bool = False
			while arm is not None:
				body: list[Node] = []
				next_arm: Node|None = None
				has_else = arm.type == "preproc_else"
				for child in arm.children:
					if child.type in ("preproc_elif", "preproc_elifdef", "preproc_else"):
						next_arm = child
					else:
						body.append(child)
				arms.append(body)
				arm = next_arm
			# 原文順に枝を観測し，暗黙の不成立の枝では開始時の状態を保つ
			frame = MacroBranch(len(arms) + (not has_else))
			frames.append(frame)
			pending.append(("merge", frame))
			for body in reversed(arms):
				pending.append(("arm", frame))
				pending.extend(reversed(body))
			continue
		named: list[Node] = Node.get_named_children(node)
		if node.type in ("preproc_def", "preproc_function_def") and named:
			params: list[str] = []
			body: str = ""
			for child in named[1:]:
				if child.type == "preproc_params":
					params = [cpp_source(param.text, lang in ("cpp", "h")).text for param in Node.get_named_children(child)]
					if any(token.text == "..." for token in child.children):
						params.append("__VA_ARGS__")
				elif child.type == "preproc_arg":
					body = child.text
			name: str = cpp_source(named[0].text, lang in ("cpp", "h")).text
			value = frozenset({ (tuple(params), body) })
			if macros.get(name, initial_macro(name)) != value:
				cache.invalidate(name)
			if frames:
				frames[-1].assign(macros, name, value)
			else:
				macros[name] = value
			continue
		if node.type == "preproc_include":
			# 未読のインクルードは標準ヘッダーの文字列化するアサーションを導入し得る為，其の候補を加える（整形仕様 5.6，5.7）
			value = macros.get("assert", initial_macro("assert")) | { (("value",), "#value") }
			if macros.get("assert", initial_macro("assert")) != value:
				cache.invalidate("assert")
			if frames:
				frames[-1].assign(macros, "assert", value)
			else:
				macros["assert"] = value
			continue
		if node.type == "preproc_call":
			if (
				len(words := [token.text for token in cpp_tokens(node.text, lang in ("cpp", "h")) if token.kind == "identifier"]) > 1 and
				words[0] == "undef"
			):
				if macros.get(words[1], initial_macro(words[1])) != frozenset({ None }):
					cache.invalidate(words[1])
				if frames:
					frames[-1].assign(macros, words[1], frozenset({ None }))
				else:
					macros[words[1]] = frozenset({ None })
			continue
		if node.type == "call_expression" and len(named) == 2 and named[0].type == "identifier" and named[1].type == "argument_list":
			name = cpp_source(named[0].text, lang in ("cpp", "h")).text
			if any(definition is not None for definition in macros.get(name, initial_macro(name))):
				source: str = named[1].source if named[1].source is not None else text
				if id(source) not in ranges:
					ranges[id(source)] = cpp_argument_ranges(source, argument_counts, lang in ("cpp", "h"))
				args: list[tuple[int, int]] = ranges[id(source)].get(named[1].start, [])
				for slots in sorted(cache.lookup(macros, name, len(args))):
					if observed_ranges is not None:
						for idx in slots:
							begin: int
							end: int
							begin, end = args[idx]
							observed_ranges.append((begin, end) if source_offsets is None else (source_offsets[begin], source_offsets[end]))
					argument_counts[2] += sum(args[idx][1] - args[idx][0] for idx in slots)
					found.append(stringized_text(",".join(source[args[idx][0]:args[idx][1]] for idx in slots), lang in ("cpp", "h")))
				for idx, is_tail in sorted(cache.lookup_pastings(macros, name, len(args))):
					argument_counts[2] += args[idx][1] - args[idx][0]
					found.append(pasted_text(source[args[idx][0]:args[idx][1]], is_tail, lang in ("cpp", "h")))
		pending.extend(reversed(node.children))
	if work is not None:
		work.extend(cache.work)
	if argument_work is not None:
		argument_work.extend(argument_counts)
	# 原文順の観測値の返戻
	return tuple(found)

def pre_text_signature(node: Node) -> tuple[str, ...]:
	"""保持要素のタグ間の原文を，パーサーが省いた空白も含めて収集する
	部分木のノード数 N と本文長 B に対して O(N+B)
	引数：
		node: `pre` 要素
	戻値：
		タグの境界毎のテキスト
	"""
	# タグ間のテキストの収集
	pieces: list[str] = []
	text: list[str] = []
	position: int = node.start
	pending: list[Node] = list(reversed(node.children))
	while pending:
		if (part := pending.pop()).type in ("comment", "end_tag", "self_closing_tag", "start_tag"):
			text.append(node.source[position:part.start])
			position = part.end
			if part.type != "comment":
				pieces.append("".join(text))
				text.clear()
		else:
			pending.extend(reversed(part.children))
	text.append(node.source[position:node.end])
	pieces.append("".join(text))
	# 表示位置毎の逐語テキストの返戻
	return tuple(pieces)

def token_gaps(
	nodes: list[Node],
	is_rust: bool = False,
	is_css: bool = False,
	source: str|None = None
) -> tuple[tuple[bool, bool], ...]:
	"""コメント本文を固定せず，直属のトークン間の区切の有無を比較する
	トークン数 N と間隙の総文字数 B に対して O(N+B)
	引数：
		nodes: 同じ原文を共有するトークンの列
		is_rust: 記号同士の密着だけを比較するか
		is_css: 空白の有無を比べず，コメントの位置だけを比べるか（CSS のカスタムプロパティーの値）
		source: 値のノードの本文をデコードした場合に位置を共有する原文
	戻値：
		連続する非コメントのトークン間の，空白とコメントの所属
		Rust は隣接する記号同士の密着だけを比較し，CSS はコメントの所属だけを比較し，其れ以外は有無を返す
	送出例外：
		RuntimeError: トークンの位置又は原文の所属を確定出来ない場合
	"""
	# トークン間の区切の収集
	found: list[tuple[bool, bool]] = []
	previous: Node|None = None
	previous_token: Node|None = None
	has_space: bool = False
	has_comment: bool = False
	has_token: bool = False
	for node in nodes:
		if node.start < 0:
			raise RuntimeError("token gaps require AST source positions")
		if previous is not None:
			owner: str|None = source if source is not None else node.source
			if owner is None or source is None and node.source is not previous.source or node.start > len(owner):
				raise RuntimeError("token gaps have different source owners")
			has_space |= bool(owner[previous.end:node.start])
		if is_comment(node.type):
			has_comment = True
		else:
			if has_token:
				if is_rust and previous_token is not None:
					# 区切・リテラル・名前との空白は意味を持つ密着に含めず，コメントは記号同士を区切る
					punctuation: str = "!#$%&'*+,-./:;<=>?@^|~"
					is_pair: bool = (
						previous_token.kind == node.kind == "U" and bool(previous_token.text) and bool(node.text) and
						all(char in punctuation for char in previous_token.text + node.text)
					)
					found.append((is_pair and not (has_space or has_comment), False))
				else:
					found.append((has_space and not is_css, has_comment))
			previous_token = node
			has_space, has_comment = False, False
			has_token = True
		previous = node
	# コメント本文と分離したトークン間隙の返戻
	return tuple(found)

@lru_cache(maxsize=256)
def html_css_declarations(text: str, is_stylesheet: bool) -> tuple[tuple[str, str, bool], ...]|None:
	"""CSS の構文から，宣言の名前・値・優先の指定を出現順に読む
	本文長 B・ノード数 N と解析費用 P に対して O(B+N+P)
	引数：
		text: スタイルシート又は属性の宣言
		is_stylesheet: 規則と外部の読込も読むか
	戻値：
		小文字へ揃えた名前と値，`!important` の有無の組の列
		構文エラーが在る又は外部の規則を読む場合は `None`
	送出例外：
		RuntimeError: CSS の解析に失敗した場合
		OSError: パーサーを起動出来ない場合
		ValueError: 構文木の位置が不正な場合
		subprocess.TimeoutExpired: パーサーが期限内に終了しない場合
	"""
	# 宣言の見出と値を，コメント・文字列の内部から分けた読取
	source: str = text if is_stylesheet else "alpha{" + text + "}"
	roots: list[Node] = parse_dump(dump_ast(source, "css"), source)
	if has_error(roots):
		# 確定出来ない指定の返戻
		return None
	found: list[tuple[str, str, bool]] = []
	pending: list[Node] = list(reversed(roots))
	while pending:
		node: Node = pending.pop()
		if is_stylesheet and node.type in ("import_statement", "postcss_statement") and any(
			child.type in ("@import", "at_keyword") and css_identifier(child.text.lstrip("@")).lower() == "import" for child in
			node.children
		):
			# 外部の表示規則を読む指定の返戻
			return None
		if node.type == "declaration":
			name: str = next((css_identifier(child.text).lower() for child in node.children if child.type == "property_name"), "")
			value: str = " ".join(
				css_identifier(child.text).lower() for child in node.children if child.type not in (":", ";", "important", "property_name") and
				not is_comment(child.type)
			)
			found.append((name, value, any(child.type == "important" for child in node.children)))
		pending.extend(reversed(node.children))
	# 出現順の宣言の返戻
	return tuple(found)

def is_html_css_preserving(text: str, is_stylesheet: bool = False) -> bool:
	"""CSS の構文から，既定の表示と空白処理を確定出来るかを読む
	本文長 B・ノード数 N と解析費用 P に対して O(B+N+P)
	引数：
		text: スタイルシート又は属性の宣言
		is_stylesheet: 規則と外部の読込も読むか
	戻値：
		空白の保持又は表示の変更を指定するか，指定が未確定なら真
	送出例外：
		RuntimeError: CSS の解析に失敗した場合
		OSError: パーサーを起動出来ない場合
		ValueError: 構文木の位置が不正な場合
		subprocess.TimeoutExpired: パーサーが期限内に終了しない場合
	"""
	# 表示の境界を変更し得る指定の確認
	declarations: tuple[tuple[str, str, bool], ...]|None = html_css_declarations(text, is_stylesheet)
	if declarations is None or any(name in ("all", "display") for name, _, _ in declarations):
		# 確定出来ない又は表示の境界を変更し得る指定の真の返戻
		return True
	is_preserving: bool = False
	has_important: bool = False
	for name, value, is_important in declarations:
		if name in ("white-space", "white-space-collapse") and value and (not has_important or is_important):
			is_preserving, has_important = value not in ("collapse", "collapse nowrap", "collapse wrap", "normal", "nowrap"), is_important
			if is_stylesheet and is_preserving:
				# セレクターの適用先を確定しない空白保持の指定の真の返戻
				return True
	# 優先順位と出現順を反映した宣言の返戻
	return is_preserving

def html_outer_display(tag: str, attributes: dict[str, str]) -> str:
	"""既定でブロックと為る要素が，前後の行内の内容に対して占める位置を読む
	属性の本文長 B と解析費用 P に対して O(B+P)
	引数：
		tag: 小文字の要素の名前
		attributes: 要素の属性
	戻値：
		流れの中のブロックは `block`，表示されない又は流れの外に置く要素は `detached`
		属性からは確定出来ない場合は空文字列
	送出例外：
		RuntimeError: CSS の解析に失敗した場合
		OSError: パーサーを起動出来ない場合
		ValueError: 構文木の位置が不正な場合
		subprocess.TimeoutExpired: パーサーが期限内に終了しない場合
	"""
	# 表示と位置の指定の確認
	declarations: tuple[tuple[str, str, bool], ...]|None = html_css_declarations(attributes.get("style", ""), False)
	if declarations is None or attributes.get("hidden", "").lower() == "until-found":
		# 確定出来ない表示の返戻
		return ""
	places: dict[str, tuple[str, bool]] = {}
	for name, value, is_important in declarations:
		if is_important or not places.get(name, ("", False))[1]:
			places[name] = value, is_important
	defaults: frozenset[str] = frozenset(("initial", "revert", "revert-layer", "unset"))
	position: str = places.get("position", ("static", False))[0]
	side: str = places.get("float", ("none", False))[0]
	if "all" in places or "display" in places:
		# 指定で変わる表示の返戻
		return ""
	if (
		tag == "dialog" or "hidden" in attributes or "popover" in attributes or position in ("absolute", "fixed") or
		side in ("inline-end", "inline-start", "left", "right")
	):
		# `dialog` と `popover` は，閉じて居れば表示されず，開いて居れば流れの外に在る
		# 前後の内容を区切らない要素の返戻
		return "detached"
	# 流れの中に残る事を確定出来る場合だけのブロックの返戻
	return "block" if position in defaults | { "relative", "static", "sticky" } and side in defaults | { "none" } else ""

def html_whitespace_signature(roots: list[Node]) -> tuple[tuple[str, str], ...]:
	"""本文と表示される境界の空白を，配置用の空白から分けて観測する
	ノード数 N と本文長 B に対して O(N+B)
	引数：
		roots: 原文を持つ HTML の木
	戻値：
		本文・保持領域と行内の子の間の空白の観測
	送出例外：
		RuntimeError: 独立した HTML の再解析に失敗した場合
		OSError: パーサーを起動出来ない場合
		ValueError: 構文木の位置が不正な場合
		subprocess.TimeoutExpired: パーサーが期限内に終了しない場合
	"""
	# 既定のブロック表示と，内容を描画しない要素の独立した分類
	blocks: frozenset[str] = frozenset(
		(
			"address",
			"article",
			"aside",
			"blockquote",
			"body",
			"caption",
			"center",
			"dd",
			"details",
			"dialog",
			"dir",
			"div",
			"dl",
			"dt",
			"fieldset",
			"figcaption",
			"figure",
			"footer",
			"form",
			"h1",
			"h2",
			"h3",
			"h4",
			"h5",
			"h6",
			"head",
			"header",
			"hgroup",
			"hr",
			"html",
			"legend",
			"li",
			"listing",
			"main",
			"menu",
			"nav",
			"ol",
			"p",
			"plaintext",
			"pre",
			"search",
			"section",
			"summary",
			"table",
			"tbody",
			"td",
			"tfoot",
			"th",
			"thead",
			"tr",
			"ul",
			"xmp"
		)
	)
	invisible: frozenset[str] = frozenset(("base", "link", "meta", "script", "style", "template", "title"))
	tags: dict[Node, str] = {}
	attributes: dict[Node, dict[str, str]] = {}
	displays: dict[Node, str] = {}
	is_external: bool = False
	void_nodes: set[Node] = set()
	pending: list[tuple[Node, Ancestors]] = [(root, Ancestors()) for root in reversed(roots)]
	while pending:
		node, ancestors = pending.pop()
		if node.type in ("element", "script_element", "style_element", "self_closing_tag"):
			start: Node = node if node.type == "self_closing_tag" else node.children[0] if node.children else node
			tags[node] = next((child.text.lower() for child in start.children if child.type == "tag_name"), "")
			if is_html_void_element(ancestors, node):
				void_nodes.add(node)
			attributes[node] = {
				match[1].lower(): unescape(next((part for part in match.groups()[1:] if part is not None), "")) for match in
				ATTRIBUTE.finditer(start.text[start.text.lower().find(tags[node]) + len(tags[node]):-1])
			}
			if tags[node] in blocks:
				displays[node] = html_outer_display(tags[node], attributes[node])
			is_external |= tags[node] == "link" and "stylesheet" in attributes[node].get("rel", "").lower().split()
		if node.type.startswith("embedded:"):
			if node.type == "embedded:css":
				is_external |= is_html_css_preserving(node.text, True)
			continue
		child_ancestors: Ancestors = Ancestors(ancestors, node)
		pending.extend((child, child_ancestors) for child in reversed(node.children))
	# 既定で行内に表示し，端の空白が隣の空白と畳まれる要素
	phrases: frozenset[str] = frozenset(
		(
			"a",
			"abbr",
			"b",
			"bdi",
			"bdo",
			"big",
			"cite",
			"code",
			"data",
			"del",
			"dfn",
			"em",
			"font",
			"i",
			"ins",
			"kbd",
			"label",
			"mark",
			"nobr",
			"s",
			"samp",
			"small",
			"span",
			"strike",
			"strong",
			"sub",
			"sup",
			"time",
			"tt",
			"u",
			"var"
		)
	)
	def has_edge_space(node: Node, is_tail: bool) -> bool:
		"""行内の要素の端の空白が，要素の外の空白と１続きか判定する
		端のネストの深さ D・直下の子の数 C に対して O(DC)
		引数：
			node: 行内の内容
			is_tail: 末尾の側を読むか
		戻値：
			端に空白が在る場合は真
		"""
		# 端の子を辿る読取
		current: Node = node
		while tags.get(current, "") in phrases and not attributes[current].get("style") and current.children:
			parts: list[Node] = current.children
			edge: int = len(parts) - 1 if is_tail else 0
			if parts[edge].type != ("end_tag" if is_tail else "start_tag") or len(parts) < 2:
				break
			inner: Node = parts[edge - 1 if is_tail else edge + 1]
			if inner.end < parts[edge].start if is_tail else parts[edge].end < inner.start:
				# 要素の端に在る空白の返戻
				return True
			current = inner
		# 端の空白が無い結果の返戻
		return False
	found: list[tuple[str, str]] = []
	work: list[tuple[Node, bool, bool]] = [(root, is_external, True) for root in reversed(roots)]
	while work:
		node, inherited, is_block_tail = work.pop()
		tag: str = tags.get(node, "")
		if node in void_nodes or tag in invisible or node.type.startswith("embedded:"):
			continue
		attrs: dict[str, str] = attributes.get(node, {})
		style: str = attrs.get("style", "")
		is_preserving: bool = (
			inherited or tag in ("listing", "pre", "textarea", "xmp") or attrs.get("xml:space") == "preserve" or
			bool(style and is_html_css_preserving(style))
		)
		if node.type == "text":
			found.append(("text", re.sub(r"\r\n?", "\n", node.text)))
			continue
		if node.type not in ("document", "element"):
			work.extend((child, is_preserving, is_block_tail) for child in reversed(node.children))
			continue
		children: list[Node] = []
		pending_children: list[Node] = [
			child for child in reversed(node.children) if child.type not in ("end_tag", "self_closing_tag", "start_tag")
		]
		while pending_children:
			child: Node = pending_children.pop()
			children.append(child)
			if child in void_nodes and child.type == "element":
				pending_children.extend(part for part in reversed(child.children[1:]) if part.type != "end_tag")
		start: int = node.children[0].end if node.type == "element" and node.children else node.start
		end: int = (
			node.children[-1].start if node.type == "element" and node.children and node.children[-1].type == "end_tag" else node.end
		)
		previous: Node|None = None
		has_space: bool = False
		is_crossing: bool = False
		spacing: list[str] = []
		position: int = start
		# 行内の要素の端の空白は外の行内の内容との間に表示され得る為，内側の子がブロックでなければ有無を観測する（トークン間空白仕様 3.2）
		is_inline_element: bool = node.type == "element" and bool(tag) and tag not in blocks and not is_preserving
		# 表示されない要素と流れの外の要素は行に内容を置かず，其の前後の空白は１続きに畳まれる
		contents: list[Node] = [child for child in children if is_preserving or displays.get(child) != "detached"]
		for child in children:
			gap: str = re.sub(r"\r\n?", "\n", node.source[position:child.start])
			if is_preserving and node.type == "element":
				found.append(("gap", gap))
			has_space |= bool(gap)
			spacing.append(gap)
			position = child.children[0].end if child in void_nodes and child.children else child.end
			if not is_preserving and displays.get(child) == "detached":
				is_crossing = True
				continue
			if is_inline_element and child is contents[0] and displays.get(child) != "block":
				found.append(("edge", str(has_space)))
			if child.type in ("comment", "doctype", "xml_declaration") or tags.get(child, "") in invisible:
				continue
			if previous is not None and is_preserving and node.type == "document":
				found.append(("gap", "".join(spacing)))
			if previous is not None and displays.get(previous) != "block" and displays.get(child) != "block":
				found.append(("boundary", str(has_space or is_crossing and (has_edge_space(previous, True) or has_edge_space(child, False)))))
			previous, has_space, is_crossing = child, False, False
			spacing.clear()
		gap = re.sub(r"\r\n?", "\n", node.source[position:end])
		has_space |= bool(gap)
		if is_inline_element and children and (not contents or displays.get(contents[-1]) != "block") and not is_block_tail:
			found.append(("edge", str(has_space)))
		if is_preserving and node.type == "element":
			found.append(("gap", gap))
		elif previous is None and tag and tag not in blocks and (contents or not children):
			found.append(("empty", str(bool(gap))))
		is_child_tail: bool = tag in blocks or is_block_tail
		for child in reversed(children):
			work.append((child, is_preserving, is_child_tail))
			if (
				child.type not in ("comment", "doctype", "xml_declaration") and tags.get(child, "") not in invisible and
				displays.get(child) != "detached"
			):
				is_child_tail = displays.get(child) == "block"
	# 原文の位置に依らない観測の返戻
	return tuple(found)

# 宣言の値の加減算の読みが演算子の前後の空白で変わる文法毎の，加減算と読む前後の空白の有無の組（整形仕様 5.3.3 の符号付数と減算の区別）
# CSS Values の数式（`calc()` 等）は `+` / `-` の両側の空白を要し，其の他の形は加減算でない（CSS を埋め込む HTML も同じ）
# Sass は前に空白が在り後に無い `-` / `+` を符号（`1 -2` は並び）と読み，其の他の形を加減算と読む
SPACED_SUM_READINGS: dict[str, frozenset[tuple[bool, bool]]] = {
	"css": frozenset({ (True, True) }),
	"html": frozenset({ (True, True) }),
	"scss": frozenset({ (False, False), (False, True), (True, True) })
}

# Sass が計算 (calculation) として評価する関数の名前（Dart Sass の `visitFunctionExpression`，接頭辞付と名前空間付の呼出は計算でない）
# `min`，`max`，`round`，`abs` は実引数に依って計算と通常の関数の何方にも為る為，計算として扱わない
# 計算の中の `+` / `-` は，被演算子の間のテキストの両端が空白又は `/` なら加減算とし，演算子に接するコメントの端を空白と数える（Dart Sass の `_checkWhitespaceAroundCalculationOperator`）
SASS_CALCULATIONS: frozenset[str] = frozenset(
	{
		"acos",
		"asin",
		"atan",
		"atan2",
		"calc",
		"calc-size",
		"clamp",
		"cos",
		"exp",
		"hypot",
		"log",
		"mod",
		"pow",
		"rem",
		"sign",
		"sin",
		"sqrt",
		"tan"
	}
)

def spaced_sum_readings(lang: str, roots: list[Node]) -> list[bool]:
	"""宣言の値の中の加減算（二項演算）毎に，演算子の前後の空白の有無を文法が加減算と読むかを原文順に返す
	ノード数 N と演算子の周りの間隙の総文字数 B に対して O(N+B)
	引数：
		lang: 言語キー（`SPACED_SUM_READINGS` の物）
		roots: 原文を持つ CSS, SCSS の木，又は CSS を埋め込んだ HTML の木
	戻値：
		宣言の値の中の `+` / `-` の二項演算毎の，加減算と読むか
	"""
	readings: frozenset[tuple[bool, bool]] = SPACED_SUM_READINGS[lang]
	# 宣言の値の中の加減算の収集
	found: list[bool] = []
	pending: list[tuple[Node, bool, bool]] = [(root, False, False) for root in reversed(roots)]
	while pending:
		node, is_value, is_calculation = pending.pop()
		is_value |= node.type == "declaration"
		# Sass の計算の関数の実引数は計算で，其の中の他の関数の実引数と補間は通常の式
		if lang == "scss" and node.type == "call_expression":
			name: Node|None = next((child for child in node.children if child.type == "function_name"), None)
			is_calculation = name is not None and name.text.lower() in SASS_CALCULATIONS
		elif "interpolation" in node.type:
			is_calculation = False
		# 演算の被演算子と演算子は，子に為ったコメントを除いて数える（コメントは空白と同じく間隙の一部）
		operands: list[Node] = [child for child in node.children if not is_comment(child.type)]
		# パーサーが補った幅０の被演算子を持つ物（`- 1px` 等の符号）は加減算でない
		if (
			is_value and node.type == "binary_expression" and len(operands) == 3 and operands[1].type in ("+", "-") and
			operands[0].start < operands[0].end and operands[2].start < operands[2].end and node.source is not None
		):
			gaps: list[str] = [node.source[before.end:after.start] for before, after in zip(operands, operands[1:])]
			# 計算の中は間隙の端（空白又はコメントの `/`）の有無，其の他はコメントを除いた空白の有無で読む
			found.append(
				tuple(bool(gap) if is_calculation else bool(re.search(r"[ \t\r\n\f]", re.sub(r"/\*[\s\S]*?\*/", "", gap))) for gap in gaps) in
				readings
			)
		# 埋込は CSS の物だけを辿る
		if not node.type.startswith("embedded:") or node.type == "embedded:css":
			pending.extend((child, is_value, is_calculation) for child in reversed(node.children))
	# 原文順の加減算と読むかの返戻
	return found

def protected_observation_signature(roots: list[Node], lang: str) -> tuple[str, ...]:
	"""通常の式の正規化から独立して，表示・出力される原文の保護範囲を比較する
	ノード数 N・収集する本文の総文字数 B に対して O(N+B)
	引数：
		roots: 原文を持つ構文木の根
		lang: 言語キー
	戻値：
		原文順の保護本文
	送出例外：
		RuntimeError: CSS のカスタムプロパティーの値の範囲又はトークンの原文の所有者を確認出来ない場合
	"""
	# 逐語領域の観測の収集
	found: list[str] = []
	url_values: dict[int, tuple[int, str, str]] = {}
	url_ends: set[int] = set()
	if lang in ("css", "scss"):
		_, values = css_value_source(lang, "".join(root.text for root in roots))
		url_values = { start: value for start, value in values.items() if value[1] == "css_url" }
		url_ends = { value[0] for value in url_values.values() }
	# HTML の要素は，其の要素を読んだ名前空間（外来内容の中の同じ名前の要素は HTML の要素でない）で読む
	namespaces: dict[Node, str] = (
		{ node: found for root in roots for node, found in html_namespaces(root).items() } if lang == "html" else {}
	)
	pending: list[tuple[Node, bool]] = [(root, False) for root in reversed(roots)]
	while pending:
		node, is_pre = pending.pop()
		if (
			lang == "php" and node.type in ("protected_php_tail", "text") or lang == "ruby" and node.type == "uninterpreted" or
			lang == "html" and node.type in ("attribute_value", "comment", "doctype", "xml_declaration")
		):
			found.append(node.text)
			continue
		if lang == "html" and node.type == "element" and node.children:
			start: Node = node.children[0]
			tags: list[Node] = [child for child in start.children if child.type == "tag_name"]
			# 中身を文字として読む要素と `pre` は HTML の要素だけで，外来内容（統合点の外の `svg`，`math` の中）の同じ名前の要素の中は要素として読む
			is_html: bool = namespaces.get(node, "html") in ("html", "math_text")
			if is_html and not is_pre and tags and tags[0].text.lower() == "pre":
				found.extend(pre_text_signature(node))
			is_pre |= is_html and bool(tags and tags[0].text.lower() == "pre")
			if is_html and tags and tags[0].text.lower() in ("iframe", "noembed", "noframes", "plaintext", "textarea", "title", "xmp"):
				end: Node = node.children[-1]
				limit: int = len(node.text) - (len(end.text) if end.type == "end_tag" else 0)
				found.append(node.text[len(start.text):limit])
				pending.extend((child, is_pre) for child in reversed(start.children))
				continue
		if lang == "rust" and node.type in RUST_TOKEN_TREES:
			found.append(json.dumps(token_gaps(node.children, True)))
		if node.type.startswith("embedded:"):
			# 子は其の言語の単独の正規形が保護し，親の位置では再照合しない
			continue
		if lang == "python" and node.type == "interpolation" and any(child.type == "=" for child in node.children):
			pos: int = 0
			for child in node.children:
				pos = child.end - node.start
				if child.type == "=":
					found.append(node.text[:re.compile(r"\s*").match(node.text, pos).end()])
					break
		if lang in ("css", "scss") and (body := css_url_body(node)) is not None and node.end not in url_ends:
			# エスケープされた関数名も，木が確定した URL として保持する
			found.append(body)
		if (
			lang in ("css", "scss") and node.type == "declaration" and node.children and node.children[0].type == "property_name" and
			css_identifier(node.children[0].text).startswith("--")
		):
			colon: int = next((child.end for child in node.children if child.type == ":"), -1)
			end = node.end - node.text.endswith(";")
			if colon < 0 or node.source is None:
				raise RuntimeError("custom property requires its value range")
			value: str = node.source[colon:end]
			if not value and (space := re.match(r"[ \t\r\n\f]+(?=[;}])", node.source[end:])):
				value = space.group()
			if not value.strip():
				found.append(value)
			else:
				# 空でない値は其の他の値と同じく行分割・空白の整理の対象で，トークンの並びとコメントの位置を比べる
				leaves: list[Node] = [leaf for leaf, begin, limit in source_leaves([node]) if colon <= begin and limit <= end]
				found.append(
					json.dumps(
						(tuple(leaf.text for leaf in leaves if not is_comment(leaf.type)), token_gaps(leaves, is_css=True, source=node.source)),
						ensure_ascii=False
					)
				)
		pending.extend((child, is_pre) for child in reversed(node.children))
	# 生の木が URL を誤読しても，本文の観測を欠落させない
	# 生の木で誤読された URL の本文も保持した観測の返戻
	return (*found, *(value[2].strip(" \t\r\n\f") for value in url_values.values()))

def sexpr(norm: NormNode, replaced: dict[int, str]|None = None) -> str:
	"""正規形ノードを正準 S 式文字列へ変換する
	正規形のノード数 N と出力文字数 B に対して O(N+B)
	引数：
		norm: 正規形ノード
		replaced: 与えた時は，此の表に在る子孫の正規形ノード (`id`) を展開せず，表の文字列で表す
	戻値：
		正準 S 式
	"""
	# 子と閉記号を先行順で連結する断片の収集
	pending: list[NormNode|str] = [norm]
	parts: list[str] = []
	while pending:
		item: NormNode|str = pending.pop()
		if isinstance(item, str):
			parts.append(item)
			continue
		if replaced is not None and item is not norm and id(item) in replaced:
			parts.append(replaced[id(item)])
			continue
		node_type: str
		text: str|None
		children: tuple[NormNode, ...]
		node_type, text, children = item
		if not children:
			parts.append(f"({node_type} {text!r})")
			continue
		parts.append(f"({node_type} ")
		pending.append(")")
		for idx in range(len(children) - 1, -1, -1):
			pending.append(children[idx])
			if idx:
				pending.append(" ")
	# 全断片を連結した正準形の返戻
	return "".join(parts)

# 整形仕様 5.3 の記法（開始記号が処理系の定める名前を含む値と，区切空白を挟み得る `<` が続く TypeScript の `///`）の言語毎の開始記号（未知の `//go:名` と其の他の `///` は通常コメント）
DIRECTIVE_NOTATIONS: dict[str, re.Pattern[str]] = {
	"go": re.compile(
		r"//(go:(?:build|debug|embed|generate)(?=[ \t\r\n]|$)|(?:go:(?:linkname|noescape|noinline|norace|nosplit|uintptrescapes|wasmexport|"
		r"wasmimport)|export|extern|line)(?=[ \r\n]|$))|/\*line(?=[ \r\n])"
	),
	"c": re.compile(r"//go:build(?=[ \t\r\n]|$)"),
	"cpp": re.compile(r"//go:build(?=[ \t\r\n]|$)"),
	"h": re.compile(r"//go:build(?=[ \t\r\n]|$)"),
	"typescript": re.compile(r"///(?=[ \t\u3000]*<)"),
	"tsx": re.compile(r"///(?=[ \t\u3000]*<)")
}

# ディレクティブ記法の記録の本文の先頭へ置き，通常コメントの本文から区別する字（原文のコメントに現れない制御文字）
DIRECTIVE_MARK: str = "\0"

def directive_reading(lang: str, body: str, is_merged: bool) -> str:
	"""記号を含む原文で持つディレクティブ記法の本文を，囲みのドキュメントへ統合する時と記録の儘置く時の読みへ直す
	統合する本文は記号を含めて字を変えずに加え（整形仕様 8.4.4），コメントとして置く物は記号を論理行毎に保つ（整形仕様 8.5.2）
	本文の文字数 B に対して O(B)
	引数：
		lang: 言語キー
		body: 先頭に `DIRECTIVE_MARK` を持つ記法の原文，又は其の他の本文
		is_merged: ドキュメントへ統合する本文として読むか
	戻値：
		統合する時は記号を含む原文，記録の儘の時は標識と記号を論理行毎に付けた本文，ディレクティブ記法でなければ其の儘の本文
	"""
	if not body.startswith(DIRECTIVE_MARK):
		# ディレクティブ記法でない本文の返戻
		return body
	raw: str = body.removeprefix(DIRECTIVE_MARK)
	if is_merged:
		# 記号を含めて統合する本文の返戻
		return raw
	# 記号と論理行の読取
	pattern: re.Pattern[str] = re.compile(r"#!") if raw.startswith("#!") else DIRECTIVE_NOTATIONS[lang]
	symbol: str = pattern.match(raw)[0]
	text: str = raw[len(symbol):].lstrip(" \t") if raw.startswith("#!") else doc_body(lang, raw)
	logical: tuple[str, ...] = doc_description(text, is_document=False) or ("",)
	# 記号を付けて同じ記法と読まれる論理行だけが記号を保ち，`#!` は原文の先頭の論理行だけの記号である（整形仕様 4.2.3，8.5.2）
	count: int = 1
	while not raw.startswith("#!") and count < len(logical) and pattern.match(f"{symbol} {logical[count]}"):
		count += 1
	# 記号を保つ論理行と，其の後の通常コメントの論理行の返戻
	return "\n".join((*(f"{DIRECTIVE_MARK}{symbol} {line}" for line in logical[:count]), *logical[count:]))

def can_frame(lang: str, body: str) -> bool:
	"""本文を囲みのドキュメントの中へ其の儘入れれるか判定する
	本文の文字数 L に対して O(L)
	引数：
		lang: テストケースの言語
		body: コメントの本文
	戻値：
		囲みを途中で閉じず，本文中で開いた囲みを全て閉じるなら真
	"""
	# ネスト出来ない囲みの終端の照合
	if lang not in NESTED_BLOCK_LANGS:
		# 終端を含まない事の返戻
		return "*/" not in body
	depth: int = 1
	position: int = 0
	while position < len(body):
		if body.startswith("/*", position):
			depth += 1
			position += 2
		elif body.startswith("*/", position):
			if depth == 1:
				# 最外の囲みを途中で閉じる本文の偽の返戻
				return False
			depth -= 1
			position += 2
		else:
			position += 1
	# 本文中の囲みを全て閉じた事の返戻
	return depth == 1

def unmerged_comments(roots: list[Node], lang: str) -> set[Node]:
	"""ドキュメントへ統合しないコメントを集める（整形仕様 8.4 の記法の変更である統合をしない物）
	囲みのドキュメントだけを持つ言語で本文を囲みへ入れれない行コメントを集める（整形仕様 5.3 の記法も通常コメントと同じ経路で扱う）
	ノード数 N・コメントの文字数 L に対して O(N+L)
	引数：
		roots: 原文を持つ構文木
		lang: テストケースの言語
	戻値：
		元のアンカーに置くコメントのノード
	"""
	if lang not in DOC_NOTATION_LANGS["/**"] or lang in LINE_DOC_FORM_LANGS:
		# 同じ形式の行のドキュメントで本文を保てる言語の空の集合の返戻
		return set()
	# 囲みへ入れれない行コメントの返戻
	return {
		node for node, _, _ in source_leaves(roots) if is_comment(node.type) and not node.text.startswith("/*") and
		not can_frame(lang, node_doc_body(lang, node))
	}

def content_body_text(text: str, node_type: str) -> str:
	"""内容本文ノードのテキストを意味比較用に正規化する（言語仕様上本文に含まれない部分を除く）
	本文の文字数 L に対して O(L)
	引数：
		text: 内容本文の原文
		node_type: ノード型
	戻値：
		意味比較用の本文
	"""
	# 本文の形式の照合
	if node_type == "multiline_string_fragment":
		# Java テキストブロックの開始行の空白は本文から除く
		# tree-sitter は此の行末空白を断片の先頭（最初の改行より前）に含める為，整形での行末空白除去を意味破壊と誤検出する
		# 先頭の水平空白だけを除いた本文の返戻（最初の改行以降の実本文は厳密比較を維持し，真の本文変質は捕捉）
		return re.sub(r"^[ \t]+", "", text)
	# 其れ以外の逐語の儘の返戻
	return text

def content_signature(roots: list[Node]) -> tuple[str, ...]:
	"""文字列・ヒアドキュメントの本文等の内容の葉のテキスト列（出現順）を返す
	O(n + b)（n は木グループのノード数，b は本文の総文字数）
	引数：
		roots: 最上位ノードの一覧
	戻値：
		出現順の内容本文
	"""
	# 内容本文の葉の先行順の収集
	texts: list[str] = []
	pending: list[Node] = list(reversed(roots))
	while pending:
		node: Node = pending.pop()
		if is_comment(node.type):
			continue
		if node.children:
			pending.extend(reversed(node.children))
		elif is_content_body(node.type):
			texts.append(content_body_text(node.text, node.type))
	# 内容の葉のテキスト列の返戻
	return tuple(texts)

def cpp_token_signature(
	roots: list[Node],
	is_logical: bool = False,
	can_splice_after_spaces: bool = False
) -> tuple[tuple[str, str], ...]:
	"""C / C++ の前処理トークンを，ディレクティブの論理行も含めて比較する
	演算子の最長一致，引用の接頭辞・接尾辞及び関数形式マクロの密着を保持する
	ソース長 N に対して O(N)
	引数：
		roots: 原文を保持する木
		is_logical: 行継続を既に１度読んだ木か
		can_splice_after_spaces: バックスラッシュと改行の間の水平空白を行継続に含めるか（C++23 の翻訳段階２）
	戻値：
		コメント以外のトークンと，意味を持つ境界
	"""
	# 前処理トークンの比較記録の生成
	tokens: list[CppToken] = list(
		cpp_phase_tokens(
			cpp_comment_source("".join(root.text for root in roots), is_logical, can_splice_after_spaces=can_splice_after_spaces)
		)
	)
	result: list[tuple[str, str]] = []
	is_directive: bool = False
	is_line_start: bool = True
	# 指示の名前（未読は `None`，指示でない行は空文字列）
	directive_name: str|None = ""
	pos: int = 0
	while pos < len(tokens):
		token: CppToken = tokens[pos]
		pos += 1
		if token.kind == "comment":
			continue
		if token.kind == "space":
			if "\n" in token.text or "\r" in token.text:
				if is_directive:
					result.append(("directive_end", ""))
				is_directive = False
				is_line_start = True
			continue
		if is_directive and directive_name is None and token.kind == "identifier":
			directive_name = token.text
		if is_line_start:
			directive_name = "" if cpp_token_role(token.text) != "#" else None
		if is_line_start and cpp_token_role(token.text) == "#":
			is_directive = True
			result.append(("directive_start", ""))
		is_line_start = False
		value: str = token.text
		if token.kind == "punct":
			end: int = token.end
			while pos < len(tokens) and tokens[pos].kind == "punct" and tokens[pos].start == end:
				value += tokens[pos].text
				end = tokens[pos].end
				pos += 1
			# 長い演算子を先に採り，空白に依る分離を保持する
			for mark in re.findall(
				r"%:%:|<=>|>>=|<<=|->\*|<:|:>|<%|%>|%:|\.\.\.|##|::|\.\*|->|\+\+|--|<<|>>|<=|>=|==|!=|&&|\|\||[+*/%&|^!-]=|.",
				value
			):
				result.append(("punct", mark))
		elif token.kind == "number" and directive_name in ("elif", "if"):
			# 条件の整数定数式の数値は，値・接尾辞・基数を保つ字形の差を比較しない
			result.append((token.kind, numeric_spelling(value)))
		else:
			result.append((token.kind, value))
		if pos < len(tokens) and tokens[pos].start == token.end:
			# 取込の指示の名前とヘッダー名の密着は，ヘッダー名の読みを変えない
			is_header: bool = is_directive and directive_name in ("import", "include", "include_next") and token.text == directive_name
			if (
				token.kind == "literal" and tokens[pos].kind == "identifier" or
				token.kind == "identifier" and tokens[pos].kind == "literal" and not is_header
			):
				result.append(("literal_attachment", ""))
			if (
				is_directive and token.kind == "identifier" and tokens[pos].text == "(" and
				any(item == ("identifier", "define") for item in result[-3:])
			):
				result.append(("function_macro", ""))
	if is_directive:
		result.append(("directive_end", ""))
	# 論理行と最長一致を保持したトークン列の返戻
	return tuple(result)

def normalize_children(nodes: list[Node], lang: str, ancestors: Ancestors) -> Work:
	"""子の要求を原文の順に作り，正規形の並びを連結する
	子の数 N と結果のノード数 R に対して O(N+R)
	引数：
		nodes: 対象の子の並び
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		子の正規形の並び
	"""
	# 子の結果の収集
	result: list[NormNode] = []
	for child in nodes:
		parts: list[NormNode] = yield normalize_work(child, lang, ancestors)
		result.extend(parts)
	# 子の正規形の返戻
	return result

def record_sources(sources: dict[int, tuple[NormNode, Node|None]]|None, parts: list[NormNode], node: Node) -> list[NormNode]:
	"""正規形のノードへ，其れを作った最も深い原文のノードを記録する
	各ノードの正規化の終わりで記録し，子は親より先に記録される為，既に其の子孫で記録した物（透過したラッパーの中身等）は其の儘とし，子孫でない原文から共有される物（規則の定数等）は対応を持たない物とする
	正規形のノードの数 R に対して O(R)
	引数：
		sources: 正規形のノード (`id`) 毎の原文のノード（`None` なら記録しない）
		parts: 原文のノードの正規形
		node: 原文のノード
	戻値：
		原文のノードの正規形
	"""
	if sources is None:
		# 記録しない正規化の正規形の返戻
		return parts
	# 正規形のノード毎の記録
	for part in parts:
		entry: tuple[NormNode, Node|None]|None = sources.get(id(part))
		if entry is None:
			sources[id(part)] = part, node
		elif entry[1] is not None and not node.start <= entry[1].start <= entry[1].end <= node.end:
			sources[id(part)] = part, None
	# 記録した正規形の返戻
	return parts

def jsx_children(lang: str, ancestors: Ancestors, node: Node) -> Work:
	"""JSX の式・要素・本文を分け，子の値と個数を保持する
	直下の本文長 L と子の正規化費用 C に対して O(L+C)
	引数：
		lang: 対象言語
		ancestors: 外側の意味の事実
		node: 開閉要素を持つ JSX
	戻値：
		子の評価順と要素境界を保持した正規形
	"""
	# JSX の子の分類
	children: list[NormNode] = []
	position: int = node.children[0].end
	children.extend((yield normalize_work(node.children[0], lang, ancestors)))
	for child in node.children[1:]:
		if child.type in ("html_character_reference", "jsx_text"):
			continue
		if text := jsx_text_value(node.source[position:child.start]):
			children.append(("jsx_text_value", text, ()))
		position = child.end
		children.extend((yield normalize_work(child, lang, ancestors)))
	# 開閉タグも保持する JSX の返戻
	return [(node.type, None, tuple(children))]

def swift_binary_work(ancestors: Ancestors, node: Node) -> Work:
	"""明示した括弧を越えず，標準演算子の列を言語の優先順位で結合する
	演算列のノード数 N と各項の正規化費用 P に対して O(N+P)
	引数：
		ancestors: 外側の構文
		node: 式の根
	戻値：
		演算と評価順を保持した正規形
	"""
	# 演算子とオペランドの収集
	sequence: list[tuple[Node, Ancestors]] = []
	pending: list[tuple[Node, Ancestors]] = [(node, ancestors)]
	while pending:
		part, parents = pending.pop()
		if (
			part.type in SWIFT_BINARY and len(children := [child for child in part.children if not is_comment(child.type)]) == 3 and
			children[1].text in SWIFT_PRECEDENCE
		):
			inner: Ancestors = Ancestors(parents, part)
			pending.extend((child, inner) for child in reversed(children))
		else:
			sequence.append((part, parents))
	values: list[NormNode] = []
	operators: list[str] = []
	for idx, (part, parents) in enumerate(sequence):
		if idx % 2:
			operator: str = part.text
			while operators and (
				SWIFT_PRECEDENCE[operators[-1]] > SWIFT_PRECEDENCE[operator] or
				operators[-1] != "??" and SWIFT_PRECEDENCE[operators[-1]] == SWIFT_PRECEDENCE[operator]
			):
				right: NormNode = values.pop()
				left: NormNode = values.pop()
				values.append(("swift_binary", operators.pop(), (left, right)))
			operators.append(operator)
		else:
			parts: list[NormNode] = yield normalize_work(part, "swift", parents)
			values.append(parts[0] if len(parts) == 1 else ("swift_operand", None, tuple(parts)))
	while operators:
		right = values.pop()
		left = values.pop()
		values.append(("swift_binary", operators.pop(), (left, right)))
	# 括弧付の項を保持した結合結果の返戻
	return values

# 正規化の規則の関数
# 規則に当たれば正規形の並びを返し，当たらなければ `None` を返す
NormalizeRule: TypeAlias = Callable[..., Any]
# 規則の表の行（言語の集合，ノード型の集合，規則）
# 集合が `None` の行は全てに当たる
RuleEntry: TypeAlias = tuple[Collection[str] | None, Collection[str] | None, NormalizeRule]
# 規則の段
ENTRY_PHASE: int = 0 # 子の正規化より前
NAMED_PHASE: int = 1 # 名前付の子を求めた後
EXIT_PHASE: int = 2 # 子の正規形を求めた後

def normalize_missing_node(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""存在する本文を持たない欠落ノードを，空の並びへ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 欠落ノードの判定
	if not node.text:
		# 存在する本文を持たない欠落ノードの空列の返戻
		return []
	# 規則に当たらない事の返戻
	return None

def normalize_empty_root(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""子も本文も持たない空の構文の根を，ノード型だけの正規形へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 空の根の判定
	if not node.children and not node.text.strip():
		# 空の構文の正規形の返戻
		return [(node.type, None, ())]
	# 規則に当たらない事の返戻
	return None

def normalize_union_type(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""合併型の連続部分を最外で１度だけ集め，項と演算子の順を保った正規形へ落とす
	合併型の連続部分のノード数 N と項の正規化費用 C に対して O(N+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 合併だけは同じ種類の並びを１度収集し，交差・関数・条件・配列型等を越えない
	parts: list[NormNode] = []
	pending: list[tuple[Node, Ancestors]] = [(node, ancestors)]
	while pending:
		part, parents = pending.pop()
		facts: TreeFacts = parents.get_facts()
		if part.type == "union_type":
			inner_parents: Ancestors = Ancestors(parents, part)
			pending.extend((child, inner_parents) for child in reversed(part.children))
		elif part.type == "parenthesized_type" and (inner := facts.inner[part]) is not None and inner.type == "union_type":
			pending.append((facts.named[part][0], Ancestors(parents, part)))
		else:
			parts.extend((yield normalize_work(part, lang, parents)))
	if parts and parts[0][0] == "|":
		# 型の先頭の区切は項を増やさず，項間の演算子は保持する
		parts.pop(0)
	if len(parts) == 1:
		# 単独の型の返戻
		return parts
	# 項と演算子の順を保持した合併型の返戻
	return [(node.type, None, tuple(parts))]

def normalize_swift_binary(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""標準の優先順位で組み立てた Swift の二項演算を，優先順位で結合し直す
	直下の子の数 N と演算列の正規化費用 C に対して O(N+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 標準の優先順位の二項演算の判定
	if (
		len(children := [child for child in node.children if not is_comment(child.type)]) == 3 and children[1].text in SWIFT_PRECEDENCE
	):
		# 標準の優先順位で組み立てた式の返戻
		return (yield swift_binary_work(ancestors, node))
	# 規則に当たらない事の返戻
	return None

def normalize_c_boolean_literal(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""型と値を確認した C / C++ の真偽値の初期化子を，真偽値の正規形へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 真偽値の初期化子の判定
	if literal := boolean_initializer(lang, ancestors, node):
		# 型と値を確認した真偽値の返戻
		return [(literal, literal, ())]
	# 規則に当たらない事の返戻
	return None

def truth_literal_value(node: Node, lang: str) -> str:
	"""整数の０・１と真偽値リテラルを，真偽の値へ対応付ける
	本文長 B に対して O(B)
	引数：
		node: 判定へ届く葉
		lang: 対象言語
	戻値：
		０又は１，対象外なら空文字列
	"""
	# リテラルの種類と整数値の照合
	if node.type in ("boolean", "false", "true") or node.type == "identifier" and lang in ("c", "cpp", "h"):
		# 前処理式の真偽値も，名前の文字だけで他の識別子を受理しない
		# 真偽値リテラルの値の返戻
		return { "False": "0", "True": "1", "false": "0", "true": "1" }.get(node.text, "")
	if node.type not in ("integer", "number", "number_literal") or lang in ("typescript", "tsx") and node.text.endswith("n"):
		# 真偽の対象に為らない値の返戻
		return ""
	# 整数の０又は１の返戻
	return numeric_unit(node.text, lang)

def truth_selected_values(node: Node, lang: str, is_condition: bool) -> list[tuple[Node, bool]]:
	"""括弧と値を選ぶ演算を辿り，判定され得る葉と，其の葉が分岐を作る位置に在るかを列挙する
	式のノード数 N に対して O(N)
	引数：
		node: 判定へ届く式
		lang: 対象言語
		is_condition: 式が条件の直下に在るか
	戻値：
		判定され得る葉と，条件又は論理演算の被演算子であるかの組の列
	"""
	# 値を選ぶ構文だけの走査
	values: list[tuple[Node, bool]] = []
	pending: list[tuple[Node, bool]] = [(node, is_condition)]
	while pending:
		part, is_branching = pending.pop()
		named: list[Node] = Node.get_named_children(part)
		if part.type in ("condition_clause", "parenthesized_expression") and len(named) == 1:
			pending.append((named[0], is_branching))
		elif part.type in ("conditional_expression", "ternary_expression") and len(named) == 3:
			pending.extend((child, False) for child in ((named[0], named[2]) if lang == "python" else named[1:]))
		elif (
			lang in ("javascript", "python", "tsx", "typescript") and part.type in ("binary_expression", "boolean_operator") and
			any(child.text in ("&&", "||", "and", "or") for child in part.children if child.kind != "N")
		):
			pending.extend((child, True) for child in named)
		else:
			values.append((part, is_branching))
	# 判定の葉の返戻
	return values

def is_truth_literal_context(node: Node, lang: str, ancestors: Ancestors) -> bool:
	"""格納・受渡を経ず真偽の判定だけへ届くリテラルを確認する
	祖先の深さ D と判定される式のノード数 N・束縛の照会費用 S に対して O(D+N+S)
	引数：
		node: 数値又は真偽値の葉
		lang: 対象言語
		ancestors: 外側の構文と共有事実
	戻値：
		全ての葉・型・処理系の受理を保つ場合は真
	"""
	# 判定位置迄の値の到達経路の照合
	if lang in ("c", "cpp", "h") and node.text in ("false", "true"):
		facts: TreeFacts = ancestors.get_facts()
		facts.prepare_constant_booleans(ancestors, node, lang)
		if node not in facts.constant_booleans:
			# マクロの状態から真偽値と確定しない葉の偽の返戻
			return False
	value: Node = node
	context: Ancestors = ancestors
	is_terminal: bool = False
	is_flow_condition: bool = False
	while context.node is not None:
		parent: Node = context.node
		named: list[Node] = Node.get_named_children(parent)
		operator: str = next((child.text for child in parent.children if child.field == "operator"), "")
		if parent.type in ("condition_clause", "parenthesized_expression") and len(named) == 1:
			pass
		elif parent.type in ("conditional_expression", "ternary_expression") and len(named) == 3:
			if value is (named[1] if lang == "python" else named[0]):
				is_terminal = True
				is_flow_condition = True
				break
		elif parent.type in ("binary_expression", "boolean_operator") and operator in ("&&", "||", "and", "or"):
			if lang in ("c", "cpp", "h", "php"):
				if lang in ("cpp", "h") and not all(is_builtin_truth_operand(sibling, ancestors) for sibling in named if sibling is not value):
					# 多重定義を選び得る被演算子の返戻
					return False
				is_terminal = True
				break
			if lang not in ("javascript", "python", "tsx", "typescript"):
				# 保存条件を確認出来ない場合の偽の返戻
				return False
		elif (
			parent.type in ("not_operator", "unary_expression", "unary_op_expression") and
			(operator == "!" or parent.type == "not_operator")
		):
			is_terminal = True
			break
		elif (
			parent.type in
			("if_statement", "while_statement", "do_statement", "for_statement", "elif_clause", "static_assert_declaration") and
			value.field == "condition" or parent.type in ("assert_statement", "if_clause") and named[:1] == [value] or
			parent.type in ("preproc_if", "preproc_elif") and value.field == "condition" or
			parent.type in ("explicit_function_specifier", "noexcept") and named == [value]
		):
			is_terminal = True
			is_flow_condition = True
			break
		elif parent.type == "argument_list" and named[:1] == [value] and context.outer is not None:
			if (owner := context.outer.node) is not None and (
				owner.type == "attribute" and any(child.field == "name" and child.text == "assume" for child in owner.children) and
				not any(child.field == "prefix" for child in owner.children) or
				lang in ("c", "cpp", "h") and owner.type == "call_expression" and
				any(child.field == "function" and child.text == "static_assert" for child in owner.children) and
				not active_macros(ancestors, node, { "static_assert" }, lang)
			):
				is_terminal = True
				break
			# 保存条件を確認出来ない場合の偽の返戻
			return False
		else:
			# 保存条件を確認出来ない場合の偽の返戻
			return False
		value = parent
		if context.outer is None:
			break
		context = context.outer
	if not is_terminal:
		# 保存条件を確認出来ない場合の偽の返戻
		return False
	if lang in ("c", "cpp", "h"):
		keywords: set[str] = { child.text for child in parent.children if child.kind != "N" and child.text.isidentifier() }
		if parent.type == "argument_list" and context.outer is not None and context.outer.node is not None:
			keywords.update(child.text for child in context.outer.node.children if child.field in ("function", "name"))
		if keywords and active_macros(ancestors, node, keywords, lang):
			# マクロで置換する構文を真偽の判定と確定出来ない場合の偽の返戻
			return False
	values: list[tuple[Node, bool]] = truth_selected_values(value, lang, is_flow_condition)
	if (
		not values or not all(truth_literal_value(part, lang) for part, _ in values) or
		lang in ("typescript", "tsx") and any(is_branching for _, is_branching in values)
	):
		# 流れの解析は，分岐を作る位置の真偽値リテラルだけで到達性を変え，数値では変えない
		# 保存条件を確認出来ない場合の偽の返戻
		return False
	if lang in ("c", "cpp", "h") and len(values) > 1:
		numbers: list[Node] = [part for part, _ in values if part.type == "number_literal"]
		if lang in ("cpp", "h") and numbers and len(numbers) != len(values) or lang == "c" and len(
			{ (numeric_integer(part.text, lang) or (0, "", ""))[1] for part in numbers } |
			({ "" } if len(numbers) != len(values) else set())
		) > 1:
			# 保存条件を確認出来ない場合の偽の返戻
			return False
	# 保存条件を満たす到達経路の返戻
	return True

def is_builtin_truth_operand(node: Node, ancestors: Ancestors) -> bool:
	"""C++ の論理演算の被演算子が組込型である事を確認する
	式のノード数 N と束縛の準備費用 S に対して O(N+S)
	引数：
		node: 調べる被演算子
		ancestors: 原文の所属
	戻値：
		多重定義を選ばない事が判る場合は真
	"""
	# リテラル・参照・組込演算の照合
	facts: TreeFacts = ancestors.get_facts()
	root: Node = ancestors[-len(ancestors)]
	pending: list[Node] = [node]
	while pending:
		part: Node = pending.pop()
		if part.type in ("number_literal", "char_literal", "null", "nullptr", "preproc_defined"):
			continue
		if part.type in ("false", "true", "identifier", "qualified_identifier"):
			if active_macros(ancestors, part, set(re.findall(r"[A-Za-z_]\w*", part.text)), "cpp"):
				# マクロが置換する型を確定出来ない場合の偽の返戻
				return False
			if part.text in ("true", "false"):
				facts.prepare_constant_booleans(ancestors, part, "cpp")
				if part not in facts.constant_booleans:
					# 真偽値の標準の意味を確認出来ない場合の偽の返戻
					return False
				continue
			facts.prepare_update_names(root)
			if part not in facts.update_names[root]:
				# 組込型へ解決しない参照の偽の返戻
				return False
		elif part.type in ("parenthesized_expression", "conditional_expression", "binary_expression", "unary_expression"):
			pending.extend(Node.get_named_children(part))
		else:
			# 未解決の型の偽の返戻
			return False
	# 全ての被演算子が組込型へ解決した結果の返戻
	return True

def normalize_truth_literal(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""真偽の判定だけに用いる整数と真偽値を，同じ正規形へ落とす
	祖先の深さ D・式のノード数 N・束縛の照会費用 S に対して O(D+N+S)
	引数：
		node: 正規化するリテラル
		lang: 対象言語
		ancestors: 外側の構文
	戻値：
		保存条件を満たす真偽値の正規形，対象外なら `None`
	"""
	# 数値と真偽値の双方への同じ到達条件の適用
	if (unit := truth_literal_value(node, lang)) and is_truth_literal_context(node, lang, ancestors):
		literal: str = "true" if unit == "1" else "false"
		# 保存条件から選んだ判定の返戻
		return [(literal, literal, ())]
	# 対象外の返戻
	return None

def normalize_ruby_signed_command(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""未導入の名前と密着した符号付の引数を，二項演算でなくコマンド呼出として読む
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 符号付の引数を持つ呼出の判定
	if len(node.children) == 3:
		left, operator, right = node.children
		# 未導入の名前と密着した符号付の引数は，二項演算でなくコマンド呼出である
		if (
			left.type == "identifier" and operator.type in ("+", "-") and left.end < operator.start and operator.end == right.start and
			not has_ruby_binding_before(ancestors, node, left.text) and
			len(values := (yield normalize_work(right, lang, Ancestors(ancestors, node)))) == 1
		):
			# 符号を引数へ保持したコマンド呼出の返戻
			return [("call", None, (("identifier", left.text, ()), ("unary", None, ((operator.type, operator.text, ()), values[0]))))]
	# 規則に当たらない事の返戻
	return None

def normalize_ruby_bound_sign(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""先行するローカル変数と密着した符号を，実処理系と同じ二項演算へ投影する
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 密着した符号を持つ呼出の判定
	if len(node.children) == 2:
		left, arguments = node.children
		if (
			left.type == "identifier" and left.field == "method" and arguments.type == "argument_list" and
			len(parts := Node.get_named_children(arguments)) == 1 and (argument := parts[0]).type == "unary" and len(argument.children) == 2
		):
			operator, right = argument.children
			# 先行するローカル変数と密着符号を，実処理系と同じ二項演算へ投影する
			if (
				operator.type in ("+", "-") and arguments.start == operator.start and left.end < operator.start and
				operator.end == right.start and has_ruby_binding_before(ancestors, node, left.text) and
				len(values := (yield normalize_work(right, lang, Ancestors(Ancestors(Ancestors(ancestors, node), arguments), argument)))) == 1
			):
				# 先行するローカル変数と密着符号を二項演算へ投影した値の返戻
				return [("binary", None, (("identifier", left.text, ()), (operator.type, operator.text, ()), values[0]))]
	# 規則に当たらない事の返戻
	return None

def normalize_php_exit_call(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""引数の無い PHP の終了構文を，丸括弧を省いた形と同じ正規形へ落とす
	直下の子と孫の数 N に対して O(N)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 引数の無い終了構文の判定
	if (
		(parts := Node.get_named_children(node)) and parts[0].type == "name" and parts[0].text.lower() in ("die", "exit") and
		all(Node.is_empty_list(part, ancestors.empty_lists) for part in parts[1:])
	):
		# 引数の無い終了構文の返戻
		return [("empty_exit", parts[0].text.lower(), ())]
	# 規則に当たらない事の返戻
	return None

def normalize_php_exit_name(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""丸括弧を省いた PHP の終了構文を，関数呼出の形と同じ正規形へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 丸括弧を省いた終了構文の判定
	if node.text.lower() in ("die", "exit") and ancestors and node.field not in ("function", "name", "scope", "type") and (
		ancestors[-1].type.endswith("_expression") and
		ancestors[-1].type not in ("class_constant_access_expression", "object_creation_expression") or ancestors[-1].type in (
			"argument",
			"array_element_initializer",
			"case_statement",
			"echo_statement",
			"expression_statement",
			"for_statement",
			"foreach_statement",
			"match_condition_list",
			"print_intrinsic",
			"return_statement",
			"variadic_unpacking"
		)
	):
		# 名前を宣言・メンバー・型として使う位置を，終了する式へ読み替えない
		# 丸括弧を省いた終了構文の返戻
		return [("empty_exit", node.text.lower(), ())]
	# 規則に当たらない事の返戻
	return None

def normalize_go_true_binding(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""入力で同じ名前を導入した Go の `true` を，組込リテラルと区別して識別子へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 導入した `true` の判定
	if is_go_true_bound(ancestors, node):
		# 組込リテラルと，入力で同じ名前を導入した値を区別する
		# 同じ名前の導入を持つ識別子の返戻
		return [("identifier", node.text, ())]
	# 規則に当たらない事の返戻
	return None

def normalize_c_true_constant(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""マクロの状態を確認した C / C++ の真偽値を，判定と反復の正規化へ渡す定数へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# マクロの状態を確認した真偽値の判定
	if node.text in ("false", "true"):
		facts: TreeFacts = ancestors.get_facts()
		facts.prepare_constant_booleans(ancestors, node, lang)
		# マクロの状態を確認した定数だけを，反復の条件除去へ渡す
		# マクロの状態から選んだ定数又は識別子の返戻
		return [(node.text if node in facts.constant_booleans else "identifier", node.text, ())]
	# 規則に当たらない事の返戻
	return None

def normalize_protected_text(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""保護する未解析の資料を，原文の儘の正規形へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 保護する資料の判定
	node_type: str = node.type
	# 保護する未解析データ（HTML の CR は入力の前処理で LF に為る）の返戻
	return [(node_type, re.sub(r"\r\n?", "\n", node.text) if lang == "html" and node_type == "protected_error" else node.text, ())]

def normalize_csharp_receiver_keyword(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""受手のキーワードを含む C# の括弧を，子の正規形へ落とす
	直下の子の数 N と子の正規化費用 C に対して O(N+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 受手のキーワードを含む括弧の判定
	if (
		is_paren_wrapper(node.type) and any(child.type in ("base", "this") for child in node.children) and
		not Node.get_named_children(node)
	):
		# 受手のキーワードは無名トークンとして記録される
		# 受手のキーワードを含む子の正規形の返戻
		return (yield from normalize_children(node.children, lang, Ancestors(ancestors, node)))
	# 規則に当たらない事の返戻
	return None

def normalize_csharp_qualified_receiver(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""式の受手として読む C# の限定名を，式の名前へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 受手の限定名の判定
	if (
		ancestors and ancestors[-1].type == "member_access_expression" and node.field == "expression" and
		(value_name := csharp_expression_name(node)) is not None
	):
		# 式の受手として読む限定名の返戻
		return [value_name]
	# 規則に当たらない事の返戻
	return None

def normalize_csharp_implicit_parameter(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""型注記の無い C# のラムダ仮引数を，括弧の内外で同じ名前へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 単一の型注記の無いラムダ仮引数を，括弧の内外で同じ名前として比較する
	# 括弧の内外で同じ仮引数名の返戻
	return [("identifier", node.text, ())]

def normalize_csharp_cast_operator(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""型と式の両方に適う名前の後の記号を，C# の二項演算として読む
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# キャストに見える二項演算の判定
	if (
		len(cast_parts := Node.get_named_children(node)) == 2 and cast_parts[1].type == "prefix_unary_expression" and
		cast_parts[1].children[0].type in ("&", "*", "+", "-", "^") and
		(value_name := csharp_expression_name(cast_parts[0])) is not None
	):
		# 型と式の両方に適う名前の後では，此れらの記号は二項演算として読む
		parts: list[NormNode] = yield from normalize_children(cast_parts[1].children, lang, Ancestors(ancestors, node))
		# 名前・演算子・被演算子の順を保持した結果の返戻
		return [("binary_expression", None, (value_name, *parts))]
	# 型引数付の名前・`::` の限定を含む式の名前の後の記号も，C# 言語仕様 12.9.8 で二項演算として読む
	if (
		len(cast_parts) == 2 and cast_parts[1].type == "prefix_unary_expression" and
		cast_parts[1].children[0].type in ("&", "*", "+", "-", "^") and
		(name_parts := csharp_generic_expression_parts(cast_parts[0])) is not None
	):
		value: NormNode|None = None
		for idx in range(0, len(name_parts), 2):
			item: list[NormNode] = yield from normalize_children([name_parts[idx]], lang, Ancestors(ancestors, node))
			value = item[0] if value is None else ("member_access_expression", None, (value, (".", ".", ()), *item))
		operands: list[NormNode] = yield from normalize_children(cast_parts[1].children, lang, Ancestors(ancestors, node))
		# 名前・演算子・被演算子の順を保持した結果の返戻
		return [("binary_expression", None, (value, *operands))]
	# 名前の無い要素の各型が式の名前の組の型も組の式の文法に適い，後の記号を二項演算として読む（C# 言語仕様の型変換の式の曖昧さの解消規則）
	if (
		len(cast_parts) == 2 and cast_parts[1].type == "prefix_unary_expression" and
		cast_parts[1].children[0].type in ("&", "*", "+", "-", "^") and (names := csharp_tuple_names(cast_parts[0])) is not None
	):
		values: list[NormNode] = []
		for name in names:
			name_value: NormNode|None = csharp_expression_name(name)
			if name_value is None:
				for idx, part in enumerate(csharp_generic_expression_parts(name) or []):
					if idx % 2:
						continue
					item = yield from normalize_children([part], lang, Ancestors(ancestors, node))
					name_value = item[0] if name_value is None else ("member_access_expression", None, (name_value, (".", ".", ()), *item))
			values.append(("argument", None, (name_value,)))
		operands = yield from normalize_children(cast_parts[1].children, lang, Ancestors(ancestors, node))
		# 組・演算子・被演算子の順を保持した結果の返戻
		return [("binary_expression", None, (("tuple_expression", None, tuple(values)), *operands))]
	# 式の名前の後の角括弧は，型変換を許す記号でない為に要素アクセスとして読む（同じ規則）
	if len(cast_parts) == 2 and cast_parts[1].type == "collection_expression" and all(
		element.type == "collection_element" and
		[part.type for part in Node.get_named_children(element)] == ["expression_element"] for element in
		Node.get_named_children(cast_parts[1])
	) and (value_name := csharp_expression_name(cast_parts[0])) is not None:
		arguments: list[NormNode] = []
		for element in Node.get_named_children(cast_parts[1]):
			expression: Node = Node.get_named_children(element)[0]
			item = yield from normalize_children(Node.get_named_children(expression), lang, Ancestors(ancestors, node))
			arguments.extend(("argument", None, (value,)) for value in item)
		index: NormNode = "bracketed_argument_list", None, (("[", "[", ()), *arguments, ("]", "]", ()))
		# 名前と添字を保持した要素アクセスの返戻
		return [("element_access_expression", None, (value_name, index))]
	# 規則に当たらない事の返戻
	return None

def csharp_tuple_names(node: Node) -> list[Node]|None:
	"""名前の無い２つ以上の要素の各型が式の名前の組の型を，組の式の文法にも適う物として其の各型を返す
	組の子と孫の数 N に対して O(N)
	引数：
		node: 括弧内の型として読まれたノード
	戻値：
		要素毎の型のノード，対象外なら `None`
	"""
	# 組の型の要素毎の式の名前の確認
	if node.type != "tuple_type":
		# 組の型でない事の返戻
		return None
	names: list[Node] = []
	for element in Node.get_named_children(node):
		parts: list[Node] = Node.get_named_children(element)
		if (
			element.type != "tuple_element" or len(parts) != 1 or
			csharp_expression_name(parts[0]) is None and csharp_generic_expression_parts(parts[0]) is None
		):
			# 組の式の文法に適わない要素の返戻
			return None
		names.append(parts[0])
	# 要素の数を確かめた各型の返戻
	return names if len(names) > 1 else None

def normalize_csharp_type_argument_comparison(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""型引数付の名前で終わる左辺の後の記号が型引数の並びを保たせない二項式を，比較の並びと区別する
	C# 言語仕様 6.2.5 では，閉じの `>` の後が下の記号でない時，型引数の並びと読まずに比較の並びと読む為，パーサーの型引数付の名前の読みと一致しない
	左辺の右端迄の深さ D と子の数 N に対して O(D + N)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 型引数の並びを保たせる後続の記号（C# 言語仕様 6.2.5）
	retaining: frozenset[str] = frozenset(
		{ "!=", "&", "&&", "(", ")", ",", ".", ":", ";", "<", "<=", "==", ">=", "?", "[", "]", "^", "as", "is", "|", "||", "}" }
	)
	parts: list[Node] = [child for child in node.children if not is_comment(child.type)]
	if len(parts) == 3 and parts[1].kind == "U" and parts[1].type not in retaining and csharp_ends_with_type_arguments(parts[0]):
		children: list[NormNode] = yield from normalize_children(parts, lang, Ancestors(ancestors, node))
		# 比較の並びと読む二項式の返戻
		return [("csharp_type_argument_comparison", None, tuple(children))]
	# 規則に当たらない事の返戻
	return None

def csharp_ends_with_type_arguments(node: Node) -> bool:
	"""C# の式の右端が，型引数の並びで終わる単純名又はメンバーアクセスかを判定する
	C# 言語仕様 6.2.5 は，型引数の並びで終わる単純名・メンバーアクセスの閉じの `>` の直後のトークンで型引数の並びと読むかを決める為，二項・前置の演算の右の被演算子と限定名の右端を辿り，括弧と型の位置（`as`, `is` の後等）は越えない
	右端迄の深さ D と各段の子の数 N に対して O(DN)
	引数：
		node: 左辺又は型として読まれたノード
	戻値：
		右端が型引数付の名前なら真
	"""
	# 式の位置を保って辿る右端
	edge: Node = node
	while (
		edge.type in ("binary_expression", "member_access_expression", "prefix_unary_expression", "qualified_name") and
		Node.get_named_children(edge)
	):
		edge = Node.get_named_children(edge)[-1]
	# 右端が型引数付の名前かの返戻
	return edge.type == "generic_name"

def normalize_csharp_cast_index(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""配列型に見える C# のキャストを，添字と二項演算として読む
	直下の子と孫の数 N と子の正規化費用 C に対して O(N+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 配列型に見えるキャストの判定
	if (
		len(parts := Node.get_named_children(node)) == 2 and parts[0].type == "array_type" and
		parts[1].type == "prefix_unary_expression" and parts[1].children[0].type in ("&", "*", "+", "-", "^") and
		len(type_parts := Node.get_named_children(parts[0])) == 2 and type_parts[0].type == "identifier" and
		type_parts[1].type == "array_rank_specifier" and Node.get_named_children(type_parts[1])
	):
		left: list[NormNode] = yield normalize_work(type_parts[0], lang, Ancestors(ancestors, parts[0]))
		indices: (
			list[NormNode]
		) = yield from normalize_children(Node.get_named_children(type_parts[1]), lang, Ancestors(ancestors, type_parts[1]))
		right: list[NormNode] = yield from normalize_children(parts[1].children, lang, Ancestors(ancestors, parts[1]))
		index: NormNode = (
			"bracketed_argument_list",
			None,
			(("[", "[", ()), *(("argument", None, (value,)) for value in indices), ("]", "]", ()))
		)
		# 添字の値と二項演算を保持した式の返戻
		return [("binary_expression", None, (("element_access_expression", None, (*left, index)), *right))]
	# 規則に当たらない事の返戻
	return None

def normalize_csharp_pointer_argument(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""実引数中の C# のポインター型の宣言式を，積の二項演算として読む
	直下の子と孫の数 N と子の正規化費用 C に対して O(N+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# ポインター型の宣言式の判定
	if (
		ancestors and ancestors[-1].type == "argument" and len(parts := Node.get_named_children(node)) == 2 and
		parts[0].type == "pointer_type" and not any(child.type in ("in", "out", "ref") for child in ancestors[-1].children)
	):
		values: list[NormNode] = yield from normalize_children([*parts[0].children, parts[1]], lang, Ancestors(ancestors, node))
		# 型として読んだ限定名は，括弧の中の積と同じく左辺の値の名前として読む
		if values and (value_name := csharp_expression_name(parts[0].children[0])) is not None:
			values[0] = value_name
		if csharp_ends_with_type_arguments(parts[0].children[0]):
			# 型引数付の名前の後の `*` は型引数の並びを保たせない為，C# 言語仕様 6.2.5 に依り比較の並びと読む式の返戻
			return [("csharp_type_argument_comparison", None, tuple(values))]
		# 実引数中の積を保持した式の返戻
		return [("binary_expression", None, tuple(values))]
	# 規則に当たらない事の返戻
	return None

def normalize_java_marker_annotation(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""空の引数だけを持つ Java のアノテーションを，引数を省いた形へ落とす
	直下の子と孫の数 N と子の正規化費用 C に対して O(N+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 空の引数だけを持つアノテーションの判定
	if all(child.type != "annotation_argument_list" or not Node.get_named_children(child) for child in node.children):
		# 空の引数だけを省けるアノテーションの返戻
		parts: list[NormNode] = yield from normalize_children(node.children, lang, Ancestors(ancestors, node))
		# 空の引数を省いたアノテーションの返戻
		return [("marker_annotation", None, tuple(parts))]
	# 規則に当たらない事の返戻
	return None

def normalize_kotlin_annotation_constructor(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""空の実引数だけを持つ Kotlin のアノテーションの呼出を，型の正規形へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 空の実引数だけを持つアノテーションの判定
	if (
		ancestors and ancestors[-1].type in ("annotation", "unescaped_annotation") and
		len(parts := (yield from normalize_children(node.children, lang, Ancestors(ancestors, node)))) == 1 and
		parts[0][0] == "user_type"
	):
		# 空の実引数だけを除いたアノテーションの返戻
		return parts
	# 規則に当たらない事の返戻
	return None

def normalize_swift_metatype(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""括弧付のメタタイプの連鎖を１度辿り，型の名前とメタタイプの末尾を同順で保つ
	メタタイプの連鎖のノード数 N と子の正規化費用 C に対して O(N+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# メタタイプの連鎖の収集
	node_type: str = node.type
	# 括弧付のメタタイプの連鎖を１度辿り，型の接頭部を祖先毎に複写しない
	tails: list[str] = []
	part: Node = node
	parents: Ancestors = ancestors
	while True:
		if (
			part.type == "metatype" and len(children := [child for child in part.children if not is_comment(child.type)]) == 3 and
			children[1].type == "." and children[2].type in ("Protocol", "Type")
		):
			tails.append(children[2].type)
			parents = Ancestors(parents, part)
			part = children[0]
		elif tails and part.type == "tuple_type" and not Node.has_comma(part) and len(names := Node.get_named_children(part)) == 1:
			inner: list[Node] = Node.get_named_children(names[0]) if names[0].type == "tuple_type_item" else names
			if len(inner) != 1:
				break
			parents = Ancestors(parents, part)
			part = inner[0]
		else:
			break
	if tails:
		parts: list[NormNode] = yield normalize_work(part, lang, parents)
		if len(parts) == 1 and parts[0][0] == "user_type":
			values: list[NormNode] = list(parts[0][2])
			for mark in reversed(tails):
				values.extend(((".", ".", ()), ("type_identifier", mark, ())))
			# 型の名前とメタタイプの末尾を同順で保持した列の返戻
			return [("user_type", None, tuple(values))]
		for mark in reversed(tails):
			parts = [(node_type, None, (*parts, (".", ".", ()), (mark, mark, ())))]
		# 名前以外の基底型の構造を保持したメタタイプの返戻
		return parts
	# 不完全なメタタイプの子を通常の比較へ渡す
	parts = yield from normalize_children(node.children, lang, Ancestors(ancestors, node))
	# 読み取った構造を保持したメタタイプの返戻
	return [(node_type, None, tuple(parts))]

def normalize_ruby_heredoc_body(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""遅延して現れる Ruby のヒアドキュメントの本文を，逐語照合へ委ねて空にする
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 遅延して現れる本文は，開始順の逐語照合で１度だけ比べる
	# 逐語照合へ委ねる本文の空列の返戻
	return []

def normalize_ruby_truth_literal(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""真偽の判定だけに届く Ruby の整数の `0`, `1` を，同じ真偽を表す真へ落とす（整形仕様 6.2 の真偽の判定だけに用いる値）
	Ruby の整数は値に依らず真である
	判定される値に構文上為り得る式が全て `0`, `1` か真偽値リテラルの時だけ対象とする
	祖先の深さ D・判定する式のノード数 N に対して O(D+N)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 値が判定に届く迄の，括弧と被演算子を選ぶ演算の走査
	judged: Node = node
	is_judged: bool = False
	for parent in reversed(ancestors):
		tokens: set[str] = { child.type for child in parent.children if child.kind == "U" }
		if parent.type != "parenthesized_statements" and not (parent.type == "binary" and tokens & RUBY_LOGICAL_OPERATORS):
			is_judged = (
				judged.field == "condition" and parent.type in RUBY_CONDITION_OWNERS or parent.type == "unary" and bool(tokens & RUBY_NEGATIONS)
			)
			break
		judged = parent
	pending: list[Node] = [judged]
	while is_judged and pending:
		part: Node = pending.pop()
		operands: list[Node] = [
			child for child in part.children if child.kind == "N" and not is_comment(child.type) and
			child not in ancestors.get_facts().removable_empty
		]
		if part.type == "binary" or part.type == "parenthesized_statements" and len(operands) == 1:
			pending.extend(operands)
		else:
			is_judged = part.type in ("false", "true") or part.type == "integer" and bool(numeric_unit(part.text, lang))
	# 真偽の判定だけに届く整数の真又は規則に当たらない事の返戻
	return [("true", "true", ())] if is_judged else None

def normalize_css_class_selector_comment(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""コメントを挟む CSS のクラスセレクターを，子孫セレクターとして読む
	直下の子の数 N・間隙の文字数 L と子の正規化費用 C に対して O(N+L+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# コメントを挟むクラスセレクターの判定
	if node.source is not None:
		if "/*" in (
			gap := node.source[node.children[0].end:node.children[dot].start] if
			(dot := next((idx for idx, child in enumerate(node.children) if child.type == "."), -1)) != -1 and bool(dot) else
			""
		) and (lang == "scss" or re.search(r"[ \t\r\n\f]", re.sub(r"/\*[\s\S]*?\*/", "", gap))):
			prefix: tuple[NormNode, ...] = tuple((yield normalize_work(node.children[0], lang, Ancestors(ancestors, node))))
			suffix: tuple[NormNode, ...] = tuple((yield from normalize_children(node.children[dot:], lang, Ancestors(ancestors, node))))
			# コメント付の子孫セレクターの返戻
			return [("descendant_selector", None, (*prefix, ("class_selector", None, suffix)))]
	# 規則に当たらない事の返戻
	return None

def normalize_scss_signed_number(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""符号と数値に分かれる SCSS の二項式を，符号付の数値へ落とす
	直下の子の数 N と本文長 L に対して O(N+L)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 符号と数値に分かれる二項式の判定
	if (
		len(parts := [child for child in node.children if not is_comment(child.type)]) == 3 and not parts[0].text and
		parts[1].text in ("+", "-") and parts[2].type in ("float_value", "integer_value")
	):
		# 符号と単位を保持した数値の返戻
		return [("css_number", numeric_spelling(parts[1].text + parts[2].text), ())]
	# 規則に当たらない事の返戻
	return None

def normalize_css_custom_property(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""空白だけの CSS のカスタム値を，空の値と区別して保つ
	直下の子の数 N と値の文字数 L に対して O(N+L)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 空白だけのカスタム値の判定
	if (
		(property_name := next((child for child in node.children if child.type == "property_name"), None)) is not None and
		property_name.text.startswith("--")
	):
		body: str = node.text[node.text.find(":") + 1:].removesuffix(";")
		if not node.text.endswith(";") and node.source is not None:
			body += re.match(r"[ \t\r\n\f]*", node.source[node.end:])[0]
		if not body.strip():
			# 空白だけの値は，空の値と区別して保持する
			# 空白だけの値を保持したカスタム値の返戻
			return [("custom_property_empty", property_name.text + (" " if body else ""), ())]
	# 規則に当たらない事の返戻
	return None

def normalize_css_number(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""単位だけが子に記録される CSS の数値を，本体の値と単位を保った正規形へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 単位だけが子に記録される数値も，本体の値を保持する
	spelling: str = re.sub(r"(?:/\*[\s\S]*?\*/)+", "/**/", node.text)
	number: re.Match[str]|None = re.fullmatch(r"([+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?)(.*)", spelling)
	if number and (word := re.fullmatch(r"/\*\*/(-?(?:[A-Za-z_]|[^\x00-\x7f]|\\.)(?:[\w-]|[^\x00-\x7f]|\\.)*)", number.group(2))):
		# パーサーが数値の単位と読んだ，コメントの後の識別子は，単位でなく次のトークン（CSS Syntax のトークン化はコメントをトークンの区切とし，単位は数値に密着する識別子だけ，整形仕様 5.3.3）
		# 数値と識別子の２つのトークンの正規形の返戻
		return [("css_number", numeric_spelling(number.group(1)), ()), ("css_identifier", css_identifier(word.group(1)), ())]
	# 数値と単位を保持した正規形の返戻
	return [("css_number", numeric_spelling(number.group(1)) + number.group(2) if number else spelling, ())]

def normalize_css_identifier(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""コメントの有無に依るパーサーの種別の違いを吸収した CSS の識別子へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# コメントの有無に依るパーサーの種別の違いを吸収する
	# パーサーの種別に依らない識別子の返戻
	return [("css_identifier", css_identifier(node.text), ())]

def normalize_css_important(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""感嘆符と語の間の空白・コメントと語の大文字・小文字に依らない重要指定へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# CSS の重要指定は `!` と語の２つのトークンで，語は ASCII の大文字・小文字を区別しない
	# 重要指定のノードの語は常に `important` の綴りの為，空白・コメント・大文字の違いを除いた１つの形の返戻
	return [("css_important", "!important", ())]

def normalize_css_color(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""セレクターの ID と異なる色の桁の表記を保った正規形へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# セレクターの ID と異なる色の桁の表記の返戻
	return [(node.type, node.text.upper(), ())]

def normalize_embedded_language(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""埋込言語の子を，単独入口が比べる正規形へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 埋込言語の子の判定
	if (node_type := node.type).startswith("embedded:"):
		inner_lang: str = node_type.partition(":")[2]
		inner_roots: list[Node] = comparison_roots(inner_lang, node.children)
		# 子のディレクティブと内容も，単独入口が比べる正規形へ含める
		value: str = json.dumps(
			(forest_sexpr(inner_roots, inner_lang), content_signature(inner_roots), node.text.lstrip(" \t\r\n").startswith("\ufeff")),
			ensure_ascii=False
		)
		# 単独入口と同じ子の比較結果の返戻
		return [(node_type, value, ())]
	# 規則に当たらない事の返戻
	return None

def normalize_rust_macro_tokens(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""Rust のマクロのトークン列を，通常の数値・括弧・区切の正規化から保護する
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# マクロのトークン列の判定
	node_type: str = node.type
	if ancestors.is_in_macro_tokens or node_type in RUST_TOKEN_TREES:
		if is_comment(node_type):
			# コメントをトークンの綴りに含めない空の列の返戻
			return []
		# ネストしたトークン列・パターンにも保護を伝え，通常の数値・括弧・区切の正規化を適用しない
		macro_children: list[NormNode] = yield from normalize_children(node.children, lang, Ancestors(ancestors, node))
		# 保護したトークンの構造と綴りの返戻
		return [(node_type, None if macro_children else node.text, tuple(macro_children))]
	# 規則に当たらない事の返戻
	return None

def normalize_class_body_modifiers(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""改行を跨ぐ修飾子と明示の文終端を区別した，クラス本体のメンバー列へ落とす
	メンバーの数 N・間隙の文字数 L と子の正規化費用 C に対して O(N+L+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# メンバー列の収集
	items: list[NormNode] = []
	children: list[Node] = [child for child in node.children if not is_comment(child.type)]
	pos: int = 0
	while pos < len(children):
		child: Node = children[pos]
		pos += 1
		if (
			child.type == "public_field_definition" and
			len(parts := [part for part in child.children if not is_comment(part.type)]) == 1 and parts[0].type == "property_identifier" and
			parts[0].text in ("get", "set", "static") and pos < len(children)
		):
			following: Node = children[pos]
			gap: str = node.source[child.end:following.start] if node.source is not None else ";"
			is_modifier: bool = (
				following.type == "method_definition" or
				parts[0].text == "static" and following.type in ("public_field_definition", "static_block")
			)
			if (
				is_modifier and not any(char == ";" for token in cpp_tokens(gap) if token.kind != "comment" for char in token.text) and
				len(values := (yield normalize_work(following, lang, Ancestors(ancestors, node)))) == 1
			):
				mark: str = parts[0].text
				items.append((values[0][0], values[0][1], ((mark, mark, ()),) + values[0][2]))
				pos += 1
				continue
		items.extend((yield normalize_work(child, lang, Ancestors(ancestors, node))))
	# 改行を跨ぐ修飾子と，明示の文終端を区別したメンバー列の返戻
	return [(node.type, None, tuple(items))]

def normalize_jsx_element(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""本文と式の境界を先に確定した JSX の子へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 本文と式の境界の確定
	if node.source is not None and len(node.children) > 1:
		# 本文と式の境界を先に確定し，コメントの移動から本文の値を推定しない
		# 本文と式の境界を保持した JSX の子の返戻
		return (yield jsx_children(lang, Ancestors(ancestors, node), node))
	# 規則に当たらない事の返戻
	return None

def normalize_jsx_attribute_string(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""文字参照だけを展開した JSX 属性値へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 属性値の文字列の判定
	if ancestors and ancestors[-1].type == "jsx_attribute":
		# JSX 属性のバックスラッシュはエスケープでなく本文
		# 文字参照だけを展開した JSX 属性値の返戻
		return [("string_value", repr(unescape(node.text[1:-1])), ())]
	# 規則に当たらない事の返戻
	return None

def normalize_property_key(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""評価する計算名と区別した，固定のプロパティー名へ落とす
	親の直下の子の数 N と本文長 L に対して O(N+L)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 固定のプロパティー名の判定
	node_type: str = node.type
	if ancestors and ancestors[-1].type in ("field_definition", "method_definition", "pair", "public_field_definition"):
		parent: Node = ancestors[-1]
		name: Node|None = (
			next((child for child in parent.children if child.type in ("computed_property_name", "property_identifier", "string")), None)
		)
		if (
			node is name and node_type in ("property_identifier", "string") and
			(value := repr(node.text) if node_type == "property_identifier" else quoted_value(lang, node)) is not None
		):
			# 評価する計算名と異なる，固定のプロパティー名の返戻
			return [("property_key", value, ())]
	# 規則に当たらない事の返戻
	return None

def normalize_quoted_string(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""引用符の選択とエスケープ断片の分割を値として照合する文字列へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 引用文字列の値の取得
	if (value := quoted_value(lang, node)) is not None:
		if lang in ARRAY_LANGS and node in ancestors.get_facts().directive_strings:
			# 値が同じでも，エスケープ又は行継続を持つ記法は厳格モードを有効にしない
			# 厳格モードの有効性を保持した指示文の返戻
			return [("directive_string", repr((value, node.text[1:-1] == "use strict")), ())]
		# 引用符の選択と，エスケープ断片の分割を値として照合する
		# 引用符とエスケープの値を照合した文字列の返戻
		return [("string_value", value, ())]
	# 規則に当たらない事の返戻
	return None

def normalize_empty_statement_position(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""任意の文列又は見出が保持する空の位置だけを透過する
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 空の位置の判定
	if node in ancestors.get_facts().empty_statements:
		if node in ancestors.facts.removable_empty or node.field in ("condition", "initializer", "update"):
			# 任意の文列又は見出が保持する空の位置だけを透過した空列の返戻
			return []
		# 制御本体・ラベルの必須の空文を保持した正規形の返戻
		return [("empty_statement", None, ())]
	# 規則に当たらない事の返戻
	return None

def normalize_empty_control_body(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""空文だけの制御本体の存在を，空文の個数と波括弧の表現に依らず保つ
	直下の名前付の子の数 N に対して O(N)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 空文だけの制御本体の判定
	if (
		ancestors and ancestors[-1].type in CONTROL_BODIES and ancestors.facts.named[node] and
		all(child in ancestors.facts.empty_statements for child in ancestors.facts.named[node])
	):
		# 空文だけの制御本体の存在を，空文の個数と波括弧の表現に依らず保持した返戻
		return [("empty_statement", None, ())]
	# 規則に当たらない事の返戻
	return None

def normalize_control_header(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""見出の評価順と空の役割を保った制御構文へ落とす
	見出の子の数 N と子の正規化費用 C に対して O(N+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 制御構文の見出の分割
	if (header := control_header_parts(node)) is not None:
		roles: tuple[str, ...]
		parts: list[list[Node]]
		prefix: list[Node]
		suffix: list[Node]
		roles, parts, prefix, suffix = header
		header_ancestors: Ancestors = Ancestors(ancestors, node)
		children: list[NormNode] = yield from normalize_children(prefix, lang, header_ancestors)
		# 見出の評価順と空の役割を保つ
		for role, part in zip(roles, parts):
			children.append((role, None, tuple((yield from normalize_children(part, lang, header_ancestors)))))
		children.extend((yield from normalize_children(suffix, lang, header_ancestors)))
		# 省略可能な文終端を透過しても各位置の役割は保った正規形の返戻
		return [loop_form(lang, ancestors, node, (node.type, None, tuple(children)))]
	# 規則に当たらない事の返戻
	return None

def normalize_removable_token(node: Node, lang: str, ancestors: Ancestors) -> list[NormNode]|None:
	"""意味に無関係なコメント・空白・区切・括弧を除く
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 除去する要素の判定
	node_type: str = node.type
	# 文の所属を親へ残し，継続記号・任意の区切・通常コメントを除く
	if (
		lang == "python" and node_type == "line_continuation" or lang == "ruby" and node.kind == "U" and node_type == "then" or
		is_comment(node_type) or node.kind == "U" and (
			(stripped := node.text.strip()) == "" or (not ancestors or ancestors[-1].type not in RUST_TOKEN_TREES) and (
				stripped in ("(", ")", ";") or stripped == "," and (
					lang not in ("css", "scss") and
					(not ancestors or not (ancestors[-1].type == "block_parameters" and len(Node.get_named_children(ancestors[-1])) == 1)) or
					lang == "scss" and node in ancestors.get_facts().optional_scss_commas
				)
			)
		)
	):
		# 意味に無関係なコメント・空白・区切・括弧を除いた空の並びの返戻
		return []
	# 規則に当たらない事の返戻
	return None

def normalize_array_holes(node: Node, lang: str, ancestors: Ancestors) -> Work:
	"""要素を伴わないカンマ毎の空要素を保った配列へ落とす
	直下の子の数 N と要素の正規化費用 C に対して O(N+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 要素を伴わないカンマ毎の空要素の保持
	items: list[NormNode] = []
	has_element: bool = False
	for child in node.children:
		if child.kind == "N" and not is_comment(child.type):
			items.extend((yield normalize_work(child, lang, Ancestors(ancestors, node))))
			has_element = True
		elif child.kind == "U" and child.text == ",":
			if not has_element:
				items.append(("array_hole", None, ()))
			has_element = False
	# 空要素の位置と数を保持した配列の返戻
	return [(node.type, None, tuple(items))]

def normalize_kotlin_annotated_statement(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> Work:
	"""文頭のアノテーションを，後続の式との順を保って兄弟の表現へ揃える
	直下の子の数 N と子の正規化費用 C に対して O(N+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 文頭のアノテーションの判定
	if (
		ancestors and ancestors[-1].type == "statements" and len(named) > 1 and all(part.type == "annotation" for part in named[:-1])
	):
		# 文頭のアノテーションを後続の式との順を保って兄弟へ揃えた正規形の返戻
		return (yield from normalize_children(node.children, lang, Ancestors(ancestors, node)))
	# 規則に当たらない事の返戻
	return None

def normalize_semantic_parens(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> Work:
	"""意味の区別を１重だけ残して内側の冗長なラッパーを除く
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 意味を持つラッパーの判定
	node_type: str = node.type
	if (
		len(named) == 1 and (is_paren_wrapper(node_type) or lang == "python" and node_type in PYTHON_TUPLES) and
		has_semantic_parens(ancestors, node, lang)
	):
		# 意味の区別を１重だけ残して内側の冗長なラッパーを除いた正規形の返戻
		return [("semantic_parens", None, tuple((yield normalize_work(named[0], lang, Ancestors(ancestors, node)))))]
	# 規則に当たらない事の返戻
	return None

def normalize_void_parameter_list(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> list[NormNode]|None:
	"""`void` だけの仮引数列は空列の存在を保ち，空の内容を同値に扱える所有構文は列の表現を透過する
	直下の子の数 N と本文長 L に対して O(N+L)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# `void` だけの仮引数列の判定
	node_type: str = node.type
	if lang in ("c", "cpp", "h") and node_type == "parameter_list" and len(named) == 1 and named[0].text.strip() == "void":
		if (
			ancestors and ancestors[-1].type in ("abstract_function_declarator", "function_declarator") and
			all(child.kind == "N" or child.text.strip() in ("", "(", ")") for child in node.children)
		):
			# `void` が単独の関数の仮引数列は，空列の存在を保持して対応付ける
			# `void` だけの仮引数列に対応する空列の返戻
			return [(node_type, None, ())]
	elif (
		node.kind == "N" and ancestors and ancestors[-1].type in EMPTY_LIST_OWNERS.get(node_type, ()) and
		Node.is_empty_list(node, ancestors.empty_lists)
	):
		# 空の内容を同値に扱える所有構文だけで，列の表現を透過する
		# 空の内容を同値に扱える構文の空列の返戻
		return []
	# 規則に当たらない事の返戻
	return None

def normalize_redundant_parens(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> Work:
	"""所属を保持して単一式の冗長括弧を剥がす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 冗長な括弧の判定
	node_type: str = node.type
	if (
		len(named) == 1 and
		(is_paren_wrapper(node_type) or lang == "swift" and node_type == "tuple_expression" and not Node.has_comma(node))
	):
		# 所属を保持して単一式の冗長括弧を剥がした中身の返戻
		return (yield normalize_work(named[0], lang, Ancestors(ancestors, node)))
	# 規則に当たらない事の返戻
	return None

def normalize_single_tuple_type(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> Work:
	"""要素１つの組の型を，型を包む括弧と見た中身へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 要素１つの組の型の判定
	if (
		len(named) == 1 and not Node.has_comma(node) and
		len((inner := Node.get_named_children(named[0]) if named[0].type == "tuple_type_item" else [named[0]])) == 1
	):
		# 要素１つの組の型を型を包む括弧と見た中身の返戻
		return (yield normalize_work(inner[0], lang, ancestors))
	# 規則に当たらない事の返戻
	return None

def normalize_swift_optional_type(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> Work:
	"""ネストした省略可能の型を，マーカーの数を持つ正規形へ畳む
	直下の子の本文長 L と基底の型の正規化費用 C に対して O(L+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# ネストした省略可能の型の判定
	if len(named) == 1:
		# パーサーが `??` を１つのトークンに読む為，ネストの省略可能の型をマーカーの数へ畳む（`(Int?)?` は `Int??`）
		marks: int = sum(child.text.count("?") for child in node.children if child.kind == "U")
		base: list[NormNode] = yield normalize_work(named[0], lang, Ancestors(ancestors, node))
		if len(base) == 1 and base[0][0].startswith("optional_type:"):
			marks += int(base[0][0].split(":")[1])
			base = list(base[0][2])
		# マーカーの数を型名に持つ正規形の返戻
		return [(f"optional_type:{marks}", None, tuple(base))]
	# 規則に当たらない事の返戻
	return None

def normalize_single_parameter_list(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> Work:
	"""名前だけの仮引数１つの並びを，名前と同じと見た中身へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 名前だけの仮引数列の判定
	if (
		len(named) == 1 and
		len((inner := Node.get_named_children(named[0]) if named[0].type in PARAM_WRAPPERS else [named[0]])) == 1 and
		inner[0].type == "identifier"
	):
		# 名前だけの仮引数１つの並びを名前と同じと見た中身の返戻
		return (yield normalize_work(inner[0], lang, ancestors))
	# 規則に当たらない事の返戻
	return None

def normalize_python_tuple(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> Work:
	"""括弧の有無で変わる Python の組の種別を揃える
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 括弧だけの組の判定
	if len(named) == 1 and not Node.has_comma(node):
		# カンマの無い要素１つの組を名前を包む括弧と見た中身の返戻
		return (yield normalize_work(named[0], lang, ancestors))
	# 括弧の有無で変わる組の種別を揃えた正規形の返戻
	return [("tuple", None, tuple((yield from normalize_children(named, lang, Ancestors(ancestors, node)))))]

def normalize_python_subscript(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> Work:
	"""添字に並べた要素を，組の添字と同じ正規形へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 組の添字の判定
	if len(named) > 1 and (len(named) > 2 or Node.has_comma(node)):
		# 添字に並べた要素 (`d[a, b]`) は組の添字 (`d[(a, b)]`) と同じ
		indices: tuple[NormNode, ...] = tuple((yield from normalize_children(named[1:], lang, Ancestors(ancestors, node))))
		receiver: tuple[NormNode, ...] = tuple((yield normalize_work(named[0], lang, Ancestors(ancestors, node))))
		# 組を添字に持つ正規形の返戻
		return [(node.type, None, receiver + (("[", "[", ()), ("tuple", None, indices), ("]", "]", ())))]
	# 規則に当たらない事の返戻
	return None

def normalize_cpp_signed_literal(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> Work:
	"""接尾辞より外側で評価する符号と，観測される数値の綴りを保つ
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 符号付の数値リテラルの判定
	if named and named[0].type == "number_literal":
		if (literal := named[0]).text.startswith(("+", "-")):
			parts: tuple[NormNode, ...] = tuple((yield from normalize_children(named[1:], lang, Ancestors(ancestors, node))))
			# 接尾辞より外側で評価する符号と，観測される数値の綴りの返戻
			return [
				(
					"unary_expression",
					None,
					((literal.text[0], literal.text[0], ()), ("user_defined_literal", None, (("number_literal", literal.text[1:], ()), *parts)))
				)
			]
	# 規則に当たらない事の返戻
	return None

def normalize_rust_block(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> Work:
	"""値を捨てる末尾文と，値を返す末尾式を区別した本体へ落とす
	直下の子と孫の数 N と子の正規化費用 C に対して O(N+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 全ブロックの末尾値の破棄と，明示の返戻の違いを保持する
	body_children: list[NormNode] = []
	body_ancestors: Ancestors = Ancestors(ancestors, node)
	for child in node.children:
		value: Node = child
		value_ancestors: Ancestors = body_ancestors
		if named and child is named[-1]:
			if child.type == "expression_statement" and len(values := Node.get_named_children(child)) == 1:
				value = values[0]
				value_ancestors = Ancestors(body_ancestors, child)
			is_jump: bool = value.type == "return_expression" or value.type in ("break_expression", "continue_expression")
			if child.type == "expression_statement" and not is_jump:
				is_terminated: bool = any(part.kind == "U" and part.text == ";" for part in child.children)
				if is_terminated:
					# 値を捨てる末尾文を，値を返す末尾式と区別する
					body_children.append(("discarded_tail", None, ()))
		body_children.extend((yield normalize_work(value, lang, value_ancestors)))
	# 値の破棄と明示の返戻を保持した本体の返戻
	return [(node.type, None, tuple(body_children))]

def normalize_kotlin_single_expression_body(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> Work:
	"""単一式本体のラッパーだけを吸収し，宣言のスコープとラムダの実行境界を保つ
	前置のアノテーション・ラベルの数 N と値の正規化費用 C に対して O(N+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 単一式本体と返戻の正規化
	if (
		len(bodies := Node.get_named_children(node)) == 1 and bodies[0].type == "statements" and
		len(vals := Node.get_named_children(bodies[0])) == 1
	):
		head: Node = vals[0]
		while head.type == "prefix_expression" and head.children and head.children[0].type in ("annotation", "label"):
			head = head.children[-1]
		# 本体の位置の波括弧は `->` を持てばラムダ，持たなければ本体と読む為，`->` を持つラムダだけは包みの有無で読みが変わらない
		is_arrow_lambda: bool = head is vals[0] and head.type == "lambda_literal" and any(child.type == "->" for child in head.children)
		if not head.type.endswith("_declaration") and (is_arrow_lambda or not head.text.lstrip().startswith("{")):
			# 単一式本体のラッパーだけを吸収したノードの返戻（宣言のスコープとラムダの実行境界は保持する）
			return [(node.type, None, tuple((yield normalize_work(vals[0], lang, Ancestors(ancestors, node)))))]
	# 規則に当たらない事の返戻
	return None

# Kotlin の後置式（一次式と後置の接尾辞の平らな並び，Kotlin の文法の postfixUnaryExpression）の構文
KOTLIN_POSTFIX_CHAINS: frozenset[str] = (
	frozenset(("call_expression", "indexing_expression", "navigation_expression", "postfix_expression"))
)

def normalize_kotlin_assignable_chain(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> Work:
	"""代入先（一次式と後置の接尾辞の平らな並び）の受手の後置式を，括弧で包んだ物も含め，同じ並びの接尾辞へ展開する
	Kotlin の後置式は一次式と接尾辞の平らな並びで，後置式を受手とする接尾辞は其の後置式の接尾辞に続く物と同じ意味を持つ（整形仕様 6.4.3）
	受手の後置式のネストの深さ D と接尾辞・子の正規化費用 C に対して O(D+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	children: list[Node] = list(node.children)
	first: int = next((idx for idx, child in enumerate(children) if child.kind == "N" and not is_comment(child.type)), -1)
	if first < 0:
		# 受手の無い代入先の返戻
		return None
	# 受手から外側へ辿った後置式毎の接尾辞（受手の後の子）
	suffixes: list[list[Node]] = []
	receiver: Node = children[first]
	while True:
		inner: Node = receiver
		# 後置式だけを包む括弧は冗長で，其の後置式の並びと同じ
		while (
			inner.type == "parenthesized_expression" and
			len(parts := [child for child in inner.children if child.kind == "N" and not is_comment(child.type)]) == 1 and
			parts[0].type in KOTLIN_POSTFIX_CHAINS
		):
			inner = parts[0]
		head: int = next((idx for idx, child in enumerate(inner.children) if not is_comment(child.type)), -1)
		if inner.type not in KOTLIN_POSTFIX_CHAINS or head < 0:
			break
		suffixes.append(inner.children[head + 1:])
		receiver = inner.children[head]
	if not suffixes:
		# 展開する後置式の無い代入先の返戻
		return None
	flat: list[Node] = (
		children[:first] + [receiver] + [part for group in reversed(suffixes) for part in group] + children[first + 1:]
	)
	# 一次式と接尾辞の平らな並びの正規形の返戻
	return [
		loop_form(
			lang,
			ancestors,
			node,
			(node.type, None, tuple((yield from normalize_children(flat, lang, Ancestors(ancestors, node, named)))))
		)
	]

def normalize_ruby_tail_return(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> Work:
	"""メソッド末尾の単一返戻値を，返戻の無い値へ落とす
	直下の子と孫の数 N と値の正規化費用 C に対して O(N+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# メソッド末尾の返戻の判定
	if ancestors:
		parent: Node = ancestors[-1]
		is_method_tail: bool = (
			parent.type == "body_statement" and len(ancestors) > 1 and ancestors[-2].type in ("method", "singleton_method")
		)
		is_rescue_tail: bool = (
			parent.type == "then" and len(ancestors) > 3 and ancestors[-2].type == "rescue" and ancestors[-3].type == "body_statement" and
			ancestors[-4].type in ("method", "singleton_method") # `then`, `rescue`, `body_statement` の外側
		)
		nodes: list[Node] = [child for child in node.children if child.kind == "N"]
		if (
			(is_method_tail or is_rescue_tail) and ancestors.facts is not None and ancestors.facts.ruby_tail[parent] is node and
			len(nodes) == 1 and (arg := nodes[0]).type == "argument_list" and
			len(vals := [child for child in arg.children if child.kind == "N"]) == 1
		):
			# メソッド末尾の単一返戻値の正規形の返戻
			return (yield normalize_work(vals[0], lang, ancestors))
	# 規則に当たらない事の返戻
	return None

def is_omissible_body(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> bool:
	"""波括弧を省略出来る制御構文の本体で，束縛を導入しない単一文のラッパーか判定する
	制御構文の本体の単一文が波括弧の本体なら，外側を除いた後に其れが制御構文の本体に為る為，同じ条件で判定する
	判定の結果は本体と祖先の親リンク毎に意味の要約へ１度だけ記録し，内側の本体は外側の本体の記録を引く（ネストした各段で外側を辿り直さない）
	初めて判定する本体毎に直下の子の数 N と外側の初めて判定する本体の費用に対して O(N)，全ての呼出の和は本体の直下の子の数の総和に比例する
	引数：
		node: 判定するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		除いても意味の変わらない単一文の本体なら真
	"""
	# 波括弧の本体と単一文の判定
	if not (lang in OPTIONAL_BODY_LANGS and node.type in BODY_BLOCKS and ancestors):
		# 制御構文の本体に為り得ない事の返戻
		return False
	body: list[Node] = [child for child in named if child not in ancestors.facts.removable_empty]
	if not body or not (
		len(body) == 1 and (
			not ancestors.facts.binding[body[0]] or
			lang == "csharp" and body[0].type not in ("labeled_statement", "local_declaration_statement", "local_function_statement")
		) or lang in ARRAY_LANGS and
		all(child.type == "variable_declaration" and child.children and child.children[0].type == "var" for child in body)
	):
		# 単一文のラッパーでない事の返戻
		return False
	if (node, ancestors) not in ancestors.facts.omissible:
		parent: Node = ancestors[-1]
		# 制御構文の本体か，単一文として包む外側の本体が除ける制御構文の本体か
		ancestors.facts.omissible[node, ancestors] = (
			parent.type in CONTROL_BODIES or parent.type in BODY_BLOCKS and ancestors.outer is not None and
			[child for child in ancestors.facts.named[parent] if child not in ancestors.facts.removable_empty] == [node] and
			is_omissible_body(parent, lang, ancestors.outer, ancestors.facts.named[parent])
		)
	# 記録した判定の返戻
	return ancestors.facts.omissible[node, ancestors]

def normalize_transparent_wrapper(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> Work:
	"""意味に無関係なラッパーと，束縛を導入しない単一文本体を透過する
	直下の子の数 N と子の正規化費用 C に対して O(N+C)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 透過するラッパーの判定
	if node.type in TRANSPARENT_WRAPPERS or is_omissible_body(node, lang, ancestors, named):
		# 意味に無関係なラッパーと，束縛を導入しない単一文本体を透過した子列の返戻
		return (
			yield from normalize_children([child for child in node.children if child.kind == "N"], lang, Ancestors(ancestors, node))
		)
	# 規則に当たらない事の返戻
	return None

def normalize_c_signed_number(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> list[NormNode]|None:
	"""符号を演算として残し，符号と数値の間の空白を値の差にしない
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 符号付の数値の判定
	if re.fullmatch(r"[+-](?:[0-9]|\.).*", node.text):
		# 符号は演算として残し，符号と数値の間の空白を値の差にしない
		mark: str = node.text[0]
		# 符号の演算を保持した数値の返戻
		return [("unary_expression", None, ((mark, mark, ()), ("number_literal", numeric_spelling(node.text[1:]), ())))]
	# 規則に当たらない事の返戻
	return None

def normalize_preprocessor_argument(node: Node, lang: str, ancestors: Ancestors, named: list[Node]) -> list[NormNode]|None:
	"""引用・演算子・境界を保った前処理トークン列へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 引用・演算子・トークン境界を保持し，通常コメントだけを除く
	# 引用・演算子・境界を保持した前処理トークン列の返戻
	return [(node.type, repr(cpp_token_signature([Node(node.text, "N", "translation_unit")], True)), ())]

def normalize_preprocessor_directive_name(
	node: Node,
	lang: str,
	ancestors: Ancestors,
	named: list[Node]
) -> list[NormNode]|None:
	"""指示名の前の冗長な空白を詰める
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		named: コメントを除いた名前付の子
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 指示名の判定
	node_type: str = node.type
	if (node.kind == "U" and node_type.startswith("#") or node_type == "preproc_directive") and re.match(r"#[ \t]", node.text):
		# 指示名の前の冗長な空白を詰めた指示の返戻（トークン間空白仕様 3.4）
		return [(node_type, "#" + node.text[1:].lstrip(" \t"), ())]
	# 規則に当たらない事の返戻
	return None

def normalize_intersection_type(
	node: Node,
	lang: str,
	ancestors: Ancestors,
	out_children: list[NormNode]
) -> list[NormNode]|None:
	"""交差型も先頭の区切だけを除き，項のグループを保つ
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える場合が有る）
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 交差型の先頭の区切の判定
	if out_children and out_children[0][0] == "&":
		# 交差型も先頭の区切だけを除き，項のグループを保持する
		out_children.pop(0)
		if len(out_children) == 1:
			# １項の交差は同じ型の返戻
			return out_children
	# 規則に当たらない事の返戻
	return None

def normalize_csharp_binary_cast(
	node: Node,
	lang: str,
	ancestors: Ancestors,
	out_children: list[NormNode]
) -> list[NormNode]|None:
	"""C# の二項式に混じる単項のキャストを，左結合の優先順位で結び直す
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える場合が有る）
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 単項のキャストを含む二項式の判定
	if len(out_children) == 3:
		priority: dict[str, int] = { "%": 4, "&": 2, "*": 4, "+": 3, "-": 3, "/": 4, "^": 1, "|": 0 }
		if node.children[-1].type == "cast_expression" and out_children[-1][0] == "binary_expression":
			parts: tuple[NormNode, ...] = out_children[-1][2]
			if (
				len(parts) == 3 and out_children[1][0] in priority and parts[1][0] in priority and
				priority[out_children[1][0]] >= priority[parts[1][0]]
			):
				# 左結合の優先順位を保った式の返戻
				return [("binary_expression", None, (("binary_expression", None, (*out_children[:2], parts[0])), *parts[1:]))]
		left: Node = ancestors.facts.binary_heads.get(node.children[0], node.children[0])
		if left.type == "cast_expression" and out_children[0][0] == "binary_expression":
			parts = out_children[0][2]
			if (
				len(parts) == 3 and out_children[1][0] in priority and parts[1][0] in priority and
				priority[out_children[1][0]] > priority[parts[1][0]]
			):
				# 誤読した単項の後へ続く強い演算を其の右の被演算子へ結び付けた二項式の返戻
				return [("binary_expression", None, (*parts[:2], ("binary_expression", None, (parts[2], *out_children[1:]))))]
	# 規則に当たらない事の返戻
	return None

def normalize_csharp_nested_cast(
	node: Node,
	lang: str,
	ancestors: Ancestors,
	out_children: list[NormNode]
) -> list[NormNode]|None:
	"""外側の C# のキャストが，括弧で囲まない二項式の左の値だけへ作用するよう結び直す
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える場合が有る）
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 外側のキャストの判定
	if node.children[-1].type == "cast_expression" and out_children[-1][0] == "binary_expression":
		if len(parts := out_children[-1][2]) == 3:
			# 外側のキャストを括弧で囲まない二項式の左の値だけへ作用させた二項式の返戻
			return [("binary_expression", None, (("cast_expression", None, (*out_children[:-1], parts[0])), *parts[1:]))]
	# 規則に当たらない事の返戻
	return None

def normalize_csharp_unary_cast(
	node: Node,
	lang: str,
	ancestors: Ancestors,
	out_children: list[NormNode]
) -> list[NormNode]|None:
	"""C# の単項演算の対象を保った二項式へ結び直す
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える場合が有る）
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 単項演算を対象とするキャストの判定
	if (
		len(out_children) == 2 and node.children[-1].type == "cast_expression" and out_children[-1][0] == "binary_expression" and
		len(parts := out_children[-1][2]) == 3
	):
		# 単項演算の対象を保った式の返戻
		return [("binary_expression", None, (("prefix_unary_expression", None, (out_children[0], parts[0])), *parts[1:]))]
	# 規則に当たらない事の返戻
	return None

def normalize_swift_prefix_call(
	node: Node,
	lang: str,
	ancestors: Ancestors,
	out_children: list[NormNode]
) -> list[NormNode]|None:
	"""引数の括弧を持つ Swift の前置演算を，前置演算の正規形へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える場合が有る）
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 引数の括弧を持つ前置演算の判定
	if (
		len(out_children) == 2 and out_children[1][0] == "call_suffix" and len(arguments := out_children[1][2]) == 1 and
		arguments[0][0] == "value_arguments" and len(arguments[0][2]) == 1 and
		(argument := arguments[0][2][0])[0] == "value_argument" and len(argument[2]) == 1
	):
		if (
			not (operator := callee[2][-1] if (callee := out_children[0])[0] == "swift_binary" else callee)[2] and
			operator[1] in ("!", "+", "-", "~")
		):
			prefix: NormNode = "prefix_expression", None, (("bang" if operator[1] == "!" else operator[1], operator[1], ()), argument[2][0])
			# 引数の括弧を持つ前置演算の返戻
			return [(callee[0], callee[1], (callee[2][0], prefix))] if callee[0] == "swift_binary" else [prefix]
	# 規則に当たらない事の返戻
	return None

def normalize_kotlin_function_body(node: Node, lang: str, ancestors: Ancestors, out_children: list[NormNode]) -> None:
	"""Kotlin の関数本体の文列を，本体の直下へ並べる
	子と文の正規形の数 N に対して O(N)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える）
	"""
	# 本体の文列の展開
	out_children[:] = [part for child in out_children for part in (child[2] if child[0] == "statements" else (child,))]
	# 終了
	return

def normalize_ruby_command_arguments(
	node: Node,
	lang: str,
	ancestors: Ancestors,
	out_children: list[NormNode]
) -> list[NormNode]|None:
	"""密着した符号から始まる Ruby のコマンドの引数列を，１つの呼出へ戻す
	直下の子と子の正規形の数 N に対して O(N)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える場合が有る）
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 密着した符号から始まる引数列の判定
	if (
		out_children and out_children[0][0] == "call" and
		(first := next((child for child in node.children if child.kind == "N"), None)) is not None and first.type == "binary" and
		out_children[0][2] and out_children[0][2][-1][0] == "unary"
	):
		# 密着した符号から始まるコマンドの引数列を，１つの呼出へ戻す
		# 密着した符号を実引数へ含めた呼出の返戻
		return [("call", None, (*out_children[0][2], *out_children[1:]))]
	# 規則に当たらない事の返戻
	return None

def normalize_ruby_modifier(node: Node, lang: str, ancestors: Ancestors, out_children: list[NormNode]) -> list[NormNode]|None:
	"""条件と導入の有効範囲を保つ後置条件と後置反復へ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える場合が有る）
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 後置条件と後置反復の判定
	node_type: str = node.type
	if is_ruby_modifier_equivalent(ancestors, node):
		if len(out_children) == 4 and out_children[2][0] == "then" and len(out_children[2][2]) == 1:
			# 条件と導入の有効範囲を保つ後置条件の返戻
			return [(node_type + "_modifier", None, (out_children[2][2][0], out_children[0], out_children[1]))]
		if len(out_children) == 3 and node_type in ("until", "while"):
			# 評価順を保つ後置反復の返戻
			return [loop_form(lang, ancestors, node, (node_type + "_modifier", None, (out_children[2], out_children[0], out_children[1])))]
	# 規則に当たらない事の返戻
	return None

def normalize_trailing_lambda_call(node: Node, lang: str, ancestors: Ancestors, out_children: list[NormNode]) -> None:
	"""クロージャ側に別の実引数が無い時だけ，同じ呼出の空の実引数を省く
	直下の子と孫の数 N に対して O(N)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える）
	"""
	# 空の実引数を持つ呼出の判定
	if (
		out_children and out_children[0][0] == "call_expression" and
		(len(out_children[0][2]) == 1 or out_children[0][2][1:] == (("call_suffix", None, ()),)) and
		not any(part.type == "value_arguments" for child in node.children[1:] for part in [child, *child.children]) and
		any(part.type in ("annotated_lambda", "lambda_literal") for child in node.children[1:] for part in [child, *child.children])
	):
		# クロージャ側に別の実引数が無い時だけ，同じ呼出の空の実引数を省く
		out_children[0] = out_children[0][2][0]
	# 終了
	return

def normalize_html_void_start_tag(
	node: Node,
	lang: str,
	ancestors: Ancestors,
	out_children: list[NormNode]
) -> list[NormNode]|None:
	"""HTML の空要素の閉じの斜線を，開始タグの終端へ揃える
	子の正規形の数 N に対して O(N)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える場合が有る）
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 空要素の開始タグの判定
	if is_html_void_element(ancestors, node):
		# HTML の空要素だけは閉じの斜線が構文上の子を持たない
		# 子を持たない HTML 空要素の開始タグの返戻
		return [("start_tag", None, tuple((">", ">", ()) if child[0] == "/>" else child for child in out_children))]
	# 規則に当たらない事の返戻
	return None

def normalize_html_void_element(
	node: Node,
	lang: str,
	ancestors: Ancestors,
	out_children: list[NormNode]
) -> list[NormNode]|None:
	"""パーサーが空要素の子へ取り込んだ後続本文を，同じ階層の兄弟へ戻す
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える場合が有る）
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 空要素へ取り込まれた本文の判定
	if out_children and is_html_void_element(ancestors, node):
		# パーサーが空要素の子へ取り込んだ後続本文を，同じ階層の兄弟へ戻す
		# 後続本文を兄弟へ戻した空要素の返戻
		return [("html_void", None, out_children[0][2]), *out_children[1:]]
	# 規則に当たらない事の返戻
	return None

def normalize_empty_statement_list(
	node: Node,
	lang: str,
	ancestors: Ancestors,
	out_children: list[NormNode]
) -> list[NormNode]|None:
	"""コメントと任意の区切だけを持つ本体を，空の並びへ落とす
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える場合が有る）
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 空の本体の判定
	if not out_children:
		# コメントと任意の区切だけの並びは空の本体と同じ
		# コメントと任意の区切だけを持つ本体の空列の返戻
		return []
	# 規則に当たらない事の返戻
	return None

def normalize_discarded_update(
	node: Node,
	lang: str,
	ancestors: Ancestors,
	out_children: list[NormNode]
) -> list[NormNode]|None:
	"""評価対象と増減の向きを保った，未使用の更新値へ落とす
	子の正規形の数 N に対して O(N)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える場合が有る）
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 未使用の更新値の判定
	if is_discarded_update(lang, ancestors, node):
		operators: list[NormNode] = [child for child in out_children if child[0] in ("++", "--")]
		if len(operators) == len(operands := [child for child in out_children if child[0] not in ("++", "--")]) == 1:
			# 評価対象と増減の向きを保持した未使用の更新値の返戻
			return [("discarded_update", None, tuple(operators + operands))]
	# 規則に当たらない事の返戻
	return None

def normalize_instantiation_unary(
	node: Node,
	lang: str,
	ancestors: Ancestors,
	out_children: list[NormNode]
) -> list[NormNode]|None:
	"""型の実引数を単項演算の結果でなく，演算対象の参照へ結び付ける
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える場合が有る）
	戻値：
		規則に当たる場合は確定した正規形の並び
		当たらない場合は `None`
	"""
	# 型の実引数を持つ単項演算の判定
	if len(out_children) == 2 and node.children[0].type == "unary_expression" and len((operand := out_children[0])[2]) == 2:
		# 型の実引数は単項演算の結果でなく，演算対象の参照へ結び付く
		# 型の実引数を演算対象の参照へ結び付けた値の返戻
		return [("unary_expression", None, (operand[2][0], ("instantiation_expression", None, (operand[2][1], out_children[1]))))]
	# 規則に当たらない事の返戻
	return None

def normalize_typeof_comparison(node: Node, lang: str, ancestors: Ancestors, out_children: list[NormNode]) -> None:
	"""`typeof` との比較の演算子を，厳密な比較へ揃える
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える）
	"""
	# `typeof` との比較の判定
	if len(out_children) == 3:
		left, operator, right = out_children
		is_left_type: bool = left[0] == "unary_expression" and bool(left[2]) and left[2][0][0] == "typeof"
		is_right_type: bool = right[0] == "unary_expression" and bool(right[2]) and right[2][0][0] == "typeof"
		if (
			(is_left_type and (is_right_type or right[0] == "string_value") or is_right_type and left[0] == "string_value") and
			operator[0] in ("==", "!=")
		):
			mark: str = operator[0] + "="
			out_children[1] = mark, mark, ()
	# 終了
	return

# C++ の fold 式の被演算子に括弧無で置けない，キャスト式より弱い式（C++ の文法の fold-expression の cast-expression）
CPP_FOLD_UNWRAPPED_INVALID: frozenset[str] = (
	frozenset({ "assignment_expression", "binary_expression", "comma_expression", "conditional_expression" })
)

def normalize_cpp_fold_operand(
	node: Node,
	lang: str,
	ancestors: Ancestors,
	out_children: list[NormNode]
) -> list[NormNode]|None:
	"""括弧無でキャスト式より弱い式を被演算子に置いた fold 式を，正しい fold 式と区別する（整形仕様 6.4）
	パーサーは誤った被演算子も fold 式と読む為，括弧の除去で被演算子の結合を変えた候補を，括弧を除いた正規形の一致で通さない
	直下の子の数 N に対して O(N)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形
	戻値：
		規則に当たる場合は区別の目印を付けた正規形の並び
		当たらない場合は `None`
	"""
	# 括弧無の被演算子の判定
	if any(child.kind == "N" and child.type in CPP_FOLD_UNWRAPPED_INVALID for child in node.children):
		# 文法に違反する被演算子を持つ fold 式の返戻
		return [("invalid_fold_operand", None, tuple(out_children))]
	# 規則に当たらない事の返戻
	return None

# C++ の初期化子も宣言子も無い `new` 式の型が，直後に在れば宣言子として取り込む記号（C++ の文法の new-type-id の ptr-operator）
CPP_NEW_TYPE_ABSORBED: frozenset[str] = frozenset({ "&", "&&", "*" })

# C++ の後に型引数を受けない事が文法から確かな種類の型（clang++ で確かめた種類）
CPP_TYPE_ARGS_CLOSED: frozenset[str] = frozenset(
	{
		"decltype",
		"enum_specifier",
		"placeholder_type_specifier",
		"primitive_type",
		"sized_type_specifier",
		"template_argument_list"
	}
)

def normalize_cpp_new_type_tail(
	node: Node,
	lang: str,
	ancestors: Ancestors,
	out_children: list[NormNode]
) -> list[NormNode]|None:
	"""型で終わる `new` 式の直後に宣言子の記号を置いた式を，正しい二項式・fold 式と区別する（整形仕様 6.4）
	処理系は記号を `new` 式の型へ取り込む為，括弧の除去で被演算子の結合を変えた候補を，括弧を除いた正規形の一致で通さない
	直下の子の数 N に対して O(N)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形
	戻値：
		規則に当たる場合は区別の目印を付けた正規形の並び
		当たらない場合は `None`
	"""
	# 右端を辿って型で終わる `new` 式に達する子と直後の記号の判定（閉じの記号等の名前の無い子で終わる式で辿りを止める）
	children: list[Node] = [child for child in node.children if not is_comment(child.type)]
	for child, following in zip(children, children[1:]):
		if following.kind != "U" or following.text not in CPP_NEW_TYPE_ABSORBED and following.text != "<":
			continue
		edge: Node|None = child if child.kind == "N" else None
		while edge is not None:
			if edge.type == "new_expression" and not any(part.field in ("arguments", "declarator") for part in edge.children):
				# `<` は，型の右端の子を辿って型引数を受けない事が文法から確かな種類の型に達する時だけ型の続きに為らない
				part: Node|None = next((item for item in edge.children if item.field == "type"), None)
				is_closed: bool = False
				while part is not None and not is_closed:
					is_closed = part.type in CPP_TYPE_ARGS_CLOSED
					parts_of_type: list[Node] = [item for item in part.children if not is_comment(item.type)]
					part = parts_of_type[-1] if parts_of_type and parts_of_type[-1].kind == "N" else None
				if following.text != "<" or not is_closed:
					# 処理系が記号を型へ取り込む式の返戻
					return [("absorbed_new_type", None, tuple(out_children))]
			parts: list[Node] = [part for part in edge.children if not is_comment(part.type)]
			edge = parts[-1] if parts and parts[-1].kind == "N" else None
	# 規則に当たらない事の返戻
	return None

def normalize_negated_integer_type(node: Node, lang: str, ancestors: Ancestors, out_children: list[NormNode]) -> None:
	"""単項の負の演算子の被演算子の整数のリテラルの型を，括弧の有無で選ぶ読みへ確定する（整形仕様 6.2）
	負の演算子の直後のリテラルは特例の上限で，括弧の中のリテラルは通常の上限で型を選ぶ
	直下の子の数 N に対して O(N)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える）
	"""
	# 負の演算子と被演算子の判定
	children: list[Node] = [child for child in node.children if not is_comment(child.type)]
	if len(children) == 2 and children[0].text == "-" and len(out_children) == 2:
		operand: NormNode = out_children[1]
		reading: tuple[int, str, str]|None = None if operand[2] else numeric_integer(operand[1] or "", lang)
		# 型の上限を超える桁数の値は何の候補も選ばない
		if reading and reading[0] == NUMERIC_NEGATED_BASE[lang] and len(reading[2]) < 21:
			base, suffix, digits = reading
			# 符号の無さと幅の字は順に依らず同じ型を表す
			spelled_suffix: str = "U" * ("U" in suffix) + "L" * ("L" in suffix) if set(suffix) <= { "L", "U" } else suffix
			is_negated: bool = children[1].kind == "N" and not is_paren_wrapper(children[1].type)
			chosen: str = next(
				(
					name for spelled, limit, negated, name in NUMERIC_INT_TYPES[lang] if spelled == spelled_suffix and
					int(digits, base) <= (negated if is_negated else limit)
				),
				""
			)
			if chosen:
				out_children[1] = operand[0], (operand[1] or "") + ":" + chosen, operand[2]
	# 終了
	return

def normalize_heritage_type_arguments(node: Node, lang: str, ancestors: Ancestors, out_children: list[NormNode]) -> None:
	"""継承元の値の直後の型引数を，型引数の具体化の式と同じ形へ揃える
	パーサーは `extends B<T>` の型引数を継承の節の子とし，`extends (B<T>)` では具体化の式の子とする為，同じ式を同じ正規形にする
	直下の子の数 N に対して O(N)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える）
	"""
	# 値の直後の型引数の組直
	for idx in range(len(out_children) - 1, 0, -1):
		if out_children[idx][0] == "type_arguments" and out_children[idx - 1][0] not in ("extends", "type_arguments"):
			out_children[idx - 1:idx + 1] = [("instantiation_expression", None, (out_children[idx - 1], out_children[idx]))]
	# 終了
	return

def normalize_cpp_template_argument(node: Node, lang: str, ancestors: Ancestors, out_children: list[NormNode]) -> None:
	"""型引数の名前と型引数の並びだけの具体化を，型の具体化と同じ形へ揃える
	パーサーは同じトークン列の `name<T>` を，型引数の中で式 (`template_function`) と型 (`template_type`) の何方にも読む
	型引数の型と式の曖昧さは型に解決し（C++ の [temp.arg.general]），同じトークン列は名前の解決に依って同じ物を指す為，同じ正規形にする
	直下の子の数 N に対して O(N)
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
		out_children: 子の正規形（規則が書き換える）
	"""
	# 式と読んだ具体化の組直
	for idx, child in enumerate(out_children):
		if (
			child[0] == "template_function" and len(child[2]) == 2 and child[2][0][0] == "identifier" and
			child[2][1][0] == "template_argument_list"
		):
			out_children[idx] = "type_descriptor", None, (("template_type", None, (("type_identifier", child[2][0][1], ()), child[2][1])),)
	# 終了
	return

# 子の正規化より前に確定する形の規則（言語，ノード型，規則）
# 先に書いた規則を先に試す
ENTRY_RULES: tuple[RuleEntry, ...] = (
	(None, ("MISSING",), normalize_missing_node),
	(None, ("module", "program", "source_file", "stylesheet", "translation_unit"), normalize_empty_root),
	(("typescript", "tsx"), ("union_type",), normalize_union_type),
	(("swift",), SWIFT_BINARY, normalize_swift_binary),
	(("c", "cpp"), ("number_literal",), normalize_c_boolean_literal),
	(
		("c", "cpp", "h", "javascript", "typescript", "tsx", "php", "python"),
		("integer", "number", "number_literal", "boolean", "true", "false", "identifier"),
		normalize_truth_literal
	),
	(("ruby",), ("binary",), normalize_ruby_signed_command),
	(("ruby",), ("call",), normalize_ruby_bound_sign),
	(("php",), ("function_call_expression",), normalize_php_exit_call),
	(("php",), ("name",), normalize_php_exit_name),
	(("go",), ("true",), normalize_go_true_binding),
	(("c", "cpp", "h"), ("false", "identifier", "true"), normalize_c_true_constant),
	(None, ("protected_error", "protected_php_tail", "raw_text", "uninterpreted"), normalize_protected_text),
	(("csharp",), None, normalize_csharp_receiver_keyword),
	(("csharp",), ("qualified_name",), normalize_csharp_qualified_receiver),
	(("csharp",), ("implicit_parameter",), normalize_csharp_implicit_parameter),
	(("csharp",), ("cast_expression",), normalize_csharp_cast_operator),
	(("csharp",), ("cast_expression",), normalize_csharp_cast_index),
	(("csharp",), ("binary_expression",), normalize_csharp_type_argument_comparison),
	(("csharp",), ("declaration_expression",), normalize_csharp_pointer_argument),
	(("java",), ("annotation",), normalize_java_marker_annotation),
	(("kotlin",), ("constructor_invocation",), normalize_kotlin_annotation_constructor),
	(("swift",), ("metatype",), normalize_swift_metatype),
	(("ruby",), ("heredoc_body",), normalize_ruby_heredoc_body),
	(("ruby",), ("integer",), normalize_ruby_truth_literal),
	(("css", "scss"), ("class_selector",), normalize_css_class_selector_comment),
	(("scss",), ("binary_expression",), normalize_scss_signed_number),
	(("css", "scss"), ("declaration",), normalize_css_custom_property),
	(("css", "scss"), ("integer_value", "float_value"), normalize_css_number),
	(("css", "scss"), ("identifier", "plain_value"), normalize_css_identifier),
	(("css", "scss"), ("color_value",), normalize_css_color),
	(("css", "scss"), ("important",), normalize_css_important),
	(None, None, normalize_embedded_language),
	(("rust",), None, normalize_rust_macro_tokens),
	(("javascript", "typescript", "tsx"), ("class_body",), normalize_class_body_modifiers),
	(("javascript", "typescript", "tsx"), ("jsx_element",), normalize_jsx_element),
	(None, ("string",), normalize_jsx_attribute_string),
	(("javascript", "typescript", "tsx"), None, normalize_property_key),
	(None, None, normalize_quoted_string),
	(None, None, normalize_empty_statement_position),
	(OPTIONAL_BODY_LANGS, BODY_BLOCKS, normalize_empty_control_body),
	(None, None, normalize_control_header),
	(None, None, normalize_removable_token),
	(ARRAY_LANGS, ARRAY_LISTS, normalize_array_holes)
)

# 名前付の子を求めた後で確定する形の規則（言語，ノード型，規則）
# 先に書いた規則を先に試す
NAMED_RULES: tuple[RuleEntry, ...] = (
	(("kotlin",), ("prefix_expression",), normalize_kotlin_annotated_statement),
	(("kotlin",), ("directly_assignable_expression",), normalize_kotlin_assignable_chain),
	(None, None, normalize_semantic_parens),
	(None, None, normalize_void_parameter_list),
	(None, None, normalize_redundant_parens),
	(None, ("tuple_type",), normalize_single_tuple_type),
	(("swift",), ("optional_type",), normalize_swift_optional_type),
	(None, PARAM_LISTS, normalize_single_parameter_list),
	(("python",), PYTHON_TUPLES, normalize_python_tuple),
	(("python",), ("subscript",), normalize_python_subscript),
	(("cpp", "h"), ("user_defined_literal",), normalize_cpp_signed_literal),
	(("rust",), ("block",), normalize_rust_block),
	(("kotlin",), ("control_structure_body",), normalize_kotlin_single_expression_body),
	(("ruby",), ("return",), normalize_ruby_tail_return),
	(None, None, normalize_transparent_wrapper),
	(("c", "cpp", "h"), ("number_literal",), normalize_c_signed_number),
	(("c", "cpp", "h"), ("preproc_arg",), normalize_preprocessor_argument),
	(("c", "cpp", "csharp", "h"), None, normalize_preprocessor_directive_name)
)

# 子の正規形を求めた後で確定する形の規則（言語，ノード型，規則）
# 先に書いた規則を先に試す
EXIT_RULES: tuple[RuleEntry, ...] = (
	(("typescript", "tsx"), ("intersection_type",), normalize_intersection_type),
	(("csharp",), ("binary_expression",), normalize_csharp_binary_cast),
	(("csharp",), ("cast_expression",), normalize_csharp_nested_cast),
	(("csharp",), ("prefix_unary_expression",), normalize_csharp_unary_cast),
	(("swift",), ("call_expression",), normalize_swift_prefix_call),
	(("kotlin",), ("function_body",), normalize_kotlin_function_body),
	(("ruby",), ("right_assignment_list",), normalize_ruby_command_arguments),
	(("ruby",), ("if", "unless", "until", "while"), normalize_ruby_modifier),
	(("kotlin", "swift"), ("call_expression",), normalize_trailing_lambda_call),
	(("html",), ("self_closing_tag", "start_tag"), normalize_html_void_start_tag),
	(("html",), ("element",), normalize_html_void_element),
	(None, ("block_body", "body_statement", "statement_list", "statements", "then"), normalize_empty_statement_list),
	(None, None, normalize_discarded_update),
	(("typescript", "tsx"), ("instantiation_expression",), normalize_instantiation_unary),
	(("javascript", "typescript", "tsx"), ("binary_expression",), normalize_typeof_comparison),
	(("cpp", "h"), ("fold_expression",), normalize_cpp_fold_operand),
	(("cpp", "h"), ("binary_expression", "fold_expression"), normalize_cpp_new_type_tail),
	(tuple(NUMERIC_NEGATED_BASE), ("prefix_unary_expression",), normalize_negated_integer_type),
	(("typescript", "tsx"), ("extends_clause",), normalize_heritage_type_arguments),
	(("cpp", "h"), ("template_argument_list",), normalize_cpp_template_argument)
)

@lru_cache(maxsize=None)
def select_rules(phase: int, lang: str, node_type: str) -> tuple[NormalizeRule, ...]:
	"""言語とノード型に当たる規則を，表に書いた順に選ぶ
	段の規則の数 R に対して初回は O(R)，以降は O(1)
	引数：
		phase: 規則の段
		lang: 言語キー
		node_type: 正規化するノードの型
	戻値：
		表に書いた順の規則
	"""
	# 段の表の選択
	rules: tuple[RuleEntry, ...] = (ENTRY_RULES, NAMED_RULES, EXIT_RULES)[phase]
	# 言語とノード型の両方に当たる規則の返戻
	return tuple(rule for langs, types, rule in rules if (langs is None or lang in langs) and (types is None or node_type in types))

def normalize_work(node: Node, lang: str = "", ancestors: Ancestors|None = None) -> Work:
	"""子の結果を要求しながらノードを意味正規形へ落とす
	交差型は二項構造と簡約の境界を保ち，合併型の連続部分は最外で１度だけ収集する
	O(n + b + q)（n は対象部分木のノード数，b は結果の文字数，q は Ruby の導入照会の総費用，型演算の子の収集の総数は O(n)）
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		透過要素を除いた正規形ノードの一覧
	"""
	# 独立した呼出の祖先の初期化
	if ancestors is None:
		ancestors = Ancestors()
	# 正規化するノードの分類
	# 制御見出の役割を，ラッパーと文終端の透過より先に確定する
	node_type: str = node.type
	# 対応を求める正規化では，規則が直に正規化した子孫も含め，各ノードの正規形を其のノードの正規化の終わりで記録する
	sources: dict[int, tuple[NormNode, Node|None]]|None = ancestors.facts.sources if ancestors.facts is not None else None
	# 子の正規化より前に確定する形
	for rule in select_rules(ENTRY_PHASE, lang, node_type):
		outcome: Work|list[NormNode]|None = rule(node, lang, ancestors)
		if isinstance(outcome, GeneratorType):
			outcome = yield from outcome
		if outcome is not None:
			# 前段の規則が確定した正規形の返戻
			return record_sources(sources, outcome, node)
	# 空の実引数と冗長な括弧の除去
	named: list[Node] = ancestors.facts.named[node] if ancestors.facts is not None else Node.get_named_children(node)
	for rule in select_rules(NAMED_PHASE, lang, node_type):
		outcome = rule(node, lang, ancestors, named)
		if isinstance(outcome, GeneratorType):
			outcome = yield from outcome
		if outcome is not None:
			# 名前付の子を使う規則が確定した正規形の返戻
			return record_sources(sources, outcome, node)
	# 中間ノードと内容葉の正規形の構築
	out_children: list[NormNode] = yield from normalize_children(node.children, lang, Ancestors(ancestors, node, named))
	for rule in select_rules(EXIT_PHASE, lang, node_type):
		outcome = rule(node, lang, ancestors, out_children)
		if isinstance(outcome, GeneratorType):
			outcome = yield from outcome
		if outcome is not None:
			# 子の正規形を使う規則が確定した正規形の返戻
			return record_sources(sources, outcome, node)
	# 中間ノードはテキスト不要
	# 数値表記は正規化し，内容葉と記号は厳密に保持する
	# HTML の本文の CR は入力の前処理で LF に為る
	text: str|None = (
		None if out_children or node.children else numeric_spelling(node.text) if
		(is_numeric_literal(node_type) or node_type == "real_literal") and
		not (lang in ("cpp", "h") and ancestors and ancestors[-1].type == "user_defined_literal") else
		re.sub(r"\r\n?", "\n", node.text) if lang == "html" and node_type == "text" else node.text if
		is_content_leaf(node_type) else
		re.sub(r"\s+", " ", node.text).strip() if any(char.isalpha() for char in node.text) else node.text
	)
	# 正規形ノードの返戻
	return record_sources(sources, [loop_form(lang, ancestors, node, (node_type, text, tuple(out_children)))], node)

def normalize(node: Node, lang: str = "", ancestors: Ancestors|None = None) -> list[NormNode]:
	"""ノードを意味正規形へ落とす（付随情報は除去，括弧・構造ラッパーは中身を昇格）
	交差型は二項構造と簡約の境界を保ち，合併型の連続部分は最外で１度だけ収集する
	O(n + b + q)（n は対象部分木のノード数，b は結果の文字数，q は Ruby の導入照会の総費用，型演算の子の収集の総数は O(n)）
	引数：
		node: 正規化するノード
		lang: 言語キー
		ancestors: 外側から並べた祖先ノード
	戻値：
		透過要素を除いた正規形ノードの一覧
	"""
	# 独立した呼出の祖先の初期化
	if ancestors is None:
		ancestors = Ancestors()
	# 正規化の作業列の評価
	# 呼出毎に控えを分け，後の編集済の木へ以前の結果を持ち越さない
	if not ancestors:
		ancestors = Ancestors()
		ancestors.set_facts(TreeFacts([node]))
	elif ancestors.facts is None:
		ancestors.get_facts()
	# 明示した作業列に依る正規化の結果の返戻
	return evaluate(normalize_work(node, lang, ancestors))

def forest_sexpr(roots: list[Node], lang: str = "") -> str:
	"""木グループ全体を正準 S 式へ変換する
	ノード数 N・内容文字数 B・マクロの解決費用 P に対して最悪 O(N²+B+P)
	引数：
		roots: 最上位ノードの一覧
		lang: 言語キー
	戻値：
		木グループの正準 S 式
	"""
	# 保護する観測値の収集
	signature: tuple[str, ...] = source_observation_signature(roots, lang) + protected_observation_signature(roots, lang)
	# 構造と，意味の在るソース観測値を合わせた正準形の返戻
	return (
		" ".join(sexpr(norm) for root in roots for norm in normalize(root, lang)) +
		(json.dumps(signature, ensure_ascii=False) if signature else "")
	)

def cpp_semantic_parens(text: str) -> tuple[tuple[str, ...], ...]:
	"""マクロの結合と型の取得・推論を保護する括弧の中身を構文から収集する
	変種のアンカー検査でも，意味比較と同じ所属・型の判定を用いる
	解析・束縛の修復費用 P・ノード数 N・保護する式の総文字数 B に対して O(P+N+B)
	引数：
		text: C++ のソース
	戻値：
		意味を持つ最外の括弧毎の，有意トークンの並び
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗するか，意味を持つ括弧の中身を確認出来ない場合
		ValueError: パーサーの出力が不正な場合
		json.JSONDecodeError: ノード値が不正な場合
		subprocess.TimeoutExpired: パーサーが時間の上限を越える場合
	"""
	# 意味を保護する括弧の収集
	# 式と誤読された宣言子を，意味比較と同じ入力の束縛から確定する
	roots: list[Node] = comparison_roots("cpp", parse_dump(dump_ast(text, "cpp"), text))
	facts: TreeFacts = TreeFacts(roots)
	outer: Ancestors = Ancestors()
	outer.set_facts(facts)
	node: Node
	ancestors: Ancestors
	pending: list[tuple[Node, Ancestors]] = [(root, outer) for root in reversed(roots)]
	found: list[tuple[str, ...]] = []
	while pending:
		node, ancestors = pending.pop()
		if is_paren_wrapper(node.type) and has_semantic_parens(ancestors, node, "cpp"):
			inner: Node|None = facts.inner[node]
			if inner is None:
				raise RuntimeError("semantic parentheses have no inner expression")
			found.append(tuple(token.text for token in cpp_tokens(inner.text, True) if token.kind not in ("comment", "space")))
		context: Ancestors = Ancestors(ancestors, node, facts.named[node])
		pending.extend((child, context) for child in reversed(node.children))
	# 余分な重なりと空白に依存しない保護の記録の返戻
	return tuple(found)

def literal_ranges(text: str, ext: str, code_start: int = 0) -> tuple[dict[int, int], dict[int, int]]:
	"""構文木が読むリテラルの断片と，Ruby の最外のリテラルの開始・終端を返す
	パーサーの本文を原文へ対応付けれない場合は `RuntimeError` を送出する
	解析・木の復元費用 P・ノード数 N・原文の文字数 L に対して O(P+N+L)
	引数：
		text: コメントとコードを区分する原文
		ext: パーサーに渡す言語の拡張子
		code_start: 言語の本文の開始位置（埋込の開始タグの直後等）
	戻値：
		逐語の断片と最外のリテラルの，開始位置から直後の位置へのインデックス
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する，又は構文木を原文へ対応付けれない場合
		ValueError: パーサーの出力が不正な場合
		json.JSONDecodeError: パーサーのノード値が有効な JSON でない場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 原文の範囲を共有する構文木の対応付
	found: dict[int, int] = {}
	if ext in ("css", "scss"):
		_, values = css_value_source(ext, text[code_start:])
		found = { code_start + start: code_start + value[0] for start, value in values.items() if value[1] == "css_url" }
	enclosures: dict[int, int] = {}
	pending: list[tuple[list[Node], bool]] = [(parse_dump(dump_ast(text[code_start:], ext)), False)]
	while pending:
		children: list[Node]
		is_enclosed: bool
		children, is_enclosed = pending.pop()
		for node in children:
			if node.start == node.end:
				continue
			pos: int = code_start + node.start
			if node.start < 0:
				raise RuntimeError(f"AST text does not match its source: {node.type}")
			end: int = code_start + node.end
			if node.type.startswith("embedded:"):
				found[pos] = end
			elif ext in ("css", "scss") and css_url_body(node) is not None:
				head: Node = Node.get_named_children(node)[0]
				start: int = head.start + head.text.rfind(":") + 1
				while start < head.end and text[code_start + start].isspace():
					start += 1
				# 誤読したマップのキーはコードに残し，URL の開始から本文を保護する
				found[code_start + start] = end
			elif (
				node.type in ("jsx_text", "multi_line_string_literal", "raw_string_literal", "regex", "regex_literal") or
				node.type == "string_literal" and ext in ("java", "kt") or
				node.type in ("interpolated_string_expression", "template_string", "verbatim_string_literal") or
				ext == "scss" and node.type == "plain_value" and not node.children or
				node.type in ("delimited_symbol", "string", "string_array", "subshell", "symbol_array") and
				(ext == "rb" or node.text.startswith("%"))
			):
				# 補間のコードと逐語の断片の分離
				if ext == "rb" and not is_enclosed:
					enclosures[pos] = end
				fragment_start: int = pos
				hole_start: int|None = None
				hole_idx: int = 0
				for child_idx, child in enumerate(node.children):
					child_pos: int = code_start + child.start
					child_end: int = code_start + child.end
					# Kotlin の補間はコードとコメントを同じ兄弟列に持つ
					if child.type == "interpolation_expression_start":
						if fragment_start < child_pos:
							found[fragment_start] = child_pos
						hole_start, hole_idx = child_pos, child_idx
					elif child.type == "interpolation_expression_end" and hole_start is not None:
						pending.append((node.children[hole_idx:child_idx + 1], True))
						fragment_start, hole_start = child_end, None
					elif hole_start is None and child.type in ("interpolated_expression", "interpolation", "template_substitution"):
						# 補間の隠れた開始記号は逐語の断片に残し，最初の子からコードとして読む
						code_pos: int = code_start + child.children[0].start if child.children else child_pos
						if fragment_start < code_pos:
							found[fragment_start] = code_pos
						pending.append(([child], True))
						fragment_start = child_end
				if fragment_start < end:
					found[fragment_start] = end
			else:
				pending.append((node.children, is_enclosed))
	# リテラル区間のインデックスの返戻
	return found, enclosures

# 検証ツールが仕様から定めるドキュメントの項目と説明対象
DocItem: TypeAlias = tuple[str, str, tuple[str, ...]]

def normalized_sort_key(node: NormNode) -> tuple[str, str]:
	"""同じ正規形を大小文字の比較用と綴りの比較用へ共有する
	正規形のノード数 N・出力文字数 B に対して O(N+B)
	引数：
		node: 並べ替える正規形のノード
	戻値：
		大小文字を区別しない比較名と元の綴り
	"""
	# 比較名の生成
	text: str = sexpr(node)
	# 比較の優先順に並べたキーの返戻
	return text.lower(), text

def sorted_named_imports(norm: NormNode, lang: str) -> NormNode:
	"""正規形の中の名前付インポート指定子を，順序に依らない比較の為に並べる
	正規形のノード数 N・出力文字数 B に対して O(N+B log(N+1))
	引数：
		norm: 見出の正規形
		lang: 言語名
	戻値：
		指定子を比較の順に並べた正規形
	"""
	# 指定子の並替（指定子を持つのはインポートの宣言の中の並びだけで，深い式へは降りない）
	kind: str
	text: str|None
	children: tuple[NormNode, ...]
	kind, text, children = norm
	if kind in SPECIFIER_LIST_HOSTS:
		children = tuple(sorted_named_imports(child, lang) for child in children)
	elif kind == SPECIFIER_LISTS.get(lang):
		children = tuple(sorted((sorted_named_imports(child, lang) for child in children), key=normalized_sort_key))
	# 指定子を並べた正規形の返戻
	return kind, text, children

class DocIndex:
	"""原文の範囲・直接の所有者・配置枠を，入力の世代毎に共有する
	所有者の対応は親の番号とローカルの見出の組を共有し，全祖先を展開しない
	ノードとコメント候補の総数 N・原文量 B・共有する観測の文字数 H に対し，構築は O(N log(N+1)+B)，保持量は O(N+B+H)
	"""

	def header(self: DocIndex, node: Node) -> str:
		"""本体を除いたローカルの見出を１度だけ正規化する
		見出の正規化費用 H に対して O(H)，再利用は O(1)
		引数：
			self: 同じ世代のドキュメント観測
			node: 説明対象の定義
		戻値：
			本体とコメントに依らない見出
		"""
		# ローカルの見出の取得
		if node not in self.headers:
			header: Node = Node("", node.kind, node.type)
			# `let` から `const` への変換（整形仕様 6.3）は構造の照合で確かめる為，説明対象の宣言を其の語で区別しない
			header.children: list[Node] = [] if node.type == "source_file" else [
				child for child in node.children if child.field != "body" and child.type not in DOC_BODIES and
				not (not child.children and child.text in ("end", "}")) and
				not (node.type == "lexical_declaration" and child.kind == "U" and child.text in ("const", "let"))
			]
			# 初期化子の中の関数・ラムダの本体も見出から除き，本体の正規化で説明対象を変えない
			copies: dict[int, Node] = {}
			pending: list[Node] = [header]
			while pending:
				part: Node = pending.pop()
				for idx, child in enumerate(part.children):
					if not child.children:
						continue
					inner: list[Node] = [item for item in child.children if item.field != "body" and item.type not in DOC_BODIES]
					if len(inner) != len(child.children) and child.type in ("intersection_type", "union_type"):
						# 本体を除いた型の項の区切は，省略出来る先頭の区切と区別出来ない為に見出へ含めない
						inner = [item for item in inner if item.kind == "N"]
					if len(inner) != len(child.children) or any(item.children for item in inner):
						if id(child) not in copies:
							copy: Node = Node("", child.kind, child.type)
							copy.source, copy.start, copy.end, copy.field = child.source, child.start, child.end, child.field
							copy.children: list[Node] = inner
							copies[id(child)] = copy
						part.children[idx] = copies[id(child)]
						pending.append(copies[id(child)])
			# 基底型の修飾子の並替（整形仕様 6.7）は，構造の照合と同じく説明対象の宣言を変えない
			norms: list[NormNode] = [sorted_base_qualifiers(norm) for norm in normalize(header, self.lang)]
			if self.lang in SPECIFIER_LISTS:
				# 名前付インポート指定子の並替（整形仕様 6.7）は，説明対象のインポートの宣言を変えない
				norms = [sorted_named_imports(norm, self.lang) for norm in norms]
			self.headers[node] = " ".join(sexpr(norm) for norm in norms)
		# 共有するローカルの見出の返戻
		return self.headers[node]

	def identify(self: DocIndex) -> None:
		"""直接の親と見出から，入力と候補に共通の所有者番号を割り当てる
		定義数 D・見出の正規化費用の総和 H に対して O(D+H)
		引数：
			self: 同じ世代のドキュメント観測
		"""
		# 所有者番号の取得
		if self.owner_ids or not self.comments:
			# 既存の番号又はコメント無の木の早期返戻
			return
		counts: Counter[tuple[int, str]] = Counter()
		part_ids: dict[tuple[int, int], int] = {}
		for node in self.definitions:
			parent: int = self.owner_ids.get(self.owners[node], 0)
			# 宣言の中の定義は，宣言の分割・統合に依らず其の宣言子を所有者とする（整形仕様 8.2）
			if (owner := self.owners[node]) is not None and owner.type in ("lexical_declaration", "variable_declaration"):
				parts: list[Node] = [child for child in owner.children if child.type == "variable_declarator"]
				if (part := next((child for child in parts if child.start <= node.start and node.end <= child.end), None)) is not None:
					if (id(owner), id(part)) not in part_ids:
						variant: Node = Node("", owner.kind, owner.type)
						variant.start, variant.end = owner.start, owner.end
						variant.children: list[Node] = [
							child for child in owner.children if child.type not in ("variable_declarator", ",") or child is part
						]
						part_identity: tuple[int, str] = self.owner_ids.get(self.owners[owner], 0), "part:" + self.header(variant)
						counts[part_identity] += 1
						part_ids[id(owner), id(part)] = self.identities.setdefault((*part_identity, counts[part_identity]), len(self.identities) + 1)
					parent = part_ids[id(owner), id(part)]
			self.parent_ids[node] = parent
			identity: tuple[int, str] = parent, self.header(node)
			counts[identity] += 1
			occurrence: int = counts[identity]
			self.work["owner_links"] += 1
			self.occurrences[node] = occurrence
			self.owner_ids[node] = self.identities.setdefault((parent, identity[1], occurrence), len(self.identities) + 1)
		# 終了
		return

	def visibility_head(self: DocIndex, target: Node) -> Node|None:
		"""定義を実引数に取る呼出の内，定義の一部と為る物を含めた頭を返す（整形仕様 2.6, 8.4）
		呼出の名前が実引数の定義の可視性を変える語 (`VISIBILITY_CALLS`) で，実引数の名前付の子が定義又は同じく定義の一部と為る呼出の１つだけの物を，可視性の修飾と同じく定義の一部とする
		初回はノード数 N に対して O(N)，以降 O(1)
		引数：
			self: 同じ世代のドキュメント観測
			target: 説明対象の定義
		戻値：
			定義の一部と為る最も外の呼出（無ければ定義自身）
			其の他の呼出の実引数の定義は，通常の文の一部の為 `None`
		"""
		# 構文木を１度だけ辿り，親の対応から定義毎の頭を求める
		if self.visibility_heads is None:
			self.visibility_heads = {}
			words: frozenset[str] = VISIBILITY_CALLS.get(self.lang, frozenset())
			kinds: frozenset[str] = DOC_DEFINITIONS | DOC_DEFINITION_EXTRAS.get(self.lang, frozenset())
			parents: dict[Node, Node] = {}
			order: list[Node] = []
			pending: list[Node] = list(self.roots)
			while pending:
				node: Node = pending.pop()
				order.append(node)
				for child in node.children:
					parents[child] = node
					pending.append(child)
			# 定義の一部と為る呼出毎の，其の呼出が包む定義（子から親へ求める）
			wrapped: dict[Node, Node] = {}
			for node in reversed(order):
				name: Node|None = next((child for child in node.children if child.field in ("function", "method")), None)
				args: Node|None = next((child for child in node.children if child.field == "arguments"), None)
				if name is None or args is None or name.text not in words:
					continue
				inner: list[Node] = Node.get_named_children(args)
				if len(inner) == 1 and (inner[0].type in kinds or inner[0] in wrapped):
					wrapped[node] = wrapped.get(inner[0], inner[0])
			for node in order:
				if node.type not in kinds:
					continue
				head: Node = node
				while (parent := parents.get(head)) is not None and parent.field == "arguments" and parents.get(parent) in wrapped:
					head = parents[parent]
				# 定義の一部と為らない呼出の実引数の定義は，通常の文の一部
				parent = parents.get(head)
				is_argument: bool = (
					parent is not None and parent.field == "arguments" and parent in parents and
					any(child.field in ("function", "method") for child in parents[parent].children)
				)
				self.visibility_heads[node] = None if is_argument else head
		# 定義の頭の返戻
		return self.visibility_heads.get(target, target)

	def following(self: DocIndex, end: int) -> Node|None:
		"""コメントの後続宣言を位置のインデックスから返す
		宣言数 D に対して O(log(D+1))
		引数：
			self: 同じ世代のドキュメント観測
			end: コメントの終端
		戻値：
			後続する最初の宣言
			無ければ `None`
		"""
		# 後続する宣言の検索
		self.work["definition_queries"] += 1
		idx: int = bisect_left(self.starts, end)
		# 位置に対応する後続宣言の返戻
		return self.ordered_definitions[idx] if idx < len(self.starts) else None

	def __init__(self: DocIndex, lang: str, roots: list[Node], identities: dict[tuple[int, str, int], int]|None = None) -> None:
		"""１度の木の走査と位置のインデックスから，コメントの所属を求める
		ノードとコメント候補の総数 N・原文量 B に対して O(N log(N+1)+B)
		引数：
			self: 初期化するドキュメント観測
			lang: 入力の言語
			roots: 原文範囲を持つ構文木
			identities: 入力と候補で共有する所有者の対応表
		"""
		# コメントの所属の初期化
		self.work: Counter[str] = Counter()
		self.lang: str = lang
		self.roots: list[Node] = roots
		self.identities: dict[tuple[int, str, int], int] = identities if identities is not None else {}
		self.definitions: list[Node] = []
		self.comments: list[Node] = []
		self.decorators: list[Node] = []
		self.frames: list[Node] = []
		self.opaque_frames: set[Node] = set()
		self.owners: dict[Node, Node|None] = {}
		self.frame_of: dict[Node, Node|None] = {}
		self.container_of: dict[Node, Node|None] = {}
		self.template_of: dict[Node, Node|None] = {}
		self.template_targets: dict[Node, Node] = {}
		template_parents: dict[Node, Node|None] = {}
		self.body_of: dict[Node, Node|None] = {}
		self.headers: dict[Node, str] = {}
		self.parts: dict[Node, tuple[list[Node], list[int]]] = {}
		self.variant_sources: dict[Node, Node] = {} # 宣言子毎の説明対象から元の宣言への対応
		self.parent_ids: dict[Node, int] = {} # 定義毎の所有者の番号（宣言の中の定義は其の宣言子の番号）
		self.parameter_bindings: dict[Node, dict[tuple[str, str], int]] = {}
		self.targets: dict[str, Node] = {}
		self.owner_ids: dict[Node, int] = {}
		self.occurrences: dict[Node, int] = {}
		self.records: tuple[dict[str, list[DocItem]], set[str]]|None = None
		self.ordinary: Counter[str]|None = None
		self.merged_body_comments: set[Node] = set()
		# 定義毎の可視性を変える呼出を含む頭（初めて調べる時に求める）
		self.visibility_heads: dict[Node, Node|None]|None = None
		# 同期が前のドキュメントの説明へ統合する通常コメント（同期の後の種別でドキュメントと同じ単位，整形仕様 8.3，8.4）
		self.merged_plain_comments: set[Node] = set()
		self.members: dict[
			bool,
			tuple[dict[str, list[tuple[str, ...]]], dict[str, list[tuple[str, ...]]], dict[str, list[int]], dict[str, tuple[int, int]]]
		] = {}
		kinds: frozenset[str] = DOC_DEFINITIONS | DOC_DEFINITION_EXTRAS.get(lang, frozenset())
		pending: list[tuple[Node, Node|None, Node|None, Node|None, Node|None]] = [
			(root, None, None, None, None) for root in reversed(roots)
		]
		node: Node
		owner: Node|None
		frame: Node|None
		container: Node|None
		template: Node|None
		while pending:
			node, owner, frame, container, template = pending.pop()
			has_rebound_empty_method(node)
			self.work["nodes"] += 1
			self.owners[node] = owner
			self.frame_of[node] = frame
			self.container_of[node] = container
			self.template_of[node] = template
			if node.kind == "N" and node.type in kinds:
				self.definitions.append(node)
				if template is not None:
					self.template_targets.setdefault(template, node)
				self.body_of[node] = (
					node if
					node.type == "source_file" else
					next((child for child in node.children if child.field == "body" or child.type in DOC_BODIES), None)
				)
				if self.body_of[node] is None:
					# 型指定等のラッパーを介する本体も，別の宣言へ降りずに取得する
					body_pending: list[Node] = list(reversed(node.children))
					while body_pending:
						body_candidate: Node = body_pending.pop()
						if body_candidate.type in DOC_BODIES:
							self.body_of[node] = body_candidate
							break
						if body_candidate.type not in kinds and not is_comment(body_candidate.type):
							body_pending.extend(reversed(body_candidate.children))
				owner = node
			if node.type in DOC_FRAMES and (node.type != "macro_invocation" or frame is None or frame.type != "expression_statement"):
				self.frames.append(node)
				frame = node
				container = None
			if node.type in DOC_BODIES:
				# 値の中の関数の本体等のコメントは，外側の値のメンバーの間に無い
				container = None
			if lang == "rust" and node.type in RUST_TOKEN_TREES and frame is not None:
				self.opaque_frames.add(frame)
			if node.type in DOC_CONTAINERS:
				container = node
			if node.type == "template_declaration":
				template_parents[node] = template
				template = node
			if node.type == "decorator":
				self.decorators.append(node)
			if is_comment(node.type):
				self.comments.append(node)
			else:
				pending.extend((child, owner, frame, container, template) for child in reversed(node.children))
		# ネストしたラッパーの定義も，外側の見出へ１度だけ共有する
		for wrapper, outer in reversed(template_parents.items()):
			if outer is not None and wrapper in self.template_targets:
				self.template_targets.setdefault(outer, self.template_targets[wrapper])
		# 葉の範囲と既存コメントを並べ，未投影の囲みだけを位置で収集する
		self.source: str = roots[0].source or roots[0].text if roots else ""
		ranges: list[tuple[int, int]] = sorted((node.start, node.end) for node, _, _ in source_leaves(roots) if node.end > node.start)
		starts: list[int] = [begin for begin, _ in ranges]
		ends: list[int] = []
		for _, end in ranges:
			ends.append(max(end, ends[-1] if ends else 0))
		block_begin: int = 0
		while True:
			self.work["block_searches"] += 1
			block_start: int = self.source.find("/*", block_begin)
			if block_start < 0:
				break
			self.work["block_searches"] += 1
			block_end: int = self.source.find("*/", block_start + 2)
			if block_end < 0:
				break
			# 閉記号の無い開始列でも，同じ接尾部を検索し直さない
			block_begin = block_end + 2
			self.work["range_queries"] += 1
			idx: int = bisect_right(starts, block_start) - 1
			if -1 < idx and block_start < ends[idx]:
				continue
			comment: Node = Node("", "N", "comment")
			comment.source, comment.start, comment.end = self.source, block_start, block_begin
			self.comments.append(comment)
		self.comments.sort(key=lambda node: node.start)
		self.ordered_definitions: list[Node] = sorted(self.definitions, key=lambda node: (node.start, -node.end))
		self.starts: list[int] = [node.start for node in self.ordered_definitions]
		self.containing: dict[Node, Node|None] = {}
		active: list[Node] = []
		pos: int = 0
		for comment in self.comments:
			while pos < len(self.ordered_definitions) and self.starts[pos] < comment.start:
				node = self.ordered_definitions[pos]
				while active and active[-1].end <= node.start:
					active.pop()
				active.append(node)
				pos += 1
			while active and active[-1].end < comment.end:
				active.pop()
			self.containing[comment] = active[-1] if active else None
			# 型仮引数の中の説明も，ラッパーを所有する定義の見出へ含める
			if (
				(wrapped := self.template_targets.get(self.template_of.get(comment))) is not None and
				(body := self.body_of.get(wrapped)) is not None and comment.end <= body.start
			):
				self.containing[comment] = wrapped
		masked: list[str] = list(self.source)
		for comment in self.comments:
			masked[comment.start:comment.end] = ["\n" if char == "\n" else " " for char in self.source[comment.start:comment.end]]
		self.code: str = "".join(masked)
		self.code_positions: list[int] = [idx for idx, char in enumerate(self.code) if not char.isspace()]
		self.line_positions: list[int] = [idx for idx, char in enumerate(self.code) if char not in " \t\r\n\ufeff"]
		self.newlines: list[int] = [idx for idx, char in enumerate(self.source) if char == "\n"]
		self.ordered_frames: list[Node] = sorted(self.frames, key=lambda node: (node.start, -node.end))
		self.frame_starts: list[int] = [node.start for node in self.ordered_frames]
		self.finished_frames: list[Node] = sorted(self.frames, key=lambda node: (node.end, node.start))
		self.frame_ends: list[int] = [node.end for node in self.finished_frames]
		self.decorator_starts: list[int] = [node.start for node in self.decorators]
		# 終了
		return

def doc_name(text: str) -> str:
	"""引用・接頭辞・文字参照を除き，説明対象の比較名を返す
	名前の文字数 B に対して O(B)
	引数：
		text: ドキュメント又はシグネチャの名前
	戻値：
		比較用の名前
	"""
	# 説明対象の名前の正規化
	text = text.strip().strip("`")
	text = re.sub(r"^(?:r#|@|\\uFEFF)", "", text)
	text = re.sub(
		r"\\u(?:\{([0-9a-fA-F]+)\}|([0-9a-fA-F]{4}))|\\U([0-9a-fA-F]{8})",
		lambda match: chr(int(next(value for value in match.groups() if value), 16)),
		text
	)
	# 綴りの装飾を除いた比較名の返戻
	return text

def doc_sexpr_end(text: str, start: int) -> int:
	"""正規形の引用値と記号の型名を区別して，１つのノードの終端を返す
	正規形の文字数 B に対して O(B)
	引数：
		text: 見出の正規形
		start: ノードの開始位置
	戻値：
		ノードの閉じの直後
	"""
	# 正規形のノードの終端の走査
	depth: int = 0
	pos: int = start
	while pos < len(text):
		char: str = text[pos]
		if char == "(":
			depth += 1
			pos += 1
			if pos < len(text) and text[pos] in "()":
				pos += 1
			else:
				while pos < len(text) and not text[pos].isspace() and text[pos] != ")":
					pos += 1
			continue
		if char in "\"'" and pos and text[pos - 1].isspace():
			quote: str = char
			pos += 1
			while pos < len(text):
				if text[pos] == "\\":
					pos += 2
				elif text[pos] == quote:
					pos += 1
					break
				else:
					pos += 1
			continue
		if char == ")":
			depth -= 1
			if not depth:
				# 原文範囲に対応する正規形の終端の返戻
				return pos + 1
		pos += 1
	# 不完の正規形の終端の返戻
	return len(text)

def doc_description(text: str, lang: str = "", *, is_document: bool) -> tuple[str, ...]:
	"""仕様の本文正規化だけを適用し，説明の出現順とコードを保つ
	本文の文字数 B に対して O(B)
	引数：
		text: 記法とタグの見出を除いた説明
		lang: ドキュメント形式の言語（通常コメントと値は空文字列）
		is_document: ドキュメントとして読む本文か（ドキュメントだけタグを読み，通常コメントの `<`, `>` は本文の字とする，整形仕様 8.3.3, 8.3.4），漏れを防ぐ為に既定値を持たない
	戻値：
		論理行の説明キー
	"""
	# 説明の論理行の収集
	from verify_case_variants import (
		comment_character_kind,
		comment_enclosures,
		comment_pairs,
		logical_lines,
		reference_reading,
		strip_leading_separators
	)
	found: list[str] = []
	ordinary: list[str] = []
	is_code: bool = False
	fence: str = ""
	def flush() -> None:
		"""通常の説明だけを文境界と文字種の規則で照合形へ移す
		未処理の本文量 B に対して O(B)
		"""
		# 保留した説明の反映
		logical: list[str] = (
			logical_lines("\n".join(ordinary), reads_tags=is_document, references=reference_reading(lang) if is_document else "")
		)
		for line in logical:
			_, protected = comment_enclosures(line)
			closes: set[int] = comment_pairs(line)[1]
			parts: list[str] = []
			# 前の一区切に全角の字が在るか
			is_wide: bool = False
			for pos, char in enumerate(line):
				is_wide = char not in ",，、:：;；" and (is_wide or comment_character_kind(char)[0])
				if protected[pos]:
					parts.append(char)
					continue
				if char.isspace():
					left_pos: int = pos - 1
					while -1 < left_pos and category(line[left_pos]).startswith("M"):
						left_pos -= 1
					left: str = line[left_pos] if -1 < left_pos else ""
					right: str = line[pos + 1] if pos + 1 < len(line) else ""
					# 疑問符・感嘆符から始まる連なりは，直後の字が ASCII の英数字・`_` でなければ区切子で，其の前に空白を置かない（整形仕様 8.3.2）
					run_end: int = pos + 1
					while right in ("?", "!") and run_end < len(line) and (line[run_end].isspace() or line[run_end] in ",，、:：;；?？!！"):
						run_end += 1
					is_mark: bool = right in ("?", "!") and re.match(r"[A-Za-z0-9_]", line[run_end:run_end + 1]) is None
					if left and right and not (
						comment_character_kind(left)[0] or comment_character_kind(right)[0] or is_mark or left in ",，、:：;；([{（［｛" or
						right in ",，、:：;；)]}）］｝"
					):
						parts.append(" ")
				else:
					parts.append(char.translate(str.maketrans("，、：；？！（）［］｛｝＜＞／－＋＝＆", ",,:;?!()[]{}<>/-+=&")))
					# 半角の語の前の，区切子とする疑問符・感嘆符（全角の物と，前の一区切に全角の字の在る物）の後ろには，規約が定める空白を補う（整形仕様 8.3.2）
					next_pos: int = pos + 1
					while char in "？！" and next_pos < len(line) and line[next_pos].isspace():
						next_pos += 1
					if (
						(char in "？！" or char in "?!" and is_wide and not line[next_pos:next_pos + 1].isspace()) and next_pos < len(line) and
						next_pos not in closes and line[next_pos] not in ".。．,，、:：;；?？!！" and not comment_character_kind(line[next_pos])[0]
					):
						parts.append(" ")
			found.append("".join(parts))
		ordinary.clear()
		# 終了
		return
	def fence_mark(line: str) -> re.Match[str]|None:
		"""行頭の囲みのコード例の区切を読む
		行の文字数 B に対して O(B)
		引数：
			line: 行頭の空白を除いた行
		戻値：
			区切の字の並び（区切でなければ `None`）
		"""
		# 同じ行で閉じる逆引用符の並びは囲みでなく行内のコードである
		mark: re.Match[str]|None = re.match(r"(`{3,}|~{3,})", line)
		# 区切の返戻
		return None if mark and mark[1][0] == "`" and "`" in line[mark.end():] else mark
	for line in text.splitlines():
		stripped: str = line.strip()
		# 開いたコード例の外の入力の論理行は，頭の区切子の除去の後の形で読む（整形仕様 8.3.2）
		if not is_code and not fence:
			stripped = strip_leading_separators(stripped) or stripped
			# 文区切で行頭に出る囲みのコード例の開きは，其の後の行の読みを変える
			parts: list[str] = logical_lines(stripped, reads_tags=is_document) if re.search(r".(?:`{3}|~{3})", stripped) else []
			if opener := next((idx for idx, part in enumerate(parts) if idx and fence_mark(part)), 0):
				ordinary.extend(parts[:opener])
				stripped = stripped[stripped.find(fence_mark(parts[opener])[1], 1):]
		mark: re.Match[str]|None = fence_mark(stripped)
		# Javadoc の `@code` は行内タグだけで，行頭でもコード例の囲みでない
		if mark or lang != "java" and re.match(r"[@\\]code\b", stripped):
			flush()
			if mark:
				fence = "" if fence and stripped.startswith(fence) else mark[1]
			else:
				is_code = is_code_example_open(stripped, False)
			found.append(stripped)
		elif is_code or fence:
			# コード例は文正規化へ渡さず，内容の無い行は出力しない（整形仕様 8.3）
			if stripped:
				found.append(stripped)
			is_code = is_code and is_code_example_open(stripped, True)
		else:
			ordinary.append(line)
	flush()
	# C 系の前のメンバーのドキュメントの頭 `<`（後に空白か行末が続き，`<reference` 等のタグと区別する）は記号の一部であり，文毎に分けた各論理行も同じ頭を継ぐ（本文が `<` で始まる文も頭を継ぎ，自身の記号で始まる積んだ記録は除く，整形仕様 8.5）
	if lang in ("c", "cpp", "h") and found and (found[0] == "<" or found[0].startswith("< ")):
		found[1:] = [line if re.match(r"//[/!]<", line) else "< " + line for line in found[1:]]
	# 空白の文字種と記号の表記だけを揃え，語・読点・コードを保った説明の返戻
	return tuple(found)

def is_inline_code_open(text: str) -> bool:
	"""行内の {@code から行末迄の波括弧が其の行で閉じないか調べる
	行の文字数 B に対して O(B)
	引数：
		text: ドキュメントの１行
	戻値：
		閉じない行内のコードが在れば真
	"""
	# ネストした波括弧の数え上げ
	depth: int = 0
	for char in text[text.index("{@code"):]:
		if char == "{":
			depth += 1
		elif char == "}" and depth:
			depth -= 1
	# 行末迄閉じない波括弧の有無の返戻
	return bool(depth)

def php_doc_type_end(text: str) -> int:
	"""PHPDoc のタグの先頭の型の終端を，括弧の中の空白を型に含めて返す
	型の文字数 B に対して O(B)
	引数：
		text: タグ名の後の本文
	戻値：
		型の直後の位置（型が無ければ０）
	"""
	# 括弧の深さを保った型の走査
	depth: int = 0
	for pos, char in enumerate(text):
		if char in "<({[":
			depth += 1
		elif char in ">)}]" and depth:
			depth -= 1
		elif (
			char.isspace() and not depth and not text[:pos].rstrip().endswith((":", "|", "&")) and
			not re.match(r"\s*(?:[:|]|&(?![&$.]))", text[pos:])
		):
			# 深さ０の空白で終わる型の終端の返戻（呼出可能型の戻値 `): void` と合併・交差の区切の前後の空白は型の一部，`&$x` の参照の記号は名前の側）
			return pos
	# 本文の終端迄の型の終端の返戻
	return len(text) if not depth else 0

# 段落を取らず，同じ行の引数だけを持つ Doxygen の命令（後続の行は通常の説明）
DOXYGEN_LINE_COMMANDS: frozenset[str] = frozenset(
	(
		"callergraph",
		"callgraph",
		"cond",
		"endcond",
		"endinternal",
		"hidecallergraph",
		"hidecallgraph",
		"hideinitializer",
		"nosubgrouping",
		"private",
		"privatesection",
		"protected",
		"protectedsection",
		"public",
		"publicsection",
		"pure",
		"showinitializer",
		"static"
	)
)

def doc_items(lang: str, body: str, merged: list[str]|None = None, names: frozenset[str] = frozenset()) -> list[DocItem]:
	"""記法から独立した説明項目を，境界・引用・コード例を保って読む
	括弧・クォートの対応は説明と各項目を夫々１つの本文として決める（整形仕様 8.3）
	本文の文字数 B と項目の数 I に対して O(B+I)
	引数：
		lang: 同義タグと採用形式を決める言語
		body: １つのドキュメントの本文
		merged: 同期が説明（最初の項目の前）へ統合する通常コメントの本文
		names: 説明対象の仮引数名（Swift のインデントの無いネストした行の読取に使う）
	戻値：
		原文順の説明項目
	"""
	# XML のコメントと CDATA の中の字を除いた本文で探す，最初の開始・終了の対の概要の要素の終わり
	summary_end: int = (
		re.sub(r"<!--.*?-->|<!\[CDATA\[.*?\]\]>", lambda match: " " * len(match[0]), body, flags=re.S).find("</summary>") if
		merged and lang == "csharp" else
		-1
	)
	if summary_end > -1:
		# XML の最初の対の概要の要素の終わりの前へ統合した本文の項目の返戻
		return doc_items(lang, body[:summary_end] + "\n" + "\n".join(merged) + body[summary_end:], names=names)
	if merged:
		# 最初の項目の行
		lines: list[str] = body.split("\n")
		first: int = len(lines)
		first_start: int|None = doc_item_spans(lang, body, names)[1]
		if first_start is not None:
			first = body.count("\n", 0, first_start)
		# 同期の後の本文（統合した通常コメントを説明の後・最初の項目の前へ置いた物）の項目の返戻
		return doc_items(lang, "\n".join(lines[:first] + merged + lines[first:]), names=names)
	# 正規化の後の本文（文区切で行の先頭に来たタグを其の行の頭とする）で読んだ項目の説明の返戻
	return [
		(kind, name, description) for kind, name, description, _ in doc_item_spans(lang, split_tag_sentences(lang, body), names)[0]
	]

def is_xml_content(text: str) -> bool:
	"""本文を字を変えずに XML の要素の内容とした時に整形式か調べる（整形仕様 8.4 の C# の統合の条件）
	本文の文字数 B に対して O(B)
	引数：
		text: 通常コメントの本文
	戻値：
		整形式なら真
	"""
	try:
		ElementTree.fromstring("<summary>" + text + "</summary>")
	except ElementTree.ParseError:
		# 整形式でない事の返戻
		return False
	# 整形式である事の返戻
	return True

def split_tag_sentences(lang: str, body: str) -> str:
	"""文区切で行の先頭に来る項目の記法を，其の論理行の頭へ分ける（整形仕様 8.3, 8.4 の正規化の後の読み）
	本文の文字数 B に対して O(B)
	引数：
		lang: ドキュメント形式の言語
		body: １つのドキュメントの本文
	戻値：
		項目の記法の前で論理行を分けた本文
	"""
	from verify_case_variants import LEADING_SEPARATORS, logical_lines
	marks: str = { "c": "@\\", "cpp": "@\\", "h": "@\\", "rust": "#", "swift": "-" }.get(lang, "@")
	found: list[str] = []
	fence: str = ""
	for line in body.split("\n"):
		text: str = line.strip()
		if mark := re.match(r"(`{3,}|~{3,})", text):
			fence = "" if fence and text.startswith(fence) else mark[1]
		if (
			fence or mark or
			not re.search(r"(?:[.!?]\s+|[。．！？]\s*)[" + re.escape(LEADING_SEPARATORS) + r"\s　]*[" + re.escape(marks) + r"]", line)
		):
			found.append(line)
			continue
		found.extend(logical_lines(line, True))
	# 分けた本文の返戻
	return "\n".join(found)

def doc_item_spans(
	lang: str,
	body: str,
	names: frozenset[str] = frozenset(),
	should_keep_empty: bool = False
) -> tuple[list[tuple[str, str, tuple[str, ...], int]], int|None]:
	"""記法から独立した説明項目と，其の説明が本文で始まる位置と，最初の概要でない項目の行の始まりを返す
	括弧・クォートの対応は説明と各項目（仮引数・戻値・型仮引数・概要等の語彙の項目を始めるタグで区切る）を夫々１つの本文として決め，同じ本文の中で項目の外に開いて居る囲みを其の項目の説明の前後へ補って読む（整形仕様 8.3）
	本文の文字数 B と項目の数 I に対して O(B+I)
	引数：
		lang: 同義タグと採用形式を決める言語
		body: １つのドキュメントの本文
		names: 説明対象の仮引数名（Swift のインデントの無いネストした行の読取に使う）
		should_keep_empty: 説明の無い項目（補完の骨格）も返すか
	戻値：
		原文順の説明項目と説明の始まりの組の一覧と，最初の概要でない項目の行の始まり（無ければ `None`）
	"""
	# 説明項目の記法の解析
	# C# の形式は XML で，要素を持たない本文も XML として読み，`@` 等で始まる行を項目と読まない（整形仕様 8.4）
	# XML は標準のパーサーで引用内の終端と文字参照を１度読む
	if lang == "csharp":
		try:
			root: ElementTree.Element = ElementTree.fromstring("<doc>" + body + "</doc>")
		except ElementTree.ParseError:
			# 整形式の XML でない本文は，製品が文字参照へ変える説明文と同じく本文として読んだ項目の返戻
			return [("summary", "", doc_description(body, lang, is_document=True), 0)], None
		def xml_description(element: ElementTree.Element) -> tuple[str, ...]:
			"""XML の内容・参照先・コード例を構造毎に独立して読む
			要素の文字数 B と子孫数 N に対して O(B+N)
			引数：
				element: 開始・終了と属性を解析済の説明要素
			戻値：
				参照の属性とコードを保持した説明の列
			"""
			# タグを跨ぐ引用も同じ本文で読み，参照とコードは不透明な値で保持
			fragments: list[str] = []
			values: list[str] = []
			pending: list[ElementTree.Element|str] = [element]
			while pending:
				part: ElementTree.Element|str = pending.pop()
				if isinstance(part, str):
					fragments.append(part)
					continue
				if part.tag in ("code", "pre", "programlisting"):
					fragments.append("\0" + str(len(values)) + "\0")
					values.append(repr(tuple(line.strip() for line in "".join(part.itertext()).splitlines() if line.strip())))
					continue
				pieces: list[ElementTree.Element|str] = [part.text or ""]
				for child in part:
					begin: str = "\0" + str(len(values)) + "\0"
					values.append("\0xml:" + child.tag + repr(sorted(child.attrib.items())))
					end: str = "\0" + str(len(values)) + "\0"
					values.append("\0/xml:" + child.tag)
					pieces.extend((begin, child, end, child.tail or ""))
				pending.extend(reversed(pieces))
			# 本文だけを正規化し，タグ・属性・コードを復元した説明の返戻
			return tuple(
				re.sub(r"\0([0-9]+)\0", lambda match: values[int(match[1])], line) for line in
				doc_description("".join(fragments), is_document=True)
			)
		items: list[DocItem] = []
		if root.text and root.text.strip():
			items.append(("summary", "", doc_description(root.text, is_document=True)))
		for element in root:
			kind: str = { "param": "param", "returns": "return", "summary": "summary", "typeparam": "typeparam" }.get(
				element.tag,
				"xml:" + element.tag
			)
			name: str = doc_name(element.attrib.get("name", ""))
			# 内部の参照・コードの構造と属性も説明の一部として保持する（其の他の要素の本文も説明文と同じ正規化で読む）
			description: tuple[str, ...] = xml_description(element)
			if kind.startswith("xml:") and not description:
				# 内容の無い要素は名前と属性だけで表し，中の空白と後続の本文（要素の外の本文として別に読む）を含めない
				description = ElementTree.tostring(ElementTree.Element(element.tag, element.attrib), encoding="unicode"),
			if description or should_keep_empty:
				attributes: tuple[tuple[str, str], ...] = tuple(sorted((key, value) for key, value in element.attrib.items() if key != "name"))
				items.append((kind, name + ("\0" + repr(attributes) if attributes else ""), description))
			if element.tail and element.tail.strip():
				items.append(("summary", "", doc_description(element.tail, is_document=True)))
		# XML の説明項目の返戻
		return [(*item, 0) for item in items], next((0 for item in items if item[0] != "summary"), None)
	# 本文毎に対応した開記号の閉記号を，開いた順に積む（対応した囲みはネストする，対応は項目を読んだ後に決める）
	from verify_case_variants import comment_pairs, SENTENCE_BRACKETS
	opens: set[int] = set()
	closes: set[int] = set()
	pending: list[str] = []
	cursor: int = 0
	def open_at(pos: int) -> list[str]:
		"""本文の位置の前で開いて居る，本文全体で対応した開記号の閉記号を返す（位置は呼出毎に後ろへ進む）
		前の呼出からの文字数 M に対して O(M)
		引数：
			pos: 本文の位置
		戻値：
			外側から順の閉記号
		"""
		nonlocal cursor
		for at in range(cursor, pos):
			if at in opens:
				pending.append(SENTENCE_BRACKETS.get(body[at], body[at]))
			elif at in closes and pending:
				pending.pop()
		cursor = max(cursor, pos)
		# 開いて居る囲みの閉記号の返戻
		return list(pending)
	spans: list[tuple[str, str, tuple[str, ...], int]] = []
	line_starts: list[int] = [0]
	for line in body.split("\n"):
		line_starts.append(line_starts[-1] + len(line) + 1)
	# 項目の説明の始まり・終わり
	item_start: int = 0
	item_end: int = 0
	def describe(text: str, item_start: int, item_end: int) -> tuple[str, ...]:
		"""項目の説明を，項目の外で開いて居る囲みを前後の行へ補って読む
		説明の文字数 B に対して O(B)
		引数：
			text: 項目の説明
			item_start: 説明の始まり
			item_end: 説明の終わり
		戻値：
			論理行の説明キー
		"""
		before: list[str] = open_at(item_start)
		after: list[str] = open_at(item_end)
		if not before and not after:
			# 項目の中で閉じる説明の返戻
			return doc_description(text, lang, is_document=True)
		openers: dict[str, str] = { closer: opener for opener, closer in SENTENCE_BRACKETS.items() }
		head: str = "".join(openers.get(closer, closer) for closer in before)
		found: tuple[str, ...] = doc_description(
			(head + "\n" if before else "") + text + ("\n" + "".join(reversed(after)) if after else ""),
			lang,
			is_document=True
		)
		# 補った前後の行を除いた説明の返戻
		return found[bool(before):len(found) - bool(after)]
	# 項目の種類・名前・説明・説明の始まりと終わり・別の本文を始める項目か
	raw_items: list[tuple[str, str, str, int, int, bool]] = []
	is_body_start: bool = False
	kind = "summary"
	name = ""
	lines: list[str] = []
	# 最初の概要でない項目の行の始まり
	first_item: int|None = None
	fence: str = ""
	is_code: bool = False
	is_in_parameters: bool = False
	parameter_indent: int = 0
	overload: int = 0
	# 前の行から開いた波括弧の中（WordPress の配列の記法の `{`〜`}` 等）の深さと，本文全体で対応した開閉記号の位置
	depth: int = 0
	brace_opens: set[int]
	brace_closes: set[int]
	brace_opens, brace_closes = comment_pairs(body)
	line_end: int = 0
	for raw in body.splitlines(keepends=True):
		# 行の始まりと改行を除いた行
		offset: int = line_end
		line_end += len(raw)
		line: str = raw.splitlines()[0]
		text: str = line.strip()
		if mark := re.match(r"(`{3,}|~{3,})", text):
			fence = "" if fence and text.startswith(fence) else mark[1]
		if not fence and (lang != "java" and re.match(r"[@\\]code\b", text) or "{@code" in text and is_inline_code_open(text)):
			# 同じ行で閉じる行内の {@code …} は後続の行をコード例にしない
			is_code = True
		# 前の行から開いた波括弧の中のタグの行は新しい項目でなく，波括弧を開いた項目の説明とする（整形仕様 8.3）
		# Doxygen の項目・節を始めるコマンドの外の綴（インラインのコマンド・説明の本文を示すコマンド・Doxygen が知らないコマンド）は，行頭でも項目又は節を始めず，説明の本文とする（整形仕様 8.4.4，8.4.8）
		# `\` で始まるタグは Doxygen だけが読み，其の他の形式では説明の本文の字とする（整形仕様 8.4.1）
		is_doxygen: bool = lang in DOC_DOXYGEN_LANGS
		header: re.Match[str]|None = (
			None if fence or is_code or depth else re.match((r"[@\\]" if is_doxygen else "@") + r"(\w+(?:-\w+)*)(?![\w-])\s*(.*)", text)
		)
		if header is not None and is_doxygen and header[1] not in DOXYGEN_SECTION_COMMANDS:
			header = None
		if not text and lang != "rust":
			is_in_parameters = False
		if lang == "rust" and not fence and not is_code:
			heading: re.Match[str]|None = re.fullmatch(r"#\s+(Arguments|Errors|Panics|Returns)\s*", text, re.IGNORECASE)
			if heading or (parameter := re.match(r"[*-]\s+(?:`([^`]+)`|([^\s:]+))\s*(?::|-)?\s*(.*)", text) if is_in_parameters else None):
				if lines:
					raw_items.append((kind, name, "\n".join(lines), item_start, item_end, is_body_start))
				if heading:
					title: str = heading[1].capitalize()
					kind = { "Arguments": "paramlist", "Errors": "heading:Errors", "Panics": "heading:Panics", "Returns": "return" }[title]
					is_body_start = kind in ("paramlist", "return")
					first_item = offset if first_item is None else first_item
					name, lines = "", []
					is_in_parameters = title == "Arguments"
				else:
					kind, name, lines = "param", doc_name(parameter[1] or parameter[2]), [parameter[3]]
					is_body_start = True
					first_item = offset if first_item is None else first_item
					item_start, item_end = offset + len(line.rstrip()) - len(parameter[3]), offset + len(line)
				continue
		if lang == "swift" and not fence and not is_code:
			if re.fullmatch(r"-\s*Parameters:\s*", text, re.IGNORECASE):
				is_in_parameters = True
				parameter_indent = -1
				continue
			swift: re.Match[str]|None = re.match(r"-\s*(?:Parameter\s+([^:]+)|Returns|Throws):\s*(.*)", text, re.IGNORECASE)
			if is_in_parameters:
				indent: int = len(line) - len(line.lstrip())
				if parameter_indent < 0:
					parameter_indent = indent
				# インデントの無いネストでは，仮引数名でない項目の語の行（`- Returns:` 等）が組を終える（整形仕様 8.4）
				label: re.Match[str]|None = re.match(r"-\s*([^:\s]+)\s*:", text)
				is_in_parameters = (
					indent >= parameter_indent and not (swift and not indent and not parameter_indent and names and label and label[1] not in names)
				)
			if is_in_parameters:
				swift = re.match(r"-\s*([^:]+):\s*(.*)", text)
			if swift:
				if lines:
					raw_items.append((kind, name, "\n".join(lines), item_start, item_end, is_body_start))
				kind = "param" if swift[1] else "return" if re.match(r"-\s*Returns:", text, re.IGNORECASE) else "throws"
				is_body_start = kind != "throws"
				first_item = offset if first_item is None else first_item
				name = doc_name(swift[1] or "")
				lines = [swift[2]]
				item_start, item_end = offset + len(line.rstrip()) - len(swift[2]), offset + len(line)
				continue
		if header:
			if lines or kind.startswith("overload:"):
				raw_items.append((kind, name, "\n".join(lines), item_start, item_end, is_body_start))
			kind, tail = header[1], header[2]
			# Doxygen・C# の XML・Javadoc の他は大文字・小文字を区別せずに照合し，処理系が同じ項目と定める綴りを同じ項目とする（整形仕様 8.4，8.5）
			if lang not in ("c", "cpp", "h", "csharp", "java"):
				kind = kind.lower()
			kind = (
				{ "result": "return", "throw": "throws", "exception": "throws" }.get(kind, kind) if
				lang in ("c", "cpp", "h") or kind == "exception" else
				kind
			)
			annotation: str = ""
			if kind == "overload":
				overload += 1
			if kind in ("desc", "description") and lang in ("javascript", "typescript", "tsx"):
				kind = "summary"
			if kind == "exception" and lang == "java":
				# Javadoc の同義タグ
				kind = "throws"
			if kind == "brief" or kind == "short" and lang in ("c", "cpp", "h"):
				kind = "summary"
			if (
				kind == "returns" or
				kind in ("arg", "argument") and lang in ("javascript", "typescript", "tsx", "javascriptreact", "typescriptreact")
			):
				kind = "return" if kind == "returns" else "param"
			name = ""
			if lang == "php" and kind == "param":
				# 型の山括弧等の中の空白 (`array<string, int>`) は型の一部とする
				if (type_end := php_doc_type_end(tail)) and re.match(r"\s+[&.]*\$", tail[type_end:]):
					annotation = tail[:type_end]
					tail: str = tail[type_end:].lstrip()
			elif lang == "php" and kind == "return" and not tail.startswith("{") and (type_end := php_doc_type_end(tail)):
				# PHPDoc の戻値の型は説明と区別する
				annotation = tail[:type_end]
				tail = tail[type_end:].lstrip()
			# Javadoc の `{@link …}` 等の行内タグは型でなく説明の一部
			if tail.startswith("{") and not (lang == "java" and tail.startswith("{@")):
				end: int = doc_bracket_end(tail, 0)
				annotation = "".join(doc_description(tail[:end], is_document=True))
				tail = tail[end:].lstrip()
			if kind in ("param", "typeparam") or kind == DOC_TYPEPARAM_TAGS.get(lang):
				kind = "typeparam" if kind != "param" else "param"
				if re.match(r"\[(?:in|out|in,\s*out)\]", tail):
					tail = tail[tail.index("]") + 1:].lstrip()
				if tail.startswith("["):
					end: int = doc_bracket_end(tail, 0)
					optional: list[str] = tail[1:end - 1].split("=", 1)
					name = doc_name(optional[0])
					if len(optional) == 2:
						annotation += "\0default:" + optional[1]
					tail = tail[end:]
				# PHPDoc の仮引数名は `$` で始まり，`$` の無い語（型等）は名前でなく説明とする（整形仕様 1.3，8.4.7）
				elif (
					(match := re.match(r"(`[^`]+`|<[^>]+>|[^\s:]+)\s*:?(.*)", tail)) and
					(lang != "php" or kind != "param" or re.match(r"[&.]*\$", match[1]))
				):
					name, tail = doc_name(match[1]), match[2]
					if name.startswith("<") and name.endswith(">"):
						kind, name = "typeparam", name[1:-1]
					if kind == "typeparam" and not match[1].startswith("`"):
						name = name.rstrip(".")
			# 名前を読めない項目は補完骨格でなく，タグと型・方向を含む行全体を内容として保つ（寄せの位置は其の種類の位置）
			if kind in ("param", "typeparam") and not name and (lang != "php" or not tail.strip()):
				kind = "unbound:" + kind
				tail = doc_unified_head(lang, text)
				annotation = ""
			if annotation and tail.strip(" -\t"):
				name += "\0" + annotation
			if overload:
				kind = f"overload:{overload}" + (":" + kind if kind != "overload" else "")
			if kind != "summary" and first_item is None:
				first_item = offset
			is_body_start = kind in ("param", "return", "typeparam", "paramlist", "summary") or kind.startswith("overload:")
			lines = [tail.lstrip(" -\t")]
			item_start, item_end = offset + len(line.rstrip()) - len(lines[0]), offset + len(line)
			if lang in ("c", "cpp", "h") and kind in DOXYGEN_LINE_COMMANDS:
				# 段落を取らない Doxygen の命令は同じ行の引数だけを持ち，後続の行を自身の内容とせず通常の説明として読む
				raw_items.append((kind, name, "\n".join(lines), item_start, item_end, is_body_start))
				kind, name, lines = "summary", "", []
				is_body_start = False
		else:
			# エスケープは項目を確定した後の説明読取へ渡す
			if not lines:
				item_start = offset
			lines.append(line)
			item_end = offset + len(line)
		if not fence and not is_code:
			# 行内タグ（`{@link …}` 等）と記号の波括弧のタグ（`@{` 等）を除き，対応した波括弧だけで数える開閉（対応する閉記号の無い開記号は囲みを開かない，整形仕様 8.3）
			skipped: set[int] = {
				offset + pos for match in re.finditer(r"\{@[^{}]*\}|[@\\][{}]", line) for pos in range(match.start(), match.end())
			}
			for pos in range(offset, offset + len(line)):
				if pos not in skipped and (pos in brace_opens or pos in brace_closes) and body[pos] in "{}":
					depth = max(0, depth + (1 if body[pos] == "{" else -1))
		# コード例は，其の開始の後で最初の `\\endcode` で閉じる（開始と同じ行の物を含む）
		if is_code and (not is_code_example_open(text, True) or "}" in text and "{@code" not in text):
			is_code = False
	if lines:
		raw_items.append((kind, name, "\n".join(lines), item_start, item_end, is_body_start))
	# 別の本文を始める項目の位置で区切った本文毎の対応
	body_starts: list[int] = [0, *(start for *_, start, _, is_start in raw_items if is_start and start), len(body)]
	for begin, end in zip(body_starts, body_starts[1:]):
		part_opens, part_closes = comment_pairs(body[begin:end])
		opens.update(begin + pos for pos in part_opens)
		closes.update(begin + pos for pos in part_closes)
	# JSDoc の `@example` の中身はコード例であり，文正規化へ渡さず内容の有る行を其の儘読む（整形仕様 8.3，8.4）
	is_example_code: bool = lang in ("javascript", "typescript", "tsx")
	items = [
		(
			kind,
			name,
			tuple(stripped for line in text.splitlines() if (stripped := line.strip())) if
			is_example_code and kind == "example" else
			describe(text, start, end),
			start
		) for kind, name, text, start, end, _ in raw_items
	]
	# 説明の無い補完骨格を内容として数えない項目の返戻
	result: list[tuple[str, str, tuple[str, ...], int]] = []
	for kind, name, description, start in items:
		if description or should_keep_empty or kind.startswith("overload:"):
			result.append((kind, name, description, start))
	# 概要とタグの説明を分けた項目と最初の概要でない項目の行の始まりの返戻
	return result, first_item

def node_doc_body(lang: str, node: Node, should_split: bool = True) -> str:
	"""物理行から読んだ装飾と，翻訳後の本文を重ねて除去せずに返す
	初回の本文量 B に対して O(B)，投影済の本文の取得は O(1)
	引数：
		lang: 採用する記法の言語
		node: 独立に解析したコメント
		should_split: 積んだ記号を論理行の区切として読むか（行末コメントの時だけ真，整形仕様 8.5.5）
	戻値：
		記法枠と物理行の装飾を除いた本文
	"""
	# Java のエスケープが作るコード内の行にも，装飾の除去を再適用しない
	# 積んだ記号で分けない読みでは，前後の記録で積んだ記号の読みを改めた本文 (`stacked_comment_context`) を使わない（ドキュメントの記法は積んだ記号で分けない）
	if node.comment_text is not None and (should_split or is_doc_notation(lang, node.text)):
		# 投影済の本文の返戻
		return node.comment_text
	# 物理行から読んだ本文の返戻
	return doc_body(lang, node.text, None, should_split)

def is_prefix_gap(lang: str, code: str, begin: int, end: int, known: dict[tuple[int, int], bool]) -> bool:
	"""説明と説明対象の見出の間が，定義の一部の修飾（`template <…>`・可視性等）・アノテーション・属性と空白だけかを，始まりから順に読んで調べる
	其れ等でない最初の字で読むのを止め，読んだ位置毎の結果を同じ終わりの後の照会で共有する
	初めて読む位置から，修飾等でない最初の字又は既に読んだ位置迄の文字数 B に対して O(B)（同じ終わりへの全ての照会の和は其の範囲の文字数に比例する）
	引数：
		lang: 言語キー
		code: 原文
		`begin`: 間の始まり
		end: 間の終わり（説明対象の見出の始まり）
		known: 読んだ位置と終わり毎の結果（読んだ位置を書き加える）
	戻値：
		修飾・アノテーション・属性と空白だけなら真
	"""
	position: int = begin
	while position < end and code[position] == "\ufeff":
		position += 1
	visited: list[int] = []
	while (position, end) not in known:
		visited.append(position)
		if (
			skipped := re.compile(
				r"\s+|template\s*<[^;{}]+>|(?:public|private|protected|static|export|final|async)\s+|@[\w.]+(?:\([^()]*\))?\s*"
			).match(code, position, end)
		) is not None:
			position = skipped.end()
			continue
		if lang == "rust" and (attribute := re.compile(r"#\s*\[").match(code, position, end)) is not None:
			# 外側の属性は同じ項目に付き，説明との順序で説明対象を変えない
			position = doc_bracket_end(code, attribute.end() - 1, end)
			continue
		known[position, end] = position >= end
	for part in visited:
		known[part, end] = known[position, end]
	# 間の終わり迄を読み切ったかの返戻
	return known[position, end]

def doc_records(
	lang: str,
	roots: list[Node],
	should_include_ordinary: bool = False,
	documented_keys: set[str]|None = None,
	index: DocIndex|None = None,
	should_merge_empty_body: bool = False,
	should_read_converted_items: bool = False,
	should_read_plain: bool = False
) -> dict[str, list[DocItem]]:
	"""記法と構文上の所属から，同期する説明の独立した観測を返す
	インデックスと位置照会の費用 I・原文量 B・見出の正規化と間隙照合の費用 H・定義数 D・同じ区間で続けて統合する通常コメントの最大数 K に対して O(I+BK+H+D log(B+1))
	引数：
		lang: 入力の言語
		roots: 原文範囲を持つ構文木
		should_include_ordinary: 通常形式へ変換した候補も読むか
		documented_keys: ドキュメントとして認識した説明対象の格納先
		index: 同じ入力で共有する範囲と所有者の観測
		should_merge_empty_body: 入力側で空の本体の独立コメントを説明へ統合するか
		should_read_converted_items: 候補の通常形式へ移したドキュメント項目を読むか
		should_read_plain: 説明対象の前のドキュメントの記法の説明も通常コメントの本文として読むか
	戻値：
		説明対象の見出の正規形毎の原文順の項目
	"""
	# コメントの配置と説明の収集
	index = index if index is not None else DocIndex(lang, roots)
	comments: list[Node] = index.comments
	parents: dict[Node, Node|None] = index.owners
	source: str = index.source
	code: str = index.code
	index.identify()
	retained_comments: set[Node] = unmerged_comments(roots, lang)
	# 同期する定義の見出の中の統合しないコメントは，見出の説明を区切らず定義の頭の後の境界とする（整形仕様 8.4）
	header_retained: list[tuple[Node, list[str], bool, bool|None, bool, list[str]]] = []
	# 同期する定義の見出の中の説明の行グループ（ドキュメントか通常コメントかに依らず原文の順で説明の後へ統合する，整形仕様 8.4）
	header_groups: set[int] = set()
	# 見出の仮引数の並びの中の行グループ
	parameter_groups: set[int] = set()
	groups: list[tuple[Node, list[str], bool, bool|None, bool, list[str]]] = []
	variants: dict[tuple[Node, Node], Node] = {}
	# 行グループ毎の原文のコメントの開始位置
	documented: set[Node] = set()
	empty_bodies: set[Node] = set()
	if should_merge_empty_body:
		for definition, body_node in index.body_of.items():
			if definition.type not in TRANSFORM_FUNCTIONS.get(lang, set()) or body_node is None:
				continue
			begin: int = bisect_left(index.code_positions, body_node.start)
			if (
				bisect_left(index.code_positions, body_node.end) == begin + 2 and
				all(code[index.code_positions[begin + offset]] == brace for offset, brace in enumerate("{}"))
			):
				empty_bodies.add(body_node)
	previous_end: int = 0
	# 整形仕様 5.3 のディレクティブ記法の記録は記号を保ち，統合・纏めでも説明の本文へコピーせず記録の儘残る為，説明と別に記号と論理行を原文の順で照合する（整形仕様 8.4，8.5）
	# 見出から移す物は定義の前の物より前に並ぶ（見出の物はドキュメントの前，定義の前の物は後）
	directive_pattern: re.Pattern[str]|None = DIRECTIVE_NOTATIONS.get(lang)
	own_kept: list[tuple[Node, list[DocItem], bool, str, bool, list[str]]] = []
	header_kept: list[tuple[Node, list[DocItem], bool, str, bool, list[str]]] = []
	header_leads: list[tuple[Node, list[str], bool, bool|None, bool, list[str]]] = []
	# 原文の先頭の `#!` の説明対象と原文
	hash_bang: tuple[Node, str]|None = None
	# 説明と説明対象の間の位置と其の終わり毎の，其処から終わり迄が修飾・属性・空白だけか（同じ説明対象の前の説明で共有する）
	prefix_gaps: dict[tuple[int, int], bool] = {}
	for comment in comments:
		# 未展開のトークン列の説明は宣言の所属へ変換せず，配置枠の本文比較へ渡す
		if index.frame_of.get(comment) in index.opaque_frames:
			continue
		raw: str = comment.text
		if not raw:
			continue
		target: Node|None = index.following(comment.end)
		owner: Node|None = index.containing[comment]
		owner_body: Node|None = index.body_of.get(owner)
		is_inner: bool = lang == "rust" and raw.startswith(("//!", "/*!"))
		if is_inner:
			target = owner if owner is not None else roots[0] if roots else None
		elif owner_body is not None and comment.end <= owner_body.start:
			# 本体の手前の見出の説明は，後に在るメンバーでなく其の定義へ統合する
			target = owner
		is_header: bool = not is_inner and owner_body is not None and comment.end <= owner_body.start
		# 見出の仮引数の並びの中のコメント（其のドキュメントは仮引数の物か通常コメントで，定義の纏める物でない，整形仕様 8.4）
		is_in_parameters: bool = (
			is_header and owner is not None and
			any("parameter" in child.type and child.start <= comment.start and comment.end <= child.end for child in owner.children)
		)
		is_empty_body: bool = (
			not is_inner and owner_body in empty_bodies and owner_body.start < comment.start and comment.end < owner_body.end
		)
		if is_empty_body:
			# 閉境界が定義の行へ移る本体だけを，同じ定義の説明の末尾へ対応付ける
			target = owner
		if (container := index.container_of.get(comment)) is not None:
			is_in_header: bool = owner_body is not None and comment.end <= owner_body.start
			decorator_idx: int = bisect_right(index.decorator_starts, comment.start) - 1
			decorator: Node|None = index.decorators[decorator_idx] if -1 < decorator_idx else None
			is_in_decorator: bool = (
				decorator is not None and comment.end <= decorator.end and target is not None and decorator.end <= target.start
			)
			if not (is_in_header or is_in_decorator) and (target is None or target.end > container.end):
				continue
		if owner is not None and (target is None or target.end > owner.end):
			target = owner
		if target is None:
			continue
		if not raw.startswith(("=begin",)):
			line_idx: int = bisect_left(index.newlines, comment.start) - 1
			line_start: int = index.newlines[line_idx] + 1 if -1 < line_idx else 0
			line_idx = bisect_left(index.newlines, comment_notation_end(comment))
			line_end: int = index.newlines[line_idx] if line_idx < len(index.newlines) else -1
			code_idx: int = bisect_left(index.line_positions, line_start)
			if is_empty_body:
				if code_idx < len(index.line_positions) and index.line_positions[code_idx] < (len(code) if line_end < 0 else line_end):
					# 文中・行末のコメントは独立した説明へ移さない
					continue
			if code_idx < len(index.line_positions) and index.line_positions[code_idx] < comment.start and (
				not (raw.startswith("/**") or raw.startswith("/*!") and lang in DOC_NOTATION_LANGS["/*!"]) or
				-1 < line_end and target.start > line_end
			):
				continue
		body_node: Node|None = index.body_of.get(target)
		if owner is target and body_node is not None and comment.start >= body_node.start and not is_empty_body and not is_inner:
			continue
		if owner is not target and comment.source is not None:
			decorator_idx = bisect_right(index.decorator_starts, comment.start) - 1
			decorator = index.decorators[decorator_idx] if -1 < decorator_idx else None
			if (
				decorator is not None and not (comment.start < decorator.end <= target.start and not code[decorator.end:target.start].strip())
			):
				decorator = None
			# 実引数の定義の可視性を変える呼出（Ruby の `private`，`private_class_method` 等）は可視性の修飾と同じく定義の一部とし，其の他の呼出の実引数の定義は通常の文の一部（整形仕様 2.6，8.4）
			head: Node|None = index.visibility_head(target)
			if head is None:
				continue
			gap_begin: int = decorator.end if decorator is not None else comment.end
			gap_idx: int = bisect_left(index.code_positions, gap_begin)
			if (
				gap_idx < len(index.code_positions) and index.code_positions[gap_idx] < head.start and
				not is_prefix_gap(lang, code, gap_begin, head.start, prefix_gaps)
			):
				continue
		body: str = node_doc_body(lang, comment)
		# 原文の先頭の `#!`（整形仕様 4.2 の `HashBangLine`）はドキュメントの記法でない通常コメント
		is_hash_bang: bool = raw.startswith("#!") and not bisect_left(index.newlines, comment.start)
		# ドキュメントを囲みで表す言語では，統合するディレクティブ記法の本文は記号を含めた通常コメントの本文とする（整形仕様 8.4.4）
		is_framed: bool = "/**" in DOC_ADOPTED_NOTATIONS.get(lang, ())
		if is_framed and (is_hash_bang or directive_pattern is not None and directive_pattern.match(raw) is not None):
			body = DIRECTIVE_MARK + raw.rstrip("\r\n")
		# 記号を保てない後続の論理行（Go の `//export` の２文目等）は，記号の無い通常コメントとして同じ回から通常の経路で読む（整形仕様 8.5）
		is_following: bool = False
		if not is_framed and directive_pattern is not None and (directive := directive_pattern.match(raw)) is not None:
			symbol: str = directive.group()
			# 整形仕様 5.3 の記法の記録は統合・纏めの対象でなく（配置の対象でない），後続の論理行も通常コメントとして読む
			logical: tuple[str, ...] = doc_description(body, is_document=False) or ("",)
			count: int = 1
			while count < len(logical) and directive_pattern.match(f"{symbol} {logical[count]}"):
				count += 1
			# 全てのコメントを説明として読む言語とドキュメントの記法の物は，説明対象のドキュメントとして認識する
			if is_doc_notation(lang, raw) or lang in ("go", "ruby"):
				documented.add(target)
			(header_kept if is_header and target.type in TRANSFORM_FUNCTIONS.get(lang, set()) else own_kept).append(
				(target, [("\0kept", symbol, (re.sub(r"\s+", "", line),)) for line in logical[:count]], False, "kept", is_inner, [])
			)
			if count == len(logical):
				continue
			# 見出から移す記録はドキュメントの前に置く為，記号を保てない後続の論理行は定義の前の其のドキュメントより前の通常コメントとする
			if is_header and target.type in TRANSFORM_FUNCTIONS.get(lang, set()):
				header_leads.append((target, ["\n".join(logical[count:])], True, False, is_inner, []))
				continue
			body, is_following = "\n".join(logical[count:]), True
		# 整形仕様 5.3 の記法等の統合しないコメントは最初の論理行だけを行グループへ混ぜず，同期する区間の境界にする
		if comment in retained_comments:
			# 統合しない記録は配置の対象でなく，通常コメントとして読む
			logical: tuple[str, ...] = doc_description(body, is_document=False)
			boundary: tuple[Node, list[str], bool, bool|None, bool, list[str]] = (
				target,
				[logical[0] if logical else body],
				False,
				None,
				is_inner,
				[]
			)
			if is_header and target.type in TRANSFORM_FUNCTIONS.get(lang, set()):
				header_retained.append(boundary)
			else:
				groups.append(boundary)
				previous_end = comment.end
			if len(logical) < 2:
				continue
			# 後続の論理行は同じ回から通常コメントとして統合する（整形仕様 8.4，8.5）
			body, is_following = "\n".join(logical[1:]), True
		if is_hash_bang and not is_framed:
			# 行形式のドキュメントの言語の `#!` は記録の儘置く為，記号の後が本文
			body = raw[2:].lstrip(" \t")
			hash_bang = target, raw
		if target not in index.parts:
			decl_parts: list[Node] = [child for child in target.children if child.type in ("init_declarator", "variable_declarator")]
			index.parts[target] = decl_parts, [child.start for child in decl_parts]
		decl_parts, part_starts = index.parts[target]
		part_idx: int = bisect_right(part_starts, comment.start) - 1
		part: Node|None = decl_parts[part_idx] if -1 < part_idx and comment.start < decl_parts[part_idx].end else None
		# 宣言の前の説明は，所有者の解決に依らず分割後の最初の宣言子の説明とする（整形仕様 8.2）
		if part is None and (owner is target or comment.end <= target.start):
			part_idx = bisect_left(part_starts, comment.end)
			part = decl_parts[part_idx] if part_idx < len(decl_parts) else None
		if part is not None:
			variant_key: tuple[Node, Node] = target, part
			if variant_key not in variants:
				variant: Node = Node("", target.kind, target.type)
				variant.start, variant.end = target.start, target.end
				variant.children: list[Node] = [
					child for child in target.children if child.type not in ("init_declarator", "variable_declarator") or child is part
				]
				parents[variant] = parents[target]
				index.occurrences[variant] = index.occurrences[target]
				index.template_of[variant] = index.template_of[target]
				variants[variant_key] = variant
				index.variant_sources[variant] = target
			target = variants[variant_key]
		# ドキュメントの記法と，定義の前の全ての説明をドキュメントとして読む Go，Ruby の説明（見出の中の通常の記法の物は説明の末尾へ統合する通常コメント，整形仕様 8.4.5）
		is_doc: bool = (
			not is_empty_body and not is_hash_bang and
			(not is_following and is_doc_notation(lang, raw) or lang in ("go", "ruby") and not is_header) and
			not (should_read_plain and comment.end <= target.start)
		)
		# 終端の後に同じ行のコードが続く通常コメントは文中コメントで（整形仕様 8.1.1），独立した通常コメントだけを統合する（整形仕様 8.4.4，8.4.5）
		after_idx: int = bisect_left(index.line_positions, comment.end)
		end_line: int = bisect_left(index.newlines, comment_notation_end(comment))
		if (
			not is_doc and not is_empty_body and after_idx < len(index.line_positions) and
			(end_line == len(index.newlines) or index.line_positions[after_idx] < index.newlines[end_line])
		):
			continue
		if is_doc or is_empty_body:
			documented.add(target)
		# 本文の無いコメントの読飛（ファイルの最初のコードより前の通常コメントも，同期する定義の直前の物は統合する，整形仕様 8.4.4）
		if not body.strip():
			continue
		if is_empty_body:
			index.merged_body_comments.add(comment)
		# 後続の論理行は独立した行の通常コメントの採用記法（行形式）で置く
		is_line: bool = is_following or not raw.startswith(("/*", "=begin"))
		# 見出の外で後に同じ定義のドキュメント（見出の中の物を含む）が続く通常コメントは，纏める物の間の物として前のドキュメントの説明へ統合しない（整形仕様 8.4）
		if (
			is_doc is True and not is_in_parameters and groups and groups[-1][0] is target and groups[-1][3] is True and groups[-1][5] and
			id(groups[-1]) not in header_groups
		):
			between_bodies: list[str] = groups[-1][5][:]
			groups[-1][5].clear()
			groups.append((target, between_bodies, True, False, groups[-1][4], []))
		# 同期する定義のドキュメントの後の通常コメントは同期で説明の後（最初の項目の前）へ統合する為，同期の後の種別で同じ本文とする（整形仕様 8.3，8.4）
		# ドキュメントと通常コメントの列は，何れも間の空行を含めて１つの本文とし括弧・クォートの対応を決める（空行をドキュメントの境界にしない，整形仕様 2.2，8.3，8.4）
		if groups and groups[-1][0] is target and groups[-1][2] and groups[-1][4] == is_inner and (
			groups[-1][3] == is_doc and not groups[-1][5] or
			groups[-1][3] is True and is_doc is False and target.type in TRANSFORM_FUNCTIONS.get(lang, set())
		) and is_line and not code[previous_end:comment.start].strip() and (id(groups[-1]) in header_groups) == is_header:
			if groups[-1][3] is True and is_doc is False:
				groups[-1][5].append(body)
				index.merged_plain_comments.add(comment)
			else:
				groups[-1][1].append(body)
		else:
			groups.append((target, [body], is_line, is_doc, is_inner, []))
			if is_header:
				header_groups.add(id(groups[-1]))
			if is_in_parameters:
				parameter_groups.add(id(groups[-1]))
		previous_end = comment.end
	if hash_bang is not None:
		target, raw = hash_bang
		if any(group[0] is target and group[3] is True for group in groups):
			# 同期するドキュメントより前に在る物は元の位置に保ち，記号を保つ（整形仕様 8.4.4，8.5.2）
			own_kept.insert(0, (target, [("\0kept", "#!", ())], False, "kept", False, []))
		elif raw[2:].strip():
			# ドキュメントの無い定義の説明へ統合する物は，記号を含む本文を字を変えずに加える（整形仕様 8.4.4）
			groups[0][1][0] = raw
		else:
			groups.insert(0, (target, [raw], True, False, False, []))
	for lead in header_leads:
		groups.insert(next((idx for idx, group in enumerate(groups) if group[0] is lead[0]), len(groups)), lead)
	groups.extend(header_retained)
	groups.extend(header_kept)
	groups.extend(own_kept)
	kept_items: dict[str, list[DocItem]] = {}
	found: dict[tuple[str, int], list[DocItem]] = {}
	prefix: dict[tuple[str, int], list[DocItem]] = {}
	suffix: dict[tuple[str, int], list[DocItem]] = {}
	header_items: dict[tuple[str, int], list[DocItem]] = {}
	header_doc_parts: dict[tuple[str, int], list[DocItem]] = {} # 見出の中のドキュメントの説明以外の項目
	intervals: Counter[str] = Counter()
	boundaries: dict[tuple[str, int], DocItem] = {}
	# 其の形式として読めないドキュメントの後で，次のドキュメントを待つ通常コメントと，区間の最後のドキュメントが其の形式として読めないか
	kept: dict[tuple[str, int], list[DocItem]] = {}
	# 見出の外で次のドキュメントを待つ通常コメント（次のドキュメントが来れば纏める物の間の物として纏めた物の前に保ち，来なければ説明の末尾へ統合する，整形仕様 8.4）
	between: dict[tuple[str, int], list[DocItem]] = {}
	is_unreadable: dict[tuple[str, int], bool] = {}
	# 区間毎の，ドキュメント毎の説明（最初の概要でない項目より前の項目）の並びと，ドキュメントの数
	doc_leads: dict[tuple[str, int], list[DocItem]] = {}
	doc_counts: Counter[tuple[str, int]] = Counter()
	key_order: dict[str, int] = {}
	def group_items(
		target: Node,
		key: str,
		bodies: list[str],
		is_doc: bool|None,
		merged: list[str],
		is_document: bool
	) -> list[DocItem]:
		"""行グループの本文を１つの単位として項目へ読む
		本文の文字数 B に対して O(B)
		引数：
			target: 説明対象
			key: 説明対象の見出の正規形
			bodies: 原文の順の本文
			is_doc: ドキュメントの記法か
			merged: ドキュメントの後へ統合する通常コメントの本文
			is_document: 項目へ読まない本文をドキュメントの説明として読むか（製品がドキュメントへ統合する物は真，通常コメントの儘の物は偽）
		戻値：
			原文の順の項目
		"""
		# 同期する定義へ統合する通常コメントの本文は字を変えずに加え，正規化の後に項目を読む（整形仕様 8.4）
		# 同期する定義の通常コメントで製品が統合せず通常コメントの儘保つ物は，項目もタグも読まない（整形仕様 8.3.3, 8.3.4, 8.4.4）
		is_item_readable: bool = is_document or target.type not in TRANSFORM_FUNCTIONS.get(lang, set())
		# ディレクティブ記法の本文は，統合するかで記号の読みを変える（整形仕様 8.4.4，8.5.2）
		bodies = [directive_reading(lang, body, is_document) for body in bodies]
		merged = [directive_reading(lang, body, True) for body in merged]
		# C# の XML の要素で読むのは通常形式へ移した候補のドキュメントと，要素を書いた整形式の統合する通常コメントだけとし，其の他の通常コメントの本文は説明とする（区切子だけの論理行は正規化で除く）
		items: list[DocItem] = (
			doc_items(
				lang,
				"\n".join(bodies),
				merged,
				frozenset(re.findall(r"\(simple_identifier '([^']+)'\)", key)) if lang == "swift" else frozenset()
			) if
			is_doc or is_item_readable and (
				should_read_converted_items and (lang == "csharp" or any(re.match(r"[ \t]*[@\\]", body) for body in bodies)) or
				documented_keys is not None and lang != "csharp" and target.type in TRANSFORM_FUNCTIONS.get(lang, set())
			) else
			doc_items(lang, "<summary>" + "\n".join(bodies) + "</summary>") if
			is_item_readable and documented_keys is not None and lang == "csharp" and
			target.type in TRANSFORM_FUNCTIONS.get(lang, set()) and re.search(r"<[A-Za-z_]", "\n".join(bodies)) is not None and
			is_xml_content("\n".join(bodies)) else
			[("summary", "", doc_description("\n".join(bodies), is_document=is_document))]
		)
		# 正規化で除く区切子だけの概要の論理行と，其れで空に為る概要の返戻（整形仕様 8.3.2）
		return [
			(kind, name, parts) for kind, name, description in items for parts in
			[tuple(part for part in description if kind != "summary" or not re.fullmatch(r"[ \t\u3000.。．,，、:：;；?？!！]+", part))] if parts or
			kind != "summary"
		]
	# 統合するかが同じ区間の後の記録で決まる通常コメントの列の，最初の項目の識別子毎の列の項目と通常コメントの儘の読み（識別子の再使用を防ぐ為に項目も保つ）
	# 製品は統合しない通常コメントのタグを読まない為（整形仕様 8.3.3, 8.3.4, 8.4.4），統合しないと決まった列を項目の数に依らず此の読みへ替える
	plain_readings: dict[int, tuple[list[DocItem], list[DocItem]]] = {}
	def remember_plain(target: Node, key: str, bodies: list[str], items: list[DocItem]) -> None:
		"""統合の有無が未定の通常コメントの列へ，通常コメントの儘の読みを対応付ける
		本文の文字数 B に対して O(B)
		引数：
			target: 説明対象
			key: 説明対象の見出の正規形
			bodies: 原文の順の本文
			items: ドキュメントの説明として読んだ項目
		"""
		# 通常コメントの儘の読みの登録
		if items:
			plain_readings[id(items[0])] = list(items), group_items(target, key, bodies, False, [], False)
		# 終了
		return
	# 同期するドキュメントを持つ区間（其の区間でドキュメントより前に在る通常コメントは統合しない，整形仕様 8.4.4，8.4.6）
	synced: set[tuple[str, int]] = set()
	# 同じ区間で続けて説明へ統合する通常コメントの，統合先の列・項目の開始位置・項目数と本文
	plain_runs: dict[tuple[int, tuple[str, int]], tuple[list[DocItem], int, int, list[str]]] = {}
	def extend_plain(
		destination: dict[tuple[str, int], list[DocItem]],
		interval: tuple[str, int],
		group_key: tuple[Node, str],
		bodies: list[str],
		items: list[DocItem]
	) -> None:
		"""説明へ統合する通常コメントを，同じ区間で直前に統合した物と１つの単位で読み直して加える（整形仕様 8.4.4, 8.4.6）
		同じ区間で直前迄に繋げた通常コメントと今回の本文の文字数 B に対して O(B)
		引数：
			destination: 統合先
			interval: 説明対象と区間
			group_key: 説明対象と其の見出の正規形
			bodies: 原文の順の本文
			items: 本文だけを読んだ項目
		"""
		# 統合した本文は統合の後のドキュメントで項目を読む為，直前の物に続く場合は繋げた本文を読み直す
		current: list[DocItem] = destination.setdefault(interval, [])
		run: tuple[list[DocItem], int, int, list[str]]|None = plain_runs.get((id(destination), interval))
		if run is not None and run[0] is current and run[1] + run[2] == len(current):
			joined: list[str] = [*run[3], *bodies]
			rereads: list[DocItem] = group_items(group_key[0], group_key[1], joined, False, [], True)
			remember_plain(group_key[0], group_key[1], joined, rereads)
			current[run[1]:] = rereads
			plain_runs[id(destination), interval] = current, run[1], len(rereads), joined
		else:
			plain_runs[id(destination), interval] = current, len(current), len(items), list(bodies)
			remember_plain(group_key[0], group_key[1], bodies, items)
			current.extend(items)
		# 終了
		return
	for group in groups:
		target, bodies, is_line, is_doc, is_inner, merged = group
		# 説明対象でない記録を除く
		if not should_include_ordinary and target not in documented:
			continue
		key: str = index.header(target) + ("|inner" if is_inner else "")
		key = key.replace(" (parameter_list (parameter_declaration (primitive_type 'void')))", "")
		parent_id: int = index.parent_ids.get(target, index.owner_ids.get(parents[target], 0))
		template_node: Node|None = index.template_of.get(target)
		template: str = " ".join(
			sexpr(norm) for child in template_node.children if child.type == "template_parameter_list" for norm in normalize(child, lang)
		) if template_node is not None else ""
		key = str(parent_id) + "#" + str(index.occurrences[target]) + "|" + template + key
		if documented_keys is not None and target in documented:
			documented_keys.add(key)
		index.targets[key] = target
		key_order.setdefault(key, len(key_order))
		if is_doc == "kept":
			kept_items.setdefault(key, []).extend(bodies)
			continue
		if is_doc is None:
			intervals[key] += 1
			# 整形仕様 5.3 の記法の最初の論理行は記号と共に出力する（整形仕様 8.5）為，論理行の区切と空白に依らない本文で照合する
			boundary_text: str = "".join(re.sub(r"\s+", "", line) for line in doc_description("\n".join(bodies), is_document=False))
			boundaries[key, intervals[key]] = "\0boundary", "", (boundary_text,)
			continue
		interval: tuple[str, int] = key, intervals[key]
		items: list[DocItem] = group_items(target, key, bodies, is_doc, merged, True)
		if is_doc and target.type in TRANSFORM_FUNCTIONS.get(lang, set()):
			synced.add(interval)
		# 説明の先頭・末尾へ通常コメントを統合するのは同期する定義だけで，其の他の説明対象では原文の順を保つ（整形仕様 8.4）
		# 同期する定義の見出の中の説明は，ドキュメントか通常コメントかに依らず原文の順で，見出の外の説明の後へ統合する
		# 其の形式として読めない（整形仕様 8.4.8）ドキュメントは統合の区間を区切る為，其の後で次のドキュメントより前の通常コメントは統合せず原文の順に保つ（整形仕様 8.4）
		if id(group) in header_groups and target.type in TRANSFORM_FUNCTIONS.get(lang, set()):
			if is_doc and id(group) not in parameter_groups:
				# 見出の中のドキュメント（仮引数の並びの外の物）の前で待つ見出の外の通常コメントは，纏めた物の前に保つ
				prefix.setdefault(interval, []).extend(between.pop(interval, []))
			header_items.setdefault(interval, []).extend(items)
			if is_doc:
				header_doc_parts.setdefault(interval, []).extend(item for item in items if item[0] != "summary")
		elif is_doc or target.type not in TRANSFORM_FUNCTIONS.get(lang, set()):
			if is_doc and target.type in TRANSFORM_FUNCTIONS.get(lang, set()):
				prefix.setdefault(interval, []).extend(between.pop(interval, []))
			elif not is_doc:
				# 同期しない説明対象の通常コメントは統合せず，通常コメントの儘読む
				items = group_items(target, key, bodies, is_doc, merged, False)
			found.setdefault(interval, []).extend((*kept.pop(interval, []), *items))
			if is_doc:
				is_unreadable[interval] = is_doc_unreadable(lang, "\n".join(bodies), lang == "java" and is_line)
				doc_counts[interval] += target.type in TRANSFORM_FUNCTIONS.get(lang, set())
				doc_leads.setdefault(interval, []).extend(
					items[:next((idx for idx, item in enumerate(items) if item[0] != "summary"), len(items))]
				)
		elif interval in found and is_unreadable.get(interval):
			# 其の形式として読めないドキュメントの後の通常コメントは統合しない（整形仕様 8.4.8）
			kept.setdefault(interval, []).extend(group_items(target, key, bodies, is_doc, merged, False))
		elif interval in found:
			extend_plain(between, interval, (target, key), bodies, items)
		else:
			extend_plain(prefix, interval, (target, key), bodies, items)
	# 同期するドキュメントより前の通常コメントと纏める物の間の通常コメントは元の位置に保ち，通常コメントの儘読む
	for interval, items in prefix.items():
		if interval not in synced:
			continue
		readings: list[DocItem] = []
		position: int = 0
		while position < len(items):
			run, reading = plain_readings.get(id(items[position]), ([], []))
			if run and len(run) <= len(items) - position and all(item is other for item, other in zip(run, items[position:])):
				readings.extend(reading)
				position += len(run)
			else:
				readings.append(items[position])
				position += 1
		items[:] = readings
	# 次のドキュメントの来なかった保留の通常コメントは説明の末尾へ統合する
	for pending in kept, between:
		for interval, items in pending.items():
			suffix.setdefault(interval, []).extend(items)
	result: dict[str, list[DocItem]] = {}
	for key in key_order:
		items = []
		for ordinal in range(intervals[key] + 1):
			interval = key, ordinal
			if interval in boundaries:
				items.append(boundaries[interval])
			# ドキュメントより後と見出の中の統合する説明は，説明の末尾（最初の概要でない項目より前）へ原文の順で置き，見出の中のドキュメントの説明以外の部分は纏めて其の後に並べる（整形仕様 8.4）
			documented: list[DocItem] = found.get(interval, [])
			lead: int = next((idx for idx, item in enumerate(documented) if item[0] != "summary"), len(documented))
			if doc_counts[interval] > 1:
				# 纏める時は各ドキュメントの説明を原文の順で繋げ，説明以外の部分を原文の順で其の後に並べる（整形仕様 8.4.6）
				leads: list[DocItem] = doc_leads[interval]
				lead_ids: set[int] = { id(item) for item in leads }
				documented = [*leads, *(item for item in documented if id(item) not in lead_ids)]
				lead = len(leads)
			header_parts: list[DocItem] = header_doc_parts.get(interval, [])
			items.extend(
				(
					*prefix.get(interval, []),
					*documented[:lead],
					*suffix.get(interval, []),
					*[item for item in header_items.get(interval, []) if not any(item is part for part in header_parts)],
					*documented[lead:],
					*header_parts
				)
			)
		result[key] = [*items, *kept_items.get(key, [])]
	# 概要への統合の位置と保持記録の境界を確定した項目の返戻
	return result

def has_unclosed_brace(body: str) -> bool:
	"""行内タグ（`{@link …}` 等）の `{@` に，ネストした波括弧を数えて対応する `}` が無いドキュメントか調べる（整形仕様 8.4.8）
	行内タグの外の波括弧は本文の字とする
	本文の文字数 B に対して O(B)
	引数：
		body: ドキュメントの本文
	戻値：
		閉じない行内タグが在れば真
	"""
	# 行内タグの中の波括弧の深さ
	depth: int = 0
	for match in re.finditer(r"\{@|[{}]", body):
		if match[0] == "}":
			depth -= bool(depth)
		elif depth or match[0] == "{@":
			depth += 1
	# 閉じない行内タグの有無の返戻
	return bool(depth)

def is_local_statement(roots: list[Node], node: Node) -> bool:
	"""説明対象が関数の本体の中の宣言の文か調べる
	木の深さ D・各段の子の数 C に対して O(DC)
	引数：
		roots: 原文の木
		node: 説明対象
	戻値：
		関数の本体の中の変数の宣言の文なら真
	"""
	# 説明対象を含む子を根から辿り，関数の本体を通るかを調べる
	if node.type not in ("declaration", "lexical_declaration", "variable_declaration"):
		# 変数の宣言の文でない対象の偽の返戻
		return False
	children: list[Node] = roots
	is_in_body: bool = False
	while outer := next(
		(child for child in children if child.start <= node.start and node.end <= child.end and child is not node),
		None
	):
		is_in_body = is_in_body or outer.type in TRANSFORM_BODIES
		children = outer.children
	# 関数の本体を通った事の返戻
	return is_in_body

def doc_c_parameter_bindings(index: DocIndex, target: str) -> dict[tuple[str, str], int]|None:
	"""C 系の宣言子の経路だけから，仮引数の束縛と順序を読む
	見出とテンプレート仮引数のノード数 N・束縛名の文字数 B に対して O(N+B)，再利用は O(1)
	引数：
		index: 入力の構文と説明対象の観測
		target: 説明対象の見出の正規形
	戻値：
		区分と比較名毎の位置
		C 系以外なら `None`
	"""
	# 宣言子の経路に限定した名前と仮引数列の取得
	if index.lang not in ("c", "cpp", "h"):
		# 他の文法での読取へ委ねる返戻
		return None
	index.work["parameter_queries"] += 1
	definition: Node|None = index.targets.get(target)
	if definition is None:
		# 宣言の分割・統合で対応付けた非関数の空の束縛の返戻
		return {}
	if definition in index.parameter_bindings:
		# 同じ入力の別の行幅でも共有する束縛の返戻
		return index.parameter_bindings[definition]
	def declarator(node: Node) -> tuple[str, Node|None]:
		"""型・既定値・配列長・内部の仮引数を通らず，宣言名へ進む
		宣言子の経路と直属の子のノード数 N・束縛名の文字数 B に対して O(N+B)
		引数：
			node: 定義又は仮引数の宣言
		戻値：
			束縛名と，其の名前を宣言する関数の仮引数列
		"""
		# 宣言名へ至る経路の走査
		parameters: Node|None = None
		part: Node|None = node
		while part is not None:
			index.work["parameter_nodes"] += 1
			if part.type in ("identifier", "type_identifier"):
				# 宣言名と最も内側の関数宣言子の仮引数列の返戻
				return doc_name(part.text), parameters
			next_part: Node|None = None
			for child in part.children:
				index.work["parameter_nodes"] += 1
				if child.field in ("declarator", "name"):
					next_part = child
				elif part.type == "function_declarator" and child.field == "parameters":
					parameters = child
				elif next_part is None and child.kind == "N" and not child.field and part.type in (
					"attributed_declarator",
					"parenthesized_declarator",
					"reference_declarator",
					"template_template_parameter_declaration",
					"type_parameter_declaration",
					"variadic_declarator",
					"variadic_type_parameter_declaration"
				):
					next_part = child
			if next_part is None and part is node and part.type in ("declaration", "field_declaration", "function_definition"):
				# 前置属性と読む未知の型の後で，フィールドを失った関数宣言子も宣言名の経路とする
				next_part = next(
					(
						item for child in part.children for item in ((child,) if child.type != "ERROR" else child.children) if item.type ==
						"function_declarator"
					),
					None
				)
			part = next_part
		# 無名の宣言は内部の参照名を束縛にしない返戻
		return "", parameters
	bindings: dict[tuple[str, str], int] = {}
	_, parameters = declarator(definition)
	template: Node|None = index.template_of.get(definition)
	type_parameters: Node|None = None
	if template is not None:
		for child in template.children:
			index.work["parameter_nodes"] += 1
			if child.type == "template_parameter_list":
				type_parameters = child
				break
	for kind, group in ("typeparam", type_parameters), ("param", parameters):
		if group is None:
			continue
		for parameter in group.children:
			index.work["parameter_nodes"] += 1
			if parameter.kind == "N" and not is_comment(parameter.type):
				name, _ = declarator(parameter)
				if name:
					bindings.setdefault((kind, name), len(bindings))
	index.parameter_bindings[definition] = bindings
	# 入力側で１度だけ読む束縛の位置の返戻
	return bindings

def doc_target_header(target: str) -> str:
	"""所有者の区切と，シグネチャの値の中の記号を区別する
	見出と所有者の文字数 B に対して O(B)
	引数：
		target: 説明対象の正規形
	戻値：
		説明対象其の物の見出
	"""
	# シグネチャの見出の切出
	begin: int = 0
	pos: int = 0
	while pos < len(target):
		if target[pos] == "(":
			pos = doc_sexpr_end(target, pos)
			continue
		if target[pos] == "|":
			begin = pos + 1
		pos += 1
	# 構造の外の最後の境界以降の見出の返戻
	return target[begin:]

def doc_bare_name(name: str) -> str:
	"""仮引数の名前の前の参照・可変長・変数の記号（PHP の `&...$alpha`）を１組だけ除く
	記号を重ねた別の名前（PHP の可変変数 `$$alpha`）を，記号を１つ持つ名前と同じ束縛に読まない
	名前の文字数 B に対して O(B)
	引数：
		name: 説明項目又はシグネチャの比較名
	戻値：
		記号を除いた名前
	"""
	# 先頭の記号の組の除去の返戻
	return name[DOC_NAME_SIGIL.match(name).end():]

def doc_param_position(bindings: dict[tuple[str, str], int]|None, target: str, name: str, kind: str) -> int:
	"""シグネチャの比較名の並びから，説明項目の位置を返す
	見出の文字数 B に対して O(B)
	引数：
		bindings: 構文から確定した C 系の束縛の位置，其の他は `None`
		target: 説明対象の見出の正規形
		name: 項目の比較名
		kind: 値又は型の仮引数の区分
	戻値：
		対応する名前の位置
		未知の項目は最後
	"""
	# 説明項目の位置の検索
	original_len: int = len(target)
	name = name.split("\0", 1)[0]
	if bindings is not None:
		# 束縛でない参照名を既知の仮引数へ読み替えない位置の返戻
		return min(
			(bindings.get((kind, doc_bare_name(part).split(".", 1)[0]), original_len) for part in name.split(",")),
			default=original_len
		)
	header: str = doc_target_header(target)
	offset: int = len(target) - len(header)
	target = header
	start: int = min(
		(
			match.start() for match in re.finditer(
				r"\((?:formal_parameters|function_value_parameters|method_parameters|parameter_list|parameters|parameter)\b",
				target
			)
		),
		default=0
	)
	if kind == "param":
		target = target[start:]
		types: str = "identifier|field_identifier|simple_identifier|name"
	elif kind == "typeparam":
		groups: list[str] = []
		groups.extend(
			target[match.start():doc_sexpr_end(target, match.start())] for match in
			re.finditer(r"\((?:type_parameters|type_parameter_list|template_parameter_list)\b", target)
		)
		target = " ".join(groups)
		start = 0
		types = "identifier|simple_identifier|type_identifier|name"
	else:
		# 戻値には名前の位置を使わない返戻
		return original_len
	# 名前が語のトークン（Kotlin の `value` 等）を子に持つ形も同じ名前として読む
	for match in re.finditer(r"\((?:" + types + r") (?:\([a-z_]+ ('(?:[^'\\]|\\.)*')\)|('(?:[^'\\]|\\.)*'))\)", target):
		if (
			doc_bare_name(doc_name(ast.literal_eval(match[1] or match[2]))) in
			[doc_bare_name(part).split(".", 1)[0] for part in name.split(",")]
		):
			# 同じ束縛の位置の返戻
			return offset + start + match.start()
	# 不存在の項目の末尾位置の返戻
	return original_len

def doc_intervals(items: list[DocItem]) -> list[list[DocItem]]:
	"""保持記録で説明項目を分け，本文と項目順の比較範囲を共有する
	項目数 N に対して O(N)
	引数：
		items: 原文順の説明項目と保持記録
	戻値：
		境界を先頭に保持した区間の並び
	"""
	# 保持記録の区間の構築
	result: list[list[DocItem]] = [[]]
	for item in items:
		if item[0] == "\0boundary":
			result.append([])
		result[-1].append(item)
	# 空の区間も省かず，境界の出現数と順を保持する
	# 空の区間も含む原文順の区間の返戻
	return result

def adapted_prefix_error(node: Node) -> Node|None:
	"""先頭の未知の型の直後に１語だけ余るエラー（`M void f()` の `void`）を返す
	エラーの子孫の数 N に対して O(N)
	引数：
		node: 定義
	戻値：
		前置属性の後の型の語として読むエラー（当たらなければ `None`）
	"""
	# 先頭の型・エラー・宣言子の並びの判定
	if len(node.children) < 3 or node.children[0].type != "type_identifier" or node.children[1].type != "ERROR":
		# 当たらない事の返戻
		return None
	leaves: list[Node] = []
	pending: list[Node] = [node.children[1]]
	while pending:
		part: Node = pending.pop()
		if part.children:
			pending.extend(part.children)
		else:
			leaves.append(part)
	# １語だけを持ち宣言子が続くエラーの返戻
	return (
		node.children[1] if
		len(leaves) == 1 and re.fullmatch(r"[A-Za-z_]\w*", leaves[0].text) and node.children[2].type == "function_declarator" else
		None
	)

def doc_tag_spellings(lang: str, comment: Node) -> list[str]:
	"""ドキュメントの論理行の頭の項目の記法（タグ・一覧の語・見出の題）を原文の順で返す（コード例の中の行を含まない）
	本文の文字数 B に対して O(B)
	引数：
		lang: 言語キー
		comment: ドキュメントのコメント
	戻値：
		論理行毎の頭の記法の綴り
	"""
	# コード例（囲みの記号の間と Doxygen の `\code` から `\endcode` 迄）の外の行の頭の記法
	spellings: list[str] = []
	fence: str = ""
	is_code: bool = False
	for line in node_doc_body(lang, comment).splitlines():
		stripped: str = line.strip()
		if fence_mark := re.match(r"(```|~~~)", stripped):
			fence = "" if fence == fence_mark[1] else fence or fence_mark[1]
			continue
		if re.match(r"[@\\]code\b", stripped):
			is_code = True
		if fence or is_code:
			# コード例は，其の開始の後で最初の `\\endcode` で閉じる（開始と同じ行の物を含む）
			is_code = is_code and is_code_example_open(stripped, True)
			continue
		head: re.Match[str]|None = re.match(r"[@\\]\w+(?=\s|$)|[-*+][ \t]+[A-Za-z]+|#[ \t]+.*?(?=[ \t]*$)", stripped)
		if head:
			spellings.append(head[0])
	# 頭の記法の綴りの返戻
	return spellings

def doc_record_key(lang: str, comment: Node) -> str:
	"""ドキュメントの記録の本文を，同義の記法を揃え，正規化が変える字（空白・句点・読点）を除いた形で返す
	本文の文字数 B に対して O(B)
	引数：
		lang: 言語キー
		comment: ドキュメントのコメント
	戻値：
		記録の照合用の本文
	"""
	body: str = node_doc_body(lang, comment)
	# 項目の頭の記法を揃えた本文の返戻
	return comment_text_key(
		"".join(doc_description("\n".join(doc_unified_head(lang, line) for line in body.split("\n")), lang, is_document=True))
	)

def doc_spelling_problem(
	lang: str,
	before: list[Node],
	after: list[Node],
	is_partial: bool = False,
	has_input_error: bool = True
) -> str:
	"""ドキュメントの記録の保持，同義の記法の揃えと記法の保持を照合する（整形仕様 8.1.2, 8.4.4, 8.4.6, 8.4.8, 8.5.2）
	揃えるドキュメントの項目は製品が揃える同義の綴（採用形式の表が其の言語の行に綴りを示す項目）を持たず，エラーを持つ定義のドキュメントの項目は入力の綴りの儘とする
	同期しない定義（エラーを持つ定義と，元から其の形式として読めないドキュメントを持つ定義）と，関数の外の定義でない説明対象（宣言・型・メンバー）のドキュメントは，纏め・統合・項目の加除と寄せを行わず，記録の数と各記録の本文を保つ
	同期する定義へ通常コメントを統合した後のドキュメントは其の形式として読め，同期する定義の前の採用形式へ出力出来る複数のドキュメントは１つへ纏める
	入力と候補の記録は，説明対象（関数の定義，其の他は最も外側の構文）毎に分け，意味の比較が対応付けた説明対象の間で照らす（本文の並びで別々に同定しない）
	意味の比較が此の木の組で対応を持たない時は，保護本文の照合が等しいと確かめたエラーの組を含む定義の組を，エラーを持つ定義の対応とする
	定義でない説明対象の纏めは，入力の連続する記録の本文が候補の１つの記録の本文に為る物として見る
	ノード数 N・原文の文字数 B・記録の数 C・記録の本文の総文字数 L・意味の比較の費用 S に対して O(N log(N+1)+B+C(C+L)+S)
	引数：
		lang: 言語キー
		before: 入力の木
		after: 候補の木
		is_partial: 部分整形の候補か（保護領域の外の構文の読みが入力と候補で揃わない為，同期しない定義の記法と記録の保持だけを照らす）
		has_input_error: 比較用に読み直した入力がエラーを持つか（偽なら，此の木のエラーはパーサーの制限を適応で読む物で，エラーを持つ定義に数えない，整形仕様 5.4, 5.5）
	戻値：
		違反の種類，保存時は空文字列
	"""
	functions: frozenset[str] = frozenset(TRANSFORM_FUNCTIONS.get(lang, set()))
	# 側毎の，ドキュメントと其の後続の構文から始まる関数の定義と最も外側の構文（説明対象），子毎の親
	attached: list[list[tuple[Node, Node|None, Node|None]]] = []
	side_parents: list[dict[Node, Node]] = []
	for roots in before, after:
		_, _, comments, _ = comment_layout(roots)
		leaves: list[Node] = [node for node, _, _ in source_leaves(roots) if not is_comment(node.type)]
		leaf_starts: list[int] = [node.start for node in leaves]
		parents: dict[Node, Node] = tree_parents(roots, True, False)
		owners: list[tuple[Node, Node|None, Node|None]] = []
		for comment in comments:
			if not is_doc_notation(lang, comment.text):
				continue
			leaf_idx: int = bisect_left(leaf_starts, comment.end)
			outer: Node|None = leaves[leaf_idx] if leaf_idx < len(leaves) else None
			function: Node|None = None
			while outer is not None:
				function = outer if outer.type in functions else function
				if (parent := parents.get(outer)) is None or parent.start < comment.end:
					break
				outer = parent
			# 定義で終わるラッパー（`template`・`export`・装飾子等）の中の定義
			descendants: list[Node] = [outer] if function is None and outer is not None else []
			while descendants and function is None:
				node: Node = descendants.pop()
				if node.type in functions and node.end == outer.end:
					function = node
				descendants.extend(child for child in node.children if child.end == outer.end)
			owners.append((comment, function, outer))
		attached.append(owners)
		side_parents.append(parents)
	# エラーを持つ定義
	erroneous: set[Node] = set()
	for _, function, _ in attached[0] if has_input_error else ():
		# 先頭の未知の型の直後に余る型の語のエラーは，整形が前置属性として読む適応であり，エラーを持つ定義に数えない（整形仕様 5.4）
		adapted: Node|None = adapted_prefix_error(function) if function is not None and lang in DOC_DOXYGEN_LANGS else None
		if function is not None and has_error([child for child in function.children if child is not adapted]):
			erroneous.add(function)
	# 側毎のドキュメントの記録（囲みの記録と，同じ説明対象へ空白だけを挟んで続く同じ記号の行形式の記録の列）の，本文・説明対象の関数と構文・読めないか・項目の記法の綴・コメント
	documents: list[list[tuple[str, Node|None, Node|None, bool, list[str], list[Node]]]] = []
	for roots, owners in zip((before, after), attached):
		source: str = roots[0].source or roots[0].text if roots else ""
		groups: list[list[tuple[Node, Node|None, Node|None]]] = []
		for comment, function, outer in owners:
			mark: re.Match[str]|None = re.match(r"//[/!]|#", comment.text)
			previous: tuple[Node, Node|None, Node|None]|None = groups[-1][-1] if groups else None
			if (
				previous is not None and mark is not None and previous[0].text.startswith(mark[0]) and previous[1:] == (function, outer) and
				not source[previous[0].end:comment.start].strip()
			):
				groups[-1].append((comment, function, outer))
			else:
				groups.append([(comment, function, outer)])
		documents.append(
			[
				(
					"".join(doc_record_key(lang, comment) for comment, _, _ in group),
					group[0][1],
					group[0][2],
					is_doc_unreadable(
						lang,
						"\n".join(node_doc_body(lang, comment) for comment, _, _ in group),
						lang == "java" and group[0][0].text.startswith("///")
					),
					[spelling for comment, _, _ in group for spelling in doc_tag_spellings(lang, comment)],
					[comment for comment, _, _ in group]
				) for group in groups
			]
		)
	# 本文の無い記録は他の記録の区間に含めない
	documents = [[document for document in side if document[0]] for side in documents]
	# 側毎の説明対象（関数の定義，其の他は最も外側の構文）毎の記録（原文の順）
	owned: list[dict[Node, list[tuple[str, Node|None, Node|None, bool, list[str], list[Node]]]]] = [{}, {}]
	for side, side_documents in enumerate(documents):
		for document in side_documents:
			if (owner := document[1] if document[1] is not None else document[2]) is not None:
				owned[side].setdefault(owner, []).append(document)
	# 入力の説明対象毎の候補の説明対象は，意味の比較が対応付けた構文から引く
	# 此の木の組で意味の比較が木の対応を持たない（エラーを持つ定義を含む）時は，保護本文の照合が等しいと確かめたエラーの組から，エラーを持つ定義の対応を引く（整形仕様 5.4）
	counterparts: dict[Node, Node] = dict(structure_correspondence(lang, before, after) or {})
	if not counterparts:
		side_erroneous: list[list[Node]] = [[], []]
		for side, roots in enumerate((before, after)):
			pending_functions: list[Node] = list(roots)
			while pending_functions:
				node = pending_functions.pop()
				if node.type in functions:
					adapted = adapted_prefix_error(node) if lang in DOC_DOXYGEN_LANGS else None
					if has_error([child for child in node.children if child is not adapted]):
						side_erroneous[side].append(node)
				pending_functions.extend(node.children)
		# 保護本文の照合（エラーの本文・種類・前後のトークンの原文の順の列）が等しい時に限り，其の照合が確かめた対応からエラーを持つ定義の対応を引く（整形仕様 5.4）
		protected: list[tuple[list[Node], tuple[tuple[str, str, str, str], ...]]] = [
			protected_error_tree(lang, roots) for roots in (before, after)
		]
		if protected[0][1] == protected[1][1]:
			# 保護領域を除いた木の各ノードは原文のノードの範囲を保つ為，範囲と種類で原文の定義へ戻す
			places: list[dict[tuple[int, int, str], Node]] = [
				{ (function.start, function.end, function.type): function for function in found } for found in side_erroneous
			]
			# 保護領域を除いた外側の構造の意味の比較が対応付けた定義の組
			copies: dict[Node, Node] = {}
			if is_structure_allowed(lang, protected[0][0], protected[1][0], ((), ()), ((), ()), copies):
				counterparts.update(
					(
						places[0][original.start, original.end, original.type],
						places[1][candidate.start, candidate.end, candidate.type]
					) for original, candidate in copies.items() if (original.start, original.end, original.type) in places[0] and
					(candidate.start, candidate.end, candidate.type) in places[1]
				)
			# 外側の構造が此の木の組の読みで揃わない時は，保護本文の照合の一致が定める順の１対１のエラーの組を含む定義の組とする
			starts: list[list[int]] = []
			for copied, _ in protected:
				found_starts: list[int] = []
				pending_copies: list[Node] = list(reversed(copied))
				while pending_copies:
					part: Node = pending_copies.pop()
					if part.type == "protected_error":
						found_starts.append(part.start)
					else:
						pending_copies.extend(reversed(part.children))
				starts.append(found_starts)
			def erroneous_owner(side: int, position: int) -> Node|None:
				"""エラーの位置を含む最も内側のエラーを持つ定義を返す
				エラーを持つ定義の数 F に対して O(F)
				引数：
					side: 側（入力は０，候補は１）
					position: エラーの始まり
				戻値：
					定義，無ければ `None`
				"""
				# 最も内側の定義の返戻
				return min(
					(function for function in side_erroneous[side] if function.start <= position < function.end),
					key=lambda function: function.end - function.start,
					default=None
				)
			for original_start, candidate_start in zip(*starts):
				original_owner: Node|None = erroneous_owner(0, original_start)
				candidate_owner: Node|None = erroneous_owner(1, candidate_start)
				if original_owner is not None and candidate_owner is not None and original_owner not in counterparts:
					counterparts[original_owner] = candidate_owner
	sources: dict[Node, Node] = { candidate: original for original, candidate in counterparts.items() if original in owned[0] }
	# 記法の揃えを照らさない候補の記録（全てのドキュメントの記法を保つ同期しない定義の物，整形仕様 8.4.8）
	preserved: set[int] = set()
	for owner, records in owned[0].items():
		candidate_records: list[tuple[str, Node|None, Node|None, bool, list[str], list[Node]]] = (
			owned[1].get(counterparts[owner], []) if owner in counterparts else []
		)
		if records[0][1] is not None and (owner in erroneous or any(record[3] for record in records)):
			if (
				owner not in counterparts or
				[(record[0], record[4]) for record in records] != [(record[0], record[4]) for record in candidate_records]
			):
				# 同期しない定義のドキュメントの纏め・統合・項目の加除と寄せ・記法の変更・脱落の返戻（整形仕様 8.4.8）
				return "ドキュメント破壊"
			preserved.update(id(record) for record in candidate_records)
			continue
		# 纏めの対象は定義へ所属する物で，ファイルを説明対象とするタグを持つ物と内側のドキュメント記法の物を含めない（整形仕様 8.1.2，8.4.6）
		merged: list[tuple[str, Node|None, Node|None, bool, list[str], list[Node]]] = [
			record for record in records if not (
				lang == "rust" and record[5][0].text.startswith(("//!", "/*!")) or any(
					re.search(r"^\s*(?:\*\s*)?[@\\](?:file|fileoverview|overview)\b", node_doc_body(lang, comment), re.M) for comment in record[5]
				)
			)
		]
		if (
			not is_partial and records[0][1] is not None and lang != "csharp" and len(merged) > 1 and owner in counterparts and
			len(candidate_records) > 1 and any(child.type in TRANSFORM_BODIES for child in owner.children) and
			len({ lang == "java" and record[5][0].text.startswith("///") for record in merged }) == 1
		):
			# 同期する定義（本体を持つ物）の前の採用形式へ出力出来る複数のドキュメント（本文の解釈が同じ形式の物）を１つへ纏めない候補の返戻（整形仕様 8.4.6）
			return "ドキュメント破壊"
	# 定義でない説明対象（関数の外の宣言・型・メンバー）の複数のドキュメントの纏めは，入力の連続する記録の本文が候補の１つの記録の本文に為る物として，記録の本文の並びで見る（整形仕様 8.1.2，8.4.6）
	is_separate: list[bool] = []
	for _, function, outer, _, _, _ in documents[0]:
		# 関数の本体の中の文に付いた物は通常コメントとして扱う（整形仕様 8.1.2）
		ancestor: Node|None = side_parents[0].get(outer) if function is None and outer is not None else None
		while ancestor is not None and ancestor.type not in functions:
			ancestor = side_parents[0].get(ancestor)
		is_separate.append(function is None and outer is not None and ancestor is None)
	if not is_partial and (
		any(
			last - first > 1 and all(is_separate[first:last]) for first, last, _, _ in
			comment_matches([document[0] for document in documents[0]], [document[0] for document in documents[1]])
		) or any(
			function is not None and unreadable and (
				(original := sources.get(function)) is None or
				[record[0] for record in owned[0][original]] != [record[0] for record in owned[1][function]]
			) for _, function, _, unreadable, _, _ in documents[1]
		)
	):
		# 定義でない説明対象の複数のドキュメントの纏めと，通常コメントの統合・項目の加除で其の形式として読めなく為った同期する定義のドキュメント（整形仕様 8.4.4）の返戻
		return "ドキュメント破壊"
	if is_partial or lang not in DOC_UNIFIED_TAGS and lang not in DOC_FOLDED_TAGS and lang not in DOC_ITEM_WORDS:
		# 揃えを照らさない部分整形の候補と，揃える綴りの表を持たない言語の返戻
		return ""
	for document in documents[1]:
		_, function, _, _, spellings, comments = document
		if (
			id(document) in preserved or lang == "java" and function is not None and comments[0].text.startswith("///") and
			any(owner is function and other.text.startswith("/**") for other, owner, _ in attached[1])
		):
			# 同期の対象と本文の解釈が異なり纏めない Markdown 形式の物（整形仕様 8.4.6）は揃えを照らさない
			continue
		if any(doc_unified_head(lang, spelling) != spelling for spelling in spellings):
			# 採用形式の表が綴りを示す項目の綴りを揃えない候補の返戻
			return "ドキュメント破壊"
	# 揃えと保持を満たす結果の返戻
	return ""

def doc_item_consumption(
	lang: str,
	target: str,
	input_index: DocIndex,
	candidate_index: DocIndex,
	left: list[DocItem],
	right: list[DocItem],
	nearby: Counter[str],
	ordinary: Counter[str]
) -> Counter[str]|None:
	"""入力の説明項目と候補の説明項目を保持記録の区間毎に照合し，候補が消費した入力の通常コメントを除く
	項目数 N・説明対象の仮引数の数 P・保持記録の区間数 I・説明対象の構文のノード数 S に対して O(N log(N+1) + P + IS)
	引数：
		lang: 入力の言語
		target: 説明対象の見出
		input_index: 入力の範囲と所有者の観測
		candidate_index: 候補の範囲と所有者の観測
		left: 入力の説明項目と保持記録
		right: 候補の説明項目と保持記録
		nearby: 入力で説明対象の範囲（直前のコードの後から説明対象の終わり迄）に在ったコメントの本文
		ordinary: 入力の未対応の通常コメントの本文
	戻値：
		一致する場合は残りの通常コメントの本文，一致しない場合は `None`
	"""
	# ディレクティブ記法の記録は呼出側が別に照合する為，説明の照合から除く
	left = [item for item in left if item[0] != "\0kept"]
	right = [item for item in right if item[0] != "\0kept"]
	# 区間毎の照合
	bindings: dict[tuple[str, str], int]|None = doc_c_parameter_bindings(input_index, target)
	owner: Node|None = input_index.targets.get(target)
	# 説明対象の前（直前のコードの後から）に元から其の形式として読めないドキュメントを持つ定義は同期しない（整形仕様 8.4.8）
	has_unreadable_doc: bool = False
	if owner is not None:
		code_idx: int = bisect_left(input_index.code_positions, owner.start)
		previous: int = input_index.code_positions[code_idx - 1] + 1 if code_idx else 0
		comment_starts: list[int] = [comment.start for comment in input_index.comments]
		window: list[Node] = input_index.comments[bisect_left(comment_starts, previous):bisect_left(comment_starts, owner.start)]
		has_unreadable_doc = any(
			is_doc_notation(lang, comment.text) and
			is_doc_unreadable(lang, node_doc_body(lang, comment), lang == "java" and comment.text.startswith("///")) for comment in window
		)
	# Swift，Kotlin の仮引数の順は，型の中の関数型の仮引数名・既定値の参照名を読まず，仮引数の宣言名だけから決める
	binding_positions: dict[str, list[int]] = {}
	if lang in ("swift", "kotlin") and owner is not None:
		# Swift は宣言の直下の仮引数の内部名，Kotlin は仮引数列の各仮引数の最初の名前
		groups: list[Node] = (
			[owner] if lang == "swift" else [child for child in owner.children if child.type == "function_value_parameters"]
		)
		parameters: list[Node] = [child for group in groups for child in group.children if child.type == "parameter"]
		for position, parameter in enumerate(parameters):
			if binding := next(
				(child for child in parameter.children if child.type == "simple_identifier" and (lang == "kotlin" or child.field == "name")),
				None
			):
				binding_positions.setdefault(doc_name(binding.text), []).append(position)
	for items in left, right:
		for idx, (kind, name, description) in enumerate(items):
			if (
				kind == "param" and doc_param_position(bindings, target, name, "typeparam") < len(target) and
				doc_param_position(bindings, target, name, "param") == len(target)
			):
				items[idx] = "typeparam", name, description
	left_intervals: list[list[DocItem]] = doc_intervals(left)
	right_intervals: list[list[DocItem]] = doc_intervals(right)
	if len(left_intervals) != len(right_intervals):
		# 保持記録の境界の追加・欠落の拒否
		# 保持記録の境界が増減する場合の不一致の返戻
		return None
	for left, right in zip(left_intervals, right_intervals):
		# シグネチャの順に入力側だけを同期する
		# 候補の項目順は読み取った儘にする
		inner: list[DocItem] = [item for item in left if item[0].startswith("overload:")]
		left = [item for item in left if not item[0].startswith("overload:")]
		# 同期するのは名前付関数の定義の説明で，エラーを持つ定義（見出に限らず本体にエラーを持つ物を含む）は入力の項目順の儘で照合する（整形仕様 8.4）
		# 先頭の未知の型の直後に余る型の語のエラーは，整形が前置属性として読む適応であり，エラーを持つ定義に数えない（整形仕様 5.4）
		adapted: Node|None = adapted_prefix_error(owner) if owner is not None and lang in ("c", "cpp", "h") else None
		is_header_valid: bool = (
			len(re.findall(r"\((?:ERROR|MISSING|protected_error)[ )]", target)) == (adapted is not None) and
			not re.search(r"\((?:MISSING|protected_error)[ )]", target)
		)
		is_definition: bool = (
			owner is not None and owner.type in TRANSFORM_FUNCTIONS.get(lang, set()) and input_index.body_of.get(owner) is not None
		)
		is_synchronized: bool = (
			is_header_valid and is_definition and not has_unreadable_doc and
			not has_error([child for child in owner.children if child is not adapted])
		)
		# 寄せの順を持つ言語は，全ての項目を其の順の種類の順に並べ，其の順に無い種類を其の後へ原文の順で置く（整形仕様 8.4.9）
		order: tuple[str|tuple[str, ...]|frozenset[str], ...]|None = DOC_ITEM_ORDER.get(lang)
		# シグネチャと同期して寄せるのは仮引数・戻値の項目だけで，失敗条件等の其の他の項目は順を保つ（整形仕様 8.4.7，8.4.9）
		kinds: tuple[str, ...] = (
			("param", "typeparam", "return", "unbound:param", "unbound:typeparam") if
			order is None else
			tuple(kind for item in left if is_doc_table_item(kind := item[0]))
		)
		params: list[DocItem] = [item for item in left if item[0] in kinds]
		if is_synchronized:
			seen: Counter[str] = Counter()
			ordered: list[tuple[tuple[int, int], int, int, DocItem]] = []
			for ordinal, item in enumerate(params):
				kind, name, description = item
				# 名前を読めない仮引数・型仮引数の項目は，シグネチャに対応しない物として其の種類の対応しない項目と共に原文の順で置く（整形仕様 8.4.2，8.4.9）
				base: str = kind.removeprefix("unbound:")
				# 仮引数・型仮引数・戻値の外の種類は原文の順
				position: int = (
					len(target) if
					base != kind else
					doc_param_position(bindings, target, name, kind) if kind in ("param", "typeparam", "return") else 0
				)
				if kind == "param" and (positions := binding_positions.get(name.split("\0", 1)[0])):
					position = positions[min(seen[name], len(positions) - 1)]
					seen[name] += 1
				rank: tuple[int, int] = (
					doc_table_rank(order, base) if order is not None else ({ "typeparam": 0, "param": 1, "return": 2 }[base], 0)
				)
				ordered.append((rank, position, ordinal, item))
			params = [entry[3] for entry in sorted(ordered)]
		# 寄せるのは統合と同期の物だけで（整形仕様 8.4.9），同期しない説明（定義でない物のドキュメントは纏めもしない，整形仕様 8.1.2，8.4.6）は項目の位置を入力の儘とする
		insertion: int = next((idx for idx, item in enumerate(left) if item[0] in kinds), len(left))
		arranged: list[DocItem] = [
			*[item for item in left[:insertion] if item[0] not in kinds],
			*params,
			*[item for item in left[insertion:] if item[0] not in kinds],
			*inner
		] if is_synchronized else [*left, *inner]
		left = [
			("summary", "", tuple(part for item in arranged if item[0] == "summary" for part in item[2])),
			*[item for item in arranged if item[0] != "summary"]
		]
		right = [
			("summary", "", tuple(part for item in right if item[0] == "summary" for part in item[2])),
			*[item for item in right if item[0] != "summary"]
		]
		if lang == "go" and left[0][2] != right[0][2] and (
			name_match := re.search(
				r"\(" + ("field_identifier" if "(method_declaration " in target else "identifier") + r" '([^']+)'\)",
				doc_target_header(target)
			)
		):
			for parts in (*left[0][2], name_match[1]), (name_match[1], *left[0][2]):
				if right[0][2] == parts:
					right[0] = left[0]
					break
		if (
			left != right and left[0][0] == right[0][0] == "summary" and right[0][2][:len(left[0][2])] == left[0][2] and
			(owner_node := input_index.targets.get(target, candidate_index.targets.get(target))) is not None and
			owner_node.type not in TRANSFORM_FUNCTIONS.get(lang, set()) and not Counter(right[0][2][len(left[0][2]):]) - ordinary and
			not Counter(right[0][2][len(left[0][2]):]) - nearby
		):
			# 同期しない定義の説明の後へ移した入力の通常コメントは，説明の改変でない（整形仕様 8.4，8.5）
			# 移せるのは入力で其の説明対象の前・中に在った物だけで，別の構文に所属したコメントを移した物は所属の変更である（整形仕様 8.1，8.5）
			# 入力で説明を持たず，畳んだ本体のメンバーの説明を寄せた説明対象は，候補の定義で同期するかを決める
			ordinary = ordinary - Counter(right[0][2][len(left[0][2]):])
			right[0] = left[0]
		if lang == "csharp" and right != left and Counter(right[0][2]) == Counter(left[0][2]) and right[1:] == left[1:]:
			# C# は統合する説明を最初の開始・終了の対の概要の要素の内容とする為，概要の本文の並びは要素の間で変わる（整形仕様 8.4）
			right = left
		if right != left:
			# 既存の説明項目の破壊の不一致の返戻
			return None
	# 一致した場合の残りの通常コメントの本文の返戻
	return ordinary

def doc_declarators(target: str) -> tuple[str, tuple[str, ...]]:
	"""宣言の共通見出と，表現の分割・統合に対応する宣言子を返す
	見出の文字数 B に対して O(B)
	引数：
		target: 説明対象の正規形
	戻値：
		共通の見出と原文順の宣言子
	"""
	# 宣言の共通部分と宣言子の分離
	if (
		"(var_spec " in target and (match := re.search(r"\(var_spec ((?:\(identifier '(?:[^'\\]|\\.)*'\)\s*)+)", target)) is not None
	):
		bindings: tuple[str, ...] = tuple(item[0] for item in re.finditer(r"\(identifier '(?:[^'\\]|\\.)*'\)", match[1]))
		# 宣言の共通部分と束縛の列の返戻
		return target[:match.start(1)] + target[match.end(1):], bindings
	parts: list[str] = []
	common: list[str] = []
	begin: int = 0
	# C 系の宣言の直下の宣言子（初期化の有無に依らない）を，型・修飾子と分けて宣言子毎に読む
	head: int = len(target) - len(doc_target_header(target))
	spans: list[tuple[int, int]] = []
	if (declaration := re.match(r"\((?:declaration|field_declaration) ", target[head:])) is not None:
		pos: int = head + declaration.end()
		while pos < len(target) and target[pos] != ")":
			if target[pos] != "(":
				pos += 1
				continue
			end: int = doc_sexpr_end(target, pos)
			if re.match(
				r"\((?:array_declarator|field_identifier|identifier|init_declarator|pointer_declarator|reference_declarator) ",
				target[pos:end]
			):
				spans.append((pos, end))
			pos = end
	if not spans:
		spans = [
			(match.start(), doc_sexpr_end(target, match.start())) for match in
			re.finditer(r"\((?:init_declarator|variable_declarator)\b", target)
		]
	for start, end in spans:
		if start < begin:
			continue
		common.append(target[begin:start].rstrip())
		parts.append(target[start:end])
		begin = end
	common.append(target[begin:])
	# 宣言子以外の所属・型・修飾子を保った対応の返戻
	return "".join(common), tuple(parts)

def is_doc_skeleton(part: str) -> bool:
	"""説明の無い補完骨格のタグの論理行か調べる
	論理行の文字数 B に対して O(B)
	引数：
		part: 説明の論理行
	戻値：
		説明の無い仮引数・戻値のタグだけの行なら真
	"""
	# 骨格のタグの照合の返戻
	return re.fullmatch(r"[@\\](?:param|tparam|typeparam)\s+\S+|[@\\](?:return|returns)", part) is not None

def is_member_doc_derived(documents: list[tuple[str, ...]], sources: list[tuple[str, ...]]) -> bool:
	"""候補のメンバーの説明の各論理行が，入力の同じメンバー又は其の内側のメンバーの説明に在ったか調べる
	畳んだ値の中のメンバーの説明は，其の値を持つ外側のメンバーの前へ移って良い（整形仕様 8.5）
	候補の論理行数 N・入力の論理行数 M に対して O(NM)
	引数：
		documents: 候補のメンバーの説明（先頭は名前の経路，説明の無い補完骨格を除いて照合する）
		sources: 入力のメンバーの説明（先頭は名前の経路）
	戻値：
		全ての論理行を入力から重複無く導けるなら真
	"""
	# 文毎に分けた説明も同じ根拠とする為，説明の論理行毎に照合する
	remaining: list[tuple[list[str], str]] = [(item[0].split(" ", 1)[-1].split("/"), part) for item in sources for part in item[1:]]
	for document in documents:
		path: list[str] = document[0].split(" ", 1)[-1].split("/")
		for part in document[1:]:
			if is_doc_skeleton(part):
				# 説明の無い補完骨格は既存の説明の改変でない
				continue
			match: int = next((idx for idx, item in enumerate(remaining) if item[1] == part and item[0][:len(path)] == path), -1)
			if match < 0:
				# 入力から導けない論理行の偽の返戻
				return False
			remaining.pop(match)
	# 全ての論理行を導けた真の返戻
	return True

def member_name(lang: str, member: Node) -> str:
	"""値のメンバーの名前の正規形を返す
	名前のノード数 N に対して O(N)
	引数：
		lang: 言語キー
		member: 値のメンバー
	戻値：
		名前の正規形
	"""
	# 最初の名前付の子の正規化
	name_node: Node = next((child for child in member.children if child.kind == "N" and not is_comment(child.type)), member)
	# 名前の正規形の返戻
	return " ".join(sexpr(norm) for norm in normalize(name_node, lang))

def doc_frame_body(lang: str, body: tuple[str, ...]) -> tuple[str, ...]:
	"""説明の比較表現を求め，通常形式へ移した同じ本文も照合する
	本文長 B に対して O(B)
	引数：
		lang: ドキュメント形式の言語
		body: 記法を除いた本文
	戻値：
		説明項目とメタデータを保った比較の単位
	"""
	# 配列の枠を持つ言語の判定
	if lang not in ARRAY_LANGS:
		# タグの読替を要しない本文の返戻
		return body
	items: list[DocItem] = doc_items(lang, "\n".join(body))
	items = [
		("summary", "", tuple(part for item in items if item[0] == "summary" for part in item[2])),
		*[item for item in items if item[0] != "summary"]
	]
	empty_tags: tuple[str, ...] = tuple(
		"\0tag:" + line.strip() for line in "\n".join(body).splitlines() if re.fullmatch(
			r"[@\\](?!(?:param|return|returns|tparam|typeparam|throws)\b)[A-Za-z_][\w-]*",
			line.strip()
		)
	)
	# 説明・対象・空のメタデータを保持した本文の返戻
	return (*tuple(repr((kind, name, part)) for kind, name, description in items for part in description), *empty_tags) or body

def tree_parents(roots: list[Node], should_include_top: bool = False, should_include_embedded: bool = True) -> dict[Node, Node]:
	"""根を除く各ノードの親を１度の走査で記録する
	ノード数 N に対して O(N)
	引数：
		roots: 原文の木
		should_include_top: 根の直下のノードの親（根）も記録するか
		should_include_embedded: 埋込内容（型が `embedded:` で始まるノード）と其の中も記録するか
	戻値：
		ノード毎の親
	"""
	# 根（又は根の直下の子）から下の親の記録
	parents: dict[Node, Node] = {}
	pending: list[Node] = list(roots) if should_include_top else [child for root in roots for child in root.children]
	while pending:
		node: Node = pending.pop()
		for child in node.children:
			if should_include_embedded or not child.type.startswith("embedded:"):
				parents[child] = node
				pending.append(child)
	# 親の表の返戻
	return parents

def doc_member_frames(
	lang: str,
	roots: list[Node],
	should_include_ordinary: bool = False,
	index: DocIndex|None = None,
	should_include_enclosed: bool = False
) -> (
	tuple[dict[str, list[tuple[str, ...]]], dict[str, list[tuple[str, ...]]], dict[str, list[int]], dict[str, tuple[int, int]]]
):
	"""通常形式へ変換する値のメンバーの説明と，配置先の独立した本文を返す
	インデックスと位置照会の費用 I・本文量 B・他の配置枠に含まれない配置枠の正規化費用の総和 H・配置枠の数 F に対して O(I+B+H+F log(F+1))（見出は内側の配置枠を要約で表す為，見出の文字数の総和は H に比例する）
	引数：
		lang: 比較する言語
		roots: 原文範囲を共有する構文木
		should_include_ordinary: 通常形式へ変換した候補のメンバーの所属も読むか
		index: 同じ入力で共有する範囲と所有者の観測
		should_include_enclosed: メンバーの値の中（関数の本体等）のコメントも，囲むメンバーの説明の根拠として読むか
	戻値：
		構文上の配置枠毎の入力ドキュメント，全ての独立した候補本文，其の各本文の原文の開始位置と配置枠の原文の範囲
	"""
	# 値のメンバーの説明の収集
	index = index if index is not None else DocIndex(lang, roots)
	index.identify()
	keys: dict[Node, str] = {}
	spans: dict[str, tuple[int, int]] = {}
	counts: Counter[tuple[int, str]] = Counter()
	# コメントの無い木では配置枠を正規化せず，深い式の全文の不要な複写を避ける
	used: set[Node] = set()
	assigned: list[tuple[Node, Node, Node|None]] = []
	member_lists: dict[Node, tuple[list[Node], list[int]]] = {}
	parents: dict[Node, Node] = tree_parents(roots)
	for comment in index.comments:
		frame: Node|None = index.frame_of.get(comment)
		container: Node|None = index.container_of.get(comment)
		previous_idx: int = bisect_right(index.frame_ends, comment.start) - 1
		# 内側の配置枠の後の同じ行の行末コメントは，外側の配置枠や後続のメンバーでなく其の配置枠に属する（整形仕様 8.1）
		# 配置枠の後の要素の区切のカンマは其の配置枠で終わる行のコードであり，其の後の行末コメントも其の配置枠に属する
		if (
			(previous := index.finished_frames[previous_idx] if previous_idx > -1 else None) is not None and
			(frame is None or frame.start <= previous.start and previous.end <= frame.end)
		):
			code_idx: int = bisect_left(index.code_positions, previous.end)
			gap_idx: int = bisect_left(index.code_positions, comment.start)
			if (
				bisect_left(index.newlines, previous.end) == bisect_left(index.newlines, comment.start) and gap_idx - code_idx < 2 and
				all(index.code[pos] == "," for pos in index.code_positions[code_idx:gap_idx])
			):
				frame = previous
				container = None if container is not None and container.start < previous.start else container
		idx: int = bisect_left(index.frame_starts, comment.end)
		following: Node|None = index.ordered_frames[idx] if idx < len(index.frame_starts) else None
		if frame is not None and following is not None and following.end <= frame.end and container is None:
			ancestor: Node|None = parents.get(following)
			while ancestor is not None and ancestor is not frame and ancestor.type not in DOC_BODIES | DOC_CONTAINERS:
				ancestor = parents.get(ancestor)
			if ancestor is frame:
				frame = following
		if frame is None:
			frame = following
			decl_idx: int = bisect_left(index.starts, comment.end)
			if frame is not None and decl_idx < len(index.starts) and index.starts[decl_idx] < frame.start:
				continue
			# コメントの後に始まるコードの内側の配置枠は，其のコードの前のコメントの配置枠でない
			ancestor: Node|None = parents.get(frame) if frame is not None else None
			while ancestor is not None and comment.end <= ancestor.start:
				if ancestor.start < frame.start:
					frame = None
					break
				ancestor = parents.get(ancestor)
		if frame is None:
			continue
		# 文の終端の区切の直前の文中コメントは，後続のコードが移った時に区切の前へ置いた物を含め，其の文の外の配置枠に属する（整形仕様 8.5 の文中の配置）
		if (
			container is None and frame.children and frame.children[-1].type == ";" and frame.children[-1].start >= comment.end and
			(next_code := bisect_left(index.code_positions, comment.end)) < len(index.code_positions) and
			index.code_positions[next_code] == frame.children[-1].start
		):
			frame = min(
				(outer for outer in index.frames if outer is not frame and outer.start <= frame.start and frame.end <= outer.end),
				key=lambda outer: outer.end - outer.start,
				default=frame
			)
		member: Node|None = None
		if container is not None:
			if container not in member_lists:
				children: list[Node] = [child for child in container.children if child.kind == "N" and not is_comment(child.type)]
				member_lists[container] = children, [child.start for child in children]
			children, starts = member_lists[container]
			idx = bisect_left(starts, comment.end)
			# メンバーの値の内側（配列の要素等）のコメントは，後続のメンバーの説明でない
			is_initial_member: bool = not idx
			is_enclosed: bool = bool(idx) and comment.start < children[idx - 1].end
			line_idx: int = bisect_left(index.newlines, comment.start) - 1
			code_idx: int = bisect_left(index.line_positions, index.newlines[line_idx] + 1 if -1 < line_idx else 0)
			after_idx: int = bisect_left(index.line_positions, comment.end)
			# 同じ行のコードの後の行末コメント（後に同じ行のコードが無い物）は，後続のメンバーでなく其の行で終わるメンバーの説明とする（整形仕様 8.1）
			if idx and code_idx < len(index.line_positions) and index.line_positions[code_idx] < comment.start and (
				after_idx == len(index.line_positions) or
				bisect_left(index.newlines, index.line_positions[after_idx]) > bisect_left(index.newlines, comment_notation_end(comment))
			):
				idx -= 1
			member = children[idx] if idx < len(children) and not is_enclosed and not (
				should_include_ordinary and not is_doc_notation(lang, comment.text) and is_initial_member and
				code_idx < len(index.line_positions) and index.line_positions[code_idx] < comment.start
			) else None
		used.add(frame)
		assigned.append((comment, frame, member))
	# 配置枠の正規形は，他の配置枠に含まれない配置枠毎に１度だけ正規化し，其の中の配置枠は其の正規化が記録した正規形から引く（ネストした部分木を重ねて正規化しない）
	frame_norms: dict[Node, list[NormNode]] = {}
	outer_end: int = -1
	for frame in index.ordered_frames if used else ():
		if frame.end <= outer_end:
			continue
		outer_end = frame.end
		sources: dict[int, tuple[NormNode, Node|None]] = {}
		frame_norms[frame] = source_normalize(frame, lang, sources)
		for norm, node in sources.values():
			if node is not None and node is not frame and node.type in DOC_FRAMES:
				frame_norms.setdefault(node, []).append(norm)
	# 配置枠の見出は内側の配置枠から求め，外側の見出の中の内側の配置枠の正規形は其の正規形の S 式の要約で表す（見出の等しさを保ち，ネストした本文を重ねて書かない）
	# 要約は正規形ノード (`id`) 毎に其の S 式だけから作る為，同じノードが他の位置に現れても同じ本文を表す（正規形ノードは `frame_norms` が保持し，`id` を使い回さない）
	headers: dict[Node, str] = {}
	digests: dict[int, str] = {}
	for frame in sorted(index.frames, key=lambda node: node.end - node.start) if used else ():
		if frame not in frame_norms:
			frame_norms[frame] = normalize(frame, lang)
		parts: list[str] = []
		for norm in frame_norms[frame]:
			parts.append(sexpr(norm, digests))
			digests.setdefault(id(norm), "(frame '" + hashlib.sha256(parts[-1].encode("utf-8", "surrogatepass")).hexdigest() + "')")
		headers[frame] = " ".join(parts)
	for frame in index.frames if used else ():
		# 同じ見出の別の出現を区別する為，コメント無の配置枠も数える
		parent_id: int = index.owner_ids.get(index.owners[frame], 0)
		header: str = headers[frame]
		identity: tuple[int, str] = parent_id, header
		counts[identity] += 1
		keys[frame] = str(parent_id) + "|" + header + "#" + str(counts[identity])
		spans[keys[frame]] = frame.start, frame.end
	docs: dict[str, list[tuple[str, ...]]] = {}
	all_comments: dict[str, list[tuple[str, ...]]] = {}
	starts: dict[str, list[int]] = {}
	# 空行もコードも挟まずに続く同じ所属の行コメントは，１つの本文として文と囲みを読む（整形仕様 8.3）
	# 行末の改行をコメントの範囲に含める文法（Rust のドキュメントの行コメント）では，其の改行を間の改行と読む
	grouped: list[tuple[Node, Node, Node|None, list[str]]] = []
	previous: Node|None = None
	for comment, frame, member in assigned:
		if (
			previous is not None and grouped[-1][1:3] == (frame, member) and not comment.text.startswith("/*") and
			not previous.text.startswith("/*") and is_doc_notation(lang, previous.text) == is_doc_notation(lang, comment.text) and
			re.fullmatch(r"[ \t]*\r?\n[ \t]*" if previous.text[-1:] != "\n" else r"[ \t]*", index.source[previous.end:comment.start])
		):
			grouped[-1][3].append(node_doc_body(lang, comment))
		else:
			grouped.append((comment, frame, member, [node_doc_body(lang, comment)]))
		previous = comment
	# ノード毎の親（初めて使う時に１度だけ求める）と，配置枠と其の中のノード毎の，配置枠の下から其のノード迄のメンバーの名前の経路
	member_parents: list[dict[Node, Node]] = []
	member_paths: dict[tuple[Node, Node], tuple[str, ...]] = {}
	def member_path(outer: Node, comment: Node) -> tuple[str, ...]:
		"""配置枠の下からコメントを囲む最も内側の構文迄の，メンバー（フィールドの初期化子・組）の名前の経路を返す
		初めて辿るノードの数に比例し，全ての呼出の和は木のノード数 N に対して O(N)（初回は親の表の O(N)）
		引数：
			outer: 配置枠
			comment: 配置枠の中のコメント
		戻値：
			外側から並べたメンバーの名前
		"""
		if not member_parents:
			member_parents.append(tree_parents(roots, True))
		parents: dict[Node, Node] = member_parents[0]
		path: list[Node] = []
		node: Node|None = parents.get(comment)
		while node is not None and node is not outer and (outer, node) not in member_paths:
			path.append(node)
			node = parents.get(node)
		if node is None:
			# 配置枠の外のコメント（囲むメンバーの無い物）の返戻
			return ()
		names: tuple[str, ...] = member_paths.get((outer, node), ())
		for part in reversed(path):
			if part.type in ("field_initializer", "initializer_pair", "pair"):
				names = *names, member_name(lang, part)
			member_paths[outer, part] = names
		# 経路の返戻
		return names
	# 説明対象の無いドキュメントの記法は製品が通常コメントへ変え，タグを読まない（整形仕様 8.3.3, 8.3.4, 8.4.3）
	attachment_tree: tuple[list[Node], list[int], dict[Node, Node], dict[int, list[int]]] = doc_attachment_tree(lang, roots)
	for comment, frame, member, bodies in grouped:
		# ドキュメントの記法の項目の頭のタグは，説明の正規化（和欧間の空白の除去等）の前の物理行の頭で揃えた綴りで読む（整形仕様 8.5.2）
		# 通常コメントの本文は揃えない
		is_doc: bool = is_doc_notation(lang, comment.text)
		joined: str = "\n".join(bodies)
		body: tuple[str, ...] = doc_description(
			"\n".join(doc_unified_head(lang, line) for line in joined.split("\n")) if is_doc else joined,
			lang if is_doc else "",
			is_document=is_doc and doc_attachment(lang, comment, attachment_tree)[1]
		)
		raw_body: tuple[str, ...] = body
		body = doc_frame_body(lang, body)
		all_comments.setdefault(keys[frame], []).append(raw_body)
		starts.setdefault(keys[frame], []).append(comment.start)
		if frame in index.opaque_frames:
			if should_include_ordinary or is_doc_notation(lang, comment.text) and not comment.text.startswith("=begin"):
				docs.setdefault(keys[frame], []).append(("\0target:", *body))
			continue
		if not should_include_ordinary and not (is_doc_notation(lang, comment.text) and not comment.text.startswith(("//!", "=begin"))):
			continue
		# メンバーは其の名前と，コメントを囲む外側のメンバーの名前の経路で識別し，値の中の許可変換で説明対象を変えない
		names: list[str] = list(member_path(index.frame_of.get(comment) or frame, comment))
		if member is not None and member.type in ("field_initializer", "initializer_pair", "pair"):
			docs.setdefault(keys[frame], []).append(
				("\0target:" + member.type + " " + "/".join((*names, member_name(lang, member))), *body)
			)
		elif should_include_enclosed and names:
			# コメントだけの本体等の説明は，其の値を持つメンバーの行の前へ移って良い（整形仕様 8.1，8.5）
			docs.setdefault(keys[frame], []).append(("\0target:enclosed " + "/".join(names), *body))
	# 値のメンバーと通常形式の配置枠の独立した読取の返戻
	return docs, all_comments, starts, spans

def is_doc_member_preserved(
	lang: str,
	before: list[Node],
	after: list[Node],
	input_index: DocIndex,
	candidate_index: DocIndex
) -> bool:
	"""直接の記法を失っても，値のメンバーの説明を同じ所有構文で照合する
	インデックス構築・正規化の費用 I・本文量 B・宣言子との文字照合費用 R・配置枠の数 F に対して O(I+B+R+F² log(F+1))
	引数：
		lang: 比較する言語
		before: 入力の木
		after: 候補の木
		input_index: 入力側の共有する観測
		candidate_index: 候補側の独立した観測
	戻値：
		説明の内容・順序・出現数と配置枠が保たれて居るなら真
	"""
	# 説明の所有構文の照合
	if False not in input_index.members:
		input_index.members[False] = doc_member_frames(lang, before, False, input_index)
	if True not in candidate_index.members:
		candidate_index.members[True] = doc_member_frames(lang, after, True, candidate_index)
	expected: dict[str, list[tuple[str, ...]]] = { key: list(items) for key, items in input_index.members[False][0].items() }
	originals: dict[str, list[tuple[str, ...]]] = { key: list(items) for key, items in input_index.members[False][1].items() }
	actual: dict[str, list[tuple[str, ...]]] = dict(candidate_index.members[True][0])
	candidates: dict[str, list[tuple[str, ...]]] = dict(candidate_index.members[True][1])
	# 宣言の分割・統合でも，説明する値を含む宣言子との対応を保つ
	candidate_parts_index: dict[tuple[str, str], str] = {}
	for key in candidates:
		common, parts = doc_declarators(key)
		for part in parts:
			candidate_parts_index[common, part] = key
	for key in list(expected):
		if key in candidates:
			continue
		common, parts = doc_declarators(key)
		members: list[str] = [document[0][len("\0target:"):] for document in expected[key]]
		if len(
			placements := {
				candidate_parts_index[common, part] for part in parts if (common, part) in candidate_parts_index and
				any(member in part for member in members)
			}
		) == 1:
			placement: str = next(iter(placements))
			expected.setdefault(placement, []).extend(expected.pop(key))
			originals.setdefault(placement, []).extend(originals.pop(key))
	# 波括弧の除去で後続境界の行が変わった独立コメントは，入力と候補の何方かにだけ在る配置枠から，其の配置枠を含む最も内側の共通の配置枠へ移る（整形仕様 8.5.4）
	# 移った後もコメントの原文の順は変わらない為，移った物を受け入れた配置枠の候補の本文は入力の原文の順の並びと照合する
	shared: list[str] = [key for key in candidates if key in originals]
	sides: tuple[tuple[dict[str, list[tuple[str, ...]]], dict[str, list[int]], dict[str, tuple[int, int]]], ...] = (
		(originals, input_index.members[False][2], input_index.members[False][3]),
		(candidates, candidate_index.members[True][2], candidate_index.members[True][3])
	)
	ordered: tuple[dict[str, list[tuple[int, tuple[str, ...]]]], dict[str, list[tuple[int, tuple[str, ...]]]]] = {}, {}
	for side, (bodies, starts, spans) in enumerate(sides):
		for key in [key for key in bodies if key not in sides[1 - side][0] and key in spans]:
			# 同じ側の原文の範囲で配置枠を含む共通の配置枠の内，最も内側の物
			enclosing: list[str] = sorted(
				(
					other for other in shared if other in spans and spans[other] != spans[key] and spans[other][0] <= spans[key][0] and
					spans[key][1] <= spans[other][1]
				),
				key=lambda other: spans[other][1] - spans[other][0]
			)
			if not (
				enclosing and len(bodies[key]) == len(starts.get(key, [])) and
				(enclosing[0] in ordered[side] or len(bodies[enclosing[0]]) == len(starts.get(enclosing[0], [])))
			):
				continue
			target: str = enclosing[0]
			ordered[side].setdefault(target, list(zip(starts[target], bodies[target]))).extend(zip(starts[key], bodies[key]))
			for mapping in (expected, originals) if not side else (actual, candidates):
				if key in mapping:
					mapping[target] = [*mapping.get(target, []), *mapping.pop(key)]
	# 出現数は後の照合が確かめる為，順は位置の分かる入力の並びに在る本文だけで照合する
	for key in { *ordered[0], *ordered[1] }:
		input_lines: list[str] = [
			part for _, body in sorted(ordered[0].get(key) or zip(sides[0][1].get(key, []), originals[key])) for part in body
		]
		input_set: set[str] = set(input_lines)
		lines: Iterator[str] = iter(input_lines)
		if not all(
			any(line == part for line in lines) for _, body in
			sorted(ordered[1].get(key) or zip(sides[1][1].get(key, []), candidates[key])) for part in body if part in input_set
		):
			# 原文の順と違う位置へ移した独立コメントの拒否の返戻
			return False
	# 許可変換で見出の変わった配置枠同士は纏めて，原文順の本文・出現数で照合する
	orphans: tuple[list[str], list[str]] = (
		[key for key in originals if key not in candidates],
		[key for key in candidates if key not in originals]
	)
	group: str = "\0changed"
	# 行コメントのアンカーは後続のコード行である為（整形仕様 8.2，8.5.4），ネストした配置枠の中の独立コメントは，其の配置枠の見出の行の前（其の配置枠を含む候補の配置枠）へ移り得る
	# 入力の共通の配置枠に在り候補の同じ配置枠に無い本文は，候補で其の配置枠を含む最も内側の配置枠の物とする
	candidate_spans: dict[str, tuple[int, int]] = candidate_index.members[True][3]
	outward: list[tuple[str, tuple[str, ...], str]] = []
	for key in [key for key in candidates if key in originals and key in candidate_spans]:
		for body, count in (Counter(originals[key]) - Counter(candidates[key])).items():
			holders: list[str] = sorted(
				(
					other for other in candidates if other != key and other in candidate_spans and body in candidates[other] and
					candidate_spans[other][0] <= candidate_spans[key][0] and candidate_spans[key][1] <= candidate_spans[other][1]
				),
				key=lambda other: candidate_spans[other][1] - candidate_spans[other][0]
			)
			if holders:
				outward.extend([(key, body, holders[0])] * count)
	# 候補が値のメンバーの説明と読む物は，入力でも同じ名前又は其の内側のメンバーの説明（通常形式を含む）だった物に限る
	if True not in input_index.members:
		input_index.members[True] = doc_member_frames(lang, before, True, input_index, True)
	input_members: dict[str, list[tuple[str, ...]]] = input_index.members[True][0]
	if all(orphans):
		for mapping, keys in (expected, orphans[0]), (originals, orphans[0]), (actual, orphans[1]), (candidates, orphans[1]):
			if merged := [item for key in keys if key in mapping for item in mapping.pop(key)]:
				mapping[group] = merged
		# 畳んだ値の中のメンバーの説明は，其の値を持つ外側のメンバーの前へ移って良い（整形仕様 8.5）
		if not is_member_doc_derived(actual.get(group, []), [item for items in input_members.values() for item in items]):
			# 入力でメンバーの説明でなかったコメントを，別のメンバーの説明へ移した場合の拒否の返戻
			return False
	# 外側へ移った本文を，入力でも其の配置枠（見出の変わった物は纏めた配置枠）の物とする
	for key, body, holder in outward:
		originals[key].remove(body)
		originals.setdefault(group if all(orphans) and holder in orphans[1] else holder, []).append(body)
	for key, documents in expected.items():
		protected: set[str] = { part for document in documents for part in document if not part.startswith("\0target:") }
		right: tuple[str, ...] = (
			tuple(part for body in candidates.get(key, []) for part in doc_frame_body(lang, body) if part in protected)
		)
		original_parts: tuple[str, ...] = tuple(part for body in originals[key] for part in body)
		candidate_parts: tuple[str, ...] = tuple(part for body in candidates.get(key, []) for part in body)
		# 不透明な配置枠では，元の通常コメントも通常形式で現れる本文の根拠とする
		available: list[tuple[str, ...]] = (
			[("\0target:", *body) for body in originals[key]] if
			any(document and document[0] == "\0target:" for document in documents) else
			documents
		)
		if (
			tuple(part for document in documents for part in document[1:]) != right or
			# 纏めた配置枠のメンバーの説明は，入力の通常形式を含むメンバーの説明との照合を済ませて居る
			bool(Counter(part for part in candidate_parts if not is_doc_skeleton(part)) - Counter(original_parts)) or key != group and (
				# 不透明な配置枠の説明は，コメントの分け方（行形式と囲み形式）に依らず論理行で照合する
				bool(
					Counter(part for document in actual.get(key, []) for part in document[1:]) -
					Counter(part for document in available for part in document[1:])
				) if
				any(document and document[0] == "\0target:" for document in documents) else
				not is_member_doc_derived(actual.get(key, []), input_members.get(key, []))
			)
		):
			# 所有構文を失った説明又は欠落・複製の拒否の返戻
			return False
	for key, documents in actual.items():
		if key not in expected:
			original_parts = tuple(part for body in originals.get(key, []) for part in body)
			if bool(
				Counter(part for body in candidates.get(key, []) for part in body if not is_doc_skeleton(part)) - Counter(original_parts)
			) or key != group and not is_member_doc_derived(documents, input_members.get(key, [])):
				# 説明の新しい出現を入力から導けない場合の拒否の返戻
				return False
	# 説明の照合の対象でない型のメンバー（フィールドの宣言）の配置枠のコメントも，候補の本文の論理行を同じ配置枠の入力の論理行から導けるか照合する
	for key, bodies in candidate_index.members[True][1].items():
		if key in expected or key not in input_index.members[False][1] or "|(field_declaration " not in key:
			continue
		if (
			Counter(line for body in bodies for line in member_comment_lines(body) if not is_doc_skeleton(line)) -
			Counter(line for body in input_index.members[False][1][key] for line in member_comment_lines(body))
		):
			# 入力に無い本文の論理行（本文の改変）の拒否の返戻
			return False
	# 通常形式を含む保持条件の一致の返戻
	return True

def member_comment_lines(body: tuple[str, ...]) -> list[str]:
	"""配置枠のコメントの本文を，行末へ積んだ前のメンバーのドキュメントの区切と其の頭の `<` に依らない論理行へ分ける（整形仕様 8.5）
	本文の文字数 B に対して O(B)
	引数：
		body: 読んだ本文の論理行
	戻値：
		積んだ記号で分け，前のメンバーのドキュメントの頭を除いた論理行
	"""
	# 頭の `<` の除去の後，積んだ行形式の前のメンバーのドキュメントの記号（文区切で論理行の頭に来て空白を除かれた物を含む）で分け，空の論理行を除く
	return [
		line.strip(" \t") for part in body for line in
		re.split(r"^//[/!]<|[ \t]+//[/!]<(?=[ \t]|$)", part.removeprefix("<").lstrip(" \t")) if line.strip(" \t")
	]

def css_comment_signature(lang: str, roots: list[Node]) -> tuple[tuple[bool, str], ...]:
	"""値の中のコメント状の記号を除き，CSS, SCSS の説明本文を原文順に読む
	原文の長さ B とコメント本文の正規化費用 P に対して O(B+P)
	引数：
		lang: コメント記法を解釈する言語
		roots: コメントを独立に取得する原文の木
	戻値：
		本文の論理行と，配信物へ残す記法の指定
	"""
	# CSS のコメント本文の収集
	comments: list[str] = []
	css_value_source(lang, "".join(root.text for root in roots), comments=comments)
	result: list[tuple[bool, str]] = []
	for raw in comments:
		parts: tuple[str, ...] = doc_description(doc_body(lang, raw), is_document=False)
		is_loud: bool = lang == "scss" and raw.startswith("/*!")
		result.extend((is_loud, part) for part in parts)
		if is_loud and not parts:
			result.append((True, ""))
	# 本文の改変・欠落・複製・順序の違いを検出する記録の返戻
	return tuple(result)

def owned_bodies(index: DocIndex) -> dict[int, Node]:
	"""定義の始まり毎の本体を返す（宣言と其の頭の所有構文は同じ位置から始まり，所有構文の本体を宣言の本体とする）
	定義数 D に対して O(D)
	引数：
		index: 同じ世代のドキュメント観測
	戻値：
		定義の始まりの位置毎の本体
	"""
	# 本体を持つ定義の始まりの収集
	bodies: dict[int, Node] = {}
	for node in index.definitions:
		if (body := index.body_of.get(node)) is not None:
			bodies.setdefault(node.start, body)
	# 始まり毎の本体の返戻
	return bodies

def enclosing_statement(parents: dict[Node, Node], node: Node) -> Node:
	"""説明対象と同じ位置で終わる外側の構文（装飾子・修飾を含む文）迄広げる
	木の深さ D に対して O(D)
	引数：
		parents: 根の直下より深いノード毎の親
		node: 説明対象の定義
	戻値：
		同じ終わりを持つ最も外側の構文
	"""
	# 終わりを共有する親を辿る
	while (parent := parents.get(node)) is not None and parent.end == node.end:
		node = parent
	# 最も外側の構文の返戻
	return node

def is_parameter_block_placed(
	lang: str,
	target: str,
	input_side: tuple[DocIndex, list[int]],
	candidate_side: tuple[DocIndex, list[int]]
) -> bool:
	"""同期する定義のドキュメントの，仮引数・戻値の項目の位置を照合する（整形仕様 8.4.2, 8.4.4, 8.4.6, 8.4.9）
	統合する通常コメントは説明の末尾へ原文の順で加え，仮引数・戻値の項目（補完した説明の無い項目を含む）は，其の順で最初に現れる其れ等の項目の位置へ寄せ，無ければ末尾へ置く
	説明対象の前のコメントの本文量 B・コメント数 C に対して O(B+log(C+1))
	引数：
		lang: 比較する言語
		target: 説明対象の見出の正規形
		input_side: 入力の観測と其のコメントの開始位置
		candidate_side: 候補の観測と其のコメントの開始位置
	戻値：
		仮引数・戻値の項目が其の位置に在るか，照合の対象でなければ真
	"""
	# 説明対象の前のコメント（直前のコードの後から説明対象迄）の項目の種類の並び
	kinds: list[list[str]] = []
	for side, (index, starts) in enumerate((input_side, candidate_side)):
		node: Node|None = index.targets.get(target)
		if node is None or node.type not in TRANSFORM_FUNCTIONS.get(lang, set()):
			# 同期しない説明対象の対象外の返戻
			return True
		code_idx: int = bisect_left(index.code_positions, node.start)
		previous: int = index.code_positions[code_idx - 1] + 1 if code_idx else 0
		leading: list[Node] = index.comments[bisect_left(starts, previous):bisect_left(starts, node.start)]
		# 入力は，最後のドキュメントの後の通常コメントを説明の末尾へ統合し（其れより前の通常コメントは統合しない），各ドキュメントの項目を原文の順で後に並べる
		last: int = max((idx for idx, comment in enumerate(leading) if is_doc_notation(lang, comment.text)), default=-1)
		if not side and index.body_of.get(node) is None:
			# 統合も同期もしない本体の無い宣言のドキュメントは纏めず項目の順を保つ為（整形仕様 8.1.2, 8.4.6, 8.4.9），寄せの位置の照合の対象外の返戻
			return True
		bodies: list[str] = (
			(["\n".join(node_doc_body(lang, comment) for comment in leading[last + 1:])] if not side else []) +
			[node_doc_body(lang, comment) for comment in leading if is_doc_notation(lang, comment.text)]
		)
		kinds.append(
			[
				kind for body in bodies for kind, _, _, _ in
				doc_item_spans(lang, split_tag_sentences(lang, body), frozenset(), True)[0] if kind != "summary"
			]
		)
		if side and (order := DOC_ITEM_ORDER.get(lang)) is not None:
			# 寄せの順を持つ言語は，同期した最後のドキュメントの項目の其の順の位置（其の順に無い種類は順の長さ，名前を読めない仮引数・型仮引数の項目は其の種類の位置，整形仕様 8.4.6，8.4.9）
			table_ranks: list[int] = [
				doc_table_rank(order, kind.removeprefix("unbound:"))[0] for kind, _, _, _ in
				doc_item_spans(lang, split_tag_sentences(lang, bodies[-1]), frozenset(), True)[0] if is_doc_table_item(kind)
			] if bodies else []
			# 項目が寄せの順に並び，其の順に無い種類が其の後に在るかの返戻
			return table_ranks == sorted(table_ranks)
	# ブロックの中は仮引数（型仮引数と名前を読めない物を含む）・戻値の順とし，失敗条件等の其の他の項目は順を保つ（整形仕様 8.4.7，8.4.9）
	ranks: dict[str, int] = { "typeparam": 0, "param": 0, "unbound:typeparam": 0, "unbound:param": 0, "return": 1 }
	if [kind for kind in kinds[0] if kind not in ranks] != [kind for kind in kinds[1] if kind not in ranks]:
		# 其の他の項目の照合は説明項目の照合が行う為，其の他の項目が違う候補の対象外の返戻
		return True
	lead: int = next((idx for idx, kind in enumerate(kinds[0]) if kind in ranks), len(kinds[0]))
	positions: list[int] = [idx for idx, kind in enumerate(kinds[1]) if kind in ranks]
	block: list[int] = [ranks[kinds[1][idx]] for idx in positions]
	# 仮引数・戻値の項目が連続して其の位置に其の順で在るかの返戻
	return not positions or positions == list(range(lead, lead + len(positions))) and block == sorted(block)

def is_documentation_preserved(lang: str, before: list[Node], after: list[Node], input_index: DocIndex|None = None) -> bool:
	"""入力側の説明の期待と候補の独立した読取結果を照合する
	候補の項目の再同期は行わず，説明対象・内容・順序・出現数を比較する
	インデックス構築・正規化費用 I・本文量 B・宣言対応の照合費用 R・仮引数数 P・見出量 H に対して O(I+B+R+PH+P log P)
	引数：
		lang: 比較する言語
		before: 入力の木
		after: 候補の木
		input_index: 行幅間で共有する入力側の観測
	戻値：
		ドキュメントの保持契約を満たすなら真
	"""
	# 説明の保持条件の照合
	if lang in ("css", "scss"):
		# ドキュメントの同期を持たない言語でも，通常コメントの本文を照合する
		# 通常コメントの本文を照合した判定の返戻
		return css_comment_signature(lang, before) == css_comment_signature(lang, after)
	if lang in DOC_OTHER_PATHS:
		# 値又はディレクティブとして既に比較する形式の返戻
		return True
	input_index = input_index if input_index is not None else DocIndex(lang, before)
	candidate_index: DocIndex = DocIndex(lang, after, input_index.identities)
	# 説明対象の無いドキュメントの記法は製品が通常コメントへ変え，タグを読まない（整形仕様 8.3.3, 8.3.4, 8.4.3）
	input_tree: tuple[list[Node], list[int], dict[Node, Node], dict[int, list[int]]] = doc_attachment_tree(lang, before)
	if input_index.records is None:
		input_keys: set[str] = set()
		input_index.records: tuple[dict[str, list[DocItem]], set[str]] = (
			doc_records(lang, before, True, input_keys, input_index, True),
			input_keys
		)
	original, input_keys = input_index.records
	candidate_keys: set[str] = set()
	converted: dict[str, list[DocItem]] = (
		doc_records(lang, after, True, candidate_keys, candidate_index, should_read_converted_items=True)
	)
	expected: dict[str, list[DocItem]] = { key: list(items) for key, items in original.items() if key in input_keys }
	for key, items in original.items():
		if (
			input_index.targets[key].type in TRANSFORM_FUNCTIONS.get(lang, set()) | { "directive" } and
			any(item[0] != "\0boundary" for item in items)
		):
			# 定義へ統合する説明と，指示の直前の通常コメントの所属・原文順の保持
			expected.setdefault(key, list(items))
	actual: dict[str, list[DocItem]] = { key: list(items) for key, items in converted.items() if key in candidate_keys }
	original: dict[str, list[DocItem]] = { key: list(items) for key, items in original.items() }
	# ディレクティブ記法の記録の記号と本文を論理行毎に原文の順で照合し，説明の照合から除く（整形仕様 8.4，8.5）
	# 同期する定義の物は定義毎に照合し，其の他は全体の順で照合する（同期は其の定義の記録だけを並べ替える）
	kept_sides: list[tuple[dict[str, list[DocItem]], list[DocItem]]] = []
	for records, index, keys in (original, input_index, input_keys), (converted, candidate_index, candidate_keys):
		per_target: dict[str, list[DocItem]] = {}
		rest: list[DocItem] = []
		for key, items in records.items():
			symbols: list[DocItem] = [item for item in items if item[0] == "\0kept"]
			if (node := index.targets.get(key)) is not None and node.type in TRANSFORM_FUNCTIONS.get(lang, set()):
				per_target[key] = symbols
			elif key in keys:
				# 説明として読む記録を持つ説明対象の物だけを照合する（其の他の通常コメントと同じ範囲）
				rest.extend(symbols)
		kept_sides.append(({ key: symbols for key, symbols in per_target.items() if symbols }, rest))
	if kept_sides[0] != kept_sides[1]:
		# 記号・本文の脱落・追加・順序の変更の偽の返戻
		return False
	for mapping in expected, actual, original:
		for key in list(mapping):
			items: list[DocItem] = [item for item in mapping[key] if item[0] != "\0kept"]
			# ディレクティブの記録だけを持つ説明対象は，説明を持たない説明対象とする
			if items or mapping is actual or not mapping[key]:
				mapping[key] = items
			else:
				del mapping[key]
	# 通常の独立コメントへ変換された宣言の分割・統合だけを対応付ける
	# 同行に為ったメンバーの説明だけを，通常形式の所有構文へ対応付ける
	candidate_owners: dict[int|None, str] = {
		candidate_index.owner_ids.get(node): key for key, node in candidate_index.targets.items()
	}
	# 説明対象の宣言と同じ位置から始まる所有構文（`field_declaration` の中の `enum_specifier` 等）は，其の宣言の説明対象とし，其の本体を説明対象の本体とする（整形仕様 8.1）
	target_starts: dict[int, str] = { node.start: key for key, node in candidate_index.targets.items() }
	for node in candidate_index.definitions:
		if (key := target_starts.get(node.start)) is not None:
			candidate_owners.setdefault(candidate_index.owner_ids.get(node), key)
	input_bodies: dict[int, Node] = owned_bodies(input_index)
	candidate_bodies: dict[int, Node] = owned_bodies(candidate_index)
	collapsed: dict[str, str] = {}
	# 入力で説明を持たず，畳んだ本体のメンバーの説明を寄せた説明対象の，入力の所有構文
	collapsed_owners: dict[str, Node] = {}
	outer_starts: list[int]|None = None
	for target in expected:
		if target in converted:
			continue
		node: Node = input_index.targets[target]
		# 説明を持たない所有構文を経たネストしたメンバーは，候補で説明を持つ最も近い外側の所有構文の本体へ畳まれる
		outer: Node|None = input_index.owners[node]
		while (
			outer is not None and candidate_owners.get(input_index.owner_ids.get(outer)) not in converted and
			(owner := input_index.owners.get(outer)) is not None
		):
			outer = owner
		# 畳んだ本体の内側のドキュメントは，同じ説明対象の外側のドキュメントとして其の外側の説明の後へ移って良い（整形仕様 8.4，8.5）
		candidate: str|None = (
			target.removesuffix("|inner") if target.endswith("|inner") else candidate_owners.get(input_index.owner_ids.get(outer))
		)
		if candidate not in converted:
			candidate = None
		elif target.endswith("|inner") and candidate in candidate_keys:
			# 外側のドキュメントを持つ説明対象へは，内側の説明が説明対象の直前のドキュメントの記法の本文へ移った物だけを対応付ける
			if outer_starts is None:
				outer_starts = [comment.start for comment in candidate_index.comments]
			start: int = candidate_index.targets[candidate].start
			code_idx: int = bisect_left(candidate_index.code_positions, start)
			previous: int = candidate_index.code_positions[code_idx - 1] + 1 if code_idx else 0
			leading: list[Node] = candidate_index.comments[bisect_left(outer_starts, previous):bisect_left(outer_starts, start)]
			outer_parts: Counter[str] = Counter(
				part for comment in leading if is_doc_notation(lang, comment.text) for part in
				doc_description(node_doc_body(lang, comment), is_document=True)
			)
			if Counter(part for item in original[target] for part in item[2]) - outer_parts:
				candidate = None
		if (
			candidate is not None and (body := candidate_bodies.get(candidate_index.targets[candidate].start)) is not None and
			"\n" not in candidate_index.code[body.start:body.end]
		):
			collapsed[target] = candidate
			if outer is not None:
				collapsed_owners.setdefault(candidate, outer)
	for mapping in expected, original:
		for target, candidate in collapsed.items():
			if target in mapping:
				mapping.setdefault(candidate, []).extend(mapping.pop(target))
	declarators: dict[tuple[str, str], list[tuple[str, frozenset[str]]]] = {}
	for candidate in converted:
		# 統合した宣言の前の説明は最初の宣言子の説明と読む為，元の宣言の全ての宣言子と対応付ける（整形仕様 8.2）
		header: str = candidate
		if (
			(node := candidate_index.targets.get(candidate)) is not None and
			(source := candidate_index.variant_sources.get(node)) is not None and candidate.endswith(local := candidate_index.header(node))
		):
			header = candidate[:len(candidate) - len(local)] + candidate_index.header(source)
		common, parts = doc_declarators(header)
		if parts:
			part_set: frozenset[str] = frozenset(parts)
			for part in parts:
				declarators.setdefault((common, part), []).append((candidate, part_set))
	remapped: dict[str, str] = {}
	for target in original:
		if target in converted:
			continue
		common, parts = doc_declarators(target)
		if parts:
			part_set = frozenset(parts)
			candidate: str|None = (
				next((key for key, other_parts in declarators.get((common, parts[0]), []) if part_set <= other_parts), None)
			)
			if candidate is None:
				# 宣言子毎に分けた宣言（整形仕様 6.7）の前の説明は，最初の宣言子の宣言の説明に残る（整形仕様 8.2）
				candidate = next((key for key, other_parts in declarators.get((common, parts[0]), []) if other_parts <= part_set), None)
			if candidate is not None:
				remapped[target] = candidate
	for mapping in expected, original:
		for target, candidate in remapped.items():
			if target in mapping:
				mapping.setdefault(candidate, []).extend(mapping.pop(target))
	if input_index.ordinary is None:
		input_index.ordinary: Counter[str] = Counter()
		for node, _, _ in source_leaves(before):
			if is_comment(node.type) and node not in input_index.merged_body_comments and not is_doc_notation(lang, node.text):
				input_index.ordinary.update(doc_description(node_doc_body(lang, node), is_document=False))
	ordinary: Counter[str] = input_index.ordinary.copy()
	# パーサーが零幅の記録を出した場合も，独立に読んだ通常形式の本文を数える
	unrecorded: list[str] = [
		part for target, items in original.items() if target not in expected for item in items for part in item[2]
	]
	for part, count in Counter(unrecorded).items():
		ordinary[part] = max(count, ordinary[part])
	# 所属を確定した説明は其の対象で消費し，未対応の本文と混ぜない
	ordinary.subtract(unrecorded)
	ordinary = +ordinary
	# 候補で１行に畳んだ本体の中のコメントは，通常コメントとして其の所有構文の前へ移って良い（整形仕様 8.5）
	comment_starts: list[int] = [comment.start for comment in input_index.comments]
	collapsed_members: dict[str, Counter[str]] = {}
	input_parents: dict[Node, Node]|None = None
	candidate_parents: dict[Node, Node] = {}
	candidate_comment_starts: list[int] = []
	for target in expected:
		# 統合・分割で候補の見出へ移した説明は，入力の本体を持たない
		body: Node|None = input_bodies.get(input_index.targets[target].start) if target in input_index.targets else None
		candidate_body: Node|None = candidate_bodies.get(candidate_index.targets[target].start) if target in converted else None
		ranges: list[tuple[int, int]] = []
		# 説明対象の前の装飾子・修飾の中の畳んだ本体（装飾子の実引数のオブジェクト等）のメンバーの説明は，其の見出の行の前へ移って良い
		if target in input_index.targets and target in converted:
			if input_parents is None:
				input_parents, candidate_parents = tree_parents(before), tree_parents(after)
				candidate_comment_starts = [comment.start for comment in candidate_index.comments]
			head: Node = input_index.targets[target]
			candidate_head: Node = candidate_index.targets[target]
			whole: Node = enclosing_statement(input_parents, head)
			head_end: int = body.start if body is not None else head.end
			candidate_head_end: int = candidate_body.start if candidate_body is not None else candidate_head.end
			if (
				whole.start < head.start and "\n" in input_index.code[whole.start:head_end] and
				bisect_left(candidate_comment_starts, enclosing_statement(candidate_parents, candidate_head).start) ==
				bisect_left(candidate_comment_starts, candidate_head_end)
			):
				ranges.append((whole.start, head_end))
		if (
			body is not None and candidate_body is not None and "\n" in input_index.code[body.start:body.end] and
			"\n" not in candidate_index.code[candidate_body.start:candidate_body.end]
		):
			ranges.append((body.start, body.end))
		if not ranges:
			continue
		for start, end in ranges:
			for comment in input_index.comments[bisect_left(comment_starts, start):bisect_left(comment_starts, end)]:
				collapsed_members.setdefault(target, Counter()).update(
					doc_description(
						node_doc_body(lang, comment),
						is_document=is_doc_notation(lang, comment.text) and doc_attachment(lang, comment, input_tree)[1]
					)
				)
		# 説明対象のメンバーの説明として既に所有構文の説明へ統合した物は除く
		merged_parts: Counter[str] = Counter(part for item in expected[target] for part in item[2])
		collapsed_members[target] = collapsed_members.get(target, Counter()) - merged_parts
	plain: dict[str, list[DocItem]]|None = None
	input_plain: dict[str, list[DocItem]]|None = None
	# 説明の無い自動生成の概要と骨格は既存の内容を改変しない
	candidate_starts: list[int] = [comment.start for comment in candidate_index.comments]
	for target in set(expected) | set(actual):
		if not is_parameter_block_placed(lang, target, (input_index, comment_starts), (candidate_index, candidate_starts)):
			# 仮引数・戻値の項目を，統合の後のドキュメントで最初に現れる其れ等の項目の位置（無ければ末尾）以外へ置いた候補の拒否の返戻
			return False
		left: list[DocItem] = list(original.get(target, expected.get(target, [])))
		if target not in expected:
			items: list[DocItem] = actual.get(target, [])
			if [item for item in left if item[0] == "\0boundary"] != [item for item in items if item[0] == "\0boundary"]:
				# 自動生成の説明でも既存の保持記録の境界を変えない
				# 既存の保持記録の境界が変わる場合の偽の返戻
				return False
			parts: list[str] = [part for item in items if item[0] != "\0boundary" for part in item[2]]
			available: Counter[str] = Counter(part for item in left if item[0] != "\0boundary" for part in item[2])
			default_match: re.Match[str]|None = re.search(
				r"\(" + ("field_identifier" if "(method_declaration " in target else "identifier") + r" '([^']+)'\)",
				doc_target_header(target)
			)
			default: list[str] = [default_match[1]] if default_match else []
			for part in parts:
				if lang == "go" and part in default:
					default.remove(part)
					continue
				if available[part]:
					available[part] -= 1
					continue
				if not ordinary[part]:
					# 入力に無い説明を生成した候補の拒否の返戻
					return False
				ordinary[part] -= 1
			continue
		pool: Counter[str] = ordinary + collapsed_members.get(target, Counter())
		# 入力で説明対象の直前のコードの後から説明対象の終わり迄に在ったコメントと，説明対象の畳んだ本体・修飾の中のコメント
		nearby: Counter[str] = Counter(collapsed_members.get(target, Counter()))
		if (owner_node := input_index.targets.get(target, collapsed_owners.get(target))) is not None:
			code_idx: int = bisect_left(input_index.code_positions, owner_node.start)
			previous: int = input_index.code_positions[code_idx - 1] + 1 if code_idx else 0
			for comment in input_index.comments[bisect_left(comment_starts, previous):bisect_left(comment_starts, owner_node.end)]:
				nearby.update(
					doc_description(
						node_doc_body(lang, comment),
						is_document=is_doc_notation(lang, comment.text) and doc_attachment(lang, comment, input_tree)[1]
					)
				)
		remaining: Counter[str]|None = (
			doc_item_consumption(lang, target, input_index, candidate_index, list(left), list(converted.get(target, [])), nearby, pool)
		)
		if remaining is None and target in converted:
			# 通常形式の候補は，入力の通常コメントと同じく本文としても読む（整形仕様 8.4，8.5）
			if plain is None:
				plain = doc_records(lang, after, True, None, candidate_index)
			remaining = doc_item_consumption(
				lang,
				target,
				input_index,
				candidate_index,
				list(left),
				list(plain.get(target, [])),
				nearby,
				pool
			)
		if (
			remaining is None and target in converted and target in input_index.targets and
			is_local_statement(before, input_index.targets[target])
		):
			# 関数の本体の中の通常の文に付いたドキュメントの記法は通常コメントであり，入力も本文として読む（整形仕様 8.1）
			if input_plain is None:
				input_plain = doc_records(lang, before, True, None, input_index, should_read_plain=True)
				# 宣言の統合（整形仕様 6.7）で集まる通常コメントは，説明の期待と同じく統合先の説明対象で読む
				for moved in collapsed, remapped:
					for origin, destination in moved.items():
						if origin in input_plain:
							input_plain.setdefault(destination, []).extend(input_plain.pop(origin))
			remaining = doc_item_consumption(
				lang,
				target,
				input_index,
				candidate_index,
				list(input_plain.get(target, [])),
				list(plain.get(target, [])),
				nearby,
				pool
			)
		if remaining is None:
			# 既存の説明項目の破壊の返戻
			return False
		# 其の対象の畳んだメンバーの説明は他の対象の根拠に使わない
		ordinary = remaining & ordinary
	# 値のメンバー等から通常の独立コメントへ移した物も，所有構文毎に照合する
	# 所有構文毎のメンバーの説明の照合結果の返戻
	return is_doc_member_preserved(lang, before, after, input_index, candidate_index)

def transform_nodes(nodes: tuple[NormNode, ...]) -> Iterator[NormNode]:
	"""正規形のノードを明示した作業列で辿る
	ノード数 N に対して O(N)
	引数：
		nodes: 読取対象の並び
	戻値：
		原文順のノード
	"""
	# 正規形のノードの走査
	pending: list[NormNode] = list(reversed(nodes))
	while pending:
		node: NormNode = pending.pop()
		yield node
		pending.extend(reversed(node[2]))

def has_sequential_binding_change(names: list[NormNode], values: tuple[NormNode, ...]) -> bool:
	"""宣言全体の後から始まる束縛を，初期化子の間へ移せるか調べる
	名前数 N・初期化子の総ノード数 V に対して O(N+V)
	引数：
		names: 宣言順の名前
		values: 対応する初期化子
	戻値：
		先行する束縛名の参照又は未確認の束縛が在れば真
	"""
	# 束縛の導入順の照合
	introduced: set[str] = set()
	for name, value in zip(names, values):
		# 束縛を参照するのは識別子の葉だけで，セレクターのフィールド名・型名等は束縛の参照でない
		if (
			name[2] or not name[1] or
			any(not part[2] and part[0] == "identifier" and part[1] in introduced for part in transform_nodes((value,)))
		):
			# 未確認の名前又は束縛先を変え得る初期化子の拒否
			# 導入順を変え得る場合の真の返戻
			return True
		if name[1] != "_":
			introduced.add(name[1])
	# 先行する宣言の新しい束縛を参照しない事の返戻
	return False

# 宣言種別の後に名前・型・初期化子を纏めて持つ宣言の指定の構文（Go の `const` / `var` の仕様，整形仕様 6.7 の宣言子の分け方）
SPEC_DECLARATORS: frozenset[str] = frozenset({ "const_spec", "var_spec" })

def declaration_parts(node: NormNode) -> list[NormNode]:
	"""共有指定と宣言子毎の型・初期化を保ち，宣言の選択表現を照合単位へ分ける
	直接の子数 N・初期化子の総ノード数 V・指定子の総テキスト長 B に対して最悪 O(N²+NB+V)
	引数：
		node: 宣言又は其の他の構文
	戻値：
		評価順を保つ宣言子の列
	"""
	# 宣言子の分割条件の照合
	kind: str
	text: str|None
	children: tuple[NormNode, ...]
	kind, text, children = node
	if kind == "global_statement" and len(children) == 1 and children[0][0] == "local_declaration_statement":
		# 最上位の文の所属を保つ宣言子列の返戻
		return [(kind, text, (part,)) for part in declaration_parts(children[0])]
	if children and (
		kind in ("ambient_declaration", "export_statement") and
		children[-1][0] in ("ambient_declaration", "lexical_declaration", "variable_declaration") or
		kind in ("field_declaration", "local_declaration_statement") and children[-1][0] == "variable_declaration"
	):
		# `export` 又は C# の文の所属を保ち，内側の宣言子だけを分ける
		# 外側の所属を保持して分けた宣言子の返戻
		return [(kind, text, (*children[:-1], part)) for part in declaration_parts(children[-1])]
	if (
		kind in ("const_declaration", "var_declaration") and len(children) == 2 and children[1][0] in SPEC_DECLARATORS and
		not any(part[1] == "iota" for part in transform_nodes(children))
	):
		spec: tuple[NormNode, ...] = children[1][2]
		equals: int = next((idx for idx, child in enumerate(spec) if child[0] == "="), len(spec))
		names: list[NormNode] = [child for child in spec[:equals] if child[0] == "identifier"]
		types: tuple[NormNode, ...] = tuple(child for child in spec[:equals] if child[0] != "identifier")
		values: tuple[NormNode, ...] = spec[equals + 1:]
		if len(values) == 1 and values[0][0] == "expression_list":
			values = values[0][2]
		if names and (not values or len(names) == len(values)) and not has_sequential_binding_change(names, values):
			# 多値の呼出を宣言子毎の評価へ読み替えない，１対１の初期化の返戻
			return [
				(kind, text, (children[0], (children[1][0], None, (name, *types, *((spec[equals], values[idx]) if values else ()))))) for idx,
				name in enumerate(names)
			]
	if (
		kind == "short_var_declaration" and len(children) == 3 and children[0][0] == children[2][0] == "expression_list" and
		len(children[0][2]) == len(children[2][2]) and not has_sequential_binding_change(list(children[0][2]), children[2][2])
	):
		# 多値を返す単一の呼出を分割せず，明示した同数の値だけを対応付ける
		# 単一の多値呼出を分割しない宣言子の返戻
		return [
			(kind, text, (("expression_list", None, (name,)), children[1], ("expression_list", None, (value,)))) for name, value in
			zip(children[0][2], children[2][2])
		]
	if kind == "property_declaration":
		pattern_types: set[str] = { "pattern", "variable_declaration" }
		if starts := [idx for idx, child in enumerate(children) if child[0] in pattern_types]:
			prefix: tuple[NormNode, ...] = children[:starts[0]]
			parts: list[tuple[NormNode, ...]] = [children[start:end] for start, end in zip(starts, [*starts[1:], len(children)])]
			shared_type: tuple[NormNode, ...] = ()
			for idx in range(len(parts) - 1, -1, -1):
				part: tuple[NormNode, ...] = parts[idx]
				if part[0][0] != "pattern" or any(child[0] == "=" for child in part):
					shared_type = ()
				elif len(part) == 2 and part[1][0] == "type_annotation":
					shared_type = part[1:]
				elif len(part) == 1:
					parts[idx] += shared_type
			# 初期化の無い Swift の連続した名前に限り，末尾の型注記を共有する
			# 初期化の無い連続した名前へ型注記を共有した宣言子の返戻
			return [(kind, text, prefix + part) for part in parts]
	if kind == "field_declaration" and len(children) > 1 and children[0][0] == children[1][0] == "field_identifier":
		count: int = next((idx for idx, child in enumerate(children) if child[0] != "field_identifier"), len(children))
		# 名前を並べて型を共有する Go のフィールドの，名前毎に型を保った宣言子の返戻
		return [(kind, text, (name, *children[count:])) for name in children[:count]]
	if (
		kind in TRANSFORM_DECLARATORS and
		(starts := [idx for idx, child in enumerate(children) if child[0] in TRANSFORM_DECLARATORS[kind]])
	):
		prefix = children[:starts[0]]
		if kind in BASE_QUALIFIED_DECLARATIONS:
			# 基底型の指定子の位置だけを比較する
			# ポインター側の修飾は宣言子内に残す
			prefix = sorted_qualifier_prefix(prefix)
		# 宣言子と初期化の順序を保持した列の返戻
		return [(kind, text, prefix + children[start:end]) for start, end in zip(starts, [*starts[1:], len(children)])]
	# 対象外の構文の返戻
	return [node]

# 基底型の修飾子の位置を問わない宣言（ポインター側の修飾は宣言子内に残る）
BASE_QUALIFIED_DECLARATIONS: frozenset[str] = frozenset(("declaration", "local_variable_declaration", "variable_declaration"))

def sorted_qualifier_prefix(prefix: tuple[NormNode, ...]) -> tuple[NormNode, ...]:
	"""宣言子より前の部分の基底型の修飾子を，位置に依らない並びへ揃える
	部分の要素数 N に対して O(N log(N+1))
	引数：
		prefix: 宣言子より前の子
	戻値：
		修飾子を先頭へ整列した子
	"""
	# 修飾子を先頭へ整列した並びの返戻
	return (
		tuple(sorted([child for child in prefix if child[0] == "type_qualifier"], key=sexpr)) +
		tuple(child for child in prefix if child[0] != "type_qualifier")
	)

def sorted_base_qualifiers(node: NormNode) -> NormNode:
	"""宣言の基底型の修飾子を，宣言子より前で位置に依らない並びへ揃える
	宣言の子の数 N に対して O(N log(N+1))
	引数：
		node: 正規形の宣言
	戻値：
		修飾子を整列した宣言（対象外の構文は其の儘）
	"""
	# 宣言子の位置の取得
	kind, text, children = node
	if kind not in BASE_QUALIFIED_DECLARATIONS or kind not in TRANSFORM_DECLARATORS:
		# 対象外の構文の返戻
		return node
	start: int = next((idx for idx, child in enumerate(children) if child[0] in TRANSFORM_DECLARATORS[kind]), len(children))
	# 宣言子より前の修飾子を整列した宣言の返戻
	return kind, text, sorted_qualifier_prefix(children[:start]) + children[start:]

def transform_binding(node: NormNode) -> str:
	"""単純な宣言子の束縛名を，型名や初期化子から区別する
	宣言子のノード数 N に対して O(N)
	引数：
		node: 宣言子毎に分けた宣言
	戻値：
		単純な束縛の名前
	"""
	# 単純な束縛名の取得
	for child in node[2]:
		if child[0] == "=":
			break
		if child[0] in {
			"identifier",
			"init_declarator",
			"pattern",
			"static_variable_declaration",
			"var_spec",
			"variable_declaration",
			"variable_declarator"
		}:
			binding: NormNode = child
			while binding[0] != "identifier" and binding[0] != "simple_identifier" and binding[2]:
				binding = binding[2][0]
			if binding[0] in ("identifier", "simple_identifier", "name"):
				# 宣言子の束縛名の返戻
				return binding[1] or ""
	# 未確認の束縛の返戻
	return ""

class TransformIndex:
	"""関数の包含範囲と，捕捉・未確定の効果の照会を共有する"""

	def count(self: TransformIndex, function: NormNode, positions: list[int]) -> int:
		"""関数の全範囲に属する出現数を返す
		出現数 M に対して O(log(M+1))
		引数：
			self: 共有する位置表
			function: 対象の関数
			positions: 原文順の出現位置
		戻値：
			対象範囲の出現数
		"""
		# 関数の範囲の取得
		begin, end = self.spans[id(function)]
		# 半開区間の出現数の返戻
		return bisect_left(positions, end) - bisect_left(positions, begin)

	def __init__(self: TransformIndex, roots: tuple[NormNode, ...]) -> None:
		"""全構造を１度辿り，文字列を関数毎に複製しない位置表を作る
		ノード数 N・名前の総文字数 B に対して O(N+B)
		引数：
			self: 構築する位置表
			roots: 入力の正規形
		"""
		# 構文の位置表の初期化
		self.spans: dict[int, tuple[int, int]] = {}
		self.mentions: dict[str, list[int]] = {}
		self.attributes: list[int] = []
		self.dynamic: list[int] = []
		self.macros: list[int] = []
		self.visits: int = 0
		# Java の関数毎の，囲む型で `final` を付けずに宣言したフィールド名（インタフェースの定数は含めない）
		self.mutable_fields: dict[int, frozenset[str]] = {}
		types: list[tuple[NormNode, frozenset[str]]] = [(node, frozenset()) for node in reversed(roots)]
		while types:
			node, fields = types.pop()
			kind, _, children = node
			if kind in ("class_body", "enum_body_declarations"):
				mutable: set[str] = set()
				constant: set[str] = set()
				for member in children:
					if member[0] != "field_declaration":
						continue
					is_final: bool = any(part[0] == "final" for child in member[2] if child[0] == "modifiers" for part in child[2])
					for child in member[2]:
						if child[0] == "variable_declarator" and child[2] and child[2][0][0] == "identifier":
							(constant if is_final and any(part[0] == "=" for part in child[2]) else mutable).add(child[2][0][1] or "")
				fields: frozenset[str] = frozenset(fields - constant | mutable)
			elif kind == "interface_body":
				fields = frozenset()
			if kind in ("block", "constructor_declaration", "lambda_expression", "method_declaration", "static_initializer"):
				self.mutable_fields[id(node)] = fields
			types.extend((child, fields) for child in reversed(children))
		pending: list[tuple[NormNode, int]] = [(node, -1) for node in reversed(roots)]
		while pending:
			node, begin = pending.pop()
			if -1 < begin:
				self.spans[id(node)] = begin, self.visits
				continue
			begin: int = self.visits
			self.visits += 1
			kind, text, children = node
			if kind in ("identifier", "simple_identifier"):
				self.mentions.setdefault(text or "", []).append(begin)
				if text == "eval" or "\\" in (text or ""):
					self.dynamic.append(begin)
			if "attribute" in kind:
				self.attributes.append(begin)
			if "macro" in kind:
				self.macros.append(begin)
			pending.append((node, begin))
			pending.extend((child, -1) for child in reversed(children))
		# 終了
		return

def java_final_bindings(index: TransformIndex, roots: tuple[NormNode, ...]) -> set[int]:
	"""同名の別束縛を分け，再代入と定数変数化の観測が無い宣言を選ぶ
	ノード数 N・有効範囲の深さ D に対して O(ND)
	引数：
		index: 型のフィールドと関数の対応
		roots: 入力の正規形
	戻値：
		`final` の付与を許す宣言の識別番号
	"""
	# 有効範囲と宣言・参照の対応の収集
	scopes: list[dict[str, int]] = [{}]
	parents: list[int] = [-1]
	owners: dict[int, int] = {}
	declarations: dict[int, NormNode] = {}
	mutable: dict[int, frozenset[str]] = {}
	member_names: set[int] = set()
	pending: list[tuple[NormNode, int, frozenset[str]]] = [(node, 0, frozenset()) for node in reversed(roots)]
	while pending:
		node, scope, fields = pending.pop()
		kind, _, children = node
		if kind in (
			"block",
			"catch_clause",
			"class_body",
			"constructor_declaration",
			"enhanced_for_statement",
			"for_statement",
			"lambda_expression",
			"method_declaration"
		):
			parents.append(scope)
			scope: int = len(scopes)
			scopes.append({})
		fields: frozenset[str] = index.mutable_fields.get(id(node), fields)
		owners[id(node)] = scope
		mutable[id(node)] = fields
		if kind == "field_access" and children and children[-1][0] == "identifier":
			member_names.add(id(children[-1]))
		elif kind == "method_invocation" and children:
			if (name_node := children[2] if len(children) > 2 and children[1][0] == "." else children[0])[0] == "identifier":
				member_names.add(id(name_node))
		match kind:
			case "local_variable_declaration":
				for part in declaration_parts(node):
					declarator: NormNode|None = next((child for child in part[2] if child[0] == "variable_declarator"), None)
					if declarator and declarator[2] and declarator[2][0][0] == "identifier":
						name: str = declarator[2][0][1] or ""
						key: int = id(declarator)
						scopes[scope][name] = key if name not in scopes[scope] else -1
						declarations[key] = part
			case "catch_formal_parameter" | "formal_parameter" | "inferred_parameters":
				for child in children:
					if child[0] == "identifier":
						scopes[scope][child[1] or ""] = 0
			case "enhanced_for_statement":
				for child, following in zip(children, children[1:]):
					if child[0] == "identifier" and following[0] == ":":
						scopes[scope][child[1] or ""] = 0
			case "lambda_expression" if children and children[0][0] == "identifier":
				scopes[scope][children[0][1] or ""] = 0
		pending.extend((child, scope, fields) for child in reversed(children))
	# 書込先だけを解決し，配列要素・フィールドの更新を束縛の更新と区別
	written: set[int] = set()
	mentions: Counter[int] = Counter()
	dependencies: dict[int, set[int]] = {}
	nonconstant: set[int] = { 0 }
	for node in transform_nodes(roots):
		if node[0] == "identifier" and id(node) not in member_names:
			scope = owners[id(node)]
			while scope > -1 and node[1] not in scopes[scope]:
				scope = parents[scope]
			if scope > -1:
				mentions[scopes[scope][node[1]]] += 1
		if node[0] in ("assignment_expression", "update_expression"):
			for target in node[2][:1] if node[0] == "assignment_expression" else node[2]:
				if target[0] != "identifier":
					continue
				scope = owners[id(target)]
				while scope > -1 and target[1] not in scopes[scope]:
					scope = parents[scope]
				if scope > -1:
					written.add(scopes[scope][target[1]])
				break
	for key, declaration in declarations.items():
		declarator: NormNode = next(child for child in declaration[2] if child[0] == "variable_declarator")
		if not any(child[0] == "=" for child in declarator[2]):
			continue
		value: NormNode = declarator[2][-1]
		if mentions[key] == 1 or any(
			child[0] == "array_type" or child[0] in ("generic_type", "type_identifier") and child[1] not in ("String", "var") for child in
			declaration[2]
		):
			nonconstant.add(key)
		for part in transform_nodes((value,)):
			if part[0] in (
				"array_access",
				"array_creation_expression",
				"instanceof_expression",
				"lambda_expression",
				"method_invocation",
				"null_literal",
				"object_creation_expression",
				"switch_expression"
			):
				nonconstant.add(key)
			elif part[0] == "identifier" and id(part) not in member_names:
				scope = owners[id(part)]
				while scope > -1 and part[1] not in scopes[scope]:
					scope = parents[scope]
				if scope > -1:
					if (dependency := scopes[scope][part[1]]) > -1:
						dependencies.setdefault(dependency, set()).add(key)
				elif part[1] in mutable[id(part)]:
					nonconstant.add(key)
	# 定数式でない初期化子からの依存を１度ずつ伝播
	work: list[int] = list(nonconstant)
	while work:
		key = work.pop()
		for dependent in dependencies.get(key, set()) - nonconstant:
			nonconstant.add(dependent)
			work.append(dependent)
	# 入力の宣言へ戻し，同じ有効範囲で解決出来ない名前を除外した結果の返戻
	return {
		key for key, declaration in declarations.items() if key in nonconstant and key not in written and all(
			scopes[owners[id(child)]].get(child[1] or "") == key for part in declaration[2] if part[0] == "variable_declarator" for child in
			part[2][:1]
		)
	}

# 型の語でない C++ の宣言の指定子・属性（コンストラクター・デストラクターの見出で型と数えない）
CPP_DECLARATION_SPECIFIERS: frozenset[str] = frozenset(
	(
		"attribute_declaration",
		"attribute_specifier",
		"explicit_function_specifier",
		"ms_declspec_modifier",
		"storage_class_specifier",
		"type_qualifier",
		"virtual"
	)
)

def transform_context(
	lang: str,
	index: TransformIndex,
	function: NormNode,
	shadowed_macros: frozenset[str]
) -> tuple[str, frozenset[str]]:
	"""入力の通常関数の戻値区分と，不変指定を許す単純な束縛を調べる
	直属のノード数 N・名前数 K・全文のノード数 T・テキスト長 B・初期化子の確認量 I に対して O(N+B+I+K log(T+1))
	引数：
		lang: 言語キー
		index: 全関数で共有する出現位置
		function: 入力側の名前付関数
		shadowed_macros: 定義又は取込に依り標準の導入と確定出来ない名前
	戻値：
		返戻補完の区分と，遮蔽・更新・捕捉の無い確認済の束縛
	"""
	# 返戻型と束縛の利用文脈の収集
	head: list[NormNode] = [child for child in function[2] if child[0] not in TRANSFORM_BODIES]
	# 戻値型・修飾の語は仮引数列の外から読み，仮引数の型・既定値の語（`Unit`, `Never` 等）を関数自身の戻値と読まない
	tokens: list[str] = []
	unread: list[NormNode] = list(reversed(head))
	while unread:
		node: NormNode = unread.pop()
		if (
			node[0] in ("formal_parameters", "function_value_parameters", "method_parameters", "parameter", "parameter_list", "parameters")
		):
			continue
		if not node[2]:
			tokens.append(node[1] or "")
		unread.extend(reversed(node[2]))
	mode: str = "typed"
	match lang:
		case "ruby":
			mode = "value"
		case "javascript" | "typescript" | "tsx" | "python" | "php":
			annotations: list[NormNode] = [node for node in head if node[0] in ("return_type", "type_annotation", "type")]
			annotation_words: list[str] = [node[1] or "" for node in transform_nodes(tuple(annotations)) if not node[2] and node[0] != ":"]
			mode = "void" if not annotations or annotation_words == ["None" if lang == "python" else "void"] else "typed"
		case "c" | "cpp" | "h" | "csharp" | "java":
			if (
				any(child[1] == "void" and child[0] in ("predefined_type", "primitive_type", "void_type") for child in head) or
				# 先頭の未知の型の直後に余る型の語は，先頭を前置属性として読む（入力側の適応と同じ読み）
				lang in ("c", "cpp", "h") and len(head) > 2 and head[0][0] == "type_identifier" and
				head[1][0] in ("ERROR", "protected_error") and [part[1] for part in transform_nodes((head[1],)) if not part[2]] == ["void"] or
				"constructor" in function[0] or "destructor" in function[0] or lang == "csharp" and function[0] == "accessor_declaration" and
				any(token in ("add", "init", "remove", "set") for token in tokens) or
				# 型を持たないコンストラクター・デストラクターは，指定子・属性の他に宣言子だけを持つ（`constexpr` 等の指定子を型と数えない）
				lang in ("cpp", "h") and len([child for child in head if child[0] not in CPP_DECLARATION_SPECIFIERS]) == 1
			):
				mode = "void"
			if lang in ("cpp", "h"):
				for part in transform_nodes(tuple(head)):
					if (
						part[0] == "trailing_return_type" and
						part[2] == (("->", "->", ()), ("type_descriptor", None, (("primitive_type", "void", ()),)))
					):
						mode = "void"
		case "go":
			mode = "typed" if any(node[0] in ("type_identifier", "pointer_type", "slice_type", "result") for node in head) else "void"
		case "rust":
			mode = "typed" if "->" in tokens and "()" not in tokens else "void"
		case "kotlin" | "swift":
			mode = (
				"value" if
				lang == "swift" and "->" in tokens and "Void" not in tokens else
				"typed" if lang == "kotlin" and any(child[0] == "user_type" for child in head) and "Unit" not in tokens else "void"
			)
	if "async" in tokens and (
		lang in ("typescript", "tsx") and annotation_words == ["Promise", "<", "void", ">"] or lang == "csharp" and any(
			child[0] == "identifier" and child[1] in ("Task", "ValueTask") or
			child[0] == "qualified_name" and [part[1] for part in transform_nodes((child,)) if not part[2]] in (
				["System", ".", "Threading", ".", "Tasks", ".", "Task"],
				["System", ".", "Threading", ".", "Tasks", ".", "ValueTask"]
			) for child in head
		)
	):
		mode = "void"
	counts: Counter[str] = Counter()
	unsafe: set[str] = set()
	mentions: Counter[str] = Counter()
	# 直接の `eval` と解釈を追えないエスケープ識別子は不変指定の除外条件で，返戻の補完の条件でない（整形仕様 6.3，6.6.1）
	is_dynamic: bool = lang in ARRAY_LANGS and bool(index.count(function, index.dynamic))
	is_blocked: bool = False
	has_value_return: bool = False
	ordered: list[NormNode] = []
	# 書込・借用・捕捉と仮引数の中の文脈を子へ渡し，同じメンバーの子孫を繰り返し探索しない
	pending: list[tuple[NormNode, bool, bool, bool]] = [(function, False, False, False)]
	while pending:
		node, is_unsafe, is_nested, is_in_parameter = pending.pop()
		index.visits += 1
		kind: str = node[0]
		children: tuple[NormNode, ...] = node[2]
		if node is not function and kind in TRANSFORM_FUNCTIONS.get(lang, set()):
			# 独立して文脈を調べる関数の捕捉は，共有する名前の位置表で照会する
			continue
		is_nested |= node is not function and (
			"lambda" in kind or "closure" in kind or
			kind in ("anonymous_function", "arrow_function", "function_expression", "generator_function", "generator_function_declaration")
		)
		ordered.append(node)
		if not is_nested:
			has_value_return |= bool(transform_return(node))
			# Ruby の `yield` はブロックの呼出で，ジェネレーターを作らない
			if (
				kind in ("co_await_expression", "co_return_statement", "co_yield_statement", "yield_expression", "yield_statement") and
				lang != "java" or kind == "yield" and lang != "ruby" or "generator" in kind
			):
				is_blocked = True
			# 仮引数の中の属性（Swift の型の属性 `@Sendable` 等）は其の仮引数の物で，本体の制御・戻値を変えない
			if "macro" in kind or lang in ("rust", "swift") and "attribute" in kind and not is_in_parameter:
				# 標準の出力マクロと診断属性だけを，独立した固定の契約で認める
				name: str = next((part[1] or "" for part in transform_nodes(children) if part[0] == "identifier"), "")
				if lang != "rust" or "macro" in kind and (kind != "macro_invocation" or name in shadowed_macros) or name not in (
					RUST_REGISTERED_MACROS if
					"macro" in kind else
					("allow", "cold", "deny", "deprecated", "doc", "forbid", "inline", "must_use", "warn")
				):
					is_blocked = True
		if kind in TRANSFORM_DECLARATORS or kind in ("property_declaration", "var_declaration"):
			for part in declaration_parts(node):
				if name := transform_binding(part):
					counts[name] += 1
		if kind in ("identifier", "simple_identifier"):
			mentions[node[1] or ""] += 1
			if is_unsafe or is_nested:
				unsafe.add(node[1] or "")
			if lang in ARRAY_LANGS and (node[1] == "eval" or "\\" in (node[1] or "")):
				is_dynamic = True
		# 反復の見出の役割 `update` は更新式でなく，其の中の名前は其々の式の役割で読む
		is_update: bool = (
			kind != "update" and "update" in kind or
			kind in ("postfix_expression", "prefix_expression") and any(child[0] in ("++", "--") for child in children)
		)
		# マクロの実引数は，展開後の可変借用を否定出来ない
		is_borrow: bool = kind in ("borrow_expression", "reference_expression", "macro_invocation")
		is_receiver: bool = lang == "rust" and kind == "call_expression" and bool(children) and children[0][0] == "field_expression"
		is_parameter: bool = kind in ("formal_parameter", "parameter", "parameter_declaration", "simple_parameter", "typed_parameter")
		iteration_target: int = (
			next((idx - 1 for idx, child in enumerate(children) if child[0] in ("in", "of")), -1) if kind == "for_in_statement" else -1
		)
		for idx, child in enumerate(children):
			pending.append(
				(
					child,
					is_unsafe or "assignment" in kind and not idx or idx == iteration_target or is_update or is_borrow or is_parameter or
					is_receiver and not idx,
					is_nested,
					is_in_parameter or is_parameter
				)
			)
	# 後置の戻値型を持たない `auto`，`decltype(auto)` の戻値型は，値を返す返戻が本体に無ければ `void` に推論される（C++ の [dcl.spec.auto]）
	if (
		lang in ("cpp", "h") and not has_value_return and any(
			child[0] == "placeholder_type_specifier" and
			[part[1] for part in transform_nodes((child,)) if not part[2]] in (["auto"], ["decltype", "auto"]) for child in head
		) and
		any(child[0] == "function_declarator" and not any(part[0] == "trailing_return_type" for part in child[2]) for child in head)
	):
		mode = "void"
	# 直属で数えた名前との差は，ネストした本体に在る同名の参照又は束縛である
	for name in counts:
		if index.count(function, index.mentions.get(name, [])) > mentions[name]:
			unsafe.add(name)
	if is_blocked or any(token in ("Never", "_Noreturn", "noreturn") for token in tokens):
		if lang == "rust" and not index.count(function, index.attributes):
			begin, end = index.spans[id(function)]
			macro_idx: int = bisect_left(index.macros, end) - 1
			last_macro: int = index.macros[macro_idx] if -1 < macro_idx and begin <= index.macros[macro_idx] else end
			late: set[str] = {
				transform_binding(part) for part in ordered if part[0] == "let_declaration" and index.spans[id(part)][1] - 1 > last_macro
			}
			# マクロより後に導入した束縛だけを確定した結果の返戻
			return "blocked", frozenset(name for name in late if counts[name] == 1 and name not in unsafe)
		# 未確認の制御・捕捉・外部効果へ補完を広げない区分の返戻
		return "blocked", frozenset()
	# 同じ綴りの別束縛が無く，更新先でもない対象の返戻
	safe: set[str] = { name for name, count in counts.items() if count == 1 and name not in unsafe } if not is_dynamic else set()
	# 戻値の区分と不変指定の保存条件の返戻
	return mode, frozenset(safe)

def transform_return(node: NormNode) -> tuple[NormNode, ...]|None:
	"""返戻文の値を，通常の式及びラベル付の脱出から区別する
	直接の子数 N に対して O(N)
	引数：
		node: 返戻候補の構文
	戻値：
		返戻値の列
		返戻文でない場合は `None`
	"""
	# 返戻文の値の照合
	if node[0] in TRANSFORM_RETURNS and node[2] and node[2][0][0] == "return":
		# 脱出先を修飾しない返戻の値の返戻
		return node[2][1:]
	# 返戻以外の返戻
	return None

def is_transform_terminal(node: NormNode) -> bool:
	"""入力に明示した無条件の脱出又は全枝の脱出を判定する
	部分木のノード数 N に対して O(N)
	引数：
		node: 入力側の末尾文
	戻値：
		入力側で後続へ達しない事が構文から確定する場合は真
	"""
	# 無条件の脱出の照合
	facts: dict[int, bool] = {}
	for part in reversed(list(transform_nodes((node,)))):
		children: list[NormNode] = [child for child in part[2] if child[0] not in ("{", "}", "else", ":")]
		is_terminal: bool = (
			transform_return(part) is not None or part[0] in ("raise_statement", "throw", "throw_expression", "throw_statement")
		)
		if part[0] in TRANSFORM_SEQUENCES | { "else_clause" } and children:
			is_terminal = facts[id(children[-1])]
		elif part[0] == "if_statement" and len(children) > 1 and children[-1][0] == "else_clause":
			is_terminal = facts[id(children[-2])] and facts[id(children[-1])]
		facts[id(part)] = is_terminal
	# 入力の脱出事実の返戻
	return facts[id(node)]

def binding_names(node: NormNode) -> tuple[NormNode, ...]:
	"""束縛パターンの導入名だけを，キー・型・既定値から区別して列挙する
	パターンのノード数 N に対して O(N)
	引数：
		node: 宣言子又は束縛パターン
	戻値：
		原文順の導入名
	"""
	# 束縛パターンの走査
	found: list[NormNode] = []
	pending: list[NormNode] = [node]
	while pending:
		part: NormNode = pending.pop()
		kind, _, children = part
		match kind:
			case "identifier" | "shorthand_property_identifier_pattern" | "simple_identifier":
				found.append(part)
			case "assignment_pattern" | "variable_declarator" if children:
				pending.append(children[0])
			case "pair_pattern" if children:
				pending.append(children[-1])
			case _ if kind in (
				"array_pattern",
				"captured_pattern",
				"multi_variable_declaration",
				"mut_pattern",
				"object_pattern",
				"pattern",
				"ref_pattern",
				"rest_pattern",
				"tuple_pattern",
				"variable_declaration"
			):
				pending.extend(reversed(children))
			case "let_declaration" | "lexical_declaration" | "property_declaration":
				end: int = next((idx for idx, child in enumerate(children) if child[0] in ("=", "by")), len(children))
				pending.extend(reversed(children[:end]))
	# キーと初期化の参照を含めない名前の返戻
	return tuple(found)

def immutable_bindings(lang: str, roots: tuple[NormNode, ...]) -> set[int]:
	"""宣言と更新先をスコープで対応付け，不変指定を許す導入名を選ぶ
	ノード数 N・最大スコープ深さ D に対して O(ND)
	引数：
		lang: 言語キー
		roots: 入力の正規形
	戻値：
		書込・未知の捕捉を持たない導入名の識別番号
	"""
	# 宣言と書込の対応の構築
	scopes: list[dict[str, int]] = [{}]
	parents: list[int] = [-1]
	owners: dict[int, int] = {}
	bindings: set[int] = set()
	names: set[int] = set()
	pending: list[tuple[NormNode, int, bool]] = [(node, 0, False) for node in reversed(roots)]
	while pending:
		node, scope, is_local = pending.pop()
		kind, _, children = node
		if kind in TRANSFORM_FUNCTIONS.get(lang, set()) or kind in ("function_body", "lambda_literal"):
			is_local: bool = True
		elif kind in TRANSFORM_TYPE_BODIES:
			is_local = False
		if lang == "kotlin" and kind in TRANSFORM_TYPE_BODIES or kind in (
			"arrow_function",
			"block",
			"closure_expression",
			"for_in_statement",
			"for_statement",
			"function_body",
			"function_declaration",
			"function_expression",
			"function_item",
			"lambda_expression",
			"lambda_literal",
			"method_definition",
			"statement_block"
		):
			parents.append(scope)
			scope: int = len(scopes)
			scopes.append({})
		owners[id(node)] = scope
		introduced: tuple[NormNode, ...] = ()
		match kind:
			case "let_declaration" | "lexical_declaration" | "property_declaration":
				introduced = binding_names(node)
			case "for_in_statement":
				if (
					(position := next((idx for idx, child in enumerate(children) if child[0] in ("const", "let")), -1)) > -1 and
					position + 1 < len(children)
				):
					introduced = binding_names(children[position + 1])
			case "formal_parameters" | "function_value_parameters" | "lambda_parameters" | "parameter" | "parameters":
				introduced = tuple(part for part in transform_nodes(children) if part[0] in ("identifier", "simple_identifier"))
		for name in introduced:
			key: str = name[1] or ""
			scopes[scope][key] = id(name) if key not in scopes[scope] else -1
			names.add(id(name))
			if kind in ("for_in_statement", "let_declaration", "lexical_declaration") or kind == "property_declaration" and is_local:
				bindings.add(id(name))
		pending.extend((child, scope, is_local) for child in reversed(children))
	unsafe: set[int] = set()
	pending_refs: list[tuple[NormNode, bool]] = [(node, False) for node in reversed(roots)]
	while pending_refs:
		node, is_write = pending_refs.pop()
		kind, _, children = node
		if kind in ("identifier", "shorthand_property_identifier_pattern", "simple_identifier") and id(node) not in names:
			scope = owners[id(node)]
			while scope > -1 and node[1] not in scopes[scope]:
				scope = parents[scope]
			if scope > -1 and is_write:
				unsafe.add(scopes[scope][node[1]])
		if kind in ("identifier", "simple_identifier") and (node[1] == "eval" or "\\" in (node[1] or "")):
			unsafe.update(bindings)
		# 反復の見出の役割 `update` は更新式でなく，其の中の名前は其々の式の役割で読む
		is_update: bool = (
			kind != "update" and "update" in kind or
			kind in ("postfix_expression", "prefix_expression") and any(child[0] in ("++", "--") for child in children)
		)
		iteration: int = (
			next((idx - 1 for idx, child in enumerate(children) if child[0] in ("in", "of")), -1) if kind == "for_in_statement" else -1
		)
		for idx, child in enumerate(children):
			is_target: bool = "assignment" in kind and not idx or idx == iteration
			if lang == "rust":
				is_target |= kind == "reference_expression" and any(part[0] == "mutable_specifier" for part in children)
				is_target |= kind == "call_expression" and not idx
				is_target |= kind == "let_declaration" and any(
					part[0] == "ref_pattern" and any(inner[0] == "mutable_specifier" for inner in transform_nodes((part,))) for part in
					transform_nodes(children)
				)
				is_target |= kind == "macro_invocation"
			if (
				lang in ("javascript", "kotlin") and
				child[0] in ("indexing_expression", "member_expression", "navigation_expression", "subscript_expression")
			):
				is_target = False
			pending_refs.append(
				(
					child,
					(is_write or is_update or is_target) and not (lang == "rust" and kind == "index_expression" and idx) and not (
						lang in ("javascript", "kotlin") and
						child[0] in ("indexing_expression", "member_expression", "navigation_expression", "subscript_expression")
					)
				)
			)
	# 曖昧な重複導入も除いた，確認済の名前の返戻
	return bindings.intersection(name for scope in scopes for name in scope.values()) - unsafe

def type_script_constants(roots: tuple[NormNode, ...], reasons: dict[int, str]|None = None) -> set[int]:
	"""スコープで参照を解決し，型の観測を変えない宣言子だけを選ぶ
	ノード数 N・最大スコープ深さ D に対して O(ND)
	引数：
		roots: 入力側の正規形の木
		reasons: 宣言子毎の非変換の理由の格納先
	戻値：
		型を保持し，書込の無い宣言子の識別番号
	"""
	# 型の観測と導入名の照合
	scopes: list[dict[str, int]] = [{}]
	parents: list[int] = [-1]
	capture_scopes: set[int] = set()
	owners: dict[int, int] = {}
	declarations: dict[int, NormNode] = {}
	names: set[int] = set()
	unconfirmed: set[int] = set()
	pending: list[tuple[NormNode, int]] = [(node, 0) for node in reversed(roots)]
	while pending:
		node, scope = pending.pop()
		kind, _, children = node
		if (
			is_capture_scope := kind in (
				"arrow_function",
				"class",
				"class_declaration",
				"function_declaration",
				"function_expression",
				"generator_function",
				"generator_function_declaration",
				"method_definition"
			)
		) or kind in ("constructor_type", "function_type", "statement_block"):
			parents.append(scope)
			scope: int = len(scopes)
			scopes.append({})
			if is_capture_scope:
				capture_scopes.add(scope)
		owners[id(node)] = scope
		if kind == "variable_declarator" and children:
			bindings: tuple[NormNode, ...] = binding_names(node)
			for binding in bindings:
				name: str = binding[1] or ""
				scopes[scope][name] = id(node) if name not in scopes[scope] else -1
				names.add(id(binding))
			declarations[id(node)] = node
			annotation: NormNode|None = next((child for child in children if child[0] == "type_annotation"), None)
			is_stable: bool = False
			if children[0][0] == "identifier":
				is_stable = annotation is not None or children[-1][0] in ("array", "arrow_function", "function_expression", "object", "regex")
			elif annotation and annotation[2]:
				is_stable = (
					(children[0][0], annotation[2][-1][0], children[-1][0]) in
					(("array_pattern", "array_type", "array"), ("object_pattern", "object_type", "object")) and not any(
						part[0] in
						("array_pattern", "assignment_pattern", "computed_property_name", "object_assignment_pattern", "object_pattern") for part in
						transform_nodes(children[0][2])
					)
				)
			if not bindings or not is_stable or not any(child[0] == "=" for child in children):
				unconfirmed.add(id(node))
				if reasons is not None:
					reasons[id(node)] = "初期化・宣言型又は分割した型の相関を確認出来ない"
		elif kind in ("optional_parameter", "required_parameter"):
			for child in children:
				if child[0] == "=":
					break
				if child[0] == "identifier":
					scopes[scope][child[1] or ""] = -1
					names.add(id(child))
		pending.extend((child, scope) for child in reversed(children))
	unsafe: set[int] = set()
	pending_refs: list[tuple[NormNode, bool]] = [(node, False) for node in reversed(roots)]
	while pending_refs:
		node, is_write = pending_refs.pop()
		kind, _, children = node
		if kind in ("member_expression", "subscript_expression"):
			is_write: bool = False
		if kind in ("identifier", "shorthand_property_identifier", "shorthand_property_identifier_pattern") and id(node) not in names:
			scope = owners[id(node)]
			is_captured: bool = False
			while scope > -1 and node[1] not in scopes[scope]:
				# 関数・クラスの境界を越える絞込は処理系のバージョンに依る為，許可しない
				is_captured |= scope in capture_scopes
				scope = parents[scope]
			if scope > -1:
				binding: int = scopes[scope][node[1]]
				annotation: NormNode|None = (
					next((child for child in declarations.get(binding, ("", None, ()))[2] if child[0] == "type_annotation"), None)
				)
				if is_write or is_captured and not (
					annotation and annotation[2] and annotation[2][-1][0] in ("array_type", "object_type") and
					declarations[binding][2][0][0] == "identifier"
				):
					unsafe.add(binding)
					if reasons is not None:
						reasons[binding] = "捕捉先での型の絞込が未確認" if is_captured else "再代入又は増減が在る"
		if kind == "identifier" and (node[1] == "eval" or "\\" in (node[1] or "")):
			unsafe.update(declarations)
			if reasons is not None:
				reasons.update((key, "eval 又は識別子の解釈が未確認") for key in declarations)
		is_update: bool = kind in ("discarded_update", "update_expression")
		iteration: int = (
			next((idx - 1 for idx, child in enumerate(children) if child[0] in ("in", "of")), -1) if kind == "for_in_statement" else -1
		)
		for idx, child in enumerate(children):
			pending_refs.append((child, is_write or is_update or "assignment" in kind and not idx or idx == iteration))
	# 導入名と参照を同じ有効範囲で対応付けた結果の返戻
	confirmed: set[int] = {
		key for key, declaration in declarations.items() if all(
			scopes[owners[key]].get(binding[1] or "") == key for binding in binding_names(declaration)
		)
	}
	if reasons is not None:
		reasons.update((key, "導入名の解決が未確認") for key in declarations.keys() - confirmed)
	# 全ての導入名の解決と保存条件を満たす宣言子の返戻
	return confirmed - unsafe - unconfirmed

def is_rust_tail_value_movable(node: NormNode) -> bool:
	"""一時値の借用・射影を含まない末尾値の形を確認する
	式のノード数 N に対して O(N)
	引数：
		node: 返戻へ移す末尾式
	戻値：
		値の直接移動又は既存の場所からの読取を確認出来れば真
	"""
	# 末尾値の保存条件の走査
	pending: list[tuple[NormNode, bool]] = [(node, True)]
	while pending:
		part, can_call = pending.pop()
		kind, _, children = part
		match kind:
			case "call_expression":
				if not children or (
					(callee := children[0])[0] not in ("field_expression", "generic_function", "identifier", "scoped_identifier") or
					not can_call and callee[0] != "field_expression" and
					not (callee[0] == "generic_function" and callee[2] and callee[2][0][0] == "field_expression")
				):
					# 保存条件を満たさない場合の偽の返戻
					return False
				# 実引数の値は呼出先へ移り，受手だけが場所を要する
				pending.extend((child, child[0] == "arguments") for child in children)
			case "closure_expression":
				if not can_call:
					# 未確認の保存条件の偽の返戻
					return False
			case "field_expression" | "index_expression":
				if (
					children[0][0] not in
					("field_expression", "identifier", "index_expression", "raw_string_literal", "reference_expression", "self", "string_literal")
				):
					# 射影先の寿命を確認出来ない場合の偽の返戻
					return False
				# 射影の対象だけが場所を要し，添字の値は添字の演算へ移る
				pending.extend((child, bool(idx) and kind == "index_expression") for idx, child in enumerate(children))
			case "binary_expression" | "unary_expression":
				# 比較の被演算子と単項の参照外しの対象は参照で受ける為，値を作る式を置けない（二項の `*` は乗算で，被演算子を値で受ける）
				# 遅延評価の論理演算の右辺は独立した一時値の範囲を持つ
				pending.extend(
					(
						child,
						can_call and
						not any(part[0] in (("!=", "<", "<=", "==", ">", ">=") if kind == "binary_expression" else ("*",)) for part in children)
					) for child in (children[:1] if kind == "binary_expression" and any(part[0] in ("&&", "||") for part in children) else children)
				)
			case "await_expression":
				if not can_call or not children:
					# 待機の結果を場所として使う場合の偽の返戻
					return False
				# 待機の対象は値として移り，残る値の破棄を観測しない
				pending.append((children[0], True))
			case "block":
				# 文は其々が独立した一時値の範囲を持ち，末尾式の一時値だけが外側の文の終わり迄生きる
				if (
					not any(child[0] == "discarded_tail" for child in children) and len(children) > 1 and
					children[-2][0] not in ("let_declaration", "{")
				):
					pending.append((children[-2], can_call))
			case "type_cast_expression":
				# 型は値を作らず，変換の対象だけが値を与える
				if children:
					pending.append((children[0], can_call))
			case "const_block" | "loop_expression" | "scoped_identifier":
				# 定数のブロックは実行時の一時値を作らず，反復の本体は独立した一時値の範囲を持つ
				# パスは名前だけを指し，其の中の型 (`<T as U>`, `T::<u8>`) は値を作らない
				continue
			case "reference_expression":
				# 既存の場所の参照は一時値を作らない
				operand: NormNode|None = next((child for child in children if child[0] not in ("&", "mutable_specifier")), None)
				if operand is None or operand[0] not in ("field_expression", "identifier", "index_expression", "self"):
					# 参照先の寿命を確認出来ない場合の偽の返戻
					return False
				pending.append((operand, False))
			case "try_expression":
				# `?` は値を移して分岐し，残る値の破棄を観測しない
				pending.extend((child, can_call) for child in children)
			case "boolean_literal" | "char_literal" | "float_literal" | "integer_literal" | "raw_string_literal" | "string_literal":
				# 一時値を作らないリテラルの値
				continue
			case "struct_expression":
				# 構造体の生成は各フィールドの値を移し，生成した値は一時値に為らない
				for child in children:
					if child[0] == "field_initializer_list":
						for field in child[2]:
							if field[0] in ("field_initializer", "base_field_initializer") and field[2]:
								pending.append((field[2][-1], can_call))
							elif field[0] == "shorthand_field_initializer":
								pending.extend((name, can_call) for name in field[2])
							elif field[0] not in ("{", "}", ","):
								# 未確認の保存条件の偽の返戻
								return False
			case "if_expression":
				# 条件と各枝は独立した一時値の範囲を持ち，`if let` の照合の対象だけが式の終わり迄生きる
				for child in children:
					if child[0] == "let_condition" and child[2]:
						if (value := child[2][-1])[0] not in ("field_expression", "identifier", "reference_expression", "self"):
							# 照合の対象の寿命を確認出来ない場合の偽の返戻
							return False
						pending.append((value, False))
			case "match_expression":
				# 照合の対象は照合の終わり迄生きる為，既存の場所に限る（各節は独立した一時値の範囲を持つ）
				scrutinee: NormNode|None = next((child for child in children if child[0] not in ("match", "match_block")), None)
				if scrutinee is None or scrutinee[0] not in ("field_expression", "identifier", "reference_expression", "self"):
					# 照合の対象の寿命を確認出来ない場合の偽の返戻
					return False
				pending.append((scrutinee, False))
			case "generic_function":
				if not children:
					return False
				pending.append((children[0], can_call))
			case _ if kind in (
				"arguments",
				"array_expression",
				"break_expression",
				"else_clause",
				"infinite_loop",
				"parenthesized_expression",
				"range_expression",
				"tuple_expression",
				"unsafe_block"
			):
				pending.extend((child, can_call) for child in children)
			case _ if children or kind not in {
				"!",
				"!=",
				"%",
				"&",
				"&&",
				"(",
				")",
				"*",
				"+",
				",",
				"-",
				".",
				"..",
				"..=",
				"/",
				"::",
				"<",
				"<<",
				"<=",
				"==",
				">",
				">=",
				">>",
				"[",
				"]",
				"^",
				"as",
				"boolean_literal",
				"break",
				"char_literal",
				"crate",
				"else",
				"field_identifier",
				"float_literal",
				"identifier",
				"if",
				"integer_literal",
				"loop",
				"primitive_type",
				"?",
				";",
				"self",
				"super",
				"unit_expression",
				"unsafe",
				"{",
				"|",
				"||",
				"}"
			}:
				# 末尾値の保存条件が未確認の場合の偽の返戻
				return False
	# 借用又は破棄順の未確認の変化が無い値の返戻
	return True

def has_rust_known_effects(node: NormNode, shadowed: frozenset[str]) -> bool:
	"""クロージャを含む関数の未展開効果を，独立した標準登録で確認する
	対象のノード数 N に対して O(N)
	引数：
		node: 関数又は属性
		shadowed: 標準の導入を確認出来ない名前
	戻値：
		返戻補完を妨げる未確認の効果が無ければ真
	"""
	# 属性とマクロの効果の照合
	pending: list[NormNode] = [node]
	while pending:
		part: NormNode = pending.pop()
		kind, _, children = part
		if part is not node and kind in ("function_item", "macro_definition"):
			continue
		if kind == "attribute":
			if not children or children[0][1] not in ("allow", "cold", "deny", "deprecated", "doc", "forbid", "inline", "must_use", "warn"):
				# 未確認の属性を持つ場合の偽の返戻
				return False
			continue
		if kind == "macro_invocation":
			if (name := children[0][1] or "" if children else "") not in RUST_REGISTERED_MACROS or name in shadowed:
				# 未確認又は遮蔽されたマクロの場合の偽の返戻
				return False
			for argument in transform_nodes(children[2:]):
				if argument[0] in ("#", "return") or argument[1] == "return":
					# 未展開の効果を持つ場合の偽の返戻
					return False
				# 実引数のトークン列では，列の頭又は記号に続く `!` だけが否定の演算子で，其れ以外（名前・キーワード等のトークンに続く物）はマクロ呼出と読む
				tokens: tuple[NormNode, ...] = argument[2]
				for idx, token in enumerate(tokens):
					if token[0] == "!" and idx and any(char.isalnum() or char == "_" for char in tokens[idx - 1][0]) and (
						tokens[idx - 1][0] != "identifier" or tokens[idx - 1][1] not in RUST_REGISTERED_MACROS or tokens[idx - 1][1] in shadowed or
						idx > 1 and tokens[idx - 2][0] == "::"
					):
						# 未登録・遮蔽又は経路付のマクロの呼出を実引数に持つ場合の偽の返戻
						return False
			continue
		pending.extend(children)
	# 確認済の効果の返戻
	return True

def rust_return_functions(roots: tuple[NormNode, ...], shadowed: frozenset[str]) -> set[int]:
	"""包含項目と直前の属性を保持して返戻補完可能な関数を集める
	ノード数 N・ネストした関数の深さ D に対して O(ND)
	引数：
		roots: 入力の正規形
		shadowed: 標準マクロを遮蔽する名前
	戻値：
		未確認の属性・マクロが無い関数の識別子
	"""
	# 関数と属性の対応の収集
	confirmed: set[int] = set()
	pending: list[tuple[tuple[NormNode, ...], bool]] = [(roots, True)]
	while pending:
		sequence, is_inherited = pending.pop()
		has_attributes: bool = is_inherited
		for part in sequence:
			if part[0] == "attribute_item":
				has_attributes &= has_rust_known_effects(part, shadowed)
				continue
			if part[0] == "inner_attribute_item":
				is_inherited &= has_rust_known_effects(part, shadowed)
				has_attributes &= is_inherited
				continue
			if (
				part[0] == "function_item" and has_attributes and not any(child[0] == "never_type" for child in part[2]) and
				has_rust_known_effects(part, shadowed)
			):
				confirmed.add(id(part))
			pending.append((part[2], has_attributes))
			has_attributes = is_inherited
	# 属性の適用範囲を保持した関数の返戻
	return confirmed

# Kotlin の言語仕様の硬いキーワード（名前に使えない語）
KOTLIN_HARD_KEYWORDS: frozenset[str] = frozenset(
	(
		"as",
		"break",
		"class",
		"continue",
		"do",
		"else",
		"false",
		"for",
		"fun",
		"if",
		"in",
		"interface",
		"is",
		"null",
		"object",
		"package",
		"return",
		"super",
		"this",
		"throw",
		"true",
		"try",
		"typealias",
		"typeof",
		"val",
		"var",
		"when",
		"while"
	)
)

def kotlin_statement_source(text: str) -> str:
	"""改行で終わる呼出・返戻と，閉波括弧の境界をパーサーへ明示する
	原文長 N に対して O(N)
	引数：
		text: 独立した入力又は候補
	戻値：
		文字列・コメントの本文を保持した解析用のソース
	"""
	# Kotlin の文境界の走査
	pattern: (
		str
	) = r'''"""[\s\S]*?"""|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|`[^`]*`|//[^\r\n]*|/\*[\s\S]*?\*/|\s+|\w+|\?\.|::|\+\+|--|->|.'''
	tokens: list[re.Match[str]] = list(re.finditer(pattern, text))
	if any(part[0].startswith("/*") and "/*" in part[0][2:] or part[0].startswith("\"") and "${" in part[0] for part in tokens):
		# 未解釈のネストと補間を保つ原文の返戻
		return text
	code: list[re.Match[str]] = [part for part in tokens if not part[0].isspace() and not part[0].startswith(("//", "/*"))]
	edits: list[tuple[int, int, str]] = []
	depth: list[str] = []
	should_close_control: bool = False
	# アノテーションの名前（`@` から始まる修飾名，使用位置の指定を含む）の終わりと，アノテーションの実引数の閉括弧の位置
	annotation_ends: set[int] = set()
	for idx, token in enumerate(code):
		head: int = idx
		while head > 1 and code[head - 1][0] == "." and code[head - 2][0].isidentifier():
			head -= 2
		if token[0].isidentifier() and head and (
			code[head - 1][0] == "@" or
			head > 2 and code[head - 1][0] == ":" and code[head - 2][0].isidentifier() and code[head - 3][0] == "@"
		):
			annotation_ends.add(idx)
	# 中置関数の名前（同じ行の被演算子の後の名前）と宣言の名前（`class`, `interface`, `fun` の後の名前と `constructor`）の位置
	# 其の後の改行は文の区切でない（Kotlin の文法の infixFunctionCall, classDeclaration, functionDeclaration, primaryConstructor は其の後の改行を許す）
	continued: set[int] = set()
	is_operand: bool = False
	for idx, token in enumerate(code):
		value: str = token[0]
		is_adjacent: bool = bool(idx) and "\n" not in text[code[idx - 1].end():token.start()]
		if value.isidentifier() and value not in KOTLIN_HARD_KEYWORDS:
			is_named: bool = bool(idx) and code[idx - 1][0] in ("class", "fun", "interface") or value == "constructor"
			if is_named or is_adjacent and is_operand:
				continued.add(idx)
			is_operand = not is_named and not (is_adjacent and is_operand)
		else:
			is_operand = value in (")", "]", "false", "null", "super", "this", "true") or value[:1].isdigit() or value[:1] in "\"'`"
	for idx, token in enumerate(code):
		value: str = token[0]
		if value == "}":
			edits.append((token.start(), token.start(), "\n"))
		if idx:
			previous: re.Match[str] = code[idx - 1]
			gap: str = text[previous.end():token.start()]
			is_complete: bool = (
				not should_close_control and
				(previous[0] in (")", "]", "}", "++", "--", "return") or previous[0].isalnum() and idx - 1 not in continued)
			)
			# アノテーションの後の改行は宣言の区切でなく，アノテーションは後続の宣言へ付く（Kotlin のアノテーションの後の改行の許容）
			if (
				("\n" in gap or "\r" in gap) and is_complete and idx - 1 not in annotation_ends and (not depth or depth[-1] == "{") and
				(value in ("(", "::", "val", "var") or previous[0] == "return")
			):
				edits.append((previous.end(), previous.end(), ";"))
				if value == "(" and idx + 2 < len(code) and code[idx + 1][0].isidentifier() and code[idx + 2][0] == ")":
					edits.append((token.start(), token.end(), ""))
					edits.append((code[idx + 2].start(), code[idx + 2].end(), ""))
		should_close_control = False
		if value in ("(", "[", "{"):
			depth.append(
				"control" if
				value == "(" and idx and code[idx - 1][0] in ("catch", "for", "if", "when", "while") else
				"annotation" if value == "(" and idx - 1 in annotation_ends else value
			)
		elif value in (")", "]", "}") and depth:
			closed: str = depth.pop()
			should_close_control = closed == "control"
			if closed == "annotation":
				annotation_ends.add(idx)
	chunks: list[str] = []
	position: int = 0
	for start, end, addition in sorted(set(edits)):
		chunks.extend((text[position:start], addition))
		position = end
	chunks.append(text[position:])
	# トークンの順序と明示した文境界の返戻
	return "".join(chunks)

def php_statement_source(roots: list[Node], text: str) -> str:
	"""トークンの文法順から `else` の所属を求め，埋込の単一文を囲む
	トークン数 N・ネストの深さ D に対して O(ND)
	引数：
		roots: 原文の木
		text: 原文
	戻値：
		分岐と反復の所属を明示した同じ文列
	"""
	# PHP の文境界の走査
	tokens: list[Node] = [node for node, _, _ in source_leaves(roots) if not is_comment(node.type)]
	pairs: dict[int, int] = {}
	stack: list[int] = []
	for idx, token in enumerate(tokens):
		if token.type in ("(", "[", "{"):
			stack.append(idx)
		elif token.type in (")", "]", "}") and stack:
			start: int = stack.pop()
			if (tokens[start].type, token.type) in (("(", ")"), ("[", "]"), ("{", "}")):
				pairs[start] = idx
	edits: set[tuple[int, int]] = set()
	def statement(position: int, depth: int) -> int:
		"""最も内側の未対応の `if` へ `else` を結び，文の直後を返す
		読むトークンの数 T に対して O(T)
		引数：
			position: 文の先頭のトークン位置
			depth: 文のネストの深さ
		戻値：
			確認した文の直後の位置，欠落・対象外の記法・言語の境界又は１００段超のネストなら `-1`
		"""
		# 文の先頭と終端の照合
		if position >= len(tokens) or depth > 100: # 文のネストを調べる上限
			# 範囲外又は深さの未確認の返戻
			return -1
		kind: str = tokens[position].type
		match kind:
			case "{":
				# 波括弧の対応する直後の位置の返戻
				return pairs.get(position, -2) + 1
			case "if" | "elseif" | "while" | "for" | "foreach" | "declare":
				opening: int = position + 1
				if opening not in pairs or tokens[opening].type != "(":
					# 条件の対応を確定出来ない結果の返戻
					return -1
				body: int = pairs[opening] + 1
				if body >= len(tokens) or tokens[body].type == ":":
					# 対象外の選択記法又は欠落した本体の返戻
					return -1
				end: int = statement(body, depth + 1)
				if end < 0:
					# 未確認の本体の返戻
					return -1
				if tokens[body].type != "{":
					edits.add((tokens[body].start, tokens[end - 1].end))
				if kind in ("if", "elseif") and end < len(tokens):
					if tokens[end].type == "elseif":
						# 後続する条件節の末尾の返戻
						return statement(end, depth + 1)
					if tokens[end].type == "else":
						body = end + 1
						end = statement(body, depth + 1)
						if end != -1 and tokens[body].type != "{":
							edits.add((tokens[body].start, tokens[end - 1].end))
				# 本体と後続節の末尾の返戻
				return end
			case "switch":
				opening = position + 1
				if (
					opening not in pairs or tokens[opening].type != "(" or (block := pairs[opening] + 1) not in pairs or tokens[block].type != "{"
				):
					# 対象外の選択記法又は対応を確定出来ない結果の返戻
					return -1
				# 波括弧の本体で終わる切替の直後の返戻
				return pairs[block] + 1
			case "try":
				end = position + 1
				if end not in pairs or tokens[end].type != "{":
					# 本体の対応を確定出来ない結果の返戻
					return -1
				end = pairs[end] + 1
				while end < len(tokens) and tokens[end].type in ("catch", "finally"):
					if tokens[end].type == "catch":
						if end + 1 not in pairs or tokens[end + 1].type != "(":
							# 捕捉の見出の対応を確定出来ない結果の返戻
							return -1
						end = pairs[end + 1] + 1
					else:
						end += 1
					if end not in pairs or tokens[end].type != "{":
						# 節の本体の対応を確定出来ない結果の返戻
						return -1
					end = pairs[end] + 1
				# 波括弧の節で終わる例外処理の直後の返戻
				return end
			case "do":
				end = statement(position + 1, depth + 1)
				if end < 0 or end + 1 not in pairs or tokens[end].type != "while":
					# 後置条件の対応が無い結果の返戻
					return -1
				end = pairs[end + 1] + 1
				# 後置条件と終端を含む末尾の返戻
				return end + 1 if end < len(tokens) and tokens[end].type == ";" else -1
		while position < len(tokens):
			if tokens[position].type in ("php_end_tag", "text", "}", "ERROR"):
				# 言語の境界を越えない未確認の返戻
				return -1
			if tokens[position].type == ";":
				# 終端記号の直後の返戻
				return position + 1
			position = pairs.get(position, position) + 1
		# 終端を確定出来ない結果の返戻
		return -1
	for idx, token in enumerate(tokens):
		if token.type in ("if", "elseif", "while", "for", "foreach", "declare"):
			statement(idx, 0)
	chunks: list[str] = []
	position: int = 0
	openings: Counter[int] = Counter(start for start, _ in edits)
	closings: Counter[int] = Counter(end for _, end in edits)
	for start in sorted(openings.keys() | closings.keys()):
		chunks.extend((text[position:start], "}" * closings[start], "{" * openings[start]))
		position = start
	chunks.append(text[position:])
	# 文と脱出先の同じ選択表現の返戻
	return "".join(chunks)

def csharp_pattern_operand_edits(roots: list[Node]) -> list[tuple[int, int, str]]:
	"""型検査の定数パターンが型検査より優先順位の低い二項演算を取り込んだ読違の，型検査を囲む編集を求める
	処理系は `x is null || y` を `(x is null) || y` と読む為，定数パターンの最も左の被演算子迄を型検査とする
	ノード数 N に対して O(N)
	引数：
		roots: C# の原文を持つ木
	戻値：
		挿入する括弧の位置と本文の組（読違が無ければ空）
	"""
	# 読違の型検査の収集
	edits: list[tuple[int, int, str]] = []
	pending: list[Node] = list(roots)
	while pending:
		node: Node = pending.pop()
		named: list[Node] = [child for child in node.children if child.kind == "N" and not is_comment(child.type)]
		pattern: Node|None = named[-1] if node.type == "is_pattern_expression" and len(named) == 2 else None
		while pattern is not None and pattern.type == "negated_pattern":
			inner: list[Node] = [child for child in pattern.children if child.kind == "N" and not is_comment(child.type)]
			pattern = inner[0] if len(inner) == 1 else None
		operand: Node|None = None
		if pattern is not None and pattern.type == "constant_pattern":
			inner = [child for child in pattern.children if child.kind == "N" and not is_comment(child.type)]
			operand = inner[0] if len(inner) == 1 else None
		if (
			operand is not None and operand.type == "binary_expression" and
			any(child.kind == "U" and child.text in CSHARP_BELOW_TYPE_TEST for child in operand.children)
		):
			# 最も左の被演算子迄の型検査を囲む編集を積み，内側は読み直した木で求める
			while (
				operand.type == "binary_expression" and
				any(child.kind == "U" and child.text in CSHARP_BELOW_TYPE_TEST for child in operand.children)
			):
				operand = next(child for child in operand.children if child.kind == "N" and not is_comment(child.type))
			edits += [(node.start, node.start, "("), (operand.end, operand.end, ")")]
			continue
		pending.extend(node.children)
	# 編集の返戻
	return edits

def repair_comparison_source(lang: str, roots: list[Node]) -> list[Node]:
	"""区切に敏感な構文を，同じ入力の合法な選択表現で独立に読み直す
	ノード数 N・原文長 B・編集数 E と必要時の再解析費用 P に対して O(N+B+E log(E+1)+P)
	引数：
		lang: 対象言語
		roots: 原文を持つ木
	戻値：
		区切を明示して読んだ木
	送出例外：
		RuntimeError: 独立した再解析が失敗した場合
	"""
	# 文法が許す文末の区切をパーサーがエラーと読んだ物は，正しく読んだ区切と同じく木に置かない（整形仕様 5.4 の表の第１行）
	roots = without_optional_terminators(lang, roots)
	# 構文境界の選択表現の解析
	if lang not in ("csharp", "php", "javascript", "typescript", "tsx", "ruby", "kotlin"):
		# 選択表現の読替を持たない言語の返戻
		return roots
	text: str = "".join(root.text for root in roots)
	match lang:
		case "kotlin":
			logical: str = kotlin_statement_source(text)
			# 文の区切を明示した構文木の返戻
			return without_optional_terminators(lang, parse_dump(dump_ast(logical, "kt"), logical)) if logical != text else roots
		case "csharp":
			# 文字列・文字・ブロックコメントの本文を保持し，コード上の行境界だけを適応する
			parts: list[str] = re.findall(
				r'@"(?:[^"]|"")*"|"(?:[^"\\]|\\.)*"|\'(?:[^\'\\]|\\.)*\'|//[^\r\n'
				r'\u0085\u2028\u2029]*|/\*[\s\S]*?\*/|[\u0085\u2028\u2029]|[^"\'/\u0085\u2028\u2029]+|.',
				text
			)
			logical: str = "".join("\n" if part in ("\u0085", "\u2028", "\u2029") else part for part in parts)
			if logical != text:
				roots = parse_dump(dump_ast(logical, "cs"), logical)
			# 型検査より優先順位の低い演算子を定数パターンへ取り込んだ読違は，処理系の読みの通り型検査を囲んで読み直す（C# の言語仕様の演算子の優先順位）
			# 読み直す毎に型検査を１つ以上囲む為，型検査の語の数の回数で終わる
			for _ in range(logical.count("is") + 1):
				if not (edits := csharp_pattern_operand_edits(roots)):
					break
				for start, end, inserted in sorted(edits, reverse=True):
					logical = logical[:start] + inserted + logical[end:]
				roots = parse_dump(dump_ast(logical, "cs"), logical)
			# パーサーの行境界と実際の字句解析の行境界を揃え，型検査の結合を処理系の読みにした木の返戻
			return roots
		case "php":
			if (logical := php_statement_source(roots, text)) != text:
				roots = parse_dump(dump_ast(logical, "php"), logical)
				text = logical
	edits: list[tuple[int, int, str]] = []
	ruby_heads: dict[Node, Node] = {}
	prefix_readonly: set[int] = set()
	if lang in ("typescript", "tsx"):
		# エラーの子にも残る型の範囲から，前置型の強い被演算子だけを囲む
		operands: dict[int, int] = {}
		pending_types: list[Node] = list(reversed(roots))
		while pending_types:
			part: Node = pending_types.pop()
			if part.type in ("array_type", "tuple_type"):
				operands[part.start] = max(part.end, operands.get(part.start, 0))
			pending_types.extend(reversed(part.children))
		leaves: list[Node] = [part for part, _, _ in source_leaves(roots) if not is_comment(part.type)]
		for keyword, readonly, operand in zip(leaves, leaves[1:], leaves[2:]):
			if keyword.type == "keyof" and readonly.type == "readonly" and operand.start in operands:
				prefix_readonly.add(readonly.start)
				edits.extend(((readonly.start, readonly.start, "("), (operands[operand.start], operands[operand.start], ")")))
		# アクセサーの見出の語と名前の間は，改行も文の区切に為らない（整形仕様 5.2）
		pending_members: list[Node] = list(roots)
		while pending_members:
			part: Node = pending_members.pop()
			pending_members.extend(part.children)
			if part.type not in ("interface_body", "object_type"):
				continue
			members: list[Node] = Node.get_named_children(part)
			for keyword, method in zip(members, members[1:]):
				if (
					keyword.type == "property_signature" and keyword.text in ("get", "set") and method.type == "method_signature" and
					not re.sub(r"/\*[\s\S]*?\*/|//[^\r\n]*", " ", text[keyword.end:method.start]).strip()
				):
					edits.append((keyword.end, method.start, " "))
	async_owners: dict[int, bool|None] = {}
	if lang in ("javascript", "typescript", "tsx"):
		frames: list[tuple[Node, bool|None]] = [(root, None) for root in reversed(roots)]
		while frames:
			part, is_async = frames.pop()
			if part.type in (
				"arrow_function",
				"function_declaration",
				"function_expression",
				"generator_function",
				"generator_function_declaration",
				"method_definition"
			):
				is_async: bool|None = any(child.type == "async" for child in part.children)
			async_owners[id(part)] = is_async
			if part.type == "await_expression" and is_async is False and len(part.children) > 1:
				keyword, value = part.children[0], part.children[-1]
				if re.search(r"[\r\n\u2028\u2029]", text[keyword.end:value.start]):
					# 通常関数の識別子 `await` は，次行の呼出を待機する演算子でない
					edits.append((keyword.end, keyword.end, ";"))
			frames.extend((child, is_async) for child in reversed(part.children))
		# 値式の末尾も含め，待機演算子の直後の改行を独立した葉の並びから確認する
		leaves: list[Node] = [part for part, _, _ in source_leaves(roots) if not is_comment(part.type)]
		for keyword, following in zip(leaves, leaves[1:]):
			if keyword.type != "identifier" or keyword.text != "await" or async_owners.get(id(keyword)) is not True:
				continue
			gap: str = text[keyword.end:following.start]
			if (
				following.type not in (";", ")", "]", "}") and re.search(r"[\r\n\u2028\u2029]", gap) and
				not re.sub(r"/\*[\s\S]*?\*/|//[^\r\n]*", " ", gap).strip()
			):
				edits.append((keyword.end, following.start, " "))
	# PHP の閉タグ毎の，其の前の同じ原文の最後のコードの字（コメントを読み飛ばす，整形仕様 8.1.1，無ければ空）
	end_tag_previous: dict[int, str] = {}
	if lang == "php":
		last_code: str = ""
		for part, _, _ in source_leaves(roots):
			if part.type == "php_end_tag":
				end_tag_previous[part.start] = last_code
			if not is_comment(part.type) and part.text.strip():
				last_code = part.text.rstrip()[-1]
	pending: list[tuple[Node, int, int]] = [(root, 0, 0) for root in reversed(roots)]
	while pending:
		node: Node
		constructor_end: int
		continuation_end: int
		node, constructor_end, continuation_end = pending.pop()
		receiver: Node|None = None
		receiver_end: int = 0
		if lang == "ruby":
			if (
				node.type in ("binary", "call", "conditional", "element_reference", "range") and node.children and
				(node.type != "binary" or not any(child.type in ("and", "or") for child in node.children))
			):
				# 受手から続く演算だけを引き継ぎ，語の論理演算と明示したグループで区切る
				receiver = node.children[0]
				receiver_end = constructor_end or continuation_end or node.end
			if (
				node.type == "unary" and constructor_end > node.end and
				len(parts := [child for child in node.children if not is_comment(child.type)]) == 2
			):
				keyword, operand = parts
				if keyword.type in ("defined?", "not") and keyword.end < operand.start and is_paren_wrapper(operand.type):
					# 離れた括弧は呼出の区切でなく，後続も取る語の被演算子へ含まれる
					edits.extend(((keyword.end, keyword.end, " ("), (constructor_end, constructor_end, ")")))
		if lang == "php" and node.type == "php_end_tag" and end_tag_previous.get(node.start, ";") not in ";{}:":
			# 閉タグが暗黙に終える文（閉タグの前の最後のコードが文を終えない物）を，パーサーにも明示する
			# 終えた文と閉タグの間のコメントは前のコードに数えず，終えた文の後に空文を作らない（整形仕様 8.1.1）
			edits.append((node.start, node.start, ";"))
		if lang in ("javascript", "typescript", "tsx"):
			if (
				node.type in ("return_statement", "yield_expression") and
				len(parts := [child for child in node.children if not is_comment(child.type)]) > 1 and parts[0].type in ("return", "yield")
			):
				keyword, value = parts[0], parts[1]
				if value.type != ";" and re.search(r"[\r\n\u2028\u2029]", text[keyword.end:value.start]):
					# 制限付の予約語の後の改行は，後続の式を同じ値へ取り込まない
					edits.append((keyword.end, keyword.end, ";"))
			if node.type == "method_definition":
				parts = [child for child in node.children if not is_comment(child.type)]
				for keyword, following in zip(parts, parts[1:]):
					if keyword.type == "async" and re.search(r"[\r\n\u2028\u2029]", text[keyword.end:following.start]):
						# `async` メソッドの見出は改行を挟めず，先行するフィールドに為る
						edits.append((keyword.end, keyword.end, ";"))
			if node.type in ("call_expression", "member_expression", "non_null_expression", "subscript_expression") and node.children:
				# 通常の呼出で終端を区切り，タグとメンバー・添字は同じ受手へ含める
				arguments: Node|None = (
					next((child for child in node.children if child.type == "arguments"), None) if node.type == "call_expression" else None
				)
				if not any(child.type in ("?.", "optional_chain") for child in node.children):
					receiver = node.children[0]
					receiver_end = arguments.start if arguments is not None else constructor_end or node.end
			elif (
				node.type == "new_expression" and constructor_end and not any(child.type == "arguments" for child in node.children) and
				(constructor := next((child for child in node.children if child.field == "constructor"), None)) is not None
			):
				# 連続する引数無の `new` も同じ終端へ結び，全ての囲みを同じ木から集める
				edits.extend(((constructor.start, constructor.start, "("), (constructor_end, constructor_end, ")")))
				if constructor.type == "new_expression":
					receiver, receiver_end = constructor, constructor_end
			if node.type in ("call_expression", "subscript_expression") and node.children and node.children[0].type == "arrow_function":
				body: Node|None = next((child for child in node.children[0].children if child.type == "statement_block"), None)
				following: Node|None = next((child for child in node.children[1:] if not is_comment(child.type)), None)
				if body is not None and following is not None and re.search(r"[\r\n\u2028\u2029]", text[body.end:following.start]):
					# 波括弧のアロー本体の直後は，括弧で囲まない限り呼出・添字の受手でない
					edits.append((body.end, body.end, ";"))
			if node.type == "class_body":
				members: list[Node] = [child for child in node.children if child.kind == "N" and not is_comment(child.type)]
				for member, following in zip(members, members[1:]):
					if (
						member.type == "field_definition" and member.text == "static" and following.type in ("field_definition", "method_definition")
					):
						gap: str = text[member.end:following.start]
						if not re.sub(r"/\*[\s\S]*?\*/|//[^\r\n]*", " ", gap).strip():
							edits.append((member.end, following.start, " "))
			if len(
				(updates := [child for child in node.children if not is_comment(child.type)] if node.type == "update_expression" else [])
			) == 2:
				operand, operator = updates
				if operator.type in ("++", "--") and re.search(r"[\r\n\u2028\u2029]", text[operand.end:operator.start]):
					# 後置の増減演算子の前に改行は置けず，次の前置式の開始に為る
					edits.append((operand.end, operand.end, ";"))
			statements: list[Node] = [child for child in node.children if child.kind == "N" and not is_comment(child.type)]
			for first, following in zip(statements, statements[1:]):
				first_children: list[Node] = [child for child in first.children if not is_comment(child.type)]
				if first.type != "expression_statement" or len(first_children) != 1:
					continue
				keyword: Node = first_children[0]
				gap: str = text[keyword.end:following.start]
				if keyword.type != "identifier" or re.sub(r"/\*[\s\S]*?\*/|//[^\r\n]*", " ", gap).strip():
					continue
				value: Node|None = following.children[0] if following.type == "expression_statement" and following.children else None
				while value is not None and value.type == "sequence_expression" and value.children:
					value = value.children[0]
				is_declaration: bool = keyword.text == "let" and (
					value is not None and value.type == "assignment_expression" and bool(value.children) and
					value.children[0].type == "identifier" or
					following.type == "statement_block" and re.match(r"\s*=", text[following.end:]) is not None
				)
				is_export: bool = (
					keyword.text == "export" and
					following.type in ("class_declaration", "function_declaration", "lexical_declaration", "statement_block")
				)
				if is_declaration or is_export:
					# 宣言の予約語と次の構文の間は，自動セミコロンの境界でない
					edits.append((keyword.end, following.start, " "))
		if lang in ("typescript", "tsx"):
			for child in node.children:
				if is_comment(child.type):
					continue
				if child.type == "readonly_type" and not has_error([child]):
					operand: Node|None = next((part for part in child.children if part.kind == "N" and not is_comment(part.type)), None)
					while operand is not None and operand.type in ("conditional_type", "intersection_type", "union_type"):
						operand = next((part for part in operand.children if part.kind == "N" and not is_comment(part.type)), None)
					if operand is not None and child.start not in prefix_readonly and operand.end < child.end:
						# 前置型の被演算子へ弱い演算子を吸わせず，明示した括弧と別のエラーを保持する
						edits.extend(((child.start, child.start, "("), (operand.end, operand.end, ")")))
		if lang in ("typescript", "tsx") and node.type == "public_field_definition" and node.children:
			first: Node = node.children[0]
			following: Node|None = next((child for child in node.children[1:] if not is_comment(child.type)), None)
			if first.type == "accessor" and following is not None and re.search(r"[\r\n\u2028\u2029]", text[first.end:following.start]):
				# 改行で終わるメンバー名を自動アクセサーの修飾子に読まない
				edits.append((first.start, first.end, "\"accessor\";"))
		if lang == "ruby" and node.type in ("binary", "element_reference", "range"):
			head: Node = node
			path: list[Node] = []
			while head not in ruby_heads and head.type in ("binary", "element_reference", "range") and head.children:
				path.append(head)
				head = head.children[0]
			head = ruby_heads.get(head, head)
			for part in path:
				ruby_heads[part] = head
			if head.type == "return" and head.children and head.children[0].type == "return":
				# 返戻の予約語は式の演算対象でなく，残る式全体を値として取る
				edits.extend(((head.children[0].end, head.children[0].end, " ("), (node.end, node.end, ")")))
				continue
		if lang == "ruby" and node.type in ("method", "singleton_method"):
			if (
				(array := re.fullmatch(r"def[ \t]+[A-Za-z_]\w*[!?]?[ \t]*=[ \t]*([A-Za-z_]\w*[!?]?)([ \t]+)(\[[\s\S]*\])", node.text)) is not
				None
			):
				edits.append((node.start + array.start(2), node.start + array.end(2), "("))
				edits.append((node.end, node.end, ")"))
			# 仮引数や代入の無い式本体に限り，呼出のヒアドキュメントを明示する
			if (
				match := re.fullmatch(r"def[ \t]+[A-Za-z_]\w*[!?]?[ \t]*=[ \t]*([A-Za-z_]\w*[!?]?)([ \t]+)(<<[-~]?[A-Za-z_]\w*)", node.text)
			) is not None and re.search(r"(?m)^[ \t]*" + re.escape(re.sub(r"^<<[-~]?", "", match.group(3))) + r"\r?$", text[node.end:]):
				edits.append((node.start + match.start(2), node.start + match.end(2), "("))
				edits.append((node.end, node.end, ")"))
		if (
			lang == "ruby" and node.type == "range" and node.children and node.children[-1].type in ("..", "...") and
			(gap_match := re.match(r"(?:[ \t\r\n]|\#[^\r\n]*(?:\r?\n|$))*", text[node.end:])) is not None and "\n" in gap_match[0] and
			(following_text := text[node.end + gap_match.end():]) and following_text[0] not in ";)}]"
		):
			# 範囲演算子の直後の改行は，終端の式へ継続する
			edits.append((node.end, node.end + gap_match.end(), " "))
		following: Node|None = None
		for child in reversed(node.children):
			continuation_end = 0
			if (
				lang == "ruby" and child.type == "range" and child.children and child.children[-1].type in ("..", "...") and
				following is not None and following.kind == "N"
			):
				gap: str = text[child.end:following.start]
				if "\n" in gap and re.fullmatch(r"(?:[ \t\r\n]|\#[^\r\n]*(?:\r?\n|$))*", gap):
					# 改行後へ続く範囲の終端を，語の被演算子へ同じ走査で引き継ぐ
					continuation_end = following.end
			pending.append((child, receiver_end if child is receiver else 0, continuation_end))
			if not is_comment(child.type):
				following = child
	if not edits:
		# 原文の解析結果の返戻
		return roots
	pieces: list[str] = []
	pos: int = 0
	for begin, end, replacement in sorted(edits):
		pieces.extend((text[pos:begin], replacement))
		pos = end
	pieces.append(text[pos:])
	logical: str = "".join(pieces)
	# フォーマッターを経由しない独立した読取の返戻
	return parse_dump(dump_ast(logical, LANGS[lang][1]), logical)

def quiet_python(read: Callable[[str], Any], text: str) -> Any:
	"""入力の Python の原文を標準パーサーで読み，原文の不正なエスケープ等に標準パーサーが出す `SyntaxWarning` を照合器の出力へ出さない
	計算量は読む関数の費用に等しい
	引数：
		read: 原文を読む関数 (`ast.parse`, `ast.literal_eval`)
		text: 入力の Python の原文
	戻値：
		読んだ結果
	送出例外：
		SyntaxError: 原文が Python として読めない場合
		ValueError: 原文が読む関数の受け付けない形の場合
	"""
	result: Any
	with warnings.catch_warnings():
		warnings.simplefilter("ignore", SyntaxWarning)
		result = read(text)
	# 警告を出さずに読んだ結果の返戻
	return result

def word_chars(*texts: str) -> Counter[str]:
	"""本文の語の字（記号・空白・句読点を除く字）の多重集合を求める
	本文の文字数の総和 B に対して O(B)
	引数：
		texts: 本文
	戻値：
		語の字毎の数
	"""
	# 語の字の多重集合の返戻
	return Counter(char for text in texts for char in re.findall(r"\w", text))

def cpp_directive_observation(
	roots: list[Node],
	can_splice_after_spaces: bool
) -> tuple[tuple[tuple[str, str], ...], tuple[str, ...], tuple[str, ...], list[tuple[Counter[str], Counter[str]]]]:
	"""翻訳段階の指示の境界・本文と，指示内のコメントの説明と本文の字を独立に観測する
	ソース長 N に対して O(N)
	引数：
		roots: 翻訳前の木
		can_splice_after_spaces: バックスラッシュと改行の間の水平空白を行継続に含めるか（C++23 の翻訳段階２）
	戻値：
		空の指示以外のトークン列，全コメントの説明，指示内のコメントの説明，空でない指示毎の物理行で前にコードの在る其の中のコメントの本文の字と其の中の全てのコメントの本文の字（原文順）
	"""
	# 前処理の境界と説明の観測
	lang: str = "cpp" if can_splice_after_spaces else "c"
	replacements: list[tuple[int, int, str]] = []
	pending: list[tuple[Node, Ancestors, bool]] = [(root, Ancestors(), False) for root in roots]
	while pending:
		node, ancestors, is_condition = pending.pop()
		if is_condition and (unit := truth_literal_value(node, lang)) and is_truth_literal_context(node, lang, ancestors):
			replacements.append((node.start, node.end, "true" if unit == "1" else "false"))
		child_ancestors: Ancestors = Ancestors(ancestors, node)
		pending.extend(
			(
				child,
				child_ancestors,
				is_condition or node.type in ("preproc_if", "preproc_elif") and child.field == "condition"
			) for child in reversed(node.children)
		)
	observed: list[Node] = roots
	if replacements:
		original: str = "".join(root.text for root in roots)
		pieces: list[str] = []
		start: int = 0
		for begin, end, literal in sorted(replacements):
			pieces.extend((original[start:begin], literal))
			start = end
		pieces.append(original[start:])
		observed = [Node("".join(pieces), "N", "translation_unit")]
	result: list[tuple[str, str]] = []
	line: list[tuple[str, str]] = []
	is_directive: bool = False
	for item in cpp_token_signature(observed, can_splice_after_spaces=can_splice_after_spaces):
		if item[0] == "directive_start":
			is_directive = True
			line = []
		elif item[0] == "directive_end":
			if len(line) > 2 and line[1] in (("identifier", "elif"), ("identifier", "if")):
				# 条件式の括弧の要否は，条件の構文木の照合で確かめる
				line = [part for part in line if part not in (("punct", "("), ("punct", ")"))]
			if len(line) > 1:
				result.extend(line)
				result.append(item)
			is_directive = False
		elif is_directive:
			line.append(item)
	comments: list[str] = []
	directive_comments: list[str] = []
	directive_chars: list[tuple[Counter[str], Counter[str]]] = []
	current: Counter[str] = Counter()
	trailing: Counter[str] = Counter()
	words: int = 0
	# 最後のコードのトークンの最後の字の原文の位置（同じ物理行の前のコードの有無は，コメントを読み飛ばして此れで判定する，整形仕様 8.1.1）
	last_code: int = -1
	is_directive = False
	is_line_start: bool = True
	text: str = "".join(root.text for root in roots)
	source: CppSource = cpp_source(text, can_splice_after_spaces)
	for token in [*cpp_phase_tokens(source.text), None]:
		if token is None or token.kind == "space" and ("\n" in token.text or "\r" in token.text):
			if is_directive and words > 1:
				directive_chars.append((trailing, current))
			current, trailing, words = Counter(), Counter(), 0
			is_directive = False
			is_line_start = True
		elif token.kind == "comment":
			# 指示の中の囲みのコメントは物理行の構造で読み，行継続の記法を本文に含めない（行コメントは行継続で１行に繋がる）
			raw: str = (
				re.sub(r"[ \t]*(?:\\|\?\?/)[ \t]*(?:\r\n?|\n)", "\n", text[source.offsets[token.start]:source.offsets[token.end]]) if
				is_directive and token.text.startswith("/*") else
				token.text
			)
			parts: tuple[str, ...] = doc_description(doc_body("cpp", raw), is_document=is_doc_notation("cpp", raw))
			comments.extend(parts)
			if is_directive:
				directive_comments.extend(parts)
			chars: Counter[str] = word_chars(token.text)
			current.update(chars)
			# 物理行で前にコードの在るコメント（行継続の後の行の始まりの物と，前にコメントだけが在る物を除く）
			if last_code > text.rfind("\n", 0, source.offsets[token.start]):
				trailing.update(chars)
		elif token.kind != "space":
			if is_line_start and cpp_token_role(token.text) == "#":
				is_directive = True
			is_line_start = False
			words += 1
			last_code = source.offsets[token.end - 1]
	# 空の指示の配置差でも説明の脱落を許さない観測の返戻
	return tuple(result), tuple(comments), tuple(directive_comments), directive_chars

def python_structure(roots: list[Node]) -> str|None:
	"""Python の実際の優先順位・文字列・型位置を標準パーサーで独立に照合する
	ソース長 N に対して O(N)
	引数：
		roots: 入力又は候補の原文を持つ根
	戻値：
		位置情報を含まない構造
		標準パーサーが受理しない場合は `None`
	"""
	# Python の独立した構造の解析
	try:
		parsed: ast.AST = quiet_python(ast.parse, "".join(root.text for root in roots))
	except (SyntaxError, ValueError):
		# 未対応の構文を比較成功へ読み替えない結果の返戻
		return None
	parents: dict[ast.AST, ast.AST] = { child: parent for parent in ast.walk(parsed) for child in ast.iter_child_nodes(parent) }
	for node in ast.walk(parsed):
		if isinstance(node, ast.Constant) and type(node.value) in (int, bool) and node.value in (0, 1):
			value: ast.AST = node
			while (parent := parents.get(value)) is not None:
				if isinstance(parent, ast.BoolOp) or isinstance(parent, ast.IfExp) and value is not parent.test:
					value = parent
					continue
				if (
					isinstance(parent, (ast.Assert, ast.If, ast.IfExp, ast.While)) and value is parent.test or
					isinstance(parent, ast.UnaryOp) and isinstance(parent.op, ast.Not) or
					isinstance(parent, ast.comprehension) and value in parent.ifs
				):
					leaves: list[ast.AST] = [value]
					selected: list[ast.AST] = []
					while leaves:
						leaf: ast.AST = leaves.pop()
						if isinstance(leaf, ast.BoolOp):
							leaves.extend(leaf.values)
						elif isinstance(leaf, ast.IfExp):
							leaves.extend((leaf.body, leaf.orelse))
						else:
							selected.append(leaf)
					if all(isinstance(leaf, ast.Constant) and type(leaf.value) in (int, bool) and leaf.value in (0, 1) for leaf in selected):
						node.value = bool(node.value)
				break
		if isinstance(node, ast.Delete):
			targets: list[ast.expr] = []
			pending_targets: list[ast.expr] = list(reversed(node.targets))
			while pending_targets:
				if isinstance(target := pending_targets.pop(), ast.Tuple):
					pending_targets.extend(reversed(target.elts))
				else:
					targets.append(target)
			node.targets: list[ast.expr] = targets
	for function in ast.walk(parsed):
		if (
			not isinstance(function, (ast.FunctionDef, ast.AsyncFunctionDef)) or len(function.body) < 2 or
			not isinstance(function.body[-1], ast.Return) or function.body[-1].value is not None
		):
			continue
		body: list[ast.stmt] = function.body[:-1]
		if all(
			isinstance(node, ast.Pass) or isinstance(node, ast.Expr) and isinstance(node.value, ast.Constant) and
			(node.value.value is Ellipsis or not position and isinstance(node.value.value, str)) for position, node in enumerate(body)
		):
			continue
		pending: list[ast.AST] = list(body)
		has_value: bool = False
		is_generator: bool = False
		while pending:
			node: ast.AST = pending.pop()
			if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef, ast.Lambda, ast.ClassDef)):
				continue
			is_generator |= isinstance(node, (ast.Yield, ast.YieldFrom))
			has_value |= isinstance(node, ast.Return) and node.value is not None
			pending.extend(ast.iter_child_nodes(node))
		# 明示した `None` の戻値型は値付の返戻の有無に依らず値を返さない区分で，アノテーションの無い関数は値付の返戻の不在で其の区分と読む
		is_void: bool = (
			function.returns is None and not has_value or isinstance(function.returns, ast.Constant) and function.returns.value is None
		)
		if is_void and not is_generator or isinstance(body[-1], (ast.Return, ast.Raise)):
			function.body: list[ast.stmt] = body
	# 値・演算・文の順序を含む構造の返戻
	return ast.dump(parsed, include_attributes=False)

def python_error_units(roots: list[Node]) -> list[Node]:
	"""最上位を覆う回復エラーから，行境界で読み直せる文と保護本文を独立に求める
	ノード数 N・本文長 B と互いに重ならない文の解析費用 P に対して O(N+B+P)
	引数：
		roots: 入力又は候補の独立した構文木
	戻値：
		確認した文と，其の間の解析不能領域を持つ木
	"""
	# 根を包む回復エラーだけを開き，式や本体の内部のエラーは開かない
	if len(roots) != 1 or roots[0].type != "module" or not any(child.type == "ERROR" for child in roots[0].children):
		# 最上位の文境界を失って居ない木の返戻
		return roots
	children: list[Node] = []
	pending: list[Node] = list(reversed(roots[0].children))
	while pending:
		child: Node = pending.pop()
		if child.type == "ERROR":
			pending.extend(reversed(child.children))
		else:
			children.append(child)
	text: str = roots[0].text
	units: list[Node] = []
	line_starts: set[int] = { match.end() for match in re.finditer(r"(?m)^\f*", text) }
	last_end: int = 0
	for child in children:
		if child.kind != "N" or is_comment(child.type):
			continue
		prior_end: int = last_end
		last_end = child.end
		if has_error([child]):
			continue
		if child.start not in line_starts:
			if not units or units[-1].end != prior_end:
				continue
			separator: str = text[units[-1].end:child.start]
			if ";" not in separator or separator.strip(" \t;"):
				continue
		tail: int = child.end
		while tail < len(text) and text[tail] in " \t\r\f":
			tail += 1
		if tail < len(text) and text[tail] not in "\n#;":
			continue
		# 回復木の種別だけを根拠にせず，先頭から完全な文として受理出来る事を確認する
		try:
			parsed: ast.Module = quiet_python(ast.parse, child.text)
		except (SyntaxError, ValueError):
			continue
		if parsed.body:
			units.append(child)
	if not units:
		# 確定した外側の文が無い木の返戻
		return roots
	module: Node = Node(text, "N", "module")
	previous: int = 0
	for unit in [*units, None]:
		end: int = unit.start if unit is not None else len(text)
		# 通常コメントだけの間隙は保護せず，解析不能な文の内部のコメントは本文に残す
		prefix: re.Match[str]|None = re.match(r"(?:[ \t\r\n]|#[^\r\n]*)*", text[previous:end])
		start: int = previous + (prefix.end() if prefix else 0)
		if start < end:
			if (begin := text.rfind("\n", previous, start) + 1) >= previous and not text[begin:start].strip(" \t"):
				start = begin
			last: int = end
			while last > start and text[last - 1] in " \t\r\n":
				last -= 1
			while last < end and text[last] in " \t":
				last += 1
			module.children.append(Node(text[start:last], "N", "ERROR"))
		if unit is not None:
			module.children.append(unit)
			previous = unit.end
	# 製品の範囲表を使わず確認した独立単位の返戻
	return [module]

def preorder_types(roots: list[Node]) -> tuple[tuple[str, int], ...]:
	"""木の形を，コメントを除くノードの種別と子の数の先行順の列で表す
	ノード数 N に対して O(N)
	引数：
		roots: 対象の木
	戻値：
		種別と子の数の先行順の列
	"""
	# 先行順の走査
	found: list[tuple[str, int]] = []
	pending: list[Node] = list(reversed(roots))
	while pending:
		node: Node = pending.pop()
		children: list[Node] = [child for child in node.children if not is_comment(child.type)]
		found.append((node.type, len(children)))
		pending.extend(reversed(children))
	# 形の列の返戻
	return tuple(found)

def independent_unit_tree(
	text: str,
	units: list[Node],
	root_type: str,
	has_directive_lines: bool = False,
	can_splice_after_spaces: bool = False
) -> list[Node]:
	"""確認した最上位の構文単位の間を，通常コメントを除いた解析不能領域として保護する木を組み立てる
	単位数 U・本文長 B に対して O(U+B)
	引数：
		text: 回復エラーの根の本文
		units: 原文順に並ぶ，単独で読み直せた構文単位
		root_type: 組み立てる根のノード型
		has_directive_lines: 前処理の指示を物理行の単位とする文法か（指示の行だけから成る間隙は，行毎の指示を確定出来る単位とする）
		can_splice_after_spaces: バックスラッシュと改行の間の水平空白を行継続に含めるか（C++23 の翻訳段階２）
	戻値：
		確認した単位と，其の間の解析不能領域を子に持つ根だけの並び
	"""
	# 単位と保護本文の組立
	unit: Node = Node(text, "N", root_type)
	previous: int = 0
	for item in [*units, None]:
		end: int = item.start if item is not None else len(text)
		# 通常コメントだけの間隙は保護せず，解析不能な断片の後のコメントは本文に残す
		# 次の単位の前の独立コメントは，後続の構文を説明するコメントとして其の単位に所属する為に保護本文へ含めない（整形仕様 5.4，8.1）
		prefix: re.Match[str]|None = re.match(r"(?:[ \t\r\n\f\v]|//[^\n]*|/\*[\s\S]*?\*/)*", text[previous:end])
		if (start := previous + (prefix.end() if prefix else 0)) < end:
			last: int = end
			if item is not None:
				last = start + max(
					(token.end for token in cpp_tokens(text[start:end], can_splice_after_spaces) if token.kind not in ("comment", "space")),
					default=end - start
				)
			while last > start and text[last - 1] in " \t\r\n\f\v":
				last -= 1
			# 行へ分ける前にコメントを空白へ伏せ，複数行のコメントは其の開始の行に含める（コメントの中の改行で行を分けない）
			masked: str = (
				re.sub(r"/\*[\s\S]*?\*/|//[^\n]*", lambda comment: re.sub(r"[\s\S]", " ", comment[0]), text[start:last]) if
				has_directive_lines else
				""
			)
			lines: list[tuple[int, int]] = []
			line_start: int = 0
			for line_end in re.finditer(r"(?<!\\)\r?\n", masked):
				lines.append((line_start, line_end.start()))
				line_start = line_end.end()
			if has_directive_lines:
				lines.append((line_start, len(masked)))
			if lines and all(re.fullmatch(r"[ \t\f\v]*(?:#[\s\S]*)?", masked[begin:finish]) for begin, finish in lines):
				# 指示の行だけから成る間隙は，１論理行の指示を其々確定出来る単位とし，間の空行を保護本文に含めない（整形仕様 5.2，5.4）
				# 単位の外の通常コメントは整形仕様 8.3 で正規化され，通常コメントの種別毎の記法で出力される為，本文は記法・空白に依らずに照合する（コメントだけの行も同じ）
				# 通常コメントとドキュメントの種別は記法の変換で変わらない為（整形仕様 8.5.2），種別は本文と共に照合する
				for begin, finish in lines:
					line: str = "".join(
						"\0" + ("doc" if is_doc_notation("cpp", token.text) else "") + "\1" +
						"\n".join(doc_description(doc_body("cpp", token.text), is_document=is_doc_notation("cpp", token.text))) + "\0" if
						token.kind == "comment" else
						token.text for token in cpp_tokens(text[start + begin:start + finish], can_splice_after_spaces)
					)
					if line := re.sub(r"[ \t\f\v]*(\0[^\0]*\0)[ \t\f\v]*", r" \1 ", line).strip(" \t\f\v"):
						unit.children.append(Node(line, "N", "ERROR"))
			else:
				unit.children.append(Node(text[start:last], "N", "ERROR"))
		if item is not None:
			unit.children.append(item)
			previous = item.end
	# 製品の範囲表を使わず確認した独立単位の返戻
	return [unit]

def c_error_units(lang: str, roots: list[Node]) -> list[Node]:
	"""最上位を覆う回復エラーから，行境界で読み直せる最上位の構文単位と其の間の保護本文を独立に求める
	最上位の並びでも確定出来ないエラーは，前後の確定出来る最上位の構文単位の間を保護領域とする（整形仕様 5.4）
	ノード数 N・本文長 B と互いに重ならない単位の解析費用 P に対して O(N+B+P)
	引数：
		lang: C 系の言語
		roots: 入力又は候補の独立した構文木
	戻値：
		確認した構文単位と，其の間の解析不能領域を持つ木
	"""
	# 根自身又は根の直下の回復エラーからの，独立した最上位の単位の抽出
	if (
		len(roots) != 1 or roots[0].type != "ERROR" and
		(roots[0].type != "translation_unit" or not any(child.type == "ERROR" for child in roots[0].children))
	):
		# 最上位の並びを失って居ない木の返戻
		return roots
	# 回復エラーの外の最上位の子は其の儘の単位とし，回復エラーの中の子だけを候補として確かめる
	children: list[tuple[Node, bool]] = []
	pending: list[tuple[Node, bool]] = [(child, roots[0].type == "ERROR") for child in reversed(roots[0].children)]
	while pending:
		child, is_inner = pending.pop()
		if child.type == "ERROR":
			pending.extend((part, True) for part in reversed(child.children))
		else:
			children.append((child, is_inner))
	text: str = roots[0].text
	# 原文の波括弧の位置（対を取って，回復で本体の中と読まれた構文が原文の対の外に在るかを決める）
	braces: list[Node] = []
	leaves: list[Node] = [roots[0]]
	while leaves:
		if (leaf := leaves.pop()).children:
			leaves.extend(reversed(leaf.children))
		elif leaf.kind == "U" and leaf.text in ("{", "}"):
			braces.append(leaf)
	brace_idx: int = 0
	depth: int = 0
	units: list[Node] = []
	for idx, (child, is_inner) in enumerate(children):
		while brace_idx < len(braces) and braces[brace_idx].start < child.start:
			depth = depth + 1 if braces[brace_idx].text == "{" else max(depth - 1, 0)
			brace_idx += 1
		if not is_inner:
			units.append(child)
			continue
		# 回復で本体の中と読まれた構文（フィールドの宣言等）は，原文の波括弧の対の外に在り，エラーを持たない時だけ単独の種別の単位とする（整形仕様 5.4）
		readings: tuple[str, ...] = C_ERROR_UNIT_READINGS.get(child.type, (child.type,))
		is_reread: bool = child.type in C_ERROR_UNIT_READINGS
		# 単位の行内の位置は境界の確定の条件でない為，前の単位と重ならない最上位の構文単位を候補とする
		if (
			child.kind != "N" or not is_reread and child.type not in C_ERROR_UNITS and child.type not in CPP_ERROR_UNITS or
			units and child.start < units[-1].end or (child.type in CPP_ERROR_UNITS or is_reread) and has_error([child]) or
			is_reread and depth
		):
			continue
		# 単位と同じ行で続く根の直下の終端の `;`（型指定子だけの宣言の終端等）は，製品と同じく其の単位を終える
		terminator: Node|None = children[idx + 1][0] if idx + 1 < len(children) else None
		if (
			terminator is None or terminator.kind == "N" or terminator.text != ";" or text[child.end:terminator.start].strip(" \t") or
			terminator.end == terminator.start
		):
			terminator = None
		# 回復木の種別だけを根拠にせず，単独で同じ種別の構文単位として読める事を確認する
		for ending in [terminator, None] if terminator is not None else [None]:
			source: str = text[child.start:(ending or child).end]
			parsed: list[Node] = parse_dump(dump_ast(source, grammar_ext(lang)), source)
			if len(parsed) != 1 or len(named := Node.get_named_children(parsed[0])) != 1 or named[0].type not in readings:
				continue
			if has_error([child]):
				# 内側にエラーを持つ単位は，単独で読んだ木が同じ形の場合だけ，其のエラーを最小の保護領域とする
				if preorder_types([child]) != preorder_types(Node.get_named_children(parsed[0])):
					continue
			elif has_error(parsed):
				continue
			units.append(child)
			if ending is not None:
				units.append(ending)
			break
	# 確定した最上位の構文単位と其の間の保護本文の返戻
	return independent_unit_tree(text, units, "translation_unit", True, lang in ("cpp", "h")) if units else roots

def statement_error_units(lang: str, roots: list[Node]) -> list[Node]:
	"""最上位を覆う回復エラーから，単独で読み直せる最上位の構文単位と其の間の保護本文を独立に求める
	製品と同じく，根のエラーの直下でエラーを含まない名前付の子を単位の候補とし，最初の開きの波括弧より後はネストの深さを確定出来ない為に候補としない（整形仕様 5.4）
	根の最初の子が単独で読める開きの記法（地の文からコードへ入る記法等）なら，候補は其の後に続けて読み直す
	ノード数 N・本文長 B と互いに重ならない単位の解析費用 P に対して O(N+B+P)
	引数：
		lang: 対象言語
		roots: 入力又は候補の独立した構文木
	戻値：
		確認した構文単位と，其の間の解析不能領域を持つ木
	"""
	# 根自身が回復エラーの木だけを開き，最上位の並びが残る木は通常のエラーの保護に任せる
	if len(roots) != 1 or roots[0].type != "ERROR" or not roots[0].children:
		# 最上位の並びを失って居ない木の返戻
		return roots
	text: str = roots[0].text
	ext: str = LANGS[lang][1] if lang in LANGS else grammar_ext(lang)
	# 単独で１つの名前付の子として読める最初の子（コードへ入る開きの記法）を，候補を読み直す前置きとする
	lead: Node|None = roots[0].children[0]
	if lead.kind != "N" or is_comment(lead.type) or has_error([lead]):
		lead = None
	else:
		parsed_lead: list[Node] = parse_dump(dump_ast(lead.text, ext), lead.text)
		if (
			len(parsed_lead) != 1 or has_error(parsed_lead) or
			[part.type for part in Node.get_named_children(parsed_lead[0])] != [lead.type]
		):
			lead = None
	units: list[Node] = []
	for child in roots[0].children:
		# 最初の開きの波括弧より後はネストの深さを確定出来ない為，其処迄の直下の子だけを候補とする
		if child.kind != "N" and child.text == "{":
			break
		if child is lead or child.kind != "N" or child.type == "ERROR" or is_comment(child.type) or has_error([child]):
			continue
		# 回復木の種別だけを根拠にせず，前置きに続けて単独で同じ種別の構文単位としてエラー無く読める事を確認する
		source: str = lead.text + "\n" + child.text if lead is not None else child.text
		expected: list[str] = [lead.type, child.type] if lead is not None else [child.type]
		parsed: list[Node] = parse_dump(dump_ast(source, ext), source)
		if len(parsed) != 1 or has_error(parsed) or [part.type for part in Node.get_named_children(parsed[0])] != expected:
			continue
		units.append(child)
	# 確定した最上位の構文単位と其の間の保護本文の返戻
	return independent_unit_tree(text, units, "independent_units") if units else roots

def import_error_units(lang: str, roots: list[Node]) -> list[Node]:
	"""最上位を覆う回復エラーから，単独で読み直せるインポートと其の間の保護本文を独立に求める
	最上位の並びでも確定出来ないエラーは，前後の確定出来る最上位の構文単位の間を保護領域とする（整形仕様 5.4）
	ノード数 N・本文長 B と互いに重ならない単位の解析費用 P に対して O(N+B+P)
	引数：
		lang: インポートの単位の表に在る言語
		roots: 入力又は候補の独立した構文木
	戻値：
		確認したインポートと，其の間の解析不能領域を持つ木
	"""
	# 根自身が回復エラーの木だけを開き，最上位の並びが残る木は通常のエラーの保護に任せる
	if len(roots) != 1 or roots[0].type != "ERROR":
		# 最上位の並びを失って居ない木の返戻
		return roots
	text: str = roots[0].text
	units: list[Node] = []
	for child in roots[0].children:
		# 最初の開きの波括弧より後はネストの深さを確定出来ない為，其処迄の直下の子だけを候補とする
		if child.kind != "N" and child.text == "{":
			break
		if child.type != IMPORT_ERROR_UNITS[lang] or has_error([child]):
			continue
		# 回復木の種別だけを根拠にせず，単独で同じ種別の構文単位としてエラー無く読める事を確認する
		parsed: list[Node] = parse_dump(dump_ast(child.text, LANGS[lang][1]), child.text)
		if len(parsed) != 1 or has_error(parsed) or [part.type for part in Node.get_named_children(parsed[0])] != [child.type]:
			continue
		units.append(child)
	# 確定した最上位の構文単位と其の間の保護本文の返戻
	return independent_unit_tree(text, units, "independent_units") if units else roots

def boundary_token_text(lang: str, node: Node) -> str:
	"""保護領域に接するトークンを，前処理トークンの並びとして読む
	C 系の指示の名前の前の空白 (`#  endif`) と，置換本文の中の空白の量・行継続は，トークンの区切を変えない（トークン間空白仕様 3.4）
	本文長 B に対して O(B)
	引数：
		lang: 対象言語
		node: 保護領域の前又は後の末端
	戻値：
		C 系はコメントと空白を除いた前処理トークンを空白１個で繋いだ本文，其の他の言語は本文の儘
	"""
	# 前処理トークンの並びへの正規化
	if lang not in ("c", "cpp", "h") or node.type == "protected_error":
		# 本文の儘比べる末端の返戻
		return node.text
	# 区切の空白を１個へ揃えたトークンの並びの返戻
	return " ".join(
		token.text for token in logical_tokens(cpp_source(node.text, lang in ("cpp", "h")).text) if token.kind not in
		("space", "comment")
	)

@lru_cache(maxsize=None)
def stmt_end_reading() -> tuple[frozenset[str], dict[str, str], frozenset[str], frozenset[str]]:
	"""製品の文法の定義から，文末の区切を省ける言語・区切を重ねる読み・文の並びとアノテーションの種別を読む
	定義は製品の `GrammarProfile` の原文を読み，此の検査へコピーを持たない
	読む原文の長さ L に対して O(L)
	戻値：
		文末の区切を省ける言語，言語毎の区切を重ねる読み (`None`, `Spaced`, `Any`)，文の並びの種別，アノテーションの種別
	送出例外：
		OSError: 定義の原文を読めない場合
		ValueError: 定義の原文に読む記述が無い場合
	"""
	profile: str = (ROOT / "src/Profile/GrammarProfile.cpp").read_text(encoding="utf-8")
	roles: str = (ROOT / "src/Profile/GrammarProfileRoles.cpp").read_text(encoding="utf-8")
	omit: re.Match[str]|None = re.search(r"Rules\.CanOmitTrailingSemicolon = ([^;]+);", profile)
	run: re.Match[str]|None = re.search(r"Reading\.RepeatedStmtEnd = ([^;]+);", profile)
	hosts: re.Match[str]|None = re.search(r"StmtHosts \{([^}]*)\}", roles)
	annotations: list[str] = re.findall(r"Name == \"(\w+)\"\) Add\(Role::Annotation\)", roles)
	if not omit or not run or not hosts or not annotations:
		raise ValueError("文末の区切の定義を読めない")
	langs: frozenset[str] = frozenset(name.lower() for name in re.findall(r"Lang::(\w+)", omit.group(1)))
	runs: dict[str, str] = {}
	# `Lang == Lang::X ? StmtEndRun::Y : …` の各枝と，最後の既定の読み
	for name, kind in re.findall(r"Lang::(\w+) \? StmtEndRun::(\w+)", run.group(1)):
		runs[name.lower()] = kind
	fallback: list[str] = re.findall(r": StmtEndRun::(\w+)\s*$", run.group(1))
	if not fallback:
		raise ValueError("文末の区切を重ねる既定の読みを読めない")
	for lang in langs:
		runs.setdefault(lang, fallback[0])
	# 読んだ定義の返戻
	return langs, runs, frozenset(re.findall(r"\"(\w+)\"", hosts.group(1))), frozenset(annotations)

def optional_terminator_errors(lang: str, roots: list[Node]) -> set[Node]:
	"""文の並びで，パーサーが文法の許す文末の区切だけをエラーと読んだノードを求める
	製品の文法の定義（文末の区切を省けるか，区切を重ねる読み）と同じ事実で，其の位置に区切を置けるかを独立に判定する（整形仕様 5.4 の表の第１行，6.2）
	ノード数 N と，候補毎の前後のコメントの兄弟の間隙の総長 L に対して O(N+L)
	引数：
		lang: 対象言語
		roots: 独立した構文木
	戻値：
		区切として読むエラーのノード
	"""
	langs, runs, hosts, annotations = stmt_end_reading()
	found: set[Node] = set()
	# 文末の区切を省けない言語の返戻
	if lang not in langs:
		# 対象外の言語の空集合の返戻
		return found
	run: str = runs[lang]
	pending: list[Node] = list(roots)
	while pending:
		node: Node = pending.pop()
		pending.extend(node.children)
		if node.type not in hosts:
			continue
		siblings: list[Node] = node.children
		for pos, child in enumerate(siblings):
			if child.type != "ERROR" or child.source is None:
				continue
			source: str = child.source
			start: int = child.start
			end: int = max(child.end, start + 1)
			if child.text != ";" and (child.text or source[start:start + 1] != ";"):
				continue
			# 前後のコメントの兄弟を越えた，前の文と次の文の位置
			first: int = pos
			last: int = pos + 1
			while first and is_comment(siblings[first - 1].type):
				first -= 1
			while last < len(siblings) and is_comment(siblings[last].type):
				last += 1
			# 対象の文を持たないアノテーションの後の区切は文を終えない
			if first and siblings[first - 1].type in annotations:
				continue
			if run == "Any":
				found.add(child)
				continue
			if run == "Spaced":
				# 密着した区切が別のトークンに為る読みでは，前後に区切が密着しない事
				if source[start - 1:start] != ";" and source[end:end + 1] != ";":
					found.add(child)
				continue
			if not first or siblings[first - 1].text == ";" or last < len(siblings) and siblings[last].text == ";":
				continue
			# 前の文から次の文迄の，コメントの兄弟を除く間隙とエラー自身に在る区切の数
			count: int = child.text == ";"
			for at in range(first - 1, last):
				gap_end: int = siblings[at + 1].start if at + 1 < len(siblings) else node.end
				count += source[siblings[at].end:gap_end].count(";")
			if count == 1:
				found.add(child)
	# 区切として読むエラーの返戻
	return found

def without_optional_terminators(lang: str, roots: list[Node]) -> list[Node]:
	"""文法が許す文末の区切だけのエラーを除いた木を返す
	除く区切の祖先だけを複写し，其の他のノードは元の木と共有する
	祖先は子から親への表で辿り，マーカーを付けたノードで止める為，各ノードを定数回だけ訪れる
	ノード数 N と区切の判定の費用 L に対して O(N+L)
	引数：
		lang: 対象言語
		roots: 独立した構文木
	戻値：
		区切だけのエラーを除いた木（除く物が無ければ元の木）
	"""
	found: set[Node] = optional_terminator_errors(lang, roots)
	# 除く区切の無い木の返戻
	if not found:
		# 元の木の返戻
		return roots
	# 子から親への表を１度作り，除く区切からマーカーの付いた祖先迄だけ親を辿る
	parents: dict[Node, Node] = tree_parents(roots, True)
	affected: set[Node] = set()
	for terminator in found:
		parent: Node|None = parents.get(terminator)
		while parent is not None and parent not in affected:
			affected.add(parent)
			parent = parents.get(parent)
	copies: dict[Node, Node] = {}
	# 子から先に複写し，除く区切を子の並びから外す
	order: list[Node] = []
	stack: list[Node] = [root for root in roots if root in affected]
	while stack:
		node: Node = stack.pop()
		order.append(node)
		stack.extend(child for child in node.children if child in affected)
	for node in reversed(order):
		copy: Node = Node.__new__(Node)
		for slot in Node.__slots__:
			if hasattr(node, slot):
				setattr(copy, slot, getattr(node, slot))
		copy.children = [copies.get(child, child) for child in node.children if child not in found]
		copies[node] = copy
	# 区切を除いた木の返戻
	return [copies.get(root, root) for root in roots]

def protected_error_tree(lang: str, roots: list[Node]) -> tuple[list[Node], tuple[tuple[str, str, str, str], ...]]:
	"""最外のエラー本文と隣接トークンを控え，外側の独立した木を複写する
	ノード数 N・記録する本文長 B と境界の独立した解析費用 P に対して O(N+B+P)
	引数：
		lang: 対象言語
		roots: 入力又は候補の独立した構文木
	戻値：
		保護ノードを持つ木と，本文・種類・前後のトークンの原文順の記録
	"""
	# エラー領域と外側の構造の分離
	if lang == "python":
		roots = python_error_units(roots)
	elif lang in ("c", "cpp", "h"):
		roots = c_error_units(lang, roots)
	elif lang in IMPORT_ERROR_UNITS:
		roots = import_error_units(lang, roots)
	else:
		roots = statement_error_units(lang, roots)
	structure: TreeFacts = TreeFacts(roots)
	copied: list[Node] = []
	leaves: list[Node] = []
	zones: list[int] = []
	pending: list[tuple[Node, list[Node]]] = [(root, copied) for root in reversed(roots)]
	while pending:
		node, output = pending.pop()
		if node in structure.removable_empty or node.type == "MISSING" and not node.text:
			continue
		is_error: bool = node.type in ("ERROR", "MISSING")
		# 根（埋込の根を含む）の木は原文全体を本文に持つ為，エラー本文の前後の空白は保護領域の外の境界とする（整形仕様 5.4）
		protected: str = node.text.strip(" \t\r\n\f") if is_error else node.text
		if is_error and lang == "html":
			# HTML の入力の前処理は CR，CRLF を LF にする為，埋込内容を含む保護本文の改行様式の差を内容の差としない
			protected = re.sub(r"\r\n?", "\n", protected)
		if is_error and lang in ("c", "cpp", "h") and "\r\n" in protected:
			# コメントと空白の CRLF は入力の改行の正規化で LF に為り（整形仕様 5.1），リテラルの内容の改行だけを値として保つ
			protected = "".join(
				protected[token.start:token.end].replace("\r\n", "\n") if
				token.kind in ("comment", "space") else
				protected[token.start:token.end] for token in cpp_tokens(protected, lang in ("cpp", "h"))
			)
		if is_error and lang in ("c", "cpp", "h") and "　" in protected:
			tokens: list[CppToken] = list(cpp_tokens(protected, lang in ("cpp", "h")))
			if all(token.kind in ("space", "comment") for token in tokens):
				# エラーに巻き込まれた通常コメントの区切空白だけを除き，改行と不正な文字は保つ
				protected = "".join("<comment>" if token.kind == "comment" else re.sub(r"[ \t]", "", token.text) for token in tokens)
		copy: Node = Node(
			protected if is_error else node.text if node.source is None else "",
			node.kind,
			"protected_error" if is_error else node.type
		)
		(
			copy.source,
			copy.start,
			copy.end,
			copy.field
		) = node.source if not is_error or protected == node.text else None, node.start, node.end, node.field
		output.append(copy)
		if is_error or not node.children:
			if is_error:
				zones.append(len(leaves))
			if is_error or not is_comment(node.type):
				leaves.append(copy if is_error else node)
		else:
			pending.extend((child, copy.children) for child in reversed(node.children))
	# 最外のエラー本文と隣接トークンの記録
	facts: list[tuple[str, str, str, str]] = []
	for pos in zones:
		node: Node = leaves[pos]
		facts.append(
			(
				node.type,
				node.text,
				boundary_token_text(lang, leaves[pos - 1]) if pos else "",
				boundary_token_text(lang, leaves[pos + 1]) if pos + 1 < len(leaves) else ""
			)
		)
	# 本文と境界を独立に求めた構造の返戻
	return copied, tuple(facts)

CSS_BLOCK_CLOSERS: dict[str, str] = { "(": ")", "[": "]", "{": "}" } # CSS のブロックの開きと閉じ

def css_skip_token(text: str, pos: int) -> int:
	"""CSS のブロックコメント・引用文字列・エスケープした文字を１つのトークンとして読み飛ばす
	読み飛ばす長さ L に対して O(L)
	引数：
		text: CSS の本文
		pos: トークンの始まり
	戻値：
		トークンの終わり（改行で終わる不正な文字列は其の改行の前）
	"""
	# トークンの種類の判定
	if text.startswith("/*", pos):
		close: int = text.find("*/", pos + 2)
		# ブロックコメントの終わりの返戻
		return len(text) if close < 0 else close + 2
	quote: str = text[pos]
	if quote in "\"'":
		end: int = pos + 1
		while end < len(text) and text[end] not in (quote, "\n"):
			end += 2 if text[end] == "\\" else 1
		# 引用文字列の終わりの返戻
		return min(len(text), end + 1 if end < len(text) and text[end] == quote else end)
	# エスケープした文字又は１字の終わりの返戻
	return min(len(text), pos + (2 if quote == "\\" else 1))

def css_construct_end(text: str, start: int, is_nested: bool) -> int:
	"""素の CSS がコメントと認めない斜線等に始まる不正な規則・宣言の終わりを CSS のトークンの規則で求める
	本体の中の構文はブロック（`{}`, `()`, `[]` の対）の外の `;` の後か本体を閉じる `}` の前の最後のトークンの後で終わり，最上位の構文は始めた波括弧の対の後で終わる
	ブロックの中では最も内側のブロックの閉じだけが其のブロックを閉じ，其の他の閉じと `;` はブロックの中の値とする（CSS Syntax の consume a simple block）
	走査する長さ L に対して O(L)
	引数：
		text: CSS の本文
		start: 不正な構文の始まり
		is_nested: 本体の中の構文か
	戻値：
		不正な構文の終わり（構文の後の空白を含めず，閉じが無ければ本文の最後のトークンの後）
	"""
	# 規則・宣言の終わりの走査
	closers: list[str] = []
	pos: int = start
	last_end: int = start
	while pos < len(text):
		char: str = text[pos]
		following: int = css_skip_token(text, pos)
		if is_nested and not closers and char in "};":
			# 宣言の終わりの後又は本体の閉じの前の最後のトークンの後の返戻
			return pos + 1 if char == ";" else last_end
		if char in CSS_BLOCK_CLOSERS:
			closers.append(CSS_BLOCK_CLOSERS[char])
		elif closers and closers[-1] == char:
			closers.pop()
			if char == "}" and not closers:
				# 始めた波括弧の対の後の返戻
				return pos + 1
		if char not in " \t\n\r\f":
			last_end = following
		pos = following
	# 閉じない構文の最後のトークンの後の返戻
	return last_end

def css_misread_masked_source(roots: list[Node]) -> tuple[str, tuple[str, ...]]:
	"""素の CSS がコメントと認めない斜線と最上位で余った閉波括弧に始まる不正な規則・宣言を，CSS のトークンの規則で独立に求めて伏せる
	入力側は其の構文の全体を保護領域とし，外側を CSS の構造として読む（整形仕様 5.2, 5.4）
	本体の中の構文は深さ０の `;` の後か本体を閉じる `}` の前の最後のトークンの後で終わり，最上位の構文は其の始まりから波括弧の対の後迄で，何方も閉じが無ければ本文の最後のトークンの後迄（構文の後の空白は伏せない）
	原文長 B・ノード数 N に対して O(B+N)
	引数：
		roots: 原文を持つ CSS の木
	戻値：
		不正な構文を空白（改行は保つ）へ伏せた本文と，伏せた本文の原文順の記録
	"""
	# 最上位又は本体の並びを親に持つ斜線のコメントの開始位置
	text: str = roots[0].source if roots and roots[0].source is not None else "".join(root.text for root in roots)
	starts: set[int] = set()
	pending: list[tuple[Node, Node|None]] = [(root, None) for root in roots]
	while pending:
		node, parent = pending.pop()
		if node.type == "js_comment" and parent is not None and parent.type in ("stylesheet", "block"):
			starts.add(node.start)
		pending.extend((child, node) for child in node.children)
	# 不正な構文の走査と伏字
	masked: list[str] = list(text)
	parts: list[str] = []
	closers: list[str] = []
	depth: int = 0
	construct_start: int = -1
	pos: int = 0
	while pos < len(text):
		char: str = text[pos]
		if pos in starts or not closers and char == "}":
			start: int = pos if depth or construct_start < 0 else construct_start
			end: int = css_construct_end(text, pos, bool(depth))
			parts.append(text[start:end])
			masked[start:end] = ["\n" if letter == "\n" else " " for letter in text[start:end]]
			construct_start = -1
			pos = end
			continue
		if not closers and construct_start < 0 and char not in " \t\n\r\f" and not text.startswith("/*", pos):
			construct_start = pos
		if char in CSS_BLOCK_CLOSERS:
			closers.append(CSS_BLOCK_CLOSERS[char])
			if char == "{":
				depth += 1
		elif closers and closers[-1] == char:
			closers.pop()
			if char == "}":
				depth -= 1
		if not closers and (char == "}" or char == ";" and text[construct_start] == "@"):
			construct_start = -1
		pos = css_skip_token(text, pos)
	# 伏せた本文と伏せた構文の記録の返戻
	return "".join(masked), tuple(parts)

def linkage_masked_source(text: str, can_splice_after_spaces: bool) -> tuple[str, tuple[tuple[str, str, str], ...]]:
	"""リンケージ指定の囲みを伏せ，伏せたトークンと前後のトークンを控える
	入力側は条件コンパイルに分かれたリンケージ指定の `{` と `}` を，対を成す構造として確定してから解析する（整形仕様 5.2 の C / C++ の表）
	指示の行は，入力側と同じく行連結の後の１論理行として読む
	原文長 B・生文字列数 R に対して O(B+R log(B+1))
	引数：
		text: C 系の原文
		can_splice_after_spaces: バックスラッシュと改行の間の水平空白を行継続に含めるか（C++23 の翻訳段階２）
	戻値：
		囲みの位置を同じ長さの空白へ伏せた本文と，伏せたトークン・直前・直後のトークンの原文順の記録
	"""
	# リンケージのトークン列の照合
	source: CppSource = cpp_source(text, can_splice_after_spaces)
	tokens: list[CppToken] = []
	codes: list[CppToken] = []
	is_start: bool = True
	is_directive: bool = False
	for token in cpp_phase_tokens(source.text):
		if token.kind == "space":
			if "\n" in token.text:
				is_start, is_directive = True, False
			continue
		if token.kind == "comment":
			continue
		if is_start and cpp_token_role(token.text) == "#":
			is_directive = True
		is_start = False
		codes.append(token)
		if not is_directive:
			tokens.append(token)
	pairs: dict[int, int] = {}
	stack: list[int] = []
	for idx, token in enumerate(tokens):
		if token.text == "{":
			stack.append(idx)
		elif token.text == "}" and stack:
			pairs[stack.pop()] = idx
	masked: list[str] = list(text)
	groups: list[tuple[CppToken, ...]] = []
	for idx, token in enumerate(tokens):
		if token.text != "extern":
			continue
		end: int = idx + 1
		while end < len(tokens) and tokens[end].kind == "literal":
			end += 1
		if end == idx + 1 or end not in pairs:
			continue
		groups.extend((tuple(tokens[idx:end + 1]), (tokens[pairs[end]],)))
		for part in (*tokens[idx:end + 1], tokens[pairs[end]]):
			start, stop = source.offsets[part.start], source.offsets[part.end]
			masked[start:stop] = re.sub(r"[^\r\n]", " ", text[start:stop])
	if not groups:
		# 対を成すリンケージの囲みが無い入力の返戻
		return text, ()
	positions: dict[int, int] = { token.start: idx for idx, token in enumerate(codes) }
	facts: list[tuple[str, str, str]] = []
	for group in sorted(groups, key=lambda item: item[0].start):
		first: int = positions[group[0].start]
		last: int = positions[group[-1].start]
		facts.append(
			(
				" ".join(token.text for token in group),
				codes[first - 1].text if first else "",
				codes[last + 1].text if last + 1 < len(codes) else ""
			)
		)
	# 伏せた本文と，囲みの所属を照合する記録の返戻
	return "".join(masked), tuple(facts)

def heredoc_signature(roots: list[Node]) -> tuple[str, ...]:
	"""遅延して読む Ruby のヒアドキュメントの本文と終端を開始順に保持する
	ノード数 N と本文長 B に対して O(N+B)
	引数：
		roots: 読違の修復後の独立した木
	戻値：
		本文と終端の逐語列
	"""
	# ヒアドキュメントの本文の収集
	found: list[str] = []
	pending: list[Node] = list(reversed(roots))
	while pending:
		if (node := pending.pop()).type == "heredoc_body":
			found.append(
				json.dumps(
					[(child.type, forest_sexpr([child], "ruby") if child.type == "interpolation" else child.text) for child in node.children],
					ensure_ascii=False
				)
			)
		else:
			pending.extend(reversed(node.children))
	# 開始順と対応した本文の返戻
	return tuple(found)

def json_structure(roots: list[Node]) -> str|None:
	"""JSON の構文を検証し，コメントと許容する末尾カンマを除いて値とメンバーの順を比較する
	ソース長 N に対して O(N)
	引数：
		roots: 原文を保持する木
	戻値：
		重複キーも保持した構造
		JSON の数値でない名前又は未対応のエラーを持つ場合は `None`
	"""
	# JSON のトークンの収集
	tokens: list[str] = re.findall(
		r'"(?:[^"\\]|\\.)*"|//[^\r\n]*|/\*[\s\S]*?\*/|[ \t\r\n]+|[{}\[\],:]|[^"{}\[\],:\s/]+|.',
		"".join(root.text for root in roots)
	)
	tokens = [token for token in tokens if not all(char in " \t\r\n" for char in token) and not token.startswith(("//", "/*"))]
	if any(token in ("-Infinity", "Infinity", "NaN") for token in tokens):
		# JSON の数値でない名前を受理しない結果の返戻
		return None
	# JSON と JSONC を同じ読みで検証し，文字列の外の許容する区切を除く
	logical: str = " ".join(
		token for idx, token in enumerate(tokens) if token != "," or idx + 2 > len(tokens) or tokens[idx + 1] not in ("}", "]")
	)
	try:
		value: object = json.loads(
			logical,
			object_pairs_hook=lambda pairs: ("object", pairs),
			parse_int=lambda number: ("number", numeric_spelling(number)),
			parse_float=lambda number: ("number", numeric_spelling(number))
		)
	except (ValueError, RecursionError):
		# 未対応のエラーを比較成功へ読み替えない結果の返戻
		return None
	# キーの順・重複と値の型を保持した構造の返戻
	return repr(value)

# 関数の外の `await` を数える時に，内側を別の関数の本体とする構文（クラスのフィールドの初期化子は関数の外）
JS_FUNCTION_SCOPES: frozenset[str] = frozenset(
	{
		"arrow_function",
		"function",
		"function_declaration",
		"function_expression",
		"generator_function",
		"generator_function_declaration",
		"method_definition"
	}
)

def is_module_goal_source(lang: str, roots: list[Node]) -> bool:
	"""JavaScript, TypeScript の入力を，構文の証拠からモジュールと読むかを決める（整形仕様 3.1）
	位置を問わない `import.meta` と，古典スクリプトの文法で読めずモジュールの文法で読める入力をモジュールとする
	関数の外の `await` を，古典スクリプトの名前の読み（同じ長さの `Await`）とモジュールの単項演算子の読み (`void `) へ置き換えて２回解析する
	非同期でない関数の中の `await` はモジュールで読めない証拠とし，反復の見出の `await` は古典スクリプトで読めない証拠とする
	ノード数 N と，関数の外の `await` が在る時の原文長 B の解析２回に対して O(N+B)
	引数：
		lang: 言語キー
		roots: 原文を持つ入力の木
	戻値：
		モジュールと読む証拠が在れば真
	"""
	# `import.meta` と関数の外の `await` の収集
	# 関数の外の `await` は（開始，終端，反復の見出か）
	outside: list[tuple[int, int, bool]] = []
	has_meta: bool = False
	has_sync_await: bool = False
	pending: list[tuple[Node, bool|None]] = [(root, None) for root in roots]
	while pending:
		node, is_async = pending.pop()
		has_meta |= node.type == "meta_property" and node.text.startswith("import")
		for child in node.children:
			if child.kind == "U" and child.type == "await":
				has_sync_await |= is_async is False
				if is_async is None:
					outside.append((child.start, child.end, node.type == "for_in_statement"))
		if node.type in JS_FUNCTION_SCOPES:
			is_async = any(child.kind == "U" and child.type == "async" for child in node.children)
		pending.extend((child, is_async) for child in node.children)
	if has_meta or has_sync_await or not outside or roots[0].source is None:
		# 位置を問わない `import.meta` のモジュール，非同期でない関数の中の `await`（モジュールで読めない）と試行の無い入力の古典スクリプトの返戻
		return has_meta
	text: str = roots[0].source
	readings: list[bool] = []
	for word in "Await", "void ":
		parts: list[str] = []
		cursor: int = 0
		for start, end, is_loop in sorted(outside):
			# 反復の見出の `await` はモジュールの読みでは其の儘とする
			parts += [text[cursor:start], text[start:end] if is_loop and word == "void " else word]
			cursor = end
		trial: str = "".join(parts) + text[cursor:]
		readings.append(has_error(parse_dump(dump_ast(trial, parser_ext(lang)), trial)))
	# 古典スクリプトの読みだけで壊れる入力のモジュールの返戻
	return readings[0] and not readings[1]

def is_structure_allowed(
	lang: str,
	before: list[Node],
	after: list[Node],
	before_observations: tuple[tuple[str, ...], tuple[str, ...]]|None = None,
	after_observations: tuple[tuple[str, ...], tuple[str, ...]]|None = None,
	matched: dict[Node, Node]|None = None
) -> bool:
	"""候補の構文差を保持し，独立した入力の事実で許可変換の保存条件を照合する
	正規形のノード数 N・テキスト長 B に対して最悪 O(N²+NB+P)（P はマクロ等の保護する観測の照合費用）
	引数：
		lang: 言語キー
		before: 入力の木
		after: 候補の木
		before_observations: 同じ入力木から収集済の観測
		after_observations: 同じ候補木から独立に収集済の観測
		matched: 与えた時は，照合で対応付けた正規形のノードの原文のノードの組（入力から候補）を加える
	戻値：
		許可変換だけで対応する場合は真
	"""
	# 適応前後で同じ木を使う場合だけ，呼出内で収集済の独立した観測を共有する
	if before_observations is None:
		before_observations = source_observation_signature(before, lang), protected_observation_signature(before, lang)
	if after_observations is None:
		after_observations = source_observation_signature(after, lang), protected_observation_signature(after, lang)
	if before_observations != after_observations:
		# ソースの観測が異なる場合の偽の返戻
		return False
	if lang == "swift":
		pending_nodes: list[Node] = [*before, *after]
		while pending_nodes:
			node: Node = pending_nodes.pop()
			if (
				node.type == "operator_declaration" and any(child.type == "infix" for child in node.children) or
				node.type == "prefix_expression" and any(child.type in SWIFT_BINARY for child in node.children)
			):
				# 独自の演算子，又は前置演算が中置式へ伸びた木だけでは結合を確定出来ない
				# 演算子の結合を確定出来ない場合の偽の返戻
				return False
			pending_nodes.extend(node.children)
	# 対応を求める時は，正規形のノード毎に其れを作った原文のノードを記録する
	sources: dict[int, tuple[NormNode, Node|None]] = {}
	left: tuple[NormNode, ...] = tuple(
		part for root in before for part in (normalize(root, lang) if matched is None else source_normalize(root, lang, sources))
	)
	right: tuple[NormNode, ...] = tuple(
		part for root in after for part in (normalize(root, lang) if matched is None else source_normalize(root, lang, sources))
	)
	if " ".join(sexpr(part) for part in left) == " ".join(sexpr(part) for part in right):
		# 一致する正規形は，同じ位置のノード同士が対応する
		if matched is not None:
			# １つの宣言を分けた物は，原文の順で最初の物へ対応付ける
			equal_pairs: list[tuple[NormNode, NormNode]] = list(zip(reversed(left), reversed(right)))
			while equal_pairs:
				first, second = equal_pairs.pop()
				match_sources(sources, first, second, matched)
				equal_pairs.extend(zip(reversed(first[2]), reversed(second[2])))
		# 既に正規化した構造の完全一致を，許可変換の再照合より先に確定する
		# 正規形の構造が一致する場合の真の返戻
		return True
	confirmed_embedded: set[tuple[NormNode, NormNode]] = set()
	if lang == "html":
		original_children: list[Node] = [node for node, _, _ in source_leaves(before) if node.type.startswith("embedded:")]
		if (
			len(original_children) ==
			len(candidate_children := [node for node, _, _ in source_leaves(after) if node.type.startswith("embedded:")])
		):
			for original, candidate in zip(original_children, candidate_children):
				if (
					original.type != candidate.type or
					original.text.lstrip(" \t\r\n\f").startswith("\ufeff") != candidate.text.lstrip(" \t\r\n\f").startswith("\ufeff")
				):
					continue
				if not classify(original.type.split(":", 1)[1], original.children, candidate.children):
					confirmed_embedded.add((normalize(original, lang)[0], normalize(candidate, lang)[0]))
	type_constants: set[int] = type_script_constants(left) if lang in ("typescript", "tsx") else set()
	immutable: set[int] = immutable_bindings(lang, left) if lang in ("javascript", "kotlin", "rust") else set()
	is_module: bool = lang in ("javascript", "typescript", "tsx") and (
		any(root[0] == "module" for root in left) or
		any(child[0] in ("export_statement", "import_statement") for root in left for child in root[2]) or
		is_module_goal_source(lang, before)
	)
	# 標準マクロの暗黙の導入を，利用者の定義・取込で上書した名前を保護する
	# マクロの定義が導入するのは，定義した名前と，定義本文のトークン列の中で `macro_rules!` が定義する名前で，定義本文の中の呼出は名前を導入しない
	macro_names: list[NormNode] = []
	if lang == "rust":
		for item in transform_nodes(left):
			if item[0] == "use_declaration":
				macro_names.extend(transform_nodes(item[2]))
			elif item[0] == "macro_definition":
				macro_names.extend(child for child in item[2] if child[0] == "identifier")
				for inner in transform_nodes(item[2]):
					tokens: tuple[NormNode, ...] = inner[2]
					macro_names.extend(
						tokens[idx + 2] for idx in range(len(tokens) - 2) if tokens[idx][1] == "macro_rules" and tokens[idx + 1][0] == "!"
					)
	shadowed_macros: frozenset[str] = frozenset(part[1] or "" for part in macro_names if part[0] == "identifier")
	rust_functions: set[int] = rust_return_functions(left, shadowed_macros) if lang == "rust" else set()
	context_index: TransformIndex = TransformIndex(left)
	java_constants: set[int] = java_final_bindings(context_index, left) if lang == "java" else set()
	pending: list[tuple[tuple[NormNode, ...], tuple[NormNode, ...], str, frozenset[str], bool]] = [
		(left, right, "", frozenset(), False)
	]
	mode: str
	safe: frozenset[str]
	has_tail_context: bool
	while pending:
		left, right, mode, safe, has_tail_context = pending.pop()
		remaining: int = len(pending)
		# 隣接した宣言子の評価順は，統合・分離の何方でも同じ並びとして照合する
		if (
			mode in ("", "scope") and
			sum(node[0] in TRANSFORM_DECLARATORS or node[0] in ("property_declaration", "var_declaration") for node in left) >
			sum(node[0] in TRANSFORM_DECLARATORS or node[0] in ("property_declaration", "var_declaration") for node in right)
		):
			# 保存条件を満たさない候補の偽の返戻
			return False
		left = tuple(part for node in left for part in declaration_parts(node))
		right = tuple(part for node in right for part in declaration_parts(node))
		end: int = len(left) - int(bool(left) and left[-1][0] in ("}", "end"))
		other_end: int = len(right) - int(bool(right) and right[-1][0] in ("}", "end"))
		if (
			has_tail_context and lang == "swift" and mode == "value" and
			len([node for node in left if node[0] not in ("{", "}", "statements")]) > 1
		):
			has_tail_context = False
		if has_tail_context and end and other_end:
			if (
				mode == "void" and transform_return(right[other_end - 1]) == () or
				mode == "entry" and transform_return(right[other_end - 1]) == (("number_literal", "0", ()),)
			) and transform_return(left[end - 1]) is None:
				# 入力の関数末尾へ到達する，値を変えない返戻の補完だけを照合する
				if mode != "entry" and all(
					part[0] in ("{", "pass_statement", "ellipsis") or
					not position and part[0] == "string_value" and not (part[1] or "").startswith("b") for position, part in enumerate(left[:end])
				) or is_transform_terminal(left[end - 1]):
					# 保存条件を満たさない候補の偽の返戻
					return False
				right = right[:other_end - 1] + right[other_end:]
				# Rust の捨てた末尾式の値は，補った空の返戻でも捨てる
				if lang == "rust" and end > 1 and left[end - 2][0] == "discarded_tail":
					left = left[:end - 2] + left[end - 1:]
			elif transform_return(left[end - 1]) == () and end > 1 and is_transform_terminal(left[end - 2]):
				# 入力側で先行する無条件の脱出に達した後の末尾返戻だけを除く
				left = left[:end - 1] + left[end:]
		if len(left) != len(right):
			# 保存条件を満たさない候補の偽の返戻
			return False
		end = len(left) - int(bool(left) and left[-1][0] in ("}", "end"))
		for idx, (first, second) in enumerate(zip(left, right)):
			is_tail_item: bool = has_tail_context and idx == end - 1
			if (
				is_tail_item and mode == "value" and lang in ("rust", "ruby", "swift") and transform_return(first) is None and
				(values := transform_return(second)) is not None and len(values) == 1 and (lang != "rust" or is_rust_tail_value_movable(first))
			):
				if matched is not None:
					match_sources(sources, first, second, matched)
				pending.append(((first,), values, "", safe, False))
				continue
			if lang == "ruby" and first[0] in ("if", "unless", "while", "until") and second[0] == first[0] + "_modifier":
				parts: tuple[NormNode, ...] = first[2]
				values: tuple[NormNode, ...] = second[2]
				if len(values) != 3:
					# 保存条件を満たさない候補の偽の返戻
					return False
				if len(parts) == 4 and parts[2][0] == "then" and len(parts[2][2]) == 1:
					body: NormNode = parts[2][2][0]
				elif len(parts) == 3 and first[0] in ("while", "until"):
					body = parts[2]
				else:
					# 保存条件を満たさない候補の偽の返戻
					return False
				if any("assignment" in item[0] or item[0] in ("begin", "regex") for item in transform_nodes((parts[1], body))):
					# 保存条件を満たさない候補の偽の返戻
					return False
				if matched is not None:
					match_sources(sources, first, second, matched)
				pending.append(((parts[1], body), (values[2], values[0]), mode, safe, False))
				continue
			if first[0].startswith("embedded:") and (first, second) in confirmed_embedded:
				continue
			if lang == "rust" and mode not in ("", "blocked", "scope") and first[0] == "mut_pattern" and first[2] and (
				id(first[2][-1]) in immutable or
				first[2][-1][0] == "captured_pattern" and first[2][-1][2] and id(first[2][-1][2][0]) in immutable
			) and len(parts := tuple(child for child in first[2] if child[0] != "mutable_specifier")) == 1:
				pending.append((parts, (second,), mode, safe, has_tail_context))
				continue
			if first[:2] != second[:2]:
				# 保存条件を満たさない候補の偽の返戻
				return False
			if matched is not None:
				match_sources(sources, first, second, matched)
			children: tuple[NormNode, ...] = first[2]
			other: tuple[NormNode, ...] = second[2]
			if lang == "javascript" and mode in ("", "nested") and (
				first[0] == "statement_block" or
				first[0] == "program" and any(child[0] in ("export_statement", "import_statement") for child in children)
			):
				_, safe = transform_context(lang, context_index, first, shadowed_macros)
			# Java の型本体の直下の波括弧のブロックはインスタンス初期化子で，其のローカル変数も関数内と同じく扱う
			if (
				first[0] in TRANSFORM_FUNCTIONS.get(lang, set()) or
				lang == "java" and (first[0] == "lambda_expression" or first[0] == "block" and mode in ("", "scope"))
			):
				function_mode: str
				function_safe: frozenset[str]
				function_mode, function_safe = transform_context(lang, context_index, first, shadowed_macros)
				if lang == "rust":
					function_mode = (
						"blocked" if
						id(first) not in rust_functions else
						"value" if any(child[0] == "->" for child in children) and not any(child[0] == "unit_type" for child in children) else "void"
					)
				if (
					mode == "" and function_mode != "blocked" and lang in ("c", "cpp", "h") and first[0] == "function_definition" and
					any(child[0] == "function_declarator" and child[2] and child[2][0] == ("identifier", "main", ()) for child in children)
				):
					function_mode = "entry"
				if len(children) != len(other):
					# 保存条件を満たさない候補の偽の返戻
					return False
				for child, candidate in zip(children, other):
					pending.append(
						(
							(child,),
							(candidate,),
							function_mode,
							function_safe,
							child[0] in TRANSFORM_BODIES or
							first[0] in ("computed_setter", "didset_clause", "secondary_constructor", "willset_clause") and child[0] == "statements"
						)
					)
				continue
			if first[0] == SPECIFIER_LISTS.get(lang):
				# 文全体を動かさず，指定子の別名と型指定を含む独立した順序で照合する
				children = tuple(sorted(children, key=normalized_sort_key))
				other = tuple(sorted(other, key=normalized_sort_key))
			if (
				lang not in ("java", "kotlin", "typescript", "tsx") and (binding_name := transform_binding(first)) in safe or
				lang == "java" and any(id(child) in java_constants for child in first[2]) or
				(lang == "kotlin" or mode not in ("", "scope", "blocked") or is_module and mode == "") and
				(binding_targets := binding_names(first)) and all(id(name) in immutable for name in binding_targets) or
				lang in ("typescript", "tsx") and (mode not in ("", "scope", "blocked") or is_module and not mode) and
				any(id(child) in type_constants for child in children)
			):
				match lang:
					case "java" if (
						first[0] == "local_variable_declaration" and
						not any(part[0] == "final" for child in children if child[0] == "modifiers" for part in child[2]) and other and
						other[0][0] == "modifiers" and (
							other[0][2] == (("final", "final", ()),) or
							children and children[0][0] == "modifiers" and tuple(part for part in other[0][2] if part[0] != "final") == children[0][2] and
							sum(part[0] == "final" for part in other[0][2]) == 1
						)
					):
						# 呼出・生成の初期化は定数変数に為らず，型・到達可能性を変えない
						# アノテーションの並びを保持し，確認した `final` だけを除去（アノテーションの対応先は候補のノードの儘とする）
						kept: tuple[NormNode, ...] = tuple(part for part in other[0][2] if part[0] != "final")
						other = ((*other[0][:2], kept), *other[1:]) if kept else other[1:]
					case "rust" if first[0] == "let_declaration" and not any(child[0] == "mutable_specifier" for child in other):
						children = tuple(child for child in children if child[0] != "mutable_specifier")
					case "kotlin" | "javascript" | "typescript" | "tsx" if any(
						child[0] == "=" or any(part[0] == "=" for part in child[2]) for child in children
					) and children and other and (
						lang == "kotlin" and children[0] == ("binding_pattern_kind", None, (("var", "var", ()),)) and
						other[0] == ("binding_pattern_kind", None, (("val", "val", ()),)) or
						lang != "kotlin" and children[0] == ("let", "let", ()) and other[0] == ("const", "const", ())
					):
						children = (other[0], *children[1:])
			if (
				lang == "javascript" and first[0] == "for_in_statement" and
				(position := next((pos for pos, child in enumerate(children) if child[0] == "let"), -1)) > -1 and
				len(other) == len(children) and other[position][0] == "const" and (names := binding_names(children[position + 1])) and
				all(id(name) in immutable for name in names)
			):
				children = children[:position] + (other[position],) + children[position + 1:]
			if lang == "ruby" and is_tail_item and first[0] == "begin":
				# `ensure` は値の説明対象でもメソッドからの返戻対象でもない
				if len(children) != len(other):
					# 保存条件を満たさない候補の偽の返戻
					return False
				for child, candidate in zip(children, other):
					if child[0] in ("begin", "else", "end", "ensure", "rescue"):
						pending.append(((child,), (candidate,), mode, safe, child[0] in ("else", "rescue")))
				ordinary: tuple[NormNode, ...] = (
					tuple(child for child in children if child[0] not in ("begin", "else", "end", "ensure", "rescue"))
				)
				candidate_ordinary: tuple[NormNode, ...] = (
					tuple(child for child in other if child[0] not in ("begin", "else", "end", "ensure", "rescue"))
				)
				pending.append((ordinary, candidate_ordinary, mode, safe, True))
				continue
			pending.append(
				(
					children,
					other,
					"scope" if
					first[0] in ("class_declaration", "struct_specifier") else
					"nested" if mode in ("", "scope") and first[0] in TRANSFORM_ANONYMOUS_FUNCTIONS else mode,
					safe,
					has_tail_context and first[0] in TRANSFORM_SEQUENCES or lang == "ruby" and first[0] in ("else", "rescue") and has_tail_context
				)
			)
		# １つの宣言を分けた物は共有するノードを原文の順で最初の物へ対応付ける為，前の部分から照合する
		pending[remaining:] = reversed(pending[remaining:])
	# 全ての差が保存条件を満たした結果の返戻
	return True

def source_normalize(node: Node, lang: str, sources: dict[int, tuple[NormNode, Node|None]]) -> list[NormNode]:
	"""ノードを意味正規形へ落とし，正規形のノード毎に其れを作った原文のノードを記録する
	正規化の費用 O(n + b + q) と同じ（n は部分木のノード数，b は結果の文字数，q は Ruby の導入照会の総費用）
	引数：
		node: 正規化する根
		lang: 言語キー
		sources: 正規形のノード (`id`) 毎の原文のノード
	戻値：
		透過要素を除いた正規形ノードの一覧
	"""
	# 記録を持つ意味の要約での正規化
	ancestors: Ancestors = Ancestors()
	facts: TreeFacts = TreeFacts([node])
	facts.sources = sources
	ancestors.set_facts(facts)
	# 正規形の返戻（各ノードの正規形は其のノードの正規化の終わりで記録する）
	return evaluate(normalize_work(node, lang, ancestors))

def match_sources(
	sources: dict[int, tuple[NormNode, Node|None]],
	first: NormNode,
	second: NormNode,
	matched: dict[Node, Node]
) -> None:
	"""照合で対応付けた正規形のノードの組を，原文のノードの組として記録する
	O(1)
	引数：
		sources: 正規形のノード (`id`) 毎の原文のノード
		first: 入力の正規形のノード
		second: 候補の正規形のノード
		matched: 入力の原文のノード毎の候補の原文のノード
	"""
	# 両方が１つの原文のノードから作られた物だけの記録
	original: tuple[NormNode, Node|None]|None = sources.get(id(first))
	candidate: tuple[NormNode, Node|None]|None = sources.get(id(second))
	if original is not None and candidate is not None and original[1] is not None and candidate[1] is not None:
		matched.setdefault(original[1], candidate[1])
	# 終了
	return

# 木の組毎の意味の比較の対応（同じ木の組の照合で共有し，新しい物から高々４組を保つ）
STRUCTURE_CORRESPONDENCES: list[tuple[str, list[Node], list[Node], dict[Node, Node]|None]] = []

def structure_correspondence(lang: str, before: list[Node], after: list[Node]) -> dict[Node, Node]|None:
	"""意味の比較（正規化と許可変換の照合）が対応付けた入力の原文のノード毎の候補の原文のノードを，同じ木の組で１度だけ求める
	初回は意味の比較の費用 S に対して O(S)，以降は O(1)
	引数：
		lang: 言語キー
		before: 入力の木
		after: 候補の木
	戻値：
		入力のノード毎の候補のノード，意味の比較が木の対応でなく別の事実（処理系の構造・トークン列・保護領域等）で保存を確かめた木の組は `None`
	"""
	for cached_lang, cached_before, cached_after, cached in STRUCTURE_CORRESPONDENCES:
		if cached_lang == lang and cached_before is before and cached_after is after:
			# 求めた対応の返戻
			return cached
	matched: dict[Node, Node] = {}
	result: dict[Node, Node]|None = matched if is_structure_allowed(lang, before, after, ((), ()), ((), ()), matched) else None
	STRUCTURE_CORRESPONDENCES.insert(0, (lang, before, after, result))
	del STRUCTURE_CORRESPONDENCES[4:]
	# 求めた対応の返戻
	return result

def swift_source_observation(
	roots: list[Node]
) -> tuple[tuple[tuple[str, ...], ...], Counter[str], Counter[str], tuple[str, ...]]:
	"""条件コンパイルの行と，構文木の隙間に残ったコメントの語を独立して収集する
	ノード数 N・原文の文字数 B に対して O(N+B)
	引数：
		roots: 原文の位置を持つ構文木
	戻値：
		条件行のトークン列，欠落コメントの語の必要数，全コメントの語の数，隙間を含むコメント列の原文
	送出例外：
		RuntimeError: 葉の原文位置が無い場合
	"""
	# 葉と隙間を同じ順に読み，文字列・コメントの中の見掛の条件行を除く
	text: str = "".join(root.text for root in roots)
	mask: list[str] = list(text)
	code: list[str] = list(text)
	words: Counter[str] = Counter()
	hidden: set[str] = set()
	protected: list[tuple[int, int]] = []
	comment_start: int = 0
	protected_start: int = -1
	is_comment_run: bool = False
	cursor: int = 0
	for node, start, end in [*source_leaves(roots), (None, len(text), len(text))]:
		gap: str = text[cursor:start]
		position: int = 0
		has_hidden: bool = False
		while marker := re.compile(r"//|/\*").search(gap, position):
			has_hidden = True
			begin: int = marker.start()
			if not is_comment_run:
				comment_start = cursor + begin
				is_comment_run = True
			if marker[0] == "//":
				line_end: re.Match[str]|None = re.compile(r"[\r\n]").search(gap, marker.end())
				position = line_end.start() if line_end is not None else len(gap)
			else:
				position = marker.end()
				depth: int = 1
				while depth and (edge := re.compile(r"/\*|\*/").search(gap, position)):
					depth += 1 if edge[0] == "/*" else -1
					position = edge.end()
				if depth:
					position = len(gap)
			parts: list[str] = re.findall(r"\w+", gap[begin:position])
			words.update(parts)
			hidden.update(parts)
			for idx in range(cursor + begin, cursor + position):
				if mask[idx] not in "\r\n":
					code[idx] = mask[idx] = " "
		if has_hidden:
			if comment_start == protected_start:
				protected[-1] = comment_start, start
			else:
				protected.append((comment_start, start))
				protected_start = comment_start
		if node is not None:
			if not is_comment(node.type):
				comment_start = end
				is_comment_run = False
			if is_comment(node.type):
				if not is_comment_run:
					comment_start = start
				is_comment_run = True
				words.update(re.findall(r"\w+", node.text))
				for idx in range(start, end):
					if code[idx] not in "\r\n":
						code[idx] = " "
			if is_comment(node.type) or "string" in node.type or "str_text" in node.type:
				for idx in range(start, end):
					if mask[idx] not in "\r\n":
						mask[idx] = " "
		cursor = max(cursor, end)
	conditions: list[tuple[str, ...]] = []
	condition_source: str = "".join(code)
	for directive in re.finditer(r"(?:^|(?<=[\r\n]))[^\S\r\n]*#(?:if|elseif|else|endif)\b[^\r\n]*", "".join(mask)):
		body: str = condition_source[directive.start():directive.end()]
		# バージョン制約の前置記号と被演算子の分離は，トークン列が同じでも保持違反
		body = re.sub(r"([<>]=?)[^\S\r\n]+(?=\d)", r"\1 @space ", body)
		conditions.append(tuple(re.findall(r'"(?:\\.|[^"\\])*"|[A-Za-z_]\w*|\d+|>=|<=|&&|\|\||[^\s]', body)))
	# 既読コメントも含む元の必要数を隙間のコメントと同じ語に保った観測の返戻
	return (
		tuple(conditions),
		Counter({ word: words[word] for word in hidden }),
		words,
		tuple(text[start:end] for start, end in protected)
	)

def source_preservation_problem(lang: str, before: list[Node], after: list[Node]) -> str:
	"""木の正規化で消える保護本文と，コメントでないトークンを独立して比較する
	ノード数 N・本文長 B に対して O(N+B)
	引数：
		lang: 対象言語
		before: 入力の原文を持つ木
		after: 候補の原文を持つ木
	戻値：
		保持違反の種類，保存時は空文字列
	"""
	# 埋込内容にも単独ファイルと同じ保持契約を適用する
	if lang == "html":
		original_children: list[Node] = [node for node, _, _ in source_leaves(before) if node.type.startswith("embedded:")]
		candidate_children: list[Node] = [node for node, _, _ in source_leaves(after) if node.type.startswith("embedded:")]
		for original, candidate in zip(original_children, candidate_children):
			if (
				original.type == candidate.type and
				(problem := source_preservation_problem(original.type.split(":", 1)[1], original.children, candidate.children))
			):
				# 埋込内容の保持違反の返戻
				return problem
	# パーサーが隙間へ落としたコメントは，連続する既読のコメントも含めて原文順に保つ
	if lang == "swift":
		conditions, hidden, _, protected = swift_source_observation(before)
		candidate_conditions, _, words, _ = swift_source_observation(after)
		if conditions != candidate_conditions:
			# 条件のトークン又は前置記号の境界の破壊の返戻
			return "ディレクティブ破壊"
		if hidden - words:
			# 隙間のコメントの欠落の返戻
			return "コメント破壊"
		text: str = "".join(root.text for root in after)
		position: int = 0
		for part in protected:
			position = text.find(part, position)
			if position < 0:
				# 保護本文の改変又は順序違反の返戻
				return "保護本文破壊"
			position += len(part)
	if lang == "css":
		observations: list[tuple[tuple[str, str], ...]] = []
		for roots in before, after:
			parts: list[tuple[str, str]] = []
			pending: list[tuple[Node, Node|None]] = [(root, None) for root in reversed(roots)]
			while pending:
				node, parent = pending.pop()
				if node.type == "js_comment":
					# パーサーが行の終わり迄読んだ斜線の本文の内，CSS のトークンの規則で不正な宣言が終わる迄を保護本文とする（整形仕様 5.4）
					comment: str = node.text
					parts.append((node.type, comment[:css_construct_end(comment, 0, parent is not None and parent.type == "block")]))
				elif node.type == "at_rule":
					if has_error([child for child in node.children if child.type != "block"]):
						end: int = next((child.start for child in node.children if child.type == "block"), node.end)
						parts.append((node.type, node.text[:end - node.start].rstrip()))
				pending.extend((child, node) for child in reversed(node.children))
			observations.append(tuple(parts))
		if observations[0] != observations[1]:
			# エラーを含む前置部又は CSS がコメントと認めない本文の破壊の返戻
			return "保護本文破壊"
	# 独立した本文の保持を満たす結果の返戻
	return ""

def comment_layout(roots: list[Node]) -> tuple[str, list[int], list[Node], list[int]]:
	"""埋込内容を除く木の原文・改行・コメントと，コメントと空白を除いたコードの位置を求める
	ノード数 N・原文の文字数 B に対して O(N+B)
	引数：
		roots: 原文の位置を持つ構文木
	戻値：
		原文，改行の位置，原文順のコメント，コードの位置
	"""
	# 埋込内容は別の原文の為，葉として読み飛ばす
	source: str = roots[0].source or roots[0].text if roots else ""
	comments: list[Node] = [node for node, _, _ in source_leaves(roots) if is_comment(node.type)]
	masked: list[str] = list(source)
	for comment in comments:
		masked[comment.start:comment.end] = ["\n" if char == "\n" else " " for char in source[comment.start:comment.end]]
	# 原文・改行・コメント・コードの位置の返戻
	return (
		source,
		[idx for idx, char in enumerate(source) if char == "\n"],
		comments,
		[idx for idx, char in enumerate(masked) if not char.isspace() and char != "\ufeff"]
	)

# 囲形式のコメントの開始記号（其の他のコメントは行形式，整形仕様 4.2.3）
ENCLOSED_COMMENT_OPENERS: tuple[str, ...] = "/*", "<!--", "=begin"

def comment_notation_end(comment: Node) -> int:
	"""コメントの記法の範囲の終わり（パーサーがノードに含めた行形式の終わりの改行を除く位置）を返す
	コメントの文字数 L に対して O(L)
	引数：
		comment: コメント
	戻値：
		記法の範囲の終わりの位置
	"""
	# 行形式の記法は改行の前で終わる為（整形仕様 8.1.1 の同じ行のコードの判定），ノードが含めた終わりの改行を除いた位置の返戻
	return comment.end - (len(comment.text) - len(comment.text.rstrip("\r\n")))

def end_tag_starts(leaves: Collection[Node]) -> set[int]:
	"""PHP の閉タグ（パーサーが `php_end_tag` と読む葉）の始まりを求める（整形仕様 8.1.1 の PHP の同じ行の `?>`）
	葉の数 N に対して O(N)
	引数：
		leaves: 原文の葉
	戻値：
		閉タグの始まりの位置
	"""
	# 閉タグの始まりの返戻
	return { node.start for node in leaves if node.type == "php_end_tag" }

def required_breaks(lang: str, roots: list[Node]) -> list[tuple[Node|None, Node]]:
	"""体裁に依らず必ず改行する境界を，本体の文・宣言の数と定義・節の位置から求める（整形仕様 7.2.1, 7.2.2）
	境界は，展開する本体の開始記号の後・文と宣言の間・閉じの前，波括弧を省略した単一文の後の `else` と `do-while` の `while` の前，`case ... in` の各節と `end` の前，ドキュメント化対象の定義の開始とする
	ノード数 N・境界の前後の区切の数の総和 K に対して O(N log(N+1)+K)
	引数：
		lang: 言語キー
		roots: 原文の位置を持つ構文木
	戻値：
		境界の前の葉（区切 `;` を除く，前の葉に依らず行を始める定義は `None`）と後の葉の組
	"""
	# 境界の前後の葉を引く，原文の順のコメントでない葉
	leaves: list[Node] = [node for node, _, _ in source_leaves(roots) if not is_comment(node.type)]
	starts: list[int] = [node.start for node in leaves]
	bodies: dict[str, frozenset[str]|None] = TAG_BODIES.get(lang, {})
	breaks: list[tuple[Node|None, Node]] = []
	# 本体・節の境界の位置
	positions: list[int] = []
	pending: list[tuple[Node, str]] = [(root, "") for root in roots]
	while pending:
		node, owner = pending.pop()
		pending.extend((child, node.type) for child in node.children if not child.type.startswith("embedded:"))
		if node.type in TRANSFORM_FUNCTIONS.get(lang, set()) and (idx := bisect_left(starts, node.start)) < len(leaves):
			breaks.append((None, leaves[idx]))
		if node.type in bodies:
			# 節・地の文・見出の部分を除いた，本体の直下の文と宣言
			items: list[Node] = [
				child for child in node.children if child.kind == "N" and not child.field and not is_comment(child.type) and
				child.type not in ("else", "ensure", "heredoc_body", "php_tag", "rescue", "text_interpolation")
			]
			owners: frozenset[str]|None = bodies[node.type]
			if len(items) > 1 or items and (owners is None or owner in owners):
				positions.extend([item.start for item in items] + [items[-1].end])
		elif node.type == "case_match":
			positions.extend(child.start for child in node.children if child.type in ("else", "end", "in_clause"))
		for child in node.children:
			# 波括弧を省略した単一文の本体は `;` で終わる（波括弧付の本体の `}` の後は同じ行に続ける）
			if (
				(child.type in ("else_clause", "else_if_clause") or node.type == "do_statement" and child.type == "while") and
				(idx := bisect_left(starts, child.start)) and leaves[idx - 1].text == ";"
			):
				positions.append(child.start)
	for position in positions:
		# 位置の前後の，区切を除いた葉
		idx: int = bisect_left(starts, position)
		previous: int = idx - 1
		while idx < len(leaves) and leaves[idx].text == ";":
			idx += 1
		while previous > -1 and leaves[previous].text == ";":
			previous -= 1
		if previous > -1 and idx < len(leaves):
			breaks.append((leaves[previous], leaves[idx]))
	# 前後の葉の組の返戻
	return breaks

def flat_tag_regions(
	leaves: list[Node],
	newlines: list[int],
	code: list[int],
	breaks: list[tuple[Node|None, Node]]
) -> list[bool]:
	"""PHP のタグ（開始タグから終了タグ迄，無ければ入力の終わり迄）毎の，中のコードが開始タグの行だけに在り，其の配置が必ず改行する境界を中に持たないかを，原文の順に返す（整形仕様 7.2.1, 7.2.2）
	葉の数 N・原文の文字数 B・タグの数 T・境界の数 K に対して O(N+T log(B+1)+K log(T+1))
	引数：
		leaves: 原文の順のコメントでない葉
		newlines: 改行の位置
		code: コメントと空白を除いたコードの位置
		breaks: 必ず改行する境界の前後の葉
	戻値：
		タグ毎の，中のコードが開始タグの行だけに在り，必ず改行する境界を中に持たなければ真
	"""
	# 開始タグと其の中の最後の葉の組の収集
	regions: list[list[Node]] = []
	is_open: bool = False
	for leaf in leaves:
		if leaf.type == "php_tag":
			regions.append([leaf, leaf])
			is_open = True
		elif is_open:
			regions[-1][1] = leaf
			is_open = leaf.type != "php_end_tag"
	# 前後の葉が同じタグの中に在る境界を持つタグ
	starts: list[int] = [opener.start for opener, _ in regions]
	broken: set[int] = {
		bisect_right(starts, right.start) - 1 for left, right in breaks if (left is None or left.type != "php_tag") and
		right.type not in ("php_end_tag", "php_tag")
	}
	# 最後のコードが開始タグの行に在るかの返戻（終了タグは，直後の改行を除いた最後の字の行で読む）
	return [
		idx not in broken and
		bisect_left(newlines, opener.start) == bisect_left(newlines, code[bisect_left(code, last.end) - 1]) for idx, (opener, last) in
		enumerate(regions)
	]

def line_end_anchor(leaves: list[Node], starts: list[int], parents: dict[Node, Node], comment: Node) -> int:
	"""行末コメントのアンカー（前のコードの内，区切 `,`, `;` と，コメントを置けないヒアドキュメントの本文・終端の行を除いた最後の葉）を求める（整形仕様 8.1.1, 8.2, 8.6）
	同じ行のコードが区切だけの物は，除かれる空文の区切の行末から，前のコードの行末へ移る
	葉の数 N・除く葉の数 K に対して O(log(N+1)+K)
	引数：
		leaves: 原文の順のコメントでない葉
		starts: 葉の始まりの位置
		parents: ノード毎の親
		comment: 行末コメント
	戻値：
		葉の番号，無ければ -1
	"""
	# 前の葉の探索
	anchor: int = bisect_left(starts, comment.start) - 1
	while (
		anchor > -1 and
		(leaves[anchor].text in (",", ";") or (owner := parents.get(leaves[anchor])) is not None and owner.type == "heredoc_body")
	):
		anchor -= 1
	# アンカーの葉の番号の返戻
	return anchor

def is_code_followed(newlines: list[int], code: list[int], end_tags: set[int], comment: Node) -> bool:
	"""コメントの終端の後に同じ行のコードが続くか（文中コメントか）を調べる（整形仕様 8.1.1，PHP の同じ行の `?>` はコードの行の終端とする）
	O(log(B+1))（B は原文の文字数）
	引数：
		newlines: 改行の位置
		code: コメントと空白を除いたコードの位置
		end_tags: PHP の閉タグの始まりの位置
		comment: コメント
	戻値：
		同じ行のコードが続けば真
	"""
	end: int = comment_notation_end(comment)
	idx: int = bisect_left(code, end)
	# 同じ行の後のコードの有無の返戻
	return idx < len(code) and bisect_left(newlines, code[idx]) == bisect_left(newlines, end) and code[idx] not in end_tags

def comment_text_key(text: str) -> str:
	"""コメントの本文を，文区切・句読点・全角と半角の正規化（整形仕様 8.3）で変わらない字の並びにする
	本文の文字数 B に対して O(B)
	引数：
		text: 論理行を繋げた本文
	戻値：
		空白・句点・読点を除き，互換の字を揃えた並び
	"""
	# 互換の字の統一
	normalized: str = unicode_normalize("NFKC", text)
	# 正規化が変える字（空白・句点・読点）だけを除き，数の中の点・カンマと其の他の記号を本文として残した並びの返戻
	return "".join(
		char for idx, char in enumerate(normalized) if not char.isspace() and
		(char not in ".。．,、，" or idx and idx < len(normalized) - 1 and normalized[idx - 1].isdigit() and normalized[idx + 1].isdigit())
	)

def comment_keys(lang: str, roots: list[Node]) -> list[str]:
	"""木のコメントの本文を，記号・装飾と正規化が変える字（空白・句点・読点）を除いた形で原文の順に返す
	コメントの本文の正規化費用 P とノード数 N に対して O(N+P)
	引数：
		lang: 言語キー
		roots: 原文の位置を持つ木
	戻値：
		コメント毎の照合用の本文
	"""
	# C 系の行連結（物理行の終わりのバックスラッシュ）は翻訳段階で除かれ，本文の字でない（整形仕様 5.2）
	splice: str = r"(?m)\\[ \t]*$" if lang in ("c", "cpp", "h") else r"(?!)"
	# 説明対象の無いドキュメントの記法は製品が通常コメントへ変え，タグを読まない（整形仕様 8.3.3, 8.3.4, 8.4.3）
	tree: tuple[list[Node], list[int], dict[Node, Node], dict[int, list[int]]] = doc_attachment_tree(lang, roots)
	# 原文の順のコメントの本文の返戻
	return [
		comment_text_key(
			"".join(
				doc_description(
					re.sub(splice, "", node_doc_body(lang, node)),
					is_document=is_doc_notation(lang, node.text) and doc_attachment(lang, node, tree)[1]
				)
			)
		) for node, _, _ in source_leaves(roots) if is_comment(node.type)
	]

def comment_joined_end(keys: list[str], start: int, target: str) -> int:
	"""本文の並びの位置から連続する本文を繋げた物が目的の本文に為る区間の終わりを返す
	目的の本文の文字数 L と繋げたコメント数 K に対して O(L+K)
	引数：
		keys: コメントの本文の並び
		start: 繋げ始める位置
		target: 目的の本文
	戻値：
		一致する区間の終わり，一致しなければ開始位置
	"""
	# 目的の本文の長さ迄の連結
	end: int = start
	joined: str = ""
	while end < len(keys) and len(joined) < len(target):
		joined += keys[end]
		end += 1
	# 一致した区間の終わり又は開始位置の返戻
	return end if joined == target else start

def comment_next_place(keys: list[str], places: dict[str, list[int]], start: int, target: str) -> int:
	"""本文の並びの位置より後で，目的の本文に当たる（同じ本文か，連続する本文を繋げた物が其れに為る）最初の位置を返す
	同じ本文が在れば同じ本文の数 K に対して O(log(K+1))，無ければコメント数 C・目的の本文の文字数 L に対して O(C+L)
	引数：
		keys: コメントの本文の並び
		places: 本文毎の出現位置
		start: 探し始める位置（其の位置自身は含めない）
		target: 目的の本文
	戻値：
		当たる位置，無ければ -1
	"""
	same: list[int] = places.get(target, [])
	if (position := bisect_right(same, start)) < len(same):
		# 同じ本文の次の出現の返戻
		return same[position]
	# 繋げると目的の本文に為る区間の始まり（目的の本文の頭に為る本文の物）
	for idx in range(start + 1, len(keys)):
		if keys[idx] and target.startswith(keys[idx]) and comment_joined_end(keys, idx, target) > idx + 1:
			# 繋げた区間の始まりの返戻
			return idx
	# 当たる位置の無い事の返戻
	return -1

def comment_matches(
	original: list[str],
	candidate: list[str],
	absorbing: Callable[[int, int], bool]|None = None
) -> list[tuple[int, int, int, int]]:
	"""入力と候補の同じ種別のコメントの本文の並びを，先頭から１度だけ歩いて当てる（整形仕様 8.2 の同じ種別のコメントの原文の順）
	文区切で分けた物（入力の１つと候補の連続する物）と統合した物（入力の連続する物と候補の１つ）は，連続した区間として当てる
	候補のドキュメントへ統合した物（整形仕様 8.4.4, 8.4.5）と統合を受けた入力のドキュメントは，其の本文を含み統合し得る候補のドキュメントへ当て，続く入力のコメントも同じドキュメントへ当て得る
	一方にだけ在る物（ドキュメントから変えた物，脱落した物）は，其の本文が他方で次に現れる迄の距離が遠い側を飛ばす
	コメント数 C・本文の総文字数 L に対して，一方にだけ在る物を飛ばす時の探索を含めて最悪 O(C(C+L))
	引数：
		original: 入力のコメントの本文の並び
		candidate: 候補のコメントの本文の並び
		absorbing: 入力のコメントと候補のコメントの位置を受け，其の候補のドキュメントへ其の入力のコメントを統合し得るか（本文を含むかを含む）を返す関数（`None` なら何れも統合しない）
	戻値：
		当てた区間（入力の開始・終わり，候補の開始・終わり）の原文の順の列
	"""
	# 側毎の本文毎の出現位置
	places: list[dict[str, list[int]]] = [{}, {}]
	for side, keys in enumerate((original, candidate)):
		for idx, key in enumerate(keys):
			places[side].setdefault(key, []).append(idx)
	matches: list[tuple[int, int, int, int]] = []
	first: int = 0
	second: int = 0
	# 当てて居る候補のドキュメントの，未だ当てて居ない本文と其の位置
	rest: tuple[int, str] = -1, ""
	# 入力のコメントを統合し得る最後の候補の位置（初めて使う時に１度だけ求める）
	last_absorbing: dict[int, int] = {}
	while first < len(original) and second < len(candidate):
		key: str = original[first]
		other: str = candidate[second]
		if key == other:
			matches.append((first, first + 1, second, second + 1))
			first += 1
			second += 1
			continue
		if (end := comment_joined_end(candidate, second, key)) > second + 1:
			matches.append((first, first + 1, second, end))
			first, second = first + 1, end
			continue
		if (end := comment_joined_end(original, first, other)) > first + 1:
			matches.append((first, end, second, second + 1))
			first, second = end, second + 1
			continue
		if absorbing is not None and absorbing(first, second):
			matches.append((first, first + 1, second, second + 1))
			first += 1
			rest = second, (rest[1] if rest[0] == second else other).replace(key, "", 1)
			# 続く入力のコメントも同じドキュメントへ当て得るのは，其の本文が未だ当てて居ない本文に在り，次の候補のコメントの本文でない時だけとする
			second += (
				first == len(original) or original[first] not in rest[1] or
				second + 1 < len(candidate) and candidate[second + 1] == original[first]
			)
			continue
		# 他方で先に現れる側を待ち，間の物を飛ばす
		# 何方も他方に無ければ両方（項目の綴りを揃えたドキュメント等）を飛ばし，入力の物を統合し得る候補が後に在れば候補の物（説明の無い項目だけの新しいドキュメント等）だけを飛ばす
		absent: int = len(candidate) + len(original)
		candidate_gap: int = place - second if (place := comment_next_place(candidate, places[1], second, key)) > -1 else absent
		original_gap: int = place - first if (place := comment_next_place(original, places[0], first, other)) > -1 else absent
		is_absent: bool = original_gap == candidate_gap == absent
		if is_absent and absorbing is not None and first not in last_absorbing:
			last_absorbing[first] = next((idx for idx in range(len(candidate) - 1, second, -1) if absorbing(first, idx)), -1)
		first += original_gap < candidate_gap or is_absent and last_absorbing.get(first, -1) <= second
		second += candidate_gap <= original_gap
	# 当てた区間の返戻
	return matches

@lru_cache(maxsize=16) # 照合中の入力と候補の原文毎に１度の走査
def terminal_newlines(text: str) -> list[int]:
	"""C 系の行連結（物理行の終わりのバックスラッシュ）で続かない，論理行を終える改行の位置を求める（整形仕様 5.2）
	原文の文字数 B に対して O(B)
	引数：
		text: 原文
	戻値：
		論理行を終える改行の位置
	"""
	found: list[int] = []
	for match in re.finditer(r"\n", text):
		before: int = match.start()
		while before and text[before - 1] == "\r":
			before -= 1
		if not before or text[before - 1] != "\\":
			found.append(match.start())
	# 論理行を終える改行の位置の返戻
	return found

def directive_span(lang: str, comment: Node) -> tuple[int, int]|None:
	"""C 系の前処理の指示の論理行（行連結で続く物理行を含む）の中のコメントの，其の論理行の指示の始まりと論理行の終わりを返す
	論理行の始まりの空白の文字数 W と原文毎に１度の走査（原文の文字数 B）に対して O(W+log(B+1))
	引数：
		lang: 言語キー
		comment: コメント
	戻値：
		指示の始まりと論理行の終わり，指示の中に無ければ `None`
	"""
	if lang not in ("c", "cpp", "h") or comment.source is None:
		# 指示を持たない言語の返戻
		return None
	text: str = comment.source
	ends: list[int] = terminal_newlines(text)
	# 論理行の始まり（コメントの始まりより前の，論理行を終える最後の改行の後）と其の最初の空白でない字
	idx: int = bisect_left(ends, comment.start)
	head: int = re.compile(r"\s*").match(text, ends[idx - 1] + 1 if idx else 0).end()
	if head >= comment.start or text[head] != "#":
		# 指示の論理行に無いコメントの返戻
		return None
	idx = bisect_left(ends, comment.end)
	# 指示の始まりと論理行の終わり（コメントの終わり以後の，論理行を終える最初の改行）の返戻
	return head, ends[idx] if idx < len(ends) else len(text)

def standalone_comments(roots: list[Node]) -> list[Node]:
	"""独立行のコメント（同じ行の前後にコードの無い物，整形仕様 8.1.1）を原文の順に返す
	ノード数 N・原文の文字数 B に対して O(N+B+C log(B+1))（C はコメント数）
	引数：
		roots: 原文の位置を持つ木
	戻値：
		独立行のコメント
	"""
	source, newlines, comments, code = comment_layout(roots)
	found: list[Node] = []
	for comment in comments:
		line: int = bisect_left(newlines, comment.start)
		line_start: int = newlines[line - 1] + 1 if line else 0
		end_line: int = bisect_left(newlines, comment_notation_end(comment))
		line_end: int = newlines[end_line] if end_line < len(newlines) else len(source)
		before_idx: int = bisect_left(code, comment.start) - 1
		after_idx: int = bisect_left(code, comment.end)
		if (before_idx < 0 or code[before_idx] < line_start) and (after_idx == len(code) or code[after_idx] > line_end):
			found.append(comment)
	# 独立行のコメントの返戻
	return found

def unread_comments(line_before: list[Node], reread_before: list[Node], is_kind_checked: bool = False) -> set[Node]:
	"""比較用の読直が失う入力のコメント（文の区切の補いで除いた行等）を，行境界の読みの木のコメントとして返す
	読み直した原文（空白を除く）に其の原文が行境界の読みより少なく現れる物とし，読直がコメントでない字（ヒアドキュメントの中等）と読む物は原文に残る為に含めない
	種別も照らす時は，行境界の読みで独立行の物の内，読直で独立行の物として其の原文が少なく現れる物（読直が前処理の指示等の中と読む物）も含める
	ノード数 N・原文の文字数 B・コメント数 C に対して最悪 O(N+CB)
	引数：
		line_before: 行境界だけを読んだ入力の木
		reread_before: 比較用に読み直した入力の木
		is_kind_checked: 独立行の物の種別の違いも照らすか
	戻値：
		読直が失うコメント
	"""
	line_comments: list[Node] = [node for node, _, _ in source_leaves(line_before) if is_comment(node.type)]
	kind_lost: set[Node] = set()
	if is_kind_checked:
		reread_standalone: Counter[str] = Counter("".join(node.text.split()) for node in standalone_comments(reread_before))
		line_standalone: list[Node] = standalone_comments(line_before)
		line_counts: Counter[str] = Counter("".join(node.text.split()) for node in line_standalone)
		line_text: str = "".join("".join(root.text for root in line_before).split())
		reread_text: str = "".join("".join(root.text for root in reread_before).split())
		# 読直が同じ原文の儘で独立行のコメントでない所（前処理の指示の中等）に読む物（読直が原文を変えるエスケープ等の物を含めない）
		kind_lost = {
			node for node in line_standalone if reread_standalone[raw := "".join(node.text.split())] < line_counts[raw] and
			reread_text.count(raw) >= line_text.count(raw)
		}
	if sum(is_comment(node.type) for node, _, _ in source_leaves(reread_before)) >= len(line_comments):
		# 読直がコメントを失わない（エスケープ等の読みでコメントを増やす物を含む）入力の返戻
		return kind_lost
	line_source: str = "".join("".join(root.text for root in line_before).split())
	reread_source: str = "".join("".join(root.text for root in reread_before).split())
	# 読直が失うコメントの返戻
	return (
		kind_lost |
		{ node for node in line_comments if reread_source.count(raw := "".join(node.text.split())) < line_source.count(raw) }
	)

def unread_comment_problem(lang: str, line_before: list[Node], reread_before: list[Node], line_after: list[Node]) -> str:
	"""比較用の読直が失う入力のコメント（文の区切の補いで除いた行等）の脱落と改変を，行境界の読みの候補で確かめる（整形仕様 8.6）
	コメントの本文の正規化費用 P・ノード数 N・原文の文字数 B・コメント数 C・コメントの本文の総文字数 L に対して最悪 O(N+P+CB+C(C+L))
	引数：
		lang: 言語キー
		line_before: 行境界だけを読んだ入力の木
		reread_before: 比較用に読み直した入力の木
		line_after: 行境界だけを読んだ候補の木
	戻値：
		保持違反の種類，保存時は空文字列
	"""
	if not (unread := unread_comments(line_before, reread_before)):
		# 読直がコメントを失わない入力の返戻
		return ""
	line_comments: list[Node] = [node for node, _, _ in source_leaves(line_before) if is_comment(node.type)]
	line_keys: list[str] = comment_keys(lang, line_before)
	candidate_keys: list[str] = [key for key in comment_keys(lang, line_after) if key]
	# 本文の在るコメントを，入力と候補で先頭から１度だけ歩いて当てる
	present: list[int] = [idx for idx, key in enumerate(line_keys) if key]
	is_matched: list[bool] = [False] * len(line_keys)
	for first, last, _, _ in comment_matches([line_keys[idx] for idx in present], candidate_keys):
		for idx in present[first:last]:
			is_matched[idx] = True
	# 読直が失うコメントと同じ本文の入力のコメントは，全て候補のコメントに当たる
	lost: set[str] = { key for node, key in zip(line_comments, line_keys) if key and node in unread }
	if any(key in lost and not matched for key, matched in zip(line_keys, is_matched)):
		# 読直が失うコメントの脱落又は改変の返戻
		return "コメント破壊"
	# 読直が失うコメントを候補が保つ場合の返戻
	return ""

def is_line_comment_placeable(lang: str, source: str, start: int, text: str) -> bool:
	"""原文の位置を含む行の前に独立コメントを置けるか（其の行がコメントを字として読む JSX の子等の中に無いか）を確かめる
	原文の文字数 B と再解析費用 P に対して O(B+P)
	引数：
		lang: 言語キー
		source: 候補の原文
		start: 行の中の位置
		text: 置くコメントの原文
	戻値：
		置いた原文がコメントとして読め，置いた事で新しく生じた構文エラー（置く前の候補に無いエラー）の無い時に真
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
		ValueError: パーサーの位置表が不正な場合
		json.JSONDecodeError: パーサーの JSON が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に終了しない場合
	"""
	ext: str = "cpp" if lang == "h" else LANGS[lang][1] if lang in LANGS else ""
	if not ext:
		# 単独で読めない言語（埋込内容等）は置ける物とした真の返戻
		return True
	line_start: int = source.rfind("\n", 0, start) + 1
	placed: str = source[:line_start] + text + "\n" + source[line_start:]
	roots: list[Node] = parse_dump(dump_ast(placed, ext), placed)
	if not any(is_comment(node.type) and node.start == line_start for node, _, _ in source_leaves(roots)):
		# 置いた位置をコメントと読まない時の偽の返戻
		return False
	# エラーの影響は其の保護の範囲に留まる為（整形仕様 5.4），置く前の候補に在るエラーは置けるかの判定に使わない
	def errors(trees: list[Node], shift: int) -> Counter[tuple[str, int, int]]:
		"""木のエラーの種類と範囲（置いた行より後の物は置いた字の分を戻した位置）を数える
		ノード数 N に対して O(N)
		引数：
			trees: 木
			shift: 置いた行より後の位置から戻す字数
		戻値：
			エラーの種類と範囲毎の数
		"""
		found: Counter[tuple[str, int, int]] = Counter()
		pending: list[Node] = list(trees)
		while pending:
			node: Node = pending.pop()
			if node.type in ("ERROR", "MISSING"):
				found[
					node.type,
					node.start - shift * (node.start >= line_start + shift),
					node.end - shift * (node.end >= line_start + shift)
				] += 1
			pending.extend(node.children)
		# エラー毎の数の返戻
		return found
	placed_errors: Counter[tuple[str, int, int]] = errors(roots, len(text) + 1)
	# 置いた事で新しく生じたエラーの無い時の真の返戻
	return not placed_errors or not placed_errors - errors(parse_dump(dump_ast(source, ext), source), 0)

def inline_reading(lang: str, source: str) -> tuple[list[tuple[str, str]], tuple[tuple[str, int], ...], list[bool], tuple|None]:
	"""原文の読み（コメントでないトークンの種類と本文の列，木の形，照合で比べる空白の意味の観測，登録した補助の処理系の構造）を返す
	空白・コメントの有無がトークンの読みを変える位置（演算子の前置・中置・後置，値の区切）は，此等の何れかの違いとして現れる
	原文の文字数 B・ノード数 N と再解析費用 P に対して O(B+N+P)
	引数：
		lang: 言語キー
		source: 原文
	戻値：
		トークンの列，木の形，値の加減算毎の加減算と読むか（`classify` が比べる言語の物），補助の処理系の構造（登録の無い・確認済でない・読めない時は `None`）
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
		ValueError: パーサーの位置表が不正な場合
		json.JSONDecodeError: パーサーの JSON が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に終了しない場合
	"""
	ext: str = parser_ext(lang)
	roots: list[Node] = parse_dump(dump_ast(source, ext), source)
	parser: AuxiliaryParser|None = AUXILIARY_PARSERS.get(lang)
	# 読みの返戻
	return (
		[(node.type, node.text) for node, _, _ in source_leaves(roots) if not is_comment(node.type)],
		preorder_types(roots),
		spaced_sum_readings(lang, roots) if lang in SPACED_SUM_READINGS else [],
		parser.get_structure(source) if parser is not None and parser.is_version_supported() else None
	)

class AuxiliaryUnconfirmed(Exception):
	"""登録した補助の処理系が元の原文の構造を返さず，読みの変化を確かめれない事を表す（補助解析の未確認と理由を持つ）"""

def confirmed_reading(
	lang: str,
	source: str
) -> tuple[list[tuple[str, str]], tuple[tuple[str, int], ...], list[bool], tuple|None]:
	"""置き直しと比べる元の原文の読み (`inline_reading`) を返し，登録した補助の処理系の構造を得れなければ未確認とする
	原文の文字数 B・ノード数 N と再解析費用 P に対して O(B+N+P)
	引数：
		lang: 言語キー
		source: 元の原文
	戻値：
		元の原文の読み
	送出例外：
		AuxiliaryUnconfirmed: 登録した補助の処理系が無い・確認済のバージョンでない・元の原文を読めない場合
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
		ValueError: パーサーの位置表が不正な場合
		json.JSONDecodeError: パーサーの JSON が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に終了しない場合
	"""
	reading: tuple[list[tuple[str, str]], tuple[tuple[str, int], ...], list[bool], tuple|None] = inline_reading(lang, source)
	if (parser := AUXILIARY_PARSERS.get(lang)) is not None and reading[3] is None:
		# 補助の処理系の構造で読みの変化を確かめる言語で，其の構造を得れない未確認の送出
		raise AuxiliaryUnconfirmed(parser.get_unconfirmed(source))
	# 元の原文の読みの返戻
	return reading

def is_inline_comment_placeable(lang: str, source: str, position: int, end: int, text: str) -> bool:
	"""候補の隙間（前後のトークンの間）に文中コメントを置けるかを確かめる（整形仕様 8.6 のパーサーが特定の挿入形を読めない場合）
	置いた原文（コメントと其の両側の半角スペース１つ）が其の位置をコメントと読み，原文の読み (`inline_reading`) を変えない時に置ける
	前のトークンに接した区切記法（本文の無いコメント，整形仕様 5.3.3, 7.1）で始まり空白を持たない隙間は，コメントと空白の挿入で其の境界の表現が変わる為に置けない
	原文の文字数 B・ノード数 N と再解析費用 P に対して O(B+N+P)
	引数：
		lang: 言語キー
		source: 候補の原文
		position: 置く位置（前のトークンの終わり）
		end: 後のトークンの始まり
		text: 置くコメントの原文
	戻値：
		置けば真
	送出例外：
		AuxiliaryUnconfirmed: 登録した補助の処理系が候補の原文の構造を返さない場合
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
		ValueError: パーサーの位置表が不正な場合
		json.JSONDecodeError: パーサーの JSON が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に終了しない場合
	"""
	if re.match(r"/\*\*/", gap := source[position:end]) and not any(char.isspace() for char in gap):
		# 空白を持たない区切記法だけで分けた隙間の偽の返戻
		return False
	placed: str = source[:position] + " " + text + " " + source[position:]
	ext: str = parser_ext(lang)
	# 置いた位置をコメントと読み，原文の読みを変えない時の真の返戻
	return any(
		is_comment(node.type) and node.start == position + 1 for node, _, _ in source_leaves(parse_dump(dump_ast(placed, ext), placed))
	) and confirmed_reading(lang, source) == inline_reading(lang, placed)

def is_inline_comment_boundary(lang: str, source: str, comment: Node) -> bool:
	"""入力の文中コメントが，字に接したコメントを両側の半角スペース１つと共に置き直すと原文の読みが変わる位置に在るかを確かめる（整形仕様 8.6 のパーサーが特定の挿入形を読めない場合）
	コメントを除くとトークンが繋がる境界（１つのトークンの中）の物は，其の境界に元の儘置ける為（整形仕様 5.3.3, 8.5.3，中身の無いコメントを用いない），此の判定で置けない物としない
	原文の文字数 B・ノード数 N と再解析費用 P に対して O(B+N+P)
	引数：
		lang: 言語キー
		source: 入力の原文
		comment: 入力の文中コメント
	戻値：
		置き直すと読みが変われば真
	送出例外：
		AuxiliaryUnconfirmed: 登録した補助の処理系が入力の原文の構造を返さない場合
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
		ValueError: パーサーの位置表が不正な場合
		json.JSONDecodeError: パーサーの JSON が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に終了しない場合
	"""
	is_touching_before: bool = bool(comment.start) and not source[comment.start - 1].isspace()
	is_touching_after: bool = comment.end < len(source) and not source[comment.end].isspace()
	if not is_touching_before and not is_touching_after:
		# 字に接しないコメントは置き直しても空白の有無が変わらない事の返戻
		return False
	spaced: str = (
		source[:comment.start] + " " * is_touching_before + source[comment.start:comment.end] + " " * is_touching_after +
		source[comment.end:]
	)
	# 置き直した原文の読みの違いの有無の返戻
	return confirmed_reading(lang, source) != inline_reading(lang, spaced)

def is_comment_lost(roots: tuple[list[Node], list[Node]], other: tuple[list[Node], list[Node]]) -> bool:
	"""別の読みの木の組が，何方かの側でコメントを失うかを調べる
	ノード数 N に対して O(N)
	引数：
		roots: 入力と候補の木
		other: 同じ原文を別に読んだ入力と候補の木
	戻値：
		何方かの側でコメントの数が違えば真
	"""
	# コメントの数の違いの有無の返戻
	return any(
		sum(is_comment(node.type) for node, _, _ in source_leaves(alternative)) !=
		sum(is_comment(node.type) for node, _, _ in source_leaves(found)) for alternative, found in zip(other, roots)
	)

def transferred_correspondence(
	lang: str,
	roots: tuple[list[Node], list[Node]],
	other: tuple[list[Node], list[Node]]
) -> dict[Node, Node]|None:
	"""コメントでないトークンの本文の列が各側で同じ別の読みの木の組の，意味の比較の対応を，其の一致が定める順の１対１で此の木の組へ移す
	別の読みの対応付けたノードは，同じトークンの区間を覆う此の木のノードへ移す（同じ区間を覆うノードが複数在れば，候補は最も外側の物とする）
	別の読みがコメント（読直が除いた行等）を失い，誤読でトークンの種類だけが違う物も，本文の列が同じなら移す
	ノード数 N と別の読みの意味の比較の費用 S に対して O(N log(N+1)+S)
	引数：
		lang: 言語キー
		roots: 入力と候補の木
		other: 同じ原文を別に読んだ入力と候補の木
	戻値：
		入力のノード毎の候補のノード，本文の列が違うか別の読みの意味の比較が対応を持たなければ `None`
	"""
	leaves: list[list[Node]] = [[node for node, _, _ in source_leaves(found) if not is_comment(node.type)] for found in roots]
	alternative_leaves: list[list[Node]] = [
		[node for node, _, _ in source_leaves(alternative) if not is_comment(node.type)] for alternative in other
	]
	if (
		any([node.text for node in found] != [node.text for node in side] for found, side in zip(alternative_leaves, leaves)) or
		(correspondence := structure_correspondence(lang, *other)) is None
	):
		# 本文の列の違う木の組と，別の読みの意味の比較が対応を持たない木の組の返戻
		return None
	def token_ranges(trees: list[Node], side_leaves: list[Node]) -> dict[Node, tuple[int, int]]:
		"""木のノード毎に，其のノードが覆うコメントでないトークンの区間（最初と最後の番号）を求める
		ノード数 N に対して O(N log(N+1))
		引数：
			trees: 木
			side_leaves: 其の木のコメントでない葉
		戻値：
			トークンを覆うノード毎の区間
		"""
		starts: list[int] = [node.start for node in side_leaves]
		ranges: dict[Node, tuple[int, int]] = {}
		pending: list[Node] = list(trees)
		while pending:
			node: Node = pending.pop()
			if (first := bisect_left(starts, node.start)) < (end := bisect_left(starts, node.end)):
				ranges[node] = first, end - 1
			pending.extend(child for child in node.children if not child.type.startswith("embedded:"))
		# ノード毎の区間の返戻
		return ranges
	original_ranges: dict[Node, tuple[int, int]] = token_ranges(roots[0], leaves[0])
	candidate_ranges: dict[Node, tuple[int, int]] = token_ranges(roots[1], leaves[1])
	# 候補の区間毎の最も外側のノード
	outermost: dict[tuple[int, int], Node] = {}
	for node, span in candidate_ranges.items():
		if span not in outermost or node.start <= outermost[span].start and outermost[span].end <= node.end:
			outermost[span] = node
	alternative_ranges: list[dict[Node, tuple[int, int]]] = [
		token_ranges(alternative, side) for alternative, side in zip(other, alternative_leaves)
	]
	moved: dict[tuple[int, int], Node] = {
		alternative_ranges[0][found]: outermost[span] for found, image in correspondence.items() if found in alternative_ranges[0] and
		(span := alternative_ranges[1].get(image)) is not None and span in outermost
	}
	# 移した対応の返戻
	return { node: moved[span] for node, span in original_ranges.items() if span in moved }

def aligned_runs(left: list[int], right: list[int]) -> list[tuple[bool, int, int, int, int]]:
	"""２つのキーの列を，区間の両側の先頭・末尾の等しい部分と，区間の両側に１度だけ現れるキーの内で順を保つ最長の組をアンカーに揃え，アンカーの間の区間を同じく揃える
	アンカーの得れない区間と続く揃わない区間は１つの区間に纏める（一方の側にだけ在る区間は消えた又は加えた物）
	区間の各側のキー毎の数と位置の和は，アンカーの間の区間の内で最も大きい物へ親の区間の物を引き継いで其の外の要素だけを引き，其の他の区間は数え直す（数え直す区間は親の区間の半分以下）
	列の長さの和 K に対して O(K log(K+1))（各要素を数え直すのは O(log(K+1)) 回で，区間の両側に１度だけ現れるキーはアンカーに為るか両側が別の区間へ分かれる）
	引数：
		left: 入力のキーの列
		right: 候補のキーの列
	戻値：
		等しいか，入力の区間の始まりと終わり，候補の区間の始まりと終わりの列（原文の順）
	"""
	# 区間の側毎のキー毎の数と位置の和，両側に１度だけ現れるキー
	State: TypeAlias = tuple[list[dict[int, int]], list[dict[int, int]], set[int]]
	sequences: tuple[list[int], list[int]] = left, right
	def count(state: State, side: int, first: int, last: int, step: int) -> None:
		"""区間の側の要素を数えに加える（`step` が 1）又は数えから引く（`step` が -1）
		要素の数 E に対して O(E)
		引数：
			state: 区間の数え
			side: 側（０は入力，１は候補）
			first: 要素の始まり
			last: 要素の終わり
			`step`: 加えるか引くか
		"""
		counts, sums, unique = state
		for idx in range(first, last):
			key: int = sequences[side][idx]
			counts[side][key] = counts[side].get(key, 0) + step
			sums[side][key] = sums[side].get(key, 0) + step * idx
			if counts[0].get(key) == 1 and counts[1].get(key) == 1:
				unique.add(key)
			else:
				unique.discard(key)
		# 終了
		return
	def counted(first: int, last: int, start: int, end: int) -> State:
		"""区間の数えを作る
		区間の長さ E に対して O(E)
		引数：
			first: 入力の区間の始まり
			last: 入力の区間の終わり
			start: 候補の区間の始まり
			end: 候補の区間の終わり
		戻値：
			区間の数え
		"""
		state: State = [{}, {}], [{}, {}], set()
		count(state, 0, first, last, 1)
		count(state, 1, start, end, 1)
		# 区間の数えの返戻
		return state
	found: list[tuple[bool, int, int, int, int]] = []
	# 作業の種類（０は揃える区間，１は等しい区間，２は揃わない区間）と区間と揃える区間の数えの作業列（後の物から積む）
	work: list[tuple[int, int, int, int, int, State|None]] = [
		(0, 0, len(left), 0, len(right), counted(0, len(left), 0, len(right)))
	]
	while work:
		kind, first, last, start, end, state = work.pop()
		if first == last and start == end:
			continue
		if kind == 1 or kind == 2 and not (found and not found[-1][0]):
			found.append((kind == 1, first, last, start, end))
			continue
		if kind == 2 or state is None:
			# 続く揃わない区間を纏める
			found[-1] = False, found[-1][1], last, found[-1][3], end
			continue
		head: int = 0
		while first + head < last and start + head < end and left[first + head] == right[start + head]:
			head += 1
		tail: int = 0
		while first + head < last - tail and start + head < end - tail and left[last - tail - 1] == right[end - tail - 1]:
			tail += 1
		low: int = first + head
		high: int = last - tail
		other_low: int = start + head
		other_high: int = end - tail
		for side, outer in (0, ((first, low), (high, last))), (1, ((start, other_low), (other_high, end))):
			for outer_first, outer_last in outer:
				count(state, side, outer_first, outer_last, -1)
		# 区間の両側に１度だけ現れるキーの位置の組（入力の位置の順）
		pairs: list[tuple[int, int]] = sorted((state[1][0][key], state[1][1][key]) for key in state[2])
		# 候補の位置の増える最長の部分列（各長さの最後の位置が最小の物を保ち，前の組を辿る）
		tails: list[int] = []
		tail_pairs: list[int] = []
		links: list[int] = []
		for number, (_, position) in enumerate(pairs):
			length: int = bisect_left(tails, position)
			if length == len(tails):
				tails.append(position)
				tail_pairs.append(number)
			else:
				tails[length] = position
				tail_pairs[length] = number
			links.append(tail_pairs[length - 1] if length else -1)
		anchors: list[tuple[int, int]] = []
		number: int = tail_pairs[-1] if tail_pairs else -1
		while number > -1:
			anchors.append(pairs[number])
			number = links[number]
		anchors.reverse()
		# 先頭の等しい部分・アンカーの間の区間とアンカー（アンカーが無ければ揃わない区間）・末尾の等しい部分を原文の順に並べ，後の物から積む
		pieces: list[tuple[int, int, int, int, int, State|None]] = [(1, first, low, start, other_low, None)]
		gaps: list[tuple[int, int, int, int]] = []
		previous: int = low
		other_previous: int = other_low
		for idx, position in anchors:
			gaps.append((previous, idx, other_previous, position))
			previous, other_previous = idx + 1, position + 1
		gaps.append((previous, high, other_previous, other_high))
		# アンカーの間の最も大きい区間は区間の数えを引き継ぎ，其の外の要素（アンカーと其の他の区間）を引く
		largest: int = max(range(len(gaps)), key=lambda number: gaps[number][1] - gaps[number][0] + gaps[number][3] - gaps[number][2])
		for number, (gap_first, gap_last, gap_start, gap_end) in enumerate(gaps):
			if number != largest:
				count(state, 0, gap_first, gap_last, -1)
				count(state, 1, gap_start, gap_end, -1)
		for idx, position in anchors:
			count(state, 0, idx, idx + 1, -1)
			count(state, 1, position, position + 1, -1)
		for number, (gap_first, gap_last, gap_start, gap_end) in enumerate(gaps):
			if anchors:
				pieces.append(
					(0, gap_first, gap_last, gap_start, gap_end, state if number == largest else counted(gap_first, gap_last, gap_start, gap_end))
				)
			else:
				pieces.append((2, gap_first, gap_last, gap_start, gap_end, None))
			if number < len(anchors):
				pieces.append((1, anchors[number][0], anchors[number][0] + 1, anchors[number][1], anchors[number][1] + 1, None))
		pieces.append((1, high, last, other_high, end, None))
		work.extend(reversed(pieces))
	# 揃えた区間の返戻
	return found

def aligned_correspondence(lang: str, before: list[Node], after: list[Node]) -> tuple[dict[Node, Node], set[Node]]:
	"""意味の比較が木の組の全体で対応を持たない時に，対応を持てない部分を最小の構文に限り，其の外の構文の意味の比較の対応を集める
	兄弟の列を，構文の種類とトークンの本文から下から１度だけ求めたキーの等しい構文をアンカーに順を保って揃え（アンカーの構文は意味の比較で対応付ける），揃わない区間（続く揃わない区間を纏めた物）が両側で同じ数の構文で順に同じ種類なら其の組毎に子の列へ降りて同じく揃える
	其の他の揃わない区間（入力のパーサーの誤読等で構文の分け方が違う物）は，其の区間のトークン（子が本文の全てを覆わない構文を含む）の列を，本文の等しいトークンをアンカーに揃え，揃わない部分は空白と行連結を除いた本文の並びが同じ時だけ位置の揃うトークンを対応付け，其の他のトークンは対応を持てない物とし，一方の側にだけ在る区間は消えた又は加えた物とする（揃えは前後で揃った構文の間の区間に限る）
	ノード数 N と原文の文字数 B に対して，揃えが O(N log(N+1)+B)，意味の比較は互いに重ならない揃った区間毎に１度で，其の費用の和は正規化の費用 O(N+B) に比例する
	引数：
		lang: 言語キー
		before: 入力の木
		after: 候補の木
	戻値：
		入力のノード毎の候補のノードと，対応を持てない区間の入力のトークン
	"""
	matched: dict[Node, Node] = {}
	uncertain: set[Node] = set()
	def parts(nodes: list[Node]) -> list[Node]:
		"""コメントと埋込内容を除いた構文の列を返す
		列の長さ K に対して O(K)
		引数：
			nodes: 構文の列
		戻値：
			コメントと埋込内容を除いた列
		"""
		# コメントでない構文の列の返戻
		return [node for node in nodes if not is_comment(node.type) and not node.type.startswith("embedded:")]
	def compact(node: Node) -> str:
		"""コメント・空白・行連結を除き，引用符の種類を揃えた本文を返す
		部分木のノード数 N と本文の文字数 B に対して O(N+B)
		引数：
			node: 構文
		戻値：
			揃えた本文
		"""
		text: str = node.text
		pending_nodes: list[Node] = list(node.children)
		removed: list[tuple[int, int]] = []
		while pending_nodes:
			part: Node = pending_nodes.pop()
			if is_comment(part.type):
				removed.append((part.start - node.start, part.end - node.start))
			else:
				pending_nodes.extend(part.children)
		for start, end in sorted(removed, reverse=True):
			text = text[:start] + text[end:]
		# 揃えた本文の返戻
		return "".join(re.sub(r"\\\r?\n", "", text).split()).replace("'", "\"")
	# 構文毎の，トークンの単位か（子を持たないトークンと，トークンだけを子に持ち其の子が本文の全てを覆わない構文）とキー（下から１度だけ求める）
	is_unit: dict[Node, bool] = {}
	keys: dict[Node, int] = {}
	for roots in before, after:
		stack: list[tuple[Node, bool]] = [(root, False) for root in parts(roots)]
		while stack:
			node, is_done = stack.pop()
			children: list[Node] = parts(node.children)
			if not is_done:
				stack.append((node, True))
				stack.extend((child, False) for child in children)
				continue
			# 子の外の本文（コメントの子を除く）の字の有無
			cursor: int = node.start
			own: bool = False
			for child in node.children:
				own |= bool(re.sub(r"\\\r?\n", "", node.text[cursor - node.start:child.start - node.start]).split())
				cursor = max(cursor, child.end)
			own |= bool(re.sub(r"\\\r?\n", "", node.text[cursor - node.start:]).split())
			is_unit[node] = not children or own and not any(child.children for child in children)
			keys[node] = hash(("token", compact(node))) if is_unit[node] else hash((node.type, tuple(keys[child] for child in children)))
	def unit_tokens(nodes: list[Node]) -> list[Node]:
		"""構文の列のトークンの単位を原文の順に返す
		部分木のノード数 N に対して O(N)
		引数：
			nodes: 構文の列
		戻値：
			トークンの単位の列
		"""
		found: list[Node] = []
		stack: list[Node] = list(reversed(nodes))
		while stack:
			node: Node = stack.pop()
			if is_unit[node]:
				found.append(node)
			else:
				stack.extend(reversed(parts(node.children)))
		# トークンの単位の列の返戻
		return found
	pending: list[tuple[list[Node], list[Node]]] = [(parts(before), parts(after))]
	while pending:
		left, right = pending.pop()
		for is_equal, first, last, start, end in aligned_runs([keys[node] for node in left], [keys[node] for node in right]):
			if (
				is_equal and is_structure_allowed(lang, left[first:last], right[start:end], ((), ()), ((), ()), matched) or
				not is_equal and (first == last or start == end)
			):
				# 意味の比較が対応付けた区間と，一方の側にだけ在る構文（消えた・加えた物）の区間
				continue
			# 両側で同じ数の構文が順に同じ種類の区間は，其の組毎に子の列へ降りて揃える
			if last - first == end - start and all(
				node.type == other.type and not is_unit[node] and not is_unit[other] for node, other in zip(left[first:last], right[start:end])
			):
				pending.extend((parts(node.children), parts(other.children)) for node, other in zip(left[first:last], right[start:end]))
				continue
			# 其の他の区間のトークンの列は，空白と行連結を除いた本文（引用符の種類を揃えた物）が等しいトークンをアンカーに揃え，揃わない部分は其の本文の並びが両側で同じ時に限り，其の一致が定める位置を含む候補のトークンへ対応付ける（読みの分け方だけが違うトークンの列）
			tokens: list[list[Node]] = [unit_tokens(left[first:last]), unit_tokens(right[start:end])]
			texts: list[list[str]] = [[compact(token) for token in side] for side in tokens]
			for (
				is_same,
				low,
				high,
				other_low,
				other_high
			) in aligned_runs([hash(text) for text in texts[0]], [hash(text) for text in texts[1]]):
				if is_same:
					matched.update(
						(token, other) for token, other in zip(tokens[0][low:high], tokens[1][other_low:other_high]) if token not in matched
					)
					continue
				if low == high or other_low == other_high:
					# 一方の側にだけ在るトークン（消えた・加えた物）
					continue
				# 本文の並びは，トークンの本文（コメントを除く）を繋げた物か，区間の最初のトークンの始まりから最後のトークンの終わり迄の原文（間のコメントを含む，入力のパーサーがコメントとコードの境を読み違えた物も同じ並びに為る）で，何れも空白と行連結を除く
				# 原文の並びは，後のトークン迄の原文の内で両側に共通の部分も含める
				for is_raw in False, True:
					offsets: list[dict[int, Node]] = [{}, {}]
					spelled: list[str] = ["", ""]
					cores: list[int] = [0, 0]
					for side, (part_low, part_high) in enumerate(((low, high), (other_low, other_high))):
						cursor: int = tokens[side][part_low].start
						for token, text in zip(tokens[side][part_low:part_high], texts[side][part_low:part_high]):
							if is_raw:
								spelled[side] += "".join(re.sub(r"\\\r?\n", "", (token.source or "")[cursor:token.start]).split()).replace("'", "\"")
							if text:
								offsets[side].setdefault(len(spelled[side]), token)
							spelled[side] += "".join(re.sub(r"\\\r?\n", "", token.text).split()).replace("'", "\"") if is_raw else text
							cursor = max(cursor, token.end)
						cores[side] = len(spelled[side])
						if is_raw and part_high < len(tokens[side]):
							spelled[side] += (
								"".join(re.sub(r"\\\r?\n", "", (tokens[side][part_high].source or "")[cursor:tokens[side][part_high].start]).split())
								.replace("'", "\"")
							)
					common: int = min(len(spelled[0]), len(spelled[1]))
					if spelled[0][:cores[0]] == spelled[1][:cores[1]] or max(cores) <= common and spelled[0][:common] == spelled[1][:common]:
						break
				else:
					# 何れの並びも違う区間のトークンは対応を持てない物とする
					uncertain.update(leaf for token in tokens[0][low:high] for leaf, _, _ in source_leaves([token]))
					continue
				candidate_offsets: list[int] = sorted(offsets[1])
				for position, token in offsets[0].items():
					if candidate_offsets:
						matched.setdefault(token, offsets[1][candidate_offsets[bisect_right(candidate_offsets, position) - 1]])
	# 揃った構文の対応と，対応を持てない区間の入力のトークンの返戻
	return matched, uncertain

# 意味の比較がノードを対応付けず，揃えた構文の対応も其の位置を定めるトークンの対応を持てない為に，位置を照らせなかったコメント（言語とコメントと候補の頭）
UNCHECKED_POSITIONS: list[str] = []
# 型の本体に置けても，文法がメンバーとせず名前付関数でもない構文（JLS 8.2 の「static initializers, and instance initializers are not members」の静的初期化子，整形仕様 8.1.2 の其れ以外の通常の文）
NON_MEMBER_BODY_DECLARATIONS: frozenset[str] = frozenset({ "static_initializer" })
# 値の葉（文字列・文字・正規表現・テンプレート・ヒアドキュメント・本文・断片）の構文の種類（コメントの記法の字を値の一部として含み得る物）
VALUE_LEAF_TYPES: re.Pattern[str] = re.compile(r"string|char|regex|template|heredoc|content|fragment")

def comment_notation_ranges(lang: str, source: str, roots: list[Node]) -> list[tuple[int, int]]:
	"""原文のコメントの記法の範囲の内，始まりがパーサーのコメントと値の葉（値の構文の直下の本文の葉を含み，補間の式の中は含めない）の外に在る物を求める
	囲形式の範囲は，囲みをネスト出来る言語 (`NESTED_BLOCK_LANGS`) ではネストの深さが０に戻る終端迄，其の他の言語では最初の終端迄とする
	原文の文字数 B・ノード数 N に対して O(B+N log(N+1))
	引数：
		lang: 言語キー
		source: 原文
		roots: 原文の木
	戻値：
		範囲の始まりと終わりの原文順の列
	"""
	# コメントと値の葉の範囲（コメントの記法の始まりを探さない範囲）
	parents: dict[Node, Node] = tree_parents(roots, True)
	blocked: list[tuple[int, int]] = sorted(
		(start, end) for node, start, end in source_leaves(roots) if is_comment(node.type) or VALUE_LEAF_TYPES.search(node.type) or
		node in parents and VALUE_LEAF_TYPES.search(parents[node].type)
	)
	block_starts: list[int] = [start for start, _ in blocked]
	opening: re.Pattern[str] = re.compile(r"//|/\*")
	edge: re.Pattern[str] = re.compile(r"/\*|\*/")
	ranges: list[tuple[int, int]] = []
	position: int = 0
	while (match := opening.search(source, position)) is not None:
		idx: int = bisect_right(block_starts, match.start()) - 1
		if -1 < idx and match.start() < blocked[idx][1]:
			position = blocked[idx][1]
			continue
		if match[0] == "//":
			line_end: int = source.find("\n", match.end())
			end: int = line_end if line_end > -1 else len(source)
		else:
			# 囲みの終端（ネスト出来る言語は深さが０に戻る終端）
			end = -1
			depth: int = 1
			cursor: int = match.end()
			while (found := edge.search(source, cursor)) is not None:
				depth += 1 if found[0] == "/*" and lang in NESTED_BLOCK_LANGS else -1 if found[0] == "*/" else 0
				cursor = found.end()
				if not depth:
					end = cursor
					break
			if end < 0:
				# 閉じない囲みの記号は範囲としない
				position = match.end()
				continue
		ranges.append((match.start(), end))
		position = end
	# 範囲の列の返戻
	return ranges

def replaced_source(source: str, edits: list[tuple[int, int, str]]) -> tuple[str, list[int]]:
	"""原文の重ならない範囲を置き換えた原文と，置き換えた各範囲の新しい始まりを求める
	原文の文字数 B・範囲の数 K に対して O(B+K log(K+1))
	引数：
		source: 原文
		`edits`: 範囲の始まり・終わりと置き換える文字列
	戻値：
		置き換えた原文と，`edits` の順の新しい始まり
	"""
	# 原文順に置き換え，各範囲の新しい始まりを記録する
	order: list[int] = sorted(range(len(edits)), key=lambda idx: edits[idx][0])
	pieces: list[str] = []
	starts: list[int] = [0] * len(edits)
	cursor: int = 0
	length: int = 0
	for idx in order:
		start, end, text = edits[idx]
		pieces.append(source[cursor:start])
		length += start - cursor
		starts[idx] = length
		pieces.append(text)
		length += len(text)
		cursor = end
	pieces.append(source[cursor:])
	# 置き換えた原文と新しい始まりの返戻
	return "".join(pieces), starts

def misread_comment_source(lang: str, roots: list[Node]) -> tuple[str|None, str]:
	"""入力のパーサーがコメントの記法をコードの字として読んだ物（演算子に接したコメント等）を，パーサーがコメントと読む形へ置き直した入力の原文を，入力だけから求める（整形仕様 5.3.1, 8.1.1）
	置き直しは記法の範囲 (`comment_notation_ranges`) の前（囲形式は後も）へ空白を置く形とし，其れでもコメントと読まれない範囲は開始記号の後にも空白を置く（区切空白は本文に数えない，整形仕様 8.5.2）
	段毎に全ての範囲を同時に置き直して１度の解析で読み，コメントと読まれた範囲を採り，採った範囲の置き直しで新たに読める範囲（引用符を文字列の始まりと読んだ誤読の後の物等）は次の段で置き直す
	何れの形でもコメントと読まれない範囲は照らせない物として記録し，其の外の範囲を置き直す
	パーサーの読みを確かめる公式ツールチェーンの補助の処理系を登録した言語で，其の処理系が置き直した原文を元の原文と同じ構造と読む時だけ，其の範囲をコメントとする（整形仕様 1.3）
	原文の文字数 B・ノード数 N・置き直しの連鎖の段の数 S と再解析費用 P に対して O(S(B+N log(N+1)+P))
	引数：
		lang: 言語キー
		roots: 入力の木
	戻値：
		置き直した原文（置き直す範囲が無いか補助の処理系が構造を変えたと読む時は `None`）と，補助の処理系が無い・確認済のバージョンでない・原文を読めない為に置き直した範囲がコメントかを確かめれない時の未確認の理由（確かめた時は空文字列）
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
		ValueError: パーサーの位置表が不正な場合
		json.JSONDecodeError: パーサーの JSON が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に終了しない場合
	"""
	if (parser := AUXILIARY_PARSERS.get(lang)) is None or not roots:
		# パーサーの読みを確かめる処理系の無い言語の返戻
		return None, ""
	ext: str = parser_ext(lang)
	source: str = roots[0].source or "".join(root.text for root in roots)
	spaced: str = source
	current: list[Node] = roots
	remaining: list[tuple[int, int]] = []
	while remaining := comment_notation_ranges(lang, spaced, current):
		accepted: list[tuple[int, int, str]] = []
		for is_inner in False, True:
			# 行形式の開始記号（記号の `/` の連なり）の後の空白は，記号と本文の区切で本文に数えない（整形仕様 8.5.2）
			tried: list[tuple[int, int]] = [(start, end) for start, end in remaining if not is_inner or spaced.startswith("//", start)]
			left: list[tuple[int, int]] = [(start, end) for start, end in remaining if is_inner and not spaced.startswith("//", start)]
			if not tried:
				break
			edits: list[tuple[int, int, str]] = [
				(
					start,
					end,
					" " + (re.sub(r"^/+", r"\g<0> ", spaced[start:end]) if is_inner else spaced[start:end]) +
					("" if spaced.startswith("//", start) else " ")
				) for start, end in tried
			]
			trial, starts = replaced_source(spaced, accepted + edits)
			comment_texts: dict[int, str] = {
				node.start: node.text.rstrip() for node, _, _ in source_leaves(parse_dump(dump_ast(trial, ext), trial)) if is_comment(node.type)
			}
			for (start, end), edit, new_start in zip(tried, edits, starts[len(accepted):]):
				if comment_texts.get(new_start + 1) == edit[2].strip():
					accepted.append(edit)
				else:
					left.append((start, end))
			remaining = left
			if not remaining:
				break
		if not accepted:
			break
		# 採った範囲だけを置き直した原文を次の段の原文とし，其の原文でも全てがコメントと読まれる時だけ進める（読まれない物は照らせない物とし，置き直しを繰り返さない）
		accepted_source, accepted_starts = replaced_source(spaced, accepted)
		accepted_roots: list[Node] = parse_dump(dump_ast(accepted_source, ext), accepted_source)
		comment_texts = { node.start: node.text.rstrip() for node, _, _ in source_leaves(accepted_roots) if is_comment(node.type) }
		if any(comment_texts.get(start + 1) != edit[2].strip() for start, edit in zip(accepted_starts, accepted)):
			remaining = comment_notation_ranges(lang, spaced, current)
			break
		spaced, current = accepted_source, accepted_roots
	for start, end in remaining:
		# パーサーが何れの形でもコメントと読まない範囲の記録
		UNCHECKED_POSITIONS.append(lang + ": " + spaced[start:end][:40] + " | " + source[:40])
	if spaced == source:
		# 置き直す範囲の無い原文の返戻
		return None, ""
	if not parser.is_version_supported() or (structure := parser.get_structure(source)) is None:
		# 置き直した範囲がコメントかを確かめれない原文と未確認の理由の返戻
		return spaced, parser.get_unconfirmed(source)
	if parser.get_structure(spaced) != structure:
		UNCHECKED_POSITIONS.append(lang + ": " + "補助の処理系が置き直した原文を別の構造と読む" + " | " + source[:40])
		# 補助の処理系が構造を変えたと読む置き直しの返戻
		return None, ""
	# 補助の処理系が同じ構造と読む置き直した原文の返戻
	return spaced, ""

def stacked_comment_starts(roots: list[Node], source_newlines: list[int], line_source: str|None = None) -> set[int]:
	"""積んだ記号を論理行の区切として読む行末コメント（前に同じ行のコードが在り，終端の後に同じ行のコードが無い物）の始まりを求める（整形仕様 8.1.1, 8.5.5）
	独立コメント（同じ行の前にコメントだけが在る物を含む）と，終端の後に同じ行のコードが続く文中コメントの ` // ` は本文とする
	同じ行の前のコードの有無は，解析したコメントを読み飛ばして判定する（整形仕様 8.1.1）
	ノード数 N・原文の文字数 B・コメント数 C・読直の字の増減 W に対して O(N+B+C(W+log(B+1)))
	引数：
		roots: 原文の位置を持つ構文木
		source_newlines: 木の原文の改行の位置（`comment_layout` が求めた物）
		line_source: 与えた時は，コメントの前の字を，此の原文（比較用に読み直す前の原文）で同じ本文が読直の字の増減の範囲に在る位置で読む
	戻値：
		行末コメントの始まり
	"""
	source: str = roots[0].source or roots[0].text if roots else ""
	text: str = line_source if line_source is not None else source
	# 読直が字を加え・除いた量（同じコメントの位置の差の上限）
	width: int = abs(len(text) - len(source))
	leaves: list[tuple[Node, int, int]] = source_leaves(roots)
	# 文中でないコメントと，其の前の字を読む原文と其の原文での位置
	placed: list[tuple[Node, str, int]] = []
	# 原文毎の，読み飛ばすコメントの字のマーカー（コメントの字の位置は１）
	masks: dict[int, bytearray] = { id(source): bytearray(len(source)), id(text): bytearray(len(text)) }
	following: int = len(source)
	for comment, _, _ in reversed(leaves):
		if not is_comment(comment.type):
			# PHP の同じ行の `?>` はコードの行の終端とする（整形仕様 8.1.1）
			following = comment.start if comment.type != "php_end_tag" else len(source)
			continue
		position: int = text.find(comment.text, max(0, comment.start - width), comment.start + width + len(comment.text))
		masks[id(source)][comment.start:comment.end] = b"\1" * (comment.end - comment.start)
		if text is not source and position > -1:
			masks[id(text)][position:position + len(comment.text)] = b"\1" * len(comment.text)
		end_line: int = bisect_left(source_newlines, comment_notation_end(comment))
		if following < (source_newlines[end_line] if end_line < len(source_newlines) else len(source)):
			# 終端の後に同じ行のコードが続く文中コメント
			continue
		# 読み直す前の原文に同じ本文の無いコメントは，木の原文で読む
		placed.append((comment, text, position) if position > -1 else (comment, source, comment.start))
	# 原文毎の，改行の位置と，コメントの範囲の外の空白でない字の位置（原文毎に１度だけ求める）
	layouts: dict[int, tuple[list[int], list[int]]] = {}
	for owner in source, text:
		if id(owner) not in layouts:
			mask: bytearray = masks[id(owner)]
			layouts[id(owner)] = (
				source_newlines if owner is source else [idx for idx, char in enumerate(owner) if char == "\n"],
				[idx for idx, char in enumerate(owner) if not mask[idx] and char not in " \t\f\v\ufeff\n"]
			)
	starts: set[int] = set()
	for comment, text_at, position in placed:
		# 行の始まりから此のコメント迄の，コメントの範囲（前の行から続く物を含む）の外の字の有無
		newlines, code = layouts[id(text_at)]
		line: int = bisect_left(newlines, position)
		code_idx: int = bisect_left(code, position) - 1
		if code_idx > -1 and code[code_idx] > (newlines[line - 1] if line else -1):
			starts.add(comment.start)
	# 行末コメントの始まりの返戻
	return starts

# 定義と兄弟のノードに為る前置の属性（整形仕様 8.4.3 の説明対象の始まり）
DOC_LEAD_ATTRIBUTES: frozenset[str] = frozenset(("attribute_item", "decorator"))

def doc_attachment_tree(lang: str, roots: list[Node]) -> tuple[list[Node], list[int], dict[Node, Node], dict[int, list[int]]]:
	"""ドキュメントの記法のコメントが説明対象へ所属するかの判定に使う，コメントでない葉・其の開始位置・親・関数の終わり毎の開始位置を求める
	ノード数 N に対して O(N log(N+1))
	引数：
		lang: 言語キー
		roots: 原文の位置を持つ木
	戻値：
		コメントでない葉，其の開始位置，ノード毎の親（埋込の子を除く），関数の終わり毎の其の関数の開始位置
	"""
	# 葉・親・関数の終わりの収集
	functions: frozenset[str] = frozenset(TRANSFORM_FUNCTIONS.get(lang, set())) | TRANSFORM_ANONYMOUS_FUNCTIONS
	leaves: list[Node] = [node for node, _, _ in source_leaves(roots) if not is_comment(node.type)]
	parents: dict[Node, Node] = {}
	function_ends: dict[int, list[int]] = {}
	pending: list[Node] = list(roots)
	while pending:
		node: Node = pending.pop()
		if node.type in functions and node.type not in NON_MEMBER_BODY_DECLARATIONS:
			function_ends.setdefault(node.end, []).append(node.start)
		for child in node.children:
			if not child.type.startswith("embedded:"):
				parents[child] = node
				pending.append(child)
	# 判定の材料の返戻
	return leaves, [node.start for node in leaves], parents, function_ends

def doc_attachment(
	lang: str,
	comment: Node,
	tree: tuple[list[Node], list[int], dict[Node, Node], dict[int, list[int]]]
) -> tuple[bool, bool]:
	"""コメントが関数の定義の前に在るかと，ドキュメントの記法なら説明対象へ所属して記法を保つか（製品が通常コメントへ変えないか）を返す（整形仕様 8.1.2, 8.4.3, 8.6）
	木の深さ D・各段の子の数 C・葉の数 L に対して O(DC+log(L+1))
	引数：
		lang: 言語キー
		comment: コメント（原文の位置を持つ物）
		tree: `doc_attachment_tree` の結果
	戻値：
		関数の定義の前のコメントか，ドキュメントの記法として説明対象へ所属するか
	"""
	# 判定の材料の読取
	leaves: list[Node]
	leaf_starts: list[int]
	parents: dict[Node, Node]
	function_ends: dict[int, list[int]]
	leaves, leaf_starts, parents, function_ends = tree
	functions: frozenset[str] = frozenset(TRANSFORM_FUNCTIONS.get(lang, set())) | TRANSFORM_ANONYMOUS_FUNCTIONS
	declarations: frozenset[str] = DOC_DEFINITIONS | DOC_DEFINITION_EXTRAS.get(lang, frozenset())
	# コメントの後から始まる構文が関数の定義か，其れで終わるラッパー（`template`・装飾子・`export` 等）なら，其の定義の前のコメント
	leaf_idx: int = bisect_left(leaf_starts, comment.end)
	while leaf_idx < len(leaves):
		# 説明対象は前置の属性を含む為，属性の後の構文で判定する（整形仕様 8.4.3）
		lead: Node|None = parents.get(leaves[leaf_idx])
		if lead is None or lead.type not in DOC_LEAD_ATTRIBUTES or lead.start < comment.end:
			break
		leaf_idx = bisect_left(leaf_starts, lead.end)
	outer: Node|None = leaves[leaf_idx] if leaf_idx < len(leaves) else None
	is_attached: bool = False
	while outer is not None:
		is_attached |= outer.type in functions and outer.type not in NON_MEMBER_BODY_DECLARATIONS
		if (parent := parents.get(outer)) is None or parent.start < comment.end:
			break
		outer = parent
	is_attached |= outer is not None and any(start >= outer.start for start in function_ends.get(outer.end, []))
	# 定義・型・メンバー・宣言へ所属するドキュメントは記法を保つ（整形仕様 8.1.2，8.6）
	# 説明対象の無い物（後に続く構文が無く，囲む構文の閉じの前に在る物を含む）と，関数の本体の中の文・根の直下の宣言でない文（通常の文）に付いたドキュメントの記法は通常コメントとして扱う
	is_recognized: bool = is_attached
	is_closing: bool = (
		outer is not None and outer.kind == "U" and (enclosing := parents.get(outer)) is not None and enclosing.end == outer.end
	)
	if not is_attached and outer is not None and not is_closing:
		ancestor: Node|None = parents.get(outer)
		is_statement: bool = ancestor is None or ancestor not in parents
		# 関数の見出の中の物（仮引数等の宣言の部分）は，関数の本体の中の文に当たらない
		inner: Node = outer
		while ancestor is not None and not (
			ancestor.type in functions and (
				inner.type in TRANSFORM_BODIES or inner.field == "body" or ancestor.type in TRANSFORM_ANONYMOUS_FUNCTIONS or
				any(child.type in TRANSFORM_BODIES and child.start <= comment.start for child in ancestor.children)
			)
		):
			inner, ancestor = ancestor, parents.get(ancestor)
		# 宣言を包む文（`export` 等）の物も宣言へ所属し，型の本体の直下の本体の構文其の物（文法がメンバーとしない初期化子の `{…}`）は文と同じく通常の文とする
		# 文法がメンバーの宣言とする構文（`init {…}` の初期化子等）は，本体を子に持っても型・メンバーへ所属し，文法がメンバーとしない構文（静的初期化子）は通常の文とする（整形仕様 8.1.2）
		is_recognized = ancestor is None and (
			outer.type in declarations or any(child.type in declarations for child in outer.children) or
			not is_statement and outer.type not in TRANSFORM_BODIES and outer.type not in NON_MEMBER_BODY_DECLARATIONS
		)
	# 所属の判定の返戻
	return is_attached, is_recognized

def standalone_comment_problem(
	lang: str,
	before: list[Node],
	after: list[Node],
	original: list[Node]|None = None,
	alternate: Callable[[], tuple[list[Node], list[Node]]]|None = None,
	should_check_text: bool = True,
	focus: set[Node]|None = None,
	is_respaced: bool = False,
	line_sources: tuple[str, str]|None = None,
	exempted: list[str]|None = None
) -> str:
	"""通常コメントの本文と種別，独立した通常コメントと後続のコードの順を照合する（整形仕様 8.1.2, 8.2, 8.3, 8.4.4, 8.5.4, 8.6）
	本文は文区切・句読点の正規化（整形仕様 8.3）で論理行の分け方と句読点が変わる為，其れ等を除いた字の並びで照合する
	通常コメントは種別を保ち，関数の定義へ統合する物（整形仕様 8.4.4）の他はドキュメントの記法へ変えない
	通常コメントを除けるのは置ける位置が無い時（整形仕様 8.6 の消滅した内部のアンカー）だけで，其の他の脱落を拒む
	独立コメントは，意味の比較が対応付けた後続境界のトークンの在る候補のコード行の直前へ置く
	ノード数 N・原文の文字数 B・コメントの本文の正規化費用 P・コメント数 C・コメントの本文の総文字数 L・意味の比較の費用 S・後続境界の行の前にコメントを置けるかを確かめる再解析と入力のパーサーがコードの字として読んだコメントを置き直す再解析の費用の総和 R・木の深さ D に対して最悪 O(N log(N+1)+B+P+C(C+L+D)+S+R)
	引数：
		lang: 言語キー
		before: 入力の木（言語の行境界と Unicode のエスケープを読んだ比較用の木）
		after: 候補の木
		original: 比較用に読み直す前の入力の木（読直で本文の変わるコメントも，候補の本文の出所とする）
		alternate: 此の木の組で意味の比較がノードを対応付けない時に，独立コメントの位置を照らす別の読みの木の組を返す関数
		should_check_text: 本文・種別・順を照らすか（偽なら独立コメントの位置と脱落だけを照らす）
		focus: 与えた時は，位置を照らす入力のコメントを此れ等に限る（比較用の読直が失うコメントだけを行境界の読みで照らす時）
		is_respaced: 入力の木が，パーサーがコードの字として読んだコメントを置き直した原文の木か
		line_sources: 与えた時は，入力と候補の積んだ記号で分けるかを，比較用に読み直す前の此れ等の原文で決める（読直が空白へ置き換えた字（空の前処理の指示等）の後のコメントも，原文の行の読みで分ける）
		`exempted`: 位置の照合が行コメントの後に積めない物として除いた行末コメントの本文を書き加える先（別の読みで照らす時に呼出元と共有する）
	戻値：
		保持違反の種類，保存時は空文字列（置き直した範囲がコメントかを補助の処理系で確かめれず，其の外の照合を満たす時は未確認と理由）
	"""
	# 埋込内容は其の言語の木として同じ照合を行う
	embedded: list[list[Node]] = [
		[node for node, _, _ in source_leaves(roots) if node.type.startswith("embedded:")] for roots in (before, after)
	]
	for embedded_input, embedded_candidate in zip(*embedded):
		if embedded_input.type == embedded_candidate.type and (
			problem := standalone_comment_problem(
				embedded_input.type.split(":", 1)[1],
				embedded_input.children,
				embedded_candidate.children
			)
		):
			# 埋込内容の通常コメントの破壊の返戻
			return problem
	if lang == "html":
		# ドキュメントの内容として別に照合する HTML のコメント（整形仕様 5.6）の返戻
		return ""
	# 入力のパーサーがコードの字として読んだコメントは，入力だけから其の範囲をコメントと読む原文を求め，其の木で本文・種別・位置を照らす（候補の読みに依らない）
	# 置き直した範囲がコメントかを補助の処理系で確かめれない時も置き直した木で最後迄照らし，拒む結果は其の儘拒み，満たす時だけ未確認とする（範囲がコメントでもコードでも，除去・本文の改変・他のコメントの脱落は保存でない）
	if focus is None and not is_respaced:
		spaced, unconfirmed = misread_comment_source(lang, before)
		if spaced is not None:
			ext: str = parser_ext(lang)
			# 置き直した入力の木で照らした結果又は未確認の返戻
			return standalone_comment_problem(
				lang,
				parse_dump(dump_ast(spaced, ext), spaced),
				after,
				original,
				None,
				should_check_text,
				None,
				True
			) or unconfirmed
	functions: frozenset[str] = frozenset(TRANSFORM_FUNCTIONS.get(lang, set())) | TRANSFORM_ANONYMOUS_FUNCTIONS
	directive: re.Pattern[str]|None = DIRECTIVE_NOTATIONS.get(lang)
	# 側毎の，除けない通常コメント・候補の通常コメント・定義の前に無いドキュメント・全ての通常コメント・全てのコメントの本文の字・同義の綴りを揃えた全てのコメントの本文の字
	required: Counter[str] = Counter()
	# 位置を照らす除けない行末コメントの本文の字（位置の照合の後に，積めない物として除いた物を除いて脱落を照らす）
	deferred: Counter[str] = Counter()
	# 位置の照合が行コメントの後に積めない物として除いた行末コメントの本文
	unstacked: list[str] = exempted if exempted is not None else []
	candidate_plain: Counter[str] = Counter()
	loose: Counter[str] = Counter()
	input_plain: Counter[str] = Counter()
	comment_chars: list[Counter[str]] = []
	unified_chars: list[Counter[str]] = []
	# 候補の独立した通常コメントの本文の並び
	candidate_sequence: list[str] = []
	# 側毎の，独立したコメントの本文と其のコメントと除けない物か通常コメントか（原文の順），コメントでない葉，親，原文
	standalone: list[list[tuple[str, Node, bool, bool]]] = [[], []]
	# 側毎の，行末・文中の通常コメントの本文と其のコメントと除けない物か文中の物か（原文の順，整形仕様 8.1.1 の位置の分類）
	inline: list[list[tuple[str, Node, bool, bool]]] = [[], []]
	side_leaves: list[list[Node]] = []
	side_parents: list[dict[Node, Node]] = []
	# 側毎の，ドキュメントの記法の所属の判定の材料
	side_trees: list[tuple[list[Node], list[int], dict[Node, Node], dict[int, list[int]]]] = []
	side_sources: list[str] = []
	# 側毎の，原文の改行の位置とコメントと空白を除いたコードの位置
	side_layouts: list[tuple[list[int], list[int]]] = []
	# 側毎のコメントを伏せた原文と其の値の葉も伏せた原文，コメントの原文（空白を除く）
	free_texts: list[tuple[str, str]] = []
	raw_comments: tuple[set[str], set[str]] = set(), set()
	# 候補の説明へ当てて居ない，入力の定義の前に無いドキュメントの説明の無い項目
	unattached_items: Counter[str] = Counter()
	# 側毎の，原文の先頭の `#!` が関数の定義の前に在るか（`#!` が無ければ `None`）
	hash_bangs: list[bool|None] = [None, None, None]
	side_sequences: list[list[tuple[int, str]]] = []
	# 候補の PHP のタグ毎の，独立コメントを置ける行を持たない配置か
	flat_tags: list[bool] = []
	if lang == "php":
		_, candidate_newlines, _, candidate_code = comment_layout(after)
		flat_tags = flat_tag_regions(
			[node for node, _, _ in source_leaves(after) if not is_comment(node.type)],
			candidate_newlines,
			candidate_code,
			required_breaks(lang, after)
		)
	for side, roots in enumerate((before, after, original) if original is not None else (before, after)):
		source, newlines, comments, code = comment_layout(roots)
		# 積んだ記号で分けるコメントの始まり
		split_starts: set[int] = (
			stacked_comment_starts(roots, newlines, line_sources[side] if line_sources is not None and side < 2 else None)
		)
		all_leaves: list[tuple[Node, int, int]] = source_leaves(roots)
		tree: tuple[list[Node], list[int], dict[Node, Node], dict[int, list[int]]] = doc_attachment_tree(lang, roots)
		leaves: list[Node]
		leaf_starts: list[int]
		parents: dict[Node, Node]
		leaves, leaf_starts, parents, _ = tree
		# PHP の閉タグ（整形仕様 8.1.1 の `?>`）の始まり
		end_tags: set[int] = end_tag_starts(leaves)
		# PHP の開始タグの始まり（タグの数と順は整形で変わらない為，候補のタグと順で対応付ける，整形仕様 5.6）
		tag_starts: list[int] = [node.start for node in leaves if node.type == "php_tag"]
		# コメントと，文字列・文字・正規表現等の値の葉を伏せた原文（パーサーがコメントを葉の字等として読んだ物を探す）
		free: list[str] = list(source)
		masked: list[str] = list(source)
		for node, start, end in all_leaves:
			if is_comment(node.type):
				free[start:end] = [" "] * (end - start)
				masked[start:end] = [" "] * (end - start)
				raw_comments[min(side, 1)].add("".join(node.text.split()))
			elif VALUE_LEAF_TYPES.search(node.type):
				masked[start:end] = [" "] * (end - start)
		free_texts.append(("".join(free), "".join(masked)))
		everything: Counter[str] = Counter()
		unified: Counter[str] = Counter()
		sequence: list[tuple[int, str]] = []
		for comment in comments:
			is_doc: bool = is_doc_notation(lang, comment.text)
			# 説明対象の無いドキュメントの記法は製品が通常コメントへ変え，タグを読まない（整形仕様 8.3.3, 8.3.4, 8.4.3）
			attachment: tuple[bool, bool] = doc_attachment(lang, comment, tree)
			# 積んだ記号（整形仕様 8.5.5）は行末コメントの論理行の区切で，独立コメント（行の始まりから空白だけを挟む物）の ` // ` は本文とする
			is_line_end: bool = comment.start in split_starts
			# 前処理の指示の中のコメントの行連結（物理行の終わりのバックスラッシュ）は，指示の論理行を続ける記号で本文の字でない（整形仕様 5.2）
			# 原文の先頭の `#!`（整形仕様 4.2 の `HashBangLine`）は記号の後が本文
			is_hash_bang: bool = comment.text.startswith("#!") and not bisect_left(newlines, comment.start)
			if is_hash_bang:
				hash_bangs[side] = attachment[0]
			body: str = (
				comment.text[2:].lstrip(" \t") if
				is_hash_bang else
				re.sub(r"(?m)\\[ \t]*\r?$", "", node_doc_body(lang, comment, is_line_end)) if
				directive_span(lang, comment) is not None else
				node_doc_body(lang, comment, is_line_end)
			)
			if comment.text.startswith(("//", "#")):
				# 行形式のコメントは，言語が行の終わりと読む CR の前迄とする（整形仕様 5.1）
				body = body.split("\r", 1)[0]
			# ディレクティブ記法の記号は論理行毎に保つ為（整形仕様 8.5），積んだ各論理行の頭の記号を本文に数えない
			if directive is not None:
				body = " ".join(
					piece[match.end():] if (match := directive.match(piece)) is not None else piece for piece in re.split(r"[ \t]+(?=//)", body)
				)
			# メンバーのドキュメントの記号の頭の `<` と積んだ其の記号 (`///<`, `//!<`) は記号で，本文に数えない（整形仕様 8.5.5，C# の XML の形式とディレクティブ記法の `<` は要素の始まり）
			body = re.sub(
				r"[ \t]+//[/!]<",
				"\n",
				re.sub(r"^\s*<", "", body) if
				lang != "csharp" and re.match(r"(?:///|//!|/\*\*|/\*!)<", comment.text) and
				(directive is None or directive.match(comment.text) is None) else
				body
			)
			lines: tuple[str, ...] = doc_description(body, lang if is_doc else "", is_document=is_doc and attachment[1])
			# ドキュメントの同義の記法は同期するドキュメントの規約の綴りへ揃える為（整形仕様 8.5.2），入力は項目の先頭のタグを揃えた読みも持つ
			# 通常コメントへ変えたドキュメントは本文を変えない為（整形仕様 8.4.3），揃えた読みは候補でドキュメントの儘の物とだけ照らす
			# 大文字・小文字を区別しない形式の照合用の小文字化は本文の字に含めず，同義の綴りを替えた行だけを読み替える
			# 項目の頭のタグは，説明の正規化（和欧間の空白の除去等）の前の物理行の頭で揃える
			unified_lines: tuple[str, ...] = (
				doc_description("\n".join(doc_unified_head(lang, line) for line in body.split("\n")), lang, is_document=attachment[1]) if
				is_doc and side != 1 else
				lines
			)
			# 論理行の終わりの `//` は，後に空白が在るか（積んだ記号）で読みが分かれる為（probe71 の J1），何方の読みでも本文に数えない
			# 行形式の空白の後の積んだ記号（整形仕様 8.5.5）は論理行の区切で，本文に数えない
			stacked: str = (
				r"(?!)" if
				not is_line_end else
				r"[ \t]+//(?=[ \t])" if comment.text.startswith("//") else r"[ \t]+#(?=[ \t])" if comment.text.startswith("#") else r"(?!)"
			)
			key: str = comment_text_key("".join(re.sub(stacked, "", re.sub(r"[ \t]*//[ \t]*$", "", line)) for line in lines))
			unified_key: str = comment_text_key("".join(re.sub(r"[ \t]*//[ \t]*$", "", line) for line in unified_lines))
			sequence.append((comment.start, key))
			# 補完の骨格（説明の無い項目）は，説明の正規化（和欧間の空白の除去等）の前の物理行で除く
			fleshed_parts: list[str] = []
			for part in body.split("\n"):
				if is_doc_skeleton(part.strip()):
					# 定義の前に無いドキュメントは項目を補わない為，入力に同じ項目の在る物を本文の字に数える
					item: str = doc_unified_head(lang, part).strip()
					if not side and is_doc and not attachment[0]:
						unattached_items[item] += 1
					if side != 1 or attachment[0] or not unattached_items[item]:
						continue
					unattached_items[item] -= 1
				fleshed_parts.append(part)
			fleshed: str = (
				comment_text_key("".join(doc_description("\n".join(fleshed_parts), lang, is_document=attachment[1]))) if is_doc else key
			)
			# 候補の補完の骨格は入力に無い字で，脱落した字の出所に数えない
			everything.update(fleshed if side == 1 else key)
			unified.update(unified_key)
			if side == 2:
				continue
			# 位置を照らす入力のコメントを限る時も，其の他の入力のコメントは候補のコメントへ当てる為に並びに含める（除けない物とせず位置も照らさない）
			is_focused: bool = bool(side) or focus is None or comment in focus
			# コメントの後の最初のコードの葉
			leaf_idx: int = bisect_left(leaf_starts, comment.end)
			is_attached: bool
			is_recognized: bool
			is_attached, is_recognized = attachment
			is_recognized = is_doc and is_recognized
			line: int = bisect_left(newlines, comment.start)
			line_start: int = newlines[line - 1] + 1 if line else 0
			end_line: int = bisect_left(newlines, comment_notation_end(comment))
			line_end: int = newlines[end_line] if end_line < len(newlines) else len(source)
			before_idx: int = bisect_left(code, comment.start) - 1
			after_idx: int = bisect_left(code, comment.end)
			is_standalone: bool = (
				(before_idx < 0 or code[before_idx] < line_start) and (after_idx == len(code) or code[after_idx] > line_end)
			)
			# 定義の前のコメントとして扱うのは独立行の物だけで，行末・文中の物は通常コメントとする（整形仕様 8.1.1，8.4.4）
			if is_doc or is_attached and is_standalone:
				if not side and is_doc and not is_attached:
					# 定義の前に無いドキュメントの記法は通常コメントとして扱い（整形仕様 8.1.2），揃えた読みと揃えない読みに共通の字の脱落を拒む
					required.update(Counter(key) & Counter(unified_key))
				if side and is_doc and not is_attached:
					# 補完の骨格（説明の無い項目）は入力に無くて良い
					loose.update(fleshed)
				if is_standalone:
					# 定義の前の通常コメントは，ドキュメントへ統合（整形仕様 8.4.4）しない物も同じく後続境界の行の前に置く
					# ドキュメントは通常コメントへ変わり得る（整形仕様 8.4.3）為，当てる並びに含める
					# 入力のドキュメントは補完の骨格（説明の無い項目）を除いた本文で当て，候補のドキュメントは統合した通常コメントの本文（説明の無い項目の形の物を含む）を含む全ての本文で当てる
					# 通常コメントとして扱う入力のドキュメントの記法は，通常の独立コメントと同じく除けない物とし，後続境界の行の前に置く（整形仕様 8.1.2，8.5.4）
					is_ordinary: bool = not side and is_doc and not is_recognized
					# 其の本文は項目を読まずに字を保つ為，説明の無い項目も含める（整形仕様 8.1.2）
					standalone[side].append(
						(key if side or is_ordinary else fleshed, comment, is_ordinary and is_focused, not is_doc or is_ordinary)
					)
				continue
			# 終端の後に同じ行のコードが続く（文中の）物か（整形仕様 8.1.1）
			is_middle: bool = is_code_followed(newlines, code, end_tags, comment)
			if side:
				candidate_plain.update(key)
			else:
				input_plain.update(key)
				# 除き得るのは整形仕様 8.6 の表の状況だけとする
				# 消滅した内部のアンカー：後続のトークンが正規化で消える空文の文中コメント
				anchor: Node|None = leaves[leaf_idx] if leaf_idx < len(leaves) else None
				is_vanishing: bool = (
					anchor is not None and any("empty" in node.type for node in (anchor, parents.get(anchor)) if node is not None)
				)
				# 文の終わりの無い行末コメント：同じ行のコードが除かれる区切だけで，アンカーと為る前のコードも無い物と，文の終わりの直後が原文の儘保つデータで，行末がデータの中に為る物（整形仕様 5.6）
				# 次の行が空文等の `;` でも，同じ行か前にコードの在る物は其の行末に置ける
				following_idx: int = leaf_idx
				while following_idx < len(leaves) and leaves[following_idx].text == ";":
					following_idx += 1
				is_unterminated: bool = not is_standalone and not is_middle and (
					line_end_anchor(leaves, leaf_starts, parents, comment) < 0 or
					following_idx < len(leaves) and leaves[following_idx].type == "protected_php_tail"
				)
				# PHP の地の文：必ず改行する境界を持たず，中のコードが開始タグの行だけに在るタグは，中にコードの行が無く，独立コメントを置ける行を持たない（`?>` と同じ行の其の前へ置くのは行末コメントに限る）
				region: int = bisect_left(tag_starts, comment.start) - 1
				is_flat: bool = is_standalone and -1 < region < len(flat_tags) and flat_tags[region]
				is_required: bool = not (is_unterminated or is_flat or is_middle and is_vanishing)
				# 行コメントの後の複数行コメント：位置を照らす行末の物を除けるかは，候補で入力の前のコメントを当てた行コメントの後へ積むかで決まる為，本文の字の照合に数えず，意味の比較の対応で位置を照らす時に決める（整形仕様 8.5.5，8.6）
				if is_required:
					(required if is_standalone or is_middle or not is_focused else deferred).update(key)
			if not is_standalone and key:
				inline[side].append((key, comment, not side and is_required and is_focused, is_middle))
			if is_standalone:
				# 定義の見出の中の物（整形仕様 8.4.5）はドキュメントへ統合し得る
				# 見出の中かは，アンカー（後続境界のトークン）が定義の見出の中（本体より前）に在るかで決める（整形仕様 8.4.3，パーサーが本体の最初の文の前のコメントを本体の外に置く物を含む）
				owner: Node|None = parents.get(comment)
				while owner is not None and owner.type not in functions:
					owner = parents.get(owner)
				header_anchor: Node|None = leaves[leaf_idx] if leaf_idx < len(leaves) else None
				is_header: bool = (
					owner is not None and header_anchor is not None and header_anchor.start < owner.end and
					not any(child.type in TRANSFORM_BODIES and child.start <= header_anchor.start for child in owner.children)
				)
				standalone[side].append((key, comment, not side and is_required and not is_header and is_focused, True))
				if side:
					candidate_sequence.append(key)
		comment_chars.append(everything)
		unified_chars.append(unified)
		side_sequences.append(sequence)
		side_leaves.append(leaves)
		side_trees.append(tree)
		side_parents.append(parents)
		side_sources.append(source)
		side_layouts.append((newlines, code))
	if should_check_text and hash_bangs[0] is False and hash_bangs[1] is None:
		# 定義の説明へ統合する物でない `#!` の，記号の変更又は脱落の返戻
		return "コメント破壊"
	# 一方の側のコメントの原文が他方の側のコメントの外に其の儘在れば，他方のパーサーが其のコメントをコードの字として読んだ物とする
	# 他方の側のコメントの外に在るコメントの記法の範囲は，其の側のパーサーがコメントを字として読んだ物とし，其の本文を其の側のコメントに数える
	# 候補の値の葉の中の物は，其の原文（空白を除く）が入力でコメントに為り，入力のコメントの外に無い時だけとする（文字列の中の同じ字をコメントに数えない）
	# 入力の値の葉の中の物は数えない（入力のコメントは候補に依らず入力だけで決め，パーサーがコメントを値の字として読んだ物は `misread_comment_source` で置き直す）
	# 側毎の，パーサーがコードの字として読んだコメントの本文
	misread: list[set[str]] = [set(), set()]
	for side, (free_text, masked_text) in enumerate(free_texts[:2]):
		masked_starts: set[int] = { match.start() for match in re.finditer(r"/\*.*?\*/|//[^\n]*", masked_text, re.S) }
		other_free: str = "".join(free_texts[1 - side][0].split())
		for match in re.finditer(r"/\*(.*?)\*/|//([^\n]*)", free_text, re.S):
			compact: str = "".join(match[0].split())
			if match.start() not in masked_starts and (not side or compact not in raw_comments[0] or compact in other_free):
				continue
			inner: str = re.sub(r"(?m)^[ \t]*\*(?!/)", "", match[1]) if match[1] is not None else match[2] or ""
			key: str = comment_text_key(inner)
			misread[side].add(key)
			comment_chars[side].update(key)
			side_sequences[side].append((match.start(), key))
			line_start: int = free_text.rfind("\n", 0, match.start()) + 1
			line_end: int = free_text.find("\n", match.end())
			if (
				side or free_text[line_start:match.start()].strip() or
				free_text[match.end():line_end if line_end > -1 else len(free_text)].strip()
			):
				continue
			# 入力のパーサーがコードの字として読んだ独立行のコメントも，其の原文の範囲を持つコメントとして後続境界の行の前に置く事を照らす（整形仕様 8.5.4）
			misread_comment: Node = Node(match[0], "N", "comment")
			misread_comment.start, misread_comment.end = match.start(), match.end()
			misread_key: str = comment_text_key(
				"".join(
					doc_description(
						node_doc_body(lang, misread_comment),
						is_document=is_doc_notation(lang, misread_comment.text) and doc_attachment(lang, misread_comment, side_trees[0])[1]
					)
				)
			)
			if misread_key:
				standalone[0].insert(
					bisect_left([part[1].start for part in standalone[0]], match.start()),
					(misread_key, misread_comment, focus is None, True)
				)
	input_sequences: list[str] = [
		"".join(key for _, key in sorted(side_sequences[idx])) for idx in range(len(side_sequences)) if idx != 1
	]
	sources: Counter[str] = comment_chars[0] | comment_chars[2] if len(comment_chars) > 2 else comment_chars[0]
	# 候補でドキュメントの儘の物は，同期で揃えた綴か，同期しない（読めない等）儘の綴りを持つ
	doc_sources: Counter[str] = sources | unified_chars[0] | (unified_chars[2] if len(unified_chars) > 2 else Counter())
	# 独立コメントは原文の順に置く為，候補の独立した通常コメントの字の並びは入力の全てのコメントの字の並びの部分列である（整形仕様 8.5）
	if should_check_text and (
		required - comment_chars[1] or candidate_plain - sources or loose - (doc_sources - input_plain) or not any(
			all(any(char == source_char for source_char in chars) for char in "".join(candidate_sequence)) for chars in
			[iter(sequence) for sequence in input_sequences]
		)
	):
		# 通常コメントの脱落・本文の改変・順の入替と，定義の前でない通常コメントのドキュメントへの変更の返戻
		return "コメント破壊"
	# 行末・文中の通常コメントの本文は，候補の行末・文中と独立行の通常コメント（文の区切等の消えた位置から独立行へ移した物）へ，原文の順に，正規化（整形仕様 8.3）で変わらない本文の並びで当てる（文区切の分割・統合を含む，整形仕様 8.2，8.5.3）
	# 位置は意味の比較の対応で前後のトークンから照らし (`standalone_position_problem`)，此処の当て方は本文の照合と，対応を持たない木の脱落の照合にだけ使う
	is_input_matched: list[bool] = [False] * len(inline[0])
	is_candidate_used: list[bool] = [False] * len(inline[1])
	for first, last, start, end in comment_matches([part[0] for part in inline[0]], [part[0] for part in inline[1]]):
		is_candidate_used[start:end] = [True] * (end - start)
		is_input_matched[first:last] = [True] * (last - first)
	# 候補の行末・文中に当たらない物は，文の区切等の消えた位置から独立行へ移した物として，候補の独立行の通常コメントへ原文の順に当てる
	unmatched: list[tuple[str, Node, bool, bool]] = [part for part, is_found in zip(inline[0], is_input_matched) if not is_found]
	is_moved: list[bool] = [False] * len(unmatched)
	for (
		first,
		last,
		_,
		_
	) in comment_matches([part[0] for part in unmatched], [key for key, _, _, is_plain in standalone[1] if is_plain and key]):
		is_moved[first:last] = [True] * (last - first)
	# 候補だけに在る行末・文中の物は，入力のコメント（通常コメントへ変えたドキュメント等）の本文の並びの中に其の本文を持つ（本文を変えた物を除いた物の置換えとしない）
	# ネストした囲みの記号 (`/*`, `*/`) は，入力のパーサーがネストを読まずに区切った位置で分けて探す
	if should_check_text and any(
		not is_used and
		not all(any(piece in sequence for sequence in input_sequences) for piece in re.split(r"/\*|\*/", part[0]) if piece) for part,
		is_used in zip(inline[1], is_candidate_used)
	):
		# 入力に無い本文を持つ行末・文中の通常コメントの返戻
		return "コメント破壊"
	# 候補のパーサーがコードの字として読んだ物は，其の本文を候補のコメントに数える
	dropped: list[Node] = [
		part[1] for part, is_found in zip(unmatched, is_moved) if should_check_text and part[2] and not is_found and
		part[0] not in misread[1]
	]
	problem: str|None = standalone_position_problem(
		lang,
		before,
		after,
		standalone,
		(inline, misread[1], should_check_text, focus),
		side_leaves[:2],
		side_parents[:2],
		side_sources[1],
		side_layouts[:2],
		exempted=unstacked
	)
	if problem is None:
		candidate_keys: set[str] = { part[0] for part in inline[1] } | { part[0] for part in standalone[1] }
		if any(key not in candidate_keys for key, comment, _, _ in inline[0] if comment in dropped):
			# 前後のトークンの消えたかを照らせない木の組の，候補の何れのコメントにも無い本文を持つ行末・文中の通常コメント（脱落・本文の改変）の返戻
			return "コメント破壊"
		# 意味の比較がノードを対応付けない木の組は，別の読みの木の組で位置を照らす
		other: tuple[list[Node], list[Node]]|None = alternate() if alternate is not None else None
		if other is not None and not is_comment_lost((before, after), other):
			# 別の読みの木の組で位置を照らした結果
			problem = standalone_comment_problem(
				lang,
				*other,
				original,
				None,
				False,
				None,
				False,
				tuple(roots[0].source or roots[0].text if roots else "" for roots in (before, after)),
				unstacked
			)
		elif other is not None and (known := transferred_correspondence(lang, (before, after), other)) is not None:
			# 別の読みがコメント（読直が除いた行等）を失う時は，別の読みの意味の比較の対応を此の木のトークンへ移して照らした結果
			problem = standalone_position_problem(
				lang,
				before,
				after,
				standalone,
				(inline, misread[1], should_check_text, focus),
				side_leaves[:2],
				side_parents[:2],
				side_sources[1],
				side_layouts[:2],
				known,
				exempted=unstacked
			) or ""
		else:
			# 位置を照らせる読みの無い木の組は，正規形の等しい構文をアンカーに揃えた対応で照らし，対応を持てない構文の中のコメントだけを照らせない物として記録する
			aligned, uncertain = aligned_correspondence(lang, before, after)
			problem = standalone_position_problem(
				lang,
				before,
				after,
				standalone,
				(inline, misread[1], should_check_text, focus),
				side_leaves[:2],
				side_parents[:2],
				side_sources[1],
				side_layouts[:2],
				aligned,
				uncertain,
				unstacked
			) or ""
	if (
		should_check_text and (not problem or problem.startswith((UNCONFIRMED_AUXILIARY, UNCONFIRMED_AUXILIARY_VERSION))) and
		required + deferred - Counter("".join(unstacked)) - comment_chars[1]
	):
		# 位置の照合が照らさなかった物（照らせない区間の物等）を含め，行コメントの後に積めない物の他の行末コメントの脱落・本文の改変の返戻
		return "コメント破壊"
	# 独立コメントの後続境界の行の照合の返戻
	return problem

def is_comment_dropped(originals: list[tuple[str, Node, bool, bool]], matches: list[tuple[int, int, int, int]]) -> bool:
	"""候補のコメントに当たらない除けない入力の独立コメントが在るかを調べる（整形仕様 8.6）
	コメント数 C に対して O(C)
	引数：
		originals: 入力の独立したコメントの本文と其のコメントと除けない物か通常コメントか
		matches: 当てた区間（入力の開始・終わり，候補の開始・終わり）
	戻値：
		当たらない除けない物が在れば真
	"""
	# 当てた入力のコメントの記録
	is_matched: list[bool] = [False] * len(originals)
	for first, last, _, _ in matches:
		is_matched[first:last] = [True] * (last - first)
	# 当たらない除けない物の有無の返戻
	return any(part[2] and not is_found for part, is_found in zip(originals, is_matched))

def standalone_position_problem(
	lang: str,
	before: list[Node],
	after: list[Node],
	standalone: list[list[tuple[str, Node, bool, bool]]],
	inline: tuple[list[list[tuple[str, Node, bool, bool]]], set[str], bool, set[Node]|None],
	leaves: list[list[Node]],
	parents: list[dict[Node, Node]],
	candidate_source: str,
	layouts: list[tuple[list[int], list[int]]],
	known: dict[Node, Node]|None = None,
	uncertain: set[Node]|None = None,
	exempted: list[str]|None = None
) -> str|None:
	"""独立した通常コメントを，意味の比較が対応付けた後続境界のトークンの在る候補のコード行の直前に置くかを照らす（整形仕様 8.2, 8.5.4）
	入力の後続境界のトークン（コメントの後の最初のトークン）は，意味の比較が対応付けたノード（其のトークンから始まる構文，其のトークンで終わる構文，直前のトークンで終わる構文）で候補へ対応させる
	対応先の無い時（除いた波括弧等）は，其の後のトークンの内で対応先の在る最初の物を後続境界とし，対応先の在る物が無ければ候補のコメントの後にも入力から対応させたトークンを置かない
	記法を保つドキュメント（定義・型・メンバー・宣言へ所属する物）を通常コメントへ変えるのは，説明対象が確定済のコード行の途中から始まる物だけとする（整形仕様 8.4.3, 8.6）
	行末・文中の通常コメントは，入力の前後のトークンの対応先の間に在る候補の同じ本文のコメントへ当て，後続のコードが次の行へ移った物・前後のトークンの間に置けない物は其の文の中，前後のトークンが消えた物は対応先の在る最寄りの前後のトークンの間又は其の文の中へ当てる（整形仕様 8.1.1, 8.5.3, 8.6）
	文中の物は，種別を保つ（終端の後に同じ行の候補のトークンが続く）候補のコメントへだけ当て，独立行への種別の変更を拒む（整形仕様 8.2, 8.5.3, 8.6）
	統合の対象の続く宣言（関数の本体の中で共有する指定が意味の比較で等しい物）の共有する指定の中の物は，共有する指定の意味の比較の対応でグループの最初の宣言の同じ位置へも当てる（整形仕様 6.7, 8.2）
	葉の数 N・コメントの数 C・本文の総文字数 L・木の深さ D・文のトークンの数の最大 K・意味の比較の費用 S・置けるかを確かめる再解析の費用の総和 R に対して最悪 O(N log(N+1)+C(C+L+D+K)+S+R)
	引数：
		lang: 言語キー
		before: 入力の木
		after: 候補の木
		standalone: 側毎の，独立したコメントの本文と其のコメントと除けない物か通常コメントか（原文の順）
		inline: 側毎の，行末・文中の通常コメントの本文と其のコメントと除けない物か文中の物か（原文の順）と，候補のパーサーがコードの字として読んだコメントの本文と，脱落を照らすかと，位置を照らす入力のコメント（`None` なら全て）
		leaves: 側毎のコメントでない葉
		parents: 側毎の子毎の親
		candidate_source: 候補の原文
		layouts: 側毎の，原文の改行の位置とコメントと空白を除いたコードの位置（`comment_layout` が求めた物）
		known: 別の読みの意味の比較から移したトークンの対応又は揃えた構文の対応（与えた時は此の木の組の意味の比較を行わない）
		uncertain: 揃えた構文の対応が対応を持てない入力のトークン（後続境界・前後のトークンが其れに当たるコメントは照らせない物として記録する）
		`exempted`: 行コメントの後に積めない物として除いた行末コメントの本文を書き加える先
	戻値：
		保持違反の種類，保存時は空文字列（置けない物の置場に置いた物の置けるかを補助の処理系で確かめれない時は補助解析の未確認と理由），意味の比較がノードを対応付けない木の組は `None`
	"""
	# 本文の無いコメント（内容の無い行として除く物）は他のコメントの区間に含めない
	originals: list[tuple[str, Node, bool, bool]] = [part for part in standalone[0] if part[0]]
	candidates: list[tuple[str, Node, bool, bool]] = [part for part in standalone[1] if part[0]]
	(original_inline, candidate_inline), misread, should_check_drop, focus = inline
	if not originals and not original_inline:
		# 照らすコメントの無い木の返戻
		return ""
	# 候補の独立コメントに当たらない除けない独立コメント（整形仕様 8.6 の表の状況でも，定義の前・見出の中でドキュメントへ統合し得る物でもない物）は脱落とする
	# 意味の比較がノードを対応付けない木でも照らせる様に，先ず其の本文を含む候補のドキュメントへ統合し得る物として当てる
	def is_absorbed(first: int, second: int) -> bool:
		"""入力の独立コメントの本文を，候補のドキュメントが統合した物として含むかを調べる
		通常コメントは本文を続けて含み，ドキュメントは纏めで説明と其の他の部分が分かれ，項目の同期で項目の順が変わる為（整形仕様 8.4.2, 8.4.6），本文の字を含む
		本文の文字数 L に対して O(L)
		引数：
			first: 入力の独立コメントの番号
			second: 候補の独立コメントの番号
		戻値：
			候補がドキュメントで其の本文を含めば真
		"""
		key: str = originals[first][0]
		other: str = candidates[second][0]
		if candidates[second][3] or key in other:
			# 候補が通常コメントでなく本文を続けて含むかの返戻
			return not candidates[second][3]
		# ドキュメントが本文の字を含むかの返戻
		return not originals[first][3] and not Counter(key) - Counter(other)
	if is_comment_dropped(
		originals,
		comment_matches([part[0] for part in originals], [part[0] for part in candidates], is_absorbed)
	):
		# 独立コメントの脱落の返戻
		return "コメント破壊"
	# 意味の比較（正規化と許可変換の照合）が対応付けた入力のノード毎の候補のノード
	original_leaves, candidate_leaves = leaves
	if (matched := known if known is not None else structure_correspondence(lang, before, after)) is None:
		if [(node.type, node.text) for node in original_leaves] != [(node.type, node.text) for node in candidate_leaves]:
			# 意味の比較が木の対応でなく別の事実（処理系の構造・保護領域等）で保存を確かめ，トークンの列も変わる木は，ノードの対応を持たない事の返戻
			return None
		# トークンの列が同じ木は，其の一致が定める順の１対１でトークンを対応付ける
		matched = dict(zip(original_leaves, candidate_leaves))
	original_starts: list[int] = [node.start for node in original_leaves]
	candidate_starts: list[int] = [node.start for node in candidate_leaves]
	# 入力のノードの対応先の候補のノード
	images: set[Node] = set(matched.values())
	def image_of(idx: int) -> int:
		"""入力の葉を，意味の比較が対応付けた構文の始まり又は終わりのトークンとして候補の葉へ対応させる
		其の葉から始まる構文が対応付いて居れば，其の最も外側の構文の対応先（候補で加えた包みの中に在れば其の包み）の最初のトークンとする（後置条件・返戻への変換等でトークンが動いても構文の始まりで照らす，整形仕様 8.2）
		其の葉で終わる構文の内，対応先の最後のトークンが同じ種類の物が在れば，其の最も外側の構文の対応先の最後のトークンとする（本体の閉じ等，候補で加えた包みの閉じで終わる外側の構文を除く）
		其の葉の直前のトークンで終わる構文が対応付いて居れば，其の最も外側の構文の対応先の直後のトークンが同じ種類の時だけ其のトークンとする（透過する括弧の閉じ等）
		其の他は対応先の無い物とし，番目・数で両側を別々に同定しない
		其の葉から始まる祖先・其の葉で終わる祖先・直前のトークンで終わる祖先と候補で加えた包みの数 D に対して O(D log(N+1))（D の全ての葉の和はノード数 N に比例する）
		引数：
			idx: 入力の葉の番号
		戻値：
			候補の葉の番号，対応先が無ければ候補の葉の数
		"""
		leaf: Node = original_leaves[idx]
		node: Node = leaf
		outer: Node|None = node if node in matched else None
		if (
			outer is None and leaf.text == ";" and (statement := parents[0].get(leaf)) is not None and statement.type == "empty_statement"
		):
			# 除いた空文の `;` は，其れから始まる本体の対応先の頭（後の文）へ対応させない事の返戻
			return len(candidate_leaves)
		while (parent := parents[0].get(node)) is not None and parent.start == leaf.start:
			node = parent
			outer = node if node in matched else outer
		top: Node|None = outer
		if outer is None:
			# 其の葉から始まる構文が透過する包み（対応を持たず，名前付の子を１つだけ持つ括弧・文等）だけの時は，其の中身の対応先とする
			top = node
			while (
				node not in matched and
				len(inner := [child for child in node.children if child.kind == "N" and not is_comment(child.type)]) == 1
			):
				node = inner[0]
			outer = node if node in matched else None
		if outer is not None:
			# 対応先を，入力の親の対応先との間に候補に在る包み（対応を持たず，其の対応先だけを名前付の子に持つ構文で，補った返戻・括弧等）の始まりへ広げる
			target: Node = matched[outer]
			wrapped: Node = target
			enclosing: Node|None = matched.get(parents[0].get(top)) if top in parents[0] else None
			while (
				enclosing is not None and (wrapper := parents[1].get(wrapped)) is not None and wrapper is not enclosing and
				wrapper not in images and [child for child in wrapper.children if child.kind == "N" and not is_comment(child.type)] == [wrapped]
			):
				wrapped = wrapper
			if enclosing is not None and parents[1].get(wrapped) is enclosing:
				target = wrapped
			if lang == "ruby" and leaf.kind == "U" and leaf.type == "then":
				# 改行へ変え得る Ruby の `then` は，其れから始まる本体の対応先の頭（本体の文）へ対応させない事の返戻
				return len(candidate_leaves)
			# 構文の始まりの対応先の返戻
			return bisect_left(candidate_starts, target.start)
		node = leaf
		last: int = -1
		while (parent := parents[0].get(node)) is not None and parent.end == leaf.end:
			node = parent
			closing: int = bisect_left(candidate_starts, matched[node].end) - 1 if node in matched else -1
			last = closing if closing > -1 and candidate_leaves[closing].type == leaf.type else last
		if last > -1:
			# 構文の終わりの対応先の返戻
			return last
		# 直前のトークンで終わる対応付いた構文の対応先の直後のトークンが同じ種類なら，其のトークンとする（透過する括弧の閉じ等）
		node = original_leaves[idx - 1] if idx else leaf
		outer = node if idx and node in matched else None
		while idx and (parent := parents[0].get(node)) is not None and parent.end == original_leaves[idx - 1].end:
			node = parent
			outer = node if node in matched else outer
		following: int = bisect_left(candidate_starts, matched[outer].end) if outer is not None else len(candidate_leaves)
		if following < len(candidate_leaves) and candidate_leaves[following].type == leaf.type:
			# 構文の直後のトークンの対応先の返戻
			return following
		# 対応先の無い葉の返戻
		return len(candidate_leaves)
	# 入力の葉毎の対応先と，其の葉以後で対応先の在る最初の葉の対応先（後から１度だけ求める，対応先の在る物が無ければ候補の葉の数）
	leaf_images: list[int] = [image_of(idx) for idx in range(len(original_leaves))]
	following_images: list[int] = [len(candidate_leaves)] * (len(original_leaves) + 1)
	for idx in range(len(original_leaves) - 1, -1, -1):
		following_images[idx] = leaf_images[idx] if leaf_images[idx] < len(candidate_leaves) else following_images[idx + 1]
	newlines: list[int] = layouts[1][0]
	# 文の所属する本体・根の直下の要素を作る構文
	bodies: set[str] = DOC_BODIES | TRANSFORM_SEQUENCES
	# 候補のコメントの本文（空白を除く）
	candidate_comment_text: str = (
		"".join("".join(comment.text.split()) for _, comment, _, _ in candidate_inline + candidates) if uncertain else ""
	)
	def is_unchecked(comment: Node, *indices: int) -> bool:
		"""コメントの位置を定めるトークンが，揃えた構文の対応が対応を持てない区間に在るかを調べ，在れば照らせない物として記録する
		トークンの数 K に対して O(K)
		引数：
			comment: 入力のコメント
			indices: 位置を定める入力のトークンの番号
		戻値：
			照らせなければ真
		"""
		if uncertain is None or not any(-1 < idx < len(original_leaves) and original_leaves[idx] in uncertain for idx in indices):
			# 照らせる事の返戻
			return False
		def is_misread(idx: int) -> bool:
			"""入力のトークンが，候補のコメントの本文の一部を，入力のパーサーがコメントの記号の誤読（記号を含むトークン・`ERROR`）と共に読んだ物かを調べる
			候補のコメントの本文の文字数 L に対して O(L)
			引数：
				idx: 入力のトークンの番号
			戻値：
				候補のコメントの一部を読んだ物なら真
			"""
			nearby: list[Node] = original_leaves[max(0, idx - 2):idx + 3]
			# 入力のパーサーがコメントの一部をコードと読んだ物（本文と順は誤読したコメントの照合が照らす）かの返戻
			return "".join(original_leaves[idx].text.split()) in candidate_comment_text and any(
				"/*" in node.text or "*/" in node.text or parents[0].get(node) is not None and parents[0][node].type == "ERROR" for node in
				nearby
			)
		if (
			all(not (-1 < idx < len(original_leaves) and original_leaves[idx] in uncertain) or is_misread(idx) for idx in indices) or
			directive_span(lang, comment) is not None
		):
			# 入力のパーサーがコメントの一部をコードと読んだ区間に接するコメント（本文と順は誤読したコメントの照合が照らす）と，前処理の指示の論理行の中のコメント（位置は指示の範囲で照らす）の返戻
			return False
		UNCHECKED_POSITIONS.append(lang + ": " + comment.text[:40] + " | " + candidate_source[:40])
		# 照らせない事の返戻
		return True
	def boundary_of(comment: Node) -> int:
		"""入力のコメントの後続境界を，コメントの後のトークンの内で対応先の在る最初の物の対応先とする（整形仕様 8.5.4 の消えた境界トークンの後続のコード行）
		O(log(N+1))
		引数：
			comment: 入力の独立コメント
		戻値：
			候補の葉の番号，対応先の在る物が無ければ候補の葉の数
		"""
		# 後続境界の対応先の返戻
		return following_images[bisect_left(original_starts, comment.end)]
	def is_placed(moved: Node, boundary: int, is_moved_plain: bool) -> bool:
		"""候補のコメントが入力のコメントの後続境界の行の直前に在るかを照らす（整形仕様 8.2, 8.5.4）
		候補の通常コメントは，其の後のコード行が後続境界の行である物とし，其の行の前に行コメントを置けない（JSX の子の行等）時は其の行を持つ文の前でも良い
		候補のドキュメント（整形仕様 8.4.4, 8.4.5 で統合した物）は，其の後のコード行から始まる構文が後続境界を含む物とする
		後続のコード行の無いコメントは，後にコードの無い物とする（所有領域の末尾）
		木の深さ D と置けるかを確かめる再解析の費用 R に対して O(D+R+log(N+1))
		引数：
			moved: 候補のコメント
			boundary: 後続境界の対応先
			is_moved_plain: 候補のコメントが通常コメントか
		戻値：
			後続境界の行の直前に在れば真
		"""
		code: int = bisect_left(candidate_starts, moved.end)
		if boundary == len(candidate_leaves):
			# 後にコード（入力から対応させた物か，補った返戻等の候補で加えた物かに依らない）の無い，所有領域の末尾に在るかの返戻
			return code == len(candidate_leaves)
		boundary_start: int = candidate_leaves[boundary].start
		owner: Node|None = candidate_leaves[code] if code < len(candidate_leaves) else None
		while (
			not is_moved_plain and owner is not None and (parent := parents[1].get(owner)) is not None and parent.start == owner.start
		):
			owner = parent
		if code < len(candidate_leaves) and bisect_left(newlines, candidate_starts[code]) == bisect_left(newlines, boundary_start):
			# 後続境界の行の直前に在る事の返戻
			return True
		if not is_moved_plain:
			# 後続境界を含む構文の前のドキュメントかの返戻
			return owner is not None and owner.start <= boundary_start < owner.end
		# 後続境界の行の前に行コメントを置けない時は，後続境界を含む外側の構文（JSX の要素・文等）の前でも良い（整形仕様 8.6 のパーサーが特定の挿入形を読めない場合と JSX の本文）
		enclosing: Node|None = candidate_leaves[boundary]
		while enclosing is not None and (code == len(candidate_leaves) or enclosing.start != candidate_starts[code]):
			enclosing = parents[1].get(enclosing)
		# 後続境界を含む構文の前に在り，後続境界の行の前に置けないかの返戻
		return enclosing is not None and not is_line_comment_placeable(lang, candidate_source, boundary_start, moved.text)
	# 候補のドキュメントへ統合した通常コメントは，其の本文を含み，其の後続境界を持つ構文の前に在るドキュメントへ当てる
	# 通常コメントを統合した入力のドキュメント（整形仕様 8.4.4，8.4.5）は，其の本文を含む候補のドキュメントへ当てる
	matches: list[tuple[int, int, int, int]] = comment_matches(
		[part[0] for part in originals],
		[part[0] for part in candidates],
		lambda first, second: is_absorbed(first, second) and
		(not originals[first][3] or is_placed(candidates[second][1], boundary_of(originals[first][1]), False))
	)
	if is_comment_dropped(originals, matches):
		# 独立コメントの脱落の返戻
		return "コメント破壊"
	for first, last, start, end in matches:
		for _, comment, _, is_plain in originals[first:last]:
			if focus is not None and comment not in focus or is_unchecked(comment, bisect_left(original_starts, comment.end)):
				continue
			if not is_plain:
				# 記法を保つドキュメントを通常コメントへ変えるのは，説明対象が確定済のコード行の途中から始まる物だけとする（整形仕様 8.4.3，8.6）
				target: int = boundary_of(comment)
				if any(
					is_moved_plain and not moved.text.startswith(DOC_ADOPTED_NOTATIONS.get(lang, ("\0",))) for _, moved, _, is_moved_plain in
					candidates[start:end]
				) and not (
					target and target < len(candidate_leaves) and
					bisect_left(newlines, candidate_starts[target - 1]) == bisect_left(newlines, candidate_starts[target])
				):
					# 記法を保つドキュメントの通常コメントへの変更の返戻
					return "コメント破壊"
				# ドキュメントの位置は整形仕様 8.4 の照合で照らす
				continue
			boundary: int = boundary_of(comment)
			if not all(is_placed(moved, boundary, is_moved_plain) for _, moved, _, is_moved_plain in candidates[start:end]):
				# 後続のコードの後・前のコードの前・ネストした文の中・別の本体へ移した独立コメントの返戻
				return "コメント破壊"
	# 行末・文中の通常コメントは，入力の前後のトークンの対応先の間（整形仕様 8.1.1 の前後のトークン，8.5.3）に在る候補の同じ本文のコメント（文区切で分けた物は同じ隙間に続く物）へ，原文の順に当てる
	# 候補のコメントは其の後の最初のトークン（隙間）で位置を表し，各コメントを高々１つの入力のコメントへ当てる（同じ本文の物を番目・数で組にしない）
	# 候補のコメント毎に，整形仕様 8.1.1 の種別（文中・行末・独立）も持つ
	pool: list[tuple[int, int, str, str]] = []
	for key, comment, _, is_middle in candidate_inline:
		pool.append((bisect_left(candidate_starts, comment.start), comment.start, key, "middle" if is_middle else "end"))
	for key, comment, _, is_plain in candidates:
		if is_plain:
			pool.append((bisect_left(candidate_starts, comment.start), comment.start, key, "standalone"))
	pool.sort()
	pool_gaps: list[int] = [gap for gap, _, _, _ in pool]
	# 候補のコメント毎の未だ当てて居ない本文（統合した物は先頭から順に当てる）
	remaining: list[str] = [key for _, _, key, _ in pool]
	def kept_kinds(is_middle: bool) -> tuple[str, ...]:
		"""入力の行末・文中のコメントの種別を保つ候補のコメントの種別を返す（整形仕様 8.2, 8.5.3, 8.6）
		O(1)
		引数：
			is_middle: 入力のコメントが文中の物か
		戻値：
			文中の物は文中，行末の物は文中でない種別
		"""
		# 種別を保つ候補の種別の返戻
		return ("middle",) if is_middle else ("end", "standalone")
	# 入力の原文の行連結のバックスラッシュを除いたコードの位置，葉とコメントと行連結の外の空白でない字の位置（初めて使う時に１度だけ求める）
	input_layout: list[tuple[list[int], list[int], list[int]]] = []
	def layout_of_input() -> tuple[list[int], list[int], list[int]]:
		"""入力の原文の改行，物理行のコード，トークンでもコメントでも行連結でもない字の位置を求める
		初回は入力のノード数 N と原文の文字数 B に対して O(N+B)，其の後は O(1)
		戻値：
			改行の位置，行連結のバックスラッシュをコードと数えないコードの位置，葉とコメントと行連結の外の空白でない字の位置
		"""
		if not input_layout:
			source: str = before[0].source or before[0].text if before else ""
			leaf_mask: bytearray = bytearray(len(source))
			for _, start, end in source_leaves(before):
				leaf_mask[start:end] = b"\1" * (end - start)
			# 行連結（物理行の終わりのバックスラッシュ）は物理行の字で，コードにもトークンでない区切にも数えない（整形仕様 5.2，8.1.1）
			splices: set[int] = { match.start() for match in re.finditer(r"\\[ \t\r]*(?=\n|\Z)", source) }
			# 改行とコメントの外のコードの位置は呼出元が求めた物を使い，行連結の位置だけを除く
			code: list[int] = [idx for idx in layouts[0][1] if idx not in splices]
			input_layout.append((layouts[0][0], code, [idx for idx in code if not leaf_mask[idx]]))
		# 求めた位置の返戻
		return input_layout[0]
	def physical_kinds(comment: Node) -> tuple[str, ...]:
		"""連結した指示の中の物を指示の前の行へ置く時に，其の種別を保つ候補のコメントの種別を，行連結のバックスラッシュをコードと数えない物理行での整形仕様 8.1.1 の種別で返す（整形仕様 8.6 の連結したプリプロセッサーディレクティブ）
		O(log(B+1))（初回は `layout_of_input` の費用）
		引数：
			comment: 入力の指示の中のコメント
		戻値：
			物理行で後にコードが在れば文中，前にコードが在れば行末，其の他は独立
		"""
		newlines_in, code, _ = layout_of_input()
		end: int = comment_notation_end(comment)
		idx: int = bisect_left(code, end)
		if idx < len(code) and bisect_left(newlines_in, code[idx]) == bisect_left(newlines_in, end):
			# 物理行の文中の物の返戻
			return "middle",
		idx = bisect_left(code, comment.start) - 1
		# 物理行の行末の物と独立の物の返戻
		return (
			("end",) if idx > -1 and bisect_left(newlines_in, code[idx]) == bisect_left(newlines_in, comment.start) else ("standalone",)
		)
	def is_stray_between(begin: int, end: int) -> bool:
		"""入力の原文の範囲に，トークン（葉）でもコメントでもない空白でない字（トークンでない区切）が在るかを調べる
		O(log(B+1))（初回は `layout_of_input` の費用）
		引数：
			`begin`: 範囲の始まり
			end: 範囲の終わり
		戻値：
			在れば真
		"""
		strays: list[int] = layout_of_input()[2]
		idx: int = bisect_left(strays, begin)
		# 範囲の中の字の有無の返戻
		return idx < len(strays) and strays[idx] < end
	# 入力の前後のトークンが同じ同じ種別の行末・文中の物の列で，前の物を当てた候補のコメントの位置（後の物は其の位置以後へ当て，原文の順を保つ，整形仕様 8.2）
	order_floor: list[int] = [0]
	# 最後に当てた候補のコメントの位置（無ければ０）
	order_taken: list[int] = [0]
	def take(first: int, last: int, key: str, kinds: tuple[str, ...] = ("middle", "end", "standalone")) -> bool:
		"""隙間の範囲の候補のコメントの未だ当てて居ない本文の先頭から，其の本文を当てる
		同じ隙間に続くコメント（文区切で分けた物）に跨る本文と，１つのコメント（統合した物）の先頭の一部の本文も当てる
		入力の前後のトークンが同じ同じ種別の前の物を当てた位置より前の候補のコメントへは当てない（整形仕様 8.2 の同じ種別の原文の順）
		範囲のコメント数 K と本文の文字数 L に対して O(K+L)
		引数：
			first: 範囲の最初の隙間
			last: 範囲の最後の隙間
			key: 本文
			kinds: 当てる候補のコメントの種別（`"middle"` は文中，`"end"` は行末，`"standalone"` は独立，整形仕様 8.1.1）
		戻値：
			当てれば真
		"""
		for position in range(max(bisect_left(pool_gaps, first), order_floor[0]), bisect_right(pool_gaps, last)):
			if not remaining[position] or pool[position][3] not in kinds:
				continue
			joined: str = ""
			end: int = position
			while end < len(pool) and pool[end][0] == pool[position][0] and len(joined) < len(key):
				joined += remaining[end]
				end += 1
			if joined.startswith(key):
				rest: int = len(key)
				for idx in range(position, end):
					used: int = min(rest, len(remaining[idx]))
					remaining[idx] = remaining[idx][used:]
					rest -= used
					order_taken[0] = idx if used else order_taken[0]
				# 当てた事の返戻
				return True
			if key in remaining[position]:
				# 統合した物の途中の本文（前の本文がドキュメント等の別の照合で当たる物）の返戻
				remaining[position] = remaining[position].replace(key, "", 1)
				order_taken[0] = position
				# 当てた事の返戻
				return True
		# 当てる物の無い事の返戻
		return False
	# 候補の行末・文中のコメントの始まり毎の其のコメント
	candidate_inline_at: dict[int, Node] = { comment.start: comment for _, comment, _, _ in candidate_inline }
	def is_unstackable(first: int, last: int, comment: Node, key: str, is_middle: bool) -> bool:
		"""入力の行末コメントを，隙間の範囲で入力の前のコメントを当てた候補の行末の行コメントの後へ積む（整形仕様 8.2 の同じ種別の原文の順，8.5.5 の論理行を同じ行へ積む形）と，本文の一部がコードとして読まれるかを調べる（整形仕様 8.6 の行コメントの後の複数行コメント，PHP の行コメントを `?>` が終える物を含む）
		脱落を照らす全ての条件の後で呼び，真なら其の本文を除いた物として `exempted` へ書き加える
		範囲のコメント数 K と続けた原文の再解析の費用 P に対して O(K+P)
		引数：
			first: 範囲の最初の隙間
			last: 範囲の最後の隙間
			comment: 入力のコメント
			key: 入力のコメントの本文
			is_middle: 入力のコメントが文中の物か
		戻値：
			行末の物で，積めば本文の一部がコードとして読まれれば真
		"""
		line_comment: Node|None = None
		for position in range(bisect_left(pool_gaps, first), bisect_right(pool_gaps, last)):
			if (
				pool[position][3] == "end" and remaining[position] != pool[position][2] and
				not candidate_inline_at[pool[position][1]].text.startswith(ENCLOSED_COMMENT_OPENERS)
			):
				line_comment = candidate_inline_at[pool[position][1]]
		# 前のコメントを当てた行コメントの後へ論理行を同じ行に続けた本文の一部がコメントの外に為るか
		is_cut: bool = (
			not is_middle and line_comment is not None and
			not is_comment_continued(lang, candidate_source, comment_notation_end(line_comment), re.sub(r"\s*[\r\n]\s*", " ", comment.text))
		)
		if is_cut and exempted is not None:
			exempted.append(key)
		# 積めない事の返戻
		return is_cut
	# 入力の葉毎の，其の葉以前で対応先の在る最後の葉の対応先（無ければ -1）
	preceding_images: list[int] = []
	for image in leaf_images:
		preceding_images.append(image if image < len(candidate_leaves) else preceding_images[-1] if preceding_images else -1)
	# 入力の葉毎の，其の葉以前の葉の対応先の最大（無ければ -1，統合で共有した指定へ対応した前のトークンの後に，前の宣言子の対応先が来る物を除く為）
	preceding_maxima: list[int] = []
	for image in leaf_images:
		preceding_maxima.append(max(image if image < len(candidate_leaves) else -1, preceding_maxima[-1] if preceding_maxima else -1))
	# 対応先の最大を持つ二分木（葉は入力の葉の対応先，対応先の無い葉と詰物は -1）
	tree_size: int = 1
	while tree_size < len(leaf_images):
		tree_size *= 2
	image_tree: list[int] = [-1] * (2 * tree_size)
	for idx, image in enumerate(leaf_images):
		image_tree[tree_size + idx] = image if image < len(candidate_leaves) else -1
	for idx in range(tree_size - 1, 0, -1):
		image_tree[idx] = max(image_tree[2 * idx], image_tree[2 * idx + 1])
	def following_above(start: int, lower: int) -> int:
		"""入力の番号以後の葉の内で，対応先が下限より後に在る最初の葉の対応先を返す（統合で共有した指定へ対応した後のトークンを越えて，後の宣言子の始まりを後の境界とする）
		O(log(N+1))
		引数：
			start: 入力の葉の番号
			lower: 対応先の下限（候補の葉の番号）
		戻値：
			候補の葉の番号，無ければ候補の葉の数
		"""
		if start >= len(leaf_images):
			# 後の葉の無い事の返戻
			return len(candidate_leaves)
		position: int = tree_size + start
		while image_tree[position] <= lower:
			while position & 1:
				position //= 2
			if not position:
				# 下限より後の対応先を持つ葉の無い事の返戻
				return len(candidate_leaves)
			position += 1
		while position < tree_size:
			position = 2 * position if image_tree[2 * position] > lower else 2 * position + 1
		# 最初の葉の対応先の返戻
		return image_tree[position]
	def is_declaration(node: Node) -> bool:
		"""構文が分割・統合し得る宣言（其れを包む `export` 等の文を含む）かを調べる（整形仕様 6.7）
		直下の子の数 C に対して O(C)
		引数：
			node: 構文
		戻値：
			宣言なら真
		"""
		# 宣言（包む文は宣言の後に区切・コメントだけを持つ物）かの返戻
		return any(
			(part.type in TRANSFORM_DECLARATORS or part.type in ("property_declaration", "var_declaration")) and
			all(child.type in (";", ",") or is_comment(child.type) for child in node.children if child.start >= part.end) for part in
			(node, *node.children)
		)
	# 側毎の，ノード毎の其れを含む文（辿った道の全てのノードに記録し，全ての呼出の和をノード数に比例させる）
	statements: list[dict[Node, Node]] = [{}, {}]
	def statement_of(side: int, node: Node) -> Node:
		"""ノードを含む文（本体・根の直下の要素）を返す
		初めて辿るノードの数に比例し，全ての呼出の和は木のノード数 N に対して O(N)
		引数：
			side: 側（入力は０，候補は１）
			node: ノード
		戻値：
			文
		"""
		path: list[Node] = []
		while (
			node not in statements[side] and (parent := parents[side].get(node)) is not None and parent.type not in bodies and
			parents[side].get(parent) is not None
		):
			path.append(node)
			node = parent
		found: Node = statements[side].get(node, node)
		for part in path:
			statements[side][part] = found
		statements[side][node] = found
		# 文の返戻
		return found
	def image_range(first_idx: int, last_idx: int) -> tuple[int, int]:
		"""入力のトークンの区間の対応先の範囲（前のトークンの対応先の後から，区間のトークンの対応先の最も後の物迄）を返す
		区間の対応先の最大は，対応先の最大を持つ二分木で引く（同じ指示の中の多くのコメントで区間を走査し直さない）
		O(log(N+1))
		引数：
			first_idx: 区間の最初のトークンの番号
			last_idx: 区間の最後のトークンの番号
		戻値：
			範囲の最初と最後の候補のトークンの番号
		"""
		# 区間の葉の対応先の最大（対応先の無い葉は -1）
		highest: int = -1
		low: int = tree_size + max(first_idx, 0)
		high: int = tree_size + min(last_idx, len(leaf_images) - 1) + 1
		while low < high:
			if low & 1:
				highest = max(highest, image_tree[low])
				low += 1
			if high & 1:
				high -= 1
				highest = max(highest, image_tree[high])
			low //= 2
			high //= 2
		# 対応先の範囲の返戻
		return (
			preceding_images[first_idx - 1] + 1 if first_idx else 0,
			highest if highest > -1 else following_images[last_idx] if last_idx + 1 < len(following_images) else len(candidate_leaves)
		)
	def line_after(index: int) -> int:
		"""候補のトークンの終わる行の後の最初のトークンを返す
		O(log(N+1))
		引数：
			index: 候補のトークンの番号
		戻値：
			候補のトークンの番号
		"""
		line: int = bisect_left(newlines, candidate_leaves[index].end - 1) if index < len(candidate_leaves) else len(newlines)
		# 行の後の最初のトークンの返戻
		return bisect_left(candidate_starts, newlines[line]) if line < len(newlines) else len(candidate_leaves)
	# 関数の定義と匿名関数（宣言の統合の対象は其の本体の中の宣言，整形仕様 6.7）
	functions: frozenset[str] = frozenset(TRANSFORM_FUNCTIONS.get(lang, set())) | TRANSFORM_ANONYMOUS_FUNCTIONS
	def shared_specification(node: Node) -> list[Node]:
		"""宣言の共有する指定（宣言子の外の宣言種別・型指定・修飾等，整形仕様 6.7 の比較キー）の構文を返す（意味の比較の宣言子の分解 `declaration_parts` と同じ分け方）
		直下の子と其の子の数 C に対して O(C)
		引数：
			node: 宣言
		戻値：
			共有する指定の構文の列，宣言子の分け方の無い構文は空
		"""
		children: list[Node] = [child for child in node.children if not is_comment(child.type)]
		if node.type in TRANSFORM_DECLARATORS:
			starts: list[int] = [idx for idx, child in enumerate(children) if child.type in TRANSFORM_DECLARATORS[node.type]]
			# 最初の宣言子の前の指定の返戻
			return children[:starts[0]] if starts else []
		specs: list[Node] = [child for child in children if child.type in SPEC_DECLARATORS]
		if len(specs) == 1:
			parts: list[Node] = [child for child in specs[0].children if not is_comment(child.type)]
			equals: int = next((idx for idx, child in enumerate(parts) if child.type == "="), len(parts))
			# 名前と初期化子の外の型の返戻
			return [child for child in parts[:equals] if child.type not in ("identifier", ",")]
		# 宣言子の分け方の無い構文の返戻
		return []
	def is_merge_scope(node: Node) -> bool:
		"""宣言が統合の対象の所属範囲（関数の本体の中，整形仕様 6.7）に在るかを調べる
		木の深さ D に対して O(D)
		引数：
			node: 宣言
		戻値：
			関数の本体の中なら真
		"""
		ancestor: Node|None = parents[0].get(node)
		if ancestor is None or ancestor.type not in TRANSFORM_SEQUENCES:
			# 本体の直下でない宣言の返戻
			return False
		while ancestor is not None and ancestor.type not in functions:
			if ancestor.type in DOC_BODIES and ancestor.type not in TRANSFORM_SEQUENCES:
				# 型の本体等の，関数の本体の外の返戻
				return False
			ancestor = parents[0].get(ancestor)
		# 関数の中かの返戻
		return ancestor is not None
	# 宣言毎の，統合のグループの最初の宣言（共有する指定が意味の比較で等しい続く宣言の最初の物）
	group_heads: dict[Node, Node] = {}
	# 親毎の，コメントでない子毎の直前の兄弟
	sibling_before: dict[Node, dict[Node, Node]] = {}
	def group_head(node: Node) -> Node:
		"""統合の対象の宣言の，其のグループの最初の宣言を返す（直前の兄弟の宣言と共有する指定が意味の比較で等しければ其のグループ）
		初めて求める宣言毎の費用は，直前の兄弟と共有する指定の意味の比較の費用に比例し，全ての呼出の和は宣言の総ノード数に比例する
		引数：
			node: 宣言
		戻値：
			グループの最初の宣言
		"""
		chain: list[Node] = []
		head: Node = node
		while head not in group_heads:
			chain.append(head)
			parent: Node|None = parents[0].get(head)
			if parent is not None and parent not in sibling_before:
				# 親毎に１度だけ，コメントでない子毎の直前の兄弟を求める
				siblings: list[Node] = [child for child in parent.children if not is_comment(child.type)]
				sibling_before[parent] = dict(zip(siblings[1:], siblings))
			previous_sibling: Node|None = sibling_before[parent].get(head) if parent is not None else None
			specification: list[Node] = shared_specification(head)
			if (
				previous_sibling is None or previous_sibling.type != head.type or not specification or
				not (other := shared_specification(previous_sibling)) or
				not is_structure_allowed(lang, specification, other, ((), ()), ((), ()))
			):
				group_heads[head] = head
				break
			head = previous_sibling
		found: Node = group_heads[head]
		for part in chain:
			group_heads[part] = found
		# グループの最初の宣言の返戻
		return found
	def group_image(node: Node, index: int, head: Node, local: dict[Node, Node]) -> int:
		"""入力の葉を，共有する指定の意味の比較の対応でグループの最初の宣言の葉へ移し，其の対応先を返す
		其の葉から始まる・其の葉で終わる祖先の数 D と O(log(N+1)) に対して O(D+log(N+1))
		引数：
			node: 宣言
			index: 入力の葉の番号
			head: グループの最初の宣言
			local: 宣言の共有する指定のノード毎のグループの最初の宣言のノード
		戻値：
			候補の葉の番号，対応先が無ければ候補の葉の数
		"""
		leaf: Node = original_leaves[index]
		part: Node|None = leaf
		while part is not None and part is not node:
			if part in local and part.start == leaf.start:
				# 其の葉から始まる構文の対応先の最初の葉の対応先の返戻
				return leaf_images[bisect_left(original_starts, local[part].start)]
			if part in local and part.end == leaf.end:
				# 其の葉で終わる構文の対応先の最後の葉の対応先の返戻
				return leaf_images[bisect_left(original_starts, local[part].end) - 1]
			part = parents[0].get(part)
		# 対応先の無い事の返戻
		return len(candidate_leaves)
	# 候補のパーサーがコードの字として読み（入力のパーサーが文字列の中等をコメントと読んだ物），候補の何れのコメントにも無い本文（位置を照らさず本文の照合が照らす）
	unread_keys: set[str] = misread - { key for key, _, _, _ in candidate_inline + candidates }
	# 前後のトークンの間に置けなかった文中の物の文（同じ文の後の文中の物は，其の物との順を保つ為に同じく文の中で照らす，整形仕様 8.2，8.6）
	displaced: set[Node] = set()
	# 宣言の文毎の，トークンの対応先の範囲と其の範囲の候補の文の数
	declared: dict[Node, tuple[tuple[int, int], int]] = {}
	# 置けるかを補助の処理系の構造で確かめれない儘，置けない物の置場に置いた物の補助解析の未確認と理由（無ければ空）
	unconfirmed: str = ""
	# 前の物の入力の前後のトークンと種別
	previous_gap: tuple[int, int, bool]|None = None
	for key, comment, is_required, is_middle in original_inline:
		before_idx: int = bisect_left(original_starts, comment.start) - 1
		after_idx: int = bisect_left(original_starts, comment.end)
		if focus is not None and comment not in focus or is_unchecked(comment, before_idx, after_idx):
			continue
		# 入力の前後のトークンと種別が前の物と同じ物は，前の物を当てた候補のコメントの位置以後へ当てる（整形仕様 8.2 の同じ種別の原文の順）
		if (before_idx, after_idx, is_middle) != previous_gap:
			order_taken[0] = 0
		order_floor[0] = order_taken[0]
		previous_gap = before_idx, after_idx, is_middle
		if (span := directive_span(lang, comment)) is not None:
			# 前処理の指示の論理行の中の物は，其の指示のトークンの間（指示の終わりに在った物は其の後も）か，行連結した指示の中で種別を保てない物として後のトークンの在るコード行の前の行に，物理行での種別を保って置く（整形仕様 8.5.3, 8.5.4, 8.6）
			_, directive_last = image_range(bisect_left(original_starts, span[0]), bisect_left(original_starts, span[1]) - 1)
			boundary: int = following_images[after_idx]
			line: int = bisect_left(newlines, candidate_starts[boundary]) if boundary < len(candidate_leaves) else len(newlines)
			line_first: int = bisect_left(candidate_starts, newlines[line - 1] + 1) if line else 0
			if not take(
				following_images[bisect_left(original_starts, span[0])] + 1,
				directive_last + (after_idx == len(original_leaves) or original_starts[after_idx] >= span[1]),
				key,
				kept_kinds(is_middle)
			) and not take(line_first, line_first, key, physical_kinds(comment)) and is_required:
				# 指示の外へ移した指示の中の通常コメントの返戻
				return "コメント破壊"
			continue
		previous: int = leaf_images[before_idx] if before_idx > -1 else -1
		following: int = leaf_images[after_idx] if after_idx < len(original_leaves) else len(candidate_leaves)
		statement: Node = statement_of(0, original_leaves[max(before_idx, 0)]) if original_leaves else comment
		first_idx: int = bisect_left(original_starts, statement.start)
		last_idx: int = bisect_left(original_starts, statement.end) - 1
		# 文の範囲は，コメントの前後のネストした本体（`if`, `for` 等の本体）の中を含めない
		for child in statement.children:
			if child.type in DOC_BODIES or child.type in TRANSFORM_SEQUENCES or child.type in TRANSFORM_BODIES:
				if child.start >= comment.end:
					last_idx = min(last_idx, bisect_left(original_starts, child.start) - 1)
				elif child.end <= comment.start:
					first_idx = max(first_idx, bisect_left(original_starts, child.end))
		begin: int = following_images[first_idx] if original_leaves else 0
		end: int = (
			leaf_images[last_idx] if
			-1 < last_idx < len(leaf_images) and leaf_images[last_idx] < len(candidate_leaves) else
			following_images[last_idx] if last_idx > -1 else len(candidate_leaves)
		)
		# 宣言の分割・統合（整形仕様 6.7）で文のトークンが複数の候補の文へ分かれた物，入力のパーサーが宣言を別の文と読んだ物（自動セミコロン挿入の誤読等）は，宣言のトークンの対応先の範囲を文の範囲とする
		candidate_statement: Node|None = statement_of(1, candidate_leaves[previous]) if -1 < previous < len(candidate_leaves) else None
		is_split: bool = False
		if is_declaration(statement) or candidate_statement is not None and is_declaration(candidate_statement):
			if statement not in declared:
				# 文毎に１度だけ，宣言のトークンの対応先の範囲と其の範囲の候補の文の数を求める
				declared_range: tuple[int, int] = image_range(first_idx, last_idx)
				declared[statement] = (
					declared_range,
					len(
						{
							statement_of(1, candidate_leaves[index]) for index in
							range(declared_range[0], min(declared_range[1] + 1, len(candidate_leaves)))
						}
					)
				)
			(declared_begin, declared_end), spanned = declared[statement]
			is_split = spanned > 1 or candidate_statement is not None and candidate_statement.type != statement.type
			if is_split:
				begin, end = min(begin, declared_begin), max(end, declared_end)
		candidate_end: int = len(candidate_source)
		if candidate_statement is not None:
			# 候補の文も，前のトークンの後のネストした本体の中を含めない
			candidate_end = min(
				[
					candidate_statement.end,
					*(
						child.start for child in candidate_statement.children if (
							child.type in DOC_BODIES or child.type in TRANSFORM_SEQUENCES or child.type in TRANSFORM_BODIES
						) and child.start > candidate_starts[previous]
					)
				]
			)
		# 行末の物の範囲は，候補の前のトークンの文の終わる行の行末迄とする（入力のパーサーが文を分けて読んだ物を含む）
		line_end: int = (
			line_after(max(end, bisect_left(candidate_starts, candidate_end) - 1) if candidate_statement is not None else end)
		)
		if -1 < previous < len(candidate_leaves) and following < len(candidate_leaves) and previous > following:
			# 前後のトークンの対応先が入れ替わった物（入力のパーサーの誤読で前のトークンの対応先がずれた物）は，文中の物は後のトークンの対応先の直前，行末の物は前のトークンの対応先の行の行末に置く
			# 宣言と宣言を見出に持つ文（`for` の初期化子等，分割・統合で宣言が移り得る物）は，後のトークンの対応先を含む候補の宣言の中にも置き得る（整形仕様 6.7，8.2）
			following_statement: Node = statement_of(1, candidate_leaves[following])
			if not take(following, following if is_middle else line_after(previous), key, kept_kinds(is_middle)) and not (
				(is_declaration(statement) or any(is_declaration(child) for child in statement.children)) and
				is_declaration(following_statement) and take(
					bisect_left(candidate_starts, following_statement.start),
					bisect_left(candidate_starts, following_statement.end) - (1 if is_middle else 0),
					key,
					kept_kinds(is_middle)
				)
			) and is_required and not is_unstackable(following, line_after(previous), comment, key, is_middle):
				# 前後のトークンの対応先の外へ移した行末・文中の通常コメントの返戻
				return "コメント破壊"
			continue
		if (
			previous == len(candidate_leaves) or following == len(candidate_leaves) and after_idx < len(original_leaves) or
			previous == following
		):
			# 前後のトークンが消えた（整形仕様 8.6 の消滅した内部のアンカー）物と前後のトークンが同じトークンへ対応する物は，対応先の在る最寄りの前後のトークンの間，其の他は其の文の中（行末の物は其の文の終わる行の行末迄）の，種別を保つ同じ本文の物へ当てる（整形仕様 8.5.3，8.6）
			# 当たらない除けない物は脱落とする（候補のパーサーがコードの字として読んだ物を除く）
			# 最寄りの前後は，前のトークン迄の対応先の最大の後から，後のトークン以後で其れより後に対応先を持つ最初のトークンの対応先迄とする（統合で区切の消えた宣言の物は，前の宣言子と後の宣言子の境界）
			nearest: int = preceding_maxima[before_idx] if before_idx > -1 else -1
			# ヒアドキュメントの本文と終端の行にはコメントを置けない為，最寄りの前は本文を開始した行の最後のトークンとする（整形仕様 8.6 の複数行リテラル）
			while nearest > -1 and (owner := parents[1].get(candidate_leaves[nearest])) is not None and owner.type == "heredoc_body":
				nearest -= 1
			# 文中の物は，後のトークンが残る時（前のトークンだけが消えた物）は最寄りの前後の間に限り，後のトークンが消えた時は其の文の中（アンカーを終える区切・閉トークンの前，整形仕様 8.5.3）も認める
			# 行末の物は，文の最初のトークンの後（文の始まる行の前の行の行末を含めない）の文の終わる行の行末迄も認める
			if not take(nearest + 1, following_above(after_idx, nearest), key, kept_kinds(is_middle)) and (
				is_middle and previous != following and following < len(candidate_leaves) or
				not take(begin if is_middle else begin + 1, end if is_middle else line_end, key, kept_kinds(is_middle))
			) and should_check_drop and is_required and key not in misread and not (
				is_unstackable(nearest + 1, following_above(after_idx, nearest), comment, key, is_middle) or
				is_unstackable(begin + 1, line_end, comment, key, is_middle)
			):
				# 前後のトークンが消えた除けない行末・文中の通常コメントの脱落の返戻
				return "コメント破壊"
			continue
		# 前のトークンの対応先と後のトークンの対応先の間に，前のトークン以前の他のトークンの対応先が在れば（統合で共有した指定へ前のトークンが対応した物），其の物は後のトークン（分割された宣言子）自身のコメントとして後のトークンの直前を隙間とする（整形仕様 8.2）
		lower: int = preceding_maxima[before_idx] if previous < preceding_maxima[before_idx] < following else previous
		if lower != previous:
			lower = following - 1
		first: int = min(lower + 1, begin) if is_split else lower + 1
		last: int = following
		if not is_middle:
			# 行末の物は，アンカーのコードの在る文の終わる行の行末（複数行のリテラル・分割した文の行の行末を含む）迄に置き得る（整形仕様 8.5.3，8.6）
			last = max(last, line_end)
		elif previous > -1 and following < len(candidate_leaves):
			# 文中の物は，分割・統合した宣言の文の物と，後続のコードが次の行へ移った時と，前後のトークンの間に置けない（同じ文の前の物が置けなかった物，パーサーが其の挿入を別の構文と読む位置（再解析で読みが変わる位置）と，入力でトークンの境界を成すコメント（整形仕様 5.3.3））時は，アンカーの直前（文の始まり）からアンカーを終える区切・閉トークン（文の最後のトークン）の前迄に置き得る（整形仕様 8.5.3，8.6）
			is_spread: bool = (
				is_split or statement in displaced or
				bisect_left(newlines, candidate_starts[previous]) < bisect_left(newlines, candidate_starts[following])
			)
			if not is_spread and take(first, last, key, ("middle",)):
				# 前後のトークンの間に置いた物
				continue
			# パーサーが其の挿入を別の構文と読むか，入力でトークンの境界を成すかは，前後のトークンの間に無い物だけを再解析で確かめる
			# 読みの変化を補助の処理系の構造で確かめる言語で其の構造を得れない時は，置けない物として置場を求め，其処に置いた物を未確認とする
			reason: str = ""
			try:
				is_displaced: bool = is_spread or not is_inline_comment_placeable(
					lang,
					candidate_source,
					candidate_leaves[lower].end,
					candidate_starts[following],
					comment.text
				) or is_inline_comment_boundary(lang, comment.source or "", comment)
			except AuxiliaryUnconfirmed as error:
				is_displaced, reason = True, str(error)
			if is_displaced:
				displaced.add(statement)
				# 置き得る位置は，コメントの種別（文中）を保つ（後のトークンが同じ行に在る）次の位置とする（整形仕様 8.2, 8.5.3, 8.6）
				# 前のトークン（アンカー）を含む構文（其の文迄）の始まり（アンカーの直前），後のトークンを含む構文の始まりと終わり，此等とコメントを含む構文を終える区切・閉トークンの前
				# 前後のトークンの間（後続のコードが次の行へ移った物は行末に為る）は，後続のコードが次の行へ移った時・同じ文の前の物が置けなかった時・宣言の分割と統合の時だけとし，其の間に置けない（再解析で読みが変わる，入力でトークンの境界を成す）時は含めない
				# 構文の終わりの後は，其の位置が文の中に在る（文の終わりより前に終わる）構文の物に限る（文の後は同じ構文の中でなく，処理系の読みに依らず置場でない，整形仕様 8.5.3，8.6）
				places: list[int] = []
				for (
					owner,
					is_end_kept
				) in (parents[0].get(comment), False), (original_leaves[before_idx], False), (original_leaves[after_idx], True):
					is_start_kept: bool = owner is not parents[0].get(comment)
					while owner is not None:
						owner_first: int = bisect_left(original_starts, owner.start)
						owner_last: int = bisect_left(original_starts, owner.end) - 1
						if owner_first <= owner_last:
							if is_start_kept:
								places.append(following_images[owner_first])
							if leaf_images[owner_last] < len(candidate_leaves):
								if is_end_kept and owner.end < statement.end:
									places.append(leaf_images[owner_last] + 1)
								if original_leaves[owner_last].type in (")", ";", "]", "}"):
									places.append(leaf_images[owner_last])
						owner = parents[0].get(owner) if owner is not statement else None
				# 後続のコードが次の行へ移った物は文中か行末に為る物（独立行は種別の変更）とする（整形仕様 8.5.3，8.6）
				# 文の間で，コメントと後のトークンの間に在った区切（トークンでもコメントでもない `;` 等の字，間の別のコメントは区切に数えない）が消えた物（同じ構文の中の行内の位置が無い物）だけは独立行も認める
				is_separator_lost: bool = (
					original_starts[after_idx] >= statement.end and is_stray_between(comment_notation_end(comment), original_starts[after_idx])
				)
				spread_kinds: tuple[str, ...] = ("middle", "end", "standalone") if is_separator_lost else ("middle", "end")
				if is_spread and take(first, last, key, spread_kinds):
					# 前後のトークンの間に置いた物
					continue
				if any(take(place, place, key, ("middle",)) for place in places):
					# 置き得る位置に置いた物（置けるかを確かめれない物は未確認）
					unconfirmed = unconfirmed or reason
					continue
				if not is_required or key in unread_keys:
					# 除き得る物
					continue
				# 置き得る位置の何れにも無い文中の通常コメントの返戻
				return "コメント破壊"
			elif (
				is_declaration(statement) and is_merge_scope(statement) and (specification := shared_specification(statement)) and
				specification[0].start <= original_starts[before_idx] and original_leaves[after_idx].end <= specification[-1].end and
				(head := group_head(statement)) is not statement
			):
				# 統合の対象の続く宣言（関数の本体の中で共有する指定が意味の比較で等しい物）の共有する指定の中の物は，統合で其のグループの最初の宣言の共有する指定へ移り得る（型の頭のコメントを複製しない，整形仕様 6.7，8.2）
				# 移る位置は，共有する指定の意味の比較が前後のトークンに対応付けた最初の宣言のトークンの対応先の間とする
				local: dict[Node, Node] = {}
				is_structure_allowed(lang, specification, shared_specification(head), ((), ()), ((), ()), local)
				head_previous: int = group_image(statement, before_idx, head, local)
				head_following: int = group_image(statement, after_idx, head, local)
				if head_previous < head_following < len(candidate_leaves) and take(head_previous + 1, head_following, key, ("middle",)):
					# 統合のグループの最初の宣言へ移った物
					continue
		# 候補のパーサーがコードの字として読み候補のコメントに無い物は，本文の照合が照らす
		if (
			not take(first, last, key, kept_kinds(is_middle)) and is_required and key not in unread_keys and
			not is_unstackable(first, last, comment, key, is_middle)
		):
			# 前後のトークンが残る位置の除けない行末・文中の通常コメントの脱落・本文の改変・前後のトークンの外への移動の返戻
			return "コメント破壊"
	# 全ての独立コメントを後続境界の行の直前に置き，行末・文中のコメントを其の位置に置いた候補（置けるかを確かめれない物は未確認）の返戻
	return unconfirmed

def line_boundary_roots(lang: str, roots: list[Node], adapted: list[Node]) -> list[Node]:
	"""比較用の木が原文の字を改行へ置き換えただけ（言語が行境界と読む字の読替）なら其の木を，其れ以外は原文の木を返す（整形仕様 5.1）
	CSS, SCSS は，字句解析の前処理が改行とするフォームフィード (U+000C) を改行へ置き換えて読み直した木とする（CSS Syntax の `Preprocessing the input stream`）
	原文の文字数 B とフォームフィードの在る CSS, SCSS の再解析の費用 P に対して O(B+P)
	引数：
		lang: 言語キー
		roots: 原文の木
		adapted: 同じ原文から比較用に読み直した木
	戻値：
		原文の位置と言語の行境界で読める木
	"""
	# 字の挿入・削除を伴う読替（文の区切の補い・行連結等）は位置を変える為，原文の木を使う
	text: str = "".join(root.text for root in roots)
	logical: str = "".join(root.text for root in adapted)
	chosen: list[Node] = (
		roots if len(logical) != len(text) or any(left != right and left != "\n" for left, right in zip(logical, text)) else adapted
	)
	if lang in ("css", "scss") and "\f" in (chosen_text := "".join(root.text for root in chosen)):
		lines: str = chosen_text.replace("\f", "\n")
		# フォームフィードを改行へ置き換えた（位置を変えない）木の返戻
		return parse_dump(dump_ast(lines, lang), lines)
	# 行境界の読替だけの木又は原文の木の返戻
	return chosen

def line_end_anchors(
	leaves: list[Node],
	starts: list[int],
	parents: dict[Node, Node],
	newlines: list[int],
	comments: list[Node],
	code: list[int]
) -> list[tuple[Node, int]]:
	"""前に同じ行のコードが在り，終端の後に同じ行のコードが無い行末コメントと，其のアンカーの組を求める（整形仕様 8.1.1）
	コメント数 C・葉の数 N・原文の文字数 B・アンカー迄に除く葉の数の総和 K に対して O(C log(N+B+1)+K)
	引数：
		leaves: 原文の順のコメントでない葉
		starts: 葉の始まりの位置
		parents: ノード毎の親
		newlines: 改行の位置
		comments: 原文の順のコメント
		code: コメントと空白を除いたコードの位置
	戻値：
		行末コメントと，アンカーの葉の番号（前にコードが無ければ -1）
	"""
	# 行末コメントの選択
	end_tags: set[int] = end_tag_starts(leaves)
	found: list[tuple[Node, int]] = []
	for comment in comments:
		line: int = bisect_left(newlines, comment.start)
		before_idx: int = bisect_left(code, comment.start) - 1
		if (
			before_idx > -1 and bisect_left(newlines, code[before_idx]) == line and not is_code_followed(newlines, code, end_tags, comment)
		):
			found.append((comment, line_end_anchor(leaves, starts, parents, comment)))
	# 行末コメントとアンカーの返戻
	return found

def is_comment_continued(lang: str, source: str, position: int, text: str) -> bool:
	"""コメントの終わりへ本文を続けた原文を其の言語のパーサーで読み，続けた本文の全体がコメントの中に収まるかを返す
	原文の文字数 B と再解析の費用 P に対して O(B+P)
	引数：
		lang: 言語キー
		source: 候補の原文
		position: 続ける位置（行コメントの終わり）
		text: 続ける本文
	戻値：
		続けた本文がコードとして読まれなければ真
	"""
	# 区切の空白を挟んで続けた原文の再解析
	joined: str = source[:position] + " " + text + source[position:]
	end: int = position + 1 + len(text)
	roots: list[Node] = parse_dump(dump_ast(joined, LANGS[lang][1] if lang in LANGS else grammar_ext(lang)), joined)
	# 続けた本文を覆うコメントの有無の返戻
	return any(is_comment(node.type) and node.start <= position and end <= node.end for node, _, _ in source_leaves(roots))

def line_end_comment_problem(lang: str, before: list[Node], after: list[Node]) -> str:
	"""行末コメントの本文の字が，候補でアンカーに対応するコードの在る行の行末に残るかを照合する（整形仕様 8.1.1, 8.2, 8.5.3, 8.6）
	アンカーは其の前の最後のコード（区切 `,`, `;` を除く）の葉とし，其の葉で終わる構文の内で意味の比較が対応付けた最も外側の物の対応先が終わる行を候補の行とする為，字の欠落と別の行への移動を拒む
	候補の行の終わりが複数行の値の中に在れば其の値の終わる行とし，候補に本文の字の無い物（除いた物）は置ける位置の有無を通常コメントの照合（整形仕様 8.6）へ任せる
	ノード数 N・意味の比較の費用 S・原文の文字数 B・行末コメント数 C・木の深さ D・アンカーから対応の在る葉迄の葉の数 K・行コメントに続けた囲みを読み直す再解析の費用の総和 R に対して O(N log(N+1)+S+B+C(D log(N+1)+K)+R)
	引数：
		lang: 言語キー
		before: 入力の木
		after: 候補の木
	戻値：
		保持違反の種類，保存時は空文字列
	"""
	# 埋込内容は其の言語の木として同じ照合を行う
	embedded: list[list[Node]] = [
		[node for node, _, _ in source_leaves(roots) if node.type.startswith("embedded:")] for roots in (before, after)
	]
	for original, candidate in zip(*embedded):
		if (
			original.type == candidate.type and
			(problem := line_end_comment_problem(original.type.split(":", 1)[1], original.children, candidate.children))
		):
			# 埋込内容の行末コメントの欠落又は移動の返戻
			return problem
	source, newlines, comments, code = comment_layout(before)
	if lang == "html" or not comments:
		# ドキュメントの内容として別に照合する HTML のコメント（整形仕様 5.6）又はコメントの無い入力の返戻
		return ""
	leaves: list[Node] = [node for node, _, _ in source_leaves(before) if not is_comment(node.type)]
	leaf_starts: list[int] = [node.start for node in leaves]
	parents: dict[Node, Node] = tree_parents(before, True, False)
	candidate_source, candidate_newlines, candidate_comments, candidate_code = comment_layout(after)
	candidate_leaves: list[Node] = [node for node, _, _ in source_leaves(after) if not is_comment(node.type)]
	candidate_starts: list[int] = [node.start for node in candidate_leaves]
	candidate_parents: dict[Node, Node] = tree_parents(after, True, False)
	candidate_anchors: list[tuple[Node, int]] = line_end_anchors(
		candidate_leaves,
		candidate_starts,
		candidate_parents,
		candidate_newlines,
		candidate_comments,
		candidate_code
	)
	required: dict[int, list[Node]] = {}
	# 前にコードの無い行末コメント
	unanchored: set[Node] = { comment for comment, anchor in candidate_anchors if anchor < 0 }
	for comment, anchor in line_end_anchors(leaves, leaf_starts, parents, newlines, comments, code):
		if anchor > -1:
			required.setdefault(anchor, []).append(comment)
		else:
			unanchored.add(comment)
	if unanchored:
		# アンカーと為るコードの無い行末コメントは，区切だけの行を残した候補の其の行末の外に置けない（別の種別又は後の文の行末へ変えて解決しない，整形仕様 8.6）
		# 側毎の，アンカーの無い物と其の他のコメントの本文の数
		counts: list[tuple[Counter[str], Counter[str]]] = []
		for roots, nodes in (before, comments), (after, candidate_comments):
			keys: list[str] = comment_keys(lang, roots)
			counts.append(
				(
					Counter(key for key, node in zip(keys, nodes) if key and node in unanchored),
					Counter(key for key, node in zip(keys, nodes) if node not in unanchored)
				)
			)
		if any(counts[1][1][key] > counts[0][1][key] for key in counts[0][0]):
			# アンカーの無い行末コメントを別の種別又は別の行へ置いた候補の返戻
			return "コメント破壊"
	if not required:
		# 行末コメントの無い入力の返戻
		return ""
	# アンカーの候補の対応先は意味の比較が対応付けた構文から引く（波括弧の除去・末尾の返戻の補完・宣言の分割と統合等で候補の構文が変わる物を含む，整形仕様 6.5，6.6，6.7，8.2）
	# 意味の比較が木の対応で保存を確かめない木の組は，正規形の等しい構文をアンカーに揃えた対応から引く（対応を持てない区間の葉は対応の無い葉とする）
	if (correspondence := structure_correspondence(lang, before, after)) is None:
		correspondence = aligned_correspondence(lang, before, after)[0]
	def last_code(node: Node) -> int:
		"""構文の最後のコード（区切 `,`, `;` を除く）の葉の番号を求める
		葉の数 N と構文の終わりの区切の数 K に対して O(log(N+1)+K)
		引数：
			node: 入力の構文
		戻値：
			葉の番号，無ければ -1
		"""
		idx: int = bisect_left(leaf_starts, node.end) - 1
		while idx > -1 and leaves[idx].text in (",", ";") and leaves[idx].start >= node.start:
			idx -= 1
		# 葉の番号の返戻
		return idx if idx > -1 and leaves[idx].start >= node.start else -1
	def image_at(position: int) -> tuple[Node|None, Node]:
		"""入力の葉と其の葉で終わる構文の内で，対応の在る最も外側の物の対応先を求める
		其の葉で終わる祖先の数 D・葉の数 N に対して O(D log(N+1))
		引数：
			position: 入力の葉の番号
		戻値：
			対応先（無ければ `None`）と，其の葉で終わる最も外側の構文
		"""
		node: Node = leaves[position]
		outer: Node|None = node if node in correspondence else None
		while (parent := parents.get(node)) is not None and last_code(parent) == position:
			node = parent
			# 閉じを持たない文の並びは，候補で後に文（補った返戻等）を持ち得る為，其の葉で終わる構文としない
			if node in correspondence and not (
				node.type in EMPTY_STATEMENT_LISTS | TRANSFORM_SEQUENCES and (node.children[-1].kind == "N" or node.children[-1].text == ";")
			):
				outer = node
		# 対応先と最も外側の構文の返戻
		return correspondence[outer] if outer is not None else None, node
	pairs: list[tuple[int, Node]] = []
	for anchor in required:
		# アンカーの対応先，無ければ同じ行の前の葉の対応先とする
		target, enclosing = image_at(anchor)
		position: int = anchor - 1
		anchor_line: int = bisect_left(newlines, leaves[anchor].start)
		# 除いた括弧の開きの直後の行末コメントは，括弧の前の葉でなく括弧の内側の最初の葉に所属する（括弧の内側のコメントの関係の保持，整形仕様 8.2）
		if (
			target is None and leaves[anchor].text == "(" and (wrapper := parents.get(leaves[anchor])) is not None and
			wrapper.start == leaves[anchor].start and wrapper not in correspondence
		):
			target = next(
				(correspondence[leaf] for leaf in leaves[anchor + 1:bisect_left(leaf_starts, wrapper.end)] if leaf in correspondence),
				None
			)
		while target is None and position > -1 and bisect_left(newlines, leaves[position].start) == anchor_line:
			target = image_at(position)[0]
			position -= 1
		# アンカーで終わる構文を除いた物（波括弧を除いた本体等）は，其の構文の中の前の葉の対応先とする（構文の閉じの後の行末コメントは其の構文の末尾，整形仕様 8.1.1）
		while target is None and position >= bisect_left(leaf_starts, enclosing.start):
			target = image_at(position)[0]
			position -= 1
		# 同じ行のコードを意味の比較が後の構文へ読み替えた物（宣言の頭の修飾語・除いた波括弧の前の語等）は，其の後の対応の在る最初の葉の対応先とする
		position = anchor + 1
		# 探す範囲は，アンカーの葉を含み其の行の後へ続く最も内側の構文の中とする
		anchor_end: int = newlines[anchor_line] if anchor_line < len(newlines) else len(source)
		scope: Node|None = parents.get(leaves[anchor])
		while scope is not None and scope.end <= anchor_end:
			scope = parents.get(scope)
		limit: int = bisect_left(leaf_starts, scope.end) if scope is not None else len(leaves)
		while target is None and position < limit:
			target = correspondence.get(leaves[position])
			position += 1
		if target is None:
			# 意味の比較がアンカーの構文を対応付けず，候補の行を定めれないコメントの記録
			UNCHECKED_POSITIONS.append(lang + ": " + required[anchor][0].text[:40] + " | " + "".join(root.text for root in after)[:40])
			continue
		pairs.append((anchor, target))
	comment_starts: list[int] = [node.start for node in candidate_comments]
	# 候補のノード毎の，最も近い値の構文（文字列・語の配列等）の祖先（無ければ `None`，初めて引く時に辿った道の全てのノードに記録する）
	value_ancestors: dict[Node, Node|None] = {}
	def value_above(node: Node) -> Node|None:
		"""候補のノードの最も近い値の構文の祖先を返す
		初めて辿るノードの数に比例し，全ての呼出の和は候補のノード数 N に対して O(N)
		引数：
			node: 候補のノード
		戻値：
			値の構文の祖先，無ければ `None`
		"""
		path: list[Node] = []
		current: Node|None = node
		while current is not None and current not in value_ancestors:
			path.append(current)
			parent: Node|None = candidate_parents.get(current)
			if parent is not None and VALUE_LEAF_TYPES.search(parent.type):
				value_ancestors[current] = parent
				break
			current = parent
		found: Node|None = value_ancestors.get(current) if current is not None else None
		for part in path:
			value_ancestors.setdefault(part, found)
		# 値の構文の祖先の返戻
		return value_ancestors[node]
	def value_end(position: int) -> int:
		"""候補の改行を本文に含むコメント・葉（文字列の本文等），又は改行の前後の葉を共に含む値の構文（語の配列等）の終わりを求める
		改行の前の葉を含み改行より前に終わる値の構文の数 V・葉の数 N に対して O(V+log(N+1))（初回は `value_above` の費用）
		引数：
			position: 候補の改行の位置
		戻値：
			コメント・値の葉・構文の終わり，無ければ -1
		"""
		if (found := bisect_right(comment_starts, position) - 1) > -1 and comment_notation_end(candidate_comments[found]) > position:
			# 改行を含む複数行のコメントの終わりの返戻
			return comment_notation_end(candidate_comments[found])
		idx: int = bisect_right(candidate_starts, position) - 1
		if idx < 0:
			# 前の葉の無い改行の返戻
			return -1
		# 改行を含む葉か，改行を含む最も近い値の構文（値でない構文は辿らない）
		node: Node|None = candidate_leaves[idx] if candidate_leaves[idx].end > position else value_above(candidate_leaves[idx])
		while node is not None and node.end <= position:
			node = value_above(node)
		# 改行を含む値の終わりの返戻
		return node.end if node is not None else -1
	candidate_chars: Counter[str] = word_chars(*(node.text for node in candidate_comments))
	placements: dict[int, list[Node]] = {}
	first_ends: dict[int, int] = {}
	for anchor, candidate in pairs:
		chars: Counter[str] = word_chars(*(comment.text for comment in required[anchor]))
		if chars - candidate_chars:
			# 候補に本文の字の無いコメント（除いた物）は，置ける位置の有無を通常コメントの照合で照らす（整形仕様 8.6）
			continue
		# 候補の構文の終わりは，入力のアンカーと同じく区切を除いた最後の葉の終わりとする
		last_idx: int = bisect_left(candidate_starts, candidate.end) - 1
		while last_idx > -1 and candidate_leaves[last_idx].text in (",", ";") and candidate_leaves[last_idx].start > candidate.start:
			last_idx -= 1
		end: int = (
			candidate_code[bisect_left(candidate_code, candidate_leaves[last_idx].end) - 1] + 1 if
			last_idx > -1 and candidate_leaves[last_idx].start >= candidate.start else
			candidate.end
		)
		line: int = bisect_left(candidate_newlines, end)
		# 行の終わりが複数行の値の葉（文字列の本文等）の中に在り，其の行に入力の字が無ければ，其の葉の終わる行の行末とする（置けない位置の次の行末，整形仕様 8.5.4，8.6）
		# 行の終わりの改行から始まる葉（ヒアドキュメントの本文等）の前に置いた物は其の行の物とする
		while line < len(candidate_newlines) and (literal_end := value_end(candidate_newlines[line])) > -1 and chars - word_chars(
			*(
				node.text for node in candidate_comments[bisect_left(comment_starts, end):bisect_left(comment_starts, candidate_newlines[line])]
			)
		):
			end = literal_end
			line = bisect_left(candidate_newlines, end)
		placements.setdefault(line, []).extend(required[anchor])
		first_ends[line] = min(first_ends.get(line, end), end)
	# 候補の行毎の，其の行にアンカーの在る行末コメント（区切だけの行を残した候補の，其の行の物を含む）
	anchored: dict[int, list[Node]] = {}
	for comment, anchor in candidate_anchors:
		if anchor > -1:
			anchored.setdefault(bisect_left(candidate_newlines, comment_notation_end(candidate_leaves[anchor])), []).append(comment)
	# 候補の各行で，対応した要素の内で最初に終わる物より後の其の行の行末コメント（終端の後に同じ行のコードが続かない物，整形仕様 8.1.1）の字が，入力の字を含むかの照合（文中コメントへの種別の変更を拒む，整形仕様 8.2，8.5.3，8.6）
	for line, placed in placements.items():
		trailing: list[Node] = [node for node in anchored.get(line, []) if node.start >= first_ends[line]]
		available: Counter[str] = word_chars(*(node.text for node in trailing))
		words: set[str] = { word for node in trailing for word in re.findall(r"\w+", node.text) }
		line_comment: Node|None = (
			next((node for node in reversed(trailing) if not node.text.startswith(ENCLOSED_COMMENT_OPENERS)), None)
		)
		chars: Counter[str] = Counter()
		for comment in placed:
			# 行コメントに続けて置くと本文の一部がコードとして読まれる囲みのコメントだけは，全体の脱落を許す（整形仕様 8.6）
			if not (
				comment.text.startswith(ENCLOSED_COMMENT_OPENERS) and line_comment is not None and
				words.isdisjoint(re.findall(r"\w+", comment.text)) and
				not is_comment_continued(lang, candidate_source, line_comment.end, comment.text)
			):
				chars.update(word_chars(comment.text))
		if chars - available:
			# 要素の行末コメントの本文の欠落又は別の行への移動の返戻
			return "コメント破壊"
	# 行末コメントの保持を満たす結果の返戻
	return ""

def classify(lang: str, before_roots: list[Node], after_roots: list[Node], input_index: DocIndex|None = None) -> str:
	"""整形前後の木グループを比較し破壊種別（"" は保存）を判定する
	木グループのノード数 N・内容の総文字数 B・マクロ等の保護する観測の照合費用 P・C 系のコメントを残した読直の再解析費用 R に対して最悪 O(N²+NB+P+R)
	引数：
		lang: 言語キー
		before_roots: 整形前の木グループ
		after_roots: 整形後の木グループ
		input_index: 行幅間で共有する入力側の観測
	戻値：
		破壊種別又は補助解析の未確認と理由（保存時は空文字列）
	"""
	# 記録を跨ぐ括弧・クォートの中の積んだ記号は区切でない為，共有の観測を作る前に本文の読みを確定する
	# 候補も，行形式へ変えて記録を分けた通常コメントの列の括弧・クォートを其の列の本文全体で取る（整形仕様 8.3.3，8.5.5 の次の整形での読み）
	if stacked_comment_context(lang, before_roots):
		input_index = None
	stacked_comment_context(lang, after_roots)
	# 構造の正規化と補助解析より先に，生の条件行・欠落コメント・増えた空文を照合する
	if problem := source_preservation_problem(lang, before_roots, after_roots):
		# 正規化より先に確認した保持違反の返戻
		return problem
	if lang in ("typescript", "tsx"):
		empty_counts: list[int] = []
		for roots in before_roots, after_roots:
			count: int = 0
			pending: list[Node] = list(roots)
			while pending:
				node: Node = pending.pop()
				count += node.type == "empty_statement" and node.field not in ("alternative", "body", "consequence")
				pending.extend(node.children)
			empty_counts.append(count)
		if empty_counts[1] > empty_counts[0]:
			# 文法上必要な本体以外の空文の増加の返戻
			return "余分な空文"
	if lang == "html" and html_whitespace_signature(before_roots) != html_whitespace_signature(after_roots):
		# 本文又は表示される空白の境界の破壊の返戻
		return "構造差"
	# 構造と保護内容の照合
	if lang == "ruby":
		before_roots = ruby_comparison_roots(before_roots)
		after_roots = ruby_comparison_roots(after_roots)
		input_index = None
	before_observations: tuple[tuple[str, ...], tuple[str, ...]]|None = (
		source_observation_signature(before_roots, lang),
		protected_observation_signature(before_roots, lang)
	)
	after_observations: tuple[tuple[str, ...], tuple[str, ...]]|None = (
		source_observation_signature(after_roots, lang),
		protected_observation_signature(after_roots, lang)
	)
	observed_before: list[Node] = before_roots
	observed_after: list[Node] = after_roots
	# 物理位置と原文の観測を，論理行への適応より先に照合する
	# 加減算は演算子の前後の空白で成立し（`calc()` 等の値），文法が加減算と読む形と読まない形の間で空白を変えると値の意味が変わる
	if (
		before_observations != after_observations or
		lang in SPACED_SUM_READINGS and spaced_sum_readings(lang, before_roots) != spaced_sum_readings(lang, after_roots)
	):
		# 物理位置又はテキストの観測が異なる場合と，加減算の読みを変えた空白の構造差の返戻
		return "構造差"
	if lang in ("c", "cpp", "h"):
		input_directives, input_comments, input_inner, input_chars = cpp_directive_observation(before_roots, lang in ("cpp", "h"))
		output_directives, output_comments, output_inner, output_chars = cpp_directive_observation(after_roots, lang in ("cpp", "h"))
		if input_directives != output_directives:
			# 生の解析が条件の終端を誤読しても，指示の本文を次の行へ越境させない
			# 条件の終端の観測が異なる場合の構造差の返戻
			return "構造差"
		# 物理行で前にコードの在る指示の中のコメント（行末・文中の物）は，指示の列の一致が定める対応で，種別を保って候補の同じ指示の中に置く（整形仕様 8.1.1, 8.2, 8.5.3, 8.6）
		# 候補に本文の字の無いコメント（除いた物）は，置ける位置の有無を通常コメントの照合で照らす（整形仕様 8.6）
		candidate_chars: Counter[str] = word_chars(*output_comments)
		for (required_chars, _), (_, kept) in zip(input_chars, output_chars):
			if not required_chars - candidate_chars and required_chars - kept:
				# 指示の中のコメントを別の行へ移した場合のコメント破壊の返戻
				return "コメント破壊"
		for (
			required,
			original,
			available
		) in (input_inner, input_comments, output_comments), (output_inner, output_comments, input_comments):
			counts: Counter[str] = Counter(original)
			candidate_counts: Counter[str] = Counter(available)
			remaining: Iterator[str] = iter(available)
			if (
				any(counts[part] > candidate_counts[part] for part in required) or
				not all(any(part == candidate for candidate in remaining) for part in required)
			):
				# 指示の中の説明の脱落・追加・順序の変更の場合のドキュメント破壊の返戻
				return "ドキュメント破壊"
	documentation_before: list[Node] = before_roots
	documentation_after: list[Node] = after_roots
	if (adapted := repair_comparison_source(lang, comparison_roots(lang, before_roots))) is not before_roots:
		before_roots = adapted
		input_index = None
	after_roots = repair_comparison_source(lang, comparison_roots(lang, after_roots))
	if before_roots is not observed_before:
		before_observations = None
	if after_roots is not observed_after:
		after_observations = None
	if lang == "java":
		# Java の説明対象とコメント境界は，トークン化前の Unicode 展開で確定する
		documentation_before, documentation_after = before_roots, after_roots
	if lang == "ruby" and heredoc_signature(before_roots) != heredoc_signature(after_roots):
		# 通常の文列へ読み替えないヒアドキュメントの内容差の返戻
		return "内容破壊"
	has_native_match: bool = (
		lang in ("c", "cpp", "h") and cpp_token_signature(before_roots, True) == cpp_token_signature(after_roots, True)
	)
	if lang in ("json", "jsonc"):
		native: str|None = json_structure(before_roots)
		candidate_structure: str|None = json_structure(after_roots)
		if candidate_structure is None:
			# JSON として読めない候補の構文破壊の返戻
			return "構文破壊"
		has_native_match = native is not None and native == candidate_structure
	if lang == "python" and (native := python_structure(before_roots)) is not None:
		candidate_structure: str|None = python_structure(after_roots)
		if candidate_structure is not None and native != candidate_structure:
			# 実際の優先順位・真偽値化の回数を，誤読した木の一致で打ち消さない
			# 優先順位又は真偽値化の回数が異なる場合の構造差の返戻
			return "構造差"
		has_native_match = native == candidate_structure
	auxiliary_problem: str = ""
	if parser := AUXILIARY_PARSERS.get(lang):
		# 通常の照合で確定しない構文だけを補助解析へ渡す
		has_native_match = (
			not has_error(after_roots) and is_structure_allowed(lang, before_roots, after_roots, before_observations, after_observations)
		)
		if not has_native_match:
			auxiliary_problem = parser.compare(before_roots, after_roots)
			if auxiliary_problem == "構造差":
				# 受理済の入力に対する候補の不一致の返戻
				return auxiliary_problem
			has_native_match = not auxiliary_problem
	if not has_native_match and not auxiliary_problem and has_error(after_roots):
		if not has_error(before_roots):
			# 完成候補で初めて生じたエラーを，保護領域へ読み替えない
			# 候補で初めてエラーが生じた場合の構文破壊の返戻
			return "構文破壊"
		# 部分整形の照合は比較用の適応を自身で１度だけ行う為，適応前の木を渡す
		problem, reason = partial_structure(lang, observed_before, observed_after)
		if problem or reason:
			# 保護領域又は外側の対応を確認出来ない結果の返戻
			return problem or "構文破壊"
		has_native_match = True
	if (
		not has_native_match and not auxiliary_problem and
		not is_structure_allowed(lang, before_roots, after_roots, before_observations, after_observations)
	):
		if content_signature(before_roots) != content_signature(after_roots):
			# 構造とデコード値で同値を確認出来ない本文差の返戻
			return "内容破壊"
		# 保存条件を満たす許可変換に対応しない構造差の返戻
		return "構造差"
	if (translated := c_documentation_roots(lang, documentation_before)) is not documentation_before:
		documentation_before = translated
		stacked_comment_context(lang, documentation_before)
		input_index = None
	if (translated := c_documentation_roots(lang, documentation_after)) is not documentation_after:
		# 読み直した候補の木も，通常コメントの列の括弧・クォートを其の列の本文全体で取る（整形仕様 8.3.3，8.5.5）
		documentation_after = translated
		stacked_comment_context(lang, documentation_after)
	if not is_documentation_preserved(lang, documentation_before, documentation_after, input_index):
		# 説明対象・構造・本文・出現順の破壊の返戻
		return "ドキュメント破壊"
	if problem := doc_spelling_problem(lang, observed_before, observed_after, False, has_error(before_roots)):
		# 同義の記法の揃え又は記法の保持の違反の返戻
		return problem
	# 行末コメントは，言語が行境界と読む字を読み替えた木で照らす（整形仕様 5.1）
	line_before: list[Node] = line_boundary_roots(lang, observed_before, before_roots)
	# 通常コメントは，言語の行境界だけを読んだ木と，比較用に読み直した木（Unicode のエスケープ等を読んだ物）の両方で破壊を確かめる
	# 読み直し（文の区切の補い等）は字を足し・除く為，一方の読みだけに現れる違いは読直の物とする
	line_after: list[Node] = line_boundary_roots(lang, observed_after, after_roots)
	reread: list[tuple[list[Node], list[Node]]] = []
	def reread_roots() -> tuple[list[Node], list[Node]]:
		"""比較用に読み直した入力と候補の木を１度だけ作る
		C 系の比較用の読直は翻訳段階でコメントを空白へ置き換える為，コメントを残した読み直しとする
		CSS, SCSS はフォームフィードを行境界として読む木とする (`line_boundary_roots`)
		初回は再解析の費用 R に対して O(R)，以降は O(1)
		戻値：
			比較用に読み直した入力と候補の木
		"""
		if not reread:
			reread.append(
				(
					repair_comparison_source(lang, comparison_roots(lang, observed_before, should_preserve_comments=True)),
					repair_comparison_source(lang, comparison_roots(lang, observed_after, should_preserve_comments=True))
				) if
				lang in ("c", "cpp", "h") else
				(line_boundary_roots(lang, before_roots, before_roots), line_boundary_roots(lang, after_roots, after_roots))
			)
		# 読み直した木の返戻
		return reread[0]
	if problem := line_end_comment_problem(lang, line_before, line_after):
		reread_before, reread_after = reread_roots()
		# 行境界の読みのパーサーがコードをコメントと読む物（文字列の中のコメントの記号等）は，コメントを残して別に読み直した木（C 系の翻訳段階の読直）が在れば其の木でも照らし，両方の読みで拒む物を拒む
		if reread_before is before_roots or line_end_comment_problem(lang, reread_before, reread_after):
			# 行末コメントの欠落・移動の返戻
			return problem
	if problem := standalone_comment_problem(lang, line_before, line_after, documentation_before, reread_roots):
		reread_before, reread_after = reread_roots()
		# 読直が失うコメントと前処理の指示の中のコメントは其の読みで照らせない為，行境界の読みの候補に其の本文が在る事を求め，其の位置は行境界の読みで照らす
		if standalone_comment_problem(
			lang,
			reread_before,
			reread_after,
			documentation_before,
			None,
			True,
			None,
			False,
			tuple(roots[0].source or roots[0].text if roots else "" for roots in (line_before, line_after))
		) or unread_comment_problem(lang, line_before, reread_before, line_after) or (
			lost := unread_comments(line_before, reread_before, True) |
			{ node for node, _, _ in source_leaves(line_before) if is_comment(node.type) and directive_span(lang, node) is not None }
		) and standalone_comment_problem(lang, line_before, line_after, documentation_before, None, False, lost):
			# 通常コメントの本文・種別・順の破壊の返戻
			return problem
	# 独立した保持条件も満たした上で保存又は未確認を返す
	# 独立した保持条件を満たした保存又は未確認の返戻
	return auxiliary_problem

def protected_cpp_directives(roots: list[Node], can_splice_after_spaces: bool) -> tuple[str, ...]:
	"""裸のバックスラッシュ又は複数行の生文字列を持つ前処理の単位を，物理ソースから独立に取得する
	本文長 B・生文字列数 R に対して O(B+R log(B+1))
	引数：
		roots: 翻訳前のソースを保持する木
		can_splice_after_spaces: バックスラッシュと改行の間の水平空白を行継続に含めるか（C++23 の翻訳段階２）
	戻値：
		論理行の終端を除く，保護が必要な前処理本文の原文順の列
	"""
	# 行継続を１度だけ読み，原文位置を同じ読取の対応表へ保つ
	text: str = "".join(root.text for root in roots)
	source: CppSource = cpp_source(text, can_splice_after_spaces)
	protected: list[str] = []
	start: int = -1
	is_start: bool = True
	has_backslash: bool = False
	has_multiline_literal: bool = False
	for token in cpp_phase_tokens(source.text):
		if token.kind == "space":
			if line_end := re.search(r"[\r\n]", token.text):
				if start > -1 and (has_backslash or has_multiline_literal):
					protected.append(text[start:source.offsets[token.start + line_end.start()]])
				start, is_start, has_backslash, has_multiline_literal = -1, True, False, False
		elif token.kind != "comment":
			if is_start and cpp_token_role(token.text) == "#":
				start = source.offsets[token.start]
			if start > -1:
				has_backslash = token.kind == "punct" and token.text == "\\"
				has_multiline_literal |= bool(
					token.kind == "literal" and CPP_RAW_HEAD.match(token.text) and any(char in token.text for char in "\r\n")
				)
			is_start = False
	if start > -1 and (has_backslash or has_multiline_literal):
		protected.append(text[start:])
	# 不透明な本文の逐語の照合に使う列の返戻
	return tuple(protected)

# 内容に改行を持てる C# のリテラルのノード型
CSHARP_MULTILINE_LITERALS: frozenset[str] = (
	frozenset(("interpolated_string_expression", "raw_string_literal", "verbatim_string_literal"))
)

def multiline_literal_spans(lang: str, roots: list[Node], text: str) -> list[tuple[int, int]]:
	"""内容に改行を持てる閉じたリテラルの範囲を原文順に求める（中の改行は値の為，改行の正規化から除く，整形仕様 5.1.1）
	C 系の生文字列は，接頭辞と引用符の間の行連結をパーサーが読まない為，行連結を反映したトークンから求める
	ノード数 N・原文の文字数 B に対して O(N+B)
	引数：
		lang: 対象言語
		roots: 原文の木
		text: 原文
	戻値：
		閉じたリテラルの範囲
	"""
	if lang in ("c", "cpp", "h"):
		# 終端の区切を持つ生文字列の範囲の返戻
		return [
			(token.start, token.end) for token in cpp_tokens(text, lang in ("cpp", "h")) if token.kind == "literal" and
			(head := CPP_RAW_HEAD.match(token.text)) and token.text.endswith(f"){head.group(1)}\"", head.end())
		]
	# エラーを含まない C# のリテラルの収集
	spans: list[tuple[int, int]] = []
	pending: list[Node] = list(reversed(roots))
	while pending:
		node: Node = pending.pop()
		if node.type not in CSHARP_MULTILINE_LITERALS:
			pending.extend(reversed(node.children))
		elif not has_error([node]):
			spans.append((node.start, node.end))
	# 収集した範囲の返戻
	return spans

def newline_unified_roots(lang: str, roots: list[Node]) -> list[Node]:
	"""CR, CRLF の内，内容に改行を持てる閉じたリテラルの外の物を LF へ読み替えた木を返す（整形仕様 5.1.1, 5.4）
	閉じないリテラルはトークンでない為，其の中の改行も入力の改行の正規化に従う
	ノード数 N・原文の文字数 B・再解析の費用 P に対して O(N+B+P)（読み替える改行が無ければ O(B)）
	引数：
		lang: 対象言語
		roots: 原文の木
	戻値：
		改行を揃えた原文の木（読み替える改行が無ければ元の木）
	"""
	# 読み替える改行の有無の確認
	text: str = "".join(root.text for root in roots)
	if "\r" not in text or lang not in ("c", "cpp", "csharp", "h"):
		# 元の木の返戻
		return roots
	# 値を持つ閉じたリテラルの外の改行の読替
	pieces: list[str] = []
	cursor: int = 0
	for start, end in multiline_literal_spans(lang, roots, text):
		pieces += [re.sub(r"\r\n?", "\n", text[cursor:start]), text[start:end]]
		cursor = end
	unified: str = "".join(pieces) + re.sub(r"\r\n?", "\n", text[cursor:])
	# 改行を揃えた原文の木の返戻
	return parse_dump(dump_ast(unified, parser_ext(lang)), unified)

def partial_structure(lang: str, before: list[Node], after: list[Node]) -> tuple[str, str]:
	"""保護領域の保持と其の外側の変換を，完成候補の独立した記録と比較する
	C 系は入力側と同じ適応（リンケージの囲み，宣言の修飾語）で保護領域を求める（整形仕様 5.2, 5.4）
	ノード数 N・本文長 B・通常の比較費用 P に対して O(N+B+P)
	引数：
		lang: 対象言語
		before: 入力の木
		after: 完成候補の木
	戻値：
		保持違反と，対応を確定出来ない場合の理由
	"""
	# 入力側の適応を経た保護領域の照合
	if problem := source_preservation_problem(lang, before, after):
		# 生の本文の保持違反の返戻
		return problem, ""
	if lang == "css":
		before_masked, before_parts = css_misread_masked_source(before)
		after_masked, after_parts = css_misread_masked_source(after)
		if before_parts != after_parts:
			# 不正な規則・宣言の本文の変更・欠落・順序違反の返戻
			return "保護本文破壊", ""
		if before_parts:
			masked_roots: list[list[Node]] = [
				parse_dump(dump_ast(masked, grammar_ext(lang)), masked) for masked in (before_masked, after_masked)
			]
			# 不正な規則・宣言を伏せた木の照合結果の返戻
			return partial_structure_core(lang, masked_roots[0], masked_roots[1], masked_roots[0], masked_roots[1])
	unified_before: list[Node] = newline_unified_roots(lang, before)
	unified_after: list[Node] = newline_unified_roots(lang, after)
	if lang not in ("c", "cpp", "h"):
		# 入力側の適応を要しない言語の照合結果の返戻
		return partial_structure_core(lang, unified_before, unified_after, unified_before, unified_after)
	if protected_cpp_directives(before, lang in ("cpp", "h")) != protected_cpp_directives(after, lang in ("cpp", "h")):
		# 前処理トークンの一致だけで，保護本文の空白やコメントの改変を許可しない
		# 物理的な保護本文を変更した候補の拒否の返戻
		return "保護本文破壊", ""
	before_masked, before_linkage = linkage_masked_source("".join(root.text for root in unified_before), lang in ("cpp", "h"))
	after_masked, after_linkage = linkage_masked_source("".join(root.text for root in unified_after), lang in ("cpp", "h"))
	if before_linkage != after_linkage:
		# 伏せたリンケージの囲みの本文・所属の変更の返戻
		return "保護境界破壊", ""
	adapted: list[list[Node]] = [
		parse_dump(dump_ast(masked, grammar_ext(lang)), masked) for masked in (before_masked, after_masked)
	]
	# ドキュメントの説明対象も，同じ文法と宣言の修飾語の読みで求める
	documented: list[list[Node]] = []
	for roots in unified_before, unified_after:
		text: str = "".join(root.text for root in roots)
		documented.append(
			declaration_macro_roots(lang, c_documentation_roots(lang, parse_dump(dump_ast(text, grammar_ext(lang)), text)), True)
		)
	# 適応した木の照合結果の返戻
	return partial_structure_core(lang, adapted[0], adapted[1], documented[0], documented[1])

def partial_structure_core(
	lang: str,
	before: list[Node],
	after: list[Node],
	documented_before: list[Node],
	documented_after: list[Node]
) -> tuple[str, str]:
	"""保護領域の保持と其の外側の変換を，入力側の適応を経た木で比較する
	ノード数 N・本文長 B・通常の比較費用 P に対して O(N+B+P)
	引数：
		lang: 対象言語
		before: 入力の適応した木
		after: 完成候補の適応した木
		documented_before: 入力の翻訳前の木（C 系のドキュメントの照合に使う）
		documented_after: 完成候補の翻訳前の木
	戻値：
		保持違反と，対応を確定出来ない場合の理由
	"""
	# 部分整形の保護内容の照合
	before = repair_comparison_source(lang, comparison_roots(lang, before, True))
	after = repair_comparison_source(lang, comparison_roots(lang, after, True))
	original: tuple[tuple[str, str, str, str], ...]
	candidate: tuple[tuple[str, str, str, str], ...]
	left, original = protected_error_tree(lang, before)
	right, candidate = protected_error_tree(lang, after)
	if lang == "html":
		# HTML の CR は入力の前処理で LF に為り，保護本文の改行様式の差を内容の差としない
		original = tuple(tuple(re.sub(r"\r\n?", "\n", part) for part in fact) for fact in original)
		candidate = tuple(tuple(re.sub(r"\r\n?", "\n", part) for part in fact) for fact in candidate)
	if original != candidate:
		if "".join(root.text for root in before) == "".join(root.text for root in after):
			# 原文が同じで解析範囲だけが異なる場合は未確認として返す
			# 同じ原文で解析範囲が異なる場合の未確認の返戻
			return "", "原文は同じだが，パーサーの領域分割の対応が未確定"
		if tuple(fact[1] for fact in original) == tuple(fact[1] for fact in candidate):
			# 同じ本文に接するトークンの変更は保持違反として返す
			# 保護本文に接するトークンが変わる場合の境界破壊の返戻
			return "保護境界破壊", ""
		# 本文の変更・欠落・順序違反の返戻
		return "保護本文破壊", ""
	if not is_documentation_preserved(
		lang,
		documented_before if lang in ("c", "cpp", "h") else before,
		documented_after if lang in ("c", "cpp", "h") else after
	):
		# 保護領域の外のドキュメントの欠落の返戻
		return "ドキュメント破壊", ""
	# エラーを持つ定義のドキュメントの記法の保持と，其の他の定義の同義の記法の揃え（整形仕様 8.4.8，8.5.2）
	if problem := doc_spelling_problem(
		lang,
		documented_before if lang in ("c", "cpp", "h") else before,
		documented_after if lang in ("c", "cpp", "h") else after,
		True
	):
		# 記法の保持又は揃えの違反の返戻
		return problem, ""
	if not is_structure_allowed(lang, left, right):
		if lang in ("css", "scss") and protected_observation_signature(before, lang) != protected_observation_signature(after, lang):
			# 保護内容の差を，外側の空白の選択表現として受理しない
			# 保護内容が異なる場合の内容破壊の返戻
			return "内容破壊", ""
		# 未登録の読違又は変換を，対象外の領域へ吸収しない
		# 未登録の読違又は変換の場合の構造差の返戻
		return "構造差", ""
	# 保護本文・境界と外側の構造の一致の返戻
	return "", ""

def swift_type_names(roots: list[Node]) -> tuple[str, ...]:
	"""処理系の構文ダンプが省く型の綴りも，出現順を含めて照合する
	複数の名前を持つ宣言は共有する指定と型注記を宣言子毎に読み，宣言の分割・統合で列を変えない（整形仕様 6.7）
	ノード数 N・本文長 B に対して O(N+B)
	引数：
		roots: 原文の構文木
	戻値：
		通常コメント以外の名前の列
	"""
	# 複数の名前を持つ宣言の，宣言子毎の本文への展開
	text: str = "".join(root.text for root in roots)
	pieces: list[str] = []
	cursor: int = 0
	pending: list[Node] = list(reversed(roots))
	while pending:
		node: Node = pending.pop()
		children: list[Node] = [child for child in node.children if not is_comment(child.type)]
		starts: list[int] = (
			[idx for idx, child in enumerate(children) if child.type == "pattern"] if node.type == "property_declaration" else []
		)
		if len(starts) < 2:
			pending.extend(reversed(node.children))
			continue
		prefix: list[str] = [child.text for child in children[:starts[0]]]
		declarators: list[str] = []
		shared: list[Node] = []
		# 初期化の無い連続した名前に限り，後の名前の型注記を共有する
		for start, end in reversed([*zip(starts, [*starts[1:], len(children)])]):
			group: list[Node] = [child for child in children[start:end] if child.type != ","]
			if any(child.type == "=" for child in group):
				shared = []
			elif len(group) == 2 and group[1].type == "type_annotation":
				shared = group[1:]
			elif len(group) == 1:
				group += shared
			declarators.append(" ".join([*prefix, *(child.text for child in group)]))
		pieces += [text[cursor:node.start], "\n".join(reversed(declarators)), "\n"]
		cursor = node.end
	pieces.append(text[cursor:])
	# Swift の型名の観測の収集
	# １６進の浮動小数を整数より先に読み，数値の後続のメンバー・範囲端を残す
	number_prefix: str = (
		r"^(?:0[xX][0-9a-fA-F_]+(?:\.[0-9a-fA-F_]+)?[pP][+-]?[0-9_]+|"
		r"0[xX][0-9a-fA-F_]+|0[bB][01_]+|0[oO][0-7_]+|"
		r"[0-9][0-9_]*(?:\.[0-9_]+)?(?:[eE][+-]?[0-9_]+)?)"
	)
	# 数値の接頭部を除き，通常コメント以外の名前の列の返戻
	return tuple(
		word for token in cpp_tokens("".join(pieces)) if token.kind != "comment" for word in
		re.findall(r"[^\W\d]\w*", re.sub(number_prefix, "", token.text) if token.kind == "number" else token.text) if word not in
		("let", "return", "var")
	)

def auxiliary_address(match: re.Match[str]) -> str:
	"""実行アドレスを本文と区別出来る内部マーカーへ変える
	引数：
		match: 属性又は参照のアドレス
	戻値：
		属性の区切とアドレスのマーカー
	"""
	# 実行アドレスの正規化
	# ヌルと非ヌルの差を保持し，番号は構造の正規化後に確定する
	return match[1] + "\0" + (match[2].lower().lstrip("0") or "null") + "\0"

def auxiliary_dump_metadata(dump: str) -> str:
	"""補助ダンプの位置を除き，実行アドレスを同一性を保って正規化する
	本文の値と判別子は位置・アドレスに似た綴りでも保持する
	ダンプ長 N に対して O(N)
	引数：
		dump: 処理系の標準出力
	戻値：
		名前・値・判別子・参照の関係を保持したダンプ
	"""
	# 位置属性と参照の正規化
	parts: list[str] = []
	end: int = 0
	# 引用属性と範囲を先に読み，空白を含む１つの値を分割しない
	for match in re.finditer(
		r"(?:[A-Za-z_]\w*=)?(?:\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*')|(?:[A-Za-z_]\w*=)?<[^<>\n"
		r"]*@\s+0[xX][0-9a-fA-F]+>|\b(?:range|source_range)=\[[^\]]*\]|[^\s()]+",
		dump
	):
		parts.append(dump[end:match.start()])
		token: str = match[0]
		content: str = token[1:-1] if token.startswith(("\"", "'")) else token
		key: str = content.partition("=")[0]
		is_literal: bool = key in ("text", "value") or token.startswith(("\"", "'")) and not re.match(r"[A-Za-z_]\w*=", content)
		if not is_literal:
			if re.fullmatch(r"(?:range|source_range)=\[[^\]]*\]|(?:byte_offset|column|line|source_offset)=[0-9]+", token):
				token = ""
			else:
				# 引用符の有無に依らず，参照の座標だけを除いて名前を残す
				token = re.sub(r"@(?:<[^<>\s]+>|[^\s\"'()@]+):[0-9]+:[0-9]+(?=$|[\"'\],;])", "", token)
				if re.fullmatch(r"location=(?:<[^<>\s]+>|[^\s\"'()]+):[0-9]+:[0-9]+", token):
					token = ""
				if key != "discriminator":
					token = re.sub(r"(=\s*[\"']?|@\s+)0[xX]([0-9a-fA-F]+)(?![\w.])", auxiliary_address, token)
		parts.append(token)
		end = match.end()
	parts.append(dump[end:])
	# 空白と構造の区切を変えず，メタデータを正規化したテキストの返戻
	return "".join(parts)

def swift_dump_structure(dump: str) -> tuple|None:
	"""Swift の構文ダンプの構造を読み，エラーノードを拒否する
	ダンプ長 N に対して O(N)
	引数：
		dump: 処理系の標準出力
	戻値：
		正規形
		未完結・複数の原文・対応しない閉記号・種類の欠落・回復用のエラーノードの何れかを持つ場合は `None`
	"""
	# Swift のダンプの構造の解析
	frames: list[tuple[list[str], list[tuple]]] = []
	roots: list[tuple] = []
	for token in re.findall(r'"(?:\\.|[^"\\])*"|[^\s()"]+|[()]', dump):
		if token == "(":
			frames.append(([], []))
		elif token == ")":
			if not frames:
				# 対応しない閉記号を持つダンプの拒否
				# 対応しない閉記号を持つ場合の未確認の返戻
				return None
			head, children = frames.pop()
			if not head:
				# 種類を持たないダンプの拒否
				# 種類を持たない場合の未確認の返戻
				return None
			node: tuple = tuple(head), tuple(children)
			if frames:
				frames[-1][1].append(node)
			else:
				roots.append(node)
		elif frames:
			frames[-1][0].append(token)
	if frames or len(roots) != 1:
		# 未完結又は複数の原文を持つダンプの拒否
		# 未完結又は複数の原文を持つ場合の未確認の返戻
		return None
	values: dict[int, tuple] = {}
	# 入力が宣言した中置演算子へ，標準の優先順位を推定しない
	custom_operators: set[str] = set()
	for heading in re.findall(r"\(infix_operator_decl\b[^()]*", dump):
		custom_operators.update(re.findall(r'"([^"\\]+)"', heading))
	# 代入は最低の右結合とし，型変換は範囲の生成と `nil` 合体の間の優先順位で左の項を閉じる後置とする
	precedence: dict[str, int] = SWIFT_PRECEDENCE | { "=": 0, "as": 45 }
	casts: tuple[str, ...] = "coerce_expr", "conditional_checked_cast_expr", "forced_checked_cast_expr", "is_subtype_expr"
	pending: list[tuple[tuple, bool]] = [(roots[0], False)]
	while pending:
		node, is_ready = pending.pop()
		head, children = node
		if not is_ready:
			pending.append((node, True))
			pending.extend((child, False) for child in reversed(children))
			continue
		kind: str = head[0]
		prefix: str = ""
		if "=" in kind and kind.split("=", 1)[0] in ("original_init", "processed_init", "result", "type_repr", "where"):
			prefix, kind = kind.split("=", 1)
		if kind.startswith("error_") or kind.endswith("_error"):
			# 成功の終了値でも回復用のエラーノードは根拠にしない
			# 回復用のエラーノードを持つ場合の未確認の返戻
			return None
		parts: list[tuple] = [values[id(child)] for child in children]
		heading: tuple[str, ...] = (
			kind,
			*(atom for atom in head[1:] if atom not in ("implicit", "single_expression", "trailing_semi"))
		)
		if kind in ("float_literal_expr", "integer_literal_expr"):
			# 数値の字形だけを揃え，リテラルの種別と正確な綴りの値を残す
			heading = tuple(
				json.dumps(numeric_spelling(json.loads(atom))) if
				idx and heading[idx - 1] == "value=" and atom.startswith("\"") else
				atom for idx, atom in enumerate(heading)
			)
		if kind == "source_file":
			heading = kind,
		if kind == "sequence_expr" and len(parts) > 2 and parts[1] == parts[2] and parts[1][0][0] in casts:
			parts = [(("written_cast",), tuple(parts[:3])), *parts[3:]]
			if len(parts) == 1:
				value: tuple = parts[0]
				values[id(node)] = ((prefix,), (value,)) if prefix else value
				continue
		if kind == "sequence_expr" and len(parts) > 2 and len(parts) % 2:
			# 型変換は演算子と型の位置に同じノードを置く
			operators: list[str] = [
				part[0][part[0].index("name=") + 1].strip("\"") if
				part[0][0] == "unresolved_decl_ref_expr" and "name=" in part[0] else
				"=" if part[0][0] == "assign_expr" else "as" if part[0][0] in casts and part == operand else "" for part, operand in
				zip(parts[1::2], parts[2::2])
			]
			if all(operator in precedence and operator not in custom_operators for operator in operators):
				# 明示したグループを項として残し，未結合の標準演算列だけを結合する
				operands: list[tuple] = [parts[0]]
				pending_operators: list[str] = []
				for operator, slot, operand in zip((*operators, ""), (*parts[1::2], ()), (*parts[2::2], ())):
					while pending_operators and (
						not operator or precedence[pending_operators[-1]] > precedence[operator] or
						operator not in ("=", "??") and precedence[pending_operators[-1]] == precedence[operator]
					):
						right: tuple = operands.pop()
						left: tuple = operands.pop()
						operands.append(((*heading, "operator=" + pending_operators.pop()), (left, right)))
					if operator == "as":
						# 型変換は括弧で包んだ単独の型変換と同じ形で左の項を閉じる
						operands.append((("written_cast",), (operands.pop(), slot, operand)))
					elif operator:
						pending_operators.append(operator)
						operands.append(operand)
				value: tuple = operands[0]
				values[id(node)] = ((prefix,), (value,)) if prefix else value
				continue
		if len(parts) == 1 and (
			kind in ("paren_expr", "unresolved_pattern_expr") or kind == "type_tuple" and len(heading) == 1 or
			kind == "pattern_expr" and parts[0][0][0].startswith("pattern_")
		):
			value: tuple = parts[0]
		else:
			if kind == "source_file":
				parts = [
					entry for part in parts for entry in
					(part[1][0][1] if part[0][0] == "top_level_code_decl" and len(part[1]) == 1 and part[1][0][0][0] == "brace_stmt" else (part,))
				]
			if kind in ("brace_stmt", "class_decl", "enum_decl", "extension_decl", "protocol_decl", "source_file", "struct_decl"):
				declarations: tuple = tuple(part for part in parts if part[0][0] == "var_decl")
				parts = [
					entry for part in parts if part[0][0] != "var_decl" for entry in (part[1] if part[0][0] == "pattern_binding_decl" else (part,))
				]
				if declarations:
					parts.append((("declared_variables",), declarations))
			if (
				kind in ("constructor_decl", "destructor_decl", "func_decl") or
				kind == "accessor_decl" and not SWIFT_DUMP_VOID_ACCESSORS.isdisjoint(heading)
			) and all(
				part[1] == ((("type_tuple",), ()),) or part[1] == ((("type_unqualified_ident", "id=", "\"Void\"", "unbound"), ()),) for part in
				parts if part[0] == ("result",)
			) and not any("?" in atom or "!" in atom for atom in heading):
				for idx, part in enumerate(parts):
					if (
						part[0][0] == "brace_stmt" and (end := len(part[1]) - (bool(part[1]) and part[1][-1][0][0] == "declared_variables")) > 1 and
						part[1][end - 1] == (("return_stmt",), ())
					):
						parts[idx] = part[0], part[1][:end - 1] + part[1][end:]
			if kind == "func_decl" and any(child[0][0].startswith("result=") for child in children):
				for idx, part in enumerate(parts):
					if part[0][0] == "brace_stmt" and len(part[1]) == 1 and part[1][0][0][0] == "return_stmt" and len(part[1][0][1]) == 1:
						parts[idx] = part[0], part[1][0][1]
			value = heading, tuple(parts)
		if prefix:
			value = (prefix,), (value,)
		values[id(node)] = value
	# 型・演算・評価順・束縛・文の所属を保持した処理系の構造の返戻
	return values[id(roots[0])]

def auxiliary_run(command: list[str], text: str|None) -> subprocess.CompletedProcess[str]:
	"""補助の処理系を期限付で起動し，期限切を処理系の拒否として返す
	引数：
		command: 起動コマンド
		text: 標準入力
	戻値：
		標準出力・標準エラー・終了値
	"""
	# 補助の処理系の起動
	try:
		# 起動結果の返戻
		return subprocess.run(command, input=text, text=True, capture_output=True, timeout=AUXILIARY_TIMEOUT, encoding="utf-8")
	except subprocess.TimeoutExpired:
		# 応答の無い処理系を保存又は破壊の根拠にしない
		# 応答期限を超えた処理系の拒否の返戻
		return subprocess.CompletedProcess(command, 124, "", f"timed out after {AUXILIARY_TIMEOUT} seconds")

# 実測したバージョンを登録と照合した判定の返戻
def auxiliary_references(structure: tuple|None) -> tuple|None:
	"""比較に残る構造の出現順でアドレスへ番号を付ける
	構造の正規化で除いたノードを初出順へ数えない
	構造と本文の総要素数 N に対して O(N)
	引数：
		structure: 位置を除き，アドレスをマーカーにした正規形
	戻値：
		参照の同一性を保持した正規形
		解析出来ないダンプの場合は `None`
	"""
	# 参照の出現順の収集
	if structure is None:
		# 解析出来ないダンプの拒否を保持する
		# 解析出来ないダンプの場合の未確認の返戻
		return None
	addresses: dict[str, int] = {}
	frames: list[list] = [[]]
	pending: list[tuple|str|None] = [structure]
	while pending:
		if (node := pending.pop()) is None:
			value: tuple = tuple(frames.pop())
			frames[-1].append(value)
		elif isinstance(node, str):
			frames[-1].append(re.sub(r"\0[0-9a-f]+\0", lambda match: f"\0address_{addresses.setdefault(match[0], len(addresses))}\0", node))
		else:
			frames.append([])
			pending.append(None)
			pending.extend(reversed(node))
	# 元のタプルの構造と本文の順序を保持した結果の返戻
	return frames[0][0]

@dataclass(frozen=True)
class AuxiliaryParser:
	"""外部の補助解析の起動・ダンプ読取・独立した観測の登録"""

	command: tuple[str, ...] # 処理系と固定の起動引数
	normalize: Callable[[str], tuple|None] # ダンプの正規形への変換
	observation: Callable[[list[Node]], tuple] # 生の木から独立に得る観測
	verified_versions: tuple[str, ...] # ダンプの書式を確認済のバージョン

	@lru_cache(maxsize=None)
	def get_command(self: AuxiliaryParser) -> tuple[str, ...]:
		"""`PATH` で選んだ処理系を１実行内で固定する
		引数：
			self: 補助解析の登録
		戻値：
			実際の起動コマンド
		"""
		# 処理系の実行パスの取得
		compiler: str|None = which(self.command[0])
		# 選択済の起動コマンドの返戻
		return (compiler, *self.command[1:]) if compiler else ()

	@lru_cache(maxsize=None)
	def get_version(self: AuxiliaryParser) -> subprocess.CompletedProcess[str]|None:
		"""選択した処理系のバージョンの実測を共有する
		引数：
			self: 補助解析の登録
		戻値：
			バージョンの出力と終了値
			処理系が見付からない場合は `None`
		"""
		# 処理系のバージョンの取得
		command: tuple[str, ...] = self.get_command()
		# 起動した処理系のバージョンの返戻
		return auxiliary_run([command[0], "--version"], None) if command else None

	@lru_cache(maxsize=None)
	def is_version_supported(self: AuxiliaryParser) -> bool:
		"""ダンプの書式を確認したバージョンだけを比較の根拠にする
		引数：
			self: 確認済のバージョンを持つ登録
		戻値：
			バージョンの制限が無いか確認済なら真
		"""
		# 確認済のバージョンの照合
		result: subprocess.CompletedProcess[str]|None = self.get_version()
		if not self.verified_versions or result is None:
			# 未発見の処理系はダンプを返さない
			# 未発見の処理系を入力の未受理へ渡す真の返戻
			return True
		versions: list[str] = re.findall(r"\bversion\s+(\d+(?:\.\d+)+)(?![\w.])", result.stdout + result.stderr, re.I)
		# 不明なバージョンを推測せず確認済の登録とだけ照合した結果の返戻
		return not result.returncode and bool(versions) and versions[-1] in self.verified_versions

	@lru_cache(maxsize=None)
	def get_identity(self: AuxiliaryParser) -> str:
		"""選択方法・実行パス・バージョンを記録する
		引数：
			self: 補助解析の登録
		戻値：
			実行環境の説明
		"""
		# 処理系の実行環境の記録
		command: tuple[str, ...] = self.get_command()
		if not command:
			# 未発見の記録の返戻
			return f"PATH {self.command[0]}: 未発見; version=未取得"
		result: subprocess.CompletedProcess[str] = self.get_version()
		# 選択方法と実測したバージョンの返戻
		return (
			f"PATH {self.command[0]} -> {command[0]!r}; version={(result.stdout + result.stderr).strip()!r}; "
			f"version_exit={result.returncode}; verified_versions={self.verified_versions!r}"
		)

	@lru_cache(maxsize=64) # 共有する解析結果は最大６４件
	def parse(self: AuxiliaryParser, text: str) -> subprocess.CompletedProcess[str]|None:
		"""同じ登録と原文の起動結果を共有する
		引数：
			self: 補助解析の登録
			text: 原文
		戻値：
			標準出力・標準エラー・終了値
			処理系が見付からない場合は `None`
		"""
		# 原文の解析結果の取得
		command: tuple[str, ...] = self.get_command()
		# 診断を含む起動結果の返戻
		return auxiliary_run(list(command), text) if command else None

	@lru_cache(maxsize=64) # 共有する解析結果は最大６４件
	def get_structure(self: AuxiliaryParser, text: str) -> tuple|None:
		"""入力を受理した処理系の完全な構造だけを返す
		引数：
			self: 補助解析の登録
			text: 原文
		戻値：
			正規形
			処理系が未起動，入力を拒否した，又はダンプを解析出来ない場合は `None`
		"""
		# 入力の受理と正規形の取得
		result: subprocess.CompletedProcess[str]|None = self.parse(text)
		if result is None or result.returncode:
			# 未起動又は処理系の拒否を保持する
			# 未起動又は処理系が拒否した場合の未確認の返戻
			return None
		# 受理した入力の正規形の返戻
		return auxiliary_references(self.normalize(auxiliary_dump_metadata(result.stdout)))

	def get_diagnostic(self: AuxiliaryParser, text: str) -> str:
		"""未確認又は不一致の補助解析の状態を説明する
		引数：
			self: 補助解析の登録
			text: 原文
		戻値：
			終了値と標準エラーの先頭
		"""
		# 処理系の診断の取得
		result: subprocess.CompletedProcess[str]|None = self.parse(text)
		# 解析の状態と診断の返戻
		return f"exit={result.returncode}, stderr={result.stderr[:1600]!r}" if result is not None else "exit=未起動, stderr=''" # 診断の表示は先頭の１６００文字迄

	def get_unconfirmed(self: AuxiliaryParser, text: str) -> str:
		"""原文の構造を得れない補助解析の未確認の分類と理由を返す
		引数：
			self: 補助解析の登録
			text: 構造を得れない原文
		戻値：
			確認済でないバージョン又は原文を読めない未確認の分類と理由
		"""
		if not self.is_version_supported():
			# 構造の相違を解釈出来ないバージョンのダンプを保存又は破壊の根拠にしない
			# ダンプの構造を解釈出来ないバージョンの未確認の返戻
			return UNCONFIRMED_AUXILIARY_VERSION + " — " + self.get_identity()
		# 原文の受理を確定出来ない理由の返戻
		return UNCONFIRMED_AUXILIARY + " — " + self.get_identity() + "; " + self.get_diagnostic(text)

	def compare(self: AuxiliaryParser, before: list[Node], after: list[Node]) -> str:
		"""入力の受理を先に確認し，候補の拒否・構造差と未確認を区別する
		原文長 B と処理系の解析費用 P に対して O(B+P)
		引数：
			self: 補助解析の登録
			before: 入力
			after: 候補
		戻値：
			保存は空，不一致又は未確認は其の分類
		"""
		# 入力と候補の独立した観測の照合
		if self.observation(before) != self.observation(after):
			# 独立した観測の不一致の返戻
			return "構造差"
		source: str = "".join(root.text for root in before)
		original: tuple|None = self.get_structure(source) if self.is_version_supported() else None
		if original is None:
			# 確認済でないバージョンと入力の受理を確定出来ない理由の返戻
			return self.get_unconfirmed(source)
		candidate: tuple|None = self.get_structure("".join(root.text for root in after))
		# 候補の拒否も含む照合結果の返戻
		return "" if candidate is not None and original == candidate else "構造差"

# 補助解析の登録
AUXILIARY_PARSERS: dict[str, AuxiliaryParser] = {
	"swift": AuxiliaryParser(("swift", "-frontend", "-dump-parse", "-"), swift_dump_structure, swift_type_names, ("6.1.2", "6.2.4"))
}

# 補助解析の未確認の分類
UNCONFIRMED_AUXILIARY_VERSION: str = "未確認（補助の処理系の版）"
UNCONFIRMED_AUXILIARY: str = "未確認（補助の処理系が入力を読めない）"

def node_location(node: Node|None) -> str:
	"""構造差のノードを種類・原文位置・本文で表示する
	原文長 N に対して O(N)
	引数：
		node: 入力又は候補の対応ノード
	戻値：
		１行の診断用テキスト
	"""
	# ノードの原文位置の取得
	if node is None:
		# 処理結果の返戻
		return "<ノード無>"
	source: str = node.source or node.text
	row: int = source.count("\n", 0, node.start) + 1
	col: int = node.start - source.rfind("\n", 0, node.start)
	# 種類・行・桁・範囲・本文の表示の返戻
	return f"{node.type}@{row}:{col}[{node.start}:{node.end}] {node.text[:200]!r}" # 本文の表示は先頭の２００文字迄

def native_difference(before: tuple|None, after: tuple|None) -> str:
	"""補助処理系の正規形で最初に異なるノードの見出を表示する
	正規形のノード数 N に対して O(N)
	引数：
		before: 入力の正規形
		after: 候補の正規形
	戻値：
		種類と構文情報の対
	"""
	# 補助処理系の構造差の検索
	if before is None or after is None:
		# 解析失敗を構造の一致と区別した状態の返戻
		return "解析不可"
	pending: list[tuple[tuple|None, tuple|None]] = [(before, after)]
	while pending:
		first, second = pending.pop()
		if first is None or second is None or first[0] != second[0]:
			# 最初に異なる種類又は構文情報の返戻
			return repr(first[0] if first else None)[:800] + " / " + repr(second[0] if second else None)[:800] # 各構造の表示は先頭の８００文字迄
		left: tuple = first[1]
		right: tuple = second[1]
		for idx in range(max(len(left), len(right)) - 1, -1, -1):
			pending.append((left[idx] if idx < len(left) else None, right[idx] if idx < len(right) else None))
	# 全ノードの一致の返戻
	return "一致"

def structure_difference(lang: str, before: list[Node], after: list[Node]) -> str:
	"""生の木の先頭差と，補助処理系が照合を確定出来ない理由を表示する
	木のノード数 N・原文長 B・処理系の費用 P に対して O(N+B+P)
	引数：
		lang: 言語
		before: 入力の木
		after: 候補の木
	戻値：
		ノードの対と補助解析の診断
	送出例外：
		OSError: 起動に失敗した場合
	"""
	# 生の木の構造差の検索
	pending: list[tuple[Node|None, Node|None]] = [
		(before[idx] if idx < len(before) else None, after[idx] if idx < len(after) else None) for idx in
		range(max(len(before), len(after)) - 1, -1, -1)
	]
	detail: str = "生の木に差が無い（許可変換又はソース観測の条件を確認出来ない）"
	while pending:
		first, second = pending.pop()
		if first is None or second is None or first.type != second.type or not first.children and first.text != second.text:
			detail = "生の木の先頭差: 入力 " + node_location(first) + " / 候補 " + node_location(second)
			break
		left: list[Node] = [part for part in first.children if not is_comment(part.type)]
		right: list[Node] = [part for part in second.children if not is_comment(part.type)]
		for idx in range(max(len(left), len(right)) - 1, -1, -1):
			pending.append((left[idx] if idx < len(left) else None, right[idx] if idx < len(right) else None))
	if parser := AUXILIARY_PARSERS.get(lang):
		detail += "; " + parser.get_identity()
		for label, roots in ("入力", before), ("候補", after):
			detail += f"; {label}: " + parser.get_diagnostic("".join(root.text for root in roots))
		detail += "; native先頭差=" + native_difference(
			parser.get_structure("".join(root.text for root in before)),
			parser.get_structure("".join(root.text for root in after))
		)
	# 処理結果の返戻
	return detail

def type_script_difference(lang: str, before: list[Node], after: list[Node]) -> str:
	"""不一致の候補で変更された不変指定を，宣言子の順と非変換の理由で説明する
	ノード数 N・最大スコープ深さ D に対して O(ND)
	引数：
		lang: 言語キー
		before: 入力の木
		after: 候補の木
	戻値：
		変更された宣言子の詳細
	"""
	# 不変指定の変更理由の収集
	if lang not in ("typescript", "tsx"):
		# 型の保存条件の対象外の返戻
		return ""
	left: tuple[NormNode, ...] = tuple(part for root in before for part in normalize(root, lang))
	right: tuple[NormNode, ...] = tuple(part for root in after for part in normalize(root, lang))
	reasons: dict[int, str] = {}
	confirmed: set[int] = type_script_constants(left, reasons)
	declarations: list[list[tuple[str, NormNode]]] = []
	for roots in left, right:
		items: list[tuple[str, NormNode]] = []
		for node in transform_nodes(roots):
			if node[0] != "lexical_declaration":
				continue
			keyword: str = next((child[0] for child in node[2] if child[0] in ("const", "let")), "")
			items.extend((keyword, child) for child in node[2] if child[0] == "variable_declarator")
		declarations.append(items)
	if len(declarations[0]) != len(declarations[1]):
		# 宣言子の欠落又は追加の詳細の返戻
		return f"宣言子数 {len(declarations[0])} → {len(declarations[1])}"
	details: list[str] = []
	for idx, ((keyword, node), (candidate, other)) in enumerate(zip(*declarations), 1):
		if keyword == candidate:
			continue
		reason: str = reasons.get(id(node), "型の条件は確認済，他の構造・保存条件の不一致" if id(node) in confirmed else "保存条件が未確認")
		names: str = ", ".join(binding[1] or "?" for binding in binding_names(node))
		details.append(f"宣言子 {idx} [{names}] {keyword} → {candidate}: {reason}")
	# 位置の対応を意味の受理条件として使わない診断の返戻
	return "；".join(details)
