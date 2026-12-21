import { AssertGrammarShape } from "./GrammarShape.mjs";

/**
 * C11 のメモリーの指定 `_Thread_local` を読む（C11 6.7.1）
 * 照合する規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} メモリーの指定の文法が想定した形と異なる場合
 */
export function ExtendThreadLocalSpecifier(Grammar) {
	// 元のメモリーの指定の照合
	AssertGrammarShape(Grammar.rules.storage_class_specifier, { type: "CHOICE" }, "storage_class_specifier");
	Grammar.rules.storage_class_specifier.members.push({ type: "STRING", value: "_Thread_local" });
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
	AssertGrammarShape(Grammar.rules.type_specifier, { type: "CHOICE" }, "type_specifier");
	AssertGrammarShape(
		Grammar.rules.macro_type_specifier,
		{
			type: "PREC_DYNAMIC",
			content: {
				type: "SEQ",
				members: [
					{ type: "FIELD", name: "name", content: { type: "SYMBOL", name: "identifier" } },
					{ type: "STRING", value: "(" },
					{ type: "FIELD", name: "type", content: { type: "SYMBOL", name: "type_descriptor" } },
					{ type: "STRING", value: ")" }
				]
			}
		},
		"macro_type_specifier"
	);
	if(!JSON.stringify(Grammar.rules.type_qualifier).includes(JSON.stringify({ type: "STRING", value: "_Atomic" }))) {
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
				{ ...Name, content: { type: "ALIAS", named: true, value: "identifier", content: { type: "STRING", value: "_Atomic" } } },
				Opening,
				Type,
				Closing
			]
		}
	};
	Grammar.rules.type_specifier.members.push(
		{ type: "ALIAS", named: true, value: "macro_type_specifier", content: { type: "SYMBOL", name: "_atomic_type_specifier" } }
	);
	// 終了
	return;
}

/**
 * フィールドの並びへ，宣言子を省いた幅指定の枝を加える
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
		{ type: "SEQ", members: [{ type: "STRING", value: ":" }, { type: "SYMBOL", name: "expression" }] },
		"grammar.rules.bitfield_clause"
	);
	AssertGrammarShape(List, { type: "SEQ", members: [{ type: "SEQ" }, { type: "REPEAT" }] }, "field list");
	const Item = List.members[0];
	AssertGrammarShape(
		Item,
		{
			type: "SEQ",
			members: [
				{ type: "FIELD", name: "declarator", content: { type: "SYMBOL", name: "_field_declarator" } },
				{ type: "CHOICE", members: [{}, { type: "BLANK" }] }
			]
		},
		"field item"
	);
	AssertGrammarShape(
		List.members[1],
		{ type: "REPEAT", content: { type: "SEQ", members: [{ type: "STRING", value: "," }, Item] } },
		"field continuation"
	);
	// 元の名前付の読みを優先し，無名の枝には必ず幅指定を要求する
	const Unnamed = { type: "FIELD", name: "declarator", content: { type: "SYMBOL", name: "bitfield_clause" } };
	const Alternatives = [Item, { type: "PREC_DYNAMIC", value: -1, content: Unnamed }];
	if(HasAttributes) {
		// 属性を宣言子の内側へ収め，分離しても共有指定へ移さない
		Grammar.rules._unnamed_bitfield_declarator =
		{ type: "SEQ", members: [{ type: "REPEAT1", content: { type: "SYMBOL", name: "attribute_declaration" } }, Unnamed] };
		Alternatives.push(
			{
				type: "FIELD",
				name: "declarator",
				content: {
					type: "ALIAS",
					content: { type: "SYMBOL", name: "_unnamed_bitfield_declarator" },
					named: true,
					value: "attributed_declarator"
				}
			}
		);
	}
	const Extended = { type: "CHOICE", members: Alternatives };
	List.members[0] = Extended;
	List.members[1].content.members[1] = Extended;
	// 終了
	return;
}

/**
 * 条件コンパイルの `#else`・`#endif` の行に続く余分なトークンを，同じ指示の行のトークンに含めて読む
 * 処理系は同じ論理行の余分なトークンを無視する為，後続のコードとして読まずに指示の行へ留める
 * 文法の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 指示の綴りの規則が１つも見付からない場合
 */
