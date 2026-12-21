import { AssertGrammarShape } from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));

// 可変長の仮引数・レコードパターン・コンストラクターの本体の構造を変えず，元の読取条件を確かめる
AssertGrammarShape(
	Grammar,
	{
		name: "java",
		rules: {
			spread_parameter: {
				type: "SEQ",
				members: [
					{ type: "CHOICE", members: [{ type: "SYMBOL", name: "modifiers" }, { type: "BLANK" }] },
					{ type: "SYMBOL", name: "_unannotated_type" },
					{ type: "STRING", value: "..." },
					{ type: "REPEAT", content: { type: "SYMBOL", name: "_annotation" } },
					{ type: "SYMBOL", name: "variable_declarator" }
				]
			},
			record_pattern: {
				type: "SEQ",
				members: [
					{
						type: "CHOICE",
						members: [
							{ type: "SYMBOL", name: "identifier" },
							{ type: "SYMBOL", name: "_reserved_identifier" },
							{ type: "SYMBOL", name: "generic_type" }
						]
					},
					{ type: "SYMBOL", name: "record_pattern_body" }
				]
			},
			constructor_body: {
				type: "SEQ",
				members: [
					{ type: "STRING", value: "{" },
					{ type: "CHOICE", members: [{ type: "SYMBOL", name: "explicit_constructor_invocation" }, { type: "BLANK" }] },
					{ type: "REPEAT", content: { type: "SYMBOL", name: "statement" } },
					{ type: "STRING", value: "}" }
				]
			},
			record_pattern_component: {
				type: "CHOICE",
				members: [
					{ type: "SYMBOL", name: "underscore_pattern" },
					{
						type: "SEQ",
						members: [
							{ type: "SYMBOL", name: "_unannotated_type" },
							{ type: "CHOICE", members: [{ type: "SYMBOL", name: "identifier" }, { type: "SYMBOL", name: "_reserved_identifier" }] }
						]
					}
				]
			}
		}
	},
	"grammar"
);

// 可変長の仮引数の `...` の前の型アノテーション (`String @Alpha ... count`) を，`...` の後と同じアノテーションの並びで読む
Grammar.rules.spread_parameter.members.splice(2, 0, structuredClone(Grammar.rules.spread_parameter.members[3]));
// レコードパターンの型を，修飾した型の名前 (`Outer.Box(int count)`) でも読む
Grammar.rules.record_pattern.members[0].members.push({ type: "SYMBOL", name: "scoped_type_identifier" });

// レコードパターンの成分の修飾子 (`@Alpha Box count`, `final int count`) を，ローカル変数の宣言と同じ修飾子のノードで読む
Grammar.rules.record_pattern_component.members[1].members.unshift(
	{ type: "CHOICE", members: [{ type: "SYMBOL", name: "modifiers" }, { type: "BLANK" }] }
);

// コンストラクターの本体の明示的なコンストラクター呼出の前の文 (`{ check(count); this(count, 0); }`) を，呼出の後と同じ文の並びで読む
Grammar.rules.constructor_body.members.splice(
	1,
	2,
	structuredClone(Grammar.rules.constructor_body.members[2]),
	{
		type: "CHOICE",
		members: [
			{ type: "SEQ", members: [Grammar.rules.constructor_body.members[1].members[0], Grammar.rules.constructor_body.members[2]] },
			{ type: "BLANK" }
		]
	}
);

// JLS 3.9 の予約語 (`try`, `catch` 等) を，其の語を受理しない位置でも識別子として読まない（`record` 等の文脈依存の語は含めない）
AssertGrammarShape(Grammar.reserved, undefined, "grammar.reserved");
Grammar.reserved = JSON.parse(FileSystem.readFileSync(new URL("reserved-java.json", import.meta.url), "utf8")).reserved;

// 予約語の `_` を，JLS 6.1 が名前の無い変数を許す位置（ラムダの仮引数・パターン）で，元の文法と同じ `identifier` のノードとして読む
const LambdaParameters = Grammar.rules.lambda_expression.members[0].content;
const InferredNames = Grammar.rules.inferred_parameters.members[1];
const PatternParts = Grammar.rules.record_pattern_component.members[1].members;
const InstanceofName = Grammar.rules.instanceof_expression.content.members[3].members[0].members[1].members[0];

