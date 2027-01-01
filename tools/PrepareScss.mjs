import {AssertGrammarShape} from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// キーフレームの位置として読む指数付の数値の記法
const NumPattern = "[+-]?(?:[0-9]*\\.[0-9]+(?:[eE][+-]?[0-9]+)?|[0-9]+[eE][+-]?[0-9]+)";
// 文法の入力・出力のパス
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "UTF-8"));

// 文法の更新で位置・型・参照先が変わった場合は，編集を始める前に失敗させる
AssertGrammarShape(
	Grammar,
	{
		name: "scss",
		externals: [
			{type: "SYMBOL", name: "_descendant_operator"},
			{type: "SYMBOL", name: "_pseudo_class_selector_colon"},
			{type: "SYMBOL", name: "__error_recovery"},
			{type: "SYMBOL", name: "_concat"}
		],
		rules: {
			float_value: {type: "SEQ", members: [{type: "TOKEN", content: {type: "SEQ"}}, {type: "CHOICE"}]},
			keyframe_block: {
				type: "SEQ",
				members: [
					{
						type: "CHOICE",
						members: [{type: "SYMBOL", name: "from"}, {type: "SYMBOL", name: "to"}, {type: "SYMBOL", name: "integer_value"}]
					},
					{type: "SYMBOL", name: "block"}
				]
			},
			color_value: {
				type: "SEQ",
				members: [{type: "STRING", value: "#"}, {type: "IMMEDIATE_TOKEN", content: {type: "PATTERN", value: "[0-9a-fA-F]{3,8}"}}]
			},
			identifier: {type: "PATTERN"},
			important: {type: "STRING", value: "!important"},
			attribute_selector: {
				type: "SEQ",
				members: [
					{type: "CHOICE"},
					{type: "STRING", value: "["},
					{
						type: "ALIAS",
						named: true,
						value: "attribute_name",
						content: {type: "CHOICE", members: [{type: "SYMBOL", name: "identifier"}, {type: "SYMBOL", name: "namespace_selector"}]}
					},
					{type: "CHOICE"},
					{type: "STRING", value: "]"}
				]
			},
			declaration: {
				type: "SEQ",
				members: [
					{type: "ALIAS", value: "property_name"},
					{type: "STRING", value: ":"},
					{type: "SYMBOL", name: "_value"},
					{type: "REPEAT"},
					{type: "CHOICE", members: [{type: "SYMBOL", name: "important"}, {type: "BLANK"}]},
					{type: "STRING", value: ";"}
				]
			},
			last_declaration: {
				type: "PREC",
				content: {
					type: "SEQ",
					members: [
						{type: "ALIAS", value: "property_name"},
						{type: "STRING", value: ":"},
						{type: "SYMBOL", name: "_value"},
						{type: "REPEAT"},
						{type: "CHOICE", members: [{type: "SYMBOL", name: "important"}, {type: "BLANK"}]}
					]
				}
			},
			forward_statement:
			{type: "SEQ", members: [{type: "STRING", value: "@forward"}, {type: "SYMBOL", name: "_value"}, {type: "STRING", value: ";"}]},
			use_statement:
			{type: "SEQ", members: [{type: "STRING", value: "@use"}, {type: "SYMBOL", name: "_value"}, {type: "STRING", value: ";"}]},
			include_statement: {
				type: "SEQ",
				members: [{type: "STRING", value: "@include"}, {type: "SYMBOL", name: "identifier"}, {type: "CHOICE"}, {type: "CHOICE"}]
			},
			selectors: {
				type: "SEQ",
				members: [
					{type: "SYMBOL", name: "_selector"},
					{type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, {type: "SYMBOL", name: "_selector"}]}}
				]
			},
			pseudo_class_selector: {
				type: "SEQ",
				members: [
					{type: "CHOICE"},
					{type: "ALIAS", value: ":"},
					{
						type: "ALIAS",
						value: "class_name",
						content: {type: "CHOICE", members: [{type: "SYMBOL", name: "identifier"}, {type: "SYMBOL", name: "_concatenated_identifier"}]}
					},
					{
						type: "CHOICE",
						members: [{type: "ALIAS", value: "arguments", content: {type: "SYMBOL", name: "pseudo_class_arguments"}}, {type: "BLANK"}]
					}
				]
			},
			_selector: {
				type: "CHOICE",
				members: [
					{type: "CHOICE"},
					{type: "ALIAS", value: "tag_name", content: {type: "SYMBOL", name: "_concatenated_identifier"}},
					{type: "SYMBOL", name: "placeholder"}
				]
			},
			at_rule: {
				type: "SEQ",
				members: [
					{type: "SYMBOL", name: "at_keyword"},
					{
						type: "CHOICE",
						members: [
							{
								type: "SEQ",
								members: [
									{type: "SYMBOL", name: "_query"},
									{type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, {type: "SYMBOL", name: "_query"}]}}
								]
							},
							{type: "BLANK"}
						]
					},
					{type: "CHOICE"}
				]
			},
			parameter: {type: "SEQ", members: [{type: "SYMBOL", name: "variable"}, {type: "CHOICE"}]},
			postcss_statement: {
				type: "PREC",
				value: -1,
				content: {
					type: "SEQ",
					members: [
						{type: "SYMBOL", name: "at_keyword"},
						{type: "REPEAT", content: {type: "SYMBOL", name: "_value"}},
						{type: "STRING", value: ";"}
					]
				}
			},
			_value: {type: "CHOICE", members: [{type: "PREC"}, {type: "PREC"}, {type: "SYMBOL", name: "variable"}]},
			variable: {type: "PATTERN"}
		}
	},
	"grammar"
);

AssertGrammarShape(
	Grammar.rules.rule_set,
	{type: "SEQ", members: [{type: "SYMBOL", name: "selectors"}, {type: "SYMBOL", name: "block"}]},
	"grammar.rules.rule_set"
);

AssertGrammarShape(
	Grammar.rules.stylesheet,
	{type: "REPEAT", content: {type: "SYMBOL", name: "_top_level_item"}},
	"grammar.rules.stylesheet"
);

// 追加する規則の接続先も，編集前の子の位置と種類を照合する
AssertGrammarShape(
	Grammar.rules.block,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "{"},
			{type: "REPEAT", content: {type: "SYMBOL", name: "_block_item"}},
			{
				type: "CHOICE",
				members:
				[{type: "ALIAS", content: {type: "SYMBOL", name: "last_declaration"}, named: true, value: "declaration"}, {type: "BLANK"}]
			},
			{type: "STRING", value: "}"}
		]
	},
	"grammar.rules.block"
);

for(const Name of ["_block_item", "_query"]) AssertGrammarShape(Grammar.rules[Name], {type: "CHOICE"}, `grammar.rules.${Name}`);

AssertGrammarShape(Grammar.rules.at_keyword, {type: "PATTERN"}, "grammar.rules.at_keyword");

AssertGrammarShape(
	Grammar.rules.call_expression,
	{
		type: "SEQ",
		members: [
			{
				type: "ALIAS",
				value: "function_name",
				content: {type: "CHOICE", members: [{type: "SYMBOL", name: "identifier"}, {type: "SYMBOL", name: "plain_value"}]}
			},
			{type: "SYMBOL", name: "arguments"}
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
				{type: "SYMBOL", name: "at_keyword"},
				{type: "REPEAT", content: {type: "SYMBOL", name: "_value"}},
				{type: "STRING", value: ";"}
			]
		}
	},
	"grammar.rules.postcss_statement"
);

AssertGrammarShape(
	Grammar.rules.attribute_selector.members[3],
	{type: "CHOICE", members: [{type: "SEQ", members: [{type: "CHOICE"}, {type: "SYMBOL", name: "_value"}]}, {type: "BLANK"}]},
	"grammar.rules.attribute_selector.members.3"
);

AssertGrammarShape(
	Grammar.rules._concatenated_identifier,
	{type: "CHOICE", members: [{type: "SEQ"}, {type: "SEQ"}]},
	"grammar.rules._concatenated_identifier"
);

for(const [Idx, Branch] of Grammar.rules._concatenated_identifier.members.entries()) {
	AssertGrammarShape(
		Branch,
		{
			type: "SEQ",
			members: [
				{type: "SYMBOL", name: Idx ? "interpolation" : "identifier"},
				{
					type: Idx ? "REPEAT" : "REPEAT1",
					content: {
						type: "SEQ",
						members: [
							{type: "SYMBOL", name: "_concat"},
							{
								type: "CHOICE",
								members: [{type: "SYMBOL", name: "interpolation"}, {type: "SYMBOL", name: "identifier"}, {type: "ALIAS", value: "identifier"}]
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
				members: [{type: "SYMBOL", name: "_selector"}, {type: "STRING", value: Operator}, {type: "SYMBOL", name: "_selector"}]
			}
		},
		`grammar.rules.${Name}`
	);
}

// 括弧の追加位置と，空の形へ置き換える閉括弧の位置を照合する
for(const Name of ["_include_arguments", "arguments", "list_value", "parameters", "pseudo_class_arguments"]) {
	const Open = Name === "list_value" || Name === "parameters" ?
	{type: "STRING", value: "("} :
	{type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "("}};
	const Close =
	Name === "_include_arguments" ? {type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: ")"}} : {type: "STRING", value: ")"};
	AssertGrammarShape(Grammar.rules[Name], {type: "SEQ", members: [Open, {}, Close]}, `grammar.rules.${Name}`);
}

for(const Name of ["_include_arguments", "parameters"]) {
	const Argument = Name === "parameters" ?
	{type: "SYMBOL", name: "parameter"} :
	{type: "ALIAS", value: "argument", content: {type: "SYMBOL", name: "_include_argument"}};
	AssertGrammarShape(
		Grammar.rules[Name].members[1],
		{type: "SEQ", members: [Argument, {type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, Argument]}}]},
		`grammar.rules.${Name}.members.1`
	);
	AssertGrammarShape(
		Grammar.rules[Name].members[2],
		Name === "parameters" ? {type: "STRING", value: ")"} : {type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: ")"}},
		`grammar.rules.${Name}.members.2`
	);
}

AssertGrammarShape(
	Grammar.rules.namespace_selector,
	{
		type: "PREC_LEFT",
		value: 0,
		content:
		{type: "SEQ", members: [{type: "SYMBOL", name: "_selector"}, {type: "STRING", value: "|"}, {type: "SYMBOL", name: "_selector"}]}
	},
	"grammar.rules.namespace_selector"
);

const PseudoValue =
{type: "CHOICE", members: [{type: "SYMBOL", name: "_selector"}, {type: "REPEAT1", content: {type: "SYMBOL", name: "_value"}}]};

AssertGrammarShape(
	Grammar.rules.pseudo_class_arguments.members[1],
	{
		type: "CHOICE",
		members: [
			{
				type: "SEQ",
				members: [PseudoValue, {type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, PseudoValue]}}]
			},
			{type: "BLANK"}
		]
	},
	"grammar.rules.pseudo_class_arguments.members.1"
);

AssertGrammarShape(
	Grammar.rules.list_value.members[1],
	{
		type: "SEQ",
		members: [
			{type: "SYMBOL", name: "_value"},
			{type: "REPEAT1", content: {type: "SEQ", members: [{type: "STRING", value: ","}, {type: "SYMBOL", name: "_value"}]}}
		]
	},
	"grammar.rules.list_value.members.1"
);

// 編集するセレクター
const Selector = Grammar.rules.keyframe_block.members[0];

// 小数の位置とカンマで並べる位置の文法への拡張
Grammar.rules.float_value.members[0].content = {type: "PATTERN", value: NumPattern};
Selector.members.push({type: "SYMBOL", name: "float_value"});

const MoreSelectors = {type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, Selector]}};

// 語で始まる位置の並びはキーフレームの並びの中だけで読み，数値で始まる並びは読込の本体の中でも同じノードへ読む
Grammar.rules._word_keyframe_block = structuredClone(Grammar.rules.keyframe_block);

Grammar.rules._word_keyframe_block.members[0] =
{type: "SEQ", members: [{type: "CHOICE", members: Selector.members.slice(0, 2)}, MoreSelectors]};

Grammar.rules.keyframe_block.members[0] =
{type: "SEQ", members: [{type: "CHOICE", members: Selector.members.slice(2)}, MoreSelectors]};

// 読込の本体では，百分率が続く語だけを通常のタグ名と区別する
const Percentage = {
	type: "CHOICE",
	members: [["float_value", NumPattern], ["integer_value", "[+-]?[0-9]+"]].map(
		([Name, NumberText]) => ({type: "ALIAS", content: {type: "PATTERN", value: NumberText + "%"}, named: true, value: Name})
	)
};

const PositionSeparator = {type: "STRING", value: ","};

Grammar.rules._mixed_keyframe_block = {
	type: "SEQ",
	members: [
		{
			type: "CHOICE",
			members:
			["from", "to"].map(Value => ({type: "ALIAS", content: {type: "SYMBOL", name: "_leading_" + Value}, named: true, value: Value}))
		},
		PositionSeparator,
		Percentage,
		{
			type: "REPEAT",
			content: {type: "SEQ", members: [PositionSeparator, {type: "CHOICE", members: [...Selector.members.slice(0, 2), Percentage]}]}
		},
		Grammar.rules.keyframe_block.members[1]
	]
};

// 属性名の位置だけ値より優先し，引用符内の空白を属性値へ残す
Grammar.rules._attribute_identifier = {type: "TOKEN", content: {type: "PREC", value: 1, content: Grammar.rules.identifier}};
Grammar.rules.attribute_selector.members[2].content.members[0] = {type: "SYMBOL", name: "_attribute_identifier"};

Grammar.rules._attribute_namespace = {
	type: "PREC_LEFT",
	value: 1,
	content: {
		type: "SEQ",
		members: [
			{type: "ALIAS", content: {type: "SYMBOL", name: "_attribute_identifier"}, named: true, value: "tag_name"},
			{type: "STRING", value: "|"},
			{type: "ALIAS", content: {type: "SYMBOL", name: "identifier"}, named: true, value: "tag_name"}
		]
	}
};

// 属性の名前も，クラス・ID の名前と同じく補間を含めれる (`[#{$name}]`, `[data-#{$name}]`)
Grammar.rules.attribute_selector.members[2].content.members.push(
	{type: "SYMBOL", name: "_attribute_namespace"},
	{type: "SYMBOL", name: "_concatenated_identifier"}
);

// 名前空間を持たない事を表す，区切だけを前に置く名前も受理する
Grammar.rules.namespace_selector.content.members[0] =
{type: "CHOICE", members: [Grammar.rules.namespace_selector.content.members[0], {type: "BLANK"}]};

// 変数の末尾の指定は値と区別し，両指定の順と併用を保持する
Grammar.rules.variable_flag =
{type: "CHOICE", members: [{type: "STRING", value: "!default"}, {type: "STRING", value: "!global"}]};

for(const Name of ["declaration", "last_declaration"]) {
	const Declaration = Name === "declaration" ? Grammar.rules[Name] : Grammar.rules[Name].content;
	Declaration.members[4].members.unshift({type: "REPEAT1", content: {type: "SYMBOL", name: "variable_flag"}});
}

// モジュールの別名・再公開する名前・設定は独立した節として読む
Grammar.rules.module_alias = {type: "SEQ", members: [{type: "STRING", value: "as"}, {type: "SYMBOL", name: "module_name"}]};

// 名前のエスケープは，１６進の終端の空白も同じトークンとして読む
const NameEscape = "\\\\(?:[0-9a-fA-F]{1,6}(?:\\r\\n|[ \\t\\n\\r\\f])?|[^0-9a-fA-F\\n\\r\\f])";

Grammar.rules.identifier.value =
`(?:--|-?(?:[a-zA-Z_\\x{80}-\\x{10FFFF}]|${NameEscape}))(?:[a-zA-Z0-9_\\x{80}-\\x{10FFFF}-]|${NameEscape})*`;

const Identifier = Grammar.rules.identifier.value;

Grammar.rules.module_name = {type: "PATTERN", value: `${Identifier}\\*?|\\*`};

Grammar.rules.module_members = {
	type: "SEQ",
	members: [
		{type: "CHOICE", members: [{type: "STRING", value: "hide"}, {type: "STRING", value: "show"}]},
		{type: "CHOICE", members: [{type: "SYMBOL", name: "identifier"}, {type: "SYMBOL", name: "variable"}]},
		{
			type: "REPEAT",
			content: {
				type: "SEQ",
				members: [
					{type: "STRING", value: ","},
					{type: "CHOICE", members: [{type: "SYMBOL", name: "identifier"}, {type: "SYMBOL", name: "variable"}]}
				]
			}
		}
	]
};

Grammar.rules.module_configuration =
{type: "SEQ", members: [{type: "STRING", value: "with"}, {type: "SYMBOL", name: "parameters"}]};

for(const Name of ["forward_statement", "use_statement"]) {
	const Clauses = Name === "forward_statement" ?
	["module_alias", "module_members", "module_configuration"] :
	["module_alias", "module_configuration"];
	Grammar.rules[Name].members.splice(
		2,
		0,
		...Clauses.map(Clause => ({type: "CHOICE", members: [{type: "SYMBOL", name: Clause}, {type: "BLANK"}]}))
	);
}

// 補間を含む関数名は閉じ迄を名前の内部へ含め，値とセレクターの回復へ分断しない
Grammar.rules.call_expression.members[0].content.members.push({type: "SYMBOL", name: "_concatenated_identifier"});
// 汎用の値が補間の開始の # を吸収する前に，密着した名前の接頭部を読む
// 外部スキャナーの列挙との番号の対応を保ち，既存のトークンの後へ追加する
Grammar.externals.push({type: "SYMBOL", name: "_interpolated_name_prefix"});

Grammar.rules._concatenated_identifier.members[0].members[0] = {
	type: "CHOICE",
	members: [
		{type: "SYMBOL", name: "identifier"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_interpolated_name_prefix"}, named: true, value: "identifier"}
	]
};

// 関数とミックスインの修飾名は，変数と同じ名前空間を取る
Grammar.rules.qualified_mixin_name = {type: "PATTERN", value: `${Identifier}\\.${Identifier}`};
Grammar.rules.call_expression.members[0].content.members.push({type: "SYMBOL", name: "qualified_mixin_name"});

Grammar.rules.include_statement.members[1] =
{type: "CHOICE", members: [Grammar.rules.include_statement.members[1], {type: "SYMBOL", name: "qualified_mixin_name"}]};

// `>>>` は１つの記法の結合子として，子の結合子と同じノードへ読む
Grammar.rules.child_selector.content.members[1] =
{type: "CHOICE", members: [Grammar.rules.child_selector.content.members[1], {type: "STRING", value: ">>>"}]};

// 相対セレクターは並びの要素の開始位置に限り，既存の結合子ノードへ読む
Grammar.rules._relative_selector = {type: "CHOICE", members: []};

for(const Name of ["adjacent_sibling_selector", "child_selector", "sibling_selector"]) {
	const RelativeName = "_relative_" + Name;
	Grammar.rules[RelativeName] = {type: "SEQ", members: Grammar.rules[Name].content.members.slice(1)};
	Grammar.rules._relative_selector.members.push(
		{type: "ALIAS", content: {type: "SYMBOL", name: RelativeName}, named: true, value: Name}
	);
}

const SelectorChoice =
{type: "CHOICE", members: [{type: "SYMBOL", name: "_selector"}, {type: "SYMBOL", name: "_relative_selector"}]};

Grammar.rules.selectors.members[0] = SelectorChoice;
Grammar.rules.selectors.members[1].content.members[1] = SelectorChoice;

// 本体の前の並びの要素は，片側又は両側の複合セレクターを欠く結合子と，連続する結合子も，同じ結合子のノードへ読む
const CombinatorNames = ["adjacent_sibling_selector", "child_selector", "sibling_selector"];

const OpenSelectors =
CombinatorNames.map(Name => ({type: "ALIAS", content: {type: "SYMBOL", name: "_open_" + Name}, named: true, value: Name}));

const LeadingCombinators = {
	type: "CHOICE",
	members:
	CombinatorNames.map(Name => ({type: "ALIAS", content: {type: "SYMBOL", name: "_body_" + Name}, named: true, value: Name}))
};

const BodySelector = {type: "CHOICE", members: [{type: "SYMBOL", name: "_selector"}, ...OpenSelectors, LeadingCombinators]};

for(const Name of CombinatorNames) {
	const Members = Grammar.rules[Name].content.members;
	const BodyName = "_body_" + Name;
	Grammar.rules["_open_" + Name] = {type: "SEQ", members: Members.slice(0, -1)};
	Grammar.rules[BodyName] = {type: "SEQ", members: [Members[1], {type: "CHOICE", members: [BodySelector, {type: "BLANK"}]}]};
	// 複合セレクターの後も先頭と同じ結合子の並びを読む（`>>>` は１つの記法）
	const PairName = "_paired_" + Name;
	Grammar.rules[PairName] = {type: "SEQ", members: [...Members.slice(0, -1), LeadingCombinators]};
	BodySelector.members.push({type: "ALIAS", content: {type: "SYMBOL", name: PairName}, named: true, value: Name});
}

// 末尾のカンマも並びの子として読む
Grammar.rules._body_selectors = structuredClone(Grammar.rules.selectors);
Grammar.rules._body_selectors.members[0] = BodySelector;
Grammar.rules._body_selectors.members[1].content.members[1] = BodySelector;
Grammar.rules._body_selectors.members.push({type: "CHOICE", members: [{type: "STRING", value: ","}, {type: "BLANK"}]});

const BodySelectors = {type: "ALIAS", content: {type: "SYMBOL", name: "_body_selectors"}, named: true, value: "selectors"};

Grammar.rules.rule_set.members[0] = BodySelectors;

// `extend` の対象はセレクターであり，値の式でなく，名前・ネストの記号・補間と，ID・プレースホルダーのセレクターを受理する
const ExtendTargets = Grammar.rules.extend_statement.members[1].members;

if(ExtendTargets[0].name !== "_value") throw new Error("SCSS grammar shape mismatch at extend_statement");

ExtendTargets.splice(
	0,
	1,
	{
		type: "PREC",
		value: -1,
		content: {
			type: "CHOICE",
			members: [
				{type: "ALIAS", content: {type: "SYMBOL", name: "identifier"}, named: true, value: "plain_value"},
				...["plain_value", "nesting_selector", "_concatenated_identifier"].map(Name => ({type: "SYMBOL", name: Name}))
			]
		}
	}
);

ExtendTargets.push({type: "SYMBOL", name: "id_selector"}, {type: "SYMBOL", name: "placeholder"});

// 未知のアット規則の関数を条件として読み，既存の条件の優先順位を保つ
Grammar.rules._at_query =
{type: "CHOICE", members: [{type: "SYMBOL", name: "_query"}, {type: "SYMBOL", name: "call_expression"}]};

Grammar.rules.at_rule.members[1].members[0].members[0] = {type: "SYMBOL", name: "_at_query"};
Grammar.rules.at_rule.members[1].members[0].members[1].content.members[1] = {type: "SYMBOL", name: "_at_query"};

// 括弧の並びの末尾カンマを受理し，単一要素のリストも値と区別する
for(const Name of ["_include_arguments", "list_value", "parameters"]) {
	Grammar.rules[Name].members.splice(2, 0, {type: "CHOICE", members: [{type: "STRING", value: ","}, {type: "BLANK"}]});
}

Grammar.rules.list_value.members[1].members[1].type = "REPEAT";
Grammar.rules.list_value = {type: "PREC", value: -2, content: Grammar.rules.list_value};
// 空のリストを幅０の数値へ読み替えず，同じリストのノードへ読む
Grammar.rules._empty_list_value = {type: "SEQ", members: [{type: "STRING", value: "("}, {type: "STRING", value: ")"}]};

Grammar.rules._value.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_empty_list_value"}, named: true, value: "list_value"}
);

// 空の実引数・仮引数と，閉括弧前の空白は欠落した値として読まない
for(const Name of ["_include_arguments", "parameters"]) {
	const Members = Grammar.rules[Name].members;
	Members[1] = {type: "CHOICE", members: [Members[1], {type: "BLANK"}]};
	Members[Members.length - 1] = {type: "STRING", value: ")"};
}

// 読込の実引数は名前の後の空白を許し，通常の関数呼出の密着の条件へ広げない
Grammar.rules._include_arguments.members[0] = {type: "STRING", value: "("};

// 空白で並べる値の規則の返戻
const ValueListRule = Gap => (
	{
		type: "PREC_LEFT",
		value: 0,
		content: {
			type: "SEQ",
			members:
			[{type: "SYMBOL", name: "_value"}, {type: "REPEAT", content: {type: "SEQ", members: [Gap, {type: "SYMBOL", name: "_value"}]}}]
		}
	}
);

// 値を直接並べる事の出来る位置でも，関数の名前と開括弧を分ける間隙は宣言と同じく読む
Grammar.rules._value_sequence =
ValueListRule({type: "CHOICE", members: [{type: "SYMBOL", name: "_function_gap"}, {type: "BLANK"}]});

// 値を１つだけ取って居た位置の並びは，要素の間の空白・コメントを外部スキャナーが確かめ，値に密着する演算子と単位を次の値のトークンへ吸収しない
Grammar.rules._spaced_values = ValueListRule({type: "SYMBOL", name: "_value_gap"});

const ValueSequence = {type: "SYMBOL", name: "_value_sequence"};
const SpacedValues = {type: "SYMBOL", name: "_spaced_values"};

// 文が式を受け取る位置では，空白とカンマの並びを文の内側へ含める
Grammar.rules._expression_list = {
	type: "PREC_LEFT",
	value: 0,
	content: {
		type: "SEQ",
		members: [
			ValueSequence,
			{type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, ValueSequence]}},
			{type: "CHOICE", members: [{type: "STRING", value: ","}, {type: "BLANK"}]}
		]
	}
};

const ExpressionList = {type: "SYMBOL", name: "_expression_list"};

Grammar.rules._spaced_list =
JSON.parse(JSON.stringify(Grammar.rules._expression_list).replaceAll("_value_sequence", "_spaced_values"));

const SpacedList = {type: "SYMBOL", name: "_spaced_list"};

// 空白で並べる値を，仮引数の既定値と `include` の実引数でも受理する
Grammar.rules.parameter.members[1].members[0].members[1].content = ValueSequence;
Grammar.rules._include_argument.members[1].content = ValueSequence;
// 再公開の設定だけに許される `default` の指定は，通常の仮引数へ広げない
Grammar.rules._module_parameter = structuredClone(Grammar.rules.parameter);

Grammar.rules._module_parameter.members.push(
	{
		type: "CHOICE",
		members: [{type: "ALIAS", content: {type: "STRING", value: "!default"}, named: true, value: "variable_flag"}, {type: "BLANK"}]
	}
);

Grammar.rules._module_parameters = structuredClone(Grammar.rules.parameters);

// 再公開の仮引数の並びと要素
const ModuleParams = Grammar.rules._module_parameters.members[1].members[0];
const ModuleParam = {type: "ALIAS", content: {type: "SYMBOL", name: "_module_parameter"}, named: true, value: "parameter"};

ModuleParams.members[0] = ModuleParam;
ModuleParams.members[1].content.members[1] = ModuleParam;
Grammar.rules._forward_configuration = structuredClone(Grammar.rules.module_configuration);

