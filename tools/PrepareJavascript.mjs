import {
	ExtendBindingNames,
	ExtendDecoratorNames,
	ExtendExportAttributes,
	ExtendJsxString,
	ExtendJsxTagMarks,
	ExtendJsxText,
	ExtendTaggedTemplate,
	GetScannerEdits,
	GetScannerStateEdits,
	MarkDeclarationWords,
	MarkExpressionEnds,
	MarkLeadingWords,
	MarkSettledComments,
	PreferBlockBrace,
	RequireListElements,
	RunScanner
} from "./EcmaScriptGrammar.mjs";

import {AssertGrammarShape} from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "UTF-8"));

ExtendJsxText(Grammar);
ExtendJsxString(Grammar);
ExtendJsxTagMarks(Grammar, true);
ExtendExportAttributes(Grammar);
ExtendTaggedTemplate(Grammar);
ExtendBindingNames(Grammar);
ExtendDecoratorNames(Grammar);
RequireListElements(Grammar);
PreferBlockBrace(Grammar, [["primary_expression", "await_expression", "_property_name"]]);
MarkDeclarationWords(Grammar, ["lexical_declaration", "field_definition", "method_definition"]);
MarkExpressionEnds(Grammar);
MarkLeadingWords(Grammar, ["await_expression", "export_statement"], ["await", "export"]);
MarkSettledComments(Grammar);
// 名前と待機の式の両方が成立する時は演算子を優先し，名前の有効範囲は読直しで決める
Grammar.rules.await_expression = {type: "PREC_DYNAMIC", value: 1, content: Grammar.rules.await_expression};

// JSX の名前と，取込・公開の名前だけで予約語の制限を外し，通常の式の識別子を保持する
AssertGrammarShape(
	Grammar,
	{
		name: "javascript",
		reserved: {properties: []},
		rules: {
			_reserved_identifier: {type: "CHOICE"},
			_module_export_name: {type: "CHOICE", members: [{type: "SYMBOL", name: "identifier"}, {type: "SYMBOL", name: "string"}, {}]},
			_jsx_identifier: {
				type: "CHOICE",
				members: [
					{type: "ALIAS", content: {type: "SYMBOL", name: "jsx_identifier"}, named: true, value: "identifier"},
					{type: "SYMBOL", name: "identifier"}
				]
			},
			nested_identifier: {
				type: "PREC",
				value: "member",
				content: {
					type: "SEQ",
					members: [
						{
							type: "FIELD",
							name: "object",
							content: {
								type: "CHOICE",
								members: [
									{type: "SYMBOL", name: "identifier"},
									{type: "ALIAS", content: {type: "SYMBOL", name: "nested_identifier"}, named: true, value: "member_expression"}
								]
							}
						},
						{type: "STRING", value: "."},
						{
							type: "FIELD",
							name: "property",
							content: {type: "ALIAS", content: {type: "SYMBOL", name: "identifier"}, named: true, value: "property_identifier"}
						}
					]
				}
			}
		}
	},
	"grammar"
);

// タグ・属性・名前空間・メンバー名で同じ予約語無の文脈を使う
const Members = Grammar.rules.nested_identifier.content.members;

for(
	const [Owner, Key] of [[Grammar.rules._jsx_identifier.members, 1], [Members[0].content.members, 0], [Members[2], "content"]]
) Owner[Key] = {type: "RESERVED", content: Owner[Key], context_name: "properties"};

// 外部名とローカルの識別子が同じ位置から始まる為，予約語のトークンは外部名だけで受ける
const ExternalNames = Grammar.rules._module_export_name.members;

for(const Word of Grammar.reserved.global) if(Word.value !== ExternalNames[2].value) {
	// 名前付のトークンは既存の規則を参照し，他の式の葉を変えない
	const Token = Grammar.rules[Word.value]?.type === "STRING" ? {type: "SYMBOL", name: Word.value} : Word;
	ExternalNames.push({type: "ALIAS", content: Token, named: true, value: "identifier"});
}

// 取込元を持たない公開では，別名を付ける前の名前はローカルの識別子を参照する
const ExportForms = Grammar.rules.export_statement.members[0].members[1].members;
const LocalClause = structuredClone(Grammar.rules.export_clause);
const LocalNames = LocalClause.members[1].members[0].members;

const LocalName =
{type: "ALIAS", content: {type: "SYMBOL", name: "_local_export_specifier"}, named: true, value: "export_specifier"};

AssertGrammarShape(ExportForms.at(-1), {type: "SYMBOL", name: "export_clause"}, "export_statement");

