#! /usr/bin/env python3
"""C / C++ の検証ツールが共有するトークンと非コード領域の読取"""

from __future__ import annotations

import re

from bisect import bisect_left
from functools import lru_cache
from typing import NamedTuple
from collections.abc import Iterable, Iterator, Sequence

# 生文字列の開始（長いエンコーディング接頭辞を先に照合する）
CPP_RAW_HEAD: re.Pattern[str] = re.compile(r'(?:u8|u|U|L)?R"([^()\\\s]{0,16})\(')
# C の行継続は「バックスラッシュの直後の改行」だけとする（C17, C23 の翻訳段階２）
C_SPLICE: re.Pattern[str] = re.compile(r"\\(?:\r\n?|\n)")
# C++ の行継続はバックスラッシュと改行の間に水平空白を挟む形も含む（C++23 の翻訳段階２，製品の C++ の読みと同じ）
CPP_SPLICE: re.Pattern[str] = re.compile(r"\\[ \t\f\v]*(?:\r\n?|\n)")
# コメント，数（桁区切を引用符と区別し，指数の符号を含む前処理数），生文字列，其の他のリテラル（閉じない物は行又は入力の終わり迄）
COMMENT: str = r"//[^\r\n]*|/\*[\s\S]*?(?:\*/|\Z)"
NUMBER: str = r"\.?\d(?:[\w.]|'(?=\w)|(?<=[eEpP])[+-])*"
CPP_NUMBER: re.Pattern[str] = re.compile(NUMBER)
RAW: str = r'(?:u8|u|U|L)?R"(?P<tag>[^()\\\s]{0,16})\([\s\S]*?(?:\)(?P=tag)"|\Z)'
QUOTED: str = r"""(?:"(?:[^"\\\n]|\\[^\r\n])*(?:["\n]|\\)?|'(?:[^'\\\n]|\\[^\r\n])*(?:['\n]|\\)?)"""

# 全てのトークン（先に書いた分類を優先する）
TOKEN: re.Pattern[str] = re.compile(
	rf"(?P<space>\s+)|(?P<comment>{COMMENT})|(?P<number>{NUMBER})|(?P<literal>{RAW}|{QUOTED})|"
	r"(?P<identifier>[^\W\d]\w*)|(?P<punct>##|[\s\S])"
)

# コードから伏せる範囲と，引用符を含み得る数
HIDDEN: re.Pattern[str] = re.compile(rf"(?P<number>(?<!\w){NUMBER})|{COMMENT}|(?<!\w){RAW}|{QUOTED}")
# 伏せる字
BLANK: re.Pattern[str] = re.compile(r"[^\n]")

class CppToken(NamedTuple):
	"""原文の範囲とトークンの分類"""

	kind: str # トークンの分類
	start: int # 原文の先頭位置
	end: int # 原文の終端位置（含まない）
	text: str # 行連結を反映したテキスト

def logical_tokens(text: str, start: int = 0) -> Iterator[CppToken]:
	"""数・引用・コメントを区別し，論理テキストの範囲を１度ずつ返す
	原文の文字数 L に対して O(L)
	引数：
		text: 行連結済の論理テキスト
		start: 走査を始めるトークン境界
	戻値：
		論理テキスト順のトークン範囲の反復子
	"""
	# 分類毎の範囲の返戻
	for match in TOKEN.finditer(text, start):
		yield CppToken(match.lastgroup or "", match.start(), match.end(), match[0])

class CppSource(NamedTuple):
	"""行連結後のテキストと，各文字の原文位置"""

	text: str # 行連結後のテキスト
	offsets: Sequence[int] # 論理位置毎の原文位置（終端を含む）

