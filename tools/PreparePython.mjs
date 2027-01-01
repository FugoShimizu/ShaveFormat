import {AssertGrammarShape} from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "UTF-8"));

// `exec` のコードと名前空間の境界を保ち，コードの位置だけを拡張する
AssertGrammarShape(
	Grammar.rules.exec_statement,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "exec"},
			{
				type: "FIELD",
				name: "code",
				content: {type: "CHOICE", members: [{type: "SYMBOL", name: "string"}, {type: "SYMBOL", name: "identifier"}]}
			},
			{type: "CHOICE"}
		]
	},
	"grammar.rules.exec_statement"
);

// `in` を比較演算へ吸収せず，呼出・メンバー・添字・算術式をコードとして読む
// Python 3 の関数呼出等，既存の式として読める木を優先する
const ExtendedExec = structuredClone(Grammar.rules.exec_statement);

ExtendedExec.members[1].content = {type: "SYMBOL", name: "primary_expression"};

Grammar.rules.exec_statement = {
	type: "CHOICE",
	members:
	[Grammar.rules.exec_statement, {type: "PREC", value: -3, content: {type: "PREC_DYNAMIC", value: -1, content: ExtendedExec}}]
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
				{type: "STRING", value: "type"},
				{type: "FIELD", name: "left", content: {type: "SYMBOL", name: "type"}},
				{type: "STRING", value: "="},
				{type: "FIELD", name: "right", content: {type: "SYMBOL", name: "type"}}
			]
		}
	},
	"grammar.rules.type_alias_statement"
);

Grammar.rules._type_alias_left = {
	type: "CHOICE",
	members:
	[{type: "SYMBOL", name: "identifier"}, {type: "SYMBOL", name: "keyword_identifier"}, {type: "SYMBOL", name: "generic_type"}]
};

Grammar.rules.type_alias_statement.content.members[1].content =
{type: "ALIAS", content: {type: "SYMBOL", name: "_type_alias_left"}, named: true, value: "type"};

// 左辺を限った型の別名の文は式と競合しない為，元の競合の宣言を除く
const TypeAliasConflict = Grammar.conflicts.findIndex(
	Conflict => Conflict.length == 2 && Conflict[0] === "type_alias_statement" && Conflict[1] === "primary_expression"
);

if(TypeAliasConflict < 0) throw new Error("Grammar shape mismatch at grammar.conflicts: type_alias_statement");

Grammar.conflicts.splice(TypeAliasConflict, 1);

// 型引数は，名前だけでなく，型引数を伴う型のメンバーにも続く (`alpha: beta[gamma].delta[int]`)
AssertGrammarShape(
	Grammar.rules.generic_type,
	{type: "PREC", content: {type: "SEQ", members: [{type: "CHOICE"}, {type: "SYMBOL", name: "type_parameter"}]}},
	"grammar.rules.generic_type"
);

AssertGrammarShape(Grammar.rules.type, {type: "CHOICE"}, "grammar.rules.type");

// 型の別名の左辺は元の `generic_type` を其の儘使う為，型の位置だけの別の規則として読む
Grammar.rules._member_generic_type = {
	...Grammar.rules.generic_type,
	content: {type: "SEQ", members: [{type: "SYMBOL", name: "member_type"}, Grammar.rules.generic_type.content.members[1]]}
};

Grammar.rules.type.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_member_generic_type"}, named: true, value: "generic_type"}
);

// `except` の `as` の後の名前は，値の式の `as_pattern` が必ず先に取る為，選ばれない節の別名を除き，カンマで並ぶ値だけを残す
const ExceptValue = {type: "FIELD", name: "value", content: {type: "SYMBOL", name: "expression"}};
const ExceptValues = Grammar.rules.except_clause.members[2].members[0];

AssertGrammarShape(
	ExceptValues,
	{
		type: "CHOICE",
		members: [
			{
				type: "SEQ",
				members: [
					ExceptValue,
					{
						type: "CHOICE",
						members: [
							{
								type: "SEQ",
								members: [{type: "STRING", value: "as"}, {type: "FIELD", name: "alias", content: {type: "SYMBOL", name: "expression"}}]
							},
							{type: "BLANK"}
						]
					}
				]
			},
			{
				type: "SEQ",
				members: [ExceptValue, {type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, ExceptValue]}}]
			}
		]
	},
	"grammar.rules.except_clause"
);