Grammar.rules._forward_configuration.members[1] =
{type: "ALIAS", content: {type: "SYMBOL", name: "_module_parameters"}, named: true, value: "parameters"};

Grammar.rules.forward_statement.members[4].members[0] = // 再公開文の設定部分
{type: "ALIAS", content: {type: "SYMBOL", name: "_forward_configuration"}, named: true, value: "module_configuration"};

// 文字列のエスケープは次の字と組で読み，バックスラッシュの直後の引用符を閉じと区別する（１６進の字の後の１つの改行は，エスケープを終える空白である）
// 中身は行コメントの開始より優先して読む
// 補間の中の引用符は外側の文字列を閉じない為，補間を閉じ迄読める中身は外部スキャナーが返す
for(const [Idx, Quote] of ["'", "\""].entries()) {
	AssertGrammarShape(
		Grammar.rules.string_value.members[Idx],
		{type: "SEQ", members: [{type: "STRING", value: Quote}, {type: "PATTERN"}, {type: "STRING", value: Quote}]},
		`grammar.rules.string_value.members.${Idx}`
	);
	Grammar.rules.string_value.members[Idx].members[1] = {
		type: "CHOICE",
		members: [
			{type: "SYMBOL", name: Idx ? "_double_quoted_text" : "_single_quoted_text"},
			{
				type: "TOKEN",
				content: {
					type: "PREC",
					value: 1,
					content: {type: "PATTERN", value: `(?:[^${Quote}\\\\\\n]|\\\\(?:\\r\\n|.|\\n|[0-9a-fA-F]{1,6}\\r?\\n))*`}
				}
			}
		]
	};
}

// 斜線の後のハッシュは次の字迄を語の一部とし，ハッシュの後の `/*` は囲みのコメントの開始として読む (`a/#/* b */`)
const PlainHash = `#(?:\\/#)*(?:[^\\/\\s,;!<>{}()\\[\\]]|\\/[^\\*\\s#,;!<>{}()\\[\\]])`;

// 値の中の `//` は行コメントの開始として読み，URL のスキームと `=` に続く物を除いて値のトークンへ含めない
// 比較の記号と，斜線に続く補間の開始も，語の一部へ含めない
for(const Idx of [0, 2]) {
	const Choice = Grammar.rules.plain_value.content.members[Idx].content.members;
	AssertGrammarShape(
		Choice[1],
		{type: "PATTERN", value: "\\/[^\\*\\s,;!{}()\\[\\]]"},
		`grammar.rules.plain_value.content.members.${Idx}.slash`
	);
	// 値の先頭の斜線に続く変数は，除算の右辺として読む
	Choice[1].value =
	Idx ? `\\/(?:[^\\*\\/\\s#,;!<>{}()\\[\\]"']|${PlainHash})` : `\\/(?:[^\\*\\/$#\\s,;!<>{}()\\[\\]"']|${PlainHash})`;
	// `=` に続く引用符の中身も，密着した同じ値のトークンとする
	if(Idx) {
		AssertGrammarShape(
			Choice[0],
			{type: "PATTERN", value: "[^/\\s,;!{}()\\[\\]]"},
			"grammar.rules.plain_value.content.members.2.text"
		);
		Choice[0].value = `[^/\\s#,;!<>{}()\\[\\]"']|#+(?:\\/#+)*(?:[^\\/\\s#,;!<>{}()\\[\\]"']|\\/[^\\*\\s#,;!<>{}()\\[\\]"'])`;
		Choice.push({type: "PATTERN", value: "[:=]\\/\\/|=(?:\"[^\"\\n]*\"|'[^'\\n]*')"});
	}
}

// 斜線とハッシュに続く名前は，１字でも語とする (`1/#f`)
AssertGrammarShape(
	Grammar.rules.plain_value.content.members[1],
	{type: "PATTERN", value: "[a-zA-Z]"},
	"grammar.rules.plain_value.content.members.1"
);

Grammar.rules.plain_value.content.members[1].value = "(?:\\/#)?[a-zA-Z]";

// 型の構文の，山括弧で囲む名前と繰返の記号は，比較の演算と区別して１つの語とする
Grammar.rules.plain_value.content = {
	type: "CHOICE",
	members: [Grammar.rules.plain_value.content, {type: "PATTERN", value: "<\\/?[a-zA-Z][a-zA-Z0-9-]*\\/?>[+#]?"}]
};

AssertGrammarShape(Grammar.rules.js_comment.content, {type: "PREC", value: -1}, "grammar.rules.js_comment.content");
// 値の後でも，除算の記号より長い行コメントの開始を選ぶ
Grammar.rules.js_comment.content.value = 0;
// 変数の名前と其の名前空間も，識別子と同じ字を取る
Grammar.rules.variable.value = `(?:${Identifier}\\.)?\\$${Identifier}`;
// 旧来のプロパティーの接頭記号も名前へ含め，通常の宣言と末尾の宣言で同じ名前と値の並びを読む
Grammar.rules._hacked_property = {type: "SEQ", members: [{type: "STRING", value: "*"}, {type: "SYMBOL", name: "identifier"}]};

for(const Name of ["declaration", "last_declaration"]) {
	const Declaration = Name === "declaration" ? Grammar.rules[Name] : Grammar.rules[Name].content;
	const Property = Declaration.members[0].content;
	Declaration.members[0].content = {type: "CHOICE", members: [Property, {type: "SYMBOL", name: "_hacked_property"}]};
	// 空白又はコメントに続く開括弧を，前の語へ密着する実引数の開きと区別する
	const Separator = Declaration.members[3].content.members[0];
	AssertGrammarShape(
		Separator,
		{type: "CHOICE", members: [{type: "STRING", value: ","}, {type: "BLANK"}]},
		`grammar.rules.${Name}.separator`
	);
	Separator.members.push({type: "SYMBOL", name: "_function_gap"});
	// 並びの規則を挟まず，元の値と反復の後に末尾のカンマだけを加え，値毎の還元と演算子の優先を元の文法と揃える
	Declaration.members.splice(4, 0, {type: "CHOICE", members: [{type: "STRING", value: ","}, {type: "BLANK"}]});
	// 重要指定は値の並びの要素として読む
	const Flags = Declaration.members[5];
	AssertGrammarShape(Flags.members[1], {type: "SYMBOL", name: "important"}, `grammar.rules.${Name}.important`);
	Flags.members.splice(1, 1);
}

// 末尾の宣言も変数を宣言名に取る
Grammar.rules.last_declaration.content.members[0] = Grammar.rules.declaration.members[0];

// 角括弧のリストでも，各要素は空白で並べた値を取る
const GridItems = Grammar.rules.grid_value.members[1].members;

GridItems[0] = GridItems[1].content.members[1] = SpacedValues;

// ルートへ移す規則は，セレクターを通常の規則と同じ並びで読み，外す規則の指定をマップの対として読む
Grammar.rules.at_root_statement.members[1] =
{type: "CHOICE", members: [{type: "SYMBOL", name: "map"}, BodySelectors, {type: "BLANK"}]};

// 二項演算子としても読める記号は，左辺が在る時に前置演算子へ還元しない
Grammar.rules._prefix_operator = {
	type: "PREC",
	value: 0,
	content: {type: "CHOICE", members: ["+", "-", "/", "not"].map(Value => ({type: "STRING", value: Value}))}
};

// 前置の演算子の被演算子は値として読み，条件・返戻・実引数にも同じ式を使う
Grammar.rules.unary_expression = {
	type: "PREC_RIGHT",
	value: 5,
	content: {type: "SEQ", members: [{type: "SYMBOL", name: "_prefix_operator"}, {type: "SYMBOL", name: "_value"}]}
};

// 数値へ密着する単位の `%` を優先する為，剰余の記号は優先の弱いパターンのトークンとする
const Modulo = {type: "PATTERN", value: "%"};
const ModuloOperator = {type: "ALIAS", content: Modulo, named: false, value: "%"};

// 剰余の右辺の前かを外部スキャナーへ伝える為，返される事の無い外部トークンを記号の後の選択肢に置く
Grammar.rules.binary_expression.content.members[1].members.push(
	ModuloOperator,
	{type: "SEQ", members: [ModuloOperator, {type: "SYMBOL", name: "_modulo_operand"}]}
);

Grammar.rules._value.members.push({type: "SYMBOL", name: "unary_expression"});

// 右辺を持たない `%` と，補間へ密着して数値の単位を成す `%` は，剰余の演算と区別して値の並びのテキストとして読む
Grammar.rules._percent_value = {
	type: "CHOICE",
	members:
	[["_value", Modulo], ["_concatenated_identifier", {type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "%"}}]].map(
		([Name, Percent]) =>
		({type: "SEQ", members: [{type: "SYMBOL", name: Name}, {type: "ALIAS", content: Percent, named: true, value: "plain_value"}]})
	)
};

// 右辺の有無が決まる迄は剰余と同じ順位で読む
Grammar.rules._percent_value = {type: "PREC_RIGHT", value: 4, content: Grammar.rules._percent_value};
Grammar.rules._value.members.push({type: "SYMBOL", name: "_percent_value"});
// 括弧の内側は空白で区切る値の並びも受理する
Grammar.rules.parenthesized_value.members[1] = SpacedValues;
Grammar.rules.parenthesized_value = {type: "PREC_LEFT", value: 0, content: Grammar.rules.parenthesized_value};
Grammar.rules.list_value.content.members[1].members[0] = SpacedValues;
Grammar.rules.list_value.content.members[1].members[1].content.members[1] = SpacedValues;
// 補間の中身も同じ並びとする
Grammar.rules.interpolation.members[1] = SpacedList;

for(
	const Name of [
		"debug_statement",
		"each_statement",
		"else_if_clause",
		"error_statement",
		"if_statement",
		"return_statement",
		"warn_statement",
		"while_statement"
	]
) {
	const Statement = Grammar.rules[Name];
	const Value = Statement.members.map(Member => Member.type === "FIELD" ? Member.content : Member).find(
		Member => Member.type === "SYMBOL" && Member.name === "_value"
	);
	AssertGrammarShape(Value, {type: "SYMBOL", name: "_value"}, `grammar.rules.${Name}.value`);
	Value.name = SpacedList.name;
}

// 読込条件は，レイヤー・特性の対応・メディア条件を区切無に並べる
const ImportQueries = Grammar.rules.import_statement.members[2].members[0].members;

ImportQueries[0] = ImportQueries[1].content.members[1] = {type: "REPEAT1", content: {type: "SYMBOL", name: "_query"}};

// 読込の列は，既存の CSS の読込条件を各項目へ保った儘カンマで区切る
const ImportItem =
{type: "PREC_LEFT", value: 0, content: {type: "SEQ", members: Grammar.rules.import_statement.members.slice(1, -1)}};

Grammar.rules.import_statement.members.splice(
	1,
	2,
	ImportItem,
	{type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, ImportItem]}}
);

// セレクターの名前を取る位置では，通常の名前と補間した名前を同じフィールドへ読む
for(const Name of ["id_selector", "placeholder", "pseudo_element_selector"]) {
	const Member = Grammar.rules[Name].members[Name === "placeholder" ? 1 : 2];
	const Identifier = Name === "placeholder" ? Member : Member.content;
	const Choice = {type: "CHOICE", members: [Identifier, {type: "SYMBOL", name: "_concatenated_identifier"}]};
	if(Name === "placeholder") Grammar.rules[Name].members[1] = Choice;
	else Member.content = Choice;
}

// 継承の擬似クラスは文末迄を対象とし，本体を探すセレクターの先読を使わない
const ExtendPseudo =
{type: "ALIAS", content: {type: "SYMBOL", name: "_extend_pseudo"}, named: true, value: "pseudo_class_selector"};

const ExtendSelector = {type: "CHOICE", members: [{type: "SYMBOL", name: "_selector"}, ExtendPseudo]};
// 型セレクターと擬似クラスの名前を１語で読む場合も，直後の引数を同じ構文で読む
const ExtendArguments = Grammar.rules.pseudo_class_selector.members[3];

AssertGrammarShape(
	ExtendArguments,
	{type: "CHOICE", members: [{}, {type: "BLANK"}]},
	"grammar.rules.pseudo_class_selector.arguments"
);

ExtendTargets.push({type: "SEQ", members: [{type: "SYMBOL", name: "plain_value"}, ExtendArguments.members[0]]});

Grammar.rules._extend_pseudo =
{type: "SEQ", members: [ExtendSelector, {type: "STRING", value: ":"}, ...Grammar.rules.pseudo_class_selector.members.slice(2)]};

Grammar.rules._extend_list = {
	type: "SEQ",
	members: [ExtendSelector, {type: "REPEAT1", content: {type: "SEQ", members: [{type: "STRING", value: ","}, ExtendSelector]}}]
};

// 既存の単一の対象の木は保ち，複数の対象だけを並びのノードへ読む
Grammar.rules.extend_statement.members[1] = {
	type: "CHOICE",
	members: [
		Grammar.rules.extend_statement.members[1],
		{type: "ALIAS", content: {type: "SYMBOL", name: "_extend_list"}, named: true, value: "selectors"},
		ExtendPseudo
	]
};

Grammar.rules.extend_statement.members.splice(
	2,
	0,
	{type: "CHOICE", members: [{type: "STRING", value: "!optional"}, {type: "BLANK"}]}
);

// 反復の分解する変数の数を制限せず，既存のキーと値のフィールドを保つ
Grammar.rules.each_statement.members[1].members[0].members.push(
	{
		type: "REPEAT",
		content: {type: "SEQ", members: [Grammar.rules.each_statement.members[1].members[0].members[0], {type: "STRING", value: ","}]}
	}
);

// 正しい記号の後へ余分な字が続く綴りは，記号と残りへ分けず，欠落を持つ形として読む
const Unreadable = (Pattern, Value) => (
	{
		type: "SEQ",
		members: [
			{type: "TOKEN", content: {type: "PATTERN", value: Pattern}},
			{type: "ALIAS", content: {type: "SYMBOL", name: "_unread_part"}, named: false, value: Value}
		]
	}
);

// 繰返の語は，名前の字が続かない時だけ語として読む
const LoopWord = (...Words) => (
	{
		type: "CHOICE",
		members: [
			...Words.map(Value => ({type: "STRING", value: Value})),
			Unreadable(`(?:${Words.join("|")})[a-zA-Z0-9_\\x{80}-\\x{10FFFF}-]+`, Words[0])
		]
	}
);

AssertGrammarShape(
	Grammar.rules.for_statement,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "@for"},
			{type: "SYMBOL", name: "variable"},
			{type: "STRING", value: "from"},
			{type: "FIELD", name: "from", content: {type: "SYMBOL", name: "_value"}},
			{type: "STRING", value: "through"},
			{type: "FIELD", name: "through", content: {type: "SYMBOL", name: "_value"}},
			{type: "SYMBOL", name: "block"}
		]
	},
	"grammar.rules.for_statement"
);

Grammar.rules.for_statement.members[2] = LoopWord("from");
// 始点の後の間隙は，次の値か範囲の終端の語かを読む迄，値の並びを還元しない
Grammar.rules.for_statement.members[3].content = Grammar.rules._spaced_values.content;
Grammar.rules.for_statement.members[5].content = SpacedValues;

// 間隙を挟む範囲の終端の語は，直前の数の単位へ含めず，後に密着する値と分ける
Grammar.rules.for_statement.members[4] = {
	type: "SEQ",
	members: [{type: "CHOICE", members: [{type: "SYMBOL", name: "_range_gap"}, {type: "BLANK"}]}, LoopWord("through", "to")]
};

Grammar.rules.each_statement.members[3] = LoopWord("in");

// マップのキーは任意の値の並びとし，コロンへ密着する語だけを値のトークンから分ける
const MapKeyIdentifier =
{type: "ALIAS", content: {type: "SYMBOL", name: "_map_key_identifier"}, named: true, value: "plain_value"};

const KeyUnary = {type: "ALIAS", content: {type: "SYMBOL", name: "_key_unary"}, named: true, value: "unary_expression"};

// キーの末尾の語が演算の右の被演算子に為る形も，値の演算と同じ優先順位で読む
Grammar.rules._key_unary = structuredClone(Grammar.rules.unary_expression);
Grammar.rules._key_unary.content.members[1] = {type: "CHOICE", members: [MapKeyIdentifier, KeyUnary]};

Grammar.rules._key_binary = {
	type: "PREC_LEFT",
	value: 1,
	content: {
		type: "SEQ",
		members: [...Grammar.rules.binary_expression.content.members.slice(0, 2), Grammar.rules._key_unary.content.members[1]]
	}
};

const MapKeyEnd = {
	type: "CHOICE",
	members: [
		MapKeyIdentifier,
		KeyUnary,
		{type: "ALIAS", content: {type: "SYMBOL", name: "_key_binary"}, named: true, value: "binary_expression"}
	]
};

// 名前空間の区切は後の名前へ密着する物だけを読む
Grammar.rules.namespace_selector = {
	type: "CHOICE",
	members: [
		Grammar.rules.namespace_selector,
		{
			type: "SEQ",
			members: [{type: "CHOICE", members: [{type: "SYMBOL", name: "_selector"}, {type: "BLANK"}]}, Unreadable("\\|\\s+", "|")]
		}
	]
};

Grammar.rules.pair = {
	type: "SEQ",
	members: [
		{
			type: "FIELD",
			name: "key",
			content: {
				type: "CHOICE",
				members: [
					SpacedValues,
					MapKeyEnd,
					{type: "SEQ", members: [...Grammar.rules._spaced_values.content.members, {type: "SYMBOL", name: "_value_gap"}, MapKeyEnd]}
				]
			}
		},
		{type: "STRING", value: ":"},
		{type: "FIELD", name: "value", content: SpacedValues}
	]
};

// 閉じる物と閉じない物で，開きからキーと値の対の並び迄を共有する
Grammar.rules._map_pairs = {
	type: "SEQ",
	members: [
		{type: "STRING", value: "("},
		{type: "SYMBOL", name: "pair"},
		{type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, {type: "SYMBOL", name: "pair"}]}}
	]
};

// 並びの後のカンマの前で，後の対が続くかを早く決めない様に，参照元へ展開する
Grammar.inline.push("_map_pairs");

Grammar.rules.map = {
	type: "SEQ",
	members: [
		{type: "SYMBOL", name: "_map_pairs"},
		{type: "CHOICE", members: [{type: "STRING", value: ","}, {type: "BLANK"}]},
		{type: "STRING", value: ")"}
	]
};

Grammar.rules._value.members.push({type: "SYMBOL", name: "map"});

// プロパティーのネストも宣言と本体の役割を保ち，値を持たない形を受理する
// 波括弧で終わるカスタムプロパティーの値は区切迄続く為，本体の直後の区切は空の宣言でなく此の宣言の終端として読む
Grammar.rules._nested_declaration = {
	type: "PREC_RIGHT",
	value: 0,
	content: {
		type: "SEQ",
		members: [
			Grammar.rules.last_declaration.content.members[0],
			{type: "STRING", value: ":"},
			// 本体の開き迄は通常の宣言と区別出来ない為，値の並びを同じ形で読む
			{type: "CHOICE", members: [{type: "SEQ", members: Grammar.rules.declaration.members.slice(2, 4)}, {type: "BLANK"}]},
			{type: "SYMBOL", name: "block"},
			{type: "CHOICE", members: [{type: "STRING", value: ";"}, {type: "BLANK"}]}
		]
	}
};

Grammar.rules._block_item.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_nested_declaration"}, named: true, value: "declaration"},
	{type: "SYMBOL", name: "keyframe_block"}
);

// 整数に密着する補間は，整数単独でも和の項でも整数の続きとして読む
Grammar.rules._anb_integer = {
	type: "PREC",
	value: 1,
	content: {type: "SEQ", members: [{type: "SYMBOL", name: "integer_value"}, {type: "SYMBOL", name: "_concatenated_identifier"}]}
};

// 擬似クラス・擬似要素の値の実引数は，セレクターの名前と `:` 等を１つに纏める汎用の値のトークンを含めず，中のセレクターを分断しない
// 整数の後の符号は，次の値の符号でなく和の演算子として読む
Grammar.rules._anb_sum = {
	type: "PREC",
	value: 1,
	content: {
		type: "CHOICE",
		members: [
			["_selector", ["integer_value"]],
			["_negated_name", ["integer_value"]],
			["_anb_integer", ["integer_value", "interpolation"]],
			["_anb_unit", ["integer_value", "interpolation"]],
			["integer_value", ["integer_value", "interpolation"]]
		].map(
			([Left, Rights]) => (
				{
					type: "SEQ",
					members: [
						Left === "_negated_name" || Left === "_anb_unit" ?
						{
							type: "ALIAS",
							content: {type: "SYMBOL", name: Left},
							named: true,
							value: Left === "_negated_name" ? "unary_expression" : "plain_value"
						} :
						{type: "SYMBOL", name: Left},
						{
							type: "CHOICE",
							members: [
								{type: "STRING", value: "+"},
								{type: "STRING", value: "-"},
								{type: "ALIAS", content: {type: "SYMBOL", name: "_attached_plus"}, named: false, value: "+"},
								{type: "ALIAS", content: {type: "SYMBOL", name: "_attached_minus"}, named: false, value: "-"}
							]
						},
						{type: "CHOICE", members: Rights.map(Name => ({type: "SYMBOL", name: Name}))}
					]
				}
			)
		)
	}
};

// 係数の補間の前の負号
Grammar.rules._negated_name =
{type: "SEQ", members: [{type: "STRING", value: "-"}, {type: "SYMBOL", name: "_concatenated_identifier"}]};

Grammar.rules._selector_value = {
	type: "CHOICE",
	members: [
		{
			type: "PREC",
			value: -1,
			content: {
				type: "CHOICE",
				members: [
					{type: "ALIAS", content: {type: "SYMBOL", name: "identifier"}, named: true, value: "plain_value"},
					{type: "SYMBOL", name: "_concatenated_identifier"},
					{type: "SYMBOL", name: "string_value"}
				]
			}
		},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_anb_sum"}, named: true, value: "binary_expression"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_anb_unit"}, named: true, value: "plain_value"},
		{type: "SYMBOL", name: "_anb_integer"},
		// 和の右の整数へ密着する補間は整数の続きであり，対象を絞る語 (`of`) を子孫と読むセレクターの名前にしない
		{
			type: "PREC",
			value: 1,
			content: {
				type: "SEQ",
				members: [
					{type: "ALIAS", content: {type: "SYMBOL", name: "_anb_sum"}, named: true, value: "binary_expression"},
					{type: "SYMBOL", name: "_concatenated_identifier"}
				]
			}
		},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_negated_name"}, named: true, value: "unary_expression"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_range_call"}, named: true, value: "call_expression"},
		...["float_value", "integer_value", "variable"].map(Name => ({type: "SYMBOL", name: Name}))
	]
};

// 実引数の要素
const SelectorArgument =
{type: "CHOICE", members: [...SelectorChoice.members, {type: "REPEAT1", content: {type: "SYMBOL", name: "_selector_value"}}]};

// セレクターを囲む括弧の中かを外部スキャナーへ伝える為，返される事の無い外部トークンを閉じの前の選択肢に置く
const SelectorEnd = {
	type: "CHOICE",
	members: [
		{type: "STRING", value: ")"},
		{type: "SEQ", members: [{type: "SYMBOL", name: "_selector_argument_end"}, {type: "STRING", value: ")"}]}
	]
};

for(const Name of ["pseudo_class_arguments", "pseudo_element_arguments"]) {
	AssertGrammarShape(Grammar.rules[Name].members[2], {type: "STRING", value: ")"}, `grammar.rules.${Name}.close`);
	Grammar.rules[Name].members[2] = SelectorEnd;
	Grammar.rules[Name].members[1] = {
		type: "CHOICE",
		members: [
			{
				type: "SEQ",
				members: [SelectorArgument, {type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, SelectorArgument]}}]
			},
			// `An+B` の対象を絞るセレクターの並び
			{
				type: "SEQ",
				members: [
					{type: "REPEAT1", content: {type: "SYMBOL", name: "_selector_value"}},
					{type: "ALIAS", content: {type: "PATTERN", value: "[oO][fF]"}, named: false, value: "of"},
					{type: "SYMBOL", name: "selectors"}
				]
			},
			{type: "BLANK"}
		]
	};
}

// `of` の前で名前にも為る `An+B` は，子の位置を指定する擬似クラスだけで値として読む
Grammar.rules.pseudo_class_selector.members[2].content.members.push({type: "SYMBOL", name: "_nth_name"});

// 名前を持たない単純セレクターへ密着する補間は，子孫結合子を持たない同一要素の指定として読む
// 補間の開始だけを確かめる外部のトークンを使い，名前・結合子の続く形の読取を保つ
// 全称セレクターへ密着する要素の名前も Sass がセレクターと読む為，後続のコロンの読みで接頭記号を持つプロパティーと区別する
Grammar.rules.compound_selector = {
	type: "CHOICE",
	members: [
		{
			type: "SEQ",
			members: [
				{
					type: "CHOICE",
					members: ["attribute_selector", "pseudo_class_selector", "universal_selector"].map(Name => ({type: "SYMBOL", name: Name}))
				},
				{type: "SYMBOL", name: "_interpolation_join"},
				{type: "SYMBOL", name: "interpolation"},
				Grammar.rules._concatenated_identifier.members[1].members[1]
			]
		},
		{
			type: "SEQ",
			members: [
				{type: "ALIAS", content: {type: "STRING", value: "*"}, named: true, value: "universal_selector"},
				{type: "ALIAS", content: {type: "SYMBOL", name: "identifier"}, named: true, value: "tag_name"}
			]
		},
		// 親の参照は，他の単純セレクターと同じく前のセレクターへ密着する
		{
			type: "PREC",
			value: 1,
			content: {type: "SEQ", members: [{type: "SYMBOL", name: "_selector"}, {type: "SYMBOL", name: "nesting_selector"}]}
		}
	]
};

Grammar.rules._selector.members.push({type: "SYMBOL", name: "compound_selector"});

// 条件の特性の名前は，変数・補間・関数の呼出・一般の括弧の条件（Media Queries の general-enclosed）でも良く，値はカンマでも並べる
Grammar.rules.feature_query.members[1] = {
	type: "CHOICE",
	members: [
		{
			type: "ALIAS",
			content:
			{type: "CHOICE", members: ["identifier", "variable", "_concatenated_identifier"].map(Name => ({type: "SYMBOL", name: Name}))},
			named: true,
			value: "feature_name"
		},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_range_call"}, named: true, value: "call_expression"},
		{type: "SYMBOL", name: "binary_query"}
	]
};

Grammar.rules.feature_query.members[3] = ExpressionList;

const QueryOperand = {type: "SYMBOL", name: "_query"};

AssertGrammarShape(
	Grammar.rules.parenthesized_query,
	{type: "SEQ", members: [{type: "STRING", value: "("}, QueryOperand, {type: "STRING", value: ")"}]},
	"grammar.rules.parenthesized_query"
);

AssertGrammarShape(
	Grammar.rules.binary_query,
	{type: "PREC_LEFT", content: {type: "SEQ", members: [QueryOperand, {type: "CHOICE"}, QueryOperand]}},
	"grammar.rules.binary_query"
);

