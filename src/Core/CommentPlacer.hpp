#pragma once

#include "CommentRepository.hpp"
#include "NodeId.hpp"
#include "OutputPosition.hpp"
#include "../Util/LayoutTypes.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Core {
	// 配置時に除いたコメントの理由と範囲
	struct CommentDrop {
		std::string_view Reason; // 置けない理由（空なら除いて居ない）
		std::string Lines; // 除いた行のテキスト（空なら記録の全体）
	};

	// コメント配置クラス（確定したコードの配置枠へコメントを割り当て，配置計画だけを返す，整形仕様 8.5）
	class CommentPlacer {
	private:

		friend struct CommentPlacerAccess; // 検証ツールの観測用の関数

		enum class Adjacent : uint8_t {Code, Newline, OpenBracket, Space, Tab}; // 挿入位置の前の字の種類（区切の空白を置くかの判断に使う）

		// 直前に置いた文中のコメントの位置と，其れより後で置場の無い事を確かめた範囲の終わり
		struct InlineReach {
			uint32_t Offset = 0; // 置いた位置
			uint32_t CheckedEnd = 0; // 確かめた範囲の終わりの位置
		};

		// 配置枠を決めたコメント（断片・種類・位置・原文順に並べて描画する）
		struct Candidate {
			CommentSlotKind Where = CommentSlotKind::BeforeLine; // 配置枠の種類
			uint32_t Fragment = 0; // 配置枠の断片
			uint32_t Offset = 0; // 文中の配置枠のテキストの位置
			size_t Tabs = 0; // 独立した行へ置く時のタブの段数（後続のコード行の深さ）
			const CommentRecord *Record = nullptr; // 元の記録
			std::string Text; // 記号と本文を合成したテキスト
			bool IsDoc = false; // ドキュメントとして描く記録か
			bool IsBeforeCodeEnd = false; // 埋込コードを閉じる境界の前へ行末の形で置くコメントか（境界がコードの行の終端）
			bool ShouldConvertMemberDoc = false; // 同行の後続コードを持つメンバー専用の記号を通常記法へ替えるか
			bool IsRequired = false; // 置けなくても脱落させない記録か（整形仕様 8.1 で認識した独立行のドキュメントと前のメンバーのドキュメント，通常コメントとして置く物を含む）
		};

		// 配置枠と描画した物理行の組（配置枠の整列は合成が行う）
		struct RenderedComment {
			std::vector<std::string> Lines; // 物理行の並び（区切の空白とインデントを含む）
			CommentSlotId Slot;
			const CommentRecord *Record; // 割当の元の入力記録
			bool IsRequired; // 置けなくても脱落させない記録か
		};

		// 配置位置の照会と配置候補の収集
		static uint32_t GetFragmentAt(const LaidOutCode &Code, const uint32_t Offset); // テキストの位置を含む断片の取得関数
		static bool IsFollowedByCode(const LaidOutCode &Code, const uint32_t Offset); // テキストの位置の後に同じ行のコードが続くかの判定関数
		static bool HasShape(const CodePiece *const Piece, const uint16_t Shapes); // トークン片の形の判定関数
		static bool IsAfterCode(const LaidOutCode &Code, const uint32_t Offset); // テキストの位置の前に同じ行のコードが在るかの判定関数
		static const CodePiece *GetPieceCovering(const LaidOutCode &Code, const uint32_t Offset); // テキストの位置の字を含むトークン片の取得関数
		static bool CanHoldAt(const LaidOutCode &Code, const uint32_t Offset, const bool HasBreak, const bool IsInOwnGap = false); // テキストの位置に囲みのコメントを置けるかの判定関数
		static bool IsLineCommentStart(const NotationRules &Rules, const std::string_view Text); // 行末迄を本文とするコメントかの判定関数
		static void ConfirmDrop(const bool IsRequired, const std::string_view Reason, CommentDrop &Noted); // 置けないコメントの脱落の可否の確認関数
		static bool HasTrait(const AnchorMembership &Membership, const NodeId Node, const uint32_t Traits); // ノードが性質の何れかを持つかの判定関数
		static const NodeMembership &MemberOf(const AnchorMembership &Membership, const NodeId Node); // ノードの所属の取得関数
		static NodeId ParentOf(const AnchorMembership &Membership, const NodeId Node); // ノードの親の取得関数
		static const NodeSpan &SpanOf(const AnchorPositionMap &Anchors, const NodeId Node); // ノードの出力上の範囲の取得関数
		static bool HasFixedHead(const AnchorMembership &Membership, NodeId Node); // 直前にコメントを置けない頭を共有するかの判定関数

		static std::optional<uint32_t> InlineAfter(
			const LaidOutCode &Code,
			const AnchorMembership &Membership,
			const CommentRecord &Record,
			const std::optional<InlineReach> &Reach,
			const bool IsAtCodeEnd,
			std::unordered_map<NodeId, std::vector<uint32_t>> &InsideTokens,
			std::unordered_map<NodeId, NodeId> &LastTokens
		); // アンカーの後の文中コメントの置場の取得関数

		static std::optional<uint32_t> InlineBefore(
			const LaidOutCode &Code,
			const AnchorMembership &Membership,
			const CommentRecord &Record,
			const NodeId Stmt,
			const uint32_t Limit,
			const bool HasBreak,
			const std::unordered_set<uint32_t> &BlockFree,
			const std::optional<InlineReach> &Reach
		); // 文中コメントの，元の位置より前に在る最も近い置場の取得関数

		static bool IsAfterEmptyBraces(const LaidOutCode &Code, const uint32_t Offset); // テキストの位置の直前が空の波括弧かの判定関数

		static uint32_t TokenRunStart(
			const LaidOutCode &Code,
			const AnchorMembership &Membership,
			const NodeId Anchor,
			const uint16_t Limit
		); // アンカーの直前に続く無名のトークンの並びの始まりの取得関数

		static std::optional<uint32_t> GetLineBefore(const LaidOutCode &Code, uint32_t Fragment); // 前の空行でない断片の取得関数

		static std::optional<uint32_t> GetAnchorLine(
			const LaidOutCode &Code,
			const AnchorMembership &Membership,
			const CommentRecord &Record
		); // 行末コメントのアンカーの行の取得関数

		static uint32_t GetLineAfterVerbatim(const LaidOutCode &Code, uint32_t Fragment); // 逐語の終わる断片の取得関数

		// 配置枠と本文描画の内部操作
		static std::string LineFormOf(
			const NotationRules &Rules,
			const CommentRecord &Record,
			const std::string_view Text,
			const std::string_view Composed,
			const bool IsDoc,
			const bool IsOpaque,
			const bool IsBeforeDocBlock
		); // 行コメントへ揃える記録の行形式のテキストの取得関数

		static std::string StackLineEnd(const NotationRules &Rules, const std::string_view Text); // 行末へ積む形への変換関数

		static std::vector<Candidate> CollectCandidates(
			const LaidOutCode &Code,
			const CommentRepository &Comments,
			std::vector<std::pair<uint32_t, uint32_t>> &OpaqueRanges,
			std::vector<CommentDrop> &Reasons
		); // 配置枠の決定関数

		static bool IsOpaqueAt(
			const std::span<const std::pair<uint32_t, uint32_t>> OpaqueRanges,
			const uint32_t Dst,
			const bool IsBeforeLine
		); // 置場が元の記法を保つ範囲の内に在るかの判定関数

		static std::string_view RenderBody(
			const NotationRules &Rules,
			const Candidate &Found,
			const CommentSlotKind Where,
			const bool IsOpaque,
			const bool IsBeforeDocBlock,
			std::string &Buf
		); // 配置枠に応じた出力記法の本文の取得関数

		static std::vector<std::string> RenderLines(
			const std::string_view TextView,
			const size_t Tabs,
			const bool IsIndentFirst,
			const bool HasHeadFrames
		); // コメント本文の描画関数

		static Adjacent GetAdjacentBefore(const LaidOutCode &Code, const uint32_t Offset, const uint32_t Content); // テキストの位置の直前の字の種類の取得関数
		static Adjacent GetAdjacentOf(const unsigned char Char); // 描画したコメントの最後の字の種類の取得関数

		static bool IsUnplaceableLineEnd(
			const Candidate &Found,
			const std::string_view Body,
			const bool IsAfterLineComment,
			CommentDrop &Noted
		); // 行末へ置けない行末コメントかの判定関数

		static CommentPlacementPlan BuildPlan(
			const LaidOutCode &Code,
			const CommentRepository &Comments,
			std::vector<RenderedComment> &&Items,
			std::vector<CommentDrop> &Reasons,
			const std::function<std::optional<bool>(std::string_view)> &IsHeadKept
		); // 配置計画の構築関数

		static CommentPlacementPlan PlaceLocal(
			const LaidOutCode &Code,
			const CommentRepository &Comments,
			std::vector<CommentDrop> &Reasons,
			const std::function<std::optional<bool>(std::string_view)> &IsHeadKept
		); // 単独の所有記録の共通配置関数

	public:

		// コメント配置の公開操作
		static std::vector<std::optional<uint32_t>> GetSlotNumbers(
			const LaidOutCode &Code,
			const CommentRepository &Comments,
			std::vector<bool> &CanStack
		); // 記録毎の配置枠の番号と，行形式で行末へ積む配置枠かの取得関数

		static CommentPlacementPlan Place(
			const LaidOutCode &Code,
			const CommentRepository &Comments,
			std::unordered_map<NodeId, std::vector<CommentDrop>> &Reasons,
			const std::function<std::optional<bool>(std::string_view)> &IsHeadKept = nullptr
		); // コメント配置と脱落理由の取得関数

		CommentPlacer() = delete;
	};
} // namespace Core
