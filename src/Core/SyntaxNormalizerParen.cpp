#include "SyntaxNormalizer.hpp"
#include "../Util/FormatLimitExceeded.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Core {
	namespace {
		/**
		 * 処理系の制御フローの解析が直に置いた時だけ値を読む真偽値リテラルかの判定関数
		 * O(1)
		 * @param Syntax 構文モデル又は其の照会の記録
		 * @param Node 括弧の層を透過した中身
		 * @return 直に置いたリテラルだけを解析する文法の `true`，`false` の語なら `true`
		 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
		 */
		template<class View> bool IsDirectlyAnalyzedBoolLiteral(const View &Syntax, const NodeId Node) {
			// 文法の解析の性質と真偽値の語かの返戻
			return Syntax.GetRules().DoesFlowAnalysisReadDirectOperandOnly &&
			(Syntax.IsWord(Node, Word::True) || Syntax.IsWord(Node, Word::False));
		}

		/**
		 * カンマ式を括弧無で直に受ける位置かの判定関数（式文・`return` 文・`co_return` 文・送出式でない `throw` 文・テンプレートの置換・`for` の見出の節）
		 * 其れ以外の位置（並びの要素・演算子の被演算子・代入式だけを受ける送出式等の位置・カンマ式の被演算子）は，括弧を外すと要素が分かれるか結合・木の形が変わる為に受けない
		 * O(1)
		 * @param Syntax 構文モデル又は其の照会の記録
		 * @param Parent 括弧の親
		 * @return カンマ式の括弧を外しても読みが変わらない位置なら `true`
		 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
		 */
		template<class View> bool IsBareCommaExprSlot(const View &Syntax, const NodeId Parent) {
			// 文・節が受ける式の全体かの返戻
			return Syntax.Is(Parent, Role::ExprStmt) || Syntax.Is(Parent, Role::ReturningStmt) ||
			Syntax.Is(Parent, Role::ThrowStmt) && !Syntax.Is(Parent, Role::ThrowVal) || Syntax.Is(Parent, Role::TemplateInterpolation) ||
			Syntax.Is(Parent, Role::CountedLoop);
		}
	}

	struct SyntaxNormalizer::UntrackedParenRead {
		/**
		 * 登録前の共有事実の読取関数
		 * O(1)
		 * @param Syntax 構文モデル
		 * @param Node 事実の所有ノード
		 * @param Kind 事実の種類
		 */
		static void Note(const SyntaxModel &Syntax, const NodeId Node, const NormalizationFacts::ParenFactKind Kind) {
			static_cast<void>(Syntax);
			static_cast<void>(Node);
			static_cast<void>(Kind);
			// 終了
			return;
		}

		/**
		 * 登録前の同種の事実の読取関数
		 * O(1)
		 * @param Node 読んだ事実の所有ノード
		 */
		void DependOn(const NodeId Node) const {
			static_cast<void>(Node);
			// 終了
			return;
		}

		/**
		 * 登録前の照会範囲の生成関数
		 * O(1)
		 * @param Syntax 構文モデル
		 * @param Node 事実の所有ノード
		 * @param Kind 事実の種類
		 */
		UntrackedParenRead(const SyntaxModel &Syntax, const NodeId Node, const NormalizationFacts::ParenFactKind Kind) {
			static_cast<void>(Syntax);
			static_cast<void>(Node);
			static_cast<void>(Kind);
			// 終了
			return;
		}
	}; // 透過する括弧だけを書き換える間は照会の登録を持たない範囲

	/**
	 * 登録前の構文モデルの取得関数
	 * O(1)
	 * @param Syntax 構文モデル
	 * @return 構文モデル
	 */
	const SyntaxModel &SyntaxNormalizer::GetParenModel(const SyntaxModel &Syntax) {
		// モデルの返戻
		return Syntax;
	}

	/**
	 * 登録中の構文モデルの取得関数
	 * O(1)
	 * @param Syntax 括弧の読取口
	 * @return 構文モデル
	 */
	const SyntaxModel &SyntaxNormalizer::GetParenModel(const SyntaxModel::ParenView &Syntax) {
		// モデルの返戻
		return Syntax.GetModel();
	}

	/**
	 * JavaScript, TypeScript の `await` 式を `await` 名への呼出・添字と誤読した後置の連鎖かの判定関数
	 * パーサーは `await (0, f)(x)` を `await` 名を被呼出側とする呼出と読む
	 * `await [a, b][0]` は `await` 名への添字と読む
	 * 初回に調べるノード数 N，照会数 Q とテキスト総長 L に対し期待値 O(N + Q + L)
	 * @param Syntax 構文モデル
	 * @param Node 判定する式
	 * @return 左端が `await` 名への呼出・添字の後置の連鎖なら `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::HasLeadingAwaitName(const View &Syntax, NodeId Node) {
		// 待機式の照会表と走査列の準備
		std::unordered_map<NodeId, bool> &Memo = Syntax.EditNormalizationFacts().Parens->Scan.LeadingAwait;
		std::vector<NodeId> Pending;
		bool HasLeadingAwait = false;
		while(true) {
			if(const std::unordered_map<NodeId, bool>::const_iterator Known = Memo.find(Node); Known != Memo.end()) {
				ParenReading<View>::Note(Syntax, Node, NormalizationFacts::ParenFactKind::LeadingAwait);
				HasLeadingAwait = Known->second;
				break;
			}
			const ParenReading<View> Read(Syntax, Node, NormalizationFacts::ParenFactKind::LeadingAwait);
			Pending.push_back(Node);
			if(!Syntax.Is(Node, Role::AwaitNameReceiver)) break;
			const NodeId Head = Syntax.GetChild(Node, 0);
			if(Syntax.Is(Head, Role::Identifier) && Syntax.IsWord(Head, Word::AwaitName)) {
				HasLeadingAwait = !Syntax.GetNode(Head).Facts.IsKeywordName && !Syntax.Is(Node, Role::MemberExpr);
				break;
			}
			Node = Head;
			Read.DependOn(Node);
		}
		for(const NodeId Visited : Pending) Memo.emplace(Visited, HasLeadingAwait);
		// 同じ左端を持つ連鎖の共有結果の返戻
		return HasLeadingAwait;
	}

	/**
	 * 後置の連鎖の受手に置ける原子式かの判定関数
	 * 初回に調べるノード数 N，照会数 Q とテキスト総長 L に対し期待値 O(N + Q + L)
	 * @param Syntax 構文モデル
	 * @param Node 判定する式
	 * @return 原子式なら `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsPostfixAtom(const View &Syntax, NodeId Node) {
		const ParenReading<View> RootRead(Syntax, Node, NormalizationFacts::ParenFactKind::PostfixAtoms);
		// 待機式の読違を原子式の判定から除く場合の返戻
		if(HasLeadingAwaitName(Syntax, Node)) return false;
		std::unordered_map<NodeId, bool> &Memo = Syntax.EditNormalizationFacts().Parens->Scan.PostfixAtoms;
		std::vector<NodeId> Pending;
		bool IsAtom = false;
		while(true) {
			if(const std::unordered_map<NodeId, bool>::const_iterator Known = Memo.find(Node); Known != Memo.end()) {
				ParenReading<View>::Note(Syntax, Node, NormalizationFacts::ParenFactKind::PostfixAtoms);
				IsAtom = Known->second;
				break;
			}
			const ParenReading<View> Read(Syntax, Node, NormalizationFacts::ParenFactKind::PostfixAtoms);
			Pending.push_back(Node);
			// 原子に達した事の返戻
			if(
				Syntax.Is(Node, Role::PostfixReceiverLeaf) ||
				Syntax.Is(Node, Role::Construction) && Syntax.GetFieldChild(Node, ChildRole::Args) != NoNode ||
				Syntax.Is(Node, Role::AtomicConstruction) || Syntax.Is(Node, Role::AtomicNum)
			) {
				IsAtom = true;
				break;
			}
			const uint32_t Count = Syntax.GetChildCount(Node);
			const NodeId Last = Syntax.GetChild(Node, Count - 1);
			// 後置の連鎖でない式・メンバーへのポインター (`.*` / `->*`)・オプショナルチェーンの返戻
			if(
				const bool IsChain =
				Syntax.Is(Node, Role::PostfixReceiverChain) || Syntax.Is(Node, Role::PostfixTry) || Syntax.Is(Node, Role::PostfixExpr) &&
				(Syntax.Is(Last, Role::ExclamationMark) || Syntax.IsTokenRole(Last, Role::NonNullAssertionToken)); !Count || !IsChain ||
				Syntax.Is(Node, Role::FieldExpr) &&
				Syntax.HasLastTokenRole(Syntax.GetFieldChild(Node, ChildRole::Operator), Role::PtrMemberAccess) || View::HasChildMatching(
					Syntax,
					Node,
					[&Syntax](const NodeId Child) -> bool {
						// 後置の連鎖を阻むオプショナルチェーンの記号かの返戻
						return Syntax.Is(Child, Role::OptionalChain) || Syntax.Is(Child, Role::OptionalNavigationMark) ||
						Syntax.Is(Child, Role::NavigationSuffix) && Syntax.IsTokenRole(Syntax.GetChild(Child, 0), Role::OptionalAccessToken);
					}
				)
			) break;
			// パーサーが呼出と読んだ前置・中置式も，先頭を辿って除く
			Node = Syntax.GetChild(Node, 0);
			Read.DependOn(Node);
		}
		for(const NodeId Visited : Pending) Memo.emplace(Visited, IsAtom);
		// 各子の確定した原子式の判定の返戻
		return IsAtom;
	}

	/**
	 * 前置の演算子の呼出と読んだ Swift の括弧の実引数の並びの取得関数
	 * tree-sitter-swift は前置の演算子の後の括弧 (`-(y)` / `!(y)`) を演算子の呼出と読む
	 * 否定の `!` は名前付の `bang` ノードとして読まれる
	 * 中置式に続く前置演算 (`x + -(y)`) は，中置式の末尾のトークンとして読まれる (`(x + -)(y)`)
	 * 参照する式のノード数 N とテキストの総長 L に対し O(N + L)
	 * @param Syntax 構文モデル
	 * @param Node ノード
	 * @return 前置の演算子の被演算子を包む括弧と読んだ実引数の並び（其の形でなければ `NoNode`）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
	 */
	template<class View> NodeId SyntaxNormalizer::GetPrefixCallArgs(const View &Syntax, const NodeId Node) {
		// 前置の演算子の呼出の形でない事の返戻
		if(Syntax.GetChildCount(Node) != 2 || !Syntax.Is(Node, Role::OperatorCall)) return NoNode;
		// 呼出側の前置の演算子（中置の式の末尾のトークンを含む）
		NodeId Prefix = Syntax.GetChild(Node, 0);
		if(Syntax.IsNamed(Prefix) && !Syntax.Is(Prefix, Role::ExclamationMark)) {
			const uint32_t Count = Syntax.GetChildCount(Prefix);
			Prefix = Count > 1 ? Syntax.GetChild(Prefix, Count - 1) : NoNode;
			// 末尾が演算子のトークンでない事の返戻
			if(Prefix == NoNode || Syntax.IsNamed(Prefix)) return NoNode;
		}
		const NodeId Suffix = Syntax.GetChild(Node, 1);
		// 前置の演算子と実引数の並びの組でない事の返戻
		if(
			!Syntax.GetRules().CanFuseOperatorChar(Syntax.GetFirstChar(Prefix)) || !Syntax.Is(Suffix, Role::CallSuffix) ||
			Syntax.GetNamedChildCount(Suffix) != 1
		) return NoNode;
		const NodeId Args = Syntax.GetNamedChild(Suffix, 0);
		// 実引数の並びの返戻
		return Syntax.Is(Args, Role::ValArgs) ? Args : NoNode;
	}

	/**
	 * 単一のノードから確定する演算子の優先順位の取得関数
	 * 比較・後置・前置・名前付の中置の役割と，演算子の表に在る名前の無い子のトークンで決める（被演算子の優先順位は辿らない）
	 * 直接の子の数 C とテキスト総長 L に対し期待値 O(C + L)
	 * @param Syntax 構文モデル
	 * @param Node 優先順位を取得するノード
	 * @return 優先順位（演算子を持たなければ０）
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> int SyntaxNormalizer::GetDirectOperatorPrec(const View &Syntax, const NodeId Node) {
		// 比較のテキストを持つ中置の演算子の優先順位の返戻
		if(
			Syntax.Is(Node, Role::CmpInfix) &&
			Syntax.GetRules().CmpOperators.contains(Syntax.GetText(Syntax.GetFieldChild(Node, ChildRole::Operator)))
		) return 7; // 比較演算子の優先順位
		// 波括弧で閉じる Kotlin，Swift のラムダの後置の優先順位の返戻
		if(Syntax.Is(Node, Role::LambdaLiteral)) return 16; // 後置の優先順位
		if(Syntax.Is(Node, Role::OperatorCall)) {
			const NodeId Head = Syntax.GetChild(Node, 0);
			// Swift の呼出での演算子始まりに応じた前置又は後置の優先順位の返戻
			return !Syntax.IsNamed(Head) || Syntax.Is(Head, Role::ExclamationMark) ? 15 : 16; // 前置１５と後置１６の使分
		}
		// 前置単項（型アサーション，Swift の片側だけの範囲 `..<n` と前置の増減 `++x` を含む）の優先順位の返戻
		if(
			Syntax.Is(Node, Role::PrefixUnary) || Syntax.Is(Node, Role::RangeWithoutStart) ||
			Syntax.Is(Node, Role::TypeAssertion) && Syntax.Is(Syntax.GetChild(Node, 0), Role::AngleBracketList) ||
			Syntax.Is(Node, Role::UpdateExpr) && !Syntax.IsNamed(Syntax.GetChild(Node, 0))
		) return 15; // 前置の優先順位
		// 後置（Swift の片側だけの範囲 `n...` を含む）の優先順位の返戻
		if(Syntax.Is(Node, Role::PostfixOrUpdateExpr) || Syntax.Is(Node, Role::RangeWithoutEnd)) return 16; // 後置の優先順位
		if(Syntax.Is(Node, Role::SwitchWithPrec)) {
			// C# の呼出の後置の優先順位の返戻
			if(Syntax.Is(Node, Role::InvocationExpr)) return 16; // 呼出の優先順位
			// C# の `switch` 式と `with` 式の優先順位の返戻
			if(Syntax.Is(Node, Role::SwitchOrWithExpr)) return 14; // 値を持つ制御式の優先順位
		}
		if(Syntax.Is(Node, Role::KeywordExprPrec)) {
			// `await` の前置単項の優先順位の返戻
			if(Syntax.Is(Node, Role::AwaitVal)) return 15; // 待機式の優先順位
			// 後置のメンバーの参照・呼出の優先順位（`(a + b)(c)` の被呼出式の括弧を保護）の返戻
			if(Syntax.Is(Node, Role::CallAttributeOrSubscript)) return 16; // 後置の優先順位
			// トークン表に無い三項の優先順位の返戻
			if(Syntax.Is(Node, Role::ConditionalExpr)) return 2;
			// `not` の比較より下で `and` より上の優先順位（`not (a and b)` / `(not a) == b` の括弧を保持する）の返戻
			if(Syntax.Is(Node, Role::LogicalNegation)) return 6; // 論理否定の優先順位
		}
		// Kotlin の中置関数の優先順位（利用者が順位を定める Swift は対象外）の返戻
		if(Syntax.Is(Node, Role::NamedInfixCall)) return 10; // 名前付中置関数の優先順位
		// Swift の `as` / `as?` の優先順位（`CastingPrecedence` は `nil` 合体と範囲の間）の返戻
		if(Syntax.Is(Node, Role::ComposedTypeCast)) return 9; // 型変換の優先順位
		// Ruby のメソッド呼出での受手の二項式保護用の後置の優先順位の返戻
		if(Syntax.Is(Node, Role::CommandCall)) return 16; // メソッド呼出の優先順位
		const SyntaxRules &Rules = Syntax.GetRules();
		for(const NodeId Child : Syntax.GetChildrenOf(Node)) {
			if(Syntax.IsNamed(Child)) continue;
			const std::string_view Operator = Syntax.GetLexemeOf(Child);
			const std::unordered_map<std::string_view, int>::const_iterator Found = Rules.OperatorPrec.find(Operator);
			if(Found == Rules.OperatorPrec.end()) continue;
			if(Syntax.Is(Node, Role::IterationHeader) && !Rules.AssignmentOperators.contains(Operator)) {
				// 反復対象の文法が許す最弱の優先順位の返戻
				return Syntax.Is(Node, Role::ComprehensionIteration) ? 3 : 1; // 内包表記と通常の反復の最弱の優先順位
			}
			// 投影されたトークンの優先順位の返戻
			return Found->second;
		}
		// 演算子を持たない事の返戻
		return 0;
	}

	/**
	 * 演算子の優先順位の取得関数
	 * 初回に評価する式のノード数 N とテキスト総長 L に対し期待値 O(N + L)，再照会は期待値 O(1)
	 * @param Syntax 構文モデル
	 * @param OperatorNode 優先順位を取得する演算子のノード
	 * @param Memo ノード別の優先順位の控え（連なる後置アサーションの途中のノードも共有する）
	 * @return 優先順位（不明時は０）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> int SyntaxNormalizer::GetOperatorPrec(
		const View &Syntax,
		const NodeId OperatorNode,
		std::unordered_map<NodeId, int> &Memo
	) const {
		// 優先順位の照会済の結果の取得
		// 確定済の照会では走査枠を確保しない
		if(const std::unordered_map<NodeId, int>::const_iterator Known = Memo.find(OperatorNode); Known != Memo.end()) {
			ParenReading<View>::Note(Syntax, OperatorNode, NormalizationFacts::ParenFactKind::Prec);
			// 同じ構造で確定した優先順位の返戻
			return Known->second;
		}
		const ParenReading<View> CachedRead(Syntax, OperatorNode, NormalizationFacts::ParenFactKind::Prec);
		enum class Phase : uint8_t { Enter, Prefix, Assertion, Complete }; // 式の優先順位を調べる段階の遷移順
		// 式の優先順位の評価の状態
		struct Frame {
			NodeId Node;
			NodeId Operand = NoNode;
			std::vector<NodeId> Chain {};
			Phase State = Phase::Enter;
		}; // 同じ結果を共有するアサーションの連鎖
		// ネストの式と後置のアサーションを段階毎に評価
		std::vector<Frame> Pending { { OperatorNode } };
		int Result = 0;
		while(!Pending.empty()) {
			const ParenReading<View> Read(Syntax, Pending.back().Node, NormalizationFacts::ParenFactKind::Prec);
			switch(Frame &Cur = Pending.back(); Cur.State) {
			case Phase::Enter:
				if(
					const std::unordered_map<NodeId, int>::const_iterator Known = Pending.size() > 1 ? Memo.find(Cur.Node) : Memo.end();
					Known != Memo.end()
				) {
					Result = Known->second;
					Pending.pop_back();
					continue;
				}
				if(
					const NodeId Node = Cur.Node;
					Syntax.Is(Node, Role::LowKeywordPrec) && (
						Syntax.Is(Node, Role::UnaryVal) && Syntax.Is(Syntax.GetChild(Node, 0), Role::LowPrecUnaryKeyword) ||
						Syntax.Is(Node, Role::LowPrecPatternTest)
					)
				) Result = 1;
				else if(
					Syntax.Is(Node, Role::TypeColonParent) || Syntax.Is(Node, Role::AngleBracketList) || Syntax.Is(Node, Role::SizedDeclarator)
				) Result = 0;
				else if(Syntax.Is(Node, Role::OpenPrefixExpr)) Result = 1;
				else if(Syntax.Is(Node, Role::PatternAbsorbsInfix)) {
					// パターンの右端へ開いた二項式（`a is null || b` の `||`）は処理系の読みでは型検査の外で結合する為，其の内で最も弱い演算子の優先順位とする
					Result = GetDirectOperatorPrec(Syntax, Node);
					for(
						NodeId Edge = Syntax.GetLastNamedChild(Node);
						Edge != NoNode && Syntax.GetChildCount(Edge) && Syntax.IsNamed(Syntax.GetChild(Edge, Syntax.GetChildCount(Edge) - 1));
						Edge = Syntax.GetLastNamedChild(Edge)
					) {
						if(
							const int EdgePrec = Syntax.Is(Edge, Role::BinaryExpr) ? GetDirectOperatorPrec(Syntax, Edge) : 0;
							EdgePrec && EdgePrec < Result
						) Result = EdgePrec;
					}
				} else if(Syntax.Is(Node, Role::KeywordUnary) || Syntax.Is(Node, Role::PrefixAwait) || HasLeadingAwaitName(Syntax, Node)) {
					Result = 15; // 前置の優先順位
				} else {
					Cur.State = Phase::Prefix;
					if(Syntax.Is(Node, Role::PrefixAbsorbsInfix)) {
						Cur.Operand = Syntax.GetLastNamedChild(Node);
						while(Syntax.Is(Cur.Operand, Role::PrefixExpr)) Cur.Operand = Syntax.GetLastNamedChild(Cur.Operand);
						if(Cur.Operand != NoNode) {
							Read.DependOn(Cur.Operand);
							Pending.push_back({ Cur.Operand });
							continue;
						}
					}
					Result = 0;
					continue;
				}
				Cur.State = Phase::Complete;
				continue;
			case Phase::Prefix:
				if(Cur.Operand != NoNode && Result && Result < 15) { // 前置より弱い被演算子の境界
					Cur.State = Phase::Complete;
					continue;
				}
				Cur.State = Phase::Assertion;
				Result = 0;
				if(Syntax.Is(Cur.Node, Role::NonNullAssertion)) {
					Cur.Operand = Syntax.GetNamedChild(Cur.Node, 0);
					for(; !Result && Syntax.Is(Cur.Operand, Role::NonNullAssertion); Cur.Operand = Syntax.GetNamedChild(Cur.Operand, 0)) {
						Read.DependOn(Cur.Operand);
						if(const std::unordered_map<NodeId, int>::const_iterator At = Memo.find(Cur.Operand); At != Memo.end()) {
							Result = At->second;
							continue;
						}
						Cur.Chain.push_back(Cur.Operand);
					}
					if(!Result && Cur.Operand != NoNode) {
						Read.DependOn(Cur.Operand);
						Pending.push_back({ Cur.Operand });
						continue;
					}
				} else {
					Result = GetDirectOperatorPrec(Syntax, Cur.Node);
					Cur.State = Phase::Complete;
					continue;
				}
				// 控え又は末端から得た優先順位の同じ巡回でのアサーションへの反映
				[[fallthrough]];
			case Phase::Assertion:
				Result = Result && Result < 16 ? Result : 17; // 後置１６より強い原子式は１７
				for(size_t Idx = 0; Idx < Cur.Chain.size(); ++Idx) {
					const ParenReading<View> ChainRead(Syntax, Cur.Chain[Idx], NormalizationFacts::ParenFactKind::Prec);
					ChainRead.DependOn(Idx + 1 < Cur.Chain.size() ? Cur.Chain[Idx + 1] : Cur.Operand);
					Memo.insert_or_assign(Cur.Chain[Idx], Result);
				}
				Cur.State = Phase::Complete;
				continue;
			case Phase::Complete:
				Memo.insert_or_assign(Cur.Node, Result);
				Pending.pop_back();
				break;
			}
		}
		// 演算子の優先順位の返戻
		return Result;
	}

	/**
	 * 外すと宣言と読まれ得る括弧かの判定関数（整形仕様 6.4 の型と式の曖昧さ）
	 * 型名とも読める呼出の形 (`T(x)`) で，実引数も宣言子とも読める場合に式の文又は `for` の初期化の節の先頭（代入の左辺・添字の受手・カンマ式の左の被演算子を遡った位置を含む）の括弧を保つ
	 * リテラル・値の演算は宣言子にも仮引数にも為らず，配列の長さや既定値は宣言の中でも式である
	 * 式の文又は `for` の初期化の節から型の名前の単独の実引数を辿った呼出と，直接の初期化でも，其の形を包む実引数の括弧を保つ
	 * 共有する実引数と呼出のノード数 N，文頭の探索の総数 A，テキスト総長 L に対し期待値 O(N + A + L)
	 * @param Syntax 構文モデル
	 * @param Paren 括弧の最も外の層
	 * @param Inner 括弧の層を透過した中身
	 * @param ScanMemo 実引数の形と呼出の祖先の判定の控え
	 * @return 括弧を外すと宣言と読まれ得るなら `true`
	 * @throws std::bad_alloc 実引数の探索又は共有表のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列又は共有表の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsParsedAsDecl(
		const View &Syntax,
		const NodeId Paren,
		const NodeId Inner,
		ParenScanMemo &ScanMemo
	) {
		// 型の名前とも読める被呼出側の呼出の形の照合
		const auto IsTypeNameCall = [&Syntax, &ScanMemo](const NodeId Node) -> bool {
			// 既存の短絡の評価順を保った，被呼出側が型名とも読める形でない事の返戻
			if(
				const NodeId Callee = Syntax.GetFieldChild(Node, ChildRole::Function);
				!Syntax.Is(Node, Role::CallNode) || !Syntax.Is(Callee, Role::DeclaratorCallee)
			) return false;
			const NodeId Args = Syntax.GetFieldChild(Node, ChildRole::Args);
			if(
				const std::unordered_map<NodeId, bool>::const_iterator Found = ScanMemo.DeclArgs.find(Args);
				Found != ScanMemo.DeclArgs.end()
			) {
				ParenReading<View>::Note(Syntax, Args, NormalizationFacts::ParenFactKind::DeclArgs);
				// 共有済の実引数の宣言の可能性の返戻
				return Found->second;
			}
			const ParenReading<View> ArgsRead(Syntax, Args, NormalizationFacts::ParenFactKind::DeclArgs);
			// 実引数の宣言の可能性を子から共有する後行順の走査
			std::vector<std::pair<NodeId, bool>> Pending { { Args, false } };
			while(!Pending.empty()) {
				const std::pair<NodeId, bool> Cur = Pending.back();
				const NodeId Arg = Cur.first;
				const ParenReading<View> Read(Syntax, Arg, NormalizationFacts::ParenFactKind::DeclArgs);
				Pending.pop_back();
				if(!Cur.second && ScanMemo.DeclArgs.contains(Arg)) continue;
				const bool IsList = Syntax.Is(Arg, Role::DeclaratorContainer);
				const NodeId Child = Syntax.Is(Arg, Role::CallNode) ?
				Syntax.GetFieldChild(Arg, ChildRole::Args) :
				Syntax.Is(Arg, Role::DeclaratorFirstChild) ? Syntax.GetNamedChild(Arg, 0) : NoNode;
				if(Cur.second) {
					if(IsList) {
						for(const NodeId Item : Syntax.GetChildrenOf(Arg)) if(Syntax.IsNamed(Item)) {
							Read.DependOn(Item);
							if(!ScanMemo.DeclArgs.at(Item)) ScanMemo.DeclArgs.at(Arg) = false;
						}
					} else if(Child != NoNode) {
						Read.DependOn(Child);
						ScanMemo.DeclArgs.at(Arg) = ScanMemo.DeclArgs.at(Child);
					}
					continue;
				}
				// 宣言子・仮引数の位置へ置けない値
				const bool CanBeDeclArg = !Syntax.Is(Arg, Role::DeclaratorInvalid) && (
					!Syntax.Is(Arg, Role::DeclaratorBinary) ||
					Syntax.IsTokenRole(Syntax.GetFieldChild(Arg, ChildRole::Operator), Role::DeclaratorOperator)
				);
				ScanMemo.DeclArgs.emplace(Arg, CanBeDeclArg);
				if(!CanBeDeclArg) continue;
				if(IsList || Child != NoNode) {
					Pending.emplace_back(Arg, true);
					if(IsList) {
						for(const NodeId Item : Syntax.GetChildrenOf(Arg)) if(Syntax.IsNamed(Item)) Pending.emplace_back(Item, false);
					} else Pending.emplace_back(Child, false);
				}
			// 添字の長さ・既定値・型引数・未確定の構文は宣言の一部に為り得るので中身を値と判定しない
			}
			// 実引数の構文だけでは宣言を除外出来ない事の返戻
			return ScanMemo.DeclArgs.at(Args);
		};
		// 代入の左辺・添字の受手・カンマ式の左の被演算子として文の先頭を共有する式かの照合
		const auto IsHeadSharing = [&Syntax](const NodeId Node) -> bool {
			// 先頭の部分式を左端の子に置く式かの返戻
			return Syntax.Is(Node, Role::Assignment) || Syntax.Is(Node, Role::SubscriptExprNode) || Syntax.Is(Node, Role::CommaExpr);
		};
		// 式の文の全体か `for` の初期化の節の式（何れも宣言と読まれ得る位置）かの照合
		const auto IsStmtHead = [&Syntax](const NodeId Node) -> bool {
			const NodeId Host = Syntax.GetParentOf(Node);
			// 宣言を置ける文の先頭かの返戻
			return Syntax.Is(Host, Role::ExprStmt) || Syntax.Is(Host, Role::CountedLoop) && Syntax.HasField(Node, ChildRole::Initializer);
		};
		const NodeId Parent = Syntax.GetParentOf(Paren);
		// 括弧から先頭を共有する式を遡った，文の先頭の位置
		NodeId Lead = Paren;
		while(IsHeadSharing(Syntax.GetParentOf(Lead)) && Syntax.GetNamedChild(Syntax.GetParentOf(Lead), 0) == Lead) {
			Lead = Syntax.GetParentOf(Lead);
		}
		if(IsStmtHead(Lead)) {
			// 先頭を共有する式の左端を辿った先頭の部分式
			NodeId Head = Inner;
			while(IsHeadSharing(Head)) Head = Syntax.GetNamedChild(Head, 0);
			// 式の文又は `for` の初期化の節の先頭が型の名前の呼出かの返戻
			return IsTypeNameCall(Head);
		}
		// 実引数の並びでない括弧と，型の名前の呼出を包まない括弧の返戻
		if(!Syntax.Is(Parent, Role::ArgSeq) || !IsTypeNameCall(Inner)) return false;
		NodeId Call = Syntax.GetParentOf(Parent);
		// 直接の初期化の実引数の返戻
		if(Syntax.Is(Call, Role::InitDeclarator)) return true;
		// 同じ呼出の祖先は１度だけ判定し，辿った各呼出へ終端の結果を共有する
		std::vector<NodeId> Path;
		bool CanDeclare = false;
		while(true) {
			if(
				const std::unordered_map<NodeId, bool>::const_iterator Found = ScanMemo.DeclCalls.find(Call);
				Found != ScanMemo.DeclCalls.end()
			) {
				ParenReading<View>::Note(Syntax, Call, NormalizationFacts::ParenFactKind::DeclCalls);
				CanDeclare = Found->second;
				break;
			}
			const ParenReading<View> Read(Syntax, Call, NormalizationFacts::ParenFactKind::DeclCalls);
			Path.push_back(Call);
			if(!IsTypeNameCall(Call) || Syntax.GetNamedChildCount(Syntax.GetFieldChild(Call, ChildRole::Args)) != 1) break;
			if(IsStmtHead(Call)) {
				CanDeclare = true;
				break;
			}
			const NodeId Up = Syntax.GetParentOf(Call);
			if(!Syntax.Is(Up, Role::ArgSeq)) break;
			Call = Syntax.GetParentOf(Up);
			Read.DependOn(Call);
		}
		for(const NodeId Visited : Path) ScanMemo.DeclCalls.emplace(Visited, CanDeclare);
		// 同じ終端へ続く呼出の判定の返戻
		return CanDeclare;
	}

	/**
	 * 右端の子の取得関数
	 * 閉じのトークンで終わるノード（`a[b + c]` の添字は角括弧の中で閉じる）の最後の名前付の子は右端でない
	 * 最後の子を直接引く為 O(1)
	 * @param Syntax 構文モデル
	 * @param Node 対象のノード
	 * @return ノードの最後の子である名前付の子（無ければ `NoNode`）
	 */
	template<class View> NodeId SyntaxNormalizer::GetRightEdgeChild(const View &Syntax, const NodeId Node) {
		// 右端の子の取得
		const NodeId Last = Syntax.GetChild(Node, Syntax.GetChildCount(Node) - 1);
		// 最後の子が名前付なら其の子の返戻
		return Syntax.IsNamed(Last) ? Last : NoNode;
	}

	/**
	 * キーワードで指定する型への変換かの判定関数
	 * 型の記述が基本型・型修飾子・抽象ポインター宣言子だけなら，式・呼出と紛れない型変換として扱う
	 * 判定対象のノード数 N，祖先深度 H，テキスト総長 L に対し期待値 O(N H + N + L)
	 * @param Syntax 構文モデル
	 * @param Cast 型の変換のノード
	 * @return 基本型・型修飾子・抽象ポインター宣言子だけの型指定への変換なら `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsKeywordTypeCast(const View &Syntax, const NodeId Cast) {
		// 型の変換以外の返戻
		if(!Syntax.Is(Cast, Role::CastExpr)) return false;
		const NodeId Descriptor = Syntax.GetFieldChild(Cast, ChildRole::Type);
		// 型の記述が基本型・型修飾子・抽象ポインター宣言子だけかの返戻
		return Syntax.Is(Descriptor, Role::PrimitiveType) || Syntax.GetNamedChildCount(Descriptor) && !View::HasChildMatching(
			Syntax,
			Descriptor,
			[&Syntax](const NodeId Child) -> bool {
				// 基本型・型修飾子・抽象ポインター宣言子以外の名前付の子かの返戻
				return Syntax.IsNamed(Child) && !Syntax.Is(Child, Role::PrimitiveType) && !Syntax.Is(Child, Role::SizedTypeSpecifier) &&
				!Syntax.Is(Child, Role::TypeQualifier) && !(
					Syntax.Is(Child, Role::AbstractPtr) && !View::HasNodeMatching(
						Syntax,
						Child,
						[&Syntax](const NodeId Part) -> bool {
							// 関数・配列の宣言子かの返戻
							return Syntax.Is(Part, Role::AbstractFunction) || Syntax.Is(Part, Role::AbstractArray);
						}
					)
				);
			}
		);
	}

	/**
	 * 部分木に型引数と比較の読分に関わるトークンが在るかの判定関数
	 * 訪れたノード数 N と子の総数 C に対し期待値 O(N + C)，再照会は期待値 O(1)
	 * @param Syntax 構文モデル
	 * @param Root 調べる部分木
	 * @param Memo ノード毎の判定の控え
	 * @return 該当するトークンが在れば `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::HasAngleConflict(const View &Syntax, const NodeId Root, AngleFacts &Memo) const {
		// 型引数の競合の照会
		if(const AngleFacts::const_iterator Found = Memo.find(Root); Found != Memo.end()) {
			ParenReading<View>::Note(Syntax, Root, NormalizationFacts::ParenFactKind::Angles);
			// 共有済の部分木の判定の返戻
			return Found->second.HasConflict;
		}
		const ParenReading<View> RootRead(Syntax, Root, NormalizationFacts::ParenFactKind::Angles);
		// 子の判定を先に得る後行順の走査
		std::vector<std::pair<NodeId, bool>> Pending { { Root, false } };
		while(!Pending.empty()) {
			const std::pair<NodeId, bool> Top = Pending.back();
			const NodeId Node = Top.first;
			const ParenReading<View> Read(Syntax, Node, NormalizationFacts::ParenFactKind::Angles);
			Pending.pop_back();
			if(Memo.contains(Node)) continue;
			if(!Top.second) {
				Pending.emplace_back(Node, true);
				for(const NodeId Child : Syntax.GetChildrenOf(Node)) if(!Memo.contains(Child)) Pending.emplace_back(Child, false);
				continue;
			}
			NormalizationFacts::AngleFact Fact;
			Fact.HasConflict = Syntax.IsTokenRole(Node, Role::AngleConflictToken);
			Fact.HasClose = !Syntax.IsNamed(Node) && Syntax.IsTokenRole(Node, Role::AngleCloseCandidate);
			for(const NodeId Child : Syntax.GetChildrenOf(Node)) {
				Read.DependOn(Child);
				const NormalizationFacts::AngleFact &ChildFact = Memo.at(Child);
				Fact.HasConflict |= ChildFact.HasConflict;
				if(ChildFact.HasClose) {
					Fact.HasClose = true;
					Fact.LastCloseChild = Syntax.GetNode(Child).Idx;
				}
			}
			Memo.emplace(Node, Fact);
		}
		// 部分木の判定の返戻
		return Memo.at(Root).HasConflict;
	}

	/**
	 * 対の括弧を開くノードかの判定関数
	 * 固定の文法の部品又は規則の表に対し O(1)
	 * @param Syntax 構文モデル
	 * @param Node ノード
	 * @return 最初の子が開きの丸括弧・角括弧・波括弧のトークンなら `true`
	 */
	template<class View> bool SyntaxNormalizer::HasOpeningBracketPair(const View &Syntax, const NodeId Node) {
		// 対の括弧を開くノードかの判定
		const NodeId First = Syntax.GetChild(Node, 0);
		// 開きの括弧のトークンかの返戻
		return First != NoNode && !Syntax.IsNamed(First) && (
			Syntax.IsTokenRole(First, Role::OpeningParenToken) || Syntax.IsTokenRole(First, Role::OpeningBracketToken) ||
			Syntax.IsTokenRole(First, Role::OpeningBraceToken)
		);
	}

	/**
	 * 制御構文の見出で本体のブロックと紛れる式を持つかの判定関数
	 * Go の型名の複合リテラル，Rust の構造体の式，Swift の後置のクロージャは，括弧を外すと `{` が本体の開きと読まれる
	 * 実引数・配列・添字・文字列等の区切の中は紛れない
	 * 要素１つの括弧と Swift の前置の演算子の被演算子の括弧は，外れ得る為に透過して見る
	 * 判定対象のノード数 N，祖先深度 H，テキスト総長 L に対し期待値 O(N H + N + L)
	 * @param Syntax 構文モデル
	 * @param Node 判定する式
	 * @return 紛れる式を区切の括弧の外に持てば `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::HasBodyLikeExpr(const View &Syntax, const NodeId Node) {
		// 透過する Swift の前置の演算子の被演算子の括弧
		std::unordered_set<NodeId> PrefixArgs;
		// 言語毎の紛れる式の探索結果の返戻
		return View::HasStoppedTraversal(
			Syntax,
			Node,
			[&](const NodeId Target) -> WalkStep {
				// 紛れる式で止める事の返戻
				if(
					Syntax.Is(Target, Role::NamedCompositeBody) &&
					Syntax.Is(Syntax.GetFieldChild(Target, ChildRole::Type), Role::CompositeTypeName) || Syntax.Is(Target, Role::HeaderBodyLikeVal)
				) return WalkStep::Stop;
				if(Syntax.Is(Target, Role::OperatorCall)) if(const NodeId Args = GetPrefixCallArgs(Syntax, Target); Args != NoNode) {
					PrefixArgs.insert(Args);
				}
				const NodeId First = Syntax.GetChild(Target, 0);
				const bool IsTransparent = Syntax.Is(Target, Role::ValParens) ||
				Syntax.GetNamedChildCount(Target) == 1 && (Syntax.Is(Target, Role::TransparentTupleParen) || PrefixArgs.contains(Target));
				// 区切の括弧・引用符のトークンで始まるノード（透過する括弧を除く）の中へ降りない事の返戻
				return Target == Node || First == NoNode || Syntax.IsNamed(First) || IsTransparent ||
				!Syntax.IsEdgeCharRole(Syntax.GetFirstEdge(First), Role::BodyDelimiterLead) ? WalkStep::Descend : WalkStep::Skip;
			}
		);
	}

	/**
	 * 前置の演算子と被演算子の先頭の記号の融合判定関数
	 * 固定の文法の部品又は規則の表に対し O(1)
	 * @param Rules トークンの融合の規則
	 * @param Operator 前置の演算子の末尾の文字
	 * @param Operand 被演算子の先頭の文字
	 * @return 密着させると１トークンへ融合するなら `true`
	 */
	bool SyntaxNormalizer::HasPrefixOperatorFusion(
		const SyntaxRules &Rules,
		const unsigned char Operator,
		const unsigned char Operand
	) {
		// 融合するかの返戻（Rust，Ruby，Python は `--` / `++` のトークンを持たず，Rust は `&&` を参照の重なりへ分けて読む）
		const char Pair[] { static_cast<char>(Operator), static_cast<char>(Operand) };
		// 投影された融合の組に含まれるかの返戻
		return Rules.FusedPrefixPairs.contains(std::string_view(Pair, 2));
	}

	/**
	 * 括弧の規則と同じ寿命の要約の準備関数
	 * 最初の参照又は再使用するノード数 N に対し O(N)，準備済なら O(1)
	 * @param Syntax 構文モデル
	 * @throws std::bad_alloc 共有する表を確保出来ない場合
	 */
	template<class View> void SyntaxNormalizer::PrepareParenAncestors(const View &Syntax) const {
		// 祖先の共有表の準備
		#if defined(ShaveFormatRefFacts)
		ParenAncestors = ParenAncestorMemo();
		#endif
		if(ParenAncestors.Owner != &GetParenModel(Syntax) || !Syntax.EditNormalizationFacts().Parens) {
			ParenAncestors = ParenAncestorMemo();
			ParenAncestors.Owner = &GetParenModel(Syntax);
		}
		if(!Syntax.EditNormalizationFacts().Parens) Syntax.EditNormalizationFacts().Parens.emplace();
		// 終了
		return;
	}

	/**
	 * 外したラッパーの現在の中身の取得関数
	 * 接続の検査・経路短縮の総数 A に対し O(A)，同じ接続の経路は共有する
	 * @param Syntax 構文モデル
	 * @param Node 外した可能性の在るノード
	 * @return 現存する中身，又は対応を持たない場合の `NoNode`
	 * @throws std::bad_alloc 接続の作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
	 */
	template<class View> NodeId SyntaxNormalizer::GetParenReplacement(const View &Syntax, NodeId Node) const {
		// 置換先の経路の準備
		std::vector<NodeId> &Path = ParenAncestors.AliasPath;
		Path.clear();
		while(Node != NoNode && Syntax.IsRemovedNode(Node)) {
			// 対応の表に無い除去済ノードの返戻
			if(Node >= ParenAncestors.Replacements.size()) return NoNode;
			Path.push_back(Node);
			Node = ParenAncestors.Replacements[Node];
		}
		for(const NodeId Visited : Path) ParenAncestors.Replacements[Visited] = Node;
		// 現在の中身の返戻
		return Node;
	}

	/**
	 * 祖先の停止条件の判定関数
	 * 優先順位の共有照会と先頭の名前付の子迄の検査数 C に対し期待値 O(C + 1)
	 * @param Syntax 構文モデル
	 * @param Child 祖先の直下の子
	 * @param Parent 判定する祖先
	 * @param Kind 共有する停止条件
	 * @return 此の接続で探索を止める場合に `true`
	 * @throws std::bad_alloc 優先順位の表を確保出来ない場合
	 * @throws std::length_error 表の要素数上限を超える場合
	 * @throws std::out_of_range ノード又はテキストの位置が範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsParenAncestorBoundary(
		const View &Syntax,
		const NodeId Child,
		const NodeId Parent,
		const ParenAncestorKind Kind
	) const {
		// 根の外側で探索を止める場合の返戻
		if(Parent == NoNode) return true;
		switch(Kind) {
		case ParenAncestorKind::BareStatement:
			return Syntax.Is(Parent, Role::StmtSeq) || Syntax.GetParentOf(Parent) == NoNode || Syntax.Is(Parent, Role::KeywordBlock);
		case ParenAncestorKind::CasePattern:
			return !Syntax.Is(Parent, Role::CasePattern);
		case ParenAncestorKind::CountedLoop:
			return Syntax.Is(Parent, Role::CountedLoop) || Syntax.Is(Parent, Role::StmtHost) ||
			Syntax.Is(Parent, Role::MembershipExprBoundary) && !Syntax.Is(Parent, Role::GroupingParen);
		case ParenAncestorKind::DoBlockArgs:
			return IsDoEnclosure(Syntax, Parent, false) || IsIndexArg(Syntax, Child) ||
			Syntax.Is(Parent, Role::BareCallArgs) && !Syntax.Is(Syntax.GetChild(Syntax.GetParentOf(Parent), 0), Role::ValTakingJump);
		case ParenAncestorKind::DoBodyHeader:
			return IsDoEnclosure(Syntax, Parent, true) || IsIndexArg(Syntax, Child) ||
			Syntax.Is(Parent, Role::DoBodyHeader) && !Syntax.HasField(Child, ChildRole::Body);
		case ParenAncestorKind::Following:
			return Parent == Syntax.GetRoot() || Syntax.Is(Parent, Role::StmtHost) || Syntax.GetNextSibling(Child) != NoNode;
		case ParenAncestorKind::GroupingParen:
			return !Syntax.Is(Parent, Role::GroupingParen);
		case ParenAncestorKind::OppositeLeft:
		case ParenAncestorKind::OppositeRight:
			{
				if(Syntax.Is(Parent, Role::GroupingParen)) return true;
				if(const int Prec = GetOperatorPrec(Syntax, Parent, Syntax.EditNormalizationFacts().Parens->Prec); !Prec) return true;
				const bool IsLeft = Syntax.GetNamedChild(Parent, 0) == Child;
				// 右隣を持たない前置単項は右側の探索に含めない
				return Kind == ParenAncestorKind::OppositeLeft ? !IsLeft : IsLeft && Syntax.IsNamed(Syntax.GetChild(Parent, 0));
			}
		case ParenAncestorKind::PostfixReceiver:
			return !(Syntax.Is(Parent, Role::PostfixExprHost) || Syntax.Is(Parent, Role::NonNullAssertion)) ||
			Syntax.GetNamedChild(Parent, 0) != Child;
		case ParenAncestorKind::PostfixUnary:
			return !Syntax.Is(Parent, Role::PostfixUnaryExpr);
		case ParenAncestorKind::PtrType:
			return !Syntax.Is(Parent, Role::PtrType);
		case ParenAncestorKind::ReturnHost:
			return Syntax.Is(Parent, Role::ReturnValHost);
		case ParenAncestorKind::StatementLead:
			return Syntax.Is(Parent, Role::ArrowFunction) || Syntax.Is(Parent, Role::Export) || Syntax.Is(Parent, Role::Iteration) ||
			Syntax.Is(Parent, Role::UpdateExpr) && Syntax.Is(Syntax.GetParentOf(Parent), Role::ExprStmt) ||
			Syntax.GetChild(Parent, 0) != Child || Syntax.Is(Parent, Role::ExprStmt);
		case ParenAncestorKind::TypeRightBoundary:
		case ParenAncestorKind::TypeRightCallable:
			return Syntax.Is(Parent, Role::ConditionalType) || Syntax.GetChild(Parent, Syntax.GetChildCount(Parent) - 1) != Child ||
			Kind == ParenAncestorKind::TypeRightCallable && Syntax.Is(Parent, Role::CallableType);
		case ParenAncestorKind::Count:
			break;
		}
		// 番兵で探索を止める判定結果の返戻
		return true;
	}

	/**
	 * 現在の親子関係から祖先の停止位置を直接探す関数
	 * 呼出元は括弧の優先順位の照会を準備し，過去の停止位置・接続表を渡さない
	 * 停止位置迄の祖先数 H と優先順位の照会費用 P に対し O(H + P + 1)，祖先探索の追加メモリーは O(1)
	 * @param Syntax 現在の構文モデル
	 * @param Node 探索を始める子
	 * @param Kind 祖先の停止条件
	 * @return 停止した祖先と其の直下の子
	 * @throws std::bad_alloc 優先順位の照会のメモリーを確保出来ない場合
	 * @throws std::length_error 優先順位の照会の要素数上限を超える場合
	 * @throws std::out_of_range ノードの識別子が範囲外の場合
	 */
	template<class View> SyntaxNormalizer::ParenAncestorBoundary SyntaxNormalizer::FindParenAncestor(
		const View &Syntax,
		NodeId Node,
		const ParenAncestorKind Kind
	) const {
		while(1) {
			const NodeId Parent = Syntax.GetParentOf(Node);
			// １度読んだ親子と共通の停止条件だけに依る照会結果の返戻
			if(IsParenAncestorBoundary(Syntax, Node, Parent, Kind)) return { Node, Parent, true };
			Node = Parent;
		}
	}

	/**
	 * 同じ停止条件の祖先の要約の取得関数
	 * 外した括弧で停止して居た要約は，其の括弧の共有要約へ接続する
	 * 基準側は停止位置迄の祖先数 H と優先順位の照会費用 P に対し O(H + P + 1)
	 * 表の要素数 M，接続の検査・更新総数 U，照会数 Q に対し O(M + U + Q)，左結合の括弧の連鎖長 N では U = O(N)
	 * @param Syntax 構文モデル
	 * @param Node 探索を始める子
	 * @param Kind 共有する停止条件
	 * @return 停止した祖先と其の直下の子
	 * @throws std::bad_alloc 共有する表又は作業列を確保出来ない場合
	 * @throws std::length_error 表又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range ノード又はテキストの位置が範囲外の場合
	 */
	template<class View> SyntaxNormalizer::ParenAncestorBoundary SyntaxNormalizer::GetParenAncestorOf(
		const View &Syntax,
		const NodeId Node,
		const ParenAncestorKind Kind
	) const {
		// 括弧の祖先の照会状態の準備
		PrepareParenAncestors(Syntax);
		#if defined(ShaveFormatRefFacts)
		// 基準側は１照会の経路だけを直接読み，未使用の全ノード分の表を作らない
		return FindParenAncestor(Syntax, Node, Kind);
		#else
		if(const NodeId DirectParent = Syntax.GetParentOf(Node); IsParenAncestorBoundary(Syntax, Node, DirectParent, Kind)) {
			// 直上で停止する照会の場合の経路を持たない結果の返戻
			return { Node, DirectParent, true };
		}
		// 条件の表は必要な物だけノード数迄伸ばす
		if(ParenAncestors.Tables.empty()) ParenAncestors.Tables.resize(static_cast<size_t>(ParenAncestorKind::Count));
		std::vector<ParenAncestorBoundary> &Table = ParenAncestors.Tables[static_cast<size_t>(Kind)];
		if(Table.size() < Syntax.GetNodeCount()) Table.resize(Syntax.GetNodeCount());
		std::vector<NodeId> &Path = ParenAncestors.Path;
		Path.clear();
		std::vector<NodeId> &Replacements = ParenAncestors.Replacements;
		if(Replacements.size() < Syntax.GetNodeCount()) Replacements.resize(Syntax.GetNodeCount(), NoNode);
		// 登録前は接続の置換だけを持ち，逆引の表を確保しない
		const bool IsTracking = ParenAncestors.IsTracking;
		if(IsTracking && ParenAncestors.DependentHeads.size() < Syntax.GetNodeCount()) {
			ParenAncestors.DependentHeads.resize(Syntax.GetNodeCount());
		}
		// 停止条件が読む親と其の親から，表へ記録する経路の子へ下る辺の登録
		const auto AddDependent = [&](const NodeId Upper, const NodeId Lower) -> void {
			// 登録前と親の無い接続の終了
			if(!IsTracking || Upper == NoNode || Upper >= Replacements.size() || Lower == Upper) return;
			ParenAncestors.DependentEdges.emplace_back(Lower, ParenAncestors.DependentHeads[Upper]);
			ParenAncestors.DependentHeads[Upper] = static_cast<uint32_t>(ParenAncestors.DependentEdges.size());
			// 終了
			return;
		};
		// 停止条件の判定が読む接続の登録
		const auto AddBoundaryReads = [&](const NodeId Child, const NodeId Parent) -> void {
			AddDependent(Parent, Child);
			if(Parent != NoNode) AddDependent(Syntax.GetParentOf(Parent), Parent);
			// 終了
			return;
		};
		ParenAncestorBoundary Result;
		NodeId At = Node;
		while(At != NoNode) {
			NodeId Child = At;
			if(Table[At].IsKnown) {
				Result = Table[At];
				if(Result.Parent != NoNode && Syntax.IsRemovedNode(Result.Parent)) {
					Path.push_back(At);
					At = Result.Parent;
					continue;
				}
				Child = GetParenReplacement(Syntax, Result.Child);
				// 共有済の停止位置の接続は計算時に登録済の為，外したラッパーの中身へ置き換えた接続だけを登録する
				if(Child != NoNode && Child != Result.Child) {
					AddDependent(Child, Result.Child);
					if(Syntax.GetParentOf(Child) == Result.Parent) AddBoundaryReads(Child, Result.Parent);
				}
				if(
					Child != NoNode && Syntax.GetParentOf(Child) == Result.Parent && IsParenAncestorBoundary(Syntax, Child, Result.Parent, Kind)
				) {
					Result.Child = Child;
					break;
				}
			} else Child = GetParenReplacement(Syntax, At);
			Path.push_back(At);
			// 対応を持たない除去は，変更範囲の失効後に現在の候補から読む
			if(Child == NoNode) Child = Node;
			AddDependent(Child, At);
			const NodeId Parent = Syntax.GetParentOf(Child);
			AddBoundaryReads(Child, Parent);
			if(IsParenAncestorBoundary(Syntax, Child, Parent, Kind)) {
				Result = { Child, Parent, true };
				break;
			}
			At = Parent;
		}
		for(const NodeId Visited : Path) Table[Visited] = Result;
		// 共有した停止位置の返戻
		return Result;
		#endif
	}

	/**
	 * 括弧の書換の影響範囲の要約の更新関数
	 * アンラップでは外したラッパーの接続を保持し，其の他の書換では子の並びが変わる親の範囲だけ失効させる
	 * 登録の開始時だけ未登録の要約を全て捨て，以後は登録した依存だけを失効する
	 * 追加した計画の長さ P，生成する部分木のノード数 G，変更範囲のノード数 S と初回に捨てる要約数 F に対し O(P + G + S + F)，接続表の初回だけノード数 N に対し O(N)
	 * @param Syntax 書換の適用前の構文モデル
	 * @param Plan 此の収集で作った書換の計画
	 * @param FirstStep 此の収集が追加した先頭の書換の位置
	 * @throws std::bad_alloc 接続の表又は作業列を確保出来ない場合
	 * @throws std::length_error 表又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
	 */
	template<class View> void SyntaxNormalizer::UpdateParenAncestors(
		const View &Syntax,
		const RewritePlan &Plan,
		const size_t FirstStep
	) const {
		// 要約又は書換の無い場合の終了
		if(
			ParenAncestors.Owner != &GetParenModel(Syntax) || !Syntax.EditNormalizationFacts().Parens || ParenAncestors.Tables.empty() ||
			FirstStep >= Plan.Steps.size()
		) return;
		std::vector<NodeId> &Replacements = ParenAncestors.Replacements;
		if(Replacements.size() < Syntax.GetNodeCount()) Replacements.resize(Syntax.GetNodeCount(), NoNode);
		std::vector<NodeId> &Pending = ParenAncestors.Pending, &Invalidated = ParenAncestors.Invalidated;
		std::vector<const GeneratedNode *> &Generated = ParenAncestors.Generated;
		Pending.clear();
		Invalidated.clear();
		for(size_t Idx = FirstStep; Idx < Plan.Steps.size(); ++Idx) {
			const RewriteStep &Step = Plan.Steps[Idx];
			if(Step.Kind == RewriteKind::Unwrap) {
				const NodeId Content = Syntax.GetNamedChildCount(Step.Target) == 1 ?
				Syntax.GetNamedChild(Step.Target, 0) :
				Syntax.GetChildCount(Step.Target) == 3 ? Syntax.GetChild(Step.Target, 1) : NoNode; // 開括弧・中身・閉括弧の３部品
				Replacements[Step.Target] = Content;
				// 名前付の区分も保つ除去は，停止位置の接続だけを更新する
				if(Content != NoNode && Syntax.IsNamed(Step.Target) == Syntax.IsNamed(Content)) continue;
			}
			if(
				Step.Kind == RewriteKind::Retarget ||
				Step.Kind == RewriteKind::Move && !Step.GetExtra().DstFields && Step.Dst == Syntax.GetParentOf(Step.Target) &&
				Step.Idx == Syntax.GetNode(Step.Target).Idx
			) continue;
			// 子の配置又は役割の変わる親の範囲を収集する（子を加える・組み直す・纏めて除く操作は対象自身が其の親）
			const NodeId Parent = Syntax.GetParentOf(Step.Target);
			switch(Step.Kind) {
			case RewriteKind::Insert:
			case RewriteKind::RebuildChildren:
			case RewriteKind::RemoveSiblings:
				Pending.push_back(Step.Target);
				break;
			case RewriteKind::Reshape:
				Pending.push_back(Step.Target);
				// 名前付の区分が変わる組直とトークンの組直は，親の名前付の子の並び又は演算子を変える
				if(
					Parent != NoNode &&
					(!Syntax.IsNamed(Step.Target) || Syntax.IsNamed(Step.Target) != Syntax.GetDefFor(Step.GetInserted()).Def->IsNamed)
				) Pending.push_back(Parent);
				break;
			case RewriteKind::Move:
				if(Step.Dst != NoNode) Pending.push_back(Step.Dst);
				Pending.push_back(Parent == NoNode ? Step.Target : Parent);
				break;
			default:
				Pending.push_back(Parent == NoNode ? Step.Target : Parent);
				break;
			}
			// 生成する部分木へ移す既存のノードは元の親の子の並びも変える
			if(
				Step.Kind == RewriteKind::Insert || Step.Kind == RewriteKind::RebuildChildren || Step.Kind == RewriteKind::Reshape ||
				Step.Kind == RewriteKind::Wrap
			) {
				Generated.assign(1, &Step.GetInserted());
				while(!Generated.empty()) {
					const GeneratedNode &Part = *Generated.back();
					Generated.pop_back();
					if(Part.Existing != NoNode) if(const NodeId Owner = Syntax.GetParentOf(Part.Existing); Owner != NoNode) {
						Pending.push_back(Owner);
					}
					for(const GeneratedNode &Child : Part.Children) Generated.push_back(&Child);
				}
			}
		}
		// 接続の変更が無い場合の終了
		if(Pending.empty()) return;
		// 未登録の要約は最初の接続の変更で１度だけ捨て，以後は依存を登録する（外したラッパーの接続は其の後の要約も読む為に保つ）
		if(!ParenAncestors.IsTracking) {
			for(std::vector<ParenAncestorBoundary> &Table : ParenAncestors.Tables) Table.clear();
			ParenAncestors.IsTracking = true;
			// 登録前の要約を全て失効した後の終了
			return;
		}
		if(ParenAncestors.DependentHeads.size() < Syntax.GetNodeCount()) ParenAncestors.DependentHeads.resize(Syntax.GetNodeCount());
		if(ParenAncestors.IsInvalidated.size() < Syntax.GetNodeCount()) ParenAncestors.IsInvalidated.resize(Syntax.GetNodeCount());
		// 表の値は照会が辿った経路の接続と停止条件が読む親子だけに依存する為，照会が登録した辺だけを下る
		while(!Pending.empty()) {
			const NodeId Node = Pending.back();
			Pending.pop_back();
			if(ParenAncestors.IsInvalidated[Node]) continue;
			ParenAncestors.IsInvalidated[Node] = true;
			Invalidated.push_back(Node);
			for(std::vector<ParenAncestorBoundary> &Table : ParenAncestors.Tables) {
				if(Node >= Table.size() || !Table[Node].IsKnown) continue;
				Table[Node] = ParenAncestorBoundary();
			}
			for(uint32_t Edge = ParenAncestors.DependentHeads[Node]; Edge; Edge = ParenAncestors.DependentEdges[Edge - 1].second) {
				Pending.push_back(ParenAncestors.DependentEdges[Edge - 1].first);
			}
			ParenAncestors.DependentHeads[Node] = 0;
		}
		for(const NodeId Node : Invalidated) ParenAncestors.IsInvalidated[Node] = false;
		// 終了
		return;
	}

	/**
	 * 被演算子の逆側で先に結合する演算子の優先順位の取得関数
	 * 対象の演算子を含む部分式が逆側の被演算子に置かれる最初の祖先を，同じ括弧内で遡って探す
	 * 右隣を探す時は，右隣を持たない前置単項を透過する
	 * 共有表の要素数 M，接続の検査・更新総数 U，照会数 Q，テキスト総長 L に対し期待値 O(M + U + Q + L)
	 * @param Syntax 構文モデル
	 * @param OperatorParent 括弧の層を透過した演算子の祖先
	 * @param IsLeftOperand 被演算子が左か
	 * @return 逆側の演算子の優先順位（無ければ０）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> int SyntaxNormalizer::GetOppositePrecOf(
		const View &Syntax,
		const NodeId OperatorParent,
		const bool IsLeftOperand
	) const {
		// 演算子の反対側の祖先の取得
		const ParenAncestorBoundary Boundary =
		GetParenAncestorOf(Syntax, OperatorParent, IsLeftOperand ? ParenAncestorKind::OppositeLeft : ParenAncestorKind::OppositeRight);
		// 添字の中の式と区別した，受手に続く後置の式の優先順位の返戻
		if(Syntax.Is(Boundary.Parent, Role::PostfixExprHost) && Syntax.GetNamedChild(Boundary.Parent, 0) == Boundary.Child) return 16;
		// 括弧又は根で隔てれない最初の逆側の演算子の優先順位の返戻
		return Boundary.Parent == NoNode || Syntax.Is(Boundary.Parent, Role::GroupingParen) ?
		0 :
		GetOperatorPrec(Syntax, Boundary.Parent, Syntax.EditNormalizationFacts().Parens->Prec);
	}

	/**
	 * 右端の型の取得関数（整形仕様 6.4 の型と式の曖昧さ）
	 * 式の右端の子を辿り，型への変換又は最後の子が型のフィールドである式（初期化子の無い構築等）に達すれば其の型を返す
	 * 閉じのトークン等の名前の無い子で終わる式（括弧・呼出・添字等）で辿りを止める為，括弧毎の辿りは次の括弧迄に限られる
	 * 右端の子の列の長さ D に対し O(D)（各ノードは最も近い括弧を囲む１つの括弧の辿りにだけ現れる為，全ての括弧の総和はノード数 N 以内）
	 * @param Syntax 構文モデル
	 * @param Node 辿りを始める式
	 * @return 右端の型（無ければ `NoNode`）
	 */
	template<class View> NodeId SyntaxNormalizer::GetOpenTypeTail(const View &Syntax, const NodeId Node) {
		for(NodeId Edge = Node; Edge != NoNode && Syntax.GetChildCount(Edge); Edge = GetRightEdgeChild(Syntax, Edge)) {
			if(Syntax.Is(Edge, Role::TypeCastRight)) {
				// 型への変換の右端の型（名前の無い語で終わる変換は其の変換）の返戻
				return GetRightEdgeChild(Syntax, Edge) == NoNode ? Edge : GetRightEdgeChild(Syntax, Edge);
			}
			if(const NodeId Type = Syntax.GetFieldChild(Edge, ChildRole::Type); Type != NoNode && GetRightEdgeChild(Syntax, Edge) == Type) {
				// 最後の子が型の式の其の型の返戻
				return Type;
			}
		}
		// 右端が型でない事の返戻
		return NoNode;
	}

	/**
	 * 左辺式かの判定関数（整形仕様 6.4 の文法上の必須記法）
	 * 後置の連鎖の原子式に加え，メンバー参照・添字・呼出（省略可能な連鎖を含む），引数の有無に依らない構築，値の非空のアサーションと型引数の具体化を左辺式とする
	 * 後置の連鎖の判定の費用 A に対し O(A)
	 * @param Syntax 構文モデル
	 * @param Node 判定する式
	 * @return 左辺式なら `true`
	 */
	template<class View> bool SyntaxNormalizer::IsLeftHandSideExpr(const View &Syntax, const NodeId Node) {
		// 後置の連鎖の受手・構築・非空のアサーションと原子式の返戻
		return Syntax.Is(Node, Role::PostfixExprHost) || Syntax.Is(Node, Role::Construction) ||
		Syntax.Is(Node, Role::NonNullAssertion) || Syntax.Is(Node, Role::Instantiation) || IsPostfixAtom(Syntax, Node);
	}

	/**
	 * 後置の式の受手を包む括弧の保持判定関数
	 * 原子式の受手は括弧を外しても結合を保てる（`(a.b).c` → `a.b.c`）
	 * マクロ展開・後置ラムダ・構築式等の読みを変える場合は，原子式でも括弧を保つ
	 * 判定対象のノード数 N，祖先深度 H，テキスト総長 L に対し期待値 O(N H + N + L)
	 * @param Syntax 構文モデル
	 * @param Paren 受手を包む括弧
	 * @param Host 後置の式
	 * @return 括弧を保持する場合 `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::ShouldPreservePostfixReceiver(
		const View &Syntax,
		const NodeId Paren,
		const NodeId Host
	) const {
		// 括弧の層を透過した中身
		NodeId Inner = Paren;
		while(Syntax.Is(Inner, Role::GroupingParen) && Syntax.GetNamedChildCount(Inner) == 1) Inner = Syntax.GetNamedChild(Inner, 0);
		if(Syntax.Is(Paren, Role::ConstructionReceiverParen)) if(
			const NodeId Chain = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::PostfixReceiver).Child;
			Syntax.Is(Syntax.GetParentOf(Chain), Role::Construction)
		) {
			std::unordered_map<NodeId, bool> &Memo = Syntax.EditNormalizationFacts().Parens->Scan.ConstructionCalls;
			std::vector<NodeId> Pending;
			bool HasCall = false;
			for(NodeId Receiver = Inner; Receiver != NoNode; Receiver = Syntax.GetNamedChild(Receiver, 0)) {
				if(const std::unordered_map<NodeId, bool>::const_iterator Known = Memo.find(Receiver); Known != Memo.end()) {
					ParenReading<View>::Note(Syntax, Receiver, NormalizationFacts::ParenFactKind::ConstructionCalls);
					HasCall = Known->second;
					break;
				}
				const ParenReading<View> Read(Syntax, Receiver, NormalizationFacts::ParenFactKind::ConstructionCalls);
				Pending.push_back(Receiver);
				// 呼出・オプショナルチェーンを構築の被呼出側へ変えない括弧の保持の返戻
				if(
					Syntax.Is(Receiver, Role::CallExpr) && !Syntax.Is(Syntax.GetFieldChild(Receiver, ChildRole::Args), Role::InterpolatedLiteral) ||
					View::HasChildMatching(
						Syntax,
						Receiver,
						[&Syntax](const NodeId Child) -> bool {
							return !Syntax.IsNamed(Child) && Syntax.IsTokenRole(Child, Role::OptionalAccessToken);
						}
					) || Syntax.GetFirstNamedChildWithRole(Receiver, Role::OptionalChain) != NoNode
				) {
					HasCall = true;
					break;
				}
				if(!Syntax.Is(Receiver, Role::PostfixExprHost) && !Syntax.Is(Receiver, Role::NonNullAssertion)) break;
				Read.DependOn(Syntax.GetNamedChild(Receiver, 0));
			}
			for(const NodeId Visited : Pending) Memo.emplace(Visited, HasCall);
			// 構築の結合を保つ括弧の返戻
			if(HasCall) return true;
		}
		// 実引数の括弧を持たない後置ラムダを，受手の呼出の実引数へ取り込ませない
		if(Syntax.Is(Host, Role::PostfixCallHost) && Syntax.Is(Inner, Role::CallExpr)) {
			// 呼出結果と後置ラムダの結合を保つ括弧の保持の返戻
			if(
				const NodeId Suffix = Syntax.GetLastNamedChild(Host);
				Syntax.Is(Suffix, Role::CallSuffix) && Syntax.GetFirstNamedChildWithRole(Suffix, Role::ValArgs) == NoNode && (
					Syntax.GetFirstNamedChildWithRole(Suffix, Role::LambdaLiteral) != NoNode ||
					Syntax.GetFirstNamedChildWithRole(Suffix, Role::AnnotatedLambda) != NoNode
				)
			) return true;
		}
		// Rust の前置単項と左結合の `as` の型変換の受手に置ける事の返戻
		if(
			Syntax.Is(Host, Role::UnaryReceiverCast) && (Syntax.Is(Inner, Role::PrefixUnary) || Syntax.Is(Inner, Role::TrailingTypeCast))
		) return false;
		// 呼出の意味を変える名前・フィールドと，原子式でない受手の保持の返戻
		return Syntax.Is(Host, Role::PostfixCallHost) && Syntax.Is(Inner, Role::CalleeNeedsGrouping) || !IsPostfixAtom(Syntax, Inner);
	}

	/**
	 * TypeScript の型引数の閉じ `>` の直後に来る被演算子かの判定関数
	 * TypeScript の比較式を型引数付の式へ変える先頭字を判定する
	 * 内側が比較とシフトより強く結合し，括弧必須の式でもない時は，括弧を透過して内側の先頭を見る
	 * 判定対象のノード数 N，祖先深度 H，テキスト総長 L に対し期待値 O(N H + N + L)
	 * @param Syntax 構文モデル
	 * @param Operand 比較の右の被演算子
	 * @param Memo 優先順位の控え
	 * @return 整形後に `(`, `` ` ``, `+`, `-`, `[` で始まるなら `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::HasTypeArgOpener(
		const View &Syntax,
		NodeId Operand,
		std::unordered_map<NodeId, int> &Memo
	) const {
		// TypeScript の型引数の閉じ `>` の直後に来る被演算子かの判定
		while(Syntax.Is(Operand, Role::ValParens)) {
			const NodeId Inner = Syntax.GetNamedChild(Operand, 0);
			// 残る括弧で始まる事の返戻
			if(
				const int Prec = Inner == NoNode ? 0 : GetOperatorPrec(Syntax, Inner, Memo);
				Syntax.GetNamedChildCount(Operand) != 1 || Prec && Prec < 12 || Syntax.Is(Inner, Role::ParenInnerNoUnwrap) // 弱い式の括弧を保持する優先順位の境界
			) return true;
			Operand = Inner;
		}
		// 型引数として開き得る先頭の字かの返戻
		return Operand != NoNode && Syntax.IsEdgeCharRole(Syntax.GetFirstEdge(Operand), Role::TypeArgOpeningLead);
	}

	/**
	 * 型を包む括弧の中身の取得関数
	 * Swift の要素は名タグの無い型１つ（`(x: Int)` は名タグ付の要素，`(repeat each T)` は型の並びの展開を要素に持つ組）
	 * 固定個数の子を直接引く為 O(1)
	 * @param Syntax 構文モデル
	 * @param Node 括弧の型のノード（Go, Kotlin, TypeScript の `parenthesized_type`, Rust, Swift の要素１つの `tuple_type`）
	 * @return 型１つを包む括弧なら其の型，其れ以外は `NoNode`
	 */
	template<class View> NodeId SyntaxNormalizer::GetTypeParenContent(const View &Syntax, const NodeId Node) {
		// 開閉の括弧と中身の３つの子で成らない型の返戻
		if(
			Syntax.GetChildCount(Node) != 3 || !Syntax.IsTokenRole(Syntax.GetChild(Node, 0), Role::OpeningParenToken) || // 開括弧・中身・閉括弧の３部品
			!Syntax.IsTokenRole(Syntax.GetChild(Node, 2), Role::ClosingParenToken)
		) return NoNode;
		NodeId Inner = Syntax.GetChild(Node, 1);
		if(Syntax.Is(Node, Role::WrappedTypeItem)) {
			// 名タグ付・展開の要素の返戻
			if(!Syntax.Is(Inner, Role::TupleTypeItem) || Syntax.GetChildCount(Inner) != 1) return NoNode;
			Inner = Syntax.GetChild(Inner, 0);
			// 型の並びの展開の返戻
			if(Syntax.Is(Inner, Role::TypePackExpansion)) return NoNode;
		}
		// 名前付の中身の返戻
		return Syntax.IsNamed(Inner) ? Inner : NoNode;
	}

	/**
	 * 実引数の先頭の読みを保つ括弧が必要かの判定関数
	 * @param Syntax 現在の構文
	 * @param Node 実引数に置く式
	 * @param HasDelimiter 実引数の開き又はカンマが直前に在るか
	 * @return 語の否定又は演算子と紛れるトークンで始まるなら `true`
	 * @throws std::bad_alloc 左端の探索に用いるメモリーを確保出来ない場合
	 * @throws std::length_error 左端の探索列が要素数上限を超える場合
	 * @throws std::out_of_range ノードの参照が範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::ShouldWrapArg(const View &Syntax, const NodeId Node, const bool HasDelimiter) {
		const NodeId Lead = Syntax.GetFirstEdge(Node).Leaf;
		// 区切だけでは置けない語の否定と，区切が必要なトークンの判定の返戻
		return Lead != NoNode &&
		(Syntax.IsWord(Lead, Word::Negation) || !HasDelimiter && Syntax.GetNode(Lead).Facts.Has(ConstraintKind::NeedsArgParens));
	}

	/**
	 * 括弧無の実引数を持つ式の形の取得関数
	 * 代入の右辺・後置の受手・語でない否定の被演算子を辿り，括弧の中へは降りない
	 * 辿るノード数 N と各ノードの子の数 C に対し O(N + C)
	 * @param Syntax 構文モデル
	 * @param Node 調べる式
	 * @return `BareForm` の何れか１つ
	 * @throws std::out_of_range ノード又はフィールドが範囲外の場合
	 */
	template<class View> uint8_t SyntaxNormalizer::GetBareForm(const View &Syntax, NodeId Node) {
		// 代入の右辺への下降
		bool IsAssigned = false, IsNegated = false;
		while(Syntax.Is(Node, Role::AssignmentOperation) || Syntax.Is(Node, Role::CompoundAssignment)) {
			const NodeId Right = Syntax.GetFieldChild(Node, ChildRole::Right);
			// 並びの代入の返戻
			if(
				Syntax.Is(Syntax.GetFieldChild(Node, ChildRole::Left), Role::LeftAssignmentList) || Syntax.Is(Right, Role::ElementSeq) ||
				Syntax.Is(Right, Role::SeqExpansion)
			) return BareForm::Stmt;
			Node = Right;
			IsAssigned = true;
		}
		if(IsAssigned && Syntax.Is(Node, Role::RescueExpr)) Node = Syntax.GetNamedChild(Node, 0);
		// 文の形の返戻
		if(
			Syntax.Is(Node, Role::ParenInnerNoUnwrap) && !Syntax.Is(Node, Role::AttachedArrowLambda) && !Syntax.Is(Node, Role::ValJump)
		) return BareForm::Stmt;
		while(Syntax.Is(Node, Role::UnaryVal) && Syntax.IsTokenRole(Syntax.GetChild(Node, 0), Role::ExclamationToken)) {
			Node = Syntax.GetNamedChild(Node, 0);
			IsNegated = true;
		}
		while(Node != NoNode) {
			// 括弧無の実引数を持つ呼出・脱出の形の返戻
			if(
				const NodeId Args = Syntax.Is(Node, Role::ReceiverCall) || Syntax.Is(Node, Role::ValJump) ?
				Syntax.GetFirstNamedChildWithRole(Node, Role::BareCallArgs) :
				NoNode;
				Args != NoNode && !Syntax.IsTokenRole(Syntax.GetChild(Args, 0), Role::OpeningParenToken)
			) return IsAssigned ? BareForm::Assigned : IsNegated ? BareForm::Negated : BareForm::Command;
			Node = Syntax.Is(Node, Role::ReceiverCall) ? Syntax.GetFieldChild(Node, ChildRole::Object) : NoNode;
		}
		// 実引数にも置ける事の返戻
		return BareForm::None;
	}

	/**
	 * 式の位置へ直接置ける形の集合の取得関数
	 * 代入の右辺と否定の被演算子は，其の式自身の位置が受け入れる形に従う
	 * 辿る祖先の数 H に対し O(H)
	 * @param Syntax 構文モデル
	 * @param Node 位置を占めるノード
	 * @return `BareForm` の和
	 * @throws std::bad_alloc 祖先の要約を確保出来ない場合
	 * @throws std::length_error 祖先の要約の要素数上限を超える場合
	 * @throws std::out_of_range ノード又はフィールドが範囲外の場合
	 */
	template<class View> uint8_t SyntaxNormalizer::GetBareSlot(const View &Syntax, const NodeId Node) const {
		// 位置を決める構文への上昇
		uint8_t Result = BareForm::None, Needed = BareForm::None;
		for(NodeId Id = Node;;) {
			// 此の位置が受け入れる形と，其の条件として外側の位置が受け入れる形の照合
			uint8_t Slot = BareForm::None, OuterNeeded = BareForm::None;
			NodeId Parent = Syntax.GetParentOf(Id);
			if(Parent == NoNode || Syntax.Is(Parent, Role::DelimitedStmtSeq) || Syntax.GetParentOf(Parent) == NoNode) {
				Slot = BareForm::Command | BareForm::Negated | BareForm::Assigned | BareForm::Stmt;
			} else if(Syntax.IsWord(Syntax.GetFieldChild(Parent, ChildRole::Operator), Word::LogicalWord)) {
				// 語の論理演算は，条件を直接置けない反復の見出（`for` の値）の中では呼出を置けない
				const NodeId Header = GetParenAncestorOf(Syntax, Id, ParenAncestorKind::DoBodyHeader).Parent;
				if(!Syntax.Is(Header, Role::DoBodyHeader) || Syntax.Is(Header, Role::CommandCondHost)) {
					Slot = BareForm::Command | BareForm::Negated;
				}
			} else if(Syntax.Is(Parent, Role::CommandCondHost)) {
				// 修飾子を伴う文と，条件・対象・親
				Slot = BareForm::Command | BareForm::Negated |
				(Syntax.HasField(Id, ChildRole::Body) ? BareForm::Assigned | BareForm::Stmt : BareForm::None);
			} else if(Syntax.Is(Parent, Role::RescueExpr)) {
				const bool IsBody = Syntax.GetNamedChild(Parent, 0) == Id;
				if(
					const NodeId Owner = Syntax.GetParentOf(Parent);
					Syntax.Is(Owner, Role::AssignmentOperation) || Syntax.Is(Owner, Role::CompoundAssignment)
				) {
					// 代入の右辺の救済式
					if(IsBody) Slot = BareForm::Command;
					OuterNeeded = BareForm::Assigned;
					Parent = Owner;
				} else Slot = BareForm::Command | BareForm::Negated | (IsBody ? BareForm::None : BareForm::Assigned);
			} else if(Syntax.Is(Parent, Role::AssignmentOperation) || Syntax.Is(Parent, Role::CompoundAssignment)) {
				if(Syntax.GetFieldChild(Parent, ChildRole::Right) == Id) {
					Slot = BareForm::Command |
					(Syntax.Is(Syntax.GetFieldChild(Parent, ChildRole::Left), Role::LeftAssignmentList) ? BareForm::None : BareForm::Assigned);
				}
				OuterNeeded = BareForm::Assigned;
			} else if(Syntax.Is(Parent, Role::UnaryVal)) {
				const NodeId Operator = Syntax.GetChild(Parent, 0);
				if(Syntax.IsWord(Operator, Word::Negation)) Slot = BareForm::Command | BareForm::Negated;
				else if(Syntax.IsTokenRole(Operator, Role::ExclamationToken)) Slot = BareForm::Command;
				OuterNeeded = BareForm::Negated;
			} else {
				// 単独の実引数・添字と，固定パターンの式
				const uint32_t Count = Syntax.GetChildCount(Parent);
				if(
					Syntax.Is(Parent, Role::BareCallArgs) && (Count == 1 || Count == 3 && Syntax.GetChild(Parent, 1) == Id) || // 実引数と其の開閉の括弧
					(Syntax.Is(Parent, Role::ElementRef) || Syntax.Is(Parent, Role::EvaluationEntry)) && Count == 4 && // 受手又は `^`・開括弧・式・閉括弧
					Syntax.GetChild(Parent, 2) == Id
				) Slot = BareForm::Command;
			}
			if(Id == Node) Result = Slot;
			// 内側の形を受け入れない位置の返戻
			else if(!(Slot & Needed)) return BareForm::None;
			// 外側の位置に依らずに決まる形の返戻
			if(!Slot || !OuterNeeded) return Result;
			Needed = OuterNeeded;
			Id = Parent;
		}
	}

	/**
	 * グループとして実引数へ置く制御値の判定関数
	 * 制御文の見出と値を取る語の修飾子を，返戻の実引数へ読み替えない
	 * フィールドを調べる子の数 C に対し O(C)
	 * @param Syntax 構文モデル
	 * @param Node 実引数に置く値の構造
	 * @return グループの括弧と語の後の空白を要するなら `true`
	 * @throws std::out_of_range ノード又はフィールドが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsControlValArg(const View &Syntax, const NodeId Node) {
		// 後置の救済式である場合の返戻
		if(Syntax.Is(Node, Role::RescueExpr)) return true;
		// 制御値でない構造での返戻
		if(!Syntax.Is(Node, Role::KeywordBlock) && !Syntax.Is(Node, Role::ParenInnerNoUnwrap)) return false;
		// 条件を持つ制御値かの返戻
		return Syntax.GetFieldChild(Node, ChildRole::Cond) != NoNode;
	}

	/**
	 * 括弧無の実引数の先頭へ出すと読みが変わる式かの判定関数
	 * 呼出・値を取る語の括弧無の実引数の先頭，`rescue` の例外の先頭と，`defined?`，`not` の被演算子の先頭に在る括弧を調べる
	 * 左端の連なりの長さ D に対し O(D)
	 * @param Syntax 構文モデル
	 * @param Paren 括弧のノード
	 * @param Inner 括弧の層を透過した中身
	 * @return ブロック・修飾子・二項の演算の右側に読まれる式なら `true`
	 * @throws std::bad_alloc 左端の探索に用いるメモリーを確保出来ない場合
	 * @throws std::length_error 左端の探索列が要素数上限を超える場合
	 * @throws std::out_of_range ノード又はフィールドが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::HasBareLeadConflict(const View &Syntax, const NodeId Paren, const NodeId Inner) {
		// 括弧を左端に持つ最も外の式への上昇
		NodeId Top = Paren, Host = Syntax.GetParentOf(Top);
		while(Host != NoNode && !Syntax.Is(Host, Role::BareCallArgs) && Syntax.GetChild(Host, 0) == Top) {
			Top = Host;
			Host = Syntax.GetParentOf(Top);
		}
		const bool IsArg = Syntax.Is(Host, Role::BareCallArgs) && Syntax.GetChild(Host, 0) == Top;
		const bool IsException = Syntax.Is(Host, Role::RescueSection) && Syntax.GetChild(Host, 1) == Top;
		// 語の直後の先頭でない事の返戻
		if(
			!IsArg && !IsException && !(Syntax.Is(Host, Role::UnaryVal) && Syntax.Is(Syntax.GetChild(Host, 0), Role::LowPrecUnaryKeyword))
		) return false;
		const NodeId Lead = Syntax.GetFirstEdge(Inner).Leaf;
		const bool IsJumpVal = IsException || IsArg && Syntax.Is(Syntax.GetChild(Syntax.GetParentOf(Host), 0), Role::ValTakingJump);
		// 修飾子・範囲の演算子・空白で始まる正規表現と，値を取る語の後の符号，其の他の後のブロックの開きと読まれる先頭の返戻
		return IsControlValArg(Syntax, Syntax.GetParentOf(Lead)) || Syntax.IsTokenRole(Lead, Role::RangeOperator) ||
		Syntax.GetNode(Lead).Facts.Has(ConstraintKind::NeedsArgParens) || (
			IsJumpVal ?
			Syntax.GetLexemeOf(Lead).starts_with(Syntax.GetRules().Operators.Plus) :
			Syntax.IsTokenRole(Lead, Role::OpeningBraceToken)
		);
	}

	/**
	 * 中の `do` が外へ届かない囲みかの判定関数
	 * 括弧・定義・補間を囲みとし，括弧無の実引数に対してはブロック・ラムダ・`begin` の中も外へ届かない
	 * O(1)
	 * @param Syntax 構文モデル
	 * @param Node 調べるノード
	 * @param IsHeader 括弧無の実引数でなく，反復の見出に対する囲みを調べる場合は `true`
	 * @return 囲みなら `true`
	 * @throws std::out_of_range ノードが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsDoEnclosure(const View &Syntax, const NodeId Node, const bool IsHeader) {
		// 囲みかの返戻
		return HasOpeningBracketPair(Syntax, Node) || Syntax.Is(Node, Role::Interpolation) || Syntax.Is(Node, Role::IsolatedScope) ||
		!IsHeader && (Syntax.Is(Node, Role::LocalScope) || Syntax.Is(Node, Role::ExplicitKeywordBody));
	}

	/**
	 * 添字の括弧の中の子かの判定関数
	 * O(1)
	 * @param Syntax 構文モデル
	 * @param Node 調べるノード
	 * @return 添字の参照の受手以外の子なら `true`
	 * @throws std::out_of_range ノードが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsIndexArg(const View &Syntax, const NodeId Node) {
		const NodeId Parent = Syntax.GetParentOf(Node);
		// 受手以外の子かの返戻
		return Syntax.Is(Parent, Role::ElementRef) && Syntax.GetChild(Parent, 0) != Node;
	}

	/**
	 * 括弧を外すと `do` の帰属が変わる式かの判定関数
	 * 括弧無の実引数の中の `do` は外側の呼出のブロックに，反復の見出の中の `do` は本体の開きに読まれる
	 * 中身のノード数 N と祖先の要約の照会費用 A に対し O(A + N)
	 * @param Syntax 構文モデル
	 * @param Paren 括弧のノード
	 * @param Inner 括弧の層を透過した中身
	 * @return 囲みの外に `do` のブロックを持つ式を，其の `do` を先に取る構文が含むなら `true`
	 * @throws std::bad_alloc 走査の作業列を確保出来ない場合
	 * @throws std::length_error 走査の作業列が要素数上限を超える場合
	 * @throws std::out_of_range ノード又はフィールドが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::HasDoBlockConflict(
		const View &Syntax,
		const NodeId Paren,
		const NodeId Inner
	) const {
		// 中の `do` を本体の開きに読む反復の見出の有無
		const bool IsHeader = Syntax.Is(GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::DoBodyHeader).Parent, Role::DoBodyHeader);
		if(IsHeader) {
			// 見出の末尾の定義は，後の本体の `do` を自身の中の語として読む
			for(NodeId Tail = Inner; Tail != NoNode; Tail = Syntax.GetChildCount(Tail) ? Syntax.GetChildrenOf(Tail).back() : NoNode) {
				// 定義で終わる見出の返戻
				if(Syntax.Is(Tail, Role::IsolatedScope)) return true;
			}
		} else {
			const NodeId Args = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::DoBlockArgs).Parent;
			// `do` を先に取る構文の無い事の返戻
			if(!Syntax.Is(Args, Role::BareCallArgs) || HasOpeningBracketPair(Syntax, Args)) return false;
		}
		// 中身の囲みの外に在る `do` のブロックの有無の返戻
		return View::HasStoppedTraversal(
			Syntax,
			Inner,
			[&Syntax, Inner, IsHeader](const NodeId Node) -> WalkStep {
				// 呼出のブロックの発見と，囲みの中へ降りない事の返戻
				if(Syntax.Is(Node, Role::InvocationBody) && !HasOpeningBracketPair(Syntax, Node)) return WalkStep::Stop;
				return IsDoEnclosure(Syntax, Node, IsHeader) || Node != Inner && IsIndexArg(Syntax, Node) ? WalkStep::Skip : WalkStep::Descend;
			}
		);
	}

	/**
	 * 単項の語と区切る括弧かの判定関数
	 * `defined?`，`not` の直後の括弧は式１つだけを取り，文又は文の並びを包む括弧は被演算子の値として離す
	 * 括弧の層の数 L と中身の形の照会費用 Q に対し O(L + Q)
	 * @param Syntax 構文モデル
	 * @param Paren 最も外の括弧
	 * @return 単項の語の直後に空白を要するなら `true`
	 * @throws std::out_of_range ノード又はフィールドが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::NeedsGroupSpace(const View &Syntax, const NodeId Paren) {
		// 単項の語の被演算子の照合
		const NodeId Owner = Syntax.GetParentOf(Paren), Operator = Syntax.GetChild(Owner, 0);
		// 単項の語の被演算子でない事の返戻
		if(!Syntax.Is(Owner, Role::UnaryVal) || !Syntax.Is(Operator, Role::LowPrecUnaryKeyword)) return false;
		NodeId Inner = Paren;
		while(Syntax.Is(Inner, Role::GroupingParen) && Syntax.GetNamedChildCount(Inner) == 1) Inner = Syntax.GetNamedChild(Inner, 0);
		// 空の括弧・文の並び・文の返戻
		return Syntax.Is(Inner, Role::GroupingParen) ?
		Syntax.GetNamedChildCount(Inner) || !Syntax.IsWord(Operator, Word::Negation) :
		GetBareForm(Syntax, Inner) & (BareForm::Assigned | BareForm::Stmt);
	}

	/**
	 * 制御式の括弧を値に取る語の取得関数
	 * 裸の実引数の制御式と修飾子形は，括弧と語との空白を共に保ち，語自身の修飾子に読み替えない
	 * 値の左端の深度 D とフィールドの照会量 C に対し O(D + C)
	 * @param Syntax 構文モデル
	 * @param Paren 括弧のノード
	 * @param Inner 括弧の層を透過した中身
	 * @return 値を取る語のノード（対象の文脈でなければ無）
	 * @throws std::out_of_range 照会するノードが表に無い場合
	 */
	template<class View> NodeId SyntaxNormalizer::GetControlValParenOwner(
		const View &Syntax,
		const NodeId Paren,
		const NodeId Inner
	) {
		// 制御値の所有者と実引数の取得
		const NodeId Args = Syntax.GetParentOf(Paren), Owner = Syntax.GetParentOf(Args);
		// 値を取る語の裸の実引数でない場合の返戻
		if(
			!Syntax.Is(Args, Role::BareCallArgs) || !Syntax.Is(Owner, Role::ValJump) ||
			Syntax.IsTokenRole(Syntax.GetChild(Args, 0), Role::OpeningParenToken)
		) return NoNode;
		NodeId Head = Inner;
		while(!IsControlValArg(Syntax, Head)) {
			const NodeId Child = Syntax.GetChild(Head, 0);
			// 制御値を含まない左端の場合の返戻
			if(!Syntax.IsNamed(Child)) return NoNode;
			Head = Child;
		}
		// 制御値から始まる式の全体を包む括弧の所有者の返戻
		return Owner;
	}

	/**
	 * 式の括弧を保つ必要が在るかの判定関数（整形仕様 6.2）
	 * 親の構文が要する括弧・結合を変える括弧・読みを変える括弧を保ち，其の他の括弧を外す
	 * 判定対象のノード数 N，祖先深度 H，テキスト総長 L に対し期待値 O(N H + N + L)
	 * @param Syntax 構文モデル
	 * @param Paren 括弧のノード
	 * @param Inner 括弧の層を透過した中身
	 * @param ControlOwner グループの値を取る語の所有者（無ければ `NoNode`）
	 * @param Memo 優先順位の控え
	 * @param AngleMemo 山括弧に関わるトークンの有無の控え
	 * @param ScanMemo 端と連鎖の判定の控え
	 * @return 括弧を保つなら `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::ShouldPreserveExprParen(
		const View &Syntax,
		const NodeId Paren,
		const NodeId Inner,
		const NodeId ControlOwner,
		std::unordered_map<NodeId, int> &Memo,
		AngleFacts &AngleMemo,
		ParenScanMemo &ScanMemo
	) const {
		// 本体と紛れる構文の保持判定だけが読む制御見出の所属
		// 初回の祖先数 H に対し期待値 O(H + 1)，同じ祖先の再照会は期待値 O(1)
		// @return 最内の制御構文と本体の境界から確定した見出の所属
		// @throws std::bad_alloc 祖先の列又は共有表を確保出来ない場合
		// @throws std::length_error 祖先の列又は共有表の要素数上限を超える場合
		// @throws std::out_of_range 祖先のノードが表に無い場合
		const auto IsInBraceHeader = [&Syntax, Paren] -> bool {
			// 波括弧を持つ見出の探索
			if(
				GetParenModel(Syntax).HasRoleIdx && GetParenModel(Syntax).IndexedRoles.test(static_cast<size_t>(Role::BodyAmbiguousControl))
			// 見出の曖昧性を持たない構文の返戻
			) if(Syntax.GetNodesWith(Role::BodyAmbiguousControl).empty()) return false;
			std::unordered_map<NodeId, bool> &BraceHeaders = Syntax.EditNormalizationFacts().Parens->BraceHeaders;
			std::vector<NodeId> Path;
			NodeId Up = Syntax.GetParentOf(Paren);
			while(Up != NoNode && !BraceHeaders.contains(Up)) {
				const ParenReading<View> Read(Syntax, Up, NormalizationFacts::ParenFactKind::BraceHeaders);
				Path.push_back(Up);
				if(Syntax.Is(Up, Role::BodyAmbiguousControl) || Syntax.Is(Up, Role::ScopeBody)) break;
				Up = Syntax.GetParentOf(Up);
				Read.DependOn(Up);
			}
			const std::unordered_map<NodeId, bool>::const_iterator Known = BraceHeaders.find(Up);
			bool IsHeader = Known != BraceHeaders.end() && Known->second;
			for(std::vector<NodeId>::const_reverse_iterator It = Path.rbegin(); It != Path.rend(); ++It) {
				const ParenReading<View> Read(Syntax, *It, NormalizationFacts::ParenFactKind::BraceHeaders);
				if(Syntax.Is(*It, Role::BodyAmbiguousControl)) IsHeader = true;
				else if(Syntax.Is(*It, Role::ScopeBody)) IsHeader = false;
				BraceHeaders.emplace(*It, IsHeader);
			}
			// 共通祖先と共有する所属の返戻
			return IsHeader;
		};
		// 式の括弧を保つ必要が在るかの判定
		const NodeId Parent = Syntax.GetParentOf(Paren), Prev = Syntax.GetPrevSibling(Paren), Next = Syntax.GetNextSibling(Paren);
		// 直接の真偽値リテラルと括弧内の値とで異なる制御フローの解析の保持
		if(IsDirectlyAnalyzedBoolLiteral(Syntax, Inner)) {
			const NodeId Operator = Syntax.GetFieldChild(Parent, ChildRole::Operator);
			// 文・三項の条件と論理演算の被演算子で，解析対象のリテラルへ変えない括弧の保持の返戻
			if(
				Syntax.Is(Parent, Role::TruthCondHost) && Syntax.GetFieldChild(Parent, ChildRole::Cond) == Paren ||
				Syntax.Is(Parent, Role::TernaryExpr) && Syntax.GetFieldChild(Parent, ChildRole::Cond) == Paren ||
				Syntax.Is(Parent, Role::BinaryExpr) && Syntax.IsTokenRole(Operator, Role::LazyLogicalOperator)
			) return true;
		}
		// 値を取る語の制御式，返戻に置く代入と，裸の実引数の先頭の読みを保つ括弧の保持の返戻
		if(
			ControlOwner != NoNode || (Syntax.Is(Inner, Role::AssignmentOperation) || Syntax.Is(Inner, Role::CompoundAssignment)) &&
			Syntax.Is(Parent, Role::ArgSeq) && Syntax.Is(Syntax.GetParentOf(Parent), Role::ReturnKeyword) ||
			Syntax.Is(Parent, Role::BareCallArgs) && ShouldWrapArg(
				Syntax,
				Inner,
				Syntax.IsTokenRole(Syntax.GetChild(Parent, 0), Role::OpeningParenToken) || Syntax.GetNamedChild(Parent, 0) != Paren
			)
		) return true;
		if(Syntax.Is(Inner, Role::NamedVal)) {
			// 代入式のラッパーが必須である位置かの返戻
			return !Syntax.Is(Parent, Role::UnparenthesizedBindingValSlot) &&
			!(Syntax.Is(Parent, Role::OptionalCondParen) && Syntax.HasField(Paren, ChildRole::Cond));
		}
		// 外側の属性は其れに続く式の最も左の前置・後置の式の単位に付く為，括弧から最も左の子の連なりを上り，属性の直後に在るかを探す
		for(NodeId Lead = Paren; Lead != NoNode;) {
			if(Syntax.Is(Syntax.GetPrevSibling(Lead), Role::OuterExpansionAttribute)) {
				// 括弧を外すと属性の付く式が中置の演算の左の被演算子へ移るか，前置の範囲に属性が付く括弧の保持の返戻
				if(Syntax.Is(Inner, Role::InfixOperator) || Syntax.Is(Inner, Role::RangeExpr)) return true;
				break;
			}
			const NodeId Up = Syntax.GetParentOf(Lead);
			if(Up == NoNode || Syntax.GetChild(Up, 0) != Lead) break;
			Lead = Up;
		}
		// 最後のトークンの葉の控付の探索
		const auto LastLeafOf = [&Syntax, &ScanMemo](NodeId Node) -> NodeId {
			// 末尾の葉への経路の収集
			std::vector<NodeId> Path;
			while(Node < Syntax.GetNodeCount() && !ScanMemo.LastLeaf.contains(Node)) {
				const ParenReading<View> Read(Syntax, Node, NormalizationFacts::ParenFactKind::LastLeaf);
				Path.push_back(Node);
				const std::span<const NodeId> Children = Syntax.GetChildrenOf(Node);
				if(Children.empty()) break;
				Node = Children.back();
				Read.DependOn(Node);
			}
			if(ScanMemo.LastLeaf.contains(Node)) Node = ScanMemo.LastLeaf.at(Node);
			else if(Node >= Syntax.GetNodeCount()) Node = NoNode;
			for(const NodeId Visited : Path) ScanMemo.LastLeaf.emplace(Visited, Node);
			// 最後の葉の返戻
			return Node;
		};
		// データのマーカー・マクロ展開・宣言との読違を防ぐ括弧の保持の返戻
		if(
			!Syntax.GetRules().StandaloneDataMarker.empty() && Syntax.Is(Inner, Role::Identifier) &&
			Syntax.GetLexemeOf(Inner) == Syntax.GetRules().StandaloneDataMarker && Parent == Syntax.GetRoot() ||
			Syntax.GetNode(Paren).Facts.Has(ConstraintKind::ReadingSensitiveParen) ||
			Syntax.GetRules().CanCallFormsDeclare && IsParsedAsDecl(Syntax, Paren, Inner, ScanMemo)
		) return true;
		if(Syntax.Is(Paren, Role::CommandArgParen)) {
			const uint8_t Form = GetBareForm(Syntax, Inner), Slot = GetBareSlot(Syntax, Paren);
			// 実引数の終端・先頭とブロックの帰属・後置の反復の評価順・数値の符号・代入の右側の `not` を保つラッパーの返戻
			if(
				Form & ~Slot & (BareForm::Command | BareForm::Negated | BareForm::Assigned) ||
				Form == BareForm::Stmt && !Syntax.Is(Inner, Role::ParenInnerNoUnwrap) && !(Slot & BareForm::Stmt) ||
				HasBareLeadConflict(Syntax, Paren, Inner) || HasDoBlockConflict(Syntax, Paren, Inner) ||
				Syntax.Is(Parent, Role::PostfixLoop) && Syntax.HasField(Paren, ChildRole::Body) &&
				Syntax.Is(Inner, Role::ExplicitKeywordBody) || Syntax.Is(Inner, Role::NumLiteral) && Syntax.Is(Parent, Role::ReceiverCall) &&
				Syntax.Is(Syntax.GetParentOf(Parent), Role::UnaryVal) ||
				Syntax.Is(Parent, Role::UnaryVal) && Syntax.IsWord(Syntax.GetChild(Parent, 0), Word::Negation) &&
				!Syntax.Is(Syntax.GetParentOf(Parent), Role::CommandStmtHost)
			) return true;
			// 数値で始まる累乗と前置の符号の結合の判定
			if(
				Syntax.Is(Parent, Role::UnaryVal) && (
					Syntax.GetText(Syntax.GetChild(Parent, 0)) == Syntax.GetRules().Operators.Minus ||
					Syntax.GetText(Syntax.GetChild(Parent, 0)) == Syntax.GetRules().Operators.Plus
				) && Syntax.Is(Inner, Role::Binary)
			) {
				NodeId First = Inner;
				while(Syntax.GetChildCount(First)) First = Syntax.GetChild(First, 0);
				// 数値の前の符号と累乗の結合を保つラッパーの返戻
				if(Syntax.Is(First, Role::NumLiteral)) return true;
			}
			// 文の位置の括弧は，後の文を取り込む終端の無い範囲で終わる物を除いて，中身の読みを変えない事の返戻
			if(Slot & BareForm::Stmt && !Syntax.HasLastTokenRole(Inner, Role::OpenRangeToken)) return false;
		}
		if(Syntax.Is(Paren, Role::ConstructionReceiverParen)) {
			// 括弧を透過した先頭のトークンと，其の後の構文上のトークン
			std::unordered_map<NodeId, NodeId> &LeadMemo = Syntax.EditNormalizationFacts().Parens->Scan.PostfixLead;
			std::vector<NodeId> Pending;
			NodeId Lead = Inner;
			while(true) {
				if(const std::unordered_map<NodeId, NodeId>::const_iterator Known = LeadMemo.find(Lead); Known != LeadMemo.end()) {
					ParenReading<View>::Note(Syntax, Lead, NormalizationFacts::ParenFactKind::PostfixLead);
					Lead = Known->second;
					break;
				}
				const ParenReading<View> Read(Syntax, Lead, NormalizationFacts::ParenFactKind::PostfixLead);
				Pending.push_back(Lead);
				if(!Syntax.GetChildCount(Lead)) break;
				Lead = Syntax.Is(Lead, Role::GroupingParen) ? Syntax.GetNamedChild(Lead, 0) : Syntax.GetChild(Lead, 0);
				Read.DependOn(Lead);
			}
			for(const NodeId Visited : Pending) LeadMemo.emplace(Visited, Lead);
			// 取り除く括弧の後に続くノードの取得
			const auto Following = [&](const NodeId Node) -> NodeId {
				// 後続のノードの返戻
				return Syntax.GetNextSibling(GetParenAncestorOf(Syntax, Node, ParenAncestorKind::Following).Child);
			};
			NodeId AfterHead = Following(Lead);
			while(Syntax.IsTokenRole(AfterHead, Role::ClosingParenToken)) AfterHead = Following(AfterHead);
			// 先頭の語の後の最初のトークン（非同期の関数の宣言の語か，束縛の後の括弧かを見る）
			const NodeId AfterLeaf = Syntax.GetFirstEdge(AfterHead).Leaf;
			const bool IsDecl = Syntax.IsWord(Lead, Word::StmtDeclHead) ||
			Syntax.IsWord(Lead, Word::AsyncModifier) && Syntax.IsWord(AfterLeaf, Word::StmtDeclHead);
			const bool IsLetBracket = Syntax.IsWord(Lead, Word::ReassignableBinding) &&
			Syntax.IsTokenRole(Syntax.GetFirstEdge(AfterHead).Leaf, Role::OpeningBracketToken);
			// 指示文へ変わる文字列を包む括弧の保持の返戻
			if(Syntax.Is(Parent, Role::ExprStmt) && Syntax.Is(Inner, Role::QuotedStr)) return true;
			const ParenAncestorBoundary LeadBoundary = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::StatementLead);
			// 本体のブロック・宣言・反復の区切へ変わる括弧の判定
			if(const NodeId LeadHost = LeadBoundary.Parent, LeadChild = LeadBoundary.Child; Syntax.Is(LeadHost, Role::ArrowFunction)) {
				// 式の本体をブロックへ変えない括弧の保持の返戻
				if(Syntax.GetFieldChild(LeadHost, ChildRole::Body) == LeadChild && Syntax.IsTokenRole(Lead, Role::OpeningBraceToken)) {
					// 式の本体を保つ括弧の返戻
					return true;
				}
			} else if(Syntax.Is(LeadHost, Role::Export)) {
				// 公開する式を宣言へ変えない括弧の保持の返戻
				if(IsDecl) return true;
			} else if(Syntax.Is(LeadHost, Role::Iteration)) {
				// 反復の束縛と紛れない括弧の保持の返戻
				if(
					Syntax.GetFieldChild(LeadHost, ChildRole::Left) == LeadChild && (
						IsLetBracket || (Syntax.IsWord(Lead, Word::ReassignableBinding) || Syntax.IsWord(Lead, Word::AsyncModifier)) &&
						Syntax.IsWord(Syntax.GetNextSibling(LeadChild), Word::IterationOf)
					)
				) return true;
			} else if(Syntax.Is(LeadHost, Role::CountedLoop)) {
				// 初期化の式を宣言と読ませない括弧の保持の返戻
				if(IsLetBracket && Syntax.IsTokenRole(Syntax.GetPrevSibling(LeadChild), Role::OpeningParenToken)) return true;
			// 文頭の解釈を保つ括弧の保持の返戻
			} else if(
				Syntax.Is(LeadHost, Role::ExprStmt) && Syntax.GetChild(LeadHost, 0) == LeadChild &&
				!(Syntax.Is(LeadHost, Role::UpdateExpr) && Syntax.Is(Syntax.GetParentOf(LeadHost), Role::ExprStmt)) &&
				(Syntax.IsTokenRole(Lead, Role::OpeningBraceToken) || IsDecl || IsLetBracket)
			) return true;
			// 型をアサーションした代入先の括弧又は実引数の囲みの保持の返戻
			if(
				Syntax.Is(Inner, Role::TypeAssertion) && (Syntax.Is(Parent, Role::Assignment) || Syntax.Is(Parent, Role::Iteration)) &&
				Syntax.GetFieldChild(Parent, ChildRole::Left) == Paren || Syntax.GetNode(Paren).Facts.Has(ConstraintKind::CallArguments)
			) return true;
			const NodeId Follower = Following(Paren);
			if(
				const LexicalEdge FollowingEdge = Syntax.GetFirstEdge(Follower);
				Syntax.IsEdgeCharRole(FollowingEdge, Role::InstantiationContinuationLead) || FollowingEdge.Leaf != NoNode &&
				(Syntax.IsEdgeRole(FollowingEdge, Role::ExclamationToken) || Syntax.IsEdgeRole(FollowingEdge, Role::OptionalAccessToken)) &&
				Syntax.GetLastEdge(Follower).Leaf == FollowingEdge.Leaf
			) for(NodeId Edge = Inner; Edge != NoNode; Edge = GetRightEdgeChild(Syntax, Edge)) {
				// 型引数の具体化を比較や呼出へ変える括弧の保持の返戻
				if(Syntax.Is(Edge, Role::Instantiation)) return true;
			}
			// `for` の初期化部の `in` を反復の区切へ変えない
			// 初期化部の `in` を反復の区切へ変えない括弧の保持の返戻
			if(
				const ParenAncestorBoundary LoopBoundary = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::CountedLoop); Syntax.Is(
					LoopBoundary.Parent,
					Role::CountedLoop
				) && Syntax.GetNode(LoopBoundary.Child).Idx < 3 && View::HasStoppedTraversal( // 反復の初期化部を表す子の位置の範囲
					Syntax,
					Inner,
					[&](const NodeId Node) -> WalkStep {
						// 保護する `in` の発見時の返戻
						if(Syntax.IsWord(Syntax.GetFieldChild(Node, ChildRole::Operator), Word::In)) return WalkStep::Stop;
						// 文法上 `in` を許す区切（内側の括弧は，`in` を含めば其の括弧自身の此の判定で保つ）の内側へ降りない事の返戻
						return Syntax.Is(Node, Role::MembershipExprBoundary) ? WalkStep::Skip : WalkStep::Descend;
					}
				)
			// 初期化部の `in` の読みを保つ括弧の返戻
			) return true;
		}
		// 型と式の文法の境界と，制限された被演算子の読みを保つ括弧の返戻
		if(
			Syntax.Is(Parent, Role::TypeSyntax) || Syntax.Is(Parent, Role::RestrictedExprOperand) && (
				Syntax.Is(Parent, Role::ComprehensionFilter) &&
				(Syntax.Is(Inner, Role::ConditionalExpr) || Syntax.Is(Inner, Role::GreedyTailExpr)) ||
				Syntax.Is(Parent, Role::Attribute) && Syntax.Is(Inner, Role::AttributeSensitiveNum) ||
				Syntax.Is(Parent, Role::AwaitVal) && (Syntax.Is(Inner, Role::AwaitVal) || Syntax.Is(Inner, Role::PrefixUnary))
			)
		) return true;
		if(Syntax.Is(Paren, Role::RefValParen)) {
			if(Syntax.Is(Parent, Role::ConditionalExpr) && Syntax.Is(Inner, Role::ConditionalExpr) || Syntax.IsWord(Prev, Word::TypeTest)) {
				// 結付と型の読みを保つ括弧の返戻
				return true;
			}
			if(Syntax.Is(Parent, Role::ReturnValParent)) {
				// 参照を値へ変える括弧の保持の返戻
				if(
					const NodeId Owner =
					Syntax.Is(Parent, Role::ReturnValHost) ? Parent : GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::ReturnHost).Parent;
					Syntax.GetFirstNamedChildWithRole(Owner, Role::RefModifier) != NoNode
				) return true;
			}
		}
		const bool IsInDelimiter = !Syntax.IsNamed(Prev) && Syntax.IsWord(Prev, Word::In);
		// `in` の右辺はカンマ式を直接置ける事の返戻
		if(Syntax.Is(Parent, Role::Iteration) && IsInDelimiter) return false;
		// 親の構文の区切と受手の位置の判定
		// 文法が省略を許す見出と親自身の区切の直後は，親が要するラッパーの対象から除く
		// 原子の受手と構築式の被呼出側は，呼出等の読みを保てる時だけ同じ対象から除く
		// C# の `switch` の対象と基本型等への変換の値も，結合を変えずに括弧を外せる
		// 親の構文に必須のラッパー，実の組・ラベル・複文，又は `chan` で始まる受信値の括弧の保持の返戻
		if(
			const bool IsAfterOwnDelimiter = Syntax.Is(Parent, Role::ForEachHeader) ?
			IsInDelimiter || !Syntax.IsNamed(Prev) && Syntax.IsWord(Prev, Word::IterationOf) ||
			Syntax.IsTokenRole(Prev, Role::ColonToken) || Syntax.IsTokenRole(Prev, Role::OpeningParenToken) &&
			(Syntax.Is(Parent, Role::ForInStmt) || Syntax.Is(Parent, Role::DelimitedIterationTarget)) :
			(Syntax.IsTokenRole(Prev, Role::OpeningParenToken) || Syntax.IsTokenRole(Prev, Role::OpeningBracketToken)) &&
			!Syntax.Is(Parent, Role::ValCategoryType),
			IsPostfixReceiver = (
				Syntax.Is(Parent, Role::NonNullAssertion) || Syntax.Is(Parent, Role::PostfixExprHost) ||
				Syntax.Is(Parent, Role::PostfixValOperation)
			) && Syntax.GetChild(Parent, 0) == Paren || Syntax.Is(Parent, Role::TypeSwitch) && Syntax.IsTokenRole(Next, Role::DotToken),
			IsConstructible = Syntax.Is(Parent, Role::Construction) && !ShouldPreservePostfixReceiver(Syntax, Paren, Parent); (
				Syntax.Is(Parent, Role::StructuralParenBoundary) || Syntax.Is(Parent, Role::MeaningfulParenGroup) ||
				Syntax.Is(Parent, Role::ReceiverParenHost) || Syntax.Is(Parent, Role::PostfixAwait)
			) && !(
				Syntax.Is(Parent, Role::OptionalCondParen) || IsPostfixReceiver && !ShouldPreservePostfixReceiver(Syntax, Paren, Parent) ||
				IsAfterOwnDelimiter || IsConstructible || Syntax.Is(Parent, Role::UnwrappedSwitchSubject) || IsKeywordTypeCast(Syntax, Parent)
			) || !Syntax.Is(Paren, Role::ValParens) && View::HasChildMatching(
				Syntax,
				Paren,
				[&Syntax](const NodeId Child) -> bool {
					// 組・ラベル・複文の区切のトークンかの返戻
					return Syntax.IsTokenRole(Child, Role::CommaToken) || Syntax.IsTokenRole(Child, Role::ColonToken) ||
					Syntax.IsTokenRole(Child, Role::StmtTerminatorToken);
				}
			) || Syntax.Is(Parent, Role::ChannelReceive) && Syntax.IsTokenRole(Syntax.GetChild(Parent, 0), Role::ChannelReceiveToken) &&
			Syntax.IsWord(Syntax.GetChild(Inner, 0), Word::Channel)
		) return true;
		if(
			Syntax.Is(Inner, Role::RangeLike) &&
			Syntax.IsTokenRole(Syntax.GetChild(Inner, Syntax.GetChildCount(Inner) - 1), Role::RangeOperator)
		) {
			// 括弧の後のトークン（親に無ければ祖先の後）
			const NodeId Following = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::Following).Child;
			// 終端の無い範囲が後続を取り込む括弧（範囲を閉じる区切の前は除く）の保持の返戻
			if(
				const unsigned char Close = Following == NoNode ? '\0' : Syntax.GetFirstChar(Syntax.GetNextSibling(Following));
				Close == '\0' || Syntax.GetRules().OpenRangeClosers.find(Close) == std::string_view::npos
			) return true;
		}
		// 括弧の層を透過した演算子の祖先と，其の直下の被演算子
		const ParenAncestorBoundary OperatorBoundary = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::GroupingParen);
		const NodeId OperatorParent = OperatorBoundary.Parent, Operand = OperatorBoundary.Child;
		// 後置の `!` を透過した後置の連鎖の祖先
		if(Syntax.Is(Paren, Role::ConditionalAccessParen) && !Syntax.Is(Inner, Role::GroupingParen)) if(
			const NodeId Chain = Syntax.Is(OperatorParent, Role::PostfixUnaryExpr) ?
			GetParenAncestorOf(Syntax, OperatorParent, ParenAncestorKind::PostfixUnary).Parent :
			OperatorParent;
			Syntax.Is(Chain, Role::ConditionalAccessChain)
		) {
			std::unordered_map<NodeId, bool> &Receivers = ScanMemo.ConditionalReceivers;
			std::vector<NodeId> Pending;
			bool HasConditional = false;
			for(NodeId Target = Inner; Target != NoNode;) {
				if(const std::unordered_map<NodeId, bool>::const_iterator Known = Receivers.find(Target); Known != Receivers.end()) {
					ParenReading<View>::Note(Syntax, Target, NormalizationFacts::ParenFactKind::ConditionalReceivers);
					HasConditional = Known->second;
					break;
				}
				const ParenReading<View> Read(Syntax, Target, NormalizationFacts::ParenFactKind::ConditionalReceivers);
				Pending.push_back(Target);
				if(Syntax.Is(Target, Role::ConditionalAccessExpr)) {
					HasConditional = true;
					break;
				}
				if(!Syntax.Is(Target, Role::ConditionalAccessChain)) break;
				const bool IsPostfixUnary = Syntax.Is(Target, Role::PostfixUnaryExpr);
				Target = Syntax.GetNamedChild(Target, 0);
				// 後置の `!` の内側の括弧だけを透過する
				if(!IsPostfixUnary && Syntax.Is(Target, Role::GroupingParen)) break;
				while(Syntax.Is(Target, Role::GroupingParen)) Target = Syntax.GetNamedChild(Target, 0);
				Read.DependOn(Target);
			}
			for(const NodeId Visited : Pending) Receivers.emplace(Visited, HasConditional);
			// 後置の `!` を介した連鎖を `null` 条件の連鎖へ取り込ませない括弧の保持の返戻
			if(HasConditional) return true;
		}
		// 入力側で確定した型引数の区切と演算子の読みを守る括弧の場合の返戻
		if(Syntax.GetNode(Paren).Facts.NeedsAngleParens) return true;
		if(const std::unordered_set<std::string_view> &Retaining = Syntax.GetRules().TypeArgRetainingTokens; !Retaining.empty()) {
			// 括弧の後の最初のトークン
			const NodeId After = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::Following).Child;
			NodeId Follower = After == NoNode ? NoNode : Syntax.GetNextSibling(After);
			while(Follower != NoNode && Syntax.GetChildCount(Follower)) Follower = Syntax.GetChild(Follower, 0);
			// 内側の括弧を透過した右端が型引数を持つ名前か
			bool HasTypeArgsTail = false;
			for(
				NodeId Edge = Follower == NoNode || Retaining.contains(Syntax.GetLexemeOf(Follower)) ? NoNode : Inner;
				!HasTypeArgsTail && Edge != NoNode;
				Edge = Syntax.Is(Edge, Role::GroupingParen) ? Syntax.GetNamedChild(Edge, 0) : GetRightEdgeChild(Syntax, Edge)
			) HasTypeArgsTail = Syntax.Is(Edge, Role::GenericName);
			// 型引数の並びを保たせない後続の前で，右端が型引数を持つ名前の括弧（外すと型引数を比較と読ませる）の保持の返戻
			if(HasTypeArgsTail) return true;
		}
		if(
			const bool HasConflictingAngle = Syntax.GetRules().HasAngleListSyntax && HasAngleConflict(Syntax, Paren, AngleMemo);
			HasConflictingAngle && Syntax.Is(Paren, Role::TypeArgAmbiguousParen)
		) {
			// 一覧の要素の中の比較・シフトが型引数と紛れる括弧（外すとカンマの帰属が変わる）の保持
			const bool IsListElement = Syntax.Is(Parent, Role::TypeArgLookalikeSlot);
			const NodeId List = Syntax.Is(Parent, Role::Arg) ? Syntax.GetParentOf(Parent) : Parent;
			// 一覧の要素だけ，括弧自身と後続の兄弟の閉じを部分木の事実から照会する
			bool HasLaterClose = false;
			if(IsListElement) {
				HasAngleConflict(Syntax, List, AngleMemo);
				const NormalizationFacts::AngleFact &ParenFact = AngleMemo.at(Paren), &ParentFact = AngleMemo.at(Parent);
				const NormalizationFacts::AngleFact &ListFact = AngleMemo.at(List);
				HasLaterClose = ParenFact.HasClose || ParentFact.HasClose && Syntax.GetNode(Paren).Idx < ParentFact.LastCloseChild ||
				Parent != List && ListFact.HasClose && Syntax.GetNode(Parent).Idx < ListFact.LastCloseChild;
			}
			bool ShouldKeep = false;
			View::HasStoppedTraversal(
				Syntax,
				Inner,
				[&](const NodeId Node) -> WalkStep {
					// トークンの内側へ降りない事の返戻
					if(!Syntax.IsNamed(Node)) return WalkStep::Skip;
					if(Syntax.Is(Node, Role::AngleBracketList)) {
						ShouldKeep = Syntax.GetNode(Node).Facts.Has(ConstraintKind::ValueSequence);
						// 値の並びのカンマで保持を決め，中へ降りない事の返戻
						return ShouldKeep ? WalkStep::Stop : WalkStep::Skip;
					}
					ShouldKeep = IsListElement && Syntax.Is(Node, Role::BinaryOperation) &&
					Syntax.IsTokenRole(Syntax.GetFieldChild(Node, ChildRole::Operator), Role::LessThanToken) && HasLaterClose;
					// 保持が決まった後の終了と，対の括弧の外側だけへ降りる事の返戻
					return ShouldKeep ? WalkStep::Stop : HasOpeningBracketPair(Syntax, Node) ? WalkStep::Skip : WalkStep::Descend;
				}
			);
			// 型引数と紛れる括弧の保持の返戻
			if(ShouldKeep) return true;
		}
		// 二項式を型の変換と読み違えた式の外側の括弧の保持の返戻
		if(
			Syntax.Is(Inner, Role::CastBeforeUnary) &&
			Syntax.IsEdgeCharRole(Syntax.GetFirstEdge(Syntax.GetLastNamedChild(Inner)), Role::CastOperandLead) &&
			(Syntax.Is(Inner, Role::KeywordCastOperand) || Syntax.Is(Syntax.GetFieldChild(Inner, ChildRole::Type), Role::GenericName))
		) return true;
		if(Syntax.Is(Inner, Role::DeducedValCategoryName)) {
			// 括弧の層を透過した最初の祖先
			NodeId Host = OperatorParent;
			// 単一の直接初期化子の区切を透過し，値の型を決める宣言子へ進む
			while((Syntax.Is(Host, Role::ArgSeq) || Syntax.Is(Host, Role::InitializerExpr)) && Syntax.GetNamedChildCount(Host) == 1) {
				Host = Syntax.GetParentOf(Host);
			}
			// 部分木が `decltype(auto)` を含むか
			const auto HasDecltypeAuto = [&Syntax](const NodeId Root) -> bool {
				// `auto` を中身に持つ `decltype` の有無の返戻
				return View::HasNodeMatching(
					Syntax,
					Root,
					[&Syntax](const NodeId Node) -> bool {
						// `decltype(auto)` かの返戻
						return Syntax.Is(Node, Role::ValCategoryType) && Syntax.Is(Syntax.GetNamedChild(Node, 0), Role::DeducedTypeKeyword);
					}
				);
			};
			if(Syntax.Is(Host, Role::InitDeclarator) && HasDecltypeAuto(Syntax.GetFieldChild(Syntax.GetParentOf(Host), ChildRole::Type))) {
				// 名前・フィールドの参照を `decltype(auto)` の変数の初期化子に置く括弧（値と参照を変える）の保持の返戻
				return true;
			}
			// 戻値の型（後置の戻値の型を含む）が `decltype(auto)` の関数の返戻の値の括弧（値と参照を変える）の保持の返戻
			if(Syntax.Is(Host, Role::ReturnStmt)) if(
				const NodeId Function =
				Syntax.Is(Host, Role::ReturnValHost) ? Host : GetParenAncestorOf(Syntax, Host, ParenAncestorKind::ReturnHost).Parent,
				Body = Syntax.GetFieldChild(Function, ChildRole::Body); View::HasChildMatching(
					Syntax,
					Function,
					[&](const NodeId Child) -> bool {
						// 本体以外の型に `decltype(auto)` を持つかの返戻
						return Child != Body && Syntax.IsNamed(Child) && HasDecltypeAuto(Child);
					}
				)
			) return true;
		}
		if(Syntax.Is(Paren, Role::CastAmbiguousParen)) {
			// 括弧の後の最初のトークン（括弧が親の最後の子なら祖先の後のトークン）
			const NodeId After = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::Following).Child;
			NodeId Follower = NoNode;
			for(NodeId Leaf = After == NoNode ? NoNode : Syntax.GetNextSibling(After); Leaf != NoNode; Leaf = Syntax.GetChild(Leaf, 0)) {
				if(!Syntax.GetChildCount(Leaf)) Follower = Leaf;
			}
			// 更新の被演算子の括弧の後のトークン（間接参照・呼出が続けば型と読める）
			// 型と変数を見分けれない名前・テンプレートの実引数を伴う名前の括弧（後続の `*`，`&`，`-`，`+` が括弧を型の変換と読ませ，記号の次が展開の記号なら単項の演算に読めない）の保持の返戻
			if(
				const bool IsUpdateOperand = Syntax.Is(Parent, Role::UpdateExpr) && Syntax.GetChild(Parent, 0) == Paren, HasUpdateFollower =
				IsUpdateOperand && Syntax.IsEdgeCharRole(Syntax.GetFirstEdge(Syntax.GetNextSibling(Parent)), Role::CastUpdateFollowerLead);
				Syntax.Is(Inner, Role::CastTypePart) ||
				(Syntax.Is(Inner, Role::Identifier) || Syntax.Is(Inner, Role::GenericFunction)) && Syntax.GetNamedChild(Paren, 0) == Inner &&
				Syntax.IsTokenRole(Follower, Role::CastContinuationToken) &&
				!Syntax.IsTokenRole(Syntax.GetNextSibling(Follower), Role::SpreadToken) && (!IsUpdateOperand || HasUpdateFollower)
			) return true;
			// 中身の右端に保つ型と変数を見分けれない名前の括弧を持ち，`*`，`&`，`-`，`+` が続く括弧（外すと右端の括弧と記号を型の変換と単項の演算と読ませ，後続を変換の被演算子へ取り込む）の保持の返戻
			if(
				const NodeId TailLeaf = Syntax.GetLastEdge(Inner).Leaf,
				TailParen = Syntax.GetParentOf(TailLeaf),
				TailInner = Syntax.GetNamedChild(TailParen, 0);
				TailLeaf != Inner && Syntax.Is(TailParen, Role::CastAmbiguousParen) &&
				(Syntax.Is(TailInner, Role::CastTypePart) || Syntax.Is(TailInner, Role::Identifier)) &&
				Syntax.IsTokenRole(Follower, Role::CastContinuationToken) && ShouldPreserveExprParen(
					Syntax,
					TailParen,
					TailInner,
					GetControlValParenOwner(Syntax, TailParen, TailInner),
					Memo,
					AngleMemo,
					ScanMemo
				)
			) return true;
			if(Syntax.Is(Inner, Role::BinaryExpr) && Syntax.IsTokenRole(Prev, Role::CastContinuationToken)) {
				// 左の被演算子の末尾の括弧（左の被演算子が二項演算等なら其の最後の被演算子の括弧）
				const NodeId LeftParen = Syntax.GetParentOf(Syntax.GetLastEdge(Syntax.GetPrevSibling(Prev)).Leaf);
				const NodeId LeftInner = Syntax.GetNamedChild(LeftParen, 0);
				// 型と変数を見分けれない名前の括弧に `*`, `&`, `-`, `+` で続く二項演算の右の被演算子の括弧（外すと左の括弧と記号を型の変換と単項の演算と読ませ，二項演算の左の被演算子迄を取り込む）の保持の返戻
				if(
					Syntax.Is(LeftParen, Role::CastAmbiguousParen) && (
						Syntax.Is(LeftInner, Role::CastTypePart) || Syntax.Is(LeftInner, Role::Identifier) ||
						Syntax.Is(LeftInner, Role::GenericFunction)
					)
				) return true;
			}
		}
		if(Syntax.Is(Parent, Role::ColonSensitiveInterpolation)) {
			// 補間の書式の区切と紛れる最上位の `:` の括弧（対の括弧・文字列の中は除く）の保持
			bool HasColon = false;
			View::HasStoppedTraversal(
				Syntax,
				Inner,
				[&](const NodeId Node) -> WalkStep {
					// 補間の区切と語の走査
					if(!Syntax.IsNamed(Node)) {
						HasColon = Syntax.IsTokenRole(Node, Role::InterpolationFormatSeparator);
						// 保持が決まった後の終了と，トークンの内側へ降りない事の返戻
						return HasColon ? WalkStep::Stop : WalkStep::Skip;
					}
					// 対の括弧・文字列の中へ降りない事の返戻
					return Node == Inner ||
					!HasOpeningBracketPair(Syntax, Node) && !Syntax.IsEdgeCharRole(Syntax.GetFirstEdge(Node), Role::InterpolationOpaqueLead) ?
					WalkStep::Descend :
					WalkStep::Skip;
				}
			);
			// 書式の区切と紛れる括弧の保持の返戻
			if(HasColon) return true;
		}
		// 区切だけが続く値の位置か（右端迄取る式も外せる）
		const bool IsClosedValSlot = Syntax.Is(Parent, Role::ParenValSlot) && (
			Next == NoNode || Syntax.IsNamed(Next) || Syntax.GetLexemeOf(Next).empty() || Syntax.IsTokenRole(Next, Role::ExprTerminator) ||
			Syntax.IsTokenRole(Next, Role::ColonToken) && Syntax.Is(Parent, Role::TernaryExpr) ||
			Syntax.IsTokenRole(Next, Role::ClosedValTerminator)
		);
		// 括弧の直後の構文（親の末尾なら祖先の後続）
		const ParenAncestorBoundary Following = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::Following);
		// 文の並びの次の文は，現在の式の後続に含めない
		const NodeId AfterNode =
		Following.Child == NoNode || Following.Parent == Syntax.GetRoot() || Syntax.Is(Following.Parent, Role::StmtHost) ?
		NoNode :
		Syntax.GetNextSibling(Following.Child);
		NodeId AfterLead = NoNode;
		if(Syntax.Is(Inner, Role::GreedyTailExpr) && AfterNode != NoNode) {
			if(
				const std::unordered_map<NodeId, NodeId>::const_iterator At = ScanMemo.FirstLeaf.find(AfterNode);
				At != ScanMemo.FirstLeaf.end()
			) {
				ParenReading<View>::Note(Syntax, AfterNode, NormalizationFacts::ParenFactKind::FirstLeaf);
				AfterLead = At->second;
			} else {
				const ParenReading<View> Read(Syntax, AfterNode, NormalizationFacts::ParenFactKind::FirstLeaf);
				AfterLead = Syntax.GetFirstEdge(AfterNode).Leaf;
				ScanMemo.FirstLeaf.emplace(AfterNode, AfterLead);
			}
		}
		// 値の位置又は後続の区切が，貪欲な式の右端を閉じるか
		const bool IsClosedTail = IsClosedValSlot || AfterNode == NoNode || Syntax.IsTokenRole(AfterLead, Role::SeparatorLead) ||
		Syntax.IsTokenRole(AfterLead, Role::ClosingBracketLead);
		// 右端が型の式（単項・二項等を挟む物を含む）は，括弧の後の記号が其の型の続きに為れれば外すと型へ取り込む
		if(const NodeId TailType = GetOpenTypeTail(Syntax, Inner); TailType != NoNode) {
			const NodeId After = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::Following).Child;
			NodeId Follower = After == NoNode ? NoNode : Syntax.GetNextSibling(After);
			while(Follower != NoNode && Syntax.GetChildCount(Follower)) Follower = Syntax.GetChild(Follower, 0);
			// 型の右端の子を辿り，型引数を受けない事が文法から確かな種類の型に達するか（名前の無い子で終わる其れ以外の種類で止まれば受け得る）
			bool CanTakeTypeArgs = true;
			for(
				NodeId Part = TailType;
				CanTakeTypeArgs && Part != NoNode;
				Part = Syntax.GetChildCount(Part) ? GetRightEdgeChild(Syntax, Part) : NoNode
			) CanTakeTypeArgs = !Syntax.Is(Part, Role::TypeArgsClosedType);
			// 型の続きとして取り込まれる記号を後に持つ括弧の保持の返戻
			if(
				Follower != NoNode && (
					CanTakeTypeArgs && Syntax.IsTokenRole(Follower, Role::OpeningAngleLead) ||
					Syntax.GetRules().TypeContinuationTokens.contains(Syntax.GetLexemeOf(Follower))
				)
			) return true;
		}
		// 文頭のトークン・括弧を要する中身（カンマ式を直に受ける位置のカンマ式を除く），左辺式だけを置ける位置の左辺式でない式，定数パターンが被演算子に受け入れない式，負の演算子の直後で型を変える整数と，畳込式の被演算子に置けない式（キャスト式より弱い式と，１語・後置の連鎖・キャスト式でない演算子の無い式）の括弧の保持の返戻
		if(
			Syntax.Is(Parent, Role::ExprStmt) && Syntax.Is(Inner, Role::ExprStmtLiteral) ||
			Syntax.Is(Parent, Role::LeftHandSideSlot) && !IsLeftHandSideExpr(Syntax, Inner) ||
			Syntax.Is(Parent, Role::InfixAbsorbingPattern) && (
				!Syntax.Is(Inner, Role::ConstantPatternOperand) ||
				Syntax.Is(Inner, Role::PrefixUnary) && !Syntax.IsTokenRole(Syntax.GetChild(Inner, 0), Role::ConstantPatternPrefixToken)
			) || Syntax.Is(Parent, Role::PrefixUnary) && Syntax.GetLexemeOf(Prev) == "-" && Syntax.Is(Inner, Role::NormalizedNum) &&
			ChangesTypeAfterNegation(Syntax.GetRules(), Syntax.GetLexemeOf(Inner)) ||
			Syntax.Is(Inner, Role::ParenInnerNoUnwrap) && !(Syntax.Is(Inner, Role::GreedyTailExpr) && IsClosedTail) &&
			!(Syntax.Is(Inner, Role::CommaExpr) && IsBareCommaExprSlot(Syntax, Parent)) || Syntax.Is(Parent, Role::FoldExpr) && (
				GetOperatorPrec(Syntax, Inner, Memo) ?
				GetOperatorPrec(Syntax, Inner, Memo) < Syntax.GetRules().FoldOperandPrec :
				Syntax.GetChildCount(Inner) && !IsPostfixAtom(Syntax, Inner) && !Syntax.Is(Inner, Role::CastExpr)
			)
		) return true;
		// 左端の多重代入・セイウチの括弧の保持
		NodeId First = Syntax.GetChild(Inner, 0);
		std::vector<NodeId> FirstPath;
		bool HasLeftConstraint = false;
		while(Syntax.IsNamed(First) && !ScanMemo.LeftConstraint.contains(First)) {
			const ParenReading<View> Read(Syntax, First, NormalizationFacts::ParenFactKind::LeftConstraint);
			FirstPath.push_back(First);
			if(Syntax.Is(First, Role::ParenInnerFirstChildNoUnwrap)) {
				HasLeftConstraint = true;
				break;
			}
			First = Syntax.GetChild(First, 0);
			Read.DependOn(First);
		}
		if(ScanMemo.LeftConstraint.contains(First)) HasLeftConstraint = ScanMemo.LeftConstraint.at(First);
		for(const NodeId Visited : FirstPath) ScanMemo.LeftConstraint.emplace(Visited, HasLeftConstraint);
		if(HasLeftConstraint || Syntax.Is(Parent, Role::BodyAmbiguousHeader) && IsInBraceHeader() && HasBodyLikeExpr(Syntax, Paren)) {
			// 左端の制約か，制御構文の見出で本体のブロックと紛れる式の括弧の保持の返戻
			return true;
		}
		if(Syntax.Is(Paren, Role::BlockEndingParen)) {
			// 左端のブロックの式
			NodeId Lead = Inner;
			std::vector<NodeId> LeadPath;
			while(!ScanMemo.BlockLead.contains(Lead)) {
				const ParenReading<View> Read(Syntax, Lead, NormalizationFacts::ParenFactKind::BlockLead);
				LeadPath.push_back(Lead);
				if(Syntax.Is(Lead, Role::StmtEndingBlock) || !Syntax.IsNamed(Syntax.GetChild(Lead, 0))) break;
				Lead = Syntax.GetChild(Lead, 0);
				Read.DependOn(Lead);
			}
			if(ScanMemo.BlockLead.contains(Lead)) Lead = ScanMemo.BlockLead.at(Lead);
			for(const NodeId Visited : LeadPath) ScanMemo.BlockLead.emplace(Visited, Lead);
			if(Syntax.Is(Lead, Role::StmtEndingBlock)) {
				// 括弧を左端に持つ最も外の式（文の頭で止める）
				NodeId Top = Paren;
				std::vector<NodeId> TopPath;
				while(!ScanMemo.BlockTop.contains(Top)) {
					const ParenReading<View> Read(Syntax, Top, NormalizationFacts::ParenFactKind::BlockTop);
					TopPath.push_back(Top);
					const NodeId Up = Syntax.GetParentOf(Top);
					if(Up == NoNode || Syntax.GetChild(Up, 0) != Top || Syntax.Is(Up, Role::BlockExprStmtHost)) break;
					Top = Up;
					Read.DependOn(Top);
				}
				if(ScanMemo.BlockTop.contains(Top)) Top = ScanMemo.BlockTop.at(Top);
				for(const NodeId Visited : TopPath) ScanMemo.BlockTop.emplace(Visited, Top);
				// 文頭のブロックの式の括弧（閉じの `}` で文が終わり，後続が別の文へ離れる）の保持の返戻
				if(
					Syntax.Is(Syntax.GetParentOf(Top), Role::BlockExprStmtHost) &&
					(LastLeafOf(Top) != LastLeafOf(Paren) || LastLeafOf(Inner) != LastLeafOf(Lead))
				) return true;
			}
			if(IsInBraceHeader()) {
				NodeId Edge = Inner;
				std::vector<NodeId> EdgePath;
				bool HasJump = false;
				while(Edge != NoNode && !ScanMemo.RightJump.contains(Edge)) {
					const ParenReading<View> Read(Syntax, Edge, NormalizationFacts::ParenFactKind::RightJump);
					EdgePath.push_back(Edge);
					if(
						const uint32_t Count = Syntax.GetNamedChildCount(Edge);
						Syntax.Is(Edge, Role::OptionalValJump) && (!Count || Count == 1 && Syntax.Is(Syntax.GetNamedChild(Edge, 0), Role::JumpLabel))
					) {
						HasJump = true;
						break;
					}
					Edge = GetRightEdgeChild(Syntax, Edge);
					Read.DependOn(Edge);
				}
				if(Edge != NoNode && ScanMemo.RightJump.contains(Edge)) HasJump = ScanMemo.RightJump.at(Edge);
				for(const NodeId Visited : EdgePath) ScanMemo.RightJump.emplace(Visited, HasJump);
				// 見出の右端の値の無い脱出の式の括弧の保持の返戻
				if(HasJump) return true;
				// 中身の右端を下り，括弧を外すと本体の波括弧の直前に出るパスの式と，其の途中の値を取る脱出の式の探索
				bool HasTailPath = false, IsJumpTail = false;
				for(NodeId Tail = Inner; Tail != NoNode && !HasTailPath; Tail = GetRightEdgeChild(Syntax, Tail)) {
					const ParenReading<View> Read(Syntax, Tail, NormalizationFacts::ParenFactKind::RightJump);
					IsJumpTail = IsJumpTail || Syntax.Is(Tail, Role::OptionalValJump);
					HasTailPath = Syntax.Is(Tail, Role::StructLiteralPath);
				}
				// 括弧から右端の連なりを上り，見出の値の右端に在るか（本体の波括弧の直前に在るか）と，其の途中の値を取る脱出の式の探索
				bool IsHeaderTail = false;
				for(NodeId Edge = Paren; HasTailPath && Edge != NoNode;) {
					const ParenReading<View> Read(Syntax, Edge, NormalizationFacts::ParenFactKind::RightJump);
					const NodeId Up = Syntax.GetParentOf(Edge);
					Read.DependOn(Up);
					IsHeaderTail = Up != NoNode && Syntax.Is(Up, Role::BodyAmbiguousControl);
					if(IsHeaderTail || Up == NoNode || Syntax.Is(Up, Role::ScopeBody) || GetRightEdgeChild(Syntax, Up) != Edge) break;
					IsJumpTail = IsJumpTail || Syntax.Is(Up, Role::OptionalValJump);
					Edge = Up;
				}
				// 値を取る脱出の値はパスに続く波括弧を構造体リテラルと読む為，括弧を外すと其の値の右端のパスの式を見出の本体の波括弧の直前へ出す括弧の保持の返戻
				if(HasTailPath && IsJumpTail && IsHeaderTail) return true;
			}
		}
		// 単項と値の記号の融合を防ぐ最内の括弧の保持の返戻
		if(
			Syntax.Is(OperatorParent, Role::UnaryPreOrUpdate) && !Syntax.IsNamed(Syntax.GetChild(OperatorParent, 0)) &&
			HasPrefixOperatorFusion(Syntax.GetRules(), Syntax.GetLastChar(Syntax.GetChild(OperatorParent, 0)), Syntax.GetFirstChar(Inner))
		) return true;
		if(Syntax.Is(Paren, Role::GroupingParen)) {
			// 括弧を左端に持つ最も外の式と，其の前の兄弟
			NodeId Top = Paren;
			std::vector<NodeId> TopPath;
			while(!ScanMemo.OperatorTop.contains(Top)) {
				const ParenReading<View> Read(Syntax, Top, NormalizationFacts::ParenFactKind::OperatorTop);
				TopPath.push_back(Top);
				const NodeId Up = Syntax.GetParentOf(Top);
				if(Up == NoNode || Syntax.GetChild(Up, 0) != Top) break;
				Top = Up;
				Read.DependOn(Top);
			}
			if(ScanMemo.OperatorTop.contains(Top)) Top = ScanMemo.OperatorTop.at(Top);
			for(const NodeId Visited : TopPath) ScanMemo.OperatorTop.emplace(Visited, Top);
			// 単項・範囲の記号と中身の記号の融合，`try`・`await`・型の変換の結合の変化を防ぐ括弧の保持の返戻
			if(
				const NodeId Before = Syntax.GetPrevSibling(Top);
				Syntax.Is(Paren, Role::OperatorBoundaryParen) && (
					Syntax.Is(Inner, Role::AwaitTryCastExpr) || Syntax.Is(Parent, Role::RangeOrUnaryExpr) && Next != NoNode &&
					Syntax.GetRules().CanFuseOperatorChar(Syntax.GetFirstChar(Next)) &&
					Syntax.GetRules().CanFuseOperatorChar(Syntax.GetLastChar(Inner)) ||
					Syntax.Is(Syntax.GetParentOf(Top), Role::RangeOrUnaryExpr) && (
						Syntax.GetRules().CanFuseOperatorChar(Before == NoNode ? '\0' : Syntax.GetLastChar(Before)) ||
						Syntax.HasLastTokenRole(Before, Role::MemberAccessTail)
					) && Syntax.GetRules().CanFuseOperatorChar(Syntax.GetFirstChar(Inner))
				)
			) return true;
		}
		const std::unordered_map<std::string_view, int> &Precs = Syntax.GetRules().OperatorPrec;
		// 名前付でない演算子のトークンの優先順位（無ければ０）を返す関数
		const auto GetTokenPrec = [&Syntax, &Precs](const NodeId Token) -> int {
			const std::unordered_map<std::string_view, int>::const_iterator Found =
			Token == NoNode || Syntax.IsNamed(Token) ? Precs.end() : Precs.find(Syntax.GetLexemeOf(Token));
			// 演算子の優先順位の返戻
			return Found == Precs.end() ? 0 : Found->second;
		};
		// ノード自身の演算子のトークンの優先順位（無ければ０）を返す関数
		const auto GetOwnOperatorPrec = [&Syntax, &GetTokenPrec](const NodeId Node) -> int {
			for(const NodeId Child : Syntax.GetChildrenOf(Node)) if(const int Prec = GetTokenPrec(Child)) return Prec;
			// 演算子の無い事の返戻
			return 0;
		};
		// 型検査の式のパターンが直接包む式の括弧は，中の二項・条件・型検査・型変換の演算子が型検査以下の優先順位なら，外すと型検査の外で結合する為に保持する
		if(Syntax.Is(Parent, Role::ExprOperandPattern) && Syntax.Is(Inner, Role::PatternOperandOperator)) {
			NodeId Test = Parent;
			while(Test != NoNode && !Syntax.Is(Test, Role::PatternAbsorbsInfix)) Test = Syntax.GetParentOf(Test);
			// 型検査以下の優先順位の演算を包む括弧の保持の返戻
			if(
				const int TestPrec = Test == NoNode ? 0 : GetOwnOperatorPrec(Test), InnerOperatorPrec = GetOwnOperatorPrec(Inner);
				TestPrec && InnerOperatorPrec && InnerOperatorPrec <= TestPrec
			) return true;
		}
		const int ParentPrec = OperatorParent == NoNode ? 0 : GetOperatorPrec(Syntax, OperatorParent, Memo);
		// 値全体を占め，演算子の被演算子として優先順位の照合を要しない式の場合の返戻
		if(
			IsClosedTail && Syntax.Is(Inner, Role::GreedyTailExpr) &&
			(IsClosedValSlot || ParentPrec < 2 && !Syntax.Is(OperatorParent, Role::InfixOperator))
		) return false;
		int InnerPrec = GetOperatorPrec(Syntax, Inner, Memo);
		// 幅の定数式の文法と，条件式の偽の枝へ後続の初期化を取り込まない境界を保つ括弧の返戻
		if(
			Syntax.Is(OperatorParent, Role::SizedDeclarator) && Syntax.HasField(Operand, ChildRole::Length) && (
				Syntax.Is(Inner, Role::CommaExpr) || InnerPrec && InnerPrec < Syntax.GetRules().ConditionalPrec ||
				InnerPrec == Syntax.GetRules().ConditionalPrec &&
				Syntax.IsTokenRole(Syntax.GetNextSibling(OperatorParent), Role::AssignmentToken)
			)
		) return true;
		// 内側と親の優先順位からのラッパーの判定
		const bool IsIterationHeaderParent = Syntax.Is(OperatorParent, Role::IterationHeader);
		// 構文で指定した優先順位の囲みの保持の返戻
		if(Syntax.GetRules().RequiredValParenPrecs.contains(InnerPrec) && !IsIterationHeaderParent) return true;
		// 優先順位の分からない中置の演算子の，原子式でない被演算子の括弧の保持の返戻
		if(!ParentPrec) return Syntax.Is(OperatorParent, Role::InfixOperator) && !IsPostfixAtom(Syntax, Inner);
		// 優先順位の分からない内側の中置の演算子の括弧の保持の返戻
		if(!InnerPrec && Syntax.Is(Inner, Role::InfixOperator)) return true;
		if(!InnerPrec) InnerPrec = UnknownInnerPrec;
		// 累乗より弱い単項の内側の括弧を外せる言語か（単項を左に置けない JavaScript，TypeScript と誤読する PHP は保持）
		const std::string_view Sign =
		ParentPrec == 15 && InnerPrec == 14 ? Syntax.GetLexemeOf(Syntax.GetChild(OperatorParent, 0)) : std::string_view(); // 前置１５と累乗１４の結付
		const bool IsSignOverPower = !Sign.empty() && Syntax.GetRules().SignsOverPower.find(Sign) != std::string_view::npos;
		bool ShouldKeep = InnerPrec < ParentPrec && !IsSignOverPower;
		// 親の左の被演算子か
		const bool IsLeftOperand = Syntax.GetNamedChild(OperatorParent, 0) == Operand;
		const bool IsPower = ParentPrec == Syntax.GetRules().PowerPrec;
		// 代入の左辺の条件式の括弧（代入が偽の枝へ入る事を防ぐ）の保持
		if(
			!ShouldKeep && IsLeftOperand && !IsIterationHeaderParent && ParentPrec == Syntax.GetRules().AssignmentPrec &&
			InnerPrec == Syntax.GetRules().ConditionalPrec
		) ShouldKeep = true;
		// 中置の演算子の左の型変換は，逆側の同格以上の演算子の被演算子を変換へ取り込ませない括弧だけを保持する
		// 型の続きの記号を取り込む括弧は，右端が型の式の規則で保持済
		if(IsLeftOperand && Syntax.Is(Inner, Role::ReopenableTypeCast) && Syntax.Is(OperatorParent, Role::InfixOperator)) {
			ShouldKeep = GetOppositePrecOf(Syntax, OperatorParent, IsLeftOperand) >= InnerPrec;
		}
		// 内側の右端の弱い式が親の右辺を取り込む括弧（後続の無い前置単項は除く）の保持
		// 型検査の式のパターンの中の結合子は式の演算子でない為，パターンが後続を取り込むかは次の型検査の規則で決める
		if(!ShouldKeep && IsLeftOperand && Syntax.GetLastNamedChild(OperatorParent) != Operand) for(
			NodeId Edge = GetRightEdgeChild(Syntax, Inner);
			!ShouldKeep && Edge != NoNode && !Syntax.Is(Syntax.GetParentOf(Edge), Role::PatternAbsorbsInfix);
			Edge = GetRightEdgeChild(Syntax, Edge)
		) {
			const int EdgePrec = GetOperatorPrec(Syntax, Edge, Memo);
			if(!EdgePrec) break;
			ShouldKeep = EdgePrec < ParentPrec;
		}
		// 括弧の無い型検査の式を左端に持つ強い演算（パーサーが型検査を先に閉じて呼出・添字・メンバー参照・後置を掛けた読み）は，外すと型検査の被演算子の読みへ変わる為に保持する
		for(
			NodeId Lead = Syntax.GetChild(Inner, 0);
			!ShouldKeep && Lead != NoNode && Syntax.IsNamed(Lead);
			Lead = Syntax.GetChildCount(Lead) ? Syntax.GetChild(Lead, 0) : NoNode
		) {
			ShouldKeep =
			(Syntax.Is(Lead, Role::PatternAbsorbsInfix) || Syntax.Is(Lead, Role::TypeOperandTest)) && GetOwnOperatorPrec(Lead) < InnerPrec;
		}
		// 型検査の式に型検査以下の優先順位の演算が続く括弧は，外した時にパーサーが其の演算を右端へ取り込むか型検査を読み替えるかを右端の構文で決め，読みを導けない右端では保持する
		// 関係パターンは，拡張した文法で関係演算子以下の後続を被演算子へ取り込まない
		// 囲みの記号で閉じる右端（括弧・リスト・プロパティーのパターン，型引数・配列の型）は，パーサーが其の囲みを後続の演算の左辺の式と読み得る
		// 定数パターンは，後続の演算の式を受け入れるか同じ優先順位の時に其の演算を取り込み，其れ以外の後続でも名前付の子を持つ被演算子は其の子の切れ目で型検査を先に閉じ得る
		// 型検査の右辺の型は，名前なら定数パターンとして後続を取り込み得て，名前付の子を持つ型は式の添字・メンバー参照と読み替え得る
		if(!ShouldKeep && (Syntax.Is(Inner, Role::PatternAbsorbsInfix) || Syntax.Is(Inner, Role::TypeOperandTest))) {
			NodeId Follower = NoNode;
			for(NodeId Node = Paren; Node != NoNode && (Follower = Syntax.GetNextSibling(Node)) == NoNode;) Node = Syntax.GetParentOf(Node);
			if(
				const int TestPrec = GetOwnOperatorPrec(Inner), FollowerPrec = GetTokenPrec(Follower);
				TestPrec && FollowerPrec && FollowerPrec <= TestPrec
			) {
				// 後続の演算を定数パターンが取り込むか
				const bool IsAbsorbedOperator =
				FollowerPrec == TestPrec || Syntax.Is(Syntax.GetParentOf(Follower), Role::ConstantPatternOperand);
				for(NodeId Edge = Inner; !ShouldKeep && Syntax.GetChildCount(Edge);) {
					const NodeId Host = Edge;
					Edge = Syntax.GetChild(Edge, Syntax.GetChildCount(Edge) - 1);
					if(Syntax.Is(Edge, Role::ExprOperandPattern) && !Syntax.Is(Edge, Role::InfixAbsorbingPattern)) break;
					if(!Syntax.IsNamed(Edge)) ShouldKeep = true;
					else if(Syntax.Is(Edge, Role::InfixAbsorbingPattern)) {
						ShouldKeep = IsAbsorbedOperator || Syntax.GetNamedChildCount(Syntax.GetNamedChild(Edge, 0));
						break;
					} else if(Syntax.Is(Host, Role::TypeOperandTest)) {
						ShouldKeep = Syntax.GetNamedChildCount(Edge) || IsAbsorbedOperator && Syntax.Is(Edge, Role::Identifier);
						break;
					}
				}
			}
		}
		// 累乗の左辺の単項の括弧（結合の変化と JavaScript，TypeScript の構文破壊を防ぐ）の保持
		if(!ShouldKeep && IsPower && IsLeftOperand && InnerPrec == 15) ShouldKeep = true; // 累乗の左辺に在る前置式の優先順位
		// 演算子のトークンの優先順位に基付く，同格の結合方向の保持
		if(!ShouldKeep && InnerPrec == ParentPrec && !IsIterationHeaderParent) {
			// 非結合の比較・シフト・範囲と，TypeScript の型引数の呼出に紛れる比較
			const bool IsNonAssoc = Syntax.GetRules().NonAssocPrecs.contains(ParentPrec) || Syntax.Is(Inner, Role::RangeExpr) ||
			Syntax.Is(OperatorParent, Role::GenericLookalikeOperator) && ParentPrec == 10 && IsLeftOperand && // 比較演算子の優先順位
			Syntax.GetText(Syntax.GetFieldChild(OperatorParent, ChildRole::Operator)) == Syntax.GetRules().Operators.Greater &&
			Syntax.GetText(Syntax.GetFieldChild(Inner, ChildRole::Operator)) == Syntax.GetRules().Operators.Less &&
			HasTypeArgOpener(Syntax, Syntax.GetFieldChild(OperatorParent, ChildRole::Right), Memo);
			// Python の三項を置けない条件部（最後の被演算子以外）
			const bool IsConditionalOperand =
			Syntax.Is(OperatorParent, Role::ConditionalTailOnly) && Syntax.GetLastNamedChild(OperatorParent) != Operand;
			// Python の `and`，`or` は，被演算子の値を返す平坦な列として評価する
			// 左側のグループを平坦化すると，其の結果の真偽値化が１度減る為に保持する
			const NodeId Operator = Syntax.GetFieldChild(OperatorParent, ChildRole::Operator);
			const std::string_view Text = Syntax.GetLexemeOf(Operator);
			const bool IsLeftLogicalGroup = IsLeftOperand && Syntax.IsWord(Operator, Word::LogicalWord) &&
			(Text == Syntax.GetRules().Operators.LogicalAnd || Text == Syntax.GetRules().Operators.LogicalOr) &&
			Text == Syntax.GetLexemeOf(Syntax.GetFieldChild(Inner, ChildRole::Operator));
			ShouldKeep = IsNonAssoc || IsConditionalOperand || IsLeftLogicalGroup ||
			ParentPrec != 15 && (IsPower || Syntax.GetRules().RightAssocPrecs.contains(ParentPrec) ? IsLeftOperand : !IsLeftOperand); // 前置の優先順位以外の同格の結合
		}
		// 結合の弱い前置の語は，中身が原子でも後続の演算を被演算子へ取り込む
		const bool IsLowPrefix = Syntax.Is(OperatorParent, Role::LowKeywordPrec) && Syntax.Is(OperatorParent, Role::UnaryVal);
		// 言語固有の同格演算子・誤読・構文制約と逆側の結合を保つ括弧の保持の返戻
		return ShouldKeep || std::ranges::find(Syntax.GetRules().ProtectedPrecPairs, std::pair{ ParentPrec, InnerPrec }) !=
		Syntax.GetRules().ProtectedPrecPairs.end() || GetOppositePrecOf(Syntax, OperatorParent, IsLeftOperand && !IsLowPrefix) >
		(IsLowPrefix && ParentPrec < InnerPrec ? ParentPrec : InnerPrec);
	}

	/**
	 * 型の右端の共有要約の取得関数
	 * 括弧の除去で変わらない末端と関数型の通過だけを，未取得の経路に沿って子から合成する
	 * 初回の経路の長さ N に対し O(N)，取得済の参照は O(1)
	 * @param Syntax 構文モデル
	 * @param Node 型の根
	 * @param Memo 括弧の共有事実
	 * @return 右端と関数型の通過の要約
	 * @throws std::bad_alloc 経路又は要約のメモリーを確保出来ない場合
	 * @throws std::length_error 経路の要素数上限を超える場合
	 */
	template<class View> NormalizationFacts::TypeEdgeFact SyntaxNormalizer::GetTypeEdge(
		const View &Syntax,
		const NodeId Node,
		ParenScanMemo &Memo
	) {
		// 型の右端の経路の準備
		std::vector<NodeId> Path;
		NodeId Edge = Node;
		NormalizationFacts::TypeEdgeFact Result;
		while(true) {
			if(
				const std::unordered_map<NodeId, NormalizationFacts::TypeEdgeFact>::const_iterator Found = Memo.TypeEdges.find(Edge);
				Found != Memo.TypeEdges.end()
			) {
				ParenReading<View>::Note(Syntax, Edge, NormalizationFacts::ParenFactKind::TypeEdges);
				Result = Found->second;
				break;
			}
			const ParenReading<View> Read(Syntax, Edge, NormalizationFacts::ParenFactKind::TypeEdges);
			NodeId Next = NoNode;
			if(!Syntax.Is(Edge, Role::InferredType)) {
				Next = Syntax.Is(Edge, Role::GroupingTypeParen) ? GetTypeParenContent(Syntax, Edge) : GetRightEdgeChild(Syntax, Edge);
			}
			if(Next == NoNode) {
				Result.Edge = Edge;
				Memo.TypeEdges.emplace(Edge, Result);
				break;
			}
			Path.push_back(Edge);
			Edge = Next;
			Read.DependOn(Edge);
		}
		while(!Path.empty()) {
			const NodeId Parent = Path.back();
			const ParenReading<View> Read(Syntax, Parent, NormalizationFacts::ParenFactKind::TypeEdges);
			Path.pop_back();
			Result.HasCallable = Result.HasCallable || Syntax.Is(Parent, Role::CallableType);
			Memo.TypeEdges.emplace(Parent, Result);
		}
		// 合成した右端の返戻
		return Result;
	}

	/**
	 * 型を包む１ノードの冗長な括弧の除去の収集関数（整形仕様 6.2）
	 * 名前等の原子の型 (`(text)` / `(Int)?`) と，型の演算子の被演算子でない位置（アノテーション・別名・型引数・戻値の型）の型を包む括弧は冗長の為に外す
	 * 型の演算子の被演算子に置いた演算子を持つ型 (`(A | B)[]` / `(() -> Unit)?` / `&(dyn A + Send)`) は外すと結合が変わる為に保つ
	 * 中身が括弧だけの層 (`((A | B))[]`) は最も外の層を最も内側の中身で判断し，内側の層は判断に依らず外す
	 * 参照するノードと祖先の総数 N，テキストの総長 L に対し O(N + L)
	 * @param Syntax 構文モデル
	 * @param Node 括弧の型のノード
	 * @param Plan 書換の計画の格納先
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> void SyntaxNormalizer::CollectTypeParenSteps(
		const View &Syntax,
		const NodeId Node,
		RewritePlan &Plan
	) const {
		// 括弧の層と最も内側の型の取得
		const NodeId Parent = Syntax.GetParentOf(Node);
		NodeId Inner = GetTypeParenContent(Syntax, Node);
		// 型の括弧を外さない言語と，型１つを包む括弧でない型と，括弧が構文の Swift の関数の型の仮引数の並び (`(Int) -> Int`) の返戻
		if(
			!Syntax.Is(Node, Role::RemovableTypeParen) || Inner == NoNode ||
			Syntax.Is(Parent, Role::TupleParamFunctionType) && Syntax.GetNamedChild(Parent, 0) == Node
		) return;
		std::vector<NodeId> Layers { Node };
		while(Syntax.Is(Inner, Role::GroupingTypeParen)) {
			const NodeId Content = GetTypeParenContent(Syntax, Inner);
			if(Content == NoNode) break;
			Layers.push_back(Inner);
			Inner = Content;
		}
		bool IsOperand = false, ShouldKeep = false;
		if(Syntax.Is(Node, Role::AlgebraicTypeParen)) {
			// 制約付の `infer` の右端と，途中の関数型の共有
			const NormalizationFacts::TypeEdgeFact EdgeFact = GetTypeEdge(Syntax, Inner, Syntax.EditNormalizationFacts().Parens->Scan);
			const NodeId Edge = EdgeFact.Edge;
			bool IsReopened = EdgeFact.HasCallable;
			// 条件型の祖先の右端の追跡
			if(Syntax.Is(Edge, Role::InferredType) && Syntax.GetNamedChildCount(Edge) == 2) {
				const ParenAncestorBoundary Boundary = GetParenAncestorOf(Syntax, Node, ParenAncestorKind::TypeRightBoundary);
				const ParenAncestorBoundary Callable = GetParenAncestorOf(Syntax, Node, ParenAncestorKind::TypeRightCallable);
				IsReopened =
				IsReopened || Syntax.Is(Callable.Parent, Role::CallableType) && !Syntax.Is(Callable.Parent, Role::ConditionalType) &&
				Syntax.GetChild(Callable.Parent, Syntax.GetChildCount(Callable.Parent) - 1) == Callable.Child;
				if(Syntax.Is(Boundary.Parent, Role::ConditionalType)) {
					ShouldKeep = IsReopened && Syntax.GetFieldChild(Boundary.Parent, ChildRole::Right) == Boundary.Child;
				}
			}
		} else if(Syntax.Is(Node, Role::WrappedTypeItem)) {
			// 後続の暗黙のアンラップの `!` と型の `?` の区別（`?` は結合を争わず括弧を外せる）
			const NodeId Next = Syntax.GetNextSibling(Node);
			IsOperand = !Syntax.Is(Inner, Role::OptionalType) && (
				Syntax.Is(Parent, Role::ComposedTypeOperandHost) &&
				!(Syntax.Is(Parent, Role::ProtocolComposition) && Syntax.Is(Inner, Role::ProtocolComposition)) ||
				Syntax.IsTokenRole(Next, Role::ExclamationToken) || Syntax.IsTokenRole(Next, Role::QuestionToken)
			);
		} else if(Syntax.Is(Node, Role::ConversionTypeParen)) {
			// パーサーは参照外しの変換 `*(*T)(x)` を型 `*(*T)` への変換と読む為，ポインター型を遡った変換の型の括弧と看做す
			const NodeId Owner = GetParenAncestorOf(Syntax, Node, ParenAncestorKind::PtrType).Parent;
			// 型の変換の名前・並び・本体の型だけの括弧を外す
			ShouldKeep = Syntax.Is(Owner, Role::TypeConversion) && !Syntax.Is(Inner, Role::UnambiguousConversionType);
			// 向きの無いチャネルの受信専用の要素の括弧（`<-` の掛かる先を変えない）の保持
			IsOperand = Syntax.Is(Parent, Role::ChannelType) && Syntax.GetChildCount(Parent) == 2 &&
			Syntax.IsTokenRole(Syntax.GetFirstEdge(Inner).Leaf, Role::ChannelReceiveToken);
		}
		IsOperand = IsOperand || Syntax.Is(Parent, Role::NullableTypeOperandHost) || Syntax.Is(Parent, Role::BorrowedTypeOperandHost);
		// 結合を保てる時だけ最も外の層も外し，其の他は内側の層だけを外す
		NodeId CanonicalInner = Inner;
		while(Syntax.Is(CanonicalInner, Role::TypeCombination) && Syntax.GetChildCount(CanonicalInner) == 2) {
			const CanonicalForm *const Form = Syntax.GetFormOf(CanonicalInner, FormOperation::LeftAssociateBinary);
			const SyntaxFacts &Facts = Syntax.GetNode(CanonicalInner).Facts;
			if(
				!Form || Form->Cond != FormCond::BinaryChainWithOptionalLeft || Facts.Has(ConstraintKind::ContainsError) ||
				Facts.Has(ConstraintKind::Verbatim)
			) break;
			bool HasPreservedBoundary = false;
			for(const SemanticBoundary &Boundary : Facts.GetExtra().Boundaries.GetView()) {
				HasPreservedBoundary |= Boundary.Kind == BoundaryKind::Preserved;
			}
			if(HasPreservedBoundary) break;
			if(
				const FormPart *const Separator = Form->GetPartOf(FormPartRole::Separator);
				!Separator || Syntax.GetLexemeOf(Syntax.GetChild(CanonicalInner, 0)) != Separator->FixedLexeme
			) break;
			CanonicalInner = Syntax.GetChild(CanonicalInner, 1);
		}
		if(Syntax.Is(Node, Role::AlgebraicTypeParen)) {
			// 条件の左右とアロー関数の戻値では，後続を取る型の結付を保つ
			IsOperand = Syntax.Is(Parent, Role::ConditionalType) && (
				Syntax.GetFieldChild(Parent, ChildRole::Left) == Node ?
				Syntax.Is(CanonicalInner, Role::GreedyType) :
				Syntax.GetFieldChild(Parent, ChildRole::Right) == Node && Syntax.Is(CanonicalInner, Role::ConditionalType)
			) || Syntax.Is(Parent, Role::TypeAnnotation) && Syntax.Is(CanonicalInner, Role::GreedyType) &&
			Syntax.Is(Syntax.GetParentOf(Parent), Role::ArrowFunction);
			if(
				const KindDef *const OuterDef = Syntax.GetDefOf(Parent), *const InnerDef = Syntax.GetDefOf(CanonicalInner);
				OuterDef && InnerDef && OuterDef->TypeBinding.HasOperand
			) {
				const TypeBindingDef &Outer = OuterDef->TypeBinding, &Inside = InnerDef->TypeBinding;
				IsOperand = !Outer.OperandPrecedence || Outer.IsIndex && Syntax.GetNamedChild(Parent, 0) != Node ? false : !Inside.Precedence ?
				Syntax.Is(CanonicalInner, Role::TypeOperatorInner) :
				Inside.Precedence < Outer.OperandPrecedence || Outer.PreservesGrouping && Inside.Precedence == Outer.Precedence ||
				Outer.RequiresCallableGroup && Syntax.Is(CanonicalInner, Role::CallableType);
				// 型全体を置けても，後続の演算子を型の続きへ取り込ませない
				if(Outer.IsOpenTail) {
					const ParenAncestorBoundary Boundary = GetParenAncestorOf(Syntax, Parent, ParenAncestorKind::TypeRightBoundary);
					const NodeId Next = Syntax.GetNextSibling(Boundary.Child);
					ShouldKeep = ShouldKeep || Syntax.IsTokenRole(Next, Role::OpeningAngleLead) ||
					Syntax.GetRules().TypeContinuationTokens.contains(Syntax.GetLexemeOf(Next));
				}
			}
		}
		const bool ShouldKeepOuter = ShouldKeep || IsOperand && Syntax.Is(CanonicalInner, Role::TypeOperatorInner);
		for(size_t Layer = ShouldKeepOuter ? 1 : 0; Layer < Layers.size(); ++Layer) {
			Plan.Steps.push_back({ RewriteKind::Unwrap, Layers[Layer] });
			// Swift の組の型の要素のラッパーも外す（パーサーは括弧の無い型を要素で包まない）
			if(Syntax.Is(Layers[Layer], Role::WrappedTypeItem)) {
				Plan.Steps.push_back({ RewriteKind::Unwrap, Syntax.GetChild(Layers[Layer], 1) });
			}
		}
		// 終了
		return;
	}

	/**
	 * 組と照合の冗長なラッパーの収集関数
	 * 要素の数と配置先の役割から，組の値・代入対象・照合の結付を保つ表現へ揃える
	 * 対象の評価毎に現在の親を読み，祖先のラッパー除去を後続の対象へ反映する
	 * 参照するノードと祖先の総数 N，テキストの総長 L に対し O(N + L)
	 * @param Syntax 構文モデル
	 * @param Id 現在の規則が評価する１ノード
	 * @param Plan 書換の計画
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> void SyntaxNormalizer::CollectTupleNodeImpl(const View &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 書換の開始位置の保持
		const size_t FirstStep = Plan.Steps.size();
		// エラー領域の内側の場合の終了
		if(HasErrorNormalizationAncestor(GetParenModel(Syntax), Id)) return;
		const CanonicalForm *const Form = Syntax.GetFormOf(Id, FormOperation::UnwrapSeq);
		// ラッパーを外す形式の無いノードの終了
		if(!Form) return;
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
		// 括弧の組でない場合の終了
		if(
			Children.size() < 3 || !Syntax.IsTokenRole(Children.front(), Role::OpeningParenToken) || // 開括弧・中身・閉括弧の最低３部品
			!Syntax.IsTokenRole(Children.back(), Role::ClosingParenToken)
		) return;
		const NodeId Parent = Syntax.GetParentOf(Id), First = Syntax.GetNamedChild(Id, 0);
		const bool IsLeft = Syntax.GetFieldChild(Parent, ChildRole::Left) == Id;
		if(Children.size() == 3 && Syntax.Is(Id, Role::TuplePattern)) { // 要素が１つの括弧の３部品
			// 単純名のアノテーションの記録を抑えるラッパーと，`as` の結付を指定するラッパーを保つ
			// アノテーションの記録を抑える括弧を保つ場合の終了
			if(IsLeft && Syntax.GetFieldChild(Parent, ChildRole::Type) != NoNode && Syntax.Is(First, Role::Identifier)) return;
			NodeId Val = First;
			const NodeId Owner = GetParenAncestorOf(Syntax, Id, ParenAncestorKind::CasePattern).Parent;
			while(Syntax.Is(Val, Role::CasePattern)) Val = Syntax.GetNamedChild(Val, 0);
			if(Syntax.Is(Val, Role::AliasPattern) && (Syntax.Is(Owner, Role::AliasPattern) || Syntax.Is(Owner, Role::AlternativePattern))) {
				// 照合の結付を指定する括弧を保つ場合の終了
				return;
			}
			if(IsLeft && Syntax.GetFieldChild(Parent, ChildRole::Type) != NoNode && Syntax.Is(First, Role::TuplePattern)) {
				NodeId Inner = First;
				while(Syntax.Is(Inner, Role::TuplePattern) && Syntax.GetChildCount(Inner) == 3) { // 要素が１つの括弧の３部品
					Plan.Steps.push_back({ RewriteKind::Unwrap, Inner });
					Inner = Syntax.GetNamedChild(Inner, 0);
				}
				// 単純名のアノテーションの記録を抑える外層を保つ場合の終了
				if(Syntax.Is(Inner, Role::Identifier)) {
					UpdateParenAncestors(Syntax, Plan, FirstStep);
					// 外層のアノテーションの抑止を保つ事の終了
					return;
				}
			}
			Plan.Steps.push_back({ RewriteKind::Unwrap, Id });
			if(Syntax.Is(Parent, Role::CasePattern) && Syntax.Is(First, Role::CasePattern)) {
				Plan.Steps.push_back({ RewriteKind::Unwrap, First });
			}
			UpdateParenAncestors(Syntax, Plan, FirstStep);
			// 単一要素のラッパーの除去の終了
			return;
		}
		// 要素の形と配置先に依る括弧の必要性の判定
		bool HasRestricted = false;
		for(const NodeId Child : Children) {
			// 括弧無の展開は単純名だけが同じ子構造を持ち，演算・後置連鎖は展開の外へ結び直される
			HasRestricted = HasRestricted || Syntax.Is(Child, Role::NamedVal) || Syntax.Is(Child, Role::YieldVal) ||
			Syntax.Is(Child, Role::SeqExpansion) && !Syntax.Is(Syntax.GetNamedChild(Child, 0), Role::Identifier);
		}
		const bool IsReturn = Syntax.Is(Parent, Role::ReturnStmt) || Syntax.Is(Parent, Role::YieldVal);
		const bool IsSubscript =
		Syntax.Is(Parent, Role::Subscript) && Syntax.GetChildCount(Parent) == 4 && Syntax.GetChild(Parent, 0) != Id; // 受手・開括弧・添字・閉括弧の４部品
		const bool IsTarget = IsLeft && (
			Syntax.Is(Parent, Role::AssignmentExpr) || Syntax.Is(Parent, Role::CountedLoop) ||
			Syntax.Is(Parent, Role::ComprehensionIteration)
		);
		// 単一要素のタプルを文の単一の値と取り違えない為の括弧の保持
		// 括弧を要する要素又は配置先と，委譲する組の場合の終了
		if(
			const bool IsSingleStmt =
			Syntax.GetNamedChildCount(Id) == 1 && (Syntax.Is(Parent, Role::Module) || Syntax.Is(Parent, Role::LexicalBlock)),
			IsVal = Syntax.GetFieldChild(Parent, ChildRole::Right) == Id &&
			(Syntax.Is(Parent, Role::AssignmentExpr) || Syntax.Is(Parent, Role::CountedLoop));
			HasRestricted || IsSingleStmt || !(
				IsReturn || IsSubscript || IsTarget || IsVal || Syntax.Is(Parent, Role::DeleteStmt) || Syntax.Is(Parent, Role::Module) ||
				Syntax.Is(Parent, Role::LexicalBlock)
			) || Syntax.Is(Parent, Role::YieldVal) && Syntax.IsWord(Syntax.GetChild(Parent, 1), Word::Delegation)
		) return;
		// 添字の組の添字フィールドへの投影と値・対象の並びへの投影
		const AnchorTarget Before { First, false }, After { Syntax.GetLastNamedChild(Id), true };
		if(IsSubscript) {
			RewriteStep Assemble { RewriteKind::RebuildChildren, Parent };
			for(const NodeId Child : Syntax.GetChildrenOf(Parent)) {
				if(Child != Id) Assemble.EditInserted().Children.Add({ {}, false, {}, Syntax.GetNode(Child).Fields, Child });
				else for(size_t At = 1; At + 1 < Children.size(); ++At) {
					Assemble.EditInserted().Children.Add(
						{ {}, false, {}, Syntax.IsNamed(Children[At]) ? Syntax.GetNode(Id).Fields : 0, Children[At] }
					);
				}
			}
			Assemble.EditInserted().Src = Parent;
			Syntax.RemapGeneratedBoundaries(Assemble.EditInserted());
			Plan.Steps.push_back({ RewriteKind::Remove, Id, {}, { Id, Before, After, Before } });
			Plan.Steps.push_back(std::move(Assemble));
		} else {
			RewriteStep List { RewriteKind::Reshape, Id, {}, { NoNode, Before, After, Before } };
			const FormPartRole Ctx = IsTarget ?
			FormPartRole::Target :
			Syntax.Is(Parent, Role::Module) || Syntax.Is(Parent, Role::LexicalBlock) ? FormPartRole::Result : FormPartRole::Val;
			List.EditInserted() = FormNode(*Form, Ctx);
			List.EditInserted().Facts = Syntax.GetNode(Id).Facts;
			for(size_t At = 1; At + 1 < Children.size(); ++At) {
				List.EditInserted().Children.Add({ {}, false, {}, Syntax.GetNode(Children[At]).Fields, Children[At] });
			}
			Plan.Steps.push_back(std::move(List));
		}
		UpdateParenAncestors(Syntax, Plan, FirstStep);
		// 終了
		return;
	}

	/**
	 * 型の同値な連鎖１ノードの左結合の収集関数
	 * 同じ固定生成形式の連鎖だけを纏め，保護境界と項・アンカーの順を保つ
	 * 連鎖のノード数 N，境界数 B と障壁取得の費用 A に対し O(N + B + A)，通常側の同じ規則の評価で A はノード当り期待値償却 O(1)
	 * @param Syntax 現在の収集が読む構文
	 * @param Node `TypeCombination` の対象（内側の対象も前提を読む）
	 * @param Plan 左結合の構造とアンカー移譲の計画
	 * @throws FormatLimitExceeded 固定生成形式又は項の並びが不完全な場合
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> void SyntaxNormalizer::CollectTypeAssociationNodeStepImpl(
		const View &Syntax,
		const NodeId Node,
		RewritePlan &Plan
	) const {
		// 対象外又はエラー障壁が在る場合の終了
		if(HasErrorNormalizationAncestor(GetParenModel(Syntax), Node)) return;
		const CanonicalForm *const Form = Syntax.GetFormOf(Node, FormOperation::LeftAssociateBinary);
		// 対応する連鎖の生成形式が無い場合の終了
		if(!Form || Form->Cond != FormCond::BinaryChainWithOptionalLeft) return;
		const FormPart *const ResultPart = Form->GetPartOf(FormPartRole::Result),
		*const Left = Form->GetPartOf(FormPartRole::Left),
		*const Separator = Form->GetPartOf(FormPartRole::Separator),
		*const Right = Form->GetPartOf(FormPartRole::Right);
		if(!ResultPart || !Left || !Separator || !Right || Separator->FixedLexeme.empty()) {
			throw FormatLimitExceeded("a binary association form has missing parts", FailureReason::FormatterDefect);
		}
		// 同じ生成形式の二項又は左項省略形だけを連鎖へ取り込み，異なる演算と必須のラッパーは項として保つ
		const auto Arity = [&Syntax, ResultPart, Separator](const NodeId Part) -> uint32_t {
			// 左結合の生成形式の照合
			const CanonicalForm *const Found = Syntax.GetFormOf(Part, FormOperation::LeftAssociateBinary);
			// 左結合へ対応する生成形式を持たない事の返戻
			if(!Found || Found->Cond != FormCond::BinaryChainWithOptionalLeft) return 0;
			if(
				const FormPart *const Target = Found->GetPartOf(FormPartRole::Result),
				*const Operator = Found->GetPartOf(FormPartRole::Separator);
				!Target || !Operator || Target->Def != ResultPart->Def || Operator->FixedLexeme != Separator->FixedLexeme
			// 異なる連鎖の返戻
			) return 0;
			const SyntaxFacts &Facts = Syntax.GetNode(Part).Facts;
			// 書換不能な領域の返戻
			if(Facts.Has(ConstraintKind::ContainsError) || Facts.Has(ConstraintKind::Verbatim)) return 0;
			// 原文の間隙を保つ境界を持つ事の返戻
			for(const SemanticBoundary &Boundary : Facts.GetExtra().Boundaries.GetView()) if(Boundary.Kind == BoundaryKind::Preserved) {
				return 0;
			}
			const uint32_t Count = Syntax.GetChildCount(Part);
			// 形式が定める項数を持たない事の返戻
			if(Count != 2 && Count != 3) return 0; // 二項又は左項省略形の部品数
			const NodeId Token = Syntax.GetChild(Part, Count - 2);
			// 文法の固定トークンと，名前付の左右の項を持つ構造の項数の返戻
			return !Syntax.IsNamed(Token) && Syntax.GetLexemeOf(Token) == Separator->FixedLexeme &&
			Syntax.IsNamed(Syntax.GetChild(Part, Count - 1)) && (Count == 2 || Syntax.IsNamed(Syntax.GetChild(Part, 0))) ? Count - 1 : 0;
		};
		// 対応しない対象，又は外側が纏めて扱う内側の連鎖の場合の終了
		if(!Arity(Node) || Arity(Syntax.GetParentOf(Node))) return;
		// 型の結合ノードの部品と除去範囲を集める走査の状態
		struct Frame {
			NodeId Id;
			size_t Begin; // 此の部分木の最初の部品の位置
			uint32_t Next; // 次に調べる子の番号
		};
		// 除くノードのアンカーを移す部品の範囲
		struct RemovedRange {
			NodeId Id;
			size_t Begin; // アンカーの移譲先の最初の部品の位置
			size_t End; // アンカーの移譲先の最後の部品の直後の位置
		};
		std::vector<NodeId> Items, Unary;
		std::vector<Frame> Pending { { Node, 0, 0 } };
		std::vector<RemovedRange> Removed;
		bool HasRight = false, HasLeading = false;
		// 子の順を保つ深さ優先走査と，消えるノードのアンカーを移す部品の範囲の同時収集
		while(!Pending.empty()) {
			Frame &Cur = Pending.back();
			const uint32_t Count = Syntax.GetChildCount(Cur.Id);
			if(!Cur.Next) {
				HasRight = HasRight || Arity(Syntax.GetChild(Cur.Id, Count - 1));
				if(Count == 2) {
					HasLeading = true;
					Unary.push_back(Cur.Id);
					++Cur.Next;
				}
			}
			if(Cur.Next == Count) {
				if(Cur.Id != Node) Removed.push_back({ Cur.Id, Cur.Begin, Items.size() });
				if(Count == 2) Removed.push_back({ Syntax.GetChild(Cur.Id, 0), Cur.Begin, Cur.Begin + 1 });
				Pending.pop_back();
				continue;
			}
			if(const NodeId Child = Syntax.GetChild(Cur.Id, Cur.Next++); Arity(Child)) Pending.push_back({ Child, Items.size(), 0 });
			else Items.push_back(Child);
		}
		// 既に同じ左結合の正規形の場合の終了
		if(!HasRight && !HasLeading) return;
		// 左項省略形だけの連鎖は，項の識別子とアンカーを保ったラッパー除去へ対応する
		if(Items.size() == 1) {
			for(const NodeId Wrapper : Unary) Plan.Steps.push_back({ RewriteKind::Unwrap, Wrapper });
			// 単一項のラッパー除去を収集した場合の終了
			return;
		}
		if(!(Items.size() % 2)) {
			throw FormatLimitExceeded("a binary association chain has missing operands", FailureReason::FormatterDefect);
		}
		// 除くノードの先行・末尾・内部のアンカーの，移譲先の部品の範囲への移動
		for(const RemovedRange &Range : Removed) {
			const AnchorTarget Before { Items.at(Range.Begin), false };
			const AnchorTarget After = Syntax.IsNamed(Range.Id) ? AnchorTarget{ Items.at(Range.End - 1), true } : Before;
			Plan.Steps.push_back({ RewriteKind::Retarget, Range.Id, {}, { Range.Id, Before, After, Before } });
		}
		GeneratedNode Result { {}, false, {}, 0, Items.front() };
		for(size_t Idx = 1; Idx + 1 < Items.size(); Idx += 2) {
			GeneratedNode Combined = FormNode(*Form, FormPartRole::Result);
			Result.Fields = Syntax.GetFieldBit(Left->Field);
			// 初期化リストを介した成長中の部分木のコピーを避け，各子を直接移す
			Combined.Children.Reserve(3); // 左項・演算子・右項の３部品
			Combined.Children.Add(std::move(Result));
			Combined.Children.Add({ {}, false, {}, Syntax.GetFieldBit(Separator->Field), Items[Idx] });
			Combined.Children.Add({ {}, false, {}, Syntax.GetFieldBit(Right->Field), Items[Idx + 1] });
			Result = std::move(Combined);
		}
		const AnchorTarget Before { Items.front(), false };
		RewriteStep Step { RewriteKind::Reshape, Node, {}, { NoNode, Before, { Items.back(), true }, Before } };
		Step.EditInserted() = std::move(Result);
		Plan.Steps.push_back(std::move(Step));
		// 終了
		return;
	}

	/**
	 * 同じ保持判定で一括除去する括弧の層かの判定関数
	 * 直接の子の照会だけに限り O(1)
	 * @param Syntax 構文モデル
	 * @param Outer 外側の括弧
	 * @param Inner 内側の括弧
	 * @return 単一の値を包む直接の括弧の層なら真
	 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
	 */
	template<class View> bool SyntaxNormalizer::CanShareParenLayers(const View &Syntax, const NodeId Outer, const NodeId Inner) {
		// 中身を区切らない単一の値の括弧の層の返戻
		return Syntax.Is(Outer, Role::GroupingParen) && Syntax.Is(Inner, Role::GroupingParen) && Syntax.GetChildCount(Outer) == 3 && // 開括弧・中身・閉括弧の３部品
		Syntax.GetChildCount(Inner) == 3 && Syntax.GetNamedChildCount(Outer) == 1 && Syntax.GetNamedChildCount(Inner) == 1; // 開括弧・中身・閉括弧の３部品
	}

	/**
	 * １ノードの冗長な括弧の除去の収集関数（整形仕様 6.2）
	 * 保護されて居ない括弧は最も外の層の保持を判断し，内側の冗長な層を外す
	 * エラー領域の中と，エラーを含む括弧・エラー領域に接する括弧は保つ
	 * 通常側では，同じ規則の評価で優先順位と祖先の判定を共有する
	 * 判定対象のノード数 N，祖先深度 H，テキスト総長 L に対し期待値 O(N H + N + L)
	 * @param Syntax 構文モデル
	 * @param Id 現在の規則が評価する１ノード
	 * @param Plan 書換の計画の格納先
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> void SyntaxNormalizer::CollectParenNodeImpl(const View &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 直接重なる層を最外の括弧の１度の収集で扱う場合の終了
		if(CanShareParenLayers(Syntax, Syntax.GetParentOf(Id), Id)) return;
		const size_t FirstStep = Plan.Steps.size();
		// 祖先とトークンの判定結果の控え
		#if defined(ShaveFormatRefFacts)
		Syntax.EditNormalizationFacts().Parens.reset();
		#endif
		PrepareParenAncestors(Syntax);
		ParenCtx &Shared = *Syntax.EditNormalizationFacts().Parens;
		std::unordered_map<NodeId, int> &Memo = Shared.Prec;
		std::unordered_map<NodeId, bool> &UnnamedAncestors = Shared.UnnamedAncestors;
		// エラーを含む括弧と，エラー領域に接して原文の間隙を保つ括弧か（整形仕様 5.4）
		const auto IsProtected = [&Syntax](const NodeId Paren) -> bool {
			// 括弧と隣接するエラー領域の照合
			const NodeId Parent = Syntax.GetParentOf(Paren);
			const uint32_t Idx = Syntax.GetNode(Paren).Idx;
			for(const uint32_t Boundary : { Idx, Idx + 1 }) {
				// 原文の間隙を保つ境界に接する事の返戻
				if(
					const SemanticBoundary *const Found = Syntax.GetNode(Parent).Facts.GetBoundaryBefore(Boundary);
					Found && Found->Kind == BoundaryKind::Preserved
				) return true;
			}
			// エラーを含むかの返戻
			return Syntax.GetNode(Paren).Facts.Has(ConstraintKind::ContainsError);
		};
		// エラー領域の内側の場合の終了
		if(HasErrorNormalizationAncestor(GetParenModel(Syntax), Id)) return;
		// 括弧候補の祖先と制御構文の見出の判定
		std::vector<NodeId> Path;
		NodeId Up = Syntax.GetParentOf(Id);
		while(Up != NoNode && !UnnamedAncestors.contains(Up)) {
			const ParenReading<View> Read(Syntax, Up, NormalizationFacts::ParenFactKind::UnnamedAncestors);
			Path.push_back(Up);
			Up = Syntax.GetParentOf(Up);
			Read.DependOn(Up);
		}
		bool HasUnnamedAncestor = Up != NoNode && UnnamedAncestors.at(Up);
		for(std::vector<NodeId>::const_reverse_iterator It = Path.rbegin(); It != Path.rend(); ++It) {
			const ParenReading<View> Read(Syntax, *It, NormalizationFacts::ParenFactKind::UnnamedAncestors);
			HasUnnamedAncestor |= *It != Syntax.GetRoot() && !Syntax.IsNamed(*It);
			UnnamedAncestors.emplace(*It, HasUnnamedAncestor);
		}
		// 名前の無いノードと其の内側の場合の終了
		if(HasUnnamedAncestor || Id != Syntax.GetRoot() && !Syntax.IsNamed(Id)) return;
		// Swift の１要素の照合の括弧の除去（見出はパーサーが読める束縛・列挙の場合だけ）
		if(Syntax.Is(Id, Role::RemovablePatternParen) && !IsProtected(Id)) {
			const std::span<const NodeId> Kids = Syntax.GetChildrenOf(Id);
			RewriteStep Assemble { RewriteKind::RebuildChildren, Id }, Removal { RewriteKind::RemoveSiblings, Id };
			for(size_t Idx = 0; Idx < Kids.size(); ++Idx) {
				const NodeId Open = Kids[Idx], Pattern = Idx + 1 < Kids.size() ? Kids[Idx + 1] : NoNode;
				const NodeId Close = Idx + 2 < Kids.size() ? Kids[Idx + 2] : NoNode, Lead = Syntax.GetChild(Pattern, 0);
				const bool IsWrapped = Syntax.IsTokenRole(Open, Role::OpeningParenToken) && Syntax.Is(Pattern, Role::Pattern) &&
				Syntax.IsTokenRole(Close, Role::ClosingParenToken);
				if(IsWrapped && Syntax.Is(Id, Role::Pattern)) {
					if(Kids.size() == 3) Plan.Steps.push_back({ RewriteKind::Unwrap, Id }); // 開括弧・中身・閉括弧の３部品
					break;
				}
				if(
					IsWrapped && Idx && Syntax.IsWord(Kids[Idx - 1], Word::Case) && Lead != NoNode &&
					(Syntax.IsNamed(Lead) ? Syntax.Is(Lead, Role::ValBindingPattern) : Syntax.IsTokenRole(Lead, Role::DotToken))
				) {
					// 見出の子列を元の順に組み立て，照合のラッパーだけを纏めて除く
					const std::span<const NodeId> Parts = Syntax.GetChildrenOf(Pattern);
					const AnchorTarget Before { Parts.front(), false }, After { Parts.back(), true };
					Removal.EditExtra().RemovedSiblings.push_back({ Open, Before, Before, Before });
					Removal.EditExtra().RemovedSiblings.push_back({ Pattern, Before, After, Before });
					Removal.EditExtra().RemovedSiblings.push_back({ Close, After, After, After });
					for(const NodeId Part : Parts) {
						const uint64_t Fields = Syntax.GetNode(Part).Fields;
						Assemble.EditInserted().Children.Add({ {}, false, {}, Fields ? Fields : Syntax.GetNode(Open).Fields, Part });
					}
					Idx += 2;
				} else Assemble.EditInserted().Children.Add({ {}, false, {}, Syntax.GetNode(Open).Fields, Open });
			}
			if(!Removal.GetExtra().RemovedSiblings.empty()) {
				Assemble.EditInserted().Src = Id;
				Syntax.RemapGeneratedBoundaries(Assemble.EditInserted());
				// 展開する照合の中の隣接境界を，見出の既存の境界と出力順に合成
				const std::span<const SemanticBoundary> Outer = Assemble.GetInserted().Facts.GetExtra().Boundaries.GetView();
				std::vector<SemanticBoundary> Boundaries;
				size_t NextBoundary = 0;
				const GeneratedChildren &Children = Assemble.GetInserted().Children;
				for(uint32_t At = 0; At <= Children.GetSize(); ++At) {
					while(NextBoundary < Outer.size() && Outer[NextBoundary].Before == At) Boundaries.push_back(Outer[NextBoundary++]);
					if(!At || At == Children.GetSize()) continue;
					const SyntaxNode &Left = Syntax.GetNode(Children[At - 1].Existing), &Right = Syntax.GetNode(Children[At].Existing);
					if(Left.Parent == Id || Left.Parent != Right.Parent || Left.Idx + 1 != Right.Idx) continue;
					if(const SemanticBoundary *const Found = Syntax.GetNode(Right.Parent).Facts.GetBoundaryBefore(Right.Idx)) {
						Boundaries.push_back(*Found);
						Boundaries.back().Before = At;
					}
				}
				Assemble.EditInserted().Facts.EditExtra().Boundaries = SemanticBoundaryList(std::move(Boundaries));
				Plan.Steps.push_back(std::move(Removal));
				Plan.Steps.push_back(std::move(Assemble));
			}
		}
		// Swift の前置の演算子を呼出と読んだ括弧の除去（強く結合し，記号・`.` で始まらず，後続を取り込む `try`，`await` の式でない値だけを前置の式へ組み直す）
		if(const NodeId Args = GetPrefixCallArgs(Syntax, Id); Args != NoNode) {
			const NodeId Operator = Syntax.GetChild(Id, 0), Arg = Syntax.GetNamedChild(Args, 0);
			const NodeId Val = Syntax.GetChildCount(Arg) == 1 ? Syntax.GetNamedChild(Arg, 0) : NoNode;
			if(
				const int ValPrec = Val == NoNode ? 0 : GetOperatorPrec(Syntax, Val, Memo);
				(!Syntax.IsNamed(Operator) || Syntax.Is(Operator, Role::ExclamationMark)) && !IsProtected(Id) && Val != NoNode &&
				Syntax.GetNamedChildCount(Args) == 1 && Syntax.GetChildCount(Args) == 3 && // 実引数１つと括弧の３部品
				(ValPrec ? ValPrec > 14 : !Syntax.Is(Val, Role::InfixOperator)) && // 累乗より強い優先順位
				!Syntax.GetRules().CanFuseOperatorChar(Syntax.GetFirstChar(Val)) &&
				!Syntax.IsEdgeCharRole(Syntax.GetFirstEdge(Val), Role::MemberAccessLead) && !Syntax.Is(Val, Role::AwaitTryCastExpr)
			) {
				// 括弧のアンカーの値の前後への移動と，其の他のラッパーのアンカーの値への移動
				const AnchorTarget Before { Val, false }, After { Val, true };
				const NodeId Open = Syntax.GetChild(Args, 0), Close = Syntax.GetChild(Args, 2);
				Plan.Steps.push_back({ RewriteKind::Remove, Open, {}, { Open, Before, Before, Before } });
				Plan.Steps.push_back({ RewriteKind::Remove, Close, {}, { Close, After, After, After } });
				RewriteStep Prefix { RewriteKind::Reshape, Id, {}, { NoNode, Before, After, Before } };
				Prefix.EditInserted() = { {}, true };
				Prefix.EditInserted().Def = Syntax.GetRules().PrefixExprDef;
				Prefix.EditInserted().Children.Add({ {}, false, {}, Syntax.GetFieldBit(ChildRole::Operator), Operator });
				Prefix.EditInserted().Children.Add({ {}, false, {}, Syntax.GetFieldBit(ChildRole::Target), Val });
				Plan.Steps.push_back(std::move(Prefix));
			}
		}
		if(Syntax.Is(Id, Role::GroupingParen) && Syntax.GetParentOf(Id) != NoNode) {
			std::vector<NodeId> Layers { Id };
			// 括弧の中身（C# の `this` 等の無名の語１つも中身とし，値を持たない埋込コードの境界だけなら無とする）
			NodeId Inner = Syntax.GetNamedChildCount(Id) == 1 ?
			Syntax.GetNamedChild(Id, 0) :
			Syntax.Is(Id, Role::ValParens) && Syntax.GetChildCount(Id) == 3 ? Syntax.GetChild(Id, 1) : NoNode; // 開括弧・中身・閉括弧の３部品
			while(CanShareParenLayers(Syntax, Layers.back(), Inner)) {
				Layers.push_back(Inner);
				Inner = Syntax.GetNamedChild(Inner, 0);
			}
			if(Syntax.Is(Inner, Role::CodeBoundary)) Inner = NoNode;
			const bool IsBroken = IsProtected(Id);
			// 括弧の保持と境界の記録が読む同じ所有者を１度だけ求める
			const NodeId ControlOwner = IsBroken || Inner == NoNode ? NoNode : GetControlValParenOwner(Syntax, Id, Inner);
			const bool ShouldKeepOuter =
			IsBroken || Inner == NoNode || ShouldPreserveExprParen(Syntax, Id, Inner, ControlOwner, Memo, Shared.Angles, Shared.Scan);
			// 語への密着で実引数の区切又は式１つの括弧へ読み替える事を防ぐ境界（構造と子の順は保つ）
			if(const bool IsGroup = !IsBroken && NeedsGroupSpace(Syntax, Id); IsGroup || ControlOwner != NoNode) {
				const NodeId Operand = IsGroup ? Id : Syntax.GetParentOf(Id), Owner = Syntax.GetParentOf(Operand);
				const uint32_t Idx = Syntax.GetNode(Operand).Idx;
				if(
					const SemanticBoundary *const Boundary = Syntax.GetNode(Owner).Facts.GetBoundaryBefore(Idx);
					!Boundary || Boundary->Kind != BoundaryKind::RequiredSpace && Boundary->Kind != BoundaryKind::Preserved
				) {
					RewriteStep Space { RewriteKind::Move, Operand };
					Space.Dst = Owner;
					Space.Idx = Idx;
					Space.EditExtra().RecordedBoundary = SemanticBoundary{ Idx, BoundaryKind::RequiredSpace };
					Plan.Steps.push_back(std::move(Space));
				}
			}
			// 必須の区切の内側で解析対象のリテラルを包む場合だけ，値のラッパーも１対保持
			size_t KeptLayers = ShouldKeepOuter ? 1 : 0;
			if(
				const NodeId Owner = Syntax.GetParentOf(Id);
				Layers.size() > 1 && IsDirectlyAnalyzedBoolLiteral(Syntax, Inner) && (
					Syntax.Is(Owner, Role::TruthCondHost) && !Syntax.Is(Owner, Role::CountedLoop) &&
					Syntax.GetFieldChild(Owner, ChildRole::Cond) == Id ||
					Syntax.Is(Owner, Role::SwitchStmt) && Syntax.GetFieldChild(Owner, ChildRole::Val) == Id && Syntax.IsWord(Inner, Word::True)
				)
			) KeptLayers = 2;
			for(size_t Layer = KeptLayers; !IsBroken && Layer < Layers.size(); ++Layer) {
				Plan.Steps.push_back({ RewriteKind::Unwrap, Layers[Layer] });
			}
		} else if(Syntax.Is(Id, Role::GroupingTypeParen) && Syntax.GetParentOf(Id) != NoNode && !IsProtected(Id)) {
			CollectTypeParenSteps(Syntax, Id, Plan);
		}
		UpdateParenAncestors(Syntax, Plan, FirstStep);
		// 終了
		return;
	}

	/**
	 * 前置の演算子１ノードの被演算子のラッパーの収集関数
	 * 先頭の記号が１トークンへ融合する場合だけ包み，外のアンカーを括弧の外へ移す
	 * 被演算子の左端の深度 D と障壁取得の費用 A に対し O(D + A)，通常側の同じ規則の評価で A はノード当り期待値償却 O(1)
	 * @param Syntax 現在の収集が読む構文
	 * @param Id `UnaryPreOrUpdate` の対象
	 * @param Plan ラッパーとアンカーの移譲の計画
	 * @throws FormatLimitExceeded 固定生成形式が不足した場合
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> void SyntaxNormalizer::CollectFusedPrefixNodeStepImpl(
		const View &Syntax,
		const NodeId Id,
		RewritePlan &Plan
	) const {
		// 対象外又はエラー障壁が在る場合の終了
		if(HasErrorNormalizationAncestor(GetParenModel(Syntax), Id)) return;
		const NodeId Operator = Syntax.GetChild(Id, 0), Operand = Syntax.GetChild(Id, 1);
		// 記号の融合が起きない場合と，被演算子が保護領域を含み包むとエラーの前後のトークンを変える場合の終了（整形仕様 5.4）
		if(
			Operator == NoNode || Syntax.IsNamed(Operator) || !Syntax.IsNamed(Operand) ||
			HasProtectedRegionIn(GetParenModel(Syntax), Operand) ||
			!HasPrefixOperatorFusion(Syntax.GetRules(), Syntax.GetLastChar(Operator), Syntax.GetFirstChar(Operand))
		) return;
		RewriteStep Wrap { RewriteKind::Wrap, Operand };
		Wrap.EditInserted() = {
			{},
			true,
			{
				{ Generation::GetGeneratedFixed(GetParenModel(Syntax), FormOperation::GeneratedLexemes, FormPartRole::CallOpen) },
				{ {}, false, {}, {}, Operand },
				{ Generation::GetGeneratedFixed(GetParenModel(Syntax), FormOperation::GeneratedLexemes, FormPartRole::CallClose) }
			}
		};
		Wrap.EditInserted().Def = Syntax.GetRules().ExprParenDef;
		Wrap.Boundary = BoundaryKind::Glued;
		// 包んだ被演算子の外のアンカーの括弧の外への移動
		Wrap.Transfer.From = Operand;
		Plan.Steps.push_back(std::move(Wrap));
		// 終了
		return;
	}

	/**
	 * 読取の登録状態に応じた収集の開始関数
	 * 登録前は構文モデルを直接読み，登録後も同じ収集処理を使う
	 * 収集処理の費用 Q に対し O(1 + Q)
	 * @param Syntax 構文モデル
	 * @param Id 対象のノード
	 * @param Plan 書換の計画
	 * @throws std::bad_alloc 収集のメモリーを確保出来ない場合
	 * @throws std::length_error 収集の要素数上限を超える場合
	 * @throws std::out_of_range 収集するノードが範囲外の場合
	 */
	void SyntaxNormalizer::CollectTupleNode(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 登録前の読取にはラッパーと照会範囲の開始・終了を持たせない
		if(Syntax.EditNormalizationFacts().Parens && Syntax.EditNormalizationFacts().Parens->IsTracking) {
			CollectTupleNodeImpl(SyntaxModel::ParenView(Syntax), Id, Plan);
		} else CollectTupleNodeImpl(Syntax, Id, Plan);
		// 終了
		return;
	}

	/**
	 * 読取の登録状態に応じた収集の開始関数
	 * 登録前は構文モデルを直接読み，登録後も同じ収集処理を使う
	 * 収集処理の費用 Q に対し O(1 + Q)
	 * @param Syntax 構文モデル
	 * @param Node 対象のノード
	 * @param Plan 書換の計画
	 * @throws std::bad_alloc 収集のメモリーを確保出来ない場合
	 * @throws std::length_error 収集の要素数上限を超える場合
	 * @throws std::out_of_range 収集するノードが範囲外の場合
	 */
	void SyntaxNormalizer::CollectTypeAssociationNodeStep(const SyntaxModel &Syntax, const NodeId Node, RewritePlan &Plan) const {
		// 登録前の読取にはラッパーと照会範囲の開始・終了を持たせない
		if(Syntax.EditNormalizationFacts().Parens && Syntax.EditNormalizationFacts().Parens->IsTracking) {
			CollectTypeAssociationNodeStepImpl(SyntaxModel::ParenView(Syntax), Node, Plan);
		} else CollectTypeAssociationNodeStepImpl(Syntax, Node, Plan);
		// 終了
		return;
	}

	/**
	 * 読取の登録状態に応じた収集の開始関数
	 * 登録前は構文モデルを直接読み，登録後も同じ収集処理を使う
	 * 収集処理の費用 Q に対し O(1 + Q)
	 * @param Syntax 構文モデル
	 * @param Id 対象のノード
	 * @param Plan 書換の計画
	 * @throws std::bad_alloc 収集のメモリーを確保出来ない場合
	 * @throws std::length_error 収集の要素数上限を超える場合
	 * @throws std::out_of_range 収集するノードが範囲外の場合
	 */
	void SyntaxNormalizer::CollectParenNode(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 登録前の読取にはラッパーと照会範囲の開始・終了を持たせない
		if(Syntax.EditNormalizationFacts().Parens && Syntax.EditNormalizationFacts().Parens->IsTracking) {
			CollectParenNodeImpl(SyntaxModel::ParenView(Syntax), Id, Plan);
		} else CollectParenNodeImpl(Syntax, Id, Plan);
		// 終了
		return;
	}

	/**
	 * 読取の登録状態に応じた収集の開始関数
	 * 登録前は構文モデルを直接読み，登録後も同じ収集処理を使う
	 * 収集処理の費用 Q に対し O(1 + Q)
	 * @param Syntax 構文モデル
	 * @param Id 対象のノード
	 * @param Plan 書換の計画
	 * @throws std::bad_alloc 収集のメモリーを確保出来ない場合
	 * @throws std::length_error 収集の要素数上限を超える場合
	 * @throws std::out_of_range 収集するノードが範囲外の場合
	 */
	void SyntaxNormalizer::CollectFusedPrefixNodeStep(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 登録前の読取にはラッパーと照会範囲の開始・終了を持たせない
		if(Syntax.EditNormalizationFacts().Parens && Syntax.EditNormalizationFacts().Parens->IsTracking) {
			CollectFusedPrefixNodeStepImpl(SyntaxModel::ParenView(Syntax), Id, Plan);
		} else CollectFusedPrefixNodeStepImpl(Syntax, Id, Plan);
		// 終了
		return;
	}

	// 括弧の規則の外の翻訳単位が構文モデルで呼ぶ判定の具体化
	template uint8_t SyntaxNormalizer::GetBareSlot<SyntaxModel>(const SyntaxModel &Syntax, const NodeId Node) const;

	template NodeId SyntaxNormalizer::GetControlValParenOwner<SyntaxModel>(
		const SyntaxModel &Syntax,
		const NodeId Paren,
		const NodeId Inner
	);

	template SyntaxNormalizer::ParenAncestorBoundary SyntaxNormalizer::FindParenAncestor<SyntaxModel>(
		const SyntaxModel &Syntax,
		NodeId Node,
		const ParenAncestorKind Kind
	) const;

	template SyntaxNormalizer::ParenAncestorBoundary SyntaxNormalizer::GetParenAncestorOf<SyntaxModel>(
		const SyntaxModel &Syntax,
		const NodeId Node,
		const ParenAncestorKind Kind
	) const;

	template bool SyntaxNormalizer::IsControlValArg<SyntaxModel>(const SyntaxModel &Syntax, const NodeId Node);

	template bool SyntaxNormalizer::ShouldWrapArg<SyntaxModel>(
		const SyntaxModel &Syntax,
		const NodeId Node,
		const bool HasDelimiter
	);

	template void SyntaxNormalizer::PrepareParenAncestors<SyntaxModel>(const SyntaxModel &Syntax) const;
	template int SyntaxNormalizer::GetDirectOperatorPrec<SyntaxModel>(const SyntaxModel &Syntax, const NodeId Node);
} // namespace Core
