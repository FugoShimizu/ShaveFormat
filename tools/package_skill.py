#! /usr/bin/env python3
"""規約準拠のスキルの規則の表の書出と配布用の ZIP の作成
実行：`python3 tools/package_skill.py <リポジトリーの直下> <出力の ZIP>|--write`
"""

from generate_vscode_languages import glob_regex

import json
import re
import sys
import zipfile

from pathlib import Path

SKILL: str = "apply-standards"
# 警告の在る節の内，言語に依り Shave Format が生成も検査もしない節（Python のドキュメンテーション文字列は整形仕様 5.6 の逐語領域で，ドキュメントの生成と警告の対象に為らない）
UNCHECKED: dict[str, list[str]] = {"Python": ["11.4"]}

def table_rows(spec: str, heading: str) -> list[list[str]]:
	"""整形仕様の見出の直後の表の行の取得関数
	引数：
		spec: 整形仕様の全文
		heading: 見出の正規表現
	戻値：
		見出行と区切行を除く各行のセル
	送出例外：
		ValueError: 表が見付からない場合
	"""
	match: re.Match[str]|None = re.search(heading + r".*?\n(\|.*?)(?:\n\n|\Z)", spec, re.M | re.S)
	if match is None:
		raise ValueError(f"整形仕様に表が見付からない：{heading}")
	# 各行のセルの返戻
	return [[cell.strip() for cell in row.split("|")[1:-1]] for row in match.group(1).splitlines()[2:]]

def message_pattern(cell: str) -> str:
	"""警告の文面の雛形から照合用の正規表現への変換関数
	引数：
		cell: 9.2.3 の表の分類と文面のセル（`` 違反<br>`…` ``）
	戻値：
		文面の全体に一致する正規表現
	"""
	template: str = cell.split("<br>", 1)[1].strip()
	template = template[3:-3] if template.startswith("`` ") else template[1:-1]
	# 置換値を任意の文字列とした正規表現の返戻
	return re.sub(r"\\\{\w+\\\}", ".+?", re.escape(template))

def inclusions(standards: str) -> dict[str, str]:
	"""規約の言語の包含の取得関数
	規約の「JavaScript は JSX，… を其々含む」の文から，含まれる言語名と含む言語名の対応を作る
	引数：
		standards: 規約の全文
	戻値：
		含まれる言語名から含む言語名への対応
	送出例外：
		ValueError: 包含の文が見付からない場合
	"""
	match: re.Match[str]|None = re.search(r"^(.*)を其々含む", standards, re.M)
	if match is None:
		raise ValueError("規約に言語の包含の文が見付からない")
	# 含まれる言語名と含む言語名の対応の返戻
	return {child: parent for parent, child in re.findall(r"(\w+) は (\w+)", match.group(1))}

