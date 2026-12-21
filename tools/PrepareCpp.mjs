import {
	ExtendCastOperands,
	ExtendControlLabels,
	ExtendDirectiveStringArguments,
	ExtendDirectiveTails,
	ExtendPreprocFunctionBodies,
	ExtendUnnamedBitfields
} from "./CFamilyGrammar.mjs";

import { AssertGrammarShape } from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパスと元の明示的実体化の規則
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));

ExtendCastOperands(Grammar);
ExtendControlLabels(Grammar);
ExtendDirectiveStringArguments(Grammar);
ExtendDirectiveTails(Grammar);

// 関数の定義の本体の位置に，クラスの中のメンバー関数の定義と同じ `= default;`・`= delete;` を加える（名前空間の有効範囲の `void f() = delete;` 等）
// 予約語の `default` を初期化子・代入の右辺の名前と読む誤読 (`int f() = default;`, `K::K() = default;`) を，既定の定義の節の読みへ訂正する
AssertGrammarShape(
	Grammar.rules.function_definition,
	{
		type: "SEQ",
		members: [
			{ type: "CHOICE" },
			{ type: "SYMBOL", name: "_declaration_specifiers" },
			{ type: "CHOICE" },
			{ type: "FIELD", name: "declarator" },
			{ type: "FIELD", name: "body", content: { type: "CHOICE" } }
		]
	},
	"grammar.rules.function_definition"
);

AssertGrammarShape(
	Grammar.rules.inline_method_definition,
	{
		type: "SEQ",
		members: [
			{ type: "SYMBOL", name: "_declaration_specifiers" },
			{ type: "FIELD", name: "declarator" },
			{
				type: "CHOICE",
				members: [
					{ type: "FIELD", name: "body" },
					{ type: "SYMBOL", name: "default_method_clause" },
					{ type: "SYMBOL", name: "delete_method_clause" },
					{ type: "SYMBOL", name: "pure_virtual_clause" }
				]
			}
		]
	},
	"grammar.rules.inline_method_definition"
);

// 変換関数の定義の本体の位置にも，クラスの中のメンバー関数の定義と同じ `= default;`・`= delete;` を加える (`K::operator int() = delete;`)
AssertGrammarShape(
	Grammar.rules.operator_cast_definition,
	{
		type: "SEQ",
		members: [
			{ type: "REPEAT", content: { type: "SYMBOL", name: "_constructor_specifiers" } },
			{ type: "FIELD", name: "declarator" },
			{ type: "FIELD", name: "body", content: { type: "CHOICE" } }
		]
	},
	"grammar.rules.operator_cast_definition"
);

const Clauses = Grammar.rules.inline_method_definition.members[2].members.slice(1, 3);

Grammar.rules.operator_cast_definition.members[2] =
{ type: "CHOICE", members: [Grammar.rules.operator_cast_definition.members[2], ...Clauses] };

// 定義と式文の両方に読める形 (`K::K() = default;`) は，既定の定義の節の読みを採る
AssertGrammarShape(
	Grammar.rules.default_method_clause,
	{
		type: "SEQ",
		members: [{ type: "STRING", value: "=" }, { type: "STRING", value: "default" }, { type: "STRING", value: ";" }]
	},
	"grammar.rules.default_method_clause"
);

Grammar.rules.default_method_clause = { type: "PREC_DYNAMIC", value: 1, content: Grammar.rules.default_method_clause };

// 削除の節の理由の文字列 (`= delete("reason");`) を，括弧の式を被演算子とする `delete` 式でなく削除の節の一部として読む
AssertGrammarShape(
	Grammar.rules.delete_method_clause,
	{ type: "SEQ", members: [{ type: "STRING", value: "=" }, { type: "STRING", value: "delete" }, { type: "STRING", value: ";" }] },
	"grammar.rules.delete_method_clause"
);

AssertGrammarShape(Grammar.rules._string, { type: "CHOICE" }, "grammar.rules._string");

const Deletion = Grammar.rules.delete_method_clause.members;

