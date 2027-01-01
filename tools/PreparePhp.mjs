import {AssertGrammarShape, ReadSharedScanner} from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法とスキャナーの入力・生成先
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "UTF-8"));
// 代替構文の本体はコロンと文の並びを合わせて１つのブロックとする
const ForBody = Grammar.rules.for_statement.members.at(-1).members.at(-1).members;

AssertGrammarShape(
	ForBody.slice(0, 2),
	[
		{type: "STRING", value: ":"},
		{type: "FIELD", name: "body", content: {type: "REPEAT", content: {type: "SYMBOL", name: "statement"}}}
	],
	"grammar.rules.for_statement.body"
);

ForBody.splice(0, 2, {type: "FIELD", name: "body", content: {type: "SYMBOL", name: "colon_block"}});

// グループの末尾の区切記号は修飾名の外に在り，単独の名前にも続く
const GroupPrefix = Grammar.rules._namespace_use_group.members[2];

AssertGrammarShape(
	GroupPrefix,
	{type: "ALIAS", named: true, value: "namespace_name", content: {type: "SYMBOL", name: "_qualified_namespace_name"}},
	"grammar.rules._namespace_use_group.members[2]"
);

Grammar.rules._group_prefix = {type: "SYMBOL", name: "name"};
GroupPrefix.content = {type: "CHOICE", members: [GroupPrefix.content, {type: "SYMBOL", name: "_group_prefix"}]};

// 添字の並びの形が変われば，生成前に拒否する
const SubscriptShape = {
	type: "SEQ",
	members: [
		{type: "STRING", value: "["},
		{type: "CHOICE", members: [{type: "SYMBOL", name: "expression"}, {type: "BLANK"}]},
		{type: "STRING", value: "]"}
	]
};

AssertGrammarShape(
	Grammar.rules._dereferencable_subscript_expression,
	{type: "SEQ", members: [{type: "SYMBOL", name: "_dereferencable_expression"}, SubscriptShape]},
	"grammar.rules._dereferencable_subscript_expression"
);

AssertGrammarShape(Grammar.rules._variable, {type: "CHOICE"}, "grammar.rules._variable");

// PHP 7 迄の変数の波括弧の添字（`$s{0}`, `$this->buffer{$i}` 等）を，角括弧の添字と同じ `subscript_expression` の子として読む
// 選択を加える為，角括弧の添字の木は変わらない
// 文字列・配列・定数・括弧の式の後の `{` は PHP 8.4 の初期値の後の `property_hook_list` と同じ綴りに為る為，変数の後だけに限る
Grammar.rules._dereferencable_subscript_expression = {
	type: "CHOICE",
	members: [
		Grammar.rules._dereferencable_subscript_expression,
		{
			type: "SEQ",
			members: [
				{type: "SYMBOL", name: "_variable"},
				{
					type: "PREC_DYNAMIC",
					value: -1,
					content:
					{type: "SEQ", members: [{type: "STRING", value: "{"}, {type: "SYMBOL", name: "expression"}, {type: "STRING", value: "}"}]}
				}
			]
		}
	]
};

// 昇格する仮引数の初期値の後の `{` は，`property_hook_list` と両方を試し，両方が読める時は元の読みを採る
Grammar.conflicts.push(
	["_dereferencable_subscript_expression", "by_ref"],
	["primary_expression", "_dereferencable_subscript_expression"]
);

// `print`・`yield`・`yield from` は `and`・`or`・`xor` より強く結合する為，項を `and` と同じ優先順位の左結合で終える
// `yield` の項に続く `=>` は，外側の配列の要素でなく其の `yield` のキーと値を分ける為，更に強く結ぶ
const LogicalAnd =
Grammar.rules.binary_expression.members.find(Rule => Rule.content.members[1].content.content?.value === "and");

const YieldForms = Grammar.rules.yield_expression.content.members;
const YieldElement = {type: "SYMBOL", name: "array_element_initializer"};

AssertGrammarShape(LogicalAnd, {type: "PREC_LEFT", value: 3}, "grammar.rules.binary_expression.and");

