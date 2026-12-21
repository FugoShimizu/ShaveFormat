#include "Core/Canonicalizer.hpp"
#include "Core/CodeLayout.hpp"
#include "Core/CoreObservation.hpp"
#include "Core/FormatIR.hpp"
#include "Core/LineBreaker.hpp"
#include "Core/SourceProjector.hpp"
#include "Core/SyntaxModel.hpp"
#include "Core/SyntaxNormalizer.hpp"
#include "Core/SyntaxRole.hpp"
#include "Profile/GrammarProfile.hpp"
#include "Util/FormatLimitExceeded.hpp"
#include "Util/InputNormalizer.hpp"
#include "Util/Lang.hpp"
#include "Util/LayoutTypes.hpp"
#include "Util/OutputFinalizer.hpp"
#include "Util/ParseAdapter.hpp"
#include "Util/ParsedTree.hpp"
#include "Util/SyntaxParser.hpp"
#include "Util/TextMetrics.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <initializer_list>
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using FixtureId = uint32_t; // テスト用の組立の木の要素の番号

enum class FixtureKind : uint8_t {
	Sequence, // 子の並び
	AnchorMark, // ノードへ戻れる出力上のアンカー（子の範囲が其のノードの出力）
	BlankLine, // 構造から決めた空行
	DeclarationSplit, // 行幅に依り複数の宣言へ分ける統合宣言（子は接頭部・中間部・終端部・宣言子の区切・宣言の間の改行と宣言子毎の名前と初期化子の組）
	Group, // 共通の選択単位
	HardBreak, // 必須の改行
	IfBroken, // 指定したグループの選択形だけ出す断片
	IndentScope, // 構文上の本体又は継続範囲の深さ
	OwnedRegion, // 所有領域の出力を置く位置
	SoftBreak, // 平坦時と折返時の表現を持つ選択可能な境界
	Space, // トークンの区切又は規約が要求する空白
	Token, // デコード済のトークン又は規則から生成する固定トークン
	Verbatim // 変更不能な値・照合対象
}; // テスト用の組立の木の要素の種類

// テスト用の組立の木の一部の要素だけが持つ属性
struct FixtureDetail {
	Core::NodeId BodyParent = Core::NoNode; // 幅で包む本体の構文上の親
	uint32_t ExpansionDependency = Core::NoGroup; // 此のグループの展開を必要とする先行グループ
	bool IsChainBody = false; // 本体が制御見出の連鎖か
	bool DoesExcludeCodeNewlines = false; // リテラルの値の改行をコードの展開要因にしないか
	bool DoesExcludeTextNewlines = false; // 逐語テキストの改行が全てコメント内で，空行判定では数えないか
};

// テスト用の組立の木の要素（子とテキストは共有領域の範囲で参照する）
struct FixtureItem {
	FixtureKind Kind = FixtureKind::Sequence; // 要素の種類
	Core::GeneratedToken Generated = Core::GeneratedToken::None; // 規則から生成したトークンの種類
	bool HasNewline = false; // テキストに改行を含むか
	bool IsActivatedWhenFlat = false; // 条件付断片が展開時でなく平坦時に有効か
	// 逐語の先頭行と末尾行の内容の有無
	bool HasHeadContent = false;
	bool HasTailContent = false;
	std::optional<Core::FormOperation> Operation {}; // グループの展開時に選ぶ構文上の操作（単なる折返には無）
	uint32_t Group = Core::NoGroup; // グループの番号（グループ自身と，条件付断片が参照するグループ）
	Core::NodeId Node = Core::NoNode; // アンカーのノード
	Core::FormatRange Text {}; // テキストの範囲
	Core::FormatRange Children {}; // 子の番号の並び
	uint32_t Detail = Core::NoDetail; // 一部の要素だけが持つ属性の番号（無ければ無）
};

// 製品の書込器へドキュメント順に書くテスト用の組立の木（平坦形・展開形が同じ部分木を共有する）
struct FixtureTree {
	std::vector<FixtureItem> Items; // 要素（番号で参照する）
	std::vector<FixtureId> Links; // 要素毎の子の番号の並び
	std::vector<FixtureDetail> Details; // 一部の要素だけが持つ属性
	std::string Texts; // 共有するテキスト
	FixtureId Root = Core::NoItem; // 根の要素
	std::shared_ptr<const Core::SyntaxModel> NormalizedSyntax; // 読取専用の正規化後の構文（無ければ構文を持たない組立の木が使う構文）
	std::span<const FixtureId> GetChildrenOf(const FixtureItem &Item) const; // 要素の子の取得関数
	std::string_view GetTextOf(const FixtureItem &Item) const; // 要素のテキストの取得関数
	Core::FormatIR Arrange() const; // 製品の書込器へ前順に書いたドキュメント順の列の取得関数
	FixtureDetail &EditDetail(const FixtureId Id); // 要素の属性の変更関数
	FixtureId Parent(const FixtureKind Kind, const std::span<const FixtureId> Children); // 子を持つ要素の追加関数
	FixtureId LeafRange(const Core::FormatRange Range, const FixtureKind Kind); // 共有テキストの範囲を持つ葉の追加関数
	FixtureId Leaf(const std::string_view Text, const FixtureKind Kind); // 子を持たない要素の追加関数
};

// 構文を持たない組立の木が書込器へ渡す構文と，其の中の制御構文及び書込器が読む役割を持たない名前
struct FixtureSyntax {
	std::shared_ptr<const Core::SyntaxModel> Syntax; // 読取専用の正規化後の構文
	Core::NodeId Control = Core::NoNode; // 見出と本体を対応付ける制御構文
	std::array<Core::NodeId, 2> Names { Core::NoNode, Core::NoNode }; // 書込器が読む役割を持たない名前
};

/**
 * namespace Core
 * テスト条件の検査関数
 * O(1)
 * @param IsSatisfied 成功条件
 * @param Msg 失敗箇所
 * @throws std::runtime_error 条件を満たさない場合
 */
static void Check(const bool IsSatisfied, const char *const Msg) {
	// テスト条件の確認
	if(!IsSatisfied) throw std::runtime_error(Msg);
	// 終了
	return;
}

/**
 * 正規の入力経路から構文を投影する関数
 * 入力のテキスト長 B と解析・投影で訪問するトークン・ノードの延数 N に対し O(B + N)
 * @param Lang 入力言語
 * @param Src 入力
 * @return 入力と構文木を持たない構文表
 * @throws std::runtime_error 入力が受理されない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 指定された言語を呼出先が扱えない場合
 * @throws std::length_error 入力側又は投影先のテキスト・要素の数が保持領域の最大長を超える場合
 * @throws std::out_of_range 入力側又は投影先のノード・共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::system_error 呼出先の同期処理がシステムのエラーで失敗した場合
 */
static Core::SyntaxModel ProjectSrc(const ::Lang Lang, const std::string &Src) {
	// 正規の入力経路を使う構文の投影
	const GrammarProfile &Profile = GrammarProfile::Resolve(Lang);
	InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Src);
	Check(Normalized.Reason == FailureReason::None, "the scaling input was rejected before parsing");
	ParseInput Input = ParseAdapter::Adapt(Profile, Normalized);
	Check(Input.Decision == ParseDecision::Continue, "the scaling input was rejected during adaptation");
	const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
	Check(Parsed.GetParseDecision() == ParseDecision::Continue, "the scaling input was rejected during parsing");
	// 独立した構文表の返戻
	return Core::SourceProjector::Project(*Input.Profile, Parsed, Input).Syntax;
}

/**
 * 構文を持たない組立の木が使う構文の取得関数
 * 初回は入力の解析・投影で訪問するトークン・ノードの延数 N に対し O(N)，以降は O(1)
 * @return C の `if` 文を持つ関数の構文と，其の制御構文及び２つの名前
 * @throws std::runtime_error 入力が受理されないか，制御構文又は名前が見付からない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 指定された言語を呼出先が扱えない場合
 * @throws std::length_error 入力側又は投影先のテキスト・要素の数が保持領域の最大長を超える場合
 * @throws std::out_of_range 入力側又は投影先のノード・共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::system_error 呼出先の同期処理がシステムのエラーで失敗した場合
 */
static const FixtureSyntax &GetFixtureSyntax() {
	// 初回だけ投影する構文と，書込器が制御構文として読む `if` 文と役割の無い名前の位置
	static const FixtureSyntax Shared = [] -> FixtureSyntax {
		FixtureSyntax Result {
			std::make_shared<Core::SyntaxModel>(ProjectSrc(Lang::Get(Lang::C), "void f(void) {\n\tif(c) b();\n}\n"))
		};
		const Core::SyntaxModel &Syntax = *Result.Syntax;
		for(Core::NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			if(Syntax.Is(Id, Core::Role::If) && Syntax.Is(Id, Core::Role::Control)) Result.Control = Id;
			else if(Syntax.IsNamed(Id) && Syntax.GetChildrenOf(Id).empty()) {
				const std::string Text = Syntax.GetText(Id);
				if(Text == "b") Result.Names[0] = Id;
				else if(Text == "c") Result.Names[1] = Id;
			}
		}
		Check(
			Result.Control != Core::NoNode && Result.Names[0] != Core::NoNode && Result.Names[1] != Core::NoNode,
			"the fixture syntax lost its control statement or names"
		);
		// 投影した構文と其のノードの返戻
		return Result;
	}();
	// 共有する構文と其のノードの返戻
	return Shared;
}

/**
 * 要素の子の取得関数
 * @param Item 要素
 * @return 子の番号の並び
 */
std::span<const FixtureId> FixtureTree::GetChildrenOf(const FixtureItem &Item) const {
	// 子の番号の範囲の返戻
	return std::span<const FixtureId>(Links).subspan(Item.Children.Begin, Item.Children.Size);
}

/**
 * 要素のテキストの取得関数
 * @param Item 要素
 * @return 共有するテキストの範囲
 * @throws std::out_of_range 共有範囲がテキストに無い場合
 */
std::string_view FixtureTree::GetTextOf(const FixtureItem &Item) const {
	// テキストの範囲の返戻
	return std::string_view(Texts).substr(Item.Text.Begin, Item.Text.Size);
}

/**
 * 要素の属性の変更関数
 * 償却 O(1)
 * @param Id 要素の番号
 * @return 変更出来る属性（持たなければ既定値で追加した物）
 * @throws std::bad_alloc 属性のメモリーを確保出来ない場合
 * @throws std::length_error 属性の数が保持領域の最大長を超える場合
 */
FixtureDetail &FixtureTree::EditDetail(const FixtureId Id) {
	// 属性を持たない要素への領域の割当
	uint32_t &Detail = Items[Id].Detail;
	if(Detail == Core::NoDetail) {
		Detail = static_cast<uint32_t>(Details.size());
		Details.emplace_back();
	}
	// 要素の属性の返戻
	return Details[Detail];
}

/**
 * 子を持つ要素の追加関数
 * 子の数 C に対し償却 O(C)
 * @param Kind 要素の種類
 * @param Children 子の番号の並び
 * @return 要素の番号
 * @throws std::bad_alloc 要素又は子の並びのメモリーを確保出来ない場合
 * @throws std::length_error 要素又は子の並びが保持領域の最大長を超える場合
 */
FixtureId FixtureTree::Parent(const FixtureKind Kind, const std::span<const FixtureId> Children) {
	// 子を持つ要素の追加
	FixtureItem Item;
	Item.Kind = Kind;
	Item.Children = { static_cast<uint32_t>(Links.size()), static_cast<uint32_t>(Children.size()) };
	Links.insert(Links.end(), Children.begin(), Children.end());
	Items.push_back(Item);
	// 追加した要素の番号の返戻
	return static_cast<FixtureId>(Items.size() - 1);
}

/**
 * 共有テキストの範囲を持つ葉の追加関数
 * テキスト長 L に対し O(L)
 * @param Range テキストの共有範囲
 * @param Kind 要素の種類
 * @return 葉の番号
 * @throws std::bad_alloc 要素のメモリーを確保出来ない場合
 * @throws std::length_error 要素が保持領域の最大長を超える場合
 * @throws std::out_of_range 共有範囲がテキストに無い場合
 */
FixtureId FixtureTree::LeafRange(const Core::FormatRange Range, const FixtureKind Kind) {
	// 改行の位置から先頭行・末尾行の内容を記録した葉の追加
	FixtureItem Item;
	Item.Kind = Kind;
	Item.Text = Range;
	if(Kind == FixtureKind::Token || Kind == FixtureKind::Verbatim) {
		const std::string_view Text = GetTextOf(Item);
		size_t First = Text.size(), Last = Text.size();
		for(size_t Idx = 0; Idx < Text.size(); ++Idx) if(Text[Idx] == '\n') {
			First = std::min(First, Idx);
			Last = Idx;
		}
		Item.HasNewline = First != Text.size();
		Item.HasHeadContent = !Text.empty() && First;
		Item.HasTailContent = Item.HasNewline ? Last + 1 < Text.size() : !Text.empty();
	}
	Items.push_back(Item);
	// 追加した要素の番号の返戻
	return static_cast<FixtureId>(Items.size() - 1);
}

/**
 * 子を持たない要素の追加関数
 * テキスト長 B に対し償却 O(B)
 * @param Text テキスト（トークン・逐語・選択可能な境界の平坦時のテキスト）
 * @param Kind 要素の種類
 * @return 要素の番号
 * @throws std::bad_alloc テキスト又は要素のメモリーを確保出来ない場合
 * @throws std::length_error テキスト又は要素が保持領域の最大長を超える場合
 */
FixtureId FixtureTree::Leaf(const std::string_view Text, const FixtureKind Kind) {
	// テキストの控え
	const Core::FormatRange Range { static_cast<uint32_t>(Texts.size()), static_cast<uint32_t>(Text.size()) };
	Texts.append(Text);
	// テキストを控えた葉の返戻
	return LeafRange(Range, Kind);
}

/**
 * 製品の書込器へ前順に書いたドキュメント順の列の取得関数
 * 木を前順に１度辿り，包む要素は開始と終了の対で，統合宣言は部分の開始と出力順の部分で書く
 * 辿る要素数 N と製品の書込の費用 Q に対し O(N + Q)
 * @return ドキュメント順の中間表現
 * @throws FormatLimitExceeded 中間表現の不変条件を満たさない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range 構文の照会がノード表の範囲外を参照する場合
 */
