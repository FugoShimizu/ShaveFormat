#! /usr/bin/env python3
"""組み立てた入力での冪等性（整形仕様 2.3）と内容の保全（整形仕様 8.3）の検査
基準テストケースは人が書いた物しか見ない為，テストケースに無い形の非冪等と内容の消失は素通りする
此処では本文の型と包方を掛け合わせて入力を組み立て，整形を２度掛けて一致を確かめる
冪等でも内容が消える事は有る為，本文を失ったブロックコメントも併せて見る
複数の論理行の構造（段落・引用・箇条・コード例・空の論理行）は記法を変えて包み，記法の変換を経ても読みが変わらずコード例のテキストが残るかを見る（整形仕様 4.3, 8.3）
見送（原文返戻）も，見送の理由が無いテストケースの見送と同じく失敗として扱う
"""

from format_batch import format_batch, Formatted
from verify_case_variants import depth_mismatches, Region, regions

import itertools
import re
import sys

from typing import NamedTuple

# 文末の記号を含む本文（連続と単独の双方，記号だけの行を作らないかを見る）
SENTENCES: tuple[str, ...] = (
	"-！ Next",
	"a? and b! stay",
	"……。次",
	"。",
	"。あ",
	"あ。 ？い",
	"あ。。い",
	"あ。い",
	"あ！い",
	"あ！！",
	"あ！？い",
	"あ？",
	"あ？い",
	"甲 ！.",
	"甲①(\" :",
	"甲\u3000！.",
	"！！！あ",
	"（あ？）い",
	"？",
	"？あ"
)

# 言語毎の，空の本体と其の包方（`{0}` へコメントを差し込む，`json` はコメントを書けない為に対象外）
# 形の添字を `FULL_SHAPES`，`LEADING_SHAPES`，`MERGED_SHAPES` で参照する為，内側の順を保持
SHAPES: dict[str, tuple[str, ...]] = {
	"c": (
		"void f(void) {{\n\t// {0}\n\tint x = 1;\n}}\n",
		"void g(void) {{\n\t// {0}\n}}\n",
		"int h(void) {{\n\tif(\n\t\t1\n\t\t// {0}\n\t) return 1;\n\treturn 0;\n}}\n",
		"void i(void) {{\n\tint x = 1; // {0}\n\tg(x);\n}}\n",
		"void j(void) {{\n\tint x = 1; /* {0} */\n\tg(x);\n}}\n"
	),
	"cpp":
	("void f() {{\n\t// {0}\n\tint x = 1;\n}}\n", "struct S {{\n\t// {0}\n}};\n", "/* {0} */\nint g() {{\n\treturn 1;\n}}\n"),
	"javascriptreact": (
		"const f = () => (\n\t<div>\n\t\t{{/* {0} */}}\n\t\t<p>x</p>\n\t</div>\n);\n",
		"function g() {{\n\t// {0}\n\treturn null;\n}}\n"
	),
	"ruby": (
		"def f\n\t# {0}\n\tx = 1\nend\n",
		"def g(a)\n\t# {0}\nend\n",
		"R = (def m(a)\n\t# {0}\nend)\n",
		"begin\n\t# {0}\nend\n",
		"class A\n\t# {0}\nend\n",
		"def i\n\tx = 1 # {0}\n\tx\nend\n"
	),
	"python": ("def f():\n\t# {0}\n\tx = 1\n", "class A:\n\t# {0}\n\tpass\n", "def i():\n\tx = 1 # {0}\n\treturn x\n"),
	"html": ("<div>\n\t<!-- {0} -->\n\t<p>x</p>\n</div>\n",),
	"css": ("a {{\n\t/* {0} */\n\tcolor: red;\n}}\n", "/* {0} */\na {{\n\tcolor: red;\n}}\n"),
	"scss": ("a {{\n\t// {0}\n\tcolor: red;\n}}\n", ".b {{\n\t// {0}\n}}\n")
}

