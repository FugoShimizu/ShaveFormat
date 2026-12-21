#! /usr/bin/env python3
"""エラーの範囲を変える変異での保護領域の保持の検査（整形仕様 2.1, 5.4）
基準テストケースは人が書いたエラーの形しか見ない為，差し込んだ記号の結合を構文から確定出来ない形は素通りする
此処では正規形のトークンだけから成る文の各トークンの間へ識別子・演算子・括弧・コメントを１つ差し込み，構文のエラーを含む入力を組み立てる
差し込む記号は片側の隣へ密着させ，前置と後置の何方にも読める境界を作る．文は関数の直下へ置く
部分整形と為った入力では，保護領域（パーサーの `ERROR` の範囲と，其れに接する結合の決まらない演算子の記号，整形仕様 5.4）だけを確かめる
１．保護領域の原文（トークンと空白）が，出力で途切れずに同じ順で残る（整形仕様 5.4）
２．保護領域と外側の隣のトークンの境界で，隣のトークンが同じで，密着と分離が変わらず，同じ行の境界が別の行へ移らない（演算子の記号の外側は空白も原文の儘）
保護領域の外のトークンと括弧の除去（整形仕様 6.4）の正しさは，構文木を比べる意味の保存の検査 (`verify_semantic_preservation.py`) が確かめる為，此処では比べない
使方：`python3 tools/verify_error_tokens.py [フォーマッター]`
"""

from __future__ import annotations

import json
import os
import subprocess
import sys

from typing import NamedTuple

