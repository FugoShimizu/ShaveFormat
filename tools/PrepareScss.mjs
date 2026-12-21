import { AssertGrammarShape } from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// キーフレームの位置として読む指数付の数値の記法
const NumPattern = "[+-]?(?:[0-9]*\\.[0-9]+(?:[eE][+-]?[0-9]+)?|[0-9]+[eE][+-]?[0-9]+)";
// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));

// 文法の更新で位置・型・参照先が変わった場合は，編集を始める前に失敗させる
AssertGrammarShape(
	Grammar,
	{
		name: "scss",
		externals: [
			{ type: "SYMBOL", name: "_descendant_operator" },
			{ type: "SYMBOL", name: "_pseudo_class_selector_colon" },
			{ type: "SYMBOL", name: "__error_recovery" },
			{ type: "SYMBOL", name: "_concat" }
		],
		rules: {
			float_value: { type: "SEQ", members: [{ type: "TOKEN", content: { type: "SEQ" } }, { type: "CHOICE" }] },
			keyframe_block: {
				type: "SEQ",
				members: [
					{
						type: "CHOICE",
						members: [{ type: "SYMBOL", name: "from" }, { type: "SYMBOL", name: "to" }, { type: "SYMBOL", name: "integer_value" }]
					},
					{ type: "SYMBOL", name: "block" }
				]
			},
			identifier: { type: "PATTERN" },
			important: { type: "STRING", value: "!important" },
			attribute_selector: {
				type: "SEQ",
				members: [
					{ type: "CHOICE" },
					{ type: "STRING", value: "[" },
					{
						type: "ALIAS",
						named: true,
						value: "attribute_name",
						content: { type: "CHOICE", members: [{ type: "SYMBOL", name: "identifier" }, { type: "SYMBOL", name: "namespace_selector" }] }
					},
					{ type: "CHOICE" },
					{ type: "STRING", value: "]" }
				]
			},
			declaration: {
				type: "SEQ",
				members: [
					{ type: "ALIAS", value: "property_name" },
					{ type: "STRING", value: ":" },
					{ type: "SYMBOL", name: "_value" },
					{ type: "REPEAT" },
					{ type: "CHOICE", members: [{ type: "SYMBOL", name: "important" }, { type: "BLANK" }] },
					{ type: "STRING", value: ";" }
				]
			},
			last_declaration: {
				type: "PREC",
				content: {
					type: "SEQ",
					members: [
						{ type: "ALIAS", value: "property_name" },
						{ type: "STRING", value: ":" },
						{ type: "SYMBOL", name: "_value" },
						{ type: "REPEAT" },
						{ type: "CHOICE", members: [{ type: "SYMBOL", name: "important" }, { type: "BLANK" }] }
					]
				}
			},
			forward_statement: {
				type: "SEQ",
				members: [{ type: "STRING", value: "@forward" }, { type: "SYMBOL", name: "_value" }, { type: "STRING", value: ";" }]
			},
			use_statement: {
				type: "SEQ",
				members: [{ type: "STRING", value: "@use" }, { type: "SYMBOL", name: "_value" }, { type: "STRING", value: ";" }]
			},
			include_statement: {
				type: "SEQ",
				members: [{ type: "STRING", value: "@include" }, { type: "SYMBOL", name: "identifier" }, { type: "CHOICE" }, { type: "CHOICE" }]
			},
			selectors: {
				type: "SEQ",
				members: [
					{ type: "SYMBOL", name: "_selector" },
					{ type: "REPEAT", content: { type: "SEQ", members: [{ type: "STRING", value: "," }, { type: "SYMBOL", name: "_selector" }] } }
				]
			},
			pseudo_class_selector: {
				type: "SEQ",
				members: [
					{ type: "CHOICE" },
					{ type: "ALIAS", value: ":" },
					{
						type: "ALIAS",
						value: "class_name",
						content:
						{ type: "CHOICE", members: [{ type: "SYMBOL", name: "identifier" }, { type: "SYMBOL", name: "_concatenated_identifier" }] }
					},
					{
						type: "CHOICE",
						members: [{ type: "ALIAS", value: "arguments", content: { type: "SYMBOL", name: "pseudo_class_arguments" } }, { type: "BLANK" }]
					}
				]
			},
			_selector: {
				type: "CHOICE",
				members: [
					{ type: "CHOICE" },
					{ type: "ALIAS", value: "tag_name", content: { type: "SYMBOL", name: "_concatenated_identifier" } },
					{ type: "SYMBOL", name: "placeholder" }
				]
			},
			at_rule: {
				type: "SEQ",
				members: [
					{ type: "SYMBOL", name: "at_keyword" },
					{
						type: "CHOICE",
						members: [
							{
								type: "SEQ",
								members: [
									{ type: "SYMBOL", name: "_query" },
									{ type: "REPEAT", content: { type: "SEQ", members: [{ type: "STRING", value: "," }, { type: "SYMBOL", name: "_query" }] } }
								]
							},
							{ type: "BLANK" }
						]
					},
					{ type: "CHOICE" }
				]
			},
			parameter: { type: "SEQ", members: [{ type: "SYMBOL", name: "variable" }, { type: "CHOICE" }] },
			postcss_statement: {
				type: "PREC",
				value: -1,
				content: {
					type: "SEQ",
					members: [
						{ type: "SYMBOL", name: "at_keyword" },
						{ type: "REPEAT", content: { type: "SYMBOL", name: "_value" } },
						{ type: "STRING", value: ";" }
					]
				}
			},
			_value: { type: "CHOICE", members: [{ type: "PREC" }, { type: "PREC" }, { type: "SYMBOL", name: "variable" }] }
		}
	},
	"grammar"
);

AssertGrammarShape(
	Grammar.rules.rule_set,
	{ type: "SEQ", members: [{ type: "SYMBOL", name: "selectors" }, { type: "SYMBOL", name: "block" }] },
	"grammar.rules.rule_set"
);

AssertGrammarShape(
	Grammar.rules.stylesheet,
	{ type: "REPEAT", content: { type: "SYMBOL", name: "_top_level_item" } },
	"grammar.rules.stylesheet"
);

// 追加する規則の接続先も，編集前の子の位置と種類を照合する
AssertGrammarShape(
	Grammar.rules.block,
	{
		type: "SEQ",
		members: [
			{ type: "STRING", value: "{" },
			{ type: "REPEAT", content: { type: "SYMBOL", name: "_block_item" } },
			{
				type: "CHOICE",
				members:
				[{ type: "ALIAS", content: { type: "SYMBOL", name: "last_declaration" }, named: true, value: "declaration" }, { type: "BLANK" }]
			},
			{ type: "STRING", value: "}" }
		]
	},
	"grammar.rules.block"
);

for(const Name of ["_block_item", "_query"]) {
	AssertGrammarShape(Grammar.rules[Name], { type: "CHOICE" }, `grammar.rules.${Name}`);
}

AssertGrammarShape(Grammar.rules.at_keyword, { type: "PATTERN" }, "grammar.rules.at_keyword");

