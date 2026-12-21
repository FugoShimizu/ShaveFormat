#! /usr/bin/env python3
# 式の右端の型の後の `<` の括弧の判定（整形仕様 6.4 の型と式の曖昧さ）を，型の種類の全数の表と照合する補助検査
# 表は文法の `node-types.json` が型の位置（`as` の右・型への変換の右・`new` の型）に許す型の種類を全て持ち，種類毎に括弧を保つか外すかを定める
# 保つ・外すは，処理系の有る言語 (TypeScript: `tsc`, C++: `clang++`) は括弧無の形が構文のエラーに為るかで，其れ以外は文法の定義 (`grammar.js`) で定めた
# 使方：`python3 tools/verify_type_tail_angle.py [フォーマッター] [--processors]`（`--processors` は `tsc`，`clang++` で表の処理系の行を確かめ直す）
from __future__ import annotations

import json
import os

from pathlib import Path

import subprocess
import sys
import tempfile

ROOT: Path = Path(__file__).resolve().parent.parent
VENDOR: Path = ROOT / "vendor"

# 言語毎の，型の位置の文法と試料の枠（`{type}` に型を入れ，括弧を保つなら出力に `{kept}` を含む）
FRAMES: dict[str, dict[str, str]] = {
	"typescript": {
		"node_types": "tree-sitter-typescript/typescript/src/node-types.json",
		"source":
		"declare let x: any, y: any;\ndeclare function g(): void;\ntype T = { k: number };\ntype A = number;\ntype B = number;\n"
		"type C = number;\nnamespace N { export type B = number; }\ninterface P<U> { v: U }\nexport let v = (x as {type}) < y;\n",
		"kept": "(x as ",
		"extension": "ts"
	},
	"cpp": {
		"node_types": "tree-sitter-cpp/src/node-types.json",
		"source": "struct S {};\nenum E { e0 };\nunion U { int a; };\nclass K {};\ntemplate<class Q> struct W {};\n"
		"namespace N { struct S {}; template<class Q> struct W {}; }\nint v;\nstruct H { using X = int; };\n"
		"template<class T> bool f(void *p) { return (new {type}) < p; }\ntemplate bool f<H>(void *);\n",
		"kept": "(new ",
		"extension": "cpp"
	},
	"rust": {
		"node_types": "tree-sitter-rust/src/node-types.json",
		"source": "fn f(x: u8, y: u32) -> bool {\n\t(x as {type}) < y\n}\n",
		"kept": "(x as ",
		"extension": "rs"
	},
	"csharp": {
		"node_types": "tree-sitter-c-sharp/src/node-types.json",
		"source": "class C {\n\tbool F(object x, int y) {\n\t\treturn (x as {type}) < y;\n\t}\n}\n",
		"kept": "(x as ",
		"extension": "cs"
	},
	"kotlin": {
		"node_types": "tree-sitter-kotlin/src/node-types.json",
		"source": "fun f(x: Any, y: Int) = (x as {type}) < y\n",
		"kept": "(x as ",
		"extension": "kt"
	},
	"swift": {
		"node_types": "tree-sitter-swift/src/node-types.json",
		"source": "let v = (x as {type}) < y\n",
		"kept": "(x as ",
		"extension": "swift"
	}
}