Core::FormatIR FixtureTree::Arrange() const {
	// 前順の走査の作業枠
	struct Frame {
		FixtureId Id; // 要素
		size_t Next = 0; // 次の子
		bool HasEntered = false; // 開始を書いたか
		std::vector<std::pair<FixtureId, Core::DeclPartRole>> Order {}; // 統合宣言の出力順の子と部分の役割
	};
	Core::FormatWriter Writer(NormalizedSyntax ? *NormalizedSyntax : *GetFixtureSyntax().Syntax);
	Core::FormatSpan Document;
	// 要素の作成とドキュメントの区間の末尾への接続
	const auto Write = [&Writer, &Document](
		const Core::FormatItemKind Kind,
		const FixtureItem &Item,
		const Core::FormatRange Text,
		const uint8_t Traits,
		const Core::ItemAttributes &Attributes
	) -> void {
		// 種類・生成トークン・ノード・テキスト・性質を持つ要素の書込
		Core::FormatItem Element;
		Element.Kind = Kind;
		Element.Generated = Item.Generated;
		Element.Node = Item.Node;
		Element.Text = Text;
		Element.Traits = Traits;
		Element.Group = Item.Group;
		Writer.Append(Writer.Write(Element, Attributes), Document);
		// 終了
		return;
	};
	std::vector<Frame> Pending;
	if(Root != Core::NoItem) Pending.push_back({ Root });
	while(!Pending.empty()) {
		const FixtureId Id = Pending.back().Id;
		const FixtureItem &Item = Items[Id];
		const FixtureDetail Detail = Item.Detail == Core::NoDetail ? FixtureDetail() : Details[Item.Detail];
		if(!Pending.back().HasEntered) {
			Pending.back().HasEntered = true;
			const Core::FormatRange Text = Writer.Keep(GetTextOf(Item));
			Core::ItemAttributes Attributes;
			Attributes.BodyParent = Detail.BodyParent;
			Attributes.ExpansionDependency = Detail.ExpansionDependency;
			Attributes.IsChainBody = Detail.IsChainBody;
			switch(Item.Kind) {
			case FixtureKind::Sequence:
				break;
			case FixtureKind::AnchorMark:
				Write(Core::FormatItemKind::AnchorBegin, Item, {}, 0, {});
				break;
			case FixtureKind::IndentScope:
				Write(Core::FormatItemKind::IndentBegin, Item, {}, 0, {});
				break;
			case FixtureKind::IfBroken:
				Write(Core::FormatItemKind::IfBrokenBegin, Item, {}, Item.IsActivatedWhenFlat ? Core::IsActivatedWhenFlatTrait : 0, {});
				break;
			case FixtureKind::Group:
				{
					Core::FormatItem Element;
					Element.Kind = Core::FormatItemKind::GroupBegin;
					Element.Group = Item.Group;
					Element.Node = Item.Node;
					if(Item.Operation == Core::FormOperation::BraceBody || Item.Operation == Core::FormOperation::Continuation) {
						Element.Form = static_cast<uint8_t>(static_cast<uint8_t>(*Item.Operation) + 1);
					}
					Writer.Append(Writer.Write(Element, Attributes), Document);
				}
				break;
			case FixtureKind::DeclarationSplit:
				{
					// 共有部分と宣言子の組の出力順（宣言子の区切は共有部分の４番目）
					const std::span<const FixtureId> Parts = GetChildrenOf(Item);
					std::vector<std::pair<FixtureId, Core::DeclPartRole>> &Order = Pending.back().Order;
					if(Parts.size() > 4) {
						Order.emplace_back(Parts[0], Core::DeclPartRole::Prefix);
						for(size_t Idx = 5; Idx < Parts.size(); ++Idx) {
							if(Idx > 5) Order.emplace_back(Parts[3], Core::DeclPartRole::Separator);
							const std::span<const FixtureId> Unit = GetChildrenOf(Items[Parts[Idx]]);
							Order.emplace_back(Unit.empty() ? Core::NoItem : Unit.front(), Core::DeclPartRole::Name);
						}
						Order.emplace_back(Parts[1], Core::DeclPartRole::Middle);
						for(size_t Idx = 5; Idx < Parts.size(); ++Idx) {
							const std::span<const FixtureId> Unit = GetChildrenOf(Items[Parts[Idx]]);
							if(Unit.size() < 2) continue;
							const FixtureId Val = Unit[1];
							if(Val != Core::NoItem && (Items[Val].Children.Size || Items[Val].Kind != FixtureKind::Sequence) && Idx > 5) {
								Order.emplace_back(Parts[3], Core::DeclPartRole::Separator);
							}
							Order.emplace_back(Val, Core::DeclPartRole::Val);
						}
						Order.emplace_back(Parts[2], Core::DeclPartRole::Tail);
					}
					Write(Core::FormatItemKind::DeclBegin, Item, {}, 0, {});
				}
				break;
			case FixtureKind::SoftBreak:
				Write(Core::FormatItemKind::SoftBreak, Item, Text, 0, {});
				break;
			case FixtureKind::HardBreak:
				Write(Core::FormatItemKind::HardBreak, Item, {}, 0, {});
				break;
			case FixtureKind::BlankLine:
				Write(Core::FormatItemKind::BlankLine, Item, {}, 0, {});
				break;
			case FixtureKind::OwnedRegion:
				Write(Core::FormatItemKind::OwnedRegion, Item, {}, 0, {});
				break;
			case FixtureKind::Verbatim:
				{
					uint8_t Traits = 0;
					if(Item.HasNewline) Traits |= Core::HasNewlineTrait;
					if(Item.HasNewline && !Detail.DoesExcludeTextNewlines) Traits |= Core::HasBlankNewlineTrait;
					if(Item.HasNewline && !Detail.DoesExcludeTextNewlines && !Detail.DoesExcludeCodeNewlines) Traits |= Core::HasCodeNewlineTrait;
					if(Item.HasHeadContent) Traits |= Core::HasHeadContentTrait;
					if(Item.HasTailContent) Traits |= Core::HasTailContentTrait;
					Write(Core::FormatItemKind::Verbatim, Item, Text, Traits, {});
				}
				break;
			case FixtureKind::Token:
				Write(Core::FormatItemKind::Token, Item, Text, 0, {});
				break;
			case FixtureKind::Space:
				Write(Core::FormatItemKind::Space, Item, Text, 0, {});
				break;
			}
		}
		// 子又は統合宣言の次の部分の巡回
		Frame &Cur = Pending.back();
		if(Item.Kind == FixtureKind::DeclarationSplit) {
			if(Cur.Next < Cur.Order.size()) {
				const auto [Child, Role] = Cur.Order[Cur.Next++];
				Core::FormatItem Marker;
				Marker.Kind = Core::FormatItemKind::DeclPart;
				Marker.Node = Item.Node;
				Marker.Form = static_cast<uint8_t>(Role);
				Writer.Append(Writer.Write(Marker), Document);
				if(Child != Core::NoItem) Pending.push_back({ Child });
				continue;
			}
		} else if(Cur.Next < Item.Children.Size) {
			const FixtureId Child = Links[Item.Children.Begin + Cur.Next++];
			if(Child != Core::NoItem) Pending.push_back({ Child });
			continue;
		}
		// 終了の要素の書込
		switch(Item.Kind) {
		case FixtureKind::AnchorMark:
			Write(Core::FormatItemKind::AnchorEnd, Item, {}, 0, {});
			break;
		case FixtureKind::IndentScope:
			Write(Core::FormatItemKind::IndentEnd, Item, {}, 0, {});
			break;
		case FixtureKind::IfBroken:
			Write(Core::FormatItemKind::IfBrokenEnd, Item, {}, 0, {});
			break;
		case FixtureKind::DeclarationSplit:
			Write(Core::FormatItemKind::DeclEnd, Item, {}, 0, {});
			break;
		case FixtureKind::Group:
			Write(Core::FormatItemKind::GroupEnd, Item, {}, 0, {});
			break;
		default:
			break;
		}
		Pending.pop_back();
	}
	// ドキュメント順の列の返戻
	return Writer.Finish(Document);
}

namespace Core {
	// 製品の手順を変えず測定区間と選択を観測するテスト用の関数
	struct LineBreakerMeasurement {
		// 解決した中間表現と製品の測定区間・選択の観測結果
		struct Result {
			BrokenIR Output; // 解決済の中間表現
			std::vector<std::pair<uint32_t, bool>> Trials; // 測った合法形毎の測定区間の幅と収まったか
			std::vector<uint8_t> Selections; // グループ番号毎に展開形を選んだか
		};

		/**
		 * 中間表現を製品の手順で評価する関数
		 * 要素数 N と製品の行分割の費用 Q に対し O(N + Q)
		 * @param IR 幅非依存の中間表現
		 * @param MaxChars 最大文字数
		 * @return 解決結果と観測
		 * @throws FormatLimitExceeded 中間表現が不整合の場合
		 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
		 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
		 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
		 */
		static Result Run(FormatIR IR, const size_t MaxChars) {
			// 製品の解決と測定区間の観測
			Result Checked;
			Checked.Output = LineBreaker(MaxChars).ResolveObserved(std::move(IR), &Checked.Trials);
			// グループの開始の採否からの選択状態の収集（２つ目以降の宣言で再び出す共有部分は別の選択の為に除く）
			const BrokenIR &Output = Checked.Output;
			const size_t Count = Output.Order.empty() ? Output.GetSize() : Output.Order.size();
			for(size_t Place = 0; Place < Count; ++Place) {
				if(!Output.Order.empty() && (Output.Order[Place].Element == NoItem || Output.Order[Place].IsRepeated)) continue;
				const FormatItem &Element = Output.At(Output.Order.empty() ? static_cast<uint32_t>(Place) : Output.Order[Place].Element);
				if(Element.Kind != FormatItemKind::GroupBegin) continue;
				if(Checked.Selections.size() <= Element.Group) Checked.Selections.resize(static_cast<size_t>(Element.Group) + 1, 0);
				const uint8_t Resolution = Output.Order.empty() ? Element.Resolution : Output.OrderResolution[Place];
				Checked.Selections[Element.Group] = Resolution & IsBrokenResolution ? 1 : 0;
			}
			// 製品の評価結果と観測の返戻
			return Checked;
		}

		/**
		 * テスト用の組立の木を製品の書込器でドキュメント順の列へ書いて製品の手順で評価する関数
		 * 木の要素数 N と製品の行分割の費用 Q に対し O(N + Q)
		 * @param Tree テスト用の組立の木
		 * @param MaxChars 最大文字数
		 * @return 解決結果と観測
		 * @throws FormatLimitExceeded 中間表現が不整合の場合
		 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
		 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
		 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
		 */
		static Result Run(const FixtureTree &Tree, const size_t MaxChars) {
			// 並べた列の評価結果の返戻
			return Run(Tree.Arrange(), MaxChars);
		}
	};
}

/**
 * 展開時だけ出すトークンの追加関数
 * テキストのバイト数 B に対し O(B)
 * @param IR 中間表現
 * @param Group 従うグループの番号
 * @param Text 展開時のテキスト
 * @return 条件付要素の番号
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 */
static FixtureId AddConditional(FixtureTree &IR, const uint32_t Group, const std::string_view Text) {
	// 条件付要素とグループの関連付
	const FixtureId Id = IR.Parent(FixtureKind::IfBroken, std::vector<FixtureId>{ IR.Leaf(Text, FixtureKind::Token) });
	IR.Items[Id].Group = Group;
	// 条件付要素の番号の返戻
	return Id;
}

/**
 * 子を持つグループの追加関数
 * 子の数 N に対し O(N)
 * @param IR 中間表現
 * @param Group グループの番号
 * @param Children 子の並び
 * @return グループの要素番号
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 */
static FixtureId AddGroup(FixtureTree &IR, const uint32_t Group, const std::vector<FixtureId> &Children) {
	// グループと識別番号の設定
	const FixtureId Id = IR.Parent(FixtureKind::Group, Children);
	IR.Items[Id].Group = Group;
	// グループの要素番号の返戻
	return Id;
}

namespace Core {
	// 既存の文脈準備と同時に作った後送の要約を観測する入口
	struct CanonicalizerAccess {
		/**
		 * 後送の要約の照合関数
		 * 文脈の準備で訪問するノード・子数 N に対し O(N)
		 * @param Syntax 読取専用の構文
		 * @param Count 部分木の開始と本文の期待数
		 * @throws std::runtime_error 共通走査が開始又は本文を要約して居ない場合
		 * @throws std::bad_alloc 要約又は作業列を確保出来ない場合
		 * @throws std::length_error 要約又は作業列の件数が上限を超える場合
		 * @throws std::out_of_range 要約の参照先が表に無い場合
		 */
		static void CheckHeredocSummary(const SyntaxModel &Syntax, const uint32_t Count) {
			// 専用の走査を呼ばず，文脈準備だけで後送の２つの数が揃う事の照合
			FormatWriter IR(Syntax);
			Canonicalizer::Builder State { Syntax, IR };
			Canonicalizer::PrepareContexts(State);
			const Canonicalizer::HeredocSummary &Summary = State.Heredocs.at(Syntax.GetRoot());
			Check(Summary.Begins == Count && Summary.Bodies == Count, "context traversal did not summarize deferred literals");
			// 封止中は候補を読まない為，子数に比例する０の並びも確保しない
			State.NoBreakDepth = 1;
			for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
				const std::pmr::vector<uint8_t> Candidates = Canonicalizer::BreakBoundaries(State, Id);
				Check(Candidates.empty() && !Candidates.capacity(), "sealed syntax allocated unused break candidates");
			}
			// 終了
			return;
		}
	};
}

/**
 * Python の正規の入力経路から構文を投影する関数
 * 入力のテキスト長 B と解析・投影で訪問するトークン・ノードの延数 N に対し O(B + N)
 * @param Src 入力
 * @return 投影した構文
 * @throws FormatLimitExceeded 入力又は投影が上限を超える場合
 * @throws std::runtime_error 入力を受理出来ない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 指定された言語を呼出先が扱えない場合
 * @throws std::length_error 入力側又は投影先のテキスト・要素の数が保持領域の最大長を超える場合
 * @throws std::out_of_range 入力側又は投影先のノード・共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::system_error 呼出先の同期処理がシステムのエラーで失敗した場合
 */