export function ExtendDirectiveTails(Grammar) {
	// 指示の名前の綴りと，同じ行のコメントの前で止まる余分なトークンの列
	const Tail = "([ \t]+([^ \t\r\n/]|/[^/*\r\n])+)*", Directives = new Map([["#[ \t]*else", "#else"], ["#[ \t]*endif", "#endif"]]);
	const Pending = [Grammar.rules];
	let Count = 0;
	while(Pending.length) {
		const Node = Pending.pop();
		if(Node === null || typeof Node !== "object") continue;
		if(Node.type === "ALIAS" && Node.content?.type === "PATTERN" && Directives.get(Node.content.value) === Node.value) {
			Node.content.value += Tail;
			++Count;
			continue;
		}
		Pending.push(...Object.values(Node));
	}
	if(!Count) throw new Error("Grammar shape mismatch at directive tails: no #else or #endif pattern");
	// 終了
	return;
}

/**
 * 条件付前処理の式の関数形式のマクロ・演算子の実引数に，文字列リテラル（`CHECK("alpha")`, `__has_include("alpha.h")` 等）を加える
 * 処理系の独自の演算子（`__has_include_next`・`__has_warning`）の実引数，実引数以外の位置の前処理式，山括弧のヘッダー名は元の読みを保つ
 * 照合する規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 前処理の呼出・定義済の判定・実引数の並びの形が異なる場合
 */
export function ExtendDirectiveStringArguments(Grammar) {
	// 元の呼出・定義済の判定・実引数の並びの照合
	const Identifier = { type: "SYMBOL", name: "identifier" };
	const ArgumentList =
	{ type: "ALIAS", content: { type: "SYMBOL", name: "preproc_argument_list" }, named: true, value: "argument_list" };
	AssertGrammarShape(
		Grammar.rules.preproc_call_expression,
		{
			type: "PREC",
			value: 15,
			content: {
				type: "SEQ",
				members: [{ type: "FIELD", name: "function", content: Identifier }, { type: "FIELD", name: "arguments", content: ArgumentList }]
			}
		},
		"preproc_call_expression"
	);
	AssertGrammarShape(Grammar.rules._preproc_expression, { type: "CHOICE" }, "_preproc_expression");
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
						members: [{ type: "STRING", value: "defined" }, { type: "STRING", value: "(" }, Identifier, { type: "STRING", value: ")" }]
					}
				},
				{ type: "SEQ", members: [{ type: "STRING", value: "defined" }, Identifier] }
			]
		},
		"preproc_defined"
	);
	AssertGrammarShape(
		Grammar.rules.preproc_argument_list,
		{
			type: "SEQ",
			members: [
				{ type: "STRING", value: "(" },
				{
					type: "CHOICE",
					members: [
						{
							type: "SEQ",
							members: [
								{ type: "SYMBOL", name: "_preproc_expression" },
								{
									type: "REPEAT",
									content: { type: "SEQ", members: [{ type: "STRING", value: "," }, { type: "SYMBOL", name: "_preproc_expression" }] }
								}
							]
						},
						{ type: "BLANK" }
					]
				},
				{ type: "STRING", value: ")" }
			]
		},
		"preproc_argument_list"
	);
	AssertGrammarShape(Grammar.rules.string_literal, { type: "SEQ" }, "string_literal");
	// 文字列を実引数に取る処理系の独自の演算子の綴りは，前処理式の中だけ元の名前と同じ `identifier` として読むキーワードにする
	const VendorOperator = {
		type: "ALIAS",
		content: { type: "CHOICE", members: ["__has_include_next", "__has_warning"].map(Value => ({ type: "STRING", value: Value })) },
		named: true,
		value: "identifier"
	};
	// 文字列を受け取る実引数の並びは元の並びの各実引数の位置だけを置き換え，処理系の独自の演算子の呼出は元の並びの儘にする
	const StringArguments = structuredClone(Grammar.rules.preproc_argument_list);
	const Items = StringArguments.members[1].members[0].members;
	Grammar.rules._preproc_argument =
	{ type: "CHOICE", members: [{ type: "SYMBOL", name: "_preproc_expression" }, { type: "SYMBOL", name: "string_literal" }] };
	Items[0] = { type: "SYMBOL", name: "_preproc_argument" };
	Items[1].content.members[1] = { type: "SYMBOL", name: "_preproc_argument" };
	Grammar.rules._preproc_string_argument_list = StringArguments;
	const StringArgumentList =
	{ type: "ALIAS", content: { type: "SYMBOL", name: "_preproc_string_argument_list" }, named: true, value: "argument_list" };
	Grammar.rules.preproc_call_expression.content = {
		type: "CHOICE",
		members: [[Identifier, StringArgumentList], [VendorOperator, ArgumentList]].map(
			([Name, List]) => (
				{
					type: "SEQ",
					members: [{ type: "FIELD", name: "function", content: Name }, { type: "FIELD", name: "arguments", content: List }]
				}
			)
		)
	};
	// 名前だけの前処理式と定義済の判定の名前にも，処理系の独自の演算子の綴りを元の名前と同じ `identifier` として読む
	const Names = { type: "CHOICE", members: [Identifier, VendorOperator] };
	Grammar.rules._preproc_expression.members[0] = Names;
	Grammar.rules.preproc_defined.members[0].content.members[2] = Names;
	Grammar.rules.preproc_defined.members[1].members[1] = Names;
	// 終了
	return;
}