Grammar.rules.delete_method_clause = {
	type: "PREC",
	value: 1,
	content: {
		type: "SEQ",
		members: [
			...Deletion.slice(0, 2),
			{
				type: "CHOICE",
				members: [
					{ type: "SEQ", members: [{ type: "STRING", value: "(" }, { type: "SYMBOL", name: "_string" }, { type: "STRING", value: ")" }] },
					{ type: "BLANK" }
				]
			},
			Deletion[2]
		]
	}
};

// 条件付前処理の各枝の先頭には，C++ の構文が関数の宣言子の後に置ける物を置く
// 定義に為る物は関数の本体（初期化子の並びと本体，関数の `try` ブロックを含む）と既定・削除の節，宣言に為る物は `;`・純粋仮想の節・初期化子とする
// 本体の前には仮想指定子・`requires` 節・契約の指定 (`override {}`, `requires true;`, `pre(x > 0) {}`) を置ける
AssertGrammarShape(
	Grammar.rules.constructor_or_destructor_definition,
	{
		type: "SEQ",
		members: [
			{ type: "REPEAT" },
			{ type: "FIELD", name: "declarator" },
			{
				type: "CHOICE",
				members: [
					{
						type: "SEQ",
						members: [{ type: "CHOICE" }, { type: "FIELD", name: "body", content: { type: "SYMBOL", name: "compound_statement" } }]
					},
					{ type: "ALIAS", content: { type: "SYMBOL", name: "constructor_try_statement" }, value: "try_statement" },
					{ type: "SYMBOL", name: "default_method_clause" },
					{ type: "SYMBOL", name: "delete_method_clause" },
					{ type: "SYMBOL", name: "pure_virtual_clause" }
				]
			}
		]
	},
	"grammar.rules.constructor_or_destructor_definition"
);

AssertGrammarShape(
	Grammar.rules._function_postfix,
	{ type: "PREC_RIGHT", content: { type: "CHOICE" } },
	"grammar.rules._function_postfix"
);

const [Initialized, FunctionTry] = Grammar.rules.constructor_or_destructor_definition.members[2].members;

// 契約の指定 (`pre(x > 0)`, `post(r: r > 0)`) は，元の文法に無い構文の為に名前付の規則を加え，枝の先頭の前の指定として読む
Grammar.rules.function_contract_specifier = {
	type: "SEQ",
	members: [
		{ type: "CHOICE", members: [{ type: "STRING", value: "pre" }, { type: "STRING", value: "post" }] },
		{ type: "REPEAT", content: { type: "SYMBOL", name: "attribute_declaration" } },
		{ type: "STRING", value: "(" },
		{
			type: "CHOICE",
			members: [
				{
					type: "SEQ",
					members: [{ type: "FIELD", name: "result", content: { type: "SYMBOL", name: "identifier" } }, { type: "STRING", value: ":" }]
				},
				{ type: "BLANK" }
			]
		},
		{ type: "FIELD", name: "condition", content: { type: "SYMBOL", name: "expression" } },
		{ type: "STRING", value: ")" }
	]
};

// 枝の先頭の初期化子 (`= 1;`) は，元の文法に枝の先頭の位置の規則が無い為に名前付の規則を加え，節と同じく１つの構文として読む
Grammar.rules.initializer_clause = {
	type: "SEQ",
	members: [
		{ type: "STRING", value: "=" },
		{ type: "FIELD", name: "value", content: { type: "SYMBOL", name: "expression" } },
		{ type: "STRING", value: ";" }
	]
};

const Contracts = { type: "SYMBOL", name: "function_contract_specifier" };

const Prefix = {
	type: "CHOICE",
	members: [
		{ type: "SEQ", members: [{ type: "SYMBOL", name: "_function_postfix" }, { type: "REPEAT", content: Contracts }] },
		{ type: "REPEAT1", content: Contracts }
	]
};

ExtendPreprocFunctionBodies(
	Grammar,
	["constructor_or_destructor_definition", "function_definition", "inline_method_definition", "operator_cast_definition"],
	{
		constructor_or_destructor_definition: "declaration",
		function_definition: "declaration",
		inline_method_definition: "field_declaration",
		operator_cast_definition: "declaration"
	},
	{
		Definition: [{ ...Initialized, members: [Initialized.members[0], Initialized.members[1].content] }, FunctionTry, ...Clauses],
		Declaration: [{ type: "SYMBOL", name: "initializer_clause" }],
		Prefix
	}
);

