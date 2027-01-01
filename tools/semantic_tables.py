#! /usr/bin/env python3
# 意味等価の検証が言語毎の正規化と構造の許可に使う表
from __future__ import annotations

SCRIPT_TYPES: set[str] = {
	"application/ecmascript",
	"application/javascript",
	"application/x-ecmascript",
	"application/x-javascript",
	"text/ecmascript",
	"text/javascript",
	"text/javascript1.0",
	"text/javascript1.1",
	"text/javascript1.2",
	"text/javascript1.3",
	"text/javascript1.4",
	"text/javascript1.5",
	"text/jscript",
	"text/livescript",
	"text/x-ecmascript",
	"text/x-javascript"
}

# キー→（`shavefmt` の `--lang` 識別子，`dumpast` の拡張子）
# `tsx` のみ ID と拡張子が相違する
LANGS: dict[str, tuple[str, str]] = {
	"c": ("c", "c"),
	"cpp": ("cpp", "cpp"),
	"csharp": ("csharp", "cs"),
	"java": ("java", "java"),
	"go": ("go", "go"),
	"rust": ("rust", "rs"),
	"kotlin": ("kotlin", "kt"),
	"swift": ("swift", "swift"),
	"php": ("php", "php"),
	"javascript": ("javascript", "js"),
	"typescript": ("typescript", "ts"),
	"tsx": ("typescriptreact", "tsx"),
	"ruby": ("ruby", "rb"),
	"python": ("python", "py"),
	"html": ("html", "html"),
	"css": ("css", "css"),
	"scss": ("scss", "scss")
}

# 意味に無関係な構造ラッパー（整形が付与・除去・結合する）
# 型を消し名前付子のみ昇格して透過する
# 内側の式（`binary` 等）は透過対象外なので演算子・結合は保持され，破壊は中身に残って捕捉される
# 波括弧は所属と束縛を確認した単一文本体だけを透過
# `return` 引数・メソッド呼出引数のラッパー（暗黙 `return` の `return E` ↔ `E` を同一視）
# 文末 `;` の有無を吸収
# `do` / `end` のループ本体ラッパー（`while c do end` の `do` 補完を吸収，本体が有れば昇格）
TRANSPARENT_WRAPPERS: set[str] = {"argument_list", "do", "expression_statement"}
# Ruby の修飾子形式の照合で本体から切り離す有効範囲
RUBY_MODIFIER_SCOPES: set[str] = {"block", "do_block", "lambda", "method", "singleton_method"}
# Ruby の被演算子の何れかを選んで結果とする演算子と，値を真偽の判定だけに用いる演算子・条件を持つ構文
RUBY_LOGICAL_OPERATORS: set[str] = {"&&", "and", "or", "||"}
RUBY_NEGATIONS: set[str] = {"!", "not"}

RUBY_CONDITION_OWNERS: set[str] = {
	"conditional",
	"elsif",
	"if",
	"if_modifier",
	"unless",
	"unless_modifier",
	"until",
	"until_modifier",
	"while",
	"while_modifier"
}

# 空文を省いても本体・ラベル・見出の所属を失わない文と宣言の並び
EMPTY_STATEMENT_LISTS: set[str] = {
	"annotation_type_body",
	"begin",
	"begin_block",
	"block",
	"block_body",
	"body_statement",
	"class_body",
	"colon_block",
	"compilation_unit",
	"compound_statement",
	"constructor_body",
	"declaration_list",
	"do",
	"else",
	"end_block",
	"ensure",
	"field_declaration_list",
	"interpolation",
	"module",
	"parenthesized_statements",
	"program",
	"source_file",
	"statement_block",
	"statement_list",
	"statements",
	"stylesheet",
	"then",
	"translation_unit"
}

