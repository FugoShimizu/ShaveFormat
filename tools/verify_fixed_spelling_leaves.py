#! /usr/bin/env python3
"""綴りが文法で１つに決まる名前付の葉の表と，文法の定義の一致を確かめる検査

`GrammarNames.cpp` の `GetFixedSpellingLeaves` は，空白の規則が綴りの固定した葉をトークンとして扱う為の静的な表である
文法を更新して表が古く為ると，名前付の予約語・リテラルの空白が変わる為，各文法の `grammar.json` から表を作り直して比べる
構築先の文法の一覧から，構築が実際に記号表を生成した文法の定義と，其のパーサーの終端記号を読む（生成物の無い構築先では失敗する）
"""

import argparse
import io
import json
import os
import re
import sys

from typing import Any, TypeAlias
from collections.abc import Iterable
from unittest.mock import patch

# 検査のパス
ROOT: str = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# 構築で使う全文法と，表の言語毎の行の対応（TypeScript と TSX は表の同じ行を共有する）
GRAMMARS: tuple[tuple[str, str], ...] = (
	("c", "C"),
	("cpp", "C++"),
	("c_sharp", "C#"),
	("java", "Java"),
	("go", "Go"),
	("rust", "Rust"),
	("kotlin", "Kotlin"),
	("swift", "Swift"),
	("php", "PHP"),
	("javascript", "JavaScript"),
	("typescript", "TypeScript と TSX"),
	("tsx", "TypeScript と TSX"),
	("ruby", "Ruby"),
	("python", "Python"),
	("json", "JSON"),
	("html", "HTML"),
	("scss", "CSS と SCSS")
)

# 規則の木
Rule: TypeAlias = dict[str, Any]
# 規則を変えずに包む種類（優先順位・場の名前・予約語の集合）
WRAPPERS: tuple[str, ...] = "PREC", "PREC_LEFT", "PREC_RIGHT", "PREC_DYNAMIC", "FIELD", "RESERVED"

def text_of(rules: dict[str, Rule], cache: dict[str, str|None], rule: Rule, seen: frozenset[str] = frozenset()) -> str|None:
	"""規則が受理する綴りが１つの文字列に決まれば其の文字列を返す
	規則の木のノード数 N に対して，控えを含め O(N)
	引数：
		rules: 規則名から規則への表
		cache: 規則名毎の綴りの控え
		rule: 規則
		seen: 循環を断つ為に辿り中の規則名
	戻値：
		綴り（決まらなければ `None`）
	"""
	# 包みを外した規則の種類毎の綴り
	while rule["type"] in WRAPPERS + ("TOKEN", "IMMEDIATE_TOKEN", "ALIAS"):
		rule = rule["content"]
	kind: str = rule["type"]
	if kind == "STRING":
		# 文字列の綴りの返戻
		return rule["value"]
	if kind == "SYMBOL":
		name: str = rule["name"]
		if name not in rules or name in seen:
			# 外部のスキャナーのトークン又は循環の返戻
			return None
		if name not in cache:
			cache[name] = text_of(rules, cache, rules[name], seen | {name})
		# 参照先の綴りの返戻
		return cache[name]
	if kind == "SEQ":
		parts: list[str|None] = [text_of(rules, cache, member, seen) for member in rule["members"]]
		# 全ての要素の綴りが決まる時の連結の返戻
		return None if None in parts else "".join(parts)
	if kind == "CHOICE":
		members: list[Rule] = rule["members"]
		texts: set[str|None] = {text_of(rules, cache, member, seen) for member in members}
		# 空の選択肢を含まず，綴りが１つに揃う時の返戻
		return next(iter(texts)) if len(texts) == 1 and None not in texts and all(m["type"] != "BLANK" for m in members) else None
	# 正規表現・繰返等の綴りの決まらない事の返戻
	return None

