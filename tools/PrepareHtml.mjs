import { AssertGrammarShape } from "./GrammarShape.mjs";
import * as Crypto from "node:crypto";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパスと既存の本文規則
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));

// 文法の更新で編集の前提が変わった場合は，生成前に失敗させる
AssertGrammarShape(
	Grammar,
	{ name: "html", rules: { _node: { type: "CHOICE" }, text: { type: "PATTERN", value: "[^<>&\\s]([^<>&]*[^<>&\\s])?" } } },
	"grammar"
);

// XML 宣言は内容を変えない独立したノードとし，タグ・属性として分割しない
Grammar.rules.xml_declaration = { type: "PATTERN", value: "<\\?xml[\\t\\r\\n ][^?]*\\?>" };
Grammar.rules._node.members.push({ type: "SYMBOL", name: "xml_declaration" });

// 文字参照に為らない本文の単独の `&` と本文の `>` も本文とし，長く一致する文字参照を保つ
Grammar.rules.text = {
	type: "TOKEN",
	content: { type: "CHOICE", members: [{ type: "PATTERN", value: Grammar.rules.text.value }, { type: "PATTERN", value: "[&>]" }] }
};

// HTML の構文解析が内容を文字として読む範囲（整形仕様 5.3.2）の中で元の文法がタグ・コメントと読む `<` 以降を，外部スキャナーの本文のトークンで読む
// 本文のノードの名前は元の文法と同じ `text` とし，元の文法が正しく読む本文・文字参照の木を変えない
// `script`・`style` の `raw_text` と別の外部トークンにし，元の文法で `raw_text` が有効でない状態（エラーの回復を含む）で `script`・`style` の生の本文を読まない
Grammar.externals.push({ type: "SYMBOL", name: "_text_content" });

Grammar.rules._node.members.push(
	{ type: "ALIAS", content: { type: "SYMBOL", name: "_text_content" }, named: true, value: "text" }
);

// HTML の空要素でない開始タグの末尾の `/>` は，要素を閉じずに開始タグを終える
// XML の契約の範囲と SVG・MathML の要素及び HTML の空要素は自己終了として読む
// 外部スキャナーが元の文法の読みへ切り替えた文書では，元の文法と同じ自己終了の扱いへ戻す
Grammar.externals.push({ type: "SYMBOL", name: "_ignored_self_closing_delimiter" });

for(const Name of ["script_start_tag", "start_tag", "style_start_tag"]) {
	AssertGrammarShape(
		Grammar.rules[Name],
		{
			type: "SEQ",
			members: [{ type: "STRING", value: "<" }, { type: "ALIAS" }, { type: "REPEAT" }, { type: "STRING", value: ">" }]
		},
		Name
	);
	Grammar.rules[Name].members[3] = {
		type: "CHOICE",
		members: [
			Grammar.rules[Name].members[3],
			{ type: "ALIAS", content: { type: "SYMBOL", name: "_ignored_self_closing_delimiter" }, named: false, value: "/>" }
		]
	};
}

// XML の契約の範囲と外来内容の `script`・`style` の自己終了も他の要素と同じ自己終了の形で読む為，其の規則の形の照合
AssertGrammarShape(
	Grammar.rules.self_closing_tag,
	{
		type: "SEQ",
		members: [
			{ type: "STRING", value: "<" },
			{ type: "ALIAS", content: { type: "SYMBOL", name: "_start_tag_name" } },
			{ type: "REPEAT" },
			{ type: "STRING", value: "/>" }
		]
	},
	"self_closing_tag"
);

// 自己終了の形の名前は，`script`・`style` の開始タグの名前も受ける（HTML の名前空間の非 `void` の斜線は外部スキャナーが区別する）
Grammar.rules.self_closing_tag.members[1].content = {
	type: "CHOICE",
	members: ["_start_tag_name", "_script_start_tag_name", "_style_start_tag_name"].map(Name => ({ type: "SYMBOL", name: Name }))
};

// 外部スキャナーが拒んだ `/>` を内部の文字列トークンが代わりに受けない様に，自己終了の末尾を外部トークンだけで読む
AssertGrammarShape(Grammar.externals[5], { type: "STRING", value: "/>" }, "self_closing_delimiter");
Grammar.externals[5] = { type: "SYMBOL", name: "_self_closing_tag_delimiter" };

Grammar.rules.self_closing_tag.members[3] =
{ type: "ALIAS", content: { type: "SYMBOL", name: "_self_closing_tag_delimiter" }, named: false, value: "/>" };

// 外部スキャナーが開いた要素の並びをシリアライズ領域に収めれず名前又は読取状態を失った事実を，最初に失った位置の幅の無いノードとして木に残す
Grammar.externals.push({ type: "SYMBOL", name: "lost_tag_names" });
Grammar.extras.push({ type: "SYMBOL", name: "lost_tag_names" });

// 生の本文を読む要素も，ファイルの末尾で終了タグを暗黙に閉じる
for(const Name of ["script_element", "style_element"]) {
	AssertGrammarShape(Grammar.rules[Name].members[2], { type: "SYMBOL", name: "end_tag" }, Name + ".end");
	Grammar.rules[Name].members[2] =
	{ type: "CHOICE", members: [Grammar.rules[Name].members[2], { type: "SYMBOL", name: "_implicit_end_tag" }] };
}

// 拡張した文法の出力
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");

// 同じ入口で外部スキャナーの本文の読取も拡張する（文法の形だけを検査する入力にはスキャナーが無い）
const ScannerSrc = Path.join(Path.dirname(Src), "scanner.c");

