// 読取方式と実行時設定の共有型
#pragma once

#include "../Core/SyntaxRole.hpp"
#include "../Util/Lang.hpp"
#include "../Util/SourceEncoding.hpp"
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

enum class BoolNameSource : uint8_t {Literal, Macro, Shadow}; // 真偽値名の判定の供給元 // 予約されたリテラル // 前処理のマクロ // 有効範囲の遮蔽
enum class OpaqueByteScope : uint8_t {None, Comment, Content, All}; // 宣言の無い不正な UTF-8 のバイトを不透明な文字として受理する位置（後の値程広い，其の外は保護領域とする） // 受理しない // コメント・埋込ドキュメントと埋込データ // 文字列・文字・コメント・逐語の内容と地の文・属性値 // 全ての位置
enum class LiteralDelimiter : uint8_t {Fixed, LineWord, Paired, Repeated}; // 区切の種類（先頭は既定値） // 固定長 // 行頭語 // 対応１文字 // 連続数

// 引用又は専用区切毎の入口の読取事実
struct LiteralReading {
	std::string_view Open; // 開きの固定のテキスト（長い開きを先に登録する）
	std::string_view Close; // 固定の閉じ・対応区切の開きと其の閉じの並び又は行頭の語を囲む引用符
	std::string_view Escape = "\\"; // 次の１文字を逃がす記法（空なら逃がさない）
	LiteralDelimiter Delimiter = LiteralDelimiter::Fixed; // 閉じを定める方法
	bool CanCrossLine = false; // 物理行を跨げるか
};

enum class PrefixTypePart : uint8_t {None, Operand, Operator, Prefix, Weak, Wrapper}; // 誤読した前置型の修復時の役割 // 対象外 // 被演算子 // 外側の前置語 // 内側の前置語 // 結合の弱い型 // 内側の前置型

// 自動の文終端を挿入するトークンと，区切を受ける構文の入力側の定義
struct AutomaticTerminatorReading {
	bool IsHost = false; // 直接子の間と末尾へ文終端を置けるか
	bool IsToken = false; // 後の改行で文終端を挿入するトークンか
	bool IsWholeToken = false; // 内部の子を別のトークンとして読まないリテラルか
};

enum class WideBomReading : uint8_t {Reject, Decode, Opaque}; // UTF-16, UTF-32 の BOM を持つ入力の読み // 見送る // BOM のエンコーディングでデコードする // BOM を含む全てのバイトを不透明な文字として読む
enum class ShebangArgument : uint8_t {None, Optional, Required}; // 起動オプションの引数の読取 // 引数無 // 同じ語の残りだけ // 同じ語の残り又は次の語
enum class StmtEndRun : uint8_t {Any, None, Spaced}; // 文を挟まずに文末区切を重ねる記法 // 制限無 // 重ねれない（区切は文の後に１つだけ置ける） // 空白を挟めば重ねれる（密着した区切は別のトークン）

// 起動オプションの読取情報
struct ShebangOptionReading {
	std::string_view Name; // 起動オプションの名前
	ShebangArgument Argument; // 引数を消費する条件
	std::string_view Separators = {}; // 長い名前の引数又は制限の無い引数を始める字
	std::string_view ArgumentChars = {}; // 同じ語で個数を制限して読む引数の字（空なら残りの全体）
	uint8_t ArgumentLimit = 0; // 同じ語から読む引数の字の最大数
};

// 入力修復へ渡す Ruby のローカル名の導入構造
struct RubyLocalBindings {
	enum class Kind : uint8_t {None, Assignment, Match, Name, Named, Pair, Params, Reference, Sequence}; // Ruby のローカル名の導入構造 // 導入無 // 左辺 // パターン // 名前 // 名前付仮引数 // キーと値 // 仮引数と例外変数 // 既存値の参照 // ネストした並び
	static Kind ReadKind(const std::string_view Name); // Ruby のローカル名の導入構造の取得関数
};

