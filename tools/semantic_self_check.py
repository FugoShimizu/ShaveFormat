#! /usr/bin/env python3
# 意味比較ツールの誤検出と見逃しの自己検査
# 正誤対は `semantic_self_check_pairs.py` に置く
from __future__ import annotations

from semantic_core import (
	Ancestors,
	AUXILIARY_PARSERS,
	AuxiliaryParser,
	awaited_regex_roots,
	classic_script_source,
	classify,
	COMMAND_TIMEOUT,
	comparison_roots,
	content_signature,
	css_reading_roots,
	doc_c_parameter_bindings,
	doc_items,
	doc_records,
	DocIndex,
	dump_ast,
	DUMPAST,
	empty_macro_places,
	expanded_macro_text,
	forest_sexpr,
	has_error,
	is_comment,
	is_documentation_preserved,
	is_structure_allowed,
	MacroCache,
	MacroState,
	Node,
	normalize,
	NormNode,
	nul_text_roots,
	parse_dump,
	parse_spans,
	parser_ext,
	partial_structure,
	repair_comparison_source,
	source_leaves,
	source_observation_signature,
	transform_context,
	transform_nodes,
	TransformIndex,
	TreeFacts,
	UNCHECKED_POSITIONS,
	UNCONFIRMED_AUXILIARY,
	UNCONFIRMED_AUXILIARY_VERSION,
	UNSEEN_MACROS
)

from semantic_erb import erb_problem
from semantic_golden import decode_source, placeable_source, ruby_spelling_difference
from semantic_self_check_pairs import SELF_CHECK_PAIRS
from semantic_tables import LANGS

import os
import subprocess

from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

def dump_input_check() -> list[str]:
	"""全出力形式で，空の正常入力を受理し，読込・出力の失敗を拒否する
	固定数の小入力に対するパーサーの起動費用 P に対し O(P)
	戻値：
		入口の成功・失敗の契約と違うケースの一覧
	送出例外：
		OSError: 一時入力の作成又はパーサーの起動が失敗する場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# ダンプの入力受理の照合
	found: list[str] = []
	mode: tuple[str, ...]
	command: list[str]
	stdin: bytes|None
	temp: str
	content: bytes
	with TemporaryDirectory(prefix="shavefmt-dump-input-") as temp:
		base: Path = Path(temp)
		directory: Path = base / "directory.cpp"
		directory.mkdir()
		for mode in (), ("--types-only",), ("--spans",):
			for content in b"", b"int x;":
				path: Path = base / "source.cpp"
				path.write_bytes(content)
				for command, stdin in ([str(path)], None), (["-", "cpp"], content):
					if (
						(result := subprocess.run([str(DUMPAST), *mode, *command], input=stdin, capture_output=True, timeout=COMMAND_TIMEOUT))
						.returncode or result.stderr or not result.stdout
					):
						found.append(f"正常な入力を拒否：{mode} {command} {content!r}")
					elif content and b"declaration" not in result.stdout:
						found.append(f"正常な入力の宣言が無い：{mode} {command}")
			if (
				not (result := subprocess.run([str(DUMPAST), *mode, str(directory)], capture_output=True, timeout=COMMAND_TIMEOUT))
				.returncode or not result.stderr or result.stdout
			):
				found.append(f"ディレクトリーの読込失敗を受理：{mode}")
			if os.name == "posix":
				descriptor: int = os.open(directory, os.O_RDONLY)
				try:
					result: subprocess.CompletedProcess[bytes] = (
						subprocess.run([str(DUMPAST), *mode, "-", "cpp"], stdin=descriptor, capture_output=True, timeout=COMMAND_TIMEOUT)
					)
				finally:
					os.close(descriptor)
				if not result.returncode or not result.stderr or result.stdout:
					found.append(f"標準入力の読込失敗を受理：{mode}")
				reader: int
				writer: int
				reader, writer = os.pipe()
				os.close(reader)
				try:
					result = subprocess.run(
						[str(DUMPAST), *mode, "-", "cpp"],
						input=b"int x;",
						stdout=writer,
						stderr=subprocess.PIPE,
						timeout=COMMAND_TIMEOUT
					)
				finally:
					os.close(writer)
				if not result.returncode:
					found.append(f"出力先の失敗を成功にした：{mode}")
	# 入力契約の不一致の返戻
	return found

def dump_traversal_check() -> list[str]:
	"""深い構文木の型一覧と，通常出力の先行順を独立した木の形と照合する
	ネストの深さ D とパーサーの実行費用 P に対して O(D+P)
	戻値：
		出力の失敗又は走査順の食違の一覧
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: 通常出力のパーサーが失敗する場合
		ValueError: パーサーの出力が不正な場合
		json.JSONDecodeError: パーサーのノード値が有効な JSON でない場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 呼出スタックに依存しない走査の深さと，括弧の先行順の期待
	depth: int = 32768 # 深い式でも再帰の上限に依存しない事を確かめる
	source: str = "x=" + "(" * depth + "1" + ")" * depth + ";\n"
	expected: list[str] = ["program", "expression_statement", "assignment_expression", "identifier", "="]
	expected += ["parenthesized_expression", "("] * depth + ["number"] + [")"] * depth + [";"]
	result: subprocess.CompletedProcess[str] = subprocess.run(
		[str(DUMPAST), "--types-only", "-", "js"],
		input=source,
		capture_output=True,
		text=True,
		timeout=COMMAND_TIMEOUT,
		encoding="UTF-8"
	)
	found: list[str] = []
	if result.returncode or result.stderr or result.stdout.splitlines() != expected:
		found.append(f"深い AST の型一覧が不正：終了値 {result.returncode}")
	# 通常出力の罫線は，括弧と演算を持つ代入の親子関係を表す
	shallow: str = "x=(1)+2;\n"
	roots: list[Node] = parse_dump(dump_ast(shallow, "js"), shallow)
	pending: list[tuple[Node, int]] = [(root, 0) for root in reversed(roots)]
	actual: list[tuple[str, int]] = []
	while pending:
		node: Node
		level: int
		node, level = pending.pop()
		actual.append((node.type, level))
		pending.extend((child, level + 1) for child in reversed(node.children))
	if actual != [
		("program", 0),
		("expression_statement", 1),
		("assignment_expression", 2),
		("identifier", 3),
		("=", 3),
		("binary_expression", 3),
		("parenthesized_expression", 4),
		("(", 5),
		("number", 5),
		(")", 5),
		("+", 4),
		("number", 4),
		(";", 2)
	]:
		found.append("通常の AST 出力の先行順・親子関係が不正")
	# 既定の罫線出力も残し，位置の出力への移行で別の利用経路を失わない
	if (
		ordinary := subprocess.run(
			[str(DUMPAST), "-", "js"],
			input=shallow,
			capture_output=True,
			text=True,
			timeout=COMMAND_TIMEOUT,
			encoding="UTF-8"
		)
	).returncode or ordinary.stderr:
		found.append("既定の AST 出力が失敗した")
	else:
		ordinary_roots: list[Node] = parse_dump(ordinary.stdout, shallow)
		plain: list[tuple[str, int, int]] = [(node.type, begin, end) for node, begin, end in source_leaves(roots)]
		ordinary_types: list[str] = []
		pending_nodes: list[Node] = list(reversed(ordinary_roots))
		while pending_nodes:
			node = pending_nodes.pop()
			ordinary_types.append(node.type)
			pending_nodes.extend(reversed(node.children))
		if (
			ordinary_types != [name for name, _ in actual] or plain !=
			[("identifier", 0, 1), ("=", 1, 2), ("(", 2, 3), ("number", 3, 4), (")", 4, 5), ("+", 5, 6), ("number", 6, 7), (";", 7, 8)]
		):
			found.append("既定の走査順又は独立した原文の範囲と違う")
	# 走査の食違の返戻
	return found

def deep_walk_check() -> list[str]:
	"""深い正当な木と末端の反例で，全ての木の走査の順序と拒否を確かめる
	期待は木の構造と，保持するトークン・束縛から手で定める
	深さ D と各検査の費用 P に対して O(D+P)
	戻値：
		走査の順序又は深さへの依存が違う検査の一覧
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーの起動又は原文の対応付が失敗する場合
		ValueError: パーサーの出力が不正な場合
		json.JSONDecodeError: パーサーの出力をデコード出来ない場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	from verify_golden_spec import syntax_lines
	from verify_runtime import merge_text, python_tree
	from verify_space_random_ast import fingerprint
	# 呼出スタックの上限を超える木の構築
	depth: int = 2048 # 走査の深さに依存する退行を検出する
	root: Node = Node("", "N", "wrapper")
	current: Node = root
	for _ in range(depth):
		child: Node = Node("", "N", "wrapper")
		current.children: list[Node] = [child]
		current = child
	leaf: Node = Node("value", "N", "string_content")
	current.children: list[Node] = [leaf]
	found: list[str] = []
	# 親リンクの欠落を，最適化で除かれる `assert` だけに任せない
	for has_node in False, True:
		ancestors: Ancestors = Ancestors(None, leaf) if has_node else Ancestors()
		ancestors.depth: int = 2 if has_node else 1
		try:
			ancestors[-ancestors.depth]
		except RuntimeError:
			pass
		else:
			found.append("宣言した深さと矛盾する祖先のリンクを受理した")
	if (valid := Ancestors(Ancestors(None, root), leaf))[-1] is not leaf or valid[-2] is not root:
		found.append("正当な祖先の順序が変わった")
	# Unicode のバイト位置と，同じ本文の別々の出現を独立した位置で識別する
	span_source: str = "字 x x"
	span_dump: str = "\n".join(
		(
			"[0,\"N\",\"program\",0,7,\"\"]",
			"[1,\"N\",\"identifier\",0,3,\"\"]",
			"[1,\"N\",\"identifier\",4,5,\"\"]",
			"[1,\"N\",\"identifier\",6,7,\"\"]"
		)
	)
	if [(start, end) for _, start, end in source_leaves(parse_spans(span_source, span_dump))] != [(0, 1), (2, 3), (4, 5)]:
		found.append("Unicode 又は同じ本文の範囲が違う")
	try:
		parse_spans("x", "[0,\"N\",\"program\",0,1,\"\"]\n[1,\"N\",\"identifier\",0,2,\"\"]")
	except ValueError:
		pass
	else:
		found.append("所有範囲外のダンプを受理した")
	expected: str = "(wrapper " * (depth + 1) + "(string_content 'value')" + ")" * (depth + 1)
	if has_error([root]) or TreeFacts([root]).binding[root] or forest_sexpr([root]) != expected:
		found.append("深い正常な木のエラー・束縛・正規形が違う")
	if content_signature([root]) != ("value",) or len(fingerprint([root])) != depth + 2:
		found.append("深い正常な木の内容・指紋が違う")
	leaf.type: str = "ERROR"
	if not has_error([root]):
		found.append("深い末端のエラーを見逃した")
	leaf.type: str = "lexical_declaration"
	if not TreeFacts([root]).binding[root]:
		found.append("深い末端の束縛を見逃した")
	# 内側で閉じる束縛を外側の本体へ持ち出さない
	binding_leaf: Node = Node("", "N", "lexical_declaration")
	binding_scope: Node = Node("", "N", "statement_block")
	binding_scope.children: list[Node] = [binding_leaf]
	binding_parent: Node = Node("", "N", "if_statement")
	binding_parent.children: list[Node] = [binding_scope]
	if (
		not (binding_facts := TreeFacts([binding_parent])).binding[binding_leaf] or binding_facts.binding[binding_scope] or
		binding_facts.binding[binding_parent]
	):
		found.append("有効範囲に従う束縛の投影が違う")
	# 空の並びの全ての層を調べ，末端の値を見逃さない事の照合
	current = root
	while current.children:
		current.type: str = "argument_list"
		current = current.children[0]
	current.kind, current.type, current.text = "U", ")", ")"
	if not Node.is_empty_list(root):
		found.append("深い空の実引数の並びを拒んだ")
	current.kind, current.type, current.text = "N", "identifier", "value"
	if Node.is_empty_list(root):
		found.append("空でない実引数の並びを透過した")
	# 深い単項式の正準形と，末端の値の違いを独立した期待で検査する
	for count in 500, 1000, 2000, 4000:
		leaf: Node = Node("value", "N", "identifier")
		unary: Node = leaf
		for _ in range(count):
			parent: Node = Node("", "N", "unary_expression")
			parent.children: list[Node] = [Node("!", "U", "!"), unary]
			unary = parent
		expected: str = "(unary_expression (! '!') " * count + "(identifier 'value')" + ")" * count
		if forest_sexpr([unary], "javascript") != expected:
			found.append(f"深い単項式の正準形が違う：{count}")
		leaf.text: str = "other"
		if forest_sexpr([unary], "javascript") == expected:
			found.append(f"深い単項式の値の変更を見逃した：{count}")
	# 非空の末端を持つ重なった並びも，同じ計数結果を共有する
	leaf = Node("value", "N", "identifier")
	current = leaf
	for _ in range(depth):
		parent = Node("", "N", "argument_list")
		parent.children: list[Node] = [current]
		current = parent
	if forest_sexpr([current]) != "(identifier 'value')":
		found.append("重なった並びの非空の末端を失った")
	leaf.text: str = "other"
	if forest_sexpr([current]) != "(identifier 'other')":
		found.append("編集前の並びの計数結果を持ち越した")
	# 実際のダンプと，葉だけを変えた反例の意味比較
	source: str = "x=" + "(" * 512 + "1" + ")" * 512 + ";\n"
	candidate: str = "x=2;\n"
	parsed: list[Node] = parse_dump(dump_ast(source, "js"), source)
	changed: list[Node] = parse_dump(dump_ast(candidate, "js"), candidate)
	if has_error(parsed) or forest_sexpr(parsed, "javascript") == forest_sexpr(changed, "javascript"):
		found.append("深い実際の構文の値の変更を見逃した")
	# JSX の値・Python の式・埋込領域の既存の走査の照合
	value: object = {"tag": "p", "props": {"id": 1}, "children": ["first", "second"]}
	for _ in range(depth):
		value = [value]
	merged: object = merge_text(value)
	for _ in range(depth):
		merged = merged[0]
	if merged != {"tag": "p", "props": {"id": 1}, "children": ["firstsecond"]}:
		found.append("深い JSX の子の連結が違う")
	if python_tree("x=" + "+".join(["1"] * 512)) == python_tree("x=2"):
		found.append("深い Python の式の変更を見逃した")
	if syntax_lines("html/embedded.out", ["<script>const s=\"text\";</script>"]).lines != ["<script>const s=\"____\";</script>"]:
		found.append("埋込の逐語本文を構文と誤認した")
	# 深い木の正誤対の結果の返戻
	return found

def ruby_spelling_self_check(excluded: list[str]|None) -> list[str]:
	"""Windows-31J の NEC 特殊文字と IBM 拡張文字（同じ U+2160）の入替を見逃さず，保った候補を誤検出しない事を照合する
	正誤対の数 F・１対の照合費用 P に対して O(FP)
	引数：
		excluded: 処理系が無い場合の未確認の格納先
	戻値：
		判定が食い違う正誤対の一覧
	送出例外：
		OSError: 処理系又はパーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		ValueError: パーサーの位置表が不正な場合
		subprocess.TimeoutExpired: 処理系又はパーサーが制限時間内に終了しない場合
	"""
	# トークンのバイト列の入替と許可した変更の照合
	found: list[str] = []
	source: bytes = b"# coding: windows-31j\nx = \"\x87\x54\"\ny\xfa\x4a = 1\n"
	for label, candidate, should_preserve in (
		("空行の追加", b"# coding: windows-31j\nx = \"\x87\x54\"\n\ny\xfa\x4a = 1\n", True),
		("コメントの追加", b"# coding: windows-31j\n# \xfa\x4a\nx = \"\x87\x54\"\ny\xfa\x4a = 1\n", True),
		("文字列の綴りの入替", b"# coding: windows-31j\nx = \"\xfa\x4a\"\ny\xfa\x4a = 1\n", False),
		("識別子の綴りの入替", b"# coding: windows-31j\nx = \"\x87\x54\"\ny\x87\x54 = 1\n", False)
	):
		result: str|None = ruby_spelling_difference(source, candidate)
		if result is None:
			if excluded is not None:
				excluded.append("Ruby " + label + ": 処理系で宣言の文字の境界を読めない")
			continue
		if (not result) != should_preserve:
			found.append("Ruby " + label + ": トークンのバイト列の判定が条文と違う")
	# 自己検査の食違の返戻
	return found

def encoding_comment_self_check(keys: list[str]) -> list[str]:
	"""残すと処理系の読むエンコーディングが変わるコメントの脱落だけを許し，残せるコメントの脱落を見逃さない事を照合する（整形仕様 5.1.2, 8.6）
	宣言の無い不正なバイトは，１バイトずつの不透明な字として保つ（整形仕様 5.1.1）
	正誤対の数 F・１対の照合費用 P に対して O(FP)
	引数：
		keys: 検査する言語キーの一覧
	戻値：
		判定が食い違う正誤対の一覧
	送出例外：
		OSError: 処理系又はパーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		ValueError: パーサーの位置表が不正な場合
		subprocess.TimeoutExpired: 処理系又はパーサーが制限時間内に終了しない場合
	"""
	# 宣言の位置へ上がるコメントと，宣言を読む行から外すコメントの脱落の照合
	found: list[str] = []
	raised: bytes = "# 説明\n\n# coding: latin-1\n# 後の説明\nx = \"é\"\n".encode()
	pushed: bytes = b"# First. Second.\n# coding: latin-1\nx = \"\xe9\"\n"
	joined: bytes = b"# First. coding: iso-8859-1. Third.\nx = \"\xe9\"\n"
	for lang, label, source, candidate, should_preserve in (
		("python", "宣言の位置へ上がるコメントの脱落", raised, "# 説明\n# 後の説明\nx = \"é\"\n".encode(), True),
		("python", "宣言の位置へ上がるコメントと前のコメントの脱落", raised, "# 後の説明\nx = \"é\"\n".encode(), False),
		("python", "宣言の位置へ上がるコメントと後のコメントの脱落", raised, "# 説明\nx = \"é\"\n".encode(), False),
		("python", "宣言の位置へ上がるコメントの脱落と値の変更", raised, "# 説明\n# 後の説明\nx = \"e\"\n".encode(), False),
		("python", "読みを変えない宣言の脱落", b"# a\n\n# coding: latin-1\nx = 1\n", b"# a\nx = 1\n", False),
		("python", "読まれない位置に残せる宣言の脱落", "# a\n# b\n# coding: latin-1\nx = \"é\"\n".encode(), "# a\n# b\nx = \"é\"\n".encode(), False),
		("python", "宣言を読む行から外すコメントの脱落", pushed, b"# coding: latin-1\nx = \"\xe9\"\n", True),
		("python", "宣言を読む行から外す論理行の脱落", pushed, b"# First\n# coding: latin-1\nx = \"\xe9\"\n", True),
		("python", "宣言の前に残せるコメントの脱落", b"# First.\n# coding: latin-1\nx = \"\xe9\"\n", b"# coding: latin-1\nx = \"\xe9\"\n", False),
		("python", "宣言を読む行から外しても読みの変わらないコメントの脱落", b"# A. B.\n# coding: latin-1\nx = 1\n", b"# coding: latin-1\nx = 1\n", False),
		("python", "宣言の無い不正なバイトの保持", b"a=\"\xe9\"\nb=1\n", b"a = \"\xe9\"\nb = 1\n", True),
		("python", "宣言の無い不正なバイトの変更", b"a=\"\xe9\"\nb=1\n", b"a = \"\xe8\"\nb = 1\n", False),
		("python", "本文の頭の記号の字を保つ先頭のコメントの文の分割", b"## Alpha. Beta\nx = 1\n", b"# # Alpha\n# Beta\nx = 1\n", True),
		("python", "先頭のコメントの本文の頭の記号の字の脱落", b"## Alpha. Beta\nx = 1\n", b"# Alpha\n# Beta\nx = 1\n", False),
		("ruby", "宣言の位置へ上がるコメントの脱落", "#! ruby\n\n# coding: latin1\nx = \"é\"\n".encode(), "#! ruby\nx = \"é\"\n".encode(), True),
		(
			"ruby",
			"宣言の位置へ上がる物の後のコメントの脱落",
			"#! ruby\n\n# coding: latin1\n# a\nx = \"é\"\n".encode(),
			"#! ruby\nx = \"é\"\n".encode(),
			False
		),
		("ruby", "宣言と同じ行に残した前の論理行", joined, b"# First. coding: iso-8859-1\n# Third\nx = \"\xe9\"\n", True),
		("ruby", "宣言と同じ行に残せる前の論理行の脱落", joined, b"# coding: iso-8859-1\n# Third\nx = \"\xe9\"\n", False),
		("ruby", "宣言と同じ行に残した前の論理行の改変", joined, b"# Last. coding: iso-8859-1\n# Third\nx = \"\xe9\"\n", False),
		("ruby", "宣言と同じコメントの後の論理行の脱落", joined, b"# coding: iso-8859-1\nx = \"\xe9\"\n", False),
		("ruby", "宣言の脱落", joined, b"# First\n# Third\nx = \"\xe9\"\n", False)
	):
		if lang not in keys:
			continue
		trees: list[list[Node]] = [
			parse_dump(dump_ast(text, LANGS[lang][1]), text) for text in
			(placeable_source(source, candidate, lang), decode_source(candidate, lang))
		]
		if (not classify(lang, *trees)) != should_preserve:
			found.append(f"{lang} {label}: 意味保存の判定が条文と違う")
	# 自己検査の食違の返戻
	return found

def macro_cache_check() -> list[str]:
	"""無関係な定義・取消・条件枝を挟む転送列の観測と線形の作業量を照合する
	固定数の生成入力の解析費用 P に対して O(P)
	戻値：
		条文から定めた観測と作業量の不一致
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		ValueError: パーサーの出力が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# マクロのキャッシュと作業量の照合
	found: list[str] = []
	# 実引数のコメントと隣の空白は，文字列化で１つの空白に為る（整形仕様 5.6）
	expanded: tuple[str, list[str]]|None = expanded_macro_text("c", "#define S(x) #x\nconst char *s = S(a/**/ b);\n", {})
	if expanded is None or "\"a b\"" not in expanded[0]:
		found.append("文字列化する実引数の空白が条文と違う")
	previous: int = 0
	for count in 16, 32, 64, 128:
		parts: list[str] = ["#define M0(x) #x\n"]
		parts.extend(f"#define M{idx}(x) M{idx - 1}(x)\n" for idx in range(1, count))
		parts.extend(
			f"#define UNUSED{idx} 1\n#undef UNUSED{idx}\n#if A\n#define OTHER{idx} 2\n"
			f"#else\n#define OTHER{idx} 3\n#endif\nconst char*s{idx}=M{count - 1}(a + b);\n" for idx in range(count)
		)
		text: str = "".join(parts)
		roots: list[Node] = parse_dump(dump_ast(text, "cpp"), text)
		work: list[int] = []
		observed: tuple[str, ...] = source_observation_signature(roots, "cpp", work)
		if has_error(roots) or observed != ("a + b",) * count or work != [count, count, 0]:
			found.append(f"無関係なマクロ変更で観測又は作業量が変わる：{count}, {work}")
		if previous and sum(work) > 3 * previous: # 入力倍増時の線形の作業量の余裕を含む上界
			found.append(f"マクロの作業量が倍増時に３倍を超える：{count}")
		previous = sum(work)
	# 循環で仮引数の束縛が入れ替わる場合も，増えた観測だけを合流する
	macros: MacroState = {"A": frozenset({(("x", "y"), "#x B(y,x)")}), "B": frozenset({(("x", "y"), "A(x,y)")})}
	cache: MacroCache = MacroCache(True) # 前後の検査と同じ C++ の読み
	if cache.lookup(macros, "A", 2) != {(0,), (1,)} or cache.lookup(macros, "B", 2) != {(0,), (1,)}:
		found.append("循環する転送の異なる束縛の観測を失った")
	cache.invalidate("A")
	macros["A"] = frozenset({None})
	if cache.lookup(macros, "B", 2):
		found.append("循環する転送の取消を反映しなかった")
	# 不成立の名前も依存先に含み，転送先の定義・取消・再定義と条件枝の合流を反映する
	text = (
		"#define FORWARD(x) TARGET(x)\nconst char*a=FORWARD(one);\n#define TARGET(x) #x\n"
		"const char*b=FORWARD(two);\n#undef TARGET\nconst char*c=FORWARD(three);\n"
		"#if A\n#define TARGET(x) #x\n#else\n#define TARGET(x) x\n#endif\nconst char*d=FORWARD(four);\n"
	)
	if has_error(roots := parse_dump(dump_ast(text, "cpp"), text)) or source_observation_signature(roots, "cpp") != ("two", "four"):
		found.append("転送先の定義・取消又は条件枝の合流を失った")
	# 観測しない呼出も内側へ進み，実引数の本文を祖先毎に読まない
	for lang in "c", "cpp", "h":
		for definition in "int f(int x);\n", "#define f(x) (x)\n":
			for count in 64, 128, 256, 512:
				text = definition + "int g(){return " + "f(" * count + "0" + ")" * count + ";}\n"
				roots = parse_dump(dump_ast(text, "cpp" if lang == "h" else lang), text)
				argument_work: list[int] = []
				observed = source_observation_signature(roots, lang, argument_work=argument_work)
				if observed or argument_work[0] > len(text) or argument_work[1] > len(text) or argument_work[2]:
					found.append(f"観測しないネストした再走査又は本文の複写：{lang}, {count}, {argument_work}")
	# 外側が非マクロでも内側の文字列化と，テンプレート内の前処理カンマを保持する
	for text, expected in (
		("#define S(x) #x\nint x=f(S(a+b));\n", ("a+b",)),
		("\n  #define S(x) #x\nconst char*s=S(a+b);\n", ("a+b",)),
		("%:define S(x) %:x\nconst char*s=S(%:);\n", ("%:",)),
		("%\\\n:define S(x) %:x\nconst char*s=S(a\\\n+b);\n", ("a+b",)),
		("#define S(...) #__VA_ARGS__\nconst char*s=S(f<A,B>(),g(1,2));\n", ("f<A,B>(),g(1,2)",)),
		("#define S(x) #x\nconst char*s=S(S(a+b));\n", ("S(a+b)", "a+b"))
	):
		roots = parse_dump(dump_ast(text, "cpp"), text)
		if source_observation_signature(roots, "cpp") != expected:
			found.append("ネスト又は前処理の実引数境界の観測を失った")
	# 観測と作業量の不一致の返戻
	return found

