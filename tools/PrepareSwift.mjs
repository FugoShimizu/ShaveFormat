import {AssertGrammarShape} from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "UTF-8"));

// 文法の更新で編集の前提が変わった場合は，生成前に失敗させる
AssertGrammarShape(Grammar.name, "swift", "grammar.name");

// 空白を挟まない行継続も，空白を挟む物と同じく LF と CRLF を１つの改行として読む
const Escape = Grammar.rules._escaped_identifier;

AssertGrammarShape(Escape, {type: "PATTERN", value: "\\\\[0\\\\tnr\"'\\n]"}, "_escaped_identifier");
Escape.value = "\\\\([0\\\\tnr\"']|\\r?\\n)";
// 固定の綴りを持つ匿名の子を保ち，親クラスの参照を名前付の葉にしない
AssertGrammarShape(Grammar.rules.super_expression, {type: "STRING", value: "super"}, "super_expression");
Grammar.rules.super_expression = {type: "SEQ", members: [Grammar.rules.super_expression]};

// 型だけの式の終端と，型引数を伴うメンバーの呼出の優先順位を加えても，型引数を比較の連鎖より優先する
const TypeArguments = Grammar.rules.type_arguments;

AssertGrammarShape(
	TypeArguments,
	{
		type: "PREC_LEFT",
		content: {
			type: "PREC_DYNAMIC",
			value: 1,
			content: {type: "SEQ", members: [{type: "STRING", value: "<"}, {type: "SEQ"}, {type: "STRING", value: ">"}]}
		}
	},
	"type_arguments"
);

// 条件を閉じる読みの優先度を加えても大小関係を保つ
const ConditionPriority = 1;

TypeArguments.content.value = 3 + ConditionPriority;

AssertGrammarShape(
	Grammar.rules.tuple_expression,
	{
		type: "PREC_RIGHT",
		content: {
			type: "SEQ",
			members:
			[{type: "STRING", value: "("}, {type: "CHOICE", members: [{type: "SEQ"}, {type: "BLANK"}]}, {type: "STRING", value: ")"}]
		}
	},
	"grammar.rules.tuple_expression"
);

AssertGrammarShape(Grammar.rules._type_level_declaration, {type: "CHOICE"}, "grammar.rules._type_level_declaration");
AssertGrammarShape(Grammar.rules._protocol_member_declaration, {type: "CHOICE"}, "grammar.rules._protocol_member_declaration");
AssertGrammarShape(Grammar.rules._attribute_argument, {type: "CHOICE"}, "grammar.rules._attribute_argument");
AssertGrammarShape(Grammar.rules.type_constraints, {type: "PREC_RIGHT"}, "grammar.rules.type_constraints");

AssertGrammarShape(
	Grammar.rules.type_modifiers,
	{type: "REPEAT1", content: {type: "SYMBOL", name: "attribute"}},
	"type_modifiers"
);

AssertGrammarShape(
	Grammar.rules._prefix_unary_operator,
	{type: "PREC_RIGHT", content: {type: "CHOICE"}},
	"_prefix_unary_operator"
);

AssertGrammarShape(Grammar.rules.precedence_group_attribute, {type: "SEQ"}, "precedence_group_attribute");

// 条件コンパイルの条件の関数の呼出を，通常の呼出でなくディレクティブの条件として読む
AssertGrammarShape(
	Grammar.rules._compilation_condition,
	{type: "PREC_RIGHT", content: {type: "CHOICE"}},
	"_compilation_condition"
);

const CompilationConditions = Grammar.rules._compilation_condition.content.members;
const ImportCondition = CompilationConditions.find(Condition => Condition.members?.[0].value === "canImport");

AssertGrammarShape(
	ImportCondition,
	{type: "SEQ", members: [{value: "canImport"}, {value: "("}, {type: "SEQ"}, {type: "CHOICE"}, {value: ")"}]},
	"_compilation_condition.canImport"
);

const CompilerVersion = CompilationConditions.find(Condition => Condition.members?.[0].value === "swift");

AssertGrammarShape(
	CompilerVersion,
	{type: "SEQ", members: [{value: "swift"}, {value: "("}, {type: "SYMBOL"}, {type: "SEQ"}, {value: ")"}]},
	"_compilation_condition.swift"
);

// 名前又は修飾名，比較演算子を伴えるバージョン，文字列リテラルの何れかの，ラベルを伴える実引数
const ConditionArg = {
	type: "SEQ",
	members: [
		{
			type: "CHOICE",
			members: [{type: "SEQ", members: [{type: "SYMBOL", name: "simple_identifier"}, {type: "STRING", value: ":"}]}, {type: "BLANK"}]
		},
		{
			type: "CHOICE",
			members: [
				ImportCondition.members[2],
				{type: "SEQ", members: [{type: "CHOICE", members: [CompilerVersion.members[2], {type: "BLANK"}]}, CompilerVersion.members[3]]},
				{type: "SYMBOL", name: "line_string_literal"}
			]
		}
	]
};

Grammar.rules._condition_argument = ConditionArg;

// 元の文法が固定の名前だけを読む条件の関数を，任意の名前と実引数で読み，`hasFeature`・`hasAttribute` の構文木は元の文法の形に保つ
// 次の行の `(` は後続の文を始める為，同じ行の `(` の前の位置を外部スキャナーが伝える
const NamedConditions = ["hasFeature", "hasAttribute"].map(Name => ({type: "STRING", value: Name}));

AssertGrammarShape(
	CompilationConditions.splice(8, 2),
	NamedConditions.map(
		Name => (
			{
				type: "SEQ",
				members: [Name, {type: "STRING", value: "("}, {type: "SYMBOL", name: "simple_identifier"}, {type: "STRING", value: ")"}]
			}
		)
	),
	"_compilation_condition.hasFeature"
);

CompilationConditions.push(
	...[...NamedConditions, {type: "SYMBOL", name: "simple_identifier"}].map(
		Name => (
			{
				type: "SEQ",
				members: [
					Name,
					{type: "SYMBOL", name: "_condition_call_start"},
					{type: "STRING", value: "("},
					{type: "SYMBOL", name: "_condition_argument"},
					{
						type: "REPEAT",
						content: {type: "SEQ", members: [{type: "STRING", value: ","}, {type: "SYMBOL", name: "_condition_argument"}]}
					},
					{type: "STRING", value: ")"}
				]
			}
		)
	)
);

// 実引数の並びは末尾のカンマを取れる
for(const Condition of CompilationConditions) {
	if(Condition.members?.at(-1).value !== ")" || Condition.members[0].value === "(") continue;
	// 条件の関数名も，実引数が続かなければ単独のフラグである
	if(Condition.members[1].value === "(") {
		CompilationConditions.push({type: "ALIAS", content: Condition.members[0], named: true, value: "simple_identifier"});
		Condition.members.splice(1, 0, {type: "SYMBOL", name: "_condition_call_start"});
	}
	Condition.members.splice(-1, 0, {type: "CHOICE", members: [{type: "STRING", value: ","}, {type: "BLANK"}]});
}

Grammar.externals.push({type: "SYMBOL", name: "_condition_call_start"});

// 正規表現の範囲は，エスケープ・括弧の対応・`#` の数に依る為，外部スキャナーが公式のトークンの規則で１つのトークンとして読む
const RegexForms =
["_extended_regex_literal", "_multiline_regex_literal", "_oneline_regex_literal", "_multi_hash_regex_literal"];

AssertGrammarShape(
	Grammar.rules.regex_literal,
	{type: "CHOICE", members: RegexForms.map(Name => ({type: "SYMBOL", name: Name}))},
	"grammar.rules.regex_literal"
);

for(const Name of ["regex_literal", ...RegexForms]) delete Grammar.rules[Name];

Grammar.externals.find(Token => Token.name === "_multi_hash_regex_literal").name = "regex_literal";

// 配列・辞書・タプルの先頭の要素の空のタプルは，元の文法が型だけの読みを残す為，式の読みを補い，両方の読みが成り立てば元の文法と同じ型とする
const TupleElements = Grammar.rules.tuple_expression.content.members[1].members[0];

Grammar.rules._first_empty_tuple = {
	type: "PREC_DYNAMIC",
	value: -2,
	content: {type: "SEQ", members: [{type: "STRING", value: "("}, {type: "STRING", value: ")"}]}
};

const FirstEmptyTuple =
{type: "ALIAS", content: {type: "SYMBOL", name: "_first_empty_tuple"}, named: true, value: "tuple_expression"};

for(
	const [Element, Name] of [
		[TupleElements.members[0].members[1], "value"],
		[Grammar.rules.array_literal.members[1].members[0].members[0], "element"],
		[Grammar.rules._dictionary_literal_item.members[0], "key"]
	]
) {
	AssertGrammarShape(
		Element,
		{type: "FIELD", name: Name, content: {type: "SYMBOL", name: "_expression"}},
		"grammar.rules.first_element." + Name
	);
	Element.content = {type: "CHOICE", members: [Element.content, FirstEmptyTuple]};
}

// 束縛のパターンは，式を許さない所でも要素の無いタプルを取れる
const PatternParts = Grammar.rules._universally_allowed_pattern.members;

AssertGrammarShape(PatternParts[1], {type: "SYMBOL", name: "_tuple_pattern"}, "_universally_allowed_pattern.tuple");
PatternParts.push(FirstEmptyTuple);

// 属性・修飾子を伴うマクロの呼出は，修飾子と呼出を纏めた１つの宣言のノードとし，関数の本体でも同じ形で読む
const MacroHosts = [Grammar.rules._top_level_statement.members, Grammar.rules._freestanding_member.members];
const AttributedMacro = {type: "SYMBOL", name: "_attributed_macro"};
const MacroDeclaration = {type: "ALIAS", content: AttributedMacro, named: true, value: "macro_declaration"};

for(const [Idx, Members] of MacroHosts.entries()) {
	AssertGrammarShape(Members[3], AttributedMacro, "attributed_macro." + Idx);
	Members[3] = MacroDeclaration;
}

AssertGrammarShape(
	Grammar.rules._attributed_macro,
	{type: "SEQ", members: [{type: "SYMBOL", name: "modifiers"}, {type: "SYMBOL", name: "macro_invocation"}]},
	"_attributed_macro"
);

AssertGrammarShape(Grammar.rules._local_declaration, {type: "CHOICE"}, "grammar.rules._local_declaration");

Grammar.rules._local_macro_invocation =
{type: "SEQ", members: [{type: "SYMBOL", name: "_locally_permitted_modifiers"}, {type: "SYMBOL", name: "macro_invocation"}]};

Grammar.rules._local_declaration.members.push(
	{...MacroDeclaration, content: {type: "SYMBOL", name: "_local_macro_invocation"}}
);

// ローカルの宣言が修飾子を共有する既存の衝突に，マクロの宣言を加える
for(const Conflict of Grammar.conflicts) if(Conflict.includes("_local_class_declaration")) {
	Conflict.push("_local_macro_invocation");
}

// 実行分離の修飾子は，ローカルの宣言でも型のメンバーと同じノードで読む
AssertGrammarShape(
	Grammar.rules.member_modifier,
	{
		type: "CHOICE",
		members: [
			{},
			{},
			{},
			{type: "PREC_DYNAMIC", value: 2, content: {type: "SEQ", members: [{type: "STRING", value: "nonisolated"}, {type: "CHOICE"}]}}
		]
	},
	"grammar.rules.member_modifier"
);

AssertGrammarShape(
	Grammar.rules._locally_permitted_modifier,
	{
		type: "CHOICE",
		members: [{}, {}, {}, {type: "ALIAS", content: {name: "_nonisolated_unsafe_modifier"}, value: "member_modifier"}]
	},
	"grammar.rules._locally_permitted_modifier"
);

// 元の文法が `nonisolated(unsafe)` だけを読む規則は，全ての形を読む此の規則に置き換える
delete Grammar.rules._nonisolated_unsafe_modifier;
Grammar.conflicts = Grammar.conflicts.filter(Conflict => !Conflict.includes("_nonisolated_unsafe_modifier"));
Grammar.rules._isolation_modifier = Grammar.rules.member_modifier.members.pop();
Grammar.rules._locally_permitted_modifier.members[3].content.name = "_isolation_modifier";
// 宣言・型・文の見出として続かない語は名前として読む
AssertGrammarShape(Grammar.rules._contextual_simple_identifier, {type: "CHOICE"}, "_contextual_simple_identifier");

Grammar.rules._contextual_simple_identifier.members.push(
	...["any", "macro", "some", "yield"].map(value => ({type: "STRING", value}))
);

Grammar.conflicts.push(
	["type_modifiers"],
	["_contextual_simple_identifier", "_isolation_modifier"],
	["_contextual_simple_identifier", "existential_type"],
	["_contextual_simple_identifier", "opaque_type"],
	["_contextual_simple_identifier", "_optionally_valueful_control_keyword"],
	["_contextual_simple_identifier", "type_modifiers"]
);

// 診断の語と，閉括弧迄の実引数を，外部スキャナーが１つの匿名の葉として返す
const Diagnostic = Grammar.rules.diagnostic.content.members;
const DiagnosticWords = ["error", "warning", "sourceLocation"];

AssertGrammarShape(
	Diagnostic,
	[
		{type: "SYMBOL", name: "_hash_symbol"},
		{type: "CHOICE", members: DiagnosticWords.map(Name => ({type: "PATTERN", value: Name + "([^\\r\\n]*)"}))}
	],
	"diagnostic"
);

Diagnostic[1] = {type: "ALIAS", content: {type: "SYMBOL", name: "_diagnostic_text"}, named: false, value: "diagnostic_text"};

// 行末で終わるディレクティブの次の行の `{` は，前の構文の続きでなく新しい文を始める（ディレクティブの範囲を行末迄に保つ為，区切は其の外に置く）
for(
	const [Host, Names] of [
		["_local_statement", ["directive", "diagnostic"]],
		["_top_level_statement", ["directive", "diagnostic"]],
		["_braced_statement_and_directive", ["directive"]],
		["_bare_control_transfer_and_directive", ["directive"]],
		["_bare_control_transfer_and_diagnostic", ["diagnostic"]]
	]
) {
	const {members} = Grammar.rules[Host];
	for(const Name of Names) {
		const Idx = members.findIndex(Item => Item.type === "SYMBOL" && Item.name === Name);
		if(Idx < 0) throw new Error("Swift directive host shape mismatch: " + Host);
		members[Idx] =
		{type: "SEQ", members: [members[Idx], {type: "CHOICE", members: [{type: "SYMBOL", name: "_brace_line_end"}, {type: "BLANK"}]}]};
	}
}

// 条件コンパイルで囲んだ属性の並びは，後続の宣言の修飾子として読む（分岐の境界は通常のディレクティブと同じノードにする）
AssertGrammarShape(
	Grammar.rules.directive,
	{
		type: "PREC_RIGHT",
		value: -3,
		content: {type: "CHOICE", members: [{type: "SEQ"}, {type: "SEQ"}, {type: "SEQ"}, {type: "SEQ"}]}
	},
	"grammar.rules.directive"
);

// 上流は，属性の前の `#if` を前の文と読み，後のディレクティブだけを属性に付ける
const PermittedModifiers = Grammar.rules._locally_permitted_modifiers.content.members;
const AttributeSymbol = {type: "SYMBOL", name: "attribute"};
const DirectiveSymbol = {type: "SYMBOL", name: "directive"};

AssertGrammarShape(
	PermittedModifiers,
	[{type: "SEQ", members: [AttributeSymbol, {type: "REPEAT", content: DirectiveSymbol}]}, {type: "SEQ"}],
	"grammar.rules._locally_permitted_modifiers"
);

// `switch` の節が取る属性は，文の後の `#if` の前で文の区切を失わない様に，上流の形で読む
const EntryModifiers = Grammar.rules.switch_entry.members[0];

AssertGrammarShape(
	EntryModifiers,
	{type: "CHOICE", members: [{type: "SYMBOL", name: "modifiers"}, {type: "BLANK"}]},
	"switch_entry.modifiers"
);

Grammar.rules._case_attribute = PermittedModifiers[0];

EntryModifiers.members[0] =
{type: "ALIAS", content: {type: "SYMBOL", name: "_case_attribute"}, named: true, value: "modifiers"};

const Directives = Grammar.rules.directive.content.members;

Grammar.rules.directive = {
	type: "CHOICE",
	members: ["_if_directive", "_elseif_directive", "_else_directive", "_endif_directive"].map(
		(Name, Idx) => {
			Grammar.rules[Name] = {type: "PREC_RIGHT", value: -3, content: Directives[Idx]};
			return {type: "SYMBOL", name: Name};
		}
	)
};

const [IfDirective, ElseIfDirective, ElseDirective, EndIfDirective] =
Grammar.rules.directive.members.map(content => ({type: "ALIAS", content, named: true, value: "directive"}));

const ConditionalAttribute = {type: "CHOICE", members: [AttributeSymbol, {type: "SYMBOL", name: "_conditional_attributes"}]};

// 外部スキャナーはディレクティブを受ける位置で文の区切を返さない為，入れ子のディレクティブは区切を読んだ後でだけ受ける
Grammar.rules._conditional_attributes = {
	type: "SEQ",
	members: [
		IfDirective,
		{type: "CHOICE", members: [{type: "SEQ", members: [{type: "SYMBOL", name: "_semi"}, ConditionalAttribute]}, AttributeSymbol]},
		{type: "REPEAT", content: ConditionalAttribute},
		{type: "REPEAT", content: {type: "SEQ", members: [ElseIfDirective, {type: "REPEAT", content: ConditionalAttribute}]}},
		{
			type: "CHOICE",
			members: [{type: "SEQ", members: [ElseDirective, {type: "REPEAT", content: ConditionalAttribute}]}, {type: "BLANK"}]
		},
		EndIfDirective
	]
};

PermittedModifiers.splice(0, 1, ConditionalAttribute);

Grammar.conflicts.push(
	["directive", "_conditional_attributes"],
	[
		"_local_property_declaration",
		"_local_typealias_declaration",
		"_local_function_declaration",
		"_local_class_declaration",
		"_local_macro_invocation",
		"_case_attribute"
	]
);

// 属性の名前に依らず，既存の `where` の型制約を属性の実引数にも認める
Grammar.rules._attribute_argument.members.push({type: "SYMBOL", name: "type_constraints"});

// 関数型の実行分離の修飾は，属性と同じ型の前置位置で読む
Grammar.rules.type_modifiers.content = {
	type: "CHOICE",
	members: [
		Grammar.rules.type_modifiers.content,
		{
			type: "SEQ",
			members: [
				{type: "STRING", value: "nonisolated"},
				{type: "STRING", value: "("},
				{type: "STRING", value: "nonsending"},
				{type: "STRING", value: ")"}
			]
		}
	]
};

// 前置のスラッシュを，正規表現の開始と区別して既存の前置式へ含める
const DivisionOperator = Grammar.rules._multiplicative_operator.members[1];

AssertGrammarShape(
	DivisionOperator,
	{
		type: "ALIAS",
		content: {type: "TOKEN", content: {type: "PREC", value: -4, content: {type: "STRING", value: "/"}}},
		named: false,
		value: "/"
	},
	"_multiplicative_operator.division"
);

// 連なるスラッシュは必ず行コメントを始める為，閉じないブロックコメントの開きを表す演算子の綴りから除く
AssertGrammarShape(
	Grammar.rules.custom_operator,
	{
		type: "CHOICE",
		members: [{type: "TOKEN", content: {type: "PATTERN", value: "[\\/]+[*]+"}}, {type: "SYMBOL", name: "_custom_operator"}]
	},
	"custom_operator"
);

Grammar.rules.custom_operator.members[0].content.value = "[\\/][*]+";

const PrefixOperators = Grammar.rules._prefix_unary_operator.content.members;

PrefixOperators.push(
	DivisionOperator,
	{type: "ALIAS", content: {type: "SYMBOL", name: "_prefix_operator"}, named: true, value: "custom_operator"}
);

// 前置の演算子に宣言出来る他の演算子も，式の頭で読む（`=`・`<`・`?` は公式の文法が前置の演算子にしない）
// `>` は，矢印を２つの演算子に分けて読まない様に加えない
// 演算子の参照や型として読める形では，動的な優先順位に依り其の読みを選ぶ
// 前置の演算子は右の被演算子に接する為，外部スキャナーが其の位置だけで返す幅０の始まりを受けて読み，離れた演算子を前置にしない
PrefixOperators.push(
	{
		type: "PREC_DYNAMIC",
		value: -1,
		content: {
			type: "SEQ",
			members: [
				{
					type: "CHOICE",
					members: [
						{type: "STRING", value: "%"},
						{type: "STRING", value: "*"},
						{type: "STRING", value: "|"},
						{type: "STRING", value: "^"},
						{type: "STRING", value: "<<"},
						{type: "STRING", value: ">>"},
						{type: "STRING", value: "+="},
						{type: "STRING", value: "-="},
						{type: "STRING", value: "*="},
						{type: "STRING", value: "/="},
						{type: "STRING", value: "%="},
						{type: "SYMBOL", name: "_equality_operator"}
					]
				},
				{type: "SYMBOL", name: "_prefix_operand_start"}
			]
		}
	}
);

// `case` の式のパターンは，リテラルと範囲に限らず全ての式を，束縛と同じ条件の位置で読める様にする
// 列挙子のパターンとしても読める形は，呼出に付く動的な優先順位を足しても元の読みを選ぶ
AssertGrammarShape(
	Grammar.rules.call_expression,
	{
		type: "CHOICE",
		members: [
			{type: "PREC", value: 15, content: {type: "PREC_DYNAMIC", value: 1}},
			{type: "PREC_DYNAMIC", value: -1},
			{type: "PREC", value: -2, content: {type: "PREC_DYNAMIC", value: 1}}
		]
	},
	"grammar.rules.call_expression"
);

Grammar.rules._case_expression =
{type: "PREC", value: 1, content: {type: "PREC_DYNAMIC", value: -2, content: {type: "SYMBOL", name: "_expression"}}};

// 組の要素を式とパターンの何方にも読める時は，閉じ括弧の後で決める
Grammar.rules._binding_pattern_with_expr =
{type: "PREC", value: Grammar.rules.tuple_expression.value, content: Grammar.rules._binding_pattern_with_expr};

