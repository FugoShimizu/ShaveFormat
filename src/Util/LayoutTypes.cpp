#include "LayoutTypes.hpp"
#include "ParseAdapter.hpp"
#include "../Core/CommentRepository.hpp"
#include "../Core/SyntaxModel.hpp"
#include "../Core/SyntaxRole.hpp"
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * 配置で本文の内部を保護するリテラルのアンカーかの判定関数
 * コード配置とコメント配置で同じ役割を照合し，照会の短絡順も保つ
 * 固定数の役割に対し O(1)
 * @param Syntax 読取専用の期待構文
 * @param Node アンカーのノード
 * @return 本文の内部を保護するリテラルなら `true`
 * @throws std::out_of_range ノードの識別子が構文表に無い場合
 */
bool IsLiteralAnchor(const Core::SyntaxModel &Syntax, const Core::NodeId Node) {
	// 共通の役割の照会
	const auto Is = [&](const Core::Role Wanted) -> bool {
		// 役割の照会と返戻
		return Syntax.Is(Node, Wanted);
	};
	// 元の短絡順を保ったリテラルの判定の返戻
	return Is(Core::Role::LiteralInterior) || Is(Core::Role::StrLikeAll) || Is(Core::Role::DelimitedLiteral);
}

/**
 * 配置枠の取得関数
 * @return 計画の構築時に確認した枠
 */
const CommentSlotId &CommentInsertion::GetSlot() const {
	// 配置枠の返戻
	return Slot;
}

/**
 * コメント行の取得関数
 * @return 検査済のコメント行
 */
const CommentBlock &CommentInsertion::GetComment() const {
	// コメントの返戻
	return Comment;
}

/**
 * 元の記録の識別子の取得関数
 * @return 割当のコメントの元の記録の識別子
 */
const CommentRecordId &CommentInsertion::GetRecord() const {
	// 元の記録の識別子の返戻
	return Record;
}

/**
 * 最初の物理行の前で行を終えるかの判定関数
 * 文中の配置枠で最後の要素に後続コードの行頭のインデントを持つ列は独立行に置く物で，同じ配置枠の前の割当は行を終えて居る
 * 最後の物理行の長さ L に対し O(L)
 * @param Prev 出力の順で直前の割当（無ければ空）
 * @return 同じ行の先行コードの後で行を終えてから始める場合 `true`
 */
bool CommentInsertion::ShouldBreakBefore(const CommentInsertion *const Prev) const {
	// 独立行に置く列が配置枠の最初の割当かの返戻
	return Slot.Kind == CommentSlotKind::Inline && Comment.GetLines().back().find_first_not_of('\t') == std::string::npos &&
	(!Prev || !Prev->Comment.CanPlaceAt(Slot));
}

/**
 * 計画だけの構築口
 * @param Slot 確認済の配置枠
 * @param Comment 合法なコメント行
 * @param Record 元の記録の識別子
 */
CommentInsertion::CommentInsertion(const CommentSlotId &Slot, CommentBlock &&Comment, const CommentRecordId &Record) :
Slot(Slot), Comment(std::move(Comment)), Record(Record) {}

/**
 * コンストラクター（識別番号を振る）
 * 配置枠の所属の照合に使う番号を，出力毎に重ならない様に振る
 */
LaidOutCode::LaidOutCode() {
	// 出力毎の識別番号の発行元
	static std::atomic<uint64_t> NextIdentity = 1;
	Identity = NextIdentity.fetch_add(1, std::memory_order_relaxed);
	// 終了
	return;
}

/**
 * 識別番号の取得関数
 * @return 配置枠の所属の照合に使う番号
 */
uint64_t LaidOutCode::GetIdentity() const {
	// 識別番号の返戻
	return Identity;
}

/**
 * ========== コメントの配置計画 ==========
 */
/**
 * コンストラクター
 * @param Code 配置枠を与える出力
 */
CommentPlacementPlan::CommentPlacementPlan(const LaidOutCode &Code) : Owner(Code.GetIdentity()) {}

