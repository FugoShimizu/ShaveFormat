#include "Canonicalizer.hpp"
#include "BodyStructure.hpp"
#include "FormatIR.hpp"
#include "NodeId.hpp"
#include "SignatureExtractor.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include "../Util/CharClass.hpp"
#include "../Util/LayoutTypes.hpp"
#include "../Util/ParserAllocator.hpp"
#include <algorithm>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Core {
	/**
	 * 稀な作業記録の取得関数
	 * @return 所有する記録又は変更不能な既定値
	 */
	const Canonicalizer::NodeCtxExtra &Canonicalizer::NodeCtx::GetExtra() const {
		static constexpr NodeCtxExtra Empty;
		// 所有する記録又は変更不能な既定値の返戻
		return Extra ? *Extra : Empty;
	}

	/**
	 * 共有領域からノードの作業記録を取得する関数
	 * 償却 O(1)，記録の位置は構築の終了迄不変
	 * @param State 記録を纏めて所有する構築状態
	 * @param Id 作業記録を持つノード
	 * @return 此のノードだけが使う作業記録
	 * @throws std::bad_alloc 記録のブロックを確保出来ない場合
	 * @throws std::length_error 記録の要素数が上限を超える場合
	 */
	Canonicalizer::NodeCtxExtra &Canonicalizer::EditContext(Builder &State, const NodeId Id) {
		NodeCtxExtra *&Extra = State.Contexts[Id].Extra;
		if(!Extra) Extra = &State.ContextExtras.emplace_back();
		// 共有領域に保持した記録の返戻
		return *Extra;
	}

	/**
	 * コンストラクター（文脈のフラグを既定値にする）
	 */
	Canonicalizer::NodeCtx::NodeCtx() noexcept : IsMemberSequence(false),
	HasStatementBody(false),
	HasAccessSection(false),
	HasKeywordClose(false),
	HasBlankRules(false),
	IsSpacingTokenKnown(false),
	HasSpacingTokenLookup(false),
	HasPreceding(false),
	HasFollowing(false),
	IsLeadingParenType(false),
	HasBraceOpen(false),
	HasBraceClose(false),
	HasParenOpen(false),
	HasColon(false),
	HasDirectError(false),
	HasErrorChild(false),
	HasRenderedChild(false),
	HasElseChild(false),
	HasElseGrandchild(false),
	HasExceptionChild(false),
	ShouldWrap(false),
	IsAnnotation(false),
	IsTypeUnion(false),
	IsOptionalBody(false),
	IsBareBody(false),
	HasFollowingClause(false),
	IsArrowVal(false),
	IsInFlatCode(false),
	IsSealedFlatCode(false),
	ContinuesFlatCode(false),
	HasCodeBoundaryLeaf(false),
	HasBrokenCodeEdge(false),
	IsCodeTagEdge(false),
	IsInBody(false),
	OpensCodeLayout(0),
	ClosesCodeLayout(0) {
		// 終了
		return;
	}

	/**
	 * 所有者の空き列へフレームを戻す関数
	 * 平均 O(1)，追加の確保無
	 * @param Buffer 使い終えたフレーム
	 */
	void Canonicalizer::FramePool::Release(void *const Buffer) noexcept {
		// 所有者の空き列へのフレームの返却
		Header *const Block = static_cast<Header *>(Buffer) - 1, *&First = *Block->FreeList;
		Block->Next = First;
		First = Block;
		// 終了
		return;
	}

	/**
	 * 同じサイズのフレームを再使用する確保関数
	 * サイズの種類数 S と確保済のフレーム数 F に対し平均償却 O(1)，列の伸長時 O(F)，追加領域 O(S + F)
	 * @param Size 必要なフレームのバイト数
	 * @return 所有者の解放迄有効なフレーム
	 * @throws std::bad_alloc フレーム又は管理用のメモリーを確保出来ない場合
	 * @throws std::length_error 管理用の列の要素数が上限を超える場合
	 */
	void *Canonicalizer::FramePool::Allocate(const size_t Size) {
		// 再使用するフレームの取得
		Header *&First = Free[Size];
		if(First) {
			Header *const Block = First;
			First = Block->Next;
			// 同じサイズの解放済のフレームの返戻
			return Block + 1;
		}
		Header *const Block = ::new (::operator new(Size + sizeof(Header))) Header{nullptr, &First};
		try {
			Blocks.push_back(Block);
		} catch(...) {
			::operator delete(Block);
			throw;
		}
		// 新規に確保したフレームの返戻
		return Block + 1;
	}

	/**
	 * デストラクター（此の構築のフレームを全て解放する）
	 * 新規に確保したフレーム数 F に対し O(F)
	 */
	Canonicalizer::FramePool::~FramePool() {
		// 確保済フレームの解放
		for(Header *const Block : Blocks) ::operator delete(Block);
		// 終了
		return;
	}

	/**
	 * 完了した組立を作業列から外す関数
	 * @tparam Promise 完了した組立の状態の型
	 * @param Completed 完了した組立（待つ側が所有する）
	 */
	template<class Promise> void Canonicalizer::FinalPause::await_suspend(
		const std::coroutine_handle<Promise> Completed
	) const noexcept {
		// 完了した組立の作業列からの除去
		Completed.promise().Work->pop_back();
		// 終了
		return;
	}

	/**
	 * 開始前の中断関数（作業列から再開する迄始めない）
	 * @tparam Val 組立の結果の型
	 * @return 常に中断するマーカー
	 */
	template<class Val> std::suspend_always Canonicalizer::PendingPromise<Val>::initial_suspend() const noexcept {
		// 中断の返戻
		return {};
	}

	/**
	 * 完了後の中断関数（待つ側が結果を受け取る迄状態を残す）
	 * @tparam Val 組立の結果の型
	 * @return 常に中断するマーカー
	 */
	template<class Val> Canonicalizer::FinalPause Canonicalizer::PendingPromise<Val>::final_suspend() const noexcept {
		// 完了した組立を除いて中断するマーカーの返戻
		return {};
	}

	/**
	 * 結果の格納関数
	 * @tparam Val 組立の結果の型
	 * @param Completed 組立の結果
	 */
	template<class Val> void Canonicalizer::PendingPromise<Val>::return_value(Val Completed) {
		// 結果の格納
		Result.emplace(std::move(Completed));
		// 終了
		return;
	}

	/**
	 * 送出した例外の格納関数（待つ側で送出し直す）
	 * @tparam Val 組立の結果の型
	 */
	template<class Val> void Canonicalizer::PendingPromise<Val>::unhandled_exception() noexcept {
		// 送出した例外の格納
		Error = std::current_exception();
		// 終了
		return;
	}

	/**
	 * 破棄済のフレームを作業領域へ戻す関数
	 * 平均 O(1)
	 * @tparam Val 組立の結果の型
	 * @param Buffer 破棄したフレーム（戻す先はフレームのヘッダーに記録済）
	 */
	template<class Val> void Canonicalizer::PendingPromise<Val>::operator delete(void *const Buffer) noexcept {
		// フレームの作業領域への返却
		FramePool::Release(Buffer);
		// 終了
		return;
	}

	/**
	 * コンストラクター（組立の状態を所有する）
	 * @tparam Val 組立の結果の型
	 * @param Started 組立の状態
	 */
	template<class Val> Canonicalizer::Pending<Val>::Pending(const std::coroutine_handle<PendingPromise<Val>> Started) :
	Handle(Started) {
		// 終了
		return;
	}

	/**
	 * 待つ前に完了して居るかの判定関数
	 * @tparam Val 組立の結果の型
	 * @return 常に `false`（組立は作業列から再開する）
	 */
	template<class Val> bool Canonicalizer::Pending<Val>::await_ready() const noexcept {
		// 未完了の返戻
		return false;
	}

	/**
	 * 待つ側を中断して此の組立を作業列へ積む関数
	 * 作業列の長さ K に対し償却 O(1)，領域の伸長時 O(K)
	 * @tparam Val 組立の結果の型
	 * @param Waiting 待つ側の組立（作業列で此の組立の下に残り，完了後に再開する）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	template<class Val> void Canonicalizer::Pending<Val>::await_suspend(
		[[maybe_unused]] const std::coroutine_handle<> Waiting
	) const {
		// 待つ側の中断と此の組立の作業列への登録
		Handle.promise().Work->push_back(Handle);
		// 終了
		return;
	}

	/**
	 * 結果の取出関数
	 * @tparam Val 組立の結果の型
	 * @return 組立の結果
	 * @throws std::exception 組立中に送出した例外を其の儘送出し直す
	 */
	template<class Val> Val Canonicalizer::Pending<Val>::await_resume() {
		// 組立中に送出した例外の送出直
		if(Handle.promise().Error) std::rethrow_exception(Handle.promise().Error);
		// 結果の返戻
		return std::move(*Handle.promise().Result);
	}

	/**
	 * 作業列の実行関数（整形仕様 10.2）
	 * 此の組立を作業列へ積み，列が空に為る迄最後の組立を再開する
	 * 完了した組立を除き，其の下で待つ側を次に再開する
	 * 組立の数 K に対し O(K) 回の再開（呼出の段数はネストの段数に依らず一定）
	 * @tparam Val 組立の結果の型
	 * @return 此の組立の結果
	 * @throws std::exception 組立中に送出した例外を其の儘送出し直す
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	template<class Val> Val Canonicalizer::Pending<Val>::Run() {
		// 作業列の実行
		std::vector<std::coroutine_handle<>> &Work = *Handle.promise().Work;
		Work.push_back(Handle);
		while(!Work.empty()) {
			const std::coroutine_handle<> Top = Work.back();
			Top.resume();
		}
		// 結果の返戻
		return await_resume();
	}

	/**
	 * ムーブコンストラクター
	 * @tparam Val 組立の結果の型
	 * @param Other 所有を移す組立
	 */
	template<class Val> Canonicalizer::Pending<Val>::Pending(Pending &&Other) noexcept : Handle(std::exchange(Other.Handle, {})) {
		// 終了
		return;
	}

	/**
	 * デストラクター（組立の状態を解放する）
	 * @tparam Val 組立の結果の型
	 */
	template<class Val> Canonicalizer::Pending<Val>::~Pending() {
		// デストラクター
		if(Handle) Handle.destroy();
		// 終了
		return;
	}

	/**
	 * 組立の取得関数
	 * @tparam Val 組立の結果の型
	 * @return 此の状態を持つ組立
	 */
	template<class Val> Canonicalizer::Pending<Val> Canonicalizer::PendingPromise<Val>::get_return_object() {
		// 組立の返戻
		return Pending<Val>(std::coroutine_handle<PendingPromise>::from_promise(*this));
	}

	// 組立の状態と結果型の組立は，メンバーの関数テンプレートを除く全てのメンバーを実体化する
	template struct Canonicalizer::PendingPromise<Canonicalizer::Built>; // 結果型の組立の状態の実体化
	template class Canonicalizer::Pending<Canonicalizer::Built>; // 結果型の組立の実体化

	template void Canonicalizer::FinalPause::await_suspend(
		const std::coroutine_handle<Canonicalizer::PendingPromise<Canonicalizer::Built>> Completed
	) const noexcept; // 完了した組立の除去の実体化

	template struct Canonicalizer::PendingPromise<const Canonicalizer::Built *>; // 結果の参照の組立の状態の実体化

	template Canonicalizer::Pending<const Canonicalizer::Built *>::Pending(
		const std::coroutine_handle<Canonicalizer::PendingPromise<const Canonicalizer::Built *>> Started
	); // 状態の所有の実体化

	template Canonicalizer::Pending<const Canonicalizer::Built *>::Pending(
		Canonicalizer::Pending<const Canonicalizer::Built *> &&Other
	) noexcept; // 所有の移動の実体化

	template Canonicalizer::Pending<const Canonicalizer::Built *>::~Pending(); // 状態の解放の実体化
	template bool Canonicalizer::Pending<const Canonicalizer::Built *>::await_ready() const noexcept; // 未完了の判定の実体化
	template void Canonicalizer::Pending<const Canonicalizer::Built *>::await_suspend(const std::coroutine_handle<> Waiting) const; // 組立の登録の実体化
	template const Canonicalizer::Built *Canonicalizer::Pending<const Canonicalizer::Built *>::await_resume(); // 結果の取出の実体化

	template void Canonicalizer::FinalPause::await_suspend(
		const std::coroutine_handle<Canonicalizer::PendingPromise<const Canonicalizer::Built *>> Completed
	) const noexcept; // 完了した組立の除去の実体化

	/**
	 * 語で区切る節の独立した候補境界の追加関数
	 * 生成する固定数の要素に対し O(1)
	 * @param State 構築中の状態
	 * @param Output 節を並べる出力
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	void Canonicalizer::AppendKeywordBoundary(Builder &State, Emitter &Output) {
		// 語で区切る節の独立した候補境界の追加
		if(Output.GetLast().ShouldBreakAfter) {
			Output.Break();
			// 後送の終端に必須境界を置いた場合の終了
			return;
		}
		// 封止した開始行と，改行を持たない埋込コードの中（改行の有無が出力本文を変え得る，整形仕様 5.2）の境界
		if(State.NoBreakDepth || Output.GetLast().Node != NoNode && State.Contexts[Output.GetLast().Node].IsInFlatCode) {
			Output.Space();
			// 封止した開始行の境界の終了
			return;
		}
		Emitter Boundary(State);
		Boundary.Soft(" ");
		Output.Append(Boundary.Finish(NoNode, State.NextGroup++));
		// 終了
		return;
	}

	/**
	 * 後の語・式を呑む見出（例外の並び・パターン）の節かの判定関数
	 * O(1)
	 * @param Syntax 読取専用の期待構文
	 * @param Id 節
	 * @return 例外の並び又はパターンを見出に持つ節か
	 * @throws std::out_of_range ノードの識別子がノード表に無い場合
	 */
	bool Canonicalizer::IsAbsorbingSection(const SyntaxModel &Syntax, const NodeId Id) {
		// 例外の並び又はパターンを見出に持つ節かの返戻
		return Syntax.Is(Id, Role::ExceptionSection) || Syntax.Is(Id, Role::PatternSection);
	}

	/**
	 * 同じ行で続く本体の前の，見出を終える区切 `;` の要否の判定関数（整形仕様 6.5.2）
	 * 名前・式で終わる見出 (`class K`, `class K < B`, `class << x`, `def m a`) の後では，修飾子と同じ語等で始まる本体を見出の続きとして読む
	 * 子の数 C に対し O(C)
	 * @param Syntax 読取専用の期待構文
	 * @param Id 本体の所有者
	 * @return `;` を要するか
	 * @throws std::out_of_range ノードの識別子がノード表に無い場合
	 */
	bool Canonicalizer::NeedsHeaderSeparator(const SyntaxModel &Syntax, const NodeId Id) {
		// 閉じの語の前でも区切を要する見出と，仮引数を持たず名前で終わる見出の返戻
		return Syntax.ShouldSeparateBeforeClose(Id) ||
		Syntax.GetFieldChild(Id, ChildRole::Name) != NoNode && Syntax.GetFieldChild(Id, ChildRole::Params) == NoNode;
	}

	/**
	 * 同じ行で続く２つの要素の間の文の区切 `;` の要否の判定関数（整形仕様 6.2，6.5.2）
	 * 文・式の後に文又は修飾子・照合の演算子と同じ語で始まる節 (`rescue`, `in`) が続く所だけに要する
	 * 節の見出を終える `then` と，名前・式で終わる見出 (`NeedsHeaderSeparator`) の後は呼出側が扱う
	 * 左の節の子の数 C に対し O(C)
	 * @param Syntax 読取専用の期待構文
	 * @param Left 左の要素（文又は節で，構文を始める語の直後なら `NoNode`）
	 * @param Right 右の要素
	 * @param IsLeftHeader 左が `Left` の節の見出だけか（節の本体の最初の文の前）
	 * @return `;` を要するか
	 * @throws std::out_of_range ノードの識別子がノード表に無い場合
	 */
	bool Canonicalizer::NeedsStmtSeparator(
		const SyntaxModel &Syntax,
		const NodeId Left,
		const NodeId Right,
		const bool IsLeftHeader
	) {
		// 語で区切る節かの判定
		const auto IsSection = [&Syntax](const NodeId Node) -> bool {
			// 文の並びでない語で区切る節かの返戻
			return Syntax.Is(Node, Role::KeywordSection) && !Syntax.Is(Node, Role::StmtSeq);
		};
		// 構文を始める語の直後と見出だけの節の後の返戻（節の見出は節の組立が `then` 又は改行で終える，整形仕様 7.2.1）
		if(
			Left == NoNode || IsSection(Left) && (
				IsLeftHeader || std::ranges::none_of(
					Syntax.GetChildrenOf(Left),
					[&Syntax](const NodeId Each) -> bool {
						// 見出の部品でない名前付の子かの返戻
						return Syntax.IsNamed(Each) && !BodyStructure::IsHeaderField(Syntax, Each);
					}
				)
			)
		) return false;
		// 文・式の後の返戻（節の前は修飾子・照合の演算子と同じ語の節だけ）
		return !IsSection(Right) || IsAbsorbingSection(Syntax, Right);
	}

	/**
	 * 語で区切る節の組立関数
	 * 直接の子数 C に対し O(C) と子の組立・本体の文数判定・出力生成の総費用
	 * @param State 構築中の状態
	 * @param Id 節
	 * @param HasLeadingBoundary 節の前の境界を此の節へ所属させるか
	 * @param ShouldBreakBefore 節の前を必須改行にするか
	 * @return 見出と本体を組み立てた要素
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::BuildKeywordSection(
		Builder &State,
		const NodeId Id,
		const bool HasLeadingBoundary,
		const bool ShouldBreakBefore
	) {
		// 節の展開要因と条件の区切の準備
		const SyntaxModel &Syntax = State.Syntax;
		Emitter Output(State), Sections(State);
		const bool IsTransparent = Syntax.Is(Id, Role::TransparentSection), IsConditional = Syntax.Is(Id, Role::CondSection);
		// 後の語・式を呑む見出（例外の並び・パターン）の節と，同じ行の続きの前で見出を `then` で終える節（条件・パターン・例外の並び，整形仕様 7.2.1）
		const bool IsAbsorbingHeader = IsAbsorbingSection(Syntax, Id), HasThenHeader = IsConditional || IsAbsorbingHeader;
		// 例外本体の `else` は分岐の単一文本体と異なり，`rescue`，`ensure` と同じ展開形へ揃える
		const NodeId Parent = Syntax.GetParentOf(Id);
		const bool IsExceptionAlternative =
		Syntax.Is(Id, Role::Else) && (Syntax.Is(Parent, Role::ExplicitKeywordBody) || Syntax.Is(Parent, Role::StmtSeq));
		const bool IsForced = Syntax.Is(Id, Role::ExceptionSection) || Syntax.Is(Id, Role::FinalSection) || IsExceptionAlternative;
		// 見出を先頭の改行で終える本文
		const NodeId HeaderBody = GetHeaderEndingBody(State, Id);
		// 此の節の式のグループを先に確定し，後続節は別のグループとして基準順位を左から与える
		// 前の見出の開始行の本文を持つ節（行分割仕様 1.3）と，改行を持たない埋込コードの中で続く節（整形仕様 5.2）は，節の前の境界を同じ行の続きに置く
		if(HasLeadingBoundary) {
			if(State.NoBreakDepth || IsOnOpenLine(State, Id) || State.Contexts[Id].ContinuesFlatCode) {
				if(NeedsStmtSeparator(Syntax, Syntax.GetPrevNamedSibling(Id), Id, false)) {
					Output.AppendGenerated(Syntax, GeneratedToken::StmtTerminator);
				}
				Output.Space();
			} else if(ShouldBreakBefore || Output.IsInFlatCode()) Output.Break(); // 改行を持たない埋込コードの中の改行は空白に為る
			else Output.Soft(" ");
		}
		// 本体のエラーは，後の閉じの語・節と同じ行へ寄せると読みが変わり得る為，本体を展開する（整形仕様 5.4）
		const auto IsMultiBody = [&State, &Syntax](const NodeId Body) -> bool {
			// ２つ以上の文又はエラーを持つ本体かの返戻
			return GetBodyStmtCount(State, Body) > 1 || Syntax.GetNode(Body).Facts.Has(ConstraintKind::ContainsError);
		};
		bool IsMulti = IsForced || !IsConditional && IsMultiBody(Id);
		for(const NodeId Child : Syntax.GetChildrenOf(Id)) if(Syntax.Is(Child, Role::StmtSeq)) IsMulti = IsMulti || IsMultiBody(Child);
		// 見出と本体の順次配置
		bool HasBody = false, HasBodyStmt = false, IsScope = false, HasExpandedTail = IsMulti, IsAfterBoundary = false;
		const std::pmr::vector<bool> IsCandidate = BreakBoundaries(State, Id);
		// 直前の本体の子と，中身と同じグループで改行を選ぶタグの中身の組立
		NodeId PrevBody = NoNode;
		std::optional<Emitter> Run;
		for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
			if(!Syntax.IsNamed(Child)) {
				if(IsTransparent || Syntax.IsTokenRole(Child, Role::StmtTerminatorToken)) continue;
				if(!Output.IsEmpty() && !Output.IsAtLineStart() && !Output.HasTrailingSpace() && !Syntax.IsTokenRole(Child, Role::CommaToken)) {
					Output.Space();
				}
				Output.Append(BuildLeaf(State, Child));
				continue;
			}
			if(!IsTransparent && Syntax.Is(Child, Role::KeywordSection) && !Syntax.Is(Child, Role::StmtSeq)) {
				if(IsScope) {
					Output.CloseScope();
					IsScope = false;
				}
				if(IsConditional && !HasBody) Output.AppendGenerated(Syntax, Word::CondThen, true);
				const bool ShouldSeparate = IsMulti || Output.GetLast().ShouldBreakAfter || Syntax.Is(Child, Role::ExceptionSection) ||
				Syntax.Is(Child, Role::FinalSection);
				Sections.Append(Output.Finish(NoNode, State.NextGroup++));
				Output = Emitter(State);
				Built Section = co_await BuildKeywordSection(State, Child, true, ShouldSeparate);
				HasExpandedTail = Section.HasExpandedKeywordTail;
				Output.Append(std::move(Section));
				HasBody = true;
				continue;
			}
			if(Syntax.Is(Child, Role::DeferredLiteralBody)) {
				// 見出を終える本文は，本文で始まる本体と同じく本体の始まりとし，本体の範囲を開いて本体を展開する（行分割仕様 1.3，整形仕様 7.3）
				if(Child == HeaderBody) {
					Output.OpenScope();
					IsScope = HasBody = IsMulti = true;
				}
				Emitter &Sink = Run ? *Run : Output;
				Sink.Append(co_await BuildHeredocBody(State, Child));
				continue;
			}
			const bool IsBody = IsTransparent || !BodyStructure::IsHeaderField(Syntax, Child);
			// ヒアドキュメントの本文を控えた開始行の続きと，改行を持たない埋込コードの中は折らず，本文で始まる子は開始行の続きを持たない（行分割仕様 1.3，整形仕様 5.2）
			const bool IsOpenLine = IsContentOnOpenLine(State, Child) || State.Contexts[Child].ContinuesFlatCode;
			Built Piece = co_await TakeStructured(State, Child);
			if(Piece.Head.Item == NoItem) continue;
			IsMulti = IsMulti || IsBody && (Piece.Head.ShouldBreakBefore || Piece.HasBreak);
			HasExpandedTail = HasExpandedTail || IsMulti;
			if(HasPlacedErrorGap(State, PrevBody, Child, Output, &Run)) {} else if(IsBody && !IsTransparent) {
				if(!IsScope) {
					Output.OpenScope();
					IsScope = true;
				}
				// 埋込コードの境界で始まる本体は其の境界が文を区切る為，条件の後に区切の語を要しない（整形仕様 5.2，7.2.1）
				const bool IsBoundaryBody = Piece.Head.Node != NoNode && Syntax.Is(Piece.Head.Node, Role::CodeBoundary);
				// 見出を終える語・区切を自分で持つエラー領域で始まる本体は，同じ物を要しない（整形仕様 5.4）
				const bool HasHeaderEnd = Piece.Head.Node != NoNode && Syntax.GetNode(Piece.Head.Node).Facts.GetExtra().DoesStartWithHeaderEnd;
				// ２つ目以降の文の前は文の区切とし，改行を置かない形でも文を繋がない（埋込コードの境界の前後は其の境界が文を区切る）
				const bool IsStmtGap = HasBodyStmt && !IsAfterBoundary && !IsBoundaryBody;
				if(!State.NoBreakDepth && IsChosenCodeEdge(State, PrevBody, Child, Run.has_value())) {
					HasProcessedCodeBoundary(State, PrevBody, Child, Output, &Run);
				} else if(Run) {
					if(IsStmtGap) AppendStmtBreak(State, *Run);
					else if(!HasPlacedCloserBoundary(State, Piece.Head, *Run)) Run->Break();
				} else if((State.NoBreakDepth || IsOpenLine) && HasHeaderEnd) {
					if(ShouldInsertSpace(State, Id, Syntax.GetPrevSibling(Child), Child, GetPreservedBefore(Syntax, Child))) Output.Space();
				} else if(State.NoBreakDepth || IsOpenLine) {
					if(HasThenHeader && !IsBoundaryBody && !HasBody) Output.AppendGenerated(Syntax, Word::CondThen, true, true);
					else if(NeedsStmtSeparator(Syntax, IsStmtGap ? PrevBody : HasBody ? NoNode : Id, Child, !IsStmtGap)) {
						AppendHeredocPendingSeparator(Syntax, Output);
					} else Output.Space();
				// タグを閉じる境界で始まる本体の前は，タグの改行の配置に従う（整形仕様 7.2.2）
				} else if(HasPlacedCloserBoundary(State, Piece.Head, Output)) {} else if(!StartsWithDeferredBody(Syntax, Child)) {
					// 本文で始まらない本体の前の改行・語・区切（本文で始まる本体は本文の先頭の改行が開始行を終える為，見出を終える語・区切を置かない，整形仕様 6.5.2）
					if(IsMulti) {
						if(IsConditional && HasTrailingOpenRange(State, Syntax.GetFieldChild(Id, ChildRole::Pattern))) {
							Output.AppendGenerated(Syntax, Word::CondThen, true);
						}
						if(IsStmtGap) AppendStmtBreak(State, Output);
						else Output.Break();
					} else if(IsConditional && !IsBoundaryBody) Output.AppendGenerated(Syntax, Word::CondThen, true, true);
					else Output.Space();
				// 本文で始まる本体の前で見出が本文に終えれない（終端の無い範囲で終わる）時は，区切を本文の先頭の改行の前に置く（整形仕様 6.5.2）
				} else if(HasThenHeader && HeaderBody == NoNode) Output.AppendGenerated(Syntax, Word::CondThen, true);
			} else if(!Output.IsEmpty()) {
				if(IsTransparent && (IsOpenLine || State.NoBreakDepth)) AppendHeredocPendingSeparator(Syntax, Run ? *Run : Output);
				else if(IsTransparent && IsChosenCodeEdge(State, PrevBody, Child, Run.has_value())) {
					HasProcessedCodeBoundary(State, PrevBody, Child, Output, &Run);
				} else if(Run) {
					// タグを閉じる境界の前は，タグの改行の配置に従う（整形仕様 7.2.2）
					if(HasPlacedCloserBoundary(State, Piece.Head, *Run)) {} else if(
						IsAfterBoundary || Piece.Head.Node != NoNode && Syntax.Is(Piece.Head.Node, Role::CodeBoundary)
					) Run->Break();
					else AppendStmtBreak(State, *Run);
				// タグを閉じる境界の前は，タグの改行の配置に従う（整形仕様 7.2.2）
				} else if(HasPlacedCloserBoundary(State, Piece.Head, Output)) {} else if(IsTransparent && IsMulti) {
					// 埋込コードの境界の前後は其の境界が文を区切り，其の他の文の間は改行を持たない埋込コードの中でも文の区切で分ける
					if(IsAfterBoundary || Piece.Head.Node != NoNode && Syntax.Is(Piece.Head.Node, Role::CodeBoundary)) Output.Break();
					else AppendStmtBreak(State, Output);
				} else if(!IsCandidate.empty() && IsCandidate[Syntax.GetNode(Child).Idx]) Output.Soft(" ");
				else Output.Space();
			}
			IsAfterBoundary = Piece.Tail.Node != NoNode && Syntax.Is(Piece.Tail.Node, Role::CodeBoundary);
			AppendChild(State, Child, std::move(Piece), Run ? *Run : Output);
			FinishSpanningRun(State, Run, Output);
			HasBody = HasBody || IsBody;
			HasBodyStmt = HasBodyStmt || IsBody && !IsTransparent;
			if(IsBody) PrevBody = Child;
		}
		// 入力の終わり迄続くタグの中身の追加
		FinishOpenEndedRun(State, Run, Output);
		if(IsScope) Output.CloseScope();
		// 本体の無い見出を終える語は，見出の後に同じ行で続く物が在る時だけ置く（行分割仕様 1.3，整形仕様 6.5.2，7.2.1）
		// 見出の後の本文は其の先頭の改行が見出を終え，後の語を呑む見出は開始行の続きでなければ親の置く必須改行が終える
		// 節の後のエラー領域の間隙が原文の語・区切を持つ時は，其れが見出を終える（整形仕様 5.4）
		const SemanticBoundary *const After = GetErrorGapBefore(Syntax, Syntax.GetNextSibling(Id));
		const bool IsHeaderEnded = HeaderBody != NoNode || IsAbsorbingHeader && !State.NoBreakDepth && !IsOpenAfter(State, Id) ||
		After && After->Gap.find_first_not_of(" \t\r\n") != std::string::npos;
		if(HasThenHeader && !HasBody && !IsHeaderEnded) Output.AppendGenerated(Syntax, Word::CondThen, true);
		Built Result;
		if(Sections.IsEmpty()) Result = Output.Finish(Id, State.NextGroup++);
		else {
			Sections.Append(Output.Finish(NoNode, State.NextGroup++));
			Result = Sections.Finish(Id, NoGroup);
		}
		Result.HasBreak = Result.HasBreak || IsForced && !State.NoBreakDepth;
		Result.HasExpandedKeywordTail = HasExpandedTail && !State.NoBreakDepth;
		// 節の要素の返戻
		co_return Result;
	}

	/**
	 * 埋込コードのタグ毎に，開きの後と閉じの前の改行の配置を決める関数（整形仕様 5.2，7.2.2）
	 * 中身の改行の有無が出力本文を変えるタグとコードの無いタグは原文の有無に従い，其の他は中身の文の数と配置の選択に従う
	 * 開き・中身・閉じが同じ文の並びの子のタグは，中身と同じグループで改行を選び，其の他は通常の配置で行を成す物の数で決める
	 * ノード数 N に対し O(N)
	 * @param State 構築中の状態
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	void Canonicalizer::PrepareCodeTags(Builder &State) {
		// タグの開き・閉じと中身の文の走査
		const SyntaxModel &Syntax = State.Syntax;
		const NodeId Root = Syntax.GetRoot();
		// １つのタグ
		struct CodeTag {
			NodeId Opener = NoNode; // 開く境界
			NodeId Closer = NoNode; // 閉じる境界（入力の終わり迄続くタグは無）
			NodeId StmtParent = NoNode; // 中身の文の親（文の無いタグは無）
			uint32_t StmtCount = 0; // 中身で始まる文の数
			uint32_t LineCount = 0; // 中身の文と，文の並びを閉じる語・括弧の数（通常の配置で各々が行を成す物）
			bool HasSharedParent = true; // 中身の文が同じ親を持つか
			bool HasDefinition = false; // 中身で始まるドキュメント化対象の定義の有無
			bool HasClauseCode = false; // 中身の文と閉じの語・括弧の他に，文の終端でないコードを持つか
		};
		std::vector<CodeTag> Tags;
		// 文を並べる組立が開きと閉じの間の配置を選べる親か
		const auto CanChoose = [&Syntax, Root](const NodeId Parent) -> bool {
			// 根と，暗黙の結果を持つ本体・語で区切る節・囲む本体・`:` で開く本体・分岐の節・透過する親・インデントした本体として文を並べる親かの返戻
			return Parent == Root || Syntax.Is(Parent, Role::ImplicitResultBody) || Syntax.Is(Parent, Role::KeywordSection) ||
			Syntax.Is(Parent, Role::DelimitedBody) || Syntax.Is(Parent, Role::ColonBodyHost) || Syntax.Is(Parent, Role::SwitchBody) ||
			Syntax.Is(Parent, Role::SectionHeader) ||
			(Syntax.Is(Parent, Role::Transparent) || Syntax.Is(Parent, Role::IndentedBody)) && !Syntax.Is(Parent, Role::Preproc) &&
			!Syntax.Is(Parent, Role::KeywordBlock) && !Syntax.Is(Parent, Role::NamespaceLike) && !Syntax.Is(Parent, Role::StmtSeq);
		};
		// 文を並べる親か
		const auto IsStmtParent = [&Syntax, Root](const NodeId Parent) -> bool {
			// 文の並びを持つ親（語の節・ブロック・分岐の節の文の並びを含み，括弧・式展開の中の文は其れを含む文の一部とする）かの返戻
			return Parent == Root || Syntax.Is(Parent, Role::Transparent) || Syntax.Is(Parent, Role::IndentedBody) ||
			Syntax.Is(Parent, Role::StmtSeq) && !Syntax.Is(Parent, Role::Interpolation) || Syntax.Is(Parent, Role::TransparentSection) ||
			Syntax.Is(Parent, Role::DelimitedBody) || Syntax.Is(Parent, Role::SwitchBody) || Syntax.Is(Parent, Role::SectionHeader) ||
			Syntax.Is(Parent, Role::DelimitedStmtSeq) && (Syntax.Is(Parent, Role::KeywordSection) || Syntax.Is(Parent, Role::KeywordBlock));
		};
		// ２つ以上の文を持つ本体か（タグを区切るだけの境界は文に数えない）
		const auto HasMultipleStmts = [&Syntax](const NodeId Parent) -> bool {
			uint32_t Count = 0;
			for(const NodeId Child : Syntax.GetChildrenOf(Parent)) {
				if(!Syntax.IsNamed(Child) || Syntax.GetNode(Child).Facts.GetExtra().IsSilentBoundary) continue;
				// ２つ目の文を持つ事の返戻
				if(++Count > 1) return true;
			}
			// ２つ以上の文を持たない事の返戻
			return false;
		};
		// 走査するノードと，其れを含む文を数えたタグの番号（無ければ最大値）
		std::vector<std::pair<NodeId, uint32_t>> Pending{{Root, std::numeric_limits<uint32_t>::max()}};
		while(!Pending.empty()) {
			const auto [Id, StmtTag] = Pending.back();
			Pending.pop_back();
			// 子が含まれる文を数えたタグの番号
			uint32_t ChildStmtTag = StmtTag;
			// 境界は前のタグを閉じて次のタグを開き，其の子孫を境界の一部とする
			if(Syntax.Is(Id, Role::CodeBoundary) || Syntax.Is(Id, Role::CodeOpener)) {
				if(!Tags.empty() && Tags.back().Closer == NoNode && Syntax.Is(Id, Role::CodeBoundary)) Tags.back().Closer = Id;
				// 後にコードを開かない境界（コメントタグの前の地の文）は，タグを閉じるだけとする
				if(!Syntax.Is(Id, Role::CodeBoundary) || Syntax.Is(Id, Role::EmbeddedOpeningBoundary)) Tags.push_back({Id});
				std::vector<NodeId> Parts{Id};
				while(!Parts.empty()) {
					const NodeId Part = Parts.back();
					Parts.pop_back();
					State.Contexts[Part].IsCodeTagEdge = true;
					for(const NodeId Child : Syntax.GetChildrenOf(Part)) Parts.push_back(Child);
				}
				continue;
			}
			// 開いたタグの中で始まる文と，行を成す閉じの語・括弧の数え上げ
			if(
				const NodeId Parent = Id == Root ? NoNode : Syntax.GetParentOf(Id);
				!Tags.empty() && Tags.back().Closer == NoNode && Parent != NoNode
			) {
				CodeTag &Current = Tags.back();
				const uint32_t CurrentTag = static_cast<uint32_t>(Tags.size() - 1);
				// 見出と同じ親に並ぶ `:` の本体の文は，本体の中で開いたタグで数える
				const bool IsStmt =
				IsStmtParent(Parent) || Syntax.Is(Parent, Role::ColonBodyHost) && Syntax.GetParentOf(Current.Opener) == Parent;
				if(
					Syntax.IsNamed(Id) && IsStmt && !Syntax.Is(Id, Role::InlineText) && !Syntax.Is(Id, Role::OuterText) &&
					!BodyStructure::IsHeaderField(Syntax, Id)
				) {
					// 同じタグで数えた文の中の単一文の本体は，分岐の節と其の文を除き，其の文の行に置ける為に行を成さない（整形仕様 7.2.1）
					if(
						StmtTag != CurrentTag || Syntax.Is(Id, Role::SectionHeader) || Syntax.Is(Parent, Role::SectionHeader) ||
						HasMultipleStmts(Parent)
					) {
						if(!Current.StmtCount) Current.StmtParent = Parent;
						Current.HasSharedParent = Current.HasSharedParent && Current.StmtParent == Parent;
						Current.HasDefinition = Current.HasDefinition || SignatureExtractor::GetDocumentationFact(Syntax, Id).IsDocumentable;
						++Current.StmtCount;
						++Current.LineCount;
					}
					ChildStmtTag = CurrentTag;
				} else if(
					!Syntax.IsNamed(Id) && (
						Syntax.Is(Id, Role::CloserWord) || IsStmtParent(Parent) && Syntax.IsTokenRole(Id, Role::ClosingBraceToken) &&
						!Syntax.IsTokenRole(Syntax.GetPrevSibling(Id), Role::OpeningBraceToken)
					)
				) ++Current.LineCount;
				else if(!Syntax.GetLexemeOf(Id).empty() && !Syntax.IsTokenRole(Id, Role::StmtTerminatorToken)) Current.HasClauseCode = true;
			}
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
			for(size_t Idx = Children.size(); Idx--;) Pending.push_back({Children[Idx], ChildStmtTag});
		}
		// タグ毎の改行の配置の決定
		for(const CodeTag &Found : Tags) {
			NodeCtx &Opener = State.Contexts[Found.Opener];
			const NodeId Parent = Syntax.GetParentOf(Found.Opener);
			// ドキュメント化対象の定義の開始を独立したコード行へ置く配置の選択
			CodeTagLayout Layout = CodeTagLayout::Flat;
			if(Syntax.Is(Found.Opener, Role::FlatCodeOpener)) Layout = CodeTagLayout::Flat;
			else if(
				Found.HasDefinition || Found.Closer == NoNode && !Found.StmtCount && !Found.LineCount && !Found.HasClauseCode ||
				Syntax.GetNode(Found.Opener).Facts.GetExtra().HasBrokenCode
			) Layout = CodeTagLayout::Broken;
			else if(Found.StmtCount && Found.HasSharedParent && Found.StmtParent == Parent && CanChoose(Parent)) {
				// 閉じが開きと別の並びに在る（中身の最後の文の内側で閉じるか，開きの在る本体の後で閉じる）タグは，中身の文を包むグループで改行を選ぶ
				// 入力の終わり迄続くタグは，根の並びの終わりで閉じるとする
				if((Found.Closer == NoNode ? Root : Syntax.GetParentOf(Found.Closer)) == Parent) Layout = CodeTagLayout::Chosen;
				else Layout = Found.Closer != NoNode && Found.LineCount < 2 ? CodeTagLayout::Spanning : CodeTagLayout::Broken;
			} else if(Found.LineCount > 1) Layout = CodeTagLayout::Broken;
			// 中身が開き又は閉じと別の構文に跨る其の他のタグは，タグの全体が１行に収まるかで改行を選ぶ
			else if(Found.LineCount || Found.HasClauseCode) Layout = CodeTagLayout::Ranged;
			Opener.OpensCodeLayout = static_cast<uint8_t>(Layout);
			if(Found.Closer != NoNode) State.Contexts[Found.Closer].ClosesCodeLayout = static_cast<uint8_t>(Layout);
			// 開きの後と閉じの前を所属させるグループの割当
			if(Layout == CodeTagLayout::Ranged || Layout == CodeTagLayout::Spanning) {
				const uint32_t Group = State.NextGroup++;
				EditContext(State, Found.Opener).OpensCodeGroup = Group;
				if(Found.Closer == NoNode) State.OpenEndedGroup = Group;
				else EditContext(State, Found.Closer).ClosesCodeGroup = Group;
			}
		}
		// 終了
		return;
	}

	/**
	 * 子列の共有要約と外側の継続を対応付ける関数
	 * ノード数 N と子列の長さ L に対し O(N + L)
	 * @param State 構築中の状態
	 * @throws std::bad_alloc ノードの要約又は作業列を確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	void Canonicalizer::PrepareContexts(Builder &State) {
		// 子列の共有要約と外側の継続の対応付
		const SyntaxModel &Syntax = State.Syntax;
		const NodeId Root = Syntax.GetRoot();
		State.Contexts.resize(Syntax.GetNodeCount());
		// タグの境界を持つ時だけ文書順に辿り，タグの配置を子から親へ継ぐ
		bool HasCodeTags = false;
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) if(Syntax.Is(Id, Role::CodeBoundary) || Syntax.Is(Id, Role::CodeOpener)) {
			HasCodeTags = true;
			PrepareCodeTags(State);
			break;
		}
		std::vector<bool> IsTypeOperand(Syntax.GetNodeCount());
		const bool HasErrors = Syntax.GetNode(Root).Facts.Has(ConstraintKind::ContainsError);
		if(Syntax.GetRules().HasDeferredLiteralBodies) State.Heredocs.resize(Syntax.GetNodeCount());
		// ノードの後行走査の準備
		// 子の確定した要約を親へ１度継ぎ，子数・トークンの端・補間と節の判定を同じ走査で集める
		std::vector<uint32_t> Opens; // 完了した親毎に再使用する括弧の作業列
		NodeId Current = Root;
		bool IsEntering = true, IsFlatCode = false, IsAfterFlatLeaf = false;
		uint32_t OpenHeredocs = 0; // 文書順で現在より前に開き本文が未だ無いヒアドキュメントの数
		// 構文の接続は変わらない為，既存の親・兄弟位置を使って同じ後行順を辿る
		while(true) {
			const SyntaxNode &Node = Syntax.GetNode(Current);
			const std::span<const NodeId> Children = Node.Children;
			// 本文は其の最初のトークンで来た事にし，本文の中のノードは本文を控えた開始行の続きに数えない
			if(IsEntering && !State.Heredocs.empty()) {
				State.Heredocs[Current].OpenBefore = OpenHeredocs;
				// 開始を保護本文が持つ本文は，数えた開始に対応しない
				if(OpenHeredocs && IsRole(Node.Kind.Def, Role::DeferredLiteralBody)) --OpenHeredocs;
			}
			if(IsEntering && !Children.empty()) {
				Current = Children.front();
				continue;
			}
			const NodeId Id = Current;
			NodeCtx &Ctx = State.Contexts[Id];
			const RoleSet *const Roles = Node.Kind.Def ? &Node.Kind.Def->Roles : nullptr;
			// 現在のノードの固定定義の役割の照会
			const auto Has = [Roles](const Role Wanted) -> bool {
				// 同じノードの固定定義から役割を照会する
				return Roles && Roles->test(static_cast<size_t>(Wanted));
			};
			const std::string_view Lexeme = Node.Lexeme;
			if(HasCodeTags) {
				// 埋込コードのタグを開く境界は次の境界迄のコードの改行の有無を定め，其の間の葉と，最後の葉が其の間に在る部分木は其の有無を継ぐ（整形仕様 5.2，7.2.2）
				// 境界を含まず，最初の葉の前が改行を持たない埋込コードの中に在る部分木は，其のコードの中で完結する
				if(Children.empty()) {
					Ctx.IsSealedFlatCode = IsFlatCode && !Ctx.IsCodeTagEdge;
					Ctx.ContinuesFlatCode = Ctx.IsSealedFlatCode && IsAfterFlatLeaf;
					IsAfterFlatLeaf = Ctx.IsSealedFlatCode;
					Ctx.HasCodeBoundaryLeaf = Ctx.IsCodeTagEdge;
				} else {
					Ctx.HasCodeBoundaryLeaf = std::ranges::any_of(
						Children,
						[&State](const NodeId Child) -> bool {
							// 境界の葉を含む子かの返戻
							return State.Contexts[Child].HasCodeBoundaryLeaf;
						}
					);
					Ctx.IsSealedFlatCode = !Ctx.HasCodeBoundaryLeaf && State.Contexts[Children.front()].IsSealedFlatCode;
					Ctx.ContinuesFlatCode = State.Contexts[Children.front()].ContinuesFlatCode;
				}
				// 改行を持ち得るタグの境界を含む部分木は，平坦形で其の改行を表せない（整形仕様 7.2.2）
				Ctx.HasBrokenCodeEdge = HasBrokenForm(Ctx.OpensCodeLayout) || HasBrokenForm(Ctx.ClosesCodeLayout) ||
				Ctx.ClosesCodeLayout == static_cast<uint8_t>(CodeTagLayout::Spanning) || std::ranges::any_of(
					Children,
					[&State](const NodeId Child) -> bool {
						// 改行を持ち得るタグの境界を含む子かの返戻
						return State.Contexts[Child].HasBrokenCodeEdge;
					}
				);
				if(Ctx.OpensCodeLayout != static_cast<uint8_t>(CodeTagLayout::None)) {
					IsFlatCode = Ctx.OpensCodeLayout == static_cast<uint8_t>(CodeTagLayout::Flat);
					// コメントタグで分けた境界は，タグを開く最後の葉も其のタグの改行の有無を継ぐ
					for(NodeId Last = Id; !Syntax.GetChildrenOf(Last).empty();) {
						Last = Syntax.GetChildrenOf(Last).back();
						State.Contexts[Last].IsInFlatCode = IsFlatCode;
					}
				}
				Ctx.IsInFlatCode = IsFlatCode;
			}
			if(!Lexeme.empty()) {
				Ctx.FirstEdge = {Id, static_cast<unsigned char>(Lexeme.front())};
				Ctx.LastEdge = {Id, static_cast<unsigned char>(Lexeme.back())};
			}
			Ctx.SingleToken = Lexeme.empty() ? NoNode : Id;
			bool IsSingleToken = true;
			const bool NeedsKeywordClose = Has(Role::TailValFunction) || Has(Role::TransparentSection);
			Ctx.FirstPathLeaf = Children.empty() ? Id : State.Contexts[Children.front()].FirstPathLeaf;
			Ctx.LastPathLeaf = Children.empty() ? Id : State.Contexts[Children.back()].LastPathLeaf;
			Ctx.IsLeadingParenType =
			Syntax.IsNamed(Id) && (Has(Role::ParenLeadType) || !Children.empty() && State.Contexts[Children.front()].IsLeadingParenType);
			Ctx.FirstNamed = static_cast<uint32_t>(Children.size());
			// コンテナー固有の囲みと無名トークンの対を，子の要約と同じ走査で対応付ける
			const uint32_t Count = static_cast<uint32_t>(Children.size());
			if(Count > 1 && Has(Role::MarkupElement)) EditContext(State, Children[0]).ScopeCloser = Count - 1;
			if(Count > 2 && Has(Role::ExprTag)) {
				// 型引数の開始は子２，其の他の開始は子１とし，離して書いた自己閉タグの `/` と `>` は `/` を閉じとする
				EditContext(State, Children[Count > 3 && Syntax.Is(Children[2], Role::GenericArgs) ? 2 : 1]).ScopeCloser =
				IsTagCloserStart(Syntax, Children[Count - 1], Children[Count - 2]) ? Count - 1 : Count - 2;
			}
			if(Count > 1 && (Has(Role::WordArray) || Has(Role::PipeParamList))) EditContext(State, Children[0]).ScopeCloser = Count - 1;
			Ctx.IsMemberSequence = Has(Role::TypeMemberBody) && Has(Role::ObjectLike) || Has(Role::ImportItems);
			Ctx.HasStatementBody = Has(Role::StmtFlowContainer) || Has(Role::MemberConstructor) && Has(Role::InlineDefBody);
			const bool IsObject = Count && Has(Role::ObjectLike), IsGroupedDecl = Count && Has(Role::GroupedDecl);
			const bool IsColonBody = Count && Has(Role::ColonBodyHost), NeedsChildTokens = IsObject || IsGroupedDecl || IsColonBody;
			const bool HasAngleBrackets = Has(Role::AngleBracketHost) || Has(Role::AngleBracketList);
			// ブロックの展開とラムダの値の判定が共有する本体は，既存の子列走査で文数も集める
			bool ShouldCountBody = Has(Role::ClosureStmts);
			if(!ShouldCountBody && Has(Role::ValStmtSeq)) ShouldCountBody = Syntax.Is(Syntax.GetParentOf(Id), Role::LambdaLiteral);
			if(ShouldCountBody) Ctx.BodyStmtCount = 0;
			Opens.clear();
			unsigned char Prev = '\0';
			bool HasTypeOperands = true;
			for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
				const NodeId Child = Children[Idx];
				Ctx.HasStatementBody = Ctx.HasStatementBody || State.Contexts[Child].HasStatementBody;
				Ctx.HasAccessSection = Ctx.HasAccessSection || Syntax.Is(Child, Role::AccessSection);
				NodeCtx &Part = State.Contexts[Child];
				const bool IsNamed = Syntax.IsNamed(Child), IsContent = IsNamed || Syntax.Is(Child, Role::EmptyStmt);
				if(IsNamed && !IsTypeOperand[Child]) HasTypeOperands = false;
				// 空の葉は無視し，１つの非空トークンだけを含むラッパーの対応を同じ後行走査で継ぐ
				if(Part.FirstEdge.Leaf != NoNode) {
					if(!IsSingleToken || Part.SingleToken == NoNode || Ctx.SingleToken != NoNode) {
						IsSingleToken = false;
						Ctx.SingleToken = NoNode;
					} else Ctx.SingleToken = Part.SingleToken;
				}
				if(NeedsKeywordClose && !IsNamed && !Syntax.GetNode(Child).Lexeme.empty()) {
					Ctx.HasKeywordClose = Ctx.HasKeywordClose || Syntax.Is(Child, Role::BlockCloseKeyword);
				}
				Ctx.ContentCount += IsContent;
				if(
					ShouldCountBody && Ctx.BodyStmtCount < 2 && IsContent && !Syntax.Is(Child, Role::DeferredLiteralBody) &&
					!BodyStructure::IsHeaderField(Syntax, Child) && !IsDetachedTerminator(Syntax, Child)
				) ++Ctx.BodyStmtCount;
				if(Count > 1 || NeedsChildTokens) {
					const KindDef *const Token =
					Syntax.GetNode(Child).Kind.Def && !Syntax.GetChildCount(Child) ? GetSpacingTokenOf(State, Child) : nullptr;
					// 綴りの固定定義の役割の照会
					const auto Has = [](const KindDef *const Def, const Role Wanted) -> bool {
						// 実際の綴りの定義が役割を持つ事の返戻
						return IsRole(Def, Wanted);
					};
					if(NeedsChildTokens) {
						Ctx.HasBraceOpen = Ctx.HasBraceOpen || IsObject && Has(Token, Role::OpeningBraceToken);
						Ctx.HasBraceClose = Ctx.HasBraceClose || IsObject && Has(Token, Role::ClosingBraceToken);
						Ctx.HasParenOpen = Ctx.HasParenOpen || IsGroupedDecl && Has(Token, Role::OpeningParenToken);
						Ctx.HasColon = Ctx.HasColon || IsColonBody && Has(Token, Role::ColonToken);
					}
					if(
						Count > 1 && (
							Has(Token, Role::OpeningParenToken) || Has(Token, Role::OpeningBracketToken) || Has(Token, Role::OpeningBraceToken) ||
							Has(Token, Role::AttributeOpenToken) || Syntax.Is(Child, Role::DoubleSquareOpenToken) ||
							HasAngleBrackets && Has(Token, Role::LessThanToken)
						)
					) Opens.push_back(Idx);
					else if(
						(
							Has(Token, Role::ClosingParenToken) || Has(Token, Role::ClosingSquareToken) || Has(Token, Role::ClosingBraceToken) ||
							Syntax.Is(Child, Role::DoubleSquareCloseToken) || HasAngleBrackets && Has(Token, Role::GreaterThanToken)
						) && !Opens.empty()
					) {
						const uint32_t Open = Opens.back();
						Opens.pop_back();
						if(
							const unsigned char Opening = State.Contexts[Children[Open]].LastEdge.Char;
							Part.FirstEdge.Char == (Opening == '<' ? '>' : MatchingBracketChar(Opening))
						) EditContext(State, Children[Open]).ScopeCloser = Idx;
					}
				}
				if(IsNamed) {
					++Ctx.NamedCount;
					Ctx.FirstNamed = std::min(Ctx.FirstNamed, Idx);
					Ctx.LastNamed = Idx;
					Ctx.BracketContents += !Syntax.GetChildCount(Child) || Part.NamedCount;
				}
				Ctx.HasDirectError = Ctx.HasDirectError || HasErrors && Syntax.Is(Child, Role::Error);
				Ctx.HasErrorChild = Ctx.HasErrorChild || IsNamed && Syntax.GetNode(Child).Facts.Has(ConstraintKind::ContainsError);
				Ctx.HasRenderedChild = Ctx.HasRenderedChild || IsNamed && Syntax.Is(Child, Role::RenderedChildren);
				Ctx.HasElseChild = Ctx.HasElseChild || Syntax.Is(Child, Role::ElseLikeClause);
				Ctx.HasElseGrandchild = Ctx.HasElseGrandchild || Part.HasElseChild;
				Ctx.HasExceptionChild =
				Ctx.HasExceptionChild || Syntax.Is(Child, Role::ExceptionSection) || Syntax.Is(Child, Role::FinalSection);
				if(Lexeme.empty()) {
					if(Ctx.FirstEdge.Leaf == NoNode) Ctx.FirstEdge = Part.FirstEdge;
					if(Part.LastEdge.Leaf != NoNode) Ctx.LastEdge = Part.LastEdge;
				}
				Part.Preceding = Prev;
				Part.HasPreceding = Prev != '\0';
				if(Part.LastEdge.Char) Prev = Part.LastEdge.Char;
			}
			IsTypeOperand[Id] = Has(Role::NameToken) || Has(Role::TypeUnionAtom) || Has(Role::Member) || Has(Role::ReceiverCall) ||
			Has(Role::AppliedGenericType) || Has(Role::Subscript) ||
			HasTypeOperands && Ctx.NamedCount && (Has(Role::AnnotationUnionHost) || Has(Role::GroupingParen));
			unsigned char Next = '\0';
			for(size_t Idx = Children.size(); Idx--;) {
				NodeCtx &Part = State.Contexts[Children[Idx]];
				Part.Following = Next;
				Part.HasFollowing = Next != '\0';
				if(Part.FirstEdge.Char) Next = Part.FirstEdge.Char;
			}
			// 同じ後行順で後送の開始と本文を要約し，未完了の親へ渡す
			if(!State.Heredocs.empty()) {
				HeredocSummary &Summary = State.Heredocs[Id];
				Summary.Begins += Has(Role::DeferredLiteralStart);
				Summary.Bodies += Has(Role::DeferredLiteralBody);
				OpenHeredocs += Has(Role::DeferredLiteralStart);
				if(const NodeId Parent = Syntax.GetParentOf(Id); Parent != NoNode) {
					HeredocSummary &Whole = State.Heredocs[Parent];
					Whole.Begins += Summary.Begins;
					Whole.Bodies += Summary.Bodies;
				}
			}
			if(Id == Root) break;
			if(const NodeId Next = Syntax.GetNextSibling(Id); Next != NoNode) {
				Current = Next;
				IsEntering = true;
			} else {
				Current = Syntax.GetParentOf(Id);
				IsEntering = false;
			}
		}
		// 確定した子数と端の要約に依る，外側から継ぐ型・継続・後続節の文脈の走査
		const auto NextNode = [&Syntax, Root](NodeId Node, const std::span<const NodeId> Children) -> NodeId {
			// 先頭の子，又は現在の部分木の後に在る最初の兄弟の返戻
			if(!Children.empty()) return Children.front();
			for(; Node != Root; Node = Syntax.GetParentOf(Node)) if(const NodeId Next = Syntax.GetNextSibling(Node); Next != NoNode) {
				// 後続の兄弟が在る最内の所有範囲の次ノードの返戻
				return Next;
			}
			// 根の所有範囲の終わりの返戻
			return NoNode;
		};
		const std::vector<std::string_view> &LeadingTypeNames = Syntax.GetRules().Words[static_cast<size_t>(Word::LeadingTypeGeneric)];
		std::vector<uint8_t> LeadingHeads; // ジェネリック型毎の判定（０は未判定，１は否，２は該当）
		// 頭の名前の束縛が最初の引数だけを型とするジェネリック型の完全名へ解決するかの判定
		const auto HasLeadingTypeHead = [&Syntax, &State, &LeadingTypeNames, &LeadingHeads](const NodeId Host) -> bool {
			// 其の型の完全名を持たない文法の返戻
			if(LeadingTypeNames.empty()) return false;
			if(LeadingHeads.empty()) LeadingHeads.resize(Syntax.GetNodeCount());
			uint8_t &Known = LeadingHeads[Host];
			// 判定済のジェネリック型の返戻
			if(Known) return Known == 2;
			Known = 1;
			// 頭のメンバーの連鎖を先頭名迄辿る
			const NodeId Head = Syntax.GetChild(Host, State.Contexts[Host].FirstNamed);
			NodeId Leaf = Head;
			while(Syntax.GetBindingSyntax(Leaf) == BindingSyntax::NamedMember && Syntax.GetNamedChildCount(Leaf) == 2) {
				Leaf = Syntax.GetNamedChild(Leaf, 0);
			}
			// 名前でない先頭の返戻
			if(!Syntax.GetNode(Leaf).Facts.NameIdx) return false;
			const std::string Member = Syntax.GetText(Head).substr(Syntax.GetText(Leaf).size());
			if(
				std::ranges::find(LeadingTypeNames, Syntax.GetBindingSourceName(Leaf, Member, false, Word::LeadingTypeGeneric).Name) !=
				LeadingTypeNames.end()
			) Known = 2;
			// 供給元の完全名と後続の修飾を繋いだ名前の判定の返戻
			return Known == 2;
		};
		// 最初の引数だけが型のジェネリック型の２つ目以降の引数か（値の為，型の合併の文脈を継がない，トークン間空白仕様 2.1）
		// 引数を直に並べる添字は其の物が，引数の並びを子に持つ適用は親の親が其の型で，前に頭でない名前付の兄弟を持つ引数が対象
		const auto IsValArg = [&Syntax, &State, &HasLeadingTypeHead](const NodeId Id) -> bool {
			const NodeId Parent = Syntax.GetParentOf(Id);
			NodeId Before = Parent == NoNode ? NoNode : Syntax.GetPrevSibling(Id);
			while(Before != NoNode && !Syntax.IsNamed(Before)) Before = Syntax.GetPrevSibling(Before);
			// 前に名前付の兄弟を持たない引数の返戻
			if(Before == NoNode) return false;
			const NodeId Generic = Syntax.GetParentOf(Parent);
			// 添字の頭でない前の兄弟を持つ物か，適用の引数の並びの２つ目以降かの返戻
			return Syntax.Is(Parent, Role::Subscript) && Before != Syntax.GetChild(Parent, State.Contexts[Parent].FirstNamed) &&
			HasLeadingTypeHead(Parent) || Generic != NoNode && Syntax.Is(Generic, Role::AppliedGenericType) && HasLeadingTypeHead(Generic);
		};
		std::span<const NodeId> Children;
		State.Contexts[Root].IsTypeUnion = false;
		std::unordered_map<NodeId, NodeId> Constructs; // 条件付前処理の枝毎の，枝を囲む構文（ネストした枝は外側の枝の結果を継ぐ）
		for(Current = Root; Current != NoNode; Current = NextNode(Current, Children)) {
			const NodeId Id = Current;
			NodeCtx &Ctx = State.Contexts[Id];
			const SyntaxNode &Node = Syntax.GetNode(Id);
			const RoleSet *const Roles = Node.Kind.Def ? &Node.Kind.Def->Roles : nullptr;
			// 現在のノードの固定定義の役割の照会
			const auto Has = [Roles](const Role Wanted) -> bool {
				// 同じノードの固定定義から役割を照会する
				return Roles && Roles->test(static_cast<size_t>(Wanted));
			};
			const NodeId Parent = Syntax.GetParentOf(Id);
			// 親から子への役割の継承
			// 同じ親の子へ継ぐ役割は，親毎に１度だけ読む
			const bool IsIndentedBody = Has(Role::IndentedBody), IsContinuation = Has(Role::ContinuationExpr);
			// 型の範囲と値の分岐の連鎖の引継
			Ctx.IsAnnotation = Has(Role::TypeSyntax) || !IsIndentedBody && Ctx.IsAnnotation;
			if(Has(Role::BracedConditionalVal)) {
				const NodeId Host = Syntax.GetParentOf(Parent);
				Ctx.IsArrowVal = Syntax.Is(Parent, Role::BodyWrapper) &&
				(Syntax.Is(Host, Role::ConditionalVal) ? Host != NoNode && State.Contexts[Host].IsArrowVal : Syntax.Is(Host, Role::ValArm)) ||
				Syntax.Is(Parent, Role::ValStmtSeq) && Syntax.Is(Host, Role::LambdaLiteral) && GetBodyStmtCount(State, Parent) == 1;
			}
			Ctx.ArrowChainRoot = Id;
			if(Syntax.Is(Parent, Role::BodyWrapper) && Syntax.Is(Syntax.GetPrevSibling(Parent), Role::ElseKeyword)) {
				if(const NodeId Host = Syntax.GetParentOf(Parent); Syntax.Is(Host, Role::If)) {
					Ctx.ArrowChainRoot = State.Contexts[Host].ArrowChainRoot;
				}
			}
			// 継続括弧で包める式（例外の型の並び `except A, B:` と照合の並び `case A, *b:` の要素は，単独で包むと並びの区切又は展開の構文が変わる為に，例外の別名は名前だけが合法な為に除く）
			const uint32_t ListStart = GetBareListStart(Syntax, Id); // 囲みの無いインポートは，名前の並びだけを包む
			Ctx.ShouldWrap =
			Node.Facts.TokenSpacing == TokenSpacingMode::None && (IsContinuation || ListStart) && !Syntax.HasField(Id, ChildRole::Name) &&
			!Syntax.HasField(Id, ChildRole::Alias) && !(
				Syntax.HasField(Parent, ChildRole::Alias) && Syntax.Is(Syntax.GetParentOf(Syntax.GetParentOf(Parent)), Role::ExceptionClause)
			) && !(Syntax.Is(Parent, Role::CallAmbiguousHead) && Node.Idx == State.Contexts[Parent].FirstNamed) && !(
				(Syntax.Is(Parent, Role::ExceptionClause) || Syntax.Is(Parent, Role::CaseClause)) && (
					Syntax.IsTokenRole(Syntax.GetPrevSibling(Id), Role::CommaToken) ||
					Syntax.IsTokenRole(Syntax.GetNextSibling(Id), Role::CommaToken)
				)
			) && !Ctx.IsContinuationBlocked && !Node.Facts.Has(ConstraintKind::ContainsError) && !(
				Has(Role::TypeSyntax) && Ctx.NamedCount == 1 &&
				Syntax.IsEdgeCharRole(State.Contexts[Syntax.GetChild(Id, Ctx.FirstNamed)].FirstEdge, Role::OpeningParenLead)
			) && !(
				Syntax.HasField(Id, ChildRole::Left) && (
					Syntax.Is(Parent, Role::TypeAlias) ||
					!Has(Role::BareTuple) && (Syntax.Is(Parent, Role::Assignment) || Syntax.Is(Parent, Role::Loop))
				)
			);
			Ctx.IsLineJoined = Ctx.IsLineJoined || Ctx.ShouldWrap;
			Children = Node.Children;
			// 分岐の真枝を持つ条件付前処理の枝は，本体の形を其れを囲む分岐で決める
			NodeId Construct = Id;
			if(Has(Role::PreprocBranch)) {
				const std::unordered_map<NodeId, NodeId>::const_iterator Outer = Constructs.find(Parent);
				Construct = Outer == Constructs.end() ? Parent : Outer->second;
				Constructs.emplace(Id, Construct);
			}
			const NodeId Host = Syntax.Is(Construct, Role::If) ? Construct : Id;
			const SyntaxFacts &HostFacts = Syntax.GetNode(Host).Facts;
			const CanonicalForm *const BodyForm = Syntax.GetFormOf(Host, FormOperation::BraceBody);
			// 波括弧の生成形式で本体を組めるか（子の間を原文の儘保つエラー領域の中では，後続節の前の改行も含めて組まない，整形仕様 5.4）
			const bool CanFormBody = Node.Facts.TokenSpacing == TokenSpacingMode::None && BodyForm && !Has(Role::Labeled) &&
			!HostFacts.Has(ConstraintKind::ContainsError) && !Ctx.HasColon && std::ranges::none_of(
				Node.Facts.GetExtra().Boundaries.GetView(),
				[](const SemanticBoundary &Boundary) -> bool {
					// エラー領域の内容として保つ境界かの返戻
					return Boundary.Kind == BoundaryKind::Preserved && Boundary.Src == PreservedSrc::ErrorContent;
				}
			);
			// 前処理の条件のブロックを挟んだ `else` と，構成に依って文の数が変わる条件のブロックの本体の結付を波括弧の増減で変えない構文か（整形仕様 2.1，5.4）
			const bool HasDetachedBodies = HostFacts.Has(ConstraintKind::DetachedElse), IsBoundary = IsIndentedBody || Parent == NoNode;
			const bool IsPostfixHost = !Children.empty() && Has(Role::PostfixReceiverHost);
			const bool IsChildTypeUnion = !Children.empty() && Syntax.IsNamed(Id) && (
				Has(Role::TypeSlot) || Ctx.IsTypeUnion && Ctx.IsAnnotation &&
				(Has(Role::AnnotationUnionHost) || Has(Role::GroupingParen) || Has(Role::Subscript) || Has(Role::AppliedGenericType))
			) && !IsValArg(Id);
			const bool HasNonExprNames = Has(Role::ImportStmt) || Has(Role::ImportedMemberBinding) || Has(Role::ImportedModuleBinding) ||
			Has(Role::ImportedPathBinding) || Has(Role::TypeHintExternalBinding);
			int Depth = 0;
			for(const NodeId Child : Children) {
				NodeCtx &ChildCtx = State.Contexts[Child];
				const bool ShouldStopContinuation = IsBoundary || !(Ctx.IsLineJoined || Depth > 0) && (
					Syntax.HasField(Child, ChildRole::Body) && !IsContinuation ||
					(Syntax.HasField(Child, ChildRole::Left) || Syntax.HasField(Child, ChildRole::Right)) &&
					(Has(Role::Assignment) || Has(Role::Loop))
				);
				const uint32_t OwnContent = Syntax.IsNamed(Child) && (!Syntax.GetChildCount(Child) || ChildCtx.NamedCount);
				const bool IsPostfixBlocked =
				IsPostfixHost && (Syntax.GetChild(Id, Ctx.FirstNamed) != Child || Ctx.BracketContents > OwnContent);
				ChildCtx.IsContinuationBlocked =
				!ShouldStopContinuation && (Ctx.IsContinuationBlocked || IsContinuation || IsPostfixBlocked || HasNonExprNames || Depth > 0);
				ChildCtx.IsLineJoined = !IsBoundary && (Ctx.IsLineJoined && Syntax.GetNode(Child).Idx >= ListStart || Depth > 0);
				ChildCtx.IsInBody = Ctx.IsInBody || Has(Role::DelimitedStmtSeq);
				ChildCtx.IsAnnotation = Ctx.IsAnnotation;
				ChildCtx.IsTypeUnion = IsChildTypeUnion && IsTypeOperand[Child] && !IsValArg(Child);
				// 波括弧を付けない本体も，付ける本体と同じ位置の物は見出より１段深くする（整形仕様 7.3）
				const bool IsBodyPos = CanFormBody && IsBraceOptionalBody(State, *BodyForm, Host, Child);
				const bool IsDetachedBody = HasDetachedBodies || Syntax.GetNode(Child).Facts.GetExtra().IsDetachedBody;
				const bool IsOptionalBody = ChildCtx.IsOptionalBody = IsBodyPos && !IsDetachedBody;
				ChildCtx.IsBareBody = IsBodyPos && IsDetachedBody;
				ChildCtx.HasFollowingClause = Ctx.HasFollowingClause && Syntax.GetNode(Child).Idx == Ctx.LastNamed &&
				(IsOptionalBody || Has(Role::BodyWrapper) || Syntax.Is(Child, Role::ElseClause) || Syntax.Is(Child, Role::ElseIfClause));
				// 波括弧を選べる本体と，其れを最後に持ち得る `else if` の節は，直後の節を後続節とする（付けた波括弧も閉波括弧と同じ行に続ける）
				if(IsOptionalBody || Syntax.Is(Child, Role::ElseIfClause)) {
					NodeId Next = Syntax.GetNextSibling(Child);
					while(Syntax.Is(Next, Role::Modifier)) Next = Syntax.GetNextSibling(Next);
					ChildCtx.HasFollowingClause =
					ChildCtx.HasFollowingClause || Syntax.Is(Next, Role::ElseKeyword) || Syntax.Is(Next, Role::ElseClause) ||
					Syntax.Is(Next, Role::ElseIfClause) || Has(Role::DoLoop);
				}
				Depth += Syntax.GetBracketLeadDelta(Child);
			}
			// 読みの分かれる境界の空行は，宣言の並びと決まらない本体でも保つ
			// エラーの保持境界に接する子を継続括弧で包まない
			for(const SemanticBoundary &Boundary : Node.Facts.GetExtra().Boundaries) {
				if(
					Boundary.Src == PreservedSrc::HiddenContent && Boundary.Gap == "\n\n" && Boundary.Before && Boundary.Before < Children.size()
				) StoreBlankRule(State, Children[Boundary.Before], {Children[Boundary.Before - 1], Children[Boundary.Before], true});
				if(
					Boundary.Kind != BoundaryKind::Preserved ||
					Boundary.Src != PreservedSrc::ErrorBoundary && Boundary.Src != PreservedSrc::ErrorContent
				) continue;
				if(Boundary.Before) State.Contexts[Children[Boundary.Before - 1]].IsContinuationBlocked = true;
				if(Boundary.Before < Children.size()) State.Contexts[Children[Boundary.Before]].IsContinuationBlocked = true;
			}
			if(
				Node.Facts.TokenSpacing == TokenSpacingMode::None && Has(Role::ClassBodyContainer) && !Has(Role::AmbiguousBodyContainer) &&
				!Syntax.Is(Parent, Role::ClassLike)
			) CollectBlankRules(State, Id, false);
			// 型と名前空間の本体（名前空間は文のブロックで本体を表す文法も有る）の宣言の間の空行
			if(Node.Facts.TokenSpacing == TokenSpacingMode::None && (Has(Role::ClassLike) || Has(Role::NamespaceLike))) {
				for(const NodeId Body : Children) {
					if(
						Syntax.Is(Body, Role::ClassBodyContainer) || Syntax.Is(Body, Role::IndentedBody) ||
						Has(Role::NamespaceLike) && Syntax.Is(Body, Role::Block)
					) CollectBlankRules(State, Body, false);
				}
			}
		}
		// 終了
		return;
	}

	/**
	 * ドキュメントの子が必須改行を持つかの判定関数
	 * 子の組立の費用（控えた子は期待値 O(1)）
	 * @param State 構築中の状態
	 * @param Child ドキュメント又は要素の子
	 * @return 展開した要素か，子のコードを持つか
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	Canonicalizer::Pending<bool> Canonicalizer::HasExpandedMarkup(Builder &State, const NodeId Child) {
		if(State.Syntax.Is(Child, Role::MarkupContainer)) {
			const Built &Element = *co_await GetStructured(State, Child);
			// 要素の展開の有無の返戻（最上位の並びは，本文の内容の改行が測定区間を分けない為，必須改行だけで展開する，行分割仕様 2.2，2.3）
			co_return State.Syntax.GetParentOf(Child) == State.Syntax.GetRoot() ? Element.IsExpanded : Element.HasBreak;
		}
		const OwnedRegion *const Owned = State.Syntax.GetRegionOf(Child);
		// 子のコードを置く必須改行の有無の返戻（コード０行の子は展開の要因としない）
		co_return Owned && !Owned->Code->GetFragments().empty();
	}

	/**
	 * ドキュメントの表示境界に従う組立関数
	 * 子数 C，境界数 B，間隙のテキスト長 L に対し O(C + B + L) と子の組立・出力要素の生成の総費用
	 * @param State 構築中の状態
	 * @param Id ドキュメント又は要素
	 * @return 本文と表示される空白を保った要素
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::BuildMarkup(Builder &State, const NodeId Id) {
		// 子の展開と意味上の空白に依る親の展開の決定
		const SyntaxModel &Syntax = State.Syntax;
		const SyntaxNode &Node = Syntax.GetNode(Id);
		const bool IsRoot = Node.Parent == NoNode, CanBreak = !State.NoBreakDepth && !IsUnbreakable(State, Id);
		bool ShouldExpand = false, HasBoundary = false, HasErrorGap = false, HasCandidate = false;
		uint32_t Elements = 0, ScopeEnd = static_cast<uint32_t>(Node.Children.size());
		for(uint32_t Idx = 0; Idx < Node.Children.size(); ++Idx) {
			const NodeId Child = Node.Children[Idx];
			if(ScopeEnd == Node.Children.size() && Syntax.Is(Child, Role::MarkupClose)) ScopeEnd = Idx;
			if(Syntax.Is(Child, Role::MarkupContainer)) ++Elements;
			if(!IsRoot && !ShouldExpand) ShouldExpand = co_await HasExpandedMarkup(State, Child);
		}
		if(ScopeEnd < Node.Children.size()) while(ScopeEnd && Syntax.Is(Node.Children[ScopeEnd - 1], Role::CommentNode)) --ScopeEnd;
		const auto IsBreakable = [&](const SemanticBoundary &Boundary) -> bool {
			// 内容を変えずに改行出来る境界かの返戻
			return Boundary.Kind == BoundaryKind::Spaced || Boundary.Kind == BoundaryKind::Separated;
		};
		const auto IsTextBoundary = [&](const SemanticBoundary &Boundary) -> bool {
			// 本文に接し，表示される空白を持つ境界かの返戻
			return Boundary.Kind == BoundaryKind::Spaced && (
				Boundary.Before && Syntax.Is(Node.Children[Boundary.Before - 1], Role::MarkupText) ||
				Boundary.Before < Node.Children.size() && Syntax.Is(Node.Children[Boundary.Before], Role::MarkupText)
			);
		};
		const auto EndsRun = [&](const SemanticBoundary &Boundary) -> bool {
			// 最上位の並びを終える必須改行を置く境界かの返戻
			return IsBreakable(Boundary) && !IsTextBoundary(Boundary) ||
			Boundary.Kind == BoundaryKind::Preserved && Boundary.Src == PreservedSrc::ErrorBoundary;
		};
		for(const SemanticBoundary &Boundary : Node.Facts.GetExtra().Boundaries) {
			// 値として保つ間隙は，後の行の深さを変えない
			HasErrorGap = HasErrorGap || Boundary.Kind == BoundaryKind::Preserved && Boundary.Src == PreservedSrc::ErrorBoundary;
			HasCandidate = HasCandidate || Boundary.Before < ScopeEnd && IsBreakable(Boundary);
			if(
				Boundary.Before && Boundary.Before < Node.Children.size() && !Syntax.Is(Node.Children[Boundary.Before - 1], Role::MarkupOpen) &&
				!Syntax.Is(Node.Children[Boundary.Before], Role::MarkupClose)
			) HasBoundary = HasBoundary || IsBreakable(Boundary) && !IsTextBoundary(Boundary);
		}
		ShouldExpand = ShouldExpand || !IsRoot && Elements > 1 && HasBoundary;
		// 最上位は，必須改行で区切る並び毎に別のグループとする
		std::optional<Emitter> Document;
		if(IsRoot) Document.emplace(State, Id);
		Emitter Output(State);
		bool IsScope = false, HasOpenBody = false, HasReadRun = false; // 閉タグの前で終える深さの範囲の中か // 直前の子が，閉タグの直前迄を内容とする閉じない本文か // 最上位の並びの展開の要因を読んだか
		// 最上位の並びの組立の終了
		const auto EndRun = [&] -> void {
			Document->Append(Output.Finish(NoNode, State.NextGroup++));
			Output = Emitter(State);
			ShouldExpand = HasReadRun = false;
			// 終了
			return;
		};
		for(uint32_t Idx = 0; Idx <= Node.Children.size(); ++Idx) {
			const NodeId Child = Idx < Node.Children.size() ? Node.Children[Idx] : NoNode;
			// 閉タグの直前のコメントの為の，タグと同じ深さの境界の配置
			if(Idx == ScopeEnd && IsScope) {
				Output.CloseScope();
				IsScope = false;
			}
			// 表示境界に応じた原文の間隙と改行の配置
			// 閉じない本文の後の改行・空白は本文に加わる為，閉タグとの間に置かない（整形仕様 5.4）
			if(const SemanticBoundary *const Boundary = HasOpenBody ? nullptr : Node.Facts.GetBoundaryBefore(Idx)) {
				// エラー領域の前後の境界は，他の構文と同じく改行・空行を保ち，インデントを配置へ委ねる（整形仕様 5.4）
				if(Boundary->Kind == BoundaryKind::Preserved && Boundary->Src == PreservedSrc::ErrorBoundary) {
					if(IsRoot) EndRun();
					(IsRoot ? *Document : Output).Gap(*Boundary);
				} else if(Boundary->Kind == BoundaryKind::Preserved) {
					const std::string_view Text = Boundary->Gap;
					Built Gap;
					if(!Text.empty()) {
						FormatWriter &IR = State.IR;
						FormatItem Item = MakeVerbatim(IR, Text);
						Item.Traits |= Boundary->IsPreformatted ? IsPreformattedTrait : IsElementTextTrait;
						IR.Append(IR.Write(Item), Gap.Span);
						Gap.HasBreak = Item.Traits & HasNewlineTrait;
						Gap.Head.Item = State.NextItem++;
						Gap.Head.Kind = FormatItemKind::Verbatim;
						Gap.Head.FirstChar = static_cast<unsigned char>(Text.front());
						Gap.Head.LastChar = static_cast<unsigned char>(Text.back());
						Gap.Head.DoesEndWithNewline = EndsLine(Syntax, Text);
						Gap.Head.DoesEndWithSpace = Text.back() == ' ';
					}
					Gap.Tail = Gap.Head;
					Output.Append(std::move(Gap));
				} else if(IsRoot && EndsRun(*Boundary)) {
					// 最上位の文・宣言の境界の必須改行（整形仕様 7.2.1）
					EndRun();
					Document->Break();
				} else if(Boundary->Kind == BoundaryKind::Separated || Boundary->Kind == BoundaryKind::Spaced) {
					// 最上位の並びは，並びの中の子の必須改行で展開する
					if(IsRoot && !HasReadRun) {
						HasReadRun = true;
						for(uint32_t At = Idx; !ShouldExpand && At < Node.Children.size(); ++At) {
							if(const SemanticBoundary *const Before = Node.Facts.GetBoundaryBefore(At); At > Idx && Before && EndsRun(*Before)) break;
							ShouldExpand = co_await HasExpandedMarkup(State, Node.Children[At]);
						}
					}
					// 展開しない要素は，開始タグの後・子の境界・終了タグの前を，属性と別の１つのグループの折返候補にする（行分割仕様 1.1）
					if(ShouldExpand) Output.Break();
					else if(CanBreak) Output.Soft(Boundary->Kind == BoundaryKind::Spaced ? " " : "");
					else if(Boundary->Kind == BoundaryKind::Spaced) Output.Space();
				} else if(Boundary->Kind == BoundaryKind::RequiredSpace) Output.Space();
			}
			// 子又は所有領域の配置
			HasOpenBody = false;
			if(Child != NoNode) {
				if(IsRoot && !ShouldExpand) ShouldExpand = co_await HasExpandedMarkup(State, Child);
				if(const OwnedRegion *const Owned = Syntax.GetRegionOf(Child); Owned && !Owned->Code->GetFragments().empty()) {
					// 所有領域を開始・終了タグとは別の行へ１段深く置く（整形仕様 5.6）
					// 領域内の行は配置処理で此の深さへ置き，親のトークンにはしない
					Emitter Code(State);
					Code.OpenScope();
					Code.Break();
					Built Placed;
					const SyntaxModel &Inner = *Syntax.GetRegionSyntaxOf(Child);
					const SemanticBoundary *const Terminal =
					Inner.GetNode(Inner.GetRoot()).Facts.GetBoundaryBefore(Inner.GetChildCount(Inner.GetRoot()));
					HasOpenBody = Terminal && Terminal->Kind == BoundaryKind::Preserved && Terminal->Src == PreservedSrc::LiteralContent;
					FormatItem Region;
					Region.Kind = FormatItemKind::OwnedRegion;
					Region.Node = Child;
					State.IR.Append(State.IR.Write(Region), Placed.Span);
					// 領域は行を跨ぎ，閉じない本文でなければ後の内容を別の行へ置く端の要素
					Placed.Head.Item = State.NextItem++;
					Placed.Head.Node = Child;
					Placed.Head.Kind = FormatItemKind::OwnedRegion;
					Placed.Head.DoesEndWithNewline = !HasOpenBody;
					Placed.Tail = Placed.Head;
					Placed.HasBreak = true;
					Code.Append(std::move(Placed));
					Code.CloseScope();
					if(!HasOpenBody) Code.Break();
					Output.Append(Code.Finish(Child, State.NextGroup++));
				} else if(Owned) {
					// コードの無い子の零幅のアンカー（行・空白・折返の要因を追加しない）
					Built Placed;
					FormatWriter &IR = State.IR;
					FormatItem Anchor;
					Anchor.Kind = FormatItemKind::AnchorBegin;
					Anchor.Node = Child;
					IR.Append(IR.Write(Anchor), Placed.Span);
					Anchor.Kind = FormatItemKind::AnchorEnd;
					IR.Append(IR.Write(Anchor), Placed.Span);
					Placed.Head.Item = State.NextItem++;
					Placed.Head.Node = Child;
					Placed.Head.Kind = FormatItemKind::AnchorBegin;
					Placed.Tail = Placed.Head;
					Output.Append(std::move(Placed));
				} else Output.Append(co_await TakeStructured(State, Child));
			}
			// 折れる境界を持つ要素の内容は，開始タグの行の１段深くに置く
			// 密着する子の本文の改行で行が変わっても，起点は開始タグの行の儘とする（整形仕様 7.3）
			if(!IsRoot && Syntax.Is(Child, Role::MarkupOpen) && (HasErrorGap || HasCandidate && (ShouldExpand || CanBreak))) {
				Output.OpenScope(!HasErrorGap && !ShouldExpand);
				IsScope = true;
			}
		}
		if(IsScope) Output.CloseScope();
		if(IsRoot) EndRun();
		Built Result = (IsRoot ? *Document : Output).Finish(Id, State.NextGroup++);
		Result.HasBreak = Result.HasBreak || ShouldExpand;
		Result.IsExpanded = ShouldExpand;
		// ドキュメントの要素の返戻
		co_return Result;
	}

	/**
	 * 最上位の組立関数（整形仕様 7.1）
	 * 最上位の文・宣言を行毎に置き，本体の外の地の文は区切を置かず逐語の儘で本体の前後へコピーする
	 * 根の子数 C に対し O(C) と子の組立・境界の判定・出力生成の総費用
	 * @param State 構築中の状態
	 * @param Root 根
	 * @return 根の要素
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::BuildTopLevel(Builder &State, const NodeId Root) {
		// 根の境界と文の配置状態の準備
		const SyntaxModel &Syntax = State.Syntax;
		Emitter Output(State, Root);
		bool IsAfterLabel = false; // 同行ラベルから対象の文迄の前置の中か
		NodeId PrevChild = NoNode;
		if(const SemanticBoundary *const Head = GetPreservedAt(Syntax, Root, 0)) Output.Gap(*Head);
		std::optional<Emitter> Run;
		for(const NodeId Child : Syntax.GetChildrenOf(Root)) {
			if(!Syntax.IsNamed(Child) && !Syntax.Is(Child, Role::EmptyStmt)) continue;
			// 地の文と後送本文の組立
			// 本体の外の地の文は区切を置かず，其の儘本体の前後へコピーする（整形仕様 5.6）
			// 地の文は本体の配置の判断に加えず，組立中のタグの中に在る物は其のタグの中身の組立へ其の順で加える
			if(Syntax.Is(Child, Role::OuterText)) {
				Emitter &Sink = Run ? *Run : Output;
				Sink.Append(co_await TakeStmt(State, Child));
				continue;
			}
			if(Syntax.Is(Child, Role::DeferredLiteralBody)) {
				Emitter &Sink = Run ? *Run : Output;
				Sink.Append(co_await BuildHeredocBody(State, Child));
				PrevChild = Child;
				continue;
			}
			Built Piece;
			if(Syntax.Is(Child, Role::Preproc)) Piece = co_await TakeStructured(State, Child);
			else Piece = co_await TakeStmt(State, Child);
			if(Emitter &Sink = Run ? *Run : Output; PrevChild != NoNode && !Output.IsEmpty() && (Run || !Output.IsAtLineStart())) {
				// 文法が式の終端として認める `;` だけを直前へ密着
				const bool IsAttachSemicolon = !Syntax.Is(Child, Role::EmptyStmt) && Piece.Head.Item == Piece.Tail.Item &&
				IsEdgeRole(Syntax, Piece.Head, Role::StmtTerminatorToken, GeneratedToken::StmtTerminator) &&
				Syntax.GetRules().CanAttachTopLevelSemicolon;
				if(
					HasPlacedErrorGap(State, PrevChild, Child, Output, &Run) || HasProcessedCodeBoundary(State, PrevChild, Child, Output, &Run)
				) {} else if(IsOnOpenLine(State, Child)) AppendHeredocPendingSeparator(Syntax, Sink);
				else if(IsAfterLabel) Sink.Space();
				else if(!IsAttachSemicolon) AppendStmtSeparator(State, PrevChild, Child, Piece.Head, Sink);
			}
			AppendChild(State, Child, std::move(Piece), Run ? *Run : Output);
			FinishSpanningRun(State, Run, Output);
			IsAfterLabel = Syntax.Is(Child, Role::PrefixLabel) || IsAfterLabel && Syntax.Is(Child, Role::TransparentLabelPrefix);
			PrevChild = Child;
		}
		// 入力の終わり迄続くタグの中身の追加
		FinishOpenEndedRun(State, Run, Output);
		// 入力の終わり迄続く，タグの全体で改行を選ぶタグの終わりの境界の追加（入力の終わりを其のタグの閉じの前とする）
		if(State.OpenEndedGroup != NoGroup) Output.AppendCodeEdge(State.OpenEndedGroup, "", true);
		// 末尾のエラー領域の後の境界の追加
		AppendErrorGapAfter(State, Root, PrevChild, Output);
		// 根の要素の返戻
		co_return Output.Finish(Root, NoGroup);
	}

	/**
	 * 語で閉じる本体の組立関数
	 * 直接の子と節の子の総数 C，代替節の連鎖長 D に対し O(C + D) と子の組立・本体の文数判定・出力生成の総費用
	 * @param State 構築中の状態
	 * @param Id 本体の所有者
	 * @return 構造と文数で配置した要素
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::BuildKeywordBlock(Builder &State, const NodeId Id) {
		// 本体と後続節の組立の準備
		// 本体を持つ子と後続節は独立した配置範囲として組み立てる
		const SyntaxModel &Syntax = State.Syntax;
		const bool IsForced = Syntax.Is(Id, Role::ExpandedBody), IsPattern = Syntax.Is(Id, Role::PatternBranch);
		// 子の展開状態と本体の配置状態の準備
		Emitter Output(State), Sections(State);
		bool IsLastMulti = false, HasBody = false, IsDirectScope = false, HasHeredocHead = false, IsAfterBoundary = false;
		NodeId Prev = NoNode;
		// 見出を先頭の改行で終える本文
		const NodeId HeaderBody = GetHeaderEndingBody(State, Id);
		// 見出と本体及び後続節の配置
		for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
			const bool IsNamed = Syntax.IsNamed(Child);
			// 見出の後送の本文は終端の語の行で見出を終える為，ブロックの種別に依らず本体の範囲を開き，本体を複数行にする
			if(Syntax.Is(Child, Role::DeferredLiteralBody)) {
				if(!IsDirectScope) {
					Output.OpenScope();
					IsDirectScope = true;
				}
				HasHeredocHead = !HasBody;
				Output.Append(co_await BuildHeredocBody(State, Child));
				continue;
			}
			if(!IsNamed && Syntax.IsTokenRole(Child, Role::StmtTerminatorToken)) continue;
			// 自身の範囲を開く子（後続節と，例外節を持つ文の並び）と閉じの語の前での，本体の範囲の終了
			if(
				IsDirectScope && (
					IsNamed &&
					(Syntax.Is(Child, Role::StmtSeq) ? State.Contexts[Child].HasExceptionChild : Syntax.Is(Child, Role::KeywordSection)) ||
					!IsNamed && (HasSingleTokenRole(State, Child, Role::BlockCloseKeyword) || Syntax.IsTokenRole(Child, Role::ClosingBraceToken))
				)
			) {
				Output.CloseScope();
				IsDirectScope = false;
			}
			// 本体を閉じる語と其の前の改行の配置
			if(
				!IsNamed && (HasSingleTokenRole(State, Child, Role::BlockCloseKeyword) || Syntax.IsTokenRole(Child, Role::ClosingBraceToken))
			) {
				const bool IsEmptyCond = !HasBody && HeaderBody == NoNode && Syntax.Is(Id, Role::CondSection);
				const SemanticBoundary *const Kept = IsEmptyCond ? GetErrorGapBefore(Syntax, Child) : nullptr;
				if(IsEmptyCond && !Kept) Output.AppendGenerated(Syntax, Word::CondThen, true);
				Sections.Append(Output.Finish(NoNode, State.NextGroup++));
				Output = Emitter(State);
				// 本体の無い条件の閉じの前のエラー領域の間隙は，語を補うと領域の読みが変わる為，原文の儘保つ（整形仕様 5.4）
				if(Kept) {
					AppendPreservedGap(State, Prev, *Kept, Sections);
					Sections.Append(BuildLeaf(State, Child));
					continue;
				}
				const bool IsCloseOnOpenLine = IsOnOpenLine(State, Child);
				// 平坦形と開始行の続きの閉じの語の前の区切は，本体の無い見出を終える所だけに置く（本体の最後の文の後の `;` は不要，整形仕様 6.2，2.6，行分割仕様 1.3）
				if((State.NoBreakDepth || IsCloseOnOpenLine) && !HasBody && Syntax.ShouldSeparateBeforeClose(Id)) {
					AppendHeredocPendingSeparator(Syntax, Sections);
				} else if(
					// 開始行の続きで始まり本文の後の行で閉じるブロックは，閉じの語を次行に置く（行分割仕様 2.3）
					!State.NoBreakDepth && !IsCloseOnOpenLine &&
					(IsLastMulti || IsPattern || !HasBody && Syntax.ShouldSeparateBeforeClose(Id) || IsOnOpenLine(State, Id))
				) Sections.Break();
				else if(!Sections.IsEmpty()) {
					// 本文を控えた開始行の閉じの同行配置
					if(IsCloseOnOpenLine) Sections.Space();
					else AppendKeywordBoundary(State, Sections);
				}
				Sections.Append(BuildLeaf(State, Child));
				continue;
			}
			// 子の本体・後続節・見出への分類
			const bool IsSeq = Syntax.Is(Child, Role::StmtSeq), IsSection = Syntax.Is(Child, Role::KeywordSection) && !IsSeq;
			const bool IsBody =
			IsSeq || IsNamed && !IsSection && !BodyStructure::IsHeaderField(Syntax, Child) && Syntax.Is(Id, Role::ExplicitKeywordBody);
			// 例外節を含む文列は共有した子の事実から選び，捨てる通常の文列を先に組み立てない
			if(IsBody && IsSeq && State.Contexts[Child].HasExceptionChild) {
				Emitter Sequence(State);
				// 見出の開始行の本文を持つ本体は其の本文迄を，改行を持たない埋込コードの中の本体は其のコードの終わり迄を，開始行の続きに置く（行分割仕様 1.3，整形仕様 5.2）
				if(State.NoBreakDepth || IsContentOnOpenLine(State, Child) || State.Contexts[Child].ContinuesFlatCode) {
					// 開始行の続きの見出の後は，見出を終える区切を要する物だけに `;` を置く（整形仕様 6.5.2）
					if(NeedsHeaderSeparator(Syntax, Id)) AppendHeredocPendingSeparator(Syntax, Output);
					else Output.Space();
				}
				bool IsScope = false;
				NodeId PrevPart = NoNode;
				for(const NodeId Part : Syntax.GetChildrenOf(Child)) {
					if(!Syntax.IsNamed(Part)) continue;
					// 節を除く文と，見出を終える本文を本体の範囲に置く（整形仕様 7.3）
					const bool IsClause = Syntax.Is(Part, Role::KeywordSection);
					if(IsClause && IsScope) Sequence.CloseScope();
					else if(!IsClause && !IsScope) Sequence.OpenScope();
					IsScope = !IsClause;
					if(Syntax.Is(Part, Role::DeferredLiteralBody)) {
						Sequence.Append(co_await BuildHeredocBody(State, Part));
						continue;
					}
					Built Piece = co_await TakeStructured(State, Part);
					if(Piece.Head.Item == NoItem) continue;
					if(!IsClause && HasPlacedErrorGap(State, PrevPart, Part, Sequence, nullptr)) {} else if(
						!State.NoBreakDepth && !IsOnOpenLine(State, Part) && !State.Contexts[Part].ContinuesFlatCode
					) {
						// タグを閉じる境界の前は，タグの改行の配置に従う（整形仕様 7.2.2）
						if(!HasPlacedCloserBoundary(State, Piece.Head, Sequence)) Sequence.Break();
					} else if(!Sequence.IsEmpty()) {
						// 開始行の続きの要素の間は，文の区切を要する所だけに `;` を置く
						if(NeedsStmtSeparator(Syntax, PrevPart, Part, false)) AppendHeredocPendingSeparator(Syntax, Sequence);
						else Sequence.Space();
					}
					AppendChild(State, Part, std::move(Piece), Sequence);
					PrevPart = Part;
				}
				if(IsScope) Sequence.CloseScope();
				Output.Append(Sequence.Finish(Child, NoGroup));
				HasBody = IsLastMulti = true;
				Prev = Child;
				continue;
			}
			// 開始行の続きに置く子（本文で始まる子は本文の先頭の改行が開始行を終える，行分割仕様 1.3）と，改行を持たない埋込コードの中で続く子（整形仕様 5.2）
			const bool IsOpenLine = IsContentOnOpenLine(State, Child) || State.Contexts[Child].ContinuesFlatCode;
			Built Piece;
			if(IsSection) {
				const bool ShouldSeparate =
				IsLastMulti || IsPattern || Output.GetLast().ShouldBreakAfter || Syntax.Is(Child, Role::ExceptionSection) ||
				Syntax.Is(Child, Role::FinalSection);
				Piece = co_await BuildKeywordSection(State, Child, true, ShouldSeparate);
			} else if(IsNamed) Piece = co_await TakeStructured(State, Child);
			else Piece = BuildLeaf(State, Child);
			if(Piece.Head.Item == NoItem && !Syntax.Is(Child, Role::TransparentSection)) continue;
			if(IsBody) {
				// 通常の本体の段と改行の選択（本体の２つ目以降の文の前は文の区切とし，埋込コードの境界の前後は其の境界が文を区切る）
				const bool IsStmtGap =
				HasBody && !IsAfterBoundary && (Piece.Head.Node == NoNode || !Syntax.Is(Piece.Head.Node, Role::CodeBoundary));
				HasBody = true;
				// エラーを含み区切の語を持たない本体は，語を補って１行へ畳まない（補う語がエラーの前後のトークンを変える，整形仕様 5.4）
				const bool IsUnfoldableErrorBody = Syntax.GetNode(Child).Facts.Has(ConstraintKind::ContainsError) && std::ranges::none_of(
					Syntax.GetChildrenOf(Child),
					[&Syntax](const NodeId Part) -> bool {
						// 原文の本体の区切の語かの返戻
						return Syntax.IsTokenRole(Part, Role::CondBodyDelimiterToken) || Syntax.IsTokenRole(Part, Role::IterationBodyDelimiterToken);
					}
				);
				// 本体の直後に後送された本文も本体の改行に数える（行分割仕様 1.3）
				IsLastMulti =
				IsForced || HasHeredocHead || GetBodyStmtCount(State, Child) > 1 || Piece.Head.ShouldBreakBefore || Piece.HasBreak ||
				Syntax.Is(Syntax.GetNextSibling(Child), Role::DeferredLiteralBody) || IsUnfoldableErrorBody;
				// 埋込コードの境界で始まる本体は其の境界が文を区切る為，見出の後に区切の語を要しない（整形仕様 5.2，7.2.1）
				const bool IsBoundaryBody = Piece.Head.Node != NoNode && Syntax.Is(Piece.Head.Node, Role::CodeBoundary);
				// 見出を終える語・区切を自分で持つエラー領域で始まる本体は，同じ物を要しない（整形仕様 5.4）
				const bool HasHeaderEnd = Piece.Head.Node != NoNode && Syntax.GetNode(Piece.Head.Node).Facts.GetExtra().DoesStartWithHeaderEnd;
				// 見出又は前の文の開始行の本文を持つ本体は，其の本文迄を開始行の続きに置き，見出を終える語は其の配置が１つだけ置く（行分割仕様 1.3）
				// 複数行の本体の前の見出を終える語は，終端の無い範囲で終わる見出だけに置く（整形仕様 6.5.2）
				const bool IsSameLineBody = State.NoBreakDepth || IsOpenLine, IsOpenEnded = IsLastMulti && HasTrailingOpenRange(State, Prev);
				if(!IsSameLineBody && Syntax.Is(Id, Role::CondSection) && IsOpenEnded) Output.AppendGenerated(Syntax, Word::CondThen, true);
				else if(!IsSameLineBody && Syntax.Is(Child, Role::IterationSection) && (!IsLastMulti || IsOpenEnded) && !IsBoundaryBody) {
					Output.AppendGenerated(Syntax, Word::IterationDo, true);
				}
				// 空の本体（反復の `do` だけの本体）は，閉じの語の前の境界だけを折れる所とし，折れた閉じの行頭へ空白を残さない
				const bool IsEmptyBody = Piece.Head.Item == NoItem;
				if(!IsDirectScope) Output.OpenScope();
				if(IsStmtGap && HasPlacedErrorGap(State, Prev, Child, Output, nullptr)) {} else if(
					// エラー領域に接する為に原文の儘保った先頭の間隙は，見出を終える語・区切を持つ（整形仕様 5.4）
					IsSameLineBody && Piece.Head.Item != NoItem && Piece.Head.Node == NoNode && GetPreservedAt(Syntax, Child, 0)
				) {
					if(GetEdgeChar(Piece.Head, true) != ';') Output.Space();
				} else if(IsSameLineBody && HasHeaderEnd) {
					if(ShouldInsertSpace(State, Id, Prev, Child, GetPreservedBefore(Syntax, Child))) Output.Space();
				} else if(IsSameLineBody) {
					if(IsStmtGap) AppendHeredocPendingSeparator(Syntax, Output);
					else if(IsBoundaryBody) Output.Space();
					else if(Syntax.Is(Id, Role::CondSection)) Output.AppendGenerated(Syntax, Word::CondThen, true, !IsEmptyBody);
					else if(Syntax.Is(Child, Role::IterationSection)) Output.AppendGenerated(Syntax, Word::IterationDo, true, !IsEmptyBody);
					// 開始行の続きの見出の後は，見出を終える区切を要する物だけに `;` を置く（整形仕様 6.5.2）
					else if(NeedsHeaderSeparator(Syntax, Id)) AppendHeredocPendingSeparator(Syntax, Output);
					else if(!IsEmptyBody) Output.Space();
				} else if(IsLastMulti) {
					IsDirectScope = !IsSeq;
					// タグを閉じる境界で始まる本体の前は，タグの改行の配置に従う（整形仕様 7.2.2）
					if(IsStmtGap) AppendStmtBreak(State, Output);
					else if(!HasPlacedCloserBoundary(State, Piece.Head, Output) && GetEdgeChar(Piece.Head, true) != '\n') Output.Break();
				// タグを閉じる境界で始まる本体の前は，タグの改行の配置に従う（整形仕様 7.2.2）
				} else if(IsStmtGap) AppendStmtBreak(State, Output);
				else if(HasPlacedCloserBoundary(State, Piece.Head, Output)) {} else if(Syntax.Is(Id, Role::CondSection) && !IsBoundaryBody) {
					Output.AppendGenerated(Syntax, Word::CondThen, true, !IsEmptyBody);
				} else if(!IsEmptyBody) Output.Space();
				// 閉じの語で終わる本体の其の語（本体の組立が既に出した語は重ねない）
				const NodeId Closer = Syntax.Is(Child, Role::TransparentSection) && State.Contexts[Child].HasKeywordClose ?
				Syntax.GetChild(Child, Syntax.GetChildCount(Child) - 1) :
				NoNode;
				const bool HasBuiltCloser = Piece.Tail.Node == Closer;
				IsAfterBoundary = Piece.Tail.Node != NoNode && Syntax.Is(Piece.Tail.Node, Role::CodeBoundary);
				AppendChild(State, Child, std::move(Piece), Output);
				if(!IsDirectScope) Output.CloseScope();
				if(Closer != NoNode && !HasBuiltCloser) {
					// 開始行の続きの閉じの語の前は折らない（行分割仕様 1.3）
					if(IsLastMulti && !IsOnOpenLine(State, Closer)) Output.Break();
					else if(IsEmptyBody) Output.Soft(" ");
					else Output.Space();
					Output.Append(BuildLeaf(State, Closer));
				}
			} else if(IsSection) {
				// 前の境界を含む節の範囲の確定と，グループの外への後続節の分離
				if(!HasBody && HeaderBody == NoNode && Syntax.Is(Id, Role::CondSection)) Output.AppendGenerated(Syntax, Word::CondThen, true);
				Sections.Append(Output.Finish(NoNode, State.NextGroup++));
				Output = Emitter(State);
				HasBody = true;
				IsLastMulti = Piece.HasExpandedKeywordTail;
				AppendChild(State, Child, std::move(Piece), Output);
			} else {
				// 見出の残りのトークンと子の配置
				if(
					!HasPlacedErrorGap(State, Prev, Child, Output, nullptr) && Prev != NoNode &&
					ShouldInsertSpace(State, Id, Prev, Child, Syntax.GetNode(Id).Facts.GetBoundaryBefore(Syntax.GetNode(Child).Idx))
				) Output.Space();
				AppendChild(State, Child, std::move(Piece), Output);
			}
			Prev = Child;
		}
		// 本体の要素の返戻
		if(Sections.IsEmpty()) co_return Output.Finish(Id, State.NextGroup++);
		Sections.Append(Output.Finish(NoNode, State.NextGroup++));
		// 節境界を持つブロックの返戻
		co_return Sections.Finish(Id, NoGroup);
	}

	/**
	 * 中間表現の構築関数（整形仕様 7.1）
	 * 正規化後の構文だけを読み，原文・コメント・行幅を参照しない
	 * 最上位の文・宣言を行毎に置き，空行の規則を宣言の構造種別から記録する
	 * 構文を１度辿りながら要素をドキュメント順の列へ書く
	 * 構文・出力要素数 N，トークン長 B，グループ数 G と条件付断片の境界の記録数 C に対し期待 O(N + B + G + C)
	 * @param Syntax 読取専用の正規化後の構文（配置の段が読む性質は要素の属性として書く）
	 * @return 幅非依存の中間表現
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	FormatIR Canonicalizer::Build(const SyntaxModel &Syntax) {
		// 工程の入口での中断の確認
		ParserAllocator::CheckInterruption();
		// 列の書込器と構築状態の準備
		FormatWriter Writer(Syntax);
		FormatSpan Document;
		{
			// 組立の文脈・控え・フレームは，列を完了する前に解放する
			Builder State{Syntax, Writer};
			PrepareContexts(State);
			if(const NodeId Root = Syntax.GetRoot(); Syntax.GetNode(Root).Children.empty()) {
				// 子を持たない根は，字を持たなくても根のノードのトークンとして置く
				Document = BuildLeaf(State, Root).Span;
				if(Document.First == NoItem) {
					FormatItem Empty;
					Empty.Text = Writer.Keep({});
					Empty.Node = Root;
					Writer.Append(Writer.Write(Empty), Document);
				}
			} else if(Syntax.Is(Root, Role::MarkupContainer)) Document = BuildMarkup(State, Root).Run().Span;
			// 入力全体を覆うエラー領域は，最上位の並びの中のエラー領域と同じく子のトークンと其の間隙を保つ１つの文として組み立てる（整形仕様 5.4）
			else if(Syntax.Is(Root, Role::Error)) Document = TakeStmt(State, Root).Run().Span;
			else {
				// 最上位と型のメンバーの並びの空行の規則
				CollectBlankRules(State, Root, true);
				Document = BuildTopLevel(State, Root).Run().Span;
			}
		}
		// 繋いだドキュメント全体の区間を１度辿ったドキュメント順の列の返戻
		return Writer.Finish(Document);
	}
} // namespace Core
