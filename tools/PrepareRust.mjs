import {AssertGrammarShape} from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "UTF-8"));
// 拡張する前の規則
const OriginalRules = structuredClone(Grammar.rules);

// 脱出の値，マクロ名とフィールドパターンの既存の境界の確認
AssertGrammarShape(
	Grammar,
	{
		name: "rust",
		rules: {
			break_expression: {
				type: "PREC_LEFT",
				value: 0,
				content: {
					type: "SEQ",
					members: [
						{type: "STRING", value: "break"},
						{type: "CHOICE", members: [{type: "SYMBOL", name: "label"}, {type: "BLANK"}]},
						{type: "CHOICE", members: [{type: "SYMBOL", name: "_expression"}, {type: "BLANK"}]}
					]
				}
			},
			_expression_except_range: {type: "CHOICE"},
			_expression_ending_with_block: {type: "CHOICE"},
			struct_expression: {
				type: "SEQ",
				members: [
					{type: "FIELD", name: "name", content: {type: "CHOICE"}},
					{type: "FIELD", name: "body", content: {type: "SYMBOL", name: "field_initializer_list"}}
				]
			},
			macro_invocation: {
				type: "SEQ",
				members: [
					{
						type: "FIELD",
						name: "macro",
						content: {
							type: "CHOICE",
							members: [
								{type: "SYMBOL", name: "scoped_identifier"},
								{type: "SYMBOL", name: "identifier"},
								{type: "SYMBOL", name: "_reserved_identifier"}
							]
						}
					},
					{type: "STRING", value: "!"},
					{type: "ALIAS", content: {type: "SYMBOL", name: "delim_token_tree"}, named: true, value: "token_tree"}
				]
			},
			field_pattern: {
				type: "SEQ",
				members: [
					{type: "CHOICE", members: [{type: "STRING", value: "ref"}, {type: "BLANK"}]},
					{type: "CHOICE", members: [{type: "SYMBOL", name: "mutable_specifier"}, {type: "BLANK"}]},
					{type: "CHOICE"}
				]
			},
			range_expression: {
				type: "PREC_LEFT",
				value: 1,
				content: {
					type: "CHOICE",
					members: [
						{
							type: "SEQ",
							members: [
								{type: "SYMBOL", name: "_expression"},
								{type: "CHOICE", members: [{type: "STRING", value: ".."}, {type: "STRING", value: "..."}, {type: "STRING", value: "..="}]},
								{type: "SYMBOL", name: "_expression"}
							]
						},
						{type: "SEQ", members: [{type: "SYMBOL", name: "_expression"}, {type: "STRING", value: ".."}]},
						{type: "SEQ", members: [{type: "STRING", value: ".."}, {type: "SYMBOL", name: "_expression"}]},
						{type: "STRING", value: ".."}
					]
				}
			},
			_expression:
			{type: "CHOICE", members: [{type: "SYMBOL", name: "_expression_except_range"}, {type: "SYMBOL", name: "range_expression"}]},
			closure_expression: {
				type: "PREC",
				content: {
					type: "SEQ",
					members: [
						{type: "CHOICE"},
						{type: "CHOICE"},
						{type: "CHOICE"},
						{type: "FIELD", name: "parameters"},
						{
							type: "CHOICE",
							members: [
								{type: "SEQ"},
								{
									type: "FIELD",
									name: "body",
									content: {type: "CHOICE", members: [{type: "SYMBOL", name: "_expression"}, {type: "STRING", value: "_"}]}
								}
							]
						}
					]
				}
			},
			let_condition: {
				type: "SEQ",
				members: [
					{type: "STRING", value: "let"},
					{type: "FIELD", name: "pattern"},
					{type: "STRING", value: "="},
					{type: "FIELD", name: "value", content: {type: "PREC_LEFT", value: 3, content: {type: "SYMBOL", name: "_expression"}}}
				]
			}
		}
	},
	"grammar"
);

// 項目・型・パターンの構文を，公式の構文解析が受理する形へ広げる
const Optional = Rule => ({type: "CHOICE", members: [Rule, {type: "BLANK"}]});
const Visibility = Optional({type: "SYMBOL", name: "visibility_modifier"});

const NameOrReserved =
{type: "CHOICE", members: [{type: "SYMBOL", name: "identifier"}, {type: "SYMBOL", name: "_reserved_identifier"}]};

AssertGrammarShape(
	Grammar.rules,
	{
		associated_type: {type: "SEQ", members: [{type: "STRING", value: "type"}, {}, {}, {}, {}, {type: "STRING", value: ";"}]},
		type_item: {
			type: "SEQ",
			members: [
				Visibility,
				{type: "STRING", value: "type"},
				{},
				{type: "FIELD", name: "type_parameters"},
				{},
				{type: "STRING", value: "="},
				{},
				{},
				{type: "STRING", value: ";"}
			]
		},
		impl_item:
		{type: "SEQ", members: [Optional({type: "STRING", value: "unsafe"}), {type: "STRING", value: "impl"}, {}, {}, {}, {}, {}]},
		foreign_mod_item:
		{type: "SEQ", members: [Optional({type: "STRING", value: "unsafe"}), {type: "SYMBOL", name: "extern_modifier"}, {}]},
		trait_bounds: {type: "SEQ", members: [{type: "STRING", value: ":"}, {type: "SEQ"}]},
		type_parameters: {
			type: "PREC",
			content: {
				type: "SEQ",
				members: [{type: "STRING", value: "<"}, {type: "SEQ"}, Optional({type: "STRING", value: ","}), {type: "STRING", value: ">"}]
			}
		},
		for_lifetimes: {
			type: "SEQ",
			members: [
				{type: "STRING", value: "for"},
				{type: "STRING", value: "<"},
				{type: "SEQ"},
				Optional({type: "STRING", value: ","}),
				{type: "STRING", value: ">"}
			]
		},
		type_arguments: {
			type: "SEQ",
			members: [
				{type: "TOKEN"},
				{
					type: "SEQ",
					members: [
						{type: "SEQ", members: [{type: "CHOICE"}, {}]},
						{
							type: "REPEAT",
							content: {type: "SEQ", members: [{type: "STRING", value: ","}, {type: "SEQ", members: [{type: "CHOICE"}, {}]}]}
						}
					]
				},
				Optional({type: "STRING", value: ","}),
				{type: "STRING", value: ">"}
			]
		},
		type_binding: {
			type: "SEQ",
			members: [{}, {}, {type: "STRING", value: "="}, {type: "FIELD", name: "type", content: {type: "SYMBOL", name: "_type"}}]
		},
		generic_type:
		{type: "PREC", content: {type: "SEQ", members: [{type: "FIELD", name: "type"}, {type: "FIELD", name: "type_arguments"}]}},
		field_declaration: {type: "SEQ", members: [Visibility, {}, {type: "STRING", value: ":"}, {}]},
		field_initializer_list: {
			type: "SEQ",
			members:
			[{type: "STRING", value: "{"}, Optional({type: "SEQ"}), Optional({type: "STRING", value: ","}), {type: "STRING", value: "}"}]
		},
		remaining_field_pattern: {type: "STRING", value: ".."},
		_pattern: {type: "CHOICE"},
		macro_definition: {
			type: "SEQ",
			members: [{type: "STRING", value: "macro_rules!"}, {type: "FIELD", name: "name", content: NameOrReserved}, {type: "CHOICE"}]
		},
		token_tree_pattern: {type: "CHOICE", members: [{type: "SEQ", members: [{type: "STRING", value: "("}, {}, {}]}, {}, {}]},
		token_tree: {type: "CHOICE", members: [{}, {}, {type: "SEQ", members: [{type: "STRING", value: "{"}, {}, {}]}]}
	},
	"grammar.rules"
);

// 関連型・外部の型は可視性の修飾子を取り (`extern "C" { pub type Alpha; }`)，型の別名は境界を取る (`type Alpha: Beta = Count;`)
Grammar.rules.associated_type.members.unshift(Visibility);
Grammar.rules.type_item.members.splice(4, 0, Grammar.rules.associated_type.members[4]);
// 実装と外部ブロックは，他の項目と同じく可視性の修飾子を取る (`pub impl Alpha {}`)
Grammar.rules.impl_item.members.unshift(Visibility);