static Core::SyntaxModel ProjectPython(const std::string &Src) {
	// Python の構文の返戻
	return ProjectSrc(Lang::Get(Lang::Python), Src);
}

/**
 * 解決済の要素から行分割のテキストを得る関数
 * 解決済の要素数 N と出力バイト数 B に対し O(N + B)
 * @param IR 解決済の中間表現
 * @return 出力のテキスト
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range 解決済のテキストの範囲が共有領域に無い場合
 */
static std::string Render(const Core::BrokenIR &IR) {
	// 出力順の位置の採否に従うテキストの連結
	std::string Text;
	const size_t Count = IR.Order.empty() ? IR.GetSize() : IR.Order.size();
	for(size_t Place = 0; Place < Count; ++Place) {
		const uint32_t Index = IR.Order.empty() ? static_cast<uint32_t>(Place) : IR.Order[Place].Element;
		if(Index == Core::NoItem) {
			Text.push_back('\n');
			continue;
		}
		const Core::FormatItem &Element = IR.At(Index);
		const uint8_t Resolution = IR.Order.empty() ? Element.Resolution : IR.OrderResolution[Place];
		if(Resolution & Core::IsHiddenResolution) continue;
		switch(Element.Kind) {
		case Core::FormatItemKind::SoftBreak:
			if(Resolution & Core::IsBrokenResolution) Text.push_back('\n');
			else Text.append(IR.GetTextOf(Element));
			break;
		case Core::FormatItemKind::HardBreak:
			Text.push_back('\n');
			break;
		case Core::FormatItemKind::Token:
		case Core::FormatItemKind::Space:
		case Core::FormatItemKind::Verbatim:
			Text.append(IR.GetTextOf(Element));
			break;
		default:
			break;
		}
	}
	// テキストの返戻
	return Text;
}

/**
 * 継続括弧と代入の接頭部を持つテストケースの構築関数
 * テキストのバイト数 B に対し O(B)
 * @param HasVerbatim 複数行の文字列と後続の組を使うか
 * @return ラッパーと直前の境界が同じ単位に属する中間表現
 * @throws FormatLimitExceeded 中間表現の構造が不整合の場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 */
static Core::FormatIR MakeContinuationFixture(const bool HasVerbatim) {
	// 継続括弧と代入の接頭部を持つテストケースの構築
	FixtureTree Fixture;
	FixtureId Content;
	if(HasVerbatim) {
		const std::vector<FixtureId> TupleParts {
			Fixture.Leaf("(", FixtureKind::Token),
			Fixture.Leaf("", FixtureKind::SoftBreak),
			Fixture.Leaf("a,", FixtureKind::Token),
			Fixture.Leaf(" ", FixtureKind::SoftBreak),
			Fixture.Leaf("b", FixtureKind::Token),
			Fixture.Leaf("", FixtureKind::SoftBreak),
			Fixture.Leaf(")", FixtureKind::Token)
		};
		Fixture.Items[TupleParts.front()].Generated = Core::GeneratedToken::CallOpen;
		Fixture.Items[TupleParts.back()].Generated = Core::GeneratedToken::CallClose;
		const FixtureId Tuple = AddGroup(Fixture, 0, TupleParts);
		const FixtureId Literal = Fixture.Leaf("\"\"\"\n" + std::string(120, 'x') + "\"\"\"", FixtureKind::Verbatim);
		Fixture.EditDetail(Literal).DoesExcludeCodeNewlines = true;
		const std::vector<FixtureId> ContentParts {
			Literal,
			Fixture.Leaf(" %", FixtureKind::Token),
			Fixture.Leaf(" ", FixtureKind::SoftBreak),
			Tuple
		};
		Content = AddGroup(Fixture, 1, ContentParts);
	} else {
		const std::vector<FixtureId> ContentParts {
			Fixture.Leaf("aaaa +", FixtureKind::Token),
			Fixture.Leaf(" ", FixtureKind::SoftBreak),
			Fixture.Leaf("bbbb", FixtureKind::Token)
		};
		Content = AddGroup(Fixture, 1, ContentParts);
	}
	const std::vector<FixtureId> WrapperParts {
		AddConditional(Fixture, 2, "("),
		Fixture.Leaf("", FixtureKind::SoftBreak),
		Content,
		Fixture.Leaf("", FixtureKind::SoftBreak),
		AddConditional(Fixture, 2, ")")
	};
	const FixtureId Wrapper = AddGroup(Fixture, 2, WrapperParts);
	Fixture.Items[Wrapper].Node = GetFixtureSyntax().Names[0];
	Fixture.Items[Wrapper].Operation = Core::FormOperation::Continuation;
	const std::vector<FixtureId> AssignmentParts {
		Fixture.Leaf(HasVerbatim ? "x =" : "body: str =", FixtureKind::Token),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		Wrapper
	};
	Fixture.Root = AddGroup(Fixture, 3, AssignmentParts);
	// 列へ並べた継続括弧のテストケースの返戻
	return Fixture.Arrange();
}

/**
 * 深いコンテナーの幅０の判定を照合する関数
 * 最大のグループ数 N と実入力の解析・投影・正規化・構築の費用 Q に対し O(N + Q)
 * @throws std::runtime_error 平坦形・必須境界・出力が一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws std::invalid_argument 呼出先が対象の言語又は引数の組合せを扱えない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::system_error 呼出先の同期処理がシステムのエラーで失敗した場合
 */
static void VerifyZeroWidthScaling() {
	// 深いコンテナーの幅０の判定を照合
	for(const bool HasMandatory : { false, true }) for(const uint32_t Count : std::initializer_list<uint32_t>{ 512, 1024 }) {
		FixtureTree Fixture;
		FixtureId Content = Fixture.Leaf("2", FixtureKind::Token);
		if(HasMandatory) {
			const std::vector<FixtureId> Parts { Content, Fixture.Leaf("", FixtureKind::HardBreak), Fixture.Leaf("3", FixtureKind::Token) };
			Content = Fixture.Parent(FixtureKind::Sequence, Parts);
		}
		for(uint32_t Group = 0; Group < Count; ++Group) {
			const std::vector<FixtureId> Parts {
				Fixture.Leaf("[1,", FixtureKind::Token),
				Fixture.Leaf(" ", FixtureKind::SoftBreak),
				Content,
				Fixture.Leaf("", FixtureKind::SoftBreak),
				Fixture.Leaf("]", FixtureKind::Token)
			};
			Content = AddGroup(Fixture, Group, Parts);
		}
		Fixture.Root = Content;
		const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(std::move(Fixture), 0);
		Check(Checked.Trials.empty() && Checked.Selections.size() == Count, "zero width measured an interval or lost a group");
		for(const uint8_t IsBroken : Checked.Selections) {
			Check(static_cast<bool>(IsBroken) == HasMandatory, "zero width discarded a mandatory boundary or kept an optional one");
		}
	}
	// 実際の JSON の入力経路でも，深さを倍増して正規化・中間表現の構築・幅０の評価の出力を照合する
	for(uint32_t Count = 256; Count < 4097; Count <<= 1) {
		std::string Src, Expected;
		for(uint32_t Depth = 0; Depth < Count; ++Depth) {
			Src.append("{\"a\":");
			Expected.append("{ \"a\": ");
		}
		Src.push_back('1');
		Src.append(Count, '}');
		Expected.push_back('1');
		for(uint32_t Depth = 0; Depth < Count; ++Depth) Expected.append(" }");
		Expected.push_back('\n');
		Core::SyntaxModel Projected = ProjectSrc(Lang::Get(Lang::JSON), Src);
		Core::SyntaxNormalizer().Normalize(Projected);
		const std::shared_ptr<const Core::SyntaxModel> Normalized = std::make_shared<Core::SyntaxModel>(std::move(Projected));
		Core::FormatIR IR = Core::Canonicalizer::Build(*Normalized);
		const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(std::move(IR), 0);
		const std::shared_ptr<const LaidOutCode> Code =
		std::make_shared<LaidOutCode>(Core::CodeLayout::Materialize(Core::BrokenIR(Checked.Output)));
		size_t Stored = 0;
		for(const CodeFragment &Row : Code->GetFragments()) Stored += Row.Text.size();
		Check(Stored + 1 == Expected.size(), "deep JSON layout stored more than its flat text");
		Check(
			OutputFinalizer::Finalize(*Code, CommentPlacementPlan(*Code), OutputEncoding()) == Expected,
			"deep JSON changed the independently specified flat output"
		);
	}
	// 波括弧が必須の本体を単一文でも展開し，２文以上の本体の必須改行を保つ
	struct ControlFixture {
		::Lang::ID Lang;
		const char *Header;
		const char *Body;
		const char *Inline; // 波括弧無で同行に続く本体
	}; // 条文が禁じる波括弧付の単一の制御本体の同行形
	constexpr ControlFixture ControlInputs[] {
		{ Lang::Go, "package p\nfunc f(){\n", "if x { g() } else { h() }\nif y { g(); h() }\n", "if x { g() } else { h() }" },
		{ Lang::Rust, "fn f(){\n", "if x { g(); } else { h(); }\nif y { g(); h(); }\n", "if x { g(); } else { h(); }" },
		{ Lang::Swift, "func f(){\n", "if x { g() } else { h() }\nif y { g(); h() }\n", "if x { g() } else { h() }" }
	};
	for(const ControlFixture &Input : ControlInputs) for(const size_t ControlCount : { 16U, 32U, 64U }) {
		std::string ControlSrc = Input.Header;
		for(size_t Idx = 0; Idx < ControlCount; ++Idx) ControlSrc += Input.Body;
		ControlSrc += "}\n";
		Core::SyntaxModel ControlSyntax = ProjectSrc(Lang::Get(Input.Lang), ControlSrc);
		Core::SyntaxNormalizer().Normalize(ControlSyntax);
		Core::FormatIR ControlIR = Core::Canonicalizer::Build(ControlSyntax);
		const std::string ControlText = Render(Core::LineBreakerMeasurement::Run(std::move(ControlIR), 0).Output);
		size_t ElseCount = 0, ElsePos = 0;
		while((ElsePos = ControlText.find("} else {\n", ElsePos)) != std::string::npos) {
			++ElseCount;
			ElsePos += std::string_view("} else {\n").size();
		}
		Check(ControlText.find(Input.Inline) == std::string::npos, "a braced single control body kept its inline form");
		Check(ElseCount == ControlCount, "a braced single control body lost its expanded else");
		Check(ControlText.find("if y {\n") != std::string::npos, "two statement control body lost its mandatory newline");
	}
	// 後送の有無・記法・照合の節を変え，兄弟数を倍増しても既存の文脈準備が後送を要約する
	struct DeferredFixture {
		const char *Src;
		const char *Body;
		uint32_t Begins; // 本体が始まるバイト位置
		const char *Head = nullptr; // 逐語内容として１度ずつ残す本文（無ければ検査しない）
	}; // 条文から定めた，封止行で保持する語と文区切
	constexpr DeferredFixture DeferredInputs[] {
		{ "if c then <<~C else 1 end\n  body\nC\n", "  body\nC", 1, "if c then <<~C else 1 end" },
		{ "unless c then <<~C else 1 end\n  body\nC\n", "  body\nC", 1, "unless c then <<~C else 1 end" },
		{ "case c when 1 then <<~C end\n  body\nC\n", "  body\nC", 1, "case c when 1 then <<~C end" },
		{ "if c then 1 elsif d then <<~C end\n  body\nC\n", "  body\nC", 1, "if c then 1 elsif d then <<~C end" },
		{ "foo(if c then <<~C else 1 end)\n  body\nC\n", "  body\nC", 1, "foo(if c then <<~C else 1 end)" },
		{ "x = <<~A; def m; 1; end\n  body\nA\n", "  body\nA", 1, "; def m;" },
		{ "x = <<~A; begin; y; rescue; z; end\n  body\nA\n", "  body\nA", 1, "begin y; rescue then z end" },
		{ "x = foo(a,b)\n", nullptr, 0 },
		{ "x = <<X\nbody\nX\n", "body\nX", 1 },
		{ "x = <<-X\n  dash body\n  X\n", "  dash body\n  X", 1 },
		{ "x = <<~X\n  squiggly body\nX\n", "  squiggly body\nX", 1 },
		{ "x = <<X\n#{value}\nX\n", "#{value}\nX", 1 },
		{ "foo(<<X, <<Y)\none\nX\ntwo\nY\n", "one\nX\ntwo\nY", 2 },
		{ "c = case y\nin 1 then <<~C end\n  one\nC\n", "  one\nC", 1 }
	};
	for(const DeferredFixture &Input : DeferredInputs) for(const uint32_t Count : { 32U, 64U }) {
		std::string Src;
		for(uint32_t Idx = 0; Idx < Count; ++Idx) Src += Input.Src;
		Core::SyntaxModel Syntax = ProjectSrc(Lang::Get(Lang::Ruby), Src);
		Core::SyntaxNormalizer().Normalize(Syntax);
		Core::CanonicalizerAccess::CheckHeredocSummary(Syntax, Input.Begins * Count);
		Core::FormatIR IR = Core::Canonicalizer::Build(Syntax);
		for(const size_t Width : { 0U, 128U }) {
			const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(IR, Width);
			if(!Input.Body) continue;
			// 開始数と独立して，本文の綴り・対応する終端・複数の本文の出現順を照合する
			const std::string Text = Render(Checked.Output);
			size_t Found = 0, Pos = 0;
			const std::string_view Body = Input.Body;
			while((Pos = Text.find(Body, Pos)) != std::string::npos) {
				++Found;
				Pos += Body.size();
			}
			Check(Found == Count, "deferred body text or emission order changed");
			if(Input.Head) {
				// 本文の保持だけでは見逃す，`then`・節の語・文区切の欠落を照合する
				Found = 0;
				Pos = 0;
				const std::string_view Head = Input.Head;
				while((Pos = Text.find(Head, Pos)) != std::string::npos) {
					++Found;
					Pos += Head.size();
				}
				Check(Found == Count, "sealed header lost a keyword or statement separator");
			}
		}
	}
	// 未展開マクロの括弧のグループを，幅０と狭い幅の両方で評価する
	for(const uint32_t Count : { 128U, 256U, 512U }) {
		std::string Src = "fn f(){m!{";
		for(uint32_t Idx = 0; Idx < Count; ++Idx) Src += "(a + 1),";
		Src += "};}\n";
		Core::SyntaxModel Syntax = ProjectSrc(Lang::Get(Lang::Rust), Src);
		Core::SyntaxNormalizer().Normalize(Syntax);
		Core::FormatIR IR = Core::Canonicalizer::Build(Syntax);
		for(const size_t Width : { 0U, 20U }) {
			const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(IR, Width);
			const std::string Text = Render(Checked.Output);
			Check(static_cast<size_t>(std::count(Text.begin(), Text.end(), ',')) == Count, "macro token groups lost a trailing comma");
			Check(Width || Text.find("m!{ (a + 1), (a + 1),") != std::string::npos, "zero width expanded macro token groups");
		}
	}
	// 終了
	return;
}

