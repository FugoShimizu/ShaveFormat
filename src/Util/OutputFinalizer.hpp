#pragma once

#include "LayoutTypes.hpp"
#include "SourceEncoding.hpp"
#include <string>

// 出力の確定を扱うクラス（確定済のコード断片と配置枠のコメントを其の順に出力のエンコーディングでシリアライズし，終端契約を満たす，整形仕様 5.1.1，7.4）
class OutputFinalizer {
public:

	static std::string Finalize(const LaidOutCode &Code, const CommentPlacementPlan &Plan, const OutputEncoding &Encoding); // 出力確定関数

	OutputFinalizer() = delete;
};
