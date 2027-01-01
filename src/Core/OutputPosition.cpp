#include "OutputPosition.hpp"
#include "SyntaxModel.hpp"
#include "../Util/LayoutTypes.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <string>
#include <vector>

namespace Core {
	/**
	 * コードの断片と出力の順の割当からの位置表の構築関数（整形仕様 4.2，7.4）
	 * 出力の確定と同じ順に断片と割当を辿り，各行の始まり・コード行の始まり・文中の割当の長さ・コメントの範囲を求める
	 * 断片の数 F，文中の割当を持つコードのバイト数 M，割当の物理行の数 L に対し O(F + M + L)
	 * @param Code 変更不能なコードの出力
	 * @param Plan 割当を出力の順に並べた同じ出力の配置計画
	 * @throws std::bad_alloc 位置表のメモリーを確保出来ない場合
	 * @throws std::length_error 位置表の要素数上限を超える場合
	 */
	OutputLineTable::OutputLineTable(const LaidOutCode &Code, const CommentPlacementPlan &Plan) {
		// コード断片とコメント割当の取得
		const std::span<const CodeFragment> Fragments = Code.GetFragments();
		const std::span<const CommentInsertion> Insertions = Plan.GetInsertions();
		FragmentStarts.resize(Fragments.size());
		FirstInlineOffsets.resize(Fragments.size() + 1);
		Comments.reserve(Insertions.size());
		LineStarts.push_back(0);
		uint32_t Pos = 0;
		size_t Next = 0;
		// 行の区切の改行
		const auto NewLine = [&Pos, this] -> void {
			// 改行の後の行頭の記録
			LineStarts.push_back(++Pos);
			// 終了
			return;
		};
		// 次の割当のコメント行の位置の記録（行の間と，先行コードの行を終える割当の前だけに改行を置く）
		const auto AppendNext = [&] -> uint32_t {
			// 物理行毎の断片とコメントの範囲の記録
			const uint32_t Idx = static_cast<uint32_t>(Next++), Start = Pos;
			const std::span<const std::string> Lines = Insertions[Idx].GetComment().GetLines();
			if(Insertions[Idx].ShouldBreakBefore(Idx ? &Insertions[Idx - 1] : nullptr)) NewLine();
			PlacedComment Placed;
			Placed.FirstLine = Pos;
			Placed.Insertion = Idx;
			for(uint32_t Line = 0; Line < Lines.size(); ++Line) {
				if(Line) NewLine();
				Segments.push_back({Pos, static_cast<uint32_t>(Lines[Line].size()), Idx, Line, true});
				Pos += static_cast<uint32_t>(Lines[Line].size());
			}
			const std::string &First = Lines.front(), &Last = Lines.back();
			Placed.Range.Start = Placed.FirstLine + static_cast<uint32_t>(std::min(First.find_first_not_of(" \t"), First.size()));
			Placed.Range.End = Pos - static_cast<uint32_t>(Last.size()) + static_cast<uint32_t>(Last.find_last_not_of(" \t") + 1);
			const uint32_t Row = static_cast<uint32_t>(LineStarts.size() - Lines.size());
			Placed.Range.Point = {Row, Placed.Range.Start - LineStarts[Row]};
			Comments.push_back(Placed);
			// 差し込んだバイト数の返戻
			return Pos - Start;
		};
		// 次に出す割当が断片の配置枠の種類かの判定
		const auto IsNextAt = [&Insertions, &Next](const uint32_t Fragment, const CommentSlotKind Kind) -> bool {
			// 割当を出し終えた場合の返戻
			if(Next >= Insertions.size()) return false;
			const CommentSlotId &Slot = Insertions[Next].GetSlot();
			// 断片と種類の一致の返戻
			return Slot.Fragment == Fragment && Slot.Kind == Kind;
		};
		for(uint32_t Idx = 0; Idx < Fragments.size(); ++Idx) {
			const CodeFragment &Fragment = Fragments[Idx];
			// 断片の区切の改行と，行の前の独立したコメント
			if(Idx) NewLine();
			while(IsNextAt(Idx, CommentSlotKind::BeforeLine)) {
				AppendNext();
				NewLine();
			}
			// 文中のコメントを位置順に差し込んだコード行
			FragmentStarts[Idx] = Pos;
			FirstInlineOffsets[Idx] = static_cast<uint32_t>(InlineOffsets.size());
			uint32_t Copied = Fragment.Start, Shift = 0;
			while(IsNextAt(Idx, CommentSlotKind::Inline)) {
				const uint32_t Offset = Insertions[Next].GetSlot().Offset;
				if(Copied < Offset) {
					Segments.push_back({Pos, Offset - Copied, Idx, Copied, false});
					Pos += Offset - Copied;
				}
				Copied = Offset;
				InlineOffsets.resize(FirstInlineOffsets[Idx] + Offset - Fragment.Start, Shift);
				Shift += AppendNext();
			}
			if(Shift) InlineOffsets.resize(FirstInlineOffsets[Idx] + Fragment.End - Fragment.Start + 1, Shift);
			// 行末のコメントは逐語の CRLF の手前に置く
			const bool HasCR =
			IsNextAt(Idx, CommentSlotKind::LineEnd) && Copied < Fragment.End && Idx + 1 < Fragments.size() && Fragment.Text.ends_with('\r');
			const uint32_t LineEnd = Fragment.End - HasCR;
			if(Copied < LineEnd) {
				Segments.push_back({Pos, LineEnd - Copied, Idx, Copied, false});
				Pos += LineEnd - Copied;
			}
			while(IsNextAt(Idx, CommentSlotKind::LineEnd)) AppendNext();
			if(HasCR) {
				Segments.push_back({Pos, 1, Idx, LineEnd, false});
				++Pos;
			}
			while(IsNextAt(Idx, CommentSlotKind::OwnLine)) {
				NewLine();
				AppendNext();
			}
		}
		FirstInlineOffsets[Fragments.size()] = static_cast<uint32_t>(InlineOffsets.size());
		// ドキュメントの末尾の独立した行のコメント
		while(Next < Insertions.size()) {
			if(Pos) NewLine();
			AppendNext();
		}
		Size = Pos;
		// 終了
		return;
	}

