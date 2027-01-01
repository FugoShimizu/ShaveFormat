#pragma once

#include "../Core/CommentRepository.hpp"
#include "../Core/ControlFlow.hpp"
#include "../Core/NodeId.hpp"
#include "../Core/OutputPosition.hpp"
#include "../Core/SignatureExtractor.hpp"
#include "../Util/LayoutTypes.hpp"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace StaticLint {
	// 出力位置と数値の分類
	using Core::OutputPoint;
	using Core::OutputRange;
	using Core::NumericLiteralKind;

	// 共通の制御解析とシグネチャ抽出の結果
	struct FunctionFacts {
		bool IsDocumentable = false; // ドキュメントを付ける定義か
		bool HasDocAttribute = false; // ドキュメントを処理系の読む属性で持つか
		bool IsMissingReturn = false; // 末尾へ確実に到達し明示の返戻を補う関数か
		Core::NodeId DocAttribute = Core::NoNode; // 本文の値を持つドキュメント属性のノード
		Core::NodeId DocAnchor = Core::NoNode; // ドキュメントのアンカー（ラッパー・前置の属性の前）
		Core::Signature Signature;
		std::vector<size_t> Docs{}; // 確定済の説明対象が同じドキュメントの最終テキストのコメントの番号（出力順）
		std::vector<Core::NodeId> UnreachableReturns; // 終端した後の返戻文（原文順）
	};

	// コメントの最終テキストと本文の対応
	struct CommentFacts {
		OutputRange Range; // 最終テキストの範囲
		size_t Record = 0; // コメントの記録の添字
		const Core::PlacedComment *Placed = nullptr; // 配置計画の割当と其の位置
		const CommentRecord *Form = nullptr; // 置いた記法で読む記録（記法を替えて置いた物は記法を替えた控え）
	};

	// 構文の共通走査で確定する制御の所属
	struct ControlContext {
		Core::NodeId Flow = Core::NoNode; // 最も内の関数境界（境界外は根）
		Core::NodeId Exit = Core::NoNode; // ラムダを含む脱出の境界
		Core::NodeId Case = Core::NoNode; // 同じ関数内の最も内の切替の節
		Core::NodeId Switch = Core::NoNode; // 同じ関数内の最も内の切替
		Core::NodeId BreakLoop = Core::NoNode; // 段数付の脱出の対象と為る最も内の繰返
		Core::NodeId Loop = Core::NoNode; // 同じ関数内の最も内の繰返
		uint32_t BreakDepth = 0; // 段数付の脱出の対象と為る包含構文の数
		uint32_t LoopDepth = 0; // 同じ関数内で包含する繰返の数
	};

	// 最終テキストを参照する検査データ（位置・本文の参照はコードの出力と配置計画の寿命内だけ有効）
	struct OutputFacts {
		std::shared_ptr<const Core::ControlFlow> Flow; // 同じ構文の収集と検査が共有する制御の流れ
		std::vector<Core::NodeId> Nodes; // 共通走査で訪れたノードの先行順（未接続のノードを含めない）
		std::vector<Core::NodeId> Declarations; // 導入名を調べる宣言だけの先行順
		uint32_t FirstRow = 0; // 此の構文が持つ最初の物理行
		std::vector<Core::NodeId> FirstTokens; // コメントと逐語本文の内側を除く各行の最初の実トークン
		std::vector<uint32_t> RowTabs; // 実トークン又は此の構文のコメントの物理行で始まる行の行頭のタブの数（其の他の行は０）
		std::unordered_set<std::string_view> PreprocNames; // 前処理条件へ直接現れる名前
		std::vector<NumericLiteralKind> NumericLiterals; // 数値の基数・全桁・接尾辞から確定した分類（対象の規則が無い場合は空）
		std::unordered_map<uint32_t, std::vector<Core::NodeId>> LabelExits; // ラベルの比較名の番号毎の脱出文の先行順
		std::vector<bool> IsBodyInline; // 補間とヒアドキュメントの開始行が要求するノード毎の単行制約
		std::vector<ControlContext> Controls; // ノード毎の制御の所属
		std::span<const uint32_t> LineStarts; // 最終テキストの行頭位置
		std::vector<OutputRange> Positions; // ノード毎の最終テキストの範囲
		std::unordered_map<Core::NodeId, FunctionFacts> Functions; // 関数のノード毎の解析結果
		std::vector<CommentFacts> Comments; // 最終テキストのコメント（出力順）
		std::vector<CommentFacts> StackedComments; // １つの割当が行末へ積んだ囲みの後の，２番目以後のコメント（出力順）
		std::deque<CommentRecord> PlacedForms; // 記法を替えて置いた記録の控え（参照を保つ為に要素を移さない）
		std::vector<size_t> CommentOf; // 記録毎の最終テキストのコメントの番号（配置しなかった記録は最大値）
		std::vector<std::pair<Core::NodeId, size_t>> OtherDocs; // 定義のドキュメントでない物の説明対象と最終テキストのコメントの番号（説明対象・出力順）
		const DeclRowTable *DeclRows = nullptr; // 幅で２つ以上の宣言へ分けた統合宣言毎の，各宣言の最初の宣言子の番号
	};
} // namespace StaticLint