// 安全性の修飾子を持つ外部宣言は，可視性と宣言の本体を通常の項目と共有する
{
	const [Safety, External, Ending] = Grammar.rules.foreign_mod_item.members;
	const [Semicolon, Body] = Ending.members;
	const [Open, Items, Close] = Grammar.rules.declaration_list.members;
	const Signature = Grammar.rules.function_signature_item.members;
	const Static = Grammar.rules.static_item.members;
	const Safe = {type: "STRING", value: "safe"};
	AssertGrammarShape(Body, {type: "FIELD", name: "body", content: {name: "declaration_list"}}, "foreign_mod_item.body");
	AssertGrammarShape(Signature[2], {type: "STRING", value: "fn"}, "function_signature_item.fn");
	AssertGrammarShape(Static[1], {type: "STRING", value: "static"}, "static_item.static");
	Grammar.rules._safe_signature = {
		type: "SEQ",
		members: [Visibility, {type: "ALIAS", content: Safe, named: true, value: "function_modifiers"}, ...Signature.slice(2)]
	};
	Grammar.rules._qualified_static =
	{type: "SEQ", members: [Visibility, {type: "CHOICE", members: [Safe, Safety.members[0]]}, ...Static.slice(1)]};
	// 外部項目の先頭の名前はマクロのパスを始める事も有る
	// 此の位置だけで修飾子と名前の両方を読み，式・型・パターンの識別子を保つ
	const [Macro, ...Tail] = Grammar.rules.macro_invocation.members;
	const [Path, ...Suffix] = Grammar.rules.scoped_identifier.members;
	const MacroPath = {
		type: "CHOICE",
		members: [
			{type: "ALIAS", content: Safe, named: true, value: "identifier"},
			{type: "ALIAS", content: {type: "SYMBOL", name: "foreign_path"}, named: true, value: "scoped_identifier"}
		]
	};
	// パスの各段を名前付の規則にし，内側の段のフィールドを外側へ継承しない
	Grammar.rules.foreign_path = {type: "SEQ", members: [{...Path, content: MacroPath}, ...Suffix]};
	Grammar.rules._foreign_macro = {type: "SEQ", members: [{...Macro, content: MacroPath}, ...Tail]};
	const Item = {
		type: "CHOICE",
		members: [
			Items.content,
			{type: "ALIAS", content: {type: "SYMBOL", name: "_foreign_macro"}, named: true, value: "macro_invocation"},
			{type: "ALIAS", content: {type: "SYMBOL", name: "_qualified_static"}, named: true, value: "static_item"},
			{type: "ALIAS", content: {type: "SYMBOL", name: "_safe_signature"}, named: true, value: "function_signature_item"}
		]
	};
	Grammar.rules._foreign_declarations = {type: "SEQ", members: [Open, {...Items, content: Item}, Close]};
	// 安全性を明示した項目は unsafe extern の中だけで許す
	const Declarations =
	{type: "ALIAS", content: {type: "SYMBOL", name: "_foreign_declarations"}, named: true, value: "declaration_list"};
	const Qualified = {type: "CHOICE", members: [Semicolon, {...Body, content: Declarations}]};
	Grammar.rules.foreign_mod_item.members = [
		Visibility,
		{
			type: "CHOICE",
			members: [{type: "SEQ", members: [External, Ending]}, {type: "SEQ", members: [Safety.members[0], External, Qualified]}]
		}
	];
}

// 境界の並び (`where [(); N]:`)・型仮引数 (`fn alpha<>()`)・型引数 (`alpha::<>()`)・ライフタイムの束縛 (`for<> fn()`) は空でも良い
// 後続の本体の始まり（ラベル）とも読めるライフタイムは，境界として読む方を選ぶ
Grammar.rules.trait_bounds = {
	type: "CHOICE",
	members: [Grammar.rules.trait_bounds, {type: "PREC_RIGHT", value: 0, content: Grammar.rules.trait_bounds.members[0]}]
};

for(
	const [Members, Begin] of [
		[Grammar.rules.type_parameters.content.members, 1],
		[Grammar.rules.for_lifetimes.members, 2],
		[Grammar.rules.type_arguments.members, 1]
	]
) Members.splice(Begin, 2, Optional({type: "SEQ", members: Members.slice(Begin, Begin + 2)}));

{
	// 型引数は符号付のリテラルを取り (`Alpha<1, -2>`)，関連定数の指定は値を取る (`Alpha<BETA = 1>`)
	const Negative = {type: "SYMBOL", name: "negative_literal"};
	const [First, Rest] = Grammar.rules.type_arguments.members[1].members[0].members[0].members;
	for(const Argument of [First, Rest.content.members[1]]) Argument.members[0].members.push(Negative);
	const Bound = Grammar.rules.type_binding.members[3];
	Bound.content =
	{type: "CHOICE", members: [Bound.content, {type: "SYMBOL", name: "_literal"}, Negative, {type: "SYMBOL", name: "block"}]};
}

{
	// 型のパスの型引数は `::` の後にも続く (`Alpha::<Beta>`)
	// 型引数の後に `::` が続くパスは，元の文法が読む通り限定子とする
	const [Name, Arguments] = Grammar.rules.generic_type.content.members;
	const Turbofish = {type: "SEQ", members: [Name, {type: "STRING", value: "::"}, Arguments]};
	Grammar.rules.generic_type = {
		type: "CHOICE",
		members: [Grammar.rules.generic_type, {type: "PREC", value: -1, content: {type: "PREC_DYNAMIC", value: -1, content: Turbofish}}]
	};
}

// 名前付のフィールドは既定値を取る (`struct Alpha { beta: u8 = 1 }`)
Grammar.rules.field_declaration.members.push(
	Optional(
		{
			type: "SEQ",
			members: [{type: "STRING", value: "="}, {type: "FIELD", name: "value", content: {type: "SYMBOL", name: "_expression"}}]
		}
	)
);

{
	// 構造体リテラルの末尾の `..` は，残りのフィールドを既定値とするか，分解の代入で無視する (`Alpha { beta, .. }`)
	const [Begin, List, Comma, End] = Grammar.rules.field_initializer_list.members;
	const Rest = {type: "SYMBOL", name: "remaining_field_pattern"};
	const TrailingRest = {type: "SEQ", members: [Comma.members[0], Rest]};
	Grammar.rules.field_initializer_list.members = [
		Begin,
		{
			type: "CHOICE",
			members:
			[{type: "SEQ", members: [List.members[0], {type: "CHOICE", members: [TrailingRest, ...Comma.members]}]}, Rest, ...Comma.members]
		},
		End
	];
}

{
	// `box` のパターンは，参照のパターンと同じく指す先を照合する (`box Alpha(beta)`)
	const Box = {type: "STRING", value: "box"};
	Grammar.rules._box_pattern = {type: "SEQ", members: [Box, {type: "SYMBOL", name: "_pattern"}]};
	Grammar.rules._pattern.members.push(
		{type: "ALIAS", content: {type: "SYMBOL", name: "_box_pattern"}, named: true, value: "reference_pattern"}
	);
	// フィールドの名前の省略形は，`ref` と `mut` の前に `box` を取る (`Alpha { box beta }`)
	const [ByRef, Mutable, Field] = Grammar.rules.field_pattern.members;
	Grammar.rules.field_pattern.members = [
		{
			type: "CHOICE",
			members: [{type: "SEQ", members: [Box, ByRef, Mutable, Field.members[0]]}, {type: "SEQ", members: [ByRef, Mutable, Field]}]
		}
	];
}

{
	// `macro` の定義は，仮引数と本体の組を１つ直接取るか，カンマで区切った規則を波括弧の中に取る (`macro alpha($beta: expr) { $beta }`)
	const Rule = {type: "SYMBOL", name: "macro_rule"};
	const Comma = {type: "STRING", value: ","};
	Grammar.rules._macro_transcription = {
		type: "SEQ",
		members: [
			{
				type: "FIELD",
				name: "left",
				content: {type: "ALIAS", content: {type: "SYMBOL", name: "_macro_parameters"}, named: true, value: "token_tree_pattern"}
			},
			{
				type: "FIELD",
				name: "right",
				content: {type: "ALIAS", content: {type: "SYMBOL", name: "_macro_body"}, named: true, value: "token_tree"}
			}
		]
	};
	Grammar.rules._macro_parameters = Grammar.rules.token_tree_pattern.members[0];
	Grammar.rules._macro_body = Grammar.rules.token_tree.members[2];
	Grammar.rules.macro_definition = {
		type: "CHOICE",
		members: [
			Grammar.rules.macro_definition,
			{
				type: "SEQ",
				members: [
					Visibility,
					{type: "STRING", value: "macro"},
					Grammar.rules.macro_definition.members[1],
					{
						type: "CHOICE",
						members: [
							{type: "ALIAS", content: {type: "SYMBOL", name: "_macro_transcription"}, named: true, value: "macro_rule"},
							{
								type: "SEQ",
								members: [
									{type: "STRING", value: "{"},
									Optional({type: "SEQ", members: [Rule, {type: "REPEAT", content: {type: "SEQ", members: [Comma, Rule]}}, Optional(Comma)]}),
									{type: "STRING", value: "}"}
								]
							}
						]
					}
				]
			}
		]
	};
	// マクロのトークン列は，式の演算子に無い `~` も取る (`alpha![~]`)
	const Punctuation = Grammar.rules._non_special_token.members.find(Token => Token.type === "PREC_RIGHT");
	AssertGrammarShape(Punctuation, {content: {type: "REPEAT1", content: {type: "CHOICE"}}}, "_non_special_token.punctuation");
	Punctuation.content.content.members.push({type: "STRING", value: "~"});
}

/**
 * 規則の最後の要素が式かを判定する
 * 規則の大きさ N に対して O(N)
 * @param {object} Rule 文法の規則
 * @return {boolean} 最後の要素（の何れかの選択肢）が式であれば `true`
 */
function EndsWithExpression(Rule) {
	switch(Rule.type) {
	case "SYMBOL":
		// 式の名前の判定の返戻
		return Rule.name === "_expression";
	case "SEQ":
		// 最後の要素の判定の返戻
		return EndsWithExpression(Rule.members.at(-1));
	case "CHOICE":
		// 何れかの選択肢の判定の返戻
		return Rule.members.some(EndsWithExpression);
	}
	// 内側の規則の判定と，トークンの返戻
	return Rule.content === undefined ? false : EndsWithExpression(Rule.content);
}

/**
 * 範囲より低い優先順位の並びで，最後の被演算子に範囲を取り得る規則かを判定する
 * 規則の大きさ N に対して O(N)
 * @param {object} Rule 文法の規則
 * @param {number} Precedence 並びを包む優先順位
 * @return {boolean} 何れかの選択肢が範囲より低い優先順位で式に終われば `true`
 */