AssertGrammarShape(
	Grammar.rules.unary_query,
	{type: "PREC", content: {type: "SEQ", members: [{type: "CHOICE"}, QueryOperand]}},
	"grammar.rules.unary_query"
);

Grammar.rules.parenthesized_query.members[1] =
{type: "CHOICE", members: [{type: "SYMBOL", name: "_query"}, {type: "SYMBOL", name: "variable"}]};

Grammar.conflicts.push(["_value", "feature_query"], ["_value", "parenthesized_query"]);

// 大文字・小文字を区別しない語の正規表現と，其れを読む記号
const AnyCase = Word => Word.replace(/[a-z]/g, Char => `[${Char}${Char.toUpperCase()}]`);
const AnyCaseWord = Word => ({type: "ALIAS", content: {type: "PATTERN", value: AnyCase(Word)}, named: false, value: Word});

// 条件の語は大文字・小文字を区別しない
const QueryWords = Object.freeze(
	[...Grammar.rules.binary_query.content.members[1].members, ...Grammar.rules.unary_query.content.members[0].members].map(
		({value: Value}) => Value
	)
);

for(const [Members, Idx] of [[Grammar.rules.binary_query.content.members, 1], [Grammar.rules.unary_query.content.members, 0]]) {
	Members[Idx].members.push(...Members[Idx].members.map(({value: Value}) => AnyCaseWord(Value)));
}

// スコープの境界は値の括弧でなく，セレクターを囲む括弧として読む
Grammar.rules._scope_boundary =
{type: "SEQ", members: [{type: "STRING", value: "("}, {type: "SYMBOL", name: "selectors"}, {type: "STRING", value: ")"}]};

const ScopeBoundary =
{type: "ALIAS", content: {type: "SYMBOL", name: "_scope_boundary"}, named: true, value: "parenthesized_value"};

Grammar.rules._scope_rule = {
	type: "SEQ",
	members: [
		{type: "ALIAS", content: {type: "STRING", value: "@scope"}, named: true, value: "at_keyword"},
		{type: "CHOICE", members: [ScopeBoundary, {type: "BLANK"}]},
		{type: "CHOICE", members: [{type: "SEQ", members: [{type: "STRING", value: "to"}, ScopeBoundary]}, {type: "BLANK"}]},
		{type: "SYMBOL", name: "block"}
	]
};

for(const Name of ["_block_item", "_top_level_item"]) {
	Grammar.rules[Name].members.push(
		{type: "ALIAS", content: {type: "SYMBOL", name: "_scope_rule"}, named: true, value: "at_rule"}
	);
}

// 論理演算は既存の二項式へ読み，通常の二項式より低い優先順位を持たせる
for(const [Operator, Precedence] of [["and", -3], ["or", -4]]) {
	const Name = "_logical_" + Operator;
	Grammar.rules[Name] = {
		type: "PREC_LEFT",
		value: Precedence,
		content:
		{type: "SEQ", members: [{type: "SYMBOL", name: "_value"}, {type: "STRING", value: Operator}, {type: "SYMBOL", name: "_value"}]}
	};
	Grammar.rules._value.members.push(
		{type: "ALIAS", content: {type: "SYMBOL", name: Name}, named: true, value: "binary_expression"}
	);
	// マップのキーの末尾の語が論理演算の右の被演算子に為る形も，同じ優先順位で読む
	Grammar.rules["_key" + Name] = structuredClone(Grammar.rules[Name]);
	Grammar.rules["_key" + Name].content.members[2] = {type: "CHOICE", members: [...MapKeyEnd.members]};
	MapKeyEnd.members.push(
		{type: "ALIAS", content: {type: "SYMBOL", name: "_key" + Name}, named: true, value: "binary_expression"}
	);
}

// 関数の名前付実引数だけを `argument` とし，既存の位置実引数の木は保つ
Grammar.rules._keyword_argument = {
	type: "SEQ",
	members: [
		{type: "FIELD", name: "name", content: {type: "SYMBOL", name: "variable"}},
		{type: "STRING", value: ":"},
		{type: "FIELD", name: "value", content: ValueSequence}
	]
};

// 名前付の実引数の要素
const KeywordArgument = {type: "ALIAS", content: {type: "SYMBOL", name: "_keyword_argument"}, named: true, value: "argument"};

// 可変長の仮引数と展開する実引数は，既存の仮引数・実引数の役割へ読む
Grammar.rules.parameter = {
	type: "CHOICE",
	members: [Grammar.rules.parameter, {type: "SEQ", members: [{type: "SYMBOL", name: "variable"}, {type: "STRING", value: "..."}]}]
};

Grammar.rules._spread_argument = {
	type: "SEQ",
	members: [{type: "FIELD", name: "value", content: {type: "SYMBOL", name: "_value"}}, {type: "STRING", value: "..."}]
};

const SpreadArgument = {type: "ALIAS", content: {type: "SYMBOL", name: "_spread_argument"}, named: true, value: "argument"};

Grammar.rules._include_argument = {type: "CHOICE", members: [Grammar.rules._include_argument, Grammar.rules._spread_argument]};

// CSS のカスタム関数は，仮引数の名前をカスタムプロパティーの名前とし，仮引数と戻値に型を書ける
AssertGrammarShape(
	Grammar.rules.function_statement,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "@function"},
			{type: "FIELD", name: "name", content: {type: "SYMBOL", name: "identifier"}},
			{type: "CHOICE", members: [{type: "SYMBOL", name: "parameters"}, {type: "BLANK"}]},
			{type: "SYMBOL", name: "block"}
		]
	},
	"grammar.rules.function_statement"
);

const CssTypes = [
	{type: "SYMBOL", name: "plain_value"},
	{type: "ALIAS", content: {type: "SYMBOL", name: "identifier"}, named: true, value: "plain_value"},
	{type: "ALIAS", content: {type: "STRING", value: "*"}, named: true, value: "plain_value"}
];

Grammar.rules._css_type = {
	type: "CHOICE",
	members:
	[...CssTypes, {type: "ALIAS", content: {type: "SYMBOL", name: "_css_type_call"}, named: true, value: "call_expression"}]
};

// `type(…)` の中は，型の名前を `|` で並べる
Grammar.rules._css_type_call = {
	type: "SEQ",
	members: [
		{type: "ALIAS", content: {type: "SYMBOL", name: "identifier"}, named: true, value: "function_name"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_css_type_arguments"}, named: true, value: "arguments"}
	]
};

Grammar.rules._css_type_arguments = {
	type: "SEQ",
	members: [
		{type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "("}},
		{type: "REPEAT1", content: {type: "CHOICE", members: [...CssTypes, {type: "STRING", value: "|"}]}},
		{type: "STRING", value: ")"}
	]
};

Grammar.rules._css_parameter = {
	type: "SEQ",
	members: [
		{type: "ALIAS", content: {type: "SYMBOL", name: "identifier"}, named: true, value: "plain_value"},
		{type: "CHOICE", members: [{type: "SYMBOL", name: "_css_type"}, {type: "BLANK"}]},
		{
			type: "CHOICE",
			members: [
				{type: "SEQ", members: [{type: "STRING", value: ":"}, {type: "FIELD", name: "default", content: ValueSequence}]},
				{type: "BLANK"}
			]
		}
	]
};

const CssParameter = {type: "ALIAS", content: {type: "SYMBOL", name: "_css_parameter"}, named: true, value: "parameter"};

Grammar.rules._css_parameters = {
	type: "SEQ",
	members: [
		{type: "STRING", value: "("},
		CssParameter,
		{type: "REPEAT", content: {type: "SEQ", members: [{type: "STRING", value: ","}, CssParameter]}},
		{type: "STRING", value: ")"}
	]
};

Grammar.rules.function_statement.members[2].members.splice(
	1,
	0,
	{type: "ALIAS", content: {type: "SYMBOL", name: "_css_parameters"}, named: true, value: "parameters"}
);

Grammar.rules.function_statement.members.splice(
	3,
	0,
	{
		type: "CHOICE",
		members: [{type: "SEQ", members: [{type: "STRING", value: "returns"}, {type: "SYMBOL", name: "_css_type"}]}, {type: "BLANK"}]
	}
);

// 空の宣言をエラー領域へ包まず，共通の空文の役割へ投影出来るノードにする
Grammar.rules.empty_statement = {type: "STRING", value: ";"};

for(const Name of ["_block_item", "_top_level_item"]) {
	AssertGrammarShape(Grammar.rules[Name], {type: "CHOICE"}, `grammar.rules.${Name}`);
	Grammar.rules[Name].members.push({type: "SYMBOL", name: "empty_statement"});
}

// 条件の関数名は識別子に限り，特性名とコロンを値のトークンへ吸収しない
Grammar.rules._range_call = structuredClone(Grammar.rules.call_expression);
Grammar.rules._range_call.members[0].content = {type: "SYMBOL", name: "identifier"};

// 条件の関数 `selector` の名前は，密着する括弧の中身がセレクターである事を外部スキャナーが確かめた時だけ返し，他の位置の同じ綴りは，予約せずに名前の儘に保つ
AssertGrammarShape(
	Grammar.rules.selector_query,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "selector"},
			{type: "STRING", value: "("},
			{type: "SYMBOL", name: "_selector"},
			{type: "STRING", value: ")"}
		]
	},
	"grammar.rules.selector_query"
);

Grammar.rules.selector_query.members = [
	{type: "ALIAS", content: {type: "SYMBOL", name: "_selector_function_name"}, named: true, value: "function_name"},
	{type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "("}},
	...Grammar.rules.selectors.members,
	SelectorEnd
];

// `supports` 関数の中では，論理演算と括弧の内側も条件として読む
const SupportsCondition = {type: "SYMBOL", name: "_supports_condition"};

Grammar.rules._supports_condition = {
	type: "CHOICE",
	members: [
		{type: "PREC", value: 1, content: {type: "SYMBOL", name: "map"}},
		{type: "SYMBOL", name: "parenthesized_value"},
		{type: "SYMBOL", name: "selector_query"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_range_call"}, named: true, value: "call_expression"}
	]
};

// 論理演算の優先順位を問合せと共有し，実引数の中の演算と括弧は値のノードで表す
for(
	const [Name, Kind, Positions] of [
		["binary_query", "binary_expression", [0, 2]],
		["parenthesized_query", "parenthesized_value", [1]],
		["unary_query", "unary_expression", [1]]
	]
) {
	const Rule = "_supports_" + Name;
	Grammar.rules[Rule] = structuredClone(Grammar.rules[Name]);
	const Body = Grammar.rules[Rule].content ?? Grammar.rules[Rule];
	for(const Idx of Positions) Body.members[Idx] = SupportsCondition;
	Grammar.rules._supports_condition.members.push(
		{type: "ALIAS", content: {type: "SYMBOL", name: Rule}, named: true, value: Kind}
	);
}

Grammar.rules._supports_arguments = {
	type: "SEQ",
	members: [{type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "("}}, SupportsCondition, {type: "STRING", value: ")"}]
};

// 開括弧の前で条件と通常の値の読みを分け，宣言を取る形も保つ
Grammar.rules._supports_name = {type: "PREC_DYNAMIC", value: 1, content: {type: "SYMBOL", name: "_supports_function_name"}};
Grammar.rules.call_expression.members[0].content.members.push({type: "SYMBOL", name: "_supports_function_name"});
Grammar.conflicts.push(["call_expression", "_supports_name"]);

for(const [Name, Args] of [["_supports_call", "_supports_arguments"], ["_supports_property_call", "_property_arguments"]]) {
	Grammar.rules[Name] = {
		type: "SEQ",
		members: [
			{type: "ALIAS", content: {type: "SYMBOL", name: "_supports_name"}, named: true, value: "function_name"},
			{type: "ALIAS", content: {type: "SYMBOL", name: Args}, named: true, value: "arguments"}
		]
	};
	Grammar.rules._query.members.push(
		{
			type: "PREC",
			value: -1,
			content: {type: "ALIAS", content: {type: "SYMBOL", name: Name}, named: true, value: "call_expression"}
		}
	);
}

// 条件の範囲比較は，語を左辺に置く形と数値を左辺に置く形を同じ構造へ読む
// 等号へ密着する先頭の名前は，外部スキャナーが等号の前迄を返し，汎用の値のトークンへ吸収しない
Grammar.rules._range_operand = {
	type: "CHOICE",
	members: [
		{type: "ALIAS", content: {type: "SYMBOL", name: "_range_call"}, named: true, value: "call_expression"},
		...["float_value", "identifier", "integer_value", "variable"].map(Name => ({type: "SYMBOL", name: Name}))
	]
};

Grammar.rules._range_query = {
	type: "SEQ",
	members: [
		{type: "STRING", value: "("},
		{
			type: "CHOICE",
			members: [
				{type: "SYMBOL", name: "_range_operand"},
				{type: "ALIAS", content: {type: "SYMBOL", name: "_range_name"}, named: true, value: "identifier"}
			]
		},
		{
			type: "REPEAT1",
			content: {
				type: "SEQ",
				members: [
					{type: "CHOICE", members: ["<", "<=", "=", ">", ">="].map(Value => ({type: "STRING", value: Value}))},
					{type: "SYMBOL", name: "_range_operand"}
				]
			}
		},
		{type: "STRING", value: ")"}
	]
};

Grammar.rules._range_query = {type: "PREC_DYNAMIC", value: -1, content: Grammar.rules._range_query};

// 範囲の比較は特性の条件へ渡し，値の囲みと二項式の評価の木とは区別する
Grammar.rules._query.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_range_query"}, named: true, value: "feature_query"}
);

// 条件の関数の形の囲み（`not -moz-pref("x")` 等）も条件として読み，特性名とコロンを関数名へ吸収しない
Grammar.rules._query.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_range_call"}, named: true, value: "call_expression"}
);

// 読込の特性の条件は，プロパティーの名前と値の並びの対応として読む
Grammar.rules._property_arguments = {
	type: "SEQ",
	members: [
		{type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "("}},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_property_argument"}, named: true, value: "argument"},
		{type: "STRING", value: ")"}
	]
};

Grammar.rules._property_argument = {
	type: "SEQ",
	members: [
		{type: "FIELD", name: "name", content: MapKeyIdentifier},
		{type: "STRING", value: ":"},
		{type: "FIELD", name: "value", content: ExpressionList}
	]
};

Grammar.rules._property_call = {
	type: "SEQ",
	members: [
		{type: "ALIAS", content: {type: "SYMBOL", name: "identifier"}, named: true, value: "function_name"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_property_arguments"}, named: true, value: "arguments"}
	]
};

// 名前との間のコメントで関数の引数に為らない，括弧で囲んだ文字列（値を広く許すと，条件の名前とコロンを１つの値と読む）
Grammar.rules._query_text =
{type: "SEQ", members: [{type: "STRING", value: "("}, {type: "SYMBOL", name: "string_value"}, {type: "STRING", value: ")"}]};

Grammar.rules._query_texts = JSON.parse(JSON.stringify(Grammar.rules._query_text));

Grammar.rules._query_texts.members.splice(
	2,
	0,
	{type: "REPEAT1", content: {type: "SEQ", members: [{type: "STRING", value: ","}, {type: "SYMBOL", name: "string_value"}]}}
);

ImportQueries[0].content = {
	type: "CHOICE",
	members: [
		ImportQueries[0].content,
		{type: "ALIAS", content: {type: "SYMBOL", name: "_query_text"}, named: true, value: "parenthesized_value"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_query_texts"}, named: true, value: "list_value"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_property_call"}, named: true, value: "call_expression"}
	]
};

Grammar.conflicts.push(["_range_operand", "_value"]);
Grammar.conflicts.push(["_range_call", "call_expression"]);

// 属性値の後の比較フラグは，属性値や属性名の一部に含めない
Grammar.rules.attribute_selector.members[3].members[0].members.push(
	{type: "CHOICE", members: [{type: "PATTERN", value: "[iIsS]"}, {type: "BLANK"}]}
);

// 数字で始まる名前の断片のトークン
const NameDigits = {type: "IMMEDIATE_TOKEN", content: {type: "PATTERN", value: "-?[0-9][a-zA-Z0-9_-]*"}};

// 補間に続く名前の断片は，名前の先頭の制約を持たず，ハイフンと数字でも始まる
for(const Branch of Grammar.rules._concatenated_identifier.members) {
	Branch.members[1].content.members[1].members.push({type: "ALIAS", content: NameDigits, named: true, value: "identifier"});
}

// 親の参照へ密着する名前の断片は，数字と，補間が続くハイフンでも始まる
Grammar.rules._nesting_suffix = {
	type: "CHOICE",
	members: [
		NameDigits,
		{
			type: "SEQ",
			members: [
				{
					type: "ALIAS",
					content: {type: "CHOICE", members: [NameDigits, {type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "-"}}]},
					named: true,
					value: "identifier"
				},
				Grammar.rules._concatenated_identifier.members[0].members[1]
			]
		}
	]
};

const ClassMembers = Grammar.rules.class_selector.content.members;

ClassMembers.push(
	{
		type: "CHOICE",
		members: [
			{type: "SEQ", members: ClassMembers.splice(1)},
			{
				type: "SEQ",
				members: [
					{type: "SYMBOL", name: "nesting_selector"},
					{type: "ALIAS", content: {type: "SYMBOL", name: "_nesting_suffix"}, named: true, value: "class_name"}
				]
			}
		]
	}
);

// 値の中のアットキーワードも，通常の値のトークンとして扱う
Grammar.rules._value.members.push({type: "SYMBOL", name: "at_keyword"});

// 関数の値は CSS のトークンと囲みも受理し，式として正しく読める形は既存の木を優先する
// `%` は後の名前と１つのトークンへ纏めず，左に値が在れば剰余の演算，無ければ１字のテキストとして読む
// 補間の開始の `#` は含めず，後の補間を波括弧の囲みへ分解しない
const ComponentTextTail =
String.raw`(?:[^/#\s"'(){}\[\]\\,;]|/?#+[^/#\s"'(){}\[\]\\,;]|/[^*/#\s"'(){}\[\]\\,;]|[:=]//|\\[^\n\r\f])*`;

Grammar.rules._component_text = {
	type: "TOKEN",
	content: {
		type: "PATTERN",
		value:
		String.raw`(?:\.(?:[^/#0-9\s"'(){}\[\]\\,;]|/[^*/#\s"'(){}\[\]\\,;]|#+[^/#\s"'(){}\[\]\\,;])|[?~]|#[0-9a-fA-F]*[g-zG-Z_-])` +
		ComponentTextTail
	}
};

Grammar.rules._component_value = {
	type: "CHOICE",
	members: [
		{type: "ALIAS", content: {type: "SYMBOL", name: "_component_word"}, named: true, value: "plain_value"},
		{type: "SYMBOL", name: "_function_gap"},
		{type: "SYMBOL", name: "_value"},
		...[{type: "SYMBOL", name: "_component_text"}, Modulo].map(
			Content => ({type: "ALIAS", content: Content, named: true, value: "plain_value"})
		),
		...[",", ":", ";", "<", "=", ">", "|"].map(Value => ({type: "STRING", value: Value}))
	]
};

// 追加のテキストに密着する実引数の括弧は，名前と分けずに呼出として読む
Grammar.rules._component_call = {
	type: "SEQ",
	members: [
		{type: "ALIAS", content: {type: "SYMBOL", name: "_component_text"}, named: true, value: "function_name"},
		{type: "SYMBOL", name: "arguments"}
	]
};

Grammar.rules._component_value.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_component_call"}, named: true, value: "call_expression"}
);

Grammar.rules._keyword_argument = {type: "PREC", value: 1, content: Grammar.rules._keyword_argument};
Grammar.rules._component_value = {type: "PREC_LEFT", value: -10, content: Grammar.rules._component_value};
// 同じ実引数の並びで値と追加のトークンを読み，途中で通常の引数だけへ確定しない
Grammar.rules._component_value.content.members.push(KeywordArgument, SpreadArgument);

Grammar.rules.arguments = {
	type: "SEQ",
	members: [
		{type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "("}},
		// `*` だけの実引数は，全ての型を表す (`type(*)`)
		{
			type: "CHOICE",
			members: [
				{type: "REPEAT", content: {type: "SYMBOL", name: "_component_value"}},
				{type: "ALIAS", content: {type: "STRING", value: "*"}, named: true, value: "plain_value"}
			]
		},
		{type: "STRING", value: ")"}
	]
};

// 値に含む波括弧も，本体と区別した値の囲みとして読む
Grammar.rules._component_block = {
	type: "SEQ",
	members: [
		{type: "STRING", value: "{"},
		{type: "REPEAT", content: {type: "SYMBOL", name: "_component_value"}},
		{type: "STRING", value: "}"}
	]
};

Grammar.rules._component_block = {type: "PREC", value: -2, content: Grammar.rules._component_block};

Grammar.rules._component_value.content.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_component_block"}, named: true, value: "parenthesized_value"}
);

// 式として読めない丸括弧の中も，成分値の列として読む (`expression((a = b ? c : d))`)
// 開括弧の後で読みを分け，先頭を値に限って式の読みのトークンを変えず，両方で読める囲みは式の読みを優先する
Grammar.rules._component_group_open = {type: "STRING", value: "("};

Grammar.rules._component_group = {
	type: "PREC_DYNAMIC",
	value: -1,
	content: {
		type: "SEQ",
		members: [
			{type: "SYMBOL", name: "_component_group_open"},
			{type: "SYMBOL", name: "_value"},
			{type: "REPEAT1", content: {type: "SYMBOL", name: "_component_value"}},
			{type: "STRING", value: ")"}
		]
	}
};

const ComponentGroup =
{type: "ALIAS", content: {type: "SYMBOL", name: "_component_group"}, named: true, value: "parenthesized_value"};

Grammar.rules._component_value.content.members.push(ComponentGroup);

// 丸括弧の後の加算は，成分値の囲みも左辺に取り，右辺の数に密着する正号も演算子として読む
const GroupPlus = {type: "ALIAS", content: {type: "SYMBOL", name: "_group_plus"}, named: false, value: "+"};

Grammar.rules._component_sum = {
	type: "PREC_LEFT",
	value: 3,
	content: {
		type: "SEQ",
		members: [
			ComponentGroup,
			{type: "CHOICE", members: [GroupPlus, {type: "STRING", value: "+"}]},
			Grammar.rules.binary_expression.content.members[2]
		]
	}
};

Grammar.rules._component_value.content.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_component_sum"}, named: true, value: "binary_expression"}
);

// 並びの読みの優先度を開括弧の後から付け，開括弧の時点で１つの読みへ決めない
const [ListOpen, ...ListRest] = Grammar.rules.list_value.content.members;

Grammar.rules.list_value = {
	type: "SEQ",
	members: [ListOpen, {type: "PREC", value: Grammar.rules.list_value.value, content: {type: "SEQ", members: ListRest}}]
};

Grammar.conflicts.push(["parenthesized_value", "list_value", "map", "_component_group_open"]);

// 条件の独自プロパティーの値は，宣言の値と同じく波括弧の囲みも持てる (`(--a:{b:c})`)
const CondValue = Value => (
	{
		type: "CHOICE",
		members:
		[Value, {type: "ALIAS", content: {type: "SYMBOL", name: "_component_block"}, named: true, value: "parenthesized_value"}]
	}
);

Grammar.rules._property_argument.members[2].content = CondValue(ExpressionList);
Grammar.rules.feature_query.members[3] = CondValue(ExpressionList);
Grammar.rules.pair.members[2].content = CondValue(SpacedValues);

// カスタムプロパティーの値は任意のトークンの列である為，式として読めない値は，空白とカンマで区切る字の儘の語と囲みの列として読む (`style(--a:.b)`)
// 値を省けるのもカスタムプロパティーだけで，空の列として読む (`style(--a:)`)
// 対・特性の条件・字の儘の列の３つの読み方は，同じ名前の還元で分け，複数の読み方で読める値は此の順に選ぶ（字の儘の列は，特性の条件より対を選べる様に２つ低くする）
const CustomNames = ["_custom_key_name", "_custom_feature_name", "_custom_text_name"];

[0, -1, -3].forEach(
	(Prec, Index) => {
		Grammar.rules[CustomNames[Index]] =
		{type: "PREC_DYNAMIC", value: Prec, content: {type: "SYMBOL", name: "_custom_property_name"}};
	}
);

Grammar.conflicts.push(
	CustomNames,
	[CustomNames[0], CustomNames[2]],
	[CustomNames[1], CustomNames[2]],
	["feature_query", "pair"]
);

Grammar.rules._custom_texts = {
	type: "PREC_LEFT",
	value: 0,
	content: {
		type: "REPEAT1",
		content: {
			type: "CHOICE",
			members: [
				{type: "ALIAS", content: {type: "SYMBOL", name: "_custom_text"}, named: true, value: "plain_value"},
				{type: "ALIAS", content: {type: "SYMBOL", name: "_custom_call"}, named: true, value: "call_expression"},
				{type: "ALIAS", content: {type: "SYMBOL", name: "_custom_group"}, named: true, value: "parenthesized_value"},
				{type: "SYMBOL", name: "interpolation"}
			]
		}
	}
};

const CustomTexts = {type: "SYMBOL", name: "_custom_texts"};
const CustomValue = {type: "REPEAT", content: {type: "CHOICE", members: [CustomTexts, {type: "STRING", value: ","}]}};

// 囲みの中のセミコロンは，値を終えない区切である
const GroupValue =
{type: "REPEAT", content: {type: "CHOICE", members: [...CustomValue.content.members, {type: "STRING", value: ";"}]}};

// 語へ密着する丸括弧の，空白・カンマ・コメントを含む中身は，呼出の実引数として読む (`style(--a:.b(c, d))`)
Grammar.rules._custom_call = {
	type: "SEQ",
	members: [
		{type: "ALIAS", content: {type: "SYMBOL", name: "_custom_text"}, named: true, value: "function_name"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_custom_arguments"}, named: true, value: "arguments"}
	]
};

Grammar.rules._custom_arguments = {
	type: "SEQ",
	members: [{type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "("}}, GroupValue, {type: "STRING", value: ")"}]
};

Grammar.rules._custom_group = {
	type: "CHOICE",
	members: ["()", "[]", "{}"].map(
		([Open, Close]) => ({type: "SEQ", members: [{type: "STRING", value: Open}, GroupValue, {type: "STRING", value: Close}]})
	)
};

// 式として読む名前と，字の儘の語の列を持つ対
const CustomName = (Name, Value) => ({type: "ALIAS", content: {type: "SYMBOL", name: Name}, named: true, value: Value});

const TextPair = (Field, Value) => (
	{
		type: "SEQ",
		members: [
			{type: "FIELD", name: Field, content: CustomName("_custom_text_name", "plain_value")},
			{type: "STRING", value: ":"},
			{type: "FIELD", name: "value", content: Value}
		]
	}
);

// 式の読み方の名前も，同じ還元から読む
for(const Pair of [Grammar.rules._property_argument, Grammar.rules.pair]) {
	const Key = Pair.members[0];
	Key.content = {type: "CHOICE", members: [Key.content, CustomName("_custom_key_name", "plain_value")]};
}

Grammar.rules.feature_query.members[1].members.push(CustomName("_custom_feature_name", "feature_name"));
Grammar.rules._property_argument = {type: "CHOICE", members: [Grammar.rules._property_argument, TextPair("name", CustomValue)]};