ExceptValues.members.shift();

// `*` の被演算子は言語の参照の `or_expr` の全体で，呼出・メンバー・添字・算術式より弱く結合する
// 名前・添字・属性だけを被演算子に取る基本式の別名を除き，`*` を置ける位置の要素として読む
AssertGrammarShape(
	Grammar.rules.primary_expression.members.at(-1),
	{type: "ALIAS", content: {type: "SYMBOL", name: "list_splat_pattern"}, named: true, value: "list_splat"},
	"grammar.rules.primary_expression"
);

Grammar.rules.primary_expression.members.pop();

/**
 * 規則の中の式を，`*` の付いた式も読む選択へ替える
 * 規則の節の数 N に対して O(N)
 * @param {object} Rule 替える規則
 * @param {object} Starred `*` の付いた式の規則
 * @return {object} 式を選択へ替えた規則
 */
function AcceptStarred(Rule, Starred) {
	// 式を替えた選択の返戻
	if(Rule.type === "SYMBOL" && Rule.name === "expression") return {type: "CHOICE", members: [Rule, Starred]};
	// 子の規則を替えた並び・選択の返戻
	if(Rule.members) return {...Rule, members: Rule.members.map(Member => AcceptStarred(Member, Starred))};
	// 中身を替えた規則又は末端の規則の返戻
	return Rule.content ? {...Rule, content: AcceptStarred(Rule.content, Starred)} : Rule;
}

// 添字と型の `*` は，実引数の `*` と同じく任意の式を取る
const Index = {
	type: "FIELD",
	name: "subscript",
	content: {type: "CHOICE", members: [{type: "SYMBOL", name: "expression"}, {type: "SYMBOL", name: "slice"}]}
};

AssertGrammarShape(
	Grammar.rules.subscript.content.members[2],
	{type: "SEQ", members: [Index, {type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, Index]}}]},
	"grammar.rules.subscript"
);

AssertGrammarShape(
	Grammar.rules.type.members[0],
	{type: "PREC", value: 1, content: {type: "SYMBOL", name: "expression"}},
	"grammar.rules.type"
);

Grammar.rules.subscript = AcceptStarred(Grammar.rules.subscript, {type: "SYMBOL", name: "list_splat"});
Grammar.rules.type.members.push({type: "SYMBOL", name: "list_splat"});

Grammar.rules._starred_expression =
{type: "SEQ", members: [{type: "STRING", value: "*"}, {type: "SYMBOL", name: "primary_expression"}]};

for(
	const Name of [
		"expression_statement",
		"tuple_expression",
		"_expressions",
		"expression_list",
		"_right_hand_side",
		"_f_expression",
		"match_statement",
		"list_comprehension",
		"set_comprehension",
		"generator_expression"
	]
) {
	const Extended = AcceptStarred(
		Grammar.rules[Name],
		{type: "ALIAS", content: {type: "SYMBOL", name: "_starred_expression"}, named: true, value: "list_splat"}
	);
	if(JSON.stringify(Extended) === JSON.stringify(Grammar.rules[Name])) {
		throw new Error(`Grammar shape mismatch at grammar.rules.${Name}`);
	}
	Grammar.rules[Name] = Extended;
}

// 連鎖した代入の左辺の候補のパターンの並びは，改行の位置で文を終える為に右辺にも在る
// 同じ範囲を式の並びとしても読める場合は，式の並びを優先する
for(const Name of ["_right_hand_side", "_f_expression"]) {
	const Members = Grammar.rules[Name].members;
	const Patterns = Members.findIndex(Member => Member.type === "SYMBOL" && Member.name === "pattern_list");
	if(Patterns < 0) throw new Error(`Grammar shape mismatch at grammar.rules.${Name}: pattern_list`);
	Members[Patterns] = {type: "PREC_DYNAMIC", value: -1, content: Members[Patterns]};
}

// 置換フィールドの直下に括弧の無い代入式は置けず，式の後の `:=` は `=` で始まる書式指定の始まりである
// トークンとしては代入式の `:=` と同じ綴りの為，書式指定の始まりにも加え，両方を読める位置では名前を代入の左辺でなく式の終わりとする
const FormatStart = Grammar.rules.format_specifier.members;

AssertGrammarShape(FormatStart[0], {type: "STRING", value: ":"}, "grammar.rules.format_specifier");

