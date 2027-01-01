import {AssertGrammarShape} from "./GrammarShape.mjs";

/**
 * 属性・演算子名の括弧を各記号に分けて読む
 * 規則の部品の数 N に対し O(N)
 * @param {object} Grammar 編集する文法
 * @param {string[]} Rules 対象の規則
 * @throws {Error} 宣言指定子又は宣言子の結合が想定と異なる場合
 */
export function ExtendBracketPairs(Grammar, Rules) {
	// 型・属性の後の角括弧を次の属性へ吸収する右結合を外し，配列宣言子・構造化束縛の読みも残す
	for(
		const Name of ["_declaration_specifiers", "attributed_declarator", "attributed_field_declarator", "attributed_type_declarator"]
	) {
		AssertGrammarShape(Grammar.rules[Name], {type: "PREC_RIGHT", value: 0}, Name);
		Grammar.rules[Name] = Grammar.rules[Name].content;
		if(Name == "_declaration_specifiers") Grammar.conflicts.push([Name]);
		else {
			// 宣言子の再帰で属性を１個ずつ読み，連続する属性の分割候補を作らない
			const Parts = Grammar.rules[Name].members;
			AssertGrammarShape(Parts[1], {type: "REPEAT1", content: {type: "SYMBOL", name: "attribute_declaration"}}, Name);
			Parts[1] = Parts[1].content;
		}
	}
	// 密着した時の構文木を保ち，離れた２記号は１組の儘配置する
	for(const [Name, Mark] of [["_attribute_begin", "["], ["_attribute_end", "]"]]) {
		const Bracket = {type: "STRING", value: Mark};
		Grammar.rules[Name] = {type: "SEQ", members: [Bracket, Bracket]};
	}
	const Pending = Rules.map(Name => Grammar.rules[Name]);
	while(Pending.length) {
		const Part = Pending.pop();
		if(Part.type == "STRING" && /^[()[\]]{2}$/.test(Part.value)) {
			const [First, Last] = Part.value;
			const Pair = First == Last ?
			{
				type: "ALIAS",
				named: true,
				value: Part.value,
				content: {type: "SYMBOL", name: First == "[" ? "_attribute_begin" : "_attribute_end"}
			} :
			{type: "SEQ", members: [...Part.value].map(Value => ({type: "STRING", value: Value}))};
			Part.members = [{...Part}, Pair];
			Part.type = "CHOICE";
			delete Part.value;
		} else if(Part.content) Pending.push(Part.content);
		else if(Part.members) Pending.push(...Part.members);
	}
	// 終了
	return;
}

/**
 * 指定した規則内の参照に選択肢を加える
 * 規則の部品の数 N に対し O(N)
 * @param {object} Grammar 編集する文法
 * @param {string[]} Rules 対象の規則
 * @param {string} Name 参照先
 * @param {object} Alternative 追加する選択肢
 * @throws {Error} 対象の規則に参照が無い場合
 */
export function ExtendReferences(Grammar, Rules, Name, Alternative) {
	// 他の規則と共有する部品を分離してから参照を置換
	for(const Rule of Rules) {
		const Root = structuredClone(Grammar.rules[Rule]), Pending = [Root], Seen = new Set;
		let Found = false;
		while(Pending.length) {
			const Part = Pending.pop();
			if(Seen.has(Part)) continue;
			Seen.add(Part);
			if(Part.type === "SYMBOL" && Part.name === Name) {
				Object.assign(Part, {type: "CHOICE", members: [{...Part}, Alternative]});
				delete Part.name;
				Found = true;
			} else if(Part.content) Pending.push(Part.content);
			else if(Part.members) Pending.push(...Part.members);
		}
		if(!Found) throw new Error(`Grammar shape mismatch at ${Rule}: no ${Name}`);
		Grammar.rules[Rule] = Root;
	}
	// 終了
	return;
}

/**
 * ポインター・参照の内側と型の別名で，宣言子の前の呼出規約を読む
 * 対象の規則の数 N に対し O(N)
 * @param {object} Grammar 編集する文法
 * @param {object[]} Parts 宣言子を末尾に持つ規則
 * @throws {Error} 宣言子の文法が想定した形と異なる場合
 */
export function ExtendCallingConventions(Grammar, Parts) {
	// 通常の宣言子と同じ呼出規約の挿入
	const Modifier = Grammar.rules.parenthesized_declarator.content.members[1];
	AssertGrammarShape(
		Modifier,
		{type: "CHOICE", members: [{type: "SYMBOL", name: "ms_call_modifier"}, {type: "BLANK"}]},
		"ms_call_modifier"
	);
	for(
		const Rule of [
			Grammar.rules.abstract_pointer_declarator.content.content,
			Grammar.rules.pointer_declarator.content.content,
			Grammar.rules.pointer_field_declarator.content.content,
			Grammar.rules.pointer_type_declarator.content.content,
			...Parts
		]
	) {
		AssertGrammarShape(Rule, {type: "SEQ"}, "declarator");
		Rule.members.splice(-1, 0, Modifier);
	}
	// 終了
	return;
}

/**
 * C11 のメモリーの指定 `_Thread_local` を読む（C11 6.7.1）
 * 照合する規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} メモリーの指定の文法が想定した形と異なる場合
 */
export function ExtendThreadLocalSpecifier(Grammar) {
	// 元のメモリーの指定の照合
	AssertGrammarShape(Grammar.rules.storage_class_specifier, {type: "CHOICE"}, "storage_class_specifier");
	Grammar.rules.storage_class_specifier.members.push({type: "STRING", value: "_Thread_local"});
	// 終了
	return;
}

/**
 * 括弧が直後に続く `_Atomic` を，型を括弧で受け取る型指定と同じ構造の型指定子として読む (C11 6.7.2.4)
 * 照合する規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 型修飾子・型指定子の文法が想定した形と異なる場合
 */
export function ExtendAtomicTypeSpecifier(Grammar) {
	// 元の型修飾子・型指定子の照合
	AssertGrammarShape(Grammar.rules.type_specifier, {type: "CHOICE"}, "type_specifier");
	AssertGrammarShape(
		Grammar.rules.macro_type_specifier,
		{
			type: "PREC_DYNAMIC",
			content: {
				type: "SEQ",
				members: [
					{type: "FIELD", name: "name", content: {type: "SYMBOL", name: "identifier"}},
					{type: "STRING", value: "("},
					{type: "FIELD", name: "type", content: {type: "SYMBOL", name: "type_descriptor"}},
					{type: "STRING", value: ")"}
				]
			}
		},
		"macro_type_specifier"
	);
	if(!JSON.stringify(Grammar.rules.type_qualifier).includes(JSON.stringify({type: "STRING", value: "_Atomic"}))) {
		throw new Error("Grammar shape mismatch at type_qualifier: no _Atomic");
	}
	// 型修飾子の `_Atomic` の還元より括弧の読進めを優先し，括弧の無い `_Atomic` の型修飾子の読みは変えない
	const [Name, Opening, Type, Closing] = Grammar.rules.macro_type_specifier.content.members;
	Grammar.rules._atomic_type_specifier = {
		type: "PREC",
		value: 1,
		content: {
			type: "SEQ",
			members: [
				{...Name, content: {type: "ALIAS", named: true, value: "identifier", content: {type: "STRING", value: "_Atomic"}}},
				Opening,
				Type,
				Closing
			]
		}
	};
	Grammar.rules.type_specifier.members.push(
		{type: "ALIAS", named: true, value: "macro_type_specifier", content: {type: "SYMBOL", name: "_atomic_type_specifier"}}
	);
	// 終了
	return;
}

/**
 * フィールドの並びへ，宣言子を省いた幅指定の枝と，区切に続く GNU の属性を加える
 * 照合する規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @param {object} List カンマで区切るフィールドの並び
 * @param {boolean} HasAttributes 無名フィールドの前の属性列を許すか
 * @throws {Error} 元のフィールド又は幅指定の文法が想定した形と異なる場合
 */
export function ExtendUnnamedBitfields(Grammar, List, HasAttributes) {
	// 元の名前付フィールドと，幅指定の構造の照合
	AssertGrammarShape(
		Grammar.rules.bitfield_clause,
		{type: "SEQ", members: [{type: "STRING", value: ":"}, {type: "SYMBOL", name: "expression"}]},
		"grammar.rules.bitfield_clause"
	);
	AssertGrammarShape(List, {type: "SEQ", members: [{type: "SEQ"}, {type: "REPEAT"}]}, "field list");
	const Item = List.members[0];
	AssertGrammarShape(
		Item,
		{
			type: "SEQ",
			members: [
				{type: "FIELD", name: "declarator", content: {type: "SYMBOL", name: "_field_declarator"}},
				{type: "CHOICE", members: [{}, {type: "BLANK"}]}
			]
		},
		"field item"
	);
	AssertGrammarShape(
		List.members[1],
		{type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, Item]}},
		"field continuation"
	);
	// 元の名前付の読みを優先し，無名の枝には必ず幅指定を要求する
	const Unnamed = {type: "FIELD", name: "declarator", content: {type: "SYMBOL", name: "bitfield_clause"}};
	const Alternatives = [Item, {type: "PREC_DYNAMIC", value: -1, content: Unnamed}];
	if(HasAttributes) {
		// 属性を宣言子の内側へ収め，分離しても共有指定へ移さない
		Grammar.rules._unnamed_bitfield_declarator =
		{type: "SEQ", members: [{type: "REPEAT1", content: {type: "SYMBOL", name: "attribute_declaration"}}, Unnamed]};
		Alternatives.push(
			{
				type: "FIELD",
				name: "declarator",
				content:
				{type: "ALIAS", content: {type: "SYMBOL", name: "_unnamed_bitfield_declarator"}, named: true, value: "attributed_declarator"}
			}
		);
	}
	const Extended = {type: "CHOICE", members: Alternatives};
	List.members[0] = Extended;
	List.members[1].content.members.splice(
		1,
		1,
		{type: "REPEAT", content: {type: "SYMBOL", name: "attribute_specifier"}},
		Extended
	);
	// 終了
	return;
}

// 条件コンパイルの指示の行の残りの規則の名前
const LineRestName = "_directive_line_rest";

/**
 * 引用符で囲むヘッダー名を読み，条件コンパイルの指示の行の余分なトークンを，後続のコードとして読まずに指示の行へ留める
 * 本体を持つ指示（`#else` と，名前を取る `#ifdef`・`#ifndef`・`#elifdef`・`#elifndef`）は，`#define` の本体と同じ列と行末を，本体の前に読む
 * 本体の無い `#endif` は，同じ行のコメントの前迄の列を，指示のトークンに含めて読む
 * 文法の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 指示の綴り又は名前を取る指示の規則が１つも見付からない場合
 */
export function ExtendDirectiveTails(Grammar) {
	// 引用符で囲むヘッダー名のバックスラッシュは次の文字と共に名前に含め，文字列のエスケープの種類を要求しない
	const Paths = Grammar.rules.preproc_include.members[1].content.members;
	AssertGrammarShape(Paths[0], {type: "SYMBOL", name: "string_literal"}, "preproc_include.path");
	const Quote = {type: "STRING", value: "\""};
	Grammar.rules._quoted_header = {
		type: "SEQ",
		members: [
			Quote,
			{
				type: "ALIAS",
				named: true,
				value: "string_content",
				content: {type: "IMMEDIATE_TOKEN", content: {type: "PATTERN", value: "([^\"\\\\\\n]|\\\\[^\"\\n])+"}}
			},
			Quote
		]
	};
	Paths[0] = {type: "ALIAS", named: true, value: "string_literal", content: {type: "SYMBOL", name: "_quoted_header"}};
	// 指示の名前の綴りと，行の残り
	const Head = "[^ \t\r\n/0-9A-Za-z_]", Tail = "[^ \t\r\n/]|/[^/*\r\n]", Else = "#[ \t]*else", End = "#[ \t]*endif";
	const NamedDirectives = new Set(["#ifdef", "#ifndef", "#elifdef", "#elifndef"]);
	const HasDirective = Node => Node?.type === "CHOICE" ? Node.members.every(HasDirective) : NamedDirectives.has(Node?.value);
	const Name = {type: "FIELD", name: "name", content: {type: "SYMBOL", name: "identifier"}};
	const LineRest = {type: "SYMBOL", name: LineRestName};
	Grammar.rules[LineRestName] =
	{type: "SEQ", members: [{type: "REPEAT", content: {type: "SYMBOL", name: "preproc_arg"}}, {type: "STRING", value: "\n"}]};
	const Pending = [Grammar.rules];
	let EndCount = 0, ElseCount = 0, NameCount = 0;
	while(Pending.length) {
		const Node = Pending.pop();
		if(Node === null || typeof Node !== "object") continue;
		if(Node.type === "ALIAS" && Node.content?.type === "PATTERN" && Node.content.value === End) {
			// 名前に続けれない字から始まる列は，空白を挟まずに指示に続く (`#endif;`)
			Node.content.value += `((${Head}|/[^/*\r\n])(${Tail})*)?([ \t]+(${Tail})+)*`;
			++EndCount;
			continue;
		}
		if(Node.type === "SEQ" && HasDirective(Node.members[0])) {
			AssertGrammarShape(Node.members[1], Name, "directive name");
			Node.members.splice(2, 0, LineRest);
			++NameCount;
		}
		if(Node.type === "SEQ" && Node.members[0]?.content?.value === Else) {
			Node.members.splice(1, 0, LineRest);
			++ElseCount;
		}
		Pending.push(...Object.values(Node));
	}
	if(!EndCount || !ElseCount || !NameCount) {
		throw new Error("Grammar shape mismatch at directive tails: no #else, #endif or #ifdef pattern");
	}
	// 終了
	return;
}

/**
 * 列挙子の属性及びポインターの修飾子の並びへ GNU の属性を加える
 * 対象の規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 列挙子の名前又はポインターの修飾子が想定した形と異なる場合
 */
export function ExtendGnuAttributes(Grammar) {
	// 標準の属性と GNU の属性を混在させれる位置の拡張
	const Enumerator = Grammar.rules.enumerator.members;
	AssertGrammarShape(Enumerator[0], {type: "FIELD", name: "name"}, "enumerator.name");
	Enumerator.splice(1, 0, {type: "REPEAT", content: {type: "SYMBOL", name: "attribute_declaration"}});
	const Attribute = {type: "SYMBOL", name: "attribute_specifier"};
	ExtendReferences(Grammar, ["enumerator"], "attribute_declaration", Attribute);
	// ポインターの修飾子と属性は任意の順に並べれる
	ExtendReferences(
		Grammar,
		["abstract_pointer_declarator", "pointer_declarator", "pointer_field_declarator", "pointer_type_declarator"],
		"type_qualifier",
		Attribute
	);
	// 終了
	return;
}