Grammar.rules.feature_query = {
	type: "CHOICE",
	members: [
		Grammar.rules.feature_query,
		{
			type: "SEQ",
			members: [
				{type: "STRING", value: "("},
				CustomName("_custom_text_name", "feature_name"),
				{type: "STRING", value: ":"},
				CustomValue,
				{type: "STRING", value: ")"}
			]
		}
	]
};

// 値と条件の両方を読める位置の括弧は，値の在る組と同じくマップとして読む
Grammar.rules.pair = {
	type: "CHOICE",
	members: [
		Grammar.rules.pair,
		{type: "PREC_DYNAMIC", value: 1, content: TextPair("key", {type: "CHOICE", members: [CustomTexts, {type: "BLANK"}]})}
	]
};

// カスタムプロパティーの値は任意の囲みを持てる為，ネストした波括弧の囲みは本体と区別した１つのテキストとして読む
Grammar.rules._brace_text = {type: "TOKEN", content: {type: "PATTERN", value: String.raw`\{\{[^{}\n]*\}\}`}};

Grammar.rules._value.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_brace_text"}, named: true, value: "plain_value"}
);

// 数値に続く点は数値の一部へ読み替えず，同じ並びのテキストとして保つ
// 点だけを値の開始へ追加すると，欠落した値の回復先を変えて仕舞う
Grammar.rules._trailing_dot_value = {type: "TOKEN", content: {type: "PATTERN", value: "[+-]?[0-9]+\\."}};

Grammar.rules._value.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_trailing_dot_value"}, named: true, value: "plain_value"}
);

// アット規則の条件と値は同じ優先順位で候補を残し，文末で既存の構文を選ぶ
// 値の式の内部の優先順位は変えず，条件と競合する最上位の選択だけを揃える
Grammar.rules._at_value = structuredClone(Grammar.rules._value);

for(const Value of Grammar.rules._at_value.members) if(Value.type === "PREC" && Value.value === -1) Value.value = 0;

Grammar.rules.postcss_statement.content.members[1].content = {type: "SYMBOL", name: "_at_value"};
Grammar.conflicts.push(["_at_value", "_query", "_value"]);
Grammar.conflicts.push(["_at_value", "_query"]);
Grammar.conflicts.push(["_at_value", "_value"]);
Grammar.conflicts.push(["_at_query", "_at_value"]);
Grammar.conflicts.push(["_at_query", "_at_value", "_value"]);

// 未知のアット規則の前置部の空白で区切る名前は，角括弧の囲みを含む物と，感嘆符・`*:` で始まる物も１つのテキストとして読む
// ハイフンに続く丸括弧の囲み (`bg-(--a)`) と，斜線の前後の囲み (`bg-(--a)/[0.5]`, `a(b)/c`) も，同じ名前の一部とする
// 斜線に続くハッシュは，補間の開き (`a(b)/#{$c}`) でない物だけを名前の字とする
const AtNameRest = String.raw`#?[^\s\[\]{}();,"'*/#]`;
const AtNameUnit = String.raw`(?:[^\s\[\]{}();,"'!*/#$@&<>=+~|^]|/${AtNameRest})`;
// 引用符の中の空白は名前を分けない (`bg-[url('/a b.png')]`)
const AtNameQuote = String.raw`"(?:[^"\\\n]|\\[^\n])*"|'(?:[^'\\\n]|\\[^\n])*'`;
const AtNameGroup = String.raw`\[(?:[^\[\]\s;{}"']|${AtNameQuote}|\[(?:[^\[\]\s;{}"']|${AtNameQuote})*\])*\]`;
const AtNameParen = String.raw`\((?:[^()\s;{}]|\((?:[^()\s;{}]|\([^()\s;{}]*\))*\))*\)`;

// 囲みを含む名前の部分と，名前の任意の部分
const AtNameJoin =
String.raw`(?:(?:/#?)?${AtNameGroup}|[-/]${AtNameParen}|${AtNameParen}/(?:${AtNameRest}|#?${AtNameGroup}|${AtNameParen}))`;

const AtNamePart = `(?:${AtNameUnit}|${AtNameJoin})`;

Grammar.rules._at_text = {
	type: "TOKEN",
	content: {
		type: "PATTERN",
		value: `(?:!|\\*{1,2}:|${AtNamePart}+:!)${AtNamePart}+|${AtNameUnit}+${AtNameJoin}${AtNamePart}*|${AtNameGroup}${AtNamePart}+`
	}
};

// 前置部の名前は，値の式へ分けずに読む
const AtNames = ["_at_text", "_at_important_text"].map(
	Name => ({type: "ALIAS", content: {type: "SYMBOL", name: Name}, named: true, value: "plain_value"})
);

Grammar.rules.postcss_statement.content.members[1].content =
{type: "CHOICE", members: [Grammar.rules.postcss_statement.content.members[1].content, ...AtNames]};

// クラスと ID のセレクターの名前は，色の記法に当たる名前を除いて１つのテキストとして読む
Grammar.rules._at_selector_name = {
	type: "CHOICE",
	members: [
		{
			type: "TOKEN",
			content: {
				type: "PATTERN",
				value: `\\.${Grammar.rules.identifier.value}|#-*[0-9a-fA-F]*[g-zG-Z_\\x{80}-\\x{10FFFF}-][a-zA-Z0-9_\\x{80}-\\x{10FFFF}-]*`
			}
		},
		{
			type: "SEQ",
			members: [{type: "STRING", value: "#"}, {type: "IMMEDIATE_TOKEN", content: {type: "PATTERN", value: "[0-9a-fA-F]{1,2}"}}]
		}
	]
};

// 未知のアット規則の前置部は，セミコロンと本体の外で値を並べる
// 既存の条件と postcss の読取は，下の動的な優先順位で選び，既に読める入力の木を保つ
Grammar.rules._at_component = {
	type: "PREC_LEFT",
	value: 0,
	content: {
		type: "CHOICE",
		members: [
			{type: "SYMBOL", name: "_at_query"},
			{type: "SYMBOL", name: "_at_value"},
			...AtNames,
			{type: "ALIAS", content: {type: "SYMBOL", name: "_at_selector_name"}, named: true, value: "plain_value"},
			...[",", ":", "<", "=", ">", "|", "~"].map(Value => ({type: "STRING", value: Value}))
		]
	}
};

// 前置部の括弧の中のネストしたセレクター（`&` に擬似クラス・クラス等が続く物）は，値の括弧と別の開きからセレクターの並びとして読む
// 値の括弧として読める入力は外部スキャナーが此の開きを返さず，既存の木を保つ
AssertGrammarShape(Grammar.rules.selectors, {type: "SEQ"}, "grammar.rules.selectors");
Grammar.externals.push({type: "SYMBOL", name: "_at_selector_open"});

Grammar.rules._at_selector_group = {
	type: "SEQ",
	members: [
		{type: "ALIAS", content: {type: "SYMBOL", name: "_at_selector_open"}, named: false, value: "("},
		{type: "SYMBOL", name: "selectors"},
		// 関数の名前を断つ間隙の後は，括弧も独立した成分値として読む
		{
			type: "CHOICE",
			members: [
				{
					type: "SEQ",
					members: [{type: "SYMBOL", name: "_function_gap"}, CustomName("_custom_group", "parenthesized_value"), GroupValue]
				},
				{type: "BLANK"}
			]
		},
		{type: "STRING", value: ")"}
	]
};

Grammar.rules._at_component.content.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_at_selector_group"}, named: true, value: "parenthesized_value"}
);

Grammar.conflicts.push(["at_rule", "postcss_statement"]);
Grammar.conflicts.push(["_at_component", "_last_postcss_statement", "postcss_statement"]);
Grammar.conflicts.push(["_at_component", "postcss_statement"]);
Grammar.conflicts.push(["at_rule"]);

// 元の条件として読めた枝は，値の文と追加した汎用の枝より優先する
// 単独の名前は値の語としても読める為，文末か本体が続く時は元の条件へ静的に決める
Grammar.rules.at_rule = {
	type: "CHOICE",
	members: [
		{type: "PREC_DYNAMIC", value: 1, content: Grammar.rules.at_rule},
		{
			type: "PREC",
			value: 1,
			content: {
				type: "SEQ",
				members: [
					{type: "SYMBOL", name: "at_keyword"},
					{type: "ALIAS", content: {type: "SYMBOL", name: "identifier"}, named: true, value: "keyword_query"},
					{type: "CHOICE", members: [{type: "STRING", value: ";"}, {type: "SYMBOL", name: "block"}]}
				]
			}
		},
		{
			type: "PREC_DYNAMIC",
			value: -1,
			content: {
				type: "SEQ",
				members: [
					{type: "SYMBOL", name: "at_keyword"},
					{type: "REPEAT", content: {type: "SYMBOL", name: "_at_component"}},
					{type: "CHOICE", members: [{type: "STRING", value: ";"}, {type: "SYMBOL", name: "block"}]}
				]
			}
		}
	]
};

// アットキーワードの名前にも，識別子と同じエスケープと後続の数字を認める
Grammar.rules.at_keyword.value = "@" + Grammar.rules.identifier.value;

// 引用符・ネストした関数を含まない `url` の中身は，波括弧・セミコロンを含め，補間で区切る値のトークンとして読む
// 外部スキャナーが閉括弧迄の中身を確かめた時だけ名前を返し，其れ以外の `url` は元の関数の呼出として読む
Grammar.externals.push(
	{type: "SYMBOL", name: "_url_function_name"},
	{type: "SYMBOL", name: "_url_content"},
	{type: "SYMBOL", name: "_map_key_identifier"},
	{type: "SYMBOL", name: "_interpolation_join"},
	{type: "SYMBOL", name: "_empty_value"},
	{type: "SYMBOL", name: "_value_gap"},
	{type: "SYMBOL", name: "_range_name"},
	{type: "SYMBOL", name: "_single_quoted_text"},
	{type: "SYMBOL", name: "_double_quoted_text"},
	{type: "SYMBOL", name: "_selector_argument_end"},
	{type: "SYMBOL", name: "_statement_end"},
	{type: "SYMBOL", name: "_operand_unit"},
	{type: "SYMBOL", name: "_attached_plus"},
	{type: "SYMBOL", name: "_attached_minus"},
	{type: "SYMBOL", name: "_anb_unit"},
	{type: "SYMBOL", name: "_unread_part"},
	{type: "SYMBOL", name: "_interpolated_text"},
	{type: "SYMBOL", name: "_hash_text"},
	{type: "SYMBOL", name: "_modulo_operand"},
	{type: "SYMBOL", name: "_at_important_text"},
	{type: "SYMBOL", name: "_call_divider"},
	{type: "SYMBOL", name: "_custom_property_name"},
	{type: "SYMBOL", name: "_custom_text"},
	{type: "SYMBOL", name: "_custom_raw_name"},
	{type: "SYMBOL", name: "_custom_raw_value"},
	{type: "SYMBOL", name: "_front_matter_start"},
	{type: "SYMBOL", name: "_front_matter_gap"},
	{type: "SYMBOL", name: "_front_matter_end"},
	{type: "STRING", value: "<!--"},
	{type: "STRING", value: "-->"},
	{type: "SYMBOL", name: "_selector_function_name"},
	{type: "SYMBOL", name: "_leading_from"},
	{type: "SYMBOL", name: "_leading_to"},
	{type: "SYMBOL", name: "_after_operand"},
	{type: "SYMBOL", name: "_component_word"},
	{type: "SYMBOL", name: "_supports_function_name"},
	{type: "SYMBOL", name: "_function_gap"},
	{type: "SYMBOL", name: "_lookahead_change"},
	{type: "SYMBOL", name: "_nth_name"},
	{type: "SYMBOL", name: "_group_plus"},
	{type: "SYMBOL", name: "variable"},
	{type: "SYMBOL", name: "_range_gap"}
);

Grammar.extras.push({type: "SYMBOL", name: "_lookahead_change"});

// 名前の前の斜線も，他の二項演算子と同じ左結合で読む
Grammar.rules.binary_expression.content.members[1].members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_call_divider"}, named: false, value: "/"}
);

// 前置部の呼出の条件 (`style(color: red)`) は，読込条件の `supports()` と同じく特性の対として読む
Grammar.rules._query.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_property_call"}, named: true, value: "call_expression"}
);

// `@import` の条件の呼出は，対象の続きと前置部の条件の何れにも読める
Grammar.conflicts.push(["import_statement", "_query", "_last_import_statement"], ["import_statement", "_query"]);

// プレースホルダーの記号と名前の間には空白を認めない
AssertGrammarShape(
	Grammar.rules.placeholder.members[1].members[0],
	{type: "SYMBOL", name: "identifier"},
	"grammar.rules.placeholder.name"
);

Grammar.rules.placeholder.members[1].members[0] = {
	type: "ALIAS",
	content: {type: "IMMEDIATE_TOKEN", content: {type: "PATTERN", value: Grammar.rules.identifier.value}},
	named: true,
	value: "identifier"
};

// `@elseif` は，Sass が受理する `@else if` の別の綴りである
AssertGrammarShape(
	Grammar.rules.else_if_clause,
	{type: "SEQ", members: [{type: "STRING", value: "@else"}, {type: "STRING", value: "if"}, {}, {}]},
	"grammar.rules.else_if_clause"
);

Grammar.rules.else_if_clause.members.splice(
	0,
	2,
	{
		type: "CHOICE",
		members: [{type: "SEQ", members: Grammar.rules.else_if_clause.members.slice(0, 2)}, {type: "STRING", value: "@elseif"}]
	}
);