function EndsWithRange(Rule, Precedence = 0) {
	switch(Rule.type) {
	case "CHOICE":
		// 何れかの選択肢の判定の返戻
		return Rule.members.some(Member => EndsWithRange(Member, Precedence));
	case "SEQ":
		// 優先順位と最後の要素の判定の返戻
		return Precedence < Grammar.rules.range_expression.value && EndsWithExpression(Rule);
	case "PREC":
	case "PREC_LEFT":
	case "PREC_RIGHT":
		// 内側の規則の判定の返戻
		return EndsWithRange(Rule.content, Rule.value);
	}
	// 其の他の規則の返戻
	return false;
}

/**
 * 規則が範囲より弱く結合する左の被演算子を取る演算かを判定する
 * ネストの深さ D に対して O(D)
 * @param {object} Rule 文法の規則
 * @return {boolean} 範囲より低い優先順位で式を左の被演算子とする並びであれば `true`
 */
function HasLooserLeftOperand(Rule) {
	// 左の被演算子の取出
	const Body = UnwrapPrecedence(Rule), First = Body.type === "SEQ" ? Body.members[0] : undefined;
	const Operand = First?.type === "FIELD" ? First.content : First;
	// 優先順位と左の被演算子の判定の返戻
	return Rule.type.startsWith("PREC") && Rule.value < Grammar.rules.range_expression.value && Operand?.type === "SYMBOL" &&
	Operand.name === "_expression";
}

// 範囲で終わり得る代入・語の値・クロージャは，rustc の様に呼出の受手とせず，範囲の右辺の `(` を呼出の実引数と読まない
const RangeEnding = Grammar.rules._expression_except_range.members.filter(
	Member => Member.type === "SYMBOL" && EndsWithRange(Grammar.rules[Member.name])
);

// 呼出の受手に為る範囲を除く式の選択肢から外し，範囲を含む式の選択肢へ移す
Grammar.rules._expression_except_range.members =
Grammar.rules._expression_except_range.members.filter(Member => !RangeEnding.includes(Member));

{
	// `async`，`gen` のブロックは，Rust の言語仕様ではブロックを伴う式でない為，文・腕を終えず，後の演算子を式の続きとして読む (`async { a } || b();`)
	const Rule = Grammar.rules._expression_ending_with_block;
	const Blocks = Rule.members.filter(Member => ["async_block", "gen_block"].includes(Member.name));
	Rule.members = Rule.members.filter(Member => !Blocks.includes(Member));
	Grammar.rules._expression_except_range.members.push(...Blocks);
}

Grammar.rules._expression.members.splice(1, 0, ...RangeEnding);

// 範囲を除く式の位置は，範囲で終わり得る式も読む
Grammar.rules._expression_except_range_all =
{type: "CHOICE", members: [{type: "SYMBOL", name: "_expression_except_range"}, ...RangeEnding]};

Grammar.inline.push("_expression_except_range_all");

// 範囲の右辺は，値と同じく，式の先頭に来るトークンを左の範囲に続く演算子より先に右辺の始まりとして読む
// 右辺の外側の属性は，rustc の様に範囲で始まらない右辺の前だけで読む
Grammar.rules._range_end = {
	type: "CHOICE",
	members: [
		{type: "SYMBOL", name: "_expression"},
		{
			type: "SEQ",
			members: [
				{type: "REPEAT1", content: {type: "SYMBOL", name: "attribute_item"}},
				// 属性の後の式に続く演算子は，範囲を閉じず右辺の演算として読み，範囲より弱く結合する代入は属性の無い右辺と同じく範囲の外の演算とする
				{
					type: "PREC",
					value: -1,
					content: {
						type: "CHOICE",
						members: [
							{type: "SYMBOL", name: "_expression_except_range"},
							...RangeEnding.filter(Member => !HasLooserLeftOperand(Grammar.rules[Member.name]))
						]
					}
				}
			]
		}
	]
};

Grammar.inline.push("_range_end");

{
	// 両辺の範囲，終端の無い範囲，前置の範囲と単独の `..`
	const [Infix, Open, Prefix, Full] = Grammar.rules.range_expression.content.members;
	const [Start, Operators, End] = Infix.members;
	// rustc が受理しない `...` は元の右辺の儘読む
	const IsDots = Operator => Operator.value === "...";
	Grammar.rules.range_expression.content.members = [
		{
			...Infix,
			members:
			[Start, {...Operators, members: Operators.members.filter(Operator => !IsDots(Operator))}, {type: "SYMBOL", name: "_range_end"}]
		},
		{...Infix, members: [Start, Operators.members.find(IsDots), End]},
		Open,
		// 前置の範囲は包含の `..=` も読む
		{
			...Prefix,
			members: [{type: "CHOICE", members: [Prefix.members[0], {type: "STRING", value: "..="}]}, {type: "SYMBOL", name: "_range_end"}]
		},
		Full
	];
}

/**
 * 範囲以上に強く結合する演算の左辺から範囲を除き，範囲より強く結合する演算の右辺には前置の範囲だけを許す
 * 規則の大きさ N に対して O(N)
 * @param {object} Rule 文法の規則
 * @param {number|undefined} Precedence 規則を包む優先順位，優先順位を持たない位置は `undefined`
 * @return {object} 置き換えた規則
 */
function ExcludeRangeOperand(Rule, Precedence) {
	switch(Rule.type) {
	case "PREC":
	case "PREC_LEFT":
	case "PREC_RIGHT":
		// 内側を包む優先順位で置き換えた規則の返戻
		return {...Rule, content: ExcludeRangeOperand(Rule.content, Rule.value)};
	case "CHOICE":
		// 各選択肢を置き換えた選択の返戻
		return {...Rule, members: Rule.members.map(Member => ExcludeRangeOperand(Member, Precedence))};
	case "SEQ":
		{
			let Depth = 0;
			const Members = Rule.members.map(
				(Member, Index) => {
					const Operand = Member.type === "FIELD" ? Member.content : Member;
					const IsOperand = !Depth && Rule.members.length > 1 && Operand.type === "SYMBOL" && Operand.name === "_expression" &&
					(Index ? Precedence > RangePrecedence : Precedence >= RangePrecedence);
					if(Member.type === "STRING" && ["(", "[", "{"].includes(Member.value)) ++Depth;
					if(Member.type === "STRING" && [")", "]", "}"].includes(Member.value)) --Depth;
					const Excluded = Index ? RightOperand : {type: "SYMBOL", name: "_expression_except_range_all"};
					// 括弧の外の被演算子に許す式へ置き換えた要素の返戻
					return !IsOperand ? Member : Member.type === "FIELD" ? {...Member, content: Excluded} : Excluded;
				}
			);
			// 被演算子を置き換えた並びの返戻
			return {...Rule, members: Members};
		}
	}
	// 置き換える位置の無い規則の返戻
	return Rule;
}

// 演算子の直後から始まる範囲は左辺を持たない為，外側の演算より結合が弱くても右辺に為る
const RangePrecedence = Grammar.rules.range_expression.value;

