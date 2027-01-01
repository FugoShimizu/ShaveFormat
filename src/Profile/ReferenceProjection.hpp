#pragma once

#include "../Core/ControlFlow.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class GrammarProfile;

namespace Core {
	// 入力の束縛を確認し，共通工程へ参照先と効果を渡す投影
	class ReferenceProjection : private ControlFlow {
	private:

		// 入力の参照の事実を投影する所有者
		friend class SourceProjector;
		friend struct SyntaxNormalizerAccess;

		// 全文と先頭だけを区別する呼出先のテキスト
		struct CalleeText {
			std::string Text; // 完全なテキスト又は照会に必要な先頭
			NodeId Source = NoNode; // 全文の読取を遅らせる式（完全なら無）
			std::string Suffix; // 式の後に続く完全な修飾
		};

		// 供給元の範囲の全ての名前を取り込む導入と，供給する標準の終端対象
		struct WideImport {
			NodeId Import = NoNode; // 導入の宣言
			NodeId Root = NoNode; // 供給元の先頭名の参照（入力の束縛を参照しない供給元なら無）
			std::string_view Target{}; // 供給する対象の完全名
		};

		// 型のメンバーの解決結果
		struct MemberResolution {
			std::string Name; // 標準登録の名前（無ければ空）
			bool IsUnknown = false; // 入力の束縛を確定出来ないか
			bool IsCustom = false; // 入力の定義が標準登録を隠すか
			bool IsFixed = false; // 受手の値に依らず対象が定まるか
			void Merge(const MemberResolution &Other); // 同じメンバーを供給し得る別の型の結果の合成関数
		};

		// 完全名の文字列を連結せずに照会する，型・名前空間の完全名の修飾の木の要素
		struct OwnerName {
			uint32_t Outer = 0; // 外側の修飾の番号
			std::map<std::string, uint32_t, std::less<>> Inner{}; // 名前毎の内側の修飾の番号
			std::vector<NodeId> Bodies{}; // 此の修飾で終わる完全名の本体
		};

		// 同じ完全名と名前の呼出が共有する，名前を導入する本体の照会の途中の状態
		struct OwnedBodies {
			std::vector<NodeId> Pending{}; // 照会を続ける本体
			std::unordered_set<NodeId> Seen{}; // 照会を始めた本体
			std::vector<NodeId> Found{}; // 名前を導入する本体（照会の順）
		};