// `@content` の実引数は，呼出として読む (`@content($a)`)
Grammar.rules._content_call = {
	type: "SEQ",
	members: [
		{type: "ALIAS", content: {type: "STRING", value: "@content"}, named: true, value: "function_name"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_include_arguments"}, named: true, value: "arguments"}
	]
};

Grammar.rules._last_content_statement = {
	type: "CHOICE",
	members: [
		{type: "ALIAS", content: {type: "STRING", value: "@content"}, named: true, value: "at_keyword"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_content_call"}, named: true, value: "call_expression"}
	]
};

Grammar.rules._content_statement =
{type: "SEQ", members: [{type: "SYMBOL", name: "_last_content_statement"}, {type: "STRING", value: ";"}]};

Grammar.rules._block_item.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_content_statement"}, named: true, value: "postcss_statement"}
);

// クラスの名前に括弧が続く Less の呼出の文 (`.a(1);`) は，欠落を１つ持つ文として回復し，後の宣言を失わない
Grammar.rules._stray_call_name = {
	type: "SEQ",
	members: [
		{type: "STRING", value: "."},
		{type: "SYMBOL", name: "identifier"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_unread_part"}, named: false, value: ":"}
	]
};

Grammar.rules._last_stray_call = {
	type: "SEQ",
	members: [
		{type: "ALIAS", content: {type: "SYMBOL", name: "_stray_call_name"}, named: true, value: "function_name"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_include_arguments"}, named: true, value: "arguments"}
	]
};

Grammar.rules._stray_call = {type: "SEQ", members: [{type: "SYMBOL", name: "_last_stray_call"}, {type: "STRING", value: ";"}]};

Grammar.rules._block_item.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_stray_call"}, named: true, value: "postcss_statement"}
);

// 小数部を補間で組み立てる数値 (`.#{$a}`) の小数点と，ハッシュで始まる語 (`#a-#{$b}`) は，補間が密着する時だけ１つの値の先頭のテキストとして読む
// 色の綴りと一致する語も，補間が続けば色でない
Grammar.rules._value.members.push(
	{
		type: "SEQ",
		members: [
			{type: "ALIAS", content: {type: "SYMBOL", name: "_interpolated_text"}, named: true, value: "plain_value"},
			{type: "SYMBOL", name: "_concatenated_identifier"}
		]
	},
	// 色の綴りでないハッシュの語は，負号の前で色と演算へ分けない
	{type: "ALIAS", content: {type: "SYMBOL", name: "_hash_text"}, named: true, value: "plain_value"}
);

// 前置部の値も，同じハッシュの語を持つ
Grammar.rules._at_value.members.push(Grammar.rules._value.members.at(-1));

// キーだけで途切れたマップの宣言と，最上位に在るキーフレームの並びは，欠落を１つ持つ構文として回復し，後の規則を失わない
// 欠落の位置のトークンは外部スキャナーが返さず，エラーの回復だけが補う為，受理する入力は変わらない
Grammar.rules._unclosed_map = {
	type: "SEQ",
	members: [
		{type: "SYMBOL", name: "_map_pairs"},
		{type: "STRING", value: ","},
		SpacedValues,
		{type: "ALIAS", content: {type: "SYMBOL", name: "_unread_part"}, named: false, value: ")"}
	]
};

Grammar.rules._unclosed_declaration = {
	type: "PREC_RIGHT",
	value: 0,
	content: {
		type: "SEQ",
		members: [
			{type: "ALIAS", content: {type: "SYMBOL", name: "variable"}, named: true, value: "property_name"},
			{type: "STRING", value: ":"},
			{type: "ALIAS", content: {type: "SYMBOL", name: "_unclosed_map"}, named: true, value: "map"},
			{type: "CHOICE", members: [{type: "STRING", value: ";"}, {type: "BLANK"}]}
		]
	}
};

// 欠落を補えるのは，補った後に還元が起きる位置だけの為，見出の終わりに置く
Grammar.rules._stray_keyframe_selector = {
	type: "SEQ",
	members: [
		Grammar.rules.keyframe_block.members[0],
		{type: "ALIAS", content: {type: "SYMBOL", name: "_unread_part"}, named: false, value: "@keyframes"}
	]
};

// 見出をセレクターのノードに分け，欠落を持たない本体を整形の対象に残す
Grammar.rules._stray_keyframe_block = {
	type: "SEQ",
	members: [
		{type: "ALIAS", content: {type: "SYMBOL", name: "_stray_keyframe_selector"}, named: true, value: "selectors"},
		Grammar.rules.keyframe_block.members[1]
	]
};

for(const Name of ["_block_item", "_top_level_item"]) {
	Grammar.rules[Name].members.push(
		{type: "ALIAS", content: {type: "SYMBOL", name: "_unclosed_declaration"}, named: true, value: "declaration"}
	);
}

Grammar.rules._top_level_item.members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_stray_keyframe_block"}, named: true, value: "rule_set"}
);

// 百分率の記号は単独で単位を成し，後の値の名前を含まない（トークン間空白仕様 3.3）
AssertGrammarShape(
	Grammar.rules.unit,
	{type: "IMMEDIATE_TOKEN", content: {type: "PATTERN", value: "[a-zA-Z%]+"}},
	"grammar.rules.unit"
);

Grammar.rules.unit.content.value = "[a-zA-Z]+|%";

// 演算子が密着する単位は，語の値のトークンへ演算子と右の被演算子を吸収しない様に，外部スキャナーが単位の終わりを決める
for(const Name of ["integer_value", "float_value"]) {
	const Unit = Grammar.rules[Name].members[1];
	AssertGrammarShape(
		Unit,
		{type: "CHOICE", members: [{type: "SYMBOL", name: "unit"}, {type: "BLANK"}]},
		`grammar.rules.${Name}.unit`
	);
	Unit.members.splice(1, 0, {type: "ALIAS", content: {type: "SYMBOL", name: "_operand_unit"}, named: true, value: "unit"});
}

// 値へ空白を挟まずに続く数の前の符号は，次の値の符号でなく加減算の演算子として読む（剰余の記号の後では，右の被演算子の符号である）
for(const [Name, Sign] of [["_attached_plus", "+"], ["_attached_minus", "-"]]) {
	Grammar.rules.binary_expression.content.members[1].members.push(
		{type: "ALIAS", content: {type: "SYMBOL", name: Name}, named: false, value: Sign}
	);
}

// 値を持たない宣言は，コロンと宣言の終端の間が空白とコメントだけの時に，外部スキャナーが終端の前で返す幅０のトークンを値の位置に持つ
for(const Name of ["declaration", "last_declaration"]) {
	const Declaration = Grammar.rules[Name];
	const Members = Name === "declaration" ? Declaration.members : Declaration.content.members;
	const [Property, Hacked] = Members[0].content.members;
	Property.members.push({type: "SYMBOL", name: "_custom_key_name"});
	// 変数の宣言は，終端が在る時だけ値を省ける
	const Names = Property.members.filter(Member => Name === "declaration" || Member.name !== "variable");
	if(!Property.members.some(Member => Member.name === "variable")) {
		throw new Error(`SCSS grammar shape mismatch at ${Name} names`);
	}
	// カンマで始まる値の先頭の空の要素も，同じ幅０のトークンで読み，幅０の数値を補う回復へ委ねない
	Members.splice(
		2,
		2,
		{
			type: "CHOICE",
			members: [
				{type: "SEQ", members: Members.slice(2, 4)},
				{
					type: "SEQ",
					members: [
						{type: "SYMBOL", name: "_empty_value"},
						{type: "STRING", value: ","},
						{type: "CHOICE", members: [{type: "SEQ", members: Members.slice(2, 4)}, {type: "BLANK"}]}
					]
				}
			]
		}
	);
	Grammar.rules[Name] = {
		type: "CHOICE",
		members: [
			Declaration,
			{
				type: "SEQ",
				members: [
					{type: "ALIAS", content: {type: "CHOICE", members: [...Names, Hacked]}, named: true, value: "property_name"},
					{type: "STRING", value: ":"},
					{type: "SYMBOL", name: "_empty_value"},
					...Name === "declaration" ? [{type: "STRING", value: ";"}] : []
				]
			}
		]
	};
}

Grammar.rules._url_arguments = {
	type: "SEQ",
	members: [
		{type: "IMMEDIATE_TOKEN", content: {type: "STRING", value: "("}},
		{
			type: "REPEAT1",
			content: {
				type: "CHOICE",
				members: [
					{type: "ALIAS", content: {type: "SYMBOL", name: "_url_content"}, named: true, value: "plain_value"},
					{type: "SYMBOL", name: "interpolation"}
				]
			}
		},
		{type: "STRING", value: ")"}
	]
};

Grammar.rules.call_expression = {
	type: "CHOICE",
	members: [
		Grammar.rules.call_expression,
		{type: "SYMBOL", name: "_supports_call"},
		{
			type: "SEQ",
			members: [
				{type: "ALIAS", content: {type: "SYMBOL", name: "_url_function_name"}, named: true, value: "function_name"},
				{type: "ALIAS", content: {type: "SYMBOL", name: "_url_arguments"}, named: true, value: "arguments"}
			]
		}
	]
};

// 呼出・括弧・色・変数の直後は，斜線に続く語だけでも除算を始めれる
const EndOperand = Operand =>
({type: "SEQ", members: [Operand, {type: "CHOICE", members: [{type: "SYMBOL", name: "_after_operand"}, {type: "BLANK"}]}]});

for(const Name of ["call_expression", "color_value", "parenthesized_value"]) {
	Grammar.rules[Name] = EndOperand(Grammar.rules[Name]);
}

const Values = Grammar.rules._value.members;
const VariableIdx = Values.findIndex(Value => Value.name === "variable");

AssertGrammarShape(Values[VariableIdx], {type: "SYMBOL", name: "variable"}, "_value.variable");
Values[VariableIdx] = EndOperand(Values[VariableIdx]);

// 同じ入口で外部スキャナーの先読みも拡張する
const ScannerSrc = Path.join(Path.dirname(Src), "scanner.c");
let Scanner;

if(FileSystem.existsSync(ScannerSrc)) {
	Scanner = FileSystem.readFileSync(ScannerSrc, "UTF-8");
	const Concat = /\bCONCAT\s*,/g;
	if([...Scanner.matchAll(Concat)].length != 1) throw new Error("SCSS scanner shape mismatch at concatenation token");
	Scanner = Scanner.replace(
		Concat,
		"CONCAT,\n    INTERPOLATED_NAME_PREFIX, // 補間に密着する識別子の接頭部\n    AT_SELECTOR_OPEN, // アット規則の前置部のネストしたセレクターの開き\n" +
		"    URL_FUNCTION_NAME, // 引用符の無い中身が続く `url` 関数の名前\n    URL_CONTENT, // `url` 関数の引用符の無い中身\n    MAP_KEY_IDENTIFIER, // コロンへ密着するマップのキーの識別子\n" +
		"    INTERPOLATION_JOIN, // 名前を持たないセレクターへ密着する補間の前\n    EMPTY_VALUE, // 値を持たない宣言の値の位置の幅０のトークン\n" +
		"    VALUE_GAP, // 並べた値の間の幅０のトークン\n    RANGE_NAME, // 等号が続く条件の先頭の名前\n" +
		"    SINGLE_QUOTED_TEXT, // 単引用符の文字列の中身\n    DOUBLE_QUOTED_TEXT, // 二重引用符の文字列の中身\n" +
		"    SELECTOR_ARGUMENT_END, // セレクターを囲む括弧の中の印（返さない）\n" +
		"    STATEMENT_END, // 区切を省いた末尾の文の終わりの幅０のトークン\n    OPERAND_UNIT, // 演算子が密着する単位\n" +
		"    ATTACHED_PLUS, // 値と数に密着する加算の演算子\n    ATTACHED_MINUS, // 値と数に密着する減算の演算子\n" +
		"    ANB_UNIT, // An+B の数字の係数を省いた n\n    UNREAD_PART, // エラーの回復だけが補う欠落の印（返さない）\n" +
		"    INTERPOLATED_TEXT, // 補間に密着する小数点と，ハッシュで始まる語\n" + "    HASH_TEXT, // 色の綴りでないハッシュの語\n" +
		"    MODULO_OPERAND, // 剰余の右辺の前の印（返さない）\n" + "    AT_IMPORTANT_TEXT, // アット規則の前置部の，重要指定の感嘆符で終わる名前\n" +
		"    CALL_DIVIDER, // 呼出・括弧・色・変数の後又は URL の前の除算の演算子\n" +
		"    CUSTOM_PROPERTY_NAME, // カスタムプロパティーの名前\n    CUSTOM_TEXT, // カスタムプロパティーの値の，字の儘の語\n" +
		"    CUSTOM_RAW_NAME, // 値に，コメントを始めない２つの斜線を持つカスタムプロパティーの名前\n" + "    CUSTOM_RAW_VALUE, // 其のカスタムプロパティーの，区切迄の字の儘の値\n" +
		"    FRONT_MATTER_START, // ファイルの先頭の front matter の，終わりの区切の前迄\n" +
		"    FRONT_MATTER_GAP, // エラーの回復だけが補う，front matter の終わりの区切の前の欠落の印（返さない）\n" + "    FRONT_MATTER_END, // front matter の終わりの区切\n" +
		"    CDO, // CSS Syntax の CDO (`<!--`)\n    CDC, // CSS Syntax の CDC (`-->`)\n" +
		"    SELECTOR_FUNCTION_NAME, // セレクターの中身が続く `selector` 関数の名前\n" +
		"    LEADING_FROM, // 百分率の前の from\n    LEADING_TO, // 百分率の前の to\n" + "    AFTER_OPERAND, // 呼出・括弧・色・変数の直後の印（返さない）\n" +
		"    COMPONENT_WORD, // 関数の成分値のハッシュの語と CSS の斜線の並び\n" + "    SUPPORTS_FUNCTION_NAME, // 条件を取る supports 関数の名前\n" +
		"    FUNCTION_GAP, // 関数の名前と開括弧の密着を断つ間隙\n" + "    LOOKAHEAD_CHANGE, // 先読の結果の保存又は解除を伝える幅０のトークン\n" +
		"    NTH_NAME, // of の前に名前と同じ綴りの An+B を取る擬似クラスの名前\n" +
		"    GROUP_PLUS, // 丸括弧に続く加算の演算子\n    OPERAND_VARIABLE, // 演算子に密着する名前空間付の変数\n" + "    RANGE_GAP, // 範囲の終端の語の前の幅０のトークン\n"
	);
	const ParserHeader = "#include \"tree_sitter/parser.h\"";
	if(Scanner.split(ParserHeader).length != 2) throw new Error("SCSS scanner shape mismatch at parser header");
	Scanner = Scanner.replace(ParserHeader, "#include \"tree_sitter/array.h\"\n" + ParserHeader + "\n\n#include <string.h>");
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
	const NameStart = "if (iswalnum(lexer->lookahead) || lexer->lookahead == '#' || lexer->lookahead == '-') {";
	const DescendantStart = "lexer->lookahead == '*' || lexer->lookahead == '&' || iswalnum(lexer->lookahead)) {";
	const DescendantOpen = "if (iswspace(lexer->lookahead) && valid_symbols[DESCENDANT_OP]) {";
	const ColonStart = "if (lexer->lookahead == ':') {\n            advance(lexer);\n            if (iswspace(lexer->lookahead)) {";
	const ConcatOpen = "return lexer->lookahead == '{';";
	const RecoveryStart = "if (valid_symbols[ERROR_RECOVERY]) {";
	const DescendantGap = `skip(lexer);
        while (iswspace(lexer->lookahead)) {
            skip(lexer);
        }
        lexer->mark_end(lexer);`;
	// トークンの綴りと順を保ち，改行とトークン間の空白だけを照合から除く
	const StateFunctions = `void *tree_sitter_scss_external_scanner_create() { return NULL; }
void tree_sitter_scss_external_scanner_destroy(void *payload) {}
void tree_sitter_scss_external_scanner_reset(void *payload) {}
unsigned tree_sitter_scss_external_scanner_serialize(void *payload, char *buffer) { return 0; }
void tree_sitter_scss_external_scanner_deserialize(void *payload, const char *buffer, unsigned length) {}
bool tree_sitter_scss_external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols)`;
	const Patterns = [
		Anchor,
		Descendant,
		Pseudo,
		NameStart,
		DescendantStart,
		DescendantOpen,
		DescendantGap,
		ColonStart,
		ConcatOpen,
		RecoveryStart,
		StateFunctions
	].map(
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
	Scanner = Scanner.replace(Patterns[10], `/**
 * 構文の候補が読める外部トークンの判定
 * 先読のバイト数 L に対して O(L)
 * @param state 言語と先読の状態
 * @param lexer トークンの先頭を指すスキャナー
 * @param valid_symbols 読める外部トークンの集合
 * @return トークンを確定した時に true
 */
static bool Scan(ScannerState *state, TSLexer *lexer, const bool *valid_symbols)`);
	const Helper = String.raw`
enum Lookahead {
	Unchecked, // 未判定
	Argument, // 名前と同じ綴りの An+B
	Gap, // 文末・値の区切でない間隙
	Operand, // 演算子の右辺の名前空間付の変数
	Selector, // 同じ本体へ続くセレクター
	Sum, // 丸括弧に続く加算
	ValueBoundary // 単位の直後に確定した値の境界
}; // 先読で確定した構文

// 言語は入口で固定し，先読の結果だけを構文の候補毎に保存する状態
typedef struct {
	uint32_t Dividers; // 語の先頭に為らないと確定した後続の除算記号の数
	enum Lookahead Reading; // 先読の結果
	bool IsCss; // CSS の入口か
} ScannerState;

/**
 * SCSS のスキャナーの初期化
 * @return 未判定の状態
 */
void *tree_sitter_scss_external_scanner_create(void) {
	return ts_calloc(1, sizeof(ScannerState));
}

/**
 * スキャナーの状態の解放
 * @param Payload 入口で確保した状態
 */
void tree_sitter_scss_external_scanner_destroy(void *Payload) {
	ts_free(Payload);
}

/**
 * 構文の候補に先読の結果を保存する
 * @param Payload 現在の状態
 * @param Buffer 保存先
 * @return 保存したバイト数（未判定は初期状態と同じ０）
 */
unsigned tree_sitter_scss_external_scanner_serialize(void *Payload, char *Buffer) {
	const ScannerState *const State = Payload;
	// 初期状態の返戻
	if(State->Reading == Unchecked && !State->Dividers) return 0;
	Buffer[0] = (char)State->Reading;
	if(State->Dividers) {
		memcpy(Buffer + 1, &State->Dividers, sizeof(State->Dividers));
		// 先読の結果と残数の長さの返戻
		return 1 + sizeof(State->Dividers);
	}
	// 判定済の状態の長さの返戻
	return 1;
}

/**
 * 構文の候補の先読の結果を復元する
 * @param Payload 復元先の状態
 * @param Buffer 保存した先読の結果
 * @param Length 保存したバイト数
 */
void tree_sitter_scss_external_scanner_deserialize(void *Payload, const char *Buffer, unsigned Length) {
	ScannerState *const State = Payload;
	State->Reading = Length ? (enum Lookahead)Buffer[0] : Unchecked;
	if(Length > 1) memcpy(&State->Dividers, Buffer + 1, sizeof(State->Dividers));
	else State->Dividers = 0;
}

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
	// エスケープする字の無い事の返戻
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
 * コメントの閉じか終わり迄を読み進める
 * 中身のバイト数 L に対して O(L)
 * @param Lexer 斜線の直後を指すスキャナー
 * @return コメントを始める斜線なら true
 */
static bool IsCommentReadSuccessful(TSLexer *const Lexer) {
	if(Lexer->lookahead == '/') {
		while(!Lexer->eof(Lexer) && Lexer->lookahead != '\n' && Lexer->lookahead != '\r') advance(Lexer);
		// 行コメントの返戻
		return true;
	}
	if(Lexer->lookahead != '*') return false;
	advance(Lexer);
	while(!Lexer->eof(Lexer)) {
		const bool IsStar = Lexer->lookahead == '*';
		advance(Lexer);
		if(IsStar && Lexer->lookahead == '/') {
			advance(Lexer);
			break;
		}
	}
	// ブロックコメントの返戻
	return true;
}

/**
 * 名前が url に先頭から一致した文字数の更新
 * O(1)
 * @param Length 前の字迄の文字数（一致しない名前は 4）
 * @param Char 読んだ字
 * @return 読んだ字を含めた文字数（名前の字でなければ 0）
 */
static unsigned UpdateUrlLength(const unsigned Length, const int32_t Char) {
	if(
		!(Char >= 'a' && Char <= 'z' || Char >= 'A' && Char <= 'Z' || Char >= '0' && Char <= '9') && Char != '-' && Char != '_' &&
		Char != '\\' && Char < 0X80
	) return 0;
	// ASCII の大文字を小文字へ対応付けた字の一致の返戻
	return Length < 3 && (Char | 0X20) == "url"[Length] ? Length + 1 : 4;
}

// 補間を囲む文字列と，其の文字列を囲む補間の読取の途中
typedef struct {
	int32_t Quote; // 文字列の引用符
	unsigned Depth; // 文字列を囲む補間の，閉じて居ない波括弧の数（最も外側の文字列は０）
	bool IsUrl; // 文字列を囲む補間の url 関数の中身か
} StringEnclosure;

/**
 * 文字列の中身か補間を読み進める
 * SCSS の補間の中の引用符は，外側の文字列を閉じない（CSS の文字列は補間を持たず，波括弧も普通の字である）
 * 補間の中では，コメントの中の引用符と波括弧は読み飛ばし，url 関数の引用符の無い中身の // はコメントと読まない
 * 読む範囲のバイト数 L に対して O(L)
 * @param Lexer 文字列の開きの引用符の直後か，補間の波括弧の開きを指すスキャナー
 * @param Quote 文字列の引用符（補間から読めば０）
 * @param IsScss SCSS の補間を読むか
 * @param IsSingleLine 最も外側の文字列の中身を，エスケープと補間の外の改行で終えるか
 * @return 補間の閉じが全て在れば，文字列は中身の終わり，補間は閉じの直後を指して true
 */
static bool IsStringReadSuccessful(TSLexer *const Lexer, int32_t Quote, const bool IsScss, const bool IsSingleLine) {
	Array(StringEnclosure) Outers = array_new();
	unsigned Depth = 0, UrlLength = 0;
	bool IsUrl = false, IsRead = false;
	while(true) {
		const int32_t Char = Lexer->lookahead;
		const bool IsEnd = Lexer->eof(Lexer);
		if(Quote && (IsEnd || Char == Quote || Char == '\n' && (IsSingleLine || Depth))) {
			// 最も外側の文字列は此処で終わり，補間の中の文字列は，閉じの引用符が在れば補間へ戻る
			IsRead = !Depth;
			if(IsRead || Char != Quote) break;
			Quote = 0;
			advance(Lexer);
			continue;
		}
		// 補間の閉じが無い事の終了
		if(IsEnd) break;
		advance(Lexer);
		if(Char == '\\') {
			// エスケープした字は，文字列・補間・波括弧の区切に為らず，補間の中では名前の一部である
			// １６進のエスケープは，字の並びと，其れを終える空白１つ迄を含む
			unsigned Digits = 0;
			for(; Digits < 6 && Lexer->lookahead < 0X80 && iswxdigit(Lexer->lookahead); ++Digits) advance(Lexer);
			const bool IsReturn = Lexer->lookahead == '\r';
			if(!Lexer->eof(Lexer) && (!Digits || IsCssSpace(Lexer->lookahead))) advance(Lexer);
			if(IsReturn && Lexer->lookahead == '\n') advance(Lexer);
			UrlLength = Quote ? 0 : UpdateUrlLength(UrlLength, Char);
			continue;
		}
		if(Quote) {
			if(IsScss && Char == '#' && Lexer->lookahead == '{') {
				array_push(&Outers, ((StringEnclosure){ Quote, Depth, IsUrl }));
				Quote = 0;
				Depth = 0;
				IsUrl = false;
			}
			continue;
		}
		if(Char == '(' && UrlLength == 3) IsUrl = true;
		else if(Char == ')') IsUrl = false;
		UrlLength = UpdateUrlLength(UrlLength, Char);
		if(Char == '"' || Char == '\'') Quote = Char;
		else if(Char == '/' && !IsUrl) IsCommentReadSuccessful(Lexer);
		else if(Char == '{') ++Depth;
		else if(Char == '}' && !--Depth) {
			// 最も外側の補間の閉じ
			IsRead = !Outers.size;
			if(IsRead) break;
			const StringEnclosure Outer = array_pop(&Outers);
			Quote = Outer.Quote;
			Depth = Outer.Depth;
			IsUrl = Outer.IsUrl;
		}
	}
	array_delete(&Outers);
	// 対応する閉じ迄の読取の成否の返戻
	return IsRead;
}

/**
 * 文字列の閉じの引用符迄を読み進める
 * 中身のバイト数 L に対して O(L)
 * @param Lexer 開きの引用符の直後を指すスキャナー
 * @param Quote 引用符
 * @param IsScss SCSS の補間を読むか
 * @return 中身の補間の閉じが全て在れば true
 */
static bool SkipString(TSLexer *const Lexer, const int32_t Quote, const bool IsScss) {
	// 閉じを欠く補間を持つ文字列の返戻
	if(!IsStringReadSuccessful(Lexer, Quote, IsScss, false)) return false;
	if(!Lexer->eof(Lexer)) advance(Lexer);
	// 閉じ迄を読み進めた事の返戻
	return true;
}

/**
 * 補間の閉じ迄を読み進める
 * 中身のバイト数 L に対して O(L)
 * @param Lexer 補間の波括弧の開きを指すスキャナー
 * @return 対応する閉じが在れば true
 */
static bool IsInterpolationReadSuccessful(TSLexer *const Lexer) {
	// 閉じ迄の読取の成否の返戻
	return IsStringReadSuccessful(Lexer, 0, true, true);
}

enum LineComment {
	BlockOnly, // ブロックコメントだけを読む CSS
	ToBreak, // 改行又は復帰で終わるスキャナーの先読
	ToLineFeed // 改行で終わる上流の行コメントのトークン
}; // 間隙での行コメントの読方

enum GapEnd {
	Adjacent, // 間隙無
	AfterComment, // コメントの直後
	AfterSpace, // 空白の直後
	Slash // コメントを始めない斜線
}; // トークンの間隙の終端

/**
 * トークンの間の空白とコメントを読み進める
 * 間隙のバイト数 L に対して O(L)
 * @param State 同じ間隙から再開する候補の状態（名前等の途中からの先読では NULL）
 * @param Lexer 前のトークンの直後を指すスキャナー
 * @param Lines 行コメントの読方
 * @return 間隙の終端の種類
 */
static enum GapEnd ReadGap(ScannerState *State, TSLexer *const Lexer, const enum LineComment Lines) {
	enum GapEnd End = Adjacent;
	bool HasComment = false;
	while(true) {
		for(; IsCssSpace(Lexer->lookahead); End = AfterSpace) advance(Lexer);
		// 間隙の終端の返戻
		if(Lexer->lookahead != '/') return End;
		advance(Lexer);
		const bool IsLine = Lexer->lookahead == '/';
		// コメントでない斜線の返戻
		if(IsLine && Lines == BlockOnly || !IsCommentReadSuccessful(Lexer)) return Slash;
		if(IsLine) {
			// CSS の連続する斜線は演算子や語の候補でもあり，コメントの判定を持越さない
			if(State && State->IsCss && !HasComment) State = NULL;
			// 行コメントのトークンの中の復帰の後も，次の改行迄は同じコメント
			if(Lines == ToLineFeed) while(!Lexer->eof(Lexer) && Lexer->lookahead != '\n') advance(Lexer);
		}
		// 後続のコメントから同じ間隙を読む候補の記録
		if(State && HasComment) State->Reading = Gap;
		HasComment = true;
		End = AfterComment;
	}
}

typedef Array(int32_t) Closers; // カスタムプロパティーの値で待つ閉括弧のスタック

/**
 * カスタムプロパティーの値の，空白・カンマ・セミコロン・コメントで区切る字の儘の語の判定
 * 語へ密着する囲みは語に含める（区切を持つ囲みで始まるか終わる語は，其の囲みの前迄を語とし，囲みの中を構文の規則で読む）
 * SCSS の補間は，囲みの中の区切と同じく構文の規則で読む
 * 語のバイト数 L に対して O(L)
 * @param Lexer 語の先頭を指すスキャナー
 * @param IsScss SCSS の補間と行コメントを読むか
 * @param Ends 対応する閉括弧のスタック
 * @return 空でない語の囲みと引用符が対応すれば，語の終わりを記録して true
 */
static bool IsCustomText(TSLexer *const Lexer, const bool IsScss, Closers *const Ends) {
	// 語が在るか，直前の囲みを語へ含めて居ないか，其の囲みが改行かコメントを持つか，囲みの中を構文の規則で読めるか
	bool HasText = false, IsLoose = false, HasBreak = false, IsSplit = false;
	// 現在の名前が url に先頭から一致した文字数と，url 関数の中身か（中身の斜線はコメントを始めない）
	unsigned UrlLength = 0;
	bool IsUrl = false;
	while(!Lexer->eof(Lexer)) {
		const int32_t Char = Lexer->lookahead;
		if(Char == '(' && UrlLength == 3) IsUrl = true;
		else if(Char == ')') IsUrl = false;
		UrlLength = UpdateUrlLength(UrlLength, Char);
		const bool IsInside = Ends->size, IsClose = Char == ')' || Char == ']' || Char == '}';
		// 値の区切か，外側の囲みの閉じの前で終わる語の返戻
		if(!IsInside && (IsCssSpace(Char) || Char == ',' || Char == ';' || IsClose)) return HasText;
		if(!IsInside && IsLoose) {
			// 改行かコメントを持つ囲みへ密着する続きの返戻
			if(HasBreak) return false;
			Lexer->mark_end(Lexer);
			HasText = true;
			IsLoose = false;
		}
		if(IsClose) {
			// 最後の開括弧と対応しない閉括弧の返戻
			if(array_pop(Ends) != Char) return false;
		} else if(IsCssSpace(Char) || Char == ',') {
			IsLoose = true;
			HasBreak = HasBreak || Char == '\n' || Char == '\r' || Char == '\f';
		}
		if(Char == '\\') {
			if(!IsNameEscapeReadSuccessful(Lexer)) return false;
		} else {
			advance(Lexer);
			if(Char == '/' && !IsUrl && (Lexer->lookahead == '*' || IsScss && Lexer->lookahead == '/')) {
				// コメントの前で終わる語の返戻
				if(!IsInside) return HasText;
				IsLoose = HasBreak = IsCommentReadSuccessful(Lexer);
			} else if(Char == '(' || Char == '[' || Char == '{') {
				if(!IsInside) {
					IsSplit = Char == '(' || !HasText;
					HasBreak = false;
				}
				array_push(Ends, Char == '(' ? ')' : Char == '[' ? ']' : '}');
			} else if(Char == '"' || Char == '\'') {
				// 閉じの無い文字列の返戻
				if(!IsStringReadSuccessful(Lexer, Char, IsScss, true) || Lexer->lookahead != Char) return false;
				advance(Lexer);
			} else if(IsScss && Char == '#' && Lexer->lookahead == '{') {
				// 補間か，補間を持つ囲みの前で終わる語の返戻
				return HasText && (!IsInside || IsSplit);
			}
		}
		if(Ends->size) continue;
		// 密着の儘に出来ない囲みの返戻
		if(IsLoose && !IsSplit && HasBreak) return false;
		if(IsLoose && IsSplit) continue;
		Lexer->mark_end(Lexer);
		HasText = true;
		IsLoose = false;
	}
	// 閉じの前で入力が終わる事の返戻
	return false;
}

/**
 * カスタムプロパティーの宣言の値を，区切迄字の儘に読み進める
 * CSS と Sass は，カスタムプロパティーの値の中の２つの斜線をコメントと読まず，値の一部とする
 * 値のバイト数 L に対して O(L)
 * @param Lexer 値の最初の字を指すスキャナー
 * @param IsScss SCSS の補間を読むか
 * @param IsToken 値の終わりを記録するか
 * @param HasSlashes 文字列・コメント・補間・url 関数の中身の外に，２つの斜線が在るかの格納先
 * @param Ends 対応する閉括弧のスタック
 * @return 空でない値の囲みと引用符が対応すれば true
 */
static bool IsRawValue(TSLexer *const Lexer, const bool IsScss, const bool IsToken, bool *const HasSlashes, Closers *const Ends) {
	unsigned UrlLength = 0; // 現在の名前が url に先頭から一致した文字数
	bool HasText = false, IsUrl = false;
	while(!Lexer->eof(Lexer)) {
		const int32_t Char = Lexer->lookahead;
		const bool IsClose = Char == ')' || Char == ']' || Char == '}';
		// 値の区切で終わる事の返戻
		if(!Ends->size && (Char == ';' || IsClose)) return HasText;
		if(Char == '\\') {
			if(!IsNameEscapeReadSuccessful(Lexer)) return false;
			UrlLength = 4;
		} else {
			if(Char == '(' && UrlLength == 3) IsUrl = true;
			else if(Char == ')') IsUrl = false;
			UrlLength = UpdateUrlLength(UrlLength, Char);
			advance(Lexer);
			if(Char == '(' || Char == '[' || Char == '{') array_push(Ends, Char == '(' ? ')' : Char == '[' ? ']' : '}');
			else if(IsClose) {
				if(array_pop(Ends) != Char) return false;
			}
			else if(Char == '"' || Char == '\'') {
				// 閉じの無い文字列の返戻
				if(!IsStringReadSuccessful(Lexer, Char, IsScss, true) || Lexer->lookahead != Char) return false;
				advance(Lexer);
			} else if(IsScss && Char == '#' && Lexer->lookahead == '{') {
				// 閉じの無い補間の返戻
				if(!IsStringReadSuccessful(Lexer, 0, true, true)) return false;
			} else if(Char == '/' && !IsUrl) {
				if(Lexer->lookahead == '/') *HasSlashes = true;
				else if(Lexer->lookahead == '*' && !IsCommentReadSuccessful(Lexer)) return false;
			}
		}
		if(IsCssSpace(Char)) continue;
		if(IsToken) Lexer->mark_end(Lexer);
		HasText = true;
	}
	// 入力の終わりで終わる値の返戻
	return HasText && !Ends->size;
}

/**
 * カスタムプロパティーの語又は値全体を，対応する閉括弧の順を確かめて読む
 * 値のバイト数 L に対して O(L)
 * @param Lexer 先頭を指すスキャナー
 * @param IsScss SCSS の補間を読むか
 * @param IsToken 終端を記録するか
 * @param HasSlashes ２つの斜線の有無の格納先（語だけを読む時は NULL）
 * @return 語又は値を読めれば true
 */
static bool IsCustomValue(TSLexer *const Lexer, const bool IsScss, const bool IsToken, bool *const HasSlashes) {
	Closers Ends = array_new();
	const bool IsRead = HasSlashes ? IsRawValue(Lexer, IsScss, IsToken, HasSlashes, &Ends) : IsCustomText(Lexer, IsScss, &Ends);
	array_delete(&Ends);
	// 対応を確かめた結果の返戻
	return IsRead;
}

/**
 * 区切を省いた末尾の文の終わりの判定
 * 間隙のバイト数 L に対して O(L)
 * @param State 間隙の判定を保存する状態
 * @param Lexer 文の最後のトークンの後を指すスキャナー
 * @return 空白とコメントだけを挟んで本体の閉じか入力の終わりが続けば true
 */
static bool IsStatementEnd(ScannerState *const State, TSLexer *const Lexer) {
	// 本体の閉じか入力の終わりかの返戻
	return ReadGap(State, Lexer, ToBreak) != Slash && (Lexer->lookahead == '}' || Lexer->eof(Lexer));
}

/**
 * 数の始まりの判定
 * O(1)
 * @param Lexer 符号の直後を指すスキャナー
 * @return 数字か，小数点と数字が続けば true
 */
static bool IsNumStart(TSLexer *const Lexer) {
	if(Lexer->lookahead == '.') advance(Lexer);
	// 数字が続くかの返戻
	return Lexer->lookahead >= '0' && Lexer->lookahead <= '9';
}

/**
 * An+B の数字の係数を省いた n を，前の符号と読む
 * 正号の無い n は名前とも読める為，後に符号と，数字又は補間で始まる整数が続き，其処で値が終わる時だけ係数とする
 * of の前の名前を擬似クラスの先読で確定した場合を除き，正号が無く，負号と数字迄が密着する物 (n-1) は名前とする
 * 引数のバイト数 L に対して O(L)
 * @param Lexer 符号又は n を指すスキャナー
 * @return 名前を続けない n が係数であれば true
 */
static bool IsUnitCoefficient(TSLexer *const Lexer) {
	const bool IsPositive = Lexer->lookahead == '+';
	if(IsPositive || Lexer->lookahead == '-') advance(Lexer);
	if((Lexer->lookahead | 0X20) != 'n') return false;
	advance(Lexer);
	Lexer->mark_end(Lexer);
	// 正号の後の名前の終わりの返戻
	if(IsPositive && Lexer->lookahead != '+' && Lexer->lookahead != '-') {
		return IsCssSpace(Lexer->lookahead) || Lexer->lookahead == ')' || Lexer->lookahead == '/';
	}
	const enum GapEnd Left = ReadGap(NULL, Lexer, ToBreak);
	if(Left == Slash || Lexer->lookahead != '+' && Lexer->lookahead != '-') return false;
	const bool IsOperator = Left != Adjacent || IsPositive || Lexer->lookahead == '+';
	advance(Lexer);
	const enum GapEnd Right = ReadGap(NULL, Lexer, ToBreak);
	if(Right == Slash) return false;
	if(Lexer->lookahead != '#' && (!IsOperator && Right == Adjacent || !iswdigit(Lexer->lookahead))) return false;
	while(iswdigit(Lexer->lookahead) || Lexer->lookahead == '#') {
		const bool IsInterpolation = Lexer->lookahead == '#';
		advance(Lexer);
		if(IsInterpolation && (Lexer->lookahead != '{' || !IsInterpolationReadSuccessful(Lexer))) return false;
	}
	if(ReadGap(NULL, Lexer, ToBreak) == Slash) return false;
	if((Lexer->lookahead | 0X20) != 'o') return Lexer->lookahead == ')';
	advance(Lexer);
	// 対象を絞る語 of の返戻
	return (Lexer->lookahead | 0X20) == 'f';
}

/**
 * 語の値の続きに為る，コロンでない字かの判定（コメントを始める字を除く，語の値のトークンと同じ字の範囲）
 * O(1)
 * @param Char 字
 * @return 空白・括弧・引用符・区切の何れでもなければ true
 */
static bool IsWordChar(const int32_t Char) {
	// 名前と演算子の字の返戻
	return Char >= 0X80 || iswalnum(Char) || Char == '$' || Char == '%' || Char == '&' || Char == '*' || Char == '+' || Char == '-' ||
	Char == '.' || Char == '/' || Char == '=' || Char == '?' || Char == '@' || Char == '\\' || Char == '^' || Char == '_' || Char == '|' ||
	Char == '~';
}

/**
 * CSS の成分値の中の２つの斜線から，語の末尾迄を読む
 * 語のバイト数 L に対して O(L)
 * @param Lexer ２つ目の斜線を指すスキャナー
 * @param IsWordValid 語の位置か
 * @return ２つ目の斜線がコメントを始めず，語に含まれれば true
 */
static bool IsSlashWord(TSLexer *const Lexer, const bool IsWordValid) {
	advance(Lexer);
	if(!IsWordValid || Lexer->lookahead == '*') return false;
	Lexer->mark_end(Lexer);
	while(IsWordChar(Lexer->lookahead)) {
		const bool IsSlash = Lexer->lookahead == '/';
		advance(Lexer);
		if(IsSlash && Lexer->lookahead == '*') break;
		Lexer->mark_end(Lexer);
	}
	// 語の末尾迄の読取の成功の返戻
	return true;
}

/**
 * 名前と値を区切るコロンかの判定
 * 値を始めれない字が密着するコロンは区切でなく，前後の字と１つの語を成す（a::b と a:.b 等）
 * SCSS のマップは，区切の後に行コメント・%・色でないハッシュ（#b 等）を持てる為，此れ等が密着するコロンも区切とする
 * SCSS のマップの値の欠落は，エラーとして読む為に区切とする
 * 密着するハッシュの桁数 L に対して O(L)
 * @param Lexer 名前の後を指すスキャナー
 * @param IsScss SCSS のマップを読むか
 * @return コロンの後に値を始める字か，空白かコメントが続けば true
 */
static bool IsKeyColon(TSLexer *const Lexer, const bool IsScss) {
	if(Lexer->lookahead != ':') return false;
	advance(Lexer);
	const int32_t Char = Lexer->lookahead;
	switch(Char) {
	case ':':
	case '=':
	case '?':
	case '^':
	case '\x60':
	case '|':
	case '~':
		// 値のトークンを始めない記号の返戻
		return false;
	case '.':
		advance(Lexer);
		// 小数か，補間が密着する小数点かの返戻
		return Lexer->lookahead >= '0' && Lexer->lookahead <= '9' || IsScss && Lexer->lookahead == '#';
	case '%':
	case ')':
	case ',':
	case ';':
	case ']':
	case '}':
		// マップの値を始めるか，値の欠落と読む文法かの返戻
		return IsScss;
	case '/':
		advance(Lexer);
		// 行コメントを持つ文法か，URL のスキームの後の斜線でないかの返戻
		return IsScss || Lexer->lookahead != '/';
	case '#':
		// ハッシュで始まる綴りをマップの値に持てる文法の返戻
		if(IsScss) return true;
		advance(Lexer);
		const bool HasDigitHead = Lexer->lookahead >= '0' && Lexer->lookahead <= '9';
		unsigned Digits = 0; // １６進の桁の数
		for(; Lexer->lookahead < 0X80 && iswxdigit(Lexer->lookahead); ++Digits) advance(Lexer);
		const int32_t Next = Lexer->lookahead;
		// 色か，数字以外で始まり１６進の桁だけでない語か，名前の無いハッシュかの返戻
		return Digits > 2 || !HasDigitHead && (!Digits || Next >= 0X80 || iswalnum(Next) || Next == '-' || Next == '_');
	default:
		// 値を始める字の返戻
		return true;
	}
}

/**
 * 補間の開始の判定
 * O(1)
 * @param Lexer 候補の先頭を指すスキャナー
 * @return 補間の開始の記号が在れば true
 */
static bool IsInterpolationOpen(TSLexer *const Lexer) {
	if(Lexer->lookahead != '#') return false;
	advance(Lexer);
	// 波括弧の密着の返戻
	return Lexer->lookahead == '{';
}

/**
 * 語の接頭部で斜線と対に為り，除算の右辺を単独でも始めれる字の判定
 * O(1)
 * @param Char 斜線の直後の字
 * @return 数字又は英字以外の識別子の開始なら true
 */
static bool IsOperandStart(const int32_t Char) {
	// 数値又は識別子の開始の返戻
	return Char >= '0' && Char <= '9' || Char == '_' || Char >= 0X80;
}

/**
 * 語の必須の英字の判定
 * O(1)
 * @param Char 字
 * @return ASCII の英字なら true
 */
static bool IsWordLetter(const int32_t Char) {
	// 大文字・小文字の範囲の返戻
	return Char >= 'A' && Char <= 'Z' || Char >= 'a' && Char <= 'z';
}

/**
 * 斜線で始まる語の接頭部から，必須の英字へ到達出来るかの判定（plain_value の接頭部と同じ字の範囲）
 * 接頭部の長さ L に対して O(L)
 * @param Lexer 斜線の直後を指すスキャナー
 * @return 斜線と対に為る字の列の後に英字が在れば true
 */
static bool IsWordPrefix(TSLexer *const Lexer) {
	while(true) {
		const bool HasHash = Lexer->lookahead == '#';
		if(HasHash) {
			advance(Lexer);
			// 密着する英字の返戻
			if(IsWordLetter(Lexer->lookahead)) return true;
			// ハッシュは，続く斜線とハッシュの列の後の１字迄を対とする
			while(Lexer->lookahead == '/') {
				advance(Lexer);
				if(Lexer->lookahead != '#') break;
				advance(Lexer);
			}
		}
		const int32_t Pair = Lexer->lookahead;
		// 斜線と対に為れない字の返戻
		if(Pair < 0X80 && (IsCssSpace(Pair) || strchr(HasHash ? "!(),;<>[]{}" : "!\"$'()*,/;<>[]{}", Pair))) return false;
		advance(Lexer);
		// 対の後にはハイフンと下線だけを置ける
		while(Lexer->lookahead == '-' || Lexer->lookahead == '_') advance(Lexer);
		if(Lexer->lookahead != '/') break;
		advance(Lexer);
	}
	// 必須の英字の有無の返戻
	return IsWordLetter(Lexer->lookahead);
}

/**
 * 名前から始まる語の続きに，コロン・開括弧・２つの斜線の何れかが続くかの判定
 * 語の残りのバイト数 L に対して O(L)
 * @param Lexer 除算の列の直後を指すスキャナー
 * @return キー・URL・２つの斜線を含む語の何れかに為り得れば true
 */
static bool HasWordTarget(TSLexer *const Lexer) {
	// 列の直後の斜線は，読んだ斜線に密着する
	for(bool HasSlash = true; IsWordChar(Lexer->lookahead); advance(Lexer)) {
		const bool IsSlash = Lexer->lookahead == '/';
		// ２つの斜線の返戻
		if(HasSlash && IsSlash) return true;
		HasSlash = IsSlash;
	}
	// 語の終わりの記号の返戻
	return Lexer->lookahead == ':' || Lexer->lookahead == '(';
}

/**
 * 語の必須の英字へ到達出来ない斜線の列を確定する
 * 名前の末尾からキーや URL を探す先読も同じ列を辿る為，何れの語も成立しないと確定した後続の除算の数を共有する
 * 先読の長さ L に対して O(L)，確定済の記号毎に O(1)
 * @param State 先読の状態
 * @param Lexer 除算の候補の直後を指すスキャナー
 * @return 語が成立しない時に true
 */
static bool IsDivision(ScannerState *const State, TSLexer *const Lexer) {
	if(State->Dividers) {
		--State->Dividers;
		// 確定済の除算の返戻
		return true;
	}
	// 語の接頭部を辿り，独立した右辺が連続する範囲だけを数える
	// 後に英字が続いても語が成立しない範囲と，名前を含む最初の右辺迄の範囲の数も控える
	uint32_t Count = 0, Settled = 0, Unnamed = 0;
	bool CanStartWord = true, HasLetter = false, HasName = false, IsCounted = true;
	while(true) {
		const bool HasDigit = Lexer->lookahead >= '0' && Lexer->lookahead <= '9';
		// 右辺がハイフンで終わるかと，数字だけか
		bool HasHyphen = false, IsNumber = HasDigit;
		advance(Lexer);
		// plain_value の接頭部では，斜線と対に為る１字の後にハイフンと下線だけを置ける
		while(IsOperandStart(Lexer->lookahead) || Lexer->lookahead == '-') {
			if(Lexer->lookahead != '-' && Lexer->lookahead != '_') {
				CanStartWord = false;
				Settled = Count;
			}
			HasHyphen = Lexer->lookahead == '-';
			if(Lexer->lookahead < '0' || Lexer->lookahead > '9') IsNumber = false;
			advance(Lexer);
		}
		if(!IsNumber && !HasName) {
			HasName = true;
			Unnamed = Count;
		}
		if(Lexer->lookahead != '/') {
			HasLetter = IsWordLetter(Lexer->lookahead);
			break;
		}
		advance(Lexer);
		if(!IsOperandStart(Lexer->lookahead)) {
			HasLetter = IsWordPrefix(Lexer);
			break;
		}
		// 数に密着するハイフンは減算の記号で，後の斜線は此の判定を通らない為，其処で数を止める
		if(HasDigit && HasHyphen) IsCounted = false;
		if(IsCounted) ++Count;
	}
	// 英字から始まる語の未確定の返戻
	if(CanStartWord && HasLetter) return false;
	if(HasLetter) Count = Settled;
	// キー又は URL に為り得る名前の先読は，個数で省かない
	State->Dividers = HasName && Unnamed < Count && HasWordTarget(Lexer) ? Unnamed : Count;
	// 除算の確定の返戻
	return true;
}

/**
 * 並べた値の間の判定
 * 間隙と次の語のバイト数 L に対して O(L)
 * @param State 間隙の判定を保存する状態
 * @param Lexer 前の値の直後，又は其の後のコメントの直後を指すスキャナー
 * @param HasGap 前の値と次の字の間に空白・コメントが在るか（続く空白・コメントも含める）
 * @param CanEndRange 範囲の終端の語を置けるか
 * @return 演算子でも並びの終わりでもない次の値，又は範囲の終端の語が始まれば true
 */
static bool IsValueGap(ScannerState *const State, TSLexer *const Lexer, bool HasGap, const bool CanEndRange) {
	const enum GapEnd End = ReadGap(State, Lexer, ToBreak);
	// コメントでない斜線の返戻
	if(End == Slash) return false;
	HasGap = HasGap || End != Adjacent;
	const int32_t Char = Lexer->lookahead;
	switch(Char) {
	case '"':
	case '#':
	case '$':
	case '&':
	case '\'':
	case '@':
	case '[':
		// 記号で始まる値の返戻
		return true;
	case '(':
		// 括弧の前の空白の有無の返戻（空白の無い括弧は前の語の実引数の並び）
		return HasGap;
	case '%':
	case ')':
	case '*':
	case '+':
	case ',':
	case '-':
	case ':':
	case ';':
	case '<':
	case '=':
	case '>':
	case ']':
	case '{':
	case '}':
		// 演算子か並びの終わりの返戻
		return false;
	case '!':
		advance(Lexer);
		// 不等号でない指定の返戻
		return HasGap && Lexer->lookahead != '=';
	case '.':
		advance(Lexer);
		// 展開の記号でない小数の返戻
		return Lexer->lookahead >= '0' && Lexer->lookahead <= '9' || IsInterpolationOpen(Lexer);
	default:
		// 前の数値へ含めれない数字の値の返戻
		if(Char >= '0' && Char <= '9') return true;
		// 空白の無い語（前の数値の単位）と，入力の終わりの返戻
		if(!HasGap || Lexer->eof(Lexer)) return false;
	}
	const bool IsRangeEnd = CanEndRange && towlower(Char) == 't';
	if(IsRangeEnd) advance(Lexer);
	// 大文字・小文字を区別しない範囲の終端の語，又は論理演算の語との照合
	const char *Word = IsRangeEnd ? towlower(Lexer->lookahead) == 'h' ? "hrough" : "o" : Char == 'a' ? "and" : "or";
	for(; *Word && (int32_t)(IsRangeEnd ? towlower(Lexer->lookahead) : Lexer->lookahead) == *Word; ++Word) {
		advance(Lexer);
	}
	const bool IsValue =
	*Word || iswalnum(Lexer->lookahead) || Lexer->lookahead == '-' || Lexer->lookahead == '_' || Lexer->lookahead >= 0X80;
	if(IsRangeEnd && !IsValue) Lexer->result_symbol = RANGE_GAP;
	// 語の全体が論理演算の語でない事の返戻
	return IsRangeEnd || IsValue;
}

/**
 * url 関数の引用符の無い中身に現れた引用符から，対の引用符迄を読む
 * 対の引用符が同じ行に無ければ，中身は最初の閉じで終わる（CSS では，閉じの後の引用符は，同じ宣言で別の関数の開きより前に在り，値の字に密着して直後が閉じの物だけを対に数える）
 * 読む範囲のバイト数 L に対して O(L)
 * @param Lexer 引用符を指すスキャナー
 * @param IsScss SCSS の補間を読むか
 * @param IsToken 中身の終わりを記録するか
 * @param IsEnd 対の引用符が無く，中身の終わりが決まれば true にする値
 * @return 引用符を中身の字として読めれば true
 */
static bool IsUrlQuoteReadSuccessful(TSLexer *const Lexer, const bool IsScss, const bool IsToken, bool *const IsEnd) {
	const int32_t Quote = Lexer->lookahead;
	bool HasClose = false, HasInterpolation = false, IsJoined = false;
	advance(Lexer);
	while(!Lexer->eof(Lexer) && Lexer->lookahead != '\n' && Lexer->lookahead != Quote) {
		const int32_t Char = Lexer->lookahead;
		if(!IsScss && HasClose && (Char == ';' || Char == '}' || Char == '(')) break;
		if(IsToken && !HasClose && (Char == ')' || Char == '#')) Lexer->mark_end(Lexer);
		HasClose = HasClose || Char == ')';
		// 空白・カンマ・閉じの後の引用符は，別の文字列を開く
		IsJoined = Char != ')' && Char != ',' && !IsCssSpace(Char);
		advance(Lexer);
		if(Char == '\\' && !Lexer->eof(Lexer)) advance(Lexer);
		else if(IsScss && Char == '#' && Lexer->lookahead == '{') {
			// 補間の前か，既に在った閉じの前で終わる中身の返戻
			if(IsToken) return *IsEnd = true;
			HasInterpolation = true;
		}
	}
	// 補間を持つ文字列は関数の実引数として読む事の返戻
	if(Lexer->lookahead == Quote) {
		advance(Lexer);
		if(IsScss || !HasClose || IsJoined && Lexer->lookahead == ')') return !HasInterpolation;
	}
	*IsEnd = true;
	// 対の無い引用符の後に閉じが在るかの返戻
	return HasClose;
}

/**
 * url 関数の引用符の無い中身（CSS Syntax の url トークンの中身の内，Sass も url として読む字と補間，及び先頭でない引用符から成る物）を読む
 * 中身のバイト数 L に対して O(L)
 * @param Lexer 開きの直後，又は補間の直後を指すスキャナー
 * @param IsScss SCSS の補間を読むか
 * @param IsToken 補間の前迄をトークンとし，前後の空白を除いた範囲を記録するか（偽なら補間も含めて閉じ迄を確かめる）
 * @return 空でない中身に，空白と閉じだけか補間が続けば true（間に空白を持つ中身は，対の無い引用符を含む物だけ）
 */
static bool IsUrlContent(TSLexer *const Lexer, const bool IsScss, const bool IsToken) {
	while(IsCssSpace(Lexer->lookahead)) Lexer->advance(Lexer, IsToken);
	// 中身の字数
	unsigned Length = 0;
	bool HasGap = false, IsEnd = false;
	while(!Lexer->eof(Lexer) && Lexer->lookahead != ')') {
		const int32_t Char = Lexer->lookahead;
		if(IsCssSpace(Char)) {
			if(IsToken) Lexer->mark_end(Lexer);
			while(IsCssSpace(Lexer->lookahead)) advance(Lexer);
			// 末尾の空白を除いた中身の返戻
			if(Lexer->lookahead == ')') return Length && (IsToken || !HasGap);
			HasGap = true;
			continue;
		}
		if(Char == '\\') {
			if(!IsNameEscapeReadSuccessful(Lexer)) return false;
		} else if(Length && (Char == '"' || Char == '\'')) {
			if(!IsUrlQuoteReadSuccessful(Lexer, IsScss, IsToken, &IsEnd)) return false;
			// 対の無い引用符で終わりが決まった中身の返戻
			if(IsEnd) return true;
		} else if(Char == '#') {
			if(IsToken) Lexer->mark_end(Lexer);
			advance(Lexer);
			if(IsScss && Lexer->lookahead == '{') {
				// 補間の前で終わる中身の返戻
				if(IsToken) return Length;
				// 補間の閉じが無い事の返戻
				if(!IsInterpolationReadSuccessful(Lexer)) return false;
			}
		} else if(Char == '!' || Char == '%' || Char == '&' || Char >= '*' && Char <= '~' || Char >= 0X80) advance(Lexer);
		// 中身に許さない字の返戻
		else return false;
		++Length;
	}
	if(IsToken) Lexer->mark_end(Lexer);
	// 空でない中身が閉じで終わるかの返戻
	return Length && Lexer->lookahead == ')' && (IsToken || !HasGap);
}

/**
 * アット規則の前置部の，重要指定の感嘆符で終わる名前の判定
 * 名前のバイト数 L に対して O(L)
 * @param Lexer 名前の途中を指すスキャナー
 * @return 囲みの外の感嘆符で終わり，空白・文の終わり・本体の閉じが続けば true
 */
static bool IsImportantText(TSLexer *const Lexer) {
	unsigned Depth = 0;
	while(!Lexer->eof(Lexer) && !IsCssSpace(Lexer->lookahead)) {
		const int32_t Char = Lexer->lookahead;
		// 名前を終える字の返戻
		if(Char == ';' || Char == '{' || Char == '}' || !Depth && (Char == '"' || Char == '\'' || Char == ',')) return false;
		if(Char == '(' || Char == '[') ++Depth;
		else if(Char == ')' || Char == ']') {
			// 名前を囲む括弧の閉じの返戻
			if(!Depth) return false;
			--Depth;
		}
		advance(Lexer);
		// コメントの開始の返戻
		if(Char == '/' && (Lexer->lookahead == '/' || Lexer->lookahead == '*')) return false;
		if(
			Char == '!' && !Depth &&
			(IsCssSpace(Lexer->lookahead) || Lexer->lookahead == ';' || Lexer->lookahead == '}' || Lexer->eof(Lexer))
		) {
			Lexer->mark_end(Lexer);
			// 感嘆符で終わる名前の返戻
			return true;
		}
	}
	// 感嘆符で終わらない名前の返戻
	return false;
}

/**
 * 行の先頭から３字を占める front matter の区切の残りを読む
 * 行の長さ L に対して O(L)
 * @param Lexer 区切の途中か先頭を指すスキャナー
 * @return 同じ記号の並びが３列目で終わり，行の終わり迄空白だけが続けば true
 */
static bool IsFrontMatterEnd(TSLexer *const Lexer) {
	const int32_t Mark = Lexer->lookahead;
	// 区切の記号でない字の返戻
	if(Mark != '-' && Mark != '.') return false;
	uint32_t Column = Lexer->get_column(Lexer);
	for(; Lexer->lookahead == Mark; ++Column) advance(Lexer);
	while(Lexer->lookahead != '\n' && IsCssSpace(Lexer->lookahead)) advance(Lexer);
	// 区切だけの行かの返戻
	return Column == 3 && (Lexer->lookahead == '\n' || Lexer->eof(Lexer));
}

/**
 * 行の先頭に在る front matter の終わりの区切を探し，其の行の終わり迄読む
 * 中身は任意の YAML の為，終わりの区切でない行を全て中身と読む
 * 残りのテキストの長さ L に対して O(L)
 * @param Lexer 中身を指すスキャナー
 * @param IsLineStart 行の先頭を指すか
 * @param IsBody 終わりの区切の前へトークンの終端を記録するか
 * @return 終わりの区切が在れば true
 */
static bool IsFrontMatterClosed(TSLexer *const Lexer, bool IsLineStart, const bool IsBody) {
	while(!Lexer->eof(Lexer)) {
		if(IsLineStart) {
			if(IsBody) Lexer->mark_end(Lexer);
			// 終わりの区切が在る事の返戻
			if(IsFrontMatterEnd(Lexer)) return true;
		}
		IsLineStart = Lexer->lookahead == '\n';
		if(!Lexer->eof(Lexer)) advance(Lexer);
	}
	// 終わりの区切の無い事の返戻
	return false;
}

/**
 * ファイルの先頭の front matter を，終わりの区切の前迄読む
 * 次の行が変数・アット規則で始まれば，始まりの区切はセレクターに為らず，終わりの区切が無くても其の行を front matter と読む為，区切を２字目の後で分ける
 * 残りのテキストの長さ L に対して O(L)
 * @param Lexer 始まりの区切の後を指すスキャナー（終端を区切の２字目の後に記録済）
 * @return 次の行が変数・アット規則で始まれば記録済の終端迄，他は終わりの区切が在れば其の前迄を消費して true
 */
static bool IsFrontMatter(TSLexer *const Lexer) {
	bool HasLineBreak = false, IsLineStart = false;
	for(; IsCssSpace(Lexer->lookahead); advance(Lexer)) {
		IsLineStart = Lexer->lookahead == '\n';
		HasLineBreak = HasLineBreak || IsLineStart;
	}
	// 始まりの区切の行に他の字が在る事の返戻
	if(!HasLineBreak) return false;
	// 変数・アット規則が続く事の返戻
	if(Lexer->lookahead == '$' || Lexer->lookahead == '@') return true;
	// 終わりの区切が在るかの返戻
	return IsFrontMatterClosed(Lexer, IsLineStart, true);
}

/**
 * front matter の終わりの区切か，２字目の後で分けた始まりの区切の残りを読む
 * 始まりの区切の残りは，後の行に終わりの区切が在れば其の行の終わり迄を含める
 * 残りのテキストの長さ L に対して O(L)
 * @param Lexer 区切の途中か先頭を指すスキャナー
 * @return 区切を読めれば，其の終端を記録して true
 */
static bool IsFrontMatterTail(TSLexer *const Lexer) {
	const bool IsHead = Lexer->get_column(Lexer); // 始まりの区切の残りか
	// 区切でない行の返戻
	if(!IsFrontMatterEnd(Lexer)) return false;
	Lexer->mark_end(Lexer);
	if(IsHead && IsFrontMatterClosed(Lexer, false, false)) Lexer->mark_end(Lexer);
	// 区切の読取の成功の返戻
	return true;
}

/**
 * 記号と先頭から一致する字を読む
 * O(1)
 * @param Lexer 候補の先頭を指すスキャナー
 * @param Mark 記号の綴り
 * @return 先頭から一致して消費した字数
 */
static unsigned ReadPrefix(TSLexer *const Lexer, const char *const Mark) {
	unsigned Length = 0;
	for(; Mark[Length] && Lexer->lookahead == Mark[Length]; ++Length) advance(Lexer);
	// 一致した字数の返戻
	return Length;
}

/**
 * CDO か CDC の候補を読む
 * CSS Syntax は，構文に合わない位置でも，此の並びを識別子と他の記号へ分けない
 * O(1)
 * @param Lexer 候補の先頭を指すスキャナー
 * @param Mark 記号の綴り
 * @param Symbol 記号の種類（構文に合わない位置では，何処でも受理しない ERROR_RECOVERY）
 * @return 先頭から一致して消費した字数（全ての字が一致すれば，種類と終端を記録する）
 */
static unsigned ReadMark(TSLexer *const Lexer, const char *const Mark, const enum TokenType Symbol) {
	const unsigned Length = ReadPrefix(Lexer, Mark);
	if(!Mark[Length]) {
		Lexer->result_symbol = Symbol;
		Lexer->mark_end(Lexer);
	}
	// 一致した字数の返戻
	return Length;
}

/**
 * CDO と CDC の判定
 * O(1)
 * @param Lexer 候補の先頭を指すスキャナー
 * @param IsValid 構文に合う位置か
 * @return 何れかを読めれば，其の種類を記録して true
 */
static bool IsMark(TSLexer *const Lexer, const bool IsValid) {
	// 記号の全ての字の一致の返戻
	return Lexer->lookahead == '<' ?
	ReadMark(Lexer, "<!--", IsValid ? CDO : ERROR_RECOVERY) == 4 :
	ReadMark(Lexer, "-->", IsValid ? CDC : ERROR_RECOVERY) == 3;
}

/**
 * 等号が続く条件の名前の判定
 * 名前の後の空白の長さ L に対して O(L)
 * @param Lexer 終端を記録した名前の後を指すスキャナー
 * @return 等値の演算子でない等号が続けば，トークンの種類を記録して true
 */
static bool IsRangeName(TSLexer *const Lexer) {
	Lexer->result_symbol = RANGE_NAME;
	while(IsCssSpace(Lexer->lookahead)) advance(Lexer);
	// 等号が続かない事の返戻
	if(Lexer->lookahead != '=') return false;
	advance(Lexer);
	// 等値の演算子でない等号の返戻
	return Lexer->lookahead != '=';
}

/**
 * selector 関数の括弧の中身が，セレクターに現れる字だけで続くかの判定
 * 変数・文字列・数・呼出を持つ中身は，同じ名前の Sass の関数の実引数である
 * 中身のバイト数 L に対して O(L)
 * @param Lexer 括弧の開きを指すスキャナー
 * @param IsScss SCSS の補間を読むか
 * @return 対応する閉じか，閉じの欠けた文の終わり迄がセレクターの並びなら true
 */
static bool IsSelectorContent(TSLexer *const Lexer, const bool IsScss) {
	advance(Lexer);
	unsigned Depth = 0; // 擬似クラスの実引数と属性の囲みの深さ
	bool HasPart = false, HasColon = false, IsInName = false; // 並びの要素が結合子の外の字とコロンを持つか，名前の途中か
	while(!Lexer->eof(Lexer)) {
		const int32_t Char = Lexer->lookahead;
		// 並びの最後の要素が在ったかの返戻
		if(!Depth && (Char == ')' || Char == ',' && !HasPart)) return HasPart;
		// 閉じの欠けた中身の返戻
		if(Char == ';' || Char == '{' || Char == '}') return true;
		advance(Lexer);
		if(Char != '/' && !IsCssSpace(Char)) HasPart = Char != ',' && (HasPart || Char != '+' && Char != '>' && Char != '~');
		const bool IsDigit = Char >= '0' && Char <= '9';
		if(Char == '\\') {
			if(!Lexer->eof(Lexer)) advance(Lexer);
		} else if(Char == '/') {
			// コメントでない斜線の返戻
			if(!IsCommentReadSuccessful(Lexer) && !Depth) return false;
		} else if(IsScss && Char == '#' && Lexer->lookahead == '{') {
			if(!IsInterpolationReadSuccessful(Lexer)) return false;
		} else if(Char == '(') {
			// 擬似クラスを持たない中身の呼出の返戻
			if(!Depth && !HasColon) return false;
			++Depth;
		} else if(Char == '[') ++Depth;
		else if(Depth) {
			if(Char == '"' || Char == '\'') SkipString(Lexer, Char, IsScss);
			else if(Char == ')' || Char == ']') --Depth;
		} else if(
			// 名前を始めない数字と，名前の続かない点
			IsDigit && !IsInName || Char == '.' && (Lexer->lookahead == '.' || Lexer->lookahead == ')') ||
			// セレクターに現れない記号
			Char < 0X80 && !IsDigit && !iswalpha(Char) && !IsCssSpace(Char) && Char != '#' && Char != '&' && Char != '*' && Char != '+' &&
			Char != ',' && Char != '-' && Char != '.' && Char != ':' && Char != '>' && Char != '_' && Char != '|' && Char != '~'
		) return false;
		HasColon = Char == ':' || HasColon && Char != ',';
		// 負号に続く数字は，前に名前が在る時だけ名前の字である
		IsInName = Char == '-' ? IsInName || Lexer->lookahead < '0' || Lexer->lookahead > '9' :
		Char >= 0X80 || IsDigit || iswalpha(Char) || Char == '#' || Char == '&' || Char == '\\' || Char == '_';
	}
	// 閉じの欠けた中身の返戻
	return true;
}

/**
 * ASCII の大文字・小文字を区別しない語の読取
 * 語の長さ L に対して O(L)
 * @param Lexer 語の先頭を指すスキャナー
 * @param Word 小文字の語
 * @return 全ての字が一致すれば true
 */
static bool IsWordReadSuccessful(TSLexer *const Lexer, const char *Word) {
	for(; *Word; ++Word) {
		// 語に一致しない字の返戻
		if((Lexer->lookahead | 0X20) != *Word) return false;
		advance(Lexer);
	}
	// 語の一致の返戻
	return true;
}

/**
 * 名前と同じ綴りの An+B に続く of の判定
 * 先読のバイト数 L に対して O(L)
 * @param Lexer 引数の開括弧を指すスキャナー
 * @param IsScss 行コメントを読めるか
 * @return 係数又は偶奇の語と対象の指定が続けば true
 */
static bool IsNthArgument(TSLexer *const Lexer, const bool IsScss) {
	// 擬似クラスの名前の終端の記録と実引数の先読
	const enum LineComment Lines = IsScss ? ToLineFeed : BlockOnly;
	Lexer->mark_end(Lexer);
	advance(Lexer);
	// コメントでない斜線の返戻
	if(ReadGap(NULL, Lexer, Lines) == Slash) return false;
	const int32_t First = Lexer->lookahead | 0X20;
	if(First == 'e' || First == 'o') {
		// 偶奇の語に一致しない事の返戻
		if(!IsWordReadSuccessful(Lexer, First == 'e' ? "even" : "odd")) return false;
	} else {
		if(Lexer->lookahead == '-') advance(Lexer);
		// 係数に一致しない事の返戻
		if(!IsWordReadSuccessful(Lexer, "n")) return false;
		if(Lexer->lookahead == '-') {
			advance(Lexer);
			// 整数の無い負号の返戻
			if(!iswdigit(Lexer->lookahead)) return false;
			while(iswdigit(Lexer->lookahead)) advance(Lexer);
			if(IsScss && Lexer->lookahead == '#') {
				advance(Lexer);
				// 整数に密着する補間を読めない事の返戻
				if(Lexer->lookahead != '{' || !IsInterpolationReadSuccessful(Lexer)) return false;
			}
		}
	}
	// of は直前の空白で値から分かれ，直後で名前が終わる
	if(ReadGap(NULL, Lexer, Lines) != AfterSpace || !IsWordReadSuccessful(Lexer, "of")) return false;
	const enum GapEnd End = ReadGap(NULL, Lexer, Lines);
	// コメントでない斜線の返戻
	if(End == Slash) return false;
	const int32_t Char = Lexer->lookahead;
	// of の後に対象が続くかの返戻
	return Char && Char != ')' && Char != ',' &&
	(End != Adjacent || !(iswalnum(Char) || Char == '-' || Char == '_' || Char >= 0X80));
}

/**
 * 識別子のエスケープ以外の字の判定
 * O(1)
 * @param Char 調べる字
 * @param HasHead 名前の先頭を読んだか
 * @return 名前を続ければ true
 */
static bool IsNameChar(const int32_t Char, const bool HasHead) {
	// 先頭以外では負号と数字も名前の一部
	return Char >= 'a' && Char <= 'z' || Char >= 'A' && Char <= 'Z' || Char == '_' || Char >= 0X80 ||
	HasHead && (Char == '-' || Char >= '0' && Char <= '9');
}

/**
 * 識別子の先頭から末尾迄の読取
 * 名前のバイト数 L に対して O(L)
 * @param Lexer 名前の先頭を指すスキャナー
 * @param UrlLength URL の名前との一致の長さの格納先（不要なら NULL）
 * @return 名前を読めれば true
 */
static bool IsNameReadSuccessful(TSLexer *const Lexer, unsigned *const UrlLength) {
	bool HasName = false;
	if(UrlLength) *UrlLength = Lexer->lookahead == '-' ? 4 : 0;
	if(Lexer->lookahead == '-') {
		advance(Lexer);
		HasName = Lexer->lookahead == '-';
	}
	while(IsNameChar(Lexer->lookahead, HasName) || Lexer->lookahead == '\\') {
		if(UrlLength) *UrlLength = UpdateUrlLength(*UrlLength, Lexer->lookahead);
		if(Lexer->lookahead != '\\') advance(Lexer);
		else if(!IsNameEscapeReadSuccessful(Lexer)) return false;
		HasName = true;
	}
	// 名前の有無の返戻
	return HasName;
}

/**
 * 演算子に続く名前空間付の変数又は URL の判定
 * 名前のバイト数 L に対して O(L)
 * @param Lexer 演算子の直後を指すスキャナー
 * @param IsScss 変数を認めるか
 * @param HasUrl URL を認めるか
 * @return 名前空間付の変数又は URL の開きが続けば true
 */
static bool IsNamedOperand(TSLexer *const Lexer, const bool IsScss, const bool HasUrl) {
	unsigned Length = 0;
	if(!IsNameReadSuccessful(Lexer, HasUrl ? &Length : NULL)) return false;
	if(Length == 3 && Lexer->lookahead == '(') return true;
	if(!IsScss || Lexer->lookahead != '.') return false;
	advance(Lexer);
	if(Lexer->lookahead != '$') return false;
	advance(Lexer);
	// 変数の名前の返戻
	return IsNameReadSuccessful(Lexer, NULL);
}

/**
 * 演算子が密着する単位を読む
 * CSS の単位の名前は負号と数を含む
 * 単位のバイト数 L に対して O(L)
 * @param Lexer 数の直後を指すスキャナー
 * @param IsScss 負号と数を減算と読む SCSS か
 * @return 英字の単位に，加算・乗算・剰余の記号，URL 又は変数の前の斜線，又は負号と数が密着すれば true
 */
static bool IsOperandUnit(TSLexer *const Lexer, const bool IsScss) {
	while(Lexer->lookahead >= 'a' && Lexer->lookahead <= 'z' || Lexer->lookahead >= 'A' && Lexer->lookahead <= 'Z') advance(Lexer);
	Lexer->mark_end(Lexer);
	// 単位の名前に現れない演算子が続く事の返戻
	if(Lexer->lookahead == '%' || Lexer->lookahead == '*' || Lexer->lookahead == '+') return true;
	if(Lexer->lookahead == '/') {
		advance(Lexer);
		// URL 又は変数の前の除算の返戻
		return IsNamedOperand(Lexer, IsScss, true);
	}
	if(!IsScss || Lexer->lookahead != '-') return false;
	advance(Lexer);
	// 名前の続きでない負号の返戻
	return IsNumStart(Lexer);
}

/**
 * 名前空間に続く変数と演算子の境界の判定
 * 名前のバイト数 L に対して O(L)
 * @param State 演算子に続く変数の先読の結果
 * @param Lexer ドル記号を指すスキャナー
 * @return 変数の名前が被演算子に為れば true
 */
static bool IsVariableOperand(ScannerState *const State, TSLexer *const Lexer) {
	advance(Lexer);
	if(!IsNameReadSuccessful(Lexer, NULL)) return false;
	Lexer->mark_end(Lexer);
	Lexer->result_symbol = OPERAND_VARIABLE;
	const bool IsRight = State->Reading == Operand;
	State->Reading = Unchecked;
	const int32_t Next = Lexer->lookahead;
	if(Next == '!' || Next == '=') {
		advance(Lexer);
		if(Lexer->lookahead != '=') return IsRight;
	} else if(Next != '%' && Next != '*' && Next != '+' && Next != '/') return IsRight;
	advance(Lexer);
	// コメントの前では右辺だけを変数として確定する
	if(Next == '/' && (Lexer->lookahead == '*' || Lexer->lookahead == '/')) return IsRight;
	// 後続の演算子の右辺も変数の場合だけ判定を引継ぐ
	if(IsNamedOperand(Lexer, true, false)) State->Reading = Operand;
	return true;
}

/**
 * 先読みの条件を満たす識別子のトークンを読む
 * 名前と url と selector の中身のバイト数 L に対して O(L)
 * @param State 演算子の先読の結果
 * @param Lexer 名前の開始を指すスキャナー
 * @param IsScss SCSS の補間を読むか
 * @param ValidSymbols 読める外部トークンの集合
 * @param IsMinusValid 数が続く負号を減算の演算子として読めるか
 * @param IsTextValid 補間に密着する小数点と，ハッシュで始まる語を読めるか
 * @param IsFrontMatterValid ファイルの先頭の front matter を読めるか
 * @return 条件に合うトークンを読めれば，其の種類を記録して true
 */
static bool IsNameToken(
	ScannerState *const State,
	TSLexer *const Lexer,
	const bool IsScss,
	const bool *const ValidSymbols,
	bool IsMinusValid,
	const bool IsTextValid,
	const bool IsFrontMatterValid
) {
	for(; IsCssSpace(Lexer->lookahead); IsMinusValid = false) skip(Lexer);
	if(Lexer->lookahead == '.') {
		Lexer->result_symbol = INTERPOLATED_TEXT;
		advance(Lexer);
		Lexer->mark_end(Lexer);
		// 補間の開始の密着の返戻
		return IsTextValid && IsInterpolationOpen(Lexer);
	}
	if(Lexer->lookahead == '#') {
		advance(Lexer);
		// 補間の開きの返戻
		if(Lexer->lookahead == '{') return false;
		// 数字で始まる物は色と後の語に分かれ，１６進の桁だけの物は色である
		const bool HasDigitHead = Lexer->lookahead >= '0' && Lexer->lookahead <= '9';
		unsigned NameLength = 0;
		bool IsHex = true, IsRepeated = false;
		while(true) {
			while(Lexer->lookahead >= 0X80 || iswalnum(Lexer->lookahead) || Lexer->lookahead == '-' || Lexer->lookahead == '_') {
				++NameLength;
				IsHex = IsHex && Lexer->lookahead < 0X80 && iswxdigit(Lexer->lookahead);
				advance(Lexer);
			}
			Lexer->mark_end(Lexer);
			if(Lexer->lookahead != '#') break;
			if(IsInterpolationOpen(Lexer)) {
				Lexer->result_symbol = INTERPOLATED_TEXT;
				// 補間の開始の密着の返戻
				return IsTextValid;
			}
			// 名前の後のハッシュの返戻
			if(NameLength) return false;
			// 名前の無いハッシュに続くハッシュと名前は，同じ語の続きである
			IsRepeated = true;
		}
		switch(Lexer->lookahead) {
		case ')':
		case ',':
		case '/':
		case ';':
		case ']':
		case '}':
			break;
		case '(':
			// 後の字迄を他のトークンが読む語の返戻
			if(NameLength || IsRepeated) return false;
			break;
		default:
			// 値のテキストの字が続く語の返戻
			if(!IsCssSpace(Lexer->lookahead) && !Lexer->eof(Lexer)) return false;
		}
		// 色の最短の桁数に満たないハッシュも，関数の成分値では１つの語である
		if(ValidSymbols[COMPONENT_WORD] && NameLength && NameLength < 3 && IsHex) {
			Lexer->result_symbol = COMPONENT_WORD;
			return true;
		}
		Lexer->result_symbol = HASH_TEXT;
		// 名前の無いハッシュと，色の綴りでない語の返戻
		return ValidSymbols[HASH_TEXT] && (!NameLength || IsRepeated || !HasDigitHead && !IsHex);
	}
	if(Lexer->lookahead == '<') {
		// CDO の返戻
		return IsMark(Lexer, ValidSymbols[CDC]);
	}
	bool HasHead = false, IsCustom = false;
	// 比較する語の最長の長さ迄，名前を小文字で記録する
	char Word[sizeof("nth-last-child") - 1];
	unsigned Len = 0;
	if(Lexer->lookahead == '-') {
		Len = sizeof(Word) + 1;
		const unsigned Length = ReadMark(Lexer, "-->", ValidSymbols[CDC] ? CDC : ERROR_RECOVERY);
		// CDC の返戻
		if(Length == 3) return true;
		if(Length == 2) {
			HasHead = IsCustom = true;
			if(IsFrontMatterValid && Lexer->lookahead == '-') {
				Lexer->mark_end(Lexer);
				advance(Lexer);
				if(IsCssSpace(Lexer->lookahead)) {
					Lexer->result_symbol = FRONT_MATTER_START;
					// 先頭の front matter の返戻
					return IsFrontMatter(Lexer);
				}
			}
		} else if(IsMinusValid && (Lexer->lookahead == '.' || Lexer->lookahead >= '0' && Lexer->lookahead <= '9')) {
			Lexer->result_symbol = ATTACHED_MINUS;
			Lexer->mark_end(Lexer);
			// 名前を始めない負号に数が続くかの返戻
			return IsNumStart(Lexer);
		}
	}
	while(Lexer->lookahead) {
		const int32_t Char = Lexer->lookahead;
		if(Char == '\\') {
			Len = sizeof(Word) + 1;
			// 不正なエスケープの返戻
			if(!IsNameEscapeReadSuccessful(Lexer)) return false;
		} else if(IsNameChar(Char, HasHead)) {
			if(Len < sizeof(Word)) Word[Len] = Char < 0X80 ? (char)(Char | 0X20) : 0;
			if(Len <= sizeof(Word)) ++Len;
			advance(Lexer);
		} else break;
		HasHead = true;
	}
	// 名前の無い位置では，アット規則の前置部のテキストだけが候補に残る
	if(!HasHead && !ValidSymbols[AT_IMPORTANT_TEXT]) return false;
	// 開きを消費せず，名前の終端だけを記録して中身を確かめる
	if(ValidSymbols[NTH_NAME] && Lexer->lookahead == '(' &&
		(Len == 9 && !memcmp(Word, "nth-child", 9) || Len == 14 && !memcmp(Word, "nth-last-child", 14))) {
		Lexer->result_symbol = NTH_NAME;
		// 名前と同じ綴りの An+B に続く of の判定の返戻
		return IsNthArgument(Lexer, IsScss);
	}
	unsigned UrlLength = Len < 4 && !memcmp(Word, "url", Len) ? Len : 4;
	if(ValidSymbols[URL_FUNCTION_NAME] && UrlLength == 3 && Lexer->lookahead == '(') {
		Lexer->result_symbol = URL_FUNCTION_NAME;
		Lexer->mark_end(Lexer);
		advance(Lexer);
		// 引用符の無い中身が閉じ迄続くかの返戻
		return IsUrlContent(Lexer, IsScss, false);
	}
	if(ValidSymbols[SUPPORTS_FUNCTION_NAME] && Len == 8 && !memcmp(Word, "supports", 8) && Lexer->lookahead == '(') {
		Lexer->result_symbol = SUPPORTS_FUNCTION_NAME;
		Lexer->mark_end(Lexer);
		// 条件を取る関数名の返戻
		return true;
	}
	if(ValidSymbols[SELECTOR_FUNCTION_NAME] && Len == 8 && !memcmp(Word, "selector", 8) && Lexer->lookahead == '(') {
		Lexer->result_symbol = SELECTOR_FUNCTION_NAME;
		Lexer->mark_end(Lexer);
		// セレクターの中身が続くかの返戻
		return IsSelectorContent(Lexer, IsScss);
	}
	if(IsScss && ValidSymbols[LEADING_FROM] && !IsCustom &&
		(Len == 4 && !memcmp(Word, "from", 4) || Len == 2 && !memcmp(Word, "to", 2)) &&
		(Lexer->lookahead == ',' || IsCssSpace(Lexer->lookahead) || Lexer->lookahead == '/')) {
		Lexer->mark_end(Lexer);
		if(ReadGap(NULL, Lexer, ToBreak) == Slash || Lexer->lookahead != ',') return false;
		advance(Lexer);
		Lexer->result_symbol = Len == 4 ? LEADING_FROM : LEADING_TO;
		// 数値で始まる次の位置の判定
		return ReadGap(NULL, Lexer, ToBreak) != Slash && IsNumStart(Lexer);
	}
	// カスタムプロパティーは，コロン迄を先読みし，名前の終端だけを記録する
	// 名前へ密着する斜線はキーの字でもある為，キーを読めない位置だけでコメントの始まりと読む
	if(
		IsCustom && ValidSymbols[CUSTOM_PROPERTY_NAME] &&
		(Lexer->lookahead == ':' || IsCssSpace(Lexer->lookahead) || !ValidSymbols[MAP_KEY_IDENTIFIER] && Lexer->lookahead == '/')
	) {
		Lexer->mark_end(Lexer);
		while(IsCssSpace(Lexer->lookahead)) advance(Lexer);
		// コロンもコメントも続かない名前の返戻
		if(Lexer->lookahead != ':' && Lexer->lookahead != '/') return ValidSymbols[RANGE_NAME] && IsRangeName(Lexer);
		Lexer->result_symbol = CUSTOM_PROPERTY_NAME;
		// コメントの後にコロンが続かない名前の返戻
		if(ReadGap(NULL, Lexer, ToBreak) == Slash || Lexer->lookahead != ':') return false;
		if(ValidSymbols[CUSTOM_RAW_NAME]) {
			// 名前の終端は記録済の為，値の終わりは記録しない先読みで確かめる
			bool HasSlashes = false;
			advance(Lexer);
			if(IsCustomValue(Lexer, IsScss, false, &HasSlashes) && HasSlashes) Lexer->result_symbol = CUSTOM_RAW_NAME;
		}
		// カスタムプロパティーの名前の返戻
		return true;
	}
	// コロンの密着が確定した名前だけをキーにし，通常の括弧内の値の字句解析を保つ
	if(ValidSymbols[MAP_KEY_IDENTIFIER] && HasHead && Lexer->lookahead == ':') {
		Lexer->result_symbol = MAP_KEY_IDENTIFIER;
		Lexer->mark_end(Lexer);
		// マップのキーかの返戻
		return IsKeyColon(Lexer, IsScss);
	}
	// 識別子でない字が続く名前の返戻（補間・範囲の名前は空白・等号・ハッシュが続く）
	if(
		ValidSymbols[AT_IMPORTANT_TEXT] && Lexer->lookahead != '#' && Lexer->lookahead != '=' && (HasHead || Lexer->lookahead != '!') &&
		!IsCssSpace(Lexer->lookahead)
	) {
		Lexer->result_symbol = AT_IMPORTANT_TEXT;
		// 重要指定の感嘆符で終わる名前かの返戻
		return IsImportantText(Lexer);
	}
	// 名前の無い事の返戻
	if(!HasHead) return false;
	Lexer->mark_end(Lexer);
	// 語の残りの字を挟んでコロンへ密着するキー（モジュールの変数，空白の無い演算）と，語の末尾の url 関数の名前 (src=url) は，終端を記録し直す
	if(
		!State->Dividers && (ValidSymbols[MAP_KEY_IDENTIFIER] || ValidSymbols[URL_FUNCTION_NAME]) && !ValidSymbols[RANGE_NAME] &&
		Lexer->lookahead != '#'
	) {
		if(Lexer->lookahead == '.' && IsScss && ValidSymbols[OPERAND_VARIABLE]) {
			advance(Lexer);
			UrlLength = 0;
			if(Lexer->lookahead == '$' && IsVariableOperand(State, Lexer)) return true;
		}
		while(IsWordChar(Lexer->lookahead) || !ValidSymbols[MAP_KEY_IDENTIFIER] && Lexer->lookahead == ':') {
			const int32_t Char = Lexer->lookahead;
			UrlLength = UpdateUrlLength(UrlLength, Char);
			advance(Lexer);
			if(!IsScss && ValidSymbols[COMPONENT_WORD] && Char == '/' && Lexer->lookahead == '/') {
				Lexer->result_symbol = COMPONENT_WORD;
				// 密着した斜線も含む語の返戻
				return IsSlashWord(Lexer, true);
			}
			// コメントと，語に含まれない字へ密着する斜線で終わる事の返戻
			if(Char == '/' && (Lexer->lookahead == '/' || Lexer->lookahead == '*' || !IsWordChar(Lexer->lookahead))) return false;
		}
		Lexer->mark_end(Lexer);
		if(ValidSymbols[URL_FUNCTION_NAME] && UrlLength == 3 && Lexer->lookahead == '(') {
			Lexer->result_symbol = URL_FUNCTION_NAME;
			advance(Lexer);
			// 引用符の無い中身が閉じ迄続くかの返戻
			return IsUrlContent(Lexer, IsScss, false);
		}
		Lexer->result_symbol = MAP_KEY_IDENTIFIER;
		// コロンの密着の返戻
		return ValidSymbols[MAP_KEY_IDENTIFIER] && IsKeyColon(Lexer, IsScss);
	}
	// 補間の開始を消費せず，接頭部の終端だけを記録する
	if(Lexer->lookahead == '#') {
		// 接頭部を読めない位置の返戻
		if(!ValidSymbols[INTERPOLATED_NAME_PREFIX]) return false;
		Lexer->result_symbol = INTERPOLATED_NAME_PREFIX;
		advance(Lexer);
		// 補間の開始が続くかの返戻
		return Lexer->lookahead == '{';
	}
	// 範囲の名前を読める位置で等号が続くかの返戻
	return ValidSymbols[RANGE_NAME] && IsRangeName(Lexer);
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
 * コロンに擬似クラスの名前か，擬似要素の２つ目のコロンが続くかの判定
 * CSS のコメントはトークンを終えるだけの為，コロンと名前の間のコメントの後の名前を読む
 * 間のコメントのバイト数 L に対して O(L)
 * @param Lexer １つ目のコロンの直後を指すスキャナー
 * @return 名前を始める字か２つ目のコロンへ達すれば，其の字を指して true
 */
static bool IsPseudoName(TSLexer *const Lexer) {
	// 擬似要素の返戻
	if(Lexer->lookahead == ':') return true;
	while(Lexer->lookahead == '/') {
		advance(Lexer);
		// コメントを始めない斜線の返戻
		if(Lexer->lookahead != '*') return false;
		IsCommentReadSuccessful(Lexer);
	}
	const int32_t Char = Lexer->lookahead;
	// 名前か補間を始める字かの返戻
	return Char >= 0X80 || iswalpha(Char) || Char == '#' || Char == '-' || Char == '\\' || Char == '_';
}

/**
 * コメント・文字列・括弧・補間の内部を除いた，セレクターの本体の開始の判定
 * 先読みするテキストの長さ L に対して O(L)
 * @param State 言語と同じ本体の先読の結果
 * @param Lexer コロンの直後を指すスキャナー
 * @param IsBodyEnd 本体の開始をセレクターの終端と読むか
 * @param IsGroupEnd コロンを囲む括弧の閉じをセレクターの終端と読むか
 * @return 読む終端が文の終端より先に在れば true
 */
static bool IsSelectorBody(ScannerState *const State, TSLexer *const Lexer, const bool IsBodyEnd, const bool IsGroupEnd) {
	// 同じ本体へ続くコロンの返戻
	if(State->Reading == Selector && IsBodyEnd) return true;
	bool HasColon = false, IsFlat = true;
	// 括弧と補間の深さ
	unsigned Parens = 0, Brackets = 0, Interps = 0;
	// 現在の名前が url に先頭から一致した文字数（一致しない名前は 4）
	unsigned UrlLength = 0;
	// 文字毎の囲みの読飛しと深さの更新
	while(!Lexer->eof(Lexer)) {
		const int32_t Char = Lexer->lookahead;
		advance(Lexer);
		const unsigned Matched = UrlLength;
		UrlLength = UpdateUrlLength(Matched, Char);
		// コロンの間を名前・カンマ・空白だけで辿れる範囲は，囲みの深さも終端も同じ
		if(!UrlLength && Char != '{' && Char != ':' && Char != ',' && !IsCssSpace(Char) || Char == '\\') IsFlat = false;
		if(Char == '\\') {
			if(!Lexer->eof(Lexer)) advance(Lexer);
		} else if(Char == '"' || Char == '\'') {
			// 閉じを欠く補間の後に本体を探さず，宣言と読む事の返戻
			if(!SkipString(Lexer, Char, !State->IsCss)) return false;
		} else if(Char == '/') {
			IsCommentReadSuccessful(Lexer);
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
		else if(Char == ':') {
			HasColon = true;
			const int32_t Next = Lexer->lookahead;
			if(Next < 0X80 && !iswalpha(Next) && Next != '-' && Next != '_') IsFlat = false;
		}
		else if(Char == '{') {
			const bool HasBody = IsBodyEnd && !Parens && !Brackets && !Interps;
			if(HasBody && HasColon && IsFlat) State->Reading = Selector;
			// 囲みの外に在る本体の開始かの返戻
			return HasBody;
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
	// 擬似クラス・擬似要素の実引数の中には宣言が現れない為，ネストの深さだけ先読を重ねずに，コロンをセレクターの記号と読む
	// 上流の関数の中へ差し込む断片は，上流の関数の中で書方が混ざらない様に，上流のインデント・空白・波括弧の書方に合わせる
	// 名前が続かないコロンは，Sass と同じく擬似クラスのセレクターと読まない（ネストしたプロパティー `font: bold { … }`, `font:{ … }`, `font:1px { … }`）
	const NameChars = " || lexer->lookahead == '_' || lexer->lookahead == '\\\\' || lexer->lookahead >= 0X80";
	// 名前へ続く補間でない色は，並べた値の間の後の次の値である
	Scanner = Scanner.replace(Patterns[8], `if (lexer->lookahead == '{') {
                    return true;
                }
                if (is_scss && valid_symbols[INTERPOLATED_TEXT] && lexer->lookahead == '#') {
                    lexer->mark_end(lexer);
                    lexer->result_symbol = INTERPOLATED_TEXT;
                    return IsInterpolationOpen(lexer);
                }
                lexer->result_symbol = VALUE_GAP;
                return valid_symbols[VALUE_GAP];`).replace(Patterns[9], `const bool is_scss = !state->IsCss;
    // 単位の直後では，密着した括弧も関数の実引数に為らない
    if (state->Reading == ValueBoundary && !valid_symbols[ERROR_RECOVERY]) {
        state->Reading = Unchecked;
        lexer->result_symbol = valid_symbols[VALUE_GAP] ? VALUE_GAP : LOOKAHEAD_CHANGE;
        return true;
    }
    // 本体の開きの前で保存した判定を解除する
    if (state->Reading == Selector && !valid_symbols[ERROR_RECOVERY]) {
        const int32_t ch = lexer->lookahead;
        if (ch == '{' || valid_symbols[STATEMENT_END] || (iswspace(ch) && !valid_symbols[DESCENDANT_OP])) {
            lexer->mark_end(lexer);
            state->Reading = Unchecked;
            lexer->result_symbol = LOOKAHEAD_CHANGE;
            return true;
        }
        if (iswspace(ch)) lexer->mark_end(lexer);
    }
    // 判定済の間隙ではコメントを１つずつ内部のスキャナーに渡し，間隙を出る前に判定を解除する
    if (state->Reading == Gap && !valid_symbols[ERROR_RECOVERY]) {
        lexer->mark_end(lexer);
        while (IsCssSpace(lexer->lookahead)) advance(lexer);
        if (lexer->lookahead == '/') {
            advance(lexer);
            if (lexer->lookahead == '*' || (is_scss && lexer->lookahead == '/')) return false;
        }
        state->Reading = Unchecked;
        lexer->result_symbol = LOOKAHEAD_CHANGE;
        return true;
    }

    if ((valid_symbols[FRONT_MATTER_GAP] || valid_symbols[FRONT_MATTER_END]) && !valid_symbols[ERROR_RECOVERY]) {
        lexer->result_symbol = FRONT_MATTER_END;
        return IsFrontMatterTail(lexer);
    }

    ${RecoveryStart}`).replace(Patterns[7], `if (lexer->lookahead == '|') {
            advance(lexer);
            return lexer->lookahead != '|' && lexer->lookahead != '=';
        }

        ${ColonStart.replace("if (iswspace(lexer->lookahead)", `// Sass は，字の儘渡す括弧の外では，コロンと名前の間のコメントを読まない
            const bool is_enclosed = is_scss && lexer->lookahead == '/';
            if (!IsPseudoName(lexer)`)}`);
	Scanner = Scanner.replace(Patterns[0], Matched => Matched + Helper).replace(
		Patterns[1],
		"return valid_symbols[SELECTOR_ARGUMENT_END] || IsSelectorBody(state, lexer, !is_enclosed, is_enclosed);"
	).replace(/!is_enclosed, is_enclosed\);\s*\}/, Matched => Matched + `
        // 密着するセレクターの無いコメントは，後のトークンへ含めずに独立したトークンとして読む
        if (is_comment) return false;`).replace(Patterns[2], `// Sass は，字の儘渡す括弧の外では，コロンと名前の間のコメントを読まない
            const bool is_enclosed = is_scss && lexer->lookahead == '/';
            if (!IsPseudoName(lexer) ||
                !valid_symbols[SELECTOR_ARGUMENT_END] && !IsSelectorBody(state, lexer, !is_enclosed, true)) {
                return false;
            }
            lexer->result_symbol = PSEUDO_CLASS_SELECTOR_COLON;
            return true;`);
	// 文の終わりのトークンは空白とコメントの前に置き，後続の字が終わりに為り得る時だけ其の先を読む
	const StatementEnd =
	`if (iswspace(lexer->lookahead) || lexer->lookahead == '/' || lexer->lookahead == '}' || lexer->eof(lexer)) {
                lexer->result_symbol = STATEMENT_END;
                while (IsCssSpace(lexer->lookahead)) {
                    skip(lexer);
                }
                if (lexer->lookahead == '-' || lexer->lookahead == '<') {
                    return IsMark(lexer, valid_symbols[CDC]);
                }
                return IsStatementEnd(state, lexer);
            }`;
	// 名前と子孫のセレクターの開始の字に，アンダースコア・エスケープ・ASCII の外の字を加え，子孫にはプレースホルダーの記号も加える
	Scanner = Scanner.replace(
		Patterns[3],
		`if (iswalnum(lexer->lookahead) || lexer->lookahead == '#' || lexer->lookahead == '-'${NameChars}) {`
	).replace(
		Patterns[4],
		`lexer->lookahead == '*' || lexer->lookahead == '&' || lexer->lookahead == '%' || iswalpha(lexer->lookahead)${NameChars}) {`
	).replace(Patterns[5], `if (valid_symbols[INTERPOLATION_JOIN] && lexer->lookahead == '#') {
        lexer->mark_end(lexer);
        advance(lexer);
        lexer->result_symbol = INTERPOLATION_JOIN;
        return lexer->lookahead == '{';
    }

    const bool is_end_valid = valid_symbols[STATEMENT_END];
    if (is_end_valid) {
        lexer->mark_end(lexer);
        if (!iswspace(lexer->lookahead) || !valid_symbols[DESCENDANT_OP]) {
            ${StatementEnd}
        }
    }

    if (valid_symbols[DESCENDANT_OP] && (iswspace(lexer->lookahead) || (is_scss && lexer->lookahead == '/'))) {`).replace(
		Patterns[6],
		`while (iswspace(lexer->lookahead)) {
            skip(lexer);
        }
        if (state->Reading == Selector && lexer->lookahead == '{') {
            state->Reading = Unchecked;
            lexer->result_symbol = LOOKAHEAD_CHANGE;
            return true;
        }
        if (is_end_valid) {
            ${StatementEnd}
        }
        lexer->mark_end(lexer);
        if (lexer->lookahead == '-') {
            IsMark(lexer, valid_symbols[CDC]);
            return true;
        }
        // Sass ではコメントも空白と同じく子孫の結合を表す．CSS では空白の後のコメントだけを越えて読む
        const bool is_comment = lexer->lookahead == '/' && !valid_symbols[ERROR_RECOVERY];
        if (is_comment && ReadGap(state, lexer, is_scss ? ToBreak : BlockOnly) == Slash) return false;
        // 開括弧の前の空白は子孫の結合子に為らず，関数の名前を区切る
        if (lexer->lookahead == '(' && valid_symbols[FUNCTION_GAP]) {
            lexer->result_symbol = FUNCTION_GAP;
            return true;
        }`
	);
	const Finish = /return false;\s*}\s*$/;
	if(!Finish.test(Scanner)) throw new Error("SCSS scanner shape mismatch at scan end");
	Scanner = Scanner.replace(Finish, String.raw`
    // 前の値へ空白を挟まずに続くか（下の開きの照合が空白を飛ばす前に求める）
    const bool is_attached = !iswspace(lexer->lookahead);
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
        return IsUrlContent(lexer, is_scss, true);
    }
    if (valid_symbols[SINGLE_QUOTED_TEXT] || valid_symbols[DOUBLE_QUOTED_TEXT]) {
        const bool is_double = valid_symbols[DOUBLE_QUOTED_TEXT];
        lexer->result_symbol = is_double ? DOUBLE_QUOTED_TEXT : SINGLE_QUOTED_TEXT;
        return IsStringReadSuccessful(lexer, is_double ? '"' : '\'', is_scss, true);
    }
    const bool is_operand_valid = !valid_symbols[SELECTOR_ARGUMENT_END];
    // An+B の数値の直後の n は，符号に密着しても係数の単位として読む
    if (valid_symbols[OPERAND_UNIT] && !is_operand_valid && (lexer->lookahead | 0X20) == 'n') {
        advance(lexer);
        lexer->result_symbol = OPERAND_UNIT;
        return lexer->lookahead == '+' || lexer->lookahead == '-';
    }
    // 百分率の単位は関数名の末尾に為らず，後続の開括弧から次の値が始まる
    if (valid_symbols[OPERAND_UNIT] && is_operand_valid && is_scss && lexer->lookahead == '%') {
        advance(lexer);
        if (lexer->lookahead != '(') return false;
        lexer->mark_end(lexer);
        state->Reading = ValueBoundary;
        lexer->result_symbol = OPERAND_UNIT;
        return true;
    }
    if (valid_symbols[OPERAND_UNIT] && is_operand_valid && iswalpha(lexer->lookahead)) {
        lexer->result_symbol = OPERAND_UNIT;
        return IsOperandUnit(lexer, is_scss);
    }
    if (!is_operand_valid && (lexer->lookahead == '+' || lexer->lookahead == '-')) {
        const bool is_plus = lexer->lookahead == '+';
        lexer->result_symbol = is_plus ? ATTACHED_PLUS : ATTACHED_MINUS;
        if (valid_symbols[lexer->result_symbol]) {
            advance(lexer);
            lexer->mark_end(lexer);
            return IsNumStart(lexer);
        }
    }
    // of の前の係数と偶奇の語は，名前としても読める場合に限り擬似クラスの先読で確定する
    if (state->Reading == Argument && valid_symbols[ANB_UNIT] && !is_operand_valid) {
        while (IsCssSpace(lexer->lookahead)) skip(lexer);
        lexer->result_symbol = ANB_UNIT;
        if (lexer->lookahead == '-') advance(lexer);
        const int32_t first = lexer->lookahead | 0X20;
        return IsWordReadSuccessful(lexer, first == 'e' ? "even" : first == 'o' ? "odd" : "n");
    }
    if (valid_symbols[ANB_UNIT] && !is_operand_valid && (
        lexer->lookahead == '+' || lexer->lookahead == '-' || (lexer->lookahead | 0X20) == 'n'
    )) {
        lexer->result_symbol = ANB_UNIT;
        return IsUnitCoefficient(lexer);
    }
    // 括弧の値の後の正号は，左に空白が在っても加算の演算子である
    if (lexer->lookahead == ')' && is_scss && valid_symbols[VALUE_GAP] && state->Reading != Sum) {
        lexer->mark_end(lexer);
        advance(lexer);
        lexer->result_symbol = LOOKAHEAD_CHANGE;
        while (IsCssSpace(lexer->lookahead)) advance(lexer);
        if (lexer->lookahead != '+') return false;
        advance(lexer);
        if (!IsNumStart(lexer)) return false;
        state->Reading = Sum;
        return true;
    }
    // 剰余の記号の後の符号は，右の被演算子に属する
    const bool is_sign_operator_valid = is_attached && is_operand_valid && is_scss && !valid_symbols[MODULO_OPERAND];
    const bool is_group_plus = (valid_symbols[GROUP_PLUS] && is_scss) || (state->Reading == Sum && valid_symbols[ATTACHED_PLUS]);
    if (is_group_plus) {
        while (IsCssSpace(lexer->lookahead)) skip(lexer);
    }
    if (lexer->lookahead == '+' && (is_group_plus || (valid_symbols[ATTACHED_PLUS] && is_sign_operator_valid))) {
        advance(lexer);
        lexer->mark_end(lexer);
        lexer->result_symbol = valid_symbols[GROUP_PLUS] ? GROUP_PLUS : ATTACHED_PLUS;
        return IsNumStart(lexer);
    }
    const bool is_function_gap = valid_symbols[FUNCTION_GAP] && valid_symbols[CONCAT];
    const bool is_css_word = !is_scss && valid_symbols[COMPONENT_WORD];
    const bool is_divider = is_attached && valid_symbols[CALL_DIVIDER];
    if (is_function_gap || is_css_word || is_divider) {
        bool has_gap = false;
        lexer->mark_end(lexer);
        if (is_css_word || is_function_gap) {
            for (; IsCssSpace(lexer->lookahead); has_gap = true) skip(lexer);
        }
        if (lexer->lookahead == '/') {
            advance(lexer);
            // CSS の斜線は，直後のアスタリスクと対を成す物だけがコメントを始める
            if (!is_scss && lexer->lookahead == '/') {
                lexer->mark_end(lexer);
                if (!IsSlashWord(lexer, is_css_word)) {
                    lexer->result_symbol = CALL_DIVIDER;
                    return is_divider && lexer->lookahead == '*';
                }
                lexer->result_symbol = COMPONENT_WORD;
                return true;
            }
            if (lexer->lookahead != '/' && lexer->lookahead != '*') {
                if (!is_divider) return false;
                lexer->mark_end(lexer);
                lexer->result_symbol = CALL_DIVIDER;
                if (!valid_symbols[AFTER_OPERAND]) {
                    if (IsOperandStart(lexer->lookahead)) return IsDivision(state, lexer);
                    return IsNamedOperand(lexer, is_scss, true);
                }
                // 斜線に続く補間は，前の値と同じ語に属する
                if (lexer->lookahead != '#') return true;
                advance(lexer);
                return lexer->lookahead != '{';
            }
            if (!IsCommentReadSuccessful(lexer)) return false;
            has_gap = true;
            if (!is_function_gap) {
                lexer->result_symbol = VALUE_GAP;
                return valid_symbols[VALUE_GAP] && IsValueGap(state, lexer, true, valid_symbols[RANGE_GAP]);
            }
        }
        // 語の間と，語と開括弧の間に挟まるコメントも，関数の名前を区切る
        if (is_function_gap && has_gap) {
            lexer->result_symbol = FUNCTION_GAP;
            if (ReadGap(state, lexer, ToBreak) == Slash) return false;
            if (lexer->lookahead == '(') return true;
            if (lexer->lookahead == '-') advance(lexer);
            if (!(iswalpha(lexer->lookahead) || lexer->lookahead == '-'${NameChars})) return false;
            while (iswalnum(lexer->lookahead) || lexer->lookahead == '-' || lexer->lookahead == '_' || lexer->lookahead >= 0X80 ||
                   lexer->lookahead == '\\') {
                if (lexer->lookahead != '\\') advance(lexer);
                else if (!IsNameEscapeReadSuccessful(lexer)) return false;
            }
            return lexer->lookahead == '(';
        }
    }
    if (valid_symbols[VALUE_GAP]) {
        lexer->mark_end(lexer);
        bool has_gap = false;
        for (; IsCssSpace(lexer->lookahead); has_gap = true) {
            skip(lexer);
        }
        if (lexer->lookahead == '-' || lexer->lookahead == '<') {
            return IsMark(lexer, valid_symbols[CDC]);
        }
        lexer->result_symbol = VALUE_GAP;
        return IsValueGap(state, lexer, has_gap, valid_symbols[RANGE_GAP]);
    }
    if (valid_symbols[EMPTY_VALUE]) {
        lexer->mark_end(lexer);
        while (IsCssSpace(lexer->lookahead)) {
            skip(lexer);
        }
        if (lexer->lookahead == ',' || lexer->lookahead == ';' || lexer->lookahead == '}') {
            lexer->result_symbol = EMPTY_VALUE;
            return true;
        }
    }
    if (valid_symbols[CUSTOM_RAW_VALUE]) {
        while (IsCssSpace(lexer->lookahead)) {
            skip(lexer);
        }
        bool has_slashes = false;
        lexer->result_symbol = CUSTOM_RAW_VALUE;
        return IsCustomValue(lexer, is_scss, true, &has_slashes);
    }
    if (valid_symbols[CUSTOM_TEXT]) {
        while (IsCssSpace(lexer->lookahead)) {
            skip(lexer);
        }
        lexer->result_symbol = CUSTOM_TEXT;
        return IsCustomValue(lexer, is_scss, true, NULL);
    }
    const bool is_minus_valid = valid_symbols[ATTACHED_MINUS] && is_sign_operator_valid;
    const bool is_text_valid = valid_symbols[INTERPOLATED_TEXT] && is_scss;
    const bool is_front_matter_valid = valid_symbols[FRONT_MATTER_START] && is_attached;
    if (valid_symbols[INTERPOLATED_NAME_PREFIX] || valid_symbols[URL_FUNCTION_NAME] || valid_symbols[SELECTOR_FUNCTION_NAME] ||
        valid_symbols[SUPPORTS_FUNCTION_NAME] || valid_symbols[MAP_KEY_IDENTIFIER] || valid_symbols[CUSTOM_PROPERTY_NAME] ||
        valid_symbols[RANGE_NAME] || is_minus_valid || is_text_valid || valid_symbols[HASH_TEXT] ||
        valid_symbols[AT_IMPORTANT_TEXT] || is_front_matter_valid || valid_symbols[NTH_NAME]) {
        return IsNameToken(state, lexer, is_scss, valid_symbols, is_minus_valid, is_text_valid, is_front_matter_valid);
    }
    while (IsCssSpace(lexer->lookahead)) {
        skip(lexer);
    }
    return IsMark(lexer, valid_symbols[CDC]);
}

/**
 * 外部トークンの読取と先読の結果の引継
 * 先読のバイト数 L に対して O(L)
 * @param Payload 言語と先読の状態
 * @param Lexer トークンの先頭を指すスキャナー
 * @param ValidSymbols 読める外部トークンの集合
 * @return 外部トークン又は状態の変更を返す時に true
 */
bool tree_sitter_scss_external_scanner_scan(void *Payload, TSLexer *Lexer, const bool *ValidSymbols) {
	ScannerState *const State = Payload;
	// 外部トークンの読取
	const enum Lookahead Previous = State->Reading;
	if(Scan(State, Lexer, ValidSymbols)) {
		if(Lexer->result_symbol == NTH_NAME) State->Reading = Argument;
		else if(State->Reading == Argument || State->Reading == Gap || Previous == Sum) State->Reading = Unchecked;
		// 読取の成功の返戻
		return true;
	}
	// 同じ間隙の中ではコメントを内部のスキャナーへ渡す
	if(Previous == Gap || State->Reading != Gap) return false;
	// 通常のトークンを返さない場合も，間隙の先頭で１度だけ判定を保存する
	Lexer->result_symbol = LOOKAHEAD_CHANGE;
	// 状態の変更の返戻
	return true;
}

/**
 * 補間を読まない CSS のスキャナーの初期化
 * O(1)
 * @return CSS の未判定の状態
 */
static void *CreateCssScanner(void) {
	ScannerState *const State = tree_sitter_scss_external_scanner_create();
	State->IsCss = true;
	// 状態の番地の返戻
	return State;
}

const TSLanguage *tree_sitter_scss(void); // SCSS の文法の取得関数

/**
 * 構文表を共有し，補間を読まないスキャナーを使う CSS の文法を得る
 * O(1)
 * @return CSS の文法（最初の呼出が終わる迄，他の呼出を重ねない）
 */
const TSLanguage *tree_sitter_css(void) {
	static TSLanguage Language;
	Language = *tree_sitter_scss();
	Language.external_scanner.create = CreateCssScanner;
	// 静的な文法の返戻
	return &Language;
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
			{type: "STRING", value: "{"},
			{type: "REPEAT", content: {type: "SYMBOL", name: "_block_item"}},
			{type: "CHOICE", members: [{type: "ALIAS", content: {type: "SYMBOL", name: "last_declaration"}}, {type: "BLANK"}]},
			{type: "STRING", value: "}"}
		]
	},
	"grammar.rules.block"
);

AssertGrammarShape(
	Grammar.rules.stylesheet,
	{type: "REPEAT", content: {type: "SYMBOL", name: "_top_level_item"}},
	"grammar.rules.stylesheet"
);

Grammar.rules.block.members[2].members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_last_content_statement"}, named: true, value: "postcss_statement"}
);

