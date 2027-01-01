#include "CodeLayout.hpp"
#include "FormatIR.hpp"
#include "NodeId.hpp"
#include "../Util/FormatLimitExceeded.hpp"
#include "../Util/LayoutTypes.hpp"
#include "../Util/ParserAllocator.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Core {
	/**
	 * 規則から生成したトークンの先頭・末尾の形の取得関数（整形仕様 8.5）
	 * 規則から生成したトークンは其の種類から，配置の段が挿入位置の前後の繋がりの判断に使う形を決める
	 * O(1)
	 * @param Generated 規則から生成したトークンの種類
	 * @return 端のトークンの形の集合（`CodePiece::Shape`, ノード由来のトークンは `0`）
	 */
	uint16_t CodeLayout::GetShapesOf(const GeneratedToken Generated) {
		// 生成したトークンの種類毎の形
		switch(Generated) {
		case GeneratedToken::BlockOpen:
			// ブロックを開く波括弧の形の返戻
			return CodePiece::EndsOpeningBracket | CodePiece::EndsOpeningBrace;
		case GeneratedToken::BlockClose:
			// ブロックを閉じる波括弧の形の返戻
			return CodePiece::StartsClosingBracket | CodePiece::StartsClosingBrace;
		case GeneratedToken::CallOpen:
			// 継続括弧を開く丸括弧の形の返戻
			return CodePiece::IsOpenParen | CodePiece::EndsOpeningBracket | CodePiece::EndsContinuationParen;
		case GeneratedToken::CallClose:
			// 継続括弧を閉じる丸括弧の形の返戻
			return CodePiece::StartsClosingBracket | CodePiece::StartsContinuationClose;
		case GeneratedToken::ListSeparator:
		case GeneratedToken::StmtTerminator:
			// 区切の形の返戻
			return CodePiece::StartsSeparator;
		case GeneratedToken::None:
			break;
		}
		// ノード由来のトークンの返戻
		return 0;
	}

	/**
	 * 子の断片・アンカー・配置枠の親の深さへの具体化関数
	 * 子のアンカー・配置枠を親の深さへ対応付け，子のノード番号は親のアンカーへ混ぜない
	 * 子の断片の数 F，ノードの数 V，トークン片と配置枠の数 S に対し O(F + V + S)
	 * @param Code 親の確定したコードと配置枠
	 * @param Attribute 中間表現が控えた子のコードと閉タグ
	 * @param Region 親の中の子の範囲と配置先
	 * @throws FormatLimitExceeded 子の断片の数と親の配置範囲が一致しない場合
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void CodeLayout::PlaceChild(LaidOutCode &Code, const RegionAttribute &Attribute, OwnedRegionSpan &Region) {
		// 子の断片・アンカー・配置枠の親の深さへの具体化
		const LaidOutCode &Child = *Attribute.Code;
		const std::span<const CodeFragment> Src = Child.GetFragments();
		if(Src.size() != Region.EndFragment - Region.FirstFragment) {
			throw FormatLimitExceeded("embedded fragment mapping is incomplete", FailureReason::FormatterDefect);
		}
		LaidOutCode Placed;
		Placed.Anchors = Child.GetAnchors();
		Placed.Ending = Child.GetEnding();
		Placed.TailTabs = 0;
		Placed.Slots = Child.GetSlots();
		Placed.Slots.Owner = Placed.Identity;
		// 子のテキストを共有する断片の親の深さへの配置と，子の位置毎のマッピング
		uint32_t Cursor = 0;
		std::vector<uint32_t> Prefixes;
		Prefixes.reserve(Src.size());
		Placed.Fragments.reserve(Src.size());
		for(uint32_t Idx = 0; Idx < Src.size(); ++Idx) {
			const uint32_t Parent = Region.FirstFragment + Idx;
			CodeFragment &Row = Placed.Fragments.emplace_back(Code.Fragments[Parent]);
			// 親の行の内の子のテキスト（改行を補わない子の最後の行には，後の親のテキストが続き得る）
			Prefixes.push_back(Row.PrefixTabs - Src[Idx].PrefixTabs);
			Row.Text = Row.Text.substr(0, Src[Idx].Text.size());
			Row.Start = Cursor;
			Row.End = Cursor + Prefixes.back() + Src[Idx].End - Src[Idx].Start;
			Placed.Anchors.FragmentTabs[Idx] = Code.Anchors.FragmentTabs[Parent];
			Placed.Slots.LineKinds[Idx] &= Code.Slots.LineKinds[Parent];
			Cursor = Row.End + 1;
		}
		Placed.CodeByteCount = Cursor ? Cursor - 1 : 0;
		// 子のテキストの位置から親の位置への変換
		const auto Pos = [&](const uint32_t Fragment, const uint32_t Offset) -> uint32_t {
			// 子の同じトークンの位置の返戻
			return Placed.Fragments[Fragment].Start + Prefixes[Fragment] + Offset - Src[Fragment].Start;
		};
		for(NodeSpan &Span : Placed.Anchors.Nodes) if(Span.IsPlaced) {
			Span.Start = Pos(Span.StartFragment, Span.Start);
			Span.End = Pos(Span.EndFragment, Span.End);
		}
		// 出力順のトークン片と断片の対応を１度辿る
		uint32_t Fragment = 0;
		for(CodePiece &Piece : Placed.Anchors.Pieces) {
			while(Fragment + 1 < Src.size() && Piece.Start >= Src[Fragment + 1].Start) ++Fragment;
			Piece.Start = Pos(Fragment, Piece.Start);
			Piece.End = Pos(Fragment, Piece.End);
		}
		for(std::pair<uint32_t, uint32_t> &Slot : Placed.Slots.InlineSlots) Slot.first = Pos(Slot.second, Slot.first);
		// 子の末尾の独立行は閉タグの行頭を行先とし，後続のコード行である閉タグの行の深さへ置く（整形仕様 8.5.4）
		// 閉タグが開タグと同じ行に在る（コードの無い子）時は，閉タグの前の文中の位置へ独立行を置き，タグのコードの断片は変えない（整形仕様 8.5）
		if(Attribute.Close != NoNode) {
			const NodeSpan *const Close = Attribute.Close < Code.Anchors.Nodes.size() ? &Code.Anchors.Nodes[Attribute.Close] : nullptr;
			const CodeFragment *const Row = Close && Close->IsPlaced ? &Code.Fragments[Close->StartFragment] : nullptr;
			if(Row && Row->Start + Row->PrefixTabs + Row->Text.find_first_not_of('\t') == Close->Start) {
				Region.Terminal = Code.Slots.Find(CommentSlotKind::BeforeLine, Close->StartFragment, 0);
				if(Region.Terminal) Placed.TailTabs = Code.Anchors.FragmentTabs[Close->StartFragment];
			} else if(Row && Src.empty()) Region.Terminal = Code.Slots.Find(CommentSlotKind::Inline, Close->StartFragment, Close->Start);
		}
		Placed.Slots.HasDocEnd = Region.Terminal.has_value();
		Region.Placement = std::make_shared<const LaidOutCode>(std::move(Placed));
		// 終了
		return;
	}

	namespace {
		enum class PieceKind : uint8_t {
			None, // 出さない要素又は配置に関わらない要素
			Text, // トークンのテキスト
			AnchorBegin, // アンカーの開始
			AnchorEnd, // アンカーの終了
			BlankLine, // 空行の規則
			IndentBegin, // 深さの範囲の開始
			IndentEnd, // 深さの範囲の終了
			Newline, // 確定した改行
			OwnedRegion, // 所有領域の位置
			Verbatim, // 逐語のテキスト
			Wrap // 行幅で折った改行
		}; // 配置する要素の種類

		// 出力順の位置の採否を反映した配置の単位
		struct LayoutPiece {
			PieceKind Kind = PieceKind::None; // 種類
			std::string_view Text{}; // テキスト
			NodeId Node = NoNode; // アンカーのノード（再び出す共有部分は無）
			GeneratedToken Generated = GeneratedToken::None; // 規則から生成したトークンの種類
			uint8_t Roles = 0; // アンカーのノードの性質（再び出す共有部分は無）
			bool IsBlock = false; // 語で閉じる構文のアンカーか
			bool IsTokenGap = false; // コードのトークンの間の空白と改行だけの逐語か
			bool IsCommentBreak = false; // 全ての改行がコメントの中に在る逐語か
			bool IsElementText = false; // 空白保持要素でない要素の本文の逐語か
			bool IsPreformatted = false; // 空白保持要素の本文の逐語か
			uint16_t Shapes = 0; // ノードのトークン・逐語の端の形
			const FormatItemDetail *Rule = nullptr; // 空行の規則
			const RegionAttribute *Region = nullptr; // 所有領域の子のコードと閉タグ
		};

		/**
		 * 出力順の位置の配置の単位の取得関数
		 * 出さない要素と選択の要素は配置に関わらない単位とし，元の要素とは別の宣言で再び出す共有部分はアンカーを持たない形で出す
		 * O(1)
		 * @param IR 全ての選択を解決した中間表現
		 * @param Regions 所有領域のノード毎の子のコードと閉タグ
		 * @param Place 出力順の位置
		 * @return 配置の単位
		 * @throws std::out_of_range テキスト又は属性の参照先が範囲外の場合
		 */
		LayoutPiece GetPieceAt(
			const BrokenIR &IR,
			const std::unordered_map<NodeId, const RegionAttribute *> &Regions,
			const size_t Place
		) {
			// 出力順の要素と採否の取得
			LayoutPiece Piece;
			const uint32_t Index = IR.Order.empty() ? static_cast<uint32_t>(Place) : IR.Order[Place].Element;
			// 区分した宣言の間の改行の返戻
			if(Index == NoItem) return {PieceKind::Newline};
			const FormatItem &Element = IR.At(Index);
			const uint8_t Resolution = IR.Order.empty() ? Element.Resolution : IR.OrderResolution[Place];
			// 出さない要素の返戻
			if(Resolution & IsHiddenResolution) return Piece;
			const bool IsRepeated = !IR.Order.empty() && IR.Order[Place].IsRepeated;
			Piece.Text = IR.GetTextOf(Element);
			Piece.Node = IsRepeated ? NoNode : Element.Node;
			Piece.Generated = Element.Generated;
			Piece.Roles = IsRepeated ? 0 : Element.Roles;
			Piece.Shapes = Element.Shapes;
			Piece.IsBlock = Element.Traits & IsBlockAnchorTrait;
			Piece.IsTokenGap = Element.Traits & IsTokenGapTrait;
			Piece.IsCommentBreak = (Element.Traits & (HasNewlineTrait | HasCodeNewlineTrait | HasBlankNewlineTrait)) == HasNewlineTrait;
			Piece.IsElementText = Element.Traits & IsElementTextTrait;
			Piece.IsPreformatted = Element.Traits & IsPreformattedTrait;
			if(
				Element.Kind == FormatItemKind::OwnedRegion || Element.Kind == FormatItemKind::AnchorEnd && Element.Roles & IsEmptyRegionRole
			) {
				if(
					const std::unordered_map<NodeId, const RegionAttribute *>::const_iterator Found = Regions.find(Element.Node);
					Found != Regions.end()
				) Piece.Region = Found->second;
			}
			switch(Element.Kind) {
			case FormatItemKind::Token:
				// 再び出す文の終端と区切は規則から生成した同じ種類のトークンとし，出力のアンカーは元の要素だけが持つ
				if(IsRepeated && Element.Node != NoNode && Element.Generated == GeneratedToken::None) {
					if(Element.Roles & IsStmtTerminatorRole) Piece.Generated = GeneratedToken::StmtTerminator;
					else if(Element.Roles & IsCommaRole) Piece.Generated = GeneratedToken::ListSeparator;
				}
				if(!Piece.Text.empty()) Piece.Kind = PieceKind::Text;
				break;
			case FormatItemKind::Space:
				if(!Piece.Text.empty()) Piece.Kind = PieceKind::Text;
				break;
			case FormatItemKind::SoftBreak:
				Piece.Node = NoNode;
				if(Resolution & IsBrokenResolution) Piece.Kind = PieceKind::Wrap;
				else if(!Piece.Text.empty()) Piece.Kind = PieceKind::Text;
				break;
			case FormatItemKind::Verbatim:
				Piece.Kind = PieceKind::Verbatim;
				break;
			case FormatItemKind::OwnedRegion:
				Piece.Kind = PieceKind::OwnedRegion;
				break;
			case FormatItemKind::HardBreak:
				Piece.Kind = PieceKind::Newline;
				break;
			case FormatItemKind::BlankLine:
				Piece.Kind = PieceKind::BlankLine;
				Piece.Rule = &IR.GetDetailOf(Element);
				break;
			case FormatItemKind::IndentBegin:
				Piece.Kind = PieceKind::IndentBegin;
				break;
			case FormatItemKind::IndentEnd:
				Piece.Kind = PieceKind::IndentEnd;
				break;
			case FormatItemKind::AnchorBegin:
				if(!IsRepeated) Piece.Kind = PieceKind::AnchorBegin;
				break;
			case FormatItemKind::AnchorEnd:
				if(!IsRepeated) Piece.Kind = PieceKind::AnchorEnd;
				break;
			default:
				break;
			}
			// 配置の単位の返戻
			return Piece;
		}
	} // namespace

	/**
	 * 変更不能なコードの出力の構築関数（整形仕様 7.3）
	 * 深さの範囲が行を跨ぐ時に内容を１段深くし，同じ行で開いた複数の範囲を重ねて深くせず，閉じの行は開いた行の深さへ戻す
	 * 語で閉じる構文は，行を跨ぐ範囲が其の中で始まった後の行（後続節・見出の続き・閉じ）を，全て構文の始まりの起点の行の深さに置く
	 * 空白保持要素の本文に保つ改行に続く行は，行頭の空白に含まれるタブの数を其の行の深さとする
	 * コメントの中だけの改行（整形仕様 2.2）と其の他の要素の本文に保つ改行は，行の起点を変えず，其の後で開く範囲を改行の無い時と同じ深さに置く
	 * 範囲を閉じた行で開く範囲 (`} else {`) は閉じた範囲の起点を引き継ぎ，節見出（`case`・ラベル・アクセス修飾子等）で始まる行と其の行幅で折った続きの行は内容より１段浅くして其の行で開く範囲を外側の範囲の起点に揃える
	 * 空行は構造から決めた物だけを断片として固定し，ファイルの先頭・末尾と連続する空行を作らない
	 * 要素の数 N，宣言の深さ D，子のノードの数 V，配置枠の数 S，断片の数 F，出力の長さ M に対し O((N + F) * (D + 1) + V + S + M)
	 * @param IR 全ての選択を解決した中間表現（宣言の区分の表は配置へ移す）
	 * @return 変更不能なコードの出力
	 * @throws FormatLimitExceeded 出力が大きさの上限を超える場合，又は埋込の子の断片数と親の配置範囲が一致しない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 処理の中断を要求された場合
	 */
	LaidOutCode CodeLayout::Materialize(BrokenIR &&IR) {
		// 工程の入口での中断の確認
		ParserAllocator::CheckInterruption();
		// 出力と追跡状態の準備
		LaidOutCode Code;
		CommentSlotTable &Slots = Code.Slots;
		const size_t Count = IR.Order.empty() ? IR.GetSize() : IR.Order.size();
		// 所有領域のノード毎の子のコードと閉タグ
		std::unordered_map<NodeId, const RegionAttribute *> Regions;
		for(const RegionAttribute &Region : IR.Regions) Regions.emplace(Region.Node, &Region);
		// 親のテキストの参照（出力上限を確認してから実体化する）
		std::vector<std::string_view> TextParts;
		size_t TextBytes = 0; // 生成するインデントと共有する子の本文を除いた，親の本文の長さ
		uint32_t Pos = 0;
		// テキストを確保する前の行の配置計画
		struct FragmentPlan {
			uint32_t Start; // 親の本文の始まり
			uint32_t End; // 親の本文の終わり
			bool IsBlank; // 構造上の空行か
			uint8_t Breaks = 0; // リテラル内の改行の所属
			uint32_t Tabs = 0; // 行のインデントの深さ
			uint32_t ScopeTabs = 0; // 行の深さ（行で開いた範囲の内容は此の１段深くに置き，閉じの行は此の深さへ戻す）
			const CodeFragment *Shared = nullptr; // 子が所有する変更不能な行
		};
		std::vector<FragmentPlan> Fragments;
		std::vector<NodeSpan> &Spans = Code.Anchors.Nodes;
		Code.Anchors.DeclRows = std::move(IR.DeclRows);
		// 列の要素のアンカーのノードの範囲を先に用意する（配置の段はノード番号で範囲を引き，表の外のノードは出力に現れない）
		size_t NodeBound = 0;
		for(const FormatItem *const Item : IR.Sequence) if(Item->Node != NoNode) {
			NodeBound = std::max<size_t>(NodeBound, Item->Node + 1);
		}
		Spans.resize(NodeBound);
		std::vector<const RegionAttribute *> RegionAttributes; // 親の断片へ置いた所有領域毎の子のコードと閉タグ（所有領域の範囲と同じ順）
		std::vector<uint32_t> &FragmentTabs = Code.Anchors.FragmentTabs; // 断片毎のインデントの深さ
		// 深さの範囲の起点と，同じ起点で開いた範囲の数
		struct ScopeOrigin {
			uint32_t Line; // 範囲を開いた行の番号
			uint32_t Count; // 同じ行で開いた範囲の数
		};
		std::vector<ScopeOrigin> ScopeLines;
		std::vector<uint32_t> ScopeStarts; // 深さの範囲を開いた時の内容断片の数
		uint32_t ContentFragments = 0;
		std::vector<uint8_t> &VerbatimBreaks = Code.Anchors.VerbatimBreaks;
		std::vector<NodeId> OpenLiterals; // 確定したアンカーの開始と終了で継ぐ外側からのリテラル
		// 次の行が深さを戻す閉じた範囲の起点，次の内容の行へ送る閉じた範囲の起点，此の行で最後に開いた又は閉じた範囲の起点，次の内容が閉じの括弧の時だけ深さを戻す閉じた範囲の起点
		// 閉じは内側から順に並び，後の閉じの範囲は先の閉じの範囲を含む為，最後の範囲の物だけを格納する
		std::optional<uint32_t> ClosedLine, UnplacedClosed, LineOrigin, FlatClosed;
		// 同じ範囲の直下に開いて居る語で閉じる構文の状態
		struct BlockLevel {
			uint32_t Count = 0; // 構文の数
			std::optional<uint32_t> Line; // 最も外側の構文の始まりの起点の行
		};
		std::vector<BlockLevel> Blocks(1); // 最も外側と，開いた深さの範囲毎の状態
		// 現在の行の開始・節見出・空行の状態と，行頭位置
		bool IsLineOpen = false, IsHeaderLine = false, IsBlankPending = false;
		// 節見出を始めた時の開いた範囲の数（折った節見出の続きの行も節見出の深さに置く）と，次の行が其の続きか
		std::optional<size_t> HeaderScopes;
		bool IsHeaderWrap = false;
		size_t AnchorCount = 0, HeaderAnchors = 0; // 開いて居るアンカーの数と，最後の節見出を始めた時の其の数（節見出を含む）
		uint32_t LineStart = 0, LineTabs = 0, LineScopeTabs = 0;
		std::vector<uint32_t> LineOrigins; // 行毎の，行の終わりで開いて居る構文の起点の行
		bool IsGapLine = false; // トークンの間の間隙が逐語のインデントで開き，最初の内容を待つ行か
		uint32_t TextLine = 0; // 行頭の空白に含まれるタブの数を深さとする，空白保持要素の本文の最後の行（無ければ０）
		// 埋込コードのタグの最初のコードの行の深さ（終了の区切で始まる行を其の深さに置く，整形仕様 7.2.2）と，開きの後の最初の行を待つか
		std::optional<uint32_t> TagFirstTabs;
		bool IsTagFirstPending = false;
		// 内容の前に始まったアンカーと其の節見出の性質，最後に出した内容の終わり
		std::vector<std::pair<NodeId, bool>> PendingBegins;
		size_t EdgeBegin = std::numeric_limits<size_t>::max(); // 内容の前に始まったアンカーの内，埋込コードのタグの境界の位置（無ければ最大値）
		uint32_t LastFragment = 0, LastEnd = 0;
		uint8_t LastEndedRoles = 0; // 最後に終えたアンカーのノードの性質
		// 内容の前に始まったアンカーの記録
		const auto BeginAnchor = [&PendingBegins, &EdgeBegin, &AnchorCount, &HeaderAnchors](const LayoutPiece &Item) -> void {
			// 節見出の性質と，埋込コードのタグの境界の位置の記録
			++AnchorCount;
			if(Item.Roles & IsSectionHeaderRole) HeaderAnchors = AnchorCount;
			if(Item.Roles & IsCodeEdgeRole && EdgeBegin == std::numeric_limits<size_t>::max()) EdgeBegin = PendingBegins.size();
			PendingBegins.emplace_back(Item.Node, static_cast<bool>(Item.Roles & IsSectionHeaderRole));
			// 終了
			return;
		};
		// ノードの出力上の範囲
		const auto SpanOf = [&Spans](const NodeId Node) -> NodeSpan & {
			// ノードの範囲の返戻
			return Spans.at(Node);
		};
		// 出力位置の加算（上限超過時はテキストの確保前に `FormatLimitExceeded` を送出する）
		const auto Advance = [&Pos](const size_t Amount) -> void {
			// 出力位置の上限の確認と前進
			if(Amount > MaxInputBytes - Pos) throw FormatLimitExceeded("output exceeds size limit");
			Pos += static_cast<uint32_t>(Amount);
			// 終了
			return;
		};
		// 前の行で開いた範囲の内容の深さ
		const auto GetContentDepth = [&Fragments, &ScopeLines] -> uint32_t {
			// 現在の行で開いた範囲を除いた，最も内側の範囲の選択
			size_t Count = ScopeLines.size();
			if(Count && ScopeLines.back().Line >= Fragments.size()) --Count;
			// 範囲を開いた行の１段深く（範囲の外は０）の返戻
			return Count ? Fragments[ScopeLines[Count - 1].Line].ScopeTabs + 1 : 0;
		};
		// 次の内容で始まる行の，節見出を除く構造上の深さ
		const auto GetScopeDepth = [&Fragments, &ClosedLine, &GetContentDepth] -> uint32_t {
			// 範囲を閉じた直後の行は開いた行の深さ，其の他は前の行で開いた範囲の内容の深さの返戻
			return ClosedLine && *ClosedLine < Fragments.size() ? Fragments[*ClosedLine].ScopeTabs : GetContentDepth();
		};
		// 次の内容で始まる行が節見出で始まるか（整形仕様 7.3）
		const auto IsHeaderNext = [&PendingBegins] -> bool {
			// 節見出を始める子の有無の返戻
			return std::ranges::any_of(PendingBegins, &std::pair<NodeId, bool>::second);
		};
		// 行の開始（前の行の後の改行・空行，範囲の深さのタブ）
		const auto OpenLine = [&] -> void {
			// 行境界と深さの確定（前の行が在り其の行が空でない時だけ構造上の空行を置き，逐語又は所有領域が終えた空の行に空行を重ねない）
			const bool HasPrevLine = !Fragments.empty();
			// 前の行との改行と構造上の空行の出力
			if(HasPrevLine) Advance(1);
			if(IsBlankPending && HasPrevLine && Fragments.back().Start != Fragments.back().End) {
				const uint32_t Fragment = static_cast<uint32_t>(Fragments.size());
				if(!ScopeLines.empty() && ScopeLines.back().Line >= Fragment) ++ScopeLines.back().Line;
				if(LineOrigin && *LineOrigin >= Fragment) ++*LineOrigin;
				if(Blocks.back().Line && *Blocks.back().Line >= Fragment) ++*Blocks.back().Line;
				const uint32_t Blank = Pos;
				Fragments.push_back({Blank, Blank, true});
				LineOrigins.push_back(Fragment);
				Advance(1);
			}
			// 新しい行の開始位置の確定
			IsBlankPending = false;
			LineStart = Pos;
			uint32_t Depth = GetScopeDepth();
			// 節見出で始まる行の１段浅い深さ（整形仕様 7.3）
			const bool IsHeaderStart = IsHeaderNext();
			if(IsHeaderStart) HeaderScopes = ScopeStarts.size();
			// 節見出の続きの行でも，閉じの行は開いた行の深さ（整形仕様 7.3）の儘とし重ねて浅くしない
			IsHeaderLine = IsHeaderStart || IsHeaderWrap && !(ClosedLine && *ClosedLine < Fragments.size());
			IsHeaderWrap = false;
			if(IsHeaderLine && Depth) --Depth;
			LineScopeTabs = Depth;
			// 終了の区切で始まる行はタグの最初のコードの行の深さ（コードの行が無ければ構造の深さ），開きの後の最初の行は其の深さの記録
			if(EdgeBegin < PendingBegins.size()) {
				if(TagFirstTabs) Depth = *TagFirstTabs;
			} else if(IsTagFirstPending) TagFirstTabs = Depth;
			IsTagFirstPending = false;
			Advance(Depth);
			LineTabs = Depth;
			IsLineOpen = true;
			// 終了
			return;
		};
		// 行の終了
		const auto CloseLine = [&] -> void {
			// 開いた行の無い場合の終了
			if(!IsLineOpen) return;
			// 行の断片の記録と一時状態の消去
			LineOrigins.push_back(LineOrigin.value_or(static_cast<uint32_t>(Fragments.size())));
			Fragments.push_back({LineStart, Pos, false, 0, LineTabs, LineScopeTabs});
			++ContentFragments;
			IsLineOpen = false;
			IsGapLine = false;
			IsHeaderLine = false;
			LineOrigin.reset();
			// 語で閉じる構文の次の行（後続節・見出の続き・閉じ）の，構文の始まりの起点の行の深さへの復帰（整形仕様 7.3）
			if(Blocks.back().Line) ClosedLine = UnplacedClosed = Blocks.back().Line;
			// 終了
			return;
		};
		// 必須改行に依る行の終了
		const auto EndLine = [&] -> void {
			CloseLine();
			// 節見出の子の内側の改行（エラー領域の行を区切る物）は節見出を終えず，次の行を其の続きとする
			if(HeaderScopes == ScopeStarts.size() && AnchorCount > HeaderAnchors) IsHeaderWrap = true;
			else if(HeaderScopes && ScopeStarts.size() <= *HeaderScopes) HeaderScopes.reset();
			// 終了
			return;
		};
		// 内容の前に閉じた範囲の此の行への所属
		const auto PlaceClosed = [&UnplacedClosed, &LineOrigin] -> void {
			// 最後に閉じた範囲の起点の，此の行の起点への設定
			if(UnplacedClosed) LineOrigin = UnplacedClosed;
			UnplacedClosed.reset();
			// 終了
			return;
		};
		// 出力順に確定した文中の配置枠の登録
		const auto AddInlineSlot = [&Slots](const uint32_t Offset, const uint32_t Fragment) -> void {
			// 同じ位置で重なるアンカーの端は１つの配置枠を共有する
			const std::pair<uint32_t, uint32_t> Slot{Offset, Fragment};
			if(Slots.InlineSlots.empty() || Slots.InlineSlots.back() != Slot) Slots.InlineSlots.push_back(Slot);
			// 終了
			return;
		};
		// 内容の追記（行を開き，内容の前に始まったアンカーの始まりを確定する）
		const auto Append = [&](const std::string_view Content, const bool ShouldRecordPiece) -> void {
			// トークン片の配置
			if(!IsLineOpen) OpenLine();
			else if(IsGapLine && !Content.empty()) {
				// 逐語のインデントの後の最初の内容に依る，行の構造上の深さの確定
				LineScopeTabs = GetScopeDepth();
				if(LineScopeTabs && IsHeaderNext()) --LineScopeTabs;
				IsGapLine = false;
			}
			PlaceClosed();
			// 内容の前に始まったアンカーの位置の確定
			for(const std::pair<NodeId, bool> &Begin : PendingBegins) {
				NodeSpan &Span = SpanOf(Begin.first);
				Span.StartFragment = static_cast<uint32_t>(Fragments.size());
				Span.Start = Pos;
				Span.IsPlaced = true;
				AddInlineSlot(Span.Start, Span.StartFragment);
			}
			PendingBegins.clear();
			EdgeBegin = std::numeric_limits<size_t>::max();
			ClosedLine.reset();
			FlatClosed.reset();
			// 区切の空白を除いたトークン片の記録（配置の段が挿入位置の前後の繋がりを判ずる）
			if(
				const size_t First = ShouldRecordPiece ? Content.find_first_not_of(" \t\r") : std::string_view::npos;
				First != std::string_view::npos
			) {
				const uint32_t Start = Pos;
				Code.Anchors.Pieces.push_back(
					{Start + static_cast<uint32_t>(First), Start + static_cast<uint32_t>(Content.find_last_not_of(" \t\r") + 1), 0}
				);
			}
			// 内容の追加と末尾位置の更新
			Advance(Content.size());
			TextBytes += Content.size(); // 出力上限を確認した長さの一部なので，積算も同じ上限内
			if(!Content.empty()) {
				// 同じ中間表現の本文で連続する範囲は，１つの参照として最終のコピーへ渡す
				if(!TextParts.empty() && TextParts.back().data() + TextParts.back().size() == Content.data()) {
					TextParts.back() = std::string_view(TextParts.back().data(), TextParts.back().size() + Content.size());
				} else TextParts.push_back(Content);
			}
			LastFragment = static_cast<uint32_t>(Fragments.size());
			LastEnd = Pos;
			// 終了
			return;
		};
		// アンカーの終端の記録（内容の無い通常のアンカーは除き，コード０行の子の所有境界は残す）
		const auto EndAnchor = [&](const LayoutPiece &Item) -> void {
			// アンカーはネストする為，内容を出さずに終えるアンカーは保留の末尾に在る
			const NodeId Node = Item.Node;
			const bool IsPending = !PendingBegins.empty() && PendingBegins.back().first == Node;
			--AnchorCount;
			if(IsPending) PendingBegins.pop_back();
			if(EdgeBegin >= PendingBegins.size()) EdgeBegin = std::numeric_limits<size_t>::max();
			// 埋込コードのタグを開いた後は，次の行を其のタグの最初のコードの行とする
			if(Item.Roles & IsCodeEdgeRole) {
				TagFirstTabs.reset();
				IsTagFirstPending = true;
			}
			// 子の所有境界の配置
			if(Item.Roles & IsEmptyRegionRole && Item.Region) {
				// コード０行の子の所有境界の現在位置への記録
				const uint32_t Fragment = static_cast<uint32_t>(Fragments.size());
				Code.Anchors.OwnedRegions.push_back({Node, Fragment, Fragment});
				RegionAttributes.push_back(Item.Region);
				// 零幅の所有境界の記録後の終了
				return;
			}
			// 内容を出さなかったアンカーの終了
			if(IsPending) return;
			// 内容を持つアンカーの終端位置の記録
			SpanOf(Node).EndFragment = LastFragment;
			SpanOf(Node).End = LastEnd;
			AddInlineSlot(LastEnd, LastFragment);
			// 終了
			return;
		};
		// 要素の出したトークン片の最初へ先頭の形，最後へ末尾の形の付与
		const auto MarkShapes = [&Code](const LayoutPiece &Item, const size_t PiecesBefore) -> void {
			// 出力したトークン片の範囲の確定
			std::vector<CodePiece> &Pieces = Code.Anchors.Pieces;
			// トークン片を出さなかった要素の終了
			if(Pieces.size() == PiecesBefore) return;
			const uint16_t Shapes = Item.Generated == GeneratedToken::None ? Item.Shapes : GetShapesOf(Item.Generated);
			Pieces[PiecesBefore].Shapes |= Shapes & CodePiece::Leads;
			Pieces.back().Shapes |= Shapes & CodePiece::Tails;
			// 終了
			return;
		};
		// 解決済の各要素の断片と位置への反映
		for(size_t Place = 0; Place < Count; ++Place) switch(const LayoutPiece Item = GetPieceAt(IR, Regions, Place); Item.Kind) {
		case PieceKind::None:
			break;
		case PieceKind::Text:
			{
				// アンカーを兼ねるトークンのテキストとノードの出力の対応付
				if(Item.Node != NoNode) BeginAnchor(Item);
				const size_t PiecesBefore = Code.Anchors.Pieces.size();
				// 行を跨がなかった範囲と，間隙の前に閉じた範囲の閉じの括弧で始まる行も，範囲を開いた行の深さへ戻す（整形仕様 7.3）
				if(FlatClosed && Item.Shapes & CodePiece::StartsClosingBracket) ClosedLine = UnplacedClosed = FlatClosed;
				Append(Item.Text, true);
				MarkShapes(Item, PiecesBefore);
				if(Item.Node != NoNode) EndAnchor(Item);
				LastEndedRoles = Item.Roles;
				break;
			}
		case PieceKind::Verbatim:
			{
				// 改行を含む逐語は続きの行へインデントを付けない
				const std::string_view Content = Item.Text;
				if(Item.Node != NoNode) BeginAnchor(Item);
				const size_t PiecesBefore = Code.Anchors.Pieces.size();
				const std::optional<uint32_t> GapClosed = ClosedLine ? ClosedLine : FlatClosed; // 間隙の後の内容迄保つ，直前に閉じた範囲の起点
				for(size_t Cursor = 0;;) {
					const size_t Newline = Content.find('\n', Cursor);
					Append(Content.substr(Cursor, Newline == std::string_view::npos ? std::string_view::npos : Newline - Cursor), true);
					if(Newline == std::string_view::npos) break;
					// 開いたリテラルの実際の出力が改行の前に在るか（本文の先頭改行だけでは開始行を内部にしない）
					const size_t CRLength = Newline > Cursor && Content[Newline - 1] == '\r' ? 1 : 0;
					const bool IsInsideLiteral = !OpenLiterals.empty() && SpanOf(OpenLiterals.front()).Start < Pos - CRLength;
					const uint32_t Origin = LineOrigin.value_or(static_cast<uint32_t>(Fragments.size()));
					CloseLine();
					// 補間のコードの末尾も，外側のリテラルのアンカーの内側なら差込禁止の境界
					Fragments.back().Breaks = AnchorPositionMap::KeepsNextIndent | (Item.IsTokenGap ? 0 : AnchorPositionMap::NextInVerbatim) |
					(IsInsideLiteral || Newline > CRLength ? AnchorPositionMap::EndsInVerbatim : 0);
					Advance(1);
					LineStart = Pos;
					LineTabs = 0;
					IsLineOpen = true;
					Cursor = Newline + 1;
					// 生成するタブの無い行の深さ（空白保持要素の本文は行頭の空白に含まれるタブの数，其の他は構造上の深さ，整形仕様 7.3）
					const size_t Lead = std::min(Content.find_first_not_of(" \t", Cursor), Content.size());
					LineScopeTabs = Item.IsPreformatted ?
					static_cast<uint32_t>(std::ranges::count(Content.substr(Cursor, Lead - Cursor), '\t')) :
					GetContentDepth();
					// 空白保持要素の本文の改行に続く行は其の行を起点とし，コメントと其の他の要素の本文の改行は行の起点を変えない
					if(Item.IsPreformatted) LineOrigin = TextLine = static_cast<uint32_t>(Fragments.size());
					else if(Item.IsCommentBreak || Item.IsElementText) LineOrigin = Origin;
				}
				if(Item.IsTokenGap && Content.find('\n') != std::string_view::npos) {
					FlatClosed = GapClosed;
					IsGapLine = true;
				}
				MarkShapes(Item, PiecesBefore);
				if(Item.Node != NoNode) EndAnchor(Item);
				break;
			}
		case PieceKind::OwnedRegion:
			{
				// 子が確定した全断片の同じ順での配置（空行と逐語の改行も子のコードの事実）
				const LaidOutCode &Child = *Item.Region->Code;
				CloseLine();
				uint32_t FirstFragment = static_cast<uint32_t>(Fragments.size());
				BeginAnchor(Item);
				const std::span<const CodeFragment> Rows = Child.GetFragments();
				const AnchorPositionMap &ChildAnchors = Child.GetAnchors();
				size_t NextPiece = 0, NextSlot = 0;
				uint32_t BaseTabs = 0; // 子の最上位の深さ
				for(uint32_t Row = 0; Row < Rows.size(); ++Row) {
					CloseLine();
					if(Rows[Row].IsBlank || Row && ChildAnchors.VerbatimBreaks[Row - 1] & AnchorPositionMap::KeepsNextIndent) {
						if(!Fragments.empty()) Advance(1);
						LineStart = Pos;
						LineTabs = 0;
						IsLineOpen = true;
					} else {
						OpenLine();
						BaseTabs = LineTabs;
					}
					IsBlankPending = false;
					if(!Row) FirstFragment = static_cast<uint32_t>(Fragments.size());
					const uint32_t Start = Pos;
					Append(std::string_view(), false);
					LineTabs += Rows[Row].PrefixTabs;
					LineScopeTabs = BaseTabs + ChildAnchors.FragmentTabs[Row];
					if(Row + 1 < Rows.size() || Child.GetEnding().DoesEndWithNewline) {
						Advance(Rows[Row].End - Rows[Row].Start);
						CloseLine();
						Fragments.back().IsBlank = Rows[Row].IsBlank;
						Fragments.back().Shared = &Rows[Row];
						Fragments.back().Breaks = ChildAnchors.VerbatimBreaks[Row];
					} else {
						// 子が改行を補わない最後の行は，親の後の要素の為に開いた儘とする
						Advance(Rows[Row].PrefixTabs);
						Append(Rows[Row].Text, false);
					}
					LastEnd = Pos;
					// 子の配置枠を断片と同じ出力順で親へ対応付ける
					const std::vector<std::pair<uint32_t, uint32_t>> &ChildSlots = Child.GetSlots().InlineSlots;
					while(NextSlot < ChildSlots.size() && ChildSlots[NextSlot].second == Row) {
						AddInlineSlot(Start + ChildSlots[NextSlot++].first - Rows[Row].Start, FirstFragment + Row);
					}
					// 子のトークン片の位置の親へのマッピング
					while(NextPiece < ChildAnchors.Pieces.size() && ChildAnchors.Pieces[NextPiece].Start < Rows[Row].End) {
						const CodePiece &Piece = ChildAnchors.Pieces[NextPiece++];
						Code.Anchors.Pieces.push_back({Start + Piece.Start - Rows[Row].Start, Start + Piece.End - Rows[Row].Start, Piece.Shapes});
					}
				}
				Code.Anchors.OwnedRegions.push_back({Item.Node, FirstFragment, FirstFragment + static_cast<uint32_t>(Rows.size())});
				RegionAttributes.push_back(Item.Region);
				EndAnchor(Item);
				break;
			}
		case PieceKind::Wrap:
			// 節見出の中で開いた括弧対の外で折った行は，節見出の続きとする（必須改行の後の候補は，其の改行の判定に従う）
			if(IsLineOpen) IsHeaderWrap = HeaderScopes == ScopeStarts.size();
			CloseLine();
			break;
		case PieceKind::Newline:
			EndLine();
			break;
		case PieceKind::BlankLine:
			EndLine();
			// 構造種別の違い又は前後の宣言が複数行の時の空行（整形仕様 7.3）
			IsBlankPending = IsBlankPending || Item.Rule->IsForced || IR.IsMultiline(Item.Rule->Before) || IR.IsMultiline(Item.Rule->After);
			break;
		case PieceKind::IndentBegin:
			{
				// 節見出の行は外側の範囲の起点，其の他は此の行で最後に開いた又は閉じた範囲の起点か此の行
				// 閉じた範囲と同じ行で起点を継いで開いた範囲の内容は其の範囲の深さに置き，閉じの行の深さへ戻さない
				PlaceClosed();
				uint32_t Origin = static_cast<uint32_t>(Fragments.size());
				if(IsHeaderLine && !ScopeLines.empty()) Origin = ScopeLines.back().Line;
				else if(LineOrigin) {
					Origin = *LineOrigin;
					if(IsLineOpen) ClosedLine.reset();
				}
				LineOrigin = Origin;
				if(!ScopeLines.empty() && ScopeLines.back().Line == Origin) ++ScopeLines.back().Count;
				else ScopeLines.push_back({Origin, 1});
				ScopeStarts.push_back(ContentFragments);
				Blocks.emplace_back();
				break;
			}
		case PieceKind::IndentEnd:
			Blocks.pop_back();
			// 行を跨がなかった範囲（平坦に選んだグループの範囲）は，次の行が其の範囲の閉じの括弧で始まる時だけ深さに関わる
			FlatClosed.reset();
			if(LastEndedRoles & IsIndentedBodyRole) {
				ClosedLine.reset();
				UnplacedClosed.reset();
			} else if(ScopeStarts.back() != ContentFragments) ClosedLine = UnplacedClosed = ScopeLines.back().Line;
			else FlatClosed = ScopeLines.back().Line;
			if(!--ScopeLines.back().Count) ScopeLines.pop_back();
			ScopeStarts.pop_back();
			LastEndedRoles = 0;
			break;
		case PieceKind::AnchorBegin:
			if(Item.Roles & IsLiteralRole) OpenLiterals.push_back(Item.Node);
			if(Item.IsBlock && !Blocks.back().Count++) Blocks.back().Line = LineOrigin.value_or(static_cast<uint32_t>(Fragments.size()));
			BeginAnchor(Item);
			break;
		case PieceKind::AnchorEnd:
			if(Item.Roles & IsLiteralRole) OpenLiterals.pop_back();
			if(Item.IsBlock && !--Blocks.back().Count) Blocks.back().Line.reset();
			EndAnchor(Item);
			LastEndedRoles = Item.Roles;
			// 空白保持要素の本文の行より前に始まった要素を閉じた後は，要素の始まりの起点へ戻す（要素の途中の改行は深さの範囲を持たない為，要素の終わりで戻す，整形仕様 7.3）
			if(TextLine && IsLineOpen) if(const NodeSpan &Span = SpanOf(Item.Node); Span.IsPlaced && Span.StartFragment < TextLine) {
				LineOrigin = LineOrigins[Span.StartFragment];
			}
			break;
		}
		CloseLine();
		// 逐語の末尾データと表示上の終端境界は其のテキストで終え，其の他のコードだけ終端契約の改行を補う
		const bool IsOpenEnding = IR.GetSize() && IR.At(IR.GetSize() - 1).Roles & IsOpenEndingRole;
		// 其のテキストで終える最後の行の行末は逐語の内側（後に置いた物は末尾データ・保持した終端の内容に為る，整形仕様 5.6，8.6）
		if(IsOpenEnding && !Fragments.empty()) Fragments.back().Breaks |= AnchorPositionMap::EndsInVerbatim;
		Code.Ending.DoesEndWithNewline =
		!IsOpenEnding && !Fragments.empty() && (Fragments.back().End != Fragments.back().Start || !Pos);
		// 終端込の正確な出力長の確認後の，参照したテキストの１度の実体化（整形仕様 7.4，10.1）
		if(Code.Ending.DoesEndWithNewline && Pos > MaxInputBytes - 1) throw FormatLimitExceeded("output exceeds size limit");
		// 親の本文を１度繋ぎ，行毎の個別確保を行わず変更不能な範囲で共有する
		std::string Text;
		Text.reserve(TextBytes);
		for(const std::string_view Part : TextParts) Text += Part;
		std::shared_ptr<const std::string> Storage;
		Code.Fragments.reserve(Fragments.size());
		Code.CodeByteCount = Fragments.empty() ? 0 : Fragments.back().End;
		FragmentTabs.reserve(Fragments.size());
		VerbatimBreaks.reserve(Fragments.size());
		size_t TextOffset = 0;
		for(const FragmentPlan &Fragment : Fragments) {
			// トークンの間の間隙がインデントを逐語で保つ行も，独立コメントは構造上の深さに置く（整形仕様 8.5.4）
			const uint8_t Before = VerbatimBreaks.empty() ? 0 : VerbatimBreaks.back();
			const bool IsAfterGap = Before & AnchorPositionMap::KeepsNextIndent && !(Before & AnchorPositionMap::NextInVerbatim);
			FragmentTabs.push_back(IsAfterGap ? Fragment.ScopeTabs : Fragment.Tabs);
			VerbatimBreaks.push_back(Fragment.Breaks);
			// 子の本文は其のメモリーを共有し，追加のインデントだけを別に保持する
			if(Fragment.Shared) {
				Code.Fragments.push_back(*Fragment.Shared);
				CodeFragment &Row = Code.Fragments.back();
				Row.Start = Fragment.Start;
				Row.End = Fragment.End;
				Row.IsBlank = Fragment.IsBlank;
				Row.PrefixTabs = Fragment.End - Fragment.Start - static_cast<uint32_t>(Row.Text.size());
				continue;
			}
			// 生成したインデントは既存の `PrefixTabs` に保ち，シリアライズ時だけタブを出す
			const uint32_t PrefixTabs = Fragment.Tabs, TextSize = Fragment.End - Fragment.Start - PrefixTabs;
			if(!Storage) Storage = std::make_shared<const std::string>(std::move(Text));
			Code.Fragments.emplace_back(Fragment.Start, Fragment.End, Fragment.IsBlank, Storage, PrefixTabs);
			Code.Fragments.back().Text = std::string_view(*Storage).substr(TextOffset, TextSize);
			TextOffset += TextSize;
		}
		// 置ける零幅の位置だけの配置枠の表（行単位は空行と差込禁止領域に接する物を除き，文中はノードの出力の端，整形仕様 4.3）
		Slots.Owner = Code.Identity;
		Slots.LineKinds.assign(Fragments.size(), 0);
		for(uint32_t Fragment = 0; Fragment < Fragments.size(); ++Fragment) {
			if(Fragments[Fragment].IsBlank) continue;
			// 前の断片の終端が逐語領域の改行なら，此の行の前を逐語領域とする
			// 此の断片の終端が逐語領域の改行なら，行末と次の行の前を逐語領域とする
			if(!Fragment || !(VerbatimBreaks[Fragment - 1] & AnchorPositionMap::NextInVerbatim)) {
				Slots.LineKinds[Fragment] |= 1 << static_cast<uint8_t>(CommentSlotKind::BeforeLine);
			}
			if(!(VerbatimBreaks[Fragment] & AnchorPositionMap::EndsInVerbatim)) {
				Slots.LineKinds[Fragment] |=
				1 << static_cast<uint8_t>(CommentSlotKind::LineEnd) | 1 << static_cast<uint8_t>(CommentSlotKind::OwnLine);
			}
		}
		// 空の逐語が開始した構造上の空行の端は配置枠にしない
		std::erase_if(
			Slots.InlineSlots,
			[&Fragments](const std::pair<uint32_t, uint32_t> &Slot) -> bool {
				// 空行へ対応する端かの返戻
				return Fragments[Slot.second].IsBlank;
			}
		);
		// 子の配置枠と深さの具体化（親の通常のアンカーとは番号を分ける）
		for(size_t Idx = 0; Idx < Code.Anchors.OwnedRegions.size(); ++Idx) {
			PlaceChild(Code, *RegionAttributes[Idx], Code.Anchors.OwnedRegions[Idx]);
		}
		// 変更不能なコードの出力の返戻
		return Code;
	}
} // namespace Core
