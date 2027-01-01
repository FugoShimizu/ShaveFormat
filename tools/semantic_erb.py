#! /usr/bin/env python3
# ERB のテンプレートを，処理系が変換する Ruby のプログラムの読み毎に照合する（整形仕様 3.1）
# テンプレートの側は地の文・タグの区切・コメントタグの並びを，Ruby の側は変換したプログラムの構造とコメントを照らす
# 変換は標準ライブラリー `erb` のスキャナーとコンパイラー，Action View の変換の定義に従い，処理系を起動せずに求める
from __future__ import annotations

from semantic_core import (
	classify,
	comment_text_key,
	comparison_roots,
	doc_description,
	dump_ast,
	has_error,
	is_comment,
	Node,
	parse_dump,
	partial_structure,
	repair_comparison_source,
	required_breaks,
	ruby_comparison_roots,
	source_leaves
)

from verify_case_variants import comment_pairs

import re

from bisect import bisect_left, bisect_right
from dataclasses import dataclass, field
from typing import Iterator

# 標準ライブラリー `erb` の `trim_mode` の各値（改行の除き方と，行頭の `%` を Ruby の行と読むか）
ERB_TRIM_MODES: tuple[tuple[str, bool], ...] = (
	("", False),
	("-", False),
	("<>", False),
	(">", False),
	("", True),
	("-", True),
	("<>", True),
	(">", True)
)

# 開始の区切の外と中で分ける区切の字（行頭の空白毎除く `<%-` はスキャナー毎に加える）
ERB_OPENERS: str = r"<%%|<%=|<%#|<%"
ERB_CLOSERS: str = r"%%>|%>"

# `trim_mode` 毎の，スキャナーが１度に読むトークンの範囲
ERB_TOKENS: dict[str, re.Pattern[str]] = {
	"": re.compile(rf"(.*?)({ERB_OPENERS}|{ERB_CLOSERS}|\n|\Z)", re.S),
	"-": re.compile(rf"(.*?)(^[ \t]*<%-|<%-|-%>\r?\n|-%>|{ERB_OPENERS}|{ERB_CLOSERS}|\Z)", re.M | re.S),
	"<>": re.compile(rf"(.*?)(%>\r?\n|{ERB_OPENERS}|{ERB_CLOSERS}|\n|\Z)", re.S),
	">": re.compile(rf"(.*?)(%>\r?\n|{ERB_OPENERS}|{ERB_CLOSERS}|\n|\Z)", re.S)
}

# Action View の変換のタグ（種類の記号，中身，終了の区切の前の記号，直後の行の終わり迄の空白）
ACTION_VIEW_TAG: re.Pattern[str] = re.compile(r"<%(={1,2}|-|#|%|\|)?(.*?)([-=])?%>([ \t]*\r?\n)?", re.S)
# Action View が式を括弧で包まず渡す，ブロックを開く中身
ACTION_VIEW_BLOCK: re.Pattern[str] = re.compile(r"((\s|\))do|\{)(\s*\|[^|]*\|)?\s*\Z")
# Action View が変換の前に除く，先頭のエンコーディング宣言のタグ
ACTION_VIEW_ENCODING: re.Pattern[str] = re.compile(r"<%#(.*coding[:=]\s*\S+[ \t]*)(-?)%>[ \t]*")
# 標準ライブラリー `erb` が宣言を読む，テンプレートの先頭に続くコメントタグと `%#` の行
ERB_MAGIC_COMMENT: re.Pattern[str] = re.compile(r"^%#(.*)\n|<%#(.*)%>", re.M)

def erb_words(text: str) -> str:
	"""地の文の字を，文字列リテラルの正規化・エスケープの対象に為らない字の並びへ１対１に対応付ける
	本文の文字数 B に対して O(B)
	引数：
		text: 地の文
	戻値：
		英数字は其の儘，其の他はコードポイントで表した並び
	"""
	# 続けた本文の並びが，並びを続けた物と等しい対応の返戻
	return "".join(char if char.isascii() and char.isalnum() else f"_{ord(char):x}_" for char in text)

