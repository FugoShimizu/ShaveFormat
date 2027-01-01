#pragma once

#include "CommentRepository.hpp"
#include "NodeId.hpp"
#include "SignatureExtractor.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include "../Util/LayoutTypes.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Core {
	enum class DocItemKind : uint8_t {Failure, Inline, NestedSig, Other, Param, ParamList, Return, Summary, TypeParam}; // ドキュメントの項目の種類 // 失敗条件 // 其の形式で項目を始めない最上位の要素（要素で表す形式で，要素の範囲だけを記録する） // 内側のシグネチャの項目 // 其の他 // 仮引数 // 仮引数の項目を並べる見出 // 戻値 // 概要 // 型仮引数

	// ドキュメントの項目（論理行と行内のバイト範囲）
	struct DocItem {
		size_t Begin; // 最初の論理行
		size_t End; // 最後の論理行の次
		DocItemKind Kind;
		std::string_view Name; // 比較用の仮引数名（通常又は型の仮引数の項目だけ，出力は元の論理行を使う）
		std::vector<std::string_view> Names{}; // カンマと前後の空白を除いた照合名（同期と静的解析で共有）
		std::string_view Parent{}; // メンバーの説明の親名（其の他は空）
		uint32_t ParamOrdinal = 0; // JSDoc の説明名が表す分解の仮引数の番号（其の他は０）
		size_t BeginOffset = 0; // 最初の論理行内の開始位置
		size_t EndOffset = std::string_view::npos; // 最後の論理行内の終端位置（指定無は行末）
		size_t HeadingLine = std::string_view::npos; // 項目の中で説明を終える最初の見出行（無ければ指定無，整形仕様 8.4.4）
		size_t CloseLine = std::string_view::npos; // XML の閉タグの最初の論理行（其の他は指定無）
		size_t CloseOffset = 0; // XML の閉タグの行内の開始位置
		size_t OpenLine = std::string_view::npos; // XML の開始タグを終える論理行（其の他は指定無）
		size_t OpenOffset = 0; // XML の開始タグを終える `>` の行内の位置
		bool IsSelfClosing = false; // XML の自己終了要素か
		bool HasXmlDescription = false; // XML の属性と外側のタグを除いた内容の有無
		bool IsOpen = false; // 開いた儘のコード例で終わるか（後に置く論理行は其のコード例の中へ入る）
		std::shared_ptr<const std::string> DecodedName{}; // 文字参照を持つ比較名の所有（項目の移動・コピー後も参照を保つ）
		std::shared_ptr<const DocItem> ReadingItem{}; // 展開後の値で確定した項目の範囲
		std::shared_ptr<const std::vector<std::string>> ReadingLines{}; // 比較名と説明を読む本文の所有
	};

	// ドキュメントの論理行の読取情報と元の綴りの対応
	struct DocReading {
		std::vector<bool> Code{}; // 展開後の論理行のコード判定
		std::vector<std::vector<unsigned char>> Protected{}; // 論理行内のコード例・引用値の保護範囲
		std::shared_ptr<const std::vector<std::string>> Lines{}; // 展開後の論理行（展開が無ければ元の行を読む）
		std::vector<std::vector<std::pair<size_t, size_t>>> OriginalPositions{}; // 各境界に対応する元の論理行と行内位置
		std::vector<size_t> GroupStarts{}; // 展開後のドキュメントの区間の開始
		uint8_t UnreadRanges = 0; // 形式が行内のタグを読まない保持範囲の種類（`CodeRangeKind` の和，整形仕様 8.4.8）
		std::vector<uint32_t> Indents{}; // 展開後の論理行の元のインデント（正規化の後の本文では空，整形仕様 8.4.2）
		std::vector<bool> DeepLines{}; // 見出と読めない桁迄下げた論理行か（インデントを持たない正規化の後の本文では空，整形仕様 8.4.4，8.4.6）
		bool HasHeadings = false; // 形式が見出行を読むか（整形仕様 8.4.4）
		bool IsOpen = false; // 最後の論理行の後も開いた儘のコード例が在るか
	};

	using DocParamIdx = std::optional<std::unordered_set<std::string_view>>; // 同じシグネチャの本文世代と静的解析で共有する仮引数名のインデックス（最初の必要時に構築）

	// ドキュメントの認識・論理行・項目・対象を読む共通判定（記録と構文を変更しない）
	class DocCommentReader {
	private:

		// ドキュメントの同期と検証の協調
		friend class DocCommentSynchronizer;
		friend struct DocCommentReaderAccess; // 説明対象と論理行の範囲を照合する検証ツール

		// 説明対象を求めるノードの所属（照会したノードと其の祖先だけを１度ずつ求める，整形仕様 8.1，10.2）
		using TargetTables = DocTargetTables; // コメント経路が共有する所属の控え

		template<class Append> static void ForLogicalLines(const CommentRecord &Record, Append &&Write); // ドキュメントの論理行の範囲の訪問関数

		// ドキュメントの名前と見出の読取
		static constexpr std::string_view TagNameChars = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ_abcdefghijklmnopqrstuvwxyz"; // タグの名前の字
		static std::string_view GetLogicalText(const CommentRecord &Record); // 記法に従う論理行範囲の参照の取得関数

		static bool HasConsumedTagWord(
			const NotationRules &Rules,
			const std::span<const std::string_view> Words,
			std::string_view &View
		); // タグの語の消費関数

		static void SkipSpace(std::string_view &View); // 先頭空白の読飛し関数
		static void SkipBracketed(const unsigned char Open, const unsigned char Close, std::string_view &View); // 括弧範囲の読飛し関数
		static size_t TokenLen(const std::string_view View); // 先頭トークン長の取得関数
		static bool HasSkippedArgument(const NotationRules &Rules, bool IsType, std::string_view &View); // 説明項目の引数の読飛し関数
		static std::string_view GetLineOf(const DocItem &Item, const std::vector<std::string> &Lines, const size_t Idx); // 項目の本文の取得関数
		static bool IsValMember(const SyntaxModel &Syntax, const NodeId Node); // 値として作る物のメンバーかの判定関数
		static bool IsInitialVal(const SyntaxModel &Syntax, const NodeId Node); // 宣言の初期値かの判定関数
		static bool IsOutsideDecl(const SyntaxModel &Syntax, const NodeId Node); // 宣言の部分でない所かの判定関数
		static bool IsTypeMemberSeq(const SyntaxModel &Syntax, const NodeId Node); // 型のメンバーの並びかの判定関数
		static bool IsDeclPartBranch(const SyntaxModel &Syntax, const NodeId Node); // 宣言の部分を選ぶ条件付前処理の枝かの判定関数
		static NodeId GetDeclTargetOf(const SyntaxModel &Syntax, const NodeId Node, const bool IsAnchor, const NodeId Inherited); // ノードの所属する宣言の取得関数
		static bool IsHeaderEnd(const SyntaxModel &Syntax, const NodeId Def, const NodeId Child); // 定義の見出を終える子かの判定関数
		static NodeId GetHeaderTargetOf(const SyntaxModel &Syntax, const NodeId Def, const NodeId Anchor); // 見出の中の物の所属先の取得関数

		static std::string_view GetLeadingName(
			std::string_view View,
			size_t *const Consumed = nullptr,
			const std::string_view Terminators = DocLabelTerminators
		); // 先頭の名前の取得関数

		static std::string_view GetParamName(const NotationRules &Rules, const std::string_view View, size_t *const Consumed = nullptr); // ドキュメント形式の規則に従う仮引数名の取得関数

		static std::string_view Callout(
			const std::string_view Line,
			std::string_view &Rest,
			const std::string_view Terminators = DocLabelTerminators
		); // Swift の説明項目のラベルの取得関数

		static bool IsItemWord(const NotationRules &Rules, const std::string_view Word, const DocDescription Item); // ドキュメント形式の語彙の項目の語かの判定関数
		static const DocAttributeCommand *FindAttributeCommand(const NotationRules &Rules, const std::string_view Name); // ドキュメントの対象と其の属性・区間を示すコマンドの取得関数
		static bool HasConsumedParamHeader(const NotationRules &Rules, std::string_view &View); // 仮引数のタグの見出の消費関数
		static std::string_view GetParamTagName(const NotationRules &Rules, const std::string_view LogicalLine); // 仮引数のタグの引数名取得関数
		static bool HasConsumedReturnHeader(const NotationRules &Rules, std::string_view &View); // 戻値のタグの見出の消費関数
		static bool IsTypeDecl(const SyntaxModel &Syntax, const NodeId Node); // 型を宣言するノードかの判定関数
		// ドキュメントの解析と整合の内部操作
		static std::string_view GetParentName(const std::string_view ItemName); // 仮引数のメンバーの項目の親の名前の取得関数
		static std::optional<std::string> DecodeXmlName(const std::string_view Name); // XML 属性の文字参照をデコードした比較名の取得関数
		static std::string_view GetNewDocMarker(const NotationRules &Rules); // 新しいドキュメントを書く行形式の記号の取得関数
		static uint32_t GetHeaderEndOf(const SyntaxModel &Syntax, const NodeId Def, TargetTables &Tables); // 定義の見出を終える子の位置の取得関数
		static NodeId GetLeadDefOf(const SyntaxModel &Syntax, const NodeId Prefix, const uint32_t End, TargetTables &Tables); // 前置の属性の後の，見出に属さない定義の内の最後の物の取得関数
		static const DocTargetFacts &GetFactsOf(const SyntaxModel &Syntax, const NodeId Node, TargetTables &Tables); // ノードの走査で決まる所属の取得関数
		static TargetTables TablesOf(const SyntaxModel &Syntax, const std::span<const DocumentationSite> Sites); // 説明対象を求める所属の控えの作成関数
		static NodeId GetDefOf(const SyntaxModel &Syntax, const NodeId Node, TargetTables &Tables); // アンカー・ラッパー・見出のノードが属する定義の取得関数
		static bool IsMergeable(const CommentRecord &Comment); // ドキュメントへ統合し得る独立コメント又は同期する既存ドキュメントかの判定関数

		static std::vector<bool> GetDeepLines(
			const std::vector<std::string> &Lines,
			const std::span<const uint32_t> Indents,
			const std::span<const size_t> GroupStarts,
			const std::vector<bool> &Code
		); // 見出と読めない桁迄下げた論理行の判定関数

		static bool IsCodeLine(
			const bool IsXmlDoc,
			const std::string_view Line,
			const std::span<const unsigned char> Protected,
			const std::span<const std::string_view> CodeElements
		); // 項目の解析から除くコード行かの判定関数

		static std::optional<std::vector<DocItem>> ItemsOf(
			const NotationRules &Rules,
			const std::vector<std::string> &Lines,
			const Signature &FunctionSig,
			const std::optional<DocReading> &CodeStarts,
			const std::span<const size_t> GroupStarts,
			DocParamIdx &ParamIdx
		); // 論理行の本文開始のコード判定に従う項目への分割関数

		static uint16_t KeptTokensBefore(
			const SyntaxModel &Syntax,
			const CommentRepository::RemovedTokenCounts &Removed,
			const NodeId Anchor,
			const uint16_t TokensBefore
		); // 先行コメントとアンカーの間の無名トークンの内，正規化後の構文に残る物の数の取得関数

		static NodeId GetCrossedToken(const SyntaxModel &Syntax, const NodeId Anchor, const uint16_t TokensBefore, const Role Kind); // 先行コメントとアンカーの間の，役割を持つ無名トークンの取得関数
		static NodeId GetDocTargetOf(const SyntaxModel &Syntax, const NodeId Anchor, const CommentKind Kind, TargetTables &Tables); // アンカーのドキュメントの説明対象の取得関数

		static NodeId GetPrevMemberOf(
			const SyntaxModel &Syntax,
			const CommentRepository::RemovedTokenCounts &Removed,
			const CommentRecord &Record
		); // 前のメンバーのドキュメントが説明するメンバーの取得関数

	public:

		// ドキュメントの識別と論理行の操作
		static bool IsDocBlock(const CommentRecord &Record); // 記録の出力がドキュメント専用の囲みの記法かの判定関数
		static std::string_view GetDocLineMarker(const CommentRecord &Record); // 記録の出力のドキュメントの行記号の取得関数
		static bool IsAtLineStart(const LaidOutCode &Code, const NodeId Node); // 確定した配置でノードが行の最初の内容から始まるかの判定関数
		static bool IsItemElement(const NotationRules &Rules, const std::string_view Name); // 説明項目の要素名・ラベルかの判定関数
		static std::string_view GetItemTagName(const NotationRules &Rules, const std::string_view Line); // 説明項目を始めるタグの名前の取得関数
		static size_t GetTypeWordsEnd(const std::string_view Text, const size_t Begin, const size_t LineEnd); // 裸の型の記法の引数の並びの終わりの取得関数
		static size_t GetArgumentEnd(const NotationRules &Rules, const std::string_view Text, const size_t Begin, const size_t LineEnd); // 説明項目の引数の終わりの取得関数

		static size_t GetDescriptionStart(
			const NotationRules &Rules,
			const std::string_view Text,
			const std::string_view Following = {}
		); // 説明項目の記法と引数の後の本文位置の取得関数

		static bool HasItemDescription(const NotationRules &Rules, const DocItem &Item, const std::vector<std::string> &Lines); // 仮引数・戻値・失敗条件の項目の説明の有無の判定関数
		static std::string NewItemLine(const NotationRules &Rules, const DocDescription Item, const std::string_view Name); // 説明項目の新しい論理行の生成関数
		static bool IsPlainDocForm(const NotationRules &Rules); // ドキュメントを通常コメントと同じ記法で書く形式かの判定関数
		static bool IsDoc(const CommentRecord &Record); // 記録の出力がドキュメントかの判定関数
		static void AppendLogicalLines(const CommentRecord &Record, std::vector<std::string> &Lines); // 記録の論理行を格納先へ直接追加する関数
		static size_t GetListMarkSize(const std::string_view Line); // 箇条の項目を始める記号の長さの取得関数

		static bool IsListItemLine(
			const NotationRules &Rules,
			const std::string_view Line,
			bool &IsInList,
			std::string_view *const ParamName = nullptr
		); // 箇条で書く説明項目の論理行かの判定関数

		static std::optional<char32_t> ReadXmlReference(const std::string_view Text, size_t &Pos); // XML の文字参照の読取関数

		// ドキュメントの対象と構造の共通操作
		static std::vector<NodeId> GetDocTargets(
			const SyntaxModel &Syntax,
			const CommentRepository &Comments,
			std::optional<DocTargetTables> *const SharedTables = nullptr
		); // 記録毎のドキュメントの説明対象の取得関数

		static std::vector<NodeId> GetDocDefinitionTargets(const SyntaxModel &Syntax, const CommentRepository &Comments); // 所属確定済の説明を関数の定義へ対応付ける取得関数

		static std::vector<NodeId> PlacedTargets(
			const SyntaxModel &Syntax,
			const LaidOutCode &Code,
			const std::span<const CommentRecord> Records,
			std::vector<NodeId> Targets
		); // 確定した配置でドキュメントとして置く記録毎の説明対象の取得関数

		// ドキュメントの解析の公開操作
		static uint8_t GetUnreadRangesOf(const NotationRules &Rules, const std::optional<DocumentFormId> Form); // 形式が行内のタグを読まない保持範囲の種類の取得関数
		static bool HasHeadingsOf(const NotationRules &Rules, const std::optional<DocumentFormId> Form); // 形式が見出行を読むかの判定関数

		static std::optional<DocReading> CodeLineStarts(
			const NotationRules &Rules,
			const std::optional<DocumentFormId> Form,
			const std::vector<std::string> &Lines,
			const CommentStructure *const Previous = nullptr,
			const std::span<const size_t> GroupStarts = std::span<const size_t>(),
			const std::span<const uint32_t> Indents = std::span<const uint32_t>()
		); // 項目の解析から除くコード行の判定関数（閉じないコード領域を持つドキュメントは無い）

		static bool IsAttributeCommandLine(const NotationRules &Rules, const std::string_view Line); // ドキュメントの対象と其の属性・区間を示すコマンドだけの論理行かの判定関数

		static bool HasSummary(
			const NotationRules &Rules,
			const std::vector<std::string> &Lines,
			const std::vector<DocItem> &Items,
			const std::string_view Name
		); // ドキュメントの概要の有無の判定関数

		static DocReading DocCodeStarts(const CommentRecord &Record, const std::span<const unsigned char> Protected); // 共有する本文構造からドキュメントの論理行のコード判定と保護範囲を取り出す関数

		static std::optional<std::vector<DocItem>> ParseItems(
			const NotationRules &Rules,
			const std::vector<std::string> &Lines,
			const Signature &FunctionSig,
			const std::optional<DocReading> &CodeStarts,
			DocParamIdx &ParamIdx,
			const std::span<const size_t> GroupStarts = std::span<const size_t>()
		); // ドキュメントの論理行の項目への分割関数（同期出来ないドキュメントは空）

		static std::vector<std::pair<size_t, size_t>> GetBodyStarts(
			const NotationRules &Rules,
			const std::vector<std::string> &Lines,
			const std::optional<DocReading> &CodeStarts
		); // 括弧・クォートの対応を決める本文の境界の取得関数

		DocCommentReader() = delete;
	};
} // namespace Core
