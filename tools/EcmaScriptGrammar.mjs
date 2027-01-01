import {AssertGrammarShape} from "./GrammarShape.mjs";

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
				{type: "SYMBOL", name: "jsx_text"},
				{type: "SYMBOL", name: "html_character_reference"},
				{type: "SYMBOL", name: "_jsx_element"},
				{type: "SYMBOL", name: "jsx_expression"}
			]
		},
		"JSX children"
	);
	Grammar.rules._jsx_child.members.push({type: "ALIAS", named: true, value: "jsx_text", content: {type: "STRING", value: "&"}});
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
					{type: "ALIAS", content: {type: "SYMBOL", name: Name}, named: true, value: "string_fragment"},
					{type: "SYMBOL", name: "html_character_reference"}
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
					members: [{type: "STRING", value: "\""}, Body("unescaped_double_jsx_string_fragment"), {type: "STRING", value: "\""}]
				},
				{
					type: "SEQ",
					members: [{type: "STRING", value: "'"}, Body("unescaped_single_jsx_string_fragment"), {type: "STRING", value: "'"}]
				}
			]
		},
		"JSX string"
	);
	// 本文の断片が，値を閉じる引用符をアンパサンドの後の字として読まない様にする
	for(const [Name, Quote] of [["unescaped_double_jsx_string_fragment", "\""], ["unescaped_single_jsx_string_fragment", "'"]]) {
		AssertGrammarShape(
			Grammar.rules[Name],
			{type: "IMMEDIATE_TOKEN", content: {type: "PREC", value: 1, content: {type: "PATTERN", value: `([^${Quote}&]|&[^#A-Za-z])+`}}},
			"grammar.rules." + Name
		);
		Grammar.rules[Name].content.content.value = `([^${Quote}&]|&[^#A-Za-z${Quote}])+`;
	}
	for(const Quoted of Grammar.rules._jsx_string.members) {
		Quoted.members[1].content.members.push(
			{
				type: "ALIAS",
				named: true,
				value: "string_fragment",
				content: {type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "&"}}
			}
		);
	}
	// HTML 風コメントの開始 `<!--` を文字列の中で読ませない為に，外部スキャナーへ此の位置を伝える
	Grammar.externals.push({type: "SYMBOL", name: "html_character_reference"});
	// 終了
	return;
}

/**
 * JSX のタグの記号を成す２つの字 (`/>`, `</`) の間に，空白とコメントが在る形を読む
 * O(1)
 * @param {object} Grammar 編集する文法
 * @param {boolean} CanSplitOpener 終了タグの `<` と `/` も分けて書けるか
 * @throws {Error} タグの文法が想定した形と異なる場合
 */
export function ExtendJsxTagMarks(Grammar, CanSplitOpener) {
	const SelfClosing = (Grammar.rules.jsx_self_closing_element.content ?? Grammar.rules.jsx_self_closing_element).members;
	const Marks = [[SelfClosing, SelfClosing.length - 1, "/", ">"]];
	if(CanSplitOpener) Marks.push([Grammar.rules.jsx_closing_element.members, 0, "<", "/"]);
	for(const [Owner, Idx, ...Parts] of Marks) {
		const Mark = {type: "STRING", value: Parts.join("")};
		AssertGrammarShape(Owner[Idx], Mark, "JSX tag mark " + Mark.value);
		Owner[Idx] = {type: "CHOICE", members: [Mark, {type: "SEQ", members: Parts.map(Part => ({type: "STRING", value: Part}))}]};
	}
	// 終了
	return;
}

/**
 * 再エクスポートの取込元の後の属性 (`export { a } from "m" with { type: "json" };`) を，インポートと同じ子で読む
 * 規則のノード数 N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @param {boolean} CanContinueLine 改行を越えて属性を続けれるか
 * @throws {Error} エクスポートの文法が取込元を持たない場合
 */
