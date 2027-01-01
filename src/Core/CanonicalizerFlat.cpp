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
#include <optional>
#include <span>
#include <string>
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
		// 綴りがトークンと異なる区切に投影済の定義が有る場合の返戻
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
	 * 開き・要素の区切・演算子・コロン・アローはトークンの後，閉じ・メンバー参照はトークンの前で折る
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
		// 型又は値の並びの山括弧を，比較演算子と区別する
		if(
			(IsRole(Def, Role::LessThanToken) || IsRole(Def, Role::GreaterThanToken)) &&
			Syntax.IsAny(Syntax.GetParentOf(Id), {Role::AngleBracketHost, Role::AngleBracketList})
		) return IsRole(Def, Role::LessThanToken) ? BreakSide::Tail : BreakSide::Head;
		// 三項の演算子と区別する，条件付の参照の記号を始める `?` の返戻
		if(Syntax.Is(Id, Role::QuestionToken) && Syntax.Is(Syntax.GetParentOf(Id), Role::ConditionalAccessExpr)) return BreakSide::Head;
		// 直後の `:` と一体の演算子を成す `?` と，仮引数を密着させるラムダの開始の矢印の返戻（トークン間空白仕様 2.1 の `?:` と `->`）
		if(
			Syntax.Is(Id, Role::QuestionToken) && Syntax.IsTokenRole(Syntax.GetNextSibling(Id), Role::ColonToken) ||
			IsRole(Def, Role::RightArrowToken) && Syntax.Is(Syntax.GetParentOf(Id), Role::AttachedArrowLambda)
		) return BreakSide::None;
		// 行末へ置く語の演算子の返戻
		if(!IsFirst && Syntax.GetChildrenOf(Id).empty() && Syntax.Is(Id, Role::TrailingOperatorToken)) return BreakSide::Tail;
		// 行頭へ置く節の語，又は参照の構文の矢印の返戻
		if(
			Syntax.GetChildrenOf(Id).empty() && Syntax.Is(Id, Role::LeadingClauseToken) ||
			IsRole(Def, Role::MemberAccessArrow) && Syntax.Is(Syntax.GetParentOf(Id), Role::Member)
		) return BreakSide::Head;
		// 宣言の先頭の名前だけの行は，独立したマクロの項目とも読める為，其の名前に続くスコープは行末へ置く（整形仕様 5.4）
		if(!IsFirst && IsRole(Def, Role::ScopeQualifierToken)) {
			const auto IsMacroDecl = [&Syntax](const NodeId Node) -> bool {
				// マクロを前に置き得る宣言かの返戻
				return Syntax.IsAny(Node, {Role::FieldDef, Role::FunctionDef, Role::PotentialExprDecl});
			};
			const NodeId Name = Syntax.GetPrevSibling(Id);
			NodeId Outer = !Syntax.GetNode(Name).Idx && Syntax.GetChildrenOf(Name).empty() ? Syntax.GetParentOf(Id) : NoNode;
			while(Outer != NoNode && !IsMacroDecl(Outer)) Outer = Syntax.GetNode(Outer).Idx ? NoNode : Syntax.GetParentOf(Outer);
			// 宣言の先頭の名前に続くスコープの返戻
			if(Outer != NoNode) return BreakSide::Tail;
		}
		// 行頭へ置くトークンの返戻（行の先頭では折らないが，囲みの閉じは開きが必ず前に在り，中身に依らず開きと同じグループで折る）
		if(IsRole(Def, Role::LeadingBreakToken)) {
			return IsFirst && !IsRole(Def, Role::ClosingBracketLead) ? BreakSide::None : BreakSide::Head;
		}
		// 何処でも行末に置くトークンの返戻
		if(IsRole(Def, Role::TrailingBreakToken)) return BreakSide::Tail;
		// 演算子を行末に置く事の返戻
		return !IsFirst && IsRole(Def, Role::TrailingOperatorToken) ? BreakSide::Tail : BreakSide::None;
	}

	/**
	 * タグの閉じの最初のトークンかの判定関数
	 * JSX の自己閉タグの `/` と `>` は離して書ける為，`>` の前の `/` を閉じの最初とする
	 * O(1)
	 * @param Syntax 構文モデル
	 * @param Id タグの子
	 * @param Prev 前の子（無ければ `NoNode`）
	 * @return `>`, `/>` 又は其の `/` なら `true`
	 */
	bool Canonicalizer::IsTagCloserStart(const SyntaxModel &Syntax, const NodeId Id, const NodeId Prev) {
		// 閉じの最初のトークンかの返戻
		return Syntax.IsTokenRole(Id, Role::SelfClosingTagToken) || Syntax.IsTokenRole(Id, Role::SlashToken) ||
		Syntax.IsTokenRole(Id, Role::GreaterThanToken) && !Syntax.IsTokenRole(Prev, Role::SlashToken);
	}

	/**
	 * トークンの葉の組立関数
	 * 葉の要素を其の場で書いて区間に繋ぎ，端と改行の事実を確定する
	 * トークンのテキスト長 L，葉の深さ D，祖先の境界の数 B と，エスケープで終わる葉だけが行う次の境界の空白規則と親の子の照合の費用 S に対し O(L + D + log(B + 1) + S)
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
		// 要素を区切る空白の前のエスケープは，終える空白を綴りと共に書く（記号の規則だけで置く空白・改行は，エスケープを終える空白を兼ねる，整形仕様 2.1）
		const bool NeedsEscapeEnd = Syntax.GetRules().HasOpenEscape(Lexeme) && [&] -> bool {
			NodeId Last = Id;
			while(Last != NoNode && Syntax.GetNextSibling(Last) == NoNode) Last = Syntax.GetParentOf(Last);
			// 後のトークンの無い綴りの返戻
			if(Last == NoNode) return false;
			const NodeId Parent = Syntax.GetParentOf(Last), Next = Syntax.GetNextSibling(Last);
			const SemanticBoundary *const Recorded = Syntax.GetNode(Parent).Facts.GetBoundaryBefore(Syntax.GetNode(Next).Idx);
			const BoundaryKind Kind = Recorded ? Recorded->Kind : BoundaryKind::Spaced;
			// 原文の空白が読みを決める境界の前の返戻
			if(Kind == BoundaryKind::RequiredSpace || Kind == BoundaryKind::TokenSpaced) return true;
			// 原文の間隙を保つ境界と，空白を置かない境界の前の返戻
			if(Kind == BoundaryKind::Preserved || !ShouldInsertSpace(State, Parent, Last, Next, Recorded)) return false;
			const unsigned char Lead = State.Contexts[Next].FirstEdge.Char;
			// 本体の開きの前の返戻
			if(Lead == '{') return false;
			// 前の名前へ続く字で始まる綴りと，前の要素と並ぶ要素（`!` の指定を除く）の前の返戻
			if(Lead != '!' && (IsWordChar(Lead) || Lead == '-' || Lead == '\\' || Syntax.IsNamed(Next))) return true;
			const SemanticBoundary Glued(Syntax.GetNode(Next).Idx, BoundaryKind::Glued);
			// 前の空白の有無で読みが決まる記号の前の返戻（補間を含む並びでは，密着する記号も値の断片と読む，トークン間空白仕様 3.1）
			return Syntax.Is(Parent, Role::AdjacencySensitiveInfix) && IsAdjacencyBoundOperator(Syntax, Parent, Next, Lead) ||
			!ShouldInsertSpace(State, Parent, Last, Next, &Glued) || std::ranges::any_of(
				Syntax.GetChildrenOf(Parent),
				[&Syntax](const NodeId Child) -> bool {
					// 補間の子かの返戻
					return Syntax.Is(Child, Role::StrInterpolation);
				}
			);
		}();
		const std::string Escaped = NeedsEscapeEnd ? std::string(Lexeme) + ' ' : std::string();
		const std::string_view Written = NeedsEscapeEnd ? Escaped : Lexeme;
		// エラー領域のテキストは原文のバイトで，行毎の配置のインデントを受けない（整形仕様 5.4）
		const bool IsCollapsibleText = IsRole(Node.Kind.Def, Role::CollapsibleText) && !Node.Facts.IsInErrorZone;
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
					Part.Text = {Text.Begin + static_cast<uint32_t>(Start), static_cast<uint32_t>(End - Start)};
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
			const bool IsComment = IsRole(Node.Kind.Def, Role::CommentNode);
			const bool IsLiteral = IsRole(Node.Kind.Def, Role::StrLikeAll) || IsRole(Node.Kind.Def, Role::LiteralContent) ||
			IsRole(Node.Kind.Def, Role::LiteralInterior) && !IsComment;
			// 改行が値又は本文の内容で，行だけを分けて測定区間を分けない葉か（行分割仕様 2.2）
			const bool IsContentNewline = IsLiteral || !HasTextNewline || IsRole(Node.Kind.Def, Role::MarkupText);
			// 単独のトークンは本文を比べ直さず，生成時の範囲と改行の事実から端を確定する（空のトークンは書かず，空の地の文の境界はコメントの位置として書く，整形仕様 8.6）
			if(!Lexeme.empty() || IsRole(Node.Kind.Def, Role::CodeBoundary)) {
				FormatItem Leaf;
				if(IsComment || IsData || HasNewline || Lexeme.empty()) {
					Leaf = MakeVerbatim(IR, Written, Id, IsContentNewline, !IsMultilineCode);
					if(IsRole(Node.Kind.Def, Role::MarkupText)) {
						// 本文の前の間隙が空白保持要素の本文の物なら，本文も同じ要素に属す
						const SemanticBoundary *const Gap = Syntax.GetNode(Node.Parent).Facts.GetBoundaryBefore(Node.Idx);
						Leaf.Traits |= Gap && Gap->IsPreformatted ? IsPreformattedTrait : IsElementTextTrait;
					}
					// 子として並べるコメントの本文と記号は，行のコードの内容としない（行分割仕様 2.2）
					if(IsComment) Leaf.Traits &= static_cast<uint8_t>(~(HasHeadContentTrait | HasTailContentTrait));
				} else {
					Leaf.Text = IR.Keep(Written);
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
		const bool IsDocToken = IsRole(Node.Kind.Def, Role::DocToken); // 前後を必ず改行する，ドキュメントコメントのトークンか（整形仕様 5.6）
		Result.Head.ShouldBreakBefore = Node.Facts.DoesStartDirectiveLine || IsDocToken;
		Result.Tail.ShouldBreakAfter =
		IsRole(Node.Kind.Def, Role::DeferredLiteralBody) || Node.Facts.DoesEndWithLineComment || Node.Facts.DoesEndDirectiveLine ||
		IsDocToken;
		if(IsCollapsibleText) Result.HasBreak = IsMultiline;
		// トークンの葉の返戻
		return Result;
	}

	/**
	 * 選択可能な境界を作らない領域かの判定関数（整形仕様 5.4，5.6）
	 * エラー領域の中と領域に接する境界だけを保ち，領域の兄弟は通常の規則で折る
	 * O(1)
	 * @param State 構築中の状態（エラー領域を直接の子に持つ事実を共有する）
	 * @param Id ノード
	 * @return エラー領域・マクロのトークン列・観測されるテキスト・改行を許さない補間か，文を並べない親の中の保護領域の構文なら `true`
	 * @throws std::out_of_range 照会するノードがノード表に無い場合
	 */
	bool Canonicalizer::IsUnbreakable(const Builder &State, const NodeId Id) {
		// 選択可能な境界を作らない領域の判定
		const SyntaxModel &Syntax = State.Syntax;
		const NodeId Parent = Syntax.GetParentOf(Id);
		const SyntaxFacts &Facts = Syntax.GetNode(Id).Facts;
		// テキスト又は構文上の制約で改行出来ない領域か，子の間の原文の間隙を保つ保護領域の構文かの返戻
		return Syntax.Is(Id, Role::Error) || Syntax.Is(Id, Role::HardLineDirective) || Facts.DoesObserveText ||
		Facts.DoesRequireInlineCode ||
		Facts.IsInErrorZone && Parent != NoNode && State.Contexts[Parent].HasDirectError && Parent != Syntax.GetRoot() &&
		!Syntax.Is(Parent, Role::StmtHost) && !Syntax.Is(Parent, Role::DocHostSeq) && !State.Contexts[Parent].IsMemberSequence &&
		!Syntax.HasField(Id, ChildRole::Body) && !Syntax.Is(Id, Role::StmtHost);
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
	std::pmr::vector<bool> Canonicalizer::BreakBoundaries(Builder &State, const NodeId Id) {
		// 封止中の未確保の候補列の返戻
		if(State.NoBreakDepth) return std::pmr::vector<bool>(&State.BoundaryMemory);
		// 子の間の選択可能な境界の判定
		const SyntaxModel &Syntax = State.Syntax;
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
		const bool HasAngleBrackets = Syntax.IsAny(Id, {Role::AngleBracketHost, Role::AngleBracketList});
		std::pmr::vector<bool> IsCandidate(Children.size() + 1, false, &State.BoundaryMemory);
		// 意味を保つ為に密着する境界と，改行を構文の行の境界として保つ物を除くエラー領域に接する境界かの判定（整形仕様 5.4）
		// 間隙のテキスト長 B に対し O(B)
		// @param Boundary 投影が記録した境界
		// @return 候補から除く境界なら `true`
		const auto IsFixed = [](const SemanticBoundary &Boundary) -> bool {
			// 折れない境界かの返戻
			return Boundary.Kind == BoundaryKind::NoBreak || Boundary.Kind == BoundaryKind::Preserved && (
				Boundary.Src == PreservedSrc::ErrorContent ||
				Boundary.Src == PreservedSrc::ErrorBoundary && (Boundary.Gap.find('\n') == std::string::npos || ContinuesLine(Boundary))
			);
		};
		// 保護するトークン列は括弧のネストと要素の区切をグループにし，意味を持つ密着を折らない
		if(Syntax.GetNode(Id).Facts.TokenSpacing != TokenSpacingMode::None) {
			const std::span<const SemanticBoundary> Boundaries = Syntax.GetNode(Id).Facts.GetExtra().Boundaries.GetView();
			size_t Cursor = 0;
			for(uint32_t Idx = 1; Idx < Children.size(); ++Idx) {
				while(Cursor < Boundaries.size() && Boundaries[Cursor].Before < Idx) ++Cursor;
				if(
					const SemanticBoundary *const Boundary =
					Cursor < Boundaries.size() && Boundaries[Cursor].Before == Idx ? &Boundaries[Cursor] : nullptr;
					Boundary && (Boundary->Kind == BoundaryKind::TokenGlued || IsFixed(*Boundary))
				) continue;
				const LexicalEdge Prev = State.Contexts[Children[Idx - 1]].LastEdge;
				const bool IsOpen = Syntax.IsEdgeCharRole(Prev, Role::OpeningBracketLead);
				const bool IsClose = Syntax.IsEdgeCharRole(State.Contexts[Children[Idx]].FirstEdge, Role::ClosingBracketLead);
				IsCandidate[Idx] = !(IsOpen && IsClose) &&
				(IsOpen || IsClose || Syntax.IsEdgeCharRole(Prev, Role::CommaTail) || Syntax.IsEdgeCharRole(Prev, Role::StmtTerminatorTail));
			}
			// 括弧と区切の候補の返戻
			return IsCandidate;
		}
		// 物理行が必須又は意味を保つ為に内部で折らないノードと，名前付の子だけを折るノードの返戻
		if(
			Children.size() < 2 || Syntax.Is(Id, Role::Error) || Syntax.Is(Id, Role::PreprocLine) || Syntax.Is(Id, Role::BreakOpaque) ||
			Syntax.GetNode(Id).Facts.Has(ConstraintKind::NoOptionalBreak) || Syntax.Is(Id, Role::PreprocBranch) ||
			!Syntax.Is(Id, Role::CompactRecurse) && Syntax.Is(Id, Role::Compact)
		) return IsCandidate;
		// JSX の本文と文字参照は同じ本文の並びとして扱い，式・要素との合法な境界だけを折る
		if(Syntax.Is(Id, Role::RenderedChildren)) {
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
				IsCandidate[Idx] = !(Boundary && (Boundary->Kind == BoundaryKind::Preserved || Boundary->Kind == BoundaryKind::NoBreak)) &&
				!(IsPrevText && IsNextText) && !HasUnsafeEdge;
			}
			// 本文の意味を保つ折返候補の返戻
			return IsCandidate;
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
				) IsCandidate[Idx] = true;
				if(Syntax.IsNamed(Child)) HasMember = true;
			}
			if(!HasMember) std::fill(IsCandidate.begin(), IsCandidate.end(), false);
		}
		// 区切の無い隣接する文字列の名前付の子の前（Ruby の単語の配列は先頭の要素の前も）
		if(Syntax.Is(Id, Role::StrSeqContainer)) {
			bool IsFirst = !Syntax.Is(Id, Role::WordArray);
			for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
				if(!Syntax.IsNamed(Children[Idx])) continue;
				if(!IsFirst) IsCandidate[Idx] = true;
				IsFirst = false;
			}
		}
		// 記号を持たない子孫結合子の空白は，他の結合子の記号の後と同じ候補とする（行分割仕様 1.1，トークン間空白仕様 3.3）
		if(Syntax.Is(Id, Role::CombinatorSelector)) for(uint32_t Idx = 1; Idx < Children.size(); ++Idx) {
			if(Syntax.IsNamed(Children[Idx - 1]) && Syntax.IsNamed(Children[Idx])) IsCandidate[Idx] = true;
		}
		// 宣言の値の開始と値同士の境界を候補にし，密着・保持境界は共通の組立で除く
		if(Syntax.Is(Id, Role::StyleLexeme) && Syntax.Is(Id, Role::TypedDecl)) {
			bool IsInVal = false;
			for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
				if(Syntax.IsTokenRole(Children[Idx], Role::ColonToken)) IsInVal = true;
				else if(Syntax.IsTokenRole(Children[Idx], Role::StmtTerminatorToken)) IsInVal = false;
				else if(IsInVal) IsCandidate[Idx] = true;
			}
		}
		// トークンの役割に応じた折返候補の収集
		if(!Syntax.Is(Id, Role::UnescapedAttribute) && !Syntax.Is(Id, Role::UnbrokenExceptionBinding)) {
			const bool IsOptionalTypeMember = Syntax.Is(Id, Role::OptionalTypeMember);
			const bool IsOptionalCall = Syntax.Is(Id, Role::OptionalInvocation);
			const bool IsDelimiterBreakExcluded = Syntax.Is(Id, Role::NoDelimiterBreak);
			const bool IsInterpolatedLiteral = Syntax.Is(Id, Role::InterpolatedLiteral);
			// 不可分な括弧の構文か
			const bool IsUnsplittableParen =
			Syntax.Is(Id, Role::UnbrokenParenSyntax) || Syntax.Is(Id, Role::UnbrokenImport) || Syntax.Is(Id, Role::UnbrokenBaseRef);
			// 型注釈・要素・継承等のコロンを直接持つ構文か（ラベル・節見出・本体の開始のコロンは候補にしない，行分割仕様 1.2）
			const bool IsBreakColon = Syntax.Is(Id, Role::NormColon) || Syntax.Is(Id, Role::ColonPairHost);
			// 仮引数の囲みの無い定義の仮引数は，コロンの後の改行で既定値が本体の文へ変わる（行分割仕様 1.3）
			const NodeId Params = Syntax.GetParentOf(Id);
			const bool IsBareDefinitionParam =
			Syntax.Is(Params, Role::MethodParams) && !Syntax.IsTokenRole(Syntax.GetChild(Params, 0), Role::OpeningParenToken);
			const bool IsAdjacencySensitiveInfix = Syntax.Is(Id, Role::AdjacencySensitiveInfix);
			const bool IsInitHeader = Syntax.Is(Id, Role::InitHeader);
			const bool IsInfix = Syntax.Is(Id, Role::InfixOperator) || Syntax.Is(Id, Role::UnfieldedOperator);
			bool HasSeenNamed = Syntax.Is(Id, Role::NavigationSuffix); // 接尾部の受手は外側のノードに在る
			for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
				NodeId Token = Children[Idx];
				// 後置連鎖の先頭の折返も，同じ子の訪問で収集する（前で折る記号は，名前付の葉とする文法が在る）
				if(Idx && Syntax.IsNamed(Token)) if(
					const NodeId Leading = State.Contexts[Token].FirstPathLeaf;
					!Syntax.IsNamed(Leading) || Syntax.Is(Leading, Role::LeadingBreakToken)
				) {
					const KindDef *const Def = GetBreakTokenOf(State, Leading);
					// 先頭のスコープから始まる名前の外側と，条件付の参照の `?` 又は前置演算子に続く記号の前を，受手に続く参照として折らない
					const bool IsLeading =
					IsRole(Def, Role::ScopeQualifierToken) || Syntax.IsAny(Id, {Role::ConditionalAccessExpr, Role::UnaryPrefixExpr});
					if(SplitSide(Syntax, Leading, Def, IsLeading) == BreakSide::Head) IsCandidate[Idx] = true;
				}
				const bool IsOperator = IsInfix && Syntax.HasField(Token, ChildRole::Operator) ||
				Syntax.Is(Id, Role::FunctionBody) && Syntax.IsTokenRole(Token, Role::AssignmentToken);
				if(Syntax.IsNamed(Token) && !Syntax.GetNode(Token).Facts.GetExtra().DelimiterDef) {
					// 複数の記号から成る行末の区切は，最後の記号の後で折る
					// 語に含めて読むコロン (`else:`) も，コロンのトークンと同じく後で折る
					if(
						const std::string_view Text = Syntax.GetNode(Token).Lexeme;
						Syntax.Is(Token, Role::TrailingBreakToken) ||
						Syntax.Is(Id, Role::NormColon) && Text.size() > 1 && Text.ends_with(':') && Idx + 1 < Children.size() &&
						Syntax.IsNamed(Children[Idx + 1])
					) IsCandidate[Idx + 1] = true;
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
					if(Idx > 1 && Idx + 1 == Children.size()) IsCandidate[Idx] = true;
					continue;
				}
				// 接頭辞等の不可分の位置と，TS の比較式を型引数へ誤読させる `>` の後の折返の除外
				// 型注釈・要素等を導かないコロンの除外（型の子の前のコロンは，構文の種別に依らず型注釈）
				if(
					const NodeId Prev = Idx ? Children[Idx - 1] : NoNode, Next = Idx + 1 < Children.size() ? Children[Idx + 1] : NoNode;
					Syntax.Is(Id, Role::ContinuationHeader) && IsRole(Def, Role::IterationKeyword) && Syntax.Is(Id, Role::CountedLoop) ||
					(IsRole(Def, Role::UnaryPrefixToken) || IsRole(Def, Role::AmpersandToken) || IsRole(Def, Role::AsteriskToken)) &&
					Next == NoNode || IsRole(Def, Role::QuestionToken) && (
						IsOptionalTypeMember || IsOptionalCall || Syntax.Is(Token, Role::OptionalNavigationMark) && !Syntax.Is(Id, Role::TernaryExpr)
					) || Syntax.Is(Id, Role::UnbrokenOptionalType) ||
					IsAdjacencySensitiveInfix && IsAdjacencyBoundOperator(Syntax, Id, Token, Text.empty() ? '\0' : Text.front()) ||
					IsRole(Def, Role::AssignmentToken) && (Syntax.Is(Id, Role::EqualsTight) || Syntax.Is(Id, Role::TightHeaderEquals)) ||
					Syntax.Is(Id, Role::CaptureList) &&
					(IsRole(Def, Role::AmpersandToken) || IsRole(Def, Role::AssignmentToken) || IsRole(Def, Role::AsteriskToken)) ||
					IsRole(Def, Role::ClosingParenToken) && Prev != NoNode && Syntax.Is(Prev, Role::TightAnonymousForward) &&
					!State.Contexts[Prev].NamedCount || IsRole(Def, Role::GreaterThanToken) && Syntax.Is(Id, Role::GenericLookalikeOperator) &&
					SyntaxModel::GetTypeArgOpen(Syntax, Token, true) != NoNode || IsRole(Def, Role::ColonToken) && (
						IsBareDefinitionParam || Syntax.IsTokenRole(Next, Role::StmtTerminatorToken) ||
						!IsBreakColon && !Syntax.HasField(Next, ChildRole::Type) && !Syntax.HasField(Next, ChildRole::ReturnType)
					)
				) continue;
				// 数値の小数点と空の括弧の内側と不可分な括弧の除外
				// リテラル直下の補間の `{` は後続の `$` へ密着させる為，対を成す `}` の前も同じグループの候補にしない（行分割仕様 1.1）
				if(
					const unsigned char Closer =
					IsOpenBracketChar(Single) ? MatchingBracketChar(Single) : HasAngleBrackets && Single == '<' ? '>' : '\0',
					Opener = IsCloseBracketChar(Single) ? MatchingBracketChar(Single) : HasAngleBrackets && Single == '>' ? '<' : '\0';
					IsRole(Def, Role::DotToken) && std::isdigit(GetAdjacentChar(State, Token, true)) &&
					std::isdigit(GetAdjacentChar(State, Token, false)) || Closer && GetAdjacentChar(State, Token, false) == Closer ||
					Opener && GetAdjacentChar(State, Token, true) == Opener ||
					IsInterpolatedLiteral && (IsRole(Def, Role::OpeningBraceToken) || IsRole(Def, Role::ClosingBraceToken)) ||
					IsDelimiterBreakExcluded && (
						IsRole(Def, Role::OpeningBracketToken) || IsRole(Def, Role::ClosingSquareToken) || IsRole(Def, Role::OpeningParenToken) ||
						IsRole(Def, Role::ClosingParenToken)
					) || IsUnsplittableParen
				) continue;
				// トークンの折返の側に応じた候補の記録
				if(
					const BreakSide Side = IsOperator ? BreakSide::Tail : SplitSide(Syntax, Token, Def, !HasSeenNamed);
					Side == BreakSide::Tail
				) IsCandidate[Idx + 1] = true;
				else if(Side == BreakSide::Head) IsCandidate[Idx] = true;
			}
		}
		// JSX の開タグ・自己閉タグの，タグ名の後の属性と閉トークンの前の候補の記録
		if(Syntax.Is(Id, Role::ExprTag)) {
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
				// 閉じの `/` と `>` は密着させる為，間を候補としない
				IsCandidate[Idx] = IsNamed || HasAttribute && IsTagCloserStart(Syntax, Child, Children[Idx - 1]);
			}
		}
		// 折れない境界の除外
		for(const SemanticBoundary &Boundary : Syntax.GetNode(Id).Facts.GetExtra().Boundaries) {
			if(Boundary.Before < IsCandidate.size() && IsFixed(Boundary)) IsCandidate[Boundary.Before] = false;
		}
		// 括弧の外の改行が文を終える文法の，行の続かない境界の除外（ノードの中の括弧の深さは子を１度走査して積み上げ，外側の判定はノード毎に１度だけ求める）
		if(Syntax.GetRules().CanLineContinueOnlyInBrackets) {
			int Depth = 0; // 部分木が閉括弧から始まる場合は一時的に負に為る深さ
			const uint32_t ListStart = GetBareListStart(Syntax, Id);
			for(uint32_t Idx = 0; Idx < IsCandidate.size(); ++Idx) {
				if(Idx) Depth += Syntax.GetBracketLeadDelta(Children[Idx - 1]);
				if(!IsCandidate[Idx] || Depth > 0) continue;
				if(!State.Contexts[Id].IsLineJoined || Idx <= ListStart) IsCandidate[Idx] = false;
			}
		}
		// 括弧の対の開きの後と閉じの前は同じグループの境界の為，意味を保つ為に一方が候補から除かれたなら何方も候補にしない（行分割仕様 1.1）
		if(
			(
				(
					Syntax.IsTokenRole(Children.front(), Role::OpeningParenToken) || Syntax.IsTokenRole(Children.front(), Role::OpeningBracketToken)
				) && (
					Syntax.IsTokenRole(Children.back(), Role::ClosingParenToken) || Syntax.IsTokenRole(Children.back(), Role::ClosingSquareToken)
				) || HasAngleBrackets && Syntax.IsTokenRole(Children.front(), Role::LessThanToken) &&
				Syntax.IsTokenRole(Children.back(), Role::GreaterThanToken)
			) && IsCandidate[1] != IsCandidate[Children.size() - 1]
		) IsCandidate[1] = IsCandidate[Children.size() - 1] = false;
		// 本文を控えたヒアドキュメントの開始より後の同じ行の境界の除外（行分割仕様 1.3，候補でない境界は括弧の対の一方の候補を除かない為，対の判定の後に除く）
		for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) if(IsOnOpenLine(State, Children[Idx])) IsCandidate[Idx] = false;
		// 行頭に単独で在れば埋込データを始める名前の前の境界の除外（整形仕様 2.1，5.6，括弧の中と本体の文の続きの行は，インデントして行頭から始めない）
		if(
			const std::string_view Marker = Syntax.GetRules().StandaloneDataMarker;
			!Marker.empty() && !State.Contexts[Id].IsLineJoined && !State.Contexts[Id].IsInBody
		) {
			int Depth = 0;
			for(uint32_t Idx = 0; Idx < Children.size(); Depth += Syntax.GetBracketLeadDelta(Children[Idx++])) {
				const NodeId First = State.Contexts[Children[Idx]].FirstPathLeaf;
				// 開き括弧と離せない名前は単独の行に為らない
				if(Depth > 0 || Syntax.GetLexemeOf(First) != Marker) continue;
				const NodeId Next = Syntax.GetNextSibling(First);
				if(Next == NoNode || !Syntax.IsTokenRole(State.Contexts[Next].FirstPathLeaf, Role::OpeningParenToken)) IsCandidate[Idx] = false;
			}
		}
		// 候補の並びの返戻
		return IsCandidate;
	}

	/**
	 * 囲みの無い並びの最初の要素の判定関数（行分割仕様 3.3）
	 * 式の並びはノードの全体を並びとし，インポートは囲みの無い名前の並びだけを其の一部とする
	 * 子の数 C に対し O(C)
	 * @param Syntax 構文の表
	 * @param Id 囲みの無い並びを持ち得るノード
	 * @return ノードの途中から始まる並びの最初の子の番号（ノードの全体が並びか，囲みの無い並びを持たない場合は 0）
	 * @throws std::out_of_range ノードがノード表に無い場合
	 */
	uint32_t Canonicalizer::GetBareListStart(const SyntaxModel &Syntax, const NodeId Id) {
		// 名前の並びを途中に持たないノードの返戻
		if(!Syntax.Is(Id, Role::BareTuple) || Syntax.Is(Id, Role::ContinuationExpr)) return 0;
		const NodeId First = Syntax.GetFieldChild(Id, ChildRole::Name);
		// 囲みの無い最初の名前の番号の返戻
		return First == NoNode || Syntax.IsTokenRole(Syntax.GetPrevSibling(First), Role::OpeningParenToken) ?
		0 :
		Syntax.GetNode(First).Idx;
	}

	/**
	 * 並びの要素の子のグループの範囲の判定関数（行分割仕様 1.1）
	 * 仮引数・実引数・要素の並びと，仮引数を直下へ並べる定義（Swift の関数・添字の定義）で，開き又は区切の後から次の区切又は閉じの前迄の複数の子が内側に候補を持てば，其の要素を並びと別のグループにする
	 * CSS・SCSS の宣言の値は，コロンの後と値の終わりを両端とするカンマの並びとして同じく扱う
	 * 見出の括弧の対が直に囲む条件の束縛 (`when(val a = b)`) も，括弧の対と別のグループにする
	 * 要素の子の数 E に対し O(E)
	 * @param State 構築中の状態
	 * @param Id 並び又は定義のノード
	 * @param IsCandidate 子の番号毎の其の子の前の境界が候補か
	 * @param Idx 要素の最初の子の番号
	 * @return 要素の最後の子の番号（子のグループにしない場合は 0）
	 * @throws std::out_of_range ノードがノード表に無い場合
	 */
	uint32_t Canonicalizer::ElementGroupEnd(
		const Builder &State,
		const NodeId Id,
		const std::pmr::vector<bool> &IsCandidate,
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
		const bool IsStyleVal = Syntax.Is(Id, Role::StyleLexeme) && Syntax.Is(Id, Role::TypedDecl); // 囲みの無い並びを値に持つ宣言か
		// 候補の無い並び，仮引数・実引数・要素・宣言の値の並びでも見出の条件でもなく仮引数で始まる要素でもない範囲と，開き又は区切の直後でない子の返戻
		if(
			IsCandidate.empty() || Idx >= Children.size() ||
			!IsStyleVal && !Syntax.Is(Id, Role::ParamContainer) && !Syntax.Is(Id, Role::DelimitedList) &&
			!(Syntax.Is(Id, Role::NormColon) && Syntax.Is(Id, Role::BreakableDelimiterInterior)) &&
			!Syntax.Is(Id, Role::EvaluationCondition) && !Syntax.Is(Children[Idx], Role::Param) || !Idx || IsDelimiter(Children[Idx]) ||
			!IsOpener(Children[Idx - 1]) && !IsDelimiter(Children[Idx - 1]) &&
			!(IsStyleVal && Syntax.IsTokenRole(Children[Idx - 1], Role::ColonToken))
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
			HasInner = HasInner || IsCandidate[End + 1];
			++End;
		}
		const bool IsLast = End + 1 == Children.size(); // 並びのノードの最後の子で終わるか
		// 区切又は閉じで終わらない範囲と，前後の何方にもカンマの無い宣言の値の返戻
		if(
			IsStyleVal ?
			!Syntax.IsTokenRole(Children[Idx - 1], Role::CommaToken) &&
			(IsLast || !Syntax.IsTokenRole(Children[End + 1], Role::CommaToken)) :
			IsLast
		) return 0;
		// 内側に候補を持つ要素の最後の子（無ければ 0）の返戻
		return HasInner ? End : 0;
	}

	/**
	 * 演算と括弧の対の子のグループの範囲の判定関数（行分割仕様 1.1）
	 * 文法が１つのノードの子として平らに並べる被演算子と演算子を，左から結ぶ２項毎の演算とし，同じ被演算子から始まる演算を左の物程内側のグループにする
	 * 括弧の対がノードの子に在れば，対が囲む演算・対を被演算子とする演算・対の前の参照の記号・先頭の対の後に続く子を，対と別のグループにする
	 * 最初の被演算子では並びの子の数 R に対し O(R)，其の他の子では O(1)
	 * @param State 構築中の状態
	 * @param Id 演算を持つノード
	 * @param IsCandidate 子の番号毎の其の子の前の境界が候補か
	 * @param Idx 判定する子の番号
	 * @return 其の子から始まるグループの最後の子の番号（内側のグループから順，無ければ空）
	 * @throws std::bad_alloc 番号の並びのメモリーを確保出来ない場合
	 * @throws std::out_of_range ノードがノード表に無い場合
	 */
	std::vector<uint32_t> Canonicalizer::OperationEnds(
		Builder &State,
		const NodeId Id,
		const std::pmr::vector<bool> &IsCandidate,
		const uint32_t Idx
	) {
		// 演算子と被演算子の並びの判定
		const SyntaxModel &Syntax = State.Syntax;
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
		const uint32_t Count = static_cast<uint32_t>(Children.size());
		std::vector<uint32_t> Ends;
		// 候補の無いノードの返戻
		if(IsCandidate.empty()) return Ends;
		const auto IsOperator = [&State, &Syntax, &Children, &IsCandidate, Count](const uint32_t At) -> bool {
			// 後で折れる演算子のトークンかの返戻
			return At < Count && IsCandidate[At + 1] && !Syntax.IsNamed(Children[At]) && (
				Syntax.Is(Children[At], Role::TrailingOperatorToken) ||
				IsRole(GetBreakTokenOf(State, Children[At]), Role::TrailingOperatorToken)
			);
		};
		const auto OperandEndOf = [&State, &Syntax, &Children, Count](const uint32_t At) -> uint32_t {
			// 被演算子の最後の子（括弧の対で囲む物は其の閉じ，被演算子でなければ子の数）の返戻
			return At >= Count || Syntax.IsNamed(Children[At]) ?
			std::min(At, Count) :
			std::min(State.Contexts[Children[At]].GetExtra().ScopeCloser, Count);
		};
		const uint32_t First = OperandEndOf(Idx);
		// 被演算子でない子の返戻
		if(First == Count) return Ends;
		const bool IsAfterOperator = Idx && IsOperator(Idx - 1), IsBeforeOperator = IsOperator(First + 1);
		// 被演算子を囲む括弧の対，参照の記号に続く括弧の対と，後に続く子より先に決まるノードの先頭の括弧の対（行分割仕様 2.1）
		if(
			!Syntax.IsNamed(Children[Idx]) &&
			(IsAfterOperator || IsBeforeOperator || (Idx ? Syntax.Is(Children[Idx - 1], Role::OptionalChain) : First + 1 < Count))
		) Ends.push_back(First);
		// 並びの途中の被演算子と，演算子の続かない被演算子の返戻
		if(IsAfterOperator || !IsBeforeOperator) return Ends;
		// 直前の開きに対応する閉じ（先頭のコロンの後では子の数）
		const uint32_t Closer = Idx == 1 && Syntax.IsTokenRole(Children[0], Role::ColonToken) ?
		Count :
		Idx ? State.Contexts[Children[Idx - 1]].GetExtra().ScopeCloser : NoDetail;
		// 二項式のノードの演算子か，綴りの同じ演算子が続く間の，左から結ぶ演算と，括弧の対の中身又は先頭のコロンの後の全体を占める演算
		const size_t Operations = Ends.size();
		for(uint32_t Operator = First + 1, Last; IsOperator(Operator); Operator = Last + 1) {
			Last = OperandEndOf(Operator + 1);
			if(
				Last == Count || Operator != First + 1 && !Syntax.Is(Id, Role::BinaryExpr) &&
				Syntax.GetNode(Children[Operator]).Lexeme != Syntax.GetNode(Children[First + 1]).Lexeme
			) break;
			if(Ends.size() > Operations || IsOperator(Last + 1) || Last + 1 == Closer) Ends.push_back(Last);
		}
		// 同じ演算の続かない演算（括弧の対の中身又は先頭のコロンの後の全体を占める物を除く）と，ノードの全体を占める最も外側の演算は，ノードのグループへ所属させる
		if(Ends.size() == Operations + 1 && Ends.back() + 1 != Closer || Ends.size() > Operations && !Idx && Ends.back() + 1 == Count) {
			Ends.pop_back();
		}
		// 演算毎の最後の子の番号の返戻
		return Ends;
	}

	/**
	 * コロン・アローと其の前の並びの子のグループの範囲の判定関数（行分割仕様 1.1）
	 * 型注釈・戻値型・継承等のコロン又はアローと其れが導く最初の要素を，同じ節の `=`・カンマ・括弧の対と別のグループにする
	 * 最初のコロン又はアローより前の括弧の対・カンマの並びも，構文の順に先に決まる別のグループにする（行分割仕様 2.1）
	 * 最初の子では子の数 C に対し O(C)，コロン・アローでは要素の前の修飾の数 M，要素から始まる演算の並びの子の数 R に対し O(M + R)，其の他の子では O(1)
	 * @param State 構築中の状態
	 * @param Id コロン又はアローを持つノード
	 * @param IsCandidate 子の番号毎の其の子の前の境界が候補か
	 * @param Idx 判定する子の番号
	 * @return グループの最後の子の番号（子のグループにしない場合は 0）
	 * @throws std::bad_alloc 番号の並びのメモリーを確保出来ない場合
	 * @throws std::out_of_range ノードがノード表に無い場合
	 */
	uint32_t Canonicalizer::LinkGroupEnd(
		Builder &State,
		const NodeId Id,
		const std::pmr::vector<bool> &IsCandidate,
		const uint32_t Idx
	) {
		// コロン・アローが導く要素と，其の前の並びの範囲の判定
		const SyntaxModel &Syntax = State.Syntax;
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
		const uint32_t Count = static_cast<uint32_t>(Children.size());
		const auto IsLink = [&Syntax, &Children, &IsCandidate](const uint32_t At) -> bool {
			// 後で折れるコロン・アローの記号（綴りの同じ JSX の本文は要素）かの返戻
			return IsCandidate[At + 1] && !Syntax.IsNamed(Children[At]) && (
				Syntax.IsTokenRole(Children[At], Role::ColonToken) || Syntax.IsTokenRole(Children[At], Role::FatArrowToken) ||
				Syntax.IsTokenRole(Children[At], Role::RightArrowToken)
			);
		};
		// 候補の無いノード・最初の子でもコロン・アローでもない子と，宣言の値の並び・括弧の対の並びの返戻
		if(
			IsCandidate.empty() || Idx + 1 >= Count || Idx && !IsLink(Idx) || Syntax.Is(Id, Role::StyleLexeme) ||
			Syntax.IsTokenRole(Children.front(), Role::OpeningParenToken) && Syntax.IsTokenRole(Children.back(), Role::ClosingParenToken)
		) return 0;
		if(!Idx && !IsLink(Idx)) {
			bool HasList = false; // 候補を持つ括弧の対又はカンマが在るか
			for(uint32_t At = 0; At < Count; ++At) {
				// 並びの最後の子（並びが無ければ 0）の返戻
				if(IsLink(At)) return HasList ? At - 1 : 0;
				const bool IsOpener = Syntax.IsTokenRole(Children[At], Role::OpeningBracketLead);
				HasList = HasList || IsCandidate[At + 1] && (IsOpener || Syntax.IsTokenRole(Children[At], Role::CommaToken));
				// 対の中のコロン・アローは対の閉じ迄飛ばす
				if(IsOpener) At = std::max(At, std::min(State.Contexts[Children[At]].GetExtra().ScopeCloser, Count));
			}
			// コロン・アローを直下に持たないノードの返戻
			return 0;
		}
		// 要素の前の語と修飾の走査
		uint32_t End = Idx + 1;
		while(
			End + 1 < Count && !IsCandidate[End + 1] && (
				!Syntax.IsNamed(Children[End]) ||
				Syntax.IsAny(Children[End], {Role::AccessSection, Role::AttachPrefix, Role::AttributeDecl, Role::TypeModifiers})
			)
		) ++End;
		// 要素から始まる演算の並びの終わり迄の延長（ノードの最後の子は延長する先を持たない）
		if(End + 1 < Count) if(const std::vector<uint32_t> Ends = OperationEnds(State, Id, IsCandidate, End); !Ends.empty()) {
			End = Ends.back();
		}
		// 要素の後に子の無いコロン・アローと，範囲反復の見出の区切のコロンは，ノードのグループへ所属させる
		return End + 1 == Count ||
		Syntax.Is(Id, Role::ColonPairHost) && Syntax.IsTokenRole(Children[End + 1], Role::ClosingParenToken) ? 0 : End;
	}

	/**
	 * 要素・コロン・アロー・演算の子のグループの開始関数（行分割仕様 1.1）
	 * 子の前の境界を外側の組立へ置いた後に呼び，其の子から始まるグループが在れば以降の子を別の組立へ置く
	 * 要素又は演算の並びの子の数 E に対し O(E)
	 * @param State 構築中の状態
	 * @param Id 並び・定義・宣言又は演算のノード
	 * @param IsCandidate 子の番号毎の其の子の前の境界が候補か
	 * @param Idx 次に置く子の番号
	 * @param Outers 子のグループを組み立てる間の外側の組立（外側から順）
	 * @param Output 組立中の出力（其の子から始まるグループが在れば最も内側の組立に替わる）
	 * @throws std::bad_alloc 組立の作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 外側の組立の数が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノードがノード表に無い場合
	 */
	void Canonicalizer::EnterChildGroups(
		Builder &State,
		const NodeId Id,
		const std::pmr::vector<bool> &IsCandidate,
		const uint32_t Idx,
		std::vector<OuterOutput> &Outers,
		Emitter &Output
	) {
		// 外側の組立を控えた子のグループの組立の開始
		const auto Enter = [&State, &Outers, &Output](const uint32_t End) -> void {
			Outers.push_back({std::move(Output), End});
			Output = Emitter(State);
			// 終了
			return;
		};
		// 並びの要素か，コロン・アローと其れが導く要素又は其の前の並び（要素の中の子では始めない）
		if(const uint32_t ElementEnd = ElementGroupEnd(State, Id, IsCandidate, Idx)) Enter(ElementEnd);
		else if(Outers.empty()) if(const uint32_t LinkEnd = LinkGroupEnd(State, Id, IsCandidate, Idx)) Enter(LinkEnd);
		// ３つ以上を結ぶ演算の並びの演算（外側から順）
		const std::vector<uint32_t> Ends = OperationEnds(State, Id, IsCandidate, Idx);
		for(size_t Order = Ends.size(); Order--;) Enter(Ends[Order]);
		// 終了
		return;
	}

	/**
	 * 要素と演算の子のグループの終了関数（行分割仕様 1.1）
	 * 次の子を置く前と全ての子を置いた後に呼び，最後の子を置いたグループを内側から順に外側の組立へ戻す
	 * 終えるグループの数 G に対し O(G)
	 * @param State 構築中の状態
	 * @param Idx 次に置く子の番号（全ての子を置いた後は子の数）
	 * @param Outers 子のグループを組み立てる間の外側の組立（外側から順）
	 * @param Output 組立中の出力（終えたグループが在れば外側の組立に戻る）
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 中間表現の要素のメモリーを確保出来ない場合
	 * @throws std::length_error 中間表現の要素の数が保持領域の最大長を超える場合
	 * @throws std::out_of_range グループ又は共有範囲が参照先の表に無い場合
	 */
	void Canonicalizer::LeaveChildGroups(Builder &State, const uint32_t Idx, std::vector<OuterOutput> &Outers, Emitter &Output) {
		// 最後の子を置いたグループの，外側の組立への追加
		while(!Outers.empty() && Idx > Outers.back().End) {
			Built Group = Output.Finish(NoNode, State.NextGroup++);
			Output = std::move(Outers.back().Output);
			Outers.pop_back();
			Output.Append(std::move(Group));
		}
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
			std::pmr::vector<bool> IsCandidate; // 子の間の改行候補
			std::pmr::vector<uint32_t> OpenScopes; // 閉じる子の位置（完了したフレームの領域を再使用する）
			NodeId Id; // 対象のノード
			const SyntaxNode *Node; // 同じノードを子の返戻毎に照会し直さない為の参照
			NodeId Child = NoNode; // 組立の完了を待つ子
			bool IsNamedChild = false; // 待つ子が名前付か
			uint32_t Next = 0; // 次に組み立てる子
			size_t BoundaryCursor = 0; // 前進して読む意味境界の位置
			NodeId LastChild = NoNode; // 直前に出した子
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
			uint32_t ListStart = 0; // 継続括弧で包む並びの最初の子の番号
			std::vector<OuterOutput> Outers{}; // 子のグループを組み立てる間の外側の組立（外側から順）
		};
		const SyntaxModel &Syntax = State.Syntax;
		const auto OpenContinuation = [](const SyntaxModel &Model, Emitter &Target) -> void {
			// 展開時だけの継続括弧の開きと，内側の深さの範囲の開始
			Target.IfBroken({GeneratedPart(Model, GeneratedToken::CallOpen)});
			Target.OpenScope();
			Target.Soft("");
			// 終了
			return;
		};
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
								std::pmr::vector<bool>(&State.BoundaryMemory),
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
						Frame.IsCandidate = BreakBoundaries(State, Current);
						for(const SemanticBoundary &Boundary : Node.Facts.GetExtra().Boundaries) {
							if(
								Boundary.Kind == BoundaryKind::NoBreak && Boundary.Before && Boundary.Before < Node.Children.size() &&
								Syntax.IsTokenRole(Node.Children[Boundary.Before - 1], Role::OpeningBracketLead)
							) Frame.HasFixedOpening = true;
						}
						if(Node.Children.empty()) Frame.Output.Append(BuildLeaf(State, Current));
						Frame.IsContinuedList = Frame.IsContinuation && IsRole(Node.Kind.Def, Role::BareTuple);
						if(Frame.IsContinuedList) Frame.ListStart = GetBareListStart(Syntax, Current);
						// ノードの全体が並びの，展開時の継続括弧を共有するグループの準備
						if(Frame.IsContinuedList && !Frame.ListStart) OpenContinuation(Syntax, Frame.Output);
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
			const std::pmr::vector<bool> &CanBreak = Frame.IsCandidate;
			std::pmr::vector<uint32_t> &OpenScopes = Frame.OpenScopes;
			NodeId &LastChild = Frame.LastChild;
			// 子のグループの最後の子より後で，其のグループを外側の組立へ戻す
			LeaveChildGroups(State, Frame.Next, Frame.Outers, Output);
			if(Frame.Next == Node.Children.size()) {
				// 尾に保つ原文の間隙
				if(const SemanticBoundary *const Tail = GetPreservedAt(Syntax, Owner, static_cast<uint32_t>(Node.Children.size()))) {
					Output.Gap(*Tail);
				}
				if(IsSealed) --State.NoBreakDepth;
				if(IsContinuedList) {
					Output.CloseScope();
					Output.Soft("");
					Output.IfBroken({GeneratedPart(Syntax, GeneratedToken::CallClose)});
					// 継続括弧と要素の改行を同じグループへ束ねた並びの返戻
					Completed = Output.Finish(Owner, State.NextGroup++, Owner, FormOperation::Continuation, {});
					Frames.pop_back();
					continue;
				}
				if(IsContinuation) {
					Built Content = Output.Finish(NoNode, State.NextGroup++);
					Emitter WrappedOutput(State);
					OpenContinuation(Syntax, WrappedOutput);
					WrappedOutput.Append(std::move(Content));
					WrappedOutput.CloseScope();
					WrappedOutput.Soft("");
					WrappedOutput.IfBroken({GeneratedPart(Syntax, GeneratedToken::CallClose)});
					// 選択可能なラッパーを持つ式の返戻
					Completed = WrappedOutput.Finish(Owner, State.NextGroup++, Owner, FormOperation::Continuation, {});
					Frames.pop_back();
					continue;
				}
				// ラッパーを補わない平坦形と後送の終端の条件の構築
				const uint32_t Group = State.NextGroup++;
				Built Result = Output.Finish(Owner, Group);
				if(Result.Group == Group && Syntax.GetParentOf(Result.Tail.Node) == Owner && IsEdgeBracket(Syntax, Result.Tail, false)) {
					EditContext(State, Owner).ClosingGroup = Group;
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
				for(uint32_t Boundary = Syntax.GetNode(LastChild).Idx + 1; !CanBreak.empty() && Boundary <= Idx; ++Boundary) {
					IsCandidate = IsCandidate || CanBreak[Boundary];
				}
				// 波括弧を選べる本体の後の節と，後続節へ接続する本体の境界の後の子は，本体の組立が置場を決める
				const bool HasBodyClauseBoundary = (
					IsNamed && Syntax.Is(Child, Role::ElseLikeClause) && !IsRole(Node.Kind.Def, Role::GuardStmt) ||
					Syntax.Is(Child, Role::ElseKeyword) && IsRole(Node.Kind.Def, Role::If) ||
					IsDoLoop && HasSingleTokenRole(State, Child, Role::KeywordWhile)
				) && State.Contexts[LastChild].IsOptionalBody || Output.IsAtClauseBoundary();
				// エラー領域に接する境界等の原文の間隙と，Ruby の文と Go のメンバーの間の改行を代替する文区切（手前が右の被演算子を欠いた範囲なら区切を入れると値が変わる）
				// 埋込コードの境界の前後は其の境界が文を区切る為，文区切を足さない（整形仕様 6.2）
				if(Recorded && Recorded->Kind == BoundaryKind::Preserved) {
					// エラー領域の行を区切る改行の候補も，其の領域の行の測定区間へ残す（行分割仕様 2.3）
					const bool IsLineCandidate =
					IsCandidate && Recorded->Src == PreservedSrc::ErrorBoundary && Recorded->Gap.find('\n') != std::string::npos;
					if(IsLineCandidate && !Recorded->DoesStartErrorLine) Output.Soft("");
					AppendPreservedGap(State, LastChild, *Recorded, Output);
					if(IsLineCandidate && Recorded->DoesStartErrorLine) Output.Soft("");
				} else if(Recorded && (Recorded->Kind == BoundaryKind::TokenGlued || Recorded->Kind == BoundaryKind::TokenSpaced)) {
					if(IsCandidate) Output.Soft(Recorded->Kind == BoundaryKind::TokenSpaced ? " " : "");
					else if(Recorded->Kind == BoundaryKind::TokenSpaced) Output.Space();
				} else if(
					(IsDelimitedStmts || IsDelimitedMembers) && IsNamed && Syntax.IsNamed(LastChild) && !Syntax.Is(LastChild, Role::CodeBoundary) &&
					!Syntax.Is(Child, Role::CodeBoundary)
				) {
					if(!HasTrailingOpenRange(State, LastChild)) {
						if(IsDelimitedMembers) {
							Output.IfBroken({GeneratedPart(Syntax, GeneratedToken::StmtTerminator)}, true);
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
					Output.IfBroken({GeneratedPart(Syntax, GeneratedToken::StmtTerminator)}, true);
					Output.Soft("");
				} else if(IsRequiredLineBoundary(Output.GetLast(), Subtree.Head)) {
					// 行を占めるディレクティブ又はヒアドキュメントの終端を端に持つ組立との境界は改行し，其処の候補もグループの測定区間へ残す（行分割仕様 2.3）
					if(IsCandidate) Output.Soft("");
					Output.Break();
				} else if(
					// 閉じの後でない節（`else` 等）の前の改行
					Node.Facts.TokenSpacing == TokenSpacingMode::None && !State.NoBreakDepth && IsNamed && Syntax.Is(Child, Role::ElseLikeClause) &&
					!IsRole(Node.Kind.Def, Role::GuardStmt) && !IsBlockClose(Syntax, Output.GetLast()) && !Syntax.Is(LastChild, Role::Modifier) &&
					!HasBodyClauseBoundary
				) Output.Break();
				else if(!HasBodyClauseBoundary) {
					// 開きの後を折れない囲みの閉じの前は，直前の内側の閉じのグループへ所属させ，其の閉じを行頭へ置く時だけ次行へ送る（行分割仕様 1.2）
					const NodeId ClosingOwner =
					Frame.HasFixedOpening && Syntax.IsTokenRole(Child, Role::ClosingBracketLead) && IsEdgeBracket(Syntax, Output.GetLast(), false) ?
					Syntax.GetParentOf(Output.GetLast().Node) :
					NoNode;
					if(
						const uint32_t ClosingGroup = ClosingOwner == NoNode ? NoGroup : State.Contexts[ClosingOwner].GetExtra().ClosingGroup;
						ClosingGroup != NoGroup
					) Output.Soft("", ClosingGroup);
					else if(const bool HasGap = ShouldInsertSpace(State, Owner, LastChild, Child, Recorded); HasGap && !IsCandidate) Output.Space();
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
						) Output.IfBroken({GeneratedPart(Syntax, GeneratedToken::ListSeparator)});
						Output.Soft(HasGap ? " " : "");
					}
				}
			// 密着する境界は，構文の役割で改行が合法と確定した括弧内だけを候補にする（行分割仕様 1.1）
			}
			// 本体の無い Ruby の条件の後は節の境を示す語が要る（`if a end` は構文エラー，エラー領域の間隙を保つ境界は原文の語を持つ為に補わない，整形仕様 5.4）
			if(
				!IsNamed && IsEmptyCondBody && HasSingleTokenRole(State, Child, Role::BlockCloseKeyword) && !HasBodyStmt(State, Owner) &&
				!GetErrorGapBefore(Syntax, Child)
			) {
				Output.AppendGenerated(Syntax, Word::CondThen);
				Output.Space();
			}
			// ノードの途中から始まる並びの，展開時の継続括弧を共有するグループの準備
			if(IsContinuedList && Frame.ListStart && Idx == Frame.ListStart) OpenContinuation(Syntax, Output);
			// 並びの区切の間で複数の子から成る要素と，３つ以上を結ぶ並びの左の演算の内側の境界は，其の子のグループへ所属させる（行分割仕様 1.1）
			EnterChildGroups(State, Owner, CanBreak, Idx, Frame.Outers, Output);
			if(IsNamed) {
				// 並びの中のプリプロセッサーディレクティブの条件のブロックの行分離
				Output.ShiftErrorZoneScopes(GetErrorZoneBalance(Syntax, Child));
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