# ラベル・節見出で始まり，文の並びが続く構文（値を矢印で続ける切替の枝を含めない）と，囲みを持たない文の並び（整形仕様 8.2）
HEADED_STATEMENTS: frozenset[str] = frozenset(
	(
		"case_clause",
		"case_statement",
		"colon_block",
		"communication_case",
		"default_case",
		"default_statement",
		"expression_case",
		"labeled_statement",
		"named_label_statement",
		"statement_list",
		"statements",
		"switch_block_statement_group",
		"switch_case",
		"switch_default",
		"switch_entry",
		"switch_section",
		"type_case"
	)
)

# 地の文のタグの中に在り得る，文・宣言を並べる本体の種類毎の，非空なら１文でも展開する親の種類（`None` は親に依らない，整形仕様 7.2.1，7.2.2）
# 其の他の親の本体は２文以上の時に展開し，値の中の文の並び（括弧・補間）は本体でない為に含めない
TAG_BODIES: dict[str, dict[str, frozenset[str]|None]] = {
	"php": {
		"case_statement": None,
		"colon_block": None,
		"compound_statement": None,
		"declaration_list": None,
		"default_statement": None,
		"enum_declaration_list": None,
		"program": None,
		"switch_block": None
	},
	"ruby": {
		"begin": frozenset(),
		"begin_block": frozenset(),
		"block_body": frozenset(),
		"body_statement": frozenset(("class", "method", "module", "singleton_class", "singleton_method")),
		"do": frozenset(),
		"else": frozenset(),
		"end_block": frozenset(),
		"ensure": frozenset(),
		"program": frozenset(),
		"then": frozenset()
	}
}

EMPTY_STATEMENT_TYPES: set[str] = {"empty_declaration", "empty_statement", "expression_statement", "global_statement"}

# 省略可能な波括弧を持つ言語と制御本体の所属
OPTIONAL_BODY_LANGS: set[str] = {
	"c",
	"cpp",
	"csharp",
	"h",
	"java",
	"php",
	"javascript",
	"javascriptreact",
	"typescript",
	"typescriptreact",
	"tsx"
}

BODY_BLOCKS: set[str] = {"block", "compound_statement", "statement_block"}

CONTROL_BODIES: set[str] = {
	"do_statement",
	"else_clause",
	"else_if_clause",
	"enhanced_for_statement",
	"for_each_statement",
	"for_in_statement",
	"for_range_loop",
	"fixed_statement",
	"for_statement",
	"foreach_statement",
	"if_statement",
	"labeled_statement",
	"lock_statement",
	"using_statement",
	"while_statement"
}

# 其の内側で束縛を完結する構文（切替の本体は各言語の仕様でブロックと同じ有効範囲を持ち，C++ の条件の宣言は其の文の中だけで有効）
BINDING_SCOPES: set[str] = BODY_BLOCKS | {
	"abstract_function_declarator",
	"anonymous_function",
	"anonymous_method_expression",
	"arrow_function",
	"class_body",
	"condition_clause",
	"declaration_list",
	"function_expression",
	"lambda",
	"lambda_expression",
	"switch_block",
	"switch_body"
}

LOOP_SCOPES: set[str] = {"for_each_statement", "for_in_statement", "for_statement", "foreach_statement"}

# 式の中に名前を導入する構文（文の宣言は種別名でも識別）
EXPR_BINDINGS: set[str] = {
	"declaration_expression",
	"declaration_pattern",
	"single_variable_designation",
	"type_definition",
	"var_pattern",
	"variable_designation"
}

# 空要素を持つ配列と分解の並び
ARRAY_LANGS: set[str] = {"javascript", "javascriptreact", "typescript", "typescriptreact", "tsx"}

# 本体の先頭に指示文列を持つ JavaScript の関数
DIRECTIVE_FUNCTIONS: set[str] = {
	"arrow_function",
	"function_declaration",
	"function_expression",
	"generator_function",
	"generator_function_declaration",
	"method_definition"
}