AssertGrammarShape(
	Grammar.rules.call_expression,
	{
		type: "SEQ",
		members: [
			{
				type: "ALIAS",
				value: "function_name",
				content: { type: "CHOICE", members: [{ type: "SYMBOL", name: "identifier" }, { type: "SYMBOL", name: "plain_value" }] }
			},
			{ type: "SYMBOL", name: "arguments" }
		]
	},
	"grammar.rules.call_expression"
);

AssertGrammarShape(
	Grammar.rules.postcss_statement,
	{
		type: "PREC",
		value: -1,
		content: {
			type: "SEQ",
			members: [
				{ type: "SYMBOL", name: "at_keyword" },
				{ type: "REPEAT", content: { type: "SYMBOL", name: "_value" } },
				{ type: "STRING", value: ";" }
			]
		}
	},
	"grammar.rules.postcss_statement"
);

AssertGrammarShape(
	Grammar.rules.attribute_selector.members[3],
	{
		type: "CHOICE",
		members: [{ type: "SEQ", members: [{ type: "CHOICE" }, { type: "SYMBOL", name: "_value" }] }, { type: "BLANK" }]
	},
	"grammar.rules.attribute_selector.members.3"
);

AssertGrammarShape(
	Grammar.rules._concatenated_identifier,
	{ type: "CHOICE", members: [{ type: "SEQ" }, { type: "SEQ" }] },
	"grammar.rules._concatenated_identifier"
);

for(const [Idx, Branch] of Grammar.rules._concatenated_identifier.members.entries()) {
	AssertGrammarShape(
		Branch,
		{
			type: "SEQ",
			members: [
				{ type: "SYMBOL", name: Idx ? "interpolation" : "identifier" },
				{
					type: Idx ? "REPEAT" : "REPEAT1",
					content: {
						type: "SEQ",
						members: [
							{ type: "SYMBOL", name: "_concat" },
							{
								type: "CHOICE",
								members:
								[{ type: "SYMBOL", name: "interpolation" }, { type: "SYMBOL", name: "identifier" }, { type: "ALIAS", value: "identifier" }]
							}
						]
					}
				}
			]
		},
		`grammar.rules._concatenated_identifier.members.${Idx}`
	);
}

for(const [Name, Operator] of [["adjacent_sibling_selector", "+"], ["child_selector", ">"], ["sibling_selector", "~"]]) {
	AssertGrammarShape(
		Grammar.rules[Name],
		{
			type: "PREC_LEFT",
			content: {
				type: "SEQ",
				members: [{ type: "SYMBOL", name: "_selector" }, { type: "STRING", value: Operator }, { type: "SYMBOL", name: "_selector" }]
			}
		},
		`grammar.rules.${Name}`
	);
}

// 括弧の追加位置と，空の形へ置き換える閉括弧の位置を照合する
for(const Name of ["_include_arguments", "arguments", "list_value", "parameters", "pseudo_class_arguments"]) {
	const Open = Name === "list_value" || Name === "parameters" ?
	{ type: "STRING", value: "(" } :
	{ type: "IMMEDIATE_TOKEN", content: { type: "STRING", value: "(" } };
	const Close = Name === "_include_arguments" ?
	{ type: "IMMEDIATE_TOKEN", content: { type: "STRING", value: ")" } } :
	{ type: "STRING", value: ")" };
	AssertGrammarShape(Grammar.rules[Name], { type: "SEQ", members: [Open, {}, Close] }, `grammar.rules.${Name}`);
}

for(const Name of ["_include_arguments", "parameters"]) {
	const Argument = Name === "parameters" ?
	{ type: "SYMBOL", name: "parameter" } :
	{ type: "ALIAS", value: "argument", content: { type: "SYMBOL", name: "_include_argument" } };
	AssertGrammarShape(
		Grammar.rules[Name].members[1],
		{
			type: "SEQ",
			members: [Argument, { type: "REPEAT", content: { type: "SEQ", members: [{ type: "STRING", value: "," }, Argument] } }]
		},
		`grammar.rules.${Name}.members.1`
	);
	AssertGrammarShape(
		Grammar.rules[Name].members[2],
		Name === "parameters" ? { type: "STRING", value: ")" } : { type: "IMMEDIATE_TOKEN", content: { type: "STRING", value: ")" } },
		`grammar.rules.${Name}.members.2`
	);
}

const PseudoValue = {
	type: "CHOICE",
	members: [{ type: "SYMBOL", name: "_selector" }, { type: "REPEAT1", content: { type: "SYMBOL", name: "_value" } }]
};

AssertGrammarShape(
	Grammar.rules.pseudo_class_arguments.members[1],
	{
		type: "CHOICE",
		members: [
			{
				type: "SEQ",
				members: [PseudoValue, { type: "REPEAT", content: { type: "SEQ", members: [{ type: "STRING", value: "," }, PseudoValue] } }]
			},
			{ type: "BLANK" }
		]
	},
	"grammar.rules.pseudo_class_arguments.members.1"
);

AssertGrammarShape(
	Grammar.rules.list_value.members[1],
	{
		type: "SEQ",
		members: [
			{ type: "SYMBOL", name: "_value" },
			{ type: "REPEAT1", content: { type: "SEQ", members: [{ type: "STRING", value: "," }, { type: "SYMBOL", name: "_value" }] } }
		]
	},
	"grammar.rules.list_value.members.1"
);

// 編集するセレクター
const Selector = Grammar.rules.keyframe_block.members[0];

// 小数の位置とカンマで並べる位置の文法への拡張
Grammar.rules.float_value.members[0].content = { type: "PATTERN", value: NumPattern };
Selector.members.push({ type: "SYMBOL", name: "float_value" });

Grammar.rules.keyframe_block.members[0] = {
	type: "SEQ",
	members: [Selector, { type: "REPEAT", content: { type: "SEQ", members: [{ type: "STRING", value: "," }, Selector] } }]
};

// 属性名の位置だけ値より優先し，引用符内の空白を属性値へ残す
Grammar.rules._attribute_identifier = { type: "TOKEN", content: { type: "PREC", value: 1, content: Grammar.rules.identifier } };
Grammar.rules.attribute_selector.members[2].content.members[0] = { type: "SYMBOL", name: "_attribute_identifier" };

Grammar.rules._attribute_namespace = {
	type: "PREC_LEFT",
	value: 1,
	content: {
		type: "SEQ",
		members: [
			{ type: "ALIAS", content: { type: "SYMBOL", name: "_attribute_identifier" }, named: true, value: "tag_name" },
			{ type: "STRING", value: "|" },
			{ type: "ALIAS", content: { type: "SYMBOL", name: "identifier" }, named: true, value: "tag_name" }
		]
	}
};

Grammar.rules.attribute_selector.members[2].content.members.push({ type: "SYMBOL", name: "_attribute_namespace" });

// 変数の末尾の指定は値と区別し，両指定の順と併用を保持する
Grammar.rules.variable_flag =
{ type: "CHOICE", members: [{ type: "STRING", value: "!default" }, { type: "STRING", value: "!global" }] };

for(const Name of ["declaration", "last_declaration"]) {
	const Declaration = Name === "declaration" ? Grammar.rules[Name] : Grammar.rules[Name].content;
	Declaration.members[4].members.unshift({ type: "REPEAT1", content: { type: "SYMBOL", name: "variable_flag" } });
}

