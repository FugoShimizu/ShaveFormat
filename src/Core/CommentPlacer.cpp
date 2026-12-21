#include "CommentPlacer.hpp"
#include "CommentRepository.hpp"
#include "OutputPosition.hpp"
#include "../Util/CharClass.hpp"
#include "../Util/CommentNormalizer.hpp"
#include "../Util/FormatLimitExceeded.hpp"
#include "../Util/LayoutTypes.hpp"
#include "../Util/ParserAllocator.hpp"
#include "../Util/StableOrder.hpp"
#include "../Util/TextEdit.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Core {
	/**
	 * 行末迄を本文とするコメントかの判定関数
	 * 行コメントは１度置くと後続の挿入が種別に依らず其の本文へ吸われる為，並べて良いかの判定に用いる
	 * @param Text コメント本文
	 * @return `//` / `#` で始まるなら `true`
	 */
	bool CommentPlacer::IsLineCommentStart(const std::string_view Text) {
		// 行末迄を本文とするコメントかの返戻
		return Text.starts_with(CommentRepository::GetOpenerOf(CommentNotation::SlashLine)) ||
		Text.starts_with(CommentRepository::GetOpenerOf(CommentNotation::HashLine));
	}

	/**
	 * テキストの位置を含む断片の取得関数
	 * 断片数 F に対し O(log(F + 1))
	 * @param Code 変更不能なコードの出力
	 * @param Offset テキストの位置
	 * @return 位置を含む断片（行末の位置は其の行）
	 */
	uint32_t CommentPlacer::GetFragmentAt(const LaidOutCode &Code, const uint32_t Offset) {
		// 位置を含むコード断片の探索
		const std::span<const CodeFragment> Fragments = Code.GetFragments();
		const std::span<const CodeFragment>::iterator After = std::upper_bound(
			Fragments.begin(),
			Fragments.end(),
			Offset,
			[](const uint32_t Val, const CodeFragment &Fragment) -> bool {
				// 断片の始まりとの比較の返戻
				return Val < Fragment.Start;
			}
		);
		// 位置以前に始まる最後の断片の返戻
		return After == Fragments.begin() ? 0 : static_cast<uint32_t>(After - Fragments.begin() - 1);
	}

	/**
	 * テキストの位置の後に同じ行のコードが続くかの判定関数
	 * 断片数 F，トークン片数 P に対し O(log(F + 1) + log(P + 1))
	 * @param Code 変更不能なコードの出力
	 * @param Offset テキストの位置
	 * @return 位置から行末迄に空白以外の字が在れば `true`
	 */
	bool CommentPlacer::IsFollowedByCode(const LaidOutCode &Code, const uint32_t Offset) {
		// 後続のトークン片の取得
		const CodePiece *const Next = Code.GetPieceFrom(Offset);
		// 行の中の位置より後で終わるトークン片の有無の返戻（トークン片は区切の空白を含まない）
		return Next && Next->Start < Code.GetFragments()[GetFragmentAt(Code, Offset)].End;
	}

	/**
	 * 同じ行の位置以後の最初のコードの位置の取得関数
	 * 断片数 F，トークン片数 P に対し O(log(F + 1) + log(P + 1))
	 * @param Code 変更不能なコードの出力
	 * @param Offset テキストの位置
	 * @return 位置以後で区切の空白でない最初の位置（同じ行にコードが続かなければ行末）
	 */
	uint32_t CommentPlacer::GetContentFrom(const LaidOutCode &Code, const uint32_t Offset) {
		// 位置を含む行とトークン片の取得
		const CodeFragment &Line = Code.GetFragments()[GetFragmentAt(Code, Offset)];
		const CodePiece *const Next = Code.GetPieceFrom(Offset);
		// 同じ行のコードの位置か行末の返戻
		return Next && Next->Start < Line.End ? std::max(Offset, Next->Start) : std::max(Offset, Line.End);
	}

	/**
	 * トークン片の形の判定関数
	 * @param Piece トークン片（`nullptr` を許す）
	 * @param Shapes 求める形の何れか (`CodePiece::Shape`)
	 * @return トークン片が形の何れかを持てば `true`
	 */
	bool CommentPlacer::HasShape(const CodePiece *const Piece, const uint16_t Shapes) {
		// 形の有無の返戻
		return Piece && Piece->Shapes & Shapes;
	}

	/**
	 * テキストの位置の前に同じ行のコードが在るかの判定関数
	 * 断片数 F，トークン片数 P に対し O(log(F + 1) + log(P + 1))
	 * @param Code 変更不能なコードの出力
	 * @param Offset テキストの位置
	 * @return 行頭のタブの後から位置迄に空白以外の字が在れば `true`
	 */
	bool CommentPlacer::IsAfterCode(const LaidOutCode &Code, const uint32_t Offset) {
		// 位置を含む行と先行トークンの取得
		const CodeFragment &Line = Code.GetFragments()[GetFragmentAt(Code, Offset)];
		const CodePiece *const First = Code.GetPieceFrom(Line.Start);
		// 行の中の位置より前に始まるトークン片の有無の返戻（トークン片は行を跨がない）
		return First && First->Start < Offset && First->Start < Line.End;
	}

	/**
	 * テキストの位置の字を含むトークン片の取得関数
	 * トークン片数 P に対し O(log(P + 1))
	 * @param Code 変更不能なコードの出力
	 * @param Offset テキストの位置
	 * @return 位置の字を含むトークン片（区切空白・インデント・改行の位置は `nullptr`）
	 */
	const CodePiece *CommentPlacer::GetPieceCovering(const LaidOutCode &Code, const uint32_t Offset) {
		// 位置を含むトークン片の取得
		const CodePiece *const Found = Code.GetPieceFrom(Offset);
		// 位置の字を含むトークン片の返戻
		return Found && Found->Start <= Offset ? Found : nullptr;
	}

	/**
	 * 置けないコメントの脱落の可否の確認関数
	 * 通常コメントは種別・所属・コードの意味を保てる位置が無ければ除き，計画に含めず，理由を控える（整形仕様 8.6）
	 * O(1)
	 * @param IsRequired 脱落を許さない記録か
	 * @param Reason 置けない理由
	 * @param Noted 記録の理由の格納先
	 * @throws FormatLimitExceeded 保護する記録を置けない場合
	 */
	void CommentPlacer::ConfirmDrop(const bool IsRequired, const std::string_view Reason, std::string_view &Noted) {
		// 保持必須のコメントの配置失敗の通知
		if(IsRequired) {
			throw FormatLimitExceeded("a documentation comment has no placement that keeps its contract", FailureReason::FormatterDefect);
		}
		// 脱落の理由の控え
		Noted = Reason;
		// 終了
		return;
	}

	/**
	 * ノードが性質の何れかを持つかの判定関数
	 * 所属の数 S に対し O(log(S + 1))
	 * @param Membership 記録のアンカーの所属
	 * @param Node ノード（無を許す）
	 * @param Traits 求める性質の和 (`NodeMembership::Trait`)
	 * @return 所属に在るノードが性質の何れかを持てば `true`
	 */
	bool CommentPlacer::HasTrait(const AnchorMembership &Membership, const NodeId Node, const uint32_t Traits) {
		// 性質の有無の返戻
		return MemberOf(Membership, Node).Traits & Traits;
	}

	/**
	 * ノードの所属の取得関数
	 * 所属の数 S に対し O(log(S + 1))
	 * @param Membership 記録のアンカーの所属
	 * @param Node ノード（無を許す）
	 * @return ノードの所属（所属に無いノードと無は親子・兄弟・性質を持たない所属）
	 */
	const NodeMembership &CommentPlacer::MemberOf(const AnchorMembership &Membership, const NodeId Node) {
		// 所属に無いノードの空の所属
		static const NodeMembership Absent;
		const std::vector<std::pair<NodeId, NodeMembership>>::const_iterator Found = std::lower_bound(
			Membership.Members.begin(),
			Membership.Members.end(),
			Node,
			[](const std::pair<NodeId, NodeMembership> &Entry, const NodeId Wanted) -> bool {
				// 番号の比較の返戻
				return Entry.first < Wanted;
			}
		);
		// ノードの所属の返戻
		return Found == Membership.Members.end() || Found->first != Node ? Absent : Found->second;
	}

	/**
	 * ノードの親の取得関数
	 * 所属の数 S に対し O(log(S + 1))
	 * @param Membership 記録のアンカーの所属
	 * @param Node ノード（無を許す）
	 * @return 親（根・無・所属に無いノードは無）
	 */
	NodeId CommentPlacer::ParentOf(const AnchorMembership &Membership, const NodeId Node) {
		// 親の返戻
		return MemberOf(Membership, Node).Parent;
	}

	/**
	 * ノードの出力上の範囲の取得関数
	 * O(1)
	 * @param Anchors アンカーの位置表
	 * @param Node ノード（無を許す）
	 * @return 出力上の範囲（範囲の表の外のノードと無は出力に現れない範囲）
	 */
	const NodeSpan &CommentPlacer::SpanOf(const AnchorPositionMap &Anchors, const NodeId Node) {
		// 範囲の表の外のノードの出力に現れない範囲
		static const NodeSpan Absent;
		// ノードの範囲の返戻
		return Node < Anchors.Nodes.size() ? Anchors.Nodes[Node] : Absent;
	}

	/**
	 * アンカーの後の文中コメントの置場の取得関数（整形仕様 8.5）
	 * 原文でコメントとアンカーの間に在った無名のトークンを同じ行の中で飛ばし，アンカーの後に同じ行のコードが続けばアンカーの直後へ置く
	 * 続かなければアンカーを終える区切・閉じのトークンの前，其れも無ければアンカーの直前へ置く
	 * 調べる子・兄弟の数 T（最後のトークンは控えの無いノードの子だけ），後続コードを調べるトークン数 K，断片数 F，トークン片数 P に対し平均 O(T + (K + 1)(log(F + 1) + log(P + 1)))
	 * @param Code 変更不能なコードの出力
	 * @param Membership 記録のアンカーの所属
	 * @param Record コメントの記録
	 * @param HasInner アンカーの中のノードに紐付いた他のコメントが有るか
	 * @param InsideTokens アンカー毎に共有する配置済の無名トークンの位置
	 * @param LastTokens 降りたノード毎に共有する最後のトークン
	 * @return 置場のテキストの位置（置けなければ `std::nullopt`）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む識別子が位置表に無い場合
	 */
	std::optional<uint32_t> CommentPlacer::InlineAfter(
		const LaidOutCode &Code,
		const AnchorMembership &Membership,
		const CommentRecord &Record,
		const bool HasInner,
		std::unordered_map<NodeId, std::vector<uint32_t>> &InsideTokens,
		std::unordered_map<NodeId, NodeId> &LastTokens
	) {
		// アンカーの位置と所属と文中コメントの配置候補の取得
		const AnchorPositionMap &Anchors = Code.GetAnchors();
		const NodeId Anchor = Record.Anchor;
		const NodeSpan &Span = SpanOf(Anchors, Anchor);
		// アンカーの中の無名のトークンの前（数が減った時は最後のトークンの前）
		if(Record.Placement.Side == CommentPlacement::Inside) {
			using TokenIter = std::unordered_map<NodeId, std::vector<uint32_t>>::iterator;
			const std::pair<TokenIter, bool> Added = InsideTokens.try_emplace(Anchor);
			std::vector<uint32_t> &Tokens = Added.first->second;
			if(Added.second) {
				for(NodeId Child = MemberOf(Membership, Anchor).First; Child != NoNode; Child = MemberOf(Membership, Child).Next) {
					if(!(MemberOf(Membership, Child).Traits & NodeMembership::Named) && SpanOf(Anchors, Child).IsPlaced) {
						Tokens.push_back(SpanOf(Anchors, Child).Start);
					}
				}
			}
			// トークンの前か，トークンが無い事の返戻
			return Tokens.empty() ?
			std::nullopt :
			std::optional<uint32_t>(Tokens[std::min<size_t>(Record.Placement.TokensBefore, Tokens.size() - 1)]);
		}
		// アンカーの後に同じ行で続く同じ親の無名のトークンを飛ばした後（閉トークンと行末の前で止める）
		// 構文正規化で除いたアンカーの直後のトークンは，位置を動かさずに数える
		if(Record.Placement.TokensBefore) {
			std::optional<uint32_t> RunEnd;
			uint16_t Taken = std::min(MemberOf(Membership, Anchor).RemovedAfter, Record.Placement.TokensBefore);
			for(
				NodeId Next = MemberOf(Membership, Anchor).Next;
				Next != NoNode && Taken < Record.Placement.TokensBefore;
				Next = MemberOf(Membership, Next).Next
			) {
				if(!SpanOf(Anchors, Next).IsPlaced) continue;
				if(
					MemberOf(Membership, Next).Traits & (NodeMembership::Named | NodeMembership::CloserToken) ||
					SpanOf(Anchors, Next).StartFragment != Span.EndFragment || !IsFollowedByCode(Code, SpanOf(Anchors, Next).End)
				) break;
				RunEnd = SpanOf(Anchors, Next).End;
				++Taken;
			}
			// 飛ばしたトークンの後の返戻
			if(RunEnd) return RunEnd;
		}
		// アンカーの後に同じ行のコードが続く場合はアンカーの直後（空の括弧が続けば其の中）
		if(IsFollowedByCode(Code, Span.End)) {
			const uint32_t After = GetContentFrom(Code, Span.End);
			const CodePiece *const Next = Code.GetPieceAt(After);
			const bool IsEmptyParens = HasShape(Next, CodePiece::StartsEmptyParens) ||
			HasShape(Next, CodePiece::IsOpenParen) && HasShape(Code.GetPieceAt(Next->End), CodePiece::StartsCloseParen);
			// アンカーの直後か空の括弧の中の返戻
			return IsEmptyParens ? After + 1 : Span.End;
		}
		// アンカーの最後のトークン（文字列等のテキストは１つのトークン，降りた各ノードの答を控え，同じノードの子を読み直さない）
		NodeId Last = Anchor;
		std::vector<NodeId> Descended;
		std::unordered_map<NodeId, NodeId>::const_iterator Known = LastTokens.find(Last);
		while(Known == LastTokens.end()) {
			Descended.push_back(Last);
			if(MemberOf(Membership, Last).First == NoNode || MemberOf(Membership, Last).Traits & NodeMembership::LiteralInterior) break;
			NodeId Child = NoNode;
			for(
				NodeId Candidate = MemberOf(Membership, Last).First;
				Candidate != NoNode;
				Candidate = MemberOf(Membership, Candidate).Next
			) if(SpanOf(Anchors, Candidate).IsPlaced) Child = Candidate;
			if(Child == NoNode) break;
			Last = Child;
			Known = LastTokens.find(Last);
		}
		if(Known != LastTokens.end()) Last = Known->second;
		for(const NodeId Node : Descended) LastTokens.emplace(Node, Last);
		// 最後のトークンが同じ行のコードの後のアンカーを終える区切・閉じのトークンか，アンカーの中に他のコメントが有れば其のトークンの前
		if(
			const NodeSpan &LastSpan = SpanOf(Anchors, Last);
			Last != Anchor && LastSpan.Start > Span.Start && IsAfterCode(Code, LastSpan.Start)
		) {
			// 其のトークンの前の返戻
			if(
				const bool IsTerminator = !(MemberOf(Membership, Last).Traits & NodeMembership::Named) && MemberOf(Membership, Last).Traits & (
					NodeMembership::StmtTerminator | NodeMembership::Comma | NodeMembership::ClosingParen | NodeMembership::ClosingSquare |
					NodeMembership::ClosingBrace
				);
				HasInner || IsTerminator
			) return LastSpan.Start;
		}
		// アンカーの直前か，アンカーの中に他のコメントが有り順を保てない事の返戻
		return HasInner || Anchor == Membership.Root ? std::nullopt : std::optional<uint32_t>(Span.Start);
	}

	/**
	 * テキストの位置の直前が空の波括弧かの判定関数
	 * トークン片数 P に対し O(log(P + 1))
	 * @param Code 変更不能なコードの出力
	 * @param Offset テキストの位置
	 * @return 位置の前の２字が `{}` なら `true`
	 */
	bool CommentPlacer::IsAfterEmptyBraces(const LaidOutCode &Code, const uint32_t Offset) {
		// 位置の直前のトークン片の取得
		const CodePiece *const Last = Offset ? GetPieceCovering(Code, Offset - 1) : nullptr;
		// 位置で終わるトークン片の無い事の返戻
		if(!Last || Last->End != Offset) return false;
		const CodePiece *const Open = Last->Start ? GetPieceCovering(Code, Last->Start - 1) : nullptr;
		// 開波括弧のトークン片に密着した閉波括弧だけのトークン片の返戻
		return Last->End - Last->Start == 1 && Last->Shapes & CodePiece::StartsClosingBrace && Open && Open->End == Last->Start &&
		Open->Shapes & CodePiece::EndsOpeningBrace;
	}

	/**
	 * アンカーの直前に続く無名のトークンの並びの始まりの取得関数
	 * 原文でコメントとアンカーの間に在ったトークンの数だけ遡り，閉括弧・名前付のノードとアンカーを含まないノードのトークンで止める
	 * 構文正規化で除いたトークンは，原文で其のトークンが前に在ったノードの位置で動かずに数える
	 * 辿る祖先・兄弟の数 T に対し O(T + 1)（出力に現れない兄弟も数える）
	 * @param Code 変更不能なコードの出力
	 * @param Membership 記録のアンカーの所属
	 * @param Anchor アンカーのノード
	 * @param Limit 遡るトークンの数の上限
	 * @return 遡ったトークンの始まり（遡れなければアンカーの始まり）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む識別子が位置表に無い場合
	 */
	uint32_t CommentPlacer::TokenRunStart(
		const LaidOutCode &Code,
		const AnchorMembership &Membership,
		const NodeId Anchor,
		const uint16_t Limit
	) {
		// アンカーの位置と先行トークン数の取得
		const AnchorPositionMap &Anchors = Code.GetAnchors();
		uint32_t Start = SpanOf(Anchors, Anchor).Start;
		uint16_t Taken = 0;
		// 原文でノードの直前に在り，構文正規化で除いた無名トークンを位置を動かさずに数える
		const auto TakeRemoved = [&Membership, &Taken, Limit](const NodeId Node) -> void {
			Taken = static_cast<uint16_t>(Taken + std::min(MemberOf(Membership, Node).RemovedBefore, static_cast<uint16_t>(Limit - Taken)));
			// 終了
			return;
		};
		for(NodeId Cur = Anchor; Taken < Limit;) {
			TakeRemoved(Cur);
			NodeId Prev = MemberOf(Membership, Cur).Prev;
			while(Taken < Limit && Prev == NoNode) {
				const NodeId Parent = MemberOf(Membership, Cur).Parent;
				if(Parent == NoNode) break;
				Cur = Parent;
				TakeRemoved(Cur);
				Prev = MemberOf(Membership, Cur).Prev;
			}
			if(Taken == Limit) break;
			// 出力に現れないトークンの読飛
			while(Prev != NoNode && !SpanOf(Anchors, Prev).IsPlaced && !(MemberOf(Membership, Prev).Traits & NodeMembership::Named)) {
				Prev = MemberOf(Membership, Prev).Prev;
			}
			if(
				Prev == NoNode || MemberOf(Membership, Prev).First != NoNode || MemberOf(Membership, Prev).Traits &
				(NodeMembership::Named | NodeMembership::ClosingParen | NodeMembership::ClosingSquare | NodeMembership::ClosingBrace)
			) break;
			Start = SpanOf(Anchors, Prev).Start;
			Cur = Prev;
			++Taken;
		}
		// 遡ったトークンの始まりの返戻
		return Start;
	}

	/**
	 * 独立・行末の通常コメントの規約の行形式のテキストの取得関数（整形仕様 8.5 の記法の選択）
	 * 一般の囲み，ドキュメントでない位置のドキュメントの記法，採用記法と異なる一般の行記法（PHP の `#`）の本文の論理行を採用する行記法で合成し，開始記号・終端記号だけの行を落とす
	 * 採用記法の行コメントの独立・行末の記録，行記法の行末の前のメンバーのドキュメントと埋込ドキュメントの独立した記録も，整形仕様 8.3 で正規化した論理行を行コメントで保てない物は論理行毎に記法を選ぶ
	 * 行コメントで保てない論理行は同じ種別で合法な囲み（ドキュメントの行記法は同じ形式と説明対象のドキュメントの囲み，其の他は一般の囲み，無い文法は独立行の埋込ドキュメント）へ移し，合法な囲みの無い物は整形仕様 8.6 に委ねる
	 * 揃える記法で記号の一部と為る頭（前のメンバーのドキュメントの頭）だけを密着させ，其の他の記号で始まる本文は区切空白の後へ置く
	 * 揃えた行が別の記法・エンコーディング宣言に為る論理行は，密着を外して避け，避けれなければ行コメントで保てない行とする
	 * 元記録と出力本文の長さの和 N，記法の登録語数 W に対し O((W + 1)(N + 1))
	 * @param Rules 投影済の記法
	 * @param Record コメントの記録
	 * @param Text 正規化した出力記法の本文
	 * @param Composed 配置候補の合成済のテキスト
	 * @param IsDoc ドキュメントか（ドキュメントの二重星の囲みは揃えない）
	 * @param IsOpaque 行形式へ揃えると読み直せなく為る範囲へ置くか（入力の行記法で保てない論理行だけを置き直す）
	 * @return 行形式のテキスト（既に行形式で保てる記録と行形式で本文を保てない１つの囲みの記録は空）
	 * @throws FormatLimitExceeded 記録が記法の定義を持たない場合（フォーマッターの不具合）
	 * @throws FormatLimitExceeded ドキュメントの論理行を行コメントで保てない場合（脱落を許さないコメントを置けない失敗，整形仕様 8.5，8.6）
	 * @throws std::bad_alloc テキスト又は安全判定のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::string CommentPlacer::LineFormOf(
		const NotationRules &Rules,
		const CommentRecord &Record,
		const std::string_view Text,
		const std::string_view Composed,
		const bool IsDoc,
		const bool IsOpaque
	) {
		// 埋込ドキュメントの枠を１つに保ち，行記法へ変えない事の返戻
		if(
			Record.Notation == CommentNotation::RubyEmbeddedDocument &&
			CommentRepository::GetOutputNotationOf(Record) == CommentNotation::RubyEmbeddedDocument
		) return {};
		// 採用する行記法で置く記録の種類（グループを纏める記法と同じ定義）
		const CommentRepository::LinePlacement Placement = CommentRepository::GetLinePlacementOf(Record, IsDoc);
		// 通常の独立・行末コメントの採用記法
		const CommentOutputForm *const Plain = Rules.GetAdoptedFormOf(CommentUse::Plain);
		// 採用記法の行末の行コメントと行記法の前のメンバーのドキュメントも，行コメントで保てない論理行を合法な囲みへ移す（整形仕様 8.5）
		const bool IsTrailingLine = Placement == CommentRepository::LinePlacement::None && !IsDoc && Plain &&
		!CommentRepository::IsBlockNotation(Plain->Notation) && Record.Kind == CommentKind::Trailing && (
			Record.Notation == Plain->Notation || CommentRepository::IsKeptNotation(Rules, Record.Notation) ||
			!CommentRepository::IsBlockNotation(Record.Notation) && CommentRepository::IsMemberDoc(Rules, Record)
		);
		// 揃えない記録の返戻
		if(Placement == CommentRepository::LinePlacement::None && !IsTrailingLine) return {};
		const bool IsLineRecord = Placement == CommentRepository::LinePlacement::LineRecord || IsTrailingLine;
		// 各論理行へ記録の行記法の開始記号を付けて保つ記録（採用記法の行コメントと入力の記号を保つ行記法）
		const bool IsAdoptedLine = IsLineRecord && !CommentRepository::IsBlockNotation(Record.Notation) &&
		Record.Notation != CommentNotation::RubyEmbeddedDocument;
		// 行形式へ揃えない範囲で，入力の記法を其の儘保つ記録の返戻
		if(IsOpaque && !IsAdoptedLine) return {};
		// 各論理行を記録の記法の閉じた囲みにして保つ記録（入力の記号を保つ囲み）と，論理行を合成する記法
		const bool IsKeptBlock = IsLineRecord && CommentRepository::IsBlockNotation(Record.Notation) &&
		CommentRepository::IsKeptNotation(Rules, Record.Notation);
		const CommentNotation Generating = IsKeptBlock ? Record.Notation : Plain->Notation;
		const std::string_view Input = IsAdoptedLine ? Composed : Text;
		// 内容の有る論理行の本文
		std::vector<std::string_view> Lines, Bodies;
		for(size_t Cursor = 0; Cursor <= Input.size();) {
			const size_t End = std::min(Input.find('\n', Cursor), Input.size());
			std::string_view Body = Input.substr(Cursor, End - Cursor);
			Cursor = End + 1;
			if(IsAdoptedLine) {
				Lines.push_back(Body);
				Body.remove_prefix(std::min(CommentRepository::GetOpenerOf(Record.Notation).size(), Body.size()));
				if(Body.starts_with(' ')) Body.remove_prefix(1);
			}
			// 囲みの開始記号・終端記号だけの行の読飛
			if(!IsAdoptedLine && Body.find_first_not_of(" \t") == std::string_view::npos) continue;
			Bodies.push_back(Body);
		}
		// 本文を持たない囲みは行形式にすると本文を失う為に揃えない事の返戻（説明の無いドキュメントの概要の位置の空の論理行は採用記法の記号だけの行とする，整形仕様 8.3）
		if(Bodies.empty()) {
			return IsDoc && Record.Format.HasSummaryPlaceholder && !IsKeptBlock ?
			std::string(CommentRepository::GetOpenerOf(Generating)) :
			std::string();
		}
		// 論理行毎の行コメントのテキストと，行コメントで本文を保てるか
		std::vector<std::string> Generated;
		if(!IsAdoptedLine) Generated.reserve(Bodies.size());
		std::vector<uint8_t> IsLineSafe;
		// 入力の記号を保つ記法で別の記法と読まれる論理行を置き直す，採用記法の行コメントのテキスト
		std::vector<std::string> Replaced;
		Replaced.reserve(Bodies.size());
		for(size_t Idx = 0; Idx < Bodies.size(); ++Idx) {
			if(!IsAdoptedLine) {
				CommentRecord Part { std::string(Bodies[Idx]), Record.Placement };
				Part.Kind = Record.Kind;
				Part.Notation = Generating;
				Part.Format.Rules = Record.Format.Rules;
				// 揃える記法で記号の一部と為る頭だけを密着させる
				Part.Format.ShouldAttachFirstLine = !CommentRepository::GetSymbolHeadOf(Part, Bodies[Idx]).empty();
				Generated.push_back(CommentRepository::Compose(Part));
				Lines.push_back(Generated.back());
			}
			// 入力の行記法の儘の行は別の記法・宣言への読替でない為，記法の照合だけを行う（整形仕様 8.5）
			IsLineSafe.push_back(
				(IsKeptBlock ? CommentRepository::CanFrame(Rules, Bodies[Idx]) : CommentRepository::CanHoldInLineComment(Rules, Bodies[Idx])) &&
				(
					IsAdoptedLine ?
					CommentRepository::NotationOf(Rules, Lines[Idx], !Idx) == Record.Notation :
					CommentRepository::IsPlainLineText(Rules, Lines[Idx], Generating, Record.Format.CanBeEncodingHeader)
				)
			);
			// 其の記法で保てない論理行は，採用記法の行コメントで保てれば其の行コメントとする（整形仕様 8.5）
			if(
				(IsAdoptedLine && Record.Notation != Plain->Notation || IsKeptBlock) && !IsLineSafe.back() &&
				CommentRepository::CanHoldInLineComment(Rules, Bodies[Idx])
			) {
				CommentRecord Part { std::string(Bodies[Idx]), Record.Placement };
				Part.Kind = Record.Kind;
				Part.Notation = Plain->Notation;
				Part.Format.Rules = Record.Format.Rules;
				Part.Format.ShouldAttachFirstLine = !CommentRepository::GetSymbolHeadOf(Part, Bodies[Idx]).empty();
				if(
					std::string PlainText = CommentRepository::Compose(Part);
					CommentRepository::IsPlainLineText(Rules, PlainText, Plain->Notation, Record.Format.CanBeEncodingHeader)
				) {
					Replaced.push_back(std::move(PlainText));
					Lines[Idx] = Replaced.back();
					IsLineSafe.back() = 1;
				}
			}
		}
		const bool HasUnsafe = std::find(IsLineSafe.begin(), IsLineSafe.end(), 0) != IsLineSafe.end();
		// ドキュメントは論理行を１つのドキュメントへ纏める為，行コメントで保てない論理行を別の囲みへ分けれず，脱落を許さないコメントを置けない失敗とする
		if(IsDoc && HasUnsafe) {
			throw FormatLimitExceeded("a documentation comment has no placement that keeps its contract", FailureReason::FormatterDefect);
		}
		// 全ての論理行を行コメントで保てる行記法の記録は其の儘とする事の返戻
		if(IsAdoptedLine && !HasUnsafe && Replaced.empty()) return {};
		// 論理行毎に記法を選ぶ記録（一般の囲みの閉じた囲みの並びは次の整形でも論理行毎の別のコメントとして読む）
		const bool IsSeq = IsLineRecord || Placement == CommentRepository::LinePlacement::GeneralBlock &&
		(Record.Kind == CommentKind::Trailing || !Record.Format.ShouldSeparateLogicalLines);
		// 行コメントへ揃える最初の論理行（行末では行コメントの後のテキストが其の本文へ続く為，行コメントで保てる最後の連続だけを揃える）
		size_t First = 0;
		if(IsSeq && Record.Kind == CommentKind::Trailing) {
			First = Bodies.size();
			while(First && IsLineSafe[First - 1]) --First;
		}
		// 一括で揃える囲みに保てない行が有るか，揃える論理行が無い場合の空テキストの返戻（行記法の記録は揃える論理行が無くても全行を囲みへ移す）
		if(
			!IsSeq && HasUnsafe || First == Bodies.size() && !IsLineRecord ||
			IsSeq && !IsLineRecord && Record.Kind != CommentKind::Trailing &&
			std::find(IsLineSafe.begin(), IsLineSafe.end(), 1) == IsLineSafe.end()
		) return {};
		// 行コメントで保てない論理行を置く同じ種別で合法な囲み（ドキュメントの行記法は同じ形式と説明対象のドキュメントの囲み，其の他は一般の囲み，無い文法は独立行の埋込ドキュメント）
		const std::optional<CommentNotation> DocEnclosing = IsAdoptedLine && Record.Format.InputDocument ?
		CommentRepository::FindDocNotation(Rules, *Record.Format.InputDocument, Rules.IsInnerDoc(Record.Notation), true) :
		std::nullopt;
		const CommentNotation Enclosing = DocEnclosing ?
		*DocEnclosing :
		Rules.IsAvailable(CommentNotation::Block) ? CommentNotation::Block : CommentNotation::RubyEmbeddedDocument;
		// 合法な囲みを持たない保てない記録は其の記法の儘とする事の返戻
		if(
			HasUnsafe &&
			(!Rules.IsAvailable(Enclosing) || !CommentRepository::IsBlockNotation(Enclosing) && Record.Kind != CommentKind::OwnLine)
		) return {};
		// 論理行毎の行記法と囲記法の合成
		std::string Output;
		for(size_t Idx = 0; Idx < Bodies.size();) {
			if(!Output.empty()) Output += '\n';
			// 行コメントで保てる論理行を行コメントへ揃える処理
			if(Idx >= First && IsLineSafe[Idx]) {
				Output += Lines[Idx++];
				continue;
			}
			// 行コメントで保てない論理行は論理行毎に閉じた囲みとする（投影は埋込ドキュメントも論理行毎の記録に分ける為，次の整形でも同じ形に為る）
			CommentRecord Part { std::string(Bodies[Idx]), Record.Placement };
			Part.Kind = Record.Kind;
			Part.Notation = Enclosing;
			Part.Format.Rules = Record.Format.Rules;
			// 移す囲みで記号の一部と為る頭だけを密着させる
			Part.Format.ShouldAttachFirstLine = !CommentRepository::GetSymbolHeadOf(Part, Bodies[Idx]).empty();
			++Idx;
			Output += CommentRepository::Compose(Part);
		}
		// 行形式のテキストの返戻
		return Output;
	}

	/**
	 * 行末へ積む形への変換関数（整形仕様 8.5）
	 * 文毎に分けた行末コメントの物理行が其々閉じたコメントなら，原文の順に空白を挟んで１行へ並べる
	 * 行コメントの後の物は其の本文へ続くが，文毎に記号を持つ為に文の区切を保つ
	 * 本文の長さ N に対し O(N)
	 * @param Text コメント本文（複数行を含み得る）
	 * @return １行へ積んだ本文（閉じない囲みの行や空の行を含み積めない場合は空）
	 * @throws std::bad_alloc 連結するコメント本文のメモリーを確保出来ない場合
	 * @throws std::length_error 連結するコメント本文が格納先の上限を超える場合
	 */
	std::string CommentPlacer::StackLineEnd(const std::string_view Text) {
		// 行末へ積む本文の格納先
		std::string Result;
		const std::string_view Opener = CommentRepository::GetOpenerOf(CommentNotation::Block);
		const std::string_view Closer = CommentRepository::GetCloserOf(CommentNotation::Block);
		for(size_t Pos = 0; Pos <= Text.size();) {
			// 物理行の範囲
			const size_t End = std::min(Text.find('\n', Pos), Text.size());
			std::string_view Line = Text.substr(Pos, End - Pos);
			Pos = End + 1;
			TextEdit::TrimView(Line);
			// 其の行で閉じる囲みの並びと，最後の行コメントだけを積める
			for(std::string_view Rest = Line; !Rest.empty() && !IsLineCommentStart(Rest);) {
				// 囲みで始まらない行は積めない事の返戻
				if(!Rest.starts_with(Opener)) return {};
				// 同じ行の閉じ
				const size_t Close = Rest.find(Closer, Opener.size());
				// 行を越える囲みは積めない事の返戻
				if(Close == std::string_view::npos) return {};
				Rest.remove_prefix(Close + Closer.size());
				TextEdit::TrimView(Rest);
			}
			// 空の行は積めない事の返戻
			if(Line.empty()) return {};
			if(!Result.empty()) Result += ' ';
			Result += Line;
		}
		// 積んだ本文の返戻
		return Result;
	}

	/**
	 * 配置枠の決定関数（整形仕様 8.5）
	 * アンカーのノードの出力上の範囲と，原文での種類・所属から配置枠を決める
	 * 独立コメントは原文で後に続いたトークンの在る行（無ければ後続のコード行）の前へ，其の行の深さで置く
	 * 行末コメントはアンカーの終わる行の行末へ置く
	 * 文中コメントは同じ構文のトークンの境界へ置く
	 * 説明・配置対象の取得費用 D，ノード数 V，断片数 F，トークン片数 P，記録数 C，記録と合成テキストの総長 N，記法の登録語数 W，地の文のマーカーを付ける断片の総数 B，記録毎の構文・断片の総走査量 T，二分探索の回数 Q に対し平均 O(D + V log(V + 1) + V log(F + 1) + F + B + T + Q log(V + F + P + 1) + C + 256 + (W + 1)(N + C))
	 * @param Code 変更不能なコードの出力（アンカーの所属を位置表から引く）
	 * @param Comments アンカーのノード毎のコメント
	 * @param OpaqueRanges 行形式へ揃えない領域（同じノード訪問で収集する）
	 * @param Reasons 記録毎の置けない理由の格納先（記録数の大きさ）
	 * @return 断片・配置枠の種類・位置・原文順で整列したコメント
	 * @throws FormatLimitExceeded アンカーの所属が無い場合，アンカーのノードが出力に現れない場合，又は記録が記法の定義を持たない場合（フォーマッターの不具合）
	 * @throws FormatLimitExceeded 保護するドキュメントがコード境界を持てない場合（フォーマッターの不具合，整形仕様 8.5，9.1）
	 * @throws std::bad_alloc 配置候補又は祖先のインデックスのメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む識別子が位置表に無い場合
	 */
	std::vector<CommentPlacer::Candidate> CommentPlacer::CollectCandidates(
		const LaidOutCode &Code,
		const CommentRepository &Comments,
		std::vector<std::pair<uint32_t, uint32_t>> &OpaqueRanges,
		std::vector<std::string_view> &Reasons
	) {
		// アンカーの位置と所属と配置対象の記録の取得
		const AnchorPositionMap &Anchors = Code.GetAnchors();
		const AnchorMembership &Membership = Comments.GetMembership();
		const std::span<const CodeFragment> Fragments = Code.GetFragments();
		const std::span<const CommentRecord> Records = Comments.GetRecords();
		OpaqueRanges.clear();
		// 配置する記録の無い空の候補列の返戻
		if(Records.empty()) return {};
		// 同期がアンカーの所属を記録して居ない記録の配置はフォーマッターの不具合とする
		if(Membership.Root == NoNode) {
			throw FormatLimitExceeded("comment anchors have no recorded membership", FailureReason::FormatterDefect);
		}
		const NotationRules &Rules = CommentRepository::GetRulesOf(Records.front());
		// 位置表の所属の共通照会
		const auto Is = [&Membership](const NodeId Node, const uint32_t Trait) -> bool {
			// 性質の照会と返戻
			return HasTrait(Membership, Node, Trait);
		};
		const auto Parent = [&Membership](const NodeId Node) -> NodeId {
			// 親の照会と返戻
			return ParentOf(Membership, Node);
		};
		// 記録の置けない理由の格納先
		const auto NoteOf = [&Records, &Reasons](const CommentRecord &Record) -> std::string_view & {
			// 記録の位置の格納先の返戻
			return Reasons[static_cast<size_t>(&Record - Records.data())];
		};
		// 行末・文中のコメントの有無（其の種類だけが読むインデックスは有る時だけ作る）
		bool HasTrailing = false, HasInline = false, HasEmptyOwnLine = false;
		for(const CommentRecord &Record : Records) {
			HasTrailing = HasTrailing || Record.Kind == CommentKind::Trailing;
			HasInline = HasInline || Record.Kind == CommentKind::Inline;
			HasEmptyOwnLine = HasEmptyOwnLine || Record.Kind == CommentKind::OwnLine && Record.Placement.IsEmptyBody;
		}
		// 行末のコメントだけが読む，本文へ取り込まない為の開きの行毎の要素のインデックスと，コードの閉じの出力順の位置表（コメント毎に構文全体を走査しない）
		std::unordered_map<uint32_t, std::vector<NodeId>> MarkupByLine;
		std::vector<std::pair<uint32_t, uint32_t>> CodeBoundaries;
		// 代入毎の配列の右辺（所属の記録を１度だけ走査して共有）
		std::vector<NodeId> ArrayOfAssignment(HasTrailing ? Membership.NodeCount : 0, NoNode);
		bool HasMarkup = false, HasKeyword = false, HasLiteral = false;
		// アンカーの所属の中の役割の有無（祖先だけから求める表は所属の外の役割に依らない）
		for(const std::pair<NodeId, NodeMembership> &Entry : Membership.Members) {
			const uint32_t Traits = Entry.second.Traits;
			if(HasTrailing && Traits & NodeMembership::AssignedArray) ArrayOfAssignment[Entry.second.Parent] = Entry.first;
			HasMarkup = HasMarkup || Traits &
			(NodeMembership::MarkupElement | NodeMembership::MarkupOpen | NodeMembership::SelfClosingTag | NodeMembership::MarkupExpr);
			HasKeyword = HasKeyword || HasEmptyOwnLine && Traits & (NodeMembership::KeywordBlock | NodeMembership::KeywordSection);
			HasLiteral = HasLiteral || HasTrailing && Traits & NodeMembership::LiteralAnchor;
		}
		// 行・位置で引く役割毎の配置済のノード（番号順）
		for(const NodeId Id : Membership.OpaqueLines) if(const NodeSpan &Span = SpanOf(Anchors, Id); Span.IsPlaced) {
			OpaqueRanges.emplace_back(Span.Start, Span.End);
		}
		if(HasTrailing) {
			for(const NodeId Id : Membership.MarkupElements) if(const NodeSpan &Span = SpanOf(Anchors, Id); Span.IsPlaced) {
				MarkupByLine[Span.StartFragment].push_back(Id);
			}
			for(const NodeId Id : Membership.CodeBoundaries) if(const NodeSpan &Span = SpanOf(Anchors, Id); Span.IsPlaced) {
				CodeBoundaries.emplace_back(Span.Start, Span.StartFragment);
			}
		}
		std::sort(CodeBoundaries.begin(), CodeBoundaries.end());
		// 記録毎に祖先を辿らない為に１度の走査で求めるノード毎の表（整形仕様 10.2）
		// 最も近い埋込の式・語のブロックか節（自身を含む），最も近い埋込の要素（自身を含む）
		std::vector<NodeId> NearestMarkup(HasMarkup ? Membership.NodeCount : 0, NoNode), NearestElement(NearestMarkup.size(), NoNode);
		// 文・メンバー本体・埋込の式の手前の最外の要素と，文・メンバー本体の手前で其の範囲の最上位ノードを除いた最外の要素
		std::vector<NodeId> OuterMarkup(HasMarkup && HasTrailing ? Membership.NodeCount : 0, NoNode);
		std::vector<NodeId> StmtMarkup(OuterMarkup.size(), NoNode), NearestKeyword(HasKeyword ? Membership.NodeCount : 0, NoNode);
		std::vector<NodeId> OuterLiteral(HasLiteral ? Membership.NodeCount : 0, NoNode);
		if(HasMarkup || HasKeyword || HasLiteral) for(std::vector<NodeId> Pending { Membership.Root }; !Pending.empty();) {
			const NodeId Node = Pending.back();
			Pending.pop_back();
			const NodeId Up = Parent(Node);
			if(HasMarkup) {
				NearestMarkup[Node] = Is(Node, NodeMembership::MarkupExpr) ? Node : Up == NoNode ? NoNode : NearestMarkup[Up];
				NearestElement[Node] = Is(Node, NodeMembership::MarkupElement | NodeMembership::MarkupOpen | NodeMembership::SelfClosingTag) ?
				Node :
				Up == NoNode ? NoNode : NearestElement[Up];
			}
			if(!OuterMarkup.empty()) {
				// 親の確定した要約を共有し，所有範囲と埋込の式の境界で外側の要素を除く（式の中のコードの行末は要素の本文の外に在る）
				const bool IsElement = Is(Node, NodeMembership::MarkupElement | NodeMembership::MarkupOpen);
				if(!Is(Node, NodeMembership::StmtHost | NodeMembership::MemberBody | NodeMembership::MarkupExpr)) {
					OuterMarkup[Node] = Up == NoNode ? NoNode : OuterMarkup[Up];
					if(OuterMarkup[Node] == NoNode && IsElement) OuterMarkup[Node] = Node;
				}
				// 埋込の式の経路は所有範囲の最上位ノード自体を探索に含めない
				if(Up != NoNode && !Is(Up, NodeMembership::StmtHost | NodeMembership::MemberBody)) {
					StmtMarkup[Node] = StmtMarkup[Up];
					if(StmtMarkup[Node] == NoNode && IsElement) StmtMarkup[Node] = Node;
				}
			}
			if(HasKeyword) {
				NearestKeyword[Node] =
				Is(Node, NodeMembership::KeywordBlock | NodeMembership::KeywordSection) ? Node : Up == NoNode ? NoNode : NearestKeyword[Up];
			}
			if(HasLiteral) {
				OuterLiteral[Node] =
				Up != NoNode && OuterLiteral[Up] != NoNode ? OuterLiteral[Up] : Is(Node, NodeMembership::LiteralAnchor) ? Node : NoNode;
			}
			for(NodeId Child = MemberOf(Membership, Node).First; Child != NoNode; Child = MemberOf(Membership, Child).Next) {
				Pending.push_back(Child);
			}
		}
		// 親が無い要素の照会も，埋込の式が無い結果として返す
		const auto MarkupOf = [&NearestMarkup](const NodeId Node) -> NodeId {
			// 無効なノード番号を表の添字にしない照会の返戻
			return Node == NoNode ? NoNode : NearestMarkup[Node];
		};
		// 開始タグと自己終端するタグ（属性の間の行頭・行末は要素の本文の外で，コメントを置ける）
		static constexpr uint32_t Tag = NodeMembership::MarkupOpen | NodeMembership::SelfClosingTag;
		// 要素の本文の外の行頭の取得（式の中と属性の中で同じ配置位置を使う）
		const auto ElementLine = [&](NodeId Node) -> uint32_t {
			// 行頭が本文に在る要素の，本文の外の行頭迄の探索
			while(true) {
				NodeId Front = Node;
				NodeId Up;
				while((Up = Parent(Front)) != NoNode && SpanOf(Anchors, Up).StartFragment == SpanOf(Anchors, Node).StartFragment) Front = Up;
				const NodeId Ctx = Parent(Front), Element = Ctx == NoNode ? NoNode : NearestElement[Ctx];
				// 埋込の式か開始タグか要素の外のコードの行頭に達した場合の打切
				if(Element == NoNode || Is(Element, Tag) || NearestMarkup[Ctx] != NoNode && MarkupOf(Parent(Element)) != NearestMarkup[Ctx]) {
					break;
				}
				Node = Element;
			}
			// 要素の本文の外に在る行頭の返戻
			return SpanOf(Anchors, Node).StartFragment;
		};
		// 断片の行末が，ノードを持つ開始タグの中に在るか
		const auto IsLineEndInTag = [&](const NodeId Node, const uint32_t Fragment) -> bool {
			const NodeId Element = NearestElement[Node];
			// ノードの後で終わるタグの中の行末かの返戻
			return Element != NoNode && Is(Element, Tag) && Fragment < SpanOf(Anchors, Element).EndFragment;
		};
		// 文中コメントが共有するアンカーの無名トークンの位置と，降りたノード毎の最後のトークン
		std::unordered_map<NodeId, std::vector<uint32_t>> InsideTokens;
		std::unordered_map<NodeId, NodeId> LastTokens;
		// 記録毎のドキュメントの説明対象と，確定した配置でドキュメントとして置く物（ドキュメントと認識しない記録と置かない記録は無い，整形仕様 8.1，8.4，8.5）
		const std::span<const NodeId> Recognized = Comments.GetDocTargets(), Docs = Comments.GetPlacementTargets();
		// アンカーの中のノードに紐付いた他のコメントの有るアンカー（末尾の物と，アンカーの頭でない先行の物，文中のコメントだけが読む）
		std::vector<uint8_t> HasInner(HasInline ? Membership.NodeCount : 0, 0);
		// コードの出力を持たない根に結び付いたコメントだけのファイルの物か（ドキュメントの独立した出力位置を用いる）
		const auto IsDocComment = [&](const CommentRecord &Record) -> bool {
			// 出力に現れない根のアンカーかの返戻
			return Record.Anchor == Membership.Root && !SpanOf(Anchors, Record.Anchor).IsPlaced;
		};
		// ノード毎の自身へ紐付いた記録の要約（先行でない物が有るか，先行の物のアンカーの最も後の始まり）
		std::vector<uint8_t> HasOwnAfter(HasInner.size(), 0);
		std::vector<int64_t> OwnBeforeStart(HasInner.size(), -1);
		for(const CommentRecord &Record : Records) {
			if(IsDocComment(Record)) continue;
			if(!SpanOf(Anchors, Record.Anchor).IsPlaced) {
				throw FormatLimitExceeded("a comment anchor has no output position", FailureReason::FormatterDefect);
			}
			if(!HasInline || Record.Placement.IsRemovedCaseBody && Record.Kind == CommentKind::Inline) continue;
			if(Record.Placement.Side != CommentPlacement::Before) HasOwnAfter[Record.Anchor] = 1;
			else OwnBeforeStart[Record.Anchor] = std::max<int64_t>(OwnBeforeStart[Record.Anchor], SpanOf(Anchors, Record.Anchor).Start);
		}
		// 子孫の要約の後順での集約と，先行でない物か，祖先より後から始まるアンカーの先行の物を子孫に持つ祖先へのマーカーの設定（記録毎に祖先を辿らない，整形仕様 10.2）
		std::vector<uint8_t> HasDescendantAfter(HasInner.size(), 0);
		std::vector<int64_t> DescendantBeforeStart(HasInner.size(), -1);
		if(HasInline) for(std::vector<std::pair<NodeId, bool>> Pending { { Membership.Root, false } }; !Pending.empty();) {
			const std::pair<NodeId, bool> Step = Pending.back();
			const NodeId Node = Step.first;
			Pending.pop_back();
			if(!Step.second) {
				Pending.emplace_back(Node, true);
				for(NodeId Child = MemberOf(Membership, Node).First; Child != NoNode; Child = MemberOf(Membership, Child).Next) {
					Pending.emplace_back(Child, false);
				}
				continue;
			}
			for(NodeId Child = MemberOf(Membership, Node).First; Child != NoNode; Child = MemberOf(Membership, Child).Next) {
				HasDescendantAfter[Node] = HasDescendantAfter[Node] || HasOwnAfter[Child] || HasDescendantAfter[Child];
				DescendantBeforeStart[Node] = std::max({ DescendantBeforeStart[Node], OwnBeforeStart[Child], DescendantBeforeStart[Child] });
			}
			HasInner[Node] = HasDescendantAfter[Node] || DescendantBeforeStart[Node] > static_cast<int64_t>(SpanOf(Anchors, Node).Start);
		}
		std::vector<Candidate> Candidates;
		// 断片毎に其の終わりの改行が地の文の中に在るか（使う時に初めて作る）
		std::optional<std::vector<uint8_t>> BreaksInText;
		bool IsHeadInText = false; // 出力の先頭が地の文の領域か（地の文又は埋込コードを開くトークンで始まる，断片のマーカーと共に求める）
		for(size_t RecordIdx = 0; RecordIdx < Records.size(); ++RecordIdx) {
			const CommentRecord &Record = Records[RecordIdx];
			// 所属確定で論理行から除いた空の縁の読飛
			if(Record.IsEmbeddedEdge) continue;
			const bool IsFileDoc = IsDocComment(Record);
			Candidate Found;
			Found.Record = &Record;
			Found.IsRequired = Recognized[RecordIdx] != NoNode && (Record.Kind == CommentKind::OwnLine || IsFileDoc) ||
			CommentRepository::IsMemberDoc(Rules, Record) || Record.Format.DoesJointFuse;
			CommentRecord Output = CommentRepository::GetOutputFormOf(Record);
			// ドキュメントと認識する記録は記法と移譲済のアンカーの宣言への所属の双方から決め（整形仕様 8.1），説明対象の前に独立行を持てない物は通常コメントとして描く（整形仕様 8.5）
			// コメントだけのファイルの物も同じ判定で描く
			const bool IsPlacedDoc = Docs[RecordIdx] != NoNode;
			Found.IsDoc = IsPlacedDoc;
			if(IsFileDoc) {
				// 内容の無い通常コメントの読飛（整形仕様 8.6）
				if(CommentRepository::IsContentless(Record)) continue;
				// ドキュメントの末尾（コードの断片の後）の独立した行
				Found.Text = CommentRepository::Compose(Output);
				if(Record.Kind != CommentKind::OwnLine) {
					ConfirmDrop(Found.IsRequired, "no code boundary for an inline or line-end comment", NoteOf(Record));
					continue;
				}
				Found.Where = CommentSlotKind::DocEnd;
				Found.Fragment = static_cast<uint32_t>(Fragments.size());
				Candidates.push_back(std::move(Found));
				continue;
			}
			const NodeSpan &Span = SpanOf(Anchors, Record.Anchor);
			// 複数行のリテラルに属する行末の行先は，通常の配置と JSX の配置で同じ値を読む
			const std::optional<uint32_t> LiteralEnd = [&] -> std::optional<uint32_t> {
				// 複数行のリテラルの終端の返戻
				if(
					const NodeId Literal = HasLiteral && Record.Kind == CommentKind::Trailing ? OuterLiteral[Record.Anchor] : NoNode;
					Literal != NoNode
				) if(const NodeSpan &LiteralSpan = SpanOf(Anchors, Literal); LiteralSpan.StartFragment < LiteralSpan.EndFragment) {
					// 複数行に亘るリテラルの終端の返戻
					return LiteralSpan.EndFragment;
				}
				// 対象のリテラルが無い場合の返戻
				return std::nullopt;
			}();
			// 空の `case` 本体で後続トークンを失った文中コメントの，種別を保った除去
			if(Record.Placement.IsRemovedCaseBody && Record.Kind == CommentKind::Inline) {
				ConfirmDrop(Found.IsRequired, "no mid-line position in an empty case body", NoteOf(Record));
				continue;
			}
			Output.Format.HasSummaryPlaceholder = Output.Format.HasSummaryPlaceholder && IsPlacedDoc;
			// 本文が空に為った融合する境界の物は，除くとトークンが繋がる為に整形しない（整形仕様 5.3.3，8.6）
			if(CommentRepository::IsContentless(Record) && Record.Format.DoesJointFuse) {
				throw FormatLimitExceeded("an empty comment cannot keep the token boundary", FailureReason::FormatterDefect);
			}
			// 空のコメントの読飛（概要を記述する為の空の論理行を持つ物と，本文が空に為った既存の囲みのドキュメントの記録は残す，整形仕様 8.3，8.4）
			if(
				CommentRepository::IsContentless(Record) &&
				(!Found.IsDoc || !Record.Format.HasSummaryPlaceholder && (!IsPlacedDoc || !CommentRepository::IsBlockNotation(Output.Notation)))
			) continue;
			if(!IsPlacedDoc && !CommentRepository::IsMemberDoc(Rules, Record)) {
				// ドキュメントでないドキュメントの囲みの記法は，行形式で保てない時に選ぶ同じ種別の囲みを一般の囲みとする（整形仕様 8.5）
				if(
					CommentRepository::IsBlockNotation(Output.Notation) &&
					(Rules.GetDocFormOf(Output.Notation) || Output.Notation == CommentNotation::DoubleStarBlock)
				) Output.Notation = CommentNotation::Block;
			}
			Found.Text = CommentRepository::Compose(Output);
			const bool IsBefore = Record.Placement.Side == CommentPlacement::Before;
			// 空の式への文中の囲みの復帰と，其の他の種別を保った本文の外の配置枠への移動（整形仕様 8.6）
			NodeId Expr = HasMarkup ? NearestMarkup[Record.Anchor] : NoNode;
			// 埋込の式の祖先だけを辿り，アンカーの行を内側に含む最も近い物を選ぶ（要素の本文を跨いで外の式へ遡らず，其の本文の中の物は要素の経路で置く）
			if(Record.Kind == CommentKind::OwnLine) for(NodeId Up = Expr; Up != NoNode;) {
				if(SpanOf(Anchors, Up).StartFragment < Span.StartFragment && Span.StartFragment < SpanOf(Anchors, Up).EndFragment) {
					Expr = Up;
					break;
				}
				const NodeId Outer = Parent(Up), Element = Outer == NoNode ? NoNode : NearestElement[Outer];
				Up = Outer == NoNode || Element != NoNode && MarkupOf(Parent(Element)) == NearestMarkup[Outer] ? NoNode : NearestMarkup[Outer];
			}
			// 行末の物はアンカーの行末を通常の経路で求め，其の行末が式の中のコードに無い時だけ本文の外へ移す
			if(
				Expr != NoNode && Record.Kind != CommentKind::Trailing && !(
					Record.Kind == CommentKind::OwnLine && SpanOf(Anchors, Expr).StartFragment < Span.StartFragment &&
					Span.StartFragment < SpanOf(Anchors, Expr).EndFragment
				)
			) {
				const NodeSpan &ExprSpan = SpanOf(Anchors, Expr);
				// 名前付の子を持たない式か
				bool IsEmptyExpr = true;
				for(NodeId Child = MemberOf(Membership, Expr).First; IsEmptyExpr && Child != NoNode; Child = MemberOf(Membership, Child).Next) {
					IsEmptyExpr = !Is(Child, NodeMembership::Named);
				}
				const bool IsEmptyExprBlock =
				IsEmptyExpr && Record.Kind == CommentKind::Inline && CommentRepository::IsBlockNotation(Record.Notation);
				if(IsEmptyExprBlock) {
					// 空の式の中の文中の囲みの，種別と記法を保った配置（本文へ混ぜない JSX のコメントの形）
					Found.Text = CommentRepository::Compose(Record);
					Found.Where = CommentSlotKind::Inline;
					Found.Offset = ExprSpan.Start + 1;
					Found.Fragment = GetFragmentAt(Code, Found.Offset);
				} else if(Record.Kind == CommentKind::Inline && !IsLineCommentStart(Found.Text)) {
					Found.Where = CommentSlotKind::Inline;
					Found.Offset = IsBefore ?
					Span.Start :
					InlineAfter(Code, Membership, Record, HasInner[Record.Anchor], InsideTokens, LastTokens).value_or(ExprSpan.End - 1);
					Found.Fragment = GetFragmentAt(Code, Found.Offset);
				} else {
					// 独立した物は式を含む要素の内，始まる行の先頭（其の行で始まる最も外のノードの親の中）が要素の本文・タグの外に在る最も内の物の其の行の前へ置く（整形仕様 8.5，8.6）
					Found.Where = CommentSlotKind::BeforeLine;
					Found.Fragment = ElementLine(Expr);
					Found.Tabs = Anchors.FragmentTabs[Found.Fragment];
				}
				Candidates.push_back(std::move(Found));
				continue;
			}
			// 式のラッパーを祖先に持たない要素の中の独立コメントの，要素の本文の外への配置（開始タグの最後の属性の後の物は，後続のタグの行を通常の経路で求める）
			if(
				HasMarkup && NearestElement[Record.Anchor] != NoNode &&
				(Expr == NoNode || NearestMarkup[NearestElement[Record.Anchor]] == Expr) && (
					Record.Kind == CommentKind::OwnLine && (IsBefore || !IsLineEndInTag(Record.Anchor, Span.EndFragment)) ||
					Record.Kind == CommentKind::Inline && IsLineCommentStart(Found.Text)
				)
			) {
				Found.Where = CommentSlotKind::BeforeLine;
				Found.Fragment = ElementLine(Record.Anchor);
				Found.Tabs = Anchors.FragmentTabs[Found.Fragment];
				Candidates.push_back(std::move(Found));
				continue;
			}
			switch(Record.Kind) {
			case CommentKind::OwnLine:
				if(HasKeyword && NearestKeyword[Record.Anchor] != NoNode && Record.Placement.IsEmptyBody && !IsBefore) {
					// 語で閉じる構文の空の本体の物は，原文で其の後に続いたトークン（アンカーの中の後の節か閉じの語，無ければ構文の順でアンカーの後に続く物）の在る行の前へ置く（整形仕様 8.5）
					// アンカーの中は語を出さない本体 (`do` / `then`) の中も前順に探す
					NodeId Successor = NoNode;
					// 子を後から積んだ探索の列（前の子から取り出す）
					const auto PushChildren = [&Membership](const NodeId Node, std::vector<NodeId> &Pending) -> void {
						// 子の前順の並びを逆に積む
						const size_t Base = Pending.size();
						for(NodeId Child = MemberOf(Membership, Node).First; Child != NoNode; Child = MemberOf(Membership, Child).Next) {
							Pending.push_back(Child);
						}
						std::reverse(Pending.begin() + static_cast<std::ptrdiff_t>(Base), Pending.end());
						// 終了
						return;
					};
					std::vector<NodeId> Pending;
					PushChildren(Record.Anchor, Pending);
					while(Successor == NoNode && !Pending.empty()) {
						const NodeId Node = Pending.back();
						Pending.pop_back();
						if(Is(Node, NodeMembership::TransparentSection)) PushChildren(Node, Pending);
						else if(Is(Node, NodeMembership::KeywordSection | NodeMembership::CloserToken)) Successor = Node;
					}
					if(Successor == NoNode) Successor = MemberOf(Membership, Record.Anchor).Following;
					Found.Where = CommentSlotKind::OwnLine;
					Found.Fragment = Span.EndFragment;
					if(Successor != NoNode && SpanOf(Anchors, Successor).IsPlaced) {
						Found.Where = CommentSlotKind::BeforeLine;
						Found.Fragment = SpanOf(Anchors, Successor).StartFragment;
					}
					break;
				}
				// 独立した行（アンカーが行内へ移っても文中コメントにしない）
				if(IsBefore && IsPlacedDoc) {
					// 外側の説明は宣言の直前，内側の説明は本体のアンカーの直前へ置く
					Found.Where = CommentSlotKind::BeforeLine;
					Found.Fragment = SpanOf(Anchors, Docs[RecordIdx]).StartFragment;
				} else if(IsBefore) {
					// 原文でコメントの後に在ったトークンの位置の行前への配置（畳んで空に為る本体の中の物はアンカーの頭でなく終わりの `{}` の位置）
					// 閉括弧・節の見出で始まる行も例外としない（整形仕様 8.5）
					const uint32_t Dst = Record.Placement.IsEmptyBody && IsAfterEmptyBraces(Code, Span.End) ?
					Span.End - 2 :
					Record.Placement.TokensBefore ? TokenRunStart(Code, Membership, Record.Anchor, Record.Placement.TokensBefore) : Span.Start;
					Found.Where = CommentSlotKind::BeforeLine;
					Found.Fragment = GetFragmentAt(Code, Dst);
				} else {
					Found.Where = CommentSlotKind::OwnLine;
					Found.Fragment = Span.EndFragment;
					// 原文でコメントの後に在った閉じ・節（構文の順でアンカーの後に続く物）がアンカーの終わる行に在る物（`} else {` の `else`，畳んだ `f(1);` の `)`）は，行の後へ置くと後続の別の文の物に為る為，其の行の前へ置く（整形仕様 8.5）
					// 閉じでない無名のトークンは後置へ変えた構文の見出（`b if a` の `if`）で原文ではコメントより前に在った為に除く
					// 整形で加えた部分木（補った返戻文等）は原文に無い為に飛ばし，其の後の原文の境界の在る行の前へ置く
					// 後に原文の境界が無ければ，飛ばした部分木の後の独立した行とする（インデントで閉じる本体の末尾の物）
					NodeId Successor = MemberOf(Membership, Record.Anchor).Following, Skipped = NoNode;
					for(; Is(Successor, NodeMembership::Inserted); Successor = MemberOf(Membership, Successor).Following) Skipped = Successor;
					if(
						Successor != NoNode && Is(Successor, NodeMembership::Named | NodeMembership::CloserToken) &&
						SpanOf(Anchors, Successor).IsPlaced && (Skipped != NoNode || SpanOf(Anchors, Successor).StartFragment == Span.EndFragment)
					) {
						Found.Where = CommentSlotKind::BeforeLine;
						Found.Fragment = SpanOf(Anchors, Successor).StartFragment;
					} else if(Skipped != NoNode && SpanOf(Anchors, Skipped).IsPlaced) Found.Fragment = SpanOf(Anchors, Skipped).EndFragment;
				}
				break;
			case CommentKind::Trailing:
				Found.Where = CommentSlotKind::LineEnd;
				Found.Fragment = Span.EndFragment;
				if(IsBefore) {
					// 原文でアンカーとの間に在ったトークンを戻した位置の前の行末（其の位置が行頭なら其の前のコードの行，行の途中なら其の行）
					const uint32_t Run =
					Record.Placement.TokensBefore ? TokenRunStart(Code, Membership, Record.Anchor, Record.Placement.TokensBefore) : Span.Start;
					Found.Fragment = GetFragmentAt(Code, Run);
					if(!IsAfterCode(Code, Run)) {
						uint32_t Prev = Found.Fragment;
						while(Prev && Fragments[Prev - 1].IsBlank) --Prev;
						if(!Prev) {
							ConfirmDrop(Found.IsRequired, "no line end with code", NoteOf(Record));
							continue;
						}
						Found.Fragment = Prev - 1;
					}
				}
				break;
			case CommentKind::Inline:
				// 同じ構文のトークンの境界（アンカーの前は原文でコメントとアンカーの間に在ったトークンの前）
				Found.Where = CommentSlotKind::Inline;
				if(
					const std::optional<uint32_t> At = IsBefore ?
					std::optional<uint32_t>(
						Record.Placement.TokensBefore ? TokenRunStart(Code, Membership, Record.Anchor, Record.Placement.TokensBefore) : Span.Start
					) :
					InlineAfter(Code, Membership, Record, HasInner[Record.Anchor], InsideTokens, LastTokens);
					At && !IsLineCommentStart(Found.Text)
				) {
					Found.Offset = *At;
					Found.Fragment = GetFragmentAt(Code, *At);
					// 複数の論理行に為った説明対象の前のドキュメントは，開始・終端記号を独立行に置く採用形式の為，境界が行の最初のコードの前なら其の行の前へ置く（整形仕様 8.5）
					if(IsPlacedDoc && IsBefore && Found.Text.find('\n') != std::string::npos && !IsAfterCode(Code, *At)) {
						Found.Where = CommentSlotKind::BeforeLine;
					}
				} else {
					ConfirmDrop(Found.IsRequired, "no mid-line position", NoteOf(Record));
					continue;
				}
				break;
			}
			// 行末コメントの配置行の補正
			if(Found.Where == CommentSlotKind::LineEnd) {
				// 代入の右辺の配列の値の終わる行への移動
				if(const NodeId Assignment = Parent(Record.Anchor); Assignment != NoNode) {
					if(const NodeId Val = ArrayOfAssignment[Assignment]; Val != NoNode) Found.Fragment = SpanOf(Anchors, Val).EndFragment;
				}
				// アンカーを含む要素の本文の外の行末への移動
				if(
					const NodeId Markup = OuterMarkup.empty() ? NoNode : OuterMarkup[Record.Anchor];
					Markup != NoNode && !IsLineEndInTag(Record.Anchor, Found.Fragment)
				) Found.Fragment = SpanOf(Anchors, Markup).EndFragment;
				// アンカーの後に同じ行で開いた要素の終わる行への移動（本文へ取り込まない為）
				if(
					const std::unordered_map<uint32_t, std::vector<NodeId>>::const_iterator Elements = MarkupByLine.find(Span.EndFragment);
					Elements != MarkupByLine.end()
				) for(const NodeId Id : Elements->second) {
					if(const NodeSpan &Markup = SpanOf(Anchors, Id); Markup.Start >= Span.End && Markup.EndFragment > Found.Fragment) {
						Found.Fragment = Markup.EndFragment;
					}
				}
				// 補間を含む複数行のリテラルの外の行末への配置
				if(LiteralEnd) Found.Fragment = std::max(Found.Fragment, *LiteralEnd);
				// 埋込の式の中の物で，行末が式の開きの行より前か閉じの行（後に要素の本文が続き得る）に在る時は，所有範囲内の最外の要素の終わる行へ置き，要素が無ければ式の終わる行を使う
				if(Expr != NoNode) if(
					const NodeSpan &ExprSpan = SpanOf(Anchors, Expr);
					(Found.Fragment < ExprSpan.StartFragment || ExprSpan.EndFragment <= Found.Fragment) && !IsLineEndInTag(Expr, Found.Fragment)
				) {
					Found.Fragment = SpanOf(Anchors, StmtMarkup[Expr] == NoNode ? Expr : StmtMarkup[Expr]).EndFragment;
					if(LiteralEnd) Found.Fragment = std::max(Found.Fragment, *LiteralEnd);
				}
			}
			// コード境界と重なる行末コメントの文中への移動
			if(!CodeBoundaries.empty() && Record.Kind == CommentKind::Trailing) if(
				const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Boundary = std::lower_bound(
					CodeBoundaries.begin(),
					CodeBoundaries.end(),
					std::pair<uint32_t, uint32_t>{ IsBefore ? Span.Start : Span.End, 0 }
				);
				Boundary != CodeBoundaries.end() && Boundary->second == Found.Fragment
			) {
				// 境界の前の区切空白はコードの物として後に残し，記録した前置区切を其の前のコードの終わりへ続ける
				uint32_t At = Boundary->first;
				while(At > Code.GetFragments()[Found.Fragment].Start && !GetPieceCovering(Code, At - 1)) --At;
				Found.Where = CommentSlotKind::Inline;
				Found.Offset = At;
			}
			// 逐語の中の改行で終わる断片の行末は差込禁止領域の為，逐語の終わる行末へ移す（最後の行で終わらない逐語は配置枠が無く除く）
			if(Found.Where == CommentSlotKind::LineEnd || Found.Where == CommentSlotKind::OwnLine) {
				while(Found.Fragment + 1 < Fragments.size() && Anchors.VerbatimBreaks[Found.Fragment] & AnchorPositionMap::EndsInVerbatim) {
					++Found.Fragment;
				}
				// 行末が逐語の内側に在る最後の行でも，同じ行で終わるアンカーの後の行末コメントは，原文と同じくアンカーの直後へ置く（整形仕様 8.1，8.6）
				if(
					Anchors.VerbatimBreaks[Found.Fragment] & AnchorPositionMap::EndsInVerbatim && Found.Where == CommentSlotKind::LineEnd &&
					!IsBefore && Span.EndFragment == Found.Fragment
				) {
					Found.Where = CommentSlotKind::Inline;
					Found.Offset = Span.End;
				} else if(Anchors.VerbatimBreaks[Found.Fragment] & AnchorPositionMap::EndsInVerbatim) {
					ConfirmDrop(Found.IsRequired, "no line end outside verbatim content", NoteOf(Record));
					continue;
				}
			}
			// 独立した行の物は後続のコードの行（閉括弧・節の見出を含む）をアンカーとして其の直前へ其の深さで置き，後続が無い物は行の後へ最上位の深さで置く（整形仕様 8.5）
			if(Found.Where == CommentSlotKind::OwnLine) {
				if(const uint32_t Next = Code.GetNextCodeFragment(Found.Fragment); Next < Fragments.size()) {
					Found.Where = CommentSlotKind::BeforeLine;
					Found.Fragment = Next;
				} else if(Code.GetFollowingTabs()) {
					Found.Where = CommentSlotKind::DocEnd;
					Found.Fragment = static_cast<uint32_t>(Fragments.size());
				}
			}
			// 逐語の中から始まる行の前は差込禁止領域の為，逐語の始まる行の前へ移す
			if(
				Found.Where == CommentSlotKind::BeforeLine &&
				(!Found.Fragment || Anchors.VerbatimBreaks[Found.Fragment - 1] & AnchorPositionMap::NextInVerbatim)
			) {
				if(!BreaksInText) {
					BreaksInText.emplace(Fragments.size(), 0);
					// 地の文毎に其の中で終わる断片（出力の順に並ぶ断片の最初の物を二分探索で求める）のマーカーと，出力が地の文で始まるか
					for(const NodeId Id : Membership.InlineTexts) {
						if(const NodeSpan &Text = SpanOf(Anchors, Id); Text.IsPlaced) {
							IsHeadInText = IsHeadInText || !Text.Start && Text.End;
							for(
								std::span<const CodeFragment>::iterator Fragment = std::ranges::lower_bound(Fragments, Text.Start, {}, &CodeFragment::End);
								Fragment != Fragments.end() && Fragment->End < Text.End;
								++Fragment
							) (*BreaksInText)[static_cast<size_t>(Fragment - Fragments.begin())] = 1;
						}
					}
					// 埋込コードを開くトークンで始まる出力の其の前は地の文の領域
					for(const NodeId Id : Membership.CodeOpeners) if(const NodeSpan &Opener = SpanOf(Anchors, Id); Opener.IsPlaced) {
						IsHeadInText = IsHeadInText || !Opener.Start;
					}
				}
				// 遡る間に地の文を跨ぐか
				bool HasCrossedText = false;
				while(Found.Fragment && Anchors.VerbatimBreaks[Found.Fragment - 1] & AnchorPositionMap::NextInVerbatim) {
					HasCrossedText = HasCrossedText || (*BreaksInText)[Found.Fragment - 1];
					--Found.Fragment;
				}
				// 地の文（PHP の `?>`~`<?php`）の続きの行の前の物と，地の文の領域で始まる出力の先頭の行の前の物は，地の文へ差し込めず，遡ると所属する文の外へ出る為に除く
				if(HasCrossedText || !Found.Fragment && IsHeadInText) {
					ConfirmDrop(Found.IsRequired, "no position outside inline text", NoteOf(Record));
					continue;
				}
			}
			if(Found.Where == CommentSlotKind::BeforeLine) Found.Tabs = Anchors.FragmentTabs[Found.Fragment];
			// アンカーの後のコードも同行に為ったメンバーの説明は，元のメンバー専用の記号で別のコードを説明しない
			if(Found.Where == CommentSlotKind::LineEnd && CommentRepository::IsMemberDoc(Rules, Record)) {
				uint32_t End = Span.End;
				// メンバーを終えるカンマ又はセミコロンは，別の説明対象に数えない
				if(
					const NodeId Next = MemberOf(Membership, Record.Anchor).Next;
					Next != NoNode && SpanOf(Anchors, Next).IsPlaced && SpanOf(Anchors, Next).StartFragment == Span.EndFragment &&
					Is(Next, NodeMembership::Comma | NodeMembership::StmtTerminator)
				) End = SpanOf(Anchors, Next).End;
				Found.ShouldConvertMemberDoc = Found.Fragment != Span.EndFragment || End < Fragments[Found.Fragment].End;
			}
			Candidates.push_back(std::move(Found));
		}
		// 断片・種類・位置・原文順への整列
		const auto SortCandidates = [&Candidates] -> void {
			// 安定な整列
			StableOrder::ByKey(
				std::span(Candidates),
				[](const Candidate &Entry) -> std::array<size_t, 4> {
					return { Entry.Fragment, static_cast<size_t>(Entry.Where), Entry.Offset, Entry.Record->OriginalOrder };
				}
			);
			// 終了
			return;
		};
		SortCandidates();
		// 配置枠を決めたコメントの返戻
		return Candidates;
	}

	/**
	 * 配置枠に応じた出力記法の本文の取得関数（整形仕様 8.5）
	 * 通常の独立・行末コメントの出力記法を規約の行形式へ揃え，行末コメントは文毎の記号を保って行末へ積む
	 * 文中とドキュメントの記法は其の儘とする
	 * 元記録と出力記法の本文と合成済のテキストの長さの和 N，記法の登録語数 W に対し O((W + 1)(N + 1))
	 * @param Rules 投影済の記法
	 * @param Found 置くコメント（元の記録，記号と本文を合成したテキスト，ドキュメントか）
	 * @param Where 配置枠の種類
	 * @param IsOpaque 行形式へ揃えると読み直せなく為る範囲へ置くか（プリプロセッサーディレクティブの本文・読めなかった領域）
	 * @param Buf 揃えた本文の格納先（返戻の参照先に為り得る）
	 * @return 出力する本文
	 * @throws FormatLimitExceeded 行形式へ揃える記録が記法の定義を持たない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::string_view CommentPlacer::RenderBody(
		const NotationRules &Rules,
		const Candidate &Found,
		const CommentSlotKind Where,
		const bool IsOpaque,
		std::string &Buf
	) {
		// 合成済の本文の取得
		const std::string_view Text = Found.Text;
		// 揃える対象でない文中の記録の返戻
		if(Where == CommentSlotKind::Inline) return Text;
		// 行末へ集まる文中の記録は行末コメントとして揃える（整形仕様 8.5）
		std::optional<CommentRecord> LineEndRecord;
		if(Where == CommentSlotKind::LineEnd && Found.Record->Kind != CommentKind::Trailing) {
			LineEndRecord = *Found.Record;
			LineEndRecord->Kind = CommentKind::Trailing;
		}
		const CommentRecord &Record = LineEndRecord ? *LineEndRecord : *Found.Record;
		// 行形式へ揃えた本文（揃えた本文を行コメントとして読み直すと別の本文へ正規化される場合は，本文を保てない為に元の記法を保つ）
		// 行形式へ揃えない範囲でも，入力の行記法で保てない論理行は同じ種別の合法な囲みへ移す（整形仕様 8.5）
		std::string LineForm;
		if(!Found.ShouldConvertMemberDoc) LineForm = LineFormOf(Rules, Record, Record.Text, Found.Text, Found.IsDoc, IsOpaque);
		else if(!IsOpaque) {
			CommentRecord Ordinary = CommentRepository::GetOutputFormOf(Record);
			CommentRepository::ConvertMemberDoc(Rules, Ordinary);
			const std::string Composed = CommentRepository::Compose(Ordinary);
			LineForm = LineFormOf(Rules, Ordinary, Ordinary.Text, Composed, false, false);
			if(LineForm.empty()) LineForm = Composed;
		}
		const std::string_view Chosen = LineForm.empty() ? Text : std::string_view(LineForm);
		if(Where != CommentSlotKind::LineEnd || Chosen.find('\n') == std::string_view::npos) {
			Buf = std::move(LineForm);
			// 独立した行と１行の行末の記録の返戻
			return Buf.empty() ? Text : std::string_view(Buf);
		}
		// 文毎に分けた行末の記録は，行形式を優先して各文の記号の儘行末へ積む（積めない行を含む物は元の記法の儘，配置の判定へ委ねる）
		if(std::string Stacked = StackLineEnd(Chosen); !Stacked.empty()) {
			Buf = std::move(Stacked);
			// 行末へ積んだ描画用の本文の返戻
			return Buf;
		}
		// 通常コメントへ変換した物は，積めない場合もメンバー専用の記号へ戻さない
		if(Found.ShouldConvertMemberDoc && !LineForm.empty()) {
			Buf = std::move(LineForm);
			// メンバー専用の記号を除いた本文の返戻
			return Buf;
		}
		// 積めない記録の元の記法の返戻
		return Text;
	}

	/**
	 * コメント本文の描画関数
	 * 合成したコメントのテキストを，アンカーの深さのインデントを付けた物理行の並びへコピーする
	 * 本文の長さ N，物理行数 L，タブの段数 D に対し O(N + L(D + 1))
	 * @param TextView コメント本文
	 * @param Tabs 継続行（と `IsIndentFirst` の時の先頭行）へ付けるタブの段数
	 * @param IsIndentFirst 先頭行にもインデントを付けるか
	 * @param HasHeadFrames 行頭（桁０）の開始・終端の行条件を持つ埋込ドキュメントを含み得るか（其の開始・終端の行はインデントせず，間の本文の行は `*` を揃えない）
	 * @return 物理行の並び
	 * @throws FormatLimitExceeded インデントを付けた行で出力が再入力と同じ上限を超える場合
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::vector<std::string> CommentPlacer::RenderLines(
		const std::string_view TextView,
		const size_t Tabs,
		const bool IsIndentFirst,
		const bool HasHeadFrames
	) {
		// 埋込ドキュメントの開始・終端記号の取得
		const std::string_view Opener = CommentRepository::GetOpenerOf(CommentNotation::RubyEmbeddedDocument);
		const std::string_view Closer = CommentRepository::GetCloserOf(CommentNotation::RubyEmbeddedDocument);
		std::vector<std::string> Lines;
		size_t Len = 0;
		// 埋込ドキュメントの開始の行の後で終端の行の前か
		bool IsInFrame = false;
		for(size_t Cursor = 0;;) {
			// 改行区切毎の本文の行
			const size_t NewlinePos = TextView.find('\n', Cursor);
			std::string_view Line =
			TextView.substr(Cursor, NewlinePos == std::string_view::npos ? std::string_view::npos : NewlinePos - Cursor);
			const size_t Emitted = Lines.size();
			// 埋込ドキュメントの開始・終端の行と本文の行
			const bool IsFrameLine = HasHeadFrames && Line == (IsInFrame ? Closer : Opener), IsFrameBody = IsInFrame && !IsFrameLine;
			if(IsFrameLine) IsInFrame ^= true;
			// 最初の行と続きの行のインデント（埋込ドキュメントの開始・終端の行は原文の儘）
			const bool IsIndented = !IsFrameLine && (Emitted || IsIndentFirst);
			// `*` で始まる継続行のドキュメントコメント位置への整合
			const size_t First = IsIndented ? Line.find_first_not_of(" \t") : std::string_view::npos;
			const bool IsStarLine = IsIndented && Emitted && !IsFrameBody && First != std::string_view::npos && Line[First] == '*';
			if(IsStarLine) Line.remove_prefix(First);
			// 桁０の終端との区別に補ったタブは，配置の深さが同じ区別を保証する時だけ除く
			if(IsFrameBody && Tabs && Line.starts_with('\t') && CommentRepository::IsLineHeadWord(Line.substr(1), Closer)) {
				Line.remove_prefix(1);
			}
			// 個々の本文を実際の長さで制限し，配置後の全体の上限は合成で確認
			Len += Line.size() + static_cast<bool>(Emitted) + (IsIndented ? Tabs : 0) + IsStarLine;
			if(Len > MaxInputBytes) throw FormatLimitExceeded("output exceeds size limit");
			std::string &Output = Lines.emplace_back();
			if(IsIndented) Output.append(Tabs, '\t');
			if(IsStarLine) Output += ' ';
			Output.append(Line);
			// 最終行の描画後の終了
			if(NewlinePos == std::string_view::npos) break;
			// 次の本文行への走査位置更新
			Cursor = NewlinePos + 1;
		}
		// 物理行の並びの返戻
		return Lines;
	}

	/**
	 * テキストの位置の直前の字の種類の取得関数
	 * トークン片数 P に対し O(log(P + 1))
	 * @param Code 変更不能なコードの出力
	 * @param Offset テキストの位置（行のインデントの後の位置以後）
	 * @param Content 行のインデントの後の位置
	 * @return 位置の直前の字の種類（区切の空白，インデントのタブ，開括弧，其の他のコード）
	 */
	CommentPlacer::Adjacent CommentPlacer::GetAdjacentBefore(
		const LaidOutCode &Code,
		const uint32_t Offset,
		const uint32_t Content
	) {
		// 位置の直前のトークン片の有無の判定
		if(const CodePiece *const Piece = Offset ? GetPieceCovering(Code, Offset - 1) : nullptr) {
			// トークン片の最後の字の種類の返戻
			return Piece->End == Offset && Piece->Shapes & CodePiece::EndsOpeningBracket ? Adjacent::OpenBracket : Adjacent::Code;
		}
		// 区切の空白かインデントのタブの返戻
		return Offset > Content ? Adjacent::Space : Adjacent::Tab;
	}

	/**
	 * 描画したコメントの最後の字の種類の取得関数
	 * @param Char コメントの物理行の最後の字
	 * @return 字の種類
	 */
	CommentPlacer::Adjacent CommentPlacer::GetAdjacentOf(const unsigned char Char) {
		// 字の種類の返戻
		return Char == ' ' ?
		Adjacent::Space :
		Char == '\t' ? Adjacent::Tab : IsOpenBracketChar(Char) ? Adjacent::OpenBracket : Adjacent::Code;
	}

	/**
	 * 行末へ置けない行末コメントかの判定関数（整形仕様 8.5，8.6）
	 * １行の本文は行末へ積み，行コメントの後の物は其の本文へ続く
	 * 積めない複数行の本文は，行コメントの後なら後の行がコードに化け，２行目から別のコメントが始まる物は其のコメントが独立コメントに変わる
	 * 出力する本文の長さ N に対し O(N)
	 * @param Found 配置する記録と保護の条件
	 * @param Body 出力する本文
	 * @param IsAfterLineComment 同じ行で先に行コメントを開いたか
	 * @param Noted 記録の置けない理由の格納先
	 * @return 置けないなら `true`（脱落を診断する）
	 * @throws FormatLimitExceeded 保護する記録を置けない場合
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	bool CommentPlacer::IsUnplaceableLineEnd(
		const Candidate &Found,
		const std::string_view Body,
		const bool IsAfterLineComment,
		std::string_view &Noted
	) {
		// 本文の最初の改行位置の取得
		const size_t Newline = Body.find('\n');
		if(!IsAfterLineComment) {
			// 後続行の先頭空白の除去
			std::string_view Next = Newline == std::string_view::npos ? std::string_view() : Body.substr(Newline + 1);
			while(!Next.empty() && (Next.front() == ' ' || Next.front() == '\t')) Next.remove_prefix(1);
			// 次の行が新しいコメントを開かない事の返戻
			if(!IsLineCommentStart(Next) && !Next.starts_with(CommentRepository::GetOpenerOf(CommentNotation::Block))) return false;
		// 行コメントの後に１行の説明を置ける事の返戻
		} else if(Newline == std::string_view::npos) return false;
		// 脱落の確認（整形仕様 8.6）
		ConfirmDrop(Found.IsRequired, "no line-end position", Noted);
		// 置けない事の返戻
		return true;
	}

	/**
	 * 配置計画の構築関数
	 * 描画順の儘計画へ渡し，コメント行の列の条件を満たせないコメントは整形仕様 8.6 に従って扱う
	 * 描画済のコメント数 C，物理行の長さの和 N，物理行数 L，使用可能な記法の登録数 W に対し O(C + N + L(W + 1))
	 * @param Code 配置枠を与えた出力
	 * @param Records 描画したコメントの記録列の先頭（割当の元の記録の添字を求める）
	 * @param Items 描画済のコメント
	 * @param Reasons 記録毎の置けない理由の格納先（記録数の大きさ）
	 * @return コメントの配置計画
	 * @throws FormatLimitExceeded ドキュメントの物理行が記法の条件を満たせない場合（脱落させず，フォーマッターの不具合の失敗とする，整形仕様 8.5，9.1）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
	 */
	CommentPlacementPlan CommentPlacer::BuildPlan(
		const LaidOutCode &Code,
		const CommentRecord *const Records,
		std::vector<RenderedComment> &&Items,
		std::vector<std::string_view> &Reasons
	) {
		// コメント行の成立判定と配置計画への追加
		CommentPlacementPlan Plan(Code);
		// 出力の先頭の配置枠（最初の断片の前の独立行，コードの無い出力の末尾）へ既にコメントを置いたか
		bool IsHeadTaken = false;
		for(RenderedComment &Item : Items) {
			const bool IsHeadSlot =
			!Item.Slot.Fragment && (Item.Slot.Kind == CommentSlotKind::BeforeLine || Item.Slot.Kind == CommentSlotKind::DocEnd);
			// 同じ配置枠の割当は並びの順に出力する為，出力の先頭に置くのは先頭の配置枠の最初のコメントだけとする
			std::optional<CommentBlock> Block = CommentBlock::Make(
				CommentRepository::GetRulesOf(*Item.Record),
				Code,
				std::move(Item.Lines),
				Item.Slot,
				IsHeadSlot && !IsHeadTaken
			);
			if(!Block) {
				ConfirmDrop(Item.IsRequired, "comment lines do not satisfy the notation", Reasons[static_cast<size_t>(Item.Record - Records)]);
				continue;
			}
			if(!Plan.IsInsertionSuccessful(Item.Slot, std::move(*Block), { NoNode, static_cast<size_t>(Item.Record - Records) })) {
				throw FormatLimitExceeded("comment insertion violates its slot contract", FailureReason::FormatterDefect);
			}
			IsHeadTaken = IsHeadTaken || IsHeadSlot;
		}
		// 配置計画の返戻
		return Plan;
	}

	/**
	 * コメント配置関数（整形仕様 8.5）
	 * 確定したコードの配置枠へ，分離して置いたコメントを原文での種類の儘割り当てる
	 * コードのテキストと空行は読むだけで変えず，配置枠とコメント行の列の組だけを返す
	 * 出力記法・本文構造・配置枠の決定と描画・配置計画の構築の総費用 T，断片数 F，ノード数 V，候補数 C，トークン片数 P，配置枠数 S，候補のテキストと描画した行の総長 N に対し O(T + F + V log(V + 1) + C(log(V + 1) + log(P + 1) + log(S + 1)) + N)
	 * @param Code 変更不能なコードの出力
	 * @param Comments アンカーのノード毎のコメント
	 * @param Reasons 記録毎の置けない理由の格納先（記録数の大きさへ揃える）
	 * @return コメントの配置計画
	 * @throws FormatLimitExceeded 出力が再入力と同じ上限を超える場合は `LimitExceeded`
	 * @throws FormatLimitExceeded ドキュメントのコード境界・配置枠・物理行の条件が不成立なら `FormatterDefect`（整形仕様 8.5）
	 * @throws FormatLimitExceeded アンカーが出力に現れない場合，又は記録が記法の定義を持たない場合は `FormatterDefect`（取得先から伝える）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む識別子が位置表に無い場合
	 */
	CommentPlacementPlan CommentPlacer::PlaceLocal(
		const LaidOutCode &Code,
		const CommentRepository &Comments,
		std::vector<std::string_view> &Reasons
	) {
		// 記録毎の理由の格納先の初期化
		const std::span<const CommentRecord> Records = Comments.GetRecords();
		Reasons.assign(Records.size(), std::string_view());
		// コメントの無い入力の空の配置計画の返戻
		if(Records.empty()) return CommentPlacementPlan(Code);
		const AnchorPositionMap &Anchors = Code.GetAnchors();
		const NotationRules &Rules = CommentRepository::GetRulesOf(Records.front());
		const std::span<const CodeFragment> Fragments = Code.GetFragments();
		// 記録の置けない理由の格納先
		const auto NoteOf = [&Records, &Reasons](const CommentRecord &Record) -> std::string_view & {
			// 記録の位置の格納先の返戻
			return Reasons[static_cast<size_t>(&Record - Records.data())];
		};
		// 記録毎の出力記法での候補の収集（グループと順は入力の儘）
		std::vector<std::pair<uint32_t, uint32_t>> OpaqueRanges;
		const std::vector<Candidate> Candidates = CollectCandidates(Code, Comments, OpaqueRanges, Reasons);
		// 行頭の開始・終端の行条件を持つ埋込ドキュメントを描き得るか
		const bool HasHeadFrames = Rules.IsAvailable(CommentNotation::RubyEmbeddedDocument);
		// 行形式へ揃えるとコメントとして読み直せなく為る範囲（行末迄を本文が飲むノードと読めなかった領域，位置の順に並べて重なりを統合する）
		std::sort(OpaqueRanges.begin(), OpaqueRanges.end());
		size_t Merged = 0;
		for(const std::pair<uint32_t, uint32_t> &Range : OpaqueRanges) {
			if(Merged && Range.first <= OpaqueRanges[Merged - 1].second) {
				OpaqueRanges[Merged - 1].second = std::max(OpaqueRanges[Merged - 1].second, Range.second);
			} else OpaqueRanges[Merged++] = Range;
		}
		OpaqueRanges.resize(Merged);
		// 置場が範囲の内か終わりに在り元の記法を保つか（範囲の数 R に対し O(log R)）
		const auto IsOpaqueAt = [&OpaqueRanges](const uint32_t Dst) -> bool {
			// 位置を含む逐語領域の探索
			const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After = std::upper_bound(
				OpaqueRanges.begin(),
				OpaqueRanges.end(),
				Dst,
				[](const uint32_t Pos, const std::pair<uint32_t, uint32_t> &Range) -> bool {
					// 範囲の始まりとの比較の返戻
					return Pos < Range.first;
				}
			);
			// 置場以前に始まる最後の範囲の内か終わりに在るかの返戻
			return After != OpaqueRanges.begin() && Dst <= std::prev(After)->second;
		};
		std::vector<RenderedComment> Items;
		Items.reserve(Candidates.size());
		// 描画済のコメントの追加（配置枠を与えれない位置のコメントは整形仕様 8.6 に従って除く）
		const auto AddItem =
		[&](const Candidate &Found, const std::optional<CommentSlotId> Slot, std::vector<std::string> &&Lines) -> void {
			// 配置枠の有無の判定
			if(!Slot) {
				ConfirmDrop(Found.IsRequired, "no slot", NoteOf(*Found.Record));
				// 配置枠の無い通常コメントを脱落させた場合の終了
				return;
			}
			Items.push_back({ std::move(Lines), *Slot, Found.Record, Found.IsRequired });
			// 終了
			return;
		};
		// 行末へ置いたコメントが行コメントを開いた断片（後続の本文は其の行コメントへ続く）
		uint32_t LineCommentFragment = std::numeric_limits<uint32_t>::max();
		std::vector<std::string> TrailingBuffers;
		std::vector<std::string_view> TrailingBodies;
		for(size_t Idx = 0; Idx < Candidates.size();) {
			if(Candidates[Idx].Where == CommentSlotKind::DocEnd) {
				// コードの断片の後のドキュメントの独立した行（所属する根の深さ）
				const Candidate &Found = Candidates[Idx++];
				std::string Buf;
				const std::string_view Body = RenderBody(Rules, Found, CommentSlotKind::OwnLine, false, Buf);
				AddItem(
					Found,
					Code.GetSlots().Find(CommentSlotKind::DocEnd, 0, 0),
					RenderLines(Body, Code.GetFollowingTabs().value_or(0), true, HasHeadFrames)
				);
				continue;
			}
			const uint32_t Fragment = Candidates[Idx].Fragment, LineStart = Fragments[Fragment].Start, LineEnd = Fragments[Fragment].End;
			const size_t Tabs = Anchors.FragmentTabs[Fragment];
			// 断片の中の同じ種類の候補の列挙
			const auto Next = [&](const CommentSlotKind Where) -> const Candidate * {
				// 同じ断片・種類の次の候補の返戻
				return Idx < Candidates.size() && Candidates[Idx].Fragment == Fragment && Candidates[Idx].Where == Where ?
				&Candidates[Idx++] :
				nullptr;
			};
			// 此の行の先行コメントをアンカーと同じ深さで本文より先に置く（空行は整形仕様 2.2 に従いコメントの内容で変えない）
			while(const Candidate *const Found = Next(CommentSlotKind::BeforeLine)) {
				std::string Buf;
				const std::string_view Body = RenderBody(Rules, *Found, CommentSlotKind::BeforeLine, IsOpaqueAt(LineStart), Buf);
				AddItem(
					*Found,
					Code.GetSlots().Find(CommentSlotKind::BeforeLine, Fragment, 0),
					RenderLines(Body, Found->Tabs, true, HasHeadFrames)
				);
			}
			// 行の中へ差し込む文中のコメント（前後の空白はトークンへ密着させる所を除いて１つ置く）
			uint32_t CopyFrom = LineStart + static_cast<uint32_t>(Tabs);
			bool IsInlineLineOpen = false;
			uint32_t InlineLinePos = 0;
			const uint32_t Content = LineStart + static_cast<uint32_t>(Tabs);
			Adjacent Prev = Tabs ? Adjacent::Tab : Adjacent::Newline;
			while(const Candidate *const Found = Next(CommentSlotKind::Inline)) {
				const uint32_t Dst = std::max(Found->Offset, CopyFrom);
				// 同じ境界で行コメントの後に続く物は，行コメントと共に行末へ集まる物として積む（整形仕様 8.5）
				const bool IsAfterLineComment = IsInlineLineOpen && InlineLinePos == Dst;
				if(
					!Rules.LineCommentTerminator.empty() && IsAfterLineComment && Found->Text.find(Rules.LineCommentTerminator) != std::string::npos
				) {
					ConfirmDrop(Found->IsRequired, "a preceding line comment would expose a PHP close tag", NoteOf(*Found->Record));
					continue;
				}
				std::string Buf;
				const std::string_view Body = RenderBody(
					Rules,
					*Found,
					IsAfterLineComment || IsLineCommentStart(Found->Text) ? CommentSlotKind::LineEnd : CommentSlotKind::Inline,
					IsOpaqueAt(Dst),
					Buf
				);
				if(IsAfterLineComment && IsUnplaceableLineEnd(*Found, Body, true, NoteOf(*Found->Record))) continue;
				if(Dst > CopyFrom) Prev = GetAdjacentBefore(Code, Dst, Content);
				if(IsLineCommentStart(Body)) {
					IsInlineLineOpen = true;
					InlineLinePos = Dst;
				}
				std::vector<std::string> Lines = RenderLines(Body, Tabs, false, HasHeadFrames);
				// 開括弧の直後と，除くと前後のトークンが融合する境界の物を除く区切空白（整形仕様 5.3.3）
				// 閉じの境界の前へ移した行末コメントは，開括弧を含む同じ行のコードに続け，記録したタブの数が正なら其の数のタブ，０なら半角スペース１つを前に置く
				const bool IsJoint = Found->Record->Format.IsTokenJoint, IsTrailing = Found->Record->Kind == CommentKind::Trailing;
				const size_t Leading = IsTrailing ? Found->Record->Format.LeadingTabCount : 0;
				if(IsTrailing ? Prev == Adjacent::Code || Prev == Adjacent::OpenBracket : Prev == Adjacent::Code && !IsJoint) {
					Lines.front().insert(0, Leading ? Leading : 1, Leading ? '\t' : ' ');
				}
				// 後続のコードがコメントへ密着しない様に区切の空白の配置（閉括弧の前は元から空白が在った時だけ置く）
				if(Dst < LineEnd && !IsJoint) {
					const CodePiece *const Following = Code.GetPieceFrom(Dst);
					if(
						const CodePiece *const Starting = Following && Following->Start == Dst ? Following : nullptr;
						Following && Following->Start <= Dst && !HasShape(Starting, CodePiece::StartsSeparator) &&
						(!HasShape(Starting, CodePiece::StartsClosingBracket) || GetAdjacentBefore(Code, Dst, Content) == Adjacent::Space)
					) Lines.back() += ' ';
				}
				Prev = GetAdjacentOf(Lines.back().back());
				CopyFrom = Dst;
				AddItem(*Found, Code.GetSlots().Find(CommentSlotKind::Inline, Fragment, Dst), std::move(Lines));
			}
			// 行末の字（文中のコメントで終わる行は其のコメントの末尾）
			Adjacent Tail =
			CopyFrom == LineEnd ? Prev : LineEnd > LineStart ? GetAdjacentBefore(Code, LineEnd, Content) : Adjacent::Newline;
			// 行末の囲みは，後続の囲みを行コメントの本文へ吸収しない記法で合成
			size_t TrailingEnd = Idx, TrailingCount = 0;
			while(TrailingEnd < Candidates.size() && Candidates[TrailingEnd].Fragment == Fragment) {
				if(Candidates[TrailingEnd].Where != CommentSlotKind::OwnLine) ++TrailingCount;
				++TrailingEnd;
			}
			TrailingBuffers.clear();
			TrailingBuffers.resize(TrailingCount);
			TrailingBodies.resize(TrailingCount);
			size_t TrailingIdx = TrailingCount;
			bool CanStartLineComment = true;
			for(size_t At = TrailingEnd; At > Idx;) {
				const Candidate &Found = Candidates[--At];
				if(Found.Where == CommentSlotKind::OwnLine) continue;
				--TrailingIdx;
				TrailingBodies[TrailingIdx] = RenderBody(
					Rules,
					Found,
					Found.Where,
					IsOpaqueAt(LineEnd) || !CanStartLineComment && CommentRepository::IsBlockNotation(Found.Record->Notation),
					TrailingBuffers[TrailingIdx]
				);
				CanStartLineComment = IsLineCommentStart(TrailingBodies[TrailingIdx]);
			}
			// 此の行末に対応する行末と後の独立した行のコメント
			while(Idx < Candidates.size() && Candidates[Idx].Fragment == Fragment) {
				const Candidate &Found = Candidates[Idx++];
				std::string Buf;
				const std::string_view Body =
				Found.Where == CommentSlotKind::OwnLine ? RenderBody(Rules, Found, Found.Where, false, Buf) : TrailingBodies[TrailingIdx++];
				// アンカーの行の後の独立した行
				if(Found.Where == CommentSlotKind::OwnLine) {
					AddItem(Found, Code.GetSlots().Find(CommentSlotKind::OwnLine, Fragment, 0), RenderLines(Body, Found.Tabs, true, HasHeadFrames));
					continue;
				}
				if(
					!Rules.LineCommentTerminator.empty() && LineCommentFragment == Fragment &&
					Found.Text.find(Rules.LineCommentTerminator) != std::string::npos
				) {
					ConfirmDrop(Found.IsRequired, "a preceding line comment would expose a PHP close tag", NoteOf(*Found.Record));
					continue;
				}
				if(IsUnplaceableLineEnd(Found, Body, LineCommentFragment == Fragment, NoteOf(*Found.Record))) continue;
				std::vector<std::string> Lines = RenderLines(Body, Tabs, false, HasHeadFrames);
				// 前置区切（記録したタブの数が正なら其の数のタブ，０なら半角スペース１つ，整形仕様 8.5）
				if(Tail != Adjacent::Space && Tail != Adjacent::Newline) {
					const size_t Leading = Found.Record->Format.LeadingTabCount;
					Lines.front().insert(0, Leading ? Leading : 1, Leading ? '\t' : ' ');
				}
				Tail = GetAdjacentOf(Lines.back().back());
				// 最後の行が行コメントを開いた断片の記録（積んだ後の物は先に開いた行コメントの本文へ続く）
				if(LineCommentFragment != Fragment && IsLineCommentStart(Body.substr(Body.rfind('\n') + 1))) LineCommentFragment = Fragment;
				AddItem(Found, Code.GetSlots().Find(CommentSlotKind::LineEnd, Fragment, 0), std::move(Lines));
			}
		}
		// 共通配置で描画したコメントの配置計画の返戻
		return BuildPlan(Code, Records.data(), std::move(Items), Reasons);
	}

	/**
	 * コメント配置関数（整形仕様 8.5）
	 * 親と子の所有記録を其々同じ規則で配置し，子の配置枠を親が確定した配置枠へコピーする
	 * 子の記録を親の通常コメントへ混ぜず，計画は配置枠とコメント行の列だけを持つ
	 * 親子の共通配置の費用の和 T，子の所有領域数 R，割当数 C，配置枠数 S，転写する行の長さの和 N に対し平均 O(T + R + C log(S + 1) + N)
	 * @param Code 子の断片と配置枠も具体化した変更不能なコード
	 * @param Comments 親の通常記録と子の独立した所有経路
	 * @param Reasons 所有者毎の脱落理由の格納先
	 * @return 親の配置枠へのコメントの割当と最終テキストの行頭の位置表を持つ計画
	 * @throws FormatLimitExceeded 子の所有記録・所有経路・対応する配置枠が無い場合，又は配置枠が別の出力に属する場合は `FormatterDefect`
	 * @throws FormatLimitExceeded 親又は子の共通配置が出力上限を超える場合は `LimitExceeded`（共通配置から伝える）
	 * @throws FormatLimitExceeded ドキュメントのコード境界・配置枠・物理行の条件に違反する場合は `FormatterDefect`（共通配置から伝える）
	 * @throws FormatLimitExceeded アンカーの出力位置・記法の定義が不足する場合は `FormatterDefect`（共通配置から伝える）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む識別子が位置表に無い場合
	 * @throws ProcessingInterrupted 処理の中断を要求された場合
	 */
	CommentPlacementPlan CommentPlacer::Place(
		const LaidOutCode &Code,
		const CommentRepository &Comments,
		std::unordered_map<NodeId, std::vector<std::string_view>> &Reasons
	) {
		// 工程の入口での中断の確認
		ParserAllocator::CheckInterruption();
		// 親の記録の配置と子の配置枠の統合
		CommentPlacementPlan Plan = PlaceLocal(Code, Comments, Reasons[NoNode]);
		for(const OwnedRegionSpan &Region : Code.GetAnchors().OwnedRegions) {
			const std::unordered_map<NodeId, CommentRepository::OwnedComments>::const_iterator Found =
			Comments.OwnedChildren.find(Region.Node);
			if(Found == Comments.OwnedChildren.end() || !Region.Placement) {
				throw FormatLimitExceeded("embedded comments have no ownership route", FailureReason::FormatterDefect);
			}
			const LaidOutCode &Child = *Region.Placement;
			const std::span<const CommentRecord> ChildRecords = Found->second.Records->GetRecords();
			CommentPlacementPlan ChildPlan = PlaceLocal(Child, *Found->second.Records, Reasons[Region.Node]);
			for(CommentInsertion &Insertion : ChildPlan.Insertions) {
				const std::optional<CommentSlotId> Target = [&] -> std::optional<CommentSlotId> {
					// 子の末尾に対応する配置枠の返戻
					if(Insertion.Slot.Kind == CommentSlotKind::DocEnd) return Region.Terminal;
					// 子の断片と位置の親への対応付
					const uint32_t Fragment = Region.FirstFragment + Insertion.Slot.Fragment;
					const uint32_t Offset = Insertion.Slot.Kind == CommentSlotKind::Inline ?
					Code.GetFragments()[Fragment].Start + Insertion.Slot.Offset - Child.GetFragments()[Insertion.Slot.Fragment].Start :
					0;
					// 親の配置枠の返戻
					return Code.GetSlots().Find(Insertion.Slot.Kind, Fragment, Offset);
				}();
				if(!Target) throw FormatLimitExceeded("embedded slot mapping is incomplete", FailureReason::FormatterDefect);
				// 同じ行のタグの間の子の末尾の独立コメントは，閉タグの前で行を終える（行頭で開く記法は置ける位置が無く脱落，整形仕様 8.6）
				if(Insertion.Slot.Kind == CommentSlotKind::DocEnd && Target->Kind == CommentSlotKind::Inline) {
					if(!Insertion.Comment.IsLineBreakingSuccessful(Code, *Target, Code.GetAnchors().FragmentTabs[Target->Fragment])) continue;
					if(!Plan.IsInsertionSuccessful(*Target, std::move(Insertion.Comment), { Region.Node, Insertion.Record.Index })) {
						throw FormatLimitExceeded("embedded slot belongs to another output", FailureReason::FormatterDefect);
					}
					continue;
				}
				// 確認済の記法を親の配置枠へ移し，本文の所有を計画へ渡す
				if(
					!Insertion.Comment.IsRebindingSuccessful(CommentRepository::GetRulesOf(ChildRecords[Insertion.Record.Index]), Code, *Target) ||
					!Plan.IsInsertionSuccessful(*Target, std::move(Insertion.Comment), { Region.Node, Insertion.Record.Index })
				) throw FormatLimitExceeded("embedded slot belongs to another output", FailureReason::FormatterDefect);
			}
		}
		// 配置枠の断片・種類・位置に従う出力の順への整列（同じ配置枠では計画の順）
		StableOrder::ByKey(
			std::span(Plan.Insertions),
			[](const CommentInsertion &Entry) -> std::array<size_t, 3> {
				return { Entry.Slot.Fragment, static_cast<size_t>(Entry.Slot.Kind), Entry.Slot.Offset };
			}
		);
		// 確定した出力の順の最終テキストの行頭の位置表
		Plan.LineStarts = OutputLineTable(Code, Plan);
		// コメント割当の計画の返戻
		return Plan;
	}
} // namespace Core
