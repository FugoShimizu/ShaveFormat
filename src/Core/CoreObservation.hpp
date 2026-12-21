#pragma once

#include "FormatIR.hpp"
#include "../Util/LayoutTypes.hpp"
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Core {
	// 検査指定時だけ所有する中核モデルの読取専用な観測
	class CoreObservation {
	private:

		// 構文の前順・生成形式・選択順位と出力用の観測記録
		std::vector<NodeId> Projected {}; // 投影時の前順のノード
		std::vector<NodeId> Normalized {}; // 正規化後の前順のノード
		std::unordered_map<NodeId, size_t> Positions {}; // 正規化後のノードの前順番号（１始まり）
		std::unordered_map<const CanonicalForm *, size_t> Forms {}; // 初めて現れた生成形式列の番号
		std::unordered_map<const KindDef *, size_t> Kinds {}; // 初めて現れた順の共通の種別の番号
		std::string Records {}; // 標準エラーへ渡す観測の行
		static std::string Hex(const std::string_view Text); // テキストの１６進表現の取得関数
		size_t GetPos(const NodeId Node) const; // 正規化後の前順番号の取得関数
		void Append(const size_t Val); // 数値フィールドの追記関数
		void AppendText(const std::string_view Text); // テキストフィールドの追記関数
		size_t ObserveKind(const KindDef *const Def); // 固定の種別定義の記録と番号の取得関数
		size_t ObserveForms(const CanonicalFormList &List); // 生成形式列の記録と番号の取得関数
		void ObserveFacts(const SyntaxModel &Syntax, const NodeId Id); // ノードの構文事実の記録関数

	public:

		// 構文・中間表現・配置の観測と記録の受渡
		void ObserveSyntax(const SyntaxModel &Syntax, const RewriteTrace &Trace); // 正規化した構文とアンカーの対応の記録関数
		std::string Take(); // 観測の所有権の受渡関数
		void ObserveFormat(const FormatIR &IR); // 幅非依存の中間表現の記録関数
		void ObserveBroken(const BrokenIR &IR); // 選択状態と解決済の出力順の記録関数
		void ObserveLayout(const SyntaxModel &Syntax, const LaidOutCode &Code); // 確定したコードの配置計画の記録関数

		explicit CoreObservation(const SyntaxModel &Syntax); // コンストラクター（投影時の前順を記録する）
	};
} // namespace Core