AssertGrammarShape(
	Grammar.rules.print_intrinsic,
	{type: "SEQ", members: [{type: "ALIAS", value: "print"}, {type: "SYMBOL", name: "expression"}]},
	"grammar.rules.print_intrinsic"
);

AssertGrammarShape(
	YieldForms,
	[
		{type: "SEQ", members: [{type: "ALIAS", value: "yield"}, {type: "CHOICE", members: [YieldElement, {type: "BLANK"}]}]},
		{type: "SEQ", members: [{type: "ALIAS", value: "yield from"}, {type: "SYMBOL", name: "expression"}]}
	],
	"grammar.rules.yield_expression"
);

AssertGrammarShape(
	Grammar.rules.array_element_initializer,
	{
		type: "PREC_RIGHT",
		value: 0,
		content: {
			type: "CHOICE",
			members: [
				{type: "CHOICE"},
				{type: "SEQ", members: [{type: "SYMBOL", name: "expression"}, {type: "STRING", value: "=>"}, {type: "CHOICE"}]},
				{type: "SYMBOL", name: "variadic_unpacking"}
			]
		}
	},
	"grammar.rules.array_element_initializer"
);

const EndBeforeAnd = Rule => ({type: "PREC_LEFT", value: LogicalAnd.value, content: Rule});
const [ElementValue, ElementPair, ...ElementRest] = Grammar.rules.array_element_initializer.content.members;

Grammar.rules.print_intrinsic = EndBeforeAnd(Grammar.rules.print_intrinsic);

Grammar.rules._yield_element = {
	type: "CHOICE",
	members: [EndBeforeAnd(ElementValue), {type: "PREC_LEFT", value: LogicalAnd.value + 1, content: ElementPair}, ...ElementRest]
};

YieldForms[0].members[1].members[0] =
{type: "ALIAS", content: {type: "SYMBOL", name: "_yield_element"}, named: true, value: YieldElement.name};

// `yield` と `from` の間には，任意の空白と，コメントを置ける（１つのトークンで表せない為，予約語の一覧から外す）
for(const [Name, Words] of Object.entries(Grammar.reserved)) {
	Grammar.reserved[Name] = Words.filter(Word => Word.value !== "yield from");
}

YieldForms[1].members[0].content = {
	type: "SEQ",
	members:
	[YieldForms[0].members[0], {type: "ALIAS", content: {type: "PATTERN", value: "from", flags: "i"}, named: false, value: "from"}]
};

YieldForms[1] = EndBeforeAnd(YieldForms[1]);

// ヒアドキュメントの本文の行は，終わりの語の前のコメントとも読める為（`# alpha`, `// alpha` 等），続きの行の数だけ本文の読みを優先する
const HeredocLines = Grammar.rules.heredoc_body.members[1];

AssertGrammarShape(
	HeredocLines,
	{
		type: "REPEAT1",
		content: {
			type: "PREC_RIGHT",
			value: 0,
			content: {
				type: "SEQ",
				members:
				[{type: "REPEAT", content: {type: "SYMBOL", name: "_new_line"}}, {type: "SYMBOL", name: "_interpolated_string_body_heredoc"}]
			}
		}
	},
	"grammar.rules.heredoc_body.members[1]"
);

HeredocLines.content = {type: "PREC_DYNAMIC", value: 1, content: HeredocLines.content};
AssertGrammarShape(Grammar.rules.php_tag, {type: "PATTERN", value: "<\\?([pP][hH][pP]|=)?"}, "grammar.rules.php_tag");

AssertGrammarShape(
	Grammar.rules.expression_statement,
	{type: "SEQ", members: [{type: "SYMBOL", name: "expression"}, {type: "SYMBOL", name: "_semicolon"}]},
	"grammar.rules.expression_statement"
);

AssertGrammarShape(
	Grammar.rules.exit_statement,
	{
		type: "SEQ",
		members: [
			{type: "ALIAS", named: false, value: "exit", content: {type: "PATTERN", value: "exit", flags: "i"}},
			{type: "CHOICE", members: [{type: "SEQ"}, {type: "BLANK"}]},
			{type: "SYMBOL", name: "_semicolon"}
		]
	},
	"grammar.rules.exit_statement"
);