# 独立した宣言又は規則として本文違を同じ入力へ纏める形
MERGED_SHAPES: dict[str, tuple[int, ...]] = {
	"c": (0, 1, 2, 3, 4),
	"cpp": (0, 1, 2),
	"javascriptreact": (1,),
	"ruby": (0, 1, 4, 5),
	"python": (0, 1, 2),
	"css": (0, 1),
	"scss": (0, 1)
}

# 空の本体の終端は見出と同行に為る為，独立コメントは其の行の前へ置かれる
# 前置本文は直前の宣言名から今回の宣言名迄を照合する
LEADING_SHAPES: set[tuple[str, int]] = {("c", 1), ("cpp", 1), ("cpp", 2), ("ruby", 1), ("ruby", 4), ("css", 1), ("scss", 1)}

# 全ての本文を通す形（文の区切の規則は言語に依らない為，記法の異なる代表の形だけで全ての本文を確かめる）
FULL_SHAPES: set[tuple[str, int]] = {
	("c", 0),
	("c", 3),
	("c", 4),
	("javascriptreact", 0),
	("ruby", 0),
	("python", 2),
	("html", 0),
	("css", 0)
}

# 其の他の形へ通す本文（配置は本文の論理行の数と頭の記号だけで変わる為，其の形の異なる物に限る）
SAMPLE_SENTENCES: tuple[str, ...] = "a? and b! stay", "。あ", "あ。い"
# 本文を失ったブロックコメントの形（囲みは空に為らない為，現れたら内容が消えて居る）
# 行コメントの `//`，`#` はドキュメント化の空行として正当な為に入れない
EMPTY_COMMENTS: tuple[str, ...] = "/* */", "/**/", "<!-- -->", "<!---->"
# 掛け合わせる行幅（狭い幅は行分割を通し，別の配置経路を踏む）
WIDTHS: tuple[int, ...] = 0, 40

# 複数の論理行の構造と，囲み・要素でコード例を示す書式の出力にテキストの儘残るべきコード例（説明文として読む物は無）
# 記号の後のインデントは区切空白と為り説明文として読む（整形仕様 8.5），引用等の軽量記法は構造化せず説明文として読む（整形仕様 8.3）
STRUCTURES: tuple[tuple[tuple[str, ...], str|None], ...] = (
	(("Para", "", "    a  =  b", "", "    c  =  d"), None),
	(("```", "a  =  b", "", "c  =  d", "```"), "c  =  d"),
	(("<pre>", "a  =  b", "", "c  =  d", "</pre>"), "c  =  d")
)

# 言語毎の構造の包方（`{0}` へ包んだコメントを差し込む）と，使う記法（行コメントの記号，囲みの有無，埋込ドキュメントの有無）と，囲み・要素でコード例を示すか（godoc はインデントだけ）と，ドキュメントでない位置のドキュメントの行記法
STRUCTURE_SHAPES: dict[str, tuple[str, str, bool, bool, bool, str]] = {
	"c": ("int x;\n{0}\nint y;\n", "//", True, False, True, ""),
	"cpp": ("void f() {{\n\tg();\n{0}\n\th();\n}}\n", "//", True, False, True, "///"),
	"go": ("package p\n\n{0}\nvar x = 1\n", "//", True, False, False, ""),
	"ruby": ("x = 1\n{0}\ny = 2\n", "#", False, True, True, "#:"),
	"python": ("x = 1\n{0}\ny = 2\n", "#", False, False, True, ""),
	"css": ("a {{\n\tcolor: red;\n}}\n{0}\nb {{\n\tcolor: blue;\n}}\n", "", True, False, True, "")
}

class Sample(NamedTuple):
	"""組み立てた１入力"""

	lang: str # 言語
	text: str # 入力の全文
	content: str # 報告に示す，差し込んだ本文又はコメント
	names: tuple[str, ...] # 本文の所在を区切る一意な宣言名（全文を１つの本文として照合するなら空）
	is_leading: bool # 本文が宣言名より前に在るか
	code: str # 出力にテキストの儘残るべきコード例

