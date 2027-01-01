import {
	ExtendBindingNames,
	ExtendDecoratorNames,
	ExtendExportAttributes,
	ExtendJsxString,
	ExtendJsxTagMarks,
	ExtendJsxText,
	ExtendTaggedTemplate,
	GetScannerEdits,
	GetScannerStateEdits,
	MarkDeclarationWords,
	MarkExpressionEnds,
	MarkLeadingWords,
	MarkSettledComments,
	PreferBlockBrace,
	RequireListElements,
	RunScanner
} from "./EcmaScriptGrammar.mjs";

import {AssertGrammarShape, ReadSharedScanner} from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法とスキャナーの入力・生成先
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "UTF-8"));

ExtendJsxText(Grammar);
ExtendJsxString(Grammar);

if(Grammar.name === "tsx") ExtendJsxTagMarks(Grammar, false);

ExtendTaggedTemplate(Grammar);
ExtendDecoratorNames(Grammar);
RequireListElements(Grammar);
PreferBlockBrace(Grammar);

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
AssertGrammarShape(Grammar.rules._reserved_identifier, {type: "CHOICE"}, "grammar.rules._reserved_identifier");
// 構築を始める予約語は，式の識別子に為らない
Grammar.rules._reserved_identifier.members = Grammar.rules._reserved_identifier.members.filter(Member => Member.value != "new");

AssertGrammarShape(
	Grammar.rules.pattern,
	{
		type: "PREC_DYNAMIC",
		value: -1,
		content: {type: "CHOICE", members: [{type: "SYMBOL", name: "_lhs_expression"}, {type: "SYMBOL", name: "rest_pattern"}]}
	},
	"grammar.rules.pattern"
);

AssertGrammarShape(
	Grammar.rules.rest_pattern,
	{
		type: "PREC_RIGHT",
		value: 0,
		content: {type: "SEQ", members: [{type: "STRING", value: "..."}, {type: "SYMBOL", name: "_lhs_expression"}]}
	},
	"grammar.rules.rest_pattern"
);

AssertGrammarShape(
	Grammar.rules.class_body,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "{"},
			{
				type: "REPEAT",
				content: {
					type: "CHOICE",
					members:
					[{type: "SEQ"}, {type: "SEQ"}, {type: "SYMBOL", name: "class_static_block"}, {type: "SEQ"}, {type: "STRING", value: ";"}]
				}
			},
			{type: "STRING", value: "}"}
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
					{type: "SYMBOL", name: "abstract_method_signature"},
					{type: "SYMBOL", name: "index_signature"},
					{type: "SYMBOL", name: "method_signature"},
					{type: "SYMBOL", name: "public_field_definition"}
				]
			},
			{type: "CHOICE", members: [{type: "SYMBOL", name: "_semicolon"}, {type: "STRING", value: ","}]}
		]
	},
	"grammar.rules.class_body.members.1.content.members.3"
);

AssertGrammarShape(
	Grammar.externals,
	[
		{type: "SYMBOL", name: "_automatic_semicolon"},
		{type: "SYMBOL", name: "_template_chars"},
		{type: "SYMBOL", name: "_ternary_qmark"},
		{type: "SYMBOL", name: "html_comment"},
		{type: "STRING", value: "||"},
		{type: "SYMBOL", name: "escape_sequence"},
		{type: "SYMBOL", name: "regex_pattern"},
		{type: "SYMBOL", name: "jsx_text"},
		{type: "SYMBOL", name: "_function_signature_automatic_semicolon"},
		{type: "SYMBOL", name: "__error_recovery"},
		{type: "SYMBOL", name: "html_character_reference"},
		{type: "SYMBOL", name: "_declaration_word_end"},
		{type: "STRING", value: "in"},
		{type: "STRING", value: "*"}
	],
	"grammar.externals"
);

// 識別子の枝も残し，演算子・修飾語の読みは既存の文脈の判定へ渡す
Grammar.rules._reserved_identifier.members.push(
	{type: "STRING", value: "abstract"},
	{type: "STRING", value: "accessor"},
	{type: "STRING", value: "using"}
);

// `using` を前置する代入は，リソースの宣言として読む
AssertGrammarShape(
	Grammar.rules.assignment_expression,
	{
		type: "PREC_RIGHT",
		value: "assign",
		content: {
			type: "SEQ",
			members: [
				{type: "CHOICE", members: [{type: "STRING", value: "using"}, {type: "BLANK"}]},
				{
					type: "FIELD",
					name: "left",
					content:
					{type: "CHOICE", members: [{type: "SYMBOL", name: "parenthesized_expression"}, {type: "SYMBOL", name: "_lhs_expression"}]}
				},
				{type: "STRING", value: "="},
				{type: "FIELD", name: "right", content: {type: "SYMBOL", name: "expression"}}
			]
		}
	},
	"grammar.rules.assignment_expression"
);

Grammar.rules.assignment_expression.content.members.shift();
// 型引数を適用した式も代入の左辺として構文上受理する
Grammar.rules.assignment_expression.content.members[0].content.members.push({type: "SYMBOL", name: "instantiation_expression"});

AssertGrammarShape(
	Grammar.rules.mapped_type_clause,
	{
		type: "SEQ",
		members: [
			{type: "FIELD", name: "name", content: {type: "SYMBOL", name: "_type_identifier"}},
			{type: "STRING", value: "in"},
			{type: "FIELD", name: "type", content: {type: "SYMBOL", name: "type"}},
			{type: "CHOICE"}
		]
	},
	"grammar.rules.mapped_type_clause"
);

// マッピング型の型引数は，インデックスシグネチャの名前と同じ位置に在る為，同じ語を名前として受け入れる
Grammar.rules.mapped_type_clause.members[0].content = {
	type: "CHOICE",
	members: [
		Grammar.rules.mapped_type_clause.members[0].content,
		{type: "ALIAS", content: {type: "SYMBOL", name: "_reserved_identifier"}, named: true, value: "type_identifier"}
	]
};

const AwaitName = {type: "ALIAS", content: {type: "STRING", value: "await"}, named: true, value: "identifier"};
const YieldName = {...AwaitName, content: Grammar.rules.yield_expression.content.members[0]};

ExtendBindingNames(Grammar);
Grammar.rules.pattern.content.members.push(AwaitName, YieldName);

// 括弧と山括弧の中は，閉じた後で式・実引数・型・仮引数を読分る
Grammar.conflicts.push(
	["await_expression", "primary_type"],
	["parenthesized_expression", "arguments"],
	["rest_pattern", "primary_type"],
	["sequence_expression", "arguments"],
	["yield_expression", "pattern"],
	["yield_expression", "pattern", "primary_type"],
	["yield_expression", "primary_type"],
	["yield_expression", "type_query"]
);

// 残余の束縛も，通常の左辺の読みを残して同じ識別子を受け入れる
Grammar.rules.rest_pattern.content.members[1] =
{type: "CHOICE", members: [Grammar.rules.rest_pattern.content.members[1], AwaitName]};

// 抽象メソッドも，メソッドの定義と同じデコレーターを取る
const Decorators = Members[0].members[0];

AssertGrammarShape(
	Decorators,
	{type: "REPEAT", content: {type: "FIELD", name: "decorator", content: {type: "SYMBOL", name: "decorator"}}},
	"grammar.rules.class_body.members.1.content.members.0.members.0"
);

Grammar.rules.abstract_method_signature.members.unshift(Decorators);
// メソッドの名前から仮引数への継続だけを，型やシグネチャの文境界と分ける
Members[3].members[0].members.pop();

Members.push(
	{
		type: "SEQ",
		members: [
			{type: "SYMBOL", name: "public_field_definition"},
			{
				type: "CHOICE",
				members:
				[{type: "SYMBOL", name: "_class_field_automatic_semicolon"}, {type: "STRING", value: ","}, {type: "STRING", value: ";"}]
			}
		]
	}
);

// 元の外部トークンのインデックスを保持して末尾へ追加する
Grammar.externals.push({type: "SYMBOL", name: "_class_field_automatic_semicolon"});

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
						{type: "SYMBOL", name: "import"},
						{type: "SYMBOL", name: "identifier"},
						{type: "ALIAS", content: {type: "SYMBOL", name: "_type_query_member_expression"}, named: true, value: "member_expression"},
						{type: "ALIAS", content: {type: "SYMBOL", name: "_type_query_subscript_expression"}, named: true, value: "subscript_expression"}
					]
				}
			},
			{type: "FIELD", name: "arguments", content: {type: "SYMBOL", name: "arguments"}}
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

ImportCall.members[1].content = {type: "ALIAS", content: {type: "SYMBOL", name: ImportArgs}, named: true, value: "arguments"};

Grammar.rules[ImportArgs] = {
	type: "SEQ",
	members: [
		{type: "STRING", value: "("},
		{type: "SYMBOL", name: "string"},
		{
			type: "CHOICE",
			members: [
				{
					type: "SEQ",
					members:
					[{type: "STRING", value: ","}, {type: "ALIAS", content: {type: "SYMBOL", name: ImportOptions}, named: true, value: "object"}]
				},
				{type: "BLANK"}
			]
		},
		{type: "STRING", value: ")"}
	]
};

Grammar.rules[ImportOptions] = {
	type: "SEQ",
	members: [
		{type: "STRING", value: "{"},
		{type: "ALIAS", content: {type: "SYMBOL", name: ImportOption}, named: true, value: "pair"},
		{type: "CHOICE", members: [{type: "STRING", value: ","}, {type: "BLANK"}]},
		{type: "STRING", value: "}"}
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
				content: {type: "CHOICE", members: [{type: "STRING", value: "assert"}, {type: "STRING", value: "with"}]},
				named: true,
				value: "property_identifier"
			}
		},
		{type: "STRING", value: ":"},
		{
			type: "FIELD",
			name: "value",
			content: {type: "ALIAS", content: {type: "SYMBOL", name: ImportAttributes}, named: true, value: "object"}
		}
	]
};