def documentation_self_check(keys: list[str]) -> list[str]:
	"""仕様から書いた候補で，説明・対象・参照・コードの破壊と許可された同期を照合する
	正誤対数 F・最大の解析比較費用 P に対して O(FP)
	引数：
		keys: 対象の言語の一覧
	戻値：
		仕様と食い違った正誤対
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗する場合
		ValueError: パーサーの位置表が不正な場合
		json.JSONDecodeError: パーサーの JSON が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に終了しない場合
	"""
	# ドキュメントの保持条件の照合
	found: list[str] = []
	pairs: list[tuple[str, str, str, str, bool]] = [
		("c", "行継続後の説明と後続の宣言の保持", "/// Note " + "\\" * 2 + "\n\nint alpha;\n", "/**\n * Note \\\n */\nint alpha;\n", True),
		("c", "行継続後の宣言のコメントへの取込", "/// Note " + "\\" * 2 + "\n\nint alpha;\n", "/**\n * Note \\\n * int alpha;\n */\n", False),
		(
			"c",
			"罫線の行を含む囲みの継続記号の除去",
			"/**\n  *******\n  * @file a.c\n  * @brief Alpha.\n  *******\n  */\n#include \"a.h\"\n",
			"/**\n * ******\n * @file a.c\n * @brief Alpha\n * ******\n */\n#include \"a.h\"\n",
			True
		),
		(
			"c",
			"罫線の行を含む囲みの継続記号の本文への残留",
			"/**\n  *******\n  * @file a.c\n  * @brief Alpha.\n  *******\n  */\n#include \"a.h\"\n",
			"/**\n * *******\n * * @file a.c\n * * @brief Alpha\n * *******\n */\n#include \"a.h\"\n",
			False
		),
		(
			"c",
			"定義の前のグループの印のドキュメントの保持と閉じの通常コメント",
			"/** @defgroup G Alpha\n * @{\n */\n\n/**\n * @brief Beta\n * Gamma\n */\nvoid f(void) {}\n\n/**\n * @}\n */\n",
			"/**\n * @defgroup G Alpha\n * @{\n */\n/**\n * @brief Beta\n * Gamma\n */\nvoid f(void) {}\n// @}\n",
			True
		),
		(
			"c",
			"上のグループの印の前への説明の移動",
			"/** @defgroup G Alpha\n * @{\n */\n\n/**\n * @brief Beta\n * Gamma\n */\nvoid f(void) {}\n\n/**\n * @}\n */\n",
			"/**\n * @brief Beta\n * Gamma\n * @defgroup G Alpha\n * @{\n */\nvoid f(void) {}\n// @}\n",
			False
		),
		(
			"c",
			"上のグループの印の後の説明の欠落",
			"/** @defgroup G Alpha\n * @{\n */\n\n/**\n * @brief Beta\n * Gamma\n */\nvoid f(void) {}\n",
			"/**\n * @defgroup G Alpha\n * @{\n */\nvoid f(void) {}\n",
			False
		),
		(
			"c",
			"上のグループの印の後の説明の順の入替",
			"/** @defgroup G Alpha\n * @{\n */\n\n/**\n * @brief Beta\n * Gamma\n */\nvoid f(void) {}\n",
			"/**\n * @defgroup G Alpha\n * @{\n */\n/**\n * @brief Gamma\n * Beta\n */\nvoid f(void) {}\n",
			False
		),
		(
			"c",
			"上のグループの印の順の入替",
			"/** @defgroup G Alpha\n * @{\n */\n\n/**\n * @brief Beta\n */\nvoid f(void) {}\n",
			"/**\n * @{\n * @defgroup G Alpha\n * @brief Beta\n */\nvoid f(void) {}\n",
			False
		),
		(
			"rust",
			"マクロ呼出のラッパーと行末の説明の配置",
			"m!(\n// Note\nalpha);\nm!{alpha; // Tail\n}\n",
			"// Note\nm!(alpha);\nm!{alpha; } // Tail\n",
			True
		),
		("rust", "外側の記法の変換", "/// Summary\nfn f() {}", "/**\n * Summary\n */\nfn f() {}", True),
		("rust", "内側の記法の変換", "//! Summary\nstruct S;", "/*!\n * Summary\n */\nstruct S;", True),
		("rust", "説明の欠落", "/// Summary\nfn f() {}", "fn f() {}", False),
		("rust", "説明の複製", "/// Summary\nfn f() {}", "/** Summary\n * Summary\n */\nfn f() {}", False),
		("rust", "内側から外側への変更", "mod m {\n//! Summary\nfn f() {}\n}", "/** Summary */\nmod m {\nfn f() {}\n}", False),
		("rust", "空の本体の内側の行の配置", "mod m {\n//! Summary\n}\n", "// Summary\nmod m {}\n", True),
		("rust", "空の本体の内側の囲みの配置", "mod m {\n/*! Summary */\n}\n", "// Summary\nmod m {}\n", True),
		("rust", "空の本体の内側の説明の欠落", "mod m {\n//! Summary\n}\n", "mod m {}\n", False),
		("rust", "空の本体の内側の説明の同じ定義の外側の説明への移動", "mod m {\n//! Summary\n}\n", "/** Summary */\nmod m {}\n", True),
		("rust", "空の本体の内側の説明の別の定義への直付", "mod m {\n//! Summary\n}\nfn f() {}\n", "mod m {}\n/** Summary */\nfn f() {}\n", False),
		(
			"rust",
			"根の内側の記法の変換",
			"//! Summary\n#![deny(missing_docs)]\nstruct S;",
			"/*! Summary */\n#![deny(missing_docs)]\nstruct S;",
			True
		),
		("rust", "見出の中の説明の統合", "struct S\n/** Summary */\n{ value:i32 }", "/** Summary */\nstruct S { value:i32 }", True),
		("rust", "見出の中の説明の欠落", "struct S\n/** Summary */\n{ value:i32 }", "struct S { value:i32 }", False),
		("rust", "列挙子の通常コメントへの配置", "enum E {\n/// Red\nRed, Blue\n}", "// Red\nenum E { Red, Blue }", True),
		("rust", "列挙子の説明の欠落", "enum E {\n/// Red\nRed, Blue\n}", "enum E { Red, Blue }", False),
		(
			"rust",
			"不足項目の骨格",
			"/// Summary\nfn f(x:i32)->i32{x}",
			"/** Summary\n * # Arguments\n * * `x`\n * # Returns\n */\nfn f(x:i32)->i32{x}",
			True
		),
		(
			"cpp",
			"説明の改変",
			"/** Summary\n * @param x Value\n * @return Result\n */\nint f(int x){return x;}",
			"/** Changed\n * @param x Value\n * @return Result\n */\nint f(int x){return x;}",
			False
		),
		(
			"cpp",
			"説明の複製",
			"/** Summary\n * @param x Value\n * @return Result\n */\nint f(int x){return x;}",
			"/** Summary\n * @param x Value\n * @return Result\n */\n/** Summary\n * @param x Value\n * @return Result\n */\n"
			"int f(int x){return x;}",
			False
		),
		(
			"csharp",
			"説明の改変",
			"class A {\n/// <summary>Summary</summary>\n/// <param name=\"x\">Value</param>\n/// <returns>Result</returns>\n"
			"int f(int x){return x;}\n}",
			"class A {\n/// <summary>Changed</summary>\n/// <param name=\"x\">Value</param>\n/// <returns>Result</returns>\n"
			"int f(int x){return x;}\n}",
			False
		),
		("go", "説明の削除", "package p\n// Summary\nfunc f(x int) int {return x}", "package p\nfunc f(x int) int {return x}", False),
		(
			"swift",
			"説明の改変",
			"/** Summary\n * - Parameter x: Value\n * - Returns: Result\n */\nfunc f(x: Int) -> Int {return x}",
			"/** Changed\n * - Parameter x: Value\n * - Returns: Result\n */\nfunc f(x: Int) -> Int {return x}",
			False
		),
		(
			"php",
			"説明の改変",
			"<?php\n/** Summary\n * @param int $x Value\n * @return int Result\n */\nfunction f($x){return $x;}",
			"<?php\n/** Changed\n * @param int $x Value\n * @return int Result\n */\nfunction f($x){return $x;}",
			False
		),
		(
			"ruby",
			"説明の改変",
			"# Summary\n# @param x Value\n# @return Result\ndef f(x); return x; end",
			"# Changed\n# @param x Value\n# @return Result\ndef f(x); return x; end",
			False
		),
		(
			"cpp",
			"上のドキュメントへの仮引数の移動",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n//go:build linux\n/** Second\n"
			" * @param c C value\n */\nint f(int a,int b,int c){return a+b+c;}",
			"/** First\n * @param a A value\n * @param b B value\n * @param c C value\n * @return Result\n */\n"
			"//go:build linux\n/** Second\n */\nint f(int a,int b,int c){return a+b+c;}",
			False
		),
		(
			"cpp",
			"最後の記録だけに不足項目を追加",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n//go:build linux\n/** Second\n"
			" * @param c C value\n */\nint f(int a,int b,int c){return a+b+c;}",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n//go:build linux\n/** Second\n"
			" * @param a\n * @param b\n * @param c C value\n * @return\n */\nint f(int a,int b,int c){return a+b+c;}",
			True
		),
		(
			"cpp",
			"登録形を跨ぐ候補の項目順の破壊",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n//go:build linux\n/** Second\n"
			" * @param c C value\n */\nint f(int a,int b,int c){return a+b+c;}",
			"/** First\n * @param b B value\n * @param a A value\n * @return Result\n */\n//go:build linux\n/** Second\n"
			" * @param c C value\n */\nint f(int a,int b,int c){return a+b+c;}",
			False
		),
		(
			"cpp",
			"登録形を跨ぐ保持記録の削除",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n//go:build linux\n/** Second\n"
			" * @param c C value\n */\nint f(int a,int b,int c){return a+b+c;}",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n/** Second\n * @param c C value\n */\n"
			"int f(int a,int b,int c){return a+b+c;}",
			False
		),
		(
			"cpp",
			"登録形を跨ぐ保持記録の追加",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n//go:build linux\n/** Second\n"
			" * @param c C value\n */\nint f(int a,int b,int c){return a+b+c;}",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n//go:build linux\n//go:build linux\n"
			"/** Second\n * @param c C value\n */\nint f(int a,int b,int c){return a+b+c;}",
			False
		),
		(
			"cpp",
			"登録形を跨ぐ説明の欠落",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n//go:build linux\n/** Second\n"
			" * @param c C value\n */\nint f(int a,int b,int c){return a+b+c;}",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n//go:build linux\n/** Second\n"
			" * @param c \n */\nint f(int a,int b,int c){return a+b+c;}",
			False
		),
		(
			"cpp",
			"統合した本文の変更",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n/** ========== Y ========== */\n"
			"/** Second\n * @param c C value\n */\nint f(int a,int b,int c){return a+b+c;}",
			"/** First\n * ========== Z ==========\n * Second\n * @param a A value\n * @param b B value\n * @param c C value\n"
			" * @return Result\n */\nint f(int a,int b,int c){return a+b+c;}",
			False
		),
		(
			"cpp",
			"統合した本文の欠落",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n/** ========== Y ========== */\n"
			"/** Second\n * @param c C value\n */\nint f(int a,int b,int c){return a+b+c;}",
			"/** First\n * Second\n * @param a A value\n * @param b B value\n * @param c C value\n * @return Result\n */\n"
			"int f(int a,int b,int c){return a+b+c;}",
			False
		),
		(
			"cpp",
			"統合した本文の重複",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n/** ========== Y ========== */\n"
			"/** Second\n * @param c C value\n */\nint f(int a,int b,int c){return a+b+c;}",
			"/** First\n * ========== Y Y ==========\n * Second\n * @param a A value\n * @param b B value\n * @param c C value\n"
			" * @return Result\n */\nint f(int a,int b,int c){return a+b+c;}",
			False
		),
		(
			"cpp",
			"説明順の変更",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n/** ========== Y ========== */\n"
			"/** Second\n * @param c C value\n */\nint f(int a,int b,int c){return a+b+c;}",
			"/** Second\n * ========== Y ==========\n * First\n * @param a A value\n * @param b B value\n * @param c C value\n"
			" * @return Result\n */\nint f(int a,int b,int c){return a+b+c;}",
			False
		),
		(
			"cpp",
			"仮引数の対応の変更",
			"/** First\n * @param a A value\n * @param b B value\n * @return Result\n */\n/** ========== Y ========== */\n"
			"/** Second\n * @param c C value\n */\nint f(int a,int b,int c){return a+b+c;}",
			"/** First\n * ========== Y ==========\n * Second\n * @param b A value\n * @param a B value\n * @param c C value\n"
			" * @return Result\n */\nint f(int a,int b,int c){return a+b+c;}",
			False
		),
		("go", "インポートの説明の改変", "package p\n// S\nimport \"fmt\"\n", "package p\n// Changed\nimport \"fmt\"\n", False),
		("cpp", "値メンバーの説明の削除", "struct X {int a,b;};\nX x={/** S */.a=1,.b=2};", "struct X {int a,b;};\nX x={.a=1,.b=2};", False),
		(
			"cpp",
			"値メンバーの説明の移動",
			"struct X {int a,b;};\nX x={/** S */.a=1,.b=2};",
			"struct X {int a,b;};\nX x={.a=1,/** S */.b=2};",
			False
		),
		(
			"java",
			"所有型とメンバーの説明の欠落",
			"/** Owner */\nclass C {\n/** Value */\nint value;\n}",
			"/** Owner */\nclass C { int value; }",
			False
		),
		(
			"java",
			"所有型とメンバーの説明の複製",
			"/** Owner */\nclass C {\n/** Value */\nint value;\n}",
			"/** Owner */\n// Value\n// Value\nclass C { int value; }",
			False
		),
		(
			"java",
			"所有型とメンバーの説明の順序",
			"/** Owner */\nclass C {\n/** Value */\nint value;\n}",
			"// Value\n/** Owner */\nclass C { int value; }",
			False
		),
		("cpp", "既存の概要と本体コメントの順序", "/** Summary */\nvoid f(){\n// First\n}", "/** First\nSummary */\nvoid f(){}", False),
		(
			"cpp",
			"タグの対象",
			"/** Summary\n * @param x Value\n * @return Result\n * @see g\n * @code\n * x + 1\n * @endcode\n */\n"
			"int f(int x){return x;}\nint h(int x){return x;}",
			"/** Summary\n * @param y Value\n * @return Result\n * @see g\n * @code\n * x + 1\n * @endcode\n */\n"
			"int f(int x){return x;}\nint h(int x){return x;}",
			False
		),
		(
			"cpp",
			"参照",
			"/** Summary\n * @param x Value\n * @return Result\n * @see g\n * @code\n * x + 1\n * @endcode\n */\n"
			"int f(int x){return x;}\nint h(int x){return x;}",
			"/** Summary\n * @param x Value\n * @return Result\n * @see h\n * @code\n * x + 1\n * @endcode\n */\n"
			"int f(int x){return x;}\nint h(int x){return x;}",
			False
		),
		(
			"cpp",
			"コード例",
			"/** Summary\n * @param x Value\n * @return Result\n * @see g\n * @code\n * x + 1\n * @endcode\n */\n"
			"int f(int x){return x;}\nint h(int x){return x;}",
			"/** Summary\n * @param x Value\n * @return Result\n * @see g\n * @code\n * x + 2\n * @endcode\n */\n"
			"int f(int x){return x;}\nint h(int x){return x;}",
			False
		),
		(
			"cpp",
			"別の定義",
			"/** Summary\n * @param x Value\n * @return Result\n * @see g\n * @code\n * x + 1\n * @endcode\n */\n"
			"int f(int x){return x;}\nint h(int x){return x;}",
			"int f(int x){return x;}\n/** Summary\n * @param x Value\n * @return Result\n * @see g\n * @code\n * x + 1\n"
			" * @endcode\n */\nint h(int x){return x;}",
			False
		),
		(
			"cpp",
			"同名の別の所有型",
			"/** Summary\n * @param x Value\n * @return Result\n * @see g\n * @code\n * x + 1\n * @endcode\n */\n"
			"int f(int x){return x;}\nint h(int x){return x;}",
			"class A {/** Summary\n * @param x Value\n * @return Result\n * @see g\n * @code\n * x + 1\n * @endcode\n */\n"
			"int f(int x){return x;}\nint h(int x){return x;}}; class B {int f(int x){return x;}};",
			False
		)
	]
	# 型や内部の宣言の参照名は外側の束縛へ加えず，実在する束縛の順だけを同期する
	for lang, label, signature, original, ordered in (
		(
			"c",
			"配列長の参照",
			"void alpha(int array[count], int value) {}",
			"@param count Bound\n@param value Value\n@param array Array",
			"@param array Array\n@param value Value\n@param count Bound"
		),
		(
			"c",
			"関数型の内部の仮引数",
			"void alpha(int callback(int inner), int value) {}",
			"@param inner Inner\n@param value Value\n@param callback Callback",
			"@param callback Callback\n@param value Value\n@param inner Inner"
		),
		(
			"cpp",
			"無名の配列型の仮引数",
			"template<int[count], int value> void alpha() {}",
			"@tparam count Bound\n@tparam value Value",
			"@tparam value Value\n@tparam count Bound"
		),
		(
			"cpp",
			"メンバーポインターの束縛",
			"void alpha(int (Box::*method)(int inner), int Box::*member) {}",
			"@param member Member\n@param method Method",
			"@param method Method\n@param member Member"
		),
		(
			"cpp",
			"テンプレートの内部の仮引数",
			"template<template<class Inner> class C, class U> void alpha() {}",
			"@tparam Inner Inner\n@tparam U Type\n@tparam C Template",
			"@tparam C Template\n@tparam U Type\n@tparam Inner Inner"
		),
		(
			"cpp",
			"テンプレートの既定の型",
			"template<class T=Box, class U> void alpha() {}",
			"@tparam Box Default\n@tparam U Type\n@tparam T Value",
			"@tparam T Value\n@tparam U Type\n@tparam Box Default"
		),
		(
			"cpp",
			"既定値の参照",
			"void alpha(int value=count, int next=0) {}",
			"@param count Default\n@param next Next\n@param value Value",
			"@param value Value\n@param next Next\n@param count Default"
		),
		(
			"cpp",
			"属性名の参照",
			"void alpha(int value [[maybe_unused]], int next) {}",
			"@param maybe_unused Attribute\n@param next Next\n@param value Value",
			"@param value Value\n@param next Next\n@param maybe_unused Attribute"
		),
		(
			"cpp",
			"仮引数パックの束縛",
			"template<class... T> void alpha(int value, T &&...args) {}",
			"@tparam T Type\n@param args Values\n@param value Value",
			"@tparam T Type\n@param value Value\n@param args Values"
		)
	):
		source: str = "/** Summary\n" + original + "\n*/\n" + signature
		candidate: str = "/** Summary\n" + ordered + "\n*/\n" + signature
		pairs.extend(
			(
				(lang, label + "の同期", source, candidate, True),
				(lang, label + "の順序違反", candidate, source, False),
				(lang, label + "の説明欠落", source, candidate.replace(ordered.splitlines()[-1], ""), False),
				(lang, label + "の説明複製", source, candidate.replace(ordered, ordered + "\n" + ordered.splitlines()[-1]), False),
				(lang, label + "の説明改変", source, candidate.replace(ordered, ordered.rsplit(" ", 1)[0] + " Changed"), False)
			)
		)
	# 文区切で行の先頭に来た項目の記法は正規化の後に項目と読み（整形仕様 8.3，8.4），所属・本文・出現数を保ち，エスケープを加えない
	for lang, signature, tag, escaped in (
		("c", "void alpha(int x) {}", "@param x Extra", "\\@param x Extra"),
		("cpp", "void alpha(int x) {}", "@param x Extra", "\\@param x Extra"),
		("java", "void alpha(int x) {}", "@param x Extra", "&#64;param x Extra"),
		("rust", "fn alpha(x: i32) {}", "# Arguments", "\\# Arguments"),
		("kotlin", "fun alpha(x: Int) {}", "@param x Extra", "\\@param x Extra"),
		("swift", "func alpha(x: Int) {}", "- Parameter x: Extra", "\\- Parameter x: Extra"),
		("php", "function alpha($x) {}", "@param $x Extra", "\\@param $x Extra"),
		("javascript", "function alpha(x) {}", "@param x Extra", "\\@param x Extra"),
		("typescript", "function alpha(x: number) {}", "@param x Extra", "\\@param x Extra"),
		("ruby", "def alpha(x); end", "@param x Extra", "\\@param x Extra")
	):
		prefix: str = "<?php\n" if lang == "php" else ""
		original: str = "First. " + tag
		converted: str = "First\n" + tag
		if lang == "ruby":
			source = "# " + original + "\n" + signature
			candidate = "# " + converted.replace("\n", "\n# ") + "\n" + signature
		else:
			source = prefix + "/** " + original + " */\n" + signature
			candidate = prefix + "/**\n * " + converted.replace("\n", "\n * ") + "\n */\n" + signature
		if lang == "java":
			source = "class Box {\n" + source + "\n}"
			candidate = "class Box {\n" + candidate + "\n}"
		separator: str = "\n# " if lang == "ruby" else "\n * "
		pairs.extend(
			(
				(lang, "文区切で行頭に来た項目", source, candidate, True),
				(lang, "項目へのエスケープの付加", source, candidate.replace(tag, escaped), False),
				(lang, "行頭に来た項目の改変", source, candidate.replace(tag, tag + " Changed"), False)
			)
		)
		# 内容を持つ項目の欠落・複製（Markdown の見出は内容を持たない為に其の後の項目で試す）
		if lang != "rust":
			pairs.extend(
				(
					(lang, "行頭に来た項目の欠落", source, candidate.replace(tag, ""), False),
					(lang, "行頭に来た項目の複製", source, candidate.replace(tag, tag + separator + tag), False)
				)
			)
	pairs.extend(
		[
			(
				"cpp",
				"型仮引数名の後の点列の除去",
				"/** @tparam Args... First\n * @tparam T Second */\ntemplate<class... Args, class T> void alpha(T value) {}",
				"/** @tparam Args First\n * @tparam T Second */\ntemplate<class... Args, class T> void alpha(T value) {}",
				True
			),
			(
				"cpp",
				"型仮引数の説明の取違え",
				"/** @tparam Args... First\n * @tparam T Second */\ntemplate<class... Args, class T> void alpha(T value) {}",
				"/** @tparam Args Second\n * @tparam T First */\ntemplate<class... Args, class T> void alpha(T value) {}",
				False
			),
			(
				"swift",
				"重複名の仮引数の説明の対応",
				"/** Repeat\n * - Parameter beta: Second\n * - Parameter _: First\n * - Parameter _: Third\n */\n"
				"func alpha(_: Int, beta: Int, gamma _: Int) -> Void {}",
				"/** Repeat\n * - Parameter _: First\n * - Parameter beta: Second\n * - Parameter _: Third\n */\n"
				"func alpha(_: Int, beta: Int, gamma _: Int) -> Void {}",
				True
			),
			(
				"swift",
				"重複名の仮引数の説明の取違え",
				"/** Repeat\n * - Parameter beta: Second\n * - Parameter _: First\n * - Parameter _: Third\n */\n"
				"func alpha(_: Int, beta: Int, gamma _: Int) -> Void {}",
				"/** Repeat\n * - Parameter _: Third\n * - Parameter beta: Second\n * - Parameter _: First\n */\n"
				"func alpha(_: Int, beta: Int, gamma _: Int) -> Void {}",
				False
			)
		]
	)
	for lang, label, source, candidate, should_preserve in pairs:
		if lang not in keys:
			continue
		before: list[Node] = parse_dump(dump_ast(source, LANGS[lang][1]), source)
		after: list[Node] = parse_dump(dump_ast(candidate, LANGS[lang][1]), candidate)
		if has_error(before) or has_error(after) or is_documentation_preserved(lang, before, after) != should_preserve:
			found.append(lang + " " + label)
	# 語の区切・読点・文字参照（整形仕様 8.3.2）・型・既定値・XML 参照・コードは削除又は改変を許さない
	for lang, source, candidate, should_preserve in (
		("java", "Value &#64;param", "Value @param", False),
		("java", "{@link Box} &#64;param", "{@link Box} @param", False),
		("java", "First. \\alpha", "First\n&#92;alpha", False),
		("java", "First. \\\\alpha", "First\n&#92;&#92;alpha", False),
		("cpp", "Value is", "Valueis", False),
		("cpp", "a,b", "ab", False),
		("cpp", "a,b", "a, b", True),
		("cpp", "説明（値）", "説明 (値)", True),
		("cpp", "@code\nx + 1.\n\nx + 2\n@endcode", "@code\nx + 1\n\nx + 2\n@endcode", False),
		("cpp", "@code\nx + 1\n\nx + 2\n@endcode", "@code\nx + 1\nx + 2\n@endcode", True),
		("cpp", "```\nx + 1\n```", "```\nx+1\n```", False),
		("javascript", "@param [xs=[1,2]] Values", "@param [xs=[1,3]] Values", False),
		("php", "@param int $x Value", "@param string $x Value", False),
		("csharp", "<summary><see cref=\"A\" /></summary>", "<summary><see cref=\"B\" /></summary>", False),
		("csharp", "<summary><code>x + 1.</code></summary>", "<summary><code>x + 1</code></summary>", False),
		(
			"csharp",
			"<summary>S</summary><param name=\"x\" data=\"/>\">Value</param>",
			"<summary>S</summary><param name=\"x\" data=\"/>\"></param>",
			False
		),
		(
			"csharp",
			"<summary>S</summary><param name=\"&#x78;\">Value</param>",
			"<summary>S</summary><param name=\"x\">Value</param>",
			True
		),
		(
			"csharp",
			"<summary>S</summary><param name=\"x\" data=\"/>\">Value</param>",
			"<summary>S</summary><param name='x' data='/> '>Value</param>",
			False
		)
	):
		if (doc_items(lang, source) == doc_items(lang, candidate)) != should_preserve:
			found.append(lang + " 読取の正誤対：" + candidate)
	# 概要だけでなく，全ての項目の説明を同じ規則で読む（文区切で行の先頭に来た項目の記法は項目と読む）
	for lang, marker, escaped, parameter in (
		("c", "@return Extra", "\\@return Extra", "@param x "),
		("cpp", "\\return Extra", "\\\\return Extra", "@param x "),
		("java", "@return Extra", "&#64;return Extra", "@param x "),
		("rust", "# Returns\nValue", "\\# Returns\nValue", "# Arguments\n* `x` "),
		("kotlin", "@return Extra", "\\@return Extra", "@param x "),
		("swift", "- Returns: Extra", "\\- Returns: Extra", "- Parameter x: "),
		("php", "@return int Extra", "\\@return int Extra", "@param $x "),
		("javascript", "@return Extra", "\\@return Extra", "@param x "),
		("typescript", "@return Extra", "\\@return Extra", "@param x "),
		("tsx", "@return Extra", "\\@return Extra", "@param x "),
		("ruby", "@return Extra", "\\@return Extra", "@param x ")
	):
		if lang not in keys:
			continue
		for header in "", parameter:
			source = header + "First. " + marker
			candidate = header + "First\n" + marker
			for label, other, should_preserve in (
				("行頭に来た項目", candidate, True),
				("エスケープの付加", candidate.replace(marker, escaped), False),
				("説明の欠落", header + "First", False),
				("項目の複製", candidate + "\n" + marker, False),
				("項目の改変", candidate + " Changed", False)
			):
				if (doc_items(lang, source) == doc_items(lang, other)) != should_preserve:
					found.append(lang + " 行頭に来た項目の読取：" + label + "：" + header)
	# コード・参照・値の内部のエスケープを説明へ読み替えない
	for lang, source, candidate in (
		("cpp", "`\\@param x`", "`@param x`"),
		("cpp", "`alpha\n\\@param x\nbeta`", "`alpha\n@param x\nbeta`"),
		("cpp", "@code\n\\@param x\n@endcode", "@code\n@param x\n@endcode"),
		("java", "{@code\n&#64;param x\n}", "{@code\n@param x\n}"),
		("java", "<pre>\n&#64;param x\n</pre>", "<pre>\n@param x\n</pre>"),
		("java", "{@link Box#alpha &#64;param}", "{@link Box#alpha @param}"),
		("rust", "```\n\\# Returns\n```", "```\n# Returns\n```"),
		("kotlin", "```\n\\@return Extra\n```", "```\n@return Extra\n```"),
		("php", "@param {\\\\Box} $x Value", "@param {\\Box} $x Value"),
		("javascript", "@param {\\\\Box} x Value", "@param {\\Box} x Value"),
		("ruby", "```\n\\@return Extra\n```", "```\n@return Extra\n```")
	):
		if lang in keys and doc_items(lang, source) == doc_items(lang, candidate):
			found.append(lang + " コード・参照・値のエスケープの破壊：" + source)
	# 全宣言・全祖先の反復を，時間に依存しない実際の作業数で検出する
	if "cpp" in keys:
		for work_size in 16, 32, 64, 128:
			work_source: str = "".join(f"/** S{num} */\nint f{num}(int x){{return x;}}\n" for num in range(work_size))
			work_roots: list[Node] = parse_dump(dump_ast(work_source, "cpp"), work_source)
			work_index: DocIndex = DocIndex("cpp", work_roots)
			if (
				len(doc_records("cpp", work_roots, True, set(), work_index)) != work_size or work_index.work["range_queries"] != work_size or
				work_index.work["definition_queries"] != work_size or work_index.work["owner_links"] != work_size
			):
				found.append("平坦なドキュメント列の作業数又は保持数：" + str(work_size))
			for target in work_index.targets:
				if doc_c_parameter_bindings(work_index, target) != {("param", "x"): 0}:
					found.append("仮引数の束縛の独立した読取：" + str(work_size))
			parameter_work: int = work_index.work["parameter_nodes"]
			for target in work_index.targets:
				doc_c_parameter_bindings(work_index, target)
			if (
				parameter_work > 4 * work_index.work["nodes"] or work_index.work["parameter_nodes"] != parameter_work or
				work_index.work["parameter_queries"] != 2 * work_size
			):
				found.append("仮引数の束縛の線形な走査又は再利用：" + str(work_size))
	if "javascript" in keys:
		for depth in 16, 32, 64, 128:
			deep_source: str = "".join(f"function f{num}(){{" for num in range(depth)) + "}" * depth
			if (
				len((deep_index := DocIndex("javascript", parse_dump(dump_ast(deep_source, "js"), deep_source))).owners) !=
				deep_index.work["nodes"]
			):
				found.append("コメント無しの木の所有者・配置枠の作業：" + str(depth))
			linked_source: str = "/** S */\n" + deep_source
			linked_roots: list[Node] = parse_dump(dump_ast(linked_source, "js"), linked_source)
			if (
				len(doc_records("javascript", linked_roots, index=(linked_index := DocIndex("javascript", linked_roots)))) != 1 or
				linked_index.work["owner_links"] != depth
			):
				found.append("直接の親だけを共有する所有者：" + str(depth))
			quoted_source: str = "const x=\"" + "/*a" * depth + "\";"
			quoted_roots: list[Node] = parse_dump(dump_ast(quoted_source, "js"), quoted_source)
			quoted_index: DocIndex = DocIndex("javascript", quoted_roots)
			if has_error(quoted_roots) or quoted_index.comments or quoted_index.work["block_searches"] != 2:
				found.append("文字列内の閉じの無いコメント記号の反復探索：" + str(depth))
	# 独立した反例と正常例の食違の返戻
	return found

