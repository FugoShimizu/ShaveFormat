import {
	ExtendJsxString,
	ExtendJsxText,
	ExtendTaggedTemplate,
	GetScannerEdits,
	MarkDeclarationWords
} from "./EcmaScriptGrammar.mjs";

import { AssertGrammarShape, ReadSharedScanner } from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法とスキャナーの入力・生成先
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));

ExtendJsxText(Grammar);
ExtendJsxString(Grammar);
ExtendTaggedTemplate(Grammar);

MarkDeclarationWords(
	Grammar,
	[
		"lexical_declaration",
		"method_definition",
		"public_field_definition",
		"method_signature",
		"abstract_method_signature",
		"property_signature"
	]
);

// 文法の更新で編集の前提が変われば，生成前に拒否する
AssertGrammarShape(Grammar.rules._reserved_identifier, { type: "CHOICE" }, "grammar.rules._reserved_identifier");

AssertGrammarShape(
	Grammar.rules.pattern,
	{
		type: "PREC_DYNAMIC",
		value: -1,
		content: { type: "CHOICE", members: [{ type: "SYMBOL", name: "_lhs_expression" }, { type: "SYMBOL", name: "rest_pattern" }] }
	},
	"grammar.rules.pattern"
);

AssertGrammarShape(
	Grammar.rules.rest_pattern,
	{
		type: "PREC_RIGHT",
		value: 0,
		content: { type: "SEQ", members: [{ type: "STRING", value: "..." }, { type: "SYMBOL", name: "_lhs_expression" }] }
	},
	"grammar.rules.rest_pattern"
);

AssertGrammarShape(
	Grammar.rules.class_body,
	{
		type: "SEQ",
		members: [
			{ type: "STRING", value: "{" },
			{
				type: "REPEAT",
				content: {
					type: "CHOICE",
					members: [
						{ type: "SEQ" },
						{ type: "SEQ" },
						{ type: "SYMBOL", name: "class_static_block" },
						{ type: "SEQ" },
						{ type: "STRING", value: ";" }
					]
				}
			},
			{ type: "STRING", value: "}" }
		]
	},
	"grammar.rules.class_body"
);

const Members = Grammar.rules.class_body.members[1].content.members;

AssertGrammarShape(
	Members[3], // メソッドのシグネチャと公開フィールドの宣言
	{
		type: "SEQ",
		members: [
			{
				type: "CHOICE",
				members: [
					{ type: "SYMBOL", name: "abstract_method_signature" },
					{ type: "SYMBOL", name: "index_signature" },
					{ type: "SYMBOL", name: "method_signature" },
					{ type: "SYMBOL", name: "public_field_definition" }
				]
			},
			{ type: "CHOICE", members: [{ type: "SYMBOL", name: "_semicolon" }, { type: "STRING", value: "," }] }
		]
	},
	"grammar.rules.class_body.members.1.content.members.3"
);

AssertGrammarShape(
	Grammar.externals,
	[
		{ type: "SYMBOL", name: "_automatic_semicolon" },
		{ type: "SYMBOL", name: "_template_chars" },
		{ type: "SYMBOL", name: "_ternary_qmark" },
		{ type: "SYMBOL", name: "html_comment" },
		{ type: "STRING", value: "||" },
		{ type: "SYMBOL", name: "escape_sequence" },
		{ type: "SYMBOL", name: "regex_pattern" },
		{ type: "SYMBOL", name: "jsx_text" },
		{ type: "SYMBOL", name: "_function_signature_automatic_semicolon" },
		{ type: "SYMBOL", name: "__error_recovery" },
		{ type: "SYMBOL", name: "html_character_reference" },
		{ type: "SYMBOL", name: "_declaration_word_end" },
		{ type: "STRING", value: "in" }
	],
	"grammar.externals"
);

// 識別子の枝も残し，演算子・修飾語の読みは既存の文脈の判定へ渡す
Grammar.rules._reserved_identifier.members.push(
	{ type: "STRING", value: "abstract" },
	{ type: "STRING", value: "accessor" },
	{ type: "STRING", value: "using" }
);

