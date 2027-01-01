import {AssertGrammarShape} from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "UTF-8"));
// 予約語を受理するメソッドの名前と仮引数・パターンのキーの位置（予約語の無い文脈で包む識別子）
const Identifier = {type: "SYMBOL", name: "identifier"};
const CallMethod = {type: "FIELD", name: "method", content: {type: "CHOICE"}};

AssertGrammarShape(Grammar, {word: "identifier", reserved: undefined}, "grammar");

AssertGrammarShape(
	Grammar.rules._call,
	{type: "PREC_LEFT", content: {type: "SEQ", members: [{name: "receiver"}, {name: "operator"}, CallMethod]}},
	"grammar.rules._call"
);

AssertGrammarShape(
	Grammar.rules._chained_command_call,
	{type: "SEQ", members: [{name: "receiver"}, {name: "operator"}, CallMethod]},
	"grammar.rules._chained_command_call"
);

AssertGrammarShape(Grammar.rules._method_name.members[0], Identifier, "grammar.rules._method_name.members.0");

AssertGrammarShape(
	Grammar.rules.setter,
	{type: "SEQ", members: [{type: "FIELD", name: "name", content: Identifier}, {type: "IMMEDIATE_TOKEN"}]},
	"grammar.rules.setter"
);

AssertGrammarShape(
	Grammar.rules.keyword_parameter.content.members[0],
	{type: "FIELD", name: "name", content: Identifier},
	"grammar.rules.keyword_parameter.content.members.0"
);

AssertGrammarShape(
	Grammar.rules.keyword_pattern.content.members[0],
	{type: "FIELD", name: "key", content: {type: "CHOICE"}},
	"grammar.rules.keyword_pattern.content.members.0"
);

AssertGrammarShape(
	Grammar.rules.keyword_pattern.content.members[0].content.members[0],
	{type: "ALIAS", content: Identifier, value: "hash_key_symbol"},
	"grammar.rules.keyword_pattern.content.members.0.content.members.0"
);

// 名前の規則への参照
const Clause = Name => ({type: "SYMBOL", name: Name});
const AnyClause = {type: "CHOICE", members: [Clause("rescue"), Clause("else"), Clause("ensure")]};

AssertGrammarShape(
	Grammar.rules._body_statement,
	{
		type: "CHOICE",
		members: [
			{type: "SEQ", members: [Clause("_statements"), {type: "REPEAT", content: AnyClause}]},
			{
				type: "SEQ",
				members: [{type: "CHOICE", members: [Clause("_statements"), {type: "BLANK"}]}, {type: "REPEAT1", content: AnyClause}]
			}
		]
	},
	"grammar.rules._body_statement"
);

AssertGrammarShape(Grammar.rules.case.members[3], {type: "REPEAT", content: Clause("when")}, "grammar.rules.case.members.3");

// 省略出来る要素
const Optional = Content => ({type: "CHOICE", members: [Content, {type: "BLANK"}]});

// 本体の節は Ruby の構文の通り `rescue` の並び，`rescue` の後だけの `else`，最後の `ensure` の順とし，`rescue` の無い `else` (`def t; a; else; b; end`) と順・数の違う節を入力のエラーとする
const Clauses = {
	type: "CHOICE",
	members: [
		{type: "SEQ", members: [{type: "REPEAT1", content: Clause("rescue")}, Optional(Clause("else")), Optional(Clause("ensure"))]},
		Clause("ensure")
	]
};

Grammar.rules._body_statement =
{type: "CHOICE", members: [{type: "SEQ", members: [Clause("_statements"), Optional(Clauses)]}, Clauses]};

// `case` の式は `when` の節を１つ以上持ち，`when` の無い `case` (`case x; end`) を入力のエラーとする
Grammar.rules.case.members[3] = {type: "REPEAT1", content: Clause("when")};
// Ruby の予約語（`end`, `when` 等）を，其の語を受理しない位置でも識別子として読まない（`__FILE__` 等は元の文法が正しい式の位置でも識別子と読み，予約すると正しい入力の木を変える為に含めない）
Grammar.reserved = JSON.parse(FileSystem.readFileSync(new URL("reserved-ruby.json", import.meta.url), "UTF-8")).reserved;

// 予約語の無い文脈で包んだ識別子
const Unreserved = Content => ({type: "RESERVED", content: Content, context_name: "properties"});

// メソッドの呼出の名前 (`a.end`, `x&.then`)，メソッドの定義・別名の名前 (`def end`, `alias begin_ end`)，属性の設定の名前 (`def end=`)，キーワード引数・パターンのキー (`if:`) は予約語も受理する
for(
	const Methods of [
		Grammar.rules._call.content.members[2].content.members,
		Grammar.rules._chained_command_call.members[2].content.members
	]
) {
	const Index = Methods.findIndex(Member => Member.type === "SYMBOL" && Member.name === "identifier");
	if(Index < 0) throw new Error("Grammar shape mismatch at call method identifier");
	Methods[Index] = Unreserved(Methods[Index]);
}

Grammar.rules._method_name.members[0] = Unreserved(Grammar.rules._method_name.members[0]);

// Ruby は属性の設定の名前に定数の綴りも受理する (`def Beta=(count)`)
Grammar.rules.setter.members[0].content =
{type: "CHOICE", members: [Unreserved(Grammar.rules.setter.members[0].content), Clause("constant")]};

Grammar.rules.keyword_parameter.content.members[0].content =
Unreserved(Grammar.rules.keyword_parameter.content.members[0].content);

const PatternKey = Grammar.rules.keyword_pattern.content.members[0].content.members[0];

PatternKey.content = Unreserved(PatternKey.content);

// 括弧の無い呼出を代入する文では，後置の `rescue` の値にも，括弧の無い呼出を，ブロックの有無に依らず書ける (`alpha = beta 1 rescue beta 2 do`)
AssertGrammarShape(
	Grammar.rules.rescue_modifier_expression,
	{
		type: "PREC",
		content: {type: "SEQ", members: [{name: "body"}, {type: "STRING", value: "rescue"}, {name: "handler", content: Clause("_arg")}]}
	},
	"grammar.rules.rescue_modifier_expression"
);

