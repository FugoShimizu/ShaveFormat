import {
	ExtendAlternateTypeQualifiers,
	ExtendBracketPairs,
	ExtendCallingConventions,
	ExtendCaseRanges,
	ExtendCastOperands,
	ExtendComplexTypeSpecifiers,
	ExtendComputedGoto,
	ExtendControlLabels,
	ExtendDetachedElse,
	ExtendDirectiveStringArguments,
	ExtendDirectiveTails,
	ExtendEnumeratorBranches,
	ExtendGnuAttributes,
	ExtendInitializedAsmLabels,
	ExtendInitializerBranches,
	ExtendLabelValues,
	ExtendMemberMacros,
	ExtendNamedVariadicParameters,
	ExtendPreprocFunctionBodies,
	ExtendReferences,
	ExtendSizeofTypes,
	ExtendTrailingAttributes,
	ExtendTypeArguments,
	ExtendUnnamedBitfields,
	NamedStringScanner
} from "./CFamilyGrammar.mjs";

import {AssertGrammarShape} from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパスと元の明示的実体化の規則
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "UTF-8"));

// 名前空間の宣言を始める予約語を，其の語を受理しない位置でも型の名前として読まない
AssertGrammarShape(Grammar.reserved, {}, "grammar.reserved");
Grammar.reserved = JSON.parse(FileSystem.readFileSync(new URL("reserved-cpp.json", import.meta.url), "UTF-8")).reserved;

// 属性の名前と名前空間ではキーワードも識別子として読む
const [Using, AttributePrefix, AttributeName] = Grammar.rules.attribute.members;

for(const Field of [Using.members[0].members[1], AttributePrefix.members[0].members[0], AttributeName]) {
	AssertGrammarShape(Field, {type: "FIELD", content: {type: "SYMBOL", name: "identifier"}}, "attribute");
	Field.content = {type: "RESERVED", context_name: "attribute", content: Field.content};
}

ExtendAlternateTypeQualifiers(Grammar);
ExtendCaseRanges(Grammar);
ExtendCastOperands(Grammar);
ExtendComputedGoto(Grammar);
ExtendControlLabels(Grammar, true);
ExtendDirectiveStringArguments(Grammar);
ExtendDirectiveTails(Grammar);
ExtendEnumeratorBranches(Grammar);
ExtendInitializedAsmLabels(Grammar);
ExtendTrailingAttributes(Grammar);
ExtendLabelValues(Grammar);
ExtendNamedVariadicParameters(Grammar);

// インポート宣言は翻訳単位とエクスポート宣言で読み，ブロックの式文では `import` を識別子として読む
const BlockItems = Grammar.rules._block_item.members;
const ImportIndex = BlockItems.findIndex(Item => Item.name === "import_declaration");

if(ImportIndex < 0) throw new Error("Grammar shape mismatch at _block_item: no import declaration");

Grammar.rules.export_declaration.content.members[1].members.push(...BlockItems.splice(ImportIndex, 1));

// 変換関数の宣言・定義はクラス又は名前空間に属し，ブロック内の変換関数の名前は式を始める
Grammar.rules._block_item.members = BlockItems.filter(
	Item => Item.content?.name !== "operator_cast_declaration" && Item.content?.name !== "operator_cast_definition"
);

// `friend` の後でもコンストラクター・デストラクターの宣言を読む
Grammar.rules.friend_declaration.members[2].members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "constructor_or_destructor_declaration"}, named: true, value: "declaration"}
);

// 語で綴る演算子を名前とも読める時は，名前の呼出の動的な優先順位を超えて演算子の読みを選ぶ (`(a) and (b)`)
const IsWordOperator = Operator => /^[a-z_]+$/.test(Operator?.value ?? "");

AssertGrammarShape(Grammar.rules.binary_expression, {type: "CHOICE"}, "binary_expression");

Grammar.rules.binary_expression.members = Grammar.rules.binary_expression.members.map(
	Rule => IsWordOperator(Rule.content?.members[1].content) ? {type: "PREC_DYNAMIC", value: 2, content: Rule} : Rule
);

// 前処理の式と単項の演算子にも，語で綴る代替トークンを，同じ規則の記号と共に許す（`#if A and not B`, `bitand alpha`）
const Alternatives = new Map(
	[["!", "not"], ["!=", "not_eq"], ["&", "bitand"], ["&&", "and"], ["^", "xor"], ["|", "bitor"], ["||", "or"], ["~", "compl"]]
);

for(
	const [Rule, Name, Count] of [
		[Grammar.rules.pointer_expression.members[0], "pointer_expression", 1],
		[Grammar.rules.preproc_binary_expression, "preproc_binary_expression", 6],
		[Grammar.rules.preproc_unary_expression, "preproc_unary_expression", 2]
	]
) {
	let Found = 0;
	for(const {content: {members: [Lead, Operator]}} of Rule.members ?? [Rule]) {
		const Field = Lead.name === "operator" ? Lead : Operator;
		AssertGrammarShape(Field, {type: "FIELD", name: "operator"}, Name);
		const Spellings = Field.content.members ?? [Field.content];
		const Words = Spellings.map(Spelling => Spelling.type === "STRING" && Alternatives.get(Spelling.value)).filter(Boolean);
		if(Words.length) {
			Field.content = {type: "CHOICE", members: [...Spellings, ...Words.map(Word => ({type: "STRING", value: Word}))]};
		}
		Found += Words.length;
	}
	if(Found !== Count) throw new Error(`Grammar shape mismatch at ${Name}: ${Found} operators`);
}

// 名前の無い既定引数にも，通常の仮引数と同じ抽象宣言子を許す
AssertGrammarShape(
	Grammar.rules.optional_parameter_declaration.members[1].content.members[0],
	{type: "CHOICE", members: [{type: "SYMBOL", name: "_declarator"}, {type: "SYMBOL", name: "abstract_reference_declarator"}]},
	"optional_parameter_declaration.declarator"
);

Grammar.rules.optional_parameter_declaration.members[1].content.members[0].members[1] =
{type: "SYMBOL", name: "_abstract_declarator"};

// 既定値の波括弧の初期化子も，式と同じ既定値のフィールドへ読む
AssertGrammarShape(
	Grammar.rules.optional_parameter_declaration.members[3],
	{type: "FIELD", name: "default_value", content: {type: "SYMBOL", name: "expression"}},
	"optional_parameter_declaration.default_value"
);

Grammar.rules.optional_parameter_declaration.members[3].content =
{type: "CHOICE", members: [{type: "SYMBOL", name: "expression"}, {type: "SYMBOL", name: "initializer_list"}]};

// `typedef` の宣言子にも，クラス名１つで修飾したメンバーへのポインターを許す
// 修飾の連なりを許すと，展開前のマクロに続く修飾した型名 (`typedef ALPHA a::B<c>::D e;`) が宣言子の途中と読まれ，元の文法より広い範囲がエラーに為る
AssertGrammarShape(Grammar.rules._type_declarator, {type: "CHOICE"}, "_type_declarator");

AssertGrammarShape(
	Grammar.rules._scope_resolution,
	{
		type: "PREC",
		value: 1,
		content: {
			type: "SEQ",
			members: [
				{type: "FIELD", name: "scope", content: {type: "CHOICE", members: [{type: "CHOICE"}, {type: "BLANK"}]}},
				{type: "STRING", value: "::"}
			]
		}
	},
	"_scope_resolution"
);

const [ScopeName, ScopeMark] = Grammar.rules._scope_resolution.content.members;

Grammar.rules._member_type_declarator = {
	type: "SEQ",
	members: [
		{...ScopeName, content: ScopeName.content.members[0]},
		ScopeMark,
		{type: "FIELD", name: "name", content: {type: "SYMBOL", name: "pointer_type_declarator"}}
	]
};

Grammar.rules._type_declarator.members.push(
	{type: "ALIAS", named: true, value: "qualified_identifier", content: {type: "SYMBOL", name: "_member_type_declarator"}}
);

// メンバーの宣言子にも，クラス名で修飾したメンバーへのポインターを許す (`class A { int B::C::*alpha; };`)
Grammar.rules._member_field_declarator = {
	type: "SEQ",
	members: [
		{type: "SYMBOL", name: "_scope_resolution"},
		{
			type: "FIELD",
			name: "name",
			content: {
				type: "CHOICE",
				members: [
					{type: "ALIAS", named: true, value: "pointer_declarator", content: {type: "SYMBOL", name: "pointer_field_declarator"}},
					{type: "ALIAS", named: true, value: "qualified_identifier", content: {type: "SYMBOL", name: "_member_field_declarator"}}
				]
			}
		}
	]
};

Grammar.rules._field_declarator.members.push(
	{type: "ALIAS", named: true, value: "qualified_identifier", content: {type: "SYMBOL", name: "_member_field_declarator"}}
);

// 名前の無い宣言子にも，クラス名で修飾したメンバーへのポインターを許す (`int (A::*)(int)`)
Grammar.rules._member_abstract_declarator = {
	type: "SEQ",
	members: [
		{type: "SYMBOL", name: "_scope_resolution"},
		{
			type: "FIELD",
			name: "name",
			content: {
				type: "CHOICE",
				members: [
					{type: "SYMBOL", name: "abstract_pointer_declarator"},
					{type: "ALIAS", named: true, value: "qualified_identifier", content: {type: "SYMBOL", name: "_member_abstract_declarator"}}
				]
			}
		}
	]
};