// `using` の接頭辞は識別子の束縛だけに付け，通常の左辺の添字・呼出と競合させない
AssertGrammarShape(
	Grammar.rules.assignment_expression,
	{
		type: "PREC_RIGHT",
		value: "assign",
		content: {
			type: "SEQ",
			members: [
				{ type: "CHOICE", members: [{ type: "STRING", value: "using" }, { type: "BLANK" }] },
				{
					type: "FIELD",
					name: "left",
					content:
					{ type: "CHOICE", members: [{ type: "SYMBOL", name: "parenthesized_expression" }, { type: "SYMBOL", name: "_lhs_expression" }] }
				},
				{ type: "STRING", value: "=" },
				{ type: "FIELD", name: "right", content: { type: "SYMBOL", name: "expression" } }
			]
		}
	},
	"grammar.rules.assignment_expression"
);

const Assignment = Grammar.rules.assignment_expression.content.members;

Assignment.splice(
	0,
	2,
	{
		type: "CHOICE",
		members: [
			Assignment[1],
			{
				type: "SEQ",
				members: [{ type: "STRING", value: "using" }, { type: "FIELD", name: "left", content: { type: "SYMBOL", name: "identifier" } }]
			}
		]
	}
);

const AwaitName = { type: "ALIAS", content: { type: "STRING", value: "await" }, named: true, value: "identifier" };

Grammar.rules.pattern.content.members.push(AwaitName);

// 残余の束縛も，通常の左辺の読みを残して同じ識別子を受け入れる
Grammar.rules.rest_pattern.content.members[1] =
{ type: "CHOICE", members: [Grammar.rules.rest_pattern.content.members[1], AwaitName] };

// メソッドの名前から仮引数への継続だけを，型やシグネチャの文境界と分ける
Members[3].members[0].members.pop();

Members.push(
	{
		type: "SEQ",
		members: [
			{ type: "SYMBOL", name: "public_field_definition" },
			{
				type: "CHOICE",
				members:
				[{ type: "SYMBOL", name: "_class_field_automatic_semicolon" }, { type: "STRING", value: "," }, { type: "STRING", value: ";" }]
			}
		]
	}
);

// 元の外部トークンのインデックスを保持して末尾へ追加する
Grammar.externals.push({ type: "SYMBOL", name: "_class_field_automatic_semicolon" });

// フィールド専用の文境界で曖昧性が消える為，既存の競合の指定を除く
const ClassConflict = Grammar.conflicts.findIndex(
	Conflict => Conflict.length == 2 && Conflict[0] === "class_static_block" && Conflict[1] === "_property_name"
);

if(ClassConflict < 0) throw new Error("Grammar shape mismatch at class member conflict");

Grammar.conflicts.splice(ClassConflict, 1);

// 型問合せの `import` だけを通常の呼出と共に残し，後続の型引数の区切で読みを確定する
AssertGrammarShape(
	Grammar.rules._type_query_call_expression,
	{
		type: "SEQ",
		members: [
			{
				type: "FIELD",
				name: "function",
				content: {
					type: "CHOICE",
					members: [
						{ type: "SYMBOL", name: "import" },
						{ type: "SYMBOL", name: "identifier" },
						{ type: "ALIAS", content: { type: "SYMBOL", name: "_type_query_member_expression" }, named: true, value: "member_expression" },
						{
							type: "ALIAS",
							content: { type: "SYMBOL", name: "_type_query_subscript_expression" },
							named: true,
							value: "subscript_expression"
						}
					]
				}
			},
			{ type: "FIELD", name: "arguments", content: { type: "SYMBOL", name: "arguments" } }
		]
	},
	"grammar.rules._type_query_call_expression"
);

const ImportCall = structuredClone(Grammar.rules._type_query_call_expression);

ImportCall.members[0].content = Grammar.rules._type_query_call_expression.members[0].content.members[0];

if(Grammar.rules._import_type_query_call_expression !== undefined) {
	throw new Error("Grammar shape mismatch at import type query call");
}

// 動的 `import` の任意の式を型と読まない様，文字列と型の属性の構文に限定する
const ImportArgs = "_import_type_query_arguments";
const ImportOptions = "_import_type_query_options";
const ImportOption = "_import_type_query_option";
const ImportAttributes = "_import_type_query_attributes";
const ImportAttribute = "_import_type_query_attribute";

for(const Name of [ImportArgs, ImportAttribute, ImportAttributes, ImportOption, ImportOptions]) {
	if(Grammar.rules[Name] !== undefined) throw new Error("Grammar shape mismatch at " + Name);
}

ImportCall.members[1].content =
{ type: "ALIAS", content: { type: "SYMBOL", name: ImportArgs }, named: true, value: "arguments" };

