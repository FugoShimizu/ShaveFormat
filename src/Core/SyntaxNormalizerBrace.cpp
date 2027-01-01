#include "SyntaxNormalizer.hpp"
#include "BodyStructure.hpp"
#include "SyntaxGeneration.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Core {
	namespace {
		/**
		 * 後続の枝で，見出の修飾語を除いた本体の取得関数（整形仕様 6.5.1）
		 * 直接の子の数 N に対し O(N)
		 * @param Syntax 構文モデル
		 * @param Clause 後続の枝
		 * @return 本体の子（無ければ `NoNode`）
		 * @throws std::out_of_range 子の番号が範囲外の場合
		 */
		NodeId GetClauseBody(const SyntaxModel &Syntax, const NodeId Clause) {
			// 枝を包むノードが無ければ制御文の先頭の内容子を返す
			if(!Syntax.Is(Clause, Role::ElseClause)) return Syntax.GetFirstContentChild(Clause);
			// 本体のフィールドを持つ枝の返戻
			if(const NodeId Body = Syntax.GetFieldChild(Clause, ChildRole::Body); Body != NoNode) return Body;
			// フィールドを持たない枝から文を探す
			for(const NodeId Child : Syntax.GetChildrenOf(Clause)) {
				// 文の返戻
				if(!Syntax.Is(Child, Role::Modifier) && (Syntax.IsNamed(Child) || Syntax.Is(Child, Role::EmptyStmt))) return Child;
			}
			// 本体の無い枝の返戻
			return NoNode;
		}
	} // namespace

	/**
	 * 物理行を占めるディレクティブかの判定関数（整形仕様 5.2）
	 * ディレクティブは改行で終わり，トークンの並びに加わらない
	 * O(1)
	 * @param Syntax 構文モデル
	 * @param Node ノード
	 * @return プリプロセッサーディレクティブ又は物理行を分けるディレクティブなら `true`
	 */
	bool BodyStructure::IsDirective(const SyntaxModel &Syntax, const NodeId Node) {
		// ディレクティブの役割の返戻
		return Syntax.Is(Node, Role::Preproc) || Syntax.Is(Node, Role::HardLineDirective);
	}

	/**
	 * 見出の部品を指すフィールドの子かの判定関数
	 * 本体の文を数える時に見出の部品（条件・名前・仮引数等）を除く為に使う
	 * 見出の部品のフィールドの子の直前のエラー領域は，エラー回復がフィールドの外へ出した同じ見出の部品とする（整形仕様 5.2，5.4）
	 * @param Syntax 構文モデル
	 * @param Child 子
	 * @return 見出の部品のフィールドの子か，其の直前のエラー領域なら `true`
	 */
	bool BodyStructure::IsHeaderField(const SyntaxModel &Syntax, const NodeId Child) {
		// 見出の部品を指すフィールドの名前
		static constexpr ChildRole HeaderFields[] = {
			ChildRole::Cond,
			ChildRole::Exceptions,
			ChildRole::Guard,
			ChildRole::Name,
			ChildRole::Object,
			ChildRole::Params,
			ChildRole::Pattern,
			ChildRole::Superclass,
			ChildRole::Val,
			ChildRole::Var
		};
		// 見出の部品のフィールドの子か
		const auto IsField = [&Syntax](const NodeId Node) -> bool {
			// 何れかのフィールドに当たるかの返戻
			return std::ranges::any_of(
				HeaderFields,
				[&Syntax, Node](const ChildRole Field) -> bool {
					// フィールドの子かの返戻
					return Syntax.HasField(Node, Field);
				}
			);
		};
		// エラー領域の後の兄弟（エラー回復が見出の部品をフィールドの外へ出した `#if defined A A` の `defined A` の後の `A`）
		const NodeId Next = Syntax.Is(Child, Role::Error) ? Syntax.GetNextSibling(Child) : NoNode;
		// 見出の部品のフィールドの子か，其の直前のエラー領域かの返戻
		return IsField(Child) || Next != NoNode && IsField(Next);
	}

	/**
	 * 定義の本体を選ぶ条件付前処理の枝で，本体の部品が本体を閉じずに次の部品へ続くかの判定関数
	 * 本体の前に置く部品（C++ の初期化子の並び）は波括弧・終端の `;` で終わらず，其の後の本体と１つの定義の部品を成す
	 * 本体の位置の条件付前処理は其の終端の行で本体を閉じ，エラー領域は後との境界を原文の儘保つ（整形仕様 5.4）
	 * 部品の部分木のノード数 N に対し O(N)
	 * @param Syntax 構文モデル
	 * @param Part 枝の見出の後の本体の部品
	 * @return ディレクティブ・エラー領域でなく，部品の最後のトークンが閉じの波括弧・文の終端でなければ `true`
	 * @throws std::bad_alloc 照会で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	bool BodyStructure::IsOpenBodyPart(const SyntaxModel &Syntax, const NodeId Part) {
		// 本体を閉じるトークン・ディレクティブ又はエラー領域で終わらないかの返戻
		return !IsDirective(Syntax, Part) && !Syntax.Is(Part, Role::Error) && !Syntax.HasLastTokenRole(Part, Role::ClosingBraceToken) &&
		!Syntax.HasLastTokenRole(Part, Role::StmtTerminatorToken);
	}

	/**
	 * 定義の本体を選ぶ条件付前処理の枝として辿るかの判定関数
	 * 定義の本体のフィールドの条件付前処理と，本体を選ぶ枝の代替の枝・本体の位置のネストした条件付前処理を本体を選ぶ枝とする
	 * O(1)
	 * @param Syntax 構文モデル
	 * @param Branch 条件付前処理又は其の枝
	 * @param IsOuterBodyBranch 外側の枝が本体を選ぶ枝か
	 * @param IsBody 外側の枝で其の枝が定義の本体の部品か
	 * @return 本体を選ぶ枝として辿れば `true`
	 * @throws std::out_of_range 照会するノード又はフィールドの番号が表の範囲外の場合
	 */
	bool BodyStructure::IsBodyBranch(
		const SyntaxModel &Syntax,
		const NodeId Branch,
		const bool IsOuterBodyBranch,
		const bool IsBody
	) {
		const NodeId Owner = Syntax.GetParentOf(Branch);
		// 定義の本体のフィールドの条件付前処理，又は本体を選ぶ枝の中の代替の枝・本体の位置の条件付前処理かの返戻
		return Owner != NoNode && Syntax.GetFieldChild(Owner, ChildRole::Body) == Branch ||
		IsOuterBodyBranch && (IsBody || !Syntax.Is(Branch, Role::PreprocConditional));
	}

	/**
	 * 定義の本体を選ぶ枝の部品が定義の本体の部品かの判定関数
	 * 枝の見出の後の最初の部品と，本体の前の部品（C++ の初期化子の並び）に続く部品を本体の部品とする
	 * 直前の部品の部分木のノード数 N に対し O(N)
	 * @param Syntax 構文モデル
	 * @param Part 枝の部品
	 * @param IsBodyBranch 部品を持つ枝が本体を選ぶ枝か
	 * @param Prev 枝の直前の部品（無ければ `NoNode`）
	 * @param IsPrevBody 直前の部品が定義の本体の部品か
	 * @return 定義の本体の部品なら `true`
	 * @throws std::bad_alloc 照会で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	bool BodyStructure::IsBodyPart(
		const SyntaxModel &Syntax,
		const NodeId Part,
		const bool IsBodyBranch,
		const NodeId Prev,
		const bool IsPrevBody
	) {
		// 見出の部品でなく，枝の見出の直後又は閉じない本体の部品の後に在るかの返戻
		return IsBodyBranch && !IsHeaderField(Syntax, Part) &&
		(Prev == NoNode || IsHeaderField(Syntax, Prev) || IsPrevBody && IsOpenBodyPart(Syntax, Prev));
	}

	/**
	 * `else` の枝を持つ分岐かの判定関数
	 * 参照する子又は兄弟の数 C に対し O(C)
	 * @param Syntax 構文モデル
	 * @param Node ノード
	 * @return 後続の枝のフィールド又は `else` のトークンを持つ `if` なら `true`
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	bool BodyStructure::HasElseBranch(const SyntaxModel &Syntax, const NodeId Node) {
		// 後続の枝の有無の返戻
		return Syntax.Is(Node, Role::If) && (
			Syntax.GetFieldChild(Node, ChildRole::Alternative) != NoNode || Core::SyntaxModel::HasChildMatching(
				Syntax,
				Node,
				[&Syntax](const NodeId Child) -> bool {
					// `else` のトークンかの返戻
					return Syntax.Is(Child, Role::ElseKeyword);
				}
			)
		);
	}

	/**
	 * 後続の節を同行へ置ける空の波括弧の本体かの判定関数
	 * 本体の直接の子数 C に対し O(C + 1)
	 * @param Syntax 構文モデル
	 * @param Body 本体
	 * @return 空のブロック又は空の文列を包むブロックなら真
	 * @throws std::out_of_range ノードの識別子が範囲外の場合
	 */
	bool BodyStructure::IsEmptyBracedBody(const SyntaxModel &Syntax, NodeId Body) {
		// 本体ラッパーの内容の取得
		if(Syntax.Is(Body, Role::BodyWrapper) && !Syntax.IsBracedBody(Body)) Body = Syntax.GetFirstContentChild(Body);
		// 波括弧を省く文の終了には改行を要する事の返戻
		if(!Syntax.IsBracedBody(Body)) return false;
		const size_t Count = Syntax.GetContentChildCount(Body);
		const NodeId Inner = Count == 1 ? Syntax.GetFirstContentChild(Body) : NoNode;
		// 空のブロック又は空の文の並びを包むブロックかの返戻
		return !Count || Syntax.Is(Inner, Role::StmtSeq) && !Syntax.GetContentChildCount(Inner);
	}

	/**
	 * 後続の枝又は終端の前で改行を要する制御文かの判定関数
	 * 空の波括弧の閉じには後続の語を同行に置けるが，波括弧を省く単一文の後には置けない
	 * 後続の枝の本体は，正規形で波括弧を除く単一の文のブロックの中の文で判定する（除去の前後で同じ結果にする）
	 * 後続枝の連鎖で読む直接子の総数 C に対し期待値 O(C + 1)
	 * @param Syntax 構文モデル
	 * @param Node 制御文
	 * @param BraceForms 判定済の本体毎の正規形で波括弧を持つか
	 * @return 枝又は終端の前に必須の改行が在れば `true`
	 * @throws std::out_of_range 照会する本体又は子がノード表に無い場合
	 */
	bool BodyStructure::HasClauseLineBreak(
		const SyntaxModel &Syntax,
		NodeId Node,
		const std::unordered_map<NodeId, bool> &BraceForms
	) {
		// `while` の前で改行を要する `do` の本体の判定
		if(Syntax.Is(Node, Role::DoLoop)) {
			const NodeId Body = Syntax.GetFieldChild(Node, ChildRole::Body);
			// 本体のフィールド又は登録済の本体ラッパーの改行の要否の返戻
			return !IsEmptyBracedBody(Syntax, Body == NoNode ? Syntax.GetFirstNamedChildWithRole(Node, Role::BodyWrapper) : Body);
		}
		// 最初の枝と，後続の `if` 又は独立した中間枝の終了の判定
		while(HasElseBranch(Syntax, Node)) {
			// 後続枝の前に必須の改行が在る事の返戻
			if(!IsEmptyBracedBody(Syntax, Syntax.GetIfConsequence(Node))) return true;
			for(const NodeId Child : Syntax.GetChildrenOf(Node)) {
				if(Syntax.Is(Child, Role::ElseIfClause) && !IsEmptyBracedBody(Syntax, Syntax.GetFieldChild(Child, ChildRole::Body))) {
					// 中間枝の後に必須の改行が在る事の返戻
					return true;
				}
			}
			Node = Syntax.GetFieldChild(Node, ChildRole::Alternative);
			if(Syntax.Is(Node, Role::ElseClause)) Node = GetClauseBody(Syntax, Node);
			else if(Syntax.Is(Node, Role::BodyWrapper)) Node = Syntax.GetFirstContentChild(Node);
			// 正規形で波括弧を除く単一の文のブロック（文の並びは其の唯一の文）の中の文
			for(
				std::unordered_map<NodeId, bool>::const_iterator Form = BraceForms.find(Node);
				Form != BraceForms.end() && !Form->second && Syntax.GetContentChildCount(Node) == 1;
				Form = BraceForms.find(Node)
			) {
				Node = Syntax.GetFirstContentChild(Node);
				if(Syntax.Is(Node, Role::StmtSeq) && Syntax.GetContentChildCount(Node) == 1) Node = Syntax.GetFirstContentChild(Node);
			}
		}
		// 各枝の閉じに後続の語を続けれる事の返戻
		return false;
	}

	/**
	 * 後に `else` が続く本体かの判定関数
	 * 中間枝の節（PHP の `elseif`）の本体は，其の節の次の兄弟を後続の枝とする
	 * 間の修飾語とディレクティブの行の数 M に対し O(M + 1)
	 * @param Syntax 構文モデル
	 * @param Body 本体
	 * @return 次の兄弟が `else` のトークン又は後続の枝の節なら `true`
	 */
	bool BodyStructure::IsFollowedByElse(const SyntaxModel &Syntax, const NodeId Body) {
		// 後に `else` が続く本体かの判定
		const NodeId Owner = Syntax.GetParentOf(Body);
		NodeId Next = Syntax.GetNextSibling(Syntax.Is(Owner, Role::ElseIfClause) ? Owner : Body);
		while(Syntax.Is(Next, Role::Modifier) || Syntax.Is(Next, Role::PreprocLine)) Next = Syntax.GetNextSibling(Next);
		// 後続の枝かの返戻
		return Syntax.Is(Next, Role::ElseKeyword) || Syntax.Is(Next, Role::ElseClause) || Syntax.Is(Next, Role::ElseIfClause);
	}

	/**
	 * 前置のラベル・アノテーションと切替の節の見出を除いた唯一の文の取得関数（整形仕様 6.5）
	 * 切替の節は後続の文も子に持つ為，節の数でなく見出の後の文の数を数える
	 * 辿るノードの直接子の総数 C に対し O(C + 1)
	 * @param Syntax 構文モデル
	 * @param Node 本体の文
	 * @return 前置を持たない文（ラベルの後の文が無い場合と，切替の節の見出の後の文が１つでない場合は `NoNode`）
	 * @throws std::out_of_range 照会する子がノード表に無い場合
	 */
	NodeId BodyStructure::GetLabeledStmt(const SyntaxModel &Syntax, NodeId Node) {
		// 前置のラベル・アノテーションと切替の節の見出を除いた唯一の文の取得
		while(true) {
			if(Syntax.Is(Node, Role::CaseClause)) {
				NodeId Stmt = NoNode;
				bool IsOpened = false; // 見出を終える区切の後か
				for(const NodeId Child : Syntax.GetChildrenOf(Node)) {
					if(!IsOpened) IsOpened = Syntax.Is(Child, Role::CaseBodyOpener);
					else if(Syntax.IsNamed(Child) || Syntax.Is(Child, Role::EmptyStmt)) {
						// 複数の文を持つ節の返戻
						if(Stmt != NoNode) return NoNode;
						Stmt = Child;
					}
				}
				// 文を持たない節の返戻
				if(Stmt == NoNode) return NoNode;
				Node = Stmt;
			} else if(
				Syntax.GetContentChildCount(Node) > 1 && (
					Syntax.Is(Node, Role::Labeled) || Syntax.Is(Node, Role::RequiredStmtSeq) ||
					Syntax.Is(Syntax.GetFirstContentChild(Node), Role::Label)
				)
			) Node = Syntax.GetLastContentChild(Node);
			// 複合文の末尾の，文を伴わないラベルの返戻
			else if(Syntax.Is(Node, Role::Labeled) && Syntax.GetContentChildCount(Node) == 1) return NoNode;
			// 前置を持たない文の返戻
			else return Node;
		}
	}

	/**
	 * 後続の枝を受け得る開いた `if` で終わるかの判定関数
	 * 末尾の連鎖で参照するノードと子の総数 N に対し期待値 O(N + 1)
	 * @param Syntax 構文モデル
	 * @param Node 判定する文
	 * @param IsThroughBraces 単一の文のブロックの中へも辿るか
	 * @param BraceForms 判定済の本体毎の正規形で波括弧を持つか
	 * @return 正規形の波括弧で遮られず，末尾から `else` を持たない `if` に達すれば `true`
	 * @throws std::out_of_range 照会するフィールドの子がノード表に無い場合
	 */
	bool BodyStructure::HasOpenIfSuffix(
		const SyntaxModel &Syntax,
		NodeId Node,
		const bool IsThroughBraces,
		const std::unordered_map<NodeId, bool> &BraceForms
	) {
		// 後続の枝を受け得る開いた `if` で終わるかの判定
		while(true) {
			const std::unordered_map<NodeId, bool>::const_iterator Form = BraceForms.find(Node);
			// 正規形の波括弧で閉じる末尾の返戻
			if(Form != BraceForms.end() && Form->second) return false;
			// 開いた `if` で終わる事の返戻
			if(Syntax.Is(Node, Role::If) && !HasElseBranch(Syntax, Node)) return true;
			const NodeId Last = Syntax.GetLastContentChild(Node);
			// 単一の文のブロックと其の中の文の並び
			// 末尾を辿れない事の返戻
			if(
				const bool IsTail = Last != NoNode && Syntax.GetChild(Node, Syntax.GetChildCount(Node) - 1) == Last,
				IsSingleBlock = IsThroughBraces && Syntax.GetContentChildCount(Node) == 1 &&
				(Syntax.Is(Node, Role::StmtSeq) || Syntax.IsBracedBody(Node) && Form != BraceForms.end() && !Form->second);
				!IsTail && !IsSingleBlock
			) return false;
			Node = Last;
		}
	}

	/**
	 * 波括弧が型引数の並びの読みを止める本体かの判定関数
	 * 処理系は，型の修飾とも読む語の呼出を持つ文の比較の `<` から，文の終わりを越えて後の比較の `>` 迄を型引数の並びと読み得るが，波括弧は越えない
	 * 此の呼出と比較を持つ文を囲む本体と，其の文及び同じ並びの其の後の文の中の本体を，構文毎に１度だけ集める
	 * 構文のノード数 N に対し最初の照会は期待値 O(N)，再照会は期待値 O(1)
	 * @param Scan 走査の状態
	 * @param Body 波括弧で包んだ本体
	 * @return 波括弧を外すと型引数の並びの読みが届き得る本体なら `true`
	 * @throws std::bad_alloc 集合又は作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	bool BodyStructure::IsTypeArgBody(BodyBraceScan &Scan, const NodeId Body) {
		const SyntaxModel &Syntax = Scan.Syntax;
		// 中身だけで型引数と読まない文法の返戻
		if(!Syntax.GetRules().HasContentOnlyTypeArgs) return false;
		if(!Scan.TypeArgBodies) {
			std::unordered_set<NodeId> &Bodies = Scan.TypeArgBodies.emplace(), Climbed, Stmts;
			// 文の並びの直下のノードかの判定
			const auto IsListed = [&Syntax](const NodeId Node) -> bool {
				const NodeId Parent = Syntax.GetParentOf(Node);
				// 文の並び・波括弧で包んだ本体・根の子かの返戻
				return Parent == NoNode || Syntax.Is(Parent, Role::StmtSeq) || Syntax.Is(Parent, Role::DelimitedStmtSeq) ||
				Syntax.IsBracedBody(Parent) || Parent == Syntax.GetRoot();
			};
			// 静的解析は正規化のインデックスを解放した後に照会する為，後に比較の閉じが在る呼出を構文順に集める
			std::vector<NodeId> Suffixes;
			size_t Count = 0;
			SyntaxModel::HasStoppedTraversal(
				Syntax,
				Syntax.GetRoot(),
				[&](const NodeId Node) -> WalkStep {
					if(SyntaxModel::IsTypeModifierCall(Syntax, Node)) Suffixes.push_back(Node);
					if(Syntax.IsTokenRole(Node, Role::GreaterThanToken) && Syntax.Is(Syntax.GetParentOf(Node), Role::BinaryExpr)) {
						Count = Suffixes.size();
					}
					// 全てのノードを辿る事の返戻
					return WalkStep::Descend;
				}
			);
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				// 呼出を持つ文迄の，未だ辿って居ない祖先
				NodeId Stmt = Suffixes[Idx];
				while(!IsListed(Stmt) && Climbed.insert(Stmt).second) Stmt = Syntax.GetParentOf(Stmt);
				if(!IsListed(Stmt) || !Climbed.insert(Stmt).second) continue;
				const bool HasComparison = SyntaxModel::HasStoppedTraversal(
					Syntax,
					Stmt,
					[&Syntax](const NodeId Node) -> WalkStep {
						// 中の文の比較が外へ届かない本体を飛ばす事の返戻
						if(Syntax.IsBracedBody(Node)) return WalkStep::Skip;
						// 比較の `<` で止める事の返戻
						return Syntax.IsTokenRole(Node, Role::LessThanToken) && Syntax.Is(Syntax.GetParentOf(Node), Role::BinaryExpr) ?
						WalkStep::Stop :
						WalkStep::Descend;
					}
				);
				if(!HasComparison) continue;
				// 文を囲む本体の追加
				NodeId Outer = Syntax.GetParentOf(Stmt);
				if(!Syntax.IsBracedBody(Outer)) Outer = Syntax.GetParentOf(Outer);
				Bodies.insert(Outer);
				// 文と其の後の文の中の，最も外側の本体の追加
				for(; Stmt != NoNode && Stmts.insert(Stmt).second; Stmt = Syntax.GetNextSibling(Stmt)) {
					SyntaxModel::HasStoppedTraversal(
						Syntax,
						Stmt,
						[&](const NodeId Node) -> WalkStep {
							// 本体でないノードの中へ降りる事の返戻
							if(!Syntax.IsBracedBody(Node)) return WalkStep::Descend;
							Bodies.insert(Node);
							// 本体の中へ降りない事の返戻
							return WalkStep::Skip;
						}
					);
				}
			}
		}
		// 集めた本体かの返戻
		return Scan.TypeArgBodies->contains(Body);
	}

	/**
	 * 制御本体の波括弧の付与・除去の候補の収集関数（整形仕様 6.5）
	 * 宣言の有効範囲・`do-while` の終端・`else` の結付を保つ必要が在る本体へ波括弧を付ける
	 * 省略可能な単一文のブロックでは，値の利用位置等の条件を満たす場合だけ波括弧を除く
	 * 本体・末尾・値位置の総探索量 Q と候補の生成量 G に対し期待値 O(Q + G + 1)
	 * @param Scan 走査の状態
	 * @param Body 本体
	 * @param ValHost 本体の値を結果にし得る枝を持つ式（無ければ `NoNode`）
	 * @param Owner 本体を持つ制御構文
	 * @param IsElseBody 後続の枝又は値を持つ枝の本体か
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void BodyStructure::CollectBodyBraces(
		BodyBraceScan &Scan,
		const NodeId Body,
		const NodeId ValHost,
		const NodeId Owner,
		const bool IsElseBody
	) const {
		// 制御本体の波括弧の付与・除去の候補の収集
		const SyntaxModel &Syntax = Scan.Syntax;
		const CanonicalForm *const Form = Syntax.GetFormOf(Owner, FormOperation::BraceBody);
		// 通常の波括弧を省略出来ない構文では，後続の枝の連鎖だけを扱う
		const bool IsChainOnly = !Form && (Scan.ShouldRequireForms || !Syntax.GetRules().HasOptionalControlBraces);
		// 本体の無い構文と，波括弧の変更が許されない本体・エラーに接する端の本体の終了
		if(
			Body == NoNode || IsChainOnly && !IsElseBody || Syntax.GetNode(Body).Facts.IsErrorBoundaryToken ||
			Syntax.Is(Body, Role::DelimitedBody) || Syntax.Is(Body, Role::ElseIfClause) || Syntax.Is(Body, Role::ElseClause)
		) return;
		const bool IsDirect = Syntax.Is(Owner, Role::DirectControlBraceLayout) && Syntax.Is(Body, Role::StmtSeq);
		const bool IsBraced = IsDirect || Syntax.IsBracedBody(Body);
		const bool IsDetached = Syntax.GetNode(Owner).Facts.Has(ConstraintKind::DetachedElse) || (
			IsBraced ? Syntax.GetNode(Body).Facts.Has(ConstraintKind::DetachedElse) : Syntax.GetNode(Body).Facts.GetExtra().IsDetachedBody
		);
		// 見出を枝で選ぶ時は偽枝の末尾も外側の節を受け取り得る
		const bool IsFollowedByBranch =
		IsFollowedByElse(Syntax, Body) || IsBraced && Syntax.GetNode(Body).Facts.GetExtra().HasDetachedElse ||
		Syntax.GetNode(Owner).Facts.GetExtra().HasDetachedElse &&
		(!IsElseBody || Syntax.Is(GetClauseBody(Syntax, Owner), Role::PreprocBranch));
		// 波括弧の有無で結付の変わる本体へ波括弧を足さない事の終了
		if((IsChainOnly || IsDetached) && !IsBraced) return;
		// 前置を除いた本体の文（波括弧の無い本体ラッパーでは，前置の後の，其の中の文）
		const NodeId Inner =
		GetLabeledStmt(Syntax, !IsBraced && Syntax.Is(Body, Role::BodyWrapper) ? Syntax.GetLastContentChild(Body) : Body);
		// 前置のアノテーションの後の改行を保つ為に，複数行に亘る本体の文かの判定
		const auto HasPrefixLineBreak = [&Syntax, Body](NodeId Stmt) -> bool {
			// 文を含む並びの中の，読みを決める改行の有無の返戻
			for(; Stmt != NoNode && Stmt != Body; Stmt = Syntax.GetParentOf(Stmt)) if(
				std::ranges::any_of(
					Syntax.GetNode(Syntax.GetParentOf(Stmt)).Facts.GetExtra().Boundaries.GetView(),
					[](const SemanticBoundary &Boundary) -> bool {
						// 読みを決める改行の境界かの返戻
						return Boundary.Kind == BoundaryKind::Preserved && Boundary.Src == PreservedSrc::HiddenContent;
					}
				)
			) return true;
			// 前置の後の改行の無い本体の返戻
			return false;
		};
		// 式に付くアノテーションがブロック内で宣言の修飾に変わる場合の終了
		if(!IsBraced && Syntax.Is(Inner, Role::FunctionScope) && HasPrefixLineBreak(Inner)) return;
		if(
			!IsBraced && Inner != NoNode && (
				Syntax.Is(Body, Role::Decl) || Syntax.GetNode(Inner).Facts.Has(ConstraintKind::StmtMacro) || HasPrefixLineBreak(Inner) || (
					!IsElseBody || Syntax.Is(Inner, Role::DoLoop) ||
					Syntax.Is(Body, Role::BodyWrapper) && Inner != Syntax.GetFirstContentChild(Body)
				) && HasClauseLineBreak(Syntax, Inner, Scan.Forms) || IsFollowedByBranch && HasOpenIfSuffix(Syntax, Inner, true, Scan.Forms)
			)
		) {
			// 宣言の範囲・マクロの文境界・保つ改行・`else` の結付に波括弧を要する本体の付与候補の追加（前置の付いた `if` は `else if` の連鎖に為らない）
			Scan.Candidates.push_back({Body, true, {}, Form});
			// 波括弧の付与候補を追加した為の終了
			return;
		}
		// 波括弧の無い本体と単一の文でない本体の場合の終了
		if(!IsBraced || Syntax.GetContentChildCount(Body) != 1) return;
		// 唯一の内容子の外に終端を持つブロックか（波括弧の除去で終端の所属が変わる）
		const auto HasOuterTerminator = [&Syntax](const NodeId Block) -> bool {
			// 内容子の外の終端のトークンの有無の返戻
			return std::ranges::any_of(
				Syntax.GetChildrenOf(Block),
				[&Syntax](const NodeId Child) -> bool {
					// 内容子の空文でない，文の終端のトークンかの返戻
					return Syntax.IsTokenRole(Child, Role::StmtTerminatorToken) && !Syntax.Is(Child, Role::EmptyStmt);
				}
			);
		};
		// 単一の文を包むネストのブロックと其の文（ブロックの中の文の並びは其の唯一の文）
		std::vector<NodeId> Layers{Body};
		NodeId Stmt = Syntax.GetFirstContentChild(Body);
		uint32_t Prefixes = 0; // 後の文と１つの文を成す，前置のラベルとアノテーションの数
		if(IsChainOnly) {
			while(Syntax.Is(Stmt, Role::PlainStmtSeq) || Syntax.Is(Stmt, Role::ExprStmt)) {
				// 終端・前置・他の文を伴う文を連鎖へ移さない事の終了
				if(Syntax.GetChildCount(Stmt) != 1) return;
				Layers.push_back(Stmt);
				Stmt = Syntax.GetChild(Stmt, 0);
			}
			// 条件分岐以外の文の終了
			if(!Syntax.Is(Stmt, Role::If)) return;
		}
		if(Syntax.Is(Stmt, Role::StmtSeq)) {
			for(const NodeId Child : Syntax.GetChildrenOf(Stmt)) {
				Prefixes += Syntax.Is(Child, Role::PrefixLabel) || Syntax.Is(Child, Role::Annotation);
			}
			// 文の並びが単一の文でない場合の終了
			if(Syntax.GetContentChildCount(Stmt) != Prefixes + 1 || HasOuterTerminator(Stmt)) return;
			Stmt = Syntax.GetLastContentChild(Stmt);
		}
		while(Syntax.IsBracedBody(Stmt) && Syntax.GetContentChildCount(Stmt) == 1) {
			Layers.push_back(Stmt);
			Stmt = Syntax.GetFirstContentChild(Stmt);
		}
		// 終端の所属が変わるブロックの波括弧を保つ事の終了
		if(std::ranges::any_of(Layers, HasOuterTerminator)) return;
		// 宣言・値の位置の文，リソースの寿命を持つ本体と，枝の結付や文の終端が変わる本体の波括弧の要否
		const auto NeedsBraces = [&](const NodeId Target) -> bool {
			// ラベル・アノテーションの後の文で判定する（付与と揃えないと付与と除去が交互に起きる）
			const NodeId Head = GetLabeledStmt(Syntax, Target);
			// 後の文の無いラベルと，後の文が１つでない切替の節を持つ本体は単一の文でない事の返戻
			if(Head == NoNode) return true;
			// 波括弧を要するかの返戻
			return IsDetached && !Syntax.IsBracedBody(Target) || Syntax.Is(Owner, Role::ResourceBody) || Syntax.Is(Head, Role::Preproc) ||
			// ブロックでない波括弧で始まる文は，波括弧の省略で読みが変わる為に保持（補間の囲みは構文上の波括弧でない）
			// 型引数の並びの読みを止める波括弧は，比較の読みが変わる為に保持
			// Kotlin の `do` の本体の唯一の繰返は，後の `while` が別の文の先頭に読まれない様に保持
			// 本体を従えるマクロの呼出は，展開後の文の数と枝の結付を確定出来ない為に保持
			// 空へ展開する使用だけの本体は文を持たず，後の文が本体に変わる為に保持
			Syntax.GetRules().ShouldBraceLabeledBody && Syntax.Is(Target, Role::LabeledStmt) || Syntax.Is(Head, Role::Decl) ||
			Syntax.Is(Head, Role::InlineText) || Syntax.Is(Head, Role::MacroCall) || Syntax.Is(Head, Role::Modifier) ||
			Syntax.GetNode(Head).Facts.Has(ConstraintKind::StmtMacro) || IsTypeArgBody(Scan, Body) || HasPrefixLineBreak(Head) ||
			(!IsElseBody || Syntax.Is(Head, Role::DoLoop) || Prefixes || Head != Target) && HasClauseLineBreak(Syntax, Head, Scan.Forms) ||
			!Syntax.IsBracedBody(Head) && Syntax.Is(Syntax.GetFirstEdge(Head).Leaf, Role::OpeningBraceToken) ||
			Syntax.Is(Owner, Role::NestedLoopBodyBraces) && Syntax.Is(Head, Role::Loop) ||
			IsFollowedByBranch && HasOpenIfSuffix(Syntax, Head, true, Scan.Forms) ||
			ValHost != NoNode && Syntax.Is(Head, Role::StmtOnly) && Syntax.IsBranchValUsed(ValHost);
		};
		if(NeedsBraces(Stmt)) {
			// 重ねたブロックの内の最も内側の１つを，本体の波括弧として残す
			Stmt = Layers.back();
			Layers.pop_back();
			// 除くブロックの無い本体と，ブロックにも波括弧を要する本体の終了
			if(Layers.empty() || NeedsBraces(Stmt)) return;
		}
		// 単一の文のブロックの除去の候補の追加
		Scan.Candidates.push_back({Body, false, std::move(Layers), Form});
		// 終了
		return;
	}

	/**
	 * 式を右端に持つノードの後へ演算子が続くかの判定関数（整形仕様 6.5）
	 * 右端を辿る祖先の後に，其の祖先を左の被演算子とする演算子（括弧の正規化と同じ優先順位の事実を持つ物）が在れば続くとする
	 * 文を並べるノードの内，枝の値を結果にする式の波括弧の無い本体でない物で止める
	 * 辿ったノード毎に結果を控え，`else if` の連鎖の各 `if` が共有する祖先を再び辿らない
	 * 新しく辿るノードの数 D と其々の直接の子の数 C に対し期待値 O(D×C + 1)
	 * @param Scan 走査の状態（判定の控えを持つ）
	 * @param Node 式を右端に持つノード
	 * @return 演算子が続けば `true`
	 * @throws std::bad_alloc 控え又は作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列又は控えの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	bool BodyStructure::IsContinuedEnd(BodyBraceScan &Scan, const NodeId Node) {
		// 式を右端に持つノードの後へ演算子が続くかの判定
		const SyntaxModel &Syntax = Scan.Syntax;
		std::vector<NodeId> Path;
		bool IsContinued = false;
		for(NodeId Cur = Node;;) {
			// 控えた祖先の結果の引継
			if(
				const std::unordered_map<NodeId, bool>::const_iterator Known = Scan.ContinuedEnds.find(Cur);
				Known != Scan.ContinuedEnds.end()
			) {
				IsContinued = Known->second;
				break;
			}
			Path.push_back(Cur);
			const NodeId Up = Syntax.GetParentOf(Cur);
			if(Up == NoNode) break;
			// 後続の部品の在る親での，其のノードを左の被演算子とする演算子の判定
			if(const NodeId After = Syntax.GetNextSibling(Cur); After != NoNode) {
				IsContinued =
				Syntax.GetChild(Up, 0) == Cur && !Syntax.Is(After, Role::ExprTerminator) && SyntaxNormalizer::GetDirectOperatorPrec(Syntax, Up);
				break;
			}
			// 文を並べるノードの内，枝の値を結果にする式の波括弧の無い本体でない物で止める
			if(Syntax.Is(Up, Role::StmtHost) && (Syntax.IsBracedBody(Up) || !Syntax.Is(Syntax.GetParentOf(Up), Role::ValBranching))) break;
			Cur = Up;
		}
		for(const NodeId Visited : Path) Scan.ContinuedEnds.emplace(Visited, IsContinued);
		// 演算子が続くかの返戻
		return IsContinued;
	}

	/**
	 * 枝の値を結果にする式の本体の波括弧の候補の収集関数（整形仕様 6.5）
	 * `when` の各枝の本体と `if` 式の本体を扱う
	 * 後続の演算が最後の枝の値に結び付かない様に，演算が続く `if` 式（式を右端に持つ祖先の後へ演算子が続く物を含む）では其の枝の波括弧を保つ
	 * 枝と其の本体・末尾・値位置の総探索量 Q と候補の生成量 G に対し期待値 O(Q + G + 1)（祖先の判定は `IsContinuedEnd` の控えで全体の償却）
	 * @param Scan 走査の状態
	 * @param Node `if` 式又は `when` 式
	 * @param Parent 式の親
	 * @param Next 式の次の兄弟（無ければ `NoNode`）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void BodyStructure::CollectBranchBraces(BodyBraceScan &Scan, const NodeId Node, const NodeId Parent, const NodeId Next) const {
		// 枝の値を結果にする式の本体の波括弧の候補の収集
		const SyntaxModel &Syntax = Scan.Syntax;
		// `if` の最初の本体・其の直前のトークン・後続の枝の本体と，`when` の各枝の本体
		NodeId First = NoNode, Prev = NoNode, Following = NoNode;
		for(const NodeId Child : Syntax.GetChildrenOf(Node)) {
			if(Syntax.Is(Child, Role::CaseArm)) {
				for(const NodeId Part : Syntax.GetChildrenOf(Child)) if(Syntax.Is(Part, Role::BodyWrapper)) {
					CollectBodyBraces(Scan, Part, Node, Node, true);
				}
			} else if(First == NoNode) {
				if(Syntax.Is(Child, Role::BodyWrapper)) First = Child;
				else Prev = Child;
			} else if(Following == NoNode && Syntax.IsNamed(Child)) Following = Child;
		}
		// `if` 式でない `when` 式の終了
		if(First == NoNode) return;
		// 真の枝の本体を持たない `if(a) else b` か
		const bool IsEmptyThen = Syntax.Is(Prev, Role::ElseKeyword);
		// 式の後へ演算が続くか（直後の兄弟は区切でない部品，兄弟の無い式は右端を辿る祖先の後の演算子，`if(c) { a } += 1` の代入先・前置の式の被演算子・波括弧の無い枝の本体）
		const bool IsContinued =
		Next != NoNode ? !Syntax.Is(Parent, Role::StmtHost) && !Syntax.Is(Next, Role::ExprTerminator) : IsContinuedEnd(Scan, Node);
		if(!IsContinued || HasElseBranch(Syntax, Node)) CollectBodyBraces(Scan, IsEmptyThen ? NoNode : First, Node, Node, false);
		// 最後の枝の波括弧が後続の演算を式全体へ結び付ける時は保つ
		if(!IsContinued) CollectBodyBraces(Scan, IsEmptyThen ? First : Following, Node, Node, true);
		// 終了
		return;
	}

	/**
	 * １所有者の波括弧の意味候補の収集関数
	 * 対象の子・本体・末尾の連鎖と，値位置の祖先の総探索量 Q に対し期待値 O(Q + 1)
	 * @param Scan 現在の構文と値位置の判定
	 * @param Node 本体又は枝を所有するノード
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void BodyStructure::CollectOwner(BodyBraceScan &Scan, const NodeId Node) const {
		// １所有者の波括弧の意味候補の収集
		const SyntaxModel &Syntax = Scan.Syntax;
		// エラーを含む構文の本体は既知の正常な構文へ組み直さない（整形仕様 5.4）
		const auto IsSound = [&Syntax](const NodeId Control) -> bool {
			// エラーを含まない構文かの返戻
			return !Syntax.GetNode(Control).Facts.Has(ConstraintKind::ContainsError);
		};
		// 子の枝の値を結果にする式への親と次の兄弟の受渡
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Node);
		for(size_t Idx = 0; Idx < Children.size(); ++Idx) {
			if(!Syntax.Is(Children[Idx], Role::ValBranching) || !IsSound(Children[Idx])) continue;
			CollectBranchBraces(Scan, Children[Idx], Node, Idx + 1 < Children.size() ? Children[Idx + 1] : NoNode);
		}
		// 親の側で扱った枝の値を結果にする式とエラーを含む構文の読飛し
		// 親が扱う枝又はエラーを含む構文の場合の終了
		if(Syntax.Is(Node, Role::ValBranching) || !IsSound(Node)) return;
		// コンパイル時評価の指定を条件とする分岐は，両方の枝で複文を要する（整形仕様 6.5）
		const NodeId Control = Syntax.Is(Node, Role::ElseClause) ? Syntax.GetParentOf(Node) : Node;
		// 波括弧が必須の分岐の場合の終了
		if(Syntax.Is(Control, Role::ConstantCondHost) && Syntax.HasTokenRoleChild(Control, Role::ModifierConstantEvaluation)) return;
		if(Syntax.Is(Node, Role::ElseClause)) CollectBodyBraces(Scan, GetClauseBody(Syntax, Node), NoNode, Node, true);
		else if(Syntax.Is(Node, Role::If)) {
			CollectBodyBraces(Scan, Syntax.GetIfConsequence(Node), NoNode, Node, false);
			for(const NodeId Branch : Syntax.GetBranchedConsequences(Node)) CollectBodyBraces(Scan, Branch, NoNode, Node, false);
			NodeId Alternative = Syntax.GetFieldChild(Node, ChildRole::Alternative);
			// 見出と同じノードに並ぶ波括弧の間の文列も後続の枝の本体
			if(Syntax.Is(Node, Role::DirectControlBraceLayout) && !Children.empty()) {
				const NodeId Close = Children.back(), Seq = Syntax.GetPrevSibling(Close), Open = Syntax.GetPrevSibling(Seq);
				if(
					Syntax.Is(Close, Role::ClosingBraceToken) && Syntax.Is(Seq, Role::StmtSeq) && Syntax.Is(Open, Role::OpeningBraceToken) &&
					Syntax.Is(Syntax.GetPrevSibling(Open), Role::Else)
				) Alternative = Seq;
			}
			CollectBodyBraces(Scan, Alternative, NoNode, Node, true);
		} else if(Syntax.Is(Node, Role::BodyOwner)) {
			// 本体のフィールド又は本体ラッパーの選択
			NodeId Body = Syntax.GetFieldChild(Node, ChildRole::Body);
			for(const NodeId Child : Children) if(Body == NoNode && Syntax.Is(Child, Role::BodyWrapper)) Body = Child;
			// 宣言の有効範囲と巻上を保つラベル付の宣言のラッパーの除外
			if(!Syntax.Is(Node, Role::Labeled) || !Syntax.Is(Body, Role::Decl)) CollectBodyBraces(Scan, Body, NoNode, Node, false);
		}
		// 終了
		return;
	}

	/**
	 * 所有者の波括弧の候補と意味条件の共有関数
	 * 候補の判定費用 Q と候補数 C に対し期待値 O(Q + C)
	 * @param Scan 子から親へ共有する走査状態
	 * @param Node 本体又は枝の所有者
	 * @throws std::bad_alloc 候補又は共有表のメモリーを確保出来ない場合
	 * @throws std::length_error 候補列の要素数上限を超える場合
	 * @throws std::out_of_range ノードの識別子が範囲外の場合
	 */
	void BodyStructure::CollectCandidates(BodyBraceScan &Scan, const NodeId Node) const {
		// 正規化しない領域の内側の所有者の終了（エラーに接する端の本体は，本体毎の候補の収集で避ける，整形仕様 5.4，5.6）
		if(SyntaxNormalizer::GetNormalizationBarrierOf(Scan.Syntax, Node).IsProtected) return;
		// 此の所有者で初めて確定した候補だけを，共有する意味条件へ反映する
		const size_t First = Scan.Candidates.size();
		CollectOwner(Scan, Node);
		for(size_t Idx = First; Idx < Scan.Candidates.size(); ++Idx) {
			const BodyBraceCandidate &Found = Scan.Candidates[Idx];
			Scan.Forms.insert_or_assign(Found.Body, Found.IsAdd);
			for(const NodeId Layer : Found.Layers) Scan.Forms.insert_or_assign(Layer, false);
		}
		// 終了
		return;
	}

	/**
	 * 全所有者の波括弧の正規化の一括収集関数（整形仕様 6.5）
	 * 候補整列の費用 S，判定の総探索量 Q，生成・移譲の総処理量 G に対し期待値 O(S + Q + G)
	 * @param Syntax 現在の構文
	 * @param Plan 全所有者の書換計画の格納先
	 * @throws FormatLimitExceeded 必要な波括弧の生成形式・部品が不正な場合
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectBraceBatch(const SyntaxModel &Syntax, RewritePlan &Plan) const {
		// 全所有者の波括弧の正規化の一括収集
		std::vector<NodeId> Owners;
		for(const Role Wanted : {Role::BodyOwner, Role::ElseClause, Role::If}) {
			const std::span<const NodeId> Nodes = Syntax.GetNodesWith(Wanted);
			Owners.insert(Owners.end(), Nodes.begin(), Nodes.end());
		}
		for(const NodeId Branch : Syntax.GetNodesWith(Role::ValBranching)) Owners.push_back(Syntax.GetParentOf(Branch));
		Owners = SortInDocOrder(Syntax, Owners);
		BodyBraceScan Scan{Syntax};
		for(std::vector<NodeId>::const_reverse_iterator Owner = Owners.rbegin(); Owner != Owners.rend(); ++Owner) {
			BodyStructure().CollectCandidates(Scan, *Owner);
		}
		std::unordered_set<NodeId> Removed;
		for(const BodyBraceCandidate &Found : Scan.Candidates) {
			if(Found.IsAdd) Plan.Steps.push_back(Generation::BraceBodyStep(Syntax, Found.Body, *Found.Form));
			else if(Syntax.Is(Found.Body, Role::BodyWrapper)) {
				// 本体ラッパーを残す形式での波括弧の除去（アンカーは中の文の前後へ移す）
				// 文の並びが別のラッパーに入る場合は，前置のラベルとアノテーションを移して其のラッパーも除去
				const NodeId Stmts = Syntax.GetFirstContentChild(Found.Body);
				const bool IsSequence = Syntax.Is(Stmts, Role::StmtSeq);
				const NodeId Stmt = IsSequence ? Syntax.GetLastContentChild(Stmts) : Stmts;
				const AnchorTarget Before{IsSequence ? Syntax.GetFirstContentChild(Stmts) : Stmts, false}, After{Stmt, true};
				for(const NodeId Token : Syntax.GetChildrenOf(Found.Body)) {
					if(Token == Stmts) continue;
					const AnchorTarget &Target = Syntax.Is(Token, Role::OpeningBraceToken) ? Before : After;
					Plan.Steps.push_back({RewriteKind::Remove, Token, {}, {Token, Target, Target, Target}});
				}
				if(!IsSequence) continue;
				uint32_t Idx = 0; // 波括弧を除いた本体の中の位置
				for(NodeId Prefix = Before.Node; Prefix != Stmt; Prefix = Syntax.GetNextNamedSibling(Prefix)) {
					RewriteStep Step{RewriteKind::Move, Prefix};
					Step.Dst = Found.Body;
					Step.Idx = Idx++;
					Plan.Steps.push_back(std::move(Step));
				}
				Plan.Steps.push_back({RewriteKind::Unwrap, Stmts});
			} else {
				if(Syntax.Is(Found.Body, Role::StmtSeq)) {
					const AnchorTarget Before{Found.Body, false}, After{Found.Body, true};
					Plan.Steps.push_back({RewriteKind::Remove, Syntax.GetPrevSibling(Found.Body), {}, {NoNode, Before, Before, Before}});
					Plan.Steps.push_back({RewriteKind::Remove, Syntax.GetNextSibling(Found.Body), {}, {NoNode, After, After, After}});
				}
				// アット規則の `if` は，`else` の後では接頭辞の無い語で連鎖を成す
				const NodeId Stmt = Syntax.GetFirstContentChild(Found.Layers.back());
				if(
					const NodeId Lead = Syntax.GetFirstEdge(Stmt).Leaf;
					Syntax.Is(Stmt, Role::If) && Syntax.GetNode(Lead).Lexeme.starts_with("@")
				) {
					Plan.Steps.push_back({RewriteKind::SetLexeme, Lead, std::string(std::string_view(Syntax.GetNode(Lead).Lexeme).substr(1))});
					// `else if` は１つの見出の語に為る為，前後の文中のコメントは条件の前へ移す
					const AnchorTarget Before{Stmt, false}, Cond{Syntax.GetNamedChild(Stmt, 0), false};
					Plan.Steps.push_back({RewriteKind::Retarget, Stmt, {}, {Stmt, Before, {Stmt, true}, Before, Cond, Cond}});
				}
				for(const NodeId Layer : Found.Layers) if(Removed.insert(Layer).second) Plan.Steps.push_back({RewriteKind::Unwrap, Layer});
			}
		}
		// 終了
		return;
	}

	/**
	 * 幅に依存しない本体のコード行数の取得関数
	 * 波括弧の除去候補は正規化と同じ意味条件で求め，構文は変更しない
	 * 本体のノード数 V と波括弧の判定費用 Q に対し期待値 O(V + Q)
	 * @param Scan 同じ構文で共有する行数の事実
	 * @param Body 関数又はラムダの本体
	 * @return 必須のコード行数（３行で飽和）
	 * @throws std::bad_alloc 作業列又は要約のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::out_of_range ノードの識別子が範囲外の場合
	 */
	size_t BodyStructure::CountRequiredLines(BodyLineScan &Scan, const NodeId Body) {
		const SyntaxModel &Syntax = Scan.Braces.Syntax;
		Scan.Braces.ShouldRequireForms = false;
		// ノード番号で引く行数の表を現在のノード数へ伸ばす
		if(Scan.Counts.size() < Syntax.GetNodeCount()) Scan.Counts.resize(Syntax.GetNodeCount());
		// 親の関数で確定済のネストした本体の，外側の開閉を除く共有済の必須行数の返戻
		if(Scan.Counts[Body].IsCounted) return Scan.Counts[Body].Content;
		// 子の後行順と，同じ意味条件で波括弧を省ける本体の取得
		std::vector<NodeId> Nodes{Body};
		for(size_t Idx = 0; Idx < Nodes.size(); ++Idx) {
			const NodeId Node = Nodes[Idx];
			if(Scan.Counts[Node].IsCounted || Syntax.Is(Node, Role::Comment)) continue;
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Node);
			Nodes.insert(Nodes.end(), Children.begin(), Children.end());
		}
		for(std::vector<NodeId>::const_reverse_iterator It = Nodes.rbegin(); It != Nodes.rend(); ++It) {
			const NodeId Node = *It;
			if(!Scan.Counts[Node].IsCounted) BodyStructure().CollectCandidates(Scan.Braces, Node);
		}
		// コメントを除く文列は加算し，同行の見出と式は最大値で合成する
		for(std::vector<NodeId>::const_reverse_iterator It = Nodes.rbegin(); It != Nodes.rend(); ++It) {
			const NodeId Node = *It;
			if(Scan.Counts[Node].IsCounted) continue;
			if(Syntax.Is(Node, Role::Comment) || Syntax.Is(Node, Role::DeferredLiteralBody)) {
				Scan.Counts[Node].IsCounted = true;
				continue;
			}
			const bool IsSequence = Syntax.Is(Node, Role::FunctionBodyContainer) || Syntax.Is(Node, Role::ImplicitResultBody) ||
			Syntax.Is(Node, Role::InnerFunctionStmts) || Syntax.Is(Node, Role::StmtSeq) || Syntax.Is(Node, Role::IndentedBody) ||
			Syntax.Is(Node, Role::CompoundBody) || Syntax.Is(Node, Role::LexicalBlock) || Syntax.Is(Node, Role::Block) ||
			Syntax.Is(Node, Role::KeywordSection) || Syntax.Is(Node, Role::ClosureStmts);
			const bool IsPreprocBranch = Syntax.Is(Node, Role::PreprocBranch);
			size_t Count = 0, Content = 0, Clauses = 0, HeaderLines = 0, DirectiveLines = 0;
			bool HasEnd = false, HasIndent = false, HasDirectBody = false, HasMultilineSection = false, HasBrace = false, HasColon = false;
			bool HasColonBody = false; // 本体を開く `:` の後に内容が在るか
			const NodeId BodyField = Syntax.GetFieldChild(Node, ChildRole::Body);
			NodeId PreviousNamed = NoNode;
			for(const NodeId Child : Syntax.GetChildrenOf(Node)) {
				if(Syntax.Is(Child, Role::Comment)) continue;
				HasEnd = HasEnd || Syntax.IsTokenRole(Child, Role::BlockCloseKeyword);
				HasBrace = HasBrace || Syntax.IsTokenRole(Child, Role::OpeningBraceToken);
				HasIndent = HasIndent || Syntax.Is(Child, Role::IndentedBody);
				HasColon = HasColon || Syntax.Is(Node, Role::ColonBodyHost) && Syntax.IsTokenRole(Child, Role::ColonToken);
				const bool IsSeparateClause = !Syntax.Is(Node, Role::ConditionalExpr) && !Syntax.Is(Node, Role::TernaryExpr) &&
				(Syntax.Is(Child, Role::ElseKeyword) || Syntax.Is(Child, Role::ElseClause) || Syntax.Is(Child, Role::ElseIfClause)) &&
				!IsEmptyBracedBody(Syntax, PreviousNamed);
				if(
					IsSeparateClause && Syntax.Is(Child, Role::ElseKeyword) && !Syntax.Is(Node, Role::ElseClause) &&
					!Syntax.Is(Node, Role::ElseIfClause)
				) ++Clauses;
				// 条件分岐の始まり・後続枝・終わりのディレクティブは其々１行を占める
				if(Syntax.Is(Child, Role::PreprocDirectiveOpen) || Syntax.Is(Child, Role::PreprocDirectiveClose)) ++DirectiveLines;
				// ディレクティブの行に在る条件・名前は，行を加えない
				if(!Syntax.IsNamed(Child) || IsPreprocBranch && IsHeaderField(Syntax, Child)) continue;
				const size_t ChildLines = Scan.Counts[Child].Total;
				PreviousNamed = Child;
				HasMultilineSection = HasMultilineSection || ChildLines > 1 && Syntax.Is(Child, Role::KeywordSection);
				HasDirectBody = HasDirectBody || ChildLines && (
					Syntax.Is(Child, Role::InnerFunctionStmts) || Syntax.Is(Child, Role::ValStmtSeq) || Syntax.Is(Child, Role::CaseClause) ||
					Syntax.Is(Child, Role::SwitchEntry) || Child == BodyField
				);
				if(!ChildLines) continue;
				HasColonBody = HasColonBody || HasColon;
				if((Syntax.Is(Node, Role::KeywordSection) || Syntax.Is(Node, Role::KeywordBlock)) && IsHeaderField(Syntax, Child)) {
					HeaderLines = std::max(HeaderLines, ChildLines);
					continue;
				}
				++Content;
				if(!IsSequence && IsSeparateClause && (Syntax.Is(Child, Role::ElseClause) || Syntax.Is(Child, Role::ElseIfClause))) {
					Clauses += ChildLines;
				} else {
					Count = (IsSequence || IsPreprocBranch) && !Scan.IsBodyInline[Child] ?
					std::min(static_cast<size_t>(3), Count + ChildLines) :
					std::max(Count, ChildLines);
				}
			}
			const size_t SectionLines = Count;
			Count = std::max(Count, HeaderLines);
			const size_t ContentLines = Count;
			const std::unordered_map<NodeId, bool>::const_iterator Form = Scan.Braces.Forms.find(Node);
			const bool IsBraced =
			Syntax.IsBracedBody(Node) || HasBrace && Syntax.Is(Node, Role::IndentContainer) && !Syntax.Is(Node, Role::ObjectLike);
			const bool IsRequiredBrace =
			IsBraced && !Syntax.Is(Node, Role::InlineBraceBody) && (Form == Scan.Braces.Forms.end() || Form->second);
			if(
				Content && (
					IsRequiredBrace || HasColonBody || Syntax.Is(Node, Role::PatternBranch) || HasDirectBody && (
						Syntax.Is(Node, Role::DirectBraceLayout) || Syntax.Is(Node, Role::DirectControlBraceLayout) ||
						Syntax.Is(Node, Role::LambdaLiteral) || Syntax.Is(Node, Role::SwitchBodyLayout)
					) || HasEnd && Syntax.Is(Node, Role::ExpandedBody) && (HasDirectBody || Syntax.Is(Node, Role::ExplicitKeywordBody))
				)
			) Count = 3;
			else if(IsPreprocBranch) Count = std::min(static_cast<size_t>(3), Count + Clauses + DirectiveLines);
			else if(Syntax.Is(Node, Role::InlineBraceBody) && Content) Count = Count > 1 ? 3 : 1;
			else if(IsBraced && !Content) Count = 1;
			else if(
				Syntax.Is(Node, Role::KeywordSection) && (
					Syntax.Is(Node, Role::ExceptionSection) || Syntax.Is(Node, Role::FinalSection) || Syntax.Is(Node, Role::Else) &&
					(Syntax.Is(Syntax.GetParentOf(Node), Role::ExplicitKeywordBody) || Syntax.Is(Syntax.GetParentOf(Node), Role::StmtSeq))
				)
			) Count = std::min(static_cast<size_t>(3), SectionLines + std::max(static_cast<size_t>(1), HeaderLines));
			else if(HasIndent && Content) Count = std::min(static_cast<size_t>(3), Count + Clauses + 1);
			// 単一文本体のキーワード形式は同行で，複数文本体は見出と終端も必須行にする
			else if(HasEnd && Syntax.Is(Node, Role::KeywordBlock)) Count = Count > 1 || HasMultilineSection ? 3 : 1;
			else if(!IsSequence) {
				if(Syntax.Is(Node, Role::DoLoop) && HasClauseLineBreak(Syntax, Node, Scan.Braces.Forms)) ++Clauses;
				Count = std::min(static_cast<size_t>(3), std::max(static_cast<size_t>(1), Count) + Clauses);
			}
			// 幅で分けた統合宣言は出力する宣言毎に行を数える
			if(Scan.DeclRows) if(const std::span<const uint32_t> Rows = Scan.DeclRows->GetRowsOf(Node); !Rows.empty()) {
				Count = std::min(static_cast<size_t>(3), Count + Rows.size() - 1);
			}
			// 構文上の単行制約は，任意の折返だけでなく本体の境界にも適用する
			if(Scan.IsBodyInline[Node]) Count = IsSequence && !Content ? 0 : 1;
			Scan.Counts[Node] = {static_cast<uint8_t>(Scan.IsBodyInline[Node] ? Count : ContentLines), static_cast<uint8_t>(Count), true};
		}
		// 本体の必須行数の返戻
		return Scan.Counts[Body].Content;
	}
} // namespace Core
