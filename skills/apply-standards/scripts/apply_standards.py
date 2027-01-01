#! /usr/bin/env python3
"""Shave Format の適用と，規約の警告・照らす節の抜粋・コメントの表記の候補
実行：`python3 scripts/apply_standards.py [--check|--compare|--new] <ファイル又はディレクトリー>...`
"""

from __future__ import annotations

import fnmatch
import functools
import hashlib
import json
import os
import platform
import re
import stat
import subprocess
import sys

from pathlib import Path

def private_directory() -> Path:
	"""
	バイトコード・照合の記録・規約の抜粋を置く利用者専用のディレクトリーの取得関数
	@return 利用者毎のキャッシュの下のディレクトリー
	@throws OSError 作成・確認に失敗した場合，又は所有者・権限・種類が不正な場合
	"""
	# 利用者毎のキャッシュの選択と，共有の一時領域への代替の禁止
	configured: str = os.environ.get("LOCALAPPDATA" if os.name == "nt" else "XDG_CACHE_HOME", "")
	if os.name == "nt" and not Path(configured).is_absolute():
		raise OSError("LOCALAPPDATA must be an absolute per-user path")
	base: Path = Path(configured) if Path(configured).is_absolute() else Path.home() / ".cache"
	directory: Path = base / "apply-standards"
	for path in base, directory:
		try:
			path.mkdir(mode=0O700, parents=path == base, exist_ok=True)
		except FileExistsError as e:
			raise OSError(f"cache path is not a directory, or the private directory is a link: {path}") from e
		# 基点はリンク先の実体，専用の置場はリンクを辿らずに確認
		info: os.stat_result = path.stat() if path == base else path.lstat()
		if (
			not stat.S_ISDIR(info.st_mode) or
			path == directory and getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
		):
			raise OSError(f"cache path is not a directory, or the private directory is a link: {path}")
		if os.name == "posix":
			if info.st_uid != os.getuid():
				raise OSError(f"cache directory is owned by another user: {path}")
			if info.st_mode & 0O022 or path == directory and stat.S_IMODE(info.st_mode) != 0O700:
				raise OSError(
					f"cache permissions are unsafe (the base must not be writable by others, the private directory must be 0700): {path}"
				)
	# 確認した置場の返戻
	return directory

# OS のエンコーディングに依らず UTF-8 で出力し，文字にデコード出来ないパスのバイトはバックスラッシュの表記で示す
for stream in sys.stdout, sys.stderr:
	stream.reconfigure(encoding="UTF-8", errors="backslashreplace")

try:
	PRIVATE_ROOT: Path = private_directory()
except OSError as e:
	setting: str = "LOCALAPPDATA" if os.name == "nt" else "XDG_CACHE_HOME"
	print(
		f"Cannot use a private cache: {e}. Set {setting} to the absolute path of a directory only you can write to.",
		file=sys.stderr
	)
	sys.exit(2)

# スキルのディレクトリーへ `__pycache__` を作らず，確認済の置場の下だけからバイトコードを読む
sys.pycache_prefix = str(PRIVATE_ROOT / "cache")

sys.path.insert(0, str(Path(__file__).resolve().parent))

import notation

# スキルの置場，同梱の規約，英字を小文字へ揃える対応表，実行ファイルの拡張子
SKILL_ROOT: Path = Path(__file__).resolve().parent.parent
BUNDLED_STANDARDS: Path = SKILL_ROOT / "references" / "CODING_STANDARDS.md"
ASCII_LOWER: dict[int, int] = str.maketrans("ABCDEFGHIJKLMNOPQRSTUVWXYZ", "abcdefghijklmnopqrstuvwxyz")
EXE_SUFFIX: str = ".exe" if sys.platform == "win32" else ""

# 規約のコード例の言語のタグ（`` ```cpp `` 等）と言語名の対応
FENCES: dict[str, tuple[str, ...]] = {
	"C": ("c",),
	"C++": ("cpp",),
	"C#": ("csharp",),
	"Java": ("java",),
	"Go": ("go",),
	"Rust": ("rust",),
	"Kotlin": ("kotlin",),
	"Swift": ("swift",),
	"PHP": ("php",),
	"JavaScript": ("javascript", "jsx"),
	"TypeScript": ("typescript", "tsx"),
	"Ruby": ("ruby",),
	"Python": ("python",),
	"JSON": ("json",),
	"JSONC": ("jsonc",),
	"HTML": ("html",),
	"CSS": ("css",),
	"SCSS": ("scss",)
}