Grammar.rules._local_export_specifier =
{type: "SEQ", members: [Grammar.rules.import_specifier.members[0], Grammar.rules.export_specifier.members[1]]};

LocalNames[0] = LocalNames[1].content.members[1] = LocalName;
Grammar.rules._local_export_clause = LocalClause;

ExportForms[ExportForms.length - 1] =
{type: "ALIAS", content: {type: "SYMBOL", name: "_local_export_clause"}, named: true, value: "export_clause"};

Grammar.conflicts.push(["_module_export_name", "_local_export_specifier"]);
// 宣言の開始以外の `using` とフィールドの修飾子以外の `accessor` は，代入・呼出・束縛・名前で通常の識別子として読む
Grammar.rules._reserved_identifier.members.push({type: "STRING", value: "accessor"}, {type: "STRING", value: "using"});
// リソースの宣言は分割代入を許さない為，`using [` は識別子への添字として読む
Grammar.precedences.push([{type: "SYMBOL", name: "primary_expression"}, {type: "SYMBOL", name: "using_declaration"}]);

// 反復の初期化も文と同じリソースの宣言を受ける
const Initializer = Grammar.rules.for_statement.members[2].members[0];

AssertGrammarShape(Initializer, {type: "FIELD", name: "initializer", content: {type: "CHOICE"}}, "for_statement");
Initializer.content.members.push({type: "SYMBOL", name: "using_declaration"});

// 古典スクリプトの HTML 風コメントの閉じ（言語仕様の附属書 B）を，演算子の位置でも行頭と複数行のブロックコメントの後で読む外部スキャナーの関数
// 行の終わりを挟む後置の `--` は無い為，閉じを `--` と `>` に読む元の木は，古典スクリプトとモジュールの何方の読みとも一致しない
const OperatorPosition = `/**
 * 演算子の位置の三項演算子の \`?\` と，行頭又は複数行のブロックコメントの後に在る HTML 風コメントの閉じの読取
 * 読み進めるテキストの長さ L に対して O(L)
 * @param Lexer 演算子の位置を指すスキャナー
 * @param ValidSymbols 此の位置で受理出来る外部トークン
 * @return 三項演算子の \`?\` 又は HTML 風コメントの閉じを読めれば true
 */
static bool ScanOperatorPosition(TSLexer *const Lexer, const bool *const ValidSymbols) {
	// 空白の読飛しと行頭の記録
	bool IsAtLineStart = false;
	while(iswspace(Lexer->lookahead) || Lexer->lookahead == 0X2028 || Lexer->lookahead == 0X2029) {
		IsAtLineStart |= IsLineEnd(Lexer->lookahead);
		skip(Lexer);
	}
	// 三項演算子の \`?\` の返戻
	if(Lexer->lookahead == '?' && ValidSymbols[TERNARY_QMARK]) return scan_ternary_qmark(Lexer);
	// 閉じの前のブロックコメントの読飛し
	for(bool IsFirst = true; Lexer->lookahead == '/'; IsFirst = false) {
		advance(Lexer);
		// ブロックコメントでない場合の返戻
		if(Lexer->lookahead != '*') return false;
		advance(Lexer);
		// ブロックコメントの終端迄の読飛しと改行の記録
		bool HasLineBreak = false;
		while(true) {
			// 閉じないブロックコメントの返戻
			if(!Lexer->lookahead) return false;
			if(Lexer->lookahead == '*') {
				advance(Lexer);
				if(Lexer->lookahead == '/') {
					advance(Lexer);
					break;
				}
				continue;
			}
			HasLineBreak |= IsLineEnd(Lexer->lookahead);
			advance(Lexer);
		}
		// ２つ目以降のブロックコメントが改行を含む場合の返戻
		if(HasLineBreak && !IsFirst) return false;
		IsAtLineStart |= HasLineBreak;
		// 行頭でもなく改行を含むブロックコメントの後でもない場合の返戻
		if(!IsAtLineStart) return false;
		while(iswspace(Lexer->lookahead) && !IsLineEnd(Lexer->lookahead)) advance(Lexer);
		// ブロックコメントの後の行が空の場合の返戻
		if(IsLineEnd(Lexer->lookahead)) return false;
	}
	// 行頭でもなく改行を含むブロックコメントの後でもない場合の返戻
	if(!IsAtLineStart) return false;
	// 閉じの \`-->\` の照合
	for(unsigned Idx = 0; Idx < 3; ++Idx) {
		// 閉じの \`-->\` と異なる場合の返戻
		if(Lexer->lookahead != "-->"[Idx]) return false;
		advance(Lexer);
	}
	// 行の終わり迄の読取
	while(Lexer->lookahead && Lexer->lookahead != '\\n' && Lexer->lookahead != 0X2028 && Lexer->lookahead != 0X2029) advance(Lexer);
	// HTML 風コメントの閉じの確定
	Lexer->result_symbol = HTML_COMMENT;
	Lexer->mark_end(Lexer);
	// HTML 風コメントの閉じを読めた事の返戻
	return true;
}

`;