// 型の直後では，クラス名で始まりメンバーへのポインターで終わる宣言子の始まりを，外部スキャナーが返す幅の無いトークンで確かめる
// 確かめずに名前を許すと，読めない式の `(alpha BETA gamma)` の回復が，先頭の名前を型と読む
const PointerStart = {type: "SYMBOL", name: "_member_pointer_start"};

const MemberDeclarator =
Rule => ({type: "ALIAS", named: true, value: "qualified_identifier", content: {type: "SYMBOL", name: Rule}});

Grammar.externals.push(PointerStart);

Grammar.rules._checked_member_abstract_declarator =
{type: "SEQ", members: [PointerStart, ...Grammar.rules._member_abstract_declarator.members]};

// 参照へのメンバポインターは宣言出来ない為，先読みは型に直接続く宣言子だけに加える ([dcl.mptr])
ExtendReferences(
	Grammar,
	["operator_cast", "optional_parameter_declaration", "parameter_declaration", "type_descriptor"],
	"_abstract_declarator",
	MemberDeclarator("_checked_member_abstract_declarator")
);

const Enclosed = Grammar.rules.abstract_parenthesized_declarator.content.members;

AssertGrammarShape(Enclosed[2], {type: "SYMBOL", name: "_abstract_declarator"}, "abstract_parenthesized_declarator");
Enclosed[2] = {type: "CHOICE", members: [Enclosed[2], MemberDeclarator("_member_abstract_declarator")]};

// 型定義の関数宣言子にも仮引数の後の型修飾子を許す
Grammar.rules.function_type_declarator.content.members.push(
	{type: "REPEAT", content: {type: "SYMBOL", name: "type_qualifier"}}
);

// 型引数の閉じの記号とトークンの優先度を揃え，長い `>=` を先に読む
// 比較と畳込式の両方に読める位置でトークンが分かれない様に，全ての規則の `>=` を同じトークンにする
const PendingTokens = [Grammar.rules];
let ComparisonCount = 0;

while(PendingTokens.length) {
	const Node = PendingTokens.pop();
	if(Node === null || typeof Node !== "object") continue;
	if(Node.type === "STRING" && Node.value === ">=") {
		delete Node.value;
		Object.assign(Node, {type: "TOKEN", content: {type: "PREC", value: 1, content: {type: "STRING", value: ">="}}});
		++ComparisonCount;
	} else PendingTokens.push(...Object.values(Node));
}

if(!ComparisonCount) throw new Error("Grammar shape mismatch at `>=`: no comparison token");

// 並行に保つ読みの上限で型引数の読みが捨てられない様に，型引数の並びの読みの数を減らす
// 型とも式とも読める型引数は，並びが閉じる迄２つの読みを保たず，其の要素の終わりで型を採る ([temp.arg])
AssertGrammarShape(
	Grammar.rules.template_argument_list,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "<"},
			{
				type: "CHOICE",
				members: [
					{
						type: "SEQ",
						members: [
							{type: "CHOICE", members: [{type: "PREC_DYNAMIC"}, {type: "PREC_DYNAMIC"}, {type: "PREC_DYNAMIC"}]},
							{type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, {type: "CHOICE"}]}}
						]
					},
					{type: "BLANK"}
				]
			},
			{type: "ALIAS", value: ">"}
		]
	},
	"template_argument_list"
);

const [, {members: [{members: TemplateArgs}]}] = Grammar.rules.template_argument_list.members;

Grammar.rules._template_argument = TemplateArgs[0];
TemplateArgs[0] = TemplateArgs[1].content.members[1] = {type: "SYMBOL", name: "_template_argument"};

// １つの記号だけの規則はジェネレーターが優先度と共に除く為，型の並びの展開と式の並びの展開の優先度の差を，型の並びの展開の規則へ移す
// 優先度が同じ時は先に定義した規則の読みが選ばれる為，元の文法と同じく式の読み (`F<g(T())...>`) を採る様に，展開の規則を型引数の要素の規則の後へ置く
const [, PackArg, ExprArg] = Grammar.rules._template_argument.members;
const PackExpansion = Grammar.rules.type_parameter_pack_expansion;

Grammar.rules._template_argument.members[1] = PackArg.content;
delete Grammar.rules.type_parameter_pack_expansion;
Grammar.rules.type_parameter_pack_expansion = {...PackArg, value: PackArg.value - ExprArg.value, content: PackExpansion};

// パックの展開は並びの要素だけに書ける為 ([temp.variadic])，演算子の被演算子に為る式から外し，並びの要素の規則で受ける
// 式の儘では，型引数の並びの中の `d<T...` を演算の途中とも読み，上限を超えた型引数の読みを捨てさせる
const Pack = {type: "SYMBOL", name: "parameter_pack_expansion"};
const PlainExpressions = Grammar.rules._expression_not_binary.members;
const PackIdx = PlainExpressions.findIndex(Part => Part.name === Pack.name);

AssertGrammarShape(PlainExpressions[PackIdx], Pack, "_expression_not_binary");
PlainExpressions.splice(PackIdx, 1);
Grammar.rules._template_argument.members.push(Pack);

const PendingLists =
["argument_list", "initializer_list", "subscript_argument_list", "alignas_qualifier"].map(Rule => Grammar.rules[Rule]);

let PackHostCount = 0;

while(PendingLists.length) {
	const Node = PendingLists.pop();
	if(Node === null || typeof Node !== "object") continue;
	if(Node.type === "SYMBOL" && Node.name === "expression") {
		delete Node.name;
		Object.assign(Node, {type: "CHOICE", members: [{type: "SYMBOL", name: "expression"}, Pack]});
		++PackHostCount;
	} else PendingLists.push(...Object.values(Node));
}

if(!PackHostCount) throw new Error("Grammar shape mismatch at `...`: no list element");

// 展開の後の添字は，名前だけのパックの要素を選ぶ ([expr.pack.index])
// 式の展開で受けると，`f(a += b...)` の `...` を右の被演算子の展開と読み，並びの要素の展開を捨てさせる
const [IndexedPack] = Grammar.rules.subscript_expression.content.members;
const NamedPack = {type: "SYMBOL", name: "identifier_parameter_pack_expansion"};

AssertGrammarShape(
	IndexedPack,
	{type: "FIELD", name: "argument", content: {type: "SYMBOL", name: "expression"}},
	"subscript_expression"
);

IndexedPack.content =
{type: "CHOICE", members: [IndexedPack.content, {type: "ALIAS", content: NamedPack, named: true, value: Pack.name}]};

Grammar.conflicts.push(["expression", "type_specifier", NamedPack.name]);

// 条件の宣言の `=` の後は，波括弧の初期化子の並びも取る ([stmt.pre])
const [ConditionInit] = Grammar.rules.condition_declaration.members[2].members;
const ConditionVal = ConditionInit.members[1];

AssertGrammarShape(
	ConditionVal,
	{type: "FIELD", name: "value", content: {type: "SYMBOL", name: "expression"}},
	"condition_declaration"
);

ConditionVal.content = {type: "CHOICE", members: [ConditionVal.content, {type: "SYMBOL", name: "initializer_list"}]};

// `for` の省略可能な条件にも，他の条件節と同じ式と宣言を用いる
const ForCondition = Grammar.rules._for_statement_body.content.members[1];

AssertGrammarShape(ForCondition, {type: "FIELD", name: "condition", content: {type: "CHOICE"}}, "_for_statement_body");
ForCondition.content.members[0] = Grammar.rules.condition_clause.members[2].content;

// 構造化束縛のパックは，先頭又はカンマの後の識別子の前に展開記号を持つ
const Bindings = Grammar.rules.structured_binding_declarator.content.members[1];

AssertGrammarShape(Bindings, {type: "SEQ", members: [{type: "SYMBOL", name: "identifier"}, {type: "REPEAT"}]}, "bindings");

const Binding =
{type: "CHOICE", members: [Bindings.members[0], {type: "SEQ", members: [{type: "STRING", value: "..."}, Bindings.members[0]]}]};

Bindings.members[0] = Binding;
Bindings.members[1].content.members[1] = Binding;

// 修飾名の末尾の名前の優先度は，並びが閉じる迄比較の読みを型引数の読みより先に置き，上限を超えた型引数の読みを捨てさせる為，除く
for(const Rule of ["qualified_identifier", "qualified_type_identifier"]) {
	AssertGrammarShape(
		Grammar.rules[Rule],
		{type: "SEQ", members: [{type: "SYMBOL", name: "_scope_resolution"}, {type: "FIELD", name: "name"}]},
		Rule
	);
	const Names = Grammar.rules[Rule].members[1].content.members;
	const PlainIdx = Names.findIndex(Name => Name.type === "PREC_DYNAMIC");
	AssertGrammarShape(Names[PlainIdx], {type: "PREC_DYNAMIC", value: 1}, Rule);
	Names[PlainIdx] = Names[PlainIdx].content;
}

// 型を取る `typeid` の括弧内を，式だけを許す実引数と分けて型名として読む
Grammar.rules._typeid_arguments = {
	type: "PREC_DYNAMIC",
	value: -1,
	content:
	{type: "SEQ", members: [{type: "STRING", value: "("}, {type: "SYMBOL", name: "type_descriptor"}, {type: "STRING", value: ")"}]}
};