/**
 * 深い行の配置が生成したタブを本文へコピーしない事の照合関数
 * ネスト数 N と最終テキスト長 M に対し O(N + M)
 * @throws std::runtime_error 保持する本文長・位置又は最終テキストが一致しない場合
 * @throws std::bad_alloc 中間表現・配置・期待のテキストを確保出来ない場合
 * @throws std::length_error 中間表現又は出力が保持領域の最大長を超える場合
 * @throws std::out_of_range 中間表現又は配置の参照位置が範囲外の場合
 * @throws std::invalid_argument 呼出先が対象の言語又は引数の組合せを扱えない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::system_error 呼出先の同期処理がシステムのエラーで失敗した場合
 */
static void VerifyIndentScaling() {
	// 独立した構文の所有者を使う，必須改行を持つ深い呼出の配置
	const std::shared_ptr<const Core::SyntaxModel> Syntax = std::make_shared<Core::SyntaxModel>(ProjectPython("x\n"));
	for(const size_t MaxChars : { size_t(0), size_t(128) }) {
		size_t PrevStored = 0;
		for(uint32_t Count = 256; Count < 4096; Count <<= 1) {
			FixtureTree Fixture;
			Fixture.NormalizedSyntax = Syntax;
			FixtureId Content = Fixture.Leaf("x", FixtureKind::Token);
			for(uint32_t Group = 0; Group < Count; ++Group) {
				const std::vector<FixtureId> Inner { Fixture.Leaf("", FixtureKind::HardBreak), Content };
				const std::vector<FixtureId> Parts {
					Fixture.Leaf("f(", FixtureKind::Token),
					Fixture.Parent(FixtureKind::IndentScope, Inner),
					Fixture.Leaf("", FixtureKind::HardBreak),
					Fixture.Leaf(")", FixtureKind::Token)
				};
				Content = AddGroup(Fixture, Group, Parts);
			}
			Fixture.Root = Content;
			const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(std::move(Fixture), MaxChars);
			const std::shared_ptr<const LaidOutCode> Code =
			std::make_shared<LaidOutCode>(Core::CodeLayout::Materialize(Core::BrokenIR(Checked.Output)));
			Check(
				Code->GetAnchors().FragmentTabs.size() == Code->GetFragments().size() &&
				Code->GetAnchors().VerbatimBreaks.size() == Code->GetFragments().size(),
				"layout lost a row of deferred anchor metadata"
			);
			size_t Stored = 0;
			uint32_t RowIdx = 0;
			for(const CodeFragment &Row : Code->GetFragments()) {
				const uint32_t Depth = RowIdx <= Count ? RowIdx : (Count << 1) - RowIdx;
				Check(Row.PrefixTabs == Depth && Code->GetAnchors().FragmentTabs[RowIdx] == Depth, "layout changed a row's depth");
				Check(!Code->GetAnchors().VerbatimBreaks[RowIdx++], "generated lines acquired a literal boundary");
				Stored += Row.Text.size();
				Check(Row.Storage == Code->GetFragments().front().Storage, "layout allocated a separate owner per generated line");
				Check(Row.End - Row.Start == Row.PrefixTabs + Row.Text.size(), "deferred indent lost a fragment position");
			}
			Check(Stored == 3 * static_cast<size_t>(Count) + 1, "layout copied generated indentation into text storage");
			Check(!PrevStored || Stored < (PrevStored << 1) + 2, "layout text storage grew faster than linearly");
			PrevStored = Stored;
			// 開きの行・最深の値・逆順の閉じの行に，構造の深さのタブを手で対応付ける
			std::string Expected;
			for(uint32_t Depth = 0; Depth < Count; ++Depth) Expected.append(Depth, '\t').append("f(\n");
			Expected.append(Count, '\t').append("x\n");
			for(uint32_t Depth = Count; Depth--;) Expected.append(Depth, '\t').append(")\n");
			Check(Code->GetCodeByteCount() + 1 == Expected.size(), "the layout end lost the code byte count");
			Check(
				OutputFinalizer::Finalize(*Code, CommentPlacementPlan(*Code), OutputEncoding()) == Expected,
				"deferred indentation changed the serialized output"
			);
		}
	}
	// リテラルのタブは生成したインデントと区別し，逐語の次行へ深さを加えない
	FixtureTree Literal;
	Literal.NormalizedSyntax = Syntax;
	const std::vector<FixtureId> Inner {
		Literal.Leaf("", FixtureKind::HardBreak),
		Literal.Leaf("\tx\n\tz", FixtureKind::Verbatim)
	};
	const std::vector<FixtureId> Parts {
		Literal.Leaf("f(", FixtureKind::Token),
		Literal.Parent(FixtureKind::IndentScope, Inner),
		Literal.Leaf("", FixtureKind::HardBreak),
		Literal.Leaf(")", FixtureKind::Token)
	};
	Literal.Root = Literal.Parent(FixtureKind::Sequence, Parts);
	const std::shared_ptr<const LaidOutCode> Code =
	std::make_shared<LaidOutCode>(Core::CodeLayout::Materialize(Core::LineBreaker(128).Resolve(Literal.Arrange())));
	Check(
		OutputFinalizer::Finalize(*Code, CommentPlacementPlan(*Code), OutputEncoding()) == "f(\n\t\tx\n\tz\n)\n",
		"deferred indentation changed literal tabs or a verbatim continuation"
	);
	// 終了
	return;
}

/**
 * 配置枠毎のシリアライズ長を手記述の長さで照合する関数
 * 固定の入力の解析・投影・構築・配置の費用 Q に対し O(Q)
 * @throws FormatLimitExceeded 投影・構築・配置・合成が上限を超える場合
 * @throws std::runtime_error 配置枠・記法の契約又は合成の長さが一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 指定された言語を呼出先が扱えない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::system_error 呼出先の同期処理がシステムのエラーで失敗した場合
 */
static void VerifyComposedLen() {
	// 配置枠毎のシリアライズ長を手記述の長さで照合
	const std::shared_ptr<const Core::SyntaxModel> Syntax =
	std::make_shared<Core::SyntaxModel>(ProjectSrc(Lang::Get(Lang::Cpp), "int value = 1;\n"));
	Core::FormatIR Built = Core::Canonicalizer::Build(*Syntax);
	const std::shared_ptr<const LaidOutCode> Code =
	std::make_shared<LaidOutCode>(Core::CodeLayout::Materialize(Core::LineBreaker(128).Resolve(std::move(Built))));
	Check(Code->GetFragments().size() == 1 && Code->GetFragments()[0].Text == "int value = 1;", "size fixture changed");
	Core::FormatIR OtherBuilt = Core::Canonicalizer::Build(*Syntax);
	const std::shared_ptr<const LaidOutCode> OtherCode =
	std::make_shared<LaidOutCode>(Core::CodeLayout::Materialize(Core::LineBreaker(128).Resolve(std::move(OtherBuilt))));
	// 別の所有者の計画とコードの出力の拒否
	bool HasRejectedOwner = false;
	try {
		OutputFinalizer::Finalize(*Code, CommentPlacementPlan(*OtherCode), OutputEncoding());
	} catch(const FormatLimitExceeded &E) {
		HasRejectedOwner = E.Kind == FailureReason::FormatterDefect;
	}
	Check(HasRejectedOwner, "finalization accepted a plan from another output");
	for(
		const CommentSlotKind Kind :
		{
			CommentSlotKind::BeforeLine,
			CommentSlotKind::Inline,
			CommentSlotKind::LineEnd,
			CommentSlotKind::OwnLine,
			CommentSlotKind::DocEnd
		}
	) {
		const uint32_t Fragment = Kind == CommentSlotKind::DocEnd ? 1 : 0;
		std::optional<CommentSlotId> Slot;
		if(Kind == CommentSlotKind::Inline) for(uint32_t Offset = 0; Offset < 15 && !Slot; ++Offset) {
			Slot = Code->GetSlots().Find(Kind, Fragment, Offset);
		} else Slot = Code->GetSlots().Find(Kind, Fragment, 0);
		Check(Slot.has_value(), "size fixture lacks a slot");
		std::optional<CommentBlock> Comment = CommentBlock::Make(Syntax->GetRules().Notation, *Code, { "/*a", "b*/" }, *Slot, false);
		Check(Comment.has_value(), "size fixture comment was rejected");
		CommentPlacementPlan Plan(*Code);
		// 所有者と配置枠の不一致の拒否（拒否時はブロックの所有を渡さない）
		Check(
			!CommentPlacementPlan(*OtherCode).IsInsertionSuccessful(*Slot, std::move(*Comment), CommentRecordId()),
			"insertion accepted a foreign owner"
		);
		const std::optional<CommentSlotId> Changed =
		Code->GetSlots().Find(Kind == CommentSlotKind::BeforeLine ? CommentSlotKind::OwnLine : CommentSlotKind::BeforeLine, 0, 0);
		Check(Changed.has_value(), "size fixture lacks a different valid slot");
		Check(!Plan.IsInsertionSuccessful(*Changed, std::move(*Comment), CommentRecordId()), "insertion accepted a different slot");
		const CommentSlotId Foreign = [&] -> CommentSlotId {
			// 配置枠の所有者だけを変えた拒否用の値の構築
			CommentSlotId Value = *Slot;
			Value.Owner = OtherCode->GetIdentity();
			// 他の所有者を持つ配置枠の返戻
			return Value;
		}();
		Check(
			!CommentBlock::Make(Syntax->GetRules().Notation, *Code, { "/* note */" }, Foreign, false),
			"construction accepted a foreign slot"
		);
		Check(Plan.IsInsertionSuccessful(*Slot, std::move(*Comment), CommentRecordId()), "size fixture plan was rejected");
		Check(!Plan.IsInsertionSuccessful(*Slot, std::move(*Comment), CommentRecordId()), "insertion accepted a moved comment block");
		bool HasExtraNewline = false;
		switch(Kind) {
		case CommentSlotKind::BeforeLine:
		case CommentSlotKind::OwnLine:
		case CommentSlotKind::DocEnd:
			HasExtraNewline = true;
			break;
		case CommentSlotKind::Inline:
		case CommentSlotKind::LineEnd:
			break;
		}
		const size_t Expected = HasExtraNewline + 21;
		Check(Code->GetCodeByteCount() + Plan.GetCommentByteCount() == Expected, "byte counts differ from slot serialization");
		Check(
			OutputFinalizer::Finalize(*Code, Plan, OutputEncoding()).size() == Expected + 1,
			"serialized size differs from the byte counts"
		);
	}
	// コメントの前後の空の割当と，末尾だけの割当のシリアライズの照合
	FixtureTree Rows;
	Rows.NormalizedSyntax = Syntax;
	const std::vector<FixtureId> Parts {
		Rows.Leaf("a();", FixtureKind::Token),
		Rows.Leaf("", FixtureKind::HardBreak),
		Rows.Leaf("b();", FixtureKind::Token),
		Rows.Leaf("", FixtureKind::HardBreak),
		Rows.Leaf("c();", FixtureKind::Token)
	};
	Rows.Root = Rows.Parent(FixtureKind::Sequence, Parts);
	const std::shared_ptr<const LaidOutCode> RowsCode =
	std::make_shared<LaidOutCode>(Core::CodeLayout::Materialize(Core::LineBreaker(128).Resolve(Rows.Arrange())));
	for(const CommentSlotKind Kind : { CommentSlotKind::DocEnd, CommentSlotKind::LineEnd }) {
		const std::optional<CommentSlotId> Slot = RowsCode->GetSlots().Find(Kind, Kind == CommentSlotKind::DocEnd ? 3 : 1, 0);
		Check(Slot.has_value(), "a sparse comment fixture lacks a slot");
		std::optional<CommentBlock> Comment = CommentBlock::Make(
			Syntax->GetRules().Notation,
			*RowsCode,
			{ Kind == CommentSlotKind::DocEnd ? "/* note */" : " /* note */" },
			*Slot,
			false
		);
		Check(Comment.has_value(), "a sparse comment fixture was rejected");
		CommentPlacementPlan Plan(*RowsCode);
		Check(Plan.IsInsertionSuccessful(*Slot, std::move(*Comment), CommentRecordId()), "a sparse comment insertion was rejected");
		const std::string_view Expected =
		Kind == CommentSlotKind::DocEnd ? "a();\nb();\nc();\n/* note */\n" : "a();\nb(); /* note */\nc();\n";
		Check(
			RowsCode->GetCodeByteCount() + Plan.GetCommentByteCount() + 1 == Expected.size(),
			"a sparse comment changed the byte counts"
		);
		Check(
			OutputFinalizer::Finalize(*RowsCode, Plan, OutputEncoding()) == Expected,
			"a row without an insertion lost code or a later comment"
		);
	}
	// 記法の成立・終端・ネストとトークン化前のデコード，原文の先頭か否かで読みが変わる行の位置の照合
	struct NotationFixture {
		::Lang::ID Lang;
		CommentSlotKind Kind;
		std::vector<std::string> Lines;
		bool IsAccepted;
		bool IsOutputHead = false;
	};
	const NotationFixture Inputs[] = {
		{ Lang::Cpp, CommentSlotKind::BeforeLine, { "/* note", "tail */ // end" }, true },
		{ Lang::Cpp, CommentSlotKind::BeforeLine, { "/* note", "tail" }, false },
		{ Lang::Cpp, CommentSlotKind::BeforeLine, { "// note\nint extra;" }, false },
		{ Lang::Cpp, CommentSlotKind::BeforeLine, { "\t" }, false },
		{ Lang::Cpp, CommentSlotKind::BeforeLine, { "/* note", "tail */ int extra;" }, false },
		{ Lang::Cpp, CommentSlotKind::BeforeLine, { "/* outer /*", "inner */ tail */" }, false },
		{ Lang::Cpp, CommentSlotKind::BeforeLine, { "// note\\", "// tail" }, false },
		{ Lang::Cpp, CommentSlotKind::Inline, { "// note" }, false },
		{ Lang::Java, CommentSlotKind::BeforeLine, { "\\u002f\\u002a note", "tail \\u002a\\u002f" }, true },
		{ Lang::Java, CommentSlotKind::BeforeLine, { "// note\\u000a int extra;" }, false },
		{ Lang::Kotlin, CommentSlotKind::BeforeLine, { "/* outer /*", "inner */ tail */" }, true },
		{ Lang::Ruby, CommentSlotKind::BeforeLine, { "=begin", "note", "=end" }, true },
		{ Lang::Ruby, CommentSlotKind::BeforeLine, { " =begin", "note", "=end" }, false },
		{ Lang::Ruby, CommentSlotKind::BeforeLine, { "=begin", "note", "=ending" }, false },
		{ Lang::Ruby, CommentSlotKind::LineEnd, { "=begin", "note", "=end" }, false },
		{ Lang::Python, CommentSlotKind::BeforeLine, { "#! /usr/bin/env python3" }, true, true },
		{ Lang::Python, CommentSlotKind::BeforeLine, { "#! /usr/bin/env python3" }, false },
		{ Lang::Python, CommentSlotKind::BeforeLine, { "# note", "#! /usr/bin/env python3" }, false, true },
		{ Lang::Python, CommentSlotKind::BeforeLine, { "# ! note" }, true },
		{ Lang::JavaScript, CommentSlotKind::BeforeLine, { "#! /usr/bin/env node" }, true, true },
		{ Lang::JavaScript, CommentSlotKind::BeforeLine, { "#! /usr/bin/env node" }, false },
		{ Lang::TypeScript, CommentSlotKind::BeforeLine, { "/// <reference path=\"a.ts\" />" }, true }
	};
	for(const NotationFixture &Input : Inputs) {
		std::optional<CommentSlotId> Slot;
		if(Input.Kind == CommentSlotKind::Inline) for(uint32_t Offset = 0; Offset < 15 && !Slot; ++Offset) {
			Slot = Code->GetSlots().Find(Input.Kind, 0, Offset);
		} else Slot = Code->GetSlots().Find(Input.Kind, 0, 0);
		Check(Slot.has_value(), "notation fixture lacks a slot");
		const std::optional<CommentBlock> Comment = CommentBlock::Make(
			GrammarProfile::Resolve(Lang::Get(Input.Lang)).GetRules().Notation,
			*Code,
			Input.Lines,
			*Slot,
			Input.IsOutputHead
		);
		Check(Comment.has_value() == Input.IsAccepted, "comment notation acceptance differs from its lexical contract");
	}
	// 終了
	return;
}