AssertGrammarShape(Grammar.rules._property_name, {type: "CHOICE"}, "grammar.rules._property_name");

AssertGrammarShape(
	Grammar.rules._property_name.members[0],
	{
		type: "ALIAS",
		content: {type: "CHOICE", members: [{type: "SYMBOL", name: "identifier"}, {type: "SYMBOL", name: "_reserved_identifier"}]},
		named: true,
		value: "property_identifier"
	},
	"grammar.rules._property_name.members.0"
);

// 構築を始める予約語も，プロパティーの名前には置ける
Grammar.rules._property_name.members[0].content.members.push({type: "STRING", value: "new"});

const AttributePair = {type: "ALIAS", content: {type: "SYMBOL", name: ImportAttribute}, named: true, value: "pair"};

Grammar.rules[ImportAttributes] = {
	type: "SEQ",
	members: [
		{type: "STRING", value: "{"},
		{
			type: "CHOICE",
			members: [
				{
					type: "SEQ",
					members: [
						AttributePair,
						{type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, AttributePair]}},
						{type: "CHOICE", members: [{type: "STRING", value: ","}, {type: "BLANK"}]}
					]
				},
				{type: "BLANK"}
			]
		},
		{type: "STRING", value: "}"}
	]
};

Grammar.rules[ImportAttribute] = {
	type: "SEQ",
	members: [
		{
			type: "FIELD",
			name: "key",
			content: {type: "CHOICE", members: [Grammar.rules._property_name.members[0], {type: "SYMBOL", name: "string"}]}
		},
		{type: "STRING", value: ":"},
		{type: "FIELD", name: "value", content: {type: "SYMBOL", name: "expression"}}
	]
};

Grammar.rules._import_type_query_call_expression = ImportCall;

const ImportQuery =
{type: "ALIAS", content: {type: "SYMBOL", name: "_import_type_query_call_expression"}, named: true, value: "call_expression"};

AssertGrammarShape(
	Grammar.rules.type_query,
	{type: "PREC_RIGHT", content: {type: "SEQ", members: [{type: "STRING", value: "typeof"}, {type: "CHOICE"}]}},
	"grammar.rules.type_query"
);

Grammar.rules.type_query.content.members[1].members.push(ImportQuery);

// 型問合せの参照先を値の呼出へ流さず，`import` から始まる参照だけを別の枝で読む
const ImportReferences = [
	ImportQuery,
	{
		type: "ALIAS",
		content: {type: "SYMBOL", name: "_import_type_query_member_expression"},
		named: true,
		value: "member_expression"
	},
	{
		type: "ALIAS",
		content: {type: "SYMBOL", name: "_import_type_query_subscript_expression"},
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
	AssertGrammarShape(Grammar.rules[Name], {type: "SEQ"}, "grammar.rules." + Name);
	AssertGrammarShape(
		Grammar.rules[Name].members[0],
		{type: "FIELD", name: Field, content: {type: "CHOICE"}},
		"grammar.rules." + Name + ".members.0"
	);
	// 型問合せの修飾へオプショナルチェーンを取り込まず，値の参照の読みを保つ
	if(Name === "_type_query_member_expression") {
		AssertGrammarShape(
			Grammar.rules[Name].members[1],
			{type: "CHOICE", members: [{type: "STRING", value: "."}, {type: "STRING", value: "?."}]},
			"grammar.rules." + Name + ".members.1"
		);
		Grammar.rules[Name].members[1] = {type: "STRING", value: "."};
	} else if(Name === "_type_query_subscript_expression") {
		AssertGrammarShape(
			Grammar.rules[Name].members[1],
			{type: "CHOICE", members: [{type: "STRING", value: "?."}, {type: "BLANK"}]},
			"grammar.rules." + Name + ".members.1"
		);
		Grammar.rules[Name].members[1] = {type: "BLANK"};
	}
	const Extended = "_import" + Name;
	if(Grammar.rules[Extended] !== undefined) throw new Error("Grammar shape mismatch at " + Extended);
	Grammar.rules[Extended] = structuredClone(Grammar.rules[Name]);
	Grammar.rules[Extended].members[0].content.members = ImportReferences;
	Grammar.rules.type_query.content.members[1].members.push(
		{type: "ALIAS", content: {type: "SYMBOL", name: Extended}, named: true, value: Name.slice("_type_query_".length)}
	);
	Grammar.precedences.push([{type: "SYMBOL", name: Extended}, {type: "SYMBOL", name: Name}]);
}

// 従来と同じ木を作る型問合せの間では，限定した枝を先に採る
// 値の呼出との読み分けだけは後続の区切迄残す
Grammar.precedences.push(
	[{type: "SYMBOL", name: "_import_type_query_call_expression"}, {type: "SYMBOL", name: "_type_query_call_expression"}]
);

Grammar.conflicts.push(["primary_expression", ImportArgs]);

// テンプレートリテラル型の本文のエスケープは，値のテンプレート文字列と同じトークンで読む
AssertGrammarShape(
	Grammar.rules.template_literal_type,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "`"},
			{
				type: "REPEAT",
				content: {
					type: "CHOICE",
					members: [
						{type: "ALIAS", content: {type: "SYMBOL", name: "_template_chars"}, named: true, value: "string_fragment"},
						{type: "SYMBOL", name: "template_type"}
					]
				}
			},
			{type: "STRING", value: "`"}
		]
	},
	"grammar.rules.template_literal_type"
);

AssertGrammarShape(Grammar.rules.escape_sequence, {type: "IMMEDIATE_TOKEN"}, "grammar.rules.escape_sequence");
Grammar.rules.template_literal_type.members[1].content.members.push({type: "SYMBOL", name: "escape_sequence"});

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
						{type: "FIELD", name: "function"},
						{
							type: "FIELD",
							name: "type_arguments",
							content: {type: "CHOICE", members: [{type: "SYMBOL", name: "type_arguments"}, {type: "BLANK"}]}
						},
						{type: "FIELD", name: "arguments", content: {type: "SYMBOL", name: "arguments"}}
					]
				}
			},
			{
				type: "PREC",
				value: "template_call",
				content: {
					type: "SEQ",
					members:
					[{type: "FIELD", name: "function"}, {type: "FIELD", name: "arguments", content: {type: "ALIAS", value: "template_string"}}]
				}
			},
			{type: "PREC", value: "member"}
		]
	},
	"grammar.rules.call_expression"
);

AssertGrammarShape(
	Grammar.rules.call_expression.members[1].content.members[0].content,
	{type: "CHOICE", members: [{type: "SYMBOL", name: "primary_expression"}, {type: "SYMBOL", name: "new_expression"}]},
	"grammar.rules.call_expression.members.1.function"
);

AssertGrammarShape(
	Grammar.rules.instantiation_expression,
	{
		type: "PREC",
		value: "instantiation",
		content: {type: "SEQ", members: [{type: "SYMBOL", name: "expression"}, {type: "FIELD", name: "type_arguments"}]}
	},
	"grammar.rules.instantiation_expression"
);

// 型引数の受手を左辺式に限り，前置の演算子・`await`・型の断言の式全体を受手と読ませない
// 型引数の有る呼出は実引数とテンプレートを１つの規則で読み，型引数の始端を比較の `<` と読み分ける為に，通常の呼出と別の優先順位に置く
const [CallFunction, CallTypeArguments, CallArguments] = Grammar.rules.call_expression.members[0].content.members;
const [{content: Callee}, {content: Template}] = Grammar.rules.call_expression.members[1].content.members;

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
					{type: "FIELD", name: "function", content: {type: "CHOICE", members: [...Callee.members, {type: "SYMBOL", name: "import"}]}},
					{...CallTypeArguments, content: CallTypeArguments.content.members[0]},
					{...CallArguments, content: {type: "CHOICE", members: [CallArguments.content, Template]}}
				]
			}
		}
	}
);

Grammar.rules.instantiation_expression.content.members[0] = Callee;

// 型引数を適用した式は，省略可能な呼出の対象にも為れる (`alpha<Beta>?.(gamma)`)
AssertGrammarShape(
	Grammar.rules.call_expression.members[2].content.members[0],
	{type: "FIELD", name: "function", content: {type: "SYMBOL", name: "primary_expression"}},
	"grammar.rules.call_expression.members.2.function"
);

Grammar.rules.call_expression.members[2].content.members[0].content =
{type: "CHOICE", members: [{type: "SYMBOL", name: "primary_expression"}, {type: "SYMBOL", name: "instantiation_expression"}]};

// 型引数の適用は，後の字が型引数を確定させる位置だけで終わる（TypeScript の `canFollowTypeArgumentsInExpression` の規則）
const InstantiationEnd = {type: "SYMBOL", name: "_instantiation_end"};

Grammar.externals.push(InstantiationEnd);
Grammar.rules.instantiation_expression.content.members.push(InstantiationEnd);

// 型引数にも比較にも読める並びは，公式の文法と同じく，後の構文に依らず型引数と読む
// 型引数を閉じる `>` を演算子と読む度に，束縛の要素・ラベル毎の優先度の合計では逆転しない差を付ける
const ClosingOperator = -1024;

for(const Operator of [">", ">>", ">>>"]) {
	const Members = Grammar.rules.binary_expression.members;
	const Idx = Members.findIndex(Member => Member.content?.members?.[1].content?.value === Operator);
	AssertGrammarShape(Members[Idx], {type: "PREC_LEFT", content: {type: "SEQ"}}, "grammar.rules.binary_expression " + Operator);
	Members[Idx] = {type: "PREC_DYNAMIC", value: ClosingOperator, content: Members[Idx]};
}

