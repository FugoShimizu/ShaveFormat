import { AssertGrammarShape } from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));

// 型引数・空のタプル・型本体の診断・属性の型制約を既存のノードで読む
// 文法の更新で編集の前提が変わった場合は，生成前に失敗させる
AssertGrammarShape(
	Grammar,
	{
		name: "swift",
		rules: {
			type_arguments: {
				type: "PREC_LEFT",
				content: { type: "SEQ", members: [{ type: "STRING", value: "<" }, { type: "SEQ" }, { type: "STRING", value: ">" }] }
			}
		}
	},
	"grammar"
);

AssertGrammarShape(
	Grammar.rules.tuple_expression,
	{
		type: "PREC_RIGHT",
		content: { type: "SEQ", members: [{ type: "STRING", value: "(" }, { type: "SEQ" }, { type: "STRING", value: ")" }] }
	},
	"grammar.rules.tuple_expression"
);

AssertGrammarShape(Grammar.rules._type_level_declaration, { type: "CHOICE" }, "grammar.rules._type_level_declaration");

AssertGrammarShape(
	Grammar.rules._protocol_member_declaration,
	{ type: "CHOICE" },
	"grammar.rules._protocol_member_declaration"
);

AssertGrammarShape(Grammar.rules._attribute_argument, { type: "CHOICE" }, "grammar.rules._attribute_argument");
AssertGrammarShape(Grammar.rules.type_constraints, { type: "PREC_RIGHT" }, "grammar.rules.type_constraints");

AssertGrammarShape(
	Grammar.rules.type_modifiers,
	{ type: "REPEAT1", content: { type: "SYMBOL", name: "attribute" } },
	"type_modifiers"
);

AssertGrammarShape(
	Grammar.rules._prefix_unary_operator,
	{ type: "PREC_RIGHT", content: { type: "CHOICE" } },
	"_prefix_unary_operator"
);

AssertGrammarShape(Grammar.rules.precedence_group_attribute, { type: "SEQ" }, "precedence_group_attribute");

// 条件コンパイルの機能照会も，通常の呼出でなくディレクティブの条件として読む
AssertGrammarShape(
	Grammar.rules._compilation_condition,
	{ type: "PREC_RIGHT", content: { type: "CHOICE" } },
	"_compilation_condition"
);

const CompilationConditions = Grammar.rules._compilation_condition.content.members;

for(const Name of ["hasAttribute", "hasFeature"]) {
	CompilationConditions.push(
		{
			type: "SEQ",
			members: [
				{ type: "STRING", value: Name },
				{ type: "STRING", value: "(" },
				{ type: "SYMBOL", name: "simple_identifier" },
				{ type: "STRING", value: ")" }
			]
		}
	);
}

// 型引数の既存規則への動的な優先順位の付与
Grammar.rules.type_arguments = { type: "PREC_DYNAMIC", value: 1, content: Grammar.rules.type_arguments };

// 要素数０のタプルも，値のタプルとして同じ括弧のノードへ含める
const TupleMembers = Grammar.rules.tuple_expression.content.members;

TupleMembers[1] = { type: "CHOICE", members: [TupleMembers[1], { type: "BLANK" }] };

// 配列の空タプルは１つの規則で包み，括弧のトークンを別々のタプルへ読み替えない
Grammar.rules._empty_array_tuple = {
	type: "PREC_DYNAMIC",
	value: 1,
	content: { type: "SEQ", members: [{ type: "STRING", value: "(" }, { type: "STRING", value: ")" }] }
};

const ArrayElement = Grammar.rules.array_literal.members[1].members[0].members[0];

AssertGrammarShape(
	ArrayElement,
	{ type: "FIELD", name: "element", content: { type: "SYMBOL", name: "_expression" } },
	"array_literal.element"
);

ArrayElement.content = {
	type: "CHOICE",
	members: [
		ArrayElement.content,
		{ type: "ALIAS", content: { type: "SYMBOL", name: "_empty_array_tuple" }, named: true, value: "tuple_expression" }
	]
};

const FollowingArrayElement = Grammar.rules.array_literal.members[1].members[0].members[1].content.members[1];

AssertGrammarShape(
	FollowingArrayElement,
	{ type: "FIELD", name: "element", content: { type: "SYMBOL", name: "_expression" } },
	"array_literal.following_element"
);