/**
 * 型変換の被演算子を，元と同じ間接参照・アドレス・更新の構造で読む前置専用トークンを加える
 * マーカーは入力側で型の束縛を確定した記号だけに付け，投影時に元のトークンへ戻す
 * 照合する規則の大きさ N に対して O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} 元の演算子・被演算子・優先順位の形が異なる場合
 */
export function ExtendCastOperands(Grammar) {
	// 前置と後置の更新は別の枝として照合し，マーカーを前置だけへ追加
	const Argument = { type: "FIELD", name: "argument", content: { type: "SYMBOL", name: "expression" } };
	const Pointer = {
		type: "FIELD",
		name: "operator",
		content: { type: "CHOICE", members: [{ type: "STRING", value: "*" }, { type: "STRING", value: "&" }] }
	};
	const Update = {
		type: "FIELD",
		name: "operator",
		content: { type: "CHOICE", members: [{ type: "STRING", value: "--" }, { type: "STRING", value: "++" }] }
	};
	AssertGrammarShape(
		Grammar.rules.pointer_expression,
		{ type: "PREC_LEFT", value: 12, content: { type: "SEQ", members: [Pointer, Argument] } },
		"grammar.rules.pointer_expression"
	);
	AssertGrammarShape(
		Grammar.rules.update_expression,
		{
			type: "PREC_RIGHT",
			value: 14,
			content:
			{ type: "CHOICE", members: [{ type: "SEQ", members: [Update, Argument] }, { type: "SEQ", members: [Argument, Update] }] }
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
			Token => ({ type: "ALIAS", named: false, value: Token.value, content: { type: "STRING", value: "`" + Token.value } })
		);
		Operator.content.members.push(...Markers);
	}
	// 終了
	return;
}

/**
 * 制御本体と名前付ラベルの対象を１文に限定し，`case` の後へ外側の文を吸収しない文法へ拡張する
 * 文法の規則の大きさ N に対し O(N)
 * @param {object} Grammar 編集する文法
 * @throws {Error} `case` の本体が想定した文の並びと異なる場合
 */
export function ExtendControlLabels(Grammar) {
	// 通常の `switch` の節は文の並びを保ち，１文を要求する位置だけ別の入口を使う
	const SingleCase = structuredClone(Grammar.rules.case_statement);
	AssertGrammarShape(
		SingleCase,
		{ type: "PREC_RIGHT", content: { type: "SEQ", members: [{}, { type: "STRING", value: ":" }, { type: "REPEAT" }] } },
		"case_statement"
	);
	SingleCase.content.members[2] = { type: "SYMBOL", name: "_single_statement" };
	Grammar.rules._single_case_statement = SingleCase;
	Grammar.rules._single_statement = {
		type: "CHOICE",
		members: [
			{ type: "ALIAS", named: true, value: "case_statement", content: { type: "SYMBOL", name: "_single_case_statement" } },
			{ type: "SYMBOL", name: "_non_case_statement" }
		]
	};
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
	// 終了
	return;
}