# 言語毎の文の包み（`{0}` へ文を差し込む），正規形のトークンの並びで書いた文，差し込む識別子・演算子・括弧・コメント
# 文の区切を省ける言語は，区切の除去が保護領域の外の正規化と為る為，区切の無い文で書く
# 増減の記号を持たない文法では，原文の `++` を２つの `+` と読むのが正しい為，`++` を差し込まない
# 行コメントだけを持つ文法では，差し込んだコメントが行の残りを覆う為，コメントを差し込まない
CASES: dict[str, tuple[str, tuple[tuple[str, ...], ...], tuple[str, ...]]] = {
	"c": (
		"void alpha(int count) {{\n\t{0}\n}}\n",
		(("++", "count", ";"), ("count", "=", "count", "+", "count", ";"), ("alpha", "(", "count", ")", ";")),
		("delta", "+", "++", "!", "(", ")", "/* c */")
	),
	"cpp": (
		"void alpha(int count) {{\n\t{0}\n}}\n",
		(("++", "count", ";"), ("count", "=", "count", "+", "count", ";"), ("alpha", "(", "count", ")", ";")),
		("delta", "+", "++", "!", "(", ")", "/* c */")
	),
	"csharp": (
		"class Box {{\n\tvoid Alpha(int count) {{\n\t\t{0}\n\t}}\n}}\n",
		(("++", "count", ";"), ("count", "=", "count", "+", "count", ";"), ("Alpha", "(", "count", ")", ";")),
		("delta", "+", "++", "!", "(", ")", "/* c */")
	),
	"css": (
		"box {{\n\t{0}\n}}\n",
		(("color", ":", "red", ";"), ("width", ":", "calc", "(", "1", "+", "2", ")", ";")),
		("delta", "+", "!", "(", ")", "/* c */")
	),
	"go": (
		"package box\n\nfunc alpha(count int) {{\n\t{0}\n}}\n",
		(("count", "++"), ("count", "=", "count", "+", "count"), ("alpha", "(", "count", ")")),
		("delta", "+", "++", "!", "(", ")", "/* c */")
	),
	"html":
	("<p>\n\t{0}\n</p>\n", (("<b>", "alpha", "</b>"), ("<i>", "count", "</i>")), ("delta", "+", "!", "(", ")", "<!-- c -->")),
	"java": (
		"class Box {{\n\tvoid alpha(int count) {{\n\t\t{0}\n\t}}\n}}\n",
		(("++", "count", ";"), ("count", "=", "count", "+", "count", ";"), ("alpha", "(", "count", ")", ";")),
		("delta", "+", "++", "!", "(", ")", "/* c */")
	),
	"javascript": (
		"function alpha(count) {{\n\t{0}\n}}\n",
		(("++", "count", ";"), ("count", "=", "count", "+", "count", ";"), ("alpha", "(", "count", ")", ";")),
		("delta", "+", "++", "!", "(", ")", "/* c */")
	),
	"json":
	("{{\n\t{0}\n}}\n", (("\"alpha\"", ":", "1"), ("\"count\"", ":", "[", "1", ",", "2", "]")), ("delta", "+", "!", "(", ")")),
	"jsonc": (
		"{{\n\t{0}\n}}\n",
		(("\"alpha\"", ":", "1"), ("\"count\"", ":", "[", "1", ",", "2", "]")),
		("delta", "+", "!", "(", ")", "/* c */")
	),
	"kotlin": (
		"fun alpha(box: Box) {{\n\t{0}\n}}\n",
		(("++", "box", ".", "count"), ("box", ".", "count", "=", "box", ".", "count"), ("alpha", "(", "box", ")")),
		("delta", "+", "++", "!", "(", ")", "/* c */")
	),
	"php": (
		"<?php\nfunction alpha($count) {{\n\t{0}\n}}\n",
		(("++", "$count", ";"), ("$count", "=", "$count", "+", "$count", ";"), ("alpha", "(", "$count", ")", ";")),
		("delta", "+", "++", "!", "(", ")", "/* c */")
	),
	"python": (
		"def alpha(count):\n\t{0}\n",
		(("count", "+=", "count"), ("count", "=", "count", "+", "count"), ("alpha", "(", "count", ")")),
		("delta", "+", "!", "(", ")")
	),
	"ruby": (
		"def alpha(count)\n\t{0}\nend\n",
		(("count", "+=", "count"), ("count", "=", "count", "+", "count"), ("alpha", "(", "count", ")")),
		("delta", "+", "!", "(", ")")
	),
	"rust": (
		"fn alpha(count: i32) {{\n\t{0}\n}}\n",
		(("count", "+=", "count", ";"), ("count", "=", "count", "+", "count", ";"), ("alpha", "(", "count", ")", ";")),
		("delta", "+", "!", "(", ")", "/* c */")
	),
	"scss": (
		"box {{\n\t{0}\n}}\n",
		(("color", ":", "red", ";"), ("$alpha", ":", "1", "+", "2", ";")),
		("delta", "+", "!", "(", ")", "/* c */")
	),
	"swift": (
		"func alpha(count: Int) {{\n\t{0}\n}}\n",
		(("count", "+=", "count"), ("count", "=", "count", "+", "count"), ("alpha", "(", "count", ")")),
		("delta", "+", "++", "!", "(", ")", "/* c */")
	),
	"typescript": (
		"function alpha(count: number) {{\n\t{0}\n}}\n",
		(("++", "count", ";"), ("count", "=", "count", "+", "count", ";"), ("alpha", "(", "count", ")", ";")),
		("delta", "+", "++", "!", "(", ")", "/* c */")
	),
	"typescriptreact": (
		"function alpha(count: number) {{\n\t{0}\n}}\n",
		(("++", "count", ";"), ("count", "=", "count", "+", "count", ";"), ("alpha", "(", "count", ")", ";")),
		("delta", "+", "++", "!", "(", ")", "/* c */")
	)
}

# 言語から，構文木を読む `dumpast` の拡張子と，構築が使った文法の名前（`grammar-parsers.tsv` の名前）への表
GRAMMARS: dict[str, tuple[str, str]] = {
	"c": ("c", "c"),
	"cpp": ("cpp", "cpp"),
	"csharp": ("cs", "c_sharp"),
	"css": ("css", "scss"),
	"go": ("go", "go"),
	"html": ("html", "html"),
	"java": ("java", "java"),
	"javascript": ("js", "javascript"),
	"json": ("json", "json"),
	"jsonc": ("jsonc", "json"),
	"kotlin": ("kt", "kotlin"),
	"php": ("php", "php"),
	"python": ("py", "python"),
	"ruby": ("rb", "ruby"),
	"rust": ("rs", "rust"),
	"scss": ("scss", "scss"),
	"swift": ("swift", "swift"),
	"typescript": ("ts", "typescript"),
	"typescriptreact": ("tsx", "tsx")
}

