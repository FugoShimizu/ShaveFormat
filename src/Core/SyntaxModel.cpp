#include "SyntaxModel.hpp"
#include "BodyStructure.hpp"
#include "ControlFlow.hpp"
#include "SyntaxRole.hpp"
#include "../Profile/UnicodeNormalization.hpp"
#include "../Util/CharClass.hpp"
#include "../Util/FormatLimitExceeded.hpp"
#include "../Util/LayoutTypes.hpp"
#include "../Util/ParserAllocator.hpp"
#include "../Util/TextEdit.hpp"
#include "../Util/WorkSort.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Core {
	/**
	 * 稀な操作の記録の取得関数
	 * @return 所有する記録又は変更不能な既定値
	 */
	const RewriteExtra &RewriteStep::GetExtra() const {
		return Extra.Get();
	} // 操作の記録の返戻

	/**
	 * 稀な操作の記録の編集関数
	 * @return 独立して所有する記録
	 * @throws std::bad_alloc 記録又は範囲のメモリーを確保出来ない場合
	 */
	RewriteExtra &RewriteStep::EditExtra() {
		return Extra.Edit();
	} // 操作の記録の返戻

	/**
	 * 生成する部分木の取得関数
	 * @return 生成する部分木又は変更不能な空の定義
	 */
	const GeneratedNode &RewriteStep::GetInserted() const {
		return Inserted.Get();
	}

	/**
	 * 生成する部分木の編集関数
	 * @return 独立して所有する生成の定義
	 * @throws std::bad_alloc 記録又は範囲のメモリーを確保出来ない場合
	 */
	GeneratedNode &RewriteStep::EditInserted() {
		return Inserted.Edit();
	}

	/**
	 * テキストを持たない境界のコンストラクター
	 * O(1)
	 * @param Before 境界の後に続く子の番号
	 * @param Kind 境界の種類
	 */
	SemanticBoundary::SemanticBoundary(const uint32_t Before, const BoundaryKind Kind) : Before(Before), Kind(Kind) {}

	/**
	 * 保持するテキストと由来を持つ境界のコンストラクター
	 * O(1)（引数へコピーする場合はテキスト長に比例する）
	 * @param Before 境界の後に続く子の番号
	 * @param Kind 境界の種類
	 * @param Gap 保持する間隙のテキスト
	 * @param Src 保持する間隙の由来
	 */
	SemanticBoundary::SemanticBoundary(const uint32_t Before, const BoundaryKind Kind, std::string Gap, const PreservedSrc Src) :
	Before(Before), Kind(Kind), Src(Src), Gap(std::move(Gap)) {}

	/**
	 * 同期した共有ブロックの取得関数
	 * 同じ所有者を持つノード表の子列が共有リソースを使う為，確保だけを同期する
	 * 要求バイト数 B に対し O(B)
	 * @param Count 要求バイト数
	 * @param Alignment 要求する整列
	 * @return 世代の所有者が保持する領域
	 * @throws std::bad_alloc メモリーを確保出来ない場合
	 * @throws std::system_error 同期に失敗した場合
	 */
	void *SyntaxModel::NodeMemory::Allocate(const size_t Count, const size_t Alignment) {
		// 共有メモリーの同期
		const std::lock_guard<std::mutex> Lock(Mutex);
		// 確保した整列済の領域の返戻
		return Resource.allocate(Count, Alignment);
	}

	/**
	 * 子列のリソースの同一性の判定関数
	 * @param Other 比較するリソース
	 * @return 同じ実体なら `true`
	 */
	bool SyntaxModel::NodeMemory::ChildMemory::do_is_equal(const std::pmr::memory_resource &Other) const noexcept {
		return this == &Other;
	} // 同一性の返戻

	/**
	 * 同期した共有メモリーからの子列の確保関数
	 * 要求バイト数 B に対し O(B)
	 * @param Bytes 要求バイト数
	 * @param Alignment 要求する整列
	 * @return 所有者が保持する領域
	 * @throws std::bad_alloc メモリーを確保出来ない場合
	 * @throws std::system_error 確保の同期に失敗した場合
	 */
	void *SyntaxModel::NodeMemory::ChildMemory::do_allocate(const size_t Bytes, const size_t Alignment) {
		return Owner.Allocate(Bytes, Alignment);
	} // 子列の領域の返戻

	/**
	 * 子列の解放を所有者の破棄迄遅延する関数
	 * @param Pointer 解放対象の領域（所有者が保持する為に未使用）
	 * @param Bytes 確保時のバイト数（未使用）
	 * @param Alignment 確保時の整列（未使用）
	 */
	void SyntaxModel::NodeMemory::ChildMemory::do_deallocate(
		[[maybe_unused]] void *const Pointer,
		[[maybe_unused]] const size_t Bytes,
		[[maybe_unused]] const size_t Alignment
	) {
		return;
	} // 終了

	/**
	 * 子列のメモリーの所有者を保持する生成関数
	 * @param Owner ノード表の共有メモリー
	 */
	SyntaxModel::NodeMemory::ChildMemory::ChildMemory(NodeMemory &Owner) : Owner(Owner) {} // 所有者の設定

	/**
	 * 束縛の事実のコンテナーが確保するリソースの取得関数
	 * 最初の照会でプールを作り，以後は同じプールを返す
	 * O(1)
	 * @return 此のモデルの束縛の事実のプール
	 * @throws std::bad_alloc プールを確保出来ない場合
	 */
	std::pmr::memory_resource *SyntaxModel::FactArena::Get() const {
		// 解放した領域を再使用するプールの作成
		if(!Resource) Resource = std::make_unique<ModelPool>();
		// プールの返戻
		return Resource.get();
	}

	/**
	 * 全ての領域の一括解放関数
	 * 此のリソースを使うコンテナーを全て破棄した後に呼び，プールの領域を上流へ纏めて返す
	 * 保持するチャンクの数 K に対し O(K)
	 */
	void SyntaxModel::FactArena::Release() noexcept {
		// 作成済のプールの全領域の解放
		if(Resource) Resource->release();
		// 終了
		return;
	}

	/**
	 * 自身のリソースを保つコピー代入演算子
	 * 代入先の表のコンテナーは自身のリソースを使い続ける為，コピー元のリソースを共有しない
	 * O(1)
	 * @param Other コピー元（未使用）
	 * @return 代入先
	 */
	SyntaxModel::FactArena &SyntaxModel::FactArena::operator=([[maybe_unused]] const FactArena &Other) noexcept {
		return *this;
	} // 代入先の返戻

	/**
	 * 交換の代入演算子
	 * 代入先の旧いコンテナーは後続のメンバーの代入で破棄される為，其の解放先の旧いリソースを移動元へ渡して保つ
	 * O(1)
	 * @param Other 移動元
	 * @return 代入先
	 */
	SyntaxModel::FactArena &SyntaxModel::FactArena::operator=(FactArena &&Other) noexcept {
		// リソースの交換
		Resource.swap(Other.Resource);
		// 代入先の返戻
		return *this;
	}

	/**
	 * 別のリソースを持つコピー生成関数
	 * コピーしたコンテナーは既定のリソースを使う為，コピー元のリソースを共有しない
	 * O(1)
	 * @param Other コピー元（未使用）
	 */
	SyntaxModel::FactArena::FactArena([[maybe_unused]] const FactArena &Other) noexcept {} // リソースを未作成の儘にする

	/**
	 * 可視宣言の表の生成関数
	 * @param Memory 束縛の事実のメモリー
	 */
	SyntaxModel::VisibleDecls::VisibleDecls(std::pmr::memory_resource *const Memory) : Lexical(Memory),
	Members(Memory),
	NonFunctionScoped(Memory),
	NonShadowItems(Memory) {} // 各位置列のリソースの設定

	/**
	 * 宣言列のインデックスの生成関数
	 * @param Memory 束縛の事実のメモリー
	 */
	SyntaxModel::DeclIdx::DeclIdx(std::pmr::memory_resource *const Memory) : Introductions(Memory),
	Ordered(Memory),
	SiteFirst(Memory),
	Sites(Memory) {} // 各インデックスのリソースの設定

	/**
	 * 捕捉の作用の集合の生成関数
	 * @param Memory 束縛の事実のメモリー
	 */
	SyntaxModel::BindingUses::BindingUses(std::pmr::memory_resource *const Memory) : Writes(Memory), Refs(Memory) {} // 各集合のリソースの設定

	/**
	 * 範囲の名前のインデックスの生成関数
	 * @param Memory 束縛の事実のメモリー
	 */
	SyntaxModel::BindingScope::BindingScope(std::pmr::memory_resource *const Memory) : DeclIndexes(Memory),
	VisibleContexts(Memory),
	Names(Memory),
	TypeNames(Memory) {} // 各表のリソースの設定

	/**
	 * 利用集合の生成関数
	 * @param Memory 束縛の事実のメモリー
	 */
	SyntaxModel::BindingRegion::BindingRegion(std::pmr::memory_resource *const Memory) : FactNames(Memory),
	Facts(Memory),
	Writes(Memory),
	Refs(Memory),
	Dependencies(Memory),
	Functions(Memory) {} // 各表のリソースの設定

	/**
	 * 構文のフラグの初期化関数
	 * O(1)
	 */
	SyntaxFacts::SyntaxFacts() noexcept : IsCompleteErrorUnit(false),
	DoesDiscardBinding(false),
	CanReassignExistingBinding(false),
	NeedsAngleParens(false),
	IsAngleAmbiguous(false),
	HasFalseName(true),
	HasTrueName(true),
	IsKeywordName(false),
	DoesObserveText(false),
	DoesObserveValTokens(false),
	DoesRequireInlineCode(false),
	DoesPreserveQuoteForm(false),
	IsErrorBoundaryToken(false),
	IsInErrorZone(false),
	IsRegisteredMacro(false),
	CannotResolveTerminalMember(false),
	HasBuiltinCastType(false),
	IsAccessUnknown(false),
	HasUnitIntVal(false),
	IsInSpacedInfixScope(false),
	DoesEndWithLineComment(false),
	HasUnreadNames(false),
	DoesStartDirectiveLine(false),
	DoesEndDirectiveLine(false) {} // フラグの既定値の設定

	/**
	 * 入力で確定した可視性の指定の取得関数
	 * 未確定な指定は共有する固定値から読み，側表を要しない
	 * O(1)
	 * @return 可視性の意味と長さ及び登録順
	 */
	const AccessMeaning &SyntaxFacts::GetAccess() const {
		// 未確定な指定又は側表の指定の返戻
		return IsAccessUnknown ? AccessMeaning::Unknown : GetExtra().Access;
	}

	/**
	 * 稀な事実の取得関数
	 * @return 所有する記録又は変更不能な既定値
	 */
	const RareSyntaxFacts &SyntaxFacts::GetExtra() const {
		return Extra.Get();
	}

	/**
	 * 稀な事実の編集関数
	 * @return 独立して所有する記録
	 * @throws std::bad_alloc 記録又は範囲のメモリーを確保出来ない場合
	 */
	RareSyntaxFacts &SyntaxFacts::EditExtra() {
		return Extra.Edit();
	}

	/**
	 * 入力で確定した可視性の指定の設定関数
	 * 未確定な指定と既定値だけの指定は，稀な事実の側表を新しく確保しない
	 * O(1)
	 * @param Meaning 可視性の意味と長さ及び登録順
	 * @throws std::bad_alloc 側表のメモリーを確保出来ない場合
	 */
	void SyntaxFacts::SetAccess(const AccessMeaning &Meaning) {
		// 未確定な指定をフラグに保持し，既存の側表又は既定値でない指定だけを記録する
		IsAccessUnknown = Meaning == AccessMeaning::Unknown;
		if(!IsAccessUnknown && (Extra || Meaning.Mask || Meaning.Length || Meaning.ExactRank != -1)) EditExtra().Access = Meaning;
		// 終了
		return;
	}

	/**
	 * 生成形式の設定関数
	 * @param Forms 変更不能な生成形式
	 * @throws std::bad_alloc 記録又は範囲のメモリーを確保出来ない場合
	 */
	void SyntaxFacts::SetForms(const CanonicalFormList &Forms) {
		if(Extra || !Forms.GetView().empty()) EditExtra().Forms = Forms;
		return;
	}

	/**
	 * 子列を指定メモリーへ移すノードの生成関数
	 * @param Storage ノードの破棄迄生存するリソース
	 * @param Node 移すノード
	 * @throws std::bad_alloc 子列のメモリーを確保出来ない場合
	 * @throws std::system_error 確保の同期に失敗した場合
	 */
	SyntaxNode::SyntaxNode(NodeStorage *const Storage, SyntaxNode &&Node) : OrderFirst(Node.OrderFirst),
	OrderLast(Node.OrderLast),
	Parent(Node.Parent),
	Idx(Node.Idx),
	Kind(Node.Kind),
	Lexeme(Storage, std::move(Node.Lexeme)),
	Facts(std::move(Node.Facts)),
	Children(Storage, std::move(Node.Children)),
	Fields(Node.Fields) {
		// 稀な事実の記録を以後は指定メモリーから確保する
		Facts.Extra.UseStorage(Storage);
		// 終了
		return;
	}

	/**
	 * 共有メモリーを使う空のノードの生成関数
	 * @param Storage ノードの破棄迄生存する共有メモリー
	 */
	SyntaxNode::SyntaxNode(NodeStorage *const Storage) : Lexeme(Storage), Children(Storage) {
		// 稀な事実の記録を指定メモリーから確保する
		Facts.Extra.UseStorage(Storage);
		// 終了
		return;
	}

	/**
	 * 指定メモリーへノードをコピーする生成関数
	 * @param Storage ノードの破棄迄生存する共有メモリー
	 * @param Node コピーするノード
	 * @throws std::bad_alloc 記録又は範囲のメモリーを確保出来ない場合
	 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
	 */
	SyntaxNode::SyntaxNode(NodeStorage *const Storage, const SyntaxNode &Node) : OrderFirst(Node.OrderFirst),
	OrderLast(Node.OrderLast),
	Parent(Node.Parent),
	Idx(Node.Idx),
	Kind(Node.Kind),
	Lexeme(Storage, Node.Lexeme),
	Facts(),
	Children(Storage, Node.Children),
	Fields(Node.Fields) {
		// 稀な事実の記録を指定メモリーへコピーする
		Facts.Extra.UseStorage(Storage);
		Facts = Node.Facts;
		// 終了
		return;
	}

	/**
	 * システムのメモリーを上流にするプールの生成関数
	 * チャンク毎の予約数は，大きな構文で上流の確保と破棄時の解放の回数が嵩まず，余りがブロックの大きさ毎に１チャンク分に留まる大きさに抑え，固定サイズのプールへ入るブロックの上限は処理系の既定値を保つ
	 * O(1)
	 */
	SyntaxModel::ModelPool::ModelPool() :
	std::pmr::unsynchronized_pool_resource(std::pmr::pool_options{1024, 0}, std::pmr::new_delete_resource()) {} // チャンクの規則と上流の設定

	/**
	 * 子列のプールの生成関数
	 * O(1)
	 */
	SyntaxModel::NodeMemory::NodeMemory() : Children(*this) {} // 子列のリソースの所有者の設定

	/**
	 * 子の役割のビットの取得関数
	 * @param Role 子の役割
	 * @return 子の役割のビット（文法に無い役割は０）
	 */
	uint64_t SyntaxModel::GetFieldBit(const ChildRole Role) const {
		// 子の役割のビットの取得
		const uint64_t Bit = Role == ChildRole::None ? 0 : uint64_t{1} << static_cast<uint8_t>(Role);
		// 文法に在る役割のビットだけの返戻
		return Bit & ChildRoleMask;
	}

	/**
	 * ノード表の大きさの取得関数
	 * @return 除いたノードを含むノードの数（識別子の上限）
	 */
	size_t SyntaxModel::GetNodeCount() const {
		// ノードの数の返戻
		return Nodes.size();
	}

	/**
	 * 子の並びの取得関数
	 * O(1)
	 * @param Id ノードの識別子
	 * @return 子の並び（ノードが無ければ空）
	 */
	std::span<const NodeId> SyntaxModel::GetChildrenOf(const NodeId Id) const {
		// 子の無い対象の返戻
		if(Id == NoNode || Id >= GetNodeCount()) return {};
		// 現在の子の並びの返戻
		return Nodes[Id].Children;
	}

	/**
	 * ノードの取得関数
	 * @param Id ノードの識別子
	 * @return ノード
	 * @throws std::out_of_range 識別子がノード表に無い場合
	 */
	const SyntaxNode &SyntaxModel::GetNode(const NodeId Id) const {
		// ノード全体の取得は兄弟の編集で振り直す `Idx` も公開する
		// ノードの返戻
		return Nodes.at(Id);
	}

	/**
	 * 所有領域の取得関数（整形仕様 5.6）
	 * @param Id ノード
	 * @return ノードの置く所有領域（所有領域でないノードは無）
	 */
	const OwnedRegion *SyntaxModel::GetRegionOf(const NodeId Id) const {
		// 所有領域の返戻
		return Id < Nodes.size() && Nodes[Id].Facts.GetExtra().RegionIdx ?
		Regions[Nodes[Id].Facts.GetExtra().RegionIdx - 1].get() :
		nullptr;
	}

	/**
	 * 所有領域の子の構文の取得関数（整形仕様 5.6，子のコードと別の所有経路で，親の静的解析・観測と，子の終端の境界の照会が読む）
	 * @param Id 所有領域のノード
	 * @return 所有領域の子の正規化後の構文
	 * @throws std::out_of_range 識別子がノード表に無い場合と，ノードが所有領域でない場合
	 */
	const SyntaxModel *SyntaxModel::GetRegionSyntaxOf(const NodeId Id) const {
		// 子の構文の返戻（所有領域でないノードの番号０から１を引いた位置は表の外）
		return RegionSyntaxes.at(Nodes.at(Id).Facts.GetExtra().RegionIdx - 1).get();
	}

	/**
	 * 埋込内容を所有する要素のドキュメント順の表の取得関数（整形仕様 5.6，11.3，埋込の通知を所有要素へ対応付ける）
	 * 同じ番号を持つノードが複数在れば最初のノードとする
	 * ノード数 N と埋込数 E に対し O(N + E)
	 * @param Count 埋込の数
	 * @return 埋込の順の所有要素（記録の無い番号は無）
	 * @throws std::bad_alloc 表のメモリーを確保出来ない場合
	 * @throws std::length_error 表の要素数が上限を超える場合
	 */
	std::vector<NodeId> SyntaxModel::GetEmbedOwners(const size_t Count) const {
		// 所有要素の事実の番号の位置へのノードの記録
		std::vector<NodeId> Owners(Count, NoNode); // 埋込の順の所有要素
		if(Count) for(NodeId Id = 0; Id < Nodes.size(); ++Id) {
			if(const uint32_t Ordinal = Nodes[Id].Facts.GetExtra().EmbedIdx; Ordinal && Ordinal <= Count && Owners[Ordinal - 1] == NoNode) {
				Owners[Ordinal - 1] = Id;
			}
		}
		// 埋込の順の所有要素の返戻
		return Owners;
	}

	/**
	 * 親の取得関数
	 * 現在の接続を読み，親を持たないノードでは無を返す
	 * O(1)
	 * @param Id ノードの識別子
	 * @return 親（根と無いノードは無）
	 */
	NodeId SyntaxModel::GetParentOf(const NodeId Id) const {
		// 現在の親の返戻
		return Id >= GetNodeCount() ? NoNode : Nodes[Id].Parent;
	}

	/**
	 * 子の取得関数
	 * @param Id ノードの識別子
	 * @param Idx 子の位置
	 * @return 子（位置が範囲の外なら無）
	 */
	NodeId SyntaxModel::GetChild(const NodeId Id, const uint32_t Idx) const {
		// 子の取得
		const std::span<const NodeId> Children = GetChildrenOf(Id);
		// 位置の子の返戻
		return Idx < Children.size() ? Children[Idx] : NoNode;
	}

	/**
	 * 語の演算子へ融合する英字かの判定関数
	 * @param Char 境界の字
	 * @return 英字なら `true`
	 */
	bool SyntaxRules::IsFusionLetter(const unsigned char Char) {
		// 英字かの返戻
		return std::isalpha(Char);
	}

	/**
	 * 名前の無いトークンが構文の語かを決める先頭の字の判定関数
	 * @param Char トークンの先頭の字
	 * @return 英字か，アット規則の語を始める `@` なら `true`
	 */
	bool SyntaxRules::IsKeywordLead(const unsigned char Char) {
		// 構文の語を始める字かの返戻
		return IsFusionLetter(Char) || Char == '@';
	}

	/**
	 * 生成形式の役割に対応する部品の取得関数
	 * 固定の生成部品の表の探索は O(1)
	 * @param Role 子の役割
	 * @return 部品（無ければ無）
	 */
	const FormPart *CanonicalForm::GetPartOf(const FormPartRole Role) const {
		// 役割の一致する部品の返戻
		for(const FormPart &Part : Parts) if(Part.Role == Role) return &Part;
		// 部品の無い事の返戻
		return nullptr;
	}

	/**
	 * 所有者の役割に形式を適用出来るかの判定関数
	 * @param Roles 所有者の構文上の役割
	 * @return 適用出来れば `true`
	 */
	bool CanonicalForm::CanApplyTo(const RoleSet &Roles) const {
		// 定義した役割と一致するかの返戻
		return (ApplicableRoles & Roles).any();
	}

	/**
	 * 前の兄弟の取得関数
	 * @param Id ノードの識別子
	 * @return 前の兄弟（先頭の子と根は無）
	 * @throws std::out_of_range 親の識別子がノード表に無い場合
	 */
	NodeId SyntaxModel::GetPrevSibling(const NodeId Id) const {
		// 前の兄弟の取得
		const NodeId Parent = GetParentOf(Id);
		// 先頭かの判定はノードの兄弟位置を使う
		// 前の兄弟の返戻
		return Parent == NoNode || !Nodes[Id].Idx ? NoNode : GetNode(Parent).Children[Nodes[Id].Idx - 1];
	}

	/**
	 * 変更する境界の並びの取得関数
	 * @return 子の番号順の境界（持たなければ空の並びを確保した物）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 */
	std::pmr::vector<SemanticBoundary> &SemanticBoundaryList::Edit() {
		return Entries;
	} // 境界の並びの返戻

	/**
	 * 子の数の取得関数
	 * @param Id ノードの識別子
	 * @return 子の数（ノードが無ければ０）
	 */
	uint32_t SyntaxModel::GetChildCount(const NodeId Id) const {
		// 子の数の返戻
		return static_cast<uint32_t>(GetChildrenOf(Id).size());
	}

	/**
	 * コンストラクター
	 * @param Def 文法の構文・意味の固定の定義
	 * @param Mask 文法に在る子の役割
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 */
	SyntaxModel::SyntaxModel(const SyntaxRules &Def, const uint64_t Mask) : ChildRoleMask(Mask), Def(&Def) {
		// 終了
		return;
	}

	/**
	 * 役割を持つノードかの判定関数
	 * @param Id ノードの識別子
	 * @param Wanted 役割
	 * @return ノードの種別が其の役割を持てば `true`
	 */
	bool SyntaxModel::Is(const NodeId Id, const Role Wanted) const {
		// 種別の役割の返戻
		const KindDef *const Kind = Id >= GetNodeCount() ? nullptr : Nodes[Id].Kind.Def;
		return Kind && Kind->Roles.test(static_cast<size_t>(Wanted));
	}

	/**
	 * 何れかの役割を持つノードかの判定関数
	 * 役割の候補数 R に対し O(R)
	 * @param Id ノードの識別子
	 * @param Wanted 役割の候補
	 * @return ノードの種別が候補の何れかの役割を持てば `true`
	 */
	bool SyntaxModel::IsAny(const NodeId Id, const std::initializer_list<Role> Wanted) const {
		// 種別を持たないノードの返戻
		if(Id >= Nodes.size() || !Nodes[Id].Kind.Def) return false;
		const RoleSet &Roles = Nodes[Id].Kind.Def->Roles;
		// 候補の何れかの役割の有無の返戻
		return std::ranges::any_of(
			Wanted,
			[&Roles](const Role Candidate) -> bool {
				// 候補の役割の有無の返戻
				return Roles.test(static_cast<size_t>(Candidate));
			}
		);
	}

	/**
	 * 境界を確定出来ないエラー領域の断片かの判定関数
	 * O(1)
	 * @param Id ノードの識別子
	 * @return 構文単位の全体でないエラー領域なら `true`
	 */
	bool SyntaxModel::IsErrorFragment(const NodeId Id) const {
		// 構文単位の全体でないエラー領域かの返戻
		return Is(Id, Role::Error) && !Nodes[Id].Facts.IsCompleteErrorUnit;
	}

	/**
	 * 前の兄弟と結び付き得る為に，始まりを確定出来ない文・宣言かの判定関数
	 * 境界の確定しないエラー領域と，展開が後の文・宣言へ続き得る終端の無いマクロの呼出の後を，始まりの確定しない位置とする（整形仕様 5.4，5.7.2）
	 * 本体を従えるマクロの呼出は本体の閉じで，置換列が終端で終わるマクロの項目は其の終端で終わる
	 * 前の兄弟の部分木のノード数 N に対し O(N)
	 * @param Id 文又は宣言
	 * @return 前の兄弟の終わりが確定しなければ `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	bool SyntaxModel::HasOpenStart(const NodeId Id) const {
		// 前の兄弟の照会
		const NodeId Prev = GetPrevSibling(Id);
		// 前の兄弟の終わりを確定出来ない事の返戻
		return IsErrorFragment(Prev) ||
		Is(Prev, Role::MacroCall) && !HasLastTokenRole(Prev, Role::ClosingBraceToken) && !GetNode(Prev).Facts.GetExtra().HasSettledEnd;
	}

	/**
	 * 文法の構文・意味の固定の定義の取得関数
	 * @return 投影側が文法から定めた構文・意味の固定の定義（コメントの記法の定義を含む）
	 */
	const SyntaxRules &SyntaxModel::GetRules() const {
		// 固定の定義の返戻
		return *Def;
	}

	/**
	 * セレクターの実引数の `An+B` かの判定関数（トークン間空白仕様 3.3）
	 * 符号は二項演算子でなく，前後の空白の有無で読みが変わらない
	 * O(1)
	 * @param Id 判定するノード
	 * @return セレクターの実引数の直下の二項の構文なら `true`
	 */
	bool SyntaxModel::IsSelectorFormula(const NodeId Id) const {
		// 空白が意味を持たない文法の返戻
		if(!GetRules().IsWhitespaceSemantic) return false;
		const NodeId Args = GetParentOf(Id);
		// 祖先と共に照らした結果の返戻
		return IsSelectorFormula(*this, Id, Args, GetParentOf(Args));
	}

	/**
	 * 中置の字の規則が及ぶ位置かの判定関数（トークン間空白仕様 3.3，Sass の言語仕様の `FunctionCall` と `SpecialFunctionExpression`）
	 * 文法が関数を定めなければ全ての位置へ及び，定めれば投影時に呼出毎に１度求めた事実を読む
	 * O(1)
	 * @param Id 判定する中置式
	 * @return 中置の字の規則が及ぶなら `true`
	 */
	bool SyntaxModel::IsInSpacedInfixScope(const NodeId Id) const {
		// 全ての位置へ及ぶ文法か，及ぶ位置と記録したノードかの返戻
		return !GetRules().HasSpacedInfixScope || Id < Nodes.size() && Nodes[Id].Facts.IsInSpacedInfixScope;
	}

	/**
	 * 演算子に接するコメントを其の位置に保つ境界かの判定関数（整形仕様 5.3.3，8.5.3）
	 * 中置の字の規則が及ぶ中置式の，両側の空白を要する演算子の前後の境界を対象とする
	 * O(1)
	 * @param Parent 中置式
	 * @param Idx 境界の後に続く子の番号
	 * @return 文法が其の演算子に接するコメントの端を演算子の読みに関わると定める境界なら `true`
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	bool SyntaxModel::IsSpacedInfixSeparator(const NodeId Parent, const uint32_t Idx) const {
		const SyntaxRules &Rules = GetRules();
		const std::span<const NodeId> Children = GetChildrenOf(Parent);
		// 両側の空白を要する演算子の字のトークンかの判定
		const auto IsSpacedInfixToken = [this, &Rules](const NodeId Child) -> bool {
			const std::string_view Lexeme = GetLexemeOf(Child);
			// 無名の１字の演算子かの返戻
			return !IsNamed(Child) && Lexeme.size() == 1 && Rules.SpacedInfixChars.find(Lexeme.front()) != std::string_view::npos;
		};
		// コメントの端が演算子の読みに関わる文法の中置式の演算子の前後で，規則が及ぶ位置かの返戻
		return Rules.DoesCommentSeparateSpacedInfix && Idx && Idx < Children.size() && Is(Parent, Role::AdjacencySensitiveInfix) &&
		(IsSpacedInfixToken(Children[Idx - 1]) || IsSpacedInfixToken(Children[Idx])) && IsInSpacedInfixScope(Parent);
	}

	/**
	 * 制約の有無の判定関数
	 * @param Kind 制約の種類
	 * @return ノードが其の制約を持てば `true`
	 */
	bool SyntaxFacts::Has(const ConstraintKind Kind) const {
		// 制約のビットの有無の返戻
		return Constraints >> static_cast<uint8_t>(Kind) & 1;
	}

	/**
	 * フィールドの子の取得関数
	 * 探索する子の数 C に対し O(C)
	 * @param Id ノードの識別子
	 * @param Role 子の役割
	 * @return 最初の其のフィールドの子（無ければ無）
	 * @throws std::out_of_range 照会する子の識別子がノード表に無い場合
	 */
	NodeId SyntaxModel::GetFieldChild(const NodeId Id, const ChildRole Role) const {
		// フィールドのビット
		if(const uint64_t Bit = GetFieldBit(Role); Bit) for(const NodeId Child : GetChildrenOf(Id)) if(GetNode(Child).Fields & Bit) {
			// 其のフィールドの子の返戻
			return Child;
		}
		// 其のフィールドの子が無い事の返戻
		return NoNode;
	}

	/**
	 * ========== ノード・トークン・構文事実の取得 ==========
	 */
	/**
	 * トークンのテキストの取得関数
	 * @param Id ノードの識別子
	 * @return 出力するトークンのテキスト（ノードが無ければ空）
	 */
	std::string_view SyntaxModel::GetLexemeOf(const NodeId Id) const {
		// トークンのテキストの返戻
		return Id < Nodes.size() ? std::string_view(Nodes[Id].Lexeme) : std::string_view();
	}

	/**
	 * 後の兄弟の取得関数
	 * @param Id ノードの識別子
	 * @return 後の兄弟（最後の子と根は無）
	 */
	NodeId SyntaxModel::GetNextSibling(const NodeId Id) const {
		// 後の兄弟の取得
		const NodeId Parent = GetParentOf(Id);
		// 後の兄弟の返戻
		return Parent == NoNode ? NoNode : GetChild(Parent, Nodes[Id].Idx + 1);
	}

	/**
	 * 根の取得関数
	 * @return 根の識別子
	 */
	NodeId SyntaxModel::GetRoot() const {
		// 根の返戻
		return Root;
	}

	/**
	 * 親の中のフィールドかの判定関数
	 * @param Id ノードの識別子
	 * @param Role 子の役割
	 * @return ノードが親の中で其のフィールドを持てば `true`
	 */
	bool SyntaxModel::HasField(const NodeId Id, const ChildRole Role) const {
		// フィールドのビットマスクに其の役割を含むかの返戻
		return Id < GetNodeCount() && Nodes[Id].Fields & GetFieldBit(Role);
	}

	/**
	 * 合成した行先のキーの取得関数
	 * @param Anchor 元のアンカー
	 * @param Side 元の置方
	 * @param IsInline 文中の記録か（空に畳む本体への移譲で置方が分かれる）
	 * @return キー
	 */
	uint64_t RewriteTrace::GetMoveKey(const NodeId Anchor, const AnchorSide Side, const bool IsInline) {
		// アンカー・置方・文中かを詰めたキーの返戻
		return uint64_t{Anchor} << 3 | uint64_t{static_cast<uint8_t>(Side)} << 1 | uint64_t{IsInline}; // 下位１ビットは行内か，其の上の２ビットは置方，其れより上はアンカー
	}

	/**
	 * 語の意味の生成する綴りの取得関数
	 * @param Meaning 語の意味
	 * @return 文法が其の意味に定める最初の綴り（綴りを持たなければ空）
	 */
	std::string_view SyntaxRules::GetSpelling(const Word Meaning) const {
		// 語の意味の生成する綴りの取得
		const std::vector<std::string_view> &Spellings = Words[static_cast<size_t>(Meaning)];
		// 最初の綴りの返戻
		return Spellings.empty() ? std::string_view() : Spellings.front();
	}

	/**
	 * 字が演算子の融合に関わるかの判定関数
	 * 登録した記号の総長 L に対し O(L)
	 * @param Char 境界の字
	 * @return 演算子の融合に関われば `true`
	 */
	bool SyntaxRules::CanFuseOperatorChar(const unsigned char Char) const {
		// 融合する字の返戻
		return OperatorFusionChars.find(Char) != std::string_view::npos;
	}

	/**
	 * 代入のトークンと隣接する字が融合するかの判定関数
	 * 登録した記号の総長 L に対し O(L)
	 * @param Before 代入の前の字
	 * @param After 代入の後の字
	 * @return 何れかの側で融合すれば `true`
	 */
	bool SyntaxRules::CanFuseAssignment(const unsigned char Before, const unsigned char After) const {
		// 左右の何れかで融合するかの返戻
		return Before && AssignmentFusionBefore.find(Before) != std::string_view::npos ||
		After && AssignmentFusionAfter.find(After) != std::string_view::npos;
	}

	/**
	 * 範囲の区切同士が融合するかの判定関数
	 * 登録した記号の総長 L に対し O(L)
	 * @param Before 前のトークンの最後の字
	 * @param After 後のトークンの最初の字
	 * @return 別の範囲トークンへ融合すれば `true`
	 */
	bool SyntaxRules::CanFuseRangePair(const unsigned char Before, const unsigned char After) const {
		// 範囲の区切同士が融合するかの判定
		const char Pair[]{static_cast<char>(Before), static_cast<char>(After)};
		// 融合する範囲の組の返戻
		return FusedRangePairs.contains(std::string_view(Pair, 2));
	}

	/**
	 * 名前へ融合する英数字かの判定関数
	 * @param Char 境界の字
	 * @return 英数字なら `true`
	 */
	bool SyntaxRules::IsFusionAlnum(const unsigned char Char) {
		// 英数字かの返戻
		return std::isalnum(Char);
	}

	/**
	 * 演算子名へ融合する英字又は下線かの判定関数
	 * @param Char 境界の字
	 * @return 英字又は下線なら `true`
	 */
	bool SyntaxRules::IsFusionNameStart(const unsigned char Char) {
		// 演算子名を始める字かの返戻
		return IsFusionLetter(Char) || Char == '_';
	}

	/**
	 * CSS / SCSS の値を始める字かの判定関数（語の字と，符号・小数点・エスケープ・`#`・`&`・括弧と文字列の開き）
	 * O(1)
	 * @param Char 判定対象の文字
	 * @return 値を始める字なら `true`
	 */
	bool SyntaxRules::CanStartVal(const unsigned char Char) {
		// 値を始める字かの返戻
		return IsWordChar(Char) || std::string_view("\"#&'(+-.[\\").find(Char) != std::string_view::npos;
	}

	/**
	 * `-` で始まる CSS / SCSS の名前の綴りかの判定関数（補間で続く名前を含む）
	 * @param Text 判定する綴り
	 * @return 名前の綴りなら `true`
	 */
	bool SyntaxRules::IsSignedName(const std::string_view Text) {
		// 他の字で始まる綴りと，記号だけの綴りの返戻
		if(Text.size() < 2 || Text.front() != '-') return false;
		const unsigned char Second = static_cast<unsigned char>(Text[1]);
		// 名前を続ける字か補間の開きかの返戻
		return IsFusionNameStart(Second) || Second == '-' || Second == '\\' || Second > 0X7F || Text.substr(1, 2) == "#{";
	}

	/**
	 * コメントの続く `-` が前の CSS / SCSS の単位の一部かの判定関数（数の続かない `-` は，密着する前の単位の名前に含まれる）
	 * O(1)
	 * @param Text ソース
	 * @param Pos 加減算の記号の位置
	 * @return 単位の一部なら `true`
	 */
	bool SyntaxRules::IsUnitSign(const std::string_view Text, const size_t Pos) {
		// 単位の字へ密着する `-` かの返戻
		return Pos && Text[Pos] == '-' && IsFusionNameStart(static_cast<unsigned char>(Text[Pos - 1]));
	}

	/**
	 * 隣接するトークンが次元値等へ融合するかの判定関数
	 * 登録した記号の総長 L に対し O(L)
	 * @param Last 前のトークンの最後の字
	 * @param After 後のトークンの綴り
	 * @return 融合する組なら `true`
	 */
	bool SyntaxRules::CanFuseDimensionTokens(const unsigned char Last, const std::string_view After) {
		// 後のトークンの無い事の返戻
		if(After.empty()) return false;
		const unsigned char First = static_cast<unsigned char>(After.front());
		const unsigned char Second = After.size() > 1 ? static_cast<unsigned char>(After[1]) : '\0';
		// 名前・数の字かの判定の定義
		const auto IsNameChar = [](const unsigned char Char) -> bool {
			// 英数字・下線・連結符・非 ASCII・エスケープの返戻
			return std::isalnum(Char) || Char == '_' || Char == '-' || Char > 0X7F || Char == '\\';
		};
		// 後のトークンが数で始まるかと，名前を続ける字か補間の開きで始まるか
		const bool IsNumStart = std::isdigit(First) || First == '.' && std::isdigit(Second);
		const bool IsNameStart = IsNameChar(First) || After.starts_with("#{");
		// 融合する組かの返戻
		return IsNameChar(Last) &&
		(IsNameStart || First == '%' || IsNumStart || First == '+' && (std::isdigit(Second) || Second == '.')) ||
		(Last == '+' || Last == '.') && IsNumStart || (Last == '#' || Last == '@' || Last == '$' || Last == '%') && IsNameChar(First) ||
		Last == ':' && First == ':' || Last == '|' && First == '|' ||
		std::string_view("~|^$*").find(static_cast<char>(Last)) != std::string_view::npos && First == '=' ||
		Last == '/' && (First == '*' || First == '/') || Last == '*' && First == '/' || Last == '<' && First == '!';
	}

	/**
	 * テキストが，終える空白を持たない１６進数のエスケープで終わるかの判定関数（CSS Syntax の escape）
	 * １〜６桁の１６進数のエスケープは，直後の空白１つをエスケープの一部と読む
	 * 桁の前のエスケープの開始の字の数 M に対し O(M)
	 * @param Text テキスト
	 * @return 直後に置いた空白をエスケープの一部と読むなら `true`
	 */
	bool SyntaxRules::HasOpenEscape(const std::string_view Text) const {
		// エスケープを読まない文法の返戻
		if(!IdentifierEscapeChar) return false;
		size_t Start = Text.size(), Marks = 0;
		while(Start && Text.size() - Start < 6 && std::isxdigit(static_cast<unsigned char>(Text[Start - 1]))) --Start;
		while(Marks < Start && Text[Start - Marks - 1] == IdentifierEscapeChar) ++Marks;
		// 桁の前の開始の字が，前の開始の字にエスケープされて居ないかの返戻
		return Start < Text.size() && Marks % 2;
	}

	/**
	 * 位置の前のエスケープを終える空白のスキップ関数（CSS Syntax の escape）
	 * 桁の前のエスケープの開始の字の数 M に対し O(M)
	 * @param Text テキスト
	 * @param Pos 位置
	 * @return 直前の字がエスケープを終える空白なら其の前，然もなければ元の位置
	 */
	size_t SyntaxRules::SkipEscapeSpace(const std::string_view Text, const size_t Pos) const {
		// トークンの一部の空白を除いた位置の返戻
		return Pos && IsCssWhitespace(Text[Pos - 1]) && HasOpenEscape(Text.substr(0, Pos - 1)) ? Pos - 1 : Pos;
	}

	/**
	 * 波括弧で囲まれて居ない本体を包めるかの判定関数
	 * @param IsBraced 本体に波括弧が既に有るか
	 * @return 包めるなら `true`
	 */
	bool CanonicalForm::CanWrapBody(const bool IsBraced) const {
		// ラッパーを必要とする形式かの返戻
		return Operation == FormOperation::BraceBody && Cond == FormCond::UnbracedBody && !IsBraced;
	}

	/**
	 * 展開した並びの閉じの前にカンマを生成出来るかの判定関数
	 * @param IsBroken 並びを複数行へ展開したか
	 * @param HasLastElement 閉じの直前に要素が在るか
	 * @param Closer 閉じのトークン
	 * @return カンマを生成出来れば `true`
	 */
	bool CanonicalForm::CanAddTrailingComma(const bool IsBroken, const bool HasLastElement, const unsigned char Closer) const {
		// 展開形の有効な閉じの前に要素が在るかの返戻
		return Operation == FormOperation::TrailingComma && Cond == FormCond::BrokenListWithLastElement &&
		GetPartOf(FormPartRole::LastElement) && GetPartOf(FormPartRole::Close) && IsBroken && HasLastElement &&
		ClosingLexemes.find(Closer) != std::string_view::npos;
	}

	/**
	 * 空の実引数の並びを除いて結果の種別へ組み直せるかの判定関数
	 * @param IsEmpty 実引数の並びが空か
	 * @return 結果の種別を持つ形式で，実引数が空なら `true`
	 */
	bool CanonicalForm::CanOmitEmptyArgs(const bool IsEmpty) const {
		// 空の実引数の並びを除いて結果の種別へ組み直せるかの判定
		const FormPart *const Result = GetPartOf(FormPartRole::Result);
		// 空の実引数を持ち，結果の種別を定義した形式かの返戻
		return Operation == FormOperation::OmitEmptyArgs && Cond == FormCond::EmptyArgs && IsEmpty && Result && Result->Def;
	}

	/**
	 * 生成形式の並びの取得関数
	 * @return 記号毎の生成形式の定義（無ければ空）
	 */
	std::span<const CanonicalForm> CanonicalFormList::GetView() const {
		// 定義の並びの返戻
		return Defs ? std::span<const CanonicalForm>(*Defs) : std::span<const CanonicalForm>();
	}

	/**
	 * 境界の並びの取得関数
	 * @return 子の番号順の境界（持たなければ空）
	 */
	std::span<const SemanticBoundary> SemanticBoundaryList::GetView() const {
		// 境界の並びの返戻
		return std::span<const SemanticBoundary>(Entries);
	}

	/**
	 * コンストラクター（記号毎の定義を参照）
	 * @param Forms 文法の定義が所有する記号毎の生成形式（参照の間は変更しない）
	 */
	CanonicalFormList::CanonicalFormList(const std::vector<CanonicalForm> &Forms) : Defs(&Forms) {}

	/**
	 * ノードの生成形式の取得関数
	 * 固定の生成形式の表の探索は O(1)
	 * @param Id ノードの識別子
	 * @param Operation 共通操作
	 * @return ノードの種別が其の操作に使える生成形式（無ければ無）
	 */
	const CanonicalForm *SyntaxModel::GetFormOf(const NodeId Id, const FormOperation Operation) const {
		// 種別の定義を持たないノードに生成形式が無い事の返戻
		if(Id >= GetNodeCount()) return nullptr;
		const KindDef *const Def = Nodes[Id].Kind.Def;
		// 種別を持たないノードの返戻
		if(!Def) return nullptr;
		// 投影済の構文事実が持つ生成形式の探索
		const CanonicalFormList &Forms = Nodes[Id].Facts.GetExtra().Forms;
		// 操作と所有者の役割に適用出来る形式の返戻
		for(const CanonicalForm &Form : Forms.GetView()) if(Form.Operation == Operation && Form.CanApplyTo(Def->Roles)) return &Form;
		// 使える生成形式の無い事の返戻
		return nullptr;
	}

	/**
	 * 生成形式の並びの先頭の取得関数
	 * @return 並びの先頭
	 */
	std::span<const CanonicalForm>::iterator CanonicalFormList::begin() const {
		// 並びの先頭の返戻
		return GetView().begin();
	}

	/**
	 * 境界の並びの先頭の取得関数
	 * @return 並びの先頭
	 */
	std::span<const SemanticBoundary>::iterator SemanticBoundaryList::begin() const {
		// 並びの先頭の返戻
		return GetView().begin();
	}

	/**
	 * 生成形式の並びの終端の取得関数
	 * @return 並びの終端
	 */
	std::span<const CanonicalForm>::iterator CanonicalFormList::end() const {
		// 並びの終端の返戻
		return GetView().end();
	}

	/**
	 * 境界の並びの終端の取得関数
	 * @return 並びの終端
	 */
	std::span<const SemanticBoundary>::iterator SemanticBoundaryList::end() const {
		// 並びの終端の返戻
		return GetView().end();
	}

	/**
	 * 子の前の意味を持つ境界の取得関数
	 * 境界の数 B に対し O(log(B + 1))
	 * @param Idx 境界の後に続く子の番号
	 * @return 境界（記録が無ければ `nullptr`）
	 */
	const SemanticBoundary *SyntaxFacts::GetBoundaryBefore(const uint32_t Idx) const {
		// 子の前の意味を持つ境界の取得
		const std::span<const SemanticBoundary> Recorded = GetExtra().Boundaries.GetView();
		const std::span<const SemanticBoundary>::iterator Found = std::lower_bound(
			Recorded.begin(),
			Recorded.end(),
			Idx,
			[](const SemanticBoundary &Boundary, const uint32_t Wanted) -> bool {
				// 子の番号の大小の返戻
				return Boundary.Before < Wanted;
			}
		);
		// 境界の記録の返戻
		return Found == Recorded.end() || Found->Before != Idx ? nullptr : &*Found;
	}

	/**
	 * 投影又は生成形式で確定したトークンの役割の判定関数
	 * @param Id トークンのノード
	 * @param Wanted 役割
	 * @return 入力又は生成形式で確認した役割を持てば `true`
	 */
	bool SyntaxModel::IsTokenRole(const NodeId Id, const Role Wanted) const {
		// ノード又は記法が無い場合の返戻
		if(Id >= GetNodeCount() || !Def) return false;
		const SyntaxNode &Node = Nodes[Id];
		// 定義の無いノードと部分木はトークンとして扱わない
		if(!Node.Kind.Def || !Node.Children.empty()) return false;
		// 綴りがトークンと異なる区切の意味は，区切の字と長さに依らず投影済の定義を読む
		const KindDef *const Delimiter = Node.Facts.Extra ? Node.Facts.GetExtra().DelimiterDef : nullptr;
		const KindDef *const Token = Delimiter ? Delimiter : Node.Facts.TokenDef;
		// 投影又は生成形式から得たトークンの役割の返戻
		return Token && Token->Roles.test(static_cast<size_t>(Wanted));
	}

	/**
	 * 部分木の端のトークンの役割の判定関数
	 * 葉の全文を照合し，リテラル本文の端の記号を独立したトークンと扱わない
	 * @param Edge 部分木の端のトークンの葉
	 * @param Wanted 判定する役割
	 * @return 端のトークンが役割を持てば `true`
	 */
	bool SyntaxModel::IsEdgeRole(const LexicalEdge &Edge, const Role Wanted) const {
		// 端のトークンの役割の返戻
		return IsTokenRole(Edge.Leaf, Wanted);
	}

	/**
	 * 登録済トークン全体の定義の取得関数
	 * １バイトの綴りは共有済のインデックスで引き，其の他は綴り全体を照合する
	 * １バイトの綴りは O(1)，其の他はトークン長 B に対し期待値 O(B)
	 * @param Text トークン全体の綴り
	 * @return 登録した綴りの定義又は無
	 */
	const KindDef *SyntaxRules::GetTokenDef(const std::string_view Text) const {
		// 同じ登録定義の１バイトの綴りの返戻
		if(Text.size() == 1) return SingleByteTokens[static_cast<unsigned char>(Text.front())];
		const std::unordered_map<std::string_view, FormPart>::const_iterator Found = TokenDefs.find(Text);
		// 登録した綴り全体の定義の返戻
		return Found == TokenDefs.end() ? nullptr : Found->second.Def;
	}

	/**
	 * 登録済トークン全体の役割集合の取得関数
	 * @param Text トークン全体の綴り
	 * @return 登録した綴りの役割集合又は無
	 */
	const RoleSet *SyntaxRules::GetTokenRoles(const std::string_view Text) const {
		const KindDef *const Kind = GetTokenDef(Text);
		// 登録した綴りの役割集合の返戻
		return Kind ? &Kind->Roles : nullptr;
	}

	/**
	 * 登録済トークンの綴りの役割の判定関数
	 * @param Text トークン全体の綴り
	 * @param Wanted 判定する役割
	 * @return 登録したトークン全体が役割を持てば `true`
	 */
	bool SyntaxRules::HasTokenRole(const std::string_view Text, const Role Wanted) const {
		const RoleSet *const Roles = GetTokenRoles(Text);
		// 登録した綴りに対応する役割の返戻
		return Roles && Roles->test(static_cast<size_t>(Wanted));
	}

	/**
	 * 部分木の端の文字が持つ文字の接続の役割の判定関数
	 * 括弧を除いた後の接続の判定に用い，文の区切トークンの判定とは区別する
	 * @param Edge 部分木の端の葉と文字
	 * @param Wanted 判定する役割
	 * @return 端の文字の綴りが役割を持てば `true`
	 */
	bool SyntaxModel::IsEdgeCharRole(const LexicalEdge &Edge, const Role Wanted) const {
		// 端の文字を持たない場合の返戻
		if(Edge.Leaf == NoNode || !Def) return false;
		const char Char = static_cast<char>(Edge.Char);
		// １文字の綴りに対応する役割の返戻
		return Def->HasTokenRole(std::string_view(&Char, 1), Wanted);
	}

	/**
	 * 使用可能な記法かの判定関数（整形仕様 4.2）
	 * 登録した記法の数 N に対し O(N)
	 * @param Notation コメントの記法
	 * @return 文法が記法を読むなら `true`
	 */
	bool NotationRules::IsAvailable(const CommentNotation Notation) const {
		// 使用可能な記法の有無の返戻
		return std::ranges::find(AvailableNotations, Notation, &AvailableNotation::Notation) != AvailableNotations.end();
	}

	/**
	 * ドキュメントの記法のドキュメント形式の取得関数（整形仕様 4.2）
	 * 登録した記法の数 N に対し O(N)
	 * @param Notation コメントの記法
	 * @return 記法をドキュメントに使う時の入力のドキュメント形式（ドキュメントに使わない記法は無）
	 */
	std::optional<DocumentFormId> NotationRules::GetDocFormOf(const CommentNotation Notation) const {
		// ドキュメントの記法のドキュメント形式の取得
		const std::vector<DocumentNotation>::const_iterator Found =
		std::ranges::find(DocumentForms, Notation, &DocumentNotation::Notation);
		// 記法のドキュメント形式の返戻（ドキュメントに使わない記法は無）
		return Found == DocumentForms.end() ? std::nullopt : std::optional<DocumentFormId>(Found->Form);
	}

	/**
	 * ドキュメント形式が囲みのコード例を読むかの判定関数（整形仕様 8.3.2）
	 * 登録した記法の数 N に対し O(N)
	 * @param Form ドキュメント形式（無ければ言語の採用形式）
	 * @return 形式が囲みのコード例を読むか，言語がドキュメントの記法を持たなければ `true`
	 */
	bool NotationRules::IsReadingFences(const std::optional<DocumentFormId> Form) const {
		// 形式又は採用形式の定義の取得
		const CommentOutputForm *const Adopted = GetAdoptedFormOf(CommentUse::Doc);
		const std::optional<DocumentFormId> Wanted = Form || !Adopted ? Form : GetDocFormOf(Adopted->Notation);
		const std::vector<DocumentNotation>::const_iterator Found = std::ranges::find(DocumentForms, Wanted, &DocumentNotation::Form);
		// 囲みのコード例の読みの返戻
		return Found == DocumentForms.end() || Found->HasFencedCode;
	}

	/**
	 * 囲む本体のドキュメント記法かの判定関数
	 * 登録した記法の数 N に対し O(N)
	 * @param Notation コメントの記法
	 * @return 囲む本体を説明する記法なら `true`
	 */
	bool NotationRules::IsInnerDoc(const CommentNotation Notation) const {
		// 入力記法の説明する側の返戻
		const std::vector<DocumentNotation>::const_iterator Found =
		std::ranges::find(DocumentForms, Notation, &DocumentNotation::Notation);
		return Found != DocumentForms.end() && Found->IsInner;
	}

	/**
	 * 用途と説明する側の採用記法の取得関数（整形仕様 4.2，8.5）
	 * 登録した記法の数 N に対し O(N)
	 * @param Use コメントの用途
	 * @param IsInner 囲む本体のドキュメントを選ぶか
	 * @return 用途の採用記法（其の用途の記法を揃えない文法は無）
	 */
	const CommentOutputForm *NotationRules::GetAdoptedFormOf(const CommentUse Use, const bool IsInner) const {
		// 用途の採用記法の取得
		const std::vector<CommentOutputForm>::const_iterator Found = std::ranges::find_if(
			OutputForms.Forms,
			[Use, IsInner](const CommentOutputForm &Form) -> bool {
				// 用途と説明する側が一致するかの返戻
				return Form.Use == Use && Form.IsInner == IsInner;
			}
		);
		// 用途の採用記法の返戻（無ければ無）
		return Found == OutputForms.Forms.end() ? nullptr : &*Found;
	}

	/**
	 * コンストラクター（空の並びは領域を確保しない）
	 * 境界の数 B に対し O(B)（境界と間隙を移動する）
	 * @param Boundaries 子の番号順の境界
	 * @throws std::bad_alloc 境界の並びを持つメモリーを確保出来ない場合
	 */
	SemanticBoundaryList::SemanticBoundaryList(std::vector<SemanticBoundary> &&Boundaries) :
	Entries(std::make_move_iterator(Boundaries.begin()), std::make_move_iterator(Boundaries.end())) {}

	/**
	 * 指定メモリーの空の並びの生成関数
	 * @param Memory 境界の並びを確保するリソース
	 */
	SemanticBoundaryList::SemanticBoundaryList(std::pmr::memory_resource *const Memory) : Entries(Memory) {} // リソースの設定
	/**
	 * 指定メモリーの稀な事実の生成関数
	 * @param Memory 境界の並びを確保するリソース
	 */
	RareSyntaxFacts::RareSyntaxFacts(std::pmr::memory_resource *const Memory) : Boundaries(Memory) {} // 境界の並びのリソースの設定

	/**
	 * 制約の追加関数
	 * @param Kind 制約の種類
	 */
	void SyntaxFacts::Add(const ConstraintKind Kind) {
		// 制約の追加
		Constraints |= static_cast<uint16_t>(1 << static_cast<uint8_t>(Kind));
		// 終了
		return;
	}

	/**
	 * 名前付のノードかの判定関数
	 * @return 共通のノード種別が構文なら `true`
	 */
	bool SyntaxKind::IsNamed() const {
		// 名前付かの返戻
		return Def->IsNamed;
	}

	/**
	 * 名前付のノードかの判定関数
	 * @param Id ノードの識別子
	 * @return 名前付のノードなら `true`（ノードが無ければ `false`）
	 */
	bool SyntaxModel::IsNamed(const NodeId Id) const {
		// 名前付かの返戻
		return Id < GetNodeCount() && Nodes[Id].Kind.IsNamed();
	}

	/**
	 * 生成するノードの種別と構文事実の定義の取得関数
	 * テキストの長さ L に対し期待値 O(L)，明示した生成形式は O(1)
	 * @param Generated 生成するノード
	 * @return 生成形式が与える定義，又はトークンのテキストで引いた定義
	 * @throws FormatLimitExceeded 文法が其の種別を持たない場合（正規化の不具合）
	 */
	const FormPart &SyntaxModel::GetDefFor(const GeneratedNode &Generated) const {
		// 生成するノードの種別と構文事実の定義の取得
		const FormPart *Chosen = Generated.Def.Def ? &Generated.Def : nullptr;
		// 名前の無いトークンは固定の定義のテキスト毎の種別と事実で引く
		if(!Chosen && !Generated.IsNamed) {
			if(
				const std::unordered_map<std::string_view, FormPart>::const_iterator Found = Def->TokenDefs.find(Generated.Kind);
				Found != Def->TokenDefs.end()
			) Chosen = &Found->second;
		}
		if(!Chosen) throw FormatLimitExceeded("the grammar has no kind for a generated node", FailureReason::FormatterDefect);
		// 生成する種別と構文事実の定義の返戻
		return *Chosen;
	}

	/**
	 * 前の名前付の兄弟の取得関数
	 * 探索する子又は兄弟の数 C に対し O(C)
	 * @param Id ノードの識別子
	 * @return 前の名前付の兄弟（無ければ無）
	 * @throws std::out_of_range 親の識別子がノード表に無い場合
	 */
	NodeId SyntaxModel::GetPrevNamedSibling(const NodeId Id) const {
		// 前の名前付の兄弟の取得
		NodeId Prev = GetPrevSibling(Id);
		while(Prev != NoNode && !IsNamed(Prev)) Prev = GetPrevSibling(Prev);
		// 前の名前付の兄弟の返戻
		return Prev;
	}

	/**
	 * 現存ノードの生成部品の取得関数
	 * @param Id 種別と空行比較を保持するノード
	 * @return 同じノードの種別と空行比較を持つ生成部品
	 * @throws std::out_of_range ノードの識別子がノード表の範囲外の場合
	 */
	FormPart SyntaxModel::GetGenerationPartOf(const NodeId Id) const {
		// 現存ノードの生成部品の取得
		const SyntaxNode &Node = GetNode(Id);
		// 元の構文に対応する生成部品の返戻
		return {
			FormPartRole::Result,
			Node.Kind.Def,
			{},
			FormPartRole::Result,
			ChildRole::None,
			Node.Kind.IsNamed(),
			Node.Facts.BlankKey,
			Node.Facts.GetExtra().Forms,
			Node.Facts.Meanings,
			Node.Facts.TokenDef
		};
	}

	/**
	 * 種別毎の照会対象の役割列の取得関数
	 * 同じ種別のノードは選別済の固定の列を共有する
	 * 初回は種別の役割数 R に対し O(R)，以後は期待値 O(1)
	 * @param Kind 固定の種別
	 * @return 此のインデックスで照会する役割だけの昇順の列
	 * @throws std::bad_alloc 役割列のメモリーを確保出来ない場合
	 * @throws std::length_error 役割列の上限を超える場合
	 */
	const std::vector<Role> &SyntaxModel::IndexedRolesOf(const KindDef &Kind) {
		// 種別毎の照会対象の役割列の取得
		const std::pair<std::unordered_map<const KindDef *, std::vector<Role>>::iterator, bool> Entry =
		IndexedRoleLists.try_emplace(&Kind);
		if(Entry.second) for(const Role Wanted : Kind.RoleList) if(IndexedRoles.test(static_cast<size_t>(Wanted))) {
			Entry.first->second.push_back(Wanted);
		}
		// 此の種別の選別済の役割列の返戻
		return Entry.first->second;
	}

	/**
	 * 書換が変更したノードの記録関数
	 * 変更ノードの記録は償却 O(1)，名前のテキストの事実の破棄は O(1)
	 * @param Id 変更したノード
	 * @throws std::bad_alloc ノードの事実のメモリーを確保出来ない場合
	 * @throws std::length_error ノードの事実の要素数上限を超える場合
	 */
	void SyntaxModel::Touch(const NodeId Id) {
		// 対象の無い記録の終了
		if(Id == NoNode) return;
		if(HasRoleIdx) LastTouched.insert(Id);
		Nodes[Id].Facts.Spelling.reset();
		// 終了
		return;
	}

	/**
	 * ノードの現在の役割のインデックスへの登録関数
	 * 変更前後の種別の役割数 R に対し O(R log(R + 1))
	 * @param Id 登録するノード
	 * @throws std::bad_alloc 役割又は登録位置のメモリーを確保出来ない場合
	 * @throws std::length_error 役割又は登録位置の列の上限を超える場合
	 */
	void SyntaxModel::IdxRoles(const NodeId Id) {
		// ノードの現在の役割のインデックスへの登録
		if(IndexedKinds.size() <= Id) {
			IndexedKinds.resize(Id + 1, nullptr);
			IndexedPositionRanges.resize(Id + 1);
		}
		const KindDef *const Prev = IndexedKinds[Id], *const Cur = KeptAfter[Id] ? nullptr : Nodes[Id].Kind.Def;
		// 同じ種別のインデックスの終了
		if(Prev == Cur) return;
		PositionBuffer.clear();
		const std::vector<Role> *const PrevRoles = Prev ? &IndexedRolesOf(*Prev) : nullptr;
		const std::vector<Role> *const CurRoles = Cur ? &IndexedRolesOf(*Cur) : nullptr;
		if(CurRoles) PositionBuffer.resize(CurRoles->size());
		if(PrevRoles) for(size_t Idx = 0; Idx < PrevRoles->size(); ++Idx) {
			const Role Wanted = (*PrevRoles)[Idx];
			const size_t RoleNum = static_cast<size_t>(Wanted), Pos = IndexedPositions[IndexedPositionRanges[Id].first + Idx];
			if(Cur && Cur->Roles.test(RoleNum)) continue;
			std::vector<NodeId> &Indexed = RoleNodes[RoleNum];
			const NodeId Last = Indexed.back();
			const std::vector<Role> &Roles = IndexedRolesOf(*IndexedKinds[Last]);
			Indexed[Pos] = Last;
			IndexedPositions[
				IndexedPositionRanges[Last].first + static_cast<size_t>(std::lower_bound(Roles.begin(), Roles.end(), Wanted) - Roles.begin())
			] = Pos;
			Indexed.pop_back();
		}
		if(CurRoles) for(size_t Idx = 0; Idx < CurRoles->size(); ++Idx) {
			const Role Wanted = (*CurRoles)[Idx];
			if(const size_t RoleNum = static_cast<size_t>(Wanted); Prev && Prev->Roles.test(RoleNum)) {
				PositionBuffer[Idx] = IndexedPositions[
					IndexedPositionRanges[Id].first +
					static_cast<size_t>(std::lower_bound(PrevRoles->begin(), PrevRoles->end(), Wanted) - PrevRoles->begin())
				];
			} else {
				PositionBuffer[Idx] = RoleNodes[RoleNum].size();
				RoleNodes[RoleNum].push_back(Id);
			}
		}
		// 旧役割の参照を終えてから同じ範囲を再使用し，容量が不足する時だけ共有の列へ追加
		std::pair<size_t, size_t> &Range = IndexedPositionRanges[Id];
		if(Range.second < PositionBuffer.size()) {
			Range = {IndexedPositions.size(), PositionBuffer.size()};
			IndexedPositions.resize(Range.first + Range.second);
		}
		std::copy(PositionBuffer.begin(), PositionBuffer.end(), IndexedPositions.begin() + Range.first);
		IndexedKinds[Id] = Cur;
		// 終了
		return;
	}

	/**
	 * 保持した区間内での部分木の採番関数
	 * 前順と後順の間へ子孫を置き，区間の外の番号は変更しない
	 * 対象のノード数 N に対し O(N)
	 * @param Id 更新する部分木
	 * @return 区間の余裕が足りれば `true`
	 * @throws std::bad_alloc 走査の列を確保出来ない場合
	 * @throws std::length_error 走査の列の上限を超える場合
	 */
	bool SyntaxModel::IsOrderNumberingSuccessful(const NodeId Id) const {
		// 順序区間の書込先の収集
		// 書込先の列を修復間で再使用し，追加で移動しないノードを後から引き直さない
		std::vector<uint64_t *> &Events = OrderEvents;
		Events.clear();
		NodeId Current = Id;
		bool IsExit = false;
		while(true) {
			const SyntaxNode &Node = Nodes[Current];
			Events.push_back(IsExit ? &Node.OrderLast : &Node.OrderFirst);
			if(IsExit) {
				if(Current == Id) break;
				if(const SyntaxNode &Parent = Nodes[Node.Parent]; Node.Idx + 1 < Parent.Children.size()) {
					Current = Parent.Children[Node.Idx + 1];
					IsExit = false;
				} else Current = Node.Parent;
			} else if(!Node.Children.empty()) Current = Node.Children.front();
			else IsExit = true;
		}
		const uint64_t First = Id == Root ? 1 : Nodes[Id].OrderFirst;
		const uint64_t Last = Id == Root ? std::numeric_limits<uint64_t>::max() : Nodes[Id].OrderLast;
		const uint64_t Step = (Last - First) / (Events.size() - 1);
		// 新しい子孫を収容出来ない区間での失敗の返戻
		if(!Step) return false;
		for(size_t Pos = 0; Pos < Events.size(); ++Pos) *Events[Pos] = Pos * Step + First;
		Nodes[Id].OrderLast = Last;
		// 区間内の更新の完了の返戻
		return true;
	}

	/**
	 * 子列の変更に依る順序区間の修復関数
	 * 順序を保つ子の区間は固定し，其の間に移動・挿入した子だけを採番する
	 * 直接の子数 C と採番する部分木のノード数 N に対し O(C + N)
	 * @param Id 子列を変更した親
	 * @param FirstChild 変更が始まる子の位置
	 * @return 区間の余裕が足りれば `true`
	 * @throws std::bad_alloc 走査の列を確保出来ない場合
	 * @throws std::length_error 走査の列の上限を超える場合
	 */
	bool SyntaxModel::IsOrderRepairSuccessful(const NodeId Id, const uint32_t FirstChild) const {
		// 既存の順序番号の再配分
		// 既存の子の間に残る番号を，新しい部分木へ割り当てる
		const SyntaxNode &Parent = Nodes[Id];
		size_t Start = std::min<size_t>(FirstChild, Parent.Children.size());
		uint64_t Before = Start ? Nodes[Parent.Children[Start - 1]].OrderLast : Parent.OrderFirst;
		for(size_t Pos = Start; Pos <= Parent.Children.size(); ++Pos) {
			const SyntaxNode *const Child = Pos == Parent.Children.size() ? nullptr : &Nodes[Parent.Children[Pos]];
			if(Child && !(Before < Child->OrderFirst && Child->OrderLast < Parent.OrderLast)) continue;
			if(Start != Pos) {
				const uint64_t Step = ((Child ? Child->OrderFirst : Parent.OrderLast) - Before - 1) / (Pos - Start);
				// 子の間の余裕が無い場合に親の区間内で配り直した結果の返戻
				if(Step < 2) return IsOrderNumberingSuccessful(Id);
				for(size_t Next = Start; Next < Pos; ++Next) {
					const NodeId Moved = Parent.Children[Next];
					Nodes[Moved].OrderFirst = (Next - Start) * Step + Before + 1;
					Nodes[Moved].OrderLast = Nodes[Moved].OrderFirst + Step - 1;
					// 移した部分木が収まらない場合に親の区間を使った結果の返戻
					if(!IsOrderNumberingSuccessful(Moved)) return IsOrderNumberingSuccessful(Id);
				}
			}
			if(Child) Before = Child->OrderLast;
			Start = Pos + 1;
		}
		// 既存の区間を保った更新の完了の返戻
		return true;
	}

	/**
	 * 順序照会の前の変更部分木の更新関数
	 * 同じ親の変更を纏め，順序を保つ子と無関係な部分木は再採番しない
	 * 変更根数 Q，直接の子数 C，採番量 N に対し O(Q log(Q + 1) + C + N)
	 * @throws FormatLimitExceeded 順序番号の容量を超える場合
	 * @throws std::bad_alloc 変更根又は走査の列を確保出来ない場合
	 * @throws std::length_error 走査の列の上限を超える場合
	 */
	void SyntaxModel::EnsureOrder() const {
		// 初回又は根其の物を置換した場合だけ全体を採番する
		if(OrderRoot != Root) {
			if(!IsOrderNumberingSuccessful(Root)) {
				throw FormatLimitExceeded("the syntax order numbering exceeds its range", FailureReason::FormatterDefect);
			}
			OrderRoot = Root;
			OrderChanges.clear();
		}
		while(!OrderChanges.empty()) {
			std::vector<std::pair<NodeId, uint32_t>> Changed(OrderChanges.begin(), OrderChanges.end());
			OrderChanges.clear();
			// 変更前の順で修復し，移動先の区間は子列の現在の順で確定する
			WorkSort::Stable(
				std::span(Changed),
				[this](const std::pair<NodeId, uint32_t> &Left, const std::pair<NodeId, uint32_t> &Right) -> bool {
					// 変更前の前順の大小の返戻
					return Nodes[Left.first].OrderFirst < Nodes[Right.first].OrderFirst;
				}
			);
			for(const std::pair<NodeId, uint32_t> &Entry : Changed) {
				const NodeId Id = Entry.first;
				if(KeptAfter[Id] || Id != Root && Nodes[Id].Parent == NoNode) continue;
				if(!IsOrderRepairSuccessful(Id, Entry.second)) {
					NodeId Outer = Nodes[Id].Parent;
					while(Outer != NoNode && !IsOrderNumberingSuccessful(Outer)) Outer = Nodes[Outer].Parent;
					if(Outer == NoNode) throw FormatLimitExceeded("the syntax order numbering exceeds its range", FailureReason::FormatterDefect);
				}
			}
		}
		// 構築後の最初の照会で残った変更も確定した場合は，書込先を保持しない
		if(IsOrderWorkReleased && !OrderEvents.empty()) std::vector<uint64_t *>().swap(OrderEvents);
		// 終了
		return;
	}

	/**
	 * 子列が変わる部分木の順序の失効関数
	 * 新規ノードは未だ番号を持たない為，既存の最内の区間へ変更を纏める
	 * @param Id 子列を変える親
	 * @param FirstChild 変更を始める子の位置
	 * @throws std::bad_alloc 変更根の集合を確保出来ない場合
	 */
	void SyntaxModel::MarkOrderChange(NodeId Id, uint32_t FirstChild) {
		// 未使用の順序インデックスの場合の終了
		if(OrderRoot == NoNode) return;
		while(Id != NoNode && !Nodes[Id].OrderFirst) {
			Id = Nodes[Id].Parent;
			FirstChild = 0;
		}
		if(Id != NoNode) {
			const std::map<NodeId, uint32_t>::iterator Found = OrderChanges.try_emplace(Id, FirstChild).first;
			Found->second = std::min(Found->second, FirstChild);
		}
		// 終了
		return;
	}

	/**
	 * 接続・切離・種別変更に依る既知の子数の更新関数
	 * 未照会の親には記録を作らず，既知の親だけを差分で保つ
	 * O(1)
	 * @param Parent 子数を保つ親（無も可）
	 * @param HadNamedChild 変更前に名前付の子を持って居たか
	 * @param HasNamedChild 変更後に名前付の子を持つか
	 */
	void SyntaxModel::UpdateNamedChildCount(const NodeId Parent, const bool HadNamedChild, const bool HasNamedChild) {
		// 未照会又は名前付の数を変えない更新の終了
		if(
			Parent >= NamedChildCounts.size() || NamedChildCounts[Parent] == std::numeric_limits<uint32_t>::max() ||
			HadNamedChild == HasNamedChild
		) return;
		NamedChildCounts[Parent] -= static_cast<uint32_t>(HadNamedChild);
		NamedChildCounts[Parent] += static_cast<uint32_t>(HasNamedChild);
		// 終了
		return;
	}

	/**
	 * 親の子の並びからの切離関数
	 * 対象以後の兄弟数 S と境界数 B に対し O(S + B)
	 * @param Id 切り離すノード
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	void SyntaxModel::Detach(const NodeId Id) {
		// 親の子の並び
		const NodeId Parent = Nodes[Id].Parent;
		MarkOrderChange(Parent, Nodes[Id].Idx);
		// 親子の接続と子の並びの更新
		Touch(Id);
		Touch(Parent);
		if(Parent != NoNode) {
			const uint32_t Removed = Nodes[Id].Idx;
			NodeBuffer<NodeId> &Siblings = Nodes[Parent].Children;
			Siblings.erase(Siblings.begin() + Removed);
			UpdateNamedChildCount(Parent, IsNamed(Id), false);
			// 後の兄弟の位置の振直
			for(uint32_t Idx = Removed; Idx < Siblings.size(); ++Idx) Nodes[Siblings[Idx]].Idx = Idx;
			// 除いた子の前の境界の除去と後続の境界の番号の更新
			if(!Nodes[Parent].Facts.GetExtra().Boundaries.GetView().empty()) {
				std::pmr::vector<SemanticBoundary> &Boundaries = Nodes[Parent].Facts.EditExtra().Boundaries.Edit();
				std::erase_if(
					Boundaries,
					[Removed](const SemanticBoundary &Boundary) -> bool {
						// 除いた子の前の境界かの返戻
						return Boundary.Before == Removed;
					}
				);
				for(SemanticBoundary &Boundary : Boundaries) if(Boundary.Before > Removed) --Boundary.Before;
			}
		}
		InvalidateBindingLocation(Id);
		Nodes[Id].Parent = NoNode;
		// 終了
		return;
	}

	/**
	 * ノードの追加関数
	 * 識別子は追加の順に振り，除いたノードの識別子も再利用しない
	 * 種別が持つ役割数 R に対し O(R log(R + 1))，ノード表の追加は償却 O(1)
	 * @param Node 追加するノード（識別子は此処で振る）
	 * @return 振った識別子
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	NodeId SyntaxModel::AddNode(SyntaxNode &&Node) {
		// ノードの追加
		// 振る識別子
		const NodeId Target = static_cast<NodeId>(Nodes.size());
		// ノード表と役割インデックスへの追加
		Nodes.emplace_back(std::move(Node));
		KeptAfter.push_back(0);
		if(HasRoleIdx) IdxRoles(Target);
		Touch(Target);
		// 振った識別子の返戻
		return Target;
	}

	/**
	 * 部分木のトークンのテキストを区切無で繋いだテキストの取得関数
	 * トークンの葉の比較（`await` 等）に使い，トークンの間の空白を持たない
	 * 部分木のノード数 V とテキストの長さ N に対し O(V + N)
	 * @param Id ノードの識別子
	 * @return テキスト
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	std::string SyntaxModel::GetText(const NodeId Id) const {
		// ノード表の範囲外の場合の空のテキストの返戻
		if(Id >= Nodes.size()) return {};
		// 単一トークンの返戻
		if(Nodes[Id].Children.empty()) return std::string(Nodes[Id].Lexeme);
		// 部分木のトークンの連結
		std::string Joined;
		std::vector<NodeId> Stack{Id};
		while(!Stack.empty()) {
			const NodeId Top = Stack.back();
			Stack.pop_back();
			if(Top >= Nodes.size()) continue;
			Joined += Nodes[Top].Lexeme;
			Stack.insert(Stack.end(), Nodes[Top].Children.rbegin(), Nodes[Top].Children.rend());
		}
		// 繋いだテキストの返戻
		return Joined;
	}

	/**
	 * 同じ親の既存ノードの一括切離関数
	 * 子の位置と境界を親毎に１度詰め直す
	 * 束縛の変更記録の総費用を Q とする
	 * 移動数 M，親毎の子数の総和 C，境界数 B，間隙のコピー総長 L に対し期待値 O(M + C + B + L + Q)
	 * @param Moved 切り離す既存ノード
	 * @throws std::bad_alloc 親毎の集合又は境界のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 指定したノード又は境界の位置が表の範囲外の場合
	 */
	void SyntaxModel::DetachBatch(const std::vector<NodeId> &Moved) {
		// 同じ親の既存ノードの一括切離
		std::unordered_map<NodeId, std::unordered_set<NodeId>> ByParent;
		// 切り離す前の変更の記録は構造を変えない為，ネストした移動の部分木を１度だけ辿る
		const bool ShouldShareWalk = Moved.size() > 1;
		if(ShouldShareWalk) StartInvalidation();
		for(const NodeId Node : Moved) {
			if(Nodes[Node].Parent == NoNode) continue;
			MarkBindingChange(Node, ShouldShareWalk);
			ByParent[Nodes[Node].Parent].insert(Node);
		}
		for(const std::pair<const NodeId, std::unordered_set<NodeId>> &Entry : ByParent) {
			const NodeId Parent = Entry.first;
			MarkOrderChange(Parent, 0);
			Touch(Parent);
			NodeBuffer<NodeId> &Children = Nodes[Parent].Children;
			std::vector<uint32_t> &Positions = DetachPositions;
			Positions.resize(Children.size() + 1);
			uint32_t Kept = 0;
			for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
				Positions[Idx] = Kept;
				if(const NodeId Child = Children[Idx]; Entry.second.contains(Child)) {
					UpdateNamedChildCount(Parent, IsNamed(Child), false);
					Touch(Child);
					InvalidateBindingLocation(Child);
					Nodes[Child].Parent = NoNode;
				} else {
					Children[Kept] = Child;
					Nodes[Child].Idx = Kept++;
				}
			}
			Positions.back() = Kept;
			std::vector<SemanticBoundary> Boundaries;
			for(const SemanticBoundary &Boundary : Nodes[Parent].Facts.GetExtra().Boundaries.GetView()) {
				if(Boundary.Before < Positions.size() - 1 && Positions[Boundary.Before] == Positions[Boundary.Before + 1]) continue;
				SemanticBoundary Next = Boundary;
				Next.Before = Positions.at(Boundary.Before);
				Boundaries.push_back(std::move(Next));
			}
			Children.resize(Kept);
			Nodes[Parent].Facts.EditExtra().Boundaries = SemanticBoundaryList(std::move(Boundaries));
		}
		DetachPositions.clear();
		// 終了
		return;
	}

	/**
	 * 原文のノードを含まない生成部分木かの判定関数
	 * O(1)
	 * @param Id 現存するノードの識別子
	 * @return 新しく補った部分木なら `true`（原文のコピーと移動は `false`）
	 */
	bool SyntaxModel::IsInsertedNode(const NodeId Id) const {
		// 原文のノードには生成の記録を作らない
		return Id < InsertedNodes.size() && InsertedNodes[Id];
	}

	/**
	 * 規則から生成するノードの部分木の追加関数
	 * 生成部分木のノードを追加し，既存ノードを指定した位置へ接続する
	 * 子を指定しないコピーの子孫は，先の操作を適用した元の部分木からコピーする
	 * 部分木の根を親の子の並びへ挿入する処理は呼出側が行う
	 * 束縛の変更記録の総費用を Q とする
	 * 子孫のコピーを含む生成部品数 G，トークン・境界のコピー量 B と既存ノードの切離費用 D に対し O(G + B + D + Q)
	 * @param Generated 生成するノード
	 * @param Parent 親
	 * @param Idx 親の子の並びの中の位置
	 * @param ShouldMarkBinding 束縛の構造の変更を記録するか（値を包む括弧だけなら偽）
	 * @return 加えた部分木の根
	 * @throws FormatLimitExceeded 文法が其の種別を持たない場合，又はコピーが出力の大きさの上限を超える場合
	 * @throws std::bad_alloc ノード・生成の作業列・変更記録又はアンカーのメモリーを確保出来ない場合
	 * @throws std::length_error ノードのコピー・作業列又はアンカーの要素数上限を超える場合
	 * @throws std::out_of_range 指定したノードがノード表に無い場合
	 */
	NodeId SyntaxModel::AddGenerated(
		const GeneratedNode &Generated,
		const NodeId Parent,
		const uint32_t Idx,
		const bool ShouldMarkBinding
	) {
		// 生成部分木の組立の状態
		struct Frame {
			const GeneratedNode *Src; // 組み立てる生成部分木
			NodeId Parent;
			uint32_t Idx;
			const GeneratedChildren *Children = nullptr; // 組み立てる子の並び（既存のノードは無）
			NodeId Id = NoNode;
			uint32_t NextChild = 0;
			bool HasEntered = false;
		};
		std::deque<GeneratedChildren> Copies; // 元の部分木からコピーした子の並び（枠からの参照を保つ）
		// 生成部分木の後行順の構築
		std::vector<Frame> Pending{{&Generated, Parent, Idx}};
		NodeId Result = NoNode;
		while(!Pending.empty()) {
			Frame &Cur = Pending.back();
			if(!Cur.HasEntered) {
				Cur.HasEntered = true;
				Cur.Id = Cur.Src->Existing;
				// 移す既存のノードの元の親からの切離
				if(Cur.Id != NoNode && Nodes[Cur.Id].Parent != NoNode) {
					if(ShouldMarkBinding) MarkBindingChange(Cur.Id);
					Detach(Cur.Id);
				}
				if(Cur.Id == NoNode) {
					Cur.Children = &Cur.Src->Children;
					const bool ShouldCopyChildren = Cur.Children->IsEmpty() && Cur.Src->Src != NoNode && !Nodes[Cur.Src->Src].Children.empty();
					if(ShouldCopyChildren) {
						const NodeBuffer<NodeId> &Originals = Nodes[Cur.Src->Src].Children;
						GeneratedChildren &Copied = Copies.emplace_back();
						Copied.Reserve(Originals.size());
						for(const NodeId Child : Originals) Copied.Add(CopyOf(Child));
						Cur.Children = &Copied;
					}
					SyntaxNode Added(&Nodes.get_allocator().Storage->Ranges);
					const FormPart &Part = GetDefFor(*Cur.Src);
					Added.Kind = {Part.Def};
					// 子の境界は，コピーした子の並びと同じ時点の物とする
					Added.Facts = ShouldCopyChildren ? Nodes[Cur.Src->Src].Facts : Cur.Src->Facts;
					Added.Facts.BlankKey = Part.BlankKey;
					Added.Facts.SetForms(Part.Forms);
					Added.Facts.Meanings |= Part.Meanings;
					Added.Facts.TokenDef = Part.TokenDef;
					if(!Part.FixedLexeme.empty()) Added.Facts.NumericLiteral = Part.NumericLiteral;
					// 原文のコピーは元の事実を保ち，新しく作るノードは置く位置の親から引き継ぐ
					if(Cur.Src->Src == NoNode && Cur.Parent != NoNode) {
						Added.Facts.HasFalseName = Nodes[Cur.Parent].Facts.HasFalseName;
						Added.Facts.HasTrueName = Nodes[Cur.Parent].Facts.HasTrueName;
					}
					if(Cur.Children->IsEmpty()) {
						Added.Lexeme = !Cur.Src->Lexeme.empty() ?
						std::string_view(Cur.Src->Lexeme) :
						Cur.Src->Src != NoNode ? std::string_view(Nodes[Cur.Src->Src].Lexeme) : std::string_view(Cur.Src->Kind);
						// 別々の宣言のコピーの和は計画の下限に含まれない為，木を組む途中でも出力の大きさの上限と照合する（整形仕様 10.1）
						if(Cur.Src->Src != NoNode) CopiedBytes += static_cast<uint32_t>(Added.Lexeme.size());
						if(CopiedBytes > MaxInputBytes) throw FormatLimitExceeded("output exceeds size limit");
					}
					Cur.Id = AddNode(std::move(Added));
					Nodes[Cur.Id].Children.reserve(Cur.Children->GetSize());
				}
			}
			if(Cur.Src->Existing == NoNode && Cur.NextChild < Cur.Children->GetSize()) {
				const uint32_t Child = Cur.NextChild++;
				Pending.push_back({&(*Cur.Children)[Child], Cur.Id, Child});
				continue;
			}
			if(Cur.Src->Existing == NoNode && Nodes[Cur.Id].Lexeme.empty() && Nodes[Cur.Id].Children.size() == 1) {
				Nodes[Cur.Id].Facts.Meanings = Nodes[Nodes[Cur.Id].Children.front()].Facts.Meanings;
			}
			// 親との接続と生成元の判定
			if(Cur.Src->Existing != NoNode) Touch(Cur.Id);
			InvalidateBindingLocation(Cur.Id);
			Nodes[Cur.Id].Parent = Cur.Parent;
			InheritBindingScopeHolder(Cur.Id);
			Nodes[Cur.Id].Idx = Cur.Idx;
			Nodes[Cur.Id].Fields = Cur.Src->Fields;
			// 原文のノードを移さずコピーせずに作ったノードで，子も全て其の様な物なら加えた部分木
			if(Cur.Src->Existing == NoNode) {
				const bool IsInserted = Cur.Src->Src == NoNode && std::ranges::all_of(
					Nodes[Cur.Id].Children,
					[this](const NodeId Child) -> bool {
						// 加えた部分木の子かの返戻
						return IsInsertedNode(Child);
					}
				);
				if(IsInserted || !InsertedNodes.empty()) {
					InsertedNodes.resize(Nodes.size(), false);
					InsertedNodes[Cur.Id] = IsInserted;
				}
			}
			const NodeId Node = Cur.Id;
			Pending.pop_back();
			if(Pending.empty()) Result = Node;
			else {
				const NodeId Host = Pending.back().Id;
				Nodes[Host].Children.push_back(Node);
				if(Nodes[Node].Facts.Has(ConstraintKind::ContainsError)) Nodes[Host].Facts.Add(ConstraintKind::ContainsError);
				UpdateNamedChildCount(Host, false, IsNamed(Node));
			}
		}
		// 組立中の部分木を子毎に再走査せず，完成した範囲で束縛の失効を１度判定する
		if(ShouldMarkBinding) MarkBindingChange(Result);
		// 加えた部分木の根の返戻
		return Result;
	}

	/**
	 * 無名の空文も含む内容子数の取得関数
	 * 子数 C に対し O(C)
	 * @param Id 親ノード
	 * @return 名前付の子と独立した空文の子の数
	 */
	uint32_t SyntaxModel::GetContentChildCount(const NodeId Id) const {
		// 文として意味を持つトークンも含む内容子数の取得
		uint32_t Count = 0;
		for(const NodeId Child : GetChildrenOf(Id)) Count += IsNamed(Child) || Is(Child, Role::EmptyStmt);
		// 内容子数の返戻
		return Count;
	}

	/**
	 * 無名の空文も含む最初の内容子の取得関数
	 * 参照する子数 C に対し O(C)
	 * @param Id 親ノード
	 * @return 最初の内容子（無ければ無）
	 */
	NodeId SyntaxModel::GetFirstContentChild(const NodeId Id) const {
		// 最初の名前付の子又は独立した空文の返戻
		for(const NodeId Child : GetChildrenOf(Id)) if(IsNamed(Child) || Is(Child, Role::EmptyStmt)) return Child;
		// 内容子の無い事の返戻
		return NoNode;
	}

	/**
	 * 無名の空文も含む最後の内容子の取得関数
	 * 参照する子数 C に対し O(C)
	 * @param Id 親ノード
	 * @return 最後の内容子（無ければ無）
	 */
	NodeId SyntaxModel::GetLastContentChild(const NodeId Id) const {
		// 末尾側の内容子の探索
		// 後ろから名前付の子又は独立した空文を探す
		const std::span<const NodeId> Children = GetChildrenOf(Id);
		for(std::span<const NodeId>::reverse_iterator Child = Children.rbegin(); Child != Children.rend(); ++Child) {
			// 最後の内容子の返戻
			if(IsNamed(*Child) || Is(*Child, Role::EmptyStmt)) return *Child;
		}
		// 内容子の無い事の返戻
		return NoNode;
	}

	/**
	 * 名前付の子の数の取得関数
	 * 通常側の再照会は O(1)，初回は子数 C と新しい記録の追加量 A に対し O(C + A)，基準側は O(C)
	 * @param Id ノードの識別子
	 * @return 名前付の子の数
	 * @throws std::bad_alloc 子数の記録を確保出来ない場合
	 * @throws std::length_error 子数の記録の要素数上限を超える場合
	 */
	uint32_t SyntaxModel::GetNamedChildCount(const NodeId Id) const {
		// 名前付の子数の取得
		#if !defined(ShaveFormatRefFacts)
		// 同じ構造で共有する子数の返戻
		if(Id < NamedChildCounts.size() && NamedChildCounts[Id] != std::numeric_limits<uint32_t>::max()) return NamedChildCounts[Id];
		#endif
		// 無又は未存在のノードは空の子列として扱う
		const std::span<const NodeId> Children = GetChildrenOf(Id);
		#if !defined(ShaveFormatRefFacts)
		// 未存在のノードの子数の返戻
		if(Id >= GetNodeCount()) return 0;
		if(NamedChildCounts.size() <= Id) NamedChildCounts.resize(static_cast<size_t>(Id) + 1, std::numeric_limits<uint32_t>::max());
		#endif
		// 初回又は独立した基準側だけでの計数
		const uint32_t Count = static_cast<uint32_t>(
			std::count_if(
				Children.begin(),
				Children.end(),
				[this](const NodeId Child) -> bool {
					// 名前付の子かの返戻
					return IsNamed(Child);
				}
			)
		);
		#if !defined(ShaveFormatRefFacts)
		NamedChildCounts[Id] = Count;
		#endif
		// 名前付の子数の返戻
		return Count;
	}

	/**
	 * 名前付の子の取得関数
	 * 子の数 C に対し O(C)
	 * @param Id ノードの識別子
	 * @param Idx 名前付の子の中の位置
	 * @return 名前付の子（位置が範囲の外なら無）
	 */
	NodeId SyntaxModel::GetNamedChild(const NodeId Id, const uint32_t Idx) const {
		// 名前付の子の取得
		uint32_t Seen = 0;
		for(const NodeId Child : GetChildrenOf(Id)) {
			if(!IsNamed(Child)) continue;
			// 位置の名前付の子の返戻
			if(Seen == Idx) return Child;
			++Seen;
		}
		// 範囲の外の返戻
		return NoNode;
	}

	/**
	 * 最後の名前付の子の取得関数
	 * 探索する子又は兄弟の数 C に対し O(C)
	 * @param Id ノードの識別子
	 * @return 最後の名前付の子（無ければ無）
	 */
	NodeId SyntaxModel::GetLastNamedChild(const NodeId Id) const {
		// 最後の名前付の子の取得
		const std::span<const NodeId> Children = GetChildrenOf(Id);
		for(std::span<const NodeId>::reverse_iterator Child = Children.rbegin(); Child != Children.rend(); ++Child) {
			// 最後の名前付の子の返戻
			if(IsNamed(*Child)) return *Child;
		}
		// 名前付の子の無い事の返戻
		return NoNode;
	}

	/**
	 * 投影又は生成で確定した語の意味の判定関数
	 * @param Id 対象のノード
	 * @param Meaning 確認する意味
	 * @return 対象が意味を持つ場合は真
	 */
	bool SyntaxModel::IsWord(const NodeId Id, const Word Meaning) const {
		// 対象が無い場合の偽の返戻
		if(Id >= GetNodeCount()) return false;
		const WordSet &Meanings = Nodes[Id].Facts.Meanings;
		// 入力又は生成形式で確認した意味の返戻
		return Meanings.test(static_cast<size_t>(Meaning));
	}

	/**
	 * 先頭名と修飾から供給元の完全名を求める取得関数
	 * 独自定義に隠された名前とインポート以外の供給元は完全名を持たない
	 * 束縛が無いか不確定な先頭名は，見える範囲で全名前を取り込むインポートの供給元と繋いだ名前が語の表に在る場合だけ其の名前とする
	 * 束縛の取得費用 Q，見える範囲の数 H，語の表の要素数 K，名前長 L と初めて照会する範囲に直に属するノード数 R に対し期待値 O(Q + H×K×L + R)
	 * @param Head 呼出先又は型の先頭名
	 * @param Member 先頭名の後の修飾
	 * @param IsGlobal 根の名前空間から解決するか
	 * @param Meaning 全名前を取り込むインポートと照合する完全名の語（照合しない場合は無）
	 * @return 束縛と供給元の完全名
	 * @throws std::bad_alloc 範囲の事実，名前又は作業列を確保出来ない場合
	 * @throws std::length_error 名前又は作業列の上限を超える場合
	 * @throws std::out_of_range ノード又は事実のキーが範囲外の場合
	 */
	BindingSourceName SyntaxModel::GetBindingSourceName(
		const NodeId Head,
		const std::string_view Member,
		const bool IsGlobal,
		const std::optional<Word> Meaning
	) const {
		BindingSourceName Result{GetBindingFact(Head, Member, IsGlobal), std::string()};
		const BindingFact &Fact = Result.Fact;
		// 独自定義に隠された名前の返戻
		if(Fact.HasCustomDefinition) return Result;
		if(Fact.Source) {
			// 別名の無いモジュールの導入は先頭名其の物を供給元の名前とする
			if(!Fact.Source->Target.empty()) {
				Result.Name = (Fact.Source->IsModuleImport ? GetText(Head) : Fact.Source->Target) + std::string(Member);
			}
			// インポート元の完全名又はインポートを供給元としない名前の返戻
			return Result;
		}
		// 確定した束縛を持つ名前又は照合する語の無い照会の返戻
		if(Fact.Decl != NoNode && !Fact.IsUncertain || !Meaning) return Result;
		const std::vector<std::string_view> &Names = GetRules().Words[static_cast<size_t>(*Meaning)];
		const std::string Tail = "." + GetText(Head) + std::string(Member);
		std::vector<NodeId> Pending;
		for(
			NodeId Scope = IsGlobal ? Root : GetBindingScope(Head);
			Scope != NoNode && !Names.empty();
			Scope = Scope == Root ? NoNode : GetBindingScope(GetParentOf(Scope))
		) {
			const BindingScope &Defs = GetBindingScopeFacts(Scope);
			if(!Defs.WildcardSources) {
				// 範囲に直に属するノードだけを辿り，全名前を取り込むインポートの供給元を範囲毎に１度だけ集める
				std::unordered_set<std::string> &Sources = Defs.WildcardSources.emplace();
				const std::span<const NodeId> Top = GetChildrenOf(Scope);
				Pending.assign(Top.begin(), Top.end());
				while(!Pending.empty()) {
					const NodeId Node = Pending.back();
					Pending.pop_back();
					if(GetBindingScope(Node) != Scope) continue;
					if(!Is(Node, Role::ImportWildcard)) {
						const std::span<const NodeId> Children = GetChildrenOf(Node);
						Pending.insert(Pending.end(), Children.begin(), Children.end());
					} else if(const NodeId Src = GetPrevNamedSibling(Node); Src != NoNode) Sources.insert(GetText(Src));
				}
			}
			for(const std::string_view Name : Names) {
				if(Name.size() <= Tail.size() || !Name.ends_with(Tail)) continue;
				if(Defs.WildcardSources->contains(std::string(Name.substr(0, Name.size() - Tail.size())))) {
					Result.Name = Name;
					// 供給元のモジュール名と先頭名・修飾を繋いだ語の表の完全名の返戻
					return Result;
				}
			}
		}
		// 供給元を確定出来ない名前の返戻
		return Result;
	}

	/**
	 * 識別子の NFKC 比較名の生成関数
	 * 互換分解，結合クラス順の安定整列，正準合成を固定した Unicode の表から求める
	 * ハングルは表を展開せず，Unicode が定める算術的な分解・合成を使う
	 * 展開後のコードポイント数 M に対し O(M log M)，作業域 O(M)
	 * @param Name 非 ASCII を含む識別子
	 * @return 正規化した比較名（不正な UTF-8 は入力名）
	 * @throws std::bad_alloc 正規化の作業域を確保出来ない場合
	 * @throws std::length_error 名前又は作業列の上限を超える場合
	 */
	std::string SyntaxModel::NormalizeIdentifierNfkc(const std::string_view Name) const {
		// 結合クラス付のコードポイントの準備
		// 整列と合成に使うコードポイント
		struct ClassifiedPoint {
			char32_t Point; // 展開したコードポイント
			uint8_t Class; // 正準結合クラス
			size_t Order; // 同じ結合クラスの原順序
		};
		std::vector<ClassifiedPoint> Expanded;
		const auto Append = [&Expanded](const char32_t Point) -> void {
			// 結合クラスの照会と展開列への追加
			const decltype(UnicodeNormalization::CombiningClasses)::const_iterator Found = std::ranges::lower_bound(
				UnicodeNormalization::CombiningClasses,
				static_cast<uint32_t>(Point),
				{},
				[](const uint32_t Entry) -> uint32_t {
					// 結合クラスのキーの返戻
					return Entry >> 8; // 下位８ビットの結合クラスを除く
				}
			);
			const uint8_t Class =
			Found != UnicodeNormalization::CombiningClasses.end() && *Found >> 8 == Point ? static_cast<uint8_t>(*Found) : 0; // 下位８ビットは結合クラス
			Expanded.push_back({Point, Class, Expanded.size()});
			// 終了
			return;
		};
		for(size_t Pos = 0; Pos < Name.size();) {
			char32_t Point = 0;
			// デコード出来ない場合の元の名前の返戻
			if(!TextEdit::IsUtf8Decoded(Name, Pos, Point)) return std::string(Name);
			if(Point > 0XABFF && Point < 0XD7A4) { // Unicode のハングル音節の範囲
				const char32_t Syllable = Point - 0XAC00; // ハングル音節の先頭コードポイント
				Append(Syllable / 588 + 0X1100); // 初声毎の２１母音と２８終声の５８８通り
				Append(Syllable % 588 / 28 + 0X1161); // 母音毎の終声数は２８
				if(const char32_t Tail = Syllable % 28; Tail) Append(Tail + 0X11A7); // 終声０は終声無，U+11A7 は最初の終声の直前
				continue;
			}
			const decltype(UnicodeNormalization::Decompositions)::const_iterator Found = std::ranges::lower_bound(
				UnicodeNormalization::Decompositions,
				static_cast<uint64_t>(Point),
				{},
				[](const uint64_t Entry) -> uint64_t {
					// 互換分解のキーの返戻
					return Entry >> 32;
				}
			);
			if(Found == UnicodeNormalization::Decompositions.end() || *Found >> 32 != Point) Append(Point);
			else {
				const size_t Begin = static_cast<size_t>(*Found >> 8 & 0XFFFFFF), Count = static_cast<size_t>(*Found & 0XFF); // 下位８ビットは長さ，其の上の２４ビットは開始添字
				for(size_t Idx = Begin; Idx < Begin + Count; ++Idx) Append(UnicodeNormalization::Points[Idx]);
			}
		}
		// 結合文字の長い列でも挿入整列の２乗走査を行わない
		for(size_t Begin = 0; Begin < Expanded.size();) {
			if(!Expanded[Begin].Class) ++Begin;
			size_t End = Begin;
			while(End < Expanded.size() && Expanded[End].Class) ++End;
			std::sort(
				Expanded.begin() + Begin,
				Expanded.begin() + End,
				[](const ClassifiedPoint &Left, const ClassifiedPoint &Right) -> bool {
					// 正準結合クラスの昇順かの返戻
					return std::tie(Left.Class, Left.Order) < std::tie(Right.Class, Right.Order);
				}
			);
			Begin = End;
		}
		size_t Starter = 0, Written = 0;
		bool HasStarter = false;
		uint8_t PreviousClass = 0;
		for(const ClassifiedPoint Current : Expanded) {
			char32_t Composite = 0;
			if(HasStarter && (!PreviousClass || PreviousClass < Current.Class)) {
				if(
					const char32_t First = Expanded[Starter].Point, Second = Current.Point;
					First > 0X10FF && First < 0X1113 && Second > 0X1160 && Second < 0X1176 // ハングルの初声と母音の範囲
				) Composite = 588 * (First - 0X1100) + 28 * (Second - 0X1161) + 0XAC00; // 初声と母音からハングル音節への対応
				else if(First > 0XABFF && First < 0XD7A4 && !((First - 0XAC00) % 28) && Second > 0X11A7 && Second < 0X11C3) { // 終声の無い音節と終声の範囲
					Composite = First + Second - 0X11A7; // ハングル終声の先頭に合わせる補正
				} else {
					const uint64_t Key = static_cast<uint64_t>(First) << 21 | static_cast<uint64_t>(Second); // コードポイント毎に２１ビットを割り当てる
					const decltype(UnicodeNormalization::Compositions)::const_iterator Found = std::ranges::lower_bound(
						UnicodeNormalization::Compositions,
						Key,
						{},
						[](const uint64_t Entry) -> uint64_t {
							// 正準合成のキーの返戻
							return Entry >> 21; // 下位２１ビットの合成結果を除く
						}
					);
					if(Found != UnicodeNormalization::Compositions.end() && *Found >> 21 == Key) { // 下位２１ビットは合成結果
						Composite = static_cast<char32_t>(*Found & 0X1FFFFF); // 合成結果の２１ビットの抽出
					}
				}
			}
			if(Composite) Expanded[Starter].Point = Composite;
			else {
				if(!Current.Class) {
					Starter = Written;
					HasStarter = true;
				}
				Expanded[Written++] = Current;
				PreviousClass = Current.Class;
			}
		}
		std::string Result;
		for(size_t Idx = 0; Idx < Written; ++Idx) TextEdit::EncodeUtf8(Expanded[Idx].Point, Result);
		// 比較用の正規化名の返戻
		return Result;
	}

	/**
	 * 比較用の名前の基数木の探索関数
	 * 辺の最初の字で兄弟から子を選び，辺の字を順に照合する
	 * 名前のバイト数 B に対し O(B)（兄弟の走査は節毎に字の種類の数 256 以下）
	 * @param Name 探す名前
	 * @return 綴りの一致が止まった位置（木が無ければ根の位置）
	 */
	SyntaxModel::CmpNameStop SyntaxModel::LocateCmpName(const std::string_view Name) const {
		// 根からの辺の照合
		CmpNameStop Stop;
		while(!CmpNameTree.empty() && Stop.Pos < Name.size()) {
			Stop.Prev = 0;
			Stop.Child = CmpNameTree[Stop.Parent].First;
			while(Stop.Child && CmpNames[CmpNameTree[Stop.Child].Name - 1][CmpNameTree[Stop.Child].Start] != Name[Stop.Pos]) {
				Stop.Prev = Stop.Child;
				Stop.Child = CmpNameTree[Stop.Child].Next;
			}
			// 続く字の辺が無い位置の返戻
			if(!Stop.Child) return Stop;
			const CmpNameNode &Edge = CmpNameTree[Stop.Child];
			const std::string_view Label = std::string_view(CmpNames[Edge.Name - 1]).substr(Edge.Start, Edge.End - Edge.Start);
			Stop.Matched = 1;
			while(
				Stop.Matched < Label.size() && Stop.Pos + Stop.Matched < Name.size() && Label[Stop.Matched] == Name[Stop.Pos + Stop.Matched]
			) ++Stop.Matched;
			// 辺の途中で止まった位置の返戻
			if(Stop.Matched < Label.size()) return Stop;
			Stop.Pos += Stop.Matched;
			Stop.Parent = Stop.Child;
			Stop.Child = Stop.Matched = 0;
		}
		Stop.Prev = Stop.Child = 0;
		// 綴りの全てを一致させた節の返戻
		return Stop;
	}

	/**
	 * 登録済の比較用の名前番号の取得関数
	 * 名前のバイト数 B に対し O(B)
	 * @param Name 探す名前
	 * @return 同じ綴りの名前番号（未登録なら０）
	 */
	uint32_t SyntaxModel::FindCmpName(const std::string_view Name) const {
		const CmpNameStop Stop = LocateCmpName(Name);
		// 綴りの全てが節で終わる名前の番号の返戻
		return !CmpNameTree.empty() && !Stop.Child && Stop.Pos == Name.size() ? CmpNameTree[Stop.Parent].Terminal : 0;
	}

	/**
	 * 比較用の名前番号の共有関数
	 * 名前のバイト数 B と正規化後のコードポイント数 M に対し O(B + M log M)
	 * @param Name 投影又はトークン編集で確定した名前
	 * @param IsIdentifier 識別子の読取規則を適用する名前か
	 * @return 同じ綴りに共通の番号（空なら０）
	 * @throws FormatLimitExceeded 名前番号を使い切った場合
	 * @throws std::bad_alloc 名前表のメモリーを確保出来ない場合
	 * @throws std::length_error 名前表の要素数上限を超える場合
	 */
	uint32_t SyntaxModel::InternCmpName(std::string Name, const bool IsIdentifier) {
		// 空の名前の返戻
		if(Name.empty()) return 0;
		if(
			IsIdentifier && GetRules().ShouldNormalizeIdentifierNfkc && std::ranges::any_of(
				Name,
				[](const unsigned char Byte) -> bool {
					// 非 ASCII のコードポイントを含む事の返戻
					return Byte > 0X7F; // ASCII の上限は U+007F
				}
			)
		) Name = NormalizeIdentifierNfkc(Name);
		// 綴りの一致が止まった位置
		const CmpNameStop Stop = LocateCmpName(Name);
		const uint32_t Depth = Stop.Pos + Stop.Matched;
		if(!CmpNameTree.empty() && !Stop.Child && Depth == Name.size() && CmpNameTree[Stop.Parent].Terminal) {
			// 登録済の名前番号の返戻
			return CmpNameTree[Stop.Parent].Terminal;
		}
		if(
			CmpNames.size() == std::numeric_limits<uint32_t>::max() || CmpNameTree.size() > std::numeric_limits<uint32_t>::max() - 3 ||
			Name.size() > std::numeric_limits<uint32_t>::max()
		) throw FormatLimitExceeded("comparison names exhausted");
		// 名前表への登録
		if(CmpNameTree.empty()) CmpNameTree.emplace_back();
		CmpNames.push_back(std::move(Name));
		const uint32_t Idx = static_cast<uint32_t>(CmpNames.size()), Size = static_cast<uint32_t>(CmpNames.back().size());
		uint32_t Owner = Stop.Parent;
		// 辺の途中で止まった場合は，一致した字迄の節を挟む
		if(Stop.Child) {
			Owner = static_cast<uint32_t>(CmpNameTree.size());
			const CmpNameNode Split = CmpNameTree[Stop.Child];
			CmpNameTree.push_back({Split.Name, Split.Start, Split.Start + Stop.Matched, Stop.Child, Split.Next, 0});
			CmpNameTree[Stop.Child].Start += Stop.Matched;
			CmpNameTree[Stop.Child].Next = 0;
			if(Stop.Prev) CmpNameTree[Stop.Prev].Next = Owner;
			else CmpNameTree[Stop.Parent].First = Owner;
		}
		// 綴りの終わる節への名前番号の記録
		if(Depth == Size) CmpNameTree[Owner].Terminal = Idx;
		else {
			CmpNameTree.push_back({Idx, Depth, Size, 0, CmpNameTree[Owner].First, Idx});
			CmpNameTree[Owner].First = static_cast<uint32_t>(CmpNameTree.size() - 1);
		}
		// 新しい名前番号の返戻
		return Idx;
	}

	/**
	 * 親の子の並びへの接続関数
	 * 親の子の並びの指定位置へノードを加え，隣接を記録した親ではノードの前の境界も記録する
	 * 末尾へ加えるノードは，親の末尾の間隙の境界を其の儘前の境界とする
	 * 挿入位置以後の兄弟数 S と境界数 B に対し O(S + B)
	 * @param Id 接続するノード（親を持たない物）
	 * @param Parent 親
	 * @param Idx 親の子の並びの中の位置
	 * @param Boundary 新しい境界の種類
	 * @param RecordedBoundary 元のノードの前から移す境界（有ればテキストと由来も保持する）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	void SyntaxModel::Attach(
		const NodeId Id,
		const NodeId Parent,
		const uint32_t Idx,
		const BoundaryKind Boundary,
		const std::optional<SemanticBoundary> &RecordedBoundary
	) {
		// 親子の接続の更新
		MarkOrderChange(Parent, Idx);
		Touch(Id);
		Touch(Parent);
		InvalidateBindingLocation(Id);
		Nodes[Id].Parent = Parent;
		InheritBindingScopeHolder(Id);
		NodeBuffer<NodeId> &Siblings = Nodes[Parent].Children;
		Siblings.insert(Siblings.begin() + Idx, Id);
		UpdateNamedChildCount(Parent, false, IsNamed(Id));
		// ノードと後の兄弟の位置と境界の番号の振直
		for(uint32_t Pos = Idx; Pos < Siblings.size(); ++Pos) Nodes[Siblings[Pos]].Idx = Pos;
		// 境界を記録した親か移す境界を持つ子だけが境界の並びを持つ
		if(
			const bool IsRecorded = !Nodes[Parent].Facts.GetExtra().Boundaries.GetView().empty();
			IsRecorded || RecordedBoundary && Idx
		) {
			std::pmr::vector<SemanticBoundary> &Boundaries = Nodes[Parent].Facts.EditExtra().Boundaries.Edit();
			// 末尾へ加えた子が親の末尾の間隙を前の境界として受け継ぐ場合の終了
			if(Idx + 1 == Siblings.size() && !Boundaries.empty() && Boundaries.back().Before == Idx) return;
			for(SemanticBoundary &Recorded : Boundaries) if(Recorded.Before >= Idx) ++Recorded.Before;
			if(Idx) {
				const std::pmr::vector<SemanticBoundary>::iterator At = std::lower_bound(
					Boundaries.begin(),
					Boundaries.end(),
					Idx,
					[](const SemanticBoundary &Recorded, const uint32_t Wanted) -> bool {
						// 子の番号の大小の返戻
						return Recorded.Before < Wanted;
					}
				);
				SemanticBoundary Inserted = RecordedBoundary.value_or(SemanticBoundary{Idx, Boundary});
				Inserted.Before = Idx;
				Boundaries.insert(At, std::move(Inserted));
			}
		}
		// 終了
		return;
	}

	/**
	 * 識別子を保ったノードの組直関数（整形仕様 4.2）
	 * 対象のノードの種別と子を生成ノードの定義へ替え，既存ノードを新しい位置へ接続する
	 * 残さない子のアンカーは指定した移譲先へ移す
	 * 束縛の変更記録の総費用を Q とする
	 * 生成・除去部品数 G，トークン・境界のコピー量 B と既存ノードの切離費用 D に対し O(G + B + D + Q)
	 * @param Step 組直の操作
	 * @param HasDetachedChildren 計画全体で移す既存の子を切離済か
	 * @param Trace アンカーの移譲の記録の追加先
	 * @throws FormatLimitExceeded 文法が其の種別を持たない場合
	 * @throws std::bad_alloc 生成ノード・作業列・変更範囲又はアンカーのメモリーを確保出来ない場合
	 * @throws std::length_error 生成ノード・作業列又はアンカーの要素数上限を超える場合
	 * @throws std::out_of_range 組み直すノードがノード表に無い場合
	 */
	void SyntaxModel::ReshapeNode(const RewriteStep &Step, const bool HasDetachedChildren, RewriteTrace &Trace) {
		// 識別子を保ったノードの組直
		Touch(Step.Target);
		// 一括組立の計画が既に切り離した子は再走査しない
		if(!HasDetachedChildren) {
			// 移す既存のノード
			std::vector<NodeId> &Reused = RewriteReused;
			Reused.clear();
			std::vector<const GeneratedNode *> &Pending = RewritePending;
			Pending.clear();
			Pending.push_back(&Step.GetInserted());
			while(!Pending.empty()) {
				const GeneratedNode *const Generated = Pending.back();
				Pending.pop_back();
				if(Generated->Existing != NoNode) Reused.push_back(Generated->Existing);
				for(const GeneratedNode &Child : Generated->Children) Pending.push_back(&Child);
			}
			DetachBatch(Reused);
			Reused.clear();
		}
		// 残さない子の部分木の除去とアンカーの移譲
		for(std::vector<NodeId> Stack(Nodes.at(Step.Target).Children.begin(), Nodes.at(Step.Target).Children.end()); !Stack.empty();) {
			const NodeId Removed = Stack.back();
			Stack.pop_back();
			Touch(Removed);
			KeptAfter[Removed] = GetKeptFrom(Removed + 1);
			Trace.Transfers.push_back(Step.Transfer);
			Trace.Transfers.back().From = Removed;
			Stack.insert(Stack.end(), Nodes[Removed].Children.begin(), Nodes[Removed].Children.end());
		}
		// 対象の種別と子の組直
		SyntaxNode &Node = Nodes[Step.Target];
		const FormPart &Part = GetDefFor(Step.GetInserted());
		UpdateNamedChildCount(Node.Parent, Node.Kind.IsNamed(), Part.Def->IsNamed);
		Node.Kind = {Part.Def};
		// テキストも種別のテキストも指定しない葉の組直は識別子と共に元のテキストを保つ
		if(!Step.GetInserted().Children.IsEmpty()) Node.Lexeme.clear();
		else if(!Step.GetInserted().Lexeme.empty()) Node.Lexeme = Step.GetInserted().Lexeme;
		else if(Step.GetInserted().Src != NoNode) Node.Lexeme = Nodes[Step.GetInserted().Src].Lexeme;
		else if(!Step.GetInserted().Kind.empty()) Node.Lexeme = Step.GetInserted().Kind;
		// テキストの位置に依る事実は同じ位置に留まる組替の前後で保つ
		const bool HasFalseName = Node.Facts.HasFalseName, HasTrueName = Node.Facts.HasTrueName;
		Node.Facts = Step.GetInserted().Facts;
		Node.Facts.Spelling.reset();
		Node.Facts.BlankKey = Part.BlankKey;
		Node.Facts.SetForms(Part.Forms);
		Node.Facts.Meanings |= Part.Meanings;
		Node.Facts.TokenDef = Part.TokenDef;
		if(!Part.FixedLexeme.empty()) Node.Facts.NumericLiteral = Part.NumericLiteral;
		Node.Facts.HasFalseName = HasFalseName;
		Node.Facts.HasTrueName = HasTrueName;
		InvalidateBindingLocation(Step.Target);
		MarkOrderChange(Step.Target, 0);
		Node.Children.clear();
		if(Step.Target < NamedChildCounts.size()) NamedChildCounts[Step.Target] = 0;
		for(uint32_t Child = 0; Child < Step.GetInserted().Children.GetSize(); ++Child) {
			const NodeId ChildIdentifier = AddGenerated(Step.GetInserted().Children[Child], Step.Target, Child);
			Nodes[Step.Target].Children.push_back(ChildIdentifier);
			if(Nodes[ChildIdentifier].Facts.Has(ConstraintKind::ContainsError)) Node.Facts.Add(ConstraintKind::ContainsError);
			UpdateNamedChildCount(Step.Target, false, IsNamed(ChildIdentifier));
		}
		if(Node.Lexeme.empty() && Node.Children.size() == 1) Node.Facts.Meanings = Nodes[Node.Children.front()].Facts.Meanings;
		// 終了
		return;
	}

	/**
	 * ラッパーの除去関数（整形仕様 4.2）
	 * 名前付の子が１つなら其れを選び，其の他は子が３つの時に中央の子を中身とする
	 * 中身をラッパーの親の同じ位置・フィールドへ移し，ラッパーと其の他の子を除く
	 * ラッパーが呼出なら，確定した呼出効果を残る中身へ移す（`die()` と `die` は同じ呼出である）
	 * ラッパーの先行・内部のアンカーと，中身の前のトークンの先行・内部のアンカーは中身の前へ移す
	 * 中身の前のトークンの末尾のアンカー（開括弧の行末の物）は，中身の最初のトークンの後へ移す（整形仕様 8.2）
	 * ラッパーの末尾のアンカーと，中身の後のトークンのアンカーは中身の後へ移す
	 * 中身の後の閉括弧の，独立したコメントの先行のアンカーは，原文で後に続く残るノードの前へ移す（行幅に依り再び置く本体の閉波括弧の物は，本体の終わりとして中身の後に保つ，整形仕様 8.2）
	 * ラッパーの子の数 C，中身の最初のトークンへの深さ D，後に残る最初のノード迄に辿る番号の数 R と束縛の変更記録の総費用 Q に対し O(C + D + R + Q)
	 * @param Id ラッパーのノード
	 * @param Trace アンカーの移譲の記録の追加先
	 * @param ShouldMarkBinding 中身の移動が束縛に作用するか（値を包む括弧だけなら偽）
	 * @throws FormatLimitExceeded ラッパーが中身を１つに決めれない場合
	 * @throws std::bad_alloc 変更範囲・変更ノード又はアンカーのメモリーを確保出来ない場合
	 * @throws std::length_error 変更ノード・アンカー又は構文分類の作業列の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードの識別子がノード表に無い場合
	 */
	void SyntaxModel::UnwrapNode(const NodeId Id, RewriteTrace &Trace, const bool ShouldMarkBinding) {
		// ラッパーの除去
		if(ShouldMarkBinding) MarkBindingChange(Id);
		MarkOrderChange(Nodes[Id].Parent, Nodes[Id].Idx);
		Touch(Id);
		Touch(Nodes[Id].Parent);
		// 唯一の名前付の子，又は３つの子の中央の子の選択
		NodeId Content = NoNode;
		uint32_t NamedCount = 0;
		const size_t TransferStart = Trace.Transfers.size();
		for(const NodeId Child : GetChildrenOf(Id)) {
			Trace.Transfers.push_back({Child, {}, {}, {}});
			if(!IsNamed(Child)) continue;
			if(!NamedCount) Content = Child;
			++NamedCount;
		}
		if(NamedCount != 1) Content = GetChildCount(Id) == 3 ? GetChild(Id, 1) : NoNode; // 開括弧・中身・閉括弧の３部品
		if(Content == NoNode) throw FormatLimitExceeded("an unwrapped node has no single content", FailureReason::FormatterDefect);
		// 開括弧の行末のアンカーの移る先（中身の最初のトークン）
		NodeId Lead = Content;
		while(!GetChildrenOf(Lead).empty()) Lead = GetChild(Lead, 0);
		const AnchorTarget Before{Content, false}, After{Content, true}, LeadEnd{Lead, true, false, true};
		Touch(Content);
		// 収集済の移譲記録を確定し，中身自身の記録だけを詰める
		size_t Kept = TransferStart;
		for(size_t Pos = TransferStart; Pos < Trace.Transfers.size(); ++Pos) {
			const NodeId Child = Trace.Transfers[Pos].From;
			if(Child == Content) continue;
			Touch(Child);
			KeptAfter[Child] = GetKeptFrom(Child + 1);
			const bool IsAhead = Nodes[Child].Idx < Nodes[Content].Idx;
			const AnchorTarget Boundary = IsTokenRole(Child, Role::ClosingBraceToken) ? After : GetBoundaryAfter(Child, After);
			Trace.Transfers[Kept++] =
			IsAhead ? AnchorTransfer{Child, Before, LeadEnd, Before} : AnchorTransfer{Child, Boundary, After, After, After, After};
		}
		Trace.Transfers.resize(Kept);
		Trace.Transfers.push_back({Id, Before, After, Before});
		// 中身に依るラッパーの置換
		InvalidateBindingLocation(Id);
		SyntaxNode &Wrapper = Nodes[Id], &Moved = Nodes[Content];
		Moved.Parent = Wrapper.Parent;
		InheritBindingScopeHolder(Content);
		Moved.Fields = Wrapper.Fields;
		Moved.Idx = Wrapper.Idx;
		Moved.Facts.CallEffects |= Wrapper.Facts.CallEffects;
		if(Wrapper.Parent == NoNode) Root = Content;
		else {
			Nodes[Wrapper.Parent].Children[Wrapper.Idx] = Content;
			UpdateNamedChildCount(Wrapper.Parent, Wrapper.Kind.IsNamed(), Moved.Kind.IsNamed());
		}
		// 除いたラッパーの親子の切離（後の操作がラッパーの中身の位置を正しく読む為）
		Wrapper.Parent = NoNode;
		Wrapper.Children.clear();
		if(Id < NamedChildCounts.size()) NamedChildCounts[Id] = 0;
		KeptAfter[Id] = GetKeptFrom(Id + 1);
		// 終了
		return;
	}

	/**
	 * 名前のテキストの初回走査関数
	 * テキストのバイト数 B に対し O(B)
	 * @param Spelling 投影又は編集で確定したテキスト
	 * @return 非 ASCII とエスケープの開始記号の有無
	 */
	NameSpelling SyntaxModel::ReadNameSpelling(const std::string_view Spelling) const {
		// 名前のテキストの初回走査
		NameSpelling Result;
		for(const unsigned char Char : Spelling) {
			Result.HasNonAscii |= Char > 0X7F; // ASCII の上限は U+007F
			Result.HasEscape |= Char == '\\';
		}
		// 名前のテキストの事実の返戻
		return Result;
	}

	/**
	 * 比較名を記録・照会するノードの共通判定関数
	 * 完全名は宣言・インポートの直接の名前だけを対象とし，修飾名の内側の接尾部分木は含めない
	 * 名前付インポートの子は直接子数 C に対し O(C)，其の他は O(1)
	 * @param Id 判定するノード
	 * @return 名前の役割又は比較名を必要とする直接のフィールドを持てば真
	 * @throws std::out_of_range 読むノードの番号が範囲外の場合
	 */
	bool SyntaxModel::IsComparisonName(const NodeId Id) const {
		// ノードが無い場合は名前でない事の返戻
		if(Id == NoNode) return false;
		// 名前の役割だけで完全名の対象と決まる場合の返戻
		if(
			Is(Id, Role::NameToken) || Is(Id, Role::ParamName) || Is(Id, Role::TypeName) || Is(Id, Role::NamespaceName) ||
			Is(Id, Role::BindingName)
		) return true;
		const bool IsLeaf = GetChildrenOf(Id).empty();
		// 葉の名前フィールドだけで決まる対象の返戻
		if(IsLeaf && HasField(Id, ChildRole::Name)) return true;
		// 無名の葉の場合の残る束縛の分類に依る判定結果の返戻
		if(IsLeaf && !IsNamed(Id)) return GetBindingSyntax(Id) == BindingSyntax::Name;
		const NodeId Parent = GetParentOf(Id);
		const bool IsWholeName = IsNamed(Id) && Is(Parent, Role::NamedImports) && GetFieldChild(Id, ChildRole::Name) == NoNode ||
		!IsLeaf && HasField(Id, ChildRole::Name) && (
			GetBindingSyntax(Parent) == BindingSyntax::ModuleDecl || IsAny(
				Parent,
				{
					Role::ClassLike,
					Role::Decl,
					Role::FieldDef,
					Role::FunctionDeclarator,
					Role::FunctionScope,
					Role::ImportDeclNode,
					Role::ImportItem,
					Role::ImportPathItem,
					Role::MethodDecl,
					Role::NamedParamKind,
					Role::NamespaceDef,
					Role::TypedDecl,
					Role::VarDeclarator
				}
			)
		);
		// 投影と名前の照会で共有する対象の返戻
		return IsWholeName || GetBindingSyntax(Id) == BindingSyntax::Name;
	}

	/**
	 * 投影済の識別子の比較用の名前番号の取得関数
	 * 期待値 O(1)，比較でテキストを読まない
	 * @param Id 識別子又は名前の位置に在るノード
	 * @return 同じモデルの同じ綴りに共通の番号
	 * @throws FormatLimitExceeded 比較用の名前が未投影の場合
	 * @throws std::out_of_range ノードがノード表に無い場合
	 */
	uint32_t SyntaxModel::GetCmpNameIdx(const NodeId Id) const {
		// 投影済の識別子の比較用の名前番号の取得
		const uint32_t Idx = GetNode(Id).Facts.NameIdx;
		if(!Idx) throw FormatLimitExceeded("an identifier comparison name was not projected", FailureReason::FormatterDefect);
		// 比較用の名前番号の返戻
		return Idx;
	}

	/**
	 * 比較用の名前の所有テキスト参照の取得関数
	 * 識別子・フィールド名・特殊変数の比較名は投影済の共有表から読む
	 * 期待値 O(1)
	 * @param Id 比較する名前のノード
	 * @return モデルが所有する名前への参照（モデルの名前表を書き換える迄有効）
	 * @throws FormatLimitExceeded 識別子の比較名が未投影の場合
	 * @throws std::out_of_range ノード又は名前番号が表に無い場合
	 */
	std::string_view SyntaxModel::GetCmpNameView(const NodeId Id) const {
		// 名前のインデックスの準備と照会
		const SyntaxNode &Node = GetNode(Id);
		if(!Node.Facts.NameIdx) {
			throw FormatLimitExceeded("an identifier comparison name was not projected", FailureReason::FormatterDefect);
		}
		// 既に正規化した名前の返戻
		return CmpNames.at(Node.Facts.NameIdx - 1);
	}

	/**
	 * 部分木の最初のトークンと字の取得関数
	 * 対象部分木のノード数 N に対し O(N)
	 * @param Id ノードの識別子
	 * @return 最初のトークンの葉と字（無ければノード無と零）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	LexicalEdge SyntaxModel::GetFirstEdge(const NodeId Id) const {
		// ノード表の範囲外の場合の空の端の返戻
		if(Id >= GetNodeCount()) return {};
		// 対象自身のトークンの端の返戻
		if(!GetLexemeOf(Id).empty()) return {Id, static_cast<unsigned char>(GetLexemeOf(Id).front())};
		// 空の葉の返戻
		if(GetChildrenOf(Id).empty()) return {};
		// 部分木の最初のトークンと字の取得
		// 作業列は呼出間で再使用し，此の呼出の分を末尾に積む
		std::vector<NodeId> &Stack = EdgeWork;
		const size_t Base = Stack.size();
		Stack.push_back(Id);
		while(Stack.size() > Base) {
			const NodeId Top = Stack.back();
			Stack.pop_back();
			if(Top >= GetNodeCount()) continue;
			if(!GetLexemeOf(Top).empty()) {
				Stack.resize(Base);
				// テキストを持つ最初のトークンの頭の字の返戻
				return {Top, static_cast<unsigned char>(GetLexemeOf(Top).front())};
			}
			Stack.insert(Stack.end(), GetChildrenOf(Top).rbegin(), GetChildrenOf(Top).rend());
		}
		// テキストが無い事の返戻
		return {};
	}

	/**
	 * 部分木の最後のトークンと字の取得関数
	 * 対象部分木のノード数 N に対し O(N)
	 * @param Id ノードの識別子
	 * @return 最後のトークンの葉と字（無ければノード無と零）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	LexicalEdge SyntaxModel::GetLastEdge(const NodeId Id) const {
		// ノード表の範囲外の場合の空の端の返戻
		if(Id >= Nodes.size()) return {};
		// 対象自身のトークンの端の返戻
		if(!Nodes[Id].Lexeme.empty()) return {Id, static_cast<unsigned char>(Nodes[Id].Lexeme.back())};
		// 空の葉の返戻
		if(Nodes[Id].Children.empty()) return {};
		// 部分木の最後のトークンと字の取得
		// 作業列は呼出間で再使用し，此の呼出の分を末尾に積む
		std::vector<NodeId> &Stack = EdgeWork;
		const size_t Base = Stack.size();
		Stack.push_back(Id);
		while(Stack.size() > Base) {
			const NodeId Top = Stack.back();
			Stack.pop_back();
			if(Top >= Nodes.size()) continue;
			if(!Nodes[Top].Lexeme.empty()) {
				Stack.resize(Base);
				// テキストを持つ最後のトークンの末尾の字の返戻
				return {Top, static_cast<unsigned char>(Nodes[Top].Lexeme.back())};
			}
			Stack.insert(Stack.end(), Nodes[Top].Children.begin(), Nodes[Top].Children.end());
		}
		// テキストが無い事の返戻
		return {};
	}

	/**
	 * ノードの取得関数
	 * ノード全体は種別・親・子の並びと兄弟の中の位置を公開する為，其の全てを登録する
	 * 償却 O(1)
	 * @param Id ノードの識別子
	 * @return ノード
	 * @throws std::out_of_range 識別子がノード表に無い場合
	 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
	 */
	const SyntaxNode &SyntaxModel::ParenView::GetNode(const NodeId Id) const {
		Record(Id, 0);
		Record(Id, 1);
		Record(Id, 2);
		Record(Model.GetParentOf(Id), 2);
		// モデルの読取の返戻
		return Model.GetNode(Id);
	}

	/**
	 * 役割を持つ子の取得関数
	 * 子の並びと，照合した各子のフィールドを登録する
	 * 子の数 C に対し償却 O(C + 1)
	 * @param Id ノードの識別子
	 * @param Role 子の役割
	 * @return 其の役割の子（無ければ無）
	 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
	 */
	NodeId SyntaxModel::ParenView::GetFieldChild(const NodeId Id, const ChildRole Role) const {
		// フィールドのビット
		if(const uint64_t Bit = Model.GetFieldBit(Role); Bit) for(const NodeId Child : GetChildrenOf(Id)) {
			Record(Child, 0);
			// 其のフィールドの子の返戻
			if(Model.GetNode(Child).Fields & Bit) return Child;
		}
		// 其のフィールドの子が無い事の返戻
		return NoNode;
	}

	/**
	 * 役割を持つ最初の名前付の子の取得関数
	 * 子の並びと，照合した各子の種別を登録する
	 * 子の数 C に対し償却 O(C + 1)
	 * @param Id ノードの識別子
	 * @param Desired 役割
	 * @return 一致する最初の名前付の子（無ければ無）
	 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
	 */
	NodeId SyntaxModel::ParenView::GetFirstNamedChildWithRole(const NodeId Id, const Role Desired) const {
		// 指定の役割を持つ最初の子の返戻
		for(const NodeId Child : GetChildrenOf(Id)) if(IsNamed(Child) && Is(Child, Desired)) return Child;
		// 一致する子の無い事の返戻
		return NoNode;
	}

	/**
	 * 後の兄弟の取得関数
	 * 親と親の子の並びを登録する
	 * 償却 O(1)
	 * @param Id ノードの識別子
	 * @return 後の兄弟（無ければ無）
	 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
	 */
	NodeId SyntaxModel::ParenView::GetNextSibling(const NodeId Id) const {
		Record(Id, 1);
		Record(Model.GetParentOf(Id), 2);
		// モデルの読取の返戻
		return Model.GetNextSibling(Id);
	}

	/**
	 * 前の兄弟の取得関数
	 * 親と親の子の並びを登録する
	 * 償却 O(1)
	 * @param Id ノードの識別子
	 * @return 前の兄弟（無ければ無）
	 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
	 */
	NodeId SyntaxModel::ParenView::GetPrevSibling(const NodeId Id) const {
		Record(Id, 1);
		Record(Model.GetParentOf(Id), 2);
		// モデルの読取の返戻
		return Model.GetPrevSibling(Id);
	}

	/**
	 * 部分木の最初のトークンと字の取得関数
	 * 照会の中では，モデルと同じ順に辿ったノードのテキストと子の並びを登録する
	 * 対象部分木のノード数 N に対し O(N)
	 * @param Id ノードの識別子
	 * @return 最初のトークンの葉と字（無ければノード無と零）
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
	 */
	LexicalEdge SyntaxModel::ParenView::GetFirstEdge(const NodeId Id) const {
		// 照会の外の読取の返戻
		if(!Model.CurrentParenFact) return Model.GetFirstEdge(Id);
		// モデルと同じ順に辿り，テキストと子の並びを読んだノードを登録する
		std::vector<NodeId> &Stack = Model.EdgeWork;
		const size_t Base = Stack.size();
		Stack.push_back(Id);
		while(Stack.size() > Base) {
			const NodeId Top = Stack.back();
			Stack.pop_back();
			if(Top >= Model.GetNodeCount()) continue;
			Record(Top, 0);
			if(!Model.Nodes[Top].Lexeme.empty()) {
				Stack.resize(Base);
				// テキストを持つ最初のトークンの頭の字の返戻
				return {Top, static_cast<unsigned char>(Model.Nodes[Top].Lexeme.front())};
			}
			Record(Top, 2);
			Stack.insert(Stack.end(), Model.Nodes[Top].Children.rbegin(), Model.Nodes[Top].Children.rend());
		}
		// テキストが無い事の返戻
		return {};
	}

	/**
	 * 部分木の最後のトークンと字の取得関数
	 * 照会の中では，モデルと同じ順に辿ったノードのテキストと子の並びを登録する
	 * 対象部分木のノード数 N に対し O(N)
	 * @param Id ノードの識別子
	 * @return 最後のトークンの葉と字（無ければノード無と零）
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
	 */
	LexicalEdge SyntaxModel::ParenView::GetLastEdge(const NodeId Id) const {
		// 照会の外の読取の返戻
		if(!Model.CurrentParenFact) return Model.GetLastEdge(Id);
		// モデルと同じ順に辿り，テキストと子の並びを読んだノードを登録する
		std::vector<NodeId> &Stack = Model.EdgeWork;
		const size_t Base = Stack.size();
		Stack.push_back(Id);
		while(Stack.size() > Base) {
			const NodeId Top = Stack.back();
			Stack.pop_back();
			if(Top >= Model.GetNodeCount()) continue;
			Record(Top, 0);
			if(!Model.Nodes[Top].Lexeme.empty()) {
				Stack.resize(Base);
				// テキストを持つ最後のトークンの末尾の字の返戻
				return {Top, static_cast<unsigned char>(Model.Nodes[Top].Lexeme.back())};
			}
			Record(Top, 2);
			Stack.insert(Stack.end(), Model.Nodes[Top].Children.begin(), Model.Nodes[Top].Children.end());
		}
		// テキストが無い事の返戻
		return {};
	}

	/**
	 * 部分木の最初の字の取得関数
	 * 対象部分木のノード数 N に対し O(N)
	 * @param Id ノードの識別子
	 * @return 最初の字（テキストが無ければ `\0`）
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
	 */
	unsigned char SyntaxModel::ParenView::GetFirstChar(const NodeId Id) const {
		// 最初の字の返戻
		return GetFirstEdge(Id).Char;
	}

	/**
	 * 部分木の最後の字の取得関数
	 * 対象部分木のノード数 N に対し O(N)
	 * @param Id ノードの識別子
	 * @return 最後の字（テキストが無ければ `\0`）
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
	 */
	unsigned char SyntaxModel::ParenView::GetLastChar(const NodeId Id) const {
		// 最後の字の返戻
		return GetLastEdge(Id).Char;
	}

	/**
	 * 部分木の端の文字の接続の役割の判定関数
	 * 端の文字は端を求めた時に登録済の為，此処ではノードを読まない
	 * O(1)
	 * @param Edge 部分木の端の葉と文字
	 * @param Wanted 判定する役割
	 * @return 端の文字の綴りが役割を持てば `true`
	 */
	bool SyntaxModel::ParenView::IsEdgeCharRole(const LexicalEdge &Edge, const Role Wanted) const {
		// モデルの判定の返戻
		return Model.IsEdgeCharRole(Edge, Wanted);
	}

	/**
	 * 部分木の端のトークンの役割の判定関数
	 * 償却 O(1)
	 * @param Edge 部分木の端のトークンの葉
	 * @param Wanted 判定する役割
	 * @return 端のトークンが役割を持てば `true`
	 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
	 */
	bool SyntaxModel::ParenView::IsEdgeRole(const LexicalEdge &Edge, const Role Wanted) const {
		// 端のトークンの役割の返戻
		return IsTokenRole(Edge.Leaf, Wanted);
	}

	/**
	 * 部分木の最後のトークンの役割の判定関数
	 * 対象部分木のノード数 N に対し O(N)
	 * @param Id 部分木のノード
	 * @param Wanted 判定する役割
	 * @return 最後のトークンが役割を持てば `true`
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
	 */
	bool SyntaxModel::ParenView::HasLastTokenRole(const NodeId Id, const Role Wanted) const {
		// 最後のトークンの役割の返戻
		return IsEdgeRole(GetLastEdge(Id), Wanted);
	}

	/**
	 * 部分木のトークンのテキストを区切無で繋いだテキストの取得関数
	 * 照会の中では，部分木の各ノードのテキストと子の並びを登録する
	 * 部分木のノード数 N とテキスト総長 L に対し O(N + L)
	 * @param Id ノードの識別子
	 * @return 部分木のテキスト
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
	 */
	std::string SyntaxModel::ParenView::GetText(const NodeId Id) const {
		if(Model.CurrentParenFact) for(std::vector<NodeId> Stack{Id}; !Stack.empty();) {
			const NodeId Top = Stack.back();
			Stack.pop_back();
			if(Top >= Model.GetNodeCount()) continue;
			Record(Top, 0);
			Record(Top, 2);
			Stack.insert(Stack.end(), Model.Nodes[Top].Children.begin(), Model.Nodes[Top].Children.end());
		}
		// モデルの読取の返戻
		return Model.GetText(Id);
	}

	/**
	 * 生成するノードの種別と構文事実の定義の取得関数
	 * 生成するノードは構文に無い為，ノードを読まない
	 * モデルの読取と同じ計算量
	 * @param Generated 生成するノード
	 * @return 種別の定義
	 */
	const FormPart &SyntaxModel::ParenView::GetDefFor(const GeneratedNode &Generated) const {
		// モデルの読取の返戻
		return Model.GetDefFor(Generated);
	}

	/**
	 * 元のノードから生成するノードの子の境界の組直関数
	 * 元と同じ子が隣接する境界と，同じ先頭・末尾の子の外側の境界をコピーする
	 * 除いた宣言子や区切を越える境界は引き継がない
	 * 生成部品数 G，親毎の境界数の最大値 K，コピーする間隙の総長 B に対し O(G log(K + 1) + B)
	 * @param Generated 子を組み立てた生成ノード
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードの識別子がノード表に無い場合
	 */
	void SyntaxModel::RemapGeneratedBoundaries(GeneratedNode &Generated) const {
		// 生成部分木の子の境界の組直
		std::vector<GeneratedNode *> Pending{&Generated};
		while(!Pending.empty()) {
			GeneratedNode &Cur = *Pending.back();
			Pending.pop_back();
			if(Cur.Src != NoNode) {
				const SyntaxNode &Original = GetNode(Cur.Src);
				std::vector<SemanticBoundary> Boundaries;
				// 生成した子が参照する元のノードの取得
				const auto SrcOf = [](const GeneratedNode &Child) -> NodeId {
					// 移すノード又はコピーするノードの識別子の返戻
					return Child.Existing != NoNode ? Child.Existing : Child.Src;
				};
				// 元の隣接を保つ境界のコピー
				const auto CopyBoundary = [&Original, &Boundaries](const uint32_t Before, const uint32_t After) -> void {
					// 隣接境界の照会とコピー
					if(const SemanticBoundary *const Found = Original.Facts.GetBoundaryBefore(Before)) {
						SemanticBoundary Copy = *Found;
						Copy.Before = After;
						Boundaries.push_back(std::move(Copy));
					}
					// 終了
					return;
				};
				if(!Original.Children.empty() && !Cur.Children.IsEmpty()) {
					if(SrcOf(Cur.Children[0]) == Original.Children.front()) CopyBoundary(0, 0);
					for(uint32_t Idx = 1; Idx < Cur.Children.GetSize(); ++Idx) {
						const NodeId Prev = SrcOf(Cur.Children[Idx - 1]), Next = SrcOf(Cur.Children[Idx]);
						if(Prev == NoNode || Next == NoNode) continue;
						if(
							const SyntaxNode &Left = GetNode(Prev), &Right = GetNode(Next);
							Left.Parent == Cur.Src && Right.Parent == Cur.Src && Left.Idx + 1 == Right.Idx
						) CopyBoundary(Right.Idx, Idx);
					}
					if(SrcOf(Cur.Children[Cur.Children.GetSize() - 1]) == Original.Children.back()) {
						CopyBoundary(static_cast<uint32_t>(Original.Children.size()), static_cast<uint32_t>(Cur.Children.GetSize()));
					}
				}
				Cur.Facts.EditExtra().Boundaries = SemanticBoundaryList(std::move(Boundaries));
			}
			for(size_t Idx = Cur.Children.GetSize(); Idx--;) Pending.push_back(&Cur.Children[Idx]);
		}
		// 終了
		return;
	}

	/**
	 * 残る子の隣接に従う境界の組直関数
	 * 書換の生成で用い，括弧の事実の照会の外で呼ばれる
	 * モデルの組直と同じ計算量
	 * @param Generated 生成するノード
	 */
	void SyntaxModel::ParenView::RemapGeneratedBoundaries(GeneratedNode &Generated) const {
		Model.RemapGeneratedBoundaries(Generated);
		// 終了
		return;
	}

	/**
	 * 役割を持つノードの候補の取得関数
	 * 通常側は O(1)，基準側は現在のノード数 N に対し O(N)
	 * @param Wanted `BuildRoleIdx` でインデックスを構築した役割
	 * @return 現在の役割を持つノード
	 * @throws FormatLimitExceeded 役割のインデックスが無い場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 役割インデックスのメモリーを確保出来ない場合
	 * @throws std::length_error インデックスの要素数上限を超える場合
	 */
	std::span<const NodeId> SyntaxModel::GetNodesWith(const Role Wanted) const {
		// 役割を持つノードの候補の取得
		#if defined(ShaveFormatRefFacts)
		const std::shared_ptr<std::vector<NodeId>> Cur = std::make_shared<std::vector<NodeId>>();
		std::vector<NodeId> Pending{Root};
		while(!Pending.empty()) {
			const NodeId Id = Pending.back();
			Pending.pop_back();
			if(Is(Id, Wanted)) Cur->push_back(Id);
			const std::span<const NodeId> Children = Nodes[Id].Children;
			Pending.insert(Pending.end(), Children.rbegin(), Children.rend());
		}
		RefFacts.push_back(Cur);
		// 現在の構造から選んだ候補の返戻
		return std::span<const NodeId>(*Cur);
		#else
		if(!IndexedRoles.test(static_cast<size_t>(Wanted))) {
			throw FormatLimitExceeded("the role was not indexed before normalisation", FailureReason::FormatterDefect);
		}
		// 役割の候補の返戻
		return std::span<const NodeId>(RoleNodes[static_cast<size_t>(Wanted)]);
		#endif
	}

	/**
	 * 役割を持つノードの候補の取得関数
	 * 構文全体の候補の照会であり，括弧の事実の照会の外で呼ばれる
	 * モデルの読取と同じ計算量
	 * @param Wanted 役割
	 * @return 候補のノード
	 */
	std::span<const NodeId> SyntaxModel::ParenView::GetNodesWith(const Role Wanted) const {
		// モデルの読取の返戻
		return Model.GetNodesWith(Wanted);
	}

	/**
	 * 括弧の事実が読んだ入力の逆引の辺の追加関数
	 * 逆引は入力の種類毎のノード番号の表と辺の列で持ち，其の入力の最新の辺と同じ事実の登録は省く
	 * 償却 O(1)
	 * @param Input 読んだノード又は共有事実
	 * @param Fact 入力を読んだ事実
	 * @throws std::bad_alloc 依存の表を確保出来ない場合
	 * @throws std::length_error 依存の表の要素数上限を超える場合
	 */
	void SyntaxModel::AddParenEdge(const uint64_t Input, const uint64_t Fact) const {
		// 括弧の事実を保持しない場合の終了
		if(!Normalization.Parens) return;
		NormalizationFacts::ParenCtx &Facts = *Normalization.Parens;
		const uint64_t Kind = Input >> 32;
		std::vector<uint32_t> &Heads = Facts.ReaderHeads[Kind < 256 ? Kind : Kind - 256 + 3]; // 生の入力３種類の後に事実の種類を並べる
		const NodeId Owner = static_cast<NodeId>(Input);
		// 表は最初の登録でノード表の大きさに揃え，ノード毎の伸長の再確保を避ける
		if(Heads.size() <= Owner) Heads.resize(std::max(static_cast<size_t>(Owner) + 1, Nodes.size()));
		// 其の入力の最新の生きた辺が同じ事実なら登録済（逆引の消費で先頭が外れる為，失効した辺とは紛れない）
		if(Heads[Owner] && Facts.ReaderEdges[Heads[Owner] - 1].Fact == Fact) return;
		if(!Facts.ReaderEdges.capacity()) Facts.ReaderEdges.reserve(Nodes.size());
		Facts.ReaderEdges.push_back({Fact, Heads[Owner]});
		Heads[Owner] = static_cast<uint32_t>(Facts.ReaderEdges.size());
		// 終了
		return;
	}

	/**
	 * 現在の括弧の事実が読んだ入力の登録関数
	 * ノードと事実は種類の番号で区別し，事実の失効を構文自体の変更として伝えない
	 * 逆引は入力の種類毎のノード番号の表と辺の列で持ち，其の入力の最新の辺と同じ事実の登録は省く
	 * 償却 O(1)
	 * @param Input 読んだノード又は共有事実
	 * @throws std::bad_alloc 依存の表を確保出来ない場合
	 * @throws std::length_error 依存の表の要素数上限を超える場合
	 */
	void SyntaxModel::RecordParenInput(const uint64_t Input) const {
		// 記録する照会又は入力が無い場合と，照会の開始時に登録済の所有ノードの種別・テキストの終了
		if(!CurrentParenFact || Input == NoNode || Input == CurrentParenFact || Input == (CurrentParenFact & 0XFFFFFFFFULL)) return;
		AddParenEdge(Input, CurrentParenFact);
		// 終了
		return;
	}

	/**
	 * 括弧の照会の入力の記録の開始関数
	 * 期待値 O(1)
	 * @param Syntax 照会する構文
	 * @param Node 事実の所有ノード
	 * @param Kind 事実の種類
	 * @throws std::bad_alloc 依存の表を確保出来ない場合
	 */
	SyntaxModel::ParenRead::ParenRead(const ParenView &Syntax, const NodeId Node, const NormalizationFacts::ParenFactKind Kind) :
	Previous(Syntax.GetModel().CurrentParenFact),
	Key(uint64_t{static_cast<uint8_t>(Kind) + 256U} << 32 | Node), // 256 は生の入力と事実の番号の区別の開始値
	Syntax(Syntax.GetModel()) {
		// 読取を登録しない間の終了（照会の外と同じく，ネストした照会も登録しない）
		if(!this->Syntax.Normalization.Parens || !this->Syntax.Normalization.Parens->IsTracking) return;
		this->Syntax.RecordParenInput(Key);
		// 所有ノードの種別・テキストは開始時に登録し，照会中の同じ読取の登録を省く
		if(Node != NoNode) this->Syntax.AddParenEdge(Node, Key);
		this->Syntax.CurrentParenFact = Key;
		this->Syntax.LastParenInput = Node;
		// 終了
		return;
	}

	/**
	 * 共有済の事実を読んだ外側の照会への依存の登録関数
	 * 共有済の事実は計算した時に読んだ入力を登録済の為，再照会では外側の照会から其の事実への辺だけを登録する
	 * 償却 O(1)
	 * @param Syntax 照会する構文
	 * @param Node 事実の所有ノード
	 * @param Kind 事実の種類
	 * @throws std::bad_alloc 依存の表を確保出来ない場合
	 * @throws std::length_error 依存の表の要素数上限を超える場合
	 */
	void SyntaxModel::ParenRead::Note(const ParenView &Syntax, const NodeId Node, const NormalizationFacts::ParenFactKind Kind) {
		const SyntaxModel &Model = Syntax.GetModel();
		if(Model.CurrentParenFact) Model.RecordParenInput(uint64_t{static_cast<uint8_t>(Kind) + 256U} << 32 | Node); // 256 は生の入力と事実の番号の区別の開始値
		// 終了
		return;
	}

	/**
	 * 同じ種類の共有事実への依存の登録関数
	 * 期待値 O(1)
	 * @param Node 読んだ事実の所有ノード
	 * @throws std::bad_alloc 依存の表を確保出来ない場合
	 */
	void SyntaxModel::ParenRead::DependOn(const NodeId Node) const {
		if(Node != NoNode) {
			Syntax.RecordParenInput(Node);
			Syntax.RecordParenInput((Key & 0XFFFFFFFF00000000ULL) | Node);
		}
		// 終了
		return;
	}

	/**
	 * ネストした外側の読取への復帰関数
	 * O(1)
	 */
	SyntaxModel::ParenRead::~ParenRead() {
		Syntax.CurrentParenFact = Previous;
		Syntax.LastParenInput = 0;
		// 終了
		return;
	}

	/**
	 * 括弧の照会の中で読んだノードの入力の登録関数
	 * 無いノードと，直前と同じ読取の登録を省く
	 * 償却 O(1)
	 * @param Read 入力の種類を上位 32 ビットに持つ読んだノード
	 * @throws std::bad_alloc 依存の表を確保出来ない場合
	 * @throws std::length_error 依存の表の要素数上限を超える場合
	 */
	void SyntaxModel::RecordParenRead(const uint64_t Read) const {
		// 無いノードと直前と同じ読取の終了
		if(static_cast<NodeId>(Read) == NoNode || Read == LastParenInput) return;
		LastParenInput = Read;
		RecordParenInput(Read);
		// 終了
		return;
	}

	/**
	 * 読んだノードが変わった括弧の共有事実の失効関数
	 * 逆引で依存する事実だけへ進み，辿った辺は其の入力の逆引から外す
	 * 再計算した事実が読まなく為った入力の古い辺は残すが，其の入力の変更で１度だけ辿られ，以後の失効は増えない
	 * 辿る辺の数 E に対し O(1 + E)（各辺は登録後に１度だけ辿る）
	 * @param Node 変更するノード
	 * @param Changes 種別・テキスト，親，子列の変更のビット
	 * @param IsTransparent 山括弧の有無，親の演算子のトークンと型の右端を変えない括弧の追加又は除去か
	 * @throws std::bad_alloc 失効の作業列を確保出来ない場合
	 */
	void SyntaxModel::InvalidateParenInput(const NodeId Node, const uint8_t Changes, const bool IsTransparent) {
		// 読取の入力が無いか，読取を登録して居ない場合の終了
		if(Node == NoNode || !Normalization.Parens || !Normalization.Parens->IsTracking) return;
		NormalizationFacts::ParenCtx &Facts = *Normalization.Parens;
		std::vector<uint64_t> &Pending = Facts.InvalidationWork;
		Pending.clear();
		for(uint64_t Kind = 0; Kind < 3; ++Kind) if(Changes & 1U << Kind) Pending.push_back(Kind << 32 | Node);
		while(!Pending.empty()) {
			const uint64_t Input = Pending.back();
			Pending.pop_back();
			const uint64_t InputKind = Input >> 32;
			std::vector<uint32_t> &Heads = Facts.ReaderHeads[InputKind < 256 ? InputKind : InputKind - 256 + 3]; // 生の入力３種類の後に事実の種類を並べる
			if(const NodeId Source = static_cast<NodeId>(Input); Source < Heads.size() && Heads[Source]) {
				uint32_t Kept = 0;
				for(uint32_t Edge = Heads[Source]; Edge;) {
					NormalizationFacts::ParenCtx::ReaderEdge &Cur = Facts.ReaderEdges[Edge - 1];
					const uint32_t Next = Cur.Next;
					const NormalizationFacts::ParenFactKind Kind = static_cast<NormalizationFacts::ParenFactKind>((Cur.Fact >> 32) - 256);
					// 透過する括弧の有無に依らない事実の辺は残す
					if(
						IsTransparent && (
							Kind == NormalizationFacts::ParenFactKind::Angles || Kind == NormalizationFacts::ParenFactKind::OperatorTokens ||
							Kind == NormalizationFacts::ParenFactKind::TypeEdges
						)
					) {
						Cur.Next = Kept;
						Kept = Edge;
					} else Pending.push_back(Cur.Fact);
					Edge = Next;
				}
				Heads[Source] = Kept;
			}
			if(InputKind < 256) continue;
			const NodeId Owner = static_cast<NodeId>(Input);
			switch(static_cast<NormalizationFacts::ParenFactKind>((Input >> 32) - 256)) {
			case NormalizationFacts::ParenFactKind::Angles:
				Facts.Angles.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::BlockLead:
				Facts.Scan.BlockLead.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::BlockTop:
				Facts.Scan.BlockTop.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::BraceHeaders:
				Facts.BraceHeaders.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::ConditionalReceivers:
				Facts.Scan.ConditionalReceivers.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::ConstructionCalls:
				Facts.Scan.ConstructionCalls.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::DeclArgs:
				Facts.Scan.DeclArgs.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::DeclCalls:
				Facts.Scan.DeclCalls.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::FirstLeaf:
				Facts.Scan.FirstLeaf.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::LastLeaf:
				Facts.Scan.LastLeaf.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::LeadingAwait:
				Facts.Scan.LeadingAwait.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::LeftConstraint:
				Facts.Scan.LeftConstraint.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::OperatorTokens:
				Facts.Scan.OperatorTokens.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::OperatorTop:
				Facts.Scan.OperatorTop.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::PostfixAtoms:
				Facts.Scan.PostfixAtoms.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::PostfixLead:
				Facts.Scan.PostfixLead.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::Prec:
				Facts.Prec.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::RightJump:
				Facts.Scan.RightJump.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::TypeEdges:
				Facts.Scan.TypeEdges.erase(Owner);
				break;
			case NormalizationFacts::ParenFactKind::UnnamedAncestors:
				Facts.UnnamedAncestors.erase(Owner);
				break;
			}
		}
		// 終了
		return;
	}

	/**
	 * 生きた呼出先の要約の解除関数
	 * O(1)
	 * @param Node 解除する要約のノード
	 * @return 生きた要約を解除した場合は `true`
	 */
	bool SyntaxModel::IsCalleeErasureSuccessful(const NodeId Node) const {
		// 未取得又は解除済の要約の返戻
		if(Node >= Callees.size() || !Callees[Node]) return false;
		Callees[Node].reset();
		--LiveCallees;
		// 生きた要約を解除した事の返戻
		return true;
	}

	/**
	 * 変更したノードから祖先の呼出先の要約の解除関数
	 * 解除する祖先の要約数 H に対し O(H + 1)
	 * @param Node テキスト又は子構造が変わる対象
	 */
	void SyntaxModel::InvalidateCallees(const NodeId Node) const {
		// 祖先の呼出先の控えの失効
		for(NodeId Up = Node; Up != NoNode && IsCalleeErasureSuccessful(Up); Up = GetParentOf(Up)) {}
		// 終了
		return;
	}

	/**
	 * 読んだノードが変わる値の利用位置の解放関数
	 * 照会は対象から読んだ最も上のノード迄の親の連鎖を全てマーカーする為，マーカーの無いノードの子孫の照会は其のノードを読んで居ない
	 * 解放するマーカーを持つノードの子の総数 C に対し O(C + 1)
	 * @param Root 構造又は並びの末尾が変わる部分木の根
	 * @throws std::bad_alloc 走査の作業列を確保出来ない場合
	 * @throws std::length_error 走査の作業列の要素数上限を超える場合
	 */
	void SyntaxModel::EraseValReaders(const NodeId Root) {
		// 根が無い場合の終了
		if(Root == NoNode) return;
		std::vector<bool> &Reads = Normalization.ValReads;
		HasStoppedTraversal(
			*this,
			Root,
			[&](const NodeId Node) -> WalkStep {
				// 照会が読んで居ない部分木を辿らない事の返戻
				if(Node >= Reads.size() || !Reads[Node]) return WalkStep::Skip;
				Reads[Node] = false;
				Normalization.ValFacts.Erase(Node);
				// 此のノードを読んだ子孫の照会の解放へ進む事の返戻
				return WalkStep::Descend;
			}
		);
		// 終了
		return;
	}

	/**
	 * 祖先が変わる部分木の障壁の解放関数
	 * 障壁は対象から根又は記録の在る祖先迄の全てへ記録する為，記録の無いノードの子孫は記録を持たない
	 * 解放する記録を持つノードの子の総数 C に対し O(C + 1)
	 * @param Root 祖先が変わる部分木の根
	 * @throws std::bad_alloc 走査の作業列を確保出来ない場合
	 * @throws std::length_error 走査の作業列の要素数上限を超える場合
	 */
	void SyntaxModel::EraseBarriers(const NodeId Root) {
		// 根が無い場合の終了
		if(Root == NoNode) return;
		HasStoppedTraversal(
			*this,
			Root,
			[&](const NodeId Node) -> WalkStep {
				// 記録の無い部分木を辿らない事の返戻
				if(!Normalization.NormalizationBarriers.Contains(Node)) return WalkStep::Skip;
				Normalization.NormalizationBarriers.Erase(Node);
				// 子の記録の解放へ進む事の返戻
				return WalkStep::Descend;
			}
		);
		// 終了
		return;
	}

	/**
	 * 書換の影響範囲の保持の終了関数
	 * 障壁と値の利用位置は記録又は読んだマーカーを持つノードだけを辿り，括弧の事実は透過する括弧の書換だけの間は固定の範囲で，其の後は読取の逆引で失効する
	 * 書換部品数 G，解放する記録又はマーカーを持つノードの子の総数 C，解放する事実数 F に対し O(G + C + F + E)（E は失効する括弧の事実の依存辺数と，固定の範囲で辿る後置連鎖の要約の数），読取の登録を始める規則毎に１度だけ保持する括弧の事実の数を加える
	 * @param Plan 此の構文へ適用する書換
	 * @throws std::bad_alloc 変更部分木の作業列を確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードの識別子がノード表に無い場合
	 */
	void SyntaxModel::InvalidateFacts(const RewritePlan &Plan) {
		// 書換の影響範囲の保持の終了
		#if defined(ShaveFormatRefFacts)
		static_cast<void>(Plan);
		#else
		const SyntaxModel &Syntax = *this;
		// 定義の判定は保持した記録を直接解放し，記録を持たない親の子列を走査しない
		if(!Documentation.empty()) for(const RewriteStep &Step : Plan.Steps) {
			if(Step.Kind == RewriteKind::SetLexeme || Step.Kind == RewriteKind::Retarget) continue;
			Documentation.clear();
			break;
		}
		constexpr uint8_t BarrierInput = 1, ValInput = 2, LastWatch = 16, KeptChild = 32;
		// 訪問のマーカーは呼出毎の番号で区別し，前の呼出のマーカーを消さずにノード番号の表を再使用する
		StartInvalidation();
		LastContentWatch.clear();
		// 此の呼出のノードのマーカーの取得
		const auto MarkOf = [&](const NodeId Node) -> uint8_t & {
			// 読取の入力と祖先・呼出先の訪問のマーカーの返戻
			return GetInvalidationMark(Node).Inputs;
		};
		// 透過する括弧の追加又は除去か
		const auto IsTransparentStep = [&Syntax](const RewriteStep &Step) -> bool {
			// 括弧の役割を持つラッパーの除去又は追加かの返戻
			return Step.Kind == RewriteKind::Unwrap &&
			(Syntax.Is(Step.Target, Role::GroupingParen) || Syntax.Is(Step.Target, Role::GroupingTypeParen)) ||
			Step.Kind == RewriteKind::Wrap && Step.GetInserted().Def.Def && (
				Step.GetInserted().Def.Def->Roles.test(static_cast<size_t>(Role::GroupingParen)) ||
				Step.GetInserted().Def.Def->Roles.test(static_cast<size_t>(Role::GroupingTypeParen))
			);
		};
		// 括弧の事実は透過する括弧の書換だけの間は読取を登録せずに固定の範囲を失効し，其の他の書換の前に１度だけ全てを捨てて以後の読取を登録する
		if(Normalization.Parens && !Normalization.Parens->IsTracking) for(const RewriteStep &Step : Plan.Steps) {
			if(Step.Kind == RewriteKind::Retarget || IsTransparentStep(Step)) continue;
			Normalization.Parens.emplace();
			Normalization.Parens->IsTracking = true;
			break;
		}
		for(const RewriteStep &Step : Plan.Steps) {
			if(Step.Kind == RewriteKind::Retarget) continue;
			const bool IsStructure = Step.Kind != RewriteKind::SetLexeme, IsTransparentWrapper = IsTransparentStep(Step);
			if(IsTransparentWrapper && Normalization.Parens && !Normalization.Parens->IsTracking) {
				NormalizationFacts::ParenCtx &Facts = *Normalization.Parens;
				// 後置連鎖の要約は直接の受手へ依存し，未照会の親より先へ依存を飛ばさない
				const auto ErasePostfix = [&Facts](const NodeId Node) -> size_t {
					NormalizationFacts::ParenScanMemo &Memo = Facts.Scan;
					const size_t Calls = Memo.ConstructionCalls.erase(Node), Await = Memo.LeadingAwait.erase(Node);
					const size_t Atoms = Memo.PostfixAtoms.erase(Node), Lead = Memo.PostfixLead.erase(Node);
					const size_t Conditional = Memo.ConditionalReceivers.erase(Node);
					// 失効した要約数の返戻
					return Calls + Await + Atoms + Lead + Conditional;
				};
				// 括弧の有無へ依存する控えの失効
				const auto EraseParen = [&Facts](const NodeId Node, const bool HasTokenChange) -> void {
					Facts.Prec.erase(Node);
					if(HasTokenChange) {
						Facts.Angles.erase(Node);
						Facts.Scan.OperatorTokens.erase(Node);
					}
					Facts.BraceHeaders.erase(Node);
					Facts.UnnamedAncestors.erase(Node);
					Facts.Scan.BlockLead.erase(Node);
					Facts.Scan.BlockTop.erase(Node);
					Facts.Scan.FirstLeaf.erase(Node);
					Facts.Scan.OperatorTop.erase(Node);
					Facts.Scan.LastLeaf.erase(Node);
					Facts.Scan.DeclArgs.erase(Node);
					Facts.Scan.DeclCalls.erase(Node);
					Facts.Scan.LeftConstraint.erase(Node);
					Facts.Scan.RightJump.erase(Node);
					// 終了
					return;
				};
				// 内側の確定済の要約を保ち，括弧の有無へ依存する親の要約だけを失効する
				ErasePostfix(Step.Target);
				for(NodeId Up = Syntax.GetParentOf(Step.Target); Up != NoNode; Up = Syntax.GetParentOf(Up)) if(!ErasePostfix(Up)) break;
				EraseParen(Step.Target, true);
				EraseParen(Syntax.GetNamedChild(Step.Target, 0), false);
				EraseParen(Syntax.GetParentOf(Step.Target), false);
			}
			constexpr uint8_t ShapeInput = 1, ParentInput = 2, ChildrenInput = 4;
			const NodeId Parent = Syntax.GetParentOf(Step.Target);
			switch(Step.Kind) {
			case RewriteKind::SetLexeme:
				InvalidateParenInput(Step.Target, ShapeInput, IsTransparentWrapper);
				break;
			case RewriteKind::Insert:
			case RewriteKind::RebuildChildren:
			case RewriteKind::RemoveSiblings:
				InvalidateParenInput(Step.Target, ChildrenInput, IsTransparentWrapper);
				break;
			case RewriteKind::Reshape:
				InvalidateParenInput(Step.Target, ShapeInput | ChildrenInput, IsTransparentWrapper);
				if(Syntax.IsNamed(Step.Target) != Syntax.GetDefFor(Step.GetInserted()).Def->IsNamed) {
					InvalidateParenInput(Parent, ChildrenInput, IsTransparentWrapper);
				}
				break;
			default:
				InvalidateParenInput(Step.Target, ShapeInput | ParentInput, IsTransparentWrapper);
				InvalidateParenInput(Parent, ChildrenInput, IsTransparentWrapper);
				InvalidateParenInput(Step.Dst, ChildrenInput, IsTransparentWrapper);
				break;
			}
			if(Step.Kind == RewriteKind::Unwrap) {
				InvalidateParenInput(Syntax.GetNamedChild(Step.Target, 0), ShapeInput | ParentInput, IsTransparentWrapper);
				// 親とフィールドが変わる中身の評価時機の失効（中身の選び方は除去と同じ）
				if(Normalization.FlowFacts) {
					NodeId Content = Syntax.GetNamedChildCount(Step.Target) == 1 ? Syntax.GetNamedChild(Step.Target, 0) : NoNode;
					if(Content == NoNode && Syntax.GetChildCount(Step.Target) == 3) Content = Syntax.GetChild(Step.Target, 1);
					if(Content != NoNode) Normalization.FlowFacts->InvalidateCallees(Content);
				}
			}
			if(Step.Kind == RewriteKind::RemoveSiblings) for(const AnchorTransfer &Transfer : Step.GetExtra().RemovedSiblings) {
				InvalidateParenInput(Transfer.From, ShapeInput | ParentInput, IsTransparentWrapper);
			}
			// 移した既存のノードを読む括弧の登録・制御フロー・呼出先の要約が無ければ，生成する部分木を辿らない
			if(
				(Normalization.Parens && Normalization.Parens->IsTracking || Normalization.FlowFacts || LiveCallees) && (
					Step.Kind == RewriteKind::Insert || Step.Kind == RewriteKind::RebuildChildren || Step.Kind == RewriteKind::Reshape ||
					Step.Kind == RewriteKind::Wrap
				)
			) for(
				std::vector<std::pair<const GeneratedNode *, NodeId>> Generated{
					{&Step.GetInserted(), Step.Kind == RewriteKind::Insert ? Step.Target : NoNode}
				};
				!Generated.empty();
			) {
				const auto [Pointer, Destination] = Generated.back();
				const GeneratedNode &Part = *Pointer;
				Generated.pop_back();
				if(Part.Existing != NoNode) {
					const NodeId OldParent = Syntax.GetParentOf(Part.Existing);
					const uint8_t Changes =
					(OldParent != Destination ? ParentInput : 0) | (Syntax.GetNode(Part.Existing).Fields != Part.Fields ? ShapeInput : 0);
					if(Changes) {
						InvalidateParenInput(Part.Existing, Changes, IsTransparentWrapper);
						if(Changes & ParentInput) {
							InvalidateParenInput(OldParent, ChildrenInput, IsTransparentWrapper);
							InvalidateCallees(OldParent);
							if(Normalization.FlowFacts) {
								Normalization.FlowFacts->InvalidateCallees(OldParent);
								Normalization.FlowFacts->EraseFlowOwners(Part.Existing);
							}
						}
						if(Normalization.FlowFacts) Normalization.FlowFacts->InvalidateCallees(Part.Existing);
					}
				}
				const NodeId ChildParent =
				Pointer == &Step.GetInserted() && (Step.Kind == RewriteKind::RebuildChildren || Step.Kind == RewriteKind::Reshape) ?
				Step.Target :
				NoNode;
				for(const GeneratedNode &Child : Part.Children) Generated.emplace_back(&Child, ChildParent);
			}
			// 文の並びへの値・名前を新しく導入しない返戻の追加は，既存の束縛を変えない
			bool HasBindingChanges = true;
			if(
				Step.Kind == RewriteKind::Insert && Syntax.Is(Step.Target, Role::StmtSeq) &&
				Syntax.GetDefFor(Step.GetInserted()).Def->Roles.test(static_cast<size_t>(Role::ReturnStmt))
			) {
				HasBindingChanges = false;
				for(std::vector<const GeneratedNode *> Pending{&Step.GetInserted()}; !Pending.empty();) {
					const GeneratedNode &Added = *Pending.back();
					Pending.pop_back();
					const KindDef *const Def = Syntax.GetDefFor(Added).Def;
					if(
						const WordSet Meanings = Syntax.GetDefFor(Added).Meanings | Added.Facts.Meanings;
						Added.Existing != NoNode || Added.Src != NoNode || !Def || Def->Binding != BindingSyntax::None ||
						Def->Roles.test(static_cast<size_t>(Role::BindingMarker)) || Meanings.test(static_cast<size_t>(Word::FunctionScopedBinding)) ||
						Meanings.test(static_cast<size_t>(Word::ConstantDecl))
					) {
						HasBindingChanges = true;
						break;
					}
					for(const GeneratedNode &Child : Added.Children) Pending.push_back(&Child);
				}
			}
			if(!Normalization.FlowFacts) {
				InvalidateCallees(Step.Target);
				if(Step.Dst != NoNode) InvalidateCallees(Step.Dst);
			} else if(IsTransparentWrapper) {
				if(Step.Kind == RewriteKind::Wrap) Normalization.FlowFacts->EraseFlowOwners(Step.Target);
				Normalization.FlowFacts->InvalidateCallees(Step.Target);
				if(Step.Dst != NoNode) Normalization.FlowFacts->InvalidateCallees(Step.Dst);
			} else {
				Normalization.FlowFacts->Invalidate(Step.Target, IsStructure, HasBindingChanges, true);
				if(Step.Dst != NoNode) Normalization.FlowFacts->Invalidate(Step.Dst, IsStructure, HasBindingChanges, true);
			}
			// テキストだけの書換と，未だ使って居ない事実は解放を要しない
			if(!IsStructure || Normalization.NormalizationBarriers.IsEmpty() && Normalization.ValFacts.IsEmpty()) continue;
			if(IsTransparentWrapper) {
				// 括弧の内外で値の位置が変わる中身と，其の位置を読んだ子孫の値の位置の失効
				EraseValReaders(Step.Target);
				if(Step.Kind == RewriteKind::Unwrap) {
					Normalization.NormalizationBarriers.Erase(Step.Target);
					EraseValReaders(Syntax.GetNamedChild(Step.Target, 0));
				// 障壁を持つノードの祖先は全て障壁を持つ為，新しいラッパーの下の障壁を失効する
				} else EraseBarriers(Step.Target);
				// ラッパーの内側の障壁と値の位置は其の親を保持する
				continue;
			}
			// 移動先の既存の子と，一括除去で残す兄弟の祖先は変わらない
			std::vector<std::pair<NodeId, uint8_t>> Pending;
			switch(Step.Kind) {
			case RewriteKind::RebuildChildren:
				{
					// 同じ親の下で並べ直す既存の子は祖先を変えず，別の親又は新しいラッパーの下へ移す既存の根と組み直さない子だけを失効する
					std::vector<const GeneratedNode *> Generated;
					for(const GeneratedNode &Child : Step.GetInserted().Children) {
						if(Child.Existing == NoNode) Generated.push_back(&Child);
						else if(Syntax.GetParentOf(Child.Existing) != Step.Target) Pending.emplace_back(Child.Existing, BarrierInput | ValInput);
						else MarkOf(Child.Existing) |= KeptChild;
					}
					while(!Generated.empty()) {
						const GeneratedNode &Node = *Generated.back();
						Generated.pop_back();
						if(Node.Existing != NoNode) Pending.emplace_back(Node.Existing, BarrierInput | ValInput);
						else for(const GeneratedNode &Child : Node.Children) Generated.push_back(&Child);
					}
					for(const NodeId Child : Syntax.GetChildrenOf(Step.Target)) if(!(MarkOf(Child) & KeptChild)) {
						Pending.emplace_back(Child, BarrierInput | ValInput);
					}
					break;
				}
			case RewriteKind::Insert:
				{
					std::vector<const GeneratedNode *> Generated{&Step.GetInserted()};
					while(!Generated.empty()) {
						const GeneratedNode &Node = *Generated.back();
						Generated.pop_back();
						if(Node.Existing != NoNode) Pending.emplace_back(Node.Existing, BarrierInput | ValInput);
						for(const GeneratedNode &Child : Node.Children) Generated.push_back(&Child);
					}
					break;
				}
			case RewriteKind::RemoveSiblings:
				for(const AnchorTransfer &Transfer : Step.GetExtra().RemovedSiblings) {
					Pending.emplace_back(Transfer.From, BarrierInput | ValInput);
				}
				break;
			case RewriteKind::Remove:
			case RewriteKind::Reshape:
				Pending.emplace_back(Step.Target, BarrierInput | ValInput);
				break;
			default:
				Pending.emplace_back(Step.Target, BarrierInput | ValInput);
				break;
			}
			{
				// 値の利用位置は，並びの最後の内容子かを読む為，並びの末尾が変わり得る並びと現在の末尾を控える
				const auto Watch = [&](const NodeId Sequence) -> void {
					// 並びでないか控え済のノードの終了
					if(Sequence == NoNode || !Syntax.Is(Sequence, Role::StmtSeq) || MarkOf(Sequence) & LastWatch) return;
					MarkOf(Sequence) |= LastWatch;
					LastContentWatch.emplace_back(Sequence, Syntax.GetLastContentChild(Sequence));
					// 終了
					return;
				};
				if(!Normalization.ValFacts.IsEmpty()) {
					Watch(Step.Target);
					Watch(Syntax.GetParentOf(Step.Target));
					Watch(Step.Dst);
					if(Step.Kind == RewriteKind::Insert || Step.Kind == RewriteKind::Reshape || Step.Kind == RewriteKind::RebuildChildren) {
						for(std::vector<const GeneratedNode *> Generated{&Step.GetInserted()}; !Generated.empty();) {
							const GeneratedNode &Node = *Generated.back();
							Generated.pop_back();
							if(Node.Existing != NoNode) Watch(Syntax.GetParentOf(Node.Existing));
							else for(const GeneratedNode &Child : Node.Children) Generated.push_back(&Child);
						}
					}
				}
				// 障壁は祖先へ閉じて記録され，値の利用位置は照会が読んだノードから下だけが依存する
				for(const std::pair<NodeId, uint8_t> &Root : Pending) {
					if(Root.second & BarrierInput) EraseBarriers(Root.first);
					if(Root.second & ValInput) EraseValReaders(Root.first);
				}
				continue;
			}
		}
		#endif
		// 終了
		return;
	}

	/**
	 * 失効の走査の呼出の番号の更新関数
	 * 書換の事実の失効と一括の切離の束縛の変更の記録が，呼出毎に新しいマーカーを使う
	 * 番号が溢れて０へ戻る時だけマーカーの表の大きさ N に対し O(N)，其の他は O(1)
	 */
	void SyntaxModel::StartInvalidation() {
		// 番号が溢れて０へ戻る時のマーカーの初期化
		if(!++InvalidationSerial) {
			std::fill(InvalidationMarks.begin(), InvalidationMarks.end(), InvalidationMark());
			InvalidationSerial = 1;
		}
		// 終了
		return;
	}

	/**
	 * 書換で最後の内容子が変わった並びの値の利用位置の解放関数
	 * 値の利用位置は並びの最後の内容子かを読む為，末尾が入れ替わった新旧の子を読んだ照会だけを解放する
	 * 控えた並びの数 Q と解放するマーカーを持つノードの子の総数 C に対し O(Q + C)
	 * @throws std::bad_alloc 走査の作業列を確保出来ない場合
	 * @throws std::length_error 走査の作業列の要素数上限を超える場合
	 */
	void SyntaxModel::InvalidateLastContent() {
		// 末尾が変わった並びの新旧の末尾の失効
		for(const std::pair<NodeId, NodeId> &Watched : LastContentWatch) {
			if(const NodeId Last = GetLastContentChild(Watched.first); Last != Watched.second) {
				EraseValReaders(Watched.second);
				EraseValReaders(Last);
			}
		}
		LastContentWatch.clear();
		// 終了
		return;
	}

	/**
	 * 現在の失効の走査のノードのマーカーの取得関数
	 * 前の呼出のマーカーは呼出の番号で区別し，ノード番号の表を消さずに再使用する
	 * 償却 O(1)
	 * @param Node マーカーを読むノード
	 * @return 此の呼出のマーカー（前の呼出の物は初期化する）
	 * @throws std::bad_alloc マーカーの表を確保出来ない場合
	 * @throws std::length_error マーカーの表の要素数上限を超える場合
	 */
	SyntaxModel::InvalidationMark &SyntaxModel::GetInvalidationMark(const NodeId Node) const {
		// ノード番号の表の伸長と，前の呼出のマーカーの初期化
		if(InvalidationMarks.size() <= Node) InvalidationMarks.resize(std::max(Nodes.size(), static_cast<size_t>(Node) + 1));
		InvalidationMark &Mark = InvalidationMarks[Node];
		if(Mark.Serial != InvalidationSerial) Mark = {InvalidationSerial};
		// 此の呼出のマーカーの返戻
		return Mark;
	}

	/**
	 * 書換の１操作の適用関数
	 * 対象のノードと子の並び・境界・事実を一体で更新し，除いたノードのアンカーの行先を記録する
	 * 値を囲む括弧の追加・除去では束縛の変更を記録しない
	 * 名前・書込先・領域構成を変える操作だけが束縛の失効費用 Q を負う
	 * 操作固有の編集費用 E と束縛の失効範囲の記録費用 Q に対し O(E + Q)
	 * @param Step 書換の操作
	 * @param HasDetachedChildren 計画全体で移す既存の子を切離済か
	 * @param Trace アンカーの移譲の記録の追加先
	 * @param RemovedRoots 除いた部分木の根のアンカーの行先の追加先（内部のアンカーは全ての操作の後に移す）
	 * @throws FormatLimitExceeded 纏めて除く子が対象の子でない場合，又は文法の種別が無い場合
	 * @throws std::bad_alloc ノード・生成の作業列・変更記録又はアンカーのメモリーを確保出来ない場合
	 * @throws std::length_error ノードのコピー・作業列又はアンカーの要素数上限を超える場合
	 * @throws std::out_of_range 指定したノードがノード表に無い場合
	 */
	void SyntaxModel::ApplyStep(
		const RewriteStep &Step,
		const bool HasDetachedChildren,
		RewriteTrace &Trace,
		std::vector<AnchorTransfer> &RemovedRoots
	) {
		// 実際の書換対象が供給する束縛構造の変更前の記録
		bool ShouldMarkBinding = true;
		switch(Step.Kind) {
		case RewriteKind::Insert:
		case RewriteKind::RebuildChildren:
		case RewriteKind::Retarget:
		case RewriteKind::RemoveSiblings:
			ShouldMarkBinding = false;
			break;
		case RewriteKind::SetLexeme:
		case RewriteKind::Reshape:
			{
				// 導入語の可変・不変の切替は，名前の導入・探索・書込の構造を変えない
				if(
					const WordSet Meanings = Step.Kind == RewriteKind::SetLexeme ?
					Nodes.at(Step.Target).Facts.Meanings :
					GetDefFor(Step.GetInserted()).Meanings | Step.GetInserted().Facts.Meanings;
					GetBindingSyntax(Step.Target) == BindingSyntax::None && Nodes.at(Step.Target).Children.empty() && (
						Step.Kind == RewriteKind::SetLexeme ||
						Step.GetInserted().Children.IsEmpty() && GetDefFor(Step.GetInserted()).Def->Binding == BindingSyntax::None
					) && (IsWord(Step.Target, Word::ReassignableBinding) || IsWord(Step.Target, Word::ImmutableBinding)) &&
					!IsWord(Step.Target, Word::FunctionScopedBinding) &&
					(Meanings.test(static_cast<size_t>(Word::ReassignableBinding)) || Meanings.test(static_cast<size_t>(Word::ImmutableBinding)))
				) ShouldMarkBinding = false;
				break;
			}
		case RewriteKind::Wrap:
			{
				// 値の括弧は導入名と書込先の探索で単一の中身へ透過する
				if(
					const KindDef &Wrapper = *GetDefFor(Step.GetInserted()).Def;
					Wrapper.Binding == BindingSyntax::None || Wrapper.Binding == BindingSyntax::RestPattern
				) {
					ShouldMarkBinding =
					!(Wrapper.Roles.test(static_cast<size_t>(Role::GroupingParen)) || Wrapper.Roles.test(static_cast<size_t>(Role::ValParens)));
				}
				break;
			}
		case RewriteKind::Unwrap:
			// 束縛名と書込先の探索が透過する単一内容の括弧の判定
			if(
				const BindingSyntax Binding = GetBindingSyntax(Step.Target);
				Binding == BindingSyntax::None || Binding == BindingSyntax::RestPattern
			) ShouldMarkBinding = !(Is(Step.Target, Role::GroupingParen) || Is(Step.Target, Role::ValParens));
			break;
		}
		// ラッパーの除去は，移す中身と外側を含む変更前の範囲を `UnwrapNode` が１度失効する
		if(ShouldMarkBinding && Step.Kind != RewriteKind::Unwrap) MarkBindingChange(Step.Target);
		if(Step.Kind == RewriteKind::Reshape) InvalidateBindingLocation(Step.Target);
		// アンカーの移譲は構文・役割・テキストを変えない為，変更ノードとして再登録しない
		if(Step.Kind != RewriteKind::Retarget) {
			Touch(Step.Target);
			Touch(Nodes.at(Step.Target).Parent);
			Touch(Step.Dst);
		}
		// 操作に対応するノードとアンカーの更新
		switch(Step.Kind) {
		case RewriteKind::SetLexeme:
			Nodes[Step.Target].Lexeme = Step.Text;
			Nodes[Step.Target].Facts.HasCodeNewline.reset();
			Nodes[Step.Target].Facts.HasMultilineCode.reset();
			if(GetBindingSyntax(Step.Target) == BindingSyntax::Name || Nodes[Step.Target].Kind.Def->Binding == BindingSyntax::TypeName) {
				Nodes[Step.Target].Facts.DoesDiscardBinding = IsWord(Step.Target, Word::DiscardName);
				std::string Name = Step.Text;
				if(
					const std::string_view Quote = GetRules().BindingNameQuote;
					!Quote.empty() && Name.size() >= Quote.size() << 1 && Name.starts_with(Quote) && Name.ends_with(Quote)
				) Name = Name.substr(Quote.size(), Name.size() - (Quote.size() << 1));
				Nodes[Step.Target].Facts.NameIdx = 0;
				if(!Name.empty() && Name.find('\\') == std::string::npos) {
					Nodes[Step.Target].Facts.NameIdx = InternCmpName(std::move(Name), true);
				}
			}
			break;
		case RewriteKind::Insert:
			Attach(
				AddGenerated(Step.GetInserted(), Step.Target, Step.Idx),
				Step.Target,
				Step.Idx,
				Step.Boundary,
				Step.GetExtra().RecordedBoundary
			);
			break;
		case RewriteKind::Wrap:
			{
				// 対象の位置・フィールドと，原文の間隙を保つ前の境界をラッパーへ引き継ぐ（切り離す前に控える）
				const NodeId Host = Nodes.at(Step.Target).Parent;
				const uint32_t Pos = Nodes[Step.Target].Idx;
				const uint64_t Roles = Nodes[Step.Target].Fields;
				const SemanticBoundary *const Before = Host == NoNode ? nullptr : Nodes[Host].Facts.GetBoundaryBefore(Pos);
				const std::optional<SemanticBoundary> Kept =
				Step.GetExtra().RecordedBoundary || !Before || Before->Kind != BoundaryKind::Preserved ?
				Step.GetExtra().RecordedBoundary :
				*Before;
				Detach(Step.Target);
				const NodeId Wrapper = AddGenerated(Step.GetInserted(), Host, Pos, ShouldMarkBinding);
				Nodes[Wrapper].Fields = Roles;
				Attach(Wrapper, Host, Pos, Step.Boundary, Kept);
				// 括弧の外側の先行・末尾のアンカーをラッパーの前後へ移譲（括弧の内側のコメントとの関係を保つ，整形仕様 8.2）
				if(Step.Transfer.From != NoNode) {
					Trace.Transfers.push_back({Step.Target, {Wrapper, false}, {Wrapper, true}, {Step.Target, false}});
				}
				break;
			}
		case RewriteKind::RebuildChildren:
			{
				SyntaxNode &Node = Nodes[Step.Target];
				MarkOrderChange(Step.Target, 0);
				Node.Children.clear();
				if(Step.Target < NamedChildCounts.size()) NamedChildCounts[Step.Target] = 0;
				Node.Facts.EditExtra().Boundaries = Step.GetInserted().Facts.GetExtra().Boundaries;
				for(uint32_t Idx = 0; Idx < Step.GetInserted().Children.GetSize(); ++Idx) {
					const NodeId Child = AddGenerated(Step.GetInserted().Children[Idx], Step.Target, Idx);
					Nodes[Step.Target].Children.push_back(Child);
					UpdateNamedChildCount(Step.Target, false, IsNamed(Child));
				}
				// 残る子から分けた子を並べる組直では，元の子の後のアンカーを最後に分けた子の後へ移す（整形仕様 8.2）
				std::unordered_set<NodeId> Split;
				for(uint32_t Idx = Step.GetInserted().Children.GetSize(); Idx--;) {
					const GeneratedNode &Part = Step.GetInserted().Children[Idx];
					if(Part.Existing != NoNode || Part.Src == NoNode || Nodes[Part.Src].Parent != Step.Target || !Split.insert(Part.Src).second) {
						continue;
					}
					Trace.Transfers.push_back({Part.Src, {Part.Src, false}, {Nodes[Step.Target].Children[Idx], true}, {Part.Src, false}});
				}
				break;
			}
		case RewriteKind::Reshape:
			ReshapeNode(Step, HasDetachedChildren, Trace);
			break;
		case RewriteKind::Retarget:
			Trace.Transfers.push_back(Step.Transfer);
			Trace.Transfers.back().From = Step.Target;
			break;
		case RewriteKind::Move:
			Detach(Step.Target);
			Attach(Step.Target, Step.Dst, Step.Idx, Step.Boundary, Step.GetExtra().RecordedBoundary);
			if(Step.GetExtra().DstFields) Nodes[Step.Target].Fields = *Step.GetExtra().DstFields;
			break;
		case RewriteKind::Unwrap:
			UnwrapNode(Step.Target, Trace, ShouldMarkBinding);
			break;
		case RewriteKind::Remove:
			Detach(Step.Target);
			KeptAfter[Step.Target] = GetKeptFrom(Step.Target + 1);
			Trace.Transfers.push_back(Step.Transfer);
			Trace.Transfers.back().From = Step.Target;
			RemovedRoots.push_back(Trace.Transfers.back());
			break;
		case RewriteKind::RemoveSiblings:
			{
				MarkOrderChange(Step.Target, 0);
				NodeBuffer<NodeId> &Children = Nodes[Step.Target].Children;
				// 除く子の検査とマーカー付
				std::vector<bool> IsRemoved(Children.size());
				for(const AnchorTransfer &Transfer : Step.GetExtra().RemovedSiblings) {
					const SyntaxNode &Child = Nodes.at(Transfer.From);
					if(Child.Parent != Step.Target || IsRemoved[Child.Idx]) {
						throw FormatLimitExceeded("a grouped removal has an invalid child", FailureReason::FormatterDefect);
					}
					MarkBindingChange(Transfer.From);
					IsRemoved[Child.Idx] = true;
				}
				// 除去数の累積
				std::vector<uint32_t> Before(Children.size() + 1, 0);
				for(size_t Idx = 0; Idx < Children.size(); ++Idx) Before[Idx + 1] = Before[Idx] + IsRemoved[Idx];
				// 境界の番号の詰直
				if(!Nodes[Step.Target].Facts.GetExtra().Boundaries.GetView().empty()) {
					std::pmr::vector<SemanticBoundary> &Boundaries = Nodes[Step.Target].Facts.EditExtra().Boundaries.Edit();
					std::erase_if(
						Boundaries,
						[&IsRemoved](const SemanticBoundary &Boundary) -> bool {
							return Boundary.Before < IsRemoved.size() && IsRemoved[Boundary.Before];
						}
					);
					for(SemanticBoundary &Boundary : Boundaries) Boundary.Before -= Before.at(Boundary.Before);
				}
				// 残す子の並びの詰直
				uint32_t Kept = 0;
				for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
					const NodeId Child = Children[Idx];
					if(IsRemoved[Idx]) {
						UpdateNamedChildCount(Step.Target, IsNamed(Child), false);
						Touch(Child);
						InvalidateBindingLocation(Child);
						Nodes[Child].Parent = NoNode;
						KeptAfter[Child] = GetKeptFrom(Child + 1);
						continue;
					}
					Children[Kept] = Child;
					Nodes[Child].Idx = Kept++;
				}
				Children.resize(Kept);
				Trace.Transfers.insert(Trace.Transfers.end(), Step.GetExtra().RemovedSiblings.begin(), Step.GetExtra().RemovedSiblings.end());
				RemovedRoots.insert(RemovedRoots.end(), Step.GetExtra().RemovedSiblings.begin(), Step.GetExtra().RemovedSiblings.end());
				break;
			}
		}
		// 接続又は組直で変わった対象の変更後の記録
		if(ShouldMarkBinding && !KeptAfter[Step.Target]) MarkBindingChange(Step.Target);
		// 終了
		return;
	}

	/**
	 * 除くノードの内部のアンカーの移譲関数（整形仕様 4.2，8.2）
	 * 除いたノードに繋がった儘の子孫は出力に現れない為，其のアンカーを除いたノードの内部のアンカーの行先へ移す
	 * 同じ計画で個別に除いた子孫（宣言の統合の部品等）は其の移譲に従う為に移さない
	 * 移譲する部分木のノード数 N に対し期待値 O(N)
	 * @param Transfer 除いたノードのアンカーの移譲
	 * @param Trace アンカーの移譲の記録の追加先
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードの識別子がノード表に無い場合
	 */
	void SyntaxModel::TransferInnerAnchors(const AnchorTransfer &Transfer, RewriteTrace &Trace) {
		// 除くノードの内部のアンカーの移譲
		std::vector<NodeId> Pending(Nodes.at(Transfer.From).Children.begin(), Nodes.at(Transfer.From).Children.end());
		while(!Pending.empty()) {
			const NodeId Inner = Pending.back();
			Pending.pop_back();
			// 個別に除いた部分木の読飛し（内部のアンカーは其の部分木の移譲が扱う）
			if(KeptAfter[Inner]) continue;
			Touch(Inner);
			KeptAfter[Inner] = GetKeptFrom(Inner + 1);
			// 行末のコメントは除く部分木の後の物と同じ行先へ，文中のコメントは除く部分木が文中の行先を持てば其処へ移す（整形仕様 8.2）
			Trace.Transfers.push_back(
				{
					Inner,
					Transfer.Inner,
					Transfer.Trailing,
					Transfer.Inner,
					Transfer.InlineTrailing.value_or(Transfer.Inner),
					Transfer.InlineLeading.value_or(Transfer.Inner)
				}
			);
			Pending.insert(Pending.end(), Nodes[Inner].Children.begin(), Nodes[Inner].Children.end());
		}
		// 終了
		return;
	}

	/**
	 * 固定の種別契約だけを読む定義の取得関数
	 * O(1)
	 * @param Id 読んだノード
	 * @return 固定の定義（ノードが無ければ無）
	 */
	const KindDef *SyntaxModel::GetDefOf(const NodeId Id) const {
		// 子の構成と独立した種別の定義の返戻
		return Id < Nodes.size() ? Nodes[Id].Kind.Def : nullptr;
	}

	/**
	 * 正規化の役割インデックスの構築関数
	 * 正規化の始めに１度だけ作り，以後は追加と組直で更新する
	 * 基準側はインデックスを持たず，照会時に現在の構造から候補を求める
	 * ノード数 N，種別毎の選別費用 K と必要な所属する役割数の総和 S に対し O(N + K + S)
	 * @param WantedRoles 此の正規化で照会する役割
	 * @throws std::bad_alloc インデックスのメモリーを確保出来ない場合
	 * @throws std::length_error インデックスの上限を超える場合
	 */
	void SyntaxModel::BuildRoleIdx(const RoleSet &WantedRoles) {
		// 正規化の役割インデックスの構築
		IndexedRoles = WantedRoles;
		IndexedRoleLists.clear();
		#if !defined(ShaveFormatRefFacts)
		IndexedKinds.assign(Nodes.size(), nullptr);
		IndexedPositionRanges.assign(Nodes.size(), {});
		IndexedPositions.clear();
		PositionBuffer.clear();
		RoleNodes.assign(static_cast<size_t>(Role::Count), {});
		for(NodeId Id = 0; Id < Nodes.size(); ++Id) {
			if(KeptAfter[Id]) continue;
			const KindDef &Kind = *Nodes[Id].Kind.Def;
			IndexedKinds[Id] = &Kind;
			const std::vector<Role> &Roles = IndexedRolesOf(Kind);
			IndexedPositionRanges[Id] = {IndexedPositions.size(), Roles.size()};
			for(const Role Wanted : Roles) {
				std::vector<NodeId> &Indexed = RoleNodes[static_cast<size_t>(Wanted)];
				IndexedPositions.push_back(Indexed.size());
				Indexed.push_back(Id);
			}
		}
		HasRoleIdx = true;
		#endif
		// 終了
		return;
	}

	/**
	 * 全役割のインデックスの構築関数
	 * ノード数 N と全所属数 S と固定の役割数 R に対し O(N + S + R)
	 * @throws std::bad_alloc インデックスのメモリーを確保出来ない場合
	 * @throws std::length_error インデックスの上限を超える場合
	 */
	void SyntaxModel::BuildRoleIdx() {
		// 全役割のインデックスの構築
		RoleSet WantedRoles;
		WantedRoles.set();
		BuildRoleIdx(WantedRoles);
		// 終了
		return;
	}

	/**
	 * 正規化の役割インデックスの解放関数
	 * 正規化の後の工程はインデックスを使わない為，メモリーを空けて以後の書換で更新しない
	 */
	void SyntaxModel::ReleaseRoleIdx() {
		// 正規化の役割インデックスの解放
		IndexedRoles.reset();
		std::unordered_map<const KindDef *, std::vector<Role>>().swap(IndexedRoleLists);
		std::vector<std::vector<NodeId>>().swap(RoleNodes);
		std::vector<size_t>().swap(IndexedPositions);
		std::vector<std::pair<size_t, size_t>>().swap(IndexedPositionRanges);
		std::vector<size_t>().swap(PositionBuffer);
		std::vector<const KindDef *>().swap(IndexedKinds);
		HasRoleIdx = false;
		// 終了
		return;
	}

	/**
	 * 予約語から組込の算術型を確認する判定関数
	 * 符号と幅の指定は其の基底型を確認し，別名を組込型の証拠にしない
	 * 基底型の子の探索費用 C と予約語の照合費用 Q に対し O(C + Q)
	 * @param Id 宣言の型のノード
	 * @return 予約語だけから算術型が確定すれば `true`
	 * @throws std::out_of_range 照会する子の識別子がノード表に無い場合
	 */
	bool SyntaxModel::IsBuiltinArithmeticType(const NodeId Id) const {
		// 予約語から組込の算術型を確認する判定
		const bool IsSized = Is(Id, Role::SizedTypeSpecifier);
		const NodeId Base = IsSized ? GetFieldChild(Id, ChildRole::Type) : Id;
		// 基底型を省いた符号・幅の指定，又は予約語の算術型かの返戻
		return IsSized && Base == NoNode ||
		(Is(Base, Role::PrimitiveType) || Is(Base, Role::TypeName)) && Is(Base, Role::BuiltinArithmeticType);
	}

	/**
	 * 後続の宣言の前置の語だけを保護した断片かの判定関数（整形仕様 5.4，8.4）
	 * 終端を持たない語だけの保護本文の直後に宣言・定義が続く断片（アクセス指定の後のラベルを除く）は，其の宣言の前置の語として扱う
	 * 保護本文の長さ B に対し O(B)
	 * @param Id ノード
	 * @return 後続の宣言の前置の語の断片なら `true`
	 * @throws std::out_of_range 識別子がノード表に無い場合
	 */
	bool SyntaxModel::IsLeadingErrorFragment(const NodeId Id) const {
		// 保護領域でない場合の返戻
		if(!Is(Id, Role::Error)) return false;
		std::string_view Text = GetNode(Id).Lexeme;
		Text.remove_suffix(Text.size() - std::min(Text.size(), Text.find_last_not_of(" \t\r\n") + 1));
		// 語だけでない保護本文（実引数を持つ呼出形式のマクロは文と同じ独立した行とする）の返戻
		if(Text.empty() || std::isdigit(static_cast<unsigned char>(Text.front())) || !std::ranges::all_of(Text, IsIdentifierChar)) {
			return false;
		}
		const NodeId Next = GetNextNamedSibling(Id);
		// アクセス指定の後のラベルの語でなく，後続が宣言・定義かの返戻
		return !Is(GetPrevNamedSibling(Id), Role::AccessSection) && Next != NoNode &&
		(Is(Next, Role::Decl) || Is(Next, Role::FunctionDef));
	}

	/**
	 * 除いたノードかの判定関数
	 * @param Id ノード
	 * @return 書換で除いたノード（識別子を再利用しない為にノード表に残る）なら `true`
	 * @throws std::out_of_range 識別子が除去状態の表の範囲外の場合
	 */
	bool SyntaxModel::IsRemovedNode(const NodeId Id) const {
		// 除いたかの返戻
		return KeptAfter.at(Id);
	}

	/**
	 * 名前のテキストの事実の取得関数
	 * 投影済の葉は期待値 O(1)，未確定の部分木はノード数 N とテキスト長 B に対し O(N + B)
	 * @param Id 名前のノード
	 * @return 現在のテキストの非 ASCII とエスケープの開始記号の有無
	 * @throws std::bad_alloc 未確定のテキスト又は走査のメモリーを確保出来ない場合
	 * @throws std::length_error 未確定のテキスト又は走査の要素数上限を超える場合
	 * @throws std::out_of_range ノードがノード表に無い場合
	 */
	NameSpelling SyntaxModel::GetNameSpellingOf(const NodeId Id) const {
		// 名前のテキストの事実の取得
		// 投影済の葉のテキストの事実の返戻
		if(const SyntaxNode &Node = GetNode(Id); Node.Children.empty() && Node.Facts.Spelling) return *Node.Facts.Spelling;
		// 現在の部分木のテキストの事実の返戻
		return ReadNameSpelling(GetText(Id));
	}

	/**
	 * 投影済の識別子の比較用の名前の取得関数
	 * 返戻する名前のバイト数 B に対し O(B)
	 * @param Id 識別子又は名前の位置に在るノード
	 * @return 投影時に確定した比較用の名前
	 * @throws FormatLimitExceeded 投影が比較用の名前を確定しなかったノードの場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 名前のコピー又は前提のメモリーを確保出来ない場合
	 * @throws std::length_error 名前の文字数上限を超える場合
	 * @throws std::out_of_range ノードがノード表に無い場合
	 */
	std::string SyntaxModel::GetCmpName(const NodeId Id) const {
		// 投影済の識別子の比較用の名前の取得
		const std::string_view Name = GetCmpNameView(Id);
		// 比較用の名前の返戻
		return std::string(Name);
	}

	/**
	 * 部分木の最初の字の取得関数
	 * 対象部分木のノード数 N に対し O(N)
	 * @param Id ノードの識別子
	 * @return 最初の字（テキストが無ければ `\0`）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	unsigned char SyntaxModel::GetFirstChar(const NodeId Id) const {
		// 最初の字の返戻
		return GetFirstEdge(Id).Char;
	}

	/**
	 * 部分木の最後の字の取得関数
	 * 対象部分木のノード数 N に対し O(N)
	 * @param Id ノードの識別子
	 * @return 最後の字（テキストが無ければ `\0`）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	unsigned char SyntaxModel::GetLastChar(const NodeId Id) const {
		// 最後の字の返戻
		return GetLastEdge(Id).Char;
	}

	/**
	 * 後のトークンとの間に行の終わりを要する構文かの判定関数（整形仕様 3.1）
	 * 行コメントで終わる逐語の葉で終わる構文の後は，トークンを同じ行へ繋げず，其処で終わる文も一方の読みだけの文末の為に，後の宣言との統合・終端の補足をしない
	 * 対象部分木のノード数 N に対し O(N)
	 * @param Id ノードの識別子
	 * @return 最後のトークンが行コメントで終わる逐語の葉なら `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	bool SyntaxModel::DoesEndWithLineComment(const NodeId Id) const {
		const NodeId Last = GetLastEdge(Id).Leaf;
		// 最後の葉の事実の返戻
		return Last != NoNode && GetNode(Last).Facts.DoesEndWithLineComment;
	}

	/**
	 * 部分木の最後のトークンの役割の判定関数
	 * 対象部分木のノード数 N に対し O(N)
	 * @param Id 部分木のノード
	 * @param Wanted 判定する役割
	 * @return 最後のトークンが役割を持てば `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	bool SyntaxModel::HasLastTokenRole(const NodeId Id, const Role Wanted) const {
		// 最後のトークンの役割の返戻
		return IsEdgeRole(GetLastEdge(Id), Wanted);
	}

	/**
	 * 括弧を開閉するトークンの深さの変化の取得関数
	 * @param Id トークンのノード
	 * @return 開きなら１，閉じなら負の１，其の他なら０
	 */
	int SyntaxModel::GetBracketLeadDelta(const NodeId Id) const {
		// 括弧の先頭に対する差分の照会
		// トークンでない対象の返戻
		if(Id >= Nodes.size() || !Def || !Nodes[Id].Kind.Def || !Nodes[Id].Children.empty()) return 0;
		const KindDef *const Delimiter = Nodes[Id].Facts.GetExtra().DelimiterDef;
		const KindDef *const Token = Delimiter ? Delimiter : Nodes[Id].Facts.TokenDef;
		const RoleSet *const Roles = Token ? &Token->Roles : nullptr;
		// 未登録の綴りの返戻
		if(!Roles) return 0;
		// 同じ集合から開き・閉じの順で判定した深さの変化の返戻
		return Roles->test(static_cast<size_t>(Role::OpeningBracketLead)) ?
		1 :
		Roles->test(static_cast<size_t>(Role::ClosingBracketLead)) ? -1 : 0;
	}

	/**
	 * 文の並びの最後の文の取得関数
	 * 末尾の注記・区切・後送本文の数 S に対し O(S + 1)
	 * @param Id 文を並べるノード
	 * @return 注記と後送本文を除く最後の名前付の子（無ければ無）
	 */
	NodeId SyntaxModel::GetLastStmt(const NodeId Id) const {
		// 文の並びの最後の文の取得
		const std::span<const NodeId> Children = GetChildrenOf(Id);
		for(std::span<const NodeId>::reverse_iterator Child = Children.rbegin(); Child != Children.rend(); ++Child) {
			// 最後の文の返戻
			if(IsNamed(*Child) && !Is(*Child, Role::Comment) && !Is(*Child, Role::DeferredLiteralBody)) return *Child;
		}
		// 文の無い事の返戻
		return NoNode;
	}

	/**
	 * 後の名前付の兄弟の取得関数
	 * 探索する子又は兄弟の数 C に対し O(C)
	 * @param Id ノードの識別子
	 * @return 後の名前付の兄弟（無ければ無）
	 */
	NodeId SyntaxModel::GetNextNamedSibling(const NodeId Id) const {
		// 後の名前付の兄弟の取得
		NodeId Next = GetNextSibling(Id);
		while(Next != NoNode) {
			if(IsNamed(Next)) break;
			Next = GetNextSibling(Next);
		}
		// 後の名前付の兄弟の返戻
		return Next;
	}

	/**
	 * 構文の順でノードの後に続く物の取得関数（整形仕様 8.5）
	 * ノードの後の兄弟（要素の区切のトークンは飛ばす）を，無ければ親の後に続く物を，正規化の後に作ったインデックスから引く
	 * @param Id ノードの識別子
	 * @return 後に続くノード（無ければ無）
	 */
	NodeId SyntaxModel::GetFollowingOf(const NodeId Id) const {
		// 後に続くノードの返戻
		return Id < Following.size() ? Following[Id] : NoNode;
	}

	/**
	 * 原文の順で番号の位置から後に残る最初のノードの番号の取得関数
	 * 投影したノードの番号は原文の前順で，正規化で加えたノードの番号は其の後に続く為，祖先と兄弟を辿らない
	 * 除いた時に求めた番号を辿り，連なる除いたノードを繰り返し走査しない
	 * 辿る番号の数 R に対し O(R)
	 * @param Id 探し始める番号
	 * @return 残る最初のノードの番号（投影したノードに無ければ，其の数以上の番号）
	 */
	NodeId SyntaxModel::GetKeptFrom(NodeId Id) const {
		// 除いたノードの読飛し
		while(Id < ProjectedNodeCount && KeptAfter[Id]) Id = KeptAfter[Id];
		// 残る最初のノードの番号の返戻
		return Id;
	}

	/**
	 * 除くトークンの前の独立コメントの行先の取得関数（整形仕様 8.2）
	 * 原文でトークンの後に続くノードの内，後に残る最初の物の前を選ぶ
	 * 同じ位置へ継続括弧の閉じを補う配置の為に，トークンの前に在った中身も控える
	 * 後に残る最初のノード迄に辿る番号の数 R に対し O(R)
	 * @param Token 除くトークン
	 * @param Default 後に残るノードの無いトークンの行先
	 * @return 独立コメントの行先
	 */
	AnchorTarget SyntaxModel::GetBoundaryAfter(const NodeId Token, const AnchorTarget Default) const {
		// 後に残る最初のノードの前か，既定の行先の選択
		const NodeId Next = GetKeptFrom(Token + 1);
		AnchorTarget Target = Next < ProjectedNodeCount ? AnchorTarget{Next, false} : Default;
		if(Default.IsAfter) Target.Enclosed = Default.Node;
		// 独立コメントの行先の返戻
		return Target;
	}

	/**
	 * 構文の順でノード毎の後に続く物のインデックスの構築関数（整形仕様 8.5）
	 * 正規化の後に根から１度の走査で作り，ドキュメントの同期とコメントの配置が記録毎に祖先を辿らずに引く（整形仕様 10.2）
	 * ノード数 V に対し O(V)
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	void SyntaxModel::BuildFollowingIdx() {
		// 構文の順でノード毎の後に続く物のインデックスの構築
		Following.assign(GetNodeCount(), NoNode);
		for(std::vector<NodeId> Pending{GetRoot()}; !Pending.empty();) {
			const NodeId Parent = Pending.back();
			Pending.pop_back();
			const std::span<const NodeId> Children = GetChildrenOf(Parent);
			// 後の兄弟から順に確定する後続の兄弟の登録（区切の兄弟は除外）
			NodeId Next = Following[Parent];
			for(std::span<const NodeId>::reverse_iterator Child = Children.rbegin(); Child != Children.rend(); ++Child) {
				Following[*Child] = Next;
				if(!Is(*Child, Role::SeparatorToken)) Next = *Child;
				Pending.push_back(*Child);
			}
		}
		// 終了
		return;
	}

	/**
	 * 指定のテキストの無名の子を持つかの判定関数
	 * 子の数 C と照合するテキストの総長 L に対し O(C + L)
	 * @param Id ノードの識別子
	 * @param Token テキスト
	 * @return テキストの一致する無名の子が有れば `true`
	 */
	bool SyntaxModel::HasTokenChild(const NodeId Id, const std::string_view Token) const {
		// 指定のテキストの無名の子を持つかの判定
		// 一致する無名の子の返戻
		for(const NodeId Child : GetChildrenOf(Id)) if(!IsNamed(Child) && GetLexemeOf(Child) == Token) return true;
		// 一致する子の無い事の返戻
		return false;
	}

	/**
	 * 指定の役割の無名の子を持つかの判定関数
	 * 子の数 C と照合するテキストの総長 L に対し O(C + L)
	 * @param Id 親のノード
	 * @param Wanted トークンの役割
	 * @return 役割を持つ無名の子が有れば `true`
	 */
	bool SyntaxModel::HasTokenRoleChild(const NodeId Id, const Role Wanted) const {
		// 役割を持つ無名の子を見付けた場合の返戻
		for(const NodeId Child : GetChildrenOf(Id)) if(!IsNamed(Child) && IsTokenRole(Child, Wanted)) return true;
		// 役割を持つ子が無い事の返戻
		return false;
	}

	/**
	 * 語の意味の綴りの無名の子を持つかの判定関数
	 * 子の数 C と照合するテキストの総長 L に対し O(C + L)
	 * @param Id ノードの識別子
	 * @param Meaning 語の意味
	 * @return 文法が其の意味に定める綴りの無名の子が有れば `true`
	 */
	bool SyntaxModel::HasWordChild(const NodeId Id, const Word Meaning) const {
		// 語の綴りの定義の照会
		// 綴りを持たない意味の語の不在の返戻
		if(Def->Words[static_cast<size_t>(Meaning)].empty()) return false;
		// 語の意味の綴りの無名の子を持つかの判定
		// 一致する無名の子の返戻
		for(const NodeId Child : GetChildrenOf(Id)) if(!IsNamed(Child) && IsWord(Child, Meaning)) return true;
		// 一致する子の無い事の返戻
		return false;
	}

	/**
	 * 波括弧で包んだ文のブロックかの判定関数
	 * @param Node ノード
	 * @return 文を包むブロックの種別で，`{` で始まる物なら `true`
	 */
	bool SyntaxModel::IsBracedBody(const NodeId Node) const {
		// ブロックの種別で波括弧を開くノードかの返戻
		return Is(Node, Role::Block) && Is(GetChild(Node, 0), Role::OpeningBraceToken);
	}

	/**
	 * 列挙子の並びを終えるトークンの判定関数
	 * 記号だけでは通常の文終端と区別出来ない為，文終端のトークンを直接のコンテナーの役割と組にして読む
	 * O(1)
	 * @param Id トークン
	 * @return 列挙子の並びを終え宣言部を始めるトークンなら `true`
	 */
	bool SyntaxModel::IsEnumDeclsLeadToken(const NodeId Id) const {
		// 文終端のトークンと直接のコンテナーの役割を組にした判定の返戻
		return IsTokenRole(Id, Role::StmtTerminatorToken) && Is(GetParentOf(Id), Role::EnumDeclsLeadHost);
	}

	/**
	 * 空の本体を閉じの語と同じ行へ畳むと構文エラーに為るかの判定関数
	 * 見出が式・名前で終わる形 (`class A < B end` / `class << obj end` / `def n end` / `def m a end`) は畳めない
	 * @param Id ノード
	 * @return 閉じの前に区切が要れば `true`
	 * @throws std::out_of_range 照会する子の識別子がノード表に無い場合
	 */
	bool SyntaxModel::ShouldSeparateBeforeClose(const NodeId Id) const {
		// 親クラスと値で開く形は仮引数に関わらず区切を要する事の返戻
		if(GetFieldChild(Id, ChildRole::Superclass) != NoNode || GetFieldChild(Id, ChildRole::Val) != NoNode) return true;
		// メソッド以外は区切を要しない事の返戻
		if(!Is(Id, Role::EndDelimitedMethod)) return false;
		const NodeId Params = GetFieldChild(Id, ChildRole::Params);
		// 括弧で囲んだ仮引数を持つか
		const bool HasParenthesized = Params != NoNode && IsTokenRole(GetChild(Params, 0), Role::OpeningParenToken);
		// 仮引数の括弧を持たない `def` の返戻
		return !HasParenthesized;
	}

	/**
	 * 正規化工程だけの共有事実の更新口
	 * @return 現在の構造に対応する可変の事実
	 */
	NormalizationFacts &SyntaxModel::EditNormalizationFacts() const {
		// 所有する事実の返戻
		return Normalization;
	}

	/**
	 * １対象の枝又は文の値が結果に為るかの判定関数
	 * 読んだ親の連鎖のノードをマーカーし，書換の失効が其の連鎖の控えだけを辿る
	 * 祖先と其の子の総探索量 Q に対し期待値 O(Q + 1)，通常側で同じノードの判定を共有する照会は期待値 O(1)
	 * @param Node 枝を持つ式又は文の並びの文
	 * @return 値が結果として使われる位置なら `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	bool SyntaxModel::IsBranchValUsed(const NodeId Node) const {
		// １対象の枝又は文の値が結果に為るかの判定
		std::vector<NodeId> Path;
		NormalizationFacts::ValFact Fact;
		NodeId Cur = Node;
		std::vector<bool> &Reads = EditNormalizationFacts().ValReads;
		if(Reads.size() < Nodes.size()) Reads.resize(Nodes.size());
		// 照会が読んだノードのマーカー（親の連鎖を連続して読み，書換の失効は其の連鎖だけを辿る）
		const auto Read = [&](const NodeId Id) -> NodeId {
			if(Id != NoNode) Reads[Id] = true;
			// 読んだノードの返戻
			return Id;
		};
		while(Cur != NoNode && Cur != GetRoot() && IsNamed(Read(Cur))) {
			#if !defined(ShaveFormatRefFacts)
			if(const NormalizationFacts::ValFact *const Found = EditNormalizationFacts().ValFacts.Find(Cur)) {
				Fact = *Found;
				break;
			}
			Path.push_back(Cur);
			#endif
			NodeId Holder = Read(GetParentOf(Cur));
			if(Is(Holder, Role::StmtSeq)) {
				const NodeId Parent = GetLastContentChild(Holder) == Cur ? Read(GetParentOf(Holder)) : NoNode;
				// 最後の文でない文と最上位の文の値を使わない場合の終了
				if(Parent == NoNode) break;
				Holder = Parent;
			} else if(!Is(Holder, Role::BodyWrapper)) {
				Fact.IsUsed = true;
				// 値の位置を確定した場合の中断
				break;
			}
			if(Is(Holder, Role::LastValLambda)) {
				Fact.IsUsed = true;
				// ラムダの結果を確定した場合の中断
				break;
			}
			NodeId Branch = Holder;
			if(Is(Holder, Role::BranchBody)) {
				Branch = Read(GetParentOf(Holder));
				// 根の直下の本体の場合の中断
				if(Branch == NoNode) break;
				if(Is(Branch, Role::CaseArm)) Branch = Read(GetParentOf(Branch));
				// 値を持たない本体の場合の中断
				if(Is(Holder, Role::BodyWrapper) && !Is(Branch, Role::ValBranching)) break;
			// 値を持たない境界の場合の中断
			} else if(!Is(Holder, Role::ValTry)) break;
			Cur = Branch;
		}
		#if !defined(ShaveFormatRefFacts)
		for(const NodeId Part : Path) {
			if(NormalizationFacts::ValFact *const Known = EditNormalizationFacts().ValFacts.Find(Part)) *Known = Fact;
			else EditNormalizationFacts().ValFacts.Emplace(Part, NormalizationFacts::ValFact(Fact));
		}
		#endif
		// 現在の規則の評価の値位置の判定の返戻
		return Fact.IsUsed;
	}

	/**
	 * 先頭の語を待機の演算子とも読める後置の式かの判定関数
	 * `await (x)++` を名前 `await` の呼出の増減とする木では，増減の対象は待機の後の `(x)` とも読める
	 * 先頭のトークン迄の深さ H に対し O(H)
	 * @param Id 判定する式
	 * @return 先頭の語が，名前と確定しない待機の語への呼出又は添字なら `true`
	 */
	bool SyntaxModel::HasAwaitLead(NodeId Id) const {
		// 呼出又は添字の先頭の待機の語の探索
		while(GetChildCount(Id)) {
			const NodeId Lead = GetChild(Id, 0);
			if(Is(Id, Role::AwaitNameReceiver) && !Is(Id, Role::MemberExpr) && IsTokenRole(Lead, Role::AwaitKeyword)) {
				// 名前と確定しない語かの返戻
				return !GetNode(Lead).Facts.IsKeywordName;
			}
			Id = Lead;
		}
		// 待機の語で始まらない事の返戻
		return false;
	}

	/**
	 * 値が使われない文の位置かの判定関数
	 * 増減の前置化と其の検査が同じ位置を見る為，判定を此処だけで定める
	 * 断片のエラー領域に接する式は，値の使用をエラーを越えて証明しない（整形仕様 5.4）
	 * カンマで並べた式の右の被演算子は，其の式の使用位置に従う為，右の被演算子で在る間は外側の式へ反復して辿る
	 * 辿る式の子の総数 C，最も外側の式の先頭のトークン迄の深さ H と，値位置の祖先の照会費用 Q に対し O(C + H + Q)
	 * @param Node 判定する式（要素１つの括弧は外側）
	 * @param Parent 式の親
	 * @return 文の位置か `for` の更新の位置なら `true`
	 * @throws std::bad_alloc 値位置の要約又は作業列を確保出来ない場合
	 * @throws std::length_error 要約又は作業列の上限を超える場合
	 * @throws std::out_of_range 照会する子の識別子がノード表に無い場合
	 */
	bool SyntaxModel::IsValUnusedCtx(const NodeId Node, const NodeId Parent) const {
		// 要素１つの括弧を外側へ辿った式（呼出側と同じ外側の括弧）
		const auto OutermostGroup = [this](NodeId Inner) -> NodeId {
			while(
				Is(GetParentOf(Inner), Role::GroupingParen) && GetNamedChildCount(GetParentOf(Inner)) == 1 &&
				GetChildCount(GetParentOf(Inner)) == 3
			) Inner = GetParentOf(Inner);
			// 最外の括弧又は括弧の無い式の返戻
			return Inner;
		};
		NodeId Expr = Node, Host = Parent;
		while(true) {
			// 断片のエラー領域に接する式は，演算子の結合と値の使用をエラーを越えて読む為，使用位置を確定出来ない事の返戻（整形仕様 5.4）
			if(GetNode(Expr).Facts.IsErrorBoundaryToken) return false;
			// 文の式の末尾値は，式の括弧の外側の使用位置へ引き継ぐ
			while(Is(Host, Role::ExprStmt)) {
				NodeId Statement = Host, Body = GetParentOf(Statement);
				while(Is(Body, Role::Labeled) || Is(Body, Role::RequiredStmtSeq)) {
					Statement = Body;
					Body = GetParentOf(Body);
				}
				const NodeId Paren = GetParentOf(Body);
				if(!Is(Body, Role::CompoundBody) || !Is(Paren, Role::ValParens) || GetLastContentChild(Body) != Statement) break;
				Expr = OutermostGroup(Paren);
				Host = GetParentOf(Expr);
			}
			// 使用位置へ引き継いだ式が断片のエラー領域に接する場合と，値を捨てる位置に無い切替規則の場合の返戻
			if(
				GetNode(Expr).Facts.IsErrorBoundaryToken || Is(GetParentOf(Host), Role::ValSwitchRule) &&
				!Is(GetParentOf(GetParentOf(GetParentOf(GetParentOf(Host)))), Role::DiscardedBranchValHost)
			) return false;
			// 値を使わない本体の場合の文列と値位置に依る判定結果の返戻
			if(Is(Host, Role::UnusedValHost)) return !Is(Host, Role::ValStmtSeq) || !IsBranchValUsed(Expr);
			if(Is(Host, Role::BodyWrapper) && GetContentChildCount(Host) == 1 && GetFirstContentChild(Host) == Expr) {
				// 単一文の本体の値を使わない事の返戻
				return !IsBranchValUsed(Expr);
			}
			if(!Is(Host, Role::CommaExpr)) break;
			// カンマで並べた式の左の被演算子の値を捨てる事の返戻
			if(GetLastNamedChild(Host) != Expr) return true;
			NodeId First = Host; // 最も外側のカンマ式の先頭のトークン（内側のカンマ式は，外側の判定に従う）
			Expr = OutermostGroup(Host);
			Host = GetParentOf(Expr);
			if(Is(Host, Role::CommaExpr)) continue;
			while(!GetNode(First).Children.empty()) First = GetNode(First).Children.front();
			// 先頭のトークンがエラー領域に接するカンマ式は，値の使用を確定出来ない事の返戻（整形仕様 5.4）
			if(GetNode(First).Facts.IsErrorBoundaryToken) return false;
		}
		// `for` の更新フィールド（JavaScript，TypeScript では `increment`，複数の式は各々が其のフィールドを持つ）かの返戻
		return Is(Host, Role::CountedLoop) && (HasField(Expr, ChildRole::Update) || HasField(Expr, ChildRole::Increment));
	}

	/**
	 * カンマで並べる宣言の部品の取得関数（整形仕様 6.7）
	 * Go の短い変数宣言と，単独の `var`，`const` の宣言仕様では，名前と初期化子の並びを読む
	 * 其の他は宣言子の開始からカンマで区切った宣言子の並びを読み，並びの外の子を共有する
	 * 名前と初期化子の数が異なる多値初期化と，初期化子も型も無い宣言仕様は，統合・分割しない
	 * 宣言子毎に型が決まる型推論の `var` も，統合・分割しない
	 * Swift の計算型・監視付の宣言等，本体を持つ宣言子も，統合・分割しない
	 * 共有指定にラムダ又は名義型の定義が在る宣言は，分離・統合で型や束縛が変わる為，対象にしない
	 * 共有指定の中又は宣言子の端にディレクティブが在る宣言は，其の境界を跨ぐ為，統合・分割しない
	 * 共有指定に未展開のマクロが在る宣言と，始まりを確定出来ない宣言は，複製・統合で展開の効果の回数と範囲が変わり得る為，統合・分割しない（整形仕様 2.1）
	 * 宣言のノード数 N と共有指定のテキスト総長 L に対し O(N + L)
	 * @param Node 宣言
	 * @param NeedsKey 宣言同士の比較キーを作るか（型・束縛の検査と部品の結果は変えない）
	 * @return 宣言の部品（カンマで並べない宣言・エラーを含む宣言は無）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードの識別子がノード表に無い場合
	 */
	std::optional<CommaDecl> SyntaxModel::GetCommaDeclOf(const NodeId Node, const bool NeedsKey) const {
		// カンマで並べる宣言の部品の取得
		const SyntaxModel &Syntax = *this;
		// カンマで併記出来ない宣言又はエラーを含む宣言の返戻
		if(
			!Syntax.Is(Node, Role::CommaDecl) || Syntax.GetNode(Node).Facts.Has(ConstraintKind::ContainsError) ||
			Syntax.GetNode(Node).Facts.Has(ConstraintKind::AmbiguousDecl) || Syntax.HasOpenStart(Node)
		) return std::nullopt;
		CommaDecl Found{Node};
		// 並びのノードの最初の要素の子から `,` で区切った要素（要素に含める子が続く限り）の追加
		const auto AddList =
		[&Syntax, &Found]<class Function>(const NodeId Host, const NodeId First, const Function &IsItemPiece) -> void {
			// 宣言リストの部品の準備
			DeclList List{Host, {{}}};
			if(const CanonicalForm *const Form = Syntax.GetFormOf(Host, FormOperation::GeneratedLexemes)) {
				List.SeparatorField = Form->GetPartOf(FormPartRole::Separator)->Field;
			}
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Host);
			const uint32_t Count = static_cast<uint32_t>(Children.size());
			for(uint32_t Idx = Syntax.GetNode(First).Idx; Idx < Count; ++Idx) {
				if(const NodeId Child = Children[Idx]; Syntax.IsTokenRole(Child, Role::CommaToken)) List.Items.emplace_back();
				else if(IsItemPiece(Child)) List.Items.back().push_back(Child);
				else break;
			}
			Found.Lists.push_back(std::move(List));
			// 終了
			return;
		};
		// 宣言の名前付の部品かの判定
		const auto IsNamedPiece = [&Syntax](const NodeId Child) -> bool {
			// 名前付の子かの返戻
			return Syntax.IsNamed(Child);
		};
		const NodeId Left = Syntax.GetFieldChild(Node, ChildRole::Left);
		NodeId Spec = NoNode;
		// 左辺を持たない宣言だけ，唯一の名前付の子を宣言仕様として照会する
		if(Left == NoNode) {
			for(const NodeId Child : Syntax.GetChildrenOf(Node)) {
				if(!Syntax.IsNamed(Child)) continue;
				if(Spec != NoNode) {
					Spec = NoNode;
					break;
				}
				Spec = Child;
			}
			if(Syntax.Is(Spec, Role::DeclaratorHead) || Syntax.Is(Spec, Role::DeclaratorItem)) Spec = NoNode;
			// 宣言子を持たず，カンマだけで区切った名前を直に並べる宣言（Go の構造体のフィールド `X, Y int`）は，宣言自身を宣言仕様として名前の並びを読む
			if(Spec == NoNode) {
				uint32_t NameCnt = 0;
				bool IsListEnd = false, IsNameList = true;
				for(const NodeId Child : Syntax.GetChildrenOf(Node)) {
					if(
						Syntax.HasField(Child, ChildRole::Declarator) || Syntax.Is(Child, Role::DeclaratorItem) ||
						Syntax.Is(Child, Role::DeclaratorHead)
					) IsNameList = false;
					else if(Syntax.HasField(Child, ChildRole::Name)) {
						IsNameList &= !IsListEnd;
						++NameCnt;
					} else if(NameCnt && !Syntax.IsTokenRole(Child, Role::CommaToken)) IsListEnd = true;
				}
				if(IsNameList && NameCnt > 1) Spec = Node;
			}
		}
		if(Left != NoNode) {
			AddList(Left, Syntax.GetNamedChild(Left, 0), IsNamedPiece);
			const NodeId Right = Syntax.GetFieldChild(Node, ChildRole::Right);
			AddList(Right, Syntax.GetNamedChild(Right, 0), IsNamedPiece);
		} else if(const NodeId Name = Syntax.GetFieldChild(Spec, ChildRole::Name); Name != NoNode) {
			AddList(
				Spec,
				Name,
				[&Syntax](const NodeId Child) -> bool {
					// 名前のフィールドの子かの返戻
					return Syntax.HasField(Child, ChildRole::Name);
				}
			);
			const NodeId Vals = Syntax.GetFieldChild(Spec, ChildRole::Val);
			// 初期化子も型も無い仕様の返戻
			if(Vals == NoNode && Syntax.GetFieldChild(Spec, ChildRole::Type) == NoNode) return std::nullopt;
			if(Vals != NoNode) AddList(Vals, Syntax.GetNamedChild(Vals, 0), IsNamedPiece);
		} else {
			// 宣言の中の変数の宣言 (C#) か宣言自身
			NodeId Host = Node;
			for(const NodeId Child : Syntax.GetChildrenOf(Node)) if(Host == Node && Syntax.Is(Child, Role::CommaDecl)) Host = Child;
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Host);
			const std::span<const NodeId>::iterator Head = std::ranges::find_if(
				Children,
				[&Syntax](const NodeId Child) -> bool {
					// 宣言子のフィールドの子か宣言子を始めるノードかの返戻
					return Syntax.HasField(Child, ChildRole::Declarator) || Syntax.Is(Child, Role::DeclaratorItem) ||
					Syntax.Is(Child, Role::DeclaratorHead);
				}
			);
			// 宣言子の無い宣言と型推論の `var` の返戻
			if(Head == Children.end() || Syntax.IsWord(Syntax.GetFieldChild(Host, ChildRole::Type), Word::InferredType)) {
				// 並べる宣言子が無い事の返戻
				return std::nullopt;
			}
			AddList(
				Host,
				*Head,
				[&Syntax](const NodeId Child) -> bool {
					// 終端の前の子かの返戻
					return !Syntax.IsTokenRole(Child, Role::StmtTerminatorToken);
				}
			);
		}
		// 宣言子毎に分けれない部品かの判定
		const auto IsIndivisible = [&Syntax](const NodeId Piece) -> bool {
			// 部品の先頭又は末尾の端がディレクティブかの判定
			const auto HasDirectiveEdge = [&Syntax, Piece](const bool IsLast) -> bool {
				NodeId Edge = Piece;
				while(Edge != NoNode && !BodyStructure::IsDirective(Syntax, Edge)) {
					const uint32_t Count = Syntax.GetChildCount(Edge);
					Edge = Count ? Syntax.GetChild(Edge, IsLast ? Count - 1 : 0) : NoNode;
				}
				// ディレクティブに達したかの返戻
				return Edge != NoNode;
			};
			// 本体のブロックか，宣言子の間の境界に接するディレクティブを持つかの返戻
			return Syntax.Is(Piece, Role::IndentContainer) || HasDirectiveEdge(false) || HasDirectiveEdge(true);
		};
		// 全ての並びの要素の走査
		for(const DeclList &List : Found.Lists) for(const std::vector<NodeId> &Item : List.Items) {
			// 空の要素（末尾のカンマ）と，本体又はディレクティブを持つ宣言子の返戻
			if(Item.empty() || std::ranges::any_of(Item, IsIndivisible)) return std::nullopt;
		}
		// 名前と初期化子の数の異なる宣言の返戻
		if(Found.Lists.size() > 1 && Found.Lists[0].Items.size() != Found.Lists[1].Items.size()) return std::nullopt;
		// 並びの所有者の照会（宣言子だけ，又は名前と初期化子の２つの並び）
		// 宣言が持つ並びは２つ以下の為 O(1)
		// @param Host 並びを所有するノード
		// @return 並びの位置（共有部なら負）
		const auto GetListIdx = [&Found](const NodeId Host) -> int32_t {
			// 宣言リストの位置の探索
			// 同じ所有者の並びの返戻
			for(size_t Idx = 0; Idx < Found.Lists.size(); ++Idx) if(Found.Lists[Idx].Host == Host) return static_cast<int32_t>(Idx);
			// 共有指定の所有者の返戻
			return -1;
		};
		// 宣言種別と共有指定の構造の比較値
		if(NeedsKey) Found.Key.push_back({Syntax.GetNode(Node).Kind.Def});
		// 宣言の共有指定の構造の追加
		const auto CanAppendShape = [&Syntax, &Found, NeedsKey](const NodeId Part) -> bool {
			// 共有指定の構造の収集
			std::vector<NodeId> Pending{Part};
			while(!Pending.empty()) {
				const NodeId CurIdentifier = Pending.back();
				Pending.pop_back();
				const SyntaxNode &Cur = Syntax.GetNode(CurIdentifier);
				// 共有指定のコピー又は統合で型や束縛が変わる定義と，コピー出来ないディレクティブの場合の返戻
				if(
					Syntax.Is(CurIdentifier, Role::LambdaExpr) || Syntax.HasField(CurIdentifier, ChildRole::Body) &&
					(Syntax.Is(Cur.Parent, Role::ClassLike) || Syntax.Is(Cur.Parent, Role::EnumSpecifier)) ||
					BodyStructure::IsDirective(Syntax, CurIdentifier)
				) return false;
				if(NeedsKey) {
					Found.Key.push_back(
						{Cur.Kind.Def, std::string_view(Cur.Lexeme), Cur.Facts.Meanings, static_cast<uint32_t>(Cur.Children.size()), Cur.Fields}
					);
				}
				Pending.insert(Pending.end(), Cur.Children.rbegin(), Cur.Children.rend());
			}
			// 型と束縛を保つ共有指定の返戻
			return true;
		};
		// 並びのノードと共有部の原文順の収集
		struct DeclFrame {
			NodeId Node; // 走査する所有者
			size_t NextChild; // 次の子の位置
			int32_t List; // 所有する並び（共有部なら負）
			uint32_t Item = 0; // 次の宣言子又は初期化子の番号
			size_t Piece = 0; // 要素内の次の部品の番号
			NodeId PreviousPiece = NoNode; // 直前に消費した部品
		};
		std::vector<DeclFrame> Pending{{Node, 0, GetListIdx(Node)}};
		while(!Pending.empty()) {
			DeclFrame &Frame = Pending.back();
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Frame.Node);
			if(Frame.NextChild == Children.size()) {
				if(Frame.List > -1 && !Found.Pieces.empty()) Found.Lists[static_cast<size_t>(Frame.List)].LastPiece = Found.Pieces.size() - 1;
				Pending.pop_back();
				continue;
			}
			const NodeId Child = Children[Frame.NextChild++];
			if(const int32_t List = GetListIdx(Child); Child != Frame.Node && List > -1) {
				Pending.push_back({Child, 0, List});
				continue;
			}
			// 各並びの既知の子順を消費し，部品の再識別用の表を作らない
			if(Frame.List > -1) {
				const DeclList &List = Found.Lists[static_cast<size_t>(Frame.List)];
				const NodeId NextPiece = Frame.Item < List.Items.size() ? List.Items[Frame.Item][Frame.Piece] : NoNode;
				if(Child == NextPiece) {
					Found.Pieces.push_back({Child, Frame.List, Frame.Item});
					Frame.PreviousPiece = Child;
					if(++Frame.Piece == List.Items[Frame.Item].size()) {
						Frame.Piece = 0;
						++Frame.Item;
					}
					continue;
				}
				// 前後が要素の部品であるカンマだけを共有指定から除く
				if(
					Syntax.IsTokenRole(Child, Role::CommaToken) && Frame.PreviousPiece != NoNode &&
					Frame.PreviousPiece == Syntax.GetPrevSibling(Child) && NextPiece != NoNode && NextPiece == Syntax.GetNextSibling(Child)
				) continue;
			}
			Found.Pieces.push_back({Child});
			// 文末の明示的な区切は，共有する宣言の構文を変えない為，比較キーに含めない
			if(Syntax.IsTokenRole(Child, Role::StmtTerminatorToken) && Syntax.GetNextSibling(Child) == NoNode) continue;
			// 型と束縛を保てない共有指定の返戻
			if(!CanAppendShape(Child)) return std::nullopt;
		}
		for(const DeclPiece &Piece : Found.Pieces) {
			const SyntaxFacts &Facts = Syntax.GetNode(Piece.Node).Facts;
			// 共有する指定子に，宣言子の間で共有出来ない型又は型の外の未展開のマクロが在る宣言の返戻
			if(
				Piece.List < 0 && (
					Facts.Has(ConstraintKind::DeclaratorMacro) ||
					Facts.Has(ConstraintKind::MacroBinding) && !Syntax.HasField(Piece.Node, ChildRole::Type)
				)
			) return std::nullopt;
		}
		// 共有する指定子と最初の宣言子の境界が確定しない宣言の返戻
		if(HasUncertainDeclarator(Found)) return std::nullopt;
		// 宣言の部品の返戻
		return Found;
	}

	/**
	 * 最初の宣言子の名前を，未展開のマクロと区別出来ない宣言かの判定関数
	 * 宣言の分離と統合は共有する指定子の掛かる範囲を変える為，指定子と最初の宣言子の境界が確定しなければ意味を保てない（整形仕様 2.1，6.7）
	 * 添字の前と仮引数の前の最後の名前は宣言子で，ポインターの演算子と囲みの前の名前は全て指定子である
	 * 名前だけの仮引数の後の名前は，宣言子とも後置のマクロとも読める
	 * 最初の宣言子のノード数 N に対し O(N)
	 * @param Decl カンマで並べる宣言の部品（共有する指定子は未展開のマクロを型にだけ持つ）
	 * @return 型と宣言子の名前の外に，マクロに為り得る名前が余るか
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードの識別子がノード表に無い場合
	 */
	bool SyntaxModel::HasUncertainDeclarator(const CommaDecl &Decl) const {
		// 宣言子の名前の数と，其の中のマクロに為り得る名前の有無
		uint32_t Count = 0;
		bool HasMacro = false;
		const auto HasCertainParams = [this](const NodeId Function) -> bool {
			// マクロの実引数と読めない仮引数の探索の返戻
			return HasChildMatching(
				*this,
				GetFirstNamedChildWithRole(Function, Role::DeclaratorParams),
				[this](const NodeId Param) -> bool {
					const NodeId ParamType = GetFieldChild(Param, ChildRole::Type);
					// 名前以外の型，型の前の指定子又は型の後の名前を持つ仮引数かの返戻
					return ParamType != NoNode && (
						GetChild(Param, 0) != ParamType || Is(GetFieldChild(Param, ChildRole::Declarator), Role::Identifier) ||
						!IsAny(ParamType, {Role::TypeName, Role::QualifiedIdentifier, Role::TemplateInstantiationType})
					);
				}
			);
		};
		const std::vector<NodeId> &First = Decl.Lists.front().Items.front();
		std::vector<NodeId> Pending(First.rbegin(), First.rend());
		while(!Pending.empty()) {
			const NodeId Part = Pending.back();
			Pending.pop_back();
			if(Is(Part, Role::DeclaratorParams)) continue;
			// 前の名前の役割が決まる宣言子の返戻
			if(
				IsAny(Part, {Role::PtrDeclarator, Role::RefDeclarator, Role::ParenthesizedDeclarator, Role::QualifiedIdentifier}) ||
				Is(Part, Role::ArrayDeclarator) && !Is(GetChild(Part, 0), Role::FunctionDeclarator) ||
				Is(Part, Role::FunctionDeclarator) && HasCertainParams(Part)
			) return false;
			const std::span<const NodeId> Children = GetChildrenOf(Part);
			// 仮引数の後に宣言子とも読める名前が続く宣言の返戻
			if(Is(Part, Role::FunctionDeclarator) && !Children.empty() && Is(Children.back(), Role::Identifier)) return true;
			if(!Children.empty()) {
				Pending.insert(Pending.end(), Children.rbegin(), Children.rend());
				continue;
			}
			const bool IsMacro = GetNode(Part).Facts.Has(ConstraintKind::MacroBinding);
			if(!IsMacro && !IsAny(Part, {Role::Identifier, Role::FieldName, Role::TypeName})) break;
			HasMacro = HasMacro || IsMacro;
			++Count;
		}
		// 宣言子の名前の外に，マクロに為り得る名前が余るかの返戻
		return HasMacro && Count > 1;
	}

	/**
	 * 別の宣言へ分けると宣言と読めない宣言子を持つかの判定関数（整形仕様 6.7）
	 * 宣言子の数 D に対し O(D)
	 * @param Decl カンマで並べる宣言の部品
	 * @return 型の名前だけを前に置くと，呼出又は関数の宣言子と読まれる宣言子が在れば `true`
	 * @throws std::out_of_range 照会するノードの識別子がノード表に無い場合
	 */
	bool SyntaxModel::HasInseparableDeclarator(const CommaDecl &Decl) const {
		// 単独では曖昧な宣言子の有無の返戻
		return std::ranges::any_of(
			Decl.Lists.front().Items,
			[this](const std::vector<NodeId> &Item) -> bool {
				// 宣言子の先頭の事実の返戻
				return GetNode(Item.front()).Facts.Has(ConstraintKind::AmbiguousDecl);
			}
		);
	}

	/**
	 * 宣言子毎の後続から借りる型注釈の取得関数（整形仕様 6.7，構文正規化の宣言の分離と行分割の宣言の分割で共有する）
	 * 初期値も型注釈も無い宣言子は，初期値を持つ宣言子を挟まない後続の最初の宣言子の型注釈を共有する
	 * 型注釈を貸すのは初期値の無い宣言子だけで，初期値と型注釈を持つ宣言子の前の宣言子は型注釈を借りない
	 * 並びの子の数 N に対し O(N)
	 * @param List 宣言子の並び
	 * @return 宣言子毎の借りる型注釈（借りなければ無，文法が後続の型注釈を共有しなければ空）
	 * @throws std::bad_alloc 結果のメモリーを確保出来ない場合
	 * @throws std::length_error 結果の要素数が上限を超える場合
	 * @throws std::out_of_range 照会するノードの識別子がノード表に無い場合
	 */
	std::vector<NodeId> SyntaxModel::GetInheritedTypesOf(const DeclList &List) const {
		// 後続の型注釈を共有しない文法の返戻
		if(!GetRules().HasBackwardBindingTypeAnnotation) return {};
		// 後の宣言子から辿った，借りる型注釈の記録
		std::vector<NodeId> Result(List.Items.size(), NoNode);
		NodeId FollowingType = NoNode;
		for(size_t Item = List.Items.size(); Item--;) {
			NodeId Annotation = NoNode;
			bool HasVal = false;
			for(const NodeId Piece : List.Items[Item]) {
				if(Is(Piece, Role::TypeAnnotation)) Annotation = Piece;
				HasVal |= HasField(Piece, ChildRole::Val);
			}
			if(HasVal) FollowingType = NoNode;
			else if(Annotation != NoNode) FollowingType = Annotation;
			else Result[Item] = FollowingType;
		}
		// 宣言子毎の借りる型注釈の返戻
		return Result;
	}

	/**
	 * 現在の親子構造の根の共有取得関数
	 * 未取得の祖先数 H と表の追加数 N に対し O(H + N)，再照会は O(1)
	 * @param Node 所属を調べるノード
	 * @return 未接続の部分木も区別した根
	 * @throws std::bad_alloc 所属のメモリーを確保出来ない場合
	 * @throws std::length_error 所属の上限を超える場合
	 */
	NodeId SyntaxModel::GetTreeRoot(const NodeId Node) const {
		// 根の照会表の準備
		if(TreeRoots.size() < GetNodeCount()) TreeRoots.resize(GetNodeCount(), NoNode);
		NodeId Tree = NoNode;
		for(NodeId Up = Node; Up != NoNode; Up = GetParentOf(Up)) {
			if(TreeRoots[Up] != NoNode) {
				Tree = TreeRoots[Up];
				break;
			}
			Tree = Up;
		}
		// 記録済の祖先の手前迄の未取得の祖先への根の記録
		for(NodeId Up = Node; Up != NoNode && TreeRoots[Up] == NoNode; Up = GetParentOf(Up)) TreeRoots[Up] = Tree;
		// 現在の親子構造の根の返戻
		return Tree;
	}

	/**
	 * 現在の構文順の共有区間の取得関数
	 * 採番又は修復の費用 Q に対し O(Q + 1)，更新の無い再照会は O(1)
	 * @param Node 接続済のノード
	 * @return 前順と後順の番号（子孫の前順は其の間に在る）
	 * @throws FormatLimitExceeded 採番の容量を超える場合
	 * @throws std::bad_alloc 採番の作業列を確保出来ない場合
	 * @throws std::length_error 採番の作業列の上限を超える場合
	 * @throws std::out_of_range ノードが表に無い場合
	 */
	std::pair<uint64_t, uint64_t> SyntaxModel::GetOrderRange(const NodeId Node) const {
		// 確定済の順序区間の取得
		EnsureOrder();
		const SyntaxNode &Record = GetNode(Node);
		// 同じモデルで共有する現在の区間の返戻
		return {Record.OrderFirst, Record.OrderLast};
	}

	/**
	 * ノードが部分木に含まれるかの判定関数
	 * 所属の初回収集量 H と採番・修復費用 Q に対し O(H + Q + 1)，接続済の再照会は O(1)
	 * @param Ancestor 部分木の根
	 * @param Node ノード
	 * @return ノードが根自身か其の子孫なら `true`
	 * @throws std::bad_alloc 所属又は採番の作業列を確保出来ない場合
	 * @throws std::length_error 所属又は採番の作業列の上限を超える場合
	 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
	 */
	bool SyntaxModel::HasNodeWithin(const NodeId Ancestor, const NodeId Node) const {
		// 空の部分木又は名前は何も含まない事の返戻
		if(Ancestor == NoNode || Node == NoNode) return false;
		// 根自身を含む事の返戻
		if(Ancestor == Node) return true;
		#if !defined(ShaveFormatRefFacts)
		const NodeId Tree = GetTreeRoot(Node);
		// 異なる部分木へ属するノードの返戻
		if(Tree != GetTreeRoot(Ancestor)) return false;
		if(Tree == Root) {
			const std::pair<uint64_t, uint64_t> Range = GetOrderRange(Ancestor);
			// 共有する構文順の位置の取得
			const uint64_t First = Nodes[Node].OrderFirst;
			// 区間に含まれるかの返戻
			return Range.first < First && First < Range.second;
		}
		#endif
		// 構築中の未接続の部分木と，独立した基準側は親子関係を直接読む
		// 構築中の部分木の祖先に届いた事の返戻
		for(NodeId Up = GetParentOf(Node); Up != NoNode; Up = GetParentOf(Up)) if(Up == Ancestor) return true;
		// 部分木の外の返戻
		return false;
	}

	/**
	 * 部分木のコピーの生成ノードの取得関数
	 * 宣言の分割で共有する型・修飾を各宣言へコピーする（コピーはアンカーを持たない）
	 * 子孫は計画の先の操作で変わり得る為，生成ノードを追加する時に其の時点の部分木からコピーする
	 * コピーする根のトークン・境界のバイト数 B に対し O(B)
	 * @param Target コピーする部分木の根
	 * @return 種別・フィールド・テキスト・構文事実をコピーした，子を指定しない生成ノード
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードの識別子がノード表に無い場合
	 */
	GeneratedNode SyntaxModel::CopyOf(const NodeId Target) const {
		// 部分木の根のコピーの準備
		const SyntaxNode &Node = GetNode(Target);
		GeneratedNode Copy{{}, Node.Kind.IsNamed(), {}, Node.Fields, NoNode, std::string(Node.Lexeme), GetGenerationPartOf(Target)};
		Copy.Facts = Node.Facts;
		Copy.Src = Target;
		// コピーの返戻
		return Copy;
	}

	/**
	 * 構文の順で前に在るかの判定関数
	 * 共通の祖先の下の子の位置で比べ，祖先は子孫より前とする
	 * 更新済なら O(1)，未反映の変更は影響部分木だけを更新する
	 * @param Lhs 左のノード
	 * @param Rhs 右のノード
	 * @return `Lhs` が `Rhs` より前に始まれば `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	bool SyntaxModel::IsBefore(const NodeId Lhs, const NodeId Rhs) const {
		// 同じノードと空のノードは前に無い事の返戻
		if(Lhs == Rhs || Lhs == NoNode || Rhs == NoNode) return false;
		#if defined(ShaveFormatRefFacts)
		// 根からノード迄の経路
		const auto PathOf = [this](NodeId Node) -> std::vector<NodeId> {
			// 祖先の経路の収集
			std::vector<NodeId> Path;
			for(; Node != NoNode; Node = GetParentOf(Node)) Path.push_back(Node);
			std::reverse(Path.begin(), Path.end());
			// 経路の返戻
			return Path;
		};
		const std::vector<NodeId> Left = PathOf(Lhs), Right = PathOf(Rhs);
		// 共通の祖先と分岐位置の比較
		size_t Depth = 0;
		while(Depth < Left.size() && Depth < Right.size() && Left[Depth] == Right[Depth]) ++Depth;
		// 一方が他方の祖先なら祖先が前である事の返戻
		if(Depth == Left.size() || Depth == Right.size()) return Depth == Left.size();
		// 分かれた子の位置の比較の返戻
		return Nodes[Left[Depth]].Idx < Nodes[Right[Depth]].Idx;
		#else
		EnsureOrder();
		// 前順の番号の比較の返戻
		return Nodes[Lhs].OrderFirst < Nodes[Rhs].OrderFirst;
		#endif
	}

	/**
	 * 分岐の真枝の取得関数
	 * @param Id 分岐のノード
	 * @return `consequence` の子（無ければ `body` の子）
	 * @throws std::out_of_range 照会する子の識別子がノード表に無い場合
	 */
	NodeId SyntaxModel::GetIfConsequence(const NodeId Id) const {
		// 分岐の真枝の取得
		const NodeId Consequence = GetFieldChild(Id, ChildRole::Consequence);
		// 真枝の返戻
		return Consequence == NoNode ? GetFieldChild(Id, ChildRole::Body) : Consequence;
	}

	/**
	 * 親の中の真枝かの判定関数
	 * 条件付前処理全体が真枝の場合を除き，見出の連鎖の中の真枝も数える
	 * 親の子の数 C に対し O(C + 1)
	 * @param Id 分岐又は条件付前処理の枝の子
	 * @return `consequence` の子（親が其れを持たなければ `body` の子）なら `true`
	 * @throws std::out_of_range 照会する子の識別子がノード表に無い場合
	 */
	bool SyntaxModel::IsIfConsequence(const NodeId Id) const {
		const NodeId Parent = GetParentOf(Id);
		const NodeId Owner = GetConstructOf(Parent);
		// 条件付前処理全体が真枝なら，各枝の文を重ねて真枝としない
		if(Owner != Parent && Is(GetIfConsequence(Owner), Role::PreprocBranch)) return false;
		// 分岐の真枝のフィールドの子かの返戻
		return (
			HasField(Id, ChildRole::Consequence) || HasField(Id, ChildRole::Body) && GetFieldChild(Parent, ChildRole::Consequence) == NoNode
		) && Is(Owner, Role::If);
	}

	/**
	 * 条件付前処理の枝の中の真枝の取得関数
	 * 見出から `else` 迄を枝が持つ分岐は，枝毎に真枝を持つ
	 * 分岐と枝の子の総数 C に対し O(C)
	 * @param Id 分岐のノード
	 * @param Hosts 調べた枝の格納先
	 * @return 枝の中の真枝（枝の中に無ければ空）
	 * @throws std::bad_alloc 並びのメモリーを確保出来ない場合
	 * @throws std::length_error 並びの要素数上限を超える場合
	 * @throws std::out_of_range 照会する子の識別子がノード表に無い場合
	 */
	std::vector<NodeId> SyntaxModel::GetBranchedConsequences(const NodeId Id, std::vector<NodeId> *const Hosts) const {
		// 分岐とネストした枝の子の分類
		std::vector<NodeId> Local, Found;
		std::vector<NodeId> &Branches = Hosts ? *Hosts : Local;
		const auto Read = [&](const NodeId Host) -> void {
			for(const NodeId Child : GetChildrenOf(Host)) {
				if(Is(Child, Role::PreprocBranch)) Branches.push_back(Child);
				else if(Host != Id && IsIfConsequence(Child)) Found.push_back(Child);
			}
			// 終了
			return;
		};
		Read(Id);
		for(size_t Idx = 0; Idx < Branches.size(); ++Idx) Read(Branches[Idx]);
		// 枝の中の真枝の返戻
		return Found;
	}

	/**
	 * 条件付前処理の枝を囲む構文の取得関数
	 * 分岐の見出・真枝を枝の中に持つ文法では，枝の子の位置を其の外の構文で決める
	 * O(1)
	 * @param Id ノード
	 * @return 条件付前処理の枝なら其れを囲む構文，其の他は元のノード
	 */
	NodeId SyntaxModel::GetConstructOf(NodeId Id) const {
		// 最外の枝の現在の親又は元の構文の返戻
		return Is(Id, Role::PreprocBranch) ? GetParentOf(GetNode(Id).Facts.GetExtra().BranchRoot) : Id;
	}

	/**
	 * 移譲の連鎖の合成関数（整形仕様 8.2）
	 * 適用順の逆から，アンカーの置方と文中かの組毎に，後続の移譲で確定した行先を読む
	 * 同じ元を再び移す場合も，其の移譲より後の対応を読んでから６通りの対応を一括で置換する
	 * 移譲の数 T に対し期待値 O(T)
	 * @throws std::bad_alloc アンカーのメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	void RewriteTrace::Compose() {
		// 移譲の連鎖の合成
		Moves.clear();
		// 移譲毎に置方と文中かの６通りを登録する為，登録の途中で表を組み直さない様に先に確保する
		if(Transfers.size() > Moves.max_size() / 6) throw std::length_error("anchor moves exceed the element limit");
		Moves.reserve(6 * Transfers.size());
		// 置方から１回の移譲の行先を選ぶ
		const auto TargetOf = [](const AnchorTransfer &Transfer, const AnchorSide Side, const bool IsInline) -> const AnchorTarget & {
			// 内部の行先の返戻
			if(Side == AnchorSide::Inside) return Transfer.Inner;
			const std::optional<AnchorTarget> &Inline = Side == AnchorSide::Before ? Transfer.InlineLeading : Transfer.InlineTrailing;
			// 文中のコメントの行先の返戻
			if(IsInline && Inline) return *Inline;
			// 先行か末尾の行先の返戻
			return Side == AnchorSide::Before ? Transfer.Leading : Transfer.Trailing;
		};
		for(
			std::vector<AnchorTransfer>::const_reverse_iterator Transfer = Transfers.rbegin();
			Transfer != Transfers.rend();
			++Transfer
		) {
			std::array<AnchorMove, 6> Arrivals;
			size_t Idx = 0;
			for(const AnchorSide Side : {AnchorSide::Before, AnchorSide::After, AnchorSide::Inside}) {
				for(const bool IsInline : {false, true}) {
					AnchorMove Move{Transfer->From, Side};
					const AnchorTarget &Target = TargetOf(*Transfer, Side, IsInline);
					Move.Node = Target.Node;
					Move.IsAfterOpening = Target.IsAfterOpening;
					Move.Head = Target.Head;
					Move.Enclosed = Target.Enclosed;
					// 括弧の中身の，後続の移譲で確定した行先
					if(
						const std::unordered_map<uint64_t, AnchorMove>::const_iterator Content =
						Moves.find(GetMoveKey(Target.Enclosed, AnchorSide::After, false));
						Target.Enclosed != NoNode && Content != Moves.end()
					) Move.Enclosed = Content->second.Side == AnchorSide::After ? Content->second.Node : NoNode;
					if(Target.Node != NoNode) {
						if(Target.IsEmptyBody) {
							Move.Side = IsInline ? AnchorSide::Inside : AnchorSide::Before;
							if(IsInline) Move.Reset = TokenReset::AllInsideAnchor;
							else Move.IsEmptyBody = true;
						} else switch(Side) {
						case AnchorSide::Before:
						case AnchorSide::After:
							Move.Side = Target.IsAfter ? AnchorSide::After : AnchorSide::Before;
							break;
						case AnchorSide::Inside:
							break;
						}
						if(
							const std::unordered_map<uint64_t, AnchorMove>::const_iterator Following =
							Moves.find(GetMoveKey(Move.Node, Move.Side, IsInline));
							Following != Moves.end()
						) {
							const AnchorMove &Final = Following->second;
							Move.Node = Final.Node;
							Move.Side = Final.Side;
							Move.IsEmptyBody |= Final.IsEmptyBody;
							Move.IsAfterOpening |= Final.IsAfterOpening;
							if(Final.Head != NoNode) Move.Head = Final.Head;
							if(Move.Enclosed == NoNode) Move.Enclosed = Final.Enclosed;
							if(Final.Reset != TokenReset::Preserve) Move.Reset = Final.Reset;
						}
					}
					Arrivals[Idx++] = Move;
				}
			}
			Idx = 0;
			for(const AnchorSide Side : {AnchorSide::Before, AnchorSide::After, AnchorSide::Inside}) {
				for(const bool IsInline : {false, true}) Moves.insert_or_assign(GetMoveKey(Transfer->From, Side, IsInline), Arrivals[Idx++]);
			}
		}
		std::vector<AnchorTransfer>().swap(Transfers);
		// 終了
		return;
	}

	/**
	 * 書換の計画の適用関数
	 * 操作を順に適用し，除いたノードのアンカーの行先と変更したノードを記録する（再解析しない，整形仕様 4.4，6.1）
	 * 失効・書換・役割更新・アンカー移譲の総量 Q に対し O(Q)
	 * @param Plan 書換の計画
	 * @return アンカーの移譲の記録
	 * @throws FormatLimitExceeded 文法が生成する種別を持たない場合，又は出力の大きさの上限を超える場合
	 * @throws std::out_of_range 計画がノード表に無いノードを指す場合
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	RewriteTrace SyntaxModel::Apply(const RewritePlan &Plan) {
		// 書換の計画の適用
		// 入れ子の型のコピーは段毎に倍に為り得る為，木を組む前に出力の大きさの上限と照合する（整形仕様 10.1）
		if(Plan.MinOutputSize > MaxInputBytes) throw FormatLimitExceeded("output exceeds size limit");
		if(!SourceReaders.empty()) RewriteSourceOwners.emplace();
		try {
			InvalidateFacts(Plan);
			// 前の計画の記録だけを１つずつ消し，大きな計画で増えた桶の全体を計画毎に消し直さない（桶の数は `clear` と同じく保つ）
			LastTouched.erase(LastTouched.begin(), LastTouched.end());
			RewriteTrace Trace;
			bool HasChildAssembly = false;
			for(const RewriteStep &Step : Plan.Steps) HasChildAssembly |= Step.Kind == RewriteKind::RebuildChildren;
			if(HasChildAssembly) {
				std::vector<NodeId> &Reused = RewriteReused;
				Reused.clear();
				std::vector<const GeneratedNode *> &Pending = RewritePending;
				Pending.clear();
				for(const RewriteStep &Step : Plan.Steps) {
					if(Step.Kind != RewriteKind::Insert && Step.Kind != RewriteKind::Reshape && Step.Kind != RewriteKind::RebuildChildren) continue;
					Pending.push_back(&Step.GetInserted());
					while(!Pending.empty()) {
						const GeneratedNode &Node = *Pending.back();
						Pending.pop_back();
						if(Node.Existing != NoNode) Reused.push_back(Node.Existing);
						else for(const GeneratedNode &Child : Node.Children) Pending.push_back(&Child);
					}
				}
				DetachBatch(Reused);
				Reused.clear();
			}
			std::vector<AnchorTransfer> &RemovedRoots = RewriteRemovedRoots;
			RemovedRoots.clear();
			for(const RewriteStep &Step : Plan.Steps) ApplyStep(Step, HasChildAssembly, Trace, RemovedRoots);
			InvalidateLastContent();
			for(const AnchorTransfer &Transfer : RemovedRoots) TransferInnerAnchors(Transfer, Trace);
			RemovedRoots.clear();
			if(HasRoleIdx) for(const NodeId Id : LastTouched) IdxRoles(Id);
			RewriteSourceOwners.reset();
			// アンカーの移譲の記録の返戻
			return Trace;
		} catch(...) {
			RewriteSourceOwners.reset();
			throw;
		}
	}

	/**
	 * 役割を持つ最初の名前付の子の取得関数
	 * 探索する子又は兄弟の数 C に対し O(C)
	 * @param Id 親のノード
	 * @param Desired 求める役割
	 * @return 一致する子（無ければ無）
	 */
	NodeId SyntaxModel::GetFirstNamedChildWithRole(const NodeId Id, const Role Desired) const {
		// 指定の役割を持つ子の探索
		// 指定の役割を持つ最初の子の返戻
		for(const NodeId Child : GetChildrenOf(Id)) if(IsNamed(Child) && Is(Child, Desired)) return Child;
		// 一致する子の無い事の返戻
		return NoNode;
	}

	/**
	 * 中間表現の構築を終えた後の順序の修復の作業列の解放関数
	 * O(1)
	 */
	void SyntaxModel::ReleaseOrderWork() const {
		// 以後の順序の修復でも作業列を保持しない状態の設定
		IsOrderWorkReleased = true;
		// 採番は毎回書込先を集め直す為，残る変更の有無に依らず作業列だけを解放する
		std::vector<uint64_t *>().swap(OrderEvents);
		// 終了
		return;
	}

	/**
	 * 正規化後の共有事実の解放関数
	 * 保持する事実数 F に対し O(F)
	 */
	void SyntaxModel::ReleaseFacts() {
		// 正規化後の共有事実の解放
		Normalization = {};
		std::deque<std::optional<CalleeSummary>>().swap(Callees);
		LiveCallees = 0;
		BindingScopes.Clear();
		std::vector<bool>().swap(IsBindingScopeHolder);
		HasBindingScopeHolders = false;
		std::unordered_map<NodeId, std::unordered_set<NodeId>>().swap(SourceReaders);
		BindingRegions.Clear();
		std::unordered_map<uint64_t, NodeId>().swap(BindingSourceStarts);
		std::vector<NodeId>().swap(BindingScopeFunctions);
		std::vector<uint32_t>().swap(BindingFactPositions);
		std::unordered_multimap<NodeId, NodeId>().swap(ParamScopes);
		#if defined(ShaveFormatRefFacts)
		std::vector<RefFact>().swap(RefFacts);
		#endif
		// 束縛の事実を使う表を全て破棄した後のメモリーの一括解放
		FactMemory.Release();
		// 終了
		return;
	}

	/**
	 * 部分木が名前の識別子を含むかの判定関数
	 * 名前毎の位置の照会の費用迄は部分木を直接探し，超える大きな部分木だけを位置の表で引く（ネストした関数の値を外側の宣言毎に辿り直さない）
	 * 部分木の大きさ S，名前の数 K，構文のノード数 N に対し O(min(S, K log N))，位置の表は大きな部分木の最初の照会で内部化した名前数 U に対し O(N + U)
	 * @param Syntax 照会の間に変えない構文モデル
	 * @param Host 部分木の根
	 * @param Names 比較名の番号
	 * @return 根を含む部分木に何れかの名前の識別子が在れば `true`
	 * @throws std::bad_alloc 区間又は位置の表を確保出来ない場合
	 * @throws std::length_error 区間又は位置の表の要素数上限を超える場合
	 */
	bool NameReferenceIndex::HasReference(const SyntaxModel &Syntax, const NodeId Host, const std::unordered_set<uint32_t> &Names) {
		// 名前又は部分木が無い場合の返戻
		if(Names.empty() || Host == NoNode) return false;
		const size_t Limit = Names.size() * std::bit_width(Syntax.GetNodeCount());
		size_t Visited = 0;
		bool IsFound = false;
		// 位置の照会の費用迄の部分木の直接の探索
		if(
			!SyntaxModel::HasStoppedTraversal(
				Syntax,
				Host,
				[&](const NodeId Sub) -> WalkStep {
					// 照会の費用を超えた事の返戻
					if(++Visited > Limit) return WalkStep::Stop;
					// 入力に名前の無い識別子（番号０）は，何の名前とも一致しない
					IsFound = Syntax.Is(Sub, Role::Identifier) && Names.contains(Syntax.GetNode(Sub).Facts.NameIdx);
					// 名前の識別子で止める事の返戻
					return IsFound ? WalkStep::Stop : WalkStep::Descend;
				}
			) || IsFound
		// 辿り終えた部分木の結果の返戻
		) return IsFound;
		// 前順の区間と識別子の位置の表の１度の構築
		if(SubtreeBegins.empty()) {
			SubtreeBegins.resize(Syntax.GetNodeCount());
			SubtreeEnds.resize(Syntax.GetNodeCount());
			uint32_t Next = 0;
			std::vector<size_t> NameStarts;
			std::vector<std::pair<NodeId, bool>> Pending{{Syntax.GetRoot(), false}};
			while(!Pending.empty()) {
				const auto [Node, IsDone] = Pending.back();
				Pending.pop_back();
				if(IsDone) {
					SubtreeEnds[Node] = Next;
					continue;
				}
				SubtreeBegins[Node] = Next;
				if(Syntax.Is(Node, Role::Identifier)) {
					const uint32_t NameIdx = Syntax.GetNode(Node).Facts.NameIdx;
					if(NameStarts.size() <= NameIdx) NameStarts.resize(static_cast<size_t>(NameIdx) + 1);
					++NameStarts[NameIdx];
					IdentifierPositions.emplace_back(NameIdx, Next);
				}
				++Next;
				Pending.emplace_back(Node, true);
				for(const NodeId Child : Syntax.GetChildrenOf(Node)) Pending.emplace_back(Child, false);
			}
			// 内部化した番号毎の個数を開始位置へ変え，前順の昇順を保って分配する
			// 個数の総和は確保済の位置列の長さであり，積算も其の範囲内
			size_t Offset = 0;
			for(size_t &Count : NameStarts) {
				const size_t Length = Count;
				Count = Offset;
				Offset += Length;
			}
			std::vector<std::pair<uint32_t, uint32_t>> Ordered(IdentifierPositions.size());
			for(const std::pair<uint32_t, uint32_t> &Position : IdentifierPositions) Ordered[NameStarts[Position.first]++] = Position;
			IdentifierPositions.swap(Ordered);
		}
		const uint32_t Begin = SubtreeBegins[Host], End = SubtreeEnds[Host];
		// 名前毎の位置の照会に依る参照の有無の返戻
		return std::ranges::any_of(
			Names,
			[&](const uint32_t NameIdx) -> bool {
				// 部分木の区間の始まり以後の其の名前の最初の識別子の探索
				const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Found =
				std::ranges::lower_bound(IdentifierPositions, std::pair<uint32_t, uint32_t>(NameIdx, Begin));
				// 部分木の区間に其の名前の識別子が在るかの返戻
				return Found != IdentifierPositions.end() && Found->first == NameIdx && Found->second < End;
			}
		);
	}

	/**
	 * 型の名前が指す最上位の宣言の取得関数
	 * 型の参照は束縛の表に無い為，同じ名前をファイルの中で他に導入しない最上位の宣言だけへ解決する
	 * 祖先の数 D に対し期待値 O(D)，最初の照会は構文のノード数 N と束縛の取得費用 Q に対し期待値 O(N Q)
	 * @param Syntax 照会の間に変えない構文モデル
	 * @param Name 型の名前の構文
	 * @return 型又は関数の宣言（宣言を入力から確定出来なければ `NoNode`）
	 * @throws std::bad_alloc 束縛の事実又は導入名の表を確保出来ない場合
	 * @throws std::length_error 導入名の表の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードが表に無い場合
	 */
	NodeId NameReferenceIndex::GetSoleDecl(const SyntaxModel &Syntax, const NodeId Name) {
		// 型の名前でない構文の返戻
		if(Name == NoNode || !Syntax.Is(Name, Role::TypeName)) return NoNode;
		if(!SoleDecls) {
			SoleDecls.emplace();
			for(NodeId Node = 0; Node < Syntax.GetNodeCount(); ++Node) {
				const uint32_t NameIdx = Syntax.GetNode(Node).Facts.NameIdx;
				const NodeId Owner = Syntax.GetParentOf(Node);
				if(!NameIdx || Owner == NoNode) continue;
				// 名前と型の場を持つ構文の型の名前と，束縛の導入名
				if(
					Syntax.Is(Node, Role::TypeName) ?
					Syntax.HasField(Node, ChildRole::Name) && Syntax.GetFieldChild(Owner, ChildRole::Type) != NoNode :
					Syntax.GetBindingSyntax(Node) == BindingSyntax::Name && Syntax.GetBindingFact(Node).Decl == Node
				) if(const auto [Found, IsNew] = SoleDecls->try_emplace(NameIdx, Node); !IsNew) Found->second = NoNode;
			}
		}
		const std::unordered_map<uint32_t, NodeId>::const_iterator Found = SoleDecls->find(Syntax.GetNode(Name).Facts.NameIdx);
		// 導入が無いか複数在る名前の返戻
		if(Found == SoleDecls->end() || Found->second == NoNode) return NoNode;
		const NodeId Decl = Syntax.GetParentOf(Found->second);
		for(NodeId Up = Syntax.GetParentOf(Decl); Up != NoNode; Up = Syntax.GetParentOf(Up)) {
			// 関数の中の宣言の返戻
			if(Syntax.Is(Up, Role::NamedFunctionDef) || Syntax.Is(Up, Role::FunctionLiteral)) return NoNode;
		}
		// 名前を導入する最上位の宣言の返戻
		return Decl;
	}

	/**
	 * 入力の型の宣言を辿った型の構文の取得関数
	 * 初めて辿る型の宣言の数 D，宣言の取得費用 Q に対し期待値 O((D + 1) Q)
	 * @param Syntax 読取専用の構文モデル
	 * @param Type 型の構文（無ければ `NoNode`）
	 * @return 要素・フィールドを書いた型の構文（型の宣言を入力から確定出来なければ `NoNode`）
	 * @throws std::bad_alloc 導入名の表又は辿った宣言の記録を確保出来ない場合
	 * @throws std::length_error 導入名の表又は辿った宣言の記録の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードが表に無い場合
	 */
	NodeId NameReferenceIndex::GetUnderlyingType(const SyntaxModel &Syntax, NodeId Type) {
		std::vector<NodeId> Path;
		while(Type != NoNode && !Syntax.Is(Type, Role::BracketedType)) {
			const NodeId Decl = GetSoleDecl(Syntax, Syntax.Is(Type, Role::AppliedGenericType) ? Syntax.GetNamedChild(Type, 0) : Type);
			if(Decl == NoNode) Type = NoNode;
			else if(const auto [Known, IsNew] = UnderlyingTypes.try_emplace(Decl, NoNode); IsNew) {
				Path.push_back(Decl);
				Type = Syntax.GetFieldChild(Decl, ChildRole::Type);
			} else {
				// 辿り終えた宣言の型（辿る途中の宣言へ戻る型は確定しない）
				Type = Known->second;
				break;
			}
		}
		for(const NodeId Decl : Path) UnderlyingTypes.at(Decl) = Type;
		// 要素・フィールドを書いた型の構文の返戻
		return Type;
	}

	/**
	 * 複合値の並びが構造体の値かの判定関数
	 * 型を省いた並びの型は，型を書いた外側の並びの要素の型から決める
	 * 型を省いた並びのネスト D，型の取得費用 Q に対し期待値 O((D + 1) Q)
	 * @param Syntax 読取専用の構文モデル
	 * @param Literal 複合値の要素の並び
	 * @return 型が入力の構造体と確定すれば `true`
	 * @throws std::bad_alloc 導入名の表又は作業列を確保出来ない場合
	 * @throws std::length_error 導入名の表又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードが表に無い場合
	 */
	bool NameReferenceIndex::IsStructLiteral(const SyntaxModel &Syntax, const NodeId Literal) {
		// 型を書いた並びから判定する並び迄の，要素がキーかの並び（内側から）
		std::vector<bool> Path;
		NodeId Outer = Literal;
		NodeId Type = Syntax.GetFieldChild(Syntax.GetParentOf(Outer), ChildRole::Type);
		while(Outer != NoNode && Type == NoNode) {
			const NodeId Element = Syntax.GetParentOf(Outer);
			NodeId Next = Element == NoNode ? NoNode : Syntax.GetParentOf(Element);
			const bool IsPair = Next != NoNode && Syntax.IsTokenRole(Syntax.GetChild(Next, 1), Role::ColonToken);
			Path.push_back(IsPair && Syntax.GetNamedChild(Next, 0) == Element);
			if(IsPair) Next = Syntax.GetParentOf(Next);
			Outer = Next;
			if(Outer != NoNode && Syntax.GetParentOf(Outer) != NoNode) {
				Type = Syntax.GetFieldChild(Syntax.GetParentOf(Outer), ChildRole::Type);
			}
		}
		Type = GetUnderlyingType(Syntax, Type);
		for(; !Path.empty() && Type != NoNode; Path.pop_back()) {
			Type = Path.back() ? Syntax.GetNamedChild(Type, 0) : Syntax.GetLastNamedChild(Type);
			// 要素の型のポインターは，省いた時にアドレスの取得を補う
			if(Type != NoNode && Syntax.IsTokenRole(Syntax.GetChild(Type, 0), Role::AsteriskToken)) Type = Syntax.GetNamedChild(Type, 0);
			Type = GetUnderlyingType(Syntax, Type);
		}
		// フィールドの並びを持つ型かの返戻
		return Type != NoNode && Syntax.Is(Syntax.GetLastNamedChild(Type), Role::FieldList);
	}

	/**
	 * 名前の値が式の中の呼出で変わらないかの判定関数
	 * 定数と関数の名前は変わらない
	 * ローカルの名前は，アドレスの取得（結果を捨てる物を除く）・クロージャーの中の代入・後置の操作の受手（ポインターの受手のメソッドは暗黙にアドレスを取る）の何れも無ければ変わらない
	 * 型の分岐の別名は，節毎に別の変数とする
	 * 束縛の取得費用 Q，最外の関数毎の最初の照会で其の関数のノード数 F に対し期待値 O(Q + F Q)
	 * @param Syntax 照会の間に変えない構文モデル
	 * @param Name 値を読む名前
	 * @param Function 名前を囲む最外の関数，関数の外では `NoNode`
	 * @return 呼出で変わらない事が入力から確定すれば `true`
	 * @throws std::bad_alloc 束縛の事実又は宣言の集合を確保出来ない場合
	 * @throws std::length_error 作業列又は宣言の集合の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードが表に無い場合
	 */
	bool NameReferenceIndex::IsFixedDuringCall(const SyntaxModel &Syntax, const NodeId Name, const NodeId Function) {
		const BindingFact Fact = Syntax.GetBindingFact(Name);
		// 宣言を確定出来ない名前の返戻
		if(Fact.Decl == NoNode || Fact.IsUncertain) return false;
		// 定数又は関数の名前の返戻
		if(Fact.IsDeclaredConstant || Syntax.Is(Syntax.GetParentOf(Fact.Decl), Role::NamedFunctionDef)) return true;
		// 関数の外で宣言した名前の返戻
		if(Function == NoNode || !Syntax.HasNodeWithin(Function, Fact.Decl)) return false;
		// 名前の使用が指す変数（型の分岐の別名は，使用を含む節で表す）
		const auto GetVariableOf = [&Syntax](const NodeId Use, const NodeId Decl) -> NodeId {
			NodeId Alias = Decl, Host = Decl == NoNode ? NoNode : Syntax.GetParentOf(Decl);
			if(Host != NoNode && !Syntax.Is(Host, Role::TypeSwitch)) {
				Alias = Host;
				Host = Syntax.GetParentOf(Host);
			}
			// 型の分岐の別名でない宣言の返戻
			if(!Syntax.Is(Host, Role::TypeSwitch) || Syntax.GetFieldChild(Host, ChildRole::Alias) != Alias) return Decl;
			NodeId Clause = Use;
			while(Clause != NoNode && Syntax.GetParentOf(Clause) != Host) Clause = Syntax.GetParentOf(Clause);
			// 使用を含む節の返戻
			return Clause;
		};
		std::unordered_set<NodeId> PairedVals, Discarded; // 左辺と対応付けた右辺の並びと，結果を捨てる名前へ代入する値
		// 結果を捨てる名前へ代入する値かの判定
		const auto IsDiscarded = [&Syntax, &PairedVals, &Discarded](const NodeId Val) -> bool {
			const NodeId Vals = Syntax.GetParentOf(Val), Stmt = Vals == NoNode ? NoNode : Syntax.GetParentOf(Vals);
			// 代入の右辺の並びの値でない事の返戻
			if(Stmt == NoNode || Syntax.GetFieldChild(Stmt, ChildRole::Right) != Vals) return false;
			if(PairedVals.insert(Vals).second) {
				NodeId Target = Syntax.GetNamedChild(Syntax.GetFieldChild(Stmt, ChildRole::Left), 0);
				for(NodeId Part = Syntax.GetNamedChild(Vals, 0); Part != NoNode && Target != NoNode; Part = Syntax.GetNextNamedSibling(Part)) {
					if(Syntax.IsWord(Target, Word::DiscardName)) Discarded.insert(Part);
					Target = Syntax.GetNextNamedSibling(Target);
				}
			}
			// 対応する代入先が捨てる名前かの返戻
			return Discarded.contains(Val);
		};
		const auto [Found, IsNew] = ExposedDecls.try_emplace(Function);
		std::unordered_set<NodeId> &Exposed = Found->second;
		if(IsNew) {
			// 走査の位置とクロージャーの内側かの組
			std::vector<std::pair<NodeId, bool>> Pending{{Function, false}};
			while(!Pending.empty()) {
				const auto [Node, IsInClosure] = Pending.back();
				Pending.pop_back();
				if(Syntax.GetBindingSyntax(Node) == BindingSyntax::Name) {
					if(IsInClosure) if(const BindingFact Used = Syntax.GetBindingFact(Node); Used.IsCapture && Used.IsWrite) {
						Exposed.insert(GetVariableOf(Node, Used.Decl));
					}
					continue;
				}
				if(
					Syntax.Is(Node, Role::PostfixReceiverChain) && !Syntax.Is(Node, Role::CallExpr) ||
					Syntax.Is(Node, Role::UnaryOperation) && Syntax.IsTokenRole(Syntax.GetChild(Node, 0), Role::AmpersandToken) &&
					!IsDiscarded(Node)
				) {
					NodeId Operand = Syntax.GetNamedChild(Node, 0);
					while(Syntax.Is(Operand, Role::GroupingParen)) Operand = Syntax.GetNamedChild(Operand, 0);
					if(Operand != NoNode && Syntax.GetBindingSyntax(Operand) == BindingSyntax::Name) {
						Exposed.insert(GetVariableOf(Operand, Syntax.GetBindingFact(Operand).Decl));
					}
				}
				const bool IsInside = IsInClosure || Syntax.Is(Node, Role::FunctionLiteral);
				for(const NodeId Child : Syntax.GetChildrenOf(Node)) if(Syntax.IsNamed(Child)) Pending.emplace_back(Child, IsInside);
			}
		}
		// 値が外から変わる使い方を持たない宣言かの返戻
		return !Exposed.contains(GetVariableOf(Name, Fact.Decl));
	}

	/**
	 * 初期値の評価順に関わる事実の取得関数
	 * 呼出先が型か関数かを確定出来ない呼出は，実引数の名前の内容を呼出の外で読む変換とも見做す
	 * 部分木のノード数 S・祖先数 D と，名前毎の固定の判定費用 Q に対し O(D + S Q)
	 * @param Syntax 照会の間に変えない構文モデル
	 * @param Host 初期値又は其の並び
	 * @return 呼出・受信と，其れ等で変わり得る値の読取の有無
	 * @throws std::bad_alloc 束縛の事実又は作業列を確保出来ない場合
	 * @throws std::length_error 作業列又は宣言の集合の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードが表に無い場合
	 */
	EvaluationOrderUse NameReferenceIndex::GetOrderUse(const SyntaxModel &Syntax, const NodeId Host) {
		EvaluationOrderUse Use;
		NodeId Outermost = NoNode;
		for(NodeId Up = Host; Up != NoNode; Up = Syntax.GetParentOf(Up)) if(Syntax.Is(Up, Role::NamedFunctionDef)) Outermost = Up;
		struct Visit {
			NodeId Node; // 走査の位置
			bool IsMaybeConverted; // 型の変換かも知れない呼出の実引数の中か
			bool CanPanic; // 定数でなければ演算のパニックを起こし得る除数・シフト数の中か
		};
		std::vector<Visit> Pending{{Host, false, false}};
		// リテラル（単項演算子の付く物を含む）又は宣言した定数の判定
		const auto IsConstant = [&Syntax](NodeId Val) -> bool {
			while(Syntax.Is(Val, Role::GroupingParen) || Syntax.Is(Val, Role::UnaryOperation)) Val = Syntax.GetNamedChild(Val, 0);
			// 型の決まる値かの返戻
			return Val != NoNode && (
				Syntax.Is(Val, Role::StrLikeAll) || Syntax.Is(Val, Role::OrderFreeExpr) && !Syntax.GetNamedChildCount(Val) ||
				Syntax.GetBindingSyntax(Val) == BindingSyntax::Name && Syntax.GetBindingFact(Val).IsDeclaredConstant
			);
		};
		while(!Pending.empty()) {
			const auto [Node, IsMaybeConverted, CanPanic] = Pending.back();
			Pending.pop_back();
			const BindingSyntax Shape = Syntax.GetBindingSyntax(Node);
			// 関数リテラルを含む，評価で値を読まない構文の読飛
			if(Shape == BindingSyntax::Ignore || Shape == BindingSyntax::TypeName || Syntax.Is(Node, Role::BracketedType)) continue;
			if(Shape == BindingSyntax::Name) {
				const NodeId Element = Syntax.GetParentOf(Node);
				// 構造体と確定した複合値のフィールドの名前は値を読まず，其の他の複合値のキーは値を読み得る
				if(
					Syntax.IsTokenRole(Syntax.GetNextSibling(Element), Role::ColonToken) &&
					IsStructLiteral(Syntax, Syntax.GetParentOf(Syntax.GetParentOf(Element)))
				) continue;
				Use.HasRead = Use.HasRead || IsMaybeConverted || CanPanic && !Syntax.GetBindingFact(Node).IsDeclaredConstant ||
				!IsFixedDuringCall(Syntax, Node, Outermost);
				continue;
			}
			bool IsConversion = IsMaybeConverted;
			NodeId Function = NoNode, Divisor = NoNode;
			const NodeId Type = Syntax.GetFieldChild(Node, ChildRole::Type);
			if(Syntax.Is(Node, Role::CallExpr)) {
				Function = Syntax.GetFieldChild(Node, ChildRole::Function);
				NodeId Callee = Function;
				while(Syntax.Is(Callee, Role::GroupingParen)) Callee = Syntax.GetNamedChild(Callee, 0);
				const BindingSyntax CalleeShape = Callee == NoNode ? BindingSyntax::None : Syntax.GetBindingSyntax(Callee);
				NodeId Head = CalleeShape == BindingSyntax::NamedMember ? Syntax.GetNamedChild(Callee, 0) : Callee;
				if(Head != NoNode && Syntax.GetBindingSyntax(Head) != BindingSyntax::Name) Head = NoNode;
				const BindingFact Fact = Syntax.GetBindingFact(Head, {});
				const bool IsUndeclared = Head != NoNode && Fact.Decl == NoNode;
				// 遮蔽されない組込の数値・真偽値の型の変換は被演算子の値だけを，其の他の値を変えない組込の関数と型は被演算子の内容も読む
				const bool IsReader = IsUndeclared && Head == Callee && Syntax.IsWord(Head, Word::PredeclaredReader);
				const bool IsEvent = !(IsReader || IsUndeclared && Head == Callee && Syntax.IsWord(Head, Word::PredeclaredScalarType));
				Use.HasEvent = Use.HasEvent || IsEvent;
				Use.HasRead = Use.HasRead || IsEvent && CanPanic;
				// 入力の宣言へ解決しない其の他の名前と，インポートしたパッケージの名前は，関数か型かを確定出来ない
				if(IsUndeclared && (Head == Callee || Fact.Source && !Fact.Source->Target.empty())) {
					IsConversion = IsConversion || IsEvent || IsReader;
				} else if(Head != Callee || !IsFixedDuringCall(Syntax, Head, Outermost)) {
					Use.HasRead = Use.HasRead || !Syntax.Is(Callee, Role::FunctionLiteral);
				}
				// 名前だけの呼出先は読み終えたので，其の他の呼出先の中の呼出だけを調べる
				if(Head == NoNode) Pending.push_back({Function, IsMaybeConverted, CanPanic});
			} else if(Syntax.Is(Node, Role::UnaryOperation)) {
				const NodeId Operator = Syntax.GetChild(Node, 0);
				if(Syntax.Is(Node, Role::ChannelReceive) && Syntax.IsTokenRole(Operator, Role::ChannelReceiveToken)) {
					Use.HasEvent = true;
					Use.HasRead = Use.HasRead || CanPanic;
				} else if(Syntax.IsTokenRole(Operator, Role::AsteriskToken)) Use.HasRead = true;
				else if(Syntax.IsTokenRole(Operator, Role::AmpersandToken)) {
					// 名前のアドレスは値を読まない
					if(Syntax.GetBindingSyntax(Syntax.GetNamedChild(Node, 0)) == BindingSyntax::Name) continue;
				}
			} else if(Type != NoNode && Type == Syntax.GetNamedChild(Node, 0) && !Syntax.Is(Node, Role::OrderFreeExpr)) {
				// 先頭に型を書く変換は値の内容を読み，型引数を適用した名前は，入力の関数へ解決すれば其の呼出，解決しなければジェネリック関数の呼出又は要素の呼出かも知れない
				const bool IsApplied = Syntax.Is(Type, Role::AppliedGenericType);
				const NodeId Decl = IsApplied ? GetSoleDecl(Syntax, Syntax.GetNamedChild(Type, 0)) : NoNode;
				const bool IsFunction = Decl != NoNode && Syntax.Is(Decl, Role::NamedFunctionDef);
				IsConversion = IsConversion || !IsFunction;
				Use.HasEvent = Use.HasEvent || IsApplied;
				Use.HasRead = Use.HasRead || IsApplied && !IsFunction;
			} else if(Syntax.Is(Node, Role::BinaryOperation)) {
				// 演算自身のパニックの可能性の記録（整形仕様 6.7）
				const NodeId Operator = Syntax.GetFieldChild(Node, ChildRole::Operator), Right = Syntax.GetFieldChild(Node, ChildRole::Right);
				const SyntaxRules::OperatorNotation &Spellings = Syntax.GetRules().Operators;
				const std::string Spelling = Syntax.GetText(Operator);
				if(Spelling == Spellings.Equal || Spelling == Spellings.NotEqual) {
					Use.HasRead = Use.HasRead || !IsConstant(Syntax.GetFieldChild(Node, ChildRole::Left)) && !IsConstant(Right);
				} else if(!Syntax.IsTokenRole(Operator, Role::OrderFreeExpr)) Divisor = Right;
			} else Use.HasRead = Use.HasRead || !Syntax.Is(Node, Role::OrderFreeExpr); // 呼出・受信との順が定まらない値の読取
			for(const NodeId Child : Syntax.GetChildrenOf(Node)) if(Child != Function && Syntax.IsNamed(Child)) {
				Pending.push_back({Child, IsConversion, CanPanic || Child == Divisor});
			}
		}
		// 部分木の全ての値から合わせた事実の返戻
		return Use;
	}
} // namespace Core