ARRAY_LISTS: set[str] = {"array", "array_pattern"}
# Python の組の種別（括弧の有無と位置で種別が変わり，`return (a, b)` と `return a, b` は同じ組）
PYTHON_TUPLES: set[str] = {"expression_list", "pattern_list", "tuple", "tuple_expression", "tuple_pattern"}
# 仮引数の並び（名前だけの仮引数１つは括弧を省ける：`(x) => x` と `x => x`）
PARAM_LISTS: set[str] = {"formal_parameters", "inferred_parameters", "parameter_list"}
# 仮引数１つを包むノード（型・既定値の無い名前だけなら名前と同じ）
PARAM_WRAPPERS: set[str] = {"parameter", "required_parameter"}

# 仮引数・実引数の列と其のラッパー（値の空の組・単位 `()` は含めない）
EMPTY_LISTS: set[str] = {
	"annotation_argument_list",
	"argument_list",
	"arguments",
	"attribute_argument_list",
	"formal_parameters",
	"lambda_declarator",
	"lambda_parameters",
	"method_parameters",
	"parameter_list",
	"parameters",
	"primary_constructor",
	"value_arguments"
}

# 空列を同じ呼出・生成・省略可能な宣言へ対応付ける所有構文
EMPTY_LIST_OWNERS: dict[str, set[str]] = {
	"annotation_argument_list": {"annotation"},
	"argument_list": {
		"call",
		"call_expression",
		"class_definition",
		"enum_constant",
		"invocation_expression",
		"method_invocation",
		"object_creation_expression",
		"yield"
	},
	"arguments": {
		"anonymous_class",
		"attribute",
		"call_expression",
		"function_call_expression",
		"member_call_expression",
		"new_expression",
		"nullsafe_member_call_expression",
		"object_creation_expression",
		"scoped_call_expression"
	},
	"attribute_argument_list": {"attribute"},
	"lambda_declarator": {"lambda_expression"},
	"lambda_parameters": {"lambda"},
	"method_parameters": {"method", "singleton_method"},
	"parameter_list": {"lambda_declarator"},
	"primary_constructor": {"class_declaration"},
	"value_arguments": {"call_suffix", "constructor_delegation_call", "constructor_invocation", "enum_entry"}
}

# 数値リテラルらしいノード型のヒント（文字列・シンボルは除外）
NUMERIC_HINTS: tuple[str, ...] = "bin", "decimal", "float", "hex", "imaginary", "int", "number", "oct", "rational", "scientific"
# 内部の空白其の物が値（意味）を持つ葉（文字列・ヒアドキュメントの本文等）
# 厳密にテキスト比較する
CONTENT_HINTS: tuple[str, ...] = "char", "content", "heredoc", "raw", "regex", "string"
# 通常の式として読み替えない未展開マクロのトークン列とパターン
RUST_TOKEN_TREES: tuple[str, ...] = "token_repetition", "token_repetition_pattern", "token_tree", "token_tree_pattern"

# 指定子毎の読込・評価を伴わずに束縛だけを作る，１つのインポートの中の名前付の指定子の並び（整形仕様 6.7 の並替の対象）
SPECIFIER_LISTS: dict[str, str] = {
	"javascript": "named_imports",
	"php": "namespace_use_group",
	"rust": "use_list",
	"tsx": "named_imports",
	"typescript": "named_imports"
}

# 指定子の並びへ至るインポートの宣言と其の部分
SPECIFIER_LIST_HOSTS: set[str] = {
	"import_clause",
	"import_statement",
	"namespace_use_declaration",
	"scoped_use_list",
	"use_declaration"
}

# 展開が送出・異常終了以外の制御移動と束縛を生成しない，又は異常終了する Rust の標準のマクロ（整形仕様 5.7 の登録）
RUST_REGISTERED_MACROS: set[str] = {
	"assert",
	"assert_eq",
	"assert_ne",
	"cfg",
	"column",
	"concat",
	"debug_assert",
	"debug_assert_eq",
	"debug_assert_ne",
	"env",
	"eprint",
	"eprintln",
	"file",
	"format",
	"format_args",
	"include_bytes",
	"include_str",
	"line",
	"matches",
	"module_path",
	"option_env",
	"panic",
	"print",
	"println",
	"stringify",
	"todo",
	"unimplemented",
	"unreachable",
	"vec",
	"write",
	"writeln"
}

