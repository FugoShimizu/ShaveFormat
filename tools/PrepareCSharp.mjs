import { AssertGrammarShape } from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));
// 元の文法の規則の順
const OriginalRules = Object.keys(Grammar.rules);

// 演算子の優先順位と宣言の構造を変えず，元の読取条件を確かめる
AssertGrammarShape(
	Grammar,
	{
		name: "c_sharp",
		rules: {
			conditional_access_expression: { type: "PREC_RIGHT", value: 2, content: { type: "SEQ" } },
			_pointer_indirection_expression: {
				type: "PREC_RIGHT",
				value: 17,
				content: {
					type: "SEQ",
					members: [
						{ type: "STRING", value: "*" },
						{
							type: "CHOICE",
							members: [
								{ type: "SYMBOL", name: "lvalue_expression" },
								{ type: "PREC_DYNAMIC", content: { type: "SYMBOL", name: "parenthesized_expression" } },
								{ type: "PREC_DYNAMIC", content: { type: "ALIAS", value: "cast_expression" } }
							]
						}
					]
				}
			},
			expression:
			{ type: "CHOICE", members: [{ type: "SYMBOL", name: "non_lvalue_expression" }, { type: "SYMBOL", name: "lvalue_expression" }] },
			invocation_expression: { type: "PREC", value: 18, content: { type: "SEQ" } },
			postfix_unary_expression: { type: "PREC", value: 18, content: { type: "SEQ" } },
			preproc_pragma: {
				type: "SEQ",
				members: [
					{ type: "ALIAS" },
					{
						type: "CHOICE",
						members: [
							{ type: "SEQ" },
							{
								type: "SEQ",
								members: [
									{ type: "STRING", value: "checksum" },
									{ type: "SYMBOL", name: "string_literal" },
									{ type: "SYMBOL", name: "string_literal" },
									{ type: "SYMBOL", name: "string_literal" }
								]
							}
						]
					},
					{ type: "PATTERN", value: "\\n" }
				]
			}
		}
	},
	"grammar"
);

// 通常の前置演算と同じ式の入口を使い，呼出・後置演算の高い優先順位を保つ
// 元の文法の括弧の式・ポインターの型への変換の被演算子は，式の入口に含まれる
// 括弧の後の `*` を間接参照と読む型変換は，元の文法の括弧の式の被演算子と同じ動的優先順位で乗算より弱める
const Indirection = Grammar.rules._pointer_indirection_expression;
const ParenthesizedOperand = Indirection.content.members[1].members[1];

Indirection.content.members[1] = { type: "SYMBOL", name: "expression" };

Grammar.rules._pointer_indirection_expression =
{ type: "PREC_DYNAMIC", value: ParenthesizedOperand.value, content: Indirection };

Grammar.conflicts.push(["assignment_expression", "expression"]);
// 条件付アクセスの受手へ二項演算を吸収せず，通常のメンバーアクセスと同じ強さで結び付ける
Grammar.rules.conditional_access_expression.value = Grammar.rules.invocation_expression.value;

Grammar.rules.conditional_access_expression.content.members[0].content =
{ type: "SYMBOL", name: "_conditional_access_receiver" };

Grammar.rules._conditional_access_receiver = {
	type: "CHOICE",
	members: [
		{ type: "STRING", value: "base" },
		{ type: "STRING", value: "this" },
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
		].map(Name => ({ type: "SYMBOL", name: Name })),
		// 元の文法が代入の左辺に置ける式を囲む括弧と分けて読む括弧の式 (`(x)?.y`)
		{
			type: "ALIAS",
			content: { type: "SYMBOL", name: "_parenthesized_lvalue_expression" },
			named: true,
			value: "parenthesized_expression"
		}
	]
};

Grammar.conflicts.push(
	["lvalue_expression", "_conditional_access_receiver"],
	["_name", "lvalue_expression", "_conditional_access_receiver"],
	["non_lvalue_expression", "_conditional_access_receiver"],
	["_expression_statement_expression", "_conditional_access_receiver"]
);

// 同じ受手を式・パターンにも読める境界を，次のトークン迄保持
Grammar.conflicts.push(
	["non_lvalue_expression", "lvalue_expression", "_conditional_access_receiver"],
	["_name", "constant_pattern", "lvalue_expression", "_conditional_access_receiver"],
	["constant_pattern", "_expression_statement_expression", "_conditional_access_receiver"],
	["constant_pattern", "non_lvalue_expression", "_conditional_access_receiver"],
	["constant_pattern", "lvalue_expression", "_conditional_access_receiver"]
);

// `checksum` のファイル名ではバックスラッシュをエスケープとして解釈しない
// 元の文法が読める文字列の木を優先し，未対応の本文だけを１つのリテラルとして読む
const Checksum = Grammar.rules.preproc_pragma.members[1].members[1].members;

AssertGrammarShape(
	Grammar.rules.string_literal.members[1],
	{
		type: "REPEAT",
		content:
		{ type: "CHOICE", members: [{ type: "SYMBOL", name: "string_literal_content" }, { type: "SYMBOL", name: "escape_sequence" }] }
	},
	"string_literal.content"
);