const RightOperand = {
	type: "CHOICE",
	members: [
		{type: "SYMBOL", name: "_expression_except_range_all"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_prefix_range_expression"}, named: true, value: "range_expression"}
	]
};

for(const Name of Object.keys(Grammar.rules)) Grammar.rules[Name] = ExcludeRangeOperand(Grammar.rules[Name], undefined);

Grammar.rules._range_end.members[0] = RightOperand;

// rustc は範囲を後置・二項・型変換・代入の演算の左の被演算子と読まない為，範囲で終わる語の値・クロージャの本体の後の演算子は，
// 範囲を被演算子とする演算より先に，語・クロージャを閉じた外側の演算として読む
Grammar.rules._expression.members = Grammar.rules._expression.members.map(
	Member => Member.name === "range_expression" ? {type: "PREC", value: -2, content: Member} : Member
);

// クロージャの本体の範囲は，本体の選択肢として直接読み，範囲を被演算子とする演算と読む前にクロージャを閉じる
Grammar.rules.closure_expression.content.members.at(-1).members[1].content.members.splice(
	0,
	1,
	{type: "SYMBOL", name: "_expression_except_range_all"},
	{type: "SYMBOL", name: "range_expression"}
);

// 左辺の無い範囲
Grammar.rules._prefix_range_expression = {
	...Grammar.rules.range_expression,
	content: {
		...Grammar.rules.range_expression.content,
		members:
		Grammar.rules.range_expression.content.members.filter(Member => Member.type !== "SEQ" || Member.members[0].type !== "SYMBOL")
	}
};

// `let` の値の最上位の範囲は，rustc の様に左辺の無い範囲に限る（左辺の在る範囲は `let` の式を左辺とする範囲と読み，入力のエラーとする）
Grammar.rules.let_condition.members.at(-1).content.content = RightOperand;

/**
 * 規則を包む優先順位の指定を外す
 * ネストの深さ D に対して O(D)
 * @param {object} Rule 文法の規則
 * @return {object} 優先順位の指定の内側の規則
 */
function UnwrapPrecedence(Rule) {
	// 最も内側の規則の返戻
	return Rule.type.startsWith("PREC") ? UnwrapPrecedence(Rule.content) : Rule;
}

/**
 * 語で始まり任意の値の式で終わる規則から，値の前の並びと値の無い形を取り出す
 * 規則の大きさ N に対して O(N)
 * @param {object} Rule 文法の規則
 * @return {{Head: Array<object>, Bare: object}|undefined} 値の前の並びと値の無い形，値を任意に取る語の規則でなければ `undefined`
 */
function ValueHead(Rule) {
	// 値の省略を空の選択肢で表す形
	const Body = UnwrapPrecedence(Rule), Value = JSON.stringify({type: "SYMBOL", name: "_expression"});
	if(Body.type === "SEQ" && Body.members[0].type === "STRING") {
		const Last = Body.members.at(-1);
		if(
			Last.type === "CHOICE" && Last.members.length == 2 && JSON.stringify(Last.members[0]) === Value &&
			Last.members[1].type === "BLANK"
		) {
			const Head = Body.members.slice(0, -1);
			// 値の前の並びと，其れだけから成る値の無い形の返戻
			return {Head, Bare: Head.length == 1 ? Head[0] : {type: "SEQ", members: Head}};
		}
	}
	// 値付の形と値の無い形を並べる形
	if(Body.type === "CHOICE" && Body.members.length == 2) {
		const [Valued, Bare] = Body.members.map(UnwrapPrecedence);
		if(Valued.type === "SEQ" && Valued.members[0].type === "STRING" && JSON.stringify(Valued.members.at(-1)) === Value) {
			const Head = Valued.members.slice(0, -1);
			if(JSON.stringify(Head.length == 1 ? Head[0] : {type: "SEQ", members: Head}) === JSON.stringify(Bare)) {
				// 値の前の並びと，元の優先順位を保つ値の無い形の返戻
				return {Head, Bare: Body.members[1]};
			}
		}
	}
	// 値を任意に取る語の規則でない場合の返戻
	return undefined;
}

/**
 * 値を任意に取る語の値の規則を，構造体リテラルの読方を指定して作る
 * 式の選択肢の数 N に対して O(N)
 * @param {string} Name 値の規則の名前
 * @param {object} StructRule 値の構造体リテラルの規則
 */
function AddValueRules(Name, StructRule) {
	// 値の構造体リテラル
	Grammar.rules[Name + "_struct_expression"] = StructRule;
	// 値の選択肢は元の式の優先順位の指定を外し，外側の演算へ結び直す前に値の式全体を読む為，元の式より低い優先順位で閉じる
	Grammar.rules[Name + "_except_range"] = {
		type: "PREC",
		value: -1,
		content: {
			type: "CHOICE",
			members: [
				...Grammar.rules._expression_except_range.members.filter(Member => Member.name !== "_expression_ending_with_block").map(
					Member => Member.name === "struct_expression" ?
					{type: "ALIAS", content: {type: "SYMBOL", name: Name + "_struct_expression"}, named: true, value: "struct_expression"} :
					Member.type.startsWith("PREC") ? Member.content : Member
				),
				...RangeEnding,
				...Grammar.rules._expression_ending_with_block.members.filter(Member => Member.name !== "block")
			]
		}
	};
	// 値の外側の属性は，範囲の右辺と同じく範囲で始まらない値の前で読む
	Grammar.rules[Name] = {
		type: "PREC",
		value: -1,
		content: {
			type: "CHOICE",
			members: [
				{type: "SYMBOL", name: Name + "_except_range"},
				{type: "SYMBOL", name: "range_expression"},
				{
					type: "SEQ",
					members: [
						{type: "REPEAT1", content: {type: "SYMBOL", name: "attribute_item"}},
						{type: "PREC", value: -1, content: {type: "SYMBOL", name: Name + "_except_range"}}
					]
				}
			]
		}
	};
	// 終了
	return;
}

// 文法の全ての規則の優先順位の最大値
const MaxPrecedence =
Math.max(...JSON.stringify(Grammar.rules).matchAll(/"type":"PREC[A-Z_]*","value":(-?[0-9]+)/g).map(Match => Number(Match[1])));

/**
 * 規則の直下の並びの形を，トークンの綴りと最後のフィールドの名前で表す
 * 規則の大きさ N に対して O(N)
 * @param {object} Rule 文法の規則
 * @return {string} 並びの形，並びでない規則は空文字列
 */
function SequenceShape(Rule) {
	// 優先順位の内側の並びの取出
	const Body = UnwrapPrecedence(Rule);
	// 並びでない規則の返戻
	if(Body.type !== "SEQ") return "";
	// 綴り・フィールドの並びと最後のフィールドの名前の返戻
	return Body.members.map(
		(Member, Index) => Member.type === "STRING" ?
		Member.value :
		Member.type === "FIELD" && Index == Body.members.length - 1 ? Member.name : Member.type
	).join(" ");
}

/**
 * 構造体リテラルの名前の規則と同じ並びの形を持つ，式の選択肢のパスの式を集める
 * 式の選択肢の数 N に対して O(N)
 * @param {object} Rule 構造体リテラルの名前の規則
 * @return {Array<string>} パスの式の規則の名前
 */
function PathExpressions(Rule) {
	// 名前の規則の並びの形の取得
	const Shape = SequenceShape(Rule);
	// 同じ並びの形の式の名前の返戻
	return Grammar.rules._expression_except_range.members.map(UnwrapPrecedence).filter(
		Member => Member.type === "SYMBOL" && Shape !== "" && SequenceShape(Grammar.rules[Member.name]) === Shape
	).map(Member => Member.name);
}

/**
 * 並びの `path` のフィールドの内容を置き換える
 * ネストの深さ D と並びの長さ N に対して O(D+N)
 * @param {object} Rule 文法の規則
 * @param {object} Path 新しいフィールドの内容
 * @return {object} 置き換えた規則
 */
function ReplacePath(Rule, Path) {
	// 優先順位の指定の内側の置換の返戻
	if(Rule.type.startsWith("PREC")) return {...Rule, content: ReplacePath(Rule.content, Path)};
	// `path` のフィールドを置き換えた並びの返戻
	return {
		...Rule,
		members: Rule.members.map(Member => Member.type === "FIELD" && Member.name === "path" ? {...Member, content: Path} : Member)
	};
}

/**
 * 構造体リテラルの名前の選択肢の規則を，元の名前のノードとして読むコピーへ置き換える
 * 名前の選択肢の数 N に対して O(N)
 * @param {object} Rule 名前の選択肢又は其の内側の規則
 * @param {string} Prefix コピーの名前の接頭辞
 * @param {function(object): object} Copy 元の規則からコピーの規則を作る関数
 * @return {object} 置き換えた規則
 */
function CopyStructName(Rule, Prefix, Copy) {
	// 各選択肢を置き換えた選択の返戻
	if(Rule.type === "CHOICE") return {...Rule, members: Rule.members.map(Member => CopyStructName(Member, Prefix, Copy))};
	// 別名の内側の名前の取出
	const Symbol = Rule.type === "ALIAS" ? Rule.content : Rule;
	// 規則でない名前（トークン又は其の別名）の返戻
	if(Symbol.type !== "SYMBOL" || ["PATTERN", "TOKEN", "ALIAS"].includes(Grammar.rules[Symbol.name].type)) return Rule;
	// コピーの限定子は，同じ並びの形のパスの式の限定子の全て（修飾した型・ジェネリックの引数を持つパス）を読む
	const Qualified = PathExpressions(Grammar.rules[Symbol.name]).map(Name => UnwrapPrecedence(Grammar.rules[Name])).flatMap(
		Body => Body.members.filter(Member => Member.type === "FIELD" && Member.name === "path").map(Member => Member.content)
	);
	Grammar.rules[Prefix + Symbol.name] =
	Qualified.length == 1 ? ReplacePath(Copy(Grammar.rules[Symbol.name]), Qualified[0]) : Copy(Grammar.rules[Symbol.name]);
	// コピーの返戻
	return Rule.type === "ALIAS" ?
	{...Rule, content: {type: "SYMBOL", name: Prefix + Symbol.name}} :
	{type: "ALIAS", content: {type: "SYMBOL", name: Prefix + Symbol.name}, named: !Symbol.name.startsWith("_"), value: Symbol.name};
}

/**
 * 構造体リテラルの名前の選択肢の規則を，文法の何れの優先順位よりも高い優先順位のコピーへ置き換える
 * 名前の選択肢の数 N に対して O(N)
 * @param {object} Rule 名前の選択肢又は其の内側の規則
 * @return {object} 置き換えた規則
 */
function RaiseStructName(Rule) {
	// 高い優先順位のコピーの返戻
	return CopyStructName(
		Rule,
		"_open_name_",
		Copied => ({type: "PREC", value: MaxPrecedence + 1, content: UnwrapPrecedence(Copied)})
	);
}

// 元の文法が本体の前で読めない値は，公式の文法の通り，パスに続く波括弧を構造体リテラルとして読む
AddValueRules(
	"_open_value",
	{
		type: "PREC",
		value: 1,
		content: {
			...Grammar.rules.struct_expression,
			members: Grammar.rules.struct_expression.members.map(
				Member => Member.type === "FIELD" && Member.name === "name" ? {...Member, content: RaiseStructName(Member.content)} : Member
			)
		}
	}
);

// 値を任意に取る語の規則と，値の無い形が優先順位を持たない語の規則
const KeywordNames = [];
const BarePrecedenceless = new Set;

// 値を任意に取る語は，後続の式を語を左の被演算子とする演算でなく値として読む
for(const [Name, Rule] of Object.entries(Grammar.rules)) {
	const Forms = ValueHead(Rule);
	if(Forms === undefined) continue;
	const {Head, Bare} = Forms;
	// 値の波括弧と本体の双方が成立する場合は値を優先し，パスに続く波括弧は rustc の様に値の構造体リテラルとして読む
	Grammar.rules[Name] = {
		type: "CHOICE",
		members: [
			{
				type: "PREC_DYNAMIC",
				value: 1,
				content: {type: "PREC_RIGHT", value: 0, content: {type: "SEQ", members: [...Head, {type: "SYMBOL", name: "_open_value"}]}}
			},
			{
				type: "PREC_DYNAMIC",
				value: -1,
				content: {type: "PREC_LEFT", value: 0, content: {type: "SEQ", members: [...Head, {type: "SYMBOL", name: "block"}]}}
			},
			Bare
		]
	};
	KeywordNames.push(Name);
	if(!Bare.type.startsWith("PREC")) BarePrecedenceless.add(Name);
}

// 規則毎の空列の可否と先頭に来るトークンの不動点
const NullableNames = new Set;
const FirstNames = new Map(Object.keys(Grammar.rules).map(Name => [Name, new Set]));

/**
 * 規則が空列を導くかを判定する
 * 規則の大きさ N に対して O(N)
 * @param {object} Rule 文法の規則
 * @return {boolean} 空列を導けば `true`
 */
function IsNullable(Rule) {
	switch(Rule.type) {
	case "BLANK":
	case "REPEAT":
		// 空列を導く場合の返戻
		return true;
	case "SYMBOL":
		// 名前の規則の判定の返戻
		return NullableNames.has(Rule.name);
	case "SEQ":
		// 全ての要素の判定の返戻
		return Rule.members.every(IsNullable);
	case "CHOICE":
		// 何れかの選択肢の判定の返戻
		return Rule.members.some(IsNullable);
	case "STRING":
	case "PATTERN":
		// トークンの返戻
		return false;
	}
	// 内側の規則の判定の返戻
	return IsNullable(Rule.content);
}

/**
 * 規則の先頭に来る文字列のトークンを集める
 * 規則の大きさ N とトークンの数 T に対して O(N T)
 * @param {object} Rule 文法の規則
 * @return {Set<string>} 先頭に来る文字列のトークン
 */
function FirstOf(Rule) {
	// 規則の種類毎の先頭のトークンの収集
	const First = new Set;
	switch(Rule.type) {
	case "STRING":
		First.add(Rule.value);
		break;
	case "SYMBOL":
		FirstNames.get(Rule.name)?.forEach(Value => First.add(Value));
		break;
	case "SEQ":
		for(const Member of Rule.members) {
			FirstOf(Member).forEach(Value => First.add(Value));
			if(!IsNullable(Member)) break;
		}
		break;
	case "CHOICE":
		for(const Member of Rule.members) FirstOf(Member).forEach(Value => First.add(Value));
		break;
	case "TOKEN":
	case "IMMEDIATE_TOKEN":
	case "PATTERN":
	case "BLANK":
		break;
	default:
		FirstOf(Rule.content).forEach(Value => First.add(Value));
	}
	// 先頭のトークンの返戻
	return First;
}

/**
 * 全ての規則の空列の可否と先頭のトークンの集合を，変わら無く為る迄更新する
 * 文法の大きさ N と規則の数 R に対して O(N R)
 */
function UpdateFirstSets() {
	// 変化が無く為る迄の更新
	for(let IsChanged = true; IsChanged;) {
		IsChanged = false;
		for(const [Name, Rule] of Object.entries(Grammar.rules)) {
			if(!NullableNames.has(Name) && IsNullable(Rule)) {
				NullableNames.add(Name);
				IsChanged = true;
			}
			if(!FirstNames.has(Name)) FirstNames.set(Name, new Set);
			const First = FirstNames.get(Name), Size = First.size;
			FirstOf(Rule).forEach(Value => First.add(Value));
			IsChanged ||= First.size != Size;
		}
	}
	// 終了
	return;
}

UpdateFirstSets();

/**
 * 規則の中で，括弧に囲まれず，波括弧で始まる要素が直後に続かない位置の名前の規則を訪ねる
 * 規則の大きさ N とトークンの数 T に対して O(N T)
 * @param {object} Rule 文法の規則
 * @param {function(object): object} Visit 位置の名前の規則又は其の別名を受け取り，置き換える規則を返す関数
 * @return {object} 訪ねた位置を置き換えた規則
 */
function MapOpenPositions(Rule, Visit) {
	switch(Rule.type) {
	case "SYMBOL":
	case "ALIAS":
		// 位置の規則の置換の返戻
		return Rule.type === "ALIAS" && Rule.content.type !== "SYMBOL" ?
		{...Rule, content: MapOpenPositions(Rule.content, Visit)} :
		Visit(Rule);
	case "SEQ":
		{
			let Depth = 0;
			const Members = [...Rule.members];
			for(const [Index, Member] of Rule.members.entries()) {
				if(!Depth && !FirstOf({type: "SEQ", members: Rule.members.slice(Index + 1)}).has("{")) {
					Members[Index] = MapOpenPositions(Member, Visit);
				}
				if(Member.type === "STRING" && ["(", "[", "{"].includes(Member.value)) ++Depth;
				if(Member.type === "STRING" && [")", "]", "}"].includes(Member.value)) --Depth;
			}
			// 位置を置き換えた並びの返戻
			return {...Rule, members: Members};
		}
	case "CHOICE":
		// 各選択肢を置き換えた選択の返戻
		return {...Rule, members: Rule.members.map(Member => MapOpenPositions(Member, Visit))};
	case "TOKEN":
	case "IMMEDIATE_TOKEN":
	case "PATTERN":
	case "STRING":
	case "BLANK":
		// トークンの返戻
		return Rule;
	}
	// 内側の規則を置き換えた規則の返戻
	return {...Rule, content: MapOpenPositions(Rule.content, Visit)};
}

/**
 * 位置の名前の規則又は其の別名から，参照する規則の名前を取り出す
 * O(1)
 * @param {object} Rule 名前の規則又は其の別名
 * @return {string} 参照する規則の名前
 */
function SymbolName(Rule) {
	// 参照する名前の返戻
	return Rule.type === "ALIAS" ? Rule.content.name : Rule.name;
}

// 値の中で本体の前に来ない位置から構造体リテラルへ辿れる規則
const OpenNames = new Set;

for(let IsChanged = true; IsChanged;) {
	IsChanged = false;
	for(const [Name, Rule] of Object.entries(Grammar.rules)) {
		if(OpenNames.has(Name)) continue;
		let IsFound = false;
		MapOpenPositions(
			Rule,
			Position => {
				IsFound ||= SymbolName(Position) === "struct_expression" || OpenNames.has(SymbolName(Position));
				return Position;
			}
		);
		if(IsFound) {
			OpenNames.add(Name);
			IsChanged = true;
		}
	}
}

// 値の中の位置の規則のコピー
const OpenCopies = new Map;

/**
 * 値の中の位置の構造体リテラルと其れへ辿れる規則を，パスに続く波括弧を先に読むコピーへ置き換える
 * コピーする規則の総量 N に対して O(N)
 * @param {object} Rule 文法の規則
 * @return {object} 置き換えた規則
 */
function OpenRule(Rule) {
	// 位置毎の置換の返戻
	return MapOpenPositions(
		Rule,
		Position => {
			const Name = SymbolName(Position);
			if(Name === "struct_expression") {
				// 構造体リテラルの返戻
				return {
					type: "ALIAS",
					content: {type: "SYMBOL", name: "_open_value_struct_expression"},
					named: true,
					value: "struct_expression"
				};
			}
			// 辿れない規則と値の規則自体の返戻
			if(!OpenNames.has(Name) || Name.startsWith("_open_value")) return Position;
			if(!OpenCopies.has(Name)) {
				OpenCopies.set(Name, "_open_" + Name);
				Grammar.rules["_open_" + Name] = OpenRule(Grammar.rules[Name]);
				if(Grammar.inline.includes(Name)) Grammar.inline.push("_open_" + Name);
			}
			// 名前の規則のコピーの返戻
			return Position.type === "ALIAS" ? {...Position, content: {type: "SYMBOL", name: OpenCopies.get(Name)}} : Name.startsWith("_") ?
			{type: "SYMBOL", name: OpenCopies.get(Name)} :
			{type: "ALIAS", content: {type: "SYMBOL", name: OpenCopies.get(Name)}, named: true, value: Name};
		}
	);
}

// 語の値は，値の中の全ての位置でパスに続く波括弧を構造体リテラルとして読む
for(const Name of ["_open_value_except_range", "_open_value"]) Grammar.rules[Name] = OpenRule(Grammar.rules[Name]);

// 元の衝突の宣言の，値の中の位置のコピーへの付替
const ValueConflicts = [];

for(const Conflict of Grammar.conflicts) {
	let Variants = [[]];
	for(const Name of Conflict) {
		Variants = Variants.flatMap(Prefix => [[...Prefix, Name], ...OpenCopies.has(Name) ? [[...Prefix, OpenCopies.get(Name)]] : []]);
	}
	ValueConflicts.push(...Variants.slice(1));
}

UpdateFirstSets();

// 文法の全ての文字列のトークン
const Strings = new Set;

/**
 * 規則の中の文字列のトークンを集める
 * 規則の大きさ N に対して O(N)
 * @param {object} Rule 文法の規則
 */
function CollectStrings(Rule) {
	// トークンと内側の規則の走査
	if(Rule.type === "STRING") Strings.add(Rule.value);
	if(Rule.content !== undefined) CollectStrings(Rule.content);
	Rule.members?.forEach(CollectStrings);
	// 終了
	return;
}

// 全ての規則のトークンの収集
Object.values(Grammar.rules).forEach(CollectStrings);

/**
 * 規則の先頭に来る各トークンを，同じ規則の中で其のトークンに続き得るトークンの集合と共に訪ねる
 * 規則の大きさ N とトークンの数 T に対して O(N T)
 * @param {object} Rule 文法の規則
 * @param {Set<string>} Follow 規則の後に同じ規則の中で続き得るトークン
 * @param {function(string, Set<string>): void} VisitString 先頭のトークンと其の後続のトークンを受け取る関数
 * @param {function(string): void} VisitSymbol 先頭の名前の規則を受け取る関数
 */
function WalkLeading(Rule, Follow, VisitString, VisitSymbol) {
	// 規則の種類毎の先頭の走査
	switch(Rule.type) {
	case "STRING":
		VisitString(Rule.value, Follow);
		break;
	case "SYMBOL":
		VisitSymbol(Rule.name);
		break;
	case "SEQ":
		for(const [Index, Member] of Rule.members.entries()) {
			const Rest = {type: "SEQ", members: Rule.members.slice(Index + 1)}, After = FirstOf(Rest);
			if(IsNullable(Rest)) Follow.forEach(Value => After.add(Value));
			WalkLeading(Member, After, VisitString, VisitSymbol);
			if(!IsNullable(Member)) break;
		}
		break;
	case "CHOICE":
		for(const Member of Rule.members) WalkLeading(Member, Follow, VisitString, VisitSymbol);
		break;
	case "REPEAT":
	case "REPEAT1":
		WalkLeading(Rule.content, new Set([...FirstOf(Rule.content), ...Follow]), VisitString, VisitSymbol);
		break;
	case "TOKEN":
	case "IMMEDIATE_TOKEN":
	case "PATTERN":
	case "BLANK":
		break;
	default:
		WalkLeading(Rule.content, Follow, VisitString, VisitSymbol);
	}
	// 終了
	return;
}

// 値の先頭のトークンと其の直後のトークンを繋げた演算子は，語の後で値の先頭へ分けて読む
const Roots = new Set(
	[
		"_open_value_struct_expression",
		"_open_value_except_range",
		"_open_value",
		"_range_end",
		...OpenCopies.has("_range_end") ? [OpenCopies.get("_range_end")] : []
	]
);

const Splits = new Map;
const Visited = new Set(Roots);
const Pending = [...Roots];

while(Pending.length) {
	WalkLeading(
		Grammar.rules[Pending.pop()],
		new Set,
		(Value, Follow) => {
			for(const Operator of Strings) {
				if(Operator.length > Value.length && Operator.startsWith(Value) && Follow.has(Operator.slice(Value.length))) {
					Splits.set(Operator, Value);
				}
			}
		},
		Name => {
			if(!Visited.has(Name) && Grammar.rules[Name] !== undefined) {
				Visited.add(Name);
				Pending.push(Name);
			}
		}
	);
}

// 分けない長いトークンが演算子を延長する場合は，其のトークンを読む為に演算子も１つのトークンとして読み，元の木を保つ
for(const Operator of [...Splits.keys()]) {
	if([...Strings].some(Other => Other.length > Operator.length && Other.startsWith(Operator) && !Splits.has(Other))) {
		Splits.delete(Operator);
	}
}

// 元の文法で左の被演算子の式に続くトークン（二項演算子・呼出・添字等）と，元の文法が優先順位で読み分けるトークン
const OperatorTokens = new Set;
const PresetTokens = new Map;

/**
 * 元の文法で左の被演算子の式に続くトークンと，優先順位を付けたトークンを集める
 * 規則の大きさ N とトークンの数 T に対して O(N T)
 * @param {object} Rule 文法の規則
 */
function CollectOperators(Rule) {
	// 優先順位を付けたトークンの収集
	if(Rule.type === "TOKEN" && Rule.content.type === "PREC" && Rule.content.content.type === "STRING") {
		PresetTokens.set(Rule.content.content.value, Math.max(PresetTokens.get(Rule.content.content.value) ?? 0, Rule.content.value));
	}
	if(
		Rule.type === "SEQ" && UnwrapField(Rule.members[0]).type === "SYMBOL" && UnwrapField(Rule.members[0]).name === "_expression"
	) FirstOf({type: "SEQ", members: Rule.members.slice(1)}).forEach(Value => OperatorTokens.add(Value));
	if(Rule.content !== undefined) CollectOperators(Rule.content);
	Rule.members?.forEach(CollectOperators);
	// 終了
	return;
}

/**
 * フィールドの名前と優先順位の指定を外す
 * ネストの深さ D に対して O(D)
 * @param {object} Rule 文法の規則
 * @return {object} 内側の規則
 */
function UnwrapField(Rule) {
	// 最も内側の規則の返戻
	return Rule.type === "FIELD" || Rule.type.startsWith("PREC") ? UnwrapField(Rule.content) : Rule;
}

Object.values(OriginalRules).forEach(CollectOperators);

// 値の先頭に来て，値の無い語の後で演算子としても読めるトークンは，語の後では値の先頭として読む
const LeadingTokens = new Set;

for(const Name of Visited) WalkLeading(Grammar.rules[Name], new Set, Value => LeadingTokens.add(Value), () => undefined);

const SplitHeads = new Set([...Splits.values(), ...[...LeadingTokens].filter(Value => OperatorTokens.has(Value))]);
// 分けるトークンの優先順位は，元の文法が綴りに付けた優先順位より高くする
const PreferredPrecedence = Math.max(0, ...[...SplitHeads].map(Value => PresetTokens.get(Value) ?? 0)) + 1;

// 分ける先頭のトークンより長く，値の先頭に分けれないトークンは，従来通り１つのトークンとして読む
const KeptOperators = new Set(
	[...Strings].filter(
		Operator => !Splits.has(Operator) && OperatorTokens.has(Operator) &&
		[...SplitHeads].some(Value => Operator.length > Value.length && Operator.startsWith(Value))
	)
);

/**
 * トークンの優先順位を上げ，同じ位置で一致する優先順位の低いトークンより先に読む
 * O(1)
 * @param {string} Value トークンの文字列
 * @param {number} Precedence トークンの優先順位
 * @return {object} 優先順位を上げた無名のトークン
 */
function PreferredToken(Value, Precedence = PreferredPrecedence) {
	// 元の名前の無名のトークンの返戻
	return {
		type: "ALIAS",
		content: {type: "TOKEN", content: {type: "PREC", value: Precedence, content: {type: "STRING", value: Value}}},
		named: false,
		value: Value
	};
}

/**
 * 規則の中の指定のトークンを，優先順位を上げたトークンへ置き換える
 * 規則の大きさ N に対して O(N)
 * @param {object} Rule 文法の規則
 * @return {object} 置き換えた規則
 */
function PreferTokens(Rule) {
	// 置き換えたトークンの返戻
	if(Rule.type === "STRING") return KeptOperators.has(Rule.value) ? PreferredToken(Rule.value) : Rule;
	// 元の文法が優先順位を付けた綴りのトークンは，分けるトークン・延長するトークンとの順序を保つ為，其の上へ移したトークンの返戻
	if(Rule.type === "TOKEN" && Rule.content.type === "PREC" && Rule.content.content.type === "STRING") {
		return {...Rule, content: {...Rule.content, value: Rule.content.value + PreferredPrecedence}};
	}
	// トークンの内部を変えない場合の返戻
	if(Rule.type === "TOKEN" || Rule.type === "IMMEDIATE_TOKEN") return Rule;
	// 内側の規則を置き換えた規則の返戻
	return {
		...Rule,
		...Rule.content && {content: PreferTokens(Rule.content)},
		...Rule.members && {members: Rule.members.map(PreferTokens)}
	};
}

// 値の先頭に分けれない長いトークンの優先
for(const Name of Object.keys(Grammar.rules)) Grammar.rules[Name] = PreferTokens(Grammar.rules[Name]);

// 値の先頭で分けるトークンを含む規則のコピー
const Copies = new Map;

/**
 * 規則の先頭の位置に在る分けるトークンだけを，優先順位を上げたトークンへ置き換える
 * コピーする規則の総量 N に対して O(N)
 * @param {object} Rule 文法の規則
 * @return {object} 先頭を置き換えた規則，置き換えるトークンが先頭に来なければ元の規則
 */
function LeadRule(Rule) {
	// 先頭を変えない規則の返戻
	if(![...FirstOf(Rule)].some(Value => SplitHeads.has(Value))) return Rule;
	switch(Rule.type) {
	case "STRING":
		// 分けるトークンの返戻
		return PreferredToken(Rule.value);
	case "SYMBOL":
		// 名前の規則のコピーの返戻
		return Rule.name.startsWith("_") || Roots.has(Rule.name) ?
		{type: "SYMBOL", name: LeadCopy(Rule.name)} :
		{type: "ALIAS", content: {type: "SYMBOL", name: LeadCopy(Rule.name)}, named: true, value: Rule.name};
	case "ALIAS":
		// 別名の内側の規則のコピーの返戻
		return {
			...Rule,
			content: Rule.content.type === "SYMBOL" ? {type: "SYMBOL", name: LeadCopy(Rule.content.name)} : LeadRule(Rule.content)
		};
	case "SEQ":
		{
			const Members = [...Rule.members];
			for(const [Index, Member] of Members.entries()) {
				Members[Index] = LeadRule(Member);
				if(!IsNullable(Member)) break;
			}
			// 先頭の要素を置き換えた並びの返戻
			return {...Rule, members: Members};
		}
	case "CHOICE":
		// 各選択肢を置き換えた選択の返戻
		return {...Rule, members: Rule.members.map(LeadRule)};
	case "REPEAT":
		// 最初の繰返だけを置き換えた繰返の返戻
		return {type: "CHOICE", members: [{type: "SEQ", members: [LeadRule(Rule.content), Rule]}, {type: "BLANK"}]};
	case "REPEAT1":
		// 最初の繰返だけを置き換えた繰返の返戻
		return {type: "SEQ", members: [LeadRule(Rule.content), {type: "REPEAT", content: Rule.content}]};
	}
	// 内側の規則を置き換えた規則の返戻
	return {...Rule, content: LeadRule(Rule.content)};
}

/**
 * 名前の規則の先頭を置き換えたコピーを作り，其の名前を返す
 * コピーする規則の総量 N に対して O(N)
 * @param {string} Name コピーする規則の名前
 * @return {string} コピーの名前，値の規則は元の名前
 */
function LeadCopy(Name) {
	// 先頭を其の場で置き換える値の規則の返戻
	if(Roots.has(Name)) return Name;
	if(!Copies.has(Name)) {
		Copies.set(Name, "_leading_" + Name);
		Grammar.rules["_leading_" + Name] = LeadRule(Grammar.rules[Name]);
		if(Grammar.inline.includes(Name)) Grammar.inline.push("_leading_" + Name);
	}
	// コピーの名前の返戻
	return Copies.get(Name);
}

// 値の規則の先頭の置換と，値の衝突の宣言のコピーへの付替
for(const Name of Roots) Grammar.rules[Name] = LeadRule(Grammar.rules[Name]);

const OriginalConflicts = [...Grammar.conflicts];

Grammar.conflicts = [];

for(const Conflict of [...OriginalConflicts, ...ValueConflicts]) {
	let Variants = [[]];
	for(const Name of Conflict) {
		Variants = Variants.flatMap(Prefix => [[...Prefix, Name], ...Copies.has(Name) ? [[...Prefix, Copies.get(Name)]] : []]);
	}
	Grammar.conflicts.push(...Variants);
}

// 語の値付の形は，値の先頭の式と語自体を左の被演算子とする式の両方を残す
for(const Name of KeywordNames) for(const Rule of [Name, ...OpenCopies.has(Name) ? [OpenCopies.get(Name)] : []]) {
	const Expression = OpenCopies.get("_expression_except_range");
	Grammar.conflicts.push([Copies.get(Expression) ?? Expression, Rule]);
	// 値の無い形が優先順位を持たない語は，値の無い形と波括弧の値の形の両方を残す
	if(BarePrecedenceless.has(Name)) Grammar.conflicts.push([Rule]);
}

// 先頭を置き換えたコピーは元の規則と同じ木を作る為，同じ位置で両方が成り立つ時は両方を残す
for(const [Name, Copy] of Copies) Grammar.conflicts.push([Name, Copy]);

// 左辺の無い範囲（`let` の値・範囲の右辺）と，左辺の在る範囲・範囲を除く式の読分を，値の中の位置と値の先頭のコピーでも両方残す
// `let` の値の後の `&&` は右辺の先頭として分けて読む為，右辺の読みだけが残る
for(
	const Conflict of [
		["range_expression", "_prefix_range_expression"],
		["_expression", "range_expression", "_prefix_range_expression"]
	]
) {
	Grammar.conflicts.push(
		...Conflict.reduce(
			(Variants, Name) => Variants.flatMap(
				Prefix => [Name, ...OpenCopies.has(Name) ? [OpenCopies.get(Name)] : []].flatMap(
					Copy => [Copy, ...Copies.has(Copy) ? [Copies.get(Copy)] : []]
				).map(Copy => [...Prefix, Copy])
			),
			[[]]
		)
	);
}

// 古いバージョンの `try!` もマクロとして読み，`try` ブロックの構文を変えない
Grammar.rules.macro_invocation.members[0].content.members.push(
	{type: "ALIAS", content: {type: "STRING", value: "try"}, named: true, value: "identifier"}
);

// 文の位置のブロックで終わる式は，後に `.` か `?` が続かなければ其処で文を終え，`match` の腕の値も同じく腕を終える
// 次の文・腕の先頭のクロージャ・参照・修飾した型は，ブロックを左の被演算子とする `||`・`&&`・`<<` でなく，先頭のトークンに分けて読む
// 式の途中のブロックの後には文・腕が始まらない為，演算子の読みは変わらない
for(
	const [Name, Token] of [
		["closure_parameters", PreferredToken("|")],
		["reference_expression", PreferredToken("&")],
		["reference_pattern", PreferredToken("&")],
		// 式・パターンと同じ位置に始まる型・レシーバーと仮引数の並びも，同じトークンで始める (`fn alpha(&self)`, `impl<T> Alpha<T> {}`)
		["reference_type", PreferredToken("&")],
		["self_parameter", PreferredToken("&")],
		// `<<` は，代入の `<<=` と共に１つのトークンとして優先する為，其の上に置く
		["bracketed_type", PreferredToken("<", PreferredPrecedence + 1)],
		["type_parameters", PreferredToken("<", PreferredPrecedence + 1)]
	]
) for(const Rule of [Name, ...OpenCopies.has(Name) ? [OpenCopies.get(Name)] : []]) {
	const {members: Members} = UnwrapPrecedence(Grammar.rules[Rule]);
	// 省略出来る先頭のトークンは，選択肢の中で置き換える
	const Heads = Members[0].type === "CHOICE" ? Members[0].members : Members;
	AssertGrammarShape(Heads[0], {type: "STRING", value: Token.value}, "grammar.rules." + Rule);
	Heads[0] = Token;
}

{
	// 文の先頭の波括弧のマクロも，ブロックで終わる式と同じく文を終える (`alpha! { beta }` の次の行の `*count = 1;`)
	// 他の括弧のマクロは `;` が続く時だけ文と為り，後の演算子を式の続きとして読む (`alpha!(beta) || count;`)
	const [Name, Mark, Tokens] = Grammar.rules.macro_invocation.members;
	const Braces = Grammar.rules.delim_token_tree.members[2];
	AssertGrammarShape(Braces, {members: [{type: "STRING", value: "{"}, {}, {}]}, "grammar.rules.delim_token_tree");
	Grammar.rules._brace_token_tree = {type: "PREC", value: 1, content: Braces};
	Grammar.rules._brace_macro_invocation =
	{type: "SEQ", members: [Name, Mark, {...Tokens, content: {type: "SYMBOL", name: "_brace_token_tree"}}]};
	const Statement =
	{type: "ALIAS", content: {type: "SYMBOL", name: "_brace_macro_invocation"}, named: true, value: "macro_invocation"};
	const [Expression, Declaration] = Grammar.rules._statement.members;
	AssertGrammarShape(Declaration, {type: "SYMBOL", name: "_declaration_statement"}, "grammar.rules._statement");
	const Items = Grammar.rules._declaration_statement.members;
	const Macro = Items.find(Member => Member.name === "macro_invocation");
	AssertGrammarShape(Macro, {type: "SYMBOL"}, "grammar.rules._declaration_statement.macro_invocation");
	Grammar.rules._statement.members = [Expression, ...Items.map(Member => Member === Macro ? Statement : Member)];
	// ファイルの最上位は，項目の並びと同じく，`;` の無い他の括弧のマクロも元の文法の儘読む
	const Contents = Grammar.rules.source_file.members[1];
	AssertGrammarShape(Contents, {type: "REPEAT", content: {type: "SYMBOL", name: "_statement"}}, "grammar.rules.source_file");
	Contents.content = {type: "CHOICE", members: [Contents.content, Macro]};
	// 直後の `;` は空文でなく，元の文法と同じく式の文の終わりとする
	Grammar.rules.expression_statement.members.push(
		{type: "PREC", value: 1, content: {type: "SEQ", members: [Statement, {type: "STRING", value: ";"}]}}
	);
}

// 文脈に依り名前に為る語は，単独の型を表す時も識別子と同じ型名として読む
AssertGrammarShape(
	Grammar.rules._reserved_identifier,
	{type: "ALIAS", content: {type: "CHOICE"}, named: true, value: "identifier"},
	"grammar.rules._reserved_identifier"
);

const TypeName = Grammar.rules._type_identifier;

AssertGrammarShape(
	TypeName,
	{type: "ALIAS", content: {type: "SYMBOL", name: "identifier"}, named: true, value: "type_identifier"},
	"grammar.rules._type_identifier"
);

Grammar.rules._type.members.push({...TypeName, content: Grammar.rules._reserved_identifier.content});
// 文脈に依り名前に為る語（`default`, `union` 等）は，マクロのトークン列の中では項目の構文を持たない為，式の中と同じく名前として読む (`X::default()`)
AssertGrammarShape(Grammar.rules._non_special_token, {type: "CHOICE"}, "grammar.rules._non_special_token");

const ContextualWords = new Set(Grammar.rules._reserved_identifier.content.members.map(Word => Word.value));
const MacroTokens = Grammar.rules._non_special_token.members.filter(Token => !ContextualWords.has(Token.value));

Grammar.rules._non_special_token.members = [...MacroTokens, {type: "SYMBOL", name: "_reserved_identifier"}];

// マクロの繰返の区切は，囲みと繰返の演算子を除く１つのトークンで，前後の空白とコメントを含まない (`$($alpha:expr), // beta`)
const SeparatorMarks = Grammar.rules._non_special_token.members.find(Token => Token.type === "PREC_RIGHT");

AssertGrammarShape(
	SeparatorMarks,
	{type: "PREC_RIGHT", value: 0, content: {type: "REPEAT1", content: {type: "CHOICE"}}},
	"grammar.rules._non_special_token.members"
);

const SeparatorTokens = [
	...Grammar.rules._non_special_token.members.filter(Token => Token !== SeparatorMarks && Token.value !== "'"),
	{type: "SYMBOL", name: "lifetime"},
	...SeparatorMarks.content.content.members.filter(Mark => !["*", "+", "?"].includes(Mark.value)),
	{type: "STRING", value: "$"},
	// 型引数の負の数値 (`Beta<-2>`) も `<-` で始まる為，密着した２つの記号として読む
	{type: "SEQ", members: [{type: "STRING", value: "<"}, {type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "-"}}]}
];