@dataclass
class ErbProgram:
	"""１つの読みで変換した Ruby のプログラムと，テンプレートの区切の並び
	処理系は変換したプログラムをメソッドの本体として読む（整形仕様 3.1）
	"""

	text: str = "def erb_template\n"
	# 出力する地の文の命令の範囲と，字を符号で表した本文
	puts: list[tuple[int, int, str]] = field(default_factory=list)
	# コード・式のタグの，原文の開始の区切の位置とプログラムの中の中身の範囲
	tags: list[tuple[int, int, int]] = field(default_factory=list)
	# コード・式のタグの中身の，原文の中の始まり
	origins: list[int] = field(default_factory=list)
	# Ruby が読むプログラムの終わりの後の，原文の儘のデータ
	data: str = ""
	# 地の文・タグ・コメントタグ・`%` の行の並び（種類，開始の区切，終了の区切，本文の行）
	outline: list[tuple[str, str, str, tuple[str, ...]]] = field(default_factory=list)
	# 内容を持つコメントタグの，正規化の前の中身
	comments: list[str] = field(default_factory=list)
	is_line_start: bool = True

	@staticmethod
	def comment_lines(content: str) -> tuple[str, ...]:
		"""コメントタグの中身を，継続行の記号を除いて論理行へ読む（整形仕様 8.3, 8.5.2 の囲形式）
		中身の文字数 B に対して O(B)
		引数：
			content: 開始の区切と終了の区切の間
		戻値：
			正規化した論理行
		"""
		# 継続行の `*` を除いた本文の論理行の返戻
		return doc_description(re.sub(r"(?<=\n)[ \t]*\*(?=\s|\Z)", "", content), is_document=False)

	def push(self: ErbProgram, command: str) -> int:
		"""標準のコンパイラーと同じく，同じ行の命令を `; ` で繋げて加える
		命令の文字数 B に対して O(B)
		引数：
			self: 変換したプログラム
			command: 命令
		戻値：
			プログラムの中の命令の始まり
		"""
		# 同じ行の前の命令との区切
		self.text += command if self.is_line_start else "; " + command
		self.is_line_start = False
		# 命令の始まりの返戻
		return len(self.text) - len(command)

	def comment(self: ErbProgram, opener: str, closer: str, content: str) -> None:
		"""コメントタグを区切の並びへ加える
		中身の文字数 B に対して O(B)
		引数：
			self: 変換したプログラム
			opener: 開始の区切
			closer: 終了の区切
			content: コメントタグの中身
		"""
		# 論理行と，内容を持つ物の中身の記録
		lines: tuple[str, ...] = self.comment_lines(content)
		self.outline.append(("comment", opener, closer, lines))
		if lines:
			self.comments.append(content)
		# 終了
		return

	def put(self: ErbProgram, content: str) -> None:
		"""地の文を出力する命令を加える
		本文の改行の数だけ命令の後に改行を置き，行番号を保つ標準のコンパイラーの形とする
		本文の文字数 B に対して O(B)
		引数：
			self: 変換したプログラム
			content: 出力する本文
		"""
		# 命令と改行の追加
		words: str = erb_words(content)
		self.puts.append((self.push(f'_erbout.<< "{words}".freeze'), len(self.text), words))
		self.text += "\n" * content.count("\n")
		# 終了
		return

	def end_line(self: ErbProgram) -> None:
		"""プログラムの行を終える
		O(1)
		引数：
			self: 変換したプログラム
		"""
		# 次の命令を始める行の追加
		self.text += "\n"
		self.is_line_start = True
		# 終了
		return

def erb_encoding(source: str) -> str:
	"""標準ライブラリー `erb` がテンプレートの先頭に続くコメントから読む，エンコーディング宣言の値を求める（整形仕様 5.1.2）
	先頭のコメントの長さ L に対して O(L)
	引数：
		source: テンプレート（バイト列の照合では１バイトを１文字とした本文）
	戻値：
		最後に読むエンコーディングの名前（宣言が無ければ空）
	"""
	# 先頭に続くコメントの宣言の照合
	name: str = ""
	position: int = 0
	while match := ERB_MAGIC_COMMENT.match(source, position):
		comment: str = match[2] if match[1] is None else match[1]
		if marker := re.search(r"-\*-\s*([^\s].*?)\s*-\*-$", comment, re.A):
			comment = marker[1]
		if declaration := re.search(r"coding\s*[=:]\s*([\w\-]+)", comment, re.A):
			name = re.sub(r"(?i)-(?:mac|dos|unix)", "", declaration[1], count=1)
		position = match.end()
	# 宣言の値の返戻
	return name

def erb_encodings(source: str) -> tuple[str, str]:
	"""ERB の各読みの処理系が読むエンコーディング宣言の値を求める（整形仕様 3.1, 5.1.2）
	宣言の値・位置・字形・区切は処理系毎の定義で読み，コメントの本文の正規化（整形仕様 8.3）で揃えない
	先頭の行とコメントの長さ L に対して O(L)
	引数：
		source: テンプレート
	戻値：
		標準ライブラリー `erb` と Action View の読む値（宣言が無ければ空）
	"""
	# 処理系毎の宣言の読み
	declaration: re.Match[str]|None = re.match(r"<%#.*coding[:=]\s*(\S+?)[ \t]*-?%>", source, re.A)
	# 宣言の値の返戻
	return erb_encoding(source), declaration[1] if declaration else ""

