import {AssertGrammarShape} from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "UTF-8"));
// アノテーション型の宣言の `@` と `interface` は別のトークンで，間に空白とコメントを置ける
const AnnotationType = Grammar.rules.annotation_type_declaration.members;

AssertGrammarShape(AnnotationType[1], {type: "STRING", value: "@interface"}, "annotation_type_declaration.members.1");
// 修飾子の後の `@` は次のアノテーションと型宣言の両方を始めれる
Grammar.conflicts.push(["modifiers"]);

// 列挙定数を修飾出来るのはアノテーションだけで，型宣言の修飾子は名前として読む
const EnumModifiers = Grammar.rules.enum_constant.members[0].members;

AssertGrammarShape(EnumModifiers[0], {type: "SYMBOL", name: "modifiers"}, "enum_constant.modifiers");
Grammar.rules._enum_modifiers = {type: "REPEAT1", content: {type: "SYMBOL", name: "_annotation"}};
EnumModifiers[0] = {type: "ALIAS", content: {type: "SYMBOL", name: "_enum_modifiers"}, named: true, value: "modifiers"};

AnnotationType[1] = {
	type: "CHOICE",
	members: [AnnotationType[1], {type: "SEQ", members: [{type: "STRING", value: "@"}, {type: "STRING", value: "interface"}]}]
};

// 括弧で囲む名前の後の更新は，後続の演算子に依らず後置と読む (`(a)-- - b * c`)
AssertGrammarShape(
	Grammar.rules.update_expression,
	{
		type: "PREC_LEFT",
		content: {
			type: "CHOICE",
			members: [
				{},
				{},
				{type: "SEQ", members: [{type: "STRING", value: "++"}, {}]},
				{type: "SEQ", members: [{type: "STRING", value: "--"}, {}]}
			]
		}
	},
	"update_expression"
);

for(const Idx of [2, 3]) {
	const Prefix = Grammar.rules.update_expression.content.members[Idx];
	Grammar.rules.update_expression.content.members[Idx] = {type: "PREC_DYNAMIC", value: -1, content: Prefix};
}

// 可変長の仮引数・レコードパターン・コンストラクターの本体の構造を変えず，元の読取条件を確かめる
AssertGrammarShape(
	Grammar,
	{
		name: "java",
		rules: {
			spread_parameter: {
				type: "SEQ",
				members: [
					{type: "CHOICE", members: [{type: "SYMBOL", name: "modifiers"}, {type: "BLANK"}]},
					{type: "SYMBOL", name: "_unannotated_type"},
					{type: "STRING", value: "..."},
					{type: "REPEAT", content: {type: "SYMBOL", name: "_annotation"}},
					{type: "SYMBOL", name: "variable_declarator"}
				]
			},
			record_pattern: {
				type: "SEQ",
				members: [
					{
						type: "CHOICE",
						members:
						[{type: "SYMBOL", name: "identifier"}, {type: "SYMBOL", name: "_reserved_identifier"}, {type: "SYMBOL", name: "generic_type"}]
					},
					{type: "SYMBOL", name: "record_pattern_body"}
				]
			},
			constructor_body: {
				type: "SEQ",
				members: [
					{type: "STRING", value: "{"},
					{type: "CHOICE", members: [{type: "SYMBOL", name: "explicit_constructor_invocation"}, {type: "BLANK"}]},
					{type: "REPEAT", content: {type: "SYMBOL", name: "statement"}},
					{type: "STRING", value: "}"}
				]
			},
			record_pattern_component: {
				type: "CHOICE",
				members: [
					{type: "SYMBOL", name: "underscore_pattern"},
					{
						type: "SEQ",
						members: [
							{type: "SYMBOL", name: "_unannotated_type"},
							{type: "CHOICE", members: [{type: "SYMBOL", name: "identifier"}, {type: "SYMBOL", name: "_reserved_identifier"}]}
						]
					}
				]
			}
		}
	},
	"grammar"
);