["token_repetition", "token_repetition_pattern"].forEach(
	Name => {
		const Separator = Grammar.rules[Name].members[4];
		AssertGrammarShape(
			Separator,
			{type: "CHOICE", members: [{type: "PATTERN", value: "[^+*?]+"}, {type: "BLANK"}]},
			"grammar.rules." + Name
		);
		Separator.members.splice(0, 1, ...SeparatorTokens);
	}
);

// リテラルの接尾辞は，型の名前に限らず任意の識別子を読む（型でない接尾辞は構文解析の後にエラーと為り，マクロには１つのトークンとして渡る）
const LiteralSuffix = {type: "PATTERN", value: "[_\\p{XID_Start}]\\p{XID_Continue}*"};
const IntegerLiteral = Grammar.rules.integer_literal.content;

AssertGrammarShape(
	IntegerLiteral,
	{type: "SEQ", members: [{type: "CHOICE"}, {type: "CHOICE", members: [{type: "CHOICE"}, {type: "BLANK"}]}]},
	"grammar.rules.integer_literal.content"
);

AssertGrammarShape(
	Grammar.rules.char_literal,
	{
		type: "TOKEN",
		content:
		{type: "SEQ", members: [{type: "CHOICE"}, {type: "STRING", value: "'"}, {type: "CHOICE"}, {type: "STRING", value: "'"}]}
	},
	"grammar.rules.char_literal"
);