# 上の標準のマクロの内，定数だけに展開し，一時値を作らない物
RUST_CONSTANT_MACROS: frozenset[str] = frozenset(
	("cfg", "column", "concat", "env", "file", "include_bytes", "include_str", "line", "module_path", "option_env", "stringify")
)

# 補助の処理系 (Swift) の構文ダンプで値を返さないアクセサーの種類（`TRANSFORM_FUNCTIONS` の `computed_setter`, `didset_clause`, `willset_clause` に当たる）
SWIFT_DUMP_VOID_ACCESSORS: frozenset[str] = frozenset(("didSet", "set", "willSet"))

# Swift の標準演算子の優先順位
# 未登録の演算子の結合は読み替えない
SWIFT_PRECEDENCE: dict[str, int] = {
	"!=": 30,
	"%": 80,
	"&": 80,
	"&*": 80,
	"&+": 70,
	"&-": 70,
	"&<<": 90,
	"&>>": 90,
	"&&": 20,
	"*": 80,
	"+": 70,
	"-": 70,
	"...": 50,
	"..<": 50,
	"/": 80,
	"<": 30,
	"<<": 90,
	"<=": 30,
	"==": 30,
	">": 30,
	">=": 30,
	">>": 90,
	"??": 40,
	"^": 70,
	"|": 70,
	"||": 10
}

SWIFT_BINARY: set[str] = {
	"additive_expression",
	"bitwise_operation",
	"comparison_expression",
	"conjunction_expression",
	"disjunction_expression",
	"equality_expression",
	"infix_expression",
	"multiplicative_expression",
	"nil_coalescing_expression",
	"range_expression"
}

DOC_DEFINITIONS: frozenset[str] = frozenset(
	(
		"class_declaration",
		"class_definition",
		"class_specifier",
		"constructor_declaration",
		"declaration",
		"enum_declaration",
		"field_declaration",
		"function_declaration",
		"function_definition",
		"function_item",
		"interface_declaration",
		"lexical_declaration",
		"method",
		"method_declaration",
		"method_definition",
		"method_elem",
		"module",
		"property_declaration",
		"singleton_method",
		"struct_declaration",
		"struct_specifier",
		"type_alias_declaration",
		"type_declaration",
		"variable_declaration"
	)
)

# 型・メンバー・最上位の宣言を，チェッカー自身の認識表で対応付ける
DOC_DEFINITION_EXTRAS: dict[str, frozenset[str]] = {
	"c": frozenset(("enum_specifier", "enumerator", "preproc_include", "type_definition")),
	"cpp": frozenset(
		(
			"alias_declaration",
			"enum_specifier",
			"enumerator",
			"namespace_definition",
			"preproc_include",
			"type_definition",
			"using_declaration"
		)
	),
	"csharp": frozenset(
		(
			"conversion_operator_declaration",
			"delegate_declaration",
			"destructor_declaration",
			"enum_member_declaration",
			"local_function_statement",
			"namespace_declaration",
			"operator_declaration",
			"record_declaration",
			"using_directive"
		)
	),
	"java": frozenset(
		(
			"annotation_type_declaration",
			"compact_constructor_declaration",
			"enum_constant",
			"import_declaration",
			"package_declaration",
			"record_declaration"
		)
	),
	"go": frozenset(("const_declaration", "import_declaration", "var_declaration")),
	"rust": frozenset(
		(
			"const_item",
			"enum_item",
			"enum_variant",
			"field_declaration",
			"impl_item",
			"macro_definition",
			"mod_item",
			"source_file",
			"struct_item",
			"trait_item",
			"type_item",
			"union_item",
			"use_declaration"
		)
	),
	"kotlin": frozenset(("import_header", "object_declaration", "secondary_constructor", "type_alias")),
	"swift": frozenset(
		(
			"associatedtype_declaration",
			"deinit_declaration",
			"directive",
			"enum_entry",
			"import_declaration",
			"init_declaration",
			"protocol_declaration",
			"typealias_declaration"
		)
	),
	"php": frozenset(("const_declaration", "enum_case", "namespace_use_declaration", "trait_declaration")),
	"javascript": frozenset(("field_definition", "generator_function_declaration", "import_statement")),
	"typescript": frozenset(("generator_function_declaration", "import_statement", "public_field_definition")),
	"tsx": frozenset(("generator_function_declaration", "import_statement", "public_field_definition")),
	"ruby": frozenset(("class",))
}

