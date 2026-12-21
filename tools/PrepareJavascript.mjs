import {
	ExtendJsxString,
	ExtendJsxText,
	ExtendTaggedTemplate,
	GetScannerEdits,
	MarkDeclarationWords
} from "./EcmaScriptGrammar.mjs";

import { AssertGrammarShape } from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));

ExtendJsxText(Grammar);
ExtendJsxString(Grammar);
ExtendTaggedTemplate(Grammar);
MarkDeclarationWords(Grammar, ["lexical_declaration", "field_definition", "method_definition"]);

// JSX の名前だけで予約語の制限を外し，通常の式の識別子を保持する
AssertGrammarShape(
	Grammar,
	{
		name: "javascript",
		reserved: { properties: [] },
		rules: {
			_reserved_identifier: { type: "CHOICE" },
			_jsx_identifier: {
				type: "CHOICE",
				members: [
					{ type: "ALIAS", content: { type: "SYMBOL", name: "jsx_identifier" }, named: true, value: "identifier" },
					{ type: "SYMBOL", name: "identifier" }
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
									{ type: "SYMBOL", name: "identifier" },
									{ type: "ALIAS", content: { type: "SYMBOL", name: "nested_identifier" }, named: true, value: "member_expression" }
								]
							}
						},
						{ type: "STRING", value: "." },
						{
							type: "FIELD",
							name: "property",
							content: { type: "ALIAS", content: { type: "SYMBOL", name: "identifier" }, named: true, value: "property_identifier" }
						}
					]
				}
			}
		}
	},
	"grammar"
);

// タグ・属性・名前空間及びメンバー名で，同じ予約語無の文脈を使う
const Members = Grammar.rules.nested_identifier.content.members;

for(
	const [Owner, Key] of [[Grammar.rules._jsx_identifier.members, 1], [Members[0].content.members, 0], [Members[2], "content"]]
) Owner[Key] = { type: "RESERVED", content: Owner[Key], context_name: "properties" };

// 宣言の開始以外の `using` は，代入・呼出・束縛で通常の識別子として読む
Grammar.rules._reserved_identifier.members.push({ type: "STRING", value: "using" });
// リソースの宣言は分割代入を許さない為，`using [` は識別子への添字として読む
Grammar.precedences.push([{ type: "SYMBOL", name: "primary_expression" }, { type: "SYMBOL", name: "using_declaration" }]);