Grammar.rules[ImportArgs] = {
	type: "SEQ",
	members: [
		{ type: "STRING", value: "(" },
		{ type: "SYMBOL", name: "string" },
		{
			type: "CHOICE",
			members: [
				{
					type: "SEQ",
					members: [
						{ type: "STRING", value: "," },
						{ type: "ALIAS", content: { type: "SYMBOL", name: ImportOptions }, named: true, value: "object" }
					]
				},
				{ type: "BLANK" }
			]
		},
		{ type: "STRING", value: ")" }
	]
};

Grammar.rules[ImportOptions] = {
	type: "SEQ",
	members: [
		{ type: "STRING", value: "{" },
		{ type: "ALIAS", content: { type: "SYMBOL", name: ImportOption }, named: true, value: "pair" },
		{ type: "CHOICE", members: [{ type: "STRING", value: "," }, { type: "BLANK" }] },
		{ type: "STRING", value: "}" }
	]
};

Grammar.rules[ImportOption] = {
	type: "SEQ",
	members: [
		{
			type: "FIELD",
			name: "key",
			content: {
				type: "ALIAS",
				content: { type: "CHOICE", members: [{ type: "STRING", value: "assert" }, { type: "STRING", value: "with" }] },
				named: true,
				value: "property_identifier"
			}
		},
		{ type: "STRING", value: ":" },
		{
			type: "FIELD",
			name: "value",
			content: { type: "ALIAS", content: { type: "SYMBOL", name: ImportAttributes }, named: true, value: "object" }
		}
	]
};

AssertGrammarShape(Grammar.rules._property_name, { type: "CHOICE" }, "grammar.rules._property_name");

AssertGrammarShape(
	Grammar.rules._property_name.members[0],
	{
		type: "ALIAS",
		content:
		{ type: "CHOICE", members: [{ type: "SYMBOL", name: "identifier" }, { type: "SYMBOL", name: "_reserved_identifier" }] },
		named: true,
		value: "property_identifier"
	},
	"grammar.rules._property_name.members.0"
);

const AttributePair = { type: "ALIAS", content: { type: "SYMBOL", name: ImportAttribute }, named: true, value: "pair" };

Grammar.rules[ImportAttributes] = {
	type: "SEQ",
	members: [
		{ type: "STRING", value: "{" },
		{
			type: "CHOICE",
			members: [
				{
					type: "SEQ",
					members: [
						AttributePair,
						{ type: "REPEAT", content: { type: "SEQ", members: [{ type: "STRING", value: "," }, AttributePair] } },
						{ type: "CHOICE", members: [{ type: "STRING", value: "," }, { type: "BLANK" }] }
					]
				},
				{ type: "BLANK" }
			]
		},
		{ type: "STRING", value: "}" }
	]
};

Grammar.rules[ImportAttribute] = {
	type: "SEQ",
	members: [
		{
			type: "FIELD",
			name: "key",
			content: { type: "CHOICE", members: [Grammar.rules._property_name.members[0], { type: "SYMBOL", name: "string" }] }
		},
		{ type: "STRING", value: ":" },
		{ type: "FIELD", name: "value", content: { type: "SYMBOL", name: "expression" } }
	]
};

Grammar.rules._import_type_query_call_expression = ImportCall;

const ImportQuery = {
	type: "ALIAS",
	content: { type: "SYMBOL", name: "_import_type_query_call_expression" },
	named: true,
	value: "call_expression"
};

AssertGrammarShape(
	Grammar.rules.type_query,
	{ type: "PREC_RIGHT", content: { type: "SEQ", members: [{ type: "STRING", value: "typeof" }, { type: "CHOICE" }] } },
	"grammar.rules.type_query"
);

Grammar.rules.type_query.content.members[1].members.push(ImportQuery);

// 型問合せの参照先を値の呼出へ流さず，`import` から始まる参照だけを別の枝で読む
const ImportReferences = [
	ImportQuery,
	{
		type: "ALIAS",
		content: { type: "SYMBOL", name: "_import_type_query_member_expression" },
		named: true,
		value: "member_expression"
	},
	{
		type: "ALIAS",
		content: { type: "SYMBOL", name: "_import_type_query_subscript_expression" },
		named: true,
		value: "subscript_expression"
	}
];

