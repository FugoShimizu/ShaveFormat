#include "ParseAdapter.hpp"
#include "FormatLimitExceeded.hpp"
#include "ParsedTree.hpp"
#include "TextEdit.hpp"
#include "../Core/SyntaxRole.hpp"
#include "../Profile/GrammarProfile.hpp"
#include "../Profile/ReadingRules.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// 入力内の宣言と標準グループの部分順序を共有する
struct ParseAdapter::OperatorPrecedence {
	struct Group {
		std::vector<int> Higher; // 直接より強いグループ
		int Associativity = 0; // 左は負，非結合は０，右は正
		int Order = 0; // 非循環のグラフでの走査順（未確定は０）
		bool HasAssociativity = false; // 結合性を明記済か
		bool IsDeclared = false; // 結合性を含む宣言が見えて居るか
		bool IsInvalid = false; // 重複又は不正な宣言か
	};

	ParsedTree &Src; // 同じ入力
	std::unordered_map<std::string_view, int> Names; // グループ名の識別子
	std::unordered_map<std::string_view, int> Operators; // 宣言された中置演算子の所属
	std::vector<Group> Groups; // 識別子順のグループ
	size_t StandardCount = 0; // 標準グループの識別子の上限
	std::unordered_map<uint64_t, bool> Relations; // 必要に為った関係だけの照会結果
	std::vector<size_t> Visits; // 探索毎の訪問世代
	bool IsCollected = false; // 宣言と関係のグラフを収集済か
	size_t Generation = 0; // 関係照会の訪問世代

	/**
	 * グループの結合性の取得関数
	 * 平均 O(1)
	 * @param Id 演算子グループの識別子
	 * @return 左は負，非結合は０，右は正
	 */
	int GetAssociativity(const int Id) const {
		// 入力の宣言で確定した結合性の返戻
		if(IsCollected) return Groups[Id].Associativity;
		const Core::SyntaxRules &Rules = Src.GetRules();
		// 宣言を読まずに得れる標準の結合性の返戻
		return Rules.NonAssocPrecs.contains(Id) ? 0 : Rules.RightAssocPrecs.contains(Id) ? 1 : -1;
	}

	/**
	 * グループ名の共有識別子の取得関数
	 * 名前の長さ L に対し平均 O(L)
	 * @param Name 宣言又は参照のグループ名
	 * @return 同じ入力内の識別子
	 * @throws std::bad_alloc 表又は列のメモリーを確保出来ない場合
	 * @throws std::length_error 列の上限を超える場合
	 */
	int GetGroup(const std::string_view Name) {
		const auto [Found, IsAdded] = Names.try_emplace(Name, static_cast<int>(Groups.size()));
		if(IsAdded) Groups.emplace_back();
		// 同名で共有する識別子の返戻
		return Found->second;
	}

	/**
	 * グループ宣言の属性の収集関数
	 * 宣言のノード数 N と名前の総長 L に対し O(N + L)
	 * @param Node 宣言のノード
	 * @param Id 宣言のグループ
	 * @throws std::bad_alloc 属性又は参照の表を確保出来ない場合
	 * @throws std::length_error 表の上限を超える場合
	 */
	void ReadGroup(const TSNode Node, const int Id) {
		const ReadingRules &Reading = Src.GetReading();
		WalkRecordedChildren(
			Src,
			Node,
			[&](const TSNode Child) -> bool {
				// コメントの本文を優先順位の属性へ含めない事の返戻
				if(Src.Is(Child, Core::Role::Comment)) return false;
				// 属性以外の子も辿る事の返戻
				if(Src.GetProfile().GetSymbolName(Src.GetSymbol(Child)) != Reading.PrecedenceAttributeNode) return true;
				std::string_view Name;
				std::vector<TSNode> Values;
				for(const ParsedChild &Part : Src.GetChildrenOf(Child)) {
					if(!Part.IsNamed || Part.IsMissing || Src.Is(Part.Node, Core::Role::Comment)) continue;
					if(Name.empty()) Name = Src.GetView(Part.Node);
					else Values.push_back(Part.Node);
				}
				// 値の無い不正な属性を使わない事の返戻
				if(Values.empty()) {
					Groups[Id].IsInvalid = true;
					// 属性の子を再走査しない事の返戻
					return false;
				}
				if(Name == Reading.PrecedenceAssociativityWord) {
					const std::string_view Value = Src.GetView(Values.front());
					const std::unordered_map<std::string_view, int>::const_iterator Found = Reading.PrecedenceAssociativities.find(Value);
					if(Found == Reading.PrecedenceAssociativities.end() || Groups[Id].HasAssociativity) Groups[Id].IsInvalid = true;
					else Groups[Id].Associativity = Found->second;
					Groups[Id].HasAssociativity = true;
				} else if(Name == Reading.PrecedenceHigherWord || Name == Reading.PrecedenceLowerWord) for(const TSNode Value : Values) {
					const int Other = GetGroup(Src.GetView(Value)), Lower = Name == Reading.PrecedenceHigherWord ? Other : Id;
					const int Higher = Name == Reading.PrecedenceHigherWord ? Id : Other;
					Groups[Lower].Higher.push_back(Higher);
				// オプショナルチェーンへ演算を取り込む属性は，通常の二項式へ読み替えない
				} else if(
					Name == Reading.PrecedenceAssignmentWord && !Src.GetProfile().IsSpelling(Src.GetView(Values.front()), Core::Word::False)
				) Groups[Id].IsInvalid = true;
				// 読んだ属性の子を再走査しない事の返戻
				return false;
			}
		);
		// 終了
		return;
	}