/**
 * 宣言子の区切の後，型の別名の型の後，宣言子と其の `asm` の名前の後に GNU の属性の並びを許す（初期化子を伴う宣言子では初期化子の前に置く）
 * 宣言子の形の数 N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 宣言又は初期化子を伴う宣言子が想定した形と異なる場合
 */
export function ExtendTrailingAttributes(Grammar) {
	// 宣言の並びの全ての宣言子と終端の記号の形の照合
	const Attribute = {type: "SYMBOL", name: "attribute_specifier"}, [, Declared, Terminator] = Grammar.rules.declaration.members;
	AssertGrammarShape(Terminator, {type: "STRING", value: ";"}, "declaration.terminator");
	AssertGrammarShape(
		Declared,
		{
			type: "SEQ",
			members: [{type: "FIELD", name: "declarator"}, {type: "REPEAT", content: {type: "SEQ", members: [{}, {type: "FIELD"}]}}]
		},
		"declaration.declarator"
	);
	const [First, {content: Following}] = Declared.members;
	AssertGrammarShape(
		First.content,
		{
			type: "CHOICE",
			members: [
				{type: "SEQ", members: [{}, {}, {type: "CHOICE", members: [{type: "SYMBOL", name: "gnu_asm_expression"}, {}]}]},
				{type: "SYMBOL", name: "init_declarator"}
			]
		},
		"declaration.declarator.members"
	);
	const [Plain] = First.content.members;
	// 初期化子の無い宣言子の後への属性の並びの付加
	// 関数の宣言子の中の属性の並びと区別出来ない位置では，元の文法と同じく関数の宣言子の中の並びの読みを採る
	const Attributes = {type: "PREC_DYNAMIC", value: -1, content: {type: "REPEAT1", content: Attribute}};
	const Suffix = {type: "CHOICE", members: [Attributes, {type: "BLANK"}]};
	const Attributed = Item => {
		const [Bare, Initialized] = Item.content.members.map(content => ({...Item, content}));
		// 初期化子の無い宣言子だけに属性の並びを加えた選択の返戻
		return {type: "CHOICE", members: [{type: "SEQ", members: [Bare, Suffix]}, Initialized]};
	};
	// 宣言子の並びは，何の宣言子の直後にも終端の記号を直接置ける形で書き，区切の直後を並びの終わりとしない
	// `;` を欠く並びの復帰で，１つだけの宣言子と同じく，区切でなく `;` を補い，本体の外の属性の並びを最後の宣言子の後の物と読ませない
	const [Separator, Last] = Following.members;
	const Tail = {type: "CHOICE", members: [Terminator, {type: "SYMBOL", name: "_declaration_rest"}]};
	const Prefix = {type: "REPEAT", content: Attribute};
	let Next = {type: "SEQ", members: [Separator, Prefix, Attributed(Last)]};
	// 型引数を持つ型の宣言は比較の連なりとも読める為，宣言子の数に依らず宣言の読みが呼出の読みを下回らない様にする ([stmt.ambig])
	if(Grammar.rules.template_type) {
		Grammar.rules._following_declarator = {type: "PREC_DYNAMIC", value: 1, content: Next};
		Next = {type: "SYMBOL", name: "_following_declarator"};
	}
	// 型の別名の宣言も，型の後と区切の後で属性を受ける
	const Qualifiers = Grammar.rules._type_definition_type.members[2];
	AssertGrammarShape(Qualifiers, {type: "REPEAT", content: {name: "type_qualifier"}}, "_type_definition_type");
	Qualifiers.content = {type: "CHOICE", members: [Qualifiers.content, Attribute]};
	Grammar.rules._type_definition_declarators.members[1].content.members.splice(1, 0, Prefix);
	// 終端迄積み続けると，終端を欠く長い並びの復帰が，前の宣言迄を読めない領域とする
	Grammar.rules._declaration_rest = {type: "SEQ", members: [{type: "REPEAT", content: Next}, Next, Terminator]};
	Grammar.rules.declaration.members.splice(1, 2, Attributed(First), Tail);
	// 関数の宣言子の末尾の属性の並びは，宣言子を終える読みより並びを続ける読みを採る
	for(const Name of ["function_declarator", "_function_declaration_declarator"]) {
		const Members = Grammar.rules[Name].content.members;
		if(Members.at(-1).type === "REPEAT") Members.push({type: "PREC_RIGHT", value: 0, content: Members.pop()});
	}
	// 初期化子の前迄は，初期化子の無い宣言子と同じ記号で読み，読分を初期化子の位置へ遅らせる
	const Initialized = Grammar.rules.init_declarator;
	const Branches = Initialized.type === "CHOICE" ? Initialized.members : [Initialized];
	const AttributedBranches =
	Branches.filter(Branch => !Branch.members.some(Member => Member.content?.name === Attribute.name)).map(
		Branch => {
			AssertGrammarShape(Branch.members[0], {type: "FIELD", name: "declarator"}, "init_declarator.declarator");
			// 属性の並びを持つ枝の返戻
			return {
				type: "SEQ",
				members: [{...Branch.members[0], content: Plain.members[1]}, {type: "REPEAT1", content: Attribute}, ...Branch.members.slice(1)]
			};
		}
	);
	Grammar.rules.init_declarator = {type: "CHOICE", members: [...Branches, ...AttributedBranches]};
	// 終了
	return;
}

/**
 * 列挙子の並びの中の条件付前処理の枝に，列挙子とカンマの組の並びの後の，カンマの無い最後の列挙子と，ネストした条件付前処理を加える
 * カンマを省く枝を持つ条件付前処理の後にも，列挙子と条件付前処理を続けれる（`#ifdef A` … `#endif` を並べ，１つだけを有効にする形）
 * カンマの付いた列挙子だけの枝は，元と同じ途中に置く条件付前処理の規則の読みを採る
 * 照合する規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 条件付前処理の枝の列挙子の並びが想定した形と異なる場合
 */
export function ExtendEnumeratorBranches(Grammar) {
	// 途中に置く枝と最後に置く枝の，元の列挙子の並び
	const Enumerator = {type: "SYMBOL", name: "enumerator"};
	const Separated = {type: "SEQ", members: [Enumerator, {type: "STRING", value: ","}]};
	// 枝の中にネストして置く条件付前処理
	const Nested = Suffix => ["preproc_if", "preproc_ifdef"].map(
		Name => ({type: "ALIAS", content: {type: "SYMBOL", name: `${Name}${Suffix}`}, named: true, value: Name})
	);
	const Middle = "_in_enumerator_list", Last = "_in_enumerator_list_no_comma";
	const Items = Suffixes => ({type: "REPEAT", content: {type: "CHOICE", members: [Separated, ...Suffixes.flatMap(Nested)]}});
	// カンマを省く枝を持つ最初の条件付前処理と，其の後の並び（前の並びを，途中に置く枝と同じ記号で読む）
	const Continued = {
		type: "CHOICE",
		members: [{type: "SEQ", members: [{type: "CHOICE", members: Nested(Last)}, Items([Middle, Last])]}, {type: "BLANK"}]
	};
	for(const Name of ["preproc_if", "preproc_ifdef", "preproc_else", "preproc_elif", "preproc_elifdef"]) {
		for(const [Suffix, Item] of [[Middle, Separated], [Last, Enumerator]]) {
			const Rule = Grammar.rules[`${Name}${Suffix}`];
			AssertGrammarShape(Rule, {type: "PREC", content: {type: "SEQ"}}, `${Name}${Suffix}`);
			const Members = Rule.content.members, Index = Members.findIndex(Member => Member.type === "REPEAT");
			AssertGrammarShape(Members[Index], {type: "REPEAT", content: Item}, `${Name}${Suffix}.enumerators`);
			if(Suffix === Middle) Members[Index] = Items([Middle]);
			else Members.splice(Index, 0, Items([Middle]), Continued);
		}
	}
	// 列挙型の本体の並び
	const Body = Grammar.rules.enumerator_list;
	AssertGrammarShape(
		Body,
		{
			type: "SEQ",
			members: [
				{},
				{type: "REPEAT", content: {type: "CHOICE"}},
				{
					type: "CHOICE",
					members: [{type: "SEQ", members: [{type: "CHOICE", members: [Enumerator, ...Nested(Last), {}]}]}, {type: "BLANK"}]
				},
				{}
			]
		},
		"enumerator_list"
	);
	Body.members[1].content.members.push(...Body.members[2].members[0].members[0].members.splice(1, 2));
	// 終了
	return;
}

/**
 * 波括弧の初期化子の並びに，列挙子の並びと同じ条件付前処理の枝と，１行のディレクティブを加える (`int alpha[] = { #ifdef BETA … #endif };`)
 * 条件付前処理の枝の規則は，`ExtendEnumeratorBranches` で拡張した列挙子の並びの規則から作る
 * ディレクティブだけの並びは，元の文法が文の並びとして読む位置では文の並びとして読む
 * 照合する規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 初期化子の並びの文法が想定した形と異なる場合
 */
export function ExtendInitializerBranches(Grammar) {
	// 元の初期化子の並びの照合
	const Body = Grammar.rules.initializer_list, Comma = {type: "STRING", value: ","};
	AssertGrammarShape(
		Body,
		{
			type: "SEQ",
			members: [
				{type: "STRING", value: "{"},
				{
					type: "CHOICE",
					members:
					[{type: "SEQ", members: [{type: "CHOICE"}, {type: "REPEAT", content: {type: "SEQ", members: [Comma, {}]}}]}, {type: "BLANK"}]
				},
				{type: "CHOICE", members: [Comma, {type: "BLANK"}]},
				{type: "STRING", value: "}"}
			]
		},
		"initializer_list"
	);
	const Item = Body.members[1].members[0].members[0], Last = {type: "CHOICE", members: [Item, {type: "BLANK"}]};
	const Directives = ["preproc_include", "preproc_def", "preproc_function_def", "preproc_call"].map(
		Name => ({type: "PREC_DYNAMIC", value: -1, content: {type: "SYMBOL", name: Name}})
	);
	const Source = "_in_enumerator_list", Listed = "_in_initializer_list", Continued = "_in_initializer_tail";
	// 列挙子の並びの規則の，列挙子とカンマの組を渡した組へ，枝の規則の名前の末尾を渡した名前へ替える
	// カンマを省く枝の，カンマの無い列挙子の繰返は，最後の１つの初期化子にする
	const Convert = (Node, Target, Pair) => {
		// 各要素を替えた並びの返戻
		if(Array.isArray(Node)) return Node.map(Member => Convert(Member, Target, Pair));
		// 規則でない値の返戻
		if(!Node || typeof Node !== "object") return Node;
		// カンマを省ける最後の初期化子の返戻
		if(Node.type === "REPEAT" && Node.content.name === "enumerator") return Last;
		// 初期化子とカンマの組の返戻
		if(Node.type === "SEQ" && Node.members[0].name === "enumerator") return Pair;
		// 名前の末尾を替えた参照の返戻
		if(Node.type === "SYMBOL") return {...Node, name: Node.name.replace(Source, Target)};
		const Copy = Object.fromEntries(Object.entries(Node).map(([Key, Value]) => [Key, Convert(Value, Target, Pair)]));
		// 枝の中の並びには，ディレクティブも置ける
		if(Copy.type === "REPEAT") Copy.content.members.push(...Directives);
		// 替えた規則の返戻
		return Copy;
	};
	// カンマは，枝の中の初期化子の後 (`#if A ⏎ 1, ⏎ #endif`) か，カンマの無い初期化子に続く枝の中の初期化子の前 (`1 ⏎ #if A ⏎ , 2 ⏎ #endif`) に在る
	const Separated = {type: "SEQ", members: [Item, Comma]}, Led = {type: "SEQ", members: [Comma, Item]};
	const Fields = Grammar.rules.field_initializer_list, FieldSuffix = "_in_field_initializer_list";
	const Field = {type: "SYMBOL", name: "field_initializer"}, FieldPair = {type: "SEQ", members: [Field, Comma]};
	for(const Name of Object.keys(Grammar.rules)) if(Name.includes(Source)) {
		const Add = (Target, Pair) => {
			const Rule = Convert(Grammar.rules[Name], Target, Pair);
			Grammar.rules[Name.replace(Source, Target)] = {type: "PREC_DYNAMIC", value: -1, content: Rule};
			// 終了
			return;
		};
		Add(Listed, Separated);
		if(Name.endsWith(Source)) {
			Add(Continued, Led);
			if(Fields) Add(FieldSuffix, FieldPair);
		}
	}
	// 並びの本体
	const Nested = Suffix => ["preproc_if", "preproc_ifdef"].map(
		Name => ({type: "ALIAS", content: {type: "SYMBOL", name: `${Name}${Suffix}`}, named: true, value: Name})
	);
	// コンストラクターのメンバー初期化子の並びでもカンマを伴う枝を読む
	if(Fields) {
		AssertGrammarShape(Fields.members[1], {type: "SEQ", members: [Field, {type: "REPEAT"}]}, "field_initializer_list");
		Fields.members.splice(1, 1, {type: "REPEAT", content: {type: "CHOICE", members: [FieldPair, ...Nested(FieldSuffix)]}}, Field);
	}
	const Items = [Separated, ...Nested(Listed), ...Nested(`${Listed}_no_comma`), ...Directives];
	const Tail = {
		type: "SEQ",
		members: [
			{type: "CHOICE", members: Nested(Continued)},
			{type: "REPEAT", content: {type: "CHOICE", members: [Led, ...Nested(Continued)]}},
			{type: "CHOICE", members: [Comma, {type: "BLANK"}]}
		]
	};
	Body.members.splice(
		1,
		2,
		{type: "REPEAT", content: {type: "CHOICE", members: Items}},
		{type: "CHOICE", members: [{type: "SEQ", members: [Item, {type: "CHOICE", members: [Tail, {type: "BLANK"}]}]}, {type: "BLANK"}]}
	);
	// 終了
	return;
}

/**
 * 条件付前処理の式の関数形式のマクロ・演算子の実引数に，文字列リテラル（`CHECK("alpha")`, `__has_include("alpha.h")` 等）を加える
 * 標準の演算子（`__has_embed`・`__has_include`）の実引数には，山括弧のヘッダー名 (`__has_include(<alpha.h>)`) も加える
 * 実引数以外の位置の前処理式は元の読みを保つ
 * 照合する規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 前処理の呼出・定義済の判定・実引数の並びの形が異なる場合
 */