// 引数や配列要素の代入へ広げず，文の代入だけに，ブロックから続く呼出を含む式の呼出を加える
const RescueCall = structuredClone(Grammar.rules.rescue_modifier_expression);

RescueCall.content.members[2].content = {
	type: "CHOICE",
	members: Grammar.rules._expression.members.filter(Member => (Member.content?.value ?? Member.value) === "call")
};

Grammar.rules._rescue_call = RescueCall;

// 連なる代入 (`alpha = beta = gamma 1 rescue delta 2`) は，最も内側の代入の右辺が後置の `rescue` を取る
const RescueAssignments = ["assignment", "operator_assignment"].map(
	Name => ({type: "ALIAS", content: Clause("_rescue_" + Name), named: true, value: Name})
);

for(const {content, value: Name} of RescueAssignments) {
	const Statement = structuredClone(Grammar.rules["command_" + Name]);
	const Right = Statement.content.members[2];
	AssertGrammarShape(Right, {type: "FIELD", name: "right", content: {type: "CHOICE"}}, "command_" + Name);
	Right.content = {
		type: "CHOICE",
		members: [{type: "ALIAS", content: Clause("_rescue_call"), named: true, value: "rescue_modifier"}, ...RescueAssignments]
	};
	Grammar.rules[content.name] = Statement;
}

Grammar.rules._statement.members.push(...RescueAssignments);

// `for` の対象は，Ruby の構文の通り，括弧の無い呼出とパターンの判定も取る (`for item in value in pattern do`)
AssertGrammarShape(
	Grammar.rules.in,
	{type: "SEQ", members: [{type: "STRING", value: "in"}, Clause("_arg")]},
	"grammar.rules.in"
);

Grammar.rules.in.members[1] =
{type: "CHOICE", members: Grammar.rules._expression.members.filter(Item => Item.name !== "match_pattern")};

// 代入の右辺の展開は，実引数の無名の展開 (`f(*)`) と異なり値を省けない為，次の `/`，`<<` は値の開始と読む (`count = */x/`)
const Splat = Clause("splat_argument");
const Right = Grammar.rules.assignment.content.members[0].members[2].content.members;
const RightList = Grammar.rules.right_assignment_list.content.members;

AssertGrammarShape(
	Grammar.rules.splat_argument,
	{type: "PREC_RIGHT", content: {type: "SEQ", members: [{type: "ALIAS", content: Clause("_splat_star")}, {type: "CHOICE"}]}},
	"grammar.rules.splat_argument"
);

AssertGrammarShape(Right[1], Splat, "grammar.rules.assignment.right.members.1");
AssertGrammarShape(RightList[0].members[1], Splat, "grammar.rules.right_assignment_list.members.0.members.1");

AssertGrammarShape(
	RightList[1].content.members[1].members[1],
	Splat,
	"grammar.rules.right_assignment_list.members.1.members.1"
);

const ValSplat = {type: "ALIAS", content: Clause("_val_splat"), named: true, value: "splat_argument"};

Grammar.rules._val_splat = structuredClone(Grammar.rules.splat_argument);
Grammar.rules._val_splat.content.members[1] = Clause("_arg");
Right[1] = RightList[0].members[1] = RightList[1].content.members[1].members[1] = ValSplat;

// メソッドの本体（`def` から `end` 迄，又は `=` の後の式）は Ruby がクラス・モジュールの定義，`BEGIN`，定数への代入（多重代入・`for` の変数を含む）を拒む
// 元の文法は其れ等を何処でも受理する為，其れ等へ至る規則をメソッドの本体の文脈のコピーとし，コピーから拒む構文を除いて入力のエラーとする
// メソッド・特異メソッドの定義と特異クラスの本体は文脈を改める（特異クラスの本体は拒まない）為，コピーの中でも元の本体の規則を使う
// 仮引数の並び（既定値の式）とヒアドキュメントの本文の補間もメソッドの本体の文脈とし，ヒアドキュメントの本文は外部スキャナーが開始の文脈で分けた語から始める
const Rules = Grammar.rules;
// 括弧の無い実引数を取れない値の後では，空白を挟む定数の参照も同じ演算子で読む
const Scoped = Rules.scope_resolution.content.members[0].members[1].members;
const ScopeOperator = Clause("_scope_operator");

AssertGrammarShape(Scoped[1], {type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "::"}}, "scope_resolution");
Scoped[1] = {type: "CHOICE", members: [Scoped[1], {type: "ALIAS", content: ScopeOperator, named: false, value: "::"}]};

const RejectedInMethod = new Set(["class", "module", "begin_block"]);
const MethodScopes = new Set(["method", "singleton_method", "singleton_class"]);
// 束縛の並びの規則（其の中の左辺は全て束縛の位置）と，束縛の位置をフィールドに持つ規則
const BindingLists = new Set(["_mlhs", "rest_assignment", "destructured_left_assignment", "left_assignment_list"]);
const BindingFields = {_rescue_assignment: "left", assignment: "left", command_assignment: "left", for: "pattern"};

AssertGrammarShape(
	Rules._lhs,
	{type: "PREC_LEFT", content: {type: "CHOICE", members: [Clause("_variable"), {}, {}, {}, Clause("scope_resolution"), {}, {}]}},
	"grammar.rules._lhs"
);

AssertGrammarShape(
	Rules._variable,
	{
		type: "PREC_RIGHT",
		content: {
			type: "CHOICE",
			members: [Clause("self"), Clause("super"), Clause("_nonlocal_variable"), Clause("identifier"), Clause("constant")]
		}
	},
	"grammar.rules._variable"
);

for(const Name of ["return", "break", "next"]) {
	AssertGrammarShape(
		Rules[Name],
		{type: "PREC_LEFT", content: {type: "SEQ", members: [{value: Name}, Optional(Clause("argument_list"))]}},
		"grammar.rules." + Name
	);
}

AssertGrammarShape(Rules.method, {type: "SEQ", members: [{value: "def"}, Clause("_method_rest")]}, "grammar.rules.method");