	/**
	 * 同じ入力内の宣言と標準の関係の収集関数
	 * 宣言数 D，属性・辺数 E，名前の総長 L に対し平均 O(D + E + L)
	 * @throws std::bad_alloc グラフ又は表のメモリーを確保出来ない場合
	 * @throws std::length_error 表の上限を超える場合
	 */
	void Collect() {
		// 同じ入力内の宣言を収集済なら再走査せず終了
		if(IsCollected) return;
		IsCollected = true;
		const ReadingRules &Reading = Src.GetReading();
		const Core::SyntaxRules &Rules = Src.GetRules();
		size_t Size = 1;
		for(const auto &[Name, Prec] : Reading.PrecedenceGroups) Size = std::max(Size, static_cast<size_t>(Prec + 1));
		Groups.resize(Size);
		StandardCount = Size;
		for(const auto &[Name, Prec] : Reading.PrecedenceGroups) {
			Names.emplace(Name, Prec);
			Groups[Prec].IsDeclared = true;
			Groups[Prec].Associativity = Rules.NonAssocPrecs.contains(Prec) ? 0 : Rules.RightAssocPrecs.contains(Prec) ? 1 : -1;
		}
		int Previous = 0;
		for(size_t Idx = 1; Idx < Size; ++Idx) if(Groups[Idx].IsDeclared) {
			if(Previous) Groups[Previous].Higher.push_back(static_cast<int>(Idx));
			Previous = static_cast<int>(Idx);
		}
		const int Default = GetGroup(Reading.DefaultPrecedenceGroup);
		Groups[Default].IsDeclared = true;
		Groups[Rules.ConditionalPrec].Higher.push_back(Default);
		for(const ParsedChild &Child : Src.GetChildrenOf(Src.GetRoot())) {
			const TSNode Node = Child.Node;
			if(Src.Is(Node, Core::Role::Comment)) continue;
			const std::string_view Kind = Src.GetProfile().GetSymbolName(Child.Symbol);
			if(Kind != Reading.PrecedenceGroupNode && Kind != Reading.OperatorDeclarationNode) continue;
			std::array<TSNode, 6> Parts {};
			const size_t Count = GetCodeChildren(Src, Node, Parts);
			if(Count > Parts.size() || Count < 3) continue;
			if(Kind == Reading.PrecedenceGroupNode) {
				const int Id = GetGroup(Src.GetView(Parts[1]));
				if(Groups[Id].IsDeclared || Src.HasError(Node)) Groups[Id].IsInvalid = true;
				Groups[Id].IsDeclared = true;
				ReadGroup(Node, Id);
			} else if(Src.GetView(Parts[0]) == Reading.InfixDeclarationWord) {
				const TSNode Operator = Parts[2];
				const int Id = Count < 5 ? Default : GetGroup(Src.GetView(Parts[4]));
				const auto [Found, IsAdded] = Operators.try_emplace(Src.GetView(Operator), Id);
				if(!IsAdded || Src.HasError(Node)) Found->second = 0;
			}
		}
		// 循環する関係は順位を捏造せず，関係が確定する部分だけを残す
		std::vector<size_t> Degrees(Groups.size());
		for(const Group &Item : Groups) for(const int Higher : Item.Higher) ++Degrees[Higher];
		std::vector<int> Ready;
		for(size_t Idx = 1; Idx < Groups.size(); ++Idx) if(!Degrees[Idx]) Ready.push_back(static_cast<int>(Idx));
		for(size_t Idx = 0; Idx < Ready.size(); ++Idx) {
			Group &Item = Groups[Ready[Idx]];
			Item.Order = static_cast<int>(Idx + 1);
			for(const int Higher : Item.Higher) if(!--Degrees[Higher]) Ready.push_back(Higher);
		}
		Visits.resize(Groups.size());
		// 終了
		return;
	}

	/**
	 * 必要な２グループ間の有向の関係の判定関数
	 * 同じ照会を再走査せず，全子孫の集合を各グループへ複写しない
	 * 初回の照会で訪問するグループ数 V と辺数 E に対し O(V + E)，既知の照会は平均 O(1)
	 * @param Lower 弱い側の候補
	 * @param Higher 強い側の候補
	 * @return 宣言の関係を辿って到達出来れば `true`
	 * @throws std::bad_alloc 必要な照会又は探索の列を確保出来ない場合
	 * @throws std::length_error 列の上限を超える場合
	 */
	bool Reaches(const int Lower, const int Higher) {
		// 有向の順から到達不能な事の返戻
		if(Groups[Lower].Order >= Groups[Higher].Order) return false;
		const uint64_t Key = static_cast<uint64_t>(Lower) << 32 | static_cast<uint32_t>(Higher);
		// 同じ関係の照会済の結果の返戻
		if(const std::unordered_map<uint64_t, bool>::const_iterator Found = Relations.find(Key); Found != Relations.end()) {
			// 同じ関係の既知の結果の返戻
			return Found->second;
		}
		++Generation;
		std::vector<int> Pending { Lower };
		Visits[Lower] = Generation;
		bool HasReached = false;
		while(!Pending.empty() && !HasReached) {
			const int Id = Pending.back();
			Pending.pop_back();
			for(const int Next : Groups[Id].Higher) {
				if(Next == Higher) {
					HasReached = true;
					break;
				}
				if(Visits[Next] == Generation || Groups[Next].Order >= Groups[Higher].Order) continue;
				Visits[Next] = Generation;
				Pending.push_back(Next);
			}
		}
		Relations.emplace(Key, HasReached);
		// 必要な関係だけを共有する結果の返戻
		return HasReached;
	}

	/**
	 * 演算子グループの比較関数
	 * 未照会の関係の探索費用 Q に対し O(Q + 1)
	 * @param Left 左の優先順位
	 * @param Right 右の優先順位
	 * @return 左が弱ければ負，同格なら０，強ければ１，関係が未確定なら２
	 * @throws std::bad_alloc 関係の照会表又は探索の列を確保出来ない場合
	 * @throws std::length_error 列の上限を超える場合
	 */
	int Compare(const int Left, const int Right) {
		// 優先順位が未確定な事の返戻
		if(!Left || !Right) return 2;
		// 前置又は標準同士の既知の関係は，入力の宣言を探索せずに比較する
		const bool HasFixedOrder =
		Left == std::numeric_limits<int>::max() || Right == std::numeric_limits<int>::max() || !IsCollected ||
		static_cast<size_t>(Left) < StandardCount && static_cast<size_t>(Right) < StandardCount && !Groups[Left].IsInvalid &&
		!Groups[Right].IsInvalid;
		// 固定の優先順位の比較結果の返戻
		if(HasFixedOrder) return Left == Right ? 0 : Left < Right ? -1 : 1;
		// 宣言又は関係が不正な場合の未確定の返戻
		if(
			!Groups[Left].IsDeclared || !Groups[Right].IsDeclared || Groups[Left].IsInvalid || Groups[Right].IsInvalid ||
			!Groups[Left].Order || !Groups[Right].Order
		) return 2;
		// 同じグループの返戻
		if(Left == Right) return 0;
		// 左が弱い関係の返戻
		if(Reaches(Left, Right)) return -1;
		// 逆向き又は未確定の関係の返戻
		return Reaches(Right, Left) ? 1 : 2;
	}

	/**
	 * 宣言の必要時迄は入力の参照だけを保持する生成関数
	 * O(1)
	 * @param Source 解析済の入力
	 */
	explicit OperatorPrecedence(ParsedTree &Source) : Src(Source) {}
};

/**
 * コメントと補完トークンを除いた直接の子の取得関数
 * 直接の子の数 N に対し O(N)（記録済の親子表の照会は平均 O(1)），格納の上限を超えた時点で打ち切る
 * @param Src 解析用の本文
 * @param Node 親のノード
 * @param Children 原文順の構文の子の格納先
 * @return 子の数（格納の上限を超えれば上限＋１）
 */
