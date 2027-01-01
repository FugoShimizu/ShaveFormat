#pragma once

#include "DocCommentReader.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Core {
	// ドキュメントのシグネチャ同期と配置に従うグループの確定
	class DocCommentSynchronizer : public DocCommentReader {
	private:

		friend struct DocCommentSynchronizerAccess; // 埋込ドキュメントの分離と生成を呼ぶ検証ツール

		// 既存の説明項目の補完状況
		struct DocCoverage {
			std::unordered_set<std::string> Names; // 同じ定義の既存項目が説明する仮引数名
			bool HasReturn = false; // 同じ定義の既存の戻値の項目の有無
		};

		// 統合・纏めをする記録の読直の結果
		struct MergedReading {
			std::vector<std::vector<size_t>> StackedStarts{}; // 記録毎の積んだ記号の開始位置（統合する通常コメントでない記録は空）
			std::vector<std::string> Lines{}; // 纏めた後の並びのドキュメントの論理行
			size_t DescriptionEnd = 0; // 説明の論理行の終わり（読み直さない記録では定めない）
		};

		// 説明項目と本文の内部同期
		static void CoverItems(const std::optional<std::vector<DocItem>> &Items, DocCoverage &Coverage); // 既存項目の補完済の対象の記録関数
		static void NormalizeTagSynonym(const NotationRules &Rules, std::string &Line); // 同義のタグの規約の綴りへの統一関数
		static void NormalizeItemHead(const NotationRules &Rules, const DocItem &Item, std::string &Head); // 項目の最初の論理行の同義の記法の統一関数

		static void NormalizeLoneDoc(
			const std::span<const size_t> Indices,
			const bool IsStoppedDef,
			const CommentStructure *const Previous,
			CommentRecordList &Records
		); // 纏めないドキュメントの同義の記法の統一と概要の位置の空の論理行の確定の関数

		static bool NeedsSummaryLine(
			const NotationRules &Rules,
			const std::vector<std::string> &Lines,
			const std::vector<DocItem> &Items,
			const std::function<bool(std::string_view)> &IsOutsideBody = nullptr
		); // 概要の位置へ空の論理行を置く，説明の無いドキュメントかの判定関数

		static std::string_view GetNewReturnLine(const NotationRules &Rules); // 戻値の新しい項目の論理行の取得関数
		static void AssignDocBody(const std::vector<std::string> &Lines, const BoolView IsLineSplitHead, CommentRecord &Record); // 同期した内容の有る論理行だけの本文と，其の本文で分割で頭を作った論理行の番号の格納関数
		static void AppendTextLines(const CommentRecord &Record, const std::span<const size_t> Starts, std::vector<std::string> &Lines); // 通常コメントの本文の論理行を加える関数

		static void AppendDescriptionLines(
			const CommentRecord &Record,
			const std::span<const size_t> Starts,
			std::vector<std::string> &Lines
		); // 通常コメントの論理行を説明の統合先へ加える関数

		static void MergeDescription(
			const NotationRules &Rules,
			const std::optional<std::vector<DocItem>> &Items,
			const std::vector<std::string> &Before,
			const std::vector<std::string> &After,
			const size_t DescriptionEnd,
			std::vector<std::string> &Lines
		); // 定義の直前の通常コメントのドキュメントの説明への統合関数

		static bool SplitSentenceLines(
			const NotationRules &Rules,
			const std::optional<DocReading> &Reading,
			const CommentStructure *const Previous,
			std::vector<std::string> &Lines,
			std::vector<bool> &IsLineSplitHead,
			std::vector<std::pair<size_t, size_t>> *Origins = nullptr
		); // 論理行の文毎の分割関数

		static void AppendDocLines(
			const std::span<const size_t> Docs,
			const std::span<const CommentRecord> Records,
			std::vector<std::string> &Lines,
			std::vector<uint32_t> &Indents,
			std::vector<size_t> &GroupStarts,
			std::vector<size_t> &RecordStarts
		); // 纏めるドキュメントの論理行と其の境界の追加関数

		static std::vector<std::string> GetSettledLines(
			const std::span<const size_t> Docs,
			const std::span<const CommentRecord> Records,
			const std::vector<std::string> &Lines,
			const std::span<const size_t> RecordStarts,
			const CommentStructure *const Previous
		); // 元のドキュメント毎の読取で行頭の区切子を除いた論理行の取得関数

		static MergedReading ReadMergedRecords(
			const NotationRules &Rules,
			const std::optional<DocumentFormId> Form,
			const CommentStructure *const Previous,
			const Signature &FunctionSig,
			const std::span<const size_t> Heads,
			const std::span<const size_t> Docs,
			const std::span<const size_t> Tails,
			const BoolView IsDocs,
			std::vector<CommentRecord> &Records
		); // 統合・纏めをする記録の行頭の区切子と積んだ記号の読直関数

		static std::vector<std::string> SynchronizeLines(
			const NotationRules &Rules,
			const std::optional<DocumentFormId> Form,
			const CommentStructure *const Previous,
			const Signature &FunctionSig,
			std::vector<std::string> &&Lines,
			const size_t DescriptionEnd,
			const std::vector<std::string> &Before,
			const std::vector<std::string> &After,
			std::vector<bool> &IsLineSplitHead,
			const Signature *const Completion = nullptr,
			DocCoverage *const Coverage = nullptr,
			const std::function<bool(std::string_view)> &IsOutsideBody = nullptr
		); // 本文世代毎の項目を共有する説明の統合・整合関数

		static void SplitRecords(CommentRepository &Comments); // 埋込ドキュメントとエンコーディング宣言の後続文の所属の分離関数
		static void NormalizeTargetDocs(const SyntaxModel &Syntax, CommentRepository &Comments); // 同期しないドキュメントの同義の記法の統一と概要の位置の空の論理行の確定の関数
		static std::vector<bool> SettleLineBoundaries(const SyntaxModel &Syntax, const LaidOutCode &Code, CommentRepository &Comments); // 確定済のコード行に依るドキュメントの種別と後続境界の確定関数
		static void SynchronizeRecords(const SyntaxModel &Syntax, const LaidOutCode &Code, CommentRepository &Comments); // ドキュメントコメントの生成と補正関数
		static void RecognizeDocs(const SyntaxModel &Syntax, const LaidOutCode &Code, CommentRepository &Comments); // 同期の後の記録毎の種別の判定関数
		static void ConfirmGroups(const SyntaxModel &Syntax, const LaidOutCode &Code, CommentRepository &Comments); // ドキュメントの位置が確定した後のグループの所属の確定関数

	public:

		// 論理行・ドキュメントと配置グループの整合
		static std::vector<std::string> ReconcileLogicalLines(
			const NotationRules &Rules,
			const std::vector<std::string> &Existing,
			const Signature &FunctionSig,
			const std::optional<std::vector<DocItem>> &Items,
			const Signature *const Completion = nullptr,
			const BoolView IsLineSplitHead = BoolView(),
			std::vector<bool> *const IsResultHead = nullptr,
			const std::function<bool(std::string_view)> &IsOutsideBody = nullptr
		); // 既存論理行とシグネチャからの論理行整合関数

		static void Synchronize(
			const SyntaxModel &Syntax,
			const LaidOutCode &Code,
			CommentRepository &Comments,
			const char32_t OpaqueBase = 0,
			const bool CanWiden = true,
			const bool HasSharedReferences = false
		); // ドキュメントの同期と所属の確定関数

		DocCommentSynchronizer() = delete; // コンストラクター（禁止）
	};
} // namespace Core