// 組で閉じる時は，式パターンを介する読みより従来の組のパターンを優先する
Grammar.rules._tuple_pattern = {type: "PREC_DYNAMIC", value: 2, content: Grammar.rules._tuple_pattern};
Grammar.conflicts.push(["tuple_expression", "_binding_pattern_with_expr"]);

const CasePattern = Grammar.rules._direct_or_indirect_binding.members[0].members[1].members[1];

AssertGrammarShape(
	CasePattern,
	{type: "CHOICE", members: [{type: "SYMBOL", name: "_binding_pattern_no_expr"}, {type: "SYMBOL", name: "_value_pattern"}]},
	"case.pattern"
);

CasePattern.members[1].name = "_case_expression";

const LoopPattern = Grammar.rules.for_statement.content.members[4].content;

AssertGrammarShape(LoopPattern, {type: "ALIAS", content: {type: "SYMBOL", name: "_binding_pattern_no_expr"}}, "for.pattern");

Grammar.rules._loop_pattern = {
	type: "CHOICE",
	members: [
		LoopPattern.content,
		{type: "SEQ", members: [{type: "STRING", value: "case"}, {type: "SYMBOL", name: "_case_expression"}]},
		// 要素毎に束縛を持つ組のパターンは，式として読めない (`for case (let alpha, 1) in beta {}`)
		{
			type: "PREC_DYNAMIC",
			value: -3,
			content: {
				type: "SEQ",
				members: [
					{type: "STRING", value: "case"},
					{type: "SYMBOL", name: "_tuple_pattern"},
					{type: "CHOICE", members: [{type: "SYMBOL", name: "_quest"}, {type: "BLANK"}]}
				]
			}
		}
	]
};

LoopPattern.content = {type: "SYMBOL", name: "_loop_pattern"};
Grammar.conflicts.push(["_first_empty_tuple", "tuple_expression", "tuple_type"]);

// 適合条件の列の右辺で同じ合成を還元せず，１つの並びとして読む
const Constraint = Grammar.rules.protocol_composition_type.content.members[1].content.members[1];

AssertGrammarShape(Constraint, {type: "PREC_RIGHT", content: {name: "_unannotated_type"}}, "protocol_composition_type");
Constraint.type = "PREC_LEFT";

// 型付クロージャでも外部スキャナーの感嘆符を葉として読み，`bang` の本体を匿名ノードへ変えない
const LambdaType = Grammar.rules.lambda_parameter.members[0].members[2].content.members.at(-1);

AssertGrammarShape(
	LambdaType,
	{type: "FIELD", name: "type", content: {type: "SYMBOL", name: "_possibly_implicitly_unwrapped_type"}},
	"lambda_parameter.type"
);

AssertGrammarShape(
	Grammar.rules.bang,
	{type: "CHOICE", members: [{type: "SYMBOL", name: "_bang_custom"}, {type: "STRING", value: "!"}]},
	"bang"
);

const UnwrappedType = structuredClone(Grammar.rules._possibly_implicitly_unwrapped_type);

AssertGrammarShape(
	UnwrappedType,
	{
		type: "SEQ",
		members: [
			{type: "SYMBOL", name: "_type"},
			{type: "CHOICE", members: [{type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "!"}}, {type: "BLANK"}]}
		]
	},
	"_possibly_implicitly_unwrapped_type"
);

UnwrappedType.members[1].members.push({type: "ALIAS", content: Grammar.rules.bang.members[0], named: false, value: "!"});
LambdaType.content = UnwrappedType;

// 関数型の引数を表すタプルの要素も，型に密着した感嘆符を読める
const ItemType = Grammar.rules.tuple_type_item.content.members[2];

AssertGrammarShape(ItemType, {type: "FIELD", name: "type", content: {type: "SYMBOL", name: "_type"}}, "tuple_type_item.type");
ItemType.content = {type: "SYMBOL", name: "_possibly_implicitly_unwrapped_type"};

// グループの関係の属性は，カンマで列挙した全ての名前を保持する
const GroupValue = Grammar.rules.precedence_group_attribute.members[2].members[0];

AssertGrammarShape(GroupValue, {type: "SYMBOL", name: "simple_identifier"}, "precedence_group_attribute.value");

Grammar.rules.precedence_group_attribute.members[2].members[0] = {
	type: "SEQ",
	members: [GroupValue, {type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, GroupValue]}}]
};

// 値を渡す文の始まり以外では `yield` を名前として読む
Grammar.rules._contextual_name = {
	type: "SEQ",
	members: [
		{type: "ALIAS", content: {type: "STRING", value: "yield"}, named: true, value: "simple_identifier"},
		{type: "SYMBOL", name: "_contextual_name_end"}
	]
};

AssertGrammarShape(Grammar.rules._expression, {type: "PREC", content: {type: "CHOICE"}}, "_expression");
Grammar.rules._expression.content.members.push({type: "SYMBOL", name: "_contextual_name"});

// 本体の `{` が続く位置では，`{` が後置クロージャーか本体かを，閉じた後のトークンで決める
// 右結合の `try`・`await` 等は `{` を必ず被演算子へ含める為，其の位置だけ，本体の前で被演算子を終える読みも並べて残す
// `x { y() } { z() }` の様に何方の読みも成り立てば，前の `{` を後置クロージャーとする読みを優先する
// 本体の前で式を終える読みは，前置の語毎に優先度が下がる
// １つの接尾辞の優先度は，条件に並ぶ `try await unsafe` の全てを経ても，２つの呼出に分ける読みより高くする
const BodyPenalty = 2;
// ラベルを持たない次の行の波括弧は，後置クロージャーの引数列へ続かない
const BraceEnd = {type: "CHOICE", members: [{type: "SYMBOL", name: "_closure_line_end"}, {type: "BLANK"}]};

// 先行する実引数列が在れば，呼出結果を受手とする次の呼出も成立する
for(
	const Suffix of [
		Grammar.rules._call_suffix_closures_only.content,
		Grammar.rules.call_suffix.content.members[1],
		Grammar.rules.constructor_suffix.content.members[1]
	]
) {
	AssertGrammarShape(Suffix.content, {type: "SYMBOL", name: "_fn_call_lambda_arguments"}, "call_suffix.closure");
	Suffix.content = {type: "SEQ", members: [Suffix.content, BraceEnd]};
}

const CombinedSuffix = Grammar.rules.call_suffix.content.members[2];

AssertGrammarShape(
	CombinedSuffix,
	{
		type: "PREC_DYNAMIC",
		value: 1,
		content:
		{type: "SEQ", members: [{type: "SYMBOL", name: "value_arguments"}, {type: "SYMBOL", name: "_fn_call_lambda_arguments"}]}
	},
	"call_suffix"
);

CombinedSuffix.value += 3 * BodyPenalty;

// 実引数列の有無に依らず，後置クロージャーの末尾と制御文の本体の末尾を区別する
for(
	const Suffix of [
		CombinedSuffix,
		Grammar.rules.constructor_suffix.content.members[2],
		Grammar.rules._call_suffix_with_arguments.content.members[1]
	]
) {
	AssertGrammarShape(Suffix.content.members[1], {type: "SYMBOL", name: "_fn_call_lambda_arguments"}, "call_suffix.combined");
	Suffix.content.members.push(BraceEnd);
}

// 型の初期化は上流の専用の経路に残し，名前・メンバー参照・マクロの呼出・リテラルは末尾クロージャも取れる式に戻す
const ConditionOperands =
["navigation_expression", "macro_invocation", "array_literal", "dictionary_literal", "tuple_expression"];

for(
	const [Name, Operands] of [
		["_condition_name", Grammar.rules._condition_name.content],
		["_condition_await_on_name", Grammar.rules._condition_await_on_name.content.members[1].content]
	]
) {
	const IsReplaced = Member => Member.type === "CHOICE" || ConditionOperands.includes(Member.name);
	AssertGrammarShape(
		Operands.members.filter(IsReplaced),
		[
			{type: "CHOICE", members: [{name: "simple_identifier"}, {value: "simple_identifier"}]},
			...ConditionOperands.map(Operand => ({type: "SYMBOL", name: Operand}))
		],
		Name
	);
	Operands.members = Operands.members.filter(Member => !IsReplaced(Member));
}

// 波括弧を条件の呼出に渡せる時は，文全体を式として呼び出す読みより優先する
const Expressions = Grammar.rules._expression.content.members;

AssertGrammarShape(Expressions[5], {type: "SYMBOL", name: "if_statement"}, "_expression.if_statement");
Expressions[5] = {type: "PREC_DYNAMIC", value: -ConditionPriority, content: Expressions[5]};

const BodyOperand = structuredClone(Grammar.rules._expression);

AssertGrammarShape(BodyOperand, {type: "PREC", content: {type: "CHOICE"}}, "_expression");
BodyOperand.content.members.push({type: "SYMBOL", name: "_effect_before_body"});
Grammar.rules._operand_before_body = BodyOperand;

// 所有権の演算子は名前で始まる被演算子を取る為，重ねれる前置の語も識別子に限る
const OwnershipOperand = {type: "CHOICE", members: []};

Grammar.rules._effect_before_body = {
	type: "CHOICE",
	members: ["await_expression", "consume_expression", "try_expression", "unsafe_expression"].map(
		Name => {
			const Effect = Grammar.rules[Name];
			AssertGrammarShape(
				Effect,
				{type: "PREC_RIGHT", content: {type: "SEQ", members: [{type: "SYMBOL"}, {type: "FIELD", name: "expr"}]}},
				Name
			);
			const EffectBeforeBody = "_" + Name + "_before_body";
			const Operand = Name === "consume_expression" ? OwnershipOperand : {type: "SYMBOL", name: "_operand_before_body"};
			Grammar.rules[EffectBeforeBody] = {
				type: "PREC_DYNAMIC",
				value: -BodyPenalty,
				content: {type: "SEQ", members: [Effect.content.members[0], {type: "FIELD", name: "expr", content: Operand}]}
			};
			if(Operand.name) Grammar.conflicts.push([Name, "_expression", Operand.name]);
			// 元の規則と同じ名前の節への対応の返戻
			return {type: "ALIAS", content: {type: "SYMBOL", name: EffectBeforeBody}, named: true, value: Name};
		}
	)
};

// パックの要素は本体の直前の名前で終え，末尾クロージャを取る経路は元の呼出に任せる
Grammar.rules._pack_element_before_body =
{type: "SEQ", members: [{type: "SYMBOL", name: "_each_operator"}, {type: "SYMBOL", name: "_consume_operand"}]};

OwnershipOperand.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_pack_element_before_body"}, named: true, value: "value_parameter_pack"},
	...Grammar.rules._effect_before_body.members.filter(Member => Member.value !== "try_expression")
);

// 二項の演算の右辺の `try`・`await` 等も，本体の前で被演算子を終える読みを並べて残す (`if alpha && await beta {}`)
Grammar.rules._effect_before_body.members.push(
	...[
		"infix_expression",
		"nil_coalescing_expression",
		"equality_expression",
		"comparison_expression",
		"conjunction_expression",
		"disjunction_expression"
	].map(
		Name => {
			const Operation = structuredClone(Grammar.rules[Name]), Right = Operation.content.members[2];
			AssertGrammarShape(Right, {type: "FIELD", content: {type: "SYMBOL", name: "_expression"}}, Name);
			Right.content.name = "_effect_before_body";
			Grammar.rules["_" + Name + "_before_body"] = Operation;
			// 元の規則と同じ名前の節への対応の返戻
			return {type: "ALIAS", content: {type: "SYMBOL", name: "_" + Name + "_before_body"}, named: true, value: Name};
		}
	)
);

// `repeat` の本体の前の読みは，元の文法が条件と繰返の対象の先頭だけに置く為，`try`・`await` 等の後にも置ける様に，同じ所へ移す
const PackBeforeBody = Grammar.rules._condition_effect_on_name.content.members.pop();

AssertGrammarShape(
	PackBeforeBody,
	{type: "ALIAS", content: {type: "SYMBOL", name: "_pack_expansion_before_body"}, value: "value_pack_expansion"},
	"_condition_effect_on_name.value_pack_expansion"
);

// 内側の展開にも本体の前で被演算子を終える読みを残す
const PackOperand = Grammar.rules._pack_expansion_before_body.members[1];

AssertGrammarShape(PackOperand, {type: "SYMBOL", name: "_expression"}, "_pack_expansion_before_body");
PackOperand.name = "_operand_before_body";
Grammar.rules._effect_before_body.members.push(PackBeforeBody);

// 二項式全体とパックの要素は後置クロージャーの呼出先に為らず，末尾の被演算子が引数を取る
Grammar.rules._condition_effect_on_name.content.members.push(
	{type: "PREC_DYNAMIC", value: ConditionPriority, content: {type: "SYMBOL", name: "_binary_expression"}},
	{type: "SYMBOL", name: "value_parameter_pack"}
);

Grammar.conflicts.push(["_expression", "_operand_before_body"]);

Grammar.conflicts.push(
	["_expression", "_condition_await_on_name", "_operand_before_body"],
	["_expression", "_condition_unsafe_on_name", "_operand_before_body"]
);

const ValueBeforeBody =
{type: "CHOICE", members: [{type: "SYMBOL", name: "_condition_value"}, {type: "SYMBOL", name: "_effect_before_body"}]};

// 本体の前で条件を終える読みと，後置クロージャーを渡す読みを残す
const ClosureCall = Grammar.rules.call_expression.members[2];
const ClosureCallee = ClosureCall.content.content.members[0];

AssertGrammarShape(ClosureCallee, {type: "SYMBOL", name: "_expression"}, "call_expression.callee");

// 二項の演算の右辺では，演算の全体でなく末尾の被演算子が後置クロージャーを取る (`if alpha == self {}`)
for(
	const [Priority, Names] of [
		[1, ["key_path_expression", "navigation_expression", "postfix_expression", "self_expression", "tuple_expression"]],
		[2, ["prefix_expression"]]
	]
) {
	Grammar.rules.call_expression.members.push(
		{
			type: "PREC_DYNAMIC",
			value: ClosureCall.content.value + Priority,
			content: {
				type: "SEQ",
				members: [{type: "CHOICE", members: Names.map(Name => ({type: "SYMBOL", name: Name}))}, ClosureCall.content.content.members[1]]
			}
		}
	);
}

// 名前だけの受手と式全体の競合は，二項演算の右辺でだけ解く
Grammar.rules._rhs_call = {
	type: "PREC",
	value: Grammar.rules._expression.value,
	content: {
		type: "PREC_DYNAMIC",
		value: ClosureCall.content.value + 1,
		content: {type: "SEQ", members: [{type: "SYMBOL", name: "simple_identifier"}, ClosureCall.content.content.members[1]]}
	}
};

for(const Operand of Grammar.rules._binary_expression.members) {
	const Binary = Grammar.rules[Operand.name];
	for(const Branch of Binary.members ?? [Binary]) {
		const Right = Branch.content.members.at(-1);
		AssertGrammarShape(Right, {type: "FIELD", content: {type: "SYMBOL"}}, Operand.name);
		if(Right.content.name == "_expression") {
			Right.content = {
				type: "CHOICE",
				members: [Right.content, {type: "ALIAS", content: {type: "SYMBOL", name: "_rhs_call"}, named: true, value: "call_expression"}]
			};
		}
	}
}

Grammar.conflicts.push(
	["_primary_expression", "call_expression"],
	["_unary_expression", "call_expression"],
	["_consume_operand", "call_expression", "_primary_expression"],
	["_expression", "_rhs_call"]
);

for(const [Name, Shape] of [["_condition_value", {type: "SYMBOL", name: "_expression"}], ["_if_let_binding", {type: "SEQ"}]]) {
	const Members = Grammar.rules[Name].members;
	AssertGrammarShape(Members[0], Shape, Name);
	Members[0] = {type: "PREC", value: ClosureCall.value, content: Members[0]};
	Grammar.conflicts.push(["call_expression", Name]);
}

// 条件の並びは，本体の直前の最後の条件だけを分ける
Grammar.rules._condition_before_body = {
	type: "CHOICE",
	members: [
		{type: "SYMBOL", name: "_if_condition_sequence_item"},
		{type: "SYMBOL", name: "_effect_before_body"},
		{
			type: "SEQ",
			members: [
				{type: "SYMBOL", name: "_direct_or_indirect_binding"},
				{type: "SYMBOL", name: "_equal_sign"},
				{type: "SYMBOL", name: "_effect_before_body"}
			]
		}
	]
};

for(const Name of ["if_statement", "while_statement"]) {
	const Members = Grammar.rules[Name].content.members;
	const Condition = {type: "FIELD", name: "condition", content: {type: "SYMBOL", name: "_if_condition_sequence_item"}};
	const Comma = {type: "STRING", value: ","};
	AssertGrammarShape(
		Members[1],
		{type: "SEQ", members: [Condition, {type: "REPEAT", content: {type: "SEQ", members: [Comma, Condition]}}]},
		Name + ".condition"
	);
	Members[1] = {
		type: "SEQ",
		members: [
			{type: "REPEAT", content: {type: "SEQ", members: [Condition, Comma]}},
			{type: "FIELD", name: "condition", content: {type: "SYMBOL", name: "_condition_before_body"}}
		]
	};
}

const SwitchSubject = Grammar.rules.switch_statement.content.members[1];

AssertGrammarShape(
	SwitchSubject,
	{
		type: "FIELD",
		name: "expr",
		content: {type: "CHOICE", members: [{type: "SYMBOL", name: "_expression"}, {type: "SYMBOL", name: "_condition_effect_on_name"}]}
	},
	"switch_statement.expr"
);

SwitchSubject.content.members.push({type: "SYMBOL", name: "_effect_before_body"});

// `for`・`catch` の本体の前の `where` の条件も，同じ規則で読む
const WhereMembers = Grammar.rules.where_clause.content.members;

AssertGrammarShape(WhereMembers[1], {type: "SYMBOL", name: "_expression"}, "where_clause.condition");
WhereMembers[1] = ValueBeforeBody;

// 例外の照合にも `case` と同じ式パターンを認め，後置クロージャーを本体と分ける
const CatchPatterns = Grammar.rules.catch_block.members[1].members[0].members;

for(const Item of [CatchPatterns[0], CatchPatterns[1].content.members[1]]) {
	const Pattern = Item.members[0].members[0].content;
	AssertGrammarShape(Pattern, {type: "ALIAS", content: CasePattern.members[0]}, "catch_block.error");
	Pattern.content = CasePattern;
}

// 繰返の対象は，元の文法の `try`・`await`・`unsafe` だけの規則に替えて，同じ規則で読む
AssertGrammarShape(
	Grammar.rules._for_statement_collection,
	{
		type: "CHOICE",
		members: [
			{type: "SYMBOL", name: "_expression"},
			{type: "ALIAS", content: {type: "SYMBOL", name: "for_statement_try"}},
			{type: "ALIAS", content: {type: "SYMBOL", name: "for_statement_await"}},
			{type: "ALIAS", content: {type: "SYMBOL", name: "for_statement_unsafe"}},
			{type: "ALIAS", content: {type: "SYMBOL", name: "_pack_expansion_before_body"}}
		]
	},
	"_for_statement_collection"
);

for(const Name of ["for_statement_try", "for_statement_await", "for_statement_unsafe"]) delete Grammar.rules[Name];

Grammar.conflicts = Grammar.conflicts.filter(Conflict => !Conflict.includes("for_statement_try"));
Grammar.rules._for_statement_collection = ValueBeforeBody;

// 本体に先立つ最後の値がリテラルなら，後置クロージャーを渡さず値を終える読みを優先する
const HeaderLiteral = {
	type: "PREC_DYNAMIC",
	value: CombinedSuffix.value + 2,
	content:
	{type: "CHOICE", members: ["_basic_literal", "array_literal", "dictionary_literal"].map(Name => ({type: "SYMBOL", name: Name}))}
};

Grammar.rules._condition_value.members.push(HeaderLiteral);

Grammar.rules._if_let_binding.members.push(
	{
		type: "SEQ",
		members: [{type: "SYMBOL", name: "_direct_or_indirect_binding"}, {type: "SYMBOL", name: "_equal_sign"}, HeaderLiteral]
	}
);

for(const Name of ["_condition_value", "_if_let_binding"]) Grammar.conflicts.push(["_primary_expression", Name]);

// 括弧で囲んだ型に続く `?` と `!` も，後続の参照先に含める
const Targets = Grammar.rules.navigation_expression.content.members[0].content.members;

AssertGrammarShape(Targets[3], {type: "SYMBOL", name: "_parenthesized_type"}, "navigation_expression");

// `?` は型のアノテーションと同じ省略可能の型として，`!` は式に付く物と同じ後置の演算として読む
Grammar.rules._optional_type_target =
{type: "SEQ", members: [{type: "FIELD", name: "wrapped", content: Targets[3]}, Grammar.rules.optional_type.content.members[1]]};

Grammar.rules._unwrapped_type = {
	type: "SEQ",
	members: [
		{type: "FIELD", name: "target", content: Targets[3]},
		{type: "FIELD", name: "operation", content: {type: "SYMBOL", name: "bang"}}
	]
};

