#pragma once

#include "ControlFlow.hpp"
#include "NodeId.hpp"
#include "SyntaxModel.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Core {
	// シグネチャの仮引数の位置・分解構造・束縛の対応
	struct ParamShape {
		NodeId Node = NoNode; // 分解又は型を含む仮引数全体
		uint32_t Ordinal = 0; // 実際のシグネチャ順の１始まりの番号
		std::vector<NodeId> Bindings{}; // 原文順の導入名（型・キー・外部名は含めない）
		bool IsDestructure = false; // 単一名で表せない分解の仮引数か
		bool IsUnnamed = false; // 型だけを書き名前を持たない宣言形式の仮引数か（項目は加えず，説明の不足だけを報告する，整形仕様 9.2.3）
		bool IsUncertain = false; // 束縛の構造を確定出来ないか
		size_t NameBegin = 0; // `Params` 内で此の仮引数の導入名が始まる位置
	};

	// 関数のシグネチャ（整形仕様 4.2，仮引数名列・戻値の有無・分解の仮引数の有無）
	struct Signature {
		ReturnShape Return{ReturnKind::Void, ReturnEvidence::Unknown}; // 同じ構文から１度求めた戻値の区分と根拠
		std::vector<std::string> Params; // シグネチャ順の導入名（分解の仮引数は各束縛名を列挙する）
		std::vector<ParamShape> ParamShapes{}; // ドキュメントと照合する仮引数の構造
		bool HasReturn = false; // 呼出結果を返す事を確定出来たか
		bool HasDestructure = false; // 単一の名前で表せない分解の仮引数の有無
		std::string Name; // 関数名（Go の godoc の書出）
		std::vector<std::string> TypeParams; // テンプレート・ジェネリックの仮引数名（C++ の非型仮引数も含む）
	};

	// 関数の名前・仮引数・戻値の構文情報の抽出クラス（整形仕様 4.1，8.4）
	class SignatureExtractor {
	private:

		// 定義とドキュメントの所属の内部照会
		static NodeId GetSoleGrouped(const SyntaxModel &Syntax, const NodeId Group); // 括弧が囲む唯一の文・式の取得関数
		static NodeId GetDocAnchor(const SyntaxModel &Syntax, const NodeId FunctionNode); // ドキュメントのアンカーの取得関数
		static bool IsDocumentable(const SyntaxModel &Syntax, const NodeId Node, const NodeId Anchor); // ドキュメントを付ける定義かの判定関数

	public:

		// 名前付の定義とシグネチャの抽出操作
		static bool IsLeadPrefix(const SyntaxModel &Syntax, const NodeId Node); // ノードの頭へ含める前置の属性・語の断片かの判定関数
		static NodeId GetLeadOf(const SyntaxModel &Syntax, const NodeId Node); // 前置の属性を含むノードの頭の取得関数
		static NodeId GetLeadingFragmentOf(const SyntaxModel &Syntax, const NodeId Node); // ノードの直前の前置の語の断片の取得関数
		static NodeId GetSplitItemOf(const SyntaxModel &Syntax, const NodeId Node); // 独立した項目とも，後の宣言の一部とも読める，ノードの直前のマクロの取得関数
		static NodeId GetDocLeadOf(const SyntaxModel &Syntax, const NodeId Node, const NodeId Anchor); // 説明の在る側での，説明を置くノードの頭の取得関数
		static bool IsDocWrapper(const SyntaxModel &Syntax, const NodeId Node); // 定義を包んで其の一部と為る宣言かの判定関数
		static NodeId GetDocWrapperOf(const SyntaxModel &Syntax, const NodeId Node); // ノードを直に包んで其の一部と為る宣言の取得関数
		static bool IsDefBodyChild(const SyntaxModel &Syntax, const NodeId Child); // 定義の本体を成す子かの判定関数
		static std::vector<NodeId> GetHeadsOf(const SyntaxModel &Syntax, const NodeId Def); // 定義の見出の部分を直接の子に持つ構文の取得関数
		static DocumentationFact GetDocumentationFact(const SyntaxModel &Syntax, const NodeId Node); // 同じ構文の定義の判定とアンカーを共有する取得関数
		static std::string GetNameOf(const SyntaxModel &Syntax, const NodeId Node); // 定義の名前のフィールドのテキストの取得関数
		static Signature Extract(const SyntaxModel &Syntax, const ControlFlow &Flow, const NodeId FunctionNode); // シグネチャの抽出関数

		SignatureExtractor() = delete;
	};
} // namespace Core
