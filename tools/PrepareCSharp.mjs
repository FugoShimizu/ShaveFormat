import {AssertGrammarShape} from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "UTF-8"));
// 規則の部品の生成
const Blank = {type: "BLANK"};
const Use = Name => ({type: "SYMBOL", name: Name});
const Text = Value => ({type: "STRING", value: Value});
const Choice = (...Members) => ({type: "CHOICE", members: Members});
const Sequence = (...Members) => ({type: "SEQ", members: Members});
const Optional = Rule => Choice(Rule, Blank);
const Repeat = Rule => ({type: "REPEAT", content: Rule});
const Field = (Name, Rule) => ({type: "FIELD", name: Name, content: Rule});
const Alias = (Rule, Name, IsNamed = true) => ({type: "ALIAS", content: Rule, named: IsNamed, value: Name});
// 動的な優先度を付けた規則の生成
const Prefer = (Value, Rule) => ({type: "PREC_DYNAMIC", value: Value, content: Rule});
// 全ての枝で括弧が対応する条件付前処理だけを読む規則の生成（本体を枝の中で開く形は，元の文法のエラーの回復に任せる）
const Balanced = Use("_balanced_branch");
const GuardConditional = Rule => Sequence(Balanced, Rule);
// 言語仕様が読みを定める綴りの優先度（元の文法の値と桁を分ける）
const DefinitePrec = 1000;

AssertGrammarShape(Grammar, {name: "c_sharp"}, "grammar");

// 配列の順位指定が続く場合に備え，位置パターンとタプル型の区別を丸括弧の後迄保留する（C# 11.2）
const TypePattern = Grammar.rules.type_pattern.content;
const TupleElement = Grammar.rules.tuple_element;

AssertGrammarShape(TypePattern, {type: "PREC_RIGHT", content: {type: "FIELD", name: "type"}}, "type_pattern");

AssertGrammarShape(
	TupleElement,
	{
		type: "SEQ",
		members: [{type: "FIELD", name: "type"}, {type: "FIELD", content: {type: "CHOICE", members: [{}, {type: "BLANK"}]}}]
	},
	"tuple_element"
);

Grammar.rules.tuple_element = {
	type: "CHOICE",
	members: [
		TypePattern,
		{
			type: "SEQ",
			members: [TupleElement.members[0], {...TupleElement.members[1], content: TupleElement.members[1].content.members[0]}]
		}
	]
};

// 問合せ式の文脈キーワードは，型変換の後の識別子より節と順序の指定を優先する（C# 12.23.2）
AssertGrammarShape(Grammar.rules._query_clause, {type: "CHOICE"}, "_query_clause");

AssertGrammarShape(
	Grammar.rules._ordering,
	{type: "SEQ", members: [Use("expression"), Optional({type: "CHOICE"})]},
	"_ordering"
);

Grammar.rules._query_clause = Prefer(DefinitePrec, Grammar.rules._query_clause);

const Direction = Grammar.rules._ordering.members[1].members;

Direction[0] = Prefer(DefinitePrec, Direction[0]);

// 指示の行を終える改行
const LineEnd = Use("_preproc_newline");
// 記号と指示の名前を１つのトークンとして読む規則の生成
const Directive = Name => Alias({type: "PATTERN", value: "#[ \\t]*" + Name}, "#" + Name, false);
// 元の文法は `#if`，`#endif` の行を任意の位置に置けるトークン，`#elif`，`#else` から `#endif` の前迄を１つのトークンとし，最初の枝だけを構文として読む
// 全ての枝を同じ構文で読む為，指示の行を任意の位置から外し，枝の本体を子に持つ規則を，本体の種類毎に置く
const DirectiveNames = ["region", "endregion", "line", "pragma", "nullable", "error", "warning", "define", "undef"];

AssertGrammarShape(
	Grammar.rules._preproc_directive,
	Choice(
		Sequence(
			Alias({type: "TOKEN", content: {type: "PREC", value: -1, content: Text("#")}}, "#", false),
			Choice(
				...DirectiveNames.map(Name => Use("preproc_" + Name)),
				...["ignored_directive", "preproc_if", "preproc_endif", "preproc_invalid"].map(Use)
			)
		),
		Sequence(Use("_skipped_text_hazard"), Use("_skipped_text_never"))
	),
	"_preproc_directive"
);

AssertGrammarShape(
	Grammar.extras.slice(1),
	["comment", "documentation_comment", "_preproc_directive", "preproc_else"].map(Use),
	"extras"
);

Grammar.extras.splice(2, 3, ...DirectiveNames.map(Name => Use("preproc_" + Name)), Use("ignored_directive"));

for(const Name of ["_preproc_directive", "preproc_endif", "preproc_invalid"]) delete Grammar.rules[Name];

for(const Name of [...DirectiveNames.map(Name => "preproc_" + Name), "ignored_directive"]) {
	const Parts = Grammar.rules[Name].members;
	const Word = Name === "ignored_directive" ? ":" : Name.slice("preproc_".length);
	AssertGrammarShape([Parts[0], Parts.at(-1)], [Text(Word), Use("_preproc_newline")], Name);
	Parts[0] = Word === ":" ? Text("#:") : Directive(Word);
}

// `#define`，`#undef` は記号を１つだけ取り，後に続く `//` は行末のコメントである
for(const Name of ["preproc_define", "preproc_undef"]) {
	AssertGrammarShape(Grammar.rules[Name].members[1], Use("preproc_arg"), Name + ".symbol");
	Grammar.rules[Name].members[1] = Alias(Use("identifier"), "preproc_arg");
}

// 条件の式の途中で終わる行は，C# の処理系と同じくエラーとする
AssertGrammarShape(Grammar.rules._preproc_expression.members[0], Use("_preproc_line_end"), "_preproc_expression.end");
Grammar.rules._preproc_expression.members.shift();

AssertGrammarShape(
	Grammar.rules.preproc_parenthesized_expression.members[2],
	Choice(Text(")"), Use("_preproc_line_end")),
	"preproc_parenthesized_expression.end"
);

Grammar.rules.preproc_parenthesized_expression.members[2] = Text(")");
// 枝の本体を持つ規則と同じ名前の外部トークンを，番号を保った儘，使わない名前へ替える
AssertGrammarShape(Grammar.externals[14], Use("preproc_else"), "externals.preproc_else");
Grammar.externals[14] = Use("_skipped_branch");

// 枝に置ける本体の種類毎に，条件付前処理の３つの規則を定義し，参照の規則を返す
const DefineConditional =
(Suffix, Body, Precedence = 0, {Start = Directive("if"), First = Body, Tail, NeedsElse = false} = {}) => {
	const [If, Elif, Else] =
	["preproc_if", "preproc_elif", "preproc_else"].map(Name => Suffix ? Alias(Use(Name + Suffix), Name) : Use(Name));
	const Next = Field("alternative", Choice(Else, Elif)), Alternative = NeedsElse ? Next : Optional(Next);
	// 構文の途中の区間では，後続のトークンを指示と同じ行に置けない
	const Condition = Field("condition", Use("_preproc_expression")), End = Tail ? [LineEnd] : [];
	const Branches = {
		preproc_if: [Start, Condition, LineEnd, First, Alternative, Directive("endif"), ...End],
		preproc_elif: [Directive("elif"), Condition, LineEnd, Body, Alternative],
		preproc_else: [Directive("else"), ...End, Body]
	};
	for(const [Name, Parts] of Object.entries(Branches)) {
		Grammar.rules[Name + Suffix] = {type: "PREC", value: Precedence, content: Sequence(...Parts)};
	}
	// 参照の規則の返戻
	return Tail?.length ? Sequence(If, ...Tail) : If;
};

// 文の並びの前の宣言 (`namespace Alpha;`) は，後に続く宣言を子に含まず，他の宣言と同じ並びに置く
AssertGrammarShape(
	Grammar.rules.file_scoped_namespace_declaration,
	Sequence(Text("namespace"), Field("name", Use("_name")), Text(";"), Repeat(Use("_top_level_item_no_statement"))),
	"file_scoped_namespace_declaration"
);

Grammar.rules.file_scoped_namespace_declaration.members.pop();

AssertGrammarShape(
	Grammar.rules.compilation_unit,
	Sequence(
		Optional(Use("shebang_directive")),
		Repeat(Use("_top_level_item")),
		Optional(Use("file_scoped_namespace_declaration"))
	),
	"compilation_unit"
);

Grammar.rules.compilation_unit.members.pop();
AssertGrammarShape(Grammar.rules._top_level_item_no_statement, {type: "CHOICE"}, "_top_level_item_no_statement");
AssertGrammarShape(Grammar.rules.declaration, {type: "CHOICE"}, "declaration");
AssertGrammarShape(Grammar.rules.statement, {type: "PREC", content: {type: "CHOICE"}}, "statement");

const TopLevelConditional =
DefineConditional("_in_top_level", Repeat(Choice(Use("_top_level_item_no_statement"), Use("statement"))));

Grammar.rules._top_level_item_no_statement.members.push(Use("file_scoped_namespace_declaration"), TopLevelConditional);
Grammar.rules.statement.content.members.push(TopLevelConditional);
Grammar.rules.declaration.members.push(DefineConditional("", Repeat(Use("declaration"))));
Grammar.rules.non_lvalue_expression.members.push(DefineConditional("_in_expression", Optional(Use("expression")), -2));

// 関数の本体が枝毎に違う形
AssertGrammarShape(
	Grammar.rules._function_body,
	Choice(Field("body", Use("block")), Sequence(Field("body", Use("arrow_expression_clause")), Text(";")), Text(";")),
	"_function_body"
);

Grammar.rules._plain_function_body = Grammar.rules._function_body;

Grammar.rules._function_body = Choice(
	Use("_plain_function_body"),
	DefineConditional(
		"_in_function_body",
		Optional(Sequence(Repeat(Use("type_parameter_constraints_clause")), Use("_plain_function_body")))
	)
);

// 条件式の偽の値と文の終わりが枝毎に違う戻値の文
AssertGrammarShape(Grammar.rules.return_statement.members[1], Use("_jump_statement_tail"), "return_statement");

Grammar.rules._conditional_ending_in_preproc = Sequence(
	Field("condition", Use("expression")),
	Text("?"),
	Field("consequence", Use("_conditional_consequence")),
	Text(":"),
	Field("alternative", DefineConditional("_in_statement_tail", Optional(Sequence(Use("expression"), Text(";")))))
);

Grammar.rules.return_statement.members[1] =
Choice(Use("_jump_statement_tail"), Alias(Use("_conditional_ending_in_preproc"), "conditional_expression"));

// 式の本体の値と宣言の終わりが枝毎に違う形 (`=>` の直後の `#if`) は，戻値の文と同じ枝で読む
Grammar.rules._arrow_ending_in_preproc = Sequence(Text("=>"), Alias(Use("preproc_if_in_statement_tail"), "preproc_if"));

const ConditionalArrow = Alias(Use("_arrow_ending_in_preproc"), "arrow_expression_clause");

Grammar.rules._plain_function_body.members.push(Field("body", ConditionalArrow));
Grammar.rules._plain_function_body.members[1].members[1] = Use("_expression_end");

for(const Name of ["property_declaration", "indexer_declaration"]) {
	const Bodies = Grammar.rules[Name].members.at(-1);
	AssertGrammarShape(Bodies.members[1], Sequence(Field("value", Use("arrow_expression_clause")), Text(";")), Name + ".value");
	Bodies.members.push(Field("value", ConditionalArrow));
	Bodies.members[1].members[1] = Use("_expression_end");
}