// 括弧の有る仮引数と括弧の無い仮引数の２つのフィールド
if(JSON.stringify(Rules._method_rest).split("\"type\":\"FIELD\",\"name\":\"parameters\"").length != 3) {
	throw new Error("Grammar shape mismatch at grammar.rules._method_rest parameters");
}

AssertGrammarShape(
	Rules.heredoc_body,
	{
		type: "SEQ",
		members: [
			Clause("_heredoc_body_start"),
			{
				type: "REPEAT",
				content: {type: "CHOICE", members: [Clause("heredoc_content"), Clause("interpolation"), Clause("escape_sequence")]}
			},
			Clause("heredoc_end")
		]
	},
	"grammar.rules.heredoc_body"
);

if(!Grammar.extras.some(Extra => Extra.type === "SYMBOL" && Extra.name === "heredoc_body")) {
	throw new Error("Grammar shape mismatch at grammar.extras heredoc_body");
}

if(
	Grammar.externals.at(-1)?.name !== "_short_interpolation" ||
	!Grammar.externals.some(Token => Token.name === "heredoc_beginning")
) throw new Error("Grammar shape mismatch at grammar.externals");

AssertGrammarShape(
	Rules._call_operator,
	{type: "CHOICE", members: [{value: "."}, {value: "&."}, {type: "IMMEDIATE_TOKEN", content: {value: "::"}}]},
	"grammar.rules._call_operator"
);

// 定数の参照と同じ区切でメソッドも呼べる
Rules._call_operator.members[2] = Scoped[1];

AssertGrammarShape(
	Rules._call.content.members[1],
	{content: Clause("_call_operator")},
	"grammar.rules._call.content.members.1"
);

if(!Rules._call.content.members[2].content.members.some(Member => Member.type === "SYMBOL" && Member.name === "constant")) {
	throw new Error("Grammar shape mismatch at call method constant");
}

for(const [Name, Field] of Object.entries(BindingFields)) {
	if(!JSON.stringify(Rules[Name]).includes(`"type":"FIELD","name":"${Field}"`)) {
		throw new Error(`Grammar shape mismatch at grammar.rules.${Name}`);
	}
}

// 特異メソッドのレシーバーにも為る予約語は，後続の演算子の有無でメソッドの名前と区別する
for(const Member of Rules._variable.content.members) if(Rules[Member.name].type === "STRING") {
	const Name = {type: "ALIAS", content: Member, named: true, value: "identifier"};
	Rules._method_name.members.push(Name);
	Rules.setter.members[0].content.members.push(Name);
}

// `self` とインスタンス変数・クラス変数・グローバル変数は，Ruby が括弧の無い引数を受理しない為，変数の規則から分け，括弧の無い引数を取る呼出の名前から除く
const ValueVariable = Clause("_value_variable");

Rules._value_variable =
{...Rules._variable, content: {type: "CHOICE", members: [Clause("self"), Clause("_nonlocal_variable")]}};

Rules._variable.content.members = [Clause("super"), Clause("identifier"), Clause("constant")];
Rules._lhs.content.members.push(ValueVariable);

for(const Name of ["call", "singleton_method"]) {
	const Text = JSON.stringify(Rules[Name]);
	if(!Text.includes("\"name\":\"_variable\"")) throw new Error(`Grammar shape mismatch at grammar.rules.${Name}`);
	Rules[Name] =
	JSON.parse(Text, (Key, Node) => Node?.name === "_variable" ? {type: "CHOICE", members: [Node, ValueVariable]} : Node);
}

// Ruby は `return`・`break`・`next` の後の `<<` を必ずヒアドキュメントの開始と読む為，外部スキャナーが其の位置を見分ける為の，返される事の無い外部トークンを置く
// 語に密着する括弧も値の式の始まりで，実引数の並びの括弧ではない為，空白の在る形と同じく値の並びだけを取る (`return(-a).b` は `(-a).b` を返す)
const JumpEnd = Clause("_jump_end");

for(const Name of ["return", "break", "next"]) Rules[Name].content.members[1] = Optional(JumpEnd);

// 終端を省ける範囲の演算子の後でも，`/` は右辺の正規表現を始める為，外部スキャナーへ値の開始を伝える
const RangeEnd = Clause("_range_end");
const OpenRange = Rules.range.content.members[2];

AssertGrammarShape(OpenRange, {type: "SEQ", members: [{name: "begin"}, {name: "operator"}]}, "grammar.rules.range.open");
OpenRange.members.push(Optional(RangeEnd));

// 規則の参照する記号の名前
const ReferencesOf = (Node, Found = new Set) => {
	// 規則でない値の返戻
	if(Node === null || typeof Node !== "object") return Found;
	// 参照の収集
	if(Node.type === "SYMBOL") Found.add(Node.name);
	if(Node.content) ReferencesOf(Node.content, Found);
	for(const Member of Node.members ?? []) ReferencesOf(Member, Found);
	// 名前の返戻
	return Found;
};

// 拒む構文と束縛の位置の左辺へ至る規則（文脈を改める規則を越えない）
const Reaching = new Set([...BindingLists, ...Object.keys(BindingFields), "_lhs"]);

for(let IsChanged = true; IsChanged;) {
	IsChanged = false;
	for(const [Name, Rule] of Object.entries(Rules)) {
		if(Reaching.has(Name) || MethodScopes.has(Name) || RejectedInMethod.has(Name)) continue;
		if([...ReferencesOf(Rule)].some(Each => RejectedInMethod.has(Each) || Reaching.has(Each))) {
			Reaching.add(Name);
			IsChanged = true;
		}
	}
}

