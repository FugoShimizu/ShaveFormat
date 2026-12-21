#pragma once

#include "NodeId.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

class CommentPlacementPlan;
class LaidOutCode;

namespace Core {
	class SyntaxModel;

	// 最終テキスト上の位置
	struct OutputPoint {
		uint32_t Row = 0; // ０始まりの行番号
		uint32_t Column = 0; // 行頭からのバイト数
	};

	// 最終テキスト上の範囲と開始位置
	struct OutputRange {
		uint32_t Start = 0; // 最終テキストの開始バイト位置
		uint32_t End = 0; // 最終テキストの終了バイト位置（範囲に含まない）
		OutputPoint Point; // 範囲の開始位置の行番号と行内のバイト位置
	};

	// 配置したコメントの最終テキストの範囲
	struct PlacedComment {
		OutputRange Range; // 記号から本文の終わり迄の範囲（前置区切とインデントを除く）
		uint32_t FirstLine = 0; // 最初の物理行の最終テキストの始まり（前置区切とインデントを含む）
		size_t Insertion = 0; // 配置計画の割当の番号
	};

	// 最終テキストの行頭の位置表（配置の確定時に確定済のコード行とコメントの行数から１度作り，配置計画が持つ）
	class OutputLineTable {
	private:

		// 最終テキストの連続する断片（コードの行の一部又はコメントの物理行）
		struct Segment {
			uint32_t Start = 0; // 最終テキストの始まり
			uint32_t Size = 0; // バイト数
			uint32_t Fragment = 0; // コードの断片の番号（コメントの物理行では割当の番号）
			uint32_t Offset = 0; // コードのテキストの位置（コメントの物理行では行の番号）
			bool IsComment = false; // コメントの物理行か
		};

		// 行頭と断片・割当の位置
		std::vector<uint32_t> LineStarts; // 最終テキストの行頭の位置（昇順）
		std::vector<uint32_t> FragmentStarts; // 断片毎のコード行の最終テキストの始まり
		std::vector<uint32_t> FirstInlineOffsets; // 断片毎の累積挿入長の表の先頭（断片の数 + 1 個）
		std::vector<uint32_t> InlineOffsets; // 文中の割当を持つ断片だけの，コードの各バイト位置迄の累積挿入長
		std::vector<Segment> Segments; // 最終テキストの位置順の断片
		std::vector<PlacedComment> Comments; // 出力順の割当の範囲
		uint32_t Size = 0; // 最終テキストのバイト数（終端契約の改行を除く）

	public:

		// 位置の照会
		uint32_t GetOffsetAt(const LaidOutCode &Code, const uint32_t Fragment, const uint32_t CodeOffset, const bool IsEnd) const; // コードのテキストの位置に対応する最終テキストの位置の取得関数
		OutputPoint GetPointAt(const uint32_t Offset) const; // バイト位置から行番号と行内のバイト位置を取得する関数
		OutputPoint GetPointOfNode(const SyntaxModel &Syntax, const LaidOutCode &Code, NodeId Node, const uint32_t Offset) const; // ノードのテキストの中の位置に対応する最終テキストの位置の取得関数
		char GetCharAt(const LaidOutCode &Code, const CommentPlacementPlan &Plan, const uint32_t Offset) const; // 最終テキストの字の取得関数（行の間は改行）

		void AppendText(
			const LaidOutCode &Code,
			const CommentPlacementPlan &Plan,
			size_t &Next,
			uint32_t Offset,
			const uint32_t End,
			std::string &Text
		) const; // 最終テキストの続く範囲の追記関数（行の間は改行）

		std::span<const uint32_t> GetLineStarts() const; // 最終テキストの行頭の位置の取得関数
		std::span<const PlacedComment> GetComments() const; // 出力順の割当の範囲の取得関数
		uint32_t GetSize() const; // 最終テキストのバイト数の取得関数

		OutputLineTable(const LaidOutCode &Code, const CommentPlacementPlan &Plan); // コードの断片と出力の順の割当からの位置表の構築関数

		OutputLineTable() = default; // 空の位置表のコンストラクター
	};
} // namespace Core