# 型の種類毎の試料と判定（言語，種類，試料の型，括弧を保つか，根拠）
# 根拠の `tsc`，`clang++` は括弧無の形 (`x as 型 < y`, `new 型 < p`) が構文のエラーに為るか（保つ）否か（外す），`grammar` は文法の定義に依る
# 処理系で外せる形でも，型の括弧を除く正規化の後に取り込まれる形と，名前の照会で型引数を読む形（C++ の名前）は保つ
# 型引数の判定は外す側でも，既存の他の括弧の規則が保つ行は根拠に其の旨を書き，処理系との照合から除く
TABLE: list[tuple[str, str, str, bool, str]] = [
	("typescript", "array_type", "string[]", False, "tsc"),
	("typescript", "conditional_type", "T extends A ? B : C", True, "tsc"),
	(
		"typescript",
		"conditional_type",
		"T extends A ? B : number",
		True,
		"tsc（型引数の判定は外す側で，型の中の `? :` を演算子と見る既存の右端の弱い演算子の規則が保ち，snap と同じ）"
	),
	("typescript", "constructor_type", "new () => T", True, "tsc"),
	("typescript", "function_type", "() => T", True, "tsc"),
	("typescript", "function_type", "() => void", False, "tsc"),
	("typescript", "generic_type", "P<number>", False, "tsc"),
	("typescript", "index_type_query", "keyof T", True, "tsc"),
	("typescript", "intersection_type", "A & B", True, "tsc"),
	("typescript", "literal_type", "\"a\"", False, "tsc"),
	("typescript", "literal_type", "-1", False, "tsc"),
	("typescript", "literal_type", "true", False, "tsc"),
	("typescript", "lookup_type", "T[\"k\"]", False, "tsc"),
	("typescript", "nested_type_identifier", "N.B", True, "tsc"),
	("typescript", "object_type", "{ a: 1 }", False, "tsc"),
	("typescript", "parenthesized_type", "(A)", True, "tsc（括弧無の tsc は正だが型の括弧を除くと `x as A < y` に為る）"),
	("typescript", "predefined_type", "number", False, "tsc"),
	("typescript", "readonly_type", "readonly string[]", False, "tsc"),
	("typescript", "readonly_type", "readonly T[]", False, "tsc"),
	("typescript", "template_literal_type", "`a${string}`", False, "tsc"),
	("typescript", "this_type", "this", False, "tsc"),
	("typescript", "tuple_type", "[A, B]", False, "tsc"),
	("typescript", "type_identifier", "T", True, "tsc"),
	("typescript", "type_query", "typeof g", True, "tsc"),
	("typescript", "type_query", "typeof g.h", True, "tsc"),
	("typescript", "type_query", "typeof this", True, "tsc"),
	("typescript", "type_query", "typeof import(\"./m\")", True, "tsc"),
	("typescript", "call_expression", "import(\"./m\")", True, "tsc"),
	("typescript", "member_expression", "import(\"./m\").X", True, "tsc"),
	("typescript", "union_type", "A | B", True, "tsc"),
	("typescript", "union_type", "A | number", True, "tsc（型引数の判定は外す側で，型の中の `|` を演算子と見る既存の右端の弱い演算子の規則が保ち，snap と同じ）"),
	("typescript", "const", "const", True, "tsc"),
	("cpp", "decltype", "decltype(v)", False, "clang++"),
	("cpp", "dependent_type", "typename T::X", True, "clang++"),
	("cpp", "enum_specifier", "enum E", False, "clang++"),
	("cpp", "class_specifier", "class K", True, "clang++"),
	("cpp", "primitive_type", "int", False, "clang++"),
	("cpp", "qualified_identifier", "N::S", True, "clang++（名前の照会で N::W 等は型引数を読む）"),
	("cpp", "qualified_identifier", "N::W<int>", False, "clang++"),
	("cpp", "sized_type_specifier", "unsigned int", False, "clang++"),
	("cpp", "sized_type_specifier", "long long", False, "clang++"),
	("cpp", "struct_specifier", "struct S", True, "clang++"),
	("cpp", "template_type", "W<int>", False, "clang++"),
	("cpp", "type_identifier", "T", True, "clang++（名前の照会で template の名前なら型引数を読む）"),
	("cpp", "union_specifier", "union U", True, "clang++"),
	("rust", "abstract_type", "impl Tr", True, "grammar（型の道は後の `<` を型引数と読む）"),
	("rust", "array_type", "[u8; 4]", False, "grammar（閉じの `]` の後は型引数を受けない）"),
	("rust", "dynamic_type", "dyn Tr", True, "grammar"),
	("rust", "function_type", "fn() -> u32", True, "grammar"),
	("rust", "generic_type", "Vec<u8>", True, "grammar（型引数の後の `<` の読みを文法から確かめれない）"),
	("rust", "never_type", "!", False, "grammar"),
	("rust", "pointer_type", "*const u8", True, "grammar"),
	("rust", "primitive_type", "u32", True, "grammar（基本型も型の道）"),
	("rust", "reference_type", "&u8", True, "grammar"),
	("rust", "scoped_type_identifier", "a::B", True, "grammar"),
	("rust", "tuple_type", "(u8, u8)", False, "grammar"),
	("rust", "type_identifier", "T", True, "grammar"),
	("rust", "unit_type", "()", False, "grammar"),
	("csharp", "alias_qualified_name", "global::A", True, "grammar"),
	("csharp", "array_type", "int[]", False, "grammar"),
	("csharp", "generic_name", "List<int>", True, "grammar（型引数の並びの後の `<` の読みを文法から確かめれない）"),
	("csharp", "identifier", "T", True, "grammar"),
	("csharp", "nullable_type", "int?", True, "grammar（型引数の判定は外す側で，`?` と条件の演算子の曖昧さを保つ既存の規則が保ち，snap と同じ）"),
	("csharp", "predefined_type", "int", False, "grammar（予約語の型は型引数を受けない）"),
	("csharp", "qualified_name", "A.B", True, "grammar"),
	("csharp", "tuple_type", "(int, int)", False, "grammar"),
	("kotlin", "function_type", "() -> Int", True, "grammar"),
	("kotlin", "not_nullable_type", "T & Any", True, "grammar"),
	("kotlin", "nullable_type", "Int?", False, "grammar"),
	("kotlin", "parenthesized_type", "(Int)", True, "grammar（型の括弧を除くと名前に為る）"),
	("kotlin", "user_type", "Int", True, "grammar"),
	("swift", "array_type", "[Int]", False, "grammar"),
	("swift", "dictionary_type", "[Int: Int]", True, "grammar（型引数の判定は外す側で，型への変換を開き直す既存の規則が保ち，snap と同じ）"),
	("swift", "existential_type", "any P", True, "grammar"),
	("swift", "function_type", "() -> Int", True, "grammar"),
	("swift", "metatype", "Int.Type", False, "grammar（`.Type`・`.Protocol` の語の後は型引数を受けない）"),
	("swift", "opaque_type", "some P", True, "grammar"),
	("swift", "optional_type", "Int?", True, "grammar（型引数の判定は外す側で，型への変換を開き直す既存の規則が保ち，snap と同じ）"),
	("swift", "protocol_composition_type", "P & Q", True, "grammar"),
	("swift", "tuple_type", "(Int, Int)", False, "grammar"),
	("swift", "user_type", "Int", True, "grammar")
]

