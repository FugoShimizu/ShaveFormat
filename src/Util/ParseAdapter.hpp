#pragma once

#include "InputNormalizer.hpp"
#include "Lang.hpp"
#include "MarkupReferences.hpp"
#include "ParsedTree.hpp"
#include "TextEdit.hpp"
#include "../Core/OwnedInputRoutes.hpp"
#include <tree_sitter/api.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class LaidOutCode;

// 入力と解析結果の前方宣言
struct LiteralReading;
struct ParseInput;
struct ReadingRules;

enum class MarkupReading : uint8_t {Text, Shared, Markup}; // 親の内容の読方 // 字の儘 // XML の契約を持つ HTML の要素（HTML では字の儘，XML では文字参照を読む） // 文字参照を読む外来内容

// トークン化前の値と元の綴りの境界
struct LexemeReading {
	std::string Text; // 展開後の値
	std::vector<size_t> OriginalOffsets; // 展開後の各境界に対応する元のバイト位置
};

// 後続の行へ及ぶ保護の範囲と其の理由
struct UnreadableSpan {
	uint32_t Start = 0; // 原文の開始（`UnreadableOffsets` にも含める）
	uint32_t End = 0; // 原文の終わり
	bool IsSplitReading = false; // 処理系で読みが分かれる継続又は整形した結果で終わりが変わる埋込内容の保護か（入力のエラーでも未識別の構文でもない）
	bool IsChangedEnd = false; // 整形した結果で終わりが変わる事だけに依る，エラーの無い埋込内容の保護か
	uint32_t CoveredStart = 0; // 解析用の本文で空白で覆った，範囲の終わり迄の原文のコードの始まり（無ければ０）
};

// 同じ入力世代で共有する解析前の可逆な準備の結果
struct ParsePreparation {
	std::optional<std::string> Text; // 準備後の本文（変更無なら空，準備不能なら値無）
	unsigned char Marker = '\0'; // 原文と衝突しないマーカー
	std::vector<uint32_t> UnreadableOffsets; // 原文の裸のバックスラッシュを保護する位置
	std::vector<UnreadableSpan> UnreadableSpans; // 後続の行へ及ぶ保護の原文の範囲
	std::vector<EscapedComment> Escaped; // 解析用の本文から退避したコメント
	std::vector<AppliedEdit> Edits; // 準備前へ戻す位置の対応
	std::vector<LexemeRestoration> Restorations; // 本来のトークンを戻す対応
	std::vector<std::pair<uint32_t, uint32_t>> DirectiveLines; // 前処理の見出の範囲
	std::vector<std::pair<uint32_t, uint32_t>> UncertainLiterals; // 方言で引用の読みが変わり，何方の読みでも保持するリテラルの範囲
	std::vector<std::pair<uint32_t, uint32_t>> VerbatimRanges; // 論理トークン走査で確定した生文字列の準備前の範囲
	FailureReason Reason; // 準備を完了出来なかった理由
};

// パーサーが正しく読める表現へ可逆に変換するクラス（書方は変更しない）
class ParseAdapter {
private:

	// 修復の範囲と走査の共有型
	using RepairNodeRange = std::pair<uint32_t, TSNode>; // 位置から始まる最も内側の名前付ノード
	using RepairNodeRanges = std::vector<RepairNodeRange>; // 原文順の名前付ノードの領域
	using ExprGroups = std::set<std::pair<uint32_t, uint32_t>>; // ネストを許す修復領域
	using TypeArgOpeners = std::vector<std::pair<TSNode, uint32_t>>; // 型引数を開けると決めた名前を囲む範囲と，其の名前の位置

	struct OperatorPrecedence; // 入力内の宣言から得る優先順位の関係
	struct ChainParts; // 演算子連鎖の部品の前方宣言
	struct MacroFacts; // 同じ木のマクロの候補に使う束縛と宣言の控え
	struct DeclarationReader; // 宣言の中の未展開のマクロの読取の状態
	struct EditSnapshot; // 解析用の綴りへ読み替える前の本文と控え
	struct ListPlan; // 並びの子として読む論理行の選択
	struct SplitCondReader; // 文の途中で分かれる条件コンパイルの読取の状態
	struct AbsorbingError; // 条件コンパイルのディレクティブを取り込んだエラー

	using ChainIdx = std::unordered_map<const void *, ChainParts>; // ノード毎の連鎖の部品

	// 名前と読まれた待機の語と，其の被演算子の始まりの正規表現
	struct AwaitRegex {
		uint32_t Await; // 待機の語の始まり
		uint32_t Start; // 正規表現の始まり
		uint32_t PatternEnd; // 正規表現の本体の終わり
		uint32_t End; // 正規表現の終わり
	};

	// 優先順位に従う二項式の直接の部品
	struct BinaryParts {
		TSNode Left{}; // 左の被演算子
		TSNode Right{}; // 右の被演算子
		int Prec = 0; // 修復の対象として確定した優先順位（対象外は０）
		bool IsUnknown = false; // 優先順位の分からない利用者定義の演算子か
	};

	// 連鎖の部分式の本文の範囲
	struct OperandSpan {
		uint32_t Start = 0;
		uint32_t End = 0;
	};

	// 演算子連鎖の１つの部品
	struct ChainParts {
		TSNode Left{}; // 単項なら被演算子，二項なら左側
		TSNode Right{}; // 二項の右側
		int Prec = 0; // 演算子の優先順位
		size_t RootIdx = 0; // 所属する連鎖の根のインデックス
		bool IsPrefix = false; // 前置演算子か
		bool IsPostfix = false; // 最も右の被演算子へ結ぶ後置の式か
		bool HasTypeOperand = false; // 右側が値でなく型である後置の変換か
	};

	// 準備後と入力のコメント範囲の対応
	struct PreparedCommentRange {
		uint32_t Start; // 準備後のコメントの開始位置
		uint32_t InputStart; // 準備前のコメントの開始位置
		uint32_t InputEnd; // 準備前のコメントの終了位置
	};