export function ExtendExportAttributes(Grammar, CanContinueLine = true) {
	const Attributes = {type: "CHOICE", members: [{type: "SYMBOL", name: "import_attribute"}, {type: "BLANK"}]};
	AssertGrammarShape(Grammar.rules.import_statement.members.at(-2), Attributes, "grammar.rules.import_statement.attributes");
	// 改行で終わる取込元への，続きを取れない式と同じマーカーの追加
	if(!CanContinueLine) Attributes.members.push({type: "SYMBOL", name: "_expression_end"});
	// `Node` の中の取込元の後へ属性を置き，置いた数を返す
	const Attach = Node => {
		let Count = 0;
		for(const [Key, Part] of Object.entries(Node)) {
			if(Part?.type === "SYMBOL" && Part.name === "_from_clause") {
				Node[Key] = {type: "SEQ", members: [Part, Attributes]};
				++Count;
			} else if(Part && typeof Part === "object") Count += Attach(Part);
		}
		// 属性を置いた数の返戻
		return Count;
	};
	if(!Attach(Grammar.rules.export_statement)) throw new Error("Grammar shape mismatch at export source");
	// 終了
	return;
}

/**
 * ラベル・仮引数・分解の束縛では値と同じ綴りも名前として読む
 * 左辺の選択肢の数 N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 名前の文法が想定した形と異なる場合
 */
export function ExtendBindingNames(Grammar) {
	const Rules = Grammar.rules, Identifier = {type: "SYMBOL", name: "_identifier"};
	const Name = {type: "ALIAS", content: Identifier, named: true, value: "identifier"};
	const Label = Rules.labeled_statement.content.members[0].content.content.members;
	const Parameter = Rules.arrow_function.members[1].members[0].content.members;
	AssertGrammarShape(Label[0], {name: "identifier"}, "labeled_statement.label");
	AssertGrammarShape(Parameter[1], {name: "identifier"}, "arrow_function.parameter");
	Label[0] = Identifier;
	Parameter[1] = Name;
	// 代入式の左辺の読みは保ち，パターンの左辺だけを変える
	const Left = structuredClone(Rules._lhs_expression), Choices = Left.members[0].members ?? Left.members;
	AssertGrammarShape(Choices[2], Identifier, "_lhs_expression.identifier");
	AssertGrammarShape(Rules.pattern.content.members[0], {name: "_lhs_expression"}, "pattern.left");
	AssertGrammarShape(Rules.rest_pattern.content.members[1], {name: "_lhs_expression"}, "rest_pattern.left");
	Choices[2] = Name;
	Rules.pattern.content.members[0] = Left;
	Rules.rest_pattern.content.members[1] = Left;
	// 終了
	return;
}

/**
 * デコレーターの参照の名前 (`@a.#b`, `@a.delete`) を，式の参照と同じ名前の規則で読む
 * 照合する参照の定義数 N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 式又はデコレーターの参照の文法が想定した形と異なる場合
 */
export function ExtendDecoratorNames(Grammar) {
	// 上流のデコレーターの参照は，私的な名前と，予約語の文脈を持つ文法での予約語の名前を読めない
	const Names = Grammar.rules.member_expression.content.members[2];
	AssertGrammarShape(
		Names,
		{
			type: "FIELD",
			name: "property",
			content: {type: "CHOICE", members: [{type: "SYMBOL", name: "private_property_identifier"}, {}]}
		},
		"grammar.rules.member_expression.property"
	);
	const Members = Grammar.rules.decorator_member_expression.content.members;
	AssertGrammarShape(
		Members[2],
		{
			type: "FIELD",
			name: "property",
			content: {type: "ALIAS", content: {type: "SYMBOL", name: "identifier"}, named: true, value: "property_identifier"}
		},
		"grammar.rules.decorator_member_expression.property"
	);
	Members[2] = Names;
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
				{type: "STRING", value: "`"},
				{
					type: "REPEAT",
					content: {
						type: "CHOICE",
						members: [
							{type: "ALIAS", content: {type: "SYMBOL", name: "_template_chars"}, named: true, value: "string_fragment"},
							{type: "SYMBOL", name: "escape_sequence"},
							{type: "SYMBOL", name: "template_substitution"}
						]
					}
				},
				{type: "STRING", value: "`"}
			]
		},
		"template string"
	);
	const Argument = Grammar.rules.call_expression.members[1].content.members[1];
	AssertGrammarShape(
		Argument,
		{type: "FIELD", name: "arguments", content: {type: "SYMBOL", name: "template_string"}},
		"tagged template"
	);
	const Tagged = structuredClone(Grammar.rules.template_string);
	// 長く一致する正当なエスケープを優先する
	Tagged.members[1].content.members.push(
		{
			type: "ALIAS",
			named: true,
			value: "escape_sequence",
			content: {type: "IMMEDIATE_TOKEN", content: {type: "PATTERN", value: "\\\\[xu0-7]"}}
		}
	);
	Grammar.rules._tagged_template_string = Tagged;
	Argument.content =
	{type: "ALIAS", content: {type: "SYMBOL", name: "_tagged_template_string"}, named: true, value: "template_string"};
	// 終了
	return;
}