size_t ParseAdapter::GetCodeChildren(const ParsedTree &Src, const TSNode Node, const std::span<TSNode> Children) {
	// 空ノードの子数の返戻
	if(ts_node_is_null(Node)) return 0;
	size_t Count = 0;
	// 照合に使う子だけを保持し，余分な子の有無で形が違う事を確定する
	const auto CanRecord = [&Children, &Count](const TSNode Child) -> bool {
		// 格納可能な直接の子の登録
		if(Count == Children.size()) {
			++Count;
			// 必要な形の上限を超えた事の返戻
			return false;
		}
		Children[Count++] = Child;
		// 後続の子を調べる事の返戻
		return true;
	};
	if(Src.Syntax.HasParents) {
		// 完成した同じ世代の子列は共有し，此の照会の為だけに全木の表を作らない
		for(const ParsedChild &Child : Src.GetChildrenOf(Node)) {
			if(!Src.Is(Child.Node, Core::Role::Comment) && !Child.IsMissing && !CanRecord(Child.Node)) break;
		}
	} else {
		ForEachChild(
			Node,
			[&Src, &CanRecord](const TSNode Child) -> bool {
				// コメントと補完トークンを数えず，格納の上限迄辿る事の返戻
				return Src.Is(Child, Core::Role::Comment) || ts_node_is_missing(Child) || CanRecord(Child);
			}
		);
	}
	// 照合に使う構文の子数の返戻
	return Count;
}

/**
 * 解析用の括弧とトークンの修復を一括で適用する関数
 * 再解析で丸括弧のノードと読めなかった囲みは原文へ戻す（整形仕様 5.2）
 * 領域数 G とトークンの編集数 E，編集１回分の費用 Q，取消の費用 R に対し O(G + E + Q + R)
 * @param Src 解析用の本文
 * @param Selected 包む部分式の範囲
 * @param Edits トークンの修復と括弧の挿入の格納先
 * @param Originals トークンの修復の元の綴り（編集の前の位置，原文順，無ければ `nullptr`）
 * @throws FormatLimitExceeded 挿入後の解析が期限を超えた場合，又は挿入した括弧を囲みへ対応付けれない場合（フォーマッターの不具合）
 * @throws std::bad_alloc 編集のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::WrapExprs(
	ParsedTree &Src,
	const ExprGroups &Selected,
	std::vector<TextEdit> &Edits,
	std::vector<LexemeRestoration> *const Originals
) {
	// 原文順の修復領域の取得
	const std::vector<std::pair<uint32_t, uint32_t>> Groups(Selected.begin(), Selected.end());
	for(const std::pair<uint32_t, uint32_t> &Group : Groups) {
		Edits.push_back({ Group.first, Group.first, "(" });
		Edits.push_back({ Group.second, Group.second, ")" });
	}
	TextEdit::Apply(Src, Edits, false, &Groups);
	// トークンの元の綴りは，囲みの取消が位置を移せる様に同じ編集の位置で先に記録する
	if(Originals && !Originals->empty()) {
		size_t Next = 0;
		for(const AppliedEdit &Edit : Src.EditBatches.back()) {
			if(Next == Originals->size()) break;
			if(Edit.Start == (*Originals)[Next].Start && Edit.End == (*Originals)[Next].End) {
				Src.AddLexemeRestoration(Edit.NewStart, Edit.NewEnd, std::move((*Originals)[Next++].Original));
			}
		}
	}
	RevertUnwrappedGroups(Src, Groups);
	// 終了
	return;
}

/**
 * 最外のエラー領域の範囲の収集関数
 * エラーを含む部分木のノード数 N に対し O(N)
 * @param Src 解析済の本文
 * @return 原文順で重ならないエラー領域の範囲
 * @throws std::bad_alloc 範囲の列を確保出来ない場合
 * @throws std::length_error 列の要素数上限を超える場合
 */
std::vector<std::pair<uint32_t, uint32_t>> ParseAdapter::CollectErrorRanges(const ParsedTree &Src) {
	const TSNode Root = Src.GetRoot();
	std::vector<std::pair<uint32_t, uint32_t>> Ranges;
	if(Src.IsError(Root)) Ranges.emplace_back(Src.GetStart(Root), Src.GetEnd(Root));
	else if(ts_node_has_error(Root)) {
		WalkChildrenCursor(
			Root,
			[&Src, &Ranges](const TSNode Node) -> bool {
				if(Src.IsError(Node)) {
					Ranges.emplace_back(Src.GetStart(Node), Src.GetEnd(Node));
					// エラー領域の中へ降りない事の返戻
					return false;
				}
				// エラーを含む部分木だけへ降りる事の返戻
				return ts_node_has_error(Node);
			}
		);
	}
	// 原文順の範囲の返戻
	return Ranges;
}

/**
 * 解析用の囲みと同じ範囲で両端に丸括弧を持つノードの収集関数
 * 同じ範囲のノードは１本の祖先の列に並び，前順で後に訪れる物ほど深い為，囲み毎に最も深い物を残す（囲み毎に根から降りると，同じ親の下の囲みの数に対し２乗に為る）
 * 囲みと同じ範囲のノードは其の開きの位置を含む為，開きの位置を含むノードだけを辿る
 * 開きの位置を含むノード数 N と囲みの数 G に対し O(N + G log(G + 1))
 * @param Src 解析済の本文
 * @param Groups 囲みの開きと閉じの位置の組
 * @return 囲みの範囲（開きの位置を上位，閉じの直後の位置を下位の 32 ビットとするキー）毎の，両端に丸括弧を持つ最も深いノード（無ければ空のノード）
 * @throws std::bad_alloc 表を確保出来ない場合
 * @throws std::length_error 表の要素数が上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::unordered_map<uint64_t, TSNode> ParseAdapter::CollectParenNodes(
	const ParsedTree &Src,
	const std::span<const std::pair<uint32_t, uint32_t>> Groups
) {
	std::unordered_map<uint64_t, TSNode> Found;
	Found.reserve(Groups.size());
	// 囲みの開きの位置（原文順）
	std::vector<uint32_t> Opens;
	Opens.reserve(Groups.size());
	for(const std::pair<uint32_t, uint32_t> &Group : Groups) {
		Found.try_emplace(uint64_t{ Group.first } << 32 | Group.second + 1, TSNode{});
		Opens.push_back(Group.first);
	}
	std::ranges::sort(Opens);
	// 囲みと同じ範囲で両端に丸括弧を持つノードの記録
	const auto Record = [&Found, &Src](const TSNode Node) -> void {
		const std::unordered_map<uint64_t, TSNode>::iterator Entry =
		Found.find(uint64_t{ Src.GetStart(Node) } << 32 | Src.GetEnd(Node));
		if(Entry != Found.end()) {
			const uint32_t Count = Src.GetChildCount(Node);
			if(
				Count > 2 && Src.Is(Src.GetChild(Node, 0), Core::Role::OpeningParenToken) &&
				Src.Is(Src.GetChild(Node, Count - 1), Core::Role::ClosingParenToken)
			) Entry->second = Node;
		}
		// 終了
		return;
	};
	const TSNode Root = Src.GetRoot();
	// 木の無い本文の返戻
	if(ts_node_is_null(Root)) return Found;
	Record(Root);
	size_t NextOpen = 0;
	WalkChildrenCursor(
		Root,
		[&](const TSNode Node) -> bool {
			// ノードの始まり以後で最初の囲みの開きの位置（先行順の訪問は開始位置の昇順）
			const uint32_t Start = Src.GetStart(Node);
			while(NextOpen < Opens.size() && Opens[NextOpen] < Start) ++NextOpen;
			// 囲みの開きの位置を含まない部分木へ降りない事の返戻
			if(NextOpen == Opens.size() || Opens[NextOpen] >= Src.GetEnd(Node)) return false;
			Record(Node);
			// 開きを含む部分木を辿る事の返戻
			return true;
		}
	);
	// 囲み毎の丸括弧のノードの返戻
	return Found;
}

/**
 * 解析用の囲みを投影出来る丸括弧のノードと読めたかの判定関数
 * 投影は囲みと同じ範囲で両端に丸括弧を持つノードの唯一の式を元の親へ移す為，其の形と，逐語の本文に残るエラー領域の外に在る事を確かめる
 * 直接の子の数 C とエラー領域の数 K に対し O(C + log(K + 1))
 * @param Src 解析済の本文
 * @param ErrorRanges 原文順の最外のエラー領域の範囲
 * @param ParenNodes 囲みの範囲毎の両端に丸括弧を持つ最も深いノード（`CollectParenNodes` の結果）
 * @param Open 囲みの開きの位置
 * @param Close 囲みの閉じの位置
 * @return 投影出来る丸括弧のノードと読めた場合 `true`
 */