const DirectiveLiteral = structuredClone(Grammar.rules.string_literal);

DirectiveLiteral.members[1].content.members.push(
	{
		type: "ALIAS",
		content:
		{ type: "IMMEDIATE_TOKEN", content: { type: "PREC", value: -1, content: { type: "PATTERN", value: "\\\\[^\\r\\n]" } } },
		named: true,
		value: "string_literal_content"
	}
);

Grammar.rules._preproc_path = { type: "PREC_DYNAMIC", value: -1, content: DirectiveLiteral };
Grammar.conflicts.push(["_preproc_path", "string_literal"]);

const DirectivePath = {
	type: "CHOICE",
	members:
	[Checksum[1], { type: "ALIAS", content: { type: "SYMBOL", name: "_preproc_path" }, named: true, value: "string_literal" }]
};

const Line = Grammar.rules.preproc_line.members[1].members;

AssertGrammarShape(Line[2].members[1].members[0], { type: "SYMBOL", name: "string_literal" }, "preproc_line.file");
AssertGrammarShape(Line[3].members[12], { type: "SYMBOL", name: "string_literal" }, "preproc_line.span.file");
Checksum[1] = DirectivePath;
Line[2].members[1].members[0] = DirectivePath;
Line[3].members[12] = DirectivePath;
// 文脈依存のキーワード `required`，`with` を，修飾子・`with` 式の外では識別子 (`var with = 1;`, `required++;`) として読む
AssertGrammarShape(Grammar.rules._reserved_identifier, { type: "CHOICE" }, "_reserved_identifier");
Grammar.rules._reserved_identifier.members.push({ type: "STRING", value: "required" }, { type: "STRING", value: "with" });

// 参照を返す呼出の結果（`Unsafe.Add(ref alpha, 1) = beta;` 等）を，代入の左辺の変数として読む
AssertGrammarShape(
	Grammar.rules.assignment_expression.members[0],
	{ type: "FIELD", name: "left", content: { type: "SYMBOL", name: "lvalue_expression" } },
	"assignment_expression.left"
);

// 前置の演算子の被演算子の呼出 (`*Beta() = 1`) は，元の通り前置の式を左辺とする読みを優先する
const RefAssignment = structuredClone(Grammar.rules.assignment_expression);

RefAssignment.members[0].content = { type: "SYMBOL", name: "invocation_expression" };

Grammar.rules.assignment_expression =
{ type: "CHOICE", members: [Grammar.rules.assignment_expression, { type: "PREC", value: -1, content: RefAssignment }] };

// 属性の並びの条件付前処理の各枝に，複数の属性の並びとネストした条件付前処理 (`#if A [X] #if B [Y] #endif #endif`) を置ける様にする
AssertGrammarShape(
	Grammar.rules._attribute_list,
	{
		type: "CHOICE",
		members: [{ type: "SYMBOL", name: "attribute_list" }, { type: "SYMBOL", name: "preproc_if_in_attribute_list" }]
	},
	"_attribute_list"
);

const OptionalAttributes = { type: "CHOICE", members: [{ type: "SYMBOL", name: "attribute_list" }, { type: "BLANK" }] };

const AttributeBranches =
[["preproc_elif_in_attribute_list", 3], ["preproc_else_in_attribute_list", 1], ["preproc_if_in_attribute_list", 3]];

for(const [Name, At] of AttributeBranches) {
	AssertGrammarShape(Grammar.rules[Name], { type: "PREC", value: -1, content: { type: "SEQ" } }, Name);
	AssertGrammarShape(Grammar.rules[Name].content.members[At], OptionalAttributes, Name + ".attributes");
	Grammar.rules[Name].content.members[At] = { type: "REPEAT", content: { type: "SYMBOL", name: "_attribute_list" } };
}

// 関係パターンの被演算子を関係演算子より強い式に限り，型検査以下の優先順位の後続の演算 (`e is > a ? b : c`, `e is > 5 is bool`) を型検査の外で結合する
AssertGrammarShape(Grammar.rules.is_pattern_expression, { type: "PREC", value: 10 }, "is_pattern_expression");

AssertGrammarShape(
	Grammar.rules.relational_pattern,
	{ type: "CHOICE", members: [{ type: "SEQ" }, { type: "SEQ" }, { type: "SEQ" }, { type: "SEQ" }] },
	"relational_pattern"
);

// 被演算子は代入・ラムダ・条件・型検査・送出を除いた式とし，左端に式を置く演算は左端を被演算子へ置き換えた複製で読む
// 左端の式を共通の式から分ける事で，被演算子の後続の演算を被演算子へ含めるかを，元の文法と同じ優先順位の比較で決める
const Operand = "_relational_pattern_operand";

const WeakOperands = new Set(
	[
		"as_expression",
		"assignment_expression",
		"conditional_expression",
		"is_expression",
		"is_pattern_expression",
		"lambda_expression",
		"throw_expression"
	]
);

