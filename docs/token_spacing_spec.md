# Shave Format トークン間空白仕様

本書は，投影・構文正規化後に `Canonicalizer` がトークンの役割から密着・空白を決める規則を定める．

整形全体の契約は [整形仕様](formatter_spec.md)，書式と表記は [コーディング規約](../CODING_STANDARDS.md) が定める．文書の優先順位，規定の表現，用語，適合及び改訂は整形仕様第１章に従う．

---

# 目次

- **[第１章 決定手順](#第１章-決定手順)**
	- [1.1 境界の表現](#11-境界の表現)
	- [1.2 判定の優先順位](#12-判定の優先順位)
	- [1.3 構文木から構文上の役割への対応](#13-構文木から構文上の役割への対応)
- **[第２章 構文上の役割別規則](#第２章-構文上の役割別規則)**
	- [2.1 演算子](#21-演算子)
	- [2.2 コロン](#22-コロン)
	- [2.3 カンマとセミコロン](#23-カンマとセミコロン)
	- [2.4 括弧と呼出](#24-括弧と呼出)
	- [2.5 語と後続トークン](#25-語と後続トークン)
	- [2.6 宣言と型の境界](#26-宣言と型の境界)
	- [2.7 式と呼出の境界](#27-式と呼出の境界)
- **[第３章 本文と前処理の境界](#第３章-本文と前処理の境界)**
	- [3.1 リテラルと補間](#31-リテラルと補間)
	- [3.2 JSX と HTML](#32-jsx-と-html)
	- [3.3 CSS と SCSS](#33-css-と-scss)
	- [3.4 プリプロセッサーディレクティブとマクロ](#34-プリプロセッサーディレクティブとマクロ)
- **[第４章 受入テスト](#第４章-受入テスト)**
	- [4.1 合格条件](#41-合格条件)

---

# 第１章 決定手順

## 1.1 境界の表現

| 表現 | 意味 | 中間表現への反映 |
|---|---|---|
| 密着 | 当該境界へ生成する空白を置かない． | トークン又は断片を直に続ける |
| 空白 | 同行のトークンを空白１個で区切る． | `Space` |
| 必須改行 | 構文・意味・構造に依って行を分ける． | `HardBreak` 又は対応する必須の展開形 |
| 選択可能な改行 | 平坦形と展開形の何方も合法で，行分割の候補に為る． | 両方の表現を持つ `SoftBreak` と所属する `Group` |
| 内容の保持 | 値又は照合対象の空白を含む内容を再現する． | 意味を表すトークン・境界又は `Verbatim` |

## 1.2 判定の優先順位

次の順で境界を決める．

1. 逐語領域，文境界，必須の密着・空白・改行禁止等の意味保存条件を守る．
2. 投影済の構文上の役割と制約から，コロン・演算子・括弧・宣言・本文等の共通規則を適用する．
3. 残る通常の境界を空白とする．

規則は境界の役割と必要な事実でインデックス化し，該当する規則だけを上記の順で評価する．同じ結果の定義は共有し，同順位で相反する定義は定義時の不整合とする．

役割固有の規則は，其の前提と為る事実が揃う場合だけ適用する．トークン列と意味を持つ境界が確定した通常の境界では，役割固有の事実を欠いても，第３段階を適用する．トークン列又は意味を持つ境界其の物を確定出来ない場合は，整形仕様 5.3, 5.4 に従う．

トークンの融合を防ぐ為に括弧が必要な場合は，構文正規化又は中間表現の合法な選択肢として表す．

## 1.3 構文木から構文上の役割への対応

以下のノード名は `GrammarProfile` の投影対応を作るデータである．名称・親子関係の検証とパーサーの識別子への対応付は，整形仕様 5.3 に従う．同じ役割を表す複数のノード名は共通の構文事実へ投影し，トークンの境界毎に型名の文字列比較又は祖先の再探索を行わない．

| 入力側のノード名の例 | 投影する役割・区別 |
|---|---|
| `binary_expression`, `additive_expression`, `multiplicative_expression`, `binary_operator`, `conjunction_expression`, `disjunction_expression`, `boolean_operator` | 演算子，左右の被演算子，言語別の結合 |
| `equality_expression`, `comparison_expression`, `comparison_operator`, `as_expression`, `is_expression`, `is_pattern_expression` | 比較・型演算と，型引数等との区別 |
| `assignment`, `assignment_expression`, `assignment_statement`, `augmented_assignment`, `augmented_assignment_expression`, `compound_assignment_expr`, `operator_assignment` | 代入・複合代入と，型注釈等の別の区切 |
| `conditional`, `conditional_expression`, `conditional_type`, `ternary_expression`, `elvis_expression` | 三項・条件型・エルビス |
| `arrow_function`, `match_arm`, `switch_expression_arm`, `lambda_expression`, `lambda_literal`, `function_type` | アローの役割と前後の構文，内部の記号とアローの区別 |
| `send_statement`, `short_var_declaration`, `range_clause`, `named_expression` | Go の送信・束縛，Python の代入式等 |
| `unary_expression`, `pointer_expression`, `prefix_unary_expression`, `reference_expression`, `not_operator` | 前置の記号又は語 |
| `postfix_expression`, `postfix_unary_expression`, `update_expression`, `inc_statement`, `dec_statement`, `non_null_expression` | 前置・後置，式・文，型の記号との区別 |
| `range`, `range_expression`, `range_pattern`, `open_end_range_expression`, `open_start_range_expression` | 両側又は片側の範囲 |
| `pair`, `dict_pattern`, `field_initializer`, `keyed_element`, `dictionary_literal`, `dictionary_type`, `value_argument`, `attribute`, `pattern` | キー・値・名前付実引数・パターンのコロン |
| `property_signature`, `public_field_definition`, `type_annotation`, `parameter`, `class_parameter`, `variable_declaration`, `function_declaration` | フィールド・仮引数・変数・戻値の型注釈 |
| `typed_parameter`, `typed_default_parameter`, `keyword_parameter`, `keyword_pattern` | 型注釈，既定値，キーワード仮引数・パターン．コロンの無い形も含む． |
| `field_declaration`, `let_declaration`, `const_item`, `static_item`, `trait_bounds` | Rust の型注釈・束縛・境界 |
| `inheritance_constraint`, `associatedtype_declaration`, `type_parameter`, `enum_type_parameters`, `lambda_parameter` | Swift の制約・関連型・仮引数等 |
| `base_class_clause`, `base_list`, `field_initializer_list`, `for_range_loop`, `enhanced_for_statement`, `class_declaration`, `protocol_declaration` | 継承・初期化子・範囲反復と，型制約のコロンとの区別 |
| `class_definition`, `function_definition`, `if_statement`, `elif_clause`, `else_clause`, `for_statement`, `while_statement`, `match_statement`, `case_clause`, `with_statement`, `try_statement`, `except_clause`, `finally_clause` | Python の本体境界 |
| `lambda` | Python の式本体等と，通常の複合文の本体との区別 |
| `case_statement`, `default_statement`, `default_case`, `expression_case`, `type_case`, `communication_case` | 節見出と本体 |
| `labeled_statement`, `switch_block_statement_group`, `switch_label`, `switch_case`, `switch_default`, `switch_section`, `switch_entry`, `access_specifier` | ラベル・節・アクセスセクション |
| `arguments`, `argument_list`, `parameters`, `array`, `object`, `hash`, `dictionary`, `interface_body`, `enum_body`, `initializer_list`, `literal_value` | 要素の並び，区切及び本体との区別 |
| `block`, `compound_statement`, `statement_block`, `class_body`, `function_body` | 本体の種類・文数・ラッパーの必要性 |
| `composite_literal`, `compound_literal_expression`, `interface_type`, `struct_type` | 型と値の境界，空の型本体 |
| `member_expression`, `field_expression`, `navigation_expression`, `navigation_suffix`, `scoped_identifier`, `qualified_identifier`, `directly_assignable_expression`, `optional_chain` | 後置参照・名前の修飾・任意の連鎖 |
| `member_access_expression`, `nullsafe_member_access_expression`, `nullsafe_member_call_expression`, `call_expression` | メンバー参照・呼出と，同じテキストの他の演算との区別 |
| `template_argument_list`, `template_parameter_list`, `type_argument_list`, `type_arguments`, `type_parameter_list`, `type_parameters` | 型引数・型仮引数の囲みと要素 |
| `start_tag`, `end_tag`, `self_closing_tag`, `jsx_opening_element`, `jsx_closing_element`, `jsx_self_closing_element`, `jsx_attribute`, `jsx_expression` | タグ・属性・式・本文の境界 |
| `string_literal`, `string`, `quoted_attribute_value`, `char_literal`, `character_literal`, `template_string`, `interpolation`, `template_substitution` | 内容と囲み，独立して整形出来る補間式 |
| `preproc_def`, `preproc_if`, `preproc_ifdef`, `preproc_function_def` | ディレクティブ・条件・マクロの構造 |
| `lifetime`, `macro_invocation`, `macro_definition`, `dynamic_type`, `reference_type`, `self_parameter` | Rust のライフタイム・マクロ・参照・型の語 |
| `attribute_declaration`, `spread_parameter`, `check_expression`, `annotation`, `file_annotation`, `use_site_target`, `jump_expression` | 属性，可変長引数，Kotlin の複合演算・アノテーション・ラベル |
| `long_literal`, `real_literal`, `unsigned_literal` | 数値本体と合法な接尾辞 |
| `disjunctive_normal_form_type`, `intersection_type`, `type_list`, `union_type`, `reference_assignment_expression`, `attribute_group`, `namespace_name`, `qualified_name`, `variable_name` | PHP の型・参照・属性・不可分な名前 |
| `hash_splat_argument`, `hash_splat_parameter`, `block_argument`, `string_array`, `symbol_array` | Ruby の展開・ブロック実引数・内容の並び |
| `declaration`, `feature_query`, `class_selector`, `class_name`, `id_selector`, `color_value`, `pseudo_class_selector`, `pseudo_element_selector` | CSS / SCSS の宣言・値・セレクター |
| `child_selector`, `adjacent_sibling_selector`, `sibling_selector`, `placeholder`, `nesting_selector` | CSS / SCSS の結合子，SCSS の記号 |

対応表は言語・子の位置・投影した事実と併用し，空白の決定には本書第２章，第３章の規則を用いる．

---

# 第２章 構文上の役割別規則

## 2.1 演算子

| 役割 | 空白 | 代表例・条件 |
|---|---|---|
| 二項の算術・連結・比較・論理・ビット・シフト・メンバーポインター・束縛・送信 | 前後 | `a + b`, `a ** b`, `a // b`, `a < b`, `a && b`, `a and b`, `a << b`, `$a . $b`, `obj .* ptr`, `x := value`, `ch <- value` |
| 三項 | `?` と `:` の前後 | `c ? a : b` |
| `null` 合体・エルビス | 演算子全体の前後 | `a ?? b`, `a ?: b`. `?:` の内部は分断しない． |
| 型の比較・変換・包含 | 語又は演算子全体の前後 | `x as T`, `x is T`, `x !in xs`, `!is`, `x instanceof T` |
| 型の合併・交差 | 前後を密着 | `A\|B`, `A&B`, `(A&B)\|null`. 型の構成要素を結ぶ記号とし，値のビット演算及び参照・借用の単項記号と区別する． |
| ラムダ・分岐・戻値型等のアロー | 前後 | `(x, y) => x + y`, `x -> x`, `fn f() -> T`. メンバー参照の `->` と区別する． |
| 前置の記号 | 対象へ密着 | `!x`, `-x`, `~x`, `*p`, `&x`, `++i`, `...xs`, `**opts`, `*args`, `**kwargs`, `<-ch`, `~C`, `?int`, `-readonly` |
| 前置の語 | 被演算子の前を区切る | `not x`, `await value`, `delete value`. 専用の括弧構文は本書 2.5 に従う． |
| 後置の記号 | 被演算子へ密着 | `i++`, `x!`, `x!!`, `expr?`, `Args...`. 記号の合法性と役割を言語毎に確定する． |
| メンバー参照・スコープ・安全呼出 | 左の被演算子と記号の間，記号と後続の間を密着 | `obj.member`, `ptr->member`, `obj?.member`, `std::name`, `obj&.method`, `$obj?->method()` |
| 記号の範囲 | 両側の値へ密着 | `a..b`, `a...b`, `a..=b`, `a..<b`. 語で表す範囲の区切とは区別する． |

記号の単項同士が `--` / `++` / `&&` / `!~` / `!!` 等の別トークンへ融合して読みが変わる場合は，内側の単項式を括弧で包む (`-(-x)`)（規約 3.5，整形仕様 6.4）．

小数点も指数も持たない１０進整数と直後のメンバー参照の `.` が１つの数値のトークンへ融合する場合は，間に空白１個を置く (`1 .toString()`, `6 .real`)．

| 言語 | 対象 | 形・条件 |
|---|---|---|
| C / C++ / C# / Java / PHP 等 | 型変換と値 | 構文の役割が型変換である `(int)x` 等では，型の閉じと値を密着させる． |
| C# / Kotlin / Swift | 型の接尾記号 | `int?`, `Int?`, `Foo!`. 型注釈の内側を二項演算として広げない． |
| Ruby | ラムダのアロー | `->(&b) {}` 等，残した仮引数の括弧は `->` へ密着させる． |

等号の空白は規約 3.5 の「等号の役割」に従い，投影済の役割から該当する規則を選ぶ．

## 2.2 コロン

コロンは用途で分類する．

| 用途 | 前 | 後 | 代表例 |
|---|---|---|---|
| 型注釈・フィールド・仮引数・戻値型，辞書・オブジェクト・キー付要素・名前付実引数，型仮引数と関連型の制約，Python のラムダ，CSS の宣言・特性の条件 | 密着 | 空白 | `x: T`, `fun f(): Int`, `pub x: i32`, `unsigned a: 3`, `key: value`, `f(name: value)`, `[String: Int]`, `T: Protocol`, `associatedtype X: Y`, `: Clone + Debug`, `lambda x: x`, `property: value`, `(prop: value)` |
| 継承・範囲反復・C++ の初期化子 | 空白 | 空白 | `class A : B`, `for(int x : xs)`, `Foo() : x(1)` |
| ラベル・節見出 | 密着 | 規約 3.1, 3.2, 8.6 の本体の配置に従う． | `case 1:`, `default:`, `label:`, `public:` |
| モジュール名と分割の結合 | 密着 | 密着 | `export module A.B:C;` |
| 宣言の語に続く分割・非公開の断片 | 空白 | 密着 | `import :Base;`, `module :private;` |
| Kotlin のアノテーションの適用先 | 密着 | 密着 | `@file:JvmName("Name")` |
| PHP / Python の本体の開始 | 密着 | 規約 3.2, 3.3 の本体の配置に従う． | `if($x):`, `if x:`, `def f():` |
| Ruby のキーワード仮引数 | 密着 | 値が続く時だけ空白 | `name:`, `age: 0` |
| CSS の擬似クラス・擬似要素 | 密着 | 密着 | `:hover`, `::before` |

区切の後に値が無い場合，又は改行・閉トークンへ続く場合は，空の値の為の余分な空白を生成しない．

## 2.3 カンマとセミコロン

カンマとセミコロンの前は密着させ，同じ行に次の要素が続く時は後へ空白１個を置く (`f(a, b)`)．処理本体を囲む波括弧の内側の空白は本書 2.4 に従う．

カンマ・セミコロンの追加・除去は，整形仕様 6.2（文終端・末尾カンマ・単一要素のタプル・TSX の型仮引数・配列の空要素等）と行分割仕様 2.4（Go の `IfBroken` のカンマ）に従う．

## 2.4 括弧と呼出

| 境界 | 規則 | 代表例・条件 |
|---|---|---|
| `(`／`[`／`{` の直後，`)`／`]`／`}` の直前（次の２行に当たる波括弧を除く） | 密着 | `f(x)`, `a[i]`, `$s{0}`, `{key: value}`, `import {a} from "b"`, JSX の式 `{value}`，文字列の補間 `${value}`, `#{value}`，空の `{}` |
| 同行で空でない処理本体（ラムダ・クロージャー・ブロック等）を囲む `{ ... }` | 内側へ空白１個 | `{ \|x\| {key: x} }`. 役割は対毎に，其の対自体が囲む構文だけから判定し，空か否かはコメントを除いて判定する（規約 3.7）． |
| 対の役割を確定出来ないトークン列（本書 3.4）の，同行で空でない `{ ... }` | 内側へ空白１個 | `alpha!({ beta })` |
| 仮引数を囲む `\|` の内側 | 密着 | `\|a, b\|`, `\|\|` |
| 呼出・パターンの対象（型・名前を省いて対象を兼ねる語を含む），宣言の名前（型仮引数の並びを含む），関数型の戻値型，ラムダの捕捉又はインラインアセンブリーの被演算子の制約と，続く実引数・仮引数・要素・被演算子の `(` | 密着 | `f(x)`, `g()(1)`, `(() => { ... })()`, `(*T)(p)`, `Make<int>()`, `F[T any](x T)`, `Point(i32, i32)`, `new()`, `void(int)`, `[](int x)`, `"=r"(y)`. 同じテキストでも型・式の別のラッパーは区別する． |
| 添字の対象と `[` / `{` | 密着 | `a[i]`, `$s{0}` |
| 構築・パターンの対象，宣言する名前・宣言子と，続く値・パターンの並びの `{` | 密着 | `T{1}`, `T{x: 1}`, `(T){1}`, `new T{1}`, `new int[]{1}`, `int x{1}`. 対象を持たない並び (`= {1}`, `return {1}`, `new {X = 1}`) と，マクロの置換に依って型・関数の本体とも読める並び (`class A B {}`) は此の行に当たらない． |
| 型本体の開始 | 前の語と `{` を区切る． | `struct {}`, `interface {}`. メンバーの有無で変えない． |
| 型引数・型仮引数の括弧 | 内側と，前の名前・型を密着 | `Name<T>`, `list[int]`, `F[T]`. 内側のカンマは要素区切として扱う． |
| 配列・スライス・対応表の型と宣言子の次元の括弧 | 括弧と，前の型・宣言子の名前及び後の要素型を密着 | `int[]`, `a[3]`, `[]int`, `[2]int` |
| 呼出で名前の前に置く型引数 | 型引数を閉じる括弧と名前を密着 | `obj.<T>f()` |

Ruby の括弧無呼出で，最初の実引数が括弧で始まる形 (`p (1..6).to_a`) は，呼出名の後を空白で区切る．

## 2.5 語と後続トークン

制御構文が条件等を括弧で包む言語では，制御語と其の構文の `(` を密着させる (`if(x)`, `for(...)`, `catch(...)`, `if constexpr(x)`)．後続の括弧が条件の一部である場合は，語と式を区切る．

`return`, `throw`, `yield`, `await`, `delete`, `new`, `case`, `of` 等の後続の式・型・パターンを取る語と其の後続（型の中に書く，`new` を持つコンストラクターの型・シグネチャの仮引数の並びを含む）は，本節の表及び本書 2.4 に当たる物を除き，括弧で始まる値でも空白で区切る (`return (a, b)`, `new (x: number) => T`, `new (x: number)`)．語と，其の後の呼出の対象の間に置く並びも後続として区切る (`new (buffer) int(2)`)（規約 3.7）．宣言する名前の並びを包む括弧と，宣言する名前の前に其の兄弟として置くレシーバーの括弧は，前の語と区切る (`var (a, b)`, `const (`, `func (p Point) Size()`)．語と直後の括弧の境界の内，本書の他の規則に当たらず，語の構文が語の直後に置く括弧・次元・仮引数の並び・型仮引数の並びに当たる物は密着させる (`function(x)`, `func(int)`, `new[]{1}`, `delete[] p`, `class<T>`, `decltype(x)`, `template<class T>`, `for<'a>`)（規約 3.7）．

| 文脈 | 形・条件 |
|---|---|
| 修飾・属性・ライフタイム等と，其れが修飾する，括弧で始まる型・ラムダ・メンバー | `suspend () -> Unit`, `async (x) => x`, `-readonly [K in keyof T]`, `@escaping (Int) -> Void`, `&'a (i32, i32)` |
| 語へ付いて其の構文の種類を表す記号 | `function* gen()`, `function*()`, `yield* xs`, `except* E`, `sizeof...(Ts)`. 記号を語へ密着させ，記号と後続の名前・値を区切り，語の構文が記号の後に置く括弧へは密着させる．名前の位置を占める記号 (`import * as x`, `export * from "m"`) は名前と同じく区切る． |
| 演算子関数の名前 | `operator+`, `operator[]`, `operator""_x`. 式で名前として使う演算子関数の名前は，語と記号の演算子を密着させる． |
| 属性・アノテーション・コンパイル時の式を始める記号 | `@Override`, `@Sendable`, `#[derive(Debug)]`, `#![allow(x)]`, `#available(iOS 15, *)`. 記号と名前・括弧を分断しない． |
| C / C++ の `sizeof` | `sizeof(X)` |
| Ruby の `defined?` | `defined?(x)` |
| Ruby の `not` | 専用構文の括弧として受理される，被演算子の全体を囲む括弧は密着させ (`not(x)`)，其の他の括弧は区切る (`not (a + b) * c`)． |

修飾語の後の改行で別の宣言に為る形，`await` が識別子である形等は入力側で区別する（整形仕様 5.2）．

## 2.6 宣言と型の境界

次の境界では，記号内部の密着と，其の前後の語の区切を別々に扱う．

| 言語 | 対象 | 形・条件 |
|---|---|---|
| C / C++ / PHP | ポインター・参照の宣言子 | `int *p`, `const int &r`, `function &f()`, `function &(array &$a)`. 記号を後の名前又は仮引数の並びの側へ付ける．ポインター自体の修飾は `T *const p` とし，`const` と名前を空白で区切る． |
| C / C++ | 型と括弧付宣言子 | `int (*p)`, `int (*f)(int)`. 型との間を区切る． |
| C# | 暗黙型ラムダの戻値型 | `int (x) => x` |
| Java | 可変長仮引数の型 | `T... args`. `...` を型から切り離さない． |
| Go | チャネルの向き | `chan<- int`, `<-chan int`. 送信・受信の式と区別する． |
| Rust | ライフタイム | `'a` を分断しない． |

型引数と比較，キャストと二項式等の曖昧さは，整形仕様 5.2, 6.4 に従って入力側と構文正規化側で扱う．

## 2.7 式と呼出の境界

| 言語 | 対象 | 形・条件 |
|---|---|---|
| Rust | マクロ呼出・定義 | マクロ名・`!`・実引数の `(` / `[` を密着させ (`println!(x)`, `vec![1]`)，`macro_rules! name` は定義名との間を区切る．トークン列の内部は本書 3.4 に従う． |
| Kotlin | 上位型・ラベル | `super<A>@O`, `return@outer` を分断しない． |
| PHP | 名前空間・変数 | `App\Service`, `\App\Model\Item`, `$name` の内部を分断しない． |
| JavaScript / TypeScript | タグ付テンプレート | タグとテンプレートを密着させる． |

---

# 第３章 本文と前処理の境界

## 3.1 リテラルと補間

引用符・接頭辞・接尾辞・区切文字及び本文のトークンを，通常の語同士として空白で離さない．`"`，`'`，逆引用符，`${`，`#{` 等は，所属するリテラル又は補間の構造として扱う．

通常の本文，生文字列，正規表現，ヒアドキュメント，Python のドキュメンテーション文字列と f 文字列のデバッグ表示は，整形仕様 5.6 の内容保持に従う．

Ruby の `%w` / `%i` の要素は空白で区切り，`,` / `;` 等で始まる要素も独立した要素とする (`%w(a ,b ;c)`)．引用符付シンボル，通常の文字列片及び補間の境界へ，要素の区切を流用しない．

## 3.2 JSX と HTML

### 3.2.1 一般

| 対象 | 空白の規則 |
|---|---|
| タグの開始 | `<` / `</` とタグ名を密着させる．名前空間付のタグ名 (`svg:rect`) の内部を分断しない． |
| 属性の並び | 名前又は前の属性との間を空白で区切る． |
| タグの閉じ | `>` の前を密着させる．JSX 又は意味上必要な `/>` の前は空白１個を置く（規約 3.10）． |
| 本文・文字参照・子要素 | 表示される空白と要素の構造を保持し，タグ内部の密着規則を適用しない． |

JSX の空の式，HTML コメント，暗黙の閉じ及び空白保持要素は本書 3.2.2, 3.2.3 と整形仕様 5.2, 5.3, 5.6, 8.1 に従う．

### 3.2.2 JSX

隣接する本文と文字参照を内容の並びとして読み，式・要素の境界毎に空白の意味を確定する．空の式は本文の境界を保つ式として残す．

### 3.2.3 HTML

子の境界は，行を区切る要素，行内の要素，描画されない要素，文字参照及び本文を区別して決める．空白が表示へ現れる境界は有無を保持し，現れない境界は密着させ，元の空白の量を整形判断へ持ち込まない．外部の表示規則への参照が有り，其の表示・空白処理の事実が無い HTML ドキュメントでは，既定の表示に基付く本文の空白の除去を行わない．

## 3.3 CSS と SCSS

| 役割 | 規則・代表例 |
|---|---|
| クラス・ID・色・名前空間・属性セレクター | `.name`, `#name`, `#ABCDEF`, `svg\|a`, `[href*="x"]` の記号と名前・値の間を密着させる．属性セレクターのフラグの前は区切る． |
| 子孫結合子 | `.a .b` の様に空白で区切る． |
| 結合子の無い単純セレクターの並び | `.a.b`, `div#id`, `a[href]` の間を密着させる． |
| 子・隣接・後続の結合子 | `>` / `+` / `~` の前後へ空白を置く．`(` の直後は密着させる． |
| 識別子のハイフン | `margin-top`, `--main-color`, `hue-rotate` の内部を分断しない． |
| 数値・単位・百分率 | `10px`, `100%` 等のトークンを分断しない．別の値の並びと区別する． |
| 特殊な値の記法 | `U+`, `An+B` の `+` / `-` を二項演算子として広げない． |
| `calc()` の二項演算 | `calc(100% - 10px)` 等の `+` / `-` の両側に空白を置く． |
| 本体の開始 | `{` の前に空白を置く（規約 3.10）． |
| 優先指定 | `!important` の前を区切り，指定内部を分断しない． |
| アット規則・条件 | `@media (...) and (...)`，SCSS の `@if` / `@each` 等の語と式を区切る． |
| 引用符の無い `url()` | 引数全体を保持する． |
| SCSS のプレースホルダー・ネスト参照 | `%placeholder`, `&__x` 等の記号と名前を密着させる． |
| SCSS の演算 | `$a + $b` 等，演算として確定した記号の前後へ空白を置く． |

コメントの除去に伴うトークンの意味は，整形仕様 5.3.3 に従う．空のカスタムプロパティー (`--x: ;`) の空白の値は，整形仕様 6.2 に従って消さない．

## 3.4 プリプロセッサーディレクティブとマクロ

C / C++ のプリプロセッサーディレクティブは，整形仕様 5.2 で連結した１論理行として表す．プリプロセッサーディレクティブは，ディレクティブ名の前の冗長な空白を詰め（`#  define` → `#define`），通常のトークン間の区切を１個へ揃える．ディレクティブの境界は必須改行とする．

C / C++ のマクロの定義の仮引数の名前・カンマ・`...` は構造として整え，文字列化・トークン連結の内部を一般の空白規則へ含めない．

文字列・文字リテラル及び `#include <a b.h>` のヘッダー名の内容を保持し，文字列化する実引数は整形仕様 5.6 に従う．プリプロセッサーディレクティブは対象言語の標準構文に従い，`#pragma` 等で標準が内容の意味を定めない箇所は，不透明なトークン列としてトークンとトークン間の空白の有無を保持し，空白の量は本節の第１段落の通り１個へ揃える．

Rust の未展開マクロのトークン列は，通常の式として再解釈せず，トークン・区切・末尾カンマと隣接する記号同士の密着の有無を整形仕様 5.6 に従って保持し，其れ以外のトークン間の空白は本書の共通の規則で決める．外側のマクロ名と `!` の配置と，内部の照合対象の保持を区別する．

---

# 第４章 受入テスト

## 4.1 合格条件

整形仕様第１２章のテストに加え，本書の判断を次の項目で確かめる．

| 項目 | 合格条件 |
|---|---|
| テキストの多義性 | 同じ `.` / `*` / `&` / `:` / `=` / `->` / `<-` を，役割毎に異なる境界へ，本書の規則に従って変換する． |
| 名前付／無名 | 同じ構文上の役割を持つトークンが，パーサーの分類の違いだけで異なる空白に為らない． |
| 共通の空白 | トークン列と意味を持つ境界が確定した通常の語同士は，追加の役割が無くても分離する（Rust の `use std::fmt;`，Swift の `import Foundation`）． |
| 意味を持つ境界 | Swift の演算子，Ruby の呼出，文終端，マクロ名，CSS の子孫結合子等の差を消さない． |
| 単項の融合 | 本書 1.2, 2.1 と整形仕様 6.4 の融合の扱いと一致する． |
| 本文の保護 | 文字列本文・補間の囲み・PHP / ERB の地の文・JSX / HTML の本文・引用符の無い `url()` の引数・マクロを通常の境界として変更しない． |
| JSX の属性値 | 属性内の `{a+b}` は `{a + b}` へ整え，引用符内の `"a+b"` は内容を保持する． |
| グループとの対応 | 平坦時の空白と折返時の改行を同じ境界へ対応付ける． |
| 共通化 | 異なる言語・文法のノードが同じ役割・境界条件へ投影された場合は，同じ規則を選ぶ．無関係な言語の対応追加で判定回数と結果が変わらない． |
| 共通の書式 | 等号の空白と型の合併・交差の `\|` / `&` の密着が規約 3.5 と一致する．同じ役割では型注釈の有無で空白を変えない． |

---

© 2026 Fugo Shimizu
