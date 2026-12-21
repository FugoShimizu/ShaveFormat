#! /usr/bin/env python3
"""Shave Format の適用と，規約の警告・照らす節の抜粋・コメントの表記の候補
実行：`python3 scripts/apply_standards.py [--check|--compare|--new] <ファイル又はディレクトリー>...`
"""

from __future__ import annotations

import fnmatch
import hashlib
import json
import os

from pathlib import Path

import platform
import re
import subprocess
import sys
import tempfile

# スキルのディレクトリーへ `__pycache__` を作らず，バイトコードは一時ディレクトリーに置く
sys.pycache_prefix = os.path.join(tempfile.gettempdir(), "apply-standards-cache")

sys.path.insert(0, str(Path(__file__).resolve().parent))

import notation

SKILL_ROOT: Path = Path(__file__).resolve().parent.parent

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

def find_binary() -> str|None:
	"""
	`shavefmt` の実行ファイルの探索関数
	環境変数 `SHAVEFMT`，`PATH` の絶対パスの項目，VS Code の拡張機能の同梱の実行ファイルの順に探す（作業ディレクトリーの実行ファイルは使わない）
	@return 実行ファイルのパス（見付からなければ `None`）
	"""
	if (configured := os.environ.get("SHAVEFMT")) and Path(configured).is_file():
		# 環境変数で指定した実行ファイルの返戻
		return configured
	suffix: str = ".exe" if sys.platform == "win32" else ""
	for entry in os.environ.get("PATH", "").split(os.pathsep):
		if os.path.isabs(entry) and os.access(candidate := os.path.join(entry, f"shavefmt{suffix}"), os.X_OK):
			# `PATH` の実行ファイルの返戻
			return candidate
	# Windows の拡張機能は Arm でも x64 の実行ファイルを使う
	arch: str = "arm64" if sys.platform != "win32" and platform.machine().lower() in ("arm64", "aarch64") else "x64"
	name: str = f"shavefmt-{sys.platform}-{arch}{suffix}"
	for root in (Path.home() / folder / "extensions" for folder in (".vscode", ".vscode-insiders", ".vscode-server")):
		obsolete: Path = root / ".obsolete"
		removed: dict[str, bool] = json.loads(obsolete.read_text(encoding="utf-8")) if obsolete.is_file() else {}
		candidates: list[Path] = [
			directory for directory in root.glob("foogoo.shavefmt-*") if EXTENSION_DIR.match(directory.name) and
			directory.name not in removed and (directory / "bin" / name).is_file()
		]
		if candidates:
			# 最も新しい拡張機能の同梱の実行ファイルの返戻
			return str(max(candidates, key=version_key) / "bin" / name)
	# 見付からない事の返戻
	return None

def standards_path(targets: list[str]) -> Path:
	"""
	規約の原文の探索関数
	最初の対象（ディレクトリーなら其れ自身）から親を辿り，リポジトリーの直下（`.git` の在る所）迄にプロジェクトの `CODING_STANDARDS.md` が在れば其れを，無ければ同梱の物を使う
	@param targets 対象のパス
	@return 規約の原文のパス
	"""
	start: Path = Path(targets[0]).resolve()
	for directory in [start, *start.parents] if start.is_dir() else start.parents:
		if (candidate := directory / "CODING_STANDARDS.md").is_file():
			# プロジェクトの規約の返戻
			return candidate
		if (directory / ".git").exists():
			break
	# 同梱の規約の返戻
	return SKILL_ROOT / "references" / "CODING_STANDARDS.md"

def languages_of_name(name: str, rules: dict[str, object]) -> list[str]:
	"""
	ファイル名に当たる言語名の取得関数
	Shave Format と同じくファイル名，拡張子の順に大文字・小文字を区別せずに決める
	@param name ファイル名
	@param rules 規則の表（ファイル名と拡張子の言語名の対応）
	@return 言語名の並び（当たらなければ空）
	"""
	lowered: str = name.lower()
	if lowered in rules["filenames"]:
		# ファイル名に当たる言語名の返戻
		return rules["filenames"][lowered]
	matched: list[str] = [extension for extension in rules["extensions"] if lowered.endswith(extension)]
	# 最も長く一致する拡張子に当たる言語名の返戻
	return rules["extensions"][max(matched, key=len)] if matched else []

def supported_targets(targets: list[str], rules: dict[str, object]) -> tuple[list[str], list[str]]:
	"""
	対象の振分関数
	ディレクトリーと言語の決まるファイルを残し，無いパスと言語の決まらないファイルを除く
	@param targets 対象のパス
	@param rules 規則の表
	@return 残す対象と除いた対象
	"""
	kept: list[str] = []
	dropped: list[str] = []
	for target in targets:
		path: Path = Path(target)
		(kept if path.is_dir() or path.is_file() and languages_of_name(path.name, rules) else dropped).append(target)
	# 振り分けた対象の返戻
	return kept, dropped

