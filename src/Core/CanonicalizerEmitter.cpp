#include "Canonicalizer.hpp"
#include "FormatIR.hpp"
#include "NodeId.hpp"
#include "SignatureExtractor.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include "../Util/LineSplice.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace Core {
	/**
	 * 規則から生成するトークンの綴りの取得関数
	 * 生成形式の数 F，各形式の部品数 P に対し O(F P)
	 * @param Syntax 構文モデル
	 * @param Token トークンの種類
	 * @return トークンの綴り
	 */
	std::string_view Canonicalizer::GetGeneratedSpelling(const SyntaxModel &Syntax, const GeneratedToken Token) {
		// 生成トークンから形式内の部品の役割への対応付
		FormPartRole Role = FormPartRole::Result;
		switch(Token) {
		case GeneratedToken::None:
			return {};
		case GeneratedToken::BlockOpen:
			Role = FormPartRole::BlockOpen;
			break;
		case GeneratedToken::ListSeparator:
			Role = FormPartRole::Separator;
			break;
		case GeneratedToken::StmtTerminator:
			Role = FormPartRole::Terminator;
			break;
		case GeneratedToken::BlockClose:
			Role = FormPartRole::BlockClose;
			break;
		case GeneratedToken::CallOpen:
			Role = FormPartRole::CallOpen;
			break;
		case GeneratedToken::CallClose:
			Role = FormPartRole::CallClose;
			break;
		}
		// 生成形式の中の固定トークンの探索
		for(const CanonicalForm &Form : CanonicalFormList(Syntax.GetRules().GeneratedForms)) {
			if(Form.Operation != FormOperation::GeneratedLexemes) continue;
			const FormPart *const Part = Form.GetPartOf(Role);
			// 文法が定めるトークンの返戻
			return Part ? Part->FixedLexeme : std::string_view();
		}
		// 形式を持たない事の返戻
		return {};
	}

	/**
	 * 端のトークンの役割の判定関数
	 * @param Syntax 構文モデル
	 * @param Edge 端の葉
	 * @param Role トークンの役割
	 * @param Generated 生成したトークンの種類
	 * @return 何れかの役割に当れば `true`
	 */
	bool Canonicalizer::IsEdgeRole(
		const SyntaxModel &Syntax,
		const EdgeItem Edge,
		const Role Role,
		const GeneratedToken Generated
	) {
		// 端が無い場合の返戻
		if(Edge.Item == NoItem) return false;
		// ノード又は生成トークンの役割の返戻
		return Edge.Node != NoNode && Edge.Kind == FormatItemKind::Token && Edge.IsWholeToken && Syntax.IsTokenRole(Edge.Node, Role) ||
		Generated != GeneratedToken::None && Edge.Generated == Generated;
	}

	/**
	 * 本体のブロックを閉じる端かの判定関数
	 * 値の波括弧を本体の閉じと混同せず，生成した閉じ又はブロックに直属するトークンだけを認める
	 * O(1)
	 * @param Syntax 構文モデル
	 * @param Edge 端の葉
	 * @return ブロックの閉じなら `true`
	 */
	bool Canonicalizer::IsBlockClose(const SyntaxModel &Syntax, const EdgeItem Edge) {
		// 閉波括弧でない端の返戻
		if(!IsEdgeRole(Syntax, Edge, Role::ClosingBraceToken, GeneratedToken::BlockClose)) return false;
		// 生成形式が本体を閉じる端の返戻
		if(Edge.Generated == GeneratedToken::BlockClose) return true;
		const NodeId Parent = Syntax.GetParentOf(Edge.Node);
		// インデントの本体を除き，波括弧を持つ本体の所属に依る閉じの判定の返戻
		return !Syntax.Is(Parent, Role::IndentedBody) &&
		Syntax.IsAny(Parent, {Role::DirectBraceLayout, Role::DirectControlBraceLayout, Role::IndentContainer});
	}

	/**
	 * 展開時に選ぶ生成トークンの部品の取得関数
	 * 生成形式の数 F，各形式の部品数 P に対し O(F P)
	 * @param Syntax 構文モデル
	 * @param Token トークンの種類
	 * @return 規則から取得した綴りの生成トークンの部品
	 */
	Canonicalizer::FragmentPart Canonicalizer::GeneratedPart(const SyntaxModel &Syntax, const GeneratedToken Token) {
		// 規則から取得した綴りに依る生成トークンの部品の返戻
		return {FormatItemKind::Token, Token, GetGeneratedSpelling(Syntax, Token)};
	}

	/**
	 * 逐語の要素の生成関数
	 * 改行の位置から先頭行・末尾行の内容の有無と，改行がコードの境界と空行の比較に為るかを別々に固定の性質に記録する
	 * テキスト長 B に対し O(B)
	 * @param IR 中間表現
	 * @param Text 逐語のテキスト
	 * @param Node アンカーのノード
	 * @param DoesExcludeCodeNewlines 改行をコードの展開要因にしないか（リテラルの値の改行と，全てコメント内の改行）
	 * @param DoesExcludeBlankNewlines 改行を空行の比較で数えないか（コメントを除いたコードが１行以内）
	 * @return 逐語の要素
	 * @throws FormatLimitExceeded 共有領域の大きさが番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキストのメモリーを確保出来ない場合
	 * @throws std::length_error テキストが保持領域の最大長を超える場合
	 */
	FormatItem Canonicalizer::MakeVerbatim(
		FormatWriter &IR,
		const std::string_view Text,
		const NodeId Node,
		const bool DoesExcludeCodeNewlines,
		const bool DoesExcludeBlankNewlines
	) {
		// 最初と最後の改行の位置
		size_t First = Text.size(), Last = Text.size();
		for(size_t Idx = 0; Idx < Text.size(); ++Idx) if(Text[Idx] == '\n') {
			First = std::min(First, Idx);
			Last = Idx;
		}
		const bool HasNewline = First != Text.size();
		FormatItem Element;
		Element.Kind = FormatItemKind::Verbatim;
		Element.Node = Node;
		Element.Text = IR.Keep(Text);
		if(HasNewline) Element.Traits |= HasNewlineTrait;
		if(HasNewline && !DoesExcludeBlankNewlines) Element.Traits |= HasBlankNewlineTrait;
		if(HasNewline && !DoesExcludeCodeNewlines) Element.Traits |= HasCodeNewlineTrait;
		if(!Text.empty() && First) Element.Traits |= HasHeadContentTrait;
		if(HasNewline ? Last + 1 < Text.size() : !Text.empty()) Element.Traits |= HasTailContentTrait;
		// 逐語の要素の返戻
		return Element;
	}

	/**
	 * テキストが論理行を終える改行で終わるかの判定関数（整形仕様 5.2）
	 * 構文モデルの行継続の記法で読む
	 * 最後の行の長さ L と行継続の記法の数 S・総長 P に対し O(L + S P)
	 * @param Syntax 構文モデル（行継続の記法を持つ）
	 * @param Text 判定するテキスト
	 * @return 改行で終わり，其の改行が行継続でなければ `true`
	 */
	bool Canonicalizer::EndsLine(const SyntaxModel &Syntax, const std::string_view Text) {
		const NotationRules &Notation = Syntax.GetRules().Notation;
		// 共有の行継続の規則での判定の返戻
		return EndsLogicalLine(Text, Notation.LineSplices, Notation.CanSpliceAfterSpaces);
	}

	/**
	 * 端のトークン自身の字の取得関数
	 * @param Edge 端の葉
	 * @param IsFirst 最初の字を取るか
	 * @return 字（無ければ零）
	 */
	unsigned char Canonicalizer::GetEdgeChar(const EdgeItem Edge, const bool IsFirst) {
		// 必須改行の返戻
		if(Edge.Item != NoItem && Edge.Kind == FormatItemKind::HardBreak) return '\n';
		// 葉を作る時に記録した端の返戻
		return IsFirst ? Edge.FirstChar : Edge.LastChar;
	}

	/**
	 * 端の括弧の判定関数
	 * @param Syntax 構文モデル
	 * @param Edge 端の葉
	 * @param IsOpening 開括弧を探すか
	 * @return 括弧なら `true`
	 */
	bool Canonicalizer::IsEdgeBracket(const SyntaxModel &Syntax, const EdgeItem Edge, const bool IsOpening) {
		// 山括弧は型又は値の並びに直属するトークンだけを括弧として扱う
		if(
			IsEdgeRole(Syntax, Edge, IsOpening ? Role::LessThanToken : Role::GreaterThanToken) &&
			Syntax.Is(Syntax.GetParentOf(Edge.Node), Role::AngleBracketList)
		) return true;
		// 開き又は閉じの括弧の返戻
		return IsOpening ?
		IsEdgeRole(Syntax, Edge, Role::OpeningBraceToken, GeneratedToken::BlockOpen) ||
		IsEdgeRole(Syntax, Edge, Role::OpeningParenToken, GeneratedToken::CallOpen) ||
		IsEdgeRole(Syntax, Edge, Role::OpeningBracketToken) :
		IsEdgeRole(Syntax, Edge, Role::ClosingBraceToken, GeneratedToken::BlockClose) ||
		IsEdgeRole(Syntax, Edge, Role::ClosingParenToken, GeneratedToken::CallClose) ||
		IsEdgeRole(Syntax, Edge, Role::ClosingSquareToken);
	}

	/**
	 * 要素を書いたかの判定関数
	 * @return 区間の開始を書いて居れば `true`
	 */
	bool Canonicalizer::Emitter::HasItems() const {
		// 開始の有無の返戻
		return HasStarted;
	}

	/**
	 * 区間の末尾の要素の取得関数（後で其の後へ要素を繋ぐ位置）
	 * @return 末尾の要素の番号（無ければ無）
	 */
	uint32_t Canonicalizer::Emitter::GetEnd() const {
		// 末尾の要素の番号の返戻
		return Span.Last;
	}

	/**
	 * 区間の開始の書込関数
	 * 根の組立はアンカーの開始を書き，其の他の組立の包みの開始は完了時に区間の前へ繋ぐ
	 * 償却 O(1)
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 要素又は繋がりのメモリーを確保出来ない場合
	 * @throws std::length_error 要素又は繋がりの数が上限を超える場合
	 */
	void Canonicalizer::Emitter::Start() {
		// 開始済の場合の終了
		if(HasStarted) return;
		HasStarted = true;
		if(!HasWrap && RootNode != NoNode) {
			// 根のアンカーの開始の書込
			FormatItem Anchor;
			Anchor.Kind = FormatItemKind::AnchorBegin;
			Anchor.Node = RootNode;
			FormatWriter &IR = State->IR;
			IR.Append(IR.Write(Anchor), Span);
		}
		// 終了
		return;
	}

	/**
	 * 内容の前に置く区間と深さの範囲の開始の書込関数
	 * 開いて居て開始を未だ書いて居ない範囲の数 D に対し O(D)
	 * @param IsFirm 条件付断片以外の内容か
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 要素又は繋がりのメモリーを確保出来ない場合
	 * @throws std::length_error 要素又は繋がりの数が上限を超える場合
	 */
	void Canonicalizer::Emitter::Enter(const bool IsFirm) {
		// 区間と未書込の深さの範囲の開始の書込
		Start();
		FormatWriter &IR = State->IR;
		for(OpenRange &Range : Scopes) if(!Range.IsWritten) {
			FormatItem Begin;
			Begin.Kind = FormatItemKind::IndentBegin;
			Range.Before = Span.Last;
			Range.Begin = IR.Write(Begin);
			IR.Append(Range.Begin, Span);
			Range.IsWritten = true;
		}
		if(IsFirm && !Scopes.empty()) Scopes.back().IsFirm = true;
		// 終了
		return;
	}

	/**
	 * 内容の要素の書込関数
	 * 償却 O(1) と未書込の開始の書込の費用
	 * @param Element 要素
	 * @param Attributes グループの開始と空行の規則の属性
	 * @return 書いた要素の番号
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 要素又は繋がりのメモリーを確保出来ない場合
	 * @throws std::length_error 要素又は繋がりの数が上限を超える場合
	 */
	uint32_t Canonicalizer::Emitter::WriteItem(const FormatItem &Element, const ItemAttributes &Attributes) {
		// 開始を書いた後の要素の書込と区間の末尾への接続
		Enter(true);
		FormatWriter &IR = State->IR;
		const uint32_t Id = IR.Write(Element, Attributes);
		IR.Append(Id, Span);
		// 書いた要素の番号の返戻
		return Id;
	}

	/**
	 * 要素の追加関数
	 * 償却 O(1) と未書込の開始の書込の費用
	 * @param Element 追加する要素
	 * @param Flat 要素の平坦時のテキスト
	 * @param IsBreak 必須改行を含む要素か
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::Push(const FormatItem &Element, const std::string_view Flat, const bool IsBreak) {
		// 追加した要素に応じた先頭と末尾の更新
		FlushSpace();
		WriteItem(Element);
		if(!Flat.empty()) {
			HasClauseBoundary = false;
			const FormatItemKind Kind = Element.Kind;
			EdgeItem Cur;
			Cur.Item = State->NextItem++;
			Cur.Node = Element.Node;
			Cur.Kind = Kind;
			Cur.Generated = Element.Generated;
			Cur.FirstChar = static_cast<unsigned char>(Flat.front());
			Cur.LastChar = static_cast<unsigned char>(Flat.back());
			Cur.DoesEndWithNewline = Kind == FormatItemKind::HardBreak || Kind == FormatItemKind::Verbatim && EndsLine(State->Syntax, Flat);
			Cur.DoesEndWithSpace = (
				Kind == FormatItemKind::Space || Kind == FormatItemKind::SoftBreak || Kind == FormatItemKind::Token ||
				Kind == FormatItemKind::Verbatim
			) && Flat.ends_with(' ');
			if(Head.Item == NoItem) Head = Cur;
			BeforeTail = Tail;
			Tail = Cur;
		}
		// 改行状態の記録
		HasHardBreak = HasHardBreak || IsBreak;
		// 終了
		return;
	}

	/**
	 * 後続が確定した空白の生成関数
	 * 固定数の要素の追加に対し償却 O(1)
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::FlushSpace() {
		// 待つ空白が無い場合の終了
		if(!HasPendingSpace) return;
		HasPendingSpace = false;
		FormatItem Space;
		Space.Kind = FormatItemKind::Space;
		Space.Text = State->IR.Keep(" ");
		Push(Space, " ", false);
		// 終了
		return;
	}

	/**
	 * 字を持つ要素の無い組立かの判定関数
	 * @return 字を持つ要素が無ければ `true`
	 */
	bool Canonicalizer::Emitter::IsEmpty() const {
		// 先頭の要素の有無の返戻
		return Head.Item == NoItem && !HasPendingSpace;
	}

	/**
	 * 末尾が改行かの判定関数
	 * @return 改行なら `true`
	 */
	bool Canonicalizer::Emitter::IsAtLineStart() const {
		// 末尾が有り，必須改行又は改行で終わる逐語かの返戻
		return !HasPendingSpace && Tail.Item != NoItem && Tail.DoesEndWithNewline;
	}

	/**
	 * 末尾が後続節へ接続する本体の境界かの判定関数（整形仕様 7.1，規約の閉波括弧と同じ行に続ける `else`）
	 * 波括弧を選べる本体が末尾の組立を加えた後，字を持つ要素を加えて居なければ其の本体の境界とする
	 * O(1)
	 * @return 末尾の本体が後続節の置場を決めるなら `true`
	 */
	bool Canonicalizer::Emitter::IsAtClauseBoundary() const {
		// 末尾の本体の後続節の境界の返戻
		return HasClauseBoundary;
	}

	/**
	 * 出力の位置が改行を持たない埋込コードの中に在るかの判定関数（整形仕様 5.2）
	 * 空の組立の位置は，ドキュメント順に組み立てた直前の葉の後とする
	 * O(1)
	 * @return 改行を持たない埋込コードの中なら `true`
	 */
	bool Canonicalizer::Emitter::IsInFlatCode() const {
		// 出力の位置の直前の葉の特定
		const NodeId Last = Tail.Node != NoNode ? Tail.Node : Tail.Item == NoItem ? State->LastLeaf : NoNode;
		// 直前の葉を含む埋込コードの改行の有無の返戻
		return Last != NoNode && State->Contexts[Last].IsInFlatCode;
	}

	/**
	 * 末尾が空白かの判定関数
	 * @return 空白なら `true`
	 */
	bool Canonicalizer::Emitter::HasTrailingSpace() const {
		// 末尾が有り，空白の葉又は平坦時に空白で終わる境界かの返戻
		return HasPendingSpace || Tail.Item != NoItem && Tail.DoesEndWithSpace;
	}

	/**
	 * 末尾のトークンの役割の判定関数
	 * @param Syntax 構文モデル
	 * @param Role トークンの役割
	 * @param Generated 生成したトークンの種類
	 * @return 何れかの役割に当れば `true`
	 */
	bool Canonicalizer::Emitter::IsTailRole(const SyntaxModel &Syntax, const Role Role, const GeneratedToken Generated) const {
		// 末尾の役割の返戻
		return !HasPendingSpace && IsEdgeRole(Syntax, Tail, Role, Generated);
	}

	/**
	 * 末尾の要素の取得関数
	 * @return 末尾の要素
	 */
	Canonicalizer::EdgeItem Canonicalizer::Emitter::GetLast() const {
		// 待つ空白の平坦形の端
		EdgeItem Pending;
		Pending.Kind = FormatItemKind::Space;
		Pending.FirstChar = ' ';
		Pending.LastChar = ' ';
		Pending.DoesEndWithSpace = true;
		// 末尾の要素の返戻
		return HasPendingSpace ? Pending : Tail;
	}

	/**
	 * 末尾の直前の要素の取得関数
	 * @return 直前の要素
	 */
	Canonicalizer::EdgeItem Canonicalizer::Emitter::GetPreceding() const {
		// 直前の要素の返戻
		return HasPendingSpace ? Tail : BeforeTail;
	}

	/**
	 * 埋込コードのタグの全体で改行を選ぶ境界の追加関数（整形仕様 7.2.2）
	 * 開きの後と閉じの前へ同じグループを出現させ，行分割が，間に境界を持つ全てのグループの確定の後で，２つの境界の間が１行に収まるかを測る
	 * 固定数の要素の追加に対し償却 O(1)
	 * @param Group タグのグループ
	 * @param Flat 平坦時のテキスト（入力の終わりの前は空）
	 * @param CanBreak 境界に改行を置けるか（置けない境界は平坦時のテキストの儘とする）
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 要素のメモリーを確保出来ない場合
	 * @throws std::length_error 要素の数が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::AppendCodeEdge(const uint32_t Group, const std::string_view Flat, const bool CanBreak) {
		// 折れない領域の中の境界の終了
		if(State->NoBreakDepth) {
			HasPendingSpace = true;
			// 平坦形の境界を置いた場合の終了
			return;
		}
		// 待つ空白は境界の平坦形に含まれる
		HasPendingSpace = false;
		FormatItem Begin, Candidate, End;
		Begin.Kind = FormatItemKind::GroupBegin;
		Begin.Group = Group;
		ItemAttributes Attributes;
		Attributes.IsCodeTag = true;
		WriteItem(Begin, Attributes);
		Candidate.Kind = CanBreak ? FormatItemKind::SoftBreak : FormatItemKind::Space;
		Candidate.Text = State->IR.Keep(Flat);
		Push(Candidate, Flat, false);
		End.Kind = FormatItemKind::GroupEnd;
		WriteMarker(End);
		// 終了
		return;
	}

	/**
	 * 埋込コードのタグの開きの後の境界の配置関数（整形仕様 7.2.2）
	 * タグを開く境界の直後に置く空白・改行は，何の組立が置く物でも，タグ毎に決めた配置に従う
	 * 償却 O(1)
	 * @return 末尾がタグの開きか其の後に置いた境界で，続けて空白・改行を置かないなら `true`
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 要素のメモリーを確保出来ない場合
	 * @throws std::length_error 要素の数が保持領域の最大長を超える場合
	 */
	bool Canonicalizer::Emitter::HasPlacedCodeEdge() {
		// 続く空白を既に待つ位置の返戻
		if(HasPendingSpace) return false;
		// 境界を置いた後の返戻
		if(Tail.IsCodeEdge) return true;
		// 出力の位置の直前の葉（空の組立の位置は，ドキュメント順に組み立てた直前の葉の後）
		const NodeId Last = Tail.Node != NoNode ? Tail.Node : Tail.Item == NoItem ? State->LastLeaf : NoNode;
		// 開きの後でない位置の返戻
		if(Last == NoNode || State->NoBreakDepth) return false;
		// 外側又は内側の組立が境界を置いた開きの後の返戻
		if(Last == State->EdgeLeaf) return true;
		// 葉で終わる境界の内，タグを開く物への遡上
		const SyntaxModel &Syntax = State->Syntax;
		NodeId Opener = Last;
		while(
			State->Contexts[Opener].IsCodeTagEdge && !State->Contexts[Opener].OpensCodeLayout && Syntax.GetNextSibling(Opener) == NoNode &&
			Syntax.GetParentOf(Opener) != NoNode
		) Opener = Syntax.GetParentOf(Opener);
		const NodeCtx &Edge = State->Contexts[Opener];
		if(Edge.OpensCodeLayout == static_cast<uint8_t>(CodeTagLayout::Broken)) {
			FormatItem Newline;
			Newline.Kind = FormatItemKind::HardBreak;
			Push(Newline, "\n", true);
		} else if(Edge.OpensCodeLayout == static_cast<uint8_t>(CodeTagLayout::Ranged)) {
			AppendCodeEdge(Edge.GetExtra().OpensCodeGroup, " ", true);
		// 他の組立が配置を選ぶ開きの後の返戻
		} else return false;
		Tail.IsCodeEdge = true;
		State->EdgeLeaf = Last;
		// 境界を置いた事の返戻
		return true;
	}

	/**
	 * 必須改行の追加関数
	 * 償却 O(1)
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::Break() {
		// タグの開きの後の境界を置いた終了
		if(HasPlacedCodeEdge()) return;
		// 改行を持たない埋込コードの中は，改行の有無が出力本文を変え得る為に改行を置かず空白とする（整形仕様 5.2）
		if(IsInFlatCode()) {
			HasPendingSpace = true;
			// 空白で区切った場合の終了
			return;
		}
		// 必須改行の追加
		FormatItem Newline;
		Newline.Kind = FormatItemKind::HardBreak;
		Push(Newline, "\n", true);
		// 終了
		return;
	}

	/**
	 * 始まりの選択可能な境界を必須改行へ変える関数（整形仕様 7.2.2）
	 * 閉じの前に選択可能な境界を置かない埋込コードのタグは，中身が必須改行を持つ時に開きの後も必須改行とする
	 * O(1)
	 */
	void Canonicalizer::Emitter::BreakOpening() {
		// 必須改行を持たない組立の終了
		if(!HasHardBreak) return;
		// 始まりの選択可能な境界の変更
		if(FormatItem &Opening = State->IR.Edit(Span.First); Opening.Kind == FormatItemKind::SoftBreak) {
			Opening.Kind = FormatItemKind::HardBreak;
			Opening.Text = {};
		}
		// 終了
		return;
	}

	/**
	 * 種類で指定した固定トークンの追加関数
	 * 固定トークンのテキスト長 L に対し O(L) と出力生成の総費用
	 * @param Syntax 構文モデル
	 * @param Token 規則から生成するトークンの種類
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::AppendGenerated(const SyntaxModel &Syntax, const GeneratedToken Token) {
		// 種類で指定した固定トークンの追加
		const std::string_view Spelling = GetGeneratedSpelling(Syntax, Token);
		// 綴りの無いトークンの場合の終了
		if(Spelling.empty()) return;
		if(Tail.ShouldBreakAfter) Break();
		FormatItem Generated;
		Generated.Generated = Token;
		Generated.Text = State->IR.Keep(Spelling);
		Push(Generated, Spelling, false);
		// 終了
		return;
	}

	/**
	 * 言語毎の綴りを持つ語の追加関数
	 * 語のテキスト長 L に対し O(L) と出力生成の総費用
	 * @param Syntax 構文モデル
	 * @param Meaning 語の意味
	 * @param ShouldSpaceBefore 語の前に空白を置くか
	 * @param ShouldSpaceAfter 語の後に空白を置くか
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::AppendGenerated(
		const SyntaxModel &Syntax,
		const Word Meaning,
		const bool ShouldSpaceBefore,
		const bool ShouldSpaceAfter
	) {
		// 言語毎の綴りを持つ語の追加
		std::string Rendered;
		if(Tail.ShouldBreakAfter) Break();
		else if(ShouldSpaceBefore) Rendered.push_back(' ');
		Rendered.append(Syntax.GetRules().GetSpelling(Meaning));
		if(ShouldSpaceAfter) Rendered.push_back(' ');
		// テキストの無い場合の終了
		if(Rendered.empty()) return;
		FormatItem Word;
		Word.Text = State->IR.Keep(Rendered);
		Push(Word, Rendered, false);
		// 終了
		return;
	}

	/**
	 * 空白の追加関数
	 * 固定数の要素の追加に対し償却 O(1)
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::Space() {
		// タグの開きの後の境界を置いた終了
		if(HasPlacedCodeEdge()) return;
		// 空白の追加
		if(Tail.ShouldBreakAfter) Break();
		else HasPendingSpace = true;
		// 終了
		return;
	}

	/**
	 * 保持する原文の間隙の追加関数（整形仕様 5.4，5.6）
	 * マクロ・リテラル・エラー領域の内部の間隙は其の儘コピーし，他の間隙のインデントは配置へ委ねる
	 * エラー領域と前後の構文単位の境界の原文の空行は保つ（連続する空行は１行の空行にする）
	 * 間隙のテキスト長 L に対し O(L) と出力要素の生成の総費用
	 * @param Boundary 原文の間隙と其の由来
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::Gap(const SemanticBoundary &Boundary) {
		// 保持する原文の間隙の追加
		const std::string_view Text = Boundary.Gap;
		if(Boundary.Src == PreservedSrc::LiteralContent || Boundary.Src == PreservedSrc::ErrorContent) {
			// 保つ間隙の無い場合の終了
			if(Text.empty()) return;
			const bool IsLiteral = Boundary.Src == PreservedSrc::LiteralContent;
			FormatItem Item = MakeVerbatim(State->IR, Text, NoNode, IsLiteral);
			// エラー領域の間隙は，読み飛ばしたトークンを含まなければコードの境界の為，改行の後の行の前へコメントを置ける（整形仕様 8.5.4）
			if(Boundary.Src == PreservedSrc::ErrorContent && Text.find_first_not_of(" \t\n") == std::string_view::npos) {
				Item.Traits |= IsTokenGapTrait;
			}
			Push(Item, Text, !IsLiteral && Item.Traits & HasNewlineTrait);
			// 逐語の間隙をコピーした場合の終了
			return;
		}
		bool HasBlank = false;
		for(size_t Cursor = 0, Line = 0;; ++Line) {
			const size_t Newline = Text.find('\n', Cursor);
			std::string_view Piece = Text.substr(Cursor, Newline == std::string_view::npos ? std::string_view::npos : Newline - Cursor);
			// 行頭のインデントと行末の空白の除去
			if(Line) Piece.remove_prefix(std::min(Piece.find_first_not_of(" \t\r"), Piece.size()));
			if(Newline != std::string_view::npos) {
				Piece.remove_suffix(Piece.size() - std::min(Piece.find_last_not_of(" \t\r") + 1, Piece.size()));
			}
			if(Line) Break();
			// 前後の改行の間に内容の無いエラー領域の境界の行は，原文の空行として保つ
			if(Line && Newline != std::string_view::npos && Piece.empty() && Boundary.Src == PreservedSrc::ErrorBoundary && !HasBlank) {
				Blank(NoNode, NoNode, true);
				HasBlank = true;
			}
			if(!Piece.empty()) Push(MakeVerbatim(State->IR, Piece), Piece, false);
			if(Newline == std::string_view::npos) break;
			Cursor = Newline + 1;
		}
		// 終了
		return;
	}

	/**
	 * 空行の規則の追加関数（整形仕様 7.3）
	 * テキストを持たず，前後の宣言の複数行か構造種別の違いで空行を置くかを出力の具体化で決める
	 * 償却 O(1)
	 * @param Before 前の宣言
	 * @param After 後の宣言
	 * @param IsForced 常に空行を置くか
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::Blank(const NodeId Before, const NodeId After, const bool IsForced) {
		// 空行の前後と強制条件を持つ要素の記録
		FlushSpace();
		FormatItem Rule;
		Rule.Kind = FormatItemKind::BlankLine;
		ItemAttributes Attributes;
		Attributes.Before = Before;
		Attributes.After = After;
		Attributes.IsForced = IsForced;
		WriteItem(Rule, Attributes);
		// 終了
		return;
	}

	/**
	 * 選択可能な境界の追加関数
	 * 組立の完了時に此のビルダーのグループへ所属させる（所属を指定した境界は，先に出現した其の別の組立のグループへ所属させる）
	 * 平坦時のテキスト長 L に対し O(L) と出力生成の総費用
	 * @param Flat 平坦時のテキスト（空白又は密着）
	 * @param Group 所属させる別の組立のグループ（此のビルダーのグループなら無）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::Soft(const std::string_view Flat, const uint32_t Group) {
		// タグの開きの後の境界を置いた終了
		if(HasPlacedCodeEdge()) return;
		// 改行を持たない埋込コードの中は平坦形の儘とする（整形仕様 5.2）
		if(Tail.Node != NoNode && State->Contexts[Tail.Node].IsInFlatCode) {
			HasPendingSpace = HasPendingSpace || !Flat.empty();
			// 平坦形の境界を置いた場合の終了
			return;
		}
		// 選択可能な境界の追加（後続の前に改行を要する末尾の後は，候補をグループの測定区間へ残して改行する，行分割仕様 2.3）
		const std::string_view Text = Tail.ShouldBreakAfter ? std::string_view() : Flat;
		FormatItem Candidate;
		Candidate.Kind = FormatItemKind::SoftBreak;
		Candidate.Text = State->IR.Keep(Text);
		Candidate.Group = Group;
		Push(Candidate, Text, false);
		HasSoft = HasSoft || Group == NoGroup;
		if(Tail.ShouldBreakAfter) Break();
		// 終了
		return;
	}

	/**
	 * 組立のグループの展開時又は平坦時だけ出す断片の追加関数（整形仕様 7.1）
	 * グループは組立の完了時に決め，選択可能な境界を出さなかった組立では出さない
	 * 断片の部品数 C と部品のテキスト長 L に対し償却 O(C + L)
	 * @param Fragment 選んだ形だけで出す断片（トークン・空白・必須改行）
	 * @param IsActivatedWhenFlat 平坦時だけ有効な断片か
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::IfBroken(const std::initializer_list<FragmentPart> Fragment, const bool IsActivatedWhenFlat) {
		// 組立のグループの選択形に応じた断片の追加
		FlushSpace();
		Enter(false);
		FormatWriter &IR = State->IR;
		FormatItem Begin;
		Begin.Kind = FormatItemKind::IfBrokenBegin;
		Begin.Group = PendingGroup;
		if(IsActivatedWhenFlat) Begin.Traits = IsActivatedWhenFlatTrait;
		FormatSpan Piece;
		IR.Append(IR.Write(Begin), Piece);
		for(const FragmentPart &Part : Fragment) {
			FormatItem Element;
			Element.Kind = Part.Kind;
			Element.Generated = Part.Generated;
			if(Part.Kind != FormatItemKind::HardBreak) Element.Text = IR.Keep(Part.Text);
			IR.Append(IR.Write(Element), Piece);
		}
		FormatItem End;
		End.Kind = FormatItemKind::IfBrokenEnd;
		IR.Append(IR.Write(End), Piece);
		// 所属グループを完了時に決める断片の記録と区間の末尾への接続
		if(!Conditions.capacity()) Conditions = TakeList(State->SpareRuns);
		Conditions.push_back({Span.Last, Piece.First, Piece.Last});
		IR.Join(Piece, Span);
		// 終了
		return;
	}

	/**
	 * 組立済の要素の追加関数
	 * 子の前に置く要素を書いた後へ，書込済の子の区間を繋ぐ
	 * O(1) と未書込の開始の書込の費用
	 * @param Subtree 組立済の要素（テキストの無い要素は何もしない）
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::Append(Built &&Subtree) {
		// テキストの無い要素の場合の終了
		if(Subtree.Head.Item == NoItem) return;
		// 後送の終端の後のトークンは別の行へ置き，次の本文が既に持つ先頭改行（LF 又は CRLF）は其の儘使う
		if(Tail.ShouldBreakAfter && Subtree.Head.FirstChar != '\n' && Subtree.Head.FirstChar != '\r') Break();
		// 子の端と改行の状態の反映
		FlushSpace();
		Enter(true);
		State->IR.Join(Subtree.Span, Span);
		if(Head.Item == NoItem) Head = Subtree.Head;
		BeforeTail = Subtree.BeforeTail.Item == NoItem ? Tail : Subtree.BeforeTail;
		Tail = Subtree.Tail;
		HasClauseBoundary = Subtree.HasClauseBoundary;
		HasHardBreak = HasHardBreak || Subtree.HasBreak;
		// 終了
		return;
	}

	/**
	 * 後続へ密着させる為の未生成の空白の省略関数
	 */
	void Canonicalizer::Emitter::OmitSpace() {
		// 後続へ密着させる為の未生成の空白の省略
		HasPendingSpace = false;
		// 終了
		return;
	}

	/**
	 * 深さの範囲の開始関数
	 * 以後の要素を範囲の中へ置き，範囲が行を跨ぐ時に内容を１段深くする（整形仕様 7.3）
	 * 開始の要素は範囲へ最初の内容が来た時に書き，内容の無い範囲は生成しない
	 * 償却 O(1)
	 * @param IsConditional 組立のグループを展開した時だけ内容を深くするか
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::OpenScope(const bool IsConditional) {
		// 深さの範囲の開始
		FlushSpace();
		if(!Scopes.capacity()) Scopes = TakeList(State->SpareRanges);
		Scopes.emplace_back().IsConditional = IsConditional;
		// 終了
		return;
	}

	/**
	 * 深さの範囲の終了関数
	 * 償却 O(1)
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::CloseScope() {
		// 開いた範囲の無い場合の終了
		if(Scopes.empty()) return;
		FlushSpace();
		const OpenRange Range = Scopes.back();
		Scopes.pop_back();
		// 内容の無い範囲の終了
		if(!Range.IsWritten) return;
		FormatWriter &IR = State->IR;
		FormatItem End;
		End.Kind = FormatItemKind::IndentEnd;
		const uint32_t Before = Span.Last, Closed = IR.Write(End);
		IR.Append(Closed, Span);
		if(Range.IsFirm && !Scopes.empty()) Scopes.back().IsFirm = true;
		if(!Range.IsFirm || Range.IsConditional) {
			// 条件付断片だけを持つ範囲と，展開時だけ深くする範囲の開始と終了の記録
			if(!ConditionalScopes.capacity()) ConditionalScopes = TakeList(State->SpareRuns);
			ConditionalScopes.push_back({Range.Before, Range.Begin, Range.Begin});
			ConditionalScopes.push_back({Before, Closed, Closed});
		}
		// 終了
		return;
	}

	/**
	 * エラー領域の括弧の過不足に依る深さの範囲の開閉関数
	 * 閉じない開きの括弧は其の数だけ範囲を開き，閉じだけの括弧はエラー領域の開きの括弧で開いた範囲だけを閉じる（本体等の構造の範囲は其の構造が閉じる）
	 * 補正する深さ D に対し O(D)
	 * @param Balance 領域の中の開きの括弧の数から閉じの括弧の数を引いた数
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	void Canonicalizer::Emitter::ShiftErrorZoneScopes(const int Balance) {
		// 閉じない開きの括弧の数だけの範囲の開始
		for(int Count = Balance; Count > 0; --Count) {
			OpenScope();
			++ErrorZoneScopes;
		}
		// エラー領域の開きの括弧で開いた範囲の閉じ
		for(int Count = Balance; Count < 0 && ErrorZoneScopes; ++Count) {
			CloseScope();
			--ErrorZoneScopes;
		}
		// 終了
		return;
	}

	/**
	 * 端と改行の状態を変えない構造の要素の書込関数（統合宣言の開始・部分・終了と，部分を包むアンカー・グループ）
	 * 償却 O(1) と未書込の開始の書込の費用
	 * @param Element 構造の要素
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 列又は記録のメモリーを確保出来ない場合
	 * @throws std::length_error 列又は記録の要素数が上限を超える場合
	 */
	void Canonicalizer::Emitter::WriteMarker(const FormatItem &Element) {
		// 開始を書いた後の構造の要素の書込
		FlushSpace();
		WriteItem(Element);
		// 終了
		return;
	}

	/**
	 * 書込済の部分の端と改行の状態の合成関数（統合宣言の部分を出力順に合成し，前に置く要素を足さない）
	 * O(1)
	 * @param Part 書込済の部分（字を持たない部分は何もしない）
	 */
	void Canonicalizer::Emitter::Merge(const Built &Part) {
		// 内容の無い部分の終了
		if(Part.Head.Item == NoItem) return;
		// 部品の端と改行の状態の合成
		if(Head.Item == NoItem) Head = Part.Head;
		BeforeTail = Part.BeforeTail.Item == NoItem ? Tail : Part.BeforeTail;
		Tail = Part.Tail;
		HasHardBreak = HasHardBreak || Part.HasBreak;
		// 終了
		return;
	}

	/**
	 * 書込済の部分の区間の接続関数（統合宣言の部分を出力順に繋ぎ，前に置く要素を足さない）
	 * O(1) と未書込の開始の書込の費用
	 * @param Part 完了した部分
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 要素又は繋がりのメモリーを確保出来ない場合
	 * @throws std::length_error 要素又は繋がりの数が上限を超える場合
	 */
	void Canonicalizer::Emitter::Adopt(const Built &Part) {
		// 区間の末尾への部分の区間の接続
		Start();
		State->IR.Join(Part.Span, Span);
		// 終了
		return;
	}

	/**
	 * 区間の中の要素の後への要素の区間の接続関数（統合宣言の初期化子の前の区切を，区切の有無が決まった時に置く）
	 * O(1)
	 * @param After 此の要素の後へ繋ぐ
	 * @param Part 繋ぐ要素の区間
	 */
	void Canonicalizer::Emitter::Insert(const uint32_t After, const FormatSpan &Part) {
		// 指定の要素の後への接続
		State->IR.Insert(After, Part, Span);
		// 終了
		return;
	}

	/**
	 * 組立の完了関数
	 * 選択可能な境界を出した組立はグループとして包み，ノードのアンカーで包む
	 * 所属グループを決める条件付断片の要素数 C に対し O(C)
	 * @param Node アンカーのノード（無いなら包まない）
	 * @param Group グループの番号（無いならグループにしない）
	 * @return 組立済の要素
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超えるか，書込の対応が不整合な場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	Canonicalizer::Built Canonicalizer::Emitter::Finish(const NodeId Node, const uint32_t Group) {
		// グループのノードをアンカーのノードとする完了
		return Finish(Node, Group, Node, std::nullopt, {});
	}

	/**
	 * 生成形式の操作を持つグループの組立の完了関数
	 * 選択可能な境界を出した組立はグループとして包み，ノードのアンカーで包む
	 * 包みの開始は区間の前へ繋ぎ，字を持たない子の組立は区間を返さずに生成時に省く
	 * 所属グループを決める条件付断片の数 C に対し O(C)
	 * @param Node アンカーのノード（無いなら包まない）
	 * @param Group グループの番号（無いならグループにしない）
	 * @param GroupNode グループの開始のノード
	 * @param Operation グループの展開時に選ぶ構文上の操作（単なる折返には無）
	 * @param Attributes グループの開始の属性
	 * @return 組立済の要素
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	Canonicalizer::Built Canonicalizer::Emitter::Finish(
		const NodeId Node,
		const uint32_t Group,
		const NodeId GroupNode,
		const std::optional<FormOperation> Operation,
		const ItemAttributes &Attributes
	) {
		// 深さの範囲の確定
		FlushSpace();
		while(!Scopes.empty()) CloseScope();
		Built Result;
		// 何も書かずアンカーも持たない組立の返戻
		if(!HasStarted && (HasWrap ? Node : RootNode) == NoNode) return Result;
		Start();
		FormatWriter &IR = State->IR;
		const bool IsGrouped = HasWrap && HasSoft && Group != NoGroup;
		if(HasWrap) {
			// 条件付断片と条件付の深さの範囲の所属グループの確定と，選択可能な境界を出さなかった組立での其れ等の省略
			if(IsGrouped) {
				for(const ConditionalRun &Run : Conditions) IR.Edit(Run.First).Group = Group;
				for(const ConditionalRun &Run : ConditionalScopes) IR.Edit(Run.First).Group = Group;
			} else {
				// 書いた順に並べ（断片だけなら既に書いた順），後に書いた並びから切り離して書いた時の直前の要素を其の儘使う
				if(!ConditionalScopes.empty()) {
					Conditions.insert(Conditions.end(), ConditionalScopes.begin(), ConditionalScopes.end());
					std::sort(
						Conditions.begin(),
						Conditions.end(),
						// 先に書いた並びを先にする比較
						[](const ConditionalRun &Left, const ConditionalRun &Right) -> bool {
							// 最初の要素の番号の昇順の返戻
							return Left.First < Right.First;
						}
					);
				}
				for(size_t Idx = Conditions.size(); Idx--;) IR.Unlink(Conditions[Idx].Before, Conditions[Idx].Last, Span);
			}
			// 区間の前への包みの開始の接続と，区間の後で閉じる包みの終了の記録
			if(IsGrouped) {
				FormatItem Begin;
				Begin.Kind = FormatItemKind::GroupBegin;
				Begin.Group = Group;
				Begin.Node = GroupNode;
				if(Operation == FormOperation::BraceBody || Operation == FormOperation::Continuation) {
					Begin.Form = static_cast<uint8_t>(static_cast<uint8_t>(*Operation) + 1);
				}
				IR.Prepend(IR.Write(Begin, Attributes), Span);
				IR.CloseAfter(FormatItemKind::GroupEnd, Span);
			}
			if(Node != NoNode) {
				FormatItem Anchor;
				Anchor.Kind = FormatItemKind::AnchorBegin;
				Anchor.Node = Node;
				IR.Prepend(IR.Write(Anchor), Span);
				IR.CloseAfter(FormatItemKind::AnchorEnd, Span);
			}
		} else if(RootNode != NoNode) IR.CloseAfter(FormatItemKind::AnchorEnd, Span);
		Result.Group = IsGrouped ? Group : NoGroup;
		Result.Head = Head;
		Result.Tail = Tail;
		// 行を占めるディレクティブは，外側の何の組立に置かれても前後の兄弟との間を改行する（整形仕様 2.1，5.7）
		if(Node != NoNode) {
			// 式を本体とする定義もドキュメントの為に独立した行を要する（整形仕様 7.2.1）
			Result.Head.ShouldBreakBefore = Result.Head.ShouldBreakBefore || IsDirectiveLineBoundary(State->Syntax, NoNode, Node);
			if(State->Syntax.Is(Node, Role::TailValFunction) && !State->Contexts[Node].HasKeywordClose) {
				const DocumentationFact Fact = SignatureExtractor::GetDocumentationFact(State->Syntax, Node);
				Result.Head.ShouldBreakBefore = Result.Head.ShouldBreakBefore || Fact.IsDocumentable && Fact.Anchor == Node;
			}
			// 後の改行が読みを決める属性・アノテーションも，後の兄弟との間を改行する（整形仕様 2.1）
			Result.Tail.ShouldBreakAfter = Result.Tail.ShouldBreakAfter || IsDirectiveLineBoundary(State->Syntax, Node, NoNode) ||
			IsDetachedAttribute(State->Syntax, Node);
		}
		Result.BeforeTail = BeforeTail;
		Result.HasBreak = HasHardBreak;
		Result.HasClauseBoundary = HasClauseBoundary;
		Conditions.clear();
		ConditionalScopes.clear();
		// 字を持たない子の組立の生成時の省略と，其の他の組立の区間の受渡
		if(!IsOmittable || Head.Item != NoItem) Result.Span = Span;
		Span = {};
		// 組立済の要素の返戻
		return Result;
	}

	/**
	 * コンストラクター（要素を書く構築中の状態を受け取る）
	 * @param Owner 構築中の状態
	 */
	Canonicalizer::Emitter::Emitter(Builder &Owner) : State(&Owner) {}

	/**
	 * コンストラクター（根の組立のアンカーのノードを受け取る）
	 * @param Owner 構築中の状態
	 * @param Root 根のアンカーのノード（無ければアンカーを置かない）
	 */
	Canonicalizer::Emitter::Emitter(Builder &Owner, const NodeId Root) : State(&Owner),
	RootNode(Root),
	IsOmittable(false),
	HasWrap(false) {}

	/**
	 * コンストラクター（統合宣言の部分の様に，字の有無に依らず保つ組立）
	 * @param Owner 構築中の状態
	 * @param IsPart 字を持たなくても省かないか
	 */
	Canonicalizer::Emitter::Emitter(Builder &Owner, const bool IsPart) : State(&Owner), IsOmittable(!IsPart) {}

	/**
	 * デストラクター（使い終えた並びの領域を構築中の状態の作業領域へ返す）
	 * O(1)
	 */
	Canonicalizer::Emitter::~Emitter() {
		// 深さの範囲と要素の区間の並びの領域の返却
		ReturnList(std::move(Scopes), State->SpareRanges);
		ReturnList(std::move(Conditions), State->SpareRuns);
		ReturnList(std::move(ConditionalScopes), State->SpareRuns);
		// 終了
		return;
	}
} // namespace Core