Grammar.rules.call_expression.content.members.push(
	{
		type: "SEQ",
		members: [
			{
				type: "FIELD",
				name: "function",
				content: {type: "ALIAS", named: true, value: "identifier", content: {type: "STRING", value: "typeid"}}
			},
			{
				type: "FIELD",
				name: "arguments",
				content: {
					type: "CHOICE",
					members: [
						{type: "SYMBOL", name: "argument_list"},
						{type: "ALIAS", named: true, value: "argument_list", content: {type: "SYMBOL", name: "_typeid_arguments"}}
					]
				}
			}
		]
	}
);

// 修飾したメンバー名にも通常の修飾名と同じ演算子名とデストラクター名を許す
Grammar.rules.qualified_field_identifier.members[1].content.members.push(
	{type: "SYMBOL", name: "operator_name"},
	{type: "SYMBOL", name: "destructor_name"}
);

Grammar.conflicts.push(["template_method", "qualified_field_identifier"]);
// 括弧と波括弧の型変換に基本型と同じく依存型を許す
// 宣言又は型にも読める括弧は，言語の規則の通り宣言・型の読みを採る ([stmt.ambig], [dcl.ambig.res])
AssertGrammarShape(Grammar.rules.parenthesized_declarator, {type: "PREC_DYNAMIC", value: -10}, "parenthesized_declarator");

AssertGrammarShape(
	Grammar.rules.dependent_type,
	{
		type: "PREC_DYNAMIC",
		content: {
			type: "PREC_RIGHT",
			content: {type: "SEQ", members: [{type: "STRING", value: "typename"}, {type: "SYMBOL", name: "type_specifier"}]}
		}
	},
	"dependent_type"
);

Grammar.rules._constructed_type = {
	type: "SEQ",
	members: [
		Grammar.rules.dependent_type.content.content.members[0],
		{type: "ALIAS", named: true, value: "qualified_identifier", content: {type: "SYMBOL", name: "qualified_type_identifier"}}
	]
};

const ConstructedType =
{type: "ALIAS", named: true, value: "dependent_type", content: {type: "SYMBOL", name: "_constructed_type"}};

const [, Construction] = Grammar.rules.call_expression.content.members;

Grammar.rules.call_expression.content.members.push(
	{
		type: "PREC_DYNAMIC",
		value: Grammar.rules.parenthesized_declarator.value * 10,
		content: {type: "SEQ", members: [{...Construction.members[0], content: ConstructedType}, Construction.members[1]]}
	}
);

Grammar.rules.compound_literal_expression.members[1].members[0].content.members.push(
	ConstructedType,
	{type: "SYMBOL", name: "decltype"}
);

Grammar.conflicts.push(["type_specifier", "_constructed_type"], ["_class_name", "_constructed_type"]);
// 既存の `constexpr friend` と同じ位置で関数指定子 `inline` を読む
Grammar.rules.friend_declaration.members[0].members.push({type: "STRING", value: "inline"});

// 型の別名の右辺の型名の前後に GNU の属性を許す
const AliasParts = Grammar.rules.alias_declaration.members;

AssertGrammarShape(AliasParts.at(-2), {type: "FIELD", name: "type"}, "alias_declaration.type");

const AliasAttributes = {type: "REPEAT", content: {type: "SYMBOL", name: "attribute_specifier"}};

AliasParts.splice(-2, 1, AliasAttributes, AliasParts.at(-2), AliasAttributes);
// `new` の型指定に修飾子，宣言子にポインターの連鎖を許す
AssertGrammarShape(Grammar.rules.new_expression, {type: "PREC_RIGHT", content: {type: "SEQ"}}, "new_expression");

AssertGrammarShape(
	Grammar.rules.new_expression.content.members[4],
	{
		type: "FIELD",
		name: "declarator",
		content: {type: "CHOICE", members: [{type: "SYMBOL", name: "new_declarator"}, {type: "BLANK"}]}
	},
	"new_expression.declarator"
);

const NewParts = Grammar.rules.new_expression.content.members;

NewParts.splice(
	3,
	1,
	{type: "REPEAT", content: {type: "SYMBOL", name: "type_qualifier"}},
	NewParts[3],
	{type: "REPEAT", content: {type: "SYMBOL", name: "type_qualifier"}}
);

const NewPointer = structuredClone(Grammar.rules.abstract_pointer_declarator);

AssertGrammarShape(
	NewPointer,
	{
		type: "PREC_DYNAMIC",
		content: {
			type: "PREC_RIGHT",
			content: {
				type: "SEQ",
				members: [
					{type: "STRING", value: "*"},
					{type: "REPEAT", content: {type: "SYMBOL", name: "ms_pointer_modifier"}},
					{type: "REPEAT", content: {type: "SYMBOL", name: "type_qualifier"}},
					{
						type: "FIELD",
						name: "declarator",
						content: {type: "CHOICE", members: [{type: "SYMBOL", name: "_abstract_declarator"}, {type: "BLANK"}]}
					}
				]
			}
		}
	},
	"abstract_pointer_declarator"
);

NewPointer.content.content.members[3].content.members[0] = {type: "SYMBOL", name: "_new_declarator"};
Grammar.rules._new_pointer_declarator = NewPointer;

Grammar.rules._new_declarator = {
	type: "CHOICE",
	members: [
		{type: "SYMBOL", name: "new_declarator"},
		{type: "ALIAS", named: true, value: "abstract_pointer_declarator", content: {type: "SYMBOL", name: "_new_pointer_declarator"}}
	]
};

NewParts[6].content.members[0] = {type: "SYMBOL", name: "_new_declarator"};

// 長さを省いた最初の配列宣言子と，其れを内側に持つポインターの宣言子には初期化子を要求する
const InferredArray = structuredClone(Grammar.rules.new_declarator);

InferredArray.content.members.splice(1, 1);
Grammar.rules._inferred_array = InferredArray;

const InferredPointer = structuredClone(NewPointer);

InferredPointer.content.content.members[3].content = {type: "SYMBOL", name: "_inferred_declarator"};
Grammar.rules._inferred_pointer_declarator = InferredPointer;

Grammar.rules._inferred_declarator = {
	type: "CHOICE",
	members: [["new_declarator", "_inferred_array"], ["abstract_pointer_declarator", "_inferred_pointer_declarator"]].map(
		([Kind, Name]) => ({type: "ALIAS", named: true, value: Kind, content: {type: "SYMBOL", name: Name}})
	)
};

// `new` の後の括弧で囲む型名と，其の前の配置の並びを読む
// `new` の式は後置式でないので，型名に続く並びは呼出の実引数でなく初期化子である ([expr.new])
// 並びが２つで何方の読みも成り立つ時 (`new (a)(b)`) は型名と初期化子の読みを採り，３つ続く時は最初の並びを配置と読む
// 動的優先順位は，手前で閉じた `new` の式への呼出の読みより強くする
const ParenthesizedNew = (Placement, Initializer, Value) => (
	{
		type: "PREC_DYNAMIC",
		value: Value,
		content: {
			type: "SEQ",
			members: [
				...NewParts.slice(0, 2),
				...Placement,
				{type: "STRING", value: "("},
				{type: "FIELD", name: "type", content: {type: "SYMBOL", name: "type_descriptor"}},
				{type: "STRING", value: ")"},
				...Initializer
			]
		}
	}
);

const NewPlacement = [{type: "FIELD", name: "placement", content: {type: "SYMBOL", name: "argument_list"}}];
const NewInitializer = [{...NewParts[7], content: NewParts[7].content.members[0]}];

Grammar.rules.new_expression.content = {
	type: "CHOICE",
	members: [
		Grammar.rules.new_expression.content,
		ParenthesizedNew([], [], 0),
		ParenthesizedNew([], NewInitializer, 2),
		ParenthesizedNew(NewPlacement, [], 0),
		ParenthesizedNew(NewPlacement, NewInitializer, 4)
	]
};

Grammar.rules.new_expression.content.members.push(
	{
		type: "SEQ",
		members: [
			...NewParts.slice(0, 6),
			{type: "FIELD", name: "declarator", content: {type: "SYMBOL", name: "_inferred_declarator"}},
			{type: "FIELD", name: "arguments", content: NewParts[7].content.members[0]}
		]
	}
);

// 関数の定義の本体の位置に，クラスの中のメンバー関数の定義と同じ `= default;`・`= delete;` を加える（名前空間の有効範囲の `void f() = delete;` 等）
// 予約語の `default` を初期化子・代入の右辺の名前と読む誤読 (`int f() = default;`, `K::K() = default;`) を，既定の定義の節の読みへ訂正する
AssertGrammarShape(
	Grammar.rules.function_definition,
	{
		type: "SEQ",
		members: [
			{type: "CHOICE"},
			{type: "SYMBOL", name: "_declaration_specifiers"},
			{type: "CHOICE"},
			{type: "FIELD", name: "declarator"},
			{type: "FIELD", name: "body", content: {type: "CHOICE"}}
		]
	},
	"grammar.rules.function_definition"
);