for(
	const [Name, Field] of [
		["_type_query_instantiation_expression", "function"],
		["_type_query_member_expression", "object"],
		["_type_query_subscript_expression", "object"]
	]
) {
	AssertGrammarShape(Grammar.rules[Name], { type: "SEQ" }, "grammar.rules." + Name);
	AssertGrammarShape(
		Grammar.rules[Name].members[0],
		{ type: "FIELD", name: Field, content: { type: "CHOICE" } },
		"grammar.rules." + Name + ".members.0"
	);
	const Extended = "_import" + Name;
	if(Grammar.rules[Extended] !== undefined) throw new Error("Grammar shape mismatch at " + Extended);
	Grammar.rules[Extended] = structuredClone(Grammar.rules[Name]);
	Grammar.rules[Extended].members[0].content.members = ImportReferences;
	// `import` 型の修飾へオプショナルチェーンを取り込まず，値の参照の読みを保つ
	if(Name === "_type_query_member_expression") {
		AssertGrammarShape(
			Grammar.rules[Name].members[1],
			{ type: "CHOICE", members: [{ type: "STRING", value: "." }, { type: "STRING", value: "?." }] },
			"grammar.rules." + Name + ".members.1"
		);
		Grammar.rules[Extended].members[1] = { type: "STRING", value: "." };
	} else if(Name === "_type_query_subscript_expression") {
		AssertGrammarShape(
			Grammar.rules[Name].members[1],
			{ type: "CHOICE", members: [{ type: "STRING", value: "?." }, { type: "BLANK" }] },
			"grammar.rules." + Name + ".members.1"
		);
		Grammar.rules[Extended].members[1] = { type: "BLANK" };
	}
	Grammar.rules.type_query.content.members[1].members.push(
		{ type: "ALIAS", content: { type: "SYMBOL", name: Extended }, named: true, value: Name.slice("_type_query_".length) }
	);
	Grammar.precedences.push([{ type: "SYMBOL", name: Extended }, { type: "SYMBOL", name: Name }]);
}

// 従来と同じ木を作る型問合せの間では，限定した枝を先に採る
// 値の呼出との読み分けだけは後続の区切迄残す
Grammar.precedences.push(
	[{ type: "SYMBOL", name: "_import_type_query_call_expression" }, { type: "SYMBOL", name: "_type_query_call_expression" }]
);

Grammar.conflicts.push(["primary_expression", ImportArgs]);

// テンプレートリテラル型の本文のエスケープは，値のテンプレート文字列と同じトークンで読む
AssertGrammarShape(
	Grammar.rules.template_literal_type,
	{
		type: "SEQ",
		members: [
			{ type: "STRING", value: "`" },
			{
				type: "REPEAT",
				content: {
					type: "CHOICE",
					members: [
						{ type: "ALIAS", content: { type: "SYMBOL", name: "_template_chars" }, named: true, value: "string_fragment" },
						{ type: "SYMBOL", name: "template_type" }
					]
				}
			},
			{ type: "STRING", value: "`" }
		]
	},
	"grammar.rules.template_literal_type"
);

AssertGrammarShape(Grammar.rules.escape_sequence, { type: "IMMEDIATE_TOKEN" }, "grammar.rules.escape_sequence");
Grammar.rules.template_literal_type.members[1].content.members.push({ type: "SYMBOL", name: "escape_sequence" });

// タグ付テンプレートの型引数 (`` tag<T>`x` ``) を，通常の呼出と同じフィールドで読む
AssertGrammarShape(
	Grammar.rules.call_expression,
	{
		type: "CHOICE",
		members: [
			{
				type: "PREC",
				value: "call",
				content: {
					type: "SEQ",
					members: [
						{ type: "FIELD", name: "function" },
						{
							type: "FIELD",
							name: "type_arguments",
							content: { type: "CHOICE", members: [{ type: "SYMBOL", name: "type_arguments" }, { type: "BLANK" }] }
						},
						{ type: "FIELD", name: "arguments", content: { type: "SYMBOL", name: "arguments" } }
					]
				}
			},
			{
				type: "PREC",
				value: "template_call",
				content: {
					type: "SEQ",
					members: [
						{ type: "FIELD", name: "function" },
						{ type: "FIELD", name: "arguments", content: { type: "ALIAS", value: "template_string" } }
					]
				}
			},
			{ type: "PREC", value: "member" }
		]
	},
	"grammar.rules.call_expression"
);

AssertGrammarShape(
	Grammar.rules.call_expression.members[1].content.members[0].content,
	{ type: "CHOICE", members: [{ type: "SYMBOL", name: "primary_expression" }, { type: "SYMBOL", name: "new_expression" }] },
	"grammar.rules.call_expression.members.1.function"
);

