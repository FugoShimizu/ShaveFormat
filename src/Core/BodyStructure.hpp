#pragma once

#include "SyntaxModel.hpp"
#include "../Util/LayoutTypes.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Core {
	// 本体の波括弧の付与又は除去の意味候補
	struct BodyBraceCandidate {
		NodeId Body = NoNode; // 判定する本体
		bool IsAdd = false; // 付与か（偽は除去）
		std::vector<NodeId> Layers{}; // 除くブロック（外側から）
		const CanonicalForm *Form = nullptr; // 本体を持つ構文の波括弧のブロックの生成形式
	};

	// 子から親へ波括弧の意味条件を共有する走査状態
	struct BodyBraceScan {
		const SyntaxModel &Syntax; // 変更しない構文
		std::vector<BodyBraceCandidate> Candidates{}; // 波括弧の変更候補
		std::unordered_map<NodeId, bool> Forms{}; // 内側から確定する本体の波括弧
		std::unordered_map<NodeId, bool> ContinuedEnds{}; // 右端の後へ演算子が続くかを確定した祖先
		std::optional<std::unordered_set<NodeId>> TypeArgBodies{}; // 波括弧が型引数の並びの読みを止める本体
		bool ShouldRequireForms = true; // 書換計画へ使う生成形式も必要か（行数の照会では不要）
	};

	// 同じ構文から１度だけ求める，飽和させたコード行数
	struct BodyLineCount {
		uint8_t Content = 0; // 本体の外側の開閉を除く行数
		uint8_t Total = 0; // 必須の開閉を含む行数
		bool IsCounted = false; // 行数を確定済か
	};

	// 関数とネストした関数で共有する，変更不能な構文の行数の事実
	struct BodyLineScan {
		BodyBraceScan Braces; // 正規化と同じ意味条件の波括弧の事実
		std::vector<BodyLineCount> Counts{}; // ノード番号で引く確定したコード行数
		const std::vector<bool> &IsBodyInline; // 静的解析の共通走査で確定した単行制約
		const DeclRowTable *DeclRows = nullptr; // 幅で２つ以上の宣言へ分けた統合宣言毎の，各宣言の最初の宣言子の番号
	};

	// 波括弧の意味上の必要性と，幅に依存しない本体の行数を読む共通部品
	class BodyStructure {
	private:

		static bool IsEmptyBracedBody(const SyntaxModel &Syntax, NodeId Body); // 空の波括弧で終わる本体かの判定関数
		static bool HasElseBranch(const SyntaxModel &Syntax, const NodeId Node); // `else` の枝を持つ分岐かの判定関数
		static bool HasClauseLineBreak(const SyntaxModel &Syntax, NodeId Node, const std::unordered_map<NodeId, bool> &BraceForms); // 枝又は終端の前で改行を要する制御文かの判定関数
		static bool IsTypeArgBody(BodyBraceScan &Scan, const NodeId Body); // 波括弧が型引数の並びの読みを止める本体かの判定関数
		static bool IsFollowedByElse(const SyntaxModel &Syntax, const NodeId Body); // 後に `else` が続く本体かの判定関数
		static NodeId GetLabeledStmt(const SyntaxModel &Syntax, NodeId Node); // 前置のラベル・アノテーションと切替の節の見出を除いた唯一の文の取得関数
		static bool IsOpenBodyPart(const SyntaxModel &Syntax, const NodeId Part); // 定義の本体を選ぶ枝の本体の部品が本体を閉じずに次の部品へ続くかの判定関数
		static bool IsContinuedEnd(BodyBraceScan &Scan, const NodeId Node); // 式を右端に持つノードの後へ演算子が続くかの判定関数

		static bool HasOpenIfSuffix(
			const SyntaxModel &Syntax,
			NodeId Node,
			const bool IsThroughBraces,
			const std::unordered_map<NodeId, bool> &BraceForms
		); // 後続の枝を受け得る開いた `if` で終わるかの判定関数

		void CollectBodyBraces(
			BodyBraceScan &Scan,
			const NodeId Body,
			const NodeId ValHost,
			const NodeId Owner,
			const bool IsElseBody
		) const; // 制御本体の波括弧の付与・除去の候補の収集関数

		void CollectBranchBraces(BodyBraceScan &Scan, const NodeId Node, const NodeId Parent, const NodeId Next) const; // 枝の値を結果にする式の本体の波括弧の候補の収集関数
		void CollectOwner(BodyBraceScan &Scan, const NodeId Node) const; // １所有者の波括弧の意味候補の収集関数

	public:

		static bool IsDirective(const SyntaxModel &Syntax, const NodeId Node); // 物理行を占めるディレクティブかの判定関数
		static bool IsHeaderField(const SyntaxModel &Syntax, const NodeId Child); // 見出の部品のフィールドの子かの共通判定関数
		static bool IsBodyBranch(const SyntaxModel &Syntax, const NodeId Branch, const bool IsOuterBodyBranch, const bool IsBody); // 定義の本体を選ぶ条件付前処理の枝として辿るかの判定関数

		static bool IsBodyPart(
			const SyntaxModel &Syntax,
			const NodeId Part,
			const bool IsBodyBranch,
			const NodeId Prev,
			const bool IsPrevBody
		); // 定義の本体を選ぶ枝の部品が定義の本体の部品かの判定関数

		static size_t CountRequiredLines(BodyLineScan &Scan, const NodeId Body); // コメントと幅だけの展開を除いた本体の行数の取得関数（３行で飽和）
		void CollectCandidates(BodyBraceScan &Scan, const NodeId Node) const; // １所有者の波括弧の意味候補の収集関数
	};
} // namespace Core