// `switch` の区分を枝に置く形
AssertGrammarShape(Grammar.rules.switch_body, Sequence(Text("{"), Repeat(Use("switch_section")), Text("}")), "switch_body");
Grammar.rules.switch_body.members[1] = Repeat(Use("_switch_item"));

// 枝の最後のラベルに続く文は，枝の外でも同じ区分に属する（C# 13.8.3）
const Sections = DefineConditional("_in_switch_sections", Repeat(Use("_switch_item")));

// 区分の無い枝だけの条件付前処理は，直前の区分の文として読む
Grammar.rules._switch_item = Choice(Use("switch_section"), Prefer(-1, Sequence(Sections, Repeat(Use("statement")))));
// 区分の後の `#if` は，区分の文と次の区分の何れも始める為，左結合で一方に決めずに並行して読む
AssertGrammarShape(Grammar.rules.switch_section, {type: "PREC_LEFT", value: 0, content: {type: "SEQ"}}, "switch_section");
Grammar.rules.switch_section = Grammar.rules.switch_section.content;
Grammar.conflicts.push(["switch_section"], ["_switch_item"]);
// `else` の節を枝に置く形は，条件の行の次が `else` 又はメンバのアクセスである `#if` だけを外部スキャナーが読んで，後に続く文の条件付前処理と分ける
AssertGrammarShape(Grammar.externals.at(-1), Use("_interpolation_format_text"), "externals.last");

const NoEnd = Use("_no_endif");

Grammar.externals.push(
	Use("_preproc_else_if_start"),
	Balanced,
	NoEnd,
	Use("_preproc_chain_start"),
	Use("_complete_branch"),
	Use("_preproc_chain_end")
);

Grammar.extras.push(NoEnd);

const ElseClause = Grammar.rules.if_statement.content.members[3].members[0];

AssertGrammarShape(ElseClause, Choice(Sequence(Text("else"), Field("alternative", Use("statement")))), "if_statement.else");

const ElseStart = Alias(Use("_preproc_else_if_start"), "#if", false);
const BranchStatements = Repeat(Use("statement"));
const BranchElse = Sequence(Text("else"), Use("statement"));

ElseClause.members.push(
	Sequence(
		DefineConditional(
			"_in_else",
			Sequence(Optional(BranchElse), BranchStatements),
			0,
			{Start: ElseStart, First: Sequence(BranchElse, BranchStatements)}
		),
		Optional(ElseClause.members[0])
	)
);

// 文の途中で枝が合流する時は，枝の中を同じ位置で切り，残りを条件区間の直後に１度だけ読む
const IfParts = Grammar.rules.if_statement.content.members;

AssertGrammarShape(
	IfParts.slice(0, 3),
	[Text("if"), Use("_parenthesized_condition"), Field("consequence", Use("statement"))],
	"if_statement.head"
);

// 前処理の条件と文の条件を同じ親の同じフィールドへ置かず，見出の括弧を式を囲む括弧とも区別する
const Header = [IfParts[0], Alias(IfParts[1], "condition_clause")];

// 埋込文には宣言文・ラベル付の文・文の並びを置けない（C# 附属書 A）
const Embedded = Choice(
	...Grammar.rules.statement.content.members.filter(
		Rule =>
		Rule.type === "SYMBOL" && !["labeled_statement", "local_declaration_statement", "local_function_statement"].includes(Rule.name)
	)
);

// 通常の真枝と条件区間内の真枝を同じ構文で読み，`else` の直後を見て合流位置を決める
IfParts[2].content = Choice(Embedded, TopLevelConditional);

const Consequence = Field("consequence", Embedded);
const AlternativeBody = Field("alternative", Embedded);
const MoreHeaders = Repeat(Use("_embedded_header"));
const ElseHeader = Sequence(Text("else"), MoreHeaders);

ElseClause.members.push(
	DefineConditional(
		"_in_else_header",
		Optional(ElseHeader),
		0,
		{Start: ElseStart, First: ElseHeader, Tail: ElseClause.members[0].members.slice(1)}
	)
);

Grammar.rules.if_statement.content = Choice(
	Grammar.rules.if_statement.content,
	DefineConditional(
		"_in_if_header",
		MoreHeaders,
		0,
		{
			First: Sequence(Choice(Use("_if_header"), Alias(Use("preproc_if_in_if_header"), "preproc_if")), MoreHeaders),
			Tail: [Consequence, Optional(Sequence(Text("else"), AlternativeBody))]
		}
	),
	DefineConditional("_in_if_alternative", Sequence(...Header, Consequence, Text("else")), 0, {Tail: [AlternativeBody]})
);

// 属性の並びの条件付前処理の各枝に，複数の属性の並びとネストした条件付前処理 (`#if A [X] #if B [Y] #endif #endif`) を置ける様にする
const AttributeList = Use("attribute_list");

Grammar.rules._attribute_list = Choice(AttributeList, Use("preproc_if_in_attribute_list"));
DefineConditional("_in_attribute_list", Repeat(Use("_attribute_list")), -1);

// 宣言とラムダの見出で，枝毎に修飾子の並びを選ぶ
const ModifierBranch =
DefineConditional("_in_modifiers", {type: "REPEAT1", content: Use("_declaration_modifier")}, -1, {Tail: []});

Grammar.rules._declaration_modifier = Choice(Use("modifier"), ModifierBranch);

// 属性と修飾子の繰返を，条件付前処理を含む並びへ置き換える
const ReplacePrefixes = Rule => {
	// 規則の部品でない値の場合の終了
	if(Rule === null || typeof Rule !== "object") return;
	if(Rule.type === "REPEAT") {
		if(Rule.content.name === AttributeList.name) Rule.content = Use("_attribute_list");
		else if(Rule.content.name === "modifier") Rule.content = Use("_declaration_modifier");
	}
	for(const Part of Object.values(Rule)) ReplacePrefixes(Part);
	// 終了
	return;
};

ReplacePrefixes(Grammar.rules);

Grammar.conflicts.push(
	["_lambda_expression_init", "anonymous_method_expression", "_declaration_modifier"],
	["modifier", "_header_in_unsafe_statement_header"]
);

for(
	const Prefix of [Grammar.rules._lambda_expression_init.content.members[1], Grammar.rules.anonymous_method_expression.members[0]]
) {
	AssertGrammarShape(Prefix, {type: "REPEAT", content: {type: "PREC", content: {value: "modifier"}}}, "lambda.modifier");
	Prefix.content = Choice(Prefix.content, ModifierBranch);
}

// 直前の要素に続くカンマと要素の組を，空の枝とネストした枝を含めて読む
const AdditionalItems = (Suffix, Next) => {
	const Branch = Alias(Use("preproc_if" + Suffix), "preproc_if"), More = Repeat(Choice(Next, Branch));
	DefineConditional(Suffix, More, 0, {Tail: []});
	// 枝の後のカンマも並びの続きとする
	return Sequence(Branch, More);
};

// 要素間のカンマを枝の内外の何方にも置ける並びを作る
const ConditionalList = (Items, Item, Guard = Rule => Rule) => {
	const Comma = Text(",");
	const Branch = DefineConditional("_in" + Items, Sequence(Optional(Comma), Optional(Use(Items))), -2, {Tail: []});
	// 枝の末尾のカンマは，枝の後の要素を区切る事も有る
	const Last = Sequence(Item, Repeat(Guard(Branch))), Separated = Sequence(Last, Comma);
	const Group = Choice(Separated, Sequence(Branch, Optional(Comma)));
	Grammar.rules[Items] = Choice(Sequence({type: "REPEAT1", content: Group}, Optional(Last)), Last);
	// 並びと其の部品の返戻
	return {Branch, Last, Separated};
};

const ListBody = (Items, Item, Trailing = false) => {
	const {Branch, Last, Separated} = ConditionalList(Items, Item), Comma = Text(",");
	// 末尾の区切を許す並びの返戻
	if(Trailing) return Use(Items);
	// 最後の要素又は枝を必須とする
	return Sequence(Repeat(Separated), Choice(Last, Sequence(Branch, Optional(Comma), Optional(Use(Items)))));
};

// 初期化子・集合式の要素の並びの要素の間に，要素とカンマを包む条件付前処理を置ける様にする
for(const [Element, Items] of [["expression", "_initializer_items"], ["collection_element", "_collection_items"]]) {
	const Separated = Sequence(Use(Element), Text(","));
	AssertGrammarShape(
		Grammar.rules[Items],
		Choice(Sequence({type: "REPEAT1", content: Separated}, Optional(Use(Element))), Use(Element)),
		Items
	);
	ConditionalList(Items, Use(Element));
}

// 列挙子・`switch` 式の腕・実引数・属性の実引数の並びは，枝の外の，条件付前処理の後のカンマも読む
const ListBranches = [
	["enum_member_declaration", "enum_member_declaration_list", "_enum_members"],
	["switch_expression_arm", "_switch_expression_body", "_switch_expression_arms"],
	["argument", "argument_list", "_arguments"],
	["attribute_argument", "attribute_argument_list", "_attribute_arguments"]
];

for(const [Element, List, Items] of ListBranches) {
	const Item = Use(Element);
	const Comma = Text(",");
	const Body = Grammar.rules[List].type === "PREC" ? Grammar.rules[List].content : Grammar.rules[List];
	AssertGrammarShape(Body, {type: "SEQ"}, List);
	AssertGrammarShape(Body.members[1], Optional(Sequence(Item, Repeat(Sequence(Comma, Item)))), List + ".items");
	const Trailing = Body.members.length === 4;
	if(Trailing) AssertGrammarShape(Body.members[2], Optional(Comma), List + ".comma");
	Body.members.splice(1, Trailing ? 2 : 1, Optional(ListBody(Items, Item, Trailing)));
}

// 見出の制約は節の並びとして枝の内外で読む
const Constraint = Use("type_parameter_constraints_clause");
const Constraints = Repeat(Choice(Constraint, Alias(Use("preproc_if_in_constraints"), "preproc_if")));

DefineConditional("_in_constraints", Constraints, 0, {Tail: []});

// 空の枝では，制約に続く本体が枝の中か外かを未確定とする
for(const Branch of ["preproc_elif_in", "preproc_if_in"]) {
	Grammar.conflicts.push([Branch + "_function_body", Branch + "_constraints"]);
}

for(const Name of ["_method_body", "delegate_declaration", "local_function_statement"]) {
	const Parts = Grammar.rules[Name].members;
	const Index = Parts.length - 2;
	AssertGrammarShape(Parts[Index], Repeat(Constraint), Name);
	Parts[Index] = Constraints;
}

// 型の見出では最外の枝で全体を調べ，内側は通常の制約の並びとして読む
const TypeConstraints = Repeat(Choice(Constraint, GuardConditional(Alias(Use("preproc_if_in_constraints"), "preproc_if"))));

// 基底と制約の何方に続く枝かを中身で区別する（`base_list` は元の文法で指定済）
Grammar.conflicts.push(["record_base"]);

// コロンに続く並びは，先頭の要素からカンマを含めて枝で選べる
const HeaderList = (Name, List, Owner = Name) => {
	const [Item, Rest] = List.members;
	AssertGrammarShape(Rest, Repeat(Sequence(Text(","), Item)), Name);
	// 後続の枝は並びの続きと次の節の何方も開始し得る
	const Items = "_" + Name + "_items", {Branch, Last, Separated} = ConditionalList(Items, Item, GuardConditional);
	const Prefix = Items + "_prefix", Delimited = DefineConditional("_in" + Prefix, Repeat(Use(Prefix)), -2, {Tail: []});
	// 後続の要素が在る時は，枝全体の後か，各枝の末尾にカンマが要る
	Grammar.rules[Prefix] = Choice(Separated, Sequence(Branch, Text(",")), Delimited);
	Grammar.conflicts.push([Items, Prefix], [Owner, Prefix]);
	for(const Kind of ["preproc_elif_in", "preproc_else_in", "preproc_if_in"]) {
		Grammar.conflicts.push([Kind + Items, Kind + Prefix]);
	}
	// 最後の要素又は枝を含む並びの返戻
	return Sequence(Repeat(Use(Prefix)), Choice(Last, Branch));
};