# 演算子の記号を直接持つ式の規則の種類（文法の規則の名前の語）
OPERATOR_RULES: tuple[str, ...] = "unary", "update", "binary"
# 変異の組立で最長一致に区切る２文字の記号（差し込んだ記号を隣と繋いでも別のトークンに為らない向きだけを密着させる）
SYMBOLS: tuple[str, ...] = "++", "--", "==", "!=", "<=", ">=", "&&", "||", "+=", "-=", "->", "=>", "::", "!!", "?."
# 変異の組立で１つのトークンとして区切るコメント・引用の開きと閉じ（タグは名前の字か `/` が続く `<` から `>` 迄）
ENCLOSURES: tuple[tuple[str, str], ...] = ("/*", "*/"), ("<!--", "-->"), ("\"", "\"")

def is_word(char: str) -> bool:
	"""識別子・数値を成す文字かを判定する
	O(1)
	引数：
		char: 判定する文字
	戻値：
		識別子・数値を成す文字なら真
	"""
	# 語の文字かの返戻
	return char.isalnum() or char in "_$"

def tokens(text: str) -> list[str]:
	"""変異の組立の為に，テキストを識別子・数値・コメント・引用・タグと最長一致の記号へ区切る
	テキストの長さ L・記号の数 S に対して O(LS)
	引数：
		text: 区切るテキスト
	戻値：
		空白を除いたトークンの並び
	"""
	found: list[str] = []
	pos: int = 0
	while pos < len(text):
		char: str = text[pos]
		if char.isspace():
			pos += 1
			continue
		end: int = pos + 1
		closer: str|None = next((close for open_, close in ENCLOSURES if text.startswith(open_, pos)), None)
		if closer is None and char == "<" and pos + 1 < len(text) and (text[pos + 1].isalpha() or text[pos + 1] == "/"):
			closer = ">"
		if closer is not None:
			found_end: int = text.find(closer, pos + 1)
			end = len(text) if found_end < 0 else found_end + len(closer)
		elif is_word(char):
			while end < len(text) and is_word(text[end]):
				end += 1
		else:
			end = pos + len(next((item for item in SYMBOLS if text.startswith(item, pos)), char))
		found.append(text[pos:end])
		pos = end
	# 区切ったトークンの並びの返戻
	return found

def operators_of(rule: object, found: set[str], is_operator: bool = False) -> None:
	"""文法の規則の木から，演算子の場（`operator` の名前の `FIELD`）に置く記号の綴り（英数字を含まない `STRING`）を集める
	トークンの規則 (`TOKEN`, `IMMEDIATE_TOKEN`) の中の綴りは記号でなくトークンの部品の為，辿らない
	規則の木のノード数 N に対して O(N)
	引数：
		rule: 規則の木（辞書・並び・値）
		found: 綴りの格納先
		is_operator: 演算子の場又は単項・増減・二項の式の規則の内側か
	"""
	# 規則の種類毎の走査
	if isinstance(rule, dict):
		if rule.get("type") in ("TOKEN", "IMMEDIATE_TOKEN"):
			# トークンの規則の終了
			return
		if rule.get("type") == "FIELD":
			operators_of(rule.get("content"), found, is_operator or rule.get("name") == "operator")
			# 場の内容を走査した事の終了
			return
		if is_operator and rule.get("type") == "STRING" and isinstance(rule.get("value"), str):
			if rule["value"] and not any(char.isalnum() for char in rule["value"]):
				found.add(rule["value"])
		for value in rule.values():
			operators_of(value, found, is_operator)
	elif isinstance(rule, list):
		for value in rule:
			operators_of(value, found, is_operator)
	# 終了
	return

def grammar_operators(rules: dict[str, object]) -> set[str]:
	"""文法の演算子の記号を，演算子の場と，単項・増減・二項の式の規則（名前に `unary`, `update`, `binary` を含む規則）の直接の記号から集める
	文法の定義の大きさ G に対して O(G)
	引数：
		rules: 文法の規則の表
	戻値：
		演算子の記号の綴り
	"""
	found: set[str] = set()
	for name, rule in rules.items():
		operators_of(rule, found, any(kind in name for kind in OPERATOR_RULES))
	# 演算子の記号の返戻
	return found

def literals_of(rule: object, found: set[str]) -> None:
	"""文法の規則の木から，固定の綴りの記号（`STRING` の規則）を集める
	規則の木のノード数 N に対して O(N)
	引数：
		rule: 規則の木（辞書・並び・値）
		found: 綴りの格納先
	"""
	# 規則の種類毎の走査
	if isinstance(rule, dict):
		if rule.get("type") == "STRING" and isinstance(rule.get("value"), str):
			found.add(rule["value"])
		for value in rule.values():
			literals_of(value, found)
	elif isinstance(rule, list):
		for value in rule:
			literals_of(value, found)
	# 終了
	return