// 名前空間の有効範囲の関数の定義にも，関数の宣言子と其れを内側に持つ宣言子の後の `= default;`・`= delete;` を読む
// 予約語の `default` を初期化子・代入の右辺の名前と読む誤読 (`int f() = default;`, `K::K() = default;`) を，既定の定義の節の読みへ訂正する
const [, Plain] = Grammar.rules.function_definition.members;
const Declarator = Plain.members.findIndex(Part => Part.type === "FIELD" && Part.name === "declarator");

Grammar.rules.function_definition.members.push(
	{ type: "SEQ", members: [...Plain.members.slice(0, Declarator + 1), { type: "CHOICE", members: Clauses }] }
);

// 名前の無い列挙型にも名前付と同じ基底の型の指定を許し，名前が必須の `enum class` と本体の無い宣言へは広げない
AssertGrammarShape(
	Grammar.rules.enum_specifier,
	{
		type: "PREC_RIGHT",
		value: 0,
		content: {
			type: "SEQ",
			members: [
				{ type: "STRING", value: "enum" },
				{ type: "CHOICE", members: [{ type: "CHOICE" }, { type: "BLANK" }] },
				{
					type: "CHOICE",
					members: [
						{
							type: "SEQ",
							members: [
								{ type: "FIELD", name: "name" },
								{ type: "CHOICE", members: [{ type: "SYMBOL", name: "_enum_base_clause" }, { type: "BLANK" }] },
								{ type: "CHOICE" }
							]
						},
						{ type: "FIELD", name: "body", content: { type: "SYMBOL", name: "enumerator_list" } }
					]
				},
				{ type: "CHOICE", members: [{ type: "SYMBOL", name: "attribute_specifier" }, { type: "BLANK" }] }
			]
		}
	},
	"grammar.rules.enum_specifier"
);

const Enumeration = Grammar.rules.enum_specifier.content;
const Heads = Enumeration.members[2].members;

Grammar.rules.enum_specifier.content = {
	type: "CHOICE",
	members: [
		Enumeration,
		{ type: "SEQ", members: [Enumeration.members[0], Heads[0].members[1].members[0], Heads[1], Enumeration.members[3]] }
	]
};

// C++ が上書きしたフィールドの並びにも，C と同じ無名の幅指定を加える
AssertGrammarShape(
	Grammar.rules.field_declaration,
	{
		type: "SEQ",
		members: [
			{ type: "SYMBOL", name: "_declaration_specifiers" },
			{ type: "CHOICE", members: [{ type: "SEQ" }, { type: "BLANK" }] },
			{ type: "CHOICE", members: [{ type: "SYMBOL", name: "attribute_specifier" }, { type: "BLANK" }] },
			{ type: "STRING", value: ";" }
		]
	},
	"grammar.rules.field_declaration"
);

// 型指定の右結合で後続の属性を先に共有指定へ吸収せず，フィールドだけ両方の読みを残す
AssertGrammarShape(
	Grammar.rules._declaration_specifiers,
	{
		type: "PREC_RIGHT",
		value: 0,
		content: {
			type: "SEQ",
			members: [
				{ type: "REPEAT", content: { type: "SYMBOL", name: "_declaration_modifiers" } },
				{ type: "FIELD", name: "type", content: { type: "SYMBOL", name: "type_specifier" } },
				{ type: "REPEAT", content: { type: "SYMBOL", name: "_declaration_modifiers" } }
			]
		}
	},
	"grammar.rules._declaration_specifiers"
);

// 共有指定の後置属性だけを劣後させ，属性の個数で名前付宣言子の優先を覆さない
AssertGrammarShape(
	Grammar.rules._declaration_modifiers,
	{
		type: "CHOICE",
		members: [
			{
				type: "CHOICE",
				members: [
					{ type: "SYMBOL", name: "storage_class_specifier" },
					{ type: "SYMBOL", name: "type_qualifier" },
					{ type: "SYMBOL", name: "attribute_specifier" },
					{ type: "SYMBOL", name: "attribute_declaration" },
					{ type: "SYMBOL", name: "ms_declspec_modifier" }
				]
			},
			{ type: "STRING", value: "virtual" }
		]
	},
	"grammar.rules._declaration_modifiers"
);

