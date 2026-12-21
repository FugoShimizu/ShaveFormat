import { AssertGrammarShape } from "./GrammarShape.mjs";

/**
 * 文字参照に為らないアンパサンドを JSX の本文として読む
 * 照合する子の定義数 N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} JSX の子の文法が想定した形と異なる場合
 */
export function ExtendJsxText(Grammar) {
	// 文字参照の枝を保ち，長く一致する正当な文字参照を優先する
	AssertGrammarShape(
		Grammar.rules._jsx_child,
		{
			type: "CHOICE",
			members: [
				{ type: "SYMBOL", name: "jsx_text" },
				{ type: "SYMBOL", name: "html_character_reference" },
				{ type: "SYMBOL", name: "_jsx_element" },
				{ type: "SYMBOL", name: "jsx_expression" }
			]
		},
		"JSX children"
	);
	Grammar.rules._jsx_child.members.push(
		{ type: "ALIAS", named: true, value: "jsx_text", content: { type: "STRING", value: "&" } }
	);
	// 終了
	return;
}

/**
 * 文字参照に為らないアンパサンドを JSX の属性の文字列の本文として読む
 * 照合する引用符の種類の数 N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} JSX の文字列の文法が想定した形と異なる場合
 */
export function ExtendJsxString(Grammar) {
	// 文字参照の枝を保ち，長く一致する正当な文字参照を優先する
	// 本文の断片の規則の名前 `Name` から，断片と文字参照の繰返を属性の文字列の本体として作る
	const Body = Name => (
		{
			type: "REPEAT",
			content: {
				type: "CHOICE",
				members: [
					{ type: "ALIAS", content: { type: "SYMBOL", name: Name }, named: true, value: "string_fragment" },
					{ type: "SYMBOL", name: "html_character_reference" }
				]
			}
		}
	);
	AssertGrammarShape(
		Grammar.rules._jsx_string,
		{
			type: "CHOICE",
			members: [
				{
					type: "SEQ",
					members: [{ type: "STRING", value: "\"" }, Body("unescaped_double_jsx_string_fragment"), { type: "STRING", value: "\"" }]
				},
				{
					type: "SEQ",
					members: [{ type: "STRING", value: "'" }, Body("unescaped_single_jsx_string_fragment"), { type: "STRING", value: "'" }]
				}
			]
		},
		"JSX string"
	);
	for(const Quoted of Grammar.rules._jsx_string.members) {
		Quoted.members[1].content.members.push(
			{
				type: "ALIAS",
				named: true,
				value: "string_fragment",
				content: { type: "IMMEDIATE_TOKEN", content: { type: "STRING", value: "&" } }
			}
		);
	}
	// HTML 風コメントの開始 `<!--` を文字列の中で読ませない為に，外部スキャナーへ此の位置を伝える
	Grammar.externals.push({ type: "SYMBOL", name: "html_character_reference" });
	// 終了
	return;
}

/**
 * タグ付テンプレートだけが許す不完全なエスケープ（`String.raw` の本文の `\u` の後に英字が続く物等）を，エスケープのノードとして読む
 * 照合する子の定義数 N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} テンプレート文字列・タグ付テンプレートの文法が想定した形と異なる場合
 */
export function ExtendTaggedTemplate(Grammar) {
	// 値のテンプレート文字列は不完全なエスケープを許さない為，タグ付テンプレートの本文だけを別の規則に分ける
	AssertGrammarShape(
		Grammar.rules.template_string,
		{
			type: "SEQ",
			members: [
				{ type: "STRING", value: "`" },
				{
					type: "REPEAT",
					content: {
						type: "CHOICE",
						members: [
							{ type: "ALIAS", content: { type: "SYMBOL", name: "_template_chars" }, named: true, value: "string_fragment" },
							{ type: "SYMBOL", name: "escape_sequence" },
							{ type: "SYMBOL", name: "template_substitution" }
						]
					}
				},
				{ type: "STRING", value: "`" }
			]
		},
		"template string"
	);
	const Argument = Grammar.rules.call_expression.members[1].content.members[1];
	AssertGrammarShape(
		Argument,
		{ type: "FIELD", name: "arguments", content: { type: "SYMBOL", name: "template_string" } },
		"tagged template"
	);
	const Tagged = structuredClone(Grammar.rules.template_string);
	// 長く一致する正当なエスケープを優先する
	Tagged.members[1].content.members.push(
		{
			type: "ALIAS",
			named: true,
			value: "escape_sequence",
			content: { type: "IMMEDIATE_TOKEN", content: { type: "PATTERN", value: "\\\\[xu0-7]" } }
		}
	);
	Grammar.rules._tagged_template_string = Tagged;
	Argument.content =
	{ type: "ALIAS", content: { type: "SYMBOL", name: "_tagged_template_string" }, named: true, value: "template_string" };
	// 終了
	return;
}