const MethodBody = {
	type: "CHOICE",
	members: [
		{type: "FIELD", name: "body", content: {type: "CHOICE"}},
		{type: "SYMBOL", name: "default_method_clause"},
		{type: "SYMBOL", name: "delete_method_clause"},
		{type: "SYMBOL", name: "pure_virtual_clause"}
	]
};

AssertGrammarShape(
	Grammar.rules.inline_method_definition,
	{type: "SEQ", members: [{type: "SYMBOL", name: "_declaration_specifiers"}, {type: "FIELD", name: "declarator"}, MethodBody]},
	"grammar.rules.inline_method_definition"
);

AssertGrammarShape(
	Grammar.rules.operator_cast_definition,
	{
		type: "SEQ",
		members:
		[{type: "REPEAT", content: {type: "SYMBOL", name: "_constructor_specifiers"}}, {type: "FIELD", name: "declarator"}, MethodBody]
	},
	"grammar.rules.operator_cast_definition"
);

const Clauses = Grammar.rules.inline_method_definition.members[2].members.slice(1, 3);

// 定義と式文の両方に読める形 (`K::K() = default;`) は，既定の定義の節の読みを採る
AssertGrammarShape(
	Grammar.rules.default_method_clause,
	{type: "SEQ", members: [{type: "STRING", value: "="}, {type: "STRING", value: "default"}, {type: "STRING", value: ";"}]},
	"grammar.rules.default_method_clause"
);

Grammar.rules.default_method_clause = {type: "PREC_DYNAMIC", value: 1, content: Grammar.rules.default_method_clause};

// 削除の節の理由の文字列 (`= delete("reason");`) を，括弧の式を被演算子とする `delete` 式でなく削除の節の一部として読む
AssertGrammarShape(
	Grammar.rules.delete_method_clause,
	{type: "SEQ", members: [{type: "STRING", value: "="}, {type: "STRING", value: "delete"}, {type: "STRING", value: ";"}]},
	"grammar.rules.delete_method_clause"
);

AssertGrammarShape(Grammar.rules._string, {type: "CHOICE"}, "grammar.rules._string");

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
					{type: "SEQ", members: [{type: "STRING", value: "("}, {type: "SYMBOL", name: "_string"}, {type: "STRING", value: ")"}]},
					{type: "BLANK"}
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
			{type: "REPEAT"},
			{type: "FIELD", name: "declarator"},
			{
				type: "CHOICE",
				members: [
					{
						type: "SEQ",
						members: [{type: "CHOICE"}, {type: "FIELD", name: "body", content: {type: "SYMBOL", name: "compound_statement"}}]
					},
					{type: "ALIAS", content: {type: "SYMBOL", name: "constructor_try_statement"}, value: "try_statement"},
					{type: "SYMBOL", name: "default_method_clause"},
					{type: "SYMBOL", name: "delete_method_clause"},
					{type: "SYMBOL", name: "pure_virtual_clause"}
				]
			}
		]
	},
	"grammar.rules.constructor_or_destructor_definition"
);

AssertGrammarShape(
	Grammar.rules._function_postfix,
	{type: "PREC_RIGHT", content: {type: "CHOICE"}},
	"grammar.rules._function_postfix"
);

const [Initialized, FunctionTry] = Grammar.rules.constructor_or_destructor_definition.members[2].members;

// 契約の指定 (`pre(x > 0)`, `post(r: r > 0)`) は，元の文法に無い構文の為に名前付の規則を加え，枝の先頭の前の指定として読む
Grammar.rules.function_contract_specifier = {
	type: "SEQ",
	members: [
		{type: "CHOICE", members: [{type: "STRING", value: "pre"}, {type: "STRING", value: "post"}]},
		{type: "REPEAT", content: {type: "SYMBOL", name: "attribute_declaration"}},
		{type: "STRING", value: "("},
		{
			type: "CHOICE",
			members: [
				{
					type: "SEQ",
					members: [{type: "FIELD", name: "result", content: {type: "SYMBOL", name: "identifier"}}, {type: "STRING", value: ":"}]
				},
				{type: "BLANK"}
			]
		},
		{type: "FIELD", name: "condition", content: {type: "SYMBOL", name: "expression"}},
		{type: "STRING", value: ")"}
	]
};

// 枝の先頭の初期化子 (`= 1;`) は，元の文法に枝の先頭の位置の規則が無い為に名前付の規則を加え，節と同じく１つの構文として読む
Grammar.rules.initializer_clause = {
	type: "SEQ",
	members: [
		{type: "STRING", value: "="},
		{type: "FIELD", name: "value", content: {type: "SYMBOL", name: "expression"}},
		{type: "STRING", value: ";"}
	]
};

const Contracts = {type: "SYMBOL", name: "function_contract_specifier"};

const Prefix = {
	type: "CHOICE",
	members: [
		{type: "SEQ", members: [{type: "SYMBOL", name: "_function_postfix"}, {type: "REPEAT", content: Contracts}]},
		{type: "REPEAT1", content: Contracts}
	]
};

ExtendGnuAttributes(Grammar);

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
		Definition: [{...Initialized, members: [Initialized.members[0], Initialized.members[1].content]}, FunctionTry, ...Clauses],
		Declaration: [{type: "SYMBOL", name: "initializer_clause"}],
		Prefix
	}
);

// 名前空間の有効範囲の関数の定義にも，関数の宣言子と其れを内側に持つ宣言子の後の `= default;`・`= delete;` を読む
// 予約語の `default` を初期化子・代入の右辺の名前と読む誤読 (`int f() = default;`, `K::K() = default;`) を，既定の定義の節の読みへ訂正する
const [, Plain] = Grammar.rules.function_definition.members;
const Declarator = Plain.members.findIndex(Part => Part.type === "FIELD" && Part.name === "declarator");

Grammar.rules.function_definition.members.push(
	{type: "SEQ", members: [...Plain.members.slice(0, Declarator + 1), {type: "CHOICE", members: Clauses}]}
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
				{type: "STRING", value: "enum"},
				{type: "CHOICE", members: [{type: "CHOICE"}, {type: "BLANK"}]},
				{
					type: "CHOICE",
					members: [
						{
							type: "SEQ",
							members: [
								{type: "FIELD", name: "name"},
								{type: "CHOICE", members: [{type: "SYMBOL", name: "_enum_base_clause"}, {type: "BLANK"}]},
								{type: "CHOICE"}
							]
						},
						{type: "FIELD", name: "body", content: {type: "SYMBOL", name: "enumerator_list"}}
					]
				},
				{type: "CHOICE", members: [{type: "SYMBOL", name: "attribute_specifier"}, {type: "BLANK"}]}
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
		{type: "SEQ", members: [Enumeration.members[0], Heads[0].members[1].members[0], Heads[1], Enumeration.members[3]]}
	]
};

// 列挙の語の後の，[dcl.enum] の標準の属性の並び（`enum class [[alpha]] Beta : int {…}`）
const Attributes = {type: "REPEAT", content: {type: "SYMBOL", name: "attribute_declaration"}};

Enumeration.members.splice(2, 0, Attributes);
Grammar.rules.enum_specifier.content.members[1].members.splice(1, 0, Attributes);

// C++ が上書きしたフィールドの並びにも，C と同じ無名の幅指定を加える
AssertGrammarShape(
	Grammar.rules.field_declaration,
	{
		type: "SEQ",
		members: [
			{type: "SYMBOL", name: "_declaration_specifiers"},
			{type: "CHOICE", members: [{type: "SEQ"}, {type: "BLANK"}]},
			{type: "CHOICE", members: [{type: "SYMBOL", name: "attribute_specifier"}, {type: "BLANK"}]},
			{type: "STRING", value: ";"}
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
				{type: "REPEAT", content: {type: "SYMBOL", name: "_declaration_modifiers"}},
				{type: "FIELD", name: "type", content: {type: "SYMBOL", name: "type_specifier"}},
				{type: "REPEAT", content: {type: "SYMBOL", name: "_declaration_modifiers"}}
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
					{type: "SYMBOL", name: "storage_class_specifier"},
					{type: "SYMBOL", name: "type_qualifier"},
					{type: "SYMBOL", name: "attribute_specifier"},
					{type: "SYMBOL", name: "attribute_declaration"},
					{type: "SYMBOL", name: "ms_declspec_modifier"}
				]
			},
			{type: "STRING", value: "virtual"}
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
		{type: "SEQ", members: Grammar.rules._declaration_specifiers.content.members.slice(0, 2)},
		{type: "SEQ", members: [{type: "SYMBOL", name: "_field_declaration_specifiers"}, OrdinaryModifiers]},
		{
			type: "PREC_DYNAMIC",
			value: -1,
			content: {
				type: "SEQ",
				members: [{type: "SYMBOL", name: "_field_declaration_specifiers"}, {type: "SYMBOL", name: "attribute_declaration"}]
			}
		}
	]
};

// 幅指定に続く既定値を名前付フィールドだけに許す
// `=` を伴う幅は，言語の規則の通り `=` を代入と読む式（条件式・代入式）を除いた式とする ([class.mem.general])
AssertGrammarShape(
	Grammar.rules.bitfield_clause,
	{type: "SEQ", members: [{type: "STRING", value: ":"}, {type: "SYMBOL", name: "expression"}]},
	"grammar.rules.bitfield_clause"
);