/**
 * 関数の宣言子と，其れを内側に持つポインター・参照・配列・括弧の宣言子（`f(void)`, `*f(void)`, `(*f(void))[3]`, `(&f())[3]`）だけを選ぶ規則を作る
 * 関数の宣言子の内側の宣言子は元の規則の儘とし，名前の宣言子の還元を元の宣言と分けない（エラーの回復を含む元の木を保つ為）
 * 関数の宣言子の内側の派生が関数でない物（`(*fp)(int)`）は，C・C++ の構文が関数の定義の宣言子に許す形と同じく受理し，関数の型の制約は構文の外とする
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
	if(Grammar.rules[RestrictedName]) return { type: "SYMBOL", name: RestrictedName };
	// 制限した規則の選択肢と未走査の規則
	const Members = [], Pending = [Grammar.rules[Name]];
	Grammar.rules[RestrictedName] = { type: "CHOICE", members: Members };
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
			Members.push({ type: "ALIAS", content: { type: "SYMBOL", name: `${Target}_of_function` }, named: true, value: Kind });
		}
	}
	if(!Members.some(Member => (Member.value ?? Member.name) === "function_declarator")) {
		throw new Error(`Grammar shape mismatch at ${Name}: no function declarator`);
	}
	// 作成した規則の返戻
	return { type: "SYMBOL", name: RestrictedName };
}

/**
 * 関数の宣言子で終わる定義の本体の位置に，各枝が宣言子の後の部分又は宣言を終える `;` で始まる条件付前処理（`int f(void)⏎#if A⏎{ … }⏎#else⏎;⏎#endif`）を加える
 * 本体又は既定・削除の節を持つ枝が在れば定義，無ければ宣言として読む（宣言の公開名は `Declarations` で与え，与えない定義は宣言の形を持たない）
 * 各枝の先頭の後には元の条件付前処理の枝と同じ項目を置き，先頭の代わりに同じ形の条件付前処理をネストして置ける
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
	Part.type === "SEQ" ? { ...Part, members: Part.members.map(Unwrap) } : Part;
	// 作成した規則の登録
	const Define = (Name, Rule) => {
		Grammar.rules[Name] = Rule;
		Created.add(Name);
	};
	// 枝の先頭の後の項目の並び（各コピーで共有し，定義と宣言の読みを項目の還元で分けない）
	const Items = "_preproc_function_branch_items";
	const ItemList = Grammar.rules.preproc_else.content.members.find(Member => Member.type === "REPEAT");
	Define(Items, { type: "REPEAT1", content: ItemList.content });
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
		(Name, State) => ({ type: "ALIAS", content: { type: "SYMBOL", name: `${Name}${Suffix}_${State}` }, named: true, value: Name });
		// 枝の先頭にネストして置く条件付前処理
		const Nested = State => [Alias("preproc_if", State), Alias("preproc_ifdef", State)];
		// 状態毎の枝の先頭の選択肢
		const Head =
		State => ({ type: "CHOICE", members: [...State === "definition" ? DefinitionHeads : DeclarationHeads, ...Nested(State)] });
		const Rest = { type: "CHOICE", members: [{ type: "SYMBOL", name: Items }, { type: "BLANK" }] };
		const Result = { Definition: Nested("definition"), Declaration: Nested("declaration") };
		BranchSets.set(Key, Result);
		// 条件付前処理の各規則のコピーの，枝の項目の並びの先頭への本体の要求
		for(const Name of ["preproc_if", "preproc_ifdef", "preproc_else", "preproc_elif", "preproc_elifdef"]) {
			AssertGrammarShape(Grammar.rules[Name], { type: "PREC", value: 0, content: { type: "SEQ" } }, Name);
			const Members = Grammar.rules[Name].content.members, Index = Members.findIndex(Member => Member.type === "REPEAT");
			const Alternative = Members.findIndex(Member => Member.type === "FIELD" && Member.name === "alternative");
			if(Index < 0) throw new Error(`Grammar shape mismatch at ${Name}: no item list`);
			if(Alternative > -1 && Alternative != Index + 1) throw new Error(`Grammar shape mismatch at ${Name}: alternative position`);
			let Following = [];
			if(Alternative > -1) {
				AssertGrammarShape(
					Members[Alternative],
					{ type: "FIELD", content: { type: "CHOICE", members: [{ type: "CHOICE" }, { type: "BLANK" }] } },
					`${Name}.alternative`
				);
				Following = Members[Alternative].content.members[0].members.map(Member => Member.name);
			}
			// 後続の枝の状態の並びを選べる代替のフィールド
			const Tail = (States, IsOptional) => {
				const Field = {
					type: "FIELD",
					name: "alternative",
					content: { type: "CHOICE", members: Following.flatMap(Next => States.map(State => Alias(Next, State))) }
				};
				// 代替の返戻
				return IsOptional ? { type: "CHOICE", members: [Field, { type: "BLANK" }] } : Field;
			};
			const Forms = {
				declaration: [{ type: "SEQ", members: [Head("declaration"), Rest, ...Following.length ? [Tail(["declaration"], true)] : []] }],
				definition: [
					{ type: "SEQ", members: [Head("definition"), Rest, ...Following.length ? [Tail(["definition", "declaration"], true)] : []] },
					...Following.length ? [{ type: "SEQ", members: [Head("declaration"), Rest, Tail(["definition"], false)] }] : []
				]
			};
			for(const State of ["definition", "declaration"]) {
				const Rule = structuredClone(Grammar.rules[Name]);
				Rule.content.members.splice(Index, Following.length ? 2 : 1, { type: "CHOICE", members: Forms[State] });
				Define(`${Name}${Suffix}_${State}`, Rule);
			}
		}
		// 作成したコピーの返戻
		return Result;
	};
	// 先頭の前の指定の付加
	const Prefixed =
	Part => Heads.Prefix ? { type: "SEQ", members: [{ type: "CHOICE", members: [Heads.Prefix, { type: "BLANK" }] }, Part] } : Part;
	// 宣言子の後の部分を条件付前処理に，宣言子の並びを関数の宣言子に限った定義と宣言のコピーを作る
	const Twins = [];
	for(const Name of Definitions) {
		const Original = Grammar.rules[Name], Copy = structuredClone(Original);
		AssertGrammarShape(Copy, { type: "SEQ" }, Name);
		const Tails = Copy.members.filter(HasBody);
		if(Tails.length != 1) throw new Error(`Grammar shape mismatch at ${Name}: body count ${Tails.length}`);
		const [Tail] = Tails, Own = Tail.type === "CHOICE" ? Tail.members.map(Unwrap) : [Unwrap(Tail)];
		// 純粋仮想の節かの判定
		const IsPure = Part => Part.type === "SYMBOL" && Part.name === "pure_virtual_clause";
		const DefinitionHeads = (Heads.Definition ?? Own.filter(Part => !IsPure(Part))).map(Prefixed);
		const DeclarationHeads = [{ type: "STRING", value: ";" }, ...Own.filter(IsPure)].map(Prefixed);
		DeclarationHeads.push(...Heads.Declaration ?? []);
		const Branches = PrepareBranches(Name, DefinitionHeads, DeclarationHeads), Position = Copy.members.indexOf(Tail);
		Copy.members[Position] = { type: "FIELD", name: "body", content: { type: "CHOICE", members: Branches.Definition } };
		for(const [Index, Part] of Copy.members.entries()) {
			if(
				Part.type === "FIELD" && Part.name === "declarator" && Part.content.type === "SYMBOL" &&
				Grammar.rules[Part.content.name]?.type === "CHOICE"
			) Copy.members[Index] = { ...Part, content: RestrictFunctionDeclarator(Grammar, Part.content.name) };
		}
		if(Declarations[Name]) {
			const Declaration = structuredClone(Copy);
			Declaration.members[Position] = { type: "FIELD", name: "body", content: { type: "CHOICE", members: Branches.Declaration } };
			Define(`${Name}_conditional_declaration`, Declaration);
			Twins.push([Name, `${Name}_conditional_declaration`, Declarations[Name]]);
		}
		Grammar.rules[Name] = { type: "CHOICE", members: [Original, Copy] };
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
					) Part.members.push({ type: "ALIAS", content: { type: "SYMBOL", name: Twin }, named: true, value: Visible });
				}
			}
			if(Part.content) Pending.push(Part.content);
			if(Part.members) Pending.push(...Part.members);
		}
	}
	// 終了
	return;
}