bool ParseAdapter::IsSyntheticWrapper(
	const ParsedTree &Src,
	const std::span<const std::pair<uint32_t, uint32_t>> ErrorRanges,
	const std::unordered_map<uint64_t, TSNode> &ParenNodes,
	const uint32_t Open,
	const uint32_t Close
) {
	const std::span<const std::pair<uint32_t, uint32_t>>::iterator After =
	std::ranges::upper_bound(ErrorRanges, Open, std::less<uint32_t>(), &std::pair<uint32_t, uint32_t>::first);
	// エラー領域の中の囲みは逐語の本文に残り，投影出来ない事の返戻
	if(After != ErrorRanges.begin() && std::prev(After)->second > Open) return false;
	const std::unordered_map<uint64_t, TSNode>::const_iterator Entry = ParenNodes.find(uint64_t{ Open } << 32 | Close + 1);
	// 囲みと同じ範囲の丸括弧のノードが無い事の返戻
	if(Entry == ParenNodes.end() || ts_node_is_null(Entry->second)) return false;
	const TSNode Node = Entry->second;
	const uint32_t Count = Src.GetChildCount(Node);
	uint32_t Exprs = 0;
	for(uint32_t Idx = 1; Idx + 1 < Count; ++Idx) {
		const TSNode Child = Src.GetChild(Node, Idx);
		Exprs += ts_node_is_named(Child) && !Src.Is(Child, Core::Role::Comment);
	}
	// 唯一の式を囲むかの返戻
	return Exprs == 1;
}

/**
 * 丸括弧のノードと読めなかった解析用の囲みの取消関数
 * 直前の編集で挿入した囲みの括弧を除き，取消後も読めない囲みが残れば，此の編集の残りの囲みも全て除く
 * 囲みの数 G，直前の編集数 E，ノード数 N，判定の費用 J，再解析の費用 Q に対し O(E + N + G (J + log(G + 1)) + Q)
 * @param Src 囲みを挿入した直後の解析用の本文
 * @param Groups 直前の編集で挿入した囲みの元の本文位置の組（編集に渡した順）
 * @throws FormatLimitExceeded 再解析が期限を超えた場合，又は挿入した括弧を囲みへ対応付けれない場合（フォーマッターの不具合）
 * @throws std::bad_alloc 編集又は位置の列を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RevertUnwrappedGroups(ParsedTree &Src, const std::span<const std::pair<uint32_t, uint32_t>> Groups) {
	// 囲みが無ければ終了
	if(Groups.empty()) return;
	// 挿入した括弧の現在の位置（同じ開きは内側，同じ閉じは外側の領域から，`TextEdit::Apply` と同じ順で対応付ける）
	std::unordered_map<uint32_t, std::vector<uint32_t>> Openings, Closings;
	for(const AppliedEdit &Applied : Src.EditBatches.back()) {
		if(Applied.Start != Applied.End || Applied.NewEnd != Applied.NewStart + 1) continue;
		if(Src[Applied.NewStart] == '(') Openings[Applied.Start].push_back(Applied.NewStart);
		else if(Src[Applied.NewStart] == ')') Closings[Applied.Start].push_back(Applied.NewStart);
	}
	std::vector<std::pair<uint32_t, uint32_t>> Placed;
	Placed.reserve(Groups.size());
	for(const std::pair<uint32_t, uint32_t> &Group : Groups) {
		std::vector<uint32_t> &Open = Openings[Group.first], &Close = Closings[Group.second];
		if(Open.empty() || Close.empty()) {
			throw FormatLimitExceeded("a synthetic group edit was not applied", FailureReason::FormatterDefect);
		}
		Placed.emplace_back(Open.back(), Close.back());
		Open.pop_back();
		Close.pop_back();
	}
	// 戻した囲みの現在の位置（取消の度に移し，最後に修復前の入力の位置へ戻す）
	std::vector<uint32_t> Unwrapped;
	for(bool IsRetried = false; !Placed.empty(); IsRetried = true) {
		const std::vector<std::pair<uint32_t, uint32_t>> ErrorRanges = CollectErrorRanges(Src);
		const std::unordered_map<uint64_t, TSNode> ParenNodes = CollectParenNodes(Src, Placed);
		std::vector<std::pair<uint32_t, uint32_t>> Kept, Failed;
		for(const std::pair<uint32_t, uint32_t> &Group : Placed) {
			(IsSyntheticWrapper(Src, ErrorRanges, ParenNodes, Group.first, Group.second) ? Kept : Failed).push_back(Group);
		}
		// 全ての囲みを読めた場合の終了
		if(Failed.empty()) break;
		// 取消の後も読めない囲みが残れば，取消の繰返を重ねず此の編集の囲みを全て除く
		if(IsRetried) {
			Failed.insert(Failed.end(), Kept.begin(), Kept.end());
			Kept.clear();
		}
		std::vector<uint32_t> Removed;
		Removed.reserve(Failed.size() << 1);
		for(const std::pair<uint32_t, uint32_t> &Group : Failed) {
			Removed.push_back(Group.first);
			Removed.push_back(Group.second);
			Unwrapped.push_back(Group.first);
		}
		std::ranges::sort(Removed);
		std::vector<TextEdit> Reverts;
		Reverts.reserve(Removed.size());
		for(const uint32_t Pos : Removed) Reverts.push_back({ Pos, Pos + 1, "" });
		TextEdit::Apply(Src, Reverts);
		const auto Shift = [&Removed](uint32_t &Pos) -> void {
			// 取り除いた括弧の数だけ前へ移す
			Pos -= static_cast<uint32_t>(std::ranges::lower_bound(Removed, Pos) - Removed.begin());
			// 終了
			return;
		};
		for(std::pair<uint32_t, uint32_t> &Group : Kept) {
			Shift(Group.first);
			Shift(Group.second);
		}
		for(uint32_t &Pos : Unwrapped) Shift(Pos);
		Placed = std::move(Kept);
	}
	for(const uint32_t Pos : Unwrapped) Src.UnwrappedOffsets.push_back(Src.OffsetInInput(Pos));
	// 終了
	return;
}

/**
 * 二項式の左右と演算子の取得関数
 * 直接の子の数 N，デコードデータの数 R に対し O(N + log R)
 * @param Src 解析用の本文
 * @param Precedence 入力内の宣言で確定した演算子の所属
 * @param Node 調べるノード
 * @return 対象の二項式なら其の部品
 * @throws std::bad_alloc 照会又は呼出先で用いるメモリーを確保出来ない場合
 * @throws std::length_error 照会又は呼出先で用いるテキスト・作業列の要素数上限を超える場合
 */