const ListedWidths = [Grammar.rules._expression_not_binary];
const Widths = Grammar.rules.expression.members.slice(1);

while(ListedWidths.length) {
	const Part = ListedWidths.pop();
	if(Part.type === "CHOICE") ListedWidths.push(...Part.members);
	else if(!["assignment_expression", "conditional_expression"].includes(Part.name)) Widths.push(Part);
}

Grammar.rules._initialized_bitfield_clause =
{type: "SEQ", members: [Grammar.rules.bitfield_clause.members[0], {type: "CHOICE", members: Widths}]};

const FieldItems = Grammar.rules.field_declaration.members[1].members[0].members;

for(const Item of [FieldItems[0], FieldItems[1].content.members[1]]) {
	const Defaults = Item.members[1].members[0].members;
	Defaults.push(
		{
			type: "SEQ",
			members: [
				{type: "ALIAS", named: true, value: "bitfield_clause", content: {type: "SYMBOL", name: "_initialized_bitfield_clause"}},
				Defaults[2]
			]
		}
	);
}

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
			members: [{type: "SYMBOL", name: "_field_declaration_specifiers"}, Attributed, List.members[1], ...Fields.slice(2)]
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
						{type: "CHOICE", members: [{type: "STRING", value: "extern"}, {type: "BLANK"}]},
						{type: "STRING", value: "template"},
						{type: "CHOICE", members: [{type: "SYMBOL", name: "_declaration_specifiers"}, {type: "BLANK"}]},
						{type: "FIELD", name: "declarator", content: {type: "SYMBOL", name: "_declarator"}},
						{type: "STRING", value: ";"}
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
				{type: "SEQ", members: [{type: "STRING", value: Keyword}, {type: "SYMBOL", name: "_class_declaration"}]},
				`grammar.rules.${Name}`
			);
		}
		for(const Name of ["class_specifier", "struct_specifier", "union_specifier"]) {
			const RuleName = "_explicit_" + Name;
			Grammar.rules[RuleName] = {
				type: "SEQ",
				members: [Grammar.rules[Name].members[0], {type: "FIELD", name: "name", content: {type: "SYMBOL", name: "_class_name"}}]
			};
			Result.push({type: "ALIAS", content: {type: "SYMBOL", name: RuleName}, named: true, value: Name});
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
		members:
		[{type: "SEQ", members: Members.slice(2, 4)}, {type: "FIELD", name: "type", content: {type: "CHOICE", members: Specifiers}}]
	}
);

// 代入を左辺に持つカンマ式も，丸括弧の中で通常の式と同じ構造へ読む
AssertGrammarShape(
	Grammar.rules.parenthesized_expression,
	{type: "CHOICE", members: [{type: "SEQ"}, {type: "SEQ"}]},
	"grammar.rules.parenthesized_expression"
);

Grammar.rules._assignment_comma_expression = {
	type: "SEQ",
	members: [
		{
			type: "FIELD",
			name: "left",
			content:
			{type: "ALIAS", content: {type: "SYMBOL", name: "_assignment_expression_lhs"}, named: true, value: "assignment_expression"}
		},
		{type: "STRING", value: ","},
		{
			type: "FIELD",
			name: "right",
			content: {type: "CHOICE", members: [{type: "SYMBOL", name: "expression"}, {type: "SYMBOL", name: "comma_expression"}]}
		}
	]
};

Grammar.rules.parenthesized_expression.members[0].members[1].members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_assignment_comma_expression"}, named: true, value: "comma_expression"}
);

// メンバーへのポインターの `.*` と `->*` を，メンバー参照と同じ `field_expression` の演算子として読む
// 優先順位は後置のメンバー参照より低く，単項の演算子・型キャストと乗除の間である ([expr.mptr.oper])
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
						{type: "FIELD", name: "argument"},
						{
							type: "FIELD",
							name: "operator",
							content: {type: "CHOICE", members: [{type: "STRING", value: "."}, {type: "STRING", value: ".*"}, {type: "STRING", value: "->"}]}
						}
					]
				}
			},
			{type: "FIELD", name: "field"}
		]
	},
	"grammar.rules.field_expression"
);

Grammar.rules.field_expression.members[0].content.members[1].content.members.splice(1, 1);

// デストラクター名の型名には単純テンプレート ID も許す
const Destructor = Grammar.rules.destructor_name.content.members;

AssertGrammarShape(Destructor[1], {type: "SYMBOL", name: "identifier"}, "destructor_name");
Destructor.push({type: "CHOICE", members: [{type: "SYMBOL", name: "template_argument_list"}, {type: "BLANK"}]});
Grammar.rules.destructor_name.type = "PREC_RIGHT";
// 演算子関数の名前（`operator[]` 等）を，修飾の無い名前の式として読む
AssertGrammarShape(Grammar.rules._expression_not_binary, {type: "CHOICE"}, "grammar.rules._expression_not_binary");
AssertGrammarShape(Grammar.rules.operator_name, {type: "PREC", value: 1}, "grammar.rules.operator_name");
Grammar.rules._expression_not_binary.members.push({type: "SYMBOL", name: "operator_name"});

// 規則の省略を許す規則を作る関数
const Optional = Rule => ({type: "CHOICE", members: [Rule, {type: "BLANK"}]});

// 演算子関数のテンプレートの名前にも，通常の関数と同じ型引数を許す (`operator>= <>`)
AssertGrammarShape(
	Grammar.rules.template_function,
	{type: "SEQ", members: [{type: "FIELD", name: "name", content: {type: "SYMBOL", name: "identifier"}}, {type: "FIELD"}]},
	"grammar.rules.template_function"
);

Grammar.rules.template_function.members[0].content =
{type: "CHOICE", members: [Grammar.rules.template_function.members[0].content, {type: "SYMBOL", name: "operator_name"}]};

Grammar.conflicts.push(["expression", "template_function"], ["template_function", "qualified_identifier"]);

// 変換関数の明示の呼出 (`a.operator double()`) を読む
// 変換先の型は，型指定子と，続く全てのポインター・参照の並び迄とし，其の後の括弧は実引数の並びとする ([class.conv.fct])
Grammar.rules._conversion_pointer = {
	type: "PREC_RIGHT",
	value: 0,
	content: {
		type: "SEQ",
		members: [
			{type: "STRING", value: "*"},
			{type: "REPEAT", content: {type: "SYMBOL", name: "type_qualifier"}},
			{type: "FIELD", name: "declarator", content: Optional({type: "SYMBOL", name: "_conversion_declarator"})}
		]
	}
};

Grammar.rules._conversion_declarator = {
	type: "CHOICE",
	members: [
		{type: "ALIAS", named: true, value: "abstract_pointer_declarator", content: {type: "SYMBOL", name: "_conversion_pointer"}},
		{
			type: "ALIAS",
			named: true,
			value: "abstract_reference_declarator",
			content: {type: "CHOICE", members: [{type: "STRING", value: "&"}, {type: "STRING", value: "&&"}]}
		}
	]
};

// 型変換関数の宣言とも読める時は，宣言の読みを採る ([stmt.ambig])
Grammar.rules._conversion_type = {
	type: "PREC_RIGHT",
	value: -1,
	content: {
		type: "SEQ",
		members: [
			{type: "REPEAT", content: {type: "SYMBOL", name: "type_qualifier"}},
			{type: "FIELD", name: "type", content: {type: "SYMBOL", name: "type_specifier"}},
			{type: "REPEAT", content: {type: "SYMBOL", name: "type_qualifier"}},
			{type: "FIELD", name: "declarator", content: Optional({type: "SYMBOL", name: "_conversion_declarator"})}
		]
	}
};

Grammar.rules._conversion_call = {
	type: "PREC_DYNAMIC",
	value: -1,
	content: {
		type: "SEQ",
		members: [
			{type: "STRING", value: "operator"},
			{type: "ALIAS", named: true, value: "type_descriptor", content: {type: "SYMBOL", name: "_conversion_type"}}
		]
	}
};

const ConversionName =
{type: "ALIAS", named: true, value: "operator_cast", content: {type: "SYMBOL", name: "_conversion_call"}};

for(const Name of ["field_expression", "qualified_field_identifier"]) {
	Grammar.rules[Name].members[1].content.members.push(ConversionName);
}

Grammar.rules._expression_not_binary.members.push(ConversionName);
Grammar.conflicts.push(["_declaration_modifiers", "_conversion_type"]);

// メンバーへのポインターの演算子の右辺は，名前でなく式である為，括弧で囲む式も読む (`alpha->*(beta)`, [expr.mptr.oper])
AssertGrammarShape(
	Grammar.rules.field_expression,
	{
		type: "SEQ",
		members: [{type: "PREC", content: {type: "SEQ", members: [{name: "argument"}, {name: "operator"}]}}, {name: "field"}]
	},
	"field_expression"
);

const [Member, MemberName] = Grammar.rules.field_expression.members;

Grammar.rules.field_expression = {
	type: "CHOICE",
	members: [
		Grammar.rules.field_expression,
		{
			type: "SEQ",
			members: [
				{
					...Member,
					content: {
						type: "SEQ",
						members: [
							Member.content.members[0],
							{
								type: "FIELD",
								name: "operator",
								content: {type: "CHOICE", members: [".*", "->*"].map(Value => ({type: "STRING", value: Value}))}
							}
						]
					}
				},
				{
					...MemberName,
					content: {type: "CHOICE", members: [...MemberName.content.members, {type: "SYMBOL", name: "parenthesized_expression"}]}
				}
			]
		}
	]
};