// 配列の要素型にも `?` が続く為，ピリオドを読む迄はタプル型の候補を残す
Grammar.rules._marked_type_target = {
	type: "CHOICE",
	members: [
		{type: "ALIAS", content: {type: "SYMBOL", name: "_optional_type_target"}, named: true, value: "optional_type"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_unwrapped_type"}, named: true, value: "postfix_expression"}
	]
};

Targets.push({type: "SYMBOL", name: "_marked_type_target"});
Grammar.conflicts.push(["_optional_type_target", "tuple_type"], ["_unwrapped_type", "tuple_type"]);

// 宣言の見出の `macro` も，後に宣言の続かない所では名前である
const MacroHead = Grammar.rules._macro_head.members;

AssertGrammarShape(MacroHead[1], {type: "STRING", value: "macro"}, "_macro_head");
MacroHead.push({type: "CHOICE", members: [{type: "SYMBOL", name: "_implicit_semi"}, {type: "BLANK"}]});

Grammar.rules._macro_head =
{type: "PREC_DYNAMIC", value: Grammar.rules._isolation_modifier.value, content: Grammar.rules._macro_head};

Grammar.conflicts.push(["_contextual_simple_identifier", "_macro_head"]);

// 要素の型とも読める `[x].y`・`[x: y].z` は，式の位置に依らず，値としての読みを優先する
const NavigableTypes = Grammar.rules._navigable_type_expression.members;

AssertGrammarShape(
	NavigableTypes,
	["user_type", "array_type", "dictionary_type"].map(Name => ({type: "SYMBOL", name: Name})),
	"_navigable_type_expression"
);

for(const Idx of [1, 2]) NavigableTypes[Idx] = {type: "PREC_DYNAMIC", value: -1, content: NavigableTypes[Idx]};

// `(alpha: Beta, gamma: Delta)` は，クロージャーの仮引数か，要素が型だけのタプルのメタタイプかを，後続のトークンで決める
Grammar.conflicts.push(["_metatype_tuple_type_item", "lambda_parameter"]);
// `(Int)` や `[Int]` の後の `.Type` も，名前の後と同じく改行を越えて続く
AssertGrammarShape(Grammar.rules.metatype.members[1], {type: "STRING", value: "."}, "metatype.dot");
Grammar.rules.metatype.members[1] = {type: "SYMBOL", name: "_dot"};
// 名前の型は，自身の `.` で `.Type` 迄を読む
AssertGrammarShape(Grammar.rules.metatype.members[0], {type: "SYMBOL", name: "_unannotated_type"}, "metatype.type");

Grammar.rules.metatype.members[0] =
{type: "CHOICE", members: ["tuple_type", "optional_type", "metatype"].map(Name => ({type: "SYMBOL", name: Name}))};

const [QualifiedBase, {content: {members: QualifiedDot}}] = Grammar.rules.bracket_qualified_type.content.members;

AssertGrammarShape(
	QualifiedBase,
	{type: "CHOICE", members: ["array_type", "dictionary_type"].map(Name => ({type: "SYMBOL", name: Name}))},
	"bracket_qualified_type.base"
);

AssertGrammarShape(QualifiedDot[0], {type: "STRING", value: "."}, "bracket_qualified_type.dot");

AssertGrammarShape(
	QualifiedDot[1],
	{type: "ALIAS", content: {type: "SYMBOL", name: "_type_name"}, named: true, value: "type_identifier"},
	"bracket_qualified_type.name"
);

QualifiedDot[0] = {type: "SYMBOL", name: "_dot"};

// 予約語の内，`self` だけは型のメンバーの名前に置ける
QualifiedDot[1] = {
	type: "CHOICE",
	members: [{type: "SYMBOL", name: "_simple_user_type"}, {...QualifiedDot[1], content: {type: "STRING", value: "self"}}]
};

// 括弧で囲む型と省略可能型の後の `.` も，同じくメンバーの型を続ける
QualifiedBase.members.push(...["tuple_type", "optional_type"].map(Name => ({type: "SYMBOL", name: Name})));

const ConstrainedType = Grammar.rules._constrained_type.members;

AssertGrammarShape(ConstrainedType[1].members[0], {type: "SYMBOL", name: "_unannotated_type"}, "_constrained_type.type");
// 制約の対象のメンバーは型の側で読む
ConstrainedType[1] = ConstrainedType[1].members[0];

// `default` は予約語でラベルの名前に為らない為，`switch` の本体の `default:` を，クロージャーの中のラベルとも読まない
const LabelStart = "(_|[^a-z\\P{XID_Start}]|[^0-9#*\\P{Emoji}])";
const LabelTail = "([^a-z\\P{XID_Continue}]|[\\p{Emoji}\\x{200D}])";
const LabelModifier = "(\\p{EMod}|\\x{FE0F}\\x{20E3}?)";
const LabelRest = `(([a-z]|${LabelTail})${LabelModifier}?)*`;

AssertGrammarShape(
	Grammar.rules.statement_label,
	{
		type: "TOKEN",
		content: {
			type: "SEQ",
			members: [{type: "PATTERN", value: `([a-z]|${LabelStart})${LabelModifier}?${LabelRest}`}, {type: "STRING", value: ":"}]
		}
	},
	"statement_label"
);

Grammar.rules.statement_label.content.members[0].value = [..."default"].reduceRight(
	(Rest, Char, Idx) => {
		const Other = `([a-z--${Char}]|${Idx ? LabelTail : LabelStart})${LabelModifier}?`;
		// 此の位置で `default` と分かれる名前と，続きで分かれる名前の返戻
		return `((${Other}|${Char}${LabelModifier})${LabelRest}|${Char}${Rest})${Idx ? "?" : ""}`;
	},
	`([a-z]|${LabelTail})${LabelModifier}?${LabelRest}`
);

// コロンが離れた時も名前を葉に残し，密着したラベルの１トークンの読みを保つ
Grammar.rules._separated_label = {
	type: "SEQ",
	members: [
		{type: "ALIAS", content: {type: "SYMBOL", name: "_type_name"}, named: false, value: "identifier"},
		{type: "STRING", value: ":"}
	]
};

Grammar.conflicts.push(["simple_identifier", "_separated_label"]);

for(const Name of ["_braced_statement_and_directive", "_labeled_statement"]) {
	const Label = Grammar.rules[Name].members[0];
	AssertGrammarShape(Label, {type: "CHOICE", members: [{name: "statement_label"}, {type: "BLANK"}]}, Name);
	Label.members.push({type: "ALIAS", content: {type: "SYMBOL", name: "_separated_label"}, named: true, value: "statement_label"});
}

// 型の名前と読んだ `a.b`・`A<B>` の後の，次の行の `(`・`[` は初期化の実引数でない為，外部スキャナーの返す幅０の終わりを受けて型だけの式とする
// 型の名前でない読みも在れば，其方を優先する
const TypeExpression = Grammar.rules.constructor_expression;

AssertGrammarShape(
	TypeExpression,
	{
		type: "PREC",
		content: {
			type: "CHOICE",
			members: [
				{type: "SEQ", members: [{type: "FIELD", name: "constructed_type"}, {type: "SYMBOL", name: "constructor_suffix"}]},
				{type: "SEQ"}
			]
		}
	},
	"constructor_expression"
);

const TypeCall = TypeExpression.content.members[0].members;

TypeCall[1] = {
	type: "CHOICE",
	members: [TypeCall[1], {type: "PREC_DYNAMIC", value: -1, content: {type: "SYMBOL", name: "_type_expression_end"}}]
};

Grammar.externals.push({type: "SYMBOL", name: "_type_expression_end"});
// 型引数を伴うメンバーの呼出は，型の名前と次の行の式とに分けて読める時に，其の改行を越えて繋がない様に優先順位を下げる
Grammar.rules.call_expression.members[1].value = -2;

// 前の行の型・仮引数の並びに付く行頭の `async` は，宣言の始まりの `async` と分ける為，外部スキャナーの返す幅０の始まりの後で読む
const AsyncKeyword = Grammar.rules._async_keyword;

AssertGrammarShape(
	AsyncKeyword,
	{type: "ALIAS", content: {type: "SYMBOL", name: "_async_keyword_custom"}, named: false, value: "async"},
	"_async_keyword"
);

Grammar.rules._async_keyword =
{type: "CHOICE", members: [AsyncKeyword, {type: "SEQ", members: [{type: "SYMBOL", name: "_async_line_start"}, AsyncKeyword]}]};

Grammar.externals.push({type: "SYMBOL", name: "_async_line_start"});

// 最上位の `return`・`throw` も，関数の中と同じ１つの文の節とする
const TopLevelStatements = Grammar.rules._top_level_statement.members;

AssertGrammarShape(TopLevelStatements.at(-1), {type: "SYMBOL", name: "_throw_statement"}, "_top_level_statement.throw");

const [ThrowTransfer, ValueTransfer] = Grammar.rules.control_transfer_statement.members;
const ReturnWord = {type: "SYMBOL", name: "_return_word"};

AssertGrammarShape(
	ValueTransfer.content.members[0],
	{type: "SYMBOL", name: "_optionally_valueful_control_keyword"},
	"control_transfer_statement.keyword"
);

// 結果のフィールドを共有し，値の位置の文も同じ規則で受ける
Grammar.rules._return_word = Grammar.rules._optionally_valueful_control_keyword.members[0];

Grammar.rules._top_level_transfer = {
	type: "CHOICE",
	members:
	[TopLevelStatements.at(-1), {...ValueTransfer, content: {type: "SEQ", members: [ReturnWord, ValueTransfer.content.members[1]]}}]
};

TopLevelStatements[TopLevelStatements.length - 1] =
{type: "ALIAS", content: {type: "SYMBOL", name: "_top_level_transfer"}, named: true, value: "control_transfer_statement"};

// 改行後のディレクティブは次の文，マクロは返戻値として読む
Grammar.rules._bare_return = {...Grammar.rules._bare_control_transfer, content: ReturnWord};

for(const [Name, Word] of [["diagnostic", ReturnWord], ["directive", {type: "SYMBOL", name: "_bare_return"}]]) {
	const [Statement, Following] = Grammar.rules["_bare_control_transfer_and_" + Name].members;
	TopLevelStatements.push({type: "SEQ", members: [{...Statement, content: Word}, Following]});
}

// 終わりの無い範囲の `...` は式に接する後置の演算子で，前に空白の在る `...` は，次の行の式へも続く中置の演算子である
// 式に接して後ろに空白の在る `...` は後置だけに読む為，外部スキャナーが返す別のトークンとし，中置の演算子に含めない
const OpenEnd = Grammar.rules.open_end_range_expression.content.members;
const RangeOperator = Grammar.rules.range_expression.content.members[1];

AssertGrammarShape(OpenEnd[1], {type: "SYMBOL", name: "_three_dot_operator"}, "open_end_range_expression.operator");

AssertGrammarShape(
	RangeOperator,
	{type: "FIELD", name: "op", content: {type: "SYMBOL", name: "_range_operator"}},
	"range_expression.op"
);

const AttachedRange =
{type: "ALIAS", content: {type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "..."}}, named: false, value: "..."};

OpenEnd[1] = {
	type: "CHOICE",
	members: [AttachedRange, {type: "ALIAS", content: {type: "SYMBOL", name: "_three_dot_then_ws"}, named: false, value: "..."}]
};

Grammar.rules._infix_range_operator = {type: "CHOICE", members: [RangeOperator.content, AttachedRange]};
RangeOperator.content = {type: "SYMBOL", name: "_infix_range_operator"};

// クロージャーの属性の次の行の `(` は，属性の実引数でなく仮引数の並びの始まりの為，外部スキャナーの返す幅０の終わりを受けて属性を終える
const Attribute = Grammar.rules.attribute.members;
const ClosureAttributes = Grammar.rules._lambda_type_declaration.members[0];

AssertGrammarShape(
	Attribute,
	[
		{type: "STRING", value: "@"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_attribute_name"}, named: true, value: "user_type"},
		{type: "CHOICE"}
	],
	"attribute"
);

AssertGrammarShape(
	ClosureAttributes,
	{type: "REPEAT", content: {type: "SYMBOL", name: "attribute"}},
	"_lambda_type_declaration.attributes"
);

Grammar.rules._attribute_before_line_break =
{type: "SEQ", members: [...Attribute.slice(0, 2), {type: "SYMBOL", name: "_attribute_end"}]};

ClosureAttributes.content = {
	type: "CHOICE",
	members: [
		ClosureAttributes.content,
		{type: "ALIAS", content: {type: "SYMBOL", name: "_attribute_before_line_break"}, named: true, value: "attribute"}
	]
};

// 値を渡すアクセサーの文頭では，外部スキャナーが被演算子の始まりを返す
const ControlWords = Grammar.rules._optionally_valueful_control_keyword;

AssertGrammarShape(
	ControlWords,
	{type: "CHOICE", members: ["return", "yield"].map(Word => ({type: "STRING", value: Word}))},
	"_optionally_valueful_control_keyword"
);

// 被演算子の始まりを読んだ後は，改行で値の無い文を終えない
Grammar.rules.control_transfer_statement.members.push(
	{
		...ValueTransfer,
		content: {
			type: "SEQ",
			members: [
				ControlWords.members[1],
				{type: "SYMBOL", name: "_operand_start"},
				{type: "FIELD", name: "result", content: {type: "SYMBOL", name: "_expression"}}
			]
		}
	}
);

Grammar.externals.push({type: "SYMBOL", name: "_operand_start"});

// 前置の演算子の後の `unsafe` も，暗黙のメンバーの `.` の後と同じく空白を挟んでも名前である為，其れを外部スキャナーへ示す同じ記号を受ける
const NameMarker = {type: "CHOICE", members: [{type: "SYMBOL", name: "_implicit_member_marker"}, {type: "BLANK"}]};

AssertGrammarShape(
	Grammar.rules._implicit_member_dot.content,
	{type: "SEQ", members: [{type: "SYMBOL", name: "_dot"}, NameMarker]},
	"_implicit_member_dot"
);

for(
	const [Name, Operator] of [
		["_operator_prefix_expression", {type: "FIELD", name: "operation"}],
		["open_start_range_expression", {type: "SYMBOL", name: "_range_operator"}]
	]
) {
	const Members = Grammar.rules[Name].content.members;
	AssertGrammarShape(Members[0], Operator, Name + ".operation");
	Members.splice(1, 0, NameMarker);
}

// 片側の範囲の被演算子は他の前置演算子と同じ優先順位で終わる
const PrefixRange = Grammar.rules.open_start_range_expression;
const PrefixOperation = Grammar.rules._operator_prefix_expression;

AssertGrammarShape(PrefixRange.content.members[2], {type: "PREC_RIGHT", content: {type: "FIELD", name: "end"}}, "range.end");
PrefixRange.type = PrefixOperation.type;
PrefixRange.value = PrefixOperation.value;
PrefixRange.content.members[2] = PrefixRange.content.members[2].content;

// 前置の範囲演算と代入も，最後の被演算子で条件を閉じる読みを後置クロージャーの呼出と並べて残す
for(const [Name, Field] of [["assignment", "result"], ["open_start_range_expression", "end"]]) {
	const Operation = structuredClone(Grammar.rules[Name].content);
	const Last = Operation.members[2];
	const Operand = Last.type === "PREC_RIGHT" ? Last.content : Last;
	AssertGrammarShape(Operand, {type: "FIELD", name: Field}, Name + "." + Field);
	Operation.members[2] = {...Operand, content: {type: "SYMBOL", name: "_operand_before_body"}};
	const BeforeBody = "_" + Name + "_before_body";
	Grammar.rules[BeforeBody] = {type: "PREC_DYNAMIC", value: -BodyPenalty, content: Operation};
	Grammar.rules._effect_before_body.members.push(
		{type: "ALIAS", content: {type: "SYMBOL", name: BeforeBody}, named: true, value: Name}
	);
}

// 暗黙のメンバーの `.` の後では，式の前の語と同じ綴りも名前である（他の前置の演算子の後では，式の前の語の儘とする）
AssertGrammarShape(
	Grammar.rules.prefix_expression.content.members[0],
	{type: "FIELD", name: "operation", content: {type: "SYMBOL", name: "_implicit_member_dot"}},
	"prefix_expression.operation"
);

Grammar.rules._member_word = {
	type: "PREC",
	value: 1,
	content: {type: "CHOICE", members: ["await", "repeat", "try"].map(Word => ({type: "STRING", value: Word}))}
};

const MemberWord = {type: "ALIAS", content: {type: "SYMBOL", name: "_member_word"}, named: true, value: "simple_identifier"};
const CaseMembers = Grammar.rules._case_pattern.members;

AssertGrammarShape(CaseMembers[3], {type: "SYMBOL", name: "simple_identifier"}, "_case_pattern.name");

// 列挙子は，予約語の綴りでもキーワードを子に持たない名前の葉として読む
Grammar.rules._case_name = {
	type: "PREC",
	value: 1,
	content: {type: "ALIAS", content: {type: "SYMBOL", name: "reserved_identifier"}, named: true, value: "simple_identifier"}
};

// 式を始める予約語の前では，式と同じドットを使い，後に続く演算子も読める様にする
const PrefixWords = Grammar.rules.prefix_expression.content.members[1].content.members[1];

AssertGrammarShape(PrefixWords, {type: "ALIAS", value: "_expression", content: {type: "CHOICE"}}, "prefix_expression.words");

const LiteralNames = ["boolean_literal", "nil_literal", "self_expression", "super_expression"];
const CaseLiterals = LiteralNames.flatMap(Name => Grammar.rules[Name].members ?? [Grammar.rules[Name]]);

AssertGrammarShape(CaseLiterals, Array(5).fill({type: "STRING"}), "_case_pattern.literals");

// 式の先頭で識別子より優先する語も，実引数のラベルでは名前として読む
const Labels = Grammar.rules.value_argument_label.content.members;

AssertGrammarShape(Labels[1], {type: "ALIAS", named: true, value: "simple_identifier"}, "value_argument_label.keyword");

for(const Word of [...Grammar.rules._member_word.content.members, ...CaseLiterals]) {
	if(!Grammar.rules._contextual_simple_identifier.members.some(Name => Name.value === Word.value)) {
		Labels.push({...Labels[1], content: Word});
	}
}

Labels.push({type: "SYMBOL", name: "_contextual_name"});

// タプルの要素名と実引数のラベルは同じ語を取り，タプルでは名前を直接子に持つ
for(const Element of [TupleElements.members[0], TupleElements.members[1].content.members[1]]) {
	const Name = Element.members[0].members[0].members[0];
	AssertGrammarShape(Name, {type: "FIELD", name: "name", content: Labels[0]}, "tuple_expression.name");
	Name.content = Grammar.rules.value_argument_label.content;
}

const SimpleName = Grammar.rules.simple_identifier.members;

AssertGrammarShape(SimpleName, [{type: "SYMBOL", name: "_type_name"}, {type: "PATTERN"}], "simple_identifier");

const ReservedWords = SimpleName[1].value.split("|");
const CaseKeywords = PrefixWords.content.members.filter(Word => ReservedWords.includes(Word.value));

// 何方の還元も残す為，式の側の規則と同じ優先度に揃える
Grammar.rules._case_member = {
	type: "CHOICE",
	members: [[Grammar.rules.prefix_expression.value, CaseKeywords], [0, CaseLiterals]].map(
		([Priority, Words]) => (
			{
				type: "PREC",
				value: Priority,
				content: {
					type: "SEQ",
					members: [
						{type: "SYMBOL", name: "_implicit_member_dot"},
						{type: "CHOICE", members: Words.map(Word => ({type: "ALIAS", content: Word, named: true, value: "simple_identifier"}))}
					]
				}
			}
		)
	)
};

// 束縛に続く括弧と呼出の括弧は，後続のトークンで決まる
for(const Name of [...LiteralNames, "prefix_expression"]) Grammar.conflicts.push([Name, "_case_member"]);

const CaseNames = {type: "CHOICE", members: [CaseMembers[3], MemberWord, {type: "SYMBOL", name: "_case_name"}]};

AssertGrammarShape(CaseMembers[2], {type: "SYMBOL", name: "_dot"}, "_case_pattern.dot");
// 名前の後の呼出やメンバー参照が確定する迄，列挙のパターンと暗黙のメンバーの式の両方を残す
Grammar.rules._implicit_member_dot.type = "PREC";

Grammar.conflicts.push(
	["_case_pattern", "_implicit_member_dot"],
	["_implicit_member_dot", "_pattern_implicit_member", "_case_pattern"]
);

CaseMembers.splice(
	2,
	2,
	{type: "CHOICE", members: [{type: "SEQ", members: [CaseMembers[2], CaseNames]}, {type: "SYMBOL", name: "_case_member"}]}
);

// 列挙のパターンで名前の後に置く空の括弧は，要素もカンマも持たない
AssertGrammarShape(CaseMembers[3].members[0], {type: "SYMBOL", name: "_tuple_pattern"}, "_case_pattern.tuple");
CaseMembers[3].members.push(Grammar.rules._first_empty_tuple);

// 列挙の場合のパターンにも読める位置では，普通の名前と同じくパターンの側を選ぶ
// ドットの優先度は，語を式の前の語と読む還元より高くする
Grammar.rules.prefix_expression = {
	type: "CHOICE",
	members: [
		Grammar.rules.prefix_expression,
		{
			type: "PREC",
			value: 1,
			content: {
				type: "SEQ",
				members: [
					{type: "FIELD", name: "operation", content: {type: "SYMBOL", name: "_dot"}},
					{type: "PREC", value: -1, content: {type: "FIELD", name: "target", content: MemberWord}}
				]
			}
		}
	]
};

// 文と括弧の中の値の全体に付く `?` は，式の節に含まれず囲む並びへ残る為，他の後置の演算子と同じ式の節とする
const OptionalSequence = {
	type: "SEQ",
	members: [
		{type: "FIELD", name: "target", content: {type: "SYMBOL", name: "_expression"}},
		{
			type: "FIELD",
			name: "operation",
			content: {type: "ALIAS", content: {type: "SYMBOL", name: "_immediate_quest"}, named: false, value: "?"}
		}
	]
};

// 同じ位置の匿名の `?` より，式の全体を包む読みを優先する
const OptionalExpression = Grammar.rules._expression.content.members[10];

AssertGrammarShape(
	OptionalExpression,
	{type: "PREC", value: 17, content: {type: "SEQ", members: OptionalSequence.members.map(Field => Field.content)}},
	"_expression.optional"
);

Grammar.rules._unwrapped_expression = {type: "PREC", value: OptionalExpression.value + 1, content: OptionalSequence};

const UnwrappedExpression =
{type: "ALIAS", content: {type: "SYMBOL", name: "_unwrapped_expression"}, named: true, value: "postfix_expression"};

const [TupleElement, NextTupleElements] = TupleElements.members;

for(const Name of ["_local_statement", "_top_level_statement"]) {
	AssertGrammarShape(Grammar.rules[Name].members[0], {type: "SYMBOL", name: "_expression"}, Name + ".expression");
	Grammar.rules[Name].members.push(UnwrappedExpression);
}

// 式のアローの左辺はタプル式として読み，メタタイプのタプル型と競合させない
const FunctionValue = structuredClone(Grammar.rules.function_type);

AssertGrammarShape(
	FunctionValue.members[0],
	{type: "FIELD", name: "params", content: {type: "CHOICE", members: [{name: "tuple_type"}, {type: "PREC_DYNAMIC"}]}},
	"function_type.params"
);

FunctionValue.members[0].content = {type: "CHOICE", members: [FirstEmptyTuple, {type: "SYMBOL", name: "tuple_expression"}]};
Grammar.rules._function_value = FunctionValue;

// 括弧・実引数・配列・辞書の要素の型は，通常の式とメタタイプの読みを優先する
Grammar.rules._type_element = {
	type: "PREC_DYNAMIC",
	value: -2,
	content: {
		type: "PREC",
		value: -1,
		content: {
			type: "FIELD",
			name: "constructed_type",
			content: {
				type: "CHOICE",
				members: [
					{type: "SYMBOL", name: "existential_type"},
					{type: "ALIAS", content: {type: "SYMBOL", name: "_function_value"}, named: true, value: "function_type"},
					{type: "SYMBOL", name: "user_type"}
				]
			}
		}
	}
};

Grammar.conflicts.push(["_type_element", "_unannotated_type"]);

const TypeElement =
{type: "ALIAS", content: {type: "SYMBOL", name: "_type_element"}, named: true, value: "constructor_expression"};

// 型変換の対象の型引数を伴う名前を型として読み，通常の名前とメンバー参照は式として読む
const CastOperand = Grammar.rules.as_expression.content.members[0];

AssertGrammarShape(CastOperand, {type: "FIELD", name: "expr", content: {type: "CHOICE"}}, "as_expression.expr");

Grammar.rules._cast_type = {
	type: "FIELD",
	name: "constructed_type",
	content: {type: "ALIAS", content: {type: "SYMBOL", name: "_specialized_type"}, named: true, value: "user_type"}
};

CastOperand.content.members.push({...TypeElement, content: {type: "SYMBOL", name: "_cast_type"}});
// 要素の `Alpha<Beta>?` は，型だけの式に付く後置の `?` として読む
// `?` の前では `Alpha<Beta>?` の型の読みも残す為，型だけの式の優先順位を下げない
Grammar.rules._unwrapped_type_element = {type: "FIELD", name: "constructed_type", content: {type: "SYMBOL", name: "user_type"}};
Grammar.conflicts.push(["_unwrapped_type_element", "optional_type"]);

Grammar.rules._optional_type_element = {
	type: "PREC_DYNAMIC",
	value: -2,
	content: {
		type: "SEQ",
		members: [
			{
				type: "FIELD",
				name: "target",
				content:
				{type: "ALIAS", content: {type: "SYMBOL", name: "_unwrapped_type_element"}, named: true, value: "constructor_expression"}
			},
			OptionalSequence.members[1]
		]
	}
};

// 感嘆符の前では型付の仮引数も続き得る為，通常の要素と同じ優先順位にする
Grammar.rules._forced_type_element =
{type: "SEQ", members: [{type: "FIELD", name: "target", content: TypeElement}, Grammar.rules._unwrapped_type.members[1]]};

const ForcedTypeElement =
{type: "ALIAS", content: {type: "SYMBOL", name: "_forced_type_element"}, named: true, value: "postfix_expression"};

const OptionalTypeElement =
{type: "ALIAS", content: {type: "SYMBOL", name: "_optional_type_element"}, named: true, value: "postfix_expression"};

const Expression = {type: "SYMBOL", name: "_expression"};
const FirstElement = {type: "CHOICE", members: [Expression, FirstEmptyTuple]};
const ArrayElements = Grammar.rules.array_literal.members[1].members[0].members;
const DictionaryItem = Grammar.rules._dictionary_literal_item.members;

for(
	const [Value, Name, Content, ...Readings] of [
		[TupleElement.members[1], "value", FirstElement, UnwrappedExpression],
		[NextTupleElements.content.members[1].members[1], "value", Expression, UnwrappedExpression],
		[Grammar.rules.value_argument.content.members[1].members[1].members[1], "value", Expression],
		[ArrayElements[0], "element", FirstElement],
		[ArrayElements[1].content.members[1], "element", Expression],
		[DictionaryItem[0], "key", FirstElement],
		[DictionaryItem[2], "value", Expression]
	]
) {
	AssertGrammarShape(Value, {type: "FIELD", name: Name, content: Content}, "_type_element." + Name);
	Value.content = {type: "CHOICE", members: [Value.content, ...Readings, TypeElement, ForcedTypeElement, OptionalTypeElement]};
}

const AttributeArgs = Grammar.rules._attribute_argument.members;

AssertGrammarShape([AttributeArgs[0].members[2], AttributeArgs[1]], [Expression, Expression], "_attribute_argument.expression");
AttributeArgs[0].members[2] = AttributeArgs[1] = {type: "CHOICE", members: [Expression, TypeElement]};

// 本体の `}` で終わる文の次の行の `.` は，前の文へ続かず次の文を始める為，外部スキャナーの返す幅０の終わりを受けて文を終える
// 条件の中の後置クロージャーとする読みは次の行の `.` へ続かない為，文を終える読みを優先する
const LabeledStatement = Grammar.rules._labeled_statement;
const BodyStatements = LabeledStatement.members[1];

AssertGrammarShape(
	BodyStatements,
	{
		type: "CHOICE",
		members:
		["for", "while", "repeat_while", "do", "if", "guard", "switch"].map(Name => ({type: "SYMBOL", name: Name + "_statement"}))
	},
	"_labeled_statement.statements"
);

// 次の行の `{` が条件の後の本体に為れる時は，前の `{` を後置クロージャーとする読みを，文を終える読みより優先する
const BodyEnds = [["_body_statement_end", CombinedSuffix.value + 1], ["_brace_line_end", -CombinedSuffix.value - 1]];

const EndBody = Members => BodyEnds.map(
	([End, Precedence]) =>
	({type: "PREC_DYNAMIC", value: Precedence, content: {type: "SEQ", members: [...Members, {type: "SYMBOL", name: End}]}})
);

Grammar.rules._labeled_statement = {
	type: "CHOICE",
	members: [
		LabeledStatement,
		...EndBody(
			[
				LabeledStatement.members[0],
				{type: "CHOICE", members: BodyStatements.members.filter(Statement => Statement.name !== "repeat_while_statement")}
			]
		)
	]
};

// 値の `if`・`switch` も本体の `}` で終わり，次の行の `.` へ続かない為，文と同じ幅０の終わりを受けて値を終える
Grammar.rules._value_statement = {
	type: "CHOICE",
	members: EndBody([{type: "CHOICE", members: ["if", "switch"].map(Name => ({type: "SYMBOL", name: Name + "_statement"}))}])
};

const ValueStatement = {type: "SYMBOL", name: "_value_statement"};
const ThrowMembers = Grammar.rules._throw_statement.members;

AssertGrammarShape(ThrowTransfer, {type: "PREC_RIGHT", content: {type: "SYMBOL", name: "_throw_statement"}}, "throw");
AssertGrammarShape(ThrowMembers[1], {type: "SYMBOL", name: "_expression"}, "_throw_statement.value");
ThrowMembers[1] = {type: "CHOICE", members: [ThrowMembers[1], ValueStatement]};

for(
	const [Name, Field] of [
		["assignment", Grammar.rules.assignment.content.members[2]],
		["property", Grammar.rules._expression_without_willset_didset.members[1]]
	]
) {
	AssertGrammarShape(Field, {type: "FIELD", content: {type: "SYMBOL", name: "_expression"}}, Name + ".value");
	Field.content = {type: "CHOICE", members: [Field.content, ValueStatement]};
}

for(
	const [Name, Field] of [
		["control_transfer", ValueTransfer.content.members[1]],
		["try", Grammar.rules.try_expression.content.members[1]],
		["await", Grammar.rules.await_expression.content.members[1]]
	]
) {
	AssertGrammarShape(Field, {type: "FIELD", content: {type: "CHOICE"}}, Name + ".value");
	Field.content.members.push(ValueStatement);
}

// 遅延実行の本体は文のブロックであり，呼出の後置クロージャーには続かない
Grammar.rules.defer_statement = {type: "SEQ", members: [{type: "STRING", value: "defer"}, {type: "SYMBOL", name: "_block"}]};

for(const Name of ["_local_statement", "_top_level_statement"]) {
	Grammar.rules[Name].members.push(
		{
			type: "SEQ",
			members: [
				{type: "SYMBOL", name: "defer_statement"},
				BraceEnd,
				{type: "CHOICE", members: [{type: "SYMBOL", name: "_body_statement_end"}, {type: "BLANK"}]}
			]
		}
	);
}

// 式に密着し，後ろに空白・閉じ括弧・区切・`.` の在る演算子は後置の為，中置・前置の演算子と分けて外部スキャナーが返す
const PostfixOperators = Grammar.rules._postfix_unary_operator;

AssertGrammarShape(
	PostfixOperators,
	{type: "CHOICE", members: [{type: "STRING", value: "++"}, {type: "STRING", value: "--"}, {type: "SYMBOL", name: "bang"}]},
	"_postfix_unary_operator"
);

PostfixOperators.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_postfix_operator"}, named: true, value: "custom_operator"}
);