	// 前へ進む走査が使い回す，各語の次の出現の位置（語毎の探索は，前の出現を過ぎた時だけ其の先へ進む）
	struct ServerTagScan {
		size_t LineEnd = 0; // 改行
		std::array<size_t, 2> Quotes{}; // 単引用符と二重引用符
		std::vector<size_t> Closers; // タグの種類毎の閉じ
	};

	// サーバー側のタグを区別しない通常の読み
	struct QuoteReading {
		std::vector<std::pair<uint32_t, bool>> Stmts; // 文の終わりと，エラーを持たず，コメントの外の引用符が全て文字列の区切に為る文か（始まりの順）
		std::vector<std::pair<uint32_t, uint32_t>> Openings; // 文字列と，引用符を取り込んだ葉の始まりと，其れを含む最も内側の文の番号（位置の順）
		std::vector<std::pair<uint32_t, uint32_t>> Closings; // 文字列の閉じの引用符の位置と，其の文字列を含む最も内側の文の番号（位置の順）
		std::vector<std::pair<uint32_t, uint32_t>> Strings; // 通常の文字列の範囲（位置の順，調べるタグより前の物を除く）
	};

	// 解析前の保護と修復
	static RepairNodeRanges CollectRepairNodeRanges(const ParsedTree &Src); // 名前付ノードの領域の一括収集関数

	static void RecordPreparationEdit(
		const size_t Start,
		const size_t End,
		const size_t NewSize,
		std::vector<AppliedEdit> &Batches
	); // テキストの準備の長さの変更の記録関数

	static FailureReason GetTrialFailure(const ParsedTree &Src); // 試行解析の未完了理由の取得関数
	static void MaskTrailingDataMarkers(const ReadingRules &Reading, std::string &Text); // データのマーカーの綴りを同じ長さの仮の名前へ換える関数

	static size_t ReadTrailingDataMarker(
		const GrammarProfile &Profile,
		const std::string &Src,
		const bool CanStopAtMarker,
		std::optional<ParsedTree> &Trial,
		std::vector<std::pair<uint32_t, uint32_t>> &Parens,
		FailureReason &Reason
	); // データのマーカーと，パーサーが誤読する通常の式の範囲の取得関数

	static TSNode RepairNodeAt(const ParsedTree &Src, const uint32_t Pos, std::optional<RepairNodeRanges> &Ranges); // 領域に属する名前付ノードの取得関数
	static size_t GetCodeChildren(const ParsedTree &Src, const TSNode Node, const std::span<TSNode> Children); // 構文の直接子を格納し，上限を超えれば上限＋１を返す関数

	static std::optional<bool> MaskLinkageGuards(
		const ReadingRules &Rules,
		const std::string &Src,
		std::string &Text,
		const std::span<const PreparedCommentRange> SourceComments,
		unsigned char &Marker,
		std::vector<EscapedComment> &Escaped,
		std::vector<AppliedEdit> &Batches,
		std::vector<LexemeRestoration> &Restorations
	); // 前処理の条件を跨ぐリンケージ指定の波括弧のマーカーへの置換関数

	static void CollectRubyOperand(
		ParsedTree &Src,
		const TSNode Node,
		std::optional<RepairNodeRanges> &Ranges,
		std::vector<TextEdit> &Folds,
		std::vector<LexemeRestoration> &Restorations
	); // Ruby の右の値を欠く演算子と後続の値の結合の収集関数

	static const ParsedTree::LexemeRanges &CollectSwiftLexemes(const ParsedTree &Src); // Swift の字句解析の規則に依るコメントと文字列の範囲の収集関数
	static BinaryParts GetBinaryOf(const ParsedTree &Src, OperatorPrecedence &Precedence, const TSNode Node); // 二項式の部品の取得関数

	static bool CanCollectMisboundChain(
		ParsedTree &Src,
		OperatorPrecedence &Precedence,
		const TSNode Root,
		const ChainIdx &Parts,
		ExprGroups &Groups
	); // 演算子連鎖の簡約関数

	static void WrapExprs(
		ParsedTree &Src,
		const ExprGroups &Selected,
		std::vector<TextEdit> &Edits,
		std::vector<LexemeRestoration> *const Originals = nullptr
	); // 解析用の括弧の一括適用関数

	static std::vector<std::pair<uint32_t, uint32_t>> CollectErrorRanges(const ParsedTree &Src); // 最外のエラー領域の範囲の収集関数

	static std::unordered_map<uint64_t, TSNode> CollectParenNodes(
		const ParsedTree &Src,
		const std::span<const std::pair<uint32_t, uint32_t>> Groups
	); // 解析用の囲みと同じ範囲で両端に丸括弧を持つノードの収集関数

	static bool IsSyntheticWrapper(
		const ParsedTree &Src,
		const std::span<const std::pair<uint32_t, uint32_t>> ErrorRanges,
		const std::unordered_map<uint64_t, TSNode> &ParenNodes,
		const uint32_t Open,
		const uint32_t Close
	); // 解析用の囲みを投影出来る丸括弧のノードと読めたかの判定関数

	static void RevertUnwrappedGroups(ParsedTree &Src, const std::span<const std::pair<uint32_t, uint32_t>> Groups); // 丸括弧のノードと読めなかった解析用の囲みの取消関数

	static std::optional<std::string> PrepareCSrc(
		const ReadingRules &Rules,
		const std::string &Src,
		const std::span<const std::string_view> LineSplices,
		const bool CanSpliceAfterSpaces,
		ParsePreparation &Prepared,
		ListPlan *const Plan = nullptr
	); // C / C++ の行継続とプリプロセッサーディレクティブの整理関数

	static bool ReadListBranches(ParseInput &Input); // 条件付前処理で選ぶ並びの要素を原文順に合流する関数

	static size_t FindValueInterpolationEnd(
		const ReadingRules &Reading,
		const std::string_view Text,
		size_t Pos,
		std::unordered_set<size_t> *const Unclosed = nullptr
	); // 値の補間又は，補間を持ち得る引用文字列の終端を読む関数