DOC_BODIES: frozenset[str] = frozenset(
	(
		"accessor_list",
		"annotation_type_body",
		"arrow_expression_clause",
		"block",
		"body_statement",
		"class_body",
		"compound_statement",
		"computed_property",
		"declaration_list",
		"enum_body",
		"enum_class_body",
		"enum_declaration_list",
		"enum_member_declaration_list",
		"enumerator_list",
		"field_declaration_list",
		"function_body",
		"interface_body",
		"interface_type",
		"object_type",
		"protocol_body",
		"statement_block",
		"willset_didset_block"
	)
)

DOC_FRAMES: frozenset[str] = frozenset(
	(
		"declaration",
		"do_statement",
		"expression_statement",
		"field_declaration",
		"if_statement",
		"lexical_declaration",
		"macro_definition",
		"macro_invocation",
		"property_declaration",
		"return_statement",
		"throw_statement",
		"variable_declaration"
	)
)

DOC_CONTAINERS: frozenset[str] = frozenset(("initializer_list", "literal_value", "object", "object_literal"))
# 属性・値・逐語領域として既に比較する経路
DOC_OTHER_PATHS: frozenset[str] = frozenset(("python", "json", "jsonc", "html", "css", "scss"))

# 言語を限るドキュメントの記法 (`///`, `//!`, `/*!`, `/**`) を持つ言語（整形仕様 4.2 の `TripleSlashLine`，`SlashBangLine`，`StarBangBlock`，`DoubleStarBlock`，TypeScript の `///` はディレクティブ，Go は一般の囲みをドキュメントに使う）
DOC_NOTATION_LANGS: dict[str, frozenset[str]] = {
	"///": frozenset(("c", "cpp", "csharp", "h", "java", "rust", "swift")),
	"//!": frozenset(("c", "cpp", "h", "rust")),
	"/*!": frozenset(("c", "cpp", "h", "rust", "scss")),
	"/**": frozenset(
		(
			"c",
			"cpp",
			"csharp",
			"go",
			"h",
			"java",
			"javascript",
			"javascriptreact",
			"kotlin",
			"php",
			"rust",
			"swift",
			"tsx",
			"typescript",
			"typescriptreact"
		)
	)
}

# 囲みのドキュメントと同じ形式の行のドキュメントを持つ言語（Java の `///` は Markdown の別の形式）
LINE_DOC_FORM_LANGS: frozenset[str] = frozenset(("c", "cpp", "csharp", "go", "h", "rust", "swift"))
# 囲みのコメントをネスト出来る言語
NESTED_BLOCK_LANGS: frozenset[str] = frozenset(("kotlin", "rust", "swift"))

