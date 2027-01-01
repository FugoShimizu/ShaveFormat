#! /usr/bin/env python3
"""構文形の網羅の検査（整形仕様 12.1）
各対象言語の文法の名前付ノード種別の全集合と，`golden` の入力に現れるノード種別の集合を照らし，`golden` に無い種別を文法毎に列挙する
整形規則が区別する子の役割と並びは，文法の場の内で `GrammarProfile` が共通の役割を与える物を対象とし，親の種別と場の組毎に「現れる」「２つ以上並ぶ」「省略可能な場が省かれる」の３種を照らす
役割の要件は `node-types.json` と同じ世代の `grammar.json` の規則から，構文木で最も内側の場として現れる物だけを導く
場の名前と役割の対応は `src/Profile/GrammarProfile.cpp` の表を読み，此のツールへコピーを持たない
文法の種別は構築が選んだ記号表と同じ世代の `node-types.json` から読み，構文木は同じ構築先の `dumpast` で得る
見送・失敗を期待する入力，地の文とタグから成るテンプレート，`ERROR` の部分木及び `MISSING` は，整形規則を適用した文法の形と読めない為に数えない
外部スキャナーが結果に選ばないトークンの種別は，何の入力の構文木にも現れない為に全集合から除き，除いた名前を表示する
使方：`python3 tools/verify_syntax_coverage.py [--build-dir 構築先] [--dumpast dumpast] [--vendor-dir vendor] [文法 ...]`
`--self-test` は判定の正誤対と，`dumpast` を指定した場合は其の構文木の読取を確かめる
"""

from __future__ import annotations

from dump_batch import dump_source
from golden_settings import read_settings, REJECTIONS

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
import concurrent.futures

from pathlib import Path
from typing import Any
from collections.abc import Iterable

# 検査のパスと実行設定
ROOT: Path = Path(__file__).resolve().parent.parent
GOLDEN: Path = ROOT / "test_data/golden"
EXE: str = ".exe" if sys.platform == "win32" else ""
# 同時に走らせる `dumpast` の数（`tools/golden_test.sh` と同じ `SHAVEFMT_JOBS`，既定・上限は２）
JOBS: int = min(max(int(os.environ.get("SHAVEFMT_JOBS", "2")), 1), 2)
# 文法の場の名前を共通の子の役割へ対応させる表の在処
ROLE_TABLE: Path = ROOT / "src/Profile/GrammarProfile.cpp"

# 文法の名前と `vendor` 内の文法の位置（構築が文法を拡張しない場合に読む）
GRAMMARS: dict[str, str] = {
	"c": "c/src",
	"cpp": "cpp/src",
	"c_sharp": "c-sharp/src",
	"java": "java/src",
	"go": "go/src",
	"rust": "rust/src",
	"kotlin": "kotlin/src",
	"swift": "swift/src",
	"php": "php/php/src",
	"javascript": "javascript/src",
	"typescript": "typescript/typescript/src",
	"tsx": "typescript/tsx/src",
	"ruby": "ruby/src",
	"python": "python/src",
	"json": "json/src",
	"html": "html/src",
	"scss": "scss/src"
}

# `golden` の言語の目録→（文法，`dumpast` が文法を選ぶ拡張子）
GOLDEN_LANGS: dict[str, tuple[str, str]] = {
	"c": ("c", "c"),
	"cpp": ("cpp", "cpp"),
	"csharp": ("c_sharp", "cs"),
	"css": ("scss", "css"),
	"go": ("go", "go"),
	"h": ("cpp", "h"),
	"html": ("html", "html"),
	"java": ("java", "java"),
	"javascript": ("javascript", "js"),
	"javascriptreact": ("javascript", "jsx"),
	"json": ("json", "json"),
	"jsonc": ("json", "jsonc"),
	"kotlin": ("kotlin", "kt"),
	"php": ("php", "php"),
	"python": ("python", "py"),
	"ruby": ("ruby", "rb"),
	"rust": ("rust", "rs"),
	"scss": ("scss", "scss"),
	"swift": ("swift", "swift"),
	"typescript": ("typescript", "ts"),
	"typescriptreact": ("tsx", "tsx")
}

# 地の文とタグから成り，其の儘では文法の形と読めない為に数えない `golden` の言語
TEMPLATE_LANGS: frozenset[str] = frozenset({"erb"})

def default_dumpast() -> Path:
	"""フォーマッターと同じ構築先の `dumpast` を選ぶ（`SHAVEFMT_BIN` が在れば其の隣）
	O(1)
	戻値：
		`dumpast` のパス
	"""
	# フォーマッターの指定又は構築先の既定の順の選択
	if fmt := os.environ.get("SHAVEFMT_BIN"):
		# 指定のフォーマッターの隣の `dumpast` の返戻
		return Path(fmt).with_name(f"dumpast{EXE}")
	built: Path = ROOT / f"build/dumpast{EXE}"
	# 構築先の `dumpast`，無ければ配布物の隣の `dumpast` の返戻
	return built if built.is_file() else ROOT / f"bin/dumpast{EXE}"

def node_types_paths(build_dir: Path, vendor_dir: Path) -> dict[str, Path]:
	"""構築が選んだ記号表と同じ世代の `node-types.json` を文法毎に求める
	`grammar-parsers.tsv` が在れば其の `parser.c` の隣（ABI のバージョンの副目録なら其の親）を読み，無ければ拡張した文法の生成先，其れも無ければ `vendor` を読む
	文法数 G と目録の文字数 L に対して O(G+L)
	引数：
		build_dir: 構築の生成先
		vendor_dir: 文法の原本の目録
	戻値：
		文法の名前 → `node-types.json` のパス
	送出例外：
		SystemExit: 目録の文法が過不足する又は `node-types.json` が無い場合
		OSError: 目録を読めない場合
	"""
	# 目録又は生成先・原本からの選択
	paths: dict[str, Path] = {}
	if (manifest := build_dir / "grammar-parsers.tsv").is_file():
		for line in manifest.read_text(encoding="UTF-8").splitlines():
			name: str
			parser: str
			name, parser = line.split("\t")
			directory: Path = Path(parser).parent
			paths[
				name
			] = directory / "node-types.json" if (directory / "node-types.json").is_file() else directory.parent / "node-types.json"
	else:
		for name, subdir in GRAMMARS.items():
			generated: Path = build_dir / "generated" / name / "node-types.json"
			paths[name] = generated if generated.is_file() else vendor_dir / ("tree-sitter-" + subdir) / "node-types.json"
	if set(paths) != set(GRAMMARS):
		raise SystemExit(
			"文法の登録が一致しない：不足 " + ", ".join(sorted(GRAMMARS.keys() - paths.keys())) + " ／ 余分 " +
			", ".join(sorted(paths.keys() - GRAMMARS.keys()))
		)
	if missing := [f"{name}：{path}" for name, path in sorted(paths.items()) if not path.is_file()]:
		raise SystemExit("node-types.json が無い：" + " ／ ".join(missing))
	# 文法毎の `node-types.json` の返戻
	return paths