def json_self_check() -> list[str]:
	"""コメントと末尾区切の選択表現を，値・重複キー・配列要素の変更から区別する
	固定数の小入力の解析比較費用 P に対して O(P)
	戻値：
		独立した期待との食違
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーの実行が失敗する場合
		ValueError: パーサーの出力が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# JSON の選択表現と値の照合
	pairs: list[tuple[str, str, str, bool]] = [
		("json", "{\"a\":1,/* c */}", "{\"a\":1}", False),
		("json", "[1,2,]", "[1,2]", True),
		("json", "{\"a\":1,\"a\":2}", "{\"a\":2}", False),
		("json", "{\"a\":1,\"b\":2}", "{\"b\":2,\"a\":1}", False),
		("json", "[1,2]", "[1,3]", False),
		("json", "[1,,2]", "[1,2]", False),
		("json", "[\"/*c*/\"]", "[\"\"]", False),
		("json", "[\"a\",]", "[\"a\",2]", False)
	]
	# 末尾カンマは JSON の合法な選択表現とし，入力に無いコメントの追加は通常コメントの本文を保たない（整形仕様 3.1，8.6）
	pairs.extend(
		("json", src, output, should_match) for src, output, should_match in (
			("{\"x\":1}", "{\"x\":1,}", True),
			("{\"x\":1}", "{\"x\":1/* c */}", False),
			("{\"x\":1}", "{\"x\":1// c\n}", False),
			("[1]", "[1,]", True),
			("[1]", "[1/* c */]", False),
			("[1]", "[1// c\n]", False),
			("{\"x\":[1]}", "{\"x\":[1,]}", True),
			("{\"x\":[1]}", "{\"x\":[1]/* c */}", False),
			("[{\"x\":1}]", "[{\"x\":1// c\n}]", False),
			("{\"x\":1}", "/* c */{\"x\":1}", False),
			("{\"x\":1}", "{\"x\":1}// c", False),
			("1", "/* c */1", False)
		)
	)
	for lang in "json", "jsonc":
		pairs.extend(
			(lang, src, output, should_match) for src, output, should_match in (
				("{\"x\":1}", "{ \"x\" : 1 }", True),
				("[\"/* c */\",\"// c\",\",}\"]", "[\"/* c */\", \"// c\", \",}\"]", True),
				("[1]", "[1,,]", False),
				("[1]", "[01]", False),
				("[1]", "[NaN]", False),
				("[1]", "[Infinity]", False),
				("[1]", "[-Infinity]", False),
				("{\"x\":1}", "{\"x\":1}\v", False)
			)
		)
	found: list[str] = []
	for lang, src, output, should_match in pairs:
		result: str = classify(lang, parse_dump(dump_ast(src, "json"), src), parse_dump(dump_ast(output, "json"), output))
		if (not result) != should_match:
			found.append(f"{lang} の値・順・区切の照合: {src!r} -> {output!r}")
	# 独立した正例・反例の食違の返戻
	return found

def partial_self_check(keys: list[str]) -> list[str]:
	"""保護領域と外側の構造の独立した正例・反例を照合する
	固定数の入力の解析費用 P に対して O(P)
	引数：
		keys: 検査する言語キーの一覧
	戻値：
		本文・順序・境界・外側の照合が期待と異なる項目
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーの実行が失敗する場合
		ValueError: パーサーの出力が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 物理的な継続と論理行の終端を別々に持つ前処理の正誤対
	directive: str = "#define A \"/*\" /* note\n * body */ " + "\\" * 2 + "\n"
	original_directive: str = directive + "\nint alpha=1;\n"
	formatted_directive: str = directive + "\n\nint alpha = 1;\n"
	# 部分整形の正誤対の照合
	pairs: list[tuple[str, str, str, bool]] = [
		("css", "@custom-variant alpha (&:is(.beta *));", "@custom-variant alpha (&:is(.beta *));", True),
		("css", "@custom-variant alpha (&:is(.beta *));", "@custom-variant alpha (&: is(.beta *));", False),
		("css", "@custom-variant alpha (&::before);", "@custom-variant alpha (&: :before);", False),
		(
			"css",
			".alpha ! beta {color:red;}\n// gamma\n.delta {color:red;}",
			".alpha ! beta {color:red;}\n\n// gamma\n.delta {color:red;}",
			True
		),
		(
			"css",
			".alpha ! beta {color:red;}\n// gamma\n.delta {color:red;}",
			".alpha ! beta {color:red;}\n// gamma\n.delta { color: red; }",
			False
		),
		(
			"css",
			".alpha ! beta {color:red;}\n// gamma\n.delta {color:red;}",
			".alpha ! beta {color:red;}\n.delta { color: red; }",
			False
		),
		(
			"swift",
			"// alpha\n// beta\n#if os(iOS)\nimport Gamma\n#endif\n",
			"// alpha\n// beta\n#if os(iOS)\nimport Gamma\n#endif\n",
			True
		),
		(
			"swift",
			"// alpha\n// beta\n#if os(iOS)\nimport Gamma\n#endif\n",
			"// beta\n\n// alpha\n#if os(iOS)\nimport Gamma\n#endif\n",
			False
		),
		(
			"c",
			"#ifdef __cplusplus\nextern \"C\"{\n#endif\nint MODE alpha(int count);\n#ifdef __cplusplus\n}\n#endif\n",
			"#ifdef __cplusplus\nextern \"C\" {\n#endif\nint MODE alpha(int count);\n#ifdef __cplusplus\n}\n#endif\n",
			True
		),
		(
			"c",
			"#ifdef __cplusplus\nextern \"C\"{\n#endif\nint MODE alpha(int count);\n#ifdef __cplusplus\n}\n#endif\n",
			"#ifdef __cplusplus\nextern \"C++\"{\n#endif\nint MODE alpha(int count);\n#ifdef __cplusplus\n}\n#endif\n",
			False
		),
		(
			"c",
			"#ifdef __cplusplus\nextern \"C\"{\n#endif\nint MODE alpha(int count);\n#ifdef __cplusplus\n}\n#endif\n",
			"#ifdef __cplusplus\nextern \"C\"{\n#endif\nint OTHER alpha(int count);\n#ifdef __cplusplus\n}\n#endif\n",
			False
		),
		# 文法が許す区切をパーサーがエラーと読んだ物は区切として除いて良く，処理系が拒む密着した重ねは保護する（整形仕様 5.4，6.2）
		("kotlin", "fun alpha() {\nbeta() ; ;\ngamma()\n}\n", "fun alpha() {\n\tbeta()\n\tgamma()\n}\n", True),
		("kotlin", "fun alpha() {\nbeta() ;;\ngamma()\n}\n", "fun alpha() {\n\tbeta()\n\tgamma()\n}\n", False),
		("swift", "func alpha() {\nbeta()\nbeta() ; // gamma\n@\n}\n", "func alpha() {\n\tbeta()\n\tbeta(); // gamma\n\t@\n}\n", True),
		("swift", "func alpha() {\nbeta()\nbeta() ; // gamma\n@\n}\n", "func alpha() {\n\tbeta()\n\tbeta()@ // gamma\n}\n", False),
		("python", "x=1\nbad=???\ny=2\n", "x = 1\nbad=???\ny = 2\n", True),
		# 保護領域を含む名前付の指定子の並びを並べ替え，区切との対応を壊した候補（整形仕様 5.4，6.7）
		("typescript", "import { d, c, b $ } from \"m\";\n", "import { d, c, b $ } from \"m\";\n", True),
		("typescript", "import { d, c, b $ } from \"m\";\n", "import {$, b, c d } from \"m\";\n", False),
		# 名前にも用いる語を名前として読む時も，元の綴りの違いを照らす（整形仕様 5.2）
		("javascript", "var yield=1, _ield=2;\nalpha(yield);\n", "var yield = 1, _ield = 2;\nalpha(yield);\n", True),
		("javascript", "var yield=1, _ield=2;\nalpha(yield);\n", "var yield = 1, _ield = 2;\nalpha(_ield);\n", False),
		("javascript", "var yield=1;\n", "var \ue000ield = 1;\n", False),
		("javascript", "var yield=\"\ue000\";\n", "var yield = \"\ue000\";\n", True),
		("javascript", "var yield=\"\ue000\";\n", "var yield = \"\ue0010\";\n", False),
		("javascript", "var yield=\"\ue000\";\n", "var yield = \"\\uE000\";\n", True),
		("javascript", "var yield=\"\ue000\";\n", "var yield = \"\\uE0010\";\n", False),
		("rust", "use a::{c, #[x] b, a};\n", "use a::{ c, #[x] b, a };\n", True),
		("rust", "use a::{c, #[x] b, a};\n", "use a::{ a, b c,#[x]};\n", False),
		("php", "<?php\nuse A\\{D, C, @ B};\n", "<?php\n\nuse A\\{D, C, @ B};\n", True),
		("php", "<?php\nuse A\\{D, C, @ B};\n", "<?php\n\nuse A\\{@, B, C D};\n", False),
		("python", "x=1\nbad=???\ny=2\n", "x = 3\nbad=???\ny = 2\n", False),
		("python", "x=1\nbad=???\ny=2\n", "x=1\nbad=!!!\ny=2\n", False),
		("python", "x=1\na=???\ny=2\nb=!!!\nz=3\n", "x=1\na=!!!\ny=2\nb=???\nz=3\n", False),
		("python", "x=1\nbad=???\ny=2\n", "x=1\ny=2\nbad=???\n", False),
		("python", "x=1\nbad=???\ny=2\n", "x=1\nbad=???\ny=!!!\n", False),
		("python", "x=f'a{b}'\ny = = 1\n", "x = f\"a{b}\"\ny = = 1\n", True),
		("python", "x=f'a{b}'\ny = = 1\n", "x = f\"c{b}\"\ny = = 1\n", False),
		("c", "void f(){g();　// c\n　// d\n}", "void f(){g();　 // c\n　 // d\n}", True),
		("c", "void f(){g();　// c\n　// d\n}", "void f(){g();　 // c\n // d\n}", False),
		("c", "void f(){g();　// c\nh();}", "void f(){g();h();　 // c\n}", False),
		# 閉じた引用を実引数に持つ指示は，解析不能な見出の後でも独立した単位として外側の規則で整える
		("c", "#if F ( x  // e\n  #error \"bad\"\n#endif // f\n", "#if F ( x  // e\n\n#error \"bad\"\n#endif // f\n", True),
		("c", "#if F ( x  // e\n  #error \"bad\"\n#endif // f\n", "#if F ( y  // e\n\n#error \"bad\"\n#endif // f\n", False),
		("c", "#if F ( x  // e\n  #error \"bad\"\n#endif // f\n", "#if F ( x  // e\n\n#error \"good\"\n#endif // f\n", False),
		("c", "#if F ( x  // e\n  #error \"bad\"\n#endif // f\n", "#if F ( x  // e\n#endif // f\n", False),
		("css", ".a /* x */.b{x:y}", "/* x */ .a .b{x:y;}", True),
		("css", ".a /* x */.b{x:y}", ".a.b{x:y;}", False),
		("css", ".a/**/.b{x:y}", ".a .b{x:y;}", False),
		("css", ".a/*\n*/.b{x:y}", ".a.b{x:y;}", True),
		("css", ".a{--x:}", ".a{--x:;}", True),
		("css", ".a{--x: }", ".a{--x: ;}", True),
		("css", ".a{--x:/**/}", ".a{--x:/**/;}", True),
		("css", ".a{--x:}", ".a{--x: ;}", False),
		("css", ".a{--x: }", ".a{--x:;}", False),
		("css", ".a{--x:}", ".a{--x:1;}", False),
		("css", ".a{color:}", ".a{color:;}", True),
		("css", ".a{color:}", ".a{color:red;}", False),
		("css", ".a{color:}", ".a{colon:;}", False),
		("css", ".a{color:}", ".a{;}", False),
		("css", ".a{--x:;broken:???}", ".a{--x:;broken:!!!}", False),
		("css", ".a{--x:} .b{broken:???}", ".a{--x:;} .b{broken:???}", True),
		("scss", "@include f(a\n); .a{x:???;}", "@include f(a); .a{x:???;}", True),
		("scss", "@include f(a\n); .a{x:???;}", "@include f(a); .a{x:!!!;}", False),
		("scss", "@include f($x: \n);", "@include f($y: \n);", False),
		("scss", "@include f($x: \n);", "@include f($x: 1);", False),
		("scss", "@include f(a\n", "@include f(b\n", False),
		("scss", "@include f(a\n); @include g($x: \n);", "@include f(a); @include g($x: \n);", True),
		("scss", "@include f(a\n); @include g($x: \n);", "@include f(a); @include g($y: \n);", False),
		("scss", "@include f(a // hello\n);", "@include f(a // hello);", False),
		("scss", "@include f(a // hello\n);", "@include f(a // changed\n);", False),
		("scss", ".alpha{color:??? // hello\n;}", ".alpha{color:??? // changed\n;}", False),
		("scss", "@include f(\"a\n);", "@include f(\"b\n);", False),
		("scss", "@include f(a\n); .a{x:???;}", ".a{x:???;} @include f(a);", False),
		("scss", ".a{--x:#{$v};}", ".a{--x: #{$v};}", True),
		("scss", ".a{--x:#{$v};}", ".a{--x:#{$w};}", False)
	]
	# 入力側と同じ適応（リンケージの囲み・`.h` の C++ の文法・最上位の独立単位）と，前処理トークンとして読む境界の正誤対
	linkage: str = (
		"#ifndef H_\n#define H_\n#if defined A && (B > 2 || (B == 2 && C > 4))\n#define D 1\n#endif\n"
		"#ifdef __cplusplus\nextern \"C\"{\n#endif\nAPI int f(int a);\nint x = @;\n#ifdef __cplusplus\n}\n#endif\n#endif\n"
	)
	formatted_linkage: str = (
		"#ifndef H_\n\n#define H_\n\n#if defined A && (B > 2 || B == 2 && C > 4)\n\n#define D 1\n\n#endif\n\n"
		"#ifdef __cplusplus\n\nextern \"C\" {\n\n#endif\n\nAPI int f(int a);\nint x = @;\n\n#ifdef __cplusplus\n\n}\n\n#endif\n\n"
		"#endif\n"
	)
	units: str = (
		"#if X\nint f(void) {\n#else\nint f(int a) {\n#endif\n\treturn 0;\n}\nint  g(void){return 1;}\nint  h(void){return 2;}\n"
	)
	# エラーを持つ定義はシグネチャを信用出来ず，説明の仮引数の項目を同期しない
	unsynced: str = "/**\n * Summary.\n * @param str S\n * @param a A\n */\nAPI\nconst char *f(const char *s, int a);\n"
	# 次の行のアクセス指定の前の未知の名前の行は，入力側と同じく独立した保護本文とする
	slots: str = "class T : public QObject\n{\n    Q_OBJECT\n\nprivate Q_SLOTS:\n    void a()\n    {\n        f();\n    }\n};\n"
	formatted_slots: str = (
		"class T : public QObject {\n\tQ_OBJECT\n\nprivate Q_SLOTS:\n\n\t/**\n\t *\n\t */\n\tvoid a() {\n\t\tf();\n\t\treturn;\n\t}\n"
		"};\n"
	)
	# 組込型で始まる宣言の前の未知の名前は，改行に依らず其の宣言の修飾語と読み，説明は其の宣言の物とする（整形仕様 5.2，8.1）
	exported: str = "/**\n * Close.\n * @param fp handle\n */\nAPI_EXPORT\nint close_handle(Handle *fp);\n"
	# 埋込内容の保護本文の CR も，HTML の入力の前処理で LF に為る
	script: str = "<p>x</p>\r\n<script>\r\nvar a=1;\r\nf(\"x\r\n y\r\n</script>\r\n"
	pairs.extend(
		[
			("c", linkage, formatted_linkage, True),
			(
				"c",
				linkage,
				formatted_linkage.replace("extern \"C\" {\n\n#endif\n\nAPI int f(int a);", "#endif\n\nAPI int f(int a);\nextern \"C\" {"),
				False
			),
			("c", "#ifdef A\nint x = 1 @\n#  endif\n", "#ifdef A\nint x = 1 @\n#endif\n", True),
			("c", "#ifdef A\nint x = 1 @\n#  endif\n", "#ifdef A\nint x = 1 @\n#  else\n#endif\n", False),
			("c", "#define M a\t\tb\nint x = 1 @\n", "#define M a b\nint x = 1 @\n", True),
			("c", "#define M a\t\tb\nint x = 1 @\n", "#define M ab\nint x = 1 @\n", False),
			("c", "extern API void (*hook)(void);\n", "extern API void(*hook)(void);\n", True),
			("c", "extern API void (*hook)(void);\n", "extern API void (*hooks)(void);\n", False),
			# `.h` は C++ の文法で読み，此の宣言の `API void (*hook)` は読めない保護本文（整形仕様 3.1，5.4）
			("h", "extern API void (*hook)(void);\n", "extern API void (*hook)(void);\n", True),
			("h", "extern API void (*hook)(void);\n", "extern API void(*hook)(void);\n", False),
			("h", "extern API void (*hook)(void);\n", "extern API void (*hooks)(void);\n", False),
			("c", units, units.replace("int  g(void){return 1;}", "int g(void) {\n\treturn 1;\n}"), True),
			("c", units, units.replace("int  g(void){return 1;}", "int g(void) {\n\treturn 3;\n}"), False),
			("c", units, units.replace("int f(void) {", "int f(void){"), False),
			(
				"c",
				units,
				units.replace("int  g(void){return 1;}\nint  h(void){return 2;}", "int  h(void){return 2;}\nint  g(void){return 1;}"),
				False
			),
			("h", unsynced, unsynced.replace("Summary.", "Summary"), True),
			(
				"h",
				unsynced,
				unsynced.replace("Summary.", "Summary").replace(" * @param str S\n * @param a A", " * @param a A\n * @param str S"),
				False
			),
			("cpp", slots, formatted_slots, True),
			("cpp", slots, formatted_slots.replace("Q_SLOTS", "Q_SIGNALS"), False),
			("h", exported, exported.replace("Close.", "Close"), True),
			("h", exported, exported.replace("Close.", "Close").replace("API_EXPORT\n", "API_EXPORT "), True),
			("h", exported, "API_EXPORT\nint close_handle(Handle *fp);\n/**\n * Close\n * @param fp handle\n */\n", False),
			("html", script, script.replace("\r\n", "\n"), True),
			("html", script, script.replace("\r\n", "\n").replace("y", "z"), False)
		]
	)
	# 根自身の回復エラーに含まれる独立した宣言と，残る保護本文の正誤対
	root_tail: str = "namespace Box {\n/* keep */\nvoid alpha() {\n#if A\nvoid beta(){\n#else\nvoid beta(int value){\n#endif\n"
	root_source: str = "int count = (1);\n" + root_tail
	root_formatted: str = "int count = 1;\n" + root_tail
	for language in "cpp", "h":
		for source, candidate, changed in (
			("namespace Alpha { int count = (1); }\n", "namespace Alpha { int count = 1; }\n", "namespace Alpha { int count = 2; }\n"),
			(
				"template<class T> struct Box{T value;};\n",
				"template<class T> struct Box { T value; };\n",
				"template<class T> struct Box { int value; };\n"
			),
			("using Count=int;\n", "using Count = int;\n", "using Count = long;\n")
		):
			pairs.extend(
				[(language, source + root_tail, candidate + root_tail, True), (language, source + root_tail, changed + root_tail, False)]
			)
		pairs.append(
			(language, "namespace Alpha { int count = @; }\n" + root_tail, "namespace Alpha { int count  = @; }\n" + root_tail, False)
		)
	# 最終ディレクティブの暗黙の改行と，保護本文・指示の内容の正誤対
	eof_source: str = "int alpha = @;\n#include \"box.h\""
	for language in "c", "cpp", "h":
		pairs.append((language, "// note.\n" + root_source, "// note\n" + root_formatted, True))
		pairs.append((language, root_source, root_source.replace("keep", "other"), False))
		pairs.extend(
			(language, root_source, candidate, should_match) for candidate, should_match in (
				(root_formatted, True),
				(root_formatted.replace("count = 1", "count = 2"), False),
				(root_formatted.replace("namespace Box", "namespace Other"), False),
				(root_formatted.replace("alpha() {", "alpha(){"), False),
				(root_formatted.replace("keep", "other"), False)
			)
		)
		pairs.extend(
			(language, eof_source, candidate, should_match) for candidate, should_match in (
				(eof_source + "\n", True),
				(eof_source.replace("@", "!") + "\n", False),
				(eof_source.replace("= @", "=  @") + "\n", False),
				(eof_source.replace("box.h", "other.h") + "\n", False)
			)
		)
		pairs.extend([(language, "#if 0", "#if 0\n", True), (language, "#if 0", "#if 1\n", False)])
		pairs.extend(
			(language, original_directive, candidate, should_match) for candidate, should_match in (
				(formatted_directive, True),
				(formatted_directive.replace("/* note", "/* other"), False),
				(formatted_directive.replace("int alpha = 1;", ""), False),
				(formatted_directive.replace("alpha = 1", "alpha = 2"), False),
				(directive + "int alpha = 1;\n", False)
			)
		)
	# パーサーが物理行で分断する生文字列も，保護本文と外側の値を別々に検査
	for language in "c", "cpp", "h":
		raw_directive: str = "#define alpha R\"tag(\nvoid beta ( ) {\n  int   count ;\n}\n)tag\""
		raw_source: str = raw_directive + "\nint count = 1;\n"
		raw_formatted: str = raw_directive + "\n\nint count = 1;\n"
		pairs.extend(
			(language, raw_source, candidate, should_match) for candidate, should_match in (
				(raw_formatted, True),
				(raw_formatted.replace("  int   count ;", "int count;"), False),
				(raw_formatted.replace("#define alpha", "#define  alpha"), False),
				(raw_formatted.replace("count = 1", "count = 2"), False)
			)
		)
	# 指示の本文の区切の量は変え得るが，最後の語と其の後のコメントの字を重ねない（整形仕様 2.1，トークン間空白仕様 3.4）
	for language in "c", "cpp", "h":
		pairs.extend(
			(language, "#define A(x) #  x // KC\nint a = 1 @\n", candidate + "\nint a = 1 @\n", should_match) for candidate, should_match in
			(
				("#define A(x) # x // KC", True),
				("#define A(x) # xx // KC", False),
				("#define A(x) # x x // KC", False),
				("#define A(x) # x // KCKC", False),
				("#define A(x) # x", False)
			)
		)
	for language in "typescript", "tsx":
		pairs.extend(
			[
				(language, "type T = keyof readonly A[]; type X = ???;", "type T = keyof readonly A[]; type X = !!!;", False),
				(language, "type T = keyof readonly ;", "type T = keyof readonly A[];", False)
			]
		)
	# 既存の部分整形と同じ正常領域・保護領域を持つ独立した正誤対
	original: str = "def f():\n    x = 1\n    y = = 2\n    return x\n\nprint(f())\n"
	formatted: str = "def f():\n\tx = 1\n\ty = = 2\n\treturn x\n\nprint(f())\n"
	pairs.extend(
		[
			("python", original, formatted, True),
			("python", original, formatted.replace("x = 1", "x = 3"), False),
			("python", original, formatted.replace("y = = 2", "y = = 3"), False)
		]
	)
	# 全体へ広がった回復エラーも，独立した文の外側だけを保護する
	original = (
		"alpha=1\n\\ \t\nbeta=2\ngamma=3\nalpha=0 # alpha.\n\ndef beta():\n    count = (gamma) \\ \t\n        << (delta\n"
		"        \\ \t\n    )\n    return count\n"
	)
	formatted = (
		"alpha=1\n\\ \t\nbeta=2\n\ngamma = 3\nalpha = 0 # alpha\n\ndef beta():\n    count = (gamma) \\ \t\n        << (delta\n"
		"        \\ \t\n    )\n    return count\n"
	)
	pairs.extend(
		[
			("python", original, formatted, True),
			("python", original, formatted.replace("beta=2", "beta=4"), False),
			("python", original, formatted.replace("gamma = 3", "gamma = 4"), False),
			("python", original, formatted.replace("return count", "return alpha"), False),
			("python", original, formatted.replace("alpha=1\n", ""), False),
			("python", original, formatted.replace("beta=2", "beta=2\ngamma = 3"), False),
			("python", original, formatted.replace("\\ \t\n", "\\\n", 1), False)
		]
	)
	pairs.extend(
		[
			("python", "# delta.\n" + original, "# delta\n" + formatted, True),
			("python", "delta=4\n" + original, "delta = 4\n" + formatted, True),
			("python", original.replace("gamma=3", "gamma=3;delta=4"), formatted.replace("gamma = 3", "gamma = 3;delta = 4"), True),
			("python", "alpha=1\n\\ \t\nbeta=2\ndef gamma():\n    return 3\n", "alpha=1\n\\ \t\nbeta=2\n\ndef gamma():\n\treturn 3\n", True)
		]
	)
	# 単位の行内の位置に依らず，解析不能な断片と同じ行の完全な宣言も独立した単位とする（整形仕様 5.4）
	unit_source: str = "= { int b=(2); int c=3;\nint d=4;\n"
	pairs.extend(
		[
			("c", unit_source, "= { int b = 2; int c = 3;\nint d = 4;\n", True),
			("c", unit_source, "= { int b = 2; int c = 4;\nint d = 4;\n", False),
			("c", unit_source, "= [ int b = 2; int c = 3;\nint d = 4;\n", False)
		]
	)
	# 根を覆う回復エラーでも，最初の開きの波括弧の前の完全なインポートは独立した単位とする（整形仕様 5.4）
	import_source: str = "using  System;\n{\n\tif (ready)\n\t{\n\t\tvar box = new Box()\n\t\t{\n\t\t\tCount = 1,\n\t\t\tSize = 2,\n"
	import_formatted: str = import_source.replace("using  System;\n", "using System;\n\n")
	pairs.extend(
		[
			("csharp", import_source, import_formatted, True),
			("csharp", import_source, import_formatted.replace("using System;", "using Other;"), False),
			("csharp", import_source, import_formatted.replace("Count = 1", "Count = 2"), False),
			("csharp", import_source, import_formatted.replace("\t\t\tCount", "\t\tCount"), False)
		]
	)
	# 指示の行だけから成る間隙のコメントは，通常コメントの種別毎の記法への変換を認め，通常コメントとドキュメントの種別の変更を拒む（整形仕様 8.5）
	pairs.extend(
		[
			(
				"c",
				"#endif  /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n/*****************************************************************************\n */\n/* gamma */\n/* delta */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				"#endif /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n\n/* ****************************************************************************\n */\n// gamma\n/* delta */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				True
			),
			(
				"c",
				"#endif  /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n/*****************************************************************************\n */\n/* gamma */\n/* delta */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				"#endif /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n\n/* ****************************************************************************\n */\n/** gamma */\n/* delta */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				False
			),
			(
				"c",
				"#endif  /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n/*****************************************************************************\n */\n/* gamma */\n/* delta */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				"#endif /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n\n/* ****************************************************************************\n */\n/*! gamma */\n/* delta */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				False
			),
			(
				"c",
				"#endif  /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n/*****************************************************************************\n */\n/* gamma */\n/* delta */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				"#endif /** ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n\n/* ****************************************************************************\n */\n/* gamma */\n/* delta */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				False
			),
			(
				"c",
				"#endif  /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n/*****************************************************************************\n */\n/* gamma */\n/* delta */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				"#endif ///< ALPHA_DEFINED\n#endif /* BETA >= 0x10000 */\n\n/* ****************************************************************************\n */\n/* gamma */\n/* delta */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				False
			)
		]
	)
	# 行連結した指示の波括弧とリンケージの囲み（整形仕様 5.2），回復エラーの中の型指定子だけの宣言と原文の波括弧の対の外のフィールドの宣言（整形仕様 5.4），指示の行とコメントだけの間隙（整形仕様 5.2, 5.4, 8.3）の正誤対
	pairs.extend(
		[
			(
				"c",
				"#ifdef __cplusplus\nextern \"C\" {\n#endif\n#define INIT { 0, \\\n\t{ 0 } }\nint alpha = beta gamma;\n#ifdef __cplusplus\n}\n#endif\n",
				"#ifdef __cplusplus\nextern \"C\" {\n#endif\n#define INIT { 0, { 0 } }\nint alpha = beta gamma;\n#ifdef __cplusplus\n}\n#endif\n",
				True
			),
			(
				"c",
				"#ifdef __cplusplus\nextern \"C\" {\n#endif\n#define INIT { 0, \\\n\t{ 0 } }\nint alpha = beta gamma;\n#ifdef __cplusplus\n}\n#endif\n",
				"#ifdef __cplusplus\nextern \"C\" {\n#endif\n#define INIT { 0, { 0 } }\n#ifdef __cplusplus\n}\nint alpha = beta gamma;\n#endif\n",
				False
			),
			(
				"h",
				"#if defined(ALPHA) && !defined(BETA)\n  struct Box : public Base {\n  public:\n    virtual RESULT CALL beta(int count) = 0;\n  };\n#else\n  typedef struct BoxVtbl {\n    BEGIN_INTERFACE\n      RESULT (CALL *gamma)(Box *self);\n    END_INTERFACE\n  } BoxVtbl;\n  struct Box {\n    CONST_TABLE struct BoxVtbl *table;\n  };\n#endif\n",
				"#if defined(ALPHA) && !defined(BETA)\n\nstruct Box : public Base {\npublic:\n\n\tvirtual RESULT CALL beta(int count) = 0;\n};\n\n#else\n  typedef struct BoxVtbl {\n    BEGIN_INTERFACE\n      RESULT (CALL *gamma)(Box *self);\n    END_INTERFACE\n  } BoxVtbl;\n  struct Box {\n    CONST_TABLE struct BoxVtbl *table;\n  };\n#endif\n",
				True
			),
			(
				"h",
				"#if defined(ALPHA) && !defined(BETA)\n  struct Box : public Base {\n  public:\n    virtual RESULT CALL beta(int count) = 0;\n  };\n#else\n  typedef struct BoxVtbl {\n    BEGIN_INTERFACE\n      RESULT (CALL *gamma)(Box *self);\n    END_INTERFACE\n  } BoxVtbl;\n  struct Box {\n    CONST_TABLE struct BoxVtbl *table;\n  };\n#endif\n",
				"#if defined(ALPHA) && !defined(BETA)\n\nstruct Box : public Base {\npublic:\n\n\tvirtual RESULT CALL beta(int size) = 0;\n};\n\n#else\n  typedef struct BoxVtbl {\n    BEGIN_INTERFACE\n      RESULT (CALL *gamma)(Box *self);\n    END_INTERFACE\n  } BoxVtbl;\n  struct Box {\n    CONST_TABLE struct BoxVtbl *table;\n  };\n#endif\n",
				False
			),
			(
				"c",
				"#if ALPHA\ntypedef struct BoxVtbl {\n  BEGIN_INTERFACE\n    int (*gamma)(Box *self);\n  END_INTERFACE\n} BoxVtbl;\n#endif\nRESULT CALL delta(Box *self,int count);\nvoid epsilon(Stub *self,int *count);\n",
				"#if ALPHA\ntypedef struct BoxVtbl {\n  BEGIN_INTERFACE\n    int (*gamma)(Box *self);\n  END_INTERFACE\n} BoxVtbl;\n#endif\nRESULT CALL delta(Box *self,int count);\n\nvoid epsilon(Stub *self, int *count);\n",
				True
			),
			(
				"c",
				"#if ALPHA\ntypedef struct BoxVtbl {\n  BEGIN_INTERFACE\n    int (*gamma)(Box *self);\n  END_INTERFACE\n} BoxVtbl;\n#endif\nRESULT CALL delta(Box *self,int count);\nvoid epsilon(Stub *self,int *count);\n",
				"#if ALPHA\ntypedef struct BoxVtbl {\n  BEGIN_INTERFACE\n    int (*gamma)(Box *self);\n  END_INTERFACE\n} BoxVtbl;\n#endif\nRESULT CALL delta(Box *self,int count);\n\nvoid epsilon(Stub *self, int *size);\n",
				False
			),
			(
				"c",
				"#if ALPHA\ntypedef struct BoxVtbl {\n  BEGIN_INTERFACE\n    int (*gamma)(Box *self);\n  END_INTERFACE\n} BoxVtbl;\n#endif\nRESULT CALL delta(Box *self,int count);\nvoid epsilon(Stub *self,int *count);\n",
				"#if ALPHA\ntypedef struct BoxVtbl {\n  BEGIN_INTERFACE\n    int (*gamma)(Box *self);\n  END_INTERFACE\n} BoxVtbl;\n#endif\nRESULT CALL delta(Box *self, int count);\n\nvoid epsilon(Stub *self, int *count);\n",
				False
			),
			(
				"c",
				"#if ALPHA\ntypedef struct BoxVtbl {\n  BEGIN_INTERFACE\n    int (*gamma)(Box *self);\n  END_INTERFACE\n} BoxVtbl;\n#endif\nRESULT CALL delta(Box *self,int count);\nvoid epsilon(Stub *self,int *count);\n",
				"#if ALPHA\ntypedef struct BoxVtbl {\n  BEGIN_INTERFACE\n    int (*gamma)(Box * self);\n  END_INTERFACE\n} BoxVtbl;\n#endif\nRESULT CALL delta(Box *self,int count);\n\nvoid epsilon(Stub *self, int *count);\n",
				False
			),
			(
				"c",
				"#endif  /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n/*****************************************************************************\n */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				"#endif /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n\n/* ****************************************************************************\n */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				True
			),
			(
				"c",
				"#endif  /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n/*****************************************************************************\n */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				"#endif /* OTHER_DEFINED */\n#endif /* BETA >= 0x10000 */\n\n/* ****************************************************************************\n */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				False
			),
			(
				"c",
				"#endif  /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n/*****************************************************************************\n */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				"#endif /* ALPHA_DEFINED */\n#endif\n\n/* ****************************************************************************\n */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				False
			),
			(
				"c",
				"#endif  /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n/*****************************************************************************\n */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				"#endif /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				False
			),
			(
				"c",
				"#endif  /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n/*****************************************************************************\n */\n#if BETA >= 0x10000\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				"#endif /* ALPHA_DEFINED */\n#endif /* BETA >= 0x10000 */\n\n/* ****************************************************************************\n */\n#if BETA >= 0x10001\n#ifndef GAMMA_DEFINED\n#define GAMMA_DEFINED\nnamespace Box {\n    namespace Inner {\n        namespace Count {\n            DELTA(\"83f58412\")\n",
				False
			)
		]
	)
	# 改行の正規化が及ぶ閉じないリテラルの本文と，中の改行が値の閉じたリテラルの正誤対（整形仕様 5.1.1，5.4）
	pairs.extend(
		[
			("cpp", "int  a;\rauto s = R\"x(abc\rdef", "int a;\n\nauto s = R\"x(abc\ndef", True),
			("cpp", "int  a;\rauto s = R\"x(abc\rdef", "int a;\n\nauto s = R\"x(abc\ndeg", False),
			("cpp", "int  a;\rauto s = R\"x(abc\rdef", "int a;\n\nauto s = R\"x(abc def", False),
			("cpp", "auto t = R\"y(a\rb)y\";\rauto s = R\"x(abc\rdef", "auto t = R\"y(a\rb)y\";\n\nauto s = R\"x(abc\ndef", True),
			("cpp", "auto t = R\"y(a\rb)y\";\rauto s = R\"x(abc\rdef", "auto t = R\"y(a\nb)y\";\n\nauto s = R\"x(abc\ndef", False),
			("csharp", "int  a;\rvar s = @\"abc\rdef", "int a;\n\nvar s = @\"abc\ndef", True),
			("csharp", "var t = @\"a\rb\";\rvar s = @\"abc\rdef", "var t = @\"a\rb\";\n\nvar s = @\"abc\ndef", True),
			("csharp", "var t = @\"a\rb\";\rvar s = @\"abc\rdef", "var t = @\"a\nb\";\n\nvar s = @\"abc\ndef", False),
			("csharp", "int  a;\rvar s = @$\"abc\rdef", "int a;\n\nvar s = @$\"abc\ndef", True),
			("csharp", "int  a;\rvar s = @$\"abc\rdef", "int a;\n\nvar s = @$\"abc\n def", False),
			("csharp", "int  a;\rvar s = @$\"abc\rdef", "int a;\n\nvar s = @$\"abc\n\ndef", False)
		]
	)
	# 前後の空白を含むエラーの在るマクロの実引数等の正誤対（整形仕様 5.4）
	pairs.extend(
		[
			("rust", "fn f() {\n m!(\\ a,b);\n}\n", "fn f() {\n\tm!(\\ a, b);\n}\n", True),
			("rust", "fn f() {\n m!(\\ a,b);\n}\n", "fn f() {\n\tm!(\\ a, c);\n}\n", False),
			("rust", "fn f() {\n m!(\\ a => b);\n}\n", "fn f() {\n\tm!(\\ a = > b);\n}\n", False)
		]
	)
	# エラー領域の外の通常コメントは，統合・文区切・記法の変更を認め，脱落・本文の改変・追加を拒む（整形仕様 8.2, 8.3, 8.6）
	comment_source: str = "int  a; // alpha\nint  c; // alpha\n/* beta. gamma */\nint  d;\n@@@\n"
	comment_formatted: str = "int a; // alpha\nint c; // alpha\n// beta\n// gamma\nint d;\n@@@\n"
	for language in "c", "cpp", "java", "javascript":
		pairs.extend(
			(language, comment_source, candidate, should_match) for candidate, should_match in (
				(comment_formatted, True),
				(comment_formatted.replace("// gamma", "// delta"), False),
				(comment_formatted.replace("// gamma\n", ""), False),
				(comment_formatted.replace(" // alpha", "", 1), False),
				(comment_formatted.replace("int d;", "int d; // delta"), False)
			)
		)
	# 文の終わりの直後が同じ行の保護領域の行末コメントだけは，置ける位置が無い為に除ける（整形仕様 8.6）
	pairs.extend(
		[
			("javascript", "alpha//beta\n;/gamma\ndelta( 1);\n", "alpha;/gamma\ndelta(1);\n", True),
			("javascript", "alpha//beta\n;\n/gamma\ndelta( 1);\n", "alpha;\n/gamma\ndelta(1);\n", False)
		]
	)
	# 名前に密着する閉じない引用符でも後の文の整形を認め，保護する行・後の文・余った閉じの改変を拒み，数の桁の区切を引用符と読まない（整形仕様 5.4，5.6）
	for language in "c", "cpp":
		source_text: str = "alpha beta'(void) {\ngamma=1;delta=- 1;}\n"
		formatted_text: str = "alpha beta'(void) {\n\ngamma = 1;\ndelta = -1;}\n"
		pairs.append((language, source_text, formatted_text, True))
		pairs.extend(
			(language, source_text, formatted_text.replace(old, new), False) for old, new in
			(("'(void) {", "'(void){"), ("alpha beta", "alpha  beta"), ("gamma = 1", "gamma = 2"), ("delta = -1;", ""), ("-1;}", "-1;"))
		)
	pairs.append(("cpp", "int alpha=1'000;int beta=2 3;\n", "int alpha = 1'000;\nint beta=2 3;\n", True))
	pairs.append(("cpp", "int alpha=1'000;int beta=2 3;\n", "int alpha = 1'001;\nint beta=2 3;\n", False))
	# 回復がエラーの行の外の正しい見出・型迄をエラーにする木でも後の整形を認め，エラーの行と後の文の改変を拒む（整形仕様 5.4）
	for language, source_text, formatted_text, edits in (
		(
			"c",
			"int ALPHA(beta) gamma DELTA;\nvoid zeta(void) {\n  eta( 1 );\n}\n",
			"int ALPHA(beta) gamma DELTA;\n\n/**\n *\n */\nvoid zeta() {\n\teta(1);\n\treturn;\n}\n",
			(("(beta) gamma", "(beta)  gamma"), ("gamma DELTA", "gamma THETA"), ("eta(1)", "eta(2)"), ("void zeta", "int zeta"))
		),
		(
			"csharp",
			"class A {\n\tvoid P(object i) {\n\t\tswitch(i) {\n\t\tcase Load(Kind.+):\n\t\tShow( 2 );\n\t\tbreak;\n\t\t}\n\t}\n}\n",
			"class A {\n\tvoid P(object i) {\n\t\tswitch(i) {\n\t\tcase Load(Kind.+):\n\t\t\tShow(2);\n\t\t\tbreak;\n\t\t}\n\t}\n}\n",
			(("Kind.+", "Kind. +"), ("case Load", "case Save"), ("Show(2)", "Show(3)"), ("\t\t\tbreak;\n", ""), ("void P", "int P"))
		)
	):
		pairs.append((language, source_text, formatted_text, True))
		for old, new in edits:
			assert old in formatted_text
			pairs.append((language, source_text, formatted_text.replace(old, new), False))
	# 条件の組が途中で分ける文を保護し，其の外の整形を認め，保護する文・外の文・通常コメントの改変を拒む（整形仕様 5.4）
	split_source: str = (
		"void f(int  a)\n{\n\tif (a) {\n\t\tg = 1;\n\t} else {\n#if B\n\t\tg = h(\n#else\n\t\tg = k(0,\n#endif\n\t\t      n);\n\t}\n}\n\n"
		"void m(int  b)\n{\n\tif(b\n#if C\n\t  && 1) {\n\t\tn( 1 );\n#else\n\t  ) {\n#endif\n\t}\n\tn( b );\n}\n\n"
		"// note\nint  q;\n\nvoid p(int  c)\n{\n\tif (c)\n\t\tq = 2;\n}\n"
	)
	split_formatted: str = (
		"void f(int a) {\n\tif(a) {\n\t\tg = 1;\n\t} else {\n\t\t#if B\n\t\tg = h(\n#else\n\t\tg = k(0,\n#endif\n\t\t      n);\n\t}\n}\n\n"
		"void m(int b) {\n\tif(b\n#if C\n\t  && 1) {\n\t\tn( 1 );\n#else\n\t  ) {\n#endif\n\t}\n\tn(b);\n}\n\n"
		"// note\nint q;\n\n/**\n *\n * @param c\n */\nvoid p(int c) {\n\tif(c) q = 2;\n\treturn;\n}\n"
	)
	for language in "c", "cpp":
		pairs.append((language, split_source, split_formatted, True))
		for old, new in (
			("k(0,", "k(1,"),
			("k(0,", "k( 0,"),
			("#if B", "#if D"),
			("n( 1 );", "n(1);"),
			("\t\tg = 1;\n", ""),
			("\tn(b);\n", ""),
			("\tn(b);", "\tn(a);"),
			("q = 2", "q = 3"),
			("// note", "// notes"),
			("// note\n", ""),
			("\tn(b);", "\tn(b); // delta")
		):
			assert old in split_formatted
			pairs.append((language, split_source, split_formatted.replace(old, new), False))
	# 条件の組が宣言の終わりを選ぶ定義では，ディレクティブの行のインデントだけを配置とし，枝の中と行の区切の改変を拒む（整形仕様 5.2，5.4）
	ending_source: str = (
		"void f(void) {\n\tint  g(int)\n#ifdef A\n\tMU(1)\n#elifdef B\n\tNU(2)\n#pragma pi\n\t;\n#else\n\t;\n#endif\n}\n"
	)
	ending_formatted: str = (
		"void f() {\n\tint g(int)\n\t#ifdef A\n\tMU(1)\n\t#elifdef B\n\tNU(2)\n\t#pragma pi\n\t;\n\t#else\n\t;\n\t#endif\n}\n"
	)
	for language in "c", "cpp":
		pairs.append((language, ending_source, ending_formatted, True))
		for old, new in (
			("MU(1)", "MU(3)"),
			("MU(1)\n\t#elifdef", "MU(1) #elifdef"),
			("\tNU(2)\n\t#pragma", "\t#pragma"),
			("\tNU(2)", "\t\tNU(2)"),
			("#elifdef B", "#elifdef C"),
			("int g(int)", "int g(long)")
		):
			assert old in ending_formatted
			pairs.append((language, ending_source, ending_formatted.replace(old, new), False))
	# 読めない領域の生文字列の中の `#` の行はディレクティブでなく，行頭の空白も内容である（整形仕様 5.4）
	raw_region: str = "int  a = R\"(\n  #data\n)\"  @ ;\n  #if A\nint  b;\n#endif\n"
	raw_kept: str = "int a = R\"(\n  #data\n)\"  @ ;\n\n#if A\n\nint b;\n\n#endif\n"
	pairs.append(("cpp", raw_region, raw_kept, True))
	pairs.append(("cpp", raw_region, raw_kept.replace("  #data", "#data"), False))
	# 本体の境界を確定出来る文は，条件の組が分ける見出と，全ての枝が文を終える組の前の `else` だけを保護し，其の外の整形を認める（整形仕様 5.4）
	head_source: str = (
		"void f(int  a)\n{\n\tif(a\n#if B\n\t  && g\n#endif\n\t  ) {\n\t\th(  1 );\n\t}\n\th( a );\n}\n\n"
		"void m(int  b)\n{\n\tif (b) n = 1;\n\telse\n#ifdef C\n\t\tn = 2;\n#else\n\t\tn = 3;\n#endif\n\th( b );\n}\n"
	)
	head_formatted: str = (
		"void f(int a) {\n\tif(a\n#if B\n\t  && g\n#endif\n\t  ) {\n\t\th(1);\n\t}\n\th(a);\n}\n\n"
		"void m(int b) {\n\tif(b) n = 1;\n\telse\n\t#ifdef C\n\tn = 2;\n\t#else\n\tn = 3;\n\t#endif\n\th(b);\n}\n"
	)
	for language in "c", "cpp":
		pairs.append((language, head_source, head_formatted, True))
		for old, new in (
			("&& g", "&& k"),
			("#if B", "#if D"),
			("h(1)", "h(2)"),
			("\t\th(1);\n", ""),
			("\telse\n", ""),
			("n = 2", "n = 4"),
			("\tn = 3;\n", ""),
			("#ifdef C", "#ifndef C"),
			("\th(b);\n", "")
		):
			assert old in head_formatted
			pairs.append((language, head_source, head_formatted.replace(old, new), False))
	pairs.append(("cpp", head_source, head_formatted.replace("&& g", "&&  g"), False))
	# パーサーの回復が取り込んだ指示の行は保護領域の外とし，読めない本文だけを保護する（整形仕様 5.4）
	absorbed_source: str = "class A{\n#if A\ng( 1 )\n#elseif B\ng( 2 )\n#endif\nfunc q(){}\n#if C\ng( 3 )\n#endif\n}\n"
	absorbed_formatted: str = (
		"class A {\n\t#if A\n\n\tg( 1 )\n\n\t#elseif B\n\n\tg( 2 )\n\n\t#endif\n\n\t/**\n\t *\n\t */\n\tfunc q() {}\n\n"
		"\t#if C\n\n\tg( 3 )\n\n\t#endif\n}\n"
	)
	pairs.append(("swift", absorbed_source, absorbed_formatted, True))
	for old, new in (
		("g( 1 )", "g(1)"),
		("g( 1 )", "g( 4 )"),
		("g( 1 )", "g(  1 )"),
		("g( 2 )", "g(2)"),
		("g( 3 )", "g(3)"),
		("\tg( 1 )\n\n", ""),
		("#if A", "#if D"),
		("\t#if A\n\n\tg( 1 )\n", "\tg( 1 )\n\n\t#if A\n"),
		("\tg( 1 )\n\n\t#elseif B\n", "\t#elseif B\n\n\tg( 1 )\n"),
		("\tfunc q() {}\n\n\t#if C\n", "\t#if C\n\n\tfunc q() {}\n"),
		("func q() {}", "func r() {}"),
		("\n\t#endif\n}", "\n}")
	):
		assert old in absorbed_formatted
		pairs.append(("swift", absorbed_source, absorbed_formatted.replace(old, new), False))
	# 指示の行が後置の連鎖の途中を囲む文は，指示の行で分けずに保護する（整形仕様 5.4）
	pairs.append(
		(
			"swift",
			"func f(){\n@ @\nview\n#if A\n.g( 1 )\n#endif\n.h( 2 )\n}\n",
			"func f() {\n\t@ @\n\tview\n\t#if A\n\t.g( 1 )\n\t#endif\n\t.h(2)\n}\n",
			False
		)
	)
	# 回復が後の正しい定義も包むエラーは，エラーの行だけを保護する（整形仕様 5.4）
	spread_source: str = (
		"m({}, ;)\nnamespace A {\nf(a s) {\n b); case d: // c\n}\n return g;\n}\n#ifdef B\n#ifndef C\n"
		"namespace D {\n// e\n/* h */ /* i */\n}\nvoid j() {\n// k\n}\nvoid l() {\nint n;\n// o\nm(n);\n}\n#endif\n"
		"int q;\n"
	)
	spread_formatted: str = (
		"m({}, ;)\nnamespace A {\nf(a s) {\n b); case d: // c\n}\n return g;\n}\n#ifdef B\n\n#ifndef C\n\n// e\n"
		"// h\n// i\nnamespace D {}\n\n/**\n * k\n */\nvoid j() {}\n\n/**\n *\n */\nvoid l() {\n\tint n;\n\t// o\n"
		"\tm(n);\n\treturn;\n}\n\n#endif\n\nint q;\n"
	)
	pairs.append(("cpp", spread_source, spread_formatted, True))
	pairs.append(("cpp", spread_source.replace("int q;\n", ""), spread_formatted.replace("\nint q;\n", ""), True))
	for old, new in (
		("m({}, ;)", "m({},  ;)"),
		("f(a s)", "f(a t)"),
		(" b);", " c);"),
		(" b); case d: // c\n}\n", "}\n b); case d: // c\n"),
		("case d: // c", "case d:"),
		(" return g;\n", ""),
		("// h\n", ""),
		("\t// o\n\tm(n);\n", "\tm(n);\n\t// o\n"),
		("\tm(n);", "\tm(a);"),
		("\n * k\n", "\n *\n"),
		("int q;", "int r;")
	):
		assert old in spread_formatted
		pairs.append(("cpp", spread_source, spread_formatted.replace(old, new, 1), False))
	# 閉じの無い条件コンパイルの組は，囲むブロックを持つ関数の全体を保護する（整形仕様 5.4）
	open_source: str = (
		"int Open(Model *model, int  count)\n{\n#ifndef T\n  {\n    g( count );\n  }\n}\n"
		"long Close(long  count)\n{\n  return  count;\n}\nlong Last(const Model *model)\n"
	)
	open_formatted: str = (
		"int Open(Model *model, int  count)\n{\n#ifndef T\n  {\n    g( count );\n  }\n}\n\n"
		"/**\n *\n * @param count\n * @return\n */\nlong Close(long count) {\n\treturn count;\n}\n\nlong Last(const Model *model)\n"
	)
	pairs.append(("c", open_source, open_formatted, True))
	for old, new in (
		("int  count)", "int count)"),
		("g( count )", "g(count)"),
		("#ifndef T", "#ifdef T"),
		("  }\n}\n", "  }\n"),
		("return count", "return 0"),
		("Last(const Model *model)", "Last(const Model* model)")
	):
		assert old in open_formatted
		pairs.append(("c", open_source, open_formatted.replace(old, new, 1), False))
	# CSS / SCSS の不正な宣言だけを保護し，文字列を繋げて読むパーサーの回復に依らず，前後の宣言と規則の整形を認める（整形仕様 5.4）
	declaration_source: str = "a{b c:\"x\"}\nk{l:1}\nm{b c:\"y\";d:\";\";e:2\n}\nn{q o:'{{' '}}'}\n"
	declaration_formatted: str = (
		"a {\n\tb c:\"x\"\n}\n\nk {\n\tl: 1;\n}\n\nm {\n\tb c:\"y\";\n\td: \";\";\n\te: 2;\n}\n\nn {q o:'{{' '}}'}\n"
	)
	for language in "css", "scss":
		pairs.append((language, declaration_source, declaration_formatted, True))
		for old, new in (
			("b c:\"x\"", "b c: \"x\""),
			("b c:\"x\"", "b  c:\"x\""),
			("b c:\"x\"", "b c:\"z\""),
			("\tb c:\"y\";\n", ""),
			("\tb c:\"y\";\n\td: \";\";\n", "\td: \";\";\n\tb c:\"y\";\n"),
			("d: \";\"", "d: \",\""),
			("\te: 2;\n", ""),
			("l: 1", "l: 2"),
			("'{{' '}}'", "'{{'  '}}'"),
			("k {", "j {")
		):
			assert old in declaration_formatted
			pairs.append((language, declaration_source, declaration_formatted.replace(old, new), False))
	# 閉じない文字列を値に持つ宣言だけを保護し，前後の宣言と規則の整形を認める（整形仕様 5.4）
	string_source: str = "a {\n\tb: \"#{f(\"x)}\";\n\tc:d;\n\te:f;\n}\nk{\nl:\"#{m\n}\nn{o:p}\n"
	string_formatted: str = "a {\n\tb: \"#{f(\"x)}\";\n\tc:d;\n\te: f;\n}\n\nk {\n\tl:\"#{m\n}\n\nn {\n\to: p;\n}\n"
	pairs.append(("scss", string_source, string_formatted, True))
	for old, new in (
		("f(\"x)", "f(\" x)"),
		(")}\";", ")\n}\";"),
		("c:d;", "c: d;"),
		("e: f;", "e: g;"),
		("l:\"#{m", "l: \"#{m"),
		("o: p;", "o: q;"),
		("n {", "j {")
	):
		assert old in string_formatted
		pairs.append(("scss", string_source, string_formatted.replace(old, new), False))
	# 不正な宣言と同じ原文に在る，文字列の中のサーバー側のタグの綴りを保つ（整形仕様 5.2，5.4）
	tag_source: str = "a{b:'{% t 'c;d' %}'}\nk{l:'{{' '}}'}\nm{n o:\"x\"}\n"
	tag_formatted: str = "a {\n\tb: \"{% t 'c;d' %}\";\n}\n\nk {\n\tl: \"{{\" \"}}\";\n}\n\nm {\n\tn o:\"x\"\n}\n"
	for language in "css", "scss":
		pairs.append((language, tag_source, tag_formatted, True))
		for old, new in (
			("\"{% t 'c;d' %}\"", "'{% t \"c;d\" %}'"),
			("c;d", "c;e"),
			(" \"{{\" \"}}\"", " \"{{ }}\""),
			(" \"{{\" \"}}\"", ""),
			("n o:\"x\"", "n o: \"x\"")
		):
			assert old in tag_formatted
			pairs.append((language, tag_source, tag_formatted.replace(old, new), False))
	# 保護領域に接し又は含まれるコメントも，本文の改変と脱落を拒む（整形仕様 5.4，8.6）
	for source_text, formatted_text, words in (
		("void f() {\n\tx();　// c\n\t　// d\n}\n", "void f() {\n\tx();　 // c\n\t　 // d\n}\n", ("// c", "// d")),
		(
			"enum {\n\tA = 1,  ///<beta\n    B = 60,    ///<gamma\n\tC = 0\n};\n\n- (BOOL)d:(NSString*)e f:(Node*)g;\n",
			"enum {\n\tA = 1, ///< beta\n\tB = 60, ///< gamma\n\tC = 0\n};\n\n- (BOOL)d:(NSString*)e f:(Node*)g;\n",
			("///< beta", "///< gamma")
		)
	):
		for language in "c", "cpp":
			pairs.append((language, source_text, formatted_text, True))
			for word in words:
				pairs.append((language, source_text, formatted_text.replace(word, word[:-1] + "zeta"), False))
				pairs.append((language, source_text, formatted_text.replace(" " + word, ""), False))
	# 閉じない条件の枝の中の定義のドキュメントは，項目の頭の記法の揃えと項目の補完を認め，本文の改変と脱落を拒む（整形仕様 5.4, 8.4.7, 8.5.2）
	open_source: str = (
		"#if A\n#if B\n/**\n  \\return  own x\n */\nint f(int  a)\n{\n  return (a);\n}\n\nint g(int  b)\n{\n  h(\"x\" : \"y\" (b) );\n"
	)
	open_formatted: str = (
		"#if A\n#if B\n/**\n *\n * @param a\n * @return own x\n */\nint f(int a) {\n\treturn a;\n}\n\nint g(int  b)\n{\n  h(\"x\" : \"y\" (b) );\n"
	)
	for language in "c", "cpp":
		pairs.append((language, open_source, open_formatted, True))
		for old, new in ("own x", "own z"), (" * @return own x\n", ""), ("@return own", "@brief own"):
			assert old in open_formatted
			pairs.append((language, open_source, open_formatted.replace(old, new), False))
	# パーサーが途中で終わらせるコメントと，エラーの近くのドキュメントも，本文の改変と脱落を拒む（整形仕様 5.2, 5.4, 8.3, 8.6）
	for language, source_text, formatted_text, word, changes in (
		(
			"cpp",
			"int x = 1; // a\\ \nx = 2;\nvoid f() {\n\tif (x) LOCK(x) g(); else h();\n}\n",
			"int x = 1; // ax = 2;\n\nvoid f() {\n\tif (x) LOCK(x) g(); else h();\n}\n",
			"// ax = 2;",
			("// zeta = 2;", "// a", "")
		),
		(
			"swift",
			"let delta=[1\n/// epsilon\nstruct Zeta {\n\tlet eta=1\n}\n",
			"let delta=[1\n\n/**\n * epsilon\n */\nstruct Zeta {\n\tlet eta = 1\n}\n",
			" * epsilon",
			(" * theta", " *")
		),
		(
			"cpp",
			"struct A {\n\t/*!\n\t  Beta.\n\t  @param c gamma\n\t  @returns delta\n\t */\n\tint* f(B^ c);\n};\n",
			"struct A {\n\t/**\n\t * Beta\n\t * @param c gamma\n\t * @return delta\n\t */\n\tint *f(B^ c);\n};\n",
			"@return delta",
			("@return zeta", "@return")
		),
		(
			"c",
			"#define A 1\t\t/* beta */\n@\nint f(int a) {\n\tif (a)  /* gamma? */\n\t\treturn 1;  /* 1 < 2 */\n\treturn 0;\n}\n",
			"#define A 1\t\t// beta\n@\nint f(int a) {\n\tif(a) return 1; // gamma? // 1 < 2\n\treturn 0;\n}\n",
			"// gamma? // 1 < 2",
			("// gamma? // 1 < 3", "// zeta? // 1 < 2", "// gamma?", "// 1 < 2")
		)
	):
		assert word in formatted_text
		pairs.append((language, source_text, formatted_text, True))
		for change in changes:
			pairs.append((language, source_text, formatted_text.replace(word, change), False))
	# 後の本体の閉じを取り込むエラーでも，後の定義の整形を認め，保護する行と後の定義の改変を拒む（整形仕様 5.4）
	pattern_source: str = (
		"class Alpha {\n\tint Load(int low) { return  low; }\n\tbool Check(object item) {\n\t\treturn item is Box?\n\t}\n"
		"\t// beta\n\tbool Save(object item) { return  Close( item ); }\n}\n" * 2
	)
	pattern_formatted: str = "\n".join(
		[
			"class Alpha {\n\t/**\n\t * <summary></summary>\n\t * <param name=\"low\"></param>\n\t * <returns></returns>\n\t */\n"
			"\tint Load(int low) {\n\t\treturn low;\n\t}\n\n\tbool Check(object item) {\n\t\treturn item is Box?\n\t}\n\n"
			"\t/**\n\t * <summary>beta</summary>\n\t * <param name=\"item\"></param>\n\t * <returns></returns>\n\t */\n"
			"\tbool Save(object item) {\n\t\treturn Close(item);\n\t}\n}\n"
		] * 2
	)
	pairs.append(("csharp", pattern_source, pattern_formatted, True))
	for old, new in ("Box?", "Bag?"), ("return low", "return 1"), ("Close(item)", "Close(1)"), ("beta", "zeta"), ("beta", ""):
		assert old in pattern_formatted
		pairs.append(("csharp", pattern_source, pattern_formatted.replace(old, new, 1), False))
	# 先頭の行の後のディレクティブの行は行頭の空白だけを付け直し，領域の中の空白・改行とコードの行を持つ領域の行頭の空白の変化を拒む（整形仕様 5.4，7.3）
	edge_source: str = "enum Kind {\n\tAlpha, Beta @\"a\n  #b\"\n#if LARGE\n, Gamma\n#endif\n}\n"
	pairs.append(("csharp", edge_source, edge_source, True))
	pairs.append(("csharp", edge_source, edge_source.replace("  #b", "\t#b"), False))
	edge_source = "namespace Alpha Beta  Zeta\n  Gamma\n#if LARGE\n.\n#endif\nDelta;\n"
	pairs.append(("csharp", edge_source, edge_source, True))
	for old, new in ("Beta  Zeta", "Beta Zeta"), ("\n  Gamma", "\n\tGamma"):
		assert old in edge_source
		pairs.append(("csharp", edge_source, edge_source.replace(old, new), False))
	edge_source = "enum Kind {\nAlpha\n#if LARGE\n, Beta\n#endif\n#if SMALL\n, Gamma\n#endif\n};\n"
	edge_formatted: str = "enum Kind {\n\tAlpha\n\t#if LARGE\n\t, Beta\n\t#endif\n\t#if SMALL\n\t, Gamma\n\t#endif\n};\n"
	for language in "c", "cpp":
		pairs.append((language, edge_source, edge_formatted, True))
		for old, new in (
			("#endif\n\t#if", "#endif \n\t#if"),
			("#endif\n\t#if", "#endif\n\n\t#if"),
			("#endif\n\t#if", "#endif #if"),
			("#if SMALL", "#if LARGE"),
			("#if SMALL", "# if SMALL")
		):
			assert old in edge_formatted
			pairs.append((language, edge_source, edge_formatted.replace(old, new), False))
	# 外側の真枝に含まれる偽枝も，外側の真枝を選んで照らす（整形仕様 2.1，12.1）
	nested: str = "int a[]={\n#if A\n#if B\n1\n#else\n2\n#endif\n#else\n3\n#endif\n};\n"
	# 独立した条件の真偽が異なる時だけ，３が重複又は脱落する
	separate: str = "int a[]={\n#if A\n1,\n#else\n2,\n#endif\n#if B\n3,\n#else\n4,\n#endif\n5};\n"
	for language in "c", "cpp":
		pairs.append((language, nested, nested.replace("a[]=", "a[] = "), True))
		pairs.append((language, nested, nested.replace("2", "9"), False))
		pairs.append((language, separate, separate.replace("3,", "").replace("1,", "1,3,"), False))
	# 条件コンパイルの枝が実引数・初期化子の要素だけを選ぶ並びは，枝を選んだ本文で照らして整形を認め，枝・条件・値・区切の変更を拒む（整形仕様 5.2）
	list_source: str = (
		"void f(void) {\n  g(1,\n#ifdef WIDE\n  size\n#else\n  2\n#endif\n  );\n}\nint  a[] = {1,\n#if B\n  3,\n#endif\n  4};\n"
	)
	list_formatted: str = (
		"void f(void) {\n\tg(\n\t\t1,\n\t\t#ifdef WIDE\n\t\tsize\n\t\t#else\n\t\t2\n\t\t#endif\n\t);\n}\n\nint a[] = {\n\t1,\n\t#if B\n\t3,\n\t#endif\n\t4\n};\n"
	)
	for language in "c", "cpp":
		pairs.append((language, list_source, list_formatted, True))
		for old, new in (
			("size\n\t\t#else\n\t\t2", "2\n\t\t#else\n\t\tsize"),
			("\t\tsize\n", ""),
			("#ifdef WIDE", "#ifndef WIDE"),
			("\t\t2\n", "\t\t3\n"),
			("\t3,\n\t#endif", "\t#endif\n\t3,"),
			("#if B", "#if C")
		):
			assert old in list_formatted
			pairs.append((language, list_source, list_formatted.replace(old, new), False))
	# 閉じない引用符の行を越えて後の関数・メソッドを取り込む回復でも，後の定義の整形を認め，保護する文と後の定義の改変を拒む（整形仕様 5.4，5.6）
	script_source: str = "function f() {\n  x  = 1;\n  y = 'a' 'p  q\n}\nfunction g() {\n  y  = 2;\n}\n"
	script_formatted: str = "function f() {\n\tx = 1;\n\ty = 'a' 'p  q\n}\n\n/**\n *\n */\nfunction g() {\n\ty = 2;\n\treturn;\n}\n"
	method_source: str = "class A {\n  f() {\n    x  = 1\n    y = 'a' 'p  q\n  }\n  g() {\n    y  = 2;\n  }\n}\n"
	method_formatted: str = (
		"class A {\n\tf() {\n\t\tx = 1;\n\t\ty = 'a' 'p  q\n\t}\n\n\t/**\n\t *\n\t */\n\tg() {\n\t\ty = 2;\n\t\treturn;\n\t}\n}\n"
	)
	for language in "javascript", "typescript":
		for original, formatted in (script_source, script_formatted), (method_source, method_formatted):
			pairs.extend(
				(language, original, candidate, should_match) for candidate, should_match in (
					(formatted, True),
					(formatted.replace("p  q", "p q"), False),
					(formatted.replace("'a' 'p", "'a'  'p"), False),
					(formatted.replace("y = 2", "y = 3"), False),
					(formatted.replace("x = 1", "x = 2"), False)
				)
			)
	# パーサーの回復が後の文を取り込むエラーの行と，保護する前処理の後のコメント等の正誤対（整形仕様 5.4）
	pairs.extend(
		[
			("cpp", "const char *a = R\\\n\"tag(A\n\"\nB)tag\";\n", "const char *a = R\"tag(A\n\"\nB)tag\";\n", True),
			("cpp", "const char *a = R\\\n\"tag(A\n\"\nB)tag\";\n", "const char *a = R\"tag(C\n\"\nB)tag\";\n", False),
			(
				"c",
				"int alpha;\n#define BETA \\ \\\n/* note */\nint gamma;\n",
				"int alpha;\n\n#define BETA \\ \\\n\n// note\nint gamma;\n",
				True
			),
			("c", "int alpha;\n#define BETA \\ \\\n/* note */\nint gamma;\n", "int alpha;\n\n#define BETA \\ \\\n\nint gamma;\n", False),
			(
				"c",
				"int alpha;\n#define BETA \\ \\\n/* note */\nint gamma;\n",
				"int alpha;\n\n#define BETA + \\\n\n// note\nint gamma;\n",
				False
			),
			(
				"c",
				"void constructor\nbeta(void)\n{\n\tcount = 1;\n}\nvoid beta(",
				"void constructor beta() {\n\tcount = 1;\n\treturn;\n}\n\nvoid beta(",
				True
			),
			(
				"c",
				"void constructor\nbeta(void)\n{\n\tcount = 1;\n}\nvoid beta(",
				"void constructor gamma() {\n\tcount = 1;\n\treturn;\n}\n\nvoid beta(",
				False
			),
			("css", "alpha{beta:gamma}\ndelta{width:0;height:1", "alpha {\n\tbeta: gamma;\n}\n\ndelta{width:0;height:1", True),
			("css", "alpha{beta:gamma}\ndelta{width:0;height:1", "alpha {\n\tbeta: gamma;\n}\n\ndelta{width:0;height:2", False),
			("css", "alpha{beta:gamma}\ndelta{width:0;height:1", "alpha {\n\tbeta: beta;\n}\n\ndelta{width:0;height:1", False),
			("css", "a{b/* c */\n:d/* e */}\ndelta{width:0;height:1", "a {\n\tb: d /* e */; /* c */\n}\n\ndelta{width:0;height:1", True),
			("css", "a{b:/* c */d/* e */}\ndelta{width:0;height:1", "a {\n\tb: /* e */ d /* c */;\n}\n\ndelta{width:0;height:1", False),
			("scss", ";alpha:=;-beta:;", ";alpha:=;\n\n-beta:;", True),
			("scss", ";alpha:=;-beta:;", ";alpha:=;\n\n-gamma:;", False),
			("ruby", "if a; x; else; c +; b; end\n", "if a then x else\n\tc +; b\nend\n", True),
			("ruby", "if a; x; else; c +; b; end\n", "if a then x else\n\tc + b\nend\n", False),
			("ruby", "if a; x; else; c +; b; end\n", "if a then z else\n\tc +; b\nend\n", False),
			(
				"swift",
				"func a() { b(; } ; g( 1 )\n\nfunc d() { e(; } \n  ;\nz( 2 )\n",
				"func a() { b(; }\n\ng(1)\n\nfunc d() { e(; }\n\nz(2)\n",
				True
			),
			(
				"swift",
				"func a() { b(; } ; g( 1 )\n\nfunc d() { e(; } \n  ;\nz( 2 )\n",
				"func a() { b(; }\n\ng(1)\n\nfunc d() { e(; }\n\nz(3)\n",
				False
			),
			(
				"swift",
				"func a() { b(; } ; g( 1 )\n\nfunc d() { e(; } \n  ;\nz( 2 )\n",
				"func d() { e(; }\n\ng(1)\n\nfunc a() { b(; }\n\nz(2)\n",
				False
			)
		]
	)
	# エラーの後の定義へ補うドキュメントと末尾の改行で回復の範囲が変わっても整形を認め，保護する字・後の定義・コメントの改変を拒む（整形仕様 2.3，5.4）
	for language, original, formatted, changes in (
		(
			"c",
			"*/\n// note\nvoid alpha(){}Beta(){}\n",
			"*/\n\n/**\n * note\n */\nvoid alpha() {}\n/**\n *\n */\nBeta() {}\n",
			(
				("*/\n\n", "*\n\n"),
				("alpha", "gamma"),
				("Beta", "beta"),
				(" * note", " *"),
				(" * note", " * notes"),
				("alpha() {}", "alpha() {} // gamma")
			)
		),
		(
			"c",
			"#ifdef A || B\nvoid f(int  t)\n{\n    g(t,\n#if V\n      3\n#endif\n      );\n}\n#endif\nvoid h(int  t)\n{\n#ifndef C.h\n    g(  t );\n#endif\n}\n",
			"#ifdef A || B\n\nvoid f(int t) {\n\tg(t,\n#if V\n      3\n#endif\n      );\n}\n\n#endif\n\nvoid h(int t) {\n\t#ifndef C.h\n\tg(t);\n\t#endif\n}\n",
			(
				("|| B", "|| C"),
				("#ifdef A || B", "#ifdef A"),
				("C.h", "D.h"),
				("\tg(t);\n", ""),
				("      3", "      4"),
				("      );", "\t);")
			)
		),
		(
			"cpp",
			"int  alpha;\nvoid beta(\n    int gamma,\n#pragma delta epsilon /* zeta */ \\\n    // eta\n    int theta\n);\n",
			"int alpha;\n\nvoid beta(\n\tint gamma,\n\t#pragma delta epsilon // zeta\n\t// eta\n\tint theta\n);\n",
			(
				("\t// eta\n", ""),
				(" // zeta", ""),
				("// zeta\n\t// eta", "// eta\n\t// zeta"),
				("delta epsilon", "epsilon delta"),
				("int theta", "int  theta"),
				("\tint gamma,\n", ""),
				("int alpha", "int alph")
			)
		),
		(
			"c",
			"/**\n  * @brief  Alpha.\n  * @note   Once.\n  * @retval None\n  */\nvoid f(void) {\n\t__IO uint32_t a = 0;\n\tg(a);\n}\n/**\n  * @brief  Beta.\n  * @note   Twice.\n  * @retval None\n  */\nvoid k(void) {\n\tg(a b);\n}\n",
			"/**\n * @brief Alpha\n * @retval None\n * @note Once\n */\nvoid f() {\n\t__IO uint32_t a = 0;\n\tg(a);\n\treturn;\n}\n\n/**\n * @brief Beta\n * @note Twice\n * @retval None\n */\nvoid k() {\n\tg(a b);\n}\n",
			((" * @note Once\n", ""), (" * @note Twice\n", ""), ("Once", "Twice"), ("Alpha", "Beta"), ("__IO uint32_t a", "uint32_t a"))
		),
		(
			"java",
			"class-\nint alpha(){}beta gamma();\n",
			"class-\n\n/**\n *\n * @return\n */\nint alpha() {}\nbeta gamma();\n",
			(("class-", "class -"), ("alpha", "delta"), ("gamma", "delta"), ("gamma();", "gamma(); // delta"))
		),
		("swift", "?\nlet alpha}0>0", "?\n\nlet alpha}0>0\n", (("}0>0", "} 0>0"), ("alpha", "beta"), ("0>0", "0>1"), ("?\n\n", ""))),
		(
			"swift",
			"// alpha\nclass Beta{var gamma = 1;var delta = 2}(func epsilon\n",
			"// alpha\nclass Beta {\n\tvar gamma = 1\n\tvar delta = 2\n}(func epsilon\n",
			(("// alpha\n", ""), ("\tvar delta = 2\n", ""), ("epsilon", "zeta"), ("}(func", "}\n(func"))
		),
		# 回復が読めない字の後ろに取り込んだ独立コメントは後続の定義の説明として整え，読めない字と同じ行の行末コメントは其の行に保つ（整形仕様 5.4, 8.1, 8.4.4, 8.5.3）
		(
			"swift",
			") // alpha\nfunc gamma(){}\n",
			") // alpha\n\n/**\n *\n */\nfunc gamma() {}\n",
			(
				(") // alpha\n\n/**\n *\n", ")\n\n/**\n * alpha\n"),
				(") // alpha\n", ")\n// alpha\n"),
				(") // alpha\n", "// alpha\n)\n"),
				(" // alpha", "")
			)
		),
		(
			"swift",
			") /* alpha */\nfunc gamma(){}\n",
			") // alpha\n\n/**\n *\n */\nfunc gamma() {}\n",
			((") // alpha\n\n/**\n *\n", ")\n\n/**\n * alpha\n"), (") // alpha\n", ")\n// alpha\n"), (" // alpha", ""))
		),
		(
			"swift",
			")\n// beta\nfunc gamma(){}\n",
			")\n\n/**\n * beta\n */\nfunc gamma() {}\n",
			((")\n\n/**\n * beta\n", ") // beta\n\n/**\n *\n"), (" * beta\n", " *\n"))
		),
		(
			"swift",
			") // alpha\n// beta\nfunc gamma(){}\nfunc delta(){}\n",
			") // alpha\n\n/**\n * beta\n */\nfunc gamma() {}\n\n/**\n *\n */\nfunc delta() {}\n",
			(
				(")", "]"),
				(") // alpha\n", "// alpha\n"),
				(" // alpha", ""),
				(" // alpha\n\n/**\n", "\n\n/**\n * alpha\n"),
				("\n\n/**\n * beta\n", " // beta\n\n/**\n *\n"),
				("alpha", "zeta"),
				(" * beta\n", " *\n"),
				(" * beta\n", " * zeta\n"),
				("/**\n * beta\n */\nfunc gamma() {}\n\n/**\n *\n */\n", "/**\n *\n */\nfunc gamma() {}\n\n/**\n * beta\n */\n"),
				("func gamma() {}\n", "")
			)
		),
		(
			"swift",
			"class A{\n#if\n#define B\n// c\nfunc d(){}\n#endif\n}\n",
			"class A {\n\t#if\n#define B\n\n\t/**\n\t * c\n\t */\n\tfunc d() {}\n\n\t#endif\n}\n",
			(
				("#define B", "#define E"),
				("#define B\n", ""),
				("\t * c\n", "\t *\n"),
				("\t * c\n", "\t * e\n"),
				("func d() {}", "func e() {}")
			)
		),
		(
			"swift",
			") // alpha\n) // beta\nfunc gamma(){}\n",
			") // alpha\n) // beta\n\n/**\n *\n */\nfunc gamma() {}\n",
			(
				(" // beta\n\n/**\n *\n", "\n\n/**\n * beta\n"),
				(" // beta", ""),
				(" // beta", "\n// beta"),
				(" // alpha", ""),
				(" // alpha", "\n// alpha"),
				("alpha", "zeta")
			)
		),
		# 閉じの波括弧を欠く定義がファイル全体の構文を失わせても，其の前の完全な項目は保護領域の外で整え，中身の変更・脱落・移動を拒む（整形仕様 5.4 の表の３行目）
		(
			"rust",
			"static  A: i32=1;\ntype  B=i32;\nmod  c;\nstruct  D{e:i32}\nfn f() {\n\tlet  g=1;\n\nfn h() {\n\tlet  i=2;\n}\n",
			"static A: i32 = 1;\n\ntype B = i32;\n\nmod c;\n\nstruct D { e: i32 }\n\nfn f() {\n\tlet  g=1;\n\nfn h() {\n\tlet  i=2;\n}\n",
			(
				("static A", "const A"),
				("A: i32 = 1", "A: i32 = 2"),
				("type B = i32", "type B = u32"),
				("mod c;", "mod j;"),
				("mod c;\n\n", ""),
				("e: i32", "e: u32"),
				("type B = i32;\n\nmod c;", "mod c;\n\ntype B = i32;"),
				("struct D { e: i32 }\n\nfn f() {\n", "fn f() {\nstruct D { e: i32 }\n"),
				("let  g=1", "let g = 1"),
				("let  i=2", "let  i=3"),
				("fn f() {\n", "")
			)
		),
		(
			"rust",
			"const  A: i32=1;\nfn b() {\n\tlet  c=1;\n",
			"const A: i32 = 1;\n\nfn b() {\n\tlet  c=1;\n",
			(("A: i32 = 1", "A: i32 = 2"), ("const A: i32 = 1;\n\n", ""), ("let  c=1", "let c = 1"))
		),
		(
			"java",
			"class  A{int b=1;}\nclass C {\nenum G { a, {\nif(f) {\n",
			"class A {\n\tint b = 1;\n}\n\nclass C {\nenum G { a, {\nif(f) {\n",
			(("b = 1", "b = 2"), ("int b", "long b"), ("class A {\n\tint b = 1;\n}\n\n", ""), ("class C {\nenum", "class C {\n\tenum"))
		),
		(
			"csharp",
			"using  A;\nclass  B{int c=1;}\nclass D {\nvoid E() {\nif(f) {\nif(f) {\n",
			"using A;\n\nclass B {\n\tint c = 1;\n}\n\nclass D {\nvoid E() {\nif(f) {\nif(f) {\n",
			(
				("using A", "using G"),
				("c = 1", "c = 2"),
				("class B", "class G"),
				("\tint c = 1;\n", ""),
				("void E() {\nif", "void E() {\n\tif")
			)
		),
		(
			"swift",
			"import  A\nlet  b=1\nclass  C{var d=1}\nfunc e() {\n\"x\n",
			"import A\n\nlet b = 1\n\nclass C {\n\tvar d = 1\n}\n\nfunc e() {\n\"x\n",
			(
				("import A", "import F"),
				("let b = 1", "var b = 1"),
				("let b = 1\n\n", ""),
				("d = 1", "d = 2"),
				("func e() {\n\"x", "func e() {\n\t\"x")
			)
		),
		# 制限付の予約語の後の改行は，次が読めない字でも文を終え，処理系の補う区切を明示して良い（ECMAScript の自動セミコロン挿入，整形仕様 5.4，6.2）
		(
			"javascript",
			"function f() {\n\tdo return/* a\nb */c while(d);\n}\n",
			"function f() {\n\tdo return; /* a\n\t * b */ c while(d);\n}\n",
			(
				("return; ", "; "),
				("return; ", "return;; "),
				(" /* a\n\t * b */", ""),
				("* b", "* e"),
				("c while", "while"),
				("c while", "e while"),
				("; /* a\n\t * b */ c", " c; /* a\n\t * b */")
			)
		),
		(
			"typescript",
			"while(a) {\n\tdo if(b) break\nc while(d);\n}\n",
			"while(a) {\n\tdo if(b) break;\n\tc while(d);\n}\n",
			(("break;\n", ";\n"), ("break;\n\tc", "break c;\n"), ("break;\n\tc", "break;\n\te"))
		),
		("javascript", "do g() c while(d);\ne( 1 );\n", "do g() c while(d);\n\ne(1);\n", (("g() c", "g(); c"), ("g() c", "g()\nc;"))),
		# 文字列化する実引数の対を成さない括弧は，後の宣言の括弧と対を成さない（整形仕様 5.4，5.6）
		*(
			(
				language,
				"#define TEXT(A) #A\nconst char *a=TEXT({ b);\nint  c=1;\nconst char *d=TEXT(e });\nint  f=2;\n",
				"#define TEXT(A) #A\n\nconst char *a = TEXT({ b);\nint c = 1;\nconst char *d = TEXT(e });\nint f = 2;\n",
				(
					("{ b", "b"),
					("{ b", "{ g"),
					("{ b", "{b"),
					("e }", "e"),
					("int c = 1;\n", ""),
					("int c = 1;", "int c = 2;"),
					("int f = 2;", "int g = 2;"),
					("TEXT(e });\nint f = 2;", "TEXT(e }); int f = 2;\nint f = 2;")
				)
			) for language in ("c", "cpp")
		),
		# 文字列化する実引数のコメントは値に入らず，引用符・指示と可変長の区切の後の空白は綴りの儘保つ（整形仕様 5.4，5.6）
		*(
			(
				language,
				"#define TEXT(A) #A\n#define LIST(...) #__VA_ARGS__\nconst char *a=TEXT(b { // alpha\n);\nconst char *c=TEXT(it's\n);\n"
				"const char *d=TEXT({\n#undef E\n);\nconst char *f=LIST(g,{);\nint  h=1;\n",
				"#define TEXT(A) #A\n#define LIST(...) #__VA_ARGS__\n\nconst char *a = TEXT(b {); // alpha\n\nconst char *c = TEXT(it's\n);\n\n"
				"const char *d = TEXT({\n#undef E\n);\n\nconst char *f = LIST(g,{);\nint h = 1;\n",
				(
					(" // alpha", ""),
					("// alpha", "// beta"),
					("b {", "b{"),
					("it's", "it 's"),
					("it's", "its"),
					("#undef E\n", ""),
					("#undef E", "#undef G"),
					("g,{", "g, {"),
					("h = 1", "h = 2")
				)
			) for language in ("c", "cpp")
		)
	):
		pairs.append((language, original, formatted, True))
		pairs.extend((language, original, formatted.replace(old, new), False) for old, new in changes)
	found: list[str] = []
	for lang, source, candidate, should_match in pairs:
		if lang not in keys and not (lang == "h" and ("c" in keys or "cpp" in keys)):
			continue
		# `.h` は C++ の文法で読む（整形仕様 3.1）
		ext: str = "cpp" if lang == "h" else LANGS.get(lang, (lang, lang))[1]
		before: list[Node] = parse_dump(dump_ast(source, ext), source)
		after: list[Node] = parse_dump(dump_ast(candidate, ext), candidate)
		problem: str
		reason: str
		problem, reason = partial_structure(lang, before, after)
		if (not problem and not reason) != should_match or not should_match and not problem:
			found.append("部分整形の保存条件: " + repr(source))
	if "python" not in keys:
		# 検査する言語の正誤対の食違の返戻
		return found
	text: str = "x=???\n"
	before = parse_dump(dump_ast(text, "py"), text)
	after = parse_dump(dump_ast(text, "py"), text)
	pending: list[Node] = list(after)
	while pending:
		node: Node = pending.pop()
		if node.type == "ERROR":
			node.start: int = node.start + 1
			break
		pending.extend(node.children)
	problem, reason = partial_structure("python", before, after)
	if problem or not reason:
		found.append("同じ原文の解析範囲の差を保持違反と区別出来ない")
	# 未確認と保持違反を区別した照合結果の返戻
	return found