// 実引数の無い `new a<b>` は型引数の適用と同じ位置で終わる為，同じ終わりを読む（メンバーの参照の受手 `new (a<b>).c` と状態を共有する）
AssertGrammarShape(
	Grammar.rules.new_expression,
	{
		type: "PREC_RIGHT",
		value: "new",
		content: {
			type: "SEQ",
			members: [
				{type: "STRING", value: "new"},
				{type: "FIELD", name: "constructor"},
				{
					type: "FIELD",
					name: "type_arguments",
					content: {type: "CHOICE", members: [{type: "SYMBOL", name: "type_arguments"}, {type: "BLANK"}]}
				},
				{type: "FIELD", name: "arguments", content: {type: "CHOICE", members: [{type: "SYMBOL", name: "arguments"}, {type: "BLANK"}]}}
			]
		}
	},
	"grammar.rules.new_expression"
);

const [NewWord, Constructor, NewTypeArguments, NewArguments] = Grammar.rules.new_expression.content.members;

// 型引数の始端は，実引数の無い `new a` に続く比較の `<` と読み分ける
// `new a` を受手とする型引数の呼出・適用と同じ並びに為る為，其れ等より優先し，比較との優先の順は保つ
const TypedNew = (End, Value) => (
	{
		type: "PREC_DYNAMIC",
		value: Value,
		content: {
			type: "PREC",
			value: "typed_new",
			content:
			{type: "SEQ", members: [NewWord, Constructor, {...NewTypeArguments, content: NewTypeArguments.content.members[0]}, End]}
		}
	}
);

Grammar.rules.new_expression.content.members = [NewWord, Constructor, NewArguments];

Grammar.rules.new_expression = {
	type: "CHOICE",
	members: [
		Grammar.rules.new_expression,
		TypedNew({...NewArguments, content: NewArguments.content.members[0]}, 2),
		TypedNew(InstantiationEnd, 2)
	]
};

Grammar.conflicts.push(["expression", "call_expression", "new_expression", "instantiation_expression"]);

// 継承の節の型引数は，後の改行に依らず節の物とする
AssertGrammarShape(
	Grammar.rules._extends_clause_single,
	{
		type: "PREC",
		value: "extends",
		content: {
			type: "SEQ",
			members: [
				{type: "FIELD", name: "value"},
				{
					type: "FIELD",
					name: "type_arguments",
					content: {type: "CHOICE", members: [{type: "SYMBOL", name: "type_arguments"}, {type: "BLANK"}]}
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
			content: {type: "SEQ", members: [ExtendsValue, {...ExtendsArguments, content: ExtendsArguments.content.members[0]}]}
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
			content: {type: "SEQ", members: [{type: "CHOICE"}, {type: "STRING", value: Operator}, {type: "SYMBOL", name: "type"}]}
		},
		"grammar.rules." + Name
	);
	const Type = Grammar.rules[Name].content;
	Grammar.rules[Name].content = {
		type: "CHOICE",
		members:
		[Type, {type: "SEQ", members: [Type.members[0], {type: "PATTERN", value: Doubled}, {type: "SYMBOL", name: "__error_recovery"}]}]
	};
}

Grammar.precedences.push(["typed_new", "new", "typed_call", "instantiation"].map(Value => ({type: "STRING", value: Value})));
Grammar.conflicts.push(["expression", "call_expression", "instantiation_expression"]);

// 値の呼出を含む型問合せ (`typeof import(x).f()`) は型と為らない為，型引数の読みより比較の読みを採る
Grammar.rules._type_query_call_expression =
{type: "PREC_DYNAMIC", value: 2 * ClosingOperator, content: Grammar.rules._type_query_call_expression};

// 受手を左辺式に限った為，演算子の式毎の競合の宣言は要らない
for(const Name of [undefined, "unary_expression", "update_expression", "await_expression"]) {
	const Rules = ["call_expression", "instantiation_expression", "binary_expression", ...Name === undefined ? [] : [Name]];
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
				content: {type: "ALIAS", content: {type: "SYMBOL", name: Rule + "_in_type_annotation"}, named: true, value: Name}
			}
		)
	),
	"grammar.rules.type.members"
);

AssertGrammarShape(
	Grammar.rules.generic_type,
	{content: {members: [{type: "FIELD", name: "name", content: {type: "CHOICE"}}, {type: "FIELD", name: "type_arguments"}]}},
	"grammar.rules.generic_type"
);

// 残余の束縛・仮引数の位置 (`[...import("x").T]`, `(import("x").T)`) では，後続の区切迄値の参照と共に残す
const TypeQueries =
[["member_expression", "_type_query_member_expression"], ["call_expression", "_type_query_call_expression"]];

// 括弧の中の型と仮引数の名前は，閉括弧の後の `=>` 迄両方の読みを残す
for(
	const Names of [
		...TypeQueries.map(([Name, Rule]) => [Name, Rule + "_in_type_annotation"]),
		["literal_type", "pattern"],
		["predefined_type", "pattern"]
	]
) {
	const Idx =
	Grammar.precedences.findIndex(Entries => JSON.stringify(Entries.map(Entry => Entry.name)) === JSON.stringify(Names));
	if(Idx < 0) throw new Error("Grammar shape mismatch at precedence " + Names.join(", "));
	Grammar.precedences.splice(Idx, 1);
	Grammar.conflicts.push(Names);
}

for(const Name of ["literal_type", "predefined_type"]) Grammar.conflicts.push(["primary_expression", "pattern", Name]);

// `any` と同じく値と仮引数の名前に使える，型を始める語と演算子・述語の語
Grammar.rules._reserved_identifier.members.push(
	...["as", "asserts", "infer", "is", "keyof", "never", "satisfies", "unique", "unknown"].map(value => ({type: "STRING", value}))
);

Grammar.rules.primary_type.members.push(...ImportTypes);
Grammar.rules.generic_type.content.members[0].content.members.push(...ImportTypes.map(Type => Type.content));

// 抽象のフィールドの `override` と，抽象・上書きの `accessor` を読む
AssertGrammarShape(
	Grammar.rules.public_field_definition.members[2],
	{
		type: "CHOICE",
		members: [{type: "SEQ", members: [{type: "CHOICE", members: [{type: "SEQ"}, {type: "BLANK"}]}, {}, {}]}, {}, {}, {}]
	},
	"grammar.rules.public_field_definition.members.2"
);

// 語の綴りからトークンの規則を作る関数
const Word = Value => ({type: "STRING", value: Value});
// 規則の何れか１つ，又は省略を選ぶ規則を作る関数
const Optional = (...Words) => ({type: "CHOICE", members: [...Words, {type: "BLANK"}]});

// 型の宣言の型仮引数の変性の修飾子 (`interface A<in out T>`) を読む
// `out` を語のトークンとする位置を修飾子を置ける宣言だけに限り，其の他の名前・型・JSX の位置では通常の識別子として読む
AssertGrammarShape(
	Grammar.rules.type_parameters,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "<"},
			{type: "SEQ", members: [{type: "SYMBOL", name: "type_parameter"}, {type: "REPEAT"}]},
			{type: "CHOICE"},
			{type: "STRING", value: ">"}
		]
	},
	"grammar.rules.type_parameters"
);

AssertGrammarShape(
	Grammar.rules.type_parameter,
	{
		type: "SEQ",
		members: [
			{type: "CHOICE", members: [{type: "STRING", value: "const"}, {type: "BLANK"}]},
			{type: "FIELD", name: "name", content: {type: "SYMBOL", name: "_type_identifier"}},
			{},
			{}
		]
	},
	"grammar.rules.type_parameter"
);

const VarianceParam = structuredClone(Grammar.rules.type_parameter);
const VarianceParams = structuredClone(Grammar.rules.type_parameters);

const VarianceParamNode =
{type: "ALIAS", content: {type: "SYMBOL", name: "_variance_type_parameter"}, named: true, value: "type_parameter"};

// `out` は型仮引数の名前にも使える
VarianceParam.members[1].content = {
	type: "CHOICE",
	members: [VarianceParam.members[1].content, {type: "ALIAS", content: Word("out"), named: true, value: "type_identifier"}]
};

VarianceParam.members.splice(1, 0, Optional(Word("in")), Optional(Word("out")));
VarianceParams.members[1].members[0] = VarianceParamNode;
VarianceParams.members[1].members[1].content.members[1] = VarianceParamNode;
Grammar.rules._variance_type_parameter = VarianceParam;
Grammar.rules._variance_type_parameters = VarianceParams;

for(
	const Name of ["class", "class_declaration", "abstract_class_declaration", "interface_declaration", "type_alias_declaration"]
) {
	const Rule = Grammar.rules[Name];
	const Field = (Rule.members ?? Rule.content.members).find(Member => Member.name === "type_parameters");
	AssertGrammarShape(
		Field?.content,
		{type: "CHOICE", members: [{type: "SYMBOL", name: "type_parameters"}, {type: "BLANK"}]},
		"grammar.rules." + Name + ".type_parameters"
	);
	Field.content.members[0] =
	{type: "ALIAS", content: {type: "SYMBOL", name: "_variance_type_parameters"}, named: true, value: "type_parameters"};
}

// `declare` は，アクセス修飾子の前後の他に，`static`・`abstract`・`readonly` の後にも置ける
const FieldModifiers = Grammar.rules.public_field_definition.members;
const Static = FieldModifiers[2].members[0].members[0].members[0];