	static bool IsUrlFunction(const ReadingRules &Reading, const std::string_view Text, const size_t Pos); // 引用符の無い値を取り得る関数の名前と開括弧の判定関数
	static std::optional<size_t> FindUnquotedUrlEnd(const ReadingRules &Reading, const std::string_view Text, const size_t Pos); // 引用符の無い値の本文の終端の取得関数

	static std::optional<std::string> PrepareTemplateSrc(
		const GrammarProfile &Profile,
		const std::string &Src,
		const bool HasDataBoundary,
		std::vector<EscapedComment> &Escaped,
		std::vector<AppliedEdit> &Batches,
		std::vector<LexemeRestoration> &Restorations,
		std::vector<uint32_t> &UnreadableOffsets,
		size_t *const DataStart
	); // テンプレートのタグを其の処理系が変換したプログラムの文境界へ対応付ける関数

	static QuoteReading ReadQuotes(const ParsedTree &Src, const std::string_view Input); // 通常の読みの文と文字列の収集関数

	static std::optional<size_t> FindQuotedServerTagEnd(
		const ReadingRules &Reading,
		const std::string_view Text,
		const size_t Pos,
		const char Quote,
		const QuoteReading *const Normal,
		ServerTagScan &Scan
	); // 文字列の区切と同じ引用符を中に持つサーバー側のタグの終端の取得関数

	static std::optional<std::string> PrepareCssSrc(
		const GrammarProfile &Profile,
		const std::string &Src,
		const QuoteReading *const Normal,
		bool &HasCutTag,
		std::vector<std::pair<uint32_t, uint32_t>> &Strings,
		unsigned char &Marker,
		std::vector<LexemeRestoration> &Restorations
	); // CSS 系の行コメントの行境界と文字列のバックスラッシュ・サーバー側のタグの準備関数

	static std::optional<char32_t> ReadUnicodeEscape(const std::string_view Src, size_t &Pos); // トークン化前に展開する Unicode のエスケープの値の読取関数
	static bool HasEmptyArgTokens(const ParsedTree &Src, const TSNode Node); // 空の実引数の実トークンの判定関数

	static bool RepairRubyCommandArgs(
		ParsedTree &Src,
		std::vector<uint32_t> &Signs,
		std::vector<uint32_t> &UnreadableOffsets,
		std::vector<uint32_t> *Shifts = nullptr
	); // Ruby の曖昧な実引数の読みの統一関数

	static std::optional<FailureReason> RepairJavaScriptJoints(ParsedTree &LocalSrc, bool &CanSplitArrowChains); // JS / TS の１世代の木の改行を跨ぐ継目の読みと JSX の本文の統一関数
	static std::optional<uint32_t> GetMisreadDirectiveEnd(ParseInput &Input); // 論理行を越えた前処理の見出の終端の取得関数
	static void RepairCommentLineBreaks(ParsedTree &Src); // 改行を含むブロックコメントの行の区切の修復関数
	static void RepairCSharpMisreadCasts(ParsedTree &LocalSrc); // C# のキャストと誤読した二項式・要素アクセスの読みの統一関数
	static void RepairCSharpMisreadTypeArgs(ParsedTree &LocalSrc); // C# の比較を型引数と誤読した解析結果の修復関数
	static void RepairTypeNameCasts(ParsedTree &Src); // 型の名前の括弧に続く演算子を，型変換の前置の記号と読む修復関数

	static void CollectJoinedWords(
		const ParsedTree &Src,
		const TSNode Node,
		const TSNode Parent,
		const bool IsInCalculation,
		std::vector<TextEdit> &Edits
	); // 除算の `/` と条件の `:` を含めて１つの語と読む誤りの修復関数

	static std::pair<const ParsedTree::CommentSpan *, bool> GetSignedVal(const ParsedTree &Src, const uint32_t Sign); // 加減算・剰余の字の後の値の照会関数

	static void CollectCommentedSign(
		const ParsedTree &Src,
		const TSNode Node,
		const bool IsInCalculation,
		std::vector<TextEdit> &Edits
	); // コメントに続く加減算・剰余の字の読みのエラーの修復関数

	static void RepairSwiftMisreads(ParsedTree &Src); // Swift のパーサーの読違の補正関数
	static void RepairOperatorBindings(ParsedTree &Src); // 前置・二項・後置の演算子の結合の修復関数
	static void RepairConstructionBindings(ParsedTree &Src); // 構築の被呼出側と型引数の結合の修復関数
	static void RepairSoftKeywordCalls(ParsedTree &Src); // 文脈上の語と同じ名前の呼出を其の語の文と読んだエラーの読直関数
	static const std::vector<uint32_t> &MatchBraces(const ParsedTree &Src); // 実在する波括弧のトークンの対を得る関数
	static bool HasBorrowedCloser(const ParsedTree &Src, const uint32_t Idx, const std::span<const uint32_t> Matches); // 本体の閉じを内部へ取り込んだかの判定関数
	static size_t SkipCssToken(const ParsedTree &Src, const size_t Pos, std::unordered_set<size_t> &Unclosed); // CSS の１つのトークンの読飛し関数
	static bool HasStringAt(const ParsedTree &Src, const size_t Start, const size_t End); // パーサーが範囲の全体を１つのエラーの無い文字列と読んだかの判定関数
	static char StepCssBlock(const char Char, std::string &Closers); // CSS のブロックの開閉の更新関数

	static size_t GetCssConstructEnd(
		const ParsedTree &Src,
		const size_t Start,
		const bool IsNested,
		const size_t Limit = std::string_view::npos,
		const std::span<const std::pair<size_t, size_t>> Tags = {}
	); // CSS の構文として読む不正な規則・宣言の終わりの取得関数

	static std::vector<std::pair<size_t, size_t>> GetMisreadCssDecls(
		const ParsedTree &Src,
		const uint32_t Body,
		const std::span<const std::pair<size_t, size_t>> Tags
	); // 後の宣言を取り込んだ宣言の範囲の取得関数