// 可変長の仮引数の `...` の前の型アノテーション (`String @Alpha ... count`) を，`...` の後と同じアノテーションの並びで読む
Grammar.rules.spread_parameter.members.splice(2, 0, structuredClone(Grammar.rules.spread_parameter.members[3]));
// レコードパターンの型を，修飾した型の名前 (`Outer.Box(int count)`) でも読む
Grammar.rules.record_pattern.members[0].members.push({type: "SYMBOL", name: "scoped_type_identifier"});

// レコードパターンの成分の修飾子 (`@Alpha Box count`, `final int count`) を，ローカル変数の宣言と同じ修飾子のノードで読む
Grammar.rules.record_pattern_component.members[1].members.unshift(
	{type: "CHOICE", members: [{type: "SYMBOL", name: "modifiers"}, {type: "BLANK"}]}
);

// コンストラクターの本体の明示的なコンストラクター呼出の前の文 (`{ check(count); this(count, 0); }`) を，呼出の後と同じ文の並びで読む
Grammar.rules.constructor_body.members.splice(
	1,
	2,
	structuredClone(Grammar.rules.constructor_body.members[2]),
	{
		type: "CHOICE",
		members: [
			{type: "SEQ", members: [Grammar.rules.constructor_body.members[1].members[0], Grammar.rules.constructor_body.members[2]]},
			{type: "BLANK"}
		]
	}
);

// JLS 3.9 の予約語（`try`, `catch` 等）を，其の語を受理しない位置でも識別子として読まない（`record` 等の文脈依存の語は含めない）
AssertGrammarShape(Grammar.reserved, undefined, "grammar.reserved");
Grammar.reserved = JSON.parse(FileSystem.readFileSync(new URL("reserved-java.json", import.meta.url), "UTF-8")).reserved;

// ラベルは式の名前と同じく文脈依存の語を取る
const Label = Grammar.rules.labeled_statement.members;

AssertGrammarShape(Label[0], {type: "SYMBOL", name: "identifier"}, "labeled_statement.name");
Label[0] = {type: "CHOICE", members: [Label[0], {type: "SYMBOL", name: "_reserved_identifier"}]};

// モジュール宣言の語は型名にも使える為，文頭で式とローカル変数の宣言の両方を読む
const ModuleParts = Grammar.rules.module_declaration.members;
const TypeName = Grammar.rules._simple_type.members[4];

AssertGrammarShape(TypeName, {type: "ALIAS", value: "type_identifier", content: {name: "identifier"}}, "_simple_type.name");

const ModuleWord =
{type: "CHOICE", members: [ModuleParts[1].members[0], ModuleParts[2], Grammar.rules.provides_module_directive.members[2]]};

const [Contextual, Yield] = Grammar.rules._reserved_identifier.members;
const Reserved = Contextual.content.content;

AssertGrammarShape(Contextual, {type: "PREC", content: {type: "ALIAS", value: "identifier"}}, "_reserved_identifier.name");
AssertGrammarShape(Yield, {type: "ALIAS", value: "identifier", content: {value: "yield"}}, "_reserved_identifier.yield");
AssertGrammarShape(ModuleWord.members, Array(3).fill({type: "STRING"}), "module_declaration.words");
AssertGrammarShape(Grammar.rules.scoped_type_identifier.members[0].members[0], TypeName, "scoped_type_identifier.name");
AssertGrammarShape(Grammar.rules.generic_type.content.members[0].members[0], TypeName, "generic_type.name");
Reserved.members = Reserved.members.filter(Word => !ModuleWord.members.some(Member => Member.value === Word.value));
Grammar.rules._reserved_identifier.members.push({...Yield, content: ModuleWord});
Grammar.rules._module_type_name = {...TypeName, content: ModuleWord};

// 型の宣言名に使えない語も，パッケージ名やクラスリテラルの修飾側には現れる
Grammar.rules._restricted_qualifier =
{type: "CHOICE", members: [{...Contextual, content: {...TypeName, content: Reserved}}, {...TypeName, content: Yield.content}]};