# 型の位置に文法が許すが，其の位置で式の型として書けない（入力が常にエラー）又は他の種類の別名に為る種類と理由
EXCLUDED: dict[str, dict[str, str]] = {
	"typescript": {
		"existential_type": "Flow の `*` で TypeScript の式の型に書けない",
		"flow_maybe_type": "Flow の `?T` で TypeScript の式の型に書けない",
		"infer_type": "条件型の制約の中だけに書ける"
	},
	"cpp": { "placeholder_type_specifier": "`new auto` は初期化子を要し，型で終わらない", "splice_type_specifier": "C++26 の反映で処理系が未対応" },
	"rust": {
		"bounded_type": "`as` の右に括弧無の `+` の境界を書けない（`+` は二項の演算子と読む）",
		"macro_invocation": "展開前の綴りの型で，種類を文法から決めれない（保つ）",
		"metavariable": "マクロの定義の中だけに書ける",
		"removed_trait_bound": "境界の中だけに書ける"
	},
	"csharp": {
		"function_pointer_type": "`as` の右に書けない（参照型でない）",
		"implicit_type": "`var` は宣言の型だけに書ける",
		"pointer_type": "`as` の右に書けない（参照型でない）",
		"ref_type": "`as` の右に書けない",
		"scoped_type": "`scoped` は仮引数・ローカル変数の型だけに書ける"
	},
	"swift": {
		"bracket_qualified_type": "文法の内部の種類で単独の型に書けない",
		"suppressed_constraint": "制約の中だけに書ける",
		"type_modifiers": "属性の並びで型の種類でない",
		"type_pack_expansion": "パックの展開の中だけに書ける",
		"type_parameter_pack": "型の仮引数の宣言の中だけに書ける"
	},
	"kotlin": {}
}

def type_kinds(lang: str) -> set[str]:
	"""文法の `node-types.json` から，型の位置に置ける型の種類を上位の種類を展開して返す
	`node-types.json` の項目数 N に対して O(N)
	引数：
		lang: 言語キー
	戻値：
		型の種類の名前の集合
	"""
	# 種類の表と，型の位置の種類の取得
	entries: list[dict] = json.loads((VENDOR / FRAMES[lang]["node_types"]).read_text())
	table: dict[str, dict] = { entry["type"]: entry for entry in entries if entry.get("named") }
	position: dict[str, tuple[str, str|None]] = {
		"typescript": ("as_expression", None),
		"cpp": ("new_expression", "type"),
		"rust": ("type_cast_expression", "type"),
		"csharp": ("as_expression", "right"),
		"kotlin": ("as_expression", None),
		"swift": ("as_expression", "type")
	}
	owner, field = position[lang]
	entry: dict = table[owner]
	pending: list[str] = [
		item["type"] for item in (entry["fields"][field] if field else entry.get("children", {}))["types"] if item["named"]
	]
	found: set[str] = set()
	while pending:
		name: str = pending.pop()
		if name in found or name in ("expression", "_expression") or lang == "kotlin" and not name.endswith("type"):
			continue
		if name in table and table[name].get("subtypes"):
			pending.extend(item["type"] for item in table[name]["subtypes"] if item["named"])
			continue
		found.add(name)
	# 種類の集合の返戻
	return found

