#! /usr/bin/env python3
# 既存の `golden` の候補を読み，構造・内容・ドキュメントの保存を独立に照合する
from __future__ import annotations

from semantic_core import (
	classify,
	COMMAND_TIMEOUT,
	dump_ast,
	is_comment,
	Node,
	parse_dump,
	partial_structure,
	ROOT,
	source_leaves,
	structure_difference,
	type_script_difference,
	UNCONFIRMED_AUXILIARY,
	UNCONFIRMED_AUXILIARY_VERSION
)

from semantic_erb import erb_encoding, erb_problem
from semantic_tables import LANGS
from io import BytesIO

import re

from shutil import which

import subprocess

from tokenize import detect_encoding

def ruby_declaration(data: bytes) -> tuple[bytes, str]:
	"""Ruby の原文の本文とエンコーディング宣言の名前を読む
	処理系は先頭の BOM を読み飛ばしてからマジックコメントで読みを決める
	先頭の２行の長さ L に対して O(L)
	引数：
		data: 原文又は候補のバイト列
	戻値：
		BOM を除いた本文と宣言の名前（宣言が無ければ空）
	"""
	# 先頭の２行の宣言の照合
	body: bytes = data.removeprefix(b"\xef\xbb\xbf")
	lines: list[bytes] = body.splitlines()[:2]
	header: bytes = lines[1] if lines and lines[0].startswith(b"#!") and len(lines) > 1 else lines[0] if lines else b""
	match: re.Match[bytes]|None = re.search(rb"(?:coding|encoding)\s*[:=]\s*([-\w]+)", header, re.IGNORECASE)
	# 本文と宣言の名前の返戻
	return body, match[1].decode("ascii") if match else ""

def erb_declaration(data: bytes) -> str:
	"""ERB のテンプレートのエンコーディング宣言の名前を，処理系の読む位置から読む（整形仕様 3.1, 5.4）
	標準ライブラリー `erb` は先頭に続くコメントタグと `%#` の行の最後の宣言，Action View は先頭のコメントタグの宣言を読む
	バイト数 B に対して O(B)
	引数：
		data: 原文又は候補のバイト列
	戻値：
		宣言の名前（宣言が無ければ空）
	"""
	# 先頭に続くコメントの宣言の照合
	name: str = erb_encoding(data.decode("latin1"))
	if not name and (declaration := re.match(rb"<%#.*coding[:=]\s*([\w\-]+)[ \t]*-?%>", data)):
		name = declaration[1].decode("ascii")
	# 宣言の名前の返戻
	return name

def ruby_characters(body: bytes, name: str) -> list[bytes]|None:
	"""Ruby の処理系が宣言のエンコーディングで読む文字毎のバイト列を得る
	同じ Unicode の文字に読める別のバイト列と，Unicode へ変換出来ない文字も，処理系の文字の境界で分ける
	宣言のエンコーディングとして不正なバイト列（処理系が検査しない実行停止後のデータ等）は，処理系と同じく其の境界で分ける
	バイト数 B に対して O(B)
	引数：
		body: BOM を除いた本文
		name: 宣言のエンコーディングの名前
	戻値：
		文字毎のバイト列，処理系が無い又は読めない場合は `None`
	送出例外：
		OSError: 子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: 処理系が制限時間内に終了しない場合
	"""
	# 処理系の文字の長さの取得
	ruby: str|None = which("ruby")
	if ruby is None:
		# 処理系が無い事の返戻
		return None
	completed: subprocess.CompletedProcess[bytes] = subprocess.run(
		[ruby, "-e", "STDIN.binmode; print STDIN.read.force_encoding(ARGV[0]).each_char.map(&:bytesize).join(' ')", name],
		input=body,
		capture_output=True,
		timeout=COMMAND_TIMEOUT
	)
	if completed.returncode:
		# 処理系が読めない事の返戻
		return None
	characters: list[bytes] = []
	start: int = 0
	for size in map(int, completed.stdout.split()):
		characters.append(body[start:start + size])
		start += size
	# 文字毎のバイト列の返戻
	return characters

def ruby_character_text(character: bytes, codec: str) -> str:
	"""Ruby の１文字を，構文の役割を変えない１文字の本文へ読む
	ASCII の１バイトは其の文字，１文字の ASCII 以外へ読める列は其の文字とし，其れ以外は処理系が識別子の文字と読む私用面の文字で代える
	文字のバイト数に対して O(1)
	引数：
		character: 処理系が読む１文字のバイト列
		codec: 対応する Python のコーデックの名前
	戻値：
		１文字の本文
	"""
	# １文字の読みの確定
	if len(character) == 1 and character[0] < 0X80:
		# ASCII の文字の返戻
		return chr(character[0])
	try:
		text: str = character.decode(codec)
	except (LookupError, UnicodeDecodeError):
		text = ""
	# 構文上の役割が同じ１文字の返戻
	return text if len(text) == 1 and ord(text) > 0X7F else "\U0010FFFD"

