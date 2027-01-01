import {
	ExtendAlternateTypeQualifiers,
	ExtendAtomicTypeSpecifier,
	ExtendBracketPairs,
	ExtendCallingConventions,
	ExtendCaseRanges,
	ExtendCastOperands,
	ExtendComplexTypeSpecifiers,
	ExtendComputedGoto,
	ExtendControlLabels,
	ExtendDetachedElse,
	ExtendDirectiveStringArguments,
	ExtendDirectiveTails,
	ExtendEnumeratorBranches,
	ExtendGnuAttributes,
	ExtendInitializedAsmLabels,
	ExtendInitializerBranches,
	ExtendLabelValues,
	ExtendMemberMacros,
	ExtendNamedVariadicParameters,
	ExtendPreprocFunctionBodies,
	ExtendReferences,
	ExtendSizeofTypes,
	ExtendThreadLocalSpecifier,
	ExtendTrailingAttributes,
	ExtendTypeArguments,
	ExtendUnnamedBitfields,
	NamedStringScanner
} from "./CFamilyGrammar.mjs";

import {AssertGrammarShape} from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパスと，フィールド宣言の元の構造
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "UTF-8"));

AssertGrammarShape(Grammar.reserved, {}, "grammar.reserved");
Grammar.reserved = JSON.parse(FileSystem.readFileSync(new URL("reserved-c.json", import.meta.url), "UTF-8")).reserved;

AssertGrammarShape(
	Grammar,
	{
		name: "c",
		rules: {
			field_declaration: {
				type: "SEQ",
				members: [
					{type: "SYMBOL", name: "_declaration_specifiers"},
					{type: "CHOICE", members: [{type: "SYMBOL", name: "_field_declaration_declarator"}, {type: "BLANK"}]},
					{type: "CHOICE", members: [{type: "SYMBOL", name: "attribute_specifier"}, {type: "BLANK"}]},
					{type: "STRING", value: ";"}
				]
			}
		}
	},
	"grammar"
);

ExtendUnnamedBitfields(Grammar, Grammar.rules._field_declaration_declarator, false);
ExtendAtomicTypeSpecifier(Grammar);
ExtendAlternateTypeQualifiers(Grammar);
ExtendCallingConventions(Grammar, []);
ExtendCaseRanges(Grammar);
ExtendCastOperands(Grammar);
ExtendComputedGoto(Grammar);

// ラベルの対象を必須の儘保ち，コロンの後にマクロ定義の並びを許す
const Label = Grammar.rules.labeled_statement;

AssertGrammarShape(Label, {type: "SEQ", members: [{}, {type: "STRING", value: ":"}, {type: "CHOICE"}]}, "labeled_statement");

Label.members.splice(
	2,
	0,
	{
		type: "REPEAT",
		content: {type: "CHOICE", members: [{type: "SYMBOL", name: "preproc_def"}, {type: "SYMBOL", name: "preproc_function_def"}]}
	}
);

ExtendControlLabels(Grammar);
ExtendDirectiveStringArguments(Grammar);
ExtendDirectiveTails(Grammar);
ExtendEnumeratorBranches(Grammar);
ExtendGnuAttributes(Grammar);
ExtendInitializedAsmLabels(Grammar);
ExtendLabelValues(Grammar);
ExtendNamedVariadicParameters(Grammar);

ExtendPreprocFunctionBodies(
	Grammar,
	["_old_style_function_definition", "function_definition"],
	{function_definition: "declaration"}
);

ExtendThreadLocalSpecifier(Grammar);
ExtendTrailingAttributes(Grammar);
// 最上位の関数の定義に，戻値型を省いた C89 の形 (`main() { … }`) を加える
// 名前の後の括弧の並びと本体で定義と確定する迄は，`;` の無いマクロの呼出等の他の読みとエラーの回復を優先し，確定した定義は，元の文法が名前を型，括弧の中を宣言子の名前と読む誤読より優先する
AssertGrammarShape(Grammar.rules._top_level_item, {type: "CHOICE"}, "grammar.rules._top_level_item");

AssertGrammarShape(
	Grammar.rules._old_style_parameter_list,
	{type: "SEQ", members: [{type: "STRING", value: "("}, {}, {type: "STRING", value: ")"}]},
	"grammar.rules._old_style_parameter_list"
);

Grammar.rules._untyped_function_name = {type: "PREC_DYNAMIC", value: -1, content: {type: "SYMBOL", name: "identifier"}};