def named_types(entries: list[dict[str, object]]) -> set[str]:
	"""`node-types.json` の項目から，構文木に実際に現れる名前付ノード種別を集める
	上位型（`subtypes` を持つ項目）は構文木に現れない為に除く
	項目数 E に対して O(E)
	引数：
		entries: `node-types.json` の最上位の配列
	戻値：
		名前付ノード種別の集合
	"""
	# 名前付で上位型でない項目の種別の返戻
	return {str(entry["type"]) for entry in entries if entry.get("named") and "subtypes" not in entry}

def unreturned_tokens(grammar: dict[str, Any], scanner: str) -> set[str]:
	"""外部スキャナーが結果に選ばず，構文木に現れないトークンの名前を求める
	文法の `externals` は `enum TokenType` の列挙子と同じ順に並び，列挙子が `valid_symbols` の添字以外に現れなければ，其のトークンは返されない
	列挙子と `externals` の数が合わない場合と，同じ名前を規則又は別名からも作れる場合は，返されないと判断しない
	スキャナーの文字数 S，文法の文字数 L と外部のトークン数 X に対して O(S+XL)
	引数：
		grammar: `grammar.json` の内容
		scanner: `scanner.c` の原文
	戻値：
		返されないトークンの名前の集合
	"""
	# 列挙子と `externals` の対応の読取
	externals: list[dict[str, Any]] = grammar.get("externals", [])
	match: re.Match[str]|None = re.search(r"enum TokenType\s*\{(.*?)\}", scanner, re.S)
	members: list[str] = re.findall(r"\w+", re.sub(r"//[^\n]*|/\*.*?\*/", "", match.group(1), flags=re.S)) if match else []
	if not match or len(members) != len(externals):
		# 対応を読めない場合の返戻
		return set()
	# `valid_symbols` の添字以外に現れる名前と，規則・別名に現れる名前の除外
	code: str = scanner[:match.start()] + re.sub(r"valid_symbols\[\w+\]", "", scanner[match.end():])
	used: set[str] = set(re.findall(r"\w+", code))
	names: set[str] = {
		str(token["name"]) for token, member in zip(externals, members) if token.get("type") == "SYMBOL" and member not in used
	}
	# 規則にも別名にも現れない名前の返戻
	return {name for name in names - grammar["rules"].keys() if json.dumps({"value": name})[1:-1] not in json.dumps(grammar)}

def role_fields(source: str) -> set[str]:
	"""`GrammarProfile` の場の名前と共通の子の役割の対応表から，役割を持つ場の名前を読む
	原文の文字数 L に対して O(L)
	引数：
		source: `src/Profile/GrammarProfile.cpp` の原文
	戻値：
		共通の役割を持つ場の名前の集合
	送出例外：
		SystemExit: 対応表を見付けれない又は空の場合
	"""
	# 対応表の範囲と各行の場の名前の読取
	match: re.Match[str]|None = re.search(r"ChildRoles\[\]\{(.*?)\n\t\};", source, re.S)
	names: set[str] = set(re.findall(r'\{"(\w+)", Core::ChildRole::\w+\}', match.group(1))) if match else set()
	if not names:
		raise SystemExit("場の名前と役割の対応表を読めない：" + str(ROLE_TABLE))
	# 役割を持つ場の名前の返戻
	return names

# 場の子の数の要約の上限（２つ以上を同じ「並ぶ」として扱う）と，到達しない経路の最小の個数
SATURATED: int = 2
UNREACHED: int = 1 << 20

def field_counts(
	node: dict[str, Any],
	is_active: bool,
	target: str,
	rules: dict[str, dict[str, Any]],
	inlined: set[str],
	estimates: dict[tuple[str, bool, str], tuple[int, int]],
	pending: set[tuple[str, bool, str]]
) -> tuple[int, int]:
	"""文法の規則の木の上で，最も内側の場が `target` に為る見える子の個数の最小・最大を求める
	隠れた規則の中の場は外側の場を覆う為，構文木の場の名前は最も内側の場で決まる
	隠れた規則への参照は前回の見積を読み，参照した組を `pending` へ記録する（再帰する規則を不動点で解く為）
	規則の木のノード数 R に対して O(R)
	引数：
		node: 文法の規則の木のノード
		is_active: 外側の最も内側の場が `target` か
		target: 数える場の名前
		rules: 文法の規則
		inlined: 名前が下線で始まらないが木に現れない規則
		estimates: （隠れた規則，場の内側か，場）→ 前回の見積
		pending: 参照した組の記録先
	戻値：
		最小の個数（到達しなければ `UNREACHED`）と，`SATURATED` で打ち切った最大の個数
	"""
	# 規則の木のノードの種類毎の合成
	kind: Any = node.get("type")
	hit: tuple[int, int] = (1, 1) if is_active else (0, 0)
	if kind == "FIELD":
		# 内側の場が外側の場を覆う事の返戻
		return field_counts(node["content"], node["name"] == target, target, rules, inlined, estimates, pending)
	if kind in ("SEQ", "CHOICE"):
		parts: list[tuple[int, int]] = [
			field_counts(member, is_active, target, rules, inlined, estimates, pending) for member in node["members"]
		]
		if kind == "SEQ":
			# 並びの個数の和の返戻
			return min(sum(part[0] for part in parts), UNREACHED), min(sum(part[1] for part in parts), SATURATED)
		# 選択肢の最小・最大の返戻
		return min(part[0] for part in parts), max(part[1] for part in parts)
	if kind in ("REPEAT", "REPEAT1"):
		low: int
		high: int
		low, high = field_counts(node["content"], is_active, target, rules, inlined, estimates, pending)
		# 繰返の最小と，子が在れば並び得る事の返戻
		return 0 if kind == "REPEAT" else low, SATURATED if high else 0
	if kind in ("PREC", "PREC_LEFT", "PREC_RIGHT", "PREC_DYNAMIC", "RESERVED"):
		# 優先順位の指定を透過した返戻
		return field_counts(node["content"], is_active, target, rules, inlined, estimates, pending)
	if kind == "STRING":
		# 見える無名のトークンの返戻
		return hit
	if kind in ("TOKEN", "IMMEDIATE_TOKEN"):
		content: dict[str, Any] = node["content"]
		while content.get("type") in ("PREC", "PREC_LEFT", "PREC_RIGHT", "PREC_DYNAMIC"):
			content = content["content"]
		# 文字列から成るトークンだけが見える無名のトークンに為る事の返戻
		return hit if content.get("type") == "STRING" else (0, 0)
	if kind == "ALIAS":
		# 名前付の別名と下線で始まらない別名が見える子に為る事の返戻
		return hit if node.get("named") or not str(node["value"]).startswith("_") else (0, 0)
	if kind == "SYMBOL":
		name: str = str(node["name"])
		if not name.startswith("_") and name not in inlined:
			# 見える子の返戻
			return hit
		if name not in rules:
			# 規則を持たない隠れた外部のトークンの返戻
			return 0, 0
		key: tuple[str, bool, str] = name, is_active, target
		pending.add(key)
		# 隠れた規則の前回の見積の返戻
		return estimates.get(key, (UNREACHED, 0))
	# 空・正規表現のトークン等の見えないノードの返戻
	return 0, 0