CODE_BLOCK: re.Pattern[str] = re.compile(r"^```(\w*)\n.*?^```\n?", re.M | re.S)
WARNING_LINE: re.Pattern[str] = re.compile(r"^\[warn\] (.+?:\d+:\d+): (Violation|Review): (.*)$")
SECTION_HEAD: re.Pattern[str] = re.compile(r"^## (\d+\.\d+) (.*)$")
SUMMARY_COUNT: re.Pattern[str] = re.compile(r"(\d+) (partial|skipped)")
# 拡張機能のディレクトリーの名前（`foogoo.shavefmt-<版>`, 環境毎の配布物は `foogoo.shavefmt-<版>-<環境>`）
EXTENSION_DIR: re.Pattern[str] = re.compile(r"foogoo\.shavefmt-(\d+(?:\.\d+)*)(?:-|$)")

def section_key(number: str) -> tuple[float, ...]:
	"""
	規約の節番号の比較キーの取得関数
	@param number 節番号（節の分からない警告は `?`）
	@return 章と節の数の並び（`?` は最後）
	"""
	# 節番号の数の並びの返戻
	return (float("inf"),) if number == "?" else tuple(map(float, number.split(".")))

def version_key(directory: Path) -> tuple[int, ...]:
	"""
	拡張機能のディレクトリーの版の比較キーの取得関数
	@param directory 拡張機能のディレクトリー（名前が `EXTENSION_DIR` に一致する物）
	@return 版の各数の並び
	"""
	# 名前の直後の版の数の並びの返戻
	return tuple(map(int, EXTENSION_DIR.match(directory.name).group(1).split(".")))

def file_kind(path: str|Path) -> int|None:
	"""
	ファイルの種類の取得関数
	無い事と，権限等で調べれない事を分ける
	@param path ファイル又はディレクトリーのパス
	@return `stat` の種類の値（無ければ `0`，調べれなければ `None`）
	"""
	try:
		# 種類の値の返戻
		return stat.S_IFMT(os.stat(path).st_mode)
	except (FileNotFoundError, NotADirectoryError):
		# 無い事の返戻
		return 0
	except OSError:
		# 調べれない事の返戻
		return None

def find_on_path(name: str) -> str|None:
	"""
	`PATH` の実行ファイルの探索関数
	絶対パスの項目だけを探し，作業ディレクトリーと対象の場所の実行ファイルは使わない
	@param name 拡張子を除く実行ファイルの名前
	@return 実行ファイルの絶対パス（見付からなければ `None`）
	"""
	for entry in os.environ.get("PATH", "").split(os.pathsep):
		candidate: str = os.path.join(entry, f"{name}{EXE_SUFFIX}")
		if os.path.isabs(entry) and file_kind(candidate) == stat.S_IFREG and os.access(candidate, os.X_OK):
			# 実行ファイルの返戻
			return candidate
	# 見付からない事の返戻
	return None

def find_binary() -> str|None:
	"""
	`shavefmt` の実行ファイルの探索関数
	環境変数 `SHAVEFMT`，`PATH`，VS Code の拡張機能の同梱の実行ファイルの順に探す
	調べれない物も選び，黙って別の実行ファイルへ替えない
	@return 実行ファイルのパス（見付からなければ `None`）
	@throws OSError 拡張機能の除去の記録を読めない場合
	@throws json.JSONDecodeError 拡張機能の除去の記録が有効な JSON でない場合
	"""
	if (configured := os.environ.get("SHAVEFMT")) and file_kind(configured) in (stat.S_IFREG, None):
		# 環境変数で指定した実行ファイルの返戻
		return configured
	if installed := find_on_path("shavefmt"):
		# `PATH` の実行ファイルの返戻
		return installed
	# Windows の拡張機能は Arm でも x64 の実行ファイルを使う
	arch: str = "arm64" if sys.platform != "win32" and platform.machine().lower() in ("arm64", "aarch64") else "x64"
	name: str = f"shavefmt-{sys.platform}-{arch}{EXE_SUFFIX}"
	for root in (Path.home() / folder / "extensions" for folder in (".vscode", ".vscode-insiders", ".vscode-server")):
		obsolete: Path = root / ".obsolete"
		removed: dict[str, bool] = (
			json.loads(obsolete.read_text(encoding="UTF-8")) if file_kind(obsolete) in (stat.S_IFREG, None) else {}
		)
		candidates: list[Path] = [
			directory for directory in root.glob("foogoo.shavefmt-*") if EXTENSION_DIR.match(directory.name) and
			directory.name not in removed and file_kind(directory / "bin" / name) in (stat.S_IFREG, None)
		]
		if candidates:
			# 最も新しい拡張機能の同梱の実行ファイルの返戻
			return str(max(candidates, key=version_key) / "bin" / name)
	# 見付からない事の返戻
	return None

