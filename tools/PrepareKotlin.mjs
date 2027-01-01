import {AssertGrammarShape} from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "UTF-8"));

// 文法の更新で編集の前提が変わった場合は，生成前に失敗させる
AssertGrammarShape(Grammar, {name: "kotlin"}, "grammar");
// 公式の文法が予約する語 (`else` 等) を，其の語を受理しない位置でも名前として読まない（`data` 等の文脈依存の語は含めない）
AssertGrammarShape(Grammar.reserved, undefined, "grammar.reserved");
Grammar.reserved = JSON.parse(FileSystem.readFileSync(new URL("reserved-kotlin.json", import.meta.url), "UTF-8")).reserved;

// 公式の文法は，文字列の `$` に続く語を，予約語の綴りでも名前として読む
const InterpolatedName = Grammar.rules._interpolation.members[1];

AssertGrammarShape(
	InterpolatedName,
	{
		type: "SEQ",
		members:
		[{type: "ALIAS"}, {type: "ALIAS", content: {type: "SYMBOL", name: "simple_identifier"}, value: "interpolated_identifier"}]
	},
	"_interpolation.members.1"
);

AssertGrammarShape(Grammar.word, "_alpha_identifier", "word");

AssertGrammarShape(
	Grammar.rules.simple_identifier.members[0],
	{type: "SYMBOL", name: "_lexical_identifier"},
	"simple_identifier.members.0"
);

AssertGrammarShape(
	Grammar.rules._lexical_identifier,
	{type: "CHOICE", members: [{type: "SYMBOL", name: "_alpha_identifier"}, {type: "SYMBOL", name: "_backtick_identifier"}]},
	"_lexical_identifier"
);

// 予約語の組は，語のトークンを直接囲む時だけ替わる
Grammar.rules._interpolated_name = structuredClone(Grammar.rules.simple_identifier);

Grammar.rules._interpolated_name.members.splice(
	0,
	1,
	{type: "RESERVED", content: {type: "SYMBOL", name: "_alpha_identifier"}, context_name: "names"},
	{type: "SYMBOL", name: "_backtick_identifier"}
);

InterpolatedName.members[1].content.name = "_interpolated_name";

// 上位型のコンストラクターの実引数を，型の後の改行を跨いで読む
// コンストラクターの型と実引数は改行を跨げるが，通常の呼出の実引数は文を跨がない
AssertGrammarShape(
	Grammar.rules.constructor_invocation,
	{type: "SEQ", members: [{type: "SYMBOL", name: "user_type"}, {type: "SYMBOL", name: "value_arguments"}]},
	"constructor_invocation"
);

AssertGrammarShape(Grammar.externals.at(-1), {type: "SYMBOL", name: "_call_lambda_hint"}, "externals.last");
Grammar.externals.push({type: "SYMBOL", name: "_type_constructor_hint"});

Grammar.rules.constructor_invocation.members.splice(
	1,
	0,
	{type: "CHOICE", members: [{type: "SYMBOL", name: "_type_constructor_hint"}, {type: "BLANK"}]}
);

// 改行の後の `{` が前の行へ続くのは，宣言・制御構文の本体の開始と，呼出の実引数か末尾のラムダに続くラムダだけで，他は次の文を始める
// 元の文法は名前の直後だけを式の終わりとして外部スキャナーへ示す為，本体・リテラル・型等で終わる文の次の行の `{` も，前の行の続きと読む
// 式の終わりのマーカーに代えて本体を始めれる位置のマーカーを置き，外部スキャナーは其のマーカーと呼出の接尾辞のマーカーの無い位置で文を終える
const ExpressionEnd = {type: "SYMBOL", name: "_expression_end_hint"};
const BodyStart = {type: "SYMBOL", name: "_body_start_hint"};

AssertGrammarShape(Grammar.externals[15], ExpressionEnd, "externals.15");
Grammar.externals[15] = BodyStart;

for(
	const [Location, Choices, Idx] of [
		["_primary_expression.members", Grammar.rules._primary_expression.members, 1],
		["navigation_suffix.members.2.members", Grammar.rules.navigation_suffix.members[2].members, 0],
		["navigation_suffix.members.2.members", Grammar.rules.navigation_suffix.members[2].members, 3]
	]
) {
	AssertGrammarShape(
		Choices[Idx],
		{type: "SEQ", members: [{}, {type: "CHOICE", members: [ExpressionEnd, {type: "BLANK"}]}]},
		`${Location}.${Idx}`
	);
	[Choices[Idx]] = Choices[Idx].members;
}

for(
	const [Name, Body] of [
		["_block", Grammar.rules._block.content],
		["class_body", Grammar.rules.class_body],
		["enum_class_body", Grammar.rules.enum_class_body]
	]
) {
	AssertGrammarShape(Body.members[0], {type: "STRING", value: "{"}, `${Name}.members.0`);
	Body.members.unshift({type: "CHOICE", members: [BodyStart, {type: "BLANK"}]});
}

// 文の位置の分解宣言は先頭の要素の `val` / `var` で始まる形だけを読み，`data[key] = value` 等の代入を修飾子付の分解宣言と読まない
// 公式の文法の短縮形の分解宣言は要素に `val` / `var` を書き，括弧の中が名前で始まる形は式の代入として読む
// ラムダの仮引数と `val` / `var` の後の分解の要素は元の文法の儘とする
const EntryKind = {type: "CHOICE", members: [{type: "SYMBOL", name: "binding_pattern_kind"}, {type: "BLANK"}]};

AssertGrammarShape(
	Grammar.rules.destructuring_declaration,
	{
		type: "PREC_RIGHT",
		content: {
			type: "SEQ",
			members: [
				{type: "CHOICE"},
				{type: "ALIAS", content: {type: "SYMBOL", name: "_multi_variable_declaration_expr"}, value: "multi_variable_declaration"},
				{type: "CHOICE"},
				{type: "STRING", value: "="},
				{type: "SYMBOL", name: "_expression"},
				{type: "CHOICE"}
			]
		}
	},
	"destructuring_declaration"
);