	/**
	 * コードのテキストの位置に対応する最終テキストの位置の取得関数
	 * 同じ位置の文中の割当は，終端の位置ではコードの後，其の他ではコードの前に在る
	 * O(1)
	 * @param Code 位置表を作ったコードの出力
	 * @param Fragment 位置を含むコードの断片
	 * @param CodeOffset コードのテキストの位置
	 * @param IsEnd 範囲の終端の位置か
	 * @return 最終テキストのバイト位置
	 */
	uint32_t OutputLineTable::GetOffsetAt(
		const LaidOutCode &Code,
		const uint32_t Fragment,
		const uint32_t CodeOffset,
		const bool IsEnd
	) const {
		// 断片の始まりからのバイト数と，其の前に差し込んだ割当の長さ
		uint32_t Offset = FragmentStarts[Fragment] + CodeOffset - Code.GetFragments()[Fragment].Start;
		if(FirstInlineOffsets[Fragment] < FirstInlineOffsets[Fragment + 1]) {
			const uint32_t Column = CodeOffset - Code.GetFragments()[Fragment].Start;
			if(!IsEnd || Column) Offset += InlineOffsets[FirstInlineOffsets[Fragment] + Column - static_cast<uint32_t>(IsEnd)];
		}
		// 最終テキストの位置の返戻
		return Offset;
	}

	/**
	 * バイト位置から行番号と行内のバイト位置を取得する関数
	 * 行頭の数 L に対し O(log(L + 1))
	 * @param Offset 最終テキストのバイト位置（≦テキスト長）
	 * @return ０始まりの行番号と，行頭からのバイト数
	 */
	OutputPoint OutputLineTable::GetPointAt(const uint32_t Offset) const {
		// バイト位置に対応する行番号の取得
		const uint32_t Row =
		static_cast<uint32_t>(std::upper_bound(LineStarts.begin(), LineStarts.end(), Offset) - LineStarts.begin() - 1);
		// 行番号と行内のバイト位置の返戻
		return {Row, Offset - LineStarts[Row]};
	}