const FinalTopLevel = {type: "CHOICE", members: structuredClone(Grammar.rules.block.members[2].members)};

// クラスの名前に括弧が続く呼出も，本体の末尾では `;` を省ける (`.a(1)}`)
Grammar.rules.block.members[2].members.push(
	{type: "ALIAS", content: {type: "SYMBOL", name: "_last_stray_call"}, named: true, value: "postcss_statement"}
);

// CSS Syntax の CDO と CDC は，最上位だけで，規則と並ぶ単独の名前付のノードとして読む（他の位置では，スキャナーが返すトークンを何処も受理せず，エラーと為る）
Grammar.rules.stylesheet.content = {
	type: "CHOICE",
	members: [
		Grammar.rules.stylesheet.content,
		{type: "ALIAS", content: {type: "STRING", value: "<!--"}, named: true, value: "cdo"},
		{type: "ALIAS", content: {type: "STRING", value: "-->"}, named: true, value: "cdc"}
	]
};

// カスタムプロパティーの宣言の値も任意のトークンの列である為，式として読めない値は，条件の値と同じく字の儘の列として読む (`--a: > -2;`)
Grammar.rules._custom_declaration = {
	type: "PREC_DYNAMIC",
	value: -1000,
	content: {type: "SEQ", members: [CustomName("_custom_text_name", "property_name"), {type: "STRING", value: ":"}, CustomValue]}
};