def rules(spec: str, standards: str, associations: dict[str, object]) -> dict[str, object]:
	"""警告と規約の節の対応，自動で扱わない節，名前・拡張子・先頭行と言語名，走査で除外する名前の表の作成関数
	引数：
		spec: 整形仕様の全文
		standards: 規約の全文
		associations: VS Code の言語 ID 毎の関連付と先頭行の登録順 (`tools/vscode-languages.json`)
	戻値：
		スクリプトが読む規則の表
	"""
	warnings: list[dict[str, str]] = [
		{"id": row[0].split("<br>")[0].strip("`"), "section": row[1], "pattern": message_pattern(row[3])} for row in
		table_rows(spec, r"^### 9\.2\.3 ")
	]
	# 自動整形の規定が無い節（警告だけの節は其の節の一部だけを確かめる）
	manual: list[str] = []
	for row in table_rows(spec, r"^# 附属書 B"):
		if row[1] == "—":
			first, _, last = row[0].split()[0].partition("~")
			chapter, start = first.split(".")
			manual.extend(f"{chapter}.{minor}" for minor in range(int(start), int(last.split(".")[-1] if last else start) + 1))
	included: dict[str, str] = inclusions(standards)
	languages: dict[str, dict[str, list[str]]] = associations["languages"]
	by_id: dict[str, list[str]] = {}
	extensions: dict[str, list[str]] = {}
	filenames: dict[str, list[str]] = {}
	for row in table_rows(spec, r"^## 3\.1 "):
		names: list[str] = [name.strip() for name in row[0].split("/")]
		for language in re.findall(r"`([^`]+)`", row[1]):
			# 言語 ID の方言を分ける行は ID の方言と其れを含む言語，１つの言語の行は同じ読みで扱う方言を含む
			chosen: list[str] = [name for name in names if name.lower() == language] if len(names) > 1 else names
			read: list[str] = (
				chosen + [included[name] for name in chosen if name in included] if
				len(names) > 1 else
				names + [child for child, parent in included.items() if parent in names]
			)
			by_id[language] = read
		for extension in re.findall(r"`([^`]+)`", row[2]):
			if len(names) > 1:
				# 方言を分ける行は拡張子の方言と其れを含む言語
				chosen: list[str] = [name for name in names if extension.lstrip(".").upper() == name.upper()]
				extensions[extension] = chosen + [included[name] for name in chosen if name in included]
			else:
				# １つの言語の行は同じ読みで扱う方言を含む
				extensions[extension] = names + [child for child, parent in included.items() if parent in names]
	# 製品と同じく長い関連付から確定し，対応外の言語も空の並びとして先頭行での判定を止める
	patterns: list[dict[str, object]] = []
	for kind in "filenames", "filenamePatterns", "extensions":
		entries: list[tuple[str, str]] = sorted(
			{(value.lower(), name) for name, entry in languages.items() for value in entry[kind]},
			key=lambda item: (-len(item[0]), item)
		)
		resolved: dict[str, list[str]] = {}
		for value, name in entries:
			resolved.setdefault(value, by_id.get(name, []))
		if kind == "filenamePatterns":
			patterns = [{"pattern": glob_regex(value), "languages": names} for value, names in resolved.items()]
		elif kind == "filenames":
			filenames = resolved
		else:
			extensions.update(resolved)
	# 後に登録した先頭行を先に照合する優先順
	first_lines: list[dict[str, object]] = [
		{"pattern": languages[name]["firstLine"][index], "languages": by_id.get(name, [])} for name, index in
		reversed(associations["first_line_order"])
	]
	# 走査で名前に依り除外する物の `fnmatch` の型（全階層のディレクトリー・指定したディレクトリーの直下のディレクトリー・ファイルの順の行）
	anywhere, top, files = (
		([".*"] if "点で始まる" in row[1] else []) + re.findall(r"`([^`]+)`", row[1]) for row in table_rows(spec, r"^## 11\.2 ")
	)
	excluded: dict[str, list[str]] = {"anywhere": anywhere, "top": top, "files": files}
	# 規則の表の返戻
	return {
		"warnings": warnings,
		"manual": manual,
		"unchecked": UNCHECKED,
		"extensions": extensions,
		"filenames": filenames,
		"filename_patterns": patterns,
		"first_lines": first_lines,
		"excluded": excluded
	}

def main() -> int:
	"""規則の表の書出，同梱物の照合と配布用の ZIP の作成関数
	`--write` は規則の表を書き出し，其れ以外は同梱の規約と規則の表がリポジトリーの原本と一致する場合だけ ZIP を作る
	戻値：
		終了状態（0：成功，1：同梱物が原本と食い違う，2：使方のエラー）
	"""
	args: list[str] = sys.argv[1:]
	if len(args) != 2:
		print("使い方：python3 tools/package_skill.py <リポジトリーの直下> <出力の ZIP>|--write", file=sys.stderr)
		# 使方のエラーの返戻
		return 2
	root: Path = Path(args[0])
	source: Path = root / "skills" / SKILL
	table: dict[str, object] = rules(
		(root / "docs" / "formatter_spec.md").read_text(encoding="UTF-8"),
		(root / "CODING_STANDARDS.md").read_text(encoding="UTF-8"),
		json.loads((root / "tools" / "vscode-languages.json").read_text(encoding="UTF-8"))
	)
	standards: Path = source / "references" / "CODING_STANDARDS.md"
	copy: Path = source / "references" / "rules.json"
	if args[1] == "--write":
		copy.write_text(json.dumps(table, ensure_ascii=False, indent="\t") + "\n", encoding="UTF-8")
		# 書出の成功の返戻
		return 0
	# 規約はバイト列で，規則の表は整形の差を除く為に読んだ値で比べる
	stale: list[str] = [
		path.name for path, current in (
			(standards, standards.is_file() and standards.read_bytes() == (root / "CODING_STANDARDS.md").read_bytes()),
			(copy, copy.is_file() and json.loads(copy.read_text(encoding="UTF-8")) == table)
		) if not current
	]
	if stale:
		print(
			f"skills/{SKILL}/references の {'・'.join(stale)} が原本と食い違う．規約は直下の CODING_STANDARDS.md を写し，規則の表は --write で書き出す",
			file=sys.stderr
		)
		# 同梱物の食い違いの返戻
		return 1
	with zipfile.ZipFile(args[1], "w", zipfile.ZIP_DEFLATED) as archive:
		for path in sorted(source.rglob("*")):
			if path.is_file() and "__pycache__" not in path.parts:
				archive.write(path, f"{SKILL}/{path.relative_to(source).as_posix()}")
		archive.write(root / "LICENSE", f"{SKILL}/LICENSE")
	# 成功の返戻
	return 0

if __name__ == "__main__":
	sys.exit(main())