@dataclass
class ErbScanner:
	"""標準ライブラリー `erb` が１つの `trim_mode` でテンプレートを読む走査の状態と，変換したプログラム"""

	source: str # テンプレート
	trim: str # 改行の除き方
	program: ErbProgram = field(default_factory=ErbProgram)
	opener: str = "" # 読んで居るタグの開始の区切（タグの外では空）
	raw_opener: str = "" # 開始の区切の原文
	opened: int = 0 # 開始の区切の位置
	content: str = "" # 溜めた本文
	text_start: int = 0 # 並びへ未だ加えて居ない地の文の始まり

	def flush(self: ErbScanner) -> None:
		"""溜めた地の文を出力する命令へ変える
		本文の文字数 B に対して O(B)
		引数：
			self: 走査の状態
		"""
		# 空でない本文の出力
		if self.content:
			self.program.put(self.content)
		self.content = ""
		# 終了
		return

	def feed(self: ErbScanner, token: str, start: int, end: int) -> None:
		"""スキャナーの１つのトークンを，コンパイラーと同じ規則で命令へ変える
		トークンの文字数 B に対して O(B)
		引数：
			self: 走査の状態
			token: スキャナーが渡すトークン
			start: 原文の中のトークンの始まり
			end: 原文の中のトークンの終わり
		"""
		# トークンの種類毎の変換
		if not token:
			# 空のトークンを読まない事の終了
			return
		if not self.opener:
			if token in ("<%", "<%=", "<%#"):
				self.opener, self.raw_opener = token, self.source[start:end].lstrip(" \t")
				self.opened = end - len(self.raw_opener)
				self.program.outline.append(("text", "", "", (self.source[self.text_start:self.opened],)))
				self.flush()
			elif token == "\n":
				self.content += token
				self.flush()
			else:
				self.content += "<%" if token == "<%%" else token
			# 地の文のトークンの終了
			return
		if token != "%>":
			self.content += "%>" if token == "%%>" else token
			# タグの中のトークンの終了
			return
		raw_closer: str = self.source[start:end].rstrip("\r\n")
		self.text_start = start + len(raw_closer)
		if self.opener == "<%#":
			self.program.comment(self.raw_opener, raw_closer, self.content)
			self.program.push("\n" * self.content.count("\n"))
		else:
			self.program.outline.append(("tag", self.raw_opener, raw_closer, ()))
			is_line_ended: bool = self.opener == "<%" and self.content.endswith("\n")
			prefix: str = "" if self.opener == "<%" else "_erbout.<<(("
			body: str = re.sub(r"\r?\n\Z", "", self.content) if is_line_ended else self.content
			begin: int = self.program.push(prefix + body + ("" if self.opener == "<%" else ").to_s)")) + len(prefix)
			self.program.tags.append((self.opened, begin, begin + len(body)))
			self.program.origins.append(self.opened + len(self.raw_opener))
			if is_line_ended:
				self.program.end_line()
		self.opener, self.content = "", ""
		# タグの終了
		return

	def scan(self: ErbScanner, text: str, offset: int) -> None:
		"""改行を１つのトークンと読むスキャナーで，原文又は其の１行を読む
		文字数 B に対して O(B)
		引数：
			self: 走査の状態
			text: 読む範囲
			offset: 原文の中の範囲の始まり
		"""
		# トークン毎の読取
		head: str = ""
		for match in ERB_TOKENS[self.trim].finditer(text):
			for group in 1, 2:
				token: str = match[group]
				start, end = offset + match.start(group), offset + match.end(group)
				if not token:
					continue
				head = head or token
				if self.trim == "-":
					if not self.opener and re.search(r"[ \t]*<%-", token):
						self.feed("<%", start, end)
					elif self.opener and token.startswith("-%>"):
						self.feed("%>", start, end)
						if token.endswith("\n"):
							self.program.end_line()
					else:
						self.feed(token, start, end)
				elif self.trim and re.fullmatch(r"%>\r?\n", token):
					self.feed("%>", start, end)
					if self.trim == ">" or head in ("<%", "<%=", "<%#"):
						self.program.end_line()
					else:
						self.feed("\n", end - 1, end)
					head = ""
				else:
					self.feed(token, start, end)
					head = "" if token == "\n" else head
		# 終了
		return

def erb_program(source: str, trim: str, is_percent: bool) -> ErbProgram:
	"""標準ライブラリー `erb` が１つの `trim_mode` で変換する Ruby のプログラムを求める
	原文の文字数 B に対して O(B)
	引数：
		source: テンプレート
		trim: 改行の除き方
		is_percent: 行頭の `%` を Ruby の行と読むか
	戻値：
		変換したプログラムとテンプレートの区切の並び
	"""
	# 改行の除き方毎の走査
	scanner: ErbScanner = ErbScanner(source, trim)
	program: ErbProgram = scanner.program
	if is_percent:
		for line in re.finditer(r"[^\n]*\n|[^\n]+", source):
			text: str = line[0]
			if scanner.opener or not text.startswith("%"):
				scanner.scan(text, line.start())
			elif text.startswith("%%"):
				scanner.scan(text[1:], line.start() + 1)
			else:
				# Ruby の行の前の地の文と，Ruby の行
				scanner.flush()
				program.outline.extend([("text", "", "", (source[scanner.text_start:line.start()],)), ("line", "", "", ())])
				scanner.text_start = line.end()
				program.push(re.sub(r"(?:\r\n|\n|\r)\Z", "", text[1:]))
				program.end_line()
	elif not trim or trim == "-":
		# 開始の区切の外と中で別のトークンを読むスキャナー（読む位置を行頭と見て，前の空白毎 `<%-` を読む）
		position: int = 0
		outside: re.Pattern[str] = (
			re.compile(rf"(.*?)(^[ \t]*<%-|<%-|{ERB_OPENERS}|\Z)", re.M | re.S) if trim else re.compile(r"(.*?)(<%[%=#]?|\Z)", re.S)
		)
		inside: re.Pattern[str] = re.compile(rf"(.*?)(-%>|{ERB_CLOSERS}|\Z)" if trim else r"(.*?)(%%?>|\Z)", re.S)
		head: re.Pattern[str] = re.compile(r"()([ \t]*<%-)")
		while position < len(source):
			match: re.Match[str] = (
				trim and not scanner.opener and head.match(source, position) or (inside if scanner.opener else outside).match(source, position)
			)
			position = match.end()
			scanner.feed(match[1], match.start(1), match.end(1))
			token: str = match[2]
			if trim and token.endswith("<%-"):
				scanner.feed("<%", match.start(2), match.end(2))
			elif token == "-%>":
				scanner.feed("%>", match.start(2), match.end(2))
				if line_end := re.compile(r"\r?\n|\Z").match(source, position):
					position = line_end.end()
					program.end_line()
			else:
				scanner.feed(token, match.start(2), match.end(2))
	else:
		scanner.scan(source, 0)
	# 閉じないタグの中身は地の文として出力される
	program.outline.append(
		("text" if not scanner.opener else "rest", "", "", (source[scanner.opened if scanner.opener else scanner.text_start:],))
	)
	scanner.flush()
	program.push("_erbout")
	program.text += "\nend"
	split_data(program, source)
	# 変換したプログラムの返戻
	return program