/**
 * 空の出力と末尾データの正確な終端長を照合する関数
 * 固定の入力の解析・投影・構築・配置・合成の費用 Q に対し O(Q)
 * @throws FormatLimitExceeded 投影・構築・配置・合成が上限を超える場合
 * @throws std::runtime_error 空の出力又は末尾データに終端改行を補った場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 指定された言語を呼出先が扱えない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::system_error 呼出先の同期処理がシステムのエラーで失敗した場合
 */
static void VerifyEndingLen() {
	// 空の出力と末尾データの正確な終端長を照合
	// 空の出力と末尾データの終端長の比較条件
	struct Fixture {
		::Lang::ID Lang;
		std::string_view Src;
		size_t Bytes; // 終端の正規化後のバイト数
	};
	constexpr Fixture Inputs[] = { { Lang::Cpp, "", 0 }, { Lang::Ruby, "__END__\nraw", 11 }, { Lang::Ruby, "__END__\nraw\n", 12 } };
	for(const Fixture &Input : Inputs) {
		const std::shared_ptr<const Core::SyntaxModel> Syntax =
		std::make_shared<Core::SyntaxModel>(ProjectSrc(Lang::Get(Input.Lang), std::string(Input.Src)));
		Core::FormatIR Built = Core::Canonicalizer::Build(*Syntax);
		const std::shared_ptr<const LaidOutCode> Code =
		std::make_shared<LaidOutCode>(Core::CodeLayout::Materialize(Core::LineBreaker(128).Resolve(std::move(Built))));
		Check(Code->GetCodeByteCount() == Input.Bytes, "the ending fixture has an incorrect code byte count");
		Check(!Code->GetEnding().DoesEndWithNewline, "an empty or data-only output acquired a generated ending");
		Check(
			OutputFinalizer::Finalize(*Code, CommentPlacementPlan(*Code), OutputEncoding()) == Input.Src,
			"serialization changed the ending contract"
		);
	}
	// 終了
	return;
}

/**
 * 終端込の配置長が出力上限の前後で正しく受理される事の検査関数
 * 参照するテキストの出力バイト数 B と，固定の入力の投影費用 Q に対し O(B + Q)
 * @throws std::runtime_error 上限内の配置を拒み，又は上限超過の配置を受理した場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 指定された言語を呼出先が扱えない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::system_error 呼出先の同期処理がシステムのエラーで失敗した場合
 */
static void VerifyLayoutLimit() {
	// 同じ短いテキストの参照に依る，上限の直前・一致・直後の配置の照合
	const std::shared_ptr<const Core::SyntaxModel> Syntax =
	std::make_shared<Core::SyntaxModel>(ProjectSrc(Lang::Get(Lang::Cpp), ""));
	for(const size_t ByteCount : { MaxInputBytes - 1, MaxInputBytes, MaxInputBytes + 1 }) {
		Core::BrokenIR Fixture;
		Fixture.Texts.assign(1024, 'x');
		for(size_t Remaining = ByteCount; Remaining;) {
			Core::FormatItem Piece;
			Piece.Text.Size = static_cast<uint32_t>(Remaining < Fixture.Texts.size() ? Remaining : Fixture.Texts.size());
			Fixture.Sequence.push_back(&Fixture.Items.emplace_back(Piece));
			Remaining -= Piece.Text.Size;
		}
		bool HasExceededLimit = false;
		try {
			const LaidOutCode Code = Core::CodeLayout::Materialize(std::move(Fixture));
			Check(Code.GetFragments().size() == 1, "the size fixture changed its physical line count");
			Check(Code.GetFragments()[0].Text.size() == ByteCount, "the size fixture lost a shared text occurrence");
			Check(Code.GetEnding().DoesEndWithNewline, "the size fixture lost its required ending");
		} catch(const FormatLimitExceeded &E) {
			Check(
				E.Kind == FailureReason::LimitExceeded && E.Reason == "output exceeds size limit",
				"layout length failed for a reason other than its output limit"
			);
			HasExceededLimit = true;
		}
		Check(HasExceededLimit == ByteCount > MaxInputBytes - 1, "layout did not include its ending in the output limit");
	}
	// 終了
	return;
}

/**
 * 必須境界で隔てた区間毎の採否と測定区間を照合する関数
 * 固定の要素数とテキスト長 N に対し O(N)
 * @throws FormatLimitExceeded 中間表現が不整合の場合
 * @throws std::runtime_error 出力・測定区間又は選択が一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
static void VerifyWidthRegions() {
	// 必須境界で隔てた区間の採否と測定区間を照合
	FixtureTree Fixture;
	const std::vector<FixtureId> Fixed {
		Fixture.Leaf("a", FixtureKind::Token),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		Fixture.Leaf("b", FixtureKind::Token)
	};
	const FixtureId ConditionalOpen =
	Fixture.Parent(FixtureKind::IfBroken, std::vector<FixtureId>{ Fixture.Leaf("(", FixtureKind::Token) });
	Fixture.Items[ConditionalOpen].Group = 1;
	const FixtureId ConditionalClose =
	Fixture.Parent(FixtureKind::IfBroken, std::vector<FixtureId>{ Fixture.Leaf(")", FixtureKind::Token) });
	Fixture.Items[ConditionalClose].Group = 1;
	const std::vector<FixtureId> Var {
		ConditionalOpen,
		Fixture.Leaf("x", FixtureKind::Token),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		Fixture.Leaf("y", FixtureKind::Token),
		ConditionalClose
	};
	const std::string Literal(256, 'q');
	const std::vector<FixtureId> Rows {
		AddGroup(Fixture, 0, Fixed),
		Fixture.Leaf("", FixtureKind::HardBreak),
		AddGroup(Fixture, 1, Var),
		Fixture.Leaf("", FixtureKind::HardBreak),
		Fixture.Leaf(Literal, FixtureKind::Token)
	};
	Fixture.Root = Fixture.Parent(FixtureKind::Sequence, Rows);
	const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(Fixture, 3);
	Check(Render(Checked.Output) == "a b\nx y\n" + Literal, "disjoint width regions changed output");
	// 測るのは２つの区間の `a b` と `x y` だけで，平坦形で出さない括弧と必須境界の後のリテラルは区間に含めない
	Check(
		Checked.Trials == std::vector<std::pair<uint32_t, bool>>{ { 3, true }, { 3, true } },
		"an unused region was measured or a region exceeded its interval"
	);
	Check(Checked.Selections == std::vector<uint8_t>(2, 0), "a region chose a broken form");
	// 終了
	return;
}

/**
 * 共有部分の必須改行の後の行幅を宣言区分へ反映する事の照合関数
 * 固定要素数に対し O(1)
 * @throws std::runtime_error 幅の境界又は共有部分の複写が一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
static void VerifySharedDeclLines() {
	// 共有部分の必須改行の後の行幅を宣言区分へ反映する事の照合
	FixtureTree Fixture;
	const std::vector<FixtureId> Empty;
	const FixtureId Val = Fixture.Parent(FixtureKind::Sequence, Empty);
	std::vector<FixtureId> Parts {
		Fixture.Leaf("x\nlong", FixtureKind::Verbatim),
		Core::NoItem,
		Fixture.Leaf(";", FixtureKind::Token),
		Fixture.Leaf(", ", FixtureKind::Token),
		Fixture.Leaf("", FixtureKind::HardBreak)
	};
	std::vector<FixtureId> Names;
	for(const std::string_view Name : { "a", "b" }) {
		const FixtureId NamePart = Fixture.Leaf(Name, FixtureKind::Token);
		Names.push_back(NamePart);
		Parts.push_back(Fixture.Parent(FixtureKind::Sequence, std::vector<FixtureId>{ NamePart, Val }));
	}
	Fixture.Root = Fixture.Parent(FixtureKind::DeclarationSplit, Parts);
	Fixture.Items[Fixture.Root].Node = GetFixtureSyntax().Names[0];
	// 宣言の形の不変条件を列へ並べる時に検査する事の照合
	for(size_t Invalid = 0; Invalid < 4; ++Invalid) {
		FixtureTree Broken = Fixture;
		if(!Invalid) Broken.Items[Broken.Root].Node = Core::NoNode;
		else if(Invalid == 1) Broken.Items[Broken.Root].Children.Size = 5; // 共有部分だけで宣言子が無い場合
		else Broken.Items[Parts[Invalid + 3]].Children.Size = 1; // 第１又は第２の宣言子の組が不完全な場合
		bool IsRejected = false;
		try {
			Broken.Arrange();
		} catch(const FormatLimitExceeded &E) {
			IsRejected = E.Kind == FailureReason::FormatterDefect && E.Reason == "the format IR has an invalid declaration split";
		}
		Check(IsRejected, "an invalid declaration bypassed its IR invariant checks");
	}
	for(const size_t Width : std::initializer_list<size_t>{ 7, 9, 0 }) {
		const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(Fixture, Width);
		const bool IsSplit = Width == 7;
		Check(
			Render(Checked.Output) == (IsSplit ? "x\nlonga;\nx\nlongb;" : "x\nlonga, b;"),
			"a shared mandatory line was measured as only its first line"
		);
		Check(
			IsSplit ? Checked.Output.DeclRows.Rows.size() == 2 : Checked.Output.DeclRows.Rows.empty(),
			"a shared mandatory line chose the wrong declaration partition"
		);
	}
	// 終了
	return;
}

/**
 * 共有部分の分割グループを宣言毎に別に選ぶ事の照合関数
 * 固定要素数に対し O(1)
 * @throws std::runtime_error 再び出したグループ・区分又は出力が一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
static void VerifyCopiedDeclGroups() {
	// 共有部分の分割グループを宣言毎に別に選ぶ事の照合
	for(const bool HasNestedDecl : { false, true }) {
		FixtureTree Fixture;
		const std::vector<FixtureId> HeadParts {
			Fixture.Leaf("x", FixtureKind::Token),
			Fixture.Leaf(" ", FixtureKind::SoftBreak),
			Fixture.Leaf("long", FixtureKind::Token)
		};
		FixtureId Head = AddGroup(Fixture, 0, HeadParts);
		if(HasNestedDecl) {
			// 共有部分に在る未分割の宣言も，再び出す区分のグループの番号を使う
			const std::vector<FixtureId> Empty;
			const FixtureId EmptyPart = Fixture.Parent(FixtureKind::Sequence, Empty);
			const FixtureId Declarator = Fixture.Parent(FixtureKind::Sequence, std::vector<FixtureId>{ Head, EmptyPart });
			Head = Fixture.Parent(
				FixtureKind::DeclarationSplit,
				std::vector<FixtureId>{ EmptyPart, EmptyPart, EmptyPart, EmptyPart, EmptyPart, Declarator }
			);
			Fixture.Items[Head].Node = GetFixtureSyntax().Names[1];
		}
		std::vector<FixtureId> Parts {
			Head,
			Core::NoItem,
			Fixture.Leaf(";", FixtureKind::Token),
			Fixture.Leaf(", ", FixtureKind::Token),
			Fixture.Leaf("", FixtureKind::HardBreak)
		};
		for(const std::string_view Name : { "a", "b" }) {
			Parts.push_back(
				Fixture.Parent(FixtureKind::Sequence, std::vector<FixtureId>{ Fixture.Leaf(Name, FixtureKind::Token), Core::NoItem })
			);
		}
		Fixture.Root = Fixture.Parent(FixtureKind::DeclarationSplit, Parts);
		Fixture.Items[Fixture.Root].Node = GetFixtureSyntax().Names[0];
		const Core::LineBreakerMeasurement::Result Split = Core::LineBreakerMeasurement::Run(Fixture, 7);
		Check(Render(Split.Output) == "x\nlonga;\nx\nlongb;", "repeated declaration groups lost their independent choices");
		const Core::LineBreakerMeasurement::Result Unlimited = Core::LineBreakerMeasurement::Run(Fixture, 0);
		Check(
			Render(Unlimited.Output) == "x longa, b;" && Unlimited.Output.Order.empty(),
			"an unchanged declaration repeated its shared group"
		);
	}
	// 終了
	return;
}

/**
 * 相互依存する単位の共有部分だけを複写する宣言の照合関数
 * 固定要素数に対し O(1)
 * @throws std::runtime_error 外部の採否又は出力が一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
static void VerifyPartialDeclUnit() {
	// 相互依存する単位の共有部分だけを複写する宣言の照合
	FixtureTree Fixture;
	const std::vector<FixtureId> HeadParts {
		AddConditional(Fixture, 0, "("),
		Fixture.Leaf("x", FixtureKind::Token),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		Fixture.Leaf("long", FixtureKind::Token),
		AddConditional(Fixture, 0, ")")
	};
	const FixtureId Head = AddGroup(Fixture, 1, HeadParts);
	Fixture.Items[Head].Node = GetFixtureSyntax().Names[0];
	Fixture.Items[Head].Operation = Core::FormOperation::BraceBody;
	std::vector<FixtureId> Parts {
		Head,
		Core::NoItem,
		Fixture.Leaf(";", FixtureKind::Token),
		Fixture.Leaf(", ", FixtureKind::Token),
		Fixture.Leaf("", FixtureKind::HardBreak)
	};
	for(const std::string_view Name : { "a", "b" }) {
		Parts.push_back(
			Fixture.Parent(FixtureKind::Sequence, std::vector<FixtureId>{ Fixture.Leaf(Name, FixtureKind::Token), Core::NoItem })
		);
	}
	const FixtureId Decl = Fixture.Parent(FixtureKind::DeclarationSplit, Parts);
	Fixture.Items[Decl].Node = GetFixtureSyntax().Names[1];
	const std::vector<FixtureId> RootParts {
		Decl,
		Fixture.Leaf("", FixtureKind::SoftBreak),
		Fixture.Leaf("!", FixtureKind::Token)
	};
	Fixture.Root = AddGroup(Fixture, 0, RootParts);
	const Core::LineBreakerMeasurement::Result Split = Core::LineBreakerMeasurement::Run(Fixture, 7);
	Check(Render(Split.Output) == "x\nlonga;\nx\nlongb;!", "a partial unit copy lost the external condition");
	// 終了
	return;
}

/**
 * 見出の順位へ早まる本体と其の子及び外側の確定順の照合関数
 * 固定要素数に対し O(1)
 * @throws std::runtime_error 手記述の出力が一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
static void VerifyBraceDescendant() {
	// 見出と本体の間へ位置する呼出のグループの構築
	FixtureTree Fixture;
	const std::vector<FixtureId> HeaderParts {
		Fixture.Leaf("if(", FixtureKind::Token),
		Fixture.Leaf("", FixtureKind::SoftBreak),
		Fixture.Leaf("c)", FixtureKind::Token)
	};
	const std::vector<FixtureId> CallParts {
		Fixture.Leaf("f(", FixtureKind::Token),
		Fixture.Leaf("", FixtureKind::SoftBreak),
		Fixture.Leaf("a", FixtureKind::Token),
		Fixture.Leaf("", FixtureKind::SoftBreak),
		Fixture.Leaf(");", FixtureKind::Token)
	};
	const std::vector<FixtureId> BodyParts {
		AddConditional(Fixture, 1, "{"),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		AddGroup(Fixture, 2, CallParts),
		Fixture.Leaf("", FixtureKind::SoftBreak),
		AddConditional(Fixture, 1, "}")
	};
	const FixtureId Body = AddGroup(Fixture, 1, BodyParts);
	Fixture.Items[Body].Node = GetFixtureSyntax().Names[0];
	Fixture.Items[Body].Operation = Core::FormOperation::BraceBody;
	Fixture.EditDetail(Body).BodyParent = GetFixtureSyntax().Control;
	const FixtureId Control =
	Fixture.Parent(FixtureKind::AnchorMark, std::vector<FixtureId>{ AddGroup(Fixture, 0, HeaderParts), Body });
	Fixture.Items[Control].Node = GetFixtureSyntax().Control;
	Fixture.Root = AddGroup(Fixture, 3, std::vector<FixtureId>{ Control });
	// 順位を早めた本体の待機と，外側の通常の親への待機の引継の照合
	for(const size_t Width : std::initializer_list<size_t>{ 0, 6, 9, 11, 128 }) {
		const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(Fixture, Width);
		Check(
			Render(Checked.Output) == (Width && Width < 11 ? "if(c){\nf(a);\n}" : "if(c) f(a);"),
			"a brace unit evaluated its body before the ordinary child"
		);
	}
	// 終了
	return;
}

/**
 * 継続括弧・メンバー・コンテナーの候補順位の照合関数
 * 固定要素数に対し O(1)
 * @throws std::runtime_error 決定単位又はテキストが一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 入力の言語を呼出先が扱えない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::system_error 呼出先の同期処理がシステムのエラーで失敗した場合
 */