# 返戻と宣言の変換を照合する構文の登録
TRANSFORM_FUNCTIONS: dict[str, set[str]] = {
	"c": {"function_definition"},
	"cpp": {"function_definition"},
	"h": {"function_definition"},
	"csharp": {
		"accessor_declaration",
		"constructor_declaration",
		"conversion_operator_declaration",
		"destructor_declaration",
		"local_function_statement",
		"method_declaration",
		"operator_declaration"
	},
	"java": {"compact_constructor_declaration", "constructor_declaration", "method_declaration", "static_initializer"},
	"go": {"function_declaration", "method_declaration"},
	"rust": {"function_item"},
	"kotlin": {"function_declaration", "secondary_constructor", "setter"},
	"swift": {
		"computed_init",
		"computed_setter",
		"deinit_declaration",
		"didset_clause",
		"function_declaration",
		"init_declaration",
		"willset_clause"
	},
	"php": {"function_definition", "method_declaration"},
	"javascript": {"function_declaration", "generator_function_declaration", "method_definition"},
	"typescript": {"function_declaration", "generator_function_declaration", "method_definition"},
	"tsx": {"function_declaration", "generator_function_declaration", "method_definition"},
	"ruby": {"method", "singleton_method"},
	"python": {"function_definition"}
}

TRANSFORM_BODIES: set[str] = {
	"block",
	"body_statement",
	"compound_statement",
	"constructor_body",
	"function_body",
	"statement_block"
}

TRANSFORM_SEQUENCES: set[str] = TRANSFORM_BODIES | {"else", "statement_list", "statements", "then"}

# 前処理の条件の枝
PREPROCESSOR_BRANCHES: frozenset[str] = (
	frozenset(("preproc_elif", "preproc_elifdef", "preproc_else", "preproc_if", "preproc_ifdef"))
)

# 名前を持たない関数と，関数と同じ本体を持つ静的初期化ブロック・プロパティーのフック（本体の宣言は関数内の宣言として統合し，返戻は補完しない）
TRANSFORM_ANONYMOUS_FUNCTIONS: frozenset[str] = frozenset(
	(
		"anonymous_function",
		"anonymous_function_creation_expression",
		"anonymous_method_expression",
		"arrow_function",
		"class_static_block",
		"closure_expression",
		"func_literal",
		"function",
		"function_expression",
		"generator_function",
		"lambda_expression",
		"lambda_literal",
		"property_hook"
	)
)

TRANSFORM_TYPE_BODIES: frozenset[str] = frozenset(("class_body", "object_literal"))

# 実引数に取る定義の可視性を変える呼出の名前（製品の `GrammarProfile` の `Word::VisibilityCall` と同じ語）
# 実引数が定義１つだけの呼出は，他言語の可視性の修飾と同じく定義の一部とし，其の前の説明は定義へ所属する（整形仕様 2.6，8.1）
VISIBILITY_CALLS: dict[str, frozenset[str]] = {
	"ruby": frozenset(("module_function", "private", "private_class_method", "protected", "public", "public_class_method"))
}

TRANSFORM_RETURNS: set[str] = {
	"control_transfer_statement",
	"jump_expression",
	"return",
	"return_expression",
	"return_statement"
}

TRANSFORM_DECLARATORS: dict[str, set[str]] = {
	"declaration":
	{"array_declarator", "function_declarator", "identifier", "init_declarator", "pointer_declarator", "reference_declarator"},
	"field_declaration": {
		"array_declarator",
		"attributed_declarator",
		"bitfield_declarator",
		"field_identifier",
		"function_declarator",
		"pointer_declarator",
		"reference_declarator",
		"variable_declarator"
	},
	"const_declaration": {"const_element"},
	"constant_declaration": {"variable_declarator"},
	"function_static_declaration": {"static_variable_declaration"},
	"let_declaration": {"identifier"},
	"lexical_declaration": {"variable_declarator"},
	"local_variable_declaration": {"variable_declarator"},
	"variable_declaration": {"variable_declarator"}
}

# 最上位を覆う回復エラーの中で，独立に読み直せる構文単位（宣言・定義・前処理・文）
C_ERROR_UNITS: tuple[str, ...] = (
	"break_statement",
	"continue_statement",
	"declaration",
	"do_statement",
	"enum_specifier",
	"expression_statement",
	"for_statement",
	"function_definition",
	"goto_statement",
	"if_statement",
	"linkage_specification",
	"preproc_call",
	"preproc_def",
	"preproc_function_def",
	"preproc_if",
	"preproc_ifdef",
	"preproc_include",
	"return_statement",
	"struct_specifier",
	"switch_statement",
	"type_definition",
	"union_specifier",
	"while_statement"
)