AssertGrammarShape(
	Grammar.rules._named_expression_lhs,
	{type: "CHOICE", members: [{type: "SYMBOL", name: "identifier"}, {type: "SYMBOL", name: "keyword_identifier"}]},
	"grammar.rules._named_expression_lhs"
);

FormatStart[0] =
{type: "CHOICE", members: [FormatStart[0], {type: "ALIAS", content: {type: "STRING", value: ":="}, named: false, value: ":"}]};

AssertGrammarShape(
	Grammar.rules.keyword_identifier,
	{type: "CHOICE", members: [{type: "PREC", value: -3}, {type: "ALIAS"}]},
	"grammar.rules.keyword_identifier"
);

Grammar.rules._named_expression_lhs.members =
[Grammar.rules._named_expression_lhs.members[0], ...Grammar.rules.keyword_identifier.members].map(
	Member => Member.type === "PREC" ? {...Member, value: Member.value - 1} : {type: "PREC", value: -1, content: Member}
);

// タプルの最初の要素の後のカンマは必須で，カンマの無い括弧の中の `*` を，要素が１つのタプルと読まない
AssertGrammarShape(
	Grammar.rules.tuple,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "("},
			{type: "CHOICE", members: [{type: "SYMBOL", name: "_collection_elements"}, {type: "BLANK"}]},
			{type: "STRING", value: ")"}
		]
	},
	"grammar.rules.tuple"
);

AssertGrammarShape(
	Grammar.rules._collection_elements,
	{type: "SEQ", members: [{type: "SEQ", members: [{type: "CHOICE"}, {type: "REPEAT"}]}, {type: "CHOICE"}]},
	"grammar.rules._collection_elements"
);

const WithConflict = Grammar.conflicts.findIndex(
	Conflict => Conflict.length == 2 && Conflict[0] === "with_item" && Conflict[1] === "_collection_elements"
);

if(WithConflict < 0) throw new Error("Grammar shape mismatch at grammar.conflicts: with_item");

Grammar.conflicts[WithConflict] = ["with_item", "tuple"];

const [Elements, TrailingComma] = Grammar.rules._collection_elements.members;

Grammar.rules.tuple.members[1].members[0] = {
	type: "SEQ",
	members: [
		Elements.members[0],
		{
			type: "CHOICE",
			members:
			[{type: "SEQ", members: [{type: "REPEAT1", content: Elements.members[1].content}, TrailingComma]}, {type: "STRING", value: ","}]
		}
	]
};

// コメントの列は，１つを読む毎に外部スキャナーが列の終わり迄を先読する
// 今の本体の深さ以上の最初のコメントの前では，後のコードに依らず返す物が無い為，先読せずに終え，走査を列の長さに比例させる
const ScannerPath = Path.join(Path.dirname(Src), "scanner.c");
let Scanner;

if(FileSystem.existsSync(ScannerPath)) {
	// 上流の条件の中へ差し込む断片の為，インデントと括弧の前の空白は上流のスキャナーの書方に合わせる
	const FirstComment = "                first_comment_indent_length = (int32_t)indent_length;\n";
	Scanner = FileSystem.readFileSync(ScannerPath, "UTF-8").replace(/\r\n?/g, "\n");
	if(Scanner.split(FirstComment).length != 2) throw new Error("Python scanner shape mismatch at first_comment_indent_length");
	Scanner = Scanner.replace(
		FirstComment,
		() => FirstComment + "                if (!valid_symbols[INDENT] && !valid_symbols[NEWLINE] && scanner->indents.size > 0 &&\n" +
		"                    indent_length >= *array_back(&scanner->indents)) {\n                    return false;\n                }\n"
	);
	// １つのインデントは２バイトで書く為，残りが１バイトの時は書き始めない（上流は状態の領域の後の１バイト迄を書く）
	const IndentGuard = "size < TREE_SITTER_SERIALIZATION_BUFFER_SIZE; ++iter";
	if(Scanner.split(IndentGuard).length != 2) throw new Error("Python scanner shape mismatch at the indent serialisation");
	Scanner = Scanner.replace(IndentGuard, "size + 2 <= TREE_SITTER_SERIALIZATION_BUFFER_SIZE; ++iter");
}

// 拡張した文法の出力
FileSystem.mkdirSync(Output, {recursive: true});
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
