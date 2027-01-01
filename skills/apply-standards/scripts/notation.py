"""コメントの表記の候補の検出と，直す前後のコメントの照合
規則は実行時に規約のコメント・ドキュメントコメント・表記統一の節の本文から読み，語の表を持たない
"""

from __future__ import annotations

import difflib
import functools
import html
import json
import os
import re
import time
import unicodedata

from bisect import bisect_left, bisect_right
from collections import Counter, deque
from dataclasses import dataclass, field
from pathlib import Path

# スクリプトが読む規約の節の題（節番号は規約の見出から読む）
TITLES: dict[str, str] = {
	"comment": "コメントの基本",
	"doc": "ドキュメントコメント",
	"terms": "日本語の記述",
	"kanji": "漢字表記",
	"ranuki": "ら抜言葉",
	"okurigana": "複合名詞の送仮名省略"
}

# 日本語の字の範囲と漢数字
HIRAGANA: str = "ぁ-ゖ"
KATAKANA: str = "ァ-ヺー"
KANJI: str = "㐀-鿿々〆"
JAPANESE: re.Pattern[str] = re.compile(f"[{HIRAGANA}{KATAKANA}{KANJI}]")
# 漢字を用いる他の言語と日本語を分ける仮名
KANA: re.Pattern[str] = re.compile(f"[{HIRAGANA}{KATAKANA}]")
# 日本語の文だけに当てる節の役割
JAPANESE_ROLES: tuple[str, ...] = "terms", "kanji", "ranuki", "okurigana"
NUMERALS: str = "〇一二三四五六七八九十百千"
# 送仮名の語を名詞と見て確定にする後の字（助詞）
# 候補を落とす判定には使わない
PARTICLES: str = "はがもをにでとへや"
# 漢字表記の表の形式用言の活用語尾（形容詞，上一段・下一段の動詞，ラ行五段の動詞）
ADJECTIVE_ENDINGS: str = "い|く|し|さ|かっ|かろ|けれ"
ICHIDAN_ENDINGS: str = "[るれろよなまたてず]"
GODAN_ENDINGS: str = "[らりるれろっ]"
# 上一段・下一段の動詞の語幹の末の字（イ段・エ段）
ICHIDAN_STEM_END: str = "いきぎしじちぢにひびぴみりえけげせぜてでねへべぺめれ"
# 複合語の送仮名に為る連用形の語尾（イ段・エ段で，格助詞の「に」「で」「へ」を除く）と，２字の送仮名の先頭の字（「始まり」の「ま」）
OKURIGANA: str = "いきぎしじちぢひびぴみりえけげせぜてねべぺめれ"
OKURIGANA_HEAD: str = "かがさざたばまらわ"
# 複合語の後に続く助詞の先頭（送仮名と助詞の境）
NOUN_PARTICLES: str = "のをがはにでともやへか"
# 送仮名の後で名詞の語末と見做す続き（平仮名以外の字・行末・助詞・助動詞「だ」「です」）
# 複合語の形の末の送仮名を形に含めるか，照合で省くかだけを決め，候補を落とす判定には使わない
NOUN_END: str = f"(?=$|[^{HIRAGANA}]|[{NOUN_PARTICLES}]|まで|より|など|だけ|なら|だ|すら|さえ|こそ|しか|ほど|くらい|ぐらい|ばかり|ごと|ずつ)"

# 送仮名を含む複合語の形（漢字の間の送仮名：「呼び出す」「取り込んだ」）
COMPOUND_INNER: re.Pattern[str] = (
	re.compile(f"[{KANJI}]+(?:[{OKURIGANA_HEAD}]?[{OKURIGANA}][{KANJI}]+)+(?:[{OKURIGANA_HEAD}]?[{OKURIGANA}]{NOUN_END})?")
)

# 漢字２字以上の後の語末の送仮名の形（「見出」「区切り」）
# 後に続く字で絞らず，読点・平仮名の続く動詞の用法も候補とする
COMPOUND_TAIL: re.Pattern[str] = re.compile(f"[{KANJI}]{{2,}}[{OKURIGANA_HEAD}]?[{OKURIGANA}]")
# 名詞の語末と見做す続きの判定
NOUN_FOLLOWING: re.Pattern[str] = re.compile(NOUN_END)

# 五段の動詞の終止形の語尾から其の行の活用語尾（音便を含む）への対応
GODAN_ROWS: dict[str, str] = {
	"う": "わいうえおっ",
	"く": "かきくけこい",
	"ぐ": "がぎぐげごい",
	"す": "さしすせそ",
	"つ": "たちつてとっ",
	"ぬ": "なにぬねのん",
	"ぶ": "ばびぶべぼん",
	"む": "まみむめもん",
	"る": "らりるれろっ"
}

# 長音符号を省いた外来語の末の字（長音符号の参考：「-er」「-or」「-ar」はア列の長音，「-y」はイ列の長音）
LONG_VOWEL_END: str = "ァアカガサザタダナハバパマャヤラワィイキギシジチヂニヒビピミリヰ"
# 数詞の位置に置く字（算用数字の半角・全角と漢数字）
NUMBER_CLASS: str = f"[0-9０-９{NUMERALS}]+"
QUOTED: re.Pattern[str] = re.compile(r"「([^」]+)」")
ARROW: re.Pattern[str] = re.compile(r"「([^」]+)」→「([^」]+)」")
# 「用いる表記」（×「用いない表記」…）の組
CROSSED: re.Pattern[str] = re.compile(r"「([^」]+)」（×((?:「[^」]+」)+)）")
# 用いる表記の並び（「〜である」「〜でない」）と用いない表記の並びの組
CROSSED_GROUP: re.Pattern[str] = re.compile(r"((?:「[^」]+」)+)（×((?:「[^」]+」)+)）")
# 用いない表記の部分（`（×「…」）` と，`「…」→「…」` の左）
CROSSED_PART: re.Pattern[str] = re.compile(r"（×[^）]*）")
ARROW_LEFT: re.Pattern[str] = re.compile(r"「[^」]+」(?=→)")
# コードスパン（開きと同じ長さの，前後に逆引用符の続かない逆引用符の並びで閉じる）
CODE_SPAN: re.Pattern[str] = re.compile(r"(?<!`)(`+)(?!`).+?(?<!`)\1(?!`)")
# 規約の目次の行 (`- [11.1 コメントの基本](#…)`)
TABLE_OF_CONTENTS: re.Pattern[str] = re.compile(r"^\s*- \[\d+(?:\.\d+)? [^\]]*\]\(#")
# ドキュメントコメントの節の「計算量を O 記法で記述」の記法の開き
COMPLEXITY: re.Pattern[str] = re.compile(r"\bO\(")
ASCII_TOKEN: re.Pattern[str] = re.compile(r"[\x21-\x7e]+")
NOUN_FOLLOWER: re.Pattern[str] = re.compile(f"$|[{KANJI}の{PARTICLES}]")
# 動詞の連用形に続く複合動詞の後の語（「入り込む」の「込む」）
VERB_COMPOUND: re.Pattern[str] = re.compile(f"[{KANJI}][るむうくすつぬぶぐ]")
# Ruby の埋込文書の終わりの行
EMBEDDED_END: re.Pattern[str] = re.compile(r"^=end(?!\S)", re.M)

# 書く値其の物の数（数値・バージョン・割合・範囲）
NUMBER_TOKEN: re.Pattern[str] = (
	re.compile(r"(?:[+-]?v?\d[\d,]*(?:\.\d+)*[%‰°]?|0[xX][0-9A-Fa-f]+)(?:~(?:\d[\d.]*|0[xX][0-9A-Fa-f]+))?")
)

# ３語以上の英単語の並び（英文）
ENGLISH_PHRASE: re.Pattern[str] = re.compile(r"[A-Za-z][a-z']*(?: [A-Za-z][a-z']*,?){2,}")
LETTER: re.Pattern[str] = re.compile("[A-Za-z]")
LETTER_WORD: re.Pattern[str] = re.compile(r"[A-Za-z]\w*")
PATH: re.Pattern[str] = re.compile(r"^(?:\.{1,2}|~)?/\w|\w/[\w./-]*\.\w{1,5}$|^[A-Za-z]:\\|\w\\\w")
CODE_SHAPE: re.Pattern[str] = re.compile(r"\w\(.*\)|\w\[.+\]|[;{}=`]|\w[<>]\w|^!\w")
MIXED_CASE: re.Pattern[str] = re.compile(r"[a-z][A-Z]|[.]\w")
OPERATOR: re.Pattern[str] = re.compile(r"(?:==|!=|<=|>=|&&|\|\||->|=>|::|\+=|-=|\*=|/=|<<|>>|\+\+|--)")
# ディレクティブ・マジックコメント（`名前: 値` の形の英字だけの本文）
DIRECTIVE_BODY: re.Pattern[str] = re.compile(r"(?:-\*-\s*)?[\w-]+:\s*\S.*")
# 本文の先頭の ASCII の字の並び
ASCII_HEAD: re.Pattern[str] = re.compile("[\\x00-\\x7f]*")
# `++`，`#` とバージョンの数字で終わる名前の形 (`libc++`, `C++26`) と，其の接尾辞
NAME_SUFFIX: re.Pattern[str] = re.compile(r"[A-Za-z][\w-]*(?:\+\+|#)\d*")
NAME_SUFFIX_TAIL: re.Pattern[str] = re.compile(r"(?:\+\+|#)\d*$")
# 大文字で始まる英字だけの語 (`Java`, `JS`)
CAPITAL_WORD: re.Pattern[str] = re.compile("[A-Z][A-Za-z]*")
# アノテーション (`@名前(…)`, `@名前空間\名前`) で始まる行
ANNOTATION: re.Pattern[str] = re.compile(r"@[A-Za-z_]\w*[\\(]")
# 行頭で名前を挙げるドキュメントの記法 (`- 名前:`, `名前:`, `名前 (型):`)
LIST_NAME: re.Pattern[str] = re.compile(r"(?:-\s+)?([A-Za-z_]\w*)(?:\s*\([^)]*\))?:(?=\s|$)")
NEGATION: re.Pattern[str] = re.compile("ない|なく|なかっ|なけれ|なし|無い|無し|無|ず|ぬ|不|非|未|ません")
# 漢字表記の表の語で，使分又は例外の語に当たる物の判断の理由
USAGE_OR_EXCEPTION: str = "usage distinction or exception"
# 照合で除く片仮名語の語末の長音符号
WORD_END_LONG_VOWEL: re.Pattern[str] = re.compile("(?<=[ァ-ヺ])ー(?![ァ-ヺー])")
PRINTABLE: re.Pattern[str] = re.compile(r"[\x21-\x7e]")
HIRAGANA_SET: frozenset[str] = frozenset(chr(code) for code in range(0X3041, 0X3097))
# ドキュメントの記法のタグ (`@名前`, `\名前`, `:名前`)
TAG: re.Pattern[str] = re.compile(r"(?<![\w@\\:])[@\\:][A-Za-z]\w*")
# タグに続く欄（`{型}`，`[名前]` と英字の語で，日本語の本文は含めず，型は１重のネスト迄読む）
FIELD: re.Pattern[str] = re.compile(r"\s*(?:\{(?:[^{}]|\{[^{}]*\})*\}|\[[^\]]*\])(?:\s+[\x21-\x7e]+)?|\s+[\x21-\x7e]+")
# XML のタグと，同じ名前のタグで閉じる要素
XML_TAG: re.Pattern[str] = re.compile(r"</?([A-Za-z]\w*)(?:\s+[\w:-]+=\"[^\"]*\")*\s*/?>")
XML_ELEMENT: re.Pattern[str] = re.compile(r"<([A-Za-z]\w*)(?:\s+[\w:-]+=\"[^\"]*\")*\s*>([^<]*)</\1>")
# 閉じない XML のタグの属性の断片 (`cref="F"/>`)
XML_FRAGMENT: re.Pattern[str] = re.compile(r"[\w:-]+=\"[^\"]*\"\s*/?>")
NEWLINE: re.Pattern[str] = re.compile("\n")
# 半角の引用符の対
ASCII_QUOTED: re.Pattern[str] = re.compile("'[^'\\n]+'|\"[^\"\\n]+\"")
IDENTIFIER: re.Pattern[str] = re.compile(r"[A-Za-z_]\w*")
DOC_STAR: re.Pattern[str] = re.compile(r"^\s*\*(?=\s|$)")
# セクションコメントの区切の `=` の並び
SECTION_RULE: re.Pattern[str] = re.compile(r"={3,}")
STRING_LITERAL: re.Pattern[str] = re.compile(r"\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])*'")
# 定義の位置の判定で除く文字列（引用符の文字列と，行を跨ぐ逆引用符の文字列）と，改行以外の字
CODE_STRING: re.Pattern[str] = re.compile(f"{STRING_LITERAL.pattern}|`[^`]*`")
NON_NEWLINE: re.Pattern[str] = re.compile(r"[^\n]")
NUMBER_RUN: re.Pattern[str] = re.compile(r"\d+")
# 照合で行の組の手掛りにする語（漢字・片仮名・数字・英字の並び）
# 平仮名の助詞・語尾は多くの行に現れる為含めない
LINE_WORD: re.Pattern[str] = re.compile(f"[{KANJI}]+|[{KATAKANA}]+|[0-9]+|[A-Za-z_][0-9A-Za-z_]*")
KANA_WORD: re.Pattern[str] = re.compile(f"[{HIRAGANA}]+")
KANA_RUN: re.Pattern[str] = re.compile(f"(?<![{HIRAGANA}])[{HIRAGANA}]+(?![{HIRAGANA}])")

# 助詞１字と平仮名に挟まれた漢字１字（「値と為る」の「と為る」）
KANJI_FRAME: re.Pattern[str] = (
	re.compile(f"(?<![{HIRAGANA}])([{NOUN_PARTICLES}])([{KANJI}])(?![{KANJI}])([{HIRAGANA}]+)(?![{HIRAGANA}])")
)

# 漢字１字が当たる平仮名の字数の上限
FRAME_READING: int = 3
KANJI_CHAR: re.Pattern[str] = re.compile(f"[{KANJI}]")
DIGITS: str = "0123456789"
WIDE_DIGITS: str = "０１２３４５６７８９"
SPACES: re.Pattern[str] = re.compile(r"\s+")
CODE_SPAN_TEXT: re.Pattern[str] = re.compile(r"`([^`]+)`")
# コードスパンの中の空白を，語の間の空白の整理から守る間だけ置き換える私用領域の字の表
SPAN_SPACES: dict[int, int] = {ord(space): 0XE0F0 + index for index, space in enumerate(" \t\u00A0\u3000")}
SPAN_SPACES_BACK: dict[int, int] = {held: space for space, held in SPAN_SPACES.items()}
# 空白の前で語を終える記号（`C++`, `C#`, `50%`, `90°` 等）
WORD_END_MARKS: str = "+#%°‰"
# 空白の有無が表記の違いに過ぎない，独立した数量と単位の組
QUANTITY: re.Pattern[str] = re.compile(r"(?<![\w./-])[\d.,]+")
UNIT: re.Pattern[str] = re.compile(r"[A-Za-zµμΩ]{1,3}(?!\w)")
# 照合で全角の数字と漢数字を半角へ揃える表
DIGIT_WIDTH: dict[int, int] = str.maketrans(WIDE_DIGITS + NUMERALS[:10], DIGITS + DIGITS)
KANJI_NUMBER: re.Pattern[str] = re.compile(f"[{NUMERALS}]+")
# 照合の正規化で各段を繰り返す上限の回数と，差分のブロックの中で１行と比べる相手の側の行の数
UNIFY_ROUNDS: int = 4
PAIR_WINDOW: int = 8
# 照合で別語の用いない表記を他の表の語から守る為に，字を移す私用領域の起点
PRIVATE_PLANE: int = 0XF0000

# 照合で黙って揃えず，直しを確かめる変化として出す規約の組の種類と其の分類（送仮名の省略の例の語，ら抜，別語，漢字表記の使分・例外）
CONFIRMATIONS: tuple[tuple[str, str], ...] = (
	("omitted", "[okurigana]"),
	("dropped", "[ranuki]"),
	("distinct", "[distinct word]"),
	("usage", "[usage]")
)

