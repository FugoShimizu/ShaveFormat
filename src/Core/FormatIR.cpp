#include "FormatIR.hpp"
#include "NodeId.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include "../Util/CharClass.hpp"
#include "../Util/FormatLimitExceeded.hpp"
#include "../Util/LayoutTypes.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Core {
	/**
	 * コンストラクター（構文を読んで空の列を作る）
	 * @param NormalizedSyntax 読取専用の正規化後の構文
	 * @throws std::bad_alloc 列又は作業列のメモリーを確保出来ない場合
	 */
	FormatWriter::FormatWriter(const SyntaxModel &NormalizedSyntax) : Syntax(NormalizedSyntax) {
		// 根の文脈の準備
		Contexts.emplace_back();
		// 終了
		return;
	}

	/**
	 * テキストの追加関数
	 * テキスト長 B に対し償却 O(B)
	 * @param Text テキスト
	 * @return 共有領域の中の範囲
	 * @throws FormatLimitExceeded 共有領域の大きさが番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキストのメモリーを確保出来ない場合
	 * @throws std::length_error テキストが保持領域の最大長を超える場合
	 */
	FormatRange FormatWriter::Keep(const std::string_view Text) {
		// 共有するテキストの大きさの上限の確認
		if(Text.size() > std::numeric_limits<uint32_t>::max() - Result.Texts.size()) {
			throw FormatLimitExceeded("the intermediate representation exceeds its index range", FailureReason::FormatterDefect);
		}
		const FormatRange Range{static_cast<uint32_t>(Result.Texts.size()), static_cast<uint32_t>(Text.size())};
		// トークン本文の共有領域への追加
		Result.Texts.append(Text);
		// 追加したテキストの範囲の返戻
		return Range;
	}

	/**
	 * 要素の作成関数
	 * 要素を作った位置に１度だけ書き，グループの開始と空行の規則の属性を其の番号で引ける様に控える
	 * 償却 O(1)
	 * @param Item 要素（列の位置・対・後行順の番号は完了時に付ける）
	 * @param Attribute グループの開始と空行の規則の属性
	 * @return 要素の番号
	 * @throws FormatLimitExceeded 要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 要素又は繋がりのメモリーを確保出来ない場合
	 * @throws std::length_error 要素又は繋がりの数が上限を超える場合
	 */
	uint32_t FormatWriter::Write(const FormatItem &Item, const ItemAttributes &Attribute) {
		// 要素の数の上限の確認
		if(Result.Items.size() >= NoItem) {
			throw FormatLimitExceeded("the intermediate representation exceeds its index range", FailureReason::FormatterDefect);
		}
		const uint32_t Id = static_cast<uint32_t>(Result.Items.size());
		// 要素と繋がりの追加（属性を持つ要素は属性の番号を控える）
		FormatItem &Added = Result.Items.emplace_back(Item);
		Added.Match = NoItem;
		Added.Resolution = 0;
		if(Item.Kind == FormatItemKind::GroupBegin || Item.Kind == FormatItemKind::BlankLine) {
			Added.Detail = static_cast<uint32_t>(Attributes.size());
			Attributes.push_back(Attribute);
		}
		// 作った要素の番号の返戻
		return Id;
	}

	/**
	 * 作った要素の変更関数（条件付断片の所属グループを組立の完了時に決める）
	 * @param Id 要素の番号
	 * @return 変更出来る要素
	 */
	FormatItem &FormatWriter::Edit(const uint32_t Id) {
		// 要素の返戻
		return Result.Items[Id];
	}

	/**
	 * 要素の後の要素の番号の参照関数（列の完了前は対の位置のフィールドに区間の繋がりを持つ）
	 * @param Id 要素の番号
	 * @return 後の要素の番号（無ければ無）
	 */
	uint32_t &FormatWriter::LinkOf(const uint32_t Id) {
		// 対の位置のフィールドの返戻
		return Result.Items[Id].Match;
	}

	/**
	 * 区間の末尾への要素の接続関数
	 * O(1)
	 * @param Id 繋ぐ要素の番号（何処にも繋いで居ない事）
	 * @param Span 区間
	 */
	void FormatWriter::Append(const uint32_t Id, FormatSpan &Span) {
		// 末尾の要素の後への接続
		if(Span.Last == NoItem) Span.First = Id;
		else LinkOf(Span.Last) = Id;
		Span.Last = Id;
		// 終了
		return;
	}

	/**
	 * 区間の先頭への要素の接続関数（包みの開始を完了時に内容の前へ置く）
	 * O(1)
	 * @param Id 繋ぐ要素の番号（何処にも繋いで居ない事）
	 * @param Span 区間
	 */
	void FormatWriter::Prepend(const uint32_t Id, FormatSpan &Span) {
		// 先頭の要素の前への接続
		if(Span.First == NoItem) Span.Last = Id;
		else LinkOf(Id) = Span.First;
		Span.First = Id;
		// 終了
		return;
	}

	/**
	 * 区間の末尾への区間の接続関数
	 * O(1)
	 * @param Tail 後へ繋ぐ区間（空なら何もしない）
	 * @param Span 区間
	 */
	void FormatWriter::Join(const FormatSpan &Tail, FormatSpan &Span) {
		// 空の区間の場合の終了
		if(Tail.First == NoItem) return;
		// 末尾の要素の後への区間の接続
		if(Span.Last == NoItem) Span.First = Tail.First;
		else LinkOf(Span.Last) = Tail.First;
		Span.Last = Tail.Last;
		// 終了
		return;
	}

	/**
	 * 区間の中の要素の後への区間の接続関数（統合宣言の初期化子の前の区切を，区切の有無が決まった時に置く）
	 * O(1)
	 * @param After 此の要素の後へ繋ぐ（無ければ区間の先頭へ繋ぐ）
	 * @param Inserted 繋ぐ区間（空なら何もしない）
	 * @param Span 区間
	 */
	void FormatWriter::Insert(const uint32_t After, const FormatSpan &Inserted, FormatSpan &Span) {
		// 空の区間の場合の終了
		if(Inserted.First == NoItem) return;
		// 前後の要素との接続
		const uint32_t Following = After == NoItem ? Span.First : LinkOf(After);
		if(After == NoItem) Span.First = Inserted.First;
		else LinkOf(After) = Inserted.First;
		LinkOf(Inserted.Last) = Following;
		if(Following == NoItem) Span.Last = Inserted.Last;
		// 終了
		return;
	}

	/**
	 * 区間からの要素の範囲の切離関数（選択可能な境界を出さなかった組立の条件付断片と，其れだけを含む深さの範囲を生成時に省く）
	 * O(1)
	 * @param Before 切り離す範囲の直前の要素（範囲が区間の先頭なら無）
	 * @param Last 切り離す範囲の最後の要素
	 * @param Span 区間
	 */
	void FormatWriter::Unlink(const uint32_t Before, const uint32_t Last, FormatSpan &Span) {
		// 範囲の前後の要素の接続
		const uint32_t After = LinkOf(Last);
		if(Before == NoItem) Span.First = After;
		else LinkOf(Before) = After;
		if(Span.Last == Last) Span.Last = Before;
		LinkOf(Last) = NoItem;
		// 終了
		return;
	}

	/**
	 * 区間を包む開始の終了の配置関数（アンカー又はグループの終了を，区間の末尾の要素の直後に列の完了時に置く）
	 * 終了の要素は列へ置く時に１度だけ作り，同じ要素の後で閉じる包みは内側から閉じる
	 * O(1)
	 * @param Kind 終了の要素の種類（数え切れない場合は其の場で作る）
	 * @param Span 開始を先頭へ繋いだ区間（空でない事）
	 * @throws FormatLimitExceeded 要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 要素のメモリーを確保出来ない場合
	 * @throws std::length_error 要素の数が上限を超える場合
	 */
	void FormatWriter::CloseAfter(const FormatItemKind Kind, FormatSpan &Span) {
		// 末尾の要素の後で閉じる包みの数の加算（数え切れない場合の終了の要素の作成）
		uint8_t &Count = Result.Items[Span.Last].Resolution;
		if(Count < std::numeric_limits<uint8_t>::max()) {
			++Count;
			++PendingEnds;
		} else {
			FormatItem End;
			End.Kind = Kind;
			Append(Write(End), Span);
		}
		// 終了
		return;
	}

	/**
	 * 生成元のグループの記録の取得関数
	 * 償却 O(1)，記録の伸長時 O(G)
	 * @param Group 生成元のグループの番号
	 * @return グループの記録
	 * @throws FormatLimitExceeded 番号の無いグループの場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 記録のメモリーを確保出来ない場合
	 * @throws std::length_error 記録の要素数が上限を超える場合
	 */
	FormatWriter::GroupRecord &FormatWriter::RecordOf(const uint32_t Group) {
		// 未知のグループの拒否と記録の伸長
		if(Group == NoGroup) throw FormatLimitExceeded("the format IR refers to an unknown group", FailureReason::FormatterDefect);
		if(Records.size() <= Group) Records.resize(static_cast<size_t>(Group) + 1);
		// グループの記録の返戻
		return Records[Group];
	}

	/**
	 * 条件付断片の境界の記録関数
	 * 条件付断片の左の境界は直ちに対応付け，右の境界は次の通常境界に到着した時に１度対応付ける
	 * 右の境界を待つ断片の数 C に対し償却 O(C)
	 * @param Group 境界が所属するグループ（必須境界は無）
	 * @param Cond 境界を囲む条件付断片のグループ
	 * @param IsHard 必須境界か
	 * @throws std::bad_alloc 記録のメモリーを確保出来ない場合
	 * @throws std::length_error 記録の要素数が上限を超える場合
	 */
	void FormatWriter::RecordBoundary(const uint32_t Group, const uint32_t Cond, const bool IsHard) {
		// 外側の条件付断片の記録
		if(Cond != NoGroup) {
			if(
				const std::pair<uint32_t, uint32_t> Edge{PrevBoundary, Cond};
				PrevBoundary != NoGroup && (LeftDependencies.empty() || LeftDependencies.back() != Edge)
			) LeftDependencies.push_back(Edge);
			if(PendingConditions.empty() || PendingConditions.back() != Cond) PendingConditions.push_back(Cond);
		} else if(IsHard || Group != NoGroup) {
			if(!IsHard) for(const uint32_t Pending : PendingConditions) RightDependencies.emplace_back(Group, Pending);
			PendingConditions.clear();
			PrevBoundary = IsHard ? NoGroup : Group;
		}
		// 終了
		return;
	}

	/**
	 * 開始の要素の内側の文脈の取得関数
	 * @return 外側から継ぐ所属と現在の必須境界の区間を持つ文脈
	 */
	FormatWriter::Context FormatWriter::Inherit() const {
		// 外側の文脈から継ぐ所属の複写
		const Context &Cur = Contexts.back();
		Context Next;
		Next.Enclosing = Cur.Enclosing;
		Next.Cond = Cur.Cond;
		Next.Control = Cur.Control;
		Next.IsBody = Cur.IsBody;
		Next.Continuation = Cur.Continuation;
		Next.ContinuationDepth = Cur.ContinuationDepth;
		Next.ChainPrefix = Cur.ChainPrefix;
		Next.Segment = Segment;
		Next.Begin = static_cast<uint32_t>(Result.Sequence.size());
		// 継いだ文脈の返戻
		return Next;
	}

	/**
	 * 終了の要素の配置と開始との対応付関数
	 * 償却 O(1)
	 * @param Opening 対応する開始の要素の種類
	 * @param Item 終了の要素
	 * @throws FormatLimitExceeded 開始と終了が対応しない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 列のメモリーを確保出来ない場合
	 * @throws std::length_error 列の要素数が上限を超える場合
	 */
	void FormatWriter::Close(const FormatItemKind Opening, FormatItem &Item) {
		// 開始と終了の対応の確認
		if(Contexts.size() < 2 || Contexts.back().Kind != Opening) {
			throw FormatLimitExceeded("the format IR has unbalanced begin and end elements", FailureReason::FormatterDefect);
		}
		const uint32_t Begin = Contexts.back().Begin, End = static_cast<uint32_t>(Result.Sequence.size());
		// 終了の要素の配置と，開始から継ぐ性質と対の位置の記録
		Result.Sequence.push_back(&Item);
		FormatItem &Start = Result.At(Begin);
		Item.Generated = Start.Generated;
		Item.Node = Start.Node;
		Item.Roles = Start.Roles;
		Item.Text = Start.Text;
		Item.Match = Begin;
		Item.Group = Start.Group;
		Item.Traits = Start.Traits;
		Item.Form = 0;
		Item.Resolution = 0;
		Item.Detail = NoDetail;
		Start.Match = End;
		// 終了
		return;
	}

	/**
	 * ノードの端のトークンの形の取得関数（整形仕様 8.5）
	 * ノードのトークンと逐語は最初と最後の葉のトークンの役割と，其の葉で始まる部分を続ける構文から，配置の段が挿入位置の前後の繋がりの判断に使う形を決める
	 * ノードの深さ D，最後の葉を終えるエスケープの開始の字の数 M，型引数の開き迄遡るトークンの数 N に対し O(D + M + N)
	 * @param Syntax 読取専用の期待構文
	 * @param Node テキストを持つ要素のノード
	 * @return 端のトークンの形の集合（`CodePiece::Shape`, 該当する役割が無ければ `0`）
	 * @throws std::out_of_range 端のトークンのノード又は子の位置が範囲外の場合
	 */
	uint16_t FormatWriter::GetEdgeShapesOf(const SyntaxModel &Syntax, const NodeId Node) {
		// 要素の最初と最後の葉のトークン
		const SyntaxNode *First = &Syntax.GetNode(Node), *Last = First;
		// １つの子だけを持つ共通の経路を１度辿り，分岐した後だけ両端を別々に辿る
		while(First->Children.size() == 1) First = Last = &Syntax.GetNode(First->Children.front());
		if(!First->Children.empty()) {
			Last = &Syntax.GetNode(First->Children.back());
			First = &Syntax.GetNode(First->Children.front());
			while(!First->Children.empty()) First = &Syntax.GetNode(First->Children.front());
			while(!Last->Children.empty()) Last = &Syntax.GetNode(Last->Children.back());
		}
		// マクロの本体の葉は空白を挟まないトークンの並びの為，端の字の括弧と区切を形とする（トークン間空白仕様 3.4）
		if(!First->Lexeme.empty() && First->Kind.Def && First->Kind.Def->Roles.test(static_cast<size_t>(Role::MacroBody))) {
			const SyntaxRules &Rules = Syntax.GetRules();
			const std::string_view Lead = First->Lexeme, Tail = Last->Lexeme;
			uint16_t Edges = 0;
			if(Rules.HasTokenRole(Lead.substr(0, 1), Role::ClosingBracketLead)) Edges |= CodePiece::StartsClosingBracket;
			if(Rules.HasTokenRole(Lead.substr(0, 1), Role::SeparatorLead)) Edges |= CodePiece::StartsSeparator;
			if(Rules.HasTokenRole(Tail.substr(Tail.size() - 1), Role::OpeningBracketTail)) Edges |= CodePiece::EndsOpeningBracket;
			// 端の字の形の返戻
			return Edges;
		}
		// 役割と形の対応
		static constexpr std::pair<Role, uint16_t> LeadShapes[] = {
			{Role::ClosingBraceLead, CodePiece::StartsClosingBrace},
			{Role::ClosingBracketLead, CodePiece::StartsClosingBracket},
			{Role::ColonToken, CodePiece::StartsColon},
			{Role::EmptyParensLead, CodePiece::StartsEmptyParens},
			{Role::OpeningParenToken, CodePiece::IsOpenParen},
			{Role::SeparatorLead, CodePiece::StartsSeparator}
		};
		static constexpr std::pair<Role, uint16_t> TailShapes[] =
		{{Role::OpeningBraceTail, CodePiece::EndsOpeningBrace}, {Role::OpeningBracketTail, CodePiece::EndsOpeningBracket}};
		// 同じ葉の綴りの定義を，形毎に引き直さず１度だけ取得する
		const auto GetToken = [&Syntax](const SyntaxNode &Leaf) -> const KindDef * {
			// 種別の無い葉の返戻
			if(!Leaf.Kind.Def) return nullptr;
			// 綴りがトークンと異なる区切の固定の意味の返戻
			if(Leaf.Facts.GetExtra().DelimiterDef) return Leaf.Facts.GetExtra().DelimiterDef;
			// 実際の綴りの定義の返戻
			return Syntax.GetRules().GetTokenDef(Leaf.Lexeme);
		};
		const KindDef *const LeadToken = GetToken(*First), *const TailToken = First == Last ? LeadToken : GetToken(*Last);
		const KindDef *const LeadNamed = First->Kind.IsNamed() ? First->Kind.Def : nullptr;
		const KindDef *const TailNamed = First == Last ? LeadNamed : Last->Kind.IsNamed() ? Last->Kind.Def : nullptr;
		// 葉の役割（綴りに対応するトークンの役割か，名前付の葉の種別の役割）
		const auto Has = [](const KindDef *const Token, const KindDef *const Named, const Role Wanted) -> bool {
			// 役割の有無の返戻
			return Token && Token->Roles.test(static_cast<size_t>(Wanted)) || Named && Named->Roles.test(static_cast<size_t>(Wanted));
		};
		// 端の葉からのトークンの形の合成
		uint16_t Shapes = 0;
		for(const std::pair<Role, uint16_t> &Entry : LeadShapes) if(Has(LeadToken, LeadNamed, Entry.first)) Shapes |= Entry.second;
		for(const std::pair<Role, uint16_t> &Entry : TailShapes) if(Has(TailToken, TailNamed, Entry.first)) Shapes |= Entry.second;
		// 型引数・型仮引数の並びを囲む山括弧は，演算子と綴りが同じ為，囲む構文から括弧の形とする（トークン間空白仕様 2.4）
		const auto IsAngle = [&Syntax](const SyntaxNode &Leaf, const KindDef *const Token, const Role Wanted) -> bool {
			// 並びを囲む山括弧かの返戻
			return Token && Token->Roles.test(static_cast<size_t>(Wanted)) && Leaf.Parent != NoNode &&
			Syntax.IsAny(Leaf.Parent, {Role::AngleBracketHost, Role::AngleBracketList});
		};
		if(IsAngle(*First, LeadToken, Role::GreaterThanToken)) Shapes |= CodePiece::StartsClosingBracket;
		if(IsAngle(*Last, TailToken, Role::LessThanToken)) Shapes |= CodePiece::EndsOpeningBracket;
		// 正規化後に型引数と紛れる比較の後は，折返と同じくコメント内の改行も置けない（行分割仕様 1.3，整形仕様 8.6）
		if(
			Syntax.IsTokenRole(Node, Role::GreaterThanToken) && Syntax.Is(Syntax.GetParentOf(Node), Role::GenericLookalikeOperator) &&
			SyntaxModel::GetTypeArgOpen(Syntax, Node, true) != NoNode
		) Shapes |= CodePiece::EndsAmbiguousComparison;
		// セレクターの頭のコロンは，前の語の区切でなく後の名前に付く
		if(Shapes & CodePiece::StartsColon && First->Parent != NoNode && Syntax.Is(First->Parent, Role::AttachedSelector)) {
			Shapes &= static_cast<uint16_t>(~CodePiece::StartsColon);
		}
		// 最初の葉で始まる最も外側の部分と其の親
		const bool IsNamed = First->Kind.IsNamed(), IsTight = Syntax.GetRules().HasTightOperators, NeedsHost = !IsNamed || IsTight;
		const SyntaxNode *Part = First, *Host = NeedsHost && First->Parent != NoNode ? &Syntax.GetNode(First->Parent) : nullptr;
		while(Host && &Syntax.GetNode(Host->Children.front()) == Part) {
			Part = Host;
			Host = Part->Parent == NoNode ? nullptr : &Syntax.GetNode(Part->Parent);
		}
		if(Host && Host->Kind.Def) {
			// 前の改行で構文を続けない部分かの判定（其の語を改行を越えて続ける構文の中を除く，整形仕様 8.6）
			const KindDef *const Outer = Host->Parent == NoNode ? nullptr : Syntax.GetNode(Host->Parent).Kind.Def;
			const auto HasWord = [First](const std::vector<std::string_view> &Words) -> bool {
				// 最初の葉の綴りが並びに在るかの返戻
				return std::ranges::find(Words, std::string_view(First->Lexeme)) != Words.end();
			};
			if(!IsNamed && HasWord(Host->Kind.Def->SameLineFollowers) && !(Outer && HasWord(Outer->ContinuingWords))) {
				Shapes |= CodePiece::StartsRestrictedLine;
			}
			// 前置・後置の演算子を持つ式の先頭でない部分（演算子でない参照の記号で始まる Swift の `.a` を除く）か，前の値・型に付く記号か，前だけを離すと前置の演算子に変わる，型を組み合わせる記号かの判定（整形仕様 8.6）
			if(
				IsTight && (
					Host->Kind.Def->Roles.test(static_cast<size_t>(Role::AttachedRangeOrUnary)) &&
					!Syntax.IsTokenRole(Host->Children.front(), Role::DotToken) || !Part->Kind.IsNamed() && (
						Host->Kind.Def->Roles.test(static_cast<size_t>(Role::TypeCombination)) ||
						Has(LeadToken, LeadNamed, Role::AmpersandToken) && Syntax.Is(Host->Children[Part->Idx - 1], Role::ImplicitReturnConformance)
					) || Part->Kind.Def && (
						Part->Kind.Def->Roles.test(static_cast<size_t>(Role::ExclamationMark)) ||
						Part->Kind.Def->Roles.test(static_cast<size_t>(Role::OptionalNavigationMark)) ||
						Part->Kind.Def->Roles.test(static_cast<size_t>(Role::PostfixAssertionMark))
					)
				)
			) Shapes |= CodePiece::StartsTightOperand;
		}
		if(!Last->Kind.IsNamed() && Last->Kind.Def && Last->Kind.Def->Roles.test(static_cast<size_t>(Role::RestrictedLineWord))) {
			Shapes |= CodePiece::EndsRestrictedWord;
		}
		// 最後のトークンが，後の改行で文を終える物かの判定（引用符を子に持つリテラルは，全体を１トークンとする為，最後の葉で終わる部分も調べる）
		if(Syntax.GetRules().HasAutomaticLineTerminator) for(const SyntaxNode *Tail = Last; Tail;) {
			if(Tail->Kind.Def && Tail->Kind.Def->Roles.test(static_cast<size_t>(Role::LineEndingToken))) {
				Shapes |= CodePiece::EndsLine;
				break;
			}
			const SyntaxNode *const Whole = Tail->Parent == NoNode ? nullptr : &Syntax.GetNode(Tail->Parent);
			Tail = Whole && &Syntax.GetNode(Whole->Children.back()) == Tail ? Whole : nullptr;
		}
		// 端のトークンの形の返戻
		return Shapes;
	}

	/**
	 * 配置の段が読むノードの性質と端の形の書込関数（整形仕様 7.1，7.3，コード配置は構文を読まずに此の属性を使う）
	 * 節見出・インデントで閉じる本体・リテラル・文の終端とカンマのトークン・所有領域を要素の性質とし，所有領域のノード毎の子のコードと閉タグを属性へ控える
	 * 子の数 C とノードの深さ D に対し O(C + D)
	 * @param Item 列へ置いた要素
	 * @throws std::bad_alloc 属性のメモリーを確保出来ない場合
	 * @throws std::length_error 属性の要素数が上限を超える場合
	 * @throws std::out_of_range 構文の照会がノード表の範囲外を参照する場合
	 */
	void FormatWriter::Describe(FormatItem &Item) {
		if(Item.Node == NoNode) {
			// 原文から保った間隙の，区切で始まる形（整形仕様 5.4，トークン間空白仕様 2.3）
			if(
				Item.Kind == FormatItemKind::Verbatim && Item.Text.Size &&
				IsListSeparatorChar(static_cast<unsigned char>(Result.GetTextOf(Item).front()))
			) Item.Shapes = CodePiece::StartsSeparator;
			// ノードを持たない要素の終了
			return;
		}
		const NodeId Node = Item.Node;
		uint8_t Roles = 0;
		// 属性を伴う節見出は先頭の属性から始まる
		// 継承の節の公開範囲の語は基底の修飾である
		const NodeId Heading = Syntax.Is(Node, Role::Transparent) && Syntax.Is(Syntax.GetNamedChild(Node, 0), Role::AttributeDecl) ?
		Syntax.GetLastNamedChild(Node) :
		Node;
		if(
			Syntax.IsNamed(Node) && Syntax.Is(Heading, Role::SectionHeader) && !Syntax.Is(Syntax.GetParentOf(Node), Role::BindingBaseClause)
		) Roles |= IsSectionHeaderRole;
		if(Syntax.Is(Node, Role::IndentedBody)) Roles |= IsIndentedBodyRole;
		if(IsLiteralAnchor(Syntax, Node)) Roles |= IsLiteralRole;
		if(Syntax.Is(Node, Role::CodeBoundary) || Syntax.Is(Node, Role::FlatCodeOpener) || Syntax.Is(Node, Role::CodeOpener)) {
			Roles |= IsCodeEdgeRole;
		}
		if(Syntax.IsTokenRole(Node, Role::StmtTerminatorToken)) Roles |= IsStmtTerminatorRole;
		else if(Syntax.IsTokenRole(Node, Role::CommaToken)) Roles |= IsCommaRole;
		if(const OwnedRegion *const Region = Syntax.GetRegionOf(Node)) {
			const bool IsEmpty = Region->Code->GetFragments().empty();
			if(IsEmpty) Roles |= IsEmptyRegionRole;
			// 子のコードを置く要素と，コード０行の子の所有領域の終了は，子のコードと閉タグを属性に持つ
			if(Item.Kind == FormatItemKind::OwnedRegion || IsEmpty && Item.Kind == FormatItemKind::AnchorEnd) {
				NodeId Close = NoNode;
				for(const NodeId Sibling : Syntax.GetChildrenOf(Syntax.GetParentOf(Node))) if(Syntax.Is(Sibling, Role::MarkupClose)) {
					Close = Sibling;
					break;
				}
				Result.Regions.push_back({Node, Region->Code, Close});
			}
		}
		Item.Roles = Roles;
		if(
			Item.Generated == GeneratedToken::None &&
			(Item.Kind == FormatItemKind::Token || Item.Kind == FormatItemKind::Space || Item.Kind == FormatItemKind::Verbatim)
		) Item.Shapes = GetEdgeShapesOf(Syntax, Node);
		// 終了
		return;
	}

	/**
	 * 要素の列への配置関数（整形仕様 7.1，行分割仕様 2.4）
	 * 要素を列の末尾の位置へ置き，開始と終了の対・グループの所属・決定単位の材料を同じ順に記録する
	 * アンカーのノードの子の数 C に対し償却 O(C + 1)
	 * @param Item 置く要素
	 * @throws FormatLimitExceeded 条件付断片のネスト，未知のグループの参照又は開始と終了の不整合（フォーマッターの不具合），又は要素数が番号の範囲を超える場合
	 * @throws std::bad_alloc 列又は作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 列又は作業列の要素数が上限を超える場合
	 * @throws std::out_of_range 構文の照会がノード表の範囲外を参照する場合
	 */
	void FormatWriter::Place(FormatItem &Item) {
		// 列の長さの上限の確認
		if(Result.Sequence.size() >= NoItem) {
			throw FormatLimitExceeded("the intermediate representation exceeds its index range", FailureReason::FormatterDefect);
		}
		const uint32_t Pos = static_cast<uint32_t>(Result.Sequence.size());
		const Context &Cur = Contexts.back();
		const FormatItem Source = Item;
		static const ItemAttributes Plain;
		const ItemAttributes &Attribute = Source.Detail == NoDetail ? Plain : Attributes[Source.Detail];
		// 葉の要素の配置
		const auto Emit = [&] -> FormatItem & {
			// 列の末尾への配置と，位置で決まる性質の初期化
			Result.Sequence.push_back(&Item);
			Item.Resolution = 0;
			Item.Traits = 0;
			Item.Form = 0;
			Item.Group = NoGroup;
			Item.Match = NoItem;
			Item.Detail = NoDetail;
			// 置いた要素の返戻
			return Item;
		};
		bool HasCodeNewline = false;
		switch(Source.Kind) {
		case FormatItemKind::AnchorBegin:
			{
				Context Next = Inherit();
				Next.Kind = Source.Kind;
				if(Syntax.Is(Source.Node, Role::BodyOwner) || Syntax.Is(Source.Node, Role::If) || Syntax.Is(Source.Node, Role::ElseClause)) {
					Next.Control = Source.Node;
					Next.IsBody = false;
					if(!Syntax.Is(Source.Node, Role::Control)) Next.ChainPrefix = NoGroup;
				}
				FormatItem &Element = Emit();
				// 終端の語で本体を閉じる代替構文も，語で閉じる構文とする（構文を確定出来ないエラー領域を除く，整形仕様 5.4，7.2.2，7.3）
				const bool IsWordClosed = Syntax.Is(Source.Node, Role::KeywordBlock) ||
				Syntax.GetRules().HasColonBodyEnds && !Syntax.Is(Source.Node, Role::Error) && SyntaxModel::HasChildMatching(
					Syntax,
					Source.Node,
					[this](const NodeId Child) -> bool {
						// 本体を閉じる語かの返戻
						return Syntax.Is(Child, Role::ColonBodyEnd);
					}
				);
				if(IsWordClosed) Element.Traits = IsBlockAnchorTrait;
				Contexts.push_back(Next);
			}
			break;
		case FormatItemKind::IndentBegin:
		case FormatItemKind::DeclBegin:
			{
				if(Source.Kind == FormatItemKind::DeclBegin && Source.Node == NoNode) {
					throw FormatLimitExceeded("the format IR has an invalid declaration split", FailureReason::FormatterDefect);
				}
				Context Next = Inherit();
				Next.Kind = Source.Kind;
				FormatItem &Element = Emit();
				if(Source.Kind == FormatItemKind::IndentBegin && Source.Group != NoGroup) {
					Element.Group = Source.Group;
					GroupRefs.push_back(Pos);
				}
				Contexts.push_back(Next);
			}
			break;
		case FormatItemKind::IfBrokenBegin:
			{
				if(Cur.Cond != NoGroup) {
					throw FormatLimitExceeded("conditional fragments are nested in the format IR", FailureReason::FormatterDefect);
				}
				Context Next = Inherit();
				Next.Kind = Source.Kind;
				Next.Cond = Source.Group;
				FormatItem &Element = Emit();
				Element.Group = Source.Group;
				Element.Traits = Source.Traits & IsActivatedWhenFlatTrait;
				GroupRefs.push_back(Pos);
				Contexts.push_back(Next);
			}
			break;
		case FormatItemKind::GroupBegin:
			{
				const uint32_t Group = Source.Group;
				GroupRecord &Record = RecordOf(Group);
				const bool IsFirst = !Record.IsSeen;
				Record.IsSeen = true;
				Context Next = Inherit();
				Next.Kind = Source.Kind;
				// 継続括弧と内側のコンテナーの測定を同じ単位へ所属させる
				if(Cur.Continuation != NoGroup && Cur.Continuation != Group && Cur.Cond == NoGroup) {
					UnitMembers.emplace_back(Cur.Continuation, Group);
				}
				Next.Entry = NextEntry++;
				if(Source.Form) Record.Form = Source.Form;
				Record.IsChainBody = Attribute.IsChainBody;
				Record.IsCodeTag = Attribute.IsCodeTag;
				const bool IsContinuation = Record.Form == static_cast<uint8_t>(FormOperation::Continuation) + 1;
				const bool IsBraceBody = Record.Form == static_cast<uint8_t>(FormOperation::BraceBody) + 1;
				if(IsContinuation) {
					Record.Prefix = Cur.Enclosing;
					Record.IsContinuationList = Syntax.Is(Source.Node, Role::BareTuple);
					Record.IsContinuationType = Syntax.Is(Source.Node, Role::TypeSyntax);
					if(Source.Node != NoNode) if(const NodeId Owner = Syntax.GetParentOf(Source.Node); Syntax.Is(Owner, Role::Assignment)) {
						if(Syntax.HasField(Source.Node, ChildRole::Type)) AnnotationGroups[Owner] = Group;
						else if(Syntax.HasField(Source.Node, ChildRole::Right)) if(
							const std::unordered_map<NodeId, uint32_t>::const_iterator Annotation = AnnotationGroups.find(Owner);
							Annotation != AnnotationGroups.end()
						) {
							Record.Annotation = Annotation->second;
							UnitMembers.emplace_back(Group, Annotation->second);
							RecordOf(Annotation->second).IsContinuationContent = true;
						}
					}
				}
				Next.Enclosing = Group;
				FormatItem &Element = Emit();
				Element.Group = Group;
				GroupRefs.push_back(Pos);
				GroupRecord &Current = RecordOf(Group);
				if(IsBraceBody) {
					if(IsFirst) Current.Prefix = Cur.ChainPrefix;
					Next.ChainPrefix = Current.IsChainBody ? Group : NoGroup;
					HeaderRecord &Header = Headers[Attribute.BodyParent];
					if(Header.Segment == Segment) for(const uint32_t Member : Header.Groups) UnitMembers.emplace_back(Group, Member);
					Header.Groups.clear();
					Next.IsBody = true;
				} else if(Syntax.Is(Source.Node, Role::BodyWrapper)) Next.ChainPrefix = NoGroup;
				Current.ExpansionDependency = Attribute.ExpansionDependency;
				if(IsContinuation) {
					Next.Continuation = Group;
					Next.ContinuationDepth = Depth;
				}
				Next.ParentGroup = Cur.Enclosing;
				Contexts.push_back(Next);
			}
			break;
		case FormatItemKind::DeclPart:
			{
				// 部分の順（接頭部，区切で並べる名前，中間部，初期化子，終端部，後に宣言が続く区分だけで出す終端，名前の後の型を借りる位置又は借りられる型注釈と其の後の残り）の確認
				Context &Decl = Contexts.back();
				const DeclPartRole Prev = Decl.Part == NoItem ? DeclPartRole::Tail : static_cast<DeclPartRole>(Result.At(Decl.Part).Form);
				const DeclPartRole Role = static_cast<DeclPartRole>(Source.Form);
				const bool IsNameEnd =
				Prev == DeclPartRole::Name || Prev == DeclPartRole::Borrow || Prev == DeclPartRole::Type || Prev == DeclPartRole::Rest;
				bool IsValid = false;
				if(Decl.Kind == FormatItemKind::DeclBegin) switch(Role) {
				case DeclPartRole::Prefix:
					IsValid = Decl.Part == NoItem;
					break;
				case DeclPartRole::Name:
					IsValid = Decl.Part != NoItem && !Decl.Vals && (Prev == DeclPartRole::Prefix || Prev == DeclPartRole::Separator);
					break;
				case DeclPartRole::Separator:
					IsValid = Decl.Part != NoItem && (IsNameEnd || Prev == DeclPartRole::Val);
					break;
				case DeclPartRole::Middle:
					IsValid = Decl.Part != NoItem && IsNameEnd;
					break;
				case DeclPartRole::Borrow:
				case DeclPartRole::Type:
					IsValid = Decl.Part != NoItem && Prev == DeclPartRole::Name;
					break;
				case DeclPartRole::Rest:
					IsValid = Decl.Part != NoItem && Prev == DeclPartRole::Type;
					break;
				case DeclPartRole::Val:
					IsValid = Decl.Part != NoItem && Decl.Vals < Decl.Names &&
					(Prev == DeclPartRole::Middle || Prev == DeclPartRole::Val || Prev == DeclPartRole::Separator && Decl.Vals);
					break;
				case DeclPartRole::Tail:
					IsValid = Decl.Part != NoItem && Prev == DeclPartRole::Val && Decl.Vals == Decl.Names;
					break;
				case DeclPartRole::Terminator:
					IsValid = Decl.Part != NoItem && Prev == DeclPartRole::Tail;
					break;
				}
				if(!IsValid) throw FormatLimitExceeded("the format IR has an invalid declaration split", FailureReason::FormatterDefect);
				Decl.Names += Role == DeclPartRole::Name;
				Decl.Vals += Role == DeclPartRole::Val;
				FormatItem &Element = Emit();
				Element.Form = Source.Form;
				if(Decl.Part != NoItem) Result.At(Decl.Part).Match = Pos;
				Decl.Part = Pos;
			}
			break;
		case FormatItemKind::SoftBreak:
			{
				// 所属を指定した境界は，其のグループが既に出現して居れば，其の範囲の中か後かに依らず其処へ所属させる
				const uint32_t Group = Source.Group != NoGroup && RecordOf(Source.Group).IsSeen ? Source.Group : Cur.Enclosing;
				if(Cur.Continuation != NoGroup && Group != Cur.Continuation && Depth == Cur.ContinuationDepth) {
					RecordOf(Group).IsContinuationContent = true;
				}
				RecordBoundary(Group, Cur.Cond, false);
				FormatItem &Element = Emit();
				Element.Group = Group;
				if(Source.Text.Size) Element.Traits = HasHeadContentTrait | HasTailContentTrait;
				if(Group != NoGroup) GroupRefs.push_back(Pos);
			}
			break;
		case FormatItemKind::HardBreak:
		case FormatItemKind::BlankLine:
		case FormatItemKind::OwnedRegion:
			{
				RecordBoundary(NoGroup, Cur.Cond, true);
				FormatItem &Element = Emit();
				if(Source.Kind == FormatItemKind::BlankLine) {
					Element.Detail = static_cast<uint32_t>(Result.Details.size());
					FormatItemDetail &Rule = Result.Details.emplace_back();
					Rule.Before = Attribute.Before;
					Rule.After = Attribute.After;
					Rule.IsForced = Attribute.IsForced;
				}
			}
			break;
		case FormatItemKind::Verbatim:
			HasCodeNewline = Source.Traits & HasCodeNewlineTrait;
			if(HasCodeNewline || Cur.Cond != NoGroup) RecordBoundary(NoGroup, Cur.Cond, HasCodeNewline);
			Emit().Traits = Source.Traits;
			break;
		case FormatItemKind::Token:
		case FormatItemKind::Space:
			{
				if(
					Cur.Continuation != NoGroup && Cur.Enclosing != Cur.Continuation && Cur.Cond == NoGroup && Depth == Cur.ContinuationDepth &&
					(Syntax.Is(Source.Node, Role::MemberAccessLead) || Syntax.Is(Source.Node, Role::MemberAccessTail))
				) RecordOf(Cur.Enclosing).IsContinuationMember = true;
				if(Cur.Cond != NoGroup) RecordBoundary(NoGroup, Cur.Cond, false);
				if(Source.Kind == FormatItemKind::Token && Cur.Cond == NoGroup) switch(Source.Generated) {
				case GeneratedToken::CallOpen:
					++Depth;
					break;
				case GeneratedToken::CallClose:
					--Depth;
					break;
				default:
					if(Source.Node != NoNode) Depth += Syntax.GetBracketLeadDelta(Source.Node);
					break;
				}
				FormatItem &Element = Emit();
				if(Source.Text.Size) Element.Traits = HasHeadContentTrait | HasTailContentTrait;
			}
			break;
		case FormatItemKind::AnchorEnd:
			Close(FormatItemKind::AnchorBegin, Item);
			Contexts.pop_back();
			break;
		case FormatItemKind::IndentEnd:
			Close(FormatItemKind::IndentBegin, Item);
			Contexts.pop_back();
			break;
		case FormatItemKind::IfBrokenEnd:
			Close(FormatItemKind::IfBrokenBegin, Item);
			GroupRefs.push_back(Pos);
			Contexts.pop_back();
			break;
		case FormatItemKind::DeclEnd:
			{
				const uint32_t Part = Contexts.back().Part;
				const DeclPartRole Last = Part == NoItem ? DeclPartRole::Prefix : static_cast<DeclPartRole>(Result.At(Part).Form);
				if(Contexts.back().Kind == FormatItemKind::DeclBegin && Last != DeclPartRole::Tail && Last != DeclPartRole::Terminator) {
					throw FormatLimitExceeded("the format IR has an invalid declaration split", FailureReason::FormatterDefect);
				}
				Close(FormatItemKind::DeclBegin, Item);
				if(Part != NoItem) Result.At(Part).Match = Pos;
				Contexts.pop_back();
			}
			break;
		case FormatItemKind::GroupEnd:
			{
				Close(FormatItemKind::GroupBegin, Item);
				const Context &Opened = Contexts.back();
				const uint32_t Group = Item.Group;
				GroupRecord &Record = RecordOf(Group);
				Record.Entry = Opened.Entry;
				Record.Parent = Opened.ParentGroup;
				GroupRefs.push_back(Pos);
				GroupEnds.push_back(Pos);
				if(Opened.Control != NoNode && !Opened.IsBody && Opened.Segment == Segment) {
					HeaderRecord &Header = Headers[Opened.Control];
					if(Header.Segment != Segment) Header.Groups.clear();
					Header.Segment = Segment;
					Header.Groups.push_back(Group);
				}
				Contexts.pop_back();
			}
			break;
		}
		// 終了の役割は開始から継ぐが，空の所有領域のアンカーは終了に子のコードと閉タグを記録する
		if(Item.Match == NoItem || Item.Kind == FormatItemKind::AnchorEnd && Item.Roles & IsEmptyRegionRole) Describe(Item);
		// 必須境界に依る区間の更新
		if(
			Contexts.back().Cond == NoGroup && (
				Source.Kind == FormatItemKind::HardBreak || Source.Kind == FormatItemKind::BlankLine ||
				Source.Kind == FormatItemKind::OwnedRegion || Source.Kind == FormatItemKind::Verbatim && HasCodeNewline
			)
		) ++Segment;
		// 終了
		return;
	}

	/**
	 * 包みの終了の列への配置関数（直前に置いた要素の後で閉じる包みの終了を内側から作って置く）
	 * 終了の数 C に対し償却 O(C)
	 * @param Count 置く終了の数
	 * @throws FormatLimitExceeded 閉じる開始がアンカー又はグループでないか，要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 要素又は列のメモリーを確保出来ない場合
	 * @throws std::length_error 要素又は列の数が上限を超える場合
	 */
	void FormatWriter::PlaceEnds(const uint32_t Count) {
		// 内側の包みからの終了の作成と配置
		for(uint32_t Idx = 0; Idx < Count; ++Idx) {
			const FormatItemKind Opening = Contexts.back().Kind;
			if(Opening != FormatItemKind::AnchorBegin && Opening != FormatItemKind::GroupBegin) {
				throw FormatLimitExceeded("the format IR has unbalanced begin and end elements", FailureReason::FormatterDefect);
			}
			if(Result.Items.size() >= NoItem) {
				throw FormatLimitExceeded("the intermediate representation exceeds its index range", FailureReason::FormatterDefect);
			}
			FormatItem &End = Result.Items.emplace_back();
			End.Kind = Opening == FormatItemKind::GroupBegin ? FormatItemKind::GroupEnd : FormatItemKind::AnchorEnd;
			Place(End);
		}
		// 終了
		return;
	}

	/**
	 * 列の完了関数（整形仕様 7.1，行分割仕様 2.4）
	 * ドキュメント全体の区間を１度辿って各要素を列の位置へ置き，包みの終了を其の位置で作る
	 * グループの番号を最後の出現の終了の順（後行順）で振り，決定単位の代表と参照先をグループの開始の属性へ書く
	 * 要素数 N，グループ数 G，グループの番号を持つ要素数 R と条件付断片の境界の記録数 C に対し O(N + G + R + C)
	 * @param Root ドキュメント全体の区間
	 * @return ドキュメント順の中間表現
	 * @throws FormatLimitExceeded 開始と終了の不整合・未知のグループの参照又は条件付断片の不整合（フォーマッターの不具合）の場合
	 * @throws std::bad_alloc 作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 作業表の要素数が上限を超える場合
	 */
	FormatIR FormatWriter::Finish(const FormatSpan &Root) {
		// 繋いだ順の要素の列への配置と開始と終了の対応の確認
		Result.Sequence.reserve(Result.Items.size() + PendingEnds);
		for(uint32_t Id = Root.First; Id != NoItem;) {
			FormatItem &Item = Result.Items[Id];
			const uint32_t Following = Item.Match, Ends = Item.Resolution;
			Place(Item);
			PlaceEnds(Ends);
			Id = Following;
		}
		if(Contexts.size() != 1) throw FormatLimitExceeded("the format IR has an unpaired element", FailureReason::FormatterDefect);
		// 逐語の末尾データと表示上の終端境界で終えるドキュメントの最後の要素への記録（コード配置は其の他のコードだけ終端契約の改行を補う）
		// エラー領域の末尾の間隙は，空か読み飛ばしたトークンで終わる（原文が改行で終わらない）時だけ其のテキストで終え，後の空白は終端契約に任せる（整形仕様 5.4，7.4）
		if(!Result.Sequence.empty()) {
			const NodeId Root = Syntax.GetRoot();
			const std::span<const NodeId> RootChildren = Syntax.GetChildrenOf(Root);
			const SemanticBoundary *const Terminal =
			Syntax.GetNode(Root).Facts.GetBoundaryBefore(static_cast<uint32_t>(RootChildren.size()));
			if(
				!RootChildren.empty() && Syntax.Is(RootChildren.back(), Role::TrailingDataSection) ||
				Terminal && Terminal->Kind == BoundaryKind::Preserved && (
					Terminal->Src == PreservedSrc::LiteralContent || Terminal->Src == PreservedSrc::ErrorContent &&
					(Terminal->Gap.empty() || AsciiWhitespaceAnd<'\v'>.find(Terminal->Gap.back()) == std::string_view::npos)
				)
			) Result.Sequence.back()->Roles |= IsOpenEndingRole;
		}
		std::vector<ItemAttributes>().swap(Attributes);
		// 最後の出現の終了の順に依る後行順の番号の割当
		const uint32_t Capacity = static_cast<uint32_t>(Records.size());
		std::vector<uint32_t> LastEnd(Capacity, NoItem);
		for(const uint32_t Pos : GroupEnds) LastEnd[Result.At(Pos).Group] = Pos;
		std::vector<uint32_t> GroupOf; // 後行順の番号から生成元の番号
		for(const uint32_t Pos : GroupEnds) if(const uint32_t Group = Result.At(Pos).Group; LastEnd[Group] == Pos) {
			Records[Group].Rank = static_cast<uint32_t>(GroupOf.size());
			GroupOf.push_back(Group);
		}
		const uint32_t GroupCount = static_cast<uint32_t>(GroupOf.size());
		Result.GroupCount = GroupCount;
		// 生成元の番号から後行順の番号の取得
		const auto RankAt = [this](const uint32_t Group) -> uint32_t {
			// 番号の無い参照の返戻
			if(Group == NoGroup) return NoGroup;
			const uint32_t Rank = Group < Records.size() ? Records[Group].Rank : NoGroup;
			if(Rank == NoGroup) throw FormatLimitExceeded("the format IR refers to an unknown group", FailureReason::FormatterDefect);
			// 後行順の番号の返戻
			return Rank;
		};
		// 決定単位の代表の対応（後行順の番号）
		std::vector<uint32_t> Owners(GroupCount);
		for(uint32_t Rank = 0; Rank < GroupCount; ++Rank) Owners[Rank] = Rank;
		const auto ProcOf = [&](const uint32_t Rank) -> uint8_t {
			// 生成形式の操作の返戻
			return Records[GroupOf[Rank]].Form;
		};
		for(const std::pair<uint32_t, uint32_t> &Entry : UnitMembers) Owners[RankAt(Entry.second)] = RankAt(Entry.first);
		// 相互依存するグループの代表順位の照会
		const auto OwnerOf = [&Owners](const uint32_t Rank) -> uint32_t {
			// 決定単位の所有者の探索と経路の短縮
			uint32_t Owner = Rank;
			while(Owners[Owner] != Owner) Owner = Owners[Owner];
			for(uint32_t Member = Rank; Member != Owner;) {
				const uint32_t Next = Owners[Member];
				Owners[Member] = Owner;
				Member = Next;
			}
			// 直接の代表順位の返戻
			return Owner;
		};
		// コンテナーの判断を先に行う為の，括弧外のグループとラッパーの間のコンテナーの決定単位への対応付
		for(const std::pair<uint32_t, uint32_t> &Entry : UnitMembers) {
			const uint32_t Owner = RankAt(Entry.first);
			if(
				ProcOf(Owner) != static_cast<uint8_t>(FormOperation::Continuation) + 1 ||
				Records[Entry.second].Entry < Records[Entry.first].Entry
			) continue;
			const uint32_t TargetOwner = OwnerOf(Owner);
			for(uint32_t Parent = Records[Entry.second].Parent; Parent != NoGroup; Parent = Records[Parent].Parent) {
				const uint32_t ParentOwner = OwnerOf(RankAt(Parent));
				if(ParentOwner == TargetOwner) break;
				Owners[ParentOwner] = TargetOwner;
			}
		}
		// 隣接する条件付断片の受手と供給元（後行順）
		std::vector<std::pair<uint32_t, uint32_t>> ConditionalEdges;
		const auto AddConditionalEdge = [&](const std::pair<uint32_t, uint32_t> &Edge) -> void {
			// 後行順で後の供給元だけの記録
			if(
				const uint32_t Receiver = RankAt(Edge.first), Provider = RankAt(Edge.second);
				ProcOf(Provider) != static_cast<uint8_t>(FormOperation::BraceBody) + 1 && Receiver < Provider
			) ConditionalEdges.emplace_back(Receiver, Provider);
			// 終了
			return;
		};
		// 右から左，左から右の基準順を保つ
		for(size_t Idx = RightDependencies.size(); Idx--;) AddConditionalEdge(RightDependencies[Idx]);
		for(const std::pair<uint32_t, uint32_t> &Edge : LeftDependencies) AddConditionalEdge(Edge);
		std::vector<uint32_t> Providers(GroupCount, NoGroup);
		if(!ConditionalEdges.empty()) {
			// 祖先の断片が子の幅を変える相互依存は，直接の決定単位として束ねる
			std::vector<uint32_t> OuterRank(GroupCount, 0);
			for(uint32_t Rank = 0; Rank < GroupCount; ++Rank) {
				const uint32_t Owner = OwnerOf(Rank);
				OuterRank[Owner] = std::max(OuterRank[Owner], Rank);
			}
			for(const std::pair<uint32_t, uint32_t> &Edge : ConditionalEdges) {
				// 祖先でない後続の断片は，其の確定を待つ参照先として記録する
				if(Records[GroupOf[Edge.second]].Entry > Records[GroupOf[Edge.first]].Entry) {
					uint32_t &Provider = Providers[Edge.first];
					Provider = Provider == NoGroup ? Edge.second : std::max(Provider, Edge.second);
					continue;
				}
				uint32_t Receiver = OwnerOf(Edge.first);
				const uint32_t Provider = OwnerOf(Edge.second);
				// 祖先迄の直接の親子も同じ単位へ含め，途中の単位へ相互依存を残さない
				while(Receiver != OwnerOf(Provider)) {
					const uint32_t Outer = Records[GroupOf[OuterRank[Receiver]]].Parent;
					if(Outer == NoGroup) {
						throw FormatLimitExceeded("the format IR has an unresolved conditional fragment", FailureReason::FormatterDefect);
					}
					const uint32_t Parent = OwnerOf(RankAt(Outer)), Owner = ProcOf(Receiver) && !ProcOf(Parent) ? Receiver : Parent;
					Owners[Owner == Receiver ? Parent : Receiver] = Owner;
					OuterRank[Owner] = std::max(OuterRank[Receiver], OuterRank[Parent]);
					Receiver = Owner;
				}
			}
		}
		// グループの開始の属性への決定単位と参照先の書込
		for(uint32_t Rank = 0; Rank < GroupCount; ++Rank) {
			GroupRecord &Record = Records[GroupOf[Rank]];
			Record.Detail = static_cast<uint32_t>(Result.Details.size());
			FormatItemDetail &Detail = Result.Details.emplace_back();
			Detail.UnitOwner = OwnerOf(Rank);
			Detail.Prefix = RankAt(Record.Prefix);
			Detail.Annotation = RankAt(Record.Annotation);
			Detail.ExpansionDependency = RankAt(Record.ExpansionDependency);
			Detail.Provider = Providers[Rank];
			Detail.IsChainBody = Record.IsChainBody;
			Detail.IsCodeTag = Record.IsCodeTag;
			Detail.IsContinuationContent = Record.IsContinuationContent;
			Detail.IsContinuationList = Record.IsContinuationList;
			Detail.IsContinuationMember = Record.IsContinuationMember;
			Detail.IsContinuationType = Record.IsContinuationType;
		}
		// 生成元の番号から後行順の番号への書換
		for(const uint32_t Pos : GroupRefs) switch(FormatItem &Element = Result.At(Pos); Element.Kind) {
		case FormatItemKind::GroupBegin:
		case FormatItemKind::GroupEnd:
			{
				const GroupRecord &Record = Records[Element.Group];
				Element.Group = Record.Rank;
				Element.Form = Record.Form;
				Element.Detail = Record.Detail;
			}
			break;
		default:
			Element.Group = RankAt(Element.Group);
			break;
		}
		// ドキュメント順の中間表現の返戻
		return std::move(Result);
	}

	/**
	 * 列の位置の要素の参照関数
	 * @param Pos 列の位置
	 * @return 要素
	 */
	const FormatItem &FormatIR::At(const uint32_t Pos) const {
		// 列の位置の参照先の要素の返戻
		return *Sequence[Pos];
	}

	/**
	 * 列の位置の要素の変更関数
	 * @param Pos 列の位置
	 * @return 変更出来る要素
	 */
	FormatItem &FormatIR::At(const uint32_t Pos) {
		// 列の位置の参照先の要素の返戻
		return *Sequence[Pos];
	}

	/**
	 * 列の長さの取得関数
	 * @return 列の位置の数
	 */
	uint32_t FormatIR::GetSize() const {
		// 列の長さの返戻
		return static_cast<uint32_t>(Sequence.size());
	}

	/**
	 * 複製した要素への列の参照の付替関数
	 * 要素数 N と列の長さ M に対し期待 O(N + M)
	 * @param From 複製元の要素
	 * @param Sequence 複製元の列
	 * @param To 複製した要素（複製元と同じ順）
	 * @return 複製した要素を参照する列
	 * @throws std::bad_alloc 列又は作業表のメモリーを確保出来ない場合
	 * @throws std::out_of_range 列が複製元の要素の外を参照する場合
	 */
	static std::vector<FormatItem *> RebindSequence(
		const FormatItemList &From,
		const std::vector<FormatItem *> &Sequence,
		FormatItemList &To
	) {
		// 複製元の要素の位置から番号への表
		std::unordered_map<const FormatItem *, size_t> Index;
		Index.reserve(From.size());
		for(size_t Idx = 0; Idx < From.size(); ++Idx) Index.emplace(&From[Idx], Idx);
		// 同じ番号の複製した要素を参照する列
		std::vector<FormatItem *> Result;
		Result.reserve(Sequence.size());
		for(const FormatItem *const Item : Sequence) Result.push_back(&To[Index.at(Item)]);
		// 複製した要素を参照する列の返戻
		return Result;
	}

	/**
	 * 要素のテキストの文字参照への変換関数
	 * 親がマークアップとして読む所有領域の全ての要素を，親が同じ字に読む綴りで書く（整形仕様 5.6）
	 * 要素数 E，テキストの長さ N と綴りの数 S に対し O(E + NS)
	 * @param References 入力の字へ換えた文字参照の対応
	 * @throws FormatLimitExceeded 変換したテキストが番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキストのメモリーを確保出来ない場合
	 * @throws std::length_error テキストが長さの上限を超える場合
	 */
	void FormatIR::Encode(const MarkupReferences &References) {
		std::string Encoded;
		Encoded.reserve(Texts.size());
		// 変換でテキストが短く為り得る為，空のテキストの位置も変換後のテキストの中へ移す
		for(FormatItem &Item : Items) {
			const std::string Text = References.Encode(GetTextOf(Item));
			if(Text.size() > std::numeric_limits<uint32_t>::max() - Encoded.size()) {
				throw FormatLimitExceeded("the intermediate representation exceeds its index range", FailureReason::FormatterDefect);
			}
			Item.Text = {static_cast<uint32_t>(Encoded.size()), static_cast<uint32_t>(Text.size())};
			Encoded.append(Text);
		}
		Texts = std::move(Encoded);
		// 終了
		return;
	}

	/**
	 * コピー代入演算子（列の参照を複製した要素へ付け替える）
	 * 要素数 N と列の長さ M に対し期待 O(N + M)
	 * @param Other 複製元
	 * @return 自身
	 * @throws std::bad_alloc 要素・列又は作業表のメモリーを確保出来ない場合
	 */
	FormatIR &FormatIR::operator=(const FormatIR &Other) {
		// 自身への代入でなければ複製への置換
		if(this != &Other) *this = FormatIR(Other);
		// 自身の返戻
		return *this;
	}

	/**
	 * コピーコンストラクター（列の参照を複製した要素へ付け替える）
	 * 要素数 N と列の長さ M に対し期待 O(N + M)
	 * @param Other 複製元
	 * @throws std::bad_alloc 要素・列又は作業表のメモリーを確保出来ない場合
	 */
	FormatIR::FormatIR(const FormatIR &Other) : Items(Other.Items),
	Details(Other.Details),
	Texts(Other.Texts),
	Regions(Other.Regions),
	GroupCount(Other.GroupCount) {
		// 複製した要素を参照する列
		Sequence = RebindSequence(Other.Items, Other.Sequence, Items);
		// 終了
		return;
	}

	/**
	 * 要素のテキストの取得関数
	 * @param Item 要素
	 * @return 共有するテキストの範囲
	 * @throws std::out_of_range 共有範囲がテキストに無い場合
	 */
	std::string_view FormatIR::GetTextOf(const FormatItem &Item) const {
		// テキストの範囲の返戻
		return std::string_view(Texts).substr(Item.Text.Begin, Item.Text.Size);
	}

	/**
	 * 要素の属性の取得関数
	 * @param Item 要素
	 * @return 要素の属性（無なら既定値）
	 */
	const FormatItemDetail &FormatIR::GetDetailOf(const FormatItem &Item) const {
		// 要素の属性の取得
		static constexpr FormatItemDetail None;
		// 属性を持たない要素の既定値と，持つ要素の属性の返戻
		return Item.Detail == NoDetail ? None : Details[Item.Detail];
	}

	/**
	 * 解決済の列の位置の要素の参照関数
	 * @param Pos 列の位置
	 * @return 要素
	 */
	const FormatItem &BrokenIR::At(const uint32_t Pos) const {
		// 列の位置の参照先の要素の返戻
		return *Sequence[Pos];
	}

	/**
	 * 解決済の列の長さの取得関数
	 * @return 列の位置の数
	 */
	uint32_t BrokenIR::GetSize() const {
		// 列の長さの返戻
		return static_cast<uint32_t>(Sequence.size());
	}

	/**
	 * 解決済の中間表現のコピー代入演算子（列の参照を複製した要素へ付け替える）
	 * 要素数 N と列の長さ M に対し期待 O(N + M)
	 * @param Other 複製元
	 * @return 自身
	 * @throws std::bad_alloc 要素・列又は作業表のメモリーを確保出来ない場合
	 */
	BrokenIR &BrokenIR::operator=(const BrokenIR &Other) {
		// 自身への代入でなければ複製への置換
		if(this != &Other) *this = BrokenIR(Other);
		// 自身の返戻
		return *this;
	}

	/**
	 * 解決済の中間表現のコピーコンストラクター（列の参照を複製した要素へ付け替える）
	 * 要素数 N と列の長さ M に対し期待 O(N + M)
	 * @param Other 複製元
	 * @throws std::bad_alloc 要素・列又は作業表のメモリーを確保出来ない場合
	 */
	BrokenIR::BrokenIR(const BrokenIR &Other) : Items(Other.Items),
	Details(Other.Details),
	Texts(Other.Texts),
	Order(Other.Order),
	OrderResolution(Other.OrderResolution),
	IsMultilineDecl(Other.IsMultilineDecl),
	DeclRows(Other.DeclRows),
	Regions(Other.Regions) {
		// 複製した要素を参照する列
		Sequence = RebindSequence(Other.Items, Other.Sequence, Items);
		// 終了
		return;
	}

	/**
	 * 解決済の要素のテキストの取得関数
	 * @param Item 要素
	 * @return 共有するテキストの範囲
	 * @throws std::out_of_range 共有範囲がテキストに無い場合
	 */
	std::string_view BrokenIR::GetTextOf(const FormatItem &Item) const {
		// テキストの範囲の返戻
		return std::string_view(Texts).substr(Item.Text.Begin, Item.Text.Size);
	}

	/**
	 * 解決済の要素の属性の取得関数
	 * @param Item 要素
	 * @return 要素の属性（無なら既定値）
	 */
	const FormatItemDetail &BrokenIR::GetDetailOf(const FormatItem &Item) const {
		// 要素の属性の取得
		static constexpr FormatItemDetail None;
		// 属性を持たない要素の既定値と，持つ要素の属性の返戻
		return Item.Detail == NoDetail ? None : Details[Item.Detail];
	}

	/**
	 * 複数行の宣言かの判定関数
	 * @param Node 宣言のノード
	 * @return 解決済の出力で複数行に為ったなら `true`
	 */
	bool BrokenIR::IsMultiline(const NodeId Node) const {
		// ノード番号で引いた記録の返戻
		return Node < IsMultilineDecl.size() && IsMultilineDecl[Node];
	}
} // namespace Core