// モジュールの別名・再公開する名前・設定は独立した節として読む
Grammar.rules.module_alias =
{ type: "SEQ", members: [{ type: "STRING", value: "as" }, { type: "SYMBOL", name: "module_name" }] };

Grammar.rules.module_name = { type: "PATTERN", value: "(?:--|-?[a-zA-Z_])[a-zA-Z0-9-_]*\\*?|\\*" };

Grammar.rules.module_members = {
	type: "SEQ",
	members: [
		{ type: "CHOICE", members: [{ type: "STRING", value: "hide" }, { type: "STRING", value: "show" }] },
		{ type: "CHOICE", members: [{ type: "SYMBOL", name: "identifier" }, { type: "SYMBOL", name: "variable" }] },
		{
			type: "REPEAT",
			content: {
				type: "SEQ",
				members: [
					{ type: "STRING", value: "," },
					{ type: "CHOICE", members: [{ type: "SYMBOL", name: "identifier" }, { type: "SYMBOL", name: "variable" }] }
				]
			}
		}
	]
};

Grammar.rules.module_configuration =
{ type: "SEQ", members: [{ type: "STRING", value: "with" }, { type: "SYMBOL", name: "parameters" }] };

for(const Name of ["forward_statement", "use_statement"]) {
	const Clauses = Name === "forward_statement" ?
	["module_alias", "module_members", "module_configuration"] :
	["module_alias", "module_configuration"];
	Grammar.rules[Name].members.splice(
		2,
		0,
		...Clauses.map(Clause => ({ type: "CHOICE", members: [{ type: "SYMBOL", name: Clause }, { type: "BLANK" }] }))
	);
}

// 補間を含む関数名は閉じ迄を名前の内部へ含め，値とセレクターの回復へ分断しない
Grammar.rules.call_expression.members[0].content.members.push({ type: "SYMBOL", name: "_concatenated_identifier" });
// 汎用の値が補間の開始の # を吸収する前に，密着した名前の接頭部を読む
// 外部スキャナーの列挙との番号の対応を保ち，既存のトークンの後へ追加する
Grammar.externals.push({ type: "SYMBOL", name: "_interpolated_name_prefix" });

Grammar.rules._concatenated_identifier.members[0].members[0] = {
	type: "CHOICE",
	members: [
		{ type: "SYMBOL", name: "identifier" },
		{ type: "ALIAS", content: { type: "SYMBOL", name: "_interpolated_name_prefix" }, named: true, value: "identifier" }
	]
};

// `include` の修飾名は１トークンにし，既に読める変数・関数の形は保つ
Grammar.rules.qualified_mixin_name = { type: "PATTERN", value: "(--|-?[a-zA-Z_])[a-zA-Z0-9-_]*\\.[a-zA-Z_][a-zA-Z0-9-_]*" };

Grammar.rules.include_statement.members[1] =
{ type: "CHOICE", members: [Grammar.rules.include_statement.members[1], { type: "SYMBOL", name: "qualified_mixin_name" }] };

// 相対セレクターは規則と擬似クラスの開始位置に限り，既存の結合子ノードへ読む
Grammar.rules._relative_selector = { type: "CHOICE", members: [] };

for(const Name of ["adjacent_sibling_selector", "child_selector", "sibling_selector"]) {
	const RelativeName = "_relative_" + Name;
	Grammar.rules[RelativeName] = { type: "SEQ", members: Grammar.rules[Name].content.members.slice(1) };
	Grammar.rules._relative_selector.members.push(
		{ type: "ALIAS", content: { type: "SYMBOL", name: RelativeName }, named: true, value: Name }
	);
}

const SelectorChoice =
{ type: "CHOICE", members: [{ type: "SYMBOL", name: "_selector" }, { type: "SYMBOL", name: "_relative_selector" }] };

Grammar.rules.selectors.members[0] = SelectorChoice;
Grammar.rules.selectors.members[1].content.members[1] = SelectorChoice;
// 相対セレクターの引数は `has` に限定し，An+B 等の値の引数の読みを保つ
Grammar.rules._has_arguments = structuredClone(Grammar.rules.pseudo_class_arguments);

const HasElements = Grammar.rules._has_arguments.members[1].members[0];

HasElements.members[0].members[0] = SelectorChoice;
HasElements.members[1].content.members[1].members[0] = SelectorChoice;
Grammar.rules._has_selector = structuredClone(Grammar.rules.pseudo_class_selector);
Grammar.rules._has_selector.members[2].content = { type: "STRING", value: "has" };
Grammar.rules._has_selector.members[3].members[0].content = { type: "SYMBOL", name: "_has_arguments" };

Grammar.rules._selector.members.push(
	{ type: "ALIAS", content: { type: "SYMBOL", name: "_has_selector" }, named: true, value: "pseudo_class_selector" }
);

// `extend` の対象として，既存のプレースホルダーセレクターも受理する
Grammar.rules.extend_statement.members[1].members.push({ type: "SYMBOL", name: "placeholder" });

// 未知のアット規則の関数を条件として読み，既存の条件の優先順位を保つ
Grammar.rules._at_query =
{ type: "CHOICE", members: [{ type: "SYMBOL", name: "_query" }, { type: "SYMBOL", name: "call_expression" }] };

Grammar.rules.at_rule.members[1].members[0].members[0] = { type: "SYMBOL", name: "_at_query" };
Grammar.rules.at_rule.members[1].members[0].members[1].content.members[1] = { type: "SYMBOL", name: "_at_query" };

// 括弧の並びの末尾カンマを受理し，単一要素のリストも値と区別する
for(const Name of ["_include_arguments", "list_value", "parameters"]) {
	Grammar.rules[Name].members.splice(2, 0, { type: "CHOICE", members: [{ type: "STRING", value: "," }, { type: "BLANK" }] });
}

Grammar.rules.list_value.members[1].members[1].type = "REPEAT";
Grammar.rules.list_value = { type: "PREC", value: -2, content: Grammar.rules.list_value };
// 空のリストを幅０の数値へ読み替えず，同じリストのノードへ読む
Grammar.rules._empty_list_value = { type: "SEQ", members: [{ type: "STRING", value: "(" }, { type: "STRING", value: ")" }] };

Grammar.rules._value.members.push(
	{ type: "ALIAS", content: { type: "SYMBOL", name: "_empty_list_value" }, named: true, value: "list_value" }
);

// 空の実引数・仮引数と，閉括弧前の空白は欠落した値として読まない
for(const Name of ["_include_arguments", "parameters"]) {
	const Members = Grammar.rules[Name].members;
	Members[1] = { type: "CHOICE", members: [Members[1], { type: "BLANK" }] };
	Members[Members.length - 1] = { type: "STRING", value: ")" };
}

// 空白で並べる値を，仮引数の既定値と `include` の実引数でも受理する
Grammar.rules.parameter.members[1].members[0].members[1].content =
{ type: "REPEAT1", content: { type: "SYMBOL", name: "_value" } };