def reachable_fields(body: dict[str, Any], rules: dict[str, dict[str, Any]], inlined: set[str]) -> set[str]:
	"""規則の木と，其処から参照する隠れた規則に在る場の名前を集める
	辿る規則の木のノード数 R に対して O(R)
	引数：
		body: 文法の規則の木
		rules: 文法の規則
		inlined: 名前が下線で始まらないが木に現れない規則
	戻値：
		最も内側の場に為り得る場の名前
	"""
	# 隠れた規則を１度ずつ辿る収集
	found: set[str] = set()
	visited: set[str] = set()
	nodes: list[object] = [body]
	while nodes:
		node: object = nodes.pop()
		if isinstance(node, list):
			nodes += node
		elif isinstance(node, dict) and node.get("type") == "SYMBOL":
			name: str = str(node["name"])
			if (name.startswith("_") or name in inlined) and name in rules and name not in visited:
				visited.add(name)
				nodes.append(rules[name])
		elif isinstance(node, dict):
			if node.get("type") == "FIELD":
				found.add(str(node["name"]))
			nodes += [node.get("content"), node.get("members")]
	# 場の名前の返戻
	return found

def flat_choices(node: dict[str, Any], level: int|str = 0) -> list[tuple[dict[str, Any], int|str]]:
	"""選択と優先順位の指定を辿り，規則の選択肢と其の優先順位を平らに並べる
	規則の木のノード数 R に対して O(R)
	引数：
		node: 文法の規則の木のノード
		level: 外側の優先順位
	戻値：
		（選択肢，優先順位）の並び
	"""
	kind: Any = node.get("type")
	if kind == "CHOICE":
		# 全ての枝の選択肢の返戻
		return [choice for member in node["members"] for choice in flat_choices(member, level)]
	if kind in ("PREC", "PREC_LEFT", "PREC_RIGHT"):
		# 内側の優先順位に依る選択肢の返戻
		return flat_choices(node["content"], node["value"])
	if kind in ("FIELD", "PREC_DYNAMIC", "RESERVED"):
		# 優先順位を変えない指定を透過した返戻
		return flat_choices(node["content"], level)
	# 単独の選択肢の返戻
	return [(node, level)]

def settled_rules(rules: dict[str, dict[str, Any]], inlined: set[str]) -> dict[str, dict[str, Any]]:
	"""末尾に式を取る規則から，優先順位の比較で必ず負ける読みを除く
	規則 K の末尾の隠れた規則 X が K 自身を含み，X に X で始まる選択肢（後置の記号等）が在ると，其の記号の前で K の還元と X の続きが競合する
	K の優先順位が高ければ必ず K が先に閉じる為，X の其の選択肢は K の末尾に現れない（`-a?` の `?` は `-a` の全体に付く）
	優先順位が名前で書かれた場合と等しい場合は判断せず，元の規則の儘とする
	規則の木のノード数 R と規則の数 K に対して O(RK)
	引数：
		rules: 文法の規則
		inlined: 名前が下線で始まらないが木に現れない規則
	戻値：
		末尾の隠れた規則を，負ける選択肢を除いた規則への参照へ替えた規則
	"""
	# 隠れた規則が単独で導く規則の名前の収集
	hidden: set[str] = {name for name in rules if name.startswith("_") or name in inlined}
	settled: dict[str, dict[str, Any]] = dict(rules)
	derived: dict[str, set[str]] = {}
	for name in hidden:
		reached: set[str] = {name}
		waiting: list[str] = [name]
		while waiting:
			for choice, _ in flat_choices(rules[waiting.pop()]):
				if choice.get("type") == "SYMBOL" and choice["name"] not in reached:
					reached.add(choice["name"])
					if choice["name"] in hidden:
						waiting.append(choice["name"])
		derived[name] = reached
	def settle(node: dict[str, Any], owner: str, level: int|str) -> dict[str, Any]:
		"""規則の末尾の隠れた規則への参照を替える
		規則の木のノード数 R に対して O(R)
		引数：
			node: 規則の木のノード
			owner: 規則の名前
			level: 末尾の優先順位
		戻値：
			参照を替えた規則の木
		"""
		kind: Any = node.get("type")
		if kind in ("PREC", "PREC_LEFT", "PREC_RIGHT"):
			# 内側の優先順位に依る置換の返戻
			return node | {"content": settle(node["content"], owner, node["value"])}
		if kind in ("FIELD", "PREC_DYNAMIC", "RESERVED"):
			# 優先順位を変えない指定を透過した返戻
			return node | {"content": settle(node["content"], owner, level)}
		if kind == "CHOICE":
			# 全ての枝の置換の返戻
			return node | {"members": [settle(member, owner, level) for member in node["members"]]}
		if kind == "SEQ":
			# 末尾の要素だけの置換の返戻
			return node | {"members": [*node["members"][:-1], settle(node["members"][-1], owner, level)]}
		if kind != "SYMBOL" or owner not in derived.get(name := str(node.get("name")), set()):
			# 自身を末尾に含まない要素の返戻
			return node
		# 負ける選択肢を除いた規則の登録
		kept: list[dict[str, Any]] = [
			{"type": "PREC", "value": inner, "content": choice} for choice, inner in flat_choices(rules[name]) if not (
				isinstance(level, int) and isinstance(inner, int) and inner < level and choice.get("type") == "SEQ" and
				choice["members"][0] == {"type": "SYMBOL", "name": name}
			)
		]
		settled[f"_{name} {owner} {level}"] = {"type": "CHOICE", "members": kept}
		# 登録した規則への参照の返戻
		return {"type": "SYMBOL", "name": f"_{name} {owner} {level}"}
	# 見える規則の末尾の置換
	settled.update({name: settle(body, name, 0) for name, body in rules.items() if name not in hidden})
	# 置き換えた規則の返戻
	return settled