def target_files(targets: list[str], rules: dict[str, object]) -> list[tuple[str, list[str]]]:
	"""
	対象のファイルと言語名の取得関数
	Shave Format と同じくシンボリックリンクと名前で除外する物を辿らず，ファイル名・拡張子で決める
	@param targets 対象のパス
	@param rules 規則の表（ファイル名・拡張子の言語名と，整形仕様 11.2 の走査で除外する名前の型）
	@return ファイルのパスと，規約の「対象」の言語名の並び
	"""
	excluded: dict[str, list[str]] = rules["excluded"]
	files: list[tuple[str, list[str]]] = []
	for target in targets:
		if not Path(target).is_dir():
			files.append((target, languages_of_name(Path(target).name, rules)))
			continue
		for directory, folders, names in os.walk(target):
			folders[:] = sorted(
				folder for folder in folders if not os.path.islink(os.path.join(directory, folder)) and not any(
					fnmatch.fnmatch(folder.lower(), pattern.lower()) for pattern in
					excluded["anywhere"] + (excluded["top"] if directory == target else [])
				)
			)
			files.extend(
				(os.path.join(directory, name), languages) for name in sorted(names) if not os.path.islink(os.path.join(directory, name)) and
				not any(fnmatch.fnmatchcase(name, pattern) for pattern in excluded["files"]) and (languages := languages_of_name(name, rules))
			)
	# ファイルと言語名の返戻
	return files

def languages_of(files: list[tuple[str, list[str]]]) -> set[str]:
	"""
	対象のファイルの言語名の集合の取得関数
	@param files ファイルのパスと言語名の並び
	@return 規約の「対象」の言語名の集合
	"""
	# 言語名の集合の返戻
	return { language for _, languages in files for language in languages }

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
	return bool(languages & { re.sub(r"\s*\(.*?\)", "", name).strip() for name in match.group(1).split(",") })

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
	targets: set[str] = { tag for language in languages for tag in FENCES.get(language, ()) }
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
		tags: set[str] = targets if any(tag in targets for _, _, tag in group) else { next((tag for _, _, tag in group if tag), "") }
		removed.extend((start, end) for start, end, tag in group if tag and tag not in tags)
	kept: str = body
	for start, end in sorted(removed, reverse=True):
		kept = kept[:start] + kept[end:]
	# 他の言語の例を除いた本文の返戻
	return kept