def split_data(program: ErbProgram, source: str) -> None:
	"""プログラムの独りの行の `__END__` から後を，コードとして解析しないデータとして切り離す（整形仕様 5.6）
	文字列・ヒアドキュメント・コメントの中の同じ字の行は，独立した語と読まれない事で見分ける
	プログラムの解析の費用 P・原文の文字数 B に対して O(P+B)
	引数：
		program: 変換したプログラム
		source: テンプレート
	"""
	# プログラムを終えるマーカーの検索
	marker: re.Pattern[str] = re.compile(r"^__END__(?=\r?\n)", re.M)
	if marker.search(program.text) is None:
		# データの無い事の終了
		return
	cut: int|None = next(
		(
			start for node, start, _ in source_leaves(parse_ruby(program.text)) if node.type == "identifier" and
			marker.match(program.text, start) is not None
		),
		None
	)
	if cut is None:
		# 文字列等の中だけに在る事の終了
		return
	program.data = program.text[cut:]
	idx: int = bisect_right([begin for _, begin, _ in program.tags], cut) - 1
	if idx > -1 and cut <= program.tags[idx][2]:
		# タグの中のマーカーは，コメントタグも照らす為に原文で比べる（タグの中の `%>` は，原文の `%%>` である）
		code: str = program.text[program.tags[idx][1]:cut]
		program.data = source[program.origins[idx] + len(code) + code.count("%>"):]
	program.text = program.text[:cut] + "\nend"
	# 終了
	return

@dataclass
class ActionViewWriter:
	"""Action View の変換の命令を加えるプログラムと，出力を遅らせた改行"""

	program: ErbProgram = field(default_factory=ErbProgram)
	pending: int = 0 # 出力を遅らせた改行の数

	def emit(self: ActionViewWriter, text: str) -> None:
		"""地の文を出力する命令を加える
		本文の中の改行を，プログラムの中でも改行の儘とする
		本文の文字数 B に対して O(B)
		引数：
			self: 命令を加える先
			text: 出力する本文
		"""
		# 命令の追加
		words: str = "\n".join(map(erb_words, text.split("\n")))
		start: int = len(self.program.text) + 1
		self.program.text += f" @output_buffer.safe_append='{words}'.freeze;"
		self.program.puts.append((start, len(self.program.text), words))
		# 終了
		return

	def add_text(self: ActionViewWriter, text: str) -> None:
		"""改行だけの地の文を次の命令迄遅らせて，地の文を加える
		本文の文字数 B に対して O(B)
		引数：
			self: 命令を加える先
			text: 地の文
		"""
		# 遅らせた改行を前に付けた出力
		if text == "\n":
			self.pending += 1
		elif text:
			self.emit("\n" * self.pending + text)
			self.pending = 0
		# 終了
		return

	def flush(self: ActionViewWriter) -> None:
		"""遅らせた改行を出力する
		改行の数 N に対して O(N)
		引数：
			self: 命令を加える先
		"""
		# 改行の出力
		if self.pending:
			self.emit("\n" * self.pending)
		self.pending = 0
		# 終了
		return

	def add_code(self: ActionViewWriter, opened: int, prefix: str, code: str, suffix: str) -> None:
		"""コードの命令を加える
		中身の文字数 B に対して O(B)
		引数：
			self: 命令を加える先
			opened: 原文の開始の区切の位置
			prefix: 中身の前に残す空白
			code: 中身
			suffix: 中身の後に残す空白と改行
		"""
		# 遅らせた改行の出力とコードの追加
		self.flush()
		whole: str = prefix + code + suffix
		self.program.tags.append((opened, len(self.program.text) + len(prefix), len(self.program.text) + len(prefix) + len(code)))
		self.program.text += whole if whole.endswith("\n") else whole + ";"
		# 終了
		return