AssertGrammarShape(
	Grammar.rules.instantiation_expression,
	{
		type: "PREC",
		value: "instantiation",
		content: { type: "SEQ", members: [{ type: "SYMBOL", name: "expression" }, { type: "FIELD", name: "type_arguments" }] }
	},
	"grammar.rules.instantiation_expression"
);

// 型引数の受手を左辺式に限り，前置の演算子・`await`・型の断言の式全体を受手と読ませない
// 型引数の有る呼出は実引数とテンプレートを１つの規則で読み，型引数の始端を比較の `<` と読み分ける為に，通常の呼出と別の優先順位に置く
const [CallFunction, CallTypeArguments, CallArguments] = Grammar.rules.call_expression.members[0].content.members;
const [{ content: Callee }, { content: Template }] = Grammar.rules.call_expression.members[1].content.members;

Grammar.rules.call_expression.members[0].content.members = [CallFunction, CallArguments];

Grammar.rules.call_expression.members.push(
	{
		type: "PREC_DYNAMIC",
		value: 1,
		content: {
			type: "PREC",
			value: "typed_call",
			content: {
				type: "SEQ",
				members: [
					{
						type: "FIELD",
						name: "function",
						content: { type: "CHOICE", members: [...Callee.members, { type: "SYMBOL", name: "import" }] }
					},
					{ ...CallTypeArguments, content: CallTypeArguments.content.members[0] },
					{ ...CallArguments, content: { type: "CHOICE", members: [CallArguments.content, Template] } }
				]
			}
		}
	}
);

Grammar.rules.instantiation_expression.content.members[0] = Callee;

// 型引数の後に改行か除算の演算子が在れば型引数の適用を，其の他は比較を先に採る（TypeScript の `canFollowTypeArgumentsInExpression` の規則）
const Instantiation = (End, Value) => {
	const Rule = structuredClone(Grammar.rules.instantiation_expression);
	Rule.content.members.push({ type: "SYMBOL", name: End });
	Grammar.externals.push({ type: "SYMBOL", name: End });
	// 終わりの種類で優先を分けた適用の規則の返戻
	return { type: "PREC_DYNAMIC", value: Value, content: Rule };
};

Grammar.rules.instantiation_expression =
{ type: "CHOICE", members: [Instantiation("_instantiation_end", -1), Instantiation("_instantiation_fixed_end", 1)] };

// 実引数の無い `new a<b>` は型引数の適用と同じ位置で終わる為，同じ終わりを読む（メンバーの参照の受手 `new (a<b>).c` と状態を共有する）
AssertGrammarShape(
	Grammar.rules.new_expression,
	{
		type: "PREC_RIGHT",
		value: "new",
		content: {
			type: "SEQ",
			members: [
				{ type: "STRING", value: "new" },
				{ type: "FIELD", name: "constructor" },
				{
					type: "FIELD",
					name: "type_arguments",
					content: { type: "CHOICE", members: [{ type: "SYMBOL", name: "type_arguments" }, { type: "BLANK" }] }
				},
				{
					type: "FIELD",
					name: "arguments",
					content: { type: "CHOICE", members: [{ type: "SYMBOL", name: "arguments" }, { type: "BLANK" }] }
				}
			]
		}
	},
	"grammar.rules.new_expression"
);

const [NewWord, Constructor, NewTypeArguments, NewArguments] = Grammar.rules.new_expression.content.members;

Grammar.rules.new_expression.content.members = [
	NewWord,
	Constructor,
	{
		type: "CHOICE",
		members: [
			NewArguments,
			{
				type: "SEQ",
				members: [
					{ ...NewTypeArguments, content: NewTypeArguments.content.members[0] },
					{
						type: "CHOICE",
						members: [NewArguments, { type: "SYMBOL", name: "_instantiation_end" }, { type: "SYMBOL", name: "_instantiation_fixed_end" }]
					}
				]
			}
		]
	}
];

// 継承の節の型引数は，後の改行に依らず節の物とする
AssertGrammarShape(
	Grammar.rules._extends_clause_single,
	{
		type: "PREC",
		value: "extends",
		content: {
			type: "SEQ",
			members: [
				{ type: "FIELD", name: "value" },
				{
					type: "FIELD",
					name: "type_arguments",
					content: { type: "CHOICE", members: [{ type: "SYMBOL", name: "type_arguments" }, { type: "BLANK" }] }
				}
			]
		}
	},
	"grammar.rules._extends_clause_single"
);