// 仮引数の並びの後の `...` の前のカンマを省いた形 (`int a...`) も読む ([dcl.fct])
// 名前の無い仮引数の直後の `...` (`T...`) は，元の文法と同じくパックの宣言子と読む
AssertGrammarShape(
	Grammar.rules.variadic_parameter_declaration,
	{type: "SEQ", members: [{type: "SYMBOL", name: "_declaration_specifiers"}, {type: "FIELD", name: "declarator"}]},
	"grammar.rules.variadic_parameter_declaration"
);

Grammar.rules.variadic_parameter_declaration = {type: "PREC", value: 1, content: Grammar.rules.variadic_parameter_declaration};

AssertGrammarShape(
	Grammar.rules.parameter_list,
	{
		type: "SEQ",
		members:
		[{type: "STRING", value: "("}, {type: "CHOICE", members: [{type: "SEQ"}, {type: "BLANK"}]}, {type: "STRING", value: ")"}]
	},
	"grammar.rules.parameter_list"
);

Grammar.rules.parameter_list.members[1].members[0].members.push(Optional({type: "STRING", value: "..."}));

// テンプレートを取るテンプレート仮引数の既定値に，`template` を付けた修飾名 (`T::template X`) を許す
AssertGrammarShape(
	Grammar.rules.template_template_parameter_declaration.members[2].members[2],
	{type: "SYMBOL", name: "optional_type_parameter_declaration"},
	"grammar.rules.template_template_parameter_declaration.members.2"
);

Grammar.rules._qualified_template_name = {
	type: "SEQ",
	members: [
		{type: "SYMBOL", name: "_scope_resolution"},
		{
			type: "FIELD",
			name: "name",
			content: {
				type: "CHOICE",
				members: [
					{type: "ALIAS", named: true, value: "qualified_identifier", content: {type: "SYMBOL", name: "_qualified_template_name"}},
					{type: "SEQ", members: [{type: "STRING", value: "template"}, {type: "SYMBOL", name: "_type_identifier"}]}
				]
			}
		}
	]
};

Grammar.rules._optional_template_parameter_declaration = structuredClone(Grammar.rules.optional_type_parameter_declaration);

Grammar.rules._optional_template_parameter_declaration.members.at(-1).content = {
	type: "CHOICE",
	members: [
		{type: "SYMBOL", name: "type_specifier"},
		{type: "ALIAS", named: true, value: "qualified_identifier", content: {type: "SYMBOL", name: "_qualified_template_name"}}
	]
};

Grammar.rules.template_template_parameter_declaration.members[2].members[2] = {
	type: "ALIAS",
	named: true,
	value: "optional_type_parameter_declaration",
	content: {type: "SYMBOL", name: "_optional_template_parameter_declaration"}
};

// `throw` 式を，代入式と同じ優先順位で式の位置に読む
// 文の位置の `throw` は，元の `throw_statement` の `;` を先に読む
AssertGrammarShape(
	Grammar.rules.throw_statement,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "throw"},
			{type: "CHOICE", members: [{type: "SYMBOL", name: "expression"}, {type: "BLANK"}]},
			{type: "STRING", value: ";"}
		]
	},
	"grammar.rules.throw_statement"
);

AssertGrammarShape(Grammar.rules.assignment_expression, {type: "PREC_RIGHT", value: -2}, "grammar.rules.assignment_expression");

Grammar.rules._throw_expression = {
	type: "PREC_RIGHT",
	value: Grammar.rules.assignment_expression.value,
	content: {type: "SEQ", members: Grammar.rules.throw_statement.members.slice(0, 2)}
};

Grammar.rules._expression_not_binary.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_throw_expression"}, named: true, value: "throw_expression"}
);

// 語で綴る複合代入の演算子も，丸括弧の中の代入を含めて，語で綴る二項演算子と同じ優先順位で読む (`(a) and_eq (b)`)
for(const Name of ["assignment_expression", "_assignment_expression_lhs"]) {
	const Rule = Grammar.rules[Name];
	const WordRule = structuredClone(Rule);
	for(const [Part, IsWord] of [[Rule, false], [WordRule, true]]) {
		const Operator = (Part.content ?? Part).members[1];
		AssertGrammarShape(Operator, {type: "FIELD", name: "operator", content: {type: "CHOICE"}}, Name);
		Operator.content.members = Operator.content.members.filter(Spelling => IsWordOperator(Spelling) === IsWord);
	}
	Grammar.rules[Name] = {type: "CHOICE", members: [Rule, {type: "PREC_DYNAMIC", value: 2, content: WordRule}]};
}

// `co_return` の値も `return` と同じくカンマ式を受ける (`co_return a, b;`)
AssertGrammarShape(
	Grammar.rules.co_return_statement,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "co_return"},
			{type: "CHOICE", members: [{type: "SYMBOL", name: "expression"}, {type: "BLANK"}]},
			{type: "STRING", value: ";"}
		]
	},
	"grammar.rules.co_return_statement"
);

Grammar.rules.co_return_statement.members[1].members[0] =
{type: "CHOICE", members: [{type: "SYMBOL", name: "expression"}, {type: "SYMBOL", name: "comma_expression"}]};

// ラムダの属性の並びでも GNU の属性を読む
ExtendReferences(Grammar, ["lambda_declarator"], "attribute_declaration", {type: "SYMBOL", name: "attribute_specifier"});

// 仮引数の直後には GNU の属性を指定子より前にも置ける
const Lambda = Grammar.rules.lambda_declarator.members[0].members;

AssertGrammarShape(Lambda[1], {type: "FIELD", name: "parameters"}, "grammar.rules.lambda_declarator.parameters");
Lambda.splice(2, 0, {type: "REPEAT", content: {type: "SYMBOL", name: "attribute_specifier"}});
// 指定子が無ければ後置の属性とも読める為，後続迄両方の読みを残す
Grammar.conflicts.push(["lambda_declarator"]);

// 参照の宣言子にも GNU の参照修飾子を許す
const References = [
	Grammar.rules.abstract_reference_declarator.content,
	Grammar.rules.reference_declarator.content.content,
	Grammar.rules.reference_field_declarator.content.content,
	Grammar.rules.reference_type_declarator.content.content
];

for(const Rule of References) {
	Rule.members.splice(
		1,
		0,
		{
			type: "REPEAT",
			content: {
				type: "ALIAS",
				named: true,
				value: "type_qualifier",
				content: {type: "CHOICE", members: [{type: "SYMBOL", name: "ms_restrict_modifier"}, {type: "STRING", value: "__restrict__"}]}
			}
		}
	);
}

Grammar.conflicts.push(["reference_declarator", "_word_expression"]);
ExtendCallingConventions(Grammar, [...References, Grammar.rules.type_descriptor.content]);

// 型指定子に続く指定子にも friend を許す
const FollowingType = Grammar.rules._declaration_specifiers.content.members[2];

FollowingType.content = {type: "CHOICE", members: [FollowingType.content, {type: "STRING", value: "friend"}]};

// メンバーへのポインターは式の修飾名でなく宣言子であり，ポインターに続く宣言子も修飾名を取る
const QualifiedNames = Grammar.rules.qualified_identifier.members[1].content.members;

AssertGrammarShape(QualifiedNames.at(-1), {type: "SYMBOL", name: "pointer_type_declarator"}, "qualified_identifier.name");
QualifiedNames.pop();
QualifiedNames.push(ConversionName);

Grammar.rules._member_declarator = {
	type: "SEQ",
	members: [
		{type: "SYMBOL", name: "_scope_resolution"},
		{
			type: "FIELD",
			name: "name",
			content: {type: "CHOICE", members: [{type: "SYMBOL", name: "pointer_declarator"}, MemberDeclarator("_member_declarator")]}
		}
	]
};

Grammar.rules._declarator.members.push(MemberDeclarator("_member_declarator"));
// ポインターへのメンバポインターは括弧の中と同じく宣言子の構文で読む
Grammar.rules.abstract_pointer_declarator.content.content.members.at(-1).content.members[0] = Enclosed[2];
ExtendComplexTypeSpecifiers(Grammar, ["_Complex"]);

// 隣接する文字列の項の，マクロの名前と呼出（`"a" TOTAL "b"`，`STR(alpha) "b"`，C の文法と同じく，名前・呼出から始まる時は文字列に限る）
const Concatenated = Grammar.rules.concatenated_string.content.members;

AssertGrammarShape(Concatenated.slice(0, 2), [{type: "CHOICE"}, {type: "CHOICE"}], "concatenated_string");

const [Named, ...Quoted] = Concatenated[0].members;

AssertGrammarShape(Named, {type: "SYMBOL", name: "identifier"}, "concatenated_string.identifier");

Concatenated.splice(
	0,
	2,
	{
		type: "CHOICE",
		members: [
			{
				type: "SEQ",
				members: [{type: "CHOICE", members: [Named, {type: "SYMBOL", name: "call_expression"}]}, {type: "CHOICE", members: Quoted}]
			},
			{type: "SEQ", members: [{type: "CHOICE", members: Quoted}, {type: "CHOICE", members: [Named, ...Quoted]}]}
		]
	}
);

