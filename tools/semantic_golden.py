#! /usr/bin/env python3
# 既存の `golden` の候補を読み，構造・内容・ドキュメントの保存を独立に照合する
from __future__ import annotations

from golden_settings import read_settings, REJECTIONS

from semantic_core import (
	classic_script_source,
	classify,
	COMMAND_TIMEOUT,
	comment_text_key,
	doc_description,
	dump_ast,
	empty_macro_places,
	is_comment,
	Node,
	parse_dump,
	partial_structure,
	ROOT,
	source_leaves,
	structure_difference,
	type_script_difference,
	UNCONFIRMED_AUXILIARY,
	UNCONFIRMED_AUXILIARY_VERSION,
	UNSEEN_MACROS
)

from semantic_erb import erb_encoding, erb_problem
from semantic_tables import LANGS, UNSEEN_MACRO_CASES

import re
import subprocess

from io import BytesIO
from shutil import which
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
	return body, match[1].decode("ASCII") if match else ""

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
	name: str = erb_encoding(data.decode("ISO-8859-1"))
	if not name and (declaration := re.match(rb"<%#.*coding[:=]\s*([\w\-]+)[ \t]*-?%>", data)):
		name = declaration[1].decode("ASCII")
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

# Python のエンコーディング宣言（１行目，又は１行目が空・コメントの時の２行目のコメント，整形仕様 5.1.2）
PYTHON_DECLARATION: re.Pattern[bytes] = (
	re.compile(rb"(?:\xef\xbb\xbf)?(?:[ \t\f]*(?:#[^\n]*|\r)?\n)?[ \t\f]*#[^\n]*?coding[:=][ \t]*[-\w.]")
)