export function ExtendDirectiveStringArguments(Grammar) {
	// 元の呼出・定義済の判定・実引数の並びの照合
	const Identifier = {type: "SYMBOL", name: "identifier"};
	const ArgumentList =
	{type: "ALIAS", content: {type: "SYMBOL", name: "preproc_argument_list"}, named: true, value: "argument_list"};
	AssertGrammarShape(
		Grammar.rules.preproc_call_expression,
		{
			type: "PREC",
			value: 15,
			content: {
				type: "SEQ",
				members: [{type: "FIELD", name: "function", content: Identifier}, {type: "FIELD", name: "arguments", content: ArgumentList}]
			}
		},
		"preproc_call_expression"
	);
	AssertGrammarShape(Grammar.rules._preproc_expression, {type: "CHOICE"}, "_preproc_expression");
	AssertGrammarShape(Grammar.rules._preproc_expression.members[0], Identifier, "_preproc_expression.members[0]");
	AssertGrammarShape(
		Grammar.rules.preproc_defined,
		{
			type: "CHOICE",
			members: [
				{
					type: "PREC",
					value: 15,
					content: {
						type: "SEQ",
						members: [{type: "STRING", value: "defined"}, {type: "STRING", value: "("}, Identifier, {type: "STRING", value: ")"}]
					}
				},
				{type: "SEQ", members: [{type: "STRING", value: "defined"}, Identifier]}
			]
		},
		"preproc_defined"
	);
	AssertGrammarShape(
		Grammar.rules.preproc_argument_list,
		{
			type: "SEQ",
			members: [
				{type: "STRING", value: "("},
				{
					type: "CHOICE",
					members: [
						{
							type: "SEQ",
							members: [
								{type: "SYMBOL", name: "_preproc_expression"},
								{type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, {type: "SYMBOL", name: "_preproc_expression"}]}}
							]
						},
						{type: "BLANK"}
					]
				},
				{type: "STRING", value: ")"}
			]
		},
		"preproc_argument_list"
	);
	AssertGrammarShape(Grammar.rules.string_literal, {type: "SEQ"}, "string_literal");
	AssertGrammarShape(Grammar.rules.system_lib_string, {type: "TOKEN"}, "system_lib_string");
	// ヘッダー名を受け取る標準の演算子の綴りは，前処理式の中だけ元の名前と同じ `identifier` として読むキーワードにする
	const HeaderOperator = {
		type: "ALIAS",
		content: {type: "CHOICE", members: ["__has_embed", "__has_include"].map(Value => ({type: "STRING", value: Value}))},
		named: true,
		value: "identifier"
	};
	// 文字列を受け取る実引数の並びは，元の並びの各実引数の位置だけを置き換える
	const StringArguments = structuredClone(Grammar.rules.preproc_argument_list);
	const Items = StringArguments.members[1].members[0].members;
	Grammar.rules._preproc_argument =
	{type: "CHOICE", members: [{type: "SYMBOL", name: "_preproc_expression"}, {type: "SYMBOL", name: "string_literal"}]};
	Items[0] = {type: "SYMBOL", name: "_preproc_argument"};
	Items[1].content.members[1] = {type: "SYMBOL", name: "_preproc_argument"};
	Grammar.rules._preproc_string_argument_list = StringArguments;
	// ヘッダー名を受け取る実引数の並びは，元の並びの全体をヘッダー名１つに替えた並びとする
	const HeaderArguments = structuredClone(Grammar.rules.preproc_argument_list);
	HeaderArguments.members[1] = {type: "SYMBOL", name: "system_lib_string"};
	Grammar.rules._preproc_header_argument_list = HeaderArguments;
	const [HeaderArgumentList, StringArgumentList] = ["_preproc_header_argument_list", "_preproc_string_argument_list"].map(
		Name => ({type: "ALIAS", content: {type: "SYMBOL", name: Name}, named: true, value: "argument_list"})
	);
	Grammar.rules.preproc_call_expression.content = {
		type: "CHOICE",
		members:
		[[Identifier, StringArgumentList], [HeaderOperator, {type: "CHOICE", members: [StringArgumentList, HeaderArgumentList]}]].map(
			([Name, List]) =>
			({type: "SEQ", members: [{type: "FIELD", name: "function", content: Name}, {type: "FIELD", name: "arguments", content: List}]})
		)
	};
	// 名前だけの前処理式と定義済の判定の名前にも，演算子の綴りを元の名前と同じ `identifier` として読む
	const Names = {type: "CHOICE", members: [Identifier, HeaderOperator]};
	Grammar.rules._preproc_expression.members[0] = Names;
	Grammar.rules.preproc_defined.members[0].content.members[2] = Names;
	Grammar.rules.preproc_defined.members[1].members[1] = Names;
	// 終了
	return;
}

/**
 * 型変換の被演算子を，元と同じ間接参照・アドレス・更新の構造で読む前置専用トークンを加え，型変換と後置の更新の両方に読める式は後置と読む
 * マーカーは入力側で型の束縛を確定した記号だけに付け，投影時に元のトークンへ戻す
 * 照合する規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 元の演算子・被演算子・優先順位の形が異なる場合
 */
export function ExtendCastOperands(Grammar) {
	// 前置と後置の更新は別の枝として照合し，マーカーを前置だけへ追加
	const Argument = {type: "FIELD", name: "argument", content: {type: "SYMBOL", name: "expression"}};
	const Pointer = {
		type: "FIELD",
		name: "operator",
		content: {type: "CHOICE", members: [{type: "STRING", value: "*"}, {type: "STRING", value: "&"}]}
	};
	const Update = {
		type: "FIELD",
		name: "operator",
		content: {type: "CHOICE", members: [{type: "STRING", value: "--"}, {type: "STRING", value: "++"}]}
	};
	AssertGrammarShape(
		Grammar.rules.pointer_expression,
		{type: "PREC_LEFT", value: 12, content: {type: "SEQ", members: [Pointer, Argument]}},
		"grammar.rules.pointer_expression"
	);
	AssertGrammarShape(
		Grammar.rules.update_expression,
		{
			type: "PREC_RIGHT",
			value: 14,
			content: {type: "CHOICE", members: [{type: "SEQ", members: [Update, Argument]}, {type: "SEQ", members: [Argument, Update]}]}
		},
		"grammar.rules.update_expression"
	);
	for(
		const Operator of [
			Grammar.rules.pointer_expression.content.members[0],
			Grammar.rules.update_expression.content.members[0].members[0]
		]
	) {
		// 元のトークンの別名にして，投影の種別・フィールド・結合性を保持
		const Markers = Operator.content.members.map(
			Token => ({type: "ALIAS", named: false, value: Token.value, content: {type: "STRING", value: "`" + Token.value}})
		);
		Operator.content.members.push(...Markers);
	}
	// 型変換の被演算子の前置とも，括弧で囲む名前の後置とも読める更新は，後置と読む (`(a)-- - b * c`)
	const Updates = Grammar.rules.update_expression.content.members;
	Updates[1] = {type: "PREC_DYNAMIC", value: 1, content: Updates[1]};
	// 終了
	return;
}

/**
 * 制御本体とラベルの対象を１文に限り，複合文の末尾ではラベルだけでも読める様にする
 * C++ は制御文の本体に宣言文も置ける (`if(count) Lock lock(mutex);`)
 * 文法の規則の大きさ N に対し O(N)
 * @param {object} Grammar 編集する文法
 * @param {boolean} [HasDeclarationBody = false] 制御文の本体に宣言文を置ける言語か
 * @throws {Error} `case` の本体と名前付ラベルの対象が想定した形と異なる場合
 */
export function ExtendControlLabels(Grammar, HasDeclarationBody = false) {
	// 回復時は記号番号の降順で還元を試す為，ラベル名を式より前に定義して式文の終端の補完を優先する
	const LabelName = Grammar.rules.labeled_statement.members[0].content;
	AssertGrammarShape(LabelName, {type: "SYMBOL", name: "_statement_identifier"}, "labeled_statement.label");
	Grammar.rules =
	{translation_unit: Grammar.rules.translation_unit, _label_name: Grammar.rules[LabelName.name], ...Grammar.rules};
	LabelName.name = "_label_name";
	// ブロックの項目では，後続の文を優先し，末尾ではラベルだけで閉じる（C23・C++23）
	const Label = {type: "ALIAS", named: true, value: "labeled_statement", content: {type: "SYMBOL", name: "_end_label"}};
	const Attributed =
	{type: "ALIAS", named: true, value: "attributed_statement", content: {type: "SYMBOL", name: "_attributed_end_label"}};
	Grammar.rules._end_label = {
		type: "PREC_RIGHT",
		value: -1,
		content: {
			type: "SEQ",
			members:
			[...Grammar.rules.labeled_statement.members.slice(0, 2), {type: "CHOICE", members: [Label, Attributed, {type: "BLANK"}]}]
		}
	};
	Grammar.rules._attributed_end_label = {type: "SEQ", members: [Grammar.rules.attributed_statement.members[0], Label]};
	// 初期化子のコロンとの競合はラベル名の還元へ移る
	if(HasDeclarationBody) {
		const Conflict = Grammar.conflicts.find(Names => Names.includes("initializer_pair") && Names.includes("comma_expression"));
		if(!Conflict) throw new Error("Grammar shape mismatch at initializer_pair");
		Conflict[Conflict.indexOf("comma_expression")] = "_label_name";
	} else Grammar.conflicts.push(["_declaration_modifiers", "attributed_statement", "_attributed_end_label"]);
	Grammar.rules._block_item.members.push(Label, Attributed);
	// 通常の `switch` の節は文の並びを保ち，１文を要求する位置だけ別の入口を使う
	const SingleCase = structuredClone(Grammar.rules.case_statement);
	AssertGrammarShape(
		SingleCase,
		{type: "PREC_RIGHT", content: {type: "SEQ", members: [{}, {type: "STRING", value: ":"}, {type: "REPEAT"}]}},
		"case_statement"
	);
	// 型だけの宣言もブロックと同じく節の文の並びに含める
	Grammar.rules.case_statement.content.members[2].content.members.push(
		{type: "SYMBOL", name: "_empty_declaration"},
		Label,
		Attributed
	);
	// GNU の属性だけを伴う空文
	Grammar.rules._attributed_empty_statement = {
		type: "SEQ",
		members: [{type: "REPEAT1", content: {type: "SYMBOL", name: "attribute_specifier"}}, {type: "STRING", value: ";"}]
	};
	Grammar.conflicts.push(["_declaration_modifiers", "_attributed_empty_statement"]);
	Grammar.rules._non_case_statement.members.push(
		{type: "ALIAS", named: true, value: "expression_statement", content: {type: "SYMBOL", name: "_attributed_empty_statement"}}
	);
	SingleCase.content.members[2] = {type: "SYMBOL", name: "_single_statement"};
	Grammar.rules._single_case_statement = SingleCase;
	const Statements = [
		{type: "ALIAS", named: true, value: "case_statement", content: {type: "SYMBOL", name: "_single_case_statement"}},
		{type: "SYMBOL", name: "_non_case_statement"}
	];
	// 式とも読める本体 (`if(count) alpha * beta;`) は，ポインターの宣言子の優先度を超えて，元の文法と同じく式文を選ぶ
	const Declaration = {type: "ALIAS", named: true, value: "declaration", content: {type: "SYMBOL", name: "body_declaration"}};
	// 後の宣言の拡張も本体へ及ぶ様に，宣言の規則を共有
	if(HasDeclarationBody) Grammar.rules.body_declaration = {type: "PREC_DYNAMIC", value: -2, content: Grammar.rules.declaration};
	Grammar.rules._single_statement = {type: "CHOICE", members: HasDeclarationBody ? [Declaration, ...Statements] : Statements};
	// 本体のフィールドと，名前付ラベル・属性・`else` の後の単一文の入口の差替
	for(const [Name, Rule] of Object.entries(Grammar.rules)) {
		if(Name.startsWith("_single_")) continue;
		const IsSingle = ["attributed_statement", "else_clause", "labeled_statement"].includes(Name), Pending = [Rule];
		while(Pending.length) {
			const Part = Pending.pop();
			if(
				Part.type === "FIELD" && ["alternative", "body", "consequence"].includes(Part.name) && Part.content.type === "SYMBOL" &&
				Part.content.name === "statement"
			) Part.content.name = "_single_statement";
			else if(IsSingle && Part.type === "SYMBOL" && Part.name === "statement") Part.name = "_single_statement";
			if(Part.content) Pending.push(Part.content);
			if(Part.members) Pending.push(...Part.members);
		}
	}
	if(HasDeclarationBody) {
		// 名前付ラベルの対象は，元の文法と同じく宣言を優先し，属性付の文の対象は，宣言の属性と重なる宣言を除く
		const Labeled = Grammar.rules.labeled_statement.members, Attributed = Grammar.rules.attributed_statement.members;
		const Single = {type: "SYMBOL", name: "_single_statement"}, Target = {type: "SYMBOL", name: "declaration"};
		AssertGrammarShape(Labeled.at(-1), {type: "CHOICE", members: [Target, Single]}, "labeled_statement");
		AssertGrammarShape(Attributed.at(-1), Single, "attributed_statement");
		Labeled[Labeled.length - 1] = {type: "CHOICE", members: [Target, ...structuredClone(Statements)]};
		Attributed[Attributed.length - 1] = {type: "CHOICE", members: structuredClone(Statements)};
	}
	// 終了
	return;
}

/**
 * 構造体・共用体・クラスのメンバーの位置の，文末の有るマクロの呼出 (`struct A { PAD(0x2); int count; };`) を，ファイルの直下と同じ式文として加える
 * 実引数の並びの構文は関数の呼出と共有する
 * 計算量は一定
 * @param {object} Grammar 編集する文法
 * @param {number} Priority 名前だけの実引数を持つ同じ綴りの，宣言としての読みに対する動的優先度
 * @param {string[]} Rivals `(` の前の名前を，宣言の一部として読む規則の名前
 */
export function ExtendMemberMacros(Grammar, Priority, Rivals) {
	// `(` の前で名前を還元し，型名を取るマクロの型 (`TYPE(int) count;`) と実引数の状態を分ける
	Grammar.rules._member_macro_name = {type: "SYMBOL", name: "identifier"};
	Grammar.rules.member_macro_call = {
		type: "SEQ",
		members: [
			{type: "FIELD", name: "function", content: {type: "SYMBOL", name: "_member_macro_name"}},
			{
				type: "FIELD",
				name: "arguments",
				content: {type: "ALIAS", named: true, value: "argument_list", content: {type: "SYMBOL", name: "_call_argument_list"}}
			}
		]
	};
	Grammar.rules.member_macro = {
		type: "PREC_DYNAMIC",
		value: Priority,
		content: {
			type: "SEQ",
			members: [
				{type: "ALIAS", named: true, value: "call_expression", content: {type: "SYMBOL", name: "member_macro_call"}},
				{type: "STRING", value: ";"}
			]
		}
	};
	Grammar.conflicts.push([...Rivals, "_member_macro_name"]);
	Grammar.rules._field_declaration_list_item.members.push(
		{type: "ALIAS", named: true, value: "expression_statement", content: {type: "SYMBOL", name: "member_macro"}}
	);
	// 終了
	return;
}