ParseAdapter::BinaryParts ParseAdapter::GetBinaryOf(const ParsedTree &Src, OperatorPrecedence &Precedence, const TSNode Node) {
	// 解析エラーの無い二項式でなければ部品を持たない事の返戻
	if(
		ts_node_is_null(Node) || !Src.Is(Node, Core::Role::BinaryPrecExpr) && !Src.Is(Node, Core::Role::ComposedTypeCast) ||
		Src.HasError(Node)
	) return {};
	std::array<TSNode, 3> Parts {};
	// 左右と演算子の３部品が無ければ対象外の返戻
	if(GetCodeChildren(Src, Node, Parts) != Parts.size()) return {};
	// 原文の演算子と優先順位の復元
	const LexemeRestoration *const Restoration = Src.GetRestorationAt(Src.GetStart(Parts[1]), Src.GetEnd(Parts[1]));
	const std::string_view Operator = Restoration ? std::string_view(Restoration->Original) : Src.GetView(Parts[1]);
	const Core::SyntaxRules &Rules = Src.GetRules();
	const std::unordered_map<std::string_view, int>::const_iterator Found = Rules.OperatorPrec.find(Operator);
	int Prec = (Src.Is(Node, Core::Role::ComposedTypeCast) || Src.GetReading().ReassociatedOperators.contains(Operator)) &&
	Found != Rules.OperatorPrec.end() ? Found->second : 0;
	// 標準の表で足りる入力では，宣言とグラフを収集しない
	if(!Prec && Src.Is(Parts[1], Core::Role::UserDefinedOperator)) Precedence.Collect();
	if(
		const std::unordered_map<std::string_view, int>::const_iterator Local = Precedence.Operators.find(Operator);
		!Prec && Local != Precedence.Operators.end()
	) {
		const int Id = Local->second;
		if(Id && Precedence.Groups[Id].IsDeclared && !Precedence.Groups[Id].IsInvalid && Precedence.Groups[Id].Order) Prec = Id;
	}
	// 演算子を葉として持つ二項式の部品の返戻
	return { Parts[0], Parts[2], Prec, Src.Is(Parts[1], Core::Role::UserDefinedOperator) && !Prec };
}

