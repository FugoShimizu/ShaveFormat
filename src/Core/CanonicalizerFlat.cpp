#include "Canonicalizer.hpp"
#include "FormatIR.hpp"
#include "NodeId.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include "../Util/CharClass.hpp"
#include <algorithm>
#include <cctype>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace Core {
	/**
	 * 単独のトークンを包む部分木の役割の判定関数
	 * 空の葉とトークンを包むラッパーを除いた内容が１つなら，其の投影済の役割を読む
	 * O(1)
	 * @param State 子列の要約を共有する構築状態
	 * @param Id 部分木
	 * @param Wanted トークンの役割
	 * @return 単独のトークンが役割を持てば `true`
	 */
	bool Canonicalizer::HasSingleTokenRole(const Builder &State, const NodeId Id, const Role Wanted) {
		// ノードの無い事の返戻
		if(Id == NoNode) return false;
		// 部分木を再探索せず，確定したトークンを取得する
		const NodeId Token = State.Contexts[Id].SingleToken;
		// 投影済の役割を持つ事の返戻
		return Token != NoNode && State.Syntax.Is(Token, Wanted);
	}

	/**
	 * 定義が役割を持つかの判定関数
	 * @param Def トークンの綴りの定義（無ければ `nullptr`）
	 * @param Wanted 確認する役割
	 * @return 定義が役割を持てば `true`
	 */
	bool Canonicalizer::IsRole(const KindDef *const Def, const Role Wanted) {
		// 定義が役割を持つかの返戻
		return Def && Def->Roles.test(static_cast<size_t>(Wanted));
	}

	/**
	 * 折返の判定で共有するトークンの定義の取得関数
	 * 共有済の綴りの定義を使い，未照会の葉だけ固定表を引いて控える
	 * 未照会のトークン長 B に対し期待値 O(B)，共有済なら O(1)
	 * @param State ノード毎の要約を持つ構築状態
	 * @param Id トークンのノード（部分木なら定義無）
	 * @return トークンの綴りの定義（登録が無ければ `nullptr`）
	 * @throws std::out_of_range 照会するノードがノード表に無い場合
	 */
	const KindDef *Canonicalizer::GetBreakTokenOf(Builder &State, const NodeId Id) {
		// 照会するノードの取得
		const SyntaxNode &Node = State.Syntax.GetNode(Id);
		// 葉でない場合又は種別が無い場合の返戻
		if(!Node.Kind.Def || !Node.Children.empty()) return nullptr;
		// 補間の区切に投影済の開閉の定義が有る場合の返戻
		if(Node.Facts.GetExtra().DelimiterDef) return Node.Facts.GetExtra().DelimiterDef;
		NodeCtx &Ctx = State.Contexts[Id];
		// 共有済の定義の返戻
		if(Ctx.IsSpacingTokenKnown && !Node.Lexeme.empty()) return Ctx.SpacingToken;
		const KindDef *const Def = State.Syntax.GetRules().GetTokenDef(Node.Lexeme);
		// 空白の照会でも使う非空の綴りの定義を控える
		if(!Node.Lexeme.empty()) {
			Ctx.IsSpacingTokenKnown = true;
			Ctx.SpacingToken = Def;
		}
		// 未照会の葉の定義の返戻
		return Def;
	}

	/**
	 * トークンの折返の側の判定関数（行分割仕様 1.2）
	 * 開き・要素の区切・演算子はトークンの後，閉じ・メンバー参照はトークンの前で折る
	 * 固定表へ照会するトークンの長さ B に対し O(B)
	 * @param Syntax 構文モデル
	 * @param Id トークンのノード
	 * @param Def 実際の綴りの定義（登録が無ければ `nullptr`）
	 * @param IsFirst 親の最初の名前付の子より前のトークンか
	 * @return 折返の側（折らない場合は `BreakSide::None`）
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	Canonicalizer::BreakSide Canonicalizer::SplitSide(
		const SyntaxModel &Syntax,
		const NodeId Id,
		const KindDef *const Def,
		const bool IsFirst
	) {
		// トークンの折返の側の判定
		const SyntaxRules &Rules = Syntax.GetRules();
		// 型又は値の並びの山括弧を，比較演算子と区別する
		if(
			(IsRole(Def, Role::LessThanToken) || IsRole(Def, Role::GreaterThanToken)) &&
			Syntax.Is(Syntax.GetParentOf(Id), Role::AngleBracketList)
		) return IsRole(Def, Role::LessThanToken) ? BreakSide::Tail : BreakSide::Head;
		// 行末へ置く語の演算子の返戻
		if(!IsFirst && Syntax.GetChildrenOf(Id).empty() && Syntax.Is(Id, Role::TrailingOperatorToken)) return BreakSide::Tail;
		// 行頭へ置く節の語，又はメンバー参照の返戻
		if(
			Syntax.GetChildrenOf(Id).empty() && Syntax.Is(Id, Role::LeadingClauseToken) ||
			Rules.HasHeadMemberArrow && IsRole(Def, Role::MemberAccessArrow)
		) return BreakSide::Head;
		// 自動の文区切を避ける行末の返戻
		if(Rules.HasAutomaticLineTerminator && IsRole(Def, Role::DotToken)) return BreakSide::Tail;
		// 行頭へ置くトークン（行の先頭では折らない）の返戻
		if(IsRole(Def, Role::LeadingBreakToken)) return IsFirst ? BreakSide::None : BreakSide::Head;
		// 何処でも行末に置くトークンの返戻
		if(IsRole(Def, Role::TrailingBreakToken)) return BreakSide::Tail;
		// 演算子を行末に置く事の返戻
		return !IsFirst && IsRole(Def, Role::TrailingOperatorToken) ? BreakSide::Tail : BreakSide::None;
	}

	/**
	 * トークンの葉の組立関数
	 * 葉の要素を其の場で書いて区間に繋ぎ，端と改行の事実を確定する
	 * トークンのテキスト長 L に対し O(L)
	 * @param State 構築中の状態（要素を作る中間表現と端の識別番号を持つ）
	 * @param Id トークンの葉又はテキストを保つ領域のノード
	 * @return ノードのアンカーを兼ねるトークンの区間（改行を含むテキストは変更不能な値，空のトークンは区間を持たない）
	 * @throws FormatLimitExceeded 共有領域の大きさが番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc トークン又は本文の部品のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	Canonicalizer::Built Canonicalizer::BuildLeaf(Builder &State, const NodeId Id) {
		// トークンの葉の組立
		const SyntaxModel &Syntax = State.Syntax;
		FormatWriter &IR = State.IR;
		const SyntaxNode &Node = Syntax.GetNode(Id);
		const std::string_view Lexeme = Node.Lexeme;
		Built Result;
		const bool IsCollapsibleText = IsRole(Node.Kind.Def, Role::CollapsibleText);
		std::vector<size_t> LineEnds;
		if(IsCollapsibleText) for(size_t Idx = 0; Idx < Lexeme.size(); ++Idx) if(Lexeme[Idx] == '\n') LineEnds.push_back(Idx);
		const bool IsMultiline = !LineEnds.empty();
		bool HasNewline = false;
		// 本文の必須改行だけをトークンから分け，空白は本文の値として保持
		if(IsCollapsibleText && IsMultiline) {
			const FormatRange Text = IR.Keep(Lexeme);
			FormatItem Anchor;
			Anchor.Kind = FormatItemKind::AnchorBegin;
			Anchor.Node = Id;
			IR.Append(IR.Write(Anchor), Result.Span);
			// 行の部品の端（前の部品と最後の部品）
			EdgeItem Prev, Last;
			for(size_t Idx = 0, Start = 0; Idx <= LineEnds.size(); ++Idx) {
				const bool HasNext = Idx < LineEnds.size();
				const size_t End = HasNext ? LineEnds[Idx] : Lexeme.size();
				if(Start < End) {
					FormatItem Part;
					Part.Text = { Text.Begin + static_cast<uint32_t>(Start), static_cast<uint32_t>(End - Start) };
					IR.Append(IR.Write(Part), Result.Span);
					Prev = Last;
					Last = {};
					Last.Item = State.NextItem++;
					Last.Node = Id;
					Last.FirstChar = static_cast<unsigned char>(Lexeme[Start]);
					Last.LastChar = static_cast<unsigned char>(Lexeme[End - 1]);
					Last.DoesEndWithSpace = Lexeme[End - 1] == ' ';
					if(Result.Head.Item == NoItem) Result.Head = Last;
				}
				if(HasNext) {
					FormatItem Newline;
					Newline.Kind = FormatItemKind::HardBreak;
					IR.Append(IR.Write(Newline), Result.Span);
					Prev = Last;
					Last = {};
					Last.Item = State.NextItem++;
					Last.Node = Id;
					Last.Kind = FormatItemKind::HardBreak;
					Last.DoesEndWithNewline = true;
					if(Result.Head.Item == NoItem) Result.Head = Last;
					Start = End + 1;
				}
			}
			FormatItem Closing;
			Closing.Kind = FormatItemKind::AnchorEnd;
			IR.Append(IR.Write(Closing), Result.Span);
			// 本文の行端空白を分けた並びの端は部分トークンで，元のトークン全体ではない
			Result.Tail = Last;
			Result.BeforeTail = Prev;
			Result.BeforeTail.DoesEndWithSpace = false;
			Result.BeforeTail.DoesEndWithNewline = Prev.Item != NoItem && (Prev.Kind == FormatItemKind::HardBreak || Prev.LastChar == '\n');
		} else {
			const bool IsData = !IsCollapsibleText && IsRole(Node.Kind.Def, Role::TrailingDataSection);
			HasNewline = !IsCollapsibleText && Lexeme.find('\n') != std::string_view::npos;
			const bool HasTextNewline = Node.Facts.HasCodeNewline.value_or(HasNewline);
			const bool IsMultilineCode = Node.Facts.HasMultilineCode.value_or(HasTextNewline);
			const bool IsLiteral = IsRole(Node.Kind.Def, Role::StrLikeAll) || IsRole(Node.Kind.Def, Role::LiteralContent) ||
			IsRole(Node.Kind.Def, Role::LiteralInterior) && !IsRole(Node.Kind.Def, Role::CommentNode);
			// 単独のトークンは本文を比べ直さず，生成時の範囲と改行の事実から端を確定する（空のトークンは書かず，空の地の文の境界はコメントの位置として書く，整形仕様 8.6）
			if(!Lexeme.empty() || IsRole(Node.Kind.Def, Role::CodeBoundary)) {
				FormatItem Leaf;
				if(IsData || HasNewline || Lexeme.empty()) Leaf = MakeVerbatim(IR, Lexeme, Id, IsLiteral || !HasTextNewline, !IsMultilineCode);
				else {
					Leaf.Text = IR.Keep(Lexeme);
					Leaf.Node = Id;
				}
				IR.Append(IR.Write(Leaf), Result.Span);
				const bool IsToken = Leaf.Kind == FormatItemKind::Token;
				Result.Head.Item = State.NextItem++;
				Result.Head.Node = Id;
				Result.Head.Kind = Leaf.Kind;
				Result.Head.FirstChar = Lexeme.empty() ? '\0' : static_cast<unsigned char>(Lexeme.front());
				Result.Head.LastChar = Lexeme.empty() ? '\0' : static_cast<unsigned char>(Lexeme.back());
				Result.Head.IsWholeToken = IsToken;
				Result.Head.DoesEndWithNewline = !IsToken && EndsLine(Syntax, Lexeme);
				Result.Head.DoesEndWithSpace = !Lexeme.empty() && Lexeme.back() == ' ';
			}
			Result.Tail = Result.Head;
			Result.HasBreak = HasTextNewline && !IsLiteral;
			State.LastLeaf = Id;
		}
		// 葉の端と改行の情報の記録
		Result.Tail.ShouldBreakAfter = IsRole(Node.Kind.Def, Role::DeferredLiteralBody);
		if(IsCollapsibleText) Result.HasBreak = IsMultiline;
		// トークンの葉の返戻
		return Result;
	}

	/**
	 * 選択可能な境界を作らない領域かの判定関数（整形仕様 5.4，5.6）
	 * 文を並べるコンテナーでない親の中のエラー領域の兄弟はパーサーの回復が形を決めた断片の為，本体と文のコンテナーと展開要因を含む構文を除いて内部を折らない（エラーを越える構造を折返の根拠にしない）
	 * 展開要因の初回の判定は部分木のノード数 V に対し O(V)（控えでノード毎に１回），其の他は O(1)
	 * @param State 構築中の状態（エラー領域を直接の子に持つ事実と展開要因の控えを共有する）
	 * @param Id ノード
	 * @return エラー領域・マクロのトークン列・観測されるテキスト・改行を許さない補間か，文を並べない親の中の展開要因を含まない断片のエラー領域の兄弟なら `true`
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range 照会するノードがノード表に無い場合
	 */
	bool Canonicalizer::IsUnbreakable(Builder &State, const NodeId Id) {
		// 選択可能な境界を作らない領域の判定
		const SyntaxModel &Syntax = State.Syntax;
		const NodeId Parent = Syntax.GetParentOf(Id);
		const SyntaxFacts &Facts = Syntax.GetNode(Id).Facts;
		// テキスト又は構文上の制約で改行出来ない領域か，本体でもエラー領域の外で展開要因を含む構文でもないエラー領域の兄弟かの返戻
		// 子の間の原文の間隙を保つ保護領域の構文は，展開要因を見ずに原文の儘とする（整形仕様 5.4）
		return Syntax.Is(Id, Role::Error) || Syntax.Is(Id, Role::HardLineDirective) || Facts.DoesObserveText ||
		Facts.DoesRequireInlineCode ||
		Parent != NoNode && State.Contexts[Parent].HasDirectError && Parent != Syntax.GetRoot() && !Syntax.Is(Parent, Role::StmtHost) &&
		!Syntax.Is(Parent, Role::DocHostSeq) && !State.Contexts[Parent].IsMemberSequence && !Syntax.HasField(Id, ChildRole::Body) &&
		!Syntax.Is(Id, Role::StmtHost) && (Facts.IsInErrorZone || !HasExpansionReason(State, Id));
	}

	/**
	 * 密着する括弧内の改行の可否の判定関数（行分割仕様 1.1，1.2）
	 * 並びの開きの後と閉じの前だけを認め，外側の接頭記号との密着と内側の合法な境界を区別する
	 * O(1)
	 * @param Syntax 構文と役割
	 * @param Id 並びのノード
	 * @param Idx 直接の子の前の境界
	 * @return 平坦時の密着を改行へ置き換えれる境界なら `true`
	 */
	bool Canonicalizer::CanBreakTightBoundary(const SyntaxModel &Syntax, const NodeId Id, const uint32_t Idx) {
		const bool IsAngleBracketList = Syntax.Is(Id, Role::AngleBracketList);
		// 空白を許す並び又はコロンの構文でない場合の返戻
		if(!IsAngleBracketList && !Syntax.Is(Id, Role::BreakableDelimiterInterior) && !Syntax.Is(Id, Role::NormColon)) return false;
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
		// 並びの内部の開きの後又は閉じの前かの返戻
		return Idx && Idx < Children.size() && (
			Syntax.IsTokenRole(Children[Idx - 1], Role::OpeningParenToken) ||
			Syntax.IsTokenRole(Children[Idx - 1], Role::OpeningBracketToken) ||
			Syntax.IsTokenRole(Children[Idx - 1], Role::OpeningBraceToken) || Syntax.IsTokenRole(Children[Idx], Role::ClosingBraceToken) ||
			Syntax.IsTokenRole(Children[Idx], Role::ClosingParenToken) || Syntax.IsTokenRole(Children[Idx], Role::ClosingSquareToken) ||
			IsAngleBracketList &&
			(Syntax.IsTokenRole(Children[Idx - 1], Role::LessThanToken) || Syntax.IsTokenRole(Children[Idx], Role::GreaterThanToken))
		);
	}

	/**
	 * 子の間の選択可能な境界の判定関数（行分割仕様 1.1~1.3）
	 * トークンの折返の側でトークンの前後の境界を候補にし，意味を保って折れない境界を除く
	 * 直接の子数 C，辿る末端の列の長さの和 D に対し O(C + D) とテキスト・隣接トークン・補助判定の総費用
	 * @param State 構築中の状態（外側の継続の要約を持つ）
	 * @param Id ノード
	 * @return 子の番号毎の其の子の前の境界が候補か（封止中は空，其れ以外は子の数＋１の並び）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	std::pmr::vector<uint8_t> Canonicalizer::BreakBoundaries(Builder &State, const NodeId Id) {
		// 封止中の未確保の候補列の返戻
		if(State.NoBreakDepth) return std::pmr::vector<uint8_t>(&State.BoundaryMemory);
		// 子の間の選択可能な境界の判定
		const SyntaxModel &Syntax = State.Syntax;
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
		const bool IsAngleBracketList = Syntax.Is(Id, Role::AngleBracketList);
		std::pmr::vector<uint8_t> Result(Children.size() + 1, 0, &State.BoundaryMemory);
		// 保護するトークン列は括弧のネストと要素の区切をグループにし，意味を持つ密着を折らない
		if(Syntax.GetNode(Id).Facts.TokenSpacing != TokenSpacingMode::None) {
			const std::span<const SemanticBoundary> Boundaries = Syntax.GetNode(Id).Facts.GetExtra().Boundaries.GetView();
			size_t Cursor = 0;
			for(uint32_t Idx = 1; Idx < Children.size(); ++Idx) {
				while(Cursor < Boundaries.size() && Boundaries[Cursor].Before < Idx) ++Cursor;
				if(
					const SemanticBoundary *const Boundary =
					Cursor < Boundaries.size() && Boundaries[Cursor].Before == Idx ? &Boundaries[Cursor] : nullptr;
					Boundary && Boundary->Kind == BoundaryKind::TokenGlued
				) continue;
				const LexicalEdge Prev = State.Contexts[Children[Idx - 1]].LastEdge;
				const bool IsOpen = Syntax.IsEdgeCharRole(Prev, Role::OpeningBracketLead);
				const bool IsClose = Syntax.IsEdgeCharRole(State.Contexts[Children[Idx]].FirstEdge, Role::ClosingBracketLead);
				Result[Idx] = !(IsOpen && IsClose) &&
				(IsOpen || IsClose || Syntax.IsEdgeCharRole(Prev, Role::CommaTail) || Syntax.IsEdgeCharRole(Prev, Role::StmtTerminatorTail));
			}
			// 括弧と区切の候補の返戻
			return Result;
		}
		// 物理行が必須又は意味を保つ為に内部で折らないノードと，名前付の子だけを折るノードの返戻
		if(
			Children.size() < 2 || IsAngleBracketList && Children.size() == 2 || Syntax.Is(Id, Role::Error) ||
			Syntax.Is(Id, Role::PreprocLine) || Syntax.Is(Id, Role::BreakOpaque) ||
			Syntax.GetNode(Id).Facts.Has(ConstraintKind::NoOptionalBreak) || Syntax.Is(Id, Role::PreprocBranch) ||
			!Syntax.Is(Id, Role::CompactRecurse) && Syntax.Is(Id, Role::Compact)
		) return Result;
		// JSX の本文と文字参照は同じ本文の並びとして扱い，式・要素との合法な境界だけを折る
		if(Syntax.Is(Id, Role::RenderedChildren)) {
			const NodeId Content = Children.size() == 3 ? Children[1] : NoNode; // 開タグ・本文・閉タグだけの並びの本文
			const bool HasPlainText = Syntax.Is(Content, Role::CollapsibleText) && State.Contexts[Content].FirstEdge.Leaf != NoNode &&
			State.Contexts[Content].FirstEdge.Char != ' ' && State.Contexts[Content].FirstEdge.Char != '\t' &&
			State.Contexts[Content].LastEdge.Char != ' ' && State.Contexts[Content].LastEdge.Char != '\t';
			// 属性だけを幅で折る形では本文を同行に保ち，属性値の必須展開とは区別する
			const bool HasInlineAttributes = HasPlainText && Core::SyntaxModel::HasChildMatching(
				Syntax,
				Children.front(),
				// 開タグの属性の子の判定
				[&Syntax](const NodeId Child) -> bool {
					// 属性の子かの返戻
					return Syntax.Is(Child, Role::MarkupAttribute);
				}
			) && !HasExpansionReason(State, Children.front());
			for(uint32_t Idx = 1; Idx < Children.size(); ++Idx) {
				const SemanticBoundary *const Boundary = Syntax.GetNode(Id).Facts.GetBoundaryBefore(Idx);
				const NodeId Prev = Children[Idx - 1], Next = Children[Idx];
				const bool IsPrevText = Syntax.Is(Prev, Role::RenderedText), IsNextText = Syntax.Is(Next, Role::RenderedText);
				const bool HasUnsafeEdge = IsPrevText && (
					!Syntax.Is(Prev, Role::CollapsibleText) || State.Contexts[Prev].LastEdge.Char == ' ' ||
					State.Contexts[Prev].LastEdge.Char == '\t'
				) || IsNextText && (
					!Syntax.Is(Next, Role::CollapsibleText) || State.Contexts[Next].FirstEdge.Char == ' ' ||
					State.Contexts[Next].FirstEdge.Char == '\t'
				);
				Result[Idx] = !(Boundary && (Boundary->Kind == BoundaryKind::Preserved || Boundary->Kind == BoundaryKind::NoBreak)) &&
				!(IsPrevText && IsNextText) && !HasUnsafeEdge && !((Idx == 1 || Idx + 1 == Children.size()) && HasInlineAttributes);
			}
			// 本文の意味を保つ折返候補の返戻
			return Result;
		}
		// メンバーの並びは，囲みの内側と各要素の前を同じグループの候補にする
		if(State.Contexts[Id].IsMemberSequence) {
			bool HasMember = false;
			for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
				const NodeId Child = Children[Idx];
				if(
					Idx && (
						Syntax.IsNamed(Child) || Syntax.IsTokenRole(Child, Role::ClosingBraceToken) ||
						Syntax.IsTokenRole(Child, Role::ClosingParenToken) || Syntax.IsTokenRole(Child, Role::ClosingSquareToken)
					)
				) Result[Idx] = 1;
				if(Syntax.IsNamed(Child)) HasMember = true;
			}
			if(!HasMember) std::ranges::fill(Result, 0);
		}
		// パーサーが読めなかった領域を持つ名前付の子が有ればトークンの境界を候補にしない
		const bool HasErrorChild = State.Contexts[Id].HasErrorChild;
		// 区切の無い隣接する文字列の名前付の子の前（Ruby の単語の配列は先頭の要素の前も）
		if(Syntax.Is(Id, Role::StrSeqContainer)) {
			bool IsFirst = !Syntax.Is(Id, Role::WordArray);
			for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
				if(!Syntax.IsNamed(Children[Idx])) continue;
				if(!IsFirst) Result[Idx] = 1;
				IsFirst = false;
			}
		}
		// 宣言の値の開始と値同士の境界を候補にし，密着・保持境界は共通の組立で除く
		if(Syntax.Is(Id, Role::StyleLexeme) && Syntax.Is(Id, Role::TypedDecl)) {
			bool IsInVal = false;
			for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
				if(Syntax.IsTokenRole(Children[Idx], Role::ColonToken)) IsInVal = true;
				else if(Syntax.IsTokenRole(Children[Idx], Role::StmtTerminatorToken)) IsInVal = false;
				else if(IsInVal) Result[Idx] = 1;
			}
		}
		// トークンの役割に応じた折返候補の収集
		if(!Syntax.Is(Id, Role::UnescapedAttribute) && !HasErrorChild && !Syntax.Is(Id, Role::UnbrokenExceptionBinding)) {
			const bool IsOptionalTypeMember = Syntax.Is(Id, Role::OptionalTypeMember);
			const bool IsOptionalCall = Syntax.Is(Id, Role::OptionalInvocation);
			const bool IsDelimiterBreakExcluded = Syntax.Is(Id, Role::NoDelimiterBreak);
			const bool IsInterpolatedLiteral = Syntax.Is(Id, Role::InterpolatedLiteral);
			// 不可分な括弧の構文か
			const bool IsUnsplittableParen =
			Syntax.Is(Id, Role::UnbrokenParenSyntax) || Syntax.Is(Id, Role::UnbrokenImport) || Syntax.Is(Id, Role::UnbrokenBaseRef);
			const bool IsBreakColon = Syntax.Is(Id, Role::BreakColonHost) ||
			Syntax.Is(Id, Role::NormColon) && Syntax.IsTokenRole(Children.front(), Role::OpeningParenToken) &&
			Syntax.IsTokenRole(Children.back(), Role::ClosingParenToken);
			// 仮引数の囲みの無い定義の仮引数は，コロンの後の改行で既定値が本体の文へ変わる（行分割仕様 1.3）
			const NodeId Params = Syntax.GetParentOf(Id);
			const bool IsBareDefinitionParam =
			Syntax.Is(Params, Role::MethodParams) && !Syntax.IsTokenRole(Syntax.GetChild(Params, 0), Role::OpeningParenToken);
			const bool IsAdjacencySensitiveInfix = Syntax.Is(Id, Role::AdjacencySensitiveInfix);
			const bool IsInitHeader = Syntax.Is(Id, Role::InitHeader), IsInfix = Syntax.Is(Id, Role::InfixOperator);
			bool HasSeenNamed = Syntax.Is(Id, Role::NavigationSuffix) || Syntax.Is(Id, Role::TypeAnnotation); // 接尾部の受手と型注釈の対象の名前は外側のノードに在る
			for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
				NodeId Token = Children[Idx];
				// 後置連鎖の先頭の折返も，同じ子の訪問で収集する
				if(Idx && Syntax.IsNamed(Token)) if(const NodeId Leading = State.Contexts[Token].FirstPathLeaf; !Syntax.IsNamed(Leading)) {
					const KindDef *const Def = GetBreakTokenOf(State, Leading);
					// 先頭のスコープから始まる名前の外側を，受手に続く参照として折らない
					if(SplitSide(Syntax, Leading, Def, IsRole(Def, Role::ScopeQualifierToken)) == BreakSide::Head) Result[Idx] = 1;
				}
				const bool IsOperator = IsInfix && Syntax.HasField(Token, ChildRole::Operator) ||
				Syntax.Is(Id, Role::FunctionBody) && Syntax.IsTokenRole(Token, Role::AssignmentToken);
				if(Syntax.IsNamed(Token) && !Syntax.GetNode(Token).Facts.GetExtra().DelimiterDef) {
					HasSeenNamed = true;
					// 演算子の子の役割を優先し，初期化文を終える `;` も見出のグループの区切として扱う
					if(!IsOperator) {
						const NodeId Last = IsInitHeader ? State.Contexts[Token].LastPathLeaf : Token;
						if(Last == Token || !Syntax.IsTokenRole(Last, Role::StmtTerminatorToken)) continue;
						Token = Last;
					}
				}
				const std::string_view Text = Syntax.GetNode(Token).Lexeme;
				const KindDef *const Def = GetBreakTokenOf(State, Token);
				const unsigned char Single = Text.size() == 1 ? Text.front() : '\0';
				// 仮引数の囲みの `|` は括弧対と同じく，閉じだけを其の前で折る
				if(Syntax.Is(Id, Role::PipeParamList) && IsRole(Def, Role::PipeToken)) {
					if(Idx > 1 && Idx + 1 == Children.size()) Result[Idx] = 1;
					continue;
				}
				// 型注釈・接頭辞等の不可分の位置と，TS の比較式を型引数へ誤読させる `>` の後の折返の除外
				// 継承・ラベル・節見出・本体の開始等の `:` は演算子でも要素の区切でもない為に除外
				// Python の型注釈の `:` の後は，アノテーション全体を継続括弧で包む位置の合図として残す
				if(
					const NodeId Prev = Idx ? Children[Idx - 1] : NoNode;
					Syntax.Is(Id, Role::ContinuationHeader) && (
						IsRole(Def, Role::ColonToken) && (Syntax.Is(Id, Role::Assignment) || Syntax.Is(Id, Role::AnnotatedDefaultParam)) ||
						IsRole(Def, Role::IterationKeyword) && Syntax.Is(Id, Role::CountedLoop)
					) || (IsRole(Def, Role::UnaryPrefixToken) || IsRole(Def, Role::AmpersandToken) || IsRole(Def, Role::AsteriskToken)) &&
					Idx + 1 == Children.size() || (IsOptionalTypeMember || IsOptionalCall) && IsRole(Def, Role::QuestionToken) ||
					Syntax.Is(Id, Role::UnbrokenOptionalType) ||
					IsAdjacencySensitiveInfix && IsAdjacencyBoundOperator(Syntax, Id, Token, Text.empty() ? '\0' : Text.front()) ||
					IsRole(Def, Role::AssignmentToken) && (Syntax.Is(Id, Role::EqualsTight) || Syntax.Is(Id, Role::TightHeaderEquals)) ||
					Syntax.Is(Id, Role::CaptureList) &&
					(IsRole(Def, Role::AmpersandToken) || IsRole(Def, Role::AssignmentToken) || IsRole(Def, Role::AsteriskToken)) ||
					IsRole(Def, Role::ClosingParenToken) && Prev != NoNode && Syntax.Is(Prev, Role::TightAnonymousForward) &&
					!State.Contexts[Prev].NamedCount ||
					IsRole(Def, Role::GreaterThanToken) && Syntax.Is(Id, Role::GenericLookalikeOperator) && Prev != NoNode &&
					Syntax.IsTokenRole(Syntax.GetFieldChild(Prev, ChildRole::Operator), Role::LessThanToken) || IsRole(Def, Role::ColonToken) &&
					(IsBareDefinitionParam || !IsBreakColon && !Syntax.Is(Syntax.GetNextSibling(Token), Role::TypeSyntax))
				) continue;
				// 数値の小数点と空の括弧の内側と不可分な括弧の除外
				// リテラル直下の補間を開く `{` は後続の `$` へ密着させ，式の内部と閉じの前は別に評価する
				if(
					const unsigned char Closer = IsOpenBracketChar(Single) ? MatchingBracketChar(Single) : '\0',
					Opener = IsCloseBracketChar(Single) ? MatchingBracketChar(Single) : '\0';
					IsRole(Def, Role::DotToken) && std::isdigit(GetAdjacentChar(State, Token, true)) &&
					std::isdigit(GetAdjacentChar(State, Token, false)) || Closer && GetAdjacentChar(State, Token, false) == Closer ||
					Opener && GetAdjacentChar(State, Token, true) == Opener || IsInterpolatedLiteral && IsRole(Def, Role::OpeningBraceToken) ||
					IsDelimiterBreakExcluded && (
						IsRole(Def, Role::OpeningBracketToken) || IsRole(Def, Role::ClosingSquareToken) || IsRole(Def, Role::OpeningParenToken) ||
						IsRole(Def, Role::ClosingParenToken)
					) || IsUnsplittableParen
				) continue;
				// トークンの折返の側に応じた候補の記録
				if(
					const BreakSide Side = IsOperator ? BreakSide::Tail : SplitSide(Syntax, Token, Def, !HasSeenNamed);
					Side == BreakSide::Tail
				) Result[Idx + 1] = 1;
				else if(Side == BreakSide::Head) Result[Idx] = 1;
			}
		}
		// JSX の開タグ・自己閉タグの，タグ名の後の属性と閉トークンの前の候補の記録
		if(Syntax.Is(Id, Role::ExprTag) && !HasErrorChild) {
			bool IsTagNamePassed = false, HasAttribute = false;
			for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
				const NodeId Child = Children[Idx];
				if(!IsTagNamePassed) {
					IsTagNamePassed = Syntax.IsNamed(Child);
					continue;
				}
				// 型引数はタグ名の続きで属性でない
				if(Syntax.Is(Child, Role::GenericArgs)) continue;
				const bool IsNamed = Syntax.IsNamed(Child);
				HasAttribute = HasAttribute || IsNamed;
				if(
					IsNamed ||
					HasAttribute && (Syntax.IsTokenRole(Child, Role::GreaterThanToken) || Syntax.IsTokenRole(Child, Role::SelfClosingTagToken))
				) Result[Idx] = 1;
			}
		}
		// 意味を保つ為に密着する境界は，文法が与えた条件で候補から除く
		for(const SemanticBoundary &Boundary : Syntax.GetNode(Id).Facts.GetExtra().Boundaries) {
			if(Boundary.Kind == BoundaryKind::NoBreak && Boundary.Before < Result.size()) Result[Boundary.Before] = 0;
		}
		// 括弧の外の改行が文を終える文法の，行の続かない境界の除外（ノードの中の括弧の深さは子を１度走査して積み上げ，外側の判定はノード毎に１度だけ求める）
		if(Syntax.GetRules().CanLineContinueOnlyInBrackets) {
			int Depth = 0; // 部分木が閉括弧から始まる場合は一時的に負に為る深さ
			for(uint32_t Idx = 0; Idx < Result.size(); ++Idx) {
				if(Idx) Depth += Syntax.GetBracketLeadDelta(Children[Idx - 1]);
				if(!Result[Idx] || Depth > 0) continue;
				if(!State.Contexts[Id].IsLineJoined) Result[Idx] = 0;
			}
		}
		// 括弧の対の開きの後と閉じの前は同じグループの境界の為，一方だけが候補なら何方も候補にしない（`catch(...)` の `...` の後，行分割仕様 1.2）
		if(
			(
				(
					Syntax.IsTokenRole(Children.front(), Role::OpeningParenToken) || Syntax.IsTokenRole(Children.front(), Role::OpeningBracketToken)
				) && (
					Syntax.IsTokenRole(Children.back(), Role::ClosingParenToken) || Syntax.IsTokenRole(Children.back(), Role::ClosingSquareToken)
				) || IsAngleBracketList && Syntax.IsTokenRole(Children.front(), Role::LessThanToken) &&
				Syntax.IsTokenRole(Children.back(), Role::GreaterThanToken)
			) && Result[1] != Result[Children.size() - 1]
		) Result[1] = Result[Children.size() - 1] = 0;
		// 本文を控えたヒアドキュメントの開始より後の同じ行の境界の除外（行分割仕様 1.3，候補でない境界は括弧の対の一方の候補を除かない為，対の判定の後に除く）
		for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) if(IsOnOpenLine(State, Children[Idx])) Result[Idx] = 0;
		// 候補の並びの返戻
		return Result;
	}

	/**
	 * 並びの要素の子のグループの範囲の判定関数（行分割仕様 1.1）
	 * 仮引数・実引数・要素の並びと，仮引数を直下へ並べる定義（Swift の関数・添字の定義）で，開き又は区切の後から次の区切又は閉じの前迄の複数の子が内側に候補を持てば，其の要素を並びと別のグループにする
	 * 要素の子の数 E に対し O(E)
	 * @param State 構築中の状態
	 * @param Id 並び又は定義のノード
	 * @param Candidates 子の番号毎の其の子の前の境界が候補か
	 * @param Idx 要素の最初の子の番号
	 * @return 要素の最後の子の番号（子のグループにしない場合は 0）
	 * @throws std::out_of_range ノードがノード表に無い場合
	 */
	uint32_t Canonicalizer::ElementGroupEnd(
		const Builder &State,
		const NodeId Id,
		const std::pmr::vector<uint8_t> &Candidates,
		const uint32_t Idx
	) {
		// 要素の区切（カンマ・セミコロンで終わる子）と並びの閉じの判定
		const SyntaxModel &Syntax = State.Syntax;
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
		const auto IsDelimiter = [&Syntax, &State](const NodeId Child) -> bool {
			// 要素・見出の区切で終わる子かの返戻（行分割仕様 1.2）
			const LexicalEdge &Edge = State.Contexts[Child].LastEdge;
			return Syntax.IsEdgeCharRole(Edge, Role::CommaTail) || Syntax.IsEdgeCharRole(Edge, Role::StmtTerminatorTail);
		};
		const auto IsOpener = [&Syntax, &State, &Children](const NodeId Child) -> bool {
			// 並びの中で深さの範囲を開くトークンかの返戻
			return !Syntax.IsNamed(Child) && State.Contexts[Child].GetExtra().ScopeCloser < Children.size();
		};
		// 候補の無い並び，仮引数・実引数・要素の並びでなく仮引数で始まる要素でもない範囲と，開き又は区切の直後でない子の返戻
		if(
			Candidates.empty() || Idx >= Children.size() ||
			!Syntax.Is(Id, Role::ParamContainer) && !Syntax.Is(Id, Role::DelimitedList) && !Syntax.Is(Children[Idx], Role::Param) || !Idx ||
			IsDelimiter(Children[Idx]) || !IsOpener(Children[Idx - 1]) && !IsDelimiter(Children[Idx - 1])
		) return 0;
		// 次の区切又は閉じ迄の子の走査
		bool HasInner = false;
		uint32_t End = Idx;
		while(true) {
			// 内側で深さの範囲を開く子を持つ範囲は並びの要素と確定出来ない為の返戻
			if(IsOpener(Children[End])) return 0;
			if(IsDelimiter(Children[End]) || End + 1 == Children.size()) break;
			if(
				const NodeId Next = Children[End + 1];
				!Syntax.IsNamed(Next) && (IsDelimiter(Next) || Syntax.IsTokenRole(Next, Role::ClosingBracketLead))
			) break;
			HasInner = HasInner || Candidates[End + 1];
			++End;
		}
		// 区切又は閉じで終わらない範囲の返戻
		if(End + 1 == Children.size()) return 0;
		// 内側に候補を持つ要素の最後の子（無ければ 0）の返戻
		return HasInner ? End : 0;
	}

	/**
	 * 並びの要素の子のグループの開始関数（行分割仕様 1.1）
	 * 要素の最初の子の前の境界を並びの組立へ置いた後に呼び，子のグループにする要素なら以降の子を別の組立へ置く
	 * 要素の子の数 E に対し O(E)
	 * @param State 構築中の状態
	 * @param Id 並び又は定義のノード
	 * @param Candidates 子の番号毎の其の子の前の境界が候補か
	 * @param Idx 次に置く子の番号
	 * @param ListOutput 要素を組み立てる間の並びの組立の控え（要素の外では無）
	 * @param ElementEnd 子のグループにする要素の最後の子の格納先
	 * @param Output 組立中の出力（子のグループにする要素なら要素の組立に替わる）
	 * @throws std::bad_alloc 組立の作業列のメモリーを確保出来ない場合
	 * @throws std::out_of_range ノードがノード表に無い場合
	 */
	void Canonicalizer::EnterElementGroup(
		Builder &State,
		const NodeId Id,
		const std::pmr::vector<uint8_t> &Candidates,
		const uint32_t Idx,
		std::optional<Emitter> &ListOutput,
		uint32_t &ElementEnd,
		Emitter &Output
	) {
		// 要素の中の子の場合の終了
		if(ListOutput) return;
		// 子のグループにする要素の最初の子なら，並びの組立を控えて要素の組立へ替える
		if(const uint32_t End = ElementGroupEnd(State, Id, Candidates, Idx)) {
			ListOutput.emplace(std::move(Output));
			Output = Emitter(State);
			ElementEnd = End;
		}
		// 終了
		return;
	}

	/**
	 * 並びの要素の子のグループの終了関数（行分割仕様 1.1）
	 * 要素の最後の子より後の子を置く前に呼び，要素の組立を子のグループとして並びの組立へ戻す
	 * O(1)
	 * @param State 構築中の状態
	 * @param Idx 次に置く子の番号
	 * @param ListOutput 要素を組み立てる間の並びの組立の控え（要素の外では無）
	 * @param ElementEnd 子のグループにする要素の最後の子
	 * @param Output 組立中の出力（要素の組立なら並びの組立に戻る）
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 中間表現の要素のメモリーを確保出来ない場合
	 * @throws std::length_error 中間表現の要素の数が保持領域の最大長を超える場合
	 * @throws std::out_of_range グループ又は共有範囲が参照先の表に無い場合
	 */
	void Canonicalizer::LeaveElementGroup(
		Builder &State,
		const uint32_t Idx,
		std::optional<Emitter> &ListOutput,
		const uint32_t ElementEnd,
		Emitter &Output
	) {
		// 要素の外の子と要素の中の子の場合の終了
		if(!ListOutput || Idx <= ElementEnd) return;
		Built Group = Output.Finish(NoNode, State.NextGroup++);
		Output = std::move(*ListOutput);
		ListOutput.reset();
		Output.Append(std::move(Group));
		// 終了
		return;
	}

	/**
	 * 平坦形の組立関数（トークン間空白仕様）
	 * 子をトークン間の空白の規則で繋ぎ，選択可能な境界をノードのグループへ所属させる
	 * 部分木のノード数 V に対し O(V)
	 * @param State 構築中の状態
	 * @param Id ノード
	 * @return 組立済の平坦形
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 処理の中断を要求済の場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::BuildFlat(Builder &State, const NodeId Id) {
		// 平坦な子の組立に使う作業枠の準備
		// 通常の平坦な子は同じ作業列で組み立て，別の工程を待つ場合だけ中断する
		struct FlatFrame {
			Emitter Output; // 此のノードの組立
			std::pmr::vector<uint8_t> Candidates; // 子の間の改行候補
			std::pmr::vector<uint32_t> OpenScopes; // 閉じる子の位置（完了したフレームの領域を再使用する）
			NodeId Id; // 対象のノード
			const SyntaxNode *Node; // 同じノードを子の返戻毎に照会し直さない為の参照
			NodeId Child = NoNode; // 組立の完了を待つ子
			bool IsNamedChild = false; // 待つ子が名前付か
			uint32_t Next = 0; // 次に組み立てる子
			size_t BoundaryCursor = 0; // 前進して読む意味境界の位置
			NodeId LastChild = NoNode; // 直前に出した子
			uint32_t ClosingDependency = NoGroup; // 密着する開きに続く閉じが依存する内側の閉じのグループ
			bool HasFixedOpening = false; // 開きの直後を改行出来ない境界を持つか
			bool IsSingle = false; // アンカーだけで包む唯一の子か
			bool IsDelimitedMembers = false; // メンバーを区切るか
			bool IsDelimitedStmts = false; // 文を区切るか
			bool IsDoLoop = false; // 後続の条件を持つループか
			bool IsEmptyCondBody = false; // 空の条件本体か
			bool HasDirectControlBrace = false; // 見出と波括弧を直接持つか
			bool IsSealed = false; // 改行候補を禁じるか
			bool IsContinuation = false; // 継続括弧を選ぶか
			bool IsContinuedList = false; // 並びと継続括弧のグループを共有するか
			std::optional<Emitter> ListOutput = std::nullopt; // 要素を子のグループで組み立てる間の並びの組立
			uint32_t ElementEnd = 0; // 子のグループで組み立てる要素の最後の子
		};
		const SyntaxModel &Syntax = State.Syntax;
		// 作業列も解放済の領域を再使用し，通常のノード毎にフレームを確保しない
		std::pmr::vector<FlatFrame> Frames(&State.BoundaryMemory);
		NodeId NextNode = Id;
		std::optional<Built> Completed;
		while(true) {
			if(NextNode != NoNode) {
				const NodeId Current = std::exchange(NextNode, NoNode);
				const SyntaxNode &Node = Syntax.GetNode(Current);
				// 構造化済の物（制御本体の波括弧のラッパーを含む）は其の組立を使い，其れ以外の条件のブロックは子・唯一の子の何方として辿り着いても，ディレクティブの行と本体を行毎に置く
				if(!State.NoBreakDepth && State.Contexts[Current].GetExtra().Structured) Completed = ReleaseStructured(State, Current);
				else if(Syntax.Is(Current, Role::PreprocBranch)) Completed = co_await BuildPreprocBlock(State, Current);
				else if(Node.Children.empty() && (!State.Contexts[Current].ShouldWrap || State.NoBreakDepth)) {
					Completed = BuildLeaf(State, Current);
				} else if(IsRole(Node.Kind.Def, Role::MarkupContainer)) Completed = co_await BuildMarkup(State, Current); // 要素は表示境界で組み立てる（整形仕様 5.6，トークン間空白仕様 3.2）
				else {
					const bool IsUnbroken = IsUnbreakable(State, Current), UsesKeyword = State.NoBreakDepth && !IsUnbroken;
					if(UsesKeyword && IsRole(Node.Kind.Def, Role::KeywordSection) && !IsRole(Node.Kind.Def, Role::StmtSeq)) {
						Completed = co_await BuildKeywordSection(State, Current, false, false);
					} else if(
						UsesKeyword && IsRole(Node.Kind.Def, Role::KeywordBlock) &&
						!(IsRole(Node.Kind.Def, Role::TailValFunction) && !State.Contexts[Current].HasKeywordClose)
					) Completed = co_await BuildKeywordBlock(State, Current);
					else {
						Frames.push_back(
							{
								Emitter(State),
								std::pmr::vector<uint8_t>(&State.BoundaryMemory),
								std::pmr::vector<uint32_t>(&State.BoundaryMemory),
								Current,
								&Node
							}
						);
						FlatFrame &Frame = Frames.back();
						Frame.IsSealed = IsUnbroken;
						// 頭尾に保つ原文の間隙（文法のトークンに無いテキスト）を持つ物は，唯一の子だけで包まず其の間隙も出す（整形仕様 5.3）
						Frame.IsSingle = Node.Children.size() == 1 && !IsRole(Node.Kind.Def, Role::ContinuationExpr) &&
						!IsRole(Node.Kind.Def, Role::DeferredLiteralBody) && !Frame.IsSealed && !GetPreservedAt(Syntax, Current, 0) &&
						!GetPreservedAt(Syntax, Current, 1);
						if(Frame.IsSingle) {
							NextNode = Node.Children.front();
							continue;
						}
						// 行区切を補う要素の並びの分類
						Frame.IsDelimitedMembers = Node.Facts.TokenSpacing == TokenSpacingMode::None && State.Contexts[Current].IsMemberSequence &&
						IsRole(Node.Kind.Def, Role::DelimitedMemberSeq);
						Frame.IsDelimitedStmts = Node.Facts.TokenSpacing == TokenSpacingMode::None && IsRole(Node.Kind.Def, Role::DelimitedStmtSeq);
						Frame.IsDoLoop = Node.Facts.TokenSpacing == TokenSpacingMode::None && IsRole(Node.Kind.Def, Role::DoLoop);
						Frame.IsEmptyCondBody = Node.Facts.TokenSpacing == TokenSpacingMode::None && IsRole(Node.Kind.Def, Role::EmptyCondBody);
						// 子を組み立てても変わらない親の役割は，境界毎に照会せず１度だけ取得する
						Frame.HasDirectControlBrace =
						Node.Facts.TokenSpacing == TokenSpacingMode::None && IsRole(Node.Kind.Def, Role::DirectControlBraceLayout);
						// 封止の必要なコード領域だけで候補を止め，補間を囲むリテラルの本文は保存境界で保つ
						Frame.IsContinuation = !State.NoBreakDepth && State.Contexts[Current].ShouldWrap;
						if(Frame.IsSealed) ++State.NoBreakDepth;
						Frame.Candidates = BreakBoundaries(State, Current);
						for(const SemanticBoundary &Boundary : Node.Facts.GetExtra().Boundaries) {
							if(
								Boundary.Kind == BoundaryKind::NoBreak && Boundary.Before && Boundary.Before < Node.Children.size() &&
								Syntax.IsTokenRole(Node.Children[Boundary.Before - 1], Role::OpeningBracketLead)
							) Frame.HasFixedOpening = true;
						}
						if(Node.Children.empty()) Frame.Output.Append(BuildLeaf(State, Current));
						Frame.IsContinuedList = Frame.IsContinuation && IsRole(Node.Kind.Def, Role::BareTuple);
						// 展開時の継続括弧を共有するグループの準備
						if(Frame.IsContinuedList) {
							Frame.Output.IfBroken({ GeneratedPart(Syntax, GeneratedToken::CallOpen) });
							Frame.Output.OpenScope();
							Frame.Output.Soft("");
						}
						// 頭に保つ原文の間隙（文法のトークンに無いテキスト，整形仕様 5.6）
						if(const SemanticBoundary *const Head = GetPreservedAt(Syntax, Current, 0)) Frame.Output.Gap(*Head);
					}
				}
			}
			// 根の結果を受け取った場合の返戻
			if(Frames.empty()) co_return std::move(*Completed);
			FlatFrame &Frame = Frames.back();
			const NodeId Owner = Frame.Id;
			const SyntaxNode &Node = *Frame.Node;
			Emitter &Output = Frame.Output;
			if(Frame.IsSingle) {
				Output.Append(std::move(*Completed));
				Completed = Output.Finish(Owner, NoGroup);
				Frames.pop_back();
				continue;
			}
			const bool IsDelimitedMembers = Frame.IsDelimitedMembers, IsDelimitedStmts = Frame.IsDelimitedStmts, IsDoLoop = Frame.IsDoLoop;
			const bool IsEmptyCondBody = Frame.IsEmptyCondBody, HasDirectControlBrace = Frame.HasDirectControlBrace;
			const bool IsSealed = Frame.IsSealed, IsContinuation = Frame.IsContinuation, IsContinuedList = Frame.IsContinuedList;
			const std::pmr::vector<uint8_t> &Candidates = Frame.Candidates;
			std::pmr::vector<uint32_t> &OpenScopes = Frame.OpenScopes;
			NodeId &LastChild = Frame.LastChild;
			// 要素の最後の子より後で，要素のグループを並びの組立へ戻す
			LeaveElementGroup(State, Frame.Next, Frame.ListOutput, Frame.ElementEnd, Output);
			if(Frame.Next == Node.Children.size()) {
				// 尾に保つ原文の間隙
				if(const SemanticBoundary *const Tail = GetPreservedAt(Syntax, Owner, static_cast<uint32_t>(Node.Children.size()))) {
					Output.Gap(*Tail);
				}
				if(IsSealed) --State.NoBreakDepth;
				// Kotlin の空の `for` の本体は文法が区切をノードの外へ置く為，後続の文を本体にしない様に補う
				if(
					Node.Facts.TokenSpacing == TokenSpacingMode::None && IsRole(Node.Kind.Def, Role::EmptyLoopBody) &&
					Syntax.GetFirstNamedChildWithRole(Owner, Role::BodyWrapper) == NoNode
				) Output.AppendGenerated(Syntax, GeneratedToken::StmtTerminator);
				if(IsContinuedList) {
					Output.CloseScope();
					Output.Soft("");
					Output.IfBroken({ GeneratedPart(Syntax, GeneratedToken::CallClose) });
					// 継続括弧と要素の改行を同じグループへ束ねた並びの返戻
					Completed = Output.Finish(Owner, State.NextGroup++, Owner, FormOperation::Continuation, {});
					Frames.pop_back();
					continue;
				}
				if(IsContinuation) {
					Built Content = Output.Finish(NoNode, State.NextGroup++);
					Emitter WrappedOutput(State);
					WrappedOutput.IfBroken({ GeneratedPart(Syntax, GeneratedToken::CallOpen) });
					WrappedOutput.OpenScope();
					WrappedOutput.Soft("");
					WrappedOutput.Append(std::move(Content));
					WrappedOutput.CloseScope();
					WrappedOutput.Soft("");
					WrappedOutput.IfBroken({ GeneratedPart(Syntax, GeneratedToken::CallClose) });
					// 選択可能なラッパーを持つ式の返戻
					Completed = WrappedOutput.Finish(Owner, State.NextGroup++, Owner, FormOperation::Continuation, {});
					Frames.pop_back();
					continue;
				}
				// ラッパーを補わない平坦形と後送の終端の条件の構築
				const uint32_t Group = State.NextGroup++;
				Built Result = Output.Finish(Owner, Group);
				if(Result.Group == Group) {
					if(Frame.ClosingDependency != NoGroup) State.IR.SetExpansionDependency(Group, Frame.ClosingDependency);
					if(Syntax.GetParentOf(Result.Tail.Node) == Owner && IsEdgeBracket(Syntax, Result.Tail, false)) {
						EditContext(State, Owner).ClosingGroup = Group;
					}
				}
				Result.Tail.ShouldBreakAfter = Result.Tail.ShouldBreakAfter || IsRole(Node.Kind.Def, Role::DeferredLiteralBody);
				// 後送の終端の条件を持つ平坦形の返戻
				Completed = std::move(Result);
				Frames.pop_back();
				continue;
			}
			const uint32_t Idx = Frame.Next;
			const NodeId Child = Completed ? Frame.Child : Node.Children[Idx];
			const bool IsNamed = Completed ? Frame.IsNamedChild : Syntax.IsNamed(Child);
			Built Subtree;
			if(Completed) {
				Subtree = std::move(*Completed);
				Completed.reset();
			} else {
				Frame.Child = Child;
				Frame.IsNamedChild = IsNamed;
				// 括弧の対の閉じの直前の区切を含めた深さの範囲の終了
				if(!OpenScopes.empty() && OpenScopes.back() == Idx) {
					OpenScopes.pop_back();
					Output.CloseScope();
				}
				if(!IsNamed && Syntax.GetNode(Child).Lexeme.empty()) {
					++Frame.Next;
					continue;
				}
				// 本体の前の見出は独自のグループとし，本体の未評価境界を保って先に測る
				if(
					const bool IsDirectBodyOpen = HasDirectControlBrace && Syntax.IsTokenRole(Child, Role::OpeningBraceToken) && OpenScopes.empty();
					IsNamed && State.Contexts[Child].IsOptionalBody || IsDirectBodyOpen
				) {
					Built Header = Output.Finish(NoNode, State.NextGroup++);
					Output = Emitter(State);
					Output.Append(std::move(Header));
				}
				if(!IsNamed) Subtree = BuildLeaf(State, Child);
				else if(!Syntax.Is(Child, Role::PreprocBranch) && !State.NoBreakDepth && State.Contexts[Child].GetExtra().Structured) {
					Subtree = ReleaseStructured(State, Child);
				} else if(Syntax.GetNode(Child).Children.empty() && (!State.Contexts[Child].ShouldWrap || State.NoBreakDepth)) {
					Subtree = BuildLeaf(State, Child);
				} else {
					NextNode = Child;
					continue;
				}
			}
			if(Subtree.Head.Item == NoItem) {
				++Frame.Next;
				continue;
			}
			// 行幅で波括弧を付ける単一の文の制御本体のグループ（前の子との境界は，付け得る開波括弧を先頭に持つグループで決める，整形仕様 7.1）
			if(IsNamed && State.Contexts[Child].IsOptionalBody) Subtree = BuildBraceGroup(State, Owner, Child, std::move(Subtree));
			// 開きを密着させるコンテナーも，内側の独立した閉じに続く閉じを同行へ戻さない
			if(
				Frame.HasFixedOpening && LastChild != NoNode && Syntax.IsTokenRole(Child, Role::ClosingBracketLead) &&
				IsEdgeBracket(Syntax, Output.GetLast(), false)
			) {
				const NodeId ClosingOwner = Syntax.GetParentOf(Output.GetLast().Node);
				if(ClosingOwner != NoNode && ClosingOwner != Owner) {
					Frame.ClosingDependency = State.Contexts[ClosingOwner].GetExtra().ClosingGroup;
				}
			}
			// 波括弧を付けない制御本体は，見出との境界から本体の終わり迄を１段深くする（整形仕様 7.3）
			const bool IsBareBody = IsNamed && State.Contexts[Child].IsBareBody;
			if(IsBareBody) Output.OpenScope();
			if(LastChild != NoNode) {
				const std::span<const SemanticBoundary> Boundaries = Node.Facts.GetExtra().Boundaries.GetView();
				while(Frame.BoundaryCursor < Boundaries.size() && Boundaries[Frame.BoundaryCursor].Before < Idx) ++Frame.BoundaryCursor;
				const SemanticBoundary *const Recorded =
				Frame.BoundaryCursor < Boundaries.size() && Boundaries[Frame.BoundaryCursor].Before == Idx ?
				&Boundaries[Frame.BoundaryCursor] :
				nullptr;
				// 候補の境界か（読み飛ばしたトークンを挟む時は其の間の何れかの境界）
				bool IsCandidate = false;
				for(uint32_t Boundary = Syntax.GetNode(LastChild).Idx + 1; !Candidates.empty() && Boundary <= Idx; ++Boundary) {
					IsCandidate = IsCandidate || Candidates[Boundary];
				}
				// 波括弧を選べる本体の後の節と，後続節へ接続する本体の境界の後の子は，本体の組立が置場を決める
				const bool HasBodyClauseBoundary = (
					IsNamed && Syntax.Is(Child, Role::ElseLikeClause) && !IsRole(Node.Kind.Def, Role::GuardStmt) ||
					Syntax.Is(Child, Role::ElseKeyword) && IsRole(Node.Kind.Def, Role::If) ||
					IsDoLoop && HasSingleTokenRole(State, Child, Role::KeywordWhile)
				) && State.Contexts[LastChild].IsOptionalBody || Output.IsAtClauseBoundary();
				// エラー領域に接する境界等の原文の間隙と，Ruby の文と Go のメンバーの間の改行を代替する文区切（手前が右の被演算子を欠いた範囲なら区切を入れると値が変わる）
				// 埋込コードの境界の前後は其の境界が文を区切る為，文区切を足さない（整形仕様 6.2）
				if(Recorded && Recorded->Kind == BoundaryKind::Preserved) AppendPreservedGap(State, LastChild, *Recorded, Output);
				else if(Recorded && (Recorded->Kind == BoundaryKind::TokenGlued || Recorded->Kind == BoundaryKind::TokenSpaced)) {
					if(IsCandidate) Output.Soft(Recorded->Kind == BoundaryKind::TokenSpaced ? " " : "");
					else if(Recorded->Kind == BoundaryKind::TokenSpaced) Output.Space();
				} else if(
					(IsDelimitedStmts || IsDelimitedMembers) && IsNamed && Syntax.IsNamed(LastChild) && !Syntax.Is(LastChild, Role::CodeBoundary) &&
					!Syntax.Is(Child, Role::CodeBoundary)
				) {
					if(!HasTrailingOpenRange(State, LastChild)) {
						if(IsDelimitedMembers) {
							Output.IfBroken({ GeneratedPart(Syntax, GeneratedToken::StmtTerminator) }, true);
							Output.Soft(" ");
						} else {
							Output.AppendGenerated(Syntax, GeneratedToken::StmtTerminator);
							Output.Space();
						}
					}
				} else if(
					IsDelimitedMembers && Syntax.IsNamed(LastChild) && Syntax.Is(LastChild, Role::ClassMember) &&
					Syntax.IsTokenRole(Child, Role::ClosingBraceToken)
				) {
					// 同行の閉波括弧の前にも区切を要するメンバーの終端
					Output.IfBroken({ GeneratedPart(Syntax, GeneratedToken::StmtTerminator) }, true);
					Output.Soft(" ");
				} else if(IsRequiredLineBoundary(Output.GetLast(), Subtree.Head)) {
					// 行を占めるディレクティブ又はヒアドキュメントの終端を端に持つ組立との境界は改行し，其処の候補もグループの測定区間へ残す（行分割仕様 2.3）
					if(IsCandidate) Output.Soft("");
					Output.Break();
				} else if(
					// 閉じの後でない節（`else` 等）の前の改行
					Node.Facts.TokenSpacing == TokenSpacingMode::None && !State.NoBreakDepth && IsNamed && Syntax.Is(Child, Role::ElseLikeClause) &&
					!IsRole(Node.Kind.Def, Role::GuardStmt) && !IsBlockClose(Syntax, Output.GetLast()) && !HasBodyClauseBoundary
				) Output.Break();
				else if(!HasBodyClauseBoundary) {
					if(const bool HasGap = ShouldInsertSpace(State, Owner, LastChild, Child, Recorded); HasGap && !IsCandidate) Output.Space();
					else if(
						IsCandidate && (
							HasGap || Node.Facts.TokenSpacing == TokenSpacingMode::Punctuation || !Syntax.GetRules().IsWhitespaceSemantic ||
							CanBreakTightBoundary(Syntax, Owner, Idx)
						)
					) {
						// Go の折り返した並びの閉じの前の末尾のカンマ（グループの展開時だけ出し，閉じの内側の空白の有無に依らない）
						if(
							Node.Facts.TokenSpacing == TokenSpacingMode::None && !IsNamed && Syntax.IsTokenRole(Child, Role::ClosingBracketLead) &&
							TrailingCommaForm(Syntax, Owner, LastChild, Child, true)
						) Output.IfBroken({ GeneratedPart(Syntax, GeneratedToken::ListSeparator) });
						Output.Soft(HasGap ? " " : "");
					}
				}
			// 密着する境界は，構文の役割で改行が合法と確定した括弧内だけを候補にする（行分割仕様 1.1）
			}
			// 本体の無い Ruby の条件の後は節の境を示す語が要る（`if a end` は構文エラー）
			if(!IsNamed && IsEmptyCondBody && HasSingleTokenRole(State, Child, Role::BlockCloseKeyword) && !HasBodyStmt(State, Owner)) {
				Output.AppendGenerated(Syntax, Word::CondThen);
				Output.Space();
			}
			// 並びの区切の間で複数の子から成る要素の内側の境界は，並びのグループでなく要素の子のグループへ所属させる（行分割仕様 1.1）
			EnterElementGroup(State, Owner, Candidates, Idx, Frame.ListOutput, Frame.ElementEnd, Output);
			if(IsNamed) {
				// 並びの中のプリプロセッサーディレクティブの条件のブロックの行分離
				AdjustErrorZoneScopes(Syntax, Child, Output);
				Output.Append(std::move(Subtree));
				if(IsBareBody) Output.CloseScope();
			} else Output.Append(std::move(Subtree));
			LastChild = Child;
			// 括弧の対の開きの後の深さの範囲
			if(State.Contexts[Child].GetExtra().ScopeCloser < Node.Children.size()) {
				Output.OpenScope();
				OpenScopes.push_back(State.Contexts[Child].GetExtra().ScopeCloser);
			}
			++Frame.Next;
		}
	}

	/**
	 * 内部を折らない平坦形の組立関数
	 * 行末が構文を終えるプリプロセッサーディレクティブと，ヒアドキュメントの本文を控えた開始行の続き（行分割仕様 1.3）は，１行の儘で選択可能な境界を作らない
	 * 部分木のノード数 N，テキスト長 B と補助照会費用 Q に対し O(N + B + Q)
	 * @param State 構築中の状態
	 * @param Id ノード
	 * @return 選択可能な境界を持たない平坦形
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 処理の中断を要求済の場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::BuildSealedFlat(Builder &State, const NodeId Id) {
		// 内部を折らない平坦形の組立
		++State.NoBreakDepth;
		Built Line = co_await BuildFlat(State, Id);
		--State.NoBreakDepth;
		// 内部を折らない平坦形の返戻
		co_return Line;
	}
} // namespace Core