/**
 * 所属する出力の識別番号の取得関数
 * @return 配置枠を与えた出力の識別番号
 */
uint64_t CommentPlacementPlan::GetOwner() const {
	// 識別番号の返戻
	return Owner;
}

/**
 * 配置枠の表の取得関数
 * @return 此の出力が与える配置枠の表
 */
const CommentSlotTable &LaidOutCode::GetSlots() const {
	// 配置枠の表の返戻
	return Slots;
}

/**
 * ========== 配置枠の表 ==========
 */
/**
 * 此の表の配置枠かの判定関数
 * 文中の配置枠の数 S に対し O(log(S + 1))
 * @param Slot 配置枠
 * @return 此の表が与える配置枠なら `true`
 */
bool CommentSlotTable::IsOwnedSlot(const CommentSlotId &Slot) const {
	// 別の出力の配置枠の返戻
	if(Slot.Owner != Owner) return false;
	if(Slot.Kind == CommentSlotKind::Inline) {
		// 文中の配置枠の返戻
		return std::binary_search(InlineSlots.begin(), InlineSlots.end(), std::pair<uint32_t, uint32_t>(Slot.Offset, Slot.Fragment));
	}
	// テキストの位置を持つ行単位・ドキュメントの末尾の配置枠の返戻
	if(Slot.Offset) return false;
	// ドキュメントの末尾の配置枠の返戻
	if(Slot.Kind == CommentSlotKind::DocEnd) return HasDocEnd && Slot.Fragment == LineKinds.size();
	// 行単位の配置枠の返戻
	return Slot.Fragment < LineKinds.size() && LineKinds[Slot.Fragment] & 1 << static_cast<uint8_t>(Slot.Kind);
}

/**
 * 物理行の取得関数
 * @return 物理行の並び
 */
std::span<const std::string> CommentBlock::GetLines() const {
	// 物理行の並びの返戻
	return Lines;
}

/**
 * 終端契約の取得関数
 * @return 出力の終端契約（整形仕様 7.4）
 */
const EndingContract &LaidOutCode::GetEnding() const {
	// 終端契約の返戻
	return Ending;
}

/**
 * テキストの位置より後で終わる最初のトークン片の取得関数
 * トークン片の数 P に対し O(log P)
 * @param Offset テキストの位置
 * @return 位置を含むか位置以後に始まる最初のトークン片（無ければ無い）
 */
const CodePiece *LaidOutCode::GetPieceFrom(const uint32_t Offset) const {
	// テキストの位置より後で終わる最初のトークン片の取得
	const std::vector<CodePiece>::const_iterator Found = std::upper_bound(
		Anchors.Pieces.begin(),
		Anchors.Pieces.end(),
		Offset,
		// 位置より後で終わるトークン片を探す比較
		[](const uint32_t Pos, const CodePiece &Piece) -> bool {
			// トークン片の終わりとの比較の返戻
			return Pos < Piece.End;
		}
	);
	// 位置より後で終わる最初のトークン片の返戻
	return Found == Anchors.Pieces.end() ? nullptr : &*Found;
}

/**
 * ========== コメント行の列 ==========
 */
/**
 * コンストラクター
 * @param Src 条件を確かめた物理行の並び
 * @param Dst 記法の成立を確認した配置枠
 * @param NeedsLineEnd 行末を必要とする記法を持つか
 * @param HasLineHeadNotation 行頭で開く記法を持つか
 */
CommentBlock::CommentBlock(
	std::vector<std::string> &&Src,
	const CommentSlotId &Dst,
	const bool NeedsLineEnd,
	const bool HasLineHeadNotation
) : Lines(std::move(Src)), Slot(Dst), NeedsLineEnd(NeedsLineEnd), HasLineHeadNotation(HasLineHeadNotation) {}

/**
 * ========== 確定したコードの出力 ==========
 */