def cpp_source(text: str, can_splice_after_spaces: bool = False) -> CppSource:
	"""行連結を反映し，生文字列内だけ原文の連結を取り消す
	文字数 L と生文字列数 R に対して O(L+R log(L+1))
	引数：
		text: 原文
		can_splice_after_spaces: バックスラッシュと改行の間に水平空白を挟む形も行継続と読むか（C++ の読み）
	戻値：
		論理テキストと終端を含む原文位置の対応
	"""
	# 行連結後のテキストと原文位置の準備
	splices: list[re.Match[str]] = list((CPP_SPLICE if can_splice_after_spaces else C_SPLICE).finditer(text))
	if not splices:
		# 行連結の無い原文の其の儘の返戻
		return CppSource(text, range(len(text) + 1))
	lines: list[str] = []
	offsets: list[int] = []
	pos: int = 0
	for splice in splices:
		lines.append(text[pos:splice.start()])
		offsets.extend(range(pos, splice.start()))
		pos = splice.end()
	lines.append(text[pos:])
	offsets.extend(range(pos, len(text) + 1))
	logical: str = "".join(lines)
	if not CPP_RAW_HEAD.search(logical):
		# 生文字列の無いテキストの返戻
		return CppSource(logical, offsets)
	parts: list[str] = []
	positions: list[int] = []
	start: int = 0
	tokens: Iterator[CppToken] = logical_tokens(logical)
	while (token := next(tokens, None)) is not None:
		if token.kind != "literal" or not (head := CPP_RAW_HEAD.match(logical, token.start)):
			continue
		# 生文字列の終端は，行連結前の本文で照合する
		ending: str = ")" + head.group(1) + "\""
		quote: int = logical.index("\"", token.start, head.end())
		raw_start: int = offsets[quote]
		close: int = text.find(ending, offsets[head.end() - 1] + 1)
		raw_end: int = len(text) if close < 0 else close + len(ending)
		parts.extend((logical[start:quote], text[raw_start:raw_end]))
		positions.extend(offsets[start:quote])
		positions.extend(range(raw_start, raw_end))
		start = bisect_left(offsets, raw_end)
		# 残りを生文字列の実際の終端から再開する
		tokens = logical_tokens(logical, start)
	parts.append(logical[start:])
	positions.extend(offsets[start:])
	# 照合結果の返戻
	return CppSource("".join(parts), positions)

def cpp_tokens(text: str, can_splice_after_spaces: bool = False) -> Iterator[CppToken]:
	"""論理テキストのトークンと原文の範囲を返す
	引数：
		text: 行連結前の原文
		can_splice_after_spaces: バックスラッシュと改行の間に水平空白を挟む形も行継続と読むか（C++ の読み）
	戻値：
		論理テキストと原文の範囲を持つトークンの反復子
	"""
	# 行連結と生文字列の範囲の読取
	source: CppSource = cpp_source(text, can_splice_after_spaces=can_splice_after_spaces)
	for token in logical_tokens(source.text):
		yield CppToken(token.kind, source.offsets[token.start], source.offsets[token.end - 1] + 1, token.text)

def cpp_code_tokens(tokens: Iterable[CppToken], should_keep_literals: bool = False) -> str:
	"""取得済のトークンから非コード領域を伏せ，位置と改行を保つ
	トークンの総文字数 L に対して O(L)
	引数：
		tokens: 行連結後の共有するトークン
		should_keep_literals: 型名の比較等の引用を読む為，リテラルの綴りを残すか
	戻値：
		非コード領域を空白へ置き換えたテキスト
	"""
	# 非コード領域を伏せるテキストの準備
	parts: list[str] = []
	for token in tokens:
		piece: str = token.text
		is_hidden: bool = token.kind == "comment" or token.kind == "literal" and not should_keep_literals
		parts.append(BLANK.sub(" ", piece) if is_hidden else piece)
	# 同じトークン列の見方だけを変えたコードの返戻
	return "".join(parts)

def cpp_source_code(source: CppSource) -> str:
	"""既に連結した原文から，位置と改行を保ったコードを返す
	論理テキストの文字数 L に対して O(L)
	引数：
		source: 行連結と生文字列の原文保持を終えた読取結果
	戻値：
		非コード領域を空白へ置き換えたテキスト
	"""
	# 同じ読取結果のコードの返戻
	return cpp_code_tokens(logical_tokens(source.text))