class Grammar(NamedTuple):
	"""検査が読む文法の事実"""

	literals: set[str] # 固定の綴りの記号（境界の葉を繋ぐと１つの記号に為るかの判定に使う）
	operators: set[str] # 演算子の記号

def grammar_symbols(build_dir: str) -> dict[str, Grammar]:
	"""構築が使った各文法の定義（`grammar-parsers.tsv` の `parser.c` と同じ場所の `grammar.json`）から，固定の綴りの記号と演算子の記号を集める
	文法の定義の大きさ G に対して O(G)
	引数：
		build_dir: 構築先
	戻値：
		文法の名前から文法の事実への表
	送出例外：
		OSError: 一覧又は定義を読めない場合
		json.JSONDecodeError: 定義を読めない場合
	"""
	found: dict[str, Grammar] = {}
	with open(os.path.join(build_dir, "grammar-parsers.tsv"), encoding="utf-8") as src:
		for line in src:
			if not line.strip():
				continue
			name: str
			parser: str
			name, parser = line.rstrip("\r\n").split("\t")
			with open(os.path.join(os.path.dirname(parser), "grammar.json"), encoding="utf-8") as definition:
				rules: dict[str, object] = json.load(definition)["rules"]
			found[name] = Grammar(set(), grammar_operators(rules))
			literals_of(rules, found[name].literals)
	# 文法毎の記号の返戻
	return found

def split_pieces(text: str) -> list[tuple[int, int]]:
	"""自己検査の為に，テキストを識別子・コメント・引用の葉と，記号の１文字ずつの葉に区切る（パーサーが記号を文字毎に分けた読みと同じ区切）
	テキストの長さ L に対して O(L)
	引数：
		text: 区切るテキスト
	戻値：
		葉の始端と終端の並び
	"""
	found: list[tuple[int, int]] = []
	pos: int = 0
	while pos < len(text):
		if text[pos].isspace():
			pos += 1
			continue
		end: int = pos + 1
		closer: str|None = next((close for open_, close in ENCLOSURES if text.startswith(open_, pos)), None)
		if closer is not None:
			found_end: int = text.find(closer, pos + 1)
			end = len(text) if found_end < 0 else found_end + len(closer)
		elif is_word(text[pos]):
			while end < len(text) and is_word(text[end]):
				end += 1
		found.append((pos, end))
		pos = end
	# 葉の範囲の返戻
	return found

class Source(NamedTuple):
	"""原文の葉の読み"""

	text: str # 原文
	pieces: list[tuple[int, int]] # 原文順の葉の範囲（字の位置）
	errors: list[tuple[int, int]] # 最外のエラー領域の範囲
	symbols: set[int] # 演算子の記号の葉（名前の無い葉で，綴りが文法の演算子の記号の物）の添字