/**
 * インデントを含む行内の範囲の追記関数
 * 共有する本文を繋ぎ直さず，接頭部と本文の必要な範囲を出力先へ直接書く
 * 追記するバイト数 B に対し O(B)
 * @param Offset 行頭からの開始位置
 * @param Size 範囲のバイト数
 * @param Dst 追記先
 * @throws std::bad_alloc 出力先のメモリーを確保出来ない場合
 * @throws std::length_error 出力先の長さが上限を超える場合
 * @throws std::out_of_range 範囲の開始位置が行末を超える場合
 */
void CodeFragment::AppendTo(uint32_t Offset, uint32_t Size, std::string &Dst) const {
	// 接頭部に重なる範囲の追記
	if(Offset < PrefixTabs) {
		const uint32_t Count = std::min(Size, PrefixTabs - Offset);
		Dst.append(Count, '\t');
		Offset += Count;
		Size -= Count;
	}
	// 本文に重なる範囲の追記
	if(Size) Dst.append(Text, Offset - PrefixTabs, Size);
	// 終了
	return;
}

/**
 * 行のテキストを共有するコンストラクター
 * 固定数のメンバーに対し O(1)
 * @param Start テキスト全体の中の行頭
 * @param End テキスト全体の中の行末
 * @param IsBlank 構造から定めた空行か
 * @param Storage 共有する変更不能なテキスト
 * @param PrefixTabs 共有するテキストの前へ加えるタブの数
 */
CodeFragment::CodeFragment(
	const uint32_t Start,
	const uint32_t End,
	const bool IsBlank,
	std::shared_ptr<const std::string> Storage,
	const uint32_t PrefixTabs
) : Start(Start), End(End), IsBlank(IsBlank), Storage(std::move(Storage)), Text(*this->Storage), PrefixTabs(PrefixTabs) {}

/**
 * 断片の読取専用の並びの取得関数
 * @return 行毎の断片（空行を含む）
 */
std::span<const CodeFragment> LaidOutCode::GetFragments() const {
	// 断片の並びの返戻
	return Fragments;
}

/**
 * コードの合計バイト数の取得関数
 * @return 断片と其の間の改行の合計バイト数（終端契約の改行を除く）
 */
size_t LaidOutCode::GetCodeByteCount() const {
	// 合計バイト数の返戻
	return CodeByteCount;
}

/**
 * アンカーと断片の位置表の取得関数
 * @return 配置の段がアンカーの位置と行毎の深さを引く読取専用の位置表
 */
const AnchorPositionMap &LaidOutCode::GetAnchors() const {
	// 位置表の返戻
	return Anchors;
}

/**
 * 統合宣言の各宣言の最初の宣言子の番号の取得関数
 * O(1)
 * @param Node 統合宣言のノード
 * @return 各宣言の最初の宣言子の番号（幅で分けて居なければ空）
 */
std::span<const uint32_t> DeclRowTable::GetRowsOf(const Core::NodeId Node) const {
	// 表の外のノードの返戻
	if(static_cast<size_t>(Node) + 1 >= Starts.size()) return {};
	// ノードの番号の列の範囲の返戻
	return std::span<const uint32_t>(Rows).subspan(Starts[Node], Starts[Node + 1] - Starts[Node]);
}

/**
 * 幅で分けた統合宣言の最後の宣言子の頭のノードの取得関数
 * O(1)
 * @param Node 統合宣言のノード
 * @return 最後の宣言子の頭のノード（幅で分けて居なければ無）
 */
Core::NodeId DeclRowTable::GetLastHeadOf(const Core::NodeId Node) const {
	// 最後の宣言子の頭のノードの返戻
	return GetRowsOf(Node).empty() ? Core::NoNode : Heads[Starts[Node + 1] - 1];
}

/**
 * 位置の字が，補った継続括弧の開きの行末かの判定関数
 * 此の位置から始まる値は，括弧の次の行から始まる
 * トークン片数 P に対し O(log(P + 1))
 * @param Offset テキストの位置
 * @return 補った継続括弧の開きで，行の最後の字なら `true`
 */
bool LaidOutCode::IsContinuationOpen(const uint32_t Offset) const {
	const CodePiece *const Piece = GetPieceFrom(Offset);
	// 補った継続括弧の開きで終わる片の最後の字かの返戻
	return Piece && Offset + 1 == Piece->End && Piece->Shapes & CodePiece::EndsContinuationParen;
}