def action_view_program(source: str, is_trimmed: bool) -> ErbProgram|None:
	"""Rails の Action View が `erb_trim_mode` の１つの値で変換する Ruby のプログラムを求める
	原文の文字数 B に対して O(B)
	引数：
		source: テンプレート
		is_trimmed: コード・コメントのタグだけの行の前後の空白と改行を除くか（`erb_trim_mode` が `-` か）
	戻値：
		変換したプログラムとテンプレートの区切の並び
		変換が失敗するタグを持つ場合は `None`
	"""
	# 先頭のエンコーディング宣言の読取
	writer: ActionViewWriter = ActionViewWriter()
	program: ErbProgram = writer.program
	position: int = 0
	if declaration := ACTION_VIEW_ENCODING.match(source):
		position = declaration.end()
		program.comment("<%#", declaration[2] + "%>", declaration[1])
	text_start: int = position
	is_line_head: bool = True
	for match in ACTION_VIEW_TAG.finditer(source, position):
		kind, code, tail, rest = match[1] or "", match[2], match[3] or "", match[4] or ""
		text: str = source[position:match.start()]
		position = match.end()
		if kind == "|":
			# 変換が失敗する事の返戻
			return None
		lead: str|None = None
		if not kind.startswith("="):
			line_head: int = text.rfind("\n") + 1
			if (line_head or is_line_head) and not text[line_head:].strip(" \t"):
				text, lead = text[:line_head], text[line_head:]
		is_line_head = bool(rest)
		writer.add_text(text)
		if kind != "%":
			closer: str = tail + "%>"
			program.outline.append(("text", "", "", (source[text_start:match.start()],)))
			text_start = match.end() - len(rest)
			if kind == "#":
				program.comment("<%#", closer, code)
			else:
				program.outline.append(("tag", "<%" + kind, closer, ()))
		if kind.startswith("="):
			writer.flush()
			is_block: bool = ACTION_VIEW_BLOCK.search(code) is not None
			program.text += " @output_buffer." + ("safe_expr_append" if kind == "==" else "append") + "=" + (" " if is_block else "(")
			program.tags.append((match.start(), len(program.text), len(program.text) + len(code)))
			program.text += code + (";" if is_block else ");")
			writer.add_text("" if tail else rest)
		elif kind == "%":
			writer.add_text((lead or "") + "<%" + code + tail + "%>" + rest)
		else:
			is_alone: bool = is_trimmed and lead is not None and bool(rest)
			body: str = "\n" * (code.count("\n") + bool(rest)) if kind == "#" else code
			if not is_alone:
				writer.add_text(lead or "")
			writer.add_code(match.start(), lead if is_alone and kind != "#" else "", body, rest if is_alone and kind != "#" else "")
			if kind == "#":
				program.tags.pop()
			if not is_alone:
				writer.add_text(rest)
	program.outline.append(("text", "", "", (source[text_start:],)))
	writer.add_text(source[position:])
	program.text += "" if program.text.endswith("\n") else "\n"
	writer.flush()
	program.text += "@output_buffer\nend"
	# 変換したプログラムの返戻
	return program

def parse_ruby(text: str) -> list[Node]:
	"""変換したプログラムを Ruby として解析する
	プログラムの文字数 B・パーサーの実行時間 T に対して O(B+T)
	引数：
		text: プログラム
	戻値：
		構文木
	"""
	# 構文木の返戻
	return parse_dump(dump_ast(text, "rb"), text)

def is_ruby_readable(roots: list[Node]) -> bool:
	"""変換したプログラムを Ruby の構文として読めるかを調べる
	ノード数 N・比較用の読直の費用 P に対して O(N+P)
	引数：
		roots: プログラムの構文木
	戻値：
		エラーを持たなければ真
	"""
	# 比較用に読み直した木のエラーの有無の返戻
	return not has_error(repair_comparison_source("ruby", comparison_roots("ruby", ruby_comparison_roots(roots))))

def erb_outline(
	program: ErbProgram,
	divisible: tuple[tuple[str, ...], ...] = ()
) -> tuple[list[tuple[str, str, str, tuple[str, ...]]], list[tuple[int, int]], list[str]]:
	"""テンプレートの区切の並びを，内容の無いコメントタグを除いて前後の地の文を繋げた並びと，除いたタグの位置と，コメントタグの中身へ分ける
	入力の１つのコメントタグを文毎に分け，隙間無く並べた候補のコメントタグ（整形仕様 8.5.2, 8.5.5）は，１つに纏めて読む
	並びの長さ N・地の文とコメントタグの文字数 B に対して O(N+B)
	引数：
		program: 変換したプログラム
		divisible: 候補の並びの番号毎の，文毎に分け得る入力のコメントタグの論理行（其の他は空）
	戻値：
		内容を持つ区切の並び，除いたタグ毎の，並びの中の地の文の番号と其の中の位置，内容を持つコメントタグの中身
	"""
	# 地の文の連結と，文毎に分けたコメントタグの纏め
	items: list[tuple[str, str, str, tuple[str, ...]]] = [("text", "", "", ("",))]
	blanks: list[tuple[int, int]] = []
	contents: list[str] = []
	sources: Iterator[str] = iter(program.comments)
	for item in program.outline:
		if item[0] == "comment" and not item[3]:
			blanks.append((len(items) - 1, len(items[-1][3][0])))
			continue
		if item[0] == "text":
			items[-1] = "text", "", "", (items[-1][3][0] + item[3][0],)
			continue
		if item[0] == "comment":
			contents.append(next(sources))
			whole: tuple[str, ...] = divisible[len(items) - 2] if 1 < len(items) < len(divisible) + 2 else ()
			if (
				whole and items[-2][:3] == item[:3] and items[-1][3] == ("",) and blanks[-1:] != [(len(items) - 1, 0)] and
				(joined := items[-2][3] + item[3]) == whole[:len(joined)]
			):
				items[-2] = *item[:3], joined
				contents[-2:] = [" ".join(contents[-2:])]
				continue
		items.extend([item, ("text", "", "", ("",))])
	# 並びと除いたタグの位置とコメントタグの中身の返戻
	return items, blanks, contents

