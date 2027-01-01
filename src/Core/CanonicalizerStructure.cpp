#include "Canonicalizer.hpp"
#include "BodyStructure.hpp"
#include "FormatIR.hpp"
#include "NodeId.hpp"
#include "SignatureExtractor.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include "../Util/FormatLimitExceeded.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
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
	 * セミコロンだけの空文の判定関数
	 * 全ノードのテキスト長を保持せず，候補の文だけを２バイトで打ち切って数える
	 * 空文候補の訪問ノード数 N に対し O(N)
	 * @param Syntax 構文モデル
	 * @param Id 文
	 * @return セミコロン１バイトだけを持つ式文なら `true`
	 * @throws std::bad_alloc 候補の走査枠のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
	 */
	bool Canonicalizer::IsEmptyStmt(const SyntaxModel &Syntax, const NodeId Id) {
		// 独立した空文の役割の返戻
		if(Syntax.Is(Id, Role::EmptyStmt)) return true;
		// 元の空文の役割と先頭のセミコロンを持たない文の返戻
		if(
			!Syntax.Is(Id, Role::ExprStmt) ||
			!(Syntax.IsTokenRole(Id, Role::StmtTerminatorToken) || Syntax.IsTokenRole(Syntax.GetChild(Id, 0), Role::StmtTerminatorToken))
		) return false;
		size_t Bytes = 0;
		// ２バイト以上の本文が無く，１バイトのセミコロンを持つ事の返戻
		return !SyntaxModel::HasNodeMatching(
			Syntax,
			Id,
			[&Syntax, &Bytes](const NodeId Part) -> bool {
				// 空文候補のテキストの確認
				const std::string_view Text = Syntax.GetNode(Part).Lexeme;
				// １バイトを超える候補の走査を止める事の返戻
				if(Text.size() > 1 || Bytes && !Text.empty()) return true;
				Bytes += Text.size();
				// 次の部品の計数を続ける事の返戻
				return false;
			}
		) && Bytes == 1;
	}

	/**
	 * 直前の兄弟の終端のセミコロンの判定関数
	 * パーサーが前の構文の終端を独立した子として読んだ形（C++ の型の要求 `typename T::Unit;` の `;`）を前の子の終端として扱う
	 * 原文の儘保つ構文は１つの葉の為，其の終端の有無は末尾の字で決める
	 * コロンで終わるラベル・節見出の後のセミコロンは其の対象の空文であり，終端として扱わない
	 * 行末で終わるディレクティブの後のセミコロンは次の行の文であり，終端として扱わない
	 * O(1)
	 * @param Syntax 構文モデル
	 * @param Id 子
	 * @return セミコロンだけを子に持ち，終端もコロンも末尾に無いディレクティブでない名前付の兄弟の直後に在れば `true`
	 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
	 */
	bool Canonicalizer::IsDetachedTerminator(const SyntaxModel &Syntax, const NodeId Id) {
		// 直前の兄弟
		const NodeId Prev = Syntax.GetPrevSibling(Id);
		// 終端・コロンで終わらない名前付の兄弟に続くセミコロンだけの子かの返戻
		return Prev != NoNode && Syntax.IsNamed(Prev) && !Syntax.IsEdgeCharRole(Syntax.GetLastEdge(Prev), Role::StmtTerminatorTail) &&
		!Syntax.HasLastTokenRole(Prev, Role::ColonToken) && !BodyStructure::IsDirective(Syntax, Prev) &&
		Syntax.GetChildCount(Id) == 1 && Syntax.IsTokenRole(Syntax.GetChild(Id, 0), Role::StmtTerminatorToken);
	}

	/**
	 * 本体の文の数の取得関数（整形仕様 7.2）
	 * 見出の部品と後送の本文を除き，０・１・２以上の文数を構築中に共有する
	 * 埋込コードのタグを区切るだけの境界は，他に文の無い本体だけで１文とする
	 * 最初の照会で検査する子数 C に対し O(C)，以後の照会は O(1)
	 * @param State 構築中の状態
	 * @param Id ノード
	 * @return 本体の文の数（２で頭打）
	 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
	 */
	size_t Canonicalizer::GetBodyStmtCount(Builder &State, const NodeId Id) {
		// 共有済の文数の参照
		const SyntaxModel &Syntax = State.Syntax;
		uint8_t &Count = State.Contexts[Id].BodyStmtCount;
		// 共有した文数の返戻
		if(Count < 3) return Count; // ３は文数が未計数である事を表す番兵
		// 本体其の物が独立した空文なら１文として控える
		Count = IsEmptyStmt(Syntax, Id) ? 1 : 0;
		// 空文の文数の返戻
		if(Count) return Count;
		// 最初に必要に為った本体だけを，２文迄１度数える
		bool HasSilentBoundary = false;
		Core::SyntaxModel::ForEachStmtOf(
			Syntax,
			Id,
			// 見出の部品を除いた文の計数の継続条件
			[&](const NodeId Child) -> bool {
				// 見出の部品を数えない継続の返戻
				if(BodyStructure::IsHeaderField(Syntax, Child)) return true;
				if(Syntax.GetNode(Child).Facts.GetExtra().IsSilentBoundary) {
					HasSilentBoundary = true;
					// タグを区切るだけの境界を数えない継続の返戻
					return true;
				}
				// ２文目を数える迄の継続の返戻
				return ++Count < 2;
			}
		);
		if(!Count && HasSilentBoundary) Count = 1;
		// 本体の文の数の返戻
		return Count;
	}

	/**
	 * 本体の文を持つかの判定関数
	 * 最初の照会で検査する子数 C に対し O(C)，以後の照会は O(1)
	 * @param State 構築中の状態
	 * @param Id ノード
	 * @return 本体の文を１つでも持てば `true`
	 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
	 */
	bool Canonicalizer::HasBodyStmt(Builder &State, const NodeId Id) {
		// 本体の文の有無の返戻
		return GetBodyStmtCount(State, Id);
	}

	/**
	 * 併記した宣言子の有無の判定関数
	 * 型や初期化子の中のカンマを数えず，宣言子の並びの直接の区切だけを読む
	 * 直接の子数 C に対し O(C)，作業領域 O(1)
	 * @param Syntax 構文モデル
	 * @param Id 宣言
	 * @return 宣言子の並びの区切が在れば `true`
	 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
	 */
	bool Canonicalizer::HasMultipleDeclarators(const SyntaxModel &Syntax, const NodeId Id) {
		// 名前と値を別々に並べる宣言の左辺の照会
		NodeId Host = Syntax.GetFieldChild(Id, ChildRole::Left);
		if(Host == NoNode) {
			Host = Id;
			NodeId Spec = NoNode;
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
				if(Syntax.Is(Child, Role::CommaDecl)) {
					Host = Child;
					break;
				}
				if(!Syntax.IsNamed(Child)) continue;
				if(Spec == NoNode) Spec = Child;
				else {
					Spec = NoNode;
					break;
				}
			}
			if(Host == Id && Syntax.GetFieldChild(Spec, ChildRole::Name) != NoNode) Host = Spec;
		}
		// 宣言子の直接の区切の有無の返戻
		return SyntaxModel::HasChildMatching(
			Syntax,
			Host,
			[&Syntax](const NodeId Child) -> bool {
				// 並びの直接のカンマかの返戻
				return Syntax.IsTokenRole(Child, Role::CommaToken);
			}
		);
	}

	/**
	 * 宣言の分割で束縛と宣言の読みが変わらないかの判定関数（整形仕様 6.7）
	 * 並列の名前と値を持つ宣言は，後の初期値が前の名前を参照すると束縛開始が変わる
	 * ネストした関数の値を外側の宣言毎に辿り直さない様に，大きな値は構築で共有する位置の表で引く
	 * 名前数 D，初期値のノード数 S，構文のノード数 N に対し平均 O(D + min(S, D log N))，位置の表は構築毎に１度，内部化した名前数 U に対し O(N + U)
	 * @param Syntax 構文モデル
	 * @param Shape 宣言の部品
	 * @param References 構築で共有する位置の表（無ければ此の判定だけで作る）
	 * @return 分割しても束縛と宣言の読みを保つなら `true`
	 * @throws std::bad_alloc 前の名前の集合又は位置の表のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
	 */
	bool Canonicalizer::CanSplitDecl(const SyntaxModel &Syntax, const CommaDecl &Shape, NameReferenceIndex *const References) {
		// 既存の束縛を再代入し得る宣言は，分割すると新しい束縛へ変わる
		// 既存の束縛を変える分割と，宣言と読めなく為る分割の拒否の返戻
		if(Syntax.GetNode(Shape.Node).Facts.CanReassignExistingBinding || Syntax.HasInseparableDeclarator(Shape)) return false;
		// 並列の初期化でない宣言の返戻
		if(Shape.Lists.size() < 2) return true;
		// 共有の位置の表が無い場合は此の判定だけの表を使う
		NameReferenceIndex Local;
		NameReferenceIndex &Index = References ? *References : Local;
		std::unordered_set<uint32_t> Names;
		Names.reserve(Shape.Lists.front().Items.size());
		EvaluationOrderUse Prior;
		for(size_t Idx = 0; Idx < Shape.Lists.front().Items.size(); ++Idx) {
			if(!Syntax.Is(Shape.Node, Role::ConstantDeclNode)) {
				EvaluationOrderUse Use;
				for(const NodeId Val : Shape.Lists[1].Items[Idx]) {
					const EvaluationOrderUse Part = Index.GetOrderUse(Syntax, Val);
					Use.HasEvent = Use.HasEvent || Part.HasEvent;
					Use.HasRead = Use.HasRead || Part.HasRead;
				}
				// 並列の初期化で定まらない評価順を定める分割の拒否の返戻
				if(!Prior.CanShareList(Use)) return false;
				Prior.HasEvent = Prior.HasEvent || Use.HasEvent;
				Prior.HasRead = Prior.HasRead || Use.HasRead;
			}
			// 後の初期値の束縛を変える分割の拒否の返戻
			for(const NodeId Val : Shape.Lists[1].Items[Idx]) if(Index.HasReference(Syntax, Val, Names)) return false;
			if(const NodeId Name = Shape.Lists.front().Items[Idx].front(); !Syntax.GetNode(Name).Facts.DoesDiscardBinding) {
				Names.insert(Syntax.GetCmpNameIdx(Name));
			}
		}
		// 束縛開始を変える依存が無い事の返戻
		return true;
	}

	/**
	 * 未登録のノードの構造化の控えを位置の変わらない枠へ格納する関数
	 * 取出済の枠を先に再使用する
	 * 格納回数 K に対し償却 O(K)
	 * @param State 構築中の状態
	 * @param Id 控えの所有者
	 * @param Piece 組立済の要素
	 * @return 格納した控え
	 * @throws std::bad_alloc 控えの領域又は其の管理列を確保出来ない場合
	 * @throws std::length_error 管理列の要素数が上限を超える場合
	 */
	const Canonicalizer::Built *Canonicalizer::StoreStructured(Builder &State, const NodeId Id, Built &&Piece) {
		// 控えを格納する枠の選択
		BuiltSlot *Slot = State.FreeStructured;
		if(Slot) State.FreeStructured = Slot->Next;
		else {
			// 参照を移動させない領域を，必要に為った時だけ一定数ずつ確保する
			if(State.NextStructured == Builder::StructuredBlockSize) {
				State.StructuredBlocks.push_back(std::make_unique<std::array<BuiltSlot, Builder::StructuredBlockSize>>());
				State.NextStructured = 0;
			}
			Slot = &(*State.StructuredBlocks.back())[State.NextStructured++];
		}
		Slot->Value = std::move(Piece);
		EditContext(State, Id).Structured = Slot;
		// 控えの返戻
		return &Slot->Value;
	}

	/**
	 * 登録済の構造化の控えを取り出し，枠を空き列へ戻す関数
	 * 呼出側は此のノードが控えを持つ事を確認する
	 * O(1)
	 * @param State 構築中の状態
	 * @param Id 控えを持つノード
	 * @return 所有を移した組立済の要素
	 */
	Canonicalizer::Built Canonicalizer::ReleaseStructured(Builder &State, const NodeId Id) {
		// 控えの所有権の取出
		BuiltSlot *const Slot = std::exchange(EditContext(State, Id).Structured, nullptr);
		Built Result = std::move(Slot->Value);
		Slot->Next = State.FreeStructured;
		State.FreeStructured = Slot;
		// 控えから取り出した要素の返戻
		return Result;
	}

	/**
	 * 構造化の控えを作業列で取り出す関数
	 * O(1)
	 * @param State 構築中の状態
	 * @param Id 控えを持つノード
	 * @return 控えた組立の所有を移した結果
	 * @throws std::bad_alloc 作業列又はフレームのメモリーを確保出来ない場合
	 * @throws std::length_error 作業列が保持領域の最大長を超える場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::TakeStoredStructured(Builder &State, const NodeId Id) {
		// 控えの所有を移した結果の返戻
		co_return ReleaseStructured(State, Id);
	}

	/**
	 * 構造化の控えの取出関数
	 * 初回に訪問する構文・生成要素の延数 N とテキストの総長 B に対し期待値 O(N + B)，控えの取出は期待値 O(1)
	 * @param State 構築中の状態
	 * @param Id ノード
	 * @return 構造化の要素（控えから除く）
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::TakeStructured(Builder &State, const NodeId Id) {
		// 封止中の平坦形の返戻
		if(State.NoBreakDepth) return BuildFlat(State, Id);
		// 構造化の控えの返戻
		if(State.Contexts[Id].GetExtra().Structured) return TakeStoredStructured(State, Id);
		// 新たに組み立てた要素の返戻
		return BuildStructured(State, Id);
	}

	/**
	 * 末尾の区切の追加関数
	 * 最上位の文の後の，独立した文でない `;` / `,` は，前の文の要素と共に出す
	 * 末尾の区切記法のテキスト長 B に対し O(B)
	 * @param State 構築中の状態
	 * @param Id 文のノード
	 * @param Output 組立中の出力
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
	 */
	void Canonicalizer::AppendTrailingSeparator(Builder &State, const NodeId Id, Emitter &Output) {
		// 末尾の区切の追加
		const SyntaxModel &Syntax = State.Syntax;
		const NodeId Next = Syntax.GetNextSibling(Id);
		// プリプロセッサーディレクティブの区切は親が出し，最上位の文を改行で区切れる場合の `;` も重ねない
		// 後に必要な区切が無い文又は，後続の区切が独立した空文である場合の終了
		if(
			Next == NoNode || Syntax.IsNamed(Next) || Syntax.Is(Next, Role::EmptyStmt) ||
			!Syntax.IsTokenRole(Next, Role::StmtTerminatorToken) && !Syntax.IsTokenRole(Next, Role::CommaToken) ||
			Syntax.GetRules().CanOmitTrailingSemicolon && Syntax.IsTokenRole(Next, Role::StmtTerminatorToken) ||
			Syntax.Is(Syntax.GetParentOf(Id), Role::PreprocBranch)
		) return;
		if(
			!Output.IsTailRole(Syntax, Role::StmtTerminatorToken, GeneratedToken::StmtTerminator) &&
			!Output.IsTailRole(Syntax, Role::CommaToken, GeneratedToken::ListSeparator)
		) Output.Append(BuildLeaf(State, Next));
		// 終了
		return;
	}

	/**
	 * Ruby の展開を続けるかの判定関数（整形仕様 2.4 の「空の本体は畳む」の裏返）
	 * 最初の照会で検査する子数 C に対し O(C)，以後の照会は O(1)
	 * @param State 構築中の状態
	 * @param Id ノード
	 * @return 本体の文が在るか畳むと構文エラーに為れば `true`
	 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
	 */
	bool Canonicalizer::ShouldExpandKeywordBody(Builder &State, const NodeId Id) {
		// 展開を続けるかの返戻
		return HasBodyStmt(State, Id) || State.Syntax.ShouldSeparateBeforeClose(Id);
	}

	/**
	 * Kotlin の `->` の後の値の `if` 式かの判定関数
	 * @param State 構築中の状態（構築の文脈を持つ物）
	 * @param Id `if` 式
	 * @return `when` の枝・ラムダの値の `if` 式なら `true`
	 */
	bool Canonicalizer::IsArrowValBody(const Builder &State, const NodeId Id) {
		// 値の本体かの返戻
		return State.Contexts[Id].IsArrowVal;
	}

	/**
	 * ヒアドキュメントの本体の組立関数
	 * 本体の先頭の改行を保ち，終端の語の後の境界は後続の配置へ委ねる
	 * 本文のテキスト長 L とノード数 N に対し O(L + N) と子の組立・出力生成の総費用
	 * @param State 構築中の状態
	 * @param Body ヒアドキュメントの本体
	 * @return 後続の必須境界を持つ本文（空の本体なら空の組立）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::BuildHeredocBody(Builder &State, const NodeId Body) {
		// ヒアドキュメントの本体の追加
		const SyntaxModel &Syntax = State.Syntax;
		if(!Syntax.GetChildrenOf(Body).empty()) {
			Built Piece = co_await BuildFlat(State, Body);
			Piece.Tail.ShouldBreakAfter = true;
			// 補間式を含む本文の返戻
			co_return Piece;
		}
		const std::string_view Text = Syntax.GetNode(Body).Lexeme;
		// 空の本体の読飛しの返戻
		if(Text.empty()) co_return Built();
		// 本文に含まれる先頭の改行を使い，次の文の境界は其の文の配置時に生成する
		Built Piece;
		FormatWriter &IR = State.IR;
		IR.Append(IR.Write(MakeVerbatim(IR, Text, Body)), Piece.Span);
		Piece.Head.Item = State.NextItem++;
		Piece.Head.Node = Body;
		Piece.Head.Kind = FormatItemKind::Verbatim;
		Piece.Head.FirstChar = static_cast<unsigned char>(Text.front());
		Piece.Head.LastChar = static_cast<unsigned char>(Text.back());
		Piece.Head.DoesEndWithNewline = Text.back() == '\n';
		Piece.Head.DoesEndWithSpace = Text.back() == ' ';
		Piece.Tail = Piece.Head;
		Piece.Tail.ShouldBreakAfter = true;
		Piece.HasBreak = true;
		// 組立済の本文の返戻
		co_return Piece;
	}

	/**
	 * 部分木の後の境界が本文を控えたヒアドキュメントの開始行の続きに在るかの判定関数
	 * 本文は開いた順に続く為，部分木より前で開いた開始と部分木の開始の和が部分木の本文の数を超えれば，部分木の後の境界は其の開始と同じ行に在る
	 * O(1)
	 * @param State 構築中の状態（部分木の集計を持つ）
	 * @param Id 部分木の根（自身を含む）
	 * @return 部分木の後に本文が未だ無い開始が在るか
	 */
	bool Canonicalizer::IsOpenAfter(const Builder &State, const NodeId Id) {
		// 本文を後送するトークンを持たない記法と，文書順で部分木の後に残る開始の有無の返戻
		return !State.Heredocs.empty() && State.Heredocs[Id].OpenBefore + State.Heredocs[Id].Begins > State.Heredocs[Id].Bodies;
	}

	/**
	 * 部分木の最初のトークンが本文を控えたヒアドキュメントの開始行の続きに在るかの判定関数
	 * 本文は開いた順に続く為，部分木より前で開き本文が未だ無い開始が在れば，部分木の前の境界は其の開始と同じ行に在る
	 * O(1)
	 * @param State 構築中の状態（部分木の集計を持つ）
	 * @param Id 部分木の根（自身を含む）
	 * @return 部分木より前で開き本文が未だ無い開始が在るか
	 */
	bool Canonicalizer::IsOnOpenLine(const Builder &State, const NodeId Id) {
		// 本文を後送するトークンを持たない記法と，部分木より前で開き本文が未だ無い開始の有無の返戻
		return !State.Heredocs.empty() && State.Heredocs[Id].OpenBefore;
	}

	/**
	 * 最初の子が後送の本文の部分木かの判定関数
	 * 其の部分木は前の開始行の続きに置く子を持たず，本文の先頭の改行が開始行を終える（行分割仕様 1.3）
	 * O(1)
	 * @param Syntax 構文モデル
	 * @param Id 部分木の根
	 * @return 最初の子が後送の本文か（本文より前の開括弧等のトークンは開始行の続きに在る）
	 */
	bool Canonicalizer::StartsWithDeferredBody(const SyntaxModel &Syntax, const NodeId Id) {
		// 最初の子が後送の本文かの返戻
		return Syntax.Is(Syntax.GetChild(Id, 0), Role::DeferredLiteralBody);
	}

	/**
	 * 部分木の最初の子が本文を控えたヒアドキュメントの開始行の続きに在るかの判定関数
	 * 其の開始が在れば，部分木の最初の子から其の本文迄の子は其の開始行の続きに在る（行分割仕様 1.3）
	 * 最初の子が本文の部分木は，其の本文の先頭の改行が開始行を終え，開始行の続きに置く子を持たない
	 * O(1)
	 * @param State 構築中の状態（部分木の集計を持つ）
	 * @param Id 部分木の根（自身を含む）
	 * @return 部分木より前で開き本文が未だ無い開始が在り，最初の子が本文でないか
	 */
	bool Canonicalizer::IsContentOnOpenLine(const Builder &State, const NodeId Id) {
		// 部分木の前の境界が開始行の続きに在り，最初の子が本文でないかの返戻
		return IsOnOpenLine(State, Id) && !StartsWithDeferredBody(State.Syntax, Id);
	}

	/**
	 * 部分木の全体が本文を控えたヒアドキュメントの開始行の続きに在るかの判定関数
	 * 開始行の続きで始まり本文を持たない部分木は，本文の先頭の改行より前で終わる
	 * O(1)
	 * @param State 構築中の状態（部分木の集計を持つ）
	 * @param Id 部分木の根（自身を含む）
	 * @return 開始行の続きで始まり本文を持たないか
	 */
	bool Canonicalizer::IsWithinOpenLine(const Builder &State, const NodeId Id) {
		// 開始行の続きで始まり本文を持たないかの返戻
		return IsOnOpenLine(State, Id) && !State.Heredocs[Id].Bodies;
	}

	/**
	 * 開始行の続きで開き本文の後の行で閉じる括弧の閉じかの判定関数
	 * 開きの後は開始行の続きで折れず，閉じは本文の必須改行より後の行に在る為，括弧の対は展開形と為り閉じを次行の先頭に置く（行分割仕様 2.3）
	 * O(1)
	 * @param State 構築中の状態（部分木の集計を持つ）
	 * @param Owner 閉じを子に持つノード
	 * @param Child 置く子
	 * @return 開始行の続きで始まるノードの，開始行の続きに無い閉括弧か
	 */
	bool Canonicalizer::IsClosedAfterInheritedBody(const Builder &State, const NodeId Owner, const NodeId Child) {
		// 括弧の閉じかの判定
		const SyntaxModel &Syntax = State.Syntax;
		const bool IsCloser =
		Syntax.IsTokenRole(Child, Role::ClosingParenToken) || Syntax.IsTokenRole(Child, Role::ClosingSquareToken) ||
		Syntax.IsTokenRole(Child, Role::ClosingBraceToken);
		// 開始行の続きで始まるノードの，開始行の続きに無い閉じかの返戻
		return IsCloser && IsOnOpenLine(State, Owner) && !IsOnOpenLine(State, Child);
	}

	/**
	 * 見出の開始行を先頭の改行で終える後送の本文の取得関数
	 * 原文の順で見出の最後の部品（部品を持たない節は見出の語）の次の末端が後送の本文なら，其の本文の先頭の改行が見出を終え，本文は本体の始まりに為る（行分割仕様 1.3，整形仕様 5.6，7.3）
	 * 見出を終える区切 (`then`, `do`, `;`) とコメントは投影後の構文に残らない為，次の末端は見出の次の兄弟，無ければ節の次の兄弟の始まりに在る
	 * 終端の無い範囲で終わる見出は，改行の前でも其の構文上必要な区切を保持する為，本文が見出を終えない（整形仕様 6.5.2）
	 * 節の子数 C，次の兄弟の深さ D，見出の末尾の判定で訪問するノード数 N に対し O(C + D + N)
	 * @param State 構築中の状態（部分木の集計と末端の経路を持つ）
	 * @param Id 節又は語で閉じる本体の所有者
	 * @return 見出を終える後送の本文（無ければ `NoNode`）
	 */
	NodeId Canonicalizer::GetHeaderEndingBody(const Builder &State, const NodeId Id) {
		// 本文を後送するトークンを持たない記法の返戻
		if(State.Heredocs.empty()) return NoNode;
		const SyntaxModel &Syntax = State.Syntax;
		// 見出の最後の部品
		NodeId Header = NoNode;
		for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
			if(Syntax.IsNamed(Child) ? BodyStructure::IsHeaderField(Syntax, Child) : Header == NoNode) Header = Child;
		}
		// 見出の後の最初の末端（本文は其の根）への到達
		NodeId Node = Syntax.GetNextSibling(Header);
		if(Node == NoNode) Node = Syntax.GetNextSibling(Id);
		while(!Syntax.Is(Node, Role::DeferredLiteralBody) && Syntax.GetChildCount(Node)) Node = Syntax.GetChild(Node, 0);
		// 見出を終える後送の本文の返戻
		return Syntax.Is(Node, Role::DeferredLiteralBody) && !HasTrailingOpenRange(State, Header) ? Node : NoNode;
	}

	/**
	 * 多行の並びの末尾のカンマの生成形式の取得関数
	 * 閉じの前で改行した並びにカンマを要するかは投影済の形式から決める
	 * 生成形式の数 F と閉じの端の探索で訪問するノード数 N に対し O(F + N)
	 * @param Syntax 構文モデル
	 * @param Container 並び
	 * @param Last 閉じの前の子
	 * @param Closer 閉じのトークン
	 * @param IsBroken 並びを複数行へ展開するか
	 * @return カンマを補う生成形式（適用条件を満たさなければ `nullptr`）
	 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
	 */
	const CanonicalForm *Canonicalizer::TrailingCommaForm(
		const SyntaxModel &Syntax,
		const NodeId Container,
		const NodeId Last,
		const NodeId Closer,
		const bool IsBroken
	) {
		// 多行の並びの末尾のカンマの生成形式の取得
		const CanonicalForm *const Form = Syntax.GetFormOf(Container, FormOperation::TrailingComma);
		// 投影した適用条件を満たす並びの生成形式の返戻
		return Form && Form->CanAddTrailingComma(IsBroken, Syntax.IsNamed(Last), Syntax.GetFirstChar(Closer)) ? Form : nullptr;
	}

	/**
	 * 条件の枝が本体でなくディレクティブの行で終わるかの判定関数
	 * O(1)
	 * @param Syntax 構文モデル
	 * @param Branch 条件の枝
	 * @return 指示の語・見出の部品・ディレクティブを終える改行で終わる枝なら `true`
	 * @throws std::out_of_range ノードが表に無い場合
	 */
	bool Canonicalizer::DoesDirectiveEndBranch(const SyntaxModel &Syntax, const NodeId Branch) {
		const NodeId Last = Syntax.GetChild(Branch, Syntax.GetChildCount(Branch) - 1);
		// 最後の部品が本体の構文でない事の返戻
		return Last == NoNode || Syntax.Is(Last, Role::PreprocDirectiveOpen) || Syntax.Is(Last, Role::PreprocDirectiveClose) ||
		BodyStructure::IsHeaderField(Syntax, Last) || std::string_view(Syntax.GetNode(Last).Lexeme).ends_with('\n');
	}

	/**
	 * 行を占めるディレクティブとの境界かの判定関数（整形仕様 2.1，5.7）
	 * 行のプリプロセッサーディレクティブと条件のブロックは行頭から行末迄を占める為，組立の完了時に其の先頭の前と末尾の後を必須の改行とする
	 * 本体で終わる条件の枝の末尾は其の本体の組立が決める為，ディレクティブの行で終わる枝だけを含める
	 * 親に記録された境界の数 B に対し O(log(B + 1))
	 * @param Syntax 構文モデル
	 * @param Prev 末尾の後を判定するノード（無ければ `NoNode`）
	 * @param Next 先頭の前を判定するノード（無ければ `NoNode`）
	 * @return 間を改行する境界なら `true`
	 * @throws std::out_of_range ノード又は境界が表の範囲外の場合
	 */
	bool Canonicalizer::IsDirectiveLineBoundary(const SyntaxModel &Syntax, const NodeId Prev, const NodeId Next) {
		// 前の兄弟がディレクティブの行又は条件のブロックの終わりか，後の兄弟がディレクティブで始まるかの返戻
		// 行の途中のエラー領域に接する境界は，投影が記録した間隙に従う（整形仕様 5.4）
		return Syntax.Is(Prev, Role::HardLineDirective) && !GetErrorGapBefore(Syntax, Syntax.GetNextSibling(Prev)) ||
		Syntax.Is(Prev, Role::PreprocLine) || Syntax.Is(Prev, Role::PreprocBranch) && DoesDirectiveEndBranch(Syntax, Prev) ||
		Syntax.Is(Next, Role::HardLineDirective) || Syntax.Is(Next, Role::Preproc) || Syntax.Is(Next, Role::PreprocLine);
	}

	/**
	 * 後の改行が読みを決める属性・アノテーションかの判定関数（整形仕様 2.1）
	 * 投影が後の改行を保つとしたアノテーションは，文の全体に付く
	 * 実引数の無い属性と同じ行に，括弧で囲むだけの部分を続けると属性の実引数と読まれる為，入力と同じく別の行に置く（Swift のクロージャーの `@Alpha` の次の行の `(count: Int) in`）
	 * 属性の子の数 C と親の境界の数 B に対し O(C + log(B + 1))
	 * @param Syntax 構文モデル
	 * @param Id 判定するノード
	 * @return 後の兄弟との間を改行する属性・アノテーションなら `true`
	 */
	bool Canonicalizer::IsDetachedAttribute(const SyntaxModel &Syntax, const NodeId Id) {
		const NodeId Next = Syntax.GetNextSibling(Id);
		if(Syntax.Is(Id, Role::Annotation) && Next != NoNode) {
			const SemanticBoundary *const Kept = GetPreservedBefore(Syntax, Next);
			// 付く範囲を決める改行を後に保つアノテーションかの返戻
			return Kept && Kept->Src == PreservedSrc::HiddenContent;
		}
		const KindDef *const Def = Syntax.GetNode(Id).Kind.Def;
		// 同じ行の記号を取り込む属性でないか，既に実引数を持つ場合の返戻
		if(
			!Def || Def->SameLineFollowers.empty() || !Syntax.Is(Id, Role::Attribute) ||
			Syntax.HasTokenRoleChild(Id, Role::OpeningParenToken)
		) return false;
		const uint32_t Count = Syntax.GetChildCount(Next);
		// 後の兄弟の全体が括弧で囲まれて居るかの返戻
		return Count && Syntax.IsTokenRole(Syntax.GetChild(Next, 0), Role::OpeningParenToken) &&
		Syntax.IsTokenRole(Syntax.GetChild(Next, Count - 1), Role::ClosingParenToken);
	}

	/**
	 * 組立済の端の間が必須の改行かの判定関数（整形仕様 2.1，5.7）
	 * 行を占めるディレクティブとヒアドキュメントの終端は，其れを端に持つ外側の組立の境界でも改行を要する
	 * O(1)
	 * @param Last 前の組立の末尾
	 * @param Head 後の組立の先頭
	 * @return 間を改行する境界なら `true`
	 */
	bool Canonicalizer::IsRequiredLineBoundary(const EdgeItem Last, const EdgeItem Head) {
		// 前の末尾の後か後の先頭の前に改行を要するかの返戻
		return Last.ShouldBreakAfter || Head.ShouldBreakBefore;
	}

	/**
	 * 展開した閉括弧の後の改行の判定関数
	 * 行頭の閉波括弧に閉括弧が続く場合は改行するが，自動の文区切を招く文法では改行しない（行分割仕様 1.2）
	 * @param Syntax 構文モデル
	 * @param NextHead 後続の先頭の要素
	 * @param Output 組立中の出力
	 * @return 後続の閉括弧を次の行へ送るなら `true`
	 */
	bool Canonicalizer::ShouldBreakAfterExpandedBrace(const SyntaxModel &Syntax, const EdgeItem NextHead, const Emitter &Output) {
		// 閉波括弧の後の改行が自動のセミコロンを招く文法と，行頭の閉波括弧で終わらない場合に送らない事の返戻
		if(
			Syntax.GetRules().HasAutomaticLineTerminator || NextHead.Item == NoItem ||
			!Output.IsTailRole(Syntax, Role::ClosingBraceToken, GeneratedToken::BlockClose) || !Output.GetPreceding().DoesEndWithNewline
		) return false;
		// 後続が閉括弧かの返戻
		return IsEdgeBracket(Syntax, NextHead, false);
	}

	/**
	 * 開きを条件付前処理の各枝が持ち，閉じを共有する本体かの判定関数
	 * O(1)
	 * @param Syntax 構文モデル
	 * @param Id 本体のノード
	 * @return 内容と閉波括弧だけを持ち，直前の条件付前処理の枝が開く本体なら `true`
	 * @throws std::out_of_range 識別子が構文モデルの表に無い場合
	 */
	bool Canonicalizer::IsBranchOpenedBody(const SyntaxModel &Syntax, const NodeId Id) {
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
		// 閉じだけを持つ本体が条件付前処理の後に続くかの返戻
		return Children.size() > 1 && Syntax.IsTokenRole(Children.back(), Role::ClosingBraceToken) &&
		!Syntax.IsTokenRole(Children.front(), Role::OpeningBraceToken) &&
		Syntax.Is(Syntax.GetPrevSibling(Id), Role::PreprocConditional);
	}

	/**
	 * 文の組立関数
	 * 最上位・ブロックの中の文を構造化し，独立した文でない末尾の区切を添える
	 * 部分木のノード数 N，テキスト長 B と補助照会費用 Q に対し O(N + B + Q)
	 * @param State 構築中の状態
	 * @param Id 文のノード
	 * @return 組立済の文
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::TakeStmt(Builder &State, const NodeId Id) {
		// 文の組立（入力全体を覆うエラー領域の文は根の組立）
		Emitter Output = Id == State.Syntax.GetRoot() ? Emitter(State, NoNode) : Emitter(State);
		Output.Append(co_await TakeStructured(State, Id));
		AppendTrailingSeparator(State, Id, Output);
		// 組立済の文の返戻
		co_return Output.Finish(NoNode, NoGroup);
	}

	/**
	 * 展開要因の包含の判定関数（整形仕様 7.2）
	 * 本体の文を持つブロック，必須展開の子を部分木に含むかを，構文だけから決める
	 * 部分木のノード数 V に対し O(V)（控えでノード毎に１回）
	 * @param State 構築中の状態
	 * @param Id ノード
	 * @return 展開要因を含めば `true`
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
	 */
	bool Canonicalizer::HasExpansionReason(Builder &State, const NodeId Id) {
		// 補間の開きが後続の字へ隣接を要する文字列（ドル記号から補間する文法の物）は，中の展開要因で展開しない（整形仕様 2.1）
		const auto IsAdjacentInterpolation = [](const SyntaxModel &Syntax, const NodeId Node) -> bool {
			// 隣接を要する補間を含む文字列かの返戻
			return Syntax.GetRules().DoesInterpolateDollar && Syntax.Is(Node, Role::InterpolatedLiteral);
		};
		// 子の結果を控える後行走査の準備
		const SyntaxModel &Syntax = State.Syntax;
		// 判定済の根は作業列を作らず返す
		// 控えた展開要因の有無の返戻
		if(const uint8_t Entry = State.Contexts[Id].Bits; Entry & ContainsComputedBit) return Entry & ContainsBit;
		std::vector<ExpansionFrame> &Stack = State.ExpansionStack;
		Stack.clear();
		Stack.push_back({Id});
		bool IsFinalResult = false;
		while(!Stack.empty()) {
			ExpansionFrame &Cur = Stack.back();
			const NodeId CurId = Cur.Id;
			const SyntaxNode &Node = Syntax.GetNode(CurId);
			const RoleSet *const Roles = Node.Kind.Def ? &Node.Kind.Def->Roles : nullptr;
			const auto Has = [Roles](const Role Wanted) -> bool {
				// 同じノードの固定定義から役割を照会する
				return Roles && Roles->test(static_cast<size_t>(Wanted));
			};
			if(!Cur.IsReady) {
				// 控えた結果とエラー領域の処理
				if(
					Has(Role::Error) || Node.Facts.TokenSpacing != TokenSpacingMode::None || Node.Facts.DoesObserveText ||
					Node.Facts.DoesRequireInlineCode
				) {
					State.Contexts[CurId].Bits |= ContainsComputedBit;
					Stack.pop_back();
					if(Stack.empty()) break;
					continue;
				}
				// 当該ノードの展開要因の判定
				Cur.IsReady = true;
				const uint32_t ContentCount = State.Contexts[CurId].ContentCount;
				// 波括弧を持たない制御の本体と Ruby の１行のブロック
				const bool IsBraceLessControlBody =
				Has(Role::BodyWrapper) && !Syntax.IsTokenRole(Syntax.GetChild(CurId, 0), Role::OpeningBraceToken);
				NodeId ClosureBody = NoNode;
				if(Has(Role::ClosureBlock)) {
					for(const NodeId Child : Node.Children) if(Syntax.Is(Child, Role::ClosureBody)) ClosureBody = Child;
				} else if(Has(Role::ClosureStmts)) ClosureBody = CurId;
				const bool IsInlineKeywordBody = Has(Role::AttachedArrowLambda) ||
				Has(Role::InlineBraceBody) && (ClosureBody == NoNode || GetBodyStmtCount(State, ClosureBody) < 2);
				// 本体を持たない単項の `try`，`await` 等は，例外処理の本体の展開要因にしない
				const bool IsPrefixVal = Has(Role::AwaitTryCastExpr) && !State.Contexts[CurId].HasBraceOpen &&
				Syntax.GetFirstNamedChildWithRole(CurId, Role::LexicalBlock) == NoNode &&
				Syntax.GetFirstNamedChildWithRole(CurId, Role::ValStmtSeq) == NoNode;
				// 列挙子の後へメンバーの宣言を直に並べる列挙の本体は，宣言部を包む本体と同じくメンバーとして展開する（整形仕様 7.2）
				const bool HasEnumMember = Has(Role::EnumerationBody) && std::ranges::any_of(
					Node.Children,
					// メンバーの宣言を見付ける述語
					[&Syntax](const NodeId Child) -> bool {
						// 公開範囲の順序を持つメンバーの宣言かの返戻
						return Syntax.Is(Child, Role::AccessOrderMember);
					}
				);
				// リテラルの途中に挟まる後送の本文の改行は，リテラルの内容の改行と同じく展開要因にしない（行分割仕様 2.2）
				const bool IsDeferredBody = Has(Role::DeferredLiteralBody) && !Syntax.Is(Node.Parent, Role::SrcLeaf);
				// ドキュメントを同期する定義は，其のドキュメントを定義の直前の独立行へ置く為にコンテナーを展開させる（整形仕様 7.2，8.4）
				// 開きを枝の行に持つ本体は，ディレクティブの行の後で始まる為，内容の幅に依らず展開させる（トークン間空白仕様 3.4）
				Cur.IsResult = HasEnumMember || IsBranchOpenedBody(Syntax, CurId) ||
				State.Contexts[CurId].IsMemberSequence && (State.Contexts[CurId].HasStatementBody || State.Contexts[CurId].HasErrorChild) ||
				Has(Role::AccessSection) || SignatureExtractor::GetDocumentationFact(Syntax, CurId).IsDocumentable || Has(Role::IndentedBody) ||
				(
					// 列挙子列はインデント可能でも文の本体でない為，幅に依らず展開しない
					Has(Role::IndentContainer) && !Has(Role::EnumeratorSeq) &&
					!(Has(Role::ObjectLike) && (!Has(Role::TypeMemberBody) || State.Contexts[CurId].IsMemberSequence)) &&
					!Has(Role::NonKeywordClass) || Has(Role::EnumBodyDecls) || Has(Role::KeywordControlLayout) || Has(Role::SwitchBodyLayout) ||
					Has(Role::DoLoop)
				) && !IsBraceLessControlBody && !IsInlineKeywordBody && !IsPrefixVal && ContentCount &&
				(!Has(Role::KeywordBlock) || ShouldExpandKeywordBody(State, CurId)) || IsDeferredBody ||
				Has(Role::BracedConditionalVal) && std::ranges::any_of(
					Node.Children,
					// 展開を要する子を見付ける述語
					[&Syntax](const NodeId Child) -> bool {
						// `else` の語かの返戻
						return Syntax.Is(Child, Role::ElseKeyword);
					}
				) && !IsArrowValBody(State, CurId) || (Has(Role::DirectBraceLayout) || Has(Role::DirectControlBraceLayout)) &&
				Syntax.GetFirstNamedChildWithRole(CurId, Role::ValStmtSeq) != NoNode;
				if(!ContentCount) Cur.Next = static_cast<uint32_t>(Node.Children.size());
			}
			// 未確定の子の探索と結果の控え
			if(const std::span<const NodeId> Children = Node.Children; !Cur.IsResult && Cur.Next < Children.size()) {
				if(const NodeId Child = Children[Cur.Next++]; Syntax.IsNamed(Child) || Syntax.Is(Child, Role::EmptyStmt)) {
					if(const uint8_t Entry = State.Contexts[Child].Bits; Entry & ContainsComputedBit) Cur.IsResult = Entry & ContainsBit;
					else Stack.push_back({Child});
				}
				continue;
			}
			const bool IsResult = Cur.IsResult;
			State.Contexts[CurId].Bits |= static_cast<uint8_t>(ContainsComputedBit | (IsResult ? ContainsBit : 0));
			Stack.pop_back();
			if(Stack.empty()) {
				IsFinalResult = IsResult;
				break;
			}
			if(IsResult && !IsAdjacentInterpolation(Syntax, Stack.back().Id)) Stack.back().IsResult = true;
		}
		// 展開要因の有無の返戻
		return IsFinalResult;
	}

	/**
	 * 改行を跨いで前の文へ繋がる文の判定関数
	 * Kotlin，Swift は改行の後の `{` を前の式の末尾ラムダとして読み，Kotlin ではラムダの前のラベルとアノテーションも其の一部である
	 * Kotlin のパーサーは改行の後の `(`，`[`，`::` も前の式へ繋ぎ，Swift は改行の後の `.` を前の式のメンバー参照として読む
	 * Swift のクロージャーの外の `}` で終わる文と宣言は，改行の後の `.` へ続かない
	 * Swift の値の無い返戻は，改行の後の式を返す値として取り込む（宣言と，式でない文は取り込まない）
	 * 次の文との間に本文の外の区切を持たない保護本文と返戻は，原文の境の儘で次の文と分かれる（整形仕様 2.1，5.4）
	 * 始まりを確定出来ない文は，前の文へ続き得る為，原文の区切を残す（整形仕様 2.1，5.4）
	 * ラベル・アノテーションの数 N に対し O(N)
	 * @param Syntax 構文モデル
	 * @param Prev 前の文
	 * @param Stmt 次の文
	 * @param Head 次の文の先頭の要素
	 * @return 改行では区切れず `;` が要るなら `true`
	 */
	bool Canonicalizer::CanJoinAcrossNewline(const SyntaxModel &Syntax, const NodeId Prev, const NodeId Stmt, const EdgeItem Head) {
		const SyntaxRules &Rules = Syntax.GetRules();
		// 空の文と，行を占めるディレクティブ等の改行で必ず終わる文，原文の境の儘で次の文と分かれる保護本文・返戻は繋がらない事の返戻
		if(
			Head.Item == NoItem || !Rules.CanContinueWithBrace && !Rules.CanContinueWithCall && !Rules.CanContinueWithMember ||
			Syntax.Is(Prev, Role::HardLineDirective) || Syntax.GetNode(Prev).Facts.GetExtra().IsUnterminated
		) return false;
		// 始まりを確定出来ない文と，値の無い返戻が値に取り込む式の前の区切を残す事の返戻
		if(
			Syntax.GetNode(Stmt).Facts.GetExtra().NeedsPrevEnd ||
			Syntax.Is(Syntax.GetChild(Prev, Syntax.GetChildCount(Prev) - 1), Role::RestrictedLineWord) && (
				Syntax.Is(Stmt, Role::ImplicitReturnCandidateExpr) || Syntax.Is(Stmt, Role::AssignmentExpr) || Syntax.Is(Stmt, Role::MacroCall)
			)
		) return true;
		// 前に置いたラベルとアノテーションを除く，式の始まり（並びの中の兄弟と，前置の式の子の何方にも置かれる）
		const auto IsPrefix = [&Syntax](const NodeId Id) -> bool {
			// ラベル又はアノテーションかの返戻
			return Syntax.Is(Id, Role::PrefixLabel) || Syntax.Is(Id, Role::Annotation);
		};
		NodeId Target = Stmt;
		while(IsPrefix(Target) || IsPrefix(Syntax.GetChild(Target, 0))) {
			Target = IsPrefix(Target) ? Syntax.GetNextNamedSibling(Target) : Syntax.GetChild(Target, 0);
		}
		const NodeId Close = Syntax.GetLastEdge(Prev).Leaf;
		// 次の文の始まりが前の式へ繋がるかの返戻
		return Rules.CanContinueWithBrace && (
			IsEdgeRole(Syntax, Head, Role::OpeningBraceToken, GeneratedToken::BlockOpen) ||
			Target != Stmt && Syntax.IsEdgeRole(Syntax.GetFirstEdge(Target), Role::OpeningBraceToken)
		) || Rules.CanContinueWithMember && IsEdgeRole(Syntax, Head, Role::DotToken) &&
		(!Syntax.IsTokenRole(Close, Role::ClosingBraceToken) || Syntax.Is(Syntax.GetParentOf(Close), Role::LambdaLiteral)) ||
		Rules.CanContinueWithCall && (
			IsEdgeRole(Syntax, Head, Role::OpeningParenToken, GeneratedToken::CallOpen) ||
			IsEdgeRole(Syntax, Head, Role::OpeningBracketToken) || IsEdgeRole(Syntax, Head, Role::DoubleColonToken)
		);
	}

	/**
	 * 前の文との区切の追加関数
	 * 改行を跨いで前の文へ繋がる文の前にだけ，`;` を改行に先立って置く（本体の空の文等，前の文が既に `;` で終わる時は重ねない，整形仕様 6.2）
	 * 次の文の前のラベルとアノテーションの数 N に対し O(N) と出力生成の総費用
	 * @param State 構築中の状態
	 * @param Prev 前の文
	 * @param Stmt 次の文
	 * @param Head 次の文の先頭の要素
	 * @param Output 組立中の出力
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::AppendStmtSeparator(
		Builder &State,
		const NodeId Prev,
		const NodeId Stmt,
		const EdgeItem Head,
		Emitter &Output
	) {
		// 前の構文に属する終端は，独立した文の区切を要しない
		if(State.Syntax.Is(Stmt, Role::AttachedEmptyStmt)) return;
		// 繋がる文の前の終端の追加
		if(
			CanJoinAcrossNewline(State.Syntax, Prev, Stmt, Head) &&
			!Output.IsTailRole(State.Syntax, Role::StmtTerminatorToken, GeneratedToken::StmtTerminator)
		) Output.AppendGenerated(State.Syntax, GeneratedToken::StmtTerminator);
		AppendStmtBreak(State, Output);
		// 終了
		return;
	}

	/**
	 * 本文を控えたヒアドキュメントの後の文の区切の追加関数
	 * 開始の後の文は同じ行へ `;` で区切って続ける
	 * 生成する区切記法のテキスト長 B に対し O(B)
	 * @param Syntax 読取専用の期待構文
	 * @param Output 組立中の出力
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	void Canonicalizer::AppendHeredocPendingSeparator(const SyntaxModel &Syntax, Emitter &Output) {
		// 本文を控えたヒアドキュメントの後の文の区切の追加
		Output.OmitSpace();
		if(!Output.IsEmpty() && !Output.IsTailRole(Syntax, Role::StmtTerminatorToken, GeneratedToken::StmtTerminator)) {
			Output.AppendGenerated(Syntax, GeneratedToken::StmtTerminator);
		}
		Output.Space();
		// 終了
		return;
	}

	/**
	 * PHP の代替構文の本体を開く `:` かの判定関数
	 * @param Syntax 構文モデル
	 * @param Parent `:` の親
	 * @param Colon `:` のトークン
	 * @return 本体を開く `:` なら `true`
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	bool Canonicalizer::IsAlternateBodyOpener(const SyntaxModel &Syntax, const NodeId Parent, const NodeId Colon) {
		// 代替構文の本体を持つ親の `:` かの返戻（先頭の `:` だけを開きとする親は先頭の子に限る）
		return Syntax.Is(Parent, Role::ColonBodyHost) && (!Syntax.Is(Parent, Role::LeadingColonBody) || !Syntax.GetNode(Colon).Idx);
	}

	/**
	 * PHP の代替構文の本体で終わるかの判定関数
	 * O(1)
	 * @param State 構築中の状態（名前付の子の要約を持つ）
	 * @param Id ノード
	 * @return 代替構文の本体其の物か，其れで終わる節なら `true`
	 */
	bool Canonicalizer::HasTrailingColonBody(const Builder &State, const NodeId Id) {
		// PHP の代替構文の本体で終わるかの判定
		const SyntaxModel &Syntax = State.Syntax;
		// 名前付でないノードの返戻
		if(!Syntax.IsNamed(Id)) return false;
		// 代替構文の本体其の物の返戻
		if(Syntax.Is(Id, Role::ColonBody)) return true;
		const NodeCtx &Ctx = State.Contexts[Id];
		// 最後の名前付の子が代替構文の本体かの返戻
		return Ctx.NamedCount && Syntax.Is(Syntax.GetChild(Id, Ctx.LastNamed), Role::ColonBody);
	}

	/**
	 * 構造化の控えの取得関数
	 * 初回に訪問する構文・生成要素の延数 N とテキストの総長 B に対し期待値 O(N + B)，控えの取得は期待値 O(1)
	 * @param State 構築中の状態
	 * @param Id ノード
	 * @return 控えた構造化の要素
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
	 */
	Canonicalizer::Pending<const Canonicalizer::Built *> Canonicalizer::GetStructured(Builder &State, const NodeId Id) {
		// 構造化の控えの取得
		if(const BuiltSlot *const Slot = State.Contexts[Id].GetExtra().Structured) co_return &Slot->Value;
		// 親が其の位置で区間を繋ぐ迄控える先読みの組立と，控えへ入れた構造化の要素の返戻
		co_return StoreStructured(State, Id, co_await BuildStructured(State, Id));
	}

	/**
	 * 展開形のコンテナーの組立関数
	 * 開きの後・要素の区切の後で改行し，閉じを独自の行に置く（Go の複数行の並びは閉じの前に末尾のカンマを補う）
	 * 本文を控えたヒアドキュメントの開始より後の区切と閉じの前は折らず，開始行に置く（行分割仕様 1.3）
	 * 複数の子から成る要素の内側の境界は，平坦形と同じく要素の子のグループへ所属させる（行分割仕様 1.1）
	 * 直接の子数 C と辿る末端の列の長さの和 D に対し O(C + D) と子の組立・境界判定・末尾判定・出力生成の総費用
	 * @param State 構築中の状態
	 * @param Id コンテナー
	 * @return 組立済の展開形
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::BuildExpandedContainer(Builder &State, const NodeId Id) {
		// 展開するコンテナーの子の順次配置
		const SyntaxModel &Syntax = State.Syntax;
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
		// 要素の子のグループに使う境界は，並びか仮引数の子を持つコンテナーでだけ求める（行分割仕様 1.1）
		const std::pmr::vector<bool> IsCandidate =
		Syntax.Is(Id, Role::ParamContainer) || Syntax.Is(Id, Role::DelimitedList) || std::ranges::any_of(
			Children,
			// 仮引数の子を見付ける述語
			[&Syntax](const NodeId Child) -> bool {
				// 仮引数かの返戻
				return Syntax.Is(Child, Role::Param);
			}
		) ? BreakBoundaries(State, Id) : std::pmr::vector<bool>();
		Emitter Output(State);
		std::vector<OuterOutput> Outers; // 子のグループを組み立てる間の外側の組立（外側から順）
		NodeId Left = NoNode;
		for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
			const NodeId Child = Children[Idx];
			// 子のグループの最後の子より後で，其のグループを外側の組立へ戻す
			LeaveChildGroups(State, Idx, Outers, Output);
			if(Syntax.Is(Child, Role::DeferredLiteralBody)) {
				Output.OmitSpace();
				Output.Append(co_await BuildHeredocBody(State, Child));
				Left = Child;
				continue;
			}
			Built Piece;
			if(!Syntax.IsNamed(Child)) Piece = BuildLeaf(State, Child);
			else Piece = co_await TakeStructured(State, Child);
			if(Piece.Head.Item == NoItem) continue;
			const bool IsSingle = Piece.Head.Item == Piece.Tail.Item, IsOpen = IsSingle && IsEdgeBracket(Syntax, Piece.Head, true);
			const bool IsClose = IsSingle && IsEdgeBracket(Syntax, Piece.Head, false);
			const bool IsComma = IsSingle && IsEdgeRole(Syntax, Piece.Head, Role::CommaToken, GeneratedToken::ListSeparator);
			Output.OmitSpace();
			if(IsClose) Output.CloseScope();
			// Go の複数行の並びは閉じの前に末尾のカンマが要り，改行の前に補って構文を保つ
			if(IsClose && TrailingCommaForm(Syntax, Id, Left, Child, true)) Output.AppendGenerated(Syntax, GeneratedToken::ListSeparator);
			// コンテナーより前の開始行の本文を持つコンテナーは，其の本文迄の子を開始行の続きに置く（行分割仕様 1.3）
			if(
				ShouldBreakAfterExpandedBrace(Syntax, Piece.Head, Output) ||
				(IsClose && !IsOnOpenLine(State, Child) || IsRequiredLineBoundary(Output.GetLast(), Piece.Head)) && !Output.IsEmpty() &&
				!Output.IsAtLineStart()
			) Output.Break();
			else if(Output.IsEmpty() || Output.IsAtLineStart()) {} else if(IsOnOpenLine(State, Child)) {
				// 本文を控えたヒアドキュメントの開始行の続きは，平坦形と同じトークン間の空白で繋ぐ（行分割仕様 1.3，トークン間空白仕様第２章）
				if(ShouldInsertSpace(State, Id, Left, Child, Syntax.GetNode(Id).Facts.GetBoundaryBefore(Idx))) Output.Space();
			} else if(!IsOpen && !IsClose && !IsComma) {
				// 子のグループの要素の内側の候補は選択可能な境界にする
				if(!Outers.empty() && IsCandidate[Idx]) Output.Soft(" ");
				else Output.Space();
			}
			// 並びの区切の間で複数の子から成る要素と，３つ以上を結ぶ並びの左の演算の内側の境界は，其の子のグループへ所属させる（行分割仕様 1.1）
			EnterChildGroups(State, Id, IsCandidate, Idx, Outers, Output);
			Output.Append(std::move(Piece));
			Left = Child;
			if(IsOpen) Output.OpenScope();
			// 開き・カンマ（開始を持たないトークン）の後の境界は其の前の境界と同じく開始行の続きに在る
			if(!IsOnOpenLine(State, Child) && (IsOpen || IsComma)) Output.Break();
		}
		LeaveChildGroups(State, static_cast<uint32_t>(Children.size()), Outers, Output);
		// 展開形の返戻
		co_return Output.Finish(Id, NoGroup);
	}

	/**
	 * プリプロセッサーディレクティブの条件のブロックの組立関数
	 * ディレクティブの行と本体の宣言を行毎に置き，空行は収集した規則に従う
	 * 辿る子の総数 V に対し O(V)
	 * @param State 構築中の状態
	 * @param Id プリプロセッサーディレクティブのブロック
	 * @return 組立済のブロック
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::BuildPreprocBlock(Builder &State, const NodeId Id) {
		// ネストの条件のブロックを辿る作業枠の準備
		const SyntaxModel &Syntax = State.Syntax;
		// プリプロセッサーディレクティブの条件のブロックの走査の作業枠
		struct Frame {
			NodeId Id;
			Emitter Out;
			size_t Next = 0;
			NodeId PendingChild = NoNode; // 子の組立の完了を待つノード
			bool HasPrev = false;
			bool IsAwaitingCond = false; // 次の部品が条件の見出か
			bool HasSkippedBreak = false; // 前の部品との間で読み飛ばした空白だけのトークン（ディレクティブを終える改行）が改行を含むか
			bool IsAfterDirective = false; // 直前の部品がディレクティブの行を終えたか
			bool IsBodyBranch = false; // 定義の本体を選ぶ枝か
			bool IsPrevBody = false; // 直前の部品が定義の本体の部品か
			NodeId Prev = NoNode; // 枝の見出の後の直前の部品
		};
		std::vector<Frame> Stack;
		Stack.push_back({.Id = Id, .Out = Emitter(State), .IsBodyBranch = BodyStructure::IsBodyBranch(Syntax, Id, false, false)});
		Built Completed;
		// 作業枠毎のディレクティブと子の配置
		while(!Stack.empty()) {
			Frame &Cur = Stack.back();
			if(Cur.PendingChild != NoNode) {
				AppendChild(State, Cur.PendingChild, std::move(Completed), Cur.Out);
				Cur.PendingChild = NoNode;
				Cur.HasPrev = Cur.IsAfterDirective = true;
				continue;
			}
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Cur.Id);
			if(Cur.Next == Children.size()) {
				// 投影がテキストを保ち子を持たない枝は，其の原文を出す（整形仕様 5.4）
				if(Children.empty()) Cur.Out.Append(BuildLeaf(State, Cur.Id));
				Completed = Cur.Out.Finish(Cur.Id, NoGroup);
				const bool HasSkippedBreak = Cur.HasSkippedBreak;
				Stack.pop_back();
				// 枝の末尾で読み飛ばした改行は，外側の枝の次の部品との間に在る
				if(!Stack.empty()) Stack.back().HasSkippedBreak = HasSkippedBreak;
				continue;
			}
			const NodeId Child = Children[Cur.Next++];
			// 本体を共有する見出の連鎖では，次の制御構文を直前の見出の本体とする
			const NodeId Prev = Syntax.GetPrevSibling(Child);
			const bool IsChained = Prev != NoNode && Syntax.HasLastTokenRole(Prev, Role::ClosingParenToken) &&
			Syntax.Is(Syntax.GetFirstEdge(Child).Leaf, Role::ControlKeyword);
			Emitter &Output = Cur.Out;
			bool &HasPrev = Cur.HasPrev, &IsAwaitingCond = Cur.IsAwaitingCond;
			const bool HasSkippedBreak = std::exchange(Cur.HasSkippedBreak, false);
			// エラー領域に接する境界は，間に改行を置くと次の整形でエラー領域の読みが変わり，間隙を除くと前後の語が繋がる為に原文の間隙を保つ（整形仕様 5.4）
			const SemanticBoundary *const Kept =
			HasPrev ? Syntax.GetNode(Cur.Id).Facts.GetBoundaryBefore(Syntax.GetNode(Child).Idx) : nullptr;
			const bool IsErrorGap = Kept && Kept->Kind == BoundaryKind::Preserved &&
			(Kept->Src == PreservedSrc::ErrorBoundary || Kept->Src == PreservedSrc::ErrorContent);
			// 空の文・宣言は名前付の子と同じく１つの文・宣言として置く
			if(!Syntax.IsNamed(Child) && !Syntax.Is(Child, Role::EmptyStmt)) {
				// 空白だけの無名のトークンの読飛し
				if(
					const std::string_view Text = Syntax.GetNode(Child).Lexeme;
					!Text.empty() && Text.find_first_not_of(" \t\n\r") == std::string::npos
				) {
					Cur.HasSkippedBreak = HasSkippedBreak || Text.find('\n') != std::string_view::npos;
					continue;
				}
				if(Syntax.Is(Child, Role::PreprocDirectiveOpen) || Syntax.Is(Child, Role::PreprocDirectiveClose)) {
					// 前の部品がディレクティブを終える改行を本文に持つ時は，其の改行で次の行へ置く
					if(HasPrev && !Output.IsAtLineStart()) Output.Break();
					AppendChild(State, Child, BuildLeaf(State, Child), Output);
					HasPrev = Cur.IsAfterDirective = Syntax.Is(Child, Role::PreprocDirectiveClose);
					IsAwaitingCond = Syntax.Is(Child, Role::PreprocDirectiveOpen);
					continue;
				}
				// 枝の見出の後の宣言を終える区切は，本体と同じく定義の部品とする
				if(Syntax.IsTokenRole(Child, Role::StmtTerminatorToken)) {
					Cur.IsPrevBody = BodyStructure::IsBodyPart(Syntax, Child, Cur.IsBodyBranch, Cur.Prev, Cur.IsPrevBody);
					Cur.Prev = Child;
				}
				// ディレクティブの行の後のトークンは，行末の改行がディレクティブを終える為に次の行へ置く
				if(std::exchange(Cur.IsAfterDirective, false) || IsErrorGap && !Output.IsAtLineStart() && Kept->Gap.contains('\n')) {
					Output.Break();
				} else if(IsErrorGap) AppendPreservedGap(State, Children[Cur.Next - 2], *Kept, Output);
				// 枝の中の本体に続く `else` は，枝の外と同じくブロックの閉じの後だけ同じ行へ続ける
				else if(Syntax.Is(Child, Role::ElseKeyword) && !Output.IsAtClauseBoundary()) {
					if(IsBlockClose(Syntax, Output.GetLast())) Output.Space();
					else if(!Output.IsAtLineStart()) Output.Break();
				} else if((IsChained || Syntax.Is(Prev, Role::ElseKeyword)) && ShouldInsertSpace(State, Cur.Id, Prev, Child, Kept)) {
					Output.Space();
				}
				Output.Append(BuildLeaf(State, Child));
				continue;
			}
			// ディレクティブの条件式と行の残りは同じ行へ続け，行末の改行がディレクティブを終える為に内部を折らない
			// 条件のフィールドの前のエラー領域（エラー回復がフィールドの外へ出した条件の一部）の後も，条件のフィールドを同じ行へ続ける
			if(IsAwaitingCond || Syntax.Is(Child, Role::MacroBody)) {
				const SemanticBoundary *const Boundary = Syntax.GetNode(Cur.Id).Facts.GetBoundaryBefore(Syntax.GetNode(Child).Idx);
				if(IsAwaitingCond || !Boundary || Boundary->Kind != BoundaryKind::NoInlineSpace) Output.Space();
				Output.Append(co_await BuildSealedFlat(State, Child));
				IsAwaitingCond = Syntax.Is(Child, Role::Error) && BodyStructure::IsHeaderField(Syntax, Syntax.GetNextSibling(Child));
				HasPrev = true;
				Cur.IsAfterDirective = !IsAwaitingCond;
				continue;
			}
			// 条件付前処理の枝は作業枠で後から組み立て，其の他の部品は前の境界を決める前に組み立てる
			const bool IsBranch = Syntax.Is(Child, Role::PreprocBranch);
			Built Piece{};
			if(!IsBranch) Piece = co_await TakeStmt(State, Child);
			// 枝の中の真枝も，枝の外と同じく行幅で波括弧を付ける（整形仕様 7.1）
			const bool IsBareBody = State.Contexts[Child].IsBareBody;
			if(State.Contexts[Child].IsOptionalBody) Piece = BuildBraceGroup(State, Syntax.GetConstructOf(Cur.Id), Child, std::move(Piece));
			// 定義の本体を選ぶ枝の見出の後の本体と，本体の前の部品（初期化子の並び）に続く本体は，定義の中と同じく同じ行へ続ける
			const bool IsBody = BodyStructure::IsBodyPart(Syntax, Child, Cur.IsBodyBranch, Cur.Prev, Cur.IsPrevBody);
			const bool IsBodyContinued = IsBody && Cur.Prev != NoNode;
			Cur.Prev = Child;
			Cur.IsPrevBody = IsBody;
			// ディレクティブを終える改行のトークンを挟む境界は同じ行でなく，其の改行を保つ
			if(IsErrorGap && !Kept->Gap.contains('\n') && !HasSkippedBreak) {
				AppendPreservedGap(State, Children[Cur.Next - 2], *Kept, Output);
			// 閉波括弧に続く節と，枝の中の分岐の条件・真枝・`else` の本体も，枝の外と同じく同じ行へ続ける
			// 修飾子の並びも，枝の外と同じく空白で区切る
			// 読めなかった物を含めてディレクティブは物理行を占めるので，本体の前の部品・`else` の後でも次の行へ置く（トークン間空白仕様 3.4）
			} else if(
				!IsBranch && !IsRequiredLineBoundary(Output.GetLast(), Piece.Head) && (
					IsBodyContinued || IsChained || Syntax.IsIfConsequence(Child) || Syntax.Is(Prev, Role::ControlKeyword) ||
					Syntax.HasLastTokenRole(Prev, Role::ElseKeyword) || Syntax.Is(Child, Role::Modifier) && Syntax.Is(Prev, Role::Modifier) ||
					Syntax.Is(Child, Role::FollowingBodyClause) && IsBlockClose(Syntax, Output.GetLast())
				)
			) {
				if(IsBareBody) Output.OpenScope();
				// 原文を保つ境界の間隙は残し，他は枝の外と同じ空白で区切る（トークン間空白仕様 2.3）
				if(Kept && Kept->Kind == BoundaryKind::Preserved || ShouldInsertSpace(State, Cur.Id, Prev, Child, Kept)) Output.Space();
			} else if(HasPrev && !Output.IsAtLineStart()) Output.Break();
			if(IsBranch) {
				// 本体を選ぶ枝の代替の枝と本体の位置の条件付前処理は，本体を選ぶ枝として辿る
				Cur.PendingChild = Child;
				Stack.push_back(
					{.Id = Child, .Out = Emitter(State), .IsBodyBranch = BodyStructure::IsBodyBranch(Syntax, Child, Cur.IsBodyBranch, IsBody)}
				);
				continue;
			}
			AppendChild(State, Child, std::move(Piece), Output);
			if(IsBareBody) Output.CloseScope();
			HasPrev = true;
			Cur.IsAfterDirective = false;
		}
		// 組立済のブロックの返戻
		co_return Completed;
	}

	/**
	 * カンマで並べる統合宣言の組立関数（整形仕様 6.7，行分割仕様 3.1）
	 * 最初の要素の前の共有する子を接頭部，名前と初期化子の間の共有する子を中間部，最後の要素の後の共有する子を終端部とし，宣言子（又は名前と初期化子の組）を区分の単位にする
	 * 部分は原文順の子の到着順に出力順（接頭部，宣言子毎の名前，中間部，初期化子，終端部）で書き，部分の間へ部分の開始と宣言子の区切を置く
	 * 後続の型注釈を借りる宣言子は名前の後へ借りる位置を置き，前の宣言子が借りる型注釈は名前と其の後の残りから分けた部分にする
	 * 子の間の空白は同じ親の子へ遡った組の構文上の役割で決め，要素の中の子の境界は並びのノードの折返の候補をグループにする
	 * 宣言の部品数 P，列数 C，最大の祖先数 D に対し O((P + C) D) と子の組立・境界判定・出力生成の総費用
	 * @param State 構築中の状態
	 * @param Id 宣言子又は名前の数が >1 の宣言
	 * @param Shape 呼出側が抽出し，組立の完了迄保持する統合宣言の形
	 * @return 組立済の要素
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，構文・生成形式の不変条件を満たさない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
	 */
	Canonicalizer::Pending<Canonicalizer::Built> Canonicalizer::BuildCommaDecl(
		Builder &State,
		const NodeId Id,
		const CommaDecl &Shape
	) {
		// カンマで並べる統合宣言の組立
		const SyntaxModel &Syntax = State.Syntax;
		FormatWriter &IR = State.IR;
		const NodeId Host = Shape.Lists.front().Host, ValHost = Shape.Lists.back().Host;
		const uint32_t Count = static_cast<uint32_t>(Shape.Lists.front().Items.size());
		const bool HasVals = Shape.Lists.size() > 1;
		// ノードの宣言からの深さ
		const auto Depth = [&Syntax, Id](NodeId Node) -> uint32_t {
			// 宣言からの深さの計数
			uint32_t Result = 0;
			for(; Node != Id; Node = Syntax.GetParentOf(Node)) ++Result;
			// 深さの返戻
			return Result;
		};
		std::unordered_map<NodeId, std::pmr::vector<bool>> Candidates; // 並びと共有部分の親毎に，子の間の折返候補を１度だけ求める
		// 共通の親に属する子の組に依る空白と折返候補の判定
		const auto BoundaryOf = [&](NodeId Left, NodeId Right) -> std::pair<bool, bool> {
			// 両ノードの共通の親に属する子の組の取得
			uint32_t LeftDepth = Depth(Left), RightDepth = Depth(Right);
			for(; LeftDepth > RightDepth; --LeftDepth) Left = Syntax.GetParentOf(Left);
			for(; RightDepth > LeftDepth; --RightDepth) Right = Syntax.GetParentOf(Right);
			NodeId LeftParent = Syntax.GetParentOf(Left), RightParent = Syntax.GetParentOf(Right);
			while(LeftParent != RightParent) {
				Left = LeftParent;
				Right = RightParent;
				LeftParent = Syntax.GetParentOf(Left);
				RightParent = Syntax.GetParentOf(Right);
			}
			std::unordered_map<NodeId, std::pmr::vector<bool>>::iterator Found = Candidates.find(RightParent);
			if(Found == Candidates.end()) Found = Candidates.emplace(RightParent, BreakBoundaries(State, RightParent)).first;
			// 兄弟の組の空白と折返候補の返戻
			return {
				ShouldInsertSpace(
					State,
					RightParent,
					Left,
					Right,
					Syntax.GetNode(RightParent).Facts.GetBoundaryBefore(Syntax.GetNode(Right).Idx)
				),
				!Found->second.empty() && Found->second[Syntax.GetNode(Right).Idx]
			};
		};
		// 統合宣言の区間と，宣言の外の接頭部，並びのノードの中の接頭部，中間部，終端部と，並び毎の要素
		Emitter Split(State), Outer(State, true), Inner(State), Middle(State, true), Tail(State, true);
		std::vector<std::vector<Emitter>> Rows;
		for(const DeclList &List : Shape.Lists) Rows.emplace_back(List.Items.size(), Emitter(State, true));
		// 宣言子毎の後続から借りる型注釈と，前の宣言子が借りる型注釈（借りる宣言子の列の直後の宣言子が持つ）
		const std::vector<NodeId> Inherited = Syntax.GetInheritedTypesOf(Shape.Lists.front());
		std::vector<NodeId> LentTypes;
		for(uint32_t Item = 1; Item < Inherited.size(); ++Item) if(const NodeId Lent = Inherited[Item - 1]; Lent != NoNode) {
			if(std::ranges::find(Shape.Lists.front().Items[Item], Lent) == Shape.Lists.front().Items[Item].end()) continue;
			if(LentTypes.empty()) LentTypes.assign(Count, NoNode);
			LentTypes[Item] = Lent;
		}
		// 借りられる型注釈と其の後の残りの組立と，宣言子毎の子を置く段（０は名前，１は型注釈，２は残り）
		std::vector<Emitter> Lents, Rests;
		std::vector<uint8_t> LentStages;
		if(!LentTypes.empty()) {
			Lents.assign(Count, Emitter(State, true));
			Rests.assign(Count, Emitter(State, true));
			LentStages.assign(Count, 0);
		}
		// 部分の出力順の番号（接頭部，宣言子毎の名前，中間部，宣言子毎の初期化子，終端部）
		const uint32_t MiddlePart = Count + 1, TailPart = (Count << 1) + 2;
		// 統合宣言の構造の要素の書込
		const auto Mark =
		[&Split](const FormatItemKind Kind, const NodeId Node, const uint32_t Group, const DeclPartRole Role) -> void {
			// 端と改行の状態を変えない要素の書込
			FormatItem Element;
			Element.Kind = Kind;
			Element.Node = Node;
			Element.Group = Group;
			if(Kind == FormatItemKind::DeclPart) Element.Form = static_cast<uint8_t>(Role);
			Split.WriteMarker(Element);
			// 終了
			return;
		};
		// 宣言子の区切（行分割が区分に使う固定の要素）と其の端
		const std::string_view Comma = GetGeneratedSpelling(Syntax, GeneratedToken::ListSeparator);
		Built Separator;
		if(!Comma.empty()) {
			Separator.Head.Item = State.NextItem++;
			Separator.Head.Generated = GeneratedToken::ListSeparator;
			Separator.Head.FirstChar = static_cast<unsigned char>(Comma.front());
			Separator.Head.LastChar = static_cast<unsigned char>(Comma.back());
			Separator.Head.DoesEndWithSpace = Comma.back() == ' ';
		}
		Separator.Tail.Item = State.NextItem++;
		Separator.Tail.Kind = FormatItemKind::Space;
		Separator.Tail.FirstChar = ' ';
		Separator.Tail.LastChar = ' ';
		Separator.Tail.DoesEndWithSpace = true;
		Separator.BeforeTail = Separator.Head;
		// 生成トークンで始まる部分の書込
		const auto WriteGenerated =
		[&IR, Id](const DeclPartRole Role, const GeneratedToken Generated, const std::string_view Text) -> FormatSpan {
			// 部分の開始とトークンの書込
			FormatSpan Piece;
			FormatItem Part;
			Part.Kind = FormatItemKind::DeclPart;
			Part.Node = Id;
			Part.Form = static_cast<uint8_t>(Role);
			IR.Append(IR.Write(Part), Piece);
			FormatItem Token;
			Token.Generated = Generated;
			Token.Text = IR.Keep(Text);
			IR.Append(IR.Write(Token), Piece);
			// 部分の区間の返戻
			return Piece;
		};
		const auto WriteSeparator = [&IR, &WriteGenerated, Comma] -> FormatSpan {
			// カンマと空白の書込
			FormatSpan Piece = WriteGenerated(DeclPartRole::Separator, GeneratedToken::ListSeparator, Comma);
			FormatItem Space;
			Space.Kind = FormatItemKind::Space;
			Space.Text = IR.Keep(" ");
			IR.Append(IR.Write(Space), Piece);
			// 区切の区間の返戻
			return Piece;
		};
		// 部分の開閉の状態（初期化子の前の区切は其の有無が決まる迄，置く位置の前の要素を控える）
		uint32_t Current = 0, SharedGroup = NoGroup, SeparatorAfter = NoItem;
		bool HasInner = false, IsSeparatorPending = false;
		// 書込中の部分の完了
		const auto CloseCurrent = [&] -> void {
			if(!Current) {
				// 並びのノードの中の接頭部を宣言の外の接頭部へ追加した接頭部
				HasInner = !Inner.IsEmpty();
				Outer.Append(Inner.Finish(HasInner && Host != Id ? Host : NoNode, State.NextGroup++, NoNode, std::nullopt, {}));
				const Built Prefix = Outer.Finish(NoNode, State.NextGroup++);
				Split.Adopt(Prefix);
				Split.Merge(Prefix);
			} else if(Current < MiddlePart) {
				// 接頭部を持たない並びのアンカーは，其の最初の名前を包む
				const uint32_t Item = Current - 1;
				const NodeId Anchor = !Item && !HasInner && Host != Id ? Host : NoNode;
				const Built Name = Rows.front()[Item].Finish(Anchor, State.NextGroup++, NoNode, std::nullopt, {});
				Split.Adopt(Name);
				Split.Merge(Name);
				// 後続の型注釈を借りる位置，又は前の宣言子が借りる型注釈と其の後の残り
				if(!Inherited.empty() && Inherited[Item] != NoNode) Mark(FormatItemKind::DeclPart, Id, NoGroup, DeclPartRole::Borrow);
				else if(!LentTypes.empty() && LentTypes[Item] != NoNode) {
					Mark(FormatItemKind::DeclPart, Id, NoGroup, DeclPartRole::Type);
					const Built Lent = Lents[Item].Finish(NoNode, State.NextGroup++);
					Split.Adopt(Lent);
					Split.Merge(Lent);
					if(LentStages[Item] == 2) {
						Mark(FormatItemKind::DeclPart, Id, NoGroup, DeclPartRole::Rest);
						const Built Rest = Rests[Item].Finish(NoNode, State.NextGroup++);
						Split.Adopt(Rest);
						Split.Merge(Rest);
					}
				}
			} else if(Current == MiddlePart) {
				// 初期化子が共有する中間部のグループ
				const Built Shared = Middle.Finish(NoNode, State.NextGroup++, HasVals ? ValHost : NoNode, std::nullopt, {});
				SharedGroup = Shared.Group;
				Split.Adopt(Shared);
				Split.Merge(Shared);
			} else if(Current < TailPart) {
				const uint32_t Item = Current - MiddlePart - 1;
				if(HasVals) {
					// 初期化子の並びのアンカーは，其の最初の初期化子を包む
					const Built Val = Rows.back()[Item].Finish(Item ? NoNode : ValHost, State.NextGroup++, NoNode, std::nullopt, {});
					Split.Adopt(Val);
					if(SharedGroup != NoGroup) Mark(FormatItemKind::GroupEnd, NoNode, SharedGroup, {});
					// 空でない初期化子の前だけに置く区切
					if(IsSeparatorPending && (SharedGroup != NoGroup || Rows.back()[Item].HasItems())) {
						Split.Insert(SeparatorAfter, WriteSeparator());
					}
					IsSeparatorPending = false;
					if(Item) Split.Merge(Separator);
					Split.Merge(Val);
				}
			} else {
				const Built Last = Tail.Finish(NoNode, State.NextGroup++);
				Split.Adopt(Last);
				Split.Merge(Last);
			}
			// 終了
			return;
		};
		// 次の部分の開始
		const auto OpenCurrent = [&] -> void {
			if(Current < MiddlePart) {
				if(Current > 1) {
					Split.Insert(Split.GetEnd(), WriteSeparator());
					Split.Merge(Separator);
				}
				Mark(FormatItemKind::DeclPart, Id, NoGroup, DeclPartRole::Name);
			} else if(Current == MiddlePart) Mark(FormatItemKind::DeclPart, Id, NoGroup, DeclPartRole::Middle);
			else if(Current < TailPart) {
				if(HasVals && Current > MiddlePart + 1) {
					SeparatorAfter = Split.GetEnd();
					IsSeparatorPending = true;
				}
				Mark(FormatItemKind::DeclPart, Id, NoGroup, DeclPartRole::Val);
				if(HasVals && SharedGroup != NoGroup) Mark(FormatItemKind::GroupBegin, NoNode, SharedGroup, {});
			} else Mark(FormatItemKind::DeclPart, Id, NoGroup, DeclPartRole::Tail);
			// 終了
			return;
		};
		// 指定の部分迄の途中の部分の完了と開始
		const auto Advance = [&](const uint32_t Target) -> void {
			for(; Current < Target; OpenCurrent()) {
				CloseCurrent();
				++Current;
			}
			// 終了
			return;
		};
		Mark(FormatItemKind::DeclBegin, Id, NoGroup, {});
		Mark(FormatItemKind::DeclPart, Id, NoGroup, DeclPartRole::Prefix);
		Emitter *LastShared = nullptr;
		NodeId Prev = NoNode;
		// 最後に要素を置いた並び（無ければ -1）
		int32_t LastList = -1;
		// 宣言の共有部分と各要素への子の振分
		for(const DeclPiece &Piece : Shape.Pieces) {
			const bool IsShared = Piece.List < 0;
			// 子を置く部分（共有部分は構文上の所属と既配置の並びに従う）
			uint32_t Target = TailPart;
			if(!IsShared) Target = Piece.List ? MiddlePart + 1 + Piece.Item : 1 + Piece.Item;
			else if(LastList < 0) Target = 0;
			else if(static_cast<size_t>(LastList) + 1 < Shape.Lists.size()) Target = MiddlePart;
			// 借りられる型注釈を持つ宣言子の子の段（型注釈で１，其の後で２へ進む）
			uint8_t Stage = 0;
			if(!IsShared && !Piece.List && !LentTypes.empty() && LentTypes[Piece.Item] != NoNode) {
				uint8_t &Reached = LentStages[Piece.Item];
				if(Piece.Node == LentTypes[Piece.Item]) Reached = 1;
				else if(Reached) Reached = 2;
				Stage = Reached;
			}
			Emitter &Output = !IsShared ?
			Stage == 1 ? Lents[Piece.Item] : Stage == 2 ? Rests[Piece.Item] : Rows[static_cast<size_t>(Piece.List)][Piece.Item] :
			!Target ? Host != Id && Syntax.GetParentOf(Piece.Node) == Host ? Inner : Outer : Target == MiddlePart ? Middle : Tail;
			// 型注釈と残りの頭は，同じ要素の前の子との境界を其の部分の頭に置く
			const bool HasItemContent = !Output.IsEmpty() || Stage;
			// 共有する子の後の境界は其の領域の末尾，要素の中は其の要素，其の他は此の領域の中（共有部分の後でない別の要素の頭は区切が出す為に判定しない）
			const std::pair<bool, bool> Boundary =
			Prev != NoNode && (IsShared || HasItemContent || LastShared) ? BoundaryOf(Prev, Piece.Node) : std::pair<bool, bool>();
			const auto [HasSpace, IsCandidate] = Boundary;
			if(!IsShared && HasItemContent) {
				if(IsCandidate) Output.Soft(HasSpace ? " " : "");
				else if(HasSpace) Output.Space();
			} else if(LastShared || IsShared) {
				// 前の共有部分の末尾の境界は部分を閉じる前，新しい共有部分の頭の境界は部分を開いた後に置く
				if(!LastShared) Advance(Target);
				Emitter &BoundaryOutput = LastShared ? *LastShared : Output;
				if(IsCandidate) BoundaryOutput.Soft(HasSpace ? " " : "");
				else if(HasSpace) BoundaryOutput.Space();
			}
			Advance(Target);
			if(Syntax.IsNamed(Piece.Node)) Output.Append(co_await TakeStructured(State, Piece.Node));
			else Output.Append(BuildLeaf(State, Piece.Node));
			LastShared = IsShared ? &Output : nullptr;
			if(!IsShared) LastList = Piece.List;
			Prev = Piece.Node;
		}
		// 残りの部分の完了と統合宣言の終了
		Advance(TailPart);
		CloseCurrent();
		// 行の終わりを要する宣言子で終わる宣言は終端を持たない為，後に宣言が続く区分の終端を別の部分に置く（整形仕様 3.1）
		if(Syntax.DoesEndWithLineComment(Id)) {
			Split.Insert(
				Split.GetEnd(),
				WriteGenerated(
					DeclPartRole::Terminator,
					GeneratedToken::StmtTerminator,
					GetGeneratedSpelling(Syntax, GeneratedToken::StmtTerminator)
				)
			);
		}
		Mark(FormatItemKind::DeclEnd, Id, NoGroup, {});
		// 組立済の統合宣言の返戻
		co_return Split.Finish(Id, NoGroup);
	}

	/**
	 * 波括弧を行幅で付ける単一の文の制御本体かの判定関数（整形仕様 7.1）
	 * 本体の子の数 C に対し O(C)
	 * @param State 構築中の状態
	 * @param Form 親が選べる波括弧の生成形式
	 * @param Parent 制御構文
	 * @param Child 子
	 * @return 波括弧のブロックの生成形式を持つ構文の `if` の枝・繰返の本体で，ブロックでも空文でもない文なら `true`
	 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
	 */
	bool Canonicalizer::IsBraceOptionalBody(
		const Builder &State,
		const CanonicalForm &Form,
		const NodeId Parent,
		const NodeId Child
	) {
		// 波括弧を行幅で付ける単一の文の制御本体の判定
		const SyntaxModel &Syntax = State.Syntax;
		// 属性を除いた後の文（属性の後の波括弧の本体は，属性の無い本体と同じく既に波括弧を持つ，整形仕様 1.6，6.5.1）
		NodeId Target = Child;
		while(Syntax.GetContentChildCount(Target) > 1 && Syntax.Is(Syntax.GetFirstContentChild(Target), Role::AttributeDecl)) {
			Target = Syntax.GetLastContentChild(Target);
		}
		// 生成形式がラッパーを許さない本体と，名前付でないトークン・空文・区切を持つ本体・地の文との境界を除く事の返戻
		if(
			!Form.CanWrapBody(Syntax.IsBracedBody(Target)) || !Syntax.IsNamed(Child) ||
			Syntax.IsAny(Child, {Role::EmptyStmt, Role::DelimitedBody, Role::CodeBoundary})
		) return false;
		// 本体の包み（フィールドを持たない文法の本体の位置）か
		const bool IsContainer = Syntax.Is(Child, Role::BodyWrapper);
		// 式に付くアノテーションを宣言の修飾へ変える波括弧は，行幅での展開にも使えない
		if(IsContainer) {
			// アノテーションの付く式の中の，最も内側の対象
			NodeId Stmt = Syntax.GetLastContentChild(Child);
			while(!Syntax.Is(Stmt, Role::FunctionScope) && Syntax.Is(Syntax.GetFirstContentChild(Stmt), Role::Annotation)) {
				Stmt = Syntax.GetLastContentChild(Stmt);
			}
			const NodeId Prev = Syntax.GetPrevSibling(Stmt);
			// 改行が式への所属を決める場合の返戻
			if(Syntax.Is(Stmt, Role::FunctionScope) && Syntax.Is(Prev, Role::Annotation) && IsDetachedAttribute(Syntax, Prev)) return false;
		}
		if(Syntax.Is(Parent, Role::If)) {
			// `alternative` の `else` 節は節全体でなく其の中の文を包む為，節を包まない事の返戻
			if(Syntax.Is(Child, Role::ElseClause) || Syntax.Is(Child, Role::ElseIfClause)) return false;
			const bool IsAlternative =
			Syntax.HasField(Child, ChildRole::Alternative) && Child == Syntax.GetFieldChild(Parent, ChildRole::Alternative) ||
			IsContainer && Syntax.Is(Syntax.GetPrevSibling(Child), Role::ElseKeyword);
			// `if` の真枝と，`else if` の連鎖でない後続の枝かの返戻
			return (IsContainer || IsAlternative || Syntax.IsIfConsequence(Child)) &&
			!(IsAlternative && Syntax.Is(IsContainer ? Syntax.GetChild(Child, State.Contexts[Child].FirstNamed) : Child, Role::If));
		}
		// 後続の枝では修飾語と `else if` の連鎖を除いた本体だけを包む事の返戻
		if(Syntax.Is(Parent, Role::ElseClause)) {
			// 波括弧を付け得る文かの返戻
			return Syntax.Is(Parent, Role::BodyOwner) && !Syntax.IsAny(Child, {Role::If, Role::Modifier});
		}
		// 繰返の本体かの返戻
		return Syntax.Is(Parent, Role::BodyOwner) &&
		(IsContainer || Syntax.HasField(Child, ChildRole::Body) && Child == Syntax.GetFieldChild(Parent, ChildRole::Body));
	}

	/**
	 * 行幅で波括弧を付ける制御本体のグループの組立関数（整形仕様 7.1）
	 * 平坦時は見出と同じ行の単一の文，展開時は波括弧で包んだ本体のグループとする（本体が複数行に為れば展開する）
	 * 本体が繰返・分岐・切替の連鎖なら，連鎖内の本体の複数行だけでは展開しない
	 * 後続の `else`，`while` は展開時の閉波括弧と同じ行へ置く
	 * 連鎖グループの登録費用 T に対し O(T) と出力要素の生成の総費用
	 * @param State 構築中の状態
	 * @param Parent 制御構文
	 * @param Child 本体の文
	 * @param Body 本体の組立済の要素
	 * @return 組立済のグループ
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	Canonicalizer::Built Canonicalizer::BuildBraceGroup(Builder &State, const NodeId Parent, const NodeId Child, Built &&Body) {
		// 行幅で波括弧を付ける制御本体のグループの組立
		const SyntaxModel &Syntax = State.Syntax;
		// 波括弧を持たない本体の包みは，中の文が制御見出の連鎖かを判ずる
		// 属性の付いた文は，属性の無い文と同じく属性を除いた後の文で判ずる（整形仕様 1.6）
		// 前置のラベルとアノテーションは，文の兄弟とも，文を包む式の子とも読まれる為，何方も除いた後の文で判ずる
		NodeId Stmt = Syntax.Is(Child, Role::BodyWrapper) ? Syntax.GetLastContentChild(Child) : Child;
		while(
			Syntax.GetContentChildCount(Stmt) > 1 && Syntax.IsAny(Syntax.GetFirstContentChild(Stmt), {Role::AttributeDecl, Role::Label})
		) Stmt = Syntax.GetLastContentChild(Stmt);
		// ディレクティブ等の必須の改行で始まる本体は，見出と同じ行へ続けれない為，連鎖でも波括弧で包む（トークン間空白仕様 3.4）
		const bool IsChain = !Body.Head.ShouldBreakBefore && (
			Syntax.Is(Stmt, Role::Loop) && !Syntax.Is(Stmt, Role::DoLoop) || Syntax.Is(Stmt, Role::If) ||
			Syntax.Is(Stmt, Role::SwitchStmtLike) || Syntax.Is(Stmt, Role::SwitchVal)
		);
		// 後続の枝の前の本体か
		const NodeId NextSibling = Syntax.GetNextSibling(Child);
		const bool IsBeforeClause = Syntax.Is(NextSibling, Role::ElseKeyword) || Syntax.Is(NextSibling, Role::ElseClause) ||
		Syntax.Is(NextSibling, Role::ElseIfClause) || Syntax.Is(Parent, Role::DoLoop) || State.Contexts[Child].HasFollowingClause;
		// 平坦時も `else` を同じ行へ続ける `->` の後の値の `if` 式か（次の行の `else` は `when` の枝と読まれる）
		const bool IsArrowBody = IsArrowValBody(State, Parent), IsSameLineClause = IsBeforeClause && IsArrowBody;
		Emitter Output(State);
		Output.IfBroken({GeneratedPart(Syntax, GeneratedToken::BlockOpen)});
		Output.OpenScope();
		Output.Soft("");
		const bool ShouldJoinFlatClause = IsBeforeClause && !IsSameLineClause && IsBlockClose(Syntax, Body.Tail);
		// 本体の端の必須の改行は波括弧の前後の候補が担い，候補を必須改行へ変えない（変えると候補が１つの測定区間に纏まり，複数行の本体の波括弧が出ない）
		Body.Head.ShouldBreakBefore = false;
		Body.Tail.ShouldBreakAfter = false;
		Output.Append(std::move(Body));
		Output.CloseScope();
		// `->` の後の値の `if` 式の連鎖は，全ての枝のラッパーを連鎖の根の１つのグループで揃える（行分割仕様 3.2）
		uint32_t Group = State.NextGroup;
		if(IsArrowBody) {
			uint32_t &Stored = EditContext(State, State.Contexts[Parent].ArrowChainRoot).ChainGroup;
			if(Stored == NoGroup) Stored = Group;
			Group = Stored;
		}
		if(Group == State.NextGroup) ++State.NextGroup;
		// 先行する分岐の見出で連鎖を分けた時は，後続の連鎖も同じ分岐深さへ配置
		uint32_t Dependency = NoGroup;
		if(IsChain && Syntax.Is(Parent, Role::DependentBranchLayout)) {
			if(Syntax.Is(Parent, Role::If) && Syntax.GetIfConsequence(Parent) == Child) EditContext(State, Parent).ChainGroup = Group;
			if(Syntax.Is(Parent, Role::ElseClause)) if(const NodeId Owner = Syntax.GetParentOf(Parent); Owner != NoNode) {
				Dependency = State.Contexts[Owner].GetExtra().ChainGroup;
			}
		}
		// 本体の複数行を展開の要因にする末尾の候補（連鎖の中の本体の複数行は除く）
		if(IsSameLineClause) {
			// 平坦時の本体の後と展開時の閉じの後への，後続節の区切空白の配置
			Output.Soft("");
			Output.IfBroken({GeneratedPart(Syntax, GeneratedToken::BlockClose)});
			Output.Space();
			ItemAttributes Attributes;
			Attributes.BodyParent = Parent;
			Attributes.IsChainBody = IsChain;
			Built Result = Output.Finish(NoNode, Group, Child, FormOperation::BraceBody, Attributes);
			Result.HasClauseBoundary = IsBeforeClause;
			// グループの返戻
			return Result;
		}
		if(!IsChain) Output.Soft("");
		// 後続節を持たない本体の閉じの追加
		const auto AppendFinalClose = [&] -> void {
			// 見出の連鎖の閉じ，又は単独の本体の閉じの追加
			if(IsChain) Output.IfBroken({{FormatItemKind::HardBreak}, GeneratedPart(Syntax, GeneratedToken::BlockClose)});
			else Output.IfBroken({GeneratedPart(Syntax, GeneratedToken::BlockClose)});
			// 終了
			return;
		};
		// 後続節の有無と平坦形の閉じに従う境界の選択
		if(!IsBeforeClause) AppendFinalClose();
		else if(ShouldJoinFlatClause) {
			Output.IfBroken({{FormatItemKind::HardBreak}, GeneratedPart(Syntax, GeneratedToken::BlockClose)});
			Output.Space();
		} else {
			// 最内の本体が平坦の時だけ節を別行へ置き，包んだ閉じへは空白で接続
			if(!Body.HasClauseBoundary) Output.IfBroken({{FormatItemKind::HardBreak}}, true);
			if(IsChain) Output.IfBroken({{FormatItemKind::HardBreak}});
			Output.IfBroken({GeneratedPart(Syntax, GeneratedToken::BlockClose), {FormatItemKind::Space, GeneratedToken::None, " "}});
		}
		ItemAttributes Attributes;
		Attributes.BodyParent = Parent;
		Attributes.ExpansionDependency = Dependency;
		Attributes.IsChainBody = IsChain;
		Built Result = Output.Finish(NoNode, Group, Child, FormOperation::BraceBody, Attributes);
		Result.HasClauseBoundary = IsBeforeClause;
		// グループの返戻
		return Result;
	}
} // namespace Core