	/**
	 * ノードのテキストの中の位置に対応する最終テキストの位置の取得関数
	 * 出力に位置を持たないノードは，最初に出力した子孫の始まりを使う
	 * 位置を持つ子孫迄の深さ D，断片の数 F，出力の行数 L に対し O(D + log(F + 1) + log(L + 1))
	 * @param Syntax 正規化後の構文
	 * @param Code 位置表を作ったコードの出力
	 * @param Node 対象のノード
	 * @param Offset ノードのテキストの中のバイト位置
	 * @return 最終テキストの位置（ノードが出力に無ければ原点）
	 */
	OutputPoint OutputLineTable::GetPointOfNode(
		const SyntaxModel &Syntax,
		const LaidOutCode &Code,
		NodeId Node,
		const uint32_t Offset
	) const {
		// 出力に位置を持つノード又は最初の子孫の探索
		const std::vector<NodeSpan> &Spans = Code.GetAnchors().Nodes;
		while(Node != NoNode && Node < Spans.size() && !Spans[Node].IsPlaced) {
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Node);
			Node = Children.empty() ? NoNode : Children.front();
		}
		// 出力に無いノードの原点の返戻
		if(Node == NoNode || Node >= Spans.size()) return {};
		const NodeSpan &Span = Spans[Node];
		const uint32_t Target = Span.Start + Offset;
		const std::span<const CodeFragment> Fragments = Code.GetFragments();
		const uint32_t Fragment = Offset ?
		static_cast<uint32_t>(std::ranges::upper_bound(Fragments, Target, {}, &CodeFragment::Start) - Fragments.begin() - 1) :
		Span.StartFragment;
		// 最終テキストの位置の返戻
		return GetPointAt(GetOffsetAt(Code, Fragment, Target, false));
	}

	/**
	 * 最終テキストの字の取得関数
	 * 断片の数 S に対し O(log(S + 1))
	 * @param Code 位置表を作ったコードの出力
	 * @param Plan 位置表を持つ配置計画
	 * @param Offset 最終テキストのバイト位置
	 * @return 字（行の間は改行，テキストの外は NUL）
	 */
	char OutputLineTable::GetCharAt(const LaidOutCode &Code, const CommentPlacementPlan &Plan, const uint32_t Offset) const {
		// テキストの外の返戻
		if(Offset >= Size) return '\0';
		const std::vector<Segment>::const_iterator After = std::upper_bound(
			Segments.begin(),
			Segments.end(),
			Offset,
			[](const uint32_t Pos, const Segment &Part) -> bool {
				// 断片の始まりとの比較の返戻
				return Pos < Part.Start;
			}
		);
		// 断片の無い位置（行の間）の改行の返戻
		if(After == Segments.begin()) return '\n';
		const Segment &Part = *std::prev(After);
		// 断片の後の行の間の改行の返戻
		if(Offset >= Part.Start + Part.Size) return '\n';
		const uint32_t Pos = Offset - Part.Start;
		// コメントの物理行の字の返戻
		if(Part.IsComment) return Plan.GetInsertions()[Part.Fragment].GetComment().GetLines()[Part.Offset][Pos];
		const CodeFragment &Row = Code.GetFragments()[Part.Fragment];
		const uint32_t Column = Part.Offset - Row.Start + Pos;
		// 生成したインデント又はコード行の字の返戻
		return Column < Row.PrefixTabs ? '\t' : Row.Text[Column - Row.PrefixTabs];
	}

	/**
	 * 最終テキストの範囲の追記関数
	 * 前の範囲の終わりで止めた断片から位置順の断片を辿り，続く範囲を探さずに読む
	 * 範囲の長さ R と辿った断片の数 K に対し O(R + K)
	 * @param Code 位置表を作った同じコードの出力
	 * @param Plan 位置表を持つ同じ配置計画
	 * @param Next 範囲の始まりより前で終わらない最初の断片の番号（範囲の終わりの物へ進める，最初は 0）
	 * @param Offset 範囲の始まり
	 * @param End 範囲の終わり（最終テキストの長さを超える分は追記しない）
	 * @param Text 追記先
	 * @throws std::bad_alloc 追記先のメモリーを確保出来ない場合
	 * @throws std::length_error 追記先の長さが上限を超える場合
	 */
	void OutputLineTable::AppendText(
		const LaidOutCode &Code,
		const CommentPlacementPlan &Plan,
		size_t &Next,
		uint32_t Offset,
		const uint32_t End,
		std::string &Text
	) const {
		const uint32_t Last = std::min(End, Size);
		std::vector<Segment>::const_iterator Part = Segments.begin() + static_cast<std::ptrdiff_t>(std::min(Next, Segments.size()));
		while(Offset < Last) {
			if(Part != Segments.end() && Offset + 1 > Part->Start + Part->Size) {
				++Part;
				continue;
			}
			// 断片の無い位置（行の間）の改行
			if(Part == Segments.end() || Offset < Part->Start) {
				Text += '\n';
				++Offset;
				continue;
			}
			const uint32_t Pos = Offset - Part->Start, Count = std::min(Part->Start + Part->Size, Last) - Offset;
			if(Part->IsComment) Text.append(Plan.GetInsertions()[Part->Fragment].GetComment().GetLines()[Part->Offset], Pos, Count);
			else {
				const CodeFragment &Row = Code.GetFragments()[Part->Fragment];
				Row.AppendTo(Part->Offset - Row.Start + Pos, Count, Text);
			}
			Offset += Count;
		}
		Next = static_cast<size_t>(Part - Segments.begin());
		// 終了
		return;
	}

	/**
	 * 最終テキストの行頭の位置の取得関数
	 * @return 昇順の行頭の位置
	 */
	std::span<const uint32_t> OutputLineTable::GetLineStarts() const {
		// 行頭の位置の返戻
		return LineStarts;
	}

	/**
	 * 出力順の割当の範囲の取得関数
	 * @return 割当毎の最終テキストの範囲
	 */
	std::span<const PlacedComment> OutputLineTable::GetComments() const {
		// 割当の範囲の返戻
		return Comments;
	}

	/**
	 * 最終テキストのバイト数の取得関数
	 * @return 終端契約の改行を除くバイト数
	 */
	uint32_t OutputLineTable::GetSize() const {
		// バイト数の返戻
		return Size;
	}
} // namespace Core