/**
 * 範囲を閉じる補った継続括弧の行の取得関数（整形仕様 2.3，8.2）
 * 範囲の最後のトークン片か，其の直後のトークン片が，規則から補った継続括弧の閉じである時に，其の閉じの在る断片を返す
 * トークン片の数 P，断片の数 F に対し O(log(P + 1) + log(F + 1))
 * @param Offset 範囲の終わりのテキストの位置
 * @return 閉じの在る断片（補った閉じが続かなければ無い）
 */
std::optional<uint32_t> LaidOutCode::GetContinuationCloseAfter(const uint32_t Offset) const {
	// 範囲の最後のトークン片の探索
	const CodePiece *const End = Anchors.Pieces.data() + Anchors.Pieces.size();
	const CodePiece *Close = Offset ? GetPieceFrom(Offset - 1) : nullptr;
	if(Close && !(Close->Shapes & CodePiece::StartsContinuationClose)) ++Close;
	// 補った閉じの無い事の返戻
	if(!Close || Close == End || !(Close->Shapes & CodePiece::StartsContinuationClose)) return std::nullopt;
	const std::vector<CodeFragment>::const_iterator Next =
	std::ranges::upper_bound(Fragments, Close->Start, {}, &CodeFragment::Start);
	// 閉じの在る断片の返戻
	return static_cast<uint32_t>(Next - Fragments.begin() - 1);
}

/**
 * 埋込の末尾の独立行の深さの取得関数
 * @return 後続の閉タグの行の深さ（埋込以外は無い，閉タグに独立枠が無い子は０）
 */
std::optional<uint32_t> LaidOutCode::GetTailTabs() const {
	// 埋込の末尾の独立行の深さの返戻
	return TailTabs;
}

/**
 * テキストの位置から始まるトークン片の取得関数
 * 出力したトークン片の数 P に対し O(log(P + 1))
 * @param Offset テキストの位置
 * @return 位置から始まるトークン片（無ければ無い）
 */
const CodePiece *LaidOutCode::GetPieceAt(const uint32_t Offset) const {
	// テキストの位置から始まるトークン片の取得
	const CodePiece *const Found = GetPieceFrom(Offset);
	// 位置から始まるトークン片の返戻
	return Found && Found->Start == Offset ? Found : nullptr;
}

/**
 * 後のコードの断片の取得関数
 * 次の非空断片迄の断片数 N に対し O(N)
 * @param Fragment 基準の断片
 * @return 空行を飛ばした次の断片（無ければ断片の数）
 */
uint32_t LaidOutCode::GetNextCodeFragment(uint32_t Fragment) const {
	// 後のコードの断片の取得
	const size_t Count = Fragments.size();
	for(++Fragment; Fragment < Count && Fragments[Fragment].IsBlank;) ++Fragment;
	// 次のコードの断片の返戻
	return static_cast<uint32_t>(std::min<size_t>(Fragment, Count));
}

/**
 * 配置枠の取得関数
 * 置ける零幅の位置にだけ配置枠を与え，空行の断片・差込禁止領域に接する行単位の位置・ノードの出力の端でない文中の位置には与えない
 * 文中の配置枠の数 S に対し O(log(S + 1))
 * @param Kind 配置枠の種類
 * @param Fragment 断片の番号（ドキュメントの末尾では使わない）
 * @param Offset 文中の配置枠のテキストの位置（文中でなければ使わない）
 * @return 配置枠（与えない位置は空）
 */
std::optional<CommentSlotId> CommentSlotTable::Find(
	const CommentSlotKind Kind,
	const uint32_t Fragment,
	const uint32_t Offset
) const {
	// 求める配置枠
	const CommentSlotId Slot{
		Owner,
		Kind == CommentSlotKind::DocEnd ? static_cast<uint32_t>(LineKinds.size()) : Fragment,
		Kind == CommentSlotKind::Inline ? Offset : 0,
		Kind
	};
	// 此の配置に在る場合だけの求めた配置枠の返戻
	return IsOwnedSlot(Slot) ? std::optional<CommentSlotId>(Slot) : std::nullopt;
}