// 出力の開始タグ `<?=` は `echo` と同じ文を始める為，直後の文だけに式の並び (`<?= $x, $y ?>`) を読む
// 地の文の区切は文法の何処にも現れる為，外部スキャナーがタグの種類を次の文の始まり迄覚える
const OutputStart = {type: "SYMBOL", name: "_output_start"};

Grammar.rules.php_tag = {
	type: "CHOICE",
	members: [
		{type: "SEQ", members: [{type: "PATTERN", value: "<\\?"}, {type: "SYMBOL", name: "_short_tag_end"}]},
		{type: "SEQ", members: [{type: "PATTERN", value: "<\\?[pP][hH][pP]"}, {type: "SYMBOL", name: "_php_tag_end"}]},
		{type: "SEQ", members: [{type: "PATTERN", value: "<\\?="}, {type: "SYMBOL", name: "_output_tag_end"}]}
	]
};

Grammar.rules.expression_statement = {
	type: "CHOICE",
	members: [
		Grammar.rules.expression_statement,
		{type: "SEQ", members: [OutputStart, {type: "SYMBOL", name: "_expressions"}, {type: "SYMBOL", name: "_semicolon"}]}
	]
};

Grammar.rules.exit_statement.members.unshift({type: "CHOICE", members: [OutputStart, {type: "BLANK"}]});

// 名前付の実引数と分割代入の両方を読める位置では，分割代入の開始トークンも名前の選択肢に含める (`alpha(list: 1)`)
AssertGrammarShape(
	Grammar.rules._argument_name,
	{
		type: "SEQ",
		members: [
			{type: "FIELD", name: "name", content: {type: "ALIAS", named: true, value: "name", content: {type: "CHOICE"}}},
			{type: "STRING", value: ":"}
		]
	},
	"grammar.rules._argument_name"
);

const [ListKeyword] = Grammar.rules._list_destructing.members;

AssertGrammarShape(
	ListKeyword,
	{type: "ALIAS", named: false, value: "list", content: {type: "PATTERN", value: "list", flags: "i"}},
	"grammar.rules._list_destructing.members[0]"
);

Grammar.rules._argument_name.members[0].content.content.members.push(ListKeyword.content);

// メソッドの名前は名前付実引数と同じく予約語も許す
// 参照を返す宣言でも語のトークンを名前として読む
const MethodName = Grammar.rules.method_declaration.members[4];

AssertGrammarShape(
	MethodName,
	{type: "FIELD", name: "name", content: {type: "RESERVED", content: {type: "SYMBOL", name: "name"}}},
	"grammar.rules.method_declaration.members[4]"
);

// 名前へ替える語を２つの規則に置くと，エラーの中の語も名前と読む為，１つの規則を共有する
// 修飾子の綴りだけを分け，修飾子を読む位置でも残りの綴りを共有する
const WordName = Grammar.rules._argument_name.members[0].content;
const IsModifierWord = ({value}) => /^(?:abstract|final|private|protected|public|readonly|static)$/.test(value);

Grammar.rules._plain_word_name =
{...WordName, content: {type: "CHOICE", members: WordName.content.members.filter(Member => !IsModifierWord(Member))}};

Grammar.rules._modifier_word_name =
{...WordName, content: {type: "CHOICE", members: WordName.content.members.filter(IsModifierWord)}};

Grammar.rules._word_name =
{type: "CHOICE", members: [{type: "SYMBOL", name: "_plain_word_name"}, {type: "SYMBOL", name: "_modifier_word_name"}]};

MethodName.content = Grammar.rules._argument_name.members[0].content = {type: "SYMBOL", name: "_word_name"};

// クラスの定数の名前では，型の綴りでもある `static` も名前に読む
AssertGrammarShape(
	Grammar.rules._class_const_element.members[0],
	{type: "CHOICE", members: [{type: "RESERVED", content: {type: "SYMBOL", name: "name"}}, {type: "ALIAS"}, {type: "ALIAS"}]},
	"grammar.rules._class_const_element.members[0]"
);