// 文の先頭でも括弧付で宣言の修飾語に為る語と引数を，改行を跨ぐ先読みと共有する
const ModifierArguments = {nonisolated: ["nonsending", "unsafe"], package: ["set"], unowned: ["safe", "unsafe"]};
const Visibility = Grammar.rules.visibility_modifier;

AssertGrammarShape(
	Visibility,
	{
		type: "SEQ",
		members: [
			{
				type: "CHOICE",
				members: ["public", "private", "internal", "fileprivate", "open", "package"].map(value => ({type: "STRING", value}))
			},
			{type: "CHOICE"}
		]
	},
	"visibility_modifier"
);

// 呼出の読みも成立する位置では，宣言を伴う括弧付の修飾語を優先する
Visibility.members[0].members = Visibility.members[0].members.map(
	Word => Object.hasOwn(ModifierArguments, Word.value) ?
	{type: "PREC_DYNAMIC", value: Grammar.rules._isolation_modifier.value, content: Word} :
	Word
);

// 仮引数だけに付く修飾語を宣言の修飾子とせず，次の行の宣言と分ける
const DeclarationModifiers = Grammar.rules._non_local_scope_modifier.members;
const ParameterModifier = DeclarationModifiers.findIndex(Member => Member.name === "parameter_modifier");
const OwnershipWords = Grammar.rules._parameter_ownership_modifier.members;
const ParameterWords = ["sending", "__owned", "__shared"];

AssertGrammarShape(
	OwnershipWords,
	["borrowing", "consuming", "sending", "isolated", "__owned", "__shared"].map(value => ({type: "STRING", value})),
	"_parameter_ownership_modifier"
);

Grammar.rules._declaration_parameter_modifier = {
	type: "CHOICE",
	members: [
		...Grammar.rules.parameter_modifier.members.slice(0, -1),
		...OwnershipWords.filter(Word => !ParameterWords.includes(Word.value))
	]
};

DeclarationModifiers[ParameterModifier] =
{type: "ALIAS", content: {type: "SYMBOL", name: "_declaration_parameter_modifier"}, named: true, value: "parameter_modifier"};

Grammar.conflicts.push(["_declaration_parameter_modifier", "_parameter_ownership_modifier"]);

// 修飾語の引数と括弧の間にも空白とコメントを認める
const Ownership = Grammar.rules.ownership_modifier.members;

AssertGrammarShape(
	Ownership,
	["weak", "unowned", "unowned(safe)", "unowned(unsafe)"].map(value => ({type: "STRING", value})),
	"ownership_modifier"
);

Ownership.splice(
	2,
	2,
	{
		type: "PREC_DYNAMIC",
		value: Grammar.rules._isolation_modifier.value,
		content: {
			type: "SEQ",
			members: [
				Ownership[1],
				{type: "STRING", value: "("},
				{type: "CHOICE", members: ModifierArguments.unowned.map(value => ({type: "STRING", value}))},
				{type: "STRING", value: ")"}
			]
		}
	}
);

// 初期化のアクセサーは，書込のアクセサーと同じ引数の形を取り，本体を省けない
const Accessors = Grammar.rules.computed_property.members[1].members[1].members[0].content.members;

AssertGrammarShape(
	Accessors,
	["computed_getter", "computed_setter", "computed_modify"].map(name => ({type: "SYMBOL", name})),
	"computed_property"
);

const OptionalBody = {type: "CHOICE", members: [{type: "SYMBOL", name: "_block"}, {type: "BLANK"}]};
const Initializer = structuredClone(Grammar.rules.computed_setter);

AssertGrammarShape(Initializer.members[1], {type: "SYMBOL", name: "setter_specifier"}, "computed_setter");
AssertGrammarShape(Initializer.members.at(-1), OptionalBody, "computed_setter");
Initializer.members[1].name = "init_specifier";
Initializer.members.at(-1).members.pop();

Grammar.rules.init_specifier =
{type: "SEQ", members: [structuredClone(Grammar.rules.setter_specifier.members[0]), {type: "STRING", value: "init"}]};

Grammar.rules.computed_init = Initializer;

// 値を渡すアクセサー（`_read`, `yielding borrow`, `_modify`, `yielding mutate`）は，値を返すアクセサーと本体の文の読みが異なる為，見出の語で分ける
const Yielding = {type: "CHOICE", members: [{type: "STRING", value: "yielding"}, {type: "BLANK"}]};
const BorrowSpecifier = Grammar.rules._borrow_specifier.content.members;
const MutateSpecifier = Grammar.rules._mutate_specifier.content.members;

AssertGrammarShape(
	BorrowSpecifier[1],
	{
		type: "CHOICE",
		members: [{type: "STRING", value: "_read"}, {type: "SEQ", members: [Yielding, {type: "STRING", value: "borrow"}]}]
	},
	"_borrow_specifier"
);

AssertGrammarShape(MutateSpecifier.slice(1), [Yielding, {type: "STRING", value: "mutate"}], "_mutate_specifier");

const DefineSpecifier = (Name, Words) => {
	Grammar.rules[Name] =
	{...Grammar.rules._borrow_specifier, content: {type: "SEQ", members: [structuredClone(BorrowSpecifier[0]), ...Words]}};
	// 終了
	return;
};

DefineSpecifier(
	"_read_specifier",
	[
		{
			type: "CHOICE",
			members: [
				{type: "SEQ", members: [BorrowSpecifier[1].members[0], {type: "SYMBOL", name: "_accessor_body_start"}]},
				{type: "SEQ", members: [Yielding.members[0], {type: "STRING", value: "borrow"}]}
			]
		}
	]
);

DefineSpecifier("_yielding_mutate_specifier", [Yielding.members[0], {type: "STRING", value: "mutate"}]);
DefineSpecifier("_borrow_specifier", [{type: "STRING", value: "borrow"}]);
DefineSpecifier("_mutate_specifier", [{type: "STRING", value: "mutate"}]);

for(const [Name, Specifier, Added] of [["computed_getter", "getter", "_borrow"], ["computed_modify", "modify", "_mutate"]]) {
	AssertGrammarShape(
		Grammar.rules[Name].members[1].members,
		[
			{type: "SEQ", members: [{type: "SYMBOL", name: Specifier + "_specifier"}, OptionalBody]},
			{
				type: "SEQ",
				members: [
					{type: "ALIAS", content: {type: "SYMBOL", name: Added + "_specifier"}, named: true, value: Specifier + "_specifier"},
					{type: "SYMBOL", name: "_block"}
				]
			}
		],
		Name
	);
}

const YieldingAccessor = (Name, value) => (
	{
		type: "SEQ",
		members: [{type: "ALIAS", content: {type: "SYMBOL", name: Name}, named: true, value}, {type: "SYMBOL", name: "_yield_body"}]
	}
);

Grammar.rules.computed_read = {
	type: "SEQ",
	members: [structuredClone(Grammar.rules.computed_getter.members[0]), YieldingAccessor("_read_specifier", "getter_specifier")]
};

const ModifyForms = Grammar.rules.computed_modify.members[1].members;

ModifyForms[0].members[1].members[0].name = "_yield_body";
ModifyForms[1].members[1].name = "_nested_block";
ModifyForms.push(YieldingAccessor("_yielding_mutate_specifier", "modify_specifier"));
Accessors.push(...["computed_init", "computed_read"].map(name => ({type: "SYMBOL", name})));
// アクセサーの属性を監視の宣言と同じ修飾子の並びとして読む
Grammar.rules._accessor_modifiers = {type: "REPEAT1", content: {type: "SYMBOL", name: "_conditional_attribute"}};

for(const {name} of Accessors) {
	const Parts = Grammar.rules[name].members;
	AssertGrammarShape(Parts[0], {type: "REPEAT", content: Grammar.rules._accessor_modifiers.content}, name);
	Parts[0] = {
		type: "CHOICE",
		members:
		[{type: "ALIAS", content: {type: "SYMBOL", name: "_accessor_modifiers"}, named: true, value: "modifiers"}, {type: "BLANK"}]
	};
}

// 値を渡すアクセサーの本体に入る時と出る時に，外部スキャナーへ囲みの境界を伝える
const YieldBody = structuredClone(Grammar.rules._block);
const Braces = YieldBody.content.members;

AssertGrammarShape(Braces[0], {type: "STRING", value: "{"}, "_block.open");
AssertGrammarShape(Braces[2], {type: "STRING", value: "}"}, "_block.close");
Braces.splice(1, 0, {type: "SYMBOL", name: "_yield_body_start"});
Braces.push({type: "SYMBOL", name: "_yield_body_end"});
Grammar.rules._yield_body = YieldBody;

// 其の中の関数・クロージャー・遅延の文・他のアクセサーは値を渡さない為，入る時と出る時の境界も伝える
// 外側に値を渡すアクセサーが無ければ，外部スキャナーは境界を返さない
const NestedBody = Body => {
	const Members = Body.members;
	AssertGrammarShape(Members.at(-1), {type: "STRING", value: "}"}, "nested_body.close");
	// 境界を伝える本体と，伝えない本体の選択の返戻
	return {
		type: "CHOICE",
		members: [
			Body,
			{
				type: "SEQ",
				members:
				[Members[0], {type: "SYMBOL", name: "_nested_body_start"}, ...Members.slice(1), {type: "SYMBOL", name: "_yield_body_end"}]
			}
		]
	};
};

Grammar.rules._nested_block = {...Grammar.rules._block, content: NestedBody(Grammar.rules._block.content)};
Grammar.rules.function_body.name = "_nested_block";
Grammar.rules.lambda_literal.content = NestedBody(Grammar.rules.lambda_literal.content);
Grammar.rules.computed_property = NestedBody(Grammar.rules.computed_property);
Grammar.rules.willset_didset_block.members = Grammar.rules.willset_didset_block.members.map(NestedBody);

// 開きの波括弧の直後（属性の後を含む）の `didSet`・`willSet` は，初期値の呼出の後置クロージャーでなく監視の本体を始める為，外部スキャナーの幅０のトークンで確定する
const Observed = Grammar.rules._expression_with_willset_didset.content.members;

AssertGrammarShape(Observed[2], {type: "SYMBOL", name: "willset_didset_block"}, "_expression_with_willset_didset.observers");
Observed.splice(2, 0, {type: "CHOICE", members: [{type: "SYMBOL", name: "_observers_start"}, {type: "BLANK"}]});

for(const Name of ["computed_init", "computed_setter"]) Grammar.rules[Name].members.at(-1).members[0].name = "_nested_block";

const [Getter, Borrower] = Grammar.rules.computed_getter.members[1].members;

Getter.members[1].members[0].name = Borrower.members[1].name = "_nested_block";

for(const Name of ["defer_statement", "didset_clause", "willset_clause"]) {
	const Body = Grammar.rules[Name].members.at(-1);
	AssertGrammarShape(Body, {type: "SYMBOL", name: "_block"}, Name + ".body");
	Body.name = "_nested_block";
}

// 改行を挟んでも呼出の並びよりアクセサーの修飾子を優先する
const AccessorModifiers = {
	_borrow_specifier: "mutation_modifier",
	_mutate_specifier: "mutation_modifier",
	_read_specifier: "mutation_modifier",
	_yielding_mutate_specifier: "mutation_modifier",
	didset_clause: "modifiers",
	getter_specifier: "mutation_modifier",
	init_specifier: "mutation_modifier",
	modify_specifier: "mutation_modifier",
	setter_specifier: "mutation_modifier",
	willset_clause: "modifiers"
};

for(const [Name, ModifierName] of Object.entries(AccessorModifiers)) {
	const [Modifier] = (Grammar.rules[Name].content ?? Grammar.rules[Name]).members;
	AssertGrammarShape(Modifier, {type: "CHOICE", members: [{type: "SYMBOL", name: ModifierName}, {type: "BLANK"}]}, Name);
	Modifier.members[0] = {
		type: "PREC_DYNAMIC",
		value: Object.keys(AccessorModifiers).length + 1,
		content: {
			type: "SEQ",
			members: [Modifier.members[0], {type: "CHOICE", members: [{type: "SYMBOL", name: "_implicit_semi"}, {type: "BLANK"}]}]
		}
	};
}

Grammar.conflicts.push(
	["_non_local_scope_modifier", ...Object.keys(AccessorModifiers).filter(Name => Name.endsWith("_specifier"))]
);

Grammar.externals.push(
	{type: "SYMBOL", name: "_body_statement_end"},
	{type: "SYMBOL", name: "_contextual_name_end"},
	{type: "SYMBOL", name: "_attribute_end"},
	{type: "STRING", value: "..."},
	{type: "STRING", value: "..<"},
	{type: "SYMBOL", name: "_three_dot_then_ws"},
	{type: "SYMBOL", name: "_prefix_operand_start"},
	{type: "SYMBOL", name: "_postfix_operator"},
	{type: "SYMBOL", name: "_separated_quest"},
	{type: "SYMBOL", name: "_line_operator_start"},
	{type: "SYMBOL", name: "_brace_line_end"},
	{type: "SYMBOL", name: "_diagnostic_text"},
	{type: "SYMBOL", name: "_yield_body_start"},
	{type: "SYMBOL", name: "_yield_body_end"},
	{type: "SYMBOL", name: "_closure_line_end"},
	{type: "SYMBOL", name: "_prefix_operator"},
	{type: "SYMBOL", name: "_nested_body_start"},
	{type: "SYMBOL", name: "_accessor_body_start"},
	{type: "SYMBOL", name: "_observers_start"}
);

// コメントは空白と同じ為，コメントの直後の `?` は後置でなく三項の演算子とし，外部スキャナーが返す
const Ternary = Grammar.rules.ternary_expression.content.members;