// コピーの名前（隠れた規則とし，名前の在る規則は元の名前の別名で木に出す）
const CopyName = Name => "_m_" + Name.replace(/^_/, "u_");
const Pending = [];
const Copied = new Set;
// コピーの文脈の左辺（定数でない左辺と定数・定数の経路の左辺に分け，束縛の位置は前者だけとする）と変数（定数でない変数と定数）
const ValueLhs = "_m_u_lhs";
const TargetLhs = "_m_lhs";
const ConstantLhs = "_m_constant_lhs";
const Variable = Clause("_m_variable");
const ConstantVariable = Clause("_m_constant");
// コピーの文脈の属性の呼出（`::` の後の定数は定数の経路として束縛の位置から除き，`.`・`&.` の後の定数は属性の代入として残す）
const AttributeCall = "_m_u_call";
const ConstantCall = "_m_constant_call";
const ScopedCall = "_m_scoped_call";
// コピーの文脈のヒアドキュメントの開始と本文の始まりの語（外部スキャナーの語の並びの末尾に足す）
const MethodHeredocStart = "_m_heredoc_beginning";
const MethodHeredocBodyStart = "_m_heredoc_body_start";
const MethodHeredocStartAs = {type: "ALIAS", content: Clause(MethodHeredocStart), named: true, value: "heredoc_beginning"};

// コピーの文脈の参照への置換
const Rewrite = (Node, IsTarget, IsAliased) => {
	// 規則でない値の返戻
	if(Node === null || typeof Node !== "object") return Node;
	if(Node.type === "SYMBOL") {
		const Name = Node.name;
		// 左辺の返戻（変数は語の後に呼出の実引数と左辺の何方が続くかを元の文法と同じ還元の順で決める為，定数かで分けた規則の選択とする）
		if(Name === "_lhs") return Clause(IsTarget ? TargetLhs : ValueLhs);
		// 変数の返戻
		if(Name === "_variable") return {type: "CHOICE", members: [Variable, ConstantVariable]};
		// 属性の呼出の返戻（呼出の後に実引数と左辺の何方が続いても，語の並びの還元先を１つとする為，演算子と名前の語で分けた規則の選択とする）
		if(Name === "_call") return {type: "CHOICE", members: [Clause(AttributeCall), Clause(ConstantCall), Clause(ScopedCall)]};
		// ヒアドキュメントの開始の返戻（外部スキャナーは此の語で開始した本文をコピーの文脈の本文の始まりの語から始める）
		if(Name === "heredoc_beginning") return IsAliased ? Clause(MethodHeredocStart) : MethodHeredocStartAs;
		// 文脈を改める規則は元の規則の儘のコピーとする（元の規則からコピーの規則への参照を作らない）
		if(MethodScopes.has(Name)) Rules[CopyName(Name)] ??= structuredClone(Rules[Name]);
		// コピーしない規則の返戻
		else if(!Reaching.has(Name)) return Node;
		else if(!Copied.has(Name)) {
			Copied.add(Name);
			Pending.push(Name);
		}
		const Symbol = Clause(CopyName(Name));
		// コピーの参照の返戻
		return Name.startsWith("_") || IsAliased ? Symbol : {type: "ALIAS", content: Symbol, named: true, value: Name};
	}
	// 内側の規則の置換
	const Copy = {...Node};
	if(Node.type === "CHOICE") {
		Copy.members = Node.members.filter(Member => Member.type !== "SYMBOL" || !RejectedInMethod.has(Member.name));
	}
	if(Node.content) Copy.content = Rewrite(Node.content, IsTarget, Node.type === "ALIAS");
	if(Copy.members) Copy.members = Copy.members.map(Member => Rewrite(Member, IsTarget, false));
	// 置換した規則の返戻
	return Copy;
};

// 規則のコピー（束縛の並びの中と束縛のフィールドの左辺は束縛の位置）
const CopyRule = Name => {
	const IsList = BindingLists.has(Name);
	// 規則の中の参照の置換
	const Walk = Node => {
		// 規則でない値の返戻
		if(Node === null || typeof Node !== "object") return Node;
		// 束縛のフィールドの返戻
		if(Node.type === "FIELD" && Node.name === BindingFields[Name]) return {...Node, content: Rewrite(Node.content, true, false)};
		// 参照の返戻
		if(Node.type === "SYMBOL" || Node.type === "ALIAS") return Rewrite(Node, IsList, false);
		// 内側の規則のコピー
		const Copy = {...Node};
		if(Node.type === "CHOICE") {
			Copy.members = Node.members.filter(Member => Member.type !== "SYMBOL" || !RejectedInMethod.has(Member.name));
		}
		if(Node.content) Copy.content = Walk(Node.content);
		if(Copy.members) Copy.members = Copy.members.map(Walk);
		// コピーした規則の返戻
		return Copy;
	};
	// コピーの返戻
	return Walk(Rules[Name]);
};

// メソッドの本体（本体のフィールドと `=` の後の式）
const IntoMethod = Node => {
	// 規則でない値の返戻
	if(Node === null || typeof Node !== "object") return Node;
	// 本体の返戻
	if(
		Node.type === "FIELD" && (Node.name === "body" || Node.name === "parameters") ||
		Node.type === "SYMBOL" && Node.name === "_body_expr"
	) return Rewrite(Node, false, false);
	// 内側の規則の置換
	const Copy = {...Node};
	if(Node.content) Copy.content = IntoMethod(Node.content);
	if(Node.members) Copy.members = Node.members.map(IntoMethod);
	// 置換した規則の返戻
	return Copy;
};

Rules._method_rest = IntoMethod(Rules._method_rest);
Grammar.externals.push(Clause(MethodHeredocStart), Clause(MethodHeredocBodyStart), JumpEnd, ScopeOperator, RangeEnd);

// コピーの文脈で開始したヒアドキュメントの本文（補間をコピーの文脈で読む）
Rules.heredoc_body = {
	type: "CHOICE",
	members: [
		Rules.heredoc_body,
		{
			...Rules.heredoc_body,
			members: [Clause(MethodHeredocBodyStart), Rewrite(Rules.heredoc_body.members[1], false, false), Rules.heredoc_body.members[2]]
		}
	]
};

// 変数と左辺の優先度は元の規則の物とする
Rules._m_variable = {...Rules._variable, content: {type: "CHOICE", members: Rules._variable.content.members.slice(0, 2)}};
Rules._m_constant = {...Rules._variable, content: Rules._variable.content.members[2]};