def leaf_text_of(
	rules: dict[str, Rule],
	caches: tuple[dict[str, str|None], dict[str, str|None]],
	nonterminals: set[str],
	rule: Rule,
	seen: frozenset[str] = frozenset()
) -> str|None:
	"""規則が１つのトークン（葉）を成し，綴りが１つに決まれば其の綴りを返す
	規則の木のノード数 N に対して，控えを含め O(N)
	引数：
		rules: 規則名から規則への表
		caches: 規則名毎の綴りの控えと葉の綴りの控え
		nonterminals: パーサーが子を持つ記号とした規則名
		rule: 規則
		seen: 循環を断つ為に辿り中の規則名
	戻値：
		葉の綴り（葉でないか綴りが決まらなければ `None`）
	"""
	# 包みを外した規則の種類毎の葉の綴り
	while rule["type"] in WRAPPERS:
		rule = rule["content"]
	kind: str = rule["type"]
	if kind == "STRING":
		# 文字列の綴りの返戻
		return rule["value"]
	if kind in ("TOKEN", "IMMEDIATE_TOKEN"):
		# １つのトークンへ纏めた内容の綴りの返戻
		return text_of(rules, caches[0], rule["content"])
	if kind == "ALIAS":
		# 別名の内容の葉の綴りの返戻
		return leaf_text_of(rules, caches, nonterminals, rule["content"], seen)
	if kind == "SYMBOL":
		name: str = rule["name"]
		if name not in rules or name in seen or name in nonterminals:
			# 外部のスキャナーのトークン，循環又は子を持つ記号の返戻
			return None
		if name not in caches[1]:
			caches[1][name] = leaf_text_of(rules, caches, nonterminals, rules[name], seen | {name})
		# 参照先の葉の綴りの返戻
		return caches[1][name]
	# 子を持つ規則の返戻
	return None

def fixed_spelling_leaves(definition: dict[str, Any], nonterminals: set[str]) -> set[str]:
	"""文法の定義から，綴りが１つに決まる名前付の葉の名前を求める
	名前付の規則・別名の何れかが葉でないか綴りが決まらない名前と，名前付の外部のスキャナーのトークンは除く
	内容が１つのトークンだけの規則も，其のトークンを他の規則が使えば，パーサーはトークンを子に持つ記号とするので葉でない
	文法の定義のノード数 N に対して O(N)
	引数：
		definition: `grammar.json` の内容
		nonterminals: パーサーが子を持つ記号とした規則名
	戻値：
		綴りの固定した名前付の葉の名前
	"""
	# 名前毎の綴りと，綴りの決まらない名前の収集
	rules: dict[str, Rule] = definition["rules"]
	caches: tuple[dict[str, str|None], dict[str, str|None]] = {}, {}
	texts: dict[str, set[str]] = {}
	variable: set[str] = set()
	def note(name: str, text: str|None) -> None:
		"""名前付の規則又は別名の綴りを記録する
		O(1)
		引数：
			name: 名前
			text: 葉の綴り（決まらなければ `None`）
		"""
		# 綴りの決まる名前と決まらない名前の振分
		if text is None:
			variable.add(name)
		else:
			texts.setdefault(name, set()).add(text)
		# 終了
		return
	def walk(rule: Rule) -> None:
		"""規則の木を辿り，名前付の別名を記録する
		部分木のノード数に対して O(N)
		引数：
			rule: 規則
		"""
		# 名前付の別名の記録と子の走査
		if rule["type"] == "ALIAS" and rule["named"]:
			note(rule["value"], leaf_text_of(rules, caches, nonterminals, rule["content"]))
		if "content" in rule:
			walk(rule["content"])
		for member in rule.get("members", []):
			walk(member)
		# 終了
		return
	for name, rule in rules.items():
		if not name.startswith("_"):
			note(name, None if name in nonterminals else leaf_text_of(rules, caches, nonterminals, rule))
		walk(rule)
	for external in definition.get("externals", []):
		if external["type"] == "SYMBOL" and not external["name"].startswith("_"):
			variable.add(external["name"])
	# 綴りが１つに揃い，決まらない定義を持たない名前の返戻
	return {name for name, found in texts.items() if len(found) == 1 and name not in variable}