// 続く名前も隣接文字列に含める，C の文法と同じ左結合
Grammar.rules._string = {type: "PREC_LEFT", value: 0, content: Grammar.rules._string};

ExtendDetachedElse(
	Grammar,
	["preproc_if_in_block", "preproc_ifdef_in_block"],
	["preproc_else_in_block", "preproc_elif_in_block", "preproc_elifdef_in_block"]
);

ExtendSizeofTypes(Grammar);
ExtendTypeArguments(Grammar, false, ["&", "&&"]);
ExtendMemberMacros(Grammar, -1, ["_declarator", "type_specifier"]);

Grammar.conflicts.push(
	["expression", "_argument_type_name"],
	["parenthesized_declarator", "sized_type_specifier"],
	["parenthesized_declarator", "type_specifier"],
	["parenthesized_declarator", "_word_expression"],
	["parenthesized_declarator", "sized_type_specifier", "_word_expression"],
	["sized_type_specifier", "_word_expression"],
	["type_qualifier", "_word_expression"]
);

// 型引数の関数型の仮引数の後に続く，展開前のマクロの名前 (`Alpha<Beta(int) GAMMA noexcept(Delta)>`) を，修飾子と同じ宣言子の一部として読む
AssertGrammarShape(
	Grammar.rules._function_declarator_seq,
	{
		type: "SEQ",
		members: [
			{type: "FIELD", name: "parameters"},
			{type: "CHOICE", members: [{name: "_function_attributes_start"}, {type: "BLANK"}]},
			{type: "CHOICE", members: [{name: "ref_qualifier"}, {type: "BLANK"}]},
			{type: "CHOICE", members: [{name: "_function_exception_specification"}, {type: "BLANK"}]},
			...Array.from({length: Grammar.rules._function_declarator_seq.members.length - 4}, () => ({}))
		]
	},
	"_function_declarator_seq"
);

const FunctionParts = Grammar.rules._function_declarator_seq.members;

Grammar.rules._macro_function_declarator = {
	type: "SEQ",
	members: [...FunctionParts.slice(0, 3), {type: "REPEAT1", content: {type: "SYMBOL", name: "identifier"}}, FunctionParts[3]]
};

Grammar.rules._macro_function_type = {
	type: "SEQ",
	members: [
		...Grammar.rules.type_descriptor.content.members.slice(0, 3),
		{
			type: "FIELD",
			name: "declarator",
			content: {
				type: "ALIAS",
				named: true,
				value: "abstract_function_declarator",
				content: {type: "SYMBOL", name: "_macro_function_declarator"}
			}
		}
	]
};

Grammar.rules._template_argument.members.push(
	{type: "ALIAS", named: true, value: "type_descriptor", content: {type: "SYMBOL", name: "_macro_function_type"}}
);

ExtendInitializerBranches(Grammar);

// カンマから始まる枝の始まりは，外部スキャナーが返す別のトークンで読み，初期化子の後の状態を波括弧の外の宣言の状態と統合させない
// 統合すると，終端を欠く宣言 (`int alpha = 1 2`) の後の条件付前処理を，エラーの回復が初期化子の続きとして読む
const TailStarts = [];

for(const Name of ["if", "ifdef"]) {
	const Start = Grammar.rules[`preproc_${Name}_in_initializer_tail`].content.content.members[0];
	for(const Item of Start.members ?? [Start]) {
		AssertGrammarShape(Item, {type: "ALIAS", content: {type: "PATTERN"}, named: false}, `preproc_${Name}_in_initializer_tail`);
		const Word = Item.value.slice(1);
		Item.content = {type: "SYMBOL", name: `_initializer_tail_${Word}`};
		Grammar.externals.push(Item.content);
		TailStarts.push(Word);
	}
}

// 実引数の `({` は，文の式と波括弧の初期化子の何方の始まりにも為る為，後続の区切迄共に残す
for(const Name of ["preproc_if", "preproc_ifdef", "preproc_else", "preproc_elif", "preproc_elifdef"]) {
	Grammar.conflicts.push(["_in_block", "_in_initializer_list", "_in_initializer_list_no_comma"].map(Suffix => Name + Suffix));
}

for(const Name of ["preproc_if", "preproc_else"]) for(const Item of ["_block_item", "comma_expression"]) {
	Grammar.conflicts.push([Item, `${Name}_in_initializer_list`, `${Name}_in_initializer_list_no_comma`]);
}

Grammar.conflicts.push(["_block_item", "initializer_list"]);

// 型キャスト以上の優先順位を１つずつ上げ，メンバーへのポインターの演算子を乗除と型キャストの間に置く ([expr.mptr.oper])
const MemberPointerPrec = 12;
const PrecNodes = [Grammar.rules];
const Raised = new Set;

while(PrecNodes.length) {
	const Node = PrecNodes.pop();
	// 複数の規則が共有する節は１度だけ上げる
	if(Node === null || typeof Node !== "object" || Raised.has(Node)) continue;
	Raised.add(Node);
	if(["PREC", "PREC_LEFT", "PREC_RIGHT"].includes(Node.type) && Node.value >= MemberPointerPrec) ++Node.value;
	PrecNodes.push(...Object.values(Node));
}

Grammar.rules.field_expression.members[1].members[0].value = MemberPointerPrec;
// 列挙型の標準の属性の位置でも GNU の属性を読む
ExtendReferences(Grammar, ["enum_specifier"], "attribute_declaration", {type: "SYMBOL", name: "attribute_specifier"});
// 外部スキャナーは，カンマから始まる枝を置ける位置で，次の行がカンマ・ディレクティブ・コメントで始まるディレクティブを，其の枝の始まりと読む
// 他の字で始まる枝は通常のディレクティブと読み，前の初期化子の後のカンマの欠落を，エラーの回復が初期化子の側に置く
Grammar.externals.push({type: "SYMBOL", name: "_direct_initializer_start"}, {type: "SYMBOL", name: "_named_string_start"});

// 余分なトークンの読取で `IMMEDIATE_TOKEN` の密着の判定が再開する前に，接尾辞の無いリテラルを閉じる
const LiteralEnd = {type: "SYMBOL", name: "_literal_end"};

Grammar.externals.push(LiteralEnd);

AssertGrammarShape(
	Grammar.rules.literal_suffix,
	{type: "IMMEDIATE_TOKEN", content: {type: "PATTERN", value: "[a-zA-Z_]\\w*"}},
	"literal_suffix"
);

const ScannerPath = Path.join(Path.dirname(Src), "scanner.c");
let Scanner;