/**
 * 実引数・オブジェクト・オブジェクトの分割代入の並びの空の要素 (`f(1,,)`, `{ a,, b }`) を，入力のエラーとする
 * 空の要素を持てる並びは，配列リテラルと配列の分割代入だけである（ECMA-262 13.2.4, 13.2.5, 13.3, 14.3.3）
 * 照合する子の定義数 N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 並びの文法が想定した形と異なる場合
 */
export function RequireListElements(Grammar) {
	// 要素を必須とし，並びの末尾の区切だけを省ける物とする
	const Blank = {type: "BLANK"}, Comma = {type: "STRING", value: ","};
	for(const Name of ["arguments", "object", "object_pattern"]) {
		const Rule = Grammar.rules[Name].content ?? Grammar.rules[Name], Element = Rule.members[1].members[0].members[0];
		AssertGrammarShape(Element, {type: "CHOICE", members: [{type: "CHOICE"}, Blank]}, "grammar.rules." + Name + ".element");
		AssertGrammarShape(
			Rule.members[1],
			{
				type: "CHOICE",
				members: [{type: "SEQ", members: [Element, {type: "REPEAT", content: {type: "SEQ", members: [Comma, Element]}}]}, Blank]
			},
			"grammar.rules." + Name + ".list"
		);
		const Item = Element.members[0];
		Rule.members[1].members[0].members =
		[Item, {type: "REPEAT", content: {type: "SEQ", members: [Comma, Item]}}, {type: "CHOICE", members: [Comma, Blank]}];
	}
	// 終了
	return;
}

/**
 * 識別子としても読める語の内，後の改行で文・メンバーを終えない語の位置を，外部スキャナーへ伝える
 * 対象の規則のノード数 N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @param {Array<string>} Names 語を持つ規則の名前
 * @param {Array<string>} Words 語の綴り
 * @throws {Error} 規則が語を持たない場合
 */
export function MarkLeadingWords(Grammar, Names, Words) {
	// `Node` の中の語の後へ，スキャナーが作らない外部トークンを置き，置いた数を返す
	const Mark = Node => {
		// 語の綴りを持たないノードの返戻
		if(!Node || typeof Node !== "object" || Node.type === "TOKEN") return 0;
		let Count = 0;
		for(const [Key, Part] of Object.entries(Node)) {
			if(Part?.type === "STRING" && Words.includes(Part.value)) {
				Node[Key] =
				{type: "SEQ", members: [Part, {type: "CHOICE", members: [{type: "SYMBOL", name: "_declaration_word_end"}, {type: "BLANK"}]}]};
				++Count;
			} else Count += Mark(Part);
		}
		// トークンを置いた数の返戻
		return Count;
	};
	for(const Name of Names) if(!Mark(Grammar.rules[Name])) throw new Error("Grammar shape mismatch at leading word of " + Name);
	// 終了
	return;
}

/**
 * 宣言の語 (`let`, `static`, `get`, `set`) の位置と，演算子 `in`，記号 `*` を読める位置を，外部スキャナーへ伝える
 * 対象の規則のノード数 N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @param {Array<string>} Names 宣言の語を持つ規則の名前
 * @throws {Error} 規則が宣言の語を持たない場合
 */
export function MarkDeclarationWords(Grammar, Names) {
	MarkLeadingWords(Grammar, Names, ["let", "static", "get", "set"]);
	Grammar.externals.push(
		{type: "SYMBOL", name: "_declaration_word_end"},
		{type: "STRING", value: "in"},
		{type: "STRING", value: "*"}
	);
	// 終了
	return;
}