def auxiliary_self_check(excluded: list[str]|None = None) -> list[str]:
	"""処理系の受理範囲と，未確認・不一致の判定を手書の正誤対で照合する
	正誤対数 F・解析比較費用 P に対して O(FP)
	引数：
		excluded: 補助解析を確認出来ない正誤対の記録先
	戻値：
		判定・診断の食違
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーの実行が失敗する場合
		ValueError: パーサーの出力が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 補助解析の正誤対の照合
	found: list[str] = []
	parser: AuxiliaryParser = AUXILIARY_PARSERS["swift"]
	source: str = "a + b * c"
	candidate: str = "(a + b) * c"
	before: list[Node] = parse_dump(dump_ast(source, "swift"), source)
	after: list[Node] = parse_dump(dump_ast(candidate, "swift"), candidate)
	valid: str = "(source_file \"<stdin>\" (integer_literal_expr value=\"1\"))"
	changed: str = "(source_file \"<stdin>\" (integer_literal_expr value=\"2\"))"
	invalid: str = "(source_file \"<stdin>\" (processed_init=error_expr))"
	cases: list[tuple[int, str, int, str, str]] = [
		(1, valid, 0, valid, UNCONFIRMED_AUXILIARY),
		(0, invalid, 0, valid, UNCONFIRMED_AUXILIARY),
		(0, "", 0, valid, UNCONFIRMED_AUXILIARY),
		(0, "(source_file", 0, valid, UNCONFIRMED_AUXILIARY),
		(0, valid, 1, valid, "構造差"),
		(0, valid, 0, invalid, "構造差"),
		(0, valid, 0, changed, "構造差"),
		(0, valid, 0, valid, "")
	]
	for banner, exit_code, expected in (
		("Apple Swift version 5.10 (swiftlang-5.10.0.13)", 0, False),
		("Apple Swift version 6.1.2", 0, True),
		("swift-driver version: 1.127.15 Apple Swift version 6.2.4", 0, True),
		("Apple Swift version 6.3.0", 0, False),
		("unknown", 0, False),
		("Apple Swift version 6.2.4", 1, False)
	):
		AuxiliaryParser.is_version_supported.cache_clear()
		with patch(__name__ + ".AuxiliaryParser.get_version", return_value=subprocess.CompletedProcess([], exit_code, banner, "")):
			if parser.is_version_supported() != expected:
				found.append("補助解析の版の確認範囲: " + banner)
	AuxiliaryParser.is_version_supported.cache_clear()
	with patch(__name__ + ".AuxiliaryParser.is_version_supported", return_value=False), patch(
		__name__ + ".AuxiliaryParser.get_identity",
		return_value="PATH swift -> /probe; version='5.10'"
	), patch(__name__ + ".AuxiliaryParser.parse") as unsupported_parse:
		if (
			not (result := classify("swift", before, after)).startswith(UNCONFIRMED_AUXILIARY_VERSION) or "5.10" not in result or
			unsupported_parse.called
		):
			found.append("未確認の版でダンプを比較した")
	# 処理系の無い環境では，パーサーの読みで構造の違う組は未確認とし，処理系の構造に依らず決まる移動・脱落・本文の改変は拒む（整形仕様 8.5.3，8.6）
	absent: AuxiliaryParser = AuxiliaryParser(
		("shavefmt-absent-auxiliary-probe", *parser.command[1:]),
		parser.normalize,
		parser.observation,
		parser.verified_versions
	)
	with patch.dict(AUXILIARY_PARSERS, {"swift": absent}):
		for label, source_text, candidate_text, expected in (
			("範囲演算子の後の文中コメントを文の始まりへ", "let c1 = a ..< /* c */ b\n", "let c1 = /* c */ a..<b\n", ""),
			("範囲演算子に接した文中コメントを文の始まりへ", "let c3 = a ..</* z */3\n", "let c3 = /* z */ a..<3\n", ""),
			("結合の違う式", "let c = a + b * d\n", "let c = (a + b) * d\n", UNCONFIRMED_AUXILIARY),
			("範囲演算子の後の文中コメントを次の文へ", "let c1 = a ..< /* c */ b\nlet d = 1\n", "let c1 = a..<b\nlet d = /* c */ 1\n", "コメント破壊"),
			# 入力のパーサーがコードの字として読んだコメントの在る入力でも，其の範囲がコメントかに依らず決まるエラー（他のコメントの脱落，本文の改変，除去，次の文への移動）は拒む
			(
				"コードの字として読んだコメントの在る入力の，独立コメントの脱落",
				"let c3 = a ..</* z */3\n// keep\nlet b = 3\n",
				"let c3 = /* z */ a..<3\nlet b = 3\n",
				"コメント破壊"
			),
			("コードの字として読んだコメントの本文を変えて文の始まりへ", "let c3 = a ..</* z */3\nlet b = 3\n", "let c3 = /* y */ a..<3\nlet b = 3\n", "コメント破壊"),
			("コードの字として読んだコメントの除去", "let c3 = a ..</* z */3\nlet b = 3\n", "let c3 = a..<3\nlet b = 3\n", "コメント破壊"),
			("コードの字として読んだコメントを次の文へ", "let c3 = a ..</* z */3\nlet b = 3\n", "let c3 = a..<3\nlet b = /* z */ 3\n", "コメント破壊")
		):
			absent_before: list[Node] = parse_dump(dump_ast(source_text, "swift"), source_text)
			absent_after: list[Node] = parse_dump(dump_ast(candidate_text, "swift"), candidate_text)
			if classify("swift", absent_before, absent_after).split(" — ", 1)[0] != expected:
				found.append("補助の処理系の無い環境の判定: " + label)
	# CI の参照名・判別子を残し，引用の有無と位置属性の各書式を照合する
	for first, second, expected in (
		("discriminator=0.$0@<stdin>:10:16", "discriminator=0.$0@<stdin>:26:12", ""),
		("discriminator=4.$0@<stdin>:72:18", "discriminator=4.$0@<stdin>:131:16", ""),
		("decl=\"main.f@<stdin>:1:2\"", "decl=\"main.f@<stdin>:3:4\"", ""),
		("decl=main.f@/tmp/input.src:1:2", "decl=main.f@/tmp/input.src:3:4", ""),
		("range=[<stdin>:1:2 - line:3:4]", "range=[<stdin>:5:6 - line:7:8]", ""),
		("source_range=[12:34]", "source_range=[56:78]", ""),
		("location=<stdin>:1:2", "location=<stdin>:3:4", ""),
		("byte_offset=12 column=2 line=1 source_offset=12", "byte_offset=34 column=4 line=3 source_offset=34", ""),
		("discriminator=0.$0@<stdin>:10:16", "discriminator=0.$1@<stdin>:26:12", "構造差"),
		("discriminator=0.$0@<stdin>:10:16", "discriminator=1.$0@<stdin>:26:12", "構造差"),
		("decl=\"main.f@<stdin>:1:2\"", "decl=\"main.g@<stdin>:3:4\"", "構造差"),
		("value=\"$0@<stdin>:1:2\"", "value=\"$0@<stdin>:3:4\"", "構造差"),
		("value=\"range=[<stdin>:1:2 - line:3:4]\"", "value=\"range=[<stdin>:5:6 - line:7:8]\"", "構造差"),
		("text=\"byte_offset=12 line=1\"", "text=\"byte_offset=34 line=3\"", "構造差")
	):
		head: str = "(source_file \"<stdin>\" (declref_expr type='<null>' decl=main. .top-level code.explicit closure "
		input_dump: str = head + first + " function_ref=unapplied))"
		output_dump: str = head + second + " function_ref=unapplied))"
		cases.append((0, input_dump, 0, output_dump, expected))
	cases.append((0, valid, 0, valid.replace("integer_literal_expr", "float_literal_expr"), "構造差"))
	# アドレスの綴りでなく，同じダンプ内の参照の関係と実際の値を照合する
	cases.extend(
		(0, f"(source_file (parameter {first}))", 0, f"(source_file (parameter {second}))", expected) for first, second, expected in (
			("'anonname=0x14b8431d8'", "'anonname=0x13c832a10'", ""),
			("owner=\"0x1234\"", "owner=\"0x5678\"", ""),
			("owner=0x1234 ref=0x1234", "owner=0x5678 ref=0x5678", ""),
			("owner=0x1234 ref=0x5678", "owner=0x9876 ref=0xABCD", ""),
			("owner=0x00AB ref=0Xab", "owner=0x1234 ref=0x1234", ""),
			("decl_context=0x1234 ref=<anonymous @ 0x1234>", "decl_context=0x5678 ref=<anonymous @ 0x5678>", ""),
			("decl=\"<anonymous @ 0x1234>\" ref=0x1234", "decl=\"<anonymous @ 0x5678>\" ref=0x5678", ""),
			("owner=0x1234 ref=0x1234", "owner=0x5678 ref=0x9876", "構造差"),
			("owner=0x1234 ref=0x5678", "owner=0x9876 ref=0x9876", "構造差"),
			("decl_context=0x1234 ref=<anonymous @ 0x1234>", "decl_context=0x5678 ref=<anonymous @ 0x9876>", "構造差"),
			("owner=0x0", "owner=0x1234", "構造差"),
			("'anonname=0x1234'", "'othername=0x5678'", "構造差"),
			("owner=0x1234 discriminator=1", "owner=0x5678 discriminator=2", "構造差"),
			("discriminator=0x1", "discriminator=0x2", "構造差"),
			("value=0x1234", "value=0x5678", "構造差"),
			("text=\"0x1234\"", "text=\"0x5678\"", "構造差"),
			("value=\"owner=0x1234\"", "value=\"owner=0x5678\"", "構造差"),
			("value=\"<anonymous @ 0x1234>\"", "value=\"<anonymous @ 0x5678>\"", "構造差"),
			("\"0x1234\"", "\"0x5678\"", "構造差"),
			("value=0x1p2", "value=0x1p3", "構造差")
		)
	)
	# 除去される括弧と並替前の宣言が，残る参照の番号をずらさない
	cases.append(
		(
			0,
			"(source_file (paren_expr owner=0x1234 (parameter owner=0x5678 ref=0x5678)))",
			0,
			"(source_file (parameter owner=0x9876 ref=0x9876))",
			""
		)
	)
	cases.append(
		(
			0,
			"(source_file (var_decl owner=0x1234) (parameter owner=0x5678 ref=0x1234))",
			0,
			"(source_file (parameter owner=0x9876 ref=0xABCD) (var_decl owner=0xABCD))",
			""
		)
	)
	cases.append((0, "(source_file (parameter value=\"address_0\"))", 0, "(source_file (parameter value=\"address_1\"))", "構造差"))
	# 属性付の型の閉記号を書かない処理系のダンプを，次のノードのインデントと終わりで閉じて読む
	attributed: str = (
		"(source_file\n  (typealias \"A\"\n    (type_repr=type_attributed attrs=\"@escaping \"\n      (type_function\n        (type_tuple)\n        (type_unqualified_ident id=\"B\")))"
	)
	cases.extend(
		(0, first, 0, second, expected) for first, second, expected in (
			(attributed + ")", attributed + "))", ""),
			(attributed, attributed + "))", UNCONFIRMED_AUXILIARY),
			(attributed + "\n  (typealias \"C\"))", attributed + ")\n  (typealias \"C\"))", ""),
			(attributed + "\n  (typealias \"C\"))", attributed + "\n    (typealias \"C\")))", "構造差"),
			(attributed + "\n  (typealias \"C\"))", attributed + "\n  (typealias \"D\"))", "構造差"),
			(attributed + ")", attributed.replace("escaping", "Sendable") + ")", "構造差")
		)
	)
	# 条件式は最低の優先順位の右結合で，選択肢の括弧の有無に依らず同じ構造と読む
	conditions: dict[str, str] = {
		name: "(<null expr>)" if not name else f"(unresolved_decl_ref_expr name=\"{name}\")" for name in
		("", "??", "a", "b", "c", "d", "e", "||")
	}
	choices: dict[str, str] = {
		name: f"(ternary_expr {conditions['']} {conditions[name]} {conditions['']})" for name in ("b", "c", "d")
	}
	sequence: str = "(source_file (sequence_expr "
	cases.extend(
		(0, sequence + first + "))", 0, sequence + second + "))", expected) for first, second, expected in (
			(
				" ".join((conditions["a"], choices["b"], conditions["c"], choices["d"], conditions["e"])),
				f"{conditions['a']} {choices['b']} (paren_expr (sequence_expr {conditions['c']} {choices['d']} {conditions['e']}))",
				""
			),
			(
				" ".join((conditions["a"], choices["b"], conditions["c"], choices["d"], conditions["e"])),
				f"(paren_expr (sequence_expr {conditions['a']} {choices['b']} {conditions['c']})) {choices['d']} {conditions['e']}",
				"構造差"
			),
			(
				" ".join((conditions["a"], choices["b"], conditions["c"], conditions["??"], conditions["d"])),
				f"{conditions['a']} {choices['b']} (paren_expr (sequence_expr {conditions['c']} {conditions['??']} {conditions['d']}))",
				""
			),
			(
				" ".join((conditions["a"], conditions["||"], conditions["b"], choices["c"], conditions["d"])),
				f"{conditions['a']} {conditions['||']} (paren_expr (sequence_expr {conditions['b']} {choices['c']} {conditions['d']}))",
				"構造差"
			),
			(" ".join((conditions["a"], choices["b"], conditions["c"])), " ".join((conditions["a"], choices["c"], conditions["b"])), "構造差")
		)
	)
	for input_exit, input_dump, output_exit, output_dump, expected in cases:
		results: list[subprocess.CompletedProcess[str]] = [
			subprocess.CompletedProcess([], input_exit, input_dump, "input diagnostic"),
			subprocess.CompletedProcess([], output_exit, output_dump, "output diagnostic")
		]
		AuxiliaryParser.get_structure.cache_clear()
		with patch(
			__name__ + ".AuxiliaryParser.parse",
			side_effect=lambda text: results[0] if text == source else results[1]
		) as parse_call, patch(
			__name__ + ".AuxiliaryParser.get_identity",
			return_value="PATH probe -> /probe; version='1'"
		), patch(__name__ + ".AuxiliaryParser.is_version_supported", return_value=True):
			result: str = classify("swift", before, after)
		if result.split(" — ", 1)[0] != expected:
			found.append(f"補助解析の分類: {input_exit}, {input_dump!r}, {output_exit}, {output_dump!r}: {result}")
		if expected == UNCONFIRMED_AUXILIARY and (
			not all(word in result for word in ("PATH", "version=", f"exit={input_exit}", "input diagnostic")) or
			any(call.args[0] != source for call in parse_call.call_args_list)
		):
			found.append("補助解析の未確認に環境と診断が無い")
	# 言語名に依らない入力の未受理と，候補を読まない事の確認
	AuxiliaryParser.get_structure.cache_clear()
	with patch(__name__ + ".AuxiliaryParser.is_version_supported", return_value=True), patch(
		__name__ + ".AuxiliaryParser.parse",
		return_value=None
	), patch(__name__ + ".AuxiliaryParser.get_identity", return_value="PATH probe: 未発見"):
		if not parser.compare(before, after).startswith(UNCONFIRMED_AUXILIARY):
			found.append("補助処理系の未発見が未確認でない")
	AuxiliaryParser.get_structure.cache_clear()
	# 文法のエラー領域を無視せず，公式の構文と独立した本文照合で確定する
	# 値を返さないアクセサー（`didSet` 等）と解体の本体の末尾の返戻の補完は関数と同じく照合し，値を返す取得の本体には認めない（整形仕様 6.6）
	for source, candidate, expected in (
		(
			"class Alpha {\n\tvar count: Int = 0 {\n\t\tdidSet {\n\t\t\tbeta()\n\t\t}\n\t}\n\tdeinit {\n\t\tgamma()\n\t}\n\tfunc delta(_ flag:Bool){if flag{print(1)} /* Boundary */ ;print(2)}\n}\n",
			"class Alpha {\n\tvar count: Int = 0 {\n\t\tdidSet {\n\t\t\tbeta()\n\t\t\treturn\n\t\t}\n\t}\n\tdeinit {\n\t\tgamma()\n\t\treturn\n\t}\n\tfunc delta(_ flag:Bool){/* Boundary */ if flag{print(1)}\nprint(2)\nreturn}\n}\n",
			True
		),
		(
			"class Alpha {\n\tvar count: Int = 0 {\n\t\tdidSet {\n\t\t\tbeta()\n\t\t}\n\t}\n\tdeinit {\n\t\tgamma()\n\t}\n\tfunc delta(_ flag:Bool){if flag{print(1)} /* Boundary */ ;print(2)}\n}\n",
			"class Alpha {\n\tvar count: Int = 0 {\n\t\tdidSet {\n\t\t\treturn\n\t\t\tbeta()\n\t\t}\n\t}\n\tdeinit {\n\t\tgamma()\n\t\treturn\n\t}\n\tfunc delta(_ flag:Bool){/* Boundary */ if flag{print(1)}\nprint(2)\nreturn}\n}\n",
			False
		),
		(
			"class Alpha {\n\tvar count: Int {\n\t\tget {\n\t\t\tbeta()\n\t\t}\n\t}\n\tfunc delta(_ flag:Bool){if flag{print(1)} /* Boundary */ ;print(2)}\n}\n",
			"class Alpha {\n\tvar count: Int {\n\t\tget {\n\t\t\tbeta()\n\t\t\treturn\n\t\t}\n\t}\n\tfunc delta(_ flag:Bool){/* Boundary */ if flag{print(1)}\nprint(2)\nreturn}\n}\n",
			False
		),
		(
			"func alpha(_ flag:Bool){if flag{print(1)} /* Boundary */ ;print(2)}",
			"func alpha(_ flag:Bool){/* Boundary */ if flag{print(1)}\nprint(2)\nreturn}",
			True
		),
		(
			"func alpha(_ flag:Bool){if flag{print(1)} /* Boundary */ ;print(2)}",
			"func alpha(_ flag:Bool){/* Boundary */ if flag{print(1);print(2)}\nreturn}",
			False
		)
	):
		before = parse_dump(dump_ast(source, "swift"), source)
		after = parse_dump(dump_ast(candidate, "swift"), candidate)
		if (
			(result := classify("swift", before, after)).startswith((UNCONFIRMED_AUXILIARY, UNCONFIRMED_AUXILIARY_VERSION)) and
			excluded is not None
		):
			excluded.append("Swift 文境界の正誤対: " + result)
		elif (not result) != expected:
			found.append("公式の構文で確定したコメント付の文境界の照合")
	# 正誤対の食違の返戻
	return found

def transform_context_self_check() -> list[str]:
	"""ネストした本体を辿り直さず，合法な返戻補完と末端の値の破壊を区別する
	最大ノード数 N・解析比較の費用 P に対して O(N+P)
	戻値：
		文脈の結果又は線形の訪問数を満たさない条件
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーの実行が失敗する場合
		ValueError: パーサーの出力が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 返戻の文脈と訪問数の照合
	found: list[str] = []
	previous: int = 0
	for size in 16, 32, 64, 128:
		head: str = "".join(f"function f{idx}(){{" for idx in range(size))
		source: str = head + "ping(1);" + "}" * size
		candidate: str = head + "ping(1);" + "return;}" * size
		before: list[Node] = parse_dump(dump_ast(source, "js"), source)
		after: list[Node] = parse_dump(dump_ast(candidate, "js"), candidate)
		roots: tuple[NormNode, ...] = tuple(part for root in before for part in normalize(root, "javascript"))
		index: TransformIndex = TransformIndex(roots)
		functions: list[NormNode] = [node for node in transform_nodes(roots) if node[0] == "function_declaration"]
		if any(transform_context("javascript", index, function, frozenset()) != ("void", frozenset()) for function in functions):
			found.append(f"ネストした通常関数の文脈: {size}")
		if index.visits > (size << 4) + 16 or previous and index.visits > previous << 1: # １層当り１６訪問と固定１６訪問の上界
			found.append(f"ネストした関数の訪問数が線形でない: {size}, {index.visits}")
		previous = index.visits
		changed: str = candidate.replace("ping(1)", "ping(2)")
		broken: list[Node] = parse_dump(dump_ast(changed, "js"), changed)
		if not is_structure_allowed("javascript", before, after) or is_structure_allowed("javascript", before, broken):
			found.append(f"ネストした関数の返戻補完又は値の保持: {size}")
	# Swift の仮引数の型の矢印・属性は関数自身の戻値・属性でなく，関数の戻値・属性は返戻の補完を止める（整形仕様 6.6）
	for source, candidate, expected in (
		("func alpha(beta: (Int) -> Bool) {\n\tgamma()\n}\n", "func alpha(beta: (Int) -> Bool) {\n\tgamma()\n\treturn\n}\n", True),
		(
			"class Alpha {\n\tinit(beta: @Sendable (Int) -> Void) {\n\t\tgamma()\n\t}\n}\n",
			"class Alpha {\n\tinit(beta: @Sendable (Int) -> Void) {\n\t\tgamma()\n\t\treturn\n\t}\n}\n",
			True
		),
		("func alpha(beta: Int) -> Int {\n\tgamma()\n}\n", "func alpha(beta: Int) -> Int {\n\tgamma()\n\treturn\n}\n", False),
		(
			"func alpha(beta: (Int) -> Bool) -> Int {\n\tgamma()\n}\n",
			"func alpha(beta: (Int) -> Bool) -> Int {\n\tgamma()\n\treturn\n}\n",
			False
		),
		(
			"@available(*, deprecated)\nfunc alpha(beta: Int) {\n\tgamma()\n}\n",
			"@available(*, deprecated)\nfunc alpha(beta: Int) {\n\tgamma()\n\treturn\n}\n",
			False
		)
	):
		before = parse_dump(dump_ast(source, "swift"), source)
		after = parse_dump(dump_ast(candidate, "swift"), candidate)
		if is_structure_allowed("swift", before, after) != expected:
			found.append("Swift の仮引数の型と返戻の補完: " + repr(source))
	# 文脈と独立した本体の照合結果の返戻
	return found