# 最上位を覆う回復エラーの中で本体の中の構文と読まれた物の，単独で読んだ時の種別（原文の波括弧の対の外に在る時だけ単位とする）
C_ERROR_UNIT_READINGS: dict[str, tuple[str, ...]] = {
	"field_declaration": ("class_specifier", "declaration", "enum_specifier", "struct_specifier", "union_specifier")
}

CPP_ERROR_UNITS: frozenset[str] = frozenset(
	(
		"alias_declaration",
		"class_specifier",
		"concept_definition",
		"export_declaration",
		"import_declaration",
		"module_declaration",
		"namespace_alias_definition",
		"namespace_definition",
		"static_assert_declaration",
		"template_declaration",
		"template_instantiation",
		"using_declaration"
	)
) # 単独で完全に読める場合だけ回復エラーから取り出す C++ の宣言

# 定義の見えない空のマクロを使うテストケースの，マクロの名前（実引数を取る物は `()` を付ける）
# テストケースの書手が，本文に現れない定義を宣言する表で，製品の読取とは独立に決める
UNSEEN_MACRO_CASES: dict[str, tuple[str, ...]] = {
	"c/declaration_macro_heads": ("BETA", "EPSILON()", "THETA()"),
	"c/declaration_macros": ("alpha", "beta()"),
	"c/definition_after_missing_terminator": ("constructor",),
	"c/macro_body_statement": ("APPLY()", "GUARD()", "VISIT()", "WALK()"),
	"c/macro_item": ("GUARD", "LOCK()", "UNLOCK()"),
	"c/macro_item_documentation": ("API", "EXPORT()"),
	"c/macro_line_statement": ("CHECK()", "GUARD", "LEAD()", "TAIL", "TEXT()"),
	"cpp/declaration_macros": ("alpha", "beta()"),
	"cpp/macro_class_enum_member": (
		"ALPHA",
		"CHECK",
		"DECLARE",
		"EXPOSE",
		"FORBID_COPY()",
		"MARK",
		"META",
		"SIGNALS",
		"TAG",
		"api",
		"exported",
		"fast",
		"register_item()",
		"register_pair()"
	),
	"cpp/macro_item": ("ALPHA", "BETA()", "DELTA()", "GAMMA()", "LOCK()", "UNLOCK()", "hooks", "slots")
}

# 宣言の修飾語と読む位置の親（ポインター・参照の宣言子は其の内側の関数宣言子の回復だけを扱う）
DECLARATION_MACRO_OWNERS: tuple[str, ...] = "declaration", "field_declaration", "function_definition"
DECLARATION_MACRO_DECLARATORS: tuple[str, ...] = "pointer_declarator", "reference_declarator"

# 解析用の属性へ読み替えない C / C++ の予約語・組込型の綴り
C_FAMILY_WORDS: frozenset[str] = frozenset(
	"_Alignas _Alignof _Atomic _Bool _Complex _Generic _Imaginary _Noreturn _Static_assert _Thread_local alignas alignof asm auto "
	"bool break case catch char char16_t char32_t char8_t class co_await co_return co_yield concept const const_cast consteval "
	"constexpr constinit continue decltype default delete do double dynamic_cast else enum explicit export extern false float for "
	"friend goto if inline int long mutable namespace new noexcept nullptr operator private protected public register "
	"reinterpret_cast requires restrict return short signed sizeof static static_assert static_cast struct switch template this "
	"thread_local throw true try typedef typeid typename typeof union unsigned using virtual void volatile wchar_t while".split()
)

# 宣言の並びを成す構文（入力側の宣言の境界の修復の対象の親）
DECLARATION_SEQUENCES: frozenset[str] = (
	frozenset(("compound_statement", "declaration_list", "field_declaration_list", "translation_unit")) | PREPROCESSOR_BRANCHES
)