/**
 * 改行の後の字を続きとして取れない式の終わりと，メンバーの名前の後の位置を，外部スキャナーへ伝える
 * 後置の増減の式は呼出・添字・テンプレートの対象に，ブロックを本体とするアロー関数と，既定の値として公開する名前の無い関数・クラスは，如何なる演算の対象にも為れない (ECMA-262 13.3, 13.4, 15.3, 16.2.3)
 * O(1)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 増減の式・アロー関数・既定の公開又は名前を省ける関数・クラスの文法が想定した形と異なる場合
 */
export function MarkExpressionEnds(Grammar) {
	// 続く区切を読む迄位置を木に残す為に，幅の無い外部トークンを置く（位置を木に残さなければ，編集後の解析で式を再利用した時に式の終わりと分からない）
	const End = Name => ({type: "CHOICE", members: [{type: "SYMBOL", name: Name}, {type: "BLANK"}]});
	AssertGrammarShape(
		Grammar.rules.update_expression,
		{
			type: "PREC_LEFT",
			content: {
				type: "CHOICE",
				members: [
					{type: "SEQ", members: [{type: "FIELD", name: "argument"}, {type: "FIELD", name: "operator"}]},
					{type: "SEQ", members: [{type: "FIELD", name: "operator"}, {type: "FIELD", name: "argument"}]}
				]
			}
		},
		"grammar.rules.update_expression"
	);
	Grammar.rules.update_expression.content.members[0].members.push(End("_operand_end"));
	const Arrow = Grammar.rules.arrow_function.members, Body = Arrow.at(-1);
	AssertGrammarShape(
		Body,
		{
			type: "FIELD",
			name: "body",
			content: {type: "CHOICE", members: [{type: "SYMBOL", name: "expression"}, {type: "SYMBOL", name: "statement_block"}]}
		},
		"grammar.rules.arrow_function.body"
	);
	const [Value, Block] = Body.content.members.map(Content => ({...Body, content: Content}));
	Arrow[Arrow.length - 1] = {type: "CHOICE", members: [Value, {type: "SEQ", members: [Block, End("_expression_end")]}]};
	// 名前の無い関数・クラスは，式でなく宣言として公開される
	const Exports = Grammar.rules.export_statement.members, Runtime = Exports[0].type === "CHOICE" ? Exports[0].members : Exports;
	const Default = Runtime[1].members.at(-1).members[1], Separator = {type: "SYMBOL", name: "_semicolon"};
	const Exported = Content => ({type: "FIELD", name: "value", content: Content});
	AssertGrammarShape(
		Default,
		{
			type: "SEQ",
			members: [
				{type: "STRING", value: "default"},
				{
					type: "CHOICE",
					members: [
						{type: "FIELD", name: "declaration", content: {type: "SYMBOL", name: "declaration"}},
						{type: "SEQ", members: [Exported({type: "SYMBOL", name: "expression"}), Separator]}
					]
				}
			]
		},
		"grammar.rules.export_statement.default"
	);
	// 名前の在る物は，元の宣言の規則だけで読む
	const Nameless =
	["function_expression", "generator_function", "class", "abstract_class_declaration"].filter(Name => Grammar.rules[Name]).map(
		Name => {
			const Rule = structuredClone(Grammar.rules[Name]), Members = Rule.content.members;
			const Idx = Members.findIndex(Member => Member.name === "name");
			AssertGrammarShape(Members[Idx], {type: "FIELD"}, "grammar.rules." + Name + ".name");
			Members.splice(Idx, 1);
			// 本体を開く前に宣言の見出を確定し，閉じた後は式の続きを取らない
			const Head = "_nameless_" + Name + "_head", Body = Members.pop();
			Grammar.rules[Head] = {...Rule, value: "declaration"};
			Grammar.rules["_nameless_" + Name] = {type: "SEQ", members: [{type: "SYMBOL", name: Head}, Body]};
			// 元の規則の種別に見せる規則の返戻
			return {type: "ALIAS", named: true, value: Name, content: {type: "SYMBOL", name: "_nameless_" + Name}};
		}
	);
	Default.members[1].members.push(Exported({type: "CHOICE", members: Nameless}));
	Grammar.externals.push(...["_member_name_end", "_operand_end", "_expression_end"].map(Name => ({type: "SYMBOL", name: Name})));
	// 終了
	return;
}