for(const Name of ["base_list", "record_base"]) {
	const Rule = Grammar.rules[Name];
	const Parts = (Rule.type === "CHOICE" ? Rule.members[0] : Rule).members;
	Parts[1] = HeaderList(Name, Parts[1]);
}

const Clause = Grammar.rules.type_parameter_constraints_clause.members;

Grammar.conflicts.push(["type_parameter_constraints_clause"]);
Clause[3] = HeaderList("type_parameter_constraint", Clause[3], "type_parameter_constraints_clause");

// 基底の並びは制約の前に１度だけ置ける
for(const Kind of ["class", "interface", "record", "struct"]) {
	const Name = "_" + Kind + "_declaration_initializer";
	const Parts = Grammar.rules[Name].members;
	const Base = Kind === "record" ? Alias(Use("record_base"), "base_list") : Use("base_list");
	AssertGrammarShape(Parts.at(-1), Repeat(Constraint), Name);
	if(Parts.at(-2).type === "REPEAT") {
		const Lists = Parts.at(-2).content.members;
		if(Kind !== "record") {
			AssertGrammarShape(Lists.at(-1), Base, Name);
			Lists.pop();
		}
		Parts.splice(-1, 0, Optional(Base));
	}
	AssertGrammarShape(Parts.at(-2), Optional(Base), Name);
	const Suffix = "_in_" + (Base.name ?? Base.content.name) + "_header";
	const Header = Alias(Use("preproc_if" + Suffix), "preproc_if");
	// 基底を含まない枝は制約の並びとして優先する
	DefineConditional(Suffix, Sequence(Optional(Choice(Base, Header)), Constraints), -1, {Tail: []});
	Parts.splice(-2, 2, Optional(Choice(Base, GuardConditional(Header))), TypeConstraints);
}

// 列挙型は基底だけを選び，制約の節を取らない
const EnumBase = Grammar.rules._enum_declaration_initializer.members.at(-1);

AssertGrammarShape(EnumBase, Optional(Use("base_list")), "_enum_declaration_initializer");

const EnumBranch = Alias(Use("preproc_if_in_enum_base"), "preproc_if");

DefineConditional("_in_enum_base", Optional(Choice(Use("base_list"), EnumBranch)), 0, {Tail: []});
EnumBase.members.push(GuardConditional(EnumBranch));

// ラムダと宣言の丸括弧，インデクサーの角括弧に共通の仮引数の並び
const Parameter = Choice(Use("parameter"), Use("_parameter_array"));
// 仮引数の並びでは，先頭と末尾に余分なカンマを置けない
const ParameterGroup = DefineConditional("_in_parameters", Optional(Use("_branch_parameters")), 0, {Tail: []});
// 可変長仮引数の名前と型を，枝の見出のフィールドから分ける
const BranchParameter = Choice(Use("parameter"), Alias(Use("_parameter_array"), "parameter"));
const Entry = Choice(Parameter, GuardConditional(ParameterGroup));
const Before = Alias(Use("preproc_if_before_parameters"), "preproc_if");
const Prefix = Repeat(Choice(Sequence(Entry, Text(",")), GuardConditional(Before)));
const Nested = Repeat(Choice(Sequence(Choice(BranchParameter, ParameterGroup), Text(",")), Before));

// 空の枝だけなら仮引数の並び全体の読みを優先する
DefineConditional("_before_parameters", Nested, -2, {Tail: []});

const MoreParameters = Optional(AdditionalItems("_after_parameters", Sequence(Text(","), BranchParameter)));

Grammar.rules._parameters = Sequence(Prefix, Entry, MoreParameters);
Grammar.rules._branch_parameters = Sequence(Nested, Choice(BranchParameter, ParameterGroup), MoreParameters);

const Parameters = Use("_parameters");

for(const Name of ["bracketed_parameter_list", "parameter_list"]) {
	const Parts = Grammar.rules[Name].members;
	AssertGrammarShape(Parts[1], Optional(Sequence(Parameter, Repeat(Sequence(Text(","), Parameter)))), Name);
	Parts[1] = Optional(Parameters);
}

// 型引数を省いた開いた型のカンマは元の規則で読む
for(
	const [List, Parts, Item] of [
		["type_argument_list", Grammar.rules.type_argument_list.members[1].members, Use("type")],
		["type_parameter_list", Grammar.rules.type_parameter_list.members, Use("type_parameter")]
	]
) {
	AssertGrammarShape(Parts[1], Sequence(Item, Repeat(Sequence(Text(","), Item))), List);
	Parts[1] = ListBody("_" + List.slice(0, -5) + "s", Item);
}

// 枝を読む迄，型仮引数と型引数の両方の読みを保つ
for(const Branch of ["preproc_elif_in", "preproc_else_in", "preproc_if_in"]) {
	Grammar.conflicts.push([Branch + "_arguments", Branch + "_attribute_arguments"]);
	Grammar.conflicts.push([Branch + "_type_parameters", Branch + "_type_arguments"]);
}

// `///` の行も，１行を１つのコメントとして読む
const CommentForms = Grammar.rules.comment.content.members;
const CommentLine = {type: "PATTERN", value: "[^\\n\\r\\u0085\\u2028\\u2029]*"};

AssertGrammarShape(
	CommentForms.slice(0, 2),
	[
		Sequence(Text("//"), Optional(Sequence({type: "PATTERN", value: "[^/\\n\\r\\u0085\\u2028\\u2029]"}, CommentLine))),
		Sequence(Text("////"), CommentLine)
	],
	"comment"
);

CommentForms.splice(0, 2, Sequence(Text("//"), CommentLine));
delete Grammar.rules.documentation_comment;

// 逐語的文字列は，中の引用符と改行を含めて１つのトークンとする
AssertGrammarShape(
	Grammar.rules.verbatim_string_literal,
	{type: "SEQ", members: [Text("@\""), {type: "REPEAT"}, {type: "IMMEDIATE_TOKEN", content: Text("\"")}, {}]},
	"verbatim_string_literal"
);

AssertGrammarShape(
	Grammar.rules.string_literal_encoding,
	{type: "IMMEDIATE_TOKEN", content: {type: "PATTERN"}},
	"string_literal_encoding"
);

Grammar.rules.verbatim_string_literal = {
	type: "TOKEN",
	content: Sequence(
		Text("@\""),
		Repeat(Choice({type: "PATTERN", value: "[^\"]"}, Text("\"\""))),
		Text("\""),
		Optional(Grammar.rules.string_literal_encoding.content)
	)
};

// 元の文法は `null` 条件のアクセスの後の鎖の全体を子に含める
// 鎖の後続の演算を，他のアクセスの鎖と同じく，`null` 条件のアクセスを左端に置く演算として読む
const [MemberAccess, ElementAccess] = Grammar.rules.conditional_access_expression.members;

AssertGrammarShape(
	MemberAccess,
	{
		type: "SEQ",
		members: [
			{type: "PREC", content: {members: [Field("condition", Use("expression")), {type: "ALIAS"}]}},
			{content: Use("_conditional_binding")}
		]
	},
	"conditional_access_expression.member"
);

AssertGrammarShape(
	ElementAccess,
	{
		type: "SEQ",
		members:
		[{type: "PREC", content: Sequence(Field("condition", Use("expression")), Text("?"))}, {content: Use("_conditional_binding")}]
	},
	"conditional_access_expression.element"
);

MemberAccess.members[1].content = Use("member_binding_expression");
ElementAccess.members[1].content = Alias(Use("bracketed_argument_list"), "element_binding_expression");

const IsBinding = Name => Name.startsWith("_conditional_binding");

for(const Name of Object.keys(Grammar.rules).filter(IsBinding)) delete Grammar.rules[Name];

Grammar.conflicts = Grammar.conflicts.filter(Names => !Names.some(IsBinding));

// 受手は一次式に限り，型検査等の弱い式を受手へ吸収しない（C# 言語仕様 12.8.8 と 12.8.13）
for(const {members: [Access]} of [MemberAccess, ElementAccess]) {
	Access.content.members[0].content = Use("_conditional_access_receiver");
}

// 受手に置ける式の選択
Grammar.rules._conditional_access_receiver = Choice(
	Text("base"),
	Text("this"),
	...[
		"_simple_name",
		"anonymous_object_creation_expression",
		"array_creation_expression",
		"checked_expression",
		"collection_expression",
		"conditional_access_expression",
		"default_expression",
		"element_access_expression",
		"implicit_array_creation_expression",
		"implicit_object_creation_expression",
		"interpolated_string_expression",
		"invocation_expression",
		"literal",
		"member_access_expression",
		"object_creation_expression",
		"parenthesized_expression",
		"postfix_unary_expression",
		"refvalue_expression",
		"sizeof_expression",
		"tuple_expression",
		"typeof_expression"
	].map(Use),
	Alias(Use("_parenthesized_lvalue_expression"), "parenthesized_expression")
);

Grammar.conflicts.push(
	["_name", "lvalue_expression", "_conditional_access_receiver"],
	["lvalue_expression", "_conditional_access_receiver"],
	["non_lvalue_expression", "_conditional_access_receiver"],
	["non_lvalue_expression", "lvalue_expression", "_conditional_access_receiver"]
);

// 元の文法は，分解に依る変数の宣言 (`var (a, b) = c;`) を代入の式とする
// 宣言の文・`for` の初期化・`foreach` の変数を，１つの名前の宣言と同じ形で読み，変数の名前の位置に名前の組を置く
const Deconstructed = Alias(Use("_var_deconstruction_assignment"), "assignment_expression");
const DeconstructedVariables = Alias(Use("_var_deconstruction_declaration"), "variable_declaration");
const NameTuple = Use("tuple_pattern");
const InferredType = Field("type", Use("implicit_type"));

AssertGrammarShape(
	Grammar.rules._var_deconstruction_assignment,
	Prefer(
		3,
		Sequence(
			Field("left", Alias(Use("_var_deconstruction"), "declaration_expression")),
			Field("operator", Text("=")),
			Field("right", Use("expression"))
		)
	),
	"_var_deconstruction_assignment"
);

AssertGrammarShape(Grammar.rules._var_deconstruction.members[0], InferredType, "_var_deconstruction.type");
delete Grammar.rules._var_deconstruction_assignment;

const TupledName = Choice(Field("name", Use("identifier")), Use("discard"), NameTuple);

Object.assign(
	Grammar.rules,
	{
		tuple_pattern: Sequence(Text("("), TupledName, Repeat(Sequence(Text(","), TupledName)), Text(")")),
		_var_deconstruction_declarator: Sequence(NameTuple, Text("="), Use("expression")),
		_var_deconstruction_declaration:
		Prefer(3, Sequence(InferredType, Alias(Use("_var_deconstruction_declarator"), "variable_declarator")))
	}
);

const StatementForms = Grammar.rules.expression_statement.members[0].members;

AssertGrammarShape(StatementForms[2], Deconstructed, "expression_statement.deconstruction");
StatementForms.splice(2, 1);

AssertGrammarShape(
	Grammar.rules.local_declaration_statement.members[3],
	Use("variable_declaration"),
	"local_declaration_statement"
);

Grammar.rules.local_declaration_statement.members[3] = Choice(Use("variable_declaration"), DeconstructedVariables);