// 古典スクリプトの HTML 風コメントの閉じ（言語仕様の附属書 B）を，演算子の位置でも行頭と複数行のブロックコメントの後で読む外部スキャナーの関数
// 行の終わりを挟む後置の `--` は無い為，閉じを `--` と `>` に読む元の木は，古典スクリプトとモジュールの何方の読みとも一致しない
const OperatorPosition = `/**
 * 行の終わりの文字の判定
 * O(1)
 * @param Char 判定する文字
 * @return 改行・復帰・行区切・段落区切の何れかなら true
 */
static inline bool IsLineTerminator(const int32_t Char) {
	// 行の終わりの文字かの返戻
	return Char == '\\n' || Char == '\\r' || Char == 0X2028 || Char == 0X2029;
}

/**
 * 演算子の位置の三項演算子の \`?\` と，行頭又は複数行のブロックコメントの後に在る HTML 風コメントの閉じの読取
 * 読み進めるテキストの長さ L に対して O(L)
 * @param Lexer 演算子の位置を指すスキャナー
 * @param ValidSymbols 此の位置で受理出来る外部トークン
 * @return 三項演算子の \`?\` 又は HTML 風コメントの閉じを読めれば true
 */
static bool ScanOperatorPosition(TSLexer *const Lexer, const bool *const ValidSymbols) {
	// 空白の読飛と行頭の記録
	bool IsAtLineStart = false;
	while(iswspace(Lexer->lookahead) || Lexer->lookahead == 0X2028 || Lexer->lookahead == 0X2029) {
		IsAtLineStart |= IsLineTerminator(Lexer->lookahead);
		skip(Lexer);
	}
	// 三項演算子の \`?\` の返戻
	if(Lexer->lookahead == '?' && ValidSymbols[TERNARY_QMARK]) return scan_ternary_qmark(Lexer);
	// 閉じの前のブロックコメントの読飛
	for(bool IsFirst = true; Lexer->lookahead == '/'; IsFirst = false) {
		advance(Lexer);
		// ブロックコメントでない場合の返戻
		if(Lexer->lookahead != '*') return false;
		advance(Lexer);
		// ブロックコメントの終端迄の読飛と改行の記録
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
			HasLineBreak |= IsLineTerminator(Lexer->lookahead);
			advance(Lexer);
		}
		// ２つ目以降のブロックコメントが改行を含む場合の返戻
		if(HasLineBreak && !IsFirst) return false;
		IsAtLineStart |= HasLineBreak;
		// 行頭でもなく改行を含むブロックコメントの後でもない場合の返戻
		if(!IsAtLineStart) return false;
		while(iswspace(Lexer->lookahead) && !IsLineTerminator(Lexer->lookahead)) advance(Lexer);
		// ブロックコメントの後の行が空の場合の返戻
		if(IsLineTerminator(Lexer->lookahead)) return false;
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

// デコレーターに括弧で囲む任意の式を許す
AssertGrammarShape(
	Grammar.rules.decorator,
	{
		type: "SEQ",
		members: [{ type: "STRING", value: "@" }, { type: "CHOICE", members: [{ type: "SYMBOL", name: "identifier" }, {}, {}] }]
	},
	"grammar.rules.decorator"
);

Grammar.rules.decorator.members[1].members.push({ type: "SYMBOL", name: "parenthesized_expression" });

// 外部スキャナーの元の定義への関数の追加と，複数行のブロックコメントの後の `--` の前の文の区切
const ScannerPath = Path.join(Path.dirname(Src), "scanner.c");
let Scanner;

if(FileSystem.existsSync(ScannerPath)) {
	Scanner = FileSystem.readFileSync(ScannerPath, "utf8").replace(/\r\n?/g, "\n");
	// 上流の関数の中へ差し込む断片は，置換前の原文との照合を保ち上流の関数の中で書方が混ざらない様に，上流のインデント・空白・名前の書方に合わせる
	const Replacements = [
		...GetScannerEdits(
			"JSX_TEXT",
			"static bool scan_automatic_semicolon(TSLexer *lexer, bool comment_condition, bool *scanned_comment) {"
		),
		[
			"static bool scan_automatic_semicolon(TSLexer *lexer, bool comment_condition, bool *scanned_comment) {\n",
			"static bool scan_automatic_semicolon(TSLexer *lexer, const bool *valid_symbols, bool *scanned_comment) {\n" +
			"    const bool comment_condition = !valid_symbols[LOGICAL_OR];\n"
		],
		[
			"scan_automatic_semicolon(lexer, !valid_symbols[LOGICAL_OR], &scanned_comment)",
			"scan_automatic_semicolon(lexer, valid_symbols, &scanned_comment)"
		],
		[
			"    ACCEPT,     // Semicolon is legal, assuming a comment was encountered\n",
			"    ACCEPT,     // Semicolon is legal, assuming a comment was encountered\n    BLOCK_NEWLINE,\n"
		],
		["return saw_block_newline ? ACCEPT : NO_NEWLINE;", "return saw_block_newline ? BLOCK_NEWLINE : NO_NEWLINE;"],
		[
			"    lexer->result_symbol = AUTOMATIC_SEMICOLON;\n    lexer->mark_end(lexer);\n",
			"    lexer->result_symbol = AUTOMATIC_SEMICOLON;\n    lexer->mark_end(lexer);\n    bool crossed_block_line = false;\n"
		],
		[
			"            if (result == ACCEPT && comment_condition && lexer->lookahead != ',' && lexer->lookahead != '=') {\n",
			"            crossed_block_line |= result == BLOCK_NEWLINE;\n" +
			"            if ((result == ACCEPT || result == BLOCK_NEWLINE) && comment_condition && lexer->lookahead != ',' && lexer->lookahead != '=') {\n"
		],
		[
			"        if (!iswspace(lexer->lookahead)) {\n            return false;\n        }\n",
			"        if (!iswspace(lexer->lookahead)) {\n" +
			"            if (crossed_block_line && lexer->lookahead == '-') {\n                skip(lexer);\n                return lexer->lookahead == '-';\n            }\n" +
			"            return false;\n        }\n"
		],
		[
			"bool tree_sitter_javascript_external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {\n",
			OperatorPosition +
			"bool tree_sitter_javascript_external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {\n"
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
}

// 拡張した文法の出力
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