	static std::optional<std::pair<size_t, size_t>> FindCssConstruct(const ParsedTree &Src, const size_t Start, const size_t Error); // 本体の並びの中の，エラーを含む構文の範囲の取得関数

	static std::vector<std::pair<size_t, size_t>> GetMisreadCssMarks(
		const ParsedTree &Src,
		const std::span<const std::pair<size_t, size_t>> Tags
	); // 後の波括弧と `;` の読みを失わせた構文の範囲の取得関数

	static void RepairMisreadCssRules(ParsedTree &Src, std::vector<uint32_t> &Offsets); // CSS の読みと食い違う不正な規則・宣言の読直関数
	static void RepairMisreadCssMarks(ParsedTree &Src, std::vector<uint32_t> &Offsets); // 波括弧と `;` を読み誤った構文木の読直関数
	static void RepairMisreadCssEnds(ParsedTree &Src, std::vector<uint32_t> &Offsets); // 終わりを誤って読んだ構文の読直関数

	static void MaskCssConstructs(
		ParsedTree &Src,
		const std::span<const std::pair<uint32_t, uint32_t>> Ranges,
		std::vector<uint32_t> &Offsets,
		const std::span<const uint32_t> Decls = {}
	); // 不正な構文の範囲をブロックコメントへ置き換える関数

	static void RepairDeclarationBoundaries(ParsedTree &Src, std::vector<uint32_t> &Offsets); // 未知の宣言と後続の構文の保護境界の確定関数

	static std::pair<uint32_t, bool> GetBindingDeclaration(
		const ParsedTree &Src,
		const uint32_t Pos,
		std::vector<uint32_t> &Declarations
	); // 束縛を作った宣言の始まりと，構文エラーを含むかの取得関数

	static bool HasNonMacroFact(
		const ParsedTree &Src,
		const uint32_t Start,
		const uint32_t End,
		MacroFacts &Facts,
		const bool IsTypeOnly = false
	); // マクロの候補の名前が，通常の値・型・関数へ解決するかの判定関数

	static void ReadMacroBodies(ParsedTree &Src, const std::vector<std::pair<uint32_t, uint32_t>> &Heads); // 型の無い関数の定義と読まれたマクロの使用を，本体を従える呼出として読む関数
	static bool RepairInnerMacros(ParsedTree &Src, std::vector<uint32_t> &UnreadableOffsets); // 宣言の中の，位置から宣言の一部と決まる未展開のマクロを可逆に読む関数
	static void RepairDeclarationMacros(ParsedTree &Src, std::vector<uint32_t> &UnreadableOffsets); // 宣言の修飾語を可逆に読み，非マクロの事実と食い違う結合を保護する関数
	static void CollectCommentOperators(const ParsedTree &Src, std::vector<uint32_t> &Offsets, std::vector<UnreadableSpan> &Spans); // コメントの開きを演算子と読んだ位置の収集関数

	static std::optional<std::string> PrepareSrc(
		const GrammarProfile &Profile,
		const std::string &Src,
		const bool HasDataBoundary,
		ParsePreparation &Prepared
	); // テキストの段の解析用の入力の準備関数

	static std::optional<uint32_t> LostHtmlElementMisreadAt(const ParsedTree &Src); // 開いた要素の名前をパーサーが失い読み違えた位置の取得関数
	static bool IsAsyncFunctionScope(const ParsedTree &Src, const TSNode Node); // 非同期の関数を作る構文かの判定関数
	static Lang::SrcGoal DecideSrcGoal(const ParsedTree &Src); // ソースを読む文法の判定関数
	static std::vector<std::pair<uint32_t, uint32_t>> CollectMarkupComments(const ParsedTree &Src, const bool IsScript); // HTML 風コメントの開始記号の収集関数
	static bool IsMarkupClosePosition(const ParsedTree &Src, const uint32_t Start, const uint32_t At); // HTML 風コメントの閉じを言語仕様がコメントと認める位置かの判定関数
	static std::vector<std::pair<uint32_t, uint32_t>> CollectUnicodeSpaces(const ParsedTree &Src, std::optional<ParsedTree> &Trial); // トークンの間の Unicode の空白の収集関数
	static void ReadUnicodeSpaces(ParseInput &Input); // Unicode の空白をパーサーの語彙走査へ伝える読直関数
	static std::string InsertAt(const std::string_view Code, const std::vector<uint32_t> &Offsets, const std::string_view Text); // 全ての位置へ同じ字を補った本文の生成関数
	static void InsertTerminators(ParsedTree &Src, ParsedTree &Trial, const std::vector<uint32_t> &Offsets); // 原文に無い文の終端を全ての位置へ補い，補った本文の試行の木を引き継ぐ関数
	static void ReadTagBodies(ParseInput &Input); // 終了タグの終える空の本体の読直関数
	static void ReadShortTags(ParseInput &Input); // 短い開始タグを地の文とする設定の読直関数
	static void ReadStrayHashBangs(ParseInput &Input); // 原文の先頭でない `#!` の行の読直関数
	static void ReadMarkupComments(ParseInput &Input); // HTML 風コメントの読直関数
	static TSNode GetTargetOf(const ParsedTree &Src, const TSNode Node); // 演算の最初の被演算子の取得関数
	static bool IsReadable(const ParsedTree &Src); // 言語仕様の文法で読める解析結果かの判定関数
	static bool HasModuleEarlyError(const ParsedTree &Read); // パーサーがエラーを立てずに読む，モジュールの文法の早期エラーの有無の判定関数

	static bool CanReadAsModule(
		const ParsedTree &Src,
		const ParsedTree &Script,
		const std::vector<uint32_t> &Markers,
		std::vector<std::pair<uint32_t, uint32_t>> &Ranges,
		std::optional<ParsedTree> &Module
	); // HTML 風コメントの開きの綴りを演算子とするモジュールの文法で読める入力かの判定関数