const [ExtendsValue, ExtendsArguments] = Grammar.rules._extends_clause_single.content.members;

Grammar.rules._extends_clause_single.content = {
	type: "CHOICE",
	members: [
		ExtendsValue,
		{
			type: "PREC_DYNAMIC",
			value: 2,
			content: { type: "SEQ", members: [ExtendsValue, { ...ExtendsArguments, content: ExtendsArguments.content.members[0] }] }
		}
	]
};

// 型の演算子 `|`，`&` の位置の `||`，`&&` は，公式の文法と同じく１つのトークンに分け，型の読みを其処で成り立たせない
// 式の論理演算子と別のトークンとし，自動セミコロンの判定が型の位置を式と見做さない様にする
for(const [Name, Operator, Doubled] of [["union_type", "|", "\\|\\|"], ["intersection_type", "&", "&&"]]) {
	AssertGrammarShape(
		Grammar.rules[Name],
		{
			type: "PREC_LEFT",
			content: { type: "SEQ", members: [{ type: "CHOICE" }, { type: "STRING", value: Operator }, { type: "SYMBOL", name: "type" }] }
		},
		"grammar.rules." + Name
	);
	const Type = Grammar.rules[Name].content;
	Grammar.rules[Name].content = {
		type: "CHOICE",
		members: [
			Type,
			{ type: "SEQ", members: [Type.members[0], { type: "PATTERN", value: Doubled }, { type: "SYMBOL", name: "__error_recovery" }] }
		]
	};
}

Grammar.precedences.push(["new", "typed_call", "instantiation"].map(Value => ({ type: "STRING", value: Value })));
Grammar.conflicts.push(["expression", "call_expression", "instantiation_expression"]);

// 値の呼出を含む型問合せ (`typeof import(x).f()`) は型と為らない為，型引数の読みより比較の読みを採る
Grammar.rules._type_query_call_expression =
{ type: "PREC_DYNAMIC", value: -2, content: Grammar.rules._type_query_call_expression };

// 受手を左辺式に限った為，演算子の式毎の競合の宣言は要らない
for(const Name of [undefined, "unary_expression", "update_expression", "await_expression"]) {
	const Rules = ["call_expression", "instantiation_expression", "binary_expression", ...(Name === undefined ? [] : [Name])];
	const Idx = Grammar.conflicts.findIndex(Conflict => JSON.stringify(Conflict) === JSON.stringify(Rules));
	if(Idx < 0) throw new Error("Grammar shape mismatch at conflict " + Rules.join(", "));
	Grammar.conflicts.splice(Idx, 1);
}

// 取り込む型 (`import("x").T`) を，配列・添字・`keyof` と型引数を付けれる型として読む
const ImportTypes = Grammar.rules.type.members.splice(5, 2);

AssertGrammarShape(
	ImportTypes,
	[["member_expression", "_type_query_member_expression"], ["call_expression", "_type_query_call_expression"]].map(
		([Name, Rule]) => (
			{
				type: "PREC",
				value: -1,
				content: { type: "ALIAS", content: { type: "SYMBOL", name: Rule + "_in_type_annotation" }, named: true, value: Name }
			}
		)
	),
	"grammar.rules.type.members"
);

AssertGrammarShape(
	Grammar.rules.generic_type,
	{
		content: { members: [{ type: "FIELD", name: "name", content: { type: "CHOICE" } }, { type: "FIELD", name: "type_arguments" }] }
	},
	"grammar.rules.generic_type"
);

Grammar.rules.primary_type.members.push(...ImportTypes);
Grammar.rules.generic_type.content.members[0].content.members.push(...ImportTypes.map(Type => Type.content));

// 抽象のフィールドの `override` と，抽象・上書きの `accessor` を読む
AssertGrammarShape(
	Grammar.rules.public_field_definition.members[2],
	{
		type: "CHOICE",
		members: [{ type: "SEQ", members: [{ type: "CHOICE", members: [{ type: "SEQ" }, { type: "BLANK" }] }, {}, {}] }, {}, {}, {}]
	},
	"grammar.rules.public_field_definition.members.2"
);

// 語の綴りからトークンの規則を作る関数
const Word = Value => ({ type: "STRING", value: Value });
// 規則の何れか１つ，又は省略を選ぶ規則を作る関数
const Optional = (...Words) => ({ type: "CHOICE", members: [...Words, { type: "BLANK" }] });