/**
 * 後の改行で文・メンバーを終えない宣言の語 (`let`, `static`, `get`, `set`) の位置と，演算子 `in` の位置を，外部スキャナーへ伝える
 * 対象の規則のノード数 N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @param {Array<string>} Names 宣言の語を持つ規則の名前
 * @throws {Error} 規則が宣言の語を持たない場合
 */
export function MarkDeclarationWords(Grammar, Names) {
	// `Node` の中の宣言の語の後へ，スキャナーが作らない外部トークンを置き，置いた数を返す
	const Mark = Node => {
		// 語の綴りを持たないノードの返戻
		if(!Node || typeof Node !== "object" || Node.type === "TOKEN") return 0;
		let Count = 0;
		for(const [Key, Part] of Object.entries(Node)) {
			if(Part?.type === "STRING" && ["let", "static", "get", "set"].includes(Part.value)) {
				Node[Key] = {
					type: "SEQ",
					members: [Part, { type: "CHOICE", members: [{ type: "SYMBOL", name: "_declaration_word_end" }, { type: "BLANK" }] }]
				};
				++Count;
			} else Count += Mark(Part);
		}
		// トークンを置いた数の返戻
		return Count;
	};
	for(const Name of Names) if(!Mark(Grammar.rules[Name])) {
		throw new Error("Grammar shape mismatch at declaration word of " + Name);
	}
	Grammar.externals.push({ type: "SYMBOL", name: "_declaration_word_end" }, { type: "STRING", value: "in" });
	// 終了
	return;
}

// 行頭の演算子 `in`，`instanceof` と，其れで始まる名前を読み分ける外部スキャナーの関数
const IdentifierPart = `/**
 * 識別子の２字目以降に使える文字の判定
 * O(1)
 * @param Char 判定する文字
 * @return 英数字・\`_\`・\`$\`・エスケープの開始又は文法が識別子から除く空白・行の終わり以外の ASCII の範囲外の文字なら true
 */
static inline bool IsIdentifierPart(const int32_t Char) {
	// ASCII の文字の返戻
	if(Char < 0X80) return iswalnum(Char) || Char == '_' || Char == '$' || Char == '\\\\';
	// 空白・行の終わり以外の文字かの返戻
	return Char != 0X85 && Char != 0XA0 && Char != 0X1680 && (Char < 0X2000 || Char > 0X200B) && Char != 0X2028 && Char != 0X2029 &&
	Char != 0X202F && Char != 0X205F && Char != 0X2060 && Char != 0X3000 && Char != 0XFEFF;
}

`;

/**
 * 外部スキャナーの，行頭の `in`，`instanceof` の演算子の判定と，HTML 風コメントを読まない位置の編集の組を返す
 * O(1)
 * @param {string} LastToken 外部トークンの列挙の上流の末尾の名前
 * @param {string} Semicolon 自動の文の区切を読む関数の上流の宣言
 * @return {Array<[string, string]>} 上流のスキャナーへ適用する置換前と置換後の組の並び
 */
export function GetScannerEdits(LastToken, Semicolon) {
	// 上流の関数の中へ差し込む断片は，置換前の原文との照合を保ち上流の関数の中で書方が混ざらない様に，上流のインデント・空白の書方に合わせる
	const Operator = "            if (!iswalpha(lexer->lookahead)) {\n                return false;\n            }\n";
	// 宣言の語の後は，改行で文・メンバーを終えない為，上流の判定の儘とする
	// 演算子 `in` を読める位置（式の後と `for` の見出の宣言の後）では，文・メンバーを終えない
	const Name =
	"            if (valid_symbols[DECLARATION_WORD_END] ? !iswalpha(lexer->lookahead) : !IsIdentifierPart(lexer->lookahead)) {\n" +
	"                return !valid_symbols[DECLARATION_WORD_END] && !valid_symbols[IN_OPERATOR];\n            }\n";
	// 編集の組の返戻
	return [
		[`    ${LastToken},`, `    ${LastToken},\n    HTML_CHARACTER_REFERENCE,\n    DECLARATION_WORD_END,\n    IN_OPERATOR,`],
		[Semicolon, IdentifierPart + Semicolon],
		[Operator + "\n            for (unsigned i = 0; i < 8; i++) {", Name + "\n            for (unsigned i = 0; i < 8; i++) {"],
		[Operator + "            break;", Name + "            break;"],
		[
			"        !valid_symbols[REGEX_PATTERN]) {",
			"        !valid_symbols[REGEX_PATTERN] && !valid_symbols[HTML_CHARACTER_REFERENCE]) {"
		]
	];
}