const Qualifier = {type: "SYMBOL", name: "_restricted_qualifier"};
const TypeStart = {type: "CHOICE", members: [TypeName, {type: "SYMBOL", name: "_module_type_name"}]};

Grammar.rules._simple_type.members[4] = TypeStart;
Grammar.rules.scoped_type_identifier.members[0].members[0] = {type: "CHOICE", members: [TypeStart, Qualifier]};

const Literal = Grammar.rules.class_literal.content.members;

Literal[0] = {type: "CHOICE", members: [Literal[0], Qualifier]};
Grammar.rules.generic_type.content.members[0].members[0] = TypeStart;

// 文頭の `yield` に始まる `yield` 文とも，其の名前の式とも読める形 (`yield -1;`, `yield (a);`) は，JLS 14.21 に従い `yield` 文と読む
// 元の文法が前置の符号の式の優先度を１つ下げる為，其れを上回る優先度を付ける
AssertGrammarShape(
	Grammar.rules.yield_statement,
	{type: "SEQ", members: [{value: "yield"}, {name: "expression"}, {value: ";"}]},
	"yield_statement"
);

Grammar.rules.yield_statement = {type: "PREC_DYNAMIC", value: 2, content: Grammar.rules.yield_statement};

// 宣言・式と型名の区別は，修飾側の語に続く構文で決める
Grammar.conflicts.push(
	["_reserved_identifier", "_module_type_name"],
	["_reserved_identifier", "_restricted_qualifier"],
	["module_declaration", "_module_type_name"]
);

// 予約語の `_` を，JLS 6.1 が名前の無い変数を許す位置（ラムダの仮引数・パターン）で，元の文法と同じ `identifier` のノードとして読む
const LambdaParameters = Grammar.rules.lambda_expression.members[0].content;
const InferredNames = Grammar.rules.inferred_parameters.members[1];
const PatternParts = Grammar.rules.record_pattern_component.members[1].members;
const InstanceofName = Grammar.rules.instanceof_expression.content.members[3].members[0].members[1].members[0];

AssertGrammarShape(
	LambdaParameters.members.map(Member => Member.name),
	["identifier", "formal_parameters", "inferred_parameters", "_reserved_identifier"],
	"lambda_expression.parameters"
);

AssertGrammarShape(InstanceofName.name, "name", "instanceof_expression.name");

const UnnamedNames = [
	InferredNames.members[0],
	InferredNames.members[1].content.members[1],
	Grammar.rules.type_pattern.members[1],
	PatternParts[PatternParts.length - 1],
	InstanceofName.content
];

for(const Names of UnnamedNames) {
	AssertGrammarShape(Names.members.map(Member => Member.name), ["identifier", "_reserved_identifier"], "unnamed variable name");
}

for(const Names of [LambdaParameters, ...UnnamedNames]) {
	Names.members.push({type: "ALIAS", content: {type: "STRING", value: "_"}, named: true, value: "identifier"});
}

/**
 * 規則の中の記号の参照を置き換えた複製を返す関数
 * 規則の大きさ N に対して O(N)
 * @param {object} Rule 複製する規則
 * @param {string} Name 置き換える記号の名前
 * @param {object} Replacement 置き換えた後の規則
 * @return {object} 置き換えた規則の複製
 */
function ReplaceSymbol(Rule, Name, Replacement) {
	// 置き換える参照の返戻
	if(Rule.type === "SYMBOL" && Rule.name === Name) return structuredClone(Replacement);
	const Copy = {...Rule};
	if(Rule.members) Copy.members = Rule.members.map(Member => ReplaceSymbol(Member, Name, Replacement));
	if(Rule.content) Copy.content = ReplaceSymbol(Rule.content, Name, Replacement);
	// 子を置き換えた複製の返戻
	return Copy;
}

// 名前の無い変数を許さない宣言（JLS 8.3 のフィールド，8.4.1 の仮引数と可変長の仮引数，8.10.1 のレコードの成分，9.3 の定数）の名前の `_` を，`underscore_pattern` と読まずエラーとする
// 名前の無い変数を許すローカル変数・`for`・`try` のリソース・`catch`・ラムダの仮引数 (JLS 6.1) は元の規則を保ち，名前を限る規則も元の公開ノードの型で読む
const NamedId = structuredClone(Grammar.rules._variable_declarator_id);