// 値の中の２つの斜線はコメントを始めない為，其れを持つ値は，区切迄を１つの字の儘のテキストとして読む (`--a: b//c;`)
Grammar.rules._custom_raw_declaration = {
	type: "SEQ",
	members:
	[CustomName("_custom_raw_name", "property_name"), {type: "STRING", value: ":"}, CustomName("_custom_raw_value", "plain_value")]
};

for(const Name of ["_custom_declaration", "_custom_raw_declaration"]) {
	Grammar.rules.declaration.members.push({type: "SEQ", members: [{type: "SYMBOL", name: Name}, {type: "STRING", value: ";"}]});
	Grammar.rules.last_declaration.members.push({type: "SYMBOL", name: Name});
}

// ファイルの先頭のフロントマター（`---` の行から，次の `---` か `...` の行迄）は CSS と Sass の文法に無い為，欠落を１つ持つ独自の種別の構文として回復し，文・規則・宣言と分ける
// 欠落は終わりの区切の前（変数・アット規則が続く始まりの区切では，２字目の後）に置き，後に続く字に依らず補える様にする
Grammar.rules._front_matter_text = {
	type: "SEQ",
	members: [
		{type: "ALIAS", content: {type: "SYMBOL", name: "_front_matter_start"}, named: true, value: "plain_value"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_front_matter_gap"}, named: false, value: "@charset"}
	]
};

Grammar.rules.front_matter = {
	type: "SEQ",
	members: [
		{type: "SYMBOL", name: "_front_matter_text"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_front_matter_end"}, named: true, value: "plain_value"}
	]
};

Grammar.rules.stylesheet = {
	type: "SEQ",
	members:
	[{type: "CHOICE", members: [{type: "SYMBOL", name: "front_matter"}, {type: "BLANK"}]}, Grammar.rules.stylesheet, FinalTopLevel]
};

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
			{type: "CHOICE", members: [{type: "SYMBOL", name: "block"}, {type: "STRING", value: ";"}]} :
			Name === "at_rule" ?
			{type: "CHOICE", members: [{type: "STRING", value: ";"}, {type: "SYMBOL", name: "block"}]} :
			{type: "STRING", value: ";"},
			`grammar.rules.${Name}.terminator`
		);
	}
	const LastName = "_last_" + Name;
	const Alias = {type: "ALIAS", content: {type: "SYMBOL", name: LastName}, named: true, value: Name};
	// セレクターで終わる文の後に閉波括弧を直接に受理すると，本体の中の全てのセレクターの直後が閉波括弧を受理する状態に為る
	// 其の状態は構文エラーからの回復で本体の状態より先に選ばれ，本体の閉じを失う為，文の終わりを別のトークンで読む
	if(Name === "extend_statement") Last.members.push({type: "SYMBOL", name: "_statement_end"});
	// 元の優先順位の差を保ち，末尾の文を同じノードへ読む
	Grammar.rules[LastName] = {type: "PREC", value: (Last.type === "PREC" ? Last.value : 0) + 1, content: Last};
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
		{type: "STRING", value: "!"},
		{
			type: "ALIAS",
			content:
			{type: "TOKEN", content: {type: "PREC", value: 1, content: {type: "PATTERN", value: "[iI][mM][pP][oO][rR][tT][aA][nN][tT]"}}},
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
			{type: "SYMBOL", name: "important"},
			{type: "ALIAS", content: {type: "SYMBOL", name: "_spaced_important"}, named: true, value: "important"}
		]
	}
);