	static void ReadSplitRanges(
		ParseInput &Input,
		const ParsedTree &Script,
		const ParsedTree &Module,
		const std::vector<std::pair<uint32_t, uint32_t>> &Ranges
	); // 両方の文法で読める入力の，読みの分かれる範囲の逐語の葉への置換関数

	static std::vector<AwaitRegex> ReadAwaitRegexes(ParseInput &Input); // 名前と読まれた待機の語の後の正規表現の読直関数
	static void ReadSplitAwaits(ParseInput &Input); // 関数の外の待機の語の後で読みの分かれる範囲の読直関数
	static uint32_t GetCodeEnd(const ParsedTree &Read, const TSNode Node); // 末尾のコメントを除く構文の終わりの取得関数
	static TSNode GetStmtEndingAt(const ParsedTree &Read, const uint32_t End); // 指定した位置で終わる，終端で終わる文の取得関数
	static bool HasSplitStmtEnd(const ParsedTree &Script, const ParsedTree &Module, const uint32_t End); // 一方の読みだけで文が終わるかの判定関数

	static void ProtectSplitSyntax(
		ParsedTree &Src,
		const ParsedTree &Module,
		const std::vector<std::pair<uint32_t, uint32_t>> &Ranges
	); // 読みの分かれる範囲の後で構造の異なる構文の保護関数

	static bool CollectSplitTokens(const ParsedTree &Src, std::vector<uint32_t> &Unreadable); // パーサーが最長一致に反して分けた演算子のトークンの位置の収集関数
	static bool CollectMisreadWords(const ParsedTree &Src, std::vector<uint32_t> &Unreadable, std::vector<UnreadableSpan> &Spans); // パーサーが分けた語と，隣接文字列のマクロの名前と読んだ予約語の位置の収集関数

	static bool CollectCommentedTokens(
		const ParsedTree &Src,
		std::vector<uint32_t> &Offsets,
		std::vector<UnreadableSpan> &Unreadable
	); // 除くと前後のトークンの読みが変わるコメントの位置の収集関数

	static void CollectSplitDirectives(const ParsedTree &Src, std::vector<uint32_t> &Offsets, std::vector<UnreadableSpan> &Spans); // 残りを別の構文と読んだディレクティブの行の収集関数
	static void CollectSplitStmts(const ParsedTree &Src, std::vector<uint32_t> &Offsets, std::vector<UnreadableSpan> &Spans); // ヒアドキュメントの本文と行継続を越えて続く文を，其の後で分けた誤読の範囲の収集関数
	static void CollectSplitTagNames(const ParsedTree &Src, std::vector<uint32_t> &Offsets); // 途中から後を属性と読んだタグの名前の位置の収集関数

	static bool CanExpandJavaUnicodeEscapes(
		const ParsedTree &LocalSrc,
		std::string &Output,
		std::vector<AppliedEdit> &Batches,
		std::vector<LexemeRestoration> &Restorations,
		std::optional<ParsedTree> &Trial,
		FailureReason &Reason,
		std::optional<uint32_t> &IssueOffset
	); // Java のトークン化前 Unicode エスケープの展開関数

	static std::optional<std::string> EscapeRubyEmbeddedDoc(const ParsedTree &LocalSrc, unsigned char &Marker); // Ruby の埋込ドキュメントの誤読の回避関数
	static void RecordMark(ParsedTree &Src, const unsigned char Marker, std::vector<EscapedComment> &&Escaped); // 解析の為に原文へ置いたマーカーと退避したコメントの記録関数
	static void RestoreLinkageGuards(const ReadingRules &Rules, std::string &Text, const unsigned char Marker); // マーカーへ置き換えた連結指定の波括弧の復元関数

	static void CollectPrefixTypeErrors(
		const ParsedTree &Src,
		std::vector<TextEdit> &Edits,
		std::vector<std::pair<uint32_t, uint32_t>> &Groups
	); // 前置型の連続を誤読した解析結果の修復関数

	static void RepairArgumentErrors(ParsedTree &Src); // 空の実引数と閉括弧前の空白を誤読した解析結果の修復関数
	static void RepairSizedMemberInitializers(ParsedTree &Src); // 幅の定数式へ初期化子を取り込むメンバー宣言の読違の修復関数
	static void MergeLexemeRestorations(ParsedTree &Src, std::vector<LexemeRestoration> &Added); // 既存の復元データと今回の編集の復元データの合流関数

	static void AdoptTrial(
		ParsedTree &Src,
		ParsedTree &Trial,
		std::vector<TextEdit> &&Edits,
		std::vector<LexemeRestoration> &&Added = {}
	); // 試行で確かめた編集の適用と，試行の木の引継の関数

	static void RepairCommentedErrors(ParseInput &Input); // エラーの中のコメントと末尾の改行の有無で変わる構文の読直関数
	static void RepairCssReading(ParsedTree &Src); // CSS / SCSS の引数とコメント境界の修復関数
	static TSNode GetNamePath(const ParsedTree &Src, TSNode Name); // 名前と其の修飾・所属を含む式の取得関数
	static TSNode GetComparedName(const ParsedTree &Src, const TSNode Node); // 比較の `<` の直前の名前の取得関数
	static bool IsBracketed(const ParsedTree &Src, const TSNode Node); // 括弧で囲む式の並びの判定関数
	static bool IsStmtHost(const ParsedTree &Src, const TSNode Node); // 文・宣言の並び又はディレクティブの判定関数

	static void CollectComparedNames(
		const ParsedTree &Src,
		const TSNode List,
		std::unordered_map<const void *, TSNode> &Scopes,
		TypeArgOpeners &Openers,
		ExprGroups &Groups
	); // 型引数の並びへ取り込まれた比較の左の名前の収集関数

