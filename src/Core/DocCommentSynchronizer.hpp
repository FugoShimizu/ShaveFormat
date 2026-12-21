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
#include <vector>

namespace Core {
	// ドキュメントのシグネチャ同期と配置に従うグループの確定
	class DocCommentSynchronizer : public DocCommentReader {
	private:

		friend struct DocCommentSynchronizerAccess; // 埋込ドキュメントの分離と生成を呼ぶ検証ツール

		struct DocCoverage {
			// 既存の説明項目の補完状況
			std::unordered_set<std::string> Names; // 同じ定義の既存項目が説明する仮引数名
			bool HasReturn = false; // 同じ定義の既存の戻値の項目の有無
		};

		// 説明項目と本文の内部同期
		static void CoverItems(const std::optional<std::vector<DocItem>> &Items, DocCoverage &Coverage); // 既存項目の補完済の対象の記録関数
		static void NormalizeTagSynonym(const NotationRules &Rules, std::string &Line); // 同義のタグの規約の綴りへの統一関数
		static void NormalizeItemHead(const NotationRules &Rules, const DocItem &Item, std::string &Head); // 項目の最初の論理行の同義の記法の統一関数
		static void NormalizeLoneDoc(const std::span<const size_t> Indices, CommentRecordList &Records); // 纏めないドキュメントの同義の記法の統一関数
		static std::string NewParamLine(const NotationRules &Rules, const std::string_view Name); // 仮引数の新しい項目の論理行の生成関数
		static std::string_view GetNewReturnLine(const NotationRules &Rules); // 戻値の新しい項目の論理行の取得関数

		static void AssignDocBody(
			const std::vector<std::string> &Lines,
			const std::span<const uint8_t> SplitHeads,
			CommentRecord &Record
		); // 同期した内容の有る論理行だけの本文と，其の本文で分割で頭を作った論理行の番号の格納関数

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
			std::vector<std::string> &Lines,
			std::vector<size_t> &GroupStarts
		); // 定義の直前の通常コメントのドキュメントの説明への統合関数

		static bool SplitSentenceLines(
			const NotationRules &Rules,
			const std::optional<DocumentFormId> Form,
			const CommentStructure *const Previous,
			std::vector<std::string> &Lines,
			std::vector<size_t> &GroupStarts,
			std::vector<uint8_t> &SplitHeads
		); // 論理行の文毎の分割関数

		static std::vector<std::string> SynchronizeLines(
			const NotationRules &Rules,
			const std::optional<DocumentFormId> Form,
			const CommentStructure *const Previous,
			const Signature &FunctionSig,
			std::vector<std::string> &&Lines,
			const std::vector<std::string> &Before,
			const std::vector<std::string> &After,
			std::vector<size_t> GroupStarts,
			std::vector<uint8_t> &SplitHeads,
			const Signature *const Completion = nullptr,
			DocCoverage *const Coverage = nullptr,
			const std::function<bool(std::string_view)> &IsOutsideBody = nullptr
		); // 本文世代毎の項目を共有する説明の統合・整合関数

		static void SplitEmbedded(CommentRepository &Comments); // 埋込ドキュメントの後続文の所属の分離関数
		static void NormalizeTargetDocs(const SyntaxModel &Syntax, CommentRepository &Comments); // 同期しないドキュメントの同義の記法の統一関数
		static void SettleLineBoundaries(const SyntaxModel &Syntax, const LaidOutCode &Code, CommentRepository &Comments); // 確定済のコード行に依るドキュメントの種別と後続境界の確定関数
		static void SynchronizeRecords(const SyntaxModel &Syntax, const LaidOutCode &Code, CommentRepository &Comments); // ドキュメントコメントの生成と補正関数
		static void RecognizeDocs(const SyntaxModel &Syntax, const LaidOutCode &Code, CommentRepository &Comments); // 同期の後の記録毎の種別の判定関数
		static void ConfirmGroups(const SyntaxModel &Syntax, CommentRepository &Comments); // ドキュメントの位置が確定した後のグループの所属の確定関数

	public:

		// 論理行・ドキュメントと配置グループの整合
		static std::vector<std::string> ReconcileLogicalLines(
			const NotationRules &Rules,
			const std::vector<std::string> &Existing,
			const Signature &FunctionSig,
			const std::optional<std::vector<DocItem>> &Items,
			const Signature *const Completion = nullptr,
			const std::span<const size_t> GroupStarts = std::span<const size_t>(),
			const std::span<const uint8_t> SplitHeads = std::span<const uint8_t>(),
			std::vector<uint8_t> *const ResultHeads = nullptr,
			const std::function<bool(std::string_view)> &IsOutsideBody = nullptr
		); // 既存論理行とシグネチャからの論理行整合関数

		static void Synchronize(const SyntaxModel &Syntax, const LaidOutCode &Code, CommentRepository &Comments); // ドキュメントの同期と所属の確定関数

		DocCommentSynchronizer() = delete; // コンストラクター（禁止）
	};
} // namespace Core