@functools.lru_cache(maxsize=None)
def standards_path(start: Path) -> Path:
	"""
	規約の原文の探索関数
	対象のディレクトリーから Git が返すリポジトリーの直下迄で探し，直下を取得出来なければ作業ディレクトリーで，作業ディレクトリーの外の対象は其のディレクトリーで探索を止める
	名前が在る物は読めなくても選び，黙って同梱の規約へ替えない
	@param start 対象のディレクトリー（ファイルなら其の親）の解決済のパス
	@return 規約の原文のパス
	"""
	boundary: Path = Path.cwd().resolve()
	if git := find_on_path("git"):
		try:
			root: subprocess.CompletedProcess[bytes] = (
				subprocess.run([git, "rev-parse", "--show-cdup"], cwd=start, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
			)
			if not root.returncode:
				boundary = (start / os.fsdecode(root.stdout.strip())).resolve()
		except OSError:
			pass
	if not start.is_relative_to(boundary):
		boundary = start
	for directory in [start, *start.parents]:
		if os.path.lexists(candidate := directory / "CODING_STANDARDS.md"):
			# プロジェクトの規約の返戻
			return candidate
		if directory == boundary:
			break
	# 同梱の規約の返戻
	return BUNDLED_STANDARDS

def first_line(path: Path) -> str:
	"""
	製品と同じ読取範囲・エンコーディング・UTF-16 のコード単位数での先頭行の取得関数
	@param path ファイルのパス
	@return JavaScript の正規表現の空白・語境界を ASCII の照合で再現出来る様に字を置き換えた先頭行
	@throws OSError ファイルを読めない場合
	"""
	# BOM と先頭の NUL の配置に依るエンコーディングの判定
	with path.open("rb") as stream:
		data: bytes = stream.read(3006) # 製品が先頭行の照合に読む最大のバイト数（数えない２つの BOM と，UTF-16 の１０００単位の各３バイト）
	sniff: bytes = data[:512] # VS Code が NUL の配置を見る先頭のバイト数
	is_le: bool = (
		data.startswith(b"\xff\xfe") or bool(sniff) and all(bool(byte) == (not index % 2) for index, byte in enumerate(sniff))
	)
	is_be: bool = (
		data.startswith(b"\xfe\xff") or bool(sniff) and all(bool(byte) == bool(index % 2) for index, byte in enumerate(sniff))
	)
	if is_le or is_be:
		text: str = data[:len(data) >> 1 << 1].decode("UTF-16LE" if is_le else "UTF-16BE", errors="surrogatepass")
	elif data.startswith(b"\xef\xbb\xbf"):
		# BOM 付の UTF-8 は不正な先頭バイト毎に置換し，末尾で途切れた列だけを纏める
		chars: list[str] = []
		at: int = 0
		while at < len(data):
			byte: int = data[at]
			length: int = 1 if byte < 0X80 else 2 if 0XC1 < byte < 0XE0 else 3 if 0XDF < byte < 0XF0 else 4 if 0XEF < byte < 0XF5 else 1
			try:
				chars.append(data[at:at + length].decode("UTF-8"))
				at += length
			except UnicodeDecodeError as e:
				chars.append("\ufffd")
				at += len(data) - at if e.reason == "unexpected end of data" else 1
		text = "".join(chars)
	else:
		text = data.decode("UTF-8", errors="replace")
	# 最初の２つの BOM は数えず，３つ目は照合の直前に除く
	# 照合するのは先頭の UTF-16 の１０００単位（２０００バイト）
	for _ in range(2):
		text = text.removeprefix("\ufeff")
	text = text.encode("UTF-16LE", errors="surrogatepass")[:2000].decode("UTF-16LE", errors="surrogatepass").removeprefix("\ufeff")
	text = re.split(r"[\r\n]", text, maxsplit=1)[0]
	# JavaScript の空白・行区切と ASCII の語境界に合わせて字を置き換えた先頭行の返戻
	return "".join(
		"\n" if char in "\u2028\u2029" else " " if
		char in "\t\v\f \u00a0\u1680\u2000\u2001\u2002\u2003\u2004\u2005\u2006\u2007\u2008\u2009\u200a\u202f\u205f\u3000\ufeff" else
		char if ord(char) < 128 else "\x80" for char in text
	)

def languages_of_path(rules: dict[str, object], path: Path) -> list[str]|None:
	"""
	ファイルに当たる言語名の取得関数
	Shave Format と同じく名前・型・拡張子・先頭行の優先順で決める
	@param rules 規則の表（名前・型・拡張子・先頭行と言語名の対応）
	@param path ファイルのパス
	@return 言語名の並び（当たらなければ空，先頭行を読めず決まらなければ `None`）
	"""
	lowered: str = path.name.translate(ASCII_LOWER)
	if lowered in rules["filenames"]:
		# ファイル名に当たる言語名の返戻
		return rules["filenames"][lowered]
	absolute: str = os.path.abspath(path).replace("\\", "/").translate(ASCII_LOWER)
	for entry in rules["filename_patterns"]:
		if re.search(entry["pattern"], absolute, re.ASCII):
			# ファイル名の型に当たる言語名の返戻
			return entry["languages"]
	matched: list[str] = [extension for extension in rules["extensions"] if lowered.endswith(extension)]
	if matched:
		# 最も長く一致する拡張子に当たる言語名の返戻
		return rules["extensions"][max(matched, key=len)]
	try:
		line: str = first_line(path)
	except OSError:
		# 決まらない事の返戻
		return None
	for entry in rules["first_lines"]:
		if re.search(entry["pattern"] if entry["pattern"].startswith("^") else "^" + entry["pattern"], line, re.ASCII):
			# 先頭行に当たる言語名の返戻
			return entry["languages"]
	# 関連付の無い事の返戻
	return []

def is_readable(path: str|Path) -> bool:
	"""
	ファイルを読めるかの判定関数
	権限の照会の結果は OS に依って異なる為，実際に開いて決める
	@param path ファイルのパス
	@return 読める場合は `True`
	"""
	try:
		with open(path, "rb"):
			pass
	except OSError:
		# 読めない事の返戻
		return False
	# 読める事の返戻
	return True

def readable_text(path: str|Path) -> str|None:
	"""
	通常のファイルの本文の読込関数
	@param path ファイルのパス
	@return UTF-8 の本文（通常のファイルでないか，読めないか，UTF-8 でなければ `None`）
	"""
	if file_kind(path) != stat.S_IFREG:
		# 通常のファイルでない事の返戻
		return None
	try:
		# 本文の返戻
		return Path(path).read_text(encoding="UTF-8")
	except (OSError, UnicodeError):
		# 読めない事の返戻
		return None

def has_link(path: str) -> bool:
	"""
	パスがシンボリックリンクを経るかの判定関数
	@param path ファイル又はディレクトリーのパス
	@return 経る場合は `True`
	"""
	absolute: Path = Path(path).absolute()
	# リンクの有無の返戻
	return any(os.path.islink(part) for part in [absolute, *absolute.parents])

def supported_targets(rules: dict[str, object], targets: list[str]) -> tuple[list[str], list[str]]:
	"""
	対象の振分関数
	ディレクトリーと，扱う言語のファイルを残し，リンクを経るパスと調べれないパスは診断を `shavefmt` に任せて残す
	@param rules 規則の表
	@param targets 対象のパス
	@return 残す対象と除いた対象
	"""
	kept: list[str] = []
	dropped: list[str] = []
	for target in targets:
		kind: int|None = file_kind(target)
		(
			kept if
			has_link(target) or kind in (stat.S_IFDIR, None) or kind == stat.S_IFREG and languages_of_path(rules, Path(target)) != [] else
			dropped
		).append(target)
	# 振り分けた対象の返戻
	return kept, dropped

def target_files(rules: dict[str, object], targets: list[str]) -> list[tuple[str, list[str]]]:
	"""
	対象のファイルと言語名の取得関数
	Shave Format と同じくシンボリックリンクと名前で除外する物を辿らず，名前・型・拡張子・先頭行で決める
	@param rules 規則の表（名前・型・拡張子・先頭行と言語名，走査で除外する名前の型）
	@param targets `supported_targets` が残した対象のパス
	@return ファイルのパスと，規約の「対象」の言語名の並び（読めず言語の決まらないファイル，一覧を読めないディレクトリーとリンクを経るパスは空）
	"""
	excluded: dict[str, list[str]] = rules["excluded"]
	files: list[tuple[str, list[str]]] = []
	for target in targets:
		if has_link(target):
			files.append((target, []))
			continue
		if file_kind(target) != stat.S_IFDIR:
			files.append((target, languages_of_path(rules, Path(target)) or []))
			continue
		for directory, folders, names in os.walk(target, onerror=lambda error: files.append((error.filename, []))):
			folders[:] = sorted(
				folder for folder in folders if not os.path.islink(os.path.join(directory, folder)) and not any(
					fnmatch.fnmatch(folder.lower(), pattern.lower()) for pattern in
					excluded["anywhere"] + (excluded["top"] if directory == target else [])
				)
			)
			for name in sorted(names):
				path: str = os.path.join(directory, name)
				if (
					file_kind(path) in (stat.S_IFREG, None) and not os.path.islink(path) and
					not any(fnmatch.fnmatchcase(name, pattern) for pattern in excluded["files"]) and
					(languages := languages_of_path(rules, Path(path))) != []
				):
					files.append((path, languages or []))
	# ファイルと言語名の返戻
	return files

def languages_of(files: list[tuple[str, list[str]]]) -> set[str]:
	"""
	対象のファイルの言語名の集合の取得関数
	@param files ファイルのパスと言語名の並び
	@return 規約の「対象」の言語名の集合
	"""
	# 言語名の集合の返戻
	return {language for _, languages in files for language in languages}

def split_sections(text: str) -> dict[str, tuple[str, str]]:
	"""
	規約の節毎の本文の分割関数
	コード例の中の行は見出として読まない
	@param text 規約の全文
	@return 節番号から題と本文への対応
	"""
	sections: dict[str, tuple[str, str]] = {}
	current: str|None = None
	lines: list[str] = []
	in_code: bool = False
	for line in text.splitlines():
		if line.startswith("```"):
			in_code ^= True
		if not in_code and (match := SECTION_HEAD.match(line)):
			if current:
				sections[current] = sections[current][0], "\n".join(lines)
			current = match.group(1)
			sections[current] = match.group(2), ""
			lines = [line]
		elif not in_code and line.startswith("# ") and current:
			sections[current] = sections[current][0], "\n".join(lines)
			current = None
		elif current:
			lines.append(line)
	if current:
		sections[current] = sections[current][0], "\n".join(lines)
	# 節の対応の返戻
	return sections

def unnumbered_parts(text: str) -> list[str]:
	"""
	本文を持つが抜粋に入らない，節番号の無い部分の取得関数
	@param text 規約の全文
	@return 見出の題の並び（最初の見出より前の本文は `the text before the first heading`）
	"""
	parts: dict[str, None] = {}
	head: str|None = "the text before the first heading"
	for line in CODE_BLOCK.sub("", text).splitlines():
		if re.match(r"#{1,2} ", line):
			head = None if SECTION_HEAD.match(line) else line.lstrip("# ")
		elif line.strip() and head is not None:
			parts[head] = None
	# 見出の題の返戻
	return list(parts)

def applies(body: str, languages: set[str]) -> bool:
	"""
	節が対象の言語に当たるかの判定関数
	対象欄の版の注記（`C++ (C++17+)` の括弧）は言語名に含めない
	@param body 節の本文
	@param languages 対象の言語名の集合
	@return 当たる場合は `True`
	"""
	match: re.Match[str]|None = re.search(r"^\*\*対象\*\*：(.*)$", body, re.M)
	if match is None or "全言語共通" in match.group(1):
		# 対象を限らない節の返戻
		return True
	# 対象の言語との重なりの返戻
	return bool(languages & {re.sub(r"\s*\(.*?\)", "", name).strip() for name in match.group(1).split(",")})

def named_languages(label: str) -> set[str]|None:
	"""
	見出・表の行頭の欄・箇条の札が挙げる言語名の取得関数
	@param label 見出の題，表の行頭の欄又は箇条の太字の札
	@return 言語名だけを挙げる札なら其の言語名の集合，其れ以外は `None`
	"""
	names: list[str] = [
		name for name in re.split(r"\s*(?:,|/|・|及び)\s*", re.sub(r"\s*\(.*?\)", "", re.sub(r"[`*]", "", label)).strip()) if name
	]
	# 全て言語名の札の言語名の返戻
	return set(names) if names and all(name in FENCES for name in names) else None

def trim_languages(body: str, languages: set[str]) -> str:
	"""
	節の中の他の言語だけに当たる小見出・表の行・箇条・注意の除去関数
	札が言語名だけを挙げ，対象の言語を含まない部分を除く
	@param body 節の本文
	@param languages 対象の言語名の集合
	@return 他の言語だけの部分を除いた本文
	"""
	kept: list[str] = []
	skipped: int = 0
	in_code: bool = False
	for line in body.splitlines():
		if line.startswith("```"):
			in_code ^= True
		heading: re.Match[str]|None = None if in_code else re.match(r"^(#{3,6}) (.*)$", line)
		if heading and skipped and len(heading.group(1)) <= skipped:
			skipped = 0
		if heading and not skipped and (named := named_languages(heading.group(2))) is not None and not named & languages:
			skipped = len(heading.group(1))
		if skipped:
			continue
		label: re.Match[str]|None = (
			None if in_code else re.match(r"^(?:\|\s*([^|]+?)\s*\||\s*- \*\*([^*]+)\*\*\s*[：:]|\*\*注意 \(([^)]+)\)\*\*)", line)
		)
		named: set[str]|None = label and named_languages(next(group for group in label.groups() if group))
		if named is None or named & languages:
			kept.append(line)
	# 他の言語だけの部分を除いた本文の返戻
	return "\n".join(kept)

def trim_examples(body: str, languages: set[str]) -> str:
	"""
	節の中の他の言語のコード例の除去関数
	見出毎の例の組に対象の言語のコード例が在れば他の言語の例を除き，無ければ最初に現れる１つの言語の例だけを残す（例の無い言語へ規則の読方を残す為）
	@param body 節の本文
	@param languages 対象の言語名の集合
	@return コード例を絞った本文
	"""
	targets: set[str] = {tag for language in languages for tag in FENCES.get(language, ())}
	blocks: list[tuple[int, int, str]] = [(match.start(), match.end(), match.group(1)) for match in CODE_BLOCK.finditer(body)]
	headings: list[int] = [
		match.start() for match in re.finditer(r"^#{2,6} ", body, re.M) if not any(
			start < match.start() < end for start, end, _ in blocks
		)
	]
	groups: dict[int, list[tuple[int, int, str]]] = {}
	for block in blocks:
		groups.setdefault(sum(heading < block[0] for heading in headings), []).append(block)
	removed: list[tuple[int, int]] = []
	for group in groups.values():
		tags: set[str] = targets if any(tag in targets for _, _, tag in group) else {next((tag for _, _, tag in group if tag), "")}
		removed.extend((start, end) for start, end, tag in group if tag and tag not in tags)
	kept: str = body
	for start, end in sorted(removed, reverse=True):
		kept = kept[:start] + kept[end:]
	# 他の言語の例を除いた本文の返戻
	return kept

def comment_languages(files: list[tuple[str, list[str]]]) -> list[tuple[str, str]]:
	"""
	ファイル毎のコメントを読む言語名の選択関数
	ファイルの言語名の内，コメントの字句解析の設定を持つ最初の物を選ぶ（`.jsonc` は `JSON` でなく `JSONC`）
	@param files ファイルのパスと言語名の並び
	@return ファイルのパスと言語名の並び
	"""
	# 字句解析の設定を持つ言語名の返戻
	return [
		(path, next((language for language in languages if language in notation.SYNTAXES), languages[0])) for path, languages in files
	]

def main() -> int:
	"""
	整形の書込，検査，規約の抜粋，表記の候補と照合の実行関数
	@return 終了状態（0：整形の差分・警告・`shavefmt` の診断・確定の表記の候補（`--compare` は照合の変化と照合出来ないファイル）が無い，1：何れかが在る，2：実行ファイルが無い，規約の原文を読めない又は使方の誤り）
	"""
	args: list[str] = sys.argv[1:]
	is_check_only: bool = "--check" in args
	is_compare_only: bool = "--compare" in args
	is_new_record: bool = "--new" in args
	rules: dict[str, object] = json.loads((SKILL_ROOT / "references" / "rules.json").read_text(encoding="UTF-8"))
	named: list[str] = [arg for arg in args if arg not in ("--check", "--compare", "--new")]
	targets, dropped = supported_targets(rules, named)
	if missing := [target for target in named if not os.path.lexists(target)]:
		print(f"Missing: {', '.join(missing)}. Check the paths and rerun.", file=sys.stderr)
		# 対象が無い事の返戻
		return 2
	for target in dropped:
		print(f"Not a target: {target} (a file type Shave Format does not handle).")
	if not targets or is_check_only + is_compare_only + is_new_record > 1:
		print(
			"Usage: python3 scripts/apply_standards.py [--check|--compare|--new] <file or directory>... (no target that Shave Format handles, or more than one option).",
			file=sys.stderr
		)
		# 使方の誤りの返戻
		return 2
	resolved: list[Path] = sorted({Path(target).resolve() for target in targets})
	# 同じファイルを重ねて指定しても，リンクを経ない物を選んで１度だけ扱う
	files: list[tuple[str, list[str]]] = list(
		{os.path.realpath(entry[0]): entry for entry in sorted(target_files(rules, targets), key=lambda entry: not has_link(entry[0]))}
		.values()
	)
	# 対象の中のディレクトリーに別の規約が在れば，其の下のファイルは別の組とする
	roots: set[Path] = {path if file_kind(path) == stat.S_IFDIR else path.parent for path in resolved}
	groups: dict[Path, list[Path]] = {}
	for directory in sorted({Path(path).resolve().parent for path, _ in files} or roots):
		nearest: Path = next(
			(folder for folder in [directory, *directory.parents] if folder in roots or os.path.lexists(folder / "CODING_STANDARDS.md")),
			directory
		)
		groups.setdefault(standards_path(nearest), []).append(directory)
	if len(groups) > 1:
		print("The targets follow different standards. Run each group on its own:", file=sys.stderr)
		for source, members in groups.items():
			# 別の組のディレクトリーを中に含む物は，再実行で混ざらない様に直下のファイルで示す
			others: list[Path] = [directory for key, folders in groups.items() if key != source for directory in folders]
			shown: list[str] = [
				part for folder in members for part in (
					[path for path, _ in files if Path(path).resolve().parent == folder] if
					any(other.is_relative_to(folder) for other in others) else
					[str(folder)]
				)
			]
			print(f"{source}: {', '.join(shown)}", file=sys.stderr)
		# 規約の異なる対象が混ざる事の返戻
		return 2
	standards: Path = next(iter(groups))
	standards_text: str|None = readable_text(standards)
	if standards_text is None:
		print(f"Cannot read the standards: {standards} (it must be a regular UTF-8 file).", file=sys.stderr)
		# 規約の原文を読めない事の返戻
		return 2
	# コメントの候補と照合は，読めて言語の決まるファイルから取る
	unreadable: list[str] = [path for path, languages in files if not languages or not is_readable(path)]
	sources: list[tuple[str, str]] = comment_languages([entry for entry in files if entry[0] not in unreadable])
	digest: str = hashlib.sha256(os.fsencode("\0".join(map(str, resolved)))).hexdigest()[:12]
	snapshot: Path = PRIVATE_ROOT / f"apply-standards-{digest}-comments.json"
	if is_compare_only:
		changes: list[str] = notation.compare(snapshot, sources, notation.load(str(standards)))
		for line in changes:
			print(line)
		for path in unreadable:
			print(f"Cannot compare: {path} (unreadable, or reached through a symbolic link).")
		# 照合の変化と，照合出来ないファイルの有無の返戻
		return 1 if len(changes) > 1 or unreadable or not snapshot.is_file() else 0
	binary: str|None = find_binary()
	if binary is None:
		print(
			"shavefmt not found. Install the CLI from https://github.com/FugoShimizu/ShaveFormat/releases or the VS Code extension.",
			file=sys.stderr
		)
		# 実行ファイルが無い事の返戻
		return 2
	# 書込は其の儘整形後の警告・見送・部分整形も出す為，検査は書込と別に走らせない
	checked: subprocess.CompletedProcess[str] = subprocess.run(
		[binary, "-c" if is_check_only else "-w", "--", *targets],
		capture_output=True,
		encoding="UTF-8",
		errors="backslashreplace"
	)
	if not is_check_only and checked.stdout.strip():
		print(checked.stdout.strip().splitlines()[-1])
	warnings: list[tuple[str, str, str, str]] = []
	unread: list[str] = []
	for line in checked.stderr.splitlines():
		if match := WARNING_LINE.match(line):
			section: str = next((rule["section"] for rule in rules["warnings"] if re.fullmatch(rule["pattern"], match.group(3))), "?")
			warnings.append((section, match.group(1), match.group(2), match.group(3)))
		elif line:
			print(line)
			if not line.startswith("[notice]"):
				unread.append(line)
	pending: list[str] = [
		line for line in checked.stdout.splitlines() if line.startswith(("Would format:", "Would partially format:"))
	]
	counts: dict[str, int] = {kind: int(number) for number, kind in SUMMARY_COUNT.findall(checked.stdout)}
	for line in pending:
		print(line)
	for section, place, kind, message in sorted(warnings, key=lambda warning: (section_key(warning[0]), *warning[1:])):
		print(f"[{section}] {place} {kind}: {message}")
	# プロジェクトの規約が在れば其の言語の条項に従い，同梱の規約では日本語の説明文が在るファイルだけに日本語の規則を当てる
	notation_rules: notation.Notation = notation.load(str(standards))
	japanese: set[str] = {
		path for path, language in sources if standards != BUNDLED_STANDARDS or notation.has_japanese([(path, language)])
	}
	# 表記の候補は整形の後のコメントから取る
	candidates: list[notation.Candidate] = [
		candidate for path, language in sources for candidate in
		notation.file_candidates(path, language, notation_rules, path in japanese)
	]
	fixed: int = sum(not candidate.judged for candidate in candidates)
	for line in notation.report(candidates):
		print(line)
	# 規約の例外で残せる要確認は，検査を止めずに件数で示す
	violations: int = sum(kind == "Violation" for _, _, kind, _ in warnings)
	is_clean: bool = not violations and not checked.returncode and not unread and not any(counts.values()) and not fixed
	if is_check_only:
		print(
			f"OK: no formatting differences, violations, shavefmt diagnostics or definite notation candidates. Reviews kept: {len(warnings) - violations}." if
			is_clean else
			f"Remaining: formatting differences {len(pending)}, violations {violations}, reviews {len(warnings) - violations}, shavefmt diagnostics {len(unread)} (including skipped {counts.get('skipped', 0)}, partial {counts.get('partial', 0)}), definite notation candidates {fixed}."
		)
		if is_clean:
			notation.close_snapshot(snapshot)
		# 検査の結果の返戻
		return 0 if is_clean else 1
	if unreadable:
		print(
			"Comparison baseline: not recorded, because a path is unreadable or reached through a symbolic link (make it readable or pass the link target, then rerun)."
		)
	elif notation.save_snapshot(snapshot, sources, is_new_record):
		print(f"Comparison baseline: {snapshot} (recorded the formatted comments). Run `--compare` after editing.")
	else:
		recorded: str = json.loads(snapshot.read_text(encoding="UTF-8")).get("time", "?")
		print(
			f"Comparison baseline: {snapshot} (kept the record of the unfinished work started at {recorded}). Rerun with `--new` if this is different work."
		)
	sections: dict[str, tuple[str, str]] = split_sections(standards_text)
	print(f"Warnings: {len(warnings)}.")
	if not sections:
		print(
			f"No numbered sections (`## 1.1 Title`) in {standards}, so no excerpt was written. Read that file itself, and check the targets against all of it. The section numbers of the warnings refer to {BUNDLED_STANDARDS}."
		)
		# 差分・警告・見送・部分整形の有無の返戻
		return 0 if is_clean else 1
	bundled_parts: list[str] = unnumbered_parts(BUNDLED_STANDARDS.read_text(encoding="UTF-8"))
	if unnumbered := [part for part in unnumbered_parts(standards_text) if part not in bundled_parts]:
		print(
			f"Also read these parts of {standards}, which have no section number and are not in the excerpt: {', '.join(unnumbered)}."
		)
	languages: set[str] = languages_of(files)
	unchecked: list[str] = [
		number for language, numbers in rules["unchecked"].items() if language in languages for number in numbers
	]
	# 自動整形の規定が節の一部に在っても，残りの規則を照らす為に対象の言語に当たる全ての節を抜き出す
	omitted: list[str] = (
		[] if
		japanese or standards != BUNDLED_STANDARDS else
		[notation_rules.number[role] for role in notation.JAPANESE_ROLES if role in notation_rules.number]
	)
	needed: list[str] = sorted(
		{number for number in sections if number not in omitted and applies(sections[number][1], languages)} |
		{section for section, _, _, _ in warnings if section in sections} |
		{candidate.section for candidate in candidates if candidate.section in sections},
		key=section_key
	)
	manual: set[str] = {number for number in [*rules["manual"], *unchecked] if number in needed}
	excerpt: str
	japanese_excerpt: str
	excerpt, japanese_excerpt = (
		"\n\n".join(trim_examples(trim_languages(sections[number][1], languages), languages) for number in numbers) for numbers in
		(needed, omitted)
	)
	output: Path = PRIVATE_ROOT / f"apply-standards-{digest}.md"
	output.write_text(f"<!-- Standards: {standards} -->\n\n{excerpt}\n", encoding="UTF-8")
	print(
		f"Sections to check in full ({', '.join(sorted(languages)) or 'all languages'}; no automatic formatting): " +
		", ".join(f"{number} {sections[number][0]}" for number in needed if number in manual) + "."
	)
	print(
		"Sections to check for rules formatting does not satisfy: " +
		", ".join(f"{number} {sections[number][0]}" for number in needed if number not in manual) + "."
	)
	if omitted:
		japanese_output: Path = PRIVATE_ROOT / f"apply-standards-{digest}-japanese.md"
		japanese_output.write_text(f"<!-- Standards: {standards} -->\n\n{japanese_excerpt}\n", encoding="UTF-8")
		print(
			f"Omitted because the targets contain no Japanese text: {', '.join(omitted)}. Keep the comments in their language. Read {japanese_output} only to write Japanese."
		)
	print(f"Standards excerpt: {output} ({len(needed)} sections, {len(excerpt)} characters). Do not read the full standards.")
	# 差分・警告・見送・部分整形・確定の表記の候補の有無の返戻
	return 0 if is_clean else 1

if __name__ == "__main__":
	sys.exit(main())