/**
 * コメント行の記法と終端条件の確認関数
 * 物理行の間に在る LF を境界とし，ブロックコメントの深さと埋込ドキュメントの状態を次行へ渡す
 * 原文の先頭か否かで読みが変わる行コメントは，出力の先頭の行で始まる物だけを認める（合成時の記法と出力の位置で読み直した記法を一致させる，整形仕様 8.5）
 * 行の長さの和 N，行数 L，使用可能な記法の登録数 W に対し O(N + L(W + 1))
 * @param Rules 言語の記法の定義
 * @param Lines デコード不要の場合に読む物理行
 * @param Decoded デコードが必要な場合に読む末尾 LF を伴う展開済のテキスト
 * @param IsOutputHead 列の最初の行が出力の先頭か
 * @param NeedsLineEnd 行末を必要とする記法を持つかの格納先
 * @param HasLineHeadNotation 行頭で開く記法を持つかの格納先
 * @return 列全体が其の位置で使用可能なコメント記法だけから成り，開いたブロックコメント・埋込ドキュメントの外に空白だけの行を持たなければ `true`
 */
bool CommentBlock::CanReadNotation(
	const Core::NotationRules &Rules,
	const std::span<const std::string> Lines,
	const std::string_view Decoded,
	const bool IsOutputHead,
	bool &NeedsLineEnd,
	bool &HasLineHeadNotation
) {
	// 行を跨ぐ記法の状態と開始・終端記号
	size_t Depth = 0;
	bool IsEmbedded = false;
	const std::string_view BlockOpener = Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
	std::string_view BlockCloser, EscapedCloser; // 開いた囲みの終端記号 // 終端記号を含み，囲みを閉じない綴り
	constexpr CommentNotation BlockForms[] = {CommentNotation::Block, CommentNotation::ErbCommentTag};
	const std::string_view EmbeddedOpener = Core::CommentRepository::GetOpenerOf(CommentNotation::RubyEmbeddedDocument);
	const std::string_view EmbeddedCloser = Core::CommentRepository::GetCloserOf(CommentNotation::RubyEmbeddedDocument);
	constexpr CommentNotation LineForms[] = {
		CommentNotation::HashBangLine,
		CommentNotation::HashLine,
		CommentNotation::SlashLine,
		CommentNotation::HtmlOpenLine,
		CommentNotation::HtmlCloseLine
	};
	// 元の行又はデコード済の行の順次読取
	for(size_t Next = 0, LineIdx = 0; Rules.ShouldDecodeUnicodeEscapes ? Next < Decoded.size() : Next < Lines.size(); ++LineIdx) {
		// 読取位置を１度だけ進める現在行の取得
		const std::string_view Line = [&] -> std::string_view {
			if(Rules.ShouldDecodeUnicodeEscapes) {
				// デコード済の行の範囲と次の位置の確定
				const size_t End = Decoded.find('\n', Next);
				const std::string_view Text = Decoded.substr(Next, End - Next);
				Next = End + 1;
				// 現在行の返戻
				return Text;
			}
			// 元の物理行の返戻
			return Lines[Next++];
		}();
		if(IsEmbedded) {
			IsEmbedded = !Core::CommentRepository::IsLineHeadWord(Line, EmbeddedCloser);
			continue;
		}
		// 開いたブロックコメントの外の空白だけの行（コメントの本文でも記号でもない空行）の返戻
		if(!Depth && Line.find_first_not_of(" \t") == std::string_view::npos) return false;
		// 各行のコメントの始まりから終わり迄の読取
		for(size_t Pos = 0; Pos < Line.size();) {
			if(Depth) {
				if(Rules.IsBlockCommentNested && Line.substr(Pos).starts_with(BlockOpener)) ++Depth, Pos += BlockOpener.size();
				else if(!EscapedCloser.empty() && Line.substr(Pos).starts_with(EscapedCloser)) Pos += EscapedCloser.size();
				else if(Line.substr(Pos).starts_with(BlockCloser)) --Depth, Pos += BlockCloser.size();
				else ++Pos;
				continue;
			}
			Pos = Line.find_first_not_of(" \t", Pos);
			if(Pos == std::string_view::npos) break;
			const std::string_view Rest = Line.substr(Pos);
			if(
				const CommentNotation *const Opened = std::ranges::find_if(
					BlockForms,
					// 使用可能な囲みの開始記号との照合
					[&Rules, Rest](const CommentNotation Notation) -> bool {
						// 囲みの開始記号との一致の返戻
						return Rules.IsAvailable(Notation) && Rest.starts_with(Core::CommentRepository::GetOpenerOf(Notation));
					}
				); Opened != std::ranges::end(BlockForms)
			) {
				Depth = 1;
				BlockCloser = Core::CommentRepository::GetCloserOf(*Opened);
				EscapedCloser = Core::CommentRepository::GetEscapedCloserOf(*Opened);
				Pos += Core::CommentRepository::GetOpenerOf(*Opened).size();
			} else if(
				Rules.IsAvailable(CommentNotation::RubyEmbeddedDocument) && !Pos &&
				Core::CommentRepository::IsLineHeadWord(Rest, EmbeddedOpener)
			) {
				HasLineHeadNotation = true;
				NeedsLineEnd = true;
				IsEmbedded = true;
				break;
			} else if(
				std::ranges::any_of(
					LineForms,
					// 使用可能な行コメントの開始記号との照合
					[&Rules, Rest](const CommentNotation Notation) -> bool {
						// 行形式の開始記号との一致の返戻
						return Rules.IsAvailable(Notation) && Rest.starts_with(Core::CommentRepository::GetOpenerOf(Notation));
					}
				)
			) {
				// 終端・行連結で本文又は後続コードが変わる列の返戻
				if(!Core::CommentRepository::CanHoldInLineComment(Rules, Rest, true)) return false;
				// 原文の先頭として読んだ記法と，出力の位置で読む記法が異なる列の返戻
				if(
					const bool IsSrcHead = IsOutputHead && !LineIdx && !Pos;
					!IsSrcHead && Core::CommentRepository::NotationOf(Rules, Rest, true) != Core::CommentRepository::NotationOf(Rules, Rest, false)
				) return false;
				NeedsLineEnd = true;
				break;
			// コメントで始まらないテキストの返戻
			} else return false;
		}
	}
	// 全てのコメントが閉じた事の返戻
	return !Depth && !IsEmbedded;
}