Grammar.rules._class_const_element.members[0].members.push({type: "SYMBOL", name: "_modifier_word_name"});

// トレイトのメソッドの別名も予約語を許し，修飾子の綴りは，修飾子の後だけで別名に読む
const [AliasedName,, TraitAlias] = Grammar.rules.use_as_clause.members;

AssertGrammarShape(
	Grammar.rules.use_as_clause,
	{
		type: "SEQ",
		members: [
			{type: "CHOICE", members: [{type: "SYMBOL", name: "class_constant_access_expression"}, {type: "SYMBOL", name: "name"}]},
			{type: "ALIAS", value: "as"},
			{
				type: "CHOICE",
				members: [
					{type: "SEQ", members: [{type: "CHOICE", members: [{}, {type: "BLANK"}]}, {type: "SYMBOL", name: "name"}]},
					{type: "SEQ", members: [{}, {type: "CHOICE", members: [{type: "SYMBOL", name: "name"}, {type: "BLANK"}]}]}
				]
			}
		]
	},
	"grammar.rules.use_as_clause"
);

AliasedName.members[1] = {type: "SYMBOL", name: "_word_name"};
TraitAlias.members[0] = {type: "SYMBOL", name: "_plain_word_name"};
TraitAlias.members[1].members[1].members[0] = {type: "SYMBOL", name: "_word_name"};

// 関数の宣言では `readonly` は修飾子でなく関数名に為る
const FunctionName = Grammar.rules.function_definition.members[3];

AssertGrammarShape(
	FunctionName,
	{type: "FIELD", name: "name", content: {type: "SYMBOL", name: "name"}},
	"grammar.rules.function_definition.members[3]"
);

FunctionName.content = {
	type: "ALIAS",
	named: true,
	value: "name",
	content: {type: "CHOICE", members: [FunctionName.content, Grammar.rules.readonly_modifier.content]}
};

// 呼出の対象でも同じ綴りを関数名に読む
const CalledName = Grammar.rules.function_call_expression.content.members[0];

AssertGrammarShape(
	CalledName,
	{type: "FIELD", name: "function", content: {type: "CHOICE", members: [{type: "SYMBOL", name: "_name"}, {}]}},
	"grammar.rules.function_call_expression.content.members[0]"
);

CalledName.content.members.push({type: "ALIAS", named: true, value: "name", content: Grammar.rules.readonly_modifier.content});

// 型の名前の綴りは，宣言する名前にだけ使えない（PHP の `zend_is_reserved_class_name`）為，参照する名前では予約語から外す
for(const [Name, Idx] of [["_name", 2], ["named_type", 1]]) {
	const Members = Grammar.rules[Name].members;
	AssertGrammarShape(
		Members[Idx],
		{type: "RESERVED", content: {type: "SYMBOL", name: "name"}, context_name: "classes"},
		"grammar.rules." + Name
	);
	Members[Idx] = Members[Idx].content;
}

// 式の先頭ではキャストの型の語を切出すので，定数の名前に加えて，関数の名前と `::` の前の名前にも置く
const CastNames = Grammar.rules.primary_expression.members.find(({type}) => type === "PREC");
const CastClassNames = Grammar.rules._name.members[1];

AssertGrammarShape(CastNames, {type: "PREC", content: {type: "ALIAS", value: "name"}}, "grammar.rules.primary_expression");
AssertGrammarShape(CastClassNames, {type: "ALIAS", value: "name", content: {type: "CHOICE"}}, "grammar.rules._name.members[1]");

// 定数と同じ綴りも，呼出やスコープの限定では参照する名前に読む
CastClassNames.content =
{type: "CHOICE", members: [CastNames.content.content, {type: "SYMBOL", name: "boolean"}, {type: "SYMBOL", name: "null"}]};

// 相対スコープの語を関数名に使う場合は，実引数の名前と同じ綴りを許す
const ScopeName = Grammar.rules.argument.members[2].members[0];