def role_requirements(grammar: dict[str, Any], names: set[str], fields: set[str]) -> tuple[set[str], dict[str, set[str]]]:
	"""文法の規則から，役割を持つ場の出現・並び・省略の要件を求める
	`node-types.json` は隠れた規則の外側の場を見える子へ継承した形で書くが，構文木の場の名前は最も内側の場に為る為，規則を辿って構文木に現れる場だけを要件にする
	各要件は `親.場 present`（現れる），`親.場 many`（２つ以上並ぶ），`親.場 absent`（省略可能な場が省かれる）と書く
	規則の木のノード数 R，役割を持つ場の数 F と不動点の反復回数 I に対して O(RFI)
	引数：
		grammar: `grammar.json` の内容
		names: 構文木に現れる名前付ノード種別
		fields: 役割を持つ場の名前
	戻値：
		要件の集合と，親の種別 → 役割を持つ場の名前の集合
	"""
	# 名前付ノード種別毎の規則（別名で同じ種別に為る規則を含む）
	inlined: set[str] = {str(name) for name in grammar.get("inline", [])}
	rules: dict[str, dict[str, Any]] = settled_rules(grammar["rules"], inlined)
	bodies: dict[str, list[dict[str, Any]]] = {name: [body] for name, body in rules.items() if name in names}
	nodes: list[object] = list(rules.values())
	while nodes:
		node: object = nodes.pop()
		if isinstance(node, list):
			nodes += node
		elif isinstance(node, dict):
			content: object = node.get("content")
			if (
				node.get("type") == "ALIAS" and node.get("named") and node.get("value") in names and isinstance(content, dict) and
				content.get("type") == "SYMBOL" and content.get("name") in rules
			):
				bodies.setdefault(str(node["value"]), []).append(rules[str(content["name"])])
			nodes += node.values()
	# 隠れた規則の見積の不動点（最小は減り，最大は増える方向だけに動く）
	estimates: dict[tuple[str, bool, str], tuple[int, int]] = {}
	requested: set[tuple[str, bool, str]] = set()
	targets_of: dict[str, list[str]] = {
		kind: sorted(fields & set().union(*(reachable_fields(body, rules, inlined) for body in body_list))) for kind, body_list in
		bodies.items()
	}
	for kind, body_list in bodies.items():
		for body in body_list:
			for target in targets_of[kind]:
				field_counts(body, False, target, rules, inlined, estimates, requested)
	is_changed: bool = True
	while is_changed:
		is_changed = False
		for key in sorted(requested):
			found: set[tuple[str, bool, str]] = set()
			value: tuple[int, int] = field_counts(rules[key[0]], key[1], key[2], rules, inlined, estimates, found)
			if estimates.get(key) != value:
				estimates[key] = value
				is_changed = True
			if not found <= requested:
				requested |= found
				is_changed = True
	# 種別毎の要件
	requirements: set[str] = set()
	fields_of: dict[str, set[str]] = {}
	for kind, body_list in bodies.items():
		for target in targets_of[kind]:
			counts: list[tuple[int, int]] = [field_counts(body, False, target, rules, inlined, estimates, set()) for body in body_list]
			if not (high := max(count[1] for count in counts)):
				continue
			fields_of.setdefault(kind, set()).add(target)
			requirements.add(f"{kind}.{target} present")
			if high > 1:
				requirements.add(f"{kind}.{target} many")
			if not min(count[0] for count in counts):
				requirements.add(f"{kind}.{target} absent")
	# 要件と親毎の場の返戻
	return requirements, fields_of

def read_rows(dump_text: str) -> list[list[Any]]:
	"""`dumpast` の `--spans` の出力の各行を読む
	出力のバイト数 B に対して O(B)
	引数：
		dump_text: 各行が JSON の配列の出力
	戻値：
		`[深さ,"N"|"U",種別,開始,終了,フィールド]` の並び
	送出例外：
		json.JSONDecodeError: 行が JSON の配列として読めない場合
	"""
	# 全ての行を１つの配列とした読取の返戻
	return json.loads("[" + ",".join(dump_text.splitlines()) + "]")

def dump_roles(rows: list[list[Any]], fields_of: dict[str, set[str]]) -> set[str]:
	"""`dumpast` の `--spans` の出力から，`ERROR` の部分木の外の親が役割を持つ場を満たした要件を集める
	行数 N と親毎の場の数 F に対して O(NF)
	引数：
		rows: `[深さ,"N"|"U",種別,開始,終了,フィールド]` の並び
		fields_of: 親の種別 → 役割を持つ場の名前の集合
	戻値：
		満たした要件（`role_requirements` と同じ書式）
	"""
	# 先行順の深さで親を辿り，`ERROR` の部分木の中の親と子・`MISSING` の子を数えない
	found: set[str] = set()
	stack: list[tuple[int, str, dict[str, int]|None]] = []
	instances: list[tuple[str, dict[str, int]]] = []
	error_depth: int|None = None
	for row in rows:
		depth: int
		named: str
		kind: str
		field: str
		depth, named, kind, _, _, field = row
		while stack and stack[-1][0] >= depth:
			stack.pop()
		if error_depth is not None and depth <= error_depth:
			error_depth = None
		counts: dict[str, int]|None = None
		if error_depth is None and kind == "ERROR":
			error_depth = depth
		elif error_depth is None and named == "N" and kind in fields_of:
			counts = {}
			instances.append((kind, counts))
		if error_depth is None and kind != "MISSING" and field and stack and (parent := stack[-1][2]) is not None:
			parent[field] = parent.get(field, 0) + 1
		stack.append((depth, kind, counts))
	# 親の実例毎の出現・並び・省略の記録
	for kind, counts in instances:
		for name in fields_of[kind]:
			count: int = counts.get(name, 0)
			found.add(f"{kind}.{name} " + ("absent" if not count else "present"))
			if count > 1:
				found.add(f"{kind}.{name} many")
	# 満たした要件の返戻
	return found