/**
 * 同じ行に並ぶコメントを走査した結果を残す為に，列の始まりと終わりへ置く，幅の無い外部トークンを加える
 * O(1)
 * @param {object} Grammar 編集する文法
 */
export function MarkSettledComments(Grammar) {
	const SettledComments = {type: "SYMBOL", name: "_settled_comments"};
	Grammar.externals.push(SettledComments);
	Grammar.extras.push(SettledComments);
	// 終了
	return;
}

/**
 * ブロックを置ける位置の `{` を常にブロックの開きとして読む
 * 式の文と，アロー関数の式の本体は `{` で始まらない (ECMA-262 14.5, 15.3)
 * 競合の宣言の総長 C に対して O(C)
 * @param {object} Grammar 編集する文法
 * @param {Array<Array<string>>} Resolved 文法に固有の，ブロックとオブジェクトの読分の為だけに在る競合の宣言
 * @throws {Error} オブジェクトの文法又は競合の宣言が想定した形と異なる場合
 */
export function PreferBlockBrace(Grammar, Resolved = []) {
	// オブジェクト・分割代入・オブジェクトの型は互いに同じ位置に置ける為，其の開きを，ブロックの開きよりトークンの優先順位の低い１つのトークンに揃える
	// エラー回復では優先順位の高い方のトークンを読む為，取込の名前・クラスの本体等と共有する元の `{` を其れに残す
	for(const Name of ["object", "object_pattern", "object_type"]) if(Grammar.rules[Name]) {
		const Rule = Grammar.rules[Name].content ?? Grammar.rules[Name];
		const Opener = Rule.members[0].type === "CHOICE" ? Rule.members[0].members : Rule.members;
		AssertGrammarShape(Opener[0], {type: "STRING", value: "{"}, "grammar.rules." + Name + ".opener");
		Opener[0] = {
			type: "ALIAS",
			named: false,
			value: "{",
			content: {type: "TOKEN", content: {type: "PREC", value: -1, content: {type: "STRING", value: "{"}}}
		};
	}
	// ブロックの中身とオブジェクトの中身を後続の区切迄共に残す競合の宣言の除去
	const Conflicts = [
		["_property_name", "arrow_function", "primary_expression"],
		["_property_name", "labeled_statement"],
		["_property_name", "primary_expression"],
		["array", "computed_property_name"],
		["assignment_expression", "object_assignment_pattern"],
		["method_definition", "primary_expression"],
		...Resolved
	];
	for(const Names of Conflicts) {
		const Idx = Grammar.conflicts.findIndex(Conflict => [...Conflict].sort().join() === [...Names].sort().join());
		if(Idx < 0) throw new Error("Grammar shape mismatch at conflict " + Names.join(", "));
		Grammar.conflicts.splice(Idx, 1);
	}
	// 終了
	return;
}

