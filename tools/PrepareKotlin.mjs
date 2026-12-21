import { AssertGrammarShape } from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));

// 文法の更新で編集の前提が変わった場合は，生成前に失敗させる
AssertGrammarShape(Grammar, { name: "kotlin" }, "grammar");

// 上位型のコンストラクターの実引数を，型の後の改行を跨いで読む
// コンストラクターの型と実引数は改行を跨げるが，通常の呼出の実引数は文を跨がない
AssertGrammarShape(
	Grammar.rules.constructor_invocation,
	{ type: "SEQ", members: [{ type: "SYMBOL", name: "user_type" }, { type: "SYMBOL", name: "value_arguments" }] },
	"constructor_invocation"
);

AssertGrammarShape(Grammar.externals.at(-1), { type: "SYMBOL", name: "_call_lambda_hint" }, "externals.last");
Grammar.externals.push({ type: "SYMBOL", name: "_type_constructor_hint" });

Grammar.rules.constructor_invocation.members.splice(
	1,
	0,
	{ type: "CHOICE", members: [{ type: "SYMBOL", name: "_type_constructor_hint" }, { type: "BLANK" }] }
);

// 文の位置の分解宣言は先頭の要素の `val` / `var` で始まる形だけを読み，`data[key] = value` 等の代入を修飾子付の分解宣言と読まない
// 公式の文法の短縮形の分解宣言は要素に `val` / `var` を書き，括弧の中が名前で始まる形は式の代入として読む
// ラムダの仮引数と `val` / `var` の後の分解の要素は元の文法の儘とする
const EntryKind = { type: "CHOICE", members: [{ type: "SYMBOL", name: "binding_pattern_kind" }, { type: "BLANK" }] };

AssertGrammarShape(
	Grammar.rules.destructuring_declaration,
	{
		type: "PREC_RIGHT",
		content: {
			type: "SEQ",
			members: [
				{ type: "CHOICE" },
				{ type: "ALIAS", content: { type: "SYMBOL", name: "_multi_variable_declaration_expr" }, value: "multi_variable_declaration" },
				{ type: "CHOICE" },
				{ type: "STRING", value: "=" },
				{ type: "SYMBOL", name: "_expression" },
				{ type: "CHOICE" }
			]
		}
	},
	"destructuring_declaration"
);

const EntryHeads = [];

for(const [Idx, Entry] of [[0, "_name_based_destructuring_entry_expr"], [1, "_positional_destructuring_entry"]]) {
	AssertGrammarShape(
		Grammar.rules._multi_variable_declaration_expr.members[Idx].members[1].members[0],
		{ type: "ALIAS", content: { type: "SYMBOL", name: Entry }, named: true, value: "variable_declaration" },
		`_multi_variable_declaration_expr.members.${Idx}.members.1.members.0`
	);
	// 先頭の要素だけ `val` / `var` を必須にした要素の規則
	const Head = structuredClone(Grammar.rules[Entry]);
	let Content = Head;
	while(Content.type === "PREC_DYNAMIC" || Content.type === "PREC_LEFT") Content = Content.content;
	AssertGrammarShape(Content, { type: "SEQ" }, Entry);
	AssertGrammarShape(Content.members[0], EntryKind, `${Entry}.members.0`);
	Content.members[0] = { type: "SYMBOL", name: "binding_pattern_kind" };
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
		members: [
			{ type: "SYMBOL", name: "_primary_expression" },
			{ type: "REPEAT", content: { type: "SYMBOL", name: "_postfix_unary_suffix" } }
		]
	},
	"_postfix_unary_expression"
);

AssertGrammarShape(
	Grammar.rules.directly_assignable_expression,
	{
		type: "PREC",
		content: {
			type: "CHOICE",
			members: [{ type: "SYMBOL", name: "_postfix_unary_expression" }, { type: "SYMBOL", name: "simple_identifier" }]
		}
	},
	"directly_assignable_expression"
);