AssertGrammarShape(Ternary[1], {type: "SYMBOL", name: "_quest"}, "ternary_expression.operator");

Ternary[1] = {
	type: "CHOICE",
	members: [Ternary[1], {type: "ALIAS", content: {type: "SYMBOL", name: "_separated_quest"}, named: false, value: "?"}]
};

Grammar.extras.push({type: "SYMBOL", name: "_line_operator_start"});

// 言語の識別子の先頭・後続の文字の範囲（`Box₂`, `€` 等）を，Unicode の識別子の性質に無い文字も含めて読む
const IdentifierHead =
"\\x{A8}\\x{AA}\\x{AD}\\x{AF}\\x{B2}-\\x{B5}\\x{B7}-\\x{BA}\\x{BC}-\\x{BE}\\x{C0}-\\x{D6}\\x{D8}-\\x{F6}\\x{F8}-\\x{FF}" +
"\\x{100}-\\x{2FF}\\x{370}-\\x{167F}\\x{1681}-\\x{180D}\\x{180F}-\\x{1DBF}\\x{1E00}-\\x{1FFF}\\x{200B}-\\x{200D}" +
"\\x{202A}-\\x{202E}\\x{203F}-\\x{2040}\\x{2054}\\x{2060}-\\x{206F}\\x{2070}-\\x{20CF}\\x{2100}-\\x{218F}\\x{2460}-\\x{24FF}" +
"\\x{2776}-\\x{2793}\\x{2C00}-\\x{2DFF}\\x{2E80}-\\x{2FFF}\\x{3004}-\\x{3007}\\x{3021}-\\x{302F}\\x{3031}-\\x{303F}" +
"\\x{3040}-\\x{D7FF}\\x{F900}-\\x{FD3D}\\x{FD40}-\\x{FDCF}\\x{FDF0}-\\x{FE1F}\\x{FE30}-\\x{FE44}\\x{FE47}-\\x{FFFD}" +
"\\x{10000}-\\x{1FFFD}\\x{20000}-\\x{2FFFD}\\x{30000}-\\x{3FFFD}\\x{40000}-\\x{4FFFD}\\x{50000}-\\x{5FFFD}" +
"\\x{60000}-\\x{6FFFD}\\x{70000}-\\x{7FFFD}\\x{80000}-\\x{8FFFD}\\x{90000}-\\x{9FFFD}\\x{A0000}-\\x{AFFFD}" +
"\\x{B0000}-\\x{BFFFD}\\x{C0000}-\\x{CFFFD}\\x{D0000}-\\x{DFFFD}\\x{E0000}-\\x{EFFFD}";

const IdentifierBody = "\\x{300}-\\x{36F}\\x{1DC0}-\\x{1DFF}\\x{20D0}-\\x{20FF}\\x{FE20}-\\x{FE2F}";
const NameHead = "(_|[^a-z\\P{XID_Start}]|[^0-9#*\\P{Emoji}])";
const NameBody = "([^a-z\\P{XID_Continue}]|[\\p{Emoji}\\x{200D}])";
const Modifier = "(\\p{EMod}|\\x{FE0F}\\x{20E3}?)?";
const NameTail = Modifier + "(([a-z]|" + NameBody + ")" + Modifier + ")*";
const Identifier = "([a-z]|" + NameHead + ")" + NameTail;
const TypeName = Grammar.rules._type_name;

AssertGrammarShape(Grammar.rules._word, {type: "PATTERN", value: Identifier}, "_word");

AssertGrammarShape(
	TypeName,
	{
		type: "CHOICE",
		members: [
			{type: "SYMBOL", name: "_word"},
			{type: "PATTERN"},
			{type: "PATTERN"},
			{type: "TOKEN", content: {type: "SEQ", members: [{type: "STRING", value: "$"}, {type: "PATTERN", value: Identifier}]}},
			{type: "SYMBOL", name: "_contextual_simple_identifier"}
		]
	},
	"_type_name"
);

/**
 * 小文字だけの名前から予約語を除く
 * 外部スキャナーが読む `as` 等は予約語のトークンに指定出来ない
 * 予約語の総長 N，最長の語の長さ L に対して O(N L)
 * @param {string[]} Words 此処迄の接頭部に続く予約語の残り
 * @return {string} 予約語と一致しない名前の残りを読む正規表現
 */
function NonKeyword(Words) {
	// 次の文字で予約語を分け，何れの語にも続かない文字から先は任意の小文字を認める
	const Letters = new Set(Words.map(Word => Word[0]));
	const Other = [..."abcdefghijklmnopqrstuvwxyz"].filter(Char => !Letters.has(Char)).join(""), Branches = [`[${Other}][a-z]*`];
	for(const Letter of Letters) if(Letter) {
		Branches.push(Letter + NonKeyword(Words.filter(Word => Word.startsWith(Letter)).map(Word => Word.slice(1))));
	}
	// 予約語と一致しない接頭部だけが其の位置で終われる正規表現の返戻
	return "(" + Branches.join("|") + ")" + (Words.includes("") ? "" : "?");
}

AssertGrammarShape(Grammar.word, "_word", "word");
delete Grammar.word;
TypeName.members[0] = Grammar.rules._word;
delete Grammar.rules._word;
// 型の名前には識別子の選択肢の内，予約語を除いた物だけを認める
TypeName.members[0].value = "(" + NameHead + "|[a-z]+" + NameBody + ")" + NameTail + "|" + NonKeyword(["", ...ReservedWords]);
// エラーからの回復中に識別子へ還元されない予約語も，葉に残す
Grammar.rules.reserved_identifier = SimpleName[1];
SimpleName[1] = {type: "ALIAS", content: {type: "SYMBOL", name: "reserved_identifier"}, named: false, value: "keyword"};

for(const Member of [TypeName.members[0], TypeName.members[3].content.members[1]]) {
	Member.value = Member.value.replace(NameHead, () => "(" + NameHead + "|[" + IdentifierHead + "])").replaceAll(
		NameBody,
		() => "(" + NameBody + "|[" + IdentifierHead + IdentifierBody + "$])"
	);
}

// 宣言の途中でエラーに為っても型名が隠れない様に，宣言の還元前に名前付のノードにする
Grammar.rules.type_identifier = {type: "SYMBOL", name: "_type_name"};

const ClassDeclarations = Grammar.rules._modifierless_class_declaration.content.members;

for(
	const Field of [
		ClassDeclarations[0].members[1],
		ClassDeclarations[2].members[2],
		Grammar.rules._modifierless_typealias_declaration.members[1],
		Grammar.rules.associatedtype_declaration.members[2],
		Grammar.rules.protocol_declaration.content.members[2]
	]
) {
	AssertGrammarShape(
		Field,
		{
			type: "FIELD",
			name: "name",
			content: {type: "ALIAS", content: {type: "SYMBOL", name: "_type_name"}, named: true, value: "type_identifier"}
		},
		"declaration.name"
	);
	Field.content = {type: "SYMBOL", name: "type_identifier"};
}

// 型の本体のブロックコメントは，メンバーの区切でなく他の位置と同じコメントとして読み，式・型の途中のコメントでメンバーを終えない
AssertGrammarShape(
	Grammar.rules._class_member_separator,
	{type: "CHOICE", members: [{type: "SYMBOL", name: "_semi"}, {type: "SYMBOL", name: "multiline_comment"}]},
	"_class_member_separator"
);

Grammar.rules._class_member_separator.members.pop();

AssertGrammarShape(
	Grammar.rules._enum_member_separator,
	{
		type: "CHOICE",
		members: [
			{type: "SYMBOL", name: "_implicit_semi"},
			{type: "ALIAS", content: {type: "SYMBOL", name: "_explicit_semi"}, named: false, value: ";"},
			{type: "SEQ", members: [{type: "SYMBOL", name: "multiline_comment"}, {type: "CHOICE"}]}
		]
	},
	"_enum_member_separator"
);

Grammar.rules._enum_member_separator.members.pop();

// 上流は，シグネチャの後のブロックコメントを，区切と本体の前の両方で読む
// 区切でない為，本体の前も他の位置と同じコメントとし，`throws`・`->` 等の前のコメントも読む
AssertGrammarShape(
	Grammar.rules._trailing_function_body,
	{
		type: "SEQ",
		members: [
			{type: "REPEAT", content: {type: "SYMBOL", name: "multiline_comment"}},
			{type: "FIELD", name: "body", content: {type: "SYMBOL", name: "function_body"}}
		]
	},
	"_trailing_function_body"
);

Grammar.rules._trailing_function_body = Grammar.rules._trailing_function_body.members[1];
Grammar.conflicts = Grammar.conflicts.filter(Conflict => Conflict.join() !== "function_declaration");

// 絵文字の性質を持つ `#`・`*` は名前の文字でない為，名前の後続の文字から除く
const EmojiTail = JSON.stringify("[\\p{Emoji}\\x{200D}]").slice(1, -1);
const NameSymbolTail = JSON.stringify("\\x{200D}|[^#*\\P{Emoji}]").slice(1, -1);
const Extended = JSON.stringify(Grammar, null, 2);

if(!Extended.includes(EmojiTail)) throw new Error("unexpected identifier tail");

// 拡張した文法の出力
FileSystem.mkdirSync(Output, {recursive: true});
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), Extended.replaceAll(EmojiTail, () => NameSymbolTail) + "\n");

// 予約語の内，前の行の式・仮引数・演算子の宣言に続く語
const Continuations = ["as", "in", "is", "operator"];
// 同じ入口で外部スキャナーの境界の判定も拡張する（文法の形だけを検査する入力にはスキャナーが無い）
const ScannerSrc = Path.join(Path.dirname(Src), "scanner.c");