Grammar.rules._include_argument.members[1].content = { type: "REPEAT1", content: { type: "SYMBOL", name: "_value" } };
// 再公開の設定だけに許される `default` の指定は，通常の仮引数へ広げない
Grammar.rules._module_parameter = structuredClone(Grammar.rules.parameter);

Grammar.rules._module_parameter.members.push(
	{
		type: "CHOICE",
		members:
		[{ type: "ALIAS", content: { type: "STRING", value: "!default" }, named: true, value: "variable_flag" }, { type: "BLANK" }]
	}
);

Grammar.rules._module_parameters = structuredClone(Grammar.rules.parameters);

// 再公開の仮引数の並びと要素
const ModuleParams = Grammar.rules._module_parameters.members[1].members[0];
const ModuleParam = { type: "ALIAS", content: { type: "SYMBOL", name: "_module_parameter" }, named: true, value: "parameter" };

ModuleParams.members[0] = ModuleParam;
ModuleParams.members[1].content.members[1] = ModuleParam;
Grammar.rules._forward_configuration = structuredClone(Grammar.rules.module_configuration);

Grammar.rules._forward_configuration.members[1] =
{ type: "ALIAS", content: { type: "SYMBOL", name: "_module_parameters" }, named: true, value: "parameters" };

Grammar.rules.forward_statement.members[4].members[0] = // 再公開文の設定部分
{ type: "ALIAS", content: { type: "SYMBOL", name: "_forward_configuration" }, named: true, value: "module_configuration" };

// 名前のエスケープは，１６進の終端の空白も同じトークンとして読む
const NameEscape = "\\\\(?:[0-9a-fA-F]{1,6}(?:\\r\\n|[ \\t\\n\\r\\f])?|[^0-9a-fA-F\\n\\r\\f])";

Grammar.rules.identifier.value = `(?:--|-?(?:[a-zA-Z_]|${NameEscape}))(?:[a-zA-Z0-9_-]|${NameEscape})*`;

// 否定の被演算子は値として読み，条件・返戻・実引数にも同じ式を使う
Grammar.rules.unary_expression = {
	type: "PREC_RIGHT",
	value: 1,
	content: { type: "SEQ", members: [{ type: "STRING", value: "not" }, { type: "SYMBOL", name: "_value" }] }
};

Grammar.rules._value.members.push({ type: "SYMBOL", name: "unary_expression" });

// 論理演算は既存の二項式へ読み，通常の二項式より低い優先順位を持たせる
for(const [Operator, Precedence] of [["and", -3], ["or", -4]]) {
	const Name = "_logical_" + Operator;
	Grammar.rules[Name] = {
		type: "PREC_LEFT",
		value: Precedence,
		content: {
			type: "SEQ",
			members: [{ type: "SYMBOL", name: "_value" }, { type: "STRING", value: Operator }, { type: "SYMBOL", name: "_value" }]
		}
	};
	Grammar.rules._value.members.push(
		{ type: "ALIAS", content: { type: "SYMBOL", name: Name }, named: true, value: "binary_expression" }
	);
}

// 関数の名前付実引数だけを `argument` とし，既存の位置実引数の木は保つ
Grammar.rules._keyword_argument = {
	type: "SEQ",
	members: [
		{ type: "FIELD", name: "name", content: { type: "SYMBOL", name: "variable" } },
		{ type: "STRING", value: ":" },
		{ type: "FIELD", name: "value", content: { type: "REPEAT1", content: { type: "SYMBOL", name: "_value" } } }
	]
};

// 名前付の実引数の要素
const KeywordArgument =
{ type: "ALIAS", content: { type: "SYMBOL", name: "_keyword_argument" }, named: true, value: "argument" };

// 可変長の仮引数と展開する実引数は，既存の仮引数・実引数の役割へ読む
Grammar.rules.parameter = {
	type: "CHOICE",
	members:
	[Grammar.rules.parameter, { type: "SEQ", members: [{ type: "SYMBOL", name: "variable" }, { type: "STRING", value: "..." }] }]
};

Grammar.rules._spread_argument = {
	type: "SEQ",
	members: [{ type: "FIELD", name: "value", content: { type: "SYMBOL", name: "_value" } }, { type: "STRING", value: "..." }]
};

const SpreadArgument = { type: "ALIAS", content: { type: "SYMBOL", name: "_spread_argument" }, named: true, value: "argument" };

Grammar.rules._include_argument =
{ type: "CHOICE", members: [Grammar.rules._include_argument, Grammar.rules._spread_argument] };

// 空の宣言をエラー領域へ包まず，共通の空文の役割へ投影出来るノードにする
Grammar.rules.empty_statement = { type: "STRING", value: ";" };

for(const Name of ["_block_item", "_top_level_item"]) {
	AssertGrammarShape(Grammar.rules[Name], { type: "CHOICE" }, `grammar.rules.${Name}`);
	Grammar.rules[Name].members.push({ type: "SYMBOL", name: "empty_statement" });
}

// 条件の関数名は識別子に限り，特性名とコロンを値のトークンへ吸収しない
Grammar.rules._range_call = structuredClone(Grammar.rules.call_expression);
Grammar.rules._range_call.members[0].content = { type: "SYMBOL", name: "identifier" };

// 条件の範囲比較は，語を左辺に置く形と数値を左辺に置く形を同じ構造へ読む
Grammar.rules._range_operand = {
	type: "CHOICE",
	members: [
		{ type: "ALIAS", content: { type: "SYMBOL", name: "_range_call" }, named: true, value: "call_expression" },
		...["float_value", "identifier", "integer_value", "variable"].map(Name => ({ type: "SYMBOL", name: Name }))
	]
};

Grammar.rules._range_query = {
	type: "SEQ",
	members: [
		{ type: "STRING", value: "(" },
		{ type: "SYMBOL", name: "_range_operand" },
		{
			type: "REPEAT1",
			content: {
				type: "SEQ",
				members: [
					{ type: "CHOICE", members: ["<", "<=", "=", ">", ">="].map(Value => ({ type: "STRING", value: Value })) },
					{ type: "SYMBOL", name: "_range_operand" }
				]
			}
		},
		{ type: "STRING", value: ")" }
	]
};

Grammar.rules._range_query = { type: "PREC_DYNAMIC", value: -1, content: Grammar.rules._range_query };

// 範囲の比較は特性の条件へ渡し，値の囲みと二項式の評価の木とは区別する
Grammar.rules._query.members.push(
	{ type: "ALIAS", content: { type: "SYMBOL", name: "_range_query" }, named: true, value: "feature_query" }
);

// 条件の関数の形の囲み（`not -moz-pref("x")` 等）も条件として読み，特性名とコロンを関数名へ吸収しない
Grammar.rules._query.members.push(
	{ type: "ALIAS", content: { type: "SYMBOL", name: "_range_call" }, named: true, value: "call_expression" }
);

Grammar.conflicts.push(["_range_operand", "_value"]);
Grammar.conflicts.push(["_range_call", "call_expression"]);

// 属性値の後の比較フラグは，属性値や属性名の一部に含めない
Grammar.rules.attribute_selector.members[3].members[0].members.push(
	{ type: "CHOICE", members: [{ type: "PATTERN", value: "[iIsS]" }, { type: "BLANK" }] }
);