// 属性の呼出の受手・演算子・名前
const [CallReceiver, CallOperator, CallName] = Rules._call.content.members;

// 演算子と名前を限った属性の呼出のコピー
const CallOf = (Operator, Name) => (
	{
		...Rules._call,
		content: {
			type: "SEQ",
			members: [Rewrite(CallReceiver, false, false), {...CallOperator, content: Operator}, {...CallName, content: Name}]
		}
	}
);

Rules[AttributeCall] = CallOf(
	CallOperator.content,
	{type: "CHOICE", members: CallName.content.members.filter(Member => Member.type !== "SYMBOL" || Member.name !== "constant")}
);

Rules[ConstantCall] = CallOf({type: "CHOICE", members: Rules._call_operator.members.slice(0, 2)}, Clause("constant"));
Rules[ScopedCall] = CallOf(Rules._call_operator.members[2], Clause("constant"));

// 左辺のコピーの呼出の参照
const CallAs = Name => ({type: "ALIAS", content: Clause(Name), named: true, value: "call"});

Rules[TargetLhs] = {
	...Rules._lhs,
	content: {
		type: "CHOICE",
		members: [
			Variable,
			...Rules._lhs.content.members.filter(
				Member => !["_variable", "scope_resolution", "_call"].includes(Member.content?.name ?? Member.name)
			).map(Member => Rewrite(Member, false, false)),
			CallAs(AttributeCall),
			CallAs(ConstantCall)
		]
	}
};

Rules[ConstantLhs] = {
	...Rules._lhs,
	content: {type: "CHOICE", members: [ConstantVariable, Rewrite(Clause("scope_resolution"), false, false), CallAs(ScopedCall)]}
};

Rules[ValueLhs] = {type: "CHOICE", members: [Clause(TargetLhs), Clause(ConstantLhs)]};

for(let At = 0; At < Pending.length; ++At) Rules[CopyName(Pending[At])] = CopyRule(Pending[At]);

// 括弧の無い呼出を本体とする定義は，呼出と同じく式の位置だけに置ける
const [MethodName, MethodBody] = Rules._method_rest.members;
const Parameters = MethodBody.members[1].members[0];

const Command = {
	type: "CHOICE",
	members: Rules._m_u_expression.members.filter(Member => ["call", "yield"].includes(Member.content?.value ?? Member.value))
};

Rules._command_method_rest = {
	type: "SEQ",
	members: [MethodName, Optional(Parameters), {type: "STRING", value: "="}, {type: "FIELD", name: "body", content: Command}]
};

for(const Name of ["method", "singleton_method"]) {
	const Method = structuredClone(Rules[Name]);
	Method.members[Method.members.length - 1] = Clause("_command_method_rest");
	Rules["_command_" + Name] = Method;
	for(const Expression of [Rules._expression, Rules._m_u_expression]) {
		Expression.members.push({type: "ALIAS", content: Clause("_command_" + Name), named: true, value: Name});
	}
}

delete Rules._body_expr;
// 元の文法が展開する規則はコピーも展開する
Grammar.inline.push(...Grammar.inline.filter(Name => Copied.has(Name)).map(CopyName));

// 外部スキャナーへのコピーの文脈のヒアドキュメントの語の追加（開始の語を受ける文脈で開始したヒアドキュメントの本文を，コピーの文脈の本文の始まりの語から始める）
// 識別子の字・補間の開始・ヒアドキュメントの終わりは，狭い型へ縮めないコードポイントで判定する（`Ł` の下位８ビットは `A` と同じ）
// ヒアドキュメントの語は，コードポイントを７ビット毎に分けて記録し，ASCII の語の記録の長さを変えない
// 引用符の無い語は，Ruby のトークンの規則と同じく ASCII の外の全ての文字を含む (`<<~終`)
// 終わりの行は，Ruby のトークンの規則と同じく語だけの行に限る（補間・エスケープの後，後に空白の在る語，続けて並ぶ語は本文）
// 本文の途中から始まる走査が行の途中を行頭と読まない様に，次のトークンが終わりの行かをヒアドキュメント毎に記録する
// 行継続で終わる行の途中で別の本文へ移る時も，次の行を行頭と読まない様に，行継続をヒアドキュメント毎に記録する
// `\` に続く CRLF は１つの行継続として，補間を始めない `#` は次の字に依らず本文の字として，何れも本文に含める
// `<<` は，Ruby のトークンの規則と同じく，値の後と，前に空白の無い名前の後ではシフトと読む（名前がローカル変数かは見分けず，前に空白の在る名前の後ではヒアドキュメントの開始と読む）
// 開いたヒアドキュメントの本文は，Ruby のトークンの規則と同じく，開いた行の終わりから始まる（補間・文字列の中で開いた物も，外側の本文と文字列の途中の行の終わりで始まり，外側の残りは内側の本文の後に続く）
// 行継続の後の改行からも本文を始める
// 上流の関数の中へ差し込む断片は，置換前の原文との照合を保ち上流の関数の中で書方が混ざらない様に，上流のインデント・空白・名前の書方に合わせる
const ScannerPath = Path.join(Path.dirname(Src), "scanner.c");
let Scanner;