if(FileSystem.existsSync(ScannerSrc)) {
	// 上流の分岐の条件を書き換える断片の為，括弧の前の空白とインデントは上流のスキャナーの書方に合わせる
	// ブロックコメントの前・中の改行で文が終わる事は，コメントを返す時に同じ行の続きを先読みして決め，直後の走査へ引継ぐ
	// 続きが改行・`;`・行コメント・前の文へ続くトークンであれば引継がず，後の離れたトークンを誤って区切らない
	// ブロックコメントが続く間は，後のトークンを見る迄引継ぐ
	// 引き継いだ境界はコメントの直後で終え，続きを判定する先読の字を境界に含めない
	// 後ろに空白の無い行頭の演算子は，上流が前置の形を持つとする物に限らず前置の演算子とし，其の前で文を終える
	// １字の `<` は型引数も始める為，前の行へ続け，単独の行の `...` は，次の行の式へ続く中置の演算子とする
	// 式の始まりの `/` は，空白で始まらず，エスケープと対応しない `)` を除いた行内の `/` で空白の直後でもコメントの直前でもなく閉じれば正規表現，他は演算子とする
	// 式の後の，次の行の `(`・`[` は前の式へ続かない為，区切を受けない読みにも文の終わりを返して終わらせ，其処で文を終える読みだけを残す
	// 型だけの式の終わりを受ける読みには其れを返し，改行を直後の走査へ引継いで文の終わりも返す
	// 行頭の `async` は，同じ行に `let`・`var` が続けば次の宣言の，`(`・`[`・`.` が続けば同じ名前の呼出等の始まりとし，其の前で文を終える
	// 他の行頭の `async` は前の型・仮引数の並びに付く語とし，先読した字を語へ含めない様に，語の前の始まりだけを返して次の走査で読む
	// `yield` の後の演算子は，全体を読んで両側の空白で中置・前置・後置を分け，名前の終わりか `yield` の被演算子の始まりを返す
	// 其の幅０の境界は，後の空白を名前の側の式の範囲へ含めない様に，空白の前に置く
	// エラーの回復の間は全ての記号が有効と為る為，`yield` の後の幅０の始まりと，本体・名前の後の幅０の終わりを返さない
	// 状態の復元は，前の状態を残さない様に初期値から始める
	// 補間の後の生文字列の続きは，先頭の空白・改行・コメントの綴りも本文の為，他のトークンより先に読む
	// 補間の中にも生文字列が在る為，`#` の数と複数行の形かを入れ子毎に積み，続きを受けない所では新しい始まりとして読む
	// 複数行の生文字列は，３つの引用符に同じ数の `#` が続く所で閉じ，`\` と同じ数の `#` の次の１字はエスケープとして閉じに数えない
	// `#` の付く正規表現は，同じ数の `#` を伴う `/` で閉じ，開始の行に内容が無ければ，空白だけに続く閉じ迄の複数行を読む
	// 範囲の演算子を受けない位置では，内部の字句解析が先頭の `.` だけを返す為，全体を外部スキャナーが返し，演算子の途中で分けない
	// 前置の演算子の後の幅０の始まりは，右が空白・コメント・閉じ括弧・区切・ファイルの終わりでない時だけ返し，演算子の参照と分ける
	// 修飾語の次の行の修飾語は，実引数とコメントを経て宣言を始める語へ続けば，同じ宣言の一部とする
	// `actor`・`macro` は，宣言の名前に為る語が続く時だけ宣言を始める
	// `is` は，修飾語と同じ綴りの名前の次の行でも，前の式の型検査へ続ける
	// 語の後に `_`・`$` か ASCII でない字が続けば，其の語で始まる名前として，語の演算子にしない
	// 演算子は，続くコメントの開きの前で終える
	// 終わりを記録しない先読みでは，`/` の前で止め，残りを行頭の判定へ委ねる
	// 式に密着する `?`・`!` は，後に何が続いても１字ずつの後置の演算子で，並んでも１つの演算子を成さない
	// 式に密着する他の演算子は，後ろに空白・閉じ括弧・区切・`.` が在れば全体を１つの後置の演算子とする
	// 被演算子の位置に在り，後ろに被演算子の無いコメントの終わりの列は，`*` と後置の `/` に分けて読まない様に，式の中で受けない記号として全体を返す
	// 独自の演算子の末尾の `<` も，前置・中置の何れでも綴りに含める
	// １字の `<` と `>` で始まる物は型引数の括弧，`=`・`->` は固定の記号とし，型の直後の `&` は型の合成とする
	// コメントは空白と同じ為，直後に演算子の字の在るコメントの終わりの列を引継ぎ，其の位置の演算子を式に密着する物と読まない
	// `unsafe` の後の前置演算子の先読みでも，コメントの開きは右側の空白とする
	// 単項の `!`・`~`・`++`・`--` も，式の後で両側に空白が在れば中置の独自演算子である
	// 両側に密着した `++`・`--` は中置とし，式に密着した `!` は前述の通り後置とする
	// 行頭の演算子は，コメントの後も同じ規則で前の文への接続を決める
	// 前置の位置では，演算子の途中の `/` が正規表現を開くか先読みする
	// 閉じが見付かれば直前で綴りを終える
	// 先読みの後でトークンの終わりを戻せない為，行頭のコメントの前と同じ幅０の始まりを返し，次の走査で綴りを読む
	// 本体の終わりを返した後の走査は，続く `.` を見ずに文の終わりを返す
	const Edits = [
		// `guard` の条件を終える `else` は，括弧の外の後置クロージャーに直接続かない
		[
			"        if (valid_symbols[ELSE_KEYWORD]) {",
			"        if (valid_symbols[ELSE_KEYWORD] && (!valid_symbols[CLOSURE_LINE_END] || is_recovering(valid_symbols))) {"
		],
		// `unsafe` の後の演算子は，何れの記号で始まる物も前置に為り得る
		[
			"        // None of these has a prefix form.\n        if (next == '=' || next == '*' || next == '%' || next == '<' ||" +
			" next == '>' || next == '|' || next == '^') {\n            return false;\n        }\n",
			""
		],
		[
			"        while (is_legal_custom_operator(2, next, lexer->lookahead)) {\n            advance(lexer);\n        }\n",
			"        while (is_legal_custom_operator(2, next, lexer->lookahead)) {\n" +
			"            bool slash = lexer->lookahead == '/';\n            advance(lexer);\n" +
			"            if (slash && (lexer->lookahead == '/' || lexer->lookahead == '*')) return false;\n        }\n"
		],
		[
			"        if ((last_examined_char != '<' || iswspace(lexer->lookahead)) && mark_end) {\n",
			"        if (mark_end && !at_comment && (ends_operand || last_examined_char != '<' || iswspace(lexer->lookahead))) {\n"
		],
		// 後置の `#if` の条件と枝の先読みでは，コメント内の改行を文の区切に使わない
		...[8, 16].map(
			Width => {
				const Indent = " ".repeat(Width);
				const Start = "enum TokenType comment;\n" + Indent + "if (eat_comment(lexer, NULL, /* mark_end */ false, ";
				// 改行の有無を受け取る領域を持つ呼出への置換の返戻
				return [Start + "&comment)", Start + "false, &(bool){false}, &comment)"];
			}
		),
		["#define TOKEN_COUNT 41\n", `#define TOKEN_COUNT ${Grammar.externals.length}\n`],
		// 文の区切や後置の読みを抑えるのは，外部スキャナーがディレクティブを読める時だけとする
		[
			"#define OPERATOR_COUNT 20\n",
			"static bool is_recovering(const bool *valid_symbols) {\n" +
			"    return valid_symbols[RAW_STR_CONTINUING_INDICATOR] && valid_symbols[IMPLICIT_SEMI];\n}\n\n" +
			"static bool can_scan_if(const bool *valid_symbols) {\n" +
			"    return valid_symbols[DIRECTIVE_IF] && (valid_symbols[RAW_STR_PART] || valid_symbols[DIRECTIVE_ENDIF]);\n}\n\n" +
			"#define OPERATOR_COUNT 22\n"
		],
		[
			"valid_symbols[POSTFIX_IF_MARKER] && !valid_symbols[DIRECTIVE_IF]",
			"valid_symbols[POSTFIX_IF_MARKER] && !can_scan_if(valid_symbols)"
		],
		["bool directive_is_valid = valid_symbols[DIRECTIVE_IF] ||", "bool directive_is_valid = can_scan_if(valid_symbols) ||"],
		// 点と名前の間の改行とコメントを越えて，条件コンパイルの枝の先頭のメンバーを確かめる
		[
			"    while (lexer->lookahead == ' ' || lexer->lookahead == '\\t') {\n        advance(lexer);\n    }\n\n    // `.0` is a member of a tuple.\n",
			"    if (!skip_whitespace_and_comments(lexer)) {\n        return false;\n    }\n\n    // `.0` is a member of a tuple.\n"
		],
		["    OPERATOR_INDEX_ASYNC\n};", "    OPERATOR_INDEX_ASYNC,\n    OPERATOR_INDEX_THREE_DOT,\n    OPERATOR_INDEX_HALF_OPEN\n};"],
		["    \"async\"\n};", "    \"async\",\n    \"...\",\n    \"..<\"\n};"],
		[
			"    ALPHANUMERIC      // async\n};",
			"    ALPHANUMERIC,     // async\n    OPERATOR_OR_DOT,  // ...\n    OPERATOR_OR_DOT   // ..<\n};"
		],
		[
			"    AS_BANG,\n    ASYNC_KEYWORD\n};",
			"    AS_BANG,\n    ASYNC_KEYWORD,\n    THREE_DOT_OPERATOR,\n    HALF_OPEN_OPERATOR\n};"
		],
		[
			"        0, // ASYNC_KEYWORD\n};",
			"        0, // ASYNC_KEYWORD\n        0, // THREE_DOT_OPERATOR\n        0, // HALF_OPEN_OPERATOR\n};"
		],
		[
			"    const bool *valid_symbols,\n    uint8_t *candidates\n",
			"    const bool *valid_symbols,\n    bool mark_end,\n    bool ends_operand,\n    uint8_t *candidates\n"
		],
		[
			"            valid_symbols[NIL_COALESCING_OPERATOR] ||\n",
			"            (valid_symbols[NIL_COALESCING_OPERATOR] && !ends_operand) ||\n"
		],
		[
			"    bool token_is_immediate,\n    const int32_t prior_char,\n",
			"    bool token_is_immediate,\n    bool ends_operand,\n    bool same_line,\n    const int32_t prior_char,\n"
		],
		[
			"                                /* token_is_immediate */ false,\n",
			"                                /* token_is_immediate */ false,\n                                /* ends_operand */ false,\n" +
			"                                /* same_line */ false,\n"
		],
		[
			"                            /* token_is_immediate */ false,\n                            prior_char,\n",
			"                            /* token_is_immediate */ false,\n                            /* ends_operand */ false,\n" +
			"                            /* same_line */ false,\n                            prior_char,\n"
		],
		[
			"    bool saw_operator = eat_operators(\n                            lexer,\n" +
			"                            valid_symbols,\n                            /* mark_end */ true,\n",
			"    first_char = lexer->lookahead;\n" +
			"    bool may_start_prefix = valid_symbols[REGEX_LITERAL] && valid_symbols[CUSTOM_OPERATOR] &&\n" +
			"            !is_recovering(valid_symbols) && comment != CONTINUE_PARSING_SLASH_CONSUMED &&\n" +
			"            is_legal_custom_operator(0, first_char, first_char);\n" + "    if (may_start_prefix) lexer->mark_end(lexer);\n" +
			"    bool saw_operator = eat_operators(\n                            lexer,\n                            valid_symbols,\n" +
			"                            /* mark_end */ !may_start_prefix,\n"
		],
		// 演算子の先読後に現れた記号は，現在のトークンの先頭ではない
		[
			"    bool saw_raw_str_part = eat_raw_str_part(state, lexer, valid_symbols, &raw_str_result);\n",
			"    bool saw_raw_str_part = ((first_char == '#' && comment != CONTINUE_PARSING_SLASH_CONSUMED) ||\n" +
			"                             (state->raw_str_depth && valid_symbols[RAW_STR_CONTINUING_INDICATOR])) &&\n" +
			"                            eat_raw_str_part(state, lexer, valid_symbols, &raw_str_result);\n"
		],
		[
			"    if (saw_operator) {\n        lexer->result_symbol = operator_result;\n        return true;\n    }\n",
			"    if (may_start_prefix && lexer->lookahead == '/') {\n" + "        advance(lexer);\n" +
			"        bool comment_start = lexer->lookahead == '/' || lexer->lookahead == '*';\n" +
			"        struct RegexScan scan = {0};\n" +
			"        bool before_regex = !comment_start && !iswspace(lexer->lookahead) && closes_regex(lexer, &scan);\n" +
			"        if (!saw_operator && (before_regex || comment_start)) return false;\n" +
			"        state->before_regex = before_regex;\n" + "        state->is_line_operator = true;\n" +
			"        lexer->result_symbol = LINE_OPERATOR_START;\n" + "        return true;\n" + "    }\n" +
			"    if (saw_operator) {\n        if (may_start_prefix) lexer->mark_end(lexer);\n" +
			"        lexer->result_symbol = operator_result;\n        return true;\n    }\n"
		],
		[
			"                            token_is_immediate,\n                            comment == ",
			"                            token_is_immediate,\n                            ends_operand,\n" +
			"                            !saw_line_break && !is_after_newline_comment,\n                            comment == "
		],
		[
			"            candidates[count++] = OPERATOR_INDEX_DOT;\n        }\n",
			"            candidates[count++] = OPERATOR_INDEX_DOT;\n        }\n" +
			"        if (mark_end && (!valid_symbols[THREE_DOT_OPERATOR] || valid_symbols[THREE_DOT_THEN_WS])) {\n" +
			"            candidates[count++] = OPERATOR_INDEX_THREE_DOT;\n        }\n" +
			"        if (mark_end && !valid_symbols[HALF_OPEN_OPERATOR]) {\n            candidates[count++] = OPERATOR_INDEX_HALF_OPEN;\n" +
			"        }\n"
		],
		[
			"    bool possible_custom_operator = valid_symbols[CUSTOM_OPERATOR] &&\n",
			"    if (ends_operand && first_char == '!' && valid_symbols[BANG] && !valid_symbols[FAKE_TRY_BANG]) {\n" +
			"        advance(lexer);\n        if (mark_end) lexer->mark_end(lexer);\n        *symbol_result = BANG;\n" +
			"        return true;\n    }\n    bool at_comment = false;\n    bool closes_comment = false;\n" +
			"    bool possible_custom_operator = valid_symbols[CUSTOM_OPERATOR] && !(ends_operand && first_char == '?') &&\n"
		],
		[
			"        while (may_be_regex && regex_scan.outcome == REGEX_UNDECIDED) {\n" +
			"            scan_regex_char(&regex_scan, lexer->lookahead);\n            lexer->advance(lexer, false);\n        }\n" +
			"        if (may_be_regex && regex_scan.outcome == REGEX_CLOSED) {\n",
			"        if (may_be_regex && closes_regex(lexer, &regex_scan)) {\n"
		],
		[
			"    bool spaced = before_comment || lexer->lookahead == '\\0' || iswspace(lexer->lookahead);\n",
			"    bool spaced = operator_role(false, !before_comment && is_right_bound(lexer)) == INFIX;\n"
		],
		["    case BANG:\n    default:", "    default:"],
		[
			"            matched_symbol = token_is_immediate\n",
			"            matched_symbol = ends_operand || (token_is_immediate && !valid_symbols[NIL_COALESCING_OPERATOR])\n"
		],
		["    '?', ':', '{'", "    ',', ':', '{'"],
		["    \"..\",\n", ""],
		[
			"        if (possible_custom_operator) {\n            for (int op_idx",
			"        if (possible_custom_operator && possible_operator_count == 0 && str_idx > (prior_char ? 1 : 0) &&\n" +
			"            !is_legal_custom_operator(str_idx, first_char, lexer->lookahead)) break;\n" +
			"        if (possible_custom_operator) {\n            for (int op_idx"
		],
		["#define RESERVED_OP_COUNT 31", "#define RESERVED_OP_COUNT 30"],
		[
			"    if (possible_custom_operator && !any_reserved_ops(reserved_operators)) {",
			"    if (possible_custom_operator && (at_comment || !any_reserved_ops(reserved_operators))) {"
		],
		[
			"    if (full_match != -1) {\n        // We have a match",
			"    bool right_bound = !at_comment && is_right_bound(lexer) &&\n" +
			"                       !(ends_operand && (first_char == '!' || first_char == '?' || lexer->lookahead == '.'));\n" +
			"    enum OperatorRole role = operator_role(ends_operand, right_bound);\n" +
			"    if (closes_comment && !right_bound && mark_end && !valid_symbols[POSTFIX_OPERATOR]) {\n" +
			"        lexer->mark_end(lexer);\n" + "        *symbol_result = IN_STRING_LITERAL;\n" + "        return true;\n" + "    }\n" +
			"    if (valid_symbols[POSTFIX_OPERATOR] && !is_recovering(valid_symbols) && !closes_comment) {\n" +
			// 同じ行の式の後でも前置の演算子を中置へ読み替えず，文の区切の不足を構文エラーにする
			// 先読済の１字で終わる演算子も，直後に被演算子が続けば前置
			// 予約された前置の `<` は型引数を開く
			"        if (role == PREFIX && same_line && full_match != OPERATOR_INDEX_DOT && !(first_char == '<' && str_idx == 1) &&\n" +
			"                (possible_custom_operator || (full_match != -1 && is_legal_custom_operator(0, first_char, first_char)) ||\n" +
			"                 (prior_char && !is_legal_custom_operator(0, first_char, lexer->lookahead)))) {\n" +
			"            if (mark_end) lexer->mark_end(lexer);\n" +
			"            *symbol_result = PREFIX_OPERATOR;\n            return true;\n        }\n" + "        bool matched = true;\n" +
			"        if (role == INFIX && mark_end && token_is_immediate && first_char == '?' &&\n" +
			"                str_idx == 1 && valid_symbols[SEPARATED_QUEST]) {\n" + "            *symbol_result = SEPARATED_QUEST;\n" +
			"        } else if (role == INFIX && valid_symbols[CUSTOM_OPERATOR] &&\n" +
			"                has_only_unary_forms(first_char, last_examined_char, str_idx)) {\n" +
			"            *symbol_result = CUSTOM_OPERATOR;\n" +
			"        } else if (role == POSTFIX && full_match == OPERATOR_INDEX_THREE_DOT && valid_symbols[THREE_DOT_THEN_WS]) {\n" +
			"            *symbol_result = THREE_DOT_THEN_WS;\n" +
			"        } else if (role == POSTFIX && is_custom_postfix(first_char, last_examined_char, str_idx,\n" +
			"                valid_symbols[DOUBLE_OPTIONAL])) {\n" + "            *symbol_result = POSTFIX_OPERATOR;\n" +
			"        } else {\n" + "            matched = false;\n" + "        }\n" + "        if (matched) {\n" +
			"            if (mark_end && !at_comment) lexer->mark_end(lexer);\n" + "            return true;\n" + "        }\n" +
			"    }\n" + "\n" + "    if (full_match != -1) {\n        // We have a match"
		],
		[
			"        uint32_t candidate_idx = 0;\n        while (candidate_idx < possible_operator_count) {",
			"        int32_t before_comment = -1;\n        bool is_fixed = possible_custom_operator && any_reserved_ops(reserved_operators);\n" +
			"        uint32_t candidate_idx = 0;\n        while (candidate_idx < possible_operator_count) {"
		],
		[
			"                enum IllegalTerminatorGroup illegal_terminators = OP_ILLEGAL_TERMINATORS[op_idx];\n",
			"                before_comment = op_idx;\n" +
			"                enum IllegalTerminatorGroup illegal_terminators = OP_ILLEGAL_TERMINATORS[op_idx];\n"
		],
		[
			"            if (!possible_custom_operator) {\n                break;\n",
			"            if (!possible_custom_operator && !(before_comment != -1 && lexer->lookahead == '/')) {\n                break;\n"
		],
		[
			"        last_examined_char = lexer->lookahead;\n        if (str_idx > 0) {\n",
			// `as` の後の `?`・`!` 迄を読んだ `as?`・`as!` も，コメントの手前で終わる
			"        if (before_comment != -1 && before_comment != full_match && lexer->lookahead == '/') {\n" +
			"            if (mark_end) {\n                lexer->mark_end(lexer);\n                full_match = -1;\n            } else {\n" +
			"                if (valid_symbols[REGEX_LITERAL] &&\n" +
			"                        OP_ILLEGAL_TERMINATORS[before_comment] == NON_WHITESPACE) return false;\n" +
			"                full_match = before_comment;\n                break;\n            }\n" +
			"        } else if (!mark_end && !may_be_regex && str_idx > 0 && encountered_ops == 0 && lexer->lookahead == '/') {\n" +
			"            *symbol_result = CUSTOM_OPERATOR;\n" +
			"            return full_match == -1 && (!is_fixed || (valid_symbols[POSTFIX_OPERATOR] &&\n" +
			"                    has_only_unary_forms(first_char, last_examined_char, str_idx)));\n        }\n" +
			"        int32_t previous_char = last_examined_char;\n" +
			"        last_examined_char = lexer->lookahead;\n        if (str_idx > 0) {\n"
		],
		[
			"        str_idx += 1;\n\n        if (encountered_ops == 0",
			"        str_idx += 1;\n" +
			"        closes_comment = closes_comment || (previous_char == '*' && last_examined_char == '/' &&\n" +
			"            lexer->lookahead != '*' && lexer->lookahead != '/');\n" +
			"        if (str_idx > 1 && full_match == -1 && last_examined_char == '/' &&\n" +
			"            (lexer->lookahead == '*' || lexer->lookahead == '/')) {\n" + "            at_comment = true;\n" +
			"            str_idx--;\n" + "            last_examined_char = previous_char;\n" +
			"            full_match = before_comment;\n" + "            possible_custom_operator = !is_fixed;\n" + "            break;\n" +
			"        }\n\n        if (encountered_ops == 0"
		],
		[
			"                                           valid_symbols,\n                                           possible_operators\n",
			"                                           valid_symbols,\n                                           mark_end,\n" +
			"                                           ends_operand,\n" + "                                           possible_operators\n"
		],
		[
			"    IMPLICIT_MEMBER_MARKER,\n    MULTI_HASH_REGEX_LITERAL\n};",
			"    IMPLICIT_MEMBER_MARKER,\n    REGEX_LITERAL,\n    CONDITION_CALL_START,\n    TYPE_EXPRESSION_END,\n    ASYNC_LINE_START,\n    OPERAND_START,\n    BODY_STATEMENT_END,\n    CONTEXTUAL_NAME_END,\n    ATTRIBUTE_END,\n    THREE_DOT_OPERATOR,\n    HALF_OPEN_OPERATOR,\n    THREE_DOT_THEN_WS,\n    PREFIX_OPERAND_START,\n    POSTFIX_OPERATOR,\n    SEPARATED_QUEST,\n    LINE_OPERATOR_START,\n    BRACE_LINE_END,\n    DIAGNOSTIC_TEXT,\n    YIELD_BODY_START,\n    YIELD_BODY_END,\n    CLOSURE_LINE_END,\n    PREFIX_OPERATOR,\n    NESTED_BODY_START,\n    ACCESSOR_BODY_START,\n    OBSERVERS_START\n};"
		],
		[
			"static bool is_cross_semi_token(enum TokenType op) {\n    switch(op) {\n",
			"static bool is_cross_semi_token(enum TokenType op, bool infix) {\n    switch(op) {\n" +
			"    case BANG:\n    case CONJUNCTION_OPERATOR:\n    case DISJUNCTION_OPERATOR:\n    case EQ_EQ:\n" +
			"    case NIL_COALESCING_OPERATOR:\n        return infix;\n"
		],
		["    case EQUAL_SIGN:\n    case EQ_EQ:\n    case PLUS_THEN_WS:\n", "    case EQUAL_SIGN:\n    case PLUS_THEN_WS:\n"],
		["    case ASYNC_KEYWORD:\n    case CUSTOM_OPERATOR:\n    case CONJUNCTION_OPERATOR:\n    case DISJUNCTION_OPERATOR:\n", ""],
		[
			"static bool eat_operators(\n",
			"static bool closes_regex(TSLexer *lexer, struct RegexScan *scan) {\n" +
			"    while (scan->outcome == REGEX_UNDECIDED) {\n        scan_regex_char(scan, lexer->lookahead);\n" +
			"        advance(lexer);\n    }\n    return scan->outcome == REGEX_CLOSED;\n}\n\n" +
			"static bool is_blank(int32_t character) {\n    return iswspace(character) && character != '\\n' && character != '\\r';\n}\n\n" +
			"static bool is_right_bound(TSLexer *lexer) {\n    switch (lexer->lookahead) {\n" +
			"    case ')':\n    case ',':\n    case ':':\n    case ']':\n    case '}':\n        return false;\n" +
			"    default:\n        return !should_treat_as_wspace(lexer->lookahead) && !lexer->eof(lexer);\n    }\n}\n\n" +
			"enum OperatorRole { INFIX, POSTFIX, PREFIX };\n" + "\n" +
			"static enum OperatorRole operator_role(bool left_bound, bool right_bound) {\n" +
			"    if (left_bound == right_bound) return INFIX;\n" + "    return left_bound ? POSTFIX : PREFIX;\n" + "}\n" + "\n" +
			"static bool has_only_unary_forms(int32_t first, int32_t last, int32_t length) {\n" +
			"    if (length == 1) return first == '!' || first == '~';\n" +
			"    return length == 2 && first == last && (first == '+' || first == '-');\n}\n\n" +
			"static bool is_custom_postfix(int32_t first, int32_t last, int32_t length, bool after_type) {\n" +
			"    if (!is_legal_custom_operator(0, first, first) || first == '!' || first == '>' || first == '?') return false;\n" +
			"    if (length == 1) return first != '.' && first != '<' && first != '=' && !(first == '&' && after_type);\n" +
			"    return length != 2 || (!has_only_unary_forms(first, last, length) && !(first == '-' && last == '>'));\n" + "}\n" + "\n" +
			"static void save_comment_end(struct ScannerState *state, TSLexer *lexer) {\n" +
			"    if (is_legal_custom_operator(0, lexer->lookahead, lexer->lookahead)) {\n" +
			"        state->comment_end_column = lexer->get_column(lexer);\n    }\n}\n\n" +
			"static bool is_identifier_char(int32_t character) {\n    return character > 127 || iswalnum(character) || character == '_' || character == '$';\n}\n\n" +
			"static bool starts_async_statement(TSLexer *lexer) {\n" +
			"    while (is_blank(lexer->lookahead)) {\n        advance(lexer);\n    }\n" +
			"    if (lexer->lookahead == '(' || lexer->lookahead == '[' || lexer->lookahead == '.') {\n        return true;\n    }\n" +
			"    const char *word = lexer->lookahead == 'l' ? \"let\" : \"var\";\n    while (*word && lexer->lookahead == *word) {\n" +
			"        advance(lexer);\n        word++;\n    }\n" +
			"    return !*word && !is_identifier_char(lexer->lookahead);\n}\n\nstatic bool eat_operators(\n"
		],
		[
			"if (iswalnum(lexer->lookahead) && illegal_terminators == ALPHANUMERIC) {",
			"if (is_identifier_char(lexer->lookahead) && illegal_terminators == ALPHANUMERIC) {"
		],
		[
			"if (lexer->lookahead != 's') {",
			"if (" + Continuations.filter(Word => Word.startsWith("i")).map(Word => "lexer->lookahead != '" + Word[1] + "'").join(" && ") +
			") {"
		],
		[
			"return iswalnum(lexer->lookahead) || lexer->lookahead == '_' ? LINE_STARTS_STATEMENT : LINE_CONTINUES;",
			"return is_identifier_char(lexer->lookahead) ? LINE_STARTS_STATEMENT : LINE_CONTINUES;"
		],
		[
			"        enum TokenType matched_symbol = OP_SYMBOLS[full_match];\n",
			"        enum TokenType matched_symbol = OP_SYMBOLS[full_match];\n" +
			"        if (matched_symbol == ASYNC_KEYWORD && starts_async_statement(lexer)) {\n            return false;\n        }\n"
		],
		[
			"    // Consume any whitespace at the start.\n    bool token_is_immediate = !should_treat_as_wspace(lexer->lookahead);\n",
			"    if (valid_symbols[YIELD_BODY_START] != valid_symbols[YIELD_BODY_END]) {\n" +
			"        bool is_end = valid_symbols[YIELD_BODY_END];\n" +
			"        state->yield_scopes = is_end ? state->yield_scopes >> 1 : state->yield_scopes << 1 | 1;\n" +
			"        lexer->result_symbol = is_end ? YIELD_BODY_END : YIELD_BODY_START;\n" +
			"        lexer->mark_end(lexer);\n        return true;\n    }\n" +
			"    if (state->yield_scopes && valid_symbols[NESTED_BODY_START] && !is_recovering(valid_symbols)) {\n" +
			"        state->yield_scopes <<= 1;\n        lexer->result_symbol = NESTED_BODY_START;\n" +
			"        lexer->mark_end(lexer);\n        return true;\n    }\n" +
			"    if (state->is_line_operator) {\n        bool before_regex = state->before_regex;\n" +
			"        state->before_regex = false;\n        state->is_line_operator = false;\n" +
			"        while (iswspace(lexer->lookahead)) {\n" +
			"            lexer->advance(lexer, true);\n        }\n        enum TokenType line_operator;\n" +
			"        if (!eat_operators(lexer, valid_symbols, !before_regex, false, false, false, '\\0', &line_operator)) {\n" +
			"            return false;\n        }\n" +
			"        if (before_regex) lexer->mark_end(lexer);\n        lexer->result_symbol = line_operator;\n        return true;\n" +
			"    }\n" + "    if (valid_symbols[DIAGNOSTIC_TEXT] && !is_recovering(valid_symbols)) {\n" +
			"        lexer->result_symbol = DIAGNOSTIC_TEXT;\n        return eat_diagnostic(lexer);\n    }\n" +
			"    bool saw_slash = false;\n    if (valid_symbols[PREFIX_OPERAND_START] && !is_recovering(valid_symbols) && is_right_bound(lexer)) {\n" +
			"        lexer->mark_end(lexer);\n        saw_slash = lexer->lookahead == '/';\n        if (saw_slash) advance(lexer);\n" +
			"        if (!saw_slash || (lexer->lookahead != '/' && lexer->lookahead != '*')) {\n" +
			"            lexer->result_symbol = PREFIX_OPERAND_START;\n            return true;\n        }\n    }\n" +
			"    if (state->raw_str_depth > 0 && valid_symbols[RAW_STR_CONTINUING_INDICATOR] && !is_recovering(valid_symbols)) {\n" +
			"        enum TokenType raw_str_result;\n        if (!eat_raw_str_part(state, lexer, valid_symbols, &raw_str_result)) {\n" +
			"            return false;\n        }\n        lexer->result_symbol = raw_str_result;\n        return true;\n    }\n\n" +
			"    if (state->ends_statement) {\n        state->ends_statement = false;\n        lexer->mark_end(lexer);\n" +
			"        lexer->result_symbol = IMPLICIT_SEMI;\n        return valid_symbols[IMPLICIT_SEMI];\n    }\n\n" +
			"    // Consume any whitespace at the start.\n    bool token_is_immediate = !should_treat_as_wspace(lexer->lookahead);\n" +
			"    bool ends_operand = token_is_immediate && valid_symbols[POSTFIX_OPERATOR] && !is_recovering(valid_symbols) &&\n" +
			"        (state->comment_end_column == 0 || lexer->get_column(lexer) != state->comment_end_column);\n" +
			"    state->comment_end_column = 0;\n" + "    if (valid_symbols[CONTEXTUAL_NAME_END] && !is_recovering(valid_symbols)) {\n" +
			"        lexer->result_symbol = (state->yield_scopes & 1) && valid_symbols[OPERAND_START] ? OPERAND_START : CONTEXTUAL_NAME_END;\n" +
			"        return true;\n    }\n" +
			"    if (valid_symbols[CONDITION_CALL_START]) {\n        while (is_blank(lexer->lookahead)) {\n" +
			"            lexer->advance(lexer, true);\n            lexer->mark_end(lexer);\n        }\n" +
			"        if (lexer->lookahead == '(') {\n            lexer->result_symbol = CONDITION_CALL_START;\n            return true;\n" +
			"        }\n    }\n"
		],
		[
			"struct ScannerState {\n    uint32_t ongoing_raw_str_hash_count;\n" +
			"    // Whether the ongoing raw string is delimited by `\"\"\"`, and so may contain line breaks.\n" +
			"    bool ongoing_raw_str_is_multiline;\n};",
			"#define SCANNER_HEADER_SIZE (sizeof(uint32_t) + sizeof(uint64_t) + 2)\n" +
			"#define RAW_STR_DEPTH_LIMIT ((TREE_SITTER_SERIALIZATION_BUFFER_SIZE - SCANNER_HEADER_SIZE) / sizeof(uint32_t))\n\n" +
			"struct ScannerState {\n    uint32_t raw_str_delimiters[RAW_STR_DEPTH_LIMIT];\n    uint32_t raw_str_depth;\n" +
			"    uint32_t comment_end_column;\n    // The enclosing bodies from the innermost out, a set bit where `yield` passes a value\n    uint64_t yield_scopes;\n    bool is_after_newline_comment;\n    bool is_after_line_comment;\n    bool ends_statement;\n    bool is_line_operator;\n" +
			"    bool before_regex;\n};"
		],
		[
			"    state->ongoing_raw_str_hash_count = 0;\n    state->ongoing_raw_str_is_multiline = false;\n}",
			"    state->raw_str_depth = 0;\n    state->comment_end_column = 0;\n    state->is_after_newline_comment = false;\n    state->is_after_line_comment = false;\n" +
			"    state->yield_scopes = 0;\n    state->ends_statement = false;\n    state->is_line_operator = false;\n    state->before_regex = false;\n}"
		],
		[
			"    uint32_t hash_count = state->ongoing_raw_str_hash_count;\n    buffer[0] = (hash_count >> 24) & 0xff;\n" +
			"    buffer[1] = (hash_count >> 16) & 0xff;\n    buffer[2] = (hash_count >> 8) & 0xff;\n" +
			"    buffer[3] = (hash_count) & 0xff;\n    buffer[4] = state->ongoing_raw_str_is_multiline;\n    return 5;\n}",
			"    unsigned length = state->raw_str_depth * sizeof(uint32_t);\n" +
			"    buffer[0] = state->is_after_newline_comment | state->is_line_operator << 1 | state->before_regex << 2 | state->is_after_line_comment << 3;\n" +
			"    buffer[1] = state->ends_statement;\n    memcpy(buffer + 2, &state->comment_end_column, sizeof(uint32_t));\n    memcpy(buffer + 2 + sizeof(uint32_t), &state->yield_scopes, sizeof(uint64_t));\n" +
			"    memcpy(buffer + SCANNER_HEADER_SIZE, state->raw_str_delimiters, length);\n    return length + SCANNER_HEADER_SIZE;\n}"
		],
		[
			"    unsigned length\n) {\n    if (length < 5) {\n        return;\n    }\n\n    uint32_t hash_count = (\n" +
			[24, 16, 8].map((Shift, Idx) => `${" ".repeat(30)}(((uint32_t) (uint8_t) buffer[${Idx}]) << ${Shift}) |\n`).join("") +
			`${" ".repeat(30)}(((uint32_t) (uint8_t) buffer[3]))\n${" ".repeat(26)});\n`,
			"    unsigned length\n) {\n    tree_sitter_swift_external_scanner_reset(payload);\n    if (length == 0) {\n        return;\n    }\n\n"
		],
		[
			"    state->ongoing_raw_str_hash_count = hash_count;\n    state->ongoing_raw_str_is_multiline = buffer[4];\n}\n\nstatic void advance(",
			"    state->is_after_newline_comment = buffer[0] & 1;\n    state->is_after_line_comment = (buffer[0] >> 3) & 1;\n    state->is_line_operator = (buffer[0] >> 1) & 1;\n" +
			"    state->before_regex = (buffer[0] >> 2) & 1;\n" + "    state->ends_statement = buffer[1];\n" +
			"    memcpy(&state->comment_end_column, buffer + 2, sizeof(uint32_t));\n    memcpy(&state->yield_scopes, buffer + 2 + sizeof(uint32_t), sizeof(uint64_t));\n" +
			"    state->raw_str_depth = (length - SCANNER_HEADER_SIZE) / sizeof(uint32_t);\n" +
			"    memcpy(state->raw_str_delimiters, buffer + SCANNER_HEADER_SIZE, length - SCANNER_HEADER_SIZE);\n}\n\nstatic void advance("
		],
		[
			"    uint32_t hash_count = state->ongoing_raw_str_hash_count;\n    bool is_multiline = state->ongoing_raw_str_is_multiline;\n",
			"    bool is_continuing = valid_symbols[RAW_STR_CONTINUING_INDICATOR] && state->raw_str_depth > 0;\n" +
			"    uint32_t delimiter = is_continuing ? state->raw_str_delimiters[state->raw_str_depth - 1] : 0;\n" +
			"    uint32_t hash_count = delimiter >> 1;\n    bool is_multiline = delimiter & 1;\n    uint32_t quote_count = 0;\n"
		],
		[
			"        return *symbol_result != HASH_SYMBOL;\n    } else if (hash_count == 0) {\n",
			"        return *symbol_result != HASH_SYMBOL;\n    } else if (!is_continuing) {\n"
		],
		[
			"            return false;\n        }\n\n    } else if (valid_symbols[RAW_STR_CONTINUING_INDICATOR]) {\n",
			"            return false;\n        }\n\n    } else {\n"
		],
		[
			"        // anything to do except continue.\n    } else {\n        return false;\n    }\n",
			"        // anything to do except continue.\n    }\n"
		],
		[
			"                *symbol_result = RAW_STR_PART;\n                state->ongoing_raw_str_hash_count = hash_count;\n" +
			"                state->ongoing_raw_str_is_multiline = is_multiline;\n",
			"                *symbol_result = RAW_STR_PART;\n                if (!is_continuing) {\n" +
			"                    if (state->raw_str_depth == RAW_STR_DEPTH_LIMIT) {\n                        return false;\n" +
			"                    }\n                    state->raw_str_delimiters[state->raw_str_depth++] = hash_count << 1 | is_multiline;\n                }\n"
		],
		["limit_search = state->ongoing_raw_str_hash_count > 0 &&", "limit_search = is_continuing &&"],
		[
			"                state->ongoing_raw_str_hash_count = 0;\n                state->ongoing_raw_str_is_multiline = false;\n",
			"                if (is_continuing) {\n                    state->raw_str_depth--;\n                }\n"
		],
		[
			"            last_char = lexer->lookahead;\n            advance(lexer);\n            if (last_char != '\\\\' ||",
			"            last_char = lexer->lookahead;\n            quote_count = last_char == '\"' ? quote_count + 1 : 0;\n            advance(lexer);\n            if (last_char != '\\\\' ||"
		],
		[
			"            } else if (last_char == '\"') {\n",
			"            } else if (last_char == '\\\\') {\n" +
			"                if (lexer->lookahead != '\\n' && lexer->lookahead != '\\r') {\n                    advance(lexer);\n                }\n" +
			"            } else if (last_char == '\"' && (!is_multiline || quote_count >= 3)) {\n"
		],
		[
			"            // Nothing special happened - let the string continue.\n        }\n",
			"            // Nothing special happened - let the string continue.\n        }\n        quote_count = 0;\n"
		],
		[
			"static enum ParseDirective eat_comment(\n    TSLexer *lexer,\n    const bool *valid_symbols,\n    bool mark_end,\n",
			"static enum ParseDirective eat_comment(\n    TSLexer *lexer,\n    const bool *valid_symbols,\n    bool mark_end,\n" +
			"    bool saw_slash,\n    bool *saw_newline,\n"
		],
		[
			"    if (lexer->lookahead != '/') {\n        return CONTINUE_PARSING_NOTHING_FOUND;\n    }\n\n    advance(lexer);\n",
			"    if (!saw_slash) {\n        if (lexer->lookahead != '/') {\n            return CONTINUE_PARSING_NOTHING_FOUND;\n        }\n" +
			"        advance(lexer);\n    }\n"
		],
		[
			"static enum LineStart eat_line_start(\n    TSLexer *lexer,\n    const bool *valid_symbols,\n",
			"static enum LineStart eat_line_start(\n    TSLexer *lexer,\n    const bool *valid_symbols,\n    bool mark_end,\n"
		],
		[
			"        if (!is_cross_semi_token(*symbol_result)) {\n            return LINE_STARTS_STATEMENT;\n        }\n" +
			"        lexer->mark_end(lexer);\n        return LINE_CONTINUES_WITH_TOKEN;\n",
			"        if (lexer->lookahead != '/') {\n" +
			"            if (!is_cross_semi_token(*symbol_result, operator_role(false, is_right_bound(lexer)) == INFIX)) {\n" +
			"                return LINE_STARTS_STATEMENT;\n            }\n            if (mark_end) lexer->mark_end(lexer);\n" +
			"            return LINE_CONTINUES_WITH_TOKEN;\n        }\n"
		],
		[
			"            if (saw_operator) {\n                lexer->mark_end(lexer);\n            }\n",
			"            has_slash = true;\n"
		],
		[
			"    bool before_comment = false;\n    while (!before_comment",
			"    bool before_comment = false;\n    bool has_slash = false;\n    while (!before_comment"
		],
		[
			"    if (saw_operator) {\n        if (!spaced) {\n",
			"    if (saw_operator || (has_slash && !before_comment && valid_symbols[CUSTOM_OPERATOR])) {\n" +
			"        bool is_own_statement = before_comment && *symbol_result != CUSTOM_OPERATOR &&\n" +
			"                !is_cross_semi_token(*symbol_result, true);\n" + "        if (!spaced || is_own_statement) {\n"
		],
		[
			"        if (!before_comment) {\n            lexer->mark_end(lexer);\n        }\n",
			"        // The end of an operator before a comment is known only past the `/`, so the next scan reads that operator.\n" +
			"        *symbol_result = before_comment ? LINE_OPERATOR_START : CUSTOM_OPERATOR;\n" +
			"        if (mark_end && !before_comment) lexer->mark_end(lexer);\n"
		],
		[
			"        // Only an operator that has a prefix form can start a statement; so can a `<#placeholder#>`.\n" +
			"        bool has_prefix_form = first_char == '&' || first_char == '~' || first_char == '+' || first_char == '-' ||\n" +
			"                               first_char == '!' || first_char == '.' || first_char == '/' ||\n" +
			"                               (first_char == '<' && lexer->lookahead == '#');\n" +
			"        return has_prefix_form ? LINE_STARTS_STATEMENT : LINE_CONTINUES;\n" + "    }\n" + "\n" +
			"    // `...` alone on its line is the unbounded range, so an operator starting with `.` needs its operand beside it.\n" +
			"    if (first_char == '.') {\n" + "        while (lexer->lookahead == ' ' || lexer->lookahead == '\\t') {\n" +
			"            advance(lexer);\n" + "        }\n" +
			"        if (before_comment || lexer->lookahead == '/' || lexer->lookahead == '\\n' || lexer->lookahead == '\\r' || lexer->lookahead == '\\0') {\n" +
			"            return LINE_STARTS_STATEMENT;\n" + "        }\n" + "    }\n" + "\n" + "    return LINE_CONTINUES;\n" + "}\n",
			"        bool is_type_args = first_char == '<' && lexer->get_column(lexer) == first_column + 1 && lexer->lookahead != '#';\n" +
			"        return is_type_args ? LINE_CONTINUES : LINE_STARTS_STATEMENT;\n    }\n\n" + "    return LINE_CONTINUES;\n}\n"
		],
		[
			"    // `is` is a reserved word, so it can only be the cast check.\n",
			"    uint32_t first_column = first_char == '<' ? lexer->get_column(lexer) : 0;\n\n" +
			"    // `is` is a reserved word, so it can only be the cast check.\n"
		],
		[
			"            if (NON_CONSUMING_CROSS_SEMI_CHARS[i] == lookahead) {\n                return CONTINUE_PARSING_NOTHING_FOUND;\n",
			"            if (NON_CONSUMING_CROSS_SEMI_CHARS[i] == lookahead && (!is_after_newline_comment || ends_before_brace(lookahead, valid_symbols))) {\n" +
			"                if (!ends_before_brace(lookahead, valid_symbols)) {\n                    return CONTINUE_PARSING_NOTHING_FOUND;\n                }\n" +
			"                *symbol_result = valid_symbols[CLOSURE_LINE_END] ? CLOSURE_LINE_END : BRACE_LINE_END;\n                return STOP_PARSING_TOKEN_FOUND;\n"
		],
		[
			"static enum ParseDirective eat_whitespace(\n",
			"static bool ends_before_brace(int32_t next_char, const bool *valid_symbols) {\n" +
			"    return next_char == '{' && (valid_symbols[BRACE_LINE_END] || valid_symbols[CLOSURE_LINE_END]) && !is_recovering(valid_symbols);\n}\n\n" +
			"static bool ends_before_bracket(TSLexer *lexer, const bool *valid_symbols) {\n" +
			"    return (valid_symbols[AS_KEYWORD] || valid_symbols[TYPE_EXPRESSION_END] || valid_symbols[ATTRIBUTE_END]) &&\n" +
			"           !valid_symbols[IMPLICIT_SEMI] && !valid_symbols[RAW_STR_PART] &&\n" +
			"           (lexer->lookahead == '(' || lexer->lookahead == '[');\n}\n\n" +
			"static bool ends_body_before_member(TSLexer *lexer, const bool *valid_symbols) {\n" +
			"    return valid_symbols[BODY_STATEMENT_END] && !is_recovering(valid_symbols) && lexer->lookahead == '.';\n}\n\n" +
			"static bool ends_statement_after_comment(TSLexer *lexer, const bool *valid_symbols, bool is_line_start) {\n" +
			"    while (is_blank(lexer->lookahead)) {\n        advance(lexer);\n    }\n" +
			"    if (ends_before_bracket(lexer, valid_symbols) || ends_body_before_member(lexer, valid_symbols)) {\n        return true;\n    }\n" +
			"    int32_t first_char = lexer->lookahead;\n    if (should_treat_as_wspace(first_char)) {\n        return false;\n    }\n" +
			"    if (first_char == '/') {\n        advance(lexer);\n" +
			"        if (lexer->lookahead == '/' || lexer->lookahead == '*') {\n            return lexer->lookahead == '*';\n        }\n    }\n" +
			"    for (int i = 0; i < NON_CONSUMING_CROSS_SEMI_CHAR_COUNT; i++) {\n" +
			"        if (NON_CONSUMING_CROSS_SEMI_CHARS[i] == (uint32_t)first_char) {\n" +
			"            return is_line_start && ends_before_brace(first_char, valid_symbols);\n        }\n    }\n" +
			"    enum TokenType operator_result;\n    return valid_symbols[IMPLICIT_SEMI] && valid_symbols[EXPLICIT_SEMI] &&\n" +
			"           eat_line_start(lexer, valid_symbols, false, first_char == '/' ? '/' : '\\0', &operator_result) == LINE_STARTS_STATEMENT;\n}\n\n" +
			"/// Reports whether the brace at the current position opens property observers, whose first word may follow attributes.\n" +
			"static bool is_at_observers(TSLexer *lexer, const bool *valid_symbols) {\n" +
			"    if (lexer->lookahead != '{' || !valid_symbols[OBSERVERS_START] || is_recovering(valid_symbols)) {\n        return false;\n    }\n" +
			"    advance(lexer);\n    while (eat_gap(lexer) && lexer->lookahead == '@') {\n        advance(lexer);\n" +
			"        while (is_identifier_char(lexer->lookahead) || lexer->lookahead == '.') {\n            advance(lexer);\n        }\n" +
			"        uint32_t depth = 0;\n        do {\n" +
			"            if (lexer->lookahead == '(') {\n                depth++;\n            } else if (lexer->lookahead == ')' && depth > 0) {\n" +
			"                depth--;\n            } else if (depth == 0 || lexer->eof(lexer)) {\n                break;\n            }\n" +
			"            advance(lexer);\n        } while (depth > 0);\n    }\n" +
			"    static const char* const observers[] = { \"didSet\", \"willSet\" };\n    char word[MAX_MODIFIER_LENGTH + 1] = \"\";\n" +
			"    return append_word(lexer, word) && contains_word(observers, WORD_COUNT(observers), word);\n}\n\n" +
			"static enum ParseDirective eat_whitespace(\n"
		],
		[
			"        if (semi_is_valid && may_be_postfix_if(lexer, valid_symbols)) {\n",
			"        if (lexer->lookahead == '{') {\n            bool opens_observers = is_at_observers(lexer, valid_symbols);\n" +
			"            *symbol_result = opens_observers ? OBSERVERS_START : IMPLICIT_SEMI;\n" +
			"            return opens_observers || semi_is_valid ? STOP_PARSING_TOKEN_FOUND : STOP_PARSING_NOTHING_FOUND;\n        }\n\n" +
			"        if (semi_is_valid && may_be_postfix_if(lexer, valid_symbols)) {\n"
		],
		[
			"    // Let's consume operators that can live after a \"semicolon\" style newline. Before we do that, though, we want to\n",
			"    if (lookahead == '{' && ws_directive != STOP_PARSING_TOKEN_FOUND && valid_symbols[OBSERVERS_START] && !is_recovering(valid_symbols)) {\n" +
			"        lexer->mark_end(lexer);\n        bool ends_line = ws_directive == CONTINUE_PARSING_TOKEN_FOUND;\n" +
			"        if (is_at_observers(lexer, valid_symbols)) {\n            *symbol_result = OBSERVERS_START;\n" +
			"            return STOP_PARSING_TOKEN_FOUND;\n        }\n        if (ends_line && ends_before_brace(lookahead, valid_symbols)) {\n" +
			"            *symbol_result = valid_symbols[CLOSURE_LINE_END] ? CLOSURE_LINE_END : BRACE_LINE_END;\n" +
			"            return STOP_PARSING_TOKEN_FOUND;\n        }\n        *symbol_result = IMPLICIT_SEMI;\n" +
			"        return ends_line && is_after_newline_comment && semi_is_valid ? STOP_PARSING_TOKEN_FOUND : STOP_PARSING_NOTHING_FOUND;\n    }\n\n" +
			"    // Let's consume operators that can live after a \"semicolon\" style newline. Before we do that, though, we want to\n"
		],
		[
			"                    switch (eat_line_start(lexer, valid_symbols, '/', symbol_result)) {\n",
			"                    switch (eat_line_start(lexer, valid_symbols, true, '/', symbol_result)) {\n"
		],
		[
			"        default:\n            advance(lexer);\n            after_star = false;\n",
			"        case '\\n':\n        case '\\r':\n            *saw_newline = true;\n        // fall through\n" +
			"        default:\n            advance(lexer);\n            after_star = false;\n"
		],
		[
			"            any_comment = eat_comment(lexer, valid_symbols, /* mark_end */ false, &multiline_comment_result);\n",
			"            bool saw_newline = false;\n" +
			"            any_comment = eat_comment(lexer, valid_symbols, /* mark_end */ false, /* saw_slash */ false, &saw_newline, &multiline_comment_result);\n"
		],
		[
			"    const bool *valid_symbols,\n    enum TokenType *symbol_result,\n    bool *saw_line_break\n) {\n    enum ParseDirective ws_directive = CONTINUE_PARSING_NOTHING_FOUND;",
			"    const bool *valid_symbols,\n    bool is_after_newline_comment,\n    enum TokenType *symbol_result,\n    bool *saw_line_break\n) {\n" +
			"    enum ParseDirective ws_directive = is_after_newline_comment ? CONTINUE_PARSING_TOKEN_FOUND : CONTINUE_PARSING_NOTHING_FOUND;\n" +
			"    if (is_after_newline_comment) lexer->mark_end(lexer);"
		],
		[
			"    bool semi_is_valid = valid_symbols[IMPLICIT_SEMI] && valid_symbols[EXPLICIT_SEMI];\n",
			"    bool semi_is_valid = valid_symbols[IMPLICIT_SEMI] && (valid_symbols[EXPLICIT_SEMI] || is_after_newline_comment);\n"
		],
		[
			"        return ws_directive;\n    }\n\n    return CONTINUE_PARSING_NOTHING_FOUND;\n}\n\n#define DIRECTIVE_COUNT 4\n",
			"        return ws_directive;\n    }\n\n" +
			"    if (ws_directive != CONTINUE_PARSING_NOTHING_FOUND && ends_before_bracket(lexer, valid_symbols)) {\n" +
			"        *symbol_result = valid_symbols[ATTRIBUTE_END] ? ATTRIBUTE_END :\n" +
			"            valid_symbols[TYPE_EXPRESSION_END] ? TYPE_EXPRESSION_END : IMPLICIT_SEMI;\n" +
			"        return STOP_PARSING_TOKEN_FOUND;\n    }\n\n" +
			"    return CONTINUE_PARSING_NOTHING_FOUND;\n}\n\n#define DIRECTIVE_COUNT 4\n"
		],
		[
			"        *symbol_result = lookahead == ';' ? EXPLICIT_SEMI : IMPLICIT_SEMI;\n",
			"        if (ends_body_before_member(lexer, valid_symbols)) {\n" +
			"            *symbol_result = BODY_STATEMENT_END;\n            return STOP_PARSING_TOKEN_FOUND;\n        }\n" +
			"        *symbol_result = lookahead == ';' ? EXPLICIT_SEMI : IMPLICIT_SEMI;\n"
		],
		[
			"    enum ParseDirective ws_directive = eat_whitespace(lexer, valid_symbols, &ws_result, &saw_line_break);\n" +
			"    if (ws_directive == STOP_PARSING_TOKEN_FOUND) {\n        lexer->result_symbol = ws_result;\n        return true;\n    }",
			"    bool is_after_newline_comment = state->is_after_newline_comment;\n    state->is_after_newline_comment = false;\n" +
			"    bool is_after_line_comment = state->is_after_line_comment;\n    state->is_after_line_comment = false;\n" +
			"    if (valid_symbols[ACCESSOR_BODY_START] && !is_recovering(valid_symbols)) {\n" +
			"        while (iswspace(lexer->lookahead)) {\n" +
			"            is_after_newline_comment |= lexer->lookahead == '\\n' || lexer->lookahead == '\\r';\n" +
			"            lexer->advance(lexer, true);\n            lexer->mark_end(lexer);\n        }\n" +
			"        bool is_before_comment = is_after_newline_comment && lexer->lookahead == '/';\n" +
			"        if ((!is_before_comment || eat_gap(lexer)) && lexer->lookahead == '{') {\n" +
			"            lexer->result_symbol = ACCESSOR_BODY_START;\n            return true;\n        }\n" +
			"        if (is_before_comment) {\n            lexer->result_symbol = IMPLICIT_SEMI;\n" +
			"            return valid_symbols[IMPLICIT_SEMI];\n        }\n    }\n" +
			"    enum ParseDirective ws_directive = eat_whitespace(lexer, valid_symbols, is_after_newline_comment, &ws_result, &saw_line_break);\n" +
			"    if (ws_directive == STOP_PARSING_TOKEN_FOUND) {\n        lexer->result_symbol = ws_result;\n" +
			"        state->is_line_operator = ws_result == LINE_OPERATOR_START;\n" +
			"        if (ws_result == BLOCK_COMMENT) save_comment_end(state, lexer);\n" +
			"        state->ends_statement = ws_result == BODY_STATEMENT_END || ((ws_result == BRACE_LINE_END || ws_result == CLOSURE_LINE_END) && valid_symbols[IMPLICIT_SEMI]);\n" +
			"        is_after_line_comment |= saw_line_break;\n" +
			"        state->is_after_newline_comment = ws_result == TYPE_EXPRESSION_END ||\n" +
			"            (ws_result == BLOCK_COMMENT && ends_statement_after_comment(lexer, valid_symbols, is_after_line_comment));\n" +
			"        state->is_after_line_comment = ws_result == BLOCK_COMMENT && is_after_line_comment && state->is_after_newline_comment;\n" +
			"        return true;\n    }"
		],
		[
			"    if (\n        saw_line_break &&\n        valid_symbols[DOT_OPERATOR] &&\n        !valid_symbols[RAW_STR_PART] &&\n        !valid_symbols[IMPLICIT_SEMI] &&\n" +
			"        (lexer->lookahead == '(' || lexer->lookahead == '[')\n    ) {\n        lexer->result_symbol = IMPLICIT_SEMI;\n        return true;\n    }\n\n",
			""
		],
		["    enum TokenType comment_result;\n", "    enum TokenType comment_result;\n    bool saw_newline = false;\n"],
		[
			"eat_comment(lexer, valid_symbols, /* mark_end */ true, &comment_result);\n",
			"eat_comment(lexer, valid_symbols, /* mark_end */ true, saw_slash, &saw_newline, &comment_result);\n"
		],
		[
			"        lexer->result_symbol = comment_result;\n        return true;\n",
			"        lexer->result_symbol = comment_result;\n        save_comment_end(state, lexer);\n" +
			"        state->is_after_newline_comment = (saw_newline || is_after_line_comment) &&\n" +
			"            ends_statement_after_comment(lexer, valid_symbols, is_after_line_comment);\n" +
			"        state->is_after_line_comment = is_after_line_comment && state->is_after_newline_comment;\n" + "        return true;\n"
		],
		[
			"bool tree_sitter_swift_external_scanner_scan(\n",
			"static const char* DIAGNOSTIC_WORDS[] = { " + DiagnosticWords.map(Word => JSON.stringify(Word)).join(", ") + " };\n\n" +
			"/// Consumes a string literal from its opening quote to its closing delimiter.\n" +
			"static bool eat_string(TSLexer *lexer, uint32_t hash_count) {\n" + "    bool is_multiline = false;\n" +
			"    uint32_t quote_count = 0;\n" + "    advance(lexer);\n" + "    if (lexer->lookahead == '\"') {\n" +
			"        advance(lexer);\n" + "        quote_count = 1;\n" + "        if (lexer->lookahead == '\"') {\n" +
			"            advance(lexer);\n" + "            while (lexer->lookahead == ' ' || lexer->lookahead == '\\t') {\n" +
			"                quote_count = 0;\n" + "                advance(lexer);\n" + "            }\n" +
			"            is_multiline = lexer->lookahead == '\\n' || lexer->lookahead == '\\r';\n" + "        }\n" + "    }\n" +
			"    while (!lexer->eof(lexer)) {\n" + "        if (quote_count >= (is_multiline ? 3 : 1)) {\n" +
			"            uint32_t closing_count = 0;\n" + "            while (closing_count < hash_count && lexer->lookahead == '#') {\n" +
			"                advance(lexer);\n" + "                closing_count++;\n" + "            }\n" +
			"            if (closing_count == hash_count) {\n" + "                return true;\n" + "            }\n" +
			"            if (closing_count > 0) {\n" + "                quote_count = 0;\n" + "            }\n" + "        }\n" +
			"        int32_t current = lexer->lookahead;\n" + "        if (!is_multiline && (current == '\\n' || current == '\\r')) {\n" +
			"            return false;\n" + "        }\n" + "        advance(lexer);\n" +
			"        quote_count = current == '\"' ? quote_count + 1 : 0;\n" + "        if (current == '\\\\') {\n" +
			"            uint32_t escape_count = 0;\n" + "            while (escape_count < hash_count && lexer->lookahead == '#') {\n" +
			"                advance(lexer);\n" + "                escape_count++;\n" + "            }\n" +
			"            if (escape_count == hash_count && lexer->lookahead != '\\n' && lexer->lookahead != '\\r') {\n" +
			"                advance(lexer);\n" + "            }\n" + "        }\n" + "    }\n" + "    return false;\n" + "}\n" + "\n" +
			"/// Consumes the word of a diagnostic directive and its argument. A closing parenthesis in a string or a comment does\n" +
			"/// not end the argument.\n" + "static bool eat_diagnostic(TSLexer *lexer) {\n" +
			"    char word[MAX_MODIFIER_LENGTH + 1] = \"\";\n" +
			"    if (!append_word(lexer, word) || !contains_word(DIAGNOSTIC_WORDS, WORD_COUNT(DIAGNOSTIC_WORDS), word)) {\n" +
			"        return false;\n" + "    }\n" + "    while (iswspace(lexer->lookahead)) {\n" + "        advance(lexer);\n" + "    }\n" +
			"    if (lexer->lookahead != '(') {\n" + "        return false;\n" + "    }\n" + "    advance(lexer);\n" +
			"    while (!lexer->eof(lexer) && lexer->lookahead != ')') {\n" + "        uint32_t hash_count = 0;\n" +
			"        while (lexer->lookahead == '#') {\n" + "            advance(lexer);\n" + "            hash_count++;\n" +
			"        }\n" + "        if (lexer->lookahead == '\"') {\n" + "            if (!eat_string(lexer, hash_count)) {\n" +
			"                return false;\n" + "            }\n" + "        } else if (lexer->lookahead == '/') {\n" +
			"            bool saw_newline = false;\n" + "            enum TokenType comment_result;\n" +
			"            enum ParseDirective comment = eat_comment(lexer, NULL, false, false, &saw_newline, &comment_result);\n" +
			"            bool is_line_comment = comment == CONTINUE_PARSING_SLASH_CONSUMED && lexer->lookahead == '/';\n" +
			"            while (is_line_comment && !lexer->eof(lexer) && lexer->lookahead != '\\n' && lexer->lookahead != '\\r') {\n" +
			"                advance(lexer);\n" + "            }\n" + "        } else if (lexer->lookahead != ')') {\n" +
			"            advance(lexer);\n" + "        }\n" + "    }\n" + "    if (lexer->eof(lexer)) {\n" + "        return false;\n" +
			"    }\n" + "    advance(lexer);\n" + "    lexer->mark_end(lexer);\n" + "    return true;\n" + "}\n" + "\n" +
			"bool tree_sitter_swift_external_scanner_scan(\n"
		],
		[
			"// Reads the rest of a regex literal such as `##/a/##`, from the `/` after its opening hashes. It ends at the first `/`\n" +
			"// that `hash_count` hashes follow, and may contain line breaks only if one follows the opening `/`.\n" +
			"static bool eat_multi_hash_regex(TSLexer *lexer, uint32_t hash_count, bool limit_search) {\n" + "    advance(lexer);\n" +
			"    bool is_multiline = lexer->lookahead == '\\n' || lexer->lookahead == '\\r';\n" + "    uint32_t distance = 0;\n" +
			"    while (lexer->lookahead != '\\0') {\n" + "        if (limit_search && ++distance > MAX_RAW_STR_RECOVERY_DISTANCE) {\n" +
			"            return false;\n" + "        }\n" +
			"        if (!is_multiline && (lexer->lookahead == '\\n' || lexer->lookahead == '\\r')) {\n" + "            return false;\n" +
			"        }\n" + "\n" + "        int32_t current = lexer->lookahead;\n" + "        advance(lexer);\n" +
			"        if (current == '\\\\') {\n" + "            // An escaped character cannot close the literal.\n" +
			"            if (lexer->lookahead != '\\n' && lexer->lookahead != '\\r') {\n" + "                advance(lexer);\n" +
			"            }\n" + "        } else if (current == '/') {\n" + "            uint32_t closing_count = 0;\n" +
			"            while (lexer->lookahead == '#' && closing_count < hash_count) {\n" + "                closing_count += 1;\n" +
			"                advance(lexer);\n" + "            }\n" + "            if (closing_count == hash_count) {\n" +
			"                lexer->mark_end(lexer);\n" + "                return true;\n" + "            }\n" + "        }\n" + "    }\n" +
			"\n" + "    return false;\n" + "}\n" + "\n",
			"static bool eat_slash_regex(TSLexer *lexer, const bool *valid_symbols, enum TokenType *symbol_result) {\n" +
			"    if (iswspace(lexer->lookahead)) {\n        return false;\n    }\n" +
			"    bool is_in_operator = valid_symbols[CUSTOM_OPERATOR];\n    bool saw_operator = false;\n" +
			"    // A slash before an extended regex is a prefix operator.\n" +
			"    if (lexer->lookahead == '#') {\n        is_in_operator = false;\n" +
			"        do {\n            advance(lexer);\n        } while (lexer->lookahead == '#');\n" +
			"        if (lexer->lookahead == '/') {\n            return false;\n        }\n    }\n" +
			"    uint32_t class_depth = 0;\n    uint32_t group_depth = 0;\n    int32_t last_char = '\\0';\n" +
			"    while (!lexer->eof(lexer) && lexer->lookahead != '\\n' && lexer->lookahead != '\\r') {\n" +
			"        int32_t current = lexer->lookahead;\n        if (current == '/') {\n" +
			"            if (last_char == ' ' || last_char == '\\t') {\n                break;\n            }\n" +
			"            advance(lexer);\n            if (lexer->lookahead == '/' || lexer->lookahead == '*') {\n                break;\n            }\n" +
			"            lexer->mark_end(lexer);\n            *symbol_result = REGEX_LITERAL;\n" +
			"            return true;\n        }\n        if (current == '[') {\n            class_depth++;\n" +
			"        } else if (current == ']' && class_depth > 0) {\n            class_depth--;\n" +
			"        } else if (current == '(' && class_depth == 0) {\n            group_depth++;\n" +
			"        } else if (current == ')' && class_depth == 0 && group_depth-- == 0) {\n            break;\n        }\n" +
			"        is_in_operator = is_in_operator && is_legal_custom_operator(saw_operator ? 2 : 1, '/', current);\n" +
			"        advance(lexer);\n        if (is_in_operator) {\n            lexer->mark_end(lexer);\n            saw_operator = true;\n" +
			"        }\n        last_char = current;\n" +
			"        if (current == '\\\\' && lexer->lookahead != '\\n' && lexer->lookahead != '\\r') {\n" +
			"            advance(lexer);\n            last_char = '\\0';\n        }\n    }\n" +
			"    *symbol_result = CUSTOM_OPERATOR;\n    return saw_operator;\n}\n\n" +
			"static bool eat_extended_regex(TSLexer *lexer, uint32_t hash_count, bool limit_search) {\n    advance(lexer);\n" +
			"    while (lexer->lookahead == ' ' || lexer->lookahead == '\\t') {\n        advance(lexer);\n    }\n" +
			"    bool is_multiline = lexer->lookahead == '\\n' || lexer->lookahead == '\\r';\n    bool is_line_blank = false;\n" +
			"    uint32_t distance = 0;\n    while (!lexer->eof(lexer)) {\n" +
			"        if (limit_search && ++distance > MAX_RAW_STR_RECOVERY_DISTANCE) {\n            return false;\n        }\n" +
			"        int32_t current = lexer->lookahead;\n" + "        bool is_newline = current == '\\n' || current == '\\r';\n" +
			"        if (is_newline && !is_multiline) {\n            return false;\n        }\n        advance(lexer);\n" +
			"        if (current == '/') {\n            uint32_t closing_count = 0;\n" +
			"            while (closing_count < hash_count && lexer->lookahead == '#') {\n                advance(lexer);\n" +
			"                closing_count++;\n            }\n            if (closing_count == hash_count) {\n" +
			"                lexer->mark_end(lexer);\n                return !is_multiline || is_line_blank;\n            }\n        }\n" +
			"        is_line_blank = is_newline || (is_line_blank && (current == ' ' || current == '\\t'));\n" +
			"        if (current == '\\\\' && lexer->lookahead != '\\n' && lexer->lookahead != '\\r') {\n" +
			"            advance(lexer);\n        }\n    }\n    return false;\n}\n\n"
		],
		[
			"        } else if (hash_count == 1) {\n            lexer->mark_end(lexer);\n" +
			"            *symbol_result = find_possible_compiler_directive(lexer);\n            return true;\n" +
			"        } else if (lexer->lookahead == '/' && valid_symbols[MULTI_HASH_REGEX_LITERAL]) {\n" +
			"            *symbol_result = MULTI_HASH_REGEX_LITERAL;\n" +
			"            return eat_multi_hash_regex(lexer, hash_count, is_recovering);\n",
			"        } else if (lexer->lookahead == '/' && valid_symbols[REGEX_LITERAL]) {\n" +
			"            *symbol_result = REGEX_LITERAL;\n            return eat_extended_regex(lexer, hash_count, is_recovering);\n" +
			"        } else if (hash_count == 1) {\n            lexer->mark_end(lexer);\n" +
			"            *symbol_result = find_possible_compiler_directive(lexer);\n            return true;\n"
		],
		[
			"    // Now consume any operators that might cause our whitespace to be suppressed.\n",
			"    if (comment == CONTINUE_PARSING_SLASH_CONSUMED && lexer->lookahead != '/' && valid_symbols[REGEX_LITERAL]) {\n" +
			"        enum TokenType regex_result;\n        if (!eat_slash_regex(lexer, valid_symbols, &regex_result)) {\n" +
			"            return false;\n        }\n        lexer->result_symbol = regex_result;\n        return true;\n    }\n" +
			"    // Now consume any operators that might cause our whitespace to be suppressed.\n"
		],
		[
			"    if (has_ws_result) {\n        switch (eat_line_start(lexer, valid_symbols, '\\0', &operator_result)) {\n",
			"    if (has_ws_result) {\n        operator_result = ws_result;\n" +
			"        switch (eat_line_start(lexer, valid_symbols, true, '\\0', &operator_result)) {\n"
		],
		[
			"            lexer->result_symbol = ws_result;\n            return true;\n        case LINE_CONTINUES_WITH_TOKEN:\n",
			"            lexer->result_symbol = operator_result == ASYNC_KEYWORD ? ASYNC_LINE_START : ws_result;\n" +
			"            return true;\n        case LINE_CONTINUES_WITH_TOKEN:\n            state->is_line_operator = operator_result == LINE_OPERATOR_START;\n"
		],
		[
			"#define MAX_DECLARATION_WORD_LENGTH 15\n" + "\n" + "static bool is_identifier_char(int32_t character) {\n" +
			"    return iswalnum(character) || character == '_';\n" + "}\n" + "\n" +
			"/// Consumes the next word and reports whether it shows that a declaration continues onto this line.\n" +
			"static bool eat_declaration_word(TSLexer *lexer) {\n" + "    char word[MAX_DECLARATION_WORD_LENGTH + 1];\n" +
			"    uint32_t length = 0;\n" + "    while (is_identifier_char(lexer->lookahead)) {\n" +
			"        if (length == MAX_DECLARATION_WORD_LENGTH || lexer->lookahead > 127) {\n" + "            return false;\n" +
			"        }\n" + "\n" + "        word[length++] = (char) lexer->lookahead;\n" + "        lexer->advance(lexer, false);\n" +
			"    }\n" + "    word[length] = '\\0';\n" + "\n" +
			"    for (size_t i = 0; i < sizeof(DECLARATION_KEYWORDS) / sizeof(char*); i++) {\n" +
			"        if (strcmp(word, DECLARATION_KEYWORDS[i]) == 0) {\n" + "            return true;\n" + "        }\n" + "    }\n" +
			"\n" + "    for (size_t i = 0; i < sizeof(CONTEXTUAL_DECLARATION_WORDS) / sizeof(char*); i++) {\n" +
			"        if (strcmp(word, CONTEXTUAL_DECLARATION_WORDS[i]) == 0) {\n" + "            while (iswspace(lexer->lookahead)) {\n" +
			"                lexer->advance(lexer, false);\n" + "            }\n" + "\n" +
			"            return iswalpha(lexer->lookahead) || lexer->lookahead == '@';\n" + "        }\n" + "    }\n" + "\n" +
			"    return false;\n" + "}\n" + "\n",
			"/// Words that take an argument as a modifier, together with that argument.\n" +
			"static const char* MODIFIERS_WITH_ARGUMENT[] = {\n" + "    " +
			Object.entries(ModifierArguments).flatMap(([Name, Args]) => Args.map(Arg => JSON.stringify(Name + "(" + Arg + ")"))).join(
				", "
			) + "\n" + "};\n" + "\n" + "#define WORD_COUNT(words) (sizeof(words) / sizeof(char*))\n" + "#define MAX_MODIFIER_LENGTH 23\n" +
			"\n" + "static bool contains_word(const char* const* words, size_t count, const char* word) {\n" +
			"    for (size_t i = 0; i < count; i++) {\n" + "        if (strcmp(word, words[i]) == 0) {\n" + "            return true;\n" +
			"        }\n" + "    }\n" + "    return false;\n" + "}\n" + "\n" +
			"/// Appends the next word to the text, and reports whether it can still be a modifier or a keyword.\n" +
			"static bool append_word(TSLexer *lexer, char *text) {\n" + "    size_t length = strlen(text);\n" +
			"    while (is_identifier_char(lexer->lookahead)) {\n" +
			"        if (length == MAX_MODIFIER_LENGTH || lexer->lookahead > 127) {\n" + "            return false;\n" + "        }\n" +
			"        text[length++] = (char) lexer->lookahead;\n" + "        text[length] = '\\0';\n" + "        advance(lexer);\n" +
			"    }\n" + "    return length > 0;\n" + "}\n" + "\n" +
			"/// Words that start or continue a statement or an expression, so none of them can be the name of a declaration.\n" +
			"static const char* RESERVED_WORDS[] = {\n" +
			"    \"Any\", \"Self\", \"as\", \"break\", \"catch\", \"continue\", \"default\", \"defer\", \"do\", \"else\", \"fallthrough\", \"false\", \"for\",\n" +
			"    \"guard\", \"if\", \"in\", \"is\", \"nil\", \"repeat\", \"rethrows\", \"return\", \"self\", \"super\", \"switch\", \"throw\", \"throws\",\n" +
			"    \"true\", \"try\", \"where\", \"while\"\n" + "};\n" + "\n" + "/// Reports whether the name of a declaration follows.\n" +
			"static bool starts_declared_name(TSLexer *lexer) {\n" + "    int32_t first_char = lexer->lookahead;\n" +
			"    if (first_char == '`') {\n" + "        return true;\n" + "    }\n" +
			"    if (!is_identifier_char(first_char) || first_char == '$' || iswdigit(first_char)) {\n" + "        return false;\n" +
			"    }\n" + "    char name[MAX_MODIFIER_LENGTH + 1] = \"\";\n" +
			"    return !append_word(lexer, name) || (!contains_word(DECLARATION_KEYWORDS, WORD_COUNT(DECLARATION_KEYWORDS), name) &&\n" +
			"                                         !contains_word(RESERVED_WORDS, WORD_COUNT(RESERVED_WORDS), name));\n" + "}\n" + "\n" +
			"/// Skips whitespace and comments, and reports whether no operator that starts with a slash was cut.\n" +
			"static bool eat_gap(TSLexer *lexer) {\n" + "    bool saw_newline = false;\n" + "    enum TokenType comment_result;\n" +
			"    while (true) {\n" + "        while (iswspace(lexer->lookahead)) {\n" + "            advance(lexer);\n" + "        }\n" +
			"        enum ParseDirective comment = eat_comment(lexer, NULL, false, false, &saw_newline, &comment_result);\n" +
			"        if (comment == CONTINUE_PARSING_SLASH_CONSUMED) {\n" + "            if (lexer->lookahead != '/') {\n" +
			"                return false;\n" + "            }\n" +
			"            while (lexer->lookahead != '\\n' && lexer->lookahead != '\\0') {\n" + "                advance(lexer);\n" +
			"            }\n" + "        } else if (comment != STOP_PARSING_TOKEN_FOUND) {\n" + "            return true;\n" +
			"        }\n" + "    }\n" + "}\n" + "\n" +
			"/// Consumes modifiers up to the keyword that shows that a declaration continues onto this line.\n" +
			"static bool eat_declaration_word(TSLexer *lexer) {\n" + "    // A declaration has each modifier at most once.\n" +
			"    for (size_t i = 0; i < WORD_COUNT(CONTEXTUAL_DECLARATION_WORDS); i++) {\n" +
			"        char word[MAX_MODIFIER_LENGTH + 1] = \"\";\n" + "        if (!append_word(lexer, word)) {\n" +
			"            return false;\n" + "        }\n" +
			"        // Casts, type checks and operator declarations only continue what ends the previous line.\n" +
			"        static const char* const continuations[] = { " + Continuations.map(Word => JSON.stringify(Word)).join(", ") + " };\n" +
			"        if (contains_word(continuations, WORD_COUNT(continuations), word)) {\n" + "            return i == 0;\n" +
			"        }\n" + "        if (contains_word(DECLARATION_KEYWORDS, WORD_COUNT(DECLARATION_KEYWORDS), word)) {\n" +
			"            return true;\n" + "        }\n" +
			"        if (!contains_word(CONTEXTUAL_DECLARATION_WORDS, WORD_COUNT(CONTEXTUAL_DECLARATION_WORDS), word) || !eat_gap(lexer)) {\n" +
			"            return false;\n" + "        }\n" +
			"        if (strcmp(word, \"actor\") == 0 || strcmp(word, \"macro\") == 0) {\n" +
			"            return starts_declared_name(lexer);\n" + "        }\n" + "        if (lexer->lookahead == '(') {\n" +
			"            advance(lexer);\n" + "            strcat(word, \"(\");\n" +
			"            if (!eat_gap(lexer) || !append_word(lexer, word) || !eat_gap(lexer) || lexer->lookahead != ')') {\n" +
			"                return false;\n" + "            }\n" + "            advance(lexer);\n" +
			"            if (strlen(word) == MAX_MODIFIER_LENGTH) {\n" + "                return false;\n" + "            }\n" +
			"            strcat(word, \")\");\n" +
			"            if (!contains_word(MODIFIERS_WITH_ARGUMENT, WORD_COUNT(MODIFIERS_WITH_ARGUMENT), word) || !eat_gap(lexer)) {\n" +
			"                return false;\n" + "            }\n" + "        }\n" + "    }\n" + "    return false;\n" + "}\n" + "\n"
		],
		[" \"indirect\", \"infix\",\n", " \"indirect\", \"infix\", \"isolated\",\n"]
	];
	let Extended = FileSystem.readFileSync(ScannerSrc, "UTF-8");
	for(const [Original, Replacement] of Edits) {
		// 上流の処理が変われば，未確認のスキャナーを生成せず失敗させる
		if(Extended.split(Original).length != 2) throw new Error("Swift scanner shape mismatch at " + Original.split("\n")[0].trim());
		Extended = Extended.replace(Original, () => Replacement);
	}
	// 宣言に続く語の判定は，改行の読取と文末の区切の判定で同じ語彙を使う
	Extended += "\n/// Returns the contextual declaration word at the given index, or NULL at the end.\n" +
	"const char *tree_sitter_swift_declaration_word(size_t index) {\n" +
	"    return index < WORD_COUNT(CONTEXTUAL_DECLARATION_WORDS) ? CONTEXTUAL_DECLARATION_WORDS[index] : NULL;\n}\n";
	FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Extended);
}
