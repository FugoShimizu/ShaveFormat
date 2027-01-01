#include "SyntaxNormalizer.hpp"
#include "../Util/FormatLimitExceeded.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Core {
	namespace {
		/**
		 * 型の末尾の語が後続の名前を述語へ取り込むかの判定関数（整形仕様 6.4.6）
		 * O(1)
		 * @param Syntax 構文モデル又は其の照会の記録
		 * @param Tail 型の末尾の語
		 * @param Next 後続のトークン
		 * @return 修飾の無い型名が後続の名前を取れば `true`
		 * @throws std::bad_alloc 照会の依存のメモリーを確保出来ない場合
		 */
		template<class View> bool TakesAssertionName(const View &Syntax, const NodeId Tail, const NodeId Next) {
			// 型名と後続の名前の組の判定結果の返戻
			return Next != NoNode && Syntax.IsWord(Tail, Word::AssertionLeadType) && Syntax.Is(Tail, Role::TypeName) &&
			!Syntax.IsTokenRole(Syntax.GetPrevSibling(Tail), Role::DotToken) &&
			Syntax.GetRules().IsFusionNameStart(Syntax.GetFirstChar(Next));
		}

		/**
		 * 括弧を外すと，型の別名の右辺の先頭の型名が，処理系が定める型を示す語と読まれるかの判定関数（整形仕様 6.4.6）
		 * 括弧から右辺迄の祖先の数 D に対し O(D)
		 * @param Syntax 構文モデル又は其の照会の記録
		 * @param Node 括弧の型のノード
		 * @param Inner 括弧の中の型
		 * @return 限定名でない其の型名が右辺の先頭に出れば `true`
		 * @throws std::bad_alloc 照会の依存のメモリーを確保出来ない場合
		 */
		template<class View> bool LeadsAliasWithTypeWord(const View &Syntax, NodeId Node, const NodeId Inner) {
			// 中の型の先頭の語の取得
			const NodeId Lead = Syntax.GetFirstEdge(Inner).Leaf;
			// 語と読まれない型名か限定名の場合の返戻
			if(!Syntax.IsWord(Lead, Word::AliasLeadType) || Syntax.IsTokenRole(Syntax.GetNextSibling(Lead), Role::DotToken)) return false;
			// 括弧と先頭の記号だけを前に置く祖先の追跡
			NodeId Parent = Syntax.GetParentOf(Node);
			while(
				Syntax.GetChild(Parent, 0) == Node ||
				(Syntax.Is(Parent, Role::GroupingTypeParen) || Syntax.Is(Parent, Role::TypeCombination)) &&
				Syntax.GetNamedChild(Parent, 0) == Node
			) {
				Node = Parent;
				Parent = Syntax.GetParentOf(Node);
			}
			// 型の別名の右辺かの返戻
			return Syntax.Is(Parent, Role::KeywordLeadAlias) && Syntax.GetFieldChild(Parent, ChildRole::Val) == Node;
		}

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

	// 透過する括弧だけを書き換える間は照会の登録を持たない範囲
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
	};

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
						Syntax.IsTokenRole(Syntax.Is(Child, Role::NavigationSuffix) ? Syntax.GetChild(Child, 0) : Child, Role::OptionalAccessToken);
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
	 * 単一のノードから確定する演算子の優先順位の取得関数
	 * 比較・後置・前置・名前付の中置の役割と，演算子の表に在る名前の無い子のトークンで決める（被演算子の優先順位は辿らない）
	 * 直接の子の数 C，呼出先の修飾名の段数 H とテキスト総長 L に対し期待値 O(C + H + L)，トークンを控えたノードの再照会は期待値 O(H + L)
	 * @param Syntax 構文モデル
	 * @param Node 優先順位を取得するノード
	 * @param TokenPrecs 名前の無い子のトークンで決めた優先順位の控え（控えない照会では `nullptr`）
	 * @return 優先順位（演算子を持たなければ０）
	 * @throws std::bad_alloc 控えのメモリーを確保出来ない場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> int SyntaxNormalizer::GetDirectOperatorPrec(
		const View &Syntax,
		const NodeId Node,
		std::unordered_map<NodeId, int> *const TokenPrecs
	) {
		// 比較のテキストを持つ中置の演算子の優先順位の返戻
		if(
			Syntax.Is(Node, Role::CmpInfix) &&
			Syntax.GetRules().CmpOperators.contains(Syntax.GetText(Syntax.GetFieldChild(Node, ChildRole::Operator)))
		) return 7; // 比較演算子の優先順位
		// 波括弧で閉じる Kotlin，Swift のラムダの後置の優先順位の返戻
		if(Syntax.Is(Node, Role::LambdaLiteral)) return 17; // 後置の優先順位
		// 前置単項（型アサーション，Swift の片側だけの範囲 `..<n` と前置の増減 `++x` を含む）の優先順位の返戻
		if(
			Syntax.Is(Node, Role::PrefixUnary) || Syntax.Is(Node, Role::RangeWithoutStart) ||
			Syntax.Is(Node, Role::TypeAssertion) && Syntax.Is(Syntax.GetChild(Node, 0), Role::AngleBracketList) ||
			Syntax.Is(Node, Role::UpdateExpr) && !Syntax.IsNamed(Syntax.GetChild(Node, 0))
		) return 16; // 前置の優先順位
		// 後置（Swift の片側だけの範囲 `n...` を含む）の優先順位の返戻
		if(Syntax.Is(Node, Role::PostfixOrUpdateExpr) || Syntax.Is(Node, Role::RangeWithoutEnd)) return 17; // 後置の優先順位
		if(Syntax.Is(Node, Role::SwitchWithPrec)) {
			// C# の呼出の後置の優先順位の返戻
			if(Syntax.Is(Node, Role::InvocationExpr)) return 17; // 呼出の優先順位
			// C# の `switch` 式と `with` 式の優先順位の返戻
			if(Syntax.Is(Node, Role::SwitchOrWithExpr)) return 14; // 値を持つ制御式の優先順位
		}
		if(Syntax.Is(Node, Role::KeywordExprPrec)) {
			// `await` の前置単項の優先順位の返戻
			if(Syntax.Is(Node, Role::AwaitVal)) return 16; // 待機式の優先順位
			// 後置のメンバーの参照・呼出の優先順位（`(a + b)(c)` の被呼出式の括弧を保護）の返戻
			if(Syntax.Is(Node, Role::CallAttributeOrSubscript)) return 17; // 後置の優先順位
			// トークン表に無い三項の優先順位の返戻
			if(Syntax.Is(Node, Role::ConditionalExpr)) return 2;
			// `not` の比較より下で `and` より上の優先順位（`not (a and b)` / `(not a) == b` の括弧を保持する）の返戻
			if(Syntax.Is(Node, Role::LogicalNegation)) return 6; // 論理否定の優先順位
		}
		// Kotlin の中置関数の優先順位（利用者が順位を定める Swift は対象外）の返戻
		if(Syntax.Is(Node, Role::NamedInfixCall)) return 10; // 名前付中置関数の優先順位
		// Swift の `as` / `as?` / `is` の優先順位（`CastingPrecedence` は `nil` 合体と範囲の間）の返戻
		if(Syntax.Is(Node, Role::ComposedTypeCast)) return 9; // 型変換・型検査の優先順位
		// Ruby のメソッド呼出での受手の二項式保護用の後置の優先順位の返戻
		if(Syntax.Is(Node, Role::CommandCall)) return 17; // メソッド呼出の優先順位
		// 比較とも読める型引数が呼出の外へ現す優先順位の返戻
		if(Syntax.Is(Node, Role::CallExpr) && Syntax.GetNode(Node).Facts.GetExtra().ExposedPrec < RareSyntaxFacts::AtomPrec) {
			return Syntax.GetNode(Node).Facts.GetExtra().ExposedPrec;
		}
		// 名前の無い子のトークンは透過する括弧の追加・除去で変わらない為，並びの要素の括弧を外す度に全ての子を読み直さない
		if(TokenPrecs) {
			if(const std::unordered_map<NodeId, int>::const_iterator Known = TokenPrecs->find(Node); Known != TokenPrecs->end()) {
				ParenReading<View>::Note(Syntax, Node, NormalizationFacts::ParenFactKind::OperatorTokens);
				// 同じ子の並びで確定した優先順位の返戻
				return Known->second;
			}
		}
		const ParenReading<View> Read(Syntax, Node, NormalizationFacts::ParenFactKind::OperatorTokens);
		// デコレーターを導く記号は式の演算子でない為，優先順位無の返戻
		if(Syntax.Is(Node, Role::DeclDecorator)) return 0;
		const SyntaxRules &Rules = Syntax.GetRules();
		int Result = 0;
		for(const NodeId Child : Syntax.GetChildrenOf(Node)) {
			if(Syntax.IsNamed(Child)) continue;
			const std::string_view Operator = Syntax.GetLexemeOf(Child);
			const std::unordered_map<std::string_view, int>::const_iterator Found = Rules.OperatorPrec.find(Operator);
			if(Found == Rules.OperatorPrec.end()) continue;
			// 反復の見出は，反復対象の文法が許す最弱の優先順位とする
			const bool IsIteration = Syntax.Is(Node, Role::IterationHeader) && !Rules.AssignmentOperators.contains(Operator);
			const int IterationPrec = Syntax.Is(Node, Role::ComprehensionIteration) ? 3 : 1; // 内包表記と通常の反復の最弱の優先順位
			Result = IsIteration ? IterationPrec : Found->second;
			break;
		}
		if(TokenPrecs) TokenPrecs->emplace(Node, Result);
		// トークンで決めた優先順位の返戻
		return Result;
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
		enum class Phase : uint8_t {Enter, Prefix, Assertion, Complete}; // 式の優先順位を調べる段階の遷移順
		// 式の優先順位の評価の状態
		struct Frame {
			NodeId Node;
			NodeId Operand = NoNode;
			std::vector<NodeId> Chain{}; // 同じ結果を共有するアサーションの連鎖
			Phase State = Phase::Enter;
		};
		// ネストの式と後置のアサーションを段階毎に評価
		std::vector<Frame> Pending{{OperatorNode}};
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
					Syntax.Is(Node, Role::TypeColonParent) || Syntax.Is(Node, Role::AngleBracketList) || Syntax.Is(Node, Role::SizedDeclarator) ||
					Syntax.HasField(Node, ChildRole::Superclass) || Syntax.Is(Node, Role::TightAnonymousForward) ||
					Syntax.Is(Node, Role::CatchClause)
				) Result = 0; // 継承・実引数の展開・例外の節等の区切は，同じ綴りの演算子の優先順位を持たない
				else if(Syntax.Is(Node, Role::OpenPrefixExpr)) Result = 1;
				else if(Syntax.Is(Node, Role::KeywordUnary) || Syntax.Is(Node, Role::PrefixAwait) || HasLeadingAwaitName(Syntax, Node)) {
					Result = 16; // 前置の優先順位
				} else {
					Cur.State = Phase::Prefix;
					if(Syntax.Is(Node, Role::PrefixAbsorbsInfix)) {
						Cur.Operand = Syntax.GetLastNamedChild(Node);
						while(Syntax.Is(Cur.Operand, Role::PrefixExpr)) Cur.Operand = Syntax.GetLastNamedChild(Cur.Operand);
						if(Cur.Operand != NoNode) {
							Read.DependOn(Cur.Operand);
							Pending.push_back({Cur.Operand});
							continue;
						}
					}
					Result = 0;
					continue;
				}
				Cur.State = Phase::Complete;
				continue;
			case Phase::Prefix:
				if(Cur.Operand != NoNode && Result && Result < 16) { // 前置より弱い被演算子の境界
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
						Pending.push_back({Cur.Operand});
						continue;
					}
				} else {
					Result = GetDirectOperatorPrec(Syntax, Cur.Node, &Syntax.EditNormalizationFacts().Parens->Scan.OperatorTokens);
					Cur.State = Phase::Complete;
					continue;
				}
				// 控え又は末端から得た優先順位の同じ巡回でのアサーションへの反映
				[[fallthrough]];
			case Phase::Assertion:
				Result = Result && Result < 17 ? Result : 18; // 後置１７より強い原子式は１８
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
	 * 型名とも読める名前へ `*`，`&`，`&&` と宣言子とも読める式を続ける二項式の括弧も，同じ位置と，条件の代入の先頭で保つ（複合代入は初期化に為らない）
	 * リテラル・値の演算は宣言子にも仮引数にも為らず，配列の長さや既定値は宣言の中でも式である
	 * 式の文又は `for` の初期化の節から型の名前の単独の実引数を辿った呼出と，直接の初期化でも，其の形を包む実引数の括弧を保つ
	 * 型と式の両方を置ける位置では，関数の型とも読める其の形を包む括弧を保つ
	 * 共有する実引数と呼出のノード数 N，文頭と呼出の連なりの探索の総数 A，テキスト総長 L に対し期待値 O(N + A + L)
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
		// 実引数の並びの全体が，仮引数の並び又は宣言子の括弧とも読めるかの照合
		const auto CanArgsDeclare = [&Syntax, &ScanMemo](const NodeId Args) -> bool {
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
			std::vector<std::pair<NodeId, bool>> Pending{{Args, false}};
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
		// 型の名前とも読める被呼出側から続く呼出の連なり (`T(x)`・`T()()`) の照合
		const auto IsTypeNameCall = [&Syntax, &CanArgsDeclare](NodeId Node) -> bool {
			NodeId Head = Node;
			while(Syntax.Is(Head, Role::CallNode)) Head = Syntax.GetFieldChild(Head, ChildRole::Function);
			// 呼出でない式と，被呼出側が型名とも読める形でない事の返戻
			if(
				Head == Node || !Syntax.Is(Head, Role::DeclaratorCallee) && !Syntax.Is(Head, Role::DeclTypeChild) ||
				Syntax.IsWord(Syntax.GetFirstEdge(Head).Leaf, Word::Cast)
			) return false;
			const KindDef *const CallDef = Syntax.GetDefOf(Syntax.GetParentOf(Head));
			const std::string_view Callee = Syntax.GetLexemeOf(Head);
			// 呼出の形で読む演算の語（`noexcept`・`typeid`）を，型名と読まない事の返戻
			if(CallDef && !Callee.empty() && (Callee == CallDef->Evaluation.UnevaluatedHead || Callee == CallDef->Evaluation.UnknownHead)) {
				return false;
			}
			while(Node != Head && CanArgsDeclare(Syntax.GetFieldChild(Node, ChildRole::Args))) {
				Node = Syntax.GetFieldChild(Node, ChildRole::Function);
			}
			// 全ての呼出の実引数が宣言とも読める事の返戻
			return Node == Head;
		};
		// 代入の左辺・添字の受手・カンマ式の左の被演算子として文の先頭を共有する式かの照合
		const auto IsHeadSharing = [&Syntax](const NodeId Node) -> bool {
			// 先頭の部分式を左端の子に置く式かの返戻
			return Syntax.Is(Node, Role::Assignment) || Syntax.Is(Node, Role::SubscriptExprNode) || Syntax.Is(Node, Role::CommaExpr);
		};
		// 初期化に書けない複合代入かの照合
		const auto IsCompound = [&Syntax](const NodeId Node) -> bool {
			// `=` 以外の代入の返戻
			return Syntax.Is(Node, Role::Assignment) &&
			!Syntax.IsTokenRole(Syntax.GetFieldChild(Node, ChildRole::Operator), Role::AssignmentToken);
		};
		// 型の名前へポインター・参照の宣言子を続ける宣言とも読める二項式 (`T * x`) かの照合
		const auto IsTypeNameProduct = [&Syntax](const NodeId Node) -> bool {
			// 左辺が型の名前とも読めない式の返戻
			if(
				!Syntax.Is(Node, Role::DeclaratorBinary) || !Syntax.Is(Syntax.GetFieldChild(Node, ChildRole::Left), Role::DeclaratorCallee)
			) return false;
			// 宣言子の記号でない演算子の返戻
			if(
				const NodeId Operator = Syntax.GetFieldChild(Node, ChildRole::Operator);
				!Syntax.IsTokenRole(Operator, Role::DeclaratorOperator) || Syntax.IsTokenRole(Operator, Role::AngleConflictToken)
			) return false;
			NodeId Name = Syntax.GetFieldChild(Node, ChildRole::Right);
			while(
				Syntax.Is(Name, Role::AddressOperation) || Syntax.Is(Name, Role::SubscriptExprNode) || Syntax.Is(Name, Role::CallNode) ||
				Syntax.Is(Name, Role::GroupingParen)
			) Name = Syntax.GetNamedChild(Name, 0);
			// 宣言する名前に行き着く右辺の返戻
			return Syntax.Is(Name, Role::Identifier);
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
		bool HasCompound = false;
		while(IsHeadSharing(Syntax.GetParentOf(Lead)) && Syntax.GetNamedChild(Syntax.GetParentOf(Lead), 0) == Lead) {
			Lead = Syntax.GetParentOf(Lead);
			HasCompound = HasCompound || IsCompound(Lead);
		}
		// 条件の位置の宣言は，初期化を必ず持つ
		const NodeId Host = Syntax.GetParentOf(Lead);
		const bool IsStmt = IsStmtHead(Lead);
		const bool IsCondition = Syntax.Is(Host, Role::CondParenWrap) && !Syntax.Is(Host, Role::GroupingParen) &&
		(Syntax.Is(Lead, Role::Assignment) || Lead == Paren && Syntax.Is(Inner, Role::Assignment));
		if(IsStmt || IsCondition) {
			// 先頭を共有する式の左端を辿った先頭の部分式
			NodeId Head = Inner;
			while(IsHeadSharing(Head)) {
				HasCompound = HasCompound || IsCompound(Head);
				Head = Syntax.GetNamedChild(Head, 0);
			}
			// 式の文・`for` の初期化の節・条件の先頭が，宣言とも読める二項式又は型の名前の呼出かの返戻
			return !HasCompound && IsTypeNameProduct(Head) || IsStmt && IsTypeNameCall(Head);
		}
		const bool IsTypeOrExpr = Syntax.Is(Parent, Role::TypeOrExprSlot);
		// 実引数の並びでも型を置ける位置でもない括弧と，型の名前の呼出を包まない括弧の返戻
		if(!IsTypeOrExpr && !Syntax.Is(Parent, Role::ArgSeq) || !IsTypeNameCall(Inner)) return false;
		NodeId Call = Syntax.GetParentOf(Parent);
		const KindDef *const CallDef = Syntax.GetDefOf(Call);
		// 型と式の両方を置ける位置，直接の初期化の実引数と，型照会の語の被演算子の返戻
		if(
			IsTypeOrExpr || Syntax.Is(Call, Role::InitDeclarator) || CallDef && !CallDef->Evaluation.UnknownHead.empty() &&
			Syntax.GetLexemeOf(Syntax.GetNamedChild(Call, 0)) == CallDef->Evaluation.UnknownHead
		) return true;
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
	 * 型の記述が確定した型・型修飾子・ポインター又は参照の抽象宣言子だけなら，式・呼出と紛れない型変換として扱う
	 * 判定対象のノード数 N，祖先深度 H，テキスト総長 L に対し期待値 O(N H + N + L)
	 * @param Syntax 構文モデル
	 * @param Cast 型の変換のノード
	 * @return 確定した型・型修飾子・ポインター又は参照の抽象宣言子だけの型指定への変換なら `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsKeywordTypeCast(const View &Syntax, const NodeId Cast) {
		// 型の変換以外の返戻
		if(!Syntax.Is(Cast, Role::CastExpr)) return false;
		const NodeId Descriptor = Syntax.GetFieldChild(Cast, ChildRole::Type);
		// 型の記述が確定した型・型修飾子・ポインター又は参照の抽象宣言子だけかの返戻
		return Descriptor != NoNode && Syntax.GetNode(Descriptor).Facts.GetExtra().HasSettledMeaning ||
		Syntax.Is(Descriptor, Role::KeywordCastType) || Syntax.GetNamedChildCount(Descriptor) && !View::HasChildMatching(
			Syntax,
			Descriptor,
			[&Syntax](const NodeId Child) -> bool {
				// 型指定子は，タグ名の置換の有無だけで決める
				if(Syntax.Is(Child, Role::KeywordCastType)) {
					const NodeId Name = Syntax.GetFieldChild(Child, ChildRole::Name);
					// タグ名がマクロへ展開され得る型指定子かの返戻
					return Name != NoNode && !Syntax.GetNode(Name).Facts.GetExtra().HasSettledMeaning;
				}
				// 確定した型・型修飾子・ポインター又は参照の抽象宣言子以外の名前付の子かの返戻
				return Syntax.IsNamed(Child) && !Syntax.Is(Child, Role::SizedTypeSpecifier) && !Syntax.Is(Child, Role::TypeQualifier) &&
				!(Syntax.Is(Child, Role::TypeName) && Syntax.GetNode(Child).Facts.GetExtra().HasSettledMeaning) && !(
					(Syntax.Is(Child, Role::AbstractPtr) || Syntax.Is(Child, Role::RefDeclarator)) && !View::HasNodeMatching(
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
		std::vector<std::pair<NodeId, bool>> Pending{{Root, false}};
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
			Fact.HasClose = !Syntax.IsNamed(Node) && Syntax.IsTokenRole(Node, Role::AngleCloseToken);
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
	 * Go の型名の複合リテラル，Rust の構造体の式，Swift の後置のクロージャーは，括弧を外すと `{` が本体の開きと読まれる
	 * 実引数・配列・添字・文字列等の区切の中は紛れない
	 * 要素１つの括弧は，外れ得る為に透過して見る
	 * 判定対象のノード数 N，祖先深度 H，テキスト総長 L に対し期待値 O(N H + N + L)
	 * @param Syntax 構文モデル
	 * @param Node 判定する式
	 * @return 紛れる式を区切の括弧の外に持てば `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::HasBodyLikeExpr(const View &Syntax, const NodeId Node) {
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
				const NodeId First = Syntax.GetChild(Target, 0);
				const bool IsTransparent =
				Syntax.Is(Target, Role::ValParens) || Syntax.Is(Target, Role::TransparentTupleParen) && Syntax.GetNamedChildCount(Target) == 1;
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
		// 融合するかの返戻（Rust，Ruby，Python は `--` / `++` のトークンを持たず，SCSS は `++` のトークンを持たず，Rust は `&&` を参照の重なりへ分けて読む）
		const char Pair[]{static_cast<char>(Operator), static_cast<char>(Operand)};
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
			// 終端の語を持たない定義 (`def f = 1..`) は本体で終わり，後続の文に接する為，止まらない
			return Syntax.Is(Parent, Role::StmtSeq) || Syntax.Is(Parent, Role::DelimitedStmtSeq) || Syntax.GetParentOf(Parent) == NoNode ||
			Syntax.Is(Parent, Role::KeywordBlock) && Syntax.GetChild(Parent, Syntax.GetChildCount(Parent) - 1) != Child;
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
				if(
					const int Prec = GetOperatorPrec(Syntax, Parent, Syntax.EditNormalizationFacts().Parens->Prec);
					!Prec && !Syntax.Is(Parent, Role::BinaryExpr)
				) return true;
				const bool IsLeft = Syntax.GetNamedChild(Parent, 0) == Child;
				// 平らに並ぶ束縛の条件の連鎖では，末尾以外の全ての被演算子が右隣を持つ
				const bool HasNext = IsLeft || Syntax.Is(Parent, Role::PatternCond) && Syntax.GetNextSibling(Child) != NoNode;
				// 右隣を持たない前置単項は右側の探索に含めない
				return Kind == ParenAncestorKind::OppositeLeft ? !IsLeft : HasNext && Syntax.IsNamed(Syntax.GetChild(Parent, 0));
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
		while(true) {
			const NodeId Parent = Syntax.GetParentOf(Node);
			// １度読んだ親子と共通の停止条件だけに依る照会結果の返戻
			if(IsParenAncestorBoundary(Syntax, Node, Parent, Kind)) return {Node, Parent, true};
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
			return {Node, DirectParent, true};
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
				Result = {Child, Parent, true};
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
	 * 条件演算の枝に括弧無で置ける式の最小の優先順位の取得関数（整形仕様 6.4.1）
	 * O(1)
	 * @param Syntax 構文モデル
	 * @param Parent 枝を持ち得る演算子のノード
	 * @param Child 其の直接の子
	 * @return 枝の文法が取る式の最小の優先順位（条件演算の枝でなければ０）
	 */
	template<class View> int SyntaxNormalizer::GetBranchPrec(const View &Syntax, const NodeId Parent, const NodeId Child) {
		// 条件演算の枝でない子の返戻
		if(
			!Syntax.Is(Parent, Role::ConditionalExpr) && !Syntax.Is(Parent, Role::TernaryExpr) &&
			!Syntax.Is(Parent, Role::ConditionalOperator) || Syntax.GetNamedChild(Parent, 0) == Child
		) return 0;
		// 末尾の枝と，区切に挟まれた枝の優先順位の返戻
		return Syntax.GetNextSibling(Child) == NoNode ? Syntax.GetRules().FalseBranchPrec : Syntax.GetRules().TrueBranchPrec;
	}

	/**
	 * 被演算子の逆側で先に結合する演算子の優先順位の取得関数
	 * 対象の演算子を含む部分式が逆側の被演算子に置かれる最初の祖先を，同じ括弧内で遡って探す
	 * 右隣を探す時は，右隣を持たない前置単項を透過する
	 * 共有表の要素数 M，接続の検査・更新総数 U，照会数 Q，テキスト総長 L に対し期待値 O(M + U + Q + L)
	 * @param Syntax 構文モデル
	 * @param OperatorParent 括弧の層を透過した演算子の祖先
	 * @param IsLeftOperand 被演算子が左か
	 * @return 逆側の演算子の優先順位（無いか代入より弱ければ０，分からない二項演算なら其の上限の符号を反転した値）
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
		if(Syntax.Is(Boundary.Parent, Role::PostfixExprHost) && Syntax.GetNamedChild(Boundary.Parent, 0) == Boundary.Child) return 17;
		// 括弧・根又は，代入の式迄を取る条件演算の区切で隔てられて，逆側の演算子の無い場合の返戻
		if(
			Boundary.Parent == NoNode || Syntax.Is(Boundary.Parent, Role::GroupingParen) ||
			Syntax.GetNextSibling(Boundary.Child) != NoNode &&
			GetBranchPrec(Syntax, Boundary.Parent, Boundary.Child) == Syntax.GetRules().AssignmentPrec
		) return 0;
		std::unordered_map<NodeId, int> &Memo = Syntax.EditNormalizationFacts().Parens->Prec;
		const int Prec = GetOperatorPrec(Syntax, Boundary.Parent, Memo);
		// 優先順位の表に無い二項演算の内，代入より弱い語の論理演算か
		const bool IsLogicalWord = Syntax.IsWord(Syntax.GetFieldChild(Boundary.Parent, ChildRole::Operator), Word::LogicalWord);
		// 最初の逆側の演算子の優先順位（分からない二項演算は，被演算子に直接置いた式より強く結合しない為，其の式の優先順位を負の上限とする）の返戻
		return Prec || IsLogicalWord || !Syntax.Is(Boundary.Parent, Role::BinaryExpr) ?
		Prec :
		-GetOperatorPrec(Syntax, Boundary.Child, Memo);
	}

	/**
	 * 右端の型の取得関数（整形仕様 6.4 の型と式の曖昧さ）
	 * 式の右端の子を辿り，型への変換，名前だけの定数パターン又は最後の子が型のフィールドである式（初期化子の無い構築等）に達すれば其の型を返す
	 * 閉じのトークン等の名前の無い子で終わる式（括弧・呼出・添字等）で辿りを止める為，括弧毎の辿りは次の括弧迄に限られる
	 * 右端の子の列の長さ D に対し O(D)（各ノードは最も近い括弧を囲む１つの括弧の辿りにだけ現れる為，全ての括弧の総和はノード数 N 以内）
	 * @param Syntax 構文モデル
	 * @param Node 辿りを始める式
	 * @return 右端の型（無ければ `NoNode`）
	 */
	template<class View> NodeId SyntaxNormalizer::GetOpenTypeTail(const View &Syntax, const NodeId Node) {
		for(NodeId Edge = Node; Edge != NoNode && Syntax.GetChildCount(Edge); Edge = GetRightEdgeChild(Syntax, Edge)) {
			if(Syntax.Is(Edge, Role::TypeCastRight)) {
				const NodeId Right = GetRightEdgeChild(Syntax, Edge);
				// 型への変換・型検査の右端の型（名前の無い語で終わる変換は其の変換，右に式を取る `in` の検査は除く）の返戻
				if(!Syntax.IsWord(Syntax.GetPrevSibling(Right), Word::In)) return Right == NoNode ? Edge : Right;
			}
			if(
				const NodeId Name = Syntax.Is(Edge, Role::ConstantPattern) ? Syntax.GetNamedChild(Edge, 0) : NoNode;
				Name != NoNode && (Syntax.Is(Name, Role::Identifier) || Syntax.Is(Name, Role::Member))
			// 型の名前とも読める定数パターンの名前の返戻
			) return Name;
			if(const NodeId Type = Syntax.GetFieldChild(Edge, ChildRole::Type); Type != NoNode && GetRightEdgeChild(Syntax, Edge) == Type) {
				// 最後の子が型の式の其の型の返戻
				return Type;
			}
		}
		// 右端が型でない事の返戻
		return NoNode;
	}

	/**
	 * 型の後の `<` を型引数の並びの開きと読み得るかの判定関数（整形仕様 6.4 の型と式の曖昧さ）
	 * 型の右端の子を辿り，型引数を受けない事が文法から確かな種類の型に達しなければ，読み得るとする（名前の無い子で終わる其れ以外の種類で止まる型を含む）
	 * 右端の子の列の長さ D に対し O(D)
	 * @param Syntax 構文モデル
	 * @param Type 判定する型
	 * @return 型引数を受け得れば `true`
	 */
	template<class View> bool SyntaxNormalizer::CanTakeTypeArgs(const View &Syntax, const NodeId Type) {
		for(NodeId Part = Type; Part != NoNode; Part = Syntax.GetChildCount(Part) ? GetRightEdgeChild(Syntax, Part) : NoNode) {
			// 型引数を受けない種類の型で終わる事の返戻
			if(Syntax.Is(Part, Role::TypeArgsClosedType)) return false;
		}
		// 型引数を受け得る事の返戻
		return true;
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
	 * 省略可能な参照・呼出 (`a?.b` / `a?.()`) かの判定関数
	 * 記号は，文法と位置に依り，名前付のノード又は無名のトークンとして読まれる
	 * 直接の子の数 C に対し O(C)
	 * @param Syntax 構文モデル
	 * @param Node 判定する式
	 * @return 省略可能な参照・呼出の記号を直接の子に持てば `true`
	 * @throws std::out_of_range ノードが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::HasOptionalAccess(const View &Syntax, const NodeId Node) {
		// 省略可能な参照・呼出の記号の有無の返戻
		return View::HasChildMatching(
			Syntax,
			Node,
			[&Syntax](const NodeId Child) -> bool {
				return Syntax.Is(Child, Role::OptionalChain) || Syntax.IsTokenRole(Child, Role::OptionalAccessToken);
			}
		);
	}

	/**
	 * デコレーターの対象へ括弧無で置ける式かの判定関数（整形仕様 6.4 の文法上の必須記法）
	 * 文法は，名前と，名前からの `.` の参照の連なりと，其等の１度だけの呼出（型引数を含む）を認める
	 * 参照の段数 D に対し O(D)
	 * @param Syntax 構文モデル
	 * @param Node 判定する式
	 * @return 括弧無で置けるなら `true`
	 * @throws std::out_of_range ノード又はフィールドが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsBareDecoratorExpr(const View &Syntax, NodeId Node) {
		// 最も外の呼出と，参照の連なりの受手への下降（省略可能な連鎖へは降りない）
		for(bool CanCall = true; !HasOptionalAccess(Syntax, Node); CanCall = false) {
			const bool IsCall = Syntax.Is(Node, Role::CallExpr) && Syntax.Is(Syntax.GetFieldChild(Node, ChildRole::Args), Role::CallArgs);
			if(!Syntax.Is(Node, Role::MemberExpr) && !(CanCall && IsCall)) break;
			Node = Syntax.GetNamedChild(Node, 0);
		}
		// 待機式とも読まれる `await` を除く名前かの返戻
		return Syntax.Is(Node, Role::Identifier) && !Syntax.IsWord(Node, Word::AwaitName);
	}

	/**
	 * 括弧を外すと負の演算子の直後で型・値を変え得る数値かの判定関数（整形仕様 6.4）
	 * 数値の綴りの長さ L と文法の型の候補数 T に対し O(L + T)
	 * @param Syntax 構文モデル
	 * @param Operator 括弧の直前の演算子
	 * @param Operand 括弧の中身
	 * @return 負の演算子の後の，型・値を変え得る数値なら `true`
	 * @throws std::out_of_range ノード又はテキストの位置が範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsNegatedNumChange(
		const View &Syntax,
		const NodeId Operator,
		const NodeId Operand
	) {
		// 負の演算子の直後の数値の読みの判定結果の返戻
		return Syntax.GetLexemeOf(Operator) == "-" && Syntax.Is(Operand, Role::NormalizedNum) &&
		ChangesTypeAfterNegation(Syntax.GetRules(), Syntax.GetLexemeOf(Operand));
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
		if(Syntax.Is(Paren, Role::ConstructionReceiverParen)) {
			if(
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
						HasOptionalAccess(Syntax, Receiver)
					) {
						HasCall = true;
						break;
					}
					if(!Syntax.Is(Receiver, Role::PostfixExprHost) && !Syntax.Is(Receiver, Role::NonNullAssertion)) break;
					Read.DependOn(Syntax.GetNamedChild(Receiver, 0));
				}
				for(const NodeId Visited : Pending) Memo.emplace(Visited, HasCall);
				// 構築の結合を保つ括弧と，処理系が構築の語の直後に認めない `import` で始まる受手の括弧の返戻
				if(
					HasCall || Syntax.Is(Paren, Role::TypeArgAmbiguousParen) && Syntax.IsWord(Syntax.GetFirstEdge(Inner).Leaf, Word::ImportLead)
				) return true;
			}
		}
		// 実引数の括弧を持たない後置ラムダを，受手の呼出の実引数へ取り込ませず，後置ラムダを受けない受手から離さない
		if(
			Syntax.Is(Host, Role::PostfixCallHost) && (Syntax.Is(Inner, Role::CallExpr) || Syntax.Is(Inner, Role::ClosurelessReceiver))
		) {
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
		// 呼出の意味を変える名前・フィールド，後置の式を続けれない言語構造と，原子式でも内側に残る括弧でもない受手（後置より弱い演算子をマクロの展開が現す物を含む）の保持の返戻
		return Syntax.Is(Host, Role::PostfixCallHost) && Syntax.Is(Inner, Role::CalleeNeedsGrouping) ||
		Syntax.IsWord(Syntax.GetFirstEdge(Inner).Leaf, Word::KeywordCall) || !Syntax.Is(Inner, Role::GroupingParen) &&
		(Syntax.GetNode(Paren).Facts.GetExtra().ExposedPrec < 17 || !IsPostfixAtom(Syntax, Inner)); // 後置の優先順位
	}

	/**
	 * 型引数の閉じ `>` の直後に来る被演算子かの判定関数
	 * 比較式を型引数付の式へ変える先頭のトークンを判定する
	 * 内側が比較とシフトより強く結合し，括弧必須の式でもない時は，括弧を透過して内側の先頭を見る
	 * 比較へ分けれる並びは，比較の被演算子に為れない `::` が続く時だけ型引数と読む
	 * 判定対象のノード数 N，祖先深度 H，テキスト総長 L に対し期待値 O(N H + N + L)
	 * @param Syntax 構文モデル
	 * @param Operand 比較の右の被演算子
	 * @param Memo 優先順位の控え
	 * @param IsSplit 並びの前の式だけで比較へ分けれるか
	 * @return 整形後の先頭のトークンが型引数の並びの後続と読めるなら `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::HasTypeArgOpener(
		const View &Syntax,
		NodeId Operand,
		std::unordered_map<NodeId, int> &Memo,
		const bool IsSplit
	) const {
		// 外せる括弧の透過
		while(Syntax.Is(Operand, Role::ValParens)) {
			const NodeId Inner = Syntax.GetNamedChild(Operand, 0);
			// 残る括弧で始まる事の返戻
			if(
				const int Prec = Inner == NoNode ? 0 : GetOperatorPrec(Syntax, Inner, Memo);
				Syntax.GetNamedChildCount(Operand) != 1 || Prec && Prec < 12 || Syntax.Is(Inner, Role::ParenInnerNoUnwrap) || // 弱い式の括弧を保持する優先順位の境界
				Syntax.GetNode(Operand).Facts.GetExtra().ExposedPrec < 12 || // マクロの展開が現す弱い演算子の同じ境界
				Syntax.GetNode(Operand).Facts.Has(ConstraintKind::ReadingSensitiveParen)
			) return !IsSplit;
			Operand = Inner;
		}
		const LexicalEdge Edge = Syntax.GetFirstEdge(Operand);
		const NodeId First = Edge.Leaf;
		// 先頭のトークンの無い場合の返戻
		if(First == NoNode) return false;
		// 後続のトークンだけで型引数の読みを決める文法の返戻
		if(const std::unordered_set<std::string_view> &Retaining = Syntax.GetRules().TypeArgRetainingTokens; !Retaining.empty()) {
			return Retaining.contains(Syntax.GetLexemeOf(First));
		}
		// １つの葉に纏めたリテラルが，型引数付の式の続きと読める字で始まるかの返戻
		if(Syntax.IsNamed(First)) return !IsSplit && Syntax.IsEdgeCharRole(Edge, Role::TypeArgOpeningLead);
		// 型引数付の式の続きと読める先頭のトークンか（型変換の括弧は実引数の並びと読めない）の返戻
		return Syntax.IsTokenRole(First, Role::TypeArgOpeningLead) && !Syntax.Is(Syntax.GetParentOf(First), Role::CastExpr) &&
		(!IsSplit || Syntax.IsTokenRole(First, Role::DoubleColonToken));
	}

	/**
	 * 重なる括弧を全て外した時に，比較の `<` から続く型引数の並びが比較の `>` で閉じるかの判定関数
	 * 型引数の並びと読まれ得るトークンだけを進み，外し得る他の括弧の中の `>` も閉じと読む
	 * 中身だけで型引数と読む文法では，閉じの後続を問わず，他の括弧の中の `>` を閉じと読まない
	 * 型引数に式を取る文法では，枝の揃わない三項の中の `>` を比較と読む
	 * 三項を伴わない最初の要素は，`<` より弱い演算子か，二項演算と実引数・初期化子の区切と読めるカンマを持てば比較へ分ける
	 * 実引数・初期化子の並びの外のカンマの後では，入れ子の型引数の並びの開きを比較，閉じを前の `<` の閉じとも読む（整形仕様 5.2）
	 * 中身だけで型引数と読む文法では，問う括弧の後のカンマからの読みは其の前に依らない為，カンマ毎に控えて共有する（規則は後ろの括弧から評価し，控えたカンマの後のトークンは変わらない）
	 * 進むトークンの数 N，祖先深度 H と後続の判定の費用 Q に対し期待値 O(N + H + Q)，控えたカンマの後は読まない
	 * @param Syntax 構文モデル
	 * @param Open 比較の `<`
	 * @param Paren 外すかを問う最外の括弧
	 * @param Memo 優先順位の控え
	 * @param Items 型引数の並びの照会の控え
	 * @return 型引数の後続と読める式を右に置く `>` で閉じるなら `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::HasTypeArgClose(
		const View &Syntax,
		const NodeId Open,
		const NodeId Paren,
		std::unordered_map<NodeId, int> &Memo,
		std::unordered_map<NodeId, bool> &Items
	) const {
		const std::unordered_set<std::string_view> &Operators = Syntax.GetRules().TypeArgOperatorTokens;
		const std::unordered_map<std::string_view, int> &Precs = Syntax.GetRules().OperatorPrec;
		// 実引数・初期化子の要素を区切るカンマとも読める位置か（他の括弧と本体の中は，外側の並びを区切らない）
		const auto IsListed = [&Syntax, Paren](NodeId Host) -> bool {
			while(
				Host != NoNode && (
					Host == Paren ||
					!Syntax.Is(Host, Role::ArgSeq) && !Syntax.Is(Host, Role::InitializerExpr) && !Syntax.Is(Host, Role::AngleBracketList) &&
					!Syntax.Is(Host, Role::GroupingParen) && !Syntax.Is(Host, Role::TemplateScanBoundary)
				)
			) Host = Syntax.GetParentOf(Host);
			// 並びに達した事の返戻
			return Syntax.Is(Host, Role::ArgSeq) || Syntax.Is(Host, Role::InitializerExpr);
		};
		// 入れ子の型引数の並びの開きを，前の名前と最初の要素の比較とも読めるか（型変換の語の後と，型だけを表す要素の前では読めない）
		const auto CanSplitList = [&Syntax](const NodeId List) -> bool {
			const NodeId Element = Syntax.GetNamedChild(List, 0);
			// 比較の右の被演算子の無い場合の返戻
			if(Element == NoNode || Syntax.Is(Element, Role::PrimitiveType)) return false;
			const bool IsSingle = Syntax.GetNamedChildCount(Element) == 1;
			// 比較の両側の被演算子が在る事の返戻
			return !Syntax.IsWord(Syntax.GetPrevSibling(List), Word::Cast) && !View::HasChildMatching(
				Syntax,
				Element,
				[&Syntax, IsSingle](const NodeId Child) -> bool {
					// 型だけに現れる部品かの返戻
					return Syntax.Is(Child, Role::TypeQualifier) || Syntax.Is(Child, Role::AbstractPtr) || Syntax.Is(Child, Role::RefDeclarator) ||
					IsSingle && (Syntax.Is(Child, Role::PrimitiveType) || Syntax.Is(Child, Role::SizedTypeSpecifier));
				}
			);
		};
		std::vector<NodeId> Commas; // 中身だけで型引数と読む文法で，問う括弧の後に通ったカンマ
		// 通ったカンマとの読みの共有
		const auto Share = [&Commas, &Items](const bool IsClosed) -> bool {
			for(const NodeId Comma : Commas) Items.emplace(Comma, IsClosed);
			// 並びの読みの返戻
			return IsClosed;
		};
		// 問う括弧に達したか，最初の要素の二項演算の有無，最初の要素で比較へ分けるか，最初の要素を終えたか
		bool HasPassedParen = false, HasOperator = false, IsSplit = false, IsLaterItem = false;
		std::optional<bool> Listed; // 最初のカンマが実引数・初期化子の要素を区切るとも読めるか
		enum class Recovery : uint8_t {None, Arrow, Result, End}; // 処理系がエラー回復で，欠けた矢印と戻値の型の代わりにトークンを１つずつ読み飛ばす段階
		Recovery State = Recovery::None;
		// 括弧の深さと，枝の区切を待つ三項の数
		uint32_t Depth = 0, OpenBranches = 0;
		NodeId Token = Open, Enclosing = NoNode;
		while(true) {
			// 次のトークンへの移動
			while(Token != NoNode && Syntax.GetNextSibling(Token) == NoNode) Token = Syntax.GetParentOf(Token);
			// 次のトークンが無いか，文の終わりに達した場合の返戻
			if(Token == NoNode || Syntax.Is(Syntax.GetParentOf(Token), Role::StmtHost)) return Share(false);
			Token = Syntax.GetNextSibling(Token);
			// 読めない部分を越えて型引数の読みを否定出来ない事の返戻（整形仕様 5.4）
			if(Syntax.GetNode(Token).Facts.Has(ConstraintKind::ContainsError)) return Share(true);
			while(!Syntax.Is(Token, Role::Annotation) && Syntax.GetChildCount(Token)) Token = Syntax.GetChild(Token, 0);
			// アノテーションは中身に依らず型の前にも置ける為，１つのトークンとして読み飛ばす
			if(Syntax.Is(Token, Role::Annotation)) continue;
			const NodeId Parent = Syntax.GetParentOf(Token);
			// 問う括弧自身は，無い物として読む
			if(Parent == Paren) {
				HasPassedParen = true;
				continue;
			}
			const bool IsClose = Syntax.IsTokenRole(Token, Role::GreaterThanToken) && Syntax.Is(Parent, Role::BinaryExpr);
			if(State == Recovery::End) {
				// 読み飛ばしたトークンの後で並びの続かない事の返戻
				if(!IsClose && !Syntax.IsTokenRole(Token, Role::CommaToken)) return Share(false);
				State = Recovery::None;
			} else if(State != Recovery::None) {
				if(Syntax.IsTokenRole(Token, Role::OpeningParenToken)) {
					// 戻値の型の括弧
					State = Recovery::None;
					++Depth;
					continue;
				}
				if(!SyntaxModel::IsTypeArgName(Syntax, Token) && !(State == Recovery::Result && IsClose)) {
					// 読み飛ばさない開きの返戻
					if(Syntax.IsTokenRole(Token, Role::OpeningBracketLead)) return Share(false);
					State = State == Recovery::Arrow ? Recovery::Result : Recovery::End;
					continue;
				}
				State = Recovery::None;
			}
			if(IsClose) {
				// 中身だけで型引数と読む文法での，他の括弧に隠れない `>` かの返戻
				if(Syntax.GetRules().HasContentOnlyTypeArgs) return Share(!Depth);
				// 外せない括弧で隠れず（TypeScript の処理系は，閉じの欠けた型の後も読む），型引数の後続と読める式が続く `>` かの返戻
				return (Enclosing == NoNode || Syntax.Is(Parent, Role::GenericLookalikeOperator)) && !OpenBranches && (
					!IsSplit && Paren == NoNode && Syntax.Is(Syntax.GetNextSibling(Token), Role::GroupingParen) ||
					HasTypeArgOpener(Syntax, Syntax.GetNextSibling(Token), Memo, IsSplit)
				);
			}
			// 中身に依らず型引数の要素と読む囲みは，閉じ迄飛ばす
			if(Syntax.GetPrevSibling(Token) == NoNode && SyntaxModel::IsTypeArgGroup(Syntax, Token)) {
				// 並びの外のカンマの後の，入れ子の並びの閉じで閉じる事の返戻
				if(
					Listed && !*Listed && !IsSplit && !Depth && !OpenBranches && !Operators.empty() && Syntax.Is(Parent, Role::AngleBracketList) &&
					CanSplitList(Parent)
				) return true;
				if(Syntax.Is(Parent, Role::GroupingParen)) {
					// 他の括弧の中では，回復で読んだ関数の型の後の閉じに，型引数の並びの閉じが続かない事の返戻
					if(Depth) return Share(false);
					State = Recovery::Arrow;
				}
				Token = Syntax.GetChild(Parent, Syntax.GetChildCount(Parent) - 1);
				continue;
			}
			if(!SyntaxModel::IsTypeArgPart(Syntax, Token) || !Depth && Syntax.IsTokenRole(Token, Role::LessThanToken)) {
				// 型引数の並びと読まれないトークン（代入の式と，閉じの欠けた並びの開きは，括弧で囲まない限り型引数に為らない）の返戻
				if(!Operators.contains(Syntax.GetLexemeOf(Token)) || !Depth && Syntax.IsTokenRole(Token, Role::AssignmentToken)) {
					return Share(false);
				}
				if(!Depth) {
					if(!Syntax.Is(Parent, Role::ConditionalExpr)) {
						if(IsLaterItem || !Syntax.Is(Parent, Role::BinaryOperation)) continue;
						const std::unordered_map<std::string_view, int>::const_iterator Prec = Precs.find(Syntax.GetLexemeOf(Token));
						HasOperator = true;
						IsSplit = IsSplit || Prec == Precs.end() || Prec->second < Precs.at(Syntax.GetRules().Operators.Less);
					} else if(!Syntax.IsTokenRole(Token, Role::ColonToken)) ++OpenBranches;
					else {
						// 並びを囲む三項の枝の区切に達した事の返戻
						if(!OpenBranches) return false;
						--OpenBranches;
						if(OpenBranches || IsLaterItem) continue;
						// 枝の揃った三項は，中の二項演算に依らず型引数の式とも読む
						IsLaterItem = true;
						IsSplit = false;
					}
				}
			} else if(Syntax.IsTokenRole(Token, Role::OpeningBracketLead)) {
				++Depth;
				if(Enclosing == NoNode && !Syntax.Is(Parent, Role::GroupingParen)) Enclosing = Parent;
			} else if(Syntax.IsTokenRole(Token, Role::ClosingBracketLead)) {
				if(!Depth) {
					// 型引数の並びの外側の括弧の閉じに達した事の返戻
					if(HasPassedParen) return Share(false);
					// 同時に外す中の層の閉じも，無い物として読む
					continue;
				}
				--Depth;
				if(Parent == Enclosing) Enclosing = NoNode;
			} else if(!Depth && !OpenBranches && Syntax.IsTokenRole(Token, Role::CommaToken)) {
				if(Syntax.GetRules().HasContentOnlyTypeArgs && HasPassedParen) {
					// 共有済のカンマからの読みの返戻
					if(const std::unordered_map<NodeId, bool>::const_iterator Found = Items.find(Token); Found != Items.end()) {
						return Share(Found->second);
					}
					Commas.push_back(Token);
				}
				if(!Listed) Listed = IsListed(Parent);
				// 一覧の要素を二項演算の右辺だけで比較へ分けない（整形仕様 6.4.1）
				IsSplit = IsSplit ||
				!IsLaterItem && HasOperator && *Listed && (Paren == NoNode || !Syntax.Is(Syntax.GetParentOf(Paren), Role::BinaryOperation));
				IsLaterItem = true;
			}
		}
	}

	/**
	 * 括弧を外した時に，前の比較の `<` から続く型引数の並びが比較の `>` で閉じるかの判定関数
	 * 並びの２つ目以降の要素の括弧は，何れを外しても開きと閉じが変わらない為，１度の結果を共有する（最初の要素は中身の演算子が並びの読みを変える）
	 * 規則は後ろの括弧から評価する為，控えた括弧の前のトークンは其の評価迄変わらない
	 * 進むトークンの数 N，祖先深度 H と後続の判定の費用 Q に対し期待値 O(N + H + Q)，共有済の括弧は期待値 O(1)
	 * @param Syntax 構文モデル
	 * @param Paren 外すかを問う最外の括弧
	 * @param Memo 優先順位の控え
	 * @param Items 型引数の並びの照会の控え
	 * @return 前の比較の `<` から続く型引数の並びが閉じるなら `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsTypeArgItem(
		const View &Syntax,
		const NodeId Paren,
		std::unordered_map<NodeId, int> &Memo,
		std::unordered_map<NodeId, bool> &Items
	) const {
		const NodeId Edge = Syntax.GetChild(Paren, 0);
		// 共有済の結果の返戻
		if(const std::unordered_map<NodeId, bool>::const_iterator Found = Items.find(Edge); Found != Items.end()) return Found->second;
		std::vector<NodeId> Passed{Edge};
		const NodeId Open = SyntaxModel::GetTypeArgOpen(Syntax, Edge, false, &Passed);
		const bool IsItem = Open != NoNode && HasTypeArgClose(Syntax, Open, Paren, Memo, Items);
		if(Open != NoNode) while(!Passed.empty() && !Syntax.IsTokenRole(Passed.back(), Role::CommaToken)) Passed.pop_back();
		// 中身だけで型引数と読む文法では，並びを閉じる `>` は此の括弧の中だけに在り，括弧を保てば前の要素の括弧から隠れる
		const bool IsShared = IsItem && !Syntax.GetRules().HasContentOnlyTypeArgs;
		for(const NodeId Token : Passed) if(Syntax.IsTokenRole(Token, Role::OpeningParenToken)) {
			Items.emplace(Token, Token == Edge ? IsItem : IsShared);
		}
		// 並びの読みの返戻
		return IsItem;
	}

	/**
	 * 括弧の除去が，型の修飾とも読む語の呼出を含む比較の読みを変え得るかの判定関数
	 * 処理系は型の並びの中の此の呼出の実引数をエラー回復で読み，後の括弧の閉じを，カンマと文の終わりも越えて読み飛ばし得る為，此の呼出と比較を持つ文と，同じ並びの其の後の文の括弧を全て保つ
	 * 括弧の除去は此の呼出も比較も増やさない為，文は１度だけ集めて共有する
	 * 呼出の接尾辞の数 C，祖先の要約の照会費用 A と，文と比較を調べるノード数 N に対し期待値 O(C A + N)，再照会は期待値 O(A)
	 * @param Syntax 構文モデル
	 * @param Paren 外すかを問う括弧
	 * @param AngleMemo 山括弧に関わるトークンの有無の控え
	 * @param Items 型引数の並びの照会の控え
	 * @return 型の修飾とも読む語の呼出と比較を持つ文か，同じ並びの其の後の文の括弧なら `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsModifierParen(
		const View &Syntax,
		const NodeId Paren,
		AngleFacts &AngleMemo,
		std::unordered_map<NodeId, bool> &Items
	) const {
		// 中身だけで型引数と読まない文法の返戻
		if(!Syntax.GetRules().HasContentOnlyTypeArgs) return false;
		if(Items.emplace(Syntax.GetRoot(), true).second) for(const NodeId Suffix : Syntax.GetNodesWith(Role::CallSuffix)) {
			if(!SyntaxModel::IsTypeModifierCall(Syntax, Suffix)) continue;
			NodeId Reached = GetParenAncestorOf(Syntax, Suffix, ParenAncestorKind::BareStatement).Child;
			if(!HasAngleConflict(Syntax, Reached, AngleMemo)) continue;
			while(Reached != NoNode && Items.emplace(Reached, true).second) Reached = Syntax.GetNextSibling(Reached);
		}
		// 集めた文の括弧かの返戻
		return Items.contains(GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::BareStatement).Child);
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
		if(Syntax.Is(Node, Role::ParenInnerNoUnwrap)) return BareForm::Stmt;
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
			} else if(
				Syntax.Is(Parent, Role::Binary) && Syntax.IsWord(Syntax.GetFieldChild(Parent, ChildRole::Operator), Word::LogicalWord)
			) {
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
				} else {
					// 救済式の連なりの全体が文の位置に在る時だけ，文の救済式と読む（式だけの本体等の救済式は呼出を直接置けない）
					Slot = BareForm::Command | BareForm::Negated | (IsBody ? BareForm::None : BareForm::Assigned);
					OuterNeeded = BareForm::Stmt;
					for(NodeId Outer = Owner; Syntax.Is(Outer, Role::RescueExpr); Outer = Syntax.GetParentOf(Outer)) Parent = Outer;
				}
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
	 * 冪の演算かの判定関数
	 * O(1)
	 * @param Syntax 構文モデル
	 * @param Node 判定するノード
	 * @return 冪の演算なら `true`
	 * @throws std::out_of_range ノード又はフィールドが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsPower(const View &Syntax, const NodeId Node) {
		// 前置の符号より強く結ぶ二項の演算かの返戻
		return Syntax.Is(Node, Role::Binary) &&
		Syntax.IsTokenRole(Syntax.GetFieldChild(Node, ChildRole::Operator), Role::ExponentToken);
	}

	/**
	 * 数値を受手とする後置の式の全体へ掛かる符号かの判定関数（整形仕様 6.6.2）
	 * 値を取る語の直後では，符号付の数値リテラルとして読まれない様に括弧で包む (`return (- 1.abs)`)
	 * 後置の連なりと括弧の深さ D に対し O(D)
	 * @param Syntax 構文モデル
	 * @param Lead 式の先頭のトークン
	 * @return 数値と独立した符号なら `true`
	 * @throws std::out_of_range ノード又はフィールドが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsSeparatedSign(const View &Syntax, const NodeId Lead) {
		const NodeId Unary = Syntax.GetParentOf(Lead);
		// 符号でない先頭の返戻
		if(!Syntax.Is(Unary, Role::UnaryVal) || Syntax.GetLexemeOf(Lead) != Syntax.GetRules().Operators.Minus) return false;
		NodeId Operand = Syntax.GetNamedChild(Unary, 0);
		if(IsPower(Syntax, Operand)) Operand = Syntax.GetNamedChild(Operand, 0);
		bool IsReceiver = false;
		// 後置の式と，後続の正規化で外れる括弧（添字の対象の括弧は保つ）を透過する
		while(true) {
			const bool IsPostfix = Syntax.Is(Operand, Role::ReceiverCall) || Syntax.Is(Operand, Role::ElementRef);
			if(
				!IsPostfix && (
					!Syntax.Is(Operand, Role::GroupingParen) || Syntax.GetNamedChildCount(Operand) != 1 ||
					Syntax.Is(Syntax.GetParentOf(Operand), Role::ElementRef)
				)
			) break;
			IsReceiver = IsPostfix;
			Operand = Syntax.GetNamedChild(Operand, 0);
		}
		// 符号の後に括弧を挟まず，数値の受手を持つ後置の式かの返戻
		return IsReceiver && (Syntax.Is(Operand, Role::NumericUnitSuffix) || Syntax.Is(Operand, Role::NumLiteral));
	}

	/**
	 * 符号を前置した後置の連なりの，数値の受手を包む括弧かの判定関数（整形仕様 6.4.1）
	 * 括弧を外すと，符号が数値のリテラルの一部と読まれるか，離して書く事を要する
	 * 後置の連なりの深さ D に対し O(D)
	 * @param Syntax 構文モデル
	 * @param Paren 括弧のノード
	 * @param Inner 括弧の層を透過した中身
	 * @return 保つ括弧なら `true`
	 * @throws std::out_of_range ノードが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsSignedReceiver(const View &Syntax, const NodeId Paren, const NodeId Inner) {
		// 数値でない中身の返戻
		if(!Syntax.Is(Inner, Role::NumLiteral) && !Syntax.Is(Inner, Role::NumericUnitSuffix)) return false;
		NodeId Chain = Paren, Host = Syntax.GetParentOf(Chain);
		bool IsReceiver = false;
		while(true) {
			const bool IsPostfix = Syntax.Is(Host, Role::ReceiverCall) || Syntax.Is(Host, Role::ElementRef);
			if(!IsPostfix && !Syntax.Is(Host, Role::GroupingParen) || Syntax.GetNamedChild(Host, 0) != Chain) break;
			IsReceiver = IsReceiver || IsPostfix;
			Chain = Host;
			Host = Syntax.GetParentOf(Chain);
		}
		if(IsPower(Syntax, Host) && Syntax.GetNamedChild(Host, 0) == Chain) Host = Syntax.GetParentOf(Host);
		// 後置の連なりの全体へ掛かる符号かの返戻
		return IsReceiver && Syntax.Is(Host, Role::UnaryVal);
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
			Syntax.GetLexemeOf(Lead).starts_with(Syntax.GetRules().Operators.Plus) || IsSeparatedSign(Syntax, Lead) :
			Syntax.IsTokenRole(Lead, Role::OpeningBraceToken)
		);
	}

	/**
	 * 中の `do` が外へ届かない囲みかの判定関数
	 * 括弧・定義・補間を囲みとし，括弧無の実引数に対してはブロック・ラムダ・`begin` の中も外へ届かない
	 * 反復の見出に対しては，`module` の中の `do` を本体の開きに読む処理系が在る為，`module` を囲みとしない
	 * O(1)
	 * @param Syntax 構文モデル
	 * @param Node 調べるノード
	 * @param IsHeader 括弧無の実引数でなく，反復の見出に対する囲みを調べる場合は `true`
	 * @return 囲みなら `true`
	 * @throws std::out_of_range ノードが範囲外の場合
	 */
	template<class View> bool SyntaxNormalizer::IsDoEnclosure(const View &Syntax, const NodeId Node, const bool IsHeader) {
		// 囲みかの返戻
		return HasOpeningBracketPair(Syntax, Node) || Syntax.Is(Node, Role::Interpolation) ||
		Syntax.Is(Node, Role::IsolatedScope) && !(IsHeader && Syntax.Is(Node, Role::NamespaceLike)) ||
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
		// 見出の末尾の定義は，`end` で閉じる関数の定義を除いて，後の本体の `do` を自身の中の語として読む
		if(IsHeader) for(NodeId Tail = Inner; Tail != NoNode;) {
			const NodeId Last = Syntax.GetChildCount(Tail) ? Syntax.GetChildrenOf(Tail).back() : NoNode;
			// `do` を取り込む定義で終わる見出の返戻
			if(Syntax.Is(Tail, Role::IsolatedScope) && !(Syntax.Is(Tail, Role::TailValFunction) && Syntax.Is(Last, Role::CloserWord))) {
				return true;
			}
			Tail = Last;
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
				if(Syntax.Is(Node, Role::InvocationBody) && !HasOpeningBracketPair(Syntax, Node)) {
					const NodeId Call = Syntax.GetParentOf(Node);
					// 節の中の文を成す受手の無い名前の呼出は，括弧無の実引数の中でも自身のブロックとして `do` を取る
					const bool IsOwnBlock = !IsHeader && Call != Inner && Syntax.Is(Syntax.GetParentOf(Call), Role::DelimitedStmtSeq) &&
					Syntax.GetFieldChild(Call, ChildRole::Object) == NoNode && Syntax.GetFieldChild(Call, ChildRole::Args) == NoNode;
					// 外側へ届く呼出のブロックの発見の返戻
					return IsOwnBlock ? WalkStep::Skip : WalkStep::Stop;
				}
				// 囲みの中へ降りない事の返戻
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
		// 代入・返戻の値としてだけ認める分岐に後置演算子を結び付ける括弧の保持の返戻
		if(Syntax.Is(Parent, Role::PostfixExpr) && Syntax.Is(Inner, Role::BodyAmbiguousControl)) return true;
		// リソースの並びの区切と１つのタプルの区切を分ける括弧の保持の返戻
		if(Syntax.Is(Inner, Role::TupleVal) && Syntax.Is(Syntax.GetParentOf(Parent), Role::ResourceList)) return true;
		// 直接の真偽値リテラルと括弧内の値とで異なる制御フローの解析の保持
		if(IsDirectlyAnalyzedBoolLiteral(Syntax, Inner)) {
			// 文・三項の条件と論理演算の被演算子で，解析対象のリテラルへ変えない括弧の保持の返戻
			if(
				Syntax.Is(Parent, Role::TruthCondHost) && Syntax.GetFieldChild(Parent, ChildRole::Cond) == Paren ||
				Syntax.Is(Parent, Role::TernaryExpr) && Syntax.GetFieldChild(Parent, ChildRole::Cond) == Paren ||
				Syntax.Is(Parent, Role::BinaryExpr) &&
				Syntax.IsTokenRole(Syntax.GetFieldChild(Parent, ChildRole::Operator), Role::LazyLogicalOperator)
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
		if(Syntax.Is(Inner, Role::YieldVal) && Syntax.Is(Inner, Role::ParenInnerNoUnwrap)) {
			// 値の送出は文全体と代入の右辺にだけ直接置ける
			return !Syntax.Is(Parent, Role::Module) && !Syntax.Is(Parent, Role::LexicalBlock) &&
			!(Syntax.Is(Parent, Role::Assignment) && Syntax.HasField(Paren, ChildRole::Right));
		}
		if(Syntax.Is(Inner, Role::NamedVal)) {
			// 代入式のラッパーが必須である位置かの返戻
			return !Syntax.Is(Parent, Role::UnparenthesizedBindingValSlot) &&
			!(Syntax.Is(Parent, Role::OptionalCondParen) && Syntax.HasField(Paren, ChildRole::Cond));
		}
		// 外側の属性・ラベル・アノテーションは其れに続く式の最も左の前置・後置の式の単位に付く為，括弧から最も左の子の連なりを上り，其の直後に在るかを探す
		for(NodeId Lead = Paren; Lead != NoNode; Lead = Syntax.GetParentOf(Lead)) {
			const NodeId Attached = Syntax.GetPrevSibling(Lead);
			if(Attached == NoNode) continue;
			const bool IsAnnotation = Syntax.Is(Attached, Role::Annotation);
			if(!Syntax.Is(Attached, Role::OuterExpansionAttribute) && !Syntax.Is(Attached, Role::PrefixLabel) && !IsAnnotation) break;
			// 中身の先頭の，前置のアノテーション又は葉
			NodeId Head = Inner;
			while(!Syntax.Is(Head, Role::Annotation) && Syntax.GetChildCount(Head)) Head = Syntax.GetChild(Head, 0);
			if(
				const SemanticBoundary *const Kept = Syntax.GetNode(Syntax.GetParentOf(Lead)).Facts.GetBoundaryBefore(Syntax.GetNode(Lead).Idx);
				Kept && Kept->Kind == BoundaryKind::Preserved && Kept->Src == PreservedSrc::HiddenContent
			) {
				// 後の改行で文の全体に付くアノテーションの連なりへ，中身のアノテーションを加えない括弧の保持の返戻
				if(Syntax.Is(Head, Role::Annotation)) return true;
				break;
			}
			// 閉じの区切で終わらないアノテーションの直後の，処理系が実引数と読む括弧の保持の返戻
			if(IsAnnotation && !Syntax.IsTokenRole(Syntax.GetLastEdge(Attached).Leaf, Role::ClosingBracketLead)) return true;
			// 中身の，前置のラベルとアノテーションを除いた式
			NodeId Operand = Inner;
			while(
				Syntax.Is(Operand, Role::LabeledPrefix) &&
				(Syntax.Is(Syntax.GetChild(Operand, 0), Role::PrefixLabel) || Syntax.Is(Syntax.GetChild(Operand, 0), Role::Annotation))
			) Operand = Syntax.GetLastNamedChild(Operand);
			// 括弧を外すと，付く式が前置より弱い演算・代入の左の被演算子へ移るか，属性・アノテーションの付く宣言へ変わる括弧の保持の返戻
			if(
				Syntax.Is(Operand, Role::BinaryExpr) || Syntax.Is(Operand, Role::BinaryOperator) ||
				Syntax.Is(Operand, Role::UnfieldedOperator) ||
				!Syntax.Is(Attached, Role::PrefixLabel) && Syntax.IsWord(Head, Word::StmtDeclHead)
			) return true;
			break;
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
			Syntax.GetNode(Inner).Facts.Has(ConstraintKind::ReadingSensitiveParen) && Syntax.Is(Inner, Role::PostfixReceiverChain) &&
			Syntax.GetChild(Parent, 0) == Paren && (Syntax.Is(Parent, Role::PostfixReceiverChain) || Syntax.Is(Parent, Role::UpdateExpr)) ||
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
				Syntax.Is(Inner, Role::ExplicitKeywordBody) || IsSignedReceiver(Syntax, Paren, Inner) ||
				Syntax.Is(Parent, Role::UnaryVal) && Syntax.IsWord(Syntax.GetChild(Parent, 0), Word::Negation) &&
				!Syntax.Is(Syntax.GetParentOf(Parent), Role::CommandStmtHost)
			) return true;
			// 符号を前置した式かの判定
			const auto IsSigned = [&Syntax](const NodeId Node) -> bool {
				// 前置の `-`，`+` を持つかの返戻
				return Syntax.Is(Node, Role::UnaryVal) && (
					Syntax.GetText(Syntax.GetChild(Node, 0)) == Syntax.GetRules().Operators.Minus ||
					Syntax.GetText(Syntax.GetChild(Node, 0)) == Syntax.GetRules().Operators.Plus
				);
			};
			// ブロックの仮引数の既定値は後置以上に強く結ぶ式だけを直接置け，単項の語も括弧で閉じた形だけを置ける
			if(const NodeId List = Syntax.GetParentOf(Parent); Syntax.Is(List, Role::BlockParamList)) {
				const int Prec = GetOperatorPrec(Syntax, Inner, Memo);
				// 既定値の終わりを変える括弧（符号付の数値は除く）の保持の返戻
				if(Prec && Prec < 17 && !(IsSigned(Inner) && Syntax.Is(Syntax.GetNamedChild(Inner, 0), Role::NumLiteral))) return true; // 後置の優先順位
			} else if(
				Syntax.Is(Syntax.GetParentOf(List), Role::BlockParamList) && Syntax.Is(Parent, Role::UnaryVal) &&
				Syntax.Is(Syntax.GetChild(Parent, 0), Role::LowPrecUnaryKeyword)
			// 単項の語の被演算子を閉じる括弧の保持の返戻
			) return true;
			// 数値で始まる累乗と前置の符号の結合の判定
			if(IsSigned(Parent) && Syntax.Is(Inner, Role::Binary)) {
				NodeId First = Inner;
				while(Syntax.GetChildCount(First)) First = Syntax.GetChild(First, 0);
				// 数値の前の符号と累乗の結合を保つラッパーの返戻
				if(Syntax.Is(First, Role::NumLiteral)) return true;
			}
			// 代入の右辺と式だけの定義の本体は，救済式を括弧無で全体として取る（救済式を並びの代入の全体へ掛ける処理系と，後の語の論理演算を救済の値へ取り込む処理系が在る為，並びの代入の右辺と語の論理演算が続く位置は除く）
			if(
				const NodeId After = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::Following).Child;
				Syntax.Is(Inner, Role::RescueExpr) && !(After != NoNode && Syntax.IsWord(Syntax.GetNextSibling(After), Word::LogicalWord))
			) {
				const bool IsRight = (Syntax.Is(Parent, Role::AssignmentOperation) || Syntax.Is(Parent, Role::CompoundAssignment)) &&
				Syntax.GetFieldChild(Parent, ChildRole::Right) == Paren &&
				!Syntax.Is(Syntax.GetFieldChild(Parent, ChildRole::Left), Role::LeftAssignmentList);
				const bool CanPlace = IsRight || Syntax.Is(Parent, Role::TailValFunction) && Syntax.GetChildrenOf(Parent).back() == Paren;
				// 部分が，認める括弧無の呼出の外で，語の論理演算・語の否定でもない値かの判定
				const auto HasForm = [this, &Syntax, &Memo](const NodeId Part, const uint8_t Allowed) -> bool {
					// 救済式の部分に直接置ける値かの返戻
					return !(GetBareForm(Syntax, Part) & ~Allowed) &&
					!Syntax.GetRules().RequiredValParenPrecs.contains(GetOperatorPrec(Syntax, Part, Memo));
				};
				// 式の値を与える部分（条件の枝，又は囲みの末尾の文と其の後の例外・後始末の節）の収集
				const auto GetValParts = [&Syntax](const NodeId Val) -> std::vector<NodeId> {
					std::vector<NodeId> Parts{Syntax.GetFieldChild(Val, ChildRole::Consequence)};
					if(Parts.front() != NoNode) {
						Parts.push_back(Syntax.GetFieldChild(Val, ChildRole::Alternative));
						// 条件の枝の返戻
						return Parts;
					}
					if(
						Syntax.Is(Val, Role::GroupingParen) || Syntax.Is(Val, Role::ExplicitKeywordBody) || Syntax.Is(Val, Role::ThenSection) ||
						Syntax.Is(Val, Role::ElseLikeClause) || Syntax.Is(Val, Role::RescueSection) || Syntax.Is(Val, Role::EnsureSection)
					) for(const NodeId Child : Syntax.GetChildrenOf(Val)) {
						if(!Syntax.IsNamed(Child)) continue;
						if(Syntax.Is(Child, Role::RescueSection) || Syntax.Is(Child, Role::ElseLikeClause) || Syntax.Is(Child, Role::EnsureSection)) {
							Parts.push_back(Child);
						} else Parts.front() = Child;
					}
					// 囲みの部分の返戻
					return Parts;
				};
				// 値を返さずに脱出する式（後始末の節が在れば其の節か本体が，`else` の節が在れば其の節と本体が，其の他は全ての部分が脱出する物）かの判定
				const auto IsJump = [&Syntax, &GetValParts](const NodeId Root) -> bool {
					std::vector<NodeId> Vals{Root};
					for(size_t I = 0; I < Vals.size(); ++I) for(const NodeId Part : GetValParts(Vals[I])) if(Part != NoNode) Vals.push_back(Part);
					// 内側の部分から決める，脱出する式
					std::unordered_set<NodeId> Jumps;
					for(std::vector<NodeId>::const_reverse_iterator It = Vals.rbegin(); It != Vals.rend(); ++It) {
						const std::vector<NodeId> Parts = GetValParts(*It);
						const bool HasFirst = Jumps.contains(Parts.front()), HasLast = Jumps.contains(Parts.back());
						// 実引数を取る語の内，`yield` は値を返す
						if(
							Syntax.Is(*It, Role::ValJump) ?
							!Syntax.Is(*It, Role::ArgListHost) || Syntax.Is(*It, Role::ValTakingJump) :
							Syntax.Is(Parts.back(), Role::EnsureSection) ?
							HasFirst || HasLast :
							Syntax.Is(Parts.back(), Role::ElseLikeClause) ? HasFirst && HasLast : std::ranges::all_of(
								Parts,
								[&Jumps](const NodeId Part) -> bool {
									return Jumps.contains(Part);
								}
							)
						) Jumps.insert(*It);
					}
					// 式の全体の脱出の返戻
					return Jumps.contains(Root);
				};
				// 救済される値（救済式の連なりは，外側の救済が代入の全体へ掛かる為に取らない）と，其れに認める括弧無の呼出の形（式だけの定義の本体は取らない）
				const NodeId Body = Syntax.GetNamedChild(Inner, 0);
				const uint8_t Command = IsRight ? static_cast<uint8_t>(Slot & BareForm::Command) : uint8_t{BareForm::None};
				// 救済の値には括弧無の呼出を，代入の右辺の救済される値には脱出を認めず，括弧を外しても同じ救済式を同じ位置の値と読む事の返戻
				if(
					CanPlace && HasForm(Body, Command) && HasForm(Syntax.GetNamedChild(Inner, 1), BareForm::None) && !(IsRight && IsJump(Body))
				) return false;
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
			const bool IsAsync = Syntax.IsWord(Lead, Word::AsyncModifier);
			const bool IsDecl = Syntax.IsWord(Lead, Word::StmtDeclHead) || IsAsync && Syntax.IsWord(AfterLeaf, Word::StmtDeclHead);
			const bool IsLetBracket = Syntax.IsWord(Lead, Word::ReassignableBinding) &&
			Syntax.IsTokenRole(Syntax.GetFirstEdge(AfterHead).Leaf, Role::OpeningBracketToken);
			// 指示文へ変わる文字列を包む括弧の保持の返戻
			if(Syntax.Is(Parent, Role::ExprStmt) && Syntax.Is(Inner, Role::QuotedStr)) return true;
			const ParenAncestorBoundary LeadBoundary = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::StatementLead);
			// メンバーの名前の修飾語と識別子をインデックスシグネチャの開始と読ませない括弧の照合
			if(IsAsync && Syntax.Is(AfterLeaf, Role::Identifier) && Syntax.Is(Paren, Role::TypeArgAmbiguousParen)) {
				const NodeId Name = LeadBoundary.Parent, Member = Syntax.GetParentOf(Name), Body = Syntax.GetParentOf(Member);
				// インデックスシグネチャの開始と読ませない括弧の保持の返戻
				if(
					(Syntax.Is(Body, Role::ClassMembers) || Syntax.Is(Body, Role::TypeMembers)) &&
					Syntax.GetFieldChild(Member, ChildRole::Name) == Name &&
					Syntax.IsTokenRole(Syntax.GetFirstEdge(Name).Leaf, Role::OpeningBracketToken)
				) return true;
			}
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
			} else if(Syntax.Is(LeadHost, Role::BodyAmbiguousControl)) {
				// 括弧の層を透過した継承元の全体
				NodeId Whole = LeadChild;
				while(Syntax.Is(Whole, Role::GroupingParen)) Whole = Syntax.GetNamedChild(Whole, 0);
				// 後に式が続く先頭の空のオブジェクトを，宣言の本体と読ませない括弧の保持の返戻
				if(
					const NodeId Object = Syntax.GetParentOf(Lead);
					Syntax.IsTokenRole(Lead, Role::OpeningBraceToken) && !Syntax.GetNamedChildCount(Object) &&
					(Whole != Object || Syntax.GetNextSibling(LeadChild) != NoNode)
				) return true;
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
			const LexicalEdge FollowingEdge = Syntax.GetFirstEdge(Follower);
			// 関数の外の名前かの判定
			const auto IsOutsideFunction = [&Syntax, Paren] -> bool {
				NodeId Up = Syntax.GetParentOf(Paren);
				while(Up != NoNode && !Syntax.Is(Up, Role::FunctionScope)) Up = Syntax.GetParentOf(Up);
				// 関数の範囲に囲まれない事の返戻
				return Up == NoNode;
			};
			// 名前の `await`，`yield` を，後のトークンを被演算子とする演算子と読ませない括弧の保持の返戻
			if(
				const bool IsAwait = Syntax.IsWord(Inner, Word::AwaitName);
				(IsAwait || Syntax.IsWord(Inner, Word::YieldName)) && Syntax.IsTokenRole(FollowingEdge.Leaf, Role::SameLineOperandWord) ||
				IsAwait && (Syntax.IsTokenRole(FollowingEdge.Leaf, Role::AwaitOperandLead) || Syntax.Is(Follower, Role::InterpolatedLiteral)) &&
				IsOutsideFunction()
			) return true;
			// 式の始まりに在る `async` の空の呼出の後の `:` を，処理系が非同期の関数の戻値の型の区切と読む括弧の保持の返戻
			if(
				const NodeId Callee = Syntax.Is(Inner, Role::CallExpr) ? Syntax.GetNamedChild(Inner, 0) : NoNode;
				Syntax.Is(Paren, Role::TypeArgAmbiguousParen) && Syntax.IsWord(Callee, Word::AsyncModifier) &&
				Syntax.IsTokenRole(FollowingEdge.Leaf, Role::ColonToken) && Syntax.Is(Syntax.GetNextSibling(Callee), Role::CallArgs) &&
				!Syntax.GetNamedChildCount(Syntax.GetNextSibling(Callee)) &&
				GetOperatorPrec(Syntax, Parent, Memo) <= Syntax.GetRules().ConditionalPrec
			) return true;
			if(
				Syntax.IsEdgeCharRole(FollowingEdge, Role::InstantiationContinuationLead) || FollowingEdge.Leaf != NoNode &&
				(Syntax.IsEdgeRole(FollowingEdge, Role::ExclamationToken) || Syntax.IsEdgeRole(FollowingEdge, Role::OptionalAccessToken)) &&
				Syntax.GetLastEdge(Follower).Leaf == FollowingEdge.Leaf
			) {
				for(NodeId Edge = Inner; Edge != NoNode; Edge = GetRightEdgeChild(Syntax, Edge)) {
					// 型引数の具体化を比較や呼出へ変える括弧の保持の返戻
					if(
						Syntax.Is(Edge, Role::Instantiation) ||
						Syntax.Is(Edge, Role::Construction) && Syntax.Is(GetRightEdgeChild(Syntax, Edge), Role::TypeArgList)
					) return true;
				}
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
		// 文の先頭に単独で置くと本体と読まれるクロージャーの括弧の保持の返戻
		if(
			Syntax.Is(Inner, Role::LambdaLiteral) && Syntax.Is(Inner, Role::ImplicitReturnCandidateExpr) &&
			(Syntax.Is(Parent, Role::StmtSeq) || Syntax.GetParentOf(Parent) == NoNode)
		) return true;
		// 型と式の文法の境界と，制限された被演算子の読みを保つ括弧の返戻
		if(
			Syntax.Is(Parent, Role::TypeSyntax) && !IsPostfixAtom(Syntax, Inner) || Syntax.Is(Parent, Role::RestrictedExprOperand) && (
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
		// 三項式の条件の後の `?` を除く，後置の `?` の受手の括弧の保持の返戻
		if(
			Syntax.Is(Next, Role::OptionalNavigationMark) && (
				!Syntax.Is(Parent, Role::TernaryExpr) || Syntax.GetChild(Parent, 0) != Paren ||
				Syntax.Is(Syntax.GetNextSibling(Next), Role::OptionalNavigationMark)
			) && ShouldPreservePostfixReceiver(Syntax, Paren, Parent)
		) return true;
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
				Syntax.Is(Parent, Role::ExceptionClause) || Syntax.Is(Parent, Role::OptionalCondParen) ||
				IsPostfixReceiver && !ShouldPreservePostfixReceiver(Syntax, Paren, Parent) || IsAfterOwnDelimiter || IsConstructible ||
				Syntax.Is(Parent, Role::UnwrappedSwitchSubject) || IsKeywordTypeCast(Syntax, Parent) ||
				// メンバーへのポインターを辿る演算子の右の原子式は，結合が変わらない
				Syntax.IsTokenRole(Prev, Role::PtrMemberAccess) && IsPostfixAtom(Syntax, Inner) ||
				// 括弧の型変換と確定する言語では，二項の演算子と紛れず，型の名前の要素アクセスとも読めない記号で始まる値だけを直接置ける
				Syntax.Is(Parent, Role::CastExpr) && !Syntax.Is(Parent, Role::KeywordCastOperand) &&
				!Syntax.IsEdgeCharRole(Syntax.GetFirstEdge(Inner), Role::CastOperandLead) &&
				!(Syntax.GetFirstChar(Inner) == '[' && Syntax.Is(Syntax.GetFieldChild(Parent, ChildRole::Type), Role::ExprTypeName))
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
			const NodeId Tail = LastLeafOf(Inner);
			Syntax.IsTokenRole(Tail, Role::RangeOperator) && Syntax.Is(Syntax.GetParentOf(Tail), Role::RangeLike)
		) {
			// 括弧の後のトークン（親に無ければ祖先の後）
			const NodeId Following = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::Following).Child;
			// 中身の末尾の終端の無い範囲が後続を取り込む括弧（範囲を閉じる区切の前は除く）と，後続の無い範囲自身の括弧の保持の返戻
			if(
				const unsigned char Close = Following == NoNode ? '\0' : Syntax.GetFirstChar(Syntax.GetNextSibling(Following));
				Close == '\0' ? Syntax.Is(Inner, Role::RangeLike) : Syntax.GetRules().OpenRangeClosers.find(Close) == std::string_view::npos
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
			// 内側の括弧を透過した右端が型引数を持つ名前か（後続に依らず型だけを読む変換の型は除く）
			bool HasTypeArgsTail = false;
			for(
				NodeId Edge = Follower == NoNode || Retaining.contains(Syntax.GetLexemeOf(Follower)) ? NoNode : Inner;
				!HasTypeArgsTail && Edge != NoNode && !Syntax.Is(Edge, Role::ComposedTypeCast);
				Edge = Syntax.Is(Edge, Role::GroupingParen) ? Syntax.GetNamedChild(Edge, 0) : GetRightEdgeChild(Syntax, Edge)
			) HasTypeArgsTail = Syntax.Is(Edge, Role::GenericName) || Syntax.Is(Edge, Role::GenericArgs);
			// 型引数の並びを保たせない後続の前で，右端が型引数を持つ名前の括弧（外すと型引数を比較と読ませる）の保持の返戻
			if(HasTypeArgsTail) return true;
		}
		if(
			const bool HasConflictingAngle = Syntax.GetRules().HasAngleListSyntax && HasAngleConflict(Syntax, Paren, AngleMemo);
			HasConflictingAngle && Syntax.Is(Paren, Role::TypeArgAmbiguousParen)
		) {
			// 外すと，括弧の前の比較の `<` から続く型引数の並びが，括弧の中又は後の比較の `>` で閉じる括弧の保持の返戻
			if(IsTypeArgItem(Syntax, Paren, Memo, ScanMemo.TypeArgItems)) return true;
			// 外すと，括弧の中の比較の `<` から続く型引数の並びが，括弧の中又は後の比較の `>` で閉じる括弧の保持の返戻
			if(
				const NodeId Open = SyntaxModel::GetTypeArgOpen(Syntax, Syntax.GetNextSibling(Inner), false);
				Open != NoNode && HasTypeArgClose(Syntax, Open, Paren, Memo, ScanMemo.TypeArgItems)
			) return true;
			// 一覧の要素の中と，型引数の後続と読める式を右に置く比較の左の，型引数と紛れる括弧（外すとカンマ・右の式の帰属が変わる）の保持
			// 型引数に式を取る言語は，`<` の前の名前がテンプレートか否かで読みが決まる為，カンマ式の要素を対象に含めない
			const ParenAncestorBoundary Following = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::Following);
			const bool IsListElement =
			Syntax.GetRules().TypeArgOperatorTokens.empty() && Following.Child != Paren && Syntax.Is(Following.Parent, Role::CommaExpr) ||
			Syntax.Is(Parent, Role::TypeArgLookalikeSlot) || Syntax.Is(Parent, Role::BinaryOperation) &&
			Syntax.IsTokenRole(Syntax.GetFieldChild(Parent, ChildRole::Operator), Role::GreaterThanToken) &&
			Syntax.GetFieldChild(Parent, ChildRole::Left) == Paren &&
			HasTypeArgOpener(Syntax, Syntax.GetFieldChild(Parent, ChildRole::Right), Memo);
			const NodeId List = Following.Parent;
			// 一覧の要素だけ，括弧自身と後続の兄弟の閉じを部分木の事実から照会する
			bool HasLaterClose = false;
			if(IsListElement) {
				HasAngleConflict(Syntax, List, AngleMemo);
				const NormalizationFacts::AngleFact &ParenFact = AngleMemo.at(Paren), &ListFact = AngleMemo.at(List);
				HasLaterClose = ParenFact.HasClose || ListFact.HasClose && Syntax.GetNode(Following.Child).Idx < ListFact.LastCloseChild;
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
					ShouldKeep =
					IsListElement && Syntax.Is(Node, Role::BinaryOperation) && !Syntax.GetNode(Node).Facts.Has(ConstraintKind::ValueSequence) &&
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
			// 型の部分又は型と変数を見分けれない名前かの判定
			const auto IsTypeLike = [&Syntax](const NodeId Node) -> bool {
				// 値と確定した名前を除く，型と読める中身かの返戻
				return Syntax.Is(Node, Role::CastTypePart) ||
				Syntax.Is(Node, Role::Identifier) && !Syntax.GetNode(Node).Facts.GetExtra().HasSettledMeaning;
			};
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
				(IsTypeLike(Inner) || Syntax.Is(Inner, Role::GenericFunction)) && Syntax.GetNamedChild(Paren, 0) == Inner &&
				Syntax.IsTokenRole(Follower, Role::CastContinuationToken) &&
				!Syntax.IsTokenRole(Syntax.GetNextSibling(Follower), Role::SpreadToken) && (!IsUpdateOperand || HasUpdateFollower)
			) return true;
			// 中身の右端に保つ型と変数を見分けれない名前の括弧を持ち，`*`，`&`，`-`，`+` が続く括弧（外すと右端の括弧と記号を型の変換と単項の演算と読ませ，後続を変換の被演算子へ取り込む）の保持の返戻
			if(
				const NodeId TailLeaf = Syntax.GetLastEdge(Inner).Leaf,
				TailParen = Syntax.GetParentOf(TailLeaf),
				TailInner = Syntax.GetNamedChild(TailParen, 0);
				TailLeaf != Inner && Syntax.Is(TailParen, Role::CastAmbiguousParen) && IsTypeLike(TailInner) &&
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
				if(Syntax.Is(LeftParen, Role::CastAmbiguousParen) && (IsTypeLike(LeftInner) || Syntax.Is(LeftInner, Role::GenericFunction))) {
					return true;
				}
			}
		}
		if(Syntax.Is(Parent, Role::ColonSensitiveInterpolation)) {
			// 補間の書式の区切と紛れる最上位の `:` の括弧（対の括弧・添字の範囲・文字列の中は除く）の保持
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
					// 対の括弧・添字の範囲・文字列の中へ降りない事の返戻
					return Node == Inner || !HasOpeningBracketPair(Syntax, Node) && !Syntax.Is(Node, Role::RangeLike) &&
					!Syntax.IsEdgeCharRole(Syntax.GetFirstEdge(Node), Role::InterpolationOpaqueLead) ? WalkStep::Descend : WalkStep::Skip;
				}
			);
			// 書式の区切と紛れる括弧の保持の返戻
			if(HasColon) return true;
		}
		// 区切だけが続く値の位置か（右端迄取る式も外せる）
		const bool IsClosedValSlot = Syntax.Is(Parent, Role::ParenValSlot) && (
			Next == NoNode || Syntax.IsNamed(Next) || Syntax.GetLexemeOf(Next).empty() || Syntax.IsTokenRole(Next, Role::ExprTerminator) ||
			Syntax.IsTokenRole(Next, Role::ColonToken) &&
			(Syntax.Is(Parent, Role::TernaryExpr) || Syntax.Is(Parent, Role::ConditionalExpr)) ||
			Syntax.IsTokenRole(Next, Role::ClosedValTerminator)
		);
		// 括弧の直後の構文（親の末尾なら祖先の後続）
		const ParenAncestorBoundary Following = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::Following);
		// 文の並びの次の文は，現在の式の後続に含めない
		const NodeId AfterNode =
		Following.Child == NoNode || Following.Parent == Syntax.GetRoot() || Syntax.Is(Following.Parent, Role::StmtHost) ?
		NoNode :
		Syntax.GetNextSibling(Following.Child);
		// 見出の右端の実引数の無いマクロが本体を後置クロージャーとして取り込む括弧の保持の返戻
		if(
			Syntax.Is(Paren, Role::OperatorBoundaryParen) && AfterNode != NoNode && Syntax.GetFirstChar(AfterNode) == '{' &&
			Syntax.Is(Syntax.GetParentOf(LastLeafOf(Inner)), Role::MacroCall) && IsInBraceHeader()
		) return true;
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
		// 中身の右端の式が，後の `=>`（PHP の `yield` のキーの区切，C# のラムダの矢印，Ruby のハッシュのキーの区切），Ruby の照合の記号，代入より弱い語の論理演算，問合せの継続の語（節の先頭に在る物を含む），代入の右辺に続く救済の語又は `!` の被演算子に続く型検査の語を自身の続きとして取り込む事の防止
		const bool IsBeforeLogicalWord = Syntax.IsWord(AfterNode, Word::LogicalWord);
		const bool IsBeforeRescue = Syntax.Is(Following.Parent, Role::RescueExpr);
		// 前置の `!` より強く結合する型検査の語の前か
		const bool IsBeforeTypeTest = Syntax.GetRules().TypeTestOperandPrec && Syntax.IsWord(AfterNode, Word::TypeTest);
		if(
			IsBeforeLogicalWord || IsBeforeRescue || IsBeforeTypeTest || Syntax.Is(Following.Parent, Role::LowPrecPatternTest) ||
			Syntax.IsTokenRole(AfterNode, Role::FatArrowToken) ||
			Syntax.IsWord(Syntax.GetChildCount(AfterNode) ? Syntax.GetChild(AfterNode, 0) : AfterNode, Word::QueryContinuation)
		) {
			for(NodeId Edge = Inner; Edge != NoNode; Edge = GetRightEdgeChild(Syntax, Edge)) {
				// 後続を取り込む式（右辺が救済式の代入は，次の救済の語を取り込まず，語の論理演算・照合・キーの区切を救済の値へ取り込む処理系が在る）を包む括弧の保持の返戻
				if(
					IsBeforeRescue ?
					(Syntax.Is(Edge, Role::AssignmentOperation) || Syntax.Is(Edge, Role::CompoundAssignment)) &&
					!Syntax.Is(GetRightEdgeChild(Syntax, Edge), Role::RescueExpr) :
					IsBeforeLogicalWord ? Syntax.Is(Edge, Role::PrefixAbsorbsLogicalWord) || Syntax.Is(Edge, Role::RescueExpr) : IsBeforeTypeTest ?
					Syntax.IsTokenRole(Syntax.GetChild(Edge, 0), Role::ExclamationToken) :
					Syntax.Is(Edge, Role::OpenPrefixExpr) || Syntax.Is(Edge, Role::RescueExpr)
				) return true;
			}
		}
		// 右端が型の式（単項・二項等を挟む物を含む）は，括弧の後の記号が其の型の続きに為れれば外すと型へ取り込む
		NodeId Follower = Following.Child == NoNode ? NoNode : Syntax.GetNextSibling(Following.Child);
		while(Follower != NoNode && Syntax.GetChildCount(Follower)) Follower = Syntax.GetChild(Follower, 0);
		const bool IsAngle = Follower != NoNode && Syntax.IsTokenRole(Follower, Role::OpeningAngleLead);
		const bool IsName = Follower != NoNode && Syntax.GetRules().IsFusionNameStart(Syntax.GetFirstChar(Follower));
		const bool IsContinuation =
		Follower != NoNode && Syntax.GetRules().TypeContinuationTokens.contains(Syntax.GetLexemeOf(Follower));
		// 式の右端は，後続が型の続きに為れる時だけ辿る（重なった括弧毎の走査を避ける）
		const NodeId TailType = IsAngle || IsName || IsContinuation ? GetOpenTypeTail(Syntax, Inner) : NoNode;
		if(TailType != NoNode) {
			// 右端の語
			NodeId TailWord = TailType;
			while(GetRightEdgeChild(Syntax, TailWord) != NoNode) TailWord = GetRightEdgeChild(Syntax, TailWord);
			// 型の続きとして取り込まれる記号・語を後に持つ括弧の保持の返戻
			if(IsContinuation || IsAngle && CanTakeTypeArgs(Syntax, TailType) || TakesAssertionName(Syntax, TailWord, Follower)) {
				return true;
			}
		}
		if(Syntax.Is(Paren, Role::GroupingPattern)) {
			// 名前が後に続く括弧の唯一の要素の，名前の定数パターン（他の式は，式の括弧が包む）・`_`・型のパターンを包む括弧（外すと型変換と読まれる）の保持の返戻
			if(
				Syntax.IsTokenRole(Syntax.GetNextSibling(Paren), Role::ClosingParenToken) && (
					Syntax.Is(Inner, Role::ConstantPattern) || Syntax.Is(Inner, Role::DiscardPattern) ||
					Syntax.GetChildCount(Inner) == 1 && Syntax.GetFieldChild(Inner, ChildRole::Type) != NoNode
				)
			) return true;
			// 型検査と `case` の直後の `_` は，全ての値に合うパターンでなく名前と読まれる
			const bool IsReadAsName =
			Syntax.Is(Inner, Role::DiscardPattern) && (Syntax.Is(Parent, Role::PatternTest) || Syntax.IsWord(Prev, Word::Case));
			bool HasCombinatorConflict = false;
			if(Syntax.Is(Parent, Role::PatternCombinator) && Syntax.Is(Inner, Role::PatternCombinator)) {
				const int OuterPrec = GetOperatorPrec(Syntax, Parent, Memo), InnerPrec = GetOperatorPrec(Syntax, Inner, Memo);
				// 左結合の `and`，`or` の右の同格のパターンは，括弧で結合を変える
				HasCombinatorConflict = InnerPrec < OuterPrec || InnerPrec == OuterPrec && Syntax.GetNamedChild(Parent, 0) != Paren;
			}
			// 名前と読まれる `_` と，結合子の間の結合を変えるパターンの括弧だけを保持する事の返戻（型検査の右のパターンは全体で１つの被演算子を成す）
			return IsReadAsName || HasCombinatorConflict;
		}
		if(
			const NodeId Lead = Syntax.GetFirstEdge(Inner).Leaf;
			Syntax.IsTokenRole(Lead, Role::OpenRangeToken) || Syntax.IsTokenRole(Lead, Role::OpeningBraceToken)
		) {
			// 前置のラベル・アノテーションを透過した，括弧で始まる最も外の式
			ParenAncestorBoundary Host = GetParenAncestorOf(Syntax, Paren, ParenAncestorKind::StatementLead);
			while(Syntax.Is(Host.Parent, Role::LabeledPrefix)) {
				Host = GetParenAncestorOf(Syntax, Host.Parent, ParenAncestorKind::StatementLead);
			}
			// 並びの要素の先頭で始点の無い範囲を値の展開やスライスと，分岐の枝の値の先頭でラムダを本体のブロックと読ませない括弧の保持の返戻
			if(
				Syntax.IsTokenRole(Lead, Role::OpenRangeToken) ?
				Syntax.Is(Host.Parent, Role::SpreadableList) :
				Syntax.Is(Host.Parent, Role::CaseArm) && Syntax.Is(Host.Child, Role::BodyWrapper)
			) return true;
		}
		// マクロの展開が括弧の外へ現す演算子の，最も弱い優先順位
		const int ExposedPrec = Syntax.GetNode(Paren).Facts.GetExtra().ExposedPrec;
		// 文頭のトークン・括弧を要する中身（カンマ式を直に受ける位置のカンマ式と，カンマを現すマクロの展開を除く），左辺式だけを置ける位置の左辺式でない式（デコレーターの対象では，文法が括弧無で認めない式），定数パターンの被演算子の位置で読みが変わる式（片端の範囲は，次の語を他端に，又は前の記号をスライスのパターンに読まれる），負の演算子の直後で型・値を変え得る数値と，畳込式の被演算子に置けない式（キャスト式より弱い式と，１語・後置の連鎖・キャスト式でない演算子の無い式）の括弧の保持の返戻
		if(
			Syntax.Is(Parent, Role::ExprStmt) && Syntax.Is(Inner, Role::ExprStmtLiteral) || Syntax.Is(Parent, Role::LeftHandSideSlot) &&
			!(Syntax.Is(Parent, Role::DeclDecorator) ? IsBareDecoratorExpr(Syntax, Inner) : IsLeftHandSideExpr(Syntax, Inner)) ||
			Syntax.Is(Parent, Role::ConstantPattern) && (
				Syntax.Is(Inner, Role::NonConstantPatternOperand) || Syntax.Is(Inner, Role::RangeExpr) && Syntax.GetNamedChildCount(Inner) < 2
			) || Syntax.Is(Parent, Role::PrefixUnary) && IsNegatedNumChange(Syntax, Prev, Inner) ||
			Syntax.Is(Inner, Role::ParenInnerNoUnwrap) && !(Syntax.Is(Inner, Role::GreedyTailExpr) && IsClosedTail) &&
			!(Syntax.Is(Inner, Role::CommaExpr) && IsBareCommaExprSlot(Syntax, Parent)) ||
			!ExposedPrec && !IsBareCommaExprSlot(Syntax, Parent) || Syntax.Is(Parent, Role::FoldExpr) && (
				ExposedPrec < Syntax.GetRules().FoldOperandPrec || GetOperatorPrec(Syntax, Inner, Memo) ?
				std::min(GetOperatorPrec(Syntax, Inner, Memo), ExposedPrec) < Syntax.GetRules().FoldOperandPrec :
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
			// 束縛の値（`let x = v else { … }`）に直接置けない，`}` で終わる式と短絡の論理演算の括弧の保持の返戻
			if(
				Syntax.IsTokenRole(AfterNode, Role::ElseKeyword) && (
					Syntax.HasLastTokenRole(Inner, Role::ClosingBraceToken) ||
					Following.Child == Paren && Syntax.IsTokenRole(Syntax.GetFieldChild(Inner, ChildRole::Operator), Role::LazyLogicalOperator)
				)
			) return true;
			// 文頭に置くと閉じの `}` で文を終える式か（波括弧のマクロは，後置の `.`・`?` が続けば式の儘である）
			const auto EndsStmt = [&Syntax](const NodeId Node) -> bool {
				// ブロックの式かの返戻
				if(!Syntax.Is(Node, Role::MacroCall)) return Syntax.Is(Node, Role::StmtEndingBlock);
				const NodeId Host = Syntax.GetParentOf(Node);
				// 後置の式の受手でない波括弧のマクロかの返戻
				return Syntax.HasLastTokenRole(Node, Role::ClosingBraceToken) && !Syntax.Is(Host, Role::FieldExpr) &&
				!Syntax.Is(Host, Role::PostfixAwait) && !Syntax.Is(Host, Role::PostfixTry);
			};
			// 値を取る脱出の内，見出で直後の波括弧を値に取らない `break` かの判定
			const auto IsBreak = [&Syntax](const NodeId Node) -> bool {
				// 語で始まる脱出の式の語の照合結果の返戻
				return Syntax.Is(Node, Role::OptionalValJump) && Syntax.IsTokenRole(Syntax.GetChild(Node, 0), Role::BreakKeyword);
			};
			// 式から右端の連なりを上り，見出の値の右端に在るか（本体の波括弧の直前に在るか）と，其の途中の値を取る脱出の式の有無の取得
			const auto GetHeaderTail = [&Syntax](NodeId Edge) -> std::pair<bool, bool> {
				bool HasJump = false;
				while(true) {
					const ParenReading<View> Read(Syntax, Edge, NormalizationFacts::ParenFactKind::RightJump);
					const NodeId Up = Syntax.GetParentOf(Edge);
					Read.DependOn(Up);
					// 見出に達した事の返戻
					if(Up != NoNode && Syntax.Is(Up, Role::BodyAmbiguousControl)) return {true, HasJump};
					// 見出の値の右端でない事の返戻
					if(Up == NoNode || Syntax.Is(Up, Role::ScopeBody) || GetRightEdgeChild(Syntax, Up) != Edge) return {false, HasJump};
					HasJump = HasJump || Syntax.Is(Up, Role::OptionalValJump);
					Edge = Up;
				}
			};
			// 左端の，文を終える式
			NodeId Lead = Inner;
			std::vector<NodeId> LeadPath;
			while(!ScanMemo.BlockLead.contains(Lead)) {
				const ParenReading<View> Read(Syntax, Lead, NormalizationFacts::ParenFactKind::BlockLead);
				LeadPath.push_back(Lead);
				if(EndsStmt(Lead) || !Syntax.IsNamed(Syntax.GetChild(Lead, 0))) break;
				Lead = Syntax.GetChild(Lead, 0);
				Read.DependOn(Lead);
			}
			if(ScanMemo.BlockLead.contains(Lead)) Lead = ScanMemo.BlockLead.at(Lead);
			for(const NodeId Visited : LeadPath) ScanMemo.BlockLead.emplace(Visited, Lead);
			if(EndsStmt(Lead)) {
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
				// 文頭のブロック・波括弧のマクロの式の括弧（閉じの `}` で文が終わり，後続が別の文へ離れる）の保持の返戻
				if(
					Syntax.Is(Syntax.GetParentOf(Top), Role::BlockExprStmtHost) &&
					(LastLeafOf(Top) != LastLeafOf(Paren) || LastLeafOf(Inner) != LastLeafOf(Lead))
				) return true;
				// 見出の値の右端に在る `break` の値の頭のブロック（括弧を外すと見出の本体に為る）の括弧の保持の返戻
				if(
					const NodeId Jump = Syntax.GetParentOf(Top);
					IsBreak(Jump) && Syntax.GetFirstChar(Inner) == '{' && GetHeaderTail(Jump).first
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
				// 中身の右端を下り，括弧を外すと本体の波括弧の直前に出るパスの式，其の途中の値を取る脱出の式，値の頭がブロックの `break` の探索
				bool HasTailPath = false, HasBlockBreak = false, IsJumpTail = false;
				for(NodeId Tail = Inner; Tail != NoNode && !HasTailPath && !HasBlockBreak; Tail = GetRightEdgeChild(Syntax, Tail)) {
					const ParenReading<View> Read(Syntax, Tail, NormalizationFacts::ParenFactKind::RightJump);
					IsJumpTail = IsJumpTail || Syntax.Is(Tail, Role::OptionalValJump);
					HasTailPath = Syntax.Is(Tail, Role::StructLiteralPath);
					HasBlockBreak = IsBreak(Tail) && Syntax.GetFirstChar(GetRightEdgeChild(Syntax, Tail)) == '{';
				}
				if(HasTailPath || HasBlockBreak) {
					const auto [IsHeaderTail, HasOuterJump] = GetHeaderTail(Paren);
					// 値を取る脱出の値はパスに続く波括弧を構造体リテラルと読み，`break` は直後の波括弧を値に取らない為，括弧を外すと此れ等を見出の値の右端へ出す括弧の保持の返戻
					if(IsHeaderTail && (HasBlockBreak || IsJumpTail || HasOuterJump)) return true;
				}
			}
		}
		// 単項・ブロックの実引数の記号と値の記号の融合を防ぐ最内の括弧の保持の返戻
		if(
			(Syntax.Is(OperatorParent, Role::UnaryPreOrUpdate) || Syntax.Is(OperatorParent, Role::BlockArg)) &&
			!Syntax.IsNamed(Syntax.GetChild(OperatorParent, 0)) &&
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
			// 角括弧と前のトークンの読違，単項・範囲の記号と中身の記号の融合，`try`・`await`・型の変換と，前置・後置の演算子の被演算子の `consume`・`each` の結合の変化を防ぐ括弧の保持の返戻
			if(
				const NodeId Before = Syntax.GetPrevSibling(Top);
				Syntax.IsTokenRole(Before, Role::SquareConflictToken) &&
				Syntax.IsEdgeCharRole(Syntax.GetFirstEdge(Inner), Role::OpeningSquareLead) || Syntax.Is(Paren, Role::OperatorBoundaryParen) && (
					Syntax.Is(Inner, Role::AwaitTryCastExpr) ||
					Syntax.Is(Inner, Role::WordPrefixedOperand) && GetOperatorPrec(Syntax, OperatorParent, Memo) > 15 || // 中置の演算子より強い前置１６と後置１７
					Syntax.Is(Parent, Role::RangeOrUnaryExpr) && Next != NoNode &&
					Syntax.GetRules().CanFuseOperatorChar(Syntax.GetFirstChar(Next)) &&
					Syntax.GetRules().CanFuseOperatorChar(Syntax.GetLastChar(Inner)) ||
					Syntax.Is(Syntax.GetParentOf(Top), Role::RangeOrUnaryExpr) && (
						(
							Syntax.GetRules().CanFuseOperatorChar(Before == NoNode ? '\0' : Syntax.GetLastChar(Before)) ||
							Syntax.HasLastTokenRole(Before, Role::MemberAccessTail)
						) && Syntax.GetRules().CanFuseOperatorChar(Syntax.GetFirstChar(Inner)) ||
						// 点で始まる演算子だけが，後の点を演算子の字に含める
						Before != NoNode && Syntax.GetFirstChar(Before) == Syntax.GetRules().Operators.MemberAccess.front() &&
						Syntax.GetFirstChar(Inner) == Syntax.GetRules().Operators.MemberAccess.front()
					)
				)
			) return true;
		}
		const std::unordered_map<std::string_view, int> &Precs = Syntax.GetRules().OperatorPrec;
		// ノード自身の名前付でない演算子のトークンの優先順位（無ければ０）を返す関数
		const auto GetOwnOperatorPrec = [&Syntax, &Precs](const NodeId Node) -> int {
			for(const NodeId Child : Syntax.GetChildrenOf(Node)) {
				const std::unordered_map<std::string_view, int>::const_iterator Found =
				Syntax.IsNamed(Child) ? Precs.end() : Precs.find(Syntax.GetLexemeOf(Child));
				// 演算子の優先順位の返戻
				if(Found != Precs.end()) return Found->second;
			}
			// 演算子の無い事の返戻
			return 0;
		};
		// パターンが直接包む式の括弧は，中の二項・条件・型検査・型変換の演算子が，パターンを右端に置く型検査・関係パターンの演算子以下の優先順位なら，外すと其の外で結合する為に保持する
		if(Syntax.Is(Parent, Role::ExprOperandPattern) && Syntax.Is(Inner, Role::PatternOperandOperator)) {
			NodeId Test = Parent;
			// 囲みの記号で閉じるパターンの中は，外の型検査の演算子と結合しない
			while(Test != NoNode && !Syntax.Is(Test, Role::PatternTest)) {
				Test = Syntax.IsNamed(Syntax.GetChild(Test, Syntax.GetChildCount(Test) - 1)) ? Syntax.GetParentOf(Test) : NoNode;
			}
			// 型検査・関係パターンの演算子以下の優先順位の演算を包む括弧の保持の返戻
			if(
				const int TestPrec = Test == NoNode ? 0 : GetOwnOperatorPrec(Test), InnerOperatorPrec = GetOwnOperatorPrec(Inner);
				TestPrec && InnerOperatorPrec && InnerOperatorPrec <= TestPrec
			) return true;
		}
		// PHP の `instanceof` は，左の被演算子の二項の算術と否定より強く結合する
		const int TestPrec = Syntax.GetRules().TypeTestOperandPrec;
		// 条件の中の束縛の値は，左の被演算子を持つ演算の内，論理積より強い物だけを直接置ける（前置の `|a| b`，`..b` は後続だけが結合を変える）
		const bool IsCondBindingOperation = Syntax.Is(OperatorParent, Role::BindingCond) &&
		(Syntax.Is(Inner, Role::InfixOperator) || Syntax.Is(Inner, Role::RangeExpr) && Syntax.IsNamed(Syntax.GetChild(Inner, 0)));
		// アノテーションの付先は文と式で共通に判定済で，アノテーション自身は演算子の結合に関わらない
		const int ParentPrec = OperatorParent == NoNode ||
		Syntax.Is(OperatorParent, Role::LabeledPrefix) && Syntax.Is(Syntax.GetChild(OperatorParent, 0), Role::Annotation) ?
		0 :
		TestPrec && Syntax.IsWord(Syntax.GetFieldChild(OperatorParent, ChildRole::Operator), Word::TypeTest) ?
		TestPrec :
		IsCondBindingOperation ? Precs.at(Syntax.GetRules().Operators.LogicalAnd) : GetOperatorPrec(Syntax, OperatorParent, Memo);
		int InnerPrec = GetOperatorPrec(Syntax, Inner, Memo);
		// 優先順位の分からない内側の中置の演算子（結合を確定出来ずテキストの儘保つ演算子の連鎖を含む）か
		const bool IsUnknownInfix = Syntax.GetNode(Inner).Facts.HasUnreadNames || !InnerPrec && Syntax.Is(Inner, Role::InfixOperator);
		// マクロの展開が括弧の外へ現す演算子は，中身の演算子と同じく外側の演算子と結合を争う（カンマと，結合の定まらない展開は，直に置ける位置だけが此処に達する）
		if(ExposedPrec < (InnerPrec ? InnerPrec : RareSyntaxFacts::AtomPrec)) InnerPrec = std::max(ExposedPrec, 1);
		// 分岐の追加の条件と `throw` の式の値に直接置けない，条件演算以下の優先順位の式の括弧の保持の返戻
		if(Syntax.Is(OperatorParent, Role::ConditionalFreeSlot) && InnerPrec && InnerPrec <= Syntax.GetRules().ConditionalPrec) {
			return true;
		}
		// 値全体を占め，演算子の被演算子として優先順位の照合を要しない式の場合の返戻
		if(
			IsClosedTail && Syntax.Is(Inner, Role::GreedyTailExpr) &&
			(IsClosedValSlot || ParentPrec < 2 && !Syntax.Is(OperatorParent, Role::InfixOperator))
		) return false;
		// 定数式の文法と，幅の条件式の偽の枝へ後続の初期化を取り込まない境界を保つ括弧（任意の式を取る `new` の最初の長さは除く）の返戻
		if(
			const bool IsWidth = Syntax.Is(OperatorParent, Role::SizedDeclarator) && Syntax.HasField(Operand, ChildRole::Length);
			(
				IsWidth ||
				Syntax.Is(OperatorParent, Role::ConstantExprSlot) && !Syntax.Is(Syntax.GetParentOf(OperatorParent), Role::KeywordUnary)
			) && (
				Syntax.Is(Inner, Role::CommaExpr) || InnerPrec && InnerPrec < Syntax.GetRules().ConditionalPrec ||
				IsWidth && InnerPrec == Syntax.GetRules().ConditionalPrec &&
				Syntax.IsTokenRole(Syntax.GetNextSibling(OperatorParent), Role::AssignmentToken)
			)
		) return true;
		// 内側と親の優先順位からのラッパーの判定
		const bool IsIterationHeaderParent = Syntax.Is(OperatorParent, Role::IterationHeader);
		if(Syntax.GetRules().RequiredValParenPrecs.contains(InnerPrec) && !IsIterationHeaderParent) {
			// 語の論理演算・語の否定を直接置ける位置（条件・語の論理演算の被演算子等，パターンの照合を含む物と語の否定に置く論理演算は除く）か
			const bool IsWordUnary = Syntax.Is(Inner, Role::UnaryVal);
			const bool CanPlaceWord = Syntax.Is(Paren, Role::CommandArgParen) && GetBareSlot(Syntax, Paren) & BareForm::Negated &&
			(IsWordUnary || !Syntax.Is(Parent, Role::UnaryVal)) && !View::HasNodeMatching(
				Syntax,
				Inner,
				[&Syntax](const NodeId Node) -> bool {
					// パターンの照合かの返戻
					return Syntax.Is(Node, Role::LowPrecPatternTest);
				}
			);
			// 構文で指定した優先順位の囲みの保持と，其の位置で後続を取り込まない語の否定の囲みの除去の返戻
			if(!CanPlaceWord || IsWordUnary) return !CanPlaceWord;
		}
		// 優先順位の分からない中置の演算子の，原子式でない被演算子の括弧と，値の位置を挟んで右の値を取る語の，代入より弱い語の論理演算の括弧の保持の返戻
		if(!ParentPrec) {
			return Syntax.Is(OperatorParent, Role::InfixOperator) ?
			!IsPostfixAtom(Syntax, Inner) :
			IsUnknownInfix && Syntax.IsWord(Syntax.GetFieldChild(Inner, ChildRole::Operator), Word::LogicalWord) &&
			Syntax.Is(OperatorParent, Role::ParenValSlot) && Syntax.Is(Syntax.GetParentOf(OperatorParent), Role::OpenPrefixExpr);
		}
		// 優先順位の分からない内側の中置の演算子の括弧の保持の返戻
		if(IsUnknownInfix) return true;
		if(!InnerPrec) InnerPrec = UnknownInnerPrec;
		// 累乗を外側から取れる単項の記号で始まる式か（単項を左に置けない JavaScript，TypeScript と誤読する PHP は対象外）
		const auto HasSignOverPower = [&Syntax](const NodeId Node) -> bool {
			const std::string_view Sign = Syntax.GetLexemeOf(Syntax.GetChild(Node, 0));
			// 累乗より弱い記号かの返戻
			return !Sign.empty() && Syntax.GetRules().SignsOverPower.find(Sign) != std::string_view::npos;
		};
		// 条件演算の枝は，条件演算の優先順位でなく，枝の文法が取る式の優先順位と照合する
		const int BranchPrec = GetBranchPrec(Syntax, OperatorParent, Operand), OperandPrec = BranchPrec ? BranchPrec : ParentPrec;
		bool ShouldKeep = InnerPrec < OperandPrec && !(ParentPrec == 16 && InnerPrec == 15 && HasSignOverPower(OperatorParent)); // 前置１６と累乗１５の結付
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
			// 優先順位の分からない逆側の演算子は，其の上限で照合する
			ShouldKeep = std::abs(GetOppositePrecOf(Syntax, OperatorParent, IsLeftOperand)) >= InnerPrec;
		}
		// 内側の右端の弱い式が，括弧の後に続く演算子（親が括弧で終わるなら親の右隣）を取り込む括弧の保持
		// 型検査の式のパターンの中の結合子は式の演算子でなく，型検査以下の優先順位の後続を取り込まない
		if(
			const int FollowingPrec =
			Syntax.GetNextSibling(Operand) == NoNode ? GetOppositePrecOf(Syntax, OperatorParent, false) : IsLeftOperand ? ParentPrec : 0
		) for(
			NodeId Edge = Inner;
			!ShouldKeep && Edge != NoNode && !Syntax.Is(Syntax.GetParentOf(Edge), Role::PatternTest);
			Edge = GetRightEdgeChild(Syntax, Edge)
		) {
			// 波括弧の無い本体で終わる式（Kotlin の `if(a) b else c`，`fun() = a`）は優先順位に依らず後続を本体へ，累乗より弱い単項は後続の累乗を被演算子へ取り込む
			const NodeId Body = GetRightEdgeChild(Syntax, Edge);
			ShouldKeep = (Syntax.Is(Body, Role::BodyWrapper) || Syntax.IsWord(Syntax.GetChild(Body, 0), Word::ExprBody)) &&
			GetRightEdgeChild(Syntax, Body) != NoNode || FollowingPrec == Syntax.GetRules().PowerPrec && HasSignOverPower(Edge);
			if(ShouldKeep || Edge == Inner) continue;
			const int EdgePrec = GetOperatorPrec(Syntax, Edge, Memo);
			if(!EdgePrec && !Syntax.Is(Edge, Role::BinaryExpr)) break;
			// 優先順位の分からない後続の演算は，其の上限で照合する
			ShouldKeep = EdgePrec && EdgePrec < std::abs(FollowingPrec);
		}
		// 累乗の左辺の単項の括弧（結合の変化と JavaScript，TypeScript の構文破壊を防ぐ）の保持
		if(!ShouldKeep && IsPower && IsLeftOperand && InnerPrec == 16) ShouldKeep = true; // 累乗の左辺に在る前置式の優先順位
		// 演算子のトークンの優先順位に基付く，同格の結合方向の保持
		if(!ShouldKeep && InnerPrec == ParentPrec && !IsIterationHeaderParent) {
			// 非結合の比較・シフト・範囲
			const bool IsNonAssoc = Syntax.GetRules().NonAssocPrecs.contains(ParentPrec) || Syntax.Is(Inner, Role::RangeExpr);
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
			ParentPrec != 16 && (IsPower || Syntax.GetRules().RightAssocPrecs.contains(ParentPrec) ? IsLeftOperand : !IsLeftOperand); // 前置の優先順位以外の同格の結合
		}
		// 結合の弱い前置の語は，中身が原子でも後続の演算を被演算子へ取り込む
		const bool IsLowPrefix = Syntax.Is(OperatorParent, Role::LowKeywordPrec) && Syntax.Is(OperatorParent, Role::UnaryVal);
		// 言語固有の同格演算子・誤読・構文制約と逆側の結合を保つ括弧の保持の返戻
		return ShouldKeep || std::ranges::find(Syntax.GetRules().ProtectedPrecPairs, std::pair{ParentPrec, InnerPrec}) !=
		Syntax.GetRules().ProtectedPrecPairs.end() || GetOppositePrecOf(Syntax, OperatorParent, IsLeftOperand && !IsLowPrefix) >
		(IsLowPrefix && ParentPrec < InnerPrec ? ParentPrec : InnerPrec);
	}

	/**
	 * 変換の実引数を戻値の並びとして取り込む型の判定関数（整形仕様 6.4.6）
	 * 型の深さ D に対し期待値 O(D + 1)
	 * @param Syntax 構文モデル
	 * @param Node 外す括弧
	 * @param Inner 括弧の中の型
	 * @return 変換の型の末尾が戻値の無い関数型なら `true`
	 * @throws std::bad_alloc 経路のメモリーを確保出来ない場合
	 * @throws std::length_error 経路の要素数上限を超える場合
	 * @throws std::out_of_range 識別子がノード表に無い場合
	 */
	template<class View> bool SyntaxNormalizer::NeedsResultParen(const View &Syntax, const NodeId Node, const NodeId Inner) const {
		PrepareParenAncestors(Syntax);
		const NodeId Owner = GetParenAncestorOf(Syntax, Node, ParenAncestorKind::TypeRightBoundary).Parent;
		// 変換の直前に無い型の返戻
		if(!Syntax.Is(Owner, Role::TypeConversion)) return false;
		const NodeId Callable = Syntax.GetParentOf(GetTypeEdge(Syntax, Inner, Syntax.EditNormalizationFacts().Parens->Scan).Edge);
		// 戻値の無い関数型かの返戻
		return Syntax.Is(Callable, Role::FunctionType) && Syntax.GetFieldChild(Callable, ChildRole::Result) == NoNode;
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
		std::vector<NodeId> Layers{Node};
		while(Syntax.Is(Inner, Role::GroupingTypeParen)) {
			const NodeId Content = GetTypeParenContent(Syntax, Inner);
			if(Content == NoNode) break;
			Layers.push_back(Inner);
			Inner = Content;
		}
		bool IsOperand = false, ShouldKeep = false;
		NodeId Edge = NoNode; // 合併・交差・条件型を包み得る括弧の中の型の右端
		if(Syntax.Is(Node, Role::AlgebraicTypeParen)) {
			ShouldKeep = LeadsAliasWithTypeWord(Syntax, Node, Inner);
			// 制約付の `infer` の右端と，途中の関数型の共有
			const NormalizationFacts::TypeEdgeFact EdgeFact = GetTypeEdge(Syntax, Inner, Syntax.EditNormalizationFacts().Parens->Scan);
			Edge = EdgeFact.Edge;
			bool IsReopened = EdgeFact.HasCallable;
			// 条件型の祖先の右端の追跡
			if(Syntax.Is(Edge, Role::InferredType) && Syntax.GetNamedChildCount(Edge) == 2) {
				const ParenAncestorBoundary Boundary = GetParenAncestorOf(Syntax, Node, ParenAncestorKind::TypeRightBoundary);
				const ParenAncestorBoundary Callable = GetParenAncestorOf(Syntax, Node, ParenAncestorKind::TypeRightCallable);
				IsReopened =
				IsReopened || Syntax.Is(Callable.Parent, Role::CallableType) && !Syntax.Is(Callable.Parent, Role::ConditionalType) &&
				Syntax.GetChild(Callable.Parent, Syntax.GetChildCount(Callable.Parent) - 1) == Callable.Child;
				if(Syntax.Is(Boundary.Parent, Role::ConditionalType)) {
					ShouldKeep = ShouldKeep || IsReopened && Syntax.GetFieldChild(Boundary.Parent, ChildRole::Right) == Boundary.Child;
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
			// 戻値の型の無い関数の型で終わる物は，外すと後続の `(` を戻値の型の並びと読む為に保つ
			if(!ShouldKeep) ShouldKeep = NeedsResultParen(Syntax, Node, Inner);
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
				const KindDef *const OuterDef = Syntax.GetDefOf(Parent), *const InnerDef =
				Syntax.GetDefOf(Syntax.Is(CanonicalInner, Role::PrimitiveType) ? Syntax.GetFirstEdge(CanonicalInner).Leaf : CanonicalInner);
				OuterDef && InnerDef && OuterDef->TypeBinding.HasOperand
			) {
				const TypeBindingDef &Outer = OuterDef->TypeBinding, &Inside = InnerDef->TypeBinding;
				IsOperand = !Outer.OperandPrecedence || Outer.IsIndex && Syntax.GetNamedChild(Parent, 0) != Node ? false : !Inside.Precedence ?
				Syntax.Is(CanonicalInner, Role::TypeOperatorInner) :
				Inside.Precedence < Outer.OperandPrecedence || Outer.PreservesGrouping && Inside.Precedence == Outer.Precedence ||
				Outer.RequiresCallableGroup && Syntax.Is(CanonicalInner, Role::CallableType);
				ShouldKeep = ShouldKeep || IsOperand && Inside.Precedence;
				// 型全体を置けても，後続の演算子を型の続きへ取り込ませない
				if(Outer.IsOpenTail) {
					const ParenAncestorBoundary Boundary = GetParenAncestorOf(Syntax, Parent, ParenAncestorKind::TypeRightBoundary);
					const NodeId Next = Syntax.GetNextSibling(Boundary.Child);
					ShouldKeep = ShouldKeep || Syntax.IsTokenRole(Next, Role::OpeningAngleLead) || TakesAssertionName(Syntax, Edge, Next) ||
					Syntax.GetRules().TypeContinuationTokens.contains(Syntax.GetLexemeOf(Next));
				}
			}
		}
		const bool ShouldKeepOuter = ShouldKeep || IsOperand && Syntax.Is(CanonicalInner, Role::TypeOperatorInner);
		for(size_t Layer = ShouldKeepOuter ? 1 : 0; Layer < Layers.size(); ++Layer) {
			Plan.Steps.push_back({RewriteKind::Unwrap, Layers[Layer]});
			// Swift の組の型の要素のラッパーも外す（パーサーは括弧の無い型を要素で包まない）
			if(Syntax.Is(Layers[Layer], Role::WrappedTypeItem)) {
				Plan.Steps.push_back({RewriteKind::Unwrap, Syntax.GetChild(Layers[Layer], 1)});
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
		// 外すとエラーの前後のトークンを変える組の終了
		if(HasProtectedEdge(Syntax, Id)) return;
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
		// 括弧の組でない場合の終了
		if(
			Children.size() < 3 || !Syntax.IsTokenRole(Children.front(), Role::OpeningParenToken) || // 開括弧・中身・閉括弧の最低３部品
			!Syntax.IsTokenRole(Children.back(), Role::ClosingParenToken)
		) return;
		const NodeId Parent = Syntax.GetParentOf(Id), First = Syntax.GetNamedChild(Id, 0);
		// 単一の照合では，位置が受理する選択・範囲と参照の可変性で括弧の要否を決める
		if(!Form) {
			const bool AcceptsChoice =
			Syntax.Is(Parent, Role::CasePattern) || Syntax.Is(Parent, Role::PatternSection) || Syntax.Is(Parent, Role::Pattern) ||
			Syntax.Is(Parent, Role::BindingCond) || Syntax.Is(Parent, Role::IterationVal);
			const bool IsReference = Syntax.Is(Parent, Role::RefPattern);
			// 名前の束縛と其の修飾
			const auto IsBinding = [&](const NodeId Pattern) -> bool {
				// 値のパターンを最後の子に持つ束縛かの返戻
				return Syntax.Is(Pattern, Role::CapturedPattern) || Syntax.Is(Pattern, Role::MutablePattern) ||
				Syntax.Is(Pattern, Role::RefPattern) && Syntax.IsWord(Syntax.GetChild(Pattern, 0), Word::RefBinding);
			};
			NodeId Val = First;
			while(IsBinding(Val)) Val = Syntax.GetChild(Val, Syntax.GetChildCount(Val) - 1);
			// 角括弧の並びの要素の，終端の無い範囲と残りの要素は，括弧の有無で処理系の読みが変わる為，最も内側の括弧を保つ
			if(Syntax.HasLastTokenRole(Val, Role::OpenRangeToken)) {
				NodeId List = Parent;
				while(IsBinding(List) || Syntax.Is(List, Role::TuplePattern) && Syntax.GetChildCount(List) == 3) {
					List = Syntax.GetParentOf(List); // 開括弧・中身・閉括弧の３部品
				}
				// 角括弧の並びの要素の場合の終了
				if(Syntax.IsTokenRole(Syntax.GetChild(List, 0), Role::OpeningBracketToken)) return;
			}
			if(
				Children.size() == 3 && Syntax.Is(Id, Role::TuplePattern) && First != NoNode && ( // 開括弧・中身・閉括弧の３部品
					AcceptsChoice || (
						Syntax.HasField(Id, ChildRole::Pattern) || Syntax.Is(Parent, Role::TypeHintParamContainer) ||
						Syntax.Is(Parent, Role::CapturedPattern) || IsReference
					) && !Syntax.Is(First, Role::ClosureExpr) && !GetParenModel(Syntax).HasTokenRoleChild(First, Role::PipeToken) &&
					!(IsReference && (Syntax.Is(First, Role::MutablePattern) || Syntax.Is(First, Role::RangeLike)))
				) && GetParenModel(Syntax).GetBindingSyntax(First) != BindingSyntax::Ignore
			) Plan.Steps.push_back({RewriteKind::Unwrap, Id});
			UpdateParenAncestors(Syntax, Plan, FirstStep);
			// 単一のパターンの処理の終了
			return;
		}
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
					Plan.Steps.push_back({RewriteKind::Unwrap, Inner});
					Inner = Syntax.GetNamedChild(Inner, 0);
				}
				// 単純名のアノテーションの記録を抑える外層を保つ場合の終了
				if(Syntax.Is(Inner, Role::Identifier)) {
					UpdateParenAncestors(Syntax, Plan, FirstStep);
					// 外層のアノテーションの抑止を保つ事の終了
					return;
				}
			}
			Plan.Steps.push_back({RewriteKind::Unwrap, Id});
			// 照合のノードの内，数の符号等の記号を持つ物は，外すと記号が失われる為に保つ
			if(Syntax.Is(Parent, Role::CasePattern) && Syntax.Is(First, Role::CasePattern) && Syntax.GetChildCount(First) == 1) {
				Plan.Steps.push_back({RewriteKind::Unwrap, First});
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
		const AnchorTarget Before{First, false}, After{Syntax.GetLastNamedChild(Id), true};
		// 開括弧の行末のアンカーは，後に残る最初のトークンの後へ移す（整形仕様 8.2）
		Plan.Steps.push_back(
			{
				RewriteKind::Remove,
				Children.front(),
				{},
				{Children.front(), Before, {Syntax.GetFirstEdge(First).Leaf, true, false, true}, Before}
			}
		);
		if(IsSubscript) {
			RewriteStep Assemble{RewriteKind::RebuildChildren, Parent};
			for(const NodeId Child : Syntax.GetChildrenOf(Parent)) {
				if(Child != Id) Assemble.EditInserted().Children.Add({{}, false, {}, Syntax.GetNode(Child).Fields, Child});
				else for(size_t At = 1; At + 1 < Children.size(); ++At) {
					Assemble.EditInserted().Children.Add(
						{{}, false, {}, Syntax.IsNamed(Children[At]) ? Syntax.GetNode(Id).Fields : 0, Children[At]}
					);
				}
			}
			Assemble.EditInserted().Src = Parent;
			Syntax.RemapGeneratedBoundaries(Assemble.EditInserted());
			Plan.Steps.push_back({RewriteKind::Remove, Id, {}, {Id, Before, After, Before}});
			Plan.Steps.push_back(std::move(Assemble));
		} else {
			// 閉括弧の前の独立コメントは，組の後に続くトークンの前へ移す（整形仕様 8.2）
			RewriteStep List{
				RewriteKind::Reshape,
				Id,
				{},
				{NoNode, GetParenModel(Syntax).GetBoundaryAfter(Children.back(), After), After, Before, After, Before}
			};
			const FormPartRole Ctx = IsTarget ?
			FormPartRole::Target :
			Syntax.Is(Parent, Role::Module) || Syntax.Is(Parent, Role::LexicalBlock) ? FormPartRole::Result : FormPartRole::Val;
			List.EditInserted() = FormNode(*Form, Ctx);
			List.EditInserted().Facts = Syntax.GetNode(Id).Facts;
			for(size_t At = 1; At + 1 < Children.size(); ++At) {
				List.EditInserted().Children.Add({{}, false, {}, Syntax.GetNode(Children[At]).Fields, Children[At]});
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
		const FormPart *const ResultPart = Form->GetPartOf(FormPartRole::Result), *const Left = Form->GetPartOf(FormPartRole::Left);
		const FormPart *const Separator = Form->GetPartOf(FormPartRole::Separator), *const Right = Form->GetPartOf(FormPartRole::Right);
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
		std::vector<Frame> Pending{{Node, 0, 0}};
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
				if(Cur.Id != Node) Removed.push_back({Cur.Id, Cur.Begin, Items.size()});
				if(Count == 2) Removed.push_back({Syntax.GetChild(Cur.Id, 0), Cur.Begin, Cur.Begin + 1});
				Pending.pop_back();
				continue;
			}
			if(const NodeId Child = Syntax.GetChild(Cur.Id, Cur.Next++); Arity(Child)) Pending.push_back({Child, Items.size(), 0});
			else Items.push_back(Child);
		}
		// 既に同じ左結合の正規形の場合の終了
		if(!HasRight && !HasLeading) return;
		// 左項省略形だけの連鎖は，項の識別子とアンカーを保ったラッパー除去へ対応する
		if(Items.size() == 1) {
			for(const NodeId Wrapper : Unary) Plan.Steps.push_back({RewriteKind::Unwrap, Wrapper});
			// 単一項のラッパー除去を収集した場合の終了
			return;
		}
		if(!(Items.size() % 2)) {
			throw FormatLimitExceeded("a binary association chain has missing operands", FailureReason::FormatterDefect);
		}
		// 除くノードの先行・末尾・内部のアンカーの，移譲先の部品の範囲への移動
		for(const RemovedRange &Range : Removed) {
			const AnchorTarget Before{Items.at(Range.Begin), false};
			const AnchorTarget After = Syntax.IsNamed(Range.Id) ? AnchorTarget{Items.at(Range.End - 1), true} : Before;
			Plan.Steps.push_back({RewriteKind::Retarget, Range.Id, {}, {Range.Id, Before, After, Before}});
		}
		GeneratedNode Result{{}, false, {}, 0, Items.front()};
		for(size_t Idx = 1; Idx + 1 < Items.size(); Idx += 2) {
			GeneratedNode Combined = FormNode(*Form, FormPartRole::Result);
			Result.Fields = Syntax.GetFieldBit(Left->Field);
			// 初期化リストを介した成長中の部分木のコピーを避け，各子を直接移す
			Combined.Children.Reserve(3); // 左項・演算子・右項の３部品
			Combined.Children.Add(std::move(Result));
			Combined.Children.Add({{}, false, {}, Syntax.GetFieldBit(Separator->Field), Items[Idx]});
			Combined.Children.Add({{}, false, {}, Syntax.GetFieldBit(Right->Field), Items[Idx + 1]});
			Result = std::move(Combined);
		}
		const AnchorTarget Before{Items.front(), false};
		RewriteStep Step{RewriteKind::Reshape, Node, {}, {NoNode, Before, {Items.back(), true}, Before}};
		Step.EditInserted() = std::move(Result);
		Plan.Steps.push_back(std::move(Step));
		// 終了
		return;
	}

	/**
	 * エラーを含む括弧と，エラー領域に接して原文の間隙を保つ括弧かの判定関数（整形仕様 5.4）
	 * 親の境界の数 K に対し O(log(K + 1))
	 * @param Syntax 構文モデル
	 * @param Paren 括弧のノード
	 * @return 括弧を外すとエラーの前後のトークンを変えるなら `true`
	 * @throws std::out_of_range 親を持たないか，照会するノードが表に無い場合
	 */
	template<class View> bool SyntaxNormalizer::HasProtectedEdge(const View &Syntax, const NodeId Paren) {
		// 括弧と隣接するエラー領域の照合
		const NodeId Parent = Syntax.GetParentOf(Paren);
		const uint32_t Idx = Syntax.GetNode(Paren).Idx;
		for(const uint32_t Boundary : {Idx, Idx + 1}) {
			// 原文の間隙を保つ境界に接する事の返戻（エラー領域の行を区切るだけの改行は，領域に接しない為に括弧を保たない，整形仕様 5.4）
			if(
				const SemanticBoundary *const Found = Syntax.GetNode(Parent).Facts.GetBoundaryBefore(Boundary);
				Found && Found->Kind == BoundaryKind::Preserved && !Found->IsErrorLineEdge
			) return true;
		}
		// エラーを含むかの返戻
		return Syntax.GetNode(Paren).Facts.Has(ConstraintKind::ContainsError);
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
		// Swift の１要素の照合の括弧の除去（型検査を直接置けない見出を除く）
		if(Syntax.Is(Id, Role::RemovablePatternParen) && !HasProtectedEdge(Syntax, Id)) {
			const std::span<const NodeId> Kids = Syntax.GetChildrenOf(Id);
			RewriteStep Assemble{RewriteKind::RebuildChildren, Id}, Removal{RewriteKind::RemoveSiblings, Id};
			// 本体のブロックと紛れる位置に在るかの判定（区切の中の照合は紛れない）
			const auto IsBesideBody = [&] -> bool {
				NodeId Owner = Id;
				while(Syntax.Is(Owner, Role::Pattern)) {
					const NodeId Lead = Syntax.GetPrevSibling(Owner);
					Owner = Syntax.GetParentOf(Owner);
					// 照合の並びの括弧の中の要素の返戻
					if(
						Syntax.Is(Owner, Role::RemovablePatternParen) && (
							Syntax.IsTokenRole(Lead, Role::OpeningParenToken) || Syntax.IsTokenRole(Lead, Role::CommaToken) ||
							Syntax.IsTokenRole(Lead, Role::ColonToken)
						)
					) return false;
				}
				// 制御構文の見出に直に置く照合かの返戻
				return Syntax.Is(Owner, Role::BodyAmbiguousControl);
			};
			for(size_t Idx = 0; Idx < Kids.size(); ++Idx) {
				const NodeId Open = Kids[Idx], Pattern = Idx + 1 < Kids.size() ? Kids[Idx + 1] : NoNode;
				const NodeId Close = Idx + 2 < Kids.size() ? Kids[Idx + 2] : NoNode, Lead = Syntax.GetChild(Pattern, 0);
				// 制御構文の見出で本体のブロックと紛れる照合の括弧は保つ
				const bool IsWrapped = Syntax.IsTokenRole(Open, Role::OpeningParenToken) && Syntax.Is(Pattern, Role::Pattern) &&
				Syntax.IsTokenRole(Close, Role::ClosingParenToken) && !(IsBesideBody() && HasBodyLikeExpr(Syntax, Pattern));
				if(IsWrapped && Kids.size() == 3 && Syntax.Is(Id, Role::Pattern)) { // 開括弧・中身・閉括弧の３部品
					Plan.Steps.push_back({RewriteKind::Unwrap, Id});
					break;
				}
				if(
					IsWrapped && Idx && (
						Syntax.Is(Kids[Idx - 1], Role::ValBindingPattern) || !Syntax.IsNamed(Kids[Idx - 1]) && Syntax.IsWord(Kids[Idx - 1], Word::Case)
					) && Lead != NoNode && !Syntax.IsWord(Lead, Word::TypeTest) &&
					!(Syntax.Is(Lead, Role::ValBindingPattern) && GetParenModel(Syntax).HasWordChild(Pattern, Word::Cast))
				) {
					// 見出の子列を元の順に組み立て，照合のラッパーだけを纏めて除く
					const std::span<const NodeId> Parts = Syntax.GetChildrenOf(Pattern);
					const AnchorTarget Before{Parts.front(), false}, After{Parts.back(), true};
					Removal.EditExtra().RemovedSiblings.push_back({Open, Before, Before, Before});
					Removal.EditExtra().RemovedSiblings.push_back({Pattern, Before, After, Before});
					Removal.EditExtra().RemovedSiblings.push_back(
						{Close, GetParenModel(Syntax).GetBoundaryAfter(Close, After), After, After, After, After}
					);
					for(const NodeId Part : Parts) {
						const uint64_t Fields = Syntax.GetNode(Part).Fields;
						Assemble.EditInserted().Children.Add({{}, false, {}, Fields ? Fields : Syntax.GetNode(Open).Fields, Part});
					}
					Idx += 2;
				} else Assemble.EditInserted().Children.Add({{}, false, {}, Syntax.GetNode(Open).Fields, Open});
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
		if(Syntax.Is(Id, Role::GroupingParen) && Syntax.GetParentOf(Id) != NoNode) {
			std::vector<NodeId> Layers{Id};
			// 括弧の中身（C# の `this` 等の無名の語１つも中身とし，値を持たない埋込コードの境界だけなら無とする）
			NodeId Inner = Syntax.GetNamedChildCount(Id) == 1 ?
			Syntax.GetNamedChild(Id, 0) :
			Syntax.Is(Id, Role::ValParens) && Syntax.GetChildCount(Id) == 3 ? Syntax.GetChild(Id, 1) : NoNode; // 開括弧・中身・閉括弧の３部品
			while(CanShareParenLayers(Syntax, Layers.back(), Inner)) {
				Layers.push_back(Inner);
				Inner = Syntax.GetNamedChild(Inner, 0);
			}
			if(Syntax.Is(Inner, Role::CodeBoundary)) Inner = NoNode;
			const bool IsBroken = HasProtectedEdge(Syntax, Id), HasGroup = !IsBroken && NeedsGroupSpace(Syntax, Id);
			// 語の被演算子の文を包む括弧は，文の並びの括弧と同じく，外せる層でなく中身自身
			if(HasGroup && !Syntax.Is(Inner, Role::GroupingParen) && Layers.size() > 1) {
				Inner = Layers.back();
				Layers.pop_back();
			}
			// 括弧の保持と境界の記録が読む同じ所有者を１度だけ求める
			const NodeId ControlOwner = IsBroken || Inner == NoNode ? NoNode : GetControlValParenOwner(Syntax, Id, Inner);
			// 型の修飾とも読む語の呼出と比較の影響を受ける括弧は，重なる層の１つでも外すと読みが変わり得る
			const bool ShouldKeepLayers =
			!IsBroken && Inner != NoNode && IsModifierParen(Syntax, Id, Shared.Angles, Shared.Scan.TypeArgItems);
			const bool ShouldKeepOuter = IsBroken || Inner == NoNode || ShouldKeepLayers ||
			ShouldPreserveExprParen(Syntax, Id, Inner, ControlOwner, Memo, Shared.Angles, Shared.Scan);
			// 語への密着で実引数の区切又は式１つの括弧へ読み替える事を防ぐ境界（構造と子の順は保ち，中身の括弧の外に残す語の括弧は離さない）
			if(
				const bool IsGroup = HasGroup && !(ShouldKeepOuter && Syntax.Is(Inner, Role::GroupingParen));
				IsGroup || ControlOwner != NoNode
			) {
				const NodeId Operand = IsGroup ? Id : Syntax.GetParentOf(Id), Owner = Syntax.GetParentOf(Operand);
				const uint32_t Idx = Syntax.GetNode(Operand).Idx;
				if(
					const SemanticBoundary *const Boundary = Syntax.GetNode(Owner).Facts.GetBoundaryBefore(Idx);
					!Boundary || Boundary->Kind != BoundaryKind::RequiredSpace && Boundary->Kind != BoundaryKind::Preserved
				) {
					RewriteStep Space{RewriteKind::Move, Operand};
					Space.Dst = Owner;
					Space.Idx = Idx;
					Space.EditExtra().RecordedBoundary = SemanticBoundary{Idx, BoundaryKind::RequiredSpace};
					Plan.Steps.push_back(std::move(Space));
				}
			}
			// 必須の区切の内側で文の式・解析対象のリテラル又は関数の型とも読める `sizeof` の値を包む場合だけ，値のラッパーも１対保持
			size_t KeptLayers = ShouldKeepLayers ? Layers.size() : ShouldKeepOuter ? 1 : 0;
			if(
				const NodeId Owner = Syntax.GetParentOf(Id);
				Layers.size() > 1 && (
					Syntax.Is(Inner, Role::CompoundBody) && Syntax.Is(Owner, Role::StructuralParenBoundary) &&
					!Syntax.Is(Owner, Role::ForEachHeader) || IsDirectlyAnalyzedBoolLiteral(Syntax, Inner) && (
						Syntax.Is(Owner, Role::TruthCondHost) && !Syntax.Is(Owner, Role::CountedLoop) &&
						Syntax.GetFieldChild(Owner, ChildRole::Cond) == Id ||
						Syntax.Is(Owner, Role::SwitchStmt) && Syntax.GetFieldChild(Owner, ChildRole::Val) == Id && Syntax.IsWord(Inner, Word::True)
					) || Syntax.Is(Owner, Role::SizeofExpr) && IsParsedAsDecl(Syntax, Id, Inner, Shared.Scan)
				)
			) KeptLayers = 2;
			for(size_t Layer = KeptLayers; !IsBroken && Layer < Layers.size(); ++Layer) {
				Plan.Steps.push_back({RewriteKind::Unwrap, Layers[Layer]});
			}
		} else if(Syntax.Is(Id, Role::GroupingTypeParen) && Syntax.GetParentOf(Id) != NoNode && !HasProtectedEdge(Syntax, Id)) {
			CollectTypeParenSteps(Syntax, Id, Plan);
		}
		UpdateParenAncestors(Syntax, Plan, FirstStep);
		// 終了
		return;
	}

	/**
	 * 前置の演算子の被演算子又は二項演算の左の型変換１ノードのラッパーの収集関数
	 * 先頭の記号が１トークンへ融合する被演算子と，`sizeof` の括弧の無い被演算子を包み，外のアンカーを括弧の外へ移す
	 * TypeScript の処理系は，前に改行が在る `<`，`<<` を型の続きと読まない為，改行を除くと演算子を型引数の並びの開きと読まれる型変換も包む（整形仕様 6.4.1，6.4.2）
	 * 被演算子の左端又は型の右端の深度 D と障壁取得の費用 A に対し O(D + A)，通常側の同じ規則の評価で A はノード当り期待値償却 O(1)
	 * @param Syntax 現在の収集が読む構文
	 * @param Id `ReopenableTypeCast`, `SizeofExpr` 又は `UnaryPreOrUpdate` の対象
	 * @param Plan ラッパーとアンカーの移譲の計画
	 * @throws FormatLimitExceeded 固定生成形式が不足した場合
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	template<class View> void SyntaxNormalizer::CollectPrefixOperandNodeStepImpl(
		const View &Syntax,
		const NodeId Id,
		RewritePlan &Plan
	) const {
		// 対象外又はエラー障壁が在る場合の終了
		if(HasErrorNormalizationAncestor(GetParenModel(Syntax), Id)) return;
		const bool IsCast = Syntax.Is(Id, Role::ReopenableTypeCast);
		const NodeId Operator = Syntax.GetChild(Id, 0), Operand = IsCast ? Id : Syntax.GetChild(Id, 1);
		const SemanticBoundary *const Boundary = Syntax.GetNode(Id).Facts.GetBoundaryBefore(1);
		// 被演算子が保護領域を含み包むとエラーの前後のトークンを変える場合（整形仕様 5.4）と，包む必要の無い場合の終了
		// 原文の空白を保つ記号と，間にコメントを挟む記号は，被演算子へ密着しない為に融合しない（整形仕様 5.3.3）
		// 演算子の語がマクロの名前に為り得る場合は，補う開括弧がマクロの呼出を作り得る為に包まない（整形仕様 2.1）
		// 被演算子のマクロの展開は，型の括弧又は弱い結合の演算子を含み，包むと結合を変え得る為に包まない（整形仕様 1.1，6.2）
		// `sizeof` は，型の括弧で始まる変換と読む被演算子を包まない（整形仕様 1.1）
		// 型変換は，型引数の並びの開きと読まれる `<`，`<<` が直後に続く物だけを包む（括弧で閉じた型は，後の `<` を取り込まない）
		if(
			IsCast ?
			!Syntax.Is(Syntax.GetParentOf(Id), Role::BinaryOperation) || Syntax.GetLastChar(Syntax.GetNextSibling(Id)) != '<' ||
			Syntax.Is(Syntax.GetParentOf(Syntax.GetLastEdge(Id).Leaf), Role::GroupingTypeParen) || !CanTakeTypeArgs(Syntax, Id) ||
			HasProtectedRegionIn(GetParenModel(Syntax), Id) :
			Operator == NoNode || Syntax.IsNamed(Operator) || !Syntax.IsNamed(Operand) ||
			HasProtectedRegionIn(GetParenModel(Syntax), Operand) || HasMacroBindingIn(GetParenModel(Syntax), Operator) ||
			HasMacroBindingIn(GetParenModel(Syntax), Operand) || (
				Syntax.Is(Id, Role::SizeofExpr) ?
				Syntax.Is(Operand, Role::GroupingParen) || Syntax.Is(Operand, Role::CastExpr) :
				Boundary && (Boundary->Kind == BoundaryKind::Separated || Boundary->Kind == BoundaryKind::TokenSpaced) ||
				!HasPrefixOperatorFusion(Syntax.GetRules(), Syntax.GetLastChar(Operator), Syntax.GetFirstChar(Operand))
			)
		) return;
		// 型の末尾を閉じる括弧と，比較を型引数として読み直させない括弧の生成
		const auto WrapExpression = [&](const NodeId Target) -> void {
			RewriteStep Wrap{RewriteKind::Wrap, Target};
			Wrap.EditInserted() = {
				{},
				true,
				{
					{Generation::GetGeneratedFixed(GetParenModel(Syntax), FormOperation::GeneratedLexemes, FormPartRole::CallOpen)},
					{{}, false, {}, {}, Target},
					{Generation::GetGeneratedFixed(GetParenModel(Syntax), FormOperation::GeneratedLexemes, FormPartRole::CallClose)}
				}
			};
			Wrap.EditInserted().Def = Syntax.GetRules().ExprParenDef;
			Wrap.Boundary = BoundaryKind::Glued;
			// 包んだ被演算子の外のアンカーの括弧の外への移動
			Wrap.Transfer.From = Target;
			Plan.Steps.push_back(std::move(Wrap));
			// 終了
			return;
		};
		WrapExpression(Operand);
		if(IsCast && Syntax.IsTokenRole(Syntax.GetNextSibling(Id), Role::LessThanToken)) {
			PrepareParenAncestors(Syntax);
			ParenCtx &Shared = *Syntax.EditNormalizationFacts().Parens;
			if(HasTypeArgClose(Syntax, Syntax.GetNextSibling(Id), NoNode, Shared.Prec, Shared.Scan.TypeArgItems)) {
				WrapExpression(Syntax.GetParentOf(Id));
			}
		}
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
	void SyntaxNormalizer::CollectPrefixOperandNodeStep(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 登録前の読取にはラッパーと照会範囲の開始・終了を持たせない
		if(Syntax.EditNormalizationFacts().Parens && Syntax.EditNormalizationFacts().Parens->IsTracking) {
			CollectPrefixOperandNodeStepImpl(SyntaxModel::ParenView(Syntax), Id, Plan);
		} else CollectPrefixOperandNodeStepImpl(Syntax, Id, Plan);
		// 終了
		return;
	}

	// 括弧の規則の外の翻訳単位が構文モデルで呼ぶ判定の具体化
	template bool SyntaxNormalizer::NeedsResultParen<SyntaxModel>(
		const SyntaxModel &Syntax,
		const NodeId Node,
		const NodeId Inner
	) const;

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
	template bool SyntaxNormalizer::IsSeparatedSign<SyntaxModel>(const SyntaxModel &Syntax, const NodeId Lead);

	template bool SyntaxNormalizer::ShouldWrapArg<SyntaxModel>(
		const SyntaxModel &Syntax,
		const NodeId Node,
		const bool HasDelimiter
	);

	template void SyntaxNormalizer::PrepareParenAncestors<SyntaxModel>(const SyntaxModel &Syntax) const;

	template int SyntaxNormalizer::GetDirectOperatorPrec<SyntaxModel>(
		const SyntaxModel &Syntax,
		const NodeId Node,
		std::unordered_map<NodeId, int> *const TokenPrecs
	);
} // namespace Core