def decode_source(data: bytes, lang: str) -> str:
	"""原文又は候補のバイト列を，其の言語の処理系と同じ読みで解く
	Python, Ruby はエンコーディング宣言，C# は UTF-16, UTF-32 の BOM，其の他は UTF-8 の BOM の有無で読みを決める
	ERB のテンプレートの BOM は地の文の内容として残す（整形仕様 5.1）
	Ruby は処理系が在れば其の文字の境界で１文字ずつ読み，Unicode へ変換出来ない文字も１文字として読む
	宣言も無く UTF-8 として不正なバイト列は，不正なバイトだけを１バイト１文字の不透明な文字として読み，正しい UTF-8 の文字は其の文字で読む（整形仕様 5.1.1）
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
		case "python" if PYTHON_DECLARATION.match(data):
			# 確定した読みに依る本文の返戻
			return data.decode(detect_encoding(BytesIO(data).readline)[0])
		case "erb" | "ruby":
			body: bytes
			name: str
			body, name = (data, erb_declaration(data)) if lang == "erb" else ruby_declaration(data)
			if name:
				codec: str = "ISO-8859-1" if name.lower() in ("ascii-8bit", "binary") else name
				characters: list[bytes]|None = ruby_characters(body, name)
				# 処理系の文字の境界又は確定した読みに依る本文の返戻
				return body.decode(codec) if characters is None else "".join(ruby_character_text(character, codec) for character in characters)
		case "csharp" if data.startswith((b"\xff\xfe\0\0", b"\0\0\xfe\xff")):
			# 確定した読みに依る本文の返戻
			return data.decode("UTF-32")
		case "csharp" if data.startswith((b"\xff\xfe", b"\xfe\xff")):
			# 確定した読みに依る本文の返戻
			return data.decode("UTF-16")
	try:
		# 確定した読みに依る本文の返戻
		return data.decode("UTF-8" if lang == "erb" else "UTF-8-SIG")
	except UnicodeDecodeError:
		# 不正なバイトを１バイトずつ別の文字とした本文の返戻
		return "".join(
			chr(ord(char) - 0XD880) if "\udc80" <= char <= "\udcff" else char for char in data.decode("UTF-8", "surrogateescape")
		) # 0XD880 は不正なバイト 0X80~0XFF を表すサロゲート U+DC80~U+DCFF を U+0400~U+047F へ対応付ける差

def leading_comments(lines: list[str]) -> list[int]:
	"""原文の先頭の，コードの前に続くコメントの行の番号を求める（`#!` の行は含めない）
	行の長さの和 B に対して O(B)
	引数：
		lines: 原文の行
	戻値：
		行の番号の一覧
	"""
	# 最初のコードの行迄のコメントの収集
	found: list[int] = []
	for idx, line in enumerate(lines):
		if line.strip() and not line.lstrip().startswith("#"):
			break
		if line.strip() and (idx or not line.startswith("#!")):
			found.append(idx)
	# コメントの行の番号の返戻
	return found

def is_reading_changed(candidate: bytes, lang: str, position: int, parts: list[str]) -> bool:
	"""候補の行の前へコメントを１論理行ずつ置くと，処理系が残りの行を別の字に読むかを調べる（整形仕様 5.1.2, 8.6）
	候補のバイト数 B に対して O(B)
	引数：
		candidate: 候補のバイト列
		lang: テストケースの言語
		position: コメントを置く行の番号
		parts: コメントの論理行
	戻値：
		残りの行の読みが変わるか，処理系が読めなく為れば真
	送出例外：
		OSError: Ruby の処理系の起動が失敗する場合
		subprocess.TimeoutExpired: Ruby の処理系が制限時間内に終了しない場合
	"""
	# コメントを置いた候補の読み（宣言の字は ASCII だけで，其の他の字は宣言の読みに関わらない）
	mark: bytes = b"\xef\xbb\xbf" if candidate.startswith(b"\xef\xbb\xbf") else b""
	lines: list[bytes] = candidate.removeprefix(mark).split(b"\n")
	lines[position:position] = [b"# " + part.encode("ASCII", "replace") for part in parts]
	try:
		read: list[str] = decode_source(mark + b"\n".join(lines), lang).split("\n")
	except (LookupError, SyntaxError, UnicodeDecodeError):
		# 処理系が読めなく為る事の返戻
		return True
	del read[position:position + len(parts)]
	# 残りの行の読みが変わるかの返戻
	return read != decode_source(candidate, lang).split("\n")

def placeable_source(source: bytes, candidate: bytes, lang: str) -> str:
	"""原文から，残すと処理系の読むエンコーディングが変わる為に候補が除いた先頭のコメントを除いた本文を求める（整形仕様 5.1.2, 8.6）
	候補に無いコメントを候補へ１つずつ戻し，残りの行の読みが変わる物だけを除く（残せるコメントは本文に残り，後の照合で脱落と為る）
	文に分けた一部だけが候補に在るコメントは，無い論理行を１つずつ調べる（同じコメントの宣言の前の論理行は，宣言と同じ行に残せる為に除かない）
	先頭のコメントの論理行の数 C・原文と候補のバイト数 B に対して O(C²(B+C))
	引数：
		source: 原文のバイト列
		candidate: 候補のバイト列
		lang: テストケースの言語
	戻値：
		照合する原文の本文
	送出例外：
		LookupError: Python の宣言が未知のエンコーディングを指す場合
		OSError: Ruby の処理系の起動が失敗する場合
		SyntaxError: Python の宣言が BOM と矛盾する場合
		UnicodeDecodeError: 読みに合わないバイト列の場合
		subprocess.TimeoutExpired: Ruby の処理系が制限時間内に終了しない場合
	"""
	# 先頭のコメントの論理行の照合
	text: str = decode_source(source, lang)
	if lang not in ("python", "ruby"):
		# 先頭の行コメントで読みを決めない言語の本文の返戻
		return text
	lines: list[str] = text.split("\n")
	output: list[str] = decode_source(candidate, lang).split("\n")
	def logical_parts(line: str) -> list[str]:
		"""コメントの行の本文を，正規化の後の論理行に分ける
		行の文字数 B に対して O(B)
		引数：
			line: コメントの行
		戻値：
			論理行の一覧
		"""
		# 記号の後の本文の論理行の返戻
		return [part for part in doc_description(line.strip().removeprefix("#"), is_document=False) if part]
	remaining: list[tuple[int, str]] = [
		(idx, comment_text_key("\n".join(logical_parts(output[idx])))) for idx in leading_comments(output)
	]
	position: int = 1 if output[0].startswith("#!") else 0
	replaced: dict[int, list[str]] = {}
	for idx in leading_comments(lines):
		parts: list[str] = logical_parts(lines[idx])
		places: list[int] = []
		while (start := len(places)) < len(parts):
			# 宣言を読む行に留める為に１行に残した続く論理行は，纏めて其の行へ当てる
			match, end = next(
				(
					(order, end) for end in range(len(parts), start, -1) for order, (_, key) in enumerate(remaining) if key ==
					comment_text_key("\n".join(parts[start:end]))
				),
				(-1, start + 1)
			)
			places.extend([-1 if match > -1 else position] * (end - start))
			if match > -1:
				position = remaining[match][0] + 1
				del remaining[:match + 1]
		if max(places, default=-1) < 0:
			continue
		if min(places) > -1:
			# コメントの全体の脱落
			if is_reading_changed(candidate, lang, places[0], parts):
				replaced[idx] = []
			continue
		# 文に分けた一部の論理行の脱落
		replaced[idx] = [
			"# " + part for part, place, following in zip(parts, places, [*parts[1:], ""]) if place < 0 or
			re.search(r"coding[ \t]*[:=]", following) or not is_reading_changed(candidate, lang, place, [part])
		]
	# 残せないコメントを除いた本文の返戻
	return "\n".join(line for idx, original in enumerate(lines) for line in replaced.get(idx, [original]))

def golden_candidate_problem(path: Path, lang: str, source: bytes, candidate: bytes, is_partial: bool) -> tuple[str, str]:
	"""１件のゴールデンテストの候補に，構造・値・保護内容の保持契約を照合する
	解析比較費用 P に対して O(P)
	引数：
		path: 入力のファイル
		lang: 言語キー
		source: 入力のバイト列
		candidate: 候補のバイト列
		is_partial: 部分整形の候補か
	戻値：
		保持違反と，照合を確定出来ない理由（何れも無ければ空文字列）
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		UnicodeDecodeError: 候補が UTF-8 でない場合
		ValueError: パーサーの位置表が不正な場合
		json.JSONDecodeError: パーサーの JSON が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に終了しない場合
	"""
	# 入力と候補の独立した解析
	ext: str = LANGS.get(lang, (lang, "json" if lang == "jsonc" else "cpp" if lang == "h" else lang))[1]
	text: str = placeable_source(source, candidate, lang)
	output: str = decode_source(candidate, lang)
	if lang == "javascript":
		text, output = classic_script_source(text), classic_script_source(output)
	UNSEEN_MACROS.clear()
	UNSEEN_MACROS.update(UNSEEN_MACRO_CASES.get(path.parent.name + "/" + path.stem, ()))
	if UNSEEN_MACROS and empty_macro_places(text) != empty_macro_places(output):
		# 展開の判らないマクロの使用の変更の返戻
		return "マクロの使用の変更", ""
	if lang == "erb":
		# テンプレートの照合結果の返戻
		return erb_problem(text, output, is_partial=True) if is_partial else (erb_problem(text, output)[0], "")
	before: list[Node] = parse_dump(dump_ast(text, ext), text)
	after: list[Node] = parse_dump(dump_ast(output, ext), output)
	if is_partial:
		problem, reason = partial_structure(lang, before, after)
		# 部分整形の照合結果の返戻
		return problem, "" if problem or not reason else "部分整形の未確認 — " + reason
	problem: str = classify(lang, before, after)
	if problem.startswith((UNCONFIRMED_AUXILIARY, UNCONFIRMED_AUXILIARY_VERSION)):
		# 補助の処理系で確かめれない理由の返戻
		return "", problem
	detail: str = type_script_difference(lang, before, after) if problem else ""
	if problem == "構造差":
		detail += ("; " if detail else "") + structure_difference(lang, before, after)
	# 構造の照合結果の返戻
	return problem + (" — " + detail if detail else ""), ""

def golden_semantic_check(keys: list[str]) -> tuple[int, list[str], list[str]]:
	"""手で定めた全てのゴールデンテストの候補に，構造・値・保護内容の保持契約を照合する
	入力と期待を別々に解析し，期待ファイルを書き換えない
	対象数 F・最大解析比較費用 P に対して O(FP)
	引数：
		keys: 対象の言語の一覧，全言語なら JSON 等の非ドキュメント言語も含む
	戻値：
		確認した候補数，保持違反（照合を終えれない件を含む），全体の構造照合の対象外の理由
	送出例外：
		OSError: ファイルの読取が失敗する場合
		UnicodeDecodeError: テストケースの一覧が UTF-8 でない場合
		ValueError: テストケースの一覧に不正な行が在る場合
	"""
	# ゴールデンテストの保持条件の照合
	found: list[str] = []
	excluded: list[str] = []
	count: int = 0
	is_all_langs: bool = set(keys) == set(LANGS)
	settings: dict[Path, dict[str, str]] = read_settings(ROOT / "test_data/golden")
	found.extend(
		f"test_data/golden/{name}.in: 定義の見えないマクロの表が指すテストケースが無い" for name in UNSEEN_MACRO_CASES if not (
			ROOT / "test_data/golden" / (name + ".in")
		).is_file()
	)
	for path in sorted((ROOT / "test_data/golden").glob("*/*.in")):
		lang: str = {"javascriptreact": "javascript", "typescriptreact": "tsx"}.get(path.parent.name, path.parent.name)
		# ERB のテンプレートは，変換したプログラムの言語の Ruby と共に照合する
		if not is_all_langs and ("ruby" if lang == "erb" else lang) not in keys:
			continue
		own: dict[str, str] = settings.get(path, {})
		if not path.with_suffix(".out").is_file() and "fail" not in own:
			count += 1
			found.append(str(path.relative_to(ROOT)) + ": 期待ファイルが無い")
			continue
		source: bytes = path.read_bytes()
		candidate: bytes = path.with_suffix(".out").read_bytes() if path.with_suffix(".out").is_file() else source
		count += 1
		label: str = str(path.relative_to(ROOT))
		rejection: str = min(own.keys() & REJECTIONS, default="")
		if rejection:
			if source != candidate:
				found.append(label + ": 見送・失敗の期待が原文を変更して居る")
			excluded.append(label + ": 原文保持の " + rejection + " — " + own[rejection])
			continue
		if source == candidate:
			if "partial" in own:
				print("[成功] 部分整形の原文全体のバイト一致: " + label)
			continue
		problem: str
		reason: str
		try:
			problem, reason = golden_candidate_problem(path, lang, source, candidate, "partial" in own)
		except Exception as error:
			# 照合を終えれない件も，其の件の失敗として数えて残りの件を続ける
			problem, reason = f"照合の例外 — {type(error).__name__}: {error}", ""
		if problem:
			found.append(label + ": " + problem)
		elif reason:
			excluded.append(label + ": " + reason)
		elif "partial" in own:
			print("[成功] 部分整形の本文・順序・境界・外側の構造: " + label)
	UNSEEN_MACROS.clear()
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
		codec: str = "ISO-8859-1" if name.lower() in ("ascii-8bit", "binary") else name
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
	settings: dict[Path, dict[str, str]] = read_settings(ROOT / "test_data/golden")
	for path in sorted((ROOT / "test_data/golden/ruby").glob("*.in")):
		if not path.with_suffix(".out").is_file() or settings.get(path, {}).keys() & REJECTIONS:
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