IntegerLiteral.members[1].members[0] = LiteralSuffix;
Grammar.rules.char_literal.content.members.push({type: "CHOICE", members: [LiteralSuffix, {type: "BLANK"}]});
// 属性は其れが直接付くフィールドパターンに所属させる
Grammar.rules.field_pattern.members.unshift({type: "REPEAT", content: {type: "SYMBOL", name: "attribute_item"}});

// 外部スキャナーが読む小数・文字列の後の接尾辞も，任意の識別子を読む
// ブロックコメントの記号は，狭い型へ縮めないコードポイントで判定する（`į` の下位８ビットは `/` と同じ）
// 続く `/` の２字目以降も，内側のコメントの開きの候補とする (`/*//**/ alpha */`)
const ScannerPath = Path.join(Path.dirname(Src), "scanner.c");
let Scanner;

if(FileSystem.existsSync(ScannerPath)) {
	Scanner = FileSystem.readFileSync(ScannerPath, "UTF-8").replace(/\r\n?/g, "\n");
	const Replacements = [
		[
			"static inline bool process_string(TSLexer *lexer) {\n",
			"static inline void process_suffix(TSLexer *lexer) {\n    if (iswdigit(lexer->lookahead)) {\n        return;\n    }\n" +
			"    while (iswalnum(lexer->lookahead) || lexer->lookahead == '_') {\n        advance(lexer);\n    }\n}\n\n" +
			"static inline bool process_string(TSLexer *lexer) {\n"
		],
		[
			"    if (lexer->lookahead != 'u' && lexer->lookahead != 'i' && lexer->lookahead != 'f') {\n        return true;\n    }\n" +
			"    advance(lexer);\n    if (!iswdigit(lexer->lookahead)) {\n        return true;\n    }\n\n" +
			"    while (iswdigit(lexer->lookahead)) {\n        advance(lexer);\n    }\n",
			"    process_suffix(lexer);\n"
		],
		[
			"    lexer->result_symbol = RAW_STRING_LITERAL_END;\n",
			"    process_suffix(lexer);\n    lexer->result_symbol = RAW_STRING_LITERAL_END;\n"
		],
		[
			"        lexer->result_symbol = STRING_CLOSE;\n",
			"        process_suffix(lexer);\n        lexer->result_symbol = STRING_CLOSE;\n"
		],
		[
			"process_left_forward_slash(BlockCommentProcessing *processing, char current) {\n    if (current == '*') {\n" +
			"        processing->nestingDepth += 1;\n    }\n    processing->state = Continuing;\n",
			"process_left_forward_slash(BlockCommentProcessing *processing, int32_t current) {\n    if (current == '*') {\n" +
			"        processing->nestingDepth += 1;\n    }\n    processing->state = current == '/' ? LeftForwardSlash : Continuing;\n"
		],
		[
			"process_left_asterisk(BlockCommentProcessing *processing, char current, TSLexer *lexer) {\n",
			"process_left_asterisk(BlockCommentProcessing *processing, int32_t current, TSLexer *lexer) {\n"
		],
		[
			"process_continuing(BlockCommentProcessing *processing, char current) {\n",
			"process_continuing(BlockCommentProcessing *processing, int32_t current) {\n"
		],
		["    ERROR_SENTINEL\n", "    ERROR_SENTINEL,\n    SHEBANG\n"],
		[
			"bool tree_sitter_rust_external_scanner_scan(",
			String.raw`/// Skips a comment other than a documentation comment, from after its first slash. Returns whether it was one.
static bool skip_comment(TSLexer *lexer, bool *is_line_ended) {
    if (lexer->lookahead == '/') {
        unsigned count = 1;
        for (; lexer->lookahead == '/'; count++) advance(lexer);
        if (count == 3 || (count == 2 && lexer->lookahead == '!')) return false;
        while (lexer->lookahead != '\n' && !lexer->eof(lexer)) advance(lexer);
        return true;
    }
    if (lexer->lookahead != '*') return false;
    unsigned stars = 0, depth = 1;
    for (; lexer->lookahead == '*'; stars++) advance(lexer);
    if (stars == 1 ? lexer->lookahead == '!' : stars == 2 && lexer->lookahead != '/') return false;
    int32_t previous = stars > 1 ? '*' : 0;
    while (!lexer->eof(lexer)) {
        int32_t current = lexer->lookahead;
        advance(lexer);
        if (current == '\n' && !*is_line_ended) {
            *is_line_ended = true;
            lexer->mark_end(lexer);
        }
        if (previous == '*' && current == '/') {
            if (--depth == 0) return true;
            current = 0;
        } else if (previous == '/' && current == '*') {
            depth++;
            current = 0;
        }
        previous = current;
    }
    return false;
}

/// The first line is a shebang unless a bracket follows its marker after whitespace and comments.
static bool process_shebang(TSLexer *lexer) {
    advance(lexer);
    if (lexer->lookahead != '!') return false;
    advance(lexer);
    lexer->result_symbol = SHEBANG;
    bool is_line_ended = false, is_open = true;
    while (is_open) {
        int32_t current = lexer->lookahead;
        if (current == '[') return false;
        is_open = current == '/' || iswspace(current);
        if (is_open) advance(lexer);
        if (current == '\n' && !is_line_ended) {
            is_line_ended = true;
            lexer->mark_end(lexer);
        }
        if (current == '/') is_open = skip_comment(lexer, &is_line_ended);
    }
    while (!is_line_ended && !lexer->eof(lexer)) {
        is_line_ended = lexer->lookahead == '\n';
        advance(lexer);
        if (is_line_ended) lexer->mark_end(lexer);
    }
    return is_line_ended;
}

` + "bool tree_sitter_rust_external_scanner_scan("
		],
		[
			"    Scanner *scanner = (Scanner *)payload;\n\n    if (valid_symbols[BLOCK_COMMENT_CONTENT] ||",
			"    if (valid_symbols[SHEBANG] && lexer->lookahead == '#') {\n        return process_shebang(lexer);\n    }\n\n" +
			"    Scanner *scanner = (Scanner *)payload;\n\n    if (valid_symbols[BLOCK_COMMENT_CONTENT] ||"
		],
		["    char first = (char)lexer->lookahead;\n", "    int32_t first = lexer->lookahead;\n"],
		["            first = (char)lexer->lookahead;\n", "            first = lexer->lookahead;\n"]
	];
	for(const [Before, After] of Replacements) {
		if(Scanner.split(Before).length != 2) throw new Error("Rust scanner shape mismatch at " + Before);
		Scanner = Scanner.replace(Before, () => After);
	}
}

// 原文の先頭の `#!` の後に空白・コメントを挟んで `[` が続く物は，シバンでなく内部属性である
// 空白・コメントは次の行以降にも続く為，外部スキャナーで判定する
AssertGrammarShape(
	[Grammar.rules.shebang, Grammar.externals.at(-1)],
	[{type: "PATTERN", value: "#![\\r\\f\\t\\v ]*([^\\[\\n].*)?\\n"}, {type: "SYMBOL", name: "_error_sentinel"}],
	"grammar.rules.shebang"
);

delete Grammar.rules.shebang;
Grammar.externals.push({type: "SYMBOL", name: "shebang"});
// 拡張した文法の出力
FileSystem.mkdirSync(Output, {recursive: true});
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