def degradation(text: str) -> str:
	"""内容を失った出力の理由を返す（正常なら空文字列）
	出力の文字数 L に対して O(L)
	引数：
		text: 照合又は解析するテキスト
	戻値：
		退化の理由（正常なら空文字列）
	"""
	# 空に為ったブロックコメントの検出
	for form in EMPTY_COMMENTS:
		if form in text:
			# 本文を失ったブロックコメントの返戻
			return f"empty comment {form}"
	# 内容を失って居ない事の返戻
	return ""

def grouped_input(sentences: tuple[str, ...], lang: str, shape: str) -> tuple[str, tuple[str, ...]]:
	"""本文違を独立した名前の宣言へ入れ，同一幅で検査する入力を返す
	全テストケースの総文字数 L に対して O(L)
	引数：
		sentences: 個別に保持を照合する本文
		lang: テストケースの言語
		shape: 独立宣言の雛形
	戻値：
		連結した入力と，本文の所在を区切る一意な宣言名
	送出例外：
		ValueError: 雛形に独立した宣言名が無い場合
	"""
	# 本文・ローカル名・式を保った宣言名の変更
	parts: list[str] = []
	names: list[str] = []
	for idx, sentence in enumerate(sentences):
		text: str = shape.format(sentence)
		pattern: str = (
			r"(?m)^\.?([ab])\s*\{" if lang in ("css", "scss") else r"\b(?:void|int|struct|class|function|def)\s+([A-Za-z_]\w*)"
		)
		match: re.Match[str]|None = re.search(pattern, text)
		if not match:
			raise ValueError(f"independent declaration not found: {lang}: {shape}")
		name: str = match[1] + str(idx)
		names.append(name)
		parts.append(text[:match.start(1)] + name + text[match.end(1):])
	# 全ての独立宣言と対応する名前の返戻
	return "\n".join(parts), tuple(names)

def grouped_degradation(parsed: list[Region], text: str, names: tuple[str, ...], is_leading: bool) -> str:
	"""他の宣言の本文で消失を隠さず，各宣言の本文を個別に照合する
	本文数 N・出力文字数 L に対して O(NL)
	引数：
		parsed: 深さ検査と共有する字句解析済の領域
		text: 整形後の全文
		names: 入力順の一意な宣言名
		is_leading: 本文が宣言名より前に在るか
	戻値：
		宣言の欠落・重複・順序変更又は本文の退化の理由，正常なら空文字列
	"""
	# コード内の識別子の位置の照合
	starts: list[int] = [0]
	for line in text.splitlines(keepends=True):
		starts.append(starts[-1] + len(line))
	locations: dict[str, list[tuple[int, int]]] = {name: [] for name in names}
	for region in parsed:
		for token in region.tokens:
			if not token.is_comment and token.text in locations:
				start: int = starts[token.line] + token.col
				locations[token.text].append((start, start + len(token.text)))
	# 各宣言が１回ずつ同じ順で残る事の確認
	positions: list[tuple[int, int]] = []
	for name in names:
		matches: list[tuple[int, int]] = locations[name]
		if len(matches) != 1 or positions and matches[0][0] <= positions[-1][0]:
			# 宣言の対応を失った理由の返戻
			return f"declaration {name} was lost, duplicated or reordered"
		positions.append(matches[0])
	# 前置本文は前の宣言名との間，本体内の本文は次の宣言名との間に限定する
	for idx, name in enumerate(names):
		start: int = positions[idx][1] if not is_leading else positions[idx - 1][1] if idx else 0
		if reason := degradation(
			text[start:positions[idx][0] if is_leading else positions[idx + 1][0] if idx + 1 < len(names) else len(text)]
		):
			# 当該宣言の本文の退化理由の返戻
			return f"{name}: {reason}"
	# 個別の照合で退化が無い事の返戻
	return ""

