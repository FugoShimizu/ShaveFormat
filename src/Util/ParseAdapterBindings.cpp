#include "ParseAdapter.hpp"
#include "FormatLimitExceeded.hpp"
#include "ParsedTree.hpp"
#include "SyntaxParser.hpp"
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
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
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
				if(Src.GetSymbol(Child) != Reading.PrecedenceAttributeSymbol) return true;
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
			const TSSymbol Kind = Child.Symbol;
			if(Kind != Reading.PrecedenceGroupSymbol && Kind != Reading.OperatorDeclarationSymbol) continue;
			std::array<TSNode, 6> Parts{};
			const size_t Count = GetCodeChildren(Src, Node, Parts);
			if(Count > Parts.size() || Count < 3) continue;
			if(Kind == Reading.PrecedenceGroupSymbol) {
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
		std::vector<int> Pending{Lower};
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
 * 再解析で丸括弧のノードと読めなかった囲みと，１つのトークンと読めなかった置換は原文へ戻す（整形仕様 5.2）
 * 領域数 G とトークンの編集数 E，復元の記録の数 L，割れた置換の数 F，編集１回分の費用 Q，取消の費用 R に対し O(G + E log(L + 1) + FL + Q + R)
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
		Edits.push_back({Group.first, Group.first, "("});
		Edits.push_back({Group.second, Group.second, ")"});
	}
	TextEdit::Apply(Src, Edits, false, &Groups);
	// トークンの元の綴りは，囲みの取消が位置を移せる様に同じ編集の位置で先に記録する
	std::vector<uint32_t> Restored;
	if(Originals && !Originals->empty()) {
		size_t Next = 0;
		for(const AppliedEdit &Edit : Src.EditBatches.back()) {
			if(Next == Originals->size()) break;
			if(Edit.Start == (*Originals)[Next].Start && Edit.End == (*Originals)[Next].End) {
				Src.AddLexemeRestoration(Edit.NewStart, Edit.NewEnd, std::move((*Originals)[Next++].Original));
				Restored.push_back(Edit.NewStart);
			}
		}
	}
	// 囲みの取消は復元の記録の数と順を変えない為，番号で追う
	std::vector<LexemeRestoration> &Restorations = Src.LexemeRestorations;
	for(uint32_t &Item : Restored) {
		Item = static_cast<uint32_t>(
			std::ranges::lower_bound(Restorations, Item, std::less<uint32_t>(), &LexemeRestoration::Start) - Restorations.begin()
		);
	}
	RevertUnwrappedGroups(Src, Groups);
	// エラーからの回復で複数のトークンへ割れた置換は，元の綴りを１つのトークンへ戻せない為，置換を取り消す
	std::vector<TextEdit> Reverts;
	size_t Kept = Restored.empty() ? Restorations.size() : Restored.front(); // 残す記録の置場
	std::vector<uint32_t>::const_iterator Item = Restored.cbegin();
	for(size_t Idx = Kept; Idx < Restorations.size(); ++Idx) {
		LexemeRestoration &Record = Restorations[Idx];
		if(Item != Restored.cend() && *Item == Idx) {
			++Item;
			const TSNode Leaf = ts_node_descendant_for_byte_range(Src.GetRoot(), Record.Start, Record.End);
			if(ts_node_child_count(Leaf) || Src.GetStart(Leaf) != Record.Start || Src.GetEnd(Leaf) != Record.End) {
				Reverts.push_back({Record.Start, Record.End, std::move(Record.Original)});
				continue;
			}
		}
		if(Kept != Idx) Restorations[Kept] = std::move(Record);
		++Kept;
	}
	Restorations.resize(Kept);
	if(!Reverts.empty()) TextEdit::Apply(Src, Reverts);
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
		Found.try_emplace(uint64_t{Group.first} << 32 | Group.second + 1, TSNode{});
		Opens.push_back(Group.first);
	}
	std::ranges::sort(Opens);
	// 囲みと同じ範囲で両端に丸括弧を持つノードの記録
	const auto Record = [&Found, &Src](const TSNode Node) -> void {
		const std::unordered_map<uint64_t, TSNode>::iterator Entry = Found.find(uint64_t{Src.GetStart(Node)} << 32 | Src.GetEnd(Node));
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
	const std::unordered_map<uint64_t, TSNode>::const_iterator Entry = ParenNodes.find(uint64_t{Open} << 32 | Close + 1);
	// 囲みと同じ範囲の丸括弧のノードが無い事の返戻
	if(Entry == ParenNodes.end() || ts_node_is_null(Entry->second)) return false;
	const TSNode Node = Entry->second;
	const uint32_t Count = Src.GetChildCount(Node);
	uint32_t Exprs = 0;
	for(uint32_t Idx = 1; Idx + 1 < Count; ++Idx) {
		const TSNode Child = Src.GetChild(Node, Idx);
		// 内容を式と読めなかった囲みの返戻
		if(Src.IsError(Child)) return false;
		Exprs += ts_node_is_named(Child) && !Src.Is(Child, Core::Role::Comment);
	}
	// 唯一の式を囲むかの返戻
	return Exprs == 1;
}