def comment_languages(files: list[tuple[str, list[str]]]) -> list[tuple[str, str]]:
	"""
	ファイル毎のコメントを読む言語名の選択関数
	ファイルの言語名の内，コメントの字句解析の設定を持つ最初の物（`.jsonc` は `JSON` でなく `JSONC`）を選ぶ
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
	@return 終了状態（0：整形の差分・警告・見送・部分整形・確定の表記の候補（`--compare` は照合の変化）が無い，1：何れかが在る，2：実行ファイルが無い又は使方の誤り）
	"""
	args: list[str] = sys.argv[1:]
	is_check_only: bool = "--check" in args
	is_compare_only: bool = "--compare" in args
	is_new_record: bool = "--new" in args
	rules: dict[str, object] = json.loads((SKILL_ROOT / "references" / "rules.json").read_text(encoding="utf-8"))
	targets, dropped = supported_targets([arg for arg in args if arg not in ("--check", "--compare", "--new")], rules)
	for target in dropped:
		print(f"対象外：{target}（無いパス，又は Shave Format が扱わない種類のファイル）")
	if not targets or is_check_only + is_compare_only + is_new_record > 1:
		print(
			"使方：python3 scripts/apply_standards.py [--check|--compare|--new] <ファイル又はディレクトリー>...（Shave Format が扱う対象が無いか，オプションを２つ以上指定した）",
			file=sys.stderr
		)
		# 使方の誤りの返戻
		return 2
	standards: Path = standards_path(targets)
	files: list[tuple[str, list[str]]] = target_files(targets, rules)
	digest: str = hashlib.sha256("\0".join(str(Path(target).resolve()) for target in targets).encode()).hexdigest()[:12]
	snapshot: Path = Path(tempfile.gettempdir()) / f"apply-standards-{digest}-comments.json"
	if is_compare_only:
		changes: list[str] = notation.compare(snapshot, comment_languages(files), notation.load(str(standards)))
		for line in changes:
			print(line)
		# 照合の変化の有無の返戻
		return 1 if len(changes) > 1 or not snapshot.is_file() else 0
	binary: str|None = find_binary()
	if binary is None:
		print("shavefmt が見付かりません．https://github.com/FugoShimizu/ShaveFormat/releases の CLI か VS Code の拡張機能を導入して下さい", file=sys.stderr)
		# 実行ファイルが無い事の返戻
		return 2
	# 書込は其の儘整形後の警告・見送・部分整形も出す為，検査は書込と別に走らせない
	checked: subprocess.CompletedProcess[str] = (
		subprocess.run([binary, "-c" if is_check_only else "-w", "--", *targets], capture_output=True, text=True)
	)
	if not is_check_only and checked.stdout.strip():
		print(checked.stdout.strip().splitlines()[-1])
	warnings: list[tuple[str, str, str, str]] = []
	unread: list[str] = []
	for line in checked.stderr.splitlines():
		if match := WARNING_LINE.match(line):
			section: str = next((rule["section"] for rule in rules["warnings"] if re.fullmatch(rule["pattern"], match.group(3))), "?")
			warnings.append((section, match.group(1), "違反" if match.group(2) == "Violation" else "要確認", match.group(3)))
		elif line.startswith(("[skip]", "[partial]", "Error:")):
			unread.append(line)
	pending: list[str] = [line for line in checked.stdout.splitlines() if line.startswith("Would format:")]
	counts: dict[str, int] = { kind: int(number) for number, kind in SUMMARY_COUNT.findall(checked.stdout) }
	for line in pending + unread:
		print(line)
	for section, place, kind, message in sorted(warnings, key=lambda warning: (section_key(warning[0]), *warning[1:])):
		print(f"[{section}] {place} {kind} {message}")
	# 表記の候補は整形の後のコメントから取る
	candidates: list[notation.Candidate] = [
		candidate for path, language in comment_languages(files) for candidate in
		notation.file_candidates(path, language, notation.load(str(standards)))
	]
	fixed: int = sum(not candidate.judged for candidate in candidates)
	for line in notation.report(candidates):
		print(line)
	is_clean: bool = not warnings and not checked.returncode and not unread and not any(counts.values()) and not fixed
	if is_check_only:
		print(
			"OK：整形の差分・警告・見送・部分整形・確定の表記の候補は０件" if
			is_clean else
			f"残り：整形の差分 {len(pending)} 件，警告 {len(warnings)} 件，見送 {counts.get('skipped', 0)} 件，部分整形 {counts.get('partial', 0)} 件，確定の表記の候補 {fixed} 件"
		)
		if is_clean:
			notation.close_snapshot(snapshot)
		# 検査の結果の返戻
		return 0 if is_clean else 1
	if notation.save_snapshot(snapshot, comment_languages(files), is_new_record):
		print(f"照合の基準：{snapshot}（整形の後のコメントを記録した）．直した後に --compare で照合する")
	else:
		recorded: str = json.loads(snapshot.read_text(encoding="utf-8")).get("time", "?")
		print(f"照合の基準：{snapshot}（{recorded} に始めた作業の途中の記録を保った）．別の作業なら `--new` を付けて実行し直す")
	sections: dict[str, tuple[str, str]] = split_sections(standards.read_text(encoding="utf-8"))
	languages: set[str] = languages_of(files)
	unchecked: list[str] = [
		number for language, numbers in rules["unchecked"].items() if language in languages for number in numbers
	]
	# 自動整形の規定が節の一部に在っても，残りの規則を照らす為に対象の言語に当たる全ての節を抜き出す
	needed: list[str] = sorted(
		{ number for number in sections if applies(sections[number][1], languages) } |
		{ section for section, _, _, _ in warnings if section in sections } |
		{ candidate.section for candidate in candidates if candidate.section in sections },
		key=section_key
	)
	manual: set[str] = { number for number in [*rules["manual"], *unchecked] if number in needed }
	excerpt: str = "\n\n".join(trim_examples(trim_languages(sections[number][1], languages), languages) for number in needed)
	output: Path = Path(tempfile.gettempdir()) / f"apply-standards-{digest}.md"
	output.write_text(f"<!-- 規約：{standards} -->\n\n{excerpt}\n", encoding="utf-8")
	print(f"警告：{len(warnings)} 件")
	print(
		f"照らす節（{'・'.join(sorted(languages)) or '全言語共通'}に当たる物の内，自動整形の規定が無い節）：" +
		"，".join(f"{number} {sections[number][0]}" for number in needed if number in manual)
	)
	print("整形で満たされない規則を照らす節（其の他の当たる節）：" + "，".join(f"{number} {sections[number][0]}" for number in needed if number not in manual))
	print(f"規約の抜粋：{output}（{len(needed)} 節，{len(excerpt)} 字）．規約の全文は読まず，此のファイルだけを読む")
	# 差分・警告・見送・部分整形・確定の表記の候補の有無の返戻
	return 0 if is_clean else 1

if __name__ == "__main__":
	sys.exit(main())
