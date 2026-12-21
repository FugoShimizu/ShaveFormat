#! /usr/bin/env python3
"""言語の判定の関連付と VS Code の関連付のコピー・整形仕様 3.1 の一致の検査（整形仕様 3.1, 3.2）
製品の名前・型・拡張子・先頭行の関連付は，コピー `tools/vscode-languages.json`（`tools/generate_vscode_languages.py` が VS Code の同梱の拡張から生成）から生成した `src/Util/VscodeAssociations.hpp` だけが持つ為，其のヘッダーがコピーの生成結果と一致する事を確かめる
又，整形仕様 3.1 の表の各言語の拡張子を，VS Code が関連付ける言語はコピーの拡張子と，関連付けない言語は `src/Util/Lang.cpp` の整形仕様 3.1 の拡張子の表と照合し，表の言語 ID が全て `Lang::FromId` の表に在る事を確かめる
実行：`python3 tools/verify_language_associations.py`
"""

from generate_vscode_languages import first_line_header

import json

from pathlib import Path

import re
import sys

ROOT: Path = Path(__file__).resolve().parent.parent

def spec_rows(spec: str) -> list[tuple[list[str], set[str]]]:
	"""整形仕様 3.1 の言語の表の読取
	本文長 N に対し O(N)
	引数：
		spec: 整形仕様の本文
	戻値：
		表の行毎の言語 ID と拡張子の集合
	送出例外：
		ValueError: 3.1 の表が見付からない場合
	"""
	# 3.1 の節の範囲の特定
	start: int = spec.find("\n## 3.1 ")
	end: int = spec.find("\n## 3.2 ", start)
	if start < 0 or end < 0:
		raise ValueError("the section 3.1 is missing from formatter_spec.md")
	rows: list[tuple[list[str], set[str]]] = []
	for line in spec[start:end].splitlines():
		cells: list[str] = [cell.strip() for cell in line.strip("|").split("|")]
		if len(cells) == 3 and cells[1].startswith("`"):
			rows.append((re.findall(r"`([^`]+)`", cells[1]), set(re.findall(r"`([^`]+)`", cells[2]))))
	if not rows:
		raise ValueError("the table of the section 3.1 is missing from formatter_spec.md")
	# 表の行の返戻
	return rows

def table_entries(source: str, head: str, entry: str) -> list[tuple[str, str]]:
	"""`Lang.cpp` の表の項目の読取
	本文長 N に対し O(N)
	引数：
		source: `Lang.cpp` の本文
		head: 表の定義の開始の綴り
		entry: 項目の綴りと言語の識別子を取り出す正規表現
	戻値：
		定義順の綴りと言語の識別子の組
	送出例外：
		ValueError: 表の定義が見付からないか，読めない形の項目を含む場合
	"""
	# 表の定義の範囲の特定
	start: int = source.find(head)
	end: int = source.find("};", start)
	if start < 0 or end < 0:
		raise ValueError(f"the table {head!r} is missing from Lang.cpp")
	entries: list[tuple[str, str]] = re.findall(entry, source[start:end])
	# 照合から漏れる形の項目の拒否
	if source.count("{ \"", start, end) != len(entries):
		raise ValueError(f"the table {head!r} has an entry that this check cannot read")
	# 定義順の項目の返戻
	return entries

def check(source: str, spec: str, copy: dict[str, object], header: str) -> list[str]:
	"""製品の関連付とコピー・整形仕様 3.1 の照合
	関連付の総数 A に対し O(A log A)
	引数：
		source: `Lang.cpp` の本文
		spec: 整形仕様の本文
		copy: コピーの JSON
		header: `VscodeAssociations.hpp` の本文
	戻値：
		食違の一覧（一致すれば空）
	送出例外：
		ValueError: 表の定義が見付からない場合
	"""
	problems: list[str] = []
	languages: dict[str, dict[str, list[str]]] = copy["languages"]
	# 見出等の対象バージョンの一致
	for version in sorted(set(re.findall(r"VS Code (\d+\.\d+\.\d+)", source)) - { copy["version"] }):
		problems.append(f"Lang.cpp names VS Code {version}, but the copy is {copy['version']}")
	# 自動生成したヘッダーは，整形に依る空白の差を除き JSON の綴りと順に一致する
	literal: str = r'"(?:\\.|[^"\\])*"'
	if re.findall(literal, header) != re.findall(literal, first_line_header(copy)):
		problems.append("the generated association header differs from vscode-languages.json")
	# コピーは登録順を名前・型・拡張子毎に持たない為，同じ綴りを複数の言語へ関連付けた場合は判定の順を決めれない
	for kind in "extensions", "filenames", "filenamePatterns":
		owners: dict[str, set[str]] = {}
		for name, entry in languages.items():
			for value in entry[kind]:
				owners.setdefault(value.lower(), set()).add(name)
		for value, names in sorted(owners.items()):
			if len(names) > 1:
				problems.append(f"{kind} {value!r} is associated with {sorted(names)}")
	# 3.1 の拡張子は，VS Code が関連付ける言語はコピーと，関連付けない言語は `Lang.cpp` の整形仕様 3.1 の拡張子の表と一致する
	known: set[str] = { value for value, _ in table_entries(source, "Map = {", r'\{ "([^"]+)", Lang::(\w+) \}') }
	spec_extensions: dict[str, str] = dict(table_entries(source, "SpecExtensions[] = {", r'\{ "([^"]+)", (\w+) \}'))
	for ids, extensions in spec_rows(spec):
		for language_id in sorted(set(ids) - known):
			problems.append(f"the language ID {language_id!r} is missing from Lang::FromId")
		associated: list[str] = [language_id for language_id in ids if language_id in languages]
		if associated:
			copied: set[str] = { value.lower() for language_id in associated for value in languages[language_id]["extensions"] }
			for value in sorted(extensions ^ copied):
				problems.append(f"the extension {value!r} of {ids} differs between the section 3.1 and the copy")
		else:
			for value in sorted(extensions ^ { value for value, language in spec_extensions.items() if language.lower() in ids }):
				problems.append(f"the extension {value!r} of {ids} differs between the section 3.1 and Lang.cpp")
	# VS Code が関連付ける言語は，`Lang.cpp` の整形仕様 3.1 の拡張子の表に置かない
	for value, language in sorted(spec_extensions.items()):
		if language.lower() in languages:
			problems.append(f"VS Code associates {language.lower()}; remove {value!r} from Lang.cpp")
	# 食違の返戻
	return problems

def main() -> int:
	"""コピー・整形仕様・製品の関連付を読んで照合する
	戻値：
		一致すれば０，食違が在れば１
	送出例外：
		OSError: ファイルを読めない場合
		ValueError: コピーが JSON でないか，表の定義が見付からない場合
	"""
	# コピーと製品の関連付の照合
	copy: dict[str, object] = json.loads((ROOT / "tools/vscode-languages.json").read_text(encoding="utf-8"))
	problems: list[str] = check(
		(ROOT / "src/Util/Lang.cpp").read_text(encoding="utf-8"),
		(ROOT / "docs/formatter_spec.md").read_text(encoding="utf-8"),
		copy,
		(ROOT / "src/Util/VscodeAssociations.hpp").read_text(encoding="utf-8")
	)
	for problem in problems:
		print(f"FAIL {problem}", file=sys.stderr)
	print(f"language associations: VS Code {copy['version']}, {len(problems)} problems")
	# 照合の結果の返戻
	return 1 if problems else 0

if __name__ == "__main__":
	sys.exit(main())