// 補間に続く名前の断片は，名前の先頭の制約を持たない
for(const Branch of Grammar.rules._concatenated_identifier.members) {
	Branch.members[1].content.members[1].members.push(
		{
			type: "ALIAS",
			content: { type: "IMMEDIATE_TOKEN", content: { type: "PATTERN", value: "[0-9][a-zA-Z0-9_-]*" } },
			named: true,
			value: "identifier"
		}
	);
}

// 値の中のアットキーワードも，通常の値のトークンとして扱う
Grammar.rules._value.members.push({ type: "SYMBOL", name: "at_keyword" });

// 関数の値は CSS のトークンと囲みも受理し，式として正しく読める形は既存の木を優先する
// `%` に続くのは名前の文字で始まる場合だけとし，数値の単位の `%` と後続の演算子・数値（`100%/3`, `100%-1px` 等）を１つのトークンへ纏めない
const ComponentTextTail = String.raw`(?:[^/\s"'(){}\[\]\\,;]|/[^*\s"'(){}\[\]\\,;]|\\[^\n\r\f])*`;

Grammar.rules._component_text = {
	type: "TOKEN",
	content: {
		type: "PATTERN",
		value:
		String.raw`(?:\.[^0-9\s"'(){}\[\]\\,;]|\?|#[0-9a-fA-F]*[g-zG-Z_-])` + ComponentTextTail + "|%(?:[a-zA-Z_\\x{80}-\\x{10FFFF}]" +
		ComponentTextTail + ")?"
	}
};

Grammar.rules._component_value = {
	type: "CHOICE",
	members: [
		{ type: "SYMBOL", name: "_value" },
		{ type: "ALIAS", content: { type: "SYMBOL", name: "_component_text" }, named: true, value: "plain_value" },
		...[",", ":", ";", "<", "=", ">"].map(Value => ({ type: "STRING", value: Value }))
	]
};

Grammar.rules._keyword_argument = { type: "PREC", value: 1, content: Grammar.rules._keyword_argument };
Grammar.rules._component_value = { type: "PREC_LEFT", value: -10, content: Grammar.rules._component_value };
// 同じ実引数の並びで値と追加のトークンを読み，途中で通常の引数だけへ確定しない
Grammar.rules._component_value.content.members.push(KeywordArgument, SpreadArgument);

Grammar.rules.arguments = {
	type: "SEQ",
	members: [
		{ type: "IMMEDIATE_TOKEN", content: { type: "STRING", value: "(" } },
		{ type: "REPEAT", content: { type: "SYMBOL", name: "_component_value" } },
		{ type: "STRING", value: ")" }
	]
};

// 値に含む波括弧も，本体と区別した値の囲みとして読む
Grammar.rules._component_block = {
	type: "SEQ",
	members: [
		{ type: "STRING", value: "{" },
		{ type: "REPEAT", content: { type: "SYMBOL", name: "_component_value" } },
		{ type: "STRING", value: "}" }
	]
};

Grammar.rules._component_block = { type: "PREC", value: -2, content: Grammar.rules._component_block };

Grammar.rules._component_value.content.members.push(
	{ type: "ALIAS", content: { type: "SYMBOL", name: "_component_block" }, named: true, value: "parenthesized_value" }
);

// 数値に続く点は数値の一部へ読み替えず，同じ並びのテキストとして保つ
// 点だけを値の開始へ追加すると，欠落した値の回復先を変えて仕舞う
Grammar.rules._trailing_dot_value = { type: "TOKEN", content: { type: "PATTERN", value: "[+-]?[0-9]+\\." } };

Grammar.rules._value.members.push(
	{ type: "ALIAS", content: { type: "SYMBOL", name: "_trailing_dot_value" }, named: true, value: "plain_value" }
);

// アット規則の条件と値は同じ優先順位で候補を残し，文末で既存の構文を選ぶ
// 値の式の内部の優先順位は変えず，条件と競合する最上位の選択だけを揃える
Grammar.rules._at_value = structuredClone(Grammar.rules._value);

for(const Value of Grammar.rules._at_value.members) if(Value.type === "PREC" && Value.value === -1) Value.value = 0;

Grammar.rules.postcss_statement.content.members[1].content = { type: "SYMBOL", name: "_at_value" };
Grammar.conflicts.push(["_at_value", "_query", "_value"]);
Grammar.conflicts.push(["_at_value", "_query"]);
Grammar.conflicts.push(["_at_value", "_value"]);
Grammar.conflicts.push(["_at_query", "_at_value"]);
Grammar.conflicts.push(["_at_query", "_at_value", "_value"]);

// 未知のアット規則の前置部は，セミコロンと本体の外で値を並べる
// 既存の条件と postcss の読取を優先し，既に読める入力の木を保つ
Grammar.rules._at_component = {
	type: "PREC_LEFT",
	value: -10,
	content: {
		type: "CHOICE",
		members: [
			{ type: "SYMBOL", name: "_at_query" },
			{ type: "SYMBOL", name: "_at_value" },
			...[",", ":", "<", "=", ">"].map(Value => ({ type: "STRING", value: Value }))
		]
	}
};

// 前置部の括弧の中のネストしたセレクター（`&` に擬似クラス・クラス等が続く物）は，値の括弧と別の開きからセレクターの並びとして読む
// 値の括弧として読める入力は外部スキャナーが此の開きを返さず，既存の木を保つ
AssertGrammarShape(Grammar.rules.selectors, { type: "SEQ" }, "grammar.rules.selectors");
Grammar.externals.push({ type: "SYMBOL", name: "_at_selector_open" });

Grammar.rules._at_selector_group = {
	type: "SEQ",
	members: [
		{ type: "ALIAS", content: { type: "SYMBOL", name: "_at_selector_open" }, named: false, value: "(" },
		{ type: "SYMBOL", name: "selectors" },
		{ type: "STRING", value: ")" }
	]
};

Grammar.rules._at_component.content.members.push(
	{ type: "ALIAS", content: { type: "SYMBOL", name: "_at_selector_group" }, named: true, value: "parenthesized_value" }
);

Grammar.conflicts.push(["at_rule", "postcss_statement"]);
Grammar.conflicts.push(["at_rule"]);
Grammar.conflicts.push(["_keyword_argument", "binary_expression"]);

// 元の条件として読めた枝は，値の文と追加した汎用の枝より優先する
Grammar.rules.at_rule = {
	type: "CHOICE",
	members: [
		{ type: "PREC_DYNAMIC", value: 1, content: Grammar.rules.at_rule },
		{
			type: "PREC_DYNAMIC",
			value: -1,
			content: {
				type: "SEQ",
				members: [
					{ type: "SYMBOL", name: "at_keyword" },
					{ type: "REPEAT", content: { type: "SYMBOL", name: "_at_component" } },
					{ type: "CHOICE", members: [{ type: "STRING", value: ";" }, { type: "SYMBOL", name: "block" }] }
				]
			}
		}
	]
};