def range_update_self_check() -> list[str]:
	"""範囲 `for` の遮蔽を含む増減を，組込と多重定義の副作用から照合する
	固定数の入力の総長 B と解析比較の費用 P に対して O(B + P)
	戻値：
		型・スコープ・増減の選択に依る意味の差を見落とした条件
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーの実行が失敗する場合
		ValueError: パーサーの出力が不正な場合
		subprocess.TimeoutExpired: パーサーの実行時間の上限を超える場合
	"""
	# 増減の副作用と遮蔽の照合
	found: list[str] = []
	head: str = (
		"int Pre=0,Post=0;struct Counter{"
		"void operator++()const{++Pre;}void operator++(int)const{++Post;}"
		"void operator--()const{--Pre;}void operator--(int)const{--Post;}"
		"operator bool()const{return true;}};namespace Ns{Counter x;}"
	)
	cases: list[tuple[str, str, str, bool]] = []
	for declaration in "Counter &x", "auto &[x]", "auto &x":
		collection: str = "struct Row{Counter x;};Row xs[1];" if "[x]" in declaration else "Counter xs[1];"
		for initializer in ("", "int seed=0;") if declaration == "Counter &x" else ("",):
			for operator in ("++", "--") if declaration == "Counter &x" else ("++",):
				prefix: str = head + "void F(){int x=0;" + collection + "for(" + initializer + declaration + ":xs)"
				cases.append((f"{declaration}, {initializer!r}, {operator}", prefix + "x" + operator + ";}", prefix + operator + "x;}", False))
	for body, should_preserve in (
		("int xs[1]={0};for(int &x:xs)x++;", True),
		("int x=0;int xs[1]={0};for(int &x:xs)x++;", True),
		("Counter xs[1];for(Counter &x:xs)x++;", False),
		("int x=0;Counter value;{Counter &x=value;x++;}", False),
		("int x=0;{using Ns::x;x++;}", False),
		("int x=0;{using namespace Ns;x++;}", True),
		("int x=0;for(Counter x;true;){x++;break;}", False),
		("int x=0;if(Counter x=Counter())x++;", False),
		("int x=0;while(Counter x=Counter()){x++;break;}", False),
		("int x=0;try{throw Counter();}catch(Counter &x){x++;}", False),
		("int x=0;Counter xs[1];for(Counter &x:xs)x++;x++;", True)
	):
		source: str = head + "void F(){" + body + "}"
		before, _, after = source.rpartition("x++;")
		cases.append((body, source, before + "++x;" + after, should_preserve))
	for label, source, candidate, should_preserve in cases:
		before_roots: list[Node] = parse_dump(dump_ast(source, "cpp"), source)
		after_roots: list[Node] = parse_dump(dump_ast(candidate, "cpp"), candidate)
		if has_error(before_roots) or has_error(after_roots):
			found.append(f"範囲 for の自己検査の構文が不正：{label}")
		elif (not classify("cpp", before_roots, after_roots)) != should_preserve:
			found.append(f"増減の型又はスコープの判定が違う：{label}")
	# 独立した副作用とスコープの照合結果の返戻
	return found