// アクセサーを生成するフィールド (`accessor x = 1;`) を読む
AssertGrammarShape(
	Grammar.rules.field_definition,
	{
		type: "SEQ",
		members: [
			{type: "REPEAT"},
			{type: "CHOICE"},
			{type: "FIELD", name: "property", content: {type: "SYMBOL", name: "_property_name"}},
			{type: "CHOICE"}
		]
	},
	"grammar.rules.field_definition"
);

Grammar.rules.field_definition.members.splice(
	2,
	0,
	{type: "CHOICE", members: [{type: "STRING", value: "accessor"}, {type: "BLANK"}]}
);

// 行頭の `(` は，メンバーの名前の後ではメソッドの仮引数へ続くので，其の位置を外部スキャナーへ伝える為に，スキャナーが作らない外部トークンを置く
Grammar.rules.field_definition.members.splice(
	4,
	0,
	{type: "CHOICE", members: [{type: "SYMBOL", name: "_member_name_end"}, {type: "BLANK"}]}
);

// デコレーターに括弧で囲む任意の式を許す
AssertGrammarShape(
	Grammar.rules.decorator,
	{
		type: "SEQ",
		members: [{type: "STRING", value: "@"}, {type: "CHOICE", members: [{type: "SYMBOL", name: "identifier"}, {}, {}]}]
	},
	"grammar.rules.decorator"
);

Grammar.rules.decorator.members[1].members.push({type: "SYMBOL", name: "parenthesized_expression"});

// 外部スキャナーの元の定義への関数の追加と，複数行のブロックコメントの後の `--` の前の文の区切
const ScannerPath = Path.join(Path.dirname(Src), "scanner.c");
let Scanner;

