import { AssertGrammarShape } from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));
// 予約語を受理するメソッドの名前と仮引数・パターンのキーの位置（予約語の無い文脈で包む識別子）
const Identifier = { type: "SYMBOL", name: "identifier" };
const CallMethod = { type: "FIELD", name: "method", content: { type: "CHOICE" } };

AssertGrammarShape(Grammar, { word: "identifier", reserved: undefined }, "grammar");

AssertGrammarShape(
	Grammar.rules._call,
	{ type: "PREC_LEFT", content: { type: "SEQ", members: [{ name: "receiver" }, { name: "operator" }, CallMethod] } },
	"grammar.rules._call"
);

AssertGrammarShape(
	Grammar.rules._chained_command_call,
	{ type: "SEQ", members: [{ name: "receiver" }, { name: "operator" }, CallMethod] },
	"grammar.rules._chained_command_call"
);

AssertGrammarShape(Grammar.rules._method_name.members[0], Identifier, "grammar.rules._method_name.members.0");

AssertGrammarShape(
	Grammar.rules.setter,
	{ type: "SEQ", members: [{ type: "FIELD", name: "name", content: Identifier }, { type: "IMMEDIATE_TOKEN" }] },
	"grammar.rules.setter"
);

AssertGrammarShape(
	Grammar.rules.keyword_parameter.content.members[0],
	{ type: "FIELD", name: "name", content: Identifier },
	"grammar.rules.keyword_parameter.content.members.0"
);

AssertGrammarShape(
	Grammar.rules.keyword_pattern.content.members[0],
	{ type: "FIELD", name: "key", content: { type: "CHOICE" } },
	"grammar.rules.keyword_pattern.content.members.0"
);

AssertGrammarShape(
	Grammar.rules.keyword_pattern.content.members[0].content.members[0],
	{ type: "ALIAS", content: Identifier, value: "hash_key_symbol" },
	"grammar.rules.keyword_pattern.content.members.0.content.members.0"
);

// 名前の規則への参照
const Clause = Name => ({ type: "SYMBOL", name: Name });
const AnyClause = { type: "CHOICE", members: [Clause("rescue"), Clause("else"), Clause("ensure")] };

AssertGrammarShape(
	Grammar.rules._body_statement,
	{
		type: "CHOICE",
		members: [
			{ type: "SEQ", members: [Clause("_statements"), { type: "REPEAT", content: AnyClause }] },
			{
				type: "SEQ",
				members: [{ type: "CHOICE", members: [Clause("_statements"), { type: "BLANK" }] }, { type: "REPEAT1", content: AnyClause }]
			}
		]
	},
	"grammar.rules._body_statement"
);

AssertGrammarShape(Grammar.rules.case.members[3], { type: "REPEAT", content: Clause("when") }, "grammar.rules.case.members.3");

// 省略出来る要素
const Optional = Content => ({ type: "CHOICE", members: [Content, { type: "BLANK" }] });

// 本体の節は Ruby の構文の通り `rescue` の並び，`rescue` の後だけの `else`，最後の `ensure` の順とし，`rescue` の無い `else` (`def t; a; else; b; end`) と順・数の違う節を入力のエラーとする
const Clauses = {
	type: "CHOICE",
	members: [
		{
			type: "SEQ",
			members: [{ type: "REPEAT1", content: Clause("rescue") }, Optional(Clause("else")), Optional(Clause("ensure"))]
		},
		Clause("ensure")
	]
};

Grammar.rules._body_statement =
{ type: "CHOICE", members: [{ type: "SEQ", members: [Clause("_statements"), Optional(Clauses)] }, Clauses] };

// `case` の式は `when` の節を１つ以上持ち，`when` の無い `case` (`case x; end`) を入力のエラーとする
Grammar.rules.case.members[3] = { type: "REPEAT1", content: Clause("when") };
// Ruby の予約語 (`end`, `when` 等) を，其の語を受理しない位置でも識別子として読まない（`__FILE__` 等は元の文法が正しい式の位置でも識別子と読み，予約すると正しい入力の木を変える為に含めない）
Grammar.reserved = JSON.parse(FileSystem.readFileSync(new URL("reserved-ruby.json", import.meta.url), "utf8")).reserved;

// 予約語の無い文脈で包んだ識別子
const Unreserved = Content => ({ type: "RESERVED", content: Content, context_name: "properties" });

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
Grammar.rules.setter.members[0].content = Unreserved(Grammar.rules.setter.members[0].content);

Grammar.rules.keyword_parameter.content.members[0].content =
Unreserved(Grammar.rules.keyword_parameter.content.members[0].content);

const PatternKey = Grammar.rules.keyword_pattern.content.members[0].content.members[0];