// アットキーワードの名前にも，識別子と同じエスケープと後続の数字を認める
Grammar.rules.at_keyword.value = "@" + Grammar.rules.identifier.value;
// 引用符・補間・ネストした関数を含まない `url` の中身は，波括弧・セミコロンを含めて１つの値のトークンとして読む
// 外部スキャナーが閉括弧迄の中身を確かめた時だけ名前を返し，其れ以外の `url` は元の関数の呼出として読む
Grammar.externals.push({ type: "SYMBOL", name: "_url_function_name" }, { type: "SYMBOL", name: "_url_content" });

Grammar.rules._url_arguments = {
	type: "SEQ",
	members: [
		{ type: "IMMEDIATE_TOKEN", content: { type: "STRING", value: "(" } },
		{ type: "ALIAS", content: { type: "SYMBOL", name: "_url_content" }, named: true, value: "plain_value" },
		{ type: "STRING", value: ")" }
	]
};

Grammar.rules.call_expression = {
	type: "CHOICE",
	members: [
		Grammar.rules.call_expression,
		{
			type: "SEQ",
			members: [
				{ type: "ALIAS", content: { type: "SYMBOL", name: "_url_function_name" }, named: true, value: "function_name" },
				{ type: "ALIAS", content: { type: "SYMBOL", name: "_url_arguments" }, named: true, value: "arguments" }
			]
		}
	]
};

// 同じ入口で外部スキャナーの先読みも拡張する
const ScannerSrc = Path.join(Path.dirname(Src), "scanner.c");
let Scanner;