/**
 * 最後の `else` を持たない `if` の直後に続くディレクティブの後と条件付前処理の枝の先頭と，文の並びの中の条件付前処理の `#endif` の後に，前の `if` に続く `else` の節（`if(count) alpha();⏎#if A⏎else beta();⏎#endif`）を加える
 * 枝の先頭の節は其の `if` の直後でだけ読み，節の本体の波括弧と `else if` の連なりは枝のディレクティブを中へ含めない規則で読む
 * 其の為，枝の途中で閉じる `} else {` の回復と，条件付前処理を挟まない `if` の無い `else` の読みは変わらない
 * 枝末の制御文の見出と，宣言の先頭の指定子の並びは，条件付前処理の後に続く本体又は宣言と組にして読む
 * 文法の規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @param {string[]} Blocks 文の並びの中の条件付前処理の規則の名前
 * @param {string[]} Alternatives 文の並びの中の条件付前処理の，２つ目以降の枝の規則の名前
 * @throws {Error} 枝・`if`・`else`・本体の規則が想定した形と異なる場合
 */
export function ExtendDetachedElse(Grammar, Blocks, Alternatives) {
	// 表示する規則のコピーは，別名を付けても隠れた規則のフィールドが外側の構文のフィールドとして読まれる為，表示する規則とする
	const Copied = Name => Name.startsWith("_") ? `_detached${Name}` : `detached_${Name}`;
	// 元の名前で読むコピーの参照
	const Refer =
	Name => ({type: "ALIAS", content: {type: "SYMBOL", name: Copied(Name)}, named: true, value: Name.replace(/_in_block$/, "")});
	// 規則の中の記号を，コピーの参照へ差し替えた規則の追加
	const Copy = (Name, Replacements, NewName = Copied(Name)) => {
		const Rule = structuredClone(Grammar.rules[Name]), Pending = [Rule], Used = new Set;
		while(Pending.length) {
			const Part = Pending.pop();
			for(const [Key, Member] of Object.entries(Part)) {
				if(Member === null || typeof Member !== "object") continue;
				if(Member.type === "SYMBOL" && Object.hasOwn(Replacements, Member.name)) {
					Part[Key] = Replacements[Member.name];
					Used.add(Member.name);
				} else Pending.push(Member);
			}
		}
		if(Used.size != Object.keys(Replacements).length) throw new Error(`Grammar shape mismatch at ${Name}: detached branch`);
		Grammar.rules[NewName] = Rule;
		// 終了
		return;
	};
	const Body = {_single_statement: {type: "SYMBOL", name: Copied("_single_statement")}};
	Copy("preproc_call", {preproc_directive: Refer("preproc_directive")});
	Copy("_block_item", {preproc_call: Refer("preproc_call")});
	Copy("compound_statement", {_block_item: {type: "SYMBOL", name: Copied("_block_item")}});
	Copy("else_clause", Body);
	Copy("if_statement", {...Body, else_clause: Refer("else_clause")});
	Copy("_non_case_statement", {compound_statement: Refer("compound_statement"), if_statement: Refer("if_statement")});
	Copy("_single_statement", {_non_case_statement: {type: "SYMBOL", name: Copied("_non_case_statement")}});
	// 閉じて居ない `if` で終わる文を，本体の末尾を辿って読む
	const Open = Name => ({type: "ALIAS", content: {type: "SYMBOL", name: `open_${Name}`}, named: true, value: Name});
	const Host = {type: "SYMBOL", name: "_open_statement"}, Hosts = [Open("if_statement")];
	Grammar.rules._open_statement = {type: "CHOICE", members: Hosts};
	Copy("if_statement", {else_clause: Open("else_clause")}, "open_if_statement");
	AssertGrammarShape(Grammar.rules.open_if_statement, {type: "PREC_RIGHT", value: 0}, "grammar.rules.if_statement");
	// 次の枝が独立した文を始める場合も在る為，通常の文への還元も残す
	Grammar.conflicts.push(["if_statement", "open_if_statement"]);
	Copy("else_clause", {_single_statement: Host}, "open_else_clause");
	const Flatten = Part => Part.type === "CHOICE" ? Part.members.flatMap(Flatten) : [Part];
	for(const Member of Flatten(Grammar.rules._non_case_statement)) {
		const Rule = Grammar.rules[Member.name], Sequence = Rule?.content ?? Rule;
		if(Sequence?.type !== "SEQ" || !Sequence.members.some(Part => Part.name === "body" || Part.name === "label")) continue;
		const Last = Sequence.members.at(-1), Target = Last.type === "FIELD" ? Last.content : Last;
		const Choices = Target.type === "CHOICE" ? Target.members : [Target];
		if(!Choices.some(Item => Item.name === "_single_statement" || Item.name === "_non_case_statement")) continue;
		const Reference = Open(Member.name);
		Hosts.push(Reference);
		const Wrapper = structuredClone(Rule), Parts = (Wrapper.content ?? Wrapper).members;
		Parts[Parts.length - 1] = Last.type === "FIELD" ? {...Last, content: Host} : Host;
		Grammar.rules[Reference.content.name] = Wrapper;
	}
	// 枝を分けるディレクティブの名前を除いた，任意のディレクティブの名前
	// 除く名前の途中で終わる名前は，語の境界を書けず除く名前の前半にも一致する為，受理しない
	AssertGrammarShape(
		Grammar.rules.preproc_directive,
		{type: "PATTERN", value: "#[ \\t]*[a-zA-Z0-9]\\w*"},
		"grammar.rules.preproc_directive"
	);
	const Names = ["elif", "elifdef", "elifndef", "else", "endif"];
	const Characters = [..."0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ_abcdefghijklmnopqrstuvwxyz"];
	const Prefixes = new Set(Names.flatMap(Name => [...Name].map((_, Index) => Name.slice(0, Index))));
	const Others = [...new Set([...Prefixes, ...Names])].map(
		Prefix => {
			const Next = Characters.filter(
				Character => !Prefixes.has(Prefix + Character) && !Names.includes(Prefix + Character) && (Prefix || Character !== "_")
			);
			// 次の文字で除く名前から分かれる綴りの返戻
			return `${Prefix}[${Next.join("")}]\\w*`;
		}
	);
	Grammar.rules[Copied("preproc_directive")] = {type: "PATTERN", value: `#[ \\t]*(${Others.join("|")})`};
	// 元の文の並びの競合の，コピーした並びへの追加
	Grammar.conflicts.push(
		...Grammar.conflicts.filter(Names => Names.includes("_block_item")).map(
			Names => Names.map(Name => Name === "_block_item" ? Copied(Name) : Name)
		)
	);
	const Tail = {type: "SYMBOL", name: "_detached_tail"}, Control = {type: "SYMBOL", name: "shared_control_statement"};
	const Optional = Member => ({type: "CHOICE", members: [Member, {type: "BLANK"}]});
	const Clause = {type: "SEQ", members: [Refer("else_clause"), Optional(Tail)]};
	const FollowingClause = Optional({type: "CHOICE", members: [Clause, Tail]});
	const Directives = {
		type: "CHOICE",
		members: ["preproc_call", "preproc_def", "preproc_function_def", "preproc_include"].map(Name => ({type: "SYMBOL", name: Name}))
	};
	// `if` に続く条件付前処理の並びと，其の後の `else` の節
	Grammar.rules[Tail.name] = {
		type: "PREC_RIGHT",
		value: 1,
		content: {
			type: "CHOICE",
			members: [
				{type: "SEQ", members: [{type: "CHOICE", members: [Directives, ...Blocks.map(Refer)]}, FollowingClause]},
				{type: "SYMBOL", name: "continued_control_statement"}
			]
		}
	};
	// 見出の後で枝が終わる制御文
	// 最後の本体だけを条件付前処理の外で読む
	const Shared = (Name, Kind = "shared") =>
	({type: "ALIAS", content: {type: "SYMBOL", name: `${Kind}_${Name}`}, named: true, value: Name.replace(/_in_block$/, "")});
	const Heads =
	["for_range_loop", "for_statement", "if_statement", "switch_statement", "while_statement"].filter(Name => Grammar.rules[Name]);
	for(const Name of Heads) {
		const Head = structuredClone(Grammar.rules[Name]), Sequence = Head.content ?? Head;
		if(Name === "if_statement") {
			AssertGrammarShape(Sequence.members.pop(), {type: "CHOICE", members: [{name: "alternative"}, {type: "BLANK"}]}, Name);
		}
		const Last = Sequence.members.at(-1);
		if(Last.type === "CHOICE") Sequence.members.splice(-1, 1, ...Last.members[0].members);
		AssertGrammarShape(
			Sequence.members.pop(),
			{type: "FIELD", content: {name: Name === "switch_statement" ? "compound_statement" : "_single_statement"}},
			Name
		);
		Grammar.rules[Shared(Name).content.name] = Head;
	}
	Copy("if_statement", {else_clause: Shared("else_clause")}, "shared_if_chain");
	const Chain = Grammar.rules.shared_if_chain.content.members;
	Chain.push(Chain.pop().members[0]);
	const Prefix =
	Kind => ({type: "CHOICE", members: [...Heads.map(Name => Shared(Name)), {...Shared("if_chain", Kind), value: "if_statement"}]});
	// 連鎖の末尾の見出が `if` か否かを，後続の節から連鎖の先頭へ伝える
	const Other = Prefix("shared"), IfName = Shared("if_statement").content.name;
	Other.members = Other.members.filter(Member => Member.content.name !== IfName);
	const IfPrefix =
	{type: "CHOICE", members: [Shared("if_statement"), {...Shared("if_chain", "selected"), value: "if_statement"}]};
	Copy("else_clause", {_single_statement: Optional(Other)}, "shared_else_clause");
	Copy("else_clause", {_single_statement: IfPrefix}, "selected_else_clause");
	Copy("shared_if_chain", {shared_else_clause: {type: "SYMBOL", name: "selected_else_clause"}}, "selected_if_chain");
	// 枝の中身を差し替え，後続の各枝にも同じ続きを要求する
	const Branches = (Alias, Items, Priority = 0, IsExhaustive = false, Following = Alternatives) => {
		for(const Name of [...Blocks, ...Following]) {
			AssertGrammarShape(Grammar.rules[Name], {type: "PREC", value: 0, content: {type: "SEQ"}}, Name);
			const Rule = structuredClone(Grammar.rules[Name]), Members = Rule.content.members;
			const Index = Members.findIndex(Member => Member.type === "REPEAT");
			AssertGrammarShape(Members[Index], {type: "REPEAT", content: {type: "SYMBOL", name: "_block_item"}}, `${Name}.items`);
			const Next = Members.find(Member => Member.type === "FIELD" && Member.name === "alternative");
			if(Next) {
				AssertGrammarShape(Next.content, {type: "CHOICE", members: [{type: "CHOICE"}, {type: "BLANK"}]}, `${Name}.alternative`);
				Next.content.members[0].members = Following.map(Alias);
				if(IsExhaustive) Next.content = Next.content.members[0];
			}
			Members.splice(Index, 1, ...Items(Members[Index]));
			Rule.value = Priority;
			Grammar.rules[Alias(Name).content.name] = Rule;
		}
		// 枝の入口の返戻
		return {type: "CHOICE", members: Blocks.map(Alias)};
	};
	// 枝の先頭の条件付前処理は `if` に続く規則を優先する
	Branches(Refer, Items => [FollowingClause, Items], 1);
	// 全枝で `if` の見出を選ぶ時だけ，共有する本体の後にも `else` を結べる
	const IfEnd = {type: "SYMBOL", name: "_branch_if_end"};
	const Items = {type: "REPEAT", content: {type: "SYMBOL", name: "_block_item"}};
	Grammar.rules._branch_if_end = {type: "SEQ", members: [Items, IfPrefix]};
	Grammar.rules._branch_other_end = {type: "SEQ", members: [Items, Other]};
	const BranchEnd = {type: "CHOICE", members: [IfEnd, {type: "SYMBOL", name: "_branch_other_end"}]};
	const Selected = Branches(Name => Shared(Name, "selected"), () => [IfEnd], 1, true);
	// 見出を選ばない経路が在る時は，後続の `else` も条件付の枝の中でだけ読む
	const Conditional = Branches(
		Name => Shared(Name, "conditional"),
		() => [IfEnd],
		1,
		false,
		Alternatives.filter(Name => Grammar.rules[Name].content.members.some(Member => Member.name === "alternative"))
	);
	const Partial = Branches(Name => Shared(Name), () => [BranchEnd]);
	const CommonBody = {type: "FIELD", name: "body", content: {type: "SYMBOL", name: "_single_statement"}};
	// 共有する文を見出の本体とし，外側の文の並びに含めない
	// 次の条件付前処理が独立した文を始めるか，先行する見出の `else` を持つかは枝の先頭迄決まらない
	const ConditionalControl = {type: "SEQ", members: [Conditional, CommonBody]};
	Grammar.rules.conditional_control_statement = ConditionalControl;
	Hosts.push({...Shared("control_statement", "conditional"), value: Control.name});
	Grammar.conflicts.push([Control.name, "conditional_control_statement"]);
	Grammar.rules.shared_control_statement = {
		type: "CHOICE",
		members: [
			{type: "SEQ", members: [Partial, CommonBody]},
			ConditionalControl,
			{type: "PREC_RIGHT", value: 0, content: {type: "SEQ", members: [Selected, CommonBody, Optional(Refer("else_clause"))]}}
		]
	};
	// 先行する `if` の続きでは，枝の先頭の `else` も本体を共有する
	Copy("shared_if_chain", {...Body, shared_else_clause: {type: "SYMBOL", name: "continued_else_clause"}}, "continued_if_chain");
	const Continuation = {type: "SYMBOL", name: "_continued_prefix"};
	Grammar.rules._continued_prefix = Prefix("continued");
	Copy("else_clause", {_single_statement: Optional(Continuation)}, "continued_else_clause");
	// 先行する節を必要としない時は通常の共有本体を優先する
	const Continued = Branches(
		Name => Shared(Name, "continued"),
		() => [{type: "CHOICE", members: [Shared("else_clause", "continued"), ...BranchEnd.members]}],
		-1
	);
	// 枝と共有する本体を１文に纏め，本体のフィールドを外側の文の並びへ渡さない
	// 共有する本体の後も，各枝の中で本体を読んだ時と同じ規則で後続の節を読む
	Grammar.rules.continued_control_statement =
	{type: "PREC_RIGHT", value: 1, content: {type: "SEQ", members: [Continued, CommonBody, FollowingClause]}};
	// 本体を選ぶ時は各枝に１文を要求する
	// 見出を選ぶ枝との共通部分は同じ文の規則で読む
	const Statement = structuredClone(Grammar.rules._single_statement);
	const Chosen = Branches(Name => Shared(Name, "body"), () => [{...CommonBody, content: Statement}], 0, true);
	// 全枝の本体が閉じて居ない `if` で終わる場合は，外側の文より先に後続の節を結ぶ
	const OpenBodies = Branches(Name => Shared(Name, "open_body"), () => [{...CommonBody, content: Host}], 0, true);
	Grammar.rules.selected_control_statement =
	{type: "PREC_DYNAMIC", value: 1, content: {type: "SEQ", members: [OpenBodies, Refer("else_clause")]}};
	Grammar.rules._single_statement.members.push(
		Control,
		Chosen,
		{...Shared("control_statement", "selected"), value: Control.name}
	);
	// 宣言の先頭の指定子を選ぶ枝（宣言の途中や引数の型の位置には加えない）
	// 括弧で実引数を取る指定子 (`__declspec(align(16))`)
	const Modifier = Name => Shared(Name, "modifier"), Declspec = Grammar.rules.ms_declspec_modifier.members;
	AssertGrammarShape(Declspec[2], {type: "SYMBOL", name: "identifier"}, "ms_declspec_modifier");
	Declspec.splice(3, 0, Optional({type: "SYMBOL", name: "argument_list"}));
	// 型の別名の型修飾子と，列挙型の標準の属性に並ぶ指定子
	const DeclspecModifier = {type: "SYMBOL", name: "ms_declspec_modifier"};
	const Qualifiers = Grammar.rules._type_definition_type.members[0];
	AssertGrammarShape(Qualifiers, {type: "REPEAT", content: {type: "SYMBOL", name: "type_qualifier"}}, "_type_definition_type");
	Qualifiers.content =
	{type: "CHOICE", members: [Qualifiers.content, {type: "SYMBOL", name: "attribute_specifier"}, DeclspecModifier]};
	// 宣言子の無いタグの宣言にも，先行する指定子を許す
	const Tag = {
		type: "FIELD",
		name: "type",
		content: {
			type: "CHOICE",
			members: ["class_specifier", "enum_specifier", "struct_specifier", "union_specifier"].flatMap(
				name => Grammar.rules[name] ? [{type: "SYMBOL", name}] : []
			)
		}
	};
	Grammar.rules.declaration = {
		type: "CHOICE",
		members: [
			Grammar.rules.declaration,
			{
				type: "SEQ",
				members: [{type: "REPEAT1", content: {type: "SYMBOL", name: "_declaration_modifiers"}}, Tag, {type: "STRING", value: ";"}]
			}
		]
	};
	const Enumeration = Grammar.rules.enum_specifier.content ?? Grammar.rules.enum_specifier;
	for(const Head of Enumeration.type === "CHOICE" ? Enumeration.members : [Enumeration]) {
		const Attributes = Head.members.find(Member => Member.content?.name === "attribute_declaration");
		AssertGrammarShape(Attributes, {type: "REPEAT"}, "enum_specifier");
		Head.members.splice(Head.members.indexOf(Attributes), 0, Optional(DeclspecModifier));
	}
	// 本体を持つ形だけへの規則の限定（名前だけの形迄認めると，見出を選ぶ枝の途中を，終端の抜けた宣言へ回復する）
	const HasBody = Rule => Rule.type === "FIELD" ? Rule.name === "body" : Rule.type === "SYMBOL" ?
	Rule.name.startsWith("_class_declaration") :
	(Rule.members ?? [Rule.content]).some(Part => Part && HasBody(Part));
	const Define = Rule => {
		// 本体を含まない規則の返戻
		if(!HasBody(Rule)) return Rule;
		if(Rule.type === "SYMBOL") {
			const Name = `_defined${Rule.name}`;
			Grammar.rules[Name] ??= Define(Grammar.rules[Rule.name]);
			// 限定した規則への参照の返戻
			return {type: "SYMBOL", name: Name};
		}
		// 省ける本体を必須に変えた規則の返戻
		if(Rule.type === "FIELD") return {...Rule, content: Rule.content.members?.find(Part => Part.type !== "BLANK") ?? Rule.content};
		// 本体を持つ候補だけの選択の返戻
		if(Rule.type === "CHOICE") return {type: "CHOICE", members: Rule.members.filter(HasBody).map(Define)};
		// 要素を限定した規則の返戻
		return Rule.members ? {...Rule, members: Rule.members.map(Define)} : {...Rule, content: Define(Rule.content)};
	};
	const Defined = {
		...Tag,
		content: {
			type: "CHOICE",
			members: Tag.content.members.map(
				({name}) => {
					// 後置の修飾を読み終える迄は宣言子の有無が決まらない
					if(!Grammar.rules._class_declaration_item || name === "enum_specifier") Grammar.conflicts.push([name, `defined_${name}`]);
					if(Grammar.conflicts.some(Group => Group.length === 1 && Group[0] === name)) Grammar.conflicts.push([`defined_${name}`]);
					Grammar.rules[`defined_${name}`] = Define(Grammar.rules[name]);
					// 元の名前で読む規則の返戻
					return {type: "ALIAS", content: {type: "SYMBOL", name: `defined_${name}`}, named: true, value: name};
				}
			)
		}
	};
	if(Grammar.rules._class_declaration_item) {
		Grammar.conflicts.push(["_class_declaration_item", "_defined_class_declaration_item"]);
	}
	const Alias = Grammar.rules.type_definition;
	AssertGrammarShape(Alias.members[3], {type: "SYMBOL", name: "_type_definition_declarators"}, "type_definition");
	// 宣言子を省く時も型の前後の修飾を共有し，型だけを本体の在る物に限る
	const Type = Grammar.rules._type_definition_type.members;
	AssertGrammarShape(Type[1], {type: "FIELD", name: "type"}, "_type_definition_type");
	const Definition = Type.map(Part => Part === Type[1] ? Defined : Part);
	Grammar.rules.type_definition =
	{type: "CHOICE", members: [Alias, {type: "SEQ", members: [...Alias.members.slice(0, 2), ...Definition, Alias.members.at(-1)]}]};
	const Specifier =
	{type: "SYMBOL", name: Grammar.rules._constructor_specifiers ? "_constructor_specifiers" : "_declaration_modifiers"};
	// フレンド宣言の指定子の前後でも，通常の宣言と同じ指定子の並びを読む
	const Sequence = {type: "REPEAT1", content: Specifier};
	Grammar.rules.conditional_modifiers = Grammar.rules.friend_declaration ?
	{
		type: "CHOICE",
		members: [Sequence, {type: "SEQ", members: [...Grammar.rules.friend_declaration.members.slice(0, 2), Optional(Sequence)]}]
	} :
	Sequence;
	const Specifiers = Branches(Modifier, () => [{type: "SYMBOL", name: "conditional_modifiers"}]);
	// 名前空間と結合指定の先頭では，各枝を其の宣言に使える指定子に限る
	if(Grammar.rules.namespace_definition) {
		// 名前空間と結合指定の本体は宣言の並びで，関数の複合文と区別する
		const Declarations = Grammar.rules.declaration_list.members[1];
		AssertGrammarShape(Declarations, {type: "REPEAT", content: {type: "SYMBOL", name: "_block_item"}}, "declaration_list");
		Declarations.content = {type: "SYMBOL", name: "_top_level_item"};
		const Namespace = structuredClone(Grammar.rules.namespace_definition), Linkage = Grammar.rules.linkage_specification;
		const Inline = Namespace.members.shift(), Name = Namespace.members.find(Member => Member.name === "name");
		AssertGrammarShape(Inline, {type: "CHOICE", members: [{type: "STRING", value: "inline"}, {type: "BLANK"}]}, "inline");
		AssertGrammarShape(Name.content.members[0], {type: "SYMBOL", name: "_namespace_name"}, "namespace_definition");
		// 波括弧で囲まない結合指定の後にも，囲む形と同じ宣言を許す
		Grammar.rules._tag_declaration = {type: "SEQ", members: [Tag, {type: "STRING", value: ";"}]};
		const Body = Linkage.members[2].content;
		AssertGrammarShape(Body, {type: "CHOICE"}, "linkage_specification");
		Body.members.push(
			{type: "ALIAS", content: {type: "SYMBOL", name: "_tag_declaration"}, named: true, value: "declaration"},
			...[
				"alias_declaration",
				"linkage_specification",
				"namespace_alias_definition",
				"namespace_definition",
				"type_definition",
				"using_declaration"
			].map(name => ({type: "SYMBOL", name}))
		);
		// `inline` と入れ子の名前は併用出来ない
		Name.content.members[0] = {type: "SYMBOL", name: "_namespace_identifier"};
		for(
			const [Kind, Rule, Prefix, Conflict] of [
				["linkage_specification", Linkage, {type: "SYMBOL", name: "ms_declspec_modifier"}, "_declaration_modifiers"],
				["namespace_definition", Namespace, Inline.members[0], "storage_class_specifier"]
			]
		) {
			const Branch = Key => Shared(Key, Kind), Head = Branch("conditional_modifiers");
			Grammar.rules[Head.content.name] = Prefix;
			// 後の宣言を読む迄，通常の宣言の指定子の読みも保つ
			Grammar.conflicts.push([Conflict, Head.content.name]);
			// 各枝は空でも良く，入れ子の条件も同じ種類の指定子だけを与える
			const Items = {type: "REPEAT", content: {type: "CHOICE", members: [Head, ...Blocks.map(Branch)]}};
			const Leading = Branches(Branch, () => [Items], -1);
			Grammar.rules[Modifier(Kind).content.name] = {type: "SEQ", members: [Leading, Rule]};
			Grammar.rules._top_level_item.members.push(Modifier(Kind));
			for(const List of ["_block_item", Copied("_block_item")]) {
				const Block = Grammar.rules[List];
				Block.members = Block.members.filter(Item => Item.name !== Kind);
			}
		}
	}
	const Modified = [
		"_empty_declaration",
		"_old_style_function_definition",
		"_untyped_function_definition",
		"constructor_or_destructor_declaration",
		"constructor_or_destructor_definition",
		"declaration",
		"field_declaration",
		"function_definition",
		"inline_method_definition",
		"operator_cast_declaration",
		"operator_cast_definition",
		"template_declaration",
		"template_instantiation"
	];
	const Declarations = Grammar.rules.template_declaration?.members.at(-1);
	const Lists =
	["_block_item", "_field_declaration_list_item", "_top_level_item", Copied("_block_item")].map(Name => Grammar.rules[Name]);
	if(Declarations) {
		Lists.push(Declarations);
		// 基底毎にアクセス指定子と virtual の組を選ぶ
		const Bases = Grammar.rules.base_class_clause.members[1].members, Modifiers = Bases[0].members[1];
		AssertGrammarShape(Modifiers, Optional({type: "CHOICE"}), "base_class_clause");
		const Modifier = Shared("conditional_modifiers", "base");
		Grammar.rules[Modifier.content.name] = Modifiers.members[0];
		// 基底のアクセス指定子は，本体のアクセスセクションの見出を作らない
		Copy(Modifier.content.name, {access_specifier: Grammar.rules.access_specifier}, Modifier.content.name);
		const Choices = [Modifier];
		const Access = Branches(Name => Shared(Name, "base"), () => [Optional({type: "CHOICE", members: Choices})]);
		Choices.push(Access);
		// アクセス指定子と virtual は何方の順でも，片方だけを枝へ置ける
		const Pairs = Modifiers.members[0].members.slice(1).map(
			({members: [First, Second]}) => (
				{
					type: "SEQ",
					members: [{type: "CHOICE", members: [First, Access]}, Optional({type: "CHOICE", members: [Second.members[0], Access]})]
				}
			)
		);
		for(const Base of [Bases[0], Bases[1].content.members[1]]) {
			AssertGrammarShape(Base.members[1], Modifiers, "base_class_clause.modifiers");
			Base.members[1] = Optional({type: "CHOICE", members: Pairs});
		}
	}
	for(const List of Lists) {
		List.members.push(
			...Flatten(List).flatMap(
				Item => {
					const Kind = Item.name ?? Item.content?.name;
					// 指定子の枝を付けない構文の返戻
					if(!Modified.includes(Kind)) return [];
					const Reference = {...Modifier(Kind), value: Kind === "_empty_declaration" ? "declaration" : Item.value ?? Kind};
					Grammar.rules[Reference.content.name] ??= {type: "SEQ", members: [Specifiers, Grammar.rules[Kind]]};
					// 指定子の枝を前に持つ形の返戻
					return [Reference];
				}
			)
		);
	}
	// エクスポートする１宣言と宣言の並びを区別し，波括弧を複合文として読まない
	if(Grammar.rules.export_declaration) {
		const Export = Grammar.rules.export_declaration.content.members[1];
		AssertGrammarShape(
			Export,
			{type: "CHOICE", members: [{name: "_block_item"}, {name: "declaration_list"}, {name: "import_declaration"}]},
			"export_declaration"
		);
		const Local = [
			"_top_level_statement",
			"export_declaration",
			"global_module_fragment_declaration",
			"module_declaration",
			"private_module_fragment_declaration"
		];
		Export.members = [Export.members[1], ...Grammar.rules._top_level_item.members.filter(Item => !Local.includes(Item.name))];
	}
	// 文頭で識別子を読める状態にだけ文の予約語を適用する
	Grammar.rules._label_name = {type: "RESERVED", context_name: "statement", content: Grammar.rules._label_name};
	// 本体の後に条件が続く文は，其の条件の前で枝を閉じる
	const LoopBody = Grammar.rules.do_statement.members[1];
	AssertGrammarShape(LoopBody, {type: "FIELD", name: "body", content: {name: "_single_statement"}}, "do_statement");
	LoopBody.content = {type: "CHOICE", members: [LoopBody.content, {type: "SEQ", members: [Host, Tail]}]};
	// 文の並びの中の条件付前処理の，元の参照
	const Plain = Grammar.rules._block_item.members.filter(Member => Blocks.includes(Member.name ?? Member.content?.name));
	if(Plain.length != Blocks.length) throw new Error("Grammar shape mismatch at _block_item: detached branch");
	for(const Name of ["_block_item", Copied("_block_item")]) {
		Grammar.rules[Name].members.push(
			Control,
			// 枝の中の `if` に続く，条件付前処理の後の `else` の節
			{type: "SEQ", members: [{type: "CHOICE", members: Plain}, Refer("else_clause")]},
			{
				type: "PREC_RIGHT",
				value: 1,
				content: {type: "SEQ", members: [{type: "CHOICE", members: [Host, {type: "SYMBOL", name: "case_statement"}]}, Tail]}
			}
		);
	}
	// 終了
	return;
}

