#pragma once

#include "ParsedTree.hpp"
#include "../Core/NodeId.hpp"
#include <cstdint>
#include <optional>

// 入力で確定したエラー領域の最初の破損の位置（部分整形の警告の位置）
struct ErrorZone {
	Core::NodeId Owner = Core::NoNode; // 最初の破損を含むか其の後に続くトークン又は逐語領域のノード
	uint32_t Offset = 0; // ノードのテキストの中の最初の破損の位置
};

// 入力の問題（整形仕様 4.2，部分整形で警告する位置と理由の為だけに保持し，中核工程へ渡さない）
struct InputIssues {
	std::optional<ErrorZone> FirstError; // 最初の破損を含むエラー領域又は行の境界を確定出来ないマクロの使用（保護領域の無い入力は無）
	ParseIssue Diagnostic = ParseIssue::None; // 入力エラーと未識別構文の区分
};