AssertGrammarShape(
	FieldModifiers[1],
	{
		type: "CHOICE",
		members: [
			{
				type: "CHOICE",
				members: [
					{type: "SEQ", members: [Word("declare"), Optional({type: "SYMBOL", name: "accessibility_modifier"})]},
					{type: "SEQ", members: [{type: "SYMBOL", name: "accessibility_modifier"}, Optional(Word("declare"))]}
				]
			},
			{type: "BLANK"}
		]
	},
	"grammar.rules.public_field_definition.members.1"
);

FieldModifiers[2].members = [
	{
		type: "SEQ",
		members: [
			Optional(Static, Word("abstract")),
			Optional({type: "SYMBOL", name: "override_modifier"}),
			Optional(Word("readonly"), Word("accessor"))
		]
	},
	{type: "SEQ", members: [Word("readonly"), Word("abstract")]}
];

FieldModifiers.splice(
	1,
	2,
	{
		type: "CHOICE",
		members: [
			{type: "SEQ", members: FieldModifiers.slice(1, 3)},
			{
				type: "SEQ",
				members: [
					Optional({type: "SYMBOL", name: "accessibility_modifier"}),
					{
						type: "CHOICE",
						members: [
							{
								type: "SEQ",
								members: [
									{type: "CHOICE", members: [Static, Word("abstract")]},
									{
										type: "CHOICE",
										members: [
											{type: "SEQ", members: [Word("declare"), Optional(Word("readonly"))]},
											{type: "SEQ", members: [Word("readonly"), Word("declare")]}
										]
									}
								]
							},
							{
								type: "SEQ",
								members: [
									Word("readonly"),
									{
										type: "CHOICE",
										members: [
											{type: "SEQ", members: [Word("declare"), Optional(Word("abstract"))]},
											{type: "SEQ", members: [Word("abstract"), Word("declare")]}
										]
									}
								]
							}
						]
					}
				]
			}
		]
	}
);

// クラスの静的なインデックスシグネチャ (`static readonly [key: string]: T;`) を，修飾子の無い物と同じノードで読む
AssertGrammarShape(
	Grammar.rules.index_signature,
	{
		type: "SEQ",
		members: [
			{type: "CHOICE", members: [{type: "SEQ", members: [{}, Word("readonly")]}, {type: "BLANK"}]},
			Word("["),
			{type: "CHOICE", members: [{type: "SEQ"}, {type: "SYMBOL", name: "mapped_type_clause"}]},
			Word("]"),
			{type: "FIELD", name: "type"}
		]
	},
	"grammar.rules.index_signature"
);

// マッピング型だけは値の型を省略出来る
const Index = Grammar.rules.index_signature.members;
const [Ordinary, Mapped] = Index[2].members;

// 型を伴う形と同じ種別で読み，`]` に密着させる
const Marks = [["-?", "omitting_type_annotation"], ["+?", "adding_type_annotation"]].map(
	([Mark, Name]) => ({type: "ALIAS", content: Word(Mark), named: true, value: Name})
);

// 閉じの後で符号付の修飾子を続けれる位置をスキャナーへ伝える
const MappedEnd = {type: "SYMBOL", name: "_mapped_end"};

// 値の型を省くマッピング型は単独で本体を成し，末尾にはセミコロンだけを許す
Grammar.rules._mapped_signature =
{type: "SEQ", members: [Index[0], Index[1], Mapped, Index[3], Optional(MappedEnd), Optional(Word("?"), ...Marks)]};

Grammar.rules.object_type.members[1].members.push(
	{
		type: "SEQ",
		members: [
			{type: "ALIAS", content: {type: "SYMBOL", name: "_mapped_signature"}, named: true, value: "index_signature"},
			Optional(Word(";"))
		]
	}
);

Grammar.rules._static_index_signature = {
	type: "SEQ",
	members: [
		Static,
		Optional(Word("readonly")),
		Word("["),
		Ordinary,
		Word("]"),
		{type: "FIELD", name: "type", content: {type: "SYMBOL", name: "type_annotation"}}
	]
};

Members[3].members[0].members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_static_index_signature"}, named: true, value: "index_signature"}
);

// 括弧で囲むデコレーターの中は任意の式とする
AssertGrammarShape(
	Grammar.rules.decorator.members[1].members[3],
	{
		type: "ALIAS",
		content: {type: "SYMBOL", name: "decorator_parenthesized_expression"},
		named: true,
		value: "parenthesized_expression"
	},
	"grammar.rules.decorator.members.1.members.3"
);

Grammar.rules.decorator.members[1].members[3] = {type: "SYMBOL", name: "parenthesized_expression"};
delete Grammar.rules.decorator_parenthesized_expression;

// 型だけの再エクスポート (`export type * from "x";`, `export type * as ns from "x";`) を，値の再エクスポートと同じ子で読む
AssertGrammarShape(
	Grammar.rules.export_statement.members[1],
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "export"},
			{type: "STRING", value: "type"},
			{type: "SYMBOL", name: "export_clause"},
			{type: "CHOICE", members: [{type: "SYMBOL", name: "_from_clause"}, {type: "BLANK"}]},
			{type: "SYMBOL", name: "_semicolon"}
		]
	},
	"grammar.rules.export_statement.members.1"
);

AssertGrammarShape(
	Grammar.rules.namespace_export,
	{type: "SEQ", members: [{type: "STRING", value: "*"}, {type: "STRING", value: "as"}, {}]},
	"grammar.rules.namespace_export"
);

const TypeExport = Grammar.rules.export_statement.members[1].members;

Grammar.rules.export_statement.members[1].members = [
	TypeExport[0],
	TypeExport[1],
	{
		type: "CHOICE",
		members: [
			{type: "SEQ", members: [TypeExport[2], TypeExport[3]]},
			{type: "SEQ", members: [{type: "STRING", value: "*"}, TypeExport[3].members[0]]},
			{type: "SEQ", members: [{type: "SYMBOL", name: "namespace_export"}, TypeExport[3].members[0]]}
		]
	},
	TypeExport[4]
];

ExtendExportAttributes(Grammar, false);

// `require` を読むインポートの再エクスポート（`export import a = require("x");`）を読む
AssertGrammarShape(
	Grammar.rules.import_statement.members[2].members[1],
	{type: "SYMBOL", name: "import_require_clause"},
	"grammar.rules.import_statement.members.2.members.1"
);

Grammar.rules._import_require_statement = {
	type: "SEQ",
	members:
	[Word("import"), Optional(Word("type")), {type: "SYMBOL", name: "import_require_clause"}, {type: "SYMBOL", name: "_semicolon"}]
};

Grammar.rules.export_statement.members.push(
	{
		type: "SEQ",
		members: [
			Word("export"),
			{
				type: "FIELD",
				name: "declaration",
				content: {type: "ALIAS", content: {type: "SYMBOL", name: "_import_require_statement"}, named: true, value: "import_statement"}
			}
		]
	}
);

// 演算子の `as`，`satisfies` と反復の `of` は，識別子としても読める語の後の宣言の名前にも使える
// 名前と読むか演算子と読むかは，後続の区切迄共に残して決める
const OperatorName =
Name => ({type: "ALIAS", content: {type: "CHOICE", members: [Word("as"), Word("satisfies")]}, named: true, value: Name});

const Identifier = {type: "SYMBOL", name: "identifier"};
const OfName = {type: "ALIAS", content: Word("of"), named: true, value: "identifier"};
const Declarator = Grammar.rules.variable_declarator.members;
// リソースの束縛は識別子を１つ取り，反復の演算子は `of` に限る（`await` の無い `using of` は，`using` への反復として読む）
const Header = Grammar.rules._for_header.members;
const [Left, Operator] = Header.slice(1, 3);

AssertGrammarShape(
	Operator,
	{type: "FIELD", name: "operator", content: {type: "CHOICE", members: [Word("in"), Word("of")]}},
	"_for_header"
);

const Resources = [[Word("using"), []], [{type: "SEQ", members: [Word("await"), Word("using")]}, [OfName]]].map(
	([Kind, Names]) => (
		{
			type: "SEQ",
			members: [
				{type: "FIELD", name: "kind", content: Kind},
				{type: "FIELD", name: "left", content: {type: "CHOICE", members: [Identifier, OperatorName("identifier"), ...Names]}},
				{...Operator, content: Word("of")}
			]
		}
	)
);

for(
	const [Owner, Name] of [
		[Declarator[0].members[0], "variable_declarator"],
		[Declarator[1].content.members[0], "variable_declarator"],
		[Left.members[1].members[1], "_for_header"],
		[Left.members[2].members[1], "_for_header"]
	]
) {
	const Names = Owner.content.type === "CHOICE" ? Owner.content.members : [Owner.content];
	AssertGrammarShape(Names[0], Identifier, "grammar.rules." + Name + ".name");
	Owner.content = {type: "CHOICE", members: [...Names, OperatorName("identifier"), OfName]};
}

Header.splice(1, 2, {type: "CHOICE", members: [{type: "SEQ", members: [Left, Operator]}, ...Resources]});

// リソースの宣言は，型と複数の束縛を持てる様に，`let`，`const` の宣言と同じ束縛の並びを取る
// 先頭の束縛が始まれば宣言を優先する
// `using [` は識別子への添字である
AssertGrammarShape(
	Grammar.rules.lexical_declaration,
	{type: "SEQ", members: [{type: "FIELD", name: "kind"}, {type: "SEQ"}, {type: "SYMBOL", name: "_semicolon"}]},
	"grammar.rules.lexical_declaration"
);

const Initializer = Grammar.rules.for_statement.members[2].members[0];

AssertGrammarShape(Initializer, {type: "FIELD", name: "initializer", content: {type: "CHOICE"}}, "for_statement");

const UsingDeclaration = {type: "SYMBOL", name: "using_declaration"};
const Resource = structuredClone(Grammar.rules.variable_declarator);
const Bindings = structuredClone(Grammar.rules.lexical_declaration.members[1]);
const Names = Resource.members[0].members[0].content.members;