AssertGrammarShape(
	NamedId.members[0].content.members.map(Member => Member.name),
	["identifier", "_reserved_identifier", "underscore_pattern"],
	"_variable_declarator_id.name"
);

NamedId.members[0].content.members.pop();
Grammar.rules._named_variable_declarator_id = NamedId;

Grammar.rules._named_variable_declarator = ReplaceSymbol(
	Grammar.rules.variable_declarator,
	"_variable_declarator_id",
	{type: "SYMBOL", name: "_named_variable_declarator_id"}
);

const NamedDeclarator =
{type: "ALIAS", content: {type: "SYMBOL", name: "_named_variable_declarator"}, named: true, value: "variable_declarator"};

Grammar.rules._named_variable_declarator_list =
ReplaceSymbol(Grammar.rules._variable_declarator_list, "variable_declarator", NamedDeclarator);

for(const Name of ["field_declaration", "constant_declaration"]) {
	Grammar.rules[Name] =
	ReplaceSymbol(Grammar.rules[Name], "_variable_declarator_list", {type: "SYMBOL", name: "_named_variable_declarator_list"});
}

Grammar.rules.spread_parameter = ReplaceSymbol(Grammar.rules.spread_parameter, "variable_declarator", NamedDeclarator);

Grammar.rules._named_formal_parameter = ReplaceSymbol(
	Grammar.rules.formal_parameter,
	"_variable_declarator_id",
	{type: "SYMBOL", name: "_named_variable_declarator_id"}
);

Grammar.rules._named_formal_parameters = ReplaceSymbol(
	Grammar.rules.formal_parameters,
	"formal_parameter",
	{type: "ALIAS", content: {type: "SYMBOL", name: "_named_formal_parameter"}, named: true, value: "formal_parameter"}
);

for(const Name of ["_method_declarator", "_constructor_declarator", "record_declaration"]) {
	Grammar.rules[Name] = ReplaceSymbol(
		Grammar.rules[Name],
		"formal_parameters",
		{type: "ALIAS", content: {type: "SYMBOL", name: "_named_formal_parameters"}, named: true, value: "formal_parameters"}
	);
}

// モジュールのインポート (`import module java.base;`, JLS 7.5.5) と，パターンを並べる `case` (`case Alpha _, Beta _ ->`)・`case null, default` (JLS 14.11.1) を読む
AssertGrammarShape(
	Grammar.rules.import_declaration,
	{
		type: "SEQ",
		members: [{type: "STRING", value: "import"}, {}, {type: "SYMBOL", name: "_name"}, {}, {type: "STRING", value: ";"}]
	},
	"import_declaration"
);

const [Import, Static, ImportName, Asterisk, End] = Grammar.rules.import_declaration.members;

Grammar.rules.import_declaration.members = [
	Import,
	{
		type: "CHOICE",
		members: [
			{type: "SEQ", members: [Static, ImportName, Asterisk]},
			{type: "SEQ", members: [{type: "STRING", value: "module"}, ImportName]}
		]
	},
	End
];

AssertGrammarShape(
	Grammar.rules.switch_label.members[0],
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "case"},
			{
				type: "CHOICE",
				members: [
					{type: "SYMBOL", name: "pattern"},
					{
						type: "SEQ",
						members: [
							{type: "SYMBOL", name: "expression"},
							{type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, {type: "SYMBOL", name: "expression"}]}}
						]
					}
				]
			},
			{type: "CHOICE", members: [{type: "SYMBOL", name: "guard"}, {type: "BLANK"}]}
		]
	},
	"switch_label.members.0"
);

const CaseLabels = Grammar.rules.switch_label.members[0].members[1].members;
const [Pattern, Constants] = CaseLabels;

CaseLabels[0] = {
	type: "SEQ",
	members: [Pattern, {type: "REPEAT", content: {type: "SEQ", members: [Constants.members[1].content.members[0], Pattern]}}]
};