FollowingArrayElement.content = ArrayElement.content;
// コンパイラーの診断は，型の種類を問わずメンバーの位置でも受ける
Grammar.rules._type_level_declaration.members.push({ type: "SYMBOL", name: "diagnostic" });
Grammar.rules._protocol_member_declaration.members.push({ type: "SYMBOL", name: "diagnostic" });
// 属性の名前に依らず，既存の `where` の型制約を属性の実引数にも認める
Grammar.rules._attribute_argument.members.push({ type: "SYMBOL", name: "type_constraints" });
// 関数型の返戻位置でも所有権の修飾を読み，型名として途中で閉じない
AssertGrammarShape(Grammar.rules.function_type, { type: "SEQ" }, "grammar.rules.function_type");

const FunctionResult = Grammar.rules.function_type.members.at(-1);

AssertGrammarShape(FunctionResult, { type: "FIELD", name: "return_type" }, "function_type.return_type");

FunctionResult.content = {
	type: "SEQ",
	members: [{ type: "CHOICE", members: [{ type: "STRING", value: "sending" }, { type: "BLANK" }] }, FunctionResult.content]
};

// 関数型の実行分離の修飾は，属性と同じ型の前置位置で読む
Grammar.rules.type_modifiers.content = {
	type: "CHOICE",
	members: [
		Grammar.rules.type_modifiers.content,
		{
			type: "SEQ",
			members: [
				{ type: "STRING", value: "nonisolated" },
				{ type: "STRING", value: "(" },
				{ type: "STRING", value: "nonsending" },
				{ type: "STRING", value: ")" }
			]
		}
	]
};

// 前置のスラッシュを，正規表現の開始と区別して既存の前置式へ含める
const DivisionOperator = Grammar.rules._multiplicative_operator.members[1];

AssertGrammarShape(
	DivisionOperator,
	{
		type: "ALIAS",
		content: { type: "TOKEN", content: { type: "PREC", value: -4, content: { type: "STRING", value: "/" } } },
		named: false,
		value: "/"
	},
	"_multiplicative_operator.division"
);

Grammar.rules._prefix_unary_operator.content.members.push(DivisionOperator);

// `case` の式パターンも，束縛と同じ条件位置で読める様にする
const CasePattern = Grammar.rules._direct_or_indirect_binding.members[0].members[1].members[1];

AssertGrammarShape(CasePattern, { type: "SYMBOL", name: "_binding_pattern_no_expr" }, "case.pattern");

Grammar.rules._direct_or_indirect_binding.members[0].members[1].members[1] =
{ type: "CHOICE", members: [CasePattern, { type: "SYMBOL", name: "range_expression" }] };

Grammar.conflicts.push(
	["_binary_expression", "_direct_or_indirect_binding"],
	["_empty_array_tuple", "tuple_expression", "tuple_type"],
	["_multiplicative_operator", "_prefix_unary_operator"],
	["_parameter_ownership_modifier", "function_type"]
);

// 型付クロージャでも外部スキャナーの感嘆符を葉として読み，`bang` の本体を匿名ノードへ変えない
const LambdaType = Grammar.rules.lambda_parameter.members[0].members[2].content.members.at(-1);

AssertGrammarShape(
	LambdaType,
	{ type: "FIELD", name: "type", content: { type: "SYMBOL", name: "_possibly_implicitly_unwrapped_type" } },
	"lambda_parameter.type"
);

AssertGrammarShape(
	Grammar.rules.bang,
	{ type: "CHOICE", members: [{ type: "SYMBOL", name: "_bang_custom" }, { type: "STRING", value: "!" }] },
	"bang"
);

const UnwrappedType = structuredClone(Grammar.rules._possibly_implicitly_unwrapped_type);

AssertGrammarShape(
	UnwrappedType,
	{
		type: "SEQ",
		members: [
			{ type: "SYMBOL", name: "_type" },
			{ type: "CHOICE", members: [{ type: "IMMEDIATE_TOKEN", content: { type: "STRING", value: "!" } }, { type: "BLANK" }] }
		]
	},
	"_possibly_implicitly_unwrapped_type"
);

UnwrappedType.members[1].members.push({ type: "ALIAS", content: Grammar.rules.bang.members[0], named: false, value: "!" });
LambdaType.content = UnwrappedType;

// グループの関係の属性は，カンマで列挙した全ての名前を保持する
const GroupValue = Grammar.rules.precedence_group_attribute.members[2].members[0];

AssertGrammarShape(GroupValue, { type: "SYMBOL", name: "simple_identifier" }, "precedence_group_attribute.value");

Grammar.rules.precedence_group_attribute.members[2].members[0] = {
	type: "SEQ",
	members: [GroupValue, { type: "REPEAT", content: { type: "SEQ", members: [{ type: "STRING", value: "," }, GroupValue] } }]
};