def compare(source: Source, output: tuple[str, list[tuple[int, int]]], literals: set[str]) -> str|None:
	"""保護領域の原文と，保護領域と外側の隣のトークンの境界が出力に残るかを確かめる
	保護領域はエラー領域と，其れに接する演算子の記号（整形仕様 5.4）で，前のエラー領域より後の出力から，同じトークンの並びと同じ原文（空白を含む）の範囲を探す
	範囲の前後の隣のトークンが同じで，原文で同じ行の境界が出力で別の行に為らない事を求める
	境界の密着と分離の変化は，隣と端の葉を繋ぐと文法の記号に為る組（トークンの結合・分割）だけを違反とし，其の他の空白の変化は保護領域の外の整形として許す（整形仕様 5.4 の表の２行目）
	演算子の記号を端に持つ範囲は，記号の外側の空白も原文と同じ事を求める
	前のエラー領域の後に接する演算子の記号は次のエラー領域の前にも接し得る為，次の探索は前の範囲のエラー領域の後から始める
	葉の数 N・エラー領域の数 E・範囲の葉の数 K に対して O(E N K)
	引数：
		source: 原文の葉の読み
		output: 出力と其の葉の範囲
		literals: 文法の固定の綴りの記号
	戻値：
		違反の種類（違反が無ければ `None`）
	"""
	text: str = source.text
	pieces: list[tuple[int, int]] = source.pieces
	result: str
	found: list[tuple[int, int]]
	result, found = output
	words: list[str] = [result[start:end] for start, end in found]
	cursor: int = 0
	for start, end in source.errors:
		inside: list[int] = [idx for idx, (left, right) in enumerate(pieces) if start <= left and right <= end]
		if not inside:
			continue
		first: int = inside[0] - 1 if inside[0] - 1 in source.symbols else inside[0]
		last: int = inside[-1] + 1 if inside[-1] + 1 in source.symbols else inside[-1]
		span: list[str] = [text[left:right] for left, right in pieces[first:last + 1]]
		zone: str = text[pieces[first][0]:pieces[last][1]]
		matched: int|None = None
		for at in range(cursor, len(found) - len(span) + 1):
			tail: int = at + len(span) - 1
			if words[at:tail + 1] != span or result[found[at][0]:found[tail][1]] != zone:
				continue
			# 前後の隣のトークンと境界
			edges: list[bool] = []
			for (
				near,
				inner,
				out_near,
				out_inner,
				is_operator
			) in (first - 1, first, at - 1, at, first < inside[0]), (last + 1, last, tail + 1, tail, last > inside[-1]):
				if near < 0 or near >= len(pieces):
					edges.append(out_near < 0 or out_near >= len(found))
					continue
				if out_near < 0 or out_near >= len(found) or words[out_near] != text[pieces[near][0]:pieces[near][1]]:
					edges.append(False)
					continue
				left, right = sorted((near, inner))
				out_left, out_right = sorted((out_near, out_inner))
				gap: str = text[pieces[left][1]:pieces[right][0]]
				out_gap: str = result[found[out_left][1]:found[out_right][0]]
				is_fusible: bool = text[pieces[left][0]:pieces[left][1]] + text[pieces[right][0]:pieces[right][1]] in literals
				edges.append(
					(not is_fusible or (gap == "") == (out_gap == "")) and not ("\n" not in gap and "\n" in out_gap) and
					(not is_operator or gap == out_gap)
				)
			if all(edges):
				matched = at
				break
		if matched is None:
			# 保護領域又は其の境界を変えた違反の返戻
			return "zone"
		cursor = matched + inside[-1] - first + 1
	# 違反が無い事の返戻
	return None

def read_pieces(dumpast: str, text: str, ext: str, operators: set[str]) -> Source:
	"""テキストを `dumpast` で解析し，其の行から原文の葉の読みを求める
	テキストの長さ L・パーサーの実行時間 T に対して O(L + T)
	引数：
		dumpast: 構文木を出力するプログラム
		text: 解析するテキスト
		ext: 言語の拡張子
		operators: 文法の演算子の記号
	戻値：
		原文の葉の読み
	送出例外：
		OSError: 子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: 子プロセスが制限時間内に完了しない場合
		RuntimeError: 解析が失敗した場合
	"""
	result: subprocess.CompletedProcess[bytes] = (
		subprocess.run([dumpast, "--spans", "-", ext], input=text.encode(), capture_output=True, timeout=30, check=False)
	)
	if result.returncode:
		raise RuntimeError(f"dumpast failed ext={ext}: {result.stderr.decode(errors='replace')}")
	# 解析した行からの読みの返戻
	return parse_rows([json.loads(line) for line in result.stdout.decode().splitlines() if line.strip()], text, operators)

