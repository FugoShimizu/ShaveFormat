import { AssertGrammarShape } from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 一括宣言の最後の指定は，閉括弧の前のセミコロンを省ける
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));

const Separator = {
	type: "CHOICE",
	members: [{ type: "PATTERN", value: "\\n" }, { type: "STRING", value: ";" }, { type: "STRING", value: "\u0000" }]
};

AssertGrammarShape(
	Grammar.rules.const_declaration,
	{
		type: "SEQ",
		members: [
			{ type: "STRING", value: "const" },
			{
				type: "CHOICE",
				members: [
					{ type: "SYMBOL", name: "const_spec" },
					{
						type: "SEQ",
						members: [
							{ type: "STRING", value: "(" },
							{ type: "REPEAT", content: { type: "SEQ", members: [{ type: "SYMBOL", name: "const_spec" }, Separator] } },
							{ type: "STRING", value: ")" }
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
			{ type: "STRING", value: "(" },
			{ type: "REPEAT", content: { type: "SEQ", members: [{ type: "SYMBOL", name: "var_spec" }, Separator] } },
			{ type: "STRING", value: ")" }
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
			{ type: "REPEAT", content: { type: "SEQ", members: [Specification, Separator] } },
			{ type: "CHOICE", members: [Specification, { type: "BLANK" }] }
		]
	};
}

// 拡張した文法の出力
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");