if(FileSystem.existsSync(ScannerPath)) {
	Scanner = FileSystem.readFileSync(ScannerPath, "UTF-8").replace(/\r\n?/g, "\n");
	for(
		const [Before, After, Count] of [
			[
				"    SHORT_INTERPOLATION,\n\n    NONE\n",
				"    SHORT_INTERPOLATION,\n    METHOD_HEREDOC_START,\n    METHOD_HEREDOC_BODY_START,\n    JUMP_END,\n    SCOPE_OPERATOR,\n    RANGE_END,\n\n    NONE\n",
				1
			],
			[
				"        case ':':\n            if (valid_symbols[SYMBOL_START]) {",
				"        case ':':\n" +
				"            if (valid_symbols[SCOPE_OPERATOR] && !valid_symbols[SYMBOL_START] && scanner->has_leading_whitespace) {\n" +
				"                advance(lexer);\n                if (lexer->lookahead != ':') return false;\n" +
				"                advance(lexer);\n                lexer->result_symbol = SCOPE_OPERATOR;\n                return true;\n" +
				"            }\n            if (valid_symbols[SYMBOL_START]) {",
				1
			],
			[
				"if (valid_symbols[FORWARD_SLASH]) {\n                if (!scanner->has_leading_whitespace)",
				"if (valid_symbols[FORWARD_SLASH] && !valid_symbols[RANGE_END]) {\n                if (!scanner->has_leading_whitespace)",
				1
			],
			// 文字列は値の後にも連結出来る為，括弧の無い実引数の開始はシンボルを式として読めるかで判定する
			[
				"!scanner->has_leading_whitespace || !valid_symbols[STRING_START]",
				"!scanner->has_leading_whitespace || !valid_symbols[SYMBOL_START]",
				1
			],
			[
				"    bool started;\n} Heredoc;\n",
				"    bool started;\n    bool in_method;\n    bool is_end_next;\n    bool is_line_continued;\n} Heredoc;\n",
				1
			],
			// １段は種別・補間の可否と開閉の区切・深さで保存し，既出の並びは距離と長さの２バイトで保存する（整形仕様 5.5，5.6）
			// 深さは下位から７ビット毎に１バイトとし，第７ビットで続きを示す
			// 第６ビット（下位を第０ビットとする）で参照を区別し，下位６ビットで６４段前迄を指す
			// 重なる参照は周期の繰返を表す
			[
				"    if (scanner->literal_stack.size * 5 + 2 >= TREE_SITTER_SERIALIZATION_BUFFER_SIZE) {\n        return 0;\n    }\n\n" +
				"    buffer[size++] = (char)scanner->literal_stack.size;\n",
				"    _Static_assert(NONE < 64, \"Literal types must fit in six bits\");\n    uint8_t runs = 0;\n    size++;\n",
				1
			],
			["        buffer[size++] = literal->type;\n", `        if (runs == UINT8_MAX) return 0;
        runs++;
        unsigned distance = 0, length = 0;
        for (unsigned back = 1; back <= i && back <= 64; back++) {
            unsigned count = 0;
            while (count < UINT8_MAX && i + count < scanner->literal_stack.size) {
                const Literal *left = array_get(&scanner->literal_stack, i + count - back);
                const Literal *right = array_get(&scanner->literal_stack, i + count);
                if (left->type != right->type || left->allows_interpolation != right->allows_interpolation ||
                    left->open_delimiter != right->open_delimiter || left->close_delimiter != right->close_delimiter ||
                    left->nesting_depth != right->nesting_depth) break;
                count++;
            }
            if (count > length) {
                distance = back;
                length = count;
                if (length == UINT8_MAX || i + length == scanner->literal_stack.size) break;
            }
        }
        if (size + (length ? 2 : 3 + 5) + 1 > TREE_SITTER_SERIALIZATION_BUFFER_SIZE) return 0;
        if (length) {
            buffer[size++] = (char)(64 | (distance - 1));
            buffer[size++] = (char)length;
            i += length - 1;
            continue;
        }
        buffer[size++] = (char)(literal->type | (literal->allows_interpolation << 7));
`, 1],
			["        buffer[size++] = (char)literal->allows_interpolation;\n    }\n", "    }\n    buffer[0] = (char)runs;\n", 1],
			["        buffer[size++] = (char)literal->nesting_depth;\n", `        uint32_t depth = literal->nesting_depth;
        for (; depth > 0x7F; depth >>= 7) buffer[size++] = (char)(depth | 0x80);
        buffer[size++] = (char)depth;
`, 1],
			["        literal.nesting_depth = (unsigned char)buffer[size++];\n", `        uint8_t part;
        uint32_t depth = 0;
        unsigned shift = 0;
        for (; (part = (uint8_t)buffer[size++]) > 0x7F; shift += 7) depth |= (part & 0x7Fu) << shift;
        literal.nesting_depth = (int32_t)(depth | ((uint32_t)part << shift));
`, 1],
			["        literal.type = (TokenType)(buffer[size++]);\n", `        uint8_t flags = (uint8_t)buffer[size++];
        if (flags & 64) {
            unsigned distance = (flags & 63) + 1;
            unsigned count = (uint8_t)buffer[size++];
            while (count--) {
                literal = *array_get(&scanner->literal_stack, scanner->literal_stack.size - distance);
                array_push(&scanner->literal_stack, literal);
            }
            continue;
        }
        literal.type = (TokenType)(flags & 63);
        literal.allows_interpolation = flags >> 7;
`, 1],
			["        literal.allows_interpolation = buffer[size++];\n", "", 1],
			["if (size + 3 + sizeof(uint32_t) + heredoc->word.size", "if (size + 6 + sizeof(uint32_t) + heredoc->word.size", 1],
			[
				"        buffer[size++] = (char)heredoc->started;\n",
				"        buffer[size++] = (char)heredoc->started;\n        buffer[size++] = (char)heredoc->in_method;\n" +
				"        buffer[size++] = (char)heredoc->is_end_next;\n        buffer[size++] = (char)heredoc->is_line_continued;\n",
				1
			],
			[
				"        heredoc.started = buffer[size++];\n",
				"        heredoc.started = buffer[size++];\n        heredoc.in_method = buffer[size++];\n" +
				"        heredoc.is_end_next = buffer[size++];\n        heredoc.is_line_continued = buffer[size++];\n",
				1
			],
			// 改ページ文字と垂直タブも，行の中の空白である
			[
				"            case ' ':\n            case '\\t':\n                skip(scanner, lexer);\n",
				"            case ' ':\n            case '\\t':\n            case '\\f':\n            case '\\v':\n                skip(scanner, lexer);\n",
				1
			],
			[
				"static inline bool scan_whitespace(Scanner *scanner, TSLexer *lexer, const bool *valid_symbols) {\n" +
				"    bool heredoc_body_start_is_valid = scanner->open_heredocs.size > 0 && !scanner->open_heredocs.contents[0].started &&\n" +
				"                                       valid_symbols[HEREDOC_BODY_START];\n",
				"static inline bool is_heredoc_pending(const Scanner *scanner) {\n" +
				"    return scanner->open_heredocs.size > 0 && !scanner->open_heredocs.contents[0].started;\n}\n\n" +
				"static inline bool is_heredoc_body_next(const Scanner *scanner, const TSLexer *lexer) {\n" +
				"    return (lexer->lookahead == '\\n' || lexer->lookahead == '\\r') && is_heredoc_pending(scanner);\n}\n\n" +
				"static inline TokenType heredoc_body_start(const Scanner *scanner) {\n" +
				"    return scanner->open_heredocs.contents[0].in_method ? METHOD_HEREDOC_BODY_START : HEREDOC_BODY_START;\n}\n\n" +
				"static inline bool start_heredoc_body(Scanner *scanner, TSLexer *lexer) {\n" +
				"    lexer->result_symbol = heredoc_body_start(scanner);\n    scanner->open_heredocs.contents[0].started = true;\n" +
				"    return true;\n}\n\n" +
				"static inline bool scan_whitespace(Scanner *scanner, TSLexer *lexer, const bool *valid_symbols) {\n" +
				"    bool heredoc_body_start_is_valid = is_heredoc_pending(scanner) && valid_symbols[heredoc_body_start(scanner)];\n",
				1
			],
			[
				"                    lexer->result_symbol = HEREDOC_BODY_START;\n" +
				"                    scanner->open_heredocs.contents[0].started = true;\n                    return true;\n",
				"                    return start_heredoc_body(scanner, lexer);\n",
				2
			],
			[
				"            case '\\\\':\n                advance(lexer);\n",
				"            case '\\\\':\n                skip(scanner, lexer);\n                if (heredoc_body_start_is_valid && is_heredoc_body_next(scanner, lexer)) {\n" +
				"                    return start_heredoc_body(scanner, lexer);\n                }\n",
				1
			],
			[
				"            array_push(&scanner->open_heredocs, heredoc);\n            lexer->result_symbol = HEREDOC_START;\n",
				"            heredoc.in_method = valid_symbols[METHOD_HEREDOC_START] && !valid_symbols[HEREDOC_START];\n" +
				"            array_insert(&scanner->open_heredocs, started_heredoc_index(scanner), heredoc);\n" +
				"            lexer->result_symbol = heredoc.in_method ? METHOD_HEREDOC_START : HEREDOC_START;\n",
				1
			],
			[
				"        if (lexer->lookahead == '<') {\n            advance(lexer);\n            if (lexer->lookahead != '<') {\n",
				"        if (lexer->lookahead == '<') {\n            if (valid_symbols[BINARY_STAR] && !valid_symbols[JUMP_END] &&\n" +
				"                (!scanner->has_leading_whitespace ||\n" +
				"                 (!valid_symbols[HEREDOC_START] && !valid_symbols[METHOD_HEREDOC_START]))) {\n" +
				"                return false;\n            }\n            advance(lexer);\n            if (lexer->lookahead != '<') {\n",
				1
			],
			[
				"static inline bool is_iden_char(char c) {\n    return memchr(",
				"static inline bool is_iden_char(int32_t c) {\n    return c > 0x7F || memchr(",
				1
			],
			["is_iden_char((char)lexer->lookahead)", "is_iden_char(lexer->lookahead)", 3],
			["    char start = (char)lexer->lookahead;\n", "    int32_t start = lexer->lookahead;\n", 1],
			["            if (strchr(", "            if (lexer->lookahead <= 0x7F && strchr(", 1],
			[
				"static inline void scan_heredoc_word(TSLexer *lexer, Heredoc *heredoc) {\n",
				"static inline void push_code_point(String *word, uint32_t c) {\n    for (; c > 0x7F; c >>= 7) {\n" +
				"        array_push(word, (char)(c | 0x80));\n    }\n    array_push(word, (char)c);\n}\n\n" +
				"static inline int32_t read_code_point(const String *word, size_t *position) {\n    uint32_t c = 0;\n" +
				"    for (unsigned shift = 0;; shift += 7) {\n        uint32_t bits = (uint8_t)word->contents[(*position)++];\n" +
				"        c |= (bits & 0x7F) << shift;\n        if (bits <= 0x7F) {\n            return (int32_t)c;\n        }\n    }\n}\n\n" +
				"static inline bool is_heredoc_word_char(int32_t c) { return iswalnum(c) || c == '_' || c > 0x7F; }\n\n" +
				"static inline uint32_t started_heredoc_index(const Scanner *scanner) {\n    uint32_t index = 0;\n" +
				"    while (index < scanner->open_heredocs.size && !scanner->open_heredocs.contents[index].started) {\n        index++;\n    }\n" +
				"    return index;\n}\n\nstatic inline void scan_heredoc_word(TSLexer *lexer, Heredoc *heredoc) {\n",
				1
			],
			["array_push(&word, lexer->lookahead);\n", "push_code_point(&word, lexer->lookahead);\n", 3],
			[
				"            if (iswalnum(lexer->lookahead) || lexer->lookahead == '_') {\n                push_code_point(",
				"            if (is_heredoc_word_char(lexer->lookahead)) {\n                push_code_point(",
				1
			],
			[
				"                while (iswalnum(lexer->lookahead) || lexer->lookahead == '_') {\n                    push_code_point(",
				"                while (is_heredoc_word_char(lexer->lookahead)) {\n                    push_code_point(",
				1
			],
			[
				"        if (lexer->lookahead == *array_get(&heredoc->word, position_in_word) && look_for_heredoc_end) {\n" +
				"            advance(lexer);\n            position_in_word++;\n",
				"        size_t next_position = position_in_word;\n" +
				"        if (look_for_heredoc_end && lexer->lookahead == read_code_point(&heredoc->word, &next_position)) {\n" +
				"            advance(lexer);\n            position_in_word = next_position;\n",
				1
			],
			[
				"    Heredoc *heredoc = array_get(&scanner->open_heredocs, 0);\n",
				"    uint32_t index = started_heredoc_index(scanner);\n    if (index == scanner->open_heredocs.size) {\n        return false;\n    }\n" +
				"    Heredoc *heredoc = array_get(&scanner->open_heredocs, index);\n",
				1
			],
			["array_erase(&scanner->open_heredocs, 0);\n", "array_erase(&scanner->open_heredocs, index);\n", 2],
			[
				"    bool look_for_heredoc_end = true;\n    bool has_content = false;\n\n    for (;;) {\n",
				"    bool look_for_heredoc_end = heredoc->is_end_next;\n    bool has_content = false;\n    heredoc->is_end_next = false;\n\n" +
				"    for (;;) {\n        if (is_heredoc_body_next(scanner, lexer)) {\n            if (has_content) {\n" +
				"                lexer->mark_end(lexer);\n                lexer->result_symbol = HEREDOC_CONTENT;\n                return true;\n" +
				"            }\n            return start_heredoc_body(scanner, lexer);\n        }\n",
				1
			],
			[
				"            while (lexer->lookahead == ' ' || lexer->lookahead == '\\t') {\n                advance(lexer);\n            }\n" +
				"            if (lexer->lookahead == '\\n' || lexer->lookahead == '\\r') {\n                if (has_content) {\n",
				"            if (lexer->lookahead == '\\n' || lexer->lookahead == '\\r' || lexer->eof(lexer)) {\n" +
				"                if (has_content) {\n                    heredoc->is_end_next = true;\n",
				1
			],
			[
				"            has_content = true;\n            position_in_word = 0;\n        }\n",
				"            has_content = true;\n            position_in_word = 0;\n            look_for_heredoc_end = false;\n" +
				"            lexer->mark_end(lexer);\n        }\n",
				1
			],
			[
				"            if (heredoc->allows_interpolation && lexer->lookahead == '\\\\') {\n                if (has_content) {\n" +
				"                    lexer->result_symbol = HEREDOC_CONTENT;\n                    return true;\n                }\n                return false;\n",
				"            if (heredoc->allows_interpolation && lexer->lookahead == '\\\\') {\n                if (has_content) {\n" +
				"                    lexer->result_symbol = HEREDOC_CONTENT;\n                    return true;\n                }\n                advance(lexer);\n" +
				"                if (is_heredoc_body_next(scanner, lexer)) {\n                    heredoc->is_line_continued = true;\n" +
				"                    has_content = true;\n                    continue;\n" +
				"                }\n                if (lexer->lookahead != '\\r') {\n                    return false;\n                }\n                advance(lexer);\n" +
				"                if (lexer->lookahead != '\\n') {\n                    return false;\n                }\n                advance(lexer);\n" +
				"                has_content = true;\n                lexer->mark_end(lexer);\n                continue;\n",
				1
			],
			[
				"                has_content = true;\n                look_for_heredoc_end = true;\n",
				"                has_content = true;\n                look_for_heredoc_end = !heredoc->is_line_continued;\n" +
				"                heredoc->is_line_continued = false;\n",
				1
			],
			[
				"    bool stop_on_space = literal->type == SYMBOL_ARRAY_START || literal->type == STRING_ARRAY_START;\n\n    for (;;) {\n",
				"    bool stop_on_space = literal->type == SYMBOL_ARRAY_START || literal->type == STRING_ARRAY_START;\n\n    for (;;) {\n" +
				"        if (is_heredoc_body_next(scanner, lexer)) {\n            if (has_content) {\n                lexer->mark_end(lexer);\n" +
				"                lexer->result_symbol = STRING_CONTENT;\n                return true;\n            }\n" +
				"            return start_heredoc_body(scanner, lexer);\n        }\n",
				1
			],
			[
				"                lexer->result_symbol = STRING_CONTENT;\n                return true;\n            }\n            return false;\n        }\n" +
				"        if (lexer->lookahead == literal->close_delimiter) {\n",
				"                lexer->result_symbol = STRING_CONTENT;\n                return true;\n            }\n" +
				"            while (is_heredoc_pending(scanner) && (lexer->lookahead == ' ' || lexer->lookahead == '\\t')) {\n" +
				"                skip(scanner, lexer);\n            }\n" +
				"            return is_heredoc_body_next(scanner, lexer) && start_heredoc_body(scanner, lexer);\n        }\n" +
				"        if (lexer->lookahead == literal->close_delimiter) {\n",
				1
			],
			[
				"                    lexer->result_symbol = STRING_CONTENT;\n                    return true;\n                }\n" +
				"                return false;\n            }\n            advance(lexer);\n            advance(lexer);\n",
				"                    lexer->result_symbol = STRING_CONTENT;\n                    return true;\n                }\n            }\n" +
				"            advance(lexer);\n            if (!is_heredoc_body_next(scanner, lexer)) {\n" +
				"                if (literal->allows_interpolation) {\n                    return false;\n                }\n" +
				"                advance(lexer);\n            }\n",
				1
			],
			[
				"                if (scan_short_interpolation(lexer, has_content, HEREDOC_CONTENT)) {\n                    return true;\n                }\n",
				"                if (scan_short_interpolation(lexer, has_content, HEREDOC_CONTENT)) {\n                    return true;\n                }\n" +
				"                has_content = true;\n                lexer->mark_end(lexer);\n",
				1
			],
			// `?` で終わる名前も，密着するコロン迄を１つのラベルとして読む (`f(defined?:x)`)
			[
				"        if (valid_symbols[HASH_KEY_SYMBOL] && lexer->lookahead == ':') {\n",
				"        if (valid_symbols[HASH_KEY_SYMBOL] && lexer->lookahead == '?') {\n            advance(lexer);\n" +
				"            if (lexer->lookahead != ':') {\n                return false;\n            }\n        }\n" +
				"        if (valid_symbols[HASH_KEY_SYMBOL] && lexer->lookahead == ':') {\n",
				1
			]
		]
	) {
		if(Scanner.split(Before).length != Count + 1) throw new Error("Ruby scanner shape mismatch at " + Before);
		Scanner = Scanner.replaceAll(Before, () => After);
	}
}

// 拡張した文法の出力
FileSystem.mkdirSync(Output, {recursive: true});
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