def parse_rows(rows: list[list[object]], text: str, operators: set[str]) -> Source:
	"""`dumpast --spans` の行（深さ・名前の有無・型・始端・終端・場の名前）から，葉（葉に入らない空白以外の原文を空白で区切った物を含む），最外のエラー領域，演算子の記号を求める
	テキストの長さ L・行の数 R に対して O(L + R)
	引数：
		rows: 構文木の行（位置はバイト）
		text: 解析したテキスト
		operators: 文法の演算子の記号
	戻値：
		原文の葉の読み
	"""
	# バイトの位置から字の位置への表
	offsets: list[int] = [0] * (len(text.encode()) + 1)
	position: int = 0
	for idx, char in enumerate(text):
		size: int = len(char.encode())
		for step in range(size):
			offsets[position + step] = idx
		position += size
	offsets[position] = len(text)
	leaves: list[tuple[int, int]] = []
	anonymous: set[tuple[int, int]] = set()
	errors: list[tuple[int, int]] = []
	error_depth: int|None = None
	for idx, row in enumerate(rows):
		depth: int = int(str(row[0]))
		start: int = offsets[int(str(row[3]))]
		end: int = offsets[int(str(row[4]))]
		if error_depth is not None and depth <= error_depth:
			error_depth = None
		if row[2] == "ERROR" and error_depth is None and end > start:
			error_depth = depth
			errors.append((start, end))
		if (idx + 1 == len(rows) or int(str(rows[idx + 1][0])) <= depth) and end > start:
			leaves.append((start, end))
			if row[1] == "U":
				anonymous.add((start, end))
	# 葉の間に残る空白以外の原文の区切
	pieces: list[tuple[int, int]] = []
	cursor: int = 0
	for start, end in [*leaves, (len(text), len(text))]:
		if start < cursor:
			continue
		for chunk in text[cursor:start].split():
			found: int = text.index(chunk, cursor)
			pieces.append((found, found + len(chunk)))
			cursor = found + len(chunk)
		if end > start:
			pieces.append((start, end))
		cursor = max(cursor, end)
	# 演算子の記号の葉の添字
	index: dict[tuple[int, int], int] = { piece: idx for idx, piece in enumerate(pieces) }
	symbols: set[int] = { index[piece] for piece in anonymous if piece in index and text[piece[0]:piece[1]] in operators }
	# 原文の葉の読みの返戻
	return Source(text, pieces, errors, symbols)

def mutants(statement: tuple[str, ...], inserted: tuple[str, ...]) -> list[tuple[str, int]]:
	"""文の各トークンの間へ１つの記号を差し込み，片側の隣へ密着させた変異の文を作る
	文のトークン数 N・差し込む記号の数 I に対して O(N^2 I)
	引数：
		statement: 正規形のトークンの並びで書いた文
		inserted: 差し込む記号の並び
	戻値：
		重複の無い変異の文と，差し込んだ記号の文の中のトークンの位置の組の並び
	"""
	found: list[tuple[str, int]] = []
	for gap in range(len(statement) + 1):
		for item in inserted:
			for is_glued_right in True, False:
				parts: list[str] = list(statement[:gap]) + [item] + list(statement[gap:])
				text: str = ""
				for idx, part in enumerate(parts):
					# 差し込んだ記号は一方の隣だけに密着させ，其の他の隣接と繋ぐとトークンが変わる隣接は空白１つで区切る
					is_glued: bool = (
						bool(idx) and (idx == gap + 1 and is_glued_right or idx == gap and not is_glued_right) and
						tokens(parts[idx - 1] + part) == [parts[idx - 1], part]
					)
					text += ("" if is_glued or not idx else " ") + part
				if (text, gap) not in found:
					found.append((text, gap))
	# 変異の文の返戻
	return found

def run(binary: str, text: str, lang: str) -> tuple[str, str, int]:
	"""標準入力からテキストを整形する
	フォーマッターの実行時間 T に対して O(T)
	引数：
		binary: フォーマッター
		text: 入力のテキスト
		lang: 対象言語
	戻値：
		出力・標準エラーの診断・終了値
	送出例外：
		OSError: 子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: 子プロセスが制限時間内に完了しない場合
	"""
	result: subprocess.CompletedProcess[bytes] = (
		subprocess.run([binary, "--stdin", "--lang", lang], input=text.encode(), capture_output=True, timeout=30, check=False)
	)
	# 整形結果の返戻
	return result.stdout.decode(errors="replace"), result.stderr.decode(errors="replace"), result.returncode

