#! /usr/bin/env python3
"""VS Code の同梱の言語拡張が登録する言語の関連付のコピーの生成
各拡張の `package.json` の `contributes.languages` から，言語の ID 毎の拡張子・ファイル名・ファイル名の型・先頭行の正規表現を原文の綴りと登録順で取り出す
入力は VS Code の `resources/app`（`package.json` と `extensions/` を持つ）又は公開のリポジトリー `microsoft/vscode` の同じバージョンのタグのチェックアウト
実行：`python3 tools/generate_vscode_languages.py <resources/app 又はチェックアウト> > tools/vscode-languages.json` の後に `shavefmt -w tools/vscode-languages.json`
製品用のヘッダーは `--header tools/vscode-languages.json` で生成し，`shavefmt -w src/Util/VscodeAssociations.hpp` で整形する
現在のコピーは Visual Studio Code 1.149.0（macOS バージョンの `Visual Studio Code.app/Contents/Resources/app`）から生成した
"""

import json

from pathlib import Path

import re
import sys

def collect(root: Path) -> dict[str, object]:
	"""同梱の拡張の言語の関連付の収集
	拡張の定義の総量 N に対し O(N log N)
	引数：
		root: `package.json` と `extensions/` を持つ VS Code の目録
	戻値：
		バージョンと，言語の ID 毎の関連付（拡張の目録名の順に連結した登録順）
	送出例外：
		OSError: 定義を読めない場合
		ValueError: 定義が JSON でないか，バージョンを持たない場合
	"""
	# 本体のバージョンと各拡張の言語の定義の読取
	version: object = json.loads((root / "package.json").read_text(encoding="utf-8")).get("version")
	if not isinstance(version, str):
		raise ValueError("the VS Code package.json has no version")
	languages: dict[str, dict[str, list[str]]] = {}
	first_line_order: list[tuple[str, int]] = []
	for manifest in sorted((root / "extensions").glob("*/package.json")):
		for language in json.loads(manifest.read_text(encoding="utf-8")).get("contributes", {}).get("languages", []):
			entry: dict[str, list[str]] = (
				languages.setdefault(language["id"], { "extensions": [], "filenames": [], "filenamePatterns": [], "firstLine": [] })
			)
			for key, values in entry.items():
				if key == "firstLine":
					if key in language:
						first_line_order.append((language["id"], len(values)))
						values.append(language[key])
				else:
					values.extend(language.get(key, []))
	# 本体が直接登録する言語も，実際の登録式の ID と拡張子を変数の値から取得
	core: Path = root / "out/vs/workbench/workbench.desktop.main.js"
	if core.is_file():
		literal: str = r'("(?:\\.|[^"\\])*")'
		registration: str = r"var (\w+)=" + literal + r",(\w+)=" + literal + r";\w+\.registerLanguage\(\{id:\1,extensions:\[\3\]"
		for _, name, _, extension in re.findall(registration, core.read_text(encoding="utf-8")):
			languages.setdefault(json.loads(name), { "extensions": [], "filenames": [], "filenamePatterns": [], "firstLine": [] })[
				"extensions"
			].append(json.loads(extension))
	# 関連付の無い言語を除いたコピーの返戻
	return {
		"version": version,
		"first_line_order": first_line_order,
		"languages": { name: entry for name, entry in sorted(languages.items()) if any(entry.values()) }
	}

def glob_regex(pattern: str) -> str:
	"""VS Code のファイル名の型を，小文字のパスへ照合する正規表現へ変換する
	型の長さ N に対し O(N)
	引数：
		pattern: 小文字の型（成分内の `*` と，任意の成分列の `**`）
	戻値：
		区切を含む型はパス全体，其の他は最後の成分と一致する正規表現
	"""
	# 成分内の * と，任意の成分列の **/ の変換
	parts: list[str] = pattern.split("/")
	body: str = "".join(
		"(?:[^/]+/)*" if part == "**" else re.escape(part).replace(r"\*", "[^/]*") + ("/" if index + 1 < len(parts) else "") for index,
		part in enumerate(parts)
	)
	# 区切を含む型は `**/` で始まる物だけ任意の深さから，其の他はパスの先頭から照合する正規表現の返戻
	return ("^" if "/" in pattern and parts[0] != "**" else "(?:^|/)") + body + "$"

def first_line_header(copy: dict[str, object]) -> str:
	"""コピーの関連付から，言語の判定に使う C++ データを生成する
	関連付の総長 N に対し O(N log N)
	引数：
		copy: バージョンと言語の ID 毎の関連付
	戻値：
		言語名を分岐へ埋め込まないヘッダーの本文
	"""
	# 原文の先頭行と，名前・型・拡張子の収集
	languages: dict[str, dict[str, list[str]]] = copy["languages"]
	lines: list[str] = [
		"#pragma once",
		"",
		"#include <string_view>",
		"#include <utility>",
		"",
		"namespace VscodeAssociations {",
		""
	]
	lines.append("inline constexpr std::pair<std::string_view, std::string_view> FirstLines[] = {")
	for name, index in copy["first_line_order"]:
		pattern: str = languages[name]["firstLine"][index]
		lines.append("\t{ " + json.dumps(pattern) + ", " + json.dumps(name) + " },")
	lines.append("};")
	for kind, variable in ("filenames", "Names"), ("filenamePatterns", "Patterns"), ("extensions", "Extensions"):
		lines.extend(["", f"inline constexpr std::pair<std::string_view, std::string_view> {variable}[] = {{"])
		# VS Code は型と拡張子の長い物を採る為，長い順に並べ，同じ長さは文字コード順に固定
		entries: list[tuple[str, str]] = sorted(
			{ (value.lower(), name) for name, entry in languages.items() for value in entry[kind] },
			key=lambda item: (-len(item[0]), item)
		)
		for value, name in entries:
			lines.append("\t{ " + json.dumps(glob_regex(value) if kind == "filenamePatterns" else value) + ", " + json.dumps(name) + " },")
		lines.append("};")
	lines.extend(["", "}", ""])
	# 自動生成したデータの返戻
	return "\n".join(lines)

def main() -> int:
	"""コピーの JSON を標準出力へ書く
	戻値：
		成功時は０，引数のエラーは２
	送出例外：
		OSError: 定義を読めない場合
		ValueError: 定義が JSON でないか，バージョンを持たない場合
	"""
	# 引数の確認とコピーの出力
	if len(sys.argv) == 3 and sys.argv[1] == "--header":
		sys.stdout.write(first_line_header(json.loads(Path(sys.argv[2]).read_text(encoding="utf-8"))))
		# ヘッダーの出力の返戻
		return 0
	if len(sys.argv) != 2:
		print("usage: generate_vscode_languages.py <VS Code resources/app or checkout> | --header <copy.json>", file=sys.stderr)
		# 引数のエラーの返戻
		return 2
	sys.stdout.write(json.dumps(collect(Path(sys.argv[1])), ensure_ascii=False, indent="\t") + "\n")
	# 出力の終了の返戻
	return 0

if __name__ == "__main__":
	sys.exit(main())