static void VerifyContinuationUnits() {
	// 接頭部を含む平坦形と逐語の末尾行の照合
	const Core::FormatIR Assignment = MakeContinuationFixture(false);
	for(const size_t Width : std::initializer_list<size_t>{ 22, 23, 24, 0 }) {
		const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(Assignment, Width);
		Check(
			Render(Checked.Output) == (Width == 22 ? "body: str = (\naaaa + bbbb\n)" : "body: str = aaaa + bbbb"),
			"continuation omitted its prefix from the flat width"
		);
	}
	// 未確定の % 後の境界を残して６文字の組を確定し，其の後に１３２文字の接続を測る
	const Core::FormatIR Verbatim = MakeContinuationFixture(true);
	for(const size_t Width : std::initializer_list<size_t>{ 128, 131, 132, 133, 0 }) {
		const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(Verbatim, Width);
		const std::string Expected = Width && Width < 132 ?
		"x = (\n\"\"\"\n" + std::string(120, 'x') + "\"\"\" %\n(a, b)\n)" :
		"x = \"\"\"\n" + std::string(120, 'x') + "\"\"\" % (a, b)";
		Check(Render(Checked.Output) == Expected, "verbatim tail selected the wrong percent or tuple boundary");
	}
	// 受手・コンテナー・継続括弧の順位と，内包表記の既存の継続範囲の照合
	struct PythonFixture {
		std::string Src;
		std::string Expected;
		size_t Width; // 行分割の上限幅（０は無制限）
	};
	for(
		const PythonFixture &Test :
		{
			PythonFixture{ "item2: typing.Receiver[int, str]\n", "item2: (\n\ttyping.Receiver[\n\t\tint,\n\t\tstr\n\t]\n)\n", 20 },
			PythonFixture{
				"result = registry.lookup(configuration_table[compute_primary_index(c, \"alpha_component\"), "
				"compute_secondary_index(c, \"beta_component\")])\n",
				"result = registry.lookup(\n\tconfiguration_table[compute_primary_index(c, \"alpha_component\"), "
				"compute_secondary_index(c, \"beta_component\")]\n)\n",
				128
			},
			PythonFixture{
				"cases = ((\"swift\", \"let v = a\" + \"\".join(\" ?? b%d * c%d << d%d\" % (index, index, index) "
				"for index in range(3000)) + \"\\n\"), (\"swift\", \"let v = a\" + \"\".join(\" ?? b%d * c%d << d%d\" % "
				"(index, index, index) for index in range(3000)) + \"\\nxxxxxxxxxxxxxxx\"))\n",
				"cases = (\n\t(\"swift\", \"let v = a\" + \"\".join(\" ?? b%d * c%d << d%d\" % (index, index, index) "
				"for index in range(3000)) + \"\\n\"),\n\t(\"swift\", \"let v = a\" + \"\".join(\" ?? b%d * c%d << d%d\" % "
				"(index, index, index) for index in range(3000)) + \"\\nxxxxxxxxxxxxxxx\")\n)\n",
				128
			},
			PythonFixture{ "value = aaaaaaaaaaaaaaaa.bbbbbbbbbbbbbbbb\n", "value = (\n\taaaaaaaaaaaaaaaa\n\t.bbbbbbbbbbbbbbbb\n)\n", 20 },
			PythonFixture{ "value = aaaaaaaaaaaaaaaa.bbbbbbbbbbbbbbbb\n", "value = aaaaaaaaaaaaaaaa.bbbbbbbbbbbbbbbb\n", 0 },
			PythonFixture{ "value = alpha.beta.beta.beta.beta.beta.beta\n", "value = alpha.beta.beta.beta.beta.beta.beta\n", 128 },
			PythonFixture{
				"value = alpha[beta][beta][beta][beta][beta][beta]\n",
				"value = alpha[beta][beta][beta][beta][beta][beta]\n",
				128
			},
			PythonFixture{ "value = alpha.beta().beta().beta().beta().beta()\n", "value = alpha.beta().beta().beta().beta().beta()\n", 128 }
		}
	) {
		Core::SyntaxModel Syntax = ProjectPython(Test.Src);
		Core::SyntaxNormalizer().Normalize(Syntax);
		const std::shared_ptr<const Core::SyntaxModel> Normalized = std::make_shared<Core::SyntaxModel>(std::move(Syntax));
		const Core::LineBreakerMeasurement::Result Result =
		Core::LineBreakerMeasurement::Run(Core::Canonicalizer::Build(*Normalized), Test.Width);
		const std::shared_ptr<const LaidOutCode> Code =
		std::make_shared<LaidOutCode>(Core::CodeLayout::Materialize(Core::BrokenIR(Result.Output)));
		Check(
			OutputFinalizer::Finalize(*Code, CommentPlacementPlan(*Code), OutputEncoding()) == Test.Expected,
			"Python continuation candidate order differs"
		);
	}
	// 終了
	return;
}

/**
 * 本体と見出の決定単位を３つの合法形で照合する関数
 * 固定要素数に対し O(1)
 * @param MaxChars 幅の上限
 * @param Expected 合法形の優先順位から導いたテキスト
 * @param Trials 成立する形迄に優先順位の順で測る合法形の数
 * @throws FormatLimitExceeded 中間表現が不整合の場合
 * @throws std::runtime_error テキスト又は測った合法形の数が一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
static void VerifyBraceUnit(const size_t MaxChars, const std::string_view Expected, const size_t Trials) {
	// 本体と見出の決定単位を３つの合法形で照合
	FixtureTree Fixture;
	const std::vector<FixtureId> HeaderParts {
		Fixture.Leaf("if(", FixtureKind::Token),
		Fixture.Leaf("", FixtureKind::SoftBreak),
		Fixture.Leaf("c)", FixtureKind::Token)
	};
	const FixtureId Header = AddGroup(Fixture, 0, HeaderParts);
	const std::vector<FixtureId> BodyParts {
		AddConditional(Fixture, 1, "{"),
		Fixture.Leaf("", FixtureKind::SoftBreak),
		Fixture.Leaf("b;", FixtureKind::Token),
		Fixture.Leaf("", FixtureKind::SoftBreak),
		AddConditional(Fixture, 1, "}")
	};
	const FixtureId Body = AddGroup(Fixture, 1, BodyParts);
	Fixture.Items[Body].Node = GetFixtureSyntax().Names[0];
	Fixture.Items[Body].Operation = Core::FormOperation::BraceBody;
	Fixture.EditDetail(Body).BodyParent = GetFixtureSyntax().Control;
	Fixture.Root = Fixture.Parent(FixtureKind::AnchorMark, std::vector<FixtureId>{ Header, Body });
	Fixture.Items[Fixture.Root].Node = GetFixtureSyntax().Control;
	const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(Fixture, MaxChars);
	Check(Render(Checked.Output) == Expected, "brace unit chose the wrong legal form");
	Check(Checked.Trials.size() == Trials, "brace unit evaluated a lower priority legal form");
	// 終了
	return;
}

/**
 * 必須改行で隔てた独立したグループの測定区間と選択を，手記述の期待で照合する関数
 * 固定グループ数 N に対し O(N)
 * @param Count 独立したグループの数
 * @param MaxChars 幅（３は採用，２は棄却，０は無制限）
 * @throws FormatLimitExceeded 中間表現が不整合の場合
 * @throws std::runtime_error 測定区間又は選択状態が一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
static void VerifyFixedGroups(const size_t Count, const size_t MaxChars) {
	// 各グループは３テキスト断片と１境界，グループの間は必須改行
	FixtureTree Fixture;
	std::vector<FixtureId> Rows;
	for(uint32_t Group = 0; Group < Count; ++Group) {
		if(Group) Rows.push_back(Fixture.Leaf("", FixtureKind::HardBreak));
		const std::vector<FixtureId> Pieces {
			Fixture.Leaf("a", FixtureKind::Token),
			Fixture.Leaf(" ", FixtureKind::SoftBreak),
			Fixture.Leaf("b", FixtureKind::Token)
		};
		Rows.push_back(AddGroup(Fixture, Group, Pieces));
	}
	Fixture.Root = Fixture.Parent(FixtureKind::Sequence, Rows);
	const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(Fixture, MaxChars);
	// 幅０では測らず，其の他は各グループの `a b` の３文字を１度だけ測る
	Check(
		Checked.Trials == std::vector<std::pair<uint32_t, bool>>(MaxChars ? Count : 0, { 3, MaxChars > 2 }),
		"a fixed group measured a different interval or was measured more than once"
	);
	Check(Checked.Selections.size() == Count, "a fixed group lost its selection");
	for(const uint8_t IsBroken : Checked.Selections) {
		Check(static_cast<bool>(IsBroken) == (MaxChars == 2), "fixed width boundary differs");
	}
	// 終了
	return;
}

/**
 * 同じテキストを持つ葉の共有と，必須境界で棄却するグループの照合関数
 * 葉の参照数 N と期待・出力の総バイト数 B に対し平均 O(N + B)
 * @throws std::runtime_error テキスト・選択状態又は測定区間が一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws std::invalid_argument 呼出先が対象の言語又は引数の組合せを扱えない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::system_error 呼出先の同期処理がシステムのエラーで失敗した場合
 */