# 自己検査の原文・保護するエラー領域・記号を最長一致で読むか・出力・違反の種類の組（違反を作った出力と正しい出力の対）
# 保護領域の外のトークンの並べ替え・括弧の除去は判定しない（意味の保存の検査が担う）が，保護領域の隣のトークンを変える物は境界の違反とする
SELF_CASES: tuple[tuple[str, tuple[str, ...], bool, str, str|None], ...] = (
	("box . count ! = box . count", ("! = box . count",), False, "box.count ! = box . count", None),
	("box . count ! = box . count", ("! = box . count",), False, "box.count ! = box.count", "zone"),
	("box . count ! = box . count", ("! = box . count",), False, "box.count != box . count", "zone"),
	("box . count ! = box . count", ("! = box . count",), False, "box.count ! =", "zone"),
	("box . count ! = box . count", ("! = box . count",), False, "! = box . count box.count", "zone"),
	("count ++alpha;", ("alpha",), True, "count ++alpha;", None),
	("count ++alpha;", ("alpha",), True, "count++ alpha;", "zone"),
	("count ++alpha;", ("alpha",), True, "count++alpha;", "zone"),
	("count ++alpha;", ("alpha",), True, "++count alpha;", "zone"),
	("count ++alpha;", ("alpha",), True, "(count++)alpha;", "zone"),
	("x  =  count ++alpha;", ("alpha",), True, "x = count ++alpha;", None),
	("count + += count", ("=",), False, "count + += count", None),
	("count + += count", ("=",), False, "count + + = count", "zone"),
	("box ! = box", ("= box",), False, "box != box", "zone"),
	("x = a ..alpha beta", ("beta",), True, "x = a..alpha beta", None),
	("x = a ..alpha beta", ("beta",), True, "x = a..alpha\n\tbeta", "zone"),
	("x = a ..alpha\nbeta", ("beta",), True, "x = a..alpha\nbeta", None),
	("x  =  (count) + delta beta;", ("beta",), True, "x = count + delta beta;", None),
	("x = (count) + beta;", ("beta",), True, "x = count + beta;", "zone"),
	("alpha ( count ) delta beta;", ("beta",), True, "alpha(count) delta beta;", None),
	("alpha ( count ) delta gamma beta;", ("beta",), True, "alpha ( count delta) gamma beta;", None),
	("alpha ( count ) delta beta;", ("beta",), True, "alpha ( count delta) beta;", "zone"),
	("alpha delta beta;", ("beta",), True, "alpha beta delta;", "zone"),
	("count /* c */ alpha;", ("alpha",), True, "count alpha /* c */;", "zone"),
	("box -= box", ("= box",), False, "box - = box", "zone"),
	("box - = box", ("= box",), False, "box -= box", "zone"),
	("box - = box", ("= box",), False, "box -  = box", None),
	("alpha ( count )! ;", ("!",), False, "alpha ( count )!;", None),
	("count = )count + count", (")count", "count"), False, "count = )count + count", None),
	("count = )count + count", (")count", "count"), False, "count = )count +count", "zone")
)

# 自己検査の文法の記号と演算子の記号
SELF_LITERALS: set[str] = { "+=", "!=", "++", "-=" }
SELF_OPERATORS: set[str] = { "+", "++", "!" }

# 演算子の記号を集める自己検査の文法の定義と，集まる記号（規則の種類の語を空にすると食い違う）
SELF_DEFINITION: dict[str, object] = {
	"rules": {
		"unary_expression":
		{ "type": "SEQ", "members": [{ "type": "STRING", "value": "!" }, { "type": "SYMBOL", "name": "expression" }] },
		"assignment":
		{ "type": "SEQ", "members": [{ "type": "FIELD", "name": "operator", "content": { "type": "STRING", "value": "=" } }] },
		"call": { "type": "SEQ", "members": [{ "type": "STRING", "value": "(" }, { "type": "STRING", "value": ")" }] },
		"binary_literal": { "type": "TOKEN", "content": { "type": "STRING", "value": "_" } }
	}
}

SELF_OPERATOR_SET: set[str] = { "!", "=" }

def self_pieces(text: str, is_merged: bool) -> list[tuple[int, int]]:
	"""自己検査の葉を区切る（記号を最長一致で読むか，パーサーが字毎に分けた読みとするかを選ぶ）
	テキストの長さ L・記号の数 S に対して O(LS)
	引数：
		text: 区切るテキスト
		is_merged: 記号を最長一致で１つの葉に読むか
	戻値：
		葉の始端と終端の並び
	"""
	if not is_merged:
		# 記号を字毎に分けた葉の返戻
		return split_pieces(text)
	found: list[tuple[int, int]] = []
	pos: int = 0
	for token in tokens(text):
		at: int = text.index(token, pos)
		found.append((at, at + len(token)))
		pos = at + len(token)
	# 最長一致の葉の返戻
	return found