def nonterminal_rules(parser: Iterable[str]) -> set[str]:
	"""生成したパーサーの記号の番号から，子を持つ記号（非終端記号）と為った規則の名前を求める
	記号の番号は終端記号を先に並べ，其の数を `TOKEN_COUNT` に示す
	記号の一覧迄の行数 N に対して O(N)
	引数：
		parser: `parser.c` の行
	戻値：
		非終端記号の規則名
	送出例外：
		SystemExit: 終端記号の数又は記号の一覧が無い場合
	"""
	# 記号の一覧の終わり迄の読取
	count: int|None = None
	names: set[str] = set()
	for line in parser:
		if found := re.match(r"#define TOKEN_COUNT (\d+)", line):
			count = int(found.group(1))
		elif count is not None and (found := re.match(r"\s+sym_(\w+) = (\d+),", line)) and int(found.group(2)) >= count:
			names.add(found.group(1))
		elif names and line.startswith("}"):
			# 非終端記号の返戻
			return names
	raise SystemExit("パーサーの記号の一覧が無い")

def grammar_paths(build_dir: str) -> dict[str, str]:
	"""構築が実際に使った文法の定義のパスを，構築先の文法の一覧 (`grammar-parsers.tsv`) から引く
	一覧の各行は文法名と構築が翻訳した `parser.c` のパスで，同じ場所の `grammar.json` が其の記号表を生成した定義である
	前処理の生成先（`generated/<文法>/`，ABI 15 の `generated/<文法>/abi15/`，事前生成の置場）と `vendor` の何れも一覧から決まる
	一覧の文字数 L に対して O(L)
	引数：
		build_dir: 構築先
	戻値：
		文法名から `grammar.json` のパスへの表
	送出例外：
		SystemExit: 一覧が無い，文法の不足・重複・余分が有る，又は定義が無い場合（`vendor` の定義へ代えない）
		OSError: 一覧を読めない場合
	"""
	# 一覧の読取と照合
	manifest: str = os.path.join(build_dir, "grammar-parsers.tsv")
	if not os.path.isfile(manifest):
		raise SystemExit("構築の文法の一覧が無い（構築の後に構築先を指定して流す）：" + manifest)
	paths: dict[str, str] = {}
	with open(manifest, encoding="UTF-8") as src:
		for line in src:
			if not line.strip():
				continue
			name: str
			parser: str
			name, parser = line.rstrip("\r\n").split("\t")
			if name in paths:
				raise SystemExit("文法の重複：" + name)
			paths[name] = os.path.join(os.path.dirname(parser), "grammar.json")
	if set(paths) != (expected := {name for name, _ in GRAMMARS}):
		raise SystemExit(
			"文法の登録が一致しない：不足 " + ", ".join(sorted(expected - paths.keys())) + " ／ 余分 " + ", ".join(sorted(paths.keys() - expected))
		)
	for name, path in paths.items():
		if not os.path.isfile(path):
			raise SystemExit("文法の定義が無い：" + name + "：" + path)
	# 構築が使った定義のパスの返戻
	return paths

def registered_leaves() -> dict[str, set[str]]:
	"""`GrammarNames.cpp` の `GetFixedSpellingLeaves` の表を，行の言語名毎に読む
	ファイルの文字数 L に対して O(L)
	戻値：
		言語名から登録した名前への表
	送出例外：
		SystemExit: 表が無い場合
		OSError: ファイルを読めない場合
	"""
	# 表の本体の切出
	with open(os.path.join(ROOT, "src", "Profile", "GrammarNames.cpp"), encoding="UTF-8") as src:
		text: str = src.read()
	found: re.Match[str]|None = re.search(r"GetFixedSpellingLeaves\(const ::Lang Lang\) \{.*?Leaves\[\]\{(.*?)\n\t\};", text, re.S)
	if not found:
		raise SystemExit("GetFixedSpellingLeaves の表が無い")
	table: dict[str, set[str]] = {}
	for entry in re.finditer(r"\{([^{}]*)\},? // ([^\n]+)", found.group(1)):
		table[entry.group(2).strip()] = set(re.findall(r'"([^"]+)"', entry.group(1)))
	# 言語毎の登録の返戻
	return table