Grammar.rules._untyped_function_declarator = {
	type: "SEQ",
	members: [
		{type: "FIELD", name: "declarator", content: {type: "SYMBOL", name: "_untyped_function_name"}},
		{
			type: "FIELD",
			name: "parameters",
			content: {
				type: "CHOICE",
				members: [
					{type: "SYMBOL", name: "parameter_list"},
					{type: "ALIAS", named: true, value: "parameter_list", content: {type: "SYMBOL", name: "_old_style_parameter_list"}}
				]
			}
		}
	]
};

Grammar.rules._untyped_function_definition = {
	type: "PREC_DYNAMIC",
	value: 2,
	content: {
		type: "SEQ",
		members: [
			{type: "REPEAT", content: {type: "SYMBOL", name: "_declaration_modifiers"}},
			{
				type: "FIELD",
				name: "declarator",
				content:
				{type: "ALIAS", named: true, value: "function_declarator", content: {type: "SYMBOL", name: "_untyped_function_declarator"}}
			},
			{type: "FIELD", name: "body", content: {type: "SYMBOL", name: "compound_statement"}}
		]
	}
};

Grammar.conflicts.push(
	["type_specifier", "expression", "macro_type_specifier", "_untyped_function_name"],
	["type_specifier", "macro_type_specifier", "_untyped_function_name"]
);

Grammar.rules._top_level_item.members.push(
	{type: "ALIAS", named: true, value: "function_definition", content: {type: "SYMBOL", name: "_untyped_function_definition"}}
);

// 名前の無い列挙型にも名前付と同じ基底の型の指定を許し，本体を必須にする
// 基底の型には，語を並べた型と，本体が続く型の名前も置ける（`enum E : unsigned char { … }`, C23 6.7.3.3）
const Enumeration = Grammar.rules.enum_specifier;

AssertGrammarShape(
	Enumeration,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "enum"},
			{
				type: "CHOICE",
				members: [
					{
						type: "SEQ",
						members: [
							{type: "FIELD", name: "name"},
							{
								type: "CHOICE",
								members: [
									{
										type: "SEQ",
										members:
										[{type: "STRING", value: ":"}, {type: "FIELD", name: "underlying_type", content: {type: "SYMBOL", name: "primitive_type"}}]
									},
									{type: "BLANK"}
								]
							},
							{type: "FIELD", name: "body"}
						]
					},
					{type: "FIELD", name: "body", content: {type: "SYMBOL", name: "enumerator_list"}}
				]
			},
			{type: "CHOICE", members: [{type: "SYMBOL", name: "attribute_specifier"}, {type: "BLANK"}]}
		]
	},
	"grammar.rules.enum_specifier"
);

const Heads = Enumeration.members[1].members;
const Base = Heads[0].members[1].members[0];
const NamedBase = structuredClone(Base);

NamedBase.members[1].content = {type: "SYMBOL", name: "_type_identifier"};
Base.members[1].content = {type: "CHOICE", members: [Base.members[1].content, {type: "SYMBOL", name: "sized_type_specifier"}]};

Heads.push(
	{type: "SEQ", members: [Heads[0].members[0], NamedBase, Heads[1]]},
	{type: "SEQ", members: [{type: "CHOICE", members: [Base, NamedBase]}, Heads[1]]}
);

// 型定義の中では，基底の型の語の後の型の語を，複数の語の型の続きとも宣言子とも読める
Grammar.conflicts.push(["sized_type_specifier", "enum_specifier"]);

// 型名の最上位の関数の宣言子と，其れを括弧で囲み得る宣言子（関数型への型変換・`sizeof` 等の制約違反の形，C11 6.5.3.4，6.5.4）は，同じトークン列の式等の他の読みより劣後させる
AssertGrammarShape(
	Grammar.rules.type_descriptor,
	{
		type: "SEQ",
		members: [
			{type: "REPEAT"},
			{type: "FIELD", name: "type"},
			{type: "REPEAT"},
			{
				type: "FIELD",
				name: "declarator",
				content: {type: "CHOICE", members: [{type: "SYMBOL", name: "_abstract_declarator"}, {type: "BLANK"}]}
			}
		]
	},
	"grammar.rules.type_descriptor"
);

AssertGrammarShape(
	Grammar.rules._abstract_declarator,
	{
		type: "CHOICE",
		members: [
			{type: "SYMBOL", name: "abstract_pointer_declarator"},
			{type: "SYMBOL", name: "abstract_function_declarator"},
			{type: "SYMBOL", name: "abstract_array_declarator"},
			{type: "SYMBOL", name: "abstract_parenthesized_declarator"}
		]
	},
	"grammar.rules._abstract_declarator"
);