def self_check() -> list[str]:
	"""フォーマッターとパーサーに依らず，判定と変異の組立を違反の出力と正しい出力の対で確かめる
	固定の例に対して O(1)
	戻値：
		食違の説明の並び
	"""
	problems: list[str] = []
	for source, zones, is_merged, output, expected in SELF_CASES:
		pieces: list[tuple[int, int]] = self_pieces(source, is_merged)
		# エラー領域は原文の前から順に探す
		errors: list[tuple[int, int]] = []
		for zone in zones:
			at: int = source.index(zone, errors[-1][1] if errors else 0)
			errors.append((at, at + len(zone)))
		read: Source = (
			Source(source, pieces, errors, { idx for idx, (start, end) in enumerate(pieces) if source[start:end] in SELF_OPERATORS })
		)
		if compare(read, (output, self_pieces(output, is_merged)), SELF_LITERALS) != expected:
			problems.append(f"判定: {source!r} -> {output!r}")
	if grammar_operators(SELF_DEFINITION["rules"]) != SELF_OPERATOR_SET: # type: ignore[arg-type]
		problems.append("演算子の記号の収集")
	if tokens("foo ++x;") != ["foo", "++", "x", ";"] or tokens("a /* c */b") != ["a", "/* c */", "b"]:
		problems.append("変異の組立の区切")
	if (
		("count ++alpha ;", 1) not in mutants(("count", "alpha", ";"), ("++",)) or
		("count++ alpha ;", 1) not in mutants(("count", "alpha", ";"), ("++",))
	):
		problems.append("片側へ密着させた変異の組立")
	for lang, (_, statements, inserted) in CASES.items():
		if lang not in GRAMMARS:
			problems.append(f"{lang}: 文法の表に無い言語")
		for statement in statements:
			# 変異の文は元の文へ１つのトークンを足した並びに区切られ，差し込んだ位置に差し込んだ記号が在る
			for text, gap in mutants(statement, inserted):
				if tokens(text) != list(statement[:gap]) + [tokens(text)[gap]] + list(statement[gap:]):
					problems.append(f"{lang}: 繋いだトークンを持つ変異の組立: {text}")
	# 食違の説明の返戻
	return problems

def main() -> int:
	"""変異の入力を整形し，部分整形の保護領域と其の境界の保持を確かめ，違反が有れば非零で終える
	言語・包み・文・変異の組合せの数 F・フォーマッターとパーサーの最大実行時間 T に対して O(FT)
	戻値：
		成功なら０，違反又は失敗が有れば非零の終了値
	送出例外：
		OSError: 子プロセスの起動又は文法の定義の読込が失敗する場合
		subprocess.TimeoutExpired: 子プロセスが制限時間内に完了しない場合
		RuntimeError: 解析が失敗した場合
	"""
	if problems := self_check():
		for problem in problems:
			print(f"FAIL self_check: {problem}", file=sys.stderr)
		# 検査其の物の食違を示す終了値の返戻
		return 1
	binary: str = sys.argv[1] if len(sys.argv) > 1 else "build/shavefmt"
	dumpast: str = os.path.join(os.path.dirname(binary), "dumpast")
	grammars: dict[str, Grammar] = grammar_symbols(os.path.dirname(binary))
	total: int = 0
	partial: int = 0
	failed: int = 0
	for lang, (shape, statements, inserted) in CASES.items():
		ext: str
		grammar: str
		ext, grammar = GRAMMARS[lang]
		for statement in statements:
			for mutant, _ in mutants(statement, inserted):
				text: str = shape.format(mutant)
				total += 1
				output: str
				diagnostics: str
				status: int
				output, diagnostics, status = run(binary, text, lang)
				# 見送の原文返戻と通常の整形は保護領域を持たない
				if status not in (0, 2):
					print(f"FAIL error tokens: {lang}: exit {status}: {text!r}", file=sys.stderr)
					failed += 1
					continue
				if "formatting is partial" not in diagnostics:
					continue
				partial += 1
				source: Source = read_pieces(dumpast, text, ext, grammars[grammar].operators)
				if kind := compare(
					source,
					(output, read_pieces(dumpast, output, ext, grammars[grammar].operators).pieces),
					grammars[grammar].literals
				):
					print(f"FAIL error {kind}: {lang}: {text!r} -> {output!r}", file=sys.stderr)
					failed += 1
	print(f"error tokens: {total} cases, {partial} partial, {failed} failed")
	# 違反が有れば非零の返戻
	return 1 if failed else 0

if __name__ == "__main__":
	sys.exit(main())