const EntryHeads = [];

for(const [Idx, Entry] of [[0, "_name_based_destructuring_entry_expr"], [1, "_positional_destructuring_entry"]]) {
	AssertGrammarShape(
		Grammar.rules._multi_variable_declaration_expr.members[Idx].members[1].members[0],
		{type: "ALIAS", content: {type: "SYMBOL", name: Entry}, named: true, value: "variable_declaration"},
		`_multi_variable_declaration_expr.members.${Idx}.members.1.members.0`
	);
	// 先頭の要素だけ `val` / `var` を必須にした要素の規則
	const Head = structuredClone(Grammar.rules[Entry]);
	let Content = Head;
	while(Content.type === "PREC_DYNAMIC" || Content.type === "PREC_LEFT") Content = Content.content;
	AssertGrammarShape(Content, {type: "SEQ"}, Entry);
	AssertGrammarShape(Content.members[0], EntryKind, `${Entry}.members.0`);
	Content.members[0] = {type: "SYMBOL", name: "binding_pattern_kind"};
	Grammar.rules[Entry + "_head"] = Head;
	EntryHeads.push([Idx, Entry + "_head"]);
	// ラムダの仮引数か文の分解宣言かは，後続の `->` の有無で決める
	Grammar.conflicts.push([Entry, Entry + "_head"]);
}

const DeclarationEntries = structuredClone(Grammar.rules._multi_variable_declaration_expr);

for(const [Idx, Head] of EntryHeads) DeclarationEntries.members[Idx].members[1].members[0].content.name = Head;

Grammar.rules._declaration_destructuring_expr = DeclarationEntries;
Grammar.rules.destructuring_declaration.content.members[1].content.name = "_declaration_destructuring_expr";

// `if`，`else` の本体の中の代入 (`else if(c) p.r = null`) を，接尾辞の無い `if` 式を左辺とする代入でなく代入の文として読む
// 公式の文法の `controlStructureBody` は `statement` を取り，`if` 式の全体を左辺とする読みと本体の代入の文の読みが共に成り立つ場合は本体の代入の文を選ぶ
// 接尾辞の在る左辺，`if` 式以外の接尾辞の無い左辺と，他の読みが無い `if` 式の左辺は元の文法の儘とする
AssertGrammarShape(
	Grammar.rules._postfix_unary_expression,
	{
		type: "SEQ",
		members:
		[{type: "SYMBOL", name: "_primary_expression"}, {type: "REPEAT", content: {type: "SYMBOL", name: "_postfix_unary_suffix"}}]
	},
	"_postfix_unary_expression"
);

AssertGrammarShape(
	Grammar.rules.directly_assignable_expression,
	{
		type: "PREC",
		content:
		{type: "CHOICE", members: [{type: "SYMBOL", name: "_postfix_unary_expression"}, {type: "SYMBOL", name: "simple_identifier"}]}
	},
	"directly_assignable_expression"
);

AssertGrammarShape(Grammar.rules._primary_expression, {type: "CHOICE"}, "_primary_expression");

AssertGrammarShape(
	Grammar.rules._primary_expression.members[11],
	{type: "SYMBOL", name: "if_expression"},
	"_primary_expression.members.11"
);

const [Primary, Suffixes] = Grammar.rules._postfix_unary_expression.members;

Grammar.rules._postfix_unary_expression = {
	type: "CHOICE",
	members: [
		{type: "SEQ", members: [Primary, {type: "REPEAT1", content: Suffixes.content}]},
		...Grammar.rules._primary_expression.members.filter((_, Idx) => Idx != 11),
		{type: "PREC_DYNAMIC", value: -1, content: Grammar.rules._primary_expression.members[11]}
	]
};

// 接尾辞の無い一次式を式と読むか代入の左辺と読むかは，後続の代入の演算子の有無で決める
Grammar.conflicts.push(["_primary_expression", "_postfix_unary_expression"]);

// 複合代入の左辺に，公式の文法の `assignableExpression` の通り前置の単項演算子の式 (`-x += 1`) を取る
// `=` の左辺は公式の文法の `directlyAssignableExpression` の儘とする
AssertGrammarShape(
	Grammar.rules.assignment,
	{
		type: "CHOICE",
		members: [
			{
				type: "PREC_LEFT",
				content: {
					type: "SEQ",
					members: [
						{type: "SYMBOL", name: "directly_assignable_expression"},
						{type: "SYMBOL", name: "_assignment_and_operator"},
						{type: "SYMBOL", name: "_expression"}
					]
				}
			},
			{type: "PREC_LEFT"}
		]
	},
	"assignment"
);

AssertGrammarShape(
	Grammar.rules.prefix_expression,
	{
		type: "CHOICE",
		members: [
			{
				type: "PREC_RIGHT",
				content: {type: "SEQ", members: [{type: "SYMBOL", name: "_prefix_unary_operator"}, {type: "SYMBOL", name: "_expression"}]}
			},
			{type: "PREC_RIGHT"}
		]
	},
	"prefix_expression"
);

Grammar.rules._assignable_prefix_expression = structuredClone(Grammar.rules.prefix_expression.members[0]);