if(FileSystem.existsSync(ScannerSrc)) {
	Scanner = FileSystem.readFileSync(ScannerSrc, "utf8");
	const Concat = /\bCONCAT\s*,/g;
	if([...Scanner.matchAll(Concat)].length != 1) throw new Error("SCSS scanner shape mismatch at concatenation token");
	Scanner = Scanner.replace(
		Concat,
		"CONCAT,\n    INTERPOLATED_NAME_PREFIX, // 補間に密着する識別子の接頭部\n    AT_SELECTOR_OPEN, // アット規則の前置部のネストしたセレクターの開き\n" +
		"    URL_FUNCTION_NAME, // 引用符の無い中身が続く url 関数の名前\n    URL_CONTENT, // url 関数の引用符の無い中身\n"
	);
	const Anchor = "static inline void skip(TSLexer *lexer) { lexer->advance(lexer, true); }";
	const Descendant = `            for (;;) {
                if (lexer->lookahead == ';' || lexer->lookahead == '}' || lexer->eof(lexer)) {
                    return false;
                }
                if (lexer->lookahead == '{') {
                    return true;
                }
                advance(lexer);
            }`;
	const Pseudo = `            while (lexer->lookahead != ';' && lexer->lookahead != '}' && !lexer->eof(lexer)) {
                advance(lexer);
                if (lexer->lookahead == '{') {
                    lexer->result_symbol = PSEUDO_CLASS_SELECTOR_COLON;
                    return true;
                }
            }
            return false;`;
	// トークンの綴りと順を保ち，改行とトークン間の空白だけを照合から除く
	const Patterns = [Anchor, Descendant, Pseudo].map(
		Original => new RegExp(
			Original.match(/'(?:\\.|[^'\\])*'|"(?:\\.|[^"\\])*"|[a-zA-Z_]\w*|->|&&|\|\||!=|==|[^\s]/g).map(
				Token => /^[a-zA-Z_]\w*$/.test(Token) ? "\\b" + Token + "\\b" : Token.replace(/[.*+?^${}()|[\]\\]/g, "\\$&")
			).join("\\s*"),
			"g"
		)
	);
	// 上流の処理が変われば，未確認のスキャナーを出力しない
	for(const Pattern of Patterns) if([...Scanner.matchAll(Pattern)].length != 1) {
		throw new Error("SCSS scanner shape mismatch at selector lookahead");
	}
	const Helper = String.raw`

/**
 * CSS の空白（空白・タブ・改行・改ページ・復帰）の判定
 * O(1)
 * @param Char 判定する字
 * @return CSS の空白なら true
 */
static bool IsCssSpace(const int32_t Char) {
	// CSS Syntax の空白の５字かの返戻
	return Char == ' ' || Char == '\t' || Char == '\n' || Char == '\f' || Char == '\r';
}

/**
 * 識別子のエスケープを読み進める
 * O(1)
 * @param Lexer バックスラッシュを指すスキャナー
 * @return 有効なエスケープを読めれば true
 */
static bool IsNameEscapeReadSuccessful(TSLexer *const Lexer) {
	advance(Lexer);
	if(Lexer->eof(Lexer) || Lexer->lookahead == '\n' || Lexer->lookahead == '\r' || Lexer->lookahead == '\f') return false;
	unsigned Digits = 0;
	while(
		Digits < 6 && (
			Lexer->lookahead >= '0' && Lexer->lookahead <= '9' || Lexer->lookahead >= 'a' && Lexer->lookahead <= 'f' ||
			Lexer->lookahead >= 'A' && Lexer->lookahead <= 'F'
		)
	) {
		++Digits;
		advance(Lexer);
	}
	if(!Digits) advance(Lexer);
	else if(Lexer->lookahead == '\r') {
		advance(Lexer);
		if(Lexer->lookahead == '\n') advance(Lexer);
	} else if(
		Lexer->lookahead == ' ' || Lexer->lookahead == '\t' || Lexer->lookahead == '\n' || Lexer->lookahead == '\f'
	) advance(Lexer);
	// エスケープの終端迄の読取の成功の返戻
	return true;
}

/**
 * url 関数の引用符の無い中身（CSS Syntax の url トークンの中身の内，Sass も url として読む字だけから成る物）を読む
 * 中身のバイト数 L に対して O(L)
 * @param Lexer 開きの直後を指すスキャナー
 * @param IsToken 中身をトークンとし，前後の空白を除いた範囲を記録するか
 * @return 空でない中身に空白と閉じだけが続けば true
 */
static bool IsUrlContent(TSLexer *const Lexer, const bool IsToken) {
	while(IsCssSpace(Lexer->lookahead)) Lexer->advance(Lexer, IsToken);
	// 中身の字数
	unsigned Length = 0;
	while(!Lexer->eof(Lexer) && Lexer->lookahead != ')' && !IsCssSpace(Lexer->lookahead)) {
		const int32_t Char = Lexer->lookahead;
		if(Char == '\\') {
			if(!IsNameEscapeReadSuccessful(Lexer)) return false;
		} else if(Char == '#') {
			advance(Lexer);
			// 補間の開始を中身へ含めない事の返戻
			if(Lexer->lookahead == '{') return false;
		} else if(Char == '!' || Char == '%' || Char == '&' || Char >= '*' && Char <= '~' || Char >= 0X80) advance(Lexer);
		else return false;
		++Length;
	}
	if(IsToken) Lexer->mark_end(Lexer);
	while(IsCssSpace(Lexer->lookahead)) advance(Lexer);
	// 空でない中身が閉じで終わるかの返戻
	return Length && Lexer->lookahead == ')';
}

/**
 * 補間に密着する識別子の接頭部か，引用符の無い中身が続く url 関数の名前を読む
 * 名前と url の中身のバイト数 L に対して O(L)
 * @param Lexer 名前の開始を指すスキャナー
 * @param IsPrefixValid 補間に密着する識別子の接頭部を読めるか
 * @param IsUrlValid url 関数の名前を読めるか
 * @return 何方かのトークンを読めれば，其の種類を記録して true
 */
static bool IsNameToken(TSLexer *const Lexer, const bool IsPrefixValid, const bool IsUrlValid) {
	while(IsCssSpace(Lexer->lookahead)) skip(Lexer);
	bool HasHead = false;
	// 名前が url に先頭から一致した文字数（一致しない名前は 4）
	unsigned UrlLength = 0;
	if(Lexer->lookahead == '-') {
		UrlLength = 4;
		advance(Lexer);
		if(Lexer->lookahead == '-') {
			advance(Lexer);
			HasHead = true;
		}
	}
	while(!Lexer->eof(Lexer)) {
		const int32_t Char = Lexer->lookahead;
		if(Char == '\\') {
			if(!IsNameEscapeReadSuccessful(Lexer)) return false;
			UrlLength = 4;
		} else if(
			Char >= 'a' && Char <= 'z' || Char >= 'A' && Char <= 'Z' || Char == '_' ||
			HasHead && (Char == '-' || Char >= '0' && Char <= '9')
		) {
			UrlLength = UrlLength < 3 && (Char | 0X20) == "url"[UrlLength] ? UrlLength + 1 : 4; // ASCII の大文字を小文字へ対応付けるビット
			advance(Lexer);
		} else break;
		HasHead = true;
	}
	// 開きを消費せず，名前の終端だけを記録して中身を確かめる
	if(IsUrlValid && UrlLength == 3 && Lexer->lookahead == '(') {
		Lexer->result_symbol = URL_FUNCTION_NAME;
		Lexer->mark_end(Lexer);
		advance(Lexer);
		// 引用符の無い中身が閉じ迄続くかの返戻
		return IsUrlContent(Lexer, false);
	}
	// 補間の開始を消費せず，接頭部の終端だけを記録する
	if(!IsPrefixValid || !HasHead || Lexer->lookahead != '#') return false;
	Lexer->result_symbol = INTERPOLATED_NAME_PREFIX;
	Lexer->mark_end(Lexer);
	advance(Lexer);
	return Lexer->lookahead == '{';
}

/**
 * 括弧の開きに続くネストしたセレクター（& に擬似クラス・擬似要素・クラス・属性・ID が密着する物）の判定
 * 開きの後の空白の長さ L に対して O(L)
 * @param Lexer 開きを指すスキャナー
 * @return 開きの後がネストしたセレクターで始まれば，開きだけを消費して true
 */
static bool IsNestedSelectorOpen(TSLexer *const Lexer) {
	// 開きの消費と終端の記録
	advance(Lexer);
	Lexer->mark_end(Lexer);
	// 開きの後の空白の先読
	while(IsCssSpace(Lexer->lookahead)) advance(Lexer);
	// 開きの後が & でない場合の返戻
	if(Lexer->lookahead != '&') return false;
	// & に密着する文字の先読
	advance(Lexer);
	const int32_t Char = Lexer->lookahead;
	// ネストしたセレクターの部品が密着するかの返戻
	return Char == ':' || Char == '.' || Char == '[' || Char == '#';
}

/**
 * コメント・文字列・括弧・補間の内部を除いた，セレクターの本体の開始の判定
 * 先読みするテキストの長さ L に対して O(L)
 * @param Lexer コロンの直後を指すスキャナー
 * @param IsGroupEnd コロンを囲む括弧の閉じもセレクターの終端と読むか
 * @return 最上位の本体の開始，又は読む場合は囲む括弧の閉じが文の終端より先に在れば true
 */
static bool IsSelectorBody(TSLexer *const Lexer, const bool IsGroupEnd) {
	// 括弧と補間の深さ
	unsigned Parens = 0, Brackets = 0, Interps = 0;
	// 現在の名前が url に先頭から一致した文字数（一致しない名前は 4）
	unsigned UrlLength = 0;
	// 文字毎の囲みの読飛と深さの更新
	while(!Lexer->eof(Lexer)) {
		const int32_t Char = Lexer->lookahead;
		advance(Lexer);
		const unsigned Matched = UrlLength;
		const bool IsName = Char >= 'a' && Char <= 'z' || Char >= 'A' && Char <= 'Z' || Char >= '0' && Char <= '9' || Char == '-' ||
		Char == '_' || Char == '\\' || Char >= 0X80;
		UrlLength = !IsName ? 0 : Matched < 3 && (Char | 0X20) == "url"[Matched] ? Matched + 1 : 4;
		if(Char == '\\') {
			if(!Lexer->eof(Lexer)) advance(Lexer);
		} else if(Char == '"' || Char == '\'') {
			while(!Lexer->eof(Lexer) && Lexer->lookahead != Char) {
				if(Lexer->lookahead == '\\') advance(Lexer);
				if(!Lexer->eof(Lexer)) advance(Lexer);
			}
			if(!Lexer->eof(Lexer)) advance(Lexer);
		} else if(Char == '/') {
			if(Lexer->lookahead == '*') {
				advance(Lexer);
				while(!Lexer->eof(Lexer)) {
					const bool IsStar = Lexer->lookahead == '*';
					advance(Lexer);
					if(IsStar && Lexer->lookahead == '/') {
						advance(Lexer);
						break;
					}
				}
			} else if(Lexer->lookahead == '/') {
				while(!Lexer->eof(Lexer) && Lexer->lookahead != '\n' && Lexer->lookahead != '\r') advance(Lexer);
			}
		} else if(Char == '#' && Lexer->lookahead == '{') {
			++Interps;
			advance(Lexer);
		} else if(Char == '(') {
			// セレクターに現れない url 関数の中身（引用符の無い // と /* を含む）を読まずに宣言と読む事の返戻
			if(Matched == 3) return false;
			++Parens;
		} else if(Char == ')') {
			// 囲む括弧の中で閉じたセレクターの返戻
			if(!Parens && IsGroupEnd) return true;
			if(Parens) --Parens;
		} else if(Char == '[') ++Brackets;
		else if(Char == ']' && Brackets) --Brackets;
		else if(Char == '{') {
			// 囲みの外に在る本体の開始か，補間・括弧の中に現れない波括弧で本体と読まない事の返戻
			return !Parens && !Brackets && !Interps;
		} else if(Char == '}') {
			// 本体を見付けず外側が閉じた事の返戻
			if(!Interps) return false;
			--Interps;
		} else if(Char == ';') {
			// 宣言の終端か，補間・括弧の中に現れない区切で本体と読まない事の返戻
			return false;
		}
	}
	// 本体を持たない終端の返戻
	return false;
}`;
	// 上流の関数の中へ差し込む断片は，上流の関数の中で書方が混ざらない様に，上流のインデント・空白・波括弧の書方に合わせる
	// 直後が空白のコロンは，Sass と同じく擬似クラスのセレクターと読まない（ネストしたプロパティー `font: bold { … }` の値の前の空白）
	Scanner =
	Scanner.replace(Patterns[0], Matched => Matched + Helper).replace(Patterns[1], "return IsSelectorBody(lexer, false);").replace(
		Patterns[2],
		`            if (IsCssSpace(lexer->lookahead) || !IsSelectorBody(lexer, true)) {
                return false;
            }
            lexer->result_symbol = PSEUDO_CLASS_SELECTOR_COLON;
            return true;`
	);
	const Finish = /return false;\s*}\s*$/;
	if(!Finish.test(Scanner)) throw new Error("SCSS scanner shape mismatch at scan end");
	Scanner = Scanner.replace(Finish, String.raw`
    if (valid_symbols[AT_SELECTOR_OPEN]) {
        while (iswspace(lexer->lookahead)) {
            skip(lexer);
        }
        if (lexer->lookahead == '(') {
            lexer->result_symbol = AT_SELECTOR_OPEN;
            return IsNestedSelectorOpen(lexer);
        }
    }
    if (valid_symbols[URL_CONTENT]) {
        lexer->result_symbol = URL_CONTENT;
        return IsUrlContent(lexer, true);
    }
    if (valid_symbols[INTERPOLATED_NAME_PREFIX] || valid_symbols[URL_FUNCTION_NAME]) {
        return IsNameToken(lexer, valid_symbols[INTERPOLATED_NAME_PREFIX], valid_symbols[URL_FUNCTION_NAME]);
    }
    return false;
}
`);
}