/**
 * 優先順位で連鎖を１度だけ簡約する関数
 * 連鎖のノード数 N，修復領域数 G，未照会の関係の探索費用 Q に対し O(N + G log G + Q)
 * @param Src 解析用の本文
 * @param Precedence 標準と入力内のグループの関係
 * @param Root 連鎖の根
 * @param Parts ノード毎に１度求めた連鎖の部品
 * @param Groups パーサーの結合と異なる部分式の格納先
 * @return 標準の結合を確定して組み直せれば `true`，未確定又は非結合の連鎖なら `false`
 * @throws std::bad_alloc 連鎖の作業列を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
bool ParseAdapter::CanCollectMisboundChain(
	ParsedTree &Src,
	OperatorPrecedence &Precedence,
	const TSNode Root,
	const ChainIdx &Parts,
	ExprGroups &Groups
) {
	// 演算子と被演算子の簡約の作業列
	std::vector<OperandSpan> Vals;
	std::vector<TSNode> Pending;
	// 演算子連鎖の先頭の簡約
	const auto Reduce = [&] -> void {
		// 未処理の演算子連鎖の部品の取得
		const TSNode Operation = Pending.back();
		Pending.pop_back();
		if(Parts.at(Operation.id).IsPrefix) Vals.back().Start = Src.GetStart(Operation);
		else {
			const OperandSpan Right = Vals.back();
			Vals.pop_back();
			Vals.back().End = Right.End;
		}
		if(
			const OperandSpan &Reduced = Vals.back();
			(Src.GetStart(Operation) != Reduced.Start || Src.GetEnd(Operation) != Reduced.End) &&
			(Reduced.Start != Src.GetStart(Root) || Reduced.End != Src.GetEnd(Root))
		) Groups.emplace(Reduced.Start, Reduced.End);
		// 終了
		return;
	};
	for(std::vector<std::pair<TSNode, bool>> Stack { { Root, false } }; !Stack.empty();) {
		const std::pair<TSNode, bool> Frame = Stack.back();
		Stack.pop_back();
		const TSNode Node = Frame.first;
		const ChainIdx::const_iterator Found = Parts.find(Node.id);
		if(Found == Parts.end()) {
			Vals.push_back({ Src.GetStart(Node), Src.GetEnd(Node) });
			continue;
		}
		const ChainParts &Shape = Found->second;
		// 型は値の作業列へ入れず，型変換を適用する前に左側の強い演算だけを確定する
		if(Frame.second && (!Shape.IsPostfix || Shape.HasTypeOperand)) while(!Pending.empty()) {
			const ChainParts &Top = Parts.at(Pending.back().id);
			const int Order = Precedence.Compare(Top.Prec, Shape.Prec);
			// 未確定の関係と非結合の連鎖は，此の根だけを保護する為に返す
			// 関係が未確定か，同格の演算子が非結合である事の返戻
			if(Order == 2 || !Order && !Precedence.GetAssociativity(Shape.Prec)) return false; // 比較の２は関係の未確定
			if(Order < 0 || !Order && Precedence.GetAssociativity(Shape.Prec) == 1) break;
			Reduce();
		}
		if(Shape.IsPostfix) {
			if(!Frame.second) {
				Stack.push_back({ Node, true });
				Stack.push_back({ Shape.Left, false });
			} else {
				// 後置の式は未簡約の最も右の値へ結び，二項・前置の式の簡約より先に範囲を確定する
				OperandSpan &Right = Vals.back();
				Right.End = Src.GetEnd(Node);
				// 前置の被演算子だけを包むと演算子の呼出へ誤読される為，前置の式全体の簡約へ任せる
				if(
					!Shape.HasTypeOperand && Right.Start != Src.GetStart(Shape.Left) && (Pending.empty() || !Parts.at(Pending.back().id).IsPrefix)
				) Groups.emplace(Right.Start, Right.End);
			}
			continue;
		}
		if(Shape.IsPrefix) {
			Pending.push_back(Node);
			Stack.push_back({ Shape.Left, false });
			continue;
		}
		if(!Frame.second) {
			Stack.push_back({ Shape.Right, false });
			Stack.push_back({ Node, true });
			Stack.push_back({ Shape.Left, false });
			continue;
		}
		Pending.push_back(Node);
	}
	while(!Pending.empty()) Reduce();
	// 標準の結合を確定した連鎖の返戻
	return true;
}

/**
 * 値の名前を型と読んだ比較・乗算の読みの修復関数
 * 使う位置で値の宣言を確認出来る裸の名前だけを解析用の括弧で包み，型・未確定の名前・修飾名は読み替えない
 * 候補数 C，名前の長さの和 L，同名の宣言数 D，インクルード数 I，修復数 K に対し O(C + L + C(log(D + 1) + log(I + 1)) + K log K) と世代毎の親子表・必要な再解析・宣言収集の費用
 * @param Src 解析済の本文（必要な束縛は最初の照会で収集）
 * @throws FormatLimitExceeded 挿入後の解析が期限を超えた場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード又はテキストの位置が範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairValDecls(ParsedTree &Src) {
	// 値の名前を含む修復範囲の収集
	ExprGroups Groups;
	// 親子表の１度のカーソル走査で記録した候補だけを原文順に読む
	Src.RecordNodeRelations();
	for(const uint32_t Relation : Src.Syntax.Relations->DeclCandidates) {
		const ParsedChild &CanRecord = Src.GetNodeAt(Relation);
		const TSNode Node = CanRecord.Node;
		const Core::RoleSet &Roles = Src.GetProfile().GetKindOf(CanRecord.Symbol).Roles;
		// 括弧付宣言の修復も，候補が在る場合だけ共通の表を要する
		if(!Src.HasCollectedNames() && Roles.test(static_cast<size_t>(Core::Role::ExprStmt)) && Src.ReadParenthesizedDecl(Node)) {
			Src.CollectDeclaredNames();
		}
		// 括弧付宣言の候補は上で扱い，型の名前を式へ戻す候補だけを残す（エラーを含む宣言は式の読みも確定せず，解析用の括弧がキャストへ読まれ得る）
		if(
			!Roles.test(static_cast<size_t>(Core::Role::PotentialExprDecl)) &&
			!(Roles.test(static_cast<size_t>(Core::Role::ParamDecl)) && Src.Is(Src.GetParentOf(Node), Core::Role::DeclaratorParams)) ||
			CanRecord.HasError
		) continue;
		const TSNode Type = Src.GetFieldChild(Node, Core::ChildRole::Type);
		TSNode Name = Type;
		if(Src.Is(Name, Core::Role::TemplateInstantiationType) && Src.GetReading().CanMisreadTemplateDecls) {
			Name = ts_node_named_child(Name, 0);
		}
		// 裸の名前でない型候補と曖昧でない型候補の読飛（曖昧性は修復で包める裸の型候補だけで照会する）
		// 初期化子を持つ宣言は式へ読むと代入の左辺が演算の式に為り，文法が解析用の括弧をキャストと読む為に読み替えない
		// 型の前に `static`，`const` 等の指定子を持つ宣言は式文に為らない
		if(
			!Src.Is(Name, Core::Role::TypeName) || ts_node_child_count(Name) || !ts_node_eq(ts_node_child(Node, 0), Type) ||
			Src.Is(Src.GetFieldChild(Node, Core::ChildRole::Declarator), Core::Role::InitDeclarator) || !Src.IsAmbiguousDeclType(Node, Type)
		) continue;
		if(const uint32_t Use = Src.GetStart(Node); Src.IsDeclaredName(Src.GetView(Name), Use)) {
			Groups.emplace(Src.GetStart(Name), Src.GetEnd(Name));
		}
	}
	// 読違を持たない本文の終了
	if(Groups.empty()) return;
	std::vector<TextEdit> Edits;
	WrapExprs(Src, Groups, Edits);
	// 修復した構文の宣言と位置の再収集
	Src.CollectDeclaredNames();
	// 終了
	return;
}

/**
 * 前置・二項・後置の演算子の結合の修復関数
 * 後置の式の受手を最も右の値として先に確定し，呼出・添字・参照の外側も同じ連鎖で簡約する
 * ノード数 N と修復領域数 G，関係の照会・トークン復元・編集１回分の費用 Q に対し O(N + G log G + Q)
 * @param Src 解析用の本文
 * @throws FormatLimitExceeded 挿入後の解析が期限を超えた場合
 * @throws std::bad_alloc 修復計画のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairOperatorBindings(ParsedTree &Src) {
	// ノード毎の演算子連鎖の部品の収集準備
	ChainIdx Parts;
	std::vector<std::pair<TSNode, bool>> Roots; // 根と，前置又は二項の演算を含むか
	std::vector<TSNode> ProtectionRoots; // 走査経路で共有する連鎖の最外の根
	std::vector<TSNode> RootProtections; // 簡約の根毎の優先順位境界を含む保護対象
	OperatorPrecedence Precedence(Src);
	std::vector<TextEdit> Edits;
	std::vector<LexemeRestoration> Originals;
	const ReadingRules &Reading = Src.GetReading();
	WalkRecordedChildren(
		Src,
		Src.GetRoot(),
		[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
			const TSNode Parent = Ancestors.back();
			ProtectionRoots.resize(Ancestors.size());
			const bool IsChain = Src.Is(Node, Core::Role::BinaryPrecExpr) || Src.Is(Node, Core::Role::PrefixExpr) ||
			Src.Is(Node, Core::Role::PostfixBindingExpr) || Src.Is(Node, Core::Role::OperatorPrecBoundary) ||
			Src.Is(Node, Core::Role::ConditionalOperatorExpr);
			const TSNode Protection = IsChain ? ts_node_is_null(ProtectionRoots.back()) ? Node : ProtectionRoots.back() : TSNode{};
			ProtectionRoots.push_back(Protection);
			// コードの連鎖へ通常コメントを含めない事の返戻
			if(Src.Is(Node, Core::Role::Comment)) return false;
			const std::string_view Kind = Src.GetProfile().GetSymbolName(Src.GetSymbol(Node));
			// 宣言の属性を再走査しない事の返戻
			if(Kind == Reading.OperatorDeclarationNode || Kind == Reading.PrecedenceGroupNode) return false;
			// 二項式の被演算子と優先順位の取得
			const BinaryParts Binary = GetBinaryOf(Src, Precedence, Node);
			if(Binary.IsUnknown) Src.ProtectedOperatorChains.emplace_back(Src.GetStart(Protection), Src.GetEnd(Protection));
			if(Binary.Prec || Binary.IsUnknown) {
				const bool HasTypeOperand = Src.Is(Node, Core::Role::ComposedTypeCast);
				Parts.emplace(Node.id, ChainParts{ Binary.Left, Binary.Right, Binary.Prec, 0, false, HasTypeOperand, HasTypeOperand });
			} else if(Src.Is(Node, Core::Role::PrefixExpr)) {
				if(
					std::array<TSNode, 2> Children {};
					GetCodeChildren(Src, Node, Children) == Children.size() && !Src.Is(Children[0], Core::Role::DotToken)
				) Parts.emplace(Node.id, ChainParts{ Children[1], {}, std::numeric_limits<int>::max(), 0, true, false });
			} else if(Reading.DoesMisbindPostfixOperand && Src.Is(Node, Core::Role::PostfixBindingExpr) && !Src.HasError(Node)) {
				if(std::array<TSNode, 1> Children {}; GetCodeChildren(Src, Node, Children)) {
					Parts.emplace(Node.id, ChainParts{ Children[0], {}, 0, 0, false, true });
				}
			}
			if(const ChainIdx::iterator Current = Parts.find(Node.id); Current != Parts.end()) {
				// 同じ連鎖の根を直接参照し，演算子の無い後置連鎖を簡約の対象にしない
				if(const ChainIdx::const_iterator Up = Parts.find(Parent.id); Up == Parts.end()) {
					Current->second.RootIdx = Roots.size();
					Roots.emplace_back(Node, false);
					RootProtections.push_back(Protection);
				} else Current->second.RootIdx = Up->second.RootIdx;
				Roots[Current->second.RootIdx].second |= !Current->second.IsPostfix || Current->second.HasTypeOperand;
			}
			if(Src.Is(Node, Core::Role::UserDefinedOperator)) {
				const std::string_view Original = Src.GetView(Node);
				if(
					const std::unordered_map<std::string_view, std::string_view>::const_iterator StandIn = Reading.OperatorStandIns.find(Original);
					Src.Is(Parent, Core::Role::BinaryPrecExpr) && StandIn != Reading.OperatorStandIns.end()
				) {
					TextEdit::Push(Src.GetStart(Node), Src.GetEnd(Node), std::string(StandIn->second), Edits);
					Originals.push_back({ Src.GetStart(Node), Src.GetEnd(Node), std::string(Original) });
				}
				// 演算子の子を重ねて集めない事の返戻
				return false;
			}
			// 括弧で分かれた別の連鎖も辿る事の返戻
			return true;
		}
	);
	ExprGroups Groups;
	for(const std::pair<TSNode, bool> &Root : Roots) {
		if(!Root.second) continue;
		ExprGroups Selected;
		if(CanCollectMisboundChain(Src, Precedence, Root.first, Parts, Selected)) Groups.insert(Selected.begin(), Selected.end());
		else {
			const TSNode Protection = RootProtections[Parts.at(Root.first.id).RootIdx];
			Src.ProtectedOperatorChains.emplace_back(Src.GetStart(Protection), Src.GetEnd(Protection));
		}
	}
	// 外側の未確定な連鎖へ内側の修復を適用しない
	std::ranges::sort(Src.ProtectedOperatorChains);
	size_t Count = 0;
	for(const std::pair<uint32_t, uint32_t> &Range : Src.ProtectedOperatorChains) {
		if(Count && Range.first < Src.ProtectedOperatorChains[Count - 1].second) {
			Src.ProtectedOperatorChains[Count - 1].second = std::max(Src.ProtectedOperatorChains[Count - 1].second, Range.second);
		} else Src.ProtectedOperatorChains[Count++] = Range;
	}
	Src.ProtectedOperatorChains.resize(Count);
	const auto IsProtected = [&](const uint32_t Start, const uint32_t End) -> bool {
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After =
		std::upper_bound(Src.ProtectedOperatorChains.begin(), Src.ProtectedOperatorChains.end(), std::pair{ Start, UINT32_MAX });
		// 保護した範囲に属する編集かの返戻
		return After != Src.ProtectedOperatorChains.begin() && Start < std::prev(After)->second && End <= std::prev(After)->second;
	};
	std::erase_if(
		Edits,
		[&](const TextEdit &Edit) -> bool {
			/* 保護範囲に属するかの返戻 */ return IsProtected(Edit.StartPos, Edit.EndPos);
		}
	);
	std::erase_if(
		Originals,
		[&](const LexemeRestoration &Original) -> bool {
			/* 保護範囲に属するかの返戻 */ return IsProtected(Original.Start, Original.End);
		}
	);
	std::erase_if(
		Groups,
		[&](const std::pair<uint32_t, uint32_t> &Group) -> bool {
			/* 保護範囲に属するかの返戻 */ return IsProtected(Group.first, Group.second);
		}
	);
	// トークンの置換と全ての囲みの一括適用
	WrapExprs(Src, Groups, Edits, &Originals);
	// 終了
	return;
}