/**
 * 丸括弧のノードと読めなかった解析用の囲みの取消関数
 * 直前の編集で挿入した囲みの括弧を除き，取消後も読めない囲みが残れば，此の編集の残りの囲みも全て除く
 * 仮引数の並びと読まれた囲みは型の読みを変えて居ない為，保護する位置とせずに括弧だけを除く（`std::size((alpha))` を，括弧付宣言子を持つ型と読む形）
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
		std::vector<uint32_t> Removed;
		for(const std::pair<uint32_t, uint32_t> &Group : Placed) {
			if(!IsSyntheticWrapper(Src, ErrorRanges, ParenNodes, Group.first, Group.second)) Failed.push_back(Group);
			else if(Src.Is(ParenNodes.at(uint64_t{Group.first} << 32 | Group.second + 1), Core::Role::DeclaratorParams)) {
				Removed.push_back(Group.first);
				Removed.push_back(Group.second);
			} else Kept.push_back(Group);
		}
		// 全ての囲みを式と読めた場合の終了
		if(Failed.empty() && Removed.empty()) break;
		// 取消の後も読めない囲みが残れば，取消の繰返を重ねず此の編集の囲みを全て除く
		if(IsRetried && !Failed.empty()) {
			Failed.insert(Failed.end(), Kept.begin(), Kept.end());
			Kept.clear();
		}
		Removed.reserve(Removed.size() + (Failed.size() << 1));
		for(const std::pair<uint32_t, uint32_t> &Group : Failed) {
			Removed.push_back(Group.first);
			Removed.push_back(Group.second);
			Unwrapped.push_back(Group.first);
		}
		std::ranges::sort(Removed);
		std::vector<TextEdit> Reverts;
		Reverts.reserve(Removed.size());
		for(const uint32_t Pos : Removed) Reverts.push_back({Pos, Pos + 1, ""});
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
	std::array<TSNode, 3> Parts{};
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
	return {Parts[0], Parts[2], Prec, Src.Is(Parts[1], Core::Role::UserDefinedOperator) && !Prec};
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
	for(std::vector<std::pair<TSNode, bool>> Stack{{Root, false}}; !Stack.empty();) {
		const std::pair<TSNode, bool> Frame = Stack.back();
		Stack.pop_back();
		const TSNode Node = Frame.first;
		const ChainIdx::const_iterator Found = Parts.find(Node.id);
		if(Found == Parts.end()) {
			Vals.push_back({Src.GetStart(Node), Src.GetEnd(Node)});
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
				Stack.push_back({Node, true});
				Stack.push_back({Shape.Left, false});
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
			Stack.push_back({Shape.Left, false});
			continue;
		}
		if(!Frame.second) {
			Stack.push_back({Shape.Right, false});
			Stack.push_back({Node, true});
			Stack.push_back({Shape.Left, false});
			continue;
		}
		Pending.push_back(Node);
	}
	while(!Pending.empty()) Reduce();
	// 標準の結合を確定した連鎖の返戻
	return true;
}

/**
 * マクロの呼出の，式と読めない実引数の修復関数
 * 記号だけの実引数（`intop(+, a, b)`）はマクロの呼出でだけ正しい為，関数形式のマクロに為り得る名前の呼出だけを対象とする（整形仕様 5.2，5.7.2）
 * 空置換の呼出の実引数は式を要求しない為，丸括弧の対応だけで範囲を求める
 * 空の実引数には名前を補い，記号又は実引数列は同じ長さの名前へ替えて読み直し，投影で原文の綴りへ戻す
 * パーサーは，呼出を宣言子と読む事，開括弧をエラーへ含める事，閉じを開括弧の直後に補う事が在る為，並びの範囲は開括弧からトークンの対で求める
 * ノード数 N，走査する本文の長さ L，マクロの状態の照会の費用の総和 Q に対し O(N + L + Q) と必要な再解析の費用
 * @param Src 解析済の本文
 * @throws FormatLimitExceeded 編集が逐語保持する範囲を上書きした場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード又はテキストの位置が範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairSymbolArgs(ParsedTree &Src) {
	// エラーを含まない木の終了
	if(!ts_node_has_error(Src.GetRoot())) return;
	const std::string_view Code = Src.GetCodeText();
	// マクロの候補と確定した呼出の区別
	struct Opening {
		uint32_t Start;
		bool IsEmpty;
		bool CanFill;
	};
	std::vector<Opening> Opens;
	Src.RecordNodeRelations();
	TSNode Last{}; // 直前の，コメントを除くトークン
	for(uint32_t Idx = 0; Idx < Src.GetRelationCount(); ++Idx) {
		const ParsedChild &Leaf = Src.GetNodeAt(Idx);
		const uint32_t Start = Leaf.GetStart();
		if(Start >= Leaf.End || !Src.GetChildrenAt(Idx).empty() || Src.Is(Leaf.Node, Core::Role::Comment)) continue;
		const TSNode Callee = std::exchange(Last, Leaf.Node);
		if(Code.substr(Start, Leaf.End - Start) != "(") continue;
		const TSNode Host = Src.GetParentOf(Leaf.Node);
		if(!Src.Is(Callee, Core::Role::Identifier) && !Src.Is(Callee, Core::Role::TypeName) || !ts_node_has_error(Host)) continue;
		const ParsedTree::MacroFacts Facts = Src.GetMacroFacts(Src.GetView(Callee), Src.GetStart(Callee));
		const bool IsFunction = Facts.State == ParsedTree::MacroState::Defined && Facts.IsFunctionLike;
		const bool IsEmpty =
		IsFunction && Facts.Body && !Facts.Body->Branches && Facts.Body->Signature.ends_with(std::string_view("\0\0", 2));
		if(
			!IsFunction && !ts_node_is_error(Host) && !Src.Is(Host, Core::Role::ArgSeq) &&
			!Src.Is(Host, Core::Role::ParenthesizedDeclarator)
		) continue;
		if(!IsFunction && Facts.State != ParsedTree::MacroState::Unknown && !Facts.IsCyclic) continue;
		// 可変長の実引数を文字列化する場合は区切も値の一部として扱う
		const bool IsVariadic = Facts.Body && Facts.Body->VariadicParam != std::numeric_limits<uint32_t>::max();
		const ParsedTree::MacroCall *const Call = IsVariadic ? Src.GetMacroCall(Start, Src.GetEnd(Callee), TSNode{}) : nullptr;
		Opens.emplace_back(
			Start,
			IsEmpty,
			IsFunction && !(Call && Call->Uses & static_cast<uint8_t>(ParsedTree::MacroUse::Stringized))
		);
	}
	// 読取中の括弧の並びの状態
	struct ArgGroup {
		bool IsTarget; // 対象の呼出の並びか
		bool CanFill; // 空の実引数を補えるか
		bool HasSeparator = false; // 区切を読んだか
		bool IsSymbol = false; // 読取中の実引数が，括弧でない記号から始まるか
		uint32_t First = 0; // 読取中の実引数の始まり
		uint32_t End = 0; // 読取中の実引数の終わり
	};
	std::vector<TextEdit> Edits;
	std::vector<ArgGroup> Groups;
	ParsedTree::MacroToken Token{};
	for(size_t Next = 0; Next < Opens.size();) {
		size_t Pos = Opens[Next].Start;
		while(Pos < Code.size() && Src.ReadMacroToken(Code, Pos, Token)) {
			const uint32_t Start = static_cast<uint32_t>(Token.Text.data() - Code.data());
			const bool IsOpen = Token.Text == "(" || Token.Text == "[" || Token.Text == "{";
			const bool IsClose = Token.Text == ")" || Token.Text == "]" || Token.Text == "}";
			if(!Groups.empty()) {
				ArgGroup &Group = Groups.back();
				if(IsClose || Token.Text == ",") {
					if(Group.CanFill && !Group.End && (Group.HasSeparator || !IsClose)) Edits.push_back({Start, Start, "_"});
					if(Group.IsTarget && Group.IsSymbol && Src.GetRules().GetTokenDef(Code.substr(Group.First, Group.End - Group.First))) {
						// 記号だけを囲む括弧に括弧が続く形は，型の後の抽象の宣言子（`T (*)(…)`）とも読める為，対象としない
						ParsedTree::MacroToken After{};
						size_t AfterPos = Pos;
						if(Group.HasSeparator || !IsClose || !Src.ReadMacroToken(Code, AfterPos, After) || After.Text != "(" && After.Text != "[") {
							Edits.push_back({Group.First, Group.End, std::string(Group.End - Group.First, '_')});
						}
					}
					if(!IsClose) {
						Group = {Group.IsTarget, Group.CanFill, true};
						continue;
					}
					Groups.pop_back();
					if(Groups.empty()) break;
					Groups.back().End = static_cast<uint32_t>(Pos);
					continue;
				}
				if(!Group.End) {
					Group.First = Start;
					Group.IsSymbol = !IsOpen && !Token.IsIdentifier && !Token.IsOpaque;
				}
				Group.End = static_cast<uint32_t>(Pos);
			}
			if(!IsOpen) continue;
			const bool IsTarget = Next < Opens.size() && Opens[Next].Start == Start;
			if(IsTarget && Opens[Next].IsEmpty) {
				// 展開で消える実引数列の，前処理トークンの範囲の読取
				uint32_t First = 0, End = 0, Depth = 1;
				while(Src.ReadMacroToken(Code, Pos, Token)) {
					if(Token.Text == "(") ++Depth;
					else if(Token.Text == ")" && !--Depth) break;
					if(!First) First = static_cast<uint32_t>(Token.Text.data() - Code.data());
					End = static_cast<uint32_t>(Pos);
				}
				if(!Depth && End) Edits.push_back({First, End, std::string(End - First, '_')});
				while(Next < Opens.size() && Opens[Next].Start < Pos) ++Next;
				if(Groups.empty()) break;
				Groups.back().End = static_cast<uint32_t>(Pos);
				continue;
			}
			Groups.push_back({IsTarget, IsTarget && Opens[Next].CanFill});
			Next += IsTarget;
		}
		Groups.clear();
		// 走査を終えた範囲の開括弧を除く
		while(Next < Opens.size() && Opens[Next].Start < Pos) ++Next;
	}
	// 対象の実引数を持たない本文の終了
	if(Edits.empty()) return;
	const std::string Text(Code);
	TextEdit::Apply(Src, Edits);
	// 名前へ替えた記号は，トークンの種類を変えずに綴りだけを戻す
	std::vector<LexemeRestoration> Added;
	for(const AppliedEdit &Edit : Src.EditBatches.back()) {
		Added.push_back({Edit.NewStart, Edit.NewEnd, Text.substr(Edit.Start, Edit.End - Edit.Start), Edit.Start == Edit.End});
	}
	MergeLexemeRestorations(Src, Added);
	// 終了
	return;
}

/**
 * 仮引数の並びを直接の初期化の実引数と読んだ宣言と，関数の空の本体を初期化子の並びと読んだ宣言の修復関数
 * 型の変換の結果の呼出・添字とも読める `T (*name)()` は，基本型の変換の結果を呼び出せず，型の名前でも宣言と読める物を宣言と読む C++ の規則から，全ての実引数が型と確定した名前で始まれば，関数・配列へのポインター・参照の仮引数とする
 * `void` の値は宣言出来ない為，名前を直に `void` で宣言する物も関数の宣言とする
 * 型と確定しない名前を持つ並びは読み替えず，空の仮引数の `void` を保って宣言の読みを保つ (`CanReadParamsAsArgs`)
 * 同じ規則から，型の後の `(*Scope::name)()` も，型の変換の結果の呼出でなく，クラス・名前空間のメンバーの宣言子とする（修飾の無い名前の空の並びは，括弧付宣言の構成の確定が読む）
 * 式文も，カンマで区切った全ての項目を宣言子と読み，基本型の変換の結果に仮引数と読める実引数だけを渡す物，仮引数と確定する宣言子を実引数に持つ物と，型と全ての実引数が型と確定した名前で始まる物は，関数又は関数へのポインターの宣言とする
 * 仮引数の並びにだけ置ける省略記号を解析用に補って読み直し，投影で除く
 * 名前に最も近い派生が関数の宣言子は初期化子を取れない為，後に `;` の続く空の波括弧 (`void f() {};`) を関数の本体とし，本体にだけ置ける空の文の `;` を解析用に補って読み直す
 * 関数形式のマクロの使用とも読める名前 (`Type UNIQUE(name) {};`) は変数の宣言の読みを保つ
 * 名前の後の括弧の中の名前は呼出の実引数と読まれる為，文法が基本型とする語だけを囲む文の先頭の `M(char)` も，語を解析用の名前へ替えて呼出と読む（宣言を置ける位置では宣言子の名前，`if` 等の本体ではエラーと読まれる）
 * 宣言の数 D，実引数の総数 A，名前の照会の費用 Q，文の先頭の名前のトークンの総数 T に対し O(D + A Q + T) と世代毎の親子表・括弧の中の異なる名前毎の短い宣言の解析・必要な再解析の費用
 * @param Src 解析済の本文（必要な束縛は最初の照会で収集）
 * @throws FormatLimitExceeded 挿入後の解析が期限を超えた場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード又はテキストの位置が範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairParamLists(ParsedTree &Src) {
	// ポインター・参照の宣言子とも読める二項式かの判定
	const auto IsPtrOperation = [&Src](const TSNode Node) -> bool {
		// 二項式以外の返戻
		if(!Src.Is(Node, Core::Role::BinaryOperation)) return false;
		const TSNode Operator = ts_node_child(Node, 1);
		// 宣言子の記号と同じ綴りの演算子の返戻
		return Src.IsTokenSpelling(Operator, Core::Role::AsteriskToken) || Src.IsTokenSpelling(Operator, Core::Role::AmpersandToken) ||
		Src.GetView(Operator) == Src.GetRules().Operators.LogicalAnd;
	};
	// 既定値・初期化を除いた宣言の部分（`=` 以外の代入は宣言に無い為，除かない）
	const auto WithoutInitializer = [&Src](const TSNode Node) -> TSNode {
		// 宣言の部分の返戻
		return Src.Is(Node, Core::Role::AssignmentOperation) &&
		Src.IsTokenSpelling(ts_node_child(Node, 1), Core::Role::AssignmentToken) ?
		Src.GetFieldChild(Node, Core::ChildRole::Left) :
		Node;
	};
	// 式の構文に無い宣言子かの判定（メンバーへのポインターの `Scope::*name` と，呼出規約の語を前に置く `__stdcall *name`）
	// 連続する２つの下線で始まる名前は処理系が予約し，値の名前に出来ない（`final` 等の文脈に依る語は値の名前に出来る）
	const auto IsDeclaratorOnly = [&Src, &IsPtrOperation](TSNode Name) -> bool {
		if(IsPtrOperation(Name)) {
			const TSNode Modifier = Src.GetFieldChild(Name, Core::ChildRole::Left);
			// 文法の予約語を名前と読んだ被演算子の返戻
			return Src.Is(Modifier, Core::Role::Identifier) && Src.GetView(Modifier).starts_with("__") &&
			Src.GetProfile().GetTokenSymbol(Src.GetView(Modifier));
		}
		while(Src.Is(Name, Core::Role::QualifiedIdentifier)) Name = Src.GetFieldChild(Name, Core::ChildRole::Name);
		// 限定名の最後の成分の返戻
		return Src.Is(Name, Core::Role::PtrTypeDeclarator);
	};
	// 宣言子の構文だけから成る式かの判定
	const auto IsDeclaratorShape = [&Src, &IsDeclaratorOnly](TSNode Node) -> bool {
		while(
			Src.Is(Node, Core::Role::AddressOperation) || Src.Is(Node, Core::Role::SubscriptExprNode) ||
			Src.Is(Node, Core::Role::CallExpr) || Src.Is(Node, Core::Role::AssignableWrapper)
		) Node = ts_node_named_child(Node, 0);
		// 宣言する名前に行き着く式の返戻
		return Src.Is(Node, Core::Role::Identifier) || Src.Is(Node, Core::Role::QualifiedIdentifier) || IsDeclaratorOnly(Node);
	};
	// 型の変換の唯一の実引数（`T (*name)` の宣言子とも読める式，其の他は無）
	const auto GetPointer = [&Src](const TSNode Cast) -> TSNode {
		const TSNode Target = Src.Is(Cast, Core::Role::CallExpr) ? Src.GetFieldChild(Cast, Core::ChildRole::Args) : TSNode{};
		// 唯一の実引数の返戻
		return !ts_node_is_null(Target) && ts_node_named_child_count(Target) == 1 ? ts_node_named_child(Target, 0) : TSNode{};
	};
	// 実引数を仮引数と読んだ構成
	struct ParamReading {
		TSNode Type{}; // 型の位置の式
		bool IsCertain = false; // 仮引数と確定する宣言子か（基本型の変換の結果の呼出・添字と，式の構文に無い宣言子）
		bool HasDeclarator = false; // 型の後に宣言子を持つか
		bool IsCast = false; // 実引数を持つ `T(*name)(a)` か（型の変換の結果の呼出とも読む）
	};
	const auto ReadParam =
	[&Src, &IsDeclaratorOnly, &IsPtrOperation, &WithoutInitializer, &GetPointer](const TSNode Arg) -> ParamReading {
		// 既定値を除いた宣言の部分と，`T (*name)()`，`T (*name)[N]` の宣言子
		const TSNode Val = WithoutInitializer(Arg);
		const bool IsCall = Src.Is(Val, Core::Role::CallExpr), IsBinary = IsPtrOperation(Val);
		const TSNode Cast = IsCall || Src.Is(Val, Core::Role::SubscriptExprNode) ? ts_node_named_child(Val, 0) : TSNode{};
		const TSNode Pointer = GetPointer(Cast);
		const bool IsOnly = IsDeclaratorOnly(Pointer), IsDeclarator = IsOnly || Src.Is(Pointer, Core::Role::AddressOperation);
		const TSNode Type =
		IsDeclarator ? ts_node_named_child(Cast, 0) : IsBinary ? Src.GetFieldChild(Val, Core::ChildRole::Left) : Val;
		// 型と宣言子の構成の返戻
		return {
			.Type = Type,
			.IsCertain = IsOnly || IsDeclarator && Src.Is(Type, Core::Role::PrimitiveType),
			.HasDeclarator = IsDeclarator || IsBinary,
			.IsCast = IsDeclarator && IsCall && ts_node_named_child_count(Src.GetFieldChild(Val, Core::ChildRole::Args))
		};
	};
	// 値と確定した名前・式を含まず，仮引数と読める実引数か（`T(*name)(a)` は其の実引数も照合する）
	const auto CanBeParam =
	[&Src, &IsPtrOperation, &WithoutInitializer, &ReadParam](const TSNode Arg, const ParamReading &Reading) -> bool {
		for(std::vector<std::pair<TSNode, ParamReading>> Pending{{Arg, Reading}}; !Pending.empty();) {
			const auto [Item, Param] = Pending.back();
			Pending.pop_back();
			// 型の位置が名前でない実引数と，値の名前を置く実引数の返戻
			if(
				!Src.Is(Param.Type, Core::Role::DeclaratorCallee) ||
				Src.Is(Param.Type, Core::Role::Identifier) && Src.IsDeclaredName(Src.GetView(Param.Type), Src.GetStart(Param.Type))
			) return false;
			const TSNode Val = WithoutInitializer(Item);
			if(IsPtrOperation(Val)) {
				TSNode Name = Src.GetFieldChild(Val, Core::ChildRole::Right);
				bool IsRef = !Src.IsTokenSpelling(ts_node_child(Val, 1), Core::Role::AsteriskToken);
				while(Src.Is(Name, Core::Role::AddressOperation) || Src.Is(Name, Core::Role::SubscriptExprNode)) {
					if(Src.Is(Name, Core::Role::AddressOperation)) {
						// 参照へのポインター・参照は宣言子に無い事の返戻
						if(IsRef) return false;
						IsRef = !Src.IsTokenSpelling(ts_node_child(Name, 0), Core::Role::AsteriskToken);
					}
					Name = ts_node_named_child(Name, 0);
				}
				// 宣言子でない右の被演算子の返戻
				if(!Src.Is(Name, Core::Role::Identifier)) return false;
			}
			if(Param.IsCast) for(const ParsedChild &Nested : Src.GetChildrenOf(Src.GetFieldChild(Val, Core::ChildRole::Args))) {
				if(Nested.IsNamed && !Src.Is(Nested.Node, Core::Role::Comment)) Pending.emplace_back(Nested.Node, ReadParam(Nested.Node));
			}
		}
		// 全ての部分を仮引数と読める事の返戻
		return true;
	};
	// 名前毎の，文法が基本型とする語か（型の位置に置いた短い宣言の読みで決め，語の一覧を持たない）
	std::unordered_map<std::string_view, bool> PrimitiveWords;
	const auto IsPrimitiveWord = [&Src, &PrimitiveWords](const std::string_view Word) -> bool {
		const auto [Known, IsNew] = PrimitiveWords.emplace(Word, false);
		if(IsNew) {
			bool IsExpired = false;
			const std::unique_ptr<TSTree, ParsedTree::TreeDeleter> Tree(
				Src.Syntax.Parser->Parse(std::string(Word).append(" _;"), IsExpired)
			);
			TSNode Type = Tree ? ts_tree_root_node(Tree.get()) : TSNode{};
			while(!ts_node_is_null(Type) && ts_node_child_count(Type)) Type = ts_node_child(Type, 0);
			Known->second = !ts_node_is_null(Type) &&
			Src.GetProfile().GetKindOf(ts_node_symbol(Type)).Roles.test(static_cast<size_t>(Core::Role::PrimitiveType));
		}
		// 基本型の語かの返戻
		return Known->second;
	};
	// 文の先頭の名前（修飾と型引数の並びを含む）の直後の括弧が囲む，唯一の基本型の語の取得
	// 括弧の後は，宣言子に続け得るトークンに限り，エラーを含む式の文では，マクロの行と後の文とも読める次の行のトークンを除く
	const auto GetGroupedType = [&Src, &IsPrimitiveWord](const TSNode Stmt) -> TSNode {
		size_t Angles = 0, Groups = 0; // 閉じて居ない型引数の並びの数と，其の他の括弧の数
		uint32_t End = 0; // 語を囲む括弧の終わり
		bool IsNamed = false; // 名前を読み終えたか
		TSNode Word{};
		const bool IsEnded = HasDescendantOf(
			Stmt,
			[&](const TSNode Part) -> bool {
				// トークンでない構文，コメントと補完トークンの読飛しの返戻
				if(ts_node_child_count(Part) || Src.Is(Part, Core::Role::Comment) || ts_node_is_missing(Part)) return false;
				const std::string_view Text = Src.GetView(Part);
				const bool IsOpen = Text == "(" || Text == "[" || Text == "{", IsClose = Text == ")" || Text == "]" || Text == "}";
				if(Angles) {
					// 型引数の並びの終わりの探索（括弧の中の比較の記号は数えない）
					if(IsOpen) ++Groups;
					else if(IsClose && Groups) --Groups;
					else if(!Groups && Text == "<") ++Angles;
					else if(!Groups && Text.find_first_not_of('>') == std::string_view::npos) Angles -= std::min(Angles, Text.size());
					// 型引数の並びの次のトークンを読む事の返戻
					return false;
				}
				if(!ts_node_is_null(Word)) {
					if(Groups && Text == ")") {
						--Groups;
						End = Src.GetEnd(Part);
						// 括弧の後のトークンを読む事の返戻
						return false;
					}
					// 括弧が他の語も囲む物と，次の行又は宣言子に続かないトークンが後続する物の除外
					const bool HasLineBreak = Src.Is(Stmt, Core::Role::ExprStmt) &&
					Src.GetCodeText().substr(End, Src.GetStart(Part) - End).find('\n') != std::string_view::npos;
					if(Groups || HasLineBreak || Text != ";" && Text != "," && Text != "=" && !IsOpen) Word = {};
					// 読取の終了の返戻
					return true;
				}
				if(Text == "(" && (IsNamed || Groups)) ++Groups;
				else if(Groups) Word = Part;
				else if(Text == "<" && IsNamed) Angles = 1;
				else if(Text == "::" || Text == "template") IsNamed = false;
				else if(
					!IsNamed &&
					(Src.Is(Part, Core::Role::Identifier) || Src.Is(Part, Core::Role::TypeName) || Src.Is(Part, Core::Role::NamespaceName))
				) IsNamed = true;
				// 名前と括弧で始まらない文の読取の終了の返戻
				else return true;
				// 次のトークンを読む事の返戻
				return false;
			}
		);
		// 括弧が囲む基本型の語の返戻
		return IsEnded && !ts_node_is_null(Word) && IsPrimitiveWord(Src.GetView(Word)) ? Word : TSNode{};
	};
	// 宣言する名前と後の並びが，変数の名前を作る関数形式のマクロの使用とも読めるかの判定
	const auto CanBeMacroUse = [&Src](const TSNode Name) -> bool {
		const std::string_view Text = Src.GetView(Name);
		const uint32_t Use = Src.GetStart(Name);
		// マクロの名前に為らない名前の返戻
		if(!Src.Is(Name, Core::Role::Identifier)) return false;
		// 関数形式の定義が有効な名前の返戻
		if(Src.IsFunctionMacro(Text, Use)) return true;
		const TSNode Params = Src.GetFieldChild(Src.GetParentOf(Name), Core::ChildRole::ParamsField);
		// 置換の有無が未確定で，型と確定しない名前だけを並べた物の返戻
		return Src.IsMacroUncertain(Text, Use) && !ts_node_is_null(Params) && ts_node_named_child_count(Params) && std::ranges::all_of(
			Src.GetChildrenOf(Params),
			[&Src](const ParsedChild &Param) -> bool {
				const TSNode Type = ts_node_child(Param.Node, 0);
				// 区切・コメントと，型と確定しない名前だけの仮引数の返戻
				return !Param.IsNamed || Src.Is(Param.Node, Core::Role::Comment) ||
				Src.Is(Param.Node, Core::Role::ParamDecl) && ts_node_child_count(Param.Node) == 1 && Src.Is(Type, Core::Role::TypeName) &&
				!Src.IsKnownTypeName(Type);
			}
		);
	};
	// 関数の空の本体を初期化子の並びと読んだ宣言かの判定
	const auto IsFunctionBody =
	[&Src, &CanBeMacroUse](const TSNode Decl, const ParsedChild &Declarator, const TSNode Body) -> bool {
		std::array<TSNode, 2> Parts{}; // 宣言子と本体，又は開括弧と閉括弧
		const ParsedChild *const Next = SyntaxParser::GetNextCodeSibling(Src, Declarator.Relation);
		TSNode Name{};
		// 中身を持つ波括弧，`=` を伴う初期化子，複数の宣言子と，変数の宣言子の返戻
		if(
			!Src.Is(Body, Core::Role::InitializerExpr) || GetCodeChildren(Src, Body, Parts) != Parts.size() ||
			GetCodeChildren(Src, Declarator.Node, Parts) != Parts.size() || !Next || !Src.Is(Next->Node, Core::Role::StmtTerminatorToken) ||
			!ts_node_eq(Src.GetFieldChild(Decl, Core::ChildRole::Declarator), Declarator.Node) ||
			!SyntaxParser::IsFunctionDeclarator(Src, Declarator.Node, Name)
		) return false;
		// 値を宣言出来ない型の宣言は，名前がマクロの使用でも関数の定義である事の返戻
		return ts_node_eq(Src.GetParentOf(Name), Parts[0]) &&
		Src.GetProfile().IsSpelling(Src.GetView(Src.GetFieldChild(Decl, Core::ChildRole::Type)), Core::Word::VoidType) ||
		!CanBeMacroUse(Name);
	};
	// 直接の初期化の実引数の末尾と，空の本体の終わりの収集
	std::vector<TextEdit> Edits;
	Src.RecordNodeRelations();
	for(const uint32_t Relation : Src.Syntax.Relations->DeclCandidates) {
		const ParsedChild &Record = Src.GetNodeAt(Relation);
		if(!Record.HasError && (Src.Is(Record.Node, Core::Role::ExprStmt) || Src.Is(Record.Node, Core::Role::InitHeader))) {
			// 反復の初期化又は条件の値は，式文と同じく宣言を置ける
			const TSNode Expr = Src.Is(Record.Node, Core::Role::ExprStmt) ? ts_node_named_child(Record.Node, 0) : Src.GetFieldChild(
				Record.Node,
				Src.Is(Record.Node, Core::Role::CountedLoop) ? Core::ChildRole::Initializer : Core::ChildRole::Val
			);
			if(Src.Is(Record.Node, Core::Role::InitHeader) && !Src.Is(Expr, Core::Role::AssignmentOperation)) continue;
			// 先頭の項目だけが型を持ち，宣言子をカンマで区切る
			TSNode Type{};
			bool IsPrimitive = false, IsType = false;
			std::vector<TextEdit> Added;
			for(TSNode Rest = Expr; !ts_node_is_null(Rest);) {
				const bool IsFirst = ts_node_is_null(Type), HasNext = Src.Is(Rest, Core::Role::CommaExpr);
				// 初期化を除いた呼出と其の呼出先（`T *name(…)` の二項式は右の被演算子）
				TSNode Call = WithoutInitializer(HasNext ? Src.GetFieldChild(Rest, Core::ChildRole::Left) : Rest);
				Rest = HasNext ? Src.GetFieldChild(Rest, Core::ChildRole::Right) : TSNode{};
				const bool IsBinary = IsFirst && IsPtrOperation(Call);
				TSNode Cast{};
				if(IsBinary) {
					Type = Src.GetFieldChild(Call, Core::ChildRole::Left);
					Call = Src.GetFieldChild(Call, Core::ChildRole::Right);
				} else if(IsFirst) {
					// 配列・関数の宣言子の内側に在る型の変換
					Cast = Call;
					while(Src.Is(Cast, Core::Role::SubscriptExprNode) || Src.Is(Cast, Core::Role::CallExpr)) {
						const TSNode Inner = ts_node_named_child(Cast, 0);
						if(!Src.Is(Inner, Core::Role::SubscriptExprNode) && !Src.Is(Inner, Core::Role::CallExpr)) break;
						Cast = Inner;
					}
					if(Src.Is(Cast, Core::Role::CallExpr)) Type = ts_node_named_child(Cast, 0);
				}
				if(IsFirst) {
					IsPrimitive = Src.Is(Type, Core::Role::PrimitiveType);
					if(!IsPrimitive && !Src.Is(Type, Core::Role::DeclaratorCallee)) break;
					IsType = IsPrimitive || Src.IsKnownTypeName(Type);
				} else if(!IsDeclaratorShape(Call)) {
					// 宣言子と読めない項目を持つ式は宣言でない
					Added.clear();
					break;
				}
				while((IsBinary || !IsFirst) && Src.Is(Call, Core::Role::AddressOperation)) Call = ts_node_named_child(Call, 0);
				const TSNode Params =
				Src.Is(Call, Core::Role::CallExpr) && !ts_node_eq(Call, Cast) ? Src.GetFieldChild(Call, Core::ChildRole::Args) : TSNode{};
				if(!Src.Is(Params, Core::Role::ArgSeq)) continue;
				const TSNode Callee = ts_node_named_child(Call, 0);
				TSNode Pointer{};
				if(IsFirst && !IsBinary) Pointer = GetPointer(Callee);
				else if(Src.Is(Callee, Core::Role::AssignableWrapper)) Pointer = ts_node_named_child(Callee, 0);
				// 仮引数と確定する宣言子を含むか，全ての実引数を仮引数と読めるか，型も実引数も型と確定した名前で始まるか
				bool HasParam = false, HasOnlyParams = true, HasOnlyTypes = IsType, HasArg = false;
				for(const ParsedChild &Arg : Src.GetChildrenOf(Params)) {
					if(!Arg.IsNamed || Src.Is(Arg.Node, Core::Role::Comment)) continue;
					HasArg = true;
					const ParamReading Param = ReadParam(Arg.Node);
					HasParam = HasParam || Param.IsCertain;
					HasOnlyParams = HasOnlyParams && CanBeParam(Arg.Node, Param);
					HasOnlyTypes = HasOnlyTypes && HasOnlyParams && !Param.IsCast && Src.IsKnownTypeName(Param.Type);
				}
				const bool IsOnly = IsDeclaratorOnly(Pointer), IsPointer = Src.Is(Pointer, Core::Role::AddressOperation);
				const bool IsMember = IsOnly || IsPointer && Src.Is(ts_node_named_child(Pointer, 0), Core::Role::QualifiedIdentifier);
				if(!IsMember && !IsPointer && !Src.Is(Callee, Core::Role::Identifier) || !HasOnlyParams) continue;
				// 投影で除くトークンにコメントを結び付けない様に，末尾のコメントの後へ補う
				const uint32_t End = Src.GetEnd(Params) - 1;
				if(!HasArg) {
					if(IsMember && (IsPrimitive || Src.IsDeclaredTypeName(Src.GetView(Type), Src.GetStart(Type)))) {
						Added.push_back({End, End, "..."});
					}
				} else if((IsFirst || IsType) && (IsPrimitive && IsPointer || IsOnly || HasParam || HasOnlyTypes)) {
					Added.push_back({End, End, ","});
					Added.push_back({End, End, "..."});
					IsType = true;
				}
			}
			Edits.insert(Edits.end(), Added.begin(), Added.end());
			continue;
		}
		// エラーの無い式の文は上で扱い，エラーを含む物だけを残す
		const bool IsStmt = Src.Is(Record.Node, Core::Role::ExprStmt);
		if(!IsStmt && !Src.Is(Record.Node, Core::Role::PotentialExprDecl)) continue;
		// 括弧が囲む基本型の語の読替（宣言は，指定子を持たず型の名前で始まる物に限る）
		const TSNode First = ts_node_child(Record.Node, 0);
		const bool IsCallShape = IsStmt || !Record.HasError && (
			Src.Is(First, Core::Role::TypeName) || Src.Is(First, Core::Role::QualifiedIdentifier) ||
			Src.Is(First, Core::Role::TemplateInstantiationType)
		);
		const TSNode Word = IsCallShape ? GetGroupedType(Record.Node) : TSNode{};
		if(!ts_node_is_null(Word)) {
			Edits.push_back({Src.GetStart(Word), Src.GetEnd(Word), std::string(Src.GetEnd(Word) - Src.GetStart(Word), '_')});
		}
		if(IsStmt || !ts_node_is_null(Word)) continue;
		for(const ParsedChild &Declarator : Src.GetChildrenAt(Relation)) {
			// ポインター・参照の内側では，値の名前を括弧で包んでも仮引数の並びに読まれる為，初期化子の区切で読む
			TSNode Inner = Declarator.Node;
			while(Src.Is(Inner, Core::Role::RefDeclarator) || Src.Is(Inner, Core::Role::PtrDeclarator)) {
				Inner = ts_node_named_child(Inner, ts_node_named_child_count(Inner) - 1);
			}
			if(!ts_node_eq(Inner, Declarator.Node) && Src.Is(Inner, Core::Role::FunctionDeclarator)) {
				const TSNode Params = Src.GetFieldChild(Inner, Core::ChildRole::ParamsField);
				if(ts_node_is_null(Params)) continue;
				const uint32_t Start = Src.GetStart(Params), End = Src.GetEnd(Params);
				if(End <= Start + 1 || Src.GetCodeText()[Start] != '(' || Src.GetCodeText()[End - 1] != ')') continue;
				// 仮引数と読めない並びと，値の名前又は生成の `new` で始まる実引数を持つ並び（内側の呼出を含む）は，初期化の実引数である
				const bool IsInitializer = ts_node_has_error(Params) || HasDescendantOf(
					Params,
					[&Src](const TSNode Arg) -> bool {
						const TSNode Type = Src.Is(Arg, Core::Role::ParamDecl) ? Src.GetFieldChild(Arg, Core::ChildRole::Type) : TSNode{};
						// 型に為らない語又は，値の宣言を確認出来る名前で始まるかの返戻
						return Src.Is(Type, Core::Role::TypeName) && (
							Src.GetProfile().IsSpelling(Src.GetView(Type), Core::Word::Construct) ||
							Src.IsDeclaredName(Src.GetView(Type), Src.GetStart(Type))
						);
					}
				);
				// 型と確定しない名前の後は，呼出の値との演算の式 (`size * count(items)`) として，値の名前を式へ戻す修復へ委ねる
				if(!IsInitializer || Src.IsAmbiguousDecl(Record.Node)) continue;
				Edits.push_back({Start, Start + 1, "{"});
				Edits.push_back({End - 1, End, "}"});
				continue;
			}
			if(!Src.Is(Declarator.Node, Core::Role::InitDeclarator) || Declarator.HasError) continue;
			const TSNode Args = Src.GetFieldChild(Declarator.Node, Core::ChildRole::Val);
			if(IsFunctionBody(Record.Node, Declarator, Args)) {
				Edits.push_back({Src.GetEnd(Args) - 1, Src.GetEnd(Args) - 1, ";"});
				break;
			}
			if(!Src.Is(Args, Core::Role::ArgSeq)) continue;
			// 値を宣言出来ない型の宣言か
			const bool IsVoid =
			Src.Is(Src.GetFieldChild(Declarator.Node, Core::ChildRole::Declarator), Core::Role::Identifier) && Src.GetProfile().IsSpelling(
				Src.GetView(Src.GetFieldChild(Src.GetNodeAt(Relation).Node, Core::ChildRole::Type)),
				Core::Word::VoidType
			);
			// 仮引数と確定する宣言子を含むか，全ての実引数を仮引数と読めるか
			bool HasParam = false, HasOnlyParams = true, HasArg = false;
			for(const ParsedChild &Arg : Src.GetChildrenOf(Args)) {
				if(!Arg.IsNamed || Src.Is(Arg.Node, Core::Role::Comment)) continue;
				HasArg = true;
				const ParamReading Param = ReadParam(Arg.Node);
				HasParam = HasParam || Param.IsCertain || IsVoid && Param.HasDeclarator;
				HasOnlyParams = HasOnlyParams &&
				(Param.IsCertain || Src.Is(Param.Type, Core::Role::DeclaratorCallee) && !Param.IsCast && Src.IsKnownTypeName(Param.Type));
			}
			if(!HasArg || !HasParam && !HasOnlyParams) continue;
			const uint32_t End = Src.GetEnd(Args) - 1;
			Edits.push_back({End, End, ","});
			Edits.push_back({End, End, "..."});
		}
	}
	// 読違を持たない本文の終了
	if(Edits.empty()) return;
	const std::string Text(Src.GetCodeText());
	TextEdit::Apply(Src, Edits);
	// 補ったトークンは投影で除き，置換した区切と名前は原文へ戻す（名前はトークンの種類を変えない）
	std::vector<LexemeRestoration> Added;
	for(const AppliedEdit &Edit : Src.EditBatches.back()) {
		Added.push_back(
			{Edit.NewStart, Edit.NewEnd, Text.substr(Edit.Start, Edit.End - Edit.Start), Src.GetCodeText()[Edit.NewStart] != '_'}
		);
	}
	MergeLexemeRestorations(Src, Added);
	// 終了
	return;
}

/**
 * 名前と其の修飾・所属を含む式の取得関数
 * 修飾・所属の深さ H に対し O(H)
 * @param Src 解析済の本文
 * @param Name 名前
 * @return 最も外の修飾名又はメンバーの参照（無ければ名前）
 */