def self_check() -> list[str]:
	"""綴りの固定した葉の判定と文法の一覧の読取を正誤対で確かめる
	O(1)
	戻値：
		判定が誤った入力の説明
	"""
	# 文字列の規則・正規表現・文字列の選択・別名・外部のスキャナーのトークンの判定
	definition: dict[str, Any] = {
		"rules": {
			"source": {"type": "SEQ", "members": [{"type": "SYMBOL", "name": "word"}, {"type": "SYMBOL", "name": "flag"}]},
			"word": {"type": "STRING", "value": "self"},
			"name": {"type": "PATTERN", "value": "[a-z]+"},
			"mark": {"type": "STRING", "value": "!"},
			"_mark": {"type": "ALIAS", "named": True, "value": "sign", "content": {"type": "SYMBOL", "name": "mark"}},
			"flag": {"type": "CHOICE", "members": [{"type": "STRING", "value": "a"}, {"type": "STRING", "value": "b"}]},
			"_rest": {"type": "ALIAS", "named": True, "value": "dots", "content": {"type": "STRING", "value": ".."}},
			"_name": {"type": "ALIAS", "named": True, "value": "label", "content": {"type": "SYMBOL", "name": "name"}},
			"_ext": {"type": "ALIAS", "named": True, "value": "text", "content": {"type": "STRING", "value": "&"}}
		},
		"externals": [{"type": "SYMBOL", "name": "text"}]
	}
	found: set[str] = fixed_spelling_leaves(definition, {"source", "flag", "mark"})
	expected: set[str] = {"word", "dots"}
	problems: list[str] = [] if found == expected else ["綴りの固定な葉の判定：期待 %s ／ 実際 %s" % (sorted(expected), sorted(found))]
	# 記号の番号に依る，終端記号と非終端記号の振分
	parser: list[str] = [
		"#define TOKEN_COUNT 3\n",
		"enum ts_symbol_identifiers {\n",
		"  sym_word = 1,\n",
		"  anon_sym_BANG = 2,\n",
		"  sym_mark = 3,\n",
		"};\n"
	]
	if nonterminal_rules(parser) != {"mark"}:
		problems.append("非終端記号の判定が誤り")
	# 文法の一覧の不足・重複・余分の拒否
	rows: list[str] = [f"{name}\tselected/{name}/parser.c\n" for name, _ in GRAMMARS]
	for (
		lines,
		is_valid
	) in (rows, True), (rows[1:], False), (rows + rows[:1], False), (rows + ["other\tselected/other/parser.c\n"], False):
		with (patch("builtins.open", return_value=io.StringIO("".join(lines))), patch("os.path.isfile", return_value=True)):
			try:
				paths: dict[str, str] = grammar_paths("build")
			except SystemExit:
				if is_valid:
					problems.append("文法の正しい一覧を拒否した")
			else:
				if not is_valid or list(paths.values()) != [f"selected/{name}/grammar.json" for name, _ in GRAMMARS]:
					problems.append("文法の一覧又は選択したパスを誤って受理した")
	# 誤判定の説明の返戻
	return problems

def main() -> int:
	"""文法の定義から作り直した表と `GrammarNames.cpp` の表を比べる
	全文法の定義のノード数 N と表の文字数 L に対して O(N + L)
	戻値：
		終了コード
	送出例外：
		OSError: 参照するファイルを読めない場合
		SystemExit: 表・構築の文法の一覧・文法の定義が無い場合
	"""
	# 自己検査と表の照合
	for problem in self_check():
		print("FAIL fixed spelling self check:", problem)
		# 自己検査の失敗の返戻
		return 1
	args: argparse.ArgumentParser = argparse.ArgumentParser()
	args.add_argument("--build-dir", default=os.path.join(ROOT, "build"))
	build_dir: str = args.parse_args().build_dir
	table: dict[str, set[str]] = registered_leaves()
	paths: dict[str, str] = grammar_paths(build_dir)
	failures: list[str] = []
	for name, row in GRAMMARS:
		with open(os.path.join(os.path.dirname(paths[name]), "parser.c"), encoding="UTF-8") as src:
			nonterminals: set[str] = nonterminal_rules(src)
		with open(paths[name], encoding="UTF-8") as src:
			derived: set[str] = fixed_spelling_leaves(json.load(src), nonterminals)
		registered: set[str] = table.get(row, set())
		if derived != registered:
			failures.append("%s（%s）：表に無い %s ／ 表だけに在る %s" % (name, row, sorted(derived - registered), sorted(registered - derived)))
	for failure in failures:
		print("FAIL fixed spelling leaves:", failure)
	print("fixed spelling leaves: %d grammars, %d failed" % (len(GRAMMARS), len(failures)))
	# 食違が有れば失敗とする終了コードの返戻
	return 1 if failures else 0

if __name__ == "__main__":
	sys.exit(main())