Grammar.rules.assignment.members[0].content.members[0] = {
	type: "CHOICE",
	members: [
		{type: "SYMBOL", name: "directly_assignable_expression"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_assignable_prefix_expression"}, named: true, value: "prefix_expression"}
	]
};

// 前置の単項演算子の式を式と読むか複合代入の左辺と読むかは，後続の代入の演算子の有無で決める
Grammar.conflicts.push(["prefix_expression", "_assignable_prefix_expression"]);

// ラベルとアノテーションを，式の前と同じく，代入と繰返の前でも任意の順に読む (`alpha@ @Beta while (count) {}`)
AssertGrammarShape(
	Grammar.rules._statement,
	{
		type: "CHOICE",
		members: [
			{type: "SEQ"},
			{type: "SEQ"},
			{type: "SEQ"},
			{
				type: "SEQ",
				members: [
					{type: "REPEAT", content: {type: "SYMBOL", name: "label"}},
					{type: "CHOICE", members: [{type: "SYMBOL", name: "assignment"}, {type: "SYMBOL", name: "_loop_statement"}]}
				]
			},
			{type: "ALIAS", content: {type: "SYMBOL", name: "_annotated_statement"}, value: "annotated_expression"}
		]
	},
	"_statement"
);

AssertGrammarShape(
	Grammar.rules._annotated_statement,
	{
		type: "SEQ",
		members: [
			{type: "SYMBOL", name: "_statement_annotations"},
			{type: "CHOICE", members: [{type: "SYMBOL", name: "assignment"}, {type: "SYMBOL", name: "_loop_statement"}]}
		]
	},
	"_annotated_statement"
);

const AnnotatedStatement = Grammar.rules._statement.members.pop();
const LabelledStatement = Grammar.rules._statement.members.at(-1).members[1];

LabelledStatement.members.push(AnnotatedStatement);

Grammar.rules._annotated_statement.members[1].members.push(
	{type: "SEQ", members: [{type: "REPEAT1", content: {type: "SYMBOL", name: "label"}}, LabelledStatement]}
);

// アノテーションの後のラベルが式と文の何方に付くかは，後続のトークンで決める
const PrefixConflict = Grammar.conflicts.findIndex(Names => Names.length == 1 && Names[0] == "prefix_expression");

if(PrefixConflict < 0) throw new Error("Kotlin grammar shape mismatch at conflicts");

Grammar.conflicts[PrefixConflict] = ["_statement", "_annotated_statement", "prefix_expression"];

// アノテーションの後のラベルは，式と同じく宣言の前にも置ける (`@Alpha(1) beta@ val gamma = 1`)
Grammar.rules._statement.members.splice(
	1,
	0,
	{
		type: "SEQ",
		members: [
			{type: "SYMBOL", name: "_statement_annotations"},
			{type: "REPEAT1", content: {type: "SYMBOL", name: "label"}},
			{type: "SYMBOL", name: "_declaration"}
		]
	}
);

// 並びのラベルの後のアノテーションが，式と宣言の何方に付くかは，後続のトークンで決める
Grammar.conflicts.push(["prefix_expression"]);

// 上位型と委譲の型に，`suspend` と括弧の在る関数の型を同じ形で取る (`: suspend () -> T by action`)
AssertGrammarShape(
	Grammar.rules.delegation_specifier,
	{
		type: "PREC_RIGHT",
		content: {
			type: "CHOICE",
			members: [
				{type: "SYMBOL", name: "constructor_invocation"},
				{type: "SYMBOL", name: "explicit_delegation"},
				{type: "SYMBOL", name: "user_type"},
				{type: "SYMBOL", name: "function_type"},
				{type: "SEQ", members: [{type: "STRING", value: "("}, {type: "SYMBOL", name: "function_type"}, {type: "STRING", value: ")"}]},
				{type: "SEQ", members: [{type: "STRING", value: "suspend"}, {type: "SYMBOL", name: "function_type"}]}
			]
		}
	},
	"delegation_specifier"
);

AssertGrammarShape(
	Grammar.rules.explicit_delegation,
	{
		type: "SEQ",
		members: [
			{type: "CHOICE", members: [{type: "SYMBOL", name: "user_type"}, {type: "SYMBOL", name: "function_type"}]},
			{type: "CHOICE"},
			{type: "STRING", value: "by"},
			{type: "SYMBOL", name: "_delegate_start_hint"},
			{type: "SYMBOL", name: "_expression_no_trailing_lambda"}
		]
	},
	"explicit_delegation"
);

const FunctionSupertype = {type: "SYMBOL", name: "_function_supertype"};
const [FunctionType, Enclosed, Suspended] = Grammar.rules.delegation_specifier.content.members.splice(3, 3, FunctionSupertype);

Grammar.rules._function_supertype = {type: "CHOICE", members: [FunctionType, Enclosed, Suspended]};
Enclosed.members[1] = FunctionSupertype;
Grammar.rules.explicit_delegation.members[0].members[1] = FunctionSupertype;

// 元の文法が `delegation_specifier` に宣言した衝突は，全て移した関数の型の物である
Grammar.conflicts =
Grammar.conflicts.map(Names => Names.map(Name => Name === "delegation_specifier" ? FunctionSupertype.name : Name));

// 上位型の委譲の式は，括弧の外に末尾のラムダを持てず，後続の `{` は宣言の本体である (`: B by c + d {}`)
// 元の文法は演算子の右の被演算子に末尾のラムダを許す為，委譲の式の中では其の被演算子も末尾のラムダを持たない式に限る
const DelegateExpression = {type: "SYMBOL", name: "_expression_no_trailing_lambda"};

const LimitLastOperand = Rule => {
	// 内側の規則を限った包みの返戻
	if(Rule.content) return {...Rule, content: LimitLastOperand(Rule.content)};
	// 全ての選択肢を限った選択の返戻
	if(Rule.type === "CHOICE") return {...Rule, members: Rule.members.map(LimitLastOperand)};
	// 最後の要素を限った並びの返戻
	if(Rule.type === "SEQ") return {...Rule, members: [...Rule.members.slice(0, -1), LimitLastOperand(Rule.members.at(-1))]};
	// 任意の式を末尾のラムダを持たない式へ置き換えた規則の返戻
	return Rule.name === "_expression" ? DelegateExpression : Rule;
};

for(
	const Name of [
		"prefix_expression",
		"multiplicative_expression",
		"additive_expression",
		"range_expression",
		"infix_expression",
		"check_expression",
		"comparison_expression",
		"equality_expression",
		"conjunction_expression",
		"disjunction_expression"
	]
) {
	const Members = Grammar.rules._expression_no_trailing_lambda.members;
	const Idx = Members.findIndex(Member => Member.name === Name);
	const Limited = `_${Name}_no_trailing_lambda`;
	if(Idx < 0) throw new Error(`Kotlin grammar shape mismatch at _expression_no_trailing_lambda: ${Name}`);
	Grammar.rules[Limited] = LimitLastOperand(Grammar.rules[Name]);
	Members[Idx] = {type: "ALIAS", content: {type: "SYMBOL", name: Limited}, named: true, value: Name};
}

Grammar.conflicts.push(["check_expression", "_check_expression_no_trailing_lambda"]);

// 呼出・メンバーの参照・添字・後置の演算子の対象は，公式の文法の `postfixUnaryExpression` の通り，一次式か，一次式に接尾辞の続く式（後置の式）に限る
// 元の文法は任意の式を対象とする為，`<` と `.` の読みを後続で決める所 (`alpha + beta<Gamma>()`, `alpha as Beta.Gamma`) では，演算子の式の全体を対象とする読みも残る
const TypeArguments = {type: "SYMBOL", name: "type_arguments"};
const OptionalTypeArguments = {type: "CHOICE", members: [TypeArguments, {type: "BLANK"}]};

const PostfixMembers =
["postfix_expression", "indexing_expression", "navigation_expression"].map(Name => ({type: "SYMBOL", name: Name}));

AssertGrammarShape(
	Grammar.rules._expression,
	{
		type: "CHOICE",
		members: [
			{type: "SYMBOL", name: "_unary_expression"},
			{type: "SYMBOL", name: "_binary_expression"},
			{type: "SYMBOL", name: "_primary_expression"}
		]
	},
	"_expression"
);

AssertGrammarShape(
	Grammar.rules._unary_expression,
	{type: "CHOICE", members: [...PostfixMembers, {}, {}, {}]},
	"_unary_expression"
);

AssertGrammarShape(
	Grammar.rules.navigation_suffix,
	{type: "SEQ", members: [OptionalTypeArguments, {type: "SYMBOL", name: "_member_access_operator"}, {type: "CHOICE"}]},
	"navigation_suffix"
);

AssertGrammarShape(
	Grammar.rules._postfix_unary_suffix,
	{type: "CHOICE", members: [{}, {type: "SYMBOL", name: "navigation_suffix"}, {}]},
	"_postfix_unary_suffix"
);

// 型の実引数を持つメンバーの参照の接尾辞と式
const GenericNavigation =
{type: "ALIAS", content: {type: "SYMBOL", name: "_generic_navigation_expression"}, named: true, value: "navigation_expression"};

const GenericNavigationSuffix =
{type: "ALIAS", content: {type: "SYMBOL", name: "_generic_navigation_suffix"}, named: true, value: "navigation_suffix"};

// 修飾・型引数の付く受手にも，単純な受手と同じ参照の記号と名前を使う
// `class` は参照だけに続き，通常のアクセスの名前に為らない
const Navigation = Grammar.rules.navigation_suffix.members;
const Access = Grammar.rules._member_access_operator.members;
const Nullable = Grammar.rules._callable_reference_nullable.members[1];

AssertGrammarShape(Access[1], {type: "STRING", value: "::"}, "_member_access_operator.members.1");
AssertGrammarShape(Navigation[2].members[3], {type: "STRING", value: "class"}, "navigation_suffix.members.2.members.3");
AssertGrammarShape(Nullable, {type: "REPEAT1"}, "_callable_reference_nullable.members.1");
Access.splice(1, 1);
Navigation[2].members.pop();

Navigation.splice(
	1,
	2,
	{
		type: "CHOICE",
		members: [
			{type: "SEQ", members: Navigation.slice(1)},
			{
				type: "SEQ",
				members: [{type: "CHOICE", members: [Nullable, {type: "BLANK"}]}, ...Grammar.rules.callable_reference.members.slice(1)]
			}
		]
	}
);

// 単純な受手は，後に `?` が付いても型の名前として読む
Grammar.rules._callable_reference_nullable =
{type: "PREC_DYNAMIC", value: 1, content: Grammar.rules._callable_reference_nullable};

Grammar.rules._generic_navigation_suffix = structuredClone(Grammar.rules.navigation_suffix);
Grammar.rules._generic_navigation_suffix.members[0] = TypeArguments;
Grammar.rules.navigation_suffix.members.shift();
Grammar.rules._postfix_unary_suffix.members.push(GenericNavigationSuffix);

Grammar.rules._generic_navigation_expression = {
	type: "PREC_DYNAMIC",
	value: 1,
	content: {type: "SEQ", members: [{type: "SYMBOL", name: "_postfix_operand"}, GenericNavigationSuffix]}
};

for(
	const [Expression, Operand, Primary, GenericCall, Suffix, Suffixed] of [
		[
			"_expression",
			"_postfix_operand",
			"_primary_expression",
			"_generic_call_expression",
			Grammar.rules.call_suffix.content,
			["postfix_expression", "indexing_expression", "navigation_expression", "call_expression"]
		],
		[
			"_expression_no_trailing_lambda",
			"_postfix_operand_no_trailing_lambda",
			"_primary_expression_no_trailing_lambda",
			"_generic_call_expression_no_trailing_lambda",
			Grammar.rules._call_suffix_no_trailing_lambda,
			["call_expression_no_trailing_lambda"]
		]
	]
) {
	// 型の実引数の無い呼出の接尾辞
	AssertGrammarShape(Suffix.members[0], OptionalTypeArguments, `call suffix of ${Expression}`);
	Suffix.members.shift();
	// 後置の式と，其の外の式
	const Members = Grammar.rules[Expression].members;
	AssertGrammarShape(Members.at(-1), {type: "SYMBOL", name: Primary}, `${Expression}.members.last`);
	Grammar.rules[Operand] = {type: "CHOICE", members: [...PostfixMembers, GenericNavigation, Members.at(-1)]};
	Members[Members.length - 1] = {type: "SYMBOL", name: Operand};
	// 型の実引数の無い接尾辞の対象
	for(const Name of Suffixed) {
		AssertGrammarShape(
			Grammar.rules[Name],
			{type: "PREC_LEFT", content: {type: "SEQ", members: [{type: "SYMBOL", name: Expression}, {}]}},
			Name
		);
		Grammar.rules[Name].content.members[0] = {type: "SYMBOL", name: Operand};
	}
	// 型の実引数を持つ呼出の対象
	AssertGrammarShape(
		Grammar.rules[GenericCall],
		{
			type: "PREC_LEFT",
			content: {
				type: "PREC_DYNAMIC",
				content: {type: "SEQ", members: [{type: "SYMBOL", name: Expression}, {type: "ALIAS", value: "call_suffix"}]}
			}
		},
		GenericCall
	);
	Grammar.rules[GenericCall] = Grammar.rules[GenericCall].content;
	Grammar.rules[GenericCall].content.members[0] = {type: "SYMBOL", name: Operand};
}

for(const Holder of [Grammar.rules._unary_expression, Grammar.rules._expression_no_trailing_lambda]) {
	AssertGrammarShape(Holder.members.slice(0, 3), PostfixMembers, "postfix members");
	Holder.members.splice(0, 3);
}

// 元の文法は末尾のラムダを持たない側の呼出を展開する規則とし，別名の `call_expression` が対象と接尾辞へ別々に付く (`: B by c<D>()`)
const InlineCall = Grammar.inline.indexOf("_generic_call_expression_no_trailing_lambda");

if(InlineCall < 0) throw new Error("Kotlin grammar shape mismatch at inline: _generic_call_expression_no_trailing_lambda");

Grammar.inline.splice(InlineCall, 1);

// 後置の式の後の `<` が比較か型の実引数の開きかは，後続のトークンで決める
// 接尾辞の連なりを代入の左辺と読むかの衝突は，後置の式の規則へ移る
Grammar.conflicts = Grammar.conflicts.filter(
	Names =>
	!["_generic_call_expression", "type_arguments", "_generic_call_suffix", "_generic_call_suffix_no_trailing_lambda"].some(
		Name => Names.includes(Name)
	)
).map(
	Names => Names.length == 2 && Names[0] === "_postfix_unary_expression" && Names[1] === "_expression" ?
	[Names[0], "_postfix_operand"] :
	Names
);

Grammar.conflicts.push(
	["_expression", "_generic_call_expression", "_generic_navigation_expression"],
	["_expression_no_trailing_lambda", "_generic_call_expression_no_trailing_lambda"],
	["_postfix_operand", "_postfix_operand_no_trailing_lambda"]
);

// 元の文法が曖昧な儘とする入力 (`Alpha::class.java`) の木を変えない為，候補を比べる順を元の文法に合わせる
// 後置の式の規則は，パーサーが何の候補も同じ記号へ還元して合流する様に，省略されない上位型とする
Grammar.supertypes.push("_postfix_operand", "_postfix_operand_no_trailing_lambda");

// 制御構文の本体は式の文であり，宣言は置けない
const BodyStatement = Grammar.rules._statement.members.filter(Member => !JSON.stringify(Member).includes("\"_declaration\""));

if(Grammar.rules._statement.members.length - BodyStatement.length != 2) throw new Error("Kotlin statement shape mismatch");

Grammar.rules._body_statement = {type: "CHOICE", members: BodyStatement};

Grammar.rules._statement.members = [
	...Grammar.rules._statement.members.filter(Member => !BodyStatement.includes(Member)),
	{type: "SYMBOL", name: "_body_statement"}
];

AssertGrammarShape(
	Grammar.rules.control_structure_body.members[1],
	{type: "SYMBOL", name: "_statement"},
	"control_structure_body.members.1"
);

Grammar.rules.control_structure_body.members[1].name = "_body_statement";

// ラベルが本体の式の文と前置の式の何方に付くかの衝突は，宣言を除いた規則へ移る
Grammar.conflicts = Grammar.conflicts.filter(
	Names => ![
		"_statement,prefix_expression",
		"anonymous_function,function_modifier,simple_identifier",
		"object_literal,class_modifier,simple_identifier"
	].includes(Names.join())
).map(Names => Names[0] === "_statement" && Names[1] === "_annotated_statement" ? [...Names, "_body_statement"] : Names);

Grammar.conflicts.push(["_body_statement", "prefix_expression"], ["_statement", "_body_statement", "prefix_expression"]);

// 足した規則は，規則の並びが定める還元の順を保つ為，元の規則の直後へ置く
const Followers = {
	_statement: "_body_statement",
	_expression: "_postfix_operand",
	_expression_no_trailing_lambda: "_postfix_operand_no_trailing_lambda",
	navigation_expression: "_generic_navigation_expression",
	navigation_suffix: "_generic_navigation_suffix"
};

Grammar.rules = Object.fromEntries(
	Object.keys(Grammar.rules).filter(Name => !Object.values(Followers).includes(Name)).flatMap(
		Name => Followers[Name] ? [Name, Followers[Name]] : [Name]
	).map(Name => [Name, Grammar.rules[Name]])
);

// `else` の前の `;` は `if` の内側の区切で，前の文を終えない
// 外部スキャナーは `else ->` を除く `else` の前の `;` を文の区切と読まず，条件を持つ `else` で始まる `when` の節の前の `;` は文法の規則で読む
AssertGrammarShape(
	Grammar.rules.when_entry.members.at(-1),
	{type: "CHOICE", members: [{type: "SYMBOL", name: "_semi"}, {type: "BLANK"}]},
	"when_entry.members.last"
);

Grammar.rules.when_entry.members.at(-1).members.splice(1, 0, {type: "STRING", value: ";"});

// 空の本体の `;` は文の区切を兼ね，同じ行に次の文を置ける (`if(a); b()`, `while(a); b()`)
AssertGrammarShape(
	Grammar.rules.if_expression,
	{
		type: "PREC_RIGHT",
		content: {
			type: "SEQ",
			members: [
				{type: "STRING", value: "if"},
				{type: "STRING", value: "("},
				{type: "FIELD"},
				{type: "STRING", value: ")"},
				{
					type: "CHOICE",
					members: [
						{type: "FIELD"},
						{
							type: "SEQ",
							members: [
								{type: "CHOICE"},
								{type: "CHOICE", members: [{type: "STRING", value: ";"}, {type: "BLANK"}]},
								{type: "STRING", value: "else"},
								{type: "CHOICE", members: [{type: "FIELD"}, {type: "STRING", value: ";"}]}
							]
						},
						{type: "STRING", value: ";"}
					]
				}
			]
		}
	},
	"if_expression"
);

AssertGrammarShape(
	Grammar.rules.while_statement.members.at(-1),
	{type: "CHOICE", members: [{type: "STRING", value: ";"}, {type: "SYMBOL", name: "control_structure_body"}]},
	"while_statement.members.last"
);

Grammar.externals.push({type: "SYMBOL", name: "_empty_body_hint"});

const EmptyBody = {
	type: "SEQ",
	members:
	[{type: "STRING", value: ";"}, {type: "CHOICE", members: [{type: "SYMBOL", name: "_empty_body_hint"}, {type: "BLANK"}]}]
};

const IfBody = Grammar.rules.if_expression.content.members[4];

IfBody.members[1].members[3].members[1] = EmptyBody;
IfBody.members[2] = EmptyBody;
Grammar.rules.while_statement.members.at(-1).members[0] = EmptyBody;

// `for` の本体も `;` か文の何方かとし，`)` の後の改行を文の終わりと読まない
AssertGrammarShape(
	Grammar.rules.for_statement.content.members.at(-1),
	{type: "CHOICE", members: [{type: "SYMBOL", name: "control_structure_body"}, {type: "BLANK"}]},
	"for_statement.content.members.last"
);

Grammar.rules.for_statement.content.members.at(-1).members[1] = EmptyBody;
// 公式の文法の通り，アノテーションの `@` と其の名前・対象・`[` の間に空白とコメントを許さない
Grammar.externals.push({type: "SYMBOL", name: "_annotation_start"});

const AnnotationMark = {type: "SEQ", members: [{type: "STRING", value: "@"}, {type: "SYMBOL", name: "_annotation_start"}]};

for(
	const [Name, Holder] of [
		["_single_annotation", Grammar.rules._single_annotation],
		["_multi_annotation", Grammar.rules._multi_annotation],
		["file_annotation.members.0", Grammar.rules.file_annotation.members[0].content],
		["file_annotation.members.1", Grammar.rules.file_annotation.members[1].content]
	]
) {
	AssertGrammarShape(Holder.members[0], {type: "STRING", value: "@"}, `${Name}.members.0`);
	Holder.members[0] = AnnotationMark;
}

// 処理系の読みの通り，アノテーションの名前に密着する `(` は，分解の宣言の括弧 (`@Alpha(val beta, val gamma)`) を除き，実引数を開く
Grammar.externals.push({type: "SYMBOL", name: "_annotation_name_end"});

const AnnotationNameEnd = {type: "SYMBOL", name: "_annotation_name_end"};

AssertGrammarShape(
	Grammar.rules._annotation_constructor_invocation,
	{
		type: "PREC_DYNAMIC",
		content: {type: "SEQ", members: [{type: "SYMBOL", name: "user_type"}, {type: "SYMBOL", name: "value_arguments"}]}
	},
	"_annotation_constructor_invocation"
);

AssertGrammarShape(
	Grammar.rules._unescaped_annotation,
	{type: "CHOICE", members: [{type: "ALIAS"}, {type: "SYMBOL", name: "user_type"}]},
	"_unescaped_annotation"
);

Grammar.rules._annotation_constructor_invocation.content.members.splice(
	1,
	0,
	{type: "CHOICE", members: [AnnotationNameEnd, {type: "BLANK"}]}
);

Grammar.rules._unescaped_annotation.members[1] =
{type: "SEQ", members: [{type: "SYMBOL", name: "user_type"}, AnnotationNameEnd]};

// 公式の文法の通り，パッケージとインポートの見出の後の区切は省略出来，同じ行に次の見出・宣言を置ける (`import a.b class C`)
for(const Name of ["package_header", "import_header"]) {
	const {members: Members} = Grammar.rules[Name];
	AssertGrammarShape(Members.at(-1), {type: "SYMBOL", name: "_semi"}, `${Name}.members.last`);
	Members[Members.length - 1] = {type: "CHOICE", members: [Members.at(-1), {type: "BLANK"}]};
}

// 修飾子・宣言の語を式とも読める位置では，改行で文を終える読みと宣言を続ける読みを残す
// 明示した区切は宣言の中で読まない
const Automatic = Grammar.rules._semi;
const Explicit = {type: "SYMBOL", name: "_explicit_semicolon"};

AssertGrammarShape(Automatic, {type: "SYMBOL", name: "_automatic_semicolon"}, "_semi");
Grammar.externals.push(Explicit);
Grammar.rules._semi = {type: "CHOICE", members: [Automatic, Explicit]};
Grammar.conflicts.push(["class_declaration", "simple_identifier"], ["companion_object"]);

const Continuation = {type: "CHOICE", members: [{type: "PREC_DYNAMIC", value: 1, content: Automatic}, {type: "BLANK"}]};
const Modifiers = Grammar.rules.modifiers.content.members;

AssertGrammarShape(Modifiers[2], {type: "SYMBOL", name: "_modifier"}, "modifiers.content.members.2");
Modifiers[2] = {type: "SEQ", members: [Modifiers[2], Continuation]};

for(
	const [Rule, Word] of [
		[Grammar.rules.class_declaration.content.content.members[1], "enum"],
		[Grammar.rules.object_declaration.content.content, "object"]
	]
) {
	AssertGrammarShape(Rule.members[1], {type: "STRING", value: Word}, Word);
	Rule.members.splice(2, 0, Continuation);
}

// `enum`・`companion` も修飾子で，他の修飾子とアノテーションが後にも続く (`enum @Alpha class Beta`)
const LaterModifiers = {type: "CHOICE", members: [{type: "SYMBOL", name: "modifiers"}, {type: "BLANK"}]};

Grammar.rules.class_declaration.content.content.members[1].members.splice(3, 0, LaterModifiers);

// ラベルの直後の修飾子の語は式であり，次の宣言へ続けない (`alpha@ data` の次の行の `class Beta`)
AssertGrammarShape(
	Grammar.rules._statement.members[0],
	{
		type: "SEQ",
		members: [{type: "CHOICE", members: [{type: "SYMBOL", name: "label"}, {type: "BLANK"}]}, {type: "SYMBOL", name: "_declaration"}]
	},
	"_statement.members.0"
);

const LabelChoice = Grammar.rules._statement.members[0].members[0].members;

LabelChoice[0] = {type: "PREC_DYNAMIC", value: -100, content: LabelChoice[0]};
Grammar.rules._statement.members[1] = {type: "PREC_DYNAMIC", value: -100, content: Grammar.rules._statement.members[1]};

// 任意の名前は，名前が続く時だけ改行を宣言の内側に読む
const CompanionName = Grammar.rules.companion_object.members[3].members;

AssertGrammarShape(CompanionName[0], {type: "ALIAS", value: "type_identifier"}, "companion_object.members.3.members.0");
CompanionName[0] = {type: "SEQ", members: [Continuation, CompanionName[0]]};
Grammar.rules.companion_object.members.splice(2, 0, Continuation, LaterModifiers);

// 外部スキャナーが改行後の括弧の前で文を終える判定から，文法が示すコンストラクターの位置を除く
// 改行後の `->` は前の行のラムダの仮引数・関数の型の続きの為，其の前で文を終えない
// 改行とコメントの後の `;` は其れ自身が前の文を終える為，コメントの前に文の区切を補わない
// 文を終えれない位置（修飾子の後等）の改行は，名前・アノテーションが続く時だけ宣言の続きと読む
// `else` の前の `;` は `if` の内側に読み，空の本体の `;` の後は，同じ行の文と次の行の `{` も含め，`else` 以外の前で文を終える
// 読み進めた `$` の並びの前へは戻れない為，並びが文字列を始めなければ，続くコメントを其処から走査しない
// `import` は名前にも使え，見出の後の区切は省略出来る為，同じ行の `import` の前で文を終えない
// 参照の `?` の前は水平空白を飛ばし，終わりを確定した後は空白とコメントを先読みする
// 前の行の続きと読む語は，ASCII だけの語に限る（`š` の下位８ビットは `a` と同じで，`šs` は `as` でない）
const ScannerPath = Path.join(Path.dirname(Src), "scanner.c");
let Scanner;

if(FileSystem.existsSync(ScannerPath)) {
	Scanner = FileSystem.readFileSync(ScannerPath, "UTF-8").replace(/\r\n?/g, "\n");
	// 上流の `switch` の中へ差し込む断片の為，インデントと括弧の前の空白は上流のスキャナーの書方に合わせる
	const Replacements = [
		["  EXPRESSION_END_HINT,\n", "  BODY_START_HINT,\n"],
		[
			"  return valid_symbols[EXPRESSION_END_HINT] && !in_delegate &&\n",
			"  return !valid_symbols[BODY_START_HINT] && !valid_symbols[CALL_LAMBDA_HINT] && !in_delegate &&\n"
		],
		[
			"  CALL_LAMBDA_HINT,\n",
			"  CALL_LAMBDA_HINT,\n  TYPE_CONSTRUCTOR_HINT,\n  EMPTY_BODY_HINT,\n  ANNOTATION_START,\n  ANNOTATION_NAME_END,\n  EXPLICIT_SEMICOLON,\n"
		],
		[
			"    case '{':\n      return brace_starts_statement(in_delegate, valid_symbols);\n",
			"    case '{':\n      return brace_starts_statement(in_delegate, valid_symbols);\n" +
			"    case '(':\n      return !valid_symbols[TYPE_CONSTRUCTOR_HINT];\n" +
			"    case '-':\n      skip(lexer);\n      return lexer->lookahead != '>';\n" + "    case ';':\n      return false;\n"
		],
		[
			"    case '{': return !brace_starts_statement(in_delegate, valid_symbols);\n",
			"    case '{': return !brace_starts_statement(in_delegate, valid_symbols);\n" +
			"    case '(': return valid_symbols[TYPE_CONSTRUCTOR_HINT];\n" +
			"    case '-': advance(lexer); return lexer->lookahead == '>';\n" + "    case ';': return true;\n"
		],
		[
			"      case '+':\n      case '-':\n        return true;\n",
			"      case '(':\n        if (!valid_symbols[TYPE_CONSTRUCTOR_HINT]) return true;\n        *cursor_clean = true;\n" +
			"        return false;\n\n      case '+':\n        return true;\n\n      case '-':\n        skip(lexer);\n" +
			"        return lexer->lookahead != '>';\n"
		],
		[
			"static bool scan_automatic_semicolon(",
			"static bool if_else_follows(TSLexer *lexer) {\n  bool newline = false;\n  char word[32] = {0};\n" +
			"  if (!constructor_trivia(lexer, &newline) || !constructor_word(lexer, word, sizeof(word)) ||\n" +
			"      strcmp(word, \"else\") != 0 || lexer->lookahead == '@') return false;\n" +
			"  if (!constructor_trivia(lexer, &newline) || lexer->lookahead != '-') return true;\n" +
			"  advance(lexer);\n  return lexer->lookahead != '>';\n}\n\n" +
			"static bool scan_explicit_semicolon(TSLexer *lexer) {\n  lexer->result_symbol = EXPLICIT_SEMICOLON;\n" +
			"  advance(lexer);\n  lexer->mark_end(lexer);\n  return !if_else_follows(lexer);\n}\n\nstatic bool scan_automatic_semicolon("
		],
		[
			"    if (lexer->lookahead == ';') {\n      advance(lexer);\n      lexer->mark_end(lexer);\n      return true;\n    }\n",
			"    if (lexer->lookahead == ';') return valid_symbols[EXPLICIT_SEMICOLON] && scan_explicit_semicolon(lexer);\n"
		],
		[
			"  if (sameline) {\n    switch (lexer->lookahead) {\n",
			"  if (valid_symbols[EMPTY_BODY_HINT] && !valid_symbols[STRING_CONTENT] && lexer->lookahead != '/' && lexer->lookahead != ';')\n" +
			"    return !if_else_follows(lexer);\n\n  if (!sameline && !valid_symbols[EXPLICIT_SEMICOLON]) {\n    bool newline = false;\n" +
			"    return constructor_trivia(lexer, &newline) &&\n" +
			"           (lexer->lookahead == '@' || lexer->lookahead == '`' || constructor_word_char(lexer->lookahead));\n  }\n\n" +
			"  if (sameline) {\n    switch (lexer->lookahead) {\n"
		],
		[
			"      case ';':\n        advance(lexer);\n        lexer->mark_end(lexer);\n        return true;\n\n      default:\n",
			"      case ';':\n        return valid_symbols[EXPLICIT_SEMICOLON] && scan_explicit_semicolon(lexer);\n\n      default:\n"
		],
		[
			"      // Insert imaginary semicolon before an 'import' but not in front\n" +
			"      // of other words or keywords starting with 'i'\n      case 'i':\n" +
			"        return scan_for_word(lexer, \"mport\", 5);\n\n",
			""
		],
		[
			"  if (valid_symbols[DELEGATE_START_HINT] && !valid_symbols[STRING_CONTENT]) {\n",
			"  if (valid_symbols[ANNOTATION_START] && !valid_symbols[STRING_CONTENT]) {\n" +
			"    if (constructor_space(lexer->lookahead) || lexer->lookahead == '/') return false;\n" +
			"    lexer->mark_end(lexer);\n    lexer->result_symbol = ANNOTATION_START;\n    return true;\n  }\n" +
			"  if (valid_symbols[ANNOTATION_NAME_END] && !valid_symbols[STRING_CONTENT]) {\n" +
			"    bool newline = false, is_glued = lexer->lookahead == '(';\n    char word[32] = {0};\n    lexer->mark_end(lexer);\n" +
			"    if (is_glued) advance(lexer);\n    bool has_token = constructor_trivia(lexer, &newline);\n" +
			"    if (is_glued ? !has_token || !constructor_word(lexer, word, sizeof(word)) ||\n" +
			"                       (strcmp(word, \"val\") != 0 && strcmp(word, \"var\") != 0)\n" +
			"                 : lexer->lookahead == '.' || lexer->lookahead == ':' || lexer->lookahead == '<')\n      return false;\n" +
			"    lexer->result_symbol = ANNOTATION_NAME_END;\n    return true;\n  }\n" +
			"  if (valid_symbols[DELEGATE_START_HINT] && !valid_symbols[STRING_CONTENT]) {\n"
		],
		[
			"  if (valid_symbols[STRING_START] && scan_string_start(lexer, &scanner->strings)) {\n" +
			"    lexer->result_symbol = STRING_START;\n    return true;\n  }\n",
			"  if (valid_symbols[STRING_START]) {\n    bool has_prefix = lexer->lookahead == '$';\n" +
			"    if (scan_string_start(lexer, &scanner->strings)) {\n      lexer->result_symbol = STRING_START;\n" +
			"      return true;\n    }\n    if (has_prefix) return false;\n  }\n"
		],
		[
			"      if (first_identifier) { memcpy(first_word, word, sizeof(word)); first_identifier = false; }\n",
			"      if (first_identifier) { if (ascii) memcpy(first_word, word, sizeof(word)); first_identifier = false; }\n"
		],
		[
			"  if (valid_symbols[CALLABLE_REFERENCE_QUEST] && lexer->lookahead == '?') {\n",
			"  if (valid_symbols[CALLABLE_REFERENCE_QUEST] && !valid_symbols[STRING_CONTENT])\n" +
			"    while (lexer->lookahead == ' ' || lexer->lookahead == '\\t') skip(lexer);\n" +
			"  if (valid_symbols[CALLABLE_REFERENCE_QUEST] && lexer->lookahead == '?') {\n"
		],
		[
			"    while (lexer->lookahead == ' ' || lexer->lookahead == '\\t') skip(lexer);\n    if (lexer->lookahead == '?') {\n",
			"    bool newline = false;\n    if (!constructor_trivia(lexer, &newline)) return false;\n    if (lexer->lookahead == '?') {\n"
		]
	];
	for(const [Before, After] of Replacements) {
		if(Scanner.split(Before).length != 2) throw new Error("Kotlin scanner shape mismatch at " + Before);
		Scanner = Scanner.replace(Before, () => After);
	}
}

// 拡張した文法の出力
FileSystem.mkdirSync(Output, {recursive: true});
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