def is_widened(candidate: str, is_shared: bool) -> bool:
	"""半角の字だけのコメントタグの本文の候補が，全角に為り得ない字を全角へ換えて居るかを返す（整形仕様 8.3.3）
	他のコメントタグが全角の字を持つ時は，本文の中に対の無い括弧だけが，他の本文の括弧と対応し，其の内側の字で全角に為り得る
	候補の文字数 B に対して O(B)
	引数：
		candidate: 候補の本文
		is_shared: 他のコメントタグが全角の字を持つか
	戻値：
		全角に為り得ない字を全角へ換えて居れば真
	"""
	# 本文の中で対応した括弧（片側だけを全角へ換えた対を含む）の位置
	narrowed: str = candidate.translate(str.maketrans("（）［］｛｝＜＞", "()[]{}<>"))
	paired: set[int] = set().union(*comment_pairs(candidate), *comment_pairs(narrowed))
	# 全角の字の有無の返戻
	return any(
		not char.isascii() and (not is_shared or char not in "（）［］｛｝＜＞" or idx in paired) for idx, char in enumerate(candidate)
	)

def erb_template_problem(before: ErbProgram, after: ErbProgram) -> str:
	"""地の文の字，タグの区切の数・順，コメントタグの位置と本文を照合する（整形仕様 5.6, 8.6）
	内容の無いコメントタグは，前後の地の文の字を変えずに除ける
	並びの長さ N・地の文とコメントタグの文字数 B に対して O(N+B)
	引数：
		before: 入力の変換したプログラム
		after: 候補の変換したプログラム
	戻値：
		保持違反の種類，保存時は空文字列
	"""
	if before.data != after.data:
		# プログラムの終わりの後のデータの変更の返戻
		return "内容破壊"
	# 内容を持つ区切の並びの照合
	items, blanks, contents = erb_outline(before)
	sources: Iterator[str] = iter(contents)
	# 改行を含むコメントタグの論理行は，タグを分けずに継続行とする（整形仕様 8.5.2）
	divisible: tuple[tuple[str, ...], ...] = (
		tuple(item[3] if item[0] == "comment" and "\n" not in next(sources) else () for item in items)
	)
	candidates, candidate_blanks, candidate_contents = erb_outline(after, divisible)
	if [item[:3] for item in items] != [item[:3] for item in candidates]:
		# タグの区切の数・順・種類の変更の返戻
		return "区切破壊"
	for item, candidate in zip(items, candidates):
		if item[3] != candidate[3]:
			# コメントタグの本文又は地の文の変更の返戻
			return "コメント破壊" if item[0] == "comment" else "地の文破壊"
	is_shared: bool = any(not content.isascii() for content in contents)
	# 半角の字だけの本文は，区切・括弧・連結記号の何れも半角の儘とし（整形仕様 8.3），候補の内容の無いコメントタグは，入力の同じ位置のタグに対応する（同じ位置の物は入力の数以下）
	if (
		any(content.isascii() and is_widened(candidate, is_shared) for content, candidate in zip(contents, candidate_contents)) or
		any(candidate_blanks.count(position) > blanks.count(position) for position in candidate_blanks)
	):
		# 半角の字だけの本文の字を全角へ変えた候補と，入力に無いコメントタグを加えた候補の返戻
		return "コメント破壊"
	# 保存の返戻
	return ""

def tag_comments(program: ErbProgram, roots: list[Node]) -> dict[int, list[Node]]:
	"""コード・式のタグ毎の，其の中から始まる Ruby のコメントを求める
	コメント数 C・タグの数 T・ノード数 N に対して O(N+C log(T+1))
	引数：
		program: 変換したプログラム
		roots: プログラムの構文木
	戻値：
		タグの番号毎の，原文の順のコメント
	"""
	# コメントの始まりを含むタグの検索
	ends: list[int] = [end for _, _, end in program.tags]
	found: dict[int, list[Node]] = {}
	for node, start, _ in source_leaves(roots):
		if is_comment(node.type):
			idx: int = bisect_left(ends, start + 1)
			if idx < len(ends) and program.tags[idx][1] <= start:
				found.setdefault(idx, []).append(node)
	# タグ毎のコメントの返戻
	return found