AssertGrammarShape(Names[1], {type: "SYMBOL", name: "_destructuring_pattern"}, "grammar.rules.variable_declarator");
Names[1] = {type: "SYMBOL", name: "object_pattern"};
Grammar.rules._resource_declarator = Resource;

Bindings.members[0] =
{type: "ALIAS", content: {type: "SYMBOL", name: "_resource_declarator"}, named: true, value: "variable_declarator"};

Grammar.rules.using_declaration = {
	type: "PREC",
	value: 1,
	content: {
		type: "SEQ",
		members: [
			{type: "FIELD", name: "kind", content: {type: "SEQ", members: [Optional(Word("await")), Word("using")]}},
			Bindings,
			Grammar.rules.lexical_declaration.members[2]
		]
	}
};

Grammar.rules.declaration.members.push(UsingDeclaration);

// 反復の見出では宣言文の終端を自動挿入せず，明示の区切だけで初期化を終える
Initializer.content.members = [...Initializer.content.members, UsingDeclaration].map(
	({name}) => {
		const Rule = structuredClone(Grammar.rules[name]), {members} = Rule.content ?? Rule;
		AssertGrammarShape(members.at(-1), {type: "SYMBOL", name: "_semicolon"}, name);
		members[members.length - 1] = Word(";");
		const Name = "_for_" + name;
		Grammar.rules[Name] = Rule;
		// 元の名前で木に現れる規則の参照の返戻
		return {type: "ALIAS", content: {type: "SYMBOL", name: Name}, named: true, value: name};
	}
);

// 宣言文を値の名前より優先する規則と競合を，初期化用の宣言にも置く
for(const {content, value} of Initializer.content.members) {
	for(const Entries of Grammar.precedences) {
		const Idx = Entries.findIndex(Entry => Entry.name === value);
		if(Idx > -1) Entries.splice(Idx, 0, {...Entries[Idx], name: content.name});
	}
	const Conflicts =
	Grammar.conflicts.filter(Names => Names.includes(value)).map(Names => Names.map(Name => Name === value ? content.name : Name));
	Grammar.conflicts =
	[...Grammar.conflicts.filter(Names => !Names.includes("_for_header") || !Names.includes(value)), ...Conflicts];
}

// 反復の見出では改行が宣言を終えない為，`var` の束縛の読みは後続のトークンだけで決まる
Grammar.conflicts = Grammar.conflicts.filter(Names => Names.join() !== "variable_declarator,_for_header");

// 後に型を取る演算子の語
const TypeOperators = [
	Grammar.rules.infer_type.content.members[0],
	Grammar.rules.index_type_query.members[0],
	Grammar.rules.predefined_type.members.find(Member => Member.content?.type === "SEQ").content.members[0]
].map(Token => Token.value);

// 値と仮引数の名前に使える語は，型を表す語・型の演算子の語と，後に宣言・型を取る語を除いて，型の参照の名前にも使える
// 仮引数との競合は通常の型の名前と同じ規則で解く
// 型の演算子の語は，値と仮引数の名前とも読める為，後続のトークン迄共に残して決める
// 語を名前として読む位置では予約語として切出すので，同じ位置から始まる型引数を取る名前と限定名の先頭と型述語の対象にも同じ語を置く
const TypeNames = ["any", "boolean", "never", "number", "object", "string", "symbol", "undefined", "unknown"];
const Reserved = ["export", "readonly"];

const ValueWords =
Grammar.rules._reserved_identifier.members.flatMap(Member => Member.members ?? [Member]).map(Member => Member.value);

const NameableWords = [
	...new Set([...ValueWords, AwaitName.content.value, YieldName.content.value]).difference(
		new Set([...TypeNames, ...Reserved, ...TypeOperators])
	)
].sort();

const TypeWords = Name => NameableWords.map(Value => ({type: "ALIAS", content: Word(Value), named: true, value: Name}));
const {nested_identifier, nested_type_identifier, extends_type_clause} = Grammar.rules;

AssertGrammarShape(
	[nested_type_identifier.content.members[0], nested_identifier.content.members[0]],
	["module", "object"].map(Name => ({type: "FIELD", name: Name, content: {type: "CHOICE", members: [Identifier, {}]}})),
	"grammar.rules.nested_identifier"
);

const ParentTypes = [extends_type_clause.members[1].members[0], extends_type_clause.members[1].members[1].content.members[1]];

AssertGrammarShape(
	ParentTypes,
	ParentTypes.map(() => ({type: "FIELD", name: "type", content: {type: "CHOICE", members: [{}, {}, {}]}})),
	"grammar.rules.extends_type_clause"
);

for(
	const {members} of [
		Grammar.rules.primary_type,
		Grammar.rules.generic_type.content.members[0].content,
		...ParentTypes.map(Parent => Parent.content)
	]
) members.push(...TypeWords("type_identifier"));

// 括弧の中では，値の名前と，語が始める構文と，型の名前の何れとも読める為，後続のトークン迄共に残して決める
Grammar.conflicts.push(
	["primary_expression", "arrow_function", "generic_type"],
	["primary_expression", "accessibility_modifier", "primary_type"],
	["primary_expression", "accessibility_modifier", "generic_type"],
	["primary_expression", "override_modifier", "primary_type"],
	["primary_expression", "override_modifier", "generic_type"],
	["primary_expression", "index_type_query"],
	["pattern", "index_type_query"],
	["primary_expression", "infer_type"],
	["asserts", "primary_type"]
);

// TSX の `<` は値の先頭で型引数を開かない為，語の後の型引数と，語が始めるアロー関数の型仮引数を後続のトークン迄共に残す
if(Grammar.name === "tsx") {
	Grammar.conflicts.push(
		["jsx_opening_element", "generic_type"],
		["jsx_opening_element", "primary_type", "type_parameter"],
		["primary_type", "type_parameter"]
	);
} else Grammar.conflicts.push(["type_assertion", "_type_query_instantiation_expression"]);

// 推論する型の名前も，型の参照の名前と同じ語を取る
AssertGrammarShape(
	Grammar.rules.infer_type.content.members[1],
	{type: "SYMBOL", name: "_type_identifier"},
	"grammar.rules.infer_type.content.members.1"
);

Grammar.rules.infer_type.content.members[1] =
{type: "CHOICE", members: [Grammar.rules.infer_type.content.members[1], ...TypeWords("type_identifier")]};

// 修飾子の語は，後続のトークンが仮引数の名前とも式の続きとも読める為，値の名前の読みを優先順位で消さずに共に残す
for(const Name of ["accessibility_modifier", "override_modifier"]) {
	const Names = [Name, "primary_expression"];
	const Idx =
	Grammar.precedences.findIndex(Entries => JSON.stringify(Entries.map(Entry => Entry.name)) === JSON.stringify(Names));
	if(Idx < 0) throw new Error("Grammar shape mismatch at precedence " + Names.join(", "));
	Grammar.precedences.splice(Idx, 1);
	Grammar.conflicts.push(Names);
}

// １つの語だけの規則は，語を直接参照すると葉で無く為る為，規則を参照する
const Literals = new Set(["false", "null", "this", "true", "undefined"]);

const NameWords = (Words, Name = "identifier") => (
	{
		type: "ALIAS",
		content: {type: "CHOICE", members: Words.map(Value => Literals.has(Value) ? {type: "SYMBOL", name: Value} : Word(Value))},
		named: true,
		value: Name
	}
);

// 値の名前には，型の参照の名前に加え，型を始める語も使える
const TypeStarts = [...TypeNames, "readonly", ...TypeOperators].sort();
const ValueNames = NameWords([...NameableWords, ...TypeStarts].sort());

// 型の限定名の先頭では，型の演算子を名前として読まない
// 限定名は値の位置と名前空間の宣言にも使う規則なので，型の位置では先頭に語を置いたコピーを使う
const TypeModule = {
	type: "CHOICE",
	members: [
		Identifier,
		{type: "ALIAS", content: {type: "SYMBOL", name: "type_module_name"}, named: true, value: "nested_identifier"},
		NameWords([...NameableWords, ...TypeNames].sort())
	]
};

Grammar.conflicts.push(
	["nested_type_identifier", "literal_type", "type_module_name"],
	["nested_type_identifier", "predefined_type", "type_module_name"]
);

Grammar.rules.type_module_name = structuredClone(nested_identifier);
Grammar.rules.type_module_name.content.members[0].content = nested_type_identifier.content.members[0].content = TypeModule;
Grammar.conflicts = Grammar.conflicts.map(Names => Names.map(Name => Name === "nested_identifier" ? "type_module_name" : Name));

if(Grammar.name === "tsx") {
	Grammar.conflicts.push(["nested_identifier", "nested_type_identifier"], ["nested_identifier", "type_module_name"]);
}

// インターフェースの継承元は型引数を伴う式なので，先頭の名前に，値の名前に使える語を全て取る
const ParentWords = NameWords(TypeStarts, "type_identifier");

// 値の限定名では型の演算子の語も先頭の名前に使える
const ParentModule = {
	type: "CHOICE",
	members: [
		NameWords(["readonly", ...TypeOperators].sort()),
		{type: "ALIAS", content: {type: "SYMBOL", name: "parent_module_name"}, named: true, value: "nested_identifier"}
	]
};

Grammar.rules.parent_module_name = structuredClone(nested_identifier);
Grammar.rules.parent_type_identifier = structuredClone(nested_type_identifier);

Grammar.rules.parent_module_name.content.members[0].content =
Grammar.rules.parent_type_identifier.content.members[0].content = ParentModule;

const ParentName =
{type: "ALIAS", content: {type: "SYMBOL", name: "parent_type_identifier"}, named: true, value: "nested_type_identifier"};