/**
 * 関数の宣言子と，其れを内側に持つポインター・参照・配列・括弧の宣言子 (`f(void)`, `*f(void)`, `(*f(void))[3]`, `(&f())[3]`) だけを選ぶ規則を作る
 * 関数の宣言子の内側の宣言子は元の規則の儘とし，名前の宣言子の還元を元の宣言と分けない（エラーの回復を含む元の木を保つ為）
 * 関数の宣言子の内側の派生が関数でない物 (`(*fp)(int)`) は，C・C++ の構文が関数の定義の宣言子に許す形と同じく受理し，関数の型の制約は構文の外とする
 * コピーした規則は名前付の規則とし，別名で元の名前へ戻す（隠れた規則のフィールドは外側の構文のフィールドとして読まれる為）
 * 宣言子の文法の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @param {string} Name 宣言子の選択規則の名前
 * @return {object} 作成した規則への参照
 * @throws {Error} 宣言子の再帰の形が想定と異なる場合
 */
export function RestrictFunctionDeclarator(Grammar, Name) {
	// 制限した規則の名前
	const RestrictedName = `${Name}_of_function`;
	// 作成済の規則の返戻
	if(Grammar.rules[RestrictedName]) return {type: "SYMBOL", name: RestrictedName};
	// 制限した規則の選択肢と未走査の規則
	const Members = [], Pending = [Grammar.rules[Name]];
	Grammar.rules[RestrictedName] = {type: "CHOICE", members: Members};
	// 関数の宣言子の後の `[` と括弧の閉じの先読みでは，元の宣言子と制限した宣言子の何方に還元するかが決まらない
	Grammar.conflicts.push([Name, RestrictedName]);
	while(Pending.length) {
		const Part = Pending.pop(), Kind = Part.type === "ALIAS" ? Part.value : Part.name;
		if(Part.type === "CHOICE") Pending.push(...Part.members);
		else if(Kind === "function_declarator") Members.push(Part);
		else if(["array_declarator", "parenthesized_declarator", "pointer_declarator", "reference_declarator"].includes(Kind)) {
			// コピーの内側の宣言子の，同じ制限の規則への差替
			const Target = Part.type === "ALIAS" ? Part.content.name : Part.name, Copy = structuredClone(Grammar.rules[Target]);
			const Inner = [Copy];
			let Count = 0;
			while(Inner.length) {
				const Piece = Inner.pop();
				if(Piece === null || typeof Piece !== "object") continue;
				if(Piece.type === "SYMBOL" && Piece.name === Name) {
					Piece.name = RestrictedName;
					++Count;
				} else Inner.push(...Object.values(Piece));
			}
			if(Count != 1) throw new Error(`Grammar shape mismatch at ${Target}: inner declarator count ${Count}`);
			Grammar.rules[`${Target}_of_function`] = Copy;
			Members.push({type: "ALIAS", content: {type: "SYMBOL", name: `${Target}_of_function`}, named: true, value: Kind});
		}
	}
	if(!Members.some(Member => (Member.value ?? Member.name) === "function_declarator")) {
		throw new Error(`Grammar shape mismatch at ${Name}: no function declarator`);
	}
	// 作成した規則の返戻
	return {type: "SYMBOL", name: RestrictedName};
}