// 行頭の演算子 `in`，`instanceof` と其れで始まる名前，前の式を続ける字と次の文を始める字を読み分ける外部スキャナーの関数
const LineStart = `/**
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

/**
 * 式を続ける字の内，文・メンバーも始めれる字の判定
 * O(1)
 * @param Char 判定する文字
 * @return 呼出・添字・テンプレート・型引数の開始又は単項演算子・正規表現・ジェネレーターの記号と同じ字なら true
 */
static inline bool IsAmbiguousStart(const int32_t Char) {
	// 両方に使う字かの返戻
	return Char == '(' || Char == '[' || Char == '\`' || Char == '<' || Char == '+' || Char == '-' || Char == '*' || Char == '/';
}

/**
 * 改行の後の字が，前の文・メンバーの続きと読めるかの判定
 * O(1)
 * @param Lexer 次の字を持つ字句解析器
 * @param Char 文・メンバーも始めれる字
 * @param ValidSymbols 此の位置で受理出来る外部トークン
 * @param IsAfterEnd 直前の外部トークンが，続きを取れない式の終わりか
 * @return 続きと読めるなら true
 */
static inline bool CanContinue(const TSLexer *const Lexer, const int32_t Char, const bool *const ValidSymbols, const bool IsAfterEnd) {
	// 宣言の語の後の名前・読めるジェネレーターの記号と，メンバーの名前の後の仮引数・型引数の返戻
	if(ValidSymbols[DECLARATION_WORD_END] && (Char != '*' || ValidSymbols[ASTERISK])) return true;
	if(ValidSymbols[MEMBER_NAME_END] && (Char == '(' || Char == '<')) return true;
	// 二項演算子を読めない位置（式の終わりでない位置）と，如何なる続きも取れない式の後の返戻
	if(!ValidSymbols[LOGICAL_OR] || ValidSymbols[EXPRESSION_END] || IsAfterEnd) return false;
	// 呼出・添字・代入の対象に為れない式の後では，除算と除算代入を区別する
	return !ValidSymbols[OPERAND_END] || (Char != '/' || Lexer->lookahead != '=') && Char != '(' && Char != '[' && Char != '\`';
}

/**
 * 続きを取れない式の終わりの印の選択
 * 印の後の走査で，文・メンバーの区切を読む
 * O(1)
 * @param Lexer 文・メンバーの区切を読める字句解析器
 * @param ValidSymbols 此の位置で受理出来る外部トークン
 * @return 常に true
 */
static inline bool EndExpression(TSLexer *const Lexer, const bool *const ValidSymbols) {
	// 式の種類に応じた印の選択
	if(ValidSymbols[EXPRESSION_END]) Lexer->result_symbol = EXPRESSION_END;
	else if(ValidSymbols[OPERAND_END]) Lexer->result_symbol = OPERAND_END;
	// 区切又は印の成立の返戻
	return true;
}

`;

// 同じ行に並ぶコメントの列の中の位置を，外部スキャナーの状態に残す関数
const CommentRun = `// 外部スキャナーの状態のビット
enum ScannerState {
	AFTER_END = 1, // 直前の外部トークンが，続きを取れない式の終わり
	IN_COMMENTS = 2 // 文・メンバーを終えないと判定済の，同じ行に並ぶコメントの中
};

/**
 * 行の終わりの字かの判定
 * @param Char 判定する字
 * @return 改行・復帰・行区切・段落区切なら true
 */
static bool IsLineEnd(const int32_t Char) {
	// 行の終わりの字かの返戻
	return Char == '\\n' || Char == '\\r' || Char == 0X2028 || Char == 0X2029;
}

/**
 * 判定済のコメントの列の続きの走査
 * 空白の長さ N に対して O(N)
 * @param Lexer 字句解析器
 * @param State 外部スキャナーの状態
 * @return 列が終わるなら true
 */
static bool ScanSettledComments(TSLexer *Lexer, char *State) {
	// 同じ行に続くコメントの開始の走査
	Lexer->mark_end(Lexer);
	while(!IsLineEnd(Lexer->lookahead) && iswspace(Lexer->lookahead)) skip(Lexer);
	if(Lexer->lookahead == '/') {
		skip(Lexer);
		if(Lexer->lookahead == '/' || Lexer->lookahead == '*') return false;
	}
	*State &= ~IN_COMMENTS;
	Lexer->result_symbol = SETTLED_COMMENTS;
	// 列の終わりの返戻
	return true;
}

`;

/**
 * 外部スキャナーの，行頭の `in`，`instanceof` の演算子と取込元の属性の判定と，HTML 風コメントを読まない位置の編集の組を返す
 * O(1)
 * @param {string} LastToken 外部トークンの列挙の上流の末尾の名前
 * @param {string} Semicolon 自動の文の区切を読む関数の上流の宣言
 * @param {string} Rejection 空白とコメントを読み飛ばし，後にトークンが続かないかを返す上流の式
 * @return {Array<[string, string]>} 上流のスキャナーへ適用する置換前と置換後の組の並び
 */