def decode_source(data: bytes, lang: str) -> str:
	"""原文又は候補のバイト列を，其の言語の処理系と同じ読みで解く
	Python, Ruby はエンコーディング宣言，C# は UTF-16, UTF-32 の BOM，其の他は UTF-8 の BOM の有無で読みを決める
	ERB のテンプレートの BOM は地の文の内容として残す（整形仕様 5.1）
	Ruby は処理系が在れば其の文字の境界で１文字ずつ読み，Unicode へ変換出来ない文字も１文字として読む
	宣言も無く UTF-8 として不正なバイト列は，各上位バイトを１文字の不透明な文字として読む
	バイト数 B に対して O(B)
	引数：
		data: 原文又は候補のバイト列
		lang: テストケースの言語
	戻値：
		解いた本文
	送出例外：
		LookupError: Python の宣言が未知のエンコーディングを指す場合
		OSError: Ruby の処理系の起動が失敗する場合
		SyntaxError: Python の宣言が BOM と矛盾する場合
		UnicodeDecodeError: 読みに合わないバイト列の場合
		subprocess.TimeoutExpired: Ruby の処理系が制限時間内に終了しない場合
	"""
	# 宣言で確定する文字の境界を独立したコーデックで読む
	match lang:
		case "python":
			# 確定した読みに依る本文の返戻
			return data.decode(detect_encoding(BytesIO(data).readline)[0])
		case "erb" | "ruby":
			body: bytes
			name: str
			body, name = (data, erb_declaration(data)) if lang == "erb" else ruby_declaration(data)
			if name:
				codec: str = "latin1" if name.lower() in ("ascii-8bit", "binary") else name
				characters: list[bytes]|None = ruby_characters(body, name)
				# 処理系の文字の境界又は確定した読みに依る本文の返戻
				return body.decode(codec) if characters is None else "".join(ruby_character_text(character, codec) for character in characters)
		case "csharp" if data.startswith((b"\xff\xfe\0\0", b"\0\0\xfe\xff")):
			# 確定した読みに依る本文の返戻
			return data.decode("utf-32")
		case "csharp" if data.startswith((b"\xff\xfe", b"\xfe\xff")):
			# 確定した読みに依る本文の返戻
			return data.decode("utf-16")
	try:
		# 確定した読みに依る本文の返戻
		return data.decode("utf-8" if lang == "erb" else "utf-8-sig")
	except UnicodeDecodeError:
		# 宣言の無い上位バイトを１バイトずつ別の文字とした本文の返戻
		return "".join(chr(byte + 0X380) if byte > 0X7F else chr(byte) for byte in data) # 0X380 は上位バイト 0X80~0XFF を U+0400~U+047F へ対応付ける差

def golden_semantic_check(keys: list[str]) -> tuple[int, list[str], list[str]]:
	"""手で定めた全てのゴールデンテストの候補に，構造・値・保護内容の保持契約を照合する
	入力と期待を別々に解析し，期待ファイルを書き換えない
	対象数 F・最大解析比較費用 P に対して O(FP)
	引数：
		keys: 対象の言語の一覧，全言語なら JSON 等の非ドキュメント言語も含む
	戻値：
		確認した候補数，保持違反，全体の構造照合の対象外の理由
	送出例外：
		OSError: ファイルの読取又はパーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		UnicodeDecodeError: 異なるバイト列の候補が UTF-8 でない場合
		ValueError: パーサーの位置表が不正な場合
		json.JSONDecodeError: パーサーの JSON が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に終了しない場合
	"""
	# ゴールデンテストの保持条件の照合
	found: list[str] = []
	excluded: list[str] = []
	count: int = 0
	is_all_langs: bool = set(keys) == set(LANGS)
	for path in sorted((ROOT / "test_data/golden").glob("*/*.in")):
		lang: str = { "javascriptreact": "javascript", "typescriptreact": "tsx" }.get(path.parent.name, path.parent.name)
		# ERB のテンプレートは，変換したプログラムの言語の Ruby と共に照合する
		if not is_all_langs and ("ruby" if lang == "erb" else lang) not in keys:
			continue
		if not path.with_suffix(".out").is_file() and not path.with_suffix(".fail").is_file():
			count += 1
			found.append(str(path.relative_to(ROOT)) + ": 期待ファイルが無い")
			continue
		source: bytes = path.read_bytes()
		candidate: bytes = path.with_suffix(".out").read_bytes() if path.with_suffix(".out").is_file() else source
		count += 1
		label: str = str(path.relative_to(ROOT))
		marker: str = next((suffix for suffix in (".fail", ".skip", ".partial") if path.with_suffix(suffix).is_file()), "")
		if marker in (".fail", ".skip"):
			if source != candidate:
				found.append(label + ": 見送・失敗の期待が原文を変更して居る")
			excluded.append(label + ": 原文保持の " + marker + " — " + path.with_suffix(marker).read_text(encoding="utf-8").strip())
			continue
		if source == candidate:
			if marker == ".partial":
				print("[成功] 部分整形の原文全体のバイト一致: " + label)
			continue
		ext: str = LANGS.get(lang, (lang, "json" if lang == "jsonc" else "cpp" if lang == "h" else lang))[1]
		text: str = decode_source(source, lang)
		output: str = decode_source(candidate, lang)
		problem: str
		if lang == "erb" and marker != ".partial":
			if problem := erb_problem(text, output)[0]:
				found.append(label + ": " + problem)
			continue
		before: list[Node] = [] if lang == "erb" else parse_dump(dump_ast(text, ext), text)
		after: list[Node] = [] if lang == "erb" else parse_dump(dump_ast(output, ext), output)
		if marker == ".partial":
			reason: str
			problem, reason = erb_problem(text, output, is_partial=True) if lang == "erb" else partial_structure(lang, before, after)
			if problem:
				found.append(label + ": " + problem)
			elif reason:
				excluded.append(label + ": 部分整形の未確認 — " + reason)
			else:
				print("[成功] 部分整形の本文・順序・境界・外側の構造: " + label)
		elif problem := classify(lang, before, after):
			if problem.startswith((UNCONFIRMED_AUXILIARY, UNCONFIRMED_AUXILIARY_VERSION)):
				excluded.append(label + ": " + problem)
				continue
			detail: str = type_script_difference(lang, before, after)
			if problem == "構造差":
				detail += ("; " if detail else "") + structure_difference(lang, before, after)
			found.append(label + ": " + problem + (" — " + detail if detail else ""))
	# 候補数と独立した保持違反及び対象外の理由の返戻
	return count, found, excluded

