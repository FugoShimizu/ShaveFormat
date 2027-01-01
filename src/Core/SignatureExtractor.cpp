#include "SignatureExtractor.hpp"
#include "BodyStructure.hpp"
#include "ControlFlow.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Core {
	/**
	 * ノードの頭へ含める前置の属性・語の断片かの判定関数（整形仕様 8.4，8.5）
	 * @param Syntax 読取専用の構文
	 * @param Node ノード
	 * @return 属性・デコレーター・ラベル・前置の語の断片なら `true`
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	bool SignatureExtractor::IsLeadPrefix(const SyntaxModel &Syntax, const NodeId Node) {
		// 属性・デコレーター・ラベルか前置の語の断片かの返戻
		return Syntax.IsAny(Node, {Role::AttachPrefix, Role::PrefixLabel}) || Syntax.IsLeadingErrorFragment(Node);
	}

	/**
	 * 前置の属性を含むノードの頭の取得関数（整形仕様 8.4，8.5）
	 * ノードに先行する連続した属性・デコレーター・ラベル・前置の語の断片の内，最初のノードを返戻する
	 * 先行する物が無ければ，指定のノード自身を返戻する
	 * 定義の前に付く接頭ノード数 N に対し O(N)
	 * @param Syntax 読取専用の構文
	 * @param Node ノード
	 * @return 前置の属性を含む頭のノード
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	NodeId SignatureExtractor::GetLeadOf(const SyntaxModel &Syntax, const NodeId Node) {
		// 前置の属性を含む頭の探索
		NodeId Lead = Node;
		for(
			NodeId Prev = Syntax.GetPrevNamedSibling(Lead);
			Prev != NoNode && IsLeadPrefix(Syntax, Prev);
			Prev = Syntax.GetPrevNamedSibling(Prev)
		) Lead = Prev;
		// 前置の属性を含む頭の返戻
		return Lead;
	}

	/**
	 * 独立した項目とも，後の宣言の一部とも読める，ノードの直前のマクロの取得関数（整形仕様 5.4）
	 * @param Syntax 読取専用の構文
	 * @param Node ノード
	 * @return ノードの直前のマクロ（無ければ無）
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	NodeId SignatureExtractor::GetSplitItemOf(const SyntaxModel &Syntax, const NodeId Node) {
		// 前のノード
		const NodeId Prev = Syntax.GetPrevSibling(Node);
		// 読みの分かれるマクロ（其の他のノードなら無）の返戻
		return Syntax.Is(Prev, Role::MacroCall) && Syntax.GetNode(Prev).Facts.GetExtra().IsUnterminated ? Prev : NoNode;
	}

	/**
	 * ノードの直前の前置の語の断片の取得関数（整形仕様 5.4）
	 * @param Syntax 読取専用の構文
	 * @param Node ノード
	 * @return ノードの直前の前置の語の断片（無ければ無）
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	NodeId SignatureExtractor::GetLeadingFragmentOf(const SyntaxModel &Syntax, const NodeId Node) {
		// 前のノード
		const NodeId Prev = Syntax.GetPrevNamedSibling(Node);
		// 前置の語の断片（其の他のノードなら無）の返戻
		return Prev != NoNode && Syntax.IsLeadingErrorFragment(Prev) ? Prev : NoNode;
	}

	/**
	 * 説明の在る側での，説明を置くノードの頭の取得関数（整形仕様 5.4，8.4）
	 * 前置の語の断片は保護領域であり，前後の順を保つ為，断片より後に在る説明の頭には含めない
	 * 条件付前処理の枝の中の説明は枝を越えず，枝の条件の後の最初の構文を其の枝での頭とする
	 * 定義の前に付く接頭ノード数 N，アンカーからノード迄の祖先の数 D，枝の先頭の子の数 C と，ノードの所属の照会費用 H に対し O(N + D + C + H)
	 * @param Syntax 読取専用の構文
	 * @param Node ノード
	 * @param Anchor 説明のアンカー
	 * @return 枝の中の説明なら其の枝の最初の構文，断片より後に在る説明ならノード自身，其の他は前置の属性・語の断片を含む頭のノード
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	NodeId SignatureExtractor::GetDocLeadOf(const SyntaxModel &Syntax, const NodeId Node, const NodeId Anchor) {
		// ノードの外に在る説明の頭の返戻
		if(!Syntax.HasNodeWithin(Node, Anchor)) return GetLeadOf(Syntax, Node);
		// アンカーを囲む最も内側の枝（枝を始めるトークンの前の説明は其の枝の外に在る）の，条件の後の最初の構文の探索
		for(NodeId Part = Anchor; Part != Node; Part = Syntax.GetParentOf(Part)) {
			if(
				const NodeId Branch = Syntax.GetParentOf(Part);
				Syntax.GetNode(Part).Idx && Branch != Node && Syntax.Is(Branch, Role::PreprocBranch)
			) for(const NodeId Child : Syntax.GetChildrenOf(Branch)) {
				// 枝での頭の返戻
				if(Syntax.IsNamed(Child) && !BodyStructure::IsHeaderField(Syntax, Child)) return Child;
			}
		}
		// 枝の外の説明を置く頭の返戻
		return GetLeadingFragmentOf(Syntax, Node) == NoNode ? GetLeadOf(Syntax, Node) : Node;
	}

	/**
	 * 括弧が囲む唯一の文・式の取得関数（整形仕様 6.4.1）
	 * １つの文・式だけを囲む括弧は，其の文・式の位置を変えない
	 * 直接の子の数 C に対し O(C + 1)
	 * @param Syntax 読取専用の構文
	 * @param Group 囲みの候補のノード（無を許す）
	 * @return 出力に残る唯一の子（囲みの括弧でないか，残る子が１つでなければ無）
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	NodeId SignatureExtractor::GetSoleGrouped(const SyntaxModel &Syntax, const NodeId Group) {
		// 囲みの括弧でない事の返戻
		if(Group == NoNode || !Syntax.Is(Group, Role::GroupingParen)) return NoNode;
		NodeId Sole = NoNode;
		for(const NodeId Child : Syntax.GetChildrenOf(Group)) if(Syntax.IsNamed(Child) && !Syntax.Is(Child, Role::EmptyStmt)) {
			// ２つ以上の文を囲む事の返戻
			if(Sole != NoNode) return NoNode;
			Sole = Child;
		}
		// 唯一の子の返戻
		return Sole;
	}

	/**
	 * 定義を包んで其の一部と為る宣言かの判定関数（整形仕様 2.6，8.4）
	 * ラッパーの宣言（型仮引数・書出・フレンド等）と，実引数に取る定義の可視性を変える呼出（Ruby の `private def`，`private_class_method def` 等）で実引数が定義又は同じく定義の一部と為る呼出の１つだけの物（`private public def` を含む）は，可視性の修飾と同じく包む定義の一部とする
	 * ネストした呼出・括弧の深さ D と各実引数の並び・括弧の子の数の和 C に対し O(D + C + 1)
	 * @param Syntax 読取専用の構文
	 * @param Node ノード（無を許す）
	 * @return 定義を包んで其の一部と為る宣言なら `true`
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	bool SignatureExtractor::IsDocWrapper(const SyntaxModel &Syntax, const NodeId Node) {
		// 無と，役割の定義で包む宣言の返戻
		if(Node == NoNode || Syntax.Is(Node, Role::DocWrapper)) return Node != NoNode;
		// 定義の可視性を変える語で呼び実引数が１つだけの呼出を，実引数の定義迄内へ辿る
		for(NodeId Current = Node;;) {
			const NodeId Args = Syntax.Is(Current, Role::CallNode) ? Syntax.GetFieldChild(Current, ChildRole::Args) : NoNode;
			// 可視性を変える語の呼出でないか，実引数が１つでない事の返戻
			if(
				const NodeId Name = Args == NoNode ? NoNode : Syntax.GetFieldChild(Current, ChildRole::Function);
				Name == NoNode || !Syntax.IsWord(Name, Word::VisibilityCall) || Syntax.GetNamedChildCount(Args) != 1
			) return false;
			Current = Syntax.GetNamedChild(Args, 0);
			for(NodeId Inner = GetSoleGrouped(Syntax, Current); Inner != NoNode; Inner = GetSoleGrouped(Syntax, Current)) Current = Inner;
			// 実引数が定義である事の返戻
			if(Syntax.Is(Current, Role::DocumentedDef)) return true;
		}
	}

	/**
	 * ノードを直に包んで其の一部と為る宣言の取得関数（整形仕様 2.6，8.4）
	 * ノードだけを囲む括弧の深さ D と，其の括弧と実引数の並びの子の数の和 C に対し O(D + C + 1)
	 * @param Syntax 読取専用の構文
	 * @param Node ノード
	 * @return ノードを親（呼出の実引数の定義は，括弧の有無に依らず其の呼出）として包む宣言（無ければ無）
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	NodeId SignatureExtractor::GetDocWrapperOf(const SyntaxModel &Syntax, const NodeId Node) {
		NodeId Parent = Syntax.GetParentOf(Node);
		// 親の無いノードと，役割の定義で包む親の返戻
		if(Parent == NoNode || Syntax.Is(Parent, Role::DocWrapper)) return Parent;
		while(GetSoleGrouped(Syntax, Parent) != NoNode) Parent = Syntax.GetParentOf(Parent);
		// 囲みの外に親の無い事の返戻
		if(Parent == NoNode) return NoNode;
		const NodeId Call = Syntax.GetParentOf(Parent);
		// 実引数の並びを介して包む呼出の返戻
		return Call != NoNode && Syntax.GetFieldChild(Call, ChildRole::Args) == Parent && IsDocWrapper(Syntax, Call) ? Call : NoNode;
	}

	/**
	 * 定義の本体を成す子かの判定関数（整形仕様 8.1.2）
	 * 本体を条件付前処理の枝で選ぶ定義は，其の条件付前処理を本体とする
	 * 条件付前処理の枝の延数 B に対し O(B + 1)
	 * @param Syntax 読取専用の構文
	 * @param Child 定義の子
	 * @return 実装の本体か，条件付前処理の何れかの枝に実装の本体を持つ子なら `true`
	 * @throws std::bad_alloc 走査の作業列を確保出来ない場合
	 * @throws std::length_error 走査の作業列の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	bool SignatureExtractor::IsDefBodyChild(const SyntaxModel &Syntax, const NodeId Child) {
		// 実装の本体か，条件付前処理の枝を辿って本体に至る子かの返戻
		return Syntax.Is(Child, Role::DefBody) || Syntax.Is(Child, Role::PreprocBranch) && Core::SyntaxModel::HasStoppedTraversal(
			Syntax,
			Child,
			[&Syntax](const NodeId Part) -> WalkStep {
				// 本体で止め，条件付前処理の枝だけを辿る事の返戻
				return Syntax.Is(Part, Role::DefBody) ?
				WalkStep::Stop :
				Syntax.Is(Part, Role::PreprocBranch) ? WalkStep::Descend : WalkStep::Skip;
			}
		);
	}

	/**
	 * 定義の見出の部分を直接の子に持つ構文の取得関数（整形仕様 8.4）
	 * 見出を条件付前処理の枝で選ぶ定義は，枝と其の中の構文も見出の部分を持つ
	 * 見出の枝の中のノード数 N と，枝の本体の判定費用 B に対し O(N + B + 1)
	 * @param Syntax 読取専用の構文
	 * @param Def 定義
	 * @return 定義自身と，本体を選ぶ枝を除く枝，枝の条件の後の構文（原文の順）
	 * @throws std::bad_alloc 並び又は走査の作業列を確保出来ない場合
	 * @throws std::length_error 並び又は走査の作業列の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	std::vector<NodeId> SignatureExtractor::GetHeadsOf(const SyntaxModel &Syntax, const NodeId Def) {
		std::vector<NodeId> Heads;
		Core::SyntaxModel::HasStoppedTraversal(
			Syntax,
			Def,
			[&Syntax, &Heads, Def](const NodeId Part) -> WalkStep {
				// 枝の外の部分・本体を選ぶ枝・枝の条件とトークンの読飛し
				if(
					Part != Def && (
						Syntax.Is(Part, Role::PreprocBranch) ?
						IsDefBodyChild(Syntax, Part) :
						!Syntax.Is(Syntax.GetParentOf(Part), Role::PreprocBranch) || !Syntax.IsNamed(Part) || BodyStructure::IsHeaderField(Syntax, Part)
					)
				) return WalkStep::Skip;
				Heads.push_back(Part);
				// 直接の子の探索の返戻
				return WalkStep::Descend;
			}
		);
		// 見出の部分を持つ構文の返戻
		return Heads;
	}

	/**
	 * ドキュメントのアンカーの取得関数（整形仕様 8.4）
	 * 前置の属性とラッパーの判定で読むノード数 N に対し O(N + 1)
	 * @param Syntax 抽出する構文
	 * @param FunctionNode 関数のノード
	 * @return ドキュメントのアンカーとするラッパー，本体の文の並び，又は前置の属性を含む定義の先頭ノード
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	NodeId SignatureExtractor::GetDocAnchor(const SyntaxModel &Syntax, const NodeId FunctionNode) {
		// 宣言を包む型仮引数・書出・フレンド・可視性の呼出等の最も外側の宣言（無ければ定義自身）
		NodeId Head = FunctionNode;
		for(NodeId Outer = GetDocWrapperOf(Syntax, Head); Outer != NoNode; Outer = GetDocWrapperOf(Syntax, Head)) Head = Outer;
		const NodeId Parent = Syntax.GetParentOf(Head);
		// 親の無い関数自身の返戻
		if(Parent == NoNode) return Head;
		// Ruby の先頭のメソッドのドキュメントは，外へ巻き上げるパーサーに合わせて本体の文の並びから採る事の返戻
		if(Syntax.Is(Parent, Role::HoistedDocBody) && Syntax.GetNamedChild(Parent, 0) == Head) return Parent;
		// 宣言全体を包むアンカーの返戻
		if(Head != FunctionNode) return Head;
		// Rust の属性と TypeScript のメンバーの装飾子は定義の前の兄弟に為る為，ドキュメントは最初の装飾の前に在る事の返戻
		return GetLeadOf(Syntax, FunctionNode);
	}

	/**
	 * ドキュメントを付ける定義かの判定関数（整形仕様 8.1）
	 * ドキュメントを補う工程と其の有無を検査する工程が同じ定義を見る為，選方を此処だけで定める
	 * 本体の子と `GetDocAnchor` が調べる先行兄弟の延数 A に対し O(A + 1)
	 * @param Syntax 抽出する構文
	 * @param Node ノード
	 * @param Anchor 同じ定義から求めたアンカー
	 * @return 名前付の関数の定義が本体を持ち，ドキュメントを付けれる位置に在れば `true`（ドキュメンテーション文字列を使う形式は対象外）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	bool SignatureExtractor::IsDocumentable(const SyntaxModel &Syntax, const NodeId Node, const NodeId Anchor) {
		// 名前付の定義と実装本体の有無の判定
		if(
			Syntax.GetRules().Notation.Doc == DocStyle::Docstring || !Syntax.IsNamed(Node) || !Syntax.Is(Node, Role::DocumentedDef) ||
			// 名前に使えない語で始まる物は，パーサーが定義と読んだ前の分岐の節とする（整形仕様 6.5，8.1.2）
			Syntax.IsWord(Syntax.GetFirstEdge(Node).Leaf, Word::AlternateBranch) ||
			!Syntax.Is(Node, Role::InlineDefBody) && !Core::SyntaxModel::HasChildMatching(
				Syntax,
				Node,
				[&Syntax](const NodeId Child) -> bool {
					// 実装の本体を成す子かの返戻
					return IsDefBodyChild(Syntax, Child);
				}
			)
		// ドキュメントを付ける対象でないノード又は本体を持たない宣言である事の返戻
		) return false;
		const NodeId Target = Anchor;
		// 定義だけを囲む括弧の外側の並びで判定する
		NodeId Host = Syntax.GetParentOf(Target);
		while(GetSoleGrouped(Syntax, Host) != NoNode) Host = Syntax.GetParentOf(Host);
		// 文・メンバーの並び，又は単一文の制御本体若しくはラベルの文に在る名前付の定義かの返戻（整形仕様 8.1.2）
		return Syntax.Is(Target, Role::DocHostSeq) || Syntax.Is(Host, Role::DocHostSeq) || Syntax.Is(Host, Role::ColonBodyHost) ||
		Syntax.Is(Host, Role::ElseClause) || (Syntax.Is(Host, Role::Control) || Syntax.Is(Host, Role::LabeledStmt)) && (
			Syntax.HasField(Target, ChildRole::Body) || Syntax.HasField(Target, ChildRole::Consequence) ||
			Syntax.HasField(Target, ChildRole::Alternative)
		) || Syntax.Is(Node, Role::MethodDef) && Syntax.Is(Host, Role::ObjectVal);
	}

	/**
	 * 同じ構文の定義の判定とアンカーを共有する取得関数
	 * 親の種別・子列と，定義自身の種別・直接の本体の子・条件付前処理の枝の本体を依存範囲とする
	 * 初回はアンカーと本体の照会費用 A に対し O(A + 1)，再利用は期待 O(1)
	 * @param Syntax 判定を所有する構文
	 * @param Node 定義のノード
	 * @return コメントの有無に依らないアンカーとドキュメント化の判定
	 * @throws std::bad_alloc 判定の表を確保出来ない場合
	 * @throws std::length_error 判定の表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range ノードが構文の表に無い場合
	 */
	DocumentationFact SignatureExtractor::GetDocumentationFact(const SyntaxModel &Syntax, const NodeId Node) {
		// 定義以外の場合の空のドキュメント化の判定の返戻
		if(Syntax.GetRules().Notation.Doc == DocStyle::Docstring || !Syntax.Is(Node, Role::DocumentedDef)) return {};
		#if !defined(ShaveFormatRefFacts)
		std::unordered_map<NodeId, DocumentationFact> &Facts = Syntax.Documentation[Syntax.GetParentOf(Node)];
		if(const std::unordered_map<NodeId, DocumentationFact>::const_iterator Found = Facts.find(Node); Found != Facts.end()) {
			// 同じ依存範囲の確定済の判定の返戻
			return Found->second;
		}
		#endif
		const NodeId Anchor = GetDocAnchor(Syntax, Node);
		const DocumentationFact Fact{Anchor, IsDocumentable(Syntax, Node, Anchor)};
		#if !defined(ShaveFormatRefFacts)
		Facts.emplace(Node, Fact);
		#endif
		// 此の構文から独立に求めた判定の返戻
		return Fact;
	}

	/**
	 * 定義の名前のフィールドのテキストの取得関数
	 * 直接子数 C，名前の部分木のノード数 V とテキスト長 B に対し O(C + V + B)
	 * @param Syntax 抽出する構文
	 * @param Node 定義のノード
	 * @return 名前のフィールドのテキスト（名前が無ければ空）
	 * @throws std::bad_alloc 名前のテキスト又は作業列を確保出来ない場合
	 * @throws std::length_error 名前のテキスト又は作業列が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	std::string SignatureExtractor::GetNameOf(const SyntaxModel &Syntax, const NodeId Node) {
		const NodeId Name = Syntax.GetFieldChild(Node, ChildRole::Name);
		// 名前のフィールドのテキストの返戻
		return Name == NoNode ? std::string() : Syntax.GetText(Name);
	}

	/**
	 * シグネチャの抽出関数（整形仕様 8.4）
	 * 見出を条件付前処理の枝で選ぶ定義は，全ての枝の仮引数・型仮引数を原文の順に読み，枝の間で同じ名前の物を１つとする
	 * 宣言子の深さ D，ドキュメント化の対象判定・仮引数と戻値の抽出の総費用 Q に対し O(D + Q)
	 * @param Syntax 抽出する構文
	 * @param Flow 同じ構文モデルの戻値と制御移動の共有事実
	 * @param FunctionNode 関数のノード
	 * @return 関数名・仮引数の構造と導入名・呼出結果の有無・テンプレート及びジェネリックの仮引数名
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 * @throws FormatterDefect 導入名の比較用の名前が投影されて居ない場合
	 */
	Signature SignatureExtractor::Extract(const SyntaxModel &Syntax, const ControlFlow &Flow, const NodeId FunctionNode) {
		// シグネチャの抽出結果の準備
		Signature Result;
		const bool IsDeclSig = Syntax.Is(FunctionNode, Role::DeclaratorSig);
		const bool HasSplitParams = Syntax.Is(FunctionNode, Role::SeparateParamParts);
		const bool HasNamedParams = Syntax.GetFirstNamedChildWithRole(FunctionNode, Role::TypedDecl) != NoNode;
		const std::vector<NodeId> Heads = GetHeadsOf(Syntax, FunctionNode);
		// 仮引数のコンテナー（C / C++ は名前に最も近い関数宣言子の物，Swift は関数の直下，其の他は見出の部分を持つ各構文の仮引数のフィールドか最後の仮引数のコンテナー）と，枝の中の物か
		std::vector<std::pair<NodeId, bool>> Containers;
		if(IsDeclSig) {
			for(
				NodeId Declarator = Flow.GetNextDeclarator(FunctionNode);
				Declarator != NoNode;
				Declarator = Flow.GetNextDeclarator(Declarator)
			) if(Syntax.Is(Declarator, Role::FunctionDeclarator)) {
				Containers.assign(1, {Syntax.GetFieldChild(Declarator, ChildRole::Params), false});
			}
		} else if(Syntax.Is(FunctionNode, Role::DirectParamSig)) Containers.emplace_back(FunctionNode, false);
		else for(const NodeId Head : Heads) {
			NodeId Container = Syntax.GetFieldChild(Head, ChildRole::Params);
			if(Container == NoNode) {
				Core::SyntaxModel::ForEachNamedChildOf(
					Syntax,
					Head,
					[&Syntax, &Container](const NodeId Child) -> void {
						// 最後に見付けた仮引数のコンテナーの保持
						if(Syntax.Is(Child, Role::ParamContainerLike)) Container = Child;
						// 終了
						return;
					}
				);
			}
			if(Container != NoNode) Containers.emplace_back(Container, Head != FunctionNode);
		}
		// 固定の供給契約が所有する型から導入する暗黙の仮引数も，共通の束縛の取得を使う
		if(Containers.empty() || Containers.front().first == NoNode) {
			NodeId ParamOwner = NoNode;
			Containers.assign(1, {Syntax.GetBindingParams(FunctionNode, ParamOwner), false});
		}
		uint32_t ParamOrdinal = 0;
		std::unordered_set<std::string> BranchParams; // 条件の枝が導入した名前
		// 投影済の束縛と役割に依る仮引数名の抽出
		const auto AddParam = [&](const NodeId Entry, const bool IsBranch) -> void {
			// シグネチャに属する仮引数の選別
			if(
				!Syntax.IsNamed(Entry) || Syntax.Is(Entry, Role::DeclTypeChild) || HasSplitParams && !Syntax.Is(Entry, Role::Param) ||
				Syntax.Is(Entry, Role::AttachPrefix) || Syntax.Is(Entry, Role::Comment) ||
				IsDeclSig && (Syntax.IsWord(Entry, Word::VoidType) || Syntax.IsWord(Entry, Word::VariadicMarker))
			// 仮引数でない子を読み飛ばす場合の終了
			) return;
			++ParamOrdinal;
			// 分解パターンを持つ仮引数かの判定
			bool IsDestructure = Syntax.Is(Entry, Role::DestructurePattern) || Core::SyntaxModel::HasChildMatching(
				Syntax,
				Entry,
				[&Syntax](const NodeId Child) -> bool {
					// 名前付の分割代入のパターンの子かの返戻
					return Syntax.IsNamed(Child) && Syntax.Is(Child, Role::DestructurePattern);
				}
			);
			// Rust の組・構造体・`_` のパターンで束縛する仮引数も単一の名前を持たない
			if(
				const NodeId Pattern = Syntax.Is(Entry, Role::PatternParam) ? Syntax.GetFieldChild(Entry, ChildRole::Pattern) : NoNode;
				Pattern != NoNode
			) IsDestructure = !Syntax.Is(Pattern, Role::Identifier) && !Syntax.Is(Pattern, Role::SelfVal);
			ParamShape Shape{Entry, ParamOrdinal};
			Shape.NameBegin = Result.Params.size();
			Shape.IsDestructure = IsDestructure;
			// 束縛の収集と名前の補助探索で共有する，既定値・型・装飾の探索打切
			const auto IsExcludedParamPart = [&](const NodeId Node) -> bool {
				// 仮引数自身を除外しない事の返戻
				if(Node == Entry) return false;
				// ネストした既定値も，投影済の束縛パターンの右辺として区別
				const NodeId PatternParent = Syntax.GetParentOf(Node);
				const KindDef *const Def = PatternParent == NoNode ? nullptr : Syntax.GetNode(PatternParent).Kind.Def;
				// シグネチャの束縛に属さない部分かの返戻
				return Syntax.Is(Node, Role::AttachPrefix) || Syntax.Is(Node, Role::DeclTypeChild) || Syntax.Is(Node, Role::ParamContainer) ||
				Syntax.Is(Node, Role::FunctionScope) || Node == Syntax.GetFieldChild(Entry, ChildRole::Val) ||
				Def && Def->Binding == BindingSyntax::DefaultPattern && Syntax.HasField(Node, ChildRole::Right);
			};
			// 導入名を持たない為に葉の束縛を照会しない型のフィールド
			const NodeId TypeField = Syntax.GetFieldChild(Entry, ChildRole::Type);
			// 属性・型・既定値の内部を仮引数の束縛と取り違えない構造の収集
			Core::SyntaxModel::HasStoppedTraversal(
				Syntax,
				Entry,
				[&](const NodeId Id) -> WalkStep {
					// シグネチャの値と装飾の探索打切の返戻
					if(IsExcludedParamPart(Id)) return WalkStep::Skip;
					// 仮引数の構造に属する値の導入名を，単一の供給元を持たない分解も含めて記録
					if(Syntax.IsNamed(Id) && !Syntax.GetNamedChildCount(Id) && (TypeField == NoNode || !Syntax.HasNodeWithin(TypeField, Id))) if(
						const BindingIntroduction Binding = Syntax.GetBindingIntroduction(Id);
						Binding.IsDecl && Binding.Namespace == BindingNamespace::Val
					) {
						Shape.Bindings.push_back(Id);
						Shape.IsUncertain = Shape.IsUncertain || Binding.IsUncertain;
					}
					// 次の構造の探索の返戻
					return WalkStep::Descend;
				}
			);
			// 束縛の構造を投影しない仮引数の，役割に依る導入名の探索（分解では全ての名前，其の他では最初の名前）
			if(Shape.Bindings.empty() && (!IsDestructure || Syntax.GetBindingSyntax(Entry) == BindingSyntax::None)) {
				// 仮引数名の照合関数
				const auto IsName = [&](const NodeId Node) -> bool {
					// 仮引数名の役割を持たないノードと，束縛を導入しない名前の返戻
					if(
						!Syntax.Is(Node, Role::ParamName) && !(IsDeclSig && Syntax.Is(Node, Role::TypeName)) ||
						Syntax.GetNode(Node).Facts.DoesDiscardBinding
					) return false;
					Shape.Bindings.push_back(Node);
					// 導入名を記録した事の返戻
					return true;
				};
				// 宣言子が導入する名前だけを辿り，関数型の仮引数・配列長・既定値の内部へ降りない（見出の後の宣言が型を定める C の旧形式の定義は，並びの名前自身も仮引数である）
				if(IsDeclSig) {
					for(NodeId Decl = HasNamedParams ? Entry : Flow.GetNextDeclarator(Entry); Decl != NoNode; Decl = Flow.GetNextDeclarator(Decl)) {
						if(IsName(Decl)) break;
					}
				// 名前のフィールド（C#, Swift の型名と外部名を仮引数名と取り違えない）と仮引数自身の照合
				} else if(
					const NodeId Named = Syntax.GetFieldChild(Entry, ChildRole::Name);
					(Named == NoNode || !IsName(Named)) && !IsName(Entry)
				) {
					// アノテーション・デコレーター・属性（`@PathVariable("id") long id` 等）の中の名前は仮引数名でない為，降りない
					Core::SyntaxModel::HasStoppedTraversal(
						Syntax,
						Entry,
						[&](const NodeId Node) -> WalkStep {
							// 値・型・装飾の中へ降りない事の返戻
							if(IsExcludedParamPart(Node)) return WalkStep::Skip;
							// 単一の名前の仮引数を最初の名前で止める事の返戻
							if(Node != Entry && IsName(Node) && !IsDestructure) return WalkStep::Stop;
							// 次の構造の探索の返戻
							return WalkStep::Descend;
						}
					);
				}
			}
			// 択一の枝が同じ名前で宣言し直す仮引数は，先の枝の物と同じ１つの仮引数とする
			if(IsBranch && !Shape.Bindings.empty() && !BranchParams.emplace(Syntax.GetCmpName(Shape.Bindings.front())).second) {
				--ParamOrdinal;
				// 重なる仮引数を除く記録の終了
				return;
			}
			// 仮引数の構造と導入名の記録
			for(const NodeId Binding : Shape.Bindings) Result.Params.push_back(Syntax.GetCmpName(Binding));
			if(IsDestructure) {
				Result.HasDestructure = true;
				// 導入名の無い分解は，読めないパターンを含む時だけ未確定とする（`_` と空のパターンは，名前を導入しない事が確定する）
				if(Shape.Bindings.empty()) {
					bool IsUnread = false;
					const bool HasNames = !Syntax.GetBindingNames(Entry, &IsUnread).empty();
					Shape.IsUncertain = Shape.IsUncertain || HasNames || IsUnread;
				}
			// 分解でない複数名の宣言では，各導入名を１仮引数として数える
			} else if(Shape.Bindings.size() > 1) ParamOrdinal += static_cast<uint32_t>(Shape.Bindings.size() - 1);
			// 宣言形式の名前を持たない仮引数の記録（引数の無い事を表す `void` と独立した `...` は，上で読み飛ばして居る）
			Shape.IsUnnamed =
			!IsDestructure && Shape.Bindings.empty() && (Syntax.Is(Entry, Role::ParamDecl) || Syntax.Is(Entry, Role::VariadicParamDecl));
			Result.ParamShapes.push_back(std::move(Shape));
			// 終了
			return;
		};
		// 仮引数・型仮引数の並びを，条件の式を除いて全ての枝の中迄原文順に辿る
		const auto ForEachParam = [&Syntax](const NodeId List, const bool IsInBranch, const auto &Visit) -> void {
			for(const NodeId Child : Syntax.GetChildrenOf(List)) {
				if(!Syntax.Is(Child, Role::PreprocBranch)) {
					Visit(Child, IsInBranch);
					continue;
				}
				Core::SyntaxModel::HasStoppedTraversal(
					Syntax,
					Child,
					[&](const NodeId Entry) -> WalkStep {
						// ネストした枝の走査
						if(Syntax.Is(Entry, Role::PreprocBranch)) return WalkStep::Descend;
						const NodeId Branch = Syntax.GetParentOf(Entry);
						if(
							!(Syntax.HasField(Entry, ChildRole::Cond) && Entry == Syntax.GetFieldChild(Branch, ChildRole::Cond)) &&
							!(Syntax.HasField(Entry, ChildRole::Name) && Entry == Syntax.GetFieldChild(Branch, ChildRole::Name))
						) Visit(Entry, true);
						// 仮引数の内部は抽出側で読む
						return WalkStep::Skip;
					}
				);
			}
			// 終了
			return;
		};
		for(const std::pair<NodeId, bool> &Container : Containers) ForEachParam(Container.first, Container.second, AddParam);
		// 呼出結果の有無を共有し，未確定ならドキュメント同期で既存の説明を保持する
		Result.Return = Flow.GetReturnShapeOf(FunctionNode);
		Result.HasReturn = Result.Return.HasCallResult.value_or(false);
		// 名前のフィールドの関数名
		Result.Name = GetNameOf(Syntax, FunctionNode);
		// テンプレート・ジェネリックの仮引数名の収集（C++ の非型仮引数も含む）
		BranchParams.clear();
		const NodeId Parent = Syntax.GetParentOf(FunctionNode);
		for(const NodeId Head : Heads) {
			Core::SyntaxModel::ForEachNamedChildOf(
				Syntax,
				Head == FunctionNode && Syntax.Is(Parent, Role::TypeParamScope) ? Parent : Head,
				[&](const NodeId Child) -> void {
					// テンプレート・ジェネリックの仮引数の並びでない子の場合の終了
					if(!Syntax.Is(Child, Role::GenericParams)) return;
					ForEachParam(
						Child,
						Head != FunctionNode,
						[&](const NodeId Param, const bool IsBranch) -> void {
							// 区切の除外
							if(!Syntax.IsNamed(Param)) return;
							// 内側の仮引数列・制約と，導入名を持つ子の宣言を区別
							NodeId NamedParam = Param;
							Core::SyntaxModel::ForEachNamedChildOf(
								Syntax,
								Param,
								[&](const NodeId Part) -> void {
									// 内側のテンプレート型仮引数の取得
									if(Syntax.Is(Part, Role::TemplateTypeParam)) NamedParam = Part;
									// 終了
									return;
								}
							);
							// 明示された名前のフィールドを優先し，宣言子と型の名前を区別
							NodeId Name = Syntax.GetFieldChild(NamedParam, ChildRole::Name);
							if(!Syntax.IsComparisonName(Name)) Name = NoNode;
							if(Name == NoNode) {
								if(const NodeId Decl = Syntax.GetFieldChild(NamedParam, ChildRole::Declarator); Decl == NoNode) {
									// 宣言子の無い非型仮引数の場合の終了
									if(Syntax.Is(NamedParam, Role::TemplateValParam)) return;
									// 名前と宣言子のフィールドが無い仮引数の，子からの導入名の探索
									const NodeId Nested = Syntax.GetFieldChild(NamedParam, ChildRole::Params);
									bool HasDefault = false;
									Core::SyntaxModel::ForEachChildOf(
										Syntax,
										Nested == NoNode ? NamedParam : Nested,
										[&](const NodeId Part) -> void {
											// 装飾・制約・既定型を除く導入名の探索
											HasDefault = HasDefault || Syntax.Is(Part, Role::AssignmentToken);
											// 導入名の確定済又は既定型の場合の終了
											if(Name != NoNode || HasDefault) return;
											if(
												const NodeId NamePart = Syntax.Is(Part, Role::UserType) ? Syntax.GetNamedChild(Part, 0) : Part;
												Syntax.Is(NamePart, Role::ParamName) || Syntax.Is(NamePart, Role::TypeName)
											) Name = NamePart;
											// 終了
											return;
										}
									);
								} else if(Syntax.Is(NamedParam, Role::TemplateValParam)) {
									// 非型テンプレート仮引数も，値の仮引数と同じ導入名の経路だけを辿る
									for(NodeId Part = Decl; Part != NoNode; Part = Flow.GetNextDeclarator(Part)) {
										if(Syntax.Is(Part, Role::ParamName) || Syntax.Is(Part, Role::TypeName)) {
											Name = Part;
											break;
										}
									}
								} else if(const std::vector<NodeId> Bindings = Syntax.GetBindingNames(Decl); !Bindings.empty()) Name = Bindings.front();
							}
							if(Name != NoNode && Syntax.GetNode(Name).Facts.NameIdx) {
								std::string Text = Syntax.GetCmpName(Name);
								if(!IsBranch || BranchParams.emplace(Text).second) Result.TypeParams.push_back(std::move(Text));
							}
							// 終了
							return;
						}
					);
					// 終了
					return;
				}
			);
		}
		// 抽出結果の返戻
		return Result;
	}
} // namespace Core