static void VerifyLexemeSharing() {
	// 同じテキストを持つ葉の共有と，必須境界で棄却するグループの照合
	FixtureTree Shared;
	const FixtureId Token = Shared.Leaf("ab", FixtureKind::Token);
	const FixtureId Separator = Shared.Leaf(" ", FixtureKind::SoftBreak);
	const FixtureId Prefix = Shared.LeafRange({ Shared.Items[Token].Text.Begin, 1 }, FixtureKind::Token);
	Shared.Root = AddGroup(Shared, 0, { Token, Separator, Prefix, Separator, Token });
	const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(Shared, 7);
	Check(Render(Checked.Output) == "ab a ab", "shared lexemes changed their output");
	Check(Checked.Trials == std::vector<std::pair<uint32_t, bool>>{ { 7, true } }, "a shared lexeme changed its measured width");
	FixtureTree Mandatory;
	const std::vector<FixtureId> MandatoryParts {
		Mandatory.Leaf("a", FixtureKind::Token),
		Mandatory.Leaf(" ", FixtureKind::SoftBreak),
		Mandatory.Leaf("", FixtureKind::HardBreak),
		Mandatory.Leaf("b", FixtureKind::Token),
		Mandatory.Leaf(" ", FixtureKind::SoftBreak),
		Mandatory.Leaf("c", FixtureKind::Token)
	};
	Mandatory.Root = AddGroup(Mandatory, 0, MandatoryParts);
	const Core::LineBreakerMeasurement::Result Rejected = Core::LineBreakerMeasurement::Run(Mandatory, 8);
	Check(Rejected.Selections.at(0), "mandatory boundary was removed");
	Check(
		Rejected.Trials == std::vector<std::pair<uint32_t, bool>>{ { Core::NoItem, false } },
		"mandatory rejection measured the contexts of a split interval"
	);
	// 長い文字列を同じ幅要約で読む多参照の検査（行分割仕様 2.2，幅０では 2.3 に従い測らない）
	const std::string Text = "\"" + std::string(256, 'x') + "\"";
	for(const size_t MaxChars : { size_t(0), size_t(128) }) for(uint32_t Count = 256; Count < 4096; Count <<= 1) {
		FixtureTree Repeated;
		const FixtureId Literal = Repeated.Leaf(Text, FixtureKind::Token);
		const FixtureId Separator = Repeated.Leaf(" ", FixtureKind::SoftBreak);
		std::vector<FixtureId> Refs;
		std::string Expected;
		for(uint32_t Idx = 0; Idx < Count; ++Idx) {
			if(Idx) {
				Refs.push_back(Separator);
				Expected.push_back(MaxChars ? '\n' : ' ');
			}
			Refs.push_back(Literal);
			Expected += Text;
		}
		Repeated.Root = AddGroup(Repeated, 0, Refs);
		const Core::LineBreakerMeasurement::Result Expanded = Core::LineBreakerMeasurement::Run(std::move(Repeated), MaxChars);
		Check(Render(Expanded.Output) == Expected, "shared long literals changed their text or boundaries");
		Check(static_cast<bool>(Expanded.Selections.at(0)) == static_cast<bool>(MaxChars), "literal group chose the wrong form");
	}
	// 連続範囲・省いた本文・同じ範囲の再使用を倍増し，本文と行境界を手期待で照合する
	const std::shared_ptr<const Core::SyntaxModel> TextSyntax =
	std::make_shared<const Core::SyntaxModel>(ProjectSrc(Lang::Get(Lang::JSON), "0"));
	for(const unsigned TextMode : { 0U, 1U, 2U }) for(const size_t PartCount : { 16U, 32U, 64U }) {
		Core::BrokenIR TextIR;
		std::string TextExpected;
		if(TextMode == 2) TextIR.Texts = "ab";
		for(size_t Part = 0; Part < PartCount; ++Part) {
			const uint32_t Offset = TextMode == 2 ? 0 : static_cast<uint32_t>(TextIR.Texts.size());
			if(TextMode != 2) TextIR.Texts += TextMode == 1 ? "a#b" : "ab";
			const Core::FormatItem LeftPiece { .Text = { Offset, 1 } }, RightPiece { .Text = { Offset + (TextMode == 1 ? 2U : 1U), 1 } };
			const Core::FormatItem LineEnd { .Kind = Core::FormatItemKind::HardBreak };
			for(const Core::FormatItem &Piece : { LeftPiece, RightPiece, LineEnd }) {
				TextIR.Sequence.push_back(&TextIR.Items.emplace_back(Piece));
			}
			TextExpected += "ab\n";
		}
		const std::shared_ptr<const LaidOutCode> TextCode =
		std::make_shared<const LaidOutCode>(Core::CodeLayout::Materialize(std::move(TextIR)));
		Check(
			OutputFinalizer::Finalize(*TextCode, CommentPlacementPlan(*TextCode), OutputEncoding()) == TextExpected,
			"layout range composition changed text or line boundaries"
		);
	}
	// 終了
	return;
}

/**
 * 条件付断片の棄却試行がインデックスを変更しない事の照合関数
 * 固定要素数に対し O(1)
 * @throws std::runtime_error テキスト又は測定区間が一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
static void VerifyTrials() {
	// 空の条件付トークンを持つグループの上限の直後と一致での１度の測定の照合
	FixtureTree Fixture;
	const std::vector<FixtureId> Pieces {
		Fixture.Leaf("a", FixtureKind::Token),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		Fixture.Leaf("b", FixtureKind::Token),
		AddConditional(Fixture, 0, "")
	};
	Fixture.Root = AddGroup(Fixture, 0, Pieces);
	const Core::LineBreakerMeasurement::Result Rejected = Core::LineBreakerMeasurement::Run(Fixture, 2);
	Check(Render(Rejected.Output) == "a\nb", "rejected trial chose a flat form");
	Check(
		Rejected.Trials == std::vector<std::pair<uint32_t, bool>>{ { 3, false } },
		"a rejected trial measured the wrong interval"
	);
	const Core::LineBreakerMeasurement::Result Accepted = Core::LineBreakerMeasurement::Run(Fixture, 3);
	Check(Render(Accepted.Output) == "a b", "accepted trial chose a broken form");
	Check(Accepted.Trials == std::vector<std::pair<uint32_t, bool>>{ { 3, true } }, "an accepted trial was remeasured");
	// 終了
	return;
}

/**
 * 生成形式の直接依存を持つ決定単位の選択の照合関数
 * 固定要素数に対し O(1)
 * @throws std::runtime_error テキスト又は測定区間が一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
static void VerifyDependencies() {
	// 生成形式の直接依存を持つ決定単位の選択の照合
	FixtureTree Fixture;
	const std::vector<FixtureId> Left {
		Fixture.Leaf("a", FixtureKind::Token),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		Fixture.Leaf("b", FixtureKind::Token)
	};
	const FixtureId First = AddGroup(Fixture, 0, Left);
	const std::vector<FixtureId> Right {
		Fixture.Leaf("c", FixtureKind::Token),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		Fixture.Leaf("d", FixtureKind::Token),
		AddConditional(Fixture, 1, "!")
	};
	Fixture.Root = Fixture.Parent(FixtureKind::Sequence, std::vector<FixtureId>{ First, AddGroup(Fixture, 1, Right) });
	const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(Fixture, 4);
	Check(Render(Checked.Output) == "a bc\nd!", "dependency order differs");
	Check(
		Checked.Trials == std::vector<std::pair<uint32_t, bool>>{ { 4, true }, { 6, false } },
		"the right group did not read the decided left group"
	);
	// 終了
	return;
}

/**
 * 条件付の依存が無い親子グループの直接評価の照合関数
 * 固定要素数に対し O(1)
 * @throws std::runtime_error 選択又はテキストが一致しない場合
 * @throws std::bad_alloc 入力又は中間表現のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
static void VerifyIndependentParent() {
	// 条件付の依存が無い親子グループの直接評価の照合
	FixtureTree Fixture;
	const std::vector<FixtureId> InnerParts {
		Fixture.Leaf("a", FixtureKind::Token),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		Fixture.Leaf("b", FixtureKind::Token)
	};
	const std::vector<FixtureId> OuterParts {
		Fixture.Leaf("p", FixtureKind::Token),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		AddGroup(Fixture, 0, InnerParts),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		Fixture.Leaf("q", FixtureKind::Token)
	};
	Fixture.Root = AddGroup(Fixture, 1, OuterParts);
	const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(Fixture, 0);
	Check(Render(Checked.Output) == "p a b q", "independent nesting changed the ordinary flat form");
	// 終了
	return;
}

/**
 * 後続グループへ依存する子と其の親の確定順を照合する関数
 * 固定要素数に対し O(1)
 * @throws std::runtime_error 直接依存又は手記述の出力が一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
static void VerifyDelayedParent() {
	// 後続グループへ依存する子と其の親の確定順を照合
	FixtureTree Fixture;
	const std::vector<FixtureId> ChildParts {
		Fixture.Leaf("aaaa", FixtureKind::Token),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		Fixture.Leaf("b", FixtureKind::Token)
	};
	const FixtureId Child = AddGroup(Fixture, 0, ChildParts);
	const std::vector<FixtureId> ParentParts {
		Fixture.Leaf("P", FixtureKind::Token),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		Child
	};
	const FixtureId Parent = AddGroup(Fixture, 1, ParentParts);
	const std::vector<FixtureId> ProviderParts {
		Fixture.Leaf("c", FixtureKind::Token),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		Fixture.Leaf("d", FixtureKind::Token)
	};
	const FixtureId Provider = AddGroup(Fixture, 2, ProviderParts);
	Fixture.Root =
	Fixture.Parent(FixtureKind::Sequence, std::vector<FixtureId>{ Parent, AddConditional(Fixture, 2, "!"), Provider });
	const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(Fixture, 5);
	Check(Render(Checked.Output) == "P\naaaa\nbc d", "a parent was evaluated before its delayed child");
	// 終了
	return;
}

/**
 * 祖先の条件付断片と子の間の親子依存を同じ単位へ束ねる事の照合関数
 * 固定要素数に対し O(1)
 * @throws std::runtime_error 中間の所属又は出力が一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
static void VerifyAncestorDependencyPath() {
	// 祖先の条件付断片と子の間の親子依存を同じ単位へ束ねる事の照合
	FixtureTree Fixture;
	const std::vector<FixtureId> InnerParts {
		Fixture.Leaf("a", FixtureKind::Token),
		Fixture.Leaf(" ", FixtureKind::SoftBreak),
		Fixture.Leaf("b", FixtureKind::Token)
	};
	const FixtureId Inner = AddGroup(Fixture, 0, InnerParts);
	const FixtureId Middle = AddGroup(Fixture, 1, { Fixture.Leaf("", FixtureKind::SoftBreak), Inner });
	const std::vector<FixtureId> OuterParts {
		Fixture.Leaf("", FixtureKind::SoftBreak),
		Middle,
		AddConditional(Fixture, 2, "!"),
		Fixture.Leaf("", FixtureKind::SoftBreak)
	};
	Fixture.Root = AddGroup(Fixture, 2, OuterParts);
	for(const size_t MaxChars : std::initializer_list<size_t>{ 0, 3 }) {
		const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(Fixture, MaxChars);
		Check(Render(Checked.Output) == "a b", "an ancestor unit changed its flat form");
	}
	// 終了
	return;
}

/**
 * TypeScript の入力を整形し，製品の行分割の測定と配置した出力を得る関数
 * 入力の解析・投影・正規化・構築・行分割・配置の費用 Q に対し O(Q)
 * @param Src 入力
 * @param MaxChars 行幅
 * @param Text 配置した出力の格納先
 * @return 製品の評価結果と観測
 * @throws FormatLimitExceeded 投影・構築・配置が上限を超える場合
 * @throws std::runtime_error 入力が受理されない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 指定された言語を呼出先が扱えない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::system_error 呼出先の同期処理がシステムのエラーで失敗した場合
 */
static Core::LineBreakerMeasurement::Result RunTypeScript(const std::string &Src, const size_t MaxChars, std::string &Text) {
	// 正規の入力経路の構文の正規化と中間表現の構築
	Core::SyntaxModel Projected = ProjectSrc(Lang::Get(Lang::TypeScript), Src);
	Core::SyntaxNormalizer().Normalize(Projected);
	const std::shared_ptr<const Core::SyntaxModel> Normalized = std::make_shared<Core::SyntaxModel>(std::move(Projected));
	Core::LineBreakerMeasurement::Result Checked =
	Core::LineBreakerMeasurement::Run(Core::Canonicalizer::Build(*Normalized), MaxChars);
	const std::shared_ptr<const LaidOutCode> Code =
	std::make_shared<LaidOutCode>(Core::CodeLayout::Materialize(Core::BrokenIR(Checked.Output)));
	Text = OutputFinalizer::Finalize(*Code, CommentPlacementPlan(*Code), OutputEncoding());
	// 評価結果の返戻
	return Checked;
}

/**
 * 行分割仕様第４章の評価例の区間の文字数・採否・出力を照合する関数（行分割仕様 5.1）
 * 各グループの測定区間の文字数と採否を評価順に記録し，条文の表の値と一致する事を確かめる
 * 上限の直前・一致・直後と幅０の選択も同じ例で確かめる
 * 例の解析・投影・正規化・構築・行分割・配置の費用 Q に対し O(Q)
 * @throws FormatLimitExceeded 投影・構築・配置が上限を超える場合
 * @throws std::runtime_error 区間の文字数・採否・出力が条文の表と一致しない場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 指定された言語を呼出先が扱えない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::system_error 呼出先の同期処理がシステムのエラーで失敗した場合
 */