Grammar.rules.parent_generic_type = structuredClone(Grammar.rules.generic_type);
Grammar.rules.parent_generic_type.content.members[0].content = {type: "CHOICE", members: [ParentWords, ParentName]};

for(const {content} of ParentTypes) {
	content.members.push(
		ParentWords,
		ParentName,
		{type: "ALIAS", content: {type: "SYMBOL", name: "parent_generic_type"}, named: true, value: "generic_type"}
	);
}

// 型問合せの対象の先頭は値の名前なので，値の名前に使える語を全て取る
const {type_query, _type_query_call_expression} = Grammar.rules;

const QueryHeads = [
	type_query.content.members[1],
	_type_query_call_expression.content.members[0].content,
	...["instantiation", "member", "subscript"].map(Name => Grammar.rules["_type_query_" + Name + "_expression"].members[0].content)
];

for(const {members} of QueryHeads) {
	AssertGrammarShape(members.find(Member => Member.name === "identifier"), Identifier, "grammar.rules.type_query.identifier");
	members.push(ValueNames);
}

// タプルの要素の名前には予約語も使えるので，型を始める語も名前に読む (TypeScript の `isTupleElementName`)
const {tuple_parameter, optional_tuple_parameter} = Grammar.rules;

AssertGrammarShape(
	[tuple_parameter.members[0].content.members[0], optional_tuple_parameter.members[0].content],
	[Identifier, Identifier],
	"grammar.rules.tuple_parameter"
);

// 残余の要素には束縛の式を置かず，予約語も含む名前だけを取る
const TypeStart = ["false", "import", "new", "null", "this", "true", "typeof", "void"];
const ElementWords = [...NameableWords, ...TypeNames, ...Reserved, ...TypeStart, ...TypeOperators].sort();
const ElementWord = NameWords(ElementWords);
const RestWord = NameWords([...ElementWords.filter(Value => Value !== "undefined"), "const"].sort());

Grammar.rules.tuple_rest_name =
{type: "SEQ", members: [Word("..."), {type: "CHOICE", members: [{type: "SYMBOL", name: "_identifier"}, RestWord]}]};

tuple_parameter.members[0].content.members.splice(
	1,
	1,
	ElementWord,
	{type: "ALIAS", content: {type: "SYMBOL", name: "tuple_rest_name"}, named: true, value: "rest_pattern"}
);

optional_tuple_parameter.members[0].content = {type: "CHOICE", members: [Identifier, ElementWord]};

// 語の後の `?` は，要素の名前と省略可能な型の両方を始める
for(const Name of ["literal_type", "predefined_type", "primary_type"]) {
	Grammar.conflicts.push(["optional_tuple_parameter", Name]);
}

// 書出の名前にも，取込と同じく書出の区分の語を置く
const ExportName = Grammar.rules.export_specifier.members[1].members[0];

AssertGrammarShape(
	ExportName,
	{type: "FIELD", name: "name", content: {type: "SYMBOL", name: "_module_export_name"}},
	"grammar.rules.export_specifier"
);

ExportName.content = {
	type: "CHOICE",
	members: [
		ExportName.content,
		...["as", "type", "typeof"].map(Value => ({type: "ALIAS", content: Word(Value), named: true, value: "identifier"}))
	]
};

// 別名の位置でも，区切の語を名前として読める
const AsName = ExportName.content.members[1];

Grammar.rules.export_specifier.members[1].members[1].members[0].members[1].content = ExportName.content;
// 型の取込では，取込元の区切と既定の束縛の名前の両方の読みを残す
Grammar.rules._import_identifier.members.push(AsName);

const FromName = {type: "ALIAS", content: Word("from"), named: true, value: "identifier"};
const Import = Grammar.rules.import_statement.members;
const TypedClause = structuredClone(Grammar.rules.import_clause);

// 型の取込で `from` が既定の束縛を表すのは，直後に取込元の区切が続く時だけである
TypedClause.members[2].members[0] = structuredClone(Grammar.rules._import_identifier);
TypedClause.members.push(FromName);
Grammar.rules._type_import_clause = TypedClause;

const TypedImport = structuredClone(Import[2]);

TypedImport.members[0].members[0] =
{type: "ALIAS", content: {type: "SYMBOL", name: "_type_import_clause"}, named: true, value: "import_clause"};

Import.splice(1, 2, {type: "CHOICE", members: [Import[2], {type: "SEQ", members: [Import[1].members[0], TypedImport]}]});
Grammar.rules._import_identifier.members.push(FromName);
Grammar.conflicts.push(["import_statement", "import_alias", "_import_identifier"]);

// `=` で束縛するインポートの名前にも，型の取込の既定の束縛と同じ語を置く
for(const [Name, Idx] of [["import_require_clause", 0], ["import_alias", 1]]) {
	const Members = Grammar.rules[Name].members;
	AssertGrammarShape(Members.slice(Idx, Idx + 2), [Identifier, Word("=")], "grammar.rules." + Name);
	Members[Idx] = {type: "SYMBOL", name: "_import_identifier"};
}

Grammar.rules.import_alias.members.splice(1, 0, Optional(Word("type")));

// 別名を付ける取込の元の名前にも，既定の束縛の名前と同じ語を置く
const ImportedName = Grammar.rules.import_specifier.members[1].members[1].members[0];
const ImportedType = {type: "ALIAS", content: Word("type"), named: true, value: "identifier"};

AssertGrammarShape(
	ImportedName,
	{
		type: "FIELD",
		name: "name",
		content: {type: "CHOICE", members: [{type: "SYMBOL", name: "_module_export_name"}, ImportedType]}
	},
	"grammar.rules.import_specifier"
);

ImportedName.content.members.push(AsName, FromName, ExportName.content.members[3]);

const AliasName = Grammar.rules.type_alias_declaration.members[1];

AssertGrammarShape(
	AliasName,
	{type: "FIELD", name: "name", content: {type: "SYMBOL", name: "_type_identifier"}},
	"grammar.rules.type_alias_declaration.members.1"
);

AliasName.content = {type: "CHOICE", members: [AliasName.content, OperatorName("type_identifier")]};
Grammar.conflicts.push(["primary_expression", "type_alias_declaration"]);

// 名前空間の本体は型リテラルとも読める為，宣言の読みを優先する
// 名前の後の行頭の `{` は本体を始める為，名前の後の位置を宣言の語の後と同じく外部スキャナーへ伝える
AssertGrammarShape(
	Grammar.rules._module.content,
	{type: "SEQ", members: [{type: "FIELD", name: "name"}, {type: "FIELD", name: "body", content: {type: "CHOICE"}}]},
	"grammar.rules._module.content"
);

const [ModuleName, ModuleBody] = Grammar.rules._module.content.members;

nested_identifier.content.members[0].content.members.push(OperatorName("identifier"));

Grammar.rules._module.content = {
	type: "CHOICE",
	members: [
		{type: "SEQ", members: [ModuleName, Optional({type: "SYMBOL", name: "_declaration_word_end"}), ModuleBody]},
		{
			type: "PREC_DYNAMIC",
			value: 1,
			content: {
				type: "SEQ",
				members: [{...ModuleName, content: OperatorName("identifier")}, {...ModuleBody, content: ModuleBody.content.members[0]}]
			}
		}
	]
};

Grammar.conflicts.push(["primary_expression", "module"], ["primary_expression", "internal_module"]);

AssertGrammarShape(
	Grammar.rules.arrow_function.members.slice(0, 2),
	[
		Optional(Word("async")),
		{type: "CHOICE", members: [{type: "FIELD", name: "parameter"}, {type: "SYMBOL", name: "_call_signature"}]}
	],
	"grammar.rules.arrow_function.members"
);

const [Async, ArrowParams] = Grammar.rules.arrow_function.members;

Grammar.rules.arrow_function.members.splice(
	0,
	2,
	{
		type: "CHOICE",
		members: [
			{type: "SEQ", members: [Async, ArrowParams]},
			{type: "SEQ", members: [Word("async"), {...ArrowParams.members[0], content: OperatorName("identifier")}]}
		]
	}
);

// 後置の `!` と `as`，`satisfies` と型の断言を，二項演算子と同じ優先順位の列で比べる（列に無い名前は比べれず，`a || b!` と `a || b as T` の左の二項演算が先に閉じる）
AssertGrammarShape(
	Grammar.rules.non_null_expression,
	{
		type: "PREC_LEFT",
		value: "unary",
		content: {type: "SEQ", members: [{type: "SYMBOL", name: "expression"}, {type: "STRING", value: "!"}]}
	},
	"grammar.rules.non_null_expression"
);

// 行頭の比較演算子は型引数を始めず，型だけを終える
const TypeEnd = {type: "SYMBOL", name: "_type_end"};

// 型の後の行頭の `(`，`[`，テンプレートは，型にも呼出・添字の対象にも続かずに次の文を始める（公式の文法では `as`，`satisfies` の式を呼び出せない）
for(const Name of ["as_expression", "satisfies_expression"]) {
	AssertGrammarShape(Grammar.rules[Name], {type: "PREC_LEFT", value: "binary", content: {type: "SEQ"}}, "grammar.rules." + Name);
	Grammar.rules[Name].content.members.push(Optional({type: "SYMBOL", name: "_operand_end"}, TypeEnd));
}

AssertGrammarShape(Grammar.rules.type_assertion, {type: "PREC_LEFT", value: "unary"}, "grammar.rules.type_assertion");
// `!` はメンバーの参照と，型の断言は前置の演算子と，`as`，`satisfies` は関係演算子と同じ強さに置く
Grammar.rules.non_null_expression.value = "member";

const Precedence = Grammar.precedences[0];