const Modifiers = Grammar.rules._declaration_modifiers;

const OrdinaryModifiers = {
	type: "CHOICE",
	members: [...Modifiers.members[0].members.filter(Modifier => Modifier.name !== "attribute_declaration"), Modifiers.members[1]]
};

Grammar.rules._field_declaration_specifiers = {
	type: "CHOICE",
	members: [
		{ type: "SEQ", members: Grammar.rules._declaration_specifiers.content.members.slice(0, 2) },
		{ type: "SEQ", members: [{ type: "SYMBOL", name: "_field_declaration_specifiers" }, OrdinaryModifiers] },
		{
			type: "PREC_DYNAMIC",
			value: -1,
			content: {
				type: "SEQ",
				members: [{ type: "SYMBOL", name: "_field_declaration_specifiers" }, { type: "SYMBOL", name: "attribute_declaration" }]
			}
		}
	]
};

// 通常の宣言は元の指定子を保ち，属性付の無名フィールドで始まる枝だけ指定子の読みを分ける
ExtendUnnamedBitfields(Grammar, Grammar.rules.field_declaration.members[1].members[0], true);

const Fields = Grammar.rules.field_declaration.members;
const List = Fields[1].members[0];
const Attributed = List.members[0].members[2];

Grammar.rules.field_declaration = {
	type: "CHOICE",
	members: [
		Grammar.rules.field_declaration,
		{
			type: "SEQ",
			members: [{ type: "SYMBOL", name: "_field_declaration_specifiers" }, Attributed, List.members[1], ...Fields.slice(2)]
		}
	]
};

Grammar.conflicts.push(
	["_declaration_specifiers", "_field_declaration_specifiers"],
	["_field_declaration_specifiers", "_unnamed_bitfield_declarator"]
);

// 文法の更新で編集の前提が変わった場合は，生成前に失敗させる
AssertGrammarShape(
	Grammar,
	{
		name: "cpp",
		rules: {
			template_instantiation: {
				type: "PREC",
				value: 1,
				content: {
					type: "SEQ",
					members: [
						{ type: "CHOICE", members: [{ type: "STRING", value: "extern" }, { type: "BLANK" }] },
						{ type: "STRING", value: "template" },
						{ type: "CHOICE", members: [{ type: "SYMBOL", name: "_declaration_specifiers" }, { type: "BLANK" }] },
						{ type: "FIELD", name: "declarator", content: { type: "SYMBOL", name: "_declarator" } },
						{ type: "STRING", value: ";" }
					]
				}
			}
		}
	},
	"grammar"
);

// 本体や属性を持つクラス定義へ受理範囲を広げず，既存の指定子ノードと名前の役割へ読む
const Specifiers = (
	() => {
		// クラス指定子の既存の構造の検査と専用規則の追加
		const Result = [];
		for(const [Name, Keyword] of [["class_specifier", "class"], ["struct_specifier", "struct"], ["union_specifier", "union"]]) {
			AssertGrammarShape(
				Grammar.rules[Name],
				{ type: "SEQ", members: [{ type: "STRING", value: Keyword }, { type: "SYMBOL", name: "_class_declaration" }] },
				`grammar.rules.${Name}`
			);
		}
		for(const Name of ["class_specifier", "struct_specifier", "union_specifier"]) {
			const RuleName = "_explicit_" + Name;
			Grammar.rules[RuleName] = {
				type: "SEQ",
				members: [Grammar.rules[Name].members[0], { type: "FIELD", name: "name", content: { type: "SYMBOL", name: "_class_name" } }]
			};
			Result.push({ type: "ALIAS", content: { type: "SYMBOL", name: RuleName }, named: true, value: Name });
		}
		// 明示的実体化の指定子の返戻
		return Result;
	}
)();

// 宣言子の無い枝は型の指定子だけとし，関数・変数の元の枝は其の儘残す
const Members = Grammar.rules.template_instantiation.content.members;

Members.splice(
	2,
	2,
	{
		type: "CHOICE",
		members: [
			{ type: "SEQ", members: Members.slice(2, 4) },
			{ type: "FIELD", name: "type", content: { type: "CHOICE", members: Specifiers } }
		]
	}
);