# HTML の `script` の `type` の内，中を JavaScript として読む値（JavaScript の MIME 型の本質で，属性が無い・空の時と `module` は別に読む）
JAVASCRIPT_TYPES: frozenset[str] = frozenset(
	{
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
)

# HTML の `style` の `type` の内，中を CSS として読む値（属性が無い・空の時は別に読む）
CSS_TYPE: str = "text/css"
# HTML の字句の空白（ASCII の空白）
HTML_SPACE: str = " \t\n\f\r"
# `type` の値の前後から除く字（フォーマッターと同じく空白・タブ・改行）
TYPE_TRIM: str = " \t\n"

@dataclass
class Rule:
	"""
	表記の候補を出す１つの規則
	"""

	section: str # 規約の節番号
	pattern: str # 一括の正規表現の選択肢
	written: str # 規約の表記（又は囲む指示）
	first: str # 一致の先頭に為り得る字
	context: str = "" # 直前に在れば確定と為る字（空なら常に確定）
	follow: str = "" # 前後の字で別の語の一部と見る判定（`word`: 平仮名の語，`numeral`: 漢数字）
	judged: str = "" # 文脈で判断する理由（空なら確定）
	is_suffix: bool = False # 前の語に付いて複合名詞を成す語（規約の「〜付き」の例）
	certain: str = "" # 一致した位置で当たれば確定と為る正規表現（規約の例の形）
	examples: list[tuple[str, str]] = field(default_factory=list) # 規約の用いない表記の例の，一致の前後の字（「第二引数」の「第」と「引数」）

@dataclass
class Notation:
	"""
	規約の本文から読んだ表記の規則
	"""

	rules: list[Rule] = field(default_factory=list)
	masked: list[str] = field(default_factory=list) # 候補から外す語（規約が用いると定めた語の例）
	exceptions: list[str] = field(default_factory=list) # 漢字表記の例外の平仮名表記
	exempt: re.Pattern[str]|None = None # 漢字表記の例外の語と其の活用した形（「しなければ」「でなく」「出来ない」）
	prose: str = "" # 規約の説明の本文（コード例・否定例・用いない表記を除き，規約自身の表記の照合に使う）
	names: set[str] = field(default_factory=set) # 規約が英字の儘書く名前（言語名・製品名・略語）
	code_words: set[str] = field(default_factory=set) # 規約がコードスパンで囲む語（キーワード・リテラル等）
	marks: set[str] = field(default_factory=set) # 規約が説明文に裸で書く記号だけの語（区切の `/`・箇条の `-` 等）
	verb_words: list[str] = field(default_factory=list) # 漢字表記の表の動詞の用いる表記の語幹（「気付」）
	katakana: set[str] = field(default_factory=set) # 規約が書く片仮名語
	kana_runs: set[str] = field(default_factory=set) # 規約の本文の平仮名の並び（前後に平仮名の無い物）
	kanji_frames: set[tuple[str, str]] = field(default_factory=set) # 規約の本文が漢字１字を挟んで書く助詞と平仮名の組（「と為る」の「と」「る」）
	long_vowel: re.Pattern[str]|None = None # 語末がア列・イ列の片仮名語（長音符号を省いた外来語に為り得る語）
	long_forms: set[str] = field(default_factory=set) # 日本語の記述の節が挙げる長音符号を省いた語
	english: dict[str, str] = field(default_factory=dict) # 英単語から日本語の用語への対応
	doc_tags: list[str] = field(default_factory=list) # ドキュメントコメントの表の記法（名前の欄を除く）
	named_doc_tags: set[str] = field(default_factory=set) # 表が名前の欄を続けて書く記法
	bare_tags: set[str] = field(default_factory=set) # ドキュメントコメントの例が欄を置かずに説明を続けるタグ (`@return`)
	xml_tags: set[str] = field(default_factory=set) # ドキュメントコメントの表の XML の要素の名前
	lead_name: dict[str, tuple[str, ...]] = field(default_factory=dict) # 宣言名で始めるドキュメントの言語名から其の記法への対応
	canonical: list[tuple[str, str]] = field(default_factory=list) # 照合で同じ語と見做す表記の組（規約の表記，用いない表記）
	stems: list[tuple[str, str]] = field(default_factory=list) # 照合で同じ語と見做す活用する語の語幹の組（規約の表記，用いない表記）
	omitted: list[tuple[str, str]] = field(default_factory=list) # 照合で同じ語と見做す送仮名の省略の組（規約の表記，用いない表記）
	dropped: list[tuple[str, str]] = field(default_factory=list) # 照合で同じ語と見做すら抜の組（用いない表記，規約の表記）
	distinct: list[tuple[str, str, str]] = field(default_factory=list) # 規約が別語とする用いない表記の組（用いない表記，規約の表記，語の後の先読の正規表現）
	usage: list[tuple[str, str]] = field(default_factory=list) # 漢字表記の使分・例外の語の表記の組（規約の表記，用いない表記で，意味で表記が決まる語）
	usage_stems: list[tuple[str, str]] = field(default_factory=list) # 使分・例外の活用する語の語幹の組（規約の表記，用いない表記）
	starts: re.Pattern[str]|None = None # 何れかの規則の一致の先頭に為り得る字
	by_first: dict[str, list[tuple[re.Pattern[str], Rule]]] = field(default_factory=dict) # 先頭の字毎の規則（長い物が先）
	number: dict[str, str] = field(default_factory=dict) # 読んだ節の役割から節番号への対応（無い節は含めない）
	unifiers: list[tuple[re.Pattern[str], dict[str, str]]] = field(default_factory=list) # 照合の置換の段毎の語の選択肢と置換の表

@dataclass
class Candidate:
	"""
	表記の候補
	"""

	section: str # 規約の節番号
	path: str # ファイルのパス
	line: int # 行番号（先頭は１）
	text: str # 候補の語
	written: str # 規約の表記（又は囲む指示）
	judged: str = "" # 文脈で判断する理由（空なら確定）

def section_bodies(text: str) -> dict[str, tuple[str, str]]:
	"""
	規約の節毎の本文の分割関数
	節番号は改訂で変わる為，題で引ける様にする（コード例の中の見出は読まない）
	@param text 規約の全文
	@return 節の題から節番号と本文（見出を含む）への対応
	"""
	# 見出の行に依る本文の分割
	bodies: dict[str, tuple[str, list[str]]] = {}
	current: str|None = None
	is_in_code: bool = False
	for line in text.splitlines():
		if line.startswith("```"):
			is_in_code ^= True
		if heading := None if is_in_code else re.match(r"^(#{1,2}) (?:(\d+\.\d+) (.*))?", line):
			current = heading.group(3).strip() if heading.group(1) == "##" and heading.group(2) else None
			if current:
				bodies[current] = heading.group(2), []
		if current:
			bodies[current][1].append(line)
	# 節毎の本文の返戻
	return {title: (number, "\n".join(lines)) for title, (number, lines) in bodies.items()}

def prose_lines(body: str) -> list[str]:
	"""
	節の本文の内，コード例と参考の段落を除いた行の取得関数
	@param body 節の本文
	@return 行の並び
	"""
	# 説明の行の収集
	kept: list[str] = []
	is_in_code: bool = False
	for line in body.splitlines():
		if line.startswith("```"):
			is_in_code ^= True
		elif not is_in_code and not line.startswith("**参考**"):
			kept.append(line)
	# 説明の行の返戻
	return kept

def common_prefix(left: str, right: str) -> int:
	"""
	２つの語の共通の接頭辞の長さの取得関数
	@param left 語
	@param right 語
	@return 先頭から一致する字の数
	"""
	# 一致する字の計数
	length: int = 0
	while length < min(len(left), len(right)) and left[length] == right[length]:
		length += 1
	# 一致する長さの返戻
	return length

def common_suffix(left: str, right: str) -> int:
	"""
	２つの語の共通の接尾辞の長さの取得関数
	@param left 語
	@param right 語
	@return 末尾から一致する字の数
	"""
	# 逆順の語の共通の接頭辞の長さの返戻
	return common_prefix(left[::-1], right[::-1])

def word_pattern(word: str) -> str:
	"""
	規約の語の正規表現への変換関数
	全角の数字（数詞の例）は任意の数詞に当てる
	@param word 規約の語
	@return 正規表現
	"""
	# 数詞を数詞の字の並びとした正規表現の返戻
	return "".join(NUMBER_CLASS if part.isdigit() else re.escape(part) for part in re.split(r"([０-９]+)", word) if part)

def inflection(written: str, form: str) -> tuple[str, str, str]|None:
	"""
	表の形式用言の活用した形の正規表現の取得関数
	終止形の末の仮名を除いた語幹に，形容詞（末が「い」），上一段・下一段の動詞（「る」の前がイ段・エ段），ラ行五段の動詞（其の他の「る」）の活用語尾を続ける
	@param written 用いる表記（「無い」）
	@param form 用いない表記（「ない」）
	@return 用いる表記の語幹，用いない表記の語幹と正規表現（活用しない語は `None`）
	"""
	if len(form) < 2 or not common_suffix(written, form):
		# 活用語尾の無い語の返戻
		return None
	# 活用語尾の選択
	endings: str = (
		ADJECTIVE_ENDINGS if
		form[-1] == "い" else
		ICHIDAN_ENDINGS if form[-1] == "る" and form[-2] in ICHIDAN_STEM_END else GODAN_ENDINGS if form[-1] == "る" else ""
	)
	# 語幹と活用語尾の正規表現の返戻
	return (written[:-1], form[:-1], f"{re.escape(form[:-1])}(?:{endings})") if endings else None

def numeral_rules(lines: list[str], notation: Notation) -> None:
	"""
	漢字表記の数を数える表現（漢数字を算用数字へ）の規則の読込関数
	条文は助数詞を限らない為，漢数字の並びを全て候補とし，例の形（「第」の後，例の助数詞の前）に当たる物と，用いない表記の例（「第二引数」）其の物の形を確定とする
	前後の字と語を成す例の語は候補から外す
	@param lines 漢字表記の節の説明の行
	@param notation 読んだ規則の書込先
	"""
	# 例の前後の字の収集
	before: set[str] = set()
	after: set[str] = set()
	examples: list[tuple[str, str]] = []
	for line in lines:
		if "漢数字が前後の字と語を成す" in line:
			notation.masked.extend(word for word in QUOTED.findall(line) if re.search(f"[{NUMERALS}]", word))
		for _, avoided in CROSSED.findall(line):
			for form in QUOTED.findall(avoided):
				for match in re.finditer(f"[{NUMERALS}]+", form):
					examples.append((form[:match.start()], form[match.end():]))
					if match.start() and re.match(f"[{KANJI}]", form[match.start() - 1]):
						before.add(form[match.start() - 1])
					elif match.end() < len(form):
						after.add(form[match.end()])
	if before or after:
		certain: str = "|".join(
			[f"(?<=[{''.join(sorted(before))}])[{NUMERALS}]+"] * bool(before) +
			[f"(?<![{KANJI}])[{NUMERALS}]+(?=[{''.join(sorted(after))}])"] * bool(after)
		)
		notation.rules.append(
			Rule(
				notation.number["kanji"],
				f"[{NUMERALS}]+",
				"Arabic numerals",
				NUMERALS,
				follow="numeral",
				judged="when it counts something (keep kanji numerals that form a word with adjacent characters)",
				certain=f"(?:{certain})",
				examples=examples
			)
		)
	# 終了
	return

def kanji_table(notation: Notation, body: str) -> None:
	"""
	漢字表記の表・使分・例外の規則の読込関数
	表の行は「用いない表記」の語の核（〜と用いる表記との共通の接頭辞・活用の接尾辞を除いた部分）で当て，除いた接頭辞が直前に在る時だけ確定とする
	@param notation 読んだ規則の書込先
	@param body 漢字表記の節の本文
	"""
	# 説明の行と例外の語の読込
	lines: list[str] = prose_lines(body)
	exception_lines: list[str] = [line for line in lines if line.startswith("- ") and "（×「" in line and "〜" in line]
	notation.exceptions.extend(
		match.lstrip("〜") for line in exception_lines for match in QUOTED.findall(line.split("（×")[0]) if match.startswith("〜")
	)
	# 使分の段落の平仮名の語と，其の漢字の表記
	usage: dict[str, list[str]] = {}
	base: str|None = None
	for line in lines:
		if "の使分" in line and (quoted := QUOTED.findall(line)):
			base = quoted[0]
			usage[base] = []
		elif base and line.startswith("- 「") and (quoted := QUOTED.findall(line)):
			if quoted[0] != base:
				usage[base].append(quoted[0])
		elif base and not line.startswith(("-", "\t")):
			base = None
	judged_words: set[str] = {word for words in usage.values() for word in words} | set(usage)
	cores: set[str] = set()
	# 例外「動詞活用＋助動詞「ない」」の助動詞と，表の上一段・下一段の動詞の語幹（「出来」）
	auxiliaries: list[str] = [word for line in exception_lines for word in re.findall(r"動詞活用＋助動詞「([^」]+)」", line)]
	ichidan_stems: list[str] = []
	for line in lines:
		cells: list[str] = [cell.strip() for cell in line.split("|")[1:-1]]
		if len(cells) != 3 or cells[0] in ("分類", "---"):
			continue
		kind, written, avoided = cells
		first: str = ""
		for form in avoided.split("／"):
			is_suffixed: bool = form.startswith("〜")
			core_written: str = written.lstrip("〜")
			core: str = form.lstrip("〜")
			# 〜の後の共通の接頭辞（「の」「する」等）は文脈とし，確定の条件にする
			head: int = common_prefix(core_written, core) if is_suffixed else 0
			context: str = core[:head]
			core_written, core = core_written[head:], core[head:]
			if kind.startswith("動詞") and len(core) - common_suffix(core_written, core) > 1:
				# 動詞の活用する語尾を除く
				tail: int = common_suffix(core_written, core)
				core_written, core = core_written[:-tail], core[:-tail]
			reason: str = ""
			if core in judged_words or any(core in word for word in notation.exceptions) or written.lstrip("〜") in judged_words:
				reason = USAGE_OR_EXCEPTION
			elif context:
				reason = f"\"{core}\" not preceded by \"{context}\""
			elif is_suffixed and len(core) < 3 and len(core_written) < 2:
				# 漢字１字に当たる２字の仮名（「ごと」「など」）は同じ綴りの別の語（「丸ごと」「記号ごと」）が在る
				reason = "may be another word with the same spelling"
			# 形式用言は活用した形（「なければ」「できれば」）も当てる
			inflected: tuple[str, str, str]|None = inflection(core_written, core) if "用言" in kind else None
			notation.rules.append(
				Rule(
					notation.number["kanji"],
					inflected[2] if inflected else re.escape(core),
					core_written,
					core[0],
					context=context,
					judged=reason,
					follow="word" if not is_suffixed and re.fullmatch(f"[{HIRAGANA}]+", core) else ""
				)
			)
			# 照合は用いない表記の最初の形へ揃える（「何れ」「どれ」→「いずれ」）
			# 使分・例外の語は意味で表記が決まる為，黙って揃えず直しを確かめる組とする
			first = first or core
			pairs: list[tuple[str, str]] = notation.usage if reason == USAGE_OR_EXCEPTION else notation.canonical
			pairs.append((core_written, first))
			if core != first:
				pairs.append((core, first))
			if inflected:
				(notation.usage_stems if reason == USAGE_OR_EXCEPTION else notation.stems).append(inflected[:2])
				if core[-1] == "る" and core[-2:-1] in ICHIDAN_STEM_END:
					ichidan_stems.append(inflected[0])
			if kind.startswith("動詞"):
				notation.verb_words.append(core_written)
			cores.add(core)
	# 例外の語は活用した形（「しなければ」「でなく」）を含め，表の動詞の未然形に続く助動詞（「出来ない」）も例外とする
	exempt: list[str] = [inflected[2] if (inflected := inflection(word, word)) else re.escape(word) for word in notation.exceptions]
	exempt += [
		re.escape(stem) + (inflected[2] if (inflected := inflection(auxiliary, auxiliary)) else re.escape(auxiliary)) for stem in
		ichidan_stems for auxiliary in auxiliaries
	]
	notation.exempt = re.compile("|".join(exempt)) if exempt else None
	for kana, kanji in usage.items():
		notation.usage.extend((variant, kana) for variant in kanji)
		notation.usage_stems.extend(inflected[:2] for variant in kanji if (inflected := inflection(variant, kana)))
		if kana not in cores:
			notation.rules.append(
				Rule(notation.number["kanji"], re.escape(kana), " / ".join(kanji), kana[0], judged=f"usage distinction of \"{kana}\"")
			)
	numeral_rules(lines, notation)
	for line in lines:
		for written_part, avoided_part in CROSSED_GROUP.findall(line):
			# 例外の例（「〜しない」（×「〜し無い」））は前の語を示す「〜」を除き，用いる表記が複数なら同じ順の用いない表記と組む
			written_forms: list[str] = [form.lstrip("〜") for form in QUOTED.findall(written_part)]
			avoided_forms: list[str] = QUOTED.findall(avoided_part)
			for index, form in enumerate(avoided_forms):
				if re.search(f"[{NUMERALS}]", form):
					continue
				target: str = written_forms[index] if len(written_forms) == len(avoided_forms) else written_forms[-1]
				bare: str = form.lstrip("〜")
				# 規約が別語とする用いない表記（「し無い」と形容詞「無い」）は，其の文を理由とする文脈で判断の候補とする
				judged: str = next((sentence for sentence in line.split("．") if "別語" in sentence), "")
				inflected = inflection(target, bare) if judged else None
				notation.rules.append(
					Rule(
						notation.number["kanji"],
						inflected[2] if inflected else word_pattern(bare),
						target,
						DIGITS + WIDE_DIGITS + NUMERALS if bare[0] in WIDE_DIGITS else bare[0],
						judged=judged
					)
				)
				if judged:
					# 別語の組は照合で黙って揃えず，直しを確かめる変化として出す（活用した形を含める）
					notation.distinct.append((bare, target, ""))
					if inflected:
						notation.distinct.append((inflected[1], inflected[0], f"(?=[{HIRAGANA}])"))
				else:
					# 照合は用いない表記を規約の表記へ揃える（「１ヶ所」→「１箇所」）
					notation.canonical.append((bare, target))
	# 終了
	return

def term_rules(body: str, notation: Notation) -> None:
	"""
	日本語の記述の用語・長音符号の規則の読込関数
	@param body 日本語の記述の節の本文
	@param notation 読んだ規則の書込先
	"""
	# 用語・長音符号の規則の追加
	for line in prose_lines(body):
		if line.startswith("定着した日本語訳の例"):
			notation.masked.extend(QUOTED.findall(line))
		for avoided, written in ARROW.findall(line):
			if re.fullmatch(r"[A-Za-z-]+", avoided):
				notation.english[avoided.lower()] = written
				notation.canonical.append((written, avoided))
		for match in CROSSED.finditer(line):
			written: str = match.group(1)
			# 語の前の限定（「〜を指す」）が在る語は文脈で判断する
			limited: str = line[2:match.start()].strip() if line.startswith("- ") else ""
			for form in QUOTED.findall(match.group(2)):
				if written.startswith(form) and written[len(form):] == "ー":
					notation.long_forms.add(form)
					notation.rules.append(Rule(notation.number["terms"], f"{re.escape(form)}(?!ー)", written, form[0]))
				else:
					# 送仮名で終わる語は，漢字の語に続く物（「複写し」）を別の語とする
					boundary: str = f"(?<![{KANJI}])" if re.match(f"[{HIRAGANA}]", form[-1]) else ""
					notation.rules.append(
						Rule(
							notation.number["terms"],
							boundary + re.escape(form),
							written,
							form[0],
							judged=f"when it has the sense \"{limited}\"" if limited else ""
						)
					)
				notation.canonical.append((written, form))
	if notation.long_forms:
		# 規則は原語の語末で決まる為，語末がア列・イ列の片仮名語を全て判断の候補とする
		notation.long_vowel = re.compile(f"[{KATAKANA}]*[{LONG_VOWEL_END}](?![{KATAKANA}])")
	# 終了
	return

def omitted_verb_rules(noun: str, written: str, verb: str, notation: Notation) -> None:
	"""
	送仮名省略の例の語の，送仮名を省いた動詞と送仮名を一部だけ省いた語の規則の読込関数
	省いた表記の最後の漢字迄（「呼出」）に動詞（「呼び出す」）の最後の漢字の後の活用した形を付けた物（「呼出す」「呼出さ」「呼出し」「切替え」）は，名詞なら全てを省き，動詞なら省かない為，確定とする
	名詞の送仮名の一部を残した表記（「組合せ」）に動詞の語尾を付けた形（「組合せる」）も確定とする
	@param noun 名詞（「呼び出し」）
	@param written 規約の表記（「呼出」）
	@param verb 動詞（「呼び出す」）
	@param notation 読んだ規則の書込先
	"""
	# 漢字で終わる語幹の切出
	stem: re.Match[str]|None = re.match(f".*[{KANJI}]", written)
	verb_stem: re.Match[str]|None = re.match(f".*[{KANJI}]", verb)
	noun_stem: re.Match[str]|None = re.match(f".*[{KANJI}]", noun)
	if not stem or not verb_stem or not noun_stem:
		# 漢字の無い例の終了
		return
	verb_tail: str = verb[verb_stem.end():]
	noun_tail: str = noun[noun_stem.end():]
	patterns: list[str] = []
	if len(verb_tail) > 1 and verb_tail[-1] == "る" and verb_tail[-2] in ICHIDAN_STEM_END:
		# 上一段・下一段の動詞は，語尾の「る」の前迄で送仮名を省いた形に為る（「切替え」「組合わせ」）
		patterns.append(re.escape(stem.group() + verb_tail[:-1]))
		notation.omitted.append((written, stem.group() + verb_tail[:-1]))
	elif verb_tail[-1:] in GODAN_ROWS:
		# 五段の動詞は，語尾の行の字（助詞と同じ字を除く）が続く形（「呼出す」「取込ん」「取込み」）
		row: str = "".join(kana for kana in GODAN_ROWS[verb_tail[-1]] if kana not in NOUN_PARTICLES)
		patterns.append(re.escape(stem.group() + verb_tail[:-1]) + f"[{row}]")
		if stem.group() == written and noun_tail:
			notation.omitted.append((written, written + noun_tail))
	if noun_tail and verb_tail.startswith(noun_tail) and verb_tail != noun_tail:
		# 名詞の送仮名の一部を残した表記に動詞の語尾を付けた形（「組合せる」「切替る」）
		patterns.append(re.escape(written + verb_tail[len(noun_tail):]))
	notation.rules.extend(
		Rule(notation.number["okurigana"], pattern, f"{written} (noun) / {noun}, {verb} (verb)", written[0]) for pattern in patterns
	)
	# 照合は送仮名を付けた形の漢字迄（「呼び出」）を，省いた形（「呼出」）へ揃える
	notation.omitted.append((stem.group(), noun[:noun_stem.end()]))
	# 終了
	return

def okurigana_rules(role: str, body: str, notation: Notation) -> None:
	"""
	ら抜言葉・複合名詞の送仮名省略の「用いない表記」→「規約の表記」の規則の読込関数
	ら抜言葉は例の共通の語尾の前で除く字（「ら」）の形を文脈で判断する候補にし，送仮名省略は名詞の例の語を，動詞の用法を文脈で分ける候補にする
	@param role 節の役割（`ranuki` 又は `okurigana`）
	@param body 節の本文
	@param notation 読んだ規則の書込先
	"""
	# 例の行毎の規則の追加
	for line in prose_lines(body):
		# 例の括弧が挙げる動詞の形（「（動詞：「呼び出す」は其の儘）」）
		verb: re.Match[str]|None = re.search(r"動詞：「([^」]+)」", line)
		for avoided, written in ARROW.findall(line):
			is_suffix: bool = avoided.startswith("〜")
			avoided, written = avoided.lstrip("〜"), written.lstrip("〜")
			if role == "okurigana":
				notation.omitted.append((written, avoided))
				notation.rules.append(
					Rule(notation.number[role], re.escape(avoided), written, avoided[0], judged="unless used as a verb", is_suffix=is_suffix)
				)
				if verb:
					omitted_verb_rules(avoided, written, verb.group(1), notation)
				continue
			head: int = common_prefix(avoided, written)
			tail: int = common_suffix(avoided, written)
			# 字を除くだけの例（「食べられる」→「食べれる」）は除く字と続く１字の形を一般の候補にし，其れ以外の例は其の語を候補にする
			removed: str = avoided[head:len(avoided) - tail]
			pattern: str = (
				re.escape(removed + avoided[len(avoided) - tail]) if head + tail == len(written) and removed and tail else re.escape(avoided)
			)
			is_literal: bool = pattern == re.escape(avoided)
			# 照合は除く字の形（「られ」→「れ」）か例の語を，規約の表記へ揃える
			notation.dropped.append(
				(avoided, written) if is_literal else (removed + avoided[len(avoided) - tail], avoided[len(avoided) - tail])
			)
			if all(rule.pattern != pattern for rule in notation.rules):
				notation.rules.append(
					Rule(
						notation.number[role],
						pattern,
						written if is_literal else f"potential form without \"{removed}\"",
						(avoided if is_literal else removed)[0],
						judged="unless passive, honorific or spontaneous"
					)
				)
	# 終了
	return

def harvest_names(text: str, notation: Notation) -> None:
	"""
	規約が英字の儘・片仮名で書く語の収集関数
	見出・目次・コード例・コードスパン・鉤括弧の引用・否定例を除いた説明の語を，規約が名前・略語・定着した語として書く物と見做す
	規約が１度でもコードスパンで囲む語（`return`, `nullptr` 等）はコードとし，対象の欄の言語名を除いて名前に含めない
	@param text 規約の全文
	@param notation 読んだ規則の書込先
	"""
	# 説明の語の収集
	is_in_code: bool = False
	for line in text.splitlines():
		if line.startswith("```"):
			is_in_code ^= True
			continue
		if is_in_code or line.startswith("#"):
			continue
		notation.code_words.update(
			match.group()[len(match.group(1)):-len(match.group(1))].strip() for match in CODE_SPAN.finditer(line)
		)
		# 否定例と，見出（構文の名前を題とする）を写す目次の行は説明の語でない
		if "❌" in line or TABLE_OF_CONTENTS.match(line):
			continue
		# リンク先・強調の記号は説明の語でない
		plain: str = QUOTED.sub(" ", CODE_SPAN.sub(" ", CROSSED_PART.sub(" ", line)))
		plain = re.sub(r"\]\([^)]*\)|\*\*", " ", plain)
		tokens: list[str] = ASCII_TOKEN.findall(plain)
		notation.names.update(token.strip(".,:;()[]") for token in tokens if LETTER.search(token))
		notation.marks.update(token for token in tokens if not re.search("[A-Za-z0-9]", token) and not line.startswith("|"))
		notation.katakana.update(re.findall(f"[{KATAKANA}]+", plain))
	# 先頭が小文字の語（`void` 等）は固有名詞の例外に当たらない為，名前に含めない
	notation.names = {name for name in notation.names - notation.code_words if not name[:1].islower()}
	for match in re.finditer(r"^\*\*対象\*\*：(.*)$", text, re.M):
		notation.names.update(re.sub(r"\s*\(.*?\)", "", name).strip() for name in match.group(1).split(","))
	# 終了
	return

def doc_tables(body: str, notation: Notation) -> None:
	"""
	ドキュメントコメントの表と例の記法の読込関数
	表の記法の欄・本文の形式の欄のタグ，XML の要素，「宣言名で始め」る言語と其の記法，例が欄を置かずに説明を続けるタグを読む
	@param body ドキュメントコメントの節の本文
	@param notation 読んだ規則の書込先
	"""
	# 表の記法の読込
	rows: list[list[str]] = [
		cells for line in body.splitlines() if line.startswith("|") and
		len(cells := [cell.strip() for cell in line.split("|")[1:-1]]) == 3
	]
	tags: list[str] = [tag for cells in rows for tag in re.findall(r"`([^`]*[@<#-][^`]*)`", " ".join(cells))]
	notation.doc_tags = sorted(
		{stem for tag in tags if (stem := re.sub(r"\s*(?:名前|<[^>]*>)\s*:?$", "", tag).strip())},
		key=len,
		reverse=True
	)
	# 表が名前の欄を書く記法 (`- Parameter 名前:`) は，続く名前も記法として外す
	notation.named_doc_tags = {re.sub(r"\s*名前\s*:?$", "", tag).strip() for tag in tags if re.search(r"名前\s*:?$", tag)}
	notation.xml_tags = {match.group(1) for tag in tags if (match := XML_TAG.fullmatch(tag))}
	for language, marks, form in rows:
		if "宣言名で始め" in form:
			# 本文の形式が宣言名で始める言語は，其の記法の直後の宣言の名前を記法の一部とする
			notation.lead_name.update((name.strip(), tuple(re.findall(r"`([^`]+)`", marks))) for name in language.split(","))
	is_in_code: bool = False
	for line in body.splitlines():
		if line.startswith("```"):
			is_in_code ^= True
		elif is_in_code and (bare := re.search(r"([@\\][A-Za-z]\w*)\s+[^\x00-\x7f]", line)):
			# 例がタグの後に欄を置かず日本語の説明を書く物 (`@return 当該地点の標高`)
			notation.bare_tags.add(bare.group(1))
	# 終了
	return

def own_prose(text: str, kanji: str) -> str:
	"""
	規約自身の表記の照合に使う本文の取得関数
	コード例・否定例の行，用いない表記 (`（×「…」）`, `「…」→`)，鉤括弧で引いた例，漢字表記の表の用いない表記の欄を除く
	@param text 規約の全文
	@param kanji 漢字表記の節の本文（表の行を除く為）
	@return 説明の本文
	"""
	# 説明の行の選別
	table: set[str] = {line for line in kanji.splitlines() if line.startswith("|")}
	kept: list[str] = []
	is_in_code: bool = False
	for line in text.splitlines():
		if line.startswith("```"):
			is_in_code ^= True
		elif not is_in_code and "❌" not in line:
			kept.append(
				"|".join(line.split("|")[:3]) if line in table else QUOTED.sub(" ", ARROW_LEFT.sub(" ", CROSSED_PART.sub(" ", line)))
			)
	# 本文の返戻
	return "\n".join(kept)

@functools.lru_cache(maxsize=4)
def load(path: str) -> Notation:
	"""
	規約の本文からの表記の規則の読込関数
	規則を一致の先頭の字毎に引ける様に纏め，本文の走査では先頭に為り得る字の位置だけで規則を試す
	@param path 規約の原文のパス
	@return 読んだ規則
	"""
	# 節毎の規則の読込
	text: str = Path(path).read_text(encoding="UTF-8")
	sections: dict[str, tuple[str, str]] = section_bodies(text)
	notation: Notation = Notation()
	notation.number = {role: sections[title][0] for role, title in TITLES.items() if title in sections}
	bodies: dict[str, str] = {role: sections[title][1] for role, title in TITLES.items() if title in sections}
	if "terms" in bodies:
		term_rules(bodies["terms"], notation)
	if "kanji" in bodies:
		kanji_table(notation, bodies["kanji"])
	for role in "ranuki", "okurigana":
		if role in bodies:
			okurigana_rules(role, bodies[role], notation)
	harvest_names(text, notation)
	notation.prose = own_prose(text, bodies.get("kanji", ""))
	notation.kana_runs = set(KANA_RUN.findall(notation.prose))
	notation.kanji_frames = {(frame.group(1), frame.group(3)) for frame in KANJI_FRAME.finditer(notation.prose)}
	doc_tables(bodies.get("doc", ""), notation)
	# 先頭の字で規則を引き，其の位置で長い物から当てる（全ての位置で全規則を試さない）
	for rule in sorted(notation.rules, key=lambda rule: -len(re.sub(r"\(\?<?[=!][^)]*\)|\\", "", rule.pattern))):
		compiled: re.Pattern[str] = re.compile(rule.pattern)
		for char in rule.first:
			notation.by_first.setdefault(char, []).append((compiled, rule))
	# 規則の無い規約（表記の節が無い）では走査しない
	notation.starts = re.compile(f"[{re.escape(''.join(notation.by_first))}]") if notation.by_first else None
	# 読んだ規則の返戻
	return notation

@dataclass(frozen=True)
class Syntax:
	"""
	コメントを切り出す為の言語毎の字句解析の設定
	"""

	line: tuple[str, ...] = () # 行コメントの開始記号
	block: tuple[tuple[str, str], ...] = () # ブロックコメントの開始・終了記号
	is_nested: bool = False # ブロックコメントがネストする
	quotes: str = "\"'" # 文字列の引用符
	has_triple: bool = False # 三重引用符の文字列
	has_backtick: bool = False # 逆引用符の文字列（エスケープは `has_regex` の言語だけ）
	has_regex: bool = False # スラッシュで囲む正規表現リテラル
	has_docstring: bool = False # 本体の先頭の文字列をドキュメントとする
	has_char_literal: bool = False # 単引用符が文字のリテラル（識別子の直後は数字の区切・ライフタイム）
	is_multiline: bool = False # 引用符の文字列が行を跨ぐ
	raw: str = "" # 生の文字列の接頭辞（C++ の `R`, Rust の `r`, C# の `@`）
	has_url: bool = False # 引用符の無い `url(…)` の中をコメントの開始と読まない
	embedded: tuple[tuple[str, str], ...] = () # 中を別の言語で読む要素の名前と其の言語名（HTML の `style`，`script`）

# C, C++ で共有する字句解析の設定
C_LIKE: Syntax = Syntax(("//",), (("/*", "*/"),), has_char_literal=True, raw="R")

# 言語名毎の字句解析の設定
SYNTAXES: dict[str, Syntax] = {
	"C": C_LIKE,
	"C++": C_LIKE,
	"C#": Syntax(("//",), (("/*", "*/"),), has_triple=True, has_char_literal=True, raw="@"),
	"Java": Syntax(("//",), (("/*", "*/"),), has_triple=True, has_char_literal=True),
	"Go": Syntax(("//",), (("/*", "*/"),), has_backtick=True, has_char_literal=True),
	"Rust": Syntax(("//",), (("/*", "*/"),), is_nested=True, quotes="\"'", has_char_literal=True, is_multiline=True, raw="r"),
	"Kotlin": Syntax(("//",), (("/*", "*/"),), is_nested=True, has_triple=True, has_char_literal=True),
	"Swift": Syntax(("//",), (("/*", "*/"),), is_nested=True, quotes="\"", has_triple=True),
	"PHP": Syntax(("//", "#"), (("/*", "*/"),), is_multiline=True),
	"JavaScript": Syntax(("//",), (("/*", "*/"),), has_backtick=True, has_regex=True),
	"TypeScript": Syntax(("//",), (("/*", "*/"),), has_backtick=True, has_regex=True),
	"Ruby": Syntax(("#",), (("=begin", "=end"),), has_backtick=True, has_regex=True, is_multiline=True),
	"Python": Syntax(("#",), (), has_triple=True, has_docstring=True),
	"JSONC": Syntax(("//",), (("/*", "*/"),), quotes="\""),
	"HTML": Syntax((), (("<!--", "-->"),), quotes="", embedded=(("style", "CSS"), ("script", "JavaScript"))),
	"CSS": Syntax((), (("/*", "*/"),), has_url=True),
	"SCSS": Syntax(("//",), (("/*", "*/"),), has_url=True)
}

# 字句解析で読むリテラルの形
URL_FUNCTION: str = "url("
CHAR_LITERAL: re.Pattern[str] = re.compile(r"'(?:\\[^'\n]{1,10}|[^\\'\n]{1,2})'")
CPP_RAW: re.Pattern[str] = re.compile(r'(?<![\w])(?:u8|[uUL])?R"([^()\\\s]{0,16})\(')
RUST_RAW: re.Pattern[str] = re.compile(r'(?<![\w])b?r(#*)"')

@functools.lru_cache(maxsize=None)
def starts_of(syntax: Syntax) -> re.Pattern[str]:
	"""
	字句解析で意味を持つ字の正規表現の取得関数
	其れ以外の字を１度の探索で飛ばす
	@param syntax 言語の字句解析の設定
	@return コメント・リテラルの開始に為り得る字の正規表現
	"""
	# 開始に為り得る記号の収集
	marks: list[str] = [*syntax.line, *(pair[0] for pair in syntax.block), *syntax.quotes]
	marks += ["`"] * syntax.has_backtick + ["/"] * syntax.has_regex + [URL_FUNCTION] * syntax.has_url
	# 開始の字の選択肢の返戻
	return re.compile("|".join(re.escape(mark) for mark in sorted(set(marks), key=len, reverse=True)))

def string_end(text: str, start: int, syntax: Syntax) -> int:
	"""
	文字列・文字のリテラルの終端の探索関数
	@param text 原文
	@param start 開く引用符の位置
	@param syntax 言語の字句解析の設定
	@return リテラルの直後の位置（文字列でなければ `start`）
	"""
	# 引用符の種類毎の終端の判定
	char: str = text[start]
	if syntax.has_triple and char != "`" and text.startswith(char * 3, start):
		end: int = text.find(char * 3, start + 3)
		# 三重引用符の文字列の直後の返戻
		return len(text) if end < 0 else end + 3
	if char == "'" and syntax.has_char_literal:
		if start and (text[start - 1].isalnum() or text[start - 1] == "_"):
			# 数字の区切・ライフタイムの返戻
			return start
		literal: re.Match[str]|None = CHAR_LITERAL.match(text, start)
		# 文字のリテラルの直後の返戻（閉じない単引用符は Rust のライフタイム）
		return literal.end() if literal else start
	if char == "\"" and syntax.raw == "R" and (raw := CPP_RAW.search(text, max(0, start - 3), start + 1)) and raw.end() > start:
		end = text.find(f"){raw.group(1)}\"", start)
		# C++ の生の文字列の直後の返戻
		return len(text) if end < 0 else end + len(raw.group(1)) + 2
	if (
		char == "\"" and syntax.raw == "r" and (raw := RUST_RAW.search(text, max(0, start - 18), start + 1)) and raw.end() == start + 1
	):
		end = text.find("\"" + raw.group(1), start + 1)
		# Rust の生の文字列の直後の返戻
		return len(text) if end < 0 else end + len(raw.group(1)) + 1
	is_verbatim: bool = char == "\"" and syntax.raw == "@" and start and text[start - 1] == "@"
	has_escape: bool = not is_verbatim and (char != "`" or syntax.has_regex)
	index: int = start + 1
	while index < len(text):
		current: str = text[index]
		if current == "\\" and has_escape:
			index += 2
			continue
		if current == char:
			if is_verbatim and text.startswith(char * 2, index):
				index += 2
				continue
			# 閉じる引用符の直後の返戻
			return index + 1
		if current == "\n" and char != "`" and not syntax.is_multiline and not is_verbatim:
			# 閉じない行末の返戻
			return index
		index += 1
	# 原文の末尾の返戻
	return len(text)

def regex_end(text: str, start: int) -> int:
	"""
	スラッシュで囲む正規表現リテラルの終端の探索関数
	@param text 原文
	@param start 開くスラッシュの位置
	@return リテラルの直後の位置（リテラルでなければ `start`）
	"""
	# 除算との判別
	if (
		(before := text[max(0, start - 16):start].rstrip()) and before[-1] not in "(,=:[!&|?{};+-*%<>~^" and
		not re.search(r"\b(?:return|typeof|when|if|unless)$", before)
	):
		# 除算の返戻
		return start
	index: int = start + 1
	is_in_class: bool = False
	while index < len(text) and text[index] != "\n":
		if text[index] == "\\":
			index += 1
		elif text[index] == "[":
			is_in_class = True
		elif text[index] == "]":
			is_in_class = False
		elif text[index] == "/" and not is_in_class:
			# 閉じるスラッシュの直後の返戻
			return index + 1
		index += 1
	# 閉じない為の除算の返戻
	return start

def is_docstring(text: str, start: int) -> bool:
	"""
	三重引用符の文字列が本体の先頭のドキュメンテーション文字列かの判定関数
	行の先頭に在り，前のコードの行が `:` で終わるか，前にコードが無い（モジュールの先頭）時とする
	@param text 原文
	@param start 開く引用符の位置
	@return ドキュメンテーション文字列なら `True`
	"""
	# 行の先頭の判定
	line_start: int = text.rfind("\n", 0, start) + 1
	if text[line_start:start].strip(" \t") not in ("", "r", "u", "R", "U"):
		# 文の途中の文字列の返戻
		return False
	previous: list[str] = [
		line for line in text[max(0, line_start - 4096):line_start].splitlines() if line.strip() and not line.lstrip().startswith("#")
	]
	# 前のコードの行が本体を開くか，前にコードが無い事の返戻
	return not previous and line_start < 4096 or bool(previous) and previous[-1].rstrip().endswith(":")

@functools.lru_cache(maxsize=None)
def element_finder(syntax: Syntax) -> re.Pattern[str]:
	"""
	ブロックコメントの開始記号と，中を別の言語で読む要素の開始タグの正規表現の取得関数
	@param syntax 要素を持つ言語の字句解析の設定
	@return 開始記号か開始タグ（要素の名前をキャプチャする）の正規表現
	"""
	# 開始タグは要素の名前迄とし（名前は空白・`/`・`>` で終わる），属性は `start_tag` が読む
	tag: str = f"<({'|'.join(re.escape(name) for name, _ in syntax.embedded)})(?=[{HTML_SPACE}/>]|\\Z)"
	# 選択肢の返戻
	return re.compile("|".join([*(re.escape(pair[0]) for pair in syntax.block), tag]), re.I)

def start_tag(text: str, index: int) -> tuple[int, dict[str, str]]|None:
	"""
	HTML の開始タグの属性の読込関数
	HTML の字句の規則に沿って１度だけ前へ走査し，引用符は属性の `=` の後（空白を挟んで良い）の値の先頭でだけ値を囲む物とする
	@param text 原文
	@param index 要素の名前の直後の位置
	@return 開始タグの直後の位置と，属性の名前（小文字）から最初の値への対応（`>` が無ければ `None`）
	"""
	# 属性の走査
	attributes: dict[str, str] = {}
	length: int = len(text)
	while index < length:
		char: str = text[index]
		if char == ">":
			# 開始タグの直後の位置と属性の返戻
			return index + 1, attributes
		if char in HTML_SPACE or char == "/":
			index += 1
			continue
		# 属性の名前は最初の字（`=` を含む）から空白・`/`・`>`・`=` の前迄
		start: int = index
		index += 1
		while index < length and text[index] not in HTML_SPACE and text[index] not in "/>=":
			index += 1
		name: str = text[start:index].lower()
		while index < length and text[index] in HTML_SPACE:
			index += 1
		value: str = ""
		if index < length and text[index] == "=":
			index += 1
			while index < length and text[index] in HTML_SPACE:
				index += 1
			if index < length and text[index] in "\"'":
				close: int = text.find(text[index], index + 1)
				if close < 0:
					# 閉じない引用符の値の返戻
					return None
				value = text[index + 1:close]
				index = close + 1
			else:
				# 引用符の無い値は空白・`>` の前迄で，中の引用符は値の字とする
				start = index
				while index < length and text[index] not in HTML_SPACE and text[index] != ">":
					index += 1
				value = text[start:index]
		attributes.setdefault(name, value)
	# `>` の無い開始タグの返戻
	return None

def should_read_embedded(name: str, attributes: dict[str, str]) -> bool:
	"""
	HTML の `script`, `style` の要素の中身（開始タグと終了タグの間）を，其の要素の言語 (JavaScript, CSS) として読むかの判定関数
	最初の `type` の属性の値を，文字参照を戻し前後の空白を除いて，大小文字を区別せずに比べる
	@param name 要素の名前（小文字）
	@param attributes 開始タグの属性（名前は小文字，値は囲む引用符を除いた物）
	@return `type` が無いか空の時と，`script` で `module`・JavaScript の MIME 型（`;` の後のパラメーターを除く）の時，`style` で `text/css` の時に真
	"""
	if "type" not in attributes:
		# `type` の無い要素の返戻
		return True
	# 型の値の正規化
	value: str = html.unescape(attributes["type"]).strip(TYPE_TRIM).lower()
	if name == "style":
		# スタイルの型の判定の返戻
		return value in ("", CSS_TYPE)
	# スクリプトの型の判定の返戻
	return value in ("", "module") or value.split(";")[0].strip(TYPE_TRIM) in JAVASCRIPT_TYPES

def comment_spans(text: str, syntax: Syntax) -> list[tuple[int, int, str]]:
	"""
	コメントの範囲の切出関数
	文字列・文字・正規表現のリテラルを飛ばし，行コメント・ブロックコメントと，Python の本体の先頭の文字列を範囲として返す
	@param text 原文
	@param syntax 言語の字句解析の設定
	@return 開始・終了の位置と開始記号の並び
	"""
	if syntax.embedded:
		# 要素の中を別の言語で読む言語の範囲の返戻
		return embedded_spans(text, syntax)
	# コメント・リテラルの走査
	spans: list[tuple[int, int, str]] = []
	finder: re.Pattern[str] = starts_of(syntax)
	index: int = 0
	while (found := finder.search(text, index)) is not None:
		index = found.start()
		mark: str = found.group()
		block: tuple[str, str]|None = next((pair for pair in syntax.block if pair[0] == mark), None)
		if mark == "=begin" and (not index or text[index - 1] == "\n") and not text[index + len(mark):index + len(mark) + 1].strip():
			# Ruby の埋込文書は行頭の `=begin` から，行頭で空白か行末が続く `=end` 迄（`=ending` 等は終わりでない）
			closing: re.Match[str]|None = EMBEDDED_END.search(text, index + len(mark))
			cursor: int = closing.end() if closing else len(text)
			spans.append((index, cursor, mark))
			index = cursor
		elif block and mark != "=begin":
			depth: int = 1
			cursor = index + len(mark)
			while depth and cursor < len(text):
				close: int = text.find(block[1], cursor)
				opening: int = text.find(block[0], cursor, close) if syntax.is_nested and close > -1 else -1
				if close < 0:
					cursor = len(text)
				elif opening > -1:
					depth += 1
					cursor = opening + len(block[0])
				else:
					depth -= 1
					cursor = close + len(block[1])
			spans.append((index, cursor, mark))
			index = cursor
		elif mark in syntax.line and not (mark == "#" and syntax.block and text.startswith("#[", index)):
			end: int = text.find("\n", index)
			end = len(text) if end < 0 else end
			spans.append((index, end, mark))
			index = end
		elif mark == "/":
			index = max(regex_end(text, index), index + 1)
		elif mark == URL_FUNCTION:
			# 引用符の無い URL は `)` 迄で，中の `/*`，`//` はコメントでない（関数名の一部の `url(` は飛ばさない）
			is_named: bool = bool(index) and (text[index - 1].isalnum() or text[index - 1] in "-_")
			is_quoted: bool = text[index + len(mark):index + len(mark) + 1] in ("\"", "'")
			closing: int = text.find(")", index)
			index = index + len(mark) if is_named or is_quoted or closing < 0 else closing + 1
		elif mark in syntax.quotes or mark == "`":
			end = string_end(text, index, syntax)
			if syntax.has_docstring and text.startswith(mark * 3, index) and is_docstring(text, index):
				spans.append((index, end, mark * 3))
			index = max(end, index + 1)
		else:
			index += len(mark)
	# コメントの範囲の返戻
	return spans

def embedded_spans(text: str, syntax: Syntax) -> list[tuple[int, int, str]]:
	"""
	要素の中に別の言語を書く言語（HTML の `<style>`, `<script>`）のコメントの範囲の切出関数
	要素の外は其の言語のブロックコメントを，要素の中（終了タグ迄）は其の要素の言語のコメントを切り出す
	@param text 原文
	@param syntax 要素を持つ言語の字句解析の設定
	@return 開始・終了の位置と開始記号の並び
	"""
	# 囲みコメントと要素の走査
	spans: list[tuple[int, int, str]] = []
	languages: dict[str, str] = {name: language for name, language in syntax.embedded}
	finder: re.Pattern[str] = element_finder(syntax)
	index: int = 0
	while (found := finder.search(text, index)) is not None:
		if found.group(1) is None:
			closing: str = next(pair[1] for pair in syntax.block if pair[0] == found.group())
			end: int = text.find(closing, found.end())
			end = len(text) if end < 0 else end + len(closing)
			spans.append((found.start(), end, found.group()))
			index = end
			continue
		name: str = found.group(1).lower()
		tag: tuple[int, dict[str, str]]|None = start_tag(text, found.end())
		if tag is None:
			# 閉じない開始タグは原文の終わり迄続き，後に読む物は無い
			break
		inner_start, attributes = tag
		stop: re.Match[str]|None = re.compile(f"</{re.escape(name)}\\s*>", re.I).search(text, inner_start)
		inner_end: int = stop.start() if stop else len(text)
		# 中は `type` が其の要素の言語を示す時だけ読み，其の他（テンプレート・データのブロック等）は読まない
		if should_read_embedded(name, attributes):
			spans.extend(
				(inner_start + start, inner_start + end, mark) for start, end, mark in
				comment_spans(text[inner_start:inner_end], SYNTAXES[languages[name]])
			)
		index = stop.end() if stop else len(text)
	# コメントの範囲の返戻
	return spans

@functools.lru_cache(maxsize=None)
def all_marks(syntax: Syntax) -> Syntax:
	"""
	要素の中に書く言語の記号を併せた，コメントの記号の設定の取得関数
	@param syntax 言語の字句解析の設定
	@return 行コメント・ブロックコメントの記号に，要素の言語の記号を加えた設定（要素の無い言語は其の儘）
	"""
	if not syntax.embedded:
		# 其の儘の設定の返戻
		return syntax
	# 要素の言語の記号の併合
	inner: list[Syntax] = [SYNTAXES[language] for _, language in syntax.embedded]
	line: tuple[str, ...] = tuple(dict.fromkeys([*syntax.line, *(mark for other in inner for mark in other.line)]))
	block: tuple[tuple[str, str], ...] = tuple(dict.fromkeys([*syntax.block, *(pair for other in inner for pair in other.block)]))
	# 記号を併せた設定の返戻
	return Syntax(line, block, quotes="")

def comment_lines(text: str, syntax: Syntax, spans: list[tuple[int, int, str]]|None = None) -> list[tuple[int, str, str]]:
	"""
	コメントの本文の行の取得関数
	開始・終了記号，ドキュメントの行頭の `*`，セクションコメントの `=` の並びを除く
	ディレクティブの形の英字だけの行（記号の直後に空白の無い行，`名前: 値` の行），アノテーションの行（`@名前(…)` 等），インデントしたコードの例の行に，英字の候補を文脈で判断とする理由を付ける
	@param text 原文
	@param syntax 言語の字句解析の設定
	@param spans 切り出したコメントの範囲（無ければ切り出す）
	@return 行番号（先頭は１），本文と英字の候補を文脈で判断とする理由（無ければ空）の並び
	"""
	# 行の開始位置と記号の準備
	starts: list[int] = [0, *(match.end() for match in NEWLINE.finditer(text))]
	bodies: list[tuple[int, str, str]] = []
	marks: Syntax = all_marks(syntax)
	for start, end, marker in comment_spans(text, syntax) if spans is None else spans:
		line: int = bisect_right(starts, start)
		raw: str = text[start:end]
		is_attached: bool = False
		if marker in marks.line:
			body: str = raw[len(marker):]
			is_attached = marker == "#" and line == 1 and body.startswith("!") or body[:1] not in ("", " ", "\t", "/", "!", "<")
			parts: list[str] = [body if is_attached else body.lstrip("/!<")]
		else:
			closing: str = next((pair[1] for pair in marks.block if pair[0] == marker), marker)
			parts = raw[len(marker):len(raw) - len(closing) if raw.endswith(closing) else len(raw)].split("\n")
			parts[0] = parts[0].lstrip("*!")
		for offset, part in enumerate(parts):
			starred: str = DOC_STAR.sub("", part)
			if cleaned := SECTION_RULE.sub(" ", starred).strip():
				# Markdown のインデントしたコードの区画（記号の後の空白の他に４つ以上の空白）は，行コメントと `*` の行だけで読む
				is_indented: bool = (marker in marks.line or starred != part) and starred.startswith(" " * 5)
				note: str = ""
				# ディレクティブの形は，日本語の理由を後に書く行 (`# type: ignore[…] 理由`) も英字の部分で見る
				if (
					(head := ASCII_HEAD.match(cleaned).group().rstrip()) and
					(is_attached or bool(DIRECTIVE_BODY.fullmatch(head)) and not offset and len(parts) == 1)
				):
					note = "keep if a directive"
				elif ANNOTATION.match(cleaned):
					note = "keep if an annotation"
				elif is_indented:
					note = "keep if a code example"
				bodies.append((line + offset, cleaned, note))
	# 本文の行の返戻
	return bodies

def blank(match: re.Match[str]) -> str:
	"""
	一致した範囲の空白への置換関数
	@param match 一致
	@return 同じ長さの空白
	"""
	# 空白の返戻
	return " " * len(match.group())

def complexity_spans(text: str) -> list[tuple[int, int]]:
	"""
	O 記法（`O(` から対の閉括弧迄）の範囲の取得関数
	@param text コメントの本文の行
	@return 開始・終了の位置の並び（閉じない物は含めない）
	"""
	# 対の閉括弧の探索
	spans: list[tuple[int, int]] = []
	for match in COMPLEXITY.finditer(text):
		depth: int = 0
		for index in range(match.start() + 1, len(text)):
			depth += {"(": 1, ")": -1}.get(text[index], 0)
			if not depth:
				spans.append((match.start(), index + 1))
				break
	# 範囲の返戻
	return spans

def complexity_text(text: str) -> str:
	"""
	O 記法の中の本文の取得関数
	@param text コメントの本文の行
	@return O 記法の括弧の中を空白で繋いだ本文
	"""
	# 括弧の中の返戻
	return " ".join(text[start + 2:end - 1] for start, end in complexity_spans(text))

def doc_mask(body: str, notation: Notation) -> tuple[str, list[tuple[int, int, str]]]:
	"""
	ドキュメントの記法・計算量の記法・コードスパンの伏字化関数
	規約のドキュメントコメントの表の記法（タグ・XML の要素・行頭の記法）と O 記法を空白へ置き換え，以後の判定から外す
	表のタグに続く英字の欄（名前・型）は記法として外し，例が欄を置かずに説明を続けるタグ (`@return`) に続く語と，表に無いタグ・XML のタグ，其れに続く欄，表に無い XML の要素の中，行頭で名前を挙げる記法の名前は，ドキュメントの記法の場合が在る範囲として返す
	@param body コメントの本文の行
	@param notation 読んだ規則
	@return 同じ長さの伏字化した本文と，ドキュメントの記法の場合が在る範囲・其の理由の並び
	"""
	# コードスパンと XML の記法の伏字化
	masked: str = CODE_SPAN.sub(blank, body)
	fields: list[tuple[int, int, str]] = []
	spans: list[tuple[int, int]] = []
	for match in XML_TAG.finditer(masked):
		if match.group(1) in notation.xml_tags:
			spans.append(match.span())
		else:
			fields.append((*match.span(), "keep if documentation markup"))
	fields += [
		(*match.span(2), "when inside a documentation element (keep in a code element)") for match in
		XML_ELEMENT.finditer(masked) if match.group(1) not in notation.xml_tags and not JAPANESE.search(match.group(2))
	]
	for match in TAG.finditer(masked):
		is_known: bool = match.group() in notation.doc_tags
		following: re.Match[str]|None = FIELD.match(masked, match.end())
		if is_known:
			spans.append(match.span())
		else:
			fields.append((*match.span(), "keep if documentation markup"))
		if following and is_known and match.group() not in notation.bare_tags:
			spans.append(following.span())
		elif following:
			fields.append((*following.span(), "keep if a documentation field"))
	head: str = masked.lstrip()
	indent: int = len(masked) - len(head)
	for tag in notation.doc_tags:
		if head.startswith(tag):
			named: re.Match[str]|None = re.match(r"\s+[^\s:]+", head[len(tag):]) if tag in notation.named_doc_tags else None
			spans.append((indent, indent + len(tag) + (named.end() if named else 0)))
			break
	else:
		if listed := LIST_NAME.match(head):
			fields.append((indent + listed.start(1), indent + listed.end(1), "keep if a documentation name"))
	spans += complexity_spans(masked)
	for start, end in spans:
		masked = masked[:start] + " " * (end - start) + masked[end:]
	# 伏字化した本文と記法の場合が在る範囲の返戻
	return masked, fields

def is_name_like(part: str, identifiers: set[str], notation: Notation) -> bool:
	"""
	言語・ライブラリーの名前に為り得る語かの判定関数
	規約が名前として書く語，大文字で始まる英字だけの語と，同じファイルの識別子でない語に `++`，`#` とバージョンの数字が続く語 (`libc++`, `C++26`) を名前の形とする
	@param part 語（スラッシュで区切った１つ）
	@param identifiers 同じファイルのコードの識別子
	@param notation 読んだ規則
	@return 名前の形なら `True`
	"""
	# 名前の接尾辞の除去
	stem: str = NAME_SUFFIX_TAIL.sub("", part)
	# 名前の形かの返戻
	return (
		part in notation.names or bool(CAPITAL_WORD.fullmatch(part)) or
		bool(NAME_SUFFIX.fullmatch(part)) and (stem in notation.names or stem not in identifiers)
	)

def ascii_candidates(
	masked: str,
	identifiers: set[str],
	notation: Notation,
	note: str,
	symbols: set[str],
	fields: list[tuple[int, int, str]],
	should_read_japanese: bool
) -> list[tuple[str, str, str, str]]:
	"""
	英字・記号の並びの候補の判定関数
	日本語の行の中で形がコードの物（識別子の形・演算子・パス・URL）と，日本語の文の中で同じファイルのコードに現れる先頭が小文字の語を，コードスパンで囲む確定の候補とする
	固有名詞に為り得る先頭が大文字の語・略語・単独の字・記号・日本語の文の中の英語の句・其の他の英単語，ドキュメントの記法の場合が在る範囲の語は文脈で判断の候補とする
	日本語の文でない行の中の語は，コードの形の語と，同じファイルのコードの名前の内で規約がコードスパンで書く語（英文の語と同じ綴りの `of`, `is` 等）でない物だけを文脈で判断の候補とする
	コメントの規則の例の数値・バージョン，同じファイルのコードに無く規約が名前として書く語・説明文に裸で書く記号，計算量の入力規模の記号（計算量の記法），英文の中の其の他の語は外す
	@param masked 伏字化した本文
	@param identifiers 同じファイルのコードの識別子
	@param notation 読んだ規則
	@param note 行の英字の候補を文脈で判断とする理由（ディレクティブ・アノテーション・コードの例の形の行），無ければ空
	@param symbols 同じ行の O 記法の中の記号（入力規模の名前）
	@param fields ドキュメントの記法の場合が在る範囲と其の理由
	@param should_read_japanese 日本語の規則を当てる場合は `True`
	@return 節・候補・規約の表記・判断の理由の並び
	"""
	# 候補の並びと節番号の準備
	found: list[tuple[str, str, str, str]] = []
	comment: str = notation.number["comment"]
	terms: str = notation.number.get("terms", "")
	# 日本語が半角の引用符の中だけに在る行（コードの例の文字列）は日本語の文でない
	is_japanese: bool = should_read_japanese and bool(JAPANESE.search(ASCII_QUOTED.sub(blank, masked)))
	reason: str = note
	english: list[tuple[int, int]] = (
		[match.span() for match in ENGLISH_PHRASE.finditer(masked)] if is_japanese else [(0, len(masked))]
	)
	quoted: list[tuple[int, int]] = [match.span() for match in ASCII_QUOTED.finditer(masked)] if is_japanese else []
	for match in ASCII_TOKEN.finditer(masked):
		token: str = match.group().rstrip(",.;:?").strip("\"'") if match.group() not in ("!", "?") else match.group()
		while len(token) > 2 and token[0] in "([{" and token[-1] in ")]}" and not token.endswith("()"):
			token = token[1:-1]
		# 対に為らない括弧（文の括弧）を除く
		while token and token[0] in "([{" and token.count(token[0]) > token.count(")]}"["([{".index(token[0])]):
			token = token[1:]
		while token and token[-1] in ")]}" and token.count(token[-1]) > token.count("([{"[")]}".index(token[-1])]):
			token = token[:-1]
		is_named: bool = token in notation.names or "/" in token and all(part in notation.names for part in token.split("/"))
		if (
			not token or NUMBER_TOKEN.fullmatch(token) or token in notation.marks or token in symbols or
			is_named and token not in identifiers
		):
			# 数値・バージョンと，同じファイルのコードに無く規約が名前として書く語（`C/C++` の様にスラッシュで繋いだ物を含む）・説明文に裸で書く記号，計算量の入力規模の記号
			continue
		is_shaped: bool = (
			"://" in token or bool(PATH.search(token)) or "_" in token or bool(OPERATOR.search(token)) or bool(CODE_SHAPE.search(token))
		)
		if not is_japanese and not is_shaped and (token not in identifiers or token in notation.code_words):
			# 日本語の文でない行の中の其の他の語
			continue
		field: str = next((why for start, end, why in fields if start <= match.start() < end), "")
		mark: str = masked[match.end():match.end() + 1]
		category: str = unicodedata.category(mark) if mark else ""
		if field or is_named or category.startswith("M"):
			# ドキュメントの記法の場合が在る語，規約が名前として書く語で同じファイルのコードに在る物，合成文字の一部の英字
			found.append(
				(
					comment,
					token,
					"wrap in backticks",
					reason or field or (
						"name in the code of this file (keep if a language or product name)" if
						is_named else
						"when part of a combining sequence (keep if part of a word)"
					)
				)
			)
			continue
		if not mark.isascii() and (category[:1] in ("L", "N") or "PRIME" in unicodedata.name(mark, "")):
			# 空白を挟まずに非 ASCII の字・数字・プライム（日本語・上付の数字・`′`）が続く物は，囲む範囲が其の字に及ぶ場合や数式の場合が在る
			found.append(
				(
					comment,
					token,
					"wrap in backticks",
					reason or "when it forms one term with the following character (wrap both; keep formulas)"
				)
			)
			continue
		if any(start <= match.start() < end for start, end in quoted):
			# 引用符の中の語は，引用した文・文字列の値の場合が在る
			found.append((comment, token, "wrap in backticks", reason or "when inside quotation marks (keep quotations and string values)"))
			continue
		if is_shaped:
			# 形がコードの物（日本語の無い行はコードだけの行・コードの例，記号だけの物は数式・区切，同じファイルの識別子でない語に `++`，`#` が続く物は名前，逆引用符３つはコードフェンス，閉じない XML のタグの属性はドキュメントの記法の断片に為り得る）
			shape: str = ""
			if not is_japanese:
				shape = "when in prose (keep code lines and examples)"
			elif not LETTER.search(token) and not NUMBER_RUN.search(token):
				shape = "when a code symbol (keep mathematical symbols and separators)"
			elif all(is_name_like(part, identifiers, notation) for part in token.split("/")):
				shape = "when code (keep language and library names)"
			elif "```" in token:
				shape = "when code (keep code fence marks)"
			elif XML_FRAGMENT.fullmatch(token):
				shape = "keep if a fragment of documentation markup"
			found.append((comment, token, "wrap in backticks", reason or shape))
			continue
		if not is_japanese:
			# 日本語の文でない行の中のコードの名前（コードを指すか否かは文脈で決まる）
			found.append((comment, token, "wrap in backticks", reason or "when it names code"))
			continue
		if any(start <= match.start() < end for start, end in english):
			# 日本語の文の中の英語の句（日本語の記述の英単語の混入で，引用した英文・資料の名前は其の儘）
			found.append(
				(comment, token, "wrap in backticks", reason or "when code inside an English phrase") if
				token in identifiers or token in notation.code_words else
				(
					terms or comment,
					token,
					f"Japanese term (wrap in backticks under {comment} if code)",
					reason or "English phrase (keep quotations and titles)"
				)
			)
		elif token in identifiers and token[0].islower():
			# 日本語の文の中で同じファイルのコードに現れる先頭が小文字の語
			found.append((comment, token, "wrap in backticks", reason))
		elif not LETTER.search(token):
			found.append((comment, token, "wrap in backticks", reason or "when a code symbol"))
		elif not terms:
			found.append((comment, token, "wrap in backticks", reason or "when code"))
		elif token.lower() in notation.english:
			found.append((terms, token, notation.english[token.lower()], reason or f"wrap in backticks under {comment} if a code name"))
		elif token in identifiers:
			found.append((comment, token, "wrap in backticks", reason or "name in the code of this file (keep proper nouns)"))
		elif token in notation.code_words:
			found.append((comment, token, "wrap in backticks", reason or "word the standards write as a code span (when code)"))
		elif MIXED_CASE.search(token):
			found.append((comment, token, "wrap in backticks", reason or "keep if a product or document name"))
		else:
			found.append(
				(terms, token, f"Japanese term (wrap in backticks under {comment} if code)", reason or "keep proper nouns and abbreviations")
			)
	# 候補の返戻
	return found

def longest_rule(plain: str, start: int, notation: Notation) -> tuple[re.Match[str], Rule]|None:
	"""
	位置で当たる最も長い規則の取得関数
	@param plain 伏字化した本文
	@param start 位置
	@param notation 読んだ規則
	@return 一致と規則（当たらなければ `None`）
	"""
	# 位置で当たる規則の比較
	best: tuple[re.Match[str], Rule]|None = None
	for compiled, rule in notation.by_first[plain[start]]:
		if (match := compiled.match(plain, start)) and (best is None or match.end() > best[0].end()):
			best = match, rule
	# 最も長い一致の返戻
	return best

def compound_candidates(plain: str, taken: list[tuple[int, int]], notation: Notation) -> list[tuple[str, str, str, str]]:
	"""
	送仮名を含む複合語の形の候補の判定関数
	規約の例の語に限らず，漢字の間の送仮名（「呼び出す」），漢字２字以上の後の語末の送仮名（「見出」）の形を，文脈で判断の候補とする
	後に続く字・規約の本文の書方で候補を絞らない（「同じ行」「無い場合」「見出し，」も候補とする）
	@param plain 伏字化した本文
	@param taken 規則に当たった範囲と漢字表記の例外の語の範囲
	@param notation 読んだ規則
	@return 節・候補・規約の表記・判断の理由の並び
	"""
	# 複合語の形の走査
	found: list[tuple[str, str, str, str]] = []
	covered: list[tuple[int, int]] = list(taken)
	section: str = notation.number["okurigana"]
	for pattern in COMPOUND_INNER, COMPOUND_TAIL:
		for match in pattern.finditer(plain):
			if any(begin < match.end() and match.start() < end for begin, end in covered):
				# 規則に当たった範囲（其の規則の候補が在る）と，漢字表記の例外の動詞の活用（「〜しない」）
				continue
			# 名詞の語末と見做す続きの無い形（「確定した」の「確定し」）は，動詞の活用の場合が多い事を理由に書く（候補からは外さない）
			reason: str = (
				"omit okurigana in a compound noun (keep verbs and words that would read differently)" if
				NOUN_FOLLOWING.match(plain, match.end()) else
				"followed by hiragana (keep inflected verbs; omit okurigana in a compound noun)"
			)
			found.append((section, match.group(), "form without okurigana", reason))
			covered.append(match.span())
	# 候補の返戻
	return found

def kana_candidates(plain: str, taken: list[tuple[int, int]], notation: Notation) -> list[tuple[str, str, str, str]]:
	"""
	規約の本文が漢字で書く形の平仮名の並びの候補の判定関数
	規約の本文に無い平仮名の並びで，助詞１字の後の３字迄を漢字１字に代えると規約の本文の形（「と為る」）に為る物を，文脈で判断の候補とする
	@param plain 伏字化した本文
	@param taken 規則に当たった範囲と漢字表記の例外の語の範囲
	@param notation 読んだ規則
	@return 節・候補・規約の表記・判断の理由の並び
	"""
	# 平仮名の並びの走査
	found: list[tuple[str, str, str, str]] = []
	for match in KANA_RUN.finditer(plain):
		run: str = match.group()
		if (
			run in notation.kana_runs or any(begin < match.end() and match.start() < end for begin, end in taken) or
			run[0] in OKURIGANA_HEAD and match.start() and KANJI_CHAR.match(plain, match.start() - 1)
		):
			# 規約自身が平仮名で書く並び，規則に当たった範囲と，先頭の字が漢字に続く送仮名に為り得る物（「繋がりの」の「が」）
			continue
		if any((run[0], run[length + 1:]) in notation.kanji_frames for length in range(1, min(FRAME_READING, len(run) - 2) + 1)):
			found.append(
				(
					notation.number["kanji"],
					run,
					"kanji form",
					"use kanji if the word can be written in kanji (the standards write one kanji here after the particle)"
				)
			)
	# 候補の返戻
	return found

@functools.lru_cache(maxsize=None)
def inner_comment(syntax: Syntax) -> re.Pattern[str]:
	"""
	コメントの本文の中の，空白に挟まれた行コメントの記号の正規表現の取得関数
	@param syntax 言語の字句解析の設定
	@return 行コメントの記号の正規表現
	"""
	# 記号の選択肢の返戻
	return re.compile(f"(?<!\\S)(?:{'|'.join(re.escape(mark) for mark in syntax.line)})(?=\\s)")

@functools.lru_cache(maxsize=None)
def is_own_usage(text: str, prose: str) -> bool:
	"""
	規約自身が同じ形で書く表記かの判定関数
	@param text 前の字を含む表記
	@param prose 規約の説明の本文
	@return 規約の本文に在れば `True`
	"""
	# 本文に在るかの返戻
	return text.strip() != "" and text in prose

def japanese_candidates(masked: str, notation: Notation) -> list[tuple[str, str, str, str]]:
	"""
	日本語の表記の候補の判定関数
	規則の先頭に為り得る字の位置だけで其の字の規則を試し，最も長く当たる規則を採る
	規約の表の語・例の形に当たる物を全て候補とし，前後の字から別の語・別の用法に為り得る物は文脈で判断とする
	@param masked 伏字化した本文
	@param notation 読んだ規則
	@return 節・候補・規約の表記・判断の理由の並び
	"""
	# 候補から外す語と範囲の収集
	plain: str = PRINTABLE.sub(" ", masked)
	for word in notation.masked:
		if word in plain:
			plain = plain.replace(word, " " * len(word))
	exempt: list[tuple[int, int]] = [match.span() for match in notation.exempt.finditer(plain)] if notation.exempt else []
	taken: list[tuple[int, int]] = []
	quotes: list[tuple[int, int]] = [match.span() for match in QUOTED.finditer(plain)] if "「" in plain else []
	found: list[tuple[str, str, str, str]] = []
	index: int = 0
	while notation.starts and (start_match := notation.starts.search(plain, index)) is not None:
		start: int = start_match.start()
		index = start + 1
		hit: tuple[re.Match[str], Rule]|None = longest_rule(plain, start, notation)
		if hit is None or any(begin <= start < end for begin, end in exempt):
			# 規則に当たらない位置と，漢字表記の例外の語と其の活用した形（「しない」「でなければ」「出来ない」）
			continue
		match, rule = hit
		index = match.end()
		taken.append(match.span())
		judged: str = rule.judged
		if judged == USAGE_OR_EXCEPTION and is_own_usage(plain[max(0, start - 2):match.end()], notation.prose):
			# 使分・例外の語を，規約自身が同じ前の字に続けて平仮名で書く形（「ではない」）
			continue
		if (
			rule.context and plain[max(0, start - len(rule.context)):start] == rule.context or
			rule.certain and (certain := re.compile(rule.certain).match(plain, start)) and certain.end() == match.end()
		):
			# 確定と為る直前の字と，規約の例の形（「第」の後，例の助数詞の前）
			judged = ""
		before: str = plain[start - 1:start]
		following: str = plain[match.end():match.end() + 2]
		if (
			rule.follow == "word" and not judged and (before in HIRAGANA_SET or len(match.group()) < 3 and following[:1] in HIRAGANA_SET)
		):
			# 平仮名に挟まれた語は別の語の一部（「であれば」「かつて」「などの」）の場合が在る
			judged = "may form another word with adjacent hiragana"
		is_example: bool = (
			any(plain[max(0, start - len(head)):start] == head and plain.startswith(tail, match.end()) for head, tail in rule.examples)
		)
		if is_example:
			# 規約の用いない表記の例其の物の形
			judged = ""
		if (
			rule.follow == "numeral" and not judged and not is_example and
			(before == "第" and KANJI_CHAR.match(following) or following[:1] in HIRAGANA_SET and KANJI_CHAR.match(following[1:]))
		):
			# 漢字が続く漢数字は語を成す場合（「第三者」「三つ組」）が在る（規約の用いない表記の例（「第二引数」）其の物の形を除く）
			judged = "may form a word with adjacent characters"
		if rule.section == notation.number.get("okurigana"):
			if any(plain[start - len(word) + 1:start + 1] == word for word in notation.verb_words if word):
				# 漢字表記の表の動詞の名詞形（「気付き」）は省くと別の語に読める
				judged = "may read as another word without okurigana"
			elif rule.is_suffix and not masked[:start].rstrip():
				# 前に語の無い「無し」「付き」は複合名詞でない
				judged = "when it forms a compound noun with the preceding word"
			elif (
				not plain[:start].rstrip().endswith(("を", "が")) and NOUN_FOLLOWER.match(plain[match.end():].rstrip()) and
				not VERB_COMPOUND.match(plain, match.end())
			):
				# 名詞の用法（助詞・漢字・行末が続き，目的語・主語を取らない）
				judged = ""
		if any(begin < start < end for begin, end in quotes):
			judged = judged or "quotation in corner brackets"
		found.append((rule.section, match.group(), rule.written, judged))
	if "okurigana" in notation.number:
		found += compound_candidates(plain, taken + exempt, notation)
	if "kanji" in notation.number:
		found += kana_candidates(plain, taken + exempt, notation)
	if notation.long_vowel:
		# 規約が長音符号を付けずに書く片仮名語（「データ」）を除く
		for word in notation.long_vowel.findall(plain):
			if len(word) < 2 or word in notation.long_forms:
				continue
			if not any(word[offset:] in notation.katakana for offset in range(len(word) - 1)):
				found.append((notation.number["terms"], word, f"{word}ー", "when the source word ends in -er, -or, -ar or -y"))
	# 候補の返戻
	return found

def definition_lines(text: str, spans: list[tuple[int, int, str]]) -> set[int]:
	"""
	定義を置く位置の行の取得関数
	コメント・文字列を除いたコードで，何れの波括弧の中にも無い行と，波括弧に属する宣言の全体が丸括弧・`=` を含まない（関数の本体・値の初期化でない型の本体の）波括弧の中だけに在る行とする
	関数の本体の中の行（文）は含めない
	@param text 原文
	@param spans コメントの範囲
	@return 行番号（先頭は１）
	"""
	# コメントと文字列の空白化
	pieces: list[str] = []
	cursor: int = 0
	for start, end, _ in spans:
		pieces.append(text[cursor:start])
		pieces.append(NON_NEWLINE.sub(" ", text[start:end]))
		cursor = end
	pieces.append(text[cursor:])
	code: str = CODE_STRING.sub(lambda match: NON_NEWLINE.sub(" ", match.group()), "".join(pieces))
	# 開いた波括弧毎の，其の中が定義の位置か
	stack: list[bool] = []
	lines: set[int] = set()
	# 波括弧の外で名前１語の後の丸括弧は宣言のグループとし，シグネチャの仮引数（波括弧の中のインタフェースのメソッドを含む）とは区別する
	rounds: list[bool] = []
	is_definition_place: bool = True
	for number, row in enumerate(code.split("\n"), 1):
		if all(stack) and all(rounds):
			lines.add(number)
		words: int = 0
		for token in re.finditer(r"[A-Za-z_]\w*|[(){}=]", row):
			if (char := token.group()) == "(":
				is_grouped: bool = words == 1 and is_definition_place and not stack and all(rounds)
				rounds.append(is_grouped)
				is_definition_place = is_definition_place and is_grouped
			elif char == ")":
				if rounds:
					rounds.pop()
			elif char == "=":
				is_definition_place = False
			elif char == "{":
				stack.append(is_definition_place)
				is_definition_place = True
			elif char == "}" and stack:
				stack.pop()
			else:
				words += 1
		if all(rounds):
			is_definition_place = True
	# 行番号の返戻
	return lines

def declared_leads(
	text: str,
	spans: list[tuple[int, int, str]],
	lines: list[tuple[int, str, str]],
	marks: tuple[str, ...]
) -> set[int]:
	"""
	宣言名で始めるドキュメントの先頭の行の取得関数
	記法 (`//`) だけの行が連なるブロックの先頭の行で，ブロックの直後の行が定義の位置 (`definition_lines`) に在り，本文の先頭の名前を含む物とする（ドキュメントの規則の「外側のドキュメントコメントは対象の定義の直前に置く」）
	@param text 原文
	@param spans コメントの範囲
	@param lines コメントの本文の行
	@param marks ドキュメントの記法
	@return 先頭の名前が宣言名の行の行番号
	"""
	# 記法の行と定義の位置の収集
	rows: list[str] = text.split("\n")
	commented: list[bool] = [False, *(row.lstrip().startswith(marks) for row in rows), False]
	definitions: set[int] = definition_lines(text, spans)
	leads: set[int] = set()
	for line, body, _ in lines:
		if not commented[line] or commented[line - 1]:
			continue
		end: int = line
		while commented[end + 1]:
			end += 1
		if (
			(name := IDENTIFIER.match(body)) and end < len(rows) and end + 1 in definitions and
			re.search(rf"(?<!\w){re.escape(name.group())}(?!\w)", rows[end])
		):
			leads.add(line)
	# 先頭の行の返戻
	return leads

def has_japanese(files: list[tuple[str, str]]) -> bool:
	"""
	対象の説明文に日本語が在るかの判定関数
	漢字を用いる他の言語と分ける為に仮名で判定し，本文の表示の文字列も説明文である HTML・CSS は全文を，其の他はコメントを読む
	@param files ファイルのパスと言語名
	@return 在る場合は `True`
	"""
	# 仮名の有無の返戻
	return any(
		KANA.search(Path(path).read_text(encoding="UTF-8", errors="replace")) if
		language in ("HTML", "CSS", "SCSS") else
		language in SYNTAXES and any(KANA.search(body) for _, body in recorded_lines(path, language)) for path, language in files
	)

def file_candidates(path: str, language: str, notation: Notation, should_read_japanese: bool) -> list[Candidate]:
	"""
	１つのファイルのコメントの表記の候補の取得関数
	@param path ファイルのパス
	@param language 言語名
	@param notation 読んだ規則
	@param should_read_japanese 日本語の規則を当てる場合は `True`
	@return 候補の並び
	"""
	syntax: Syntax|None = SYNTAXES.get(language)
	if syntax is None:
		# コメントの無い言語の空の返戻
		return []
	# コメントの本文の切出
	text: str = Path(path).read_text(encoding="UTF-8", errors="replace")
	spans: list[tuple[int, int, str]] = comment_spans(text, syntax)
	lines: list[tuple[int, str, str]] = comment_lines(text, syntax, spans)
	identifiers: set[str] = set()
	if lines:
		# コメントと文字列を除いたコードの語
		pieces: list[str] = []
		cursor: int = 0
		for start, end, _ in spans:
			pieces.append(text[cursor:start])
			cursor = end
		pieces.append(text[cursor:])
		identifiers = set(IDENTIFIER.findall(STRING_LITERAL.sub(" ", "".join(pieces))))
	found: list[Candidate] = []
	leads: set[int] = declared_leads(text, spans, lines, notation.lead_name[language]) if language in notation.lead_name else set()
	for line, body, note in lines:
		if line in leads:
			# 宣言名で始めるドキュメントの先頭の宣言名（ドキュメントの表の本文の形式）は記法の一部
			body = IDENTIFIER.sub(blank, body, count=1)
		masked, fields = doc_mask(body, notation)
		if (
			all_marks(syntax).line and (inner := inner_comment(all_marks(syntax)).search(masked)) and
			not JAPANESE.search(masked[:inner.start()]) and PRINTABLE.search(masked[:inner.start()])
		):
			# 行の中のコメントの記号の前が英字・記号だけの行 (`a(); // 説明`) はコードの例の形
			note = note or "keep if a code example"
		# O 記法の中の名前は，同じ行で其の入力規模を示す記号（ドキュメントの規則の「基準とする入力規模を示す」）
		symbols: set[str] = set(LETTER_WORD.findall(complexity_text(body))) if COMPLEXITY.search(body) else set()
		results: list[tuple[str, str, str, str]] = (
			ascii_candidates(masked, identifiers, notation, note, symbols, fields, should_read_japanese) if
			"comment" in notation.number and PRINTABLE.search(masked) else
			[]
		)
		if should_read_japanese and notation.starts and JAPANESE.search(masked):
			results += japanese_candidates(masked, notation)
		found.extend(Candidate(section, path, line, text, written, judged) for section, text, written, judged in results)
	# 候補の返戻
	return found

def report(candidates: list[Candidate]) -> list[str]:
	"""
	候補の一覧の書出関数
	確定の候補は同じファイルの同じ候補を１行に纏めて行番号を並べ，文脈で判断の候補は同じ節・語・規約の表記・理由毎に１項目とし，ファイルの番号と行番号の列を示す
	文脈で判断の候補は確定の候補の後に置き，ファイルのパスは其の先頭に番号と共に１度だけ示し，節・規約の表記・理由は見出に１度だけ示す
	@param candidates 候補
	@return 出力の行
	"""
	def key(candidate: Candidate) -> tuple[tuple[int, ...], str, int]:
		"""
		候補の並替の比較キーの取得関数
		@param candidate 候補
		@return 節・ファイル・行
		"""
		# 比較キーの返戻
		return tuple(map(int, candidate.section.split("."))), candidate.path, candidate.line
	# 文脈で判断の候補のファイル毎の番号（パスは一覧の中で１度だけ示す）
	numbers: dict[str, int] = {}
	# 同じ候補の集約
	grouped: dict[tuple[str, str, str, str], dict[str, dict[tuple[str, int], None]]] = {}
	for candidate in sorted(candidates, key=key):
		group: tuple[str, str, str, str] = (
			candidate.section,
			candidate.written,
			candidate.judged,
			"" if candidate.judged else candidate.path
		)
		grouped.setdefault(group, {}).setdefault(candidate.text, {})[candidate.path, candidate.line] = None
		if candidate.judged:
			numbers.setdefault(candidate.path, len(numbers) + 1)
	output: list[str] = []
	# 確定の候補の後に，ファイルの番号とパス（ファイルが１つなら番号を省き，パスだけ）と文脈で判断の候補を示す
	judged_lines: list[str] = [path if len(numbers) == 1 else f"#{number} {path}" for path, number in numbers.items()]
	for (section, written, judged, path), words in grouped.items():
		if judged:
			judged_lines.append(f"[{section}] → {written} (judge in context: {judged})")
		for text, places in words.items():
			files: dict[str, list[int]] = {}
			for file, line in places:
				files.setdefault(file, []).append(line)
			if judged:
				listed: str = (
					" ".join(f"{'' if len(numbers) == 1 else f'#{numbers[file]}:'}{','.join(map(str, lines))}" for file, lines in files.items())
				)
				judged_lines.append(f"\t{text}: {listed}")
			else:
				output.append(f"[{section}] {path}:{','.join(map(str, files[path]))} {text} → {written}")
	output.extend(judged_lines)
	fixed: int = sum(not candidate.judged for candidate in candidates)
	output.append(
		f"Notation candidates: {len(candidates)} (definite: {fixed}, judge in context: {len(candidates) - fixed}). " +
		"Candidates are only hints: check every comment against the standards. For the ones to judge in context, fix them or report why they stay."
	)
	# 出力の行の返戻
	return output

def recorded_lines(path: str, language: str) -> list[tuple[int, str]]:
	"""
	記録・照合するコメントの本文の行の取得関数
	@param path ファイルのパス
	@param language 言語名
	@return 行番号（先頭は１）と本文の並び
	"""
	# 行番号と本文の返戻
	return [
		(line, body) for line, body, _ in comment_lines(Path(path).read_text(encoding="UTF-8", errors="replace"), SYNTAXES[language])
	]

def save_snapshot(path: Path, files: list[tuple[str, str]], should_renew: bool) -> bool:
	"""
	直す前のコメントの本文の記録関数
	記録が無いか，前の作業を `--check` の `OK` で閉じたか，新しい作業と指定した時だけ書き，作業の途中の再実行では書き換えない
	@param path 記録のパス
	@param files ファイルのパスと言語名
	@param should_renew 新しい作業として記録し直す場合は `True`
	@return 書いた場合は `True`
	"""
	if not should_renew and path.is_file() and not json.loads(path.read_text(encoding="UTF-8")).get("closed"):
		# 作業の途中の記録を保つ事の返戻
		return False
	# コメントの本文の収集
	recorded: dict[str, list[tuple[int, str]]] = {}
	for file, language in files:
		if language in SYNTAXES:
			recorded[str(Path(file).resolve())] = recorded_lines(file, language)
	path.write_text(
		json.dumps({"closed": False, "time": time.strftime("%Y-%m-%d %H:%M"), "files": recorded}, ensure_ascii=False),
		encoding="UTF-8"
	)
	# 書いた事の返戻
	return True

def close_snapshot(path: Path) -> None:
	"""
	作業の終了の記録関数
	次の作業の初回の実行で新しい記録を書く為，記録に閉じた印を付ける
	@param path 記録のパス
	"""
	# 閉じた印の記録
	if path.is_file():
		data: dict[str, object] = json.loads(path.read_text(encoding="UTF-8"))
		data["closed"] = True
		path.write_text(json.dumps(data, ensure_ascii=False), encoding="UTF-8")
	# 終了
	return

def unifiers(notation: Notation) -> list[tuple[re.Pattern[str], dict[str, str]]]:
	"""
	照合の正規化の段毎の置換の表の作成関数
	候補の直しの前後が同じ形に揃う様に，検出と同じ規約の組から作る
	@param notation 読んだ規則
	@return 段毎の語の選択肢と置換の表（送仮名を省く段，別語の用いない表記を守る段，別語を規約の表記へ揃える段，規約の表記を用いない表記へ揃える段，ら抜の段，使分・例外の語も併せて用いない表記へ揃える段）
	"""
	def stage(pairs: list[tuple[str, str, str]]) -> tuple[re.Pattern[str], dict[str, str]]:
		"""
		１つの段の置換の表の作成関数
		同じ語の２つ目以降の置換先は，最初の置換先へ揃える（「何れ」「どれ」→「いずれ」）
		@param pairs 置き換える語，置換先と語の後に置く先読の正規表現の組
		@return 語の選択肢と置換の表
		"""
		# 語毎の置換先の決定
		table: dict[str, str] = {}
		lookaheads: dict[str, str] = {}
		for source, target, lookahead in pairs:
			# 数を数える表現の例の数詞（「１箇月」の「１」）は語に含めない
			digits: int = len(re.match(r"[0-9０-９]*", source).group())
			source, target = source[digits:], target[digits:] if target[:digits] == source[:digits] else target
			if source and target and source != target and source not in table:
				table[source] = table.get(target, target)
				lookaheads[source] = lookahead
		alternatives: str = "|".join(re.escape(word) + lookaheads[word] for word in sorted(table, key=len, reverse=True))
		# 段の返戻
		return re.compile(alternatives or "(?!)"), table
	# 送仮名を省かない表記は省いた表記へ揃え，活用する語の語幹は平仮名の活用語尾が続く時だけ戻す
	following: str = f"(?=[{HIRAGANA}])"
	# 別語の用いない表記は，字を私用領域へ移して表の語（「無い」と「ない」）に当たらない様にする
	def guarded(word: str) -> str:
		"""
		語の字の私用領域への移動関数
		@param word 語
		@return 字を移した語
		"""
		# 移した語の返戻
		return "".join(chr(PRIVATE_PLANE + ord(char)) for char in word)
	table: list[tuple[str, str, str]] = (
		[(written, avoided, "") for written, avoided in notation.canonical] +
		[(written, form, following) for written, form in notation.stems]
	)
	usage: list[tuple[str, str, str]] = (
		[(written, avoided, "") for written, avoided in notation.usage] +
		[(written, form, following) for written, form in notation.usage_stems]
	)
	# 段の並びの返戻
	return [
		stage([(avoided, written, "") for written, avoided in notation.omitted]),
		stage([(avoided, guarded(avoided), lookahead) for avoided, _, lookahead in notation.distinct]),
		stage(notation.distinct),
		stage(table),
		stage([(avoided, written, "") for avoided, written in notation.dropped]),
		stage(usage + table)
	]

def kanji_number(match: re.Match[str]) -> str:
	"""
	漢数字の並びの算用数字への変換関数
	位取の字（十・百・千）を含めば位取で，含まなければ１字毎に読む
	@param match 漢数字の並びの一致
	@return 算用数字
	"""
	digits: str = match.group()
	if not any(unit in digits for unit in "十百千"):
		# １字毎の数字の返戻
		return digits.translate(DIGIT_WIDTH)
	# 位取の計算
	total: int = 0
	current: int = 0
	for char in digits:
		if char in "十百千":
			total += (current or 1) * 10 ** ("十百千".index(char) + 1)
			current = 0
		else:
			current = NUMERALS.index(char)
	# 位取の数の返戻
	return str(total + current)

def unified(text: str, stage: tuple[re.Pattern[str], dict[str, str]]) -> str:
	"""
	照合の正規化の１つの段の置換関数
	置換の結果が別の組に当たる物（「ローカル」→「局所」→「局ところ」）も揃う様に，変化が無く為る迄（高々 `UNIFY_ROUNDS` 回）繰り返す
	@param text 本文
	@param stage 段の語の選択肢と置換の表
	@return 置き換えた本文
	"""
	# 変化が無く為る迄の置換
	pattern, table = stage
	for _ in range(UNIFY_ROUNDS):
		replaced: str = pattern.sub(lambda match: table[match.group()], text)
		if replaced == text:
			break
		text = replaced
	# 置き換えた本文の返戻
	return text

def finished(text: str, notation: Notation, should_unify_dropped: bool) -> str:
	"""
	照合の正規化の最後の段（ら抜・語末の長音符号・数字）の置換関数
	@param text 表の語を揃えた本文
	@param notation 読んだ規則
	@param should_unify_dropped ら抜を揃えるか
	@return ら抜を揃え（指定した時），語末の長音符号を除き，数字を半角の算用数字へ揃えた本文
	"""
	# ら抜と語末の長音符号の置換
	result: str = WORD_END_LONG_VOWEL.sub("", unified(text, notation.unifiers[4]) if should_unify_dropped else text)
	# 数字の半角の算用数字化の返戻
	return KANJI_NUMBER.sub(kanji_number, result).translate(DIGIT_WIDTH)

def is_word_char(char: str) -> bool:
	"""
	空白で語を分ける文字かの判定関数（規約 12.5，12.6）
	全角の文字は隣の空白が語を分けない為に除き，空白で語を分けるハングルは含める
	@param char 文字
	@return 空白で語を分ける文字なら `True`
	"""
	# 語を分ける文字かの返戻
	return char.isalnum() and (unicodedata.east_asian_width(char) not in "WF" or unicodedata.name(char, "").startswith("HANGUL"))

def kept_space(match: re.Match[str], quantity_ends: set[int]) -> str:
	"""
	語を分ける空白の取得関数
	語と語の間の空白だけを残し，括弧・区切子の前後，全角の文字の隣，数量と単位の間の空白は表記の違いとして除く
	@param match 空白の並び
	@param quantity_ends 数量の終わりの位置
	@return 語を分けるなら１つの空白，其れ以外は空
	"""
	text: str = match.string
	before: str = text[match.start() - 1:match.start()]
	after: str = text[match.end():match.end() + 1]
	is_between: bool = bool(after) and is_word_char(after) and bool(before) and (is_word_char(before) or before in WORD_END_MARKS)
	# 語を分ける空白の返戻
	return " " if is_between and not (match.start() in quantity_ends and UNIT.match(text, match.end())) else ""

def unspanned(text: str) -> str:
	"""
	コードスパンの記号と，語を分けない空白の除去関数
	コードスパンの中の空白は内容として其の儘残す
	@param text コメントの本文
	@return 除いた本文
	"""
	held: str = CODE_SPAN_TEXT.sub(lambda match: match.group(1).translate(SPAN_SPACES), text).replace("`", "")
	quantity_ends: set[int] = {match.end() for match in QUANTITY.finditer(held)}
	# 除いた本文の返戻
	return SPACES.sub(lambda match: kept_space(match, quantity_ends), held).translate(SPAN_SPACES_BACK)

def normalized(notation: Notation, text: str, confirmed: tuple[str, ...] = ()) -> str:
	"""
	照合の為の表記の正規化関数
	コードスパンの記号・語を分けない空白，規約の表の表記・語末の長音符号・数字を揃える
	送仮名の省略の例の語・ら抜・別語・使分の組は，其の種類を指定した時だけ揃え，用法で意味の変わる直しを照合へ残す
	@param notation 読んだ規則
	@param text コメントの本文
	@param confirmed 併せて揃える組の種類の並び（`CONFIRMATIONS` の `omitted`, `dropped`, `distinct`, `usage`），空なら揃えない
	@return 正規化した本文
	"""
	# 置換の表の準備
	if not notation.unifiers:
		notation.unifiers = unifiers(notation)
	head: str = unspanned(text)
	if "omitted" in confirmed:
		head = unified(head, notation.unifiers[0])
	head = unified(head, notation.unifiers[2 if "distinct" in confirmed else 1])
	# 正規化した本文の返戻
	return finished(unified(head, notation.unifiers[5 if "usage" in confirmed else 3]), notation, "dropped" in confirmed)

def change_kind(left_start: int, left_stop: int, right_start: int, right_stop: int) -> str:
	"""
	変化の範囲の種類の取得関数
	@param left_start 直す前の開始の位置
	@param left_stop 直す前の終了の位置
	@param right_start 直した後の開始の位置
	@param right_stop 直した後の終了の位置
	@return 両側に字が在れば置換，直す前だけなら欠落，直した後だけなら追加
	"""
	if left_stop > left_start and right_stop > right_start:
		# 置換の返戻
		return "replace"
	# 欠落又は追加の返戻
	return "delete" if left_stop > left_start else "insert"

def text_changes(left: str, right: str, width: int = 3) -> list[tuple[str, int, int, int, int]]:
	"""
	２つの本文の字単位の差分の取得関数
	共通の接頭辞・接尾辞を除き，右の `width` 字の並びの出現位置をキューへ控え，左から順に対応付ける
	各位置は１度だけ調べ，キューの古い位置も１度だけ取り出す
	対応の無い置換の範囲は，並びの字の数を１字ずつ減らして其の中を対応付け直し，短い同じ部分も拾う
	２つの本文の長さの和 n に対し O(n)（並びの字の数は３段迄）
	@param left 直す前の本文
	@param right 直した後の本文
	@param width 対応付ける並びの字の数
	@return 種類と直す前後の開始・終了の位置（同じ部分を含む）
	"""
	# 共通の接頭辞・接尾辞の計数
	prefix: int = common_prefix(left, right)
	suffix: int = common_suffix(left[prefix:], right[prefix:])
	left_end: int = len(left) - suffix
	right_end: int = len(right) - suffix
	positions: dict[str, deque[int]] = {}
	# 何方かの残りが並びの字の数に満たなければ，対応付けずに１つの変化とする
	is_short: bool = min(left_end, right_end) - prefix < width
	for index in range(prefix, right_end - width + 1 if not is_short else prefix):
		positions.setdefault(right[index:index + width], deque()).append(index)
	found: list[tuple[str, int, int, int, int]] = []
	if prefix:
		found.append(("equal", 0, prefix, 0, prefix))
	left_cursor: int = prefix
	right_cursor: int = prefix
	while not is_short and left_cursor + width <= left_end and right_cursor + width <= right_end:
		# 近い対応を先に採り，同じ形の繰返で遠い位置へ飛ばない様にする
		near: dict[str, int] = {}
		for target in range(right_cursor, min(right_end - width + 1, right_cursor + (PAIR_WINDOW << 1))):
			near.setdefault(right[target:target + width], target)
		pair: tuple[int, int]|None = None
		for index in range(left_cursor, min(left_end - width + 1, left_cursor + (PAIR_WINDOW << 1))):
			target: int|None = near.get(left[index:index + width])
			if target is not None and (pair is None or index + target < sum(pair)):
				pair = index, target
		if pair is None:
			index = left_cursor
			while index + width <= left_end:
				queue: deque[int]|None = positions.get(left[index:index + width])
				while queue and queue[0] < right_cursor:
					queue.popleft()
				if queue:
					pair = index, queue[0]
					break
				index += 1
		if pair is None:
			break
		index, target = pair
		if index > left_cursor or target > right_cursor:
			found.append((change_kind(left_cursor, index, right_cursor, target), left_cursor, index, right_cursor, target))
		length: int = width
		while index + length < left_end and target + length < right_end and left[index + length] == right[target + length]:
			length += 1
		found.append(("equal", index, index + length, target, target + length))
		left_cursor, right_cursor = index + length, target + length
	if left_cursor < left_end or right_cursor < right_end:
		found.append((change_kind(left_cursor, left_end, right_cursor, right_end), left_cursor, left_end, right_cursor, right_end))
	if suffix:
		found.append(("equal", left_end, len(left), right_end, len(right)))
	output: list[tuple[str, int, int, int, int]] = []
	for tag, left_start, left_stop, right_start, right_stop in found:
		pieces: list[tuple[str, int, int, int, int]] = [
			(piece[0], left_start + piece[1], left_start + piece[2], right_start + piece[3], right_start + piece[4]) for piece in
			text_changes(left[left_start:left_stop], right[right_start:right_stop], width - 1)
		] if tag == "replace" and width > 1 else [(tag, left_start, left_stop, right_start, right_stop)]
		for piece in pieces:
			if output and (output[-1][0] == "equal") == (piece[0] == "equal"):
				# 続く同じ部分・続く変化を１つに纏める
				_, merged_left, _, merged_right, _ = output.pop()
				piece = (
					"equal" if piece[0] == "equal" else change_kind(merged_left, piece[2], merged_right, piece[4]),
					merged_left,
					piece[2],
					merged_right,
					piece[4]
				)
			output.append(piece)
	# 差分の返戻
	return output

@dataclass
class Similarity:
	"""
	本文の類似度の計算（本文毎の字の数と，同じ本文の組の値を控える）
	"""

	counts: dict[str, Counter[str]] = field(default_factory=dict) # 本文毎の字の数
	scores: dict[tuple[str, str], float] = field(default_factory=dict) # 本文の組毎の類似度

	def score(self: Similarity, left: str, right: str, floor: float) -> float:
		"""
		２つの本文の類似度の取得関数
		字単位の照合で同じ部分に対応した字の数から求める
		字の数の和と共通の字の数から求める上限が `floor` 以下なら照合しない
		@param left 本文
		@param right 本文
		@param floor 此れ以下なら正確な値を求めない類似度
		@return 類似度（０〜１，`floor` 以下と決まれば `floor`）
		"""
		# 長さの差に依る照合の省略
		total: int = len(left) + len(right)
		if not total or min(len(left), len(right)) << 1 <= floor * total:
			# 長さの差で下限以下と決まる類似度の返戻
			return floor
		for text in left, right:
			if text not in self.counts:
				self.counts[text] = Counter(text)
		if sum((self.counts[left] & self.counts[right]).values()) << 1 <= floor * total:
			# 共通の字の数で下限以下と決まる類似度の返戻
			return floor
		key: tuple[str, str] = left, right
		if key not in self.scores:
			matched: int = sum(end - start for tag, start, end, _, _ in text_changes(left, right) if tag == "equal")
			self.scores[key] = (matched << 1) / total
		# 類似度の返戻
		return self.scores[key]

def increasing_chain(pairs: list[tuple[int, int]]) -> list[tuple[int, int]]:
	"""
	両方の添字が共に増える最も長い組の並びの取得関数
	直す前の添字の昇順・直した後の添字の降順に並べ，直した後の添字の狭義の最長増加部分列を求める
	組の数 n に対し O(n log n)
	@param pairs 直す前の添字と直した後の添字の組
	@return 両方の添字が共に増える組の並び
	"""
	# 組の整列
	ordered: list[tuple[int, int]] = sorted(set(pairs), key=lambda pair: (pair[0], -pair[1]))
	# 長さ毎の増加部分列の末尾の値・其の組の順番と，各組の前の組の順番
	tail_values: list[int] = []
	tail_orders: list[int] = []
	previous: list[int] = [-1] * len(ordered)
	for order, (_, target) in enumerate(ordered):
		length: int = bisect_left(tail_values, target)
		previous[order] = tail_orders[length - 1] if length else -1
		if length == len(tail_values):
			tail_values.append(target)
			tail_orders.append(order)
		else:
			tail_values[length] = target
			tail_orders[length] = order
	chain: list[tuple[int, int]] = []
	order: int = tail_orders[-1] if tail_orders else -1
	while order > -1:
		chain.append(ordered[order])
		order = previous[order]
	chain.reverse()
	# 組の並びの返戻
	return chain

def changed_blocks(old: list[str], new: list[str]) -> list[tuple[int, int, int, int]]:
	"""
	直す前後の行の並びの差分のブロックの取得関数
	両方に１度だけ現れる同じ行をアンカーとし，順序を保つ最も多くのアンカー（直した後の添字の最長増加部分列）で対応付け，アンカーの間の範囲から前後の同じ行を除いた物をブロックとする
	同じ本文の行が多くても，アンカーは一意の行だけで決める為，重複した行同士を総当りしない
	行の数 n に対し O(n log n)
	@param old 直す前の正規化した行
	@param new 直した後の正規化した行
	@return ブロック毎の直す前の開始・終了，直した後の開始・終了の添字の並び
	"""
	# 一意の行のアンカーの収集
	old_count: Counter[str] = Counter(old)
	new_count: Counter[str] = Counter(new)
	position: dict[str, int] = {line: index for index, line in enumerate(new) if new_count[line] == 1}
	anchors: list[tuple[int, int]] = (
		increasing_chain([(index, position[line]) for index, line in enumerate(old) if old_count[line] == 1 and line in position])
	)
	blocks: list[tuple[int, int, int, int]] = []
	old_cursor: int = 0
	new_cursor: int = 0
	for old_anchor, new_anchor in [*anchors, (len(old), len(new))]:
		old_start, old_end, new_start, new_end = old_cursor, old_anchor, new_cursor, new_anchor
		while old_start < old_end and new_start < new_end and old[old_start] == new[new_start]:
			old_start += 1
			new_start += 1
		while old_start < old_end and new_start < new_end and old[old_end - 1] == new[new_end - 1]:
			old_end -= 1
			new_end -= 1
		if old_start < old_end or new_start < new_end:
			blocks.append((old_start, old_end, new_start, new_end))
		old_cursor, new_cursor = old_anchor + 1, new_anchor + 1
	# ブロックの返戻
	return blocks

def rough_path(old: list[str], new: list[str], scorer: Similarity) -> list[tuple[int, int]]:
	"""
	ブロックの中の直す前後の行の粗い対応の経路の取得関数
	ブロックの両側で其々１行だけに現れる同じ語 (`LINE_WORD`) を持つ似た行の組をアンカーとし，順序を保つ最も多くのアンカー (`increasing_chain`) で其処迄の経路を保つ
	其の間は順に進み，今の行同士が似れば（類似度が半分を超えれば）両方を進め，似なければ `PAIR_WINDOW` 行の中で先に似た行の在る側を其処迄進め，何方にも無ければ残りの行の多い側を１行進める
	ブロックの行の字の数 n に対し O(n log n)（１歩で比べる行の数は `PAIR_WINDOW` の２倍以下）
	@param old 直す前の正規化した行
	@param new 直した後の正規化した行
	@param scorer 類似度の計算
	@return 経路が通る位置（直す前の添字と直した後の添字）の並び（始点と終点を含む）
	"""
	# 語毎の，其の語を含む行の添字
	old_rows: dict[str, list[int]] = {}
	new_rows: dict[str, list[int]] = {}
	for lines, rows in (old, old_rows), (new, new_rows):
		for index, line in enumerate(lines):
			for word in set(LINE_WORD.findall(line)):
				rows.setdefault(word, []).append(index)
	anchors: list[tuple[int, int]] = increasing_chain(
		[
			(indices[0], new_rows[word][0]) for word, indices in old_rows.items() if len(indices) == 1 and
			len(new_rows.get(word, ())) == 1 and scorer.score(old[indices[0]], new[new_rows[word][0]], 0.5) > 0.5
		]
	)
	anchor_index: int = 0
	path: list[tuple[int, int]] = [(0, 0)]
	old_index: int = 0
	new_index: int = 0
	while old_index < len(old) and new_index < len(new):
		while anchor_index < len(anchors) and (anchors[anchor_index][0] < old_index or anchors[anchor_index][1] < new_index):
			anchor_index += 1
		if anchor_index < len(anchors):
			old_anchor, new_anchor = anchors[anchor_index]
			if old_index == old_anchor and new_index < new_anchor:
				new_index += 1
				path.append((old_index, new_index))
				continue
			if new_index == new_anchor and old_index < old_anchor:
				old_index += 1
				path.append((old_index, new_index))
				continue
		if scorer.score(old[old_index], new[new_index], 0.5) > 0.5:
			old_index += 1
			new_index += 1
		else:
			ahead: int = next(
				(
					step for step in range(1, PAIR_WINDOW) if new_index + step < len(new) and
					scorer.score(old[old_index], new[new_index + step], 0.5) > 0.5
				),
				0
			)
			behind: int = next(
				(
					step for step in range(1, PAIR_WINDOW) if old_index + step < len(old) and
					scorer.score(old[old_index + step], new[new_index], 0.5) > 0.5
				),
				0
			)
			if ahead and (not behind or ahead <= behind):
				path.extend((old_index, new_index + step) for step in range(1, ahead))
				new_index += ahead
			elif behind:
				path.extend((old_index + step, new_index) for step in range(1, behind))
				old_index += behind
			elif len(new) - new_index > len(old) - old_index:
				new_index += 1
			else:
				old_index += 1
		path.append((old_index, new_index))
	path.extend((old_index, index) for index in range(new_index + 1, len(new) + 1))
	path.extend((index, len(new)) for index in range(old_index + 1, len(old) + 1))
	# 経路の返戻
	return path

def paired_lines(old: list[str], new: list[str]) -> tuple[list[tuple[tuple[int, ...], tuple[int, ...]]], list[int], list[int]]:
	"""
	ブロックの中の直す前後の行の組の対応付関数
	順序を保つ対応の内，組の類似度の半分を超える分の和が最大の物を動的計画法で求める（類似度が半分以下の組は作らない）
	組は１行と１行，１行を２行に分けた物，２行を１行に纏めた物とし，組の無い行は欠落・追加とする
	求める範囲は，粗い対応の経路 (`rough_path`) と，行の数の比で引いた対角線の各位置から前後 `PAIR_WINDOW` 行迄とする
	ブロックの行の数 n に対し O(n)（１行で求める位置の数は経路が其の行で通る位置の数と `PAIR_WINDOW` に比例する）
	@param old 直す前の正規化した行
	@param new 直した後の正規化した行
	@return 組（直す前の添字の並びと直した後の添字の並び）の並び，組の無い直す前の行の添字，組の無い直した後の行の添字
	"""
	# 類似度の計算の準備
	scorer: Similarity = Similarity()
	# 行毎の求める位置（直した後の添字）
	allowed: list[set[int]] = [set() for _ in range(len(old) + 1)]
	for old_index, new_index in rough_path(old, new, scorer):
		allowed[old_index].update(range(max(0, new_index - PAIR_WINDOW), min(len(new), new_index + PAIR_WINDOW) + 1))
	for old_index in range(len(old) + 1):
		diagonal: int = old_index * len(new) // len(old) if old else 0
		allowed[old_index].update(range(max(0, diagonal - PAIR_WINDOW), min(len(new), diagonal + PAIR_WINDOW) + 1))
	steps: tuple[tuple[int, int], ...] = (1, 1), (1, 2), (2, 1), (1, 0), (0, 1)
	# 位置毎の，其処から末尾迄の最大の和と最初の歩幅
	table: list[dict[int, tuple[float, tuple[int, int]]]] = [{} for _ in range(len(old) + 1)]
	table[len(old)][len(new)] = 0.0, (0, 0)
	for old_index in range(len(old), -1, -1):
		for new_index in sorted(allowed[old_index], reverse=True):
			if old_index == len(old) and new_index == len(new):
				continue
			best: tuple[float, tuple[int, int]]|None = None
			for old_step, new_step in steps:
				old_next: int = old_index + old_step
				new_next: int = new_index + new_step
				rest: tuple[float, tuple[int, int]]|None = table[old_next].get(new_next) if old_next <= len(old) else None
				if rest is None:
					continue
				gain: float = 0.0
				if old_step and new_step:
					score: float = scorer.score("".join(old[old_index:old_next]), "".join(new[new_index:new_next]), 0.5)
					if score <= 0.5:
						continue
					gain = score - 0.5
				if best is None or gain + rest[0] > best[0]:
					best = gain + rest[0], (old_step, new_step)
			if best is not None:
				table[old_index][new_index] = best
	groups: list[tuple[tuple[int, ...], tuple[int, ...]]] = []
	removed: list[int] = []
	added: list[int] = []
	old_index = 0
	new_index = 0
	while old_index < len(old) or new_index < len(new):
		old_step, new_step = table[old_index][new_index][1]
		if old_step and new_step:
			groups.append((tuple(range(old_index, old_index + old_step)), tuple(range(new_index, new_index + new_step))))
		elif old_step:
			removed.append(old_index)
		else:
			added.append(new_index)
		old_index += old_step
		new_index += new_step
	# 組と，組の無い行の返戻
	return groups, removed, added

def line_changes(notation: Notation, old: str, new: str, old_text: str, new_text: str) -> list[tuple[str, str]]:
	"""
	１行の本文の変化の分類関数
	数値・否定は正規化した本文で比べ，字単位の変化は元の本文（コードスパンの記号・空白を除く）の差分の内，其の変化だけを当てた本文が直す前と同じ形に正規化されない物を出す
	送仮名の省略の例の語・ら抜・別語・使分の組だけで揃う変化は，用法で意味が変わり得る為，其の組の分類 (`CONFIRMATIONS`) で出す
	元の本文の差分が全て表記の置換に当たる時は，正規化した本文の差分を出す
	仮名・漢字の無い行は空白で語を分けるので，語の単位の差分を出す
	@param notation 読んだ規則
	@param old 直す前の正規化した本文
	@param new 直した後の正規化した本文
	@param old_text 直す前の本文
	@param new_text 直した後の本文
	@return 分類と内容の並び
	"""
	# 正規化で揃う行の除外
	changes: list[tuple[str, str]] = []
	if old == new:
		# 表記の置換だけの行の返戻
		return changes
	# 数値・否定は確かめる組も全て揃えた本文で数える（別語を守る為に移した字は数えれない）
	every: tuple[str, ...] = tuple(kind for kind, _ in CONFIRMATIONS)
	plain_old: str = normalized(notation, old_text, every)
	plain_new: str = normalized(notation, new_text, every)
	if Counter(NUMBER_RUN.findall(plain_old)) != Counter(NUMBER_RUN.findall(plain_new)):
		changes.append(("[number]", f"{old_text} → {new_text}"))
	if len(NEGATION.findall(plain_old)) != len(NEGATION.findall(plain_new)):
		changes.append(("[negation]", f"{old_text} → {new_text}"))
	if not JAPANESE.search(old_text) and not JAPANESE.search(new_text):
		# 空白で語を分ける文の，語の単位の差分
		old_words: list[str] = old_text.replace("`", "").split()
		new_words: list[str] = new_text.replace("`", "").split()
		words: dict[str, list[str]] = {}
		for tag, old_start, old_end, new_start, new_end in difflib.SequenceMatcher(None, old_words, new_words, False).get_opcodes():
			if tag != "equal":
				sides: list[str] = [side for side in (" ".join(old_words[old_start:old_end]), " ".join(new_words[new_start:new_end])) if side]
				words.setdefault({"delete": "[removed]", "insert": "[added]", "replace": "[replaced]"}[tag], []).append(" → ".join(sides))
		changes.extend((label, ", ".join(details) + f" ({old_text} → {new_text})") for label, details in words.items())
		if not changes:
			# 語の並びが同じで，コードスパンの中の空白だけが変わった行
			changes.append(("[replaced]", f"{old_text} → {new_text}"))
		# 語の変化の返戻
		return changes
	raw_old: str = unspanned(old_text)
	raw_new: str = unspanned(new_text)
	# 置換の影響が届く文脈は，規則の最長の語と段数で決まり，本文の長さには依らない
	margin: int = UNIFY_ROUNDS * sum(max((len(word) for word in table), default=0) for _, table in notation.unifiers) + 2
	omittable: set[int] = {
		index for pattern in (COMPOUND_INNER, COMPOUND_TAIL) for match in pattern.finditer(raw_old) for index in
		range(match.start(), match.end()) if raw_old[index] in HIRAGANA_SET
	}
	edits: list[tuple[str, str, str, int, str]] = []
	for tag, old_start, old_end, new_start, new_end in text_changes(raw_old, raw_new):
		if tag == "equal":
			continue
		begin: int = max(0, old_start - margin)
		end: int = min(len(raw_old), old_end + margin)
		context: str = raw_old[begin:end]
		replaced: str = raw_old[begin:old_start] + raw_new[new_start:new_end] + raw_old[old_end:end]
		if normalized(notation, context) == normalized(notation, replaced):
			continue
		removed: str = raw_old[old_start:old_end]
		added: str = raw_new[new_start:new_end]
		# 確かめる組だけで揃う変化は，語が変わる為，向き（字を省くか戻すか）に依らず其の分類とする
		confirmed: str = next(
			(label for kind, label in CONFIRMATIONS if normalized(notation, context, (kind,)) == normalized(notation, replaced, (kind,))),
			""
		)
		edits.append((tag, removed, added, old_start, confirmed))
	if not edits:
		# 複数の表記の置換が組み合った変化は，確かめる組も揃えた本文の差分で示す
		edits = [
			(tag, plain_old[old_start:old_end], plain_new[new_start:new_end], -1, "") for tag, old_start, old_end, new_start, new_end in
			text_changes(plain_old, plain_new) if tag != "equal"
		]
	grouped: dict[str, dict[str, None]] = {}
	for tag, removed, added, start, confirmed in edits:
		# 漢字と残す仮名の順を保ち，複合語の形の仮名だけを省いた物か
		cursor: int = 0
		is_omitted: bool = len(removed) > len(added) and start > -1
		for index, char in enumerate(removed):
			if cursor < len(added) and char == added[cursor]:
				cursor += 1
			elif start + index not in omittable:
				is_omitted = False
		is_omitted = is_omitted and cursor == len(added)
		if confirmed:
			label: str = confirmed
			detail: str = f"{removed} → {added}".lstrip() if added else removed
		elif is_omitted:
			label = "[okurigana]"
			detail = f"{removed} → {added}" if added else removed
		elif tag == "delete":
			label = "[removed]"
			detail = removed
		elif tag == "insert":
			label = "[added]"
			detail = added
		else:
			label = "[kanji not in table]" if KANA_WORD.fullmatch(removed) and KANJI_CHAR.search(added) else "[replaced]"
			detail = f"{removed} → {added}"
		grouped.setdefault(label, {})[detail] = None
	changes.extend((label, ", ".join(details) + f" ({old_text} → {new_text})") for label, details in grouped.items())
	# 変化の返戻
	return changes

def removed_spans(old_text: str, new_text: str) -> list[str]:
	"""
	本文を残して囲みだけを外したコードスパンの取得関数
	囲みの中の語が減り，其の語が囲みの外で増えた物を選ぶ
	@param old_text 直す前の本文
	@param new_text 直した後の本文
	@return 囲みを外した語の並び
	"""
	lost: Counter[str] = Counter(CODE_SPAN_TEXT.findall(old_text)) - Counter(CODE_SPAN_TEXT.findall(new_text))
	old_plain: str = CODE_SPAN_TEXT.sub(" ", old_text)
	new_plain: str = CODE_SPAN_TEXT.sub(" ", new_text)
	bare: dict[str, re.Pattern[str]] = {word: re.compile(rf"(?<![A-Za-z0-9_]){re.escape(word)}(?![A-Za-z0-9_])") for word in lost}
	# 囲みを外した語の返戻
	return [word for word, pattern in bare.items() if len(pattern.findall(new_plain)) > len(pattern.findall(old_plain))]

def is_absent(path: str) -> bool:
	"""
	ファイルが無い事を確かめられたかの判定関数
	@param path ファイルのパス
	@return 無ければ `True`，在るか，権限等で調べれなければ `False`
	"""
	try:
		os.lstat(path)
	except FileNotFoundError:
		# 無い事の返戻
		return True
	except OSError:
		pass
	# 無いと言えない事の返戻
	return False

def compare(path: Path, files: list[tuple[str, str]], notation: Notation) -> list[str]:
	"""
	直す前後のコメントの本文の照合関数
	表記の置換とコードスパンの追加を正規化で除き，残る語の欠落・追加，数値・否定の変化，文（行）の数の変化，コードスパンの除去，コメントの在るファイルの増減を出す
	行の並びの差分のブロック (`changed_blocks`) 毎に，ブロックの中の行を似た行と組み (`paired_lines`)，組の無い行は欠落・追加とし，１行を２行に分けた物・２行を１行に纏めた物は文の数の変化とする
	@param path 記録のパス
	@param files ファイルのパスと言語名
	@param notation 読んだ規則
	@return 出力の行
	"""
	if not path.is_file():
		# 記録の無い事の返戻
		return [
			"No comparison baseline for these targets. If you have already edited the comments, compare them with version control instead; a baseline recorded now would hide your changes."
		]
	# 記録の読込
	data: dict[str, object] = json.loads(path.read_text(encoding="UTF-8"))
	output: list[str] = []
	missing: dict[str, None] = {key: None for key, lines in data["files"].items() if lines}
	for file, language in files:
		key: str = str(Path(file).resolve())
		missing.pop(key, None)
		if language not in SYNTAXES:
			continue
		if key not in data["files"]:
			if recorded_lines(file, language):
				output.append(f"[added file] {file} (not in the baseline; check all its comments)")
			continue
		before: list[tuple[int, str]] = [(item[0], item[1]) for item in data["files"][key]]
		after: list[tuple[int, str]] = recorded_lines(file, language)
		if [text for _, text in before] == [text for _, text in after]:
			# 本文の変わらないファイル
			continue
		old: list[str] = [normalized(notation, text) for _, text in before]
		new: list[str] = [normalized(notation, text) for _, text in after]
		blocks: list[tuple[int, int, int, int]] = changed_blocks(old, new)
		# ブロックの間の行は正規化で揃う行の組で，囲みの除去だけを見る
		old_cursor: int = 0
		new_cursor: int = 0
		for old_start, old_end, new_start, new_end in [*blocks, (len(old), len(old), len(new), len(new))]:
			for (_, old_text), (line, new_text) in zip(before[old_cursor:old_start], after[new_cursor:new_start]):
				output.extend(
					f"[removed code span] {file}:{line} {word} ({old_text} → {new_text})" for word in removed_spans(old_text, new_text)
				)
			old_cursor, new_cursor = old_end, new_end
		for old_start, old_end, new_start, new_end in blocks:
			groups, removed, added = paired_lines(old[old_start:old_end], new[new_start:new_end])
			output.extend(
				f"[removed line] {file}:{before[old_start + index][0]} (before) {before[old_start + index][1]}" for index in removed
			)
			output.extend(f"[added line] {file}:{after[new_start + index][0]} {after[new_start + index][1]}" for index in added)
			for old_indices, new_indices in groups:
				line: int = after[new_start + new_indices[0]][0]
				if len(old_indices) != len(new_indices):
					output.append(f"[sentence count] {file}:{line} {len(old_indices)} lines → {len(new_indices)} lines")
				# 分けた行・纏めた行は空白で繋いだ本文で比べる
				old_text: str = " ".join(before[old_start + index][1] for index in old_indices)
				new_text: str = " ".join(after[new_start + index][1] for index in new_indices)
				output.extend(
					f"[removed code span] {file}:{line} {word} ({old_text} → {new_text})" for word in removed_spans(old_text, new_text)
				)
				output.extend(
					f"{label} {file}:{line} {detail}" for label, detail in
					line_changes(notation, normalized(notation, old_text), normalized(notation, new_text), old_text, new_text)
				)
	output.extend(
		f"[removed file] {key} (its comments were in the baseline)" if
		is_absent(key) else
		f"[not compared] {key} (in the baseline, but no longer read)" for key in missing
	)
	output.append(
		f"Comparison: {len(output)} changes other than notation replacements and added code spans (baseline recorded at {data.get('time', '?')})."
	)
	# 出力の行の返戻
	return output