def dump_types(rows: list[list[Any]]) -> set[str]:
	"""`dumpast` の `--spans` の出力から，`ERROR` の部分木の外に在る名前付ノード種別を集める
	行数 N に対して O(N)
	引数：
		rows: `[深さ,"N"|"U",種別,開始,終了,フィールド]` の並び
	戻値：
		名前付ノード種別の集合（`ERROR`, `MISSING` を除く）
	"""
	# 先行順の深さで `ERROR` の部分木を除いた収集
	found: set[str] = set()
	error_depth: int|None = None
	for row in rows:
		depth: int
		named: str
		kind: str
		depth, named, kind = row[:3]
		if error_depth is not None and depth <= error_depth:
			error_depth = None
		if error_depth is not None:
			continue
		if kind == "ERROR":
			error_depth = depth
		elif named == "N" and kind != "MISSING":
			found.add(kind)
	# 文法の形として読める種別の返戻
	return found

def golden_cases(golden: Path) -> dict[str, list[tuple[Path, str]]]:
	"""整形規則を適用する `golden` の入力を文法毎に集める
	見送・失敗を期待する入力とテンプレートは除く
	入力数 F に対して O(F log F)
	引数：
		`golden`: `golden` の目録
	戻値：
		文法の名前 →（入力，`dumpast` の拡張子）の一覧
	送出例外：
		OSError: テストケースの一覧を読めない場合
		SystemExit: 対応の無い `golden` の言語が在る場合
		UnicodeDecodeError: テストケースの一覧を UTF-8 として読めない場合
		ValueError: テストケースの一覧に不正な行が在る場合
	"""
	# 言語の目録毎の入力の振分
	settings: dict[Path, dict[str, str]] = read_settings(golden)
	cases: dict[str, list[tuple[Path, str]]] = {name: [] for name in GRAMMARS}
	for directory in sorted(path for path in golden.iterdir() if path.is_dir() and path.name not in TEMPLATE_LANGS):
		if directory.name not in GOLDEN_LANGS:
			raise SystemExit("文法の対応が無い golden の言語：" + directory.name)
		grammar: str
		ext: str
		grammar, ext = GOLDEN_LANGS[directory.name]
		cases[grammar] += [(src, ext) for src in sorted(directory.glob("*.in")) if not settings.get(src, {}).keys() & REJECTIONS]
	# 文法毎の入力の返戻
	return cases

def parse_types(dumpast: Path, src: Path, ext: str, fields_of: dict[str, set[str]]) -> tuple[set[str], set[str]]:
	"""入力を `dumpast` で解析し，現れる名前付ノード種別と満たした役割・並びの要件を集める
	入力のバイト数 B，パーサーの実行時間 T と出力の行数 N・親毎の場の数 F に対して O(B+T+NF)
	引数：
		`dumpast`: `dumpast` のパス
		src: 入力
		ext: 文法を選ぶ拡張子
		fields_of: 親の種別 → 役割を持つ場の名前の集合
	戻値：
		名前付ノード種別の集合と，満たした役割・並びの要件の集合
	送出例外：
		RuntimeError: `dumpast` が失敗した場合
		OSError: 入力を読めない又は `dumpast` を起動出来ない場合
		subprocess.TimeoutExpired: `dumpast` が制限時間内に完了しない場合
	"""
	# 標準入力から拡張子で文法を選んだ解析
	rows: list[list[Any]] = read_rows(dump_source(dumpast, ("--spans",), src.read_bytes().decode("UTF-8", "surrogateescape"), ext))
	# 構文木の種別と役割・並びの返戻
	return dump_types(rows), dump_roles(rows, fields_of)

def collect(
	dumpast: Path,
	cases: dict[str, list[tuple[Path, str]]],
	grammars: list[str],
	fields_of: dict[str, dict[str, set[str]]]
) -> tuple[dict[str, set[str]], dict[str, set[str]]]:
	"""指定の文法の `golden` の入力に現れる名前付ノード種別と，満たした役割・並びの要件を集める
	入力の総バイト数 B，解析の総実行時間 T と出力の総行数 N・親毎の場の数 F に対して O(B+T+NF)
	引数：
		`dumpast`: `dumpast` のパス
		cases: 文法毎の入力
		grammars: 対象の文法
		fields_of: 文法の名前 → 親の種別 → 役割を持つ場の名前の集合
	戻値：
		文法の名前 → 現れた種別の集合と，文法の名前 → 満たした要件の集合
	送出例外：
		RuntimeError: `dumpast` が失敗した場合
		OSError: 入力を読めない又は `dumpast` を起動出来ない場合
		subprocess.TimeoutExpired: `dumpast` が制限時間内に完了しない場合
	"""
	# 入力毎の解析の並行実行と文法毎の和集合
	tasks: list[tuple[str, Path, str]] = [(grammar, src, ext) for grammar in grammars for src, ext in cases[grammar]]
	found: dict[str, set[str]] = {grammar: set() for grammar in grammars}
	roles: dict[str, set[str]] = {grammar: set() for grammar in found}
	with concurrent.futures.ThreadPoolExecutor(max_workers=JOBS) as pool:
		results: Iterable[tuple[set[str], set[str]]] = (
			pool.map(lambda task: parse_types(dumpast, task[1], task[2], fields_of[task[0]]), tasks)
		)
		for (grammar, _, _), (types, met) in zip(tasks, results):
			found[grammar] |= types
			roles[grammar] |= met
	# 文法毎の種別と要件の返戻
	return found, roles

def shortfalls(expected: dict[str, set[str]], found: dict[str, set[str]]) -> dict[str, list[str]]:
	"""文法に在って `golden` に無い種別を文法毎に文字コード順で求める
	種別の総数 K に対して O(K log K)
	引数：
		expected: 文法毎の名前付ノード種別
		found: 文法毎の `golden` に現れた種別
	戻値：
		文法の名前 → 不足の種別（文字コード順）
	"""
	# 差集合の文字コード順の返戻
	return {grammar: sorted(types - found.get(grammar, set())) for grammar, types in expected.items()}

def report(sections: list[tuple[str, dict[str, list[str]], dict[str, set[str]]]]) -> tuple[list[str], int]:
	"""不足の一覧の表示行と終了コードを求める
	要件の総数 K に対して O(K log K)
	引数：
		sections: （区分の名前，文法毎の不足，文法毎の要件）の並び
	戻値：
		表示行と終了コード（不足が１件でも在れば１，無ければ０）
	"""
	# 文法の名前の文字コード順・区分の順の表示
	lines: list[str] = []
	for grammar in sorted({grammar for _, missing, _ in sections for grammar in missing}):
		for title, missing, expected in sections:
			if grammar not in missing:
				continue
			count: int = len(expected[grammar])
			lines.append(f"{grammar} {title}: {count - len(missing[grammar])}/{count} covered, {len(missing[grammar])} missing")
			lines += ["\t" + item for item in missing[grammar]]
	total: int = sum(len(items) for _, missing, _ in sections for items in missing.values())
	lines.append(f"syntax coverage: {total} missing")
	# 表示行と不足の有無の終了コードの返戻
	return lines, 1 if total else 0

