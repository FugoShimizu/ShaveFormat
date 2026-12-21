import { AssertGrammarShape, ReadSharedScanner } from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法とスキャナーの入力・生成先
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));

// 添字の並びの形が変われば，生成前に拒否する
const SubscriptShape = {
	type: "SEQ",
	members: [
		{ type: "STRING", value: "[" },
		{ type: "CHOICE", members: [{ type: "SYMBOL", name: "expression" }, { type: "BLANK" }] },
		{ type: "STRING", value: "]" }
	]
};

AssertGrammarShape(
	Grammar.rules._dereferencable_subscript_expression,
	{ type: "SEQ", members: [{ type: "SYMBOL", name: "_dereferencable_expression" }, SubscriptShape] },
	"grammar.rules._dereferencable_subscript_expression"
);

AssertGrammarShape(Grammar.rules._variable, { type: "CHOICE" }, "grammar.rules._variable");

// PHP 7 迄の変数の波括弧の添字（`$s{0}`, `$this->buffer{$i}` 等）を，角括弧の添字と同じ `subscript_expression` の子として読む
// 選択を加える為，角括弧の添字の木は変わらない
// 文字列・配列・定数・括弧の式の後の `{` は PHP 8.4 の初期値の後の `property_hook_list` と同じ綴りに為る為，変数の後だけに限る
Grammar.rules._dereferencable_subscript_expression = {
	type: "CHOICE",
	members: [
		Grammar.rules._dereferencable_subscript_expression,
		{
			type: "SEQ",
			members: [
				{ type: "SYMBOL", name: "_variable" },
				{
					type: "PREC_DYNAMIC",
					value: -1,
					content: {
						type: "SEQ",
						members: [{ type: "STRING", value: "{" }, { type: "SYMBOL", name: "expression" }, { type: "STRING", value: "}" }]
					}
				}
			]
		}
	]
};

// 昇格する仮引数の初期値の後の `{` は，`property_hook_list` と両方を試し，両方が読める時は元の読みを採る
Grammar.conflicts.push(
	["_dereferencable_subscript_expression", "by_ref"],
	["primary_expression", "_dereferencable_subscript_expression"]
);

// 共用ヘッダーを生成先へ取り込み，コピーしたスキャナーの相対パスに依存させない
const Scanner = ReadSharedScanner(Src, []);

// 文法と外部スキャナーを同じ生成先へ出力する
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