	static void CollectEarlierNames(const ParsedTree &Src, const TypeArgOpeners &Openers, ExprGroups &Groups); // 型引数を開ける名前より前の比較の左の名前の収集関数
	static void RepairValDecls(ParsedTree &Src, const bool CanReadBodies = true); // 値の名前を型と読んだ比較・乗算の読みの修復関数
	static void RepairSymbolArgs(ParsedTree &Src); // マクロの呼出の，記号１つだけの実引数の修復関数
	static void RepairParamLists(ParsedTree &Src); // 仮引数の並びを直接の初期化の実引数と読んだ宣言の修復関数
	static void CollectJsxText(const ParsedTree &Src, const TSNode Node, std::vector<TextEdit> &Edits); // JSX の要素の本文の意味付関数
	static std::vector<std::pair<uint32_t, uint32_t>> CollectMisreadLiterals(const ParsedTree &Src, const bool HasClosing); // 後の行の構文を失わせた，行を跨げないリテラルの収集関数
	static void RepairObservedCalls(ParseInput &Input); // 呼出の範囲を失わせた，文字列化・連結する呼出の実引数の修復関数
	static void RepairMisreadLiterals(ParseInput &Input, const bool HasClosing); // 後の行の構文を失わせた，行を跨げないリテラルの修復関数
	static bool RepairStrandedTerminators(ParseInput &Input); // 後の文を取り込んだ，式・型を欠く文の末尾の区切の修復関数
	static std::vector<AbsorbingError> CollectAbsorbingErrors(const ParsedTree &Src); // ディレクティブを取り込んだエラーの収集関数
	static void RepairAbsorbedDirectives(ParsedTree &Src); // 隣の読めない文のエラーに取り込まれたディレクティブの分離関数
	static FailureReason RepairBeforeProjection(ParsedTree &Src); // コメント分離前にパーサーの読違を修復する共通の関数

	static void MaskUncertainLiterals(
		std::string &Text,
		const std::span<const std::pair<uint32_t, uint32_t>> Literals,
		std::vector<LexemeRestoration> &Restorations
	); // 方言で引用の読みが変わるリテラル全体の可逆な保護関数

	static void ProtectTextNuls(const GrammarProfile &Profile, const std::string &Src, ParsePreparation &Prepared); // 地の文と文字列・コメントの本文の NUL の可逆な保護関数

	static void PrepareInput(
		const GrammarProfile &Profile,
		const std::string &Src,
		const size_t DataStart,
		ParsePreparation &Prepared
	); // 同じ入力世代の読取と保護範囲の解析が共有する準備の関数

	static ParseInput ReadPrepared(
		const GrammarProfile &Profile,
		const std::string &Src,
		const size_t DataStart,
		const bool HasFilePreamble,
		std::optional<ParsedTree> *const Trial,
		std::shared_ptr<ParsePreparation> *const Preparation
	); // 解析用の入力の読取の実装関数

	static MarkupReading GetMarkupReading(const ParsedTree &Src, const TSNode Element); // 親が要素の内容を字の儘読むか，マークアップとして読むかの取得関数

public:

	// リテラルの保護範囲と語の候補
	using LiteralRange = std::pair<uint32_t, uint32_t>; // 逐語内容を保つ始端・終端の組
	using LiteralRangeList = std::vector<LiteralRange>; // 原文順の逐語保護領域

	// HTML に埋め込んだコードの中身（言語と境界を確定した物，整形仕様 5.6）
	struct EmbeddedContent {
		TSNode Element; // 埋込の要素
		TSNode RawText; // 中身のノード（中身が無ければ空）
		::Lang Lang; // 中身の言語と読みの目標
		MarkupReading Reading; // 親の内容の読方
	};

	// 逐語要素の本文のトークン化で得た閉じの位置と終わりの状態
	struct RawTextClose {
		size_t Pos = std::string_view::npos; // 要素を閉じる終了タグの開始の位置（無ければ `npos`）
		bool IsDoubleEscaped = false; // 閉じる終了タグが無い場合の，テキストの終わりで二重のエスケープ状態か
	};

	// 入力の解析と復元
	static void PrepareTextNuls(
		const GrammarProfile &Profile,
		const std::string &Src,
		const bool HasDataBoundary,
		ParsePreparation &Prepared
	); // 地の文・文字列・コメントの NUL を区別する解析用の準備の関数

	static std::optional<ParsedTree> ParseTemplateTrial(
		const GrammarProfile &Profile,
		const std::string &Src,
		const bool HasDataBoundary
	); // テンプレートを処理系の変換したプログラムで読む試行解析の関数

	static std::optional<LexemeReading> ReadUnicodeEscapes(const std::string_view Text); // 翻訳段階の読取テキストと元の境界の取得関数
	static bool IsHaltCall(const ParsedTree &Src, const TSNode Stmt); // 実行を止める呼出の文かの判定関数

	static size_t GetHaltedDataStart(
		const GrammarProfile &Profile,
		const std::string &Src,
		std::optional<ParsedTree> &Trial,
		FailureReason &Reason
	); // コードの後の逐語データの開始位置と試行解析の未完了理由の取得関数