TSNode ParseAdapter::GetNamePath(const ParsedTree &Src, TSNode Name) {
	// 修飾・所属の外側への移動
	for(
		TSNode Host = Src.GetParentOf(Name);
		Src.Is(Host, Core::Role::QualifiedIdentifier) || Src.Is(Host, Core::Role::FieldExpr);
		Host = Src.GetParentOf(Name)
	) Name = Host;
	// 最も外の式の返戻
	return Name;
}

/**
 * 比較の `<` の直前の名前の取得関数
 * 左の被演算子の深さ H に対し O(H)
 * @param Src 解析済の本文
 * @param Node 式
 * @return 型引数を続けれる名前（`<` の比較でない式と，名前で終わらない左の被演算子は空のノード）
 */
TSNode ParseAdapter::GetComparedName(const ParsedTree &Src, const TSNode Node) {
	// `<` の比較でない式の終了
	if(
		!Src.Is(Node, Core::Role::BinaryOperation) ||
		!Src.IsTokenSpelling(Src.GetFieldChild(Node, Core::ChildRole::OperatorField), Core::Role::LessThanToken)
	) return TSNode{};
	TSNode Part = Src.GetFieldChild(Node, Core::ChildRole::Left);
	for(std::span<const ParsedChild> Parts = Src.GetChildrenOf(Part); !Parts.empty(); Parts = Src.GetChildrenOf(Part)) {
		Part = Parts.back().Node;
	}
	// 型引数を続けれる名前の返戻
	return Src.Is(Part, Core::Role::Identifier) || Src.Is(Part, Core::Role::FieldName) ? Part : TSNode{};
}

