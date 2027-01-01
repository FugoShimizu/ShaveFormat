import {AssertGrammarShape} from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 一括宣言の最後の指定は，閉括弧の前のセミコロンを省ける
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "UTF-8"));

const Separator =
{type: "CHOICE", members: [{type: "PATTERN", value: "\\n"}, {type: "STRING", value: ";"}, {type: "STRING", value: "\u0000"}]};

AssertGrammarShape(
	Grammar.rules.const_declaration,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "const"},
			{
				type: "CHOICE",
				members: [
					{type: "SYMBOL", name: "const_spec"},
					{
						type: "SEQ",
						members: [
							{type: "STRING", value: "("},
							{type: "REPEAT", content: {type: "SEQ", members: [{type: "SYMBOL", name: "const_spec"}, Separator]}},
							{type: "STRING", value: ")"}
						]
					}
				]
			}
		]
	},
	"grammar.rules.const_declaration"
);

AssertGrammarShape(
	Grammar.rules.var_spec_list,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "("},
			{type: "REPEAT", content: {type: "SEQ", members: [{type: "SYMBOL", name: "var_spec"}, Separator]}},
			{type: "STRING", value: ")"}
		]
	},
	"grammar.rules.var_spec_list"
);

// 指定間の区切は必須に保ち，最後の指定だけを任意にする
for(const Group of [Grammar.rules.const_declaration.members[1].members[1], Grammar.rules.var_spec_list]) {
	const Specification = Group.members[1].content.members[0];
	Group.members[1] = {
		type: "SEQ",
		members: [
			{type: "REPEAT", content: {type: "SEQ", members: [Specification, Separator]}},
			{type: "CHOICE", members: [Specification, {type: "BLANK"}]}
		]
	};
}

// 空文は文の区切の `;` を読む為，空文の直後の文は其の `;` を前の文との区切にする (`a();; b()`)
AssertGrammarShape(Grammar.rules._statement, {type: "CHOICE"}, "grammar.rules._statement");
AssertGrammarShape(Grammar.rules.empty_statement, {type: "STRING", value: ";"}, "grammar.rules.empty_statement");

AssertGrammarShape(
	Grammar.rules.statement_list,
	{
		type: "CHOICE",
		members: [
			{
				type: "SEQ",
				members: [
					{type: "SYMBOL", name: "_statement"},
					{type: "REPEAT", content: {type: "SEQ", members: [Separator, {type: "SYMBOL", name: "_statement"}]}},
					{type: "CHOICE"}
				]
			},
			{type: "ALIAS"}
		]
	},
	"grammar.rules.statement_list"
);

const Empty = Grammar.rules._statement.members.findIndex(Member => Member.name === "empty_statement");

if(Empty < 0) throw new Error("Grammar shape mismatch at empty statement");

Grammar.rules._nonempty_statement = {type: "CHOICE", members: Grammar.rules._statement.members.toSpliced(Empty, 1)};

const Item = {
	type: "CHOICE",
	members: [
		{type: "SYMBOL", name: "_statement"},
		{type: "SEQ", members: [{type: "SYMBOL", name: "empty_statement"}, {type: "SYMBOL", name: "_nonempty_statement"}]}
	]
};

const Statements = Grammar.rules.statement_list.members[0];

Statements.members[0] = Item;
Statements.members[1].content.members[1] = Item;
// 改行で文が終わる時は，改行を空白として前の式を続ける読みより，区切を挟んで次の文を読む方を優先する
Statements.members[1].content = {type: "PREC_DYNAMIC", value: 1, content: Statements.members[1].content};

// `new`，`make` の先頭の実引数に，型の他に式と可変長の実引数も読む (`new(1)`, `new([]int{ 1 })`)
const Expression = {type: "SYMBOL", name: "_expression"};
const Argument = {type: "CHOICE", members: [Expression, {type: "SYMBOL", name: "variadic_argument"}]};

AssertGrammarShape(
	Grammar.rules.argument_list.members[1].members[0].members[0],
	Argument,
	"grammar.rules.argument_list.argument"
);

AssertGrammarShape(
	Grammar.rules.special_argument_list,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "("},
			{
				type: "CHOICE",
				members: [
					{
						type: "SEQ",
						members: [
							{type: "SYMBOL", name: "_type"},
							{type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, Expression]}},
							{type: "CHOICE"}
						]
					},
					{type: "BLANK"}
				]
			},
			{type: "STRING", value: ")"}
		]
	},
	"grammar.rules.special_argument_list"
);

const Arguments = Grammar.rules.special_argument_list.members[1].members[0].members;

// 型とも式とも読める名前 (`new(T)`) は，元の文法と同じく型と読む
Arguments[0] = {type: "CHOICE", members: [Arguments[0], {type: "PREC_DYNAMIC", value: -10, content: Argument}]};
Arguments[1].content.members[1] = Argument;

// 式とも読めるラベルと型仮引数の名前には，呼出の先頭で識別子と別のトークンに為る組込関数名も使える
const Builtin = Grammar.rules.call_expression.content.members[0].members[0].content;
const Parameters = Grammar.rules.type_parameter_declaration.members[0].members;

AssertGrammarShape(Builtin, {type: "ALIAS", content: {type: "CHOICE"}, named: true, value: "identifier"}, "call.function");

for(const Statement of [Grammar.rules.empty_labeled_statement, Grammar.rules.labeled_statement]) {
	const Label = Statement.members[0].content;
	AssertGrammarShape(Label, {type: "ALIAS", content: {type: "SYMBOL", name: "identifier"}, value: "label_name"}, "label");
	Label.content = {type: "CHOICE", members: [Label.content, Builtin.content]};
}

for(const Name of [Parameters[0], Parameters[1].content.members[1]]) {
	AssertGrammarShape(Name, {type: "FIELD", name: "name", content: {type: "SYMBOL", name: "identifier"}}, "type_parameter.name");
	Name.content = {type: "CHOICE", members: [Name.content, Builtin]};
}

// 角括弧の中の名前に続く括弧は，型制約と配列長を求める呼出の両方の読みを残す
Grammar.conflicts.push(["parenthesized_type", "special_argument_list"]);

// 並んだ `<-` は最も左の `chan` に属する為，`chan` で始まる型を受信専用のチャネルより先に閉じる
const Channels = Grammar.rules.channel_type.content.members;

AssertGrammarShape(Channels[0], {type: "SEQ", members: [{type: "STRING", value: "chan"}, {type: "FIELD"}]}, "channel_type");
AssertGrammarShape(Channels[2], {type: "PREC"}, "channel_type");
Channels[0] = {type: "PREC", value: Channels[2].value + 1, content: Channels[0]};
// 拡張した文法の出力
FileSystem.mkdirSync(Output, {recursive: true});
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");