/**
 * 関数の宣言子で終わる定義の本体の位置に，各枝が宣言子の後の部分又は宣言を終える `;` で始まる条件付前処理 (`int f(void)⏎#if A⏎{ … }⏎#else⏎;⏎#endif`) を加える
 * 本体又は既定・削除の節を持つ枝が在れば定義，無ければ宣言として読む（宣言の公開名は `Declarations` で与え，与えない定義は宣言の形を持たない）
 * 各枝の先頭の後には元の条件付前処理の枝と同じ項目を置き，先頭の代わりに同じ形の条件付前処理をネストして置ける
 * 指示の名前の後の行の残りは枝に含めず，宣言子の後のマクロの呼出を行の残りと読むエラーの回復を作らない
 * 宣言子を関数の宣言子と其れを内側に持つ宣言子に限り，変数の宣言の後の条件付前処理を本体の開始と読む状態を作らない
 * 文法の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @param {string[]} Definitions 本体のフィールドを持つ定義の規則の名前
 * @param {object} Declarations 定義の規則の名前毎の，宣言として読む形の公開名
 * @param {object} Heads 枝の先頭の指定（`Definition`: 定義に為る先頭の並び（無ければ各定義の本体），`Declaration`: 宣言を終える `;` と純粋仮想の節に加える先頭，`Prefix`: 先頭の前に置ける指定）
 * @throws {Error} 条件付前処理・宣言子・本体のフィールドの形が想定と異なる場合
 */
export function ExtendPreprocFunctionBodies(Grammar, Definitions, Declarations = {}, Heads = {}) {
	// 作成した規則の名前
	const Created = new Set;
	// 規則が本体のフィールドを含むかの判定
	const HasBody = Part => Part !== null && typeof Part === "object" &&
	(Part.type === "FIELD" && Part.name === "body" || Object.values(Part).some(HasBody));
	// 枝の先頭の中の本体のフィールドの除去（本体の位置の条件付前処理の子とする）
	const Unwrap = Part => Part.type === "FIELD" && Part.name === "body" ?
	Unwrap(Part.content) :
	Part.type === "SEQ" ? {...Part, members: Part.members.map(Unwrap)} : Part;
	// 作成した規則の登録
	const Define = (Name, Rule) => {
		Grammar.rules[Name] = Rule;
		Created.add(Name);
	};
	// 枝の先頭の後の項目の並び（各コピーで共有し，定義と宣言の読みを項目の還元で分けない）
	const Items = "_preproc_function_branch_items";
	const ItemList = Grammar.rules.preproc_else.content.members.find(Member => Member.type === "REPEAT");
	Define(Items, {type: "REPEAT1", content: ItemList.content});
	// 枝の先頭の並び毎の，定義を含む条件付前処理と宣言だけの条件付前処理のコピーの別名
	const BranchSets = new Map;
	// 枝の先頭の並びに対するコピーの作成（同じ並びには作成済のコピーを使う）
	const PrepareBranches = (Definition, DefinitionHeads, DeclarationHeads) => {
		const Key = JSON.stringify([DefinitionHeads, DeclarationHeads]);
		// 作成済のコピーの返戻
		if(BranchSets.has(Key)) return BranchSets.get(Key);
		const Suffix = `_in_${Definition.replace(/^_+/, "")}`;
		// 状態毎のコピーを元の名前で読む別名
		const Alias =
		(Name, State) => ({type: "ALIAS", content: {type: "SYMBOL", name: `${Name}${Suffix}_${State}`}, named: true, value: Name});
		// 枝の先頭にネストして置く条件付前処理
		const Nested = State => [Alias("preproc_if", State), Alias("preproc_ifdef", State)];
		// 状態毎の枝の先頭の選択肢
		const Head =
		State => ({type: "CHOICE", members: [...State === "definition" ? DefinitionHeads : DeclarationHeads, ...Nested(State)]});
		const Rest = {type: "CHOICE", members: [{type: "SYMBOL", name: Items}, {type: "BLANK"}]};
		const Result = {Definition: Nested("definition"), Declaration: Nested("declaration")};
		BranchSets.set(Key, Result);
		// 条件付前処理の各規則のコピーの，枝の項目の並びの先頭への本体の要求
		for(const Name of ["preproc_if", "preproc_ifdef", "preproc_else", "preproc_elif", "preproc_elifdef"]) {
			AssertGrammarShape(Grammar.rules[Name], {type: "PREC", value: 0, content: {type: "SEQ"}}, Name);
			const Members = Grammar.rules[Name].content.members, Index = Members.findIndex(Member => Member.type === "REPEAT");
			const Alternative = Members.findIndex(Member => Member.type === "FIELD" && Member.name === "alternative");
			if(Index < 0) throw new Error(`Grammar shape mismatch at ${Name}: no item list`);
			if(Alternative > -1 && Alternative != Index + 1) throw new Error(`Grammar shape mismatch at ${Name}: alternative position`);
			let Following = [];
			if(Alternative > -1) {
				AssertGrammarShape(
					Members[Alternative],
					{type: "FIELD", content: {type: "CHOICE", members: [{type: "CHOICE"}, {type: "BLANK"}]}},
					`${Name}.alternative`
				);
				Following = Members[Alternative].content.members[0].members.map(Member => Member.name);
			}
			// 後続の枝の状態の並びを選べる代替のフィールド
			const Tail = (States, IsOptional) => {
				const Field = {
					type: "FIELD",
					name: "alternative",
					content: {type: "CHOICE", members: Following.flatMap(Next => States.map(State => Alias(Next, State)))}
				};
				// 代替の返戻
				return IsOptional ? {type: "CHOICE", members: [Field, {type: "BLANK"}]} : Field;
			};
			const Forms = {
				declaration: [{type: "SEQ", members: [Head("declaration"), Rest, ...Following.length ? [Tail(["declaration"], true)] : []]}],
				definition: [
					{type: "SEQ", members: [Head("definition"), Rest, ...Following.length ? [Tail(["definition", "declaration"], true)] : []]},
					...Following.length ? [{type: "SEQ", members: [Head("declaration"), Rest, Tail(["definition"], false)]}] : []
				]
			};
			for(const State of ["definition", "declaration"]) {
				const Rule = structuredClone(Grammar.rules[Name]);
				Rule.content.members.splice(Index, Following.length ? 2 : 1, {type: "CHOICE", members: Forms[State]});
				if(Rule.content.members[1].name === "name") {
					Rule.content.members = Rule.content.members.filter(Member => Member.name !== LineRestName);
				}
				Define(`${Name}${Suffix}_${State}`, Rule);
			}
		}
		// 作成したコピーの返戻
		return Result;
	};
	// 先頭の前の指定の付加
	const Prefixed =
	Part => Heads.Prefix ? {type: "SEQ", members: [{type: "CHOICE", members: [Heads.Prefix, {type: "BLANK"}]}, Part]} : Part;
	// 宣言子の後の部分を条件付前処理に，宣言子の並びを関数の宣言子に限った定義と宣言のコピーを作る
	const Twins = [];
	for(const Name of Definitions) {
		const Original = Grammar.rules[Name], Copy = structuredClone(Original);
		AssertGrammarShape(Copy, {type: "SEQ"}, Name);
		const Tails = Copy.members.filter(HasBody);
		if(Tails.length != 1) throw new Error(`Grammar shape mismatch at ${Name}: body count ${Tails.length}`);
		const [Tail] = Tails, Own = Tail.type === "CHOICE" ? Tail.members.map(Unwrap) : [Unwrap(Tail)];
		// 純粋仮想の節かの判定
		const IsPure = Part => Part.type === "SYMBOL" && Part.name === "pure_virtual_clause";
		const DefinitionHeads = (Heads.Definition ?? Own.filter(Part => !IsPure(Part))).map(Prefixed);
		const DeclarationHeads = [{type: "STRING", value: ";"}, ...Own.filter(IsPure)].map(Prefixed);
		DeclarationHeads.push(...Heads.Declaration ?? []);
		const Branches = PrepareBranches(Name, DefinitionHeads, DeclarationHeads), Position = Copy.members.indexOf(Tail);
		Copy.members[Position] = {type: "FIELD", name: "body", content: {type: "CHOICE", members: Branches.Definition}};
		for(const [Index, Part] of Copy.members.entries()) {
			if(
				Part.type === "FIELD" && Part.name === "declarator" && Part.content.type === "SYMBOL" &&
				Grammar.rules[Part.content.name]?.type === "CHOICE"
			) Copy.members[Index] = {...Part, content: RestrictFunctionDeclarator(Grammar, Part.content.name)};
		}
		if(Declarations[Name]) {
			const Declaration = structuredClone(Copy);
			Declaration.members[Position] = {type: "FIELD", name: "body", content: {type: "CHOICE", members: Branches.Declaration}};
			Define(`${Name}_conditional_declaration`, Declaration);
			Twins.push([Name, `${Name}_conditional_declaration`, Declarations[Name]]);
		}
		Grammar.rules[Name] = {type: "CHOICE", members: [Original, Copy]};
	}
	// 定義を置ける各位置への，宣言だけの形の追加
	for(const [RuleName, Rule] of Object.entries(Grammar.rules)) {
		if(Created.has(RuleName) || Definitions.includes(RuleName)) continue;
		const Pending = [Rule];
		while(Pending.length) {
			const Part = Pending.pop();
			if(Part === null || typeof Part !== "object") continue;
			if(Part.type === "CHOICE") {
				for(const [Name, Twin, Visible] of Twins) {
					if(
						Part.members.some(
							Member => Member.type === "SYMBOL" && Member.name === Name || Member.type === "ALIAS" && Member.content.name === Name
						)
					) Part.members.push({type: "ALIAS", content: {type: "SYMBOL", name: Twin}, named: true, value: Visible});
				}
			}
			if(Part.content) Pending.push(Part.content);
			if(Part.members) Pending.push(...Part.members);
		}
	}
	// 終了
	return;
}

/**
 * GNU の名前付の可変長マクロの仮引数を，最後の名前と省略記号として読む
 * 文法の規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} マクロの仮引数の並びが想定した形と異なる場合
 */
export function ExtendNamedVariadicParameters(Grammar) {
	// 元の仮引数の並びと同じ開始・終了トークンの使用
	AssertGrammarShape(
		Grammar.rules.preproc_params,
		{
			type: "SEQ",
			members: [{type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "("}}, {type: "CHOICE"}, {type: "STRING", value: ")"}]
		},
		"preproc_params"
	);
	const Original = Grammar.rules.preproc_params;
	Grammar.rules.preproc_params = {
		type: "CHOICE",
		members: [
			Original,
			{
				type: "SEQ",
				members: [
					Original.members[0],
					{type: "REPEAT", content: {type: "SEQ", members: [{type: "SYMBOL", name: "identifier"}, {type: "STRING", value: ","}]}},
					{type: "SYMBOL", name: "identifier"},
					{type: "STRING", value: "..."},
					Original.members[2]
				]
			}
		]
	};
	Grammar.conflicts.push(["preproc_params"]);
	// 終了
	return;
}

/**
 * GNU の型修飾子の別綴を，標準の綴りと同じ型修飾子へ読む
 * 文法の規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 型修飾子の文法が想定した形と異なる場合
 */
export function ExtendAlternateTypeQualifiers(Grammar) {
	// キーワードの別綴の追加
	AssertGrammarShape(Grammar.rules.type_qualifier, {type: "CHOICE"}, "type_qualifier");
	Grammar.rules.type_qualifier.members.push(
		...["__const", "__const__", "__volatile", "__volatile__"].map(Value => ({type: "STRING", value: Value}))
	);
	// 終了
	return;
}