/**
 * 括弧で囲む式の並びの判定関数
 * O(1)
 * @param Src 解析済の本文
 * @param Node ノード
 * @return 実引数・初期化子・型引数の並びか，括弧で囲んだ式か
 */
bool ParseAdapter::IsBracketed(const ParsedTree &Src, const TSNode Node) {
	// 内側の `<` が外側の `>` と対応しない範囲かの返戻
	return Src.Is(Node, Core::Role::ArgSeq) || Src.Is(Node, Core::Role::InitializerExpr) ||
	Src.Is(Node, Core::Role::GroupingParen) || Src.Is(Node, Core::Role::AngleBracketList);
}

/**
 * 文・宣言の並び又はディレクティブの判定関数
 * O(1)
 * @param Src 解析済の本文
 * @param Node ノード
 * @return １つの文・宣言の範囲を越えるノードか
 */
bool ParseAdapter::IsStmtHost(const ParsedTree &Src, const TSNode Node) {
	// 内側の式が外側の式と続かない範囲かの返戻
	return Src.Is(Node, Core::Role::TemplateScanBoundary) || Src.Is(Node, Core::Role::Preproc);
}

/**
 * 型引数の並びへ取り込まれた比較の左の名前の収集関数（整形仕様 5.2）
 * `f(a < b, v<T>(c))` を `a<b, v < T>(c)` と読んだ並びは，要素の右端の `<` の前の名前の内，型引数を開ける最後の名前を閉じの `>` の開きとし，其の前の名前の `<` を全て比較へ戻す
 * 型引数を開けるのは，型変換の語と，外側の名前がテンプレートと確定しない時の，値と確定しない名前とする（宣言からも外側の名前からも決まらない物は，カンマが実引数・初期化子を区切れる並びの中だけ）
 * 代入の式は型引数に為らない為，代入の要素を持つ並びは，其の前の `<` を全て比較へ戻す（`bool a = b < c, d = v<T>(e)`）
 * 要素の部分の総数 N，名前の束縛の解決費用 Q，並びを囲む範囲を求めて新たに辿る祖先の数 H に対し O(N + Q + H)
 * @param Src 子列を収集済の本文
 * @param List 二項式・条件式又は代入の要素を持つ型引数の並び
 * @param Scopes 並びを囲む最小の括弧又は文の，辿った祖先毎の控え
 * @param Openers 型引数を開けると決めた名前の格納先
 * @param Groups 解析用の括弧で包む名前の範囲の格納先（型引数を受けない値と確定した外側の名前を収集済）
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::bad_alloc 収集に用いるメモリーを確保出来ない場合
 * @throws std::length_error 収集に用いる表の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード又は名前の位置が範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::CollectComparedNames(
	const ParsedTree &Src,
	const TSNode List,
	std::unordered_map<const void *, TSNode> &Scopes,
	TypeArgOpeners &Openers,
	ExprGroups &Groups
) {
	// 要素の右端の `<` の直前の名前の取得（`<` より弱い演算子・条件式・代入は，最後の部分式が `<` の右迄続く）
	const auto GetNameBeforeLess = [&Src](TSNode Part) -> TSNode {
		while(
			!Src.Is(Part, Core::Role::BinaryOperation) ||
			!Src.IsTokenSpelling(Src.GetFieldChild(Part, Core::ChildRole::OperatorField), Core::Role::LessThanToken)
		) {
			// 比較で終わらない要素の返戻
			if(
				!Src.Is(Part, Core::Role::BinaryOperation) && !Src.Is(Part, Core::Role::ConditionalExpr) &&
				!Src.Is(Part, Core::Role::AssignmentOperation)
			) return TSNode{};
			Part = Src.GetChildrenOf(Part).back().Node;
		}
		// 比較の左の名前の返戻
		return GetComparedName(Src, Part);
	};
	const TSNode Template = Src.GetParentOf(List), Path = GetNamePath(Src, Template), Host = Src.GetParentOf(Path);
	// `template` の語で型引数を伴うと明示した名前と，式を置けない型の位置の並びの終了（波括弧の初期化を伴う型は値の式とする）
	if(
		!Src.Is(Template, Core::Role::MisparsedTemplateHost) || Src.Is(Host, Core::Role::DependentTemplateName) ||
		ts_node_eq(Src.GetFieldChild(Host, Core::ChildRole::Type), Path) && !Src.Is(Host, Core::Role::BraceAttach)
	) return;
	// 並びを囲む最小の括弧，無ければ文の取得
	const auto GetScope = [&Src, &Scopes, Path, Host] -> TSNode {
		std::vector<const void *> Passed;
		TSNode Scope = Path;
		for(TSNode Node = Host; !ts_node_is_null(Node) && !IsStmtHost(Src, Node); Node = Src.GetParentOf(Node)) {
			if(const std::unordered_map<const void *, TSNode>::const_iterator Known = Scopes.find(Node.id); Known != Scopes.end()) {
				Scope = Known->second;
				break;
			}
			Scope = Node;
			Passed.push_back(Node.id);
			if(IsBracketed(Src, Node)) break;
		}
		for(const void *const Id : Passed) Scopes.emplace(Id, Scope);
		// 囲む範囲の返戻
		return Scope;
	};
	// 並びのカンマが，外側の実引数・初期化子の区切とも読めるか
	const auto IsListed = [&Src, &GetScope] -> bool {
		const TSNode Scope = GetScope();
		// 実引数・初期化子の並びの中かの返戻
		return Src.Is(Scope, Core::Role::ArgSeq) || Src.Is(Scope, Core::Role::InitializerExpr);
	};
	// 外側の名前の区分
	const uint32_t Start = Src.GetStart(Path), NameEnd = Src.GetEnd(ts_node_named_child(Template, 0));
	const std::string_view Outer = std::string_view(Src).substr(Start, NameEnd - Start);
	bool IsTemplate = Src.HasTemplateBinding(Outer, Start), IsVal = !Src.CanTakeTypeArgs(Outer, Start);
	// 外側の名前の `<` を比較と確定したか（値と確定した名前は収集済）
	bool IsComparison = Groups.contains({Start, NameEnd});
	// 外側と要素の右端の `<` の前の名前の，修飾・所属を含む範囲
	std::vector<std::pair<uint32_t, uint32_t>> Names{{Start, NameEnd}};
	// 型引数を開ける最後の名前の順（無ければ０）
	size_t Opener = 0;
	for(const ParsedChild &Arg : Src.GetChildrenOf(List)) {
		if(Src.Is(Arg.Node, Core::Role::AssignmentOperation)) {
			IsTemplate = false;
			IsVal = true;
			IsComparison = true;
			Opener = 0;
		}
		if(const TSNode Name = GetNameBeforeLess(Arg.Node); !ts_node_is_null(Name)) {
			const TSNode Part = GetNamePath(Src, Name);
			const std::string_view Text = Src.GetView(Part);
			const uint32_t Use = Src.GetStart(Part);
			if(
				Src.GetProfile().IsSpelling(Text, Core::Word::Cast) ||
				!IsTemplate && Src.CanTakeTypeArgs(Text, Use) && (IsVal || Src.HasTemplateBinding(Text, Use) || IsListed())
			) Opener = Names.size();
			Names.emplace_back(Use, Src.GetEnd(Part));
		}
		// 型だけを表す要素は比較の被演算子に為らず，其の後の `<` は前の `<` を比較へ戻さない
		const TSNode Type = ts_node_named_child_count(Arg.Node) == 1 ? ts_node_named_child(Arg.Node, 0) : TSNode{};
		if(
			!Src.CanBeOperand(Arg) ||
			(Src.Is(Type, Core::Role::TypeName) || Src.Is(Type, Core::Role::QualifiedIdentifier)) && Src.IsKnownTypeName(Type)
		) break;
	}
	// 外側の名前の `<` が比較と確定し，型引数を開ける名前の無い並びは，`<` を全て比較とする
	if(Opener) Openers.emplace_back(GetScope(), Names[Opener].first);
	else if(IsComparison) Opener = Names.size();
	for(size_t Idx = 0; Idx < Opener; ++Idx) Groups.insert(Names[Idx]);
	// 終了
	return;
}

/**
 * 型引数を開ける名前より前の比較の左の名前の収集関数（整形仕様 5.2）
 * 閉じの `>` は最後の開きと対応する為，同じ括弧の中で開く名前より前に在る，閉じて居ない `<` は全て比較である
 * 一部の名前だけを包むと，再解析が，比較と読んで居た残りの `<` を型引数の開きと読み得る（`f(a->b < c, d::e < g, h<i>(j))`）
 * 囲む範囲のノード数 N，左の被演算子の深さの和 H，包む名前の数 K に対し期待値 O(N + H + K log K)
 * @param Src 子列を収集済の本文
 * @param Openers 型引数を開けると決めた名前
 * @param Groups 解析用の括弧で包む名前の範囲の格納先（型引数の並びの中の名前を収集済）
 * @throws std::bad_alloc 収集に用いるメモリーを確保出来ない場合
 * @throws std::length_error 収集に用いる表の要素数上限を超える場合
 * @throws std::out_of_range 照会するノードの位置が範囲外の場合
 */