/**
 * 確認済の記法を配置枠で使えるかの判定関数
 * 配置先のコード行の長さ N に対し O(N)
 * @param Rules 言語の記法の定義
 * @param Code 配置枠を与えた変更不能なコード
 * @param Slot 所属を確認済の配置枠
 * @param NeedsLineEnd 行末を必要とする記法を持つか
 * @param HasLineHeadNotation 行頭で開く記法を持つか
 * @return 記法の開始・終端条件を配置枠で満たせば `true`
 * @throws std::out_of_range 配置枠の位置がコード行の範囲を超える場合
 */
bool CommentBlock::CanUseSlot(
	const Core::NotationRules &Rules,
	const LaidOutCode &Code,
	const CommentSlotId &Slot,
	const bool NeedsLineEnd,
	const bool HasLineHeadNotation
) {
	// 行頭で開く記法をコード行の末尾へ置かない事の返戻
	if(Slot.Kind == CommentSlotKind::LineEnd && HasLineHeadNotation) return false;
	// 行末を必要とする記法で後続コードを吸わせない事の確認
	if(Slot.Kind == CommentSlotKind::Inline && NeedsLineEnd) {
		const CodeFragment &Row = Code.GetFragments()[Slot.Fragment];
		const std::string_view Tail = Core::CommentRepository::TrimLeadingSeparator(
			Row.Text.substr(std::max(Slot.Offset - Row.Start, Row.PrefixTabs) - Row.PrefixTabs)
		);
		// 後続コードが無いか，コメントを閉じる言語の終端で始まるかの返戻
		return Tail.empty() || !Rules.LineCommentTerminator.empty() && Tail.starts_with(Rules.LineCommentTerminator);
	}
	// 配置出来る記法の返戻
	return true;
}