/**
 * 基本型と複素数・虚数の指定を，既存の型指定子へ読む
 * 文法の規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @param {string[]} Keywords 言語が受理する複素数・虚数の指定子
 * @throws {Error} 基本型又は大きさ付の型指定子が想定した形と異なる場合
 */
export function ExtendComplexTypeSpecifiers(Grammar, Keywords) {
	// 浮動小数点の基本型の綴りを別のトークンへ分け，基本型を読む全ての位置で同じ `primitive_type` として読む
	const Primitive = Grammar.rules.primitive_type;
	AssertGrammarShape(Primitive, {type: "TOKEN", content: {type: "CHOICE"}}, "grammar.rules.primitive_type");
	const FloatingNames = ["double", "float"];
	const OtherPrimitives = Primitive.content.members.filter(Member => !FloatingNames.includes(Member.value));
	if(OtherPrimitives.length + FloatingNames.length != Primitive.content.members.length) {
		throw new Error("Grammar shape mismatch at primitive_type: no double or float");
	}
	Primitive.content.members = OtherPrimitives;
	const [DoubleType, FloatType] =
	FloatingNames.map(Value => ({type: "ALIAS", named: true, value: "primitive_type", content: {type: "STRING", value: Value}}));
	const PrimitiveUses = [], PendingRules = [Grammar.rules];
	while(PendingRules.length) {
		const Node = PendingRules.pop();
		if(Node === null || typeof Node !== "object") continue;
		if(Node.type === "SYMBOL" && Node.name === "primitive_type") PrimitiveUses.push(Node);
		else PendingRules.push(...Object.values(Node));
	}
	for(const Use of PrimitiveUses) {
		delete Use.name;
		Object.assign(Use, {type: "CHOICE", members: [{type: "SYMBOL", name: "primitive_type"}, DoubleType, FloatType]});
	}
	// 整数の複素数を含め，基本型と複素数・虚数の指定子を任意の順で読む
	const Words = Keywords.map(Value => ({type: "STRING", value: Value}));
	const ImaginaryWord = Words.length == 1 ? Words[0] : {type: "CHOICE", members: Words};
	const LongWord = {type: "STRING", value: "long"};
	const BaseField = {
		type: "FIELD",
		name: "type",
		content: {type: "CHOICE", members: [{type: "SYMBOL", name: "primitive_type"}, DoubleType, FloatType]}
	};
	const DoubleField = {type: "FIELD", name: "type", content: DoubleType};
	AssertGrammarShape(
		Grammar.rules.sized_type_specifier,
		{type: "CHOICE", members: [{type: "SEQ"}, {type: "SEQ"}]},
		"sized_type_specifier"
	);
	Grammar.rules.sized_type_specifier.members.push(
		...[
			[ImaginaryWord, BaseField],
			[BaseField, ImaginaryWord],
			[LongWord, DoubleField, ImaginaryWord],
			[LongWord, ImaginaryWord, DoubleField],
			[DoubleField, LongWord, ImaginaryWord],
			[DoubleField, ImaginaryWord, LongWord],
			[ImaginaryWord, LongWord, DoubleField],
			[ImaginaryWord, DoubleField, LongWord]
		].map(Members => ({type: "SEQ", members: Members}))
	);
	// 終了
	return;
}

/**
 * GNU の `case` の範囲の両端を値のフィールドで読む
 * O(1)
 * @param {object} Grammar 編集する文法
 */
export function ExtendCaseRanges(Grammar) {
	const Cases = Grammar.rules.case_statement.content.members[0].members, [Keyword, Value] = Cases[0].members;
	Cases.push({type: "SEQ", members: [Keyword, Value, {type: "STRING", value: "..."}, Value]});
	// 終了
	return;
}

/**
 * GNU の計算した `goto` の `*` と式を，間接参照と同じ前置演算子の式として読む
 * `*` は後の式の全体に掛かる為，間接参照の被演算子の優先順位は適用しない
 * O(1)
 * @param {object} Grammar 編集する文法
 * @throws {Error} `goto` の文又は間接参照の式が想定した形と異なる場合
 */
export function ExtendComputedGoto(Grammar) {
	// 元のジャンプ先と，間接参照の式のフィールドの照合
	const Label = {type: "FIELD", name: "label", content: {type: "SYMBOL", name: "_statement_identifier"}};
	AssertGrammarShape(
		Grammar.rules.goto_statement,
		{type: "SEQ", members: [{type: "STRING", value: "goto"}, Label, {type: "STRING", value: ";"}]},
		"goto_statement"
	);
	AssertGrammarShape(
		Grammar.rules.pointer_expression.content,
		{type: "SEQ", members: [{type: "FIELD", name: "operator"}, {type: "FIELD", name: "argument"}]},
		"pointer_expression"
	);
	const [Operator, Argument] = Grammar.rules.pointer_expression.content.members;
	Grammar.rules._computed_label = {type: "SEQ", members: [{...Operator, content: {type: "STRING", value: "*"}}, Argument]};
	Grammar.rules.goto_statement.members[1] = {
		type: "CHOICE",
		members: [Label, {type: "ALIAS", named: true, value: "pointer_expression", content: {type: "SYMBOL", name: "_computed_label"}}]
	};
	// 終了
	return;
}

/**
 * GNU のラベルの値 (`&&name`) を，`&&` を１つのトークンの儘，前置演算子の式として読む
 * 論理積 (`(a) && b`) 又は右辺値参照の宣言子にも読める形は，元の文法の読みを採る
 * O(1)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 間接参照の式が想定した形と異なる場合
 */
export function ExtendLabelValues(Grammar) {
	// 元の前置演算子の式の照合
	const Pointer = Grammar.rules.pointer_expression;
	AssertGrammarShape(
		Pointer,
		{type: "PREC_LEFT", content: {type: "SEQ", members: [{type: "FIELD", name: "operator"}, {type: "FIELD", name: "argument"}]}},
		"pointer_expression"
	);
	const [Operator, Argument] = Pointer.content.members;
	Grammar.rules.pointer_expression = {
		type: "CHOICE",
		members: [
			Pointer,
			{
				type: "PREC",
				value: -1,
				content: {
					type: "PREC_DYNAMIC",
					value: -1,
					content: {
						type: "SEQ",
						members:
						[{...Operator, content: {type: "STRING", value: "&&"}}, {...Argument, content: {type: "SYMBOL", name: "_statement_identifier"}}]
					}
				}
			}
		]
	};
	// 終了
	return;
}

/**
 * 初期化子を伴う宣言子に，通常の宣言子と同じ GNU の `asm` の名前と，其の後の属性を許す枝を加える
 * 初期化子を伴う宣言子の枝の数 N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 宣言又は初期化子を伴う宣言子が想定した形と異なる場合
 */
export function ExtendInitializedAsmLabels(Grammar) {
	// 通常の宣言子の規則と `asm` の名前の位置の照合
	const Declared = Grammar.rules.declaration.members[1].members[0].content.members[0];
	AssertGrammarShape(
		Declared,
		{
			type: "SEQ",
			members:
			[{type: "CHOICE"}, {type: "SYMBOL"}, {type: "CHOICE", members: [{type: "SYMBOL", name: "gnu_asm_expression"}, {type: "BLANK"}]}]
		},
		"declaration.declarator"
	);
	const Original = Grammar.rules.init_declarator, Branches = Original.type === "CHOICE" ? Original.members : [Original];
	for(const Branch of Branches) {
		AssertGrammarShape(
			Branch.members[0],
			{type: "FIELD", name: "declarator", content: {type: "SYMBOL", name: "_declarator"}},
			"init_declarator.declarator"
		);
	}
	// 名前の後の属性は，元の枝の初期化子の前に置く
	const Labels = [Declared.members[2].members[0], {type: "REPEAT", content: {type: "SYMBOL", name: "attribute_specifier"}}];
	Grammar.rules.init_declarator = {
		type: "CHOICE",
		members: [
			...Branches,
			...Branches.map(
				Branch =>
				({type: "SEQ", members: [{...Branch.members[0], content: Declared.members[1]}, ...Labels, ...Branch.members.slice(1)]})
			)
		]
	};
	// 終了
	return;
}

/**
 * `sizeof` の後の `( 型名 )` を，型変換の始まりでなく被演算子の全体として読む（C11 6.5.3, 6.5.3.4, [expr.sizeof]）
 * 型変換の式は `sizeof` の被演算子に為らない為，続く符号付の数は `sizeof` の式の後の加減算と読む（`sizeof(int)-1`）
 * 型名の後の波括弧は，元と同じく複合リテラルを被演算子とする
 * 照合する規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} `sizeof` の式又は複合リテラルの文法が想定した形と異なる場合
 */
export function ExtendSizeofTypes(Grammar) {
	// 型名を被演算子とする枝の取得
	const Type = {type: "FIELD", name: "type", content: {type: "SYMBOL", name: "type_descriptor"}};
	const Shape = {type: "SEQ", members: [{type: "STRING", value: "("}, Type, {type: "STRING", value: ")"}]}, Operands = [];
	const Pending = [Grammar.rules.sizeof_expression];
	while(Pending.length) {
		const Part = Pending.pop();
		if(Part.type === "CHOICE" && Part.members.some(Member => JSON.stringify(Member) === JSON.stringify(Shape))) Operands.push(Part);
		if(Part.content) Pending.push(Part.content);
		if(Part.members) Pending.push(...Part.members);
	}
	if(Operands.length != 1) throw new Error("Grammar shape mismatch at sizeof_expression: no type operand");
	const Literal = Grammar.rules.compound_literal_expression;
	const Initializer = (Literal.type === "CHOICE" ? Literal.members[0] : Literal).members[3];
	AssertGrammarShape(
		Initializer,
		{type: "FIELD", name: "value", content: {type: "SYMBOL", name: "initializer_list"}},
		"compound_literal_expression.value"
	);
	// 閉括弧の前で被演算子の型名を確定し，型変換の読みと分ける
	Grammar.rules._sizeof_type = {type: "PREC", value: 13, content: Type.content};
	const Operand =
	{...Shape, members: [Shape.members[0], {...Type, content: {type: "SYMBOL", name: "_sizeof_type"}}, Shape.members[2]]};
	Grammar.rules._sizeof_literal = {type: "SEQ", members: [...Operand.members, Initializer]};
	const [Alternatives] = Operands;
	Alternatives.members[Alternatives.members.findIndex(Member => JSON.stringify(Member) === JSON.stringify(Shape))] = Operand;
	Alternatives.members.push(
		{
			type: "FIELD",
			name: "value",
			content: {type: "ALIAS", named: true, value: "compound_literal_expression", content: {type: "SYMBOL", name: "_sizeof_literal"}}
		}
	);
	// 終了
	return;
}

/**
 * 関数形式のマクロの実引数に，式と読めない型名（`va_arg(list, const char *)`, `va_arg(list, Alpha *)`）と指示付初期化子を加える
 * 名前１つの型は式と同じ綴りの為，後にポインターの宣言子だけを許し，並びの区切・閉じ迄に被演算子の無い形を型と読む
 * 型を始める語だけの実引数は，元の文法と同じく名前として読み，仮引数とも読める語（C++ の `Alpha beta(unsigned)`）は仮引数とする
 * C++ の元の文法は，式の位置で型の語をキーワードと読まず，語を式の名前（`unsigned(alpha)`, `__attribute__((const))`）・複合リテラルの型の名前 (`unsigned{ alpha }`) と読む為，語を其れ等にも置く
 * 実引数の並びを仮引数の並びとも読める宣言では，宣言の読みを優先する
 * 文法の規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @param {boolean} HasDeclarations 語で始まる型の後に，関数・配列の宣言子と，名前を持つ宣言も許すか（許さない場合はポインター・参照だけとする）
 * @param {string[]} References ポインターの宣言子の後に置ける参照の記号
 * @throws {Error} 呼出・実引数・型の文法が想定した形と異なる場合
 */