void ParseAdapter::CollectEarlierNames(const ParsedTree &Src, const TypeArgOpeners &Openers, ExprGroups &Groups) {
	// 囲む範囲毎の，最後に開く名前の位置の収集
	std::unordered_map<const void *, std::pair<TSNode, uint32_t>> Limits;
	std::unordered_set<uint32_t> Starts;
	for(const auto &[Scope, Start] : Openers) {
		uint32_t &Limit = Limits.try_emplace(Scope.id, Scope, 0).first->second.second;
		Limit = std::max(Limit, Start);
		Starts.insert(Start);
	}
	std::vector<TSNode> Nodes;
	for(const auto &[Id, Range] : Limits) {
		Nodes.push_back(Range.first);
		while(!Nodes.empty()) {
			const TSNode Node = Nodes.back();
			Nodes.pop_back();
			if(const TSNode Name = GetComparedName(Src, Node); !ts_node_is_null(Name)) {
				const TSNode Path = GetNamePath(Src, Name);
				if(!Starts.contains(Src.GetStart(Path))) Groups.emplace(Src.GetStart(Path), Src.GetEnd(Path));
			}
			for(const ParsedChild &Child : Src.GetChildrenOf(Node)) {
				if(Src.GetStart(Child.Node) >= Range.second) break;
				// 別の括弧の中は，型引数の並びと誤読した比較の列だけを辿る（自身の開く名前を持つ並びは，其の範囲で辿る）
				if(IsStmtHost(Src, Child.Node) || Src.IsError(Child.Node)) continue;
				if(IsBracketed(Src, Child.Node)) {
					if(!Src.Is(Child.Node, Core::Role::AngleBracketList) || Limits.contains(Child.Node.id)) continue;
					const TSNode Outer = ts_node_named_child(Node, 0);
					if(!Groups.contains({Src.GetStart(GetNamePath(Src, Node)), Src.GetEnd(Outer)})) continue;
				}
				Nodes.push_back(Child.Node);
			}
		}
	}
	// 終了
	return;
}