const ForInitializers = Grammar.rules._for_statement_initializer.members;

AssertGrammarShape(ForInitializers.slice(0, 2), [Use("variable_declaration"), Deconstructed], "_for_statement_initializer");
// 積の式は文の式でない為，宣言とも読める初期化 (`for(A* b = c;;)`) は宣言と読む（C# 言語仕様 13.9.4）
ForInitializers.splice(0, 2, Prefer(DefinitePrec, Use("variable_declaration")), DeconstructedVariables);

AssertGrammarShape(
	Grammar.rules._foreach_target.members[1],
	Field("left", Prefer(2, Alias(Use("_var_deconstruction"), "declaration_expression"))),
	"_foreach_target"
);

Grammar.rules._foreach_target.members[1] = Prefer(2, Sequence(InferredType, Field("left", NameTuple)));
Grammar.conflicts.push(["type", "_var_deconstruction_declaration"], ["type", "_foreach_target"]);

// async の名前とラムダ・ローカル関数の修飾子は，仮引数の後迄区別出来ない
const AsyncName = Grammar.rules.lvalue_expression.members[0];
const Modifiers = Grammar.rules.modifier.members[2].content.members;

AssertGrammarShape(AsyncName, {type: "PREC", value: -2, content: Alias(Text("async"), "identifier")}, "lvalue_expression");
AssertGrammarShape(Modifiers[1], Text("async"), "modifier.async");
AsyncName.value = -1;

// 式で名前として読む位置だけで型引数を許し，宣言名のトークンの選択は変えない
const GenericName = Grammar.rules.generic_name;

AssertGrammarShape(GenericName.content, Sequence(Use("identifier"), Use("type_argument_list")), "generic_name");

// 比較の左辺への還元と型引数の読取を同じ優先度で残す
Grammar.rules._async_generic_name =
{...GenericName, content: {...AsyncName, content: Sequence(AsyncName.content, Use("type_argument_list"))}};

Grammar.rules.lvalue_expression.members.push(Alias(Use("_async_generic_name"), "generic_name"));
Grammar.conflicts.push(["_async_generic_name", "lvalue_expression"]);
Modifiers[1] = {type: "PREC", value: AsyncName.value, content: Modifiers[1]};

Grammar.conflicts.push(
	["lvalue_expression", "_lambda_expression_init", "anonymous_method_expression"],
	["modifier", "_lambda_expression_init"],
	["modifier", "_lambda_expression_init", "anonymous_method_expression"],
	["modifier", "lvalue_expression"],
	["modifier", "lvalue_expression", "_lambda_expression_init", "anonymous_method_expression"]
);

// 型検査より強い全ての式を，関係パターンの被演算子と定数パターンに置く（C# 言語仕様 11.2.3）
// 二項演算と範囲は，両端を限った複製で受ける
const WeakOperands = new Set(
	[
		"as_expression",
		"assignment_expression",
		"binary_expression",
		"conditional_expression",
		"is_expression",
		"is_pattern_expression",
		"lambda_expression",
		"query_expression",
		"range_expression",
		"throw_expression"
	]
);

const TightBinary = Alias(Use("_pattern_tight_binary_expression"), "binary_expression");
const Operands = [TightBinary, Alias(Use("_pattern_range_expression"), "range_expression")];

// 式の選択肢の展開と，被演算子への追加
const AddOperand = Member => {
	const Inner = Member.type.startsWith("PREC") ? Member.content : Member, Name = Inner.value ?? Inner.name;
	if(["_expression_statement_expression", "lvalue_expression"].includes(Name)) for(const Nested of Grammar.rules[Name].members) {
		AddOperand(Nested);
	} else if(!WeakOperands.has(Name) && !Operands.some(Operand => JSON.stringify(Operand) === JSON.stringify(Inner))) {
		Operands.push(Inner);
	}
	// 終了
	return;
};

for(const Member of [...Grammar.rules.non_lvalue_expression.members, Use("lvalue_expression")]) AddOperand(Member);

Grammar.rules._relational_operand = Choice(...Operands);
// パターンの中の型検査より強い二項演算と範囲の両端は，任意の式でなく，型検査より弱い式を含まない被演算子を読む（C# 言語仕様 12.4.2）
// 右端に任意の式を受けると，名前がラムダの戻値の型とも読め，末尾の `;` を欠く文 (`return e is not 1 + A`) のエラーの回復が，候補の数の上限に当たって文の終わりへ届かない
Grammar.rules._pattern_tight_binary_expression = structuredClone(Grammar.rules._tight_binary_expression);

for(const Operation of Grammar.rules._pattern_tight_binary_expression.members) {
	const [Left,, Right] = Operation.content.members;
	AssertGrammarShape(
		[Left, Right],
		[Field("left", Use("expression")), Field("right", Use("expression"))],
		"_tight_binary_expression.operands"
	);
	for(const Side of [Left, Right]) Side.content = Use("_relational_operand");
}

AssertGrammarShape(
	Grammar.rules.range_expression.members[0].content,
	Sequence(Use("expression"), Use("_range_tail")),
	"range_expression.operands"
);

AssertGrammarShape(Grammar.rules._range_tail.content, Sequence(Text(".."), Choice(Use("expression"), Blank)), "_range_tail");
Grammar.rules._pattern_range_tail = structuredClone(Grammar.rules._range_tail);
Grammar.rules._pattern_range_tail.content.members[1].members[0] = Use("_relational_operand");
Grammar.rules._pattern_range_expression = structuredClone(Grammar.rules.range_expression);

const [BoundedRange, OpenRange] = Grammar.rules._pattern_range_expression.members;

AssertGrammarShape(OpenRange.content.content, Use("_range_tail"), "range_expression.open");
BoundedRange.content.members = [Use("_relational_operand"), Use("_pattern_range_tail")];
OpenRange.content.content = Use("_pattern_range_tail");

for(const Relation of Grammar.rules.relational_pattern.content.members) {
	AssertGrammarShape(Relation.members[1], Use("expression"), "relational_pattern.operand");
	Relation.members[1] = Use("_relational_operand");
}

// 被演算子の先頭が，式・名前・`null` 条件のアクセスの受手・定数パターンの何れかを，次のトークン迄保持
Grammar.conflicts.push(
	["_name", "_relational_operand"],
	["lvalue_expression", "_relational_operand"],
	["non_lvalue_expression", "_relational_operand"],
	["_name", "lvalue_expression", "_relational_operand"],
	["non_lvalue_expression", "lvalue_expression", "_relational_operand"],
	["lvalue_expression", "_conditional_access_receiver", "_relational_operand"],
	["non_lvalue_expression", "_conditional_access_receiver", "_relational_operand"],
	["_name", "lvalue_expression", "_conditional_access_receiver", "_relational_operand"],
	["non_lvalue_expression", "lvalue_expression", "_conditional_access_receiver", "_relational_operand"],
	["constant_pattern", "lvalue_expression", "_conditional_access_receiver"],
	["constant_pattern", "non_lvalue_expression", "_conditional_access_receiver"],
	["_name", "constant_pattern", "lvalue_expression", "_conditional_access_receiver"],
	["constant_pattern", "non_lvalue_expression", "lvalue_expression", "_conditional_access_receiver"],
	["constant_pattern", "_relational_operand"],
	["constant_pattern", "lvalue_expression", "_relational_operand"],
	["constant_pattern", "non_lvalue_expression", "_relational_operand"],
	["_name", "constant_pattern", "lvalue_expression", "_relational_operand"],
	["constant_pattern", "non_lvalue_expression", "lvalue_expression", "_relational_operand"]
);

// パターンの位置の式の終わりが，パターン・囲みの中の式・並びの要素の何れかを，次のトークン迄保持
Grammar.conflicts.push(
	["_case_expression", "constant_pattern"],
	["constant_pattern", "_enclosed_constant_pattern"],
	["constant_pattern", "_initializer_items"],
	["_range_tail", "_pattern_range_tail"],
	["argument", "constant_pattern", "expression_element", "_enclosed_constant_pattern"],
	["expression", "parenthesized_expression"],
	["expression", "_parenthesized_lvalue_expression"]
);

// 定数パターンの名前は，被演算子と任意の式の読みも受ける為，名前だけの元の文法の競合が要らない
const NameConflict = Grammar.conflicts.findIndex(Names => Names.join() === "constant_pattern,_name");

if(NameConflict < 0) throw new Error("C# grammar shape mismatch at conflicts.constant_pattern");

Grammar.conflicts.splice(NameConflict, 1);

// 定数パターンには，他のパターンと同じ記号で始まる式を置かない
const PatternForms =
new Set(["collection_expression", "element_binding_expression", "initializer_expression", "tuple_expression"]);

// 名前に続けて書け，型だけの検査の読みより優先する演算
const Continuations = new Set(["element_access_expression", "range_expression", "switch_expression", "with_expression"]);
// 名前の呼出の規則と，代入の左辺に置ける式だけを囲む括弧は，別の規則が受ける
const LeftNames = new Set(["_parenthesized_lvalue_expression", "invocation_expression"]);
const Constants = Grammar.rules.constant_pattern.members;

AssertGrammarShape(
	Constants[0],
	Prefer(-1, Alias(Use("_loose_binary_expression"), "binary_expression")),
	"constant_pattern.loose"
);

AssertGrammarShape(
	Constants[1],
	Prefer(5, Alias(Use("_tight_binary_expression"), "binary_expression")),
	"constant_pattern.tight"
);

AssertGrammarShape(Constants[6], {type: "PREC_DYNAMIC", value: 2, content: {type: "CHOICE"}}, "constant_pattern.forms");
AssertGrammarShape(Constants[7], Use("tuple_expression"), "constant_pattern.tuple");
Constants.pop();
// 型検査より弱い演算 (`e is (A) < b`) は，型検査の外で結合出来ない位置 (`case A | B when c:`) だけ定数パターンに含める
Constants[0].value = -DefinitePrec * 30;
Constants[1] = Prefer(5, TightBinary);

const NameInvocation = Constants[4];

AssertGrammarShape(
	NameInvocation,
	Prefer(50, Alias(Use("_name_invocation_pattern"), "invocation_expression")),
	"constant_pattern.invocation"
);

AssertGrammarShape(Grammar.rules.generic_name, {type: "PREC_DYNAMIC", value: 19}, "generic_name");
// 名前の呼出は，位置のパターンより優先するが，実引数の中の型引数の読み (`e is A((B<C> d), 1)`) は比較の連なりより先に選ぶ為，型引数の優先より小さくする（C# 言語仕様 6.2.5）
NameInvocation.value = 10;
// 他の弱い式も最後の候補として受け，壊れた式 (`case A or B.+:`) のエラーの回復が，式の途中から `:` の前へ戻れる様にする
Constants.push(Prefer(-DefinitePrec * 32, Use("expression")));
// コレクション式・組とも読める囲みの中のパターン (`e is [1 | 2, 3] || b`, `e is (1 | 2, 3) || b`) は弱い演算も含める為，優先を括弧のパターンの次に留め，囲みを式と読んで外の弱い演算へ含める読みより先に選ぶ
Grammar.rules._enclosed_constant_pattern = Prefer(-DefinitePrec / 5, Use("expression"));

const EnclosedConstant = Alias(Use("_enclosed_constant_pattern"), "constant_pattern");
const ListItems = Grammar.rules._list_pattern_body.members[1].members[0].members[0];
const ListItem = Choice(Use("pattern"), Use("slice_pattern"));

AssertGrammarShape(ListItems, Sequence(ListItem, Repeat(Sequence(Text(","), ListItem))), "_list_pattern_body");