Grammar.rules.type_descriptor.members[3].content.members.splice(
	0,
	1,
	...Grammar.rules._abstract_declarator.members.map(
		Declarator => Declarator.name === "abstract_function_declarator" || Declarator.name === "abstract_parenthesized_declarator" ?
		{type: "PREC_DYNAMIC", value: -1, content: Declarator} :
		Declarator
	)
);

// 標準の属性の並びは，`enum`・`struct`・`union` の語の直後にも置ける (`struct [[deprecated]] S {}`, C23 6.7.3)
for(const [Rule, Word] of [["enum_specifier", "enum"], ["struct_specifier", "struct"], ["union_specifier", "union"]]) {
	const Part = Grammar.rules[Rule].content ?? Grammar.rules[Rule];
	AssertGrammarShape(Part.members[0], {type: "STRING", value: Word}, Rule);
	Part.members.splice(1, 0, {type: "REPEAT", content: {type: "SYMBOL", name: "attribute_declaration"}});
}

// 型を持たない宣言の `auto` と，同じ推論を行う GNU 拡張の `__auto_type` は，初期値から型を推論する型指定子である (`auto alpha = 1;`, C23 6.7.10)
// 型の在る宣言の `auto` は，元の文法と同じく記憶域クラス指定子として読む
Grammar.rules._inferred_type = {
	type: "PREC_DYNAMIC",
	value: -1,
	content: {type: "CHOICE", members: [{type: "STRING", value: "auto"}, {type: "STRING", value: "__auto_type"}]}
};

Grammar.rules.type_specifier.members.push(
	{type: "ALIAS", named: true, value: "placeholder_type_specifier", content: {type: "SYMBOL", name: "_inferred_type"}}
);

Grammar.conflicts.push(["storage_class_specifier", "_inferred_type"]);

// 隣接する文字列の項には，文字列へ展開するマクロの呼出も置ける (`STR(alpha) "b"`)
AssertGrammarShape(
	Grammar.rules.concatenated_string,
	{type: "PREC_RIGHT", content: {type: "SEQ", members: [{type: "CHOICE"}, {type: "REPEAT"}]}},
	"concatenated_string"
);

Grammar.rules.concatenated_string.content.members[0].members.push(
	{type: "SEQ", members: [{type: "SYMBOL", name: "call_expression"}, {type: "SYMBOL", name: "string_literal"}]}
);

ExtendComplexTypeSpecifiers(Grammar, ["_Complex", "_Imaginary"]);
ExtendDetachedElse(Grammar, ["preproc_if", "preproc_ifdef"], ["preproc_else", "preproc_elif", "preproc_elifdef"]);
ExtendSizeofTypes(Grammar);
ExtendTypeArguments(Grammar, true, []);
ExtendMemberMacros(Grammar, 1, ["type_specifier", "macro_type_specifier"]);
Grammar.conflicts.push(["expression", "_argument_type_name"]);
ExtendInitializerBranches(Grammar);
ExtendReferences(Grammar, ["enum_specifier"], "attribute_declaration", {type: "SYMBOL", name: "attribute_specifier"});
// 全ての外部トークンが有効な回復時を識別する為の番兵
Grammar.externals.push({type: "SYMBOL", name: "_named_string_start"}, {type: "SYMBOL", name: "_error_sentinel"});
ExtendBracketPairs(Grammar, ["attribute_declaration"]);
// 拡張した文法の出力
FileSystem.mkdirSync(Output, {recursive: true});
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

FileSystem.writeFileSync(Path.join(Output, "scanner.c"), `#include "tree_sitter/parser.h"
#include <string.h>
#include <wctype.h>
${NamedStringScanner(Grammar)}
void *tree_sitter_c_external_scanner_create(void) { return NULL; }
void tree_sitter_c_external_scanner_destroy(void *payload) {}
unsigned tree_sitter_c_external_scanner_serialize(void *payload, char *buffer) { return 0; }
void tree_sitter_c_external_scanner_deserialize(void *payload, const char *buffer, unsigned length) {}
bool tree_sitter_c_external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {
    if (!valid_symbols[0] || valid_symbols[1]) return false;
    lexer->result_symbol = 0;
    return scan_named_string(lexer);
}
`);