def dropped_comments(
	before: tuple[ErbProgram, list[Node]],
	after: tuple[ErbProgram, list[Node]]
) -> tuple[dict[tuple[int, int], tuple[int, int]], set[tuple[int, int]]]:
	"""候補のタグに無いコメントの範囲と，其の内の置ける位置の無い物を求める（整形仕様 8.5.3, 8.6）
	タグの中の配置はコメントの有無に依らない（整形仕様 2.2）為，必ず改行する境界（整形仕様 7.2.1）を持たず中身が１行の候補のタグには，独立したコメントの行が無い
	行末コメントのアンカーの行の行末は終了の区切の前で，同じ行に後の命令が続く変換では其の命令をコメントへ取り込む為に置けない
	コメント数 C・タグの数 T・プログラムの文字数 B に対して O(C log(T+1)+B)
	引数：
		before: 入力の変換したプログラムと構文木
		after: 候補の変換したプログラムと構文木
	戻値：
		入力のタグの位置と其の中の位置をキーとする，候補に無いコメントの範囲と，置ける位置の無いコメントのキー
	"""
	# タグ毎のコメントの対応付
	program, roots = before
	candidate, candidate_roots = after
	missing: dict[tuple[int, int], tuple[int, int]] = {}
	unplaceable: set[tuple[int, int]] = set()
	kept: dict[int, list[Node]] = tag_comments(candidate, candidate_roots)
	# 前後の葉が同じタグの中に在る，必ず改行する境界を持つ候補のタグ
	begins: list[int] = [begin for _, begin, _ in candidate.tags]
	broken: set[int] = {
		tag for left, right in required_breaks("ruby", candidate_roots) if (tag := bisect_right(begins, right.start) - 1) > -1 and
		right.start < candidate.tags[tag][2] and (left is None or left.start >= begins[tag])
	}
	for idx, comments in tag_comments(program, roots).items():
		opened, begin, _ = program.tags[idx]
		_, candidate_begin, candidate_end = candidate.tags[idx]
		body: str = candidate.text[candidate_begin:candidate_end]
		keys: list[str] = [comment_text_key(node.text) for node in kept.get(idx, [])]
		is_followed: bool = bool(candidate.text[candidate_end:].split("\n", 1)[0].strip("; "))
		for comment in comments:
			if keys and comment_text_key(comment.text) == keys[0]:
				keys.pop(0)
				continue
			# 改行の在るタグ・必ず改行する境界を持つタグ・コードの無いタグのコメントは除ける物でない
			if "\n" in body or not body.strip() or idx in broken:
				continue
			key: tuple[int, int] = opened, comment.start - begin
			missing[key] = comment.start, comment.end
			if is_followed or not program.text[max(begin, program.text.rfind("\n", 0, comment.start) + 1):comment.start].strip():
				unplaceable.add(key)
	# 候補に無いコメントと置ける位置の無いコメントの返戻
	return missing, unplaceable

def leading_separators(program: ErbProgram) -> list[tuple[int, int]]:
	"""タグの中の頭の区切 `;` と其の前の空白の範囲を求める
	頭の区切は空文で（整形仕様 6.2），除くと其の前のコードは開始の区切だけに為り，其の行末コメントは開始の区切の行に在る（整形仕様 8.1.1, 8.5.3）
	タグの数 T・頭の空白と区切の文字数 B に対して O(T+B)
	引数：
		program: 変換したプログラム
	戻値：
		空白と区切の範囲
	"""
	# タグ毎の頭の空白と区切の返戻
	return [
		(begin, begin + match.end()) for _, begin, end in program.tags if (
			match := re.match(r"[;\s]*;", program.text[begin:end])
		) is not None
	]

def trailing_separators(program: ErbProgram, roots: list[Node]) -> list[tuple[int, int]]:
	"""タグの中の，同じ行の前のコードと行末コメントの間に在る区切 `;` の範囲を求める
	行の終わりが文を終える為に区切は空文で（整形仕様 6.2），除いてもコメントは前のコードの行の行末に在る（整形仕様 8.1.1, 8.5.3）
	変換が次の行の頭に加える `;` を，此の区切の対応先と読ませない
	コメント数 C・行の文字数 B に対して O(CB)
	引数：
		program: 変換したプログラム
		roots: プログラムの構文木
	戻値：
		区切の範囲
	"""
	# コメントの前の区切の収集
	found: list[tuple[int, int]] = []
	for idx, comments in tag_comments(program, roots).items():
		_, begin, _ = program.tags[idx]
		for comment in comments:
			start: int = max(begin, program.text.rfind("\n", 0, comment.start) + 1)
			# 文字リテラル `?;` と大域変数 `$;` は区切でない
			if match := re.search(r"(?<=[^\s;])[ \t]*(?<![?$]);[; \t]*\Z", program.text[start:comment.start]):
				found.append((start + match.start(), start + len(match[0].rstrip(" \t")) + match.start()))
	# 区切の範囲の返戻
	return found

def joined_roots(program: ErbProgram, roots: list[Node], removed: list[tuple[int, int]]) -> list[Node]:
	"""除けるコメントを除き，同じ文の並びに続く地の文の命令を１つに纏めたプログラムを読み直す
	コメント・ヒアドキュメントに取り込まれた命令と，文の一部と読まれる命令は纏めない
	プログラムの文字数 B・ノード数 N・再解析の費用 P に対して O(B+N+P)
	引数：
		program: 変換したプログラム
		roots: プログラムの構文木
		removed: 除くコメントの範囲
	戻値：
		読み直した構文木（変える範囲が無ければ元の木）
	"""
	# 地の文の命令を文として持つ並びの選択
	ends: dict[int, int] = {start: end for start, end, _ in program.puts}
	owners: dict[int, int] = {}
	pending: list[Node] = list(roots)
	while pending:
		node: Node = pending.pop()
		for child in node.children:
			if child.end - 1 < ends.get(child.start, 0) < child.end + 2:
				owners.setdefault(child.start, id(node))
		pending.extend(node.children)
	edits: list[tuple[int, int, str]] = [(start, end, "") for start, end in removed]
	group: list[tuple[int, int, str]] = []
	for put in [*program.puts, (len(program.text), len(program.text), "")]:
		start: int = put[0]
		if group and (owners.get(start) != owners[group[0][0]] or program.text[group[-1][1]:start].strip("; \n")):
			if len(group) > 1:
				first_start, first_end, _ = group[0]
				words: str = "".join(part for _, _, part in group)
				edits.append(
					(first_start, first_end, re.sub(r"([\"']).*\1", rf"\g<1>{words}\1", program.text[first_start:first_end], flags=re.S))
				)
				edits.extend((other_start, other_end, "") for other_start, other_end, _ in group[1:])
			group = []
		if start in owners:
			group.append(put)
	if not edits:
		# 変える範囲の無い元の木の返戻
		return roots
	text: str = program.text
	for start, end, replacement in sorted(edits, reverse=True):
		text = text[:start] + replacement + text[end:]
	# 読み直した構文木の返戻
	return parse_ruby(text)