AssertGrammarShape(Grammar.rules._primary_expression, { type: "CHOICE" }, "_primary_expression");

AssertGrammarShape(
	Grammar.rules._primary_expression.members[11],
	{ type: "SYMBOL", name: "if_expression" },
	"_primary_expression.members.11"
);

const [Primary, Suffixes] = Grammar.rules._postfix_unary_expression.members;

Grammar.rules._postfix_unary_expression = {
	type: "CHOICE",
	members: [
		{ type: "SEQ", members: [Primary, { type: "REPEAT1", content: Suffixes.content }] },
		...Grammar.rules._primary_expression.members.filter((_, Idx) => Idx != 11),
		{ type: "PREC_DYNAMIC", value: -1, content: Grammar.rules._primary_expression.members[11] }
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
						{ type: "SYMBOL", name: "directly_assignable_expression" },
						{ type: "SYMBOL", name: "_assignment_and_operator" },
						{ type: "SYMBOL", name: "_expression" }
					]
				}
			},
			{ type: "PREC_LEFT" }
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
				content: { type: "SEQ", members: [{ type: "SYMBOL", name: "_prefix_unary_operator" }, { type: "SYMBOL", name: "_expression" }] }
			},
			{ type: "PREC_RIGHT" }
		]
	},
	"prefix_expression"
);

Grammar.rules._assignable_prefix_expression = structuredClone(Grammar.rules.prefix_expression.members[0]);

Grammar.rules.assignment.members[0].content.members[0] = {
	type: "CHOICE",
	members: [
		{ type: "SYMBOL", name: "directly_assignable_expression" },
		{ type: "ALIAS", content: { type: "SYMBOL", name: "_assignable_prefix_expression" }, named: true, value: "prefix_expression" }
	]
};

// 前置の単項演算子の式を式と読むか複合代入の左辺と読むかは，後続の代入の演算子の有無で決める
Grammar.conflicts.push(["prefix_expression", "_assignable_prefix_expression"]);

// 外部スキャナーが改行後の括弧の前で文を終える判定から，文法が示すコンストラクターの位置を除く
const ScannerPath = Path.join(Path.dirname(Src), "scanner.c");
let Scanner;

if(FileSystem.existsSync(ScannerPath)) {
	Scanner = FileSystem.readFileSync(ScannerPath, "utf8").replace(/\r\n?/g, "\n");
	// 上流の `switch` の中へ差し込む断片の為，インデントと括弧の前の空白は上流のスキャナーの書方に合わせる
	const Replacements = [
		["  CALL_LAMBDA_HINT,\n", "  CALL_LAMBDA_HINT,\n  TYPE_CONSTRUCTOR_HINT,\n"],
		[
			"    case '{':\n      return brace_starts_statement(in_delegate, valid_symbols);\n",
			"    case '{':\n      return brace_starts_statement(in_delegate, valid_symbols);\n" +
			"    case '(':\n      return !valid_symbols[TYPE_CONSTRUCTOR_HINT];\n"
		],
		[
			"    case '{': return !brace_starts_statement(in_delegate, valid_symbols);\n",
			"    case '{': return !brace_starts_statement(in_delegate, valid_symbols);\n" +
			"    case '(': return valid_symbols[TYPE_CONSTRUCTOR_HINT];\n"
		],
		[
			"      case '+':\n      case '-':\n        return true;\n",
			"      case '(':\n        if (!valid_symbols[TYPE_CONSTRUCTOR_HINT]) return true;\n        *cursor_clean = true;\n" +
			"        return false;\n\n      case '+':\n      case '-':\n        return true;\n"
		]
	];
	for(const [Before, After] of Replacements) {
		if(Scanner.split(Before).length != 2) throw new Error("Kotlin scanner shape mismatch at " + Before);
		Scanner = Scanner.replace(Before, () => After);
	}
}

// 拡張した文法の出力
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