	static uint32_t GetTrailingDataStart(const ParsedTree &Src, const TSNode Data); // 末尾のデータ領域を開くマーカーを含む開始位置の取得関数
	static std::pair<uint32_t, uint32_t> GetOuterTextBounds(const ParsedTree &Src); // PHP の本体の範囲の取得関数
	static std::string DecodeMarks(const ParsedTree &Src, std::string Text); // 解析用のマーカーの本来の字へのデコード関数
	static RawTextClose FindRawTextClose(const ReadingRules &Rules, const std::string_view Text, const std::string_view Name); // 逐語要素を閉じる終了タグの位置の取得関数
	static ParseInput Read(const GrammarProfile &Profile, InputNormalizer::NormalizedInput &Input); // 正規化結果からの解析用の入力の読取関数
	static std::vector<std::pair<uint32_t, uint32_t>> GetBorrowedCloserRanges(const ParsedTree &Src); // 本体の閉じを内部へ取り込んだノードの範囲の取得関数
	static std::string_view ReadDirectiveName(const std::string_view Directive); // プリプロセッサーディレクティブの開始の字の後の名前の読取関数
	static std::vector<uint32_t> MatchBrackets(const ParsedTree &Src, std::vector<bool> &HasMissingCloser); // 実在する丸括弧・角括弧のトークンの対を得る関数
	static bool HasSettledTagEnd(const std::string_view Tag); // 開始タグの終わりを確定出来るかの判定関数
	static bool ProtectErrors(const ParsedTree &Src, ParseInput &Input); // 外側の構文単位で解析不能領域を保護する関数
	static uint32_t GetCodeOffset(const ParsedTree &Src, const uint32_t Offset); // 修復前の位置に対応する解析用の本文の位置の取得関数
	static uint32_t GetCoveredEnd(const ParsedTree &Src, const ParseInput &Input, const uint32_t Pos, const uint32_t End); // 空白で覆ったコードを含めた終わりの取得関数
	static uint32_t GetProtectedEnd(const ParsedTree &Src, const ParseInput &Input, const uint32_t Start, const uint32_t End); // 保護本文の末尾の空白を除いた終わりの取得関数
	static bool HasCodeOutside(const ParsedTree &Src, const std::span<const std::pair<uint32_t, uint32_t>> Ranges); // 保護領域の外にコードが残るかの判定関数
	static uint32_t GetErrorEnd(const ParsedTree &Src, const uint32_t Relation); // 後に続く読めない字を含むエラー領域の終わりの取得関数

	static std::pair<uint32_t, bool> FindLiteralEnd(
		const std::string_view Text,
		const uint32_t Start,
		const LiteralReading &Literal
	); // 引用で囲むリテラルの閉じの探索関数

	static bool CanRepair(ParseInput &Input); // パーサーの読違の修復関数
	static void HaltMisreadOpener(ParseInput &Input); // 行頭の閉じの無いコメントの開きをパーサーがエラーの無い構文と読んだ時に，開きから後を逐語の末尾とする関数
	static std::optional<std::string> DecodeCommentEscapes(const std::string_view Text); // コメントのトークン検査用の Unicode エスケープの展開
	static bool HasEscapedLineBreak(const std::string_view Text); // トークン化前に改行へ展開する Unicode のエスケープを持つかの判定関数
	static std::vector<std::pair<size_t, size_t>> GetServerTagRanges(const ParsedTree &Src); // サーバー側のタグの中の範囲の取得関数

	static std::optional<LiteralRangeList> LiteralRanges(
		const GrammarProfile &Profile,
		const std::string &Src,
		const bool HasDataBoundary,
		std::optional<ParsedTree> &Trial,
		std::shared_ptr<ParsePreparation> &Preparation,
		FailureReason &Reason
	); // 改行を値其の物として保つ範囲の収集関数

	static std::string DecodeLexeme(const ParsedTree &Src, std::string Text, const uint32_t Start, const bool IsCodeText = false); // トークンの復元関数
	static std::vector<std::pair<uint32_t, uint32_t>> MacroBodyTokens(const std::string_view Body, const bool IsHeaderName); // マクロの本体のトークンの範囲の取得関数
	static bool IsLinkageGuard(const ParsedTree &Src, const TSNode Node); // マーカーへ置き換えたリンケージ指定の波括弧のディレクティブかの判定関数
	static bool HasPreservedEmbeddedEnd(const ParsedTree &Src, const EmbeddedContent &Embed, const std::string_view Body); // 埋込の終端の保持の判定関数

	static std::optional<MarkupReferences> ReadMarkupText(
		const EmbeddedContent &Embed,
		std::string &Text,
		bool &HasSharedReferences
	); // 親がマークアップとして読む埋込の中身の，実行される字への変換関数

	static std::vector<size_t> PlaceSpaceReferences(
		const ReadingRules &Reading,
		const std::string_view Text,
		std::vector<MarkupReferences::Reference> &References
	); // 空白・改行を表す文字参照を其の字で置く関数

	static void KeepInnerSpaceReferences(
		const ParsedTree &Read,
		const std::span<const size_t> Spaces,
		std::vector<MarkupReferences::Reference> &References
	); // トークンの内側の空白を表す文字参照を，元の綴りへ戻す関数

	static bool HasSameTokens(
		const ParsedTree &Plain,
		const ParsedTree &Decoded,
		const std::span<const MarkupReferences::Reference> References
	); // 文字参照を字の儘読む本文と字へ換えて読む本文の，トークンの列と文の境界が同じかの判定関数

	static std::vector<EmbeddedContent> EmbeddedContents(const ParsedTree &Src); // ドキュメント順の埋込の中身の列挙関数
	static Core::OwnedRegion OwnEmbeddedOutput(std::shared_ptr<const LaidOutCode> Code); // 独立して整形した埋込の出力を置く所有領域の生成関数
	static bool IsEmptyArgError(const ParsedTree &Src, const TSNode Node, const TSNode Parent); // 実在する空引数の丸括弧を誤読したかの判定関数

	static ParseInput Adapt(
		const GrammarProfile &Profile,
		InputNormalizer::NormalizedInput &Normalized,
		const std::unordered_map<uint32_t, ParseIssue> &ChangedEnds = std::unordered_map<uint32_t, ParseIssue>()
	); // 解析用の入力の適応関数

	ParseAdapter() = delete;
};

// 外側へ広げた保護ノード（解析結果の寿命内だけ有効）
struct ProtectedError {
	TSNode Node{}; // 保護ノード
	std::pair<uint32_t, uint32_t> Range{}; // 保護する本文の範囲
	bool IsHeaderPart = false; // 後の本体の見出の部品か
};

// 最上位の境界を失った時に，独立した単位の間を保護する本文
struct ProtectedGap {
	std::pair<uint32_t, uint32_t> Range{}; // 保護する本文の範囲
	TSSymbol Symbol = 0; // 先頭で確定した外側の構造種別（不明なら０）
	TSSymbol TrailSymbol = 0; // 末尾の宣言の構造種別（不明なら０）
};