// 三項演算子は右結合で，偽の枝に続く三項演算子を枝の中へ含める
const TernaryFalse = Grammar.rules.ternary_expression.content.members.at(-1);

AssertGrammarShape(
	TernaryFalse,
	{ type: "FIELD", name: "if_false", content: { type: "SYMBOL", name: "_expr_hack_at_ternary_binary_suffix" } },
	"ternary_expression.if_false"
);

// 偽の枝の三項演算子だけを１段高い優先順位で読み，後続のクロージャ等の他の演算子の結合は変えない
TernaryFalse.content = {
	type: "CHOICE",
	members: [
		TernaryFalse.content,
		{ type: "ALIAS", content: { type: "SYMBOL", name: "_ternary_chain" }, named: true, value: "ternary_expression" }
	]
};

Grammar.rules._ternary_chain = {
	type: "PREC_RIGHT",
	value: Grammar.rules.ternary_expression.value + 1,
	content: structuredClone(Grammar.rules.ternary_expression.content)
};

// 言語の識別子の先頭・後続の文字の範囲（`Box₂`, `€` 等）を，Unicode の識別子の性質に無い文字も含めて読む
const IdentifierHead =
"\\x{A8}\\x{AA}\\x{AD}\\x{AF}\\x{B2}-\\x{B5}\\x{B7}-\\x{BA}\\x{BC}-\\x{BE}\\x{C0}-\\x{D6}\\x{D8}-\\x{F6}\\x{F8}-\\x{FF}" +
"\\x{100}-\\x{2FF}\\x{370}-\\x{167F}\\x{1681}-\\x{180D}\\x{180F}-\\x{1DBF}\\x{1E00}-\\x{1FFF}\\x{200B}-\\x{200D}" +
"\\x{202A}-\\x{202E}\\x{203F}-\\x{2040}\\x{2054}\\x{2060}-\\x{206F}\\x{2070}-\\x{20CF}\\x{2100}-\\x{218F}\\x{2460}-\\x{24FF}" +
"\\x{2776}-\\x{2793}\\x{2C00}-\\x{2DFF}\\x{2E80}-\\x{2FFF}\\x{3004}-\\x{3007}\\x{3021}-\\x{302F}\\x{3031}-\\x{303F}" +
"\\x{3040}-\\x{D7FF}\\x{F900}-\\x{FD3D}\\x{FD40}-\\x{FDCF}\\x{FDF0}-\\x{FE1F}\\x{FE30}-\\x{FE44}\\x{FE47}-\\x{FFFD}" +
"\\x{10000}-\\x{1FFFD}\\x{20000}-\\x{2FFFD}\\x{30000}-\\x{3FFFD}\\x{40000}-\\x{4FFFD}\\x{50000}-\\x{5FFFD}" +
"\\x{60000}-\\x{6FFFD}\\x{70000}-\\x{7FFFD}\\x{80000}-\\x{8FFFD}\\x{90000}-\\x{9FFFD}\\x{A0000}-\\x{AFFFD}" +
"\\x{B0000}-\\x{BFFFD}\\x{C0000}-\\x{CFFFD}\\x{D0000}-\\x{DFFFD}\\x{E0000}-\\x{EFFFD}";

const IdentifierBody = "\\x{300}-\\x{36F}\\x{1DC0}-\\x{1DFF}\\x{20D0}-\\x{20FF}\\x{FE20}-\\x{FE2F}";

const NamePattern = "[_\\p{XID_Start}\\p{Emoji}&&[^0-9#*]](\\p{EMod}|\\x{FE0F}\\x{20E3}?)?" +
"([_\\p{XID_Continue}\\p{Emoji}\\x{200D}](\\p{EMod}|\\x{FE0F}\\x{20E3}?)?)*";

AssertGrammarShape(
	Grammar.rules.simple_identifier,
	{
		type: "CHOICE",
		members: [
			{ type: "PATTERN", value: NamePattern },
			{ type: "PATTERN" },
			{ type: "PATTERN" },
			{ type: "TOKEN", content: { type: "SEQ", members: [{ type: "STRING", value: "$" }, { type: "PATTERN", value: NamePattern }] } },
			{ type: "SYMBOL", name: "_contextual_simple_identifier" }
		]
	},
	"simple_identifier"
);

const ExtendedName = NamePattern.replace("\\p{Emoji}&&", () => "\\p{Emoji}" + IdentifierHead + "&&").replace(
	"\\x{200D}]",
	() => "\\x{200D}" + IdentifierHead + IdentifierBody + "]"
);