if(FileSystem.existsSync(ScannerPath)) {
	Scanner = FileSystem.readFileSync(ScannerPath, "UTF-8").replace(/\r\n?/g, "\n");
	// 上流の関数の中へ差し込む断片は，置換前の原文との照合を保ち上流の関数の中で書方が混ざらない様に，上流のインデント・空白・名前の書方に合わせる
	const Replacements = [
		...GetScannerEdits(
			"JSX_TEXT",
			"static bool scan_automatic_semicolon(TSLexer *lexer, bool comment_condition, bool *scanned_comment) {",
			"scan_whitespace_and_comments(lexer, scanned_comment, true) == REJECT"
		),
		["    ASTERISK,", "    ASTERISK,\n    MEMBER_NAME_END,\n    OPERAND_END,\n    EXPRESSION_END,\n    SETTLED_COMMENTS,"],
		["#include \"tree_sitter/parser.h\"\n", "#include \"tree_sitter/alloc.h\"\n#include \"tree_sitter/parser.h\"\n"],
		...GetScannerStateEdits("p", "b", "n"),
		[
			"static bool scan_automatic_semicolon(TSLexer *lexer, bool comment_condition, bool *scanned_comment) {\n",
			"static bool scan_automatic_semicolon(TSLexer *lexer, const bool *valid_symbols, char *state, bool *scanned_comment) {\n" +
			"    const bool is_after_end = *state & AFTER_END;\n" +
			"    const bool comment_condition = !valid_symbols[LOGICAL_OR] && !valid_symbols[EXPRESSION_END];\n"
		],
		[
			"scan_automatic_semicolon(lexer, !valid_symbols[LOGICAL_OR], &scanned_comment)",
			"scan_automatic_semicolon(lexer, valid_symbols, payload, &scanned_comment)"
		],
		[
			"    ACCEPT,     // Semicolon is legal, assuming a comment was encountered\n",
			"    ACCEPT,     // Semicolon is legal, assuming a comment was encountered\n    BLOCK_NEWLINE,\n"
		],
		["return saw_block_newline ? ACCEPT : NO_NEWLINE;", "return saw_block_newline ? BLOCK_NEWLINE : NO_NEWLINE;"],
		// 同じ行に並ぶコメントの列の先頭で文を終えないと決めた時に，後のコメントから同じ判定を繰り返さない
		["if (lexer->lookahead != '/' && !consume) {", "if (!consume) {"],
		[
			"        if (lexer->lookahead == '/') {\n            WhitespaceResult result",
			"        if (lexer->lookahead == '/') {\n" +
			"            if (*scanned_comment) {\n                *state |= IN_COMMENTS;\n            }\n\n" +
			"            WhitespaceResult result"
		],
		[
			"    lexer->result_symbol = AUTOMATIC_SEMICOLON;\n    lexer->mark_end(lexer);\n",
			"    lexer->result_symbol = AUTOMATIC_SEMICOLON;\n    lexer->mark_end(lexer);\n    bool crossed_block_line = false;\n    bool is_comment_break = false;\n    bool is_at_token = false;\n"
		],
		// コメントの中の改行の後も，次のトークンを読んでから文を終えるかを決める（`,`・`=`・`;`・取込元の属性は文の続き，ECMA-262 12.4）
		[
			"            if (result == ACCEPT && comment_condition && lexer->lookahead != ',' && lexer->lookahead != '=') {\n                return true;\n",
			"            crossed_block_line = result == BLOCK_NEWLINE || crossed_block_line && result != ACCEPT;\n" +
			"            if ((result == ACCEPT || result == BLOCK_NEWLINE) && comment_condition) {\n                is_comment_break = true;\n                break;\n            }\n\n" +
			"            if (lexer->lookahead == '/') {\n                continue;\n"
		],
		[
			"            if (result == REJECT) {\n                return false;\n",
			"            if (result == REJECT) {\n                return crossed_block_line && !CanContinue(lexer, '/', valid_symbols, is_after_end) && EndExpression(lexer, valid_symbols);\n"
		],
		[
			"    skip(lexer);\n\n    if (scan_whitespace_and_comments(lexer, scanned_comment, true) == REJECT) {\n        return false;\n    }\n",
			"    if (!is_comment_break && !is_at_token) {\n        skip(lexer);\n    }\n\n" +
			"    if (scan_whitespace_and_comments(lexer, scanned_comment, true) == REJECT) {\n" +
			"        return is_comment_break || !CanContinue(lexer, '/', valid_symbols, is_after_end) && EndExpression(lexer, valid_symbols);\n    }\n"
		],
		[
			"    switch (lexer->lookahead) {\n        case '`':\n",
			"    if (IsAmbiguousStart(lexer->lookahead)) {\n" +
			"        if (!CanContinue(lexer, lexer->lookahead, valid_symbols, is_after_end)) {\n" +
			"            return EndExpression(lexer, valid_symbols);\n        }\n" +
			"    } else if (is_comment_break && lexer->lookahead != 'i') {\n        return lexer->lookahead != ',' && lexer->lookahead != '=' && lexer->lookahead != ';';\n    }\n\n" +
			"    if (is_at_token && valid_symbols[DECLARATION_WORD_END] && !IsAmbiguousStart(lexer->lookahead)) {\n        return false;\n    }\n\n" +
			"    switch (lexer->lookahead) {\n        case '`':\n"
		],
		[
			"        if (!iswspace(lexer->lookahead)) {\n            return false;\n        }\n",
			"        if (!iswspace(lexer->lookahead)) {\n" +
			"            if (!crossed_block_line) {\n                return false;\n            }\n" +
			"            is_at_token = true;\n            break;\n        }\n"
		],
		[
			"bool tree_sitter_javascript_external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {\n",
			OperatorPosition + "static bool external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {\n"
		],
		[
			"    if (valid_symbols[TERNARY_QMARK]) {\n        return scan_ternary_qmark(lexer);\n    }\n",
			"    if (valid_symbols[LOGICAL_OR] && valid_symbols[HTML_COMMENT] && !valid_symbols[ESCAPE_SEQUENCE] && !valid_symbols[REGEX_PATTERN]) {\n" +
			"        return ScanOperatorPosition(lexer, valid_symbols);\n    }\n\n" +
			"    if (valid_symbols[TERNARY_QMARK]) {\n        return scan_ternary_qmark(lexer);\n    }\n"
		]
	];
	for(const [Before, After] of Replacements) {
		if(Scanner.split(Before).length != 2) throw new Error("JavaScript scanner shape mismatch at " + Before);
		Scanner = Scanner.replace(Before, () => After);
	}
	Scanner += "\nbool tree_sitter_javascript_external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {\n" +
	RunScanner + "\n}\n";
}

// 拡張した文法の出力
FileSystem.mkdirSync(Output, {recursive: true});
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