PatternKey.content = Unreserved(PatternKey.content);

// メソッドの本体（`def` から `end` 迄，又は `=` の後の式）は Ruby がクラス・モジュールの定義，`BEGIN`，定数への代入（多重代入・`for` の変数を含む）を拒む
// 元の文法は其れ等を何処でも受理する為，其れ等へ至る規則をメソッドの本体の文脈のコピーとし，コピーから拒む構文を除いて入力のエラーとする
// メソッド・特異メソッドの定義と特異クラスの本体は文脈を改める（特異クラスの本体は拒まない）為，コピーの中でも元の本体の規則を使う
// 仮引数の並び（既定値の式）とヒアドキュメントの本文の補間もメソッドの本体の文脈とし，ヒアドキュメントの本文は外部スキャナーが開始の文脈で分けた語から始める
const Rules = Grammar.rules;
const RejectedInMethod = new Set(["class", "module", "begin_block"]);
const MethodScopes = new Set(["method", "singleton_method", "singleton_class"]);
// 束縛の並びの規則（其の中の左辺は全て束縛の位置）と，束縛の位置をフィールドに持つ規則
const BindingLists = new Set(["_mlhs", "rest_assignment", "destructured_left_assignment", "left_assignment_list"]);
const BindingFields = { assignment: "left", command_assignment: "left", for: "pattern" };

AssertGrammarShape(
	Rules._lhs,
	{
		type: "PREC_LEFT",
		content: { type: "CHOICE", members: [Clause("_variable"), {}, {}, {}, Clause("scope_resolution"), {}, {}] }
	},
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

AssertGrammarShape(Rules.method, { type: "SEQ", members: [{ value: "def" }, Clause("_method_rest")] }, "grammar.rules.method");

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
				content: { type: "CHOICE", members: [Clause("heredoc_content"), Clause("interpolation"), Clause("escape_sequence")] }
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
	{ type: "CHOICE", members: [{ value: "." }, { value: "&." }, { type: "IMMEDIATE_TOKEN", content: { value: "::" } }] },
	"grammar.rules._call_operator"
);

AssertGrammarShape(
	Rules._call.content.members[1],
	{ content: Clause("_call_operator") },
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
const MethodHeredocStartAs = { type: "ALIAS", content: Clause(MethodHeredocStart), named: true, value: "heredoc_beginning" };

// コピーの文脈の参照への置換
const Rewrite = (Node, IsTarget, IsAliased) => {
	// 規則でない値の返戻
	if(Node === null || typeof Node !== "object") return Node;
	if(Node.type === "SYMBOL") {
		const Name = Node.name;
		// 左辺の返戻（変数は語の後に呼出の実引数と左辺の何方が続くかを元の文法と同じ還元の順で決める為，定数かで分けた規則の選択とする）
		if(Name === "_lhs") return Clause(IsTarget ? TargetLhs : ValueLhs);
		// 変数の返戻
		if(Name === "_variable") return { type: "CHOICE", members: [Variable, ConstantVariable] };
		// 属性の呼出の返戻（呼出の後に実引数と左辺の何方が続いても，語の並びの還元先を１つとする為，演算子と名前の語で分けた規則の選択とする）
		if(Name === "_call") return { type: "CHOICE", members: [Clause(AttributeCall), Clause(ConstantCall), Clause(ScopedCall)] };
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
		return Name.startsWith("_") || IsAliased ? Symbol : { type: "ALIAS", content: Symbol, named: true, value: Name };
	}
	// 内側の規則の置換
	const Copy = { ...Node };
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
		if(Node.type === "FIELD" && Node.name === BindingFields[Name]) return { ...Node, content: Rewrite(Node.content, true, false) };
		// 参照の返戻
		if(Node.type === "SYMBOL" || Node.type === "ALIAS") return Rewrite(Node, IsList, false);
		// 内側の規則のコピー
		const Copy = { ...Node };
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
	const Copy = { ...Node };
	if(Node.content) Copy.content = IntoMethod(Node.content);
	if(Node.members) Copy.members = Node.members.map(IntoMethod);
	// 置換した規則の返戻
	return Copy;
};

Rules._method_rest = IntoMethod(Rules._method_rest);
Grammar.externals.push(Clause(MethodHeredocStart), Clause(MethodHeredocBodyStart));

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
Rules._m_variable = { ...Rules._variable, content: { type: "CHOICE", members: Rules._variable.content.members.slice(0, 4) } };
Rules._m_constant = { ...Rules._variable, content: Rules._variable.content.members[4] };

// 属性の呼出の受手・演算子・名前
const [CallReceiver, CallOperator, CallName] = Rules._call.content.members;

// 演算子と名前を限った属性の呼出のコピー
const CallOf = (Operator, Name) => (
	{
		...Rules._call,
		content: {
			type: "SEQ",
			members: [Rewrite(CallReceiver, false, false), { ...CallOperator, content: Operator }, { ...CallName, content: Name }]
		}
	}
);

Rules[AttributeCall] = CallOf(
	CallOperator.content,
	{ type: "CHOICE", members: CallName.content.members.filter(Member => Member.type !== "SYMBOL" || Member.name !== "constant") }
);

Rules[ConstantCall] = CallOf({ type: "CHOICE", members: Rules._call_operator.members.slice(0, 2) }, Clause("constant"));
Rules[ScopedCall] = CallOf(Rules._call_operator.members[2], Clause("constant"));

// 左辺のコピーの呼出の参照
const CallAs = Name => ({ type: "ALIAS", content: Clause(Name), named: true, value: "call" });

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
	content: { type: "CHOICE", members: [ConstantVariable, Rewrite(Clause("scope_resolution"), false, false), CallAs(ScopedCall)] }
};