// 要素の先頭の `..` は，範囲の式 (`[..(a)]`) でなくスライスの始まりと読む（C# 言語仕様 11.2）
const EnclosedItem = Choice(ListItem.members[0], Prefer(DefinitePrec, ListItem.members[1]), EnclosedConstant);

ListItems.members = [EnclosedItem, Repeat(Sequence(Text(","), EnclosedItem))];

const {value: SubpatternPrec, content: SubpatternBody} = Grammar.rules.subpattern;

AssertGrammarShape(SubpatternBody, {type: "PREC_RIGHT", content: {members: [{}, Use("pattern")]}}, "subpattern");

// 部分パターンの名前は，後で限る選択肢を共に使う
Grammar.rules._enclosed_subpattern =
Prefer(SubpatternPrec, {...SubpatternBody, content: Sequence(SubpatternBody.content.members[0], EnclosedConstant)});

const Subpattern = Use("subpattern");
const Positions = Grammar.rules.positional_pattern_clause.content;

AssertGrammarShape(
	Positions,
	Sequence(Text("("), Optional(Optional(Sequence(Subpattern, Repeat(Sequence(Text(","), Subpattern))))), Text(")")),
	"positional_pattern_clause"
);

const EnclosedSubpattern = Choice(Subpattern, Alias(Use("_enclosed_subpattern"), "subpattern"));

// 配列の順位指定が続かない並び (`(int, int)`) は，タプル型でなく位置パターンと読む（C# 言語仕様 11.2.5）
Grammar.rules._following_subpattern = Prefer(-2 * SubpatternPrec, Sequence(Text(","), EnclosedSubpattern));

Positions.members[1] =
Optional(Choice(Subpattern, Sequence(EnclosedSubpattern, {type: "REPEAT1", content: Use("_following_subpattern")})));

const PlainConstants = Constants[6].content.members;

const ConstantKeys =
new Set([...Constants, ...PlainConstants].map(Rule => JSON.stringify(Rule.type === "PREC_DYNAMIC" ? Rule.content : Rule)));

for(const Operand of Operands) {
	const Name = Operand.value ?? Operand.name;
	if(PatternForms.has(Name) || LeftNames.has(Operand.content?.name ?? Name) || ConstantKeys.has(JSON.stringify(Operand))) {
		continue;
	}
	if(Continuations.has(Name)) Constants.push(Prefer(5, Operand));
	else PlainConstants.push(Operand);
}

// 型検査の結果を型検査より強い演算の左端に置く読みを，ピリオドと同じく，完了しない規則で断つ
const TestTail = Grammar.rules.is_pattern_expression.members[1].content.members[2];

AssertGrammarShape(
	TestTail,
	{type: "PREC", content: Sequence(Field("pattern", Use("pattern")), Text("."))},
	"is_pattern_expression.tail"
);

const TightOperators = Grammar.rules._tight_binary_expression.members.map(Rule => Rule.content.members[1].content.value);

TestTail.content.members[1] =
Choice(...[".", "->", ...TightOperators, "..", "switch", "with", "[", "(", "!", "++", "--"].map(Text));

// 定数パターンの呼出の受手に，後置の演算と，鎖の左端へ戻した `null` 条件のアクセスを加える
const InvocationTarget = Grammar.rules._complex_invocation_expression.content.members[0];

AssertGrammarShape(
	InvocationTarget,
	{type: "FIELD", name: "function", content: {type: "CHOICE"}},
	"_complex_invocation_expression"
);

InvocationTarget.content.members.push(Use("conditional_access_expression"), Use("postfix_unary_expression"));

// スライスの始まりを範囲の式と同じ優先度で還元し，後続のパターンを読み終える迄両方の読みを残す
const [, FilledSlice] = Grammar.rules.slice_pattern.members;

AssertGrammarShape(FilledSlice.content, Sequence(Text(".."), Use("pattern")), "slice_pattern");
Grammar.rules._slice_start = {type: "PREC", value: Grammar.rules._range_tail.value, content: Text("..")};

Grammar.conflicts.push(
	["spread_element", "_range_tail", "_pattern_range_tail", "_slice_start"],
	["_range_tail", "_slice_start"],
	["_range_tail", "_pattern_range_tail", "_slice_start"]
);

FilledSlice.content.members[0] = Use("_slice_start");
// パターンの後の `when` (`case (T) when (b):`) は，型変換の被演算子の名前でなく条件の節の始まりと読む（C# 言語仕様 13.8.3）
AssertGrammarShape(Grammar.rules.when_clause, Sequence(Text("when"), Use("expression")), "when_clause");
Grammar.rules.when_clause = Prefer(DefinitePrec, Grammar.rules.when_clause);

// 括弧のパターンの前後の `not`，`and`，`or` (`e is (A) or (B)`) は，呼出の名前でなくパターンの演算子と読む（C# 言語仕様 11.2）
// 末尾にパターンを置く為，其々値を分けて中のパターンと違う状態で還元し，末尾の `;` を欠く文のエラーの回復で中と外の還元を分ける
for(const [Idx, Name] of ["negated_pattern", "and_pattern", "or_pattern"].entries()) {
	const At = Grammar.rules.pattern.members.findIndex(Rule => Rule.name === Name);
	AssertGrammarShape(Grammar.rules.pattern.members[At], Use(Name), "pattern." + Name);
	Grammar.rules.pattern.members[At] = Prefer(DefinitePrec * (Idx + 1), Use(Name));
}

// 型引数で終わる修飾した名前の括弧 (`e is (A::B.C<D>)`) は，型変換の型だけでなく，式とパターンの名前とも読める様に，優先順位で読みを絞らない
const GenericCast = Grammar.rules._qualified_generic_name;

AssertGrammarShape(
	GenericCast,
	{type: "PREC", content: Sequence(Field("qualifier", Use("_name")), Text("."), Field("name", Use("generic_name")))},
	"_qualified_generic_name"
);

Grammar.rules._qualified_generic_name = GenericCast.content;
Grammar.conflicts.push(["_simple_name", "_qualified_generic_name"]);

// 型だけを包む括弧を，型変換の始まりと型パターンの両方で読む
const Parenthesized = Grammar.rules.parenthesized_pattern;

AssertGrammarShape(Parenthesized, Sequence(Text("("), Use("pattern"), Text(")")), "parenthesized_pattern");

Grammar.rules._parenthesized_type_pattern =
Field("type", Choice(...["alias_qualified_name", "array_type", "predefined_type"].map(Use)));

Grammar.conflicts.push(["_name", "_parenthesized_type_pattern"]);

// 式とも読める括弧 (`e is (a?.b)`) は式の括弧と読むが，中の型引数の読み (`e is (A<B>(c))`, `e is (A<B> c)`) は比較の連なりより優先する（C# 言語仕様 6.2.5）
// 其の為，括弧のパターンの優先は，中の式の優先の最大と式の括弧の優先の差だけを打ち消す
// 重なる括弧の外側は優先を変えず，括弧の段数に依らず同じ読みを選ぶ
// 角括弧の並び (`e is ([1, 2])`) は，コレクション式でなくリストパターンと読む（C# 言語仕様 11.2）
const [NestedParenthesis, ListParenthesis] = ["parenthesized_pattern", "list_pattern"].map(
	Name => ({type: "PREC", value: 1, content: Sequence(Text("("), Use(Name), Text(")"))})
);

Grammar.rules.parenthesized_pattern = Choice(
	NestedParenthesis,
	Prefer(DefinitePrec / 10, ListParenthesis),
	Prefer(Constants[6].value - Constants[1].value - 1, Parenthesized),
	Prefer(DefinitePrec / 10, Sequence(Text("("), Alias(Use("_parenthesized_type_pattern"), "type_pattern"), Text(")")))
);

AssertGrammarShape(Grammar.rules._case_expression, Prefer(-2, Use("expression")), "_case_expression");
Grammar.rules._case_expression.value = -DefinitePrec * 31;

const VariableDesignation = Grammar.rules._variable_designation;

AssertGrammarShape(
	VariableDesignation,
	{type: "PREC", content: Choice(Use("discard"), Use("parenthesized_variable_designation"), Field("name", Use("identifier")))},
	"_variable_designation"
);

// `var` の後の破棄と括弧の並びは，宣言パターンと変数の分解が必ず先に取る為，選ばれない指定子を除いて名前だけを残す（C# 言語仕様 11.2.4）
AssertGrammarShape(Grammar.rules.var_pattern, Sequence(Text("var"), Use("_variable_designation")), "var_pattern");
Grammar.rules.var_pattern.members[1] = VariableDesignation.content.members[2];

// 宣言パターンの指定子は１つの名前か破棄に限り，括弧の中の呼出 (`e is (A(b))`) を型と括弧の並びに分けない（C# 言語仕様 11.2.2）
const Declaration = Grammar.rules.declaration_pattern.content;

AssertGrammarShape(Declaration, Sequence(Field("type", Use("type")), Use("_variable_designation")), "declaration_pattern");

// パターンの型からポインターを除き，配列の要素型は元の規則で読む
const Types = Grammar.rules.type.members;

AssertGrammarShape(Types[4], Use("pointer_type"), "type.pointer");
Grammar.rules._pattern_type = Choice(...Types.filter(Type => Type.name !== "pointer_type"));
Declaration.members[0].content = Use("_pattern_type");
Grammar.rules.type_pattern.content = {...TypePattern, content: Field("type", Use("_pattern_type"))};

const RecursiveType = Grammar.rules.recursive_pattern.content.members[2].members[0].members[0];
const TestedType = Grammar.rules.is_expression.content.content.members[2].members[0];

AssertGrammarShape(RecursiveType, Field("type", Use("type")), "recursive_pattern.type");
AssertGrammarShape(TestedType, Field("right", Use("type")), "is_expression.right");
RecursiveType.content = TestedType.content = Use("_pattern_type");

// 宣言パターンの型を分けた為，元の型だけで競合して居た規則は下の組で置き換える
Grammar.conflicts = Grammar.conflicts.filter(
	Names => !Names.includes("type") || !(Names.includes("_name_invocation_pattern") || Names.includes("_var_deconstruction"))
);

// 型とパターンの両方に続くトークンでは，後続で型が確定する迄両方の還元を残す
Grammar.conflicts.push(
	["type", "_pattern_type"],
	["_array_base_type", "_pattern_type"],
	["type", "_name_invocation_pattern", "recursive_pattern", "_pattern_type"],
	["nullable_type", "_pattern_type"],
	["_pointer_base_type", "_pattern_type"],
	["type", "_var_deconstruction", "_pattern_type"],
	["attribute", "_pattern_type"],
	["attribute", "type", "_name_invocation_pattern", "recursive_pattern", "_pattern_type"],
	["type", "_parenthesized_type_pattern", "_pattern_type"]
);

// 名前付のタプル要素とも読める識別子は，破棄の優先度で宣言パターンに確定しない
Declaration.members[1] =
Choice({...VariableDesignation, content: VariableDesignation.content.members[0]}, VariableDesignation.content.members[2]);

const Designated = Grammar.rules.pattern.members[7];

AssertGrammarShape(
	Designated,
	Prefer(1, Alias(Use("_parenthesized_pattern_with_designation"), "recursive_pattern")),
	"pattern.designation"
);

Designated.value = -1;

// 重なる括弧の外側と角括弧の並びの括弧は，後に名前が続く位置のパターン (`e is ((A b)) c`) の括弧でも在り得る
const DesignatedParenthesized = Grammar.rules._parenthesized_pattern_with_designation;

AssertGrammarShape(
	DesignatedParenthesized,
	Sequence(Text("("), Use("pattern"), Text(")"), Use("_variable_designation")),
	"_parenthesized_pattern_with_designation"
);