def self_test(dumpast: Path|None) -> list[str]:
	"""判定の正誤対と，`dumpast` を指定した場合は其の構文木の読取を確かめる
	固定の検査例の大きさと `dumpast` の実行時間 T に対して O(T)
	引数：
		`dumpast`: 実際の構文木を読む `dumpast`（無ければ読取の検査を省く）
	戻値：
		期待と異なった検査の説明
	送出例外：
		RuntimeError: `dumpast` が失敗した場合
		OSError: 一時ファイルの読み書き又は `dumpast` の起動が失敗する場合
		subprocess.TimeoutExpired: `dumpast` が制限時間内に完了しない場合
	"""
	# 上位型・無名を除き，名前付だけを数える事の検査
	errors: list[str] = []
	entries: list[dict[str, object]] = [
		{"type": "_expression", "named": True, "subtypes": [{"type": "identifier", "named": True}]},
		{"type": "identifier", "named": True},
		{"type": "decltype", "named": True, "fields": {}},
		{"type": "decltype", "named": False},
		{"type": ";", "named": False}
	]
	if (types := named_types(entries)) != {"decltype", "identifier"}:
		errors.append(f"named_types: {sorted(types)}")
	# 外部スキャナーが返さないトークンだけを求め，対応を読めない場合と，規則・別名からも作れる名前を除かない事の検査
	tokens: dict[str, Any] = {
		"externals": [{"type": "SYMBOL", "name": "text"}, {"type": "SYMBOL", "name": "mark"}, {"type": "STRING", "value": "else"}],
		"rules": {"program": {"type": "SYMBOL", "name": "text"}}
	}
	scan: str = "enum TokenType {\n\tTEXT, // MARK\n\tMARK,\n\tELSE\n};\nif(valid_symbols[MARK]) lexer->result_symbol = TEXT;\n"
	alias: dict[str, Any] = {"type": "ALIAS", "named": True, "value": "mark", "content": {"type": "SYMBOL", "name": "text"}}
	for title, grammar, scanner, unreturned in (
		("unreturned", tokens, scan, {"mark"}),
		("returned", tokens, scan + "lexer->result_symbol = MARK;\n", set()),
		("extra member", tokens, scan.replace("ELSE", "ELSE, END"), set()),
		("no enum", tokens, scan.replace("TokenType", "Kind"), set()),
		("rule", tokens | {"rules": {"mark": {"type": "BLANK"}}}, scan, set()),
		("alias", tokens | {"rules": {"program": alias}}, scan, set())
	):
		if (names := unreturned_tokens(grammar, scanner)) != unreturned:
			errors.append(f"unreturned_tokens {title}: {sorted(names)}")
	# 無名のトークン・`MISSING`・`ERROR` の部分木を数えず，`ERROR` の後の兄弟は数える事の検査
	dump: str = "\n".join(
		[
			"[0,\"N\",\"translation_unit\",0,9,\"\"]",
			"[1,\"N\",\"ERROR\",0,4,\"\"]",
			"[2,\"N\",\"inner_only\",0,2,\"\"]",
			"[3,\"N\",\"deep_inner\",0,1,\"\"]",
			"[1,\"U\",\"decltype\",4,5,\"\"]",
			"[1,\"N\",\"MISSING\",5,5,\"\"]",
			"[1,\"N\",\"after_error\",5,9,\"body\"]"
		]
	)
	if (types := dump_types(read_rows(dump))) != {"after_error", "translation_unit"}:
		errors.append(f"dump_types: {sorted(types)}")
	# 不足の文字コード順・件数・終了コードの検査（不足の有無の両方）
	expected: dict[str, set[str]] = {"b": {"_x", "a", "B"}, "a": {"z"}}
	lines: list[str]
	status: int
	required: dict[str, set[str]] = {"b": {"p.f present"}}
	(
		lines,
		status
	) = report([("kinds", shortfalls(expected, {"a": {"z"}, "b": {"a"}}), expected), ("roles", shortfalls(required, {}), required)])
	if (lines, status) != (
		[
			"a kinds: 1/1 covered, 0 missing",
			"b kinds: 1/3 covered, 2 missing",
			"\tB",
			"\t_x",
			"b roles: 0/1 covered, 1 missing",
			"\tp.f present",
			"syntax coverage: 3 missing"
		],
		1
	):
		errors.append(f"report with shortfalls: {lines} {status}")
	if status := report([("kinds", shortfalls(expected, {"a": {"z"}, "b": {"_x", "a", "B"}}), expected)])[1]:
		errors.append(f"report without shortfalls: {status}")
	# 役割の表の読取と，役割を持つ場だけの出現・並び・省略の要件の検査
	table: str = "ChildRoles[]{\n\t\t{\"body\", Core::ChildRole::Body},\n\t\t{\"left\", Core::ChildRole::Left}\n\t};"
	if (names := role_fields(table)) != {"body", "left"}:
		errors.append(f"role_fields: {sorted(names)}")
	try:
		role_fields("ChildRoles[]{\n\t};")
		errors.append("role_fields accepted an empty table")
	except SystemExit:
		pass
	# 内側の場が外側の場を覆う事，再帰する規則・別名・繰返・省略の要件の検査
	identifier: dict[str, Any] = {"type": "SYMBOL", "name": "identifier"}
	role_grammar: dict[str, Any] = {
		"rules": {
			"block": {
				"type": "SEQ",
				"members": [
					{"type": "FIELD", "name": "body", "content": {"type": "REPEAT", "content": {"type": "SYMBOL", "name": "statement"}}},
					{"type": "FIELD", "name": "left", "content": {"type": "SYMBOL", "name": "_hidden"}},
					{"type": "ALIAS", "named": True, "value": "renamed", "content": {"type": "SYMBOL", "name": "_renamed"}}
				]
			},
			"_hidden": {"type": "FIELD", "name": "name", "content": identifier},
			"_renamed": {"type": "FIELD", "name": "left", "content": identifier},
			"_specs": {
				"type": "CHOICE",
				"members": [
					{"type": "FIELD", "name": "type", "content": identifier},
					{"type": "SEQ", "members": [{"type": "SYMBOL", "name": "_specs"}, {"type": "STRING", "value": "const"}]}
				]
			},
			"decl": {
				"type": "SEQ",
				"members":
				[{"type": "SYMBOL", "name": "_specs"}, {"type": "FIELD", "name": "body", "content": {"type": "STRING", "value": ";"}}]
			},
			"statement": {"type": "STRING", "value": ";"},
			"identifier": {"type": "PATTERN", "value": "[a-z]+"},
			"wrapper": {
				"type": "FIELD",
				"name": "body",
				"content": {"type": "ALIAS", "named": True, "value": "_shown", "content": {"type": "STRING", "value": "x"}}
			}
		}
	}
	requirements: set[str]
	fields_of: dict[str, set[str]]
	requirements, fields_of = role_requirements(
		role_grammar,
		{"block", "decl", "identifier", "renamed", "statement", "wrapper"},
		{"body", "left", "name", "type"}
	)
	if (requirements, fields_of) != (
		{
			"block.body absent",
			"block.body many",
			"block.body present",
			"block.name present",
			"decl.body present",
			"decl.type present",
			"renamed.left present",
			"wrapper.body present"
		},
		{"block": {"body", "name"}, "decl": {"body", "type"}, "renamed": {"left"}, "wrapper": {"body"}}
	):
		errors.append(f"role_requirements: {sorted(requirements)} {fields_of}")
	# 末尾の式の後置の記号を，優先順位の高い規則の並びに数えず，低い規則と先頭の式の並びに数える事の検査
	expression: dict[str, Any] = {"type": "FIELD", "name": "left", "content": {"type": "SYMBOL", "name": "_expression"}}
	sign: dict[str, Any] = {"type": "FIELD", "name": "name", "content": {"type": "STRING", "value": "-"}}
	marked: dict[str, Any] = {
		"type": "SEQ",
		"members": [{"type": "SYMBOL", "name": "_expression"}, {"type": "STRING", "value": "?"}]
	}
	tail_rules: dict[str, dict[str, Any]] = {
		"_expression": {
			"type": "PREC",
			"value": -1,
			"content": {
				"type": "CHOICE",
				"members": [*[{"type": "SYMBOL", "name": name} for name in ("identifier", "loose", "postfix", "prefix")], marked]
			}
		},
		"identifier": {"type": "PATTERN", "value": "[a-z]+"},
		"loose": {"type": "PREC_RIGHT", "value": -2, "content": {"type": "SEQ", "members": [sign, expression]}},
		"postfix": {"type": "PREC_LEFT", "value": 6, "content": {"type": "SEQ", "members": [expression, sign]}},
		"prefix": {"type": "PREC_LEFT", "value": 7, "content": {"type": "SEQ", "members": [sign, expression]}},
		"statement": {"type": "PREC_LEFT", "value": 7, "content": {"type": "SEQ", "members": [sign, expression]}}
	}
	requirements, fields_of = role_requirements({"rules": tail_rules}, tail_rules.keys() - {"_expression"}, {"left"})
	many: set[str] = {item for item in requirements if item.endswith(" many")}
	if many != {"loose.left many", "postfix.left many", "statement.left many"}:
		errors.append(f"role_requirements at a rule tail: {sorted(many)}")
	# 式自身で始まらない並びは，優先順位の高い規則の末尾にも現れる事の検査
	tail_rules["_expression"]["content"]["members"].append({"type": "SEQ", "members": [marked["members"][1]] * 2})
	requirements, fields_of = role_requirements({"rules": tail_rules}, tail_rules.keys() - {"_expression"}, {"left"})
	if "prefix.left many" not in requirements:
		errors.append(f"role_requirements at a rule tail without recursion: {sorted(requirements)}")
	# 並び・省略・`ERROR` の中の親と子・`MISSING` の子の扱いの検査
	role_dump: str = "\n".join(
		[
			"[0,\"N\",\"program\",0,30,\"\"]",
			"[1,\"N\",\"block\",0,10,\"\"]",
			"[2,\"N\",\"x\",0,1,\"body\"]",
			"[2,\"U\",\"{\",1,2,\"body\"]",
			"[2,\"N\",\"MISSING\",2,2,\"left\"]",
			"[1,\"N\",\"block\",10,20,\"\"]",
			"[2,\"N\",\"ERROR\",10,15,\"left\"]",
			"[3,\"N\",\"block\",10,12,\"\"]",
			"[4,\"N\",\"y\",10,11,\"left\"]"
		]
	)
	fields_of = {"block": {"body", "left"}}
	if (
		(met := dump_roles(read_rows(role_dump), fields_of)) !=
		{"block.body many", "block.body present", "block.body absent", "block.left absent"}
	):
		errors.append(f"dump_roles: {sorted(met)}")
	# 見送・失敗の入力とテンプレート，文法の対応の無い言語の扱いの検査
	with tempfile.TemporaryDirectory(prefix="shaveformat-syntax-coverage-") as temp:
		golden: Path = Path(temp)
		names: tuple[str, ...] = "c/plain.in", "c/skipped.in", "c/failed.in", "erb/x.in", "h/header.in", "typescriptreact/x.in"
		for name in names:
			(golden / name).parent.mkdir(exist_ok=True)
			(golden / name).write_text("", encoding="UTF-8")
		(golden / "cases.tsv").write_text("c/failed\tfail\treason\nc/skipped\tskip\treason\n", encoding="UTF-8")
		cases: dict[str, list[tuple[Path, str]]] = golden_cases(golden)
		if (
			[(src.name, ext) for src, ext in cases["c"]] != [("plain.in", "c")] or
			[(src.name, ext) for src, ext in cases["cpp"]] != [("header.in", "h")] or
			[(src.name, ext) for src, ext in cases["tsx"]] != [("x.in", "tsx")] or sum(map(len, cases.values())) != 3
		):
			errors.append(f"golden_cases: {cases}")
		(golden / "unknown").mkdir()
		try:
			golden_cases(golden)
			errors.append("golden_cases accepted an unknown language")
		except SystemExit:
			pass
		# 実際の `golden` の言語の対応の検査
		try:
			golden_cases(GOLDEN)
		except SystemExit as error:
			errors.append(f"golden_cases: {error}")
		# 構築先の目録と生成先・原本の選択の検査
		build: Path = golden / "build"
		vendor: Path = golden / "vendor"
		for name, subdir in GRAMMARS.items():
			(vendor / ("tree-sitter-" + subdir)).mkdir(parents=True)
			(vendor / ("tree-sitter-" + subdir) / "node-types.json").write_text("[]", encoding="UTF-8")
		(build / "generated/c").mkdir(parents=True)
		(build / "generated/c/node-types.json").write_text("[]", encoding="UTF-8")
		paths: dict[str, Path] = node_types_paths(build, vendor)
		if paths["c"] != build / "generated/c/node-types.json" or paths["json"] != vendor / "tree-sitter-json/src/node-types.json":
			errors.append(f"node_types_paths without a manifest: {paths['c']} {paths['json']}")
		(build / "generated/go/abi15").mkdir(parents=True)
		(build / "generated/go/node-types.json").write_text("[]", encoding="UTF-8")
		(build / "grammar-parsers.tsv").write_text(
			"".join(
				name + "\t" + str(build / "generated/go/abi15/parser.c" if name == "go" else vendor / ("tree-sitter-" + subdir) / "parser.c") +
				"\n" for name, subdir in GRAMMARS.items()
			),
			encoding="UTF-8"
		)
		paths = node_types_paths(build, vendor)
		if paths["go"] != build / "generated/go/node-types.json" or paths["c"] != vendor / "tree-sitter-c/src/node-types.json":
			errors.append(f"node_types_paths with a manifest: {paths['go']} {paths['c']}")
		(build / "grammar-parsers.tsv").write_text("c\t" + str(vendor / "tree-sitter-c/src/parser.c") + "\n", encoding="UTF-8")
		try:
			node_types_paths(build, vendor)
			errors.append("node_types_paths accepted a manifest without every grammar")
		except SystemExit:
			pass
		# 実際の構文木の読取の検査（正しい入力と `ERROR` を含む入力）
		if dumpast:
			(source := golden / "source.in").write_text("int x;\n", encoding="UTF-8")
			c_fields: dict[str, set[str]] = {"declaration": {"declarator", "type"}}
			met: set[str]
			types, met = parse_types(dumpast, source, "c", c_fields)
			if not {"declaration", "identifier", "primitive_type", "translation_unit"} <= types:
				errors.append(f"parse_types: {sorted(types)}")
			if met != {"declaration.declarator present", "declaration.type present"}:
				errors.append(f"parse_types roles: {sorted(met)}")
			source.write_text("int x = (;\n", encoding="UTF-8")
			if "number_literal" in (types := parse_types(dumpast, source, "c", c_fields)[0]) or "ERROR" in types:
				errors.append(f"parse_types counted an error: {sorted(types)}")
			# 続けて渡す要求の応答が，前の要求に依らず単独の起動の出力と一致するかの検査
			for option in (), ("--spans",), ("--sexp",):
				for ext, text in ("c", "int x = (;\n// 数\n"), ("py", "x = 1"), ("c", "int x;\n"), ("json", ""):
					alone: bytes = (
						subprocess.run([str(dumpast), *option, "-", ext], input=text.encode(), capture_output=True, check=True, timeout=30).stdout
					)
					if dump_source(dumpast, option, text, ext).encode("UTF-8", "surrogateescape") != alone:
						errors.append(f"dump_source differs from a single run: {option} {ext} {text!r}")
	# 期待と異なった検査の返戻
	return errors

