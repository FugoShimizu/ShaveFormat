#include "Canonicalizer.hpp"
#include "FormatIR.hpp"
#include "NodeId.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace Core {
	/**
	 * 汎用の構造化の組立関数（整形仕様 7.2）
	 * 本体・文の並び・節見出の子を行へ分け，其の他の子をトークン間の空白の規則で繋ぐ
	 * 括弧の対の中身を深さの範囲に置く（整形仕様 7.3）
	 * 直接の子数 C と境界数 B に対し O(C + B) と境界判定・子の組立・出力生成の総費用
	 * @param State 構築中の状態
	 * @param Id ノード
	 * @param HasStmtBlock 展開要因を含むか
	 * @param ShouldExpand 展開するか
	 * @param IsElse Ruby の `else` 等の節か
	 * @return 組立済の要素
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::BuildGenericStructure(
		Builder &State,
		const NodeId Id,
		const bool HasStmtBlock,
		const bool ShouldExpand,
		const bool IsElse
	) {
		// 子の形と展開に用いる構造上の役割の判定
		const SyntaxModel &Syntax = State.Syntax;
		const SyntaxNode &Node = Syntax.GetNode(Id);
		const NodeCtx &Ctx = State.Contexts[Id];
		const uint32_t ChildCount = static_cast<uint32_t>(Node.Children.size());
		const bool IsExprTag = Syntax.Is(Id, Role::ExprTag), IsRenderedContainer = Syntax.Is(Id, Role::TagElement) && !IsExprTag;
		// Ruby 以外の `class` のノードは Ruby の定義として扱わない
		const bool IsObject = Syntax.Is(Id, Role::ObjectLike) && (!Syntax.Is(Id, Role::TypeMemberBody) || Ctx.IsMemberSequence);
		const bool IsForeignClass = Syntax.Is(Id, Role::NonKeywordClass);
		const bool IsBraceBodyHost = Syntax.Is(Id, Role::DirectBraceLayout) || Syntax.Is(Id, Role::DirectControlBraceLayout);
		// 見出の部品しか持たない構文は本体が空で，整形仕様 2.4 に従い畳む為にインデントのコンテナーとして扱わない
		const bool IsIndentContainer =
		(Syntax.Is(Id, Role::IndentContainer) && !IsForeignClass || Syntax.Is(Id, Role::SwitchBodyLayout) || IsBraceBodyHost) &&
		(!Syntax.Is(Id, Role::KeywordBlock) || ShouldExpandKeywordBody(State, Id)) && !IsObject ||
		IsObject && ShouldExpand && Ctx.HasBraceOpen && Ctx.HasBraceClose;
		// 文の並び（Go の一括宣言は括弧で囲む物だけ）
		const bool IsStmtList = !IsObject && Syntax.Is(Id, Role::StmtList) && (!Syntax.Is(Id, Role::GroupedDecl) || Ctx.HasParenOpen);
		const bool IsSectionHeaderParent = Syntax.Is(Id, Role::SectionHeader), IsLambdaBody = Syntax.Is(Id, Role::LambdaLiteral);
		// 節見出を終える区切（`:` と，文の終わりの記号で枝を開く文法の `;`，整形仕様 7.3 の独立した行のラベル）の判定
		const auto IsHeaderEnd = [&Syntax](const NodeId Child) -> bool {
			// 見出を終える区切かの返戻
			return Syntax.IsTokenRole(Child, Role::ColonToken) ||
			Syntax.GetRules().DoesCaseOpenWithStmtEnd && Syntax.IsTokenRole(Child, Role::StmtTerminatorToken);
		};
		// 節見出の直下の見出を終える区切の位置（其の前の子は見出の部品で，内容の文として改行しない）
		uint32_t HeaderEnd = 0;
		if(IsSectionHeaderParent) for(uint32_t Idx = 0; Idx < ChildCount; ++Idx) if(IsHeaderEnd(Node.Children[Idx])) {
			HeaderEnd = Idx;
			break;
		}
		// 最初のインデントの本体と，其の範囲を開く子（本体の前の見出を終える区切の次の子，区切が無ければ本体）の位置（整形仕様 7.3）
		uint32_t BodyIdx = ChildCount, BodyOpen = ChildCount;
		for(uint32_t Idx = 0, Open = ChildCount; Idx < ChildCount; ++Idx) {
			if(IsHeaderEnd(Node.Children[Idx])) Open = Idx + 1;
			else if(Syntax.Is(Node.Children[Idx], Role::IndentedBody)) {
				BodyIdx = Idx;
				BodyOpen = std::min(Open, Idx);
				break;
			}
		}
		bool IsBodyOpen = false;
		const bool IsLiteral = Syntax.Is(Id, Role::StrLikeAll) || Syntax.Is(Id, Role::InterpolatedLiteral);
		const bool IsStructural = IsIndentContainer || IsStmtList ||
		(IsLambdaBody || IsExprTag || IsLiteral || Syntax.Is(Id, Role::Interpolation)) && ShouldExpand ||
		Ctx.ContentCount && (IsRenderedContainer || IsSectionHeaderParent);
		const bool IsClassLike = Syntax.Is(Id, Role::InheritedClass) && !IsForeignClass, IsCompact = Syntax.Is(Id, Role::Compact);
		bool HasAlternateBody = false;
		if(Syntax.Is(Id, Role::AlternateBodyLayout)) for(const NodeId Child : Node.Children) {
			HasAlternateBody = HasAlternateBody ||
			!Syntax.IsNamed(Child) && Syntax.IsTokenRole(Child, Role::ColonToken) && IsAlternateBodyOpener(Syntax, Id, Child);
		}
		// 改行を持つタグを開く又は閉じる境界と，開きの組立のグループで改行を選ぶ閉じを部分木に含む子は，其の前後の改行を要する為に平坦形で組まない（整形仕様 7.2.2）
		const bool HasBrokenCodeEdge = std::ranges::any_of(
			Node.Children,
			[&State](const NodeId Child) -> bool {
				// 改行を持ち得るタグの境界を含む子かの返戻
				return State.Contexts[Child].HasBrokenCodeEdge;
			}
		);
		// 展開要因の無いノードの平坦形の選択
		if(!IsStructural && !HasStmtBlock && !HasAlternateBody && !HasBrokenCodeEdge) {
			// 後続節と複数行の JSX の子の確認
			bool HasMultilineElements = false;
			if(!(Ctx.HasElseChild || Ctx.HasElseGrandchild)) {
				if(Ctx.HasRenderedChild) for(const NodeId Child : Node.Children) {
					if(!Syntax.IsNamed(Child) || !Syntax.Is(Child, Role::RenderedChildren)) continue;
					HasMultilineElements = (co_await GetStructured(State, Child))->HasBreak;
					if(HasMultilineElements) break;
				}
				// 複数行の JSX を持たない条件の平坦形の返戻
				if(!HasMultilineElements) co_return co_await BuildFlat(State, Id);
			}
		}
		// 子の配置に使う役割と境界の準備
		const bool IsSwitchEntry = Syntax.Is(Id, Role::SwitchEntry);
		const bool IsStmtsOnlyBreak = Syntax.Is(Id, Role::StmtsOnlyBreak) || IsBraceBodyHost;
		const bool IsMethodDef = Syntax.Is(Id, Role::EndDelimitedMethod), IsUnaryPrefixOrUpdate = Syntax.Is(Id, Role::UnaryPreOrUpdate);
		const bool IsDoStmt = Syntax.Is(Id, Role::DoLoop), IsIfParent = Syntax.Is(Id, Role::If);
		const bool IsArrayVal = Syntax.Is(Id, Role::ArrayLiteral), IsGroupedDecl = Syntax.Is(Id, Role::GroupedDecl);
		const bool IsTypedSwitch = Syntax.Is(Id, Role::TypedSwitchLayout), IsDelimitedStmts = Syntax.Is(Id, Role::DelimitedStmtSeq);
		const std::pmr::vector<uint8_t> Candidates = BreakBoundaries(State, Id);
		std::vector<uint32_t> OpenScopes;
		Emitter Output(State);
		std::optional<Emitter> ListOutput = std::nullopt; // 要素を子のグループで組み立てる間の並びの組立
		uint32_t ElementEnd = 0; // 子のグループで組み立てる要素の最後の子
		// 中身と同じグループで改行を選ぶタグの外側の組立（中身を組み立てる間だけ在り，`Output` を中身の組立とする）
		std::optional<Emitter> TagOuter;
		// 候補の境界はグループへ所属させ，平坦時に密着する括弧内も役割で合法な改行なら候補にする
		const auto SpaceAt = [&](const uint32_t Idx, const bool IsSpace) -> void {
			// 境界候補又は固定空白の配置
			if(
				!Candidates.empty() && Candidates[Idx] &&
				(IsSpace || !Syntax.GetRules().IsWhitespaceSemantic || CanBreakTightBoundary(Syntax, Id, Idx)) &&
				!(Syntax.Is(Id, Role::KeywordValAssignment) && Syntax.Is(Syntax.GetChild(Id, Idx), Role::KeywordBlock))
			) Output.Soft(IsSpace ? " " : "");
			else if(IsSpace) Output.Space();
			// 終了
			return;
		};
		NodeId PrevChild = NoNode;
		uint32_t ContentSeen = 0;
		const std::span<const SemanticBoundary> Boundaries = Node.Facts.GetExtra().Boundaries.GetView();
		size_t BoundaryCursor = 0;
		// 頭に保つ原文の間隙（文法のトークンに無いテキスト，整形仕様 5.6）
		if(const SemanticBoundary *const Head = GetPreservedAt(Syntax, Id, 0)) Output.Gap(*Head);
		bool IsAfterInherit = false, IsAlternateBody = false, HasPendingOpeningBreak = false, IsAlternateScopePending = false;
		uint32_t PendingScopeCloser = ChildCount; // 開きを改行を持つタグの閉じの後へ送った括弧の対の閉じ（無ければ子数）
		// 括弧の対の開きの後の深さの範囲の開始（改行を持つタグを閉じる境界が続く場合は，其のタグの最初のコードの行と同じ深さに置く為に其の後で開く，整形仕様 7.2.2）
		const auto OpenBraceScope = [&](const uint32_t ChildIdx) -> void {
			const uint32_t Closer = State.Contexts[Node.Children[ChildIdx]].GetExtra().ScopeCloser;
			if(
				const NodeId Next = ChildIdx + 1 < ChildCount ? Node.Children[ChildIdx + 1] : NoNode;
				Next != NoNode && Syntax.Is(Next, Role::CodeBoundary) &&
				State.Contexts[Next].ClosesCodeLayout == static_cast<uint8_t>(CodeTagLayout::Broken)
			) PendingScopeCloser = Closer;
			else Output.OpenScope();
			OpenScopes.push_back(Closer);
			// 終了
			return;
		};
		EdgeItem AlternateBodyOpenEnd;
		// 文の役割を持つ内容子と，其の他のトークンの境界の順次配置
		for(uint32_t ChildIdx = 0; ChildIdx < ChildCount; ++ChildIdx) {
			const NodeId Child = Node.Children[ChildIdx];
			// 改行を持つタグを閉じる境界の後で，代替構文の本体の範囲を開く
			if(IsAlternateScopePending && Syntax.Is(PrevChild, Role::CodeBoundary) && !Syntax.Is(Child, Role::ColonBodyEnd)) {
				Output.OpenScope();
				IsAlternateScopePending = false;
			}
			// 要素の最後の子より後で，要素のグループを並びの組立へ戻す
			LeaveElementGroup(State, ChildIdx, ListOutput, ElementEnd, Output);
			// 子と境界を同じ順に読み，名前付の子とトークンで同じ保持条件を参照する
			while(BoundaryCursor < Boundaries.size() && Boundaries[BoundaryCursor].Before < ChildIdx) ++BoundaryCursor;
			const SemanticBoundary *const Preserved =
			ChildIdx && BoundaryCursor < Boundaries.size() && Boundaries[BoundaryCursor].Before == ChildIdx &&
			Boundaries[BoundaryCursor].Kind == BoundaryKind::Preserved ? &Boundaries[BoundaryCursor] : nullptr;
			// 括弧の対の閉じは，其の前の区切の前に深さの範囲を閉じる（構造の閉じは下で扱う）
			bool IsScopeCloser = !OpenScopes.empty() && OpenScopes.back() == ChildIdx;
			if(IsScopeCloser) OpenScopes.pop_back();
			// 送った開きは，境界の後の最初の子の前で開き，其の前に閉じに達した場合は開かない
			if(PendingScopeCloser == ChildIdx) {
				IsScopeCloser = false;
				PendingScopeCloser = ChildCount;
			} else if(PendingScopeCloser < ChildCount && Syntax.Is(PrevChild, Role::CodeBoundary)) {
				Output.OpenScope();
				PendingScopeCloser = ChildCount;
			}
			// JavaScript / TypeScript のデコレーターの直後の必須改行
			if(!Output.IsEmpty() && !Output.IsAtLineStart() && Syntax.Is(PrevChild, Role::DeclDecorator)) Output.Break();
			// 本体の前の見出は独自のグループとし，本体の未評価境界を保って先に測る
			const bool IsOptionalBody = State.Contexts[Child].IsOptionalBody;
			if(
				const bool IsDirectBodyOpen =
				Syntax.Is(Id, Role::DirectControlBraceLayout) && Syntax.IsTokenRole(Child, Role::OpeningBraceToken);
				(IsOptionalBody || IsDirectBodyOpen) && OpenScopes.empty()
			) {
				Built Header = Output.Finish(NoNode, State.NextGroup++);
				Output = Emitter(State);
				Output.Append(std::move(Header));
			}
			if(Syntax.IsNamed(Child) && !Syntax.GetNode(Child).Facts.GetExtra().DelimiterDef || Syntax.Is(Child, Role::EmptyStmt)) {
				if(IsScopeCloser) Output.CloseScope();
				// Ruby のヒアドキュメントの本体は終端の語が独自の行頭・行末を要する為，逐語の儘前後の改行を強いる
				if(Syntax.Is(Child, Role::DeferredLiteralBody)) {
					Output.Append(co_await BuildHeredocBody(State, Child));
					++ContentSeen;
					PrevChild = Child;
					continue;
				}
				Built Subtree;
				if(State.Contexts[Child].GetExtra().Structured) Subtree = ReleaseStructured(State, Child);
				else if(Syntax.GetNode(Child).Children.empty() && !State.Contexts[Child].ShouldWrap) Subtree = BuildLeaf(State, Child);
				else Subtree = co_await BuildStructured(State, Child);
				// 行幅で波括弧を付ける単一の文の制御本体のグループ（整形仕様 7.1）
				if(IsOptionalBody) Subtree = BuildBraceGroup(State, Id, Child, std::move(Subtree));
				if(Subtree.Head.Item == NoItem) continue;
				// 開きと同じ行に続き，文又は宣言と確定出来ない保護領域の前の原文の間隙の保持（整形仕様 5.4）
				// タグを閉じる境界の前は終了の区切の前の位置で，其の改行の有無はタグの改行の配置が決める（整形仕様 7.2.2）
				if(HasPendingOpeningBreak) {
					if(
						!(Syntax.Is(Child, Role::CodeBoundary) && State.Contexts[Child].ClosesCodeLayout) && (
							!Preserved || Preserved->Src != PreservedSrc::LiteralContent && !(Syntax.IsErrorFragment(Child) && IsSameLineGap(Syntax, Child))
						)
					) Output.Break();
					HasPendingOpeningBreak = false;
				}
				// JSX の連続する本文と，Rust の式の終端と列挙子の並びを終えるセミコロンは前へ密着
				// 終端を持たない前の子（C++ の型の要求 `typename T::Unit`）の後のセミコロンも其の終端として前へ密着
				if(
					IsRenderedContainer && Syntax.Is(Child, Role::RenderedText) && Syntax.Is(PrevChild, Role::RenderedText) && !Preserved ||
					ContentSeen && (Syntax.Is(Child, Role::AttachedEmptyStmt) || Syntax.IsEnumDeclsLeadToken(Subtree.Head.Node)) ||
					ContentSeen && !Preserved && IsDetachedTerminator(Syntax, Child)
				) {
					AppendChild(State, Child, std::move(Subtree), Output);
					++ContentSeen;
					PrevChild = Child;
					continue;
				}
				// 開きの組立のグループで改行を選ぶタグの閉じの前は，其のグループの境界とする（整形仕様 7.2.2）
				const bool IsSpanningCloser =
				Syntax.Is(Child, Role::CodeBoundary) && State.Contexts[Child].ClosesCodeLayout == static_cast<uint8_t>(CodeTagLayout::Spanning);
				if(
					(!Preserved || Preserved->Src != PreservedSrc::LiteralContent && Preserved->Src != PreservedSrc::RenderedLineEdges) &&
					ShouldBreakAfterExpandedBrace(Syntax, Subtree.Head, Output)
				) Output.Break();
				// 型宣言の型引数の開始の記号の分離
				if(IsClassLike && IsEdgeRole(Syntax, Subtree.Head, Role::LessThanToken)) {
					if(!Output.IsEmpty() && !Output.HasTrailingSpace()) Output.Space();
					AppendChild(State, Child, std::move(Subtree), Output);
					++ContentSeen;
					PrevChild = Child;
					continue;
				}
				const bool IsChildElseLike =
				(Syntax.Is(Child, Role::ElseLikeClause) || Syntax.Is(Child, Role::Clause)) && !Syntax.Is(Id, Role::GuardStmt);
				// 波括弧を選べる本体の後の節と，後続節へ接続する本体の境界（其れを末尾に持つ `elseif` 等の節の後を含む）の後の子は，本体の組立が置場を決める
				const bool HasBodyClauseBoundary =
				PrevChild != NoNode && (IsChildElseLike && State.Contexts[PrevChild].IsOptionalBody || Output.IsAtClauseBoundary());
				// 本体の範囲は，前の境界の扱いに依らず，見出の後の最初の内容の子で開き，本体の後で閉じる
				// 改行を持つタグを閉じる境界は，其のタグの最初のコードの行と同じ深さに置く為，本体の範囲を其の後で開く（整形仕様 7.2.2）
				const bool IsBodyScope = Syntax.Is(Child, Role::IndentedBody) || State.Contexts[Child].IsBareBody;
				const bool IsBrokenTagCloser =
				Syntax.Is(Child, Role::CodeBoundary) && State.Contexts[Child].ClosesCodeLayout == static_cast<uint8_t>(CodeTagLayout::Broken);
				if(!IsBodyOpen && !IsBrokenTagCloser && (BodyOpen <= ChildIdx && ChildIdx <= BodyIdx || IsBodyScope)) {
					Output.OpenScope();
					IsBodyOpen = true;
				}
				// 文の並びの文の間か
				const bool IsStmtGap = IsDelimitedStmts && ChildIdx && (Syntax.IsNamed(PrevChild) || Syntax.Is(PrevChild, Role::EmptyStmt));
				// 開始行の続きの文の間は文の区切で分ける（行分割仕様 1.3）
				if(IsStmtGap && IsOnOpenLine(State, Child)) AppendHeredocPendingSeparator(Syntax, Output);
				// エラー領域に接する境界と読み飛ばしたトークンは原文の間隙をコピーする
				// 改行を持つタグを閉じる境界の前は原文の間隙に依らず改行し，開きの組立のグループで改行を選ぶ閉じの前は其のグループの境界とする（整形仕様 7.2.2）
				else if(Preserved && !IsBrokenTagCloser && !IsSpanningCloser) AppendPreservedGap(State, PrevChild, *Preserved, Output);
				// 中身と同じグループで改行を選ぶタグの開きの後と閉じの前で，中身の組立と外側の組立を入れ替える（整形仕様 7.2.2）
				else if(IsChosenCodeEdge(State, PrevChild, Child, TagOuter.has_value())) {
					if(TagOuter) std::swap(Output, *TagOuter);
					HasProcessedCodeBoundary(State, PrevChild, Child, Output, &TagOuter);
					if(TagOuter) std::swap(Output, *TagOuter);
				} else if(HasProcessedCodeBoundary(State, PrevChild, Child, Output, nullptr)) {} else if(
					IsRequiredLineBoundary(Output.GetLast(), Subtree.Head) || IsAlternateBody || HasTrailingColonBody(State, PrevChild) ||
					Syntax.Is(Child, Role::IndentedBody) || Syntax.Is(PrevChild, Role::IndentedBody)
				) {
					if(!Output.IsEmpty() && !Output.IsAtLineStart()) Output.Break();
				} else if(IsClassLike && IsAfterInherit) {
					IsAfterInherit = false;
					if(!Output.HasTrailingSpace()) Output.Space();
				} else if(
					const bool ShouldJoinClause = IsChildElseLike && !HasBodyClauseBoundary && IsBlockClose(Syntax, Output.GetLast());
					!Output.IsEmpty() && !Output.IsAtLineStart() && !ShouldJoinClause && IsChildElseLike && !HasBodyClauseBoundary
				) Output.Break();
				// ラムダの引数又は列挙子の並びを終えるトークンの後から始まる文・宣言の次行への配置
				else if(IsLambdaBody && Syntax.Is(Child, Role::ValStmtSeq) || IsStmtGap || Syntax.IsEnumDeclsLeadToken(Output.GetLast().Node)) {
					// 文の並びの文の間は，改行を持たない埋込コードの中でも文の区切で分ける（整形仕様 1.2，5.2）
					if(Output.IsEmpty() || Output.IsAtLineStart()) {} else if(IsDelimitedStmts && Syntax.IsNamed(Child)) {
						AppendStmtBreak(State, Output);
					} else Output.Break();
				} else if(IsStmtList) {
					if(ContentSeen && !Output.IsEmpty() && !Output.IsAtLineStart()) {
						if(IsDelimitedStmts && Syntax.IsNamed(Child)) AppendStmtBreak(State, Output);
						else Output.Break();
					} else if(!Output.IsEmpty() && !Output.IsAtLineStart() && !Output.HasTrailingSpace()) SpaceAt(ChildIdx, true);
				} else if(
					// `(` で始まる子を直前の識別子へ密着させ，本文を控えたヒアドキュメントの開始より後の内容の子の前は折らない（行分割仕様 1.3）
					IsStructural && !IsOnOpenLine(State, Child) && !HasBodyClauseBoundary && !Output.IsEmpty() && !Output.IsAtLineStart() &&
					!(IsRenderedContainer && (GetEdgeChar(Output.GetLast(), false) == '\t' || GetEdgeChar(Subtree.Head, true) == '\t')) &&
					(!Syntax.Is(Id, Role::RenderedChildren) || !Candidates.empty() && Candidates[ChildIdx]) && (
						!IsLambdaBody && ContentSeen && ChildIdx > HeaderEnd && !(
							IsEdgeRole(Syntax, Subtree.Head, Role::OpeningParenToken, GeneratedToken::CallOpen) && (
								Syntax.GetRules().IsFusionAlnum(GetEdgeChar(Output.GetLast(), false)) || Output.IsTailRole(Syntax, Role::AssignmentToken) ||
								Output.IsTailRole(Syntax, Role::QuestionToken) || Output.IsTailRole(Syntax, Role::ExclamationToken)
							) && !(IsMethodDef && Syntax.Is(Child, Role::ImplicitResultBody))
						) && !ShouldJoinClause && !(IsStmtsOnlyBreak && !Syntax.Is(Child, Role::ValStmtSeq)) &&
						!(IsTypedSwitch && !Syntax.Is(Child, Role::SectionHeader)) &&
						!(IsMethodDef && !Syntax.Is(Child, Role::AmbiguousBodyContainer)) ||
						!ContentSeen && IsSectionHeaderParent && (IsHeaderEnd(PrevChild) || IsElse)
					)
				) Output.Break();
				// 密集したノードの中の語の単項演算子と被演算子の空白区切
				else if(
					!HasBodyClauseBoundary && (!IsCompact || IsUnaryPrefixOrUpdate && !Syntax.IsNamed(PrevChild)) && !Output.IsEmpty() &&
					!Output.IsAtLineStart() && !Output.HasTrailingSpace() && ChildIdx
				) {
					if(
						IsUnaryPrefixOrUpdate && !Syntax.IsNamed(PrevChild) && Syntax.GetRules().IsFusionLetter(Syntax.GetFirstChar(PrevChild)) ||
						ShouldInsertSpace(State, Id, PrevChild, Child, Syntax.GetNode(Id).Facts.GetBoundaryBefore(ChildIdx))
					) SpaceAt(ChildIdx, true);
					else SpaceAt(ChildIdx, false);
				} else if(!HasBodyClauseBoundary && ChildIdx && !Output.IsAtLineStart() && !Output.HasTrailingSpace()) SpaceAt(ChildIdx, false);
				// 並びの区切の間で複数の子から成る要素の内側の境界は，並びでなく要素の子のグループへ所属させる（行分割仕様 1.1）
				EnterElementGroup(State, Id, Candidates, ChildIdx, ListOutput, ElementEnd, Output);
				AppendChild(State, Child, std::move(Subtree), Output);
				if(TagOuter && State.SpanningGroup != NoGroup) {
					std::swap(Output, *TagOuter);
					FinishSpanningRun(State, TagOuter, Output);
				}
				if(IsBodyOpen && IsBodyScope) {
					Output.CloseScope();
					IsBodyOpen = false;
				}
				if(State.Contexts[Child].GetExtra().ScopeCloser < ChildCount) OpenBraceScope(ChildIdx);
				++ContentSeen;
				PrevChild = Child;
				continue;
			}
			// PHP の代替構文：本体を開く `:` は見出へ密着させ，終端の語は行頭に置く（地の文の直後は同じ行）
			if(Syntax.Is(Id, Role::AlternateBodyLayout) || Syntax.Is(Child, Role::ColonBodyEnd)) {
				if(Syntax.IsTokenRole(Child, Role::ColonToken) && IsAlternateBodyOpener(Syntax, Id, Child)) {
					Output.OmitSpace();
					Output.Append(BuildLeaf(State, Child));
					IsAlternateBody = true;
					AlternateBodyOpenEnd = Output.GetLast();
					// 改行を持つタグを閉じる境界は，其のタグの最初のコードの行と同じ深さに置く（整形仕様 7.2.2）
					const NodeId Next = ChildIdx + 1 < ChildCount ? Node.Children[ChildIdx + 1] : NoNode;
					IsAlternateScopePending = Next != NoNode && Syntax.Is(Next, Role::CodeBoundary) &&
					State.Contexts[Next].ClosesCodeLayout == static_cast<uint8_t>(CodeTagLayout::Broken);
					if(!IsAlternateScopePending) Output.OpenScope();
					PrevChild = Child;
					continue;
				}
				if(Syntax.Is(Child, Role::ColonBodyEnd)) {
					if(IsAlternateBody && !IsAlternateScopePending) Output.CloseScope();
					IsAlternateBody = IsAlternateScopePending = false;
					if(!Output.IsEmpty() && !Output.IsAtLineStart() && !Output.HasTrailingSpace()) {
						// 改行を持つタグを開く境界の後は改行する（整形仕様 7.2.2）
						NodeId Edge = Output.GetLast().Node;
						while(Edge != NoNode && State.Contexts[Edge].IsCodeTagEdge && !State.Contexts[Edge].OpensCodeLayout) {
							Edge = Syntax.GetParentOf(Edge);
						}
						const bool IsAfterBrokenOpener =
						Edge != NoNode && State.Contexts[Edge].OpensCodeLayout == static_cast<uint8_t>(CodeTagLayout::Broken);
						if(
							!IsAfterBrokenOpener && (Syntax.Is(PrevChild, Role::CodeTextBoundary) || Output.GetLast().Item == AlternateBodyOpenEnd.Item)
						) Output.Space();
						else Output.Break();
					}
					Output.Append(BuildLeaf(State, Child));
					PrevChild = Child;
					continue;
				}
			}
			// Swift の `fallthrough` は文の並びの外に無名のトークンとして現れる事も有る
			if(IsSwitchEntry && HasSingleTokenRole(State, Child, Role::FallthroughKeyword)) {
				if(!Output.IsEmpty() && !Output.IsAtLineStart()) Output.Break();
				Output.Append(BuildLeaf(State, Child));
				PrevChild = Child;
				continue;
			}
			// テキストの無いトークンの省略
			if(Syntax.GetNode(Child).Lexeme.empty()) {
				if(IsScopeCloser) Output.CloseScope();
				continue;
			}
			// リテラル内の値と，エラー領域の直後の境界と，自動の文終端を持つ構文の保護境界は，トークンの前でも間隙を優先する
			if(
				Preserved && (
					Preserved->Src == PreservedSrc::LiteralContent || Syntax.Is(PrevChild, Role::Error) &&
					(Preserved->Src == PreservedSrc::ErrorBoundary || Preserved->Src == PreservedSrc::ErrorContent) ||
					Syntax.GetRules().HasAutomaticLineTerminator
				)
			) {
				HasPendingOpeningBreak = false;
				if(IsScopeCloser) Output.CloseScope();
				AppendPreservedGap(State, PrevChild, *Preserved, Output);
				Output.Append(BuildLeaf(State, Child));
				if(State.Contexts[Child].GetExtra().ScopeCloser < ChildCount) OpenBraceScope(ChildIdx);
				PrevChild = Child;
				continue;
			}
			// 通常のトークンと型引数の配置
			Built TokenPiece = BuildLeaf(State, Child);
			if(ShouldBreakAfterExpandedBrace(Syntax, TokenPiece.Head, Output)) Output.Break();
			if(IsCompact) {
				if(IsScopeCloser) Output.CloseScope();
				Output.Append(std::move(TokenPiece));
				PrevChild = Child;
				continue;
			}
			if(IsClassLike && Syntax.IsTokenRole(Child, Role::LessThanToken)) {
				IsAfterInherit = true;
				Output.Space();
				Output.Append(std::move(TokenPiece));
				Output.Space();
				PrevChild = Child;
				continue;
			}
			// 構造の開き・閉じ（本体の波括弧，JSON の配列，Go の一括宣言の括弧）
			const bool IsStructuralOpen = IsStructural && (
				Syntax.IsTokenRole(Child, Role::OpeningBraceToken) || IsArrayVal && Syntax.IsTokenRole(Child, Role::OpeningBracketToken) ||
				IsGroupedDecl && Syntax.IsTokenRole(Child, Role::OpeningParenToken)
			);
			if(
				const bool IsStructuralClose = IsStructural && (
					Syntax.IsTokenRole(Child, Role::ClosingBraceToken) || Syntax.Is(Child, Role::CloserWord) ||
					IsArrayVal && Syntax.IsTokenRole(Child, Role::ClosingSquareToken) ||
					IsGroupedDecl && Syntax.IsTokenRole(Child, Role::ClosingParenToken)
				);
				IsStructuralClose
			) {
				HasPendingOpeningBreak = false;
				const bool IsBroken = !Output.IsEmpty() && !Output.IsAtLineStart() && !IsEdgeBracket(Syntax, Output.GetLast(), true);
				// Go の複数行の並びの閉じの前の末尾のカンマ
				if(IsBroken && TrailingCommaForm(Syntax, Id, PrevChild, Child, IsBroken)) {
					Output.AppendGenerated(Syntax, GeneratedToken::ListSeparator);
				}
				if(IsScopeCloser) Output.CloseScope();
				// 文又は宣言と確定出来ない保護領域の後の閉じは，前の境界の原文の間隙を保つ（整形仕様 5.4）
				if(const SemanticBoundary *const Gap = IsBroken ? GetErrorGapBefore(Syntax, PrevChild, Child) : nullptr) {
					AppendPreservedGap(State, PrevChild, *Gap, Output);
				// 本文を控えたヒアドキュメントの開始より後の閉じは，開始行に空白を挟んで置く（行分割仕様 1.3）
				} else if(IsBroken && IsOnOpenLine(State, Child)) SpaceAt(ChildIdx, true);
				else if(IsBroken) Output.Break();
				AppendChild(State, Child, std::move(TokenPiece), Output);
				PrevChild = Child;
				continue;
			}
			if(HasPendingOpeningBreak) {
				Output.Break();
				HasPendingOpeningBreak = false;
			}
			if(IsScopeCloser) Output.CloseScope();
			// Go の折り返した並びの閉じの前の末尾のカンマ（グループの展開時だけ出す）
			if(
				!Candidates.empty() && Candidates[ChildIdx] && IsEdgeBracket(Syntax, TokenPiece.Head, false) &&
				TrailingCommaForm(Syntax, Id, PrevChild, Child, true)
			) Output.IfBroken({ GeneratedPart(Syntax, GeneratedToken::ListSeparator) });
			if(
				const bool HasBodyClauseBoundary = PrevChild != NoNode && (
					State.Contexts[PrevChild].IsOptionalBody &&
					(Syntax.Is(Child, Role::ElseKeyword) && IsIfParent || IsDoStmt && HasSingleTokenRole(State, Child, Role::KeywordWhile)) ||
					Output.IsAtClauseBoundary()
				);
				!HasBodyClauseBoundary && ChildIdx && !Output.IsEmpty() && !Output.IsAtLineStart() && !Output.HasTrailingSpace() && !(
					IsStructural && IsExprTag && ContentSeen > 1 &&
					(Syntax.IsTokenRole(Child, Role::GreaterThanToken) || Syntax.IsTokenRole(Child, Role::SelfClosingTagToken))
				)
			) {
				// 行を占めるディレクティブの後と，開始行の続きで開き本文の後の行で閉じる括弧の閉じの前は必ず改行（行分割仕様 2.3）
				// ブロックの閉じで終わらない `do` 本体と，後続の `while` の間は改行
				// ブロックの閉じで終わらない分岐本体に続く `else` は，値の `if` の展開状態に従い改行を選択
				if(
					IsRequiredLineBoundary(Output.GetLast(), TokenPiece.Head) || IsClosedAfterInheritedBody(State, Id, Child) ||
					!IsBlockClose(Syntax, Output.GetLast()) && (
						IsDoStmt && HasSingleTokenRole(State, Child, Role::KeywordWhile) || Syntax.Is(Child, Role::ElseKeyword) && IsIfParent &&
						(!Syntax.Is(Id, Role::BracedConditionalVal) || ShouldExpand && !IsArrowValBody(State, Id))
					)
				) Output.Break();
				else SpaceAt(ChildIdx, ShouldInsertSpace(State, Id, PrevChild, Child, Syntax.GetNode(Id).Facts.GetBoundaryBefore(ChildIdx)));
			}
			if(
				IsStructural && IsExprTag && ContentSeen > 1 &&
				(Syntax.IsTokenRole(Child, Role::GreaterThanToken) || Syntax.IsTokenRole(Child, Role::SelfClosingTagToken))
			) {
				// 属性を展開した開タグ又は自己閉タグの閉じのトークンの独立した行への配置
				Output.OmitSpace();
				if(!Output.IsEmpty() && !Output.IsAtLineStart()) Output.Break();
				Output.Append(std::move(TokenPiece));
				PrevChild = Child;
				continue;
			}
			// 並びの区切の間で複数の子から成る要素の内側の境界は，並びでなく要素の子のグループへ所属させる（行分割仕様 1.1）
			EnterElementGroup(State, Id, Candidates, ChildIdx, ListOutput, ElementEnd, Output);
			Output.Append(std::move(TokenPiece));
			// 括弧の対の開きの後の深さの範囲（構造の開きは改行も範囲の中へ置く）
			if(State.Contexts[Child].GetExtra().ScopeCloser < ChildCount) OpenBraceScope(ChildIdx);
			const SemanticBoundary *const Following = Node.Facts.GetBoundaryBefore(ChildIdx + 1);
			// 本文を控えたヒアドキュメントの開始より後の構造の開きの後は，開始行の続きとして折らない（行分割仕様 1.3）
			HasPendingOpeningBreak = IsStructuralOpen && !IsOnOpenLine(State, Child) && ChildIdx + 1 < ChildCount && !IsLambdaBody &&
			!(Following && Following->Kind == BoundaryKind::NoBreak);
			PrevChild = Child;
		}
		// エラー領域に接する閉じの前に原文の間隙を保ち，閉じで完了しなかったタグの中身の追加
		if(TagOuter) {
			std::swap(Output, *TagOuter);
			Output.Append(TagOuter->Finish(NoNode, State.NextGroup++));
		}
		// 尾に保つ原文の間隙
		if(const SemanticBoundary *const Tail = GetPreservedAt(Syntax, Id, ChildCount)) Output.Gap(*Tail);
		// 子を順に繋いだ要素の返戻
		co_return Output.Finish(Id, State.NextGroup++);
	}
} // namespace Core
