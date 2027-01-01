#include "Canonicalizer.hpp"
#include "BodyStructure.hpp"
#include "FormatIR.hpp"
#include "NodeId.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include "../Util/CharClass.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace Core {
	/**
	 * エラー領域の開きの括弧の数から閉じの括弧の数を引いた数の取得関数（整形仕様 5.4，7.3）
	 * エラー領域の中で閉じない開きの括弧は後の兄弟へ跨る為，呼出側は其の数だけ後の兄弟を深くし，閉じだけの領域で戻す
	 * パーサーが読み飛ばした括弧は葉に為らない為，子の間と両端の境界が記録する過不足も足す
	 * 逐語の部分木のノード数 N，境界の数 B に対し O(N + B)
	 * @param Syntax 構文モデル
	 * @param Child 子
	 * @return 開きの括弧の数から閉じの括弧の数を引いた数（エラー領域でない子は０）
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range 識別子が構文モデルの表に無い場合
	 */
	int Canonicalizer::GetErrorZoneBalance(const SyntaxModel &Syntax, const NodeId Child) {
		// エラー領域でない子の値の返戻
		if(!Syntax.Is(Child, Role::Error)) return 0;
		int Balance = 0;
		std::vector<NodeId> Stack{Child};
		while(!Stack.empty()) {
			const NodeId Id = Stack.back();
			Stack.pop_back();
			const SyntaxNode &Node = Syntax.GetNode(Id);
			if(Node.Children.empty() && Node.Lexeme.size() == 1) {
				const char Char = Node.Lexeme.front();
				Balance += IsOpenBracketChar(Char) ? 1 : IsCloseBracketChar(Char) ? -1 : 0;
			}
			for(const SemanticBoundary &Boundary : Node.Facts.GetExtra().Boundaries) Balance += Boundary.BracketBalance;
			Stack.insert(Stack.end(), Node.Children.begin(), Node.Children.end());
		}
		// 括弧の過不足の返戻
		return Balance;
	}

	/**
	 * 子の組立済の要素の追加関数
	 * 改行の後に置く子に空行の規則が記録されて居れば，其の規則と連ねた規則を先に置く
	 * 追加する子の要素数 C，連ねた空行の規則の数 R と端を取得する走査費用 Q に対し O(C + R + Q)
	 * @param State 構築中の状態
	 * @param Child 子
	 * @param Piece 子の組立済の要素
	 * @param Output 組立中の出力
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	void Canonicalizer::AppendChild(Builder &State, const NodeId Child, Built &&Piece, Emitter &Output) {
		// 子の組立済の要素の追加
		Output.ShiftErrorZoneScopes(GetErrorZoneBalance(State.Syntax, Child));
		// 子の空行の規則と，前の単位の一部としたエラー領域の行数を比べる連ねた規則の追加
		if(Output.IsAtLineStart()) for(const BlankRule *Rule = State.Contexts[Child].GetExtra().BlankBefore; Rule; Rule = Rule->Next) {
			Output.Blank(Rule->Before, Rule->After, Rule->IsForced);
		}
		Output.Append(std::move(Piece));
		// 終了
		return;
	}

	/**
	 * 文の間の境界の追加関数
	 * 改行を持たない埋込コードの中の文は，改行の有無が出力本文を変え得る為，改行に代えて文の区切と空白で分ける（整形仕様 5.2，7.2.2）
	 * O(1) と出力生成の総費用
	 * @param State 構築中の状態
	 * @param Output 出力
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::AppendStmtBreak(Builder &State, Emitter &Output) {
		// 改行を持たない埋込コードの中の文の区切の追加
		if(const EdgeItem Last = Output.GetLast(); Last.Node != NoNode && State.Contexts[Last.Node].IsInFlatCode) {
			AppendHeredocPendingSeparator(State.Syntax, Output);
			// 区切と空白で分けた場合の終了
			return;
		}
		Output.Break();
		// 終了
		return;
	}

	/**
	 * タグを閉じる境界の前の追加関数
	 * 終了の区切の前は，タグ毎に決めた改行の配置に従う（整形仕様 7.2.2）
	 * O(1)
	 * @param State 構築中の状態
	 * @param Closer タグを閉じる境界
	 * @param Output 出力
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 要素のメモリーを確保出来ない場合
	 * @throws std::length_error 要素の数が保持領域の最大長を超える場合
	 */
	void Canonicalizer::AppendCloserBoundary(Builder &State, const NodeId Closer, Emitter &Output) {
		// 配置に従う閉じの前の追加
		const uint8_t Layout = State.Contexts[Closer].ClosesCodeLayout;
		// 前のコードの行に続くコメントから始まる閉じの前は，改行を置くとコメントが独立した行に変わる為，空白とする（整形仕様 8.5.3）
		const bool CanBreak = !State.Syntax.GetNode(Closer).Facts.GetExtra().IsLineTailBoundary;
		// 開きと別の並びに在る閉じの前は，開きの後の組立のグループへ所属させる
		if(CanBreak && Layout == static_cast<uint8_t>(CodeTagLayout::Spanning)) {
			Output.Soft(" ", State.Contexts[Closer].GetExtra().ClosesCodeGroup);
		} else if(Layout == static_cast<uint8_t>(CodeTagLayout::Ranged) && !Output.IsAtLineStart()) {
			Output.AppendCodeEdge(State.Contexts[Closer].GetExtra().ClosesCodeGroup, " ", CanBreak);
		} else if(!HasBrokenForm(Layout) || !CanBreak && !Output.IsAtLineStart()) Output.Space();
		else if(!Output.IsAtLineStart()) Output.Break();
		// 終了
		return;
	}

	/**
	 * 地の文との境界の追加関数
	 * タグの開きの後と閉じの前は，タグ毎に決めた改行の配置に従う（整形仕様 7.2.2）
	 * 中身と同じグループで改行を選ぶタグは，開きの後から閉じの前迄を別の組立へ集め，閉じの前で其のグループを完了する
	 * O(1) と出力生成の総費用
	 * @param State 構築中の状態
	 * @param Prev 直前の子
	 * @param Next 次の子
	 * @param Output 出力
	 * @param Run 中身と同じグループで改行を選ぶタグの中身の組立（タグの外は無，其の組立を持たない並びは `null` で，改行を置かない）
	 * @return 境界を処理した場合は `true`
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	bool Canonicalizer::HasProcessedCodeBoundary(
		Builder &State,
		const NodeId Prev,
		const NodeId Next,
		Emitter &Output,
		std::optional<Emitter> *const Run
	) {
		// 地の文との境界の追加
		const SyntaxModel &Syntax = State.Syntax;
		// 埋込コードの境界でない場合の返戻
		if(Prev == NoNode || Output.IsEmpty()) return false;
		// 地の文へ密着する境界の返戻
		if(Syntax.Is(Prev, Role::InlineText) && !Syntax.Is(Prev, Role::CodeBoundary)) return true;
		if(Syntax.Is(Next, Role::CodeBoundary)) {
			if(Run && *Run && State.Contexts[Next].ClosesCodeLayout != static_cast<uint8_t>(CodeTagLayout::Spanning)) {
				if(Syntax.GetNode(Next).Facts.GetExtra().IsLineTailBoundary) (*Run)->Space();
				else (*Run)->Soft(" ");
				Output.Append((*Run)->Finish(NoNode, State.NextGroup++));
				Run->reset();
			} else AppendCloserBoundary(State, Next, Output);
			// コードの閉じの前を処理した事の返戻
			return true;
		}
		if(Syntax.Is(Prev, Role::CodeBoundary) || Syntax.Is(Prev, Role::CodeOpener)) {
			const uint8_t Layout = State.Contexts[Prev].OpensCodeLayout;
			const bool IsSpanning = Layout == static_cast<uint8_t>(CodeTagLayout::Spanning);
			if(Layout == static_cast<uint8_t>(CodeTagLayout::Broken)) Output.Break();
			else if(Layout != static_cast<uint8_t>(CodeTagLayout::Chosen) && !IsSpanning || !Run) Output.Space();
			else {
				Run->emplace(State);
				(*Run)->Soft(" ");
				// 閉じが開きと別の並びに在るタグは，中身の文の後で割当済のグループとして完了する
				if(IsSpanning) State.SpanningGroup = State.Contexts[Prev].GetExtra().OpensCodeGroup;
			}
			// コードの開きの後を処理した事の返戻
			return true;
		}
		// 通常の境界の返戻
		return false;
	}

	/**
	 * タグの境界が改行に為り得る配置かの判定関数
	 * 必須改行の配置と，タグの全体で改行を選ぶ配置は，境界の前後の深さの範囲を同じに置く
	 * O(1)
	 * @param Layout 境界の配置 (`CodeTagLayout`)
	 * @return 必須改行又はタグの全体で改行を選ぶ配置なら `true`
	 */
	bool Canonicalizer::HasBrokenForm(const uint8_t Layout) {
		// 改行に為り得る配置かの返戻
		return Layout == static_cast<uint8_t>(CodeTagLayout::Broken) || Layout == static_cast<uint8_t>(CodeTagLayout::Ranged);
	}

	/**
	 * 中身と同じグループで改行を選ぶタグの開きの後又は閉じの前かの判定関数
	 * 文を並べる組立が，其のタグの中身を別の組立へ集める境界かを返す（整形仕様 7.2.2）
	 * O(1)
	 * @param State 構築中の状態
	 * @param Prev 直前の子
	 * @param Next 次の子
	 * @param HasRun タグの中身の組立が在るか
	 * @return 開きの後又は組立中の閉じの前なら `true`
	 */
	bool Canonicalizer::IsChosenCodeEdge(const Builder &State, const NodeId Prev, const NodeId Next, const bool HasRun) {
		// タグの開き・閉じの照会
		const SyntaxModel &Syntax = State.Syntax;
		// 組立中のタグを閉じる境界の前かの返戻
		if(HasRun) return Syntax.Is(Next, Role::CodeBoundary);
		// タグを開く境界でない直前の子の返戻
		if(Prev == NoNode || !Syntax.Is(Prev, Role::CodeBoundary) && !Syntax.Is(Prev, Role::CodeOpener)) return false;
		const uint8_t Layout = State.Contexts[Prev].OpensCodeLayout;
		// 中身を集めるタグを開く境界の後かの返戻
		return Layout == static_cast<uint8_t>(CodeTagLayout::Chosen) || Layout == static_cast<uint8_t>(CodeTagLayout::Spanning);
	}

	/**
	 * タグを閉じる境界で始まる本体の前の追加関数
	 * 本体の先頭の境界がタグを閉じる場合，本体の前は其の終了の区切の前の位置で，改行の有無はタグの改行の配置が決める（整形仕様 7.2.2）
	 * 境界の部分木の深さ D に対し O(D)
	 * @param State 構築中の状態
	 * @param Head 本体の先頭の要素
	 * @param Output 出力
	 * @return 本体の前を追加した場合は `true`
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 要素のメモリーを確保出来ない場合
	 * @throws std::length_error 要素の数が保持領域の最大長を超える場合
	 */
	bool Canonicalizer::HasPlacedCloserBoundary(Builder &State, const EdgeItem Head, Emitter &Output) {
		// 先頭の葉からタグを閉じる境界への遡上
		const SyntaxModel &Syntax = State.Syntax;
		NodeId Edge = Head.Node != NoNode && Syntax.Is(Head.Node, Role::CodeBoundary) ? Head.Node : NoNode;
		while(
			Edge != NoNode && !State.Contexts[Edge].ClosesCodeLayout && Syntax.GetParentOf(Edge) != NoNode &&
			State.Contexts[Syntax.GetParentOf(Edge)].IsCodeTagEdge
		) Edge = Syntax.GetParentOf(Edge);
		// タグを閉じない本体の返戻
		if(Edge == NoNode || !State.Contexts[Edge].ClosesCodeLayout) return false;
		AppendCloserBoundary(State, Edge, Output);
		// 本体の前を追加した事の返戻
		return true;
	}

	/**
	 * 開きと別の並びで閉じるタグの組立の完了関数
	 * 中身の文を加えた組立を，予約したグループとして完了する（整形仕様 7.2.2）
	 * O(1) と出力生成の総費用
	 * @param State 構築中の状態
	 * @param Run 中身と同じグループで改行を選ぶタグの中身の組立
	 * @param Output 出力
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::FinishSpanningRun(Builder &State, std::optional<Emitter> &Run, Emitter &Output) {
		// 開きと別の並びで閉じるタグの組立の完了
		if(Run && State.SpanningGroup != NoGroup) {
			Output.Append(Run->Finish(NoNode, State.SpanningGroup));
			Run.reset();
			State.SpanningGroup = NoGroup;
		}
		// 終了
		return;
	}

	/**
	 * エラー領域の後又は其の先頭で閉じるタグの組立の完了関数
	 * 閉じの前はエラー領域に接する境界として原文の間隙を保った為，閉じを加える前に中身の組立を完了し，中身が改行を持てば開きの後を改行する（整形仕様 5.4，7.2.2）
	 * O(1) と出力生成の総費用
	 * @param State 構築中の状態
	 * @param Closer エラー領域の後の子，又は終了タグで始まり得るエラー領域
	 * @param Run 中身と同じグループで改行を選ぶタグの中身の組立
	 * @param Output 出力
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::FinishClosedRun(Builder &State, const NodeId Closer, std::optional<Emitter> &Run, Emitter &Output) {
		// タグを閉じる境界と，終了タグで始まるエラー領域の前での組立の完了
		if(
			Run && (State.Syntax.Is(Closer, Role::CodeBoundary) || State.Syntax.GetNode(Closer).Facts.GetExtra().DoesStartWithCodeCloser)
		) {
			Run->BreakOpening();
			Output.Append(Run->Finish(NoNode, State.NextGroup++));
			Run.reset();
		}
		// 終了
		return;
	}

	/**
	 * 入力の終わり迄続くタグの組立の完了関数
	 * 入力の終わりを其のタグの閉じの前とし，開きの後と同じグループの選択可能な境界を置いて完了する
	 * O(1) と出力生成の総費用
	 * @param State 構築中の状態
	 * @param Run 中身と同じグループで改行を選ぶタグの中身の組立
	 * @param Output 出力
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::FinishOpenEndedRun(Builder &State, std::optional<Emitter> &Run, Emitter &Output) {
		// 入力の終わり迄続くタグの組立の完了
		if(Run) {
			Run->Soft("");
			Output.Append(Run->Finish(NoNode, State.NextGroup++));
		}
		// 終了
		return;
	}

	/**
	 * 構造化の本体の組立関数（整形仕様 7.2）
	 * 直接の子と見出の部品数 C に対し O(C) と文数判定・子の組立・出力生成の総費用
	 * @param State 構築中の状態
	 * @param Id ノード
	 * @return 組立済の要素
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::BuildStructuredCore(Builder &State, const NodeId Id) {
		// 特殊な領域と平坦形の選択
		const SyntaxModel &Syntax = State.Syntax;
		const SyntaxNode &Node = Syntax.GetNode(Id);
		const RoleSet *const Roles = Node.Kind.Def ? &Node.Kind.Def->Roles : nullptr;
		// 構造化するノードの固定定義の役割の照会
		const auto Has = [Roles](const Role Wanted) -> bool {
			// 同じノードの固定定義から役割を照会する
			return Roles && Roles->test(static_cast<size_t>(Wanted));
		};
		// Ruby のヒアドキュメントの本体は終端の語が独自の行頭・行末を要する為，逐語に後続の必須改行の条件を付ける
		if(Has(Role::DeferredLiteralBody)) {
			Emitter Output(State);
			Output.Append(co_await BuildHeredocBody(State, Id));
			// 本体の返戻
			co_return Output.Finish(NoNode, NoGroup);
		}
		// トークンの葉とテキストを保つ領域の返戻
		if(Node.Children.empty() && !State.Contexts[Id].ShouldWrap) co_return BuildLeaf(State, Id);
		// 改行を許さない領域の平坦形の返戻
		if(IsUnbreakable(State, Id) || Node.Facts.TokenSpacing != TokenSpacingMode::None) co_return co_await BuildFlat(State, Id);
		// 別の宣言へ分けれる文の並びのカンマで並べる宣言（行分割仕様 3.1）の返戻
		if(Syntax.Is(Node.Parent, Role::StmtHost) && Has(Role::CommaDecl) && HasMultipleDeclarators(Syntax, Id)) if(
			const std::optional<CommaDecl> Shape = Syntax.GetCommaDeclOf(Id, false); Shape && Shape->Lists.front().Items.size() > 1 &&
			std::ranges::none_of(
				Shape->Lists.back().Items,
				// 行の終わりを要する宣言子の後にトークンが続くかの照合（宣言子の区切を同じ行へ繋げない，整形仕様 3.1）
				[&Syntax, Id](const std::vector<NodeId> &Item) -> bool {
					// 宣言の途中の行の終わりの有無の返戻
					return !Item.empty() && Syntax.DoesEndWithLineComment(Item.back()) &&
					Syntax.GetLastEdge(Item.back()).Leaf != Syntax.GetLastEdge(Id).Leaf;
				}
			) && CanSplitDecl(Syntax, *Shape, &State.NameReferences)
		// 束縛を保つ分割候補の返戻
		) co_return co_await BuildCommaDecl(State, Id, *Shape);
		// 表示の境界を持つドキュメントの返戻
		if(Has(Role::MarkupContainer)) co_return co_await BuildMarkup(State, Id);
		// タグと属性の平坦形の返戻
		if(Has(Role::MarkupSyntax)) co_return co_await BuildFlat(State, Id);
		const uint32_t ContentCount = State.Contexts[Id].ContentCount;
		// Ruby の連結文字列の独立した文への誤読を避ける平坦形の返戻
		if(Has(Role::UnbrokenStrSeq)) co_return co_await BuildFlat(State, Id);
		// 本体の展開要因の判定
		const bool HasStmtBlock = HasExpansionReason(State, Id);
		bool ShouldExpand = HasStmtBlock;
		// 本文を控えたヒアドキュメントの開始を含むコンテナーは，開始行の続きで折らない為に子の展開要因が改行に為るとは限らず，子の構造化した形の改行で決める（行分割仕様 1.3）
		if(HasStmtBlock && (Has(Role::KeywordExpandedContainer) || !State.Heredocs.empty() && State.Heredocs[Id].Begins)) {
			ShouldExpand = false;
			for(const NodeId Child : Node.Children) {
				if(!Syntax.IsNamed(Child)) continue;
				ShouldExpand = (co_await GetStructured(State, Child))->HasBreak;
				if(ShouldExpand) break;
			}
		}
		const bool IsParen = Has(Role::ValParens);
		// 展開を要しないノードの平坦形の返戻
		if(!HasStmtBlock && (Has(Role::ExprTag) || IsParen || Has(Role::TagElement))) co_return co_await BuildFlat(State, Id);
		// 展開形のコンテナー（Go の括弧式は自動のセミコロンに依る構文の崩壊を防ぐ為に汎用の経路で密着を保つ）の返戻
		if(
			ShouldExpand && (Has(Role::ExpandContainer) || Has(Role::ExpandedTypeParams)) &&
			!(Syntax.GetRules().HasAutomaticLineTerminator && IsParen)
		) co_return co_await BuildExpandedContainer(State, Id);
		// 暗黙の結果を持つ本体の子毎の配置
		if(Has(Role::ImplicitResultBody)) {
			Emitter Output(State);
			// 直前の名前付の子（エラー領域に接する境界の照会に使う）
			NodeId Prev = NoNode;
			// 中身と同じグループで改行を選ぶタグの中身の組立
			std::optional<Emitter> Run;
			for(const NodeId Child : Node.Children) {
				if(!Syntax.IsNamed(Child)) continue;
				if(Syntax.Is(Child, Role::DeferredLiteralBody)) {
					Emitter &Sink = Run ? *Run : Output;
					Sink.Append(co_await BuildHeredocBody(State, Child));
					continue;
				}
				Built Piece = co_await TakeStructured(State, Child);
				if(Piece.Head.Item == NoItem) continue;
				// 文の間か（改行を持たない埋込コードの中でも文の区切で分け，埋込コードの境界の前後は其の境界が文を区切る，整形仕様 1.2，5.2）
				const bool IsStmtGap = Prev != NoNode && !Syntax.Is(Prev, Role::CodeBoundary) && !Syntax.Is(Child, Role::CodeBoundary);
				Emitter &Sink = Run ? *Run : Output;
				// 見出の開始行の本文を持つ本体は，其の本文迄の子を開始行の続きに置く（行分割仕様 1.3）
				if(IsOnOpenLine(State, Child) && !Sink.IsEmpty()) AppendHeredocPendingSeparator(Syntax, Sink);
				else if(HasPlacedErrorGap(State, Prev, Child, Output, &Run)) {} else if(
					!Output.IsEmpty() && IsChosenCodeEdge(State, Prev, Child, Run.has_value())
				) HasProcessedCodeBoundary(State, Prev, Child, Output, &Run);
				else if(Sink.IsEmpty() || Sink.IsAtLineStart()) {} else if(IsStmtGap) AppendStmtBreak(State, Sink);
				// タグを閉じる境界の前は，タグの改行の配置に従う（整形仕様 7.2.2）
				else if(!HasPlacedCloserBoundary(State, Piece.Head, Sink)) Sink.Break();
				AppendChild(State, Child, std::move(Piece), Run ? *Run : Output);
				FinishSpanningRun(State, Run, Output);
				Prev = Child;
			}
			// 入力の終わり迄続くタグの中身の追加
			FinishOpenEndedRun(State, Run, Output);
			// 末尾のエラー領域の後の境界の追加
			AppendErrorGapAfter(State, Id, Prev, Output);
			// 子毎に改行した要素の返戻
			co_return Output.Finish(Id, NoGroup);
		}
		// 行のプリプロセッサーディレクティブを１論理行の儘で内部を折らない形で構築した結果（整形仕様 5.2，行分割仕様 1.1）の返戻
		if(Has(Role::PreprocLine)) co_return co_await BuildSealedFlat(State, Id);
		// プリプロセッサーディレクティブの条件のブロックの返戻
		if(Has(Role::Preproc)) co_return co_await BuildPreprocBlock(State, Id);
		// Ruby の節の返戻
		if(Has(Role::KeywordSection)) co_return co_await BuildKeywordSection(State, Id, false, false);
		// Ruby のブロック（閉じの語を持たず式を本体とするメソッドは，代入と同じく其の他の構文として組み立てる）の返戻
		if(Has(Role::KeywordBlock) && !(Has(Role::TailValFunction) && !State.Contexts[Id].HasKeywordClose)) {
			co_return co_await BuildKeywordBlock(State, Id);
		}
		// 名前空間の子と区切の配置
		if(Has(Role::NamespaceLike)) {
			Emitter Output(State);
			for(const NodeId Child : Node.Children) {
				if(!Syntax.IsNamed(Child) && Syntax.GetNode(Child).Lexeme.empty()) continue;
				Built Piece;
				if(Syntax.IsNamed(Child)) Piece = co_await TakeStructured(State, Child);
				else Piece = BuildLeaf(State, Child);
				// エラー領域に接する境界は，本体の規則で置く本体の前を除き，原文の間隙をコピーする（整形仕様 5.4）
				if(const SemanticBoundary *const Kept = Syntax.HasField(Child, ChildRole::Body) ? nullptr : GetErrorGapBefore(Syntax, Child)) {
					AppendPreservedGap(State, Syntax.GetPrevSibling(Child), *Kept, Output);
				} else if(!Output.IsEmpty() && !Output.IsAtLineStart()) {
					// 文末の区切（PHP の `namespace A\B;` 等）は直前の名前へ密着
					// 子が自分の深さで改行を置く場合は，其の前に親の深さの改行を重ねない
					if(IsRequiredLineBoundary(Output.GetLast(), Piece.Head)) {
						if(Piece.Head.Kind != FormatItemKind::HardBreak) Output.Break();
					} else if(
						!Syntax.IsTokenRole(Child, Role::StmtTerminatorToken) && !Syntax.IsTokenRole(Child, Role::CommaToken) &&
						!Output.HasTrailingSpace()
					) Output.Space();
				}
				Output.Append(std::move(Piece));
			}
			// 名前空間の要素の返戻
			co_return Output.Finish(Id, NoGroup);
		}
		// 透過する親，インデントした本体と，波括弧の無い本体ラッパーの文の配置
		if(Has(Role::Transparent) || Has(Role::IndentedBody) || Has(Role::BodyWrapper) && !Syntax.IsBracedBody(Id)) {
			Emitter Output(State);
			bool IsAfterLabel = false;
			NodeId Prev = NoNode;
			std::optional<Emitter> Run;
			for(const NodeId Child : Node.Children) {
				const bool IsNamed = Syntax.IsNamed(Child);
				// 文の区切の `;` 以外の無名の子も文其の物
				if(!IsNamed && !Syntax.Is(Child, Role::EmptyStmt) && Syntax.IsTokenRole(Child, Role::StmtTerminatorToken)) continue;
				// 後送本文が持つ先頭の改行を使い，文字列の値へ改行を足さない
				if(Syntax.Is(Child, Role::DeferredLiteralBody)) {
					Emitter &Sink = Run ? *Run : Output;
					Sink.Append(co_await BuildHeredocBody(State, Child));
					IsAfterLabel = false;
					Prev = Child;
					continue;
				}
				Built Piece;
				if(IsNamed) Piece = co_await TakeStructured(State, Child);
				else Piece = BuildLeaf(State, Child);
				if(Piece.Head.Item == NoItem) continue;
				if(!Output.IsEmpty()) {
					if(
						HasPlacedErrorGap(State, Prev, Child, Output, &Run) || HasProcessedCodeBoundary(State, Prev, Child, Output, &Run)
					// 見出の開始行の本文を持つ本体は，其の本文迄の子を開始行の続きに置く（行分割仕様 1.3）
					) {} else if(IsOnOpenLine(State, Child)) AppendHeredocPendingSeparator(Syntax, Run ? *Run : Output);
					else if(IsAfterLabel || Syntax.IsAny(Prev, {Role::Annotation, Role::AttributeDecl})) {
						// 前置の指定と文を空白で分け，空文の終端は直前の指定へ付ける
						if(!Syntax.Is(Child, Role::EmptyStmt)) (Run ? *Run : Output).Space();
					} else AppendStmtSeparator(State, Prev, Child, Piece.Head, Run ? *Run : Output);
				}
				AppendChild(State, Child, std::move(Piece), Run ? *Run : Output);
				FinishSpanningRun(State, Run, Output);
				IsAfterLabel = Syntax.Is(Child, Role::PrefixLabel) || IsAfterLabel && Syntax.Is(Child, Role::TransparentLabelPrefix);
				Prev = Child;
			}
			// 入力の終わり迄続くタグの中身の追加
			FinishOpenEndedRun(State, Run, Output);
			// 末尾のエラー領域の後の境界の追加
			AppendErrorGapAfter(State, Id, Prev, Output);
			// 透過する親の文を分けた要素の返戻
			co_return Output.Finish(Id, NoGroup);
		}
		// 継続括弧を選べる式の平坦形の返戻
		if(Has(Role::ContinuationExpr)) co_return co_await BuildFlat(State, Id);
		if(Node.Children.size() < 2) {
			if(ContentCount == 1) {
				Emitter Output(State);
				Output.Append(co_await TakeStructured(State, Node.Children.front()));
				// 唯一の子で組み立てた要素の返戻
				co_return Output.Finish(Id, NoGroup);
			}
			// 構造の展開の要らないノードの平坦形の返戻
			co_return co_await BuildFlat(State, Id);
		}
		// 文の役割を持つ内容子の無いノードの平坦形の返戻
		if(!ContentCount) co_return co_await BuildFlat(State, Id);
		if(Has(Role::ClosureBlock)) {
			bool HasMulti = false;
			for(const NodeId Child : Node.Children) {
				HasMulti =
				HasMulti || Syntax.IsNamed(Child) && Syntax.Is(Child, Role::AmbiguousBodyContainer) && GetBodyStmtCount(State, Child) > 1;
			}
			// 単一の本体の Ruby のブロックの平坦形の返戻
			if(!HasMulti) co_return co_await BuildFlat(State, Id);
		}
		// 汎用の構造化の返戻
		co_return co_await BuildGenericStructure(
			State,
			Id,
			HasStmtBlock,
			ShouldExpand,
			Has(Role::ThenSection) || Has(Role::IterationSection) || Has(Role::Else) || Has(Role::EnsureSection) || Has(Role::RescueSection)
		);
	}

	/**
	 * ノードの空行の規則を共有領域へ記録する関数
	 * 既存の規則は同じ位置で更新し，初めて記録するノードだけ領域を使う
	 * 償却 O(1)
	 * @param State 構築中の状態
	 * @param Id 空行の規則を持つノード
	 * @param Rule 此のノードの前に置く空行の規則
	 * @throws std::bad_alloc 規則の共有領域を確保出来ない場合
	 * @throws std::length_error 規則の数が共有領域の最大長を超える場合
	 */
	void Canonicalizer::StoreBlankRule(Builder &State, const NodeId Id, const BlankRule Rule) {
		// 子に対応する空行規則の保存
		if(BlankRule *&Stored = EditContext(State, Id).BlankBefore; Stored) *Stored = Rule;
		else {
			State.BlankRules.push_back(Rule);
			Stored = &State.BlankRules.back();
		}
		// 終了
		return;
	}

	/**
	 * 子の前の原文の間隙を保つ境界が改行を持たないかの判定関数（整形仕様 5.4）
	 * 間隙のテキスト長 B に対し O(B)
	 * @param Syntax 構文モデル
	 * @param Child 子
	 * @return 原文の間隙を保つ境界が在り，其の間隙が改行を持たなければ `true`
	 * @throws std::out_of_range 識別子が構文モデルの表に無い場合
	 */
	bool Canonicalizer::IsSameLineGap(const SyntaxModel &Syntax, const NodeId Child) {
		const SemanticBoundary *const Preserved = GetPreservedBefore(Syntax, Child);
		// 前の子と同じ行に続く保持する境界かの返戻
		return Preserved && Preserved->Gap.find('\n') == std::string::npos;
	}

	/**
	 * 境界の間隙が改行の前に読み飛ばした字（行継続等）を挟み，前のトークンと同じ行に続くかの判定関数（整形仕様 5.4）
	 * 間隙のテキスト長 B に対し O(B)
	 * @param Boundary 保持する境界
	 * @return 間隙の空白でない最初の字が改行でなければ `true`
	 */
	bool Canonicalizer::ContinuesLine(const SemanticBoundary &Boundary) {
		const size_t First = Boundary.Gap.find_first_not_of(" \t\r\f\v");
		// 改行の前の読み飛ばした字の有無の返戻
		return First != std::string::npos && Boundary.Gap[First] != '\n';
	}

	/**
	 * エラー領域の括弧が開いた本体に対する子の位置の取得関数（整形仕様 5.4，7.3）
	 * エラー領域で開き後のエラー領域で閉じる括弧の内側は，見出を読めない構文の本体とし，制御構文・返戻・式の文を持つ物を文を並べる本体とする
	 * 呼出だけの文は，宣言へ展開するマクロとも読める為，文を並べる本体の根拠としない
	 * 子の数 C，エラー領域の部分木のノード数 N と間隙の長さの和 G，括弧の過不足の総数 D に対し O(C + N + G + D)
	 * @param Syntax 構文モデル
	 * @param Children 同じ並びの子
	 * @return 子毎の位置（エラー領域を持たない並びは空）
	 * @throws std::bad_alloc 作業列又は結果のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列又は結果が保持領域の最大長を超える場合
	 * @throws std::out_of_range 識別子が構文モデルの表に無い場合
	 */
	std::vector<Canonicalizer::ErrorBodyPos> Canonicalizer::LocateErrorBodies(
		const SyntaxModel &Syntax,
		const std::vector<NodeId> &Children
	) {
		std::vector<ErrorBodyPos> Positions;
		const bool HasError = std::ranges::any_of(
			Children,
			[&Syntax](const NodeId Child) -> bool {
				// エラー領域かの返戻
				return Syntax.Is(Child, Role::Error);
			}
		);
		// エラー領域を持たない並びの返戻
		if(!HasError) return Positions;
		// エラー領域が開いた本体
		struct Body {
			size_t Opener; // 開きの括弧を持つ子の番号
			std::vector<size_t> Members{}; // 直接の内側の子の番号
			bool HasStmt = false; // 文だけが並ぶ位置の構文を持つか
		};
		std::vector<Body> Bodies;
		Positions.resize(Children.size());
		for(size_t Idx = 0; Idx < Children.size(); ++Idx) {
			const NodeId Child = Children[Idx];
			int Balance = GetErrorZoneBalance(Syntax, Child);
			// 閉じた本体の子の位置の確定（閉じない本体の子は，本体の中に在る事を確定出来ない）
			for(; Balance < 0 && !Bodies.empty(); ++Balance) {
				Positions[Bodies.back().Opener].IsOpener = Positions[Idx].IsCloser = true;
				if(Bodies.back().HasStmt) for(const size_t Member : Bodies.back().Members) Positions[Member].IsInStmts = true;
				Bodies.pop_back();
			}
			if(!Bodies.empty()) {
				const NodeId Expr = Syntax.GetNamedChild(Child, 0);
				Bodies.back().Members.push_back(Idx);
				Bodies.back().HasStmt = Bodies.back().HasStmt || Syntax.Is(Child, Role::Control) || Syntax.Is(Child, Role::ReturnOrThrow) ||
				Syntax.Is(Child, Role::ExprStmt) && !Syntax.Is(Expr, Role::CallNode) && !Syntax.Is(Expr, Role::MacroCall);
			}
			for(; Balance > 0; --Balance) Bodies.push_back({Idx});
		}
		// 子毎の位置の返戻
		return Positions;
	}

	/**
	 * 空行の規則の収集関数（整形仕様 7.3）
	 * 最上位と型のメンバーの並びで，構造種別の違い・複数行の宣言・裸のブロックの後に空行を置く規則を，後の宣言（前置のアノテーションが有れば其の先頭）へ記録する
	 * 前の宣言と同じ行で続くエラー領域は前の単位の一部とし，其の行数を比べる規則を同じ位置へ連ねる
	 * エラー領域の括弧が開いた本体の端と，其の本体に並ぶ文の間は，宣言の間でない為に規則を記録しない
	 * 辿る子の総数 V に対し O(V)
	 * @param State 構築中の状態
	 * @param Container メンバーの並びのコンテナー
	 * @param IsRootCall 根の並びか（裸の波括弧の中の解析断片を読み飛ばす）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	void Canonicalizer::CollectBlankRules(Builder &State, const NodeId Container, const bool IsRootCall) {
		// ネストの宣言列を辿る作業枠の準備
		const SyntaxModel &Syntax = State.Syntax;
		// メンバーの空行を集める作業枠
		struct Frame {
			NodeId Container;
			bool IsRootCall;
			std::vector<NodeId> Children{};
			std::vector<ErrorBodyPos> ErrorBodies{}; // エラー領域の括弧が開いた本体に対する子毎の位置（エラー領域を持たなければ空）
			size_t Next = 0;
			NodeId PendingClose = NoNode; // 条件付ディレクティブの終端の空行を記録するノード
			bool IsReady = false;
			bool HasPrev = false;
			bool IsPendingBlock = false; // 裸のブロックの後に空行を置くか
			bool IsAfterCodeBoundary = false; // コードのタグの境界直後か
			bool IsPrevForced = false; // 直前の項目が必須の複数行か
			bool IsBodyBranch = false; // 定義の本体を選ぶ条件付前処理の枝か
			bool IsPrevBody = false; // 直前の項目が定義の本体か
			bool IsPendingBody = false; // 終端の空行を待つ条件付前処理が定義の本体か
			uint32_t PrevBlankKey = 0; // 直前の宣言の空行比較の値
			NodeId Prev = NoNode;
			NodeId FirstAttach = NoNode; // 次の実体へ付く前置項目の先頭
			uint32_t BraceDepth = 0; // 根の解析断片の裸の波括弧の深さ
			std::vector<NodeId> Tails{}; // 直前の宣言と同じ行で続き，其の単位の一部としたエラー領域
		};
		std::vector<Frame> Stack;
		// 文・宣言の空行は要素の並びの内部へ登録しない
		if(
			Syntax.GetNode(Container).Facts.TokenSpacing == TokenSpacingMode::None && !Syntax.Is(Container, Role::MarkupContainer) && !(
				State.Contexts[Container].IsMemberSequence && !State.Contexts[Container].HasStatementBody &&
				!State.Contexts[Container].HasAccessSection
			) && !State.Contexts[Container].HasBlankRules
		) {
			State.Contexts[Container].HasBlankRules = true;
			Stack.push_back({Container, IsRootCall});
		}
		while(!Stack.empty()) {
			Frame &Cur = Stack.back();
			// 列挙の宣言部を含む子の並びの取得
			if(!Cur.IsReady) {
				Cur.IsReady = true;
				for(const NodeId Child : Syntax.GetChildrenOf(Cur.Container)) {
					if(Syntax.Is(Child, Role::EnumBodyDecls)) {
						const std::span<const NodeId> Inner = Syntax.GetChildrenOf(Child);
						Cur.Children.insert(Cur.Children.end(), Inner.begin(), Inner.end());
					} else Cur.Children.push_back(Child);
				}
				Cur.ErrorBodies = LocateErrorBodies(Syntax, Cur.Children);
			}
			if(Cur.PendingClose != NoNode) {
				// 条件付ディレクティブの終端の空行の記録
				const NodeId Child = Cur.PendingClose;
				Cur.PendingClose = NoNode;
				if(Syntax.Is(Child, Role::PreprocConditional) && !std::exchange(Cur.IsPrevBody, Cur.IsPendingBody)) {
					if(const uint32_t Count = Syntax.GetChildCount(Child); Count) {
						StoreBlankRule(State, Syntax.GetChild(Child, Count - 1), {NoNode, NoNode, true});
					}
				}
			}
			// 完了した作業枠の除去と次の子の取得（本体を選ぶ枝の末尾が本体かを外側の終端の空行へ伝える）
			if(Cur.Next == Cur.Children.size()) {
				const bool IsPrevBody = Cur.IsBodyBranch && Cur.IsPrevBody;
				Stack.pop_back();
				if(!Stack.empty()) Stack.back().IsPrevBody = IsPrevBody;
				continue;
			}
			const ErrorBodyPos ErrorBody = Cur.ErrorBodies.empty() ? ErrorBodyPos{} : Cur.ErrorBodies[Cur.Next];
			const NodeId Child = Cur.Children[Cur.Next++];
			bool &HasPrev = Cur.HasPrev, &IsPendingBlock = Cur.IsPendingBlock, &IsAfterCodeBoundary = Cur.IsAfterCodeBoundary;
			bool &IsPrevForced = Cur.IsPrevForced;
			uint32_t &PrevBlankKey = Cur.PrevBlankKey;
			NodeId &Prev = Cur.Prev, &FirstAttach = Cur.FirstAttach;
			uint32_t &BraceDepth = Cur.BraceDepth;
			const bool IsRootCall = Cur.IsRootCall;
			// 定義の本体を選ぶ枝の見出の後の宣言を終える区切は，本体と同じく定義の一部とする
			if(
				Syntax.IsTokenRole(Child, Role::StmtTerminatorToken) &&
				BodyStructure::IsBodyPart(Syntax, Child, Cur.IsBodyBranch, HasPrev ? Prev : NoNode, Cur.IsPrevBody)
			) {
				HasPrev = Cur.IsPrevBody = true;
				Prev = Child;
				PrevBlankKey = Syntax.GetNode(Child).Facts.BlankKey;
				continue;
			}
			if(!Syntax.IsNamed(Child) && (!IsRootCall || !Syntax.Is(Child, Role::EmptyStmt))) {
				// 裸の波括弧の中に在る解析断片は最上位の空行の対象から除く
				if(IsRootCall && Syntax.IsTokenRole(Child, Role::OpeningBraceToken)) ++BraceDepth;
				else if(IsRootCall && Syntax.IsTokenRole(Child, Role::ClosingBraceToken) && BraceDepth && !--BraceDepth) IsPendingBlock = true;
				continue;
			}
			// 前置のアノテーション・文のラベル・前置の語の断片と次の実体の項目は空行無で連ねる
			if(Syntax.IsAny(Child, {Role::AttachPrefix, Role::PrefixLabel, Role::StmtLabel}) || Syntax.IsLeadingErrorFragment(Child)) {
				if(FirstAttach == NoNode) FirstAttach = Child;
				continue;
			}
			// 直前のプロパティーに属する Kotlin のアクセサーは空行無の続きとし，後の項目との間を複数行の後として扱う
			if(HasPrev && Syntax.Is(Child, Role::AttachedAccessor)) {
				IsPrevForced = true;
				continue;
			}
			// 空行比較の値を持たない（コードのテキストの無い）エラー領域は其の境界の一部とし，空行の規則を記録しない
			// 正規化が残した空文は前の単位の一部とし空行の規則を記録しないが，行末で終わるディレクティブ・其の見出の後の空文は次の行の構文であり，条件の無い枝 (`#else`) の最初の本体と同じく独立した行の構文とする
			if(
				IsRootCall && BraceDepth || IsEmptyStmt(Syntax, Child) &&
				!(HasPrev && (BodyStructure::IsHeaderField(Syntax, Prev) || BodyStructure::IsDirective(Syntax, Prev))) ||
				Syntax.Is(Child, Role::Error) && !Syntax.GetNode(Child).Facts.BlankKey || Syntax.Is(Child, Role::OuterText)
			) continue;
			// 前の単位と同じ行で原文の間隙を保って続くエラー領域は其の単位の一部とし，後の宣言との空行で其の行数も比べる
			if(HasPrev && Syntax.IsErrorFragment(Child) && IsSameLineGap(Syntax, Child)) {
				Cur.Tails.push_back(Child);
				HasPrev = !ErrorBody.IsOpener;
				continue;
			}
			// 定義の本体を選ぶ枝の見出の後の本体（本体の前の部品に続く本体を含む）と，本体の直後の枝の見出は，定義の一部として空行の規則を記録しない
			const uint32_t BlankKey = Syntax.GetNode(Child).Facts.BlankKey;
			// 見出の後の部品を条件付前処理で選ぶ定義 (`int f() ⏎ #ifdef A ⏎ M() ⏎ #endif ⏎ {`) の，条件付前処理の後の本体も，同じ定義の部品である
			const bool IsBody = BodyStructure::IsBodyPart(Syntax, Child, Cur.IsBodyBranch, HasPrev ? Prev : NoNode, Cur.IsPrevBody) ||
			HasPrev && Syntax.Is(Child, Role::StmtHost) &&
			Syntax.Is(Syntax.GetFieldChild(Prev, ChildRole::Body), Role::DirectiveBlankBoundary);
			// 読みが分かれる境界は，構造種別を比較せず，投影が記録した空行の有無に従う（整形仕様 2.1，3.1）
			const SemanticBoundary *const Kept = GetPreservedBefore(Syntax, Child);
			const bool IsInnerBreak = Kept && Kept->Src == PreservedSrc::HiddenContent;
			// 同行ラベルは対象の行数を増やさない
			const bool HasPrefixLine = FirstAttach != NoNode && !Syntax.Is(FirstAttach, Role::PrefixLabel);
			// 前後の宣言の構造に従う空行の規則の記録
			if(
				const bool IsInlineTextEdge = Syntax.Is(Child, Role::InlineText) || Syntax.Is(Child, Role::CodeOpener) || IsAfterCodeBoundary ||
				Syntax.GetNode(Child).Facts.GetExtra().DoesStartWithCodeCloser;
				HasPrev && !ErrorBody.IsCloser && !ErrorBody.IsInStmts && !IsInlineTextEdge && !IsBody && !IsInnerBreak &&
				!(Cur.IsPrevBody && Syntax.Is(Child, Role::DirectiveBlankBoundary)) && (
					!State.Contexts[Cur.Container].IsMemberSequence || State.Contexts[Cur.Container].HasStatementBody ||
					Syntax.Is(Prev, Role::AccessSection) || Syntax.Is(Child, Role::AccessSection)
				)
			) {
				// 独立した行の前置項目を持つ宣言は，前置項目と合わせた構文単位が複数行に亘る
				// 条件付コンパイルの終端と次の開始は，夫々が属する複数行の構文を区切る
				const bool IsBranchBoundary = Syntax.Is(Prev, Role::HardLineDirective) && Syntax.Is(Child, Role::HardLineDirective) &&
				Syntax.IsTokenRole(Syntax.GetChild(Prev, 0), Role::CloserToken) &&
				Syntax.IsTokenRole(Syntax.GetChild(Child, 0), Role::PreprocDirectiveOpen);
				// 後の兄弟がヒアドキュメントの本文の文は，本文と合わせて複数行に亘る
				const bool HasFollowingBody = Syntax.Is(Syntax.GetNextNamedSibling(Child), Role::HeredocBody);
				const NodeId Lead = FirstAttach == NoNode ? Child : FirstAttach;
				BlankRule Rule{
					Prev,
					Child,
					PrevBlankKey != BlankKey || IsPendingBlock || IsPrevForced || HasPrefixLine || IsBranchBoundary || HasFollowingBody ||
					Syntax.GetNode(Lead).Facts.GetExtra().HasSplitBlank
				};
				// 構造種別は前の宣言と比べ，前の単位の一部としたエラー領域は行数だけを比べる
				for(size_t Idx = Cur.Tails.size(); Idx--;) {
					State.BlankRules.push_back({Cur.Tails[Idx], Child, false, Rule.Next});
					Rule.Next = &State.BlankRules.back();
				}
				StoreBlankRule(State, Lead, Rule);
			}
			Cur.Tails.clear();
			IsPrevForced = HasPrefixLine;
			FirstAttach = NoNode;
			IsPendingBlock = false;
			HasPrev = !ErrorBody.IsOpener; // 開いた本体の最初の子は，前の宣言を持たない
			// タグの境界と地の文は宣言間の空行の比較対象としない
			IsAfterCodeBoundary =
			Syntax.Is(Child, Role::CodeBoundary) || Syntax.Is(Child, Role::CodeOpener) || Syntax.Is(Child, Role::InlineText);
			// 後の宣言とは，保護本文の末尾の宣言の構造種別で比べる
			const uint32_t TrailBlankKey = Syntax.GetNode(Child).Facts.GetExtra().TrailBlankKey;
			PrevBlankKey = TrailBlankKey ? TrailBlankKey : BlankKey;
			Prev = Child;
			Cur.IsPrevBody = IsBody;
			// 本体を条件付前処理で選ぶ定義の其の条件付前処理と，本体を選ぶ枝の代替の枝・本体の位置の条件付前処理は，本体を選ぶ枝として辿る
			const NodeId Body = Syntax.GetFieldChild(Child, ChildRole::Body);
			if(
				const NodeId Branch = Body != NoNode && Syntax.Is(Body, Role::DirectiveBlankBoundary) ? Body : Child;
				Syntax.Is(Branch, Role::DirectiveBlankBoundary)
			) {
				const bool IsBodyBranch = BodyStructure::IsBodyBranch(Syntax, Branch, Cur.IsBodyBranch, IsBody);
				// `#else` の最初の本体の文の前の空行
				if(!IsBodyBranch && Syntax.Is(Branch, Role::PreprocElse)) {
					if(const NodeId FirstBody = Syntax.GetNamedChild(Branch, 0); FirstBody != NoNode) {
						StoreBlankRule(State, FirstBody, {NoNode, NoNode, true});
					}
				}
				Cur.PendingClose = Branch;
				Cur.IsPendingBody = IsBody;
				if(!Syntax.Is(Branch, Role::MarkupContainer) && !State.Contexts[Branch].HasBlankRules) {
					State.Contexts[Branch].HasBlankRules = true;
					Stack.push_back({.Container = Branch, .IsRootCall = false, .IsBodyBranch = IsBodyBranch});
				}
			}
		}
		// 終了
		return;
	}

	/**
	 * 構造化の組立関数（整形仕様 7.2）
	 * 本体の文の数・宣言の構造・子の必須展開から幅に依らない改行を決め，其れ以外の子は平坦形で繋ぐ
	 * 全体が本文を控えたヒアドキュメントの開始行の続きに在る部分木と，改行を持たない埋込コードの中で完結する部分木は平坦形にする
	 * 平坦化する部分木のノード数 N に対し O(N) と各ノードの平坦形又は構造化の組立の総費用
	 * @param State 構築中の状態
	 * @param Id ノード
	 * @return 組立済の要素
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::BuildStructured(Builder &State, const NodeId Id) {
		// 全体が本文を控えた開始行の続きに在る部分木（行分割仕様 1.3）と，改行を持たない埋込コードの中で完結する部分木の平坦形（何れの組立の経路でも内部を折らず，改行に代わる空白で条件・節の後の区切を落とさない，整形仕様 2.1，5.2）の返戻
		if(IsWithinOpenLine(State, Id) || State.Contexts[Id].IsSealedFlatCode) return BuildSealedFlat(State, Id);
		// 構造化した形の返戻
		return BuildStructuredCore(State, Id);
	}
} // namespace Core