def format_source(binary: str, lang: str, source: str) -> tuple[int, str, str]:
	"""フォーマッターで試料を整形する
	フォーマッターの実行時間 T に対して O(T)
	引数：
		binary: フォーマッターの実行ファイル
		lang: 言語キー
		source: 試料
	戻値：
		終了状態・標準出力・標準エラー
	"""
	# 標準入力の整形（Windows の文字列の入出力は LF を CRLF へ変える為，バイト列で渡す）
	result: subprocess.CompletedProcess[bytes] = (
		subprocess.run([binary, "--stdin", "--lang", lang, "--no-lint"], input=source.encode(), capture_output=True, timeout=60)
	)
	# 終了状態・標準出力・標準エラーの返戻
	return result.returncode, result.stdout.decode(), result.stderr.decode()

def processor_says_absorbed(lang: str, type_text: str) -> bool|None:
	"""処理系で括弧無の形が構文のエラーに為るかを確かめる
	処理系の実行時間 T に対して O(T)
	引数：
		lang: 言語キー
		type_text: 試料の型
	戻値：
		エラーなら真，正なら偽，処理系が無ければ `None`
	"""
	# 括弧を外した試料の処理系での確かめ
	frame: dict[str, str] = FRAMES[lang]
	source: str = frame["source"].replace("{type}", type_text)
	source = source.replace("(x as " + type_text + ") < y", "x as " + type_text + " < y").replace(
		"(new " + type_text + ") < p",
		"new " + type_text + " < p"
	)
	with tempfile.TemporaryDirectory() as directory:
		path: Path = Path(directory) / ("sample." + frame["extension"])
		path.write_text(source)
		if lang == "typescript":
			(Path(directory) / "m.ts").write_text("export type X = number;\nexport const v = 1;\n")
			result: subprocess.CompletedProcess[str] = (
				subprocess.run(["tsc", "--noEmit", "--skipLibCheck", "--module", "esnext", str(path)], capture_output=True, text=True)
			)
			# TS1xxx の構文のエラーの有無の返戻
			return any("error TS1" in line for line in result.stdout.splitlines())
		if lang == "cpp":
			result: subprocess.CompletedProcess[str] = (
				subprocess.run(["clang++", "-std=c++20", "-fsyntax-only", "-fno-blocks", str(path)], capture_output=True, text=True)
			)
			# エラーの有無の返戻
			return "error:" in result.stderr
	# 処理系の無い言語の返戻
	return None

def main() -> int:
	"""表の網羅と，フォーマッターの判定・処理系の判定の一致を確かめる
	表の行数 R とフォーマッターの実行時間 T に対して O(RT)
	戻値：
		不一致が無ければ０
	"""
	# 引数の読取
	arguments: list[str] = [item for item in sys.argv[1:] if not item.startswith("--")]
	binary: str = arguments[0] if arguments else str(ROOT / "build/shavefmt")
	use_processors: bool = "--processors" in sys.argv
	problems: list[str] = []
	# 種類の網羅
	for lang in FRAMES:
		listed: set[str] = { kind for key, kind, _, _, _ in TABLE if key == lang } | set(EXCLUDED[lang])
		for kind in sorted(type_kinds(lang) - listed):
			problems.append(f"{lang}: 表に無い型の種類 {kind}")
	# 行毎のフォーマッターと処理系の判定
	for lang, kind, type_text, should_keep, basis in TABLE:
		frame: dict[str, str] = FRAMES[lang]
		status, output, errors = format_source(binary, lang, frame["source"].replace("{type}", type_text))
		if status or "[skip]" in errors or "formatting is partial" in errors:
			problems.append(f"{lang} {kind} `{type_text}`: 試料を整形出来ない（{errors.strip()[:120]}）")
			continue
		is_kept: bool = frame["kept"] in output
		if is_kept != should_keep:
			problems.append(f"{lang} {kind} `{type_text}`: 表は{'保つ' if should_keep else '外す'}，フォーマッターは{'保つ' if is_kept else '外す'}")
		if (
			use_processors and basis.startswith(("tsc", "clang++")) and "括弧無" not in basis and "名前の照会" not in basis and "既存" not in basis
		):
			absorbed: bool|None = processor_says_absorbed(lang, type_text)
			if absorbed is not None and absorbed != should_keep:
				problems.append(f"{lang} {kind} `{type_text}`: 表は{'保つ' if should_keep else '外す'}，処理系は{'取り込む' if absorbed else '取り込まない'}")
	for problem in problems:
		print("FAIL type tail angle: " + problem, file=sys.stderr)
	print(f"type tail angle: {len(TABLE)} rows, {len(problems)} failed")
	# 不一致の有無の返戻
	return 1 if problems else 0

if __name__ == "__main__":
	sys.exit(main())