Rules[ValueLhs] = { type: "CHOICE", members: [Clause(TargetLhs), Clause(ConstantLhs)] };

for(let At = 0; At < Pending.length; ++At) Rules[CopyName(Pending[At])] = CopyRule(Pending[At]);

delete Rules._body_expr;
// 元の文法が展開する規則はコピーも展開する
Grammar.inline.push(...Grammar.inline.filter(Name => Copied.has(Name)).map(CopyName));

// 外部スキャナーへのコピーの文脈のヒアドキュメントの語の追加（開始の語を受ける文脈で開始したヒアドキュメントの本文を，コピーの文脈の本文の始まりの語から始める）
// 上流の関数の中へ差し込む断片は，置換前の原文との照合を保ち上流の関数の中で書方が混ざらない様に，上流のインデント・空白・名前の書方に合わせる
const ScannerPath = Path.join(Path.dirname(Src), "scanner.c");
let Scanner;

if(FileSystem.existsSync(ScannerPath)) {
	Scanner = FileSystem.readFileSync(ScannerPath, "utf8").replace(/\r\n?/g, "\n");
	for(
		const [Before, After, Count] of [
			[
				"    SHORT_INTERPOLATION,\n\n    NONE\n",
				"    SHORT_INTERPOLATION,\n    METHOD_HEREDOC_START,\n    METHOD_HEREDOC_BODY_START,\n\n    NONE\n",
				1
			],
			["    bool started;\n} Heredoc;\n", "    bool started;\n    bool in_method;\n} Heredoc;\n", 1],
			["if (size + 3 + sizeof(uint32_t) + heredoc->word.size", "if (size + 4 + sizeof(uint32_t) + heredoc->word.size", 1],
			[
				"        buffer[size++] = (char)heredoc->started;\n",
				"        buffer[size++] = (char)heredoc->started;\n        buffer[size++] = (char)heredoc->in_method;\n",
				1
			],
			[
				"        heredoc.started = buffer[size++];\n",
				"        heredoc.started = buffer[size++];\n        heredoc.in_method = buffer[size++];\n",
				1
			],
			[
				"    bool heredoc_body_start_is_valid = scanner->open_heredocs.size > 0 && !scanner->open_heredocs.contents[0].started &&\n" +
				"                                       valid_symbols[HEREDOC_BODY_START];\n",
				"    TokenType heredoc_body_start =\n" +
				"        scanner->open_heredocs.size > 0 && scanner->open_heredocs.contents[0].in_method ? METHOD_HEREDOC_BODY_START : HEREDOC_BODY_START;\n" +
				"    bool heredoc_body_start_is_valid = scanner->open_heredocs.size > 0 && !scanner->open_heredocs.contents[0].started &&\n" +
				"                                       valid_symbols[heredoc_body_start];\n",
				1
			],
			[
				"                    lexer->result_symbol = HEREDOC_BODY_START;\n",
				"                    lexer->result_symbol = heredoc_body_start;\n",
				2
			],
			[
				"            array_push(&scanner->open_heredocs, heredoc);\n            lexer->result_symbol = HEREDOC_START;\n",
				"            heredoc.in_method = valid_symbols[METHOD_HEREDOC_START] && !valid_symbols[HEREDOC_START];\n" +
				"            array_push(&scanner->open_heredocs, heredoc);\n" +
				"            lexer->result_symbol = heredoc.in_method ? METHOD_HEREDOC_START : HEREDOC_START;\n",
				1
			]
		]
	) {
		if(Scanner.split(Before).length != Count + 1) throw new Error("Ruby scanner shape mismatch at " + Before);
		Scanner = Scanner.replaceAll(Before, () => After);
	}
}

// 拡張した文法の出力
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