		// 投影の定義と参照先の解決
		mutable std::set<std::string, std::less<>> AssignedMemberNames; // 変更前の候補も保持する，代入したメンバーの末尾の名前
		mutable std::set<std::string, std::less<>> NoReturnMemberNames; // 入力が非復帰の契約を宣言した関数・メソッドの名前
		mutable std::unordered_map<NodeId, std::unordered_map<std::string, MemberResolution>> ClassMembers; // 入力のクラスとメンバーの修飾毎の解決結果
		mutable std::unordered_map<NodeId, NodeId> ReceiverClasses; // 仮引数毎の，メソッドの受手として表すクラス（受手でなければ無）
		mutable std::vector<OwnerName> Owners; // 型・名前空間の完全名の修飾（先頭は根，本体の収集の前は空）
		mutable std::unordered_map<NodeId, uint32_t> NodeOwners; // 本体と，照会で辿ったノードを囲む完全名の番号
		mutable std::unordered_map<uint64_t, OwnedBodies> OwnedSources; // 比較用の名前と完全名の番号毎の，名前を導入する本体
		mutable std::unordered_map<uint64_t, std::optional<BindingFact>> ImportedTypes; // 比較用の名前と範囲の番号毎の，範囲が取り込む型の束縛の事実（標準の型なら供給元は空，取り込まなければ無）
		mutable std::unordered_map<std::string_view, std::vector<WideImport>> WideImports; // 修飾を除く名前毎の，範囲の全ての名前を取り込む導入
		mutable bool HasWideImports = false; // 範囲の全ての名前を取り込む導入の収集を終えたか
		const GrammarProfile &Profile; // 標準対象を定める入力の定義
		SyntaxModel &Projected; // 投影結果の格納先
		std::unordered_map<NodeId, std::vector<NodeId>> TypeImports; // 範囲毎の，型・名前空間の全ての型を取り込む導入
		NodeId UnitNamespace = NoNode; // 入力の全ての型を囲む，本体の無い名前空間の宣言（無ければ無）
		bool HasMemberReassignment(const NodeId Reference, const std::string &Target) const; // 別名経由のメンバー再代入の確認関数
		void CollectTerminalMemberNames(const NodeId Root) const; // メンバーの代入名と非復帰の契約を持つ名前の収集関数
		bool CanSkipMemberResolution(const NodeId Function, const NodeId Method) const; // 受手の値に依らず終端し得ない，メンバーの呼出かの判定関数
		bool HasOwnedTarget(const NodeId Decl) const; // 関数の宣言が型又は名前空間に属する対象を導入するかの判定関数
		std::string GetOwnerName(const NodeId Name) const; // 型の実引数を除く名前のテキストの取得関数
		uint32_t AddOwner(uint32_t Outer, std::string_view Name) const; // 囲む完全名に続く名前の番号の取得関数
		uint32_t GetOwner(NodeId Node) const; // 位置を囲む型・名前空間の完全名の番号の取得関数
		void CollectOwnerBodies() const; // 型・名前空間の本体の完全名毎の収集関数
		std::pair<uint32_t, uint32_t> FindOwner(uint32_t Outer, std::string_view Name) const; // 囲む型・名前空間から見える型・名前空間の番号の取得関数
		bool HasOwnedBody(OwnedBodies &Bodies, const size_t Idx, const uint32_t NameIdx) const; // 名前を導入する本体の順番に依る有無の判定関数
		void FindOwnedSource(const NodeId Head, const uint32_t NameIdx, BindingFact &Fact) const; // 囲む本体の外に在る，同じ型・名前空間の供給元の照会関数
		BindingFact FindTypeSource(const NodeId Position, const std::string_view Name, const bool HasOtherBodies) const; // 型の名前を導入する，入力の型又は型の別名の取得関数
		bool IsNoReturnType(std::string_view Name) const; // 完全名が，非復帰の契約を持つ標準の型を指すかの判定関数
		void RecordAttributeContract(const NodeId Attribute) const; // 属性の名前が指す型から，非復帰の契約の語を確定する関数
		void CollectWideImports() const; // 範囲の全ての名前を取り込む導入の収集関数
		const WideImport *FindWideImport(const NodeId Head, const std::string_view Name, bool &IsUncertain) const; // 名前を供給する，範囲の全ての名前を取り込む導入の取得関数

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

		NodeId GetClassOf(const NodeId Type) const; // 型の名前が表す入力のクラスの取得関数
		NodeId GetReceiverClass(const NodeId Param) const; // 仮引数がメソッドの受手として表すクラスの取得関数
		MemberResolution ResolveTypeMember(const NodeId Type, const std::string &Suffix) const; // 型の名前に続くメンバーの標準登録の解決関数
		MemberResolution ResolveClassMember(const NodeId Class, const std::string &Suffix) const; // 入力のクラスが基底から継ぐメンバーの標準登録の解決関数
		bool IsRegisteredMember(const std::string_view Name) const; // 型に属するメンバーの登録名の末尾の名前かの判定関数
		bool HasMemberAssignment(const NodeId Function, const CalleeSummary &Summary, const std::string &Suffix) const; // 呼出先と同じ修飾への明示的な代入の有無の判定関数

		MemberResolution ResolveReceiverMember(
			const NodeId Head,
			const std::string_view Access,
			const NodeId Member,
			const bool HasVal
		) const; // 受手の型に属するメンバーの標準登録の解決関数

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
