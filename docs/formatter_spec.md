# Shave Format 整形仕様

本書は Shave Format の整形結果，工程の責務，処理順序及び外部契約を規定する．行分割仕様とトークン間空白仕様は本書の一部を詳細に定め，本書と併せて１つの仕様（以下「本仕様」と云う）を成す．

---

# 目次

- **[第１章 総則](#第１章-総則)**
	- [1.1 目的と適用範囲](#11-目的と適用範囲)
	- [1.2 文書の構成と優先順位](#12-文書の構成と優先順位)
	- [1.3 引用規格と参照文書](#13-引用規格と参照文書)
	- [1.4 規定の表現](#14-規定の表現)
	- [1.5 用語と定義](#15-用語と定義)
	- [1.6 適合](#16-適合)
	- [1.7 改訂](#17-改訂)
- **[第２章 基本契約](#第２章-基本契約)**
	- [2.1 意味の保存と正規形](#21-意味の保存と正規形)
	- [2.2 コメントからの独立](#22-コメントからの独立)
	- [2.3 冪等性](#23-冪等性)
	- [2.4 簡潔性と構造規則](#24-簡潔性と構造規則)
	- [2.5 失敗時の契約](#25-失敗時の契約)
	- [2.6 言語横断の統合](#26-言語横断の統合)
- **[第３章 対象言語](#第３章-対象言語)**
	- [3.1 言語と方言](#31-言語と方言)
	- [3.2 言語の確定](#32-言語の確定)
	- [3.3 未対応範囲の扱い](#33-未対応範囲の扱い)
- **[第４章 構成と情報境界](#第４章-構成と情報境界)**
	- [4.1 責務の分担と情報境界](#41-責務の分担と情報境界)
	- [4.2 型](#42-型)
	- [4.3 クラス図](#43-クラス図)
	- [4.4 シーケンス図](#44-シーケンス図)
- **[第５章 入力受理と構文投影](#第５章-入力受理と構文投影)**
	- [5.1 入力表現とエンコーディング](#51-入力表現とエンコーディング)
	- [5.2 パーサーへの適応](#52-パーサーへの適応)
	- [5.3 投影の完全性](#53-投影の完全性)
	- [5.4 入力エラーと部分整形](#54-入力エラーと部分整形)
	- [5.5 パーサー固有の制限と文法の拡張](#55-パーサー固有の制限と文法の拡張)
	- [5.6 逐語領域と埋込内容](#56-逐語領域と埋込内容)
	- [5.7 束縛・制御移動・前処理の事実](#57-束縛制御移動前処理の事実)
- **[第６章 構文正規化](#第６章-構文正規化)**
	- [6.1 変換の共通条件](#61-変換の共通条件)
	- [6.2 トークン・区切・式の正規化](#62-トークン区切式の正規化)
	- [6.3 不変指定と束縛](#63-不変指定と束縛)
	- [6.4 括弧の正規化](#64-括弧の正規化)
	- [6.5 本体と波括弧](#65-本体と波括弧)
	- [6.6 通常関数の末尾の返戻](#66-通常関数の末尾の返戻)
	- [6.7 宣言の分離・統合と並替](#67-宣言の分離統合と並替)
- **[第７章 整形中間表現とソース出力](#第７章-整形中間表現とソース出力)**
	- [7.1 `FormatIR` の契約](#71-formatir-の契約)
	- [7.2 構造に依る展開](#72-構造に依る展開)
	- [7.3 インデントと空行](#73-インデントと空行)
	- [7.4 出力の終端](#74-出力の終端)
- **[第８章 コメント処理](#第８章-コメント処理)**
	- [8.1 分離と所属の確定](#81-分離と所属の確定)
	- [8.2 アンカーの移譲と順序](#82-アンカーの移譲と順序)
	- [8.3 本文の正規化](#83-本文の正規化)
	- [8.4 ドキュメントの同期](#84-ドキュメントの同期)
	- [8.5 記法・配置・深さ](#85-記法配置深さ)
	- [8.6 差込禁止領域と通常コメントの脱落](#86-差込禁止領域と通常コメントの脱落)
- **[第９章 結果の分類と静的解析](#第９章-結果の分類と静的解析)**
	- [9.1 結果の分類](#91-結果の分類)
	- [9.2 静的解析](#92-静的解析)
- **[第１０章 リソース管理と並列実行](#第１０章-リソース管理と並列実行)**
	- [10.1 入出力と解析の上限](#101-入出力と解析の上限)
	- [10.2 処理量](#102-処理量)
	- [10.3 並列化と決定性](#103-並列化と決定性)
- **[第１１章 外部契約](#第１１章-外部契約)**
	- [11.1 呼出とコマンドライン](#111-呼出とコマンドライン)
	- [11.2 パスの収集と安全な書戻](#112-パスの収集と安全な書戻)
	- [11.3 終了コードと通知](#113-終了コードと通知)
	- [11.4 拡張機能](#114-拡張機能)
	- [11.5 配布物](#115-配布物)
	- [11.6 動作環境](#116-動作環境)
- **[第１２章 受入テスト](#第１２章-受入テスト)**
	- [12.1 不変条件の検査](#121-不変条件の検査)
	- [12.2 境界のテストケース](#122-境界のテストケース)
- **[附属書 A（規定）パーサーの制限と文法の拡張](#附属書-a規定パーサーの制限と文法の拡張)**
	- [A.1 パーサーの制限](#a1-パーサーの制限)
	- [A.2 文法の拡張](#a2-文法の拡張)
- **[附属書 B（参考）規約と本仕様の対応](#附属書-b参考規約と本仕様の対応)**

---

# 第１章 総則

## 1.1 目的と適用範囲

本仕様は，Shave Format（コマンドラインツール `shavefmt` と VS Code 拡張機能）の整形と静的解析の動作を規定する．利用者と実装者が，同じ入力に対する結果を同じ根拠で確認出来る事を目的とする．

本書は次の事項を規定する．

- 整形の基本契約と対象言語（第２章，第３章）
- 工程の責務と情報境界（第４章）
- 入力の受理から出力の終端迄の各工程の処理（第５章〜第８章）
- 結果の分類と静的解析の警告（第９章）
- リソースの上限と並列実行（第１０章）
- コマンドライン，通知，配布物等の外部契約（第１１章）
- 受入テスト（第１２章）

次の事項は本書の規定対象としない．

- 書式・表記の規則其の物（規約が定める）
- 実装の補助関数名と内部ファイル構成
- 構築と導入の手順

## 1.2 文書の構成と優先順位

| 文書 | 位置付 | 本書との分担 |
|---|---|---|
| [コーディング規約](../CODING_STANDARDS.md) | 上位規則 | 書式・制御構文・式・宣言・コメント・表記の規則 |
| 整形仕様（本書） | 本仕様の基本文書 | 基本契約，工程，結果の分類，外部契約及び受入テスト |
| [行分割仕様](line_breaking_spec.md) | 本書の詳細 | 中間表現のグループ，後行順，幅の測定区間，条件付表現の選択及び評価例 |
| [トークン間空白仕様](token_spacing_spec.md) | 本書の詳細 | 構文上の役割に依る密着・空白，言語固有の境界及び入力投影の対応データ |
| [README](../README.md) | 参考 | 導入，構築，使用方法及び検査の実行手順 |

本仕様は，規約の内 Shave Format が自動で適用する範囲・条件・手順と，自動で適用しない事項の報告（本書 9.2）を定める．規約の各節と本仕様の対応は本書附属書 B に示す．

文書間で記述が両立しない場合は，次の順に従う．何れの場合も仕様の不備として扱い，本書 1.7 に従って改訂する．

1. 意味の保存（本書 2.1）は，規約と本仕様の個別の書式規則に優先する（規約 1.3）．
2. 規約と本仕様の記述が両立しない場合は，規約に従う．
3. 行分割仕様は幅に依る改行の採否を，トークン間空白仕様は同じ行のトークン間の空白を定め，本書は其の他を定める．

## 1.3 引用規格と参照文書

次の文書は，引用した範囲で本仕様の規定の一部を成す．バージョンを示さない文書は，本仕様と同じコミット（本書 1.7）の時点の最新バージョンを指す．

| 文書 | バージョン | 本仕様での用途 |
|---|---|---|
| The Unicode Standard | 15.1.0 | 一般カテゴリー等の文字の性質の判定（本書 8.3，行分割仕様 2.2） |
| UTF-8 (RFC 3629) | 指定無 | 入力の受理と出力のエンコーディング（本書 5.1） |
| XML | 1.0 | C# の XML の整形式の判定（本書 8.4.8） |
| CommonMark | 0.31.2 | ATX 見出の判定（本書 8.4.4） |
| 各対象言語の言語仕様書，公式の言語参照及び公式ツールチェーンの仕様 | 指定無 | 構文，ディレクティブ記法，BOM 及びエンコーディング宣言の判定（本書 5.1~5.3） |
| 各ドキュメント形式の処理系の仕様（Doxygen，C# の XML，Javadoc，Go のドキュメント，rustdoc，KDoc，Swift のドキュメント用マークアップ，PHPDoc，JSDoc 及び YARD） | 指定無 | ドキュメントの認識と同期（本書 8.1, 8.4） |
| tree-sitter の実行時ライブラリーと各言語の文法 | 実行時ライブラリー 0.27.3，tree-sitter-c 0.24.2，tree-sitter-cpp 0.23.4，tree-sitter-c-sharp 0.25.1，tree-sitter-java 0.23.5，tree-sitter-go 0.25.0，tree-sitter-rust 0.24.2，tree-sitter-kotlin 0.4.0（コミット d6af96d），tree-sitter-swift 0.7.6（コミット 8af5c0e），tree-sitter-php 0.26.0，tree-sitter-javascript 0.25.0，tree-sitter-typescript 0.23.2，tree-sitter-ruby 0.23.1，tree-sitter-python 0.25.0，tree-sitter-json 0.24.8，tree-sitter-html 0.23.2，tree-sitter-scss 1.0.0（制限と拡張は本書附属書 A） | 構文解析（本書 5.2~5.5） |
| Rails の Action View | 指定無 | ERB のテンプレートの読み（本書 3.1） |
| VS Code 本体と同梱の言語拡張 | 指定無 | ファイル名・拡張子・先頭行と言語の関連付（本書 3.2） |

## 1.4 規定の表現

本仕様の本文，表，図及び附属書は，「参考」と明示した物を除いて規定である．

要求の強さは文末の表現で示す．本仕様は推奨を定めず，要求と禁止は全て規約 1.2 の必須 (`MUST`) と同じ強度を持つ．

| 表現 | 意味 |
|---|---|
| 「〜する」「〜とする」「〜に限る」「〜に従う」 | 要求．適合する実装は必ず満たす． |
| 「〜しない」「〜を設けない」 | 禁止．適合する実装は行わない． |
| 「〜して良い」 | 許可．実装は其の動作を選んで良い． |
| 「〜出来る」「〜し得る」 | 可能性又は能力の説明．要求ではない． |

コード片の例は，其れを含む文又は表の行が述べる規定だけを示す部分例である．「等」で終える列挙は例示であり，対象の範囲は其の文が述べる条件で定める．

節の参照は，本書の節を「本書」，規約の節を「規約」，行分割仕様の節を「行分割仕様」，トークン間空白仕様の節を「トークン間空白仕様」と表記する．

## 1.5 用語と定義

本文に定義の無い用語を次表に定める．其の他の用語は，其の用語を規定する節で定義する．

| 用語 | 定義 | 主に用いる節 |
|---|---|---|
| 整形呼出 | 原文，言語及び静的解析の要否を受け，結果を返す１回の呼出 | 本書 4.2.1, 4.4 |
| 原文 | 整形呼出へ与えた入力のバイト列 | 本書 4.4, 9.1 |
| 最終テキスト | 整形に成功した整形呼出が返すテキスト | 本書 9.1, 9.2 |
| 入力側 | 原文と構文木を参照出来る，入力の受理から投影迄の工程 | 本書第５章 |
| コメント経路 | `CommentRepository` が記録として保持し，本書第８章で処理するコメントの経路 | 本書 2.1, 2.2, 5.6 |
| ソース本体 | コメント経路へ分離したコメントを除くコード | 本書 2.1, 2.2 |
| ドキュメント | 規約 11.4 のドキュメントコメント．「HTML ドキュメント」の様に形式の名前を伴う場合は，其の形式の文書を指す． | 本書 8.1.2 |
| 通常コメント | コメント経路のコメントの内，ドキュメントでない物 | 本書 8.1 |
| アンカー | コメントを結び付ける構文上の位置 | 本書 4.2.3, 8.1, 8.2 |
| 保護領域 | 本書 5.4 に従い，本文・順序・前後のトークン境界を原文の儘出力する領域 | 本書 5.4 |
| エラー領域 | 入力のエラー，又は同じ扱いとする構文を含む為に，保護領域とする範囲 | 本書 5.4 |
| 埋込内容 | 親の言語の構文の中に置かれた，別の言語又は形式の内容 | 本書 5.6 |
| 平坦形・展開形 | グループの任意の折返を除いた形と，折返を残した形 | 行分割仕様 2.3 |
| 検査資産 | 受入テストに用いるテストスクリプトとテストデータ | 本書 12.1 |

## 1.6 適合

実装は，本仕様の全ての規定を満たす場合に，本仕様へ適合する．規定に反する動作は実装の不具合とする．

適合は，本書第１２章，行分割仕様第５章及びトークン間空白仕様第４章の受入テストで確認する．

## 1.7 改訂

規定を変更する場合は，目的，対象及び条件を確認し，次の物を同時に更新する．

- 本仕様内の関連する条文・表・図・例・目次
- README の対応する記述
- 対応する検査資産（本書第１２章，行分割仕様第５章及びトークン間空白仕様第４章）

本仕様は，同じコミットから作る `shavefmt` と VS Code 拡張機能の動作を規定する．本仕様のバージョンは，本書 11.5 の `<version>` で識別する．

---

# 第２章 基本契約

## 2.1 意味の保存と正規形

値・型・評価順序・評価回数・副作用・例外・寿命・束縛・外部契約の保存を最優先とする．規約 11.1 のディレクティブコメントは，保存する意味に含まない．変換に必要な本書 6.1 の事実の何れかが欠ける場合は当該変換を適用せず，トークン列・文境界・逐語領域を保持し，意味保存を確認出来る空白・改行の規則だけを適用する．

同じ言語・方言・行幅に於いて，投影後の構文構造，トークンの値と本書 6.2 で揃えない綴り，意味を持つ境界及び空行比較を含む構文事実が同じなら，コメント経路の出力を除くソース本体の出力は一意に定まる．

ソース本体の意味を持たない空白・改行・空行・インデントは，投影時に破棄する．コメントの配置用空白は本書 8.1.1 に従って分離する．逐語領域の外でソース本体の空白・改行・インデントが表す意味（Ruby の実引数の読み，Python の構文本体，文を終える改行，HTML の表示される空白を含む）は，構文事実へ変換する．リテラル・地の文・埋込データ等の内容は，必要な範囲を逐語保持する（本書 5.6）．

## 2.2 コメントからの独立

コメント経路のコメントの有無・内容・記法・位置は，ソース本体の構文正規化，折返，インデント及び空行を変更しない．

空行はソースの構造だけから決め，コメントの復元後も有無・数・構文境界との対応を変えない．

コメントの所属・深さ・ドキュメントとしての扱いを決める為に，ソースの構文と確定済の配置を参照して良い．依存はコメントからソースへの一方向とする．

コメント内の改行が文を終える場合も，其の文境界は構文事実である．

## 2.3 冪等性

受理した入力を整形した結果は，同じ設定で再整形しても変化しない．部分整形も対象とする．

```text
Format(Format(Source)) == Format(Source)
```

## 2.4 簡潔性と構造規則

規約の構造規則を満たす範囲で冗長な括弧・波括弧・空行を除き，行幅内なら不要な折返を行わない．規約が要求する改行（本体の展開，閉括弧，ラベル，Python のインデントに依る物を含む）を，行幅内と云う理由で除かない．

行幅の既定値は本書 11.1，文字数の数方は行分割仕様 2.2 に従う．意味を保って分割出来ないトークン・領域は分割せず，行幅を超える事だけを理由に整形全体を見送らない（規約 3.3）．

## 2.5 失敗時の契約

正常な入力に対して「整形が難しい」事を通常の見送（本書 9.1）の理由にしない．入力の構文エラー，対応外の言語・エンコーディング・入力表現，パーサー・リソースの上限，パーサーの初期化失敗，リソース不足と，フォーマッターの不具合を区別する．

失敗した候補を出力せず，書き戻さない．

## 2.6 言語横断の統合

整形・静的解析の各工程は，構文の役割・適用条件・選択状態で分岐する全言語共通の処理とする．言語毎の差は `GrammarProfile` の文法・トークン規則・投影対応・ドキュメント記法の定義で表し，共通工程に言語名・文法名・綴りで分岐する処理を設けない．

言語特有の処理は，其の言語にしか無い構文・意味を扱う物に限る．本体・宣言・式・コメント等，同じ種類の構文は全言語で同じ役割へ投影する．其の役割に対応する制約・規則・生成形式・処理経路を共有する．役割の対応の漏れ，又は一部の言語だけに適用する規則に依る挙動の差を，言語特有の処理として許容しない．

---

# 第３章 対象言語

## 3.1 言語と方言

未対応の構文は本書 5.4 に従う．

| 言語 | 言語 ID | 拡張子 |
|---|---|---|
| C | `c` | `.c`, `.i` |
| C++ | `cpp` | `.c++`, `.c++m`, `.cc`, `.ccm`, `.cpp`, `.cppm`, `.cxx`, `.cxxm`, `.h`, `.h++`, `.h.in`, `.hh`, `.hpp`, `.hpp.in`, `.hxx`, `.ii`, `.inl`, `.ino`, `.ipp`, `.ixx`, `.mpp`, `.mxx`, `.tpp`, `.txx` |
| C# | `csharp` | `.cake`, `.cs`, `.csx` |
| Java | `java` | `.jav`, `.java` |
| Go | `go` | `.go` |
| Rust | `rust` | `.rs` |
| Kotlin | `kotlin` | `.kt`, `.kts` |
| Swift | `swift` | `.swift` |
| PHP | `php` | `.ctp`, `.php`, `.php4`, `.php5`, `.phtml` |
| JavaScript | `javascript`, `javascriptreact` | `.cjs`, `.es6`, `.js`, `.jsx`, `.mjs`, `.pac` |
| TypeScript | `typescript`, `typescriptreact` | `.cts`, `.mts`, `.ts`, `.tsx` |
| Ruby | `ruby` | `.erb`, `.gemspec`, `.podspec`, `.rake`, `.rb`, `.rbi`, `.rbx`, `.rjs`, `.ru` |
| Python | `python` | `.cpy`, `.gyp`, `.gypi`, `.ipy`, `.py`, `.pyi`, `.pyt`, `.pyw`, `.rpy` |
| JSON | `json`, `jsonc` | `.babelrc`, `.bowerrc`, `.code-profile`, `.code-workspace`, `.css.map`, `.eslintrc`, `.eslintrc.json`, `.geojson`, `.har`, `.hintrc`, `.ipynb`, `.js.map`, `.jscsrc`, `.jsfmtrc`, `.jshintrc`, `.jslintrc`, `.json`, `.jsonc`, `.jsonld`, `.swcrc`, `.toolset.jsonc`, `.ts.map`, `.tsbuildinfo`, `.vuerc`, `.webmanifest`, `color-theme.json`, `icon-theme.json`, `language-configuration.json` |
| HTML | `html` | `.asp`, `.aspx`, `.ejs`, `.htm`, `.html`, `.jshtm`, `.jsp`, `.mdoc`, `.rhtml`, `.shtml`, `.volt`, `.xht`, `.xhtml` |
| CSS / SCSS | `css`, `scss` | `.css`, `.scss` |

JavaScript は JSX を含めて読み，TypeScript は `.tsx` と `typescriptreact` / `tsx` の指定だけを TSX として読む．JSON と JSONC は同じ読みで扱い，通常コメントと末尾カンマを受理する．

JavaScript と TypeScript は，`.mjs`, `.mts` の入力，HTML の `type` 属性が `module` の `script` 要素の内容，`import`, `export` の宣言を最上位に持つ入力，位置を問わず `import.meta` を持つ入力，及び `.cjs` の入力と HTML の `script` 要素の内容を除き古典スクリプトの文法で読めずモジュールの文法で読める入力をモジュールとし，其の他を古典スクリプトとする．`.cjs` の入力と HTML の `script` 要素の内容を除き，古典スクリプトとモジュールの何方の文法でも読める古典スクリプトでは，空白・改行を含む整形を両方の読みで一致する構文の事実だけから決め，両方の読みでトークンの列が異なる各範囲（何方の読みでもトークンの外に在る行末の空白を除く）を，其の中のコメントと共に本書 5.6 の逐語領域とし，範囲が行コメントで終わり後にトークンが続く場合は其の間を改行で区切る．`.cjs`, `.cts` を除く古典スクリプトの最上位の束縛は，他のスクリプトと共有される物とする．

Ruby は，`.erb` の入力と `erb` の指定を ERB のテンプレートとして読む．ERB のテンプレートは，Ruby の標準ライブラリー `erb` が `trim_mode` の各値でメソッドの本体へ変換する Ruby のプログラムの内，構文として読める物の全てで読み，何れの値でも読めず Rails の Action View の `erb_trim_mode` の何れかの値の変換で読める入力は其れ等の変換の内，構文として読める物の全てで読み，何れでも読めない入力は `trim_mode` の各値の読みの全てで読む．空白・改行を含む整形は其れ等の読みで出力本文と構文の事実が一致する範囲だけから決め，読みが異なる範囲を，其の中のコメントと共に本書 5.6 の逐語領域とする．

## 3.2 言語の確定

言語を明示した場合は，本書 11.1 で受理した其の指定を使う．ディレクトリー配下のファイルは個別のファイル名・拡張子・先頭行で判定する．

VS Code 本体と同梱の言語拡張がファイル名，拡張子又は先頭行で言語・方言を関連付けるファイルは，其の関連付で判定し，ファイル名，拡張子，先頭行の順に適用する．同梱の言語拡張が関連付けない対象言語は，本書 3.1 の表の拡張子で判定する．CLI と拡張機能は同じファイルを同じ言語・方言で読む．関連付の無いファイル名に，綴りから言語・方言を推測しない．

言語のバージョンを指定する手段と，バージョンに依る分岐は設けない．入力は各言語・方言の最新バージョンで記述されて居る事を前提とし，規則がバージョンに依って異なる場合は最新バージョンの規則に従う．古いバージョンの構文も，本書 1.3 の文法が読む構文を本書附属書 A で増減した範囲で読む．

## 3.3 未対応範囲の扱い

対応の条件は，対象言語・方言，構文境界及び各変換の意味保存に必要な事実が揃う事とする．本書 5.6 の逐語保持，本書 9.2 の静的解析及び入力側の見送を区別し，言語全体を一律の除外単位にしない．

---

# 第４章 構成と情報境界

## 4.1 責務の分担と情報境界

各工程には責務に必要な型だけを渡す．`Formatter` は行幅設定済の `LineBreaker` を受け取り，言語指定から `GrammarProfile` を選ぶ．全言語を同じ工程順へ通し，情報・権限は本節に従って分離する．

| クラス | 責務 | 変更出来る対象 |
|---|---|---|
| `Main` | 引数の解釈，入出力，設定済の工程の構築 | 外部入出力の状態 |
| `Formatter` | 工程の順序，成功・見送・失敗の統括 | 呼出内の結果と所有物 |
| `GrammarProfile` | 文法・トークン規則・投影対応・ドキュメント記法の定義 | 無 |
| `InputNormalizer` | エンコーディング・入力表現の受理と正規化（本書 5.1） | 解析前の入力と新しい `OutputEncoding` |
| `ParseAdapter` | パーサーの誤読に対する意味保存の修復と可逆な保護 | 解析用の入力 |
| `SyntaxParser` | 指定文法に依る構文解析 | 新しい解析結果 |
| `SourceProjector` | 文法上の表現から共通の構文・コメント・入力の問題への投影 | 新しい投影結果 |
| `SyntaxModel` | 独自のノード表と構文事実の整合管理 | ノード表 |
| `CommentRepository` | コメントと `DocumentationSite` の記法・所属・アンカーの管理 | コメント記録と `DocumentationSite` |
| `SyntaxNormalizer` | 構文の役割別の共通規則を規則順に１度ずつ適用する正規化 | `SyntaxModel` |
| `Canonicalizer` | 正規化した構文から幅非依存の中間表現を生成 | 新しい `FormatIR` |
| `LineBreaker` | 行幅に依る選択を全て確定 | 新しい `BrokenIR` |
| `TextMetrics` | トークンの文字数の計数 | 無 |
| `CodeLayout` | 確定済の中間表現へのインデント・空行の具体化 | 新しい `LaidOutCode` |
| `SignatureExtractor` | 関数の名前・仮引数・戻値の構文情報の抽出とドキュメント化対象（本書 8.1.2）の判定 | 新しい `Signature` |
| `DocCommentSynchronizer` | 構文上のシグネチャとの対応付，確定済のコード配置に従うドキュメントの所属の確定，独立した通常コメントの後続境界の置換及びドキュメントの統合・同期 | `CommentRepository` |
| `CommentNormalizer` | コメント本文の表記の正規化 | `CommentRepository` の本文と新しい `CommentStructure` |
| `CommentPlacer` | 本書 8.6 の第１段落の条件を満たす配置位置へのコメントの割当 | 新しい `CommentPlacementPlan` |
| `OutputFinalizer` | 確定済のコード断片とコメント配置の書出 | 最終テキスト |
| `LintAnalyzer` | 自動変更しない規約違反と要確認の候補の列挙 | 警告列 |

次表の全工程に，言語識別，`GrammarProfile` 及びパーサー固有の情報（ノード名・識別子・`TSNode` 等）を公開しない．次表の全工程は，引数・保有状態・共有定義を介しても此れ等を取得しない．言語名を真偽値・別名・処理関数表へ置き換えず，本書 4.2 の投影済の事実と記法の定義を用いる．

| 受取側 | 公開しない物 |
|---|---|
| `SyntaxNormalizer`, `Canonicalizer`, `SignatureExtractor` | 原文，原文の位置，コメント本文・元配置，行幅 |
| `LineBreaker` | 原文，コメントの状態，元のインデント，最終コメント配置 |
| `CodeLayout` | 原文，コメントの状態，行幅，未解決の折返候補 |
| `DocCommentSynchronizer`, `CommentNormalizer` | 構文を変更する権限，行幅 |
| `CommentPlacer` | 構文・コード断片・空行を変更する権限，行幅，原文から配置を推測する API，任意の出力断片を作る API |
| `OutputFinalizer` | 構文変換，折返選択，行幅，空行の増減・移動，コメント内容に依る分岐 |
| `LintAnalyzer` | 出力又は構文を変更する権限 |

情報境界は型と権限で保証する．`SyntaxNormalizer`, `Canonicalizer`, `LineBreaker`, `CodeLayout` の工程と，其の扱う `SyntaxModel`, `FormatIR`, `BrokenIR`, `LaidOutCode` を中核と呼ぶ．

## 4.2 型

### 4.2.1 構文と安定した識別子

`SyntaxModel` は独自の `NodeId`，共通のノード種別，子の順序及び `SyntaxFacts` を持つノード表である．`Lexeme` はトークンの葉と逐語領域に限る．

`SyntaxKind` は構文の役割と子の構造で分ける．構造が同じで意味・条件が異なる場合は `SyntaxFacts`，出力表現が異なる場合は `CanonicalFormList` で表す．種別は既存の役割・子の構造で表せない場合だけ追加し，言語名・パーサーのノード名・綴り・子の個数だけで分けない．

`NodeId` は同じ整形呼出の中で移動・並替に依って変えない．原文のバイト位置，コメントの数，作業スレッドの実行順を識別の根拠にしない．

`RewriteTrace` はノードの統合・除去・分割に伴う先行・末尾・内部のアンカーの移譲を記録する．`CommentRepository` が本書 8.2 に従って適用する．

ノード表は親・子・兄弟・構文順・役割別のインデックスを持ち，束縛・参照・書込・型・制御移動の事実を必要時に求める．インデックスは本書 6.1 に従って書換と共に更新する．

`SyntaxFacts` は次の情報を，該当する構文に限って持つ．固定の定義は変更不能な値として共有し，可変な事実は書換と共に更新する．

| 情報 | 内容 |
|---|---|
| トークン | 値・型・基数・精度・符号・エンコーディング・補間と，等価な綴りの成立条件 |
| 演算と束縛 | 演算の役割，結合，評価順，値の使用，名前の導入・参照・変更，捕捉とレシーバーの束縛，構築呼出の可否及び型に関する確認済の事実 |
| 宣言 | 全体で共有する指定，宣言子毎の指定，束縛の開始，初期化の単位，分離・併記の成立条件及び空行比較の値 |
| 本体 | 文の所有者，文数，値・脱出先・寿命への影響，ラッパーと同行形の可否 |
| 境界 | 文終端，トークンの融合，必須空白，密着，改行禁止及び逐語内容の保持条件 |
| 記述条件 | 規約が構文の役割へ定める指定子の順序及び必須項目と，規約 3.1 が対象言語へ定めるネストの深さの上限 |
| 生成形式 | 使用出来る共通変換，部品の対応，固定トークン，必須・省略可能・条件付のラッパーと区切 |

`CanonicalFormList` の各要素は，共通操作の識別子，適用条件，子の役割の対応及び固定トークン又はトークン生成の定義値を持つ．基数・区切・接頭辞・接尾辞・エスケープの定義値は投影時に共通操作へ対応付ける．任意の処理は保持せず，トークンの生成は本書 6.2 に従う．

`GrammarProfile` は，tree-sitter 文法の公開ノード型を規約 3.4 の構造種別へ対応付ける．空行比較の値は構造種別の同異だけを表し，入力側でパーサーの識別子とは独立した等値比較専用の値へ投影する．宣言子・型注釈・初期化子等の子の型では区別しない．生成・分離・統合した宣言には，採用する生成形式に対応する値を用いる．

### 4.2.2 意味を持つ境界

`LexicalBoundary` は前後のトークンを別のトークンとして保つ条件，`StatementBoundary` は意味上の文境界を表す．文を終える改行は `StatementBoundary` へ変換する．

### 4.2.3 コメント

`NotationRules` は使用可能な記法，入力のドキュメント形式，用途・種別毎の採用記法と出力ドキュメント形式を持つ変更不能な定義であり，共通の説明項目・タグの語彙を参照する．ドキュメント形式は囲みだけで識別しない．

`SourceProjector` は，既存コメントの `Format` に記法定義と入力のドキュメント形式，行末コメントの前置区切のタブ数 `LeadingTabCount`，囲みの中の意味上の改行条件を記録する．構築したノード表で `SignatureExtractor` が判定したドキュメント化対象の定義（本書 8.1.2）の内，本書 8.4 の生成・同期の対象と為る物には，コメントの有無に依らず `DocumentationSite` を作り，定義のアンカーと記法定義を `CommentRepository` に保持する．既存記録と `DocumentationSite` は同じ定義値を共有し，記録毎の書式を別表へ重複保持しない．アンカーは本書 8.2 に従って移譲する．

`CommentRecord` は `NodeId` のアンカー，本文 `Text`，種別，所属，原文の順，`Notation` 及び `Format` を持つ．`Text` は開始・終端記号と区切空白を含めず，値を構成する空白を保持する．

コメントの適用対象は記録のアンカー・所属と記法が表し（外側のドキュメントは後の項目，内側のドキュメントは囲む項目），同じ事実を別のフィールドへ重ねて持たない．`CommentRecord` には原文の所有者・任意の処理への参照を持たせず，中核へ渡さない．

| 区分 | 値 | 意味 |
|---|---|---|
| `CommentKind` | `OwnLine`, `Trailing`, `Inline` | 独立・行末・文中の３種別 |
| `CommentPlacement` | `Before`, `After`, `Inside` | 所属（アンカーとの前・後・内部の関係） |
| `CommentNotation` | 次表の３０値 | コメントの開始・終端を表す記法．種別・所属とは独立して記録する． |

`CommentNotation` は１記録に１値を持つ．識別した開始記号は分割しない．記録がドキュメントかは記法と別に判定する．

| 値 | 対応する記法 | 使用する言語 | 記録上の区別 |
|---|---|---|---|
| `SlashLine` | `//` | C, C++, C#, Java, Go, Rust, Kotlin, Swift, PHP, JavaScript, TypeScript, JSON, SCSS | 一般の行コメント |
| `TripleSlashLine` | `///` | C, C++, C#, Java, Rust, Swift, TypeScript | C / C++ の Doxygen，C# / Java / Rust / Swift のドキュメント，TypeScript の三重スラッシュディレクティブ（`///` の後に空白を挟み得る `<` が続く物で，TypeScript の其の他の `///` は `SlashLine` とする）． |
| `SlashBangLine` | `//!` | C, C++, Rust | C / C++ の Doxygen 及び Rust の内側のドキュメント |
| `HashLine` | `#` | PHP, Ruby, Python | 一般の行コメント |
| `HashBangLine` | `#!` | C#, Rust, Kotlin, Swift, JavaScript, TypeScript, Ruby, Python | 原文の先頭に在り，対象言語の標準記法として識別した `#!` |
| `Block` | `/* ... */` | C, C++, C#, Java, Go, Rust, Kotlin, Swift, PHP, JavaScript, TypeScript, JSON, CSS, SCSS | 一般のブロックコメント |
| `DoubleStarBlock` | `/** ... */` | C, C++, C#, Java, Go, Rust, Kotlin, Swift, PHP, JavaScript, TypeScript | `/*` に `*` が続く囲み |
| `StarBangBlock` | `/*! ... */` | C, C++, Rust, SCSS | C / C++ の Doxygen，Rust の内側のドキュメント及び SCSS の配信物へ残すコメント |
| `GoBuildLine` | `//go:build` | C, C++, Go | Go のツールチェーンが読むビルド制約 |
| `GoDebugLine` | `//go:debug` | Go | `GODEBUG` の設定 |
| `GoEmbedLine` | `//go:embed` | Go | ファイルの埋込 |
| `GoFixLine` | `//go:fix` | Go | `go fix` の書換の指示 |
| `GoGenerateLine` | `//go:generate` | Go | コード生成 |
| `GoLinknameLine` | `//go:linkname` | Go | シンボル名の対応付 |
| `GoNoescapeLine` | `//go:noescape` | Go | 関数へのディレクティブ |
| `GoNoinlineLine` | `//go:noinline` | Go | 関数へのディレクティブ |
| `GoNoraceLine` | `//go:norace` | Go | 関数へのディレクティブ |
| `GoNosplitLine` | `//go:nosplit` | Go | 関数へのディレクティブ |
| `GoUintptrescapesLine` | `//go:uintptrescapes` | Go | 関数へのディレクティブ |
| `GoWasmexportLine` | `//go:wasmexport` | Go | 関数へのディレクティブ |
| `GoWasmimportLine` | `//go:wasmimport` | Go | 関数へのディレクティブ |
| `GoLineLine` | `//line` | Go | 行形式の位置ディレクティブ |
| `GoLineBlock` | `/*line ... */` | Go | 囲形式の位置ディレクティブ |
| `CgoExportLine` | `//export` | Go | `cgo` の公開名 |
| `GccgoExternLine` | `//extern` | Go | `gccgo` の外部名 |
| `RubyEmbeddedDocument` | 行頭の `=begin` から行頭の `=end` 迄 | Ruby | 埋込ドキュメント．本書 5.2 のデコード後の記法と，開始・終端の行条件を保持する． |
| `ErbCommentTag` | `<%# ... %>` | Ruby | ERB のテンプレートのコメントタグ |
| `HtmlBlock` | `<!-- ... -->` | HTML | 一般の HTML コメント |
| `HtmlOpenLine` | `<!--` | JavaScript | 古典スクリプトの HTML 風コメントの開き．行の終わり迄をコメントとする． |
| `HtmlCloseLine` | 前にトークンが無い位置，又は直前のトークンとの間（コメントの中を含む）に行境界が在る位置の `-->` | JavaScript | 古典スクリプトの HTML 風コメントの閉じ．行の終わり迄をコメントとする． |

`Notation` は入力で識別した記法を記録する．識別とディレクティブ記法は本書 5.3.1，出力記法の選択と合成は本書 8.5.2 に従う．

### 4.2.4 中間表現と出力

`FormatIR` は本書 7.1 の要素を出力順に並べた列である．グループ・インデントの範囲・アンカーは開始と終了の対で表す．`Group` と `IfBroken` が平坦形と展開形の選択を表し，`LineBreaker` が全ての選択を解決した結果を `BrokenIR` とする．

`LaidOutCode` は `CodeLayout` だけが構築する変更不能なコード出力であり，断片，`AnchorPositionMap`，終端契約及び断片の合計バイト数を持つ．位置表はノードの前後，区切トークンの前，行毎の深さ，コメントを置いてもコードの意味が変わらない行末（本書 8.6）及び差込禁止領域を示す．コメントを置ける零幅の位置には `CommentSlotId` を与える．空行其の物は配置枠にせず，前後の構文境界に結び付いた断片として固定する．元のバイト位置を持たない．

`CommentPlacementPlan` は `CommentInsertion` の列，最終テキストの行頭の位置表及び出力コメントの合計バイト数を持つ．各要素は `CommentSlotId`，`CommentBlock` 及び元の記録を示す識別子だけを持つ．配置枠の所属する `LaidOutCode` も識別する．行頭の位置表は確定済のコード行とコメントの行数から１度作り，部分整形の通知と静的解析が位置を求める際に共有する．コードの置換範囲，削除命令，空行の要求，任意の出力断片又はコードの所有者への変更可能な参照を持たない．

`CommentBlock` は確定した記法に従うコメント行の列とし，本書 8.5.3 の前置区切も含む．各物理行はコメントの本文又は記号を含む．全てのコメントに同じ型を用いる．種別・所属・順序・合法な記法の条件も構築時に満たす．

`OutputEncoding` は，本書 5.1.1 の出力のエンコーディングを持つ値で，`InputNormalizer` が入力側で確定し，`Formatter` が `CommentNormalizer` と `OutputFinalizer` だけへ渡す．

### 4.2.5 入力の問題

`InputIssues` は，入力で確定した最初のエラー領域と其の診断である．部分整形で警告する位置と理由の為だけに保持し，中核工程へ渡さない．

## 4.3 クラス図

図のメソッドは責務境界を示す契約である．読取専用の引数は実装でも変更不能な参照又は値として渡す．`ProjectionResult` は呼出側が所有物を受け取る為の結果であり，中核工程へ結果全体を渡さない．

```mermaid
classDiagram
	direction LR
	class Main {
		+Run(Arguments) int
	}
	class Formatter {
		-Breaker : LineBreaker
		+Format(RawSource, Language, ShouldLint) FormatResult
	}
	class GrammarProfile {
		+Resolve(Language) GrammarProfile
	}
	class InputNormalizer {
		+Normalize(GrammarProfile, RawSource) NormalizedInput, OutputEncoding
	}
	class ParseAdapter {
		+Adapt(GrammarProfile, NormalizedInput) ParseInput
		+DecodeLexeme(ParsedTree, Text, Start) string
	}
	class SyntaxParser {
		+Parse(GrammarProfile, ParseInput) ParsedTree
	}
	class SourceProjector {
		+Project(GrammarProfile, ParsedTree, ParseInput) ProjectionResult
	}
	class ProjectionResult {
		+Syntax : SyntaxModel
		+Comments : CommentRepository
		+Issues : InputIssues
	}
	class SyntaxModel {
		-Nodes : SyntaxNodeTable
		-Root : NodeId
		+GetRoot() NodeId
		+GetNode(NodeId) SyntaxNode
		+Apply(RewritePlan) RewriteTrace
	}
	class SyntaxNode {
		+Id : NodeId
		+Kind : SyntaxKind
		+Lexeme : string
		+Facts : SyntaxFacts
		+Children : NodeIdList
	}
	class SyntaxFacts {
		+Forms : CanonicalFormList
	}
	class CommentRepository {
		-Records : CommentRecordList
		-DocumentationSites : DocumentationSiteList
		+Get(NodeId) CommentRecordList
		+GetDocumentationSites() ReadOnlyDocumentationSiteView
		+Update(CommentRecordList) void
		+Remap(RewriteTrace) void
	}
	class DocumentationSite {
		+Anchor : NodeId
		+Rules : NotationRules
	}
	class CommentFormat {
		+Rules : NotationRules
		+InputDocument : optional~DocumentFormId~
		+LeadingTabCount : size_t
		+ShouldSeparateLogicalLines : bool
	}
	class NotationRules {
		<<immutable>>
		+AvailableNotations : CommentNotationList
		+DocumentForms : DocumentFormList
		+OutputForms : CommentOutputFormList
	}
	class CommentRecord {
		+Anchor : NodeId
		+Text : string
		+Kind : CommentKind
		+Placement : CommentPlacement
		+OriginalOrder : size_t
		+Notation : CommentNotation
		+Format : CommentFormat
	}
	class SyntaxNormalizer {
		+Normalize(SyntaxModel) RewriteTrace
	}
	class RewriteTrace {
		+Transfers : AnchorTransferList
	}
	class Canonicalizer {
		+Build(SyntaxModel) FormatIR
	}
	class FormatIR {
		+Items : FormatItemList
	}
	class FormatItem {
		+Kind : FormatItemKind
		+Node : NodeId
	}
	class LineBreaker {
		-MaxChars : const size_t
		+Resolve(FormatIR) BrokenIR
		+LineBreaker(MaxChars)
	}
	class TextMetrics {
		+CountCharacters(Text) size_t
	}
	class BrokenIR {
		+Items : ResolvedFormatItemList
	}
	class CodeLayout {
		+Materialize(BrokenIR) LaidOutCode
	}
	class LaidOutCode {
		-Fragments : OutputFragmentList
		-Anchors : AnchorPositionMap
		-Ending : EndingContract
		-CodeByteCount : size_t
		+GetFragments() ReadOnlyFragmentView
		+GetSlots() ReadOnlyCommentSlotView
	}
	class SignatureExtractor {
		+Extract(SyntaxModel, NodeId) Signature
	}
	class DocCommentSynchronizer {
		+Synchronize(SyntaxModel, LaidOutCode, CommentRepository) void
		+SyncItems(SyntaxModel, CommentRepository) void
	}
	class CommentNormalizer {
		+Inspect(ReadOnlyCommentView) CommentStructure
		+Normalize(LaidOutCode, CommentRepository, OutputEncoding) void
	}
	class CommentPlacer {
		+Place(LaidOutCode, CommentRepository) CommentPlacementPlan
	}
	class CommentPlacementPlan {
		-Insertions : CommentInsertionList
		-LineStarts : OutputLineTable
		-CommentByteCount : size_t
	}
	class CommentInsertion {
		-Slot : CommentSlotId
		-Comment : CommentBlock
		-Record : CommentRecordId
	}
	class CommentBlock {
		-Lines : CommentLineList
	}
	class OutputFinalizer {
		+Finalize(LaidOutCode, CommentPlacementPlan, OutputEncoding) string
	}
	class InputIssues {
		+FirstError : optional~ErrorZone~
		+Diagnostic : InputDiagnostic
	}
	class LintAnalyzer {
		+Analyze(SyntaxModel, LaidOutCode, CommentRepository, CommentPlacementPlan) LintWarningList
	}
	class FormatResult {
		+Text : string
		+Classification : FormatClassification
		+Warnings : LintWarningList
		+Reason : FailureReason
	}
	Main --> LineBreaker : 行幅で構築
	Main --> Formatter : 設定済の工程を注入
	Formatter --> GrammarProfile : 定義の選択のみ
	InputNormalizer ..> GrammarProfile
	ParseAdapter ..> GrammarProfile
	SyntaxParser ..> GrammarProfile
	SourceProjector ..> GrammarProfile
	SourceProjector ..> SignatureExtractor : 読取専用のドキュメント化対象の判定
	SourceProjector ..> ParseAdapter : 投影時のマーカーのデコードのみ
	Formatter --> InputNormalizer
	Formatter --> ParseAdapter
	Formatter --> SyntaxParser
	Formatter --> SourceProjector
	Formatter --> CommentRepository
	Formatter --> SyntaxNormalizer
	Formatter --> Canonicalizer
	Formatter --> LineBreaker
	Formatter --> CodeLayout
	Formatter --> DocCommentSynchronizer
	Formatter --> CommentNormalizer
	Formatter --> CommentPlacer
	Formatter --> OutputFinalizer
	Formatter --> LintAnalyzer
	Formatter --> FormatResult
	ParseAdapter ..> SyntaxParser : 修復に必要な試行解析のみ
	SourceProjector --> ProjectionResult
	ProjectionResult *-- SyntaxModel
	ProjectionResult *-- CommentRepository
	ProjectionResult *-- InputIssues
	SyntaxModel *-- SyntaxNode
	SyntaxNode *-- SyntaxFacts
	CommentRepository *-- CommentRecord
	CommentRepository *-- DocumentationSite
	CommentRecord *-- CommentFormat
	CommentFormat --> NotationRules : 変更不能な定義を共有
	DocumentationSite --> NotationRules : 変更不能な定義を共有
	SyntaxNormalizer ..> SyntaxModel
	SyntaxNormalizer --> RewriteTrace
	CommentRepository ..> RewriteTrace
	Canonicalizer ..> SyntaxModel
	Canonicalizer ..> SignatureExtractor : 読取専用のドキュメント化対象の判定
	Canonicalizer --> FormatIR
	FormatIR *-- FormatItem
	LineBreaker ..> FormatIR
	LineBreaker ..> TextMetrics
	LineBreaker --> BrokenIR
	CodeLayout ..> BrokenIR
	CodeLayout --> LaidOutCode
	DocCommentSynchronizer ..> SignatureExtractor
	SignatureExtractor ..> SyntaxModel
	DocCommentSynchronizer ..> SyntaxModel
	DocCommentSynchronizer ..> CommentRepository
	DocCommentSynchronizer ..> LaidOutCode : ドキュメントの位置と独立コメントの後続境界の読取
	CommentNormalizer ..> CommentRepository
	CommentNormalizer ..> LaidOutCode
	DocCommentSynchronizer ..> CommentNormalizer : 読取専用の本文構造判定
	CommentPlacer ..> CommentNormalizer : 読取専用の本文構造判定
	LintAnalyzer ..> CommentNormalizer : 読取専用の本文構造判定
	LintAnalyzer ..> SignatureExtractor : 読取専用のシグネチャ
	CommentPlacer ..> LaidOutCode
	CommentPlacer ..> CommentRepository
	CommentPlacer --> CommentPlacementPlan
	CommentPlacementPlan *-- CommentInsertion
	CommentInsertion *-- CommentBlock
	CommentPlacementPlan ..> LaidOutCode : 配置枠の所属
	OutputFinalizer ..> LaidOutCode : 変更不能な断片を参照
	OutputFinalizer ..> CommentPlacementPlan : 配置枠へ直接挿入
	LintAnalyzer ..> SyntaxModel : 読取専用の正規化した構文
	LintAnalyzer ..> LaidOutCode : 読取専用の出力位置
	LintAnalyzer ..> CommentRepository : 読取専用のコメント
	LintAnalyzer ..> CommentPlacementPlan : 読取専用のコメントの出力位置
```

`CommentNormalizer::Inspect` は，コメントの記法・本文・順序・所属からコード例の範囲を求め，変更不能な `CommentStructure` として返す．本文を変えた後の判定は，変えた後の本文に依る．

`MaxChars` は構築後不変とし，取得用・変更用の公開メソッドを設けない．クラス図で省略した `NodeId`，`Signature`，各列及び列挙型は値型であり，原文やコメントの所有者へ遡る参照を持たない．

## 4.4 シーケンス図

整形呼出の分類（本書 9.1）が見送又は失敗と確定した時点で，其の整形呼出は原文と分類及び理由を返す．埋込内容の子の分類に対する親の処理は本書 5.6 に従う．修復に必要な試行解析は `ParseAdapter` の内部に限る．

```mermaid
sequenceDiagram
	autonumber
	participant M as Main
	participant B as LineBreaker
	participant F as Formatter
	participant G as GrammarProfile
	participant I as InputNormalizer
	participant A as ParseAdapter
	participant P as SyntaxParser
	participant J as SourceProjector
	participant N as SyntaxNormalizer
	participant R as CommentRepository
	participant C as Canonicalizer
	participant D as DocCommentSynchronizer
	participant T as CommentNormalizer
	participant L as CodeLayout
	participant K as CommentPlacer
	participant O as OutputFinalizer
	participant W as LintAnalyzer

	M->>B: LineBreaker(MaxChars)
	M->>F: Formatter(LineBreaker)
	M->>F: Format(RawSource, Language, ShouldLint)
	Note over M,F: 原文は見送・失敗時の返戻と本書 9.1 の入力と異なる結果かの判定用に保持する
	F->>G: Resolve(Language)
	G-->>F: GrammarProfile
	F->>I: Normalize(GrammarProfile, RawSource)
	I-->>F: NormalizedInput, OutputEncoding
	break 対応外のエンコーディング又は入力表現
		F-->>M: 原文と見送分類及び理由
	end
	F->>A: Adapt(GrammarProfile, NormalizedInput)
	Note over A,P: 試行解析前のリソース受理は本書 10.1 に従う<br/>意味保存の修復は入力側で完結し，確定した入力と文法が一致する解析結果は再利用する
	A-->>F: ParseInput
	break 試行解析の上限（本書 10.1）又は失敗（本書 9.1）
		F-->>M: 原文と分類及び理由
	end
	F->>P: Parse(GrammarProfile, ParseInput)
	P-->>F: ParsedTree
	break パーサーが構文木を返さない（本書 5.4）
		F-->>M: 原文と分類及び理由
	end
	F->>J: Project(GrammarProfile, ParsedTree, ParseInput)
	J-->>F: SyntaxModel, CommentRepository, InputIssues
	break 保護領域が入力全体に及ぶ（本書 5.4）又は失敗（本書 9.1）
		F-->>M: 原文と分類及び理由
	end

	Note over F,J: 此処で原文・構文木・全コメントと中核を遮断する
	F->>N: Normalize(SyntaxModel)
	Note over N: 役割から共通規則の対象を選ぶ<br/>規則順に各対象を１度だけ評価し，其の場で正規形へ書き換える<br/>テキストの生成・再解析・言語別の反復を行わない
	N-->>F: RewriteTrace
	F->>R: Remap(RewriteTrace)
	R-->>F: コメントと DocumentationSite のアンカーを移譲
	F->>C: Build(SyntaxModel)
	C-->>F: FormatIR（１度だけ構築）
	F->>B: Resolve(FormatIR)
	Note over B: 行幅を読む唯一の工程<br/>行幅が正の場合はトークンの文字数を１度数え，決定単位を行分割仕様 2.1, 2.4 の順に１度ずつ評価して選択を確定する
	B-->>F: BrokenIR
	Note over F,B: 以後，コードの折返・記号・トークンの選択を変更しない

	F->>L: Materialize(BrokenIR)
	L-->>F: 変更不能な LaidOutCode
	Note over L,O: 空行は確定済のコード断片として固定する<br/>コメント経路は空行を表す値・操作・変更権限を持たない
	F->>D: Synchronize(SyntaxModel, LaidOutCode, CommentRepository)
	D-->>F: ドキュメントの対応付・位置・所属，後続境界の置換と統合・纏め（概要の要素の追加を含む）の確定
	F->>T: Normalize(LaidOutCode, CommentRepository, OutputEncoding)
	T-->>F: 本文の正規化完了
	F->>D: SyncItems(SyntaxModel, CommentRepository)
	D-->>F: 正規化した本文に依る項目の追加と寄せの確定
	F->>K: Place(LaidOutCode, CommentRepository)
	K-->>F: CommentPlacementPlan（本文又は記号を含むコメント行の割当のみ）
	F->>O: Finalize(LaidOutCode, CommentPlacementPlan, OutputEncoding)
	Note over O: 逐語領域と確定済の終端契約を保持してシリアライズする
	O-->>F: FinalText

	opt ShouldLint
		F->>W: Analyze(SyntaxModel, LaidOutCode, CommentRepository, CommentPlacementPlan)
		W-->>F: LintWarningList
	end
	F-->>M: FormatResult(FinalText, Classification, Warnings, Reason)
```

---

# 第５章 入力受理と構文投影

## 5.1 入力表現とエンコーディング

### 5.1.1 一般

`InputNormalizer` は入力を受理出来るかを判定し，言語・エンコーディングと，BOM・改行様式（以下「入力表現」と云う）の情報を分ける．外部入力のサイズ上限は呼出側が受理境界で検査する．パーサーのリソース上限は本書 5.5 と第１０章に従う．

UTF-16, UTF-32 の BOM も本書 5.1.2 のエンコーディング宣言も無く，UTF-8 として不正な入力は，UTF-8 として不正なバイト列の各バイトを１バイトの不透明な文字とし，其の他を UTF-8 の文字として読む．不透明なバイトは構文の境界に為らない．不透明なバイトは値・名前の一部とし，行幅は１バイトを１文字と数え，規約 12.5 の文字種の判定では半角の字とする．表に無い言語の不透明なバイトと，表の言語で受理する位置の外に在る不透明なバイトは，其のバイトを含む最小の構文木のノードを本書 5.4 の保護領域とする．

| 言語 | 不透明なバイトを受理する位置 |
|---|---|
| C, C++, PHP, CSS, SCSS | 全ての位置 |
| C#, Java, Kotlin, JavaScript, TypeScript, JSON, HTML | 文字列・文字・コメント・逐語の内容，HTML の本文と属性値 |
| Ruby | コメント・埋込ドキュメント・`__END__` 以降の埋込データ，ERB の地の文 |

C# は先頭の UTF-16, UTF-32 の BOM で其のエンコーディングを判定し，デコードした文字で読む．PHP と ERB のテンプレートは処理系と同じく UTF-8, UTF-16, UTF-32 の BOM をエンコーディングの指定と見做さず，UTF-8 の BOM を地の文の内容として読み，UTF-16, UTF-32 の BOM を持つ入力は其の BOM を含む全てのバイトを上の表の不透明なバイトとして読む．其の他の言語の UTF-16, UTF-32 の BOM を持つ入力は，処理系に依って読みが分かれる為，`unsupported encoding` で見送る．

単独の CR，及び C# の U+0085 / U+2028 / U+2029 等は，其の言語が行境界として読む位置だけを正規化する．使用文法が其の位置で受理しない NUL は，本書 5.4 の入力のエラーとする．

成功した出力は，ファイル指定・標準入力の何れでも BOM 無の UTF-8 とする．但し，次の入力は元のエンコーディングを保つ．本節の不透明なバイトを含む入力は其のバイトを原文の儘残す．本書 5.1.2 のエンコーディング宣言に従って読んだ入力は，宣言のエンコーディングで出力する．不透明なバイトに隣接する字を変える変換は，変換後も其のバイトが UTF-8 として不正なバイト列の一部と為る場合だけ適用する．コメントの本文では，不透明なバイトと，全角スペースでない U+0080 以上の字だけが続く範囲の内，不透明なバイトを含む物は，字を除かず変えず，其の中と，入力で密着する前後の字との間に空白・改行を加えず，出力の同じ行で隣り合う U+0080 以上の字との間の空白は，入力の有無を保つ．本書 5.1.2 のエンコーディング宣言に従って読んだ入力へ整形で生成する字は，宣言のエンコーディングで表せる字に限り，表せない字を要する変換は適用しない．生成するコード・コメントの改行は LF とする．

先頭の BOM の直後に内容としての U+FEFF が続き，其の U+FEFF が出力の先頭に残る入力は，BOM を除いた出力の先頭の U+FEFF が再入力で BOM と読まれる為，見送る．

### 5.1.2 エンコーディング宣言

次表と次段落のエンコーディング宣言は，原文のデコードの為に読む．値・位置・字形・区切・前後のトークンは，対象言語・処理系毎の定義で判定する．

| 規定元 | 宣言の形 | 読む位置 |
|---|---|---|
| Ruby | エンコーディング宣言（`coding` の後に空白を挟み得る `:` 又は `=`） | １行目，又は `#!` の次の行のコメントだけの行 |
| Ruby の ERB | 本書 3.1 の各読みの処理系が読むエンコーディング宣言 | 本書 3.1 の各読みの処理系が宣言を読む位置 |
| Python | エンコーディング宣言（`coding` の直後の `:` 又は `=`） | 先頭の２行．２行目の物は１行目がコメント又は空行の時だけ読む． |

Ruby の処理系が１行目の `#!` 行の `-K` オプションで決める原文のエンコーディング（２行目のエンコーディング宣言が在れば其方を優先する），HTML のエンコーディングの宣言（HTML ドキュメントの先頭の範囲の `meta` 要素）及び CSS の `@charset` 規則も，エンコーディング宣言とする．BOM と，BOM と異なるエンコーディングの宣言が併存する入力の内，BOM を除くと処理系の読みが変わる物は見送る．BOM も先頭の範囲の宣言も無い HTML で，先頭の範囲より後の `meta` 要素が処理系の読みを UTF-8 以外のエンコーディングへ変える宣言を持つ入力は，処理系が構文解析の途中で其のエンコーディングへ読みを変える為，見送る．

Ruby と Python のエンコーディング宣言は，其の処理系が受け付けるエンコーディングを全て受理し，宣言に従ってデコードした文字で読む．HTML の `meta` 要素と CSS の `@charset` 規則の値は，構文の境界を 0x00~0x7F のバイトで決める為，0x00~0x7F のバイトが常に ASCII の同じ文字だけを表し，多バイト文字の一部や状態の切替に使われないエンコーディングだけを受理する．其れ以外は `unsupported encoding` で見送る．宣言のエンコーディングとして不正なバイト列を持つ入力は，処理系に依って読みが分かれる為，`unsupported encoding` で見送る．

## 5.2 パーサーへの適応

`ParseAdapter` の修復は，言語処理系の読みをパーサーへ伝える為の物に限る．可逆な保護のマーカーは原文と衝突しない様に管理し，投影時に本来のトークンへデコードする．中核のトークン，幅の計数，最終テキストへ解析用のマーカーを残さない．

修復前の診断と保護対象を控え，修復自身に因るトークンの喪失・構文変更を検出する．

| 対象 | 入力側で確定する内容 | 制約 |
|---|---|---|
| C / C++ | トークン化前のバックスラッシュと改行の連結 | 行コメントへ取り込まれる後続行も同じ意味で連結する．生文字列内の取消規則とコメント本文の保持を区別する． |
| C / C++ | プリプロセッサーディレクティブ，関数形式マクロ，ディレクティブ本文内の引用符・コメント | `#` は，C, C++ の言語仕様書がプリプロセッサーディレクティブの開始と定める位置に在る物だけをディレクティブとする．マクロ名と `(` の密着の有無を構文事実へ変換する． |
| C / C++ | リテラル内の `/*`，ディレクティブの途中のブロックコメント | 無 |
| C / C++ | 条件コンパイルに分かれたリンケージ指定の `{` と `}` | 対を成す構造の保護に限る．リンケージと条件の対応を保持する． |
| C / C++ | 型定義の名前の括弧に続く被演算子を二項式・後置の更新と読む誤り | 同じ翻訳単位の束縛で括弧の中が型と確定する場合だけ型変換と読む． |
| C++ | 型引数を持つ型の宣言を比較の式文と読む誤り | 型名・テンプレート名の束縛と言語の曖昧性解消規則から，文全体が宣言と確定する場合だけ修復する．呼出・多重定義演算を含む式を宣言へ読み替えない． |
| C# | 名前の括弧をキャストと読む誤り | `(A<B>)[0]` 等の要素アクセス・二項式と型変換を，C# の言語仕様の型変換の式の規則で区別する． |
| C# | 修飾子付の暗黙型ラムダで構文木に現れない括弧 | 省かれたトークンを復元してから中核へ投影する． |
| Java | トークン化前の `\uXXXX` の展開と，繰り返した `u` を含むエスケープの解釈 | コード・引用符・コメントの境界を変えるエスケープは展開後の構造で読む．境界を変えないリテラル内のエスケープは値を保つ．桁不足と，コード内の対を成さないサロゲートは展開せず，本書 5.4 の入力のエラーとする． |
| Swift | 演算子と密着したコメント，`?` / `!` の前置・中置・後置，見出の末尾クロージャー | 空白の意味を演算子の役割へ変換する． |
| JavaScript / TypeScript | `let`，`await`，クラスの修飾語の前後の文境界 | 非同期関数・モジュール内の `await` と識別子を区別する．`static` / `get` / `set` と，改行で別のフィールドに為る形を区別する． |
| JavaScript | 古典スクリプトの HTML 風コメントの開き `<!--` と閉じ `-->`（本書 4.2.3） | 行の終わり迄を行コメントとして読む． |
| JSX / HTML | コメント・文字参照・本文・空の式の境界 | 本文を先に意味付けし，コメントの分離に依って隣の本文を結合しない． |
| Ruby | 行頭の `=begin` から行頭の `=end` 迄の埋込ドキュメント | 保護のマーカーはドキュメント本文からデコードする． |
| Ruby | 括弧無の実引数，符号，正規表現，修飾子と文境界 | 無 |
| Ruby の ERB | タグの区切と地の文の境界，タグの中の `%%>`，出力本文を変えるタグの中の改行の有無 | タグの区切を，変換したプログラムで其の境界に置かれる区切へ対応付ける． |
| CSS / SCSS | 文字列内のエスケープしたバックスラッシュ，引用符の無い `url()` | 無 |
| SCSS | 宣言の値の中の補間 `#{…}`（引用符の無い `url()` の中の物を含む） | 宣言の終端で確定した値の中の補間だけを，囲み又は前後に密着した語として可逆に保護し，補間の中身と前後の密着を保つ． |

C / C++ のプリプロセッサーディレクティブは，連結後の１論理行として扱う．マクロの仮引数は名前・カンマ・`...` の構造として扱い，本文の文字列化・トークン連結の制約を別に保持する．行末に改行の無い入力の扱いも，言語の翻訳段階の規則に従う．

## 5.3 投影の完全性

### 5.3.1 一般

`GrammarProfile` の対応は文法・バージョン毎に検証し，ノード名・子の役割をパーサーの識別子へ１度対応付ける．

コメントを除くと前後のトークンが繋がって別のトークンに為る境界は，其の言語の読みで同じトークンと値に為る空白又は綴り（HTML の本文の `&` を `&amp;` とする等）で区切る．

意味の異なる構文を，種別・子の構造・意味の事実が全て同じ表現へ投影しない．必要な差を表せない構文は，本書 5.4 に従って保護領域とする．

`SourceProjector` は，パーサーの名前付ノードだけでなく，意味を持つ無名のトークンも対象にする．全ての入力範囲を，構文のトークン，意味を持つ境界，コメント，逐語領域又は捨てて良い空白へ分類する．

コメントは開始記号・区切・本文・終端記号を識別し，本書 4.2.3 の `Notation` と `Text` へ投影する．ディレクティブ記法は次段落の記法，ドキュメント記法は対象言語のドキュメント形式の定義の開始記号と，其の直後に定義が許すトークン境界が一致する物とする．本節のディレクティブ記法・ドキュメント記法に一致しない名前や一般の説明は通常の記号と本文へ分け，境界を定める事実が無い場合は本書 5.4 に従って保護領域とする．

コメントで表すディレクティブ記法は，本書 4.2.3 の `CommentNotation` の表で対応する記法が `//` 又は `/*` に公式ツールチェーンの定める名前を続けた物の値，TypeScript の三重スラッシュディレクティブとする `TripleSlashLine` 及び実行する処理系を指定する `HashBangLine` とする．記法は対象言語の言語仕様書，公式の言語参照又は其の原文を読む公式ツールチェーンの仕様が定める字形とする．

原文の空白を参照出来る工程は `SourceProjector` 迄とする．文字列への参照を残す場合も，其の参照先は独立して所有したトークン又は逐語領域に限り，前後の原文を読める範囲や所有者への参照を公開しない．

### 5.3.2 HTML

描画されない子やコメントを越えて隣接関係を調べる場合も，HTML ドキュメントのノードや文字参照の境界自体は消さない．暗黙に閉じる要素，空要素，SVG の文字と図形，MathML のトークンと式の並びを区別する．

スクリプトを無効化した HTML の構文解析が内容を文字として読む範囲の `<!--` を HTML コメントとして扱わない．通常の HTML と外来内容・XML の閉方も区別する．

### 5.3.3 CSS / SCSS

コメントの除去に伴うトークンの意味は投影時に確定する．CSS の `.a/**/.b` は `.a.b` と同じ複合セレクター，SCSS の同じテキストは `.a .b` と同じ子孫結合子とする．数値と単位，百分率の `%`，符号付数，減算，関数名の一部である記号を区別する．

## 5.4 入力エラーと部分整形

入力エラーの扱いは，外側の構文単位と保護境界が次表の条件を満たすかで決める．パーサーの診断が対象の文法では正当な構文に対応する場合は本書 5.2 の適応を適用し，入力の文法違反に分類しない．

| 確認結果 | 処理 |
|---|---|
| 正しい構造と全トークンを投影出来る． | 通常の工程へ進む． |
| エラーを局所化し，外側の完全な構文単位と保護境界を確定出来る． | エラー領域を保持し，外側へ同じ整形規則を適用する． |
| 閉じないリテラル，欠落した本体，境界又はトークンの喪失に依って，直近の外側を確定出来ない． | 保護領域を，境界を確定出来る最小の外側の構文単位迄広げてエラー領域とし，其の外へ同じ整形規則を適用する．最上位の文・宣言の並びでも確定出来ない場合は，前後の確定出来る最上位の構文単位の間を保護領域とする． |
| パーサーが構文木を返さない，又は保護領域が入力全体に及ぶ． | 原文を返す．本書 9.1 で分類する． |

構文のエラーを含む入力も，パーサーが構文木を返す限り整形の対象とする．本書 5.5 の拡張でも読めない正当な構文，演算子の結合を構文から確定出来ない式（本書 3.1 の両方の文法で読める古典スクリプトでは，何方の文法でも確定出来ない式），及び整形で位置が変わると意味が変わる不正なトークンも，入力のエラーと同じく本表に従って保護領域とする．保護するのは最外のエラー領域と，其の領域に接する前後のトークン境界である．内部のコメントは不透明な入力の一部とする．

エラーを越える束縛・型・評価関係を証明に使わない．保護領域を含まない独立した構文の領域には本書 6.1 の前提を満たす変換を適用する．

部分整形は保護領域の外だけを変更する．本書 5.6 で逐語保持した埋込内容も同じとする．

## 5.5 パーサー固有の制限と文法の拡張

パーサーの制限は，文法・実行時ライブラリーのバージョン，失われる情報又は超過するリソース，検出条件及び再現テストケースを対応付ける．制限は本書附属書 A の A.1 に定める．本書附属書 A の A.1 の制限に当たる入力は本書 5.4, 9.1 の条件を満たす場合だけ部分整形とし，部分整形の警告と `parser recognition failed` の付加診断を本書 11.3 に従って出す．

文法の誤読・不足は，言語の公式の文法が受理する形を，元の文法が正しく読む入力の構文木を変えずに読める様に出来る場合，構築時に文法を拡張して直し，其の構文木を変えない事を拡張の前後の比較で確かめる．公式の文法が受理しない形を元の文法が別の構文として読む誤読も，同じ方法で入力のエラーへ直す．拡張は本書附属書 A の A.2 に定める．

## 5.6 逐語領域と埋込内容

逐語領域は，テキストが値・出力・トークン照合の対象と為る範囲，本書 3.1 の読みの分かれる範囲，又は本節・本書 5.4 で保持を認めた埋込内容・エラー領域に限る．

| 領域 | 保持する物 | 処理 |
|---|---|---|
| 文字列・生文字列・正規表現・区切文字付リテラル | 内容，エスケープ，意味を持つ空白と改行 | 引用符の変更は本書 6.2 に従う物に限る．補間の式と文字列本体は区別する． |
| C / C++ の文字列化するマクロの実引数 | 実引数のトークンと，トークン間の空白の有無 | 同じファイルのマクロ定義で文字列化される仮引数に束縛される実引数を保護する．空白の量・改行は保持しない．コメントはコメント経路へ分離し，其の位置をトークン間の空白の在る位置とする（翻訳段階３）． |
| Rust の未展開マクロのトークン列 | 照合に使うトークン（言語仕様が照合の前に属性へ置換するコメントを含む）・区切，隣接する記号同士の密着 | 末尾カンマや括弧を通常の式と同じ規則で除かない．空白の量・改行・空行・インデントは保持せず，照合に使わないコメントはコメント経路へ分離し，共通の境界規則と行分割仕様のグループで出力する．照合に使うコメントは記法と本文を保つ１つのトークンとし，前後を必須改行とする． |
| PHP / Ruby のヒアドキュメント，PHP のナウドキュメント | 本文，終端，開始行との対応 | 最初の開始トークンより後の同じ行の折返禁止と本文の出現順を中間表現へ渡す． |
| PHP の `__halt_compiler()` の後 | 埋込データの全体と終端 | 無 |
| PHP / ERB の地の文 | 先頭の空白を含む出力本文，改行，行末空白 | PHP の開始・終了タグ及び ERB のタグの区切と地の文との境界と，ソース本体の PHP の開始・終了タグ及び ERB のタグの区切の数・順を保持する．末尾が地の文，又は何れかの読みで直後の改行を出力本文とする区切なら，末尾改行数も保持する． |
| Ruby の `__END__` 以降 | 埋込データの全体と終端 | コードとして解析しない． |
| Python のドキュメンテーション文字列，f 文字列のデバッグ表示 | 実行時に読まれる値と表示対象のテキスト | 無 |
| HTML の `<pre>`，`<textarea>`，空白保持要素等 | 値又は表示に使われる本文・空白・改行 | 無 |
| HTML の文書型宣言 | HTML ドキュメント内の位置と内容 | 無 |
| CSS の引用符の無い `url()` | 引数全体 | 無 |

補間の式は，本文を変えずに独立して構文化出来る範囲だけを整形する．

言語・開始境界・終了境界が入力の文法と属性の事実で定まる埋込コードは，同じ言語・構文の単独コードと同じ規則で投影・正規化する．文法の識別は入力へ，親子の所有関係とアンカーは `SyntaxModel` へ保持する．親へ内部のコメントを渡さず，埋込である事だけを理由にコメント本文だけの処理へ限定しない．

親の文法から埋込内容の本文と前後の境界を確定出来ない場合は，子の処理を始めず，親で其の埋込内容を含む構文単位を本書 5.4 に従って保護領域とする．`<script>` の内容を整形した結果を置くと，HTML の構文解析で内容の終わりが変わる場合も，其の `<script>` の要素を同じ保護領域とする．其れ以外の場合は次表に従う．

| 埋込内容又は子の結果 | 親の処理 |
|---|---|
| 対応外，又は言語・契約の事実が無い． | 本文を逐語保持し，`unsupported embedded content` を理由とする埋込の警告を出す． |
| 子が見送と為る． | 子が返した原文を逐語保持し，子の見送理由を理由とする埋込の警告を出す． |
| 子が失敗と為る． | 親も失敗とし，親の原文を返す． |

逐語保持は，本文・順序・前後の境界を保てる場合に限る．本書 5.4 の保持範囲を守った親を部分整形とし，警告は本書 11.3 に従う．子が部分整形に成功した場合も，親へ部分整形の分類を引き継ぐ．其の理由と警告は親の座標へ対応付けて１度だけ引き継ぎ，分類だけを根拠に部分整形の警告を追加しない．独立した失敗理由が有る場合は失敗を優先する．

ファイルと，本節で前後の境界を確定した埋込内容（逐語保持した物を含む）を，其々の所有領域とする．所有領域の中核結果は領域毎に１度構築し，親は子のコード断片とアンカーを共有する．子の幅は親の `LineBreaker` が領域の要素として１度数える．子のコメントはコメント経路だけで扱う．

## 5.7 束縛・制御移動・前処理の事実

### 5.7.1 一般

戻値の区分と到達可能性は確認済の構文・束縛・制御移動の事実から判定し，本書 6.6 の補完，本書 8.4 の戻値の説明の同期及び本書 9.2 の静的解析で共有する．終端は，返戻，関数外へ伝播する送出，脱出経路の無い繰返及び通常復帰しない呼出とする．呼出の非復帰の事実は，解決先の宣言・型の契約，又は次表の標準登録から得る．

標準登録は，各言語の言語仕様・標準ライブラリーが通常復帰しないと定める呼出を，言語に依らず同じ基準で網羅する．対象の同一性，導入条件，通常復帰の有無及び送出・異常終了等の効果を入力側に持つ．単一ファイル入力では次表を使い，未提供の外部の同名定義は仮定しない．入力で確認した別対象への束縛・再代入・マクロ置換を先に適用し，条件分岐等で解決が未確定の場合は名前の一致で標準登録へ戻さない．同じ標準対象の再宣言と追跡済の別名は記録を引き継ぐ．

| 言語 | 標準登録と導入条件 |
|---|---|
| C / C++ | 標準の `abort`, `exit`, `_Exit`, `quick_exit`, `unreachable`, `longjmp`, `thrd_exit`，C++ の `std::abort`, `std::exit`, `std::_Exit`, `std::quick_exit`, `std::terminate`, `std::unreachable`, `std::longjmp`, `std::rethrow_exception`, `std::throw_with_nested`, `std::nested_exception::rethrow_nested`．標準ヘッダーの `#include` で導入した宣言へ解決した呼出に適用する． |
| C# / Java | 標準型の `System.Environment.Exit`, `System.Environment.FailFast`, `System.Runtime.ExceptionServices.ExceptionDispatchInfo.Throw`, `java.lang.System.exit`, `java.lang.Runtime.exit`, `java.lang.Runtime.halt`．完全修飾名，標準の暗黙の導入又は入力の `using` / `import` から当該型へ解決した呼出に適用する．同じ短縮名の変数・型は別対象とする． |
| Go | 言語の暗黙の組込宣言 `panic`，標準パッケージの `os.Exit`, `log.Fatal`, `log.Fatalf`, `log.Fatalln`, `log.Panic`, `log.Panicf`, `log.Panicln`, `runtime.Goexit`，`*log.Logger` の同名のメソッド，`testing` の `T`, `B`, `F`, `TB` の `FailNow`, `Fatal`, `Fatalf`, `SkipNow`, `Skip`, `Skipf`．組込宣言は仮引数・ローカル名・入力中のパッケージ宣言等に依る遮蔽を反映し，パッケージの関数は入力の `import` から当該パッケージへ解決した呼出に，メソッドはレシーバーの型を当該型へ解決した呼出に適用する．`go` / `defer` の呼出は，当該文列の終端にしない． |
| Rust | 標準の `panic!`, `todo!`, `unimplemented!`, `unreachable!`, `std::process::exit`, `std::process::abort`, `std::panic::panic_any`, `std::panic::resume_unwind`, `std::hint::unreachable_unchecked`, `std::alloc::handle_alloc_error`．展開が送出・異常終了以外の制御移動と束縛を生成しない標準のマクロ `assert!`, `assert_eq!`, `assert_ne!`, `debug_assert!`, `debug_assert_eq!`, `debug_assert_ne!`, `format!`, `format_args!`, `matches!`, `print!`, `println!`, `eprint!`, `eprintln!`, `vec!`, `write!`, `writeln!`, `cfg!`, `column!`, `concat!`, `env!`, `file!`, `include_bytes!`, `include_str!`, `line!`, `module_path!`, `option_env!`, `stringify!` と，制御移動・型・束縛・借用・破棄順を変えない属性 `allow`, `cold`, `deny`, `deprecated`, `doc`, `expect`, `forbid`, `inline`, `must_use`, `warn` も登録し，其の他のマクロ・属性は効果の記録を持たない．標準の暗黙の導入又は解決済の標準パスから得る記録を使い，同名のマクロ定義に依る遮蔽を反映する． |
| Kotlin / Swift | 標準の `kotlin.TODO`, `kotlin.error`, `kotlin.system.exitProcess`, `Swift.fatalError`, `Swift.preconditionFailure`．標準の暗黙の導入，入力の `import` 又は解決済の標準パスから得る記録を使う． |
| PHP | 言語・標準の `exit`, `die`．当該対象へ解決した呼出に適用する． |
| Ruby | 組込モジュール `Kernel` の `raise`, `fail`, `throw`, `exit`, `exit!`, `abort`, `exec`，`Process` の `exit`, `exit!`, `abort`, `exec`．暗黙の組込とし，入力のメソッド定義・`alias`・`define_method` 等に依る再定義・遮蔽を反映する．`raise` / `fail` は送出，`throw` は対応する `catch` への脱出として扱う． |
| Python | 標準モジュール `sys` の `exit`，`os` の `_exit`, `abort`, `execl`, `execle`, `execlp`, `execlpe`, `execv`, `execve`, `execvp`, `execvpe`，`typing` の `assert_never`，`_thread` の `exit`，`argparse.ArgumentParser` の `error`, `exit`，`optparse.OptionParser` の `error`，`unittest.TestCase` の `fail`, `skipTest`．入力の `import` と追跡済の別名から当該対象へ解決し，`sys.exit` は `SystemExit` の送出として扱う． |

通常の関数型へ解決し，非復帰の契約が無い呼出と，入力に宣言が無く標準登録にも無い通常の名前の呼出は，後続へ復帰し得る経路を残す．入力の条件分岐・再束縛・マクロ置換等に依って呼出先が一意に定まらない場合，及び未展開マクロ呼出には此の既定を適用せず，其の事実を必要とする補完を行わない．

分岐・切替・例外処理は，全ての実行経路が終端する場合だけ終端とする．切替は不一致時の経路を含めて判定する（規約 5.4）．既定節の無い切替の不一致時の経路は，対象言語が選択節の網羅を保証する場合は到達しない物とし，其れ以外は到達可能性を確定した事実としない．送出を同じ関数内で捕捉する経路と `finally` 等を合成し，呼出が通常復帰しない事だけで関数の終端としない．

マクロの定義が見える事を効果の記録の代わりにしない．登録は解決済の対象に結び付け，生成する制御移動・型・束縛・借用・破棄順の内，補完に必要な事実を持つ場合だけ使用する．登録済のマクロも実引数の評価に伴う制御移動・効果を合成し，実引数内には本書 6.6.1 の未展開マクロ・属性の条件を適用する．

### 5.7.2 C / C++ とマクロ

マクロの状態と，値名・型名の束縛を分ける．単一ファイル入力では，対象言語が翻訳開始時の事前定義を必須とするマクロを定義済，定義の有無が処理系に依存する標準マクロ及び入力の条件ディレクティブが定義の有無又は値を調べる其の他の名を未確定，残りの名を未定義として始める．入力中の定義・取消は使用位置の順と条件分岐毎に記録し，到達可能な全ての枝で状態が一致する場合だけ確定する．外部ファイルは読み込まず，未読の `#include` とヘッダーユニットのインポートを，マクロ定義が未確定に為る境界とする．有効な `#undef` は当該名の定義を取り消す．取消済の状態は，後続の定義又は前記の境界に至る迄継続する．通常の宣言だけでマクロの定義又は未確定の状態を取り消さない．

本節の「非マクロの事実」は，入力中の宣言又は登録済の標準契約から通常の値・型・関数へ解決し，使用位置で同名のマクロ置換が無いと確定した記録とする．

---

# 第６章 構文正規化

## 6.1 変換の共通条件

`SyntaxNormalizer` は投影済の構文を共通規則で変更する．本章の言語別記述は適用条件の対応データであり，言語別の走査・処理順を定めない．

各規則は，対象の役割，必要な事実，意味保存の前提，生成する構造，変更が影響する事実，アンカーの移譲及び優先順位を持つ．規則の必要な事実の何れかが無い場合の変換は本書 2.1 に従い，本書 9.2 の対象の構文は同節の候補として検査する．

規則は固定の規則順位と構文順の全順序で１度ずつ適用する．役割別の対象列を構築時に作り，対象が無い規則を実行せず，各対象を１度だけ評価して正規形へ書き換える．後の規則が前の規則の正規形を崩さず，未処理の適用対象を生まない順を，規則の読取・書換条件から定める．互いに対象を生む規則は，定義時に１つの共通規則へ統合し，最終形を直接生成する．適用順と統合条件は共通規則の定義に固定する．独立した規則の対象列と事実抽出は共有して良いが，此の論理上の適用順と結果を変えない．

前の規則が生む後の規則の対象は，書換と共に役割別のインデックスへ反映する．同じ規則のネスト・連鎖・連続する宣言は，内側の確定済の結果を共有し，各ノードを重複走査せず１度で正規形にする．生成したノードも当該規則の正規形とする．

編集 (`RewritePlan`) は `SyntaxModel::Apply` に集約し，ノードの変更，インデックス・事実の有効性及び `RewriteTrace` を一体で管理する．独立した編集は纏め，同じ範囲を読み書きする編集は規則順に適用する．次の読取が無い中間状態の要約は作らず，読取時には必要な変更が全て反映された事実だけを渡す．

## 6.2 トークン・区切・式の正規化

トークンの変更は本書 4.2.1 の値・型・成立条件と生成形式に従い，規約に必要な候補だけを生成する．数値の近似値だけを同値の根拠にしない．型・精度・符号，文字列の値・補間及び観測するテキストを保持し，変更時は隣接境界と生成形式の依存事実を更新する．

| 対象 | 正規化 | 保持条件 |
|---|---|---|
| 数値リテラル | 規約 7.5 の対象言語の有効な接頭辞・接尾辞・指数記号・１６進桁の英字と，JSON の指数記号（規約 10.2）を大文字へ揃え，C, C++, C#, Java, Kotlin で小数点前後の `0` を補う（規約 7.5）． | 型・値を保持し，有効な綴りだけを用いる． |
| 通常の文字列 | 値を保って二重引用符へ揃える． | 二重引用符の形式が対象の文法に在り，デコード値・補間の式と其の評価順序・型が等しく，テキストの観測に差が無い場合に限る．ドキュメンテーション文字列は三重二重引用符へ揃え，其の他の，複数行の文字列の構文で書く文字列・生文字列・正規表現・テンプレートの区切は変えない（規約 7.6）． |
| 引数無の宣言 | C / C++ では `()` へ揃える． | 無 |
| 真偽値の初期化 | 規約 7.7 に従い，言語が持つ真偽値リテラルで表す． | 契約上も真偽値である対象に限り，型・値を保持する．整数のフラグ，名前の束縛又は外部契約の型を変えない． |
| 文脈上値を使わない後置増減 | 前置形を持つ言語・構文で，規約 9.7 に従って揃える． | 前後の形式で代入先，更新値，評価順序・回数及び多重定義・アクセサーの呼出が一致する場合に限る．其の事実が無い候補は本書 9.2 の静的解析の対象とする． |
| 真偽の判定だけに用いる値 | 値が `0`, `1` の整数の数値リテラルの内，其の値が格納・受渡を経ずに真偽の判定にだけ届く物は，同じ真偽を表す規約 7.7 の真偽値リテラルで表す． | 其の数値リテラルが届く全ての判定で，判定される値に構文上為り得る式を，１つの式を包む括弧と，条件に依って被演算子の何れかを選んで結果とする演算とを辿って数えた物が全て，対象の数値リテラル又は真偽値リテラルであり，其れ等の数値リテラルを全て真偽値リテラルへ換えても，値が判定に届く迄の演算が其の外の値に行う変換と，対象言語の処理系の受理が変わらず，其の処理系が，コンパイル時の制御フローの解析で，元の数値リテラルと真偽値リテラルの何方の値も用いるか，何方も用いない場合に限る． |
| 無条件の反復 | 初期化・更新を持たず，条件を持たないか前判定の条件が真偽値リテラルの真である反復の構文は，規約 8.4 が其の言語に挙げる無条件の反復の形で表し，挙げない言語では条件反復の構文と真偽値リテラルの条件で表す（規約 7.7）． | 前後の形式で，本書 2.1 の保存の対象と処理系の受理が変わらない場合に限る． |
| C / C++ の `sizeof` | `sizeof(X)` の形へ揃える． | 無 |
| C / C++ の `const` | 基底の型への修飾は型の前，ポインター自体への修飾は対応する `*` の後へ置く（規約 3.11, 6.4）． | 無 |
| Go / Kotlin / Swift / Ruby の文末 | 不要な行末セミコロンを除く． | ブロック仮引数内，括弧で包む複文及び補間の `;` と，同行の文区切，継続との衝突回避，ヒアドキュメント開始行等で必要な物は残す． |
| 空の文・空の宣言 | 文法が必要としない空の文・空の宣言・空のメンバー（重複した `;`，関数・メソッドの本体の後の `;` 等）を除く． | 制御構文の本体，ラベルの対象，`for` の見出，型定義・列挙子の並びの終端等，文法が必要とする物は残す． |
| PHP の終了タグが終える文 | `<?= $x; ?>` 等の終端を明示する． | 宣言本体の `}`，見出の `:`，地の文との境界を保持する． |
| JavaScript / TypeScript の `typeof` 比較 | 文字列リテラル又は双方の `typeof` との比較を厳密比較へ揃える． | 無 |
| JavaScript / TypeScript の文末 | 文の終端を明示する． | 式で終わる宣言・代入・export と，関数・クラスの宣言本体を区別し，二重に補わない． |
| TypeScript の型本体 | セミコロンとカンマの何方も使える境界はカンマへ揃え，冗長な末尾区切を除く． | 文法上必要な区切を保持し，クラスのメンバーのセミコロンとは区別する（規約 3.12）． |
| Python の単純文 | 文毎の行へ展開し，区切と末尾の `;` を除く． | 投影済の本体への所属と実行順を保つ． |
| HTML の空要素 | 通常の HTML の空要素の不要な `/` を除く． | SVG / MathML 等の外来内容，XML としての契約，本書 5.3.2 の内容を文字として読む範囲は対象外 |
| CSS / SCSS の色 | １６進色の桁を大文字へ揃える． | `url(#fade)`，セレクターの ID，カスタムプロパティーの値は色として変更しない． |
| CSS / SCSS の宣言末尾 | 各宣言の末尾に `;` を付ける． | 空のカスタムプロパティーの空白の値を消さない． |

末尾カンマは，単なる区切である場合だけ除く（規約 3.12）．Go の折返に必要なカンマは行分割仕様 2.4 で確定する．

Ruby / Python の行継続や文区切の違いは，投影済の文・式の構造として正規化する．

## 6.3 不変指定と束縛

| 言語 | 対象 | 変換の成立条件 |
|---|---|---|
| C / C++ | ローカル変数への `const` | 再代入・変更が無く，型照会・多重定義の解決・テンプレートの推論・ムーブ・キャプチャへの影響が無い事を確認出来る事．アドレスの取得・非 `const` 参照への束縛・変更する呼出等が在れば変換しない． |
| Java | ローカル変数への `final` | 再代入が無く，定数変数化に因る影響（型・評価・到達可能性への影響を含む）が無い事． |
| Rust | `let mut` から `mut` を除去 | 可変借用・呼出・捕捉等に可変性を必要としない事．未展開マクロや名前の正規化を追えない範囲を除く． |
| Kotlin | 関数内の `var` から `val` | 再代入が無い事 |
| Swift | 関数内の `var` から `let` | 再代入・変更が無く，型・キャプチャへの影響が無い事を確認出来る事．`inout` の実引数・`mutating` の呼出等が在れば変換しない． |
| JavaScript / TypeScript | `let` から `const` | 全ての束縛名に再代入が無く，初期化子が存在する事．直接の `eval`，解釈を追えないエスケープ識別子，他のスクリプトと共有される最上位の束縛を除く．TypeScript では加えて，各束縛の型（初期化子からの推論型，export した束縛を他のモジュールから見た型を含む）への影響が無い事を確認出来る事． |

変換後の宣言は，元の修飾・属性・委譲を保って対象言語の処理系が受理する物に限る．

分割代入・残余・反復変数は其の全ての束縛名を解析する．同じ宣言内で不変指定の可否が異なる場合は，意味を保って分離出来る宣言を宣言子毎に正規化する．初期化順序，スコープ，export，属性及び宣言子毎の型の違いを保持する．

## 6.4 括弧の正規化

### 6.4.1 一般

括弧を「構文の区切」「意味を持つグループ」「省略可能なラッパー」に分類する．省略可能なラッパーは，最内の内容と外側の文脈が次表の何れかに該当する場合だけ保持し，其れ以外の重なりを除く．逐語領域又はテキストを表示する構文には，此の除去規則を適用しない．

| 観点 | 保持する代表例・条件 |
|---|---|
| 文法上の必須記法 | 制御構文・型変換の区切，Java の `synchronized`，Rust のタプル，PHP の必要な三項のネスト，JavaScript の `??` と論理演算の混在，Python の単独の代入式 |
| 演算子の結合 | 内側と外側の優先順位・結合性が変わる場合（`a - (b - c)`，非結合の比較・範囲・Swift のシフト等） |
| 文頭の解釈 | JavaScript / TypeScript の関数式・クラス式・オブジェクト式，アロー関数が返すオブジェクト，指示文へ変わる文字列だけの式 |
| 呼出と参照の区別 | `(a.f)()` がフィールドの関数からメソッド呼出へ変わる言語，C / C++ の関数形式マクロの展開を抑える `(f)(x)`，PHP のプロパティーのクロージャー |
| 後置連鎖と短絡 | `(a?.b).c`，実引数無の `new` のレシーバー，生成式と後続の呼出・タグ付テンプレートの結合 |
| 型と式の曖昧さ | C / C++ の名前と型を判別出来ないキャスト，型引数に読まれる比較，C++ のテンプレート内の `<` / `>` |
| グループ内の値の構造 | カンマ式，タプル，展開要素，複数の名前付要素を持つ型アサーション等．括弧の除去で要素を外の並びへ分けない． |
| 語又は式の後続取込 | Swift の `try` / `await`，Ruby の括弧無呼出・終端の無い範囲・`not` / `defined?`，末尾へ伸びるラムダ等 |
| トークンの融合 | `--` / `++` / `&&` / `!~` / `!!` 等へ融合して読みが変わる前置記号の隣接，Swift の密着した記号 |
| スコープ・型・値の差 | C++ の `decltype((x))` と `decltype(auto)` の返戻，PHP の参照返戻，Python のアノテーション対象 `(x): T`，マクロの実引数の端 |

### 6.4.2 演算子の比較

`yield` / `throw` / `return` / `break` / `include` / `require` / `print`，ラムダ等の後続を取る式を，演算子の記号が無いと云う理由で最も強い式としない．

型の後で閉じる `as`, `satisfies` と，後続の `<`, `<<`, `&`, `|`, `?` 等を型へ取り込む文脈を区別する．反復見出の `in` / `of`，C# の問合せ式の `in`，PHP の `as` は，通常の二項演算子として比較しない．Python の内包の反復対象は，通常の `for` と同じ式を全て受理する物として扱わない．

### 6.4.3 文頭・値位置・後置位置

後置のレシーバーの括弧は，括弧内の左側の構造が当該後置演算のレシーバーとして文法上成立し，除去の前後で演算の結合が等しい場合だけ外す（`(a + g()).h` は外さない）．

JavaScript / TypeScript では，文頭の `let [`，for-of の `let` / `async`，for-in の左辺，`export default` の後，アロー関数の本体の括弧は，外すと宣言・指示文・別のループ構文として読まれる場合は外さない．`for` の初期化子内の `in` の括弧は，括弧・トークンの区切又は内側の関数本体に依って当該初期化子の演算子と為らない範囲だけで外す．

ラムダ，アロー関数，`if` / `match` / `when` 式等は，値全体を占め，後に区切しか続かない位置なら不要なラッパーを外す．後続の演算子を本体又は型へ取り込む位置では保持する．

### 6.4.4 C / C++ とマクロ

| 除去する括弧 | 適用条件 |
|---|---|
| 通常の値式の単独名を直接包む１対 | 当該名に使用位置で非マクロの事実（本書 5.7.2）が有る場合だけ除く．重なるラッパーの外層は，本書 6.4.1 の其の他の保持条件に触れなければ除く．型・宣言及び呼出等の必須の区切は此の１対に数えない． |
| `(f)(x)` の呼出先のラッパー | 前行に加え，除去に依って関数形式マクロの呼出へ変わらない事を確認する． |
| 呼出の実引数の左端・右端のラッパー | 関数形式又は別名のマクロへ解決する呼出先と，マクロの状態が未確定の呼出先では保持する．文字列化する実引数は本書 5.6 に従う． |
| 演算子を持つ式全体のラッパー | 単独名の条件を式中の各名へ広げない．演算子の結合，マクロの実引数・展開，型・値等の保持条件で判定する．展開に因るトークン・結合・実引数の数の変化を判定する事実が無い場合は，本書 6.1 に従う． |

`return` / `co_return` の値全体と，カンマへの展開が投げる値を変える `throw` を区別する．

### 6.4.5 Python のタプルとパターン

タプルの括弧は，戻値・代入・反復対象・`del`・添字等，括弧無のタプルを置ける文脈だけで外す．

`as` パターンの結合は保持する．

１要素でカンマの無いパターンのラッパーはタプルと区別して外す．

### 6.4.6 型の括弧

原子の型，又は型全体を置く位置の冗長なラッパーは外す．合併・交差・関数・条件・`keyof`・参照・チャネル等の被演算子の括弧は，型演算の優先順位と結合方向及び後続トークンの所属が除去の前後で一致する場合だけ外す．

### 6.4.7 省略可能な仮引数・実引数

空の仮引数・基底の並びの括弧と，ラムダ・クロージャーの仮引数の並びの括弧は，対象言語の文法で括弧無の形が同じ構文と意味を表す場合に省略する．

空の実引数の並びの括弧も同じ条件で省略する．

## 6.5 本体と波括弧

### 6.5.1 一般

本体の文数は構文から数え，コメントと見出の部品を数えない．単一文のラッパーは，波括弧を省略出来る言語・構文でのみ除く．空の本体，宣言，言語仕様で必須の本体，スコープ・リソースの寿命を持つ本体は保持する．

波括弧は，除去の前後で各 `else` の所属する `if` が同じ場合だけ除く．本体末尾のループ・ラベルを辿った先の閉じて居ない `if` にも此の対応を適用する．内側と外側の何方か一方を包めば足りる形は，外側だけを包む一意の構造へ正規化する（規約 8.1）．`else` の本体が単一の `if` で同じ結合を保つ場合は `else if` の連鎖へ揃える．

パーサーと処理系で枝の所属が異なる形は，入力側で正しい所属を確定してから扱う．

本体自身の必須展開や do-while 等に必要なラッパーは，構造規則として保持する．幅超過だけで必要に為る波括弧は行分割仕様 2.4 の条件付表現として確定する．

### 6.5.2 Ruby の構文

単一文で `else` を持たない `if` / `unless` / `while` / `until` は，修飾子形でも本体・条件中の名前の束縛，代入，正規表現の捕捉，結果の値，評価順序・回数が同じ場合に修飾子へ正規化する．

`case ... in` の対象式と最初の `in`，終端の無い範囲，ヒアドキュメントを開始する見出は，其の構文上必要な区切を保持する．

## 6.6 通常関数の末尾の返戻

### 6.6.1 一般

通常関数は，名前を持つ関数・メソッドの定義，コンストラクター，デストラクター及びアクセサーで，本体が文の並びである物とする．ラムダ・無名関数・クロージャー，初期化のブロック，式本体，ジェネレーター・コルーチン，戻らない型を宣言した関数，値を返さない関数の空の本体及び Python の中身の無い本体（ドキュメンテーション文字列・`pass`・`...` だけの本体）は補完の対象としない．値を返さない通常関数の末尾へ到達する場合は規約 5.4 の返戻文を補い，C / C++ のエントリーポイントには空の本体を含め `return 0;` を補う．Ruby は本書 6.6.2 に従う．

実行上と対象言語のコンパイル時の到達可能性を区別し，値・評価回数・寿命・脱出先と構文の成立を保てる場合だけ返戻文を補う．挿入に必要な到達可能性・型・束縛・借用・破棄順・リザルトビルダーの事実の何れかが無い候補は補完しない．

Rust の値を与える末尾式は，場所・値の区分，一時値とローカル変数の破棄順及び借用を保持出来る場合だけ返戻文にする．関数のシグネチャ又は本体に，効果の記録が無い未展開マクロ呼出が１つでも在る場合は補完しない．本体にはネストした通常ブロック・クロージャー・非同期ブロックを含め，独立した名前付関数の本文とマクロの定義本文は含めない．関数，シグネチャ・本体内又は包含項目に付く属性の役割・効果が未登録の場合も補完しない．有効な枝が未確定の `cfg` / `cfg_attr` がシグネチャ・本体・属性を変える場合も同じとする．

Swift の暗黙の返戻は，リザルトビルダーの明示・推論適用を含む構文・型・束縛を確認し，同じ値と動作を保てる場合に明示する．

### 6.6.2 Ruby の構文

明示的な `return` はメソッド本体及び rescue 節の末尾の値を対象とし，ensure，通常のブロック，ネストの別関数へ越境しない．`end` を用いない式本体の定義は，幅に依る合法な折返の有無に関わらず其の形式を保つ（規約 5.3）．

`not` で始まる式，改行又は空白で始まる正規表現，符号で始まる式，括弧内のレシーバーの内で `return` を前置すると演算の結合又はトークンの隣接が変わる物へ `return` を加える場合は，元の演算の結合とトークンの隣接を保つ括弧で包む．符号と数値が独立した演算の場合は，符号付の数値リテラルとして読まれないラッパーにする（入力の `- 1.abs` 等）．必要なラッパーは構文として表す．

## 6.7 宣言の分離・統合と並替

統合の対象は規約 6.2 の関数内の宣言とする．宣言子単位で本書 6.3 の不変指定を確定し，同じ所属範囲でカンマに依る一括宣言として表せる最長の連続範囲を１つのグループへ統合する．クラス・列挙のメンバーと最上位の宣言は，分離出来る複数宣言子を１宣言毎にする．

各宣言を，共有する指定と順序を持つ宣言子列へ分解する．共有する指定（宣言種別・型指定・修飾・属性を含む）と所属範囲を比較キーとし，文の列を左から１度走査して，併記の成立条件を満たす間だけ同じグループへ追加する．異なるキー又は越えれない境界でグループを確定する．宣言全体で型を共有しない形式では宣言子の型をキーへ含めない．

型注釈の削除，共通型への変換又は推測した型の付与で統合条件を作らない．識別子の綴り，用途，使用箇所及び元の一括・個別記法も判定に用いない．キーと成立条件に必要な構文事実はインデックスから得る．

宣言以外の文・本体・プリプロセッサーディレクティブの境界を跨がず，初期化の評価順序と回数，束縛開始，各宣言子の型・修飾，属性及びリンケージを保持する．Go の多値初期化，定数仕様の省略及び `iota` の値も保持する．変換の前提は本書 6.1 に従い，初期化子同士の依存の有無だけで統合を禁じない．

C / C++ で宣言子に属する部分（ポインター・参照を含む）は，宣言子側に保持する．仮引数列は対象に含めない．

幅超過時の宣言分割は `FormatIR` の選択肢として表し，共有する指定と各宣言子の型注釈を保持した儘 `LineBreaker` が選ぶ．コメントの移譲は `RewriteTrace` と本書 8.2 に従う．

１つのインポートの中の名前付の指定子は，指定子毎の読込・評価を伴わずに束縛だけを作る場合，規約 2.2 の同じ分類の中の名前の順に並べ，別名・型指定を保つ．

---

# 第７章 整形中間表現とソース出力

## 7.1 `FormatIR` の契約

`Canonicalizer` は構文の役割と生成形式へ共通の組立規則を適用し，正規化した構文を後行順に１度辿って次の要素を出力順の列として生成する．各ノードが生成する要素は，子の要素と，自身のトークン・範囲及び子の間の境界を表す下表の要素に限る．空の要素は生成時に省く．

| 要素 | 意味 |
|---|---|
| `Token` | デコード済のトークン又は規則から生成する固定トークン |
| `Space` | トークンの区切又は規約が要求する空白 |
| `SoftBreak` | 平坦時と折返時の表現が定義された選択可能な境界 |
| `HardBreak` | 構文・意味又は構造規則に依る必須の改行 |
| `Group` | 共通の選択単位を持つ平坦形・展開形の組 |
| `IfBroken` | 指定したグループの展開時だけ出す記号又は断片 |
| `IndentScope` | 本書 7.3 で内容を１段深くする範囲の深さ |
| `BlankLine` | 本書 4.2.1 の空行比較の値と構文単位の範囲を持つ規則．確定した行数と合わせて `CodeLayout` が具体化する． |
| `AnchorMark` | ノード・トークン・所属文へ戻れる出力上のアンカー |
| `Verbatim` | 本書 5.4, 5.6 に限定する変更不能な領域と出力制約．通常コメントを包まない． |
| `OwnedRegion` | 本書 5.6 の所有領域の出力を置く位置．領域の幅とアンカーを保持し，本文は所有領域が持つ．`CodeLayout` は生成コードの行だけを所属深さへ置き，逐語内容を変更しない． |
| `DeclarationSplit` | 行幅に依り複数の宣言へ分ける統合宣言．本書 6.7 の共有指定と宣言子列，区切及び宣言間の改行を持ち，行分割仕様 3.1 の区分を `LineBreaker` が選ぶ． |

`IfBroken` は，参照するグループ又は行分割仕様 2.4 の決定単位が占める範囲の内側に置く．`Group` の各選択肢は同じ意味を持ち，必須の構文と逐語内容を保持する．

## 7.2 構造に依る展開

### 7.2.1 一般

本体の役割・文数と子の必須展開から，幅非依存の改行を決める．規約 3.2 の非空の宣言本体と規約 8.1, 8.4, 8.7 の波括弧付の非空の制御本体は，開始記号の後，文・宣言間及び閉記号の前を `HardBreak` とする．単一文本体は規約が同行形を認める場合だけ平坦形を持たせ，２つ以上の文・宣言の本体と，最上位及び PHP / ERB のタグの中の２つ以上の文・宣言（最上位では，空白が表示へ現れない境界で区切られる要素・本文を含む）の並びは，文・宣言毎に展開する．空の本体は合法な空の形へ揃える．

Ruby の空の `if` / `while` 等は必要な `then` / `do` を使う．

ドキュメント化対象の定義（本書 8.1.2）は，コメントの有無に依らず前置属性を含む定義の開始を独立したコード行へ置く．

Ruby の分岐は複数文本体の節だけを展開し，単一文本体は次の節境界迄を平坦形とする．`case ... in` を除き，全節が単一文なら１行の候補を作る．`case ... in` は対象式の後，各節（`in` 節と `else` 節）の前及び `end` の前を必須改行とする．

### 7.2.2 PHP / ERB

PHP の開始・終了タグと ERB のタグの開始・終了の区切の移動で出力本文を増減させない．PHP のタグ（開始タグから終了タグ迄，終了タグの無い入力では入力の終わり迄）又は ERB のタグの中に改行を置く場合は，開始の区切の後と終了の区切の前を必須改行とし，終了の区切の行を内容の最初のコードの行と同じ深さ（コードの行が無い場合は其の位置の構造の深さ）とする．

代替構文の `:` から `endif` / `endforeach` 等迄は本体の範囲として扱う．空の本体は合法な同行形を使い，地の文の直後へ改行を追加しない．見出直後の `?>` が空の本体を意味する場合は，後続の地の文を条件付の本体に取り込まない．

## 7.3 インデントと空行

本体と行を跨ぐ括弧対は内容を１段深くし，閉じの行は，閉じから後を開始側の深さへ戻す．括弧対は，行分割仕様 1.2 の開きの区切と同じ構文の閉じの区切の対，タグの開始と其のタグの閉じ（規約 3.10）の対，及び要素（名前の無い要素を含む）の開始タグと終了タグ（終了タグを省いた要素では要素の終わり）の対とし，其の間を内容とする．同じ行で開く本体と括弧対が複数在る場合も，内容は合わせて１段だけ深くする．HTML の空白保持要素の本文に保つ改行に続く行は，行頭の空白に含まれる水平タブの個数を，スペースの混在に依らず其の行の深さとする．其の他の HTML の本文に保つ改行は，深さを決める時は行を分けない物とする．

アクセス修飾子，`case` / `default`，goto・ループのラベル及び対応する Ruby の節見出は，規約の対象に従って内容より１段浅くする．

生成するインデントはタブとする（規約 3.1）．本文・リテラル・データの内部へインデントを挿入しない．

空行は本書 4.2.1 の空行比較の値，確定したコードの行数及びアクセスセクションから規約 3.4 に従って決め，変更不能な断片として出力する．

## 7.4 出力の終端

`OutputFinalizer` は `LaidOutCode` の確定済のコード断片と，`CommentPlacementPlan` の各配置枠のコメントを順に書き出す．出力順の決定は配置枠の識別子で行い，別の合成結果を構築しない．書出後の全文走査・再編集は行わない．

生成コードの行末空白は `CodeLayout`，コメントの行末空白はコメント経路で予め処理する．通常の非空のコード出力は末尾改行を正確に１つとし，コードが空でもコメントの行が在る場合は其の行を終える改行を出す．コードもコメントも無い結果は空の儘返す．

本書 5.6 で保持する終端・末尾改行数と，逐語領域の CR・LF・タブ・行末空白を変更しない．

---

# 第８章 コメント処理

## 8.1 分離と所属の確定

### 8.1.1 コメントの分類とアンカー

`SourceProjector` は原文中のコメントを独立・行末・文中の３種別に分類し，構文のアンカーと所属を確定する．終端の後に同じ行のコードが続く物は文中とし，其の他は，開始の前に同じ行のコードが在る物を行末，無い物を独立とする．PHP の同じ行の `?>` はコードの行の終端として扱う．

此の分類では，コメントを同じ行のコードに数えない．

| 原文での関係 | アンカーと所属 |
|---|---|
| 後続の構文を説明する独立コメント | 後続の構文又はトークンの直前の境界へ結び付ける． |
| 本体の最後の独立コメント | 後続の閉記号・後続節，又はインデントで閉じる本体では後続のコード行の境界へ結び付ける． |
| 閉じと次の節の間のコメント | 原文のインデントに依らず次の節へ所属させる． |
| トークンの間の文中コメント | 前後のトークン，区切・閉じの内外及び所属する構文を記録する． |
| 見出直後の行末コメント | 本体の最初の文と見出の境界の所属を記録し，見出の境界が在るコード行の行末へ置く． |
| 構文の閉じの後の行末コメント | 其の構文の末尾へ結び付ける． |
| 構文の途中の行末コメント | 直前のトークンの末尾へ結び付ける．其のトークンが，前で折る参照の記号（行分割仕様 1.2）の時は，参照の前のトークンの末尾とする． |
| コメントだけの要素・条件付前処理の枝，囲みの在る本体及び空の括弧 | 其の要素・枝・本体・括弧の終端境界へ結び付ける． |
| 所有領域の末尾の独立コメント | 所有領域の終端へ結び付ける． |
| コメントだけのファイル | 根に結び付け，独立した出力位置を用いる． |
| JSX のコメントだけの式 | 文中コメントは空の式の内部，独立・行末のコメントは式を含む文の前の境界へ結び付け，本文の境界を維持する． |

行末コメントでは，開始記号直前の区切空白に含まれる水平タブ (U+0009) の個数を，半角・全角スペースの混在に依らず `CommentFormat::LeadingTabCount` に記録する．其れ以外及び新規記録は０とする．対象は同じ行の先行コード又はコメントとの区切とする．元の空白列・表示桁は保持せず，アンカーの移譲と本文正規化でも此の値を変えない．

### 8.1.2 ドキュメント化対象の定義と既存ドキュメントの認識

ドキュメント化対象の定義は，規約 11.4 の名前付関数の定義（既定・削除の節 (`= default`, `= delete`) に依る定義を除く）とし，構文から決める．

既存ドキュメントは次の規定で認識する．

- ドキュメントは，投影済の記法・ドキュメント形式と，型・メンバー（値として作る物のメンバーを含む）・宣言の部分（定義・型・メンバーの見出の中の宣言子・仮引数・型仮引数）・最上位の宣言（インポートとプリプロセッサーディレクティブを含む）又はドキュメント化対象の定義への所属（所属は本書 8.1 で確定し，所属先が宣言の部分・型・メンバー・最上位の宣言とドキュメント化対象の定義の何れにも当たる時はドキュメント化対象の定義とする）で認識する．
- 内側のドキュメント記法は本書 4.2.3 の通り囲む項目（ファイル・モジュールを含む）へ所属する．
- 宣言の部分に付くドキュメントは其の部分を説明対象とし，ローカルの型と値として作る物のメンバーのドキュメントは囲む関数の説明と区別する．
- 其れ以外の通常の文（最上位の文を含む）に付いたドキュメント記法は通常コメントとして扱う．

## 8.2 アンカーの移譲と順序

構文の並替ではアンカーの `NodeId` を維持する．ラッパーの除去・追加，宣言の統合・分割，返戻又は修飾子形への変換では，`RewriteTrace` と中間表現のアンカー対応に従う．移譲は先行・末尾・内部の関係を区別する．独立コメントの境界トークンが除かれる場合も，対応する後続境界又は所有領域の終端を記録する．行末コメントのアンカーのトークンが除かれる場合は，其のトークンが属する構文で前に残る最後のトークン，無ければ後に残る最初のトークン，何れも無ければ前のコードの最後のトークンをアンカーとする．文中コメントは，除かれる空文の他にコメントだけを持つ要素・条件付前処理の枝・括弧及び囲みの在る本体では，其の終端のトークンが残れば其れを，後続のトークン（除かれる空文を除く）が区切・閉じの物と，所属する構文に後続のトークンが無い物では，除かれる区切を除いて読み，直前のトークンで終わる最も外側の構文又は節見出が在れば其れを，其の他では，残る後続のトークンをアンカーとする．此の構文は，原文で連続するトークンから成る物に限る．文・宣言の並びの全体，所属する構文の要素の並びの全体，ラベルで始まる物，及びコロン又は `;` で終わる見出に文・宣言の並びが続く物は数えない．此の区切は，ラベル・節見出のコロン，空文の `;`，及びコメントだけを持つ括弧の開き・閉じを含み，其の他の囲みの開き・閉じを含まない．此の閉じは，本体・要素・条件付前処理の終わりだけを示すトークンを含む．所属する構文は，原文で両隣に在るトークンを含む最小の構文とし，`case` / `default` の見出と続く文の並びは１つの構文とする．独立した通常コメントの境界トークンが `LaidOutCode` でコード行の途中に為った場合は，`DocCommentSynchronizer` が其のコード行の先頭のトークンを後続境界とし，アンカーも其のトークンとする．此の置換は本書 8.4 の統合・纏めの対象を決める前に行う（本書 8.4 で通常コメントへ変えた物を含む）．パーサーのノードの寿命，原文のバイト位置又は再解析時の経路の推測へ依存しない．

括弧（行分割仕様 1.2 の開きの区切と閉じの区切の対の内，本体の囲みでない物とする）の内側に在るコメント，括弧の前に在るコメント及び括弧を閉じた後のコメントの関係を保持する．分割した宣言が共有する指定に付くコメントは最初の宣言だけへ移す．宣言を分割又は統合した場合，元の宣言の全体をアンカーとする文中コメントは，元の宣言の最後の宣言子へ運び，行幅に依る分割の前の宣言が其の宣言子だけを持つ場合は，其の宣言の全体へ運ぶ．宣言子又は其の中のトークン・構文をアンカーとするコメントは，アンカーを変えずに当該宣言子と共に移す．統合した宣言で，共有する指定でないトークンが他の宣言の物と１つに為る時は，其のトークンをアンカーとする文中コメントを，原文で其の直前のトークンが元の宣言の最後の名前なら其の名前の直後へ，他の物なら１つに為ったトークンの直前へ置く．行幅に依り分割した宣言で，共有する指定が宣言子の名前又は宣言子の直後に続く時は，其の名前又は宣言子をアンカーとする文中コメントを，其の宣言子の直前へ置く．

同じ種別のコメントは，本書 8.4 で置場を定める物を除き，原文の順を保つ．構文の並替又は修飾子化でアンカーの順が変わる場合は，アンカーに従って移動する．異なる種別の前後関係は，種別を保つ為に変わって良い．同じ配置先では，行の前・行内・行末・後の独立行を区別した上で，元の順を安定して適用する．

## 8.3 本文の正規化

### 8.3.1 一般

`CommentNormalizer` は本文の論理行と表記を正規化する．説明内容の生成・翻訳・要約・漢字化は行わない．

### 8.3.2 文区切・句点と行頭の区切子の除去・空白整理

本文の文区切，句点除去，行頭の区切子の除去及び空白整理は，次の規定に従う．

- 本文が空で，記法が本書 5.3.1 のディレクティブ記法でないコメント行を，空のコメント行とする．
- 空のコメント行を除いた本文の論理行を前から順に処理する．前の論理行迄の処理の後の形（文区切で出来た論理行を含む）で開き閉じて居ない行単位のコード例（其の形式が本書 8.4 の読みで行を単位として開閉するフェンス等のコード例）の中の行は其の儘保ち，其れ以外の入力の論理行は次の順に処理する．
	1. 行頭の区切子の除去の後の形で読み，其の行の本書 8.3.4 の表のコード・値・記法の保持範囲を１度だけ確定してから，括弧・クォートの対応を１度だけ確定する．対応は文区切の後に改めず，前の論理行で開き閉じて居ない物を引継ぎ，閉じは其の行と後の入力の論理行（同じ形で読む）で探す．
	2. 其の形で文区切を行い，最初の文境界迄を１つの論理行として，句点除去（点列は下の規定に依る），空白整理を此の順に行う．
	3. 最初の文境界より後ろは，同じ入力の論理行の残りとし，上のコード例の中なら其の儘保つ．其れ以外は入力の字の儘，行頭の区切子の除去の後の形で読み直し，確定した保持範囲と括弧・クォートの対応を引継いで手順２から処理する．
- 本書 8.3, 8.4 の他の規定が本文の論理行を読む時も，上のコード例の中の行を除き，文区切の後の論理行を含めて行頭の区切子の除去の後の形で読む．
- 行頭の区切子の除去と句点除去で本文が空に為った論理行は，空のコメント行として其の場で除く．
- 文字参照を読むドキュメント形式（Doxygen，C# の XML，従来の Javadoc，本文を Markdown で読む形式（Java の Markdown 形式・Rust・Kotlin の KDoc・Swift・PHPDoc），JSDoc）の，其の形式が参照を読む箇所の `;` で終わる文字参照（Doxygen は其のマニュアルの HTML Commands の表の名前（HTML 4 の名前と `&tm;`, `&apos;`）の参照，C# の XML は定義済の５つの名前と数値の参照，其の他は HTML の名前と数値の参照）は，規約 12.5 の実文字列として表す字で判定し，除かず変えない．参照の句点は句点とせず，点列と区切子の連なりに含めない．
- 本書 8.3.4 の表で確定した保持範囲の中の字は，文字種の判定（一区切・語・空白）では，コード例・トークン・数式・値（コードスパンを含む）の範囲は規約 12.5 の数式・コード片の字として半角とし，ドキュメントの構造の範囲は規約 12.5 の通り記法の構文の字を除いた実文字列の字とする．
- 本文の全角スペースは規約第１２章のスペースとして整え，タブと其の他の Unicode の空白 (Zs) は整えない．
- 区切子の字は規約 12.5 の疑問符・感嘆符・コロン・セミコロン・句点・読点と和文の `。`, `、` とする．連続する `.` / `．` / `。` の列（点列）の半角の `.` は，入力の論理行で，点列の直後に空白・行末又は閉じが続く時と，点列の中の其の `.` より右に括弧・クォートの外側の全角の句点が在る時だけ句点とし，其れ以外は区切子としない．
- 行頭の区切子の除去は，文区切の後の各論理行の本文の先頭の空白（スペース・タブ・全角スペース）の後から，区切子の字が隙間無く又は空白を挟んで続く最長の列を，其の前後の空白と共に，文字種を選ばずに除く．
	- ドキュメントの説明項目の行の本文は，本書 8.4.1 の項目の記法と其の引数（対象名・型・方向・既定値等）を，其れ等に付く記号（Swift の一覧の `- ` と `:`，C# の XML の属性の引用符と `>`，Doxygen の `[in]`・JSDoc の `[x=1]` の括弧，区切の `-` 等）と其の後ろの空白と共に除いた後の本文とし，除いた空白は保つ．文区切の箇条でも同じとする．
	- 列には，上の点列の規定で区切子としない半角の `.` と，本書 8.3.4 の表で確定した保持範囲の中の字を含めない．
	- 列と空白（項目の記法・引数の後ろの物を含む）には上の文字参照を含めず，何れも参照の前で終わる．
- 区切子の字が区切子かは入力の論理行で１度だけ決め，文字種の選択・句点除去・空白整理・文境界（連なりの中の句点の後ろの境界を含む本書 8.3.4 の物）は何れも其の結果に依る．区切子としない字は入力の儘とし，直後の字との密着を保つ．
- 半角の数字と数字に挟まれた `,` だけから成る最長の並びの内，直前の字（入力の論理行で，除く句点を跨いで読む）が `.` でなく，１〜３桁の数字に `,` と丁度３桁の数字の組が１つ以上続く形の物の中の `,` は，規約 12.5 の桁区切で区切子としない．
- 同じ入力の論理行に在る対応した括弧・クォート（本書 8.3.3）の開きと閉じの間が区切子の字と空白だけの時は，其の字を，文を終えず語も区切らない記号の名指しとして，規約 11.1, 12.5 の句点・区切子としない．
- 其れ以外の区切子の字が隙間無く又は空白を挟んで続く最長の列を区切子の連なりとする．句点と全角の字を含まず，前の一区切が半角の字だけで，直後の字（コードスパン等の記法の開きの字は其の字）が ASCII の英数字又は `_` の連なり (`abc:def`, `a?b`) は区切子としない．其れ以外の連なりは区切子とし，連なり毎に規約 12.5 で１つの文字種を選び，規約 12.6 で空白を整える．
- 一区切は文区切の後の各論理行の中で句点除去の後の本文から読み，除いた句点では区切らない．括弧の外側の一区切は内側の範囲の区切子で区切らず，内側の範囲の字を含めない（括弧の字は外側に含める）．
- 区切子の連なりの内，句点除去の後の本文で読点だけから成る物が，文区切の後の同じ論理行の規約 12.5 の同じ範囲（括弧の内側又は外側）で，其の範囲の他の区切子の連なり（上の除外で区切子としない物を含み，内側の範囲の連なりは含まない）を挟まずに２つ以上続く物を読点の並びとする．
	- 並びの各連なりに上の直後の字が ASCII の英数字又は `_` の時の除外を当てる時は，並びの前の連なりで一区切を区切らず，其の字を数えずに判定する．
	- 並びの中で区切子とした連なりが２つ以上の時は，其れ等を規約 12.5 の語を列挙する読点とし，其れ等の全てに１つの文字種を選ぶ．其れ等の何れかの直前の語又は直後の語に全角の字が在れば全角，無ければ半角とする．
	- 語は，其の読点の並びと同じ範囲の中で読み，空白と半角・全角の境で区切り，本書 8.3.4 の表で確定した保持範囲の中では区切らない．同じ論理行に開きと対応する閉じが在る括弧は，開きから閉じ迄を内側の範囲で決めた後の字（区切子は選んだ文字種とし，除く句点は数えない）と共に，空白を挟んでも直前の語と共に１つの語とし，直前に語が無ければ其れだけで１つの語とする．
	- 語を列挙する読点は一区切を区切らず，其の字を一区切の文字種の判定に数えない．
- 文区切は，本書 8.3.4 の表で確定した保持範囲の中の境界と，文末記号・句点と空白だけの区間を論理行の本文とする境界を置かず，其の区間は同じ入力の論理行の中の前の文（無ければ後の文）に含める．境界の直後の空白（スペース・タブ・全角スペース）は境界に含めて除く．
- 次の何れかに当たる２字を，離す２字とする．除く句点は入力の字で，文字種の選択で変わる字は変わった後の字で読む．
	- 奇数個の連続する `\` の最後の字と直後の字で，直後の字が本書 8.3.3 のクォートである物，又は隣り合うと其の形式の記法のエスケープに為る物．
	- 単引用符と英数字で，単引用符の反対側の隣の字（除いた句点の位置では入力の論理行の字，空白整理では空白でない字）も英数字である物．
	- 入力の論理行を其の形式の記法で読んだ本書 8.3.4 の表の保持範囲が，２字の間の字を除くと変わる物．
- 除いた句点（隙間無く又は空白を挟んで続く物は纏めて１つとする）の直前と直後の字が何れも空白でなく，離す２字である時，又は何れも区切子の字でなく直前の字が開きでなく直後の字が閉じでない時は，除いた位置に半角スペース１つを置き，規約 12.6 で整える．
- 空白整理では，直前と直後の字が離す２字である空白を保持する．

### 8.3.3 括弧・クォートの対応と英数字

括弧・クォートの対応，空白整理の括弧類及び英数字は，次の規定に従う．

- 対応は，本書 8.4.1 の項目の記法と其の引数（対象名・型・方向・既定値等）と，本書 8.3.4 の表で保つコード例・トークン・数式の内容及び保持境界を除いた字で取る．
- 対応を取る字は，括弧の `()`, `[]`, `{}`, `（）`, `［］`, `｛｝`, `＜＞`，全角のみの括弧類の `〈〉`, `《》`, `「」`, `『』`, `【】`, `〔〕`, `〖〗`, `〘〙`, `〚〛`，クォートの `"`, `'`, `‘’`, `“”` とし，開記号と閉記号は同じ字の対で対応させる．
- 規約 12.6 の空白整理の括弧類は，規約 12.5 で全角とする字の内の Unicode 15.1.0 の一般カテゴリー Ps, Pe, Pi, Pf の字と，全角の山括弧 `＜＞`（規約 12.5）と全角のクォート `＂`, `＇` を対応の有無に依らず含め，半角の括弧は此の対応で対応した物だけを含め，対応の無い半角の括弧は半角の語とする．
- 半角のクォートは語・括弧類とせず，其の前後の空白は規約 12.6 の条件の内で隣の字に掛かる物と全体の規則で整え，其れ以外は整えない．
- アポストロフィとした単引用符は語の一部とする．
- 括弧・クォートの対応にはネストを反映し，記法に依らず，同じアンカーの同じ側に `LaidOutCode` のコードを挟まずに続く，本書 8.4 のドキュメント（統合・纏めを行う物は其の後の物）同士又は通常コメント同士の列（間の空行と，同じ行に並ぶ行末・文中のコメントを含む）を１つの単位とし，其の本文全体で行を跨いで決める．対応は本書 8.3.2 の行単位のコード例の行を跨がない．
- ドキュメントでは，各ドキュメントの説明（本書 8.4.4 で定める物）と各項目（概要を要素で表す形式では，要素の外の本文をブロックの要素で区切った区間も各１つ，正規化の前の本文から空のコメント行を除いた本文を本書 8.4 の規則で読む物）を其々１つの本文として対応を決める．
- 閉記号は，開いて居る同じ対の開記号の内で最も内側の物と対応し，其の間に在る開記号は対応する閉記号の無い開記号とする．
- 開記号と閉記号が同じ字のクォート (`"`, `'`) は，開いて居る同じ字が在れば其の閉記号とし，無ければ開記号とする．
- 対応する閉記号の無い開記号と対応する開記号の無い閉記号は，囲みを開閉せず閉じともしない．
- 英数字は規約 12.5 の表音文字と其の結合文字，及び一般カテゴリー N の字の内で東アジアの幅が W で ASCII の英数字へ分解しない字を除く数字とし，英数字の間に在る単引用符（`'` と `’`）はアポストロフィとする．
- 其れ以外の単引用符は，開いて居る単引用の閉じを先に照合し，英数字の直後から新しい囲みを開かない．
- 直前に奇数個の連続する `\` が在るクォートも開閉に使わない．
- 「開き」「閉じ」は対応した括弧・クォートの開記号・閉記号と，本書 8.3.4 の表の「ドキュメントの構造・コード例・数式・外部の値」の行で保持する範囲を始める・終える括弧・クォート・バッククォートの字を指し，ブロックコメントの始端・終端とは区別する．

### 8.3.4 対象別の処理

| 対象 | 処理 |
|---|---|
| 句点 | 括弧・クォートの外側では，句点の後ろを文境界とし，句点を除く． |
| 句点としない点 | 本書 8.3.2 の点列の規定で句点としない半角の `.` と，入力の各論理行の本文の先頭の列挙番号（数字の並び，英大文字１字，又は此の２つを `.` で段に繋ぎ数字の並びを含む物）の直後の半角の `.` と，記号の名指し（本書 8.3.2）の字は句点としない． |
| 疑問・感嘆の文末記号 | 括弧・クォートの外側では，疑問符・感嘆符 (`?`, `!`, `？`, `！`) を含み区切子とした連なり（本書 8.3.2）の後ろを文境界とする．記号自体は，行頭の物（本書 8.3.2）を除いて保持する． |
| 括弧・クォート内の例外 | 規約 11.1 の例外として内部では行を分けず，説明文の句点は本表の判定で除く．括弧・クォート自体は保持する．外側は１文１論理行の原則に従い，閉記号だけを理由に新たな文境界を作らない． |
| ドキュメントの構造・コード例・数式・外部の値 | 本書 8.4, 8.5 で扱う入力・出力のドキュメント構造と，コード例・トークン・値の内容及び保持境界を保つ（空のコメント行の除去と，規約 11.1 の１文１論理行の文区切で行頭に出た記法が作る構造と，其の構造で変わる後の行の読みを除く）．説明文には同じ文区切規則を適用する．其れ以外の見出・箇条書・表・引用等の軽量記法は通常の説明文として扱う． |

数字と数量を表す英字の全角・半角は，日付・範囲を含めて変換しない．

空のコメント行は，ドキュメント内の空の論理行を含めて出力しない．例外は，説明の無いドキュメント（新しい物と既存の物の何れも指し，説明の有無は本書 8.3.2 の除去の後の本文で決める）へ概要を記述する為に概要の位置（概要を要素で表す形式では最初の開始・終了の対の概要の要素の内容とする）へ置く１つの空の論理行（採用記法のコメント記号又は継続記号を伴う行で表す）だけとする．

## 8.4 ドキュメントの同期

### 8.4.1 一般

`SignatureExtractor` は名前付関数のインデックスと確認済の構文事実から，名前，仮引数，明示された型，戻値の区分を抽出する．

ドキュメントを本書 5.6 の値で表す言語の定義は，ドキュメントの有無に依らず，本書 8.4 のドキュメントの生成・同期の対象にしない．

`DocCommentSynchronizer` は，規約 11.4 のドキュメント形式と実際のシグネチャを対応付けれる記録を統合・同期する．対象はアンカー・所属と `NotationRules` の採用記法・ドキュメント形式から本書 8.4.4~8.4.8 に従って決め，記法変換後に対象と為る説明も出力・再解析を挟まず同じ同期で取り込む．タグを持たない形式は構造化した説明項目として扱う．

ドキュメントはアンカーに対応するドキュメント形式から，概要・仮引数・戻値・失敗条件等の共通の説明項目へ対応付ける．本書でドキュメントの項目の記法（タグ・コマンド・要素名・属性名，Swift の一覧の語，Markdown の見出）を照合する時は，Doxygen のコマンドでは `\` と `@` の何れの綴りも同じ物とし，Doxygen のコマンド，C# の要素名・属性名と従来の Javadoc・Java の Markdown 形式のタグで大文字・小文字を区別し，其の他で区別しない．

### 8.4.2 項目の同期と新しいドキュメント記録

既存の説明とタグの対応を保ち，シグネチャの仮引数の束縛・順序と戻値の有無に対応する項目を同期する．規約 11.4 の表がタグ（C# の XML の要素を含む）又は Swift の `- Parameter 名前:`, `- Returns:` で仮引数・戻値の項目を表す形式では，対応する項目が無い仮引数の束縛と戻値毎に，説明の無い項目を其の記法で加え（Swift の `- Parameters:` のネストした形ではネストした行も項目として照合する），本書 9.2 で説明の不足として報告する．其の他の形式では項目を加えない．概要を要素で表す形式で開始・終了の対の概要の要素が無い，同期するドキュメントには，統合・纏めの置場を決める際に，説明の無い概要の要素を其のドキュメントの先頭へ加える．シグネチャに対応しない既存の項目は除かない．戻値の区分が未確定なら戻値の項目を加えない．

ドキュメント化対象の定義（本書 8.4.8 の物を除く）へ所属するドキュメントが無ければ，新しいドキュメント記録を作る．新しいドキュメント記録は定義の直前に置き，定義の `DocumentationSite::Rules` を共有し，採用するドキュメント形式に対応する `Notation` と `Format` を設定する（概要を要素で表す形式では概要の要素を持つ）．既存記録の入力記法は変えず，出力記法は本書 8.5.2 で選ぶ．

### 8.4.3 通常コメントへの変更と見出の中の位置

所属を決めた後，統合・纏めの対象を決める前に，説明対象（前置の属性を含む）が `LaidOutCode` の確定済のコード行の途中から始まる独立したドキュメント（本書 8.4.2 の新しいドキュメント記録を含む）は，規約 11.2 の通常の独立コメントへ変え，以降は通常コメントとして扱う．

本書 8.4 では，本書 8.2 の後続境界の置換の前のアンカーが定義の見出の最初のトークンより後の其の見出の中に在る物を，其の定義の見出の中の物とする．置換の前のアンカーが定義の本体の中に在り，置換の後のアンカーが其の定義の見出の中に在る物も，其の定義の見出の中の物とする．見出の中の物の位置は置換の前のアンカーで，見出の外の物の位置は置換の後のアンカーで判定する．

### 8.4.4 定義直前の通常コメント

- ドキュメントを同期する定義（同期の対象が在る定義と，ドキュメント化対象の定義（本書 8.1.2 で決める）の内で定義へ所属するドキュメントの無い物）へ，空行に依らずコード（コメントを除く）を挟まずに続く独立した通常コメントは，同期するドキュメントの説明へ統合する（本体の先頭に在る内側のドキュメントを同期する時は，本書 8.4.4, 8.4.5 の統合を行わない）．
- 同期するドキュメントと定義の間に在る物（本書 8.4.6 で纏める物の間の物を除く）と，定義へ所属するドキュメントの無い定義の直前に在る物を，説明の末尾（纏める物は纏める前の各ドキュメントの説明を繋げた物の末尾）へ原文の順で置く．
- 各ドキュメントの説明は，概要を要素で表す形式以外では，其のドキュメントを正規化の前の本文で１つの単位として本書 8.3 で文区切りした後の論理行の内，概要以外の説明項目・其の形式で新しい項目又は節を始めるタグ（概要・説明の本文を示すタグと，段落を分けずに本文の中に書くインラインのタグ・要素は当たらない）・見出行（Doxygen と本書 8.3 の本文を Markdown で読む形式の，コード例の外の CommonMark の ATX 見出の行）で始まる最初の行より前の論理行と，其の後に在る，概要を示すタグの各行から，概要以外の説明項目・新しい項目又は節を始めるタグ・見出行で始まる次の行の前（無ければ末尾）迄の論理行とし，概要を要素で表す形式（C# の XML）では，其のドキュメントをブロックの要素 (`summary`, `remarks`, `param`, `typeparam`, `returns`, `value`, `exception`, `example`, `seealso`, `permission`, `include`, `inheritdoc`) と，其れ以外の要素を含む要素の外の本文に分け，最初の開始・終了の対の概要の要素（無ければ本書 8.4.2 で先頭へ加える概要の要素）の内容とし，概要の要素を加えないドキュメントで其の要素が無ければ説明は無い．
- 統合する通常コメントの本文（本書 5.3.1 のディレクティブ記法では其の記号を含む）は字を変えずに加え，其の形式の記法と読まれる字も其の儘とする．
- 統合する全ての通常コメント（見出の中の物を含む）を加えた後のドキュメントが其の形式として読めない（本書 8.4.8 で定める）時は，其の定義の統合を行わない．
- 定義の前に在り，同期するドキュメントより前に在る物は元の位置に保つ．

### 8.4.5 見出の中の独立コメント

- 本書 8.4.4 の，ドキュメントを同期する定義の見出（本書第５章の投影で定義の構文単位に含まれるアノテーション・属性・`template` の宣言を含み，本体より前の部分，本体の無い宣言では宣言全体）の中の独立した通常コメントは，見出内の型・値のメンバーに付く物も含め，見出の折返に依らず，本書 8.4.4 の物と同じ置場へ原文の順で統合する．但し，見出の中のドキュメントを同期の対象とする時は，其の物より前に在る通常コメントを統合せず，対象の前に原文の順で置く．
- 見出の中のドキュメント（独立・文中・行末を問わない）の内，宣言の部分又は型・メンバーへ所属する物は元の位置に保ち，定義へ所属する物は本書 8.4.6 に従い，何れにも所属しない物は通常コメントとして扱う．

### 8.4.6 ドキュメントの構造

- 説明・タグ・参照・コード例をドキュメント形式に従って読む．
- 概要を要素で表す形式では，概要の要素の中の要素を項目として読まない．
- 空行だけを挟んで同じ行形式の記法で続く行は，１つのドキュメントとする．
- 概要を要素で表す形式では纏めを行わず，定義へ所属するドキュメントの内，定義の直前迄コード（コメントを除く）を挟まずに続く物の最後の１つ（無ければ見出の中の独立した物の最後の１つ）を同期の対象とし，見出の中の其の他の独立した物を対象の前に原文の順で置く．
- 其の他の形式では，定義へ所属するドキュメントの内，定義の直前迄コード（コメントを除く）を挟まずに続く物の最後の１つ（通常コメントと同じ記法で書く形式では全て）と見出の中の独立した物を，原文の順で１つへ纏めて定義の前の最後の物の位置に置き，同期の対象とする．定義の前に無ければ，見出の中の独立した物の最後の１つを定義の直前に置いて同期の対象とし，見出の中の其の他の独立した物を対象の前に原文の順で置く．
- 纏める物の間で本文の形式が異なり，本書 8.5.2 の記法の変更で１つの形式へ出力出来ない時は，定義の前の最後の物と同じ形式へ出力出来る物だけを纏め，見出の中の其の他の物は纏めた物の前に原文の順で置く．
- １つへ纏める時は，各ドキュメントの説明（本書 8.4.4 で定める各ドキュメントの説明）を原文の順で１つの説明に繋げ，説明以外の部分を原文の順で其の後に並べる．
- 定義の前と見出の中に同期の対象が無ければ，本書 4.2.3 の内側のドキュメント記法で本体の先頭にコードを挟まずに続き本書 8.5.2 の記法の変更で採用形式へ出力出来る物の最後の１つを同期の対象とする．
- 所属，統合・纏めの対象と其の置場（本書 8.4.2 で加える概要の要素を含む）は正規化の前の本文の読みで決め，項目の追加と寄せは，統合・纏めの後のドキュメントを本書 8.3 で正規化した本文を本書 8.4.6 と同じ規則で読んだ結果で決める．
- 纏める物の間に在る通常コメントの内，見出の外の物は纏めた物の前に原文の順で保ち，見出の中の物は本書 8.4.5 に従う．
- 定義へ所属する其の他のドキュメントは記法を保ち，纏め・同期（項目の追加と寄せ）を行わない．位置は，上記で纏めた物又は同期の対象の前に置く物を除き，元の儘とする．

### 8.4.7 タグと失敗条件

| 判定 | 契約 |
|---|---|
| 仮引数のタグ | 対象名・型との対応を取り，本文を構文上の型・束縛として解釈しない．其のドキュメント形式の定義が後続の項目を別のシグネチャの説明とするタグの中の項目は，外側の説明，仮引数との照合及び項目の寄せに含めない． |
| 戻値のタグ | 本書 5.7.1 の確認済の戻値の区分を用いる．明示型の `void` / `Unit` / `never` 等，暗黙の返戻及び非同期・ジェネレーターの呼出結果を区別する． |
| 失敗条件 | 送出例外・エラー値等と発生条件の既存記述を保持する．シグネチャ又は本体の送出構文から失敗を推定しない． |
| ネストの関数 | 別の関数・ラムダ・ジェネレーターの `return` を外側の戻値へ数えない． |

### 8.4.8 同期を止める定義

- エラーを持つ定義と，定義へ所属するドキュメントに元から其の形式として読めない物が在る定義は，自動同期（本書 8.4 の統合・纏め・項目の追加と寄せ）を行わず，其の定義の全てのドキュメントの記法を保つ．
- 構文を確定出来ない本書 5.4 の保護領域を説明対象とするドキュメント記法は，ドキュメントとして認識し，所属する定義はエラーを持つ定義に当たり，所属する定義が無い時も其のドキュメントの記法を保つ．
- 其の形式として読めない時とは，其の形式が記法を読む箇所で，Doxygen の対のコマンド（`\link`, `\code`, `\verbatim`, `\dot`, `\msc`, `\startuml`, `\htmlonly`, `\latexonly`, `\xmlonly`, `\rtfonly`, `\manonly`, `\docbookonly`, `\f$`, `\f(`, `\f[`, `\f{` の何れかで，開始と終了が同じコマンドの物は各開始の後で最初の同じコマンドを其の終了とする）に終了が無い時，C# の XML が整形式でない時（エスケープの無い `<`, `&` と定義の無い参照を含む）と，従来の Javadoc・Java の Markdown 形式・PHPDoc・JSDoc の `{@` にネストした `{`, `}` を数えて対応する `}` が無い時と，囲みの記法だけを持つ形式へ統合する本文を其の囲みへ入れると，囲みが本文の終わりで閉じない時とする．

### 8.4.9 項目の順序

統合と同期は，ドキュメントの説明（本書 8.4.4）を先頭に置き，説明以外の項目を其の後へ次表の種類の順に並べる．次表に無い形式では，規約 11.4 の表が其の形式に挙げる種類の順とする．各種類は其の同義の記法（本書 8.5.2）を含む．

| 形式 | 種類の順 |
|---|---|
| Doxygen | `@attention`, `@tparam`, `@param`, `@return`, `@retval`, `@throws`, `@deprecated`, `@warning`, `@note` |
| C# の XML | `<summary>`, `<remarks>`, `<typeparam>`, `<param>`, `<returns>`, `<value>`, `<exception>` |
| Javadoc | `@deprecated`，型仮引数の `@param`，`@param`，`@return`，`@throws`，`@since`，`@version`，`@author`，`@see`，`@apiNote`，`@implSpec`，`@implNote` |
| PHPDoc | `@deprecated`, `@param`, `@return`, `@throws`, `@see`, `@link`, `@since`, `@version`, `@author`, `@copyright`, `@uses`, `@used-by`, `@template` |
| JSDoc | `@deprecated`, `@template`, `@param`, `@return`, `@throws`, `@since`, `@version`, `@author`, `@see` |

仮引数の項目は，シグネチャに対応する物をシグネチャの順に，対応しない物を其の後に置く．Swift の `- Parameters:` のネストした行は，親の行と共に１つの組として仮引数の項目の位置に置き，組の中にも此の順を当てる．同じ対象の項目が複数在れば，正規化の後に読んだドキュメント（統合・纏めを行う物は其の後の物）の順に並べる．此の順に無い種類の項目は，其れ等の後へ同じ順で置く．此の並替を寄せとする．

## 8.5 記法・配置・深さ

### 8.5.1 一般

`CommentPlacer` は `LaidOutCode` の配置枠とアンカーの所属から，本書 4.2.4 の `CommentPlacementPlan` を構築する．

### 8.5.2 記法と本文の合成

出力記法は用途と `NotationRules` から選び，入力の `Notation` と区別する．

| 用途 | 出力記法と条件 |
|---|---|
| 通常の独立・行末・文中コメント | 規約 11.2 の種別毎の記法を用いる． |
| ドキュメント | 規約 11.4 の採用形式へ揃える（本書 8.4.6, 8.4.8 で記法を保つ物を除く）．同じドキュメントの論理行を１つのドキュメントへ合わせ，説明・タグ・参照・コード例の意味と対象を保つ（規約 11.1, 11.2, 12.6 の適用と本書 8.4 の統合・纏めで，タグ・項目の読み，コード例の内容と Markdown の段落・見出・箇条書・強制改行等の区切が変わる事を除く）． |
| 本書 5.3.1 のディレクティブ記法 | コメントとして出力する時は入力の記号を保つ． |

通常コメントの行形式は，本書 8.3 で正規化した各論理行へ開始記号を付けて本文と後続コードの境界を保つ．通常コメントの記法が，トークン化前の行連結・エスケープ展開，又は出力の位置で別の記法（本書 5.3.1 のディレクティブ記法を含む）と読まれる等で保持出来ない場合は，同じ種別で合法な囲形式を選ぶ．本文の改行の有無だけで入力の囲みを保持せず，全形式に本書 4.2.4 の `CommentBlock` の条件を適用する．成立する形式が無い場合は本書 8.6, 9.1 に従う．

記法の変更では，記号だけでなく本文のドキュメント形式も照合する．Java の Markdown 形式と従来の Javadoc 等，本文の解釈が異なる形式を，開始・終端記号の置換だけで変換しない．同義の記法（本書 8.4 の照合で同じ物と為る綴りの違いと，対象のドキュメント形式の処理系が同じ項目と定め，記法の綴りだけを置き換えて同じ項目と為る別の綴り）は，規約 11.4 の表が其の言語の行に綴りを示す項目では其の綴りへ揃え，其の他の項目では保つ．ドキュメント項目・説明対象・参照・コード例の対応が得れない記法の変更は行わず，未修正の記法・項目は本書 9.2 の検査の対象とする．

選択した記法の開始記号を１つの固定綴として出力し，非空の本文との区切は，入力の半角スペース・全角スペース・タブの有無・個数・混在に依らず半角スペース１つへ正規化する．記号だけの行には，区切空白を出さない．開始・終端記号と本文は別に合成する．入力時の区切条件の識別は本書 5.3.1 に従う．

ドキュメントの囲みは，規約 11.4 の開始・継続・終端の行形式で合成する．通常コメントの囲形式の複数論理行は継続行を `*` で始め，文毎に分けた物と行末の通常コメントの囲形式は論理行毎に閉じる．文中の囲みでは，投影済の意味上の改行条件を保つ．

### 8.5.3 配置

| 種別 | 配置 |
|---|---|
| 独立 | 所属する構文の前又は末尾の独立行へ置く．アンカーが行内へ移った場合も文中コメントにしない． |
| 行末 | アンカーに対応するコードが在る行の行末へ置く． |
| 文中 | アンカーがトークンの物は其の直前へ，構文の物は其の直後へ置く．直後が行の最後に為る場合は，其の構文を終える区切の前へ，区切が無ければ其の構文の直前へ置く．其の位置が本書 8.6 の第１段落の条件を満たさない場合は，アンカーを含む最小の文・宣言（無い場合は所有領域）の内で，原文の順で其のコメントより前に在り，残る括弧（本書 8.2 の括弧）の前・内側・後の別と条件付前処理の枝の内外が変わらず，条件を満たす最も近い行内の位置へ置く． |

同じ行のコード又はコメントに続ける行末コメントの前置区切は，`CommentFormat::LeadingTabCount` が正なら同数の水平タブだけを出し，混在して居た半角・全角スペースを除く．０なら半角スペース１つとする．

文中コメントは，規約 11.8 に従い，同じ行で前後に続くコード及びコメントと半角スペース１つで区切る．空白の追加でトークン・演算子・結合子の読みが変わる境界（本書 5.3.3）と，地の文の間（本書 8.6）には区切を加えない．

### 8.5.4 深さと所属

独立コメントは，本書 8.1.1, 8.2 で確定した後続境界のトークンが在るコード行の直前へ，其の行の深さで置く．境界トークンが消えた場合は対応する後続のコード行の前へ置く．後続のコード行が無い場合は，ファイル又は埋込内容の所有領域の末尾へ，其の最上位の深さで置く．

配置先が複数行リテラル・地の文の内部に為る場合は本書 8.6 に従う．文法が行頭を開始・終端の条件とする記法（本書 4.2.3 の `RubyEmbeddedDocument`）の行だけインデントしない．

### 8.5.5 複数の論理行

行末コメントの複数の論理行（文毎に分けた物を含む）と，宣言の統合等で同じ行へ集まる行末コメントは，其々の記号と記録毎の前置区切を付けて原文の順に行末へ積む（`/* a. b. */` → `// a // b`）．１つの記録から分けた追加の論理行の前置区切は半角スペース１つとする．記号を持たない文を１つの本文へ連結せず，積んだ記号（行形式の開始記号と其の後の半角スペース１つ）は，空白の後に在り，括弧・クォートと本書 8.3 の保持範囲の外に在る物を次の整形でも論理行の区切として読み，其々の前置区切を本書 8.1.1 に従って記録する．行形式を持たない言語は閉じた囲みを並べる．積めない複数行の本文は本書 8.6 に従う．

## 8.6 差込禁止領域と通常コメントの脱落

通常コメントは，種別と本書 8.2 の順を保ち，コードの意味と他の基本契約を守って置ける位置に限って残す．条件を満たす位置が無ければ除く．本書 8.1.2 で認識したドキュメント（本書 8.4 で通常コメントへ変えた物を除く）を含むドキュメント構造及び実行時データには此の脱落許可を適用しない．脱落を許さないコメントを置けない場合は，内部の不変条件違反（本書 9.1, 10.1）とする．

| 状況 | 処理 |
|---|---|
| 行コメントの後の複数行コメント | 行コメントに続けて置くと本文の一部が行コメントの外として読まれるコメントは除く． |
| 文中コメント内の改行 | 自動セミコロン挿入・演算・プリプロセッサーディレクティブを変える位置には置かない． |
| アンカーのトークンが構文正規化で除かれ，本書 8.2 で移る先のトークンも無い行末コメント | 除く． |
| 消滅した内部のアンカー | 構文上対応する行内位置が無い文中コメントは除く． |
| パーサーが特定の挿入形を読めない場合 | パーサーが当該コメントの挿入を別の構文として読む位置には挿入しない． |
| C / C++ の連結したプリプロセッサーディレクティブ | 独立行の種別を保てないコメントや，ディレクティブを途中で終える複数行の文中コメントは除く． |
| PHP / ERB の地の文 | 本文へ差し込まない．地の文の間のコメントは，前置区切を含めて地の文の字を加除せずに其のアンカーの境界へ置く．`?>` と同じ行の其の前へ置くのは，行末コメントに限る． |
| JSX の本文・複数行リテラル | 内容に混入させない．独立コメントは外側の構文の前，行末コメントは其の領域の終わる行末の内，本書 8.6 の第１段落の条件を満たす物へ移す． |

同じ種別の順序を維持出来ない場合も，別種別へ変更して解決しない．脱落は，本書 11.3 の通知で報告する．構文変換で新しく作ったアンカーの不整合は，通常コメントの脱落とせず，内部の不変条件違反（本書 9.1, 10.1）とする．

---

# 第９章 結果の分類と静的解析

## 9.1 結果の分類

| 分類 | 意味 | 返すテキスト |
|---|---|---|
| 完全整形・無変更 | 対象を全て処理し，入力と同じ結果 | 最終テキスト |
| 完全整形・変更有 | 対象を全て処理し，入力と異なる結果（BOM の除去及び非意味的な改行様式の変更を含む） | 最終テキスト |
| 部分整形 | エラー領域又は本書 5.6 の埋込内容を保持し，外側を整形した．子の部分整形も含む． | 最終テキストと保持理由に対応する警告 |
| 見送 | 対応外の対象，入力のエラー，又は本書第１０章で見送と定めたパーサー・リソースの上限に該当する． | 原文と見送理由 |
| 失敗 | パーサーの初期化失敗，リソース不足，内部のエラー，又は内部の不変条件違反 | 原文と失敗理由 |

本書第１０章で見送と定めたパーサー・リソースの上限に該当しない見送を通常の見送とし，通常の見送は原文で確認した条件に基付ける．入力側で保護境界を確定出来ない場合は，本書 5.4 に従って保護領域を外側へ広げ，保護が入力全体に及ぶ場合だけ入力理由の見送とする．見送理由と独立した失敗理由を同時に検出した場合は失敗を優先する．

`FormatResult` はテキスト，分類，警告及び理由を返す．呼出側は文字列の一致だけで成功と判定せず，分類を確認する．個別の規約の自動修正を行わなかった事は，ファイル全体の整形の見送とは区別する．

## 9.2 静的解析

### 9.2.1 一般

入力形式，リソース，書戻等の通知は静的解析と別に行う．

静的解析を無効にした呼出では，静的解析だけが必要とする解析を実行しない．

### 9.2.2 警告の判定と文面

静的解析の警告は，本書 9.2.3 の表に挙げる物とする．ドキュメントの規則（`MissingDocumentation` と `Documentation` で始まる規則）は，ドキュメントを本書 5.6 の値で表す言語を対象にしない（本書 8.4）．

| 区分 | 成立条件 | `<内容>` の文面 |
|---|---|---|
| 違反 | 警告一覧の発報条件を全て確定した対象を報告する．必要な事実が未確定の対象は報告しない． | `Violation: {message}` |
| 要確認 | 警告一覧の候補の形を構文から検出した対象を報告する． | `Review: {message}` |

区分は規則毎に１つとし，警告一覧の通りに出す．要確認は規約違反の確定を要さず，偽陽性を許容する．構文から候補の形を検出出来ない事項は対象にしない．自動修正後に差異が残らない項目は報告しない．警告だけで終了コードを変更せず，見送・失敗した入力には静的解析を行わない．

`{message}` は本書 9.2.3 の表の警告本文を置換した文字列とする．固定部分の綴り・大小・記号は表の通りに出し，区分の表示を省略しない．此の区分と警告本文は本書 9.2 の静的解析に限る．

### 9.2.3 警告一覧

表の規約番号は根拠の参照であり，発報条件は本書 9.2 の共通条件と各行で定める．「位置」は最終テキストの対象の先頭を表す．

| 識別子・検査 | 規約 | 対象・発報条件 | 区分・警告本文 | 位置・件数 |
|---|---|---|---|---|
| `NestingDepth`<br>ネストの深さ | 3.1 | 規約 3.1 の全対象．生成済の構文上の深さが対象の上限を超える連続範囲の最初のコード行を報告する． | 違反<br>`Nesting depth {depth} exceeds the limit of {limit}` | 超え始めた行の最初のコードトークン．連続範囲毎に１件． |
| `AccessOrder`<br>アクセス修飾子の順序 | 5.2 | 規約 5.2 のクラス・列挙のメンバー又はアクセスセクションの順位が後退する場合．暗黙の可視性と複合修飾子を含め，対象別の全順位を使う． | 要確認<br>`Reorder access specifiers as {order}` | 順位が最初に後退する修飾子．暗黙ならメンバーの開始．本体毎に１件． |
| `ExplicitAccess`<br>アクセス修飾子の明記 | 5.2 | C++ の私有メンバーを持つ領域の `private:`，Swift の既定の `internal` が明記されて居ない場合 | 違反<br>`Make {access} explicit` | 当該領域の最初の私有メンバー，又は当該メンバーの開始．明示箇所毎に１件． |
| `MemberOrder`<br>クラスメンバーの宣言順 | 5.2 | 同じ可視性内で，構文から確定した規約 5.2 のメンバーの役割・分類内の順位が後退する場合 | 要確認<br>`Reorder this member according to its role` | 順序に違反するメンバーの開始．同じメンバーの複数の順位違反は１件． |
| `JumpUsage`<br>goto・ラベル付脱出 | 8.6 | 規約 8.6 の `goto`・ラベル付脱出・段数付脱出．同じ関数内の多重ループから外側のループの後又は継続先へ移る物は除く．実際の制御移動を持たないラベルは対象にしない． | 要確認<br>`Replace this jump with structured control flow` | 脱出を行う語．脱出文毎に１件． |
| `ImmediateReturnVariable`<br>即時返戻のローカル変数 | 6.1 | 初期化したローカル束縛を直後の返戻の値とし，構文上の参照が其の返戻だけである形．同じ宣言への参照と構文から確定出来る物に限る． | 要確認<br>`Inline immediately returned variable {name}` | ローカル変数の宣言名．束縛毎に１件． |
| `InferredType`<br>型推論の使用 | 7.1 | 型位置の推論専用の指定を検出する．同じ綴りの名前と，宣言・可変指定の `var` は含めない． | 要確認<br>`Use an explicit type instead of {keyword}` | 推論を指定するトークン．トークン毎に１件． |
| `AnyType`<br>`any` の使用 | 7.1 | TypeScript の型として明記された `any` | 違反<br>`` Replace `any` with `unknown` or a specific type `` | 型の `any`．出現毎に１件． |
| `MissingReturn`<br>関数の明示終端 | 5.4 | 本書 6.6.1 の通常関数で，到達可能性と返戻の必要性が確定し，自動補完後も必要な明示終端が無い場合．空本体・式本体・ジェネレーター等の適用除外を維持する． | 違反<br>`Function is missing an explicit trailing return` | 関数名．名前を持たない対象は定義の開始．定義毎に１件． |
| `UnreachableReturn`<br>関数の明示終端 | 5.4 | 値を返さない通常関数（本書 6.6.1）の，実行経路が終端した後の到達不能な末尾 `return`．到達不能は本書 5.7.1 の到達可能性で判定し，除去後も関数本体と戻値型が対象言語の文法を満たす場合に限る． | 違反<br>`` Remove the unreachable trailing `return` `` | 到達不能な `return`．返戻文毎に１件． |
| `DeclarationType`<br>宣言・仮引数・戻値の型 | 7.1 | 規約 7.1 の対象で，文法上型を明示する宣言形が在り，共有の型指定を含め型の明示が無い宣言 | 要確認<br>`Add an explicit type to this declaration` | 宣言子名．分解等で単一の名前が無ければ束縛の構文の開始．独立して型を記述する箇所毎に１件． |
| `ParameterType`<br>宣言・仮引数・戻値の型 | 7.1 | 規約 7.1 の対象で，文法上型を明示出来る仮引数に，共有の型指定を含め型の明示が無い場合 | 要確認<br>`Add an explicit type to {parameter}` | 仮引数名．分解等で名前が無ければ仮引数の開始．仮引数毎に１件． |
| `ReturnType`<br>宣言・仮引数・戻値の型 | 7.1 | 規約 7.1 の対象で，文法上戻値型を明示する関数形に型の明示が無い場合．Kotlin の `Unit` も含める． | 要確認<br>`Add an explicit return type to this function` | 関数名．無名なら関数構文の開始．定義毎に１件． |
| `MissingDocumentation`<br>ドキュメントの不在 | 11.4 | 本書 8.1.2 のドキュメント化対象の定義に，所属するドキュメントが無い場合．同期の実行有無では免除せず，囲み・項目が存在して説明が空の場合は下記の不足として扱う． | 違反<br>`Function is missing a documentation comment` | 定義名．定義毎に１件． |
| `DocumentationSummary`<br>ドキュメントの不足 | 11.4 | ドキュメント化対象の定義（本書 8.1.2）の同期の対象のドキュメント（本書 8.4.6）に目的・概要の説明が無いか空の場合．タグや囲みだけでは充足としない． | 違反<br>`Documentation is missing a summary` | ドキュメントの開始．ドキュメント毎に１件． |
| `DocumentationParameter`<br>ドキュメントの不足 | 11.4 | 存在する仮引数の説明がドキュメント化対象の定義（本書 8.1.2）の同期の対象のドキュメント（本書 8.4.6）に無いか空の場合．シグネチャの仮引数の束縛・順序・残余指定・分解構造に対応する項目を照合し，型名・属性名・外部名・分解のフィールド名は，仮引数の束縛でない限り対象名にしない． | 違反<br>`Documentation is missing a description for {parameter}` | 対象仮引数名．名前が無ければ仮引数の開始．仮引数毎に１件． |
| `DocumentationReturn`<br>ドキュメントの不足 | 11.4 | 本書 5.7.1 の戻値の区分で値を返すと確定したドキュメント化対象の定義（本書 8.1.2）の同期の対象のドキュメント（本書 8.4.6）に，戻値の説明が無いか空の場合．返戻文の補完対象でない関数も検査する． | 違反<br>`Documentation is missing a return-value description` | 明示された戻値型．無ければ定義名．ドキュメント毎に１件． |
| `DocumentationNotation`<br>ドキュメントの形式 | 11.4 | ドキュメントの役割・説明対象に対応する採用形式の記法・配置・本文形式と最終候補のドキュメントが異なり，未修正の場合．本書 8.5.2 の許可した変換の結果は違反としない． | 違反<br>`Use {form} for this documentation` | ドキュメントの開始．ドキュメント毎に１件． |
| `DocumentationItemForm`<br>ドキュメントの形式 | 11.4 | 説明項目の記法（本書 8.4 の照合の対象）の形式が採用形式と異なり，未修正の場合．同義の記法も採用形式と比べる． | 違反<br>`Use {form} for this documentation item` | 項目の記法の開始（Swift のネストした形ではネストした行）．項目毎に１件． |
| `DocumentationName`<br>ドキュメントの形式 | 11.4 | Go のドキュメントのアンカーと所属から得た宣言名で，ドキュメントの概要が始まって居ない場合 | 違反<br>`Start the documentation with {name}` | ドキュメントの概要の開始．ドキュメント毎に１件． |
| `ConstantMacro`<br>定数マクロ | 2.3 | C / C++ のオブジェクト形式マクロで，置換列が単一の数値リテラルと，其れを包む括弧・単項の正負符号だけで構成される物．入力の前処理条件に識別子として直接現れる名前は除く． | 要確認<br>`Replace this constant macro with a language constant` | マクロ名．定義毎に１件． |
| `UsingNamespace`<br>`using namespace` | 2.2 | C++ の using ディレクティブ | 要確認<br>`` Avoid `using namespace`; qualify names explicitly `` | `using` の開始．ディレクティブ毎に１件． |
| `MissingReturnComment`<br>返戻コメント | 11.7 | 規約 11.7 の `return` の直前に必要な説明が無い場合．case 内及びコメント・幅折返を除く本体の必須コード行が１〜２行の関数は除く． | 違反<br>`` Add the required comment before this `return` `` | `return` の開始．返戻文毎に１件． |
| `ZeroComparison`<br>０比較 | 9.5 | 数値リテラルの０との比較の内，C / C++ / JavaScript / TypeScript / Python の `==` / `!=` と `x > 0` / `0 < x`，PHP の `==` / `!=`，JavaScript / TypeScript の `===` / `!==`，Ruby の `==` を候補とする．等値・不等値比較は左右反転も含める． | 要確認<br>`Use the zero-test form required for this numeric type` | 比較又は判定の演算子．判定毎に１件． |
| `JsxNonzeroCondition`<br>JSX の非０判定 | 9.5 | JSX / TSX の描画式を成す `&&` の左辺に在る `x != 0` / `x !== 0` / `x > 0` と左右反転．比較から其の左辺迄の構文上の経路には，括弧又は `&&` だけを許す． | 要確認<br>`` Use `!!x` for nonzero in JSX condition `` | 比較演算子．比較毎に１件． |
| `BooleanNegation`<br>真偽値の反転 | 9.6 | 同じ単純名への論理否定，又は真を表す真偽値リテラルとの排他的論理和に依る自己代入・複合代入で，規約 9.6 の指定形と異なる形 | 要確認<br>`Use the boolean-negation assignment required for this target` | 代入演算子．再代入毎に１件． |
| `NullishComparison`<br>`null`, `undefined` の比較の縮約 | 9.4 | JavaScript / TypeScript で，同じ単純名と `null` / `undefined` との等値比較を論理和で結ぶグループ，又は不等値比較を論理積で結ぶグループ．両種の比較を含む物を対象とし，比較の左右及び並びの順は問わない． | 要確認<br>`` Combine the `null` and `undefined` checks `` | グループの最初の論理演算子．同じ論理演算子で連なる同じ単純名の対象比較の最長連続範囲毎に１件． |
| `MergeIf`<br>同一本体の if の統合 | 8.2 | 規約 8.2 の連続又は連鎖する条件分岐で，本体のトークンと構造が一致するグループ | 要確認<br>`Merge the conditions of these identical branch bodies` | 対象グループの最初の `if`．最長の統合候補グループ毎に１件． |
| `ComparisonBoundary`<br>比較境界の調整 | 9.4 | 規約 9.4 の `>=` / `<=` で，境界が整数リテラルである形，又は `E >= B + 1` / `E <= B - 1` と其の左右反転 | 要確認<br>`Use a strict inequality with an equivalent adjusted boundary` | 比較演算子．比較毎に１件． |
| `UnitAssignment`<br>`+= 1` / `-= 1` | 9.7 | 規約 9.7 の増減構文を持つ対象で，値が１の数値リテラルを用いた `+=` / `-=` | 要確認<br>`Use the increment or decrement form required for this target` | 複合代入演算子．演算毎に１件． |
| `UnusedPostfix`<br>後置増減の未使用結果 | 9.7 | 規約 9.7 の前置形を持つ対象で，式文又は `for` の更新部に単独の式として置かれた後置の `++` / `--` | 要確認<br>`Use prefix increment or decrement when the old value is unused` | 後置の `++` / `--`．演算毎に１件． |
| `CStyleCast`<br>C 形式のキャスト | 7.4 | C++ の C 形式のキャストの内，変換先の型が組込型のトークンと cv 修飾・ポインター・参照だけで書かれた物 | 違反<br>`Replace the C-style cast with the appropriate C++ cast` | 型を囲む開括弧．キャスト毎に１件． |

### 9.2.4 置換値・位置・順序と検査の細目

`{depth}` と `{limit}` は実測の段数と対象の上限を１０進整数で表す．`{name}` と `{keyword}` は対応する最終構文の名前又はトークンとする．`{access}` は明示すべき `private:` 又は `internal` とする．`{parameter}` は `parameter '名前'` とする．名前の無い仮引数は１始まりのシグネチャ順で `parameter #N` と表す．未確定の型・名前・説明を生成しない．

候補形の `x`, `E`, `B` は式を表すパターン名とする．`JsxNonzeroCondition` の警告本文の `x` も同じとし，警告本文の固定部分へ原文の式を展開しない．

`{order}` は規約 5.2 の対象別の全順位を ` → ` で繋ぐ．Java の修飾子無は `package-private` と表す．`{form}` は次表の固定値から選ぶ．具体的な記法・名前の条件は引用した規約に従い，説明文を置換値として生成しない．採用形式を確定出来ない場合は，此の値を必要とする警告を出さず，確認済の他の指摘だけを返す．

| 警告 | `{form}` の値と対応 |
|---|---|
| `DocumentationNotation` | 規約 11.4 の言語順で `Doxygen block-comment syntax` (C, C++), `XML block-comment syntax` (C#), `Javadoc block-comment syntax` (Java), `Go declaration documentation`, `outer Rust block documentation`, `inner Rust block documentation`, `KDoc block-comment syntax`, `Swift block documentation`, `PHPDoc block-comment syntax`, `JSDoc block-comment syntax` (JavaScript, TypeScript), `YARD line documentation` |
| `DocumentationItemForm` | 規約 11.4 の採用形式に対応する `@tparam`, `@template`, `@param`, `@return`, `@throws`, `@property`, `@raise`, `<summary>`, `<typeparam>`, `<param>`, `<returns>`, `<exception>`, `# Arguments`, `# Returns`, `# Errors`, `# Panics`, `- Parameter 名前:`, `- Returns:`, `- Throws:`．`名前` は当該仮引数名とする．Go の本文は `prose` とする． |

置換値の制御文字等は本書 11.3 に従って安全に表示し，警告本文を１物理行にする．

表示する行・列は１始まりとし，列は行頭からの UTF-8 のバイト数に１を加える．埋込コードの位置は親の最終テキストへ対応付ける．

ネスト検査は行幅其の物を参照しない．行分割で生じた継続行の深さは最終配置として数え，１行に畳んだ本体には存在しない行の深さを加えない．複数行リテラルやコメントの本文を構文上のインデントとして数えない．

同じファイルの警告は，最終テキストの行，列，警告一覧の行順，同じ位置・識別子内の対象の最終構文順と置換値の順に並べる．置換値は表記前の値をフィールドの記載順で比較し，文字列は Unicode のコードポイント順，整数は数値順とする．ファイル間は本書 10.3 の収集順に従う．同じ識別子・区分・対象・置換値の重複だけを１件にし，同じ警告本文でも別の対象は残す．

採用形式との差異が有るドキュメントも，本文構造として取得した項目を不足検査の対象とする．

同じ対象では，`InferredType` / `AnyType` を報告する時は，型の不在（`DeclarationType`, `ParameterType`, `ReturnType`）を報告しない．同じ０比較では，`JsxNonzeroCondition`, `ZeroComparison` の順に条件を評価し，最初に条件が成立した警告だけを返す．独立した不足又は別の演算の指摘は省かない．

---

# 第１０章 リソース管理と並列実行

## 10.1 入出力と解析の上限

上限は実行環境の制約として扱い，スタイル選択の代用にしない．

| 項目 | 上限・契約 | 通知 |
|---|---|---|
| １件の入力 | 16 MiB 以下．超過は見送． | `input exceeds size limit` |
| １件の出力 | 16 MiB 以下．超過は見送． | `output exceeds size limit` |
| 解析１回の期限 | ５秒に入力１バイト毎の１マイクロ秒を加える．超過は見送． | `parsing exceeds the time limit` |
| パーサーの初期化 | 文法と実行時ライブラリーの不整合等で木を取得出来ない場合は失敗 | `Error: formatting could not be completed (parser initialisation failed), left unchanged: <path>` |
| メモリー・実行リソースの不足 | 失敗．原文を保持する． | `Error: formatting could not be completed (out of memory or execution resources), left unchanged: <path>` |
| 内部のエラー又は内部の不変条件違反 | 失敗．候補を返さず原文を保持する． | `Error: formatter defect, left unchanged: <path>: <reason>` |

受理前の入力サイズと実時間の解析期限はリソース上の外部契約であり，原文の空白量又は環境負荷で成否が変わり得る．意味を持たない空白の破棄（本書 2.1）は，此れ等の上限内で正常に完了する対象の中核表現と出力に就いて保証する．

出力の長さは断片を確定する際に積算し，上限との照合に共有する．解析期限は１回の解析毎に適用し，整形全体の経過時間には適用しない．

## 10.2 処理量

次表の各工程は其の入力を１度走査し，処理量は入力の大きさに比例する．投影直後のノード数を `V`，トークンの葉及び逐語領域の UTF-8 バイト数の総和を `B`，中間表現の要素数を `A`，コメント記録（入力の物と本書 8.4 で作る物）の数を `C`，入力と出力のコメント本文のバイト数の和を `Bc`，出力のバイト数を `M` とする．通常コメントの個数・本文と原文の意味を持たない空白は，`V`, `B`, `A` を変えない．

| 工程 | 処理量が比例する量 |
|---|---|
| 投影 | 構文木のノード数と原文のバイト数 |
| 構文正規化 | `V`（各規則は各対象を１度評価し，規則の数は固定） |
| 中間表現の構築 | `V + B` |
| 行分割 | `A`（行幅が正の場合は `B` の計数を加える） |
| コード配置 | `A + M` |
| ドキュメントの同期・本文の正規化・コメントの配置 | `C + Bc` |
| 出力の終端 | `M` |
| 静的解析 | `V + C` |

深い構文は明示したスタックで辿り，構造の段数に上限を設けない．名前の解決の照会は最悪時に定数時間とし，各ノード・要素・記録の作業領域の確保と解放は呼出毎に定数回とする．予約・積算にはオーバーフロー検査を行う．

未確定の依存又は必須条件違反は内部の不変条件違反（本書 9.1, 10.1）とし，規則・決定単位の追加の適用や通常の見送で隠さない．

## 10.3 並列化と決定性

本書 11.2 で重複を除いた正規化済のパスを，表示用の変換前のバイト列（POSIX ではパスのバイト列，Windows では UTF-8 へ変換した物）の辞書順に並べる．此の順を収集順とし，入力サイズが同じファイルを割り当てる順と，ファイル毎の差分・診断を出力する順に用いる．

ファイル単位で，大きな入力から割り当てる．１件で受理上限を超える入力は，本書 10.1 の分類で終了し，待機列へ入れない．作業スレッドを無制限に増やさない．

同じファイルの内部を並列化する場合は，読取専用の部分木，又は互いに独立した変換計画を単位にする．共有する事実は分岐前に用意するか生成を１つの所有者へ集約し，ノード毎の課題生成・ロック・重複計算を避ける．共有するノード表・コメントの列を無同期に変更しない．宣言の統合，前後の文への依存，アンカーの移譲及び最終警告順は，決定的な順で合成する．

文法定義と変更不能な規則表だけを呼出間で共有し，読取専用の結果を得る為の遅延初期化にも競合を作らない．

---

# 第１１章 外部契約

## 11.1 呼出とコマンドライン

```text
shavefmt [OPTIONS] <FILE|DIR>...
shavefmt --stdin --lang ID [OPTIONS]
```

| 指定 | 契約 |
|---|---|
| `-w`, `--write` | 変更をファイルへ書き戻す．既定では書き戻さない． |
| `-c`, `--check` | 検査だけを行い，要修正のファイルが在る場合は終了コード `1` を返す． |
| `--diff` | 差分を統一差分の形式で標準出力へ表示する．見出は `--- a/<path>` と `+++ b/<path>` とし，各領域は `@@ -l,n +l,n @@` の行で始めて前後３行の文脈を含める．末尾に改行の無い側は `\ No newline at end of file` の行で示す． |
| `-l`, `--lang ID` | 標準入力又は明示したファイルの言語を本書 3.1 の言語 ID で指定する．言語 ID と，本書 3.1 の表の拡張子から先頭の `.` を除いた綴りを，大小を問わず受ける． |
| `-m`, `--chars N` | 非負整数の行幅を指定する．既定は `128`，`0` は幅無制限． |
| `--stdin` | 標準入力を読み，結果を標準出力へ書く．`--lang` を必須とする． |
| `--no-lint` | 本書 9.2 の静的解析を省略する． |
| `--fail-on-skip` | 見送と，リンクを経る為に辿らない明示パスを失敗として数える． |
| `-h`, `--help` | 使用法を表示する． |
| `-v`, `--version` | バージョンを表示する． |
| `--` | 以後を全てパスとして扱う． |

`--check` と `--write` の併用，及び `--stdin` と `--check` / `--write` / `--diff` 又はパスの併用は，終了コード `2` の使用法の誤りとする．ディレクトリーに指定した `--lang` は無視し，其の旨を通知する．

`--chars` / `--lang` は引数を空白で区切る形式とする．`--chars=128` の形式，負値，非数値，欠落した引数は使用法の誤りとする．既知のファイル名の関連付又は拡張子との食違は拒否する．

標準入力が入力上限を超えた場合は，既に読んだ分と残りを其の儘標準出力へコピーする．

## 11.2 パスの収集と安全な書戻

ディレクトリーは再帰走査する．走査中に出会った次の名前は除外する．利用者が直接指定したパスの名前には此の除外を適用しない．

| 区分 | 除外する名前 |
|---|---|
| 全階層のディレクトリー | 点で始まる全ての名前，`Carthage`，`Pods`，`bower_components`，`node_modules`，`vendor`，`venv` |
| 指定したディレクトリーの直下のディレクトリー | `build`, `dist`, `obj`, `out`, `target` |
| ファイル | `*.lock`, `*.min.css`, `*.min.js`, `package-lock.json` |

ディレクトリー名は大小を問わず照合する．指定したディレクトリーの直下のディレクトリーの名前は，其の位置に在る物だけを除外し，より深い階層の同じ名前はソースのディレクトリーとして走査する．除外件数はディレクトリー又は対応言語のファイルを数え，`N path(s) excluded by name` と通知する．

パスの何れかの成分がシンボリックリンクである対象は辿らない．ファイルを開く時にも全成分でリンクを辿らず，収集から読込・書戻迄の差替を検出する．辿らなかった対応対象は `N symbolic link(s) not followed` と通知する．

元の各パスでリンクの非追跡を確認した後，同じ正規化済の絶対パスは，整形・書戻・通知・集計の対象として１件に纏める．`.` / `..`，相対・絶対パス及びディレクトリー走査との重複を除き，大小文字等の同一視は対象のファイルシステムに従う．正規化でリンクを経る成分を隠さず，ハードリンクの別名は別のパスとして扱う．重複除去に依って本書 3.2, 11.1 の明示ファイルへの言語指定を失わせない．纏めたパスの表示には，明示引数の順で最初に得た元のパスの綴りを用いる．

書戻には対応する読込成功を必須とする．同じ親ディレクトリーの一時ファイルを同期し，所有者・権限・ACL・拡張属性を保持する．POSIX では対象と一時ファイルの名前のアトミックな交換と交換後の実体の照合を行い，Windows では付帯ストリームを保持して置換する．

外部の変更と競合した場合は，対象名と退避名（置換で古い内容を移した名前）が交換直後の実体を指す場合だけ元へ戻す．置換の後に外部の変更が対象名・退避名・一時ファイルの名前の何れかに就いて，指す実体を変え，又は名前を出現・消失させた場合（再競合）は，別の編集を上書きせず，古い内容と別の編集の内で対象名の外に在る物を残し，其の名前を `[notice]` で通知する．本節で保持する属性を保持して置換出来ない対象は書き戻さない．競合と此の対象は書込の失敗とする．ハードリンクの実体共有が切れる場合は，其の他の名前が古い内容を保持する事を通知する．

## 11.3 終了コードと通知

| 終了コード | 条件 |
|---|---|
| 0 | 整形成功，`--fail-on-skip` を指定しない時の見送，書込又は通常実行で対応対象が無い場合 |
| 1 | `--check` の要修正又は対応対象無，パス不在，明示した対応外のファイル，読書き失敗，本書 9.1 の失敗，取消（POSIX では終了コードの代わりに受けた信号で処理を終える），`--fail-on-skip` の対象 |
| 2 | 未知の指定，値の欠落・不正，排他指定の衝突，`--lang` とファイル名の関連付又は拡張子の食違等の使用法の誤り |

通常の見送の理由は次のテキストとする．入力のエラーとパーサーの未対応は，付加する診断で識別出来る様にする．

| 理由 | 対象 |
|---|---|
| `unsupported encoding` | 本書 5.1.1 で受理しない UTF-16, UTF-32 の BOM を持つ入力，本書 5.1.2 のエンコーディング宣言で受理しない値又は其のエンコーディングとして不正なバイト列，及び本書 5.1.2 で見送る BOM と異なるエンコーディングの宣言と後の `meta` 要素の宣言 |
| `leading U+FEFF text cannot be preserved without a BOM` | 本書 5.1.1 で見送る，先頭の BOM の直後に内容としての U+FEFF が続く入力 |
| `parser could not read the source` | パーサーが構文木を返さない入力，又は本書 5.4 の保護領域が入力全体に及ぶ入力 |

パーサー・リソースの上限に依る見送の理由は，本書 10.1 が定めるテキストを用いる．

診断は標準エラーへ出す．静的解析と部分整形・埋込の警告は `[warn] file:line:col: <内容>`，見送は `[skip] file: <理由>` とする．入力形式・対処は別行の `[notice] file: <内容>` とし，位置が有れば `file:line:col`，対象パスが無ければパス部を省く．静的解析の区分・本文・置換値は本書 9.2 に従う．

検査の要約は `Formatting check: N unchanged, N would change, N partial, N skipped (not checked), N failed, N warning(s)` とする．警告件数は表示した `[warn]` の件数とする．名指したパスの不在・対応外で使えなかった物が在る場合は，其の件数を `, N named path(s) could not be used` として検査の要約の末尾に付ける．

解析の付加診断は，入力のエラー又はパーサーの未対応に依る見送と，保護領域を保持した部分整形の警告に１つずつ付け，次の２つのテキストの何れかとする．対象言語・方言の文法への違反を，パーサーのエラー領域の存在以外の事実で確定した場合は前者，其れ以外の識別出来ない構文は後者を使う．

```text
[notice] file:line:col: input syntax error; correct the input syntax before retrying
[notice] file:line:col: parser recognition failed; verify the source syntax
```

見送・失敗の診断は返す原文，成功した出力の診断は最終テキストを基準とする．付加診断も，付加する先の診断と同じ基準を用いる．埋込コードの静的解析は対象トークンへ，領域全体の未整形・部分整形の通知は所有領域を内容に持つ要素へ対応付ける．行・列の計数は本書 9.2.4 に従い，原文へ対応付けれない候補位置又は取得して居ない位置を表示しない．

入力・出力上の通知は，次表のテキストを用いる．

| 通知のテキスト | 対象・区分 |
|---|---|
| `[notice] file: Input has a UTF-16 or UTF-32 BOM; successful output is UTF-8 without a BOM` | 本書 5.1.1 で UTF-16, UTF-32 の BOM に依りデコードする C# の入力 |
| `[notice] file: Input has a UTF-8 BOM; successful output omits it` | 本書 5.1.1 で除く UTF-8 の BOM を持つ入力 |
| `[notice] file: Input uses CRLF line endings; generated output uses LF` | 改行が CRLF である入力 |
| `[notice] file: File uses CR-only line endings; they become LF` | 改行が CR だけである入力 |
| `[notice] file: File mixes CRLF and LF line endings; they become LF outside literals` | CRLF と LF が混在する入力 |
| `[notice] file: Unicode line separators outside literals become LF` | リテラルの外に Unicode の行区切を持つ入力（本書 5.1.1） |
| `[notice] file: --lang is ignored for directories; each file uses its name, extension, or first line` | ディレクトリーへの `--lang` の指定（本書 11.1） |
| `[notice] file: hard link was broken; the other names keep the old content` | 書戻でハードリンクの実体共有が切れた対象（本書 11.2） |
| `[warn] file:line:col: Parser could not read part of the source; formatting is partial` | 保護領域を保持した部分整形（本書 5.4, 9.1） |
| `Error reading: <path>: <reason>` | 読込の失敗 |
| `Error writing: <path>: <reason>` | 書込の失敗（本書 11.2） |
| `[warn] file:line:col: Embedded code was left as is: <reason>` | 本書 5.6 で逐語保持した埋込内容．`<reason>` は未対応時の固定理由，又は子の見送理由とする． |
| `[warn] file:line:col: Embedded code: Parser could not read part of the source; formatting is partial` | 子自身の保護領域に依る部分整形．孫以下の保持理由は，元の警告を座標変換して引き継ぐ． |
| `[notice] file: comment dropped (<reason>): <N> bytes` | 通常コメントの脱落（本書 8.6） |
| `[notice] file: the write conflicted with a concurrent change and the old content was not restored; <name> keeps the old content; move <name> to the file if the file is missing; otherwise compare them and keep the right content` | 本書 11.2 の再競合で，古い内容を対象名の外の `<name>` に残した場合 |
| `[notice] file: the write conflicted with a concurrent change; <name> keeps the concurrent change; move <name> to the file if the file is missing; otherwise compare them and keep the right content` | 本書 11.2 の再競合で，別の編集を対象名の外の `<name>` に残した場合 |
| `Error: --lang unsupported language ID '<ID>'` | 未知の言語指定 |
| `Error: unsupported file type: <path>` | 明示した対応外のファイル |

`<reason>`, `<ID>`, `<N>` は実際の理由・指定値・バイト数とし，`<path>` は対象パス，`<name>` は残した物のパスとする．処理系の理由の無い書込の失敗の `<reason>` は `the file changed on disk or could not be verified` とする．次の対処は対応する失敗に限り，其の失敗の通知毎に `[notice]` として１度表示する．

| 失敗 | 対処の固定本文 |
|---|---|
| 読込 | `verify read access and retry after concurrent changes stop` |
| 書込 | `verify write access, free space, and concurrent changes before retrying` |
| 未知の言語指定 | `run --help for the list` |
| 対応外のファイル形式 | `use --lang ID to format it anyway` |
| `--lang` とファイル名の関連付又は拡張子の食違 | `omit --lang for files with a known name or extension` |

表示用のパス・診断文では，制御文字，不可視の制御符号及び不正な UTF-8 を安全な表示へ置換する．日本語を含む通常の文字は保持する．差分本文では水平タブと異体字セレクターを残し，双方向の制御文字・零幅空白・TAG 文字等は安全に表示する．此の表示用の変換を，保存する本文や標準入力の整形結果へ適用しない．

## 11.4 拡張機能

VS Code 拡張機能は，子プロセスへ `HOME`, `LANG`, `LC_ALL`, `LC_CTYPE`, `SYSTEMROOT`, `TEMP`, `TMP`, `TMPDIR`, `USERPROFILE`, `WINDIR` だけを渡す．整形結果を適用してから診断を配置する．

## 11.5 配布物

`v` で始まるタグ毎の GitHub Release には，次の配布物だけを添付する．`<version>` は `vscode-extension/package.json` のバージョンとし，タグ名から `v` を除いた値と一致させる．

| 配布物 | 対象の環境 | 内容 |
|---|---|---|
| `shavefmt-<target>-<version>.vsix` | `darwin-arm64`, `darwin-x64`, `linux-arm64`, `linux-x64`, `win32-arm64`, `win32-x64` | 対象の環境の実行ファイルを含む VS Code 拡張機能．`win32-arm64` には `win32-x64` の実行ファイルを含める． |
| `shavefmt-<target>.tar.gz` | `darwin-arm64`, `darwin-x64`, `linux-arm64`, `linux-x64` | 実行ファイル `shavefmt`，`LICENSE`，`THIRD_PARTY_NOTICES`．所有者を root とし，権限は実行ファイルを `0755`，其の他を `0644` とする． |
| `shavefmt-win32-x64.zip` | `win32-x64` | 実行ファイル `shavefmt.exe`，`LICENSE`，`THIRD_PARTY_NOTICES` |
| `apply-standards.zip` | 環境に依らない | 規約準拠のエージェントのスキル（`SKILL.md`，スクリプト，規約のコピーと本書から作る規則の表，`LICENSE`） |
| `SHA256SUMS` | 環境に依らない | 添付する他の全ての配布物の SHA-256 の値とファイル名（`sha256sum` の形式） |

実行ファイルを含む配布物には，其の実行ファイルの環境で受入テスト（本書第１２章）を通った物だけを包む．検査に失敗した環境の配布物は添付せず，他の環境の配布物を添付した後に，欠けた環境を失敗として知らせる．同じ環境の配布物は重複して添付しない．

## 11.6 動作環境

| 対象 | 要件 |
|---|---|
| macOS の実行ファイル | macOS 14.0 以降で動作する． |
| Linux の実行ファイル | glibc 2.28 以降で動作する． |
| Windows の実行ファイル | x64 で動作する．Arm では OS の x64 エミュレーションで実行する． |
| VS Code 拡張機能 | VS Code 1.100.0 以降の，信頼済のワークスペースで動作する． |

---

# 第１２章 受入テスト

## 12.1 不変条件の検査

意味保存の比較では，言語・方言・意味を持つ境界・保護領域を揃える．コメントからの独立では投影後のソース構文と設定を揃え，コメントを変異させる．意味を変えるトークン境界を意味を持たない空白の変異へ含めない．

| 性質 | 合格条件 | 検査資産の参照 |
|---|---|---|
| 期待結果 | 規定した出力と一致する． | `tools/golden_test.sh` |
| 構文形の網羅 | 各対象言語の文法の全ての名前付ノード種別と，整形規則が区別する子の役割・並びを含む入力を期待結果のテストケースに持ち，期待結果・冪等性・意味の保存を確かめる． | `tools/verify_syntax_coverage.py` |
| 冪等性 | 完全・部分整形の何方も再適用で変わらない． | `tools/golden_test.sh`, `tools/verify_generated_idempotence.py` |
| 行幅に依らない冪等性 | 何れの行幅でも再適用で変わらない． | `tools/verify_case_variants.py` |
| 意味を持たない空白の破棄 | 意味を持たない空白・改行・空行の変異後もコードの出力が一致する． | `tools/verify_space_random_ast.py` |
| 宣言の統合 | 本書 6.7 の条件を満たす最長の連続宣言が１つのグループと為る．併記可能な型の違い，変数の用途・使用箇所又は原文の区切方だけで分離されない． | `tools/golden_test.sh`, `tools/verify_generated_idempotence.py` |
| コメントからの独立 | コメントの有無・内容・記法・位置を変えても中核の `SyntaxModel`, `FormatIR`, `BrokenIR`, `LaidOutCode` が一致する． | `tools/verify_comment_separation.py` |
| 空行の不変性 | コメント復元後も空行の有無・数・構文境界との対応が一致する． | `tools/verify_comment_separation.py` |
| コメントの深さ | 各行幅で本書 8.5.4 の後続コード行又は所有領域の終端に対応する深さを持ち，記法の行頭条件も満たす． | `tools/verify_case_variants.py` |
| ドキュメントの形式 | ドキュメントの認識・出力記法・未修正の差異の報告が本書 8.1, 8.5, 9.2 と一致し，再適用でも変わらない． | `tools/golden_test.sh`, `tools/verify_generated_idempotence.py` |
| 静的解析の警告 | 本書 9.2 の全識別子で，発報・除外・区分・警告本文の固定部分・置換値・位置・件数・順序が仕様と一致する．自動修正済・見送・失敗・無効化の対象を誤って報告しない． | `tools/VerifySyntaxModel.cpp` の警告位置・固定名・競合順のテストケース，`tools/golden_test.sh` と `.warn` の期待警告の照合 |
| コメントの文区切 | 規約 11.1 の１文１論理行の原則と，括弧・クォート内の非分割の例外を満たす．句点・コード・値・記法は本書 8.3 に従って処理し，再適用しても結果が変わらない． | `tools/golden_test.sh`, `tools/verify_generated_idempotence.py` |
| 期待結果と条文 | 期待結果自体が規約と本書に適う．処理系の構文検査を通る入力では，期待結果も其の検査を通る． | `tools/verify_golden_spec.py`, `tools/verify_golden_syntax.py` |
| 依存境界 | 本書 4.1 で公開しない物を直接・間接に取得出来ず，コメント配置計画と出力経路が本書 4.2.4 の変更制限を満たす． | `tools/verify_design_invariants.py` |
| 共通アルゴリズム | 本書 4.2.1 の `SyntaxKind` の分方を満たし，同じ役割・制約・生成形式では規則と選択の結果が一致する． | `tools/VerifySyntaxModel.cpp` の個別規則・投影のテストケース，`tools/VerifyLineBreakingReuse.cpp` の共通の行分割・完全な選択状態の比較 |
| 処理量 | 本書 10.2 の各工程で，ノード・要素・記録・バイトの訪問数が其の工程の入力の大きさの定数倍に収まる．入力規模・ネスト・宣言数・埋込深さ・コメント数を増やして訪問数が比例する事を確かめる．無関係な定義の追加で処理量を増やさず，失敗・見送・検査省略を高速化の達成に数えない． | `tools/VerifySyntaxModel.cpp` の構造・正規化・静的解析の規模拡大テストケース，`tools/VerifyLineBreakingReuse.cpp` の訪問数 |
| 意味の保存 | 本書第６章・第７章の許可した変換・選択表現と，値・演算・副作用・保護対象の保存を照合する． | `tools/verify_semantic_preservation.py` |
| ノード名の対応 | ノード名をパーサーの識別子へ対応付ける際（本書 5.3.1），名前付ノードと同じ名前を持つ無名のトークンを取り違えない． | `tools/verify_node_type_names.py` |
| 正常な入力の整形 | 正常な入力を，本書 5.1, 5.4, 9.1 が見送と定める場合を除き，見送・失敗せずに整形する（本書 2.5）． | `tools/verify_local_corpus.py` |
| 拡張機能 | VS Code 拡張機能が CLI と同じファイルを同じ言語・方言で読み（本書 3.2），整形結果を適用してから診断を配置する（本書 11.4）． | `tools/VerifyExtension.cjs` |
| 配布環境 | 配布する各環境の実行ファイルが，其の環境で全対象言語の入力を整形し，失敗時の契約（本書 2.5）を満たす（本書 11.5）． | `tools/verify_runtime.py`, `tools/golden_test.sh` |

検査資産の実装範囲を，本節の合格条件の免除に用いない．実行手順は [README](../README.md#tests) に従う．

行分割の選択状態を比べる検査では，正規化した構文，選択状態，アンカーの対応，最終出力・警告・分類を照合する．共有規則のエラーも検出する為，独立した期待結果・意味の異なる反例・投影の欠落テストケースを併用する．テストの成功を全入力の証明としない．訪問数の収集はテスト用の観測に限る．

コメントからの独立は，出力文字列から `//` 等を単純に削る方法で検査しない．中核の `SyntaxModel`, `FormatIR`, `BrokenIR`, `LaidOutCode`，及び直接書き出したコード断片を比較する．空行は前後の構文境界との対応で照合し，比較の為に空行を削除・再正規化しない．リテラル，ドキュメントのノード，コメントの改行に由来する文境界を消さない．

行幅だけを変えた比較では，`SyntaxNormalizer` の結果と `FormatIR` が一致し，`LineBreaker` 以降だけが異なる事を合格条件とする．`NodeId` の数値自体が異なる比較では，構文上の対応を取ってから比べる．

## 12.2 境界のテストケース

| 分類 | 必須のテストケース |
|---|---|
| 行幅 | 上限の直前・一致・直後，`0` の無制限，非 ASCII のトークン，分割不能な値 |
| 本体の配置 | 規約 3.2 の宣言本体と規約 8.1, 8.4, 8.7 の波括弧付制御本体（非空なら単一文でも展開），CSS / SCSS の全宣言の `;`，幅内・幅超過・`0` での必須改行，式本体・列挙子・値の並びとの区別，ドキュメント化対象の定義と前置属性の行頭配置，空本体の保持，必須展開を含むグループがコメントの有無に依らず展開される事 |
| 条件付表現 | 単一文本体の波括弧，Go の末尾カンマ，宣言の分割，Python の継続括弧 |
| 構文の結合 | 所属が曖昧な `else`，前置・後置の記号，`new` と呼出，型と比較，マクロ，Ruby のローカル変数認識 |
| 通常コメント | 先行・末尾・内部のアンカー，畳んだ枝，宣言の統合，import 並替，複数コメントの順序 |
| 空行の判定 | 同じ構造種別と異なる構造種別，同じ `SyntaxKind` に投影する異なる構造種別，子の型だけが異なる宣言，プリプロセッサーディレクティブ，属性付の構文単位，一方又は両方が複数行の隣接宣言，構文変換・宣言分割後の比較値，アクセス修飾子の前後とクラス本体の開始直後のアクセス修飾子，ファイルの先頭と末尾，同じ設定での再整形の一致 |
| 独立コメントの後続境界 | 原文のインデントだけが異なる入力，閉記号・後続節・インデントに依る閉じ，境界の同行化・除去，空本体，末尾・コメントだけの領域，埋込内容の所有領域の深さ，トークンとノードの移譲，別の宣言のドキュメントへの誤取込防止，ドキュメントの非脱落，同じ設定での再整形の一致 |
| コメントの文区切 | １文１論理行の原則と括弧・クォート内の例外，日本語・英文・混在文，独立・行末・文中・ドキュメント化の各形式，疑問符・感嘆符・句点での分割（語の形に依らない），半角・全角の文末記号，句点としない点（点列の規定，列挙番号）と残した点の直後の密着，点列と連なりに句点として入る点，文末記号・句点と空白だけの区間の置場と境界の直後の空白，括弧・クォートの対応（本書 8.3.3 の各規定），アポストロフィとクォートの区別，除いた句点の位置の空白，区切子の連なり（区切子としない連なり・桁区切・記号の名指し・文境界を跨がない判定・記法の開きの字），語を列挙する読点（括弧を含む語・内側と外側の範囲）と文区切の後の一区切の文字種，空白整理の括弧類・保持範囲の境界（対応の無い半角の括弧・半角のクォートに接する空白），行頭の区切子の除去（ドキュメントの項目の記法の後・説明だけが空に為る項目・空白を挟む列・除くとタグが行頭に出る位置・保持範囲の中の字・句点としない点），保持範囲の中に境界を置かない文区切と文区切で行頭に出る記法，前から順の処理，文字参照と CDATA，説明の無いドキュメントの概要の空の論理行，再適用時の一致，コード・空行の不変性 |
| 行末コメントの前置区切 | タブ無の区切（空白無を含む）の半角スペース１つへの統一，タブ１個・複数個の個数保持，タブの前・間・後に混在する半角・全角スペースの除去，文中コメント・独立コメント・開始記号後の区切への非適用，アンカーの移譲・宣言の統合・折返後の保持，同行へ積む複数記録と１記録の文分割，再入力時の記録，脱落後の区切空白の不出力，コード・空行・幅計数の不変性，再整形の一致 |
| コメント記法 | 本書 4.2.3 の全値と対象言語・用途，本書 8.5.4 の行頭条件と行形式への変換後の深さ，概要の空の論理行の記号付出力，`Notation` と `Text` の分離（本書 5.3.1 のディレクティブ記法・ドキュメント記法に一致しない名前・似た接頭部を含む），記号内部の密着，記号と本文の区切の空白の統一と補完，本文無の末尾空白，境界を定める事実の無いコメントの保護領域，入力分類の保持，トークン化前の行連結・エスケープ展開と改行の区別，正規化後の途中終端・次行連結の回避と記法選択 |
| ドキュメントの形式 | 規約 11.4 の全採用形式，所属（ローカル型・値メンバー・宣言の部分・ファイル・モジュール），見出の中のドキュメント，同期の対象の選択と纏め，説明の並び，仮引数・戻値の項目を加える条件と寄せる位置，別のシグネチャの説明とするタグ，同期しないドキュメントの記法の保持，平坦・展開と配置移動に依らない認識，記法の取得と照合（綴り・大文字・小文字），ドキュメントと通常の文の説明の区別，同じ囲みで異なる形式，新しい記録を作る条件，C# の XML の概要の要素の統合，従来の Javadoc と Java の Markdown 形式の区別，Rust の内側・外側のドキュメント，Swift の仮引数・戻値，記法の同義関係と綴りを保つ項目，コード例中の囲終端，重複防止，出力記法，未修正の差異の報告 |
| ドキュメントの戻値 | 明示・推論された型，暗黙の返戻，値付の `return` が無い非同期・ジェネレーター，返戻文補完の対象外の定義，値を返さない事の確定と未確定の区別，未確定時の既存説明の保持 |
| ドキュメントの対象と保持 | Java の Markdown のコード例の中のタグ状文字列・句点の保持，Swift の説明項目と一般の箇条書の区別，Python のドキュメントの有無に依らない生成・同期・ドキュメント警告の非適用とドキュメンテーション文字列の値・位置の保持，既存の失敗条件の説明の保持 |
| ドキュメントの配置変換 | 説明対象と前置属性が行頭・行途中に在る場合，畳んだ列挙・型・値のメンバー，説明対象の在る行の前への通常の独立コメントとしての配置，通常記法への変更後の本文・論理行・順序・移動先の照合，欠落・複製の検出，コード・空行の不変性，同じ設定での再整形の一致 |
| 本文構造の共通判定 | 同じ記法・ドキュメント形式・定義・本文・順序・所属に対する工程間の判定一致，判定時の入力不変性，本文・記法の変更後の判定 |
| 記法変換とドキュメント同期 | 行・囲形式と空の論理行の有無，配置（定義直前・見出内・既存ドキュメントの前後・定義以外）と区切との境界，初回での統合・同期の完了と見出の折返に依らない統合，統合する・しない通常コメント，同期を止める定義と保護領域を説明するドキュメントでの記法の保持，概要の要素の中の要素，規約の適用と統合・纏めで変わる項目の読みと統合の置場，見出行の境界，纏めを跨ぐ括弧の対応，同じ設定での再整形の一致 |
| ディレクティブ記法 | 本書 5.3.1 のディレクティブ記法の字形との一致，構文としてのディレクティブとの分離，本書 5.3.1 のディレクティブの全記法の記号の保持，原文の先頭と其れ以外の `#!` の区別，TypeScript の三重スラッシュディレクティブと其の他の `///` の区別 |
| コメントの配置権限 | 本文又は記号を含むコメント行だけの計画，空のコメント行の除去，概要を記述する為の空の論理行の記号付出力，配置枠の所属，空行を上書き出来ない事，コードの全断片が１回ずつ同順で出力される事，空行要求・置換・削除・任意断片の構築経路が無い事 |
| 不変指定と型 | C / C++ のローカル `const` と Swift の `let` の成立条件と確認出来ない場合の非変換，JavaScript / TypeScript の再代入・初期化子・除外条件，TypeScript の型注釈無の `let` と `const` の推論型の違い，型の絞込及び export した束縛の型への影響，型を確認出来ない場合の非変換，変換後の冪等性 |
| 宣言の統合 | 同型・異型の併記可能な連続宣言の必須統合，共有指定と宣言子毎の型注釈の区別，Swift の束縛列，PHP のローカル `static`，JavaScript / TypeScript の異型・型未確定の宣言列，不変指定後のグループ，初期化・束縛・定数値の保持，元の一括・個別記法・コメント・空白・行幅に依らないグループの一致 |
| 逐語領域 | CR / LF / CRLF，行末空白，引用符，ヒアドキュメント，PHP / ERB の地の文，本書 3.1 の読みの分かれる範囲，末尾の区切の後の改行，HTML の本文，埋込データ，文字列化するマクロが観測する空白 |
| トークンの分離 | 同じトークン列で異なるコメント本文，本書 5.3.3 のコメントを除いた境界でのトークンの保持，本文の中核への漏洩が無い事，トークン・意味を持つ境界が既知で追加の役割が無い場合の通常の語の分離，コメントを除くと繋がる境界の区切（HTML の本文，CSS, SCSS の値） |
| 言語・構文間の一貫性 | 呼出側のキーワード引数・名前付実引数，指示文の設定値，型の合併・交差の密着，仮引数の既定値・代入・初期化・値のビット演算との区別，型注釈の有無に依らない同じ役割での空白の統一，Go の一括・個別宣言，TypeScript のカンマを許す型本体と許さない型構文，単独・埋込コード，Python の単一文本体の必須展開 |
| 到達可能性 | 不一致経路を持つ切替，網羅する切替，全選択節の終端，後続へ達する `break`，既定節の有無だけに依存しない終端判定，定数条件の反復と脱出先，捕捉後の継続，実行上とコンパイル時の到達可能性の区別，Rust の返戻前後の値・借用・破棄順，Swift の通常関数と明示・推論されたリザルトビルダー，確実な不足の報告と未確定候補の非発報 |
| 終端の登録と遮蔽 | C の標準ヘッダーの導入の有無，標準対象の再宣言・別名と別対象への遮蔽，`go` / `defer`，Python の裸の `exit` / `quit` の非登録と `sys.exit` の捕捉，未宣言・非登録の通常呼出，入力で解決が競合する呼出・未展開マクロ |
| C / C++ の括弧の対象条件 | 使用位置の前処理の状態で非マクロと確定する名前と確定しない名前，最後の１対と冗長外層，型・宣言の必須区切，未読のインクルード後の未確定呼出の実引数のラッパーの保持，文字列化する実引数とカンマ等へ展開する実引数の名前の括弧の保持 |
| Rust の返戻補完 | 未知のマクロ呼出，定義本文だけの存在，独立した名前付関数，捕捉するクロージャー，役割・効果が未登録の属性及び未確定の条件付属性，標準の印字マクロ・登録済属性を含む補完可能な関数，印字マクロの実引数内で返戻する場合・未登録マクロを含む場合 |
| 共通種別と意味 | 同じ役割で綴りの異なる構文，同じ種別で意味の事実が異なる構文，JavaScript の関数式とアロー関数の束縛・構築呼出，未確定値の誤った同一視，投影が意味差を落とす欠陥の検出 |
| トークンの再表現 | 数値の接頭辞・接尾辞・指数・精度，引用符・エスケープ・補間・エンコーディング，テキストを観測する内容，文脈に依る成立条件，変更後の隣接境界 |
| 共通処理 | 規則順の１度の適用で固定点に達する事，相互依存する規則の直接生成，後の規則の対象の登録，各対象の１度の評価，ネスト・連鎖・長い宣言列・深い木・埋込内容の所有領域での訪問数，共有事実の複数工程・並列呼出，同じ親の独立編集，長いアンカー移譲の共通経路，`IfBroken` の記号・断片と左右の測定区間，決定単位内の同時確定，無関係な言語定義の追加 |
| 静的解析の警告 | 本書 9.2 の全識別子の候補と対象外，規則毎の固定区分，要確認の発報と違反の判定条件が未確定の場合の非発報，対象別の可視性順・記法・増減構文，ドキュメントの不在と項目不足の競合，明示した０比較と裸の条件式，推論専用の指定と宣言・可変指定，共有の型指定と分解束縛，同文の別対象，複数の仮引数，空のドキュメント項目，座標（Unicode・タブ・埋込），制御文字を含む置換値，自動修正後・再整形後・並列実行時の警告，`--no-lint` の非発報と入出力の通知 |
| JSX の非０判定 | JavaScript / TypeScript の JSX / TSX，`&&` の描画条件の `!= 0` / `!== 0` / `> 0` と左右反転，括弧・`&&` の連鎖を介する位置，`!!` を明記した要確認の警告本文，既存の `!!`，０との等値比較，三項の条件・論理否定・別関数内の制御条件との区別，一般の０比較との非重複，再整形・並列実行時の一致 |
| 診断 | 静的解析の省略（本書 11.1）の有無でコード・コメント・空行・分類が変わらない事，`[warn]`, `[notice]`, `[skip]` の区別と件数，固定文面と対処の分離，原文・最終テキスト・埋込の座標基準，位置無の通知 |
| パーサーの適応 | トークンの呑込，幅０のノード，隠れトークン，C++ の型引数付宣言と比較の区別，型名の隠蔽・未確定の名前・結果を捨てる比較の呼出と副作用，Java のエスケープ，Kotlin / Swift の誤読，CSS のバックスラッシュ，コメント除去・断片結合後のデコード，古典スクリプトの HTML 風コメント（入力の先頭，１行と複数行のブロックコメントの後，演算子の位置，モジュール） |
| 入力エラー | `ERROR` / `MISSING`，閉じないリテラル，同じテキストの複数のエラー領域，Python の本体喪失 |
| 埋込内容 | 親の文法で確定した本文・順序・前後の境界の保存，子の見送に依る原文保持と子の見送理由を理由とする警告，外側を整形した部分整形，境界不明時の保護領域，子の結果で内容の終わりが変わる `<script>` の保護，逐語保持した子の非再解析，子の失敗の非降格，孫の保持理由・警告の座標変換と重複・誤診断の防止 |
| 失敗 | 各工程の中断，無効なアンカー，見送理由との競合，実際のリソース不足，`--fail-on-skip` の有無に依らない終了コード `1`，原文のバイト単位の保持 |
| 見送 | 入力側で保護境界を確定出来ない場合，入力に由来するコメントの呑込，本書第１０章で見送と定めたリソース上限，静的解析と書戻へ進まない事 |
| 並列実行 | 同じ結果・警告順，パスの収集順と同じ入力サイズの割当，異なる行幅の同時呼出，安定したアンカー |
| パスの重複 | 同じファイル，ディレクトリーと其の中のファイル，相対・絶対パスの重複を各１件として処理・書戻・通知・集計する事，元のパスのリンク検査を正規化で飛ばさない事，ハードリンクの別名と明示ファイルの言語指定の保持 |
| 入出力 | BOM 無・LF の正常出力，BOM とエンコーディング宣言（言語毎の読みと見送，併存，受理しない値，BOM の後の U+FEFF，宣言のエンコーディングを保つ出力と表せない字），UTF-8 として不正なバイトの読みと受理する位置・隣接する字，入口間の同一結果，逐語内容・原文返戻・リンク・競合保存・属性の保持，再入力可能なサイズの上限，`--stdin` の排他指定と終了コード |

---

# 附属書 A（規定）パーサーの制限と文法の拡張

本附属書は本書 5.5 の一部を成し，文法・バージョン毎の制限と拡張を定める．

## A.1 パーサーの制限

| 文法・バージョン | 失われる情報又は超過するリソース | 検出条件 | 再現テストケース |
|---|---|---|---|
| tree-sitter-c 0.24.2 | 条件付前処理の境界を跨ぐ `if` と `else` の対応 | `#if`, `#endif` を挟んだ `else` の内，本書附属書 A の A.2 の形でない物を対応する `if` へ繋げず，エラー領域を持つ． | `test_data/golden/c/detached_else_directive` |
| tree-sitter-c 0.24.2, tree-sitter-cpp 0.23.4 | 前処理式中の `__has_include_next` の山括弧で囲むヘッダー名 | `#if __has_include_next(<alpha.h>)` 等のヘッダー名を含む領域が，エラー領域と為る． | `tools/verify_grammar_extensions.py` の前処理の実引数のヘッダー名 |
| tree-sitter-cpp 0.23.4 | 条件付前処理の境界を跨ぐ `if` と `else` の対応 | `#if`, `#endif` を挟んだ `else` の内，本書附属書 A の A.2 の形でない物を含むテストケースが，エラー領域を持つ． | `test_data/golden/cpp/detached_else_directive` |
| tree-sitter-html 0.23.2 | スキャナーが開いた要素の並びを書く１０２４バイトのシリアライズ領域に収まらない要素の名前と，其の要素を閉じる終了タグの対応 | 囲む要素のシリアライズの大きさが領域に達する要素と，誤った終了タグ又はエラー領域の双方を解析結果が含む． | `test_data/golden/html/deep_nesting_unreadable` |

## A.2 文法の拡張

| 文法・バージョン | 拡張して読む形 | 再現テストケース |
|---|---|---|
| tree-sitter-c 0.24.2 | 名前の無いビットフィールド (`unsigned : 5;`, `int : 0;`)．名前の無い列挙型の基底の型の指定（`enum : int {A};`, `typedef enum : int {A} Kind;` 等）を，名前付と同じ基底の型の節で読む．本体の無い形は受理しない．複数の語から成る基底の型 (`enum : unsigned char {A};`) と，本体の有る列挙型の，型名の基底の型 (`enum Kind : Count {A};`)．条件付前処理の `#ifdef`, `#ifndef`, `#elifdef`, `#elifndef` の名前の後と，`#else`, `#endif` の後の余分なトークン (`#ifdef ETA \|\| THETA`, `#else /* c */ FOO`, `#endif FOO`, `#endif;`) を，プリプロセッサーディレクティブの行のトークンとして読む．`#endif` では同じ行のコメントの前迄とする．記憶域クラス指定子 `_Thread_local`．括弧が直後に続く `_Atomic` の型指定 (`_Atomic(int)`)．基本型と `_Complex`, `_Imaginary` の任意の順の組（`double _Complex`, `int _Complex`, `long double _Imaginary` 等）．制御文の本体・`else` の後・ラベルの後の `case`, `default` のラベル付の文を１文に限る（`if (count) default: a(); b();` の `b();` を含めない）．複合文の末尾と，其の中の条件付前処理の枝の末尾の，文を伴わない名前付のラベル (`{ gamma(); beta: }`)．属性を伴う物と，連続する物を含む．式とも読める型名の最上位の関数の宣言子 (`sizeof(f())`, `(f())(1)`) を式として読む．条件付前処理の式の関数形式の呼出の実引数の文字列リテラル (`CHECK("beta", 1)`, `__has_include("alpha.h")`, `__has_warning("-Walpha")`) と，`__has_include`・`__has_embed` の実引数の，山括弧で囲むヘッダー名 (`__has_include(<alpha/beta.h>)`)．ブロック・条件付前処理の枝の直下，又は `case`, `default` のラベルの後に在る，最後の `else` を持たない `if` の文に続く条件付前処理の，各枝の先頭と `#endif` の後の `else` の節（`#ifdef X` の次の行の `else gamma();` 等）．`else if` の連なりを含む．前の `if` が条件付前処理の枝の中に在る時も，`#endif` の後の `else` の節を読む．枝の末尾の `else` と，`if`, `while`, `for` 等の見出が，`#endif` の後の本体を共有する形（`#if X` の次の行の `if (a)`，`#else` の次の行の `if (b)` と，`#endif` の次の行の `{ gamma(); }` 等）を，１つの本体を持つ文として読む．`if` の見出だけの枝を持ち，`#else` の枝の無い形の本体の後の `else` と，本体の波括弧が枝を跨ぐ形は受理しない．宣言（宣言子の無い型の定義を含む）・関数の定義の先頭の指定子だけを枝に持つ条件付前処理（`#ifdef X` の次の行の `static` と，`#endif` の次の行の `int gamma(void);` 等）．関数の宣言子の後に条件付前処理を置き，其の各枝で本体又は宣言を終える `;` を選ぶ形（`#else` の無い形と，同じ形のネストした条件付前処理を含む）を，本体を持つ枝が在れば定義，無ければ宣言として読む．列挙子の並びの中の条件付前処理の，末尾のカンマを省いた枝の複数の列挙子とネストした条件付前処理，及び其の条件付前処理の後に続く列挙子・条件付前処理．初期化子の並びの中の条件付前処理と１行のディレクティブ（`1` の次の行の `#if X` に続く `, 2` 等，カンマで始まる枝を含む）．型修飾子 `const`, `volatile` の GNU の別綴り (`__const__`, `__volatile`)．`case` の値の範囲 (`case 1 ... 3:`)．式で飛び先を表す `goto` (`goto *p;`)．ラベルの値の `&&` を，１つの前置演算子として読む (`g(&&L)`)．マクロの名前付の可変長仮引数 (`#define alpha(beta, gamma...) beta`)．変数の宣言子の後の GNU の属性と，`asm` の名前・属性の後の初期化子 (`int a __asm__("x") __attribute__((aligned(8))) = 1;`)．戻値の型を省き，名前と仮引数の並びを宣言子とする C89 の関数の定義 (`alpha(int count) { return count; }`)．型名の `sizeof` に続く符号と数を，加減算として読む (`sizeof(int)-1`)．呼出の実引数の型名，型で始まる宣言と，指示付初期化子 (`va_arg(list, const char *)`, `scale(int *beta, 1)`, `alpha(.beta = 1)`)．ポインターの `*` の後の呼出規約 (`double *__cdecl alpha(int);`)．名前付のラベルと其の文の間のマクロ定義の並び（`Name:` の次の行の `#define NAME 1` 等）．`enum`, `struct`, `union` の語の後の標準の属性 (`struct [[deprecated]] S {int n;};`)．初期値から型を推論する `auto`, `__auto_type` (`auto alpha = 1;`)．文字列リテラルの前に隣接するマクロの呼出 (`STR(alpha) "b"`)．実引数・初期値・代入の右辺・戻値の，文字列リテラルの前に隣接する複数の名前 (`alpha(BETA GAMMA "x")`, `return BETA GAMMA "x";`)．丸括弧の引数を取る `__declspec` の指定子 (`__declspec(align(16)) int count;`)．構造体・共用体・クラスのメンバーの位置の，文末の有るマクロの呼出 (`struct Alpha {PAD(2); int count;};`)．型変換の被演算子の前置とも，括弧で囲む名前の後置とも読める更新演算子を，後置と読む (`(a)-- - b * c`)．宣言子を区切るカンマ，`typedef` の型，ポインターの `*` 及び列挙子の名前の後の，GNU の属性 (`int a, __attribute__((unused)) b;`, `typedef int __attribute__((may_alias)) T;`, `int *__attribute__((unused)) alpha;`, `enum {ALPHA __attribute__((deprecated))};`)．`case`, `default` の後の，宣言子の無い型の宣言 (`case 0: enum {N = 1};`) と，GNU の属性だけを伴う空の文 (`case 0: __attribute__((fallthrough));`)．引用符で囲むヘッダー名の中のバックスラッシュ (`#include "alpha\Beta.h"`)．属性を囲む２重の角括弧の各記号の間の空白とコメント (`[ [deprecated] ] int a;`, `[/* a */ [deprecated]] int b;`)．宣言子の無い `typedef` の型の定義 (`typedef struct Alpha {int beta;};`)．宣言子の無い構造体の宣言の先頭と，`typedef` の直後の，GNU の属性と引数を取る `__declspec` (`__attribute__((packed)) struct Alpha {int beta;};`, `typedef __attribute__((packed)) struct {int beta;} Alpha;`)． | `test_data/golden/c/variable_declaration_top_level`，`test_data/golden/c/coverage_role_forms`，`test_data/golden/c/comment_directive_misread`，`test_data/golden/c/coverage_expression_forms`，`test_data/golden/c/complex_function_pointer`，`test_data/golden/c/label_control_body`，`test_data/golden/c/return_explicit`，`test_data/golden/c/paren_forms`，`test_data/golden/c/directive_function_body_branch`，`test_data/golden/c/directive_function_body_branch_nested`，`test_data/golden/c/preprocessor_conditionals`，`test_data/golden/c/enum_directive`，`test_data/golden/c/preprocessor_has_include`，`test_data/golden/c/else_directive`，`test_data/golden/c/detached_else_branch`，`test_data/golden/c/detached_else_after_block`，`test_data/golden/c/coverage_extension_statements`，`test_data/golden/c/goto_label_binding`，`test_data/golden/c/macro_body_forms`，`test_data/golden/c/declarator_attribute`，`test_data/golden/c/untyped_definition`，`test_data/golden/c/sizeof_type_arithmetic`，`test_data/golden/c/argument_type_name`，`test_data/golden/c/directive_line_rest`，`test_data/golden/c/initializer_directive_sequence`，`test_data/golden/c/label_definitions`，`test_data/golden/c/attribute_label_return`，`test_data/golden/c/string_macro_concatenation`，`test_data/golden/c/declared_name_include`，`tools/verify_grammar_extensions.py` の名前の無い列挙型・プリプロセッサーディレクティブの行の余分なトークン・C11 の指定子・前処理の実引数の文字列・前処理の実引数のヘッダー名・本体を選ぶ条件付前処理・条件付前処理に続く `else` の節・GNU の文と宣言子・列挙子の条件付前処理・戻値の型の無い定義 |
| tree-sitter-cpp 0.23.4 | 宣言子を持たないクラス・構造体・共用体の明示的実体化（`template class B<C>;`，名前空間・テンプレートのスコープで修飾した物，`extern template` に依る実体化宣言を含む）．関数・変数の実体化の宣言子は必須の儘とする．名前の無いビットフィールド (`unsigned : 5;`, `int : 0;`)．名前の無い列挙型の基底の型の指定（`enum : uint8_t {A};`，宣言子・`const`・属性・`typedef` を伴う形を含む）を，名前付と同じ基底の型の節で読む．名前の要る `enum class`, `enum struct` と本体の無い形は受理しない．条件付前処理の `#ifdef`, `#ifndef`, `#elifdef`, `#elifndef` の名前の後と，`#else`, `#endif` の後の余分なトークン (`#ifdef ETA \|\| THETA`, `#else /* c */ FOO`, `#endif FOO`, `#endif;`) を，プリプロセッサーディレクティブの行のトークンとして読む．`#endif` では同じ行のコメントの前迄とする．属性を伴う名前の無いビットフィールド (`unsigned [[maybe_unused]] : 2;`)．丸括弧の中の代入を左辺に持つカンマ式 (`(count = 1, total)`)．メンバーへのポインターの `.*`, `->*` を，単項演算子・型キャストより弱く，乗除より強く結び付け，右辺に括弧で囲む式も読む (`*a.*b`, `*a->*(b)`)．式の位置の演算子関数の名前 (`operator[](count)`)．式の位置の `throw` (`count ? count : throw count`)．制御文の本体・`else` の後・ラベルの後の `case`, `default` のラベル付の文を１文に限る．複合文の末尾と，其の中の条件付前処理の枝の末尾の，文を伴わない名前付のラベル (`{ gamma(); beta: }`)．属性を伴う物と，連続する物を含む．条件付前処理の式の関数形式の呼出の実引数の文字列リテラル (`__has_include("alpha.h")`, `__has_warning("-Walpha")`) と，`__has_include`・`__has_embed` の実引数の，山括弧で囲むヘッダー名 (`__has_include(<alpha/beta.h>)`)．ブロック・条件付前処理の枝の直下，又は `case`, `default` のラベルの後に在る，最後の `else` を持たない `if` の文に続く条件付前処理の，各枝の先頭と `#endif` の後の `else` の節（`#ifdef X` の次の行の `else gamma();` 等）．`else if` の連なりを含む．前の `if` が条件付前処理の枝の中に在る時も，`#endif` の後の `else` の節を読む．枝の末尾の `else` と，`if`, `while`, `for` 等の見出が，`#endif` の後の本体を共有する形（`#if X` の次の行の `if (a)`，`#else` の次の行の `if (b)` と，`#endif` の次の行の `{ gamma(); }` 等）を，１つの本体を持つ文として読む．`if` の見出だけの枝を持ち，`#else` の枝の無い形の本体の後の `else` と，本体の波括弧が枝を跨ぐ形は受理しない．宣言（宣言子の無い型の定義を含む）・メンバー・テンプレートの対象・関数の定義の先頭の指定子だけを枝に持つ条件付前処理（`#ifdef X` の次の行の `static` と，`#endif` の次の行の `int gamma(void);` 等）．名前空間の定義（ネストした名前を持つ物を除く）の先頭の `inline` だけ，又は結合指定の先頭の `__declspec` だけを枝に持つ条件付前処理（`#ifdef X` の次の行の `inline` と，`#endif` の次の行の `namespace alpha {int beta;}` 等）．基底の並びの，基底の型の前のアクセス指定子と `virtual` だけを枝に持つ条件付前処理（`class Alpha :` の次の行の `#ifdef X` に続く `public` と，`#endif` の次の行の `Beta {};` 等）．関数の定義の既定・削除の節 (`= default;`, `= delete;`) を，元の文法が読めない又は名前と誤読する位置 (`int f() = default;`, `K::K() = default;`) でも，C++ の構文の通りに節として読む．関数の宣言子の後に条件付前処理を置き，其の各枝で，C++ の構文が其の宣言子の後に置ける物（関数の本体（初期化子の並びと本体，関数の try ブロックを含む），既定・削除の節，メンバー宣言子の純粋仮想の節等）又は宣言を終える `;` を選ぶ形（`#else` の無い形と，同じ形のネストした条件付前処理を含む）を，関数の本体又は既定・削除の節を持つ枝が在れば定義，無ければ宣言として読む．列挙子の並びの中の条件付前処理の，末尾のカンマを省いた枝の複数の列挙子とネストした条件付前処理，及び其の条件付前処理の後に続く列挙子・条件付前処理．初期化子の並びの中の条件付前処理と１行のディレクティブ（`1` の次の行の `#if X` に続く `, 2` 等，カンマで始まる枝を含む）．コンストラクターのメンバー初期化子の並びの中の，カンマで終わる初期化子を枝に持つ条件付前処理（`alpha(1),` の次の行の `#ifdef X` に続く `beta(2),` 等）．型修飾子 `const`, `volatile` の GNU の別綴り (`__const__`, `__volatile`)．`case` の値の範囲 (`case 1 ... 3:`)．式で飛び先を表す `goto` (`goto *p;`)．ラベルの値の `&&` を，１つの前置演算子として読む (`g(&&L)`)．マクロの名前付の可変長仮引数 (`#define alpha(beta, gamma...) beta`)．変数の宣言子の後の GNU の属性と，`asm` の名前・属性の後の初期化子 (`int a __asm__("x") __attribute__((aligned(8))) = 1;`)．基本型と `_Complex` の任意の順の組（`double _Complex`, `int _Complex` 等）．型の別名の宣言の末尾に置く GNU の属性 (`using v5 = int __attribute__((vector_size(16)));`)．名前の無い仮引数のポインター・配列・関数の宣言子に続く既定値と，仮引数の既定値とする波括弧の初期化子 (`void alpha(int = {}, int * = {nullptr});`)．カンマを省いた可変長の仮引数 (`void alpha(int count...);`)．テンプレートを取る仮引数の既定値の，`template` を伴う修飾名 (`Beta::template Count`)．`new` の型の前後の型修飾子，括弧で囲む型名と，要素数を省いて初期化子を伴う配列 (`new const char *[]{"a", "b"}`, `new (p) (T)(1)`)．`new` の型の後の `*` を，乗算でなくポインターの宣言子として読む (`new int *[n]`)．型定義の宣言子の，クラス名１つで修飾したメンバーへのポインターと，仮引数の並びの後の型修飾子 (`typedef int (Bx::*Fn)(int) const;`)．変換関数の明示の呼出 (`beta->operator int *()`)．演算子関数の名前に続く型引数と，修飾したメンバーの演算子関数の名前 (`operator>= <>`, `this->A::operator=(b)`)．型を取る `typeid` (`typeid(int *)`)．型名の `sizeof` に続く符号と数を，加減算として読む (`sizeof(int)-1`)．`enum` の語の後の標準の属性の並び (`enum class [[nodiscard]] Alpha`)．`typename` で始まる型の値の生成 (`typename T::V()`, `typename T::V{}`)．`friend` の前の `inline` (`inline friend int z(A);`)．`=` を伴うビットフィールドの既定値 (`int a : 3 = 1;`)．テンプレートの仮引数・実引数の並びの中の `>=` を，並びの閉じと `=` に分けずに比較として読む (`bool = I >= 3`)．型とも式とも読める型引数を型として読み，`template` に続く名前の `<` と入れ子の型引数の並びを，比較でなく型引数の並びとして読む (`T::template g<0>(w<T>(x))`, `std::vector<std::vector<std::vector<Foo>>> s;`)．代入・条件式・`throw` をパターンに持つパックの展開を，`...` を其の式の全体に掛けて読む (`alpha(beta += gamma...)`, `alpha(beta ? 0 : gamma...)`)．条件の宣言の `=` の後の，波括弧の初期化子 (`if(int alpha = {1}) {}`)．メンバー・仮引数の宣言子と名前の無い宣言子の，クラス名（型引数を伴う物を含む）又はネストした修飾名で修飾したメンバーへのポインター (`int A::*p`, `int A::B::*p`, `int A<B>::*p`, `int (A::*)(int)`)．呼出の実引数の型名，名前としての型の語と，指示付初期化子 (`M(const int *)`, `M(int &&)`, `SIGNAL(alpha(int))`, `alpha(.beta = 1)`)．ポインター・参照の記号の後と，型の別名の仮引数の並びの前の呼出規約 (`int &__fastcall alpha(int);`, `using Beta = int __stdcall(int);`)．`decltype` の型の値を作る波括弧の初期化子 (`decltype(alpha){}`)．`friend` のコンストラクター・デストラクターの宣言 (`friend Alpha::~Alpha();`)．ブロックの中の，識別子の `import` (`import += 1;`)．型引数の関数型の仮引数の後のマクロの名前 (`Alpha<int(int) GAMMA noexcept(true)>`)．文字列リテラルの前に隣接するマクロの呼出 (`STR(alpha) "b"`)．実引数・初期値・代入の右辺・戻値の，文字列リテラルの前に隣接する複数の名前と，其の文字列リテラルに密着する接尾辞 (`alpha(BETA GAMMA "x"_s)`, `return BETA GAMMA "x";`)．丸括弧の引数を取る `__declspec` の指定子 (`__declspec(align(16)) int count;`)．構造体・共用体・クラスのメンバーの位置の，文末の有るマクロの呼出 (`struct Alpha {PAD(2); int count;};`)．型変換の被演算子の前置とも，括弧で囲む名前の後置とも読める更新演算子を，後置と読む (`(a)-- - b * c`)．括弧で囲む名前の後の，語で綴る二項演算子と複合代入の演算子を，型変換した呼出の名前でなく演算子と読む (`(a) and (b)`, `(a) and_eq (b)`)．条件付前処理の式の，語で綴る演算子 (`#if A and not B`)．アドレスを得る `bitand` (`bitand alpha`)．`for` の条件の宣言 (`for(; int alpha = next();) {}`)．構造化束縛のパック (`auto [alpha, ...beta] = gamma;`)．区切が１６字の生文字列リテラル (`R"0123456789abcdef(alpha)0123456789abcdef"`)．制御文の本体と `else` の後に置く宣言文 (`if(alpha) Beta gamma(1);`)．宣言子を区切るカンマ，`typedef` の型，ポインターの `*` 及び列挙子の名前の後の，GNU の属性 (`int a, __attribute__((unused)) b;`, `typedef int __attribute__((may_alias)) T;`, `int *__attribute__((unused)) alpha;`, `enum {ALPHA __attribute__((deprecated))};`)．`case`, `default` の後の，宣言子の無い型の宣言 (`case 0: enum {N = 1};`) と，GNU の属性だけを伴う空の文 (`case 0: __attribute__((fallthrough));`)．引用符で囲むヘッダー名の中のバックスラッシュ (`#include "alpha\Beta.h"`)．式の位置の変換関数の名前 (`operator int()`)．テンプレート引数を伴うデストラクターの名前と，修飾したメンバーの名前の末尾のデストラクターの名前 (`~Box<T>() {}`, `a.~Box<int>()`, `a->Box<int>::~Box()`)．ラムダの仮引数の並びの後の GNU の属性と，参照の宣言子の `__restrict__` (`[](int a) __attribute__((always_inline)) {}`, `int &__restrict__ a`)．戻値の型の後の指定子 (`bool inline friend operator==(Box, Box);`)．修飾した名前を宣言する，メンバーへのポインターの宣言子 (`void (Box::*Box::a)() = nullptr;`)．名前に演算子の続く式で直接初期化する参照の宣言 (`const Alpha::Beta &a(b->c);`)．属性を囲む２重の角括弧の各記号の間の空白とコメント (`[ [deprecated] ] int a;`, `[/* a */ [deprecated]] int b;`)．演算子関数の名前の括弧の各記号の間の空白とコメント (`void operator( )();`, `int operator[/* a */](int);`)．ユーザー定義リテラルの接尾辞を，密着した物に限る (`1 /* a */ or 0`)．宣言子の無い `typedef` の型の定義 (`typedef struct Alpha {int beta;};`)．波括弧で囲まない結合指定の後の，宣言子の無い型の宣言，型と名前空間の別名，`using` の宣言，名前空間及びネストした結合指定 (`extern "C" struct Alpha;`, `extern "C" namespace alpha {int beta;}`)．宣言子の無いクラス・構造体の宣言の先頭と，`typedef` の直後の，GNU の属性と引数を取る `__declspec` (`__attribute__((packed)) struct Alpha {int beta;};`, `typedef __attribute__((packed)) struct {int beta;} Alpha;`)．型の別名の先頭の GNU の属性 (`using Alpha = __attribute__((aligned(4))) int;`)． | `test_data/golden/cpp/template_argument_paren`，`test_data/golden/cpp/variable_declaration_top_level`，`test_data/golden/cpp/enum_width_choice`，`test_data/golden/cpp/comment_directive_misread`，`test_data/golden/cpp/coverage_role_forms`，`test_data/golden/cpp/preprocessor_has_include`，`test_data/golden/cpp/else_directive`，`test_data/golden/cpp/detached_else_branch`，`test_data/golden/cpp/detached_else_after_block`，`test_data/golden/cpp/directive_function_body_branch`，`test_data/golden/cpp/enum_directive`，`test_data/golden/cpp/coverage_extension_statements`，`test_data/golden/cpp/paren_declarator_space`，`test_data/golden/cpp/new_type_tail_paren`，`test_data/golden/cpp/coverage_constraints_members`，`test_data/golden/cpp/template_default_after_comparison`，`test_data/golden/cpp/nested_template_spacing`，`test_data/golden/cpp/parser_extensions`，`test_data/golden/cpp/enum_attribute`，`test_data/golden/cpp/sizeof_type_arithmetic`，`test_data/golden/cpp/template_declaration_forms`，`test_data/golden/cpp/directive_line_rest`，`test_data/golden/cpp/operator_grammar_paren`，`test_data/golden/cpp/unreadable_in_type_argument`，`test_data/golden/cpp/string_macro_concatenation`，`test_data/golden/cpp/branch_list`，`test_data/golden/cpp/label_case_body`，`test_data/golden/cpp/documentation_conversion_function`，`tools/verify_grammar_extensions.py` の名前の無い列挙型・プリプロセッサーディレクティブの行の余分なトークン・名前の無いビットフィールドの属性・C++ の式・前処理の実引数の文字列・前処理の実引数のヘッダー名・本体を選ぶ条件付前処理と各枝の先頭・条件付前処理に続く `else` の節・既定の節の訂正・GNU の文と宣言子・列挙子の条件付前処理・C++ の型と初期化子と呼出，`test_data/golden/cpp/paren_forms`，`test_data/golden/cpp/attribute_label_return` |
| tree-sitter-c-sharp 0.25.1 | 条件付前処理の最初の枝だけでなく，全ての枝を構文として読む形（宣言・宣言の修飾子・文・関数の本体・式の本体・条件式で終わる戻値・本体を持つ文と `catch` の節の見出・`else` の節・`switch` の節・初期化子とコレクション式の要素の並び・型引数と型仮引数の並び・型の見出の基底の並びと制約の節・仮引数の並び・本体の前迄の型とメンバーの見出（各枝が本体の `{` を持つ物を含む））．ディレクティブの行を挟んで `if` に続く，枝の中の `else`．条件付前処理の各枝の複数の属性の並びとネストした条件付前処理．列挙子・`switch` 式の腕・実引数・属性の実引数の並びの中の，要素の並びを枝に持つ条件付前処理（ネストした条件付前処理と，カンマで始まる枝を含む）と，其の後に続くカンマ・要素・条件付前処理．波括弧を省いた `if` の本体に直接置く宣言とラベル付の文を，入力のエラーとする (`if(alpha) int beta = 1;`, `if(alpha) beta: gamma();`)．`#region`, `#endregion`, `#error`, `#warning` の行の残りを，`//` で始まる物もコメントでなく題名・本文として読む形 (`#region // alpha`)．`#define`, `#undef` の記号の後の行コメント (`#define ALPHA // beta`)．型・名前空間の本体の後の，空白・コメントを挟む `;` (`class Box {} /* alpha */ ;`)．null 条件の要素アクセスのレシーバーを一次式とし，二項演算をレシーバーへ含めない (`a + b?[0]`)．条件式の `?` の後の，左端を省いた範囲 (`flag ? ..1 : 2`)．`for` の初期化の，乗算とも読めるポインターの宣言 (`for(Node* next = head;;)`)．ASCII の外の字を識別子の字とし，其の名前を持つ型引数と比較を ASCII の名前と同じく読み分ける形 (`for(節<int>* 次 = 頭;;)`)．型検査の定数パターンの被演算子を型検査 (`is`) より強い式とし，括弧の式で始まる物，要素アクセス，左結合の連なり，範囲を含めて読む (`count is (1 + 2) * 3`, `count is alpha[1]`, `item is A - B - C`, `item is ..beta`)．名前の呼出の形のパターンの中の，型引数を持つ型の宣言を，比較として読まない (`item is Pair(List<Box> first, 1)`)．型引数で終わる修飾した名前の括弧を，型変換の始まりでなく括弧のパターンとして読む (`item is (A::B.C<D>)`)．定数だけを並べた `case` の括弧を，タプルの式でなく位置のパターンとして読む (`case (1, 1):`)．スライスの `..` の後の関係パターンを，範囲の式の比較でなくスライスの中身として読む (`item is [.. > 1]`)．補間の穴の括弧の外に在る始めの `:` から先を，名前の別名の修飾の続きでなく書式として読む (`$"{item::x}"`)．定数パターンとも位置のパターンとも読める型変換を，定数パターンとして読む (`case (Box)value:`)．`case` と `switch` 式のパターンの後の `when` を，呼出の名前でなく条件の節の始まりとして読む (`case (Box) when (flag):`)．問合せ式の，括弧に続く節と順序指定の語を，型変換の被演算子でなく，節・順序指定の始まりとして読む (`from alpha in (beta) where (alpha > 1) select alpha`, `orderby (alpha.B) ascending`)．括弧の中が型だけのパターンを，型変換の始まりや比較でなく，型のパターンを包む括弧として読む (`item is (int)`, `case (Box<Item>[]) and Limit:`)．型検査のタプルの配列の型を，パターンに続く添字でなく型として読む (`item is (int, int)[]`, `item is (int count, string)[]`)．`nint`, `nuint` を，予約語の型でなく識別子として読む (`int nint = 1;`, `(nint)(-1)`)．`async` を名前とする関数の呼出 (`async()`, `async(alpha)`)．開始の引用符又は `$` が２５５個を超える生文字列リテラル． | `test_data/golden/csharp/parser_extensions`，`test_data/golden/csharp/pattern_logical_operand`，`test_data/golden/csharp/pattern_case_paren`，`test_data/golden/csharp/pattern_constant_operator`，`test_data/golden/csharp/pattern_type_argument_follower`，`test_data/golden/csharp/query_operand_paren`，`test_data/golden/csharp/coverage_declaration_directive_forms`，`test_data/golden/csharp/coverage_attribute_directive_alternative`，`test_data/golden/csharp/directive_list_branches`，`test_data/golden/csharp/directive_message_comment_mark`，`test_data/golden/csharp/directive_symbol_comment`，`test_data/golden/csharp/type_terminator_separated`，`test_data/golden/csharp/contextual_keyword_identifier`，`test_data/golden/csharp/expression_declaration_boundary`，`test_data/golden/csharp/detached_else_host`，`tools/verify_grammar_extensions.py` の C# のテストケース |
| tree-sitter-java 0.23.5 | 可変長の仮引数の `...` の前の型アノテーション (`String @Alpha ... names`)．修飾した型のレコードパターン (`Outer.Box(int count)`)．レコードパターンの成分の修飾子 (`Box(@Alpha final int count)`)．明示的なコンストラクター呼出の前の文 (`{ check(count); this(count, 0); }`)．モジュールのインポート (`import module java.base;`)．カンマで並べる `case` のパターン (`case Integer _, Long _ -> 1;`)．`null` に続く `default` を，名前でなく既定の節として読む (`case null, default -> 0;`)．`case` の型のパターンの修飾子と，`instanceof` のパターンのアノテーションに続く `final` (`case final Alpha value -> {}`, `p instanceof @Beta final Alpha value`)．Java の言語仕様が予約する全てのキーワードと，リテラルの `true`, `false`, `null` を，其の語を受理しない位置で識別子として読まず，入力のエラーとする（クラスの本体の `try { g(); } catch (Exception e) { h(); }`）．テキストブロックの，閉じの `"""` と同じ行の本文の先頭の `//` を，コメントでなく本文として読む (`// alpha"""`)．外側の型で限定した `super` のメソッド参照 (`Outer.super::bar`)．代入先の変数を囲む括弧 (`(f) = 1`, `((a[0])) = 1`)．型変換の被演算子の前置とも，括弧で囲む名前の後置とも読める更新演算子を，後置と読む (`(a)-- - b * c`)．括弧で囲む名前に続く `+`, `-` を，型変換の被演算子の符号でなく二項演算子として読む (`a * ((b.c) + 1)`)．アノテーション型の宣言の，`@` と `interface` の間の空白とコメント (`@ interface Alpha {}`)．文を始める `yield` に続く `+`, `-`, `(` を，`yield` を名前とする式の演算子・実引数でなく，結果の値の先頭として読む (`yield -1;`)．文脈依存の予約語の，列挙子の名前とラベル (`enum Alpha {sealed}`, `record: alpha();`)． | `test_data/golden/java/parser_extensions`，`test_data/golden/java/coverage_declaration_pattern_forms`，`test_data/golden/java/error_class_body_statement`，`test_data/golden/java/error_keyword_name`，`test_data/golden/java/paren_forms`，`test_data/golden/java/annotation_type_narrow`，`test_data/golden/java/enum_body_fold`，`tools/verify_grammar_extensions.py` の Java のテストケース |
| tree-sitter-go 0.25.0 | 一括宣言の最後の指定の前のセミコロンの省略 (`const (a = iota; b)`)．空文の `;` に続く文 (`count();; total()`)．次の行の `{` を，合成リテラルの本体でなく次の文のブロックとして読む（`alpha = beta.count` の次の行の `{ total() }`）．`new`, `make` の先頭の実引数の，式と可変長の実引数 (`new([]int{1, 2})`, `new(T(v))`, `make(beta...)`)．ラベルと型仮引数の名前としての `new`, `make` (`new: for {}`, `type Index[new any] int`)．チャネル型の `chan` に続く `<-` を，其の `<-` が付き得る最も左の `chan` の向きとして読む (`chan<- chan int`)． | `test_data/golden/go/semicolon_lists`，`test_data/golden/go/empty_statement_case`，`test_data/golden/go/new_composite_error`，`test_data/golden/go/new_conversion_error`，`test_data/golden/go/type_forms`，`test_data/golden/go/paren_forms`，`tools/verify_grammar_extensions.py` の Go の末尾の区切・空文・`new` と `make` の実引数 |
| tree-sitter-rust 0.24.2 | Rust 2015 の `try!` のマクロ．マクロのトークン列の中の文脈依存のキーワード `default`, `gen`, `union` を，名前として読む (`beta!(Box::default())`)．文脈依存のキーワードを名前とする型 (`Box<raw>`)．フィールドパターンの属性 (`let Box{#[cfg(x)] count} = value;`)．`break`, `return`, `yield` の値と範囲の `..`, `..=` の右辺の始まりと終わりを，Rust の公式の処理系 (rustc) の構文解析が受理する読み（機能の有効・無効の判定より前の読み）の通りに読み，元の文法が語・範囲・代入・クロージャーを左の被演算子とする演算・添字・呼出と読む形を直す (`break -(1)`, `break (x) + 1`, `break 'outer (1, 2)`, `return count = 1`, `x..-1`, `x..[1]`, `..=5`, `return ..(y)`, `return x..?`, `\|\| x.. == 1`)．条件の `let` の値の最上位の左辺の在る範囲は，`let` の式を左辺とする範囲として入力のエラーとする (`if let Some(_) = x..y {}`)．本体の前のラベル付の `break` を，値の無い `break` として読む (`if break 'outer {}`)．`break`, `return`, `yield` の値の中の構造体リテラルを，rustc の構文解析が受理する読みの通りに読む (`if break 'outer a::B {} {}`, `if return a::B {} {}`)．`extern` のブロックと其の中の `type`，`impl` に付く `pub` (`pub(crate) extern "C" {}`, `extern "C" {pub type Alpha;}`, `pub impl Alpha {}`)．型エイリアスの制約 (`type Alpha: Beta = Count;`) と空の制約 (`where [(); N]:,`)．空の型仮引数・型引数・`for` のライフタイムの並び (`fn alpha<>() {}`, `beta::<>()`, `for<> fn()`)．型引数の負の数値リテラルと，`=` の右辺の値 (`Beta<1, -2>`, `Beta<COUNT = 1>`)．型の名前の `::` の後の型引数 (`beta::Count::<Item>`)．構造体のフィールドの既定値 (`struct Alpha {beta: u8 = 1}`) と，構造体リテラルの末尾の `..` (`Beta{count: 1, ..}`)．`box` のパターン (`let box beta = count;`, `Beta{box count, ..}`)．`macro` の定義 (`pub macro alpha($beta: expr) { $beta }`)．マクロのトークン列の `~` (`beta![~]`)．マクロの繰返しの区切の前後のコメント (`$($alpha: expr), /* beta */ *`)．複数のトークンを並べた繰返しの区切を，入力のエラーとする (`$($alpha: expr) beta count *`)．型の名前でない接尾辞を伴うリテラルを，１つのリテラルとして読む (`beta!(10px, 1.5px, "count"_item)`)．文の位置の，Rust の言語仕様がブロックを伴う式とする式，`try` のブロック及び波括弧のマクロの呼出の後の，`.`, `?` 以外の演算子と開き括弧を，前の式の続きでなく次の文の先頭のトークンとして読む (`if alpha {} \|\| beta()`, `alpha! { beta } *count += 1;`)．`async`, `gen` のブロックの後の `(`, `[`, `-`, `*`, `&`, `\|`, `<`, `..` を，次の文の先頭でなく式の続きとして読む (`async { alpha }(beta)`, `gen { alpha } - beta`)．`async`, `gen` のブロックの後に区切を挟まずに次の文・腕が続く形を，入力のエラーとする (`async { alpha } beta();`)．Rust の言語仕様がブロックを伴う式とする式と `try` のブロックを本体とする `match` の腕の後の `&&` を，次の腕のパターンの先頭として読む (`match alpha {&&0 => {} &&1 => beta()}`)．ネストしたコメントの開きに続く `/` を，次の開きの始まりとしても読む (`/*//**/ alpha */`)．原文の先頭の `#!` に空白とドキュメントコメント以外のコメントを挟んで続く `[` を，処理系を指定する行の本文でなく，内部属性の開きとして読む (`#! [deny(warnings)]`)．`unsafe extern` のブロックの項目の修飾子の `safe`, `unsafe` (`unsafe extern "C" {pub safe static ALPHA: i32;}`)． | `test_data/golden/rust/macro_token_narrow`，`test_data/golden/rust/attribute_inner_file_head`，`test_data/golden/rust/macro_token_symbols`，`test_data/golden/rust/number_normalize`，`test_data/golden/rust/macro_definition_boundaries`，`test_data/golden/rust/coverage_item_pattern_forms`，`test_data/golden/rust/break_operand_forms`，`test_data/golden/rust/range_operand_forms`，`test_data/golden/rust/comment_type_argument_edges`，`test_data/golden/rust/error_keyword_statement_start`，`test_data/golden/rust/block_statement_end`，`test_data/golden/rust/comment_delimiter_letters`，`test_data/golden/rust/macro_repetition_separators`，`tools/verify_grammar_extensions.py` の Rust のテストケース |
| tree-sitter-kotlin 0.4.0（コミット d6af96d） | 上位型のコンストラクターの，型の後の改行・コメントを跨ぐ実引数（`class Box: Alpha` の次の行の `(1)`）．文の位置の分解宣言を先頭の要素に `val` / `var` が在る場合だけに限り，`data[key] = value` と `(item) = value` を代入として読む．`if`, `else` の本体の中の代入 (`else if(c) p.r = null`) を，`if` 式を左辺とする代入でなく代入の文として読む．上位型の関数の型の，`by` を伴う `suspend`・括弧と，括弧の中の `suspend`・括弧 (`suspend () -> T by action`, `(suspend () -> T)`)．上位型の委譲の二項式の後の `{` を，最後の被演算子の末尾のラムダでなく，宣言の本体の開始として読む (`class Box : Beta by alpha + count {}`)．ラムダの仮引数と関数の型の，改行の後の `->`（`val alpha = { beta` の次の行の `-> beta }`）．改行とコメントの後の `;` を，コメントの前の文の終わりとして読む（`beta()` の次の行の `/* count */; count()`）．`if` の本体と `else` の間の `;` (`if(a) b(); else c()`) と，制御文の空の本体の `;` に同じ行で続く文 (`while(a); b()`)．`for` の次の行の文を，本体として読む（`for(item in items)` の次の行の `use(item)`）．ラベルとアノテーションを任意の順に伴う繰返し (`alpha@ @Beta while(count) {}`, `@Beta alpha@ while(count) {}`)．前置の単項演算子の式を左辺とする複合代入 (`-count += 1`)．改行の後の `{` を，宣言・制御構文の本体の開始又は前の呼出の末尾のラムダに当たる物を除き，次の文のラムダの開始として読む（`if(alpha) { beta() }` の次の行の `{ count() }`）．型の実引数を持つ呼出の対象を，前の演算子の式の全体でなく，直前の一次式と其の接尾辞の連なりとする (`alpha + beta<Gamma>()`)．型の実引数を持つ呼出の委譲の式の後の `{` を，宣言の本体の開始として読む (`class Alpha : Beta by gamma<Delta>() {}`)．比較の連なりを左から結合する (`alpha < beta < count`)．Kotlin が予約する語を，其の語を受理しない位置で識別子として読まず，入力のエラーとする (`val else = 1`)．`package`, `import` の見出に，区切を挟まずに同じ行で続く宣言 (`package alpha class Beta`, `import alpha.* class Beta`)．アノテーションに続く宣言のラベル (`@Alpha(1) beta@ val gamma = 1`)．アノテーションの名前に密着し，`val`, `var` で始まらない括弧への代入を，入力のエラーとする (`@Alpha(beta) = gamma`)．修飾名・型引数を伴う型の，参照の直前の `?` を，null 許容型の参照として読む (`alpha.Beta?::class`, `Alpha<Int>?::beta`)．通常のアクセスに続く `class` を，入力のエラーとする (`Alpha.class`)．`enum` と `class`，`companion` と `object` の間のアノテーション (`enum @Alpha class Beta`, `companion @Alpha object Beta`)．宣言の修飾子（ラベルの直後の語を除く）と宣言の語の後の改行（`data` の次の行の `class Alpha`，`object` の次の行の `Alpha {}`）． | `test_data/golden/kotlin/coverage_modifier_type_forms`，`test_data/golden/kotlin/comment_own_line_terminator`，`test_data/golden/kotlin/class_body_same_line_companion`，`test_data/golden/kotlin/empty_statement_control_body`，`test_data/golden/kotlin/for_body_next_line`，`test_data/golden/kotlin/loop_exit_targets`，`test_data/golden/kotlin/body_assignment_prefix_target`，`test_data/golden/kotlin/annotation_before_label`，`test_data/golden/kotlin/class_delegation_body`，`test_data/golden/kotlin/lambda_after_line_break`，`test_data/golden/kotlin/paren_forms`，`test_data/golden/kotlin/comparison_type_argument_list`，`test_data/golden/kotlin/definition_same_line`，`tools/verify_grammar_extensions.py` の Kotlin のコンストラクターの実引数・文境界・添字と括弧の代入・`if`, `else` の本体の中の代入・関数の型の上位型・改行の後の `->`・コメントの後の `;`・委譲の後の本体 |
| tree-sitter-swift 0.7.6（コミット 8af5c0e） | 改行の後に `(`, `[` が続く型引数を，非結合の比較の連鎖と，次の行へ続く呼出より先に，型引数として読む（`alpha.count<Beta>` の次の行の `(index).run()`）．属性の実引数の `where` の型制約．束縛の空タプルのパターン (`let () = alpha()`)．式の先頭に置ける語と同じ綴りの，タプルの要素と実引数のラベル (`(false: 1, if: 2)`, `alpha(await: 1, self: 2)`)．ディレクティブでない `#` で始まる行の前の文境界（`lazy` の次の行の `#/x/#`）．配列・タプルの先頭の要素と辞書のキーの空タプル (`[()]`, `((), 1)`, `[(): 1]`)，括弧・実引数・配列・辞書の要素の，型引数を伴う型の名前，関数型，存在型 (`(Box<Int>).self`, `(() -> Void).self`, `(alpha, any Beta)`) と，要素の型引数を伴う型の名前に付く `?`, `!` (`(Box<Int>?).self`, `measure(Box<Int>!)`)，型の前置の `nonisolated(nonsending)`，内容の無い行で始まる複数行の正規表現リテラルの，空の本体と開きの後の空白，型付クロージャーの仮引数の `Int!`，`if`, `guard`, `while` の `case` の後の，リテラルと範囲に限らない式パターン (`guard case alpha + 1 = count`) と，`for` の `case` と `catch` の後の式パターン (`for case 1...3 in counts {}`, `catch 1...3 {}`)，優先順位グループの関係の属性のカンマで並べた複数の名前，条件コンパイルの任意の名前の関数の条件 (`_endian(little)`)，条件の関数と同じ名前の単独のフラグ (`#if swift \|\| os`) と，条件の関数の実引数の末尾カンマ (`canImport(Box,)`)．宣言・列挙子の前の属性を囲む条件コンパイルを，`#if` だけを前の文とせず，全体で宣言の一部として読む（`let count = 1` の前の行の `#if A`, `@Alpha`, `#endif`）．マクロの呼出と其の属性・修飾子を，纏めて１つの宣言として読む (`@Alpha #make(1)`, `public #make(1)`)．ローカルの宣言の，`(unsafe)` を伴わない `nonisolated` (`nonisolated class Box {}`)，本文が `*` で始まる行コメント (`a + //* note`)，エラー領域に入る型の宣言の名前 (`class A { #if`)，識別子の先頭・後続の文字の範囲（`Box₂`, `€` 等を含み，`*`, `#` を含まない）と，前の行へ続く語の綴りで始まる行頭の名前 (`as_count`)．型の本体のメンバーの途中と関数のシグネチャの途中のブロックコメント (`let area = width /* note */ + height`, `func alpha() /* note */ throws {}`)．演算子の綴りの全体を１つの演算子とし，前置・中置・後置を，swiftc の字句解析と同じく両側の空白の有無から決める．改行，コメント，左の開括弧・区切子，右の閉括弧・区切子を空白に数え，左だけに空白が在れば前置，右だけに在れば後置，其の他は中置とする (`/Box.alpha`, `^\.name`, `x ~ y`, `x++y`, `a ==/* note */ b`, `beta... == count`, `z^^`)．左に空白の無い `!`, `?` は１字ずつ後置とし，左に空白が無く `.` の続く演算子も後置とする (`alpha?!`, `x??==y`, `x^^.b`)．直前の文を終えれる位置では，行頭の前置の演算子を，次の文の先頭とする（`notify()` の次の行の `\|\|flag`, `^flag`, `??x`）．コメントと正規表現リテラルの開きは，演算子の綴りに含めない (`a*/* c */(1)`, `-/beta/`)．外部スキャナーでは，前又は中に改行を持つブロックコメントに続くトークンの前も，改行の直後と同じく文境界を判定する（`/* note */ -1` を新しい文の前置の演算子として読む）．型の後の改行に続く `async let`, `async var` と，`(`, `[`, `.` が続く `async` を，関数の型の一部でなく次の文の始まりとして読む（`let alpha: (Beta)` の次の行の `async let count = delta()`, `async(count)`）．制御文の見出の `try`, `await`, `unsafe`, `consume`, `copy` の，重ねた物を含む被演算子の後の `{` を，Swift の公式の処理系 (swiftc) の構文解析の通りに，本体の開始か末尾クロージャーかに読む (`if try copy alpha { beta() }`, `if consume await alpha {}`, `if try alpha.contains { $0 } { beta() }`)．二項演算の右辺の `await` の被演算子と本体を分け，見出の呼出の末尾クロージャーと本体を読み分ける (`if alpha && await beta {}`, `if (x) { q } {} else { r }`)．マクロの呼出に続くメンバーの参照も，見出の中で末尾クロージャーを取る (`if #m(x).b { a() } { d() } else if #m(x).b { a() } { e() }`)．パック展開を重ねた見出の本体を，被演算子に含めない (`if repeat repeat x {}`)．最上位の `return`, `throw` を，関数内と同じく１つの文として読む (`return 1; f()`, `throw alpha`)．値としての物を含む `if`, `switch` と `defer` の閉じの `}` の後の改行に続く `.` を，次の文の先頭の暗黙のメンバーの式として読む（`if alpha { beta() }` の次の行の `.count()`）．文としての `#if`, `#elseif`, `#else`, `#endif`, `#warning`, `#error`, `#sourceLocation` の次の行の `{` を，次の文の先頭のクロージャーとして読む（関数内の `#endif` の次の行の `{ alpha() }()`）．実引数の括弧を持たない呼出の末尾クロージャーと，制御文の本体の次の行の `{` も，同じく次の文の先頭のクロージャーとして読む（`alpha {}`, `if alpha == 1 {}` の次の行の `{ beta() }()`）．二項演算の右辺の，`self`・名前・メンバーの参照・呼出に続く末尾クロージャーを，演算の全体でなく其の値の呼出に含める (`alpha == self {}`, `alpha == beta {}`)．見出の最後の値が末尾クロージャーを取れる制御文では，次の行の `{` を本体の開始とし，前の `{}` を其の末尾クロージャーとして読む（`if alpha {}` の次の行の `{ beta() }`）．`#warning`, `#error` の本文を，引用符の中の閉括弧と改行を含めて閉括弧迄とし，後に続くコメントを分けて読む (`#warning("alpha") /* note */`)．クロージャーの属性の次の行の `(` を，属性の実引数でなく仮引数の並びの始まりとして読む（`{ @Alpha` の次の行の `(beta) in count }`）．値を渡すアクセサーの本体で文を始める `yield` を，値を渡す文の開始として読み，次の行の前置の演算子の式も其の被演算子とする（`_modify` の中の `yield` の次の行の `&beta`）．其の他の `yield` を，名前として読む (`yield += 1`)．ネストした関数・クロージャー・`defer` の本体は，アクセサーの本体に含めない．修飾語の次の行の，実引数又はコメントの続く修飾語を，宣言を始める語と同じく，其の宣言の一部として読む（`nonisolated` の次の行の `final /* note */ class Box {}`）．実引数を伴う修飾語の次の行の宣言を，其の宣言の一部として読む（`package(set)` の次の行の `final var count = 1`）．アクセサーの修飾語を，次の行のアクセサーの一部として読む（`mutating` の次の行の `get { 1 }`）．`didSet`, `willSet` で始まる `{` を，初期値の式の末尾クロージャーでなく，プロパティーオブザーバーの並びの開始として読む (`var alpha: Beta = Gamma() {didSet { delta() }}`)．計算プロパティーの `init` と，`{` が続く `_read` を，アクセサーとして読む (`init(alpha) { beta = alpha }`, `_read { yield (alpha) }`)．`unowned` の実引数の周りの空白とコメント (`unowned( safe )`)．文のラベルとコロンの間の空白とコメント (`outer /* note */ : while alpha {}`)．仮引数の修飾語 `sending` の次の行の宣言を，別の文として読む（`sending` の次の行の `var count = 1`）．型変換の左辺の，型引数を伴う型の名前 (`Box<Int?> as Alpha`)．メンバーの参照が続く配列・辞書の形を，型でなく値として読む (`[Beta].self`)．修飾語と同じ綴りの名前の次の行の `as`, `is` を，型変換・型検査の演算子として読む（`lazy` の次の行の `as Int`, `is Int`）．先頭の `.` に続く `await`, `repeat`, `try` を，暗黙のメンバーの名前として読む (`.await(alpha)`)．前置の演算子の後の `unsafe` を，式の前に置く語でなく名前として読む (`-unsafe (alpha)`)．開始の無い範囲の被演算子を，他の前置の演算子の被演算子と同じ位置で終える (`..<(alpha - 1) == beta`)．範囲の演算子を，其れを受理しない位置でも１つの演算子として読む (`let..<limit`)．文と括弧の中の値の全体に付く後置の `?` を，他の後置の演算子と同じ式として読む (`(alpha?)`)．生文字列の，補間の後の空白とコメントの記号を本文として読み，補間の中の生文字列も受理する (`#"\#(alpha)  /* beta"#`, `#"\#(#"alpha"#)"#`)．生文字列の終わりを，開きと同じ数の引用符と `#` の並びで判定し，補間の後も同じ開きで判定する（`#"""` の本文の `"#`，補間 `\#(alpha)` の後の `"#`）．`\` と開きと同じ数の `#` に続く引用符を，本文として読む (`#"\#"#"#`)．１行の生文字列の補間の後の，閉じる前の改行，文のラベルの `default` (`default: while alpha {}`)，元の文法が予約語として列挙する語を名前に持つ型の宣言 (`struct let {}`)，型の本体の同じ行でブロックコメントだけに区切られた宣言 (`func alpha() {} /* note */ func beta() {}`) を，入力のエラーとする．`#` で囲まない正規表現リテラルの候補の内，文字クラスの外に対応する開きの無い `)` が在る形 (`/a)/`) と，閉じの `/` がコメントを始める形 (`/a//b`, `/a/* note */`) を，正規表現リテラルとして読まない．括弧で囲む型の `?`, `!` に続くメンバーの参照 (`(any P)?.none`, `(any P)!.name`)．関数型の仮引数の型に密着する `!` (`(Int!) -> Void`)．３つ以上の型の合成を，左から結合する並びとして読む (`Alpha & ~Copyable & Beta`)．型の次の行の `.Type`, `.Protocol`（`let alpha: (Beta)` の次の行の `.Type`）．括弧で囲む型，配列・辞書・省略可能の型のメンバーの型 (`(each Alpha).Element`, `beta as [Alpha].self`)．`as?`, `as!` の直後のコメント (`alpha as?/* note */Beta`)．宣言・型が続かない位置の `macro`, `any`, `some` を，名前として読む (`macro()`, `[any: some]`)．タプルの要素と列挙子の引数の束縛をパターンに含め，予約語と同じ綴りの列挙子も名前として読む (`for case (let alpha, 1) in beta {}`, `if case (.case(let x), .true(let y)) = a {}`, `if case .case() = a {}`)．呼出にメンバーの参照が続く式パターン (`if case .self(x).y = z {}`, `if case (alpha { beta }).count = gamma {}`)．コメントの直後の三項演算子の `?` (`a/* c */? b : c`)．生文字列と拡張正規表現リテラルの前の前置演算子 (`-#"abc"#`, `-#/abc/#`)．複数行の文字列の行継続で，バックスラッシュに続く CRLF を１つの改行として読む． | `test_data/golden/swift/conditional_directive_forms`，`test_data/golden/swift/operator_forms`，`test_data/golden/swift/lambda_argument`，`test_data/golden/swift/custom_operator_and_macro_spacing`，`test_data/golden/swift/documentation_notation_anchors`，`test_data/golden/swift/contextual_keyword_operand`，`test_data/golden/swift/header_paren`，`test_data/golden/swift/comment_expression_operator_anchors`，`test_data/golden/swift/case_pattern_paren_space`，`test_data/golden/swift/coverage_role_forms`，`test_data/golden/swift/statement_separator_member`，`test_data/golden/swift/infix_operator_next_line`，`test_data/golden/swift/comment_class_member_middle`，`test_data/golden/swift/documentation_header_default_value`，`test_data/golden/swift/statement_bracket_next_line`，`test_data/golden/swift/condition_effect_operand`，`test_data/golden/swift/lambda_attribute_next_line`，`test_data/golden/swift/range_postfix_member`，`test_data/golden/swift/string_comment_like_text`，`test_data/golden/swift/optional_expression_statement`，`test_data/golden/swift/error_range_operator`，`test_data/golden/swift/comment_operator_lexical_directive_function`，`test_data/golden/swift/comment_operator_lexical_directive_multiline_argument`，`test_data/golden/swift/comment_operator_lexical_raw_multiline_call`，`test_data/golden/swift/comment_operator_lexical_raw_string`，`test_data/golden/swift/custom_postfix_operator`，`test_data/golden/swift/inheritance_colon`，`test_data/golden/swift/loop_exit_targets`，`test_data/golden/swift/paren_type_default_roles`，`test_data/golden/swift/return_control`，`test_data/golden/swift/paren_forms`，`tools/verify_grammar_extensions.py` の Swift の構文の拡張・後置演算子・制御文の見出・行継続・列挙子のパターン・優先順位グループの関係・条件コンパイル・識別子の文字・修飾語の次の行の宣言・前置の演算子・コメントに接する演算子・改行の後のブロックコメントに続く前置の演算子・型の次の行の宣言・ディレクティブの次の行のクロージャー・生文字列の補間の後の改行・正規表現リテラルの終わり |
| tree-sitter-php 0.26.0 | PHP 7 迄の変数の波括弧の添字 (`$s{0}`, `$this->buffer{$i}`)．開始タグ `<?=` に続く，カンマで並べる式 (`<?= $alpha, $beta ?>`)．開始タグ `<?php` の直後に空白，改行及び入力の終わりの何れも無い形を，入力のエラーとする (`<?phpnew Alpha();`)．`#` の行コメントの本文の先頭の `?` (`#?alpha`)．行コメントの中の，`?` が続いた後の終了タグ (`// alpha??>`)．`print`, `yield`, `yield from` の項を，`and`, `or`, `xor` の前迄とする (`print $alpha and $beta;`)．`yield` と `from` の間の，１つの半角スペース以外の空白とコメント (`yield /* c */ from alpha();`)．補間を含むヒアドキュメントの，本文の行の先頭の `#`, `//` を，コメントでなく本文として読む．地の文の先頭と，先頭の空白・改行の後の `//`, `/*` をコメントでなく，`?>` を終了タグでなく，地の文として読む (`// <b><?= $alpha ?></b>`, `?><b><?= $alpha ?></b>`)．名前付の実引数の名前の `list` (`alpha(list: 1)`)．参照を返すメソッドの名前の予約語 (`public function &print() {}`)．トレイトのメソッドの名前と別名の予約語 (`use Alpha {print as list;}`)．クラスの定数の名前の `static` (`const static = 1;`)．関数の名前の `readonly` (`function readonly() {}`, `readonly()`)．型の綴りの，参照する関数・クラスの名前 (`bool($alpha)`, `String::alpha()`, `catch(string $beta)`)．グループのインポートの，１つの名前と区切の間の空白 (`use App \{Alpha};`)． | `test_data/golden/php/coverage_expression_member_forms`，`test_data/golden/php/close_tag_terminator`，`test_data/golden/php/short_tag_markup`，`test_data/golden/php/comment_question_mark_close_tag`，`test_data/golden/php/error_open_tag_word`，`test_data/golden/php/comment_hash_question_mark`，`test_data/golden/php/paren_word_operator_operand`，`test_data/golden/php/heredoc_comment_like_tail`，`test_data/golden/php/namespace_use`，`test_data/golden/php/class_member_forms`，`test_data/golden/php/text_end_tag`，`tools/verify_grammar_extensions.py` の PHP のテストケース |
| tree-sitter-javascript 0.25.0 | JSX の本文と属性の文字列の文字参照に為らない `&`．JSX のタグ・属性・名前空間・メンバーの名前の予約語 (`<class default='a' />`)．JSX の自己終了タグと終了タグの，記号の２字の間の空白とコメント (`<alpha / >`, `<alpha>beta< / alpha>`)．再エクスポートの属性 (`export {alpha} from "beta" with {type: "json"};`)．取込元の次の行に置く，インポートと再エクスポートの属性（`import alpha from "beta"` の次の行の `with {type: "json"};`）．宣言の開始以外の `using` の識別子 (`using = alpha;`, `using(alpha);`, `using[0] = 1;`)．古典スクリプトの行頭と，改行を含むブロックコメントの後に在る，演算子の位置の HTML 風コメントの閉じ `-->`．改行を含むブロックコメントの後の行の `--` を，新しい文の前置の更新として読む．改行を含むブロックコメントの後の `=`, `;` を，前の行の宣言・文の続きとして読む（`let alpha /* beta` の次の行の `gamma */ = 1;`）．タグ付テンプレートの不完全なエスケープシーケンス (`` f`\unicode` ``)．行頭の，`in`, `instanceof` で始まる識別子 (`in2 = 1;`) と，`in`, `instanceof` を名前とするクラスのメンバー (`in = 1;`) を，前の行に続く演算子と分けて読む．JSX の属性の文字列の中の `<!--`, `-->` を，HTML 風コメントでなく文字列の本文として読む．括弧で囲む任意の式のデコレーター (`@(a ?? b)`)．私的な名前と予約語の名前のメンバーを参照するデコレーター (`@a.#b`, `@a.delete(1)`)．修飾子 `accessor` を伴うクラスのフィールド (`accessor alpha = 1;`, `static accessor beta;`)．文の先頭とアロー関数の本体の `{` を，オブジェクトリテラルでなくブロックの開きとして読む (`{ a: b }`, `a = () => { b: c };`)．実引数の並び，オブジェクトリテラル及びオブジェクトの分割代入の空の要素を，入力のエラーとする (`f(a,,)`, `({a,, b})`, `let {a,,} = b;`)．文とクラスのメンバーの終わりを，ECMA-262 の文法と自動セミコロン挿入の規則の通りに読み，コメントの中の改行も同じ改行とする（`debugger` の次の行の `(alpha).beta();`，`count++` の次の行の `[alpha].beta();`，フィールドの `delta` の次の行の `*epsilon() {}`，`export default class {}` の次の行の `[alpha].beta()`）．`await` の後に `(` が続く形を，呼出とも `await` の式とも読める時は，`await` の式として読む (`async alpha => await(alpha)`)．`for` の初期化の `using`, `await using` の宣言 (`for(using alpha = beta(); gamma; delta()) {}`)．無名の関数・クラスの既定のエクスポートを，本体で終わる宣言として読む (`export default class {} /alpha/.test(beta)`)．取込の元の名前，再公開の元の名前及び公開する名前の予約語 (`import {if as alpha} from "beta";`, `export {alpha as class};`)．`undefined` を名前とする，ラベルと，括弧の無いアロー関数の仮引数 (`undefined: alpha();`, `undefined => 1`)． | `test_data/golden/javascript/await_regex_async`，`test_data/golden/javascript/jsx_space_expression`，`test_data/golden/javascript/export_from_line_break`，`test_data/golden/javascript/comment_line_break_continuation`，`test_data/golden/javascript/variable_declaration_top_level`，`test_data/golden/javascript/comment_html_close_module`，`test_data/golden/javascript/comment_html_after_block`，`test_data/golden/javascript/comment_html_close_after_block`，`test_data/golden/javascript/parser_extensions`，`test_data/golden/javascript/statement_end_line_break`，`test_data/golden/javascript/comment_line_break_statement_end`，`test_data/golden/javascript/export_default_line_break`，`test_data/golden/javascript/paren_forms`，`test_data/golden/javascript/coverage_module_forms`，`test_data/golden/javascript/loop_body_label`，`tools/verify_grammar_extensions.py` の JSX の本文・JSX の名前・再エクスポートの属性・JSX のタグの記号・文脈依存の using・HTML 風の閉じ・トークンとデコレーター・ブロックの開き・`accessor` のフィールド・並びの空の要素 |
| tree-sitter-typescript 0.23.2 | テンプレートリテラル型の本文のエスケープシーケンス（`` `\${string}` `` 等）を，値のテンプレート文字列と同じエスケープのトークンとして読む．TypeScript, TSX の文脈依存の予約語 `abstract`, `accessor`, `using` の識別子 (`abstract;`, `using = alpha;`, `using(alpha);`)．`using`, `await using` の宣言の，型注釈とカンマで並べる複数の束縛 (`using alpha: Beta = count, delta = total;`)．`using`, `await using` の宣言を `for` の見出の初期化に置く形 (`for(using of = alpha;;) {}`)．束縛のパターンの識別子 `await` (`var {alpha: await} = beta;`, `var [...await] = beta;`)．クラス・型の本体の，名前の後の改行に `(` が続くメソッドと，改行で終わる `accessor` 等の名前のフィールド．型の後の改行に続く `<` を，型引数でなく次のメンバー・文の始まりとして読む（`beta: number` の次の行の `<Total>(count: Total): void`）．`as`, `satisfies` の型の後の改行に続く `(`, `[` を，呼出・添字でなく次の文の始まりとして読む（`h = b as T` の次の行の `(c);`）．型引数の中の `import` の型問合せ (`f<typeof import("x")>(y)`)．タグ付テンプレートの型引数 (`` tag<Box>`x` ``)．型だけの再エクスポート (`export type * from "x";`, `export type * as ns from "x";`)．再エクスポートの属性 (`export {alpha} from "beta" with {type: "json"};`)．取込元の次の行に置くインポートの属性（`import alpha from "beta"` の次の行の `with {type: "json"};`）．改行を含む囲みのコメントの後の再エクスポートの属性を，入力のエラーとする（`from "beta" /*` の次の行の `*/ with {}`）．`require` を読むインポートの再エクスポート (`export import alpha = require("beta");`)．TSX の本文と属性の文字列の文字参照に為らない `&`．TSX の自己終了タグの `/` と `>` の間の空白とコメント (`<Alpha / >`)．`as`, `satisfies` を関係演算子と，`await` と型変換 `<T>x` を単項演算子と，後置の `!` をメンバーアクセスと同じ強さで結合する (`a \|\| b as T`, `await a as T`, `a \|\| b! > c`)．型引数の適用と，型引数を持つ呼出・タグ付テンプレートの対象を，前置・二項の演算子を含まない左辺の式とする (`-f<T>`, `await f<T>(x)`, `` a + f<T>`x` ``)．型引数の並びとも比較とも読める `<` から `>` 迄を，後のトークンに依る tsc の判定の通りに読む（`count = create<Total>` の次の行の `total();`，`alpha<beta>[count]`）．型引数の適用に為らない `<`, `>` を比較として読む (`a < b > -c`, `f < typeof a(), B > (y)`)．型の合併・交差の `\|`, `&` の位置の `\|\|`, `&&` を，入力のエラーとする (`type A = b \|\| c;`)．`import` の型の配列・添字・型引数と，其れを対象とする型演算子・残余の要素・丸括弧 (`import("x").A[]`, `keyof import("x").A<T>`, `[...import("x").Beta]`)．型仮引数の変性の修飾子 `in`, `out` (`interface Alpha<in Beta, out Count, in out Total> {}`)．フィールドの修飾子の，`static` / `abstract`, `override`, `readonly` / `accessor` の此の順の併用 (`abstract override readonly a: T;`, `static accessor a: T;`)．`static`, `abstract`, `readonly` の後の `declare` (`static declare alpha: Beta;`)．クラスの静的なインデックスシグネチャ (`static [alpha: string]: Beta;`)．`as`, `satisfies`, `of` を名前とする，`var`, `let`, `const`, `using` の束縛，型の別名，名前空間及び `async` のアロー関数の仮引数 (`let as = alpha;`, `for(let as of beta) {}`, `type as = Beta;`, `async as => as`)．省略できる仮引数の `?` の後のコメント (`(alpha? /* beta */: Total) => alpha`)．条件演算子の `?` の前の，改行に続く囲みのコメント（`alpha` の次の行の `/* beta */ ? count : delta`）．タグ付テンプレートの不完全なエスケープシーケンス (`` f`\unicode` ``)．行頭の，`in`, `instanceof` で始まる識別子 (`in2 = 1;`) と，`in`, `instanceof` を名前とするクラス・型のメンバー (`in: C;`) を，前の行に続く演算子と分けて読む．JSX の属性の文字列の中の `<!--`, `-->` を，HTML 風コメントでなく文字列の本文として読む．括弧で囲む任意の式のデコレーター (`@(a ?? b)`)．私的な名前のメンバーを参照するデコレーター (`@a.#b`)．文の先頭とアロー関数の本体の `{` を，オブジェクトリテラルでなくブロックの開きとして読む (`{ a: b }`, `a = () => { b: c };`)．実引数の並び，オブジェクトリテラル及びオブジェクトの分割代入の空の要素を，入力のエラーとする (`f(a,,)`, `({a,, b})`, `let {a,,} = b;`)．型問合せの `?.` を，入力のエラーとする (`type A = typeof b?.c;`)．文とクラス・型のメンバーの終わりを，TypeScript の公式の処理系 (tsc) の構文解析の通りに読み，コメントの中の改行も同じ改行とする（`let alpha` の次の行の `+beta;`，`count++` の次の行の `(alpha).beta();`，フィールドの `delta` の次の行の `*epsilon() {}`，`let alpha: Beta` の次の行の `.5.count();`）．`let` の次の行の束縛のパターン（`let` の次の行の `{alpha} = beta;`）．名前の後の改行に続く名前空間の本体（`namespace Alpha` の次の行の `{ beta(); }`）．`asserts` の対象の後の改行に続く `is`（`asserts alpha` の次の行の `is Beta`）．マッピング型の型引数の，文脈依存の予約語の名前 (`{[type in keyof Alpha]: Beta}`)．名前の無い抽象クラスの既定のエクスポート (`export default abstract class {}`)．型引数を伴う式の省略可能な呼出 (`alpha<number>?.(1)`)．小数点で始まる数の前の `?` を，条件演算子として読む (`a ?.5 : b`)．型を始める語の内の束縛名に使える物又は型を省いた分割代入を仮引数とする関数型 (`(any) => boolean`, `(unknown) => void`, `({a}) => void`)．値の型を省いたマッピング型 (`{[key in string]}`, `{[Key in Alpha]-?}`, `{[Key in Alpha]+?}`)．識別子として使える文脈依存の語の内，型の演算子（`infer`, `keyof`, `readonly`, `unique`）でない物の，型の名前 (`(type)[]`, `type Alpha = abstract;`, `as.Alpha`, `satisfies<Beta>`, `(alpha: Beta) => asserts`, `class Alpha extends Beta<declare> {}`)．型を始める語と，`...` に続く予約語の，タプルの要素の名前 (`[string: Alpha, new?: Beta, ...this: Gamma[]]`)．`as` を名前とする，修飾子を伴う仮引数 (`constructor(private as: Total) {}`)．`from` を名前とする，型だけのインポートの束縛 (`import type from from "alpha";`, `import type from = require("alpha");`)．`type` を名前とするエクスポート (`export {type, type as alpha};`)．仮引数の名前に使える語を対象の名前とする型述語 (`(keyof: unknown) => keyof is A`, `(asserts: unknown) => asserts is Total`)．抽象メソッドのデコレーター (`@alpha abstract beta(): Total;`)．`as`, `satisfies` の型の後の改行に続く `<` を，型引数でなく比較として読む（`alpha as Beta` の次の行の `<count`）．`new` を，式の識別子としては読まない (`const a = new;`)．`for` の `of` の左辺の，`using`, `await using` の束縛と，`using` を名前とする変数 (`for(using alpha of beta) {}`, `for(using of beta) {}`)．`infer`, `is`, `keyof`, `unique` を名前とする値と仮引数 (`(infer \|\| alpha) && beta`, `(is: Alpha) => is is Beta`)．型問合せの対象の `type` (`(typeof type)[]`)．型を表す語で始まる限定名 (`number.Alpha`)．修飾子の語を値の名前とする，括弧の中の式 (`(override - 1)`)．無名の関数・クラスの既定のエクスポートを，本体で終わる宣言として読む (`export default class {} /alpha/.test(beta)`)．型引数の適用を左辺とする代入 (`alpha<Beta> = count`)．取込・公開の元の名前の `typeof` (`import {typeof as alpha} from "beta";`)．`undefined` を名前とする，ラベルと，括弧の無いアロー関数の仮引数 (`undefined: alpha();`, `undefined => 1`)． | `test_data/golden/typescript/class_heritage_paren`，`test_data/golden/typescript/template_literal_type_escape`，`test_data/golden/typescript/contextual_keyword_identifier`，`test_data/golden/typescript/contextual_keyword_pattern`，`test_data/golden/typescript/comment_declaration_anchors`，`test_data/golden/typescript/paren_forms`，`test_data/golden/typescript/misread_generic_declaration`，`test_data/golden/typescript/tagged_template_type_argument`，`test_data/golden/typescript/coverage_type_forms`，`test_data/golden/typescript/instantiation_paren_binary`，`test_data/golden/typescript/parser_extensions`，`test_data/golden/typescript/export_let_line_break`，`test_data/golden/typescript/instantiation_line_break`，`test_data/golden/typescriptreact/entity_split_comment`，`test_data/golden/typescriptreact/attribute_quote`，`test_data/golden/typescriptreact/paren_forms`，`test_data/golden/typescript/statement_end_line_break`，`test_data/golden/typescript/namespace_line_break`，`test_data/golden/typescript/operand_line_break`，`test_data/golden/typescript/comparison_type_argument_narrow`，`test_data/golden/typescript/comment_line_break_statement_end`，`test_data/golden/typescript/type_forms`，`test_data/golden/typescriptreact/coverage_statement_forms`，`test_data/golden/typescriptreact/coverage_type_forms`，`test_data/golden/typescript/control_body_brace`，`test_data/golden/typescriptreact/type_forms`，`test_data/golden/typescript/async_arrow_parameter_space`，`tools/verify_grammar_extensions.py` の TypeScript, TSX のテストケース |
| tree-sitter-ruby 0.23.1 | Ruby が予約する語を，其の語を受理しない位置で識別子として読まず，入力のエラーとする (`alpha = end`)．本体の節の，`rescue` の後だけに置く `else` と最後に置く `ensure` の順に合わない物と，`when`, `in` の節の無い `case` を，入力のエラーとする (`def alpha; beta; else; count; end`, `case alpha; end`)．メソッドの仮引数と本体の中の `BEGIN` と，其のメソッドの中の特異クラスの本体に在る物を除く，クラス・モジュールの定義及び定数を `=` の左辺又は `for` の変数に置く代入を，入力のエラーとする (`def alpha; Beta = 1; end`)．`<<` を，値の後と，空白を挟まない名前の直後では，ヒアドキュメントの開始でなくシフトの演算子として読む (`@alpha <<~beta`, `alpha<<beta`)．`self`，インスタンス変数，クラス変数，グローバル変数及び文字列リテラルの後に，括弧の無い実引数を読まない (`@alpha [1]`, `@alpha -1`, `"alpha" [1]`)．括弧の無い実引数だけに読める物を，入力のエラーとする (`@alpha 1`, `@alpha (1)`)．文字列リテラルの補間を重ねた時も，各補間と文字列リテラルの終わりを其々の開始に対応付けて読む（`"#{"#{alpha}"}"` を重ねた形）．ASCII の外の文字を含むヒアドキュメントの語 (`<<~終`)．定数の綴りのセッターの名前 (`def Beta=(count)`, `alias Beta= count=`)．実引数を取れない値の後の，空白・行継続を挟む `::` に依る定数の参照 (`@alpha ::Beta`)．垂直タブ・改ページ文字を空白とし，括弧の無い実引数を取れる名前と其れ等の後の `<<` を，ヒアドキュメントの語が続く時は，シフトの演算子でなくヒアドキュメントの開始として読む．`self`, `super` を名前とするメソッドの定義と，其の代入のメソッドの名前 (`def self; 1; end`, `def self=(alpha)`)．ヒアドキュメントの終わりを，語だけの行と，`<<-`, `<<~` の語の前に空白だけを置く行に限る（`<<EOS` の本文の `#{alpha}EOS`）．括弧の無い呼出を代入する文（代入を連ねる物を含む）の，後置の `rescue` に続く，ブロックを伴う物を含む括弧の無い呼出 (`alpha = beta 1 rescue beta 2`)．`return`, `break`, `next` に密着する括弧を値の式の括弧とし，続くメンバーの参照も値に含める (`return(-a).b`)．`for` の対象の，パターンの判定と括弧の無い呼出 (`for alpha in beta in Total do`, `for alpha in beta 1 do`)．代入の右辺の展開に続く `/`, `<<` を，除算・シフトの演算子でなく，正規表現リテラル・ヒアドキュメントの開始として読む (`alpha = */beta/`, `alpha = *<<EOS`)．式だけを本体とするメソッドの定義の，本体の括弧の無い呼出 (`def alpha = beta [1]`)．範囲の演算子の後の `/` を，空白が続く時も正規表現リテラルの開始として読む (`alpha../ beta/`)． | `test_data/golden/ruby/shift_operator_spacing`，`test_data/golden/ruby/argument_lead_constant`，`test_data/golden/ruby/heredoc_end_line`，`test_data/golden/ruby/method_body_constant_error`，`test_data/golden/ruby/parser_extensions`，`test_data/golden/ruby/jump_value_paren_space`，`test_data/golden/ruby/case_subject_pattern_test`，`test_data/golden/ruby/parameter_delimiter_forms`，`test_data/golden/ruby/heredoc_forms`，`test_data/golden/ruby/range_regex_end`，`tools/verify_grammar_extensions.py` の Ruby のテストケース |
| tree-sitter-python 0.25.0 | Python 2 の exec 文のコードの位置の呼出・属性参照・添字・二項式 (`exec alpha() in scope`)．型エイリアスの文の左辺を名前と型仮引数に限り，其れ以外の `type` に続く文 (`type(x).attr = 1`, `type(z)[0] = 2`) を式文として読む．式の並びの `*` の被演算子を，括弧・リテラル・呼出・算術式を含む `or_expr` の全体として読み (`for p in *(a), b:`, `y = *f(x), *a + b`)，其れより弱い演算 (`y = *a or b, c`) は受理しない．置換フィールドの式の後の `:=` を，代入式でなく `=` で始まる書式指定の始まりとして読む (`f"{alpha:=10}"`)．丸括弧で囲む式の全体が，カンマを伴わない１つの要素の展開である物を，入力のエラーとする (`(*alpha)`)．型引数を伴う型のメンバーに続く型引数 (`alpha: beta[gamma].delta[int]`)． | `test_data/golden/python/exec_expression`，`test_data/golden/python/annotation_forms`，`test_data/golden/python/starred_expression_operand`，`test_data/golden/python/annotation_value_custom`，`tools/verify_grammar_extensions.py` の Python の exec の式・`*` の被演算子 |
| tree-sitter-html 0.23.2 | 文字参照に為らない本文の生の `&` と，本文の `>`，タグ・コメント・宣言・処理命令の何れも始めない本文の `<` (`I <3 you`)．`<%` から `%>` 迄のサーバー側のタグ (`<%= alpha %>`) を，本文では中の字に依らず本文として読み，開始・終了タグの中の引用符で囲む値の外では，中の `>` でタグを閉じずに，其の全体を１つのエラー領域に含める．囲む引用符と同じ引用符を中に持つサーバー側のタグを含む属性値 (`<a title="u <%= f("x", "y") %> v">`)．XHTML の XML 宣言 (`<?xml version="1.0" encoding="UTF-8"?>`)．本書 5.3.2 の内容を文字として読む範囲の中の `<` で始まる本文 (`<xmp>a</Box  >b</xmp>`, `<div><textarea>a</div  >b</textarea></div>`)．HTML の空要素でない開始タグの末尾の `/>` を，要素の自己終了でなく開始タグの終わりとして読む (`<div/>a</div>`, `<script src="a.js"/></script>`)．外来内容と，XML としての契約の範囲の `script`, `style` の自己終了 (`<svg><style/></svg>`)．終了タグの無い儘ファイルの末尾に達する `script`, `style` の要素 (`<script>alpha();`)．外来内容の中に置く HTML の内容に在る，外側の要素の終了タグを，外側の要素の閉じとして読まない (`<div><svg><desc></div></desc></svg></div>`)．開始タグを省いた `head`, `body`, `html` の終了タグ (`<title>a</title></head><p>b</p></body></html>`) と，其の前で終了タグを省いた要素の閉じ (`<p>a</body>`)．`option` の次の `option`, `optgroup`, `hr`，`optgroup` の次の `hr`，及び `thead`, `tbody`, `tfoot`, `tr`, `td`, `th` の次の `thead`, `tbody`, `tfoot` の開始タグに依る，終了タグを省いた要素の閉じ (`<select><option>a<option>b</select>`, `<table><tr><td>a<tbody>`)．終了タグを省いた子を持つ要素の次の要素に依る，両方の閉じ (`<ul><li><p>a<li>b</ul>`)．次の開始タグに依る此等の閉じは，HTML の構文解析が同じ開始タグで閉じる場合に限る．要素の名前の `.`, `_` 及び ASCII の外の文字 (`<alpha_beta>`)．`script`, `style` の要素を，名前の後に空白，`/`, `>` の何れかが続く終了タグだけで閉じる (`<script>alpha</scripts></script>`)． | `test_data/golden/html/inline_boundary`，`test_data/golden/html/xhtml_self_closing`，`test_data/golden/html/raw_content_end_tag_text`，`test_data/golden/html/nonvoid_self_closing`，`test_data/golden/html/xhtml_raw_self_closing`，`test_data/golden/html/script_eof_after_sibling`，`test_data/golden/html/style_eof_after_sibling`，`test_data/golden/html/text_less_than_sign`，`test_data/golden/html/server_tag_text`，`test_data/golden/html/server_tag_void_element`，`test_data/golden/html/server_tag_attribute_value`，`test_data/golden/html/coverage_erroneous_end_tag`，`test_data/golden/html/optional_end_tags`，`tools/verify_grammar_extensions.py` の HTML の本文の `<`・サーバー側のタグ・開始タグの省略・終了タグの省略・`script`, `style` の自己終了と末尾 |
| tree-sitter-scss 1.0.0 | キーフレームの小数・指数付の数値とカンマで並べる位置，擬似クラスの引数の属性セレクターの引用符内の空白，変数の `!default`, `!global`，`@use`, `@forward` の `as`, `show`, `hide`, `with` の節，名前空間付の `@include`，アット規則の関数の条件，ネストしたセレクターと擬似クラスの引数の先頭の結合子，本体の前のセレクターの末尾の結合子・カンマと，連続する結合子（先頭に結合子の在る形を含む）(`.navbar-nav > {li{color:red;}}`, `.a, .b, {}`, `a + > b`, `> b + > c`, `+ > b`)，１つの記法の結合子 `>>>` (`.alpha >>> .beta`)，括弧の並びの末尾カンマ・空の並び．数値の指数の `+` (`1e+1%`)，属性セレクターの大文字・小文字の指定 (`[alpha="x" i]`)，`@extend` の ID セレクター・プレースホルダーセレクター・カンマで並べる対象・擬似クラスを伴う対象・`!optional` (`@extend #eta;`, `@extend .alpha,.beta;`, `@extend .alpha !optional;`)，空の実引数・仮引数の並び，仮引数の既定値・`@include` の実引数・丸括弧と角括弧の要素の空白で並べる値 (`(1 2,3 4)`, `[1px 2px 3px 4px]`)，`@return`, `@each`, `@debug`, `@warn`, `@error` の文と補間の空白・カンマで並べる値 (`@return red($v),green($v);`, `#{0 1px 2px}`)，宣言の値の末尾カンマ (`b:c,d,;`)，`@forward` の `with` の `!default`，クラス・ID の名前の記号のエスケープと，１６進のエスケープの後の空白 (`.word\+tail`, `.\32 1unit`)，名前に含む ASCII の外の字 (`宋体`)，`not`, `and`, `or` の論理演算，前置の `+`, `-`, `/` (`(-$size)`)，剰余の `%`（右の名前・呼出・符号に密着する物を含む）と演算でない `%` (`$b % 2`, `1px%-1px`, `g(5px %g(4px))`, `#{$b * 2}%`)，単位に密着する `*`, `%`, `+`, `<` と，名前空間付の変数に密着する `*`, `/`, `%`, `+` 及び比較の記号と，SCSS の値に空白を挟まずに続く数の前の `+`, `-` を，語の一部・次の値の符号でなく二項演算子として読む形 (`1em*$e`, `2px+$c`, `1px<2px`, `math.$pi>3`, `2px-3px`, `c(1)-1px`, `1+.5`)，値とマップのキーの二項演算を，乗除・剰余，加減，関係，等価の順に強く，同じ順位では左から結合する形 (`1 + 2 * 3`)，百分率の記号に密着する後の値を，単位の一部でなく別の値として読む形 (`50%auto`, `50%50%`)，変数・補間を右辺とする `/` (`$b/$c`, `12px/#{$c}`, `2/math.$b`)，演算子に密着する，補間を含む文字列 (`6/"y#{$beta}"`, `a+"y#{$beta}"`)，補間と `-` に続く色 (`(#{$beta}-#ABC)`)，色でないハッシュの語と，補間が密着するハッシュの語 (`#eta`, `#fff-`, `#abc-#{$b}`)，関数の名前付の実引数と可変長の仮引数・展開する実引数 (`$args...`)，空の宣言 (`;;`)，メディア条件の範囲の比較 (`(1px < width < 3px)`)，条件の特性の名前の変数・補間・関数とカンマで並べる特性の値 (`(#{$a}-width:b)`)，変数・一般の括弧の条件と大文字の論理演算子 (`($a)`, `(screen and a:b,c)`, `AND`)，補間を含む名前の関数・ID セレクター・プレースホルダーセレクター・擬似要素 (`alpha-#{$alpha}(1)`, `##{$a}-b`) と補間に続く名前の断片，補間を含む属性の名前 (`[#{$a}]`, `[data-#{$a}="x"]`)，属性・擬似クラス・全称セレクターに密着する補間と全称セレクターに密着する要素の名前 (`select[multiple]#{$v}`, `*a{b:c;}`)，`&` に続く数字と補間の前のハイフン (`&-1`, `&-#{$b}`)，子孫セレクターの先頭のアンダースコア・`%`・エスケープ・ASCII の外の字と，空白の後のコメントに密着する先頭 (`.a _b`, `.a %b`, `a /* c */*`)，値の中のアットキーワード，関数の実引数と値の中の CSS の成分値と波括弧の囲み (`if(sass($a):1;else:2)`)，数値の直後の点 (`1.`)，未知のアット規則の前置部の値・記号・角括弧を含む名前・セレクターの並び・特性の条件と括弧の中のネストしたセレクター (`@apply b-[10px];`, `@container (max-width: 820px)`, `@custom-selector :--alpha .beta;`, `@custom-variant dark (&:is(.dark *));`)，CSS の `@function` の仮引数と，仮引数・戻値・`attr()` の型 (`@function --alpha(--beta <length>,--gamma:1px) returns <length>`, `attr(data-a type(<length> \| <color>),0px)`, `attr(data-a type(*))`)，アットキーワードの名前のエスケープと数字，引用符で始まらない `url()` の中身と，其の中の補間・閉括弧を含む引用符の対 (`url(data:image/png;base64,...)`, `url(//c/#{$d}.e)`, `url(c"d)e")`)，引用符・コメント・括弧・補間・`url()` の中に `{`, `;` を含むネストした擬似クラスのセレクターと宣言，ブロック・ファイルの末尾の区切の無いアット規則の文と，変数・補間を含む名前の宣言 (`a{@include alpha}`, `@if $a == 0 {$a:0}`, `a{b-#{$c}:d}`)，空白・コメントを挟む重要指定と大文字を含む重要指定 (`! important`, `!IMPORTANT`)．補間を含むキーフレームの名前と，文字列のキーフレームの名前 (`@-o-keyframes #{$name}`, `@keyframes alpha-#{$name}`, `@keyframes "alpha"`)，キーフレームの並びの中のアット規則・ミックスインの読込・変数の宣言 (`@content;`, `@include alpha;`, `$count:2;`)，`@include` の本体のキーフレームの位置（`from`, `to` に百分率が続く並びを含む）(`@include a{0%{b:c;}50.5%,to{b:c;}}`, `@include a{from,50%{color:red}}`)．マップのキーと値の対 (`(1 + 2:3, alpha beta:4)`)，旧来の `*` を前置するプロパティーの名前 (`*zoom:1;`)，値の無いプロパティーの宣言 (`--b: ;`)，プロパティーのネスト (`font:{weight:700;}`)，`@at-root` の補間を含むセレクター・セレクターの省略・外す規則の指定 (`@at-root .a #{&} b`, `@at-root{b{c:d;}}`, `@at-root (without:media)`)，`@each` の３つ以上の変数 (`@each $a,$b,$c in (1,2,3)`)，`@for` の `to` (`@for $i from 1 to 3`)，`@include` の名前と実引数の間の空白 (`@include alpha (1);`)，`@include` の本体の仮引数の節 (`@include alpha using ($a) {}`)，`@import` のカンマで並べる対象と条件の併用 (`@import "a.css" layer(b) supports(display:flex) screen,print;`)，`@scope` の境界のセレクター (`@scope (.alpha) to (.beta)`)，擬似クラス・擬似要素の引数の中のセレクターと，An+B の空白・補間・`+n`・`of` のセレクター (`a:not(b:not([c]):not(d))`, `a:nth-child(n + 3)`, `alpha:nth-child(+n + 3)`, `a:nth-child(2n + 1 of .c,.d)`, `a:nth-child(n-2 of .a)`, `a:nth-child(even of .a)`)．係数と定数項を，密着する時もコメントを挟む時も１つの和として読み，`of` 以下のセレクターを和に含めない (`a:nth-child(2n-1 of .b)`, `a:nth-child(2n/* c */+1)`)．接頭辞の無い名前空間のセレクター (`\|alpha`, `[\|alpha]`, `alpha \|beta`)，値の直後の行コメント (`@if $a // c`)，文字列の中の，１６進のエスケープを終える改行，文字列の末尾の `\\` と，補間の中の引用符と引用符・波括弧を含むコメント (`"\\"`, `"#{"c"}"`, `"#{/* " */1}"`)，CSS の文字列の `#{` を，補間でなく本文として読む形 (`content:"#{"`)，スタイルシートの最上位の CDO・CDC (`<!-- a{color:red;} -->`) と，カスタムプロパティーの値の先頭の CDO・CDC (`--alpha:-->;`)．条件のカスタムプロパティーの空の値と，波括弧で囲む値と，式として読めない値 (`@container style(--alpha:){}`, `@supports (--alpha:{b:c}){}`, `@container style(--alpha:.b){}`)，アット規則の前置部の関数の呼出に空白を挟んで続く `/` (`@alpha beta(gamma) /delta;`)，アット規則の前置部の角括弧を含む名前の中の，空白を含む引用符の対 (`@apply bg-[url('/a b.png')];`)．スタイルシートの先頭の，`---` の行から次の `---` 又は `...` の行迄のメタデータを，後の規則と分けて入力のエラーとする．クラスの名前に括弧が続く文を，前後の宣言と分けて入力のエラーとする (`a{b:c;.d(e)}`)．カスタムプロパティーの値の，波括弧の囲みと，式として読めない成分値の並び (`--alpha:{beta:count};`, `--alpha : {beta:count};`, `--a: > -2;`, `--x:(a;b);`)．値の中の `//` を行コメントの始まりでなく値の字として読む (`--a: // b;`)．`@else if` の別綴りの `@elseif` と，`@content` の実引数 (`@content($alpha);`)．CSS のアット規則の名前と，アット規則の節の語の，大文字を含む綴り (`@KEYFRAMES alpha {FROM {}}`, `@for $alpha FROM 1 THROUGH 3 {}`)．アット規則の前置部の，丸括弧の囲みと，囲みに続く斜線を含む名前 (`@apply bg-(--alpha)/[0.5];`) と，前置部の呼出の特性の対 (`@container style(color: red) {}`)．宣言・変数・条件の特性の値と実引数の，呼出・括弧・色・変数に密着し，補間以外の値が続く `/` を，語の始まりでなく左結合の除算として読む (`var(--alpha)/var(--beta)`, `var(--a)/var(--b)/var(--c)`, `$a/1px`)．前のセレクターに密着する `&` (`a& b {}`, `&& {}`)．`selector(…)` の実引数を，`@supports` の条件の他，読込の条件と `if()` の `supports()` の条件でも，名前の大文字と小文字を区別せずにセレクターの並びとして読み，値の中では `selector` を通常の関数の名前又は実引数を伴わない名前として読む (`@import url(alpha.css) supports(selector(:hover));`, `@supports SELECTOR(a:hover) {}`, `@layer selector;`, `a{x:selector(c)}`)．変数の名前と，変数・関数・ミックスインの名前空間と其の別名に含む，ASCII の外の字とエスケープを，識別子の字として読む (`$beta色`, `色.$beta`, `色.abs(-1)`, `@include 色.a;`, `@use "sass:math" as m\61 ;`)．アット規則の前置部の，囲みに続く `/` と `#{` を，囲みを左辺とする除算でなく，前置の `/` と補間として読む (`@alpha beta(gamma)/#{$delta};`)．アット規則の前置部の，斜線に続く名前の無い `#` を，語として読む (`@alpha beta/# gamma;`)．実引数の中の，式として読めない丸括弧の中を成分値の並びとして読み，其の後の `+` を二項演算子として読む (`expression((b = c.d ? e.f : g.h) + "px")`)．丸括弧の値の後の，空白を挟んで数に密着する `+` を，数の符号でなく二項演算子として読む (`(1) +1`)．名前の無いハッシュと其れに続くハッシュと名前を１語として読む (`--beta:##123456`)．キーフレームの名前に続く前置部 (`@-webkit-keyframes animate .t`)．`@extend` の型セレクターに付く擬似クラスの引数 (`@extend a:b(c);`)．関数の名前と開括弧の間にコメントを挟む形を，値の中，`@import` の条件，未知のアット規則の前置部で，名前と括弧の値に分ける (`c /* k */(1)`, `@custom-variant dark (&:is/* k */(.a));`)．単位付の数の後の `/` に続く `url()` (`1px/url(//b)`)．`if()` の `style()` の条件の，式として読めないカスタムプロパティーの値 (`if(style(--a:.b):1;else:2)`)．メディア条件の値で補間に密着するハッシュと補間 (`1#{$b}##{$a}-b`)．`@for` の数と `to`, `through` の間のコメント (`1/* c */to 3`)． | `test_data/golden/css/combinator_pseudo`，`test_data/golden/css/has_relative_selector`，`test_data/golden/css/string_values`，`test_data/golden/scss/module_rule_forms`，`test_data/golden/scss/nesting_mixin`，`test_data/golden/scss/number_operator`，`test_data/golden/scss/number_unit_operator`，`test_data/golden/scss/unit_sign_boundary`，`test_data/golden/scss/argument_modulo_call`，`test_data/golden/scss/interpolated_operand`，`test_data/golden/scss/mixin_empty_paren`，`test_data/golden/css/stylesheet_forms`，`test_data/golden/css/declaration_body_unlimited`，`test_data/golden/css/custom_variant_prelude`，`test_data/golden/css/comment_url`，`test_data/golden/scss/data_uri`，`test_data/golden/css/important_spaced`，`test_data/golden/scss/keyframes_interpolated_content`，`test_data/golden/css/coverage_prelude_text`，`test_data/golden/css/cdo_cdc_token`，`test_data/golden/css/function_parameter_type`，`test_data/golden/css/namespace_no_prefix`，`test_data/golden/css/nth_positive_coefficient`，`test_data/golden/css/string_hash_brace`，`test_data/golden/css/unknown_prelude_component`，`test_data/golden/scss/coverage_role_forms`，`test_data/golden/scss/coverage_selector_value_forms`，`test_data/golden/scss/coverage_interpolation_sequence`，`test_data/golden/scss/nested_property`，`test_data/golden/css/repeated_combinator`，`test_data/golden/scss/url_joined_string`，`test_data/golden/css/value_type_syntax`，`test_data/golden/scss/trailing_comma_closers`，`test_data/golden/scss/coverage_control_query_forms`，`test_data/golden/css/keyframes_string_name`，`test_data/golden/scss/extend_interpolated_target`，`test_data/golden/scss/modulo_signed_operand`，`test_data/golden/scss/hash_text`，`test_data/golden/scss/interpolated_hash_text`，`test_data/golden/scss/attached_comparison`，`test_data/golden/scss/if_function_clauses`，`test_data/golden/scss/interpolated_property_last`，`test_data/golden/scss/interpolated_attribute_name`，`test_data/golden/scss/include_content_parameter`，`test_data/golden/scss/deep_combinator`，`test_data/golden/css/condition_empty_value`，`test_data/golden/css/custom_property_cdo_cdc`，`test_data/golden/css/prelude_call_slash`，`test_data/golden/css/prelude_quoted_group`，`test_data/golden/css/front_matter`，`test_data/golden/scss/front_matter`，`test_data/golden/css/error_class_call`，`test_data/golden/scss/error_region_block_end`，`test_data/golden/css/custom_property_spaced_colon`，`test_data/golden/scss/custom_property_spaced_colon`，`test_data/golden/scss/elseif_clause`，`test_data/golden/scss/content_argument`，`test_data/golden/css/condition_custom_property`，`test_data/golden/css/call_division`，`test_data/golden/css/nesting_selector_position`，`test_data/golden/css/selector_function_name`，`test_data/golden/css/coverage_prelude_colon`，`test_data/golden/scss/loop_word_boundary`，`test_data/golden/scss/variable_without_value`，`test_data/golden/scss/coverage_interpolation_adjacency`，`test_data/golden/css/custom_property_value_tokens`，`test_data/golden/scss/custom_property_value_tokens`，`test_data/golden/css/custom_property_mark_comment`，`test_data/golden/scss/custom_property_mark_comment`，`test_data/golden/css/comment_value_paren`，`tools/verify_grammar_extensions.py` の SCSS の成分値・空の宣言・重要指定・url トークン・範囲の条件・末尾の文・キーフレーム・スタイルシートの構文・実引数の丸括弧・関数の名前・An+B・名前空間 |

---

# 附属書 B（参考）規約と本仕様の対応

本附属書は，規約の各節に対応する本仕様の規定を示す．規定は本文が定め，本表は参照の為の一覧である．「—」は，其の節を対象とする自動整形の規定又は静的解析の警告が本仕様に無い事を表す．対応する規定が在る節でも，本仕様が扱う範囲は其の節の一部である場合が有る．

| 規約の節 | 自動整形の規定 | 静的解析の警告（本書 9.2.3） |
|---|---|---|
| 2.1 文字コードと改行コード | 本書 5.1, 7.4 | — |
| 2.2 include / import と using namespace | 本書 6.7 | `UsingNamespace` |
| 2.3 ヘッダーガードとマクロ | — | `ConstantMacro` |
| 2.4 ファイル名 | — | — |
| 3.1 インデント | 本書 7.3 | `NestingDepth` |
| 3.2 本体と括弧の配置 | 本書 7.2，行分割仕様 1.2 | — |
| 3.3 行長と改行 | 本書 2.4，行分割仕様第１章〜第３章 | — |
| 3.4 空行 | 本書 2.2, 4.2.1, 7.3 | — |
| 3.5 空白の原則と演算子 | トークン間空白仕様 2.1, 2.6 | — |
| 3.6 コロンと区切記号の前後の空白 | トークン間空白仕様 2.1, 2.2, 2.3 | — |
| 3.7 括弧・制御語・キーワードの前後の空白 | トークン間空白仕様 2.4, 2.5 | — |
| 3.8 言語固有の構文の空白 | トークン間空白仕様 2.1, 2.4, 2.5, 2.6, 2.7, 3.4 | — |
| 3.9 リテラルと補間の空白 | トークン間空白仕様 3.1 | — |
| 3.10 JSX, JSON, HTML, CSS の空白 | トークン間空白仕様 2.1, 2.2, 2.3, 3.2, 3.3 | — |
| 3.11 ポインター・参照・const の位置 | 本書 6.2，トークン間空白仕様 2.6 | — |
| 3.12 末尾カンマ・セミコロンの記述と選択 | 本書 6.2，行分割仕様 2.4, 3.3 | — |
| 4.1~4.4 命名 | — | — |
| 5.1 型とクラスの設計 | — | — |
| 5.2 メンバー・関数の順序と可視性 | — | `AccessOrder`, `ExplicitAccess`, `MemberOrder` |
| 5.3 関数の宣言と定義形式 | 本書 6.2, 6.6.2，行分割仕様 3.3 | — |
| 5.4 return の明示 | 本書 5.7, 6.6 | `MissingReturn`, `UnreachableReturn` |
| 6.1 １度のみ使う値の直接記述 | — | `ImmediateReturnVariable` |
| 6.2 一括宣言 | 本書 6.7，行分割仕様 3.1 | — |
| 6.3 制御文での即時束縛 | — | — |
| 6.4 不変束縛の優先 | 本書 6.2, 6.3 | — |
| 6.5 コンパイル時定数 | — | — |
| 6.6 遅延初期化・静的初期化 | — | — |
| 7.1 型の明示と推論の制限 | — | `InferredType`, `AnyType`, `DeclarationType`, `ParameterType`, `ReturnType` |
| 7.2 型ヒント・null 安全 | — | — |
| 7.3 整数型の符号選択 | — | — |
| 7.4 キャスト | — | `CStyleCast` |
| 7.5 数値リテラル | 本書 6.2 | — |
| 7.6 文字列の引用符 | 本書 6.2 | — |
| 7.7 真偽値リテラル | 本書 6.2 | — |
| 7.8 NULL と nullptr | — | — |
| 8.1 if / else | 本書 6.5, 7.2，行分割仕様 3.2, 3.3 | — |
| 8.2 if の平坦化と条件の結合 | — | `MergeIf` |
| 8.3 switch / match / when / case | 本書 7.2, 7.3，行分割仕様 3.3 | — |
| 8.4 for / while / do-while | 本書 6.2, 6.5, 7.2，行分割仕様 3.2 | — |
| 8.5 内包表記 | — | — |
| 8.6 goto・ラベル付 break / continue | 本書 7.3 | `JumpUsage` |
| 8.7 try / catch / finally | 本書 7.2，行分割仕様 3.2 | — |
| 8.8 エラー処理 | — | — |
| 9.1 式の簡約 | — | — |
| 9.2 項の順序 | — | — |
| 9.3 括弧 | 本書 6.2, 6.4 | — |
| 9.4 比較演算子の選択 | 本書 6.2 | `NullishComparison`, `ComparisonBoundary` |
| 9.5 ０判定 | — | `ZeroComparison`, `JsxNonzeroCondition` |
| 9.6 真偽値の反転 | — | `BooleanNegation` |
| 9.7 増減演算 | 本書 6.2 | `UnitAssignment`, `UnusedPostfix` |
| 9.8 シフト演算と逆数乗算 | — | — |
| 9.9 クランプ | — | — |
| 9.10 三項演算子 | 本書 6.4.1 | — |
| 10.1 言語固有の必須事項 | — | — |
| 10.2 JSON | 本書 3.1, 6.2 | — |
| 10.3 HTML 構造 | 本書 6.2 | — |
| 10.4 CSS / SCSS | 本書 6.2 | — |
| 11.1 コメントの基本 | 本書 8.3 | — |
| 11.2 コメント形式 | 本書 8.3, 8.5 | — |
| 11.3 セクションコメント | — | — |
| 11.4 ドキュメントコメント | 本書 8.1, 8.4, 8.5 | `MissingDocumentation`, `DocumentationSummary`, `DocumentationParameter`, `DocumentationReturn`, `DocumentationNotation`, `DocumentationItemForm`, `DocumentationName` |
| 11.5 宣言グループ | — | — |
| 11.6 ステップコメント | — | — |
| 11.7 返戻コメント | — | `MissingReturnComment` |
| 11.8 行末・文中コメント | 本書 8.5.3 | — |
| 11.9 不要なコメントの禁止 | — | — |
| 11.10 JSX, useEffect のコメント | 本書 8.1.1 | — |
| 12.1 日本語の記述 | — | — |
| 12.2 漢字表記 | — | — |
| 12.3 ら抜言葉 | — | — |
| 12.4 複合名詞の送仮名省略 | — | — |
| 12.5 全角・半角の使分 | 本書 5.1, 8.3 | — |
| 12.6 空白の配置 | 本書 8.3 | — |

---

© 2026 Fugo Shimizu