Grammar.rules.public_field_definition.members[2].members = [
	{
		type: "SEQ",
		members: [
			Optional(Grammar.rules.public_field_definition.members[2].members[0].members[0].members[0], Word("abstract")),
			Optional({ type: "SYMBOL", name: "override_modifier" }),
			Optional(Word("readonly"), Word("accessor"))
		]
	},
	{ type: "SEQ", members: [Word("readonly"), Word("abstract")] }
];

// 括弧で囲むデコレーターの中は任意の式とする
AssertGrammarShape(
	Grammar.rules.decorator.members[1].members[3],
	{
		type: "ALIAS",
		content: { type: "SYMBOL", name: "decorator_parenthesized_expression" },
		named: true,
		value: "parenthesized_expression"
	},
	"grammar.rules.decorator.members.1.members.3"
);

Grammar.rules.decorator.members[1].members[3] = { type: "SYMBOL", name: "parenthesized_expression" };
delete Grammar.rules.decorator_parenthesized_expression;

// 型だけの再エクスポート（`export type * from "x";`, `export type * as ns from "x";`）を，値の再エクスポートと同じ子で読む
AssertGrammarShape(
	Grammar.rules.export_statement.members[1],
	{
		type: "SEQ",
		members: [
			{ type: "STRING", value: "export" },
			{ type: "STRING", value: "type" },
			{ type: "SYMBOL", name: "export_clause" },
			{ type: "CHOICE", members: [{ type: "SYMBOL", name: "_from_clause" }, { type: "BLANK" }] },
			{ type: "SYMBOL", name: "_semicolon" }
		]
	},
	"grammar.rules.export_statement.members.1"
);

AssertGrammarShape(
	Grammar.rules.namespace_export,
	{ type: "SEQ", members: [{ type: "STRING", value: "*" }, { type: "STRING", value: "as" }, {}] },
	"grammar.rules.namespace_export"
);

const TypeExport = Grammar.rules.export_statement.members[1].members;

Grammar.rules.export_statement.members[1].members = [
	TypeExport[0],
	TypeExport[1],
	{
		type: "CHOICE",
		members: [
			{ type: "SEQ", members: [TypeExport[2], TypeExport[3]] },
			{ type: "SEQ", members: [{ type: "STRING", value: "*" }, TypeExport[3].members[0]] },
			{ type: "SEQ", members: [{ type: "SYMBOL", name: "namespace_export" }, TypeExport[3].members[0]] }
		]
	},
	TypeExport[4]
];

// 後置の `!` と `as`，`satisfies` と型の断言を，二項演算子と同じ優先順位の列で比べる（列に無い名前は比べれず，`a || b!` と `a || b as T` の左の二項演算が先に閉じる）
AssertGrammarShape(
	Grammar.rules.non_null_expression,
	{
		type: "PREC_LEFT",
		value: "unary",
		content: { type: "SEQ", members: [{ type: "SYMBOL", name: "expression" }, { type: "STRING", value: "!" }] }
	},
	"grammar.rules.non_null_expression"
);

for(const Name of ["as_expression", "satisfies_expression"]) {
	AssertGrammarShape(Grammar.rules[Name], { type: "PREC_LEFT", value: "binary" }, "grammar.rules." + Name);
}

AssertGrammarShape(Grammar.rules.type_assertion, { type: "PREC_LEFT", value: "unary" }, "grammar.rules.type_assertion");
// `!` はメンバーの参照と，型の断言は前置の演算子と，`as`，`satisfies` は関係演算子と同じ強さに置く
Grammar.rules.non_null_expression.value = "member";

const Precedence = Grammar.precedences[0];

for(const [Name, Next] of [["unary", "unary_void"], ["binary", "binary_equality"]]) {
	const Idx = Precedence.findIndex(Entry => Entry.value === Next);
	if(Idx < 0 || Precedence.some(Entry => Entry.value === Name)) throw new Error("Grammar shape mismatch at precedence " + Name);
	Precedence.splice(Idx, 0, { type: "STRING", value: Name });
}