// 解析用の入力の適応の結果（整形仕様 4.3 の `ParseInput`，試行解析の結果を後の工程が再利用する）
struct ParseInput {
	// 準備済の入力と保護記録
	mutable std::optional<std::vector<std::pair<uint32_t, uint32_t>>> InputComments{}; // 原文座標のコメント範囲の共有
	Core::OwnedInputRoutes Owned{}; // 子のコードとコメントを分離した投影入力
	ParseDecision Decision = ParseDecision::Continue; // 継続・見送・失敗の区分
	FailureReason Failure{}; // 適応が確定した見送・失敗の理由
	std::optional<uint32_t> IssueOffset{}; // 修復前の本文で得れた見送位置
	std::optional<ParsedTree> Src{}; // 適応した入力と其の解析結果
	const GrammarProfile *Profile = nullptr; // 確定した文法
	bool HasFilePreamble = true; // 親がデコード済の埋込内容でなく，ファイル先頭の宣言を読むか
	const MarkupReferences *References = nullptr; // 入力の字へ換えた親の文字参照の対応（換えて居なければ `nullptr`）
	bool HasSharedReferences = false; // 親が HTML では字の儘，XML では文字参照として読む綴りを，字の儘持つ埋込内容か
	std::span<const std::pair<std::string_view, std::string_view>> ServerTags{}; // 別の処理系が本文より先に綴りの儘読むサーバー側のタグの開きと閉じ（埋込の内容は親の文書の並び）
	bool HasFreeEncodingDecl = false; // 処理系が頭部のエンコーディングの宣言を読まなくても，本文を同じ文字列に読むか
	bool ShouldLint = false; // 静的解析だけが読む事実を投影で記録するか
	std::optional<uint32_t> UnclosedTail{}; // 閉じない複数行の本文が所有する末尾領域の開始
	std::vector<std::pair<uint32_t, uint32_t>> UnclosedLines{}; // 行を跨げない閉じないリテラルの，開きから其の行の終わり迄の範囲（受理判定の後は原文順）
	std::vector<uint32_t> UnreadableOffsets{}; // パーサーと処理系で境界が一致しないトークンの修復前の位置
	std::vector<uint32_t> ErrorOffsets{}; // `UnreadableOffsets` の内，エラーの始まりだけを表す位置（同じ位置で始まるコメントは読める）
	std::vector<UnreadableSpan> UnreadableSpans{}; // 後続の兄弟へ及び得る読取不能な修復前の範囲
	std::vector<std::pair<uint32_t, uint32_t>> CoveredReaches{}; // 解析用の本文で空白で覆ったコードの，修復前の始まりと其処迄の範囲の終わりの最大（始まりの順）
	std::vector<std::pair<uint32_t, uint32_t>> DirectiveLines{}; // 前処理の見出の論理行の，修復前の原文順の範囲
	std::vector<std::pair<uint32_t, uint32_t>> LocalUnreadableExprs{}; // 其の構文の範囲で境界を確定出来る読取不能な構文の修復前の範囲
	std::vector<ParseAdapter::EmbeddedContent> Embeds{}; // 修復を終えた木から１度列挙したドキュメント順の埋込の中身（解析結果の寿命内だけ有効）
	std::vector<ProtectedError> ProtectedErrors{}; // 原文順の保護ノード
	std::vector<ProtectedGap> ProtectedGaps{}; // 独立した単位の間の原文順の保護本文
	std::unordered_map<uint32_t, uint32_t> GapNoteEnds{}; // 退避した行末コメントで終わる保護本文の終わり毎の，其のコメントの修復前の終わり
	std::vector<std::pair<uint32_t, uint32_t>> ProtectedRanges{}; // 保護ノードと単位の間の，保護する本文の原文順の範囲
	std::vector<TSNode> IndependentUnits{}; // 最上位の境界を失った場合にも確定出来る独立した単位
	std::vector<uint32_t> ProtectionSequence{}; // 最上位のエラーを開いた文候補と，其のラッパーの前行順
	std::vector<bool> IsProtectionShell{}; // 保護の並びの同じ位置の要素が，子を並びへ開いたラッパーか
	std::vector<uint8_t> WideErrors{}; // 受理検査が其のエラー自身の範囲では境界を確定出来ないと求めたノードのマーカー（親子表の番号毎，無ければ空，２のビットは其のエラーを持つ構文の終わりも確定出来ない事，４のビットは始まりの境界を確定出来て終わりの境界だけを確定出来ない事）
	std::optional<uint32_t> FirstBroken{}; // 言語別の修復の前の木で得た最初の破損の正規化した原文の位置（健全な入力は無）
	bool HasPreparedError = false; // 準備が構文のエラーを持つ範囲を逐語として保護した入力か（解析用の本文はエラーを持たない）
	bool IsTailHalted = false; // 閉じない本文が所有する末尾領域を解析から除いた逐語のデータとしたか（其の開始は修復の編集を経た解析用の本文の終わり）
	std::string_view SrcText; // 修復前の正規化した原文
	const std::vector<std::pair<uint32_t, uint32_t>> &GetInputComments(const ParsedTree &Tree) const; // 同じ入力世代のコメント範囲の取得関数
	std::string_view GetSrcText() const; // 修復前の正規化したテキストの取得関数
	uint32_t GetProtectedInputEnd(const ParsedTree &Tree, uint32_t End) const; // 保護する範囲の終わりに対応する修復前の位置の取得関数
	std::string_view GetProtectedText(const ParsedTree &Tree, uint32_t Start, uint32_t End) const; // 解析用の範囲に対応する修復前の保護本文の取得関数
	std::string GetOriginalSpelling(const ParsedTree &Tree, uint32_t Start, std::string Text) const; // 保護する本文の，親の文字参照を元の綴りの儘書く本文の取得関数
	bool IsInUnclosedLine(uint32_t Pos) const; // 行を跨げない閉じないリテラルの開きの後の，同じ行の位置かの判定関数
};