@lru_cache(maxsize=1024)
def cpp_code(text: str) -> str:
	"""C++ の原文のコメントとリテラルを除き，論理テキストの位置と改行を保つ
	文字数 L と生文字列数 R に対して O(L+R log(L+1))
	引数：
		text: 読取対象の C++ の原文
	戻値：
		行連結後の非コード領域を空白へ置き換えたテキスト
	"""
	# 伏せる範囲の改行以外を空白へ替えたコードの返戻
	return HIDDEN.sub(
		lambda match: match[0] if match["number"] else BLANK.sub(" ", match[0]),
		cpp_source(text, can_splice_after_spaces=True).text
	)

def cpp_lex_self_check() -> list[str]:
	"""桁区切の後のコードを残し，偽の宣言と依存を隠す正誤対を照合する
	テストケースの総文字数 L に対して O(L)
	戻値：
		手書の期待と違うケースの一覧
	"""
	# 数値の境界と非コード領域の独立した期待
	found: list[str] = []
	for text, expected in (
		("1'000; std::optional<int> x;", "1'000; std::optional<int> x;"),
		("0xAB'CD; 0b10'01; 1.2'3e+4;", "0xAB'CD; 0b10'01; 1.2'3e+4;"),
		("1'000; '\\''; std::optional<int> x;", "1'000;     ; std::optional<int> x;"),
		("'x' /* std::optional */", "                       "),
		("u8R\"tag(\nstd::optional /* ' */\n)tag\";", "        \n                     \n     ;"),
		("// std::optional\\\nstruct Missing {};\nint x;", "                                  \nint x;")
	):
		if cpp_code(text) != expected:
			found.append(repr(text))
	# 連結後のトークンと原文範囲を別々に照合する
	for text, expected in (
		(
			"/\\\n/ hidden\nint value;",
			[
				("comment", "// hidden", "/\\\n/ hidden"),
				("space", "\n", "\n"),
				("identifier", "int", "int"),
				("space", " ", " "),
				("identifier", "value", "value"),
				("punct", ";", ";")
			]
		),
		("opt\\\nional", [("identifier", "optional", "opt\\\nional")]),
		("inc\\\r\nlude", [("identifier", "include", "inc\\\r\nlude")]),
		("/\\\n* hidden *\\\n/", [("comment", "/* hidden */", "/\\\n* hidden *\\\n/")]),
		("\"a\\\nb\"", [("literal", "\"ab\"", "\"a\\\nb\"")]),
		("R\"(a\\\nb)\"", [("literal", "R\"(a\\\nb)\"", "R\"(a\\\nb)\"")]),
		("R\"(a)\\\n\"b)\"", [("literal", "R\"(a)\\\n\"b)\"", "R\"(a)\\\n\"b)\"")]),
		("R\\\n\"(a\\\nb)\"", [("literal", "R\"(a\\\nb)\"", "R\\\n\"(a\\\nb)\"")])
	):
		if (actual := [(token.kind, token.text, text[token.start:token.end]) for token in cpp_tokens(text)]) != expected:
			found.append(repr(text))
	# 水平空白を挟む行継続は C++ の読みだけが繋ぎ，C の読みは繋がない
	for text, can_splice_after_spaces, expected in (
		("int a; // x \\ \t\nint b;", False, "int a; // x \\ \t\nint b;"),
		("int a; // x \\ \t\nint b;", True, "int a; // x int b;"),
		("#define A 1 \\  \r\nint b;", False, "#define A 1 \\  \r\nint b;"),
		("#define A 1 \\  \r\nint b;", True, "#define A 1 int b;")
	):
		if cpp_source(text, can_splice_after_spaces=can_splice_after_spaces).text != expected:
			found.append(repr(text) + (" (C++)" if can_splice_after_spaces else " (C)"))
	# 読取の不一致の返戻
	return found
