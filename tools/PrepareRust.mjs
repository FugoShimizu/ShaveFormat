import { AssertGrammarShape } from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));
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
						{ type: "STRING", value: "break" },
						{ type: "CHOICE", members: [{ type: "SYMBOL", name: "label" }, { type: "BLANK" }] },
						{ type: "CHOICE", members: [{ type: "SYMBOL", name: "_expression" }, { type: "BLANK" }] }
					]
				}
			},
			_expression_except_range: { type: "CHOICE" },
			_expression_ending_with_block: { type: "CHOICE" },
			struct_expression: {
				type: "SEQ",
				members: [
					{ type: "FIELD", name: "name", content: { type: "CHOICE" } },
					{ type: "FIELD", name: "body", content: { type: "SYMBOL", name: "field_initializer_list" } }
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
								{ type: "SYMBOL", name: "scoped_identifier" },
								{ type: "SYMBOL", name: "identifier" },
								{ type: "SYMBOL", name: "_reserved_identifier" }
							]
						}
					},
					{ type: "STRING", value: "!" },
					{ type: "ALIAS", content: { type: "SYMBOL", name: "delim_token_tree" }, named: true, value: "token_tree" }
				]
			},
			field_pattern: {
				type: "SEQ",
				members: [
					{ type: "CHOICE", members: [{ type: "STRING", value: "ref" }, { type: "BLANK" }] },
					{ type: "CHOICE", members: [{ type: "SYMBOL", name: "mutable_specifier" }, { type: "BLANK" }] },
					{ type: "CHOICE" }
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
								{ type: "SYMBOL", name: "_expression" },
								{
									type: "CHOICE",
									members: [{ type: "STRING", value: ".." }, { type: "STRING", value: "..." }, { type: "STRING", value: "..=" }]
								},
								{ type: "SYMBOL", name: "_expression" }
							]
						},
						{ type: "SEQ", members: [{ type: "SYMBOL", name: "_expression" }, { type: "STRING", value: ".." }] },
						{ type: "SEQ", members: [{ type: "STRING", value: ".." }, { type: "SYMBOL", name: "_expression" }] },
						{ type: "STRING", value: ".." }
					]
				}
			},
			_expression: {
				type: "CHOICE",
				members: [{ type: "SYMBOL", name: "_expression_except_range" }, { type: "SYMBOL", name: "range_expression" }]
			},
			closure_expression: {
				type: "PREC",
				content: {
					type: "SEQ",
					members: [
						{ type: "CHOICE" },
						{ type: "CHOICE" },
						{ type: "CHOICE" },
						{ type: "FIELD", name: "parameters" },
						{
							type: "CHOICE",
							members: [
								{ type: "SEQ" },
								{
									type: "FIELD",
									name: "body",
									content: { type: "CHOICE", members: [{ type: "SYMBOL", name: "_expression" }, { type: "STRING", value: "_" }] }
								}
							]
						}
					]
				}
			},
			let_condition: {
				type: "SEQ",
				members: [
					{ type: "STRING", value: "let" },
					{ type: "FIELD", name: "pattern" },
					{ type: "STRING", value: "=" },
					{ type: "FIELD", name: "value", content: { type: "PREC_LEFT", value: 3, content: { type: "SYMBOL", name: "_expression" } } }
				]
			}
		}
	},
	"grammar"
);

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

Grammar.rules._expression.members.splice(1, 0, ...RangeEnding);

// 範囲を除く式の位置は，範囲で終わり得る式も読む
Grammar.rules._expression_except_range_all =
{ type: "CHOICE", members: [{ type: "SYMBOL", name: "_expression_except_range" }, ...RangeEnding] };

Grammar.inline.push("_expression_except_range_all");