export function GetScannerEdits(LastToken, Semicolon, Rejection) {
	// 上流の関数の中へ差し込む断片は，置換前の原文との照合を保ち上流の関数の中で書方が混ざらない様に，上流のインデント・空白の書方に合わせる
	const Operator = "            if (!iswalpha(lexer->lookahead)) {\n                return false;\n            }\n";
	// 宣言の語の後は，改行で文・メンバーを終えない為，上流の判定の儘とする
	// 演算子 `in` を読める位置（式の後と `for` の見出の宣言の後）では，続きを取れない式の後を除き，文・メンバーを終えない
	const Name =
	"            if (valid_symbols[DECLARATION_WORD_END] ? !iswalpha(lexer->lookahead) : !IsIdentifierPart(lexer->lookahead)) {\n" +
	"                return !valid_symbols[DECLARATION_WORD_END] &&\n" +
	"                       (!valid_symbols[IN_OPERATOR] || is_after_end || valid_symbols[EXPRESSION_END]) &&\n" +
	"                       EndExpression(lexer, valid_symbols);\n            }\n";
	// 編集の組の返戻
	return [
		[
			`    ${LastToken},`,
			`    ${LastToken},\n    HTML_CHARACTER_REFERENCE,\n    DECLARATION_WORD_END,\n    IN_OPERATOR,\n    ASTERISK,`
		],
		[Semicolon, LineStart + CommentRun + Semicolon],
		[Operator + "\n            for (unsigned i = 0; i < 8; i++) {", Name + "\n            for (unsigned i = 0; i < 8; i++) {"],
		[Operator + "            break;", Name + "            break;"],
		// 行頭の `with` の後が `{` なら，取込元の属性が続く為，文を終えない（`with` の文は `(` が続く）
		[
			"    switch (lexer->lookahead) {\n        case '`':\n",
			"    if (!valid_symbols[EXPRESSION_END] && lexer->lookahead == 'w') {\n        for (unsigned i = 0; i < 4; i++) {\n            if (lexer->lookahead != \"with\"[i]) {\n" +
			"                return true;\n            }\n            skip(lexer);\n        }\n" +
			`        return ${Rejection} || lexer->lookahead != '{';\n    }\n\n` + "    switch (lexer->lookahead) {\n        case '`':\n"
		],
		[
			"        !valid_symbols[REGEX_PATTERN]) {",
			"        !valid_symbols[REGEX_PATTERN] && !valid_symbols[HTML_CHARACTER_REFERENCE]) {"
		]
	];
}

/**
 * 直前の外部トークンの後の状態を，外部スキャナーの状態として木に残す編集の組を返す
 * O(1)
 * @param {string} Payload 上流の関数の状態の仮引数の名前
 * @param {string} Buffer 上流の復元の関数の，保存した状態の仮引数の名前
 * @param {string} Length 上流の復元の関数の，保存した長さの仮引数の名前
 * @return {Array<[string, string]>} 上流のスキャナーへ適用する置換前と置換後の組の並び
 */
export function GetScannerStateEdits(Payload, Buffer, Length) {
	// 編集の組の返戻
	return [
		["_create() { return NULL; }", "_create() { return ts_calloc(1, sizeof(char)); }"],
		[`_destroy(void *${Payload}) {}`, `_destroy(void *${Payload}) { ts_free(${Payload}); }`],
		[
			"_serialize(void *payload, char *buffer) { return 0; }",
			"_serialize(void *payload, char *buffer) {\n    buffer[0] = *(const char *)payload;\n    return buffer[0] != 0;\n}"
		],
		[
			`_deserialize(void *${Payload}, const char *${Buffer}, unsigned ${Length}) {}`,
			`_deserialize(void *${Payload}, const char *${Buffer}, unsigned ${Length}) {\n` +
			`    *(char *)${Payload} = ${Length} > 0 ? ${Buffer}[0] : 0;\n}`
		]
	];
}

// 外部トークンを走査し，直前の外部トークンが続きを取れない式の終わりかを状態へ残す断片
// 判定済のコメントの列の中では，列の終わりだけを走査する
export const RunScanner =
"    char *const state = payload;\n    if (*state & IN_COMMENTS) {\n        return ScanSettledComments(lexer, state);\n    }\n\n" +
"    const bool found = external_scanner_scan(payload, lexer, valid_symbols);\n" +
"    if (!found && *state & IN_COMMENTS) {\n        lexer->result_symbol = SETTLED_COMMENTS;\n        return true;\n    }\n\n" +
"    *state = found && (lexer->result_symbol == OPERAND_END || lexer->result_symbol == EXPRESSION_END);\n    return found;";
