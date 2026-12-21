#pragma once

#include "../Core/ControlFlow.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class GrammarProfile;

namespace Core {
	// 入力の束縛を確認し，共通工程へ参照先と効果を渡す投影
	class ReferenceProjection : private ControlFlow {
	private:

		// 入力の参照の事実を投影する所有者
		friend class SourceProjector;
		friend struct SyntaxNormalizerAccess;

		// 呼出先のテキストの完全性
		struct CalleeText {
			std::string Text; // 完全なテキスト又は照会に必要な先頭
			NodeId Source = NoNode; // 全文の読取を遅らせる式（完全なら無）
			std::string Suffix; // 式の後に続く完全な修飾
		}; // 全文と先頭だけを区別する呼出先のテキスト

		struct MemberText {
			std::string Text; // 所有する末尾テキストの断片
			size_t First = SIZE_MAX; // 前半の断片（単独の断片なら無）
			size_t Second = SIZE_MAX; // 後半の断片
			size_t Size = 0; // 連結した場合のテキスト長
		}; // 本体を連結せず共有する末尾テキスト

		// 投影の定義と参照先の解決
		mutable std::vector<MemberText> MemberTexts; // 変更前の候補も保持する末尾テキストの断片
		mutable std::unordered_map<uint64_t, std::vector<size_t>> TerminalMemberHashes; // 末尾テキストのハッシュ毎の完全一致の候補
		const GrammarProfile &Profile; // 標準対象を定める入力の定義
		SyntaxModel &Projected; // 投影結果の格納先
		bool HasMemberReassignment(const NodeId Reference, const std::string &Target) const; // 別名経由のメンバー再代入の確認関数
		size_t JoinMemberText(const size_t First, const size_t Second) const; // 末尾テキストの断片を複写せず繋ぐ関数
		void CollectTerminalMemberNames(const NodeId Root) const; // メンバーの代入名の収集関数
		bool HasTerminalMemberName(const std::string_view Name) const; // ハッシュに一致する末尾名を断片と完全照合する関数
		bool CanSkipMemberResolution(const NodeId Function) const; // 終端先の候補からメンバーを除く判定関数

		CalleeText GetCalleeText(
			const NodeId Node,
			const CalleeSummary &Summary,
			const std::string_view Suffix = std::string_view()
		) const; // 全文の必要性を区別する呼出先のテキストの取得関数

		std::string ResolveCallName(
			NodeId Head,
			std::string_view Name,
			NodeId TextSource,
			std::string_view TextSuffix,
			bool &HasContract,
			bool *IsUnknown = nullptr,
			const bool ShouldCheckMembers = true
		) const; // 完全な修飾と読取を遅らせた式を区別する解決関数

		std::shared_ptr<const ReferenceFacts> MakeMacroReference(
			const NodeId Head,
			const std::string_view OriginalName,
			const std::string_view ResolvedName,
			const bool IsUnknown = false
		) const; // マクロの役割と束縛を記録する関数

		std::shared_ptr<const ReferenceFacts> ResolveTokenMacro(NodeId Head) const; // トークン列のマクロ名の解決関数
		uint8_t GetCallEffects(const NodeId Node, bool &IsRegisteredMacro) const; // 入力の呼出効果の確定関数
		void CollectImportedPaths(const NodeId Import, const std::function<bool(NodeId)> &IsCustom, CallableNames &Names) const; // インポートの導入を投影する関数

	public:

		// 参照先と標準契約の投影
		std::string ResolveCallName(
			const NodeId Head,
			const std::string_view Name,
			bool &HasContract,
			bool *IsUnknown = nullptr,
			const bool ShouldCheckMembers = true
		) const; // 供給元と標準契約を確認する解決関数

		std::string ResolveReference(const NodeId Node, const bool CanInvokeConstructor = false) const; // メンバーの修飾の対象を解決する関数
		void RecordFacts(const NodeId Node, const bool IsInHandler) const; // 呼出効果と捕捉条件を確定する関数
		void RecordImports(); // インポートの供給元と戻値型を確定する関数

		ReferenceProjection(const GrammarProfile &Profile, SyntaxModel &Syntax); // コンストラクター
	};
} // namespace Core