CaseLabels.push(
	{
		type: "SEQ",
		members: [{type: "SYMBOL", name: "null_literal"}, Constants.members[1].content.members[0], {type: "STRING", value: "default"}]
	}
);

// `case null` の後のカンマ迄は，値の並びとも読む
Grammar.conflicts.push(["_literal", "switch_label"]);
// 型のパターンの修飾子 (`case final Box count`, `o instanceof @Alpha final Box count`) を，ローカル変数の宣言と同じ並びで読む (JLS 14.30.1)
Grammar.rules.type_pattern.members.unshift({type: "CHOICE", members: [{type: "SYMBOL", name: "modifiers"}, {type: "BLANK"}]});

const InstanceofFinal = Grammar.rules.instanceof_expression.content.members[2];

AssertGrammarShape(
	InstanceofFinal,
	{type: "CHOICE", members: [{type: "STRING", value: "final"}, {type: "BLANK"}]},
	"instanceof_expression.final"
);

InstanceofFinal.members.push(
	{type: "SEQ", members: [{type: "REPEAT1", content: {type: "SYMBOL", name: "_annotation"}}, InstanceofFinal.members[0]]}
);

// テキストブロックの本文の `//` をコメントと読まない様に，本文の字を，通常の文字列の本文と同じくコメントより優先して読む
const TextBlockFragment = Grammar.rules._multiline_string_fragment.members;

AssertGrammarShape(
	Grammar.rules.string_fragment,
	{type: "IMMEDIATE_TOKEN", content: {type: "PREC", value: 1, content: TextBlockFragment[0]}},
	"string_fragment"
);

TextBlockFragment[0] = Grammar.rules.string_fragment;

// 上位型を限定した参照の名前と super を，メソッドの名前の前で読む
const Reference = Grammar.rules.method_reference.members;

AssertGrammarShape(Reference[0], {type: "CHOICE"}, "method_reference");

// フィールド参照と同じ限定部を使い，末尾をメソッド名に限る
Grammar.rules.method_reference = {
	type: "CHOICE",
	members: [
		Grammar.rules.method_reference,
		{
			type: "SEQ",
			members: [
				{type: "SYMBOL", name: "primary_expression"},
				Grammar.rules.field_access.members[1].members[0],
				Reference[1],
				Reference[2],
				Reference[3].members[1]
			]
		}
	]
};

// 代入先の変数を囲む括弧は，内側も代入先に限る
const Destination = Grammar.rules.assignment_expression.content.members[0];

AssertGrammarShape(Destination, {type: "FIELD", name: "left", content: {type: "CHOICE"}}, "assignment_expression");

Grammar.rules._parenthesized_variable =
{type: "SEQ", members: [{type: "STRING", value: "("}, Destination.content, {type: "STRING", value: ")"}]};

Destination.content.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_parenthesized_variable"}, named: true, value: "parenthesized_expression"}
);

// 閉じ括弧の後で代入・式・型変換・ラムダの何れかが決まる
Grammar.conflicts.push(
	["_parenthesized_variable", "primary_expression"],
	["_parenthesized_variable", "inferred_parameters", "primary_expression"],
	["_parenthesized_variable", "_unannotated_type", "inferred_parameters", "primary_expression"]
);

// 参照型への型変換は符号の付いた式を対象に取れない為，括弧の後の `+`，`-` を二項の演算子と読む方を優先する (JLS 15.16)
for(const [Idx, Operator] of ["+", "-"].entries()) {
	const Signed = Grammar.rules.unary_expression.members[Idx];
	AssertGrammarShape(
		Signed,
		{type: "PREC_LEFT", content: {type: "SEQ", members: [{content: {value: Operator}}, {type: "FIELD"}]}},
		"unary_expression"
	);
	Grammar.rules.unary_expression.members[Idx] = {type: "PREC_DYNAMIC", value: -1, content: Signed};
}

// 拡張した文法の出力
FileSystem.mkdirSync(Output, {recursive: true});
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");
