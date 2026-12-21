import { AssertGrammarShape } from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));

// `exec` のコードと名前空間の境界を保ち，コードの位置だけを拡張する
AssertGrammarShape(
	Grammar.rules.exec_statement,
	{
		type: "SEQ",
		members: [
			{ type: "STRING", value: "exec" },
			{
				type: "FIELD",
				name: "code",
				content: { type: "CHOICE", members: [{ type: "SYMBOL", name: "string" }, { type: "SYMBOL", name: "identifier" }] }
			},
			{ type: "CHOICE" }
		]
	},
	"grammar.rules.exec_statement"
);

// `in` を比較演算へ吸収せず，呼出・メンバー・添字・算術式をコードとして読む
// Python 3 の関数呼出等，既存の式として読める木を優先する
const ExtendedExec = structuredClone(Grammar.rules.exec_statement);

ExtendedExec.members[1].content = { type: "SYMBOL", name: "primary_expression" };

Grammar.rules.exec_statement = {
	type: "CHOICE",
	members:
	[Grammar.rules.exec_statement, { type: "PREC", value: -3, content: { type: "PREC_DYNAMIC", value: -1, content: ExtendedExec } }]
};

Grammar.conflicts.push(["exec_statement", "primary_expression"]);

// 型の別名の文の左辺は言語の参照の通り名前と型仮引数に限り，其れ以外の `type` に続く文は式文として読む
AssertGrammarShape(
	Grammar.rules.type_alias_statement,
	{
		type: "PREC_DYNAMIC",
		value: 1,
		content: {
			type: "SEQ",
			members: [
				{ type: "STRING", value: "type" },
				{ type: "FIELD", name: "left", content: { type: "SYMBOL", name: "type" } },
				{ type: "STRING", value: "=" },
				{ type: "FIELD", name: "right", content: { type: "SYMBOL", name: "type" } }
			]
		}
	},
	"grammar.rules.type_alias_statement"
);

Grammar.rules._type_alias_left = {
	type: "CHOICE",
	members: [
		{ type: "SYMBOL", name: "identifier" },
		{ type: "SYMBOL", name: "keyword_identifier" },
		{ type: "SYMBOL", name: "generic_type" }
	]
};

Grammar.rules.type_alias_statement.content.members[1].content =
{ type: "ALIAS", content: { type: "SYMBOL", name: "_type_alias_left" }, named: true, value: "type" };

// 左辺を限った型の別名の文は式と競合しない為，元の競合の宣言を除く
const TypeAliasConflict = Grammar.conflicts.findIndex(
	Conflict => Conflict.length == 2 && Conflict[0] === "type_alias_statement" && Conflict[1] === "primary_expression"
);

if(TypeAliasConflict < 0) throw new Error("Grammar shape mismatch at grammar.conflicts: type_alias_statement");

Grammar.conflicts.splice(TypeAliasConflict, 1);
// 拡張した文法の出力
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");