AssertGrammarShape(
	LambdaParameters.members.map(Member => Member.name),
	["identifier", "formal_parameters", "inferred_parameters", "_reserved_identifier"],
	"lambda_expression.parameters"
);

AssertGrammarShape(InstanceofName.name, "name", "instanceof_expression.name");

const UnnamedNames = [
	InferredNames.members[0],
	InferredNames.members[1].content.members[1],
	Grammar.rules.type_pattern.members[1],
	PatternParts[PatternParts.length - 1],
	InstanceofName.content
];

for(const Names of UnnamedNames) {
	AssertGrammarShape(Names.members.map(Member => Member.name), ["identifier", "_reserved_identifier"], "unnamed variable name");
}

for(const Names of [LambdaParameters, ...UnnamedNames]) {
	Names.members.push({ type: "ALIAS", content: { type: "STRING", value: "_" }, named: true, value: "identifier" });
}

/**
 * 規則の中の記号の参照を置き換えた複製を返す関数
 * 規則の大きさ N に対して O(N)
 * @param {object} Rule 複製する規則
 * @param {string} Name 置き換える記号の名前
 * @param {object} Replacement 置き換えた後の規則
 * @return {object} 置き換えた規則の複製
 */
function ReplaceSymbol(Rule, Name, Replacement) {
	// 置き換える参照の返戻
	if(Rule.type === "SYMBOL" && Rule.name === Name) return structuredClone(Replacement);
	const Copy = { ...Rule };
	if(Rule.members) Copy.members = Rule.members.map(Member => ReplaceSymbol(Member, Name, Replacement));
	if(Rule.content) Copy.content = ReplaceSymbol(Rule.content, Name, Replacement);
	// 子を置き換えた複製の返戻
	return Copy;
}

// 名前の無い変数を許さない宣言（JLS 8.3 のフィールド，8.4.1 の仮引数と可変長の仮引数，8.10.1 のレコードの成分，9.3 の定数）の名前の `_` を，`underscore_pattern` と読まずエラーとする
// 名前の無い変数を許すローカル変数・`for`・`try` のリソース・`catch`・ラムダの仮引数 (JLS 6.1) は元の規則を保ち，名前を限る規則も元の公開ノードの型で読む
const NamedId = structuredClone(Grammar.rules._variable_declarator_id);

AssertGrammarShape(
	NamedId.members[0].content.members.map(Member => Member.name),
	["identifier", "_reserved_identifier", "underscore_pattern"],
	"_variable_declarator_id.name"
);

NamedId.members[0].content.members.pop();
Grammar.rules._named_variable_declarator_id = NamedId;

Grammar.rules._named_variable_declarator = ReplaceSymbol(
	Grammar.rules.variable_declarator,
	"_variable_declarator_id",
	{ type: "SYMBOL", name: "_named_variable_declarator_id" }
);

const NamedDeclarator =
{ type: "ALIAS", content: { type: "SYMBOL", name: "_named_variable_declarator" }, named: true, value: "variable_declarator" };

Grammar.rules._named_variable_declarator_list =
ReplaceSymbol(Grammar.rules._variable_declarator_list, "variable_declarator", NamedDeclarator);

for(const Name of ["field_declaration", "constant_declaration"]) {
	Grammar.rules[Name] =
	ReplaceSymbol(Grammar.rules[Name], "_variable_declarator_list", { type: "SYMBOL", name: "_named_variable_declarator_list" });
}

Grammar.rules.spread_parameter = ReplaceSymbol(Grammar.rules.spread_parameter, "variable_declarator", NamedDeclarator);

Grammar.rules._named_formal_parameter = ReplaceSymbol(
	Grammar.rules.formal_parameter,
	"_variable_declarator_id",
	{ type: "SYMBOL", name: "_named_variable_declarator_id" }
);

Grammar.rules._named_formal_parameters = ReplaceSymbol(
	Grammar.rules.formal_parameters,
	"formal_parameter",
	{ type: "ALIAS", content: { type: "SYMBOL", name: "_named_formal_parameter" }, named: true, value: "formal_parameter" }
);

for(const Name of ["_method_declarator", "_constructor_declarator", "record_declaration"]) {
	Grammar.rules[Name] = ReplaceSymbol(
		Grammar.rules[Name],
		"formal_parameters",
		{ type: "ALIAS", content: { type: "SYMBOL", name: "_named_formal_parameters" }, named: true, value: "formal_parameters" }
	);
}

// 拡張した文法の出力
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");