// 入力のトークン・構文解析と投影だけが参照する文法の読取規則
struct ReadingRules {
	std::vector<RubyLocalBindings::Kind> LocalBindingKinds; // 文法の記号毎のローカル名の導入構造（空なら適用無）
	std::string_view RegexMatchOperator; // 左辺の正規表現の捕捉名を束縛する照合演算子
	std::string_view RegexOptions; // 正規表現のグループ内で切り替えるオプションの字
	char RegexExtendedOption = '\0'; // 空白と行コメントを無視する拡張モードのオプション
	std::string_view RegexCommentOpen; // 正規表現のコメントグループの開き
	std::vector<PrefixTypePart> PrefixTypes; // 前置型の誤読を修復する文法の記号毎の役割（空なら修復しない）
	std::string_view MisparsedCmpLeadChars = {}; // 読み違えた比較の断片に続く字の候補
	bool HasCommentDocContent = false; // コメントをドキュメントの内容として保持する
	EncodingRegistry DeclaredEncodings = EncodingRegistry::None; // 宣言のエンコーディングでデコードする処理系の名前の登録（`None` なら宣言で読みを変えない）
	OpaqueByteScope OpaqueBytes = OpaqueByteScope::None; // 宣言の無い不正な UTF-8 のバイトを受理する位置
	WideBomReading WideBom = WideBomReading::Reject; // UTF-16, UTF-32 の BOM を持つ入力の読み（`Opaque` の文法は UTF-8 の BOM も除かず内容として読む）
	std::string_view BomEncodingName; // UTF-8 の BOM と共存出来る宣言の正準名（空なら BOM との組で制限しない）
	std::string_view EncodingNameJoiners; // 宣言の名前でハイフンへ揃える字（空なら大小文字だけを揃える）
	std::vector<std::pair<std::string_view, std::string_view>> EncodingNamePrefixes; // 接尾辞を含む宣言の名前を処理系の正準名へ対応させる接頭部
	std::vector<std::pair<std::string_view, std::vector<std::string_view>>> EncodingLabels; // 正準名と Encoding Standard のラベル（空ならラベルを照合しない）
	size_t EncodingPrescanBytes = 0; // バイト列の宣言を読む先頭の範囲（零なら行コメントだけを読む）
	bool HasMarkupEncodingPrescan = false; // タグと属性を走査して先頭のエンコーディング宣言を読むか
	std::string_view EncodingElementName; // 先頭の範囲でエンコーディングを指定する要素の名前
	std::string_view EncodingCharsetAttribute; // エンコーディングのラベルを直接指定する属性の名前
	std::string_view EncodingContentAttribute; // メディア型と共にエンコーディングを指定する属性の名前
	std::string_view EncodingPragmaAttribute; // メディア型の属性の値をエンコーディングの指定とする事を宣言する属性の名前
	std::string_view EncodingPragmaVal; // メディア型の属性の値をエンコーディングの指定とする宣言の値
	std::vector<std::pair<std::string_view, std::string_view>> EncodingPrescanReplacements; // ASCII の宣言から得たエンコーディングを実際の読みに対応させる組
	std::vector<std::pair<std::string_view, std::string_view>> MetaEncodingReplacements; // `meta` 要素だけに適用するエンコーディングの対応
	std::string_view EncodingBytePrefix; // 厳密なバイト列で宣言を識別する先頭記法
	std::string_view EncodingByteSuffix; // 厳密な宣言のラベルを閉じるバイト列
	bool HasSingleLineEncodingHeader = false; // エンコーディング宣言を原則として先頭行だけで読む
	bool HasConditionalSecondLineEncoding = false; // 先頭行のコメントを条件に２行目のエンコーディング宣言を読む
	std::string_view ShebangInterpreterName; // シバンの起動オプションを読む処理系の名前（空なら読まない）
	char ShebangEncodingOption = '\0'; // 原文のエンコーディングを指定する起動オプション
	std::vector<std::pair<char, std::string_view>> ShebangEncodingNames; // 起動オプションの１文字の値とエンコーディングの正準名
	std::string_view ShebangFlagOptions; // 同じ語の後続オプションへ進む引数無の名前
	std::vector<ShebangOptionReading> ShebangOptions; // 原文のエンコーディングの指定を探す時に消費する他の起動オプション
	bool HasHaltedData = false; // 実行停止の宣言より後を解釈しないデータとして持つ
	std::string_view HaltCallName = {}; // 実行停止を宣言する呼出の名前
	std::string_view TrailingDataMarker = {}; // 行頭単独のマーカーの直後から始まる逐語データ（空なら無）
	bool ShouldReadLoneCrAsNewline = true; // 単独の CR を行の終わりとして読む
	std::vector<std::string_view> UnicodeLineSeparators{}; // 改行として読む Unicode の区切のテキスト
	bool HasOuterText = false; // コードの前後に逐語の地の文を持つ
	bool HasTemplateTags = false; // 地の文の中のタグにコードを持つテンプレートとして読む（Ruby の ERB）
	const Core::KindDef *TemplateBoundaryKind = nullptr; // テンプレートの地の文と其の両側のタグの区切を表し，改行の有無を整形で選ぶか，改行を持つ儘にするタグを開く境界の種別
	const Core::KindDef *FlatTemplateBoundaryKind = nullptr; // テンプレートの地の文と其の両側のタグの区切を表し，改行を持たない儘にするタグを開く境界の種別
	const Core::KindDef *OpenlessTemplateBoundaryKind = nullptr; // テンプレートの地の文と其の前のタグの区切を表し，後にコードのタグを開かない境界（コメントタグの前の地の文）の種別
	bool HasLimitedElementNameSerialization = false; // tree-sitter-html 0.23.2 が開いた要素名のシリアライズに上限を持つか
	bool CanMisreadCssLineComments = false; // 素の CSS の連続する斜線を SCSS の行コメントと読むか
	std::string_view CondCallName; // 条件と値の対を `;` で並べる関数の小文字の名前
	std::string_view ValueInterpolationOpen; // 値の位置でパーサーが誤読する補間の開始記号
	std::string_view ValueInterpolationClose; // 値の補間の終了記号
	bool HasEmbeddedScripts = false; // タグの中に別の文法のコードを持つ
	bool HasJsxText = false; // JSX の本文を読める文法を使う
	bool ShouldNormalizeLineCommentBreaks = false; // パーサーが本文と誤読する行コメントの１バイトの行境界を LF へ揃える
	bool ShouldMaskEscapedBackslashes = false; // 文字列のバックスラッシュを CSS のパーサーが読み違える
	bool CanSelectorCommentActAsSpace = false; // セレクター内のコメント其の物を空白として読む
	bool CanMisreadTemplateArgs = false; // 山括弧の式を型引数へ読み違え得る
	bool CanMisreadGenericCalls = false; // ジェネリック呼出を二項式へ読み違え得る
	bool CanMisreadTemplateDecls = false; // 型引数を持つ型の宣言を比較の式文へ読み違え得る
	bool CanMisreadCommandArgBoundary = false; // 括弧無の呼出引数の境界を読み違える
	bool HasKeywordClosedBlocks = false; // 語で本体を閉じるブロックを持つ
	bool CanMisreadCasts = false; // 二項式を型変換へ読み違える
	bool CanReadContextualTypes = false; // 文脈と型の束縛で推論指定を区別する記号を持つ（記号毎の投影の判定の対象の何れかが其の判定を要する）
	bool HasIndentBlocks = false; // インデントで本体の範囲を定める
	uint8_t SourceIndentTabWidth = 0; // 本体の所属を読む原文のタブの幅
	std::string_view IndentResetChars{}; // 原文のインデントを零へ戻す空白の字
	bool HasLineSensitiveBoundary = false; // トークン間の改行で読みが変わり得る
	bool CanReadUnicodeSpaces = false; // パーサーが Unicode の空白（Zs の字）をトークンの間の空白と読む（行頭・前置区切・トークンの間の判定に含める）
	bool ShouldRejectControlSpaces = false; // パーサーが垂直タブ・改ページをトークンの間の空白と読まない
	bool ShouldRejectExtraLeadingBom = false; // 最初の BOM に続く U+FEFF をソースのコードとして受理しない
	bool CanReadByteOrderMarkAsSpace = false; // トークン間の U+FEFF を空白と読む
	bool CanCommentLineSeparatorsEndStmts = false; // コメント内の行区切が文の境界に為り得る
	std::vector<std::string_view> CommentLineBreaks{}; // パーサーが読まず処理系がブロックコメントの中で行の区切と読むテキスト
	bool HasRestrictedLineWords = false; // 特定の語と後続の間に改行を置けない
	bool CanDeclSpanLines = false; // 名前・閉括弧の後の改行の後のトークンを，同じ宣言の続きと読める
	bool CanCommentBreaksSplitMembers = false; // パーサーがコメントの中の改行でもクラスのメンバーを分ける文法
	bool CanReadNameAsOperator = false; // 待機・産出の語の名前を，同じ行に語が続く時に処理系が演算子と読む
	std::string_view RestrictedLineArrow = {}; // 改行を直前に置けない矢印の記法
	std::string_view LeadingBinaryOperatorChars = {}; // 行頭で前の式へ結び得る演算子の文字
	std::string_view ExprContinuationChars = {}; // 後続の式を要求する記号の文字
	bool HasLeadingBinaryOperators = false; // 行頭の二項演算子を前の式へ結ぶ
	bool HasShortVarDecls = false; // 短い宣言で既存の束縛へ代入し得る
	bool HasCompositeHeaderExpr = false; // 複合リテラルが本体の開始と紛れる
	bool HasStructHeaderExpr = false; // 構造体の式が本体の開始と紛れる
	bool HasLambdaHeaderExpr = false; // 後置のクロージャーが本体の開始と紛れる
	bool ShouldRequireFunctionDeclarator = false; // 関数本体の前に関数宣言子又は其れを供給するマクロを要求するか
	bool HasPreprocMacros = false; // 前処理のマクロに依りトークンと宣言が変わる
	bool CanSpliceTrigraphs = false; // 三連字のバックスラッシュを行継続として読む
	BoolNameSource BoolNames = BoolNameSource::Literal; // 真偽値名の同一性を読む供給元
	std::vector<Core::Role> ParenthesizedDeclOwners{}; // 括弧付宣言を許す所有構文（空は所有構文を限定しない）
	std::unordered_set<std::string_view> PredefinedMacroNames{}; // 翻訳開始時に定義済の標準マクロ
	std::unordered_set<std::string_view> ConditionalMacroNames{}; // バージョン又は処理系に依り定義される標準マクロ
	Lang::SrcGoal SrcGoal = Lang::SrcGoal::Undetermined; // ソースの読みの目標
	bool IsInMarkup = false; // `<!--` から `-->` 迄を親のコメントとし，自身の字としない埋込内容か
	bool IsCommonJs = false; // 古典スクリプトの最上位の束縛を関数に包んで他のスクリプトと共有しない入力か
	std::string_view ScriptAwaitStandIn = {}; // 古典スクリプトの文法で読めるかを試す時に関数の外の待機の語と置き換える同じ長さの名前（空はモジュールと古典スクリプトを分けない文法）
	std::string_view ModuleAwaitStandIn = {}; // モジュールの文法で読めるかを試す時に関数の外の待機の語と置き換える同じ長さの単項の演算子
	std::vector<std::string_view> ModuleReservedNames{}; // 古典スクリプトの名前の内，モジュールの文法が予約する語
	std::string_view ModuleNamelessOperator = {}; // モジュールの文法が名前だけの被演算子を拒む単項の演算子
	std::string_view PlainValName = {}; // パーサーが値の語と読み，言語仕様が名前とする語
	bool HasArrowChainMisreads = false; // アロー関数の結合をパーサーが読み違える
	std::string_view EncodingLineIndent = {}; // 条件付で読む２行目のエンコーディング宣言の記号の前に置ける空白の字
	std::vector<AutomaticTerminatorReading> AutomaticTerminators; // 文法の記号毎の自動の文終端の成立条件（空なら無）
	Core::FormPart EmptyStmtDef{}; // 空の文の生成定義
	const Core::KindDef *MacroAttributeKind = nullptr; // 標準属性の効果を持たない宣言のマクロの種別
	const Core::KindDef *MacroItemKind = nullptr; // 未展開のマクロ呼出の項目（終端の無い物と，本体を従える物）の種別
	const Core::KindDef *MacroItemEndKind = nullptr; // 本体を従える未展開のマクロ呼出の直後の終端の種別
	bool CanMisreadSelectorCommentBoundary = false; // セレクター内のコメントと空白の境界を読み違える
	bool CanMisbindConstructionCallee = false; // パーサーが実引数の無い構築の後の後置の式と型引数の前の単項演算子を構築の外へ結ぶ文法
	bool CanMisreadSoftKeywordCalls = false; // パーサーが文脈上の語と同じ名前の呼出を其の語の文と読む文法
	std::string_view SoftKeywordCallHead = std::string_view(); // 修復候補の文の先頭の語（空なら本文で候補を絞らない）
	bool DoesMisbindEmbeddedBranches = false; // パーサーが閉タグで終える空の本体と其の後の枝を別の構文へ結ぶ文法
	bool DoesMisbindPostfixOperand = false; // パーサーが二項・前置の式の後の後置の式を式の全体へ結ぶ文法
	bool CanMisassociateOperators = false; // パーサーが前置の演算子の範囲と二項演算の優先順位を標準と異なって結ぶ文法
	bool CanRecoveryRestructureDoc = false; // エラーの回復がドキュメントの構造を組み直す（エラー領域の前後の境界を確定出来ない）文法
	bool CanAbsorbVerbatimOnError = false; // エラーの回復がヒアドキュメント・地の文等の逐語領域を取り込む文法
	std::string_view VerbatimStart = {}; // エラー領域で逐語本文の開始を探す記法
	bool CanMisreadCustomProperties = false; // パーサーがカスタムプロパティーの値と関数の中のコメントを規則・セレクターと読み違える文法
	bool CanAbsorbRulesIntoValComments = false; // パーサーが宣言の値の中の行コメントの後の行のセレクターと波括弧を宣言へ取り込む文法
	bool CanMisreadRuleArgs = false; // パーサーが規則の空の実引数又は閉括弧前の空白をエラーと読む文法
	std::string_view UrlFunctionHead = {}; // 関数内のコメントを誤読し得る値の開始記法
	std::string_view BoolNameHeader = {}; // 真偽値の名前の定義の状態を変えないインクルードのヘッダー名
	std::string_view CustomPropertyHead = {}; // カスタムプロパティーの名前の開始記法
	std::string_view NullDirectivePlaceholder = {}; // 空のディレクティブをパーサーへ渡す置換トークン
	std::string_view VariadicOptional = {}; // 可変長の実引数が在る時だけ置き換わるグループを表す名前
	std::vector<std::string_view> ModuleClauseWords{}; // パーサーが読めないモジュールの節の語
	std::string_view PropertySeparator = {}; // 宣言の名前と値を分ける記法
	std::vector<LiteralReading> Literals = {}; // 引用と専用区切の読取表
	std::string_view LineBoundInterpolationQuotes = {}; // 本文が物理行を跨げない引用では補間のコードも同行へ保つ引用符
	bool DoesCloseIndentBindInterpolation = false; // 閉じの前のインデントを，複数行の引用の補間を含む全ての行へ要求するか
	bool ShouldKeepInterpolationHead = false; // 複合補間の開始記号と値の先頭を密着させるか
	bool ShouldKeepInterpolationQuotes = false; // 補間内の引用符の変更で文法の要求を強めないか
	bool CanDropTokensOnRecovery = false; // パーサーがエラーの回復で子の間のトークンを落とす文法
	bool CanTolerateTrailingCommaError = false; // パーサーがエラーとする並びの末尾のカンマを受理する記法
	StmtEndRun RepeatedStmtEnd = StmtEndRun::Any; // 文を挟まずに文末区切を重ねる記法
	bool CanAdjoinRootDefs = false; // 最上位のアノテーションと変数以外の宣言の後に，改行も文末区切も求めない文法
	std::vector<bool> RejectedSyntax; // 共有する文法の記号毎の，指定した方言が受理しない構文
	bool HasSingleRootVal = false; // コメントを除いた最上位の値を高々１つ認める
	std::vector<std::string_view> RejectedIdentifiers{}; // パーサーが識別子と読むが，処理系が予約する語
	bool HasStrictStrEscapes = false; // 文字列の制御文字と桁の不足した Unicode のエスケープを拒む
	bool ShouldHaveFractionDigits = false; // 数値の小数点の後へ少なくとも１桁を求める
	bool CanQuoteNul = false; // 処理系が文字列の本文の NUL を受理する（パーサーは入力の終わりと読む）
	bool CanCommentNul = false; // 処理系がコメントの本文の NUL を受理する（パーサーは入力の終わりと読む）
	bool CanAcceptArrowOperand = false; // パーサーが処理系の拒むアロー関数の被演算子をエラーとしない文法
	bool CanAcceptContinuationComment = false; // パーサーが処理系の拒む行継続の後のコメントをエラーとしない文法
	bool CanAcceptStmtLineBreak = false; // パーサーが処理系の拒む括弧の外の文の途中の改行をエラーとしない文法
	bool CanAcceptVerticalTabSpace = false; // パーサーが処理系の拒むトークンの間の垂直タブを空白又は其の字だけのエラーと読む文法
	bool CanAcceptFormFeedSpace = false; // パーサーが処理系の拒むトークンの間の改ページを空白又は其の字だけのエラーと読む文法
	bool CanAcceptRootEmptyStmt = false; // パーサーが処理系の拒む最上位の空の文をエラーとしない文法
	std::vector<std::string_view> StmtWords{}; // マクロの置換本体の先頭で文を始める語
	std::vector<std::string_view> CondDirectives{}; // 条件を開くプリプロセッサーディレクティブの名前
	std::vector<std::string_view> CondPunctuators{}; // 条件とマクロの値の最長一致で読む複合の前処理トークン
	std::unordered_set<std::string_view> PrefixOperators{}; // 被演算子の前に置く単項の演算子の記号と語（増減を除く）
	std::vector<std::string_view> CondAlternativeDirectives{}; // 条件枝を切り替えるプリプロセッサーディレクティブの名前
	std::vector<std::string_view> InclusionDirectives{}; // 文法が一般のディレクティブと読む，別のファイルを取り込むプリプロセッサーディレクティブの名前
	std::unordered_set<std::string_view> InvariantCondNames{}; // 翻訳中に値の変わらない条件の名前と演算子
	std::string_view CondEndDirective = {}; // 条件を閉じるプリプロセッサーディレクティブの名前
	std::string_view DefDirective = {}; // マクロを定義するプリプロセッサーディレクティブの名前
	std::string_view UndefinitionDirective = {}; // マクロの定義を取り消すプリプロセッサーディレクティブの名前
	std::string_view LinkageHead = {}; // 前処理条件を跨ぐ連結指定の先頭の語
	std::string_view LinkageClose = {}; // 前処理条件を跨ぐ連結指定の閉じのテキスト
	std::string_view LinkageMarkerDirective = {}; // 連結指定をパーサーへ読ませるマーカー付ディレクティブの先頭
	std::vector<std::string_view> StrPrefixes{}; // 文字列の開きの前に置く接頭辞
	std::vector<std::string_view> RawStrPrefixes{}; // 区切の括弧で囲み行継続を取り消して読む生文字列の接頭辞
	std::vector<std::string_view> MacroRawStrPrefixes{}; // マクロの置換列で生文字列と読む接頭辞
	std::vector<std::string_view> UncertainRawStrPrefixes{}; // 引用の読みが方言で変わり得る接頭辞
	Lang::ID UncertainRawStrLang = Lang::Unknown; // 引用の読みが方言で変わり得る生文字列の境界を読む文法の言語（`Unknown` なら自身の文法で読む）
	std::vector<std::string_view> HashQuotePrefixes{}; // 井桁の並びで区切る生文字列の接頭辞（接頭辞の無い形は常に認める）
	std::vector<std::string_view> VerbatimStrPrefixes{}; // 行を跨げる逐語文字列の接頭辞
	std::string_view VariadicParam = {}; // 可変長マクロの仮引数を表す名前
	std::vector<std::string_view> HeaderNameDirectives{}; // ヘッダー名を引数に取るプリプロセッサーディレクティブの名前
	std::vector<std::string_view> ParsedDirectives{}; // 引数を解析するプリプロセッサーディレクティブの名前（其の他のディレクティブの引数とマクロの本体は生の本文）
	std::vector<std::string_view> ClauseWords{}; // 式を始めれない節・終端の語
	std::vector<std::string_view> SeparatingModifiers{}; // 後の改行でメンバーを区切る修飾語
	std::vector<std::string_view> JoiningModifiers{}; // 後の改行を跨いで次のメンバーへ掛かる修飾語
	std::vector<std::string_view> AccessorModifiers{}; // 後の改行を跨いで次のメンバーの名前へ掛かる修飾語
	std::vector<std::vector<std::string_view>> SameLineWords; // 文法の記号毎の，同じ行の後続へだけ掛かる語（空なら無，トークンの記号の物は文法が名前と読まない語）
	std::string_view IdentifierRawPrefix = {}; // 比較する識別子から除く生の接頭辞
	std::string_view IdentifierQuote = {}; // 比較する識別子を囲む引用記号
	std::string_view LabelPrefix = {}; // ラベルの名前の先頭に付く記号
	std::string_view LabelDefSuffix = {}; // ラベルの定義のトークンの末尾に付く記号
	bool ShouldDecodeIdentifierEscapes = false; // 識別子の中の Unicode のエスケープを字として読む
	bool ShouldRestrictBasicIdentifierEscapes = false; // 識別子のエスケープで基本文字を指せない
	bool ShouldIgnoreIdentifierFormatChars = false; // 識別子の比較で書式文字（一般カテゴリー `Cf`）を無視する
	std::string_view PreserveSpaceVal = {}; // 内部空白の保持を指定する属性値
	std::string_view NativeNamespaceVal = {}; // 同じ表示規則を持つ名前空間の属性値
	std::string_view MarkupEncodingAttribute; // HTML 統合点のエンコーディングを指定する属性名
	std::string_view EmbeddedModuleType; // モジュールを読む埋込の型
	std::string_view StyleRefElement; // 外部様式を参照する要素名
	std::string_view StyleRefAttribute; // 参照の用途を指定する属性名
	std::string_view StyleRefVal; // 外部様式の用途の語
	std::vector<std::string_view> EmbeddedScriptTypes{}; // 埋込の実行可能な内容の型
	std::vector<std::string_view> EmbeddedDataTypes{}; // 埋込の構造化された内容の型
	std::string_view RawTextEscapeElement = {}; // エスケープ状態を持つ逐語要素の名前
	std::string_view RawTextEscapeOpen = {}; // 逐語要素の中でエスケープ状態を開くテキスト
	std::string_view RawTextEndOpen = {}; // 逐語要素の終了タグを開くテキスト
	std::string_view RawTextNameTerminators = {}; // 逐語要素のタグ名の後に続く区切の字
	std::string_view RawTextPlainElement = {}; // エスケープ状態を持たない逐語要素の名前
	std::string_view EmbeddedStyleType = {}; // 埋込の様式の内容の型
	std::string_view EmbeddedTypeAttribute = {}; // 埋込の内容の型を指定する属性の名前
	std::string_view AttributeValQuotes = {}; // 属性値の外側を囲む引用符の字（在れば引用符の字は地の文とタグの名前にも現れ，属性の値の始まりだけがリテラルを開く）
	std::string_view ServerTagOpen = {}; // ドキュメントの外のコードを持つサーバー側のタグの開き
	std::string_view ServerTagClose = {}; // サーバー側のタグの閉じ
	std::vector<std::pair<std::string_view, std::string_view>> ServerTags{}; // 此の文法より前に別の処理系が綴りの儘読むサーバー側のタグの開きと閉じ（埋込の内容は親の並びで読む）
	Lang::ID EmbeddedScriptLang = Lang::Unknown; // 埋込の実行可能な内容の言語
	Lang::ID EmbeddedStyleLang = Lang::Unknown; // 埋込の様式の内容の言語
	Lang::ID EmbeddedDataLang = Lang::Unknown; // 埋込の構造化された内容の言語
	std::string_view StructuredDataTypePrefix = {}; // 構造化された内容の型の接頭辞
	std::string_view StructuredDataTypeSuffix = {}; // 構造化された内容の型の接尾辞
	std::unordered_set<std::string_view> MisboundBinaryOperators = {}; // 投影時に標準の優先順位へ結び直す二項演算子
	std::string_view InfixDeclarationWord; // 中置演算子の宣言を示す語
	std::string_view DefaultPrecedenceGroup; // 優先順位を省いた宣言のグループ名
	std::string_view PrecedenceAssignmentWord; // オプショナルチェーンへの代入の結合を示す属性名
	std::string_view PrecedenceAssociativityWord; // 結合性の属性名
	std::string_view PrecedenceHigherWord; // より弱いグループを列挙する属性名
	std::string_view PrecedenceLowerWord; // より強いグループを列挙する属性名
	std::unordered_map<std::string_view, int> PrecedenceAssociativities{}; // 結合性の語と左・非結合・右の値
	TSSymbol OperatorDeclarationSymbol = 0; // 利用者定義演算子の宣言の文法記号
	TSSymbol PrecedenceGroupSymbol = 0; // 優先順位グループの宣言の文法記号
	TSSymbol PrecedenceAttributeSymbol = 0; // 優先順位グループの属性の文法記号
	std::unordered_map<std::string_view, int> PrecedenceGroups{}; // 標準グループ名と共通の優先順位
	std::unordered_set<std::string_view> ReassociatedOperators = {}; // パーサーの結合を補う対象として優先順位を確定した演算子
	std::unordered_map<std::string_view, std::string_view> OperatorStandIns = {}; // パーサーが利用者定義と読む標準の演算子を同じ種類の二項式として読ませるテキスト
	bool IsSpace(const char32_t Point) const; // トークンの間の行内空白の判定関数
	bool IsJsxSpace(const char32_t Point) const; // JSX 本文の行内空白の判定関数
};