def directive_string_self_check(keys: list[str]) -> list[str]:
	"""指示文の所属と厳格モードの有効性を，文字列の値から独立に照合する
	正誤対の数 F・１対の解析比較費用 P に対して O(FP)
	引数：
		keys: 検査する言語キー
	戻値：
		指示文の有効性又は通常の文字列の同値性を誤判定した条件
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーの実行が失敗する場合
		ValueError: パーサーの出力が不正な場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 指示文と文字列の保持条件の照合
	found: list[str] = []
	contexts: tuple[tuple[str, str], ...] = ("", "probe=1;"), ("function f(){", "probe=1;}")
	spellings: tuple[str, ...] = "\"use\\x20strict\"", "\"use\\u0020strict\"", "\"use str\\x69ct\""
	for key in "javascript", "html":
		if key not in keys:
			continue
		cases: list[tuple[str, str, bool]] = []
		for head, tail in contexts:
			for spelling in spellings if not head else spellings[:1]:
				before: str = head + spelling + ";" + tail
				after: str = head + "\"use strict\";" + tail
				cases.extend(((before, after, False), (after, before, False)))
		cases.extend(
			(before, after, True) for before, after in (
				("\"use strict\";", "'use strict';"),
				("\"use\\x20strict\";", "\"use\\u0020strict\";"),
				("const x=\"use\\x20strict\";", "const x=\"use strict\";"),
				("function f(){return \"use\\x20strict\";}", "function f(){return \"use strict\";}"),
				("0;\"use\\x20strict\";", "0;\"use strict\";"),
				("{\"use\\x20strict\";}", "{\"use strict\";}")
			)
		)
		cases.extend(
			(before, after, False) for before, after in (
				("(\"use strict\");", "\"use strict\";"),
				("(\"other\");\"use strict\";", "\"other\";\"use strict\";"),
				("function f(){(\"other\");\"use strict\";}", "function f(){\"other\";\"use strict\";}")
			)
		)
		for before, after, should_preserve in cases:
			if key == "html":
				before, after = "<script>" + before + "</script>", "<script>" + after + "</script>"
			before_roots: list[Node] = parse_dump(dump_ast(before, LANGS[key][1]), before)
			after_roots: list[Node] = parse_dump(dump_ast(after, LANGS[key][1]), after)
			if has_error(before_roots) or has_error(after_roots):
				found.append(f"{key}: 指示文の自己検査の構文が不正：{before!r}")
			elif (not classify(key, before_roots, after_roots)) != should_preserve:
				found.append(f"{key}: 指示文の所属又は有効性の判定が違う：{before!r} / {after!r}")
	# 指示文と通常の文字列を区別した照合結果の返戻
	return found

def swift_gap_observation_self_check() -> list[str]:
	"""原文を保った木からコメントのノードだけを除き，隙間の保持と消失の両方を照合する
	パーサーがコメントを正しく読める場合も，同じ欠落の状態を独立して作る
	木のノード数 N・原文の文字数 B・解析と照合の費用 P に対して O(N+B+P)
	戻値：
		保存と消失の判定が逆に為った場合の説明
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
		ValueError: パーサーの出力が不正な場合
		json.JSONDecodeError: ノードの値が有効な JSON でない場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 原文と，２行目のコメントだけを落とした候補
	source: str = "func alpha(){beta()\n// first\n// second\n#expect(alpha)\n}"
	missing: str = "func alpha(){beta()\n// first\n#expect(alpha)\n}"
	failures: list[str] = []
	candidate: str
	should_preserve: bool
	for candidate, should_preserve in (source, True), (missing, False):
		before: list[Node] = parse_dump(dump_ast(source, "swift"), source)
		pending: list[Node] = list(before)
		while pending:
			node: Node = pending.pop()
			# 共有する原文と位置を残し，コメントを解析結果の隙間へ移す
			node.children[:] = [child for child in node.children if not is_comment(child.type)]
			pending.extend(node.children)
		after: list[Node] = parse_dump(dump_ast(candidate, "swift"), candidate)
		if bool(classify("swift", before, after)) == should_preserve:
			failures.append("Swift 構文木に現れないコメント: 意味保存の判定が条文と違う")
	# 正誤対の照合結果の返戻
	return failures