// ブロック又はファイルの末尾だけで区切を省ける文は，元の文と同じノードへ読む
// 途中の文の区切を任意にせず，後続の文との境界を保つ
AssertGrammarShape(
	Grammar.rules.block,
	{
		type: "SEQ",
		members: [
			{ type: "STRING", value: "{" },
			{ type: "REPEAT", content: { type: "SYMBOL", name: "_block_item" } },
			{ type: "CHOICE", members: [{ type: "ALIAS", content: { type: "SYMBOL", name: "last_declaration" } }, { type: "BLANK" }] },
			{ type: "STRING", value: "}" }
		]
	},
	"grammar.rules.block"
);

AssertGrammarShape(
	Grammar.rules.stylesheet,
	{ type: "REPEAT", content: { type: "SYMBOL", name: "_top_level_item" } },
	"grammar.rules.stylesheet"
);

const FinalTopLevel = { type: "CHOICE", members: [{ type: "BLANK" }] };

Grammar.rules.stylesheet = { type: "SEQ", members: [Grammar.rules.stylesheet, FinalTopLevel] };

for(
	const Name of [
		"at_rule",
		"charset_statement",
		"debug_statement",
		"error_statement",
		"extend_statement",
		"forward_statement",
		"import_statement",
		"include_statement",
		"namespace_statement",
		"postcss_statement",
		"return_statement",
		"use_statement",
		"warn_statement"
	]
) {
	const Last = structuredClone(Grammar.rules[Name]);
	for(const Branch of Last.type === "CHOICE" ? Last.members : [Last]) {
		AssertGrammarShape(
			(Branch.type === "PREC" || Branch.type === "PREC_DYNAMIC" ? Branch.content : Branch).members.pop(),
			Name === "include_statement" ?
			{ type: "CHOICE", members: [{ type: "SYMBOL", name: "block" }, { type: "STRING", value: ";" }] } :
			Name === "at_rule" ?
			{ type: "CHOICE", members: [{ type: "STRING", value: ";" }, { type: "SYMBOL", name: "block" }] } :
			{ type: "STRING", value: ";" },
			`grammar.rules.${Name}.terminator`
		);
	}
	const LastName = "_last_" + Name;
	const Alias = { type: "ALIAS", content: { type: "SYMBOL", name: LastName }, named: true, value: Name };
	// 元の優先順位の差を保ち，末尾の文を同じノードへ読む
	Grammar.rules[LastName] = { type: "PREC", value: (Last.type === "PREC" ? Last.value : 0) + 1, content: Last };
	FinalTopLevel.members.push(Alias);
	if(Name !== "forward_statement" && Name !== "use_statement") Grammar.rules.block.members[2].members.push(Alias);
}

// 末尾の省略形にも，元のアット規則と同じ競合と優先順位を継ぐ
Grammar.conflicts.push(["_last_at_rule", "_last_postcss_statement"]);

// 感嘆符と語の間に空白・コメントを挟む重要指定と，大文字を含む重要指定も，同じ重要指定のノードとして読む
// 元の重要指定の記号は其の儘とし，記号の番号と構文エラーの回復の木を変えない様に別の規則を最後に加える
Grammar.rules._spaced_important = {
	type: "SEQ",
	members: [
		{ type: "STRING", value: "!" },
		{
			type: "ALIAS",
			content: {
				type: "TOKEN",
				content: { type: "PREC", value: 1, content: { type: "PATTERN", value: "[iI][mM][pP][oO][rR][tT][aA][nN][tT]" } }
			},
			named: false,
			value: "important"
		}
	]
};

// 重要指定を参照する全ての位置で，追加した形も同じノードとして受理する
const SpacedImportant = JSON.stringify(
	{
		type: "CHOICE",
		members: [
			{ type: "SYMBOL", name: "important" },
			{ type: "ALIAS", content: { type: "SYMBOL", name: "_spaced_important" }, named: true, value: "important" }
		]
	}
);

Grammar.rules =
JSON.parse(JSON.stringify(Grammar.rules).replaceAll(JSON.stringify({ type: "SYMBOL", name: "important" }), SpacedImportant));

// 補間を含むキーフレームの名前（`@keyframes #{$name}`）と，キーフレームの並びの中のアット規則・ミックスインの読込（`@content;`）
AssertGrammarShape(
	Grammar.rules.keyframes_statement,
	{
		type: "SEQ",
		members: [
			{ type: "CHOICE" },
			{ type: "ALIAS", content: { type: "SYMBOL", name: "identifier" }, named: true, value: "keyframes_name" },
			{ type: "SYMBOL", name: "keyframe_block_list" }
		]
	},
	"grammar.rules.keyframes_statement"
);

AssertGrammarShape(
	Grammar.rules.keyframe_block_list,
	{
		type: "SEQ",
		members: [
			{ type: "STRING", value: "{" },
			{ type: "REPEAT", content: { type: "SYMBOL", name: "keyframe_block" } },
			{ type: "STRING", value: "}" }
		]
	},
	"grammar.rules.keyframe_block_list"
);

Grammar.rules.keyframes_statement.members[1] = {
	type: "CHOICE",
	members: [
		Grammar.rules.keyframes_statement.members[1],
		{ type: "ALIAS", content: { type: "SYMBOL", name: "_concatenated_identifier" }, named: true, value: "keyframes_name" }
	]
};

Grammar.rules.keyframe_block_list.members[1].content = {
	type: "CHOICE",
	members:
	[{ type: "SYMBOL", name: "keyframe_block" }, { type: "SYMBOL", name: "at_rule" }, { type: "SYMBOL", name: "include_statement" }]
};

// 検査を終えた文法とスキャナーの出力
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