AssertGrammarShape(ScopeName, {type: "ALIAS", named: true, value: "name", content: {type: "CHOICE"}}, "argument.scope");
CalledName.content.members.push(ScopeName);

// 開始タグ `<?php` は直後に空白・改行又は入力の終わりを要する為，外部スキャナーが其の字を消費せずに確かめる（`<?phpnew` は入力のエラー）
// `?>` の前の `?` の数の偶奇は，行コメントの正規表現では数えれない為，偶数個の `?` に続く `>` で終わる物を外部スキャナーで読む
// 地の文は同じ綴りの行を持ち得る為，外部スキャナーは地の文の始まり得ない所だけで読む
Grammar.externals.push(
	{type: "SYMBOL", name: "_output_tag_end"},
	OutputStart,
	{type: "SYMBOL", name: "_php_tag_end"},
	{type: "SYMBOL", name: "_short_tag_end"},
	{type: "SYMBOL", name: "comment"},
	{type: "SYMBOL", name: "_text_head"}
);

AssertGrammarShape(Grammar.rules.text, {type: "REPEAT1", content: {type: "CHOICE"}}, "grammar.rules.text");
// 地の文の始まり得る所にはコメントも終了タグも無い為，`/`，`?` で始まる地の文を，同じ綴りのコメントと終了タグより先に外部スキャナーで読む (`// <?php alpha(); ?>`, `?><?php alpha(); ?>`)
Grammar.rules.text.content.members.unshift({type: "SYMBOL", name: "_text_head"});

AssertGrammarShape(
	Grammar.rules.comment,
	{
		type: "TOKEN",
		content: {
			type: "CHOICE",
			members: [
				{
					type: "SEQ",
					members: [
						{type: "CHOICE", members: [{type: "STRING", value: "//"}, {type: "PATTERN", value: "#[^?\\[?\\r?\\n]"}]},
						{type: "REPEAT", content: {type: "PATTERN", value: "[^?\\r?\\n]|\\?[^>\\r\\n]"}},
						{type: "CHOICE", members: [{type: "PATTERN", value: "\\?\\r?\\n"}, {type: "BLANK"}]}
					]
				},
				{type: "STRING", value: "#"},
				{type: "SEQ"}
			]
		}
	},
	"grammar.rules.comment"
);

// `#` の行コメントを終えるのは改行と閉じタグ `?>` で，直後の疑問符だけでは終わらない（`#[` は属性）
const [LineComment, HashOnly] = Grammar.rules.comment.content.members;

LineComment.members[0].members[1].value = "#([^?\\[\\r\\n]|\\?[^>\\r\\n])";
Object.assign(HashOnly, {type: "PATTERN", value: "#(\\?\\r?\\n)?"});

// 共用ヘッダーを生成先へ取り込み，コピーしたスキャナーの相対パスに依存させない
const NameScan =
"    if (valid_symbols[QUALIFIED_NAME_PREFIX] || valid_symbols[RELATIVE_NAME_PREFIX] || valid_symbols[STRING_VARNAME]) {\n";

// 行コメントは末尾迄先に読む為，名前の走査の後に置く
const CommentTail = "    if (!scan_whitespace(lexer)) {\n";