Grammar.rules.simple_identifier.members[0].value = ExtendedName;
Grammar.rules.simple_identifier.members[3].content.members[1].value = ExtendedName;
// 拡張した文法の出力
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

// 同じ入口で外部スキャナーの境界の判定も拡張する（文法の形だけを検査する入力にはスキャナーが無い）
const ScannerSrc = Path.join(Path.dirname(Src), "scanner.c");

if(FileSystem.existsSync(ScannerSrc)) {
	// 上流の分岐の条件を書き換える断片の為，括弧の前の空白とインデントは上流のスキャナーの書方に合わせる
	// 改行の後のブロックコメントを返した直後の判定は，コメントの前の改行を引継ぎ，同じ行に続く前置の演算子等を前の文へ繋げない
	// コメントの後に改行が在る場合と，コメントを読む位置は元の判定の儘とし，元の文法が正しく読む木を変えない
	const Edits = [
		[
			"struct ScannerState {\n    uint32_t ongoing_raw_str_hash_count;\n};",
			"struct ScannerState {\n    uint32_t ongoing_raw_str_hash_count;\n    uint32_t newline_comment_end_column;\n" +
			"    bool is_after_newline_comment;\n};"
		],
		[
			"    state->ongoing_raw_str_hash_count = 0;\n}",
			"    state->ongoing_raw_str_hash_count = 0;\n    state->is_after_newline_comment = false;\n}"
		],
		[
			"    buffer[3] = (hash_count) & 0xff;\n    return 4;\n}",
			"    buffer[3] = (hash_count) & 0xff;\n    if (!state->is_after_newline_comment) {\n        return 4;\n    }\n" +
			"    memcpy(&buffer[4], &state->newline_comment_end_column, sizeof(uint32_t));\n    return 4 + sizeof(uint32_t);\n}"
		],
		[
			"    unsigned length\n) {\n    if (length < 4) {",
			"    unsigned length\n) {\n    struct ScannerState *comment_state = (struct ScannerState *)payload;\n" +
			"    comment_state->is_after_newline_comment = length == 4 + sizeof(uint32_t);\n" +
			"    if (comment_state->is_after_newline_comment) {\n" +
			"        memcpy(&comment_state->newline_comment_end_column, &buffer[4], sizeof(uint32_t));\n    }\n    if (length < 4) {"
		],
		[
			"    const bool *valid_symbols,\n    enum TokenType *symbol_result\n) {\n    enum ParseDirective ws_directive = CONTINUE_PARSING_NOTHING_FOUND;",
			"    const bool *valid_symbols,\n    bool is_after_newline_comment,\n    enum TokenType *symbol_result\n) {\n" +
			"    enum ParseDirective ws_directive = is_after_newline_comment ? CONTINUE_PARSING_TOKEN_FOUND : CONTINUE_PARSING_NOTHING_FOUND;"
		],
		[
			"    enum ParseDirective ws_directive = eat_whitespace(lexer, valid_symbols, &ws_result);\n" +
			"    if (ws_directive == STOP_PARSING_TOKEN_FOUND) {\n        lexer->result_symbol = ws_result;\n        return true;\n    }",
			"    bool is_after_newline_comment =\n        state->is_after_newline_comment && lexer->get_column(lexer) == state->newline_comment_end_column;\n" +
			"    state->is_after_newline_comment = false;\n" +
			"    enum ParseDirective ws_directive = eat_whitespace(lexer, valid_symbols, is_after_newline_comment, &ws_result);\n" +
			"    if (ws_directive == STOP_PARSING_TOKEN_FOUND) {\n        lexer->result_symbol = ws_result;\n" +
			"        if (ws_result == BLOCK_COMMENT && valid_symbols[IMPLICIT_SEMI] && valid_symbols[EXPLICIT_SEMI]) {\n" +
			"            state->is_after_newline_comment = true;\n" +
			"            state->newline_comment_end_column = lexer->get_column(lexer);\n        }\n        return true;\n    }"
		]
	];
	let Extended = FileSystem.readFileSync(ScannerSrc, "utf8");
	for(const [Original, Replacement] of Edits) {
		// 上流の処理が変われば，未確認のスキャナーを生成せず失敗させる
		if(Extended.split(Original).length != 2) throw new Error("Swift scanner shape mismatch at " + Original.split("\n")[0].trim());
		Extended = Extended.replace(Original, () => Replacement);
	}
	FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Extended);
}
