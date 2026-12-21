#pragma once

#include "FormatIR.hpp"
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace Core {
	// 行幅に依る選択を全て確定するクラス（整形仕様 4.1，行分割仕様）
	class LineBreaker {
	private:

		#if defined(ShaveFormatLineBreakerTestHooks)

		friend struct LineBreakerMeasurement; // テスト用の測定区間の観測

		using TrialLog = std::vector<std::pair<uint32_t, bool>>; // 測った合法形毎の測定区間の幅と収まったか（区間が分かれた形の幅は NoItem）

		#endif

		struct Resolver; // １回の解決の作業状態
		// 行分割の設定
		const size_t MaxChars; // １行の最大文字数（構築時に１度だけ受け取り，０は無制限）

		#if defined(ShaveFormatLineBreakerTestHooks)

		BrokenIR ResolveObserved(FormatIR IR, TrialLog *const Trials) const; // 製品の選択とテスト用の測定区間の観測を共有する解決関数

		#endif

	public:

		BrokenIR Resolve(FormatIR IR) const; // 選択の解決関数

		explicit LineBreaker(const size_t Chars); // コンストラクター（行幅上限の設定）
	};
} // namespace Core