static void VerifyEvaluationExamples() {
	// 行分割仕様 4.2 の呼出と後置連鎖（⑥と⑮だけを残す）
	using Trial = std::pair<uint32_t, bool>; // 測定区間の文字数と収まったか
	const std::string Chain =
	"const polygon = isoLines(new QuadTree(mask), [1], { linearRing: true, noFrame: true })[0].reduce((max, arr) => arr.length > max.length ? arr : max, []);\n";
	std::string Text;
	const Core::LineBreakerMeasurement::Result ChainResult = RunTypeScript(Chain, 64, Text);
	const std::vector<Trial> ChainTrials {
		{ 19, true },
		{ 4, true },
		{ 17, true },
		{ 13, true },
		{ 35, true },
		{ 71, false },
		{ 4, true },
		{ 12, true },
		{ 13, true },
		{ 12, true },
		{ 12, true },
		{ 25, true },
		{ 36, true },
		{ 50, true },
		{ 67, false },
		{ 25, true }
	};
	Check(ChainResult.Trials == ChainTrials, "the call chain example measured a different interval or choice");
	Check(
		Text == "const polygon = isoLines(\n\tnew QuadTree(mask),\n\t[1],\n\t{ linearRing: true, noFrame: true }\n)[0].reduce(\n"
		"\t(max, arr) => arr.length > max.length ? arr : max,\n\t[]\n);\n",
		"the call chain example changed its output"
	);
	// ⑥の７１文字は上限と一致すれば折らず，直前では折る
	for(const size_t Width : { 70U, 71U, 72U }) {
		const Core::LineBreakerMeasurement::Result Edge = RunTypeScript(Chain, Width, Text);
		Check(Edge.Trials.size() > 5 && Edge.Trials[5] == Trial(71, Width > 70), "the call chain example missed the exact limit");
	}
	// 幅０では文字数を数えず，必須境界の無いグループを全て平坦にする
	const Core::LineBreakerMeasurement::Result Unlimited = RunTypeScript(Chain, 0, Text);
	Check(Unlimited.Trials.empty(), "zero width measured the call chain example");
	Check(Text == Chain, "zero width broke the call chain example");
	// 行分割仕様 4.3 のネストの式（㉞は区間が分かれ，㊲は代入の後も残す）
	const std::string Nested =
	"const isCollinear = (a: number, b: number, c: number): boolean => Math.abs((polygon[b][0] - polygon[a][0]) * "
	"(polygon[c][1] - polygon[a][1]) - (polygon[b][1] - polygon[a][1]) * (polygon[c][0] - polygon[a][0])) < tolerance;\n";
	const Core::LineBreakerMeasurement::Result NestedResult = RunTypeScript(Nested, 64, Text);
	// 仮引数と戻値型の型注釈の `:` の後と，仮引数の並びの開き・区切・閉じを候補とし，①〜⑤の区間を測る
	const std::vector<Trial> NestedTrials {
		{ 10, true },
		{ 10, true },
		{ 9, true },
		{ 34, true },
		{ 45, true },
		{ 9, true },
		{ 11, true },
		{ 15, true },
		{ 11, true },
		{ 13, true },
		{ 29, true },
		{ 33, true },
		{ 11, true },
		{ 15, true },
		{ 11, true },
		{ 13, true },
		{ 29, true },
		{ 33, true },
		{ 67, false },
		{ 11, true },
		{ 15, true },
		{ 11, true },
		{ 13, true },
		{ 29, true },
		{ 33, true },
		{ 11, true },
		{ 15, true },
		{ 11, true },
		{ 13, true },
		{ 29, true },
		{ 31, true },
		{ 65, false },
		{ 67, false },
		{ Core::NoItem, false },
		{ 14, true },
		{ 55, true },
		{ 75, false }
	};
	Check(NestedResult.Trials == NestedTrials, "the nested expression example measured a different interval or choice");
	Check(
		Text == "const isCollinear =\n(a: number, b: number, c: number): boolean => Math.abs(\n\t(polygon[b][0] - polygon[a][0]) *\n"
		"\t(polygon[c][1] - polygon[a][1]) -\n\t(polygon[b][1] - polygon[a][1]) *\n\t(polygon[c][0] - polygon[a][0])\n) < tolerance;\n",
		"the nested expression example changed its output"
	);
	// 行分割仕様 4.4 の単一文本体のラッパー（表の評価対象を含み，最後に連鎖の見出を包む）
	const std::string Body =
	"for(let i = 0; i < imageData.data.length; i += 4) if(imageData.data[i + 3] < alpha) imageData.data.set([0XFF, 0XFF, 0XFF, 0X1], i);\n";
	const Core::LineBreakerMeasurement::Result BodyResult = RunTypeScript(Body, 64, Text);
	for(const Trial &Expected : { Trial(47, true), Trial(81, false), Trial(35, true), Trial(85, false), Trial(51, true) }) {
		Check(
			std::find(BodyResult.Trials.begin(), BodyResult.Trials.end(), Expected) != BodyResult.Trials.end(),
			"the control body example skipped a legal form of the table"
		);
	}
	Check(
		Text == "for(let i = 0; i < imageData.data.length; i += 4) {\n\tif(imageData.data[i + 3] < alpha) {\n"
		"\t\timageData.data.set([0XFF, 0XFF, 0XFF, 0X1], i);\n\t}\n}\n",
		"the control body example changed its output"
	);
	// 終了
	return;
}

/**
 * 固定長の名前の取得関数
 * O(1)
 * @param Idx 名前の番号（２６の４乗未満）
 * @return 英小文字４字の名前
 */
static std::string GetFixedName(size_t Idx) {
	// 番号の２６進の４桁
	std::string Name(4, 'a');
	for(size_t Pos = Name.size(); Pos--; Idx /= 26) Name[Pos] = static_cast<char>('a' + Idx % 26);
	// 名前の返戻
	return Name;
}

/**
 * 行分割の訪問数の規模拡大の照合関数（整形仕様 10.2，12.1，行分割仕様 2.4）
 * 入力規模・ネスト・宣言数・後続の確定を待つ連鎖の長さ・区分毎に再び出す接頭部の数・埋込深さを１倍・２倍・４倍にし，測った合法形・グループ・出力順の位置の数が要素数とテキストのバイトに比例する事を観測で確かめる
 * コメント数だけを増やした入力では，中間表現と行分割の訪問数が変わらない事を確かめる
 * 固定の費用を除く為，１倍から２倍と２倍から４倍の増分の比を，訪問数と入力の大きさで比べる
 * 各入力の解析・投影・正規化・構築・行分割の総費用 Q に対し O(Q)
 * @throws std::runtime_error 訪問数が入力の大きさに比例しない場合，又は入力を受理出来ない場合
 * @throws FormatLimitExceeded 中間表現が不整合の場合
 * @throws std::bad_alloc 入力・中間表現又は観測のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先が対象の言語又は引数の組合せを扱えない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::system_error 呼出先の同期処理がシステムのエラーで失敗した場合
 */
static void VerifyVisitScale() {
	// 規模の次元毎の入力
	struct Fixture {
		const char *Name; // 増やす量
		::Lang::ID Language; // 入力の言語
		size_t Width; // 行幅（決定が規模毎に揃う値）
		std::function<std::string(const size_t)> Make; // 単位数から作る入力
	};
	static constexpr size_t Unit = 12; // １倍の単位数（宣言の区分が行幅４０で揃う３の倍数）
	const Fixture Inputs[] {
		{
			"size",
			Lang::JavaScript,
			20,
			[](const size_t Count) -> std::string {
				// 同じ形の呼出の並び
				std::string Src;
				for(size_t Idx = 0; Idx < Count; ++Idx) Src += "call(" + GetFixedName(Idx) + ", beta, gamma);\n";
				// 入力の返戻
				return Src;
			}
		},
		{
			"nesting",
			Lang::JavaScript,
			20,
			[](const size_t Count) -> std::string {
				// 文とネストした制御本体
				std::string Src;
				for(size_t Idx = 0; Idx < Count; ++Idx) Src += "if (a) {\nb(c, d);\n";
				Src += "b(c, d);\n";
				Src.append(Count, '}');
				// 入力の返戻
				return Src + "\n";
			}
		},
		{
			"declarations",
			Lang::Cpp,
			40,
			[](const size_t Count) -> std::string {
				// 統合する宣言の並び
				std::string Src = "void f() {\n";
				for(size_t Idx = 0; Idx < Count; ++Idx) Src += "int " + GetFixedName(Idx) + " = 1;\n";
				// 入力の返戻
				return Src + "g(aaaa);\n}\n";
			}
		},
		{
			"providers",
			Lang::Python,
			20,
			[](const size_t Count) -> std::string {
				// 後続の組の確定を待つ組の連鎖代入
				std::string Src;
				for(size_t Idx = 0; Idx < Count; ++Idx) Src += (Idx ? " = " : "") + GetFixedName(Idx) + ", " + GetFixedName(Idx + Count);
				// 入力の返戻
				return Src + "\n";
			}
		},
		{
			"prefixes",
			Lang::Cpp,
			40,
			[](const size_t Count) -> std::string {
				// 型引数のグループを区分毎に再び出す共有の接頭部を持つ宣言の並び
				std::string Src = "void f() {\n";
				for(size_t Idx = 0; Idx < Count; ++Idx) Src += "std::pair<int, long> " + GetFixedName(Idx) + " = g(1, 2);\n";
				// 入力の返戻
				return Src + "}\n";
			}
		},
		{
			"embedding",
			Lang::JavaScript,
			0,
			[](const size_t Count) -> std::string {
				// テンプレートリテラルの補間のネスト
				std::string Src = "const s = ";
				for(size_t Idx = 0; Idx < Count; ++Idx) Src += "`a${";
				Src += 'x';
				for(size_t Idx = 0; Idx < Count; ++Idx) Src += "}`";
				// 入力の返戻
				return Src + ";\n";
			}
		},
		{
			"comments",
			Lang::JavaScript,
			20,
			[](const size_t Count) -> std::string {
				// 同じ文の前に置くコメントだけを増やす
				std::string Src;
				for(size_t Idx = 0; Idx < Unit; ++Idx) {
					for(size_t Line = 0; Line < Count / Unit; ++Line) Src += "// Note " + GetFixedName(Line) + "\n";
					Src += "call(" + GetFixedName(Idx) + ", beta, gamma);\n";
				}
				// 入力の返戻
				return Src;
			}
		}
	};
	for(const Fixture &Input : Inputs) {
		std::array<size_t, 3> Visits {}, Sizes {};
		for(size_t Idx = 0; Idx < Visits.size(); ++Idx) {
			Core::SyntaxModel Syntax = ProjectSrc(Lang::Get(Input.Language), Input.Make(Unit << Idx));
			Core::SyntaxNormalizer().Normalize(Syntax);
			Core::FormatIR IR = Core::Canonicalizer::Build(Syntax);
			Sizes[Idx] = IR.GetSize() + (Input.Width ? IR.Texts.size() : 0);
			const Core::LineBreakerMeasurement::Result Checked = Core::LineBreakerMeasurement::Run(std::move(IR), Input.Width);
			const size_t Positions = Checked.Output.Order.empty() ? Checked.Output.GetSize() : Checked.Output.Order.size();
			Visits[Idx] = Checked.Trials.size() + Checked.Selections.size() + Positions;
		}
		std::fprintf(
			stdout,
			"line breaking visits %s visits=%zu/%zu/%zu inputs=%zu/%zu/%zu\n",
			Input.Name,
			Visits[0],
			Visits[1],
			Visits[2],
			Sizes[0],
			Sizes[1],
			Sizes[2]
		);
		// 入力の大きさが変わらない場合の訪問数の不変と，増える場合の増分の比の照合
		Check(
			Sizes[0] == Sizes[1] && Sizes[1] == Sizes[2] ?
			Visits[0] == Visits[1] && Visits[1] == Visits[2] :
			Sizes[0] < Sizes[1] && Sizes[1] < Sizes[2] && Visits[0] <= Visits[1] && Visits[1] <= Visits[2] &&
			(Visits[2] - Visits[1]) * (Sizes[1] - Sizes[0]) <= (Visits[1] - Visits[0]) * (Sizes[2] - Sizes[1]),
			"line breaking visits exceeded the growth of its input"
		);
		Check(std::string_view(Input.Name) != "comments" || Sizes[0] == Sizes[2], "comments changed the intermediate representation");
	}
	// 終了
	return;
}

/**
 * 幅の境界と選択のテストの実行関数
 * 全テストケースの要素・候補差分数の総和 Q と期待・出力の総バイト数 B に対し平均 O(Q + B)
 * @return 検査の成否に応じた終了状態
 */
int main() {
	// 幅の境界と幅要約のテストケースの照合
	try {
		VerifyEvaluationExamples();
		VerifyZeroWidthScaling();
		VerifyIndentScaling();
		VerifyComposedLen();
		VerifyEndingLen();
		VerifyLayoutLimit();
		VerifyWidthRegions();
		VerifySharedDeclLines();
		VerifyCopiedDeclGroups();
		VerifyPartialDeclUnit();
		VerifyBraceDescendant();
		VerifyContinuationUnits();
		VerifyBraceUnit(8, "if(c)b;", 1);
		VerifyBraceUnit(6, "if(c){\nb;\n}", 2);
		VerifyBraceUnit(5, "if(\nc)b;", 4);
		VerifyFixedGroups(1, 2);
		VerifyFixedGroups(1, 3);
		for(const size_t FixedCount : { 32U, 64U, 128U }) {
			VerifyFixedGroups(FixedCount, 3);
			VerifyFixedGroups(FixedCount, 0);
		}
		VerifyLexemeSharing();
		VerifyTrials();
		VerifyDependencies();
		VerifyIndependentParent();
		VerifyDelayedParent();
		VerifyAncestorDependencyPath();
		VerifyVisitScale();
		std::puts("line breaking: intervals, selections and outputs");
	} catch(const std::exception &E) {
		std::fprintf(stderr, "line breaking reuse: %s\n", E.what());
		// 照合の中の例外で失敗とする事の返戻
		return 1;
	}
	// 全ての照合を通った事の返戻
	return 0;
}