/**
 * 条件を満たすコメント行の列の構築関数（整形仕様 4.2）
 * 各物理行はコメントの本文又は記号を含み，開いたブロックコメント・埋込ドキュメントの外に空白だけの行を持たず，列の全体が其の言語のコメントだけから成る
 * 行コメントは行末迄，ブロックコメントは閉じる迄（ネストに出来る言語は対を数え）とし，其の外に空白以外を持たない
 * 行の長さの和 N，行数 L，使用可能な記法の登録数 W と文中の配置枠の数 S に対し O(N + L(W + 1) + log(S + 1))
 * @param Rules 言語の記法の定義（コメントのトークンの規則）
 * @param Code 配置枠を与えた変更不能なコード
 * @param Lines 物理行の並び（LF を含まない，言語が本文として保持する CR は含み得る）
 * @param Slot 配置する枠
 * @param IsOutputHead 配置する枠の最初のコメントで，出力の先頭に置くか
 * @return コメント行の列（条件を満たせない場合は空）
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
 */
std::optional<CommentBlock> CommentBlock::Make(
	const Core::NotationRules &Rules,
	const LaidOutCode &Code,
	std::vector<std::string> Lines,
	const CommentSlotId &Slot,
	const bool IsOutputHead
) {
	// 行を持たない列又は此の出力の配置枠でない物の返戻
	if(Lines.empty() || !Code.GetSlots().IsOwnedSlot(Slot)) return std::nullopt;
	// 改行を含む物理行の返戻
	for(const std::string &Line : Lines) if(Line.find('\n') != std::string::npos) return std::nullopt;
	// デコードを必要とする記法だけの連結
	std::string Decoded;
	if(Rules.ShouldDecodeUnicodeEscapes) {
		std::string Joined;
		for(const std::string &Line : Lines) Joined.append(Line).push_back('\n');
		std::optional<std::string> Text = ParseAdapter::DecodeCommentEscapes(Joined);
		// トークンとして不正なエスケープを含む列の返戻
		if(!Text) return std::nullopt;
		Decoded = std::move(*Text);
	}
	bool NeedsLineEnd = false, HasLineHeadNotation = false;
	// 記法又は配置の条件を満たさない列の返戻
	if(
		!CanReadNotation(Rules, Lines, Decoded, IsOutputHead, NeedsLineEnd, HasLineHeadNotation) ||
		!CanUseSlot(Rules, Code, Slot, NeedsLineEnd, HasLineHeadNotation)
	) return std::nullopt;
	// 条件を満たした列の返戻
	return CommentBlock(std::move(Lines), Slot, NeedsLineEnd, HasLineHeadNotation);
}

/**
 * 記法の確認済の条件を別の配置枠へ移す関数
 * 配置計画に属する非空のブロックを受け取り，本文を再読せず確認済の配置先で記法の開始・終端条件だけを確認する
 * 配置先のコード行の長さ N に対し O(N)
 * @param Rules 構築時と同じ言語の記法の定義
 * @param Code 配置先の変更不能なコード
 * @param Dst 配置先のコードが与えた確認済の枠
 * @return 記法の条件を満たす配置枠へ変更出来れば `true`
 * @throws std::out_of_range 配置枠の位置がコード行の範囲を超える場合
 */
bool CommentBlock::IsRebindingSuccessful(const Core::NotationRules &Rules, const LaidOutCode &Code, const CommentSlotId &Dst) {
	// 記法の条件を満たさない配置枠を変更しない事の返戻
	if(!CanUseSlot(Rules, Code, Dst, NeedsLineEnd, HasLineHeadNotation)) return false;
	Slot = Dst;
	// 配置先を変更した事の返戻
	return true;
}