Grammar.rules =
JSON.parse(JSON.stringify(Grammar.rules).replaceAll(JSON.stringify({type: "SYMBOL", name: "important"}), SpacedImportant));

// `@include` の本体が受け取る仮引数の節 (`using ($a)`) は，本体を伴う時だけ読む
Grammar.rules.content_parameters =
{type: "SEQ", members: [{type: "STRING", value: "using"}, {type: "SYMBOL", name: "parameters"}]};

Grammar.rules.include_statement.members[3].members.push(
	{type: "SEQ", members: [{type: "SYMBOL", name: "content_parameters"}, {type: "SYMBOL", name: "block"}]}
);

// 補間を含むキーフレームの名前 (`@keyframes #{$name}`)・文字列の名前 (`@keyframes "alpha"`) と，キーフレームの並びの中のアット規則・ミックスインの読込 (`@content;`)
AssertGrammarShape(
	Grammar.rules.keyframes_statement,
	{
		type: "SEQ",
		members: [
			{type: "CHOICE"},
			{type: "ALIAS", content: {type: "SYMBOL", name: "identifier"}, named: true, value: "keyframes_name"},
			{type: "SYMBOL", name: "keyframe_block_list"}
		]
	},
	"grammar.rules.keyframes_statement"
);

AssertGrammarShape(
	Grammar.rules.keyframe_block_list,
	{
		type: "SEQ",
		members: [
			{type: "STRING", value: "{"},
			{type: "REPEAT", content: {type: "SYMBOL", name: "keyframe_block"}},
			{type: "STRING", value: "}"}
		]
	},
	"grammar.rules.keyframe_block_list"
);

Grammar.rules.keyframes_statement.members[1] = {
	type: "CHOICE",
	members: [
		Grammar.rules.keyframes_statement.members[1],
		{type: "ALIAS", content: {type: "SYMBOL", name: "_concatenated_identifier"}, named: true, value: "keyframes_name"},
		{type: "SYMBOL", name: "string_value"}
	]
};

AssertGrammarShape(
	Grammar.rules.keyframes_statement.members[0].members[1],
	{type: "ALIAS", content: {type: "PATTERN", value: "@[-a-z]+keyframes"}, named: true, value: "at_keyword"},
	"grammar.rules.keyframes_statement.vendor"
);

// 名前の後に続く前置部は，他のアット規則と同じ成分値の列として読む
Grammar.rules.keyframes_statement.members.splice(2, 0, {type: "REPEAT", content: {type: "SYMBOL", name: "_at_component"}});
Grammar.rules.keyframes_statement.members[0].members[1].content.value = "@[-a-zA-Z]+" + AnyCase("keyframes");

Grammar.rules.keyframe_block_list.members[1].content = {
	type: "CHOICE",
	members: [
		{type: "ALIAS", content: {type: "SYMBOL", name: "_word_keyframe_block"}, named: true, value: "keyframe_block"},
		{type: "SYMBOL", name: "_block_item"}
	]
};

// 読込の本体だけで，語の後に百分率を含む位置の並びを許す
const IncludeBody = Grammar.rules.include_statement.members[3].members;
const IncludeBlock = {type: "ALIAS", content: {type: "SYMBOL", name: "_include_block"}, named: true, value: "block"};

Grammar.rules._include_block = structuredClone(Grammar.rules.block);

Grammar.rules._include_block.members[1].content = {
	type: "CHOICE",
	members: [
		{type: "SYMBOL", name: "_block_item"},
		{type: "ALIAS", content: {type: "SYMBOL", name: "_mixed_keyframe_block"}, named: true, value: "keyframe_block"}
	]
};

IncludeBody[0] = IncludeBlock;
IncludeBody.at(-1).members[1] = IncludeBlock;

// CSS のアット規則の名前と，節の語も大文字・小文字を区別しない
// Sass のアット規則の名前と `!default`・`!global` は小文字に限り，条件の語と同じ綴りの Sass の演算子も小文字の時だけ演算子である
const {at_keyword: AtKeyword, ...NamedRules} = JSON.parse(
	JSON.stringify(Grammar.rules),
	(_, Node) => Node?.type === "STRING" && !QueryWords.includes(Node.value) &&
	/^@(?:function|import|keyframes|media|namespace|scope|supports)$|^!optional$|^[a-z]+$/.test(Node.value) ?
	AnyCaseWord(Node.value) :
	Node
);

// 同じ長さに合う正規表現は先の規則の物が読む為，任意の名前のアット規則を末尾に置く
Grammar.rules = {...NamedRules, at_keyword: AtKeyword};

// 値の並びより強く前置式より弱い左結合の演算を，等価・関係・加減・乗除の優先順位に分ける
const Precedence = [["!=", "=="], ["<", "<=", ">", ">="], ["+", "-"], ["%", "*", "/"]];

for(const Name of ["_key_binary", "binary_expression"]) {
	const [Left, Operators, Right] = Grammar.rules[Name].content.members;
	const Groups = Precedence.map(() => []);
	for(const Operator of Operators.members) {
		const Sign = Operator.value ?? Operator.members[0].value;
		const Index = Precedence.findIndex(Signs => Signs.includes(Sign));
		if(Index < 0) throw new Error(`SCSS grammar shape mismatch at ${Name}: ${Sign}`);
		Groups[Index].push(Operator);
	}
	Grammar.rules[Name] = {
		type: "CHOICE",
		members: Groups.map(
			(Choices, Index) =>
			({type: "PREC_LEFT", value: Index + 1, content: {type: "SEQ", members: [Left, {type: "CHOICE", members: Choices}, Right]}})
		)
	};
}

// 検査を終えた文法とスキャナーの出力
FileSystem.mkdirSync(Output, {recursive: true});
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