DesignatedParenthesized.members[1] = Choice(...["pattern", "parenthesized_pattern", "list_pattern"].map(Use));

// 補間の直下の最初のコロンから書式を読む（C# 言語仕様 12.8.3）
// 外部スキャナーは書式を単語の境で分け，部品毎に優先を足して，式の読みの単語毎の優先の合計を常に上回らせる
const Format = Grammar.rules.interpolation_format_clause;

AssertGrammarShape(
	Format,
	Sequence(Text(":"), Optional(Choice(Use("_interpolation_format_text"), {type: "PATTERN", value: "[^}\"]+"}))),
	"interpolation_format_clause"
);

Format.members[0] = Choice(Format.members[0], Text("::"));

Format.members[1].members[0].members[0] =
{type: "REPEAT1", content: Prefer(DefinitePrec * 4, Use("_interpolation_format_text"))};

Grammar.conflicts.push(["_simple_name", "alias_qualified_name"]);

// 部分パターンの名前を識別子と其のメンバーアクセスに限る（C# 言語仕様 11.2.5，11.2.6）
const Identifier = Use("identifier");
const SubpatternNames = Grammar.rules.subpattern.content.content.members[0].members[0].members;

AssertGrammarShape(
	SubpatternNames,
	[Sequence(Use("expression"), Text(":")), Sequence(Identifier, Text(":"))],
	"subpattern.names"
);

const Access = Alias(Use("_pattern_name_access_expression"), "member_access_expression");

Grammar.rules._pattern_name_access_expression =
Sequence(Field("expression", Choice(Identifier, Access)), Text("."), Field("name", Identifier));

SubpatternNames[0].members[0] = Access;

// 識別子の後のピリオドで，式の名前と部分パターンの名前の両方を残す
const Conflict = Grammar.conflicts.find(Names => Names.includes("subpattern"));

AssertGrammarShape(Conflict, ["_simple_name", "subpattern"], "conflicts.subpattern");
Conflict[1] = Access.content.name;

// ネイティブ整数の型を表す文脈キーワードは，型の位置以外では識別子として読む（C# 言語仕様 6.4.4）
const Builtins = Grammar.rules.predefined_type.content.members;

AssertGrammarShape(Builtins.slice(-3), [Text("nint"), Text("nuint"), Text("void")], "predefined_type");
Grammar.rules._native_integer = {type: "TOKEN", content: Choice(...Builtins.splice(-3, 2))};
Grammar.rules.identifier.members.push(Use("_native_integer"));

Grammar.rules = JSON.parse(
	JSON.stringify(Grammar.rules),
	(Key, Node) => Node?.type === "SYMBOL" && Node.name === "predefined_type" ? Use("_builtin_type") : Node
);

Grammar.rules._builtin_type = Choice(Use("predefined_type"), Prefer(1, Alias(Use("_native_integer"), "predefined_type")));
Grammar.conflicts.push(["identifier", "_builtin_type"]);

// 枝の見出の名前・仮引数を前処理のフィールドと分け，全ての枝が同じ境界に達した後で残りを読む
const SharedTail = (Suffix, Parts, Tail, Other, Following) => {
	const Header = Alias(Use("preproc_if" + Suffix), "preproc_if"), Name = "_header" + Suffix;
	Grammar.rules[Name] = Parts.length === 1 ? Parts[0] : Sequence(...Parts);
	const First = Choice(Alias(Use(Name), "declaration_header"), Header), Branch = Following ? Sequence(First, Following) : First;
	DefineConditional(Suffix, Other ?? First, 0, {First: Branch, Tail: [], NeedsElse: !Following});
	// 見出の枝と，共有する残りの返戻
	return Sequence(Header, ...Tail);
};

// 各枝に共通の本体が続く宣言は，本体の直前で見出を分ける
const MemberHeaders = new Map;
const SharedAccessors = Field("accessors", Alias(Use("_shared_accessors"), "accessor_list"));
const Statements = Field("body", Alias(Use("_shared_block"), "block"));
const Members = new Set(Grammar.rules.declaration.members.filter(Item => Item.type === "SYMBOL").map(Item => Item.name));

for(const Name of [...Members, "accessor_declaration", "local_function_statement"].sort()) {
	const Rule = Grammar.rules[Name];
	if(Rule.type !== "SEQ") continue;
	const Body = Rule.members.at(-1);
	const FunctionBody = Body.name === "_function_body" || Body.name === "_method_body";
	const AccessorBody = Body.members?.some(Part => (Part.type === "SEQ" ? Part.members[0] : Part).name === "accessors");
	if(!FunctionBody && !AccessorBody) continue;
	const Parts = Rule.members.slice(0, -1);
	const Suffix = "_in_" + Name + "_header";
	// 見出の前で共有する属性と，各枝の中で選ぶ属性は同じ並びとして読む
	const Attributes = {type: "REPEAT1", content: Use("_attribute_list")};
	const Member = Members.has(Name);
	const Group = FunctionBody ? "_member_function" : "_member_accessors";
	const Shared = Body.name === "_method_body" ? [...Parts, Constraints] : Parts;
	const Tail = FunctionBody ? [Statements] : [SharedAccessors];
	if(Body.members?.[0].type === "SEQ") Tail.push(...Body.members[0].members.slice(1));
	const Headers = [];
	for(
		const [Key, Prefix, Rest, Kind] of [
			[Suffix, Parts, [Body], Group],
			["_after_" + Name + "_header", [...Shared, Text("{")], Tail, Group + "_open"]
		]
	) {
		if(Member) {
			if(!MemberHeaders.has(Kind)) MemberHeaders.set(Kind, []);
			MemberHeaders.get(Kind).push(Alias(Use("_header" + Key), "declaration_header"), Alias(Use("preproc_if" + Key), "preproc_if"));
		}
		Headers.push(SharedTail(Key, Prefix, Rest, Member ? Use(Kind) : undefined));
	}
	const Header = Choice(...Headers);
	Grammar.rules[Name] = Choice(Rule, Header, Sequence(Attributes, Use("_complete_branch"), Header));
}

for(const [Name, Headers] of MemberHeaders) Grammar.rules[Name] = Choice(...Headers);

// extern に続く unsafe は，修飾子の並びとデストラクターの見出の両方に現れる
const DestructorHeaders = ["_header_after_destructor_declaration_header", "_header_in_destructor_declaration_header"];

Grammar.conflicts.push(["modifier", ...DestructorHeaders], ["modifier", "destructor_declaration", ...DestructorHeaders]);

for(const Name of DestructorHeaders) Grammar.conflicts.push(["modifier", Name]);

// 仮引数の並び又は文の並びを共有する宣言
const Method = Grammar.rules.method_declaration.members;
const Signature = Method[0].members.slice(0, -1);
const [Open, Items, Close] = Grammar.rules.parameter_list.members;

Grammar.rules._shared_parameters = Sequence(Items, Close);
Grammar.rules._shared_block = Sequence(Repeat(Use("statement")), Text("}"));

Method.push(
	SharedTail(
		"_before_method_parameters",
		[...Signature.slice(0, -1), ...Grammar.rules._method_signature.members.slice(0, -1), Open],
		[Field("parameters", Alias(Use("_shared_parameters"), "parameter_list")), Use("_method_body")]
	)
);

// 宣言の本体の開き迄を各枝に置き，残りの本体は元の並びと閉じを共有する
const SharedBody = (Name, Kind = Name) => {
	const Body = Grammar.rules[Name], Parts = (Body.type === "PREC" ? Body.content : Body).members;
	AssertGrammarShape(Parts[0], Text("{"), Name);
	AssertGrammarShape(Parts.at(-1), Text("}"), Name);
	const Rest = "_shared_" + Name;
	Grammar.rules[Rest] = Sequence(...Parts.slice(1));
	// 本体と省略可能なセミコロンの返戻
	return [Field("body", Alias(Use(Rest), Kind)), Use("_optional_semi")];
};

const Declarations = SharedBody("declaration_list");

// 宣言の見出を共有する時は，基底と制約から本体の開き迄を枝で選ぶ
Grammar.rules._declaration_list_body.members.push(
	SharedTail("_before_declarations", [Optional(Use("base_list")), Constraints, Text("{")], Declarations)
);

// 型名も枝で選ぶ時は，本体の直前又は開きの直後で合流する
const OpenHeaders = [];

for(const Type of Grammar.rules.type_declaration.members) {
	const Name = Type.name;
	const Rule = Grammar.rules[Name];
	const Body = Rule.members?.at(-1);
	if(Body?.name !== "_declaration_list_body" && Body?.members?.[0].members?.[0].name !== "body") continue;
	const Parts = Rule.members.slice(0, -1);
	const Tail = Body.name ? Declarations : SharedBody(Body.members[0].members[0].content.name);
	const Suffix = "_after_" + Name + "_header";
	// 同じ本体を取る見出は，最初の枝で親を定めた後の枝で相互に選べる
	if(Tail === Declarations) {
		OpenHeaders.push(Alias(Use("_header" + Suffix), "declaration_header"), Alias(Use("preproc_if" + Suffix), "preproc_if"));
	}
	const Header = Choice(
		SharedTail("_in_" + Name + "_header", Parts, [Body]),
		SharedTail(Suffix, [...Parts, Text("{")], Tail, Tail === Declarations ? Use("_open_type_header") : undefined)
	);
	const Attributes = {type: "REPEAT1", content: Use("_attribute_list")};
	Grammar.rules[Name] = Choice(Rule, Header, Sequence(Attributes, Use("_complete_branch"), Header));
}

Grammar.rules._open_type_header = Choice(...OpenHeaders);

// 名前空間の本体では宣言の前に外部別名を置ける
const Namespace = Grammar.rules.namespace_declaration;
const NamespaceTail = SharedBody("_namespace_body", "declaration_list");

Grammar.rules.namespace_declaration = Choice(
	Namespace,
	SharedTail("_in_namespace_header", Namespace.members.slice(0, -2), Namespace.members.slice(-2)),
	SharedTail("_after_namespace_header", [...Namespace.members.slice(0, -2), Text("{")], NamespaceTail)
);

// アクセサー又は式を本体とする宣言も，本体全体を枝で選べる
for(const Name of ["event_declaration", "indexer_declaration", "property_declaration"]) {
	const Body = Grammar.rules[Name].members[0].members.at(-1);
	const Suffix = "_in_" + Name + "_body";
	const Nested = Alias(Use("preproc_if" + Suffix), "preproc_if");
	// 本体の値をディレクティブの値と分ける
	const Item = "_" + Name + "_body";
	Grammar.rules[Item] = structuredClone(Body);
	const Original = Alias(Use(Item), "declaration_body");
	Body.members.push(DefineConditional(Suffix, Choice(Original, Nested), 0, {NeedsElse: true}));
}

// メンバの連鎖の途中では，受手を共有し，各枝が後置の操作を繰り返す
const AccessParts = Grammar.rules.member_access_expression.content.members;

Grammar.rules._member_step = Sequence(...AccessParts.slice(1));
Grammar.rules._conditional_step = Sequence(MemberAccess.members[0].content.members[1], MemberAccess.members[1]);

const Step = Choice(
	Alias(Use("_member_step"), "member_access_expression"),
	Alias(Use("_conditional_step"), "conditional_access_expression")
);

Grammar.rules._chain_call = Sequence(Field("function", Step), Field("arguments", Use("argument_list")));

const ChainCall = Alias(Use("_chain_call"), "invocation_expression");
const MemberStep = Choice(Step, ChainCall);
const ChainBranch = Alias(Use("preproc_if_in_chain"), "preproc_if");
const Steps = Repeat(Choice(MemberStep, ChainBranch));
const ChainStart = Alias(Use("_preproc_chain_start"), "#if", false);
const ChainEnd = Alias(Use("_preproc_chain_end"), "#if", false);