def unseen_macro_self_check() -> list[str]:
	"""定義の見えない空のマクロを含む宣言で，正しい候補を認め，誤った候補を拒むかを返す
	正誤対の数 F・１対の最大解析比較費用 P に対して O(FP)
	戻値：
		条文から定めた判定と食い違う正誤対の一覧
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		ValueError: パーサーの出力が不正な場合
		json.JSONDecodeError: パーサーのノード値が有効な JSON でない場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 手書の正誤対の照合
	found: list[str] = []
	source: str = (
		"alpha static Type before(Type count);\nalpha beta(1) void mixed(int count);\nint alpha total;\nint items[3] alpha;\n"
		"void params(alpha Type count, int total);\nstruct beta(1) Called { int count; };\nint(alpha*pointer)(int count);\n"
		"Type *alpha result(Type count);\n"
	)
	cases: list[tuple[bool, str, str]] = [
		(True, "int(alpha*pointer)", "int (alpha *pointer)"),
		(False, "alpha static Type before", "static Type before"),
		(False, "struct beta(1) Called", "struct Called"),
		(False, "alpha beta(1) void", "beta(1) alpha void"),
		(False, "int alpha total", "alpha int total"),
		(False, "int items[3] alpha", "int alpha items[3]"),
		(False, "alpha beta(1) void", "alpha beta(2) void"),
		(False, "params(alpha Type count, int total)", "params(Type count, alpha int total)"),
		(False, "int alpha total;\nint items[3]", "int alpha total, items[3]"),
		(False, "int alpha total;", "int total;\nalpha;"),
		(False, "int(alpha*pointer)", "int(*alpha pointer)"),
		(False, "alpha static Type before(Type count);", "alpha static Type before(Type count)"),
		(False, "Type *alpha result", "Type alpha result")
	]
	UNSEEN_MACROS.update(("alpha", "beta()"))
	for is_same, old, new in cases:
		target: str = source.replace(old, new)
		problem: str = (
			"マクロの使用の変更" if
			empty_macro_places(source) != empty_macro_places(target) else
			classify("cpp", parse_dump(dump_ast(source, "cpp"), source), parse_dump(dump_ast(target, "cpp"), target))
		)
		if bool(problem) == is_same or target == source:
			found.append("定義の見えないマクロ: " + old + " → " + new + ": " + (problem or "差の見逃し"))
	UNSEEN_MACROS.clear()
	# 食い違う正誤対の返戻
	return found

def self_check(keys: list[str], excluded: list[str]|None = None) -> list[str]:
	"""手書の正誤対で意味比較ツールの誤検出と見逃を返す
	フォーマッターの出力を期待の根拠にしない
	正誤対の数 F・１対の最大解析比較費用 P に対して O(FP)
	引数：
		keys: 検査する言語キーの一覧
		excluded: 補助解析の未確認の格納先
	戻値：
		条文から定めた判定と食い違う正誤対の一覧
	送出例外：
		OSError: パーサーの起動が失敗する場合
		RuntimeError: パーサーが失敗する場合
		ValueError: パーサーの出力が不正な場合
		json.JSONDecodeError: パーサーのノード値が有効な JSON でない場合
		subprocess.TimeoutExpired: パーサーが制限時間内に完了しない場合
	"""
	# 許可した変換と禁止した意味差の独立した照合
	found: list[str] = dump_traversal_check() + deep_walk_check() if "javascript" in keys else []
	found.extend(documentation_self_check(keys))
	found.extend(auxiliary_self_check(excluded))
	found.extend(directive_string_self_check(keys))
	found.extend(encoding_comment_self_check(keys))
	if "swift" in keys:
		found.extend(swift_gap_observation_self_check())
	if "javascript" in keys:
		found.extend(transform_context_self_check())
	if "ruby" in keys:
		found.extend(ruby_spelling_self_check(excluded))
	found.extend(partial_self_check(keys))
	if set(keys) == set(LANGS):
		found.extend(json_self_check())
	if "cpp" in keys:
		found.extend(range_update_self_check())
	if "cpp" in keys or "c" in keys:
		found.extend(macro_cache_check())
		found.extend(unseen_macro_self_check())
		found.extend(dump_input_check())
	# 正誤対の照合で，位置を照らせなかったコメントを数える
	del UNCHECKED_POSITIONS[:]
	# 受理の対を持つ入力と，入力毎の構文のエラーの有無
	accepted: set[tuple[str, str]] = {(pair[0], pair[2]) for pair in SELF_CHECK_PAIRS if pair[4]}
	input_errors: dict[tuple[str, str], bool] = {}
	for key, label, src, candidate, should_preserve, *intents in SELF_CHECK_PAIRS:
		if key not in keys and not (key == "h" and ("c" in keys or "cpp" in keys)) and not (key == "erb" and "ruby" in keys):
			continue
		is_first: bool = (key, src) not in input_errors
		# 拒否の対だけを持つ入力は，入力の儘の候補を受理する事を照らし，候補の違いに依らない拒否を見付ける
		should_check_input: bool = is_first and (key, src) not in accepted
		if key == "erb":
			input_errors[key, src] = False
			if (not erb_problem(src, candidate)[0]) != should_preserve:
				found.append(f"{key} {label}: 意味保存の判定が条文と違う")
			if should_check_input and erb_problem(src, src)[0] not in ("", "入力の構文エラー"):
				found.append(f"{key} {label}: 入力の儘の候補を拒む")
			continue
		identity: tuple[str, str] = key, src
		if key == "javascript":
			src, candidate = classic_script_source(src), classic_script_source(candidate)
		before: list[Node] = parse_dump(dump_ast(src, parser_ext(key)), src)
		after: list[Node] = parse_dump(dump_ast(candidate, parser_ext(key)), candidate)
		# 入力がエラーを含む事を意図した対（エラーの在る定義のドキュメントの扱い，整形仕様 8.4.8）だけ，入力の構文のエラーを不正としない
		is_erroneous: bool = bool(intents) and intents[0]
		if is_first:
			# 構文のエラーは，照合と同じ読み（サーバー側のタグ，待機する正規表現，本文の NUL）の木で，入力毎に１度だけ判定する
			reading: list[Node] = awaited_regex_roots(key, css_reading_roots(key, nul_text_roots(key, before)))
			input_errors[identity] = has_error(repair_comparison_source(key, comparison_roots(key, reading)))
		has_input_error: bool = input_errors[identity]
		if should_check_input:
			problem: str = classify(key, *(parse_dump(dump_ast(src, parser_ext(key)), src) for _ in range(2)))
			if problem and not problem.startswith((UNCONFIRMED_AUXILIARY, UNCONFIRMED_AUXILIARY_VERSION)):
				found.append(f"{key} {label}: 入力の儘の候補を拒む：{problem}")
		if has_input_error and not is_erroneous:
			found.append(f"{key} {label}: 自己検査の入力が不正")
		elif is_erroneous and not has_input_error:
			found.append(f"{key} {label}: 誤りを含む事を意図した自己検査の入力に誤りが無い")
		else:
			result: str = classify(key, before, after)
			if result.startswith((UNCONFIRMED_AUXILIARY, UNCONFIRMED_AUXILIARY_VERSION)) and excluded is not None:
				excluded.append(f"{key} {label}: {result}")
				continue
			if (not result) != should_preserve:
				found.append(f"{key} {label}: 意味保存の判定が条文と違う")
	# 位置を照らせなかったコメントは，照合器の穴として数える（整形仕様 8.5.3，8.5.4）
	found.extend("位置を照らせないコメント: " + item for item in UNCHECKED_POSITIONS)
	# 自己検査の食違の返戻
	return found