def wrappings(lines: tuple[str, ...], marker: str, has_block: bool, has_embedded: bool, document_marker: str) -> list[str]:
	"""構造を包んだコメントのテキストを記法毎に返す
	行コメント・囲み・埋込ドキュメントを扱い，ドキュメントでない位置のドキュメント記法も含める
	論理行の総文字数 L に対して O(L)
	引数：
		lines: 検査する行の並び
		marker: コメントの開始記号
		has_block: ブロックコメントを使えるか
		has_embedded: 埋込ドキュメントを使えるか
		document_marker: ドキュメントの開始記号
	戻値：
		指定のコメント記法で包んだテキストの一覧
	"""
	# 行コメントとブロックコメントの生成
	found: list[str] = []
	if marker:
		found.append("\n".join(f"{marker} {line}" if line else marker for line in lines))
	if has_block:
		found.append("/*\n" + "\n".join(f" * {line}" if line else " *" for line in lines) + "\n */")
		found.append("/**\n" + "\n".join(f" * {line}" if line else " *" for line in lines) + "\n */")
	# ドキュメント記法の生成
	if document_marker:
		found.append("\n".join(f"{document_marker} {line}" if line else document_marker for line in lines))
		# 字で始まる本文を記号へ密着させた形（別の記法・登録形に為らない限り密着を保って行記法へ揃える）
		# インデントの行は記号の後の空白が全て区切空白と為り，前のメンバーのドキュメントの頭 `<` を密着させると別のドキュメントに為る為，何れも区切空白を残す
		found.append(
			"\n".join(f"{document_marker}{line}" if line[:1] not in " <" else f"{document_marker} {line}".rstrip() for line in lines)
		)
	# 埋込ドキュメントと連結した段落の生成
	if has_embedded:
		found.append("=begin\n" + "\n".join(lines) + "\n=end")
	# 行コメントへ揃える記法の前に行コメントの段落が続く形（出力で行コメントのグループと合わさる）
	if marker:
		found += [f"{marker} Para\n{comment}" for comment in found[1:]]
	# 記法毎のテキストの返戻
	return found

def structure_samples() -> list[Sample]:
	"""複数の論理行の構造を記法を変えて包んだ入力を組み立てる
	構造と記法の組合せの総文字数 L に対して O(L)
	戻値：
		組み立てた入力の並び
	"""
	# 囲み・要素を持たない書式では，其の構造を説明文として読む
	return [
		Sample(lang, shape.format(comment), comment, (), False, code if code and has_markup_code else "") for lang,
		(shape, marker, has_block, has_embedded, has_markup_code, document_marker) in STRUCTURE_SHAPES.items() for lines, code in
		STRUCTURES for comment in wrappings(lines, marker, has_block, has_embedded, document_marker)
	]

def nesting_samples() -> list[Sample]:
	"""深いインデントの中に文字列を持つ入力を組み立てる
	外部スキャナーは開いて居る引用符とインデントを同じ固定長の領域へ書く為，領域を使い切る段数を通す
	段数 D に対して O(D²)
	戻値：
		組み立てた入力の並び
	"""
	# 段毎に１桁ずつ深くしたブロックの最も内側の文字列
	depth: int = 511
	text: str = "".join(" " * level + "if a:\n" for level in range(depth)) + " " * depth + "b = \"c  =  d\"\n"
	# 言語毎の入力の返戻
	return [Sample("python", text, f"{depth} nested blocks", (), False, "c  =  d")]