/**
 * 値の名前を型と読んだ比較・乗算の読みの修復関数
 * 使う位置で値の宣言を確認出来る裸の名前を解析用の括弧で包み，型・未確定の名前・修飾名は読み替えない
 * 式の要素を持つ型引数の並びは，未確定の名前と修飾名も，後の名前が型引数を開けるなら比較の左の名前として包む
 * 括弧の中の名前の後の `+`，`-`，`*`，`&` を被演算子の一部と読んだ型の変換は，名前が型と確定しなければ二項式へ戻す
 * 後置の演算の続く `sizeof` の，括弧の中の名前と複合リテラルは，後置の演算の受手とする
 * 本体を従えるマクロの使用の仮引数と読まれた値の名前は，使用の全体を呼出へ読み直して実引数へ戻す
 * 候補数 C，式の要素を持つ型引数の並びの部分の総数 N，名前の長さの和 L，同名の宣言数 D，インクルード数 I，値の名前を型とする候補を囲む宣言子と型引数の並びを囲む祖先の深さの和 H，修復数 K に対し期待値 O(C + N + L + (C + N)(log(D + 1) + log(I + 1)) + H + K log K) と世代毎の親子表・必要な再解析・宣言収集の費用
 * @param Src 解析済の本文（必要な束縛は最初の照会で収集）
 * @param CanReadBodies 本体を従えるマクロの使用を呼出へ読み直すか
 * @throws FormatLimitExceeded 挿入後の解析が期限を超えた場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード又はテキストの位置が範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairValDecls(ParsedTree &Src, const bool CanReadBodies) {
	// 値の名前を含む修復範囲の収集
	ExprGroups Groups;
	std::vector<uint32_t> Unwrapped;
	std::vector<std::pair<uint32_t, uint32_t>> Heads;
	// 比較を調べた型引数の並びと，並びを囲む範囲の祖先毎の控え
	std::unordered_set<const void *> ReadLists;
	std::unordered_map<const void *, TSNode> Scopes;
	TypeArgOpeners Openers;
	const auto CanBeCall = [&Src](const TSNode Params) -> bool {
		// 全ての仮引数が，名前だけか，値の名前で始まる演算であるかの返戻
		return std::ranges::all_of(
			Src.GetChildrenOf(Params),
			[&Src](const ParsedChild &Param) -> bool {
				// 名前の付かない区切とコメントの返戻
				if(!Param.IsNamed || Src.Is(Param.Node, Core::Role::Comment)) return true;
				const TSNode First = ts_node_child(Param.Node, 0);
				// 式と読めるかの返戻
				return Src.Is(Param.Node, Core::Role::ParamDecl) && Src.Is(First, Core::Role::TypeName) && !ts_node_child_count(First) &&
				(ts_node_child_count(Param.Node) == 1 || Src.IsDeclaredName(Src.GetView(First), Src.GetStart(First)));
			}
		);
	};
	// 親子表の１度のカーソル走査で記録した候補だけを原文順に読む
	Src.RecordNodeRelations();
	for(const uint32_t Relation : Src.Syntax.Relations->DeclCandidates) {
		const ParsedChild &CanRecord = Src.GetNodeAt(Relation);
		const TSNode Node = CanRecord.Node;
		const Core::RoleSet &Roles = Src.GetProfile().GetKindOf(CanRecord.Symbol).Roles;
		// 型引数に置いた式の中の `<` は，並び毎に１度で比較か型引数の開きかを決める
		if(
			Roles.test(static_cast<size_t>(Core::Role::BinaryOperation)) || Roles.test(static_cast<size_t>(Core::Role::ConditionalExpr)) ||
			Roles.test(static_cast<size_t>(Core::Role::AssignmentOperation))
		) {
			const TSNode List = Src.GetParentOf(Node);
			if(ReadLists.insert(List.id).second && !ts_node_has_error(List)) CollectComparedNames(Src, List, Scopes, Openers, Groups);
			continue;
		}
		// 型引数を受けない値の名前の後の `<` は比較の演算子に限る（`a < 0 && b > -1`, `a < b > (c)` を `a<…>` と読んだ式）
		if(Roles.test(static_cast<size_t>(Core::Role::GenericFunction))) {
			const TSNode Name = ts_node_named_child(Node, 0);
			if(
				!CanRecord.HasError && Src.Is(Name, Core::Role::Identifier) &&
				(Src.Is(Src.GetParentOf(Node), Core::Role::BinaryOperation) || Src.Is(Src.GetParentOf(Node), Core::Role::CallExpr)) &&
				!Src.CanTakeTypeArgs(Src.GetView(Name), Src.GetStart(Name))
			) Groups.emplace(Src.GetStart(Name), Src.GetEnd(Name));
			continue;
		}
		// 修飾名の前の型引数と読んだ比較も，値の名前の後なら同じ（`a < b, c > ::d`, `a < 0 && b > ::d` を `a<…>::d` と読んだ式）
		if(Roles.test(static_cast<size_t>(Core::Role::TemplateInstantiationType))) {
			const TSNode Name = ts_node_named_child(Node, 0);
			TSNode Path = Src.GetParentOf(Node), Host = Src.GetParentOf(Path);
			// 名前に掛かる修飾の先頭への移動（型引数を伴う修飾の先は解決出来ない）
			while(
				Src.Is(Host, Core::Role::QualifiedIdentifier) && !Src.Is(ts_node_named_child(Host, 0), Core::Role::TemplateInstantiationType)
			) {
				Path = Host;
				Host = Src.GetParentOf(Path);
			}
			const uint32_t Start = Src.GetStart(Path), End = Src.GetEnd(Name);
			// 宣言の型と，基底の初期化の名前（呼出でない構文で実引数の前に置く名前）は式に為らない
			if(
				!CanRecord.HasError && Src.Is(Name, Core::Role::TypeName) && !Src.Is(Host, Core::Role::QualifiedIdentifier) &&
				!Src.Is(Host, Core::Role::FieldExpr) && !Src.CanTakeTypeArgs(std::string_view(Src).substr(Start, End - Start), Start) &&
				!ts_node_eq(Src.GetFieldChild(Host, Core::ChildRole::Type), Path) &&
				(Src.Is(Host, Core::Role::CallExpr) || !Src.Is(ts_node_next_named_sibling(Path), Core::Role::ArgSeq))
			) Groups.emplace(Start, End);
			continue;
		}
		// 型と確定しない名前の括弧に続く `+`, `-`, `*`, `&` は二項式とする（整形仕様 5.2）
		// 文法は修飾名か否かと，右の被演算子の括弧と，更に後ろの演算の優先順位に依り読みを変える（`(alpha::beta) - 1`, `(alpha) - 1 * beta`）
		if(Roles.test(static_cast<size_t>(Core::Role::CastExpr))) {
			const TSNode Type = Src.GetFieldChild(Node, Core::ChildRole::Type), Val = Src.GetFieldChild(Node, Core::ChildRole::Val);
			const TSNode Name = ts_node_named_child_count(Type) == 1 ? ts_node_named_child(Type, 0) : TSNode{};
			if(
				!CanRecord.HasError && (
					Src.Is(Val, Core::Role::AddressOperation) || Src.Is(ts_node_child(Val, 0), Core::Role::NumericSignToken) ||
					Src.Is(Val, Core::Role::NumLiteral) && (Src.GetView(Val).starts_with('+') || Src.GetView(Val).starts_with('-'))
				) && (
					Src.Is(Name, Core::Role::QualifiedIdentifier) || Src.Is(Name, Core::Role::TypeName) ||
					Src.Is(Name, Core::Role::TemplateInstantiationType)
				) && !Src.IsDeclaredTypeName(Src.GetView(Name), Src.GetStart(Name))
			) Groups.emplace(Src.GetStart(Name), Src.GetEnd(Name));
			continue;
		}
		// `sizeof` の式は後置の式の受手に為らない為，後置の演算の続く括弧の中の名前は型でなく値であり，後置の演算の前で終えた値は其の受手である（C11 6.5.2, 6.5.3, [expr.post]）
		if(Roles.test(static_cast<size_t>(Core::Role::SizeofExpr))) {
			const TSNode Type = Src.GetFieldChild(Node, Core::ChildRole::Type), Host = Src.GetParentOf(Node);
			const TSNode Name = !ts_node_is_null(Type) && ts_node_child_count(Type) == 1 ? ts_node_child(Type, 0) : TSNode{};
			const TSNode Val = Src.GetFieldChild(Node, Core::ChildRole::Val), Operand = ts_node_is_null(Val) ? Name : Val;
			if(
				!CanRecord.HasError && ts_node_eq(ts_node_child(Host, 0), Node) &&
				(Src.Is(Host, Core::Role::PostfixExprHost) || Src.Is(Host, Core::Role::UnaryPreOrUpdate)) && (
					!ts_node_is_null(Val) || Src.Is(Name, Core::Role::TypeName) || Src.Is(Name, Core::Role::QualifiedIdentifier) ||
					Src.Is(Name, Core::Role::TemplateInstantiationType)
				)
			) Groups.emplace(Src.GetStart(Operand), Src.GetEnd(Operand));
			continue;
		}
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
			// 値のテンプレートの名前は型引数と分けれない為，囲まない（後の実引数の値の名前を囲めば，全体を式と読む）
			if(Src.CanTakeTypeArgs(Src.GetView(Name), Src.GetStart(Name))) continue;
		}
		// 裸の名前でない型候補と曖昧でない型候補の読飛し（曖昧性は修復で包める裸の型候補だけで照会する）
		// 初期化子を持つ宣言は式へ読むと代入の左辺が演算の式に為り，文法が解析用の括弧をキャストと読む為に読み替えない
		// 型の前に `static`，`const` 等の指定子を持つ宣言は式文に為らない
		if(
			!Src.Is(Name, Core::Role::TypeName) || ts_node_child_count(Name) || !ts_node_eq(ts_node_child(Node, 0), Type) ||
			Src.Is(Src.GetFieldChild(Node, Core::ChildRole::Declarator), Core::Role::InitDeclarator) || !Src.IsAmbiguousDeclType(Node, Type)
		) continue;
		if(const uint32_t Use = Src.GetStart(Node); !Src.IsDeclaredName(Src.GetView(Name), Use)) continue;
		// 本体を持つ関数の定義の仮引数は式に為らない為，囲まずに誤読の位置として保護工程へ渡し，エラー領域の中の仮引数は逐語の本文に残る為に囲まない
		TSNode Host = Src.GetParentOf(Node);
		while(Src.Is(Host, Core::Role::DeclaratorParams) || Src.Is(Host, Core::Role::DeclaratorPart)) Host = Src.GetParentOf(Host);
		if(Src.Is(Host, Core::Role::FunctionDef)) {
			// 本体を従えるマクロの使用は，名前と実引数の括弧と本体だけから成る（指定子・修飾・メンバーの初期化を持つ物は，コンストラクター等の定義である）
			const TSNode Head = ts_node_child(Host, 0), Params = Src.GetFieldChild(Head, Core::ChildRole::ParamsField);
			TSNode Body = ts_node_next_sibling(Head);
			while(Src.Is(Body, Core::Role::Comment)) Body = ts_node_next_sibling(Body);
			// 名前だけ，又は名前と添字だけの実引数は，式と読んでも同じ綴りと空白に為る為，呼出に読み直せない使用でも読違としない (`EACH(Item item, items[count]) {}`)
			const uint32_t Count = ts_node_child_count(Node);
			const bool IsPlain = Count == 1 || Count == 2 && Src.Is(ts_node_child(Node, 1), Core::Role::AbstractArray);
			if(
				!CanReadBodies || !Src.IsMacroItem(Host) || ts_node_is_null(Params) || Src.GetEnd(Params) != Src.GetEnd(Head) ||
				!ts_node_eq(Body, Src.GetFieldChild(Host, Core::ChildRole::Body)) || !CanBeCall(Params)
			) {
				if(!IsPlain || !Src.IsMacroItem(Host)) Unwrapped.push_back(Src.OffsetInInput(Src.GetStart(Name)));
			} else if(Heads.empty() || Heads.back().first < Src.GetStart(Head)) Heads.emplace_back(Src.GetStart(Head), Src.GetEnd(Head));
		} else if(!Src.IsError(Host)) Groups.emplace(Src.GetStart(Name), Src.GetEnd(Name));
	}
	if(!Heads.empty()) {
		// 呼出へ読み直した木から，残る読違の修復（全ての使用を１度に読み直す為，残る定義は呼出と読めない物である）
		ReadMacroBodies(Src, Heads);
		RepairValDecls(Src, false);
		// 終了
		return;
	}
	Src.UnwrappedOffsets.insert(Src.UnwrappedOffsets.end(), Unwrapped.begin(), Unwrapped.end());
	// 読違を持たない本文の終了
	if(Groups.empty()) return;
	CollectEarlierNames(Src, Openers, Groups);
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
	std::vector<bool> CanYield; // 祖先毎のコルーチンの文脈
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
			// コルーチンのアクセサーの本体でだけ値を送り出す語を読み，内側の関数へは引継がない
			CanYield.resize(Ancestors.size());
			CanYield.push_back(
				ts_node_is_named(Node) && Src.Is(Node, Core::Role::GeneratorMarker) ||
				CanYield.back() && !Src.Is(Node, Core::Role::FunctionScope) && !Src.Is(Node, Core::Role::LambdaLiteral)
			);
			ProtectionRoots.resize(Ancestors.size());
			const bool IsChain = Src.Is(Node, Core::Role::BinaryPrecExpr) || Src.Is(Node, Core::Role::PrefixExpr) ||
			Src.Is(Node, Core::Role::PostfixBindingExpr) || Src.Is(Node, Core::Role::OperatorPrecBoundary) ||
			Src.Is(Node, Core::Role::ConditionalOperatorExpr);
			const TSNode Protection = IsChain ? ts_node_is_null(ProtectionRoots.back()) ? Node : ProtectionRoots.back() : TSNode{};
			ProtectionRoots.push_back(Protection);
			// コードの連鎖へ通常コメントを含めない事の返戻
			if(Src.Is(Node, Core::Role::Comment)) return false;
			const TSSymbol Kind = Src.GetSymbol(Node);
			// 宣言の属性を再走査しない事の返戻
			if(Kind == Reading.OperatorDeclarationSymbol || Kind == Reading.PrecedenceGroupSymbol) return false;
			// 二項式の被演算子と優先順位の取得
			const BinaryParts Binary = GetBinaryOf(Src, Precedence, Node);
			if(Binary.IsUnknown) Src.ProtectedOperatorChains.emplace_back(Src.GetStart(Protection), Src.GetEnd(Protection));
			if(Binary.Prec || Binary.IsUnknown) {
				const bool HasTypeOperand = Src.Is(Node, Core::Role::ComposedTypeCast);
				Parts.emplace(Node.id, ChainParts{Binary.Left, Binary.Right, Binary.Prec, 0, false, HasTypeOperand, HasTypeOperand});
			} else if(Src.Is(Node, Core::Role::PrefixExpr)) {
				if(
					std::array<TSNode, 2> Children{};
					GetCodeChildren(Src, Node, Children) == Children.size() && !Src.Is(Children[0], Core::Role::DotToken)
				) Parts.emplace(Node.id, ChainParts{Children[1], {}, std::numeric_limits<int>::max(), 0, true, false});
			} else if(Reading.DoesMisbindPostfixOperand && Src.Is(Node, Core::Role::PostfixBindingExpr) && !Src.HasError(Node)) {
				if(std::array<TSNode, 1> Children{}; GetCodeChildren(Src, Node, Children)) {
					Parts.emplace(Node.id, ChainParts{Children[0], {}, 0, 0, false, true});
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
			// 前置の演算子の直後とコルーチンの外では，式を導く語を名前として解析する
			if(
				Src.Is(Node, Core::Role::AwaitVal) && Src.Is(Parent, Core::Role::Await) && Ancestors.size() > 1 &&
				Src.Is(Ancestors[Ancestors.size() - 2], Core::Role::PrefixExpr) ||
				Src.Is(Node, Core::Role::YieldVal) && Src.Is(Parent, Core::Role::KeywordJump) && !CanYield.back()
			) {
				// 名前の後へ続けれる被演算子の先頭のトークンを判定する
				std::array<TSNode, 2> Children{};
				if(GetCodeChildren(Src, Parent, Children) == Children.size()) {
					TSNode Lead = Children[1];
					while(ts_node_child_count(Lead)) Lead = ts_node_child(Lead, 0);
					if(Src.Is(Node, Core::Role::YieldVal) || Src.Is(Lead, Core::Role::AwaitOperandLead)) {
						const std::string_view Original = Src.GetView(Node);
						TextEdit::Push(Src.GetStart(Node), Src.GetEnd(Node), "_" + std::string(Original), Edits);
						Originals.push_back({Src.GetStart(Node), Src.GetEnd(Node), std::string(Original)});
					}
				}
			}
			if(Src.Is(Node, Core::Role::UserDefinedOperator)) {
				const std::string_view Original = Src.GetView(Node);
				if(
					const std::unordered_map<std::string_view, std::string_view>::const_iterator StandIn = Reading.OperatorStandIns.find(Original);
					Src.Is(Parent, Core::Role::BinaryPrecExpr) && StandIn != Reading.OperatorStandIns.end()
				) {
					TextEdit::Push(Src.GetStart(Node), Src.GetEnd(Node), std::string(StandIn->second), Edits);
					Originals.push_back({Src.GetStart(Node), Src.GetEnd(Node), std::string(Original)});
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
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After = std::upper_bound(
			Src.ProtectedOperatorChains.begin(),
			Src.ProtectedOperatorChains.end(),
			std::pair{Start, std::numeric_limits<uint32_t>::max()}
		);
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