// 型引数の適用の終わりを読む外部スキャナーの関数
const InstantiationEnd = `/**
 * 行の終わりの字かの判定
 * @param Char 判定する字
 * @return 改行・復帰・行区切・段落区切なら true
 */
static bool IsLineEnd(const int32_t Char) {
	// 行の終わりの字かの返戻
	return Char == '\\n' || Char == '\\r' || Char == 0X2028 || Char == 0X2029;
}

/**
 * 型引数の適用の終わりの走査
 * 後続の空白とコメントの長さ N に対して O(N)
 * @param Lexer 字句解析器
 * @return 型引数の適用と読める字が続くなら true
 */
static bool ScanInstantiationEnd(TSLexer *Lexer) {
	// 後続の字と，其の前の改行の有無の走査
	Lexer->mark_end(Lexer);
	bool HasNewline = false;
	int32_t Char = Lexer->lookahead;
	while(iswspace(Char) || Char >= 0X80 && !IsIdentifierPart(Char) || Char == '/') {
		skip(Lexer);
		if(Char == '/') {
			const int32_t Kind = Lexer->lookahead;
			if(Kind != '/' && Kind != '*') break;
			skip(Lexer);
			for(int32_t Last = 0; Lexer->lookahead && (Kind == '/' ? !IsLineEnd(Lexer->lookahead) : Last != '*' || Lexer->lookahead != '/');) {
				Last = Lexer->lookahead;
				HasNewline |= IsLineEnd(Last);
				skip(Lexer);
			}
			if(Kind == '*') skip(Lexer);
		} else HasNewline |= IsLineEnd(Char);
		Char = Lexer->lookahead;
	}
	// 呼出の実引数・タグ付テンプレートの開始と，比較・単項演算子・正規表現の不成立の返戻
	if(Char == '(' || Char == '\`' || Char == '>') return false;
	if(Char == '<' || Char == '+' || Char == '-') {
		skip(Lexer);
		if(Lexer->lookahead != Char && Lexer->lookahead != '=') return false;
	}
	if(Char == '/' && !HasNewline && Lexer->lookahead == '=') return false;
	Lexer->result_symbol = HasNewline || Char == '/' ? INSTANTIATION_FIXED_END : INSTANTIATION_END;
	// 適用の終わりの成立の返戻
	return true;
}

`;

// 共用ヘッダーを生成先へ取り込み，コピーしたスキャナーの相対パスに依存させない
// 上流の関数の中へ差し込む断片は，置換前の原文との照合を保ち上流の関数の中で書方が混ざらない様に，上流のインデント・空白の書方に合わせる
const Scanner = ReadSharedScanner(
	Src,
	[
		[
			"    ERROR_RECOVERY,",
			"    ERROR_RECOVERY,\n    CLASS_FIELD_AUTOMATIC_SEMICOLON,\n    INSTANTIATION_END,\n    INSTANTIATION_FIXED_END,"
		],
		[
			"    lexer->result_symbol = AUTOMATIC_SEMICOLON;",
			"    lexer->result_symbol = valid_symbols[CLASS_FIELD_AUTOMATIC_SEMICOLON]" +
			" ? CLASS_FIELD_AUTOMATIC_SEMICOLON : AUTOMATIC_SEMICOLON;"
		],
		[
			"            if (valid_symbols[LOGICAL_OR]) {",
			"            if (valid_symbols[LOGICAL_OR] || lexer->lookahead == '(' && valid_symbols[CLASS_FIELD_AUTOMATIC_SEMICOLON]) {"
		],
		[
			"        if (valid_symbols[AUTOMATIC_SEMICOLON]) {",
			"        if (valid_symbols[AUTOMATIC_SEMICOLON] || valid_symbols[CLASS_FIELD_AUTOMATIC_SEMICOLON]) {"
		],
		[
			"    if (valid_symbols[AUTOMATIC_SEMICOLON] || valid_symbols[FUNCTION_SIGNATURE_AUTOMATIC_SEMICOLON]) {",
			"    if (valid_symbols[AUTOMATIC_SEMICOLON] || valid_symbols[FUNCTION_SIGNATURE_AUTOMATIC_SEMICOLON]" +
			" || valid_symbols[CLASS_FIELD_AUTOMATIC_SEMICOLON]) {"
		],
		[
			"static inline bool external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {\n",
			InstantiationEnd + "static inline bool external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {\n" +
			"    if (valid_symbols[INSTANTIATION_END] && !valid_symbols[ERROR_RECOVERY]) {\n        return ScanInstantiationEnd(lexer);\n    }\n\n"
		],
		// 列挙の順を外部トークンの順に合わせる為，文字参照の名前をクラスのフィールドの区切の後から，其の前へ差し込む
		...GetScannerEdits(
			"ERROR_RECOVERY",
			"static bool scan_automatic_semicolon(TSLexer *lexer, const bool *valid_symbols, bool *scanned_comment) {"
		)
	]
);

// 文法と外部スキャナーを同じ生成先へ出力する
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