// 代入を左辺に持つカンマ式も，丸括弧の中で通常の式と同じ構造へ読む
AssertGrammarShape(
	Grammar.rules.parenthesized_expression,
	{ type: "CHOICE", members: [{ type: "SEQ" }, { type: "SEQ" }] },
	"grammar.rules.parenthesized_expression"
);

Grammar.rules._assignment_comma_expression = {
	type: "SEQ",
	members: [
		{
			type: "FIELD",
			name: "left",
			content:
			{ type: "ALIAS", content: { type: "SYMBOL", name: "_assignment_expression_lhs" }, named: true, value: "assignment_expression" }
		},
		{ type: "STRING", value: "," },
		{
			type: "FIELD",
			name: "right",
			content: { type: "CHOICE", members: [{ type: "SYMBOL", name: "expression" }, { type: "SYMBOL", name: "comma_expression" }] }
		}
	]
};

Grammar.rules.parenthesized_expression.members[0].members[1].members.push(
	{ type: "ALIAS", content: { type: "SYMBOL", name: "_assignment_comma_expression" }, named: true, value: "comma_expression" }
);

// メンバーへのポインターの `->*` を，元の文法が `.*` を読むのと同じ `field_expression` の演算子として読む
AssertGrammarShape(
	Grammar.rules.field_expression,
	{
		type: "SEQ",
		members: [
			{
				type: "PREC",
				value: 16,
				content: {
					type: "SEQ",
					members: [
						{ type: "FIELD", name: "argument" },
						{
							type: "FIELD",
							name: "operator",
							content:
							{ type: "CHOICE", members: [{ type: "STRING", value: "." }, { type: "STRING", value: ".*" }, { type: "STRING", value: "->" }] }
						}
					]
				}
			},
			{ type: "FIELD", name: "field" }
		]
	},
	"grammar.rules.field_expression"
);

Grammar.rules.field_expression.members[0].content.members[1].content.members.push({ type: "STRING", value: "->*" });
// 演算子関数の名前（`operator[]` 等）を，修飾の無い名前の式として読む
AssertGrammarShape(Grammar.rules._expression_not_binary, { type: "CHOICE" }, "grammar.rules._expression_not_binary");
AssertGrammarShape(Grammar.rules.operator_name, { type: "PREC", value: 1 }, "grammar.rules.operator_name");
Grammar.rules._expression_not_binary.members.push({ type: "SYMBOL", name: "operator_name" });

// `throw` 式を，代入式と同じ優先順位で式の位置に読む
// 文の位置の `throw` は，元の `throw_statement` の `;` を先に読む
AssertGrammarShape(
	Grammar.rules.throw_statement,
	{
		type: "SEQ",
		members: [
			{ type: "STRING", value: "throw" },
			{ type: "CHOICE", members: [{ type: "SYMBOL", name: "expression" }, { type: "BLANK" }] },
			{ type: "STRING", value: ";" }
		]
	},
	"grammar.rules.throw_statement"
);

AssertGrammarShape(
	Grammar.rules.assignment_expression,
	{ type: "PREC_RIGHT", value: -2 },
	"grammar.rules.assignment_expression"
);

Grammar.rules._throw_expression = {
	type: "PREC_RIGHT",
	value: Grammar.rules.assignment_expression.value,
	content: { type: "SEQ", members: Grammar.rules.throw_statement.members.slice(0, 2) }
};

Grammar.rules._expression_not_binary.members.push(
	{ type: "ALIAS", content: { type: "SYMBOL", name: "_throw_expression" }, named: true, value: "throw_expression" }
);

// `co_return` の値も `return` と同じくカンマ式を受ける (`co_return a, b;`)
AssertGrammarShape(
	Grammar.rules.co_return_statement,
	{
		type: "SEQ",
		members: [
			{ type: "STRING", value: "co_return" },
			{ type: "CHOICE", members: [{ type: "SYMBOL", name: "expression" }, { type: "BLANK" }] },
			{ type: "STRING", value: ";" }
		]
	},
	"grammar.rules.co_return_statement"
);

Grammar.rules.co_return_statement.members[1].members[0] =
{ type: "CHOICE", members: [{ type: "SYMBOL", name: "expression" }, { type: "SYMBOL", name: "comma_expression" }] };

// 拡張した文法の出力
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");