const Scanner = ReadSharedScanner(
	Src,
	[
		[
			"used to indicate error recovery mode\n",
			"used to indicate error recovery mode\n    OUTPUT_TAG_END,\n    OUTPUT_START,\n    PHP_TAG_END,\n    SHORT_TAG_END,\n    COMMENT,\n    TEXT_HEAD,\n"
		],
		["    Array(Heredoc) heredocs;\n", "    Array(Heredoc) heredocs;\n    bool IsOutput; // 直前の開始タグが出力の開始タグで，其の文を未だ読んで居ないか\n"],
		[
			"    buffer[size++] = (char)scanner->heredocs.size;\n",
			"    buffer[size++] = (char)scanner->IsOutput;\n    buffer[size++] = (char)scanner->heredocs.size;\n"
		],
		["    array_clear(&scanner->heredocs);\n", "    array_clear(&scanner->heredocs);\n    scanner->IsOutput = false;\n"],
		[
			"    uint8_t open_heredoc_count = buffer[size++];\n",
			"    scanner->IsOutput = buffer[size++];\n    uint8_t open_heredoc_count = buffer[size++];\n"
		],
		["static inline bool is_valid_name_char(TSLexer *lexer) {\n", `// 行コメントの残りを読み，偶数個の \`?\` に続く \`>\` で終わる物なら，最後の \`?\` の前を終わりとする
static inline bool scan_tagged_comment(TSLexer *lexer, bool *is_marked) {
    unsigned count = 0;
    while (!lexer->eof(lexer) && lexer->lookahead != '\\n' && lexer->lookahead != '\\r') {
        if (count > 0 && lexer->lookahead == '>') {
            return count % 2 == 0;
        }
        if (lexer->lookahead != '?') {
            count = 0;
        } else if (++count > 1) {
            lexer->mark_end(lexer);
            *is_marked = true;
        }
        advance(lexer);
    }
    return false;
}

static inline bool is_valid_name_char(TSLexer *lexer) {
`],
		[NameScan, `    if (valid_symbols[TEXT_HEAD]) {
        while (is_php_whitespace(lexer->lookahead)) {
            skip(lexer);
        }
        if (lexer->lookahead == '/' || lexer->lookahead == '?') {
            lexer->result_symbol = TEXT_HEAD;
            while (!lexer->eof(lexer) && lexer->lookahead != '<') {
                advance(lexer);
            }
            lexer->mark_end(lexer);
            return true;
        }
    }

    if (valid_symbols[OUTPUT_TAG_END]) {
        lexer->result_symbol = OUTPUT_TAG_END;
        scanner->IsOutput = true;
        return true;
    }

    if (valid_symbols[SHORT_TAG_END]) {
        lexer->result_symbol = SHORT_TAG_END;
        return true;
    }

    if (valid_symbols[PHP_TAG_END]) {
        lexer->result_symbol = PHP_TAG_END;
        return lexer->eof(lexer) || lexer->lookahead == ' ' || lexer->lookahead == '\\t' || lexer->lookahead == '\\n' ||
               lexer->lookahead == '\\r';
    }

    // 式の前のコメントは文の外に置く為，タグの種類を覚えた儘にする
    if (valid_symbols[OUTPUT_START] && scanner->IsOutput) {
        lexer->result_symbol = OUTPUT_START;
        while (is_php_whitespace(lexer->lookahead)) {
            skip(lexer);
        }
        lexer->mark_end(lexer);
        if (lexer->lookahead == '/') {
            return false;
        }
        if (lexer->lookahead == '#') {
            advance(lexer);
            if (lexer->lookahead != '[') {
                return false;
            }
        }
        scanner->IsOutput = false;
        return true;
    }

${NameScan}`],
		[CommentTail, `    // 地の文の始まり得る所には，コメントが無い
    if (valid_symbols[COMMENT] && !valid_symbols[TEXT_HEAD]) {
        while (is_php_whitespace(lexer->lookahead)) {
            skip(lexer);
        }
        bool is_hash = lexer->lookahead == '#';
        if (is_hash || lexer->lookahead == '/') {
            advance(lexer);
            if (is_hash ? lexer->lookahead == '[' : lexer->lookahead != '/') {
                return false;
            }
            bool is_marked = false;
            if (scan_tagged_comment(lexer, &is_marked)) {
                lexer->result_symbol = COMMENT;
                return true;
            }
            // 終わりの位置を進めた後は，長さの無いトークンを返せない
            if (is_hash || is_marked) {
                return false;
            }
            while (lexer->lookahead != 0 && lexer->lookahead != '\\n') {
                advance(lexer);
            }
        }
    }

${CommentTail}`]
	]
);

// 文法と外部スキャナーを同じ生成先へ出力する
FileSystem.mkdirSync(Output, {recursive: true});
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

if(Scanner !== undefined) FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Scanner);