for(const [Name, Next] of [["unary", "unary_void"], ["binary", "binary_equality"]]) {
	const Idx = Precedence.findIndex(Entry => Entry.value === Next);
	if(Idx < 0 || Precedence.some(Entry => Entry.value === Name)) throw new Error("Grammar shape mismatch at precedence " + Name);
	Precedence.splice(Idx, 0, {type: "STRING", value: Name});
}

// 行頭の `(`，`<` は，メンバーの名前の後ではメソッドの仮引数・型引数へ続き，型の後では次のメンバー・文を始める
// 型の本体の名前の後の位置を外部スキャナーへ伝える為に，スキャナーが作らない外部トークンを置く（クラスのメンバーは，フィールド専用の文境界で分かる）
const MemberNameEnd = Optional({type: "SYMBOL", name: "_member_name_end"});

for(const Name of ["property_signature", "method_signature"]) {
	const Members = Grammar.rules[Name].members;
	const Idx = Members.findIndex(Member => Member.name === "name");
	AssertGrammarShape(
		Members.slice(Idx, Idx + 2),
		[{type: "FIELD", content: {type: "SYMBOL", name: "_property_name"}}, {type: "CHOICE"}],
		"grammar.rules." + Name + ".name"
	);
	Members[Idx] = {type: "SEQ", members: [Members[Idx], MemberNameEnd]};
	// 名前の後の `?` の後も，名前の後と同じ位置とする
	Members[Idx + 1] = {type: "SEQ", members: [Members[Idx + 1], MemberNameEnd]};
}

MarkExpressionEnds(Grammar);
MarkLeadingWords(Grammar, ["export_statement", "new_expression"], ["export", "new"]);
MarkSettledComments(Grammar);

// `asserts` の対象の後の `is` は，改行を越えて型述語を続ける（TypeScript の `parseAssertsTypePredicate`）
// `asserts` の無い型述語では改行で型を終える為，対象の後の位置を持つコピーを，`asserts` の型述語だけに使う
AssertGrammarShape(
	Grammar.rules.asserts,
	{
		type: "SEQ",
		members: [Word("asserts"), {type: "CHOICE", members: [{type: "SYMBOL", name: "type_predicate"}, Identifier, {}]}]
	},
	"grammar.rules.asserts"
);

AssertGrammarShape(
	Grammar.rules.type_predicate,
	{
		type: "SEQ",
		members: [
			{type: "FIELD", name: "name", content: {type: "CHOICE", members: [Identifier, {type: "SYMBOL", name: "this"}, {}]}},
			Word("is"),
			{type: "FIELD", name: "type"}
		]
	},
	"grammar.rules.type_predicate"
);

const [AssertedName, ...AssertedType] = Grammar.rules.type_predicate.members;
// 型述語の対象には値の名前を置く
const PredicateNames = [...AssertedName.content.members.slice(0, 2), ValueNames];

AssertedName.content.members = PredicateNames;

// `asserts` に続く `is` は，`asserts` を対象とする型述語の語なので，`asserts` の対象には置かない
const AssertedNames = structuredClone(PredicateNames);
const Words = AssertedNames.at(-1).content;

Words.members = Words.members.filter(Name => Name.value !== "is");

const AssertedNameEnd = {type: "SYMBOL", name: "_asserted_name_end"};

Grammar.rules._asserted_type_predicate = {
	type: "SEQ",
	members: [{...AssertedName, content: {type: "CHOICE", members: AssertedNames}}, Optional(AssertedNameEnd), ...AssertedType]
};

Grammar.rules.asserts.members[1].members = [
	{type: "ALIAS", content: {type: "SYMBOL", name: "_asserted_type_predicate"}, named: true, value: "type_predicate"},
	...AssertedNames
];

// 分割代入を閉じれる位置では，型の最後のメンバーの後の自動セミコロンが分割代入の読みを消さない様にする
const PatternEnd = {type: "SYMBOL", name: "_object_pattern_end"};
const PatternMembers = Grammar.rules.object_pattern.content.members;

AssertGrammarShape(PatternMembers.at(-1), Word("}"), "grammar.rules.object_pattern.end");
PatternMembers.splice(-1, 0, Optional(PatternEnd));
Grammar.externals.push(AssertedNameEnd, PatternEnd, TypeEnd, MappedEnd);

for(const Entries of Grammar.precedences) {
	const Idx = Entries.findIndex(Entry => Entry.name === "type_predicate");
	if(Idx > -1) Entries.splice(Idx, 0, {type: "SYMBOL", name: "_asserted_type_predicate"});
}

// 名前と `is` の並びは，型の演算子と其の対象でなく型述語と読む (TypeScript の `parseTypePredicatePrefix`)
Grammar.precedences.push(["_asserted_type_predicate", "type_predicate", "primary_type"].map(name => ({type: "SYMBOL", name})));

// コメントの中の改行を読む外部スキャナーの関数
const BrokenComment = `/**
 * 改行を含む囲みのコメントを越えた，同じ行に続く字への走査
 * コメントの後で行が終わる形と，改行に依らず文を終える \`}\`・入力の終わりでは，コメントの後の走査が文の区切を読む
 * 後続の空白とコメントの長さ N に対して O(N)
 * @param Lexer 空白以外の字に在る字句解析器
 * @param State 外部スキャナーの状態
 * @param IsSlash コメントでない \`/\` を越えたかの受渡先
 * @return 改行を含む囲みのコメントの後に，同じ行で次の字が続くなら true
 */
static bool ScanBrokenComment(TSLexer *Lexer, char *State, bool *IsSlash) {
	// 囲みのコメントと，其の中の改行の走査
	bool HasNewline = false;
	while(Lexer->lookahead == '/') {
		skip(Lexer);
		if(Lexer->lookahead != '*') {
			*IsSlash = Lexer->lookahead != '/';
			// 改行の後の，コメントでない記号かの返戻
			return HasNewline && *IsSlash;
		}
		// 文・メンバーを終えない時に，後のコメントから同じ判定を繰り返さない為の記録
		if(HasNewline) *State |= IN_COMMENTS;
		skip(Lexer);
		for(int32_t Last = 0; Lexer->lookahead && (Last != '*' || Lexer->lookahead != '/');) {
			Last = Lexer->lookahead;
			HasNewline |= IsLineEnd(Last);
			skip(Lexer);
		}
		if(!HasNewline) return false;
		skip(Lexer);
		// 同じ行の空白の走査
		for(; iswspace(Lexer->lookahead); skip(Lexer)) if(IsLineEnd(Lexer->lookahead)) return false;
	}
	// 区切を決める字が続くかの返戻
	return HasNewline && Lexer->lookahead && Lexer->lookahead != '}';
}

`;

// 型引数の適用の終わりを読む外部スキャナーの関数
const InstantiationScan = `/**
 * 式を始めない語の走査
 * O(1)
 * @param Lexer 語の先頭に在る字句解析器
 * @return 二項演算子の \`as\`, \`in\`, \`instanceof\`, \`satisfies\` か，文を続ける \`else\`, \`while\` なら true
 */
static bool ScanFollowingWord(TSLexer *Lexer) {
	// 先頭の字で決まる語の照合
	const char *Word = "instanceof";
	switch(Lexer->lookahead) {
		case 'a':
			Word = "as";
			break;
		case 'e':
			Word = "else";
			break;
		case 's':
			Word = "satisfies";
			break;
		case 'w':
			Word = "while";
	}
	const char *End = Word;
	for(; *End && Lexer->lookahead == *End; End++) skip(Lexer);
	// 語の全体が一致するかの返戻
	return !IsIdentifierPart(Lexer->lookahead) && (!*End || *Word == 'i' && End - Word == 2);
}

/**
 * 型引数の適用の終わりの走査
 * 後続の空白とコメントの長さ N に対して O(N)
 * @param Lexer 字句解析器
 * @return 型引数の適用と読む字が続くなら true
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
	Lexer->result_symbol = INSTANTIATION_END;
	switch(Char) {
		case '(':
		case '>':
		case '\`':
			// 呼出の実引数・タグ付テンプレートの開始と，比較の返戻
			return false;
		case '+':
		case '-':
		case '<':
			skip(Lexer);
			// 複合代入・シフトの演算子か，改行の後の増減の演算子かの返戻
			return Lexer->lookahead == '=' || Lexer->lookahead == Char && (HasNewline || Char == '<');
		case '"':
		case '#':
		case '\\'':
		case '@':
		case '[':
		case '{':
		case '~':
			// 改行の後の，次の文かの返戻
			return HasNewline;
		case '!':
			skip(Lexer);
			// 改行の後か，否定でなく不等価の演算子かの返戻
			return HasNewline || Lexer->lookahead == '=';
		case '.':
			skip(Lexer);
			// 改行の後か，数の始まりでなくメンバーの参照かの返戻
			return HasNewline || !iswdigit(Lexer->lookahead);
		case '/':
			// 改行の後か，正規表現でなく除算の演算子かの返戻
			return HasNewline || Lexer->lookahead != '=';
	}
	// 改行の後か，次の式を始めない記号・語かの返戻
	return HasNewline || !IsIdentifierPart(Char) || ScanFollowingWord(Lexer);
}

`;