/**
 * 構築の被呼出側と型引数の結合の修復関数
 * パーサーが実引数の無い構築の外へ結んだ後置の式を被呼出側に含め，型引数より前の単項演算子は外へ出す
 * 後置の式の連鎖は最初の呼出迄を１度に含め，ネストする修復領域も同じ木から全て求める
 * ノード数 N と修復領域数 G，編集１回分の費用 Q に対し O(N + G log G + Q)
 * @param Src 解析用の本文
 * @throws FormatLimitExceeded 挿入後の解析が期限を超えた場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード又はテキストの位置が範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairConstructionBindings(ParsedTree &Src) {
	// 後置の式と構築の結合の照合
	// 構築の外へ結ばれ得る後置の式の役割か
	const auto IsPostfixRole = [](const Core::RoleSet &Roles) -> bool {
		// 非空のアサーション・メンバー・添字・呼出の式の役割かの返戻
		return Roles.test(static_cast<size_t>(Core::Role::CallExpr)) || Roles.test(static_cast<size_t>(Core::Role::MemberExpr)) ||
		Roles.test(static_cast<size_t>(Core::Role::NonNullExpr)) || Roles.test(static_cast<size_t>(Core::Role::SubscriptExprNode));
	};
	// 構築の外へ結ばれ得る後置の式か
	const auto IsPostfix = [&Src, &IsPostfixRole](const TSNode Node) -> bool {
		// 空でないノードの記号の役割が後置の式かの返戻
		return !ts_node_is_null(Node) && IsPostfixRole(Src.GetProfile().GetKindOf(Src.GetSymbol(Node)).Roles);
	};
	ExprGroups Groups;
	WalkRecordedChildren(
		Src,
		Src.GetRoot(),
		[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
			// 訪ねたノードの文法の定義の役割（ノード毎に記号を１度だけ読む）
			const Core::RoleSet &Roles = Src.GetProfile().GetKindOf(Src.GetSymbol(Node)).Roles;
			// 具体化の式か
			const bool IsInstantiation = Roles.test(static_cast<size_t>(Core::Role::Instantiation));
			// 具体化でも後置の式でもないノードは何れの修復の対象にも為らない為，最初の子を読まずに其の子を辿る事の返戻
			if(!IsInstantiation && !IsPostfixRole(Roles)) return true;
			// コンストラクターの最初の名前付の子の取得
			const TSNode First = ts_node_named_child(Node, 0);
			if(IsInstantiation && Src.Is(First, Core::Role::UnaryOperation)) {
				// 型引数より前の単項演算子の被演算子と型引数の範囲
				if(const uint32_t Count = ts_node_named_child_count(First)) {
					Groups.emplace(Src.GetStart(ts_node_named_child(First, Count - 1)), Src.GetEnd(Node));
				}
				// 具体化の内側も辿る事の返戻
				return true;
			}
			// 実引数の無い構築を後置の式が包まないノードの子を辿る事の返戻
			if(
				!Src.Is(First, Core::Role::Construction) || !ts_node_is_null(Src.GetFieldChild(First, Core::ChildRole::Args)) ||
				!IsPostfix(Node)
			) return true;
			// 構築の外へ結ばれた後置の式の連鎖の最も外の式（最初の呼出で止め，其の実引数は構築の実引数）
			TSNode Top = Node;
			for(size_t Depth = Ancestors.size(); Depth && !Src.Is(Top, Core::Role::CallExpr);) {
				const TSNode Up = Ancestors[--Depth];
				if(!IsPostfix(Up) || !ts_node_eq(ts_node_named_child(Up, 0), Top)) break;
				Top = Up;
			}
			// 被構築の式から後置の式の連鎖の終わり（呼出は実引数の前）迄
			if(
				const TSNode Constructor = ts_node_named_child(First, 0), Args = Src.GetFieldChild(Top, Core::ChildRole::Args);
				!ts_node_is_null(Constructor)
			) Groups.emplace(Src.GetStart(Constructor), ts_node_is_null(Args) ? Src.GetEnd(Top) : Src.GetStart(Args));
			// ネストする構築も辿る事の返戻
			return true;
		}
	);
	// 修復領域を持たない本文の終了
	if(Groups.empty()) return;
	// 誤って結ばれた部分式の囲み
	std::vector<TextEdit> Edits;
	WrapExprs(Src, Groups, Edits);
	// 終了
	return;
}

/**
 * 文脈上の語と同じ名前の呼出を其の語の文と読んだエラーの読直関数
 * パーサーは Python の `type(x).y = v` 等，語 `type` の後に別名の名前以外が続く文を型の別名の文と読む為，語を解析用の括弧で包んで呼出の式と読ませる
 * 記録済なら候補数 K，未記録なら本文の長さ B と訪問数 V，再解析１回分の費用 Q に対し O(K + Q) 又は O(B + V + Q)
 * @param Src 解析用の本文
 * @throws FormatLimitExceeded 挿入後の解析が期限を超えた場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード又はテキストの位置が範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairSoftKeywordCalls(ParsedTree &Src) {
	// 呼出の読直範囲の収集
	ExprGroups Groups;
	// 語と同名の呼出を読み直す範囲を収集するラムダ
	const auto Collect = [&](const TSNode Node) -> void {
		// 別名の名前（型の包みの中の名前か，型の仮引数を付けた名前の頭）
		const TSNode Left = Src.GetFieldChild(Node, Core::ChildRole::Left);
		TSNode Name = ts_node_is_null(Left) ? TSNode{} : ts_node_named_child(Left, 0);
		if(Src.Is(Name, Core::Role::TypeApplication)) Name = ts_node_named_child(Name, 0);
		if(const TSNode Keyword = ts_node_child(Node, 0); !Src.Is(Name, Core::Role::Identifier)) {
			Groups.emplace(Src.GetStart(Keyword), Src.GetEnd(Keyword));
		}
		// 終了
		return;
	};
	// 修復前に記録済なら候補だけを読み，未記録の世代の表は此の判定の為だけに作らない
	if(Src.Syntax.HasParents) for(const uint32_t Relation : Src.Syntax.Relations->SoftKeywordCandidates) {
		Collect(Src.GetNodeAt(Relation).Node);
	} else {
		const TSNode Root = Src.GetRoot();
		const std::string_view Text = Src.GetCodeText(), Head = Src.GetReading().SoftKeywordCallHead;
		// 欠落した語を持ち得る木は全走査を保ち，正常な木では対象の語を含む経路だけ辿る
		const bool ShouldPrune = !ts_node_has_error(Root) && !Head.empty();
		std::vector<uint32_t> Heads;
		if(ShouldPrune) for(size_t Pos = Text.find(Head); Pos != std::string_view::npos; Pos = Text.find(Head, Pos + Head.size())) {
			Heads.push_back(static_cast<uint32_t>(Pos));
		}
		size_t NextHead = 0;
		WalkChildrenCursor(
			Root,
			[&](const TSNode Node) -> bool {
				// 枝刈の要否の判定
				if(ShouldPrune) {
					const uint32_t Start = Src.GetStart(Node);
					while(NextHead < Heads.size() && Heads[NextHead] < Start) ++NextHead;
					// 先頭の語を含まない部分木へ降りない事の返戻
					if(NextHead == Heads.size() || Heads[NextHead] >= Src.GetEnd(Node)) return false;
				}
				// 型の別名の文でないノードの子を辿る事の返戻
				if(!Src.Is(Node, Core::Role::TypeAlias)) return true;
				Collect(Node);
				// 文の中に別の文は無い為に子を辿らない事の返戻
				return false;
			}
		);
	}
	std::vector<TextEdit> Edits;
	if(!Groups.empty()) WrapExprs(Src, Groups, Edits);
	// 終了
	return;
}