export function ExtendTypeArguments(Grammar, HasDeclarations, References) {
	// 名前で始まる型と，語で始まる型の分離
	const Qualifiers = {type: "REPEAT", content: {type: "SYMBOL", name: "type_qualifier"}};
	const Headed = new Set(
		[
			"_atomic_type_specifier",
			"class_specifier",
			"enum_specifier",
			"primitive_type",
			"sized_type_specifier",
			"struct_specifier",
			"union_specifier"
		]
	);
	AssertGrammarShape(Grammar.rules.type_specifier, {type: "CHOICE"}, "type_specifier");
	const Flatten = Part => Part.type === "CHOICE" ? Part.members.flatMap(Flatten) : [Part];
	const Worded = {
		type: "CHOICE",
		members: Flatten(Grammar.rules.type_specifier).filter(Part => Headed.has(Part.content?.name ?? Part.value ?? Part.name))
	};
	// 型を始める語の収集（省略出来る先頭の部品の後の部品も，型を始める）
	const CollectWords = Pending => {
		const Words = new Map, Seen = new Set;
		while(Pending.length) {
			const Part = Pending.pop();
			if(Part.type === "SYMBOL" && Part.name === "primitive_type") Words.set(Part.name, Part);
			else if(Part.type === "STRING" && /^\w+$/.test(Part.value)) Words.set(Part.value, Part);
			else if(Part.type === "SYMBOL" && !Seen.has(Part.name) && Grammar.rules[Part.name]) {
				Seen.add(Part.name);
				Pending.push(Grammar.rules[Part.name]);
			} else if(Part.type === "SEQ") for(const Member of Part.members) {
				Pending.push(Member);
				if(Member.type !== "REPEAT" && !(Member.type === "CHOICE" && Member.members.some(Item => Item.type === "BLANK"))) break;
			} else if(Part.type === "CHOICE") Pending.push(...Part.members);
			else if(Part.content) Pending.push(Part.content);
		}
		// 収集した語の返戻
		return Words;
	};
	const Words = CollectWords([Worded, Grammar.rules.type_qualifier]);
	// 括弧の宣言子を持つ宣言（`Alpha (*beta)(int);`, 入れ子の `Alpha (*beta)(Gamma (*delta)(int));`）とも読める式は，言語の規則の通り宣言とする ([stmt.ambig])
	const WordPriority = Grammar.rules.parenthesized_declarator.value * 10;
	const NameOf = Members => ({type: "ALIAS", named: true, value: "identifier", content: {type: "CHOICE", members: Members}});
	const WordOf =
	(Value, Members) => ({type: "PREC_DYNAMIC", value: Value, content: {type: "PREC", value: 1, content: NameOf(Members)}});
	Grammar.rules._type_word = WordOf(HasDeclarations ? 0 : WordPriority, [...Words.values()]);
	// 式の被演算子を持たないポインターの宣言子
	const Optional = Member => ({type: "CHOICE", members: [Member, {type: "BLANK"}]});
	const Pointer =
	{type: "ALIAS", named: true, value: "abstract_pointer_declarator", content: {type: "SYMBOL", name: "_argument_pointer"}};
	const Reference = {
		type: "ALIAS",
		named: true,
		value: "abstract_reference_declarator",
		content: {type: "CHOICE", members: References.map(Value => ({type: "STRING", value: Value}))}
	};
	const Tail = References.length ? {type: "CHOICE", members: [Pointer, Reference]} : Pointer;
	Grammar.rules._argument_pointer = {
		type: "SEQ",
		members: [{type: "STRING", value: "*"}, Qualifiers, {type: "FIELD", name: "declarator", content: Optional(Tail)}]
	};
	const Declarator =
	{type: "FIELD", name: "declarator", content: Optional(HasDeclarations ? {type: "SYMBOL", name: "_abstract_declarator"} : Tail)};
	const TypeField = Content => ({type: "FIELD", name: "type", content: Content});
	Grammar.rules._type_argument = {
		type: "PREC_DYNAMIC",
		value: HasDeclarations ? WordPriority : WordPriority * 2,
		content: {
			type: "CHOICE",
			members: [
				{type: "SEQ", members: [TypeField(Worded), Qualifiers, Declarator]},
				{
					type: "SEQ",
					members: [{...Qualifiers, type: "REPEAT1"}, TypeField({type: "SYMBOL", name: "type_specifier"}), Qualifiers, Declarator]
				},
				{type: "SEQ", members: [TypeField({type: "SYMBOL", name: "_argument_type_name"}), Qualifiers, {...Declarator, content: Tail}]}
			]
		}
	};
	// 元の文法が型の語を名前として読む時は，名前を持つ宣言（`alpha(int *beta)`）も乗算と読めて居た為，宣言として読む
	const Arguments = [{type: "ALIAS", named: true, value: "type_descriptor", content: {type: "SYMBOL", name: "_type_argument"}}];
	if(HasDeclarations) {
		const Named = {type: "FIELD", name: "declarator", content: {type: "SYMBOL", name: "_declarator"}};
		Grammar.rules._declaration_argument = {
			type: "PREC_DYNAMIC",
			value: Grammar.rules._type_argument.value * 2,
			content: {
				type: "CHOICE",
				members: Grammar.rules._type_argument.content.members.slice(0, 2).map(
					Part => ({...Part, members: [...Part.members.slice(0, -1), Named]})
				)
			}
		};
		Arguments.push(
			{type: "ALIAS", named: true, value: "parameter_declaration", content: {type: "SYMBOL", name: "_declaration_argument"}}
		);
	}
	// 優先度が同じ読みは，先に並行に保った物を採る為，型の名前の規則を式の規則の前へ置き，呼出と型変換の両方に読める式（`(alpha)(beta * count)`）の元の読みを変えない
	Grammar.rules = Object.fromEntries(
		Object.entries(Grammar.rules).flatMap(
			Entry => Entry[0] === "expression" ? [["_argument_type_name", {type: "SYMBOL", name: "_type_identifier"}], Entry] : [Entry]
		)
	);
	// 呼出の実引数の並びだけの，型名の追加
	const List = structuredClone(Grammar.rules.argument_list);
	AssertGrammarShape(
		List,
		{
			type: "SEQ",
			members: [
				{type: "STRING", value: "("},
				{
					type: "CHOICE",
					members: [{type: "SEQ", members: [{type: "CHOICE"}, {type: "REPEAT", content: {type: "SEQ"}}]}, {type: "BLANK"}]
				},
				{type: "STRING", value: ")"}
			]
		},
		"argument_list"
	);
	const Items = List.members[1].members[0].members;
	const Item = {type: "CHOICE", members: [...Items[0].members, {type: "SYMBOL", name: "_type_word"}, ...Arguments]};
	// 指示付初期化子は呼出の実引数の中でも同じ構文として読む
	Item.members.push({type: "SYMBOL", name: "initializer_pair"});
	// 複数のマクロの名前から始まる隣接文字列 (`alpha(BETA GAMMA "x")`)
	// 文の先頭では `型 名前` と始まりが重なる為，値を受ける位置で読む
	const Quoted = Flatten(Grammar.rules._string.content).filter(Part => Part.name !== "concatenated_string");
	// 文字列に密着する接尾辞も直前のリテラルの一部として読む
	if(Grammar.rules.literal_suffix) {
		Grammar.rules._suffixed_string =
		{type: "SEQ", members: [{type: "CHOICE", members: [...Quoted]}, {type: "SYMBOL", name: "literal_suffix"}]};
		Quoted.push({type: "ALIAS", named: true, value: "user_defined_literal", content: {type: "SYMBOL", name: "_suffixed_string"}});
	}
	const MacroName = {type: "SYMBOL", name: "identifier"};
	Grammar.rules._named_string = {
		type: "PREC_RIGHT",
		value: 0,
		content: {
			type: "SEQ",
			members: [
				{type: "SYMBOL", name: "_named_string_start"},
				MacroName,
				{type: "REPEAT1", content: MacroName},
				{type: "CHOICE", members: Quoted},
				{type: "REPEAT", content: {type: "CHOICE", members: [MacroName, ...Quoted]}}
			]
		}
	};
	const StringValue =
	{type: "ALIAS", named: true, value: "concatenated_string", content: {type: "SYMBOL", name: "_named_string"}};
	Item.members.push(StringValue);
	const Values = ["assignment_expression", "co_return_statement", "init_declarator", "return_statement"];
	// 直接初期化・リスト初期化・メンバの初期値・既定の実引数も値を受ける
	if(Grammar.rules.optional_parameter_declaration) {
		// 初期値と確定出来る時は，開き括弧を関数の宣言子へ渡す前に宣言子全体を閉じる
		const Start = {type: "SYMBOL", name: "_direct_initializer_start"}, Forms = Grammar.rules.init_declarator.members;
		const Direct = Forms.find(Branch => JSON.stringify(Branch.members[1]).includes("\"argument_list\""));
		AssertGrammarShape(
			Direct,
			{
				type: "SEQ",
				members: [
					{type: "FIELD", name: "declarator", content: {type: "SYMBOL", name: "_declarator"}},
					{type: "FIELD", name: "value", content: {type: "CHOICE"}}
				]
			},
			"init_declarator.direct"
		);
		const Initial = {type: "FIELD", name: "value", content: {type: "SYMBOL", name: "argument_list"}};
		const Kinds = Object.groupBy(
			Flatten(Grammar.rules._declarator),
			Part => ["pointer_declarator", "reference_declarator"].includes(Part.name) ? "Operator" : "Plain"
		);
		const Closed =
		Members => ({type: "SEQ", members: [{...Direct.members[0], content: {type: "CHOICE", members: Members}}, Start, Initial]});
		// 演算子で始まる宣言子は動的優先度１を相殺し，式としても完結する時は従来の式の読みを優先する
		Forms.push(Closed(Kinds.Plain), {type: "PREC_DYNAMIC", value: -2, content: Closed(Kinds.Operator)});
		Values.push("argument_list", "field_declaration", "initializer_list", "optional_parameter_declaration");
	}
	ExtendReferences(Grammar, Values.filter(Name => Grammar.rules[Name]), "expression", StringValue);
	Items[0] = Item;
	Items[1].content.members[1] = Item;
	Grammar.rules._call_argument_list = List;
	const Calls = Flatten(Grammar.rules.call_expression.content);
	const Call = Calls.map(Part => Part.type.startsWith("PREC") ? Part.content : Part).find(
		Part => Part.type === "SEQ" && Part.members[0].content?.name === "expression"
	);
	if(!Call) throw new Error("Grammar shape mismatch at call_expression: no expression callee");
	AssertGrammarShape(
		Call.members[1],
		{type: "FIELD", name: "arguments", content: {type: "SYMBOL", name: "argument_list"}},
		"call_expression.arguments"
	);
	if(!HasDeclarations) {
		// 型の語を名前とする式と，数値の型の語を型とする複合リテラル（基本型の語と `__extension__` は元の文法が式の始まりのキーワードと読み，型の指定子・配置の指定を始める語は後に括弧が続かない為，実引数の全体の時だけ名前とする）
		const Literals = Grammar.rules.compound_literal_expression.members;
		const Literal = Literals.find(Part => Part.members[0].name === "type");
		if(!Literal) throw new Error("Grammar shape mismatch at compound_literal_expression: no named type");
		const Heads =
		["alignas_qualifier", "class_specifier", "enum_specifier", "extension_expression", "struct_specifier", "union_specifier"];
		const Known = JSON.stringify([Literal.members[0], ...Heads.map(Name => Grammar.rules[Name])]);
		const IsKnown = Part => Known.includes(JSON.stringify(Part));
		const Kinds = Object.groupBy(Words.values(), Part => IsKnown(Part) ? "Known" : "Other");
		Grammar.rules._type_word = WordOf(WordPriority, Kinds.Known);
		Grammar.rules._word_expression = {type: "PREC_DYNAMIC", value: WordPriority, content: NameOf(Kinds.Other)};
		Grammar.rules._expression_not_binary.members.push({type: "SYMBOL", name: "_word_expression"});
		const Sized = [...CollectWords([Grammar.rules.sized_type_specifier]).values()].filter(Part => !IsKnown(Part));
		const Named = {type: "ALIAS", named: true, value: "type_identifier", content: {type: "CHOICE", members: Sized}};
		Literals.push(
			{
				type: "PREC_DYNAMIC",
				value: -1,
				content: {type: "SEQ", members: [{type: "FIELD", name: "type", content: Named}, Literal.members[1]]}
			}
		);
		// 括弧の宣言子の始まりでも型の語をキーワードと読み，語を名前とする宣言 (`alpha (unsigned(beta));`) の読みを，呼出の読みより先に採らない
		const Declarator = Grammar.rules.parenthesized_declarator;
		AssertGrammarShape(
			Declarator.content,
			{type: "SEQ", members: [{type: "STRING", value: "("}, {type: "CHOICE"}, {name: "_declarator"}, {type: "STRING", value: ")"}]},
			"parenthesized_declarator"
		);
		Declarator.content.members[2] =
		{type: "CHOICE", members: [Declarator.content.members[2], WordOf(Grammar.rules._type_argument.value * 2, [...Words.values()])]};
	}
	Call.members[1] = {
		...Call.members[1],
		content: {type: "ALIAS", named: true, value: "argument_list", content: {type: "SYMBOL", name: "_call_argument_list"}}
	};
	// 終了
	return;
}

/**
 * 値の先頭で名前の列を先読みし，文字列が続く時に幅０のトークンを返す外部スキャナーを生成する
 * 直接初期化の候補では，名前の後に仮引数の宣言に続けれない演算子が続く時も初期値と確定する
 * 最初の名前の前のコメントと行継続は通常の字句解析へ渡し，読み進める度の残りの再走査を避ける
 * 文法の大きさ N，固定の語の数 W に対して生成は O(N + W log W)，先読みは固定の文法で読んだ文字数に対し線形
 * @param {object} Grammar 語の定義を含む文法
 * @return {string} 外部スキャナーのソース
 */
export function NamedStringScanner(Grammar) {
	// 仮想関数の指定子とモジュール宣言だけで固定される語は，値の位置では識別子として読む
	const Rules = Grammar.rules;
	const Contextual = new Set(
		[
			Rules.global_module_fragment_declaration,
			Rules.import_declaration,
			Rules.module_declaration,
			Rules.private_module_fragment_declaration,
			Rules.virtual_specifier
		]
	);
	// 他の規則でも固定される語と予約語を長さ毎に集める
	const Words = new Set, Pending = [Grammar.reserved, ...Object.values(Rules).filter(Rule => !Contextual.has(Rule))];
	while(Pending.length) {
		const Part = Pending.pop();
		if(!Part || typeof Part !== "object") continue;
		if(Part.type === "STRING" && /^[A-Za-z_]\w*$/.test(Part.value)) Words.add(Part.value);
		else Pending.push(...Object.values(Part));
	}
	const Groups = Object.groupBy([...Words].sort(), Word => Word.length);
	const Cases = Object.entries(Groups).map(
		([Length, Group]) => {
			const Tests = Group.map(Word => `!memcmp(word, "${Word}", ${Length})`);
			// 同じ長さの語との比較の返戻
			return `        case ${Length}: if (${Tests.join(" || ")}) return false; break;`;
		}
	);
	// スキャナーの返戻
	return String.raw`
static bool scan_named_string_body(TSLexer *lexer, bool initializer) {
    unsigned names = 0;
    for (;;) {
        int32_t ch = lexer->lookahead;
        if (ch == '"') return names >= 2;
        if (initializer && names == 1 && (ch == '+' || ch == '-' || ch == '%' || ch == '|' || ch == '^' || ch == '?')) return true;
        if (iswspace(ch)) {
            lexer->advance(lexer, false);
        } else if (names && ch == '\\') {
            lexer->advance(lexer, false);
            if (lexer->lookahead == '\r') lexer->advance(lexer, false);
            if (lexer->lookahead != '\n') return false;
            lexer->advance(lexer, false);
        } else if (names && ch == '/') {
            lexer->advance(lexer, false);
            if (lexer->lookahead == '/') {
                while (!lexer->eof(lexer) && lexer->lookahead != '\n') lexer->advance(lexer, false);
            } else if (lexer->lookahead == '*') {
                lexer->advance(lexer, false);
                int32_t previous = 0;
                while (previous != '*' || lexer->lookahead != '/') {
                    if (lexer->eof(lexer)) return false;
                    previous = lexer->lookahead;
                    lexer->advance(lexer, false);
                }
                lexer->advance(lexer, false);
            } else return false;
        } else if (iswalpha(ch) || ch == '_' || ch == '$' || ch >= 128) {
            int32_t first = ch, second = 0, last = 0;
            char word[${Math.max(...Object.keys(Groups))}];
            size_t length = 0;
            do {
                if (length < sizeof word) word[length] = ch < 128 ? (char)ch : '?';
                last = ch;
                if (++length == 2) second = ch;
                lexer->advance(lexer, false);
                ch = lexer->lookahead;
            } while (iswalnum(ch) || ch == '_' || ch == '$' || ch >= 128);
            switch (length) {
${Cases.join("\n")}
            }
            if (ch == '"' && names == 1) {
                if (first == 'u' && second == '8' && (length == 2 || (length == 3 && last == 'R'))) return false;
                if ((first == 'L' || first == 'u' || first == 'U') && (length == 1 || (length == 2 && second == 'R'))) return false;
                if (first == 'R' && length == 1) return false;
            }
            ++names;
        } else return false;
    }
}

static bool scan_named_string(TSLexer *lexer) {
    lexer->mark_end(lexer);
    return scan_named_string_body(lexer, false);
}
`;
}