/**
 * 独立行を置く文中の配置枠への変更関数（整形仕様 8.5，同じ行のタグの間に置くコードの無い子の末尾の独立コメント）
 * 最初のコメントの前と各コメントの最後の行の後で行を終え，コメントの行と後続コードを元の行の深さへ置く（コードの断片は変えない）
 * 行の長さの和 N，行数 L，深さ T に対し O(N + LT)
 * @param Dst 配置先のコードが与えた確認済の文中の枠
 * @param Tabs コメントの行と後続コードを置く行の深さ
 * @param IsFirst 配置枠の最初のコメントか（後のコメントは，前のコメントが終えた後続コードの深さの行頭から始まる）
 * @throws std::bad_alloc インデントのメモリーを確保出来ない場合
 * @throws std::length_error インデントを付けた行が保持領域の最大長を超える場合
 */
void CommentBlock::BreakLineAt(const CommentSlotId &Dst, const uint32_t Tabs, const bool IsFirst) {
	// 配置先の変更と，コメントの行と後続コードの行頭のインデントの追加
	Slot = Dst;
	for(size_t Idx = IsFirst ? 0 : 1; Idx < Lines.size(); ++Idx) Lines[Idx].insert(0, Tabs, '\t');
	Lines.emplace_back(Tabs, '\t');
	// 終了
	return;
}

/**
 * 確認済の配置枠と一致するかの判定関数
 * @param Dst 配置先の枠
 * @return 確認済の配置枠と同じ場合 `true`
 */
bool CommentBlock::CanPlaceAt(const CommentSlotId &Dst) const {
	// 確認済の配置枠との一致の返戻
	return Slot.Owner == Dst.Owner && Slot.Fragment == Dst.Fragment && Slot.Offset == Dst.Offset && Slot.Kind == Dst.Kind;
}

/**
 * 割当の追加関数
 * 格納済の割当数 C に対し償却 O(1)，領域の伸長時 O(C)
 * @param Slot 配置枠
 * @param Comment コメント行の列
 * @param Record 元の記録の識別子
 * @return 確認済の非空のブロックを此の計画の配置枠へ追加出来れば `true`
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 */
bool CommentPlacementPlan::IsInsertionSuccessful(
	const CommentSlotId &Slot,
	CommentBlock &&Comment,
	const CommentRecordId &Record
) {
	// 所有者・配置枠の不一致又は空のブロックの返戻
	if(Slot.Owner != Owner || Comment.GetLines().empty() || !Comment.CanPlaceAt(Slot)) return false;
	// 物理行と其の間の改行，独立した行を区切る改行の計上
	const std::span<const std::string> Lines = Comment.GetLines();
	CommentByteCount += Lines.size() - 1;
	for(const std::string &Line : Lines) CommentByteCount += Line.size();
	if(Slot.Kind != CommentSlotKind::Inline && Slot.Kind != CommentSlotKind::LineEnd) ++CommentByteCount;
	Insertions.push_back({Slot, std::move(Comment), Record});
	CommentByteCount += Insertions.back().ShouldBreakBefore(Insertions.size() > 1 ? &Insertions.end()[-2] : nullptr);
	// 追加した事の返戻
	return true;
}

/**
 * 出力コメントの合計バイト数の取得関数
 * @return コメント行と其の区切の改行の合計バイト数（ドキュメントの末尾の行の前の改行を含む）
 */
size_t CommentPlacementPlan::GetCommentByteCount() const {
	// 合計バイト数の返戻
	return CommentByteCount;
}

/**
 * 最終テキストの行頭の位置表の取得関数
 * @return 配置の確定時に作った位置表
 */
const Core::OutputLineTable &CommentPlacementPlan::GetLineTable() const {
	// 位置表の返戻
	return LineStarts;
}

/**
 * 割当の読取専用の並びの取得関数
 * @return 割当の並び（同じ配置枠では並びの順に出力する）
 */
std::span<const CommentInsertion> CommentPlacementPlan::GetInsertions() const {
	// 割当の並びの返戻
	return Insertions;
}