// 範囲の右辺は，値と同じく，式の先頭に来るトークンを左の範囲に続く演算子より先に右辺の始まりとして読む
// 右辺の外側の属性は，rustc の様に範囲で始まらない右辺の前だけで読む
Grammar.rules._range_end = {
	type: "CHOICE",
	members: [
		{ type: "SYMBOL", name: "_expression" },
		{
			type: "SEQ",
			members: [
				{ type: "REPEAT1", content: { type: "SYMBOL", name: "attribute_item" } },
				// 属性の後の式に続く演算子は，範囲を閉じず右辺の演算として読み，範囲より弱く結合する代入は属性の無い右辺と同じく範囲の外の演算とする
				{
					type: "PREC",
					value: -1,
					content: {
						type: "CHOICE",
						members: [
							{ type: "SYMBOL", name: "_expression_except_range" },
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
			members: [
				Start,
				{ ...Operators, members: Operators.members.filter(Operator => !IsDots(Operator)) },
				{ type: "SYMBOL", name: "_range_end" }
			]
		},
		{ ...Infix, members: [Start, Operators.members.find(IsDots), End] },
		Open,
		// 前置の範囲は包含の `..=` も読む
		{
			...Prefix,
			members:
			[{ type: "CHOICE", members: [Prefix.members[0], { type: "STRING", value: "..=" }] }, { type: "SYMBOL", name: "_range_end" }]
		},
		Full
	];
}

/**
 * 範囲より強く結合する演算の被演算子（範囲自体の左の被演算子を含む）を，範囲を除く式へ置き換える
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
		return { ...Rule, content: ExcludeRangeOperand(Rule.content, Rule.value) };
	case "CHOICE":
		// 各選択肢を置き換えた選択の返戻
		return { ...Rule, members: Rule.members.map(Member => ExcludeRangeOperand(Member, Precedence)) };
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
					const Excluded = { type: "SYMBOL", name: "_expression_except_range_all" };
					// 括弧の外の被演算子を範囲を除く式へ置き換えた要素の返戻
					return !IsOperand ? Member : Member.type === "FIELD" ? { ...Member, content: Excluded } : Excluded;
				}
			);
			// 被演算子を置き換えた並びの返戻
			return { ...Rule, members: Members };
		}
	}
	// 置き換える位置の無い規則の返戻
	return Rule;
}

// rustc は範囲より強く結合する演算の被演算子と，非結合の範囲の左の被演算子を範囲と読まない
// 元の文法が範囲を被演算子と読む形は，rustc の様に範囲を閉じて外側の演算と読むか，入力のエラーとする
const RangePrecedence = Grammar.rules.range_expression.value;

for(const Name of Object.keys(Grammar.rules)) Grammar.rules[Name] = ExcludeRangeOperand(Grammar.rules[Name], undefined);

// 範囲の右辺の範囲は，非結合の範囲の右辺として左辺の無い範囲に限る
Grammar.rules._range_end.members[0] = {
	type: "CHOICE",
	members: [
		{ type: "SYMBOL", name: "_expression_except_range_all" },
		{ type: "ALIAS", content: { type: "SYMBOL", name: "_prefix_range_expression" }, named: true, value: "range_expression" }
	]
};

// rustc は範囲を後置・二項・型変換・代入の演算の左の被演算子と読まない為，範囲で終わる語の値・クロージャの本体の後の演算子は，
// 範囲を被演算子とする演算より先に，語・クロージャを閉じた外側の演算として読む
Grammar.rules._expression.members = Grammar.rules._expression.members.map(
	Member => Member.name === "range_expression" ? { type: "PREC", value: -2, content: Member } : Member
);

// クロージャの本体の範囲は，本体の選択肢として直接読み，範囲を被演算子とする演算と読む前にクロージャを閉じる
Grammar.rules.closure_expression.content.members.at(-1).members[1].content.members.splice(
	0,
	1,
	{ type: "SYMBOL", name: "_expression_except_range_all" },
	{ type: "SYMBOL", name: "range_expression" }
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
Grammar.rules.let_condition.members.at(-1).content.content = {
	type: "CHOICE",
	members: [
		{ type: "SYMBOL", name: "_expression_except_range_all" },
		{ type: "ALIAS", content: { type: "SYMBOL", name: "_prefix_range_expression" }, named: true, value: "range_expression" }
	]
};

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
	const Body = UnwrapPrecedence(Rule), Value = JSON.stringify({ type: "SYMBOL", name: "_expression" });
	if(Body.type === "SEQ" && Body.members[0].type === "STRING") {
		const Last = Body.members.at(-1);
		if(
			Last.type === "CHOICE" && Last.members.length == 2 && JSON.stringify(Last.members[0]) === Value &&
			Last.members[1].type === "BLANK"
		) {
			const Head = Body.members.slice(0, -1);
			// 値の前の並びと，其れだけから成る値の無い形の返戻
			return { Head, Bare: Head.length == 1 ? Head[0] : { type: "SEQ", members: Head } };
		}
	}
	// 値付の形と値の無い形を並べる形
	if(Body.type === "CHOICE" && Body.members.length == 2) {
		const [Valued, Bare] = Body.members.map(UnwrapPrecedence);
		if(Valued.type === "SEQ" && Valued.members[0].type === "STRING" && JSON.stringify(Valued.members.at(-1)) === Value) {
			const Head = Valued.members.slice(0, -1);
			if(JSON.stringify(Head.length == 1 ? Head[0] : { type: "SEQ", members: Head }) === JSON.stringify(Bare)) {
				// 値の前の並びと，元の優先順位を保つ値の無い形の返戻
				return { Head, Bare: Body.members[1] };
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
					{ type: "ALIAS", content: { type: "SYMBOL", name: Name + "_struct_expression" }, named: true, value: "struct_expression" } :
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
				{ type: "SYMBOL", name: Name + "_except_range" },
				{ type: "SYMBOL", name: "range_expression" },
				{
					type: "SEQ",
					members: [
						{ type: "REPEAT1", content: { type: "SYMBOL", name: "attribute_item" } },
						{ type: "PREC", value: -1, content: { type: "SYMBOL", name: Name + "_except_range" } }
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
	if(Rule.type.startsWith("PREC")) return { ...Rule, content: ReplacePath(Rule.content, Path) };
	// `path` のフィールドを置き換えた並びの返戻
	return {
		...Rule,
		members: Rule.members.map(Member => Member.type === "FIELD" && Member.name === "path" ? { ...Member, content: Path } : Member)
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
	if(Rule.type === "CHOICE") return { ...Rule, members: Rule.members.map(Member => CopyStructName(Member, Prefix, Copy)) };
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
	return Rule.type === "ALIAS" ? { ...Rule, content: { type: "SYMBOL", name: Prefix + Symbol.name } } : {
		type: "ALIAS",
		content: { type: "SYMBOL", name: Prefix + Symbol.name },
		named: !Symbol.name.startsWith("_"),
		value: Symbol.name
	};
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
		Copied => ({ type: "PREC", value: MaxPrecedence + 1, content: UnwrapPrecedence(Copied) })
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
				Member => Member.type === "FIELD" && Member.name === "name" ? { ...Member, content: RaiseStructName(Member.content) } : Member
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
	const { Head, Bare } = Forms;
	// 値の波括弧と本体の双方が成立する場合は値を優先し，パスに続く波括弧は rustc の様に値の構造体リテラルとして読む
	Grammar.rules[Name] = {
		type: "CHOICE",
		members: [
			{
				type: "PREC_DYNAMIC",
				value: 1,
				content: { type: "PREC_RIGHT", value: 0, content: { type: "SEQ", members: [...Head, { type: "SYMBOL", name: "_open_value" }] } }
			},
			{
				type: "PREC_DYNAMIC",
				value: -1,
				content: { type: "PREC_LEFT", value: 0, content: { type: "SEQ", members: [...Head, { type: "SYMBOL", name: "block" }] } }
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
		{ ...Rule, content: MapOpenPositions(Rule.content, Visit) } :
		Visit(Rule);
	case "SEQ":
		{
			let Depth = 0;
			const Members = [...Rule.members];
			for(const [Index, Member] of Rule.members.entries()) {
				if(!Depth && !FirstOf({ type: "SEQ", members: Rule.members.slice(Index + 1) }).has("{")) {
					Members[Index] = MapOpenPositions(Member, Visit);
				}
				if(Member.type === "STRING" && ["(", "[", "{"].includes(Member.value)) ++Depth;
				if(Member.type === "STRING" && [")", "]", "}"].includes(Member.value)) --Depth;
			}
			// 位置を置き換えた並びの返戻
			return { ...Rule, members: Members };
		}
	case "CHOICE":
		// 各選択肢を置き換えた選択の返戻
		return { ...Rule, members: Rule.members.map(Member => MapOpenPositions(Member, Visit)) };
	case "TOKEN":
	case "IMMEDIATE_TOKEN":
	case "PATTERN":
	case "STRING":
	case "BLANK":
		// トークンの返戻
		return Rule;
	}
	// 内側の規則を置き換えた規則の返戻
	return { ...Rule, content: MapOpenPositions(Rule.content, Visit) };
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
					content: { type: "SYMBOL", name: "_open_value_struct_expression" },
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
			return Position.type === "ALIAS" ?
			{ ...Position, content: { type: "SYMBOL", name: OpenCopies.get(Name) } } :
			Name.startsWith("_") ?
			{ type: "SYMBOL", name: OpenCopies.get(Name) } :
			{ type: "ALIAS", content: { type: "SYMBOL", name: OpenCopies.get(Name) }, named: true, value: Name };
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
			const Rest = { type: "SEQ", members: Rule.members.slice(Index + 1) }, After = FirstOf(Rest);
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
	) FirstOf({ type: "SEQ", members: Rule.members.slice(1) }).forEach(Value => OperatorTokens.add(Value));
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
 * @return {object} 優先順位を上げた無名のトークン
 */
function PreferredToken(Value) {
	// 元の名前の無名のトークンの返戻
	return {
		type: "ALIAS",
		content: { type: "TOKEN", content: { type: "PREC", value: PreferredPrecedence, content: { type: "STRING", value: Value } } },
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
		return { ...Rule, content: { ...Rule.content, value: Rule.content.value + PreferredPrecedence } };
	}
	// トークンの内部を変えない場合の返戻
	if(Rule.type === "TOKEN" || Rule.type === "IMMEDIATE_TOKEN") return Rule;
	// 内側の規則を置き換えた規則の返戻
	return {
		...Rule,
		...Rule.content && { content: PreferTokens(Rule.content) },
		...Rule.members && { members: Rule.members.map(PreferTokens) }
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
		{ type: "SYMBOL", name: LeadCopy(Rule.name) } :
		{ type: "ALIAS", content: { type: "SYMBOL", name: LeadCopy(Rule.name) }, named: true, value: Rule.name };
	case "ALIAS":
		// 別名の内側の規則のコピーの返戻
		return {
			...Rule,
			content: Rule.content.type === "SYMBOL" ? { type: "SYMBOL", name: LeadCopy(Rule.content.name) } : LeadRule(Rule.content)
		};
	case "SEQ":
		{
			const Members = [...Rule.members];
			for(const [Index, Member] of Members.entries()) {
				Members[Index] = LeadRule(Member);
				if(!IsNullable(Member)) break;
			}
			// 先頭の要素を置き換えた並びの返戻
			return { ...Rule, members: Members };
		}
	case "CHOICE":
		// 各選択肢を置き換えた選択の返戻
		return { ...Rule, members: Rule.members.map(LeadRule) };
	case "REPEAT":
		// 最初の繰返だけを置き換えた繰返の返戻
		return { type: "CHOICE", members: [{ type: "SEQ", members: [LeadRule(Rule.content), Rule] }, { type: "BLANK" }] };
	case "REPEAT1":
		// 最初の繰返だけを置き換えた繰返の返戻
		return { type: "SEQ", members: [LeadRule(Rule.content), { type: "REPEAT", content: Rule.content }] };
	}
	// 内側の規則を置き換えた規則の返戻
	return { ...Rule, content: LeadRule(Rule.content) };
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

// 左辺の無い範囲（`let` の値・範囲の右辺）と，左辺の在る範囲・範囲を除く式の読み分けを，値の中の位置と値の先頭のコピーでも両方残す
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
	{ type: "ALIAS", content: { type: "STRING", value: "try" }, named: true, value: "identifier" }
);

// 属性は其れが直接付くフィールドパターンに所属させる
Grammar.rules.field_pattern.members.unshift({ type: "REPEAT", content: { type: "SYMBOL", name: "attribute_item" } });
// 拡張した文法の出力
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");
