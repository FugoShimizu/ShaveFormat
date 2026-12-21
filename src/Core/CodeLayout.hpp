#pragma once

#include "FormatIR.hpp"
#include "NodeId.hpp"
#include "../Util/LayoutTypes.hpp"
#include <cstdint>

namespace Core {
	// 解決済の中間表現へのインデント・空行の具体化クラス（整形仕様 4.1，7.3）
	class CodeLayout {
	private:

		// コード配置の内部操作
		static uint16_t GetShapesOf(const GeneratedToken Generated); // 規則から生成したトークンの先頭・末尾の形の取得関数
		static void PlaceChild(LaidOutCode &Code, const RegionAttribute &Attribute, OwnedRegionSpan &Region); // 子の断片・アンカー・配置枠の親の深さへの具体化関数

	public:

		static LaidOutCode Materialize(BrokenIR &&IR); // 変更不能なコードの出力の構築関数

		CodeLayout() = delete;
	};
} // namespace Core