if(FileSystem.existsSync(ScannerPath)) {
	Scanner = FileSystem.readFileSync(ScannerPath, "UTF-8").replace(/\r\n?/g, "\n");
	const Tokens = ["MEMBER_POINTER_START", ...TailStarts.map(Word => `INITIALIZER_TAIL_${Word.toUpperCase()}`)];
	const Length = Math.max(...TailStarts.map(Word => Word.length));
	const Replacements = [
		// 上限の 16 字の区切を読み終えた後の `(` を，上限の検査より先に読む (`R"0123456789abcdef(…)0123456789abcdef"`)
		["if (scanner->delimiter_length >= MAX_DELIMITER_LENGTH || lexer->eof(lexer)", "if (lexer->eof(lexer)"],
		[
			"        scanner->delimiter[scanner->delimiter_length++] = lexer->lookahead;\n",
			"        if (scanner->delimiter_length >= MAX_DELIMITER_LENGTH) {\n            return false;\n        }\n" +
			"        scanner->delimiter[scanner->delimiter_length++] = lexer->lookahead;\n"
		],
		[
			"RAW_STRING_CONTENT };\n",
			`RAW_STRING_CONTENT, ${Tokens.join(", ")}, DIRECT_INITIALIZER_START, NAMED_STRING_START, LITERAL_END };\n`
		],
		[
			"void *tree_sitter_cpp_external_scanner_create() {\n",
			NamedStringScanner(Grammar) + "static bool skip_blanks(TSLexer *lexer) {\n" + "    for (;;) {\n" +
			"        if (iswspace(lexer->lookahead)) {\n" + "            advance(lexer);\n" + "            continue;\n" + "        }\n" +
			"        if (lexer->lookahead != '/') {\n" + "            return true;\n" + "        }\n" + "        advance(lexer);\n" +
			"        if (lexer->lookahead == '/') {\n" + "            while (!lexer->eof(lexer) && lexer->lookahead != '\\n') {\n" +
			"                advance(lexer);\n" + "            }\n" + "        } else if (lexer->lookahead == '*') {\n" +
			"            advance(lexer);\n" +
			"            for (int32_t previous = 0; !lexer->eof(lexer) && (previous != '*' || lexer->lookahead != '/');) {\n" +
			"                previous = lexer->lookahead;\n" + "                advance(lexer);\n" + "            }\n" +
			"            advance(lexer);\n" + "        } else {\n" + "            return false;\n" + "        }\n" + "    }\n" + "}\n" +
			"\n" + "static bool scan_member_pointer(TSLexer *lexer) {\n" + "    bool is_scope = false;\n" +
			"    bool is_pointer = false;\n" + "    bool is_named = false;\n" + "    for (;;) {\n" +
			"        if (iswalpha(lexer->lookahead) || lexer->lookahead == '_') {\n" + "            is_named = true;\n" +
			"            char word[10] = {0};\n" +
			"            for (size_t length = 0; iswalnum(lexer->lookahead) || lexer->lookahead == '_'; length++) {\n" +
			"                if (length < sizeof word - 1) {\n" +
			"                    word[length] = lexer->lookahead < 128 ? (char)lexer->lookahead : '?';\n" + "                }\n" +
			"                advance(lexer);\n" + "            }\n" + "            if (!skip_blanks(lexer)) {\n" +
			"                return false;\n" + "            }\n" +
			"            if ((is_pointer && (!strcmp(word, \"const\") || !strcmp(word, \"volatile\"))) || (is_scope && !strcmp(word, \"template\"))) {\n" +
			"                continue;\n" + "            }\n" + "            is_pointer = false;\n" +
			"            if (lexer->lookahead == '<') {\n" + "                size_t groups = 0;\n                size_t depth = 0;\n" +
			"                do {\n                    if (lexer->eof(lexer) || lexer->lookahead == ';') {\n" +
			"                        return false;\n                    }\n" +
			"                    if (lexer->lookahead == '(' || lexer->lookahead == '[' || lexer->lookahead == '{') {\n" +
			"                        groups++;\n" +
			"                    } else if (lexer->lookahead == ')' || lexer->lookahead == ']' || lexer->lookahead == '}') {\n" +
			"                        if (!groups) {\n                            return false;\n                        }\n" +
			"                        groups--;\n                    } else if (!groups && lexer->lookahead == '<') {\n" +
			"                        depth++;\n                    } else if (!groups && lexer->lookahead == '>') {\n" +
			"                        depth--;\n                    }\n                    advance(lexer);\n" +
			"                } while (depth);\n" + "                if (!skip_blanks(lexer)) {\n" + "                    return false;\n" +
			"                }\n" + "            }\n" + "            if (lexer->lookahead != ':') {\n" + "                return false;\n" +
			"            }\n" + "        }\n" + "        is_scope = lexer->lookahead == ':';\n" + "        if (is_scope) {\n" +
			"            advance(lexer);\n" + "            if (lexer->lookahead != ':') {\n" + "                return is_pointer;\n" +
			"            }\n" +
			"        } else if (!is_pointer || !strchr(\"&(*.\", lexer->lookahead > 0 && lexer->lookahead < 128 ? (char)lexer->lookahead : ')')) {\n" +
			"            return is_pointer;\n" + "        }\n" + "        advance(lexer);\n" + "        if (!skip_blanks(lexer)) {\n" +
			"            return is_pointer;\n" + "        }\n" + "        if (is_scope && lexer->lookahead == '*') {\n" +
			"            if (!is_named) {\n" + "                return false;\n" + "            }\n" + "            is_pointer = true;\n" +
			"        }\n" + "    }\n" + "}\n" + "\n" + "static bool scan_initializer_tail(TSLexer *lexer) {\n    advance(lexer);\n" +
			"    while (lexer->lookahead == ' ' || lexer->lookahead == '\\t') {\n        advance(lexer);\n    }\n" +
			`    char word[${Length}];\n    size_t length = 0;\n` +
			"    while (length < sizeof word && lexer->lookahead >= 'a' && lexer->lookahead <= 'z') {\n" +
			"        word[length++] = (char)lexer->lookahead;\n        advance(lexer);\n    }\n" +
			"    if (iswalnum(lexer->lookahead) || lexer->lookahead == '_') {\n        return false;\n    }\n    lexer->mark_end(lexer);\n" +
			"    for (int32_t previous = 0; !lexer->eof(lexer) && (lexer->lookahead != '\\n' || previous == '\\\\');) {\n" +
			"        if (lexer->lookahead != '\\r') {\n            previous = lexer->lookahead;\n        }\n        advance(lexer);\n    }\n" +
			"    while (iswspace(lexer->lookahead)) {\n        advance(lexer);\n    }\n" +
			"    if (lexer->lookahead != ',' && lexer->lookahead != '#' && lexer->lookahead != '/') {\n        return false;\n    }\n" +
			TailStarts.map(
				(Word, Idx) => `    if (length == ${Word.length} && !memcmp(word, "${Word}", length)) {\n` +
				`        lexer->result_symbol = ${Tokens[Idx + 1]};\n        return true;\n    }\n`
			).join("") + "    return false;\n}\n\nvoid *tree_sitter_cpp_external_scanner_create() {\n"
		],
		[
			"        return scan_raw_string_content(scanner, lexer);\n    }\n\n    return false;\n",
			"        return scan_raw_string_content(scanner, lexer);\n    }\n\n" +
			"    if (valid_symbols[LITERAL_END] && lexer->lookahead != '_' && !iswalpha(lexer->lookahead)) {\n" +
			"        lexer->result_symbol = LITERAL_END;\n        return true;\n    }\n" +
			"    if (valid_symbols[NAMED_STRING_START]) {\n        lexer->result_symbol = NAMED_STRING_START;\n" +
			"        return scan_named_string(lexer);\n    }\n" +
			"    while (iswspace(lexer->lookahead)) {\n        lexer->advance(lexer, true);\n    }\n    if (lexer->lookahead == '#') {\n" +
			`        return valid_symbols[${Tokens[1]}] && scan_initializer_tail(lexer);\n    }\n    lexer->mark_end(lexer);\n` +
			"    if (valid_symbols[DIRECT_INITIALIZER_START] && lexer->lookahead == '(') {\n        advance(lexer);\n" +
			"        lexer->result_symbol = DIRECT_INITIALIZER_START;\n" +
			"        return skip_blanks(lexer) && scan_named_string_body(lexer, true);\n    }\n" +
			`    lexer->result_symbol = ${Tokens[0]};\n    return valid_symbols[${Tokens[0]}] && scan_member_pointer(lexer);\n`
		]
	];
	for(const [Before, After] of Replacements) {
		if(Scanner.split(Before).length != 2) throw new Error("Cpp scanner shape mismatch at " + Before);
		Scanner = Scanner.replace(Before, () => After);
	}
}

// 配列の確保・解放の演算子名と添字，明示的オブジェクト仮引数と式，型変換と宣言の区別
Grammar.conflicts.push(
	["_conversion_type", "_declaration_specifiers"],
	["explicit_object_parameter_declaration", "expression"],
	["operator_name"]
);

ExtendBracketPairs(Grammar, ["attribute_declaration", "operator_name"]);

// 宣言子の無い宣言もコンストラクターと先頭の指定子を共有する
const DeclarationConflict = Grammar.conflicts.find(Group => Group.includes("_constructor_specifiers"));

AssertGrammarShape(DeclarationConflict, ["_declaration_specifiers", "_constructor_specifiers"], "conflicts");
DeclarationConflict.push("declaration");

// 開き角括弧が２個続けば，ラムダ式のキャプチャーより属性の開始を優先する ([dcl.attr.grammar])
Grammar.rules._attribute_begin =
{type: "PREC", value: Grammar.rules.lambda_capture_specifier.value + 1, content: Grammar.rules._attribute_begin};

// リテラルの本体を共有し，接尾辞が密着する時だけ終端の代りに接尾辞を読む
const Literal = Grammar.rules.user_defined_literal.members[0];
const Bodies = new Map;

AssertGrammarShape(
	Literal,
	{type: "CHOICE", members: [{name: "number_literal"}, {name: "char_literal"}, {name: "_string"}]},
	"user_defined_literal"
);

for(const {name: Name} of [...Literal.members.slice(0, 2), ...Quoted]) {
	const Body = {type: "SYMBOL", name: `_${Name}_body`};
	Bodies.set(Name, {type: "ALIAS", named: true, value: Name, content: Body});
}

// 同じ長さのトークンの優先順を保つ為，本体を元の規則の位置へ置く
const Rules = {};

for(const [Name, Rule] of Object.entries(Grammar.rules)) {
	const Body = Bodies.get(Name)?.content;
	if(Body) {
		Rules[Body.name] = Rule;
		Rules[Name] = {type: "SEQ", members: [Body, LiteralEnd]};
	} else Rules[Name] = Rule;
}

Grammar.rules = Rules;

// マクロから始まる並びと，連結した文字列の末尾にも同じ接尾辞の規則を適用
const QuotedBody = {type: "CHOICE", members: Quoted.map(Part => Bodies.get(Part.name))};

Rules._suffixed_string.members[0] = QuotedBody;
// 最後の文字列を連結へ取り込む前に接尾辞の有無を確かめる
Rules._concatenation = Rules.concatenated_string.content;
Grammar.conflicts.push(["_concatenation"]);
Rules.concatenated_string = {type: "SYMBOL", name: "_concatenation"};

Rules._concatenated_string_body = {
	type: "SEQ",
	members: [{type: "CHOICE", members: [...Concatenated[0].members[0].members, Rules.concatenated_string]}, QuotedBody]
};

Literal.members = [
	...Bodies.values(),
	{type: "ALIAS", named: true, value: "concatenated_string", content: {type: "SYMBOL", name: "_concatenated_string_body"}}
];

// 拡張した文法の出力
FileSystem.mkdirSync(Output, {recursive: true});
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