const LeftOperations = [
	"binary_expression",
	"element_access_expression",
	"invocation_expression",
	"member_access_expression",
	"postfix_unary_expression",
	"range_expression",
	"switch_expression",
	"with_expression"
];

// 左端を置き換えた複製を元の名前で読む別名
const OperandCopy =
Name => ({ type: "ALIAS", content: { type: "SYMBOL", name: "_relational_" + Name }, named: true, value: Name });

// 規則の左端の式を被演算子へ置き換えた複製
const ReplaceLeft = (Rule, Name) => {
	// 複製と置換の数の準備
	const Copy = structuredClone(Rule);
	let Count = 0;
	// 左端の式の探索と置換
	const Visit = Node => {
		if(Node.type === "SYMBOL" && Node.name === "expression") {
			Node.name = Operand;
			++Count;
		} else if(Node.type === "CHOICE") for(const Member of Node.members) Visit(Member);
		else if(Node.type === "SEQ") Visit(Node.members[0]);
		else if(Node.content) Visit(Node.content);
	};
	Visit(Copy);
	if(!Count) throw new Error("Grammar shape mismatch at " + Name + ": no leading expression");
	// 左端を置き換えた複製の返戻
	return Copy;
};

for(const Name of LeftOperations) Grammar.rules["_relational_" + Name] = ReplaceLeft(Grammar.rules[Name], Name);

// `null` 条件のアクセスの受手も，左端に式を置く演算を複製へ置き換える
Grammar.rules._relational_conditional_access_receiver = {
	type: "CHOICE",
	members: Grammar.rules._conditional_access_receiver.members.map(
		Member =>
		Member.type === "SYMBOL" && (LeftOperations.includes(Member.name) || Member.name === "conditional_access_expression") ?
		OperandCopy(Member.name) :
		Member
	)
};

AssertGrammarShape(
	Grammar.rules.conditional_access_expression.content.members[0],
	{ type: "FIELD", name: "condition", content: { type: "SYMBOL", name: "_conditional_access_receiver" } },
	"conditional_access_expression.condition"
);

Grammar.rules._relational_conditional_access_expression = structuredClone(Grammar.rules.conditional_access_expression);

Grammar.rules._relational_conditional_access_expression.content.members[0].content.name =
"_relational_conditional_access_receiver";

// 式の選択肢を展開し，弱い式と左端に式を置く演算を除いた被演算子
const OperandMembers = [];

// 選択肢の展開と被演算子への追加
const AddOperand = Member => {
	if(Member.type === "SYMBOL" && (Member.name === "_expression_statement_expression" || Member.name === "lvalue_expression")) {
		for(const Nested of Grammar.rules[Member.name].members) AddOperand(Nested);
	} else if(
		!(
			Member.type === "SYMBOL" &&
			(WeakOperands.has(Member.name) || LeftOperations.includes(Member.name) || Member.name === "conditional_access_expression")
		) && !OperandMembers.some(Known => JSON.stringify(Known) === JSON.stringify(Member))
	) OperandMembers.push(Member);
};

for(const Member of Grammar.rules.non_lvalue_expression.members) AddOperand(Member);
for(const Member of Grammar.rules.lvalue_expression.members) AddOperand(Member);

Grammar.rules[Operand] =
{ type: "CHOICE", members: [...OperandMembers, ...[...LeftOperations, "conditional_access_expression"].map(OperandCopy)] };

for(const Relation of Grammar.rules.relational_pattern.members) {
	AssertGrammarShape(Relation.members[1], { type: "SYMBOL", name: "expression" }, "relational_pattern.operand");
	Relation.members[1] = { type: "SYMBOL", name: Operand };
}

// 被演算子の先頭が `null` 条件の受手・名前・修飾名の何れかを，次のトークン迄保持
Grammar.conflicts.push(
	["_name", Operand],
	["_relational_conditional_access_receiver", Operand],
	["qualified_name", "_relational_member_access_expression"]
);

Grammar.rules.relational_pattern =
{ type: "PREC_LEFT", value: Grammar.rules.is_pattern_expression.value, content: Grammar.rules.relational_pattern };

// 足した規則を開始の規則の直後へ置き，元の規則の前の番号にする
// ジェネレーターは同じ先読みの同じ長さの還元を規則の番号の順に並べ，パーサーは最後の還元の解析の候補に元の候補の位置を継がせ，同じ状態に合流した候補の同等の木は先の候補の物を残す
// 元の規則の還元を足した規則の還元の後に保ち，元の文法が候補の順で決める曖昧な入力 (`x ? [1] : c`, `(e is A.B) ? 1 : 0`) の木を変えない
const [StartRule, ...RestRules] = OriginalRules;

Grammar.rules = Object.fromEntries(
	[StartRule, ...Object.keys(Grammar.rules).filter(Name => !OriginalRules.includes(Name)), ...RestRules].map(
		Name => [Name, Grammar.rules[Name]]
	)
);

// 拡張した文法の出力
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");