def main() -> int:
	"""文法の名前付ノード種別の `golden` に依る網羅を検査する
	入力の総バイト数 B・解析の総実行時間 T・種別の総数 K に対して O(B+T+K log K)
	戻値：
		終了コード（不足が無ければ０，在れば１，引数のエラーは２）
	送出例外：
		RuntimeError: `dumpast` が失敗した場合
		OSError: ファイルを読めない又は `dumpast` を起動出来ない場合
		json.JSONDecodeError: `node-types.json` 又は `dumpast` の出力を読めない場合
		subprocess.TimeoutExpired: `dumpast` が制限時間内に完了しない場合
	"""
	# 引数の解析
	parser: argparse.ArgumentParser = argparse.ArgumentParser(description="golden の入力に依る文法の名前付ノード種別の網羅の検査")
	parser.add_argument("--self-test", action="store_true")
	parser.add_argument("--dumpast", type=Path)
	parser.add_argument("--build-dir", type=Path)
	parser.add_argument("--vendor-dir", type=Path, default=ROOT / "vendor")
	parser.add_argument("grammars", nargs="*", metavar="grammar")
	args: argparse.Namespace = parser.parse_args()
	if args.self_test:
		if errors := self_test(args.dumpast):
			for error in errors:
				print("FAIL", error)
			# 自己検査の失敗の返戻
			return 1
		print("syntax coverage self-test: passed")
		# 自己検査の正常終了の返戻
		return 0
	if unknown := [grammar for grammar in args.grammars if grammar not in GRAMMARS]:
		print("unknown grammar:", *unknown, file=sys.stderr)
		# 綴りのエラーを検査０件の成功と読ませない事の返戻
		return 2
	# 文法の種別と `golden` に現れる種別の照合
	dumpast: Path = args.dumpast or default_dumpast()
	paths: dict[str, Path] = node_types_paths(args.build_dir or dumpast.parent, args.vendor_dir)
	grammars: list[str] = args.grammars or list(GRAMMARS)
	fields: set[str] = role_fields(ROLE_TABLE.read_text(encoding="UTF-8"))
	expected: dict[str, set[str]] = {}
	required: dict[str, set[str]] = {}
	fields_of: dict[str, dict[str, set[str]]] = {}
	for grammar in grammars:
		entries: list[dict[str, object]] = json.loads(paths[grammar].read_text(encoding="UTF-8"))
		expected[grammar] = named_types(entries)
		if not (rules := paths[grammar].with_name("grammar.json")).is_file():
			raise SystemExit("grammar.json が無い：" + grammar + "：" + str(rules))
		content: dict[str, Any] = json.loads(rules.read_text(encoding="UTF-8"))
		if (
			(scanner := rules.with_name("scanner.c")).is_file() and
			(unreturned := expected[grammar] & unreturned_tokens(content, scanner.read_text(encoding="UTF-8")))
		):
			print(f"{grammar} kinds never returned by the scanner:", *sorted(unreturned))
			expected[grammar] -= unreturned
		required[grammar], fields_of[grammar] = role_requirements(content, expected[grammar], fields)
	found: dict[str, set[str]]
	met: dict[str, set[str]]
	found, met = collect(dumpast, golden_cases(GOLDEN), grammars, fields_of)
	lines: list[str]
	status: int
	lines, status = report([("kinds", shortfalls(expected, found), expected), ("roles", shortfalls(required, met), required)])
	print("\n".join(lines))
	# 不足の有無の返戻
	return status

if __name__ == "__main__":
	sys.exit(main())