if(FileSystem.existsSync(ScannerSrc)) {
	const Scanner = FileSystem.readFileSync(ScannerSrc, "utf8");
	// 上流の分岐・関数の前に足す断片の為，括弧の前の空白とインデントは上流のスキャナーの書方に合わせる
	// 開いた要素毎に名前空間・子を読む文脈と XML の契約を記録する
	// 統合点は名前空間と名前の組（SVG の `desc`・`foreignObject`・`title`，MathML の `mi`・`mo`・`mn`・`ms`・`mtext` と，最初の `encoding` の文字参照を読んだ値が `text/html`・`application/xhtml+xml` の `annotation-xml`）で決める
	// `encoding` の値は，文字参照を読みながら `text/html`・`application/xhtml+xml` との接頭の一致だけを保ち，長さの上限を置かない
	// 終了タグの暗黙の閉じは HTML の構文解析の通り，最も内側の空要素でない要素が外来内容の要素（統合点を含む）なら先に外来内容の規則（外来内容の要素の間で名前の同じ要素を閉じる）で探し，其れ以外は名前の同じ要素を統合点の要素を越えずに探す（名前の同じ統合点を閉じる読みは，元の文法の儘に保つ）
	// `</head>`・`</html>` は HTML の `template` を越えて閉じない（HTML の構文解析では `template` の中の其の２つは無視される）
	// 統合点より下で最初に当たる `template` が HTML の物の時，`</template>` は統合点を越えて `template` 迄閉じる（「in head」の `</template>` は範囲を使わず `template` 迄の要素を閉じる間に外来の `template` が在る時は統合点で止め，外来の `template` だけを閉じて値を書き換える事をしない）
	// 採られた `frameset` の中と閉じた後の開始タグは，統合点の中で採った時も含め，全て HTML の名前空間とする（HTML の構文解析の `in frameset` と `after frameset` は `noframes` 以外の開始タグを無視し，`frameset` を採る時に開いた要素を `html` 迄閉じる）
	// `frameset` は，`body` が始まる前（「after head」）なら frameset-ok のフラグに依らず採り，`body` が始まった後はフラグが「ok」の時だけ採る
	// `template` の中では採らない
	// フラグを「not ok」にするのは HTML の構文解析の一覧の開始タグ（`template` を含む）と，文字参照を読んだ `type` が `hidden` でない `input` と，`</br>`
	// `body` の始まりは，HTML の `template` の外の `head` に置けない開始タグと `</br>` で記録し，其の時に `frameset-ok` を `ok` へ戻す（`after head` の `Anything else`）
	// `template` は HTML の名前空間の物だけを数える（文字に依るフラグの変化と `body` の始まりは，外部スキャナーが文字を読まない為に扱わず，`frameset` を採る側（本文と読む側）に外れる）
	// 文書のフラグ（frameset-ok・`body` の始まり・閉じた `frameset`）は末尾の１バイトの下位３ビット，状態を保存出来なかった事は次のビット，元の文法の読みへ切り替えた事と拡張の読みを採った事は其の次の２ビット，直前の開始タグの名前が `script`・`style` の物である事は其の次のビット，名前を失った位置のノードを置いた事は最上位ビットへ記録
	// 外来内容を抜ける開始タグ（`color`・`face`・`size` を持つ `font` を含む）と `</p>`・`</br>` は，統合点か HTML の要素迄の開いた外来内容の要素の子を HTML の文脈とする
	// 本文は，最も内側の開いた要素が HTML の名前空間の内容を文字として読む要素の時に `<` から始め，其の要素の適切な終了タグの前迄とする（`plaintext` は入力の終わり迄）
	// 末尾の空白は本文に含めず，元の文法の本文と同じ範囲にする
	// 拡張の読みが元の文法の読みと分かれる判断（本文のトークン，終了タグに依る暗黙の閉じ，開始タグの末尾の `/>`）は，元の文法の読みへ切り替えた文書では元の読みを採り，其れ以外の文書では拡張の読みを採った事を記録する
	// 其の為，１つの文書の木は元の文法の読みと拡張の読みの何方か一方で決まり，名前を失った要素を元の文法の通りに閉じる読みと拡張の読みが混ざらない
	// 入力の終わりの暗黙の閉じも文書の読みで選ぶ
	// 元の文法は `script`・`style` の開始タグの名前の後の `/>` を読めずエラーとする為，元の文法の読みへ切り替えた文書では其の `/>` を読まない（其の要素が名前を失っても判る様に，直前の開始タグの名前の種類を文書のフラグに記録する）
	// シリアライズは，元の文法と同じ規則（各要素の型の１バイト，独自の名前は長さと名前，１０２４バイトの領域）で全ての要素の名前が収まり，状態も収まる間は，全ての要素を名前と状態と共に記録する
	// 状態は親の状態と記録する名前から予測し，予測と異なる要素だけ名前の後の１バイトに記録する
	// 予測は，親の XML の契約を継ぎ，外来内容を抜けた外来の要素の子を同じ抜けた状態，HTML の文脈の `svg`・`math` を其の型の初期状態，外来内容の要素の子の文脈を統合点等の名前から決まる文脈とする
	// 直前の要素と同じ名前で予測の通りの状態の要素の連なりは，名前の表に無い種別 `END_OF_VOID_TAGS` の後の２バイトに数を記録する
	// 名前又は状態が領域に収まらない時，其れ迄に拡張の読みを採って居なければ元の文法の読みへ切り替え，元の文法と同じく名前の収まる要素迄を名前付で状態を持たずに記録し，其れより深い要素を名前の無い要素として戻す（名前を失う深さは元の文法と同じ）
	// 拡張の読みを採った後に名前又は状態が領域に収まらない時は，状態を保存出来なかった事を記録し，其の後の外部スキャナーは名前を失った位置のノードの他のトークンを読まない（読めない状態で読まず，エラーとする）
	// 名前又は読取状態を失った時は，次の読取で最初の１回だけ幅の無い `lost_tag_names` を置く
	// 属性の先読みは，元の文法が属性として読む範囲（引用符の外の `<`・`>` の前迄）に限り，各文字を定数回だけ読む
	const Helpers = String.raw`enum {
    NAMESPACE_HTML,
    NAMESPACE_SVG,
    NAMESPACE_MATHML,
};

enum {
    CONTEXT_HTML,
    CONTEXT_SVG,
    CONTEXT_MATHML,
    CONTEXT_MATHML_TEXT,
    CONTEXT_MATHML_ANNOTATION,
};

static const uint8_t XML_CONTRACT = 0x20;
static const uint8_t BROKEN_OUT = 0x40;
static const uint8_t FRAMESET_ADOPTED = 0x80;
static const uint8_t FRAMESET_NOT_OK = 1;
static const uint8_t AFTER_FRAMESET = 2;
static const uint8_t BODY_STARTED = 4;
static const uint8_t STATES_UNSAVED = 8;
static const uint8_t ORIGINAL_READING = 0x10;
static const uint8_t EXTENDED_READING = 0x20;
static const uint8_t RAW_TEXT_START = 0x40;
static const uint8_t LOST_TAGS_NOTED = 0x80;
static const uint8_t NAMESPACE_MASK = 3;
static const uint8_t CONTEXT_MASK = 7;
static const uint8_t CONTEXT_SHIFT = 2;
static const uint8_t INHERITED_STATE_MASK = 0x5F;
static const uint8_t HAS_STATE_FLAG = 0x80;
static const uint8_t TAG_TYPE_MASK = 0x7F;
static const uint8_t DOCUMENT_FLAGS_MASK = 7;
static const uint8_t REPEAT_RECORD = END_OF_VOID_TAGS;

static uint8_t initial_tag_state(uint8_t flags, TagType type) {
    return flags & AFTER_FRAMESET ? NAMESPACE_HTML
           : type == SVG ? NAMESPACE_SVG | (CONTEXT_SVG << CONTEXT_SHIFT)
           : type == MATH ? NAMESPACE_MATHML | (CONTEXT_MATHML << CONTEXT_SHIFT)
                          : NAMESPACE_HTML;
}

static uint8_t inherited_tag_state(uint8_t state) {
    const uint8_t context = (state >> CONTEXT_SHIFT) & CONTEXT_MASK;
    return context == CONTEXT_HTML || context == CONTEXT_MATHML_TEXT ? NAMESPACE_HTML : state & INHERITED_STATE_MASK;
}

enum {
    ATTRIBUTE_ENCODING = 1,
    ATTRIBUTE_FONT = 2,
    ATTRIBUTE_HIDDEN_INPUT = 4,
    ATTRIBUTE_XML = 8,
};

static bool has_adopted_frameset(const Scanner *scanner) {
    for (unsigned i = 0; i < scanner->tags.size; i++) {
        if (scanner->tag_states.contents[i] & FRAMESET_ADOPTED) {
            return true;
        }
    }
    return false;
}

static bool choose_reading(Scanner *scanner, bool original, bool extended) {
    if (original == extended || (scanner->document_flags & ORIGINAL_READING)) {
        return original;
    }
    scanner->document_flags |= EXTENDED_READING;
    return extended;
}

static void note_popped_state(Scanner *scanner, uint8_t state) {
    if ((state & FRAMESET_ADOPTED) && !has_adopted_frameset(scanner)) {
        scanner->document_flags |= AFTER_FRAMESET;
    }
}

static void tag_name_of(const Tag *tag, const char **name, unsigned *size) {
    *name = tag->custom_tag_name.contents;
    *size = tag->custom_tag_name.size;
    for (int i = 0; tag->type != CUSTOM && i < 126; i++) {
        if (TAG_TYPES_BY_TAG_NAME[i].tag_type == tag->type) {
            *name = TAG_TYPES_BY_TAG_NAME[i].tag_name;
            *size = strlen(*name);
            return;
        }
    }
}

static bool tag_is_named(const Tag *tag, const char *const *names, unsigned count) {
    const char *name;
    unsigned size;
    tag_name_of(tag, &name, &size);
    for (unsigned i = 0; i < count; i++) {
        if (strlen(names[i]) == size && memcmp(names[i], name, size) == 0) {
            return true;
        }
    }
    return false;
}

static uint8_t child_context_for(uint8_t namespace_id, const Tag *tag, uint8_t attributes) {
    static const char *const SVG_INTEGRATION_NAMES[] = {"DESC", "FOREIGNOBJECT", "TITLE"};
    static const char *const MATHML_TEXT_NAMES[] = {"MI", "MN", "MO", "MS", "MTEXT"};
    static const char *const ANNOTATION_NAMES[] = {"ANNOTATION-XML"};
    if (namespace_id == NAMESPACE_SVG) {
        return tag_is_named(tag, SVG_INTEGRATION_NAMES, 3) ? CONTEXT_HTML : CONTEXT_SVG;
    }
    if (namespace_id == NAMESPACE_MATHML) {
        return tag_is_named(tag, MATHML_TEXT_NAMES, 5)    ? CONTEXT_MATHML_TEXT
               : !tag_is_named(tag, ANNOTATION_NAMES, 1) ? CONTEXT_MATHML
               : (attributes & ATTRIBUTE_ENCODING)        ? CONTEXT_HTML
                                                          : CONTEXT_MATHML_ANNOTATION;
    }
    return CONTEXT_HTML;
}

static uint8_t predicted_tag_state(uint8_t flags, const uint8_t *parent_state, const Tag *tag) {
    if (!parent_state) {
        return initial_tag_state(flags, tag->type);
    }
    const uint8_t xml = *parent_state & XML_CONTRACT;
    if ((*parent_state & BROKEN_OUT) && (*parent_state & NAMESPACE_MASK) != NAMESPACE_HTML) {
        return (*parent_state & INHERITED_STATE_MASK) | xml;
    }
    const uint8_t inherited = inherited_tag_state(*parent_state);
    if (inherited == NAMESPACE_HTML) {
        return initial_tag_state(flags, tag->type) | xml;
    }
    return (inherited & NAMESPACE_MASK) | (child_context_for(inherited & NAMESPACE_MASK, tag, 0) << CONTEXT_SHIFT) | xml;
}

static uint8_t child_context_of(const Scanner *scanner, unsigned index) {
    return (scanner->tag_states.contents[index] >> CONTEXT_SHIFT) & CONTEXT_MASK;
}

static uint8_t current_context(const Scanner *scanner) {
    return scanner->tags.size > 0 ? child_context_of(scanner, scanner->tags.size - 1) : CONTEXT_HTML;
}

static bool tag_is_integration_point(const Scanner *scanner, unsigned index) {
    const uint8_t state = scanner->tag_states.contents[index];
    return (state & NAMESPACE_MASK) != NAMESPACE_HTML && !(state & BROKEN_OUT) &&
           (child_context_of(scanner, index) == CONTEXT_HTML || child_context_of(scanner, index) == CONTEXT_MATHML_TEXT);
}

static bool has_html_template_below(const Scanner *scanner, unsigned index) {
    static const char *const TEMPLATE_NAMES[] = {"TEMPLATE"};
    for (unsigned i = index; i > 0; i--) {
        if (tag_is_named(&scanner->tags.contents[i - 1], TEMPLATE_NAMES, 1)) {
            return (scanner->tag_states.contents[i - 1] & NAMESPACE_MASK) == NAMESPACE_HTML;
        }
    }
    return false;
}

static bool tag_blocks_end_tag(const Scanner *scanner, unsigned index, const Tag *end_tag) {
    static const char *const IGNORED_IN_TEMPLATE_NAMES[] = {"HEAD", "HTML"};
    static const char *const TEMPLATE_NAMES[] = {"TEMPLATE"};
    return (tag_is_integration_point(scanner, index) &&
            !(tag_is_named(end_tag, TEMPLATE_NAMES, 1) && has_html_template_below(scanner, index))) ||
           ((scanner->tag_states.contents[index] & NAMESPACE_MASK) == NAMESPACE_HTML && tag_is_named(&scanner->tags.contents[index], TEMPLATE_NAMES, 1) &&
            tag_is_named(end_tag, IGNORED_IN_TEMPLATE_NAMES, 2));
}

static bool end_tag_closes(const Scanner *scanner, const Tag *end_tag) {
    unsigned current = scanner->tags.size;
    while (current > 0 && tag_is_void(&scanner->tags.contents[current - 1])) {
        current--;
    }
    for (unsigned k = current; k > 0 && (scanner->tag_states.contents[k - 1] & NAMESPACE_MASK) != NAMESPACE_HTML &&
                               !(scanner->tag_states.contents[k - 1] & BROKEN_OUT); k--) {
        if (tag_eq(&scanner->tags.contents[k - 1], end_tag)) {
            return true;
        }
    }
    for (unsigned i = scanner->tags.size; i > 0; i--) {
        if (tag_eq(&scanner->tags.contents[i - 1], end_tag)) {
            return true;
        }
        if (tag_blocks_end_tag(scanner, i - 1, end_tag)) {
            return false;
        }
    }
    return false;
}

static bool context_is_foreign(uint8_t context) {
    return context == CONTEXT_SVG || context == CONTEXT_MATHML || context == CONTEXT_MATHML_ANNOTATION;
}

static void break_out_of_foreign(Scanner *scanner) {
    for (unsigned i = scanner->tags.size; i > 0; i--) {
        uint8_t *state = &scanner->tag_states.contents[i - 1];
        if ((*state & NAMESPACE_MASK) == NAMESPACE_HTML || child_context_of(scanner, i - 1) == CONTEXT_HTML ||
            child_context_of(scanner, i - 1) == CONTEXT_MATHML_TEXT) {
            return;
        }
        *state = (uint8_t)((*state & ~(CONTEXT_MASK << CONTEXT_SHIFT)) | (CONTEXT_HTML << CONTEXT_SHIFT) | BROKEN_OUT);
    }
}

static int32_t ascii_upper(int32_t c) {
    return c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c < 0x80 ? c : 0;
}

static void append_value_char(char *value, unsigned *size, unsigned capacity, int32_t c) {
    if (*size < capacity) {
        value[*size] = (char)ascii_upper(c);
    }
    (*size)++;
}

typedef struct {
    const char *targets[2];
    unsigned length;
    bool is_match[2];
} ValueMatch;

static void match_value_char(ValueMatch *match, int32_t c) {
    const int32_t upper = ascii_upper(c);
    for (unsigned t = 0; t < 2; t++) {
        const char *target = match->targets[t];
        match->is_match[t] = match->is_match[t] && target && match->length < strlen(target) && target[match->length] == upper;
    }
    if (match->length < 0xFFFF) {
        match->length++;
    }
}

static bool value_matches(const ValueMatch *match) {
    for (unsigned t = 0; t < 2; t++) {
        if (match->is_match[t] && match->targets[t] && match->length == strlen(match->targets[t])) {
            return true;
        }
    }
    return false;
}

static bool value_continues(TSLexer *lexer, int32_t quote) {
    return lexer->lookahead && (quote ? lexer->lookahead != quote
                                      : !iswspace(lexer->lookahead) && lexer->lookahead != '>' && lexer->lookahead != '<' &&
                                            lexer->lookahead != '"' && lexer->lookahead != '\'' && lexer->lookahead != '=');
}

static void match_value_reference(TSLexer *lexer, int32_t quote, ValueMatch *match) {
    static const char *const NAMES[] = {"NewLine;", "Tab;", "amp;", "apos;", "colon;", "gt;", "lt;", "plus;", "quot;", "semi;", "sol;"};
    static const char CHARS[] = {'\n', '\t', '&', '\'', ':', '>', '<', '+', '"', ';', '/'};
    if (value_continues(lexer, quote) && lexer->lookahead == '#') {
        advance(lexer);
        const bool is_hex = value_continues(lexer, quote) && (lexer->lookahead == 'x' || lexer->lookahead == 'X');
        const int32_t hex_mark = lexer->lookahead;
        if (is_hex) {
            advance(lexer);
        }
        uint32_t point = 0;
        bool has_digit = false;
        while (value_continues(lexer, quote)) {
            const int32_t c = ascii_upper(lexer->lookahead);
            const uint32_t digit =
                c >= '0' && c <= '9' ? (uint32_t)(c - '0') : is_hex && c >= 'A' && c <= 'F' ? (uint32_t)(c - 'A' + 10) : 16;
            if (digit >= (is_hex ? 16U : 10U)) {
                break;
            }
            if (point < 0x110000) {
                point = point * (is_hex ? 16 : 10) + digit;
            }
            has_digit = true;
            advance(lexer);
        }
        if (!has_digit) {
            match_value_char(match, '&');
            match_value_char(match, '#');
            if (is_hex) {
                match_value_char(match, hex_mark);
            }
            return;
        }
        match_value_char(match, point < 0x80 ? (int32_t)point : 0x80);
        if (value_continues(lexer, quote) && lexer->lookahead == ';') {
            advance(lexer);
        }
        return;
    }
    char consumed[8];
    unsigned length = 0;
    bool is_alive[sizeof(NAMES) / sizeof(NAMES[0])];
    for (unsigned n = 0; n < sizeof(NAMES) / sizeof(NAMES[0]); n++) {
        is_alive[n] = true;
    }
    while (value_continues(lexer, quote) && length < sizeof(consumed)) {
        bool is_prefix = false;
        for (unsigned n = 0; n < sizeof(NAMES) / sizeof(NAMES[0]); n++) {
            is_alive[n] = is_alive[n] && length < strlen(NAMES[n]) && NAMES[n][length] == lexer->lookahead;
            is_prefix = is_prefix || is_alive[n];
        }
        if (!is_prefix) {
            break;
        }
        consumed[length++] = (char)lexer->lookahead;
        advance(lexer);
        for (unsigned n = 0; n < sizeof(NAMES) / sizeof(NAMES[0]); n++) {
            if (is_alive[n] && strlen(NAMES[n]) == length) {
                match_value_char(match, (unsigned char)CHARS[n]);
                return;
            }
        }
    }
    match_value_char(match, '&');
    for (unsigned k = 0; k < length; k++) {
        match_value_char(match, (unsigned char)consumed[k]);
    }
}

static uint8_t scan_start_tag_attributes(TSLexer *lexer, uint8_t kinds) {
    uint8_t found = 0;
    bool has_encoding = false;
    bool has_type = false;
    while (lexer->lookahead && lexer->lookahead != '>' && lexer->lookahead != '<') {
        char name[16];
        unsigned name_size = 0;
        bool is_xml_name = true;
        if (iswspace(lexer->lookahead) || lexer->lookahead == '/' || lexer->lookahead == '"' || lexer->lookahead == '\'' ||
            lexer->lookahead == '=') {
            advance(lexer);
            continue;
        }
        while (lexer->lookahead && !iswspace(lexer->lookahead) && lexer->lookahead != '>' && lexer->lookahead != '<' &&
               lexer->lookahead != '/' && lexer->lookahead != '=' && lexer->lookahead != '"' && lexer->lookahead != '\'') {
            is_xml_name = is_xml_name && name_size < 5 && "xmlns"[name_size] == lexer->lookahead;
            append_value_char(name, &name_size, sizeof(name), lexer->lookahead);
            advance(lexer);
        }
        while (iswspace(lexer->lookahead)) {
            advance(lexer);
        }
        const bool is_xml = is_xml_name && name_size == 5;
        const bool is_encoding = (kinds & ATTRIBUTE_ENCODING) && !has_encoding && name_size == 8 && memcmp(name, "ENCODING", 8) == 0;
        const bool is_type = (kinds & ATTRIBUTE_HIDDEN_INPUT) && !has_type && name_size == 4 && memcmp(name, "TYPE", 4) == 0;
        static const char XML_NAMESPACE[] = "http://www.w3.org/1999/xhtml";
        unsigned xml_length = 0;
        bool matches_xml = is_xml;
        has_encoding = has_encoding || is_encoding;
        has_type = has_type || is_type;
        ValueMatch match = {{is_type ? "HIDDEN" : "TEXT/HTML", is_type ? NULL : "APPLICATION/XHTML+XML"}, 0, {true, true}};
        if (lexer->lookahead == '=') {
            advance(lexer);
            while (iswspace(lexer->lookahead)) {
                advance(lexer);
            }
            const int32_t quote = lexer->lookahead == '"' || lexer->lookahead == '\'' ? lexer->lookahead : 0;
            if (quote) {
                advance(lexer);
            }
            while (value_continues(lexer, quote)) {
                matches_xml = matches_xml && xml_length < sizeof(XML_NAMESPACE) - 1 && XML_NAMESPACE[xml_length] == lexer->lookahead;
                if (matches_xml) {
                    xml_length++;
                }
                if ((is_encoding || is_type) && lexer->lookahead == '&') {
                    advance(lexer);
                    match_value_reference(lexer, quote, &match);
                    continue;
                }
                if (is_encoding || is_type) {
                    match_value_char(&match, lexer->lookahead);
                }
                advance(lexer);
            }
            if (quote && lexer->lookahead == quote) {
                advance(lexer);
            }
        }
        if (is_encoding && value_matches(&match)) {
            found |= ATTRIBUTE_ENCODING;
        }
        if (is_type && value_matches(&match)) {
            found |= ATTRIBUTE_HIDDEN_INPUT;
        }
        if (matches_xml && xml_length == sizeof(XML_NAMESPACE) - 1) {
            found |= ATTRIBUTE_XML;
        }
        if ((kinds & ATTRIBUTE_FONT) && ((name_size == 5 && memcmp(name, "COLOR", 5) == 0) ||
            (name_size == 4 && (memcmp(name, "FACE", 4) == 0 || memcmp(name, "SIZE", 4) == 0)))) {
            found |= ATTRIBUTE_FONT;
        }
    }
    return found;
}

static void note_br_end_tag(Scanner *scanner) {
    static const char *const TEMPLATE_NAMES[] = {"TEMPLATE"};
    bool is_in_template = false;
    for (unsigned i = 0; i < scanner->tags.size && !is_in_template; i++) {
        is_in_template = (scanner->tag_states.contents[i] & NAMESPACE_MASK) == NAMESPACE_HTML && tag_is_named(&scanner->tags.contents[i], TEMPLATE_NAMES, 1);
    }
    scanner->document_flags |= is_in_template ? FRAMESET_NOT_OK : FRAMESET_NOT_OK | BODY_STARTED;
}

static uint8_t tag_state_for(Scanner *scanner, const Tag *tag, TSLexer *lexer) {
    static const char *const MATHML_TEXT_CHILD_NAMES[] = {"MALIGNMARK", "MGLYPH"};
    static const char *const ANNOTATION_NAMES[] = {"ANNOTATION-XML"};
    static const char *const FONT_NAMES[] = {"FONT"};
    static const char *const BREAKOUT_NAMES[] = {
        "B",     "BIG",   "BLOCKQUOTE", "BODY",   "BR",   "CENTER", "CODE",  "DD", "DIV",  "DL",   "DT",
        "EM",    "EMBED", "H1",         "H2",     "H3",   "H4",     "H5",    "H6", "HEAD", "HR",   "I",
        "IMG",   "LI",    "LISTING",    "MENU",   "META", "NOBR",   "OL",    "P",  "PRE",  "RUBY", "S",
        "SMALL", "SPAN",  "STRONG",     "STRIKE", "SUB",  "SUP",    "TABLE", "TT", "U",    "UL",   "VAR",
    };
    const uint8_t context = current_context(scanner);
    const uint8_t kinds = (tag_is_named(tag, ANNOTATION_NAMES, 1) ? ATTRIBUTE_ENCODING : 0) |
                          (tag_is_named(tag, FONT_NAMES, 1) ? ATTRIBUTE_FONT : 0) |
                          (tag->type == INPUT ? ATTRIBUTE_HIDDEN_INPUT : 0);
    const uint8_t attributes = scan_start_tag_attributes(lexer, kinds);
    const uint8_t xml = attributes & ATTRIBUTE_XML || (scanner->tags.size > 0 && *array_back(&scanner->tag_states) & XML_CONTRACT) ? XML_CONTRACT : 0;
    uint8_t namespace_id;
    if (scanner->document_flags & AFTER_FRAMESET || has_adopted_frameset(scanner)) {
        namespace_id = NAMESPACE_HTML;
    } else if (context_is_foreign(context) &&
        (tag_is_named(tag, BREAKOUT_NAMES, sizeof(BREAKOUT_NAMES) / sizeof(BREAKOUT_NAMES[0])) ||
         (tag_is_named(tag, FONT_NAMES, 1) && (attributes & ATTRIBUTE_FONT)))) {
        break_out_of_foreign(scanner);
        namespace_id = NAMESPACE_HTML;
    } else if (context == CONTEXT_MATHML_TEXT && tag_is_named(tag, MATHML_TEXT_CHILD_NAMES, 2)) {
        namespace_id = NAMESPACE_MATHML;
    } else if (context == CONTEXT_MATHML_ANNOTATION) {
        namespace_id = tag->type == SVG ? NAMESPACE_SVG : NAMESPACE_MATHML;
    } else if (context == CONTEXT_SVG) {
        namespace_id = NAMESPACE_SVG;
    } else if (context == CONTEXT_MATHML) {
        namespace_id = NAMESPACE_MATHML;
    } else {
        namespace_id = initial_tag_state(scanner->document_flags, tag->type) & NAMESPACE_MASK;
    }
    const uint8_t child_context = child_context_for(namespace_id, tag, attributes);
    static const char *const FRAMESET_NAMES[] = {"FRAMESET"};
    static const char *const INPUT_NAMES[] = {"INPUT"};
    static const char *const TEMPLATE_NAMES[] = {"TEMPLATE"};
    static const char *const HEAD_NAMES[] = {
        "BASE", "BASEFONT", "BGSOUND", "HEAD", "HTML", "LINK", "META", "NOFRAMES", "NOSCRIPT", "SCRIPT", "STYLE", "TEMPLATE", "TITLE",
    };
    static const char *const NOT_OK_NAMES[] = {
        "APPLET", "AREA",    "BODY",   "BR",  "BUTTON", "DD",       "DT",       "EMBED", "HR",  "IFRAME", "IMAGE", "IMG",
        "KEYGEN", "LI",      "LISTING", "MARQUEE", "OBJECT", "PRE", "SELECT",   "TABLE", "TEMPLATE", "TEXTAREA", "WBR", "XMP",
    };
    uint8_t frameset = 0;
    const bool is_frameset = namespace_id == NAMESPACE_HTML && tag_is_named(tag, FRAMESET_NAMES, 1);
    const bool is_body_start =
        !is_frameset && !(scanner->document_flags & BODY_STARTED) && !tag_is_named(tag, HEAD_NAMES, sizeof(HEAD_NAMES) / sizeof(HEAD_NAMES[0]));
    bool is_in_template = false;
    for (unsigned i = 0; (is_frameset || is_body_start) && i < scanner->tags.size && !is_in_template; i++) {
        is_in_template = (scanner->tag_states.contents[i] & NAMESPACE_MASK) == NAMESPACE_HTML && tag_is_named(&scanner->tags.contents[i], TEMPLATE_NAMES, 1);
    }
    if (is_body_start && !is_in_template) {
        scanner->document_flags = (uint8_t)((scanner->document_flags & ~FRAMESET_NOT_OK) | BODY_STARTED);
    }
    if (is_frameset) {
        if (has_adopted_frameset(scanner) || (!(scanner->document_flags & AFTER_FRAMESET) && !is_in_template &&
                                              (!(scanner->document_flags & BODY_STARTED) || !(scanner->document_flags & FRAMESET_NOT_OK)))) {
            frameset = FRAMESET_ADOPTED;
        }
    } else if (namespace_id == NAMESPACE_HTML &&
               (tag_is_named(tag, NOT_OK_NAMES, sizeof(NOT_OK_NAMES) / sizeof(NOT_OK_NAMES[0])) ||
                (tag_is_named(tag, INPUT_NAMES, 1) && !(attributes & ATTRIBUTE_HIDDEN_INPUT)))) {
        scanner->document_flags |= FRAMESET_NOT_OK;
    }
    return (uint8_t)(namespace_id | (child_context << CONTEXT_SHIFT) | frameset | xml);
}

static bool tag_has_text_content(const Scanner *scanner) {
    static const char *const TEXT_NAMES[] = {"IFRAME", "NOEMBED", "NOFRAMES", "PLAINTEXT", "TEXTAREA", "TITLE", "XMP"};
    return (scanner->tag_states.contents[scanner->tags.size - 1] & NAMESPACE_MASK) == NAMESPACE_HTML &&
           tag_is_named(array_back(&scanner->tags), TEXT_NAMES, sizeof(TEXT_NAMES) / sizeof(TEXT_NAMES[0]));
}

static bool scan_text_content(Scanner *scanner, TSLexer *lexer) {
    const char *name;
    unsigned name_size;
    tag_name_of(array_back(&scanner->tags), &name, &name_size);
    const bool has_end = !(name_size == 9 && memcmp(name, "PLAINTEXT", 9) == 0);
    unsigned matched = 0;
    bool has_content = false;
    while (lexer->lookahead) {
        if (has_end) {
            if (matched == name_size + 2) {
                if (iswspace(lexer->lookahead) || lexer->lookahead == '/' || lexer->lookahead == '>') {
                    break;
                }
            } else {
                const int32_t expected = matched == 0 ? '<' : matched == 1 ? '/' : (int32_t)name[matched - 2];
                if (ascii_upper(lexer->lookahead) == expected) {
                    matched++;
                    advance(lexer);
                    continue;
                }
            }
            if (matched > 0) {
                lexer->mark_end(lexer);
                has_content = true;
                matched = 0;
                continue;
            }
        }
        const bool is_space = iswspace(lexer->lookahead);
        advance(lexer);
        if (!is_space) {
            lexer->mark_end(lexer);
            has_content = true;
        }
    }
    if (!lexer->lookahead && matched > 0) {
        lexer->mark_end(lexer);
        has_content = true;
    }
    if (!has_content) {
        return false;
    }
    lexer->result_symbol = TEXT_CONTENT;
    return true;
}

`;
	// 置換する上流のシリアライズと復元の SHA-256
	const UpstreamStorageHash = "7286d4230e8f58a3676a3fa15ef4026160fe6f635912f0a36ee7ea6a4ca1feab";
	const Storage = String.raw`static unsigned recorded_name_length(const Tag *tag) {
    return tag->custom_tag_name.size > UINT8_MAX ? UINT8_MAX : tag->custom_tag_name.size;
}

static bool record_tags(const Scanner *scanner, char *buffer, unsigned *size, unsigned count, bool has_states) {
    for (unsigned i = 0; i < count;) {
        const Tag *tag = &scanner->tags.contents[i];
        const uint8_t state = scanner->tag_states.contents[i];
        const bool has_state =
            has_states && state != predicted_tag_state(scanner->document_flags, i > 0 ? &scanner->tag_states.contents[i - 1] : NULL, tag);
        const unsigned record_size = 1 + has_state + (tag->type == CUSTOM ? 1 + recorded_name_length(tag) : 0);
        unsigned repeat = 0;
        while (i + 1 + repeat < count && repeat < UINT16_MAX && tag_eq(&scanner->tags.contents[i + 1 + repeat], tag) &&
               (!has_states || scanner->tag_states.contents[i + 1 + repeat] ==
                                   predicted_tag_state(scanner->document_flags, &scanner->tag_states.contents[i + repeat], tag))) {
            repeat++;
        }
        const unsigned repeat_size = repeat * record_size > 1 + sizeof(uint16_t) ? 1 + sizeof(uint16_t) : 0;
        if (*size + record_size + repeat_size >= TREE_SITTER_SERIALIZATION_BUFFER_SIZE) {
            return false;
        }
        buffer[(*size)++] = (char)(tag->type | (has_state ? HAS_STATE_FLAG : 0));
        if (tag->type == CUSTOM) {
            buffer[(*size)++] = (char)recorded_name_length(tag);
            memcpy(&buffer[*size], tag->custom_tag_name.contents, recorded_name_length(tag));
            *size += recorded_name_length(tag);
        }
        if (has_state) {
            buffer[(*size)++] = (char)state;
        }
        i++;
        if (repeat_size > 0) {
            const uint16_t repeat_count = (uint16_t)repeat;
            buffer[(*size)++] = (char)REPEAT_RECORD;
            memcpy(&buffer[*size], &repeat_count, sizeof(repeat_count));
            *size += sizeof(repeat_count);
            i += repeat;
        }
    }
    return true;
}

static unsigned serialize(Scanner *scanner, char *buffer) {
    const uint16_t tag_count = scanner->tags.size > UINT16_MAX ? UINT16_MAX : scanner->tags.size;
    uint16_t named_count = 0;
    const unsigned header_size = sizeof(named_count) + sizeof(tag_count);
    for (unsigned original_size = header_size; named_count < tag_count; named_count++) {
        const Tag *tag = &scanner->tags.contents[named_count];
        const unsigned record_size = tag->type == CUSTOM ? 2 + recorded_name_length(tag) : 1;
        if (original_size + record_size >= TREE_SITTER_SERIALIZATION_BUFFER_SIZE) {
            break;
        }
        original_size += record_size;
    }

    unsigned size = header_size;
    bool is_saved = !scanner->has_unsaved_states;
    if (is_saved && !(scanner->document_flags & ORIGINAL_READING) &&
        (named_count < tag_count || !record_tags(scanner, buffer, &size, tag_count, true))) {
        is_saved = !(scanner->document_flags & EXTENDED_READING);
        scanner->document_flags |= is_saved ? ORIGINAL_READING : 0;
        size = header_size;
    }
    if (is_saved && (scanner->document_flags & ORIGINAL_READING)) {
        record_tags(scanner, buffer, &size, named_count, false);
    }
    if (!is_saved) {
        named_count = 0;
    }

    buffer[size++] = (char)(scanner->document_flags | (is_saved ? 0 : STATES_UNSAVED));
    memcpy(&buffer[0], &named_count, sizeof(named_count));
    memcpy(&buffer[sizeof(named_count)], &tag_count, sizeof(tag_count));
    return size;
}

static void deserialize(Scanner *scanner, const char *buffer, unsigned length) {
    for (unsigned i = 0; i < scanner->tags.size; i++) {
        tag_free(&scanner->tags.contents[i]);
    }
    array_clear(&scanner->tags);
    array_clear(&scanner->tag_states);
    scanner->document_flags = 0;
    scanner->has_lost_tags = false;
    scanner->has_unsaved_states = false;

    if (length > 0) {
        uint16_t named_count = 0;
        uint16_t tag_count = 0;
        memcpy(&named_count, &buffer[0], sizeof(named_count));
        memcpy(&tag_count, &buffer[sizeof(named_count)], sizeof(tag_count));
        unsigned size = sizeof(named_count) + sizeof(tag_count);
        const uint8_t flags = (uint8_t)buffer[length - 1];
        scanner->document_flags = flags & (DOCUMENT_FLAGS_MASK | ORIGINAL_READING | EXTENDED_READING | RAW_TEXT_START | LOST_TAGS_NOTED);
        scanner->has_unsaved_states = flags & STATES_UNSAVED;
        scanner->has_lost_tags = named_count < tag_count || (flags & ORIGINAL_READING);
        const bool has_states = !(scanner->document_flags & ORIGINAL_READING);

        array_reserve(&scanner->tags, tag_count);
        array_reserve(&scanner->tag_states, tag_count);
        while (size + 1 < length) {
            const uint8_t type_byte = (uint8_t)buffer[size++];
            if (type_byte == REPEAT_RECORD) {
                uint16_t count = 0;
                memcpy(&count, &buffer[size], sizeof(count));
                size += sizeof(count);
                for (uint16_t k = 0; k < count; k++) {
                    const Tag *previous = array_back(&scanner->tags);
                    Tag tag = tag_new();
                    tag.type = previous->type;
                    if (tag.type == CUSTOM) {
                        array_reserve(&tag.custom_tag_name, previous->custom_tag_name.size);
                        tag.custom_tag_name.size = previous->custom_tag_name.size;
                        memcpy(tag.custom_tag_name.contents, previous->custom_tag_name.contents, previous->custom_tag_name.size);
                    }
                    const uint8_t state = has_states ? predicted_tag_state(scanner->document_flags, array_back(&scanner->tag_states), &tag) : 0;
                    array_push(&scanner->tags, tag);
                    array_push(&scanner->tag_states, state);
                }
                continue;
            }
            Tag tag = tag_new();
            tag.type = (TagType)(type_byte & TAG_TYPE_MASK);
            if (tag.type == CUSTOM) {
                const uint8_t name_length = (uint8_t)buffer[size++];
                array_reserve(&tag.custom_tag_name, name_length);
                tag.custom_tag_name.size = name_length;
                memcpy(tag.custom_tag_name.contents, &buffer[size], name_length);
                size += name_length;
            }
            const uint8_t state =
                type_byte & HAS_STATE_FLAG ? (uint8_t)buffer[size++]
                : has_states ? predicted_tag_state(scanner->document_flags, scanner->tag_states.size > 0 ? array_back(&scanner->tag_states) : NULL, &tag)
                             : 0;
            array_push(&scanner->tags, tag);
            array_push(&scanner->tag_states, state);
        }
        while (scanner->tags.size < tag_count) {
            array_push(&scanner->tags, tag_new());
            array_push(&scanner->tag_states, 0);
        }
    }
}

`;
	const Edits = [
		[
			"if (valid_symbols[SELF_CLOSING_TAG_DELIMITER]) {",
			"if (valid_symbols[SELF_CLOSING_TAG_DELIMITER] || valid_symbols[IGNORED_SELF_CLOSING_DELIMITER]) {"
		],
		[
			"if (valid_symbols[RAW_TEXT] && !valid_symbols[START_TAG_NAME] && !valid_symbols[END_TAG_NAME]) {",
			"if (scanner->has_lost_tags && !(scanner->document_flags & LOST_TAGS_NOTED) && valid_symbols[LOST_TAG_NAMES]) {\n" +
			"        scanner->document_flags |= LOST_TAGS_NOTED;\n        lexer->mark_end(lexer);\n        lexer->result_symbol = LOST_TAG_NAMES;\n" +
			"        return true;\n    }\n\n    if (scanner->has_unsaved_states) {\n        return false;\n    }\n\n" +
			"    if (valid_symbols[RAW_TEXT] && !valid_symbols[START_TAG_NAME] && !valid_symbols[END_TAG_NAME] && !lexer->eof(lexer)) {"
		],
		[
			"    RAW_TEXT,\n    COMMENT,\n};",
			"    RAW_TEXT,\n    COMMENT,\n    TEXT_CONTENT,\n    IGNORED_SELF_CLOSING_DELIMITER,\n    LOST_TAG_NAMES,\n};"
		],
		[
			"typedef struct {\n    Array(Tag) tags;\n} Scanner;",
			"typedef struct {\n    Array(Tag) tags;\n    Array(uint8_t) tag_states;\n    uint8_t document_flags;\n    bool has_lost_tags;\n    bool has_unsaved_states;\n} Scanner;\n"
		],
		[
			"    Tag popped_tag = array_pop(&scanner->tags);\n",
			"    Tag popped_tag = array_pop(&scanner->tags);\n    note_popped_state(scanner, array_pop(&scanner->tag_states));\n"
		],
		[
			"        for (unsigned i = scanner->tags.size; i > 0; i--) {\n            if (scanner->tags.contents[i - 1].type == next_tag.type) {\n" +
			"                pop_tag(scanner);\n                lexer->result_symbol = IMPLICIT_END_TAG;\n" +
			"                tag_free(&next_tag);\n                return true;\n            }\n        }\n",
			"        bool is_original_end = false;\n" +
			"        for (unsigned i = scanner->tags.size; i > 0 && !is_original_end; i--) {\n" +
			"            is_original_end = scanner->tags.contents[i - 1].type == next_tag.type;\n        }\n" +
			"        if (choose_reading(scanner, is_original_end, end_tag_closes(scanner, &next_tag))) {\n" +
			"            pop_tag(scanner);\n            lexer->result_symbol = IMPLICIT_END_TAG;\n" +
			"            tag_free(&next_tag);\n            return true;\n        }\n"
		],
		[
			"    Tag tag = tag_for_name(tag_name);\n    array_push(&scanner->tags, tag);\n",
			"    Tag tag = tag_for_name(tag_name);\n    lexer->mark_end(lexer);\n    const uint8_t state = tag_state_for(scanner, &tag, lexer);\n" +
			"    scanner->document_flags = (uint8_t)((scanner->document_flags & ~RAW_TEXT_START) |\n" +
			"                                        (tag.type == SCRIPT || tag.type == STYLE ? RAW_TEXT_START : 0));\n" +
			"    array_push(&scanner->tags, tag);\n    array_push(&scanner->tag_states, state);\n"
		],
		[
			"    if (scanner->tags.size > 0 && tag_eq(array_back(&scanner->tags), &tag)) {\n        pop_tag(scanner);\n" +
			"        lexer->result_symbol = END_TAG_NAME;\n    } else {\n        lexer->result_symbol = ERRONEOUS_END_TAG_NAME;\n    }\n",
			"    if (scanner->tags.size > 0 && tag_eq(array_back(&scanner->tags), &tag)) {\n" +
			"        pop_tag(scanner);\n        lexer->result_symbol = END_TAG_NAME;\n    } else {\n" +
			"        static const char *const END_BREAKOUT_NAMES[] = {\"BR\", \"P\"};\n" +
			"        if (context_is_foreign(current_context(scanner)) && tag_is_named(&tag, END_BREAKOUT_NAMES, 2)) {\n" +
			"            break_out_of_foreign(scanner);\n        }\n" +
			"        if (tag_is_named(&tag, END_BREAKOUT_NAMES, 1)) {\n            note_br_end_tag(scanner);\n        }\n" +
			"        lexer->result_symbol = ERRONEOUS_END_TAG_NAME;\n    }\n"
		],
		[
			"        if (scanner->tags.size > 0) {\n            pop_tag(scanner);\n            lexer->result_symbol = SELF_CLOSING_TAG_DELIMITER;\n        }\n",
			"        if (scanner->tags.size > 0) {\n" +
			"            const bool is_html = (scanner->tag_states.contents[scanner->tags.size - 1] & (XML_CONTRACT | NAMESPACE_MASK)) == NAMESPACE_HTML;\n" +
			"            if ((scanner->document_flags & RAW_TEXT_START) && !choose_reading(scanner, false, true)) {\n" +
			"                return false;\n            }\n" +
			"            if (choose_reading(scanner, false, is_html && !tag_is_void(array_back(&scanner->tags)))) {\n" +
			"                lexer->result_symbol = IGNORED_SELF_CLOSING_DELIMITER;\n                return true;\n            }\n" +
			"            pop_tag(scanner);\n            lexer->result_symbol = SELF_CLOSING_TAG_DELIMITER;\n        }\n"
		],
		[
			"((parent->type == HTML || parent->type == HEAD || parent->type == BODY) && lexer->eof(lexer))",
			"(lexer->eof(lexer) && choose_reading(scanner, parent->type == HTML || parent->type == HEAD || parent->type == BODY, true))"
		],
		[
			"    while (iswspace(lexer->lookahead)) {\n        skip(lexer);\n    }\n\n    switch (lexer->lookahead) {\n",
			// 元の読みへ切り替えた後は本文の先読を始めず，タグ毎に残りの本文を繰り返して読む事を避ける
			"    if (valid_symbols[TEXT_CONTENT] && scanner->tags.size > 0 && !(scanner->document_flags & ORIGINAL_READING) &&\n" +
			"        tag_has_text_content(scanner)) {\n" +
			"        while (iswspace(lexer->lookahead)) {\n            skip(lexer);\n        }\n" +
			"        if (lexer->lookahead == '<') {\n            return scan_text_content(scanner, lexer) && choose_reading(scanner, false, true);\n        }\n    }\n\n" +
			"    while (iswspace(lexer->lookahead)) {\n        skip(lexer);\n    }\n\n    switch (lexer->lookahead) {\n"
		],
		[
			"    array_delete(&scanner->tags);\n    ts_free(scanner);",
			"    array_delete(&scanner->tags);\n    array_delete(&scanner->tag_states);\n    ts_free(scanner);"
		]
	];
	// 上流のシリアライズと復元を纏めて置換する（上流の処理が変われば，未確認のスキャナーを生成せず失敗させる）
	const StorageStart = Scanner.indexOf("static unsigned serialize(Scanner *scanner, char *buffer) {\n");
	const StorageEnd = Scanner.indexOf("static String scan_tag_name(");
	if(
		StorageStart < 0 || StorageEnd < StorageStart ||
		Crypto.createHash("sha256").update(Scanner.slice(StorageStart, StorageEnd)).digest("hex") !== UpstreamStorageHash
	) throw new Error("HTML scanner shape mismatch at serialize");
	let Extended = Scanner.slice(0, StorageStart) + Helpers + Storage + Scanner.slice(StorageEnd);
	for(const [Original, Replacement] of Edits) {
		// 上流の処理が変われば，未確認のスキャナーを生成せず失敗させる
		if(Extended.split(Original).length != 2) throw new Error("HTML scanner shape mismatch at " + Original.split("\n")[0].trim());
		Extended = Extended.replace(Original, () => Replacement);
	}
	FileSystem.writeFileSync(Path.join(Output, "scanner.c"), Extended);
}
