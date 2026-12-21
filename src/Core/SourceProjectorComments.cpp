#include "SourceProjector.hpp"
#include "CommentRepository.hpp"
#include "DocCommentReader.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include "../Profile/GrammarProfile.hpp"
#include "../Profile/ReadingRules.hpp"
#include "../Util/CharClass.hpp"
#include "../Util/CommentNormalizer.hpp"
#include "../Util/Parallel.hpp"
#include "../Util/ParseAdapter.hpp"
#include "../Util/ParsedTree.hpp"
#include "../Util/TextEdit.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <memory_resource>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace Core {
	/**
	 * ========== 構文とコメントの分離 ==========
	 * 構文の末尾が空の波括弧の本体かの判定関数
	 * 末尾へ辿る子の数の和 C に対し O(C)
	 * @param Src 投影する構文木
	 * @param Node 節又は其の所有構文
	 * @return 最後の本体が構文の内容を持たなければ `true`
	 */
	bool SourceProjector::HasEmptyFinalBody(const ::ParsedTree &Src, TSNode Node) {
		// コメントを除く末尾の本体の探索
		while(!ts_node_is_null(Node)) {
			// コメントを除く最後の子と，其の前の開波括弧・内容の有無
			TSNode Last {};
			bool HasOpen = false, HasContent = false;
			ForEachChild(
				Node,
				[&Src, &Last, &HasOpen, &HasContent](const TSNode Child) -> void {
					// コメントを除く前後の子の更新
					if(!Src.Is(Child, Role::Comment)) {
						if(!ts_node_is_null(Last)) (Src.Is(Last, Role::OpeningBraceToken) ? HasOpen : HasContent) = true;
						Last = Child;
					}
					// 終了
					return;
				}
			);
			// 空の本体かの返戻
			if(Src.Is(Last, Role::ClosingBraceToken)) return HasOpen && !HasContent;
			Node = Last;
		}
		// 最後の本体を持たない事の返戻
		return false;
	}

	/**
	 * 括弧・ブロックの所有構文の取得関数
	 * 開括弧で始まる構文は文を並べるコンテナーでない親（ブロックを持つ呼出等のラッパー）を，其れ以外は構文自身を所有構文とする
	 * O(1)
	 * @param Src 投影する構文木
	 * @param Node 括弧・ブロック又は本体を直に持つ構文
	 * @param Parent 構文の親
	 * @return 所有構文
	 */
	TSNode SourceProjector::GetBlockOwner(const ::ParsedTree &Src, const TSNode Node, const TSNode Parent) {
		// 持主の構文の返戻
		return IsOpenBracketChar(Src[Src.GetStart(Node)]) && !ts_node_is_null(Parent) && !Src.Is(Parent, Role::StmtHost) ?
		Parent :
		Node;
	}

	/**
	 * 出力の行に文・見出として残らない子（空文・コメント・後送された本文・文の区切）かの判定関数
	 * O(1)
	 * @param Src 投影する構文木
	 * @param Node 判定する子
	 * @return 行に残らない子か
	 */
	bool SourceProjector::IsDetached(const ::ParsedTree &Src, const TSNode Node) {
		// 行に残らない子である事の返戻
		return Src.Is(Node, Role::EmptyStmt) || Src.Is(Node, Role::Comment) || Src.Is(Node, Role::DeferredLiteralBody) ||
		Src.Is(Node, Role::StmtTerminatorToken);
	}

	/**
	 * アンカー毎のコメントの検索関数
	 * アンカーの数 A に対し期待 O(1)，最悪 O(A + 1)
	 * @param AttachedByNode 参照する表（先行又は末尾）
	 * @param Node 対象のアンカー
	 * @param ShouldFind 識別子の表を引く必要が有るか
	 * @return 紐付いたコメントの列（無ければ共有の空列）
	 */
	const std::vector<CommentRecord> &SourceProjector::CommentSeparation::FindAttached(
		const std::unordered_map<const void *, std::vector<CommentRecord>> &AttachedByNode,
		const TSNode Node,
		const bool ShouldFind
	) {
		// 未紐付の時に返戻する共有の空列
		static constexpr std::vector<CommentRecord> Empty;
		// 記録番号で未紐付と確定した列の返戻
		if(!ShouldFind) return Empty;
		const std::unordered_map<const void *, std::vector<CommentRecord>>::const_iterator Iter = AttachedByNode.find(Node.id);
		// アンカーに紐付いたコメントの返戻
		return Iter == AttachedByNode.end() ? Empty : Iter->second;
	}

	/**
	 * 位置を含む分離したコメントの除く範囲の取得関数（整形仕様 8.1）
	 * 分離範囲の数 R に対し O(log(R + 1))
	 * @param Pos 原文の位置
	 * @return 位置を含む除く範囲（無ければ `nullptr`）
	 */
	const SourceProjector::CommentSeparation::Range *SourceProjector::CommentSeparation::FindSeparation(const uint32_t Pos) const {
		// 位置より後に始まる最初の範囲
		const std::vector<Range>::const_iterator After = std::upper_bound(
			Separations.begin(),
			Separations.end(),
			Pos,
			[](const uint32_t At, const Range &Candidate) -> bool {
				// 範囲が位置より後に始まるかの返戻
				return At < Candidate.Begin;
			}
		);
		// 位置より前に始まる範囲が無い場合の返戻
		if(After == Separations.begin()) return nullptr;
		const Range &Prev = *std::prev(After);
		// 位置を含む直前の範囲の返戻
		return Pos < Prev.End ? &Prev : nullptr;
	}

	/**
	 * アンカーへのコメントの紐付関数
	 * 初回の番号列の確保はノード数 N に対し O(N)，紐付はアンカー数 A に対し期待償却 O(log(A + 1))，最悪 O(N + A + C + 1)（既存記録数 C）
	 * @param Src アンカーの記録番号を所有する同じ世代の解析結果
	 * @param Node 対象のアンカー
	 * @param IsLeading 先行コメントか（偽は末尾コメント）
	 * @param Comment 紐付けるコメント
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range アンカーの記録番号が同じ世代の列の範囲外の場合
	 */
	void SourceProjector::CommentSeparation::Attach(
		const ::ParsedTree &Src,
		const TSNode Node,
		const bool IsLeading,
		CommentRecord &&Comment
	) {
		// アンカーの位置への記録の追加
		(IsLeading ? LeadingByNode : TrailingByNode)[Node.id].push_back(std::move(Comment));
		AttachedStartBytes.insert(ts_node_start_byte(Node));
		// 表の世代と番号が確定したアンカーだけを直接照会の対象にする
		if(const ParsedChild *const Record = Src.FindRecordedNode(Node); Src.HasRecordedRelations() && Record) {
			if(AttachmentsByRelation.empty()) AttachmentsByRelation.resize(Src.GetRelationCount());
			AttachmentsByRelation.at(Record->Relation) |= IsLeading ? 1 : 2;
		} else HasUnindexedAttachments = true;
		// 終了
		return;
	}

	/**
	 * 先行コメント取得関数
	 * アンカーの数 A に対し期待 O(1)，最悪 O(A + 1)
	 * @param Node 対象ノード
	 * @return 紐付けられたコメント列（無ければ空リストへの参照）
	 */
	const std::vector<CommentRecord> &SourceProjector::CommentSeparation::GetLeading(const TSNode Node) const {
		// 先行の表からの検索の返戻
		return FindAttached(LeadingByNode, Node);
	}

	/**
	 * 記録番号で未紐付の表の検索を省く先行コメント取得関数
	 * 未紐付なら O(1)，紐付済なら表の検索と同じ
	 * @param Node 同じ木で記録したアンカー
	 * @return 紐付けられたコメント列（無ければ共有の空列）
	 * @throws std::out_of_range アンカーの記録番号が同じ世代の列の範囲外の場合
	 */
	const std::vector<CommentRecord> &SourceProjector::CommentSeparation::GetLeading(const ParsedChild &Node) const {
		// 番号の無いアンカーが在る場合と紐付済の場合だけ識別子で検索する
		return FindAttached(
			LeadingByNode,
			Node.Node,
			HasUnindexedAttachments || !AttachmentsByRelation.empty() && AttachmentsByRelation.at(Node.Relation) & 1
		);
	}

	/**
	 * 末尾コメント取得関数
	 * アンカーの数 A に対し期待 O(1)，最悪 O(A + 1)
	 * @param Node 対象ノード
	 * @return 紐付けられたコメント列（無ければ空リストへの参照）
	 */
	const std::vector<CommentRecord> &SourceProjector::CommentSeparation::GetTrailing(const TSNode Node) const {
		// 末尾の表からの検索の返戻
		return FindAttached(TrailingByNode, Node);
	}

	/**
	 * 記録番号で未紐付の表の検索を省く末尾コメント取得関数
	 * 未紐付なら O(1)，紐付済なら表の検索と同じ
	 * @param Node 同じ木で記録したアンカー
	 * @return 紐付けられたコメント列（無ければ共有の空列）
	 * @throws std::out_of_range アンカーの記録番号が同じ世代の列の範囲外の場合
	 */
	const std::vector<CommentRecord> &SourceProjector::CommentSeparation::GetTrailing(const ParsedChild &Node) const {
		// 番号の無いアンカーが在る場合と紐付済の場合だけ識別子で検索する
		return FindAttached(
			TrailingByNode,
			Node.Node,
			HasUnindexedAttachments || !AttachmentsByRelation.empty() && AttachmentsByRelation.at(Node.Relation) & 2
		);
	}

	/**
	 * 範囲内紐付コメント有無の判定関数
	 * 紐付けたコメントの開始位置の数 C に対し O(log(C + 1))
	 * @param From 範囲開始（含む）
	 * @param To 範囲終了（含まず）
	 * @return 範囲内に紐付済コメントが有る場合 `true`
	 */
	bool SourceProjector::CommentSeparation::HasAttachedCommentInRange(const uint32_t From, const uint32_t To) const {
		// 範囲内の最初のコメント位置の探索
		const std::set<uint32_t>::const_iterator Iter = AttachedStartBytes.lower_bound(From);
		// 範囲に紐付済のアンカーが在るかの返戻
		return Iter != AttachedStartBytes.end() && *Iter < To;
	}

	/**
	 * 分離したコメントのノードかの判定関数（整形仕様 8.1）
	 * 分離範囲の数 R に対し O(log(R + 1))
	 * @param Src 解析結果
	 * @param Node ノード
	 * @return アンカーへ紐付けて原文のテキストから除くコメントのノードなら `true`
	 */
	bool SourceProjector::CommentSeparation::IsSeparatedComment(const ::ParsedTree &Src, const TSNode Node) const {
		// 分離したコメントの始まりに一致するコメントのノードかの返戻
		return Src.Is(Node, Role::Comment) &&
		std::binary_search(SeparatedStarts.begin(), SeparatedStarts.end(), ts_node_start_byte(Node));
	}

	/**
	 * 分離したコメントを除く範囲の中の位置かの判定関数（整形仕様 8.1）
	 * 分離範囲の数 R に対し O(log(R + 1))
	 * @param Pos 原文の位置
	 * @return アンカーへ紐付けて原文のテキストから除く範囲の中なら `true`
	 */
	bool SourceProjector::CommentSeparation::IsSeparatedAt(const uint32_t Pos) const {
		// 除く範囲の有無の返戻
		return FindSeparation(Pos);
	}

	/**
	 * 融合する前後のトークンの境界へ置き直す分離したコメントかの判定関数（整形仕様 5.3.3，8.5.3）
	 * 分離範囲の数 R に対し O(log(R + 1))
	 * @param Comment 分離したコメントのノード
	 * @return コメントを含む除く範囲が，繋がると融合する前後のトークンの境界なら `true`
	 */
	bool SourceProjector::CommentSeparation::IsJointSeparated(const TSNode Comment) const {
		// コメントの分離範囲の取得
		const Range *const Found = FindSeparation(ts_node_start_byte(Comment));
		// 範囲が融合する境界かの返戻
		return Found && Found->IsJoint;
	}

	/**
	 * 分離したコメントを除いた範囲のテキストの合成関数（整形仕様 5.3，8.1）
	 * 除く範囲を跡へ補う区切へ置き換え，範囲の端に掛かる除く範囲は範囲の内側だけを除き，残る原文の連続した断片を其の儘追加関数へ渡す
	 * 範囲の長さ N と除く範囲の数 K に対し O(N + log(K + 1))
	 * @param From 範囲の始まり
	 * @param To 範囲の終わり
	 * @param Fragment 連続した断片（テキストと始まりと終わり）の追加関数
	 * @return 分離したコメントを除いたテキスト
	 * @throws std::bad_alloc 合成するテキストのメモリーを確保出来ない場合
	 * @throws std::length_error 合成するテキストが格納先の上限を超える場合
	 */
	template<class Append> std::string SourceProjector::CommentSeparation::JoinFragments(
		const uint32_t From,
		const uint32_t To,
		Append &&Fragment
	) const {
		// コメントを除いたテキストの格納先
		std::string Text;
		// 空の範囲の返戻
		if(To <= From) return Text;
		std::vector<Range>::const_iterator Found = std::upper_bound(
			Separations.begin(),
			Separations.end(),
			From,
			[](const uint32_t Pos, const Range &Candidate) -> bool {
				// 範囲が位置より後に終わるかの返戻
				return Pos < Candidate.End;
			}
		);
		// 分離範囲を含まない物は，断片の結果を其の儘返す
		if(Found == Separations.end() || Found->Begin >= To) {
			Fragment(Text, From, To);
			// 連続した断片の返戻
			return Text;
		}
		Text.reserve(To - From);
		uint32_t Cursor = From;
		for(; Found != Separations.end() && Found->Begin < To; ++Found) {
			Fragment(Text, Cursor, std::max(Found->Begin, From));
			// 範囲の内側に収まる除く範囲だけが跡へ区切を補う（行頭からの行の区切は前の改行が既に表す為に補わない）
			if(Found->Begin >= From && Found->End <= To && !(Found->Separator == "\n" && Text.ends_with('\n'))) {
				Text.append(Found->Separator);
			}
			Cursor = std::min(Found->End, To);
		}
		Fragment(Text, Cursor, To);
		// 分離したコメントを除いたテキストの返戻
		return Text;
	}

	/**
	 * 分離したコメントを除いた範囲のテキストの取得関数（整形仕様 5.3，8.1）
	 * 分離範囲数 R，対象内の範囲数 K，原文と区切の総バイト数 N に対し O(log(R + 1) + K + N)
	 * @param Src 原文
	 * @param From 範囲の始まり
	 * @param To 範囲の終わり
	 * @return 分離したコメントを除いたテキスト
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::string SourceProjector::CommentSeparation::BuildSeparatedText(
		const std::string &Src,
		const uint32_t From,
		const uint32_t To
	) const {
		// 原文の断片を其の儘繋いだテキストの返戻
		return JoinFragments(
			From,
			To,
			[&Src](std::string &Text, const uint32_t Begin, const uint32_t End) -> void {
				// 原文の断片のコピー
				Text.append(Src.data() + Begin, End - Begin);
				// 終了
				return;
			}
		);
	}

	/**
	 * 分離したコメントを除き，解析の準備が除いた字と置き換えた字を断片毎に原文のバイトへ戻した範囲のテキストの取得関数（整形仕様 5.4）
	 * 断片の各位置の前で除いた字（行継続・Unicode のエスケープ等）を其の位置へ戻し，同じ位置の字を２度戻さない
	 * 置き換えた字が退避したコメントの原文に重なるかは，入力のバイト毎のマーカーを最初の照会で１度だけ作って照会する
	 * 分離範囲数 R，対象内の範囲数 K，範囲の長さ L，位置の逆変換の費用 Q，置き換えた字の原文の長さの和 C に対し O(log(R + 1) + K + L Q + C)（マーカーを作る初回は入力長 N と退避したコメントの原文の長さの和 Bc を加え O(N + Bc)）
	 * @param Src コメントを分離した解析結果
	 * @param Input 準備前の入力
	 * @param From 範囲の始まり
	 * @param To 範囲の終わり
	 * @param Restored 除いた字を戻した位置（戻した位置を加える）
	 * @param EscapedBytes 退避したコメントの原文のバイトのマーカー（空なら最初の照会で作る）
	 * @return 分離したコメントを除き，準備が除いた字と置き換えた字を戻したテキスト
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::string SourceProjector::CommentSeparation::BuildInputText(
		const ::ParsedTree &Src,
		const std::string_view Input,
		const uint32_t From,
		const uint32_t To,
		std::unordered_set<uint32_t> &Restored,
		std::vector<bool> &EscapedBytes
	) const {
		// 入力の範囲が退避したコメントの原文と重なるか（マーカーは最初の照会で作る）
		const auto IsEscapedInput = [&Src, Input, &EscapedBytes](const uint32_t Start, const uint32_t End) -> bool {
			if(EscapedBytes.empty()) {
				EscapedBytes.resize(Input.size());
				for(const EscapedComment &Escaped : Src.EscapedComments) if(Escaped.InputRange) {
					const size_t Last = std::min<size_t>(Escaped.InputRange->second, EscapedBytes.size());
					for(size_t Pos = Escaped.InputRange->first; Pos < Last; ++Pos) EscapedBytes[Pos] = true;
				}
			}
			// 範囲の原文のバイトに退避したコメントの物が在るかの返戻
			return std::find(EscapedBytes.begin() + Start, EscapedBytes.begin() + End, true) != EscapedBytes.begin() + End;
		};
		// 断片の各位置の前で除いた字と置き換えた字を戻した断片の追記
		const auto Fragment =
		[&Src, Input, &Restored, &IsEscapedInput](std::string &Text, const uint32_t Begin, const uint32_t End) -> void {
			const uint32_t First = std::max<uint32_t>(Begin, 1);
			// 直前の字から断片の終わり迄の長さを準備と修復が変えない断片の其の儘の追記
			if(End < First || Src.OffsetInInput(End) - Src.OffsetInInput(First - 1) == End - First + 1) {
				Text.append(Src.data() + Begin, End - Begin);
				// 編集の無い断片の終了
				return;
			}
			Text.append(Src.data() + Begin, First - Begin);
			// 置き換えた字の原文をコピーし終えた位置（同じ編集の新しい字は同じ原文の範囲を指す為，１度だけコピーする）
			uint32_t Copied = 0;
			for(uint32_t Pos = First; Pos <= End; ++Pos) {
				// 準備が記録した編集で，直前の字の原文の終わりと其の位置の原文の始まりの間で除いた字（行継続・Unicode のエスケープ等）
				if(
					const uint32_t Before = Src.OffsetInInput(Pos, true), After = Src.OffsetInInput(Pos);
					Before < After && After <= Input.size() && Restored.insert(Pos).second
				) Text.append(Input.substr(Before, After - Before));
				if(Pos == End) continue;
				// 準備と修復が記録した編集で置き換えた字と補った字（退避したコメントの跡を除く）の原文の範囲（補った字は空）
				const uint32_t CharStart = Src.OffsetInInput(Pos), CharEnd = Src.OffsetInInput(Pos + 1, true);
				if(
					CharStart <= CharEnd && CharEnd <= Input.size() && (CharEnd - CharStart != 1 || Input[CharStart] != Src[Pos]) &&
					!IsEscapedInput(CharStart, CharEnd)
				) {
					if(CharStart >= Copied) Text.append(Input.substr(CharStart, CharEnd - CharStart));
					Copied = std::max(Copied, CharEnd);
				} else Text.push_back(Src[Pos]);
			}
			// 終了
			return;
		};
		// 空の範囲は其の位置の前で除いた字だけを戻す
		if(From == To) {
			std::string Text;
			Fragment(Text, From, To);
			// 其の位置の前で除いた字の返戻
			return Text;
		}
		// 準備の編集を断片毎に戻して繋いだテキストの返戻
		return JoinFragments(From, To, Fragment);
	}

	/**
	 * 分離したコメントを除き断片毎にデコードした範囲のテキストの取得関数（整形仕様 5.2，5.6）
	 * 解析用の置換とマーカーは，コメントを除いて不連続に為った断片毎にデコードし，断片を跨いで位置を推定しない
	 * 分離範囲数 R，対象内の範囲数 K，デコードと追記の総費用 Q に対し O(log(R + 1) + K + Q)
	 * @param Src コメントを分離した解析結果
	 * @param From 範囲の始まり
	 * @param To 範囲の終わり
	 * @return 分離したコメントを除き本来のトークンへ戻したテキスト
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::string SourceProjector::CommentSeparation::GetDecodedText(
		const ::ParsedTree &Src,
		const uint32_t From,
		const uint32_t To
	) const {
		// 復元データもマーカーも無い本文の，断片の一時コピーを作らず合成したテキストの返戻
		if(Src.GetLexemeRestorations().empty() && !Src.AnalysisMark) return BuildSeparatedText(Src, From, To);
		// 断片毎にデコードして繋いだテキストの返戻
		return JoinFragments(
			From,
			To,
			[&Src](std::string &Text, const uint32_t Begin, const uint32_t End) -> void {
				// 解析用の保護をデコードした断片の追記
				const std::string_view Fragment(Src.data() + Begin, End - Begin);
				const std::vector<LexemeRestoration> &Restorations = Src.GetLexemeRestorations();
				if(
					const std::vector<LexemeRestoration>::const_iterator First = std::lower_bound(
						Restorations.cbegin(),
						Restorations.cend(),
						Begin,
						[](const LexemeRestoration &Record, const uint32_t Pos) -> bool {
							// 断片より前に在る復元の開始かの返戻
							return Record.Start < Pos;
						}
					); (First == Restorations.cend() || First->Start >= End) &&
					(!Src.AnalysisMark || Fragment.find(Src.AnalysisMark) == std::string_view::npos)
				) {
					Text.append(Fragment);
					// デコードするデータの無い断片の終了
					return;
				}
				std::string Decoded = ParseAdapter::DecodeLexeme(Src, std::string(Fragment), Begin);
				if(Text.empty()) Text = std::move(Decoded);
				else Text.append(Decoded);
				// 終了
				return;
			}
		);
	}

	/**
	 * 埋込ドキュメントの解析用マーカーの除去関数
	 * 終端記号の最初の字の後へ挟んだマーカーだけを除き，本文を其の場で詰める
	 * 本文のバイト数 B に対し O(B)（終端記号の長さは固定）
	 * @param Text マーカーを挟んだ埋込ドキュメント
	 * @param Marker 解析の為に挟んだ制御文字
	 * @throws std::bad_alloc 照合する終端記号のメモリーを確保出来ない場合
	 * @throws std::length_error 照合する終端記号の長さが文字列の上限を超える場合
	 */
	void SourceProjector::RestoreEmbeddedDoc(std::string &Text, const unsigned char Marker) {
		// 埋込ドキュメントの終端の復元
		const std::string_view Closer = CommentRepository::GetCloserOf(CommentNotation::RubyEmbeddedDocument);
		const std::string Escaped = std::string(1, Closer.front()) + static_cast<char>(Marker) + std::string(Closer.substr(1));
		// 書込位置は読取位置を越えず，未読の照合対象を保つ
		size_t Write = 0;
		for(size_t Read = 0; Read < Text.size();) {
			size_t Skip = 1;
			if(Text[Read] == Escaped.front()) {
				size_t Matched = 1;
				while(Matched < Escaped.size() && Matched < Text.size() - Read) {
					if(Text[Read + Matched] != Escaped[Matched]) break;
					++Matched;
				}
				if(Matched == Escaped.size()) Skip = 2;
			}
			if(Write != Read) Text[Write] = Text[Read];
			++Write;
			Read += Skip;
		}
		Text.resize(Write);
		// 終了
		return;
	}

	/**
	 * 原文からコメントを分離してアンカーへ紐付ける投影関数（整形仕様 4.1，8.1）
	 * コメントノードを直前／直後の名前付非コメントノードに紐付け，原文を解析し直さずに本文から除く範囲と跡へ補う区切を記録する
	 * ソース長 N，ノード数 V，コメント数 K，アンカー判定・本文正規化の総費用 A に対し平均 O(N + V + K * log(K + 1) + A)
	 * @param Src 投影するソース（書き換えない）
	 * @param Input 保護範囲を含む入力
	 * @return アンカーへ紐付けたコメントと本文から除く範囲・跡へ補う区切（投影の間だけ持つ）
	 * @throws FormatLimitExceeded コメントの記法又は構文上の所属を確定出来ない場合（フォーマッターの不具合），又は解析が時間の上限を超える場合
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 収集するテキスト又は記録の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
	 * @throws ProcessingInterrupted 処理の中断を要求された場合
	 * @throws std::system_error 並列処理のスレッドを開始出来ない場合
	 */
	SourceProjector::CommentSeparation SourceProjector::SeparateComments(const ::ParsedTree &Src, const ParseInput &Input) {
		// 分離結果と入力条件の準備
		CommentSeparation Result;
		// 未解析ソースと，コメントがドキュメントの内容であるソースの分離の無い結果の返戻
		if(!Src.IsParsed() || Src.GetReading().HasCommentDocContent) return Result;
		// ノードにもトークンの隙間にもコメントが無く，退避したコメントも無ければ分離は不要
		const std::vector<::ParsedTree::CommentSpan> &CommentSpans = Src.GetCommentSpans();
		const ::ParsedTree::CommentFacts &Facts = *Src.Syntax.Comments;
		// ノード・隙間・退避の何れにもコメントが無い場合の返戻
		if(Facts.Nodes.empty() && Facts.Ranges.empty() && Src.EscapedComments.empty()) return Result;
		const SyntaxRules &Rules = Src.GetRules();
		const ReadingRules &Reading = Src.GetReading();
		// コメントの本文が解析用の置換（プリプロセッサーの復元，処理系が受理する NUL）を持ち得るか
		const bool HasCommentRestorations = (Reading.HasPreprocMacros || Reading.CanCommentNul) && Src.HasCodeTextDecoding();
		// Ruby の埋込ドキュメントの本文の `=end` へ解析の為に挟んだマーカー（整形仕様 5.2，挟んで居なければ無い）
		const unsigned char DocMarker =
		Rules.Notation.IsAvailable(CommentNotation::RubyEmbeddedDocument) ? Src.GetAnalysisMark() : '\0';
		// PHP の閉タグの後の地の文の始まり（其の中のパーサーがコメントと読んだテキストは地の文の儘保つ，整形仕様 5.6）
		const uint32_t BodyEnd = ParseAdapter::GetOuterTextBounds(Src).second;
		// 保護本文の外で構文木が失ったコメントを，分離済の範囲として読み捨てない
		size_t ProtectedIdx = 0;
		for(const ::ParsedTree::CommentFacts::Range &Range : Facts.Ranges) {
			if(!Range.IsGap || Range.At >= BodyEnd) continue;
			while(ProtectedIdx < Input.ProtectedRanges.size() && Input.ProtectedRanges[ProtectedIdx].second <= Range.Start) ++ProtectedIdx;
			if(
				ProtectedIdx < Input.ProtectedRanges.size() && Input.ProtectedRanges[ProtectedIdx].first <= Range.Start &&
				Range.End <= Input.ProtectedRanges[ProtectedIdx].second
			) continue;
			throw FormatLimitExceeded("a parser omitted a comment between syntax nodes", FailureReason::FormatterDefect);
		}
		// 前後のトークンへ密着するコメントを内側に持つ構文毎の付け替え先と，其の構文を囲む文の単位の性質
		struct GluedPlace {
			TSNode Anchor {}; // 此の構文の中のコメントの付け替え先（無ければ付け替えない）
			bool IsBeforeBody = false; // 単位の最後の名前付の子である本体の前へ置くか
			bool HasInterpolation = false; // 子の間の原文の間隙を値の本文として保つ補間を単位が子に持つか
		};
		// 本体の節の文の有無と，節の前で行に残る最後の兄弟
		struct SectionFact {
			TSNode Boundary {}; // 節の前の兄弟の内，行に残らない子（空文・コメント・後送された本文・文の区切）を除く最後の物
			bool HasStmt = false; // 節に文（行に残る名前付の子）が在るか
		};
		// 末尾の子を辿った最初の行に残らない子から前の兄弟へ遡った，行に残る子
		struct TrailingRun {
			TSNode Stmt {}; // 遡って最初に在った行に残る子（無ければ空）
			bool IsDetachedEnd = false; // 末尾の子を辿った先が行に残らない子か
			bool IsAcrossDeferred = false; // 遡る間に後送された本文（ヒアドキュメントの本体）を越えたか
		};
		// 最後の子・ラッパーの降下先・空の末尾の本体の判定の再利用表
		struct LineScan {
			std::pmr::monotonic_buffer_resource Storage; // 再利用表をスレッド毎に一括で解放するメモリー
			std::pmr::unordered_map<const void *, TSNode> LastChild { &Storage }; // コメントでない最後の名前付子
			std::pmr::unordered_map<const void *, TSNode> TrailingDescent { &Storage }; // 閉トークンを持たない式の末尾のアンカー
			std::pmr::unordered_map<const void *, std::pair<TSNode, uint16_t>> Descent { &Storage }; // ラッパーから降りたアンカーと越えた無名トークンの数
			std::pmr::vector<std::pair<TSNode, uint16_t>> DescentPath { &Storage }; // 降りたラッパーと其の手前迄に越えた無名トークンの数
			std::pmr::unordered_map<const void *, bool> EmptyFinalBodies { &Storage }; // 所有構文毎の末尾の本体が空か
			std::pmr::unordered_map<const void *, bool> OpaqueErrors { &Storage }; // 最外のエラー毎のコメント以外の空白でないテキストの有無
			std::pmr::unordered_map<const void *, GluedPlace> GluedPlaces { &Storage }; // 密着したコメントを内側に持つ構文毎の付け替え先
			std::pmr::unordered_map<const void *, std::pair<TSNode, TSNode>> SelectorRules { &Storage }; // 構文毎の本体の並びの内側で最も近いセレクターの並びの親の規則と其の並び
			std::pmr::unordered_map<const void *, ::ParsedTree::SpacedInfixReach> SpacedInfixReaches { &Storage }; // 構文毎の中置の字の規則が及ぶ位置の事実
			std::pmr::unordered_map<const void *, std::pair<TSNode, TSNode>> HeadSections { &Storage }; // 子毎の末尾の子を辿った最も深い本体の節（無ければ其の子）と其の親
			std::pmr::unordered_map<const void *, SectionFact> SectionFacts { &Storage }; // 本体の節毎の文の有無と前の境界
			std::pmr::unordered_map<const void *, TrailingRun> TrailingRuns { &Storage }; // 行に残る子毎の末尾の子から遡った行に残る子
		};
		// コメント本文の削除範囲
		struct DeleteRange {
			uint32_t Begin;
			uint32_t End;
			bool IsJoinable = false; // 改行を含んでも跡に改行を残さないコメントか（JS / TS は文の中の物，Go，Swift は無い，其の他の言語は全て）
			bool IsSpaceLike = false; // 空白と同じに読まれるコメントか（Sass はセレクターの中のコメントを子孫結合子の空白と読む）
			bool IsEmpty = false; // 記録せずに除く本文の無い囲みだけか
			bool IsJoint = false; // 除くと前後のトークンが融合し，又は演算子の読みが変わる境界の物か
			bool DoesCommentReadAsSpace = false; // コメントの端を空白と同じに読む境界の物か
			bool DoesSpaceChangeSign = false; // 空白で表すと加減算・符号の字の読みが変わる境界の物か
		};
		// アンカーの確定後に取り込むコメントの保留記録
		struct Pending {
			uint32_t CommentStart; // コメントの原文の開始位置
			TSNode Anchor {}; // アンカーのノード
			CommentRecord Comment;
			uint32_t CommentEnd = 0; // 原文の終端位置（０は開始位置とアンカーから求める）
			bool ShouldNormalizeLeading = false; // 原文で独立コメントだったか（グループの統合条件に使う）
			bool IsGapBefore = false; // 直前のコメントとの間が空白だけか
		};
		// 同じ親の前後の名前付非コメント子と祖先側の前後の再利用情報（１度控えて並列収集中は読取専用とし，兄弟・祖先の再照会に依る３乗費用を回避）
		struct Neighbors {
			TSNode Prev;
			TSNode Next;
			TSNode OuterPrev; // 親から遡った直前の名前付非コメントのノード
			TSNode OuterNext;
			TSNode ParentPrev;
			TSNode ParentNext;
			TSNode Following; // 後に続く最初のコメントでない子（トークンを含み，親の中に無ければコメントと共に終わる祖先の後に続く物）
			bool IsAfterOpener;
			bool IsAfterCloser;
			bool IsAfterToken;
			uint16_t UnnamedBefore; // 親の中の前の名前無のトークンの数（数の上限で飽和，以下同じ）
			uint16_t UnnamedAfterPrev; // `Prev` との間の名前無のトークンの数
			uint16_t UnnamedToNext; // `Next` との間の名前無のトークンの数
			uint16_t HiddenToNext; // `Next` との間の文法が子に出さない隠れたトークンの数（エラーを含む親の読み飛ばしたトークンは数えない）
			bool IsCommentOnlyExpr; // 名前付子がコメントだけの式ラッパーか（親の走査で１度確定）
			TSNode ImmediatePrev; // 直前の子（トークンとコメントを含む）
			TSNode ImmediateNext; // 直後の子（トークンとコメントを含む）
			TSNode KeptPrev; // 名前付の行に残らない子（空文・コメント・後送された本文・文の区切）を飛ばした直前の子（名前無のトークンを含む）
			TSNode KeptNext; // 名前付の行に残らない子を飛ばした直後の子
			TSNode HeadPrev; // コメントを飛ばした直前の子
			TSNode HeadNext; // 行に残らない子を飛ばした直後の子
			TSNode RunStmt; // `Prev`（無ければ `OuterPrev`）から行に残らない子を前の兄弟へ遡った最初の行に残る子
			bool IsRunAcrossDeferred; // `RunStmt` 迄に後送された本文を越えたか
			bool HasStmtBefore; // 前に文（行に残る名前付の子）が在るか
		};
		// 並列処理前の隣接関係確定と各スレッドからの読取専用化
		std::pmr::monotonic_buffer_resource AdjacencyStorage;
		std::pmr::unordered_map<const void *, Neighbors> Adjacent(&AdjacencyStorage);
		// 位置表と，コメントを持つ祖先は並列処理前の共通走査が確定した結果を共有する
		const std::pmr::unordered_set<const void *> &ParentsWithComments = Facts.Parents;
		// 祖先経路と最後の子を再利用し，コメントの保留分・削除範囲をスレッド別に収集
		const auto LastChildOf = [&Src](const TSNode Node, LineScan &Memo) -> TSNode {
			// 非コメント末尾子の取得と保持
			const std::pair<std::pmr::unordered_map<const void *, TSNode>::iterator, bool> Entry = Memo.LastChild.try_emplace(Node.id);
			if(Entry.second) for(const ParsedChild &Child : Src.GetChildrenOf(Node)) {
				if(ts_node_is_named(Child.Node) && !Src.Is(Child.Node, Role::Comment)) Entry.first->second = Child.Node;
			}
			// コメントでない最後の名前付の子の返戻
			return Entry.first->second;
		};
		// 文の並びの本体の節（`then`，`do`，定義・ブロックの本体）かの判定
		const auto IsBodySection = [&Src](const TSNode Node) -> bool {
			// 文の並びの本体の節である事の返戻
			return !ts_node_is_null(Node) && ts_node_is_named(Node) && Src.Is(Node, Role::StmtSeq);
		};
		// 子の末尾の子を辿った最も深い本体の節（無ければ其の子）と其の親を子毎に１度求めて再利用する（辿った子は何れも元の子と同じ位置で終わる）
		const auto HeadSectionOf =
		[&Src, &IsBodySection](const TSNode Before, const TSNode Parent, LineScan &Memo) -> std::pair<TSNode, TSNode> {
			// 空の子の返戻
			if(ts_node_is_null(Before)) return { Before, Parent };
			const std::pair<std::pmr::unordered_map<const void *, std::pair<TSNode, TSNode>>::iterator, bool> Entry =
			Memo.HeadSections.try_emplace(Before.id, Before, Parent);
			if(Entry.second) for(TSNode Last = Before; ts_node_is_named(Last);) {
				const std::span<const ParsedChild> Children = Src.GetChildrenOf(Last);
				if(Children.empty()) break;
				const TSNode Owner = Last;
				Last = Children.back().Node;
				if(IsBodySection(Last)) Entry.first->second = { Last, Owner };
			}
			// 最も深い本体の節又は元の子と其の親の返戻
			return Entry.first->second;
		};
		// 本体の節の文の有無と節の前で行に残る最後の兄弟を節毎に１度求めて再利用する（親の子の並びを１度だけ辿る）
		const auto SectionFactOf = [&Src](const TSNode Section, const TSNode Parent, LineScan &Memo) -> const SectionFact & {
			const std::pair<std::pmr::unordered_map<const void *, SectionFact>::iterator, bool> Entry =
			Memo.SectionFacts.try_emplace(Section.id);
			if(Entry.second) {
				SectionFact &Fact = Entry.first->second;
				for(const ParsedChild &Child : Src.GetChildrenOf(Section)) if(ts_node_is_named(Child.Node) && !IsDetached(Src, Child.Node)) {
					Fact.HasStmt = true;
					break;
				}
				// 親の子の並びの中の節の位置と，其の前の行に残らない子を除く最後の兄弟
				const std::span<const ParsedChild> Siblings = Src.GetChildrenOf(Parent);
				size_t At = 0;
				while(At < Siblings.size() && !ts_node_eq(Siblings[At].Node, Section)) ++At;
				size_t Pos = At < Siblings.size() ? At : 0;
				while(Pos && IsDetached(Src, Siblings[Pos - 1].Node)) --Pos;
				if(Pos) Fact.Boundary = Siblings[Pos - 1].Node;
			}
			// 節の事実の返戻
			return Entry.first->second;
		};
		// 行に残る子の末尾の子を辿った最初の行に残らない子から前の兄弟へ遡った，行に残る子を子毎に１度求めて再利用する
		const auto TrailingRunOf = [&Src](const TSNode Prev, LineScan &Memo) -> const TrailingRun & {
			const std::pair<std::pmr::unordered_map<const void *, TrailingRun>::iterator, bool> Entry =
			Memo.TrailingRuns.try_emplace(Prev.id);
			if(Entry.second) {
				TrailingRun &Run = Entry.first->second;
				// 末尾の子の探索（終端のトークンで閉じる構文は其のトークンで止まる）
				TSNode Stmt = Prev, Owner {};
				while(!ts_node_is_null(Stmt) && !IsDetached(Src, Stmt) && ts_node_is_named(Stmt)) {
					const std::span<const ParsedChild> Children = Src.GetChildrenOf(Stmt);
					if(Children.empty()) break;
					Owner = Stmt;
					Stmt = Children.back().Node;
				}
				Run.IsDetachedEnd = IsDetached(Src, Stmt);
				// 末尾の子から行に残らない子を前の兄弟へ遡った行に残る子の探索
				if(Run.IsDetachedEnd) {
					const std::span<const ParsedChild> Siblings = Src.GetChildrenOf(Owner);
					size_t Pos = Siblings.size();
					for(; Pos && IsDetached(Src, Siblings[Pos - 1].Node); --Pos) {
						Run.IsAcrossDeferred = Run.IsAcrossDeferred || Src.Is(Siblings[Pos - 1].Node, Role::DeferredLiteralBody);
					}
					if(Pos) Run.Stmt = Siblings[Pos - 1].Node;
				}
			}
			// 遡った結果の返戻
			return Entry.first->second;
		};
		// 密着したコメントの付け替え先を祖先毎に控え，其の祖先を内側に持つ後のコメントと共有する（各祖先の子と兄弟は１度だけ読む）
		// 補間を子に持つ単位は子の間の空白を値の本文として残す為，コメントを含む構文を内側から辿り後に閉じ・区切・本体が続く最初の物の後とする
		const auto GluedPlaceOf = [&Src](const std::span<const TSNode> Ancestors, LineScan &Memo) -> const GluedPlace & {
			// 答の控えの無い祖先を，控えの在る物又は単位・本体の並び迄上る（根は単位に為らない）
			size_t Top = Ancestors.size() - 1;
			while(
				!Memo.GluedPlaces.contains(Ancestors[Top].id) && Top > 1 && !Src.Is(Ancestors[Top], Role::ScopeBody) &&
				!Src.Is(Ancestors[Top - 1], Role::ScopeBody)
			) --Top;
			if(
				const std::pair<std::pmr::unordered_map<const void *, GluedPlace>::iterator, bool> Entry =
				Memo.GluedPlaces.try_emplace(Ancestors[Top].id);
				Entry.second
			) {
				GluedPlace &Place = Entry.first->second;
				if(const TSNode Unit = Ancestors[Top]; !Src.Is(Unit, Role::ScopeBody)) {
					// 子の間の原文の間隙を値の本文として保つ補間を子に持つか（パーサーが補間と読んだ子と，括弧と読んだ値の位置の補間の子）と最後の名前付の子
					TSNode Last {};
					for(const ParsedChild &Child : Src.GetChildrenOf(Unit)) if(Child.IsNamed) {
						Last = Child.Node;
						Place.HasInterpolation = Place.HasInterpolation || Src.Is(Last, Role::StrInterpolation) || Src.IsRestoredInterpolation(Last);
					}
					Place.IsBeforeBody = !ts_node_is_null(Last) && Src.Is(Last, Role::ScopeBody);
					Place.Anchor = Place.IsBeforeBody ? Last : Place.HasInterpolation ? TSNode{} : Unit;
				}
			}
			// 内側の祖先の答を外側から順に，親の答と後に続く兄弟から求める
			for(size_t Up = Top + 1; Up < Ancestors.size(); ++Up) {
				GluedPlace Place = Memo.GluedPlaces.at(Ancestors[Up - 1].id);
				// 補間を子に持ち本体を持たない単位の中だけ，後に閉じ・区切・本体が続く構文が付け替え先を内側へ移す
				if(Place.HasInterpolation && !Place.IsBeforeBody) {
					const std::span<const ParsedChild> Siblings = Src.GetChildrenOf(Ancestors[Up - 1]);
					// コメントを除いた後の兄弟
					const ParsedChild *Following = Src.FindRecordedNode(Ancestors[Up]) + 1;
					while(Following != Siblings.data() + Siblings.size() && Src.Is(Following->Node, Role::Comment)) ++Following;
					if(Following != Siblings.data() + Siblings.size()) {
						const unsigned char Lead = static_cast<unsigned char>(Src.data()[Src.GetStart(Following->Node)]);
						if(Src.Is(Following->Node, Role::ScopeBody) || !Following->IsNamed && (IsCloseBracketChar(Lead) || IsListSeparatorChar(Lead))) {
							Place.Anchor = Ancestors[Up];
						}
					}
				}
				Memo.GluedPlaces.try_emplace(Ancestors[Up].id, Place);
			}
			// コメントの親の答の返戻
			return Memo.GluedPlaces.at(Ancestors.back().id);
		};
		// 本体の並びの内側で最も近いセレクターの並び（自身を含み，根の物は規則を持たない）の親の規則と其の並びを祖先毎に控え，後のコメントと共有する
		const auto SelectorRuleOf =
		[&Src](const std::span<const TSNode> Ancestors, LineScan &Memo) -> const std::pair<TSNode, TSNode> & {
			// 答の控えの無い祖先を，控えの在る物又はセレクターの並び・本体の並び・根迄上る
			size_t Top = Ancestors.size() - 1;
			while(
				Top && !Memo.SelectorRules.contains(Ancestors[Top].id) && !Src.Is(Ancestors[Top], Role::SelectorList) &&
				!Src.Is(Ancestors[Top], Role::ScopeBody)
			) --Top;
			if(
				const std::pair<std::pmr::unordered_map<const void *, std::pair<TSNode, TSNode>>::iterator, bool> Entry =
				Memo.SelectorRules.try_emplace(Ancestors[Top].id);
				Entry.second && Src.Is(Ancestors[Top], Role::SelectorList)
			) Entry.first->second = { Top ? Ancestors[Top - 1] : TSNode{}, Ancestors[Top] };
			// 内側の祖先の親の答の継承
			for(size_t Up = Top + 1; Up < Ancestors.size(); ++Up) {
				Memo.SelectorRules.try_emplace(Ancestors[Up].id, Memo.SelectorRules.at(Ancestors[Up - 1].id));
			}
			// コメントの親の答の返戻
			return Memo.SelectorRules.at(Ancestors.back().id);
		};
		// 中置の字の規則が及ぶ位置の事実を祖先毎に控え，其の祖先を内側に持つ後のコメントと共有する（呼出毎の実引数の判定を１度に限る）
		const auto SpacedInfixReachOf =
		[&Src](const std::span<const TSNode> Ancestors, LineScan &Memo) -> ::ParsedTree::SpacedInfixReach {
			// 答の控えの在る最も内側の祖先の次の位置
			size_t Top = Ancestors.size();
			while(Top && !Memo.SpacedInfixReaches.contains(Ancestors[Top - 1].id)) --Top;
			::ParsedTree::SpacedInfixReach Reach =
			Top ? Memo.SpacedInfixReaches.at(Ancestors[Top - 1].id) : ::ParsedTree::SpacedInfixReach{};
			// 内側の祖先の答を外側から順に親の答から求めて控える
			for(size_t Up = Top; Up < Ancestors.size(); ++Up) {
				Reach = Src.GetSpacedInfixReach(Ancestors[Up], Reach);
				Memo.SpacedInfixReaches.try_emplace(Ancestors[Up].id, Reach);
			}
			// コメントの親の答の返戻
			return Reach;
		};
		// 保護範囲で本文を確定するエラーのノード（其の範囲の外のコメントは通常の分離へ渡す）
		std::unordered_set<const void *> RangedErrors;
		for(const TSNode Node : Input.ProtectedErrors) RangedErrors.insert(Node.id);
		// 保護範囲の中に在り，分離せず不透明な本文へ保持するコメント（入力の末尾迄の閉じないコメント等）か
		const auto IsInProtectedRange = [&Src, &Input](const TSNode Node) -> bool {
			const std::pair<uint32_t, uint32_t> Bounds = Src.GetCommentRangeOf(Node);
			const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Protected = std::upper_bound(
				Input.ProtectedRanges.begin(),
				Input.ProtectedRanges.end(),
				std::pair<uint32_t, uint32_t>(Bounds.first, UINT32_MAX)
			);
			// 本文の終わり迄を含む保護範囲が在るかの返戻
			return Bounds.first < Bounds.second && Protected != Input.ProtectedRanges.begin() &&
			Bounds.second <= std::prev(Protected)->second;
		};
		// 投影するエラーのノード（独立した単位を残す時は其の単位の内側の物）か
		// 保護範囲を持つエラーのノードは其の範囲が本文を確定し，独立した最上位の単位を残す時は単位の外を保護範囲が確定する為，エラー領域に数えない
		const auto IsProjectedError = [&Src, &Input, &RangedErrors](const TSNode Node) -> bool {
			// エラーでないノードと保護範囲を持つエラーのノードの返戻
			if(!Src.Is(Node, Role::Error) || RangedErrors.contains(Node.id)) return false;
			// 独立した単位を残さない時の返戻
			if(Input.IndependentUnits.empty()) return true;
			// ノードの始まり以前に始まる最後の独立した単位の次
			const std::vector<TSNode>::const_iterator Unit = std::upper_bound(
				Input.IndependentUnits.begin(),
				Input.IndependentUnits.end(),
				Src.GetStart(Node),
				[&Src](const uint32_t Pos, const TSNode Independent) -> bool {
					// 位置より後で始まる単位かの返戻
					return Pos < Src.GetStart(Independent);
				}
			);
			// 独立した単位の内側の物かの返戻
			return Unit != Input.IndependentUnits.begin() && Src.GetEnd(*std::prev(Unit)) >= Src.GetEnd(Node);
		};
		// 祖先の最外の投影するエラーがコメント以外に空白でないテキストを持つか（空白だけの読めない領域に接するコメントは領域の内部に数えない）
		const auto IsInOpaqueError = [&Src, &Input](const TSNode Outer, LineScan &Memo) -> bool {
			// エラーの外のコメントの返戻
			if(ts_node_is_null(Outer)) return false;
			const std::pair<std::pmr::unordered_map<const void *, bool>::iterator, bool> Entry = Memo.OpaqueErrors.try_emplace(Outer.id);
			if(Entry.second) Entry.first->second = HasCodeText(Src, Src.GetStart(Outer), Src.GetEnd(Outer), Input.UnclosedTail);
			// 不透明な本文を持つエラーの内部かの返戻
			return Entry.first->second;
		};
		// コメント毎のアンカーと除去範囲の決定
		const auto ProcessComment = [
			&Src,
			&Input,
			DocMarker,
			BodyEnd,
			HasCommentRestorations,
			&Adjacent,
			&CommentSpans,
			&LastChildOf,
			&IsBodySection,
			&HeadSectionOf,
			&SectionFactOf,
			&TrailingRunOf,
			&GluedPlaceOf,
			&SelectorRuleOf,
			&SpacedInfixReachOf,
			&IsInOpaqueError,
			&Rules,
			&Reading
		](
			const TSNode Node,
			const std::span<const TSNode> Ancestors,
			const TSNode OuterError,
			std::vector<Pending> &PendingList,
			std::vector<DeleteRange> &DeleteRanges,
			std::vector<uint32_t> &Separated,
			LineScan &LastScan
		) -> void {
			// 親と祖父（根の直下のコメントは祖父を持たず，根其の物のコメントは親も持たない）
			const TSNode NodeParent = Ancestors.empty() ? TSNode{} : Ancestors.back();
			// コメントの祖父ノード
			const TSNode NodeGrandparent = Ancestors.size() > 1 ? Ancestors[Ancestors.size() - 2] : TSNode{};
			// コメントを含む原文
			const std::string &Self = Src;
			// 本文の範囲（末尾の改行とエラー回復で頭へ付いた空白を除く）
			const std::pair<uint32_t, uint32_t> CommentBounds = Src.GetCommentRangeOf(Node);
			const uint32_t TokenStart = CommentBounds.first, TextEnd = CommentBounds.second;
			// 本文の無いノードと，PHP の本体の外の地の文の中のテキストを扱わない事の終了
			if(TokenStart >= TextEnd || TokenStart >= BodyEnd) return;
			// 解析不能領域の内部のコメントは不透明な本文へ保持する
			const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Protected = std::upper_bound(
				Input.ProtectedRanges.begin(),
				Input.ProtectedRanges.end(),
				std::pair<uint32_t, uint32_t>(TokenStart, UINT32_MAX)
			);
			// 不透明な本文と，エラー領域の内部（通常のアンカーへ移さず原文の間隙と共に保つ，整形仕様 5.4）のコメントを分離しない事の返戻
			if(
				Protected != Input.ProtectedRanges.begin() && TextEnd <= std::prev(Protected)->second || IsInOpaqueError(OuterError, LastScan)
			) return;
			// 以下の何れの経路も本文を原文のテキストから除き，投影は此のノードを読み飛ばす
			Separated.push_back(ts_node_start_byte(Node));
			// 同じ親の直前・直後の名前付非コメント子と，同じ親に無ければ親から遡った隣接と行頭のコメントか（控えた物を引く）
			const std::pmr::unordered_map<const void *, Neighbors>::const_iterator Neighbor = Adjacent.find(Node.id);
			const Neighbors Nearby = Neighbor == Adjacent.end() ? Neighbors{} : Neighbor->second;
			// 原文の連続領域
			const char *const SelfData = Self.data();
			const uint32_t SelfSize = static_cast<uint32_t>(Self.size());
			// 括弧・ブロックの所有構文の取得（ラッパーは祖父，直置のブロックは自身，括弧を直に持つ構文は親）
			const auto BlockOwner = [&] -> TSNode {
				// 持主の構文の返戻
				return GetBlockOwner(Src, NodeParent, NodeGrandparent);
			};
			// 語だけの `then`，`do`（空の本体），又は其れで終わる節か
			const auto DoesEndWithEmptyKeywordBody = [&Src](const TSNode Node) -> bool {
				// 所有構文の末尾の子の取得
				const std::span<const ParsedChild> Children = Src.GetChildrenOf(Node);
				const TSNode Last = Children.empty() ? TSNode{} : Children.back().Node;
				// 空の本体か其れで終わる節かの返戻
				return Src.Is(Node, Role::TransparentSection) && !ts_node_named_child_count(Node) ||
				!ts_node_is_null(Last) && Src.Is(Last, Role::TransparentSection) && !ts_node_named_child_count(Last);
			};
			// 畳んで空に為る末尾の本体を持つ所有構文
			const auto EmptyClauseOwner = [&] -> TSNode {
				// 空の本体を所有する構文の取得
				const TSNode Owner = BlockOwner();
				const std::pair<std::pmr::unordered_map<const void *, bool>::iterator, bool> Entry =
				LastScan.EmptyFinalBodies.try_emplace(Owner.id);
				if(Entry.second) Entry.first->second = HasEmptyFinalBody(Src, Owner);
				// 空の末尾の本体を持つ所有構文の返戻
				return Entry.first->second ? Owner : TSNode{};
			};
			// 本体の節の始まりの行末コメントの見出の境界（整形仕様 8.1.1，8.5.3）
			// 語で閉じるブロックを持つ言語の文の並びの本体の節の中で前に文が無い物と，文の無い本体の節の直前・直後の物を見出の行末の物とし，見出の境界が在るコード行の行末へ置く
			// 直前の兄弟が終端のトークンで閉じずに本体の節で終わる構文（`rescue`, `when`, `in`, `elsif` の節）なら，末尾の子を辿った最も深い本体の節を直前の物とする
			// 文は文の並びの名前付の子とし，空文・コメント・文の区切と開始行から後送された本文（ヒアドキュメントの本体）は数えない
			// 境界は節の前の兄弟の内，行に残らない子を除く最後の物（名前付の見出の部分が無ければ開始のトークン `do`，`{`）とし，当たらなければ空のノードとする
			// 兄弟の事実は親毎の１度の走査で控え，節の事実は節毎に１度求める為，コメント毎に O(1)
			const auto BodyHeadBoundary = [&] -> TSNode {
				// 語で閉じるブロックを持たない場合の返戻
				if(!Src.GetReading().HasKeywordClosedBlocks) return TSNode{};
				// 本体の節の中で前に文が無い物の，節の前の境界の返戻
				if(IsBodySection(NodeParent)) {
					return Nearby.HasStmtBefore ? TSNode{} : SectionFactOf(NodeParent, NodeGrandparent, LastScan).Boundary;
				}
				// 直前・直後の本体の節（直前を優先）と其の親
				const std::pair<TSNode, TSNode> Before = HeadSectionOf(Nearby.HeadPrev, NodeParent, LastScan);
				const std::pair<TSNode, TSNode> Section = IsBodySection(Before.first) ?
				Before :
				IsBodySection(Nearby.HeadNext) ? std::pair(Nearby.HeadNext, NodeParent) : std::pair(TSNode{}, TSNode{});
				// 直前・直後が本体の節でない場合の返戻
				if(ts_node_is_null(Section.first)) return TSNode{};
				// 節の文の有無と前の境界
				const SectionFact &Fact = SectionFactOf(Section.first, Section.second, LastScan);
				// 文の無い本体の節の前の境界の返戻
				return Fact.HasStmt ? TSNode{} : Fact.Boundary;
			};
			// 行末コメントの直前の兄弟（整形仕様 8.1.1，8.2）
			// 後送された本文（ヒアドキュメントの本体）は開始の行の後の行へ出て終端の行で終わり，終端の行の行末のコメントは終端を変える為，本文を開始した行の行末の物の直前の兄弟は本文を開始した文とする
			// 直前の兄弟又は其の末尾の子を辿った最初の行に残らない子から前の兄弟へ遡り，後送された本文を越えたか，コメントの直後の兄弟が後送された本文なら，最初の行に残る兄弟を返す
			// 直前の兄弟から遡る結果は親毎の１度の走査で控え，末尾の子を辿る結果は子毎に１度求める為，コメント毎に O(1)
			const auto TrailingPrev = [&](const TSNode Prev) -> TSNode {
				// 直前の兄弟が行に残らない子なら控えた結果，其れ以外は末尾の子を辿った結果
				const TrailingRun Run =
				IsDetached(Src, Prev) ? TrailingRun{ Nearby.RunStmt, true, Nearby.IsRunAcrossDeferred } : TrailingRunOf(Prev, LastScan);
				// 行に残らない子で終わらない直前の兄弟の返戻
				if(!Run.IsDetachedEnd) return Prev;
				// 本文を開始した文又は直前の兄弟の返戻
				return (Run.IsAcrossDeferred || Src.Is(Nearby.ImmediateNext, Role::DeferredLiteralBody)) && !ts_node_is_null(Run.Stmt) ?
				Run.Stmt :
				Prev;
			};
			// 原文でのコメントの種類（コメントの分離と `KindOf` で同じ規則を使う）
			bool IsAtLineStart = false;
			uint32_t AfterComments;
			const CommentKind Classified = Src.ClassifyComment(CommentSpans, TokenStart, TextEnd, &IsAtLineStart, &AfterComments);
			// 同じ行で続く保護単位のコメントの形の不正な構文はコードの為，其の前のコメントを文中のコメントとする（解析用に補った改行は原文の行を分けない，整形仕様 8.1）
			CommentKind Kind = Classified;
			if(Classified != CommentKind::Inline && !ts_node_is_null(Nearby.Next) && Src.Is(Nearby.Next, Role::Comment)) {
				const std::string_view Gap = std::string_view(Self).substr(TextEnd, Src.GetStart(Nearby.Next) - TextEnd);
				size_t Break = Gap.find('\n');
				while(
					Break != std::string_view::npos &&
					std::binary_search(Src.GetInsertedBreaks().begin(), Src.GetInsertedBreaks().end(), TextEnd + Break)
				) Break = Gap.find('\n', Break + 1);
				if(Break == std::string_view::npos) Kind = CommentKind::Inline;
			}
			// 行頭に在っても後ろに同じ行のコードが続くコメントは其のコードの説明の為，行内のコメントとして後ろの要素へ紐付ける
			const bool IsLeading = Kind == CommentKind::OwnLine, IsInline = Kind == CommentKind::Inline;
			// 原文から除く範囲の終端
			uint32_t DeleteEnd = TextEnd;
			if(IsLeading && DeleteEnd < Self.size() && Self[DeleteEnd] == '\n') ++DeleteEnd;
			CommentRecord Attach;
			// 解析用に置換した範囲を戻し，記法と本文で同じ復元済のテキストを使う
			Attach.Text.assign(Src.data() + TokenStart, TextEnd - TokenStart);
			if(HasCommentRestorations) Attach.Text = ParseAdapter::DecodeLexeme(Src, std::move(Attach.Text), TokenStart);
			const std::string_view Raw(Attach.Text);
			// 記号と本文の境界を決める記法（整形仕様 4.2，5.3，原文の記号の形だけを表す）
			Attach.Notation = CommentRepository::NotationOf(Rules.Notation, Raw, !TokenStart);
			CommentRepository::AttachRules(Rules.Notation, Attach);
			// 空白が意味を持つ文法の本文の無い囲み（記録せずに除き，除いた跡の区切は前後のトークンから決める，整形仕様 5.3.3，8.6）
			const size_t Opener = CommentRepository::GetOpenerOf(Attach.Notation).size();
			const size_t Closer = CommentRepository::GetCloserOf(Attach.Notation).size();
			const bool IsEmptyBlock = Rules.IsWhitespaceSemantic && CommentRepository::IsBlockNotation(Attach.Notation) && (
				Raw.size() <= Opener + Closer ||
				Raw.substr(Opener, Raw.size() - Opener - Closer).find_first_not_of(" \t\r\n\f") == std::string_view::npos
			);
			// Ruby の埋込ドキュメントの本文へ解析の為に挟んだマーカーを除き，本文を原文へ戻す (`ParseAdapter::EscapeRubyEmbeddedDoc`)
			if(DocMarker && Raw.starts_with(CommentRepository::GetOpenerOf(CommentNotation::RubyEmbeddedDocument))) {
				RestoreEmbeddedDoc(Attach.Text, DocMarker);
			}
			// 独立コメントの先行紐付の既定値
			Attach.Placement.Side = IsLeading ? CommentPlacement::Before : CommentPlacement::After;
			// 原文での種別（整形仕様 8.5 に従い整形の間中保持する，所属から組み直すと種別の意味を変えた時に静かにずれる）
			Attach.Kind = Kind;
			// 後段で付ける原文順
			Attach.OriginalOrder = 0;
			// 直前・直後の兄弟（無ければ親から遡った直前・直後の兄弟）
			const TSNode PrevOrOuter = ts_node_is_null(Nearby.Prev) ? Nearby.OuterPrev : Nearby.Prev;
			const TSNode NextOrOuter = ts_node_is_null(Nearby.Next) ? Nearby.OuterNext : Nearby.Next;
			// 子文字列境界を保つコメントだけの JSX 式ラッパーのアンカー化
			if(Nearby.IsCommentOnlyExpr) {
				Attach.Placement.Side = CommentPlacement::Before;
				PendingList.push_back({ TokenStart, NodeParent, std::move(Attach), TextEnd, IsLeading });
				// ラッパー内本文の除去範囲
				DeleteRanges.push_back({ TokenStart, TextEnd });
				// 最終出力時にラッパー内へ戻すコメント本文だけを分離した事の終了
				return;
			}
			// セレクターコメントの規則前への移動と CSS / SCSS の空白の意味・数値と単位の境界の保持
			// 除くと前後のトークンが融合し，又は演算子の読みが変わる境界の物は其の境界へ空白を挟まずに置く（整形仕様 5.3.3，8.5.3）
			// 出力で其の側の密着を保つ演算子の直前・直後に密着した物も，其の境界へ空白を挟まずに置く（括弧の中の元の位置，整形仕様 8.2，8.5.3）
			// 左の被演算子と，原文で直後に続く中置式の演算子の間の物か
			const bool IsBeforeOperator =
			IsNamedNode(Nearby.Prev) && !ts_node_is_null(Nearby.Following) && !IsNamedNode(Nearby.Following) &&
			Src.GetStart(Nearby.Following) == AfterComments && Src.Is(NodeParent, Role::AdjacencySensitiveInfix) && TokenStart;
			// 其の演算子が出力で前に空白を置く物か（前の原文の密着を保つ演算子でない，トークン間空白仕様 1.2，3.3）
			const bool IsOperatorSpacedBefore =
			IsBeforeOperator && [&Src, &Rules, &Nearby, &SpacedInfixReachOf, &LastScan, Ancestors] -> bool {
				const std::string_view Operator = Src.GetView(Nearby.Following);
				// 左へ密着して後置へ読める字の演算子の返戻
				if(Operator.empty() || Rules.AttachedOperatorPrefixChars.find(Operator.front()) != std::string_view::npos) return false;
				// 両側の空白を要する字でない演算子か，其の字の演算子で中置の字の規則が及ばず前後へ空白を置く位置かの返戻
				return Operator.size() != 1 || Rules.SpacedInfixChars.find(Operator.front()) == std::string_view::npos ||
				!Rules.SpacedInfixCallees.empty() && !SpacedInfixReachOf(Ancestors, LastScan).IsInScope;
			}();
			// 原文で直後にコメントが続く中置式の演算子（コメントが演算子と右の被演算子の間に無ければ空）
			const TSNode PrecedingOperator = IsNamedNode(Nearby.Next) && TokenStart && Src.Is(NodeParent, Role::AdjacencySensitiveInfix) ?
			[&Src, NodeParent, TokenStart] -> TSNode {
				// コメントの直前で終わる名前無のトークンの返戻
				for(const ParsedChild &Child : Src.GetChildrenOf(NodeParent)) if(!Child.IsNamed && Src.GetEnd(Child.Node) == TokenStart) {
					return Child.Node;
				}
				// 演算子の後に無い事の返戻
				return {};
			}() :
			TSNode{};
			// 其の演算子が出力で後に空白を置く物か（後の原文の密着を保つ演算子でない，トークン間空白仕様 1.2，3.3）
			const bool IsOperatorSpacedAfter = !ts_node_is_null(PrecedingOperator) &&
			[&Src, &Rules, &SpacedInfixReachOf, &LastScan, Ancestors, PrecedingOperator, SelfData] -> bool {
				const std::string_view Operator = Src.GetView(PrecedingOperator);
				const uint32_t OperatorStart = Src.GetStart(PrecedingOperator);
				// 前だけを空白で区切ると中置と確定しない字の，前に空白の在る演算子の返戻
				if(
					Operator.size() == 1 && OperatorStart && std::isspace(static_cast<unsigned char>(SelfData[OperatorStart - 1])) &&
					Rules.PrefixFormInfixChars.find(Operator.front()) != std::string_view::npos
				) return false;
				// 両側の空白を要する字でない演算子か，其の字の演算子で中置の字の規則が及ばず前後へ空白を置く位置かの返戻
				return Operator.size() != 1 || Rules.SpacedInfixChars.find(Operator.front()) == std::string_view::npos ||
				!Rules.SpacedInfixCallees.empty() && !SpacedInfixReachOf(Ancestors, LastScan).IsInScope;
			}();
			bool IsJoint = false, DoesJointFuse = false;
			if(Rules.IsWhitespaceSemantic) {
				// 空白を挟まずに続くコメントを越えた前後の位置（コメントを除くと直接接するトークンの端）
				uint32_t JointStart = TokenStart, JointEnd = TextEnd;
				for(bool IsExtended = true; IsExtended;) {
					IsExtended = false;
					const std::vector<::ParsedTree::CommentSpan>::const_iterator Ending = std::lower_bound(
						CommentSpans.begin(),
						CommentSpans.end(),
						JointStart,
						[](const ::ParsedTree::CommentSpan &Span, const uint32_t Pos) -> bool {
							// 位置より前で終わるコメントかの返戻
							return Span.End < Pos;
						}
					);
					if(Ending != CommentSpans.end() && Ending->End == JointStart && Ending->Start < JointStart) {
						JointStart = Ending->Start;
						IsExtended = true;
					}
					const std::vector<::ParsedTree::CommentSpan>::const_iterator Starting = std::lower_bound(
						CommentSpans.begin(),
						CommentSpans.end(),
						JointEnd,
						[](const ::ParsedTree::CommentSpan &Span, const uint32_t Pos) -> bool {
							// 位置より前で始まるコメントかの返戻
							return Span.Start < Pos;
						}
					);
					if(Starting != CommentSpans.end() && Starting->Start == JointEnd && Starting->End > JointEnd) {
						JointEnd = Starting->End;
						IsExtended = true;
					}
				}
				// 前後のトークンへ密着するか
				const bool IsJointGlued =
				IsInline && JointStart && JointEnd < SelfSize && !std::isspace(static_cast<unsigned char>(SelfData[JointStart - 1])) &&
				!std::isspace(static_cast<unsigned char>(SelfData[JointEnd]));
				// 除くと前後のトークンが融合し，又は演算子の読みが変わる物か
				DoesJointFuse = IsJointGlued && (
					SyntaxRules::CanFuseDimensionTokens(SelfData[JointStart - 1], std::string_view(Self).substr(JointEnd)) ||
					Rules.DoesCommentSeparateSpacedInfix && Src.Is(NodeParent, Role::AdjacencySensitiveInfix) && (
						Rules.SpacedInfixChars.find(SelfData[JointStart - 1]) != std::string_view::npos ||
						Rules.SpacedInfixChars.find(SelfData[JointEnd]) != std::string_view::npos
					) && SpacedInfixReachOf(Ancestors, LastScan).IsInScope
				);
				IsJoint = DoesJointFuse || IsJointGlued && !IsEmptyBlock &&
				(IsBeforeOperator && !IsOperatorSpacedBefore || !ts_node_is_null(PrecedingOperator) && !IsOperatorSpacedAfter);
				// セレクターの並びの祖先と其の親の規則（無ければ空）
				const std::pair<TSNode, TSNode> Selectors =
				Ancestors.empty() ? std::pair<TSNode, TSNode>() : SelectorRuleOf(Ancestors, LastScan);
				// Sass が空白と読む物を除き，融合する境界の物はセレクターの中でも其の境界へ置く
				if(const TSNode Rule = Selectors.first; !ts_node_is_null(Rule) && (!IsJoint || Reading.CanSelectorCommentActAsSpace)) {
					IsJoint = false;
					DeleteRanges.push_back({ TokenStart, TextEnd, false, Reading.CanSelectorCommentActAsSpace, IsEmptyBlock });
					// 本文の無い囲みを除いた場合の終了
					if(IsEmptyBlock) return;
					// セレクターコメントの保留情報
					Pending Entry;
					Entry.CommentStart = TokenStart;
					Entry.CommentEnd = TextEnd;
					Entry.ShouldNormalizeLeading = IsLeading;
					// 行末の物はセレクターの並びの終わる行の行末，其の他は規則の前（規則の前の行末は前の構文の行の為，整形仕様 8.5）
					const bool IsTrailing = Kind == CommentKind::Trailing;
					Entry.Anchor = IsTrailing ? Selectors.second : Rule;
					Attach.Placement.Side = IsTrailing ? CommentPlacement::After : CommentPlacement::Before;
					Entry.Comment = std::move(Attach);
					PendingList.push_back(std::move(Entry));
					// 終了
					return;
				}
				if(IsEmptyBlock) {
					// 中置の字の規則が及ぶ位置か
					const bool IsInSpacedInfixScope = Rules.SpacedInfixCallees.empty() || SpacedInfixReachOf(Ancestors, LastScan).IsInScope;
					// 其の位置でコメントの端を空白と同じに読む文法の物か，其の位置の外で空白とコメントの端で加減算・符号の字の読みが変わる文法の物か
					DeleteRange Removed { TokenStart, TextEnd, false, false, true, IsJoint };
					Removed.DoesCommentReadAsSpace = Rules.DoesCommentSeparateSpacedInfix && IsInSpacedInfixScope;
					Removed.DoesSpaceChangeSign = Rules.DoesSpaceSetSignReading && !IsInSpacedInfixScope;
					DeleteRanges.push_back(Removed);
					// 本文の無い囲みを除いた場合の終了
					return;
				}
				Attach.Format.IsTokenJoint = IsJoint;
				Attach.Format.DoesJointFuse = DoesJointFuse;
			}
			// Swift 範囲は片側空白の誤読を避け式末尾へ，前後のトークンへ密着する CSS 値の中の物は宣言の末尾へ紐付
			// 空白の無いトークンの間へ空白と共に差し込むとトークンの並びが変わる（整形仕様 5.3）
			TSNode Anchor = IsInline && Src.Is(NodeParent, Role::SpacingSensitiveRange) ? NodeParent : TSNode{};
			// 後の値の前に置く時に空白と共に差し込む位置
			uint32_t NextStart = IsNamedNode(Nearby.Next) ? Src.GetStart(Nearby.Next) : 0;
			// 後の値の直前のコメントは空白に為らず演算子と後の値の密着を変えない為，其のコメントを越えた位置
			while(NextStart > TextEnd) {
				const std::vector<::ParsedTree::CommentSpan>::const_iterator Ending = std::lower_bound(
					CommentSpans.begin(),
					CommentSpans.end(),
					NextStart,
					[](const ::ParsedTree::CommentSpan &Span, const uint32_t Pos) -> bool {
						// 位置より前で終わるコメントかの返戻
						return Span.End < Pos;
					}
				);
				if(Ending == CommentSpans.end() || Ending->End != NextStart || Ending->Start < TextEnd) break;
				NextStart = Ending->Start;
			}
			// コメントの前の空白を飛ばした位置と，前が開括弧・区切か後が閉括弧・区切の隙間（空白を挟んでもトークンの並びを変えない，除いた跡の区切と同じく括弧・区切に接する所は融合しない）
			const uint32_t GapStart = TextEdit::SkipSpaceLeft(Self, Reading, TokenStart);
			const bool IsDelimitedGap =
			GapStart && (IsOpenBracketChar(SelfData[GapStart - 1]) || IsListSeparatorChar(SelfData[GapStart - 1])) ||
			AfterComments < SelfSize && (IsCloseBracketChar(SelfData[AfterComments]) || IsListSeparatorChar(SelfData[AfterComments]));
			// 左の被演算子と，出力で前に空白を置く中置式の演算子の間の物（其の空白の位置へ空白と共に置いてもトークンの並びを変えない，トークン間空白仕様 3.3，整形仕様 8.2，8.5.3）
			// 除いた跡で前後のトークンが融合し得る物は，其の境界へ空白を挟まずに置く為に除く（整形仕様 5.3.3）
			// 演算子の後に空白を置く中置式の演算子と右の被演算子の間の物も，同じく元の境界へ空白と共に置く
			const bool IsBesideSpacedOperator = (IsOperatorSpacedBefore || IsOperatorSpacedAfter) &&
			!SyntaxRules::CanFuseDimensionTokens(SelfData[TokenStart - 1], std::string_view(Self).substr(AfterComments));
			// 前後のトークンへ密着する物
			const bool IsGlued = !IsDelimitedGap && !IsBesideSpacedOperator && TokenStart &&
			!std::isspace(static_cast<unsigned char>(SelfData[TokenStart - 1])) && TextEnd < SelfSize &&
			!std::isspace(static_cast<unsigned char>(SelfData[TextEnd]));
			// 付け替え先は囲む文の単位（本体の並び又は根の直下の子）の末尾とし，本体を持つ単位は本体の前，本体の並びの中の物は付け替えない
			// 後の値へ密着した演算子の前のコメント (`1px /* c */ +(2px)`) は，演算子の後へ差し込むと演算子と後の値の密着が変わる為，原文の境界の前の値の後へ紐付
			bool IsBeforeBody = false;
			if(IsInline && Rules.IsWhitespaceSemantic && IsGlued && !IsJoint && ts_node_is_null(Anchor) && Ancestors.size() > 1) {
				const GluedPlace &Place = GluedPlaceOf(Ancestors, LastScan);
				IsBeforeBody = Place.IsBeforeBody;
				Anchor = Place.Anchor;
			} else if(
				IsInline && ts_node_is_null(Anchor) && IsNamedNode(Nearby.Prev) && NextStart > TextEnd &&
				Rules.PrefixFormInfixChars.find(SelfData[NextStart - 1]) != std::string_view::npos
			) Anchor = Nearby.Prev;
			if(!ts_node_is_null(Anchor)) Attach.Placement.Side = IsBeforeBody ? CommentPlacement::Before : CommentPlacement::After;
			// 行内：直接兄弟優先で解決し，見付からなければ後段の汎用代替経路（祖先兄弟→ルート）でアンカー化
			if(IsInline && ts_node_is_null(Anchor)) {
				// 区切・閉前は直前兄弟の説明として末尾紐付（空実引数内は被呼出側へ）
				// 解析用に補った文の区切も，出力で其処へ `;` を置き（`;` を省く記法を除く），同じ行の前のトークンの後の改行で読みが変わらなければ区切と同じに扱う
				const uint32_t PreviousEnd = Nearby.UnnamedAfterPrev || ts_node_is_null(Nearby.Prev) ? 0 : Src.GetEnd(Nearby.Prev);
				const bool IsAfterTerminator =
				GapStart && Src.GetProfile().IsSpelling(std::string_view(Self).substr(GapStart - 1, 1), Word::StmtEnd) ||
				PreviousEnd && Src.GetProfile().IsSpelling(std::string_view(Self).substr(PreviousEnd - 1, 1), Word::StmtEnd);
				const uint32_t Next = AfterComments;
				if(
					const bool IsBeforeInsertedBreak = !Rules.CanOmitTrailingSemicolon && !IsAtLineStart && !IsAfterTerminator && Next < SelfSize &&
					std::binary_search(Src.GetInsertedBreaks().begin(), Src.GetInsertedBreaks().end(), Next) &&
					!Src.CanChangeReadingAt(GapStart, Next);
					Next < SelfSize && (IsListSeparatorChar(SelfData[Next]) || IsCloseBracketChar(SelfData[Next]) || IsBeforeInsertedBreak)
				) {
					// 独立した空文の区切は其の先行，宣言を終える区切は直前の内容の末尾
					// 条件コンパイルの枝は，其の枝を置くコンテナーの並びの一部として空文の場を継ぐ
					const auto IsInEmptyStmtList = [&Src, Ancestors] -> bool {
						// 枝を除いた最も近い祖先の位置の探索
						size_t Container = Ancestors.size();
						while(Container && Src.Is(Ancestors[Container - 1], Role::PreprocBranch)) --Container;
						// 無名の空文を直接並べるコンテナーかの返戻
						return Container && Src.Is(Ancestors[Container - 1], Role::EmptyStmtContainer);
					};
					if(
						const TSNode Separator = Src.Is(Nearby.Prev, Role::CodeTextBoundary) && Src.Is(Nearby.Following, Role::CloserToken) ||
						Src.Is(Nearby.Following, Role::StmtTerminatorToken) && IsInEmptyStmtList() ? Nearby.Following : Nearby.Next;
						!ts_node_is_null(Separator) && Src.GetStart(Separator) == Next
					) {
						Anchor = Separator;
						Attach.Placement.Side = CommentPlacement::Before;
					} else if(!ts_node_is_null(Nearby.Prev) && !(IsAtLineStart && IsCloseBracketChar(SelfData[Next]))) {
						// 親の中に前の兄弟が在れば其の末尾（間の無名トークン `label:` の `:` 等の数を控え，其のトークンの後へ置く，行頭で閉トークンの前の物は其の閉じの説明の為に除く）
						Anchor = Nearby.Prev;
						Attach.Placement.TokensBefore = Nearby.UnnamedAfterPrev;
					} else if(
						// 空の括弧（実引数の無い呼出）の中は，括弧が外れても残る様に祖先から遡った括弧の直前の被呼出側の末尾
						!ts_node_is_null(NodeParent) && ts_node_is_null(Nearby.Prev) && ts_node_is_null(Nearby.Next) &&
						IsParenthesized(Src.GetView(NodeParent)) && !ts_node_is_null(Nearby.OuterPrev) &&
						TextEdit::SkipSpaceLeft(Self, Reading, Src.GetStart(NodeParent)) == Src.GetEnd(Nearby.OuterPrev)
					) Anchor = Nearby.OuterPrev;
					// 其の他は祖先から遡ると前の枝・文へ移る為，親の中の区切・閉じのトークンの前（其の前の親の名前無のトークンの数を控える）
					else if(!ts_node_is_null(NodeParent)) {
						Anchor = NodeParent;
						Attach.Placement.Side = CommentPlacement::Inside;
						Attach.Placement.TokensBefore = Nearby.UnnamedBefore;
					}
				}
				if(ts_node_is_null(Anchor)) {
					// 名前付の兄弟が無い場合も，同じ親の内部のトークン境界へ結び付ける
					if(
						ts_node_is_null(Nearby.Next) && ts_node_is_null(Nearby.Prev) && !ts_node_is_null(Nearby.Following) &&
						!IsNamedNode(Nearby.Following) && ts_node_eq(Src.GetParentOf(Nearby.Following), NodeParent)
					) {
						Anchor = NodeParent;
						Attach.Placement.Side = CommentPlacement::Inside;
						Attach.Placement.TokensBefore = Nearby.UnnamedBefore;
					} else if(
						// 前の兄弟に続き後の兄弟との間に無名のトークンが在る物は，其のトークンの前に保つ為に前の兄弟の末尾へ紐付（`b /* t */ = 2` の `=`，後の兄弟とトークンの数では，トークンを除く構文変換で位置を失う，整形仕様 8.1，8.2）
						!ts_node_is_null(Nearby.Prev) && !Nearby.UnnamedAfterPrev && Nearby.UnnamedToNext &&
						!Src.Is(Nearby.Following, Role::PreprocDirectiveClose)
					) Anchor = Nearby.Prev;
					else {
						// 条件分岐の後続枝・終端の行を始めるトークンの直前の物は，独立コメントと同じく其のトークンへ結び付ける
						Anchor = Src.Is(Nearby.Following, Role::PreprocDirectiveClose) ? Nearby.Following : Nearby.Next;
						// 直後の兄弟を説明する `g(/* 個数 */ 3)` 等は先行紐付し，配置でアンカーの直前の行内へ置く（行末へ移さない）
						if(!ts_node_is_null(Anchor)) Attach.Placement.Side = CommentPlacement::Before;
						else Anchor = Nearby.Prev;
					}
				}
			} else if(IsLeading) {
				// 直接後兄弟→祖先側の順に先行アンカーを探索（Ruby の節前・空本体の閉前は本体末尾）
				const bool IsBeforeKeywordClause = Reading.HasKeywordClosedBlocks && !ts_node_is_null(Nearby.Next) && (
					Src.Is(Nearby.Next, Role::ClauseHeading) ||
					Src.Is(Nearby.Next, Role::BodyTriggerWord) && !ts_node_named_child_count(Nearby.Next)
				);
				// PHP の空の代替節のコメントは次の枝へ移さず，見出後へ独立配置
				const TSNode ColonBody = ts_node_is_null(Nearby.Prev) || !Src.Is(Nearby.Prev, Role::IfFollowingBranch) ?
				Nearby.Prev :
				LastChildOf(Nearby.Prev, LastScan);
				const bool IsInEmptyColonBody =
				!ts_node_is_null(ColonBody) && Src.Is(ColonBody, Role::ColonBody) && !ts_node_named_child_count(ColonBody);
				// 実在する閉トークン（縦線で囲む仮引数の閉じの縦線を含む）の直前の独立コメントは，其のトークンへ直接結び付ける
				const bool IsBeforePipeCloser = !ts_node_is_null(Nearby.Following) && Src.Is(NodeParent, Role::PipeParamList) &&
				ts_node_eq(Nearby.Following, Src.GetChildrenOf(NodeParent).back().Node);
				Anchor = Src.Is(Nearby.Following, Role::PreprocDirectiveClose) ||
				!Nearby.IsAfterOpener && (Src.Is(Nearby.Following, Role::CloserToken) || IsBeforePipeCloser) ?
				Nearby.Following :
				IsBeforeKeywordClause || IsInEmptyColonBody ||
				!ts_node_is_null(Nearby.Following) && !IsNamedNode(Nearby.Following) && Src.Is(Nearby.Following, Role::CloserToken) ?
				TSNode{} :
				Nearby.Next;
				if(ts_node_is_null(Anchor)) {
					// 祖先側も含め構文木の後続トークンで末尾判定し，Ruby の次節も閉扱
					bool IsScopeEnd = IsBeforeKeywordClause || IsInEmptyColonBody || (
						!ts_node_is_null(Nearby.Following) && ts_node_is_named(Nearby.Following) ?
						Reading.HasKeywordClosedBlocks && Src.Is(Nearby.Following, Role::ClauseHeading) :
						Src.Is(Nearby.Following, Role::CloserToken)
					);
					// 手前の兄弟が見出の部品（条件・名前・仮引数等）かの判定
					// 本体のノードを持たない構文（Ruby の `if`~`end`）はコメントが見出の部品の兄弟に為り，ブロックの末尾でなくコメント自身が本体に当たる
					// スコープ末尾は直前兄弟後の独立行へ固定（見出との間に開きが在れば空ブロック扱）
					if(
						IsScopeEnd && !ts_node_is_null(Nearby.Following) && !ts_node_is_null(Nearby.Prev) && DoesEndWithEmptyKeywordBody(Nearby.Prev)
					) {
						// 語だけの `then` / `do` の後の空の本体の物は，後に続く境界（閉じの語か後続の節）へ結び付ける（整形仕様 8.1，8.2）
						Anchor = Nearby.Following;
						Attach.Placement.Side = CommentPlacement::Before;
						Attach.Placement.IsEmptyBody = true;
						IsScopeEnd = false;
					} else if(
						(IsScopeEnd || !ts_node_is_null(NodeParent) && Src.Is(NodeParent, Role::SequentialStmts)) && !ts_node_is_null(Nearby.Prev) &&
						!Nearby.IsAfterOpener && (IsOpenBracketChar(SelfData[Src.GetStart(NodeParent)]) || !Src.IsHeaderField(NodeParent, Nearby.Prev))
					) {
						// ブロックの閉じの後から始まる節の語（Go の裸のブロック・Kotlin の本体のコンテナーは節のノードに為らない為，語で見分ける）
						const uint32_t AfterCloser =
						ts_node_is_null(Nearby.Following) ? SelfSize : TextEdit::SkipSpaceRight(Self, Reading, Src.GetEnd(Nearby.Following));
						const bool IsBeforeSectionWord = AfterCloser < SelfSize &&
						Src.Is(ts_node_descendant_for_byte_range(Src.GetRoot(), AfterCloser, AfterCloser + 1), Role::SectionKeyword);
						// 後続節が親の後に続くか
						const bool HasParentClause =
						IsBeforeSectionWord || !ts_node_is_null(Nearby.ParentNext) && Src.Is(Nearby.ParentNext, Role::FollowingBodyClause);
						// 後続節の直前のコメントは，原文のインデントに依らず其の節へ所属させる（節の見出の深さに置く，整形仕様 8.1，8.5，畳んで空に為る節は其の節の中）
						const TSNode NextClause = HasParentClause ? Nearby.ParentNext : Nearby.OuterNext, EmptyClause = EmptyClauseOwner();
						const bool IsEmptyClause = !ts_node_is_null(EmptyClause);
						const bool IsClauseComment =
						IsEmptyClause || IsBeforeSectionWord || !ts_node_is_null(NextClause) && Src.Is(NextClause, Role::FollowingBodyClause);
						// 畳んで空に為る節の物は，後に続く境界（閉じの語か後続の節）へ結び付ける（整形仕様 8.1，8.2）
						Anchor = IsEmptyClause && !ts_node_is_null(Nearby.Following) ?
						Nearby.Following :
						IsEmptyClause ? EmptyClause : IsClauseComment && !HasParentClause ? BlockOwner() : Nearby.Prev;
						Attach.Placement.IsEmptyBody = IsEmptyClause;
						Attach.Placement.Side = IsEmptyClause ? CommentPlacement::Before : CommentPlacement::After;
						IsScopeEnd = false;
						// 直前の節の最後の文の後へ配置し，文が無ければ見出後へ独立配置
						if(!IsClauseComment) {
							while(Src.Is(Anchor, Role::ClauseHeading) || Src.Is(Anchor, Role::BodyEndingClause)) {
								const TSNode Last = LastChildOf(Anchor, LastScan);
								// 本体の文の無い節の見出での停止（ネストのラベル `a: b: for(…)` はインデントを戻す行の外の本体迄降りる）
								if(
									ts_node_is_null(Last) || ts_node_eq(Last, Src.GetFieldChild(Anchor, ChildRole::Val)) || Src.Is(Last, Role::ClauseHeading) &&
									!(Src.Is(Anchor, Role::LabeledStmt) && IsNamedNode(Last) && Src.Is(Last, Role::LabeledStmt))
								) break;
								Anchor = Last;
							}
						}
					}
					// コメントだけのブロックの物は，其のブロックを所有する構文をアンカーの候補とする（以下で閉じのトークン又は所有構文へ結び付ける）
					if(IsScopeEnd && !ts_node_is_null(NodeParent)) {
						Anchor = BlockOwner();
						// 空の本体・括弧の物は其の終端境界（閉じのトークン）へ結び付け，其の閉じの在る行の前へ置く（整形仕様 8.1, 8.2, 8.5）
						// ドキュメントを付けれる定義の波括弧の本体の物は定義の先行コメントとし，定義のドキュメントへ同じ回で統合する（整形仕様 8.4）
						if(
							Src.Is(Nearby.Following, Role::CloserToken) && !(
								Nearby.IsAfterOpener && !Reading.HasKeywordClosedBlocks && Src.Is(Anchor, Role::DocumentedDef) &&
								!Rules.Notation.IsInnerDoc(Attach.Notation)
							)
						) Anchor = Nearby.Following;
						// 閉じのトークンと波括弧で本体を開く構文は畳むと其の行に残る為に行の前へ置き，開括弧の無い構文は見出の後の独立した行へ置く
						Attach.Placement.Side =
						!ts_node_eq(Anchor, Nearby.Following) && (Src.Is(Anchor, Role::ClauseHeading) || !Nearby.IsAfterOpener) ?
						CommentPlacement::After :
						CommentPlacement::Before;
						// 畳む本体の中のコメントのマーカー（配置の段がアンカーの頭でなく畳んだ本体の行を基準にする）
						Attach.Placement.IsEmptyBody = true;
					}
					if(ts_node_is_null(Anchor)) Anchor = NextOrOuter;
				}
				// 前後のアンカーが無ければ根の末尾のコメントにする（直前の兄弟へ付けると先行コメントとして先頭へ出るか行内へ入る為）
				if(ts_node_is_null(Anchor)) {
					Anchor = Src.GetRoot();
					// 根への先行紐付は先頭へ出る為に末尾紐付へ替える
					if(Attach.Placement.Side == CommentPlacement::Before) Attach.Placement.Side = CommentPlacement::After;
				}
			// 本体の節の始まりの物は見出の行末の物で，`then`，`do`，`;` と空文の有無に依らず見出の境界の末尾へ結ぶ（後置条件で本体が見出の前へ移っても見出の行末に残る，整形仕様 8.1，8.2）
			} else if(const TSNode Boundary = IsInline ? TSNode{} : BodyHeadBoundary(); !ts_node_is_null(Boundary)) Anchor = Boundary;
			else if(
				!ts_node_is_null(Nearby.Next) && Nearby.IsAfterToken &&
				(ts_node_is_null(Nearby.Prev) || Nearby.IsAfterCloser || Src.Is(NodeParent, Role::Control))
			) {
				// 見出行末の後の作用対象への先行紐付と構文編集後の配置の保持
				// 制御構文の部分の後のトークン（分岐の直下の `else` 等）は次の部分を始める為，其のトークンで終わる行の物も前の部分の後へ結ばず，次の部分へ結ぶ（整形仕様 8.1，8.5）
				const bool IsBranchHeader =
				Src.Is(NodeParent, Role::PreprocBranch) && ts_node_start_point(NodeParent).row == ts_node_start_point(Node).row;
				// 丸括弧の開きの直後の物は括弧の内側に在り，其の開きの末尾へ結ぶ（括弧を除く時は開きの移譲で中身へ移る，整形仕様 8.1，8.2）
				const bool IsParenHead =
				ts_node_is_null(Nearby.Prev) && Nearby.UnnamedBefore == 1 && Src.Is(ts_node_child(NodeParent, 0), Role::OpeningParenToken);
				// 後送された本文（ヒアドキュメントの本体）は開始行の後の行へ出て終端の行で終わり，其の前へ結ぶと終端の行の行末に出る為，前のトークン (`do`, `{`) の末尾へ結ぶ（整形仕様 2.1, 5.6, 6.5.2, 8.1.1）
				const bool IsBeforeDeferred = Src.Is(Nearby.Next, Role::DeferredLiteralBody);
				Anchor = IsBranchHeader || IsParenHead ? ts_node_child(NodeParent, 0) : IsBeforeDeferred ? Nearby.ImmediatePrev : NextOrOuter;
				Attach.Placement.Side = IsBranchHeader || IsParenHead || IsBeforeDeferred ? CommentPlacement::After : CommentPlacement::Before;
			} else {
				// 波括弧の空のブロック（制御・関数の本体を含む）は所有構文の末尾へ固定し，前の文への移動を防ぐ
				if(
					!ts_node_is_null(NodeParent) && Src.Is(NodeParent, Role::Block) &&
					Src.Is(ts_node_child(NodeParent, 0), Role::OpeningBraceToken) && ts_node_is_null(LastChildOf(NodeParent, LastScan))
				) Anchor = BlockOwner();
				// 構文を始めるトークンの後に行に残る内容の無い物（Ruby の空の `begin`）は，其のトークンの行末へ結び，前の文への移動と閉じの行への移動を防ぐ（整形仕様 8.5.3）
				// 名前付の行に残らない子（空文・文の区切・コメント・後送された本文）を飛ばした前後の兄弟（親毎の１度の走査で控えた物，整形仕様 8.1.1）
				else if(
					const TSNode Before = Nearby.KeptPrev, After = Nearby.KeptNext;
					!ts_node_is_null(NodeParent) && !ts_node_is_null(Before) && !ts_node_is_named(Before) &&
					(ts_node_is_null(After) || !ts_node_is_named(After)) && !IsOpenBracketChar(SelfData[Src.GetStart(NodeParent)]) &&
					!Src.Is(NodeParent, Role::IterationSection)
				) {
					Anchor = Before;
					Attach.Placement.Side = CommentPlacement::After;
				}
				// 閉後はブロック又は直持構文へ末尾紐付（同親の後続節が在れば直前兄弟側に保持）
				if(ts_node_is_null(Anchor) && Nearby.IsAfterCloser && ts_node_is_null(Nearby.Next)) Anchor = NodeParent;
				// 末尾アンカーは直前兄弟を優先し，制御見出と本体の間だけ直後兄弟にも退避
				if(ts_node_is_null(Anchor)) Anchor = TrailingPrev(PrevOrOuter);
				// 空括弧は同行の直前の名前・捕捉へ紐付（兄弟無は現アンカーを保持して除去時だけ再紐付）
				if(!ts_node_is_null(Anchor)) {
					if(
						const std::string_view Text = Src.GetView(Anchor);
						IsParenthesized(Text) && Text.find_first_not_of(" \t\n", 1) == Text.size() - 1
					) {
						if(
							const TSNode Before = Src.GetSiblingBeforeImmediate(Anchor);
							!ts_node_is_null(Before) &&
							!std::memchr(SelfData + ts_node_end_byte(Before), '\n', TokenStart - std::min(TokenStart, ts_node_end_byte(Before)))
						) Anchor = Before;
					}
				}
				// 空括弧の開き後は同じ行から始まる所有文へ末尾紐付し，文の並びの外へは遡らない
				if(!ts_node_is_null(Anchor) && !ts_node_is_null(NodeParent)) {
					if(
						const uint32_t Opener = TextEdit::SkipCharsLeftBounded(Self, TokenStart, 0, " \t"), AnchorEnd = ts_node_end_byte(Anchor);
						Opener && IsOpenBracketChar(SelfData[Opener - 1]) && AnchorEnd < Opener && ts_node_is_null(Nearby.ParentPrev)
					) {
						const uint32_t LineStart = TextEdit::GetLineStartOf(Self, Opener);
						// 親が文の並び又は根に届く迄の祖先位置に依る遡行
						size_t OwnerAt = Ancestors.size() - 1;
						bool IsStmt = false;
						while(OwnerAt) {
							const TSNode Up = Ancestors[OwnerAt - 1];
							IsStmt = OwnerAt == 1 || Src.Is(Up, Role::SequentialStmts);
							if(IsStmt || ts_node_start_byte(Up) < LineStart) break;
							--OwnerAt;
						}
						if(
							const TSNode Owner = Ancestors[OwnerAt];
							IsStmt && ts_node_start_byte(Owner) >= LineStart && AnchorEnd <= ts_node_start_byte(Owner)
						) Anchor = Owner;
					}
				}
				if(ts_node_is_null(Anchor)) Anchor = NextOrOuter;
				// 制御構文の同行末尾アンカーは本体へ降り，ラッパー後に閉波括弧へ移る事を防止
				if(!ts_node_is_null(Anchor)) {
					// ２位置の間の改行の有無だけを調べ，同じ行かを判定（位置の差を D として O(D)，全体の走査を避ける）
					const auto IsSameLineAs = [&Self](const uint32_t FirstPos, const uint32_t SecondPos) -> bool {
						// ２位置の間の原文内の区間
						const uint32_t Low = std::min(FirstPos, SecondPos);
						const uint32_t Limit = std::min<uint32_t>(std::max(FirstPos, SecondPos), static_cast<uint32_t>(Self.size()));
						// 同行判定（区間内に改行を含まない）で真の返戻
						return Limit <= Low || !std::memchr(Self.data() + Low, '\n', Limit - Low);
					};
					while(Src.Is(Anchor, Role::Control)) {
						// コメントより前で同行の最後の名前付子を線形探索（直下の閉後は構文末尾の儘）
						TSNode Next {};
						ForEachChild(
							Anchor,
							[&](const TSNode Child) -> bool {
								// アンカーの非コメント子の探索でコメントを読み飛ばす事の返戻
								if(Src.Is(Child, Role::Comment)) return true;
								const uint32_t ChildEnd = ts_node_end_byte(Child);
								// トークンより後の子で打ち切る事の返戻
								if(ChildEnd > TokenStart) return false;
								if(
									!IsNamedNode(Child) && Src.Is(Child, Role::ClosingBraceToken) ||
									Src.Is(Child, Role::Block) && Src.Is(ts_node_child(Child, 0), Role::OpeningBraceToken)
								) Next = TSNode{};
								else if(ts_node_is_named(Child) && IsSameLineAs(ChildEnd, TokenStart)) Next = Child;
								// 次の子の走査を続ける事の返戻
								return true;
							}
						);
						if(ts_node_is_null(Next)) break;
						Anchor = Next;
					}
				}
			}
			// 直接兄弟で未発見なら祖先側の兄弟へ退避（整形への影響を防ぐ為，コメント本文は必ずソースから除去）
			if(ts_node_is_null(Anchor)) Anchor = NextOrOuter;
			if(ts_node_is_null(Anchor)) Anchor = PrevOrOuter;
			// アンカーが無ければ根へ末尾紐付し，コメントだけのソースも本文に残さない
			if(ts_node_is_null(Anchor)) Anchor = Src.GetRoot();
			// アンカーとの間の無名トークンの計数と先行コメントの其のトークンより前への配置（トークンとの順序を保持）
			if(
				Attach.Placement.Side == CommentPlacement::Before && !Rules.IsWhitespaceSemantic && !ts_node_is_null(Nearby.Next) &&
				ts_node_eq(Anchor, Nearby.Next)
			) {
				// 間隙にだけ残る隠れたトークンも数える（投影時に無名トークンのノードにする）
				Attach.Placement.TokensBefore =
				static_cast<uint16_t>(std::min<uint32_t>(Nearby.UnnamedToNext + Nearby.HiddenToNext, std::numeric_limits<uint16_t>::max()));
			}
			// 先行アンカーだけの透過ラッパーの解包
			const TSNode RootAnchor = Src.GetRoot();
			// 閉トークンの無い式・文の並び・末尾改行を含むノードは最後の内容へ紐付し，閉行への移動を防止
			LastScan.DescentPath.clear();
			while(
				Attach.Placement.Side != CommentPlacement::Before && Attach.Placement.Side != CommentPlacement::Inside &&
				!Nearby.IsAfterCloser && !ts_node_is_null(Anchor) && !ts_node_eq(Anchor, RootAnchor)
			) {
				// 記録済の子の並びの末尾（コメント毎に子を辿らない，整形仕様 10.2）
				const std::span<const ParsedChild> Children = Src.GetChildrenOf(Anchor);
				if(
					const uint32_t AnchorEnd = ts_node_end_byte(Anchor);
					!(
						!Children.empty() && ts_node_is_named(Children.back().Node) && (
							Src.Is(Anchor, Role::TransparentWrapper) ||
							Src.Is(Anchor, Role::ContinuationExpr) && !Src.Is(Anchor, Role::StrLikeAll) && Src.GetEnd(Children.back().Node) == AnchorEnd
						)
					) && !(AnchorEnd > ts_node_start_byte(Anchor) && SelfData[AnchorEnd - 1] == '\n')
				) break;
				if(Src.IsProtectedError(Anchor)) break;
				if(
					const std::pmr::unordered_map<const void *, TSNode>::const_iterator Found = LastScan.TrailingDescent.find(Anchor.id);
					Found != LastScan.TrailingDescent.end()
				) {
					Anchor = Found->second;
					break;
				}
				const TSNode LastChild = LastChildOf(Anchor, LastScan);
				if(ts_node_is_null(LastChild)) break;
				LastScan.DescentPath.emplace_back(Anchor, 0);
				Anchor = LastChild;
			}
			for(const std::pair<TSNode, uint16_t> &Step : LastScan.DescentPath) LastScan.TrailingDescent[Step.first.id] = Anchor;
			// ラッパーより前のコメントに対する降下先と，降りて越えるラッパーの無名トークン (`{`) の数の再利用（配置の段は波括弧が残れば其の前へ置く）
			const bool IsBeforeAnchor =
			Attach.Placement.Side == CommentPlacement::Before && !ts_node_is_null(Anchor) && TokenStart < ts_node_start_byte(Anchor);
			LastScan.DescentPath.clear();
			uint16_t Crossed = 0;
			while(Attach.Placement.Side == CommentPlacement::Before && !ts_node_is_null(Anchor) && !ts_node_eq(Anchor, RootAnchor)) {
				if(IsBeforeAnchor) if(
					const std::pmr::unordered_map<const void *, std::pair<TSNode, uint16_t>>::const_iterator Hit = LastScan.Descent.find(Anchor.id);
					Hit != LastScan.Descent.end()
				) {
					// 既知の降下先再利用
					Anchor = Hit->second.first;
					Crossed = static_cast<uint16_t>(std::min<uint32_t>(Crossed + Hit->second.second, std::numeric_limits<uint16_t>::max()));
					break;
				}
				// 透過ラッパーでないアンカーでの停止（丸括弧は外れれば再紐付が中身へ寄せ，残れば前のコメントを括弧の前に保つ為に降ろさない）
				if(
					Src.IsProtectedError(Anchor) ||
					!(Src.Is(Anchor, Role::TransparentWrapper) || Src.Is(Anchor, Role::ContinuationExpr) && !Src.Is(Anchor, Role::StrLikeAll))
				) break;
				// 整形中に消えるコメントをアンカーにせず，最初の名前付非コメント子へ降下
				TSNode InnerChild {};
				ForEachNamedChild(
					Anchor,
					[&Src, &InnerChild](const TSNode Child) -> bool {
						// コメントを飛ばして次の子へ進む事の返戻
						if(Src.Is(Child, Role::Comment)) return true;
						InnerChild = Child;
						// 最初のコメント以外の子で打ち切る事の返戻
						return false;
					}
				);
				// 複数子のラッパーはコメントが先頭子より前なら降下し，既存ドキュメントの見落し・重複生成を防止
				if(ts_node_is_null(InnerChild) || ts_node_named_child_count(Anchor) != 1 && TokenStart >= ts_node_start_byte(InnerChild)) break;
				if(IsBeforeAnchor) {
					LastScan.DescentPath.emplace_back(Anchor, Crossed);
					// ラッパーの中の子の前の無名トークンの計数（兄弟を順に辿るカーソルで，数の上限で飽和）
					HeldCursor Cursor(Anchor);
					for(
						bool IsWalking = ts_tree_cursor_goto_first_child(&Cursor);
						IsWalking && ts_node_start_byte(ts_tree_cursor_current_node(&Cursor)) < ts_node_start_byte(InnerChild);
						IsWalking = ts_tree_cursor_goto_next_sibling(&Cursor)
					) if(!ts_node_is_named(ts_tree_cursor_current_node(&Cursor)) && Crossed != std::numeric_limits<uint16_t>::max()) ++Crossed;
				}
				Anchor = InnerChild;
			}
			for(const std::pair<TSNode, uint16_t> &Step : LastScan.DescentPath) {
				LastScan.Descent[Step.first.id] = { Anchor, static_cast<uint16_t>(Crossed - Step.second) };
			}
			Attach.Placement.TokensBefore =
			static_cast<uint16_t>(std::min<uint32_t>(Attach.Placement.TokensBefore + Crossed, std::numeric_limits<uint16_t>::max()));
			// 分岐全体の本体でなく，開始又は終端の語へ境界のコメントを対応付ける
			if(!ts_node_is_null(Anchor) && Src.Is(Anchor, Role::PreprocBranch) && ts_node_child_count(Anchor)) {
				if(
					Attach.Kind == CommentKind::OwnLine && Attach.Placement.Side == CommentPlacement::Before ||
					Attach.Kind == CommentKind::Trailing && ts_node_start_point(Anchor).row == ts_node_start_point(Node).row
				) Anchor = ts_node_child(Anchor, 0);
				else if(
					const TSNode End = Src.GetChildrenOf(Anchor).back().Node;
					Attach.Kind == CommentKind::Trailing && Src.Is(End, Role::PreprocDirectiveClose) &&
					ts_node_end_point(End).row == ts_node_start_point(Node).row
				) Anchor = End;
			}
			if(!ts_node_is_null(Anchor)) {
				// 投影したノードへ対応付けるコメントの原文位置とアンカーの記録
				Pending Entry;
				Entry.CommentStart = TokenStart;
				Entry.CommentEnd = TextEnd;
				// 原文が独立コメントである事を，後段のグループ化の条件として記録
				Entry.ShouldNormalizeLeading = IsLeading;
				Entry.Anchor = Anchor;
				// ルート代替経路の場合は末尾コメントとして紐付（先行コメントだとファイル先頭に来て仕舞う）
				if(ts_node_eq(Anchor, RootAnchor) && Attach.Placement.Side == CommentPlacement::Before) {
					Attach.Placement.Side = CommentPlacement::After;
				}
				Entry.Comment = std::move(Attach);
				PendingList.push_back(std::move(Entry));
			}
			if(IsInline) {
				// 文中コメントの除去範囲
				uint32_t DeleteStartInline = TokenStart, DeleteEndInline = TextEnd;
				// 隣接１空白を仮消費し，単語融合は削除適用時に補完（CSS の子孫空白は保つ為，前後の両方が空白の時だけ１つ消費する）
				if(!Rules.IsWhitespaceSemantic) {
					if(DeleteEndInline < Self.size() && Self[DeleteEndInline] == ' ') ++DeleteEndInline;
					else if(DeleteStartInline && Self[DeleteStartInline - 1] == ' ') --DeleteStartInline;
				} else if(
					DeleteEndInline < Self.size() && Self[DeleteEndInline] == ' ' && DeleteStartInline && Self[DeleteStartInline - 1] == ' '
				) ++DeleteEndInline;
				// ブロックコメント内の改行が文を終えず，他の行依存の境界も無い言語では，跡に改行を残さない
				// JavaScript，TypeScript の文中のコメントも，前後のトークンが改行で読みを変えなければ跡に改行を残さない
				// 不要な改行は，次回の部分整形でコメントのアンカーを行頭へ移す原因に為る
				const bool IsJoinable = Reading.CanCommentLineSeparatorsEndStmts ?
				!Src.Is(NodeParent, Role::StmtOrMemberSeq) &&
				!Src.CanChangeReadingAt(TextEdit::SkipSpaceLeft(Self, Reading, TokenStart), TextEdit::SkipSpaceRight(Self, Reading, TextEnd)) :
				!Reading.HasLineSensitiveBoundary;
				DeleteRanges.push_back({ DeleteStartInline, DeleteEndInline, IsJoinable });
				// 行内のコメントの除去範囲を記録した場合の終了
				return;
			}
			// 前置区切（全角スペースを含み，独立行の物は行頭のインデント）と独立行の終端改行を含む範囲の除去
			DeleteRanges.push_back({ TextEdit::SeparatorBefore(Self, Reading, TokenStart).first, DeleteEnd });
			// 終了
			return;
		};
		// 逐語本文のコメント形は保護し，リテラルの補間コードのコメントは抽出
		// 投影が原文の構造だけでテキストを保つノードは投影と同じ判定で選び，其の中のコメントは本文の儘保つ（整形仕様 5.4，5.6）
		// マクロのトークン列のコメントも後続のトークンへ結び付け，コメント経路へ分離する
		const auto DoesHoldLiteralComments = [&Src, &Rules, &Input](const TSNode Node) -> bool {
			// 内容其の物としてコメントを抽出しないノードかの返戻（Ruby の区切を持つリテラルも内容が意味を持つ）
			return Src.Is(Node, Role::LiteralInterior) && !Src.Is(Node, Role::StrLikeAll) || GetStructuralVerbatim(
				Src,
				Node,
				Src.GetProfile().GetKindOf(Src.GetSymbol(Node)).Roles,
				Src.GetChildrenOf(Node),
				Input.HasFilePreamble
			).value_or(false) || Src.Is(Node, Role::PreprocNode) && !ParseAdapter::IsNullDirective(Src, Node) &&
			(!Src.Is(Node, Role::PreprocBranch) || !ts_node_named_child_count(Node)) ||
			Rules.IsWhitespaceSemantic && Src.IsCssUrlArgs(Node) || Src.IsProtectedError(Node);
		};
		// 本文の儘保つ前処理の行の中の本文の無い囲みは空のコメントの為，記録せずに除く（翻訳段階３で空白１つと読む，整形仕様 8.6）
		const auto SeparateEmptyLiteralComments =
		[&Src, &Rules, &Input](const TSNode Node, std::vector<DeleteRange> &DeleteOut, std::vector<uint32_t> &SeparatedOut) -> void {
			// 前処理の行でない場合の終了
			if(!Src.Is(Node, Role::PreprocNode)) return;
			for(const ParsedChild &Child : Src.GetChildrenOf(Node)) {
				if(!Src.Is(Child.Node, Role::Comment)) continue;
				const std::pair<uint32_t, uint32_t> Bounds = Src.GetCommentRangeOf(Child.Node);
				// 解析不能領域の内部の物は不透明な本文として保つ
				const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Protected = std::upper_bound(
					Input.ProtectedRanges.begin(),
					Input.ProtectedRanges.end(),
					std::pair<uint32_t, uint32_t>(Bounds.first, UINT32_MAX)
				);
				if(
					Bounds.first >= Bounds.second || Protected != Input.ProtectedRanges.begin() && Bounds.second <= std::prev(Protected)->second
				) continue;
				const std::string_view Text = std::string_view(Src).substr(Bounds.first, Bounds.second - Bounds.first);
				const CommentNotation Notation = CommentRepository::NotationOf(Rules.Notation, Text, false);
				const size_t Opener = CommentRepository::GetOpenerOf(Notation).size(), Closer = CommentRepository::GetCloserOf(Notation).size();
				if(
					!CommentRepository::IsBlockNotation(Notation) || Text.size() > Opener + Closer &&
					Text.substr(Opener, Text.size() - Opener - Closer).find_first_not_of(" \t\r\n\f") != std::string_view::npos
				) continue;
				DeleteOut.push_back({ Bounds.first, Bounds.second });
				SeparatedOut.push_back(ts_node_start_byte(Child.Node));
			}
			// 終了
			return;
		};
		const TSNode RootNode = Src.GetRoot();
		// 根が投影するエラーなら其の根（祖先の最外のエラーの起点）
		const TSNode RootError = IsProjectedError(RootNode) ? RootNode : TSNode{};
		// 部分木のコメントの分離処理
		const auto WalkSubtree = [
			&Src,
			&ProcessComment,
			&DoesHoldLiteralComments,
			&SeparateEmptyLiteralComments,
			&IsProjectedError,
			&ParentsWithComments,
			RootNode,
			RootError
		](
			const TSNode SubtreeRoot,
			std::vector<Pending> &PendingOutput,
			std::vector<DeleteRange> &DeleteRanges,
			std::vector<uint32_t> &Separated,
			LineScan &LastScan
		) -> void {
			// 根から現在のノードの親迄の祖先と，各祖先迄の最外の投影するエラー（無ければ空）と，同じ世代の未訪問の子の範囲
			std::vector<TSNode> Path { RootNode, SubtreeRoot };
			std::vector<TSNode> OuterErrors {
				RootError,
				!ts_node_is_null(RootError) || !IsProjectedError(SubtreeRoot) ? RootError : SubtreeRoot
			};
			std::vector<std::span<const ParsedChild>> Children { Src.GetChildrenOf(SubtreeRoot) };
			while(!Children.empty()) {
				std::span<const ParsedChild> &Remaining = Children.back();
				if(Remaining.empty()) {
					Children.pop_back();
					Path.pop_back();
					OuterErrors.pop_back();
					continue;
				}
				const TSNode Node = Remaining.front().Node;
				Remaining = Remaining.subspan(1);
				// コメント判定と内容判定で共有する型名の単一取得
				const bool IsComment = Src.Is(Node, Role::Comment);
				if(IsComment) ProcessComment(Node, Path, OuterErrors.back(), PendingOutput, DeleteRanges, Separated, LastScan);
				// コメント又はコメント様内容を持つノード内部の走査・抽出除外
				if(IsComment || !ParentsWithComments.contains(Node.id)) continue;
				if(DoesHoldLiteralComments(Node)) {
					SeparateEmptyLiteralComments(Node, DeleteRanges, Separated);
					continue;
				}
				const std::span<const ParsedChild> ChildRows = Src.GetChildrenOf(Node);
				if(ChildRows.empty()) continue;
				Path.push_back(Node);
				OuterErrors.push_back(!ts_node_is_null(OuterErrors.back()) || !IsProjectedError(Node) ? OuterErrors.back() : Node);
				Children.push_back(ChildRows);
			}
			// 終了
			return;
		};
		// 根の直下の子の振分（コメントは直接処理，其の他は部分木走査へ委譲，逐次枝・並列枝で共用）
		const auto DispatchTop = [&](
			const TSNode Child,
			std::vector<Pending> &PendingOutput,
			std::vector<DeleteRange> &DeleteOut,
			std::vector<uint32_t> &SeparatedOut,
			LineScan &LastScan
		) -> void {
			// 最上位子のコメント又は部分木への振分
			if(Src.Is(Child, Role::Comment)) {
				ProcessComment(Child, { &RootNode, 1 }, RootError, PendingOutput, DeleteOut, SeparatedOut, LastScan);
			} else if(ParentsWithComments.contains(Child.id)) {
				if(DoesHoldLiteralComments(Child)) SeparateEmptyLiteralComments(Child, DeleteOut, SeparatedOut);
				else WalkSubtree(Child, PendingOutput, DeleteOut, SeparatedOut, LastScan);
			}
			// 終了
			return;
		};
		// 同親の前後の子を保存し，不在時は祖先側を継承（親の後の最初の非コメント子も保持）
		struct ParentFrame {
			TSNode Node;
			TSNode Prev;
			TSNode Next;
			TSNode OuterPrev;
			TSNode OuterNext;
			TSNode Following; // 親の後に続く最初のコメントでない子（トークンを含み，親の兄弟に無ければ祖先から遡った物）
			TSNode OuterRunStmt; // `OuterPrev` から行に残らない子を前の兄弟へ遡った最初の行に残る子
			bool IsOuterRunAcrossDeferred; // `OuterRunStmt` 迄に後送された本文を越えたか
		};
		// 子毎の行に残らない子（空文・コメント・後送された本文・文の区切）を飛ばした前後の子（前は先頭からの１走査，後は末尾からの１走査で前の子の結果を引き継ぐ）
		struct DetachedSkip {
			TSNode KeptPrev; // 名前付の行に残らない子を飛ばした直前の子
			TSNode KeptNext; // 名前付の行に残らない子を飛ばした直後の子
			TSNode HeadPrev; // コメントを飛ばした直前の子
			TSNode HeadNext; // 行に残らない子を飛ばした直後の子
			TSNode RunStmt; // 此の子から行に残らない子を前の兄弟へ遡った最初の行に残る子（此の子が行に残れば此の子）
			bool IsRunAcrossDeferred; // `RunStmt` 迄に後送された本文を越えたか
			bool HasStmtBefore; // 前に文（行に残る名前付の子）が在るか
		};
		// 未走査親のスタック
		std::vector<ParentFrame> Parents { { RootNode, TSNode{}, TSNode{}, TSNode{}, TSNode{}, TSNode{}, TSNode{}, false } };
		std::vector<TSNode> NextOf, FollowOf;
		std::vector<DetachedSkip> Skips;
		std::vector<const RoleSet *> ChildRoles;
		std::vector<uint8_t> Anchorless;
		std::vector<uint32_t> Unnamed, Hidden;
		std::vector<size_t> NextAt;
		// 深い構文木での呼出スタック消費を避ける親の明示スタック走査
		while(!Parents.empty() && !ParentsWithComments.empty()) {
			// 未処理の親ノードの深さ優先走査
			const ParentFrame Top = Parents.back();
			Parents.pop_back();
			const std::span<const ParsedChild> ChildRows = Src.GetChildrenOf(Top.Node);
			// アンカーに為らない子（ソースへ残さないコメント・空白化する Python の行継続・構造化で省く最上位の空の式文 `;`・出力の位置を持たない CSS の空値の偽のノード）のマーカーと，各子の前の名前無のトークンの数
			Anchorless.assign(ChildRows.size(), 0);
			ChildRoles.resize(ChildRows.size());
			Unnamed.assign(ChildRows.size() + 1, 0);
			// 各子の前の間隙に残る隠れたトークンの数の累積（エラーを含む親の読み飛ばしたトークンは数えず，最初の子の前は使わない）
			Hidden.assign(ChildRows.size() + 1, 0);
			const bool ShouldCountHidden = !ts_node_has_error(Top.Node);
			// 名前付子がコメントだけかは兄弟の分類と同時に確定する
			bool IsCommentOnlyExpr = Src.Is(Top.Node, Role::EmbeddedExpr);
			TSNode PrevCode {};
			Skips.assign(ChildRows.size(), {});
			for(size_t Idx = 0; Idx < ChildRows.size(); ++Idx) {
				const TSNode Child = ChildRows[Idx].Node;
				const RoleSet &Roles = Src.GetProfile().GetKindOf(ChildRows[Idx].Symbol).Roles;
				ChildRoles[Idx] = &Roles;
				// 前の子の結果を引き継いだ，行に残らない子を飛ばした前の子と，此の子から遡った行に残る子
				const bool IsDetachedChild = IsDetached(Src, Child);
				DetachedSkip &Skip = Skips[Idx];
				if(Idx) {
					const DetachedSkip &Before = Skips[Idx - 1];
					const TSNode Last = ChildRows[Idx - 1].Node;
					Skip.KeptPrev = ts_node_is_named(Last) && IsDetached(Src, Last) ? Before.KeptPrev : Last;
					Skip.HeadPrev = Src.Is(Last, Role::Comment) ? Before.HeadPrev : Last;
					Skip.HasStmtBefore = Before.HasStmtBefore || ts_node_is_named(Last) && !IsDetached(Src, Last);
					Skip.RunStmt = Before.RunStmt;
					Skip.IsRunAcrossDeferred = Before.IsRunAcrossDeferred;
				}
				Skip.IsRunAcrossDeferred = IsDetachedChild && (Skip.IsRunAcrossDeferred || Src.Is(Child, Role::DeferredLiteralBody));
				if(!IsDetachedChild) Skip.RunStmt = Child;
				// 単独で保護単位にしたコメントの形の不正な構文（読取がコメントと認めない形）と保護範囲の中に保つコメントは，コードの単位として前後のコメントのアンカーに為る（整形仕様 5.4，8.1）
				const bool IsComment =
				Roles.test(static_cast<size_t>(Role::Comment)) && !ChildRows[Idx].IsProtectedError && !RangedErrors.contains(Child.id) &&
				!IsInProtectedRange(Child);
				const bool IsNamed = ts_node_is_named(Child);
				if(IsNamed && !IsComment) IsCommentOnlyExpr = false;
				Anchorless[Idx] = IsComment || Roles.test(static_cast<size_t>(Role::LineContinuation)) ||
				ts_node_eq(Top.Node, RootNode) && Src.IsOmittedSemicolon(Child, PrevCode) || ParseAdapter::IsEmptyCssVal(Src, Child);
				if(!IsComment && IsNamed) PrevCode = Child;
				Unnamed[Idx + 1] = Unnamed[Idx] + !IsNamed;
				// 前の子との間の空白で区切ったトークンの数
				uint32_t Gap = 0;
				if(ShouldCountHidden && Idx) {
					bool IsInToken = false;
					const uint32_t End = ts_node_start_byte(Child);
					for(uint32_t At = ts_node_end_byte(ChildRows[Idx - 1].Node); At < End;) {
						if(const size_t Width = TextEdit::IntertokenSpaceAt(Src, Reading, At); Width && At + Width <= End) {
							At += static_cast<uint32_t>(Width);
							IsInToken = false;
							continue;
						}
						Gap += !IsInToken;
						IsInToken = true;
						++At;
					}
				}
				Hidden[Idx + 1] = Hidden[Idx] + Gap;
			}
			// 後続子を逆順に記録する兄弟関係インデックスの構築
			NextOf.assign(ChildRows.size(), TSNode{});
			NextAt.assign(ChildRows.size(), ChildRows.size());
			FollowOf.assign(ChildRows.size(), Top.Following);
			for(size_t Idx = ChildRows.size(); Idx > 1; --Idx) {
				const TSNode After = ChildRows[Idx - 1].Node;
				const bool IsNext = !Anchorless[Idx - 1] && Unnamed[Idx] == Unnamed[Idx - 1];
				NextOf[Idx - 2] = IsNext ? After : NextOf[Idx - 1];
				NextAt[Idx - 2] = IsNext ? Idx - 1 : NextAt[Idx - 1];
				FollowOf[Idx - 2] = Anchorless[Idx - 1] ? FollowOf[Idx - 1] : After;
				Skips[Idx - 2].KeptNext = ts_node_is_named(After) && IsDetached(Src, After) ? Skips[Idx - 1].KeptNext : After;
				Skips[Idx - 2].HeadNext = IsDetached(Src, After) ? Skips[Idx - 1].HeadNext : After;
			}
			// 名前無のトークンの数の上限での飽和
			const auto Saturate = [](const uint32_t Count) -> uint16_t {
				// 飽和した数の返戻
				return static_cast<uint16_t>(std::min<uint32_t>(Count, std::numeric_limits<uint16_t>::max()));
			};
			// 直前の名前付非コメント子（と其の位置）と，其の後に開波括弧・トークンが在ったか，前に閉波括弧が在ったか
			TSNode Prev {};
			size_t PrevAt = 0;
			bool IsAfterOpener = false, IsAfterCloser = false, IsAfterToken = false;
			for(size_t Idx = 0; Idx < ChildRows.size(); ++Idx) {
				const TSNode Child = ChildRows[Idx].Node, Next = NextOf[Idx];
				if(Unnamed[Idx + 1] != Unnamed[Idx]) {
					IsAfterOpener = IsAfterOpener || ChildRoles[Idx]->test(static_cast<size_t>(Role::OpeningBraceToken));
					IsAfterCloser = IsAfterCloser || ChildRoles[Idx]->test(static_cast<size_t>(Role::ClosingBraceToken));
					IsAfterToken = true;
					continue;
				}
				// 直前の名前付非コメント子（無ければ親から遡った物）から行に残らない子を遡った行に残る子
				const TSNode RunStmt = ts_node_is_null(Prev) ? Top.OuterRunStmt : Skips[PrevAt].RunStmt;
				const bool IsRunAcrossDeferred = ts_node_is_null(Prev) ? Top.IsOuterRunAcrossDeferred : Skips[PrevAt].IsRunAcrossDeferred;
				if(ChildRoles[Idx]->test(static_cast<size_t>(Role::Comment))) {
					Adjacent[Child.id] = {
						Prev,
						Next,
						Top.OuterPrev,
						Top.OuterNext,
						Top.Prev,
						Top.Next,
						FollowOf[Idx],
						IsAfterOpener,
						IsAfterCloser,
						IsAfterToken,
						Saturate(Unnamed[Idx]),
						Saturate(Unnamed[Idx] - Unnamed[PrevAt]),
						Saturate(Unnamed[NextAt[Idx]] - Unnamed[Idx]),
						Saturate(Hidden[std::min(NextAt[Idx] + 1, ChildRows.size())] - Hidden[Idx + 1]),
						IsCommentOnlyExpr,
						Idx ? ChildRows[Idx - 1].Node : TSNode{},
						Idx + 1 < ChildRows.size() ? ChildRows[Idx + 1].Node : TSNode{},
						Skips[Idx].KeptPrev,
						Skips[Idx].KeptNext,
						Skips[Idx].HeadPrev,
						Skips[Idx].HeadNext,
						RunStmt,
						IsRunAcrossDeferred,
						Skips[Idx].HasStmtBefore
					};
				}
				if(ParentsWithComments.contains(Child.id) && ts_node_named_child_count(Child)) {
					Parents.push_back(
						{
							Child,
							Prev,
							Next,
							ts_node_is_null(Prev) ? Top.OuterPrev : Prev,
							ts_node_is_null(Next) ? Top.OuterNext : Next,
							FollowOf[Idx],
							RunStmt,
							IsRunAcrossDeferred
						}
					);
				}
				if(Anchorless[Idx]) continue;
				Prev = Child;
				PrevAt = Idx;
				IsAfterOpener = IsAfterCloser = IsAfterToken = false;
			}
		}
		// 根の子は同じ世代の親子表の範囲を共有し，カーソルで集め直さない
		const std::span<const ParsedChild> RootChildren = Src.GetChildrenOf(RootNode);
		const size_t RootChildCount = RootChildren.size();
		// 原文順に統合する紐付候補
		std::vector<Pending> PendingList;
		std::vector<DeleteRange> DeleteRanges;
		std::vector<uint32_t> &Separated = Result.SeparatedStarts;
		// 分離のスレッド数の上限
		constexpr size_t MaxThreads = 8; // コメントの分離で使うスレッド数の上限
		const bool IsRootComment = Src.Is(RootNode, Role::Comment);
		// 並列化の固定費を避ける小さな木とコメント単体の逐次処理
		if(const size_t ThreadCount = IsRootComment ? 1 : Parallel::DecideThreads(RootChildCount, MaxThreads); ThreadCount < 2) {
			// 逐次走査の再利用状態
			LineScan LastScan;
			// 根自体がコメントのノードである場合も処理対象に含める
			if(IsRootComment) ProcessComment(RootNode, {}, TSNode{}, PendingList, DeleteRanges, Separated, LastScan);
			// 共通走査で得たコメント数を収集列の初期容量に使う
			PendingList.reserve(Facts.Nodes.size());
			DeleteRanges.reserve(Facts.Nodes.size());
			Separated.reserve(Facts.Nodes.size());
			for(const ParsedChild &Child : RootChildren) DispatchTop(Child.Node, PendingList, DeleteRanges, Separated, LastScan);
		} else {
			std::vector<std::vector<Pending>> ThreadPending(ThreadCount);
			std::vector<std::vector<DeleteRange>> ThreadDeletes(ThreadCount);
			std::vector<std::vector<uint32_t>> ThreadSeparated(ThreadCount);
			// スレッド別の再利用状態
			std::vector<LineScan> ThreadScans(ThreadCount);
			// 遅延して作るキャッシュを並列処理前に構築（`mutable` のキャッシュは同期を持たない）
			Src.GetRoot();
			Src.RecordNodeRelations();
			{
				// マクロの実引数の保持判定を使う文法だけ，名前の表を並列読取前に確定
				std::optional<ParsedTree::NameReadGuard> Guard;
				if(Reading.HasPreprocMacros) Guard.emplace(Src);
				// コメント収集中の同期を不要にするスレッド別書込先の分離
				Parallel::ForChunks(
					RootChildCount,
					ThreadCount,
					[&](const size_t ChunkStart, const size_t ChunkEnd, const size_t ThreadIdx) -> void {
						// 担当区間の実行
						for(size_t Idx = ChunkStart; Idx < ChunkEnd; ++Idx) {
							DispatchTop(
								RootChildren[Idx].Node,
								ThreadPending[ThreadIdx],
								ThreadDeletes[ThreadIdx],
								ThreadSeparated[ThreadIdx],
								ThreadScans[ThreadIdx]
							);
						}
						// 終了
						return;
					}
				);
			}
			size_t TotalPending = 0, TotalDeletes = 0, TotalSeparated = 0;
			for(size_t Idx = 0; Idx < ThreadCount; ++Idx) {
				if(
					ThreadPending[Idx].size() > PendingList.max_size() - TotalPending ||
					ThreadDeletes[Idx].size() > DeleteRanges.max_size() - TotalDeletes ||
					ThreadSeparated[Idx].size() > Separated.max_size() - TotalSeparated
				) throw std::length_error("separated comment lists exceed their capacity");
				TotalPending += ThreadPending[Idx].size();
				TotalDeletes += ThreadDeletes[Idx].size();
				TotalSeparated += ThreadSeparated[Idx].size();
			}
			PendingList.reserve(TotalPending);
			// 削除範囲の統合領域予約
			DeleteRanges.reserve(TotalDeletes);
			Separated.reserve(TotalSeparated);
			for(size_t Idx = 0; Idx < ThreadCount; ++Idx) {
				std::vector<Pending> &Local = ThreadPending[Idx];
				PendingList.insert(PendingList.end(), std::make_move_iterator(Local.begin()), std::make_move_iterator(Local.end()));
				DeleteRanges.insert(DeleteRanges.end(), ThreadDeletes[Idx].begin(), ThreadDeletes[Idx].end());
				Separated.insert(Separated.end(), ThreadSeparated[Idx].begin(), ThreadSeparated[Idx].end());
			}
		}
		// 退避で同じ解析位置へ重なるコメントも，修復前の原文の位置で並べる
		for(Pending &Entry : PendingList) Entry.Comment.OriginalOrder = Src.OffsetInInput(Entry.CommentStart);
		// 退避コメントの後に構文が続くかは，根が取り込んだ末尾の空白を除いて判ずる
		uint32_t LastCodeEnd = 0;
		if(!Src.EscapedComments.empty()) for(size_t Idx = RootChildren.size(); Idx--;) {
			if(Src.Is(RootChildren[Idx].Node, Role::Comment)) continue;
			LastCodeEnd = RootChildren[Idx].End;
			break;
		}
		// 解析用の入力から退避したコメントの記録（整形仕様 5.2，8.5，所属だけを決め，置けるかと配置はコメント経路が決める）
		// 退避位置を含む保持領域の中，行末では位置で終わる構文の後，其の他では位置で始まる構文の前へのコメントの紐付
		for(const EscapedComment &Escaped : Src.EscapedComments) {
			const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Protected = std::upper_bound(
				Input.ProtectedRanges.begin(),
				Input.ProtectedRanges.end(),
				std::pair<uint32_t, uint32_t>(Escaped.Pos, UINT32_MAX)
			);
			// 退避したコメントも，保護本文の原文に含まれる場合は分離しない
			if(Protected != Input.ProtectedRanges.begin()) {
				const auto [Start, End] = *std::prev(Protected);
				if(
					Escaped.InputRange && Src.OffsetInInput(Start) <= Escaped.InputRange->first &&
					Escaped.InputRange->second <= Src.OffsetInInput(End)
				) continue;
			}
			Pending Entry;
			Entry.CommentStart = Entry.CommentEnd = Escaped.Pos;
			Entry.ShouldNormalizeLeading = Escaped.Kind == CommentKind::OwnLine;
			Entry.Comment.Text = Escaped.Text;
			Entry.Comment.OriginalOrder = Escaped.InputRange ? Escaped.InputRange->first : Src.OffsetInInput(Escaped.Pos);
			Entry.Comment.Kind = Escaped.Kind;
			Entry.Comment.Notation = CommentRepository::NotationOf(Rules.Notation, Escaped.Text, false);
			CommentRepository::AttachRules(Rules.Notation, Entry.Comment);
			Entry.Comment.Format.IsTokenJoint = Escaped.IsTokenJoint;
			Entry.Comment.Placement.Side = Escaped.Kind == CommentKind::Trailing ? CommentPlacement::After : CommentPlacement::Before;
			const bool IsAfter = Escaped.Kind == CommentKind::Trailing && Escaped.Pos;
			const uint32_t Probe = Escaped.Pos - IsAfter;
			TSNode Anchor = ts_node_named_descendant_for_byte_range(RootNode, Probe, Probe);
			// 後続の構文を持たない退避コメントは，根の後の境界に属する
			if(!IsAfter && Probe >= LastCodeEnd) {
				Anchor = RootNode;
				Entry.Comment.Placement.Side = CommentPlacement::After;
			}
			// 行末でないコメントを退避した間隙では，包含する構文の中の空白の後のトークンを説明対象とする
			// 範囲の演算子直後の空白を，左辺から始まる範囲全体の先行と読まない（整形仕様 8.1, 8.2, 8.5）
			if(Escaped.Kind != CommentKind::Trailing && !ts_node_is_null(Anchor)) {
				uint32_t Following = Probe;
				const uint32_t End = ts_node_end_byte(Anchor);
				while(Following < End) {
					const size_t Width = TextEdit::IntertokenSpaceAt(Src, Reading, Following);
					if(!Width) break;
					Following += static_cast<uint32_t>(Width);
				}
				if(Probe < Following && Following < End) Anchor = ts_node_named_descendant_for_byte_range(Anchor, Following, Following);
			}
			// 位置で始まる（行末の物は位置で終わる）最も外の構文
			for(
				TSNode Up = Src.GetParentOf(Anchor);
				!ts_node_is_null(Up) && !ts_node_eq(Up, RootNode) &&
				(IsAfter ? ts_node_end_byte(Up) : ts_node_start_byte(Up)) == (IsAfter ? Escaped.Pos : ts_node_start_byte(Anchor));
				Up = Src.GetParentOf(Up)
			) Anchor = Up;
			// テキストを保つ領域の中の物は最も外の領域の中，前処理の見出の独立コメントは見出の前
			for(TSNode Up = Anchor; !ts_node_is_null(Up); Up = Src.GetParentOf(Up)) {
				// 解析の為にマーカーへ置き換えた連結指定はコードの為，其の前後
				if(ParseAdapter::IsLinkageGuard(Src, Up)) {
					Anchor = Up;
					Entry.Comment.Placement.Side = Escaped.Kind == CommentKind::Trailing ? CommentPlacement::After : CommentPlacement::Before;
					break;
				}
				if(DoesHoldLiteralComments(Up)) {
					Anchor = Up;
					Entry.Comment.Placement.Side =
					Src.Is(Up, Role::PreprocNode) && Escaped.Kind == CommentKind::OwnLine ? CommentPlacement::Before : CommentPlacement::Inside;
					continue;
				}
				// 領域の外へ出た所での打切
				if(Entry.Comment.Placement.Side == CommentPlacement::Inside) break;
				if(!Src.Is(Up, Role::PreprocBranch)) continue;
				// 条件のブロックを成すディレクティブの見出の行の中の物（見出の外なら打切）
				TSNode Header = Src.GetFieldChild(Up, ChildRole::Cond);
				if(ts_node_is_null(Header)) Header = Src.GetFieldChild(Up, ChildRole::Name);
				if(Escaped.Kind == CommentKind::OwnLine && !ts_node_is_null(Header) && Escaped.Pos <= Src.GetEnd(Header)) {
					Anchor = ts_node_child(Up, 0);
					Entry.Comment.Placement.Side = CommentPlacement::Before;
				}
				break;
			}
			Entry.Anchor = ts_node_is_null(Anchor) ? RootNode : Anchor;
			PendingList.push_back(std::move(Entry));
		}
		// 投影が二分探索で引く分離したコメントの始まりの整列
		std::sort(Separated.begin(), Separated.end());
		// 並列収集の完了順に依らない原文コメント順への復元
		std::stable_sort(
			PendingList.begin(),
			PendingList.end(),
			[](const Pending &Left, const Pending &Right) -> bool {
				// コメントの開始位置順の比較結果の返戻
				return Left.Comment.OriginalOrder < Right.Comment.OriginalOrder;
			}
		);
		// 原文の形のテキストの記号と区切空白を除いた本文への分解（記号は記法が表す，整形仕様 4.2）
		bool HasEmbeddedDoc = false, HasBlockLineDoc = false;
		CommentGroupId InputGroup = 0;
		for(size_t Idx = 0; Idx < PendingList.size(); ++Idx) {
			Pending &Entry = PendingList[Idx];
			if(Idx) {
				const Pending &Prev = PendingList[Idx - 1];
				Entry.IsGapBefore = Prev.CommentEnd <= Entry.CommentStart &&
				CommentNormalizer::IsCommentGap(std::string_view(Src.data() + Prev.CommentEnd, Entry.CommentStart - Prev.CommentEnd));
			}
			CommentRepository::Decompose(Entry.Comment);
			// 解析用の入力から退避した物（範囲が空）は解析用の構文に無く，原文の本文の改行に従う（整形仕様 8.5.2 の文中の囲みの改行条件）
			if(HasCommentRestorations && Entry.Comment.Kind == CommentKind::Inline && Entry.CommentStart < Entry.CommentEnd) {
				// 本文の復元で戻した改行と，解析用の構文に残る改行を区別する
				Entry.Comment.Format.ShouldSeparateLogicalLines =
				std::string_view(Src.data() + Entry.CommentStart, Entry.CommentEnd - Entry.CommentStart).find('\n') != std::string_view::npos;
			}
			HasEmbeddedDoc = HasEmbeddedDoc || Entry.Comment.Notation == CommentNotation::RubyEmbeddedDocument;
			HasBlockLineDoc = HasBlockLineDoc || CommentRepository::IsBlockLineDoc(Entry.Comment);
			// 原文のドキュメント境界は，空行に依らず同じアンカーの同じ側に同じ行記法で続く範囲とし，本文正規化の所属と区別する（整形仕様 2.2, 2.3, 8.4）
			if(Idx) {
				if(
					const Pending &Prev = PendingList[Idx - 1];
					Prev.Comment.Notation != Entry.Comment.Notation || CommentRepository::IsBlockNotation(Prev.Comment.Notation) ||
					Prev.Comment.Notation == CommentNotation::RubyEmbeddedDocument || !ts_node_eq(Prev.Anchor, Entry.Anchor) ||
					Prev.Comment.Placement.Side != Entry.Comment.Placement.Side || Entry.CommentStart < Prev.CommentEnd || !Entry.IsGapBefore
				) ++InputGroup;
			}
			Entry.Comment.Format.InputGroup = InputGroup;
		}
		// 行毎の記号を持たない埋込ドキュメントの，出力する行コメントと同じ論理行毎の記録への分割（整形仕様 8.3，8.5）
		// 開始記号・終端記号の行の残りも記録とし，囲みの開始記号・終端記号だけの行と同じく，空の行は空のコメント行として配置の段が除く
		if(HasEmbeddedDoc && Rules.Notation.IsAvailable(CommentNotation::RubyEmbeddedDocument)) {
			// 論理行の本文と原文の物理行の範囲
			struct LineSpan {
				std::string_view Text; // 論理行の本文
				uint32_t Start; // 物理行の始まり
				uint32_t End; // 物理行の終わり
			};
			std::vector<Pending> Split;
			Split.reserve(PendingList.size());
			// 後の記録が同じアンカーで空白だけを挟んで続く埋込ドキュメントか（境の開始記号・終端記号の行の空の記録は，続く埋込ドキュメントの論理行でない為に作らない）
			std::vector<uint8_t> JoinsNext(PendingList.size(), 0);
			for(size_t Idx = 0; Idx + 1 < PendingList.size(); ++Idx) {
				const Pending &Left = PendingList[Idx], &Right = PendingList[Idx + 1];
				JoinsNext[Idx] = Left.Comment.Notation == CommentNotation::RubyEmbeddedDocument &&
				Right.Comment.Notation == CommentNotation::RubyEmbeddedDocument && ts_node_eq(Left.Anchor, Right.Anchor) && Right.IsGapBefore;
			}
			for(size_t Idx = 0; Idx < PendingList.size(); ++Idx) {
				Pending &Entry = PendingList[Idx];
				if(Entry.Comment.Notation != CommentNotation::RubyEmbeddedDocument) {
					Split.push_back(std::move(Entry));
					continue;
				}
				// 本文に在る終端記号は１つの囲みで保ち，行毎の記法の選択とは区別する
				const std::string_view Closer = CommentRepository::GetCloserOf(CommentNotation::RubyEmbeddedDocument);
				bool HasCloser = false;
				for(size_t Pos = 0; Pos < Entry.Comment.Text.size();) {
					if(CommentRepository::IsLineHeadWord(std::string_view(Entry.Comment.Text).substr(Pos), Closer)) {
						HasCloser = true;
						break;
					}
					Pos = std::min(Entry.Comment.Text.find('\n', Pos), Entry.Comment.Text.size()) + 1;
				}
				if(HasCloser) {
					// 終端記号を含む本文を１つの記録に保ち，枠だけの空の縁を除く
					std::string &Text = Entry.Comment.Text;
					if(Text.starts_with('\n')) Text.erase(0, 1);
					if(Text.ends_with('\n')) Text.pop_back();
					Split.push_back(std::move(Entry));
					continue;
				}
				const std::string Body = std::move(Entry.Comment.Text);
				Entry.Comment.Format.ShouldSeparateLogicalLines = false;
				// 分解が物理行毎に作った論理行
				std::vector<LineSpan> Lines;
				for(size_t Cursor = 0, LineStart = Entry.CommentStart; Cursor <= Body.size();) {
					const size_t End = std::min(Body.find('\n', Cursor), Body.size());
					const size_t LineEnd = std::min(Src.find('\n', LineStart), static_cast<size_t>(Entry.CommentEnd));
					Lines.push_back(
						{ std::string_view(Body).substr(Cursor, End - Cursor), static_cast<uint32_t>(LineStart), static_cast<uint32_t>(LineEnd) }
					);
					Cursor = End + 1;
					LineStart = LineEnd + 1;
				}
				// 続く埋込ドキュメントとの境の空の開始記号・終端記号の行を除く範囲
				size_t First = 0, Last = Lines.size();
				if(Idx && JoinsNext[Idx - 1] && Lines[First].Text.empty()) ++First;
				if(JoinsNext[Idx] && Last > First && Lines[Last - 1].Text.empty()) --Last;
				size_t ContentFirst = First, ContentLast = Last;
				while(ContentFirst < ContentLast && Lines[ContentFirst].Text.empty()) ++ContentFirst;
				while(ContentLast > ContentFirst && Lines[ContentLast - 1].Text.empty()) --ContentLast;
				for(size_t Idx = First; Idx < Last; ++Idx) {
					Pending &Piece = Split.emplace_back(Entry);
					Piece.Comment.Text = Lines[Idx].Text;
					Piece.Comment.IsEmbeddedEdge = Idx < ContentFirst || Idx >= ContentLast;
					Piece.CommentStart = Lines[Idx].Start;
					Piece.CommentEnd = Lines[Idx].End;
					Piece.IsGapBefore = Idx > First || Entry.IsGapBefore;
				}
			}
			PendingList = std::move(Split);
		}
		// 同じアンカーの同じ側に，空白だけを挟んで続く独立コメントのグループを記録（整形仕様 4.3, 4.4, 8.3）
		// ドキュメントの位置が確定した後，記法に従ってグループを分けて本文を正規化する
		CommentGroupId NextGroup = 0;
		for(size_t Begin = 0; Begin < PendingList.size();) {
			size_t End = Begin + 1;
			while(End < PendingList.size()) {
				// 同じアンカーの同じ側のコメントは出力で空行を除いて並ぶ為に空行を越えて纏め，別のアンカー・側のコメントは出力の配置で空行を挟み得る為に纏めない
				// グループを纏める記法はドキュメントの位置で変わる為，此処では並びだけを記録し，ドキュメントの位置が確定した後に分ける（整形仕様 4.3）
				if(
					const Pending &Prev = PendingList[End - 1], &Next = PendingList[End];
					!Prev.ShouldNormalizeLeading || !Next.ShouldNormalizeLeading || Next.CommentStart < Prev.CommentEnd ||
					!ts_node_eq(Prev.Anchor, Next.Anchor) || Prev.Comment.Placement.Side != Next.Comment.Placement.Side || !Next.IsGapBefore
				) break;
				++End;
			}
			for(size_t Idx = Begin; Idx < End; ++Idx) PendingList[Idx].Comment.Format.Group = NextGroup;
			++NextGroup;
			Begin = End;
		}
		// 同じアンカーの同じ側にコードを挟まずに続くコメント（間の空行と，同じ行に並ぶ行末・文中のコメントを含む）を，記法に依らず括弧・クォートの対応の単位として記録（整形仕様 8.3）
		CommentGroupId NextPairing = 0;
		for(size_t Idx = 0; Idx < PendingList.size(); ++Idx) {
			if(Idx) {
				if(
					const Pending &Prev = PendingList[Idx - 1], &Next = PendingList[Idx];
					Next.CommentStart < Prev.CommentEnd || !ts_node_eq(Prev.Anchor, Next.Anchor) ||
					Prev.Comment.Placement.Side != Next.Comment.Placement.Side || !Next.IsGapBefore
				) ++NextPairing;
			}
			PendingList[Idx].Comment.Format.PairingGroup = NextPairing;
		}
		// 同じアンカーの連続する行形式のドキュメントを，１つの記録へ統合（整形仕様 8.5）
		// 記法の定義が同じドキュメント形式として採用する行と囲みを共通経路へ通す
		// 入力の記法は保ち，出力の記法は配置の段で選ぶ
		if(HasBlockLineDoc) {
			std::vector<Pending> Merged;
			Merged.reserve(PendingList.size());
			for(size_t Idx = 0; Idx < PendingList.size();) {
				if(!CommentRepository::IsBlockLineDoc(PendingList[Idx].Comment)) {
					Merged.push_back(std::move(PendingList[Idx++]));
					continue;
				}
				// 同じアンカーの同じ側で空白（空行を含む）だけを挟んで続く同じ記法のドキュメントの行
				const Pending &First = PendingList[Idx];
				size_t End = Idx + 1;
				while(
					End < PendingList.size() && CommentRepository::IsBlockLineDoc(PendingList[End].Comment) &&
					PendingList[End].Comment.Format.InputGroup == First.Comment.Format.InputGroup
				) ++End;
				Pending Doc = std::move(PendingList[Idx]);
				for(size_t Next = Idx + 1; Next < End; ++Next) Doc.Comment.Text.append("\n").append(PendingList[Next].Comment.Text);
				Doc.Comment.Format.ShouldSeparateLogicalLines = Doc.Comment.Text.find('\n') != std::string::npos;
				Doc.CommentEnd = PendingList[End - 1].CommentEnd;
				Merged.push_back(std::move(Doc));
				Idx = End;
			}
			PendingList = std::move(Merged);
		}
		// 処理系がエンコーディング宣言を読む頭部はコードより前のコメントだけの行の為，全てのコードより前の独立コメントだけが出力で其処へ置かれ得る（整形仕様 5.1）
		uint32_t FirstCode = 0;
		if(Reading.HasSingleLineEncodingHeader || Reading.HasConditionalSecondLineEncoding) {
			const std::span<const ParsedChild>::iterator Code = std::ranges::find_if(
				RootChildren,
				[&Src](const ParsedChild &Child) -> bool {
					// コメントでない子かの返戻
					return !Src.Is(Child.Node, Role::Comment);
				}
			);
			FirstCode = Code == RootChildren.end() ? UINT32_MAX : ts_node_start_byte(Code->Node);
		}
		// 統合後の原文順に依る出力通番号の確定
		for(size_t Idx = 0; Idx < PendingList.size(); ++Idx) {
			PendingList[Idx].Comment.OriginalOrder = Idx;
			PendingList[Idx].Comment.Format.CanBeEncodingHeader =
			PendingList[Idx].Comment.Kind == CommentKind::OwnLine && PendingList[Idx].CommentStart < FirstCode;
			Result.RecordRanges.emplace_back(
				Src.OffsetInInput(PendingList[Idx].CommentStart),
				Src.OffsetInInput(PendingList[Idx].CommentEnd)
			);
		}
		// 除く範囲の昇順整列（投影が二分探索で引く）
		std::sort(
			DeleteRanges.begin(),
			DeleteRanges.end(),
			[](const DeleteRange &Left, const DeleteRange &Right) -> bool {
				// 削除範囲の開始位置順の比較結果の返戻
				return Left.Begin < Right.Begin;
			}
		);
		// 重複・隣接する範囲の結合（投影は重ならない範囲を前提に引く）
		if(!DeleteRanges.empty()) {
			// 圧縮済範囲の末尾位置
			size_t Write = 0;
			// 整列済範囲の其の場圧縮
			for(size_t Read = 1; Read < DeleteRanges.size(); ++Read) {
				if(DeleteRanges[Read].Begin <= DeleteRanges[Write].End) {
					if(DeleteRanges[Read].End > DeleteRanges[Write].End) DeleteRanges[Write].End = DeleteRanges[Read].End;
					DeleteRanges[Write].IsJoinable = DeleteRanges[Write].IsJoinable && DeleteRanges[Read].IsJoinable;
					DeleteRanges[Write].IsSpaceLike = DeleteRanges[Write].IsSpaceLike || DeleteRanges[Read].IsSpaceLike;
					DeleteRanges[Write].IsEmpty = DeleteRanges[Write].IsEmpty && DeleteRanges[Read].IsEmpty;
					DeleteRanges[Write].IsJoint = DeleteRanges[Write].IsJoint || DeleteRanges[Read].IsJoint;
					DeleteRanges[Write].DoesCommentReadAsSpace =
					DeleteRanges[Write].DoesCommentReadAsSpace && DeleteRanges[Read].DoesCommentReadAsSpace;
					DeleteRanges[Write].DoesSpaceChangeSign = DeleteRanges[Write].DoesSpaceChangeSign || DeleteRanges[Read].DoesSpaceChangeSign;
				} else DeleteRanges[++Write] = DeleteRanges[Read];
			}
			DeleteRanges.resize(Write + 1);
		}
		// 除いた跡へ補う区切（トークンの融合境界と文の境界を保つ物）の確定と，投影が原文を読む時に除く範囲の記録
		Result.Separations.reserve(DeleteRanges.size());
		for(const DeleteRange &Range : DeleteRanges) {
			// 除く範囲の隣接字
			const unsigned char Before = Range.Begin ? Src.data()[Range.Begin - 1] : '\0';
			const unsigned char After = Range.End < Src.size() ? Src.data()[Range.End] : '\0';
			// コメント除去で演算子・単位を融合させず（括弧・区切に接する所は融合しない為に補わない），CSS の加減算と値の境界を保持
			const bool IsTokenBoundary = IsIdentifierChar(Before) && IsIdentifierChar(After) ||
			Before && After && !std::isspace(Before) && !std::isspace(After) && !IsOpenBracketChar(Before) && !IsCloseBracketChar(Before) &&
			!IsListSeparatorChar(Before) && !IsOpenBracketChar(After) && !IsCloseBracketChar(After) && !IsListSeparatorChar(After);
			const std::string_view Removed(Src.data() + Range.Begin, Range.End - Range.Begin);
			// 改行を含むコメントの自動セミコロン挿入の境界の保持
			const bool IsLineBoundary = !Rules.IsWhitespaceSemantic && !Range.IsJoinable && (
				Removed.find('\n') != std::string_view::npos || Reading.CanCommentLineSeparatorsEndStmts && std::ranges::any_of(
					Reading.CommentLineBreaks,
					[&Removed](const std::string_view Break) -> bool {
						// 行の区切のテキストを含むかの返戻
						return Removed.find(Break) != std::string_view::npos;
					}
				)
			);
			// CSS / SCSS のコメントは空白に為らず，空白では同じトークン列を表せない為，融合する境界の物は其の境界へ置き直す（整形仕様 5.3.3，8.5.3）
			// Sass が空白と読むセレクターの中のコメントと，記録しない本文の無い囲みの融合する境界は，空白１つで表す
			const bool IsGlued = Before && After && !std::isspace(Before) && !std::isspace(After);
			const bool IsFused = Rules.IsWhitespaceSemantic && !Range.IsSpaceLike && IsGlued &&
			SyntaxRules::CanFuseDimensionTokens(Before, std::string_view(Src).substr(Range.End));
			// 融合し，又は演算子の読みが変わる境界の本文の無い囲みで，空白で表すと読みが変わり得る物は置き換えない（整形仕様 2.1，5.3.3）
			const bool IsEmptyJoint = Range.IsEmpty && (IsFused || Range.IsJoint);
			if(
				IsEmptyJoint && !SyntaxRules::CanSeparateBySpace(
					Before,
					std::string_view(Src).substr(Range.End),
					Range.DoesCommentReadAsSpace,
					Range.DoesSpaceChangeSign
				)
			) {
				throw FormatLimitExceeded(
					"an empty comment separates tokens that a space can read differently",
					FailureReason::FormatterDefect
				);
			}
			const std::string_view Separator = Rules.IsWhitespaceSemantic && IsGlued && (Range.IsSpaceLike || IsEmptyJoint) ?
			" " :
			Rules.IsWhitespaceSemantic ? "" : IsLineBoundary ? "\n" : IsTokenBoundary ? " " : "";
			Result.Separations.push_back({ Range.Begin, Range.End, Separator, IsFused && !Range.IsEmpty });
		}
		// アンカーのノードへの紐付
		for(Pending &Entry : PendingList) {
			// 原文の行末の物の前置区切に含む水平タブの数（整形仕様 8.1）
			if(Entry.Comment.Kind == CommentKind::Trailing && Entry.CommentStart < Entry.CommentEnd) {
				if(
					const std::pair<uint32_t, size_t> Separator = TextEdit::SeparatorBefore(Src, Src.GetReading(), Entry.CommentStart);
					Separator.first && Src[Separator.first - 1] != '\n'
				) Entry.Comment.Format.LeadingTabCount = Separator.second;
			}
			Result.Attach(Src, Entry.Anchor, Entry.Comment.Placement.Side == CommentPlacement::Before, std::move(Entry.Comment));
		}
		// 分離の結果の返戻
		return Result;
	}
} // namespace Core