def sentence_samples() -> list[Sample]:
	"""文末の記号を含む本文をコメントの形へ差し込んだ入力を組み立てる
	組み立てる入力の総文字数 L に対して O(L)
	戻値：
		組み立てた入力の並び
	送出例外：
		ValueError: 統合する雛形に独立した宣言名が無い場合
	"""
	# 本文と形の組合せ（独立した宣言へ分けれる形は，全ての本文を１つの入力へ纏める）
	found: list[Sample] = []
	for lang, shapes in SHAPES.items():
		for idx, shape in enumerate(shapes):
			sentences: tuple[str, ...] = SENTENCES if (lang, idx) in FULL_SHAPES else SAMPLE_SENTENCES
			if idx in MERGED_SHAPES.get(lang, ()):
				text, names = grouped_input(sentences, lang, shape)
				found.append(Sample(lang, text, " / ".join(sentences), names, (lang, idx) in LEADING_SHAPES, ""))
			else:
				found += [Sample(lang, shape.format(sentence), sentence, (), False, "") for sentence in sentences]
	# 組み立てた入力の返戻
	return found

def problem_of(sample: Sample, first: Formatted, second: Formatted) -> str:
	"""整形の結果の違反の理由を返す
	入力と出力の総文字数 L・本文数 N に対して O(NL)
	引数：
		sample: 組み立てた入力
		first: 初回の整形の結果
		second: 初回の出力を整形した結果
	戻値：
		違反の理由（正常なら空文字列）
	"""
	# 整形の失敗と見送の確認
	for result in first, second:
		if refused := [line for line in result.messages if line.startswith(("Error: ", "[skip]"))]:
			# 整形を拒んだ理由の返戻
			return refused[0]
	# 深さと内容の確認（内容の消失は冪等では捕まらない）
	text: str = first.output.decode(errors="replace")
	parsed: list[Region] = regions(text, sample.lang)
	if problems := depth_mismatches(parsed, text):
		# 深さの食違の返戻
		return problems[0]
	if reason := grouped_degradation(parsed, text, sample.names, sample.is_leading) if sample.names else degradation(text):
		# 本文の退化の理由の返戻
		return reason
	if sample.code not in text:
		# 失ったコード例の返戻
		return f"lost `{sample.code}`"
	# 再整形での冪等性の確認の結果の返戻
	return "" if first.output == second.output else f"not idempotent:\n{text}----\n{second.output.decode(errors='replace')}"

def main() -> int:
	"""組み立てた入力の冪等性と退化した出力を確かめ，違反が有れば非零で終える
	生成テストケース数 F・フォーマッターの最大実行時間 T に対して O(FT)
	戻値：
		成功なら０，違反又は失敗が有れば非零の終了値
	送出例外：
		OSError: 参照するファイルの読書き又は子プロセスの起動が失敗する場合
		ValueError: 統合する雛形に独立した宣言名が無い場合
	"""
	# 言語毎の入力の準備
	binary: str = sys.argv[1] if len(sys.argv) > 1 else "build/shavefmt"
	groups: dict[str, list[Sample]] = {}
	for sample in structure_samples() + nesting_samples() + sentence_samples():
		groups.setdefault(sample.lang, []).append(sample)
	total: int = 0
	failed: int = 0
	# 言語と行幅の同じ入力を纏めた，初回と再度の整形の照合
	for (lang, samples), width in itertools.product(groups.items(), WIDTHS):
		options: tuple[str, ...] = "--chars", str(width), "--no-lint"
		firsts: list[Formatted] = format_batch(binary, [sample.text.encode() for sample in samples], lang, options)
		seconds: list[Formatted] = format_batch(binary, [first.output for first in firsts], lang, options)
		total += len(samples)
		for sample, first, second in zip(samples, firsts, seconds):
			if problem := problem_of(sample, first, second):
				print(f"FAIL generated: {lang} w={width}: {sample.content}\n{problem}", file=sys.stderr)
				failed += 1
	print(f"generated idempotence: {total} cases, {failed} failed")
	# 違反が有れば非零の返戻
	return 1 if failed else 0

if __name__ == "__main__":
	sys.exit(main())