DefineConditional("_in_chain", Steps, 0, {Start: ChainStart, Tail: []});
AccessParts.splice(1, 0, Repeat(ChainBranch));

for(const {members: [Access]} of Grammar.rules.conditional_access_expression.members) {
	Access.content.members.splice(1, 0, Repeat(ChainBranch));
}

// 式の直後で全ての枝が文を終える場合は，枝全体がセミコロンの位置を占める
Grammar.rules._expression_end = Choice(
	Text(";"),
	DefineConditional("_in_chain_end", Sequence(Steps, Use("_expression_end")), 0, {Start: ChainEnd, Tail: [], NeedsElse: true})
);

const End = Use("_expression_end");

for(
	const Rule of [
		Grammar.rules._jump_statement_tail,
		Grammar.rules._property_default,
		Grammar.rules.expression_statement,
		Grammar.rules.event_field_declaration.content,
		Grammar.rules.field_declaration,
		Grammar.rules.local_declaration_statement
	]
) {
	AssertGrammarShape(Rule.members.at(-1), Text(";"), "expression_end");
	Rule.members[Rule.members.length - 1] = End;
}

// 受手だけでは式文に為らない時は，各枝が呼出で終わる
const CallEnd = Alias(Use("preproc_if_in_call_end"), "preproc_if");

DefineConditional(
	"_in_call_end",
	Sequence(Steps, Choice(Sequence(ChainCall, Text(";")), CallEnd)),
	0,
	{Start: ChainEnd, Tail: [], NeedsElse: true}
);

Grammar.rules.expression_statement =
Choice(Grammar.rules.expression_statement, Sequence(Use("_conditional_access_receiver"), CallEnd));

// アクセサーの並びと属性の並びの要素を，枝の内外で同じ様に読む
const Accessors = Grammar.rules.accessor_list.members[1];
const Accessor = Use("accessor_declaration");

AssertGrammarShape(Accessors, Repeat(Accessor), "accessor_list");
Grammar.rules._accessor_item = Choice(Accessor, DefineConditional("_in_accessors", Repeat(Use("_accessor_item"))));
Accessors.content = Use("_accessor_item");
Grammar.rules._shared_accessors = Sequence(...Grammar.rules.accessor_list.members.slice(1));

// 空の枝の後迄，集合式と属性の両方の読みを残す
for(const Branch of ["preproc_elif_in", "preproc_else_in", "preproc_if_in"]) {
	Grammar.conflicts.push([Branch + "_attributes", Branch + "_collection_items"]);
}

Grammar.rules.attribute_list.members.splice(2, 2, ListBody("_attributes", Use("attribute"), true));

// try に続く節の並びを枝の内外で共有し，見出だけを選ぶ時は本体の直前で分ける
const Clauses = Grammar.rules.try_statement.members.slice(2);

AssertGrammarShape(Clauses, [Repeat(Use("catch_clause")), Optional(Use("finally_clause"))], "try_statement");
Clauses[0].content = Choice(Use("catch_clause"), DefineConditional("_in_try", Sequence(...Clauses)));
Grammar.conflicts.push(["try_statement"]);
// 呼出等は受手だけでも式文に為る為，枝を読む迄両方の候補を残す
Grammar.conflicts.push(["expression_statement", "_conditional_access_receiver"]);

// 最初の枝で親の種類を決め，同じ本体を取る見出は後の枝でも選べる
const Headers = new Map;

for(const {name: Name} of [...Embedded.members, Use("catch_clause")]) {
	const Rule = Grammar.rules[Name];
	if(Rule.type !== "SEQ") continue;
	const Body = Rule.members.findIndex(
		Part => ["block", "statement", "switch_body"].includes((Part.type === "FIELD" ? Part.content : Part).name)
	);
	if(Body < 1) continue;
	const Suffix = "_in_" + Name + "_header";
	const Key = "_header" + Suffix;
	const Parts = Rule.members.slice(0, Body);
	const Tail = Rule.members.slice(Body);
	const Kind = Tail.length === 1 && Embedded.members.some(Item => Item.name === Name) ? (Tail[0].content ?? Tail[0]).name : Name;
	const Group = "_shared_" + Kind + "_header";
	if(!Headers.has(Group)) Headers.set(Group, []);
	Headers.get(Group).push(Alias(Use(Key), "declaration_header"));
	// 次の見出が枝の中で本体を持つか，枝の外の文を共有するかは，枝の終端で決まる
	if(Kind === "statement") Grammar.conflicts.push([Name, Key], ["preproc_if" + Suffix, Group]);
	const Following = Kind === "statement" ? MoreHeaders : Blank;
	const Other = Kind === "statement" ? MoreHeaders : Optional(Use(Group));
	Grammar.rules[Name] = Choice(Rule, SharedTail(Suffix, Parts, Tail, Other, Following));
}

for(const [Group, Parts] of Headers) {
	const Suffix = Group + "_branch";
	const Nested = Alias(Use("preproc_if" + Suffix), "preproc_if");
	Grammar.rules[Group] = Choice(...Parts, Nested);
	DefineConditional(Suffix, Optional(Use(Group)), 0, {Tail: []});
}

// 空の枝は文・式・属性・見出の何れの並びにも現れる
Grammar.conflicts.push(
	[
		"preproc_elif_in_top_level",
		"preproc_elif_in_expression",
		"preproc_elif_in_attribute_list",
		"preproc_elif_shared_statement_header_branch"
	]
);

// `else if` の連鎖は最後の見出が本体を共有する
Grammar.rules._if_header = Choice(Sequence(...Header), Sequence(...Header, Consequence, Text("else"), Use("_if_header")));
Grammar.rules._embedded_header = Choice(Use("_if_header"), Use("_shared_statement_header"));

Grammar.conflicts.push(
	["_if_header"],
	["if_statement", "_if_header"],
	["preproc_if_in_if_alternative", "_if_header"],
	["if_statement", "preproc_if_in_if_alternative", "_if_header"]
);

// 括弧の対応を確かめる先読みの，外部スキャナーへ加える関数
const BalancedBranchScanner = String.raw`// 文字列・文字を，開きの引用符から閉じの後迄読み飛ばす
static void skip_quoted(TSLexer *lexer, bool verbatim) {
    int32_t quote = lexer->lookahead;
    size_t quotes = 0;
    size_t run = 0;
    do {
        advance(lexer);
        quotes++;
    } while (!verbatim && lexer->lookahead == quote);
    if (quotes == 2) return;
    bool regular = quotes == 1 && !verbatim;
    while (!lexer->eof(lexer)) {
        int32_t c = lexer->lookahead;
        if (regular && is_line_break(c)) return;
        advance(lexer);
        if (regular && c == '\\') {
            if (!lexer->eof(lexer) && !is_line_break(lexer->lookahead)) advance(lexer);
        } else if (c != quote) {
            run = 0;
        } else if (!verbatim) {
            if (++run == quotes) return;
        } else if (lexer->lookahead == quote) {
            advance(lexer);
        } else {
            return;
        }
    }
}

// 連鎖では最初の枝の文末を，其の他では全ての枝の括弧の対応を先読みする（範囲の長さ N に対し O(N)）
static bool scan_balanced_branch(Scanner *scanner, TSLexer *lexer, bool needs_else, bool chain) {
    if (scanner->no_endif) return false;
    bool has_else = false;
    bool has_header = false;
    Array(char) stack = array_new();
    if (chain) {
        // 連鎖の開始は読取済で，最初の枝の括弧の外に文末が在るかを調べる
        array_push(&stack, '#');
        lexer->result_symbol = PREPROC_CHAIN_START;
    } else {
        lexer->mark_end(lexer);
        lexer->result_symbol = needs_else ? COMPLETE_BRANCH : BALANCED_BRANCH;
    }
    size_t branches = chain ? 1 : 0;
    bool line_start = true;
    bool verbatim = false;
    bool balanced = false;
    while (!balanced && !lexer->eof(lexer)) {
        int32_t c = lexer->lookahead;
        if (line_start && c == '#') {
            char word[8];
            size_t n = read_directive_word(lexer, word, sizeof word);
            if (buf_equals(word, n, "if")) {
                array_push(&stack, '#');
                branches++;
            } else if (!stack.size) {
                break;
            } else if (buf_equals(word, n, "elif") || buf_equals(word, n, "else") || buf_equals(word, n, "endif")) {
                if (*array_back(&stack) != '#') break;
                if (chain && stack.size == 1) {
                    balanced = true;
                    break;
                }
                if (stack.size == 1 && buf_equals(word, n, "else")) has_else = true;
                if (word[1] == 'n') {
                    branches--;
                    (void)array_pop(&stack);
                }
                balanced = !stack.size;
            }
            advance_line(lexer);
            continue;
        }
        if (chain && stack.size == branches && c == ';') {
            lexer->result_symbol = PREPROC_CHAIN_END;
            balanced = true;
            break;
        }
        // 属性の並びと異なり，宣言の見出には括弧の外に名前又は予約語が要る
        if (needs_else && stack.size == 1 && is_id_start(c)) has_header = true;
        if (c == '"' || c == '\'') {
            skip_quoted(lexer, verbatim);
        } else {
            advance(lexer);
            if (c == '(' || c == '[' || c == '{') {
                array_push(&stack, (char)c);
            } else if (c == ')' || c == ']' || c == '}') {
                if (array_pop(&stack) != (c == ')' ? '(' : c == ']' ? '[' : '{')) break;
            } else if (c == '/' && lexer->lookahead == '/') {
                advance_line(lexer);
                line_start = true;
                continue;
            } else if (c == '/' && lexer->lookahead == '*') {
                advance(lexer);
                for (int32_t previous = 0; !lexer->eof(lexer) && (previous != '*' || lexer->lookahead != '/');) {
                    previous = lexer->lookahead;
                    advance(lexer);
                }
            }
        }
        line_start = is_line_break(c) || (line_start && is_line_space(c));
        verbatim = c == '@' || (verbatim && c == '$');
    }
    // 内側の閉じを除いても入力末に残る条件のブロックは，外側迄対応が取れない
    if (!chain && branches) skip_ws_and_comments(lexer);
    if (!chain && branches && lexer->eof(lexer)) {
        scanner->no_endif = true;
        lexer->result_symbol = NO_ENDIF;
        array_delete(&stack);
        return true;
    }
    array_delete(&stack);
    return balanced && (!needs_else || (has_else && has_header));
}

`;

const ScannerPath = Path.join(Path.dirname(Src), "scanner.c");
let Scanner;