def ruby_spelling_difference(source: bytes, candidate: bytes) -> str|None:
	"""宣言のエンコーディングを持つ Ruby の候補で，コメント以外のトークンの ASCII 以外を含むバイト列を原文と照合する
	処理系は文字列リテラルと識別子を原文のバイト列の儘で扱う為，同じ Unicode の文字に読める別のバイト列への置換も意味を変える
	文字の境界は処理系で読み，Unicode の文字の一致では比較しない
	バイト数 B・パーサーの実行時間 T に対して O(B + T)
	引数：
		source: 原文のバイト列
		candidate: 候補のバイト列
	戻値：
		食違が無ければ空，有れば最初の食違，宣言が無い又は処理系が文字の境界を読めない場合は `None`
	送出例外：
		OSError: 処理系又はパーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		ValueError: パーサーの位置表が不正な場合
		subprocess.TimeoutExpired: 処理系又はパーサーが制限時間内に終了しない場合
	"""
	# 原文と候補のトークンのバイト列の収集
	spellings: list[list[bytes]] = []
	for data in source, candidate:
		body: bytes
		name: str
		body, name = ruby_declaration(data)
		characters: list[bytes]|None = ruby_characters(body, name) if name else None
		if characters is None:
			# 宣言の文字の境界を確定出来ない事の返戻
			return None
		codec: str = "latin1" if name.lower() in ("ascii-8bit", "binary") else name
		text: str = "".join(ruby_character_text(character, codec) for character in characters)
		leaves: list[tuple[Node, int, int]] = source_leaves(parse_dump(dump_ast(text, "rb"), text))
		spellings.append(
			[
				b"".join(characters[start:end]) for node, start, end in leaves if not is_comment(node.type) and
				any(ord(char) > 0X7F for char in text[start:end])
			]
		)
	for before, after in zip(*spellings):
		if before != after:
			# 最初に異なるトークンのバイト列の返戻
			return f"トークンのバイト列が {before!r} から {after!r} へ変わった"
	# トークンの数の一致の返戻
	return "" if len(spellings[0]) == len(spellings[1]) else f"ASCII 以外を含むトークンの数が {len(spellings[0])} から {len(spellings[1])} へ変わった"

def ruby_spelling_check() -> tuple[int, list[str], list[str]]:
	"""宣言のエンコーディングを持つ Ruby の全てのゴールデンテストで，コメント以外のトークンのバイト列を原文と照合する
	対象数 F・１件の照合費用 P に対して O(FP)
	戻値：
		確認した候補数，バイト列の食違，処理系で読めない対象外の理由
	送出例外：
		OSError: ファイルの読取，処理系又はパーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		ValueError: パーサーの位置表が不正な場合
		subprocess.TimeoutExpired: 処理系又はパーサーが制限時間内に終了しない場合
	"""
	# 原文を保持しない宣言付の候補の照合
	found: list[str] = []
	excluded: list[str] = []
	count: int = 0
	for path in sorted((ROOT / "test_data/golden/ruby").glob("*.in")):
		if not path.with_suffix(".out").is_file() or path.with_suffix(".fail").is_file() or path.with_suffix(".skip").is_file():
			continue
		source: bytes = path.read_bytes()
		if not ruby_declaration(source)[1]:
			continue
		count += 1
		label: str = str(path.relative_to(ROOT))
		result: str|None = ruby_spelling_difference(source, path.with_suffix(".out").read_bytes())
		if result is None:
			excluded.append(label + ": 処理系で宣言の文字の境界を読めない")
		elif result:
			found.append(label + ": " + result)
	# 候補数と食違及び対象外の理由の返戻
	return count, found, excluded