def erb_readings(before: str, after: str) -> list[tuple[str, ErbProgram, list[Node], ErbProgram]]:
	"""入力を読む変換の全て（整形仕様 3.1）を，入力と候補のプログラムの組が同じ物を除いて求める
	標準ライブラリーの `trim_mode` の各値の内で構文として読める物，無ければ Action View の `erb_trim_mode` の値の内で読める物とする
	原文の文字数 B・１つの読みの解析費用 P に対して O(B+P)
	引数：
		before: 入力のテンプレート
		after: 候補のテンプレート
	戻値：
		読みの名前，入力のプログラムと構文木，候補のプログラム（何れも読めなければ空）
	"""
	# 読める変換の選択
	for programs in (
		(
			(
				f"trim_mode {'%' * is_percent + trim!r}",
				erb_program(before, trim, is_percent),
				erb_program(after, trim, is_percent)
			) for trim, is_percent in ERB_TRIM_MODES
		),
		(
			(
				f"erb_trim_mode {is_trimmed}",
				action_view_program(before, is_trimmed),
				action_view_program(after, is_trimmed)
			) for is_trimmed in (True, False)
		)
	):
		seen: set[tuple[str, str]] = set()
		found: list[tuple[str, ErbProgram, list[Node], ErbProgram]] = []
		for name, original, candidate in programs:
			if original is None or candidate is None or (original.text, candidate.text) in seen:
				continue
			seen.add((original.text, candidate.text))
			if is_ruby_readable(roots := parse_ruby(original.text)):
				found.append((name, original, roots, candidate))
		if found:
			# 読める変換の返戻
			return found
	# 読める変換の無い事の返戻
	return []

def erb_problem(before: str, after: str, *, is_partial: bool = False) -> tuple[str, str]:
	"""ERB のテンプレートの候補を，入力を読む変換の全てで照合する（整形仕様 3.1, 5.6, 8.6）
	何れの変換も読めない部分整形の入力は，標準ライブラリーの変換の全てで保護領域と其の外側を照合する
	原文の文字数 B・１つの読みの解析と照合の費用 P に対して O(B+P)
	引数：
		before: 入力のテンプレート
		after: 候補のテンプレート
		is_partial: 何れの変換も読めない入力の部分整形を照合するか
	戻値：
		保持違反と，対応を確定出来ない場合の理由
	"""
	# 処理系が読むエンコーディング宣言の照合
	if erb_encodings(before) != erb_encodings(after):
		# 宣言の値・区切・位置の変更の返戻
		return "宣言破壊", ""
	# 読み毎のテンプレートの側の照合
	readings: list[tuple[str, ErbProgram, list[Node], ErbProgram]] = erb_readings(before, after)
	is_readable: bool = bool(readings)
	if not is_readable:
		if not is_partial:
			# 読める変換の無い入力の返戻
			return "入力の構文エラー", ""
		readings = [
			(f"trim_mode {'%' * is_percent + trim!r}", program, parse_ruby(program.text), erb_program(after, trim, is_percent)) for trim,
			is_percent in ERB_TRIM_MODES for program in [erb_program(before, trim, is_percent)]
		]
	parsed: list[list[Node]] = []
	missing: list[dict[tuple[int, int], tuple[int, int]]] = []
	unplaceable: set[tuple[int, int]] = set()
	for name, original, roots, candidate in readings:
		if problem := erb_template_problem(original, candidate):
			# 地の文・区切・コメントタグの保持違反の返戻
			return f"{problem}（{name}）", ""
		parsed.append(parse_ruby(candidate.text))
		dropped, places = dropped_comments((original, roots), (candidate, parsed[-1]))
		missing.append(dropped)
		# 何れかの読みで置ける位置の無いコメントは，全ての読みで除ける
		unplaceable |= places
	# 読み毎の変換したプログラムの照合
	unconfirmed: str = ""
	for (name, original, roots, candidate), candidate_roots, dropped in zip(readings, parsed, missing):
		removed: list[tuple[int, int]] = [span for key, span in dropped.items() if key in unplaceable]
		left: list[Node] = joined_roots(original, roots, removed + leading_separators(original) + trailing_separators(original, roots))
		right: list[Node] = (
			joined_roots(candidate, candidate_roots, leading_separators(candidate) + trailing_separators(candidate, candidate_roots))
		)
		problem, reason = (classify("ruby", left, right), "") if is_readable else partial_structure("ruby", left, right)
		if problem:
			# 変換したプログラムの保持違反の返戻
			return f"{problem}（{name}）", ""
		unconfirmed = unconfirmed or reason
	# 全ての読みの保存又は未確認の理由の返戻
	return "", unconfirmed