if(FileSystem.existsSync(ScannerPath)) {
	Scanner = FileSystem.readFileSync(ScannerPath, "UTF-8").replace(/\r\n?/g, "\n");
	// 上流の関数の中へ差し込む断片の為，インデントと括弧の前の空白は上流のスキャナーの書方に合わせる
	const Replacements = [
		// 失敗した走査の状態は復元される為，空の外部トークンで閉じの無い範囲の始まりを記録する
		["    uint8_t if_depth;\n", "    uint8_t if_depth;\n    bool no_endif;\n"],
		["    scanner->if_depth = 0;\n", "    scanner->if_depth = 0;\n    scanner->no_endif = false;\n"],
		[
			"    buffer[size++] = (char)scanner->if_depth;\n",
			"    buffer[size++] = (char)scanner->if_depth;\n    buffer[size++] = (char)scanner->no_endif;\n"
		],
		[
			"        scanner->if_depth = (unsigned char)buffer[size++];\n",
			"        scanner->if_depth = (unsigned char)buffer[size++];\n        scanner->no_endif = buffer[size++] != 0;\n"
		],
		[
			"    INTERPOLATION_FORMAT_TEXT,\n};\n",
			"    INTERPOLATION_FORMAT_TEXT,\n    PREPROC_ELSE_IF_START,\n    BALANCED_BRANCH,\n    NO_ENDIF,\n    PREPROC_CHAIN_START,\n    COMPLETE_BRANCH,\n    PREPROC_CHAIN_END,\n};\n"
		],
		// ASCII の外の字は，空白と改行を除き，プロセスのロケールに依らず識別子の字と読む
		[
			"static inline bool is_id_start(int32_t c) {\n    return c == '_' || iswalpha(c);\n}\n",
			"static inline bool is_line_break(int32_t c);\nstatic inline bool is_line_space(int32_t c);\n\n" +
			"static inline bool is_wide_id_char(int32_t c) { return c > 0x7F && !is_line_break(c) && !is_line_space(c); }\n\n" +
			"static inline bool is_id_start(int32_t c) {\n    return c == '_' || (c <= 0x7F && iswalpha(c)) || is_wide_id_char(c);\n}\n"
		],
		[
			"static inline bool is_id_continue(int32_t c) {\n    return c == '_' || iswalnum(c);\n}\n",
			"static inline bool is_id_continue(int32_t c) {\n    return c == '_' || (c <= 0x7F && iswalnum(c)) || is_wide_id_char(c);\n}\n"
		],
		[
			"static inline bool is_directive_line_end(int32_t c)",
			BalancedBranchScanner + "// 条件の行と其の後の空行・コメントの次が `else` 又はメンバのアクセスである `#if` を読む（トークンは `#if` だけとし，後は先読みに留める）\n" +
			"static bool scan_preproc_start(Scanner *scanner, TSLexer *lexer, const bool *valid_symbols) {\n    char word[16];\n" +
			"    size_t n = read_directive_word(lexer, word, sizeof word);\n    if (!buf_equals(word, n, \"if\")) return false;\n" +
			"    lexer->mark_end(lexer);\n    advance_line(lexer);\n    skip_ws_and_comments(lexer);\n" +
			"    bool chain = valid_symbols[PREPROC_CHAIN_START] || valid_symbols[PREPROC_CHAIN_END];\n" +
			"    while (lexer->lookahead == '#') {\n        n = read_directive_word(lexer, word, sizeof word);\n" +
			"        if (!((chain && buf_equals(word, n, \"if\")) || " +
			DirectiveNames.map(Name => "buf_equals(word, n, \"" + Name + "\")").join(" || ") + ")) return false;\n" +
			"        advance_line(lexer);\n        skip_ws_and_comments(lexer);\n    }\n" +
			"    if (chain && (lexer->lookahead == '.' || lexer->lookahead == '?' || lexer->lookahead == ';')) {\n" +
			"        return scan_balanced_branch(scanner, lexer, false, true) && valid_symbols[lexer->result_symbol];\n    }\n" +
			"    if (!valid_symbols[PREPROC_ELSE_IF_START]) return false;\n" +
			"    n = consume_identifier_into(lexer, word, sizeof word);\n    lexer->result_symbol = PREPROC_ELSE_IF_START;\n" +
			"    return buf_equals(word, n, \"else\");\n}\n\nstatic inline bool is_directive_line_end(int32_t c)"
		],
		[
			"    // A `<` that can only be less-than: see",
			"    if ((valid_symbols[PREPROC_ELSE_IF_START] || valid_symbols[PREPROC_CHAIN_START] || valid_symbols[PREPROC_CHAIN_END]) && !error_recovery) {\n        while (iswspace(lexer->lookahead)) skip(lexer);\n" +
			"        if (lexer->lookahead == '#') return scan_preproc_start(scanner, lexer, valid_symbols);\n    }\n\n" +
			"    if ((valid_symbols[BALANCED_BRANCH] || valid_symbols[COMPLETE_BRANCH]) && !error_recovery && !valid_symbols[OPT_SEMI]) {\n" +
			"        while (iswspace(lexer->lookahead)) skip(lexer);\n" +
			"        if (lexer->lookahead == '#') return scan_balanced_branch(scanner, lexer, valid_symbols[COMPLETE_BRANCH], false);\n    }\n" +
			"    // A `<` that can only be less-than: see"
		],
		// キーワードと比べる語では，ASCII の外の字を，下位のバイトが同じキーワードの字と一致させない
		[
			"            buf[n] = (char)lexer->lookahead;\n",
			"            buf[n] = lexer->lookahead <= 0x7F ? (char)lexer->lookahead : '\\0';\n"
		],
		// 条件式の `?` の後の範囲の式 (`a ? ..b : c`) を，`null` 条件のアクセスの `?.` と読まない
		[
			"                if (lexer->lookahead < '0' || lexer->lookahead > '9') {\n                    lexer->result_symbol = CONDITIONAL_MEMBER_QUESTION;\n",
			"                if (lexer->lookahead != '.' && (lexer->lookahead < '0' || lexer->lookahead > '9')) {\n" +
			"                    lexer->result_symbol = CONDITIONAL_MEMBER_QUESTION;\n"
		],
		// 指示の題名・本文では，行頭の `//` も本文に含める
		[
			"    if (lexer->lookahead == '/') {\n        advance(lexer);\n        if (lexer->lookahead == '/') return false;\n" +
			"    } else {\n        advance(lexer);\n    }\n    lexer->mark_end(lexer);",
			"    advance(lexer);\n    lexer->mark_end(lexer);"
		],
		// 補間の書式を単語の始まりで分ける
		[
			"        int32_t c = lexer->lookahead;\n        if (c == '\"' && !is_verbatim(interpolation)) break;\n        advance(lexer);\n",
			"        int32_t c = lexer->lookahead;\n        if (c == '\"' && !is_verbatim(interpolation)) break;\n" +
			"        if (found && !in_word && is_id_continue(c)) break;\n        in_word = is_id_continue(c);\n        advance(lexer);\n"
		],
		[
			"Interpolation *interpolation) {\n    bool found = false;\n",
			"Interpolation *interpolation) {\n    bool found = false;\n    bool in_word = false;\n"
		],
		// 個数は，７ビット毎に区切り，続きの有無を最上位のビットで示す列として控える
		[
			"unsigned tree_sitter_c_sharp_external_scanner_serialize(void *payload, char *buffer) {\n",
			"static unsigned write_count(char *buffer, unsigned size, uint32_t count) {\n    while (count > 0x7F) {\n" +
			"        buffer[size++] = (char)((count & 0x7F) | 0x80);\n        count >>= 7;\n    }\n    buffer[size++] = (char)count;\n" +
			"    return size;\n}\n\nstatic uint32_t read_count(const char *buffer, unsigned *size) {\n    uint32_t count = 0;\n" +
			"    unsigned shift = 0;\n    unsigned char part;\n    do {\n        part = (unsigned char)buffer[(*size)++];\n" +
			"        count |= (uint32_t)(part & 0x7F) << shift;\n        shift += 7;\n    } while (part > 0x7F);\n    return count;\n}\n\n" +
			"unsigned tree_sitter_c_sharp_external_scanner_serialize(void *payload, char *buffer) {\n"
		],
		["    buffer[size++] = (char)scanner->quote_count;\n", "    size = write_count(buffer, size, scanner->quote_count);\n"],
		// １段の控えは，５バイト迄の個数３つと１バイトの値３つである
		[
			"        buffer[size++] = (char)interpolation.dollar_count;\n        buffer[size++] = (char)interpolation.open_brace_count;\n" +
			"        buffer[size++] = (char)interpolation.quote_count;\n",
			"        if (size + 18 > TREE_SITTER_SERIALIZATION_BUFFER_SIZE) {\n            return 0;\n        }\n" +
			"        size = write_count(buffer, size, interpolation.dollar_count);\n" +
			"        size = write_count(buffer, size, interpolation.open_brace_count);\n" +
			"        size = write_count(buffer, size, interpolation.quote_count);\n"
		],
		[
			"        scanner->quote_count = (unsigned char)buffer[size++];\n",
			"        scanner->quote_count = read_count(buffer, &size);\n"
		],
		[
			"            interpolation.dollar_count = buffer[size++];\n            interpolation.open_brace_count = buffer[size++];\n" +
			"            interpolation.quote_count = buffer[size++];\n",
			"            interpolation.dollar_count = read_count(buffer, &size);\n" +
			"            interpolation.open_brace_count = read_count(buffer, &size);\n" +
			"            interpolation.quote_count = read_count(buffer, &size);\n"
		],
		// 型・名前空間の後の省略可能な `;` は，空白とコメントを挟む物も読む（間のコメントは通常の読取へ任せ，其の後で読み直す）
		[
			"        lexer->result_symbol = OPT_SEMI;\n        if (lexer->lookahead == ';') {\n            advance(lexer);\n        }\n" +
			"        return true;\n",
			"        lexer->result_symbol = OPT_SEMI;\n        lexer->mark_end(lexer);\n        bool has_comment = false;\n" +
			"        for (;;) {\n            while (iswspace(lexer->lookahead)) {\n                skip(lexer);\n            }\n" +
			"            if (lexer->lookahead != '/') {\n                break;\n            }\n            advance(lexer);\n" +
			"            if (lexer->lookahead == '/') {\n                while (!lexer->eof(lexer) && lexer->lookahead != '\\n') {\n" +
			"                    advance(lexer);\n                }\n            } else if (lexer->lookahead == '*') {\n" +
			"                advance(lexer);\n                bool is_star = false;\n" +
			"                while (!lexer->eof(lexer) && !(is_star && lexer->lookahead == '/')) {\n" +
			"                    is_star = lexer->lookahead == '*';\n                    advance(lexer);\n                }\n" +
			"                advance(lexer);\n            } else {\n                return true;\n            }\n" +
			"            has_comment = true;\n        }\n        if (lexer->lookahead == ';') {\n            if (has_comment) {\n" +
			"                return false;\n            }\n            advance(lexer);\n            lexer->mark_end(lexer);\n        }\n" +
			"        return true;\n"
		]
	];
	for(const [Before, After] of Replacements) {
		if(Scanner.split(Before).length != 2) throw new Error("C# scanner shape mismatch at " + Before);
		Scanner = Scanner.replace(Before, () => After);
	}
	// 生文字列の引用符・`$`・波括弧の個数には上限が無い為，オーバーフローしない幅で数える
	const CountPattern =
	/\buint8_t (?=(?:brace_advanced|dollar_advanced|dollar_count|open_brace_count|quote_advanced|quote_count|quotes|run)\b)/g;
	if(Scanner.match(CountPattern)?.length != 12) throw new Error("C# scanner shape mismatch at the counters");
	Scanner = Scanner.replace(CountPattern, "uint32_t ");
	const CountLimit = "if (run < UINT8_MAX) run++;";
	if(Scanner.split(CountLimit).length != 3) throw new Error("C# scanner shape mismatch at the counter limits");
	Scanner = Scanner.replaceAll(CountLimit, "run++;");
	// `$` の個数の２倍以上続く波括弧は補間を始めれない為，１字ずつ読み直さずに並びの全体を本文とする
	const RunStart = "            if (run > current_interpolation->dollar_count) {\n";
	if(Scanner.split(RunStart).length != 2) throw new Error("C# scanner shape mismatch at the brace runs");
	Scanner = Scanner.replace(
		RunStart,
		RunStart + "                if (run / 2 >= current_interpolation->dollar_count) {\n" +
		"                    lexer->mark_end(lexer);\n                }\n"
	);
}

// 拡張した文法の出力
FileSystem.mkdirSync(Output, {recursive: true});
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