// 共用ヘッダーを生成先へ取り込み，コピーしたスキャナーの相対パスに依存させない
// 上流の関数の中へ差し込む断片は，置換前の原文との照合を保ち上流の関数の中で書方が混ざらない様に，上流のインデント・空白の書方に合わせる
const Scanner = ReadSharedScanner(
	Src,
	[
		[
			"    ERROR_RECOVERY,",
			"    ERROR_RECOVERY,\n    CLASS_FIELD_AUTOMATIC_SEMICOLON,\n    INSTANTIATION_END,\n    MEMBER_NAME_END,\n    OPERAND_END,\n    EXPRESSION_END,\n    SETTLED_COMMENTS,\n    ASSERTED_NAME_END,\n    OBJECT_PATTERN_END,\n    TYPE_END,\n    MAPPED_END,"
		],
		[
			"        if (lexer->lookahead == '}') {\n            // Automatic semicolon",
			"        if (lexer->lookahead == '}') {\n            if (valid_symbols[OBJECT_PATTERN_END]) return false;\n            // Automatic semicolon"
		],
		[
			"    lexer->result_symbol = AUTOMATIC_SEMICOLON;",
			"    lexer->result_symbol = valid_symbols[CLASS_FIELD_AUTOMATIC_SEMICOLON]" +
			" ? CLASS_FIELD_AUTOMATIC_SEMICOLON : AUTOMATIC_SEMICOLON;"
		],
		// 省略出来る仮引数の `?` と `:` の間のコメントも，空白と同じく読み飛ばす
		[
			"        for (;;) {\n            if (!iswspace(lexer->lookahead)) {\n                break;\n            }\n            advance(lexer);\n        }\n",
			"        while (iswspace(lexer->lookahead) || lexer->lookahead == '/') {\n            const bool is_slash = lexer->lookahead == '/';\n            advance(lexer);\n" +
			"            if (!is_slash) {\n                continue;\n            }\n            const int32_t kind = lexer->lookahead;\n" +
			"            if (kind != '/' && kind != '*') {\n                return true;\n            }\n            advance(lexer);\n" +
			"            for (int32_t last = 0; lexer->lookahead && (kind == '/' ? lexer->lookahead != '\\n' : last != '*' || lexer->lookahead != '/');) {\n" +
			"                last = lexer->lookahead;\n                advance(lexer);\n            }\n            advance(lexer);\n        }\n"
		],
		// 数の始まりの `.` が続く `?` は，省略可能の連鎖でなく条件式の演算子である (`alpha ?.5 : 1`, ECMA-262 12.8)
		[
			"        if (lexer->lookahead == '?' || lexer->lookahead == '.') {\n            return false;\n        }\n\n" +
			"        lexer->mark_end(lexer);\n        lexer->result_symbol = TERNARY_QMARK;\n",
			"        if (lexer->lookahead == '?') {\n            return false;\n        }\n\n" +
			"        lexer->mark_end(lexer);\n        lexer->result_symbol = TERNARY_QMARK;\n\n" +
			"        if (lexer->lookahead == '.') {\n            advance(lexer);\n            return iswdigit(lexer->lookahead);\n        }\n"
		],
		// 行頭の囲みのコメントの後の `?` を，コメントを空白に含めて読まない
		[
			"                        if (lexer->lookahead == '/') {\n                            skip(lexer);\n                            break;\n",
			"                        if (lexer->lookahead == '/') {\n                            skip(lexer);\n" +
			"                            *scanned_comment = true;\n                            break;\n"
		],
		// メンバーの後の行頭の `{` は `static` のブロックだけを，宣言の語・名前空間の名前の後の行頭の `{` は束縛・本体だけを始める
		[
			"            if (valid_symbols[FUNCTION_SIGNATURE_AUTOMATIC_SEMICOLON]) {",
			"            if (valid_symbols[FUNCTION_SIGNATURE_AUTOMATIC_SEMICOLON] || valid_symbols[CLASS_FIELD_AUTOMATIC_SEMICOLON] ||\n" +
			"                valid_symbols[DECLARATION_WORD_END]) {"
		],
		// 続きを読めない位置の行頭の字は，次の文・メンバーを始める（クラスのメンバーは `(`，`<` で始まらない）
		[
			"    if (!scan_whitespace_and_comments(lexer, scanned_comment)) {\n        return false;\n    }\n",
			"    if (!scan_whitespace_and_comments(lexer, scanned_comment)) {\n" +
			"        return !CanContinue(lexer, '/', valid_symbols, is_after_end) && EndExpression(lexer, valid_symbols);\n    }\n\n" +
			"    if (valid_symbols[TYPE_END] && lexer->lookahead == '<') {\n        lexer->result_symbol = TYPE_END;\n        return true;\n    }\n\n" +
			"    if (valid_symbols[MAPPED_END] && (lexer->lookahead == '+' || lexer->lookahead == '-')) return false;\n\n" +
			"    if (IsAmbiguousStart(lexer->lookahead) &&\n" +
			"        (!valid_symbols[CLASS_FIELD_AUTOMATIC_SEMICOLON] || lexer->lookahead != '(' && lexer->lookahead != '<') &&\n" +
			"        !CanContinue(lexer, lexer->lookahead, valid_symbols, is_after_end)) {\n" +
			"        return EndExpression(lexer, valid_symbols);\n    }\n\n" +
			"    if (is_comment_break && valid_symbols[DECLARATION_WORD_END] && !IsAmbiguousStart(lexer->lookahead)) {\n        return false;\n    }\n"
		],
		[
			"            if (valid_symbols[LOGICAL_OR]) {\n                return false;\n            }\n            break;\n",
			"            return false;\n"
		],
		// 行頭の `is` は，`asserts` の対象の後では型述語を続ける
		[
			"            if (lexer->lookahead != 'n') {\n                return true;\n            }\n",
			"            if (valid_symbols[ASSERTED_NAME_END] && lexer->lookahead == 's') {\n                skip(lexer);\n" +
			"                return IsIdentifierPart(lexer->lookahead);\n            }\n" +
			"            if (lexer->lookahead != 'n') {\n                return true;\n            }\n"
		],
		// 数の始まりの `.` は，メンバーの参照へ続かずに次の文を始める
		["        case '.':\n", ""],
		[
			"        case ':':\n            return false;\n",
			"        case ':':\n            return false;\n\n" +
			"        case '.':\n            skip(lexer);\n            return iswdigit(lexer->lookahead);\n"
		],
		[
			"        bool ret = scan_automatic_semicolon(lexer, valid_symbols, &scanned_comment);",
			"        bool ret = scan_automatic_semicolon(lexer, valid_symbols, payload, &scanned_comment) && valid_symbols[lexer->result_symbol];"
		],
		[
			"        if (valid_symbols[AUTOMATIC_SEMICOLON]) {",
			"        if (valid_symbols[AUTOMATIC_SEMICOLON] || valid_symbols[CLASS_FIELD_AUTOMATIC_SEMICOLON]) {"
		],
		[
			"    if (valid_symbols[AUTOMATIC_SEMICOLON] || valid_symbols[FUNCTION_SIGNATURE_AUTOMATIC_SEMICOLON]) {",
			"    if (valid_symbols[AUTOMATIC_SEMICOLON] || valid_symbols[FUNCTION_SIGNATURE_AUTOMATIC_SEMICOLON]" +
			" || valid_symbols[CLASS_FIELD_AUTOMATIC_SEMICOLON] || valid_symbols[TYPE_END]) {"
		],
		[
			"static inline bool external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {\n",
			InstantiationScan + "static inline bool external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {\n" +
			"    if (valid_symbols[INSTANTIATION_END] && !valid_symbols[ERROR_RECOVERY]) {\n        return ScanInstantiationEnd(lexer);\n    }\n\n"
		],
		// 列挙の順を外部トークンの順に合わせる為，文字参照の名前をクラスのフィールドの区切の後から，其の前へ差し込む
		...GetScannerEdits(
			"ERROR_RECOVERY",
			"static bool scan_automatic_semicolon(TSLexer *lexer, const bool *valid_symbols, bool *scanned_comment) {",
			"!scan_whitespace_and_comments(lexer, scanned_comment)"
		),
		[
			"static bool scan_automatic_semicolon(TSLexer *lexer, const bool *valid_symbols, bool *scanned_comment) {\n",
			BrokenComment +
			"static bool scan_automatic_semicolon(TSLexer *lexer, const bool *valid_symbols, char *state, bool *scanned_comment) {\n    const bool is_after_end = *state & AFTER_END;\n"
		],
		// 改行を含む囲みのコメントの後は，改行の後と同じ判定で文・メンバーを終える (ECMA-262 12.4)
		[
			"    for (;;) {\n        if (lexer->lookahead == 0) {\n",
			"    bool is_comment_break = false;\n    bool is_slash = false;\n\n    for (;;) {\n        if (lexer->lookahead == 0) {\n"
		],
		[
			"        if (!iswspace(lexer->lookahead)) {\n            return false;\n        }\n",
			"        if (!iswspace(lexer->lookahead)) {\n            *scanned_comment = lexer->lookahead == '/';\n" +
			"            if (!ScanBrokenComment(lexer, state, &is_slash)) {\n                return false;\n            }\n" +
			"            is_comment_break = true;\n            break;\n        }\n"
		],
		[
			"        if (lexer->lookahead == '\\n') {\n            break;\n        }\n",
			"        if (IsLineEnd(lexer->lookahead)) {\n            break;\n        }\n"
		],
		[
			"    skip(lexer);\n\n    if (!scan_whitespace_and_comments(lexer, scanned_comment)) {\n",
			"    if (!is_comment_break) {\n        skip(lexer);\n    }\n\n" +
			"    if (is_slash || !scan_whitespace_and_comments(lexer, scanned_comment)) {\n"
		]
	],
	[
		["#include \"../../common/scanner.h\"", "#include \"tree_sitter/alloc.h\"\n#include \"../../common/scanner.h\""],
		...GetScannerStateEdits("payload", "buffer", "length"),
		["    return external_scanner_scan(payload, lexer, valid_symbols);", RunScanner]
	]
);

// 文法と外部スキャナーを同じ生成先へ出力する
FileSystem.mkdirSync(Output, {recursive: true});
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
