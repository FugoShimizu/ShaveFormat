#include "Util/ParsedTree.hpp"
#include "Core/CommentRepository.hpp"
#include "Profile/GrammarProfile.hpp"
#include "Util/CharClass.hpp"
#include "Util/TextEdit.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <memory_resource>
#include <numeric>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

/**
 * 直接子の範囲の記録の生成関数
 * O(1)
 * @param Parent 直接親の記録番号
 * @param Begin 子列の開始
 * @param Count 直接の子の数
 * @param Slot 此のノードの子列内の格納先
 */
ParsedTree::NodeRelation::NodeRelation(
	const uint32_t Parent,
	const uint32_t Begin,
	const uint32_t Count,
	const uint32_t Slot
) noexcept : Parent(Parent),
Begin(Begin),
Count(Count),
Slot(Slot),
HasFieldsReady(false),
HasInnerFields(false),
HasNameWork(false) {} // 範囲とフラグの初期化

/**
 * 空の親子の記録の生成関数
 * O(1)
 */
ParsedTree::NodeRelation::NodeRelation() noexcept : HasFieldsReady(false), HasInnerFields(false), HasNameWork(false) {} // フラグの初期化

/**
 * 収集済の記録番号からノードの事実を読む関数
 * O(1)
 * @param Relation 同じ世代で取得した親子表の記録番号
 * @return 木を差し替える迄有効なノードの事実
 * @throws std::out_of_range 記録番号が範囲外の場合
 */
const ParsedChild &ParsedTree::GetNodeAt(const size_t Relation) const {
	// 根だけは直接親の子列に属さない
	return Relation ? Syntax.Relations->Children[Syntax.Relations->Parents.Records.at(Relation).Slot] : Syntax.Relations->Root;
}

/**
 * 位置の字を含む最も内側のノードの事実を読む関数
 * 前順の記録は始まりの昇順に並ぶ為，位置迄に始まる最後のノードを二分探索し，位置を含む祖先迄上る
 * ノード数 N，位置の前で終わる祖先の数 A（トークンの字では０），初回の親子表の準備費用 R に対し O(log(N + 1) + A + R)
 * @param Pos 木の本文の位置
 * @return 木を差し替える迄有効なノードの事実（根の外の位置は根）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
const ParsedChild &ParsedTree::GetInnermostAt(const uint32_t Pos) const {
	RecordNodeRelations();
	const std::vector<NodeRelation> &Records = Syntax.Relations->Parents.Records;
	const std::vector<NodeRelation>::const_iterator Next = std::partition_point(
		Records.begin() + 1,
		Records.end(),
		[this, Pos](const NodeRelation &Record) -> bool {
			// 位置迄に始まるノードかの返戻
			return Syntax.Relations->Children[Record.Slot].GetStart() <= Pos;
		}
	);
	size_t Relation = static_cast<size_t>(Next - Records.begin()) - 1;
	while(Relation && GetNodeAt(Relation).End <= Pos) Relation = Records[Relation].Parent;
	// 位置を含む最も内側のノードの返戻
	return GetNodeAt(Relation);
}

/**
 * 子列の収集を終えた現在の世代かの判定関数
 * @return 収集を完了し，未反映の編集が無い場合は真
 */
bool ParsedTree::HasRecordedRelations() const noexcept {
	return Syntax.HasParents && !Syntax.IsDirty;
} // 現在の世代の収集状態の返戻

/**
 * 収集済の世代のノードの取得関数
 * 収集中は訪問済のノード自身だけを返し，未記録の子列を読まない
 * 平均 O(1)，最悪 O(N)（識別子の衝突数 N）
 * @param Node 同じ木のノード
 * @return 木の差替迄有効な記録，又は未収集・空・別の木なら `nullptr`
 */
const ParsedChild *ParsedTree::FindRecordedNode(const TSNode Node) const {
	// 表の無い世代又は別の木の場合の返戻
	if(!Syntax.Relations || !Node.id || Node.tree != Syntax.CachedRoot.tree) return nullptr;
	const NodeRelation *const Relation = Syntax.Relations->Parents.Find(Node.id);
	// 未記録のノードの空の返戻
	if(!Relation) return nullptr;
	// 根又は親の子列に１度記録した事実の返戻
	return Relation->Parent == std::numeric_limits<uint32_t>::max() ?
	&Syntax.Relations->Root :
	&Syntax.Relations->Children[Relation->Slot];
}

/**
 * ノードの記号の取得関数
 * マクロのトークン列の中のドキュメントコメントは，親子表の収集の後，コメントと別の記号で表す
 * 期待値 O(1)
 * @param Node 対象のノード
 * @return パーサーの記号，又はトークン列の中のドキュメントコメントの記号
 */
TSSymbol ParsedTree::GetSymbol(const TSNode Node) const {
	// 収集済のドキュメントコメントのトークンの記号の返戻
	if(Syntax.Relations && !Syntax.Relations->DocTokens.empty() && Syntax.Relations->DocTokens.contains(Node.id)) {
		return GetProfile().GetDocTokenSymbol();
	}
	// パーサーから直接読んだ記号の返戻
	return ts_node_symbol(Node);
}

/**
 * パーサーの名前付フラグの取得関数
 * O(1)
 * @param Node 対象のノード
 * @return パーサーから直接読んだ名前付フラグ
 */
bool ParsedTree::IsNamed(const TSNode Node) const {
	// 識別子の再探索を挟まない値の返戻
	return ts_node_is_named(Node);
}

/**
 * 必須トークンの欠落の判定関数（整形仕様 5.3，5.4）
 * パーサーが欠落のマーカーを付けずに補った幅０の名前の葉も，原文に無いトークンとして欠落と同じく扱う
 * O(1)
 * @param Node 対象のノード
 * @return パーサーの欠落フラグを持つか，幅０の名前の葉なら `true`
 */
bool ParsedTree::IsMissing(const TSNode Node) const {
	// 欠落フラグ又は原文に無い名前の葉かの返戻
	return ts_node_is_missing(Node) ||
	Grammar && ts_node_is_named(Node) && !ts_node_child_count(Node) && ts_node_start_byte(Node) == ts_node_end_byte(Node) &&
	Is(Node, Core::Role::IdentifierLeafLike);
}

/**
 * 読めない入力として扱う葉の有無の取得関数
 * 幅０の名前の葉と，演算子の被演算子のフィールドを占める記号のトークンを含む
 * O(1)
 * @return 親子表の記録で見付けたなら `true`（未記録なら `false`）
 */
bool ParsedTree::HasUnreadLeaves() const {
	// 記録済の有無の返戻
	return Syntax.Relations && Syntax.Relations->HasUnreadLeaves;
}

/**
 * 演算子の被演算子のフィールド又は文の位置を占める記号のトークンかの判定関数（整形仕様 2.1，5.4）
 * 演算子のフィールドの兄弟を持つ親の被演算子のフィールド，又は文の並びの直下に演算の記号のトークンが在る形は，パーサーの読みを確かめれない為，読めない入力として扱う
 * 期待値 O(1)
 * @param Node 対象のノード
 * @return 親子表の記録で見付けた読めない記号のトークンなら `true`（未記録なら `false`）
 */
bool ParsedTree::IsUnreadOperand(const TSNode Node) const {
	// 記号のトークン（文法が同じ綴りの葉を包む別名を含む）の始まりで記録済の集合を照会した結果の返戻（同じ葉の識別子は照会の経路で変わり得る為，原文の位置で引く）
	return Syntax.Relations && Syntax.Relations->HasUnreadLeaves && !ts_node_is_null(Node) && !ts_node_is_named(Node) &&
	ts_node_child_count(Node) < 2 && Syntax.Relations->UnreadOperands.contains(ts_node_start_byte(Node));
}

/**
 * 方言のエラーを含む保護単位かの判定関数
 * 記録済のノードの照会の費用 Q に対し O(Q)
 * @param Node 対象のノード
 * @return 全体を原文の儘保持する宣言又は規則なら `true`
 */
bool ParsedTree::IsProtectedError(const TSNode Node) const {
	// 方言の制約が無い文法の返戻
	if(!Grammar || GetReading().RejectedSyntax.empty()) return false;
	const ParsedChild *const Record = FindRecordedNode(Node);
	// 同じ世代の共通走査で確定した保護単位の返戻
	return Record && Record->IsProtectedError;
}

/**
 * パーサーのエラーノードフラグの取得関数
 * O(1)
 * @param Node 対象のノード
 * @return パーサーから直接読んだエラーノードフラグ
 */
bool ParsedTree::IsError(const TSNode Node) const {
	// 識別子の再探索を挟まない値の返戻
	return ts_node_is_error(Node);
}

/**
 * コメントと読んだコードかの判定関数
 * 素の CSS がコメントと認めない斜線と，読めない規則・宣言を置き換えたコメントは，処理系がコードと読む（整形仕様 5.3，5.4）
 * デコードデータの数 R に対し O(log R)
 * @param Record 保護する位置で始まるノードの記録
 * @return 処理系がコードと読むコメントのノードなら `true`
 * @throws std::out_of_range 照会する識別子が文法の表の範囲外の場合
 */
bool ParsedTree::IsMisreadCode(const ParsedChild &Record) const {
	// コメントでないノードの返戻
	if(!Is(Record.Node, Core::Role::Comment)) return false;
	const ReadingRules &Reading = GetReading();
	// 斜線をコメントと読み違える文法か，置き換えた範囲の復元データを持つ事の返戻
	return Reading.CanMisreadCssLineComments ||
	Reading.CanMisreadCustomProperties && GetRestorationAt(Record.GetStart(), Record.End, true);
}

/**
 * 入力の読取規則の取得関数
 * O(1)
 * @return 解析に用いる文法の読取規則
 */
const ReadingRules &ParsedTree::GetReading() const {
	// 読取規則の返戻
	return Grammar->GetReading();
}

/**
 * 方言の受理判定を含む部分木のエラーフラグの取得関数
 * 記録済のノードの照会の費用 Q に対し O(Q)
 * @param Node 対象のノード
 * @return 記録済の方言のエラー・幅０の名前の葉，又はパーサーのエラーフラグ
 */
bool ParsedTree::HasError(const TSNode Node) const {
	// 共通走査で記録した方言のエラーと幅０の名前の葉も同じ木の判定へ含める
	if(Grammar && (!GetReading().RejectedSyntax.empty() || HasUnreadLeaves())) {
		// 同じ世代で方言のエラーを含めて確定したフラグの返戻
		if(const ParsedChild *const Record = FindRecordedNode(Node)) return Record->HasError;
	}
	// 未記録の木のパーサーのフラグの返戻
	return ts_node_has_error(Node);
}

/**
 * パーサーの直接子数の取得関数
 * O(1)
 * @param Node 親ノード
 * @return 直接の子の数
 */
uint32_t ParsedTree::GetChildCount(const TSNode Node) const {
	// 識別子の再探索を挟まない値の返戻
	return ts_node_child_count(Node);
}

/**
 * パーサーの直接子の取得関数
 * パーサーの子の探索費用 Q に対し O(Q)
 * @param Node 親ノード
 * @param Index 直接子の位置
 * @return 指定位置の子，範囲外なら空のノード
 */
TSNode ParsedTree::GetChild(const TSNode Node, const uint32_t Index) const {
	// 識別子の再探索を挟まない値の返戻
	return ts_node_child(Node, Index);
}

/**
 * パーサーの次の直接兄弟の取得関数
 * パーサーの兄弟の探索費用 Q に対し O(Q)
 * @param Node 対象の子
 * @return 次の兄弟，最後の子又は根なら空のノード
 */
TSNode ParsedTree::GetNextSibling(const TSNode Node) const {
	// 識別子の再探索を挟まない値の返戻
	return ts_node_next_sibling(Node);
}

/**
 * ノードの開始バイト取得関数
 * O(1)
 * @param Node 対象ノード
 * @return 開始バイト位置
 */
uint32_t ParsedTree::GetStart(const TSNode Node) const {
	// 空ノードへの `ts_node_start_byte` はパーサーの保証外の為，`End` と対称に０を返す
	// 開始位置の返戻
	return ts_node_is_null(Node) ? 0 : ts_node_start_byte(Node);
}

/**
 * ノードの終了バイト取得関数
 * 空のノード（無いフィールドの子）は `ts_node_end_byte` が中身を辿って落ちる為，開始と同じ位置（空の範囲）を返す
 * 後のコメントを外側の並びの子としたエラーは，親子表の収集の後，最後のコードの終わりを返す
 * 地の文の末尾の空白長 L に対し平均 O(L + 1)
 * @param Node 対象ノード
 * @return 終了バイト位置（排他的）
 * @throws std::out_of_range 文法の記号が役割の表の範囲外の場合
 */
uint32_t ParsedTree::GetEnd(const TSNode Node) const {
	if(Syntax.Relations && !Syntax.Relations->ErrorEnds.empty()) {
		const std::unordered_map<const void *, uint32_t> &Ends = Syntax.Relations->ErrorEnds;
		const std::unordered_map<const void *, uint32_t>::const_iterator Found = Ends.find(Node.id);
		// 最後のコードで終えたエラーの終了位置の返戻
		if(Found != Ends.end()) return Found->second;
	}
	// 空のノードの終了位置の返戻
	if(ts_node_is_null(Node)) return 0;
	// 地の文を持つ文法と其の他の文法の，本文の終了位置の返戻
	return Grammar && GetReading().HasOuterText ? GetOuterTextEnd(Node) : ts_node_end_byte(Node);
}

/**
 * 地の文を持つ文法のノードの終了バイト取得関数（整形仕様 5.6）
 * 地の文の最後のトークンと次の開始タグ又は入力の終わりとの間の空白も出力本文に含める
 * 地の文の末尾の空白長 L に対し O(L + 1)
 * @param Node 空でない対象ノード
 * @return 終了バイト位置（排他的）
 * @throws std::out_of_range 文法の記号が役割の表の範囲外の場合
 */
uint32_t ParsedTree::GetOuterTextEnd(const TSNode Node) const {
	uint32_t End = ts_node_end_byte(Node);
	if(Is(Node, Core::Role::InlineText)) {
		const uint32_t Count = ts_node_child_count(Node);
		if(Is(Count ? ts_node_child(Node, Count - 1) : Node, Core::Role::LiteralText)) {
			while(End < size() && std::string_view(" \t\r\n\f\v").find((*this)[End]) != std::string_view::npos) ++End;
		}
	}
	// 本文の終了位置の返戻
	return End;
}

/**
 * パーサーのノードの記号が文法の定義で役割を持つかの判定関数（整形仕様 5.3，ノード名の照合を文法の定義へ集める）
 * O(1)
 * @param Node パーサーのノード
 * @param Wanted 役割
 * @return 文法の定義でノードの記号が役割を持てば `true`（言語の指定が無ければ `false`）
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 */
bool ParsedTree::Is(const TSNode Node, const Core::Role Wanted) const {
	// 文法の定義の役割の返戻
	return Grammar && !ts_node_is_null(Node) && Grammar->GetKindOf(GetSymbol(Node)).Roles.test(static_cast<size_t>(Wanted));
}

/**
 * 構文木と其の控えの差替関数
 * 旧木と其の控えの要素数 N に対し O(N)
 * @param NewTree 所有権を引き取る構文木（解析失敗時は `nullptr`）
 */
void ParsedTree::ReplaceTree(TSTree *const NewTree) const {
	// 派生情報を同じ世代へ揃える構文木所有権の先行移動
	Syntax.Tree.reset(NewTree);
	// 本文同期状態の確定と旧根キャッシュの無効化
	Syntax.IsDirty = false;
	Syntax.HasCachedRoot = false;
	// 木の世代毎のコメントの位置表の破棄
	Syntax.Lexemes.reset();
	Syntax.CommentSpans.clear();
	Syntax.HasCommentNodes = false;
	Syntax.HasCommentSpans = false;
	Syntax.Relations.reset();
	Syntax.HasParents = false;
	Syntax.HasNameBindings = false;
	Syntax.HasMacroStates = false;
	NameData.reset();
	ReboundDecls.clear();
	TemplateDecls.clear();
	TemplateKinds.reset();
	HasUnrepairedInputError.reset();
	// 終了
	return;
}

/**
 * 構文木の領域を作業領域の纏めた解放へ任せる関数
 * 最外の作業領域の区間で解析した構文木の全てのノードは区間の終わりに纏めて解放される為，ノード毎の解放の走査をしない
 * 呼出の後は構文木を照会せず，作業領域の区間より先に破棄する
 * O(1)
 */
void ParsedTree::LeaveTreeToWorkspace() {
	// 作業領域が解放する構文木の所有の放棄
	static_cast<void>(Syntax.Tree.release());
	Syntax.HasCachedRoot = false;
	// 終了
	return;
}

/**
 * 構文木の再解析関数
 * パーサーの実作業量 Q に対し O(Q)
 * @throws std::length_error 原文がパーサーの位置の範囲を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
void ParsedTree::Reparse() const {
	// パーサーを持たない場合の返戻
	if(!Syntax.Parser) return;
	// 本文の編集位置を反映した旧木の未変更の部分を共有する解析
	if(size() > std::numeric_limits<uint32_t>::max()) throw std::length_error("source exceeds the parser's position range");
	Syntax.IsParseExpired = false;
	TSTree *const NewTree = Syntax.Parser->Parse(
		std::string_view(data(), HaltedData == std::string::npos ? size() : HaltedData),
		Syntax.Tree.get(),
		Syntax.IsParseExpired
	);
	// 期限超過の確定後に木を差し替える
	if(!NewTree && Syntax.IsParseExpired) {
		throw FormatLimitExceeded("parsing exceeds the time limit", FailureReason::ParseTimeExceeded);
	}
	ReplaceTree(NewTree);
	// 終了
	return;
}

/**
 * ルートノード取得関数
 * 既存木 O(1)，未反映編集は解析費用 P と破棄する控えの要素数 N に対し O(P + N)
 * @return ルートノード
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::length_error 構築する文字列又は作業表の要素数上限を超える場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
TSNode ParsedTree::GetRoot() const {
	// 未反映編集が有る場合の再解析
	if(Syntax.IsDirty) Reparse();
	if(!Syntax.HasCachedRoot) {
		// 現在木の根ノード
		Syntax.CachedRoot = ts_tree_root_node(Syntax.Tree.get());
		// 根キャッシュの有効化
		Syntax.HasCachedRoot = true;
	}
	// キャッシュ済の根ノードの返戻（`Reparse` 時に無効化）
	return Syntax.CachedRoot;
}

/**
 * ノード範囲のビュー取得関数
 * O(1)
 * @param Node 対象ノード
 * @return ノード範囲への複写無のビュー
 */
std::string_view ParsedTree::GetView(const TSNode Node) const {
	// ノードの原文範囲
	const uint32_t Begin = GetStart(Node), End = GetEnd(Node);
	// 範囲が有効ならビュー，空なら空ビューの返戻
	return Begin < End ? std::string_view(data() + Begin, End - Begin) : std::string_view();
}

/**
 * ノード範囲のバイト長取得関数
 * O(1)
 * @param Node 対象ノード
 * @return 終了バイトと開始バイトの差
 */
uint32_t ParsedTree::GetLen(const TSNode Node) const {
	// ノード範囲の長さの返戻
	return GetEnd(Node) - GetStart(Node);
}

/**
 * セレクターの接頭記号（`.`, `#`, `:`, `::`）と名前の間のコメントかの判定関数
 * 接頭記号の直後には名前だけが続く為，コメントを空白と読む文法でも，此の間を子孫結合子と読まない（整形仕様 5.3.3）
 * O(1)
 * @param HeadPrev コメントの前の，コメントを飛ばした直前の兄弟（無ければ空のノード）
 * @param Parent コメントの親のノード
 * @return 接頭記号の後のコメントなら `true`
 * @throws std::out_of_range 照会する識別子が表に無い場合
 */
bool ParsedTree::IsAfterSelectorMark(const TSNode HeadPrev, const TSNode Parent) const {
	// 接頭記号を直接持つセレクターの中で，直前の兄弟が記号のトークンかの返戻
	return !ts_node_is_null(HeadPrev) && !ts_node_is_named(HeadPrev) &&
	(Is(Parent, Core::Role::ClassSelector) || Is(Parent, Core::Role::IdSelector) || Is(Parent, Core::Role::AttachedSelector));
}

/**
 * CSS の引用符の無い `url(...)` の引数の並びかの判定関数（関数名の大小は CSS 仕様上不問，整形仕様 5.6）
 * ミックスインの適用の実引数は，利用者の定義した名前に続く通常の実引数で，値の関数の本文ではない
 * サーバー側のタグの中の引用符で途切れる文字列は，別の処理系が読む前の断片で，実引数の文字列ではない
 * ノード数 N，URL 関数名の長さ L，開括弧の後の空白と最初の文字列の長さの和 W とタグの種類の数 T に対し木の世代毎に初回 O(N + L + TW)，以後平均 O(L + TW)
 * @param Node 判定対象のノード
 * @return 完結した文字列で始まらない `url` 呼出の引数の並びなら `true`
 * @throws std::bad_alloc 直接親の表を確保出来ない場合
 * @throws std::length_error 直接親の表の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
bool ParsedTree::IsCssUrlArgs(const TSNode Node) const {
	// 別の名前・メンバー呼出を除く `url` の前置区切
	static constexpr std::string_view NameDelimiters = ":(,;{} \t\n";
	const std::string_view Head = GetReading().UrlFunctionHead, UrlName = Head.empty() ? Head : Head.substr(0, Head.size() - 1);
	// 関数名は構文木でなく開括弧直前のテキストで見る（SCSS のマップ記法では関数名ノードが `ERROR` へ崩れ木からは辿れない）
	const uint32_t Start = ts_node_start_byte(Node);
	// 引数の並びでない場合と，開括弧の前に関数名の長さが取れない場合の返戻
	if(UrlName.empty() || !Is(Node, Core::Role::CallArgs) || Start < UrlName.size() || Start > size()) return false;
	// １文字でも異なる関数名の場合の返戻（CSS の関数名は大小不問の為，ASCII の大小差分を落として照合する）
	for(size_t Idx = 0; Idx < UrlName.size(); ++Idx) {
		// `url` の名前と異なる事の返戻
		if((static_cast<unsigned char>(at(Start + Idx - UrlName.size())) | 0X20) != UrlName[Idx]) return false; // ASCII の大文字を小文字へ対応付けるビット
	}
	// 関数名直前の字
	const unsigned char Preceding = Start > UrlName.size() ? at(Start - UrlName.size() - 1) : '\0';
	// 関数名の直前が区切又はファイル先頭でない場合の返戻
	if(Preceding && NameDelimiters.find(Preceding) == std::string_view::npos) return false;
	// 親子表の収集中は，訪問済の実引数と親の記録を読む
	if(!FindRecordedNode(Node)) RecordNodeRelations();
	const NodeRelation *const Relation = Syntax.Relations->Parents.Find(Node.id);
	// ミックスインの適用の実引数の返戻
	if(
		Relation && Relation->Parent != std::numeric_limits<uint32_t>::max() &&
		Is(GetNodeAt(Relation->Parent).Node, Core::Role::IncludeStmtNode)
	) return false;
	// 開括弧の後の本文の始まり
	const size_t Content = find_first_not_of(AsciiWhitespace, Start + 1);
	// 引用符で始まらない実引数の返戻
	if(Content == npos || at(Content) != '"' && at(Content) != '\'') return true;
	size_t End = Content + 1; // 最初の文字列の閉じの位置
	while(End < size() && at(End) != at(Content)) End += static_cast<size_t>(at(End) == '\\') + 1;
	const std::string_view Literal = std::string_view(*this).substr(Content, End - Content);
	// 最初の文字列がサーバー側のタグの途中で終わるか（完結した文字列の実引数は通常の関数の呼出）の返戻
	return std::ranges::any_of(
		GetReading().ServerTags,
		[Literal](const std::pair<std::string_view, std::string_view> &Tag) -> bool {
			const size_t Open = Literal.rfind(Tag.first);
			// 最後の開きの後に閉じの無い事の返戻
			return Open != npos && Literal.find(Tag.second, Open + Tag.first.size()) == npos;
		}
	);
}

/**
 * 関数の名前の頭のベンダー接頭辞の長さの取得関数（Dart Sass の `unvendor`）
 * 区切の字と其の字でない字で始まる名前の，３字目以降の最初の区切の字迄を接頭辞とする
 * 名前の長さ L に対し O(L)
 * @param Name 関数の名前
 * @return 接頭辞の終わりの区切の字迄の長さ（接頭辞を持たなければ０）
 */
size_t ParsedTree::GetVendorPrefixSize(const std::string_view Name) const {
	const char Mark = GetRules().VendorPrefixMark;
	// 接頭辞を読まない文法と，区切の字と其の字でない字で始まらない名前の返戻
	if(!Mark || Name.size() < 2 || Name[0] != Mark || Name[1] == Mark) return 0;
	const size_t End = Name.find(Mark, 2);
	// 接頭辞を終える区切の字迄の長さの返戻（其の字が無ければ接頭辞を持たない）
	return End == std::string_view::npos ? 0 : End + 1;
}

/**
 * 計算に安全な値かの判定関数（Sass の言語仕様の calculation-safe と Dart Sass の `IsCalculationSafeVisitor`）
 * 文法が計算に安全と定める形だけを安全とし，其の他の値は安全でないとする
 * 値の部分木の内，呼出・補間の外のノードの数 N と語の長さ L に対し O(N + L)
 * @param Node 判定する値
 * @return 計算に安全な値なら `true`
 * @throws std::bad_alloc 作業列を確保出来ない場合
 * @throws std::length_error 作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
bool ParsedTree::IsCalculationSafe(const TSNode Node) const {
	const Core::SyntaxRules &Rules = GetRules();
	// 引用符の無い値の綴りが計算に安全かの判定
	const auto IsSafeText = [&Rules](const std::string_view Text) -> bool {
		// 原文の決まった位置の字だけで安全でないと分かる場合の返戻
		if(
			std::ranges::any_of(
				Rules.CalculationUnsafeTextMarks,
				[Text](const std::pair<uint8_t, char> &Mark) -> bool {
					// 安全でない字の位置に其の字が在るかの返戻
					return Mark.first < Text.size() && Text[Mark.first] == Mark.second;
				}
			)
		) return false;
		// エスケープをデコードした名前（Dart Sass の `asPlainIdentifier`）
		std::string Plain;
		for(size_t Pos = 0; Pos < Text.size(); ++Pos) {
			if(!Rules.IdentifierEscapeChar || Text[Pos] != Rules.IdentifierEscapeChar || Pos + 1 == Text.size()) {
				Plain.push_back(Text[Pos]);
				continue;
			}
			// エスケープの後の１〜６桁の１６進数の長さ
			size_t Digits = 0;
			while(Digits < 6 && Pos + 1 + Digits < Text.size() && std::isxdigit(static_cast<unsigned char>(Text[Pos + 1 + Digits]))) {
				++Digits;
			}
			// １６進数でない字は其の字其の物
			if(!Digits) {
				Plain.push_back(Text[++Pos]);
				continue;
			}
			TextEdit::EncodeUtf8(static_cast<char32_t>(std::stoul(std::string(Text.substr(Pos + 1, Digits)), nullptr, 16)), Plain);
			Pos += Digits;
			// コードポイントを終える１つの空白
			if(Pos + 1 < Text.size() && AsciiWhitespace.find(Text[Pos + 1]) != std::string_view::npos) ++Pos;
		}
		std::string Lower(Plain);
		ToLowerAscii(Lower);
		// 真偽値・空の値・名前付の色でないかの返戻
		return !Rules.CalculationUnsafeWords.contains(Plain) && !Rules.ColorNames.contains(Lower);
	};
	// 関数の呼出の判定
	const auto IsSafeCall = [this, &Rules, &IsSafeText](const TSNode Call) -> bool {
		const std::span<const ParsedChild> Children = GetChildrenOf(Call);
		const std::span<const ParsedChild>::iterator Args = std::ranges::find_if(
			Children,
			[this](const ParsedChild &Child) -> bool {
				// 実引数の並びかの返戻
				return Is(Child.Node, Core::Role::CallArgs);
			}
		);
		// 引用符の無い URL を実引数に持つかの判定（本文の中の空白，置けない字を持つ実引数は式として読む）
		const auto HasUnquotedUrl = [this, &Rules, Args] -> bool {
			const std::span<const ParsedChild> Parts = GetChildrenOf(Args->Node);
			for(size_t Idx = 1; Idx + 1 < Parts.size(); ++Idx) {
				// 本文の中の値の間に空白を持つ実引数の返戻（前後の端の空白を除く）
				if(Idx > 1 && GetStart(Parts[Idx].Node) != GetEnd(Parts[Idx - 1].Node)) return false;
				if(Is(Parts[Idx].Node, Core::Role::Interpolation)) continue;
				const std::string_view Text = GetView(Parts[Idx].Node);
				// 置けない字又は空白を持つ実引数の返戻
				if(
					Text.find_first_of(Rules.UnquotedUrlExcludedChars) != std::string_view::npos ||
					Text.find_first_of(AsciiWhitespace) != std::string_view::npos
				) return false;
			}
			// 引用符の無い URL の返戻
			return true;
		};
		// 小文字の関数の名前と其のベンダー接頭辞の長さ（Dart Sass の `trySpecialFunction` は接頭辞を除いた名前で `url(` を読み，接頭辞を除いた綴りを値とする）
		std::string Name(Children.empty() ? std::string_view() : GetView(Children.front().Node));
		ToLowerAscii(Name);
		const size_t Prefix = GetVendorPrefixSize(Name);
		const std::string_view Head = GetReading().UrlFunctionHead;
		// URL の関数の呼出か
		const bool IsUrlCall = Args != Children.end() && (
			IsCssUrlArgs(Args->Node) || Prefix && !Head.empty() && std::string_view(Name).substr(Prefix) == Head.substr(0, Head.size() - 1)
		);
		// 引用符の無い URL を実引数に持つ物は引用符の無い文字列として綴りを照らし，其の他の関数の呼出は安全とする返戻
		return !IsUrlCall || !HasUnquotedUrl() || IsSafeText(GetView(Call).substr(Prefix));
	};
	// 全ての部分の，未判定のノードの列に依る確認
	std::vector<TSNode> Pending{Node};
	while(!Pending.empty()) {
		const TSNode Current = Pending.back();
		Pending.pop_back();
		// 数値・変数・補間は安全である
		if(Is(Current, Core::Role::CalculationSafeVal)) continue;
		const bool IsCall = Is(Current, Core::Role::CallExpr);
		if(IsCall || Is(Current, Core::Role::CalculationSafeText)) {
			// 安全でない呼出と引用符の無い値の返戻
			if(!(IsCall ? IsSafeCall(Current) : IsSafeText(GetView(Current)))) return false;
			continue;
		}
		const bool IsGroup = Is(Current, Core::Role::CalculationSafeGroup);
		// 括弧と二項演算の外の，安全でない値の返戻
		if(!IsGroup && !Is(Current, Core::Role::BinaryOperation)) return false;
		std::span<const ParsedChild> Parts = GetChildrenOf(Current);
		if(IsGroup) Parts = Parts.size() > 2 ? Parts.subspan(1, Parts.size() - 2) : std::span<const ParsedChild>();
		const size_t Count = Pending.size();
		for(const ParsedChild &Part : Parts) {
			if(Is(Part.Node, Core::Role::Comment)) continue;
			if(Part.IsNamed) {
				Pending.push_back(Part.Node);
				continue;
			}
			const std::string_view Text = GetView(Part.Node);
			// 括弧の中の区切と，安全でない字の演算子の返戻
			if(IsGroup || Text.size() != 1 || Rules.CalculationOperatorChars.find(Text.front()) == std::string_view::npos) return false;
		}
		// 値の無い括弧の返戻
		if(Pending.size() == Count) return false;
	}
	// 全ての部分が安全な値の返戻
	return true;
}

/**
 * 誤読で前に繋がった値・条件を除く関数の小文字の名前の取得関数
 * パーサーは，除算の左辺の単位・語と `/`，又は条件と `:` を，空白無で続く関数の名前へ繋げる (`1px/var(--x)`, `else:calc(1px)`)
 * エスケープされた記号は名前の一部とする
 * 関数の名前の長さ L に対し O(L)
 * @param Node 関数の呼出
 * @return 関数の小文字の名前（無ければ空）
 * @throws std::bad_alloc 名前のメモリーを確保出来ない場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
std::string ParsedTree::GetCallName(const TSNode Node) const {
	const std::span<const ParsedChild> Children = GetChildrenOf(Node);
	// 名前の無い呼出の返戻
	if(Children.empty()) return {};
	std::string Name(GetView(Children.front().Node));
	ToLowerAscii(Name);
	// 前に繋がった値・条件の終わりの記号
	size_t Mark = Name.find_last_of(":/");
	while(Mark != npos && Mark && Name[Mark - 1] == '\\') Mark = Name.find_last_of(":/", Mark - 1);
	if(Mark != npos) Name.erase(0, Mark + 1);
	// 関数の名前の返戻
	return Name;
}

/**
 * 親の事実から求めるノードの中置の字の規則と評価の範囲の取得関数（トークン間空白仕様 3.3，Sass の言語仕様の `FunctionCall` と `SpecialFunctionExpression`）
 * 呼出は関数名と実引数から決め直し，補間の中は範囲の外とし，其の他は親の事実を継ぐ
 * 実引数を CSS の値として読む特別な関数の中は，ネストした呼出も含めて補間の外の全ての位置を範囲とする
 * 事実の欠けた実引数を持つ呼出は，計算かを確定出来ない為に範囲とする
 * カスタムプロパティーの値はトークンの綴りの儘観測され，条件の名前と値の組と，関数の実引数の組も，宣言と同じ値を持つ（整形仕様 6.2，`style(--a: #fff)`）
 * Sass のマップの組は，条件を持つ前置部の内側だけが条件である
 * アット規則の名前に続く前置部も，Sass は補間だけを評価して成分の並びの儘出力する
 * 補間のコードは評価した結果だけが値に為る為，観測される値に含めない
 * 実引数の条件を判定する呼出の実引数の内，呼出・補間の外のノードの数 N と関数名の長さ L に対し O(N + L)
 * @param Node 対象のノード
 * @param Parent 親の事実
 * @return ノードの事実
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
ParsedTree::SpacedInfixReach ParsedTree::GetSpacedInfixReach(const TSNode Node, const SpacedInfixReach Parent) const {
	const std::span<const ParsedChild> Children = GetChildrenOf(Node);
	const std::string_view Head = GetReading().CustomPropertyHead;
	const bool IsInterpolation = Is(Node, Core::Role::Interpolation), IsBlock = Is(Node, Core::Role::Block);
	const bool IsPrelude = Is(Node, Core::Role::ComponentPrelude), IsDecl = Is(Node, Core::Role::TypedDecl);
	SpacedInfixReach Reach;
	Reach.IsArgList = Is(Node, Core::Role::CallArgs);
	Reach.IsInPrelude = IsPrelude || Is(Node, Core::Role::ImportStmt) || Parent.IsInPrelude && !IsBlock;
	if(
		!Head.empty() && (
			IsDecl || Is(Node, Core::Role::NormColon) &&
			(Reach.IsInPrelude || Reach.IsArgList || Parent.IsArgList || Is(Node, Core::Role::SpacedValue))
		)
	) {
		bool HasName = false;
		for(const ParsedChild &Child : Children) {
			if(Is(Child.Node, Core::Role::Comment) || !HasName && !Child.IsNamed) continue;
			// 名前の後のコロンは，次のトークンか，語に含まれる末尾の字である
			const std::string_view Name = GetView(Child.Node);
			Reach.DoesObserveVal =
			HasName ? Is(Child.Node, Core::Role::ColonToken) : Name.starts_with(Head) && (IsDecl || Name.ends_with(':'));
			if(HasName || Reach.DoesObserveVal || !Name.starts_with(Head)) break;
			HasName = true;
		}
	}
	Reach.IsInObservedVal = Reach.DoesObserveVal || !IsInterpolation && Parent.IsInObservedVal;
	Reach.IsInRawVal = Reach.IsInObservedVal || !IsBlock && !IsInterpolation && Parent.IsInRawVal ||
	IsPrelude && !Children.empty() && Is(Children.front().Node, Core::Role::NamedKeyword);
	// 補間の中の返戻
	if(IsInterpolation) return Reach;
	Reach.IsInScope = Parent.IsInScope;
	Reach.IsInCssValue = Parent.IsInCssValue;
	// 呼出でないノードと，関数名の無い呼出の返戻
	if(!Is(Node, Core::Role::CallExpr) || Children.empty()) return Reach;
	const Core::SyntaxRules &Rules = GetRules();
	const std::string Name = GetCallName(Node);
	// ベンダー接頭辞の長さ
	const size_t Prefix = GetVendorPrefixSize(Name);
	// 特別な関数の中と，ベンダー接頭辞の後に特別な関数の名前が続く呼出
	Reach.IsInCssValue = Parent.IsInCssValue || Prefix && !Rules.VendorPrefixedSpacedInfixCallee.empty() &&
	std::string_view(Name).substr(Prefix) == Rules.VendorPrefixedSpacedInfixCallee;
	// 其の他は，文法の定める関数か，実引数が全て計算に安全な時だけ及ぶ関数か
	// 事実の欠けた実引数を持つ呼出は計算かを確定出来ない為，演算子の前後の原文の隣接を保つ側とする（整形仕様 2.1）
	Reach.IsInScope = Reach.IsInCssValue || Rules.SpacedInfixCallees.contains(Name) ||
	Rules.SafeArgSpacedInfixCallees.contains(Name) && std::ranges::all_of(
		Children.subspan(1),
		[this](const ParsedChild &Child) -> bool {
			// 実引数の並びでない子か，事実の欠けた実引数の並びか，値が全て計算に安全な並びかの返戻
			return !Is(Child.Node, Core::Role::CallArgs) || ts_node_has_error(Child.Node) || std::ranges::all_of(
				GetChildrenOf(Child.Node),
				[this](const ParsedChild &Arg) -> bool {
					// 区切・括弧・コメントか，計算に安全な値かの返戻
					return !Arg.IsNamed || Is(Arg.Node, Core::Role::Comment) || IsCalculationSafe(Arg.Node);
				}
			);
		}
	);
	// 呼出の事実の返戻
	return Reach;
}

/**
 * コメントの跡の融合する境界を空白１つで表せるかの判定関数（整形仕様 2.1，5.3.3）
 * 加減算・符号の字に接しない境界と，計算の中でコメントの端を空白と同じに読む文法の境界は，空白でも同じトークンと演算に為る
 * 後の値へ密着しない字は，計算の中と，計算へ代入され得る観測される値では，前後の空白の対で中置に変わり得る
 * 空白の後の字を符号と読む文法では，前後へ空白を置く数の前の中置の演算子と，後に空白の続く字と，名前の先頭の `-` と，評価しない値の字だけが同じ読みに為る
 * 其の文法の評価する値では，字の後のコメントも空白も，後の値を字と分けて読ませる
 * O(1)
 * @param Last 前のトークンの最後の字
 * @param After 後のトークンの綴り
 * @param Reach 境界の中置の字の規則と評価の範囲
 * @param IsBeforeInfix 後のトークンが中置の演算子か
 * @return 空白１つで表せるなら `true`
 */
bool ParsedTree::CanSeparateBySpace(
	const unsigned char Last,
	const std::string_view After,
	const SpacedInfixReach Reach,
	const bool IsBeforeInfix
) const {
	const Core::SyntaxRules &Rules = GetRules();
	const unsigned char First = After.empty() ? '\0' : static_cast<unsigned char>(After.front());
	const unsigned char Second = After.size() > 1 ? static_cast<unsigned char>(After[1]) : '\0';
	const bool IsAfterSign = Last == '+' || Last == '-';
	// 前後が加減算・符号の字でない境界と，コメントの端を空白と同じに読む位置の返戻
	if(!IsAfterSign && First != '+' && First != '-' || Reach.IsInScope && Rules.DoesCommentSeparateSpacedInfix) return true;
	// 加減算・符号の字の後の境界の返戻
	if(IsAfterSign) return Rules.DoesSpaceSetSignReading && !Reach.IsInRawVal;
	// 数の続く字の返戻
	if(std::isdigit(Second) || Second == '.') return !Rules.DoesSpaceSetSignReading || Reach.IsInRawVal || IsBeforeInfix;
	// 後の空白と対を成し得る字の返戻
	if((Reach.IsInScope || Reach.IsInObservedVal) && !Core::SyntaxRules::CanStartVal(Second)) return false;
	// 前の空白だけで符号に変わらない字かの返戻
	return !Rules.DoesSpaceSetSignReading || Reach.IsInRawVal || std::isspace(Second) || Core::SyntaxRules::IsSignedName(After);
}

/**
 * 解析ノードの識別子を分散するハッシュの計算関数
 * O(1)
 * @param Id 解析ノードの識別子
 * @return 整列に依る偏りを分散したハッシュ
 */
size_t ParsedTree::ParentTable::GetHash(const void *const Id) {
	// ポインターのハッシュの計算
	// ポインターの整列で下位ビットが偏る為，上位と下位を混ぜてから２冪のインデックスへマッピングする
	size_t Hash = std::hash<const void *>()(Id);
	Hash ^= Hash >> 4; // １６バイトの整列で偏る下位ビットの分散
	Hash *= static_cast<size_t>(0X9E3779B9); // ビットの偏りを分散する乗数
	Hash ^= Hash >> (std::numeric_limits<size_t>::digits >> 1);
	// 分散したハッシュの返戻
	return Hash;
}

/**
 * 識別子又は空のスロットの探索関数
 * 平均 O(1)，最悪はスロット数 S に対し O(S)
 * @param Id 解析ノードの識別子
 * @return 同じ識別子又は空のスロットの番号
 */
size_t ParsedTree::ParentTable::GetSlot(const void *const Id) const {
	// 記録済の識別子又は未使用のスロットの探索
	const size_t Hash = GetHash(Id), Mask = Slots.size() - 1;
	for(size_t At = Hash & Mask;; At = At + 1 & Mask) {
		// 同じ識別子又は未使用のスロットの返戻
		if(
			const uint32_t Entry = Slots[At];
			Entry == std::numeric_limits<uint32_t>::max() || (Entry ? Children[Entry - 1].Node.id : RootId) == Id
		) return At;
	}
}

/**
 * 記録の読取専用の取得関数
 * 平均 O(1)，最悪はスロット数 S に対し O(S)
 * @param Id 解析ノードの識別子
 * @return 此の木の記録（無ければ `nullptr`）
 */
const ParsedTree::NodeRelation *ParsedTree::ParentTable::Find(const void *const Id) const {
	// 空の識別子又は未構築の表の返戻
	if(!Id || Slots.empty()) return nullptr;
	const uint32_t Entry = Slots[GetSlot(Id)];
	// 識別子の記録の返戻
	return Entry == std::numeric_limits<uint32_t>::max() ? nullptr : &Records[Entry ? Children[Entry - 1].Relation : 0];
}

/**
 * 構築中の記録の取得関数
 * 平均 O(1)，最悪はスロット数 S に対し O(S)
 * @param Id 解析ノードの識別子
 * @return 此の木の記録（無ければ `nullptr`）
 */
ParsedTree::NodeRelation *ParsedTree::ParentTable::Find(const void *const Id) {
	// 空の識別子又は未構築の表の返戻
	if(!Id || Slots.empty()) return nullptr;
	const uint32_t Entry = Slots[GetSlot(Id)];
	// 識別子の記録の返戻
	return Entry == std::numeric_limits<uint32_t>::max() ? nullptr : &Records[Entry ? Children[Entry - 1].Relation : 0];
}

/**
 * 世代のノード数に合わせた２列の確保関数
 * ノード数 N に対し O(N)
 * @param Count ルートを含む解析ノード数
 * @throws std::bad_alloc 表のメモリーを確保出来ない場合
 * @throws std::length_error 表の要素数が格納先の上限を超える場合
 */
void ParsedTree::ParentTable::Reserve(const size_t Count) {
	// 親子表の容量の確保
	if(Count > std::numeric_limits<uint32_t>::max()) throw std::length_error("parent index exceeds capacity");
	size_t Capacity = 1;
	while(Capacity >> 1 < Count) {
		if(Capacity > Slots.max_size() >> 1) throw std::length_error("parent index exceeds capacity");
		Capacity <<= 1;
	}
	Slots.resize(Capacity, std::numeric_limits<uint32_t>::max());
	Records.reserve(Count);
	// 終了
	return;
}

/**
 * 前順の記録とインデックスの追加関数
 * 木の前順走査から，各ノードを１度だけ登録する
 * 平均 O(1)，記録の再確保時又は最悪の衝突ではノード数 N に対し O(N)
 * @param Id 解析ノードの識別子
 * @param Record 親と直接子の範囲
 * @return 追加した前順の記録の番号
 * @throws std::bad_alloc 記録のメモリーを確保出来ない場合
 * @throws std::length_error 記録の要素数が上限を超える場合
 */
size_t ParsedTree::ParentTable::Add(const void *const Id, const NodeRelation Record) {
	// 親子表へのノードの登録
	const size_t Mask = Slots.size() - 1, Index = Records.size();
	if(Index > std::numeric_limits<uint32_t>::max() - 1) throw std::length_error("parent index exceeds capacity");
	// 前順の訪問は重複しない為，衝突した既存ノードを読み直さず空のスロットだけを探す
	size_t Slot = GetHash(Id) & Mask;
	while(Slots[Slot] != std::numeric_limits<uint32_t>::max()) Slot = Slot + 1 & Mask;
	Records.push_back(Record);
	Slots[Slot] = Index ? Record.Slot + 1 : 0;
	// 新しい前順の番号の返戻
	return Index;
}

/**
 * 記号毎の自動の文終端の入力定義の取得関数
 * O(1)
 * @param Reading 文法の入力側の定義
 * @param Symbol 確認する文法の記号
 * @return 表の範囲内の定義，又は範囲外なら文終端に関与しない定義
 */
AutomaticTerminatorReading ParsedTree::GetAutomaticTerminatorReading(const ReadingRules &Reading, const TSSymbol Symbol) {
	// エラー領域等の表の外の記号を，参照前に除く事の返戻
	return Symbol < Reading.AutomaticTerminators.size() ? Reading.AutomaticTerminators[Symbol] : AutomaticTerminatorReading();
}

/**
 * 解析に用いる文法の定義の取得関数
 * O(1)
 * @return 言語の指定と一致する文法の定義
 */
const GrammarProfile &ParsedTree::GetProfile() const {
	// 文法の定義の返戻
	return *Grammar;
}

/**
 * 真偽値名の判定の供給元の取得関数
 * O(1)
 * @return 言語が使う予約語・前処理・有効範囲の判定の供給元
 */
ParsedTree::BoolNameSource ParsedTree::GetBoolNameSource() const {
	// 入力側で確定した真偽値名の判定の供給元の返戻
	return GetReading().BoolNames;
}

/**
 * 文法の構文・意味の固定の定義の取得関数
 * O(1)
 * @return 解析に用いる文法の構文・意味の固定の定義（言語の指定の有るソースだけが持つ）
 */
const Core::SyntaxRules &ParsedTree::GetRules() const {
	// 固定の定義の返戻
	return Grammar->GetRules();
}

/**
 * コメントの本文の範囲の取得関数
 * 末尾の改行と，解析のエラーの回復で頭へ付いた空白を除く
 * コメントのテキストの長さ L に対し O(L)
 * @param Node コメントのノード
 * @return 本文の始まりと終わり（幅０のノードは同じ位置）
 */
std::pair<uint32_t, uint32_t> ParsedTree::GetCommentRangeOf(const TSNode Node) const {
	// ソースのテキストへの参照
	const std::string &Self = *this;
	uint32_t Begin = ts_node_start_byte(Node), End = ts_node_end_byte(Node);
	// 末尾の改行を含むノード（Rust のドキュメントコメント等）の除外
	while(End > Begin && (Self[End - 1] == '\n' || Self[End - 1] == '\r')) --End;
	// 解析のエラーの回復でノードの頭へ付いた空白の除外
	while(Begin < End && (Self[Begin] == ' ' || Self[Begin] == '\t')) ++Begin;
	// 本文の範囲の返戻
	return {Begin, End};
}

/**
 * 解析の為に原文へ置いたマーカーの取得関数（整形仕様 5.2）
 * O(1)
 * @return マーカーの字（置いて居なければ '\0'）
 */
unsigned char ParsedTree::GetAnalysisMark() const {
	// マーカーの返戻
	return AnalysisMark;
}

/**
 * マクロの本体のトークンが呑んだ行コメントの開始位置の取得関数（整形仕様 5.2 のディレクティブ本文内のコメント）
 * tree-sitter-c はマクロの本体を行末迄の１トークンとして読み，本体の後の `//` もコメントのノードにせずトークンへ含める
 * 文字・文字列のリテラルと，解析用のマーカーで覆ったブロックコメントの中の `//` はコメントの開始でない
 * マクロ本体のテキスト長 L に対し O(L)
 * @param Body マクロの本体のトークン
 * @return 行コメントの開始位置（無ければ本体の終わり）
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
uint32_t ParsedTree::GetMacroLineCommentStart(const TSNode Body) const {
	// リテラルと覆ったブロックコメントを飛ばす走査状態の準備
	const uint32_t End = ts_node_end_byte(Body);
	const unsigned char Marker = GetAnalysisMark();
	unsigned char Quote = '\0';
	bool IsMaskedComment = false;
	for(uint32_t Pos = ts_node_start_byte(Body); Pos + 1 < End; ++Pos) {
		if(const unsigned char Char = at(Pos), Next = at(Pos + 1); IsMaskedComment && Char == '*' && Next == '/') {
			IsMaskedComment = false;
			++Pos;
		} else if(IsMaskedComment) continue;
		else if(Quote && Char == '\\') ++Pos;
		else if(Quote) Quote = Char == Quote ? '\0' : Quote;
		else if(Char == '"' || Char == '\'') Quote = Char;
		else if(Char == '/' && Marker && Next == Marker) IsMaskedComment = true;
		// 行コメントの開始位置の返戻
		else if(Char == '/' && Next == '/') return Pos;
	}
	// 行コメントを持たない事の返戻
	return End;
}

/**
 * 指定されたフィールドの役割を持つ最初の子ノード取得関数
 * 役割に対応するフィールド数 F と補完済のフィールド数 K に対し期待値 O(1 + F log(K + 1))，補完前は O(1 + F + Q)（パーサーへの照会の総費用 Q）
 * @param Node 親ノード
 * @param Role 子のフィールドの役割
 * @return 対応する最初の子ノード（無ければ空ノード）
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 */
TSNode ParsedTree::GetFieldChild(const TSNode Node, const Core::ChildRole Role) const {
	// 文法の定義の無いソースと空のノードのフィールドが無い事の返戻
	if(!Grammar || ts_node_is_null(Node)) return TSNode{};
	const std::span<const TSFieldId> Fields = Grammar->GetFieldsOf(Role);
	// 対応するフィールドが無い役割の場合の返戻
	if(Fields.empty()) return TSNode{};
	// 投影前に所有スレッドが完成した表だけを読み，未構築の場合も此の照会から表を変更しない
	const NodeRelation *const Parent = Syntax.HasParents ? Syntax.Relations->Parents.Find(Node.id) : nullptr;
	// 記録済の子の数から，葉のフィールドが無い事の返戻
	if(Parent ? !Parent->Count : !ts_node_child_count(Node)) return TSNode{};
	const bool HasCached = Parent && Parent->HasFieldsReady;
	const std::span<const FieldChild> Cached = HasCached ?
	std::span<const FieldChild>(Syntax.Relations->FirstFields).subspan(Parent->FieldsBegin, Parent->FieldsCount) :
	std::span<const FieldChild>();
	TSNode Found{};
	for(const TSFieldId Field : Fields) {
		TSNode Child{};
		if(HasCached && Grammar->GetFieldBits(Field)) {
			if(
				const std::span<const FieldChild>::iterator First = std::lower_bound(
					Cached.begin(),
					Cached.end(),
					Field,
					[](const FieldChild &Entry, const TSFieldId Wanted) -> bool {
						// 対象のフィールドより前かの返戻
						return Entry.Field < Wanted;
					}
				); First != Cached.end() && First->Field == Field
			) Child = First->IsStored ? GetNodeAt(First->Index).Node : Syntax.Relations->FieldNodes[First->Index];
		} else Child = ts_node_child_by_field_id(Node, Field);
		if(ts_node_is_null(Child)) continue;
		if(ts_node_is_null(Found) || ts_node_start_byte(Child) < ts_node_start_byte(Found)) Found = Child;
	}
	// 役割へ写るフィールドの最も前の子の返戻
	return Found;
}

/**
 * 同じ木で取得済の記録番号から直接子の範囲を読む関数
 * O(1)
 * @param Relation 親子表の記録番号（関係の収集から木の編集迄だけ有効）
 * @return 原文順の子・フィールド・記号
 * @throws std::out_of_range 記録番号が親子表の範囲外の場合
 */
std::span<const ParsedChild> ParsedTree::GetChildrenAt(const size_t Relation) const {
	const NodeRelation &Record = Syntax.Relations->Parents.Records.at(Relation);
	return std::span<const ParsedChild>(Syntax.Relations->Children).subspan(Record.Begin, Record.Count);
} // 記録済の子列の返戻

/**
 * 逐語データを除いた解析対象の本文の取得関数
 * O(1)
 * @return パーサーへ渡すコードの範囲
 */
std::string_view ParsedTree::GetCodeText() const {
	// 実行停止後のデータを除いたテキストの返戻
	return std::string_view(data(), HaltedData == std::string::npos ? size() : HaltedData);
}

/**
 * 最外のエラーの最後のコードより後のコメントを，外側の並びの子とする為の収集関数（整形仕様 5.4）
 * パーサーは構文の後のコメントを構文の外に置くが，エラーの回復で読んだ物はエラーの子に残す為，エラーの範囲を最後のコードで終える
 * 根のエラーと，コードを持たないエラーの子は移さない
 * エラーを含む部分木のノード数 V と本文の長さ B に対し平均 O(V + B)
 * @return 直接の子の数が変わるノードの識別子と，移した後の子の数
 * @throws std::bad_alloc 作業列又は表を確保出来ない場合
 * @throws std::length_error 作業列の要素数上限を超える場合
 */
std::unordered_map<const void *, uint32_t> ParsedTree::MoveErrorComments() const {
	std::unordered_map<const void *, uint32_t> Counts;
	const TSNode Root = GetRoot();
	// エラーの無い木の返戻
	if(!ts_node_has_error(Root)) return Counts;
	// 子を読んで居るノード
	struct Frame {
		TSNode Node; // 対象のノード
		bool IsInError; // エラー自身又は其の内側か
		uint32_t CodeEnd; // 最後のコードの終わり
		uint32_t ReadEnd; // 読み終えた位置
		uint32_t Trailing = 0; // 最後のコードより後のコメントの子の数
		uint32_t Added = 0; // 内側のエラーから移すコメントの数
	};
	// 後にコードの続かないエラー
	struct ErrorTail {
		TSNode Error; // 対象のエラー
		uint32_t CodeEnd; // 最後のコードの終わり
		uint32_t Count; // 移すコメントの数
	};
	std::vector<Frame> Frames{{Root, ts_node_is_error(Root), GetStart(Root), GetStart(Root)}};
	std::vector<ErrorTail> Tails; // 読み終えた位置迄にコードの続かない，入れ子のエラー（内側から）
	// コードの終わりの記録（其の前のコメントはエラーの内部に残す）
	const auto RecordCode = [&Frames, &Tails](const uint32_t End) -> void {
		// 其の前に在るコメントを移さない様に，数え直す
		Frames.back().CodeEnd = End;
		Frames.back().Trailing = 0;
		Tails.clear();
		// 終了
		return;
	};
	// 子の間に残った，パーサーが読み飛ばしたコードの読取
	const auto ReadGap = [this, &Frames, &RecordCode](const uint32_t End) -> void {
		// 間隙の最後の字の探索
		const uint32_t Start = Frames.back().ReadEnd;
		const size_t Last = std::string_view(*this).substr(Start, End - Start).find_last_not_of(" \t\r\n");
		if(Last != std::string_view::npos) RecordCode(Start + static_cast<uint32_t>(Last) + 1);
		// 終了
		return;
	};
	HeldCursor Cursor(Root);
	for(bool HasNext = ts_tree_cursor_goto_first_child(&Cursor); HasNext;) {
		const TSNode Child = ts_tree_cursor_current_node(&Cursor);
		const uint32_t Start = ts_node_start_byte(Child);
		ReadGap(Start);
		if(ts_node_has_error(Child) && ts_tree_cursor_goto_first_child(&Cursor)) {
			Frames.push_back({Child, Frames.back().IsInError || ts_node_is_error(Child), Start, Start});
			continue;
		}
		Frames.back().ReadEnd = ts_node_end_byte(Child);
		if(Is(Child, Core::Role::Comment)) ++Frames.back().Trailing;
		else RecordCode(Frames.back().ReadEnd);
		// 子を読み終えたノードから外側への上昇
		while(!(HasNext = ts_tree_cursor_goto_next_sibling(&Cursor)) && ts_tree_cursor_goto_parent(&Cursor)) {
			ReadGap(ts_node_end_byte(Frames.back().Node));
			const Frame Done = Frames.back();
			if(Done.Added) Counts.emplace(Done.Node.id, ts_node_child_count(Done.Node) + Done.Added);
			Frames.pop_back();
			if(Frames.empty()) break;
			Frame &Outer = Frames.back();
			Outer.ReadEnd = ts_node_end_byte(Done.Node);
			// エラーでないノードと，コードを持たないか後のコメントを持たないエラーは，全体をコードとして読む
			if(!ts_node_is_error(Done.Node) || Done.CodeEnd == GetStart(Done.Node) || !Done.Trailing && Tails.empty()) {
				RecordCode(Outer.ReadEnd);
				continue;
			}
			Tails.push_back({Done.Node, Done.CodeEnd, Done.Trailing});
			Outer.CodeEnd = Done.CodeEnd;
			Outer.Trailing = 0;
			// 内側のエラーのコメントは，外側のエラーのコードが後に続かない事を確かめる迄移さない
			if(Outer.IsInError) continue;
			for(const ErrorTail &Tail : Tails) {
				Syntax.Relations->ErrorEnds.emplace(Tail.Error.id, Tail.CodeEnd);
				Counts.emplace(Tail.Error.id, ts_node_child_count(Tail.Error) - Tail.Count);
				Outer.Added += Tail.Count;
			}
			Tails.clear();
		}
	}
	// 子の数が変わるノードの返戻
	return Counts;
}

// tree-sitter 0.27.3 の `tree_cursor.h` の１段の移動（公開の移動は隠れた子の内側迄進む）
extern "C" {
	enum TreeCursorStep {TreeCursorStepNone, TreeCursorStepHidden, TreeCursorStepVisible}; // 移動結果 // 子無 // 隠れた子 // 見える子
	TreeCursorStep ts_tree_cursor_goto_first_child_internal(TSTreeCursor *Cursor); // 先頭の子への移動関数
	TreeCursorStep ts_tree_cursor_goto_next_sibling_internal(TSTreeCursor *Cursor); // 次の兄弟への移動関数
}

/**
 * 隠れた子を含む各辺を１度辿り，見える子の最内のフィールドを記録する関数
 * 隠れた子を新しい根として照会を１段に限り，割当の無い辺では外側の割当を継承する
 * 隠れた子を含む子数 N に対し O(N)
 * @param Node 親
 * @param Children 見える子の格納先
 * @throws std::bad_alloc 未処理の子を確保出来ない場合
 * @throws std::length_error 未処理の子が要素数上限を超える場合
 */
static void RecordChildFields(const TSNode Node, ParsedChild *const Children) {
	struct Branch {
		TSNode Parent; // 子を調べる親
		uint32_t Begin; // 見える子の列の先頭
		TSFieldId Field; // 外側から継承するフィールド
	};
	std::vector<Branch> Pending{{Node, 0, 0}};
	HeldCursor Cursor(Node);
	while(!Pending.empty()) {
		const Branch Current = Pending.back();
		Pending.pop_back();
		ts_tree_cursor_reset(&Cursor, Current.Parent);
		uint32_t Idx = Current.Begin;
		for(
			TreeCursorStep Step = ts_tree_cursor_goto_first_child_internal(&Cursor);
			Step != TreeCursorStepNone;
			Step = ts_tree_cursor_goto_next_sibling_internal(&Cursor)
		) {
			const TSNode Child = ts_tree_cursor_current_node(&Cursor);
			const TSFieldId Local = ts_tree_cursor_current_field_id(&Cursor);
			const TSFieldId Field = Local || ts_node_is_extra(Child) ? Local : Current.Field;
			if(Step == TreeCursorStepVisible) Children[Idx++].Field = Field;
			else {
				Pending.push_back({Child, Idx, Field});
				Idx += ts_node_child_count(Child);
			}
		}
	}
	// 終了
	return;
}

/**
 * 木の世代毎の親・子・フィールド・記号・照合候補・トークン末尾・コメント・許容するエラーの所属，値の受理・括弧の開閉数と真偽値名の遮蔽範囲の収集関数
 * 初回はノード数 V，文法の記号数 G，照合バイト数 B，フィールド照会の総費用 Q，遮蔽範囲数 D に対し平均 O(V + G + B + Q + D log(D + 1))，以後 O(1)，追加領域 O(V + D)
 * @throws std::bad_alloc 親子・コメント・トークン末尾・許容エラー又は遮蔽範囲の表を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
void ParsedTree::RecordNodeRelations() const {
	// 同じ木で記録済の場合の終了
	if(!Syntax.HasParents) RecordRelations<false>({});
	// 終了
	return;
}

/**
 * 通常のカーソル又は合流した先行順の列からの親子関係の収集関数
 * 費用は RecordNodeRelations と同じ
 * @tparam HasBranches 条件の木を合流したか
 * @param Nodes 合流後の列（通常の木なら空）
 * @throws std::bad_alloc 親子関係の表を確保出来ない場合
 * @throws std::length_error 作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する識別子が表に無い場合
 */
template<bool HasBranches> void ParsedTree::RecordRelations(const std::span<const BranchNode> Nodes) const {
	// 未反映編集の再解析を終えてから，此の木の表を確保する
	const TSNode Root = GetRoot();
	// 此の世代の表の共有メモリーの準備
	Syntax.Relations = std::make_unique<NodeRelations>();
	// モジュールの節と逐語の URL の所属
	struct ReadingCtx {
		bool CanReachModule = true; // 内側のモジュールへ到達し得るか
		bool IsInModule = false; // モジュールの内部か
		bool HasClause = false; // 節の文脈を持つか
		bool IsInUrl = false; // URL の内部か
	};
	const GrammarProfile &Profile = GetProfile();
	const ReadingRules &Reading = Profile.GetReading();
	const bool HasScopedErrors = !Reading.ModuleClauseWords.empty() || !Reading.UrlFunctionHead.empty();
	const bool HasDeclCandidates = Reading.HasPreprocMacros, CanReadParenthesized = HasDeclCandidates;
	// 宣言の収集が使う部分木の要約を，親子の共通走査で確定する
	const bool HasNameSummary = Reading.HasPreprocMacros;
	// 記号表の外の記号（エラー領域）は表の末尾の要素で分類する
	std::vector<uint8_t> NameKinds(HasNameSummary ? ts_language_symbol_count(Profile.GetLang().GetTreeSitterLang()) + 1 : 0);
	// 記号の役割を判定する関数
	const auto RecordNameWork = [&](const size_t Relation, const TSSymbol Symbol, const Core::RoleSet &Roles) -> void {
		// 宣言収集の要約を使わない文法の終了
		if(!HasNameSummary) return;
		uint8_t &Kind = NameKinds[std::min<size_t>(Symbol, NameKinds.size() - 1)];
		if(!Kind) {
			Kind = 1;
			for(
				const Core::Role Wanted :
				{
					Core::Role::BareTypeDecl,
					Core::Role::BindingBaseClause,
					Core::Role::CaptureInitializer,
					Core::Role::ClassLike,
					Core::Role::EnumSpecifier,
					Core::Role::EnumerationItem,
					Core::Role::ExprStmt,
					Core::Role::ForRangeLoop,
					Core::Role::FunctionScope,
					Core::Role::GenericParams,
					Core::Role::LeadingConstDecl,
					Core::Role::NameDecl,
					Core::Role::NamespaceAliasDef,
					Core::Role::NamespaceDef,
					Core::Role::NonValDecl,
					Core::Role::ScopeImport
				}
			) if(Roles.test(static_cast<size_t>(Wanted))) {
				Kind = 2;
				break;
			}
		}
		NodeRelation &Record = Syntax.Relations->Parents.Records[Relation];
		if(Kind == 2) {
			Record.HasNameWork = true;
			if(Record.Parent != std::numeric_limits<uint32_t>::max()) Syntax.Relations->Parents.Records[Record.Parent].HasNameWork = true;
		}
		// 終了
		return;
	};
	const bool HasBoolNames = GetBoolNameSource() == BoolNameSource::Shadow, HasDirectives = GetRules().SpaceableDirectiveMark;
	const bool HasRepairCandidates = HasDirectives || !Reading.PrefixTypes.empty();
	if(HasBoolNames) for(std::vector<std::pair<uint32_t, uint32_t>> &Ranges : BoolShadows) Ranges.clear();
	// モジュールの節の判定
	const auto IsModuleClause = [this](const TSNode Error) -> bool {
		// 対象テキストの取得
		const std::string_view Text = GetView(Error);
		// 節の語の後が区切かの返戻
		return std::any_of(
			GetReading().ModuleClauseWords.begin(),
			GetReading().ModuleClauseWords.end(),
			[&Text](const std::string_view Word) -> bool {
				// 語の境界で一致するかの返戻
				return Text.starts_with(Word) && (Text.size() == Word.size() || std::isspace(static_cast<unsigned char>(Text[Word.size()])));
			}
		);
	};
	// 親子表の同じ訪問で，コメントとリテラル外の隙間を記録する
	Syntax.Comments = std::make_unique<CommentFacts>();
	Syntax.CommentSpans.clear();
	CommentFacts &Facts = *Syntax.Comments;
	// 前処理の走査で確定した，パーサーがトークンの中へ吸うコメントの範囲
	if(GetReading().HasPreprocMacros) {
		for(const LexemeRestoration &Restoration : LexemeRestorations) {
			if(
				!Restoration.HasKindRestoration && (
					Restoration.Original.starts_with(Core::CommentRepository::GetOpenerOf(CommentNotation::Block)) ||
					Restoration.Original.starts_with(Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine))
				)
			) Facts.Ranges.push_back({Restoration.Start, Restoration.End, Restoration.Start});
		}
	}
	const std::string_view Text = *this;
	uint32_t PrevEnd = 0;
	// リテラル内の隙間は本文の一部なのでコメントとして読まない
	struct CommentFrame {
		TSNode Node; // 辿って居る祖先
		bool IsLiteral; // 子の隙間を本文として保つか
		std::vector<TSNode> Pending; // 後続の名前付非コメント兄弟を待つコメント
	};
	std::vector<CommentFrame> Path;
	// トークンの間に残ったコメントの範囲の収集
	const auto AddGap = [this, Root, &Text, &PrevEnd, &Path, &Facts](const uint32_t End) -> void {
		// 間隙の頭から続くコメント毎の範囲の収集（後に続く，パーサーが読み飛ばしたトークンは含まない）
		const std::string_view Gap = Text.substr(0, End);
		for(size_t Start = Gap.find_first_not_of(" \t\r\n", PrevEnd); Start < End;) {
			const size_t Size = Core::CommentRepository::GetLeadingSize(GetRules().Notation, Gap.substr(Start));
			if(!Size) break;
			// コメントの前から始まる最も内側の祖先
			const uint32_t From = static_cast<uint32_t>(Start);
			size_t Depth = Path.size();
			while(Depth && GetStart(Path[Depth - 1].Node) > From) --Depth;
			Facts.Ranges.push_back(
				{From, static_cast<uint32_t>(Gap.find_last_not_of(" \t\r\n", Start + Size - 1) + 1), From, Depth ? Path[Depth - 1].Node : Root}
			);
			Start = Gap.find_first_not_of(" \t\r\n", Start + Size);
		}
		// 終了
		return;
	};
	const auto RecordComment = [&](const ParsedChild &Record, const Core::RoleSet &Roles, const uint32_t Count) -> void {
		// コメントの範囲の記録
		const TSNode Node = Record.Node;
		const bool IsComment = Roles.test(static_cast<size_t>(Core::Role::Comment));
		const std::pair<uint32_t, uint32_t> Bounds =
		IsComment ? GetCommentRangeOf(Node) : std::pair<uint32_t, uint32_t>(Record.GetStart(), Record.End);
		// 同親の後続兄弟と，コメントを持つ祖先も範囲の収集と同時に確定する
		if(Record.IsNamed && !Path.empty()) {
			if(IsComment) Path.back().Pending.push_back(Node);
			else {
				for(const TSNode Pending : Path.back().Pending) Facts.Following[Pending.id] = Node;
				Path.back().Pending.clear();
			}
		}
		if(IsComment) {
			const std::pair<uint32_t, uint32_t> &Range = Bounds;
			Facts.Nodes.push_back(Node);
			Facts.Following.try_emplace(Node.id, TSNode{});
			for(size_t Idx = Path.size(); Idx--;) if(!Facts.Parents.insert(Path[Idx].Node.id).second) break;
			Syntax.CommentSpans.push_back({Range.first, Range.second, Range.second, Range.second, Range.first, Range.second, false});
			if(Range.first < Range.second) Facts.Ranges.push_back({Range.first, Range.second, Record.GetStart()});
		}
		// コメントでないノードの子だけを辿る
		if(!IsComment && Count) {
			// 子を持つノードの前の隙間は，其の子の枠でなく囲むノードの枠で読む（書式指定の本文の後のネストした補間等）
			if(!Path.empty() && Path.back().IsLiteral) PrevEnd = std::max(PrevEnd, Bounds.first);
			// 補間の最初の子より前の隠れた開始記号は，コメントでなく補間の囲み
			if(Roles.test(static_cast<size_t>(Core::Role::StrInterpolation))) {
				PrevEnd = std::max(PrevEnd, ts_node_start_byte(ts_node_child(Node, 0)));
			}
			Path.push_back(
				{
					Node,
					Roles.test(static_cast<size_t>(Core::Role::LiteralInterior)) || Roles.test(static_cast<size_t>(Core::Role::LiteralContent)) ||
					Roles.test(static_cast<size_t>(Core::Role::StrLikeAll)) || Roles.test(static_cast<size_t>(Core::Role::InterpolationFormat)),
					{}
				}
			);
			// 子の訪問で本文の終わりを確定する為の終了
			return;
		}
		if(const uint32_t Start = Bounds.first; Start > PrevEnd && (Path.empty() || !Path.back().IsLiteral)) AddGap(Start);
		// 適応前の木を直接読む場合だけ，マクロ本文の行コメントを補う
		if(Roles.test(static_cast<size_t>(Core::Role::MacroBody)) && LexemeRestorations.empty() && !GetAnalysisMark()) {
			if(const uint32_t Start = GetMacroLineCommentStart(Node), End = Record.End; Start < End) {
				Facts.Ranges.push_back({Start, static_cast<uint32_t>(find_last_not_of(" \t\r\n", End - 1) + 1), Record.GetStart()});
			}
		}
		PrevEnd = std::max(PrevEnd, Bounds.second);
		// 終了
		return;
	};
	const auto FinishComment = [&](const TSNode Node) -> void {
		// 子のコメントの範囲の確定
		if(const uint32_t End = GetEnd(Node); End > PrevEnd) {
			if(!Path.back().IsLiteral) AddGap(End);
			PrevEnd = End;
		}
		Path.pop_back();
		// 終了
		return;
	};
	// 遮蔽の有効範囲は Go 専用の列で継承し，共通の作業枠を大きくしない
	struct BoolScope {
		uint32_t ScopeEnd = 0; // 現在のブロックの終端
		uint32_t BodyStart = 0; // 仮引数を使える関数本体の開始
		uint32_t BodyEnd = 0; // 関数本体の終端
		uint32_t NameStart = 0; // 直接の名前フィールドの有効範囲の開始
		uint32_t NameEnd = 0; // 直接の名前フィールドの有効範囲の終端
		bool IsFile = true; // パッケージ全体へ名前を導入するか
		bool ShouldCollect = true; // 名前付ノードで，関数型の内側でないか
		bool IsShortDecl = false; // 左辺へ名前を導入し得る短い宣言か
		bool IsTypeSwitch = false; // ケース毎の有効範囲へ名前を導入するか
	};
	// 親の直接子の範囲を先に割り当て，１本のカーソルで親・子・フィールド・記号を記録する
	struct Frame {
		TSNode Node; // 現在の親
		ReadingCtx Ctx; // 親から継承する読取状態
		size_t Begin; // 直接子の格納先
		size_t Next = 0; // 次の子の添字
		size_t Slot = 0; // 此の親自身の前処理の部分木フラグの格納先（根は使わない）
		bool IsCommentInterior = false; // コメントノードの子孫を範囲収集から除くか
		size_t Relation = 0; // 前順の記録の番号（列の再確保でも変わらない）
		size_t ErrorOwner = std::numeric_limits<size_t>::max(); // 最小の宣言又は規則の子列内の位置
		const Core::KindDef &Kind; // 親の役割と子のフィールドの有無を決める文法の定義
		bool IsInTokens = false; // 未展開のマクロのトークン列の中か
		uint32_t UnboundPrefix = std::numeric_limits<uint32_t>::max(); // 同じ文の並びで対象が未確定の最初の前置属性の開始位置
		bool HasStoredFields = false; // 隠れた子から継承したフィールドを記録済か
	};
	// 未解析の根ではカーソルを作らない
	if(ts_node_is_null(Root)) {
		Syntax.HasParents = Syntax.HasCommentNodes = true;
		// 空の木の収集の終了
		return;
	}
	NodeRelations &Relations = *Syntax.Relations;
	// 記号を取得した訪問で照合の候補を選び，後段の全ノードの種別照会を省く
	const auto RecordRepairCandidate = [&](const size_t Relation, const TSSymbol Symbol, const Core::RoleSet &Roles) -> void {
		// 前置型の開始候補は記号を取得した同じ訪問で共有する
		if(Symbol < Reading.PrefixTypes.size() && Reading.PrefixTypes[Symbol] == PrefixTypePart::Prefix) {
			Relations.HasPrefixTypeCandidates = true;
		}
		if(HasDirectives && Roles.test(static_cast<size_t>(Core::Role::PreprocNode))) {
			Relations.DirectiveParts.push_back(static_cast<uint32_t>(Relation));
		}
		// 終了
		return;
	};
	// 名前フィールドと短い宣言が共有する遮蔽範囲の登録
	const auto AddBoolName = [&](const TSNode Name, const uint32_t Start, const uint32_t End) -> void {
		// 真偽値名を遮蔽する宣言の確認
		const std::string_view Text = GetView(Name);
		// 真偽値名を遮蔽しない宣言の終了
		if(!GetProfile().IsSpelling(Text, Core::Word::True) && !GetProfile().IsSpelling(Text, Core::Word::False)) return;
		std::vector<std::pair<uint32_t, uint32_t>> &Ranges = BoolShadows[GetProfile().IsSpelling(Text, Core::Word::True)];
		Ranges.emplace_back(GetStart(Name), GetEnd(Name));
		if(Start < End) Ranges.emplace_back(Start, End);
		// 終了
		return;
	};
	// 親の範囲から，直接の名前と子孫の範囲を分けて確定する
	// @param Node 範囲を確定する対象
	// @param Parent 直接の親（根では空）
	// @param Roles 此の訪問で取得済の種別の役割
	// @param Scope 親から継承し，子へ渡す有効範囲
	const auto PrepareBoolScope =
	[&](const TSNode Node, const TSNode Parent, const Core::RoleSet &Roles, BoolScope &Scope) -> void {
		// 名前の遮蔽を収集しないノードの終了
		if(!Scope.ShouldCollect) return;
		// 名前の遮蔽範囲を取得する関数
		const auto Has = [&Roles](const Core::Role Wanted) -> bool {
			// 共通カーソルが取得した役割の返戻
			return Roles.test(static_cast<size_t>(Wanted));
		};
		if(Has(Core::Role::FunctionType)) {
			Scope.ShouldCollect = false;
			// 関数型の仮引数を外側の範囲へ持ち出さない為の終了
			return;
		}
		const bool IsFunction = Has(Core::Role::FunctionDeclNode) || Has(Core::Role::MethodDecl) || Has(Core::Role::FunctionLiteral);
		const bool IsParam = Has(Core::Role::ParamDecl) || Has(Core::Role::VariadicParamDecl);
		if(Has(Core::Role::ExpandedTypeParams)) {
			Scope.ScopeEnd = GetEnd(Parent);
			Scope.IsFile = false;
		}
		Scope.IsShortDecl = Has(Core::Role::ShortVarDecl) || Has(Core::Role::RangeClause) || Has(Core::Role::ReceiveStmt);
		Scope.IsTypeSwitch = Has(Core::Role::TypeSwitch);
		Scope.NameStart = IsParam ? Scope.BodyStart : Scope.IsFile ? 0 : GetEnd(Node);
		Scope.NameEnd = IsParam ? Scope.BodyEnd : Scope.ScopeEnd;
		if(IsFunction) {
			const TSNode Body = GetFieldChild(Node, Core::ChildRole::Body);
			Scope.BodyStart = GetStart(Body);
			Scope.BodyEnd = GetEnd(Body);
			Scope.ScopeEnd = Scope.BodyEnd;
			Scope.IsFile = false;
		} else if(
			Has(Core::Role::LexicalBlock) || Has(Core::Role::IfStmtNode) || Has(Core::Role::Loop) || Has(Core::Role::SwitchStmtLike) ||
			Has(Core::Role::CaseClause)
		) {
			Scope.ScopeEnd = GetEnd(Node);
			Scope.IsFile = false;
		}
		// 終了
		return;
	};
	// 子列を埋めた同じ訪問で，短い宣言と型スイッチの範囲を収集する
	const auto RecordBoolNames = [&](const TSNode Node, const size_t Relation, const BoolScope &Scope) -> void {
		// 関数型の内部と無名ノードの終了
		if(!Scope.ShouldCollect) return;
		if(Scope.IsShortDecl) {
			bool HasShortAssignment = false;
			for(const ParsedChild &Child : GetChildrenAt(Relation)) {
				HasShortAssignment = Is(Child.Node, Core::Role::ShortAssignmentToken);
				if(HasShortAssignment) break;
			}
			if(HasShortAssignment) {
				const TSNode Left = GetFieldChild(Node, Core::ChildRole::Left);
				for(uint32_t Idx = 0; !ts_node_is_null(Left) && Idx < ts_node_named_child_count(Left); ++Idx) {
					AddBoolName(ts_node_named_child(Left, Idx), GetEnd(Node), Scope.ScopeEnd);
				}
			}
		}
		if(Scope.IsTypeSwitch) {
			const TSNode Alias = GetFieldChild(Node, Core::ChildRole::Alias);
			for(uint32_t Idx = 0; !ts_node_is_null(Alias) && Idx < ts_node_named_child_count(Alias); ++Idx) {
				const TSNode Name = ts_node_named_child(Alias, Idx);
				AddBoolName(Name, 0, 0);
				for(uint32_t CaseIdx = 0; CaseIdx < ts_node_named_child_count(Node); ++CaseIdx) {
					if(
						const TSNode Case = ts_node_named_child(Node, CaseIdx);
						Is(Case, Core::Role::TypeCase) || Is(Case, Core::Role::DefaultCase)
					) AddBoolName(Name, GetStart(Case), GetEnd(Case));
				}
			}
		}
		// 終了
		return;
	};
	// 既知のノード数で直接予約し，共有メモリーの余剰チャンクを作らない
	const uint32_t NodeCount = HasBranches ? static_cast<uint32_t>(Nodes.size()) : ts_node_descendant_count(Root);
	Relations.Parents.Reserve(NodeCount);
	// 葉の列は此の訪問でだけ作り，個別のハッシュ要素と成長時の再確保を避ける
	if(Reading.HasLineSensitiveBoundary) Relations.LeafEnds.reserve(NodeCount);
	// 全ての枠をカーソルの訪問で上書きする為，読取前の零埋と未記録の枠の移動を行わない
	static_assert(std::is_trivially_default_constructible_v<ParsedChild>);
	static_assert(std::is_trivially_destructible_v<ParsedChild>);
	Relations.ChildData = std::make_unique_for_overwrite<ParsedChild[]>(NodeCount);
	ParsedChild *const ChildData = Relations.ChildData.get();
	Relations.Parents.RootId = Root.id;
	Relations.Parents.Children = {ChildData, NodeCount};
	if(Reading.HasPreprocMacros) Relations.HasMacroSubtree.resize(NodeCount);
	const uint32_t FieldCount = ts_language_field_count(Profile.GetLang().GetTreeSitterLang());
	for(TSFieldId Field = 1; Field <= FieldCount; ++Field) if(const uint64_t Bits = Profile.GetFieldBits(Field)) {
		Relations.SemanticFields.emplace_back(Field, Bits);
	}
	// 受理の事実も同じ世代の訪問で求め，判定の優先順は受理側に残す
	const bool HasAdmission = Reading.HasIndentBlocks || Reading.CanAcceptArrowOperand || Reading.CanAcceptContinuationComment ||
	Reading.CanAcceptStmtLineBreak || Reading.CanAcceptVerticalTabSpace || Reading.CanAcceptFormFeedSpace ||
	!Reading.AutomaticTerminators.empty();
	std::string Rejected;
	if(Reading.CanAcceptVerticalTabSpace) Rejected += '\v';
	if(Reading.CanAcceptFormFeedSpace) Rejected += '\f';
	std::vector<std::pair<uint32_t, uint32_t>> TerminatorHosts; // 文終端を置ける子の範囲
	uint32_t TokenEnd = 0, AllowedStart = 0, AllowedEnd = 0;
	bool CanEndToken = false;
	size_t AdmissionEnd = 0;
	bool IsInOuterText = Reading.HasOuterText; // 処理系が空白を拒まない地の文の中か
	// 入力の受理条件を記録する関数
	const auto RecordAdmission =
	[&](const TSNode Node, const Core::RoleSet &Roles, const uint32_t Count, const size_t Slot) -> void {
		// 入力の受理条件の記録
		if(
			Reading.HasIndentBlocks && !Relations.EmptyBlock && !ts_node_eq(Node, Root) && !GetLen(Node) &&
			Roles.test(static_cast<size_t>(Core::Role::LexicalBlock))
		) Relations.EmptyBlock = GetStart(Node);
		if(
			Reading.CanAcceptArrowOperand && !Relations.ArrowOperand && Roles.test(static_cast<size_t>(Core::Role::OperandHeadedAccess))
		) {
			if(const TSNode Object = ts_node_child(Node, 0); !ts_node_is_null(Object) && Is(Object, Core::Role::ArrowFunction)) {
				if(const TSNode Next = ts_node_child(Node, 1); !ts_node_is_null(Next)) {
					if(
						const uint32_t From = GetEnd(Object);
						std::string_view(data() + From, GetStart(Next) - From).find('\n') == std::string_view::npos
					) Relations.ArrowOperand = GetStart(Object);
				}
			}
		}
		// 自動の文終端の成立は，同じ前順の訪問でトークンと完結した子の境界から求める
		if(
			!Reading.AutomaticTerminators.empty() && !ts_node_eq(Node, Root) && !Roles.test(static_cast<size_t>(Core::Role::Comment)) &&
			GetStart(Node) >= TokenEnd
		) {
			const ParsedChild &Record = Relations.Children[Slot];
			const uint32_t Start = Record.GetStart(), End = Record.End;
			if(IsError(Node)) {
				// 範囲を限定したエラー領域は文境界の推測に使わず，既存の部分整形へ渡す
				TokenEnd = End;
				CanEndToken = false;
			} else {
				const NodeRelation &Parent = Relations.Parents.Records[Relations.Parents.Records[Record.Relation].Parent];
				const TSSymbol ParentSymbol =
				Parent.Parent == std::numeric_limits<uint32_t>::max() ? Relations.Root.Symbol : Relations.Children[Parent.Slot].Symbol;
				const AutomaticTerminatorReading Def = GetAutomaticTerminatorReading(Reading, Record.Symbol);
				while(!TerminatorHosts.empty() && TerminatorHosts.back().second <= Start) {
					AllowedStart = TerminatorHosts.back().first;
					AllowedEnd = TerminatorHosts.back().second;
					TerminatorHosts.pop_back();
				}
				const std::string_view Gap = std::string_view(*this).substr(TokenEnd, Start - TokenEnd);
				if(GetAutomaticTerminatorReading(Reading, ParentSymbol).IsHost && Record.IsNamed) {
					// パーサーが補った終端は木に現れない為，完結した前の文と，其の直後に区切も改行も無く始まる文を，１つの並びとして記録する
					if(CanEndToken && AllowedEnd == TokenEnd && Gap.find('\n') == std::string_view::npos) {
						if(!Relations.UnterminatedFollower) Relations.UnterminatedFollower = Start;
						std::vector<std::pair<uint32_t, uint32_t>> &Runs = Relations.UnterminatedRuns;
						// 前の文の内側の並びは，其の文と共に外側の並びへ含める
						while(!Runs.empty() && Runs.back().first > AllowedStart) Runs.pop_back();
						if(!Runs.empty() && Runs.back().second == AllowedEnd) Runs.back().second = End;
						else Runs.emplace_back(AllowedStart, End);
					}
					TerminatorHosts.emplace_back(Start, End);
				}
				if(Start != End && (!Count || Def.IsWholeToken)) {
					if(CanEndToken && AllowedEnd != TokenEnd && !Relations.RejectedTerminator) {
						const size_t Newline = Gap.find('\n');
						if(Newline != std::string_view::npos) Relations.RejectedTerminator = TokenEnd + static_cast<uint32_t>(Newline);
					}
					TokenEnd = End;
					CanEndToken = Def.IsToken;
				}
			}
		}
		// 本文を１トークンとして記録する為，本文以外のコンテナーと記録済の内部の終了
		// 文法がエラーとした，処理系が拒む空白だけの葉も，トークンの間の空白として読む
		if(
			Count && !Roles.test(static_cast<size_t>(Core::Role::LiteralContent)) || GetStart(Node) < AdmissionEnd ||
			!Rejected.empty() && IsError(Node) && GetView(Node).find_first_not_of(Rejected) == std::string_view::npos
		) return;
		if(Reading.CanAcceptStmtLineBreak && !ts_node_eq(Node, Root)) Relations.AdmissionLeaves.push_back(Slot);
		if(!Rejected.empty() && !IsInOuterText && !Relations.RejectedSpace) {
			const std::string_view Code = GetCodeText();
			const size_t Start = std::min<size_t>(GetStart(Node), Code.size());
			if(
				const size_t Pos =
				Start > AdmissionEnd ? Code.substr(AdmissionEnd, Start - AdmissionEnd).find_first_of(Rejected) : std::string_view::npos;
				Pos != std::string_view::npos
			) Relations.RejectedSpace = static_cast<uint32_t>(AdmissionEnd + Pos);
		}
		AdmissionEnd = std::max<size_t>(AdmissionEnd, GetEnd(Node));
		// 終了タグから次の開始タグ迄を地の文とする
		IsInOuterText = Roles.test(static_cast<size_t>(Core::Role::PhpEndTag)) ||
		IsInOuterText && !Roles.test(static_cast<size_t>(Core::Role::CodeOpeningTag));
		// 終了
		return;
	};
	// 値の受理判定の位置を記録し，内部を検査するかを返す関数
	// リテラルの長さ B に対し O(B)，其の他は O(1)
	// @param Node 根を除く前順の記録済の対象ノード
	// @param Roles 対象の文法の役割
	// @return 値の受理判定が子を検査する場合は真
	const auto ShouldInspectVal = [&](const ParsedChild &Node, const Core::RoleSet &Roles) -> bool {
		// 値の受理条件の確認
		if(
			!Reading.RejectedIdentifiers.empty() &&
			Profile.GetKindOf(ts_node_grammar_symbol(Node.Node)).Roles.test(static_cast<size_t>(Core::Role::IdentifierLeafLike))
		) {
			const uint32_t Start = Node.GetStart();
			const std::string_view Name(data() + Start, Node.End - Start);
			if(std::ranges::find(Reading.RejectedIdentifiers, Name) != Reading.RejectedIdentifiers.end()) {
				if(!Relations.RejectedVal) Relations.RejectedVal = Start;
				Relations.RejectedVals.push_back(Start);
			}
			// 名前の内部を検査しない事の返戻
			return false;
		}
		if(Reading.ShouldHaveFractionDigits && Roles.test(static_cast<size_t>(Core::Role::NumLiteral))) {
			const uint32_t Start = Node.GetStart();
			const std::string_view Text = Start < Node.End ? std::string_view(data() + Start, Node.End - Start) : std::string_view();
			if(
				const size_t Fraction = Text.find('.');
				Fraction != std::string_view::npos &&
				(Fraction + 1 == Text.size() || !std::isdigit(static_cast<unsigned char>(Text[Fraction + 1])))
			) {
				if(!Relations.RejectedVal) Relations.RejectedVal = Start + static_cast<uint32_t>(Fraction);
				Relations.RejectedVals.push_back(Start);
			}
			// 数値の内部を検査しない事の返戻
			return false;
		}
		// 文字列でないノードの子を検査する事の返戻
		if(!Reading.HasStrictStrEscapes || !Roles.test(static_cast<size_t>(Core::Role::QuotedStr))) return true;
		const uint32_t Start = Node.GetStart();
		const std::string_view Text = Start < Node.End ? std::string_view(data() + Start, Node.End - Start) : std::string_view();
		bool HasRejected = false;
		for(size_t Pos = 1; Pos + 1 < Text.size() && !HasRejected; ++Pos) {
			if(static_cast<unsigned char>(Text[Pos]) < 0X20) HasRejected = true; // JSON の文字列でエスケープが必要な制御文字の上限
			else if(Text[Pos] == '\\') {
				++Pos;
				if(Pos + 2 > Text.size()) HasRejected = true;
				else if(Text[Pos] == 'u') for(uint32_t Digit = 0; Digit < 4 && !HasRejected; ++Digit) {
					++Pos;
					HasRejected = Pos + 2 > Text.size() || !std::isxdigit(static_cast<unsigned char>(Text[Pos]));
				} else HasRejected = std::string_view("\"\\/bfnrt").find(Text[Pos]) == std::string_view::npos;
			}
			if(HasRejected) {
				if(!Relations.RejectedVal) Relations.RejectedVal = Start + static_cast<uint32_t>(Pos);
				Relations.RejectedVals.push_back(Start);
			}
		}
		// 文字列の内部を検査しない事の返戻
		return false;
	};
	const std::unordered_map<const void *, uint32_t> MovedCounts = MoveErrorComments();
	const bool HasMovedComments = !MovedCounts.empty();
	// 後のコメントを移した後の直接の子の数の取得関数
	const auto CountChildren = [&MovedCounts, HasMovedComments](const TSNode Node) -> uint32_t {
		if(HasMovedComments) {
			const std::unordered_map<const void *, uint32_t>::const_iterator Found = MovedCounts.find(Node.id);
			// 子の数が変わるノードの返戻
			if(Found != MovedCounts.end()) return Found->second;
		}
		// パーサーの木と同じ子の数の返戻
		return ts_node_child_count(Node);
	};
	const uint32_t RootCount = HasBranches ? Nodes.front().Count : CountChildren(Root);
	const TSSymbol RootSymbol = ts_node_symbol(Root);
	const Core::KindDef &RootKind = Profile.GetKindOf(RootSymbol);
	const Core::RoleSet &RootRoles = RootKind.Roles;
	Relations.Children = {ChildData, RootCount};
	const size_t RootRelation = Relations.Parents.Add(Root.id, NodeRelation{std::numeric_limits<uint32_t>::max(), 0, RootCount});
	RecordNameWork(RootRelation, RootSymbol, RootRoles);
	Relations.Root = {
		Root,
		0,
		RootSymbol,
		static_cast<uint32_t>(RootRelation),
		0,
		ts_node_end_byte(Root),
		ts_node_is_named(Root),
		ts_node_is_missing(Root),
		ts_node_has_error(Root),
		false
	};
	std::vector<Frame> Frames{
		{
			Root,
			{true, RootRoles.test(static_cast<size_t>(Core::Role::ModuleRule)), false, false},
			0,
			0,
			0,
			false,
			RootRelation,
			std::numeric_limits<size_t>::max(),
			RootKind
		}
	};
	std::vector<BoolScope> BoolScopes;
	if(HasBoolNames) {
		BoolScopes.emplace_back();
		BoolScopes.back().ScopeEnd = GetEnd(Root);
		PrepareBoolScope(Root, TSNode{}, RootRoles, BoolScopes.back());
	}
	if(HasRepairCandidates) RecordRepairCandidate(RootRelation, RootSymbol, RootRoles);
	RecordComment(Relations.Root, RootRoles, RootCount);
	if(HasAdmission) RecordAdmission(Root, RootRoles, RootCount, 0);
	Frames.back().IsCommentInterior = RootRoles.test(static_cast<size_t>(Core::Role::Comment));
	size_t SoftKeywordDepth = 0, ValDepth = 0; // 最外の型の別名の文の深さ（０は其の外側） // 値の検査が内部を除外する数値又は文字列の深さ
	uint32_t RootVals = 0; // 単一の値を要求する文法の根の直接子の数
	const bool HasValAdmission =
	!Reading.RejectedIdentifiers.empty() || Reading.HasStrictStrEscapes || Reading.ShouldHaveFractionDigits;
	const bool HasNativeErrors = Relations.Root.HasError;
	const bool HasBracketAdmission = Reading.CanAcceptContinuationComment || HasNativeErrors && !Reading.CanRecoveryRestructureDoc;
	// 子を読み終えたノードの記録を確定し，外側のノードへ戻る関数
	const auto FinishFrame = [&] -> void {
		// 子のコメントと宣言の確定
		if(!Frames.back().IsCommentInterior) FinishComment(Frames.back().Node);
		if(HasBoolNames) {
			RecordBoolNames(Frames.back().Node, Frames.back().Relation, BoolScopes.back());
			BoolScopes.pop_back();
		}
		// 完了した部分木のエラーを，同じ訪問の終了時に直接親へ継承
		if(
			(!Reading.RejectedSyntax.empty() || Relations.HasUnreadLeaves) && Frames.size() > 1 &&
			Relations.Children[Frames.back().Slot].HasError
		) {
			if(Frames.size() == 2) Relations.Root.HasError = true;
			else Relations.Children[Frames[Frames.size() - 2].Slot].HasError = true;
		}
		// 完了した部分木の前処理フラグを直接親へ継承
		if(Reading.HasPreprocMacros && Frames.size() > 2 && Relations.HasMacroSubtree[Frames.back().Slot]) {
			Relations.HasMacroSubtree[Frames[Frames.size() - 2].Slot] = true;
		}
		// 完了した子の宣言の要約を直接親へ１度だけ渡す
		if(HasNameSummary && Frames.size() > 1 && Relations.Parents.Records[Frames.back().Relation].HasNameWork) {
			Relations.Parents.Records[Frames[Frames.size() - 2].Relation].HasNameWork = true;
		}
		Frames.pop_back();
		// 終了
		return;
	};
	if(HeldCursor Cursor(Root); RootCount && (HasBranches || ts_tree_cursor_goto_first_child(&Cursor))) {
		for(bool IsDone = false; !IsDone;) {
			const size_t Next = Relations.Parents.Records.size();
			const TSNode Child = HasBranches ? Nodes[Next].Node : ts_tree_cursor_current_node(&Cursor);
			// 最後のコードで終えたエラーの後のコメントは，外側の並びの子とする
			if(HasMovedComments) while(Frames.back().Next == Relations.Parents.Records[Frames.back().Relation].Count) FinishFrame();
			Frame &Parent = Frames.back();
			// マクロのトークン列の中のドキュメントコメント（文法が記法のマーカーを名前付の子に分けるコメント）は，照合の前にドキュメントの属性へ置き換わる為，コメントでなく１つのトークンとする（整形仕様 2.1，5.6）
			const TSSymbol Native = ts_node_symbol(Child);
			const bool IsDocToken = Parent.IsInTokens && Profile.GetKindOf(Native).Roles.test(static_cast<size_t>(Core::Role::Comment)) &&
			ts_node_named_child_count(Child);
			if(IsDocToken) Relations.DocTokens.insert(Child.id);
			const TSSymbol Symbol = IsDocToken ? Profile.GetDocTokenSymbol() : Native;
			const Core::KindDef &Kind = Profile.GetKindOf(Symbol);
			const Core::RoleSet &Roles = Kind.Roles;
			// ノードの役割を判定する関数
			const auto Has = [&Roles](const Core::Role Wanted) -> bool {
				// 此の訪問で確定した種別の役割の返戻
				return Roles.test(static_cast<size_t>(Wanted));
			};
			// 親の役割を判定する関数
			const auto ParentHas = [&Parent](const Core::Role Wanted) -> bool {
				// 親を訪問した時に確定した種別の役割の返戻
				return Parent.Kind.Roles.test(static_cast<size_t>(Wanted));
			};
			const bool IsCommentInterior = Parent.IsCommentInterior;
			const uint32_t ChildCount = HasBranches ? Nodes[Next].Count : IsDocToken ? 0 : CountChildren(Child);
			const size_t Slot = Parent.Begin + Parent.Next++;
			// 子がフィールドを持ち得ない親では，隠れた祖先を辿る照会を省く（深い繰返の下で子毎に深さへ比例する為）
			// １生成規則の子数の上限を超える列は，親子の対応が変わらない場合に隠れた祖先の照会を共有する
			if(
				!HasBranches && Parent.Kind.CanHoldFields && Parent.Next == 1 &&
				Relations.Parents.Records[Parent.Relation].Count > std::numeric_limits<uint8_t>::max() && !MovedCounts.contains(Parent.Node.id)
			) {
				RecordChildFields(Parent.Node, ChildData + Parent.Begin);
				Parent.HasStoredFields = true;
			}
			const TSFieldId Field = HasBranches ?
			Nodes[Next].Field :
			Parent.HasStoredFields ? ChildData[Slot].Field : Parent.Kind.CanHoldFields ? ts_tree_cursor_current_field_id(&Cursor) : 0;
			if(Field) Relations.Parents.Records[Parent.Relation].HasInnerFields = true;
			Relations.Children[Slot] = {
				Child,
				Field,
				Symbol,
				0,
				Field ? Profile.GetFieldBits(Field) : 0,
				IsDocToken ? GetCommentRangeOf(Child).second : GetEnd(Child),
				ts_node_is_named(Child),
				IsMissing(Child),
				HasNativeErrors && ts_node_has_error(Child) || !Reading.RejectedSyntax.empty() && Has(Core::Role::Error) && !Parent.Ctx.IsInUrl,
				false
			};
			// パーサーがマーカーを付けない幅０の名前の葉は欠落と同じエラーとして祖先へ渡す（整形仕様 5.3）
			if(Relations.Children[Slot].IsMissing && !ts_node_is_missing(Child)) {
				Relations.Children[Slot].HasError = true;
				Relations.HasUnreadLeaves = true;
			}
			// 記録で確定するエラーを持つ木か（方言のエラー又は幅０の名前の葉）
			const bool HasRecordedErrors = !Reading.RejectedSyntax.empty() || Relations.HasUnreadLeaves;
			const size_t Begin = Relations.Children.size();
			Relations.Children = {ChildData, Begin + ChildCount};
			const size_t ChildRelation = Relations.Parents.Add(
				Child.id,
				NodeRelation{static_cast<uint32_t>(Parent.Relation), static_cast<uint32_t>(Begin), ChildCount, static_cast<uint32_t>(Slot)}
			);
			Relations.Children[Slot].Relation = static_cast<uint32_t>(ChildRelation);
			// 文の並びに独立して現れる前置属性は，空の文を挟んで後続の文へ付けれない
			// 属性と対象の文を包む構文の内側は，此の兄弟間の判定に含めない
			if(!IsCommentInterior && (ParentHas(Core::Role::DeclSeq) || ParentHas(Core::Role::StmtHost)) && !Has(Core::Role::Comment)) {
				if(Has(Core::Role::AttachPrefix)) {
					if(Parent.UnboundPrefix == std::numeric_limits<uint32_t>::max()) Parent.UnboundPrefix = Relations.Children[Slot].GetStart();
				} else {
					if(Has(Core::Role::EmptyStmt) && Parent.UnboundPrefix != std::numeric_limits<uint32_t>::max()) {
						Relations.UnboundPrefixes.emplace_back(Parent.UnboundPrefix, Relations.Children[Slot].End);
					}
					Parent.UnboundPrefix = std::numeric_limits<uint32_t>::max();
				}
			}
			RecordNameWork(ChildRelation, Symbol, Roles);
			if(
				Relations.Children[Slot].IsNamed && !Has(Core::Role::Comment) &&
				Relations.Parents.Records[Parent.Relation].FirstNamedSlot == std::numeric_limits<uint32_t>::max()
			) Relations.Parents.Records[Parent.Relation].FirstNamedSlot = static_cast<uint32_t>(Slot);
			if(Reading.HasSingleRootVal && Frames.size() == 1 && Relations.Children[Slot].IsNamed && !Has(Core::Role::Comment)) {
				if(++RootVals == 2) Relations.ExtraRootVal = Relations.Children[Slot].GetStart();
			}
			// 処理系が最上位に認めない空の文は，最初の位置を拒む構文として記録する（保護の範囲は受理検査が連なり毎に決める）
			if(Reading.CanAcceptRootEmptyStmt && !Relations.RejectedVal && Frames.size() == 1 && Has(Core::Role::EmptyStmt)) {
				Relations.RejectedVal = Relations.Children[Slot].GetStart();
			}
			if(HasValAdmission) {
				if(Frames.size() <= ValDepth) ValDepth = 0;
				if(!ValDepth && !ShouldInspectVal(Relations.Children[Slot], Roles)) ValDepth = Frames.size();
			}
			if(HasBracketAdmission) {
				if(Has(Core::Role::OpeningBraceToken) || Has(Core::Role::OpeningBracketToken) || Has(Core::Role::OpeningParenToken)) {
					++Relations.OpenDepth;
				} else if(Has(Core::Role::ClosingBraceToken) || Has(Core::Role::ClosingParenToken) || Has(Core::Role::ClosingSquareToken)) {
					--Relations.OpenDepth;
				}
			}
			if(HasRepairCandidates) RecordRepairCandidate(ChildRelation, Symbol, Roles);
			if(!IsCommentInterior) RecordComment(Relations.Children[Slot], Roles, ChildCount);
			if(Reading.HasPreprocMacros && (Has(Core::Role::Preproc) || Has(Core::Role::ImportDeclNode))) {
				Relations.HasMacroCandidates = true;
				Relations.HasMacroSubtree[Slot] = true;
				if(Frames.size() > 1) Relations.HasMacroSubtree[Parent.Slot] = true;
			}
			if(
				HasBoolNames && (
					GetLen(Child) == GetRules().GetSpelling(Core::Word::True).size() ||
					GetLen(Child) == GetRules().GetSpelling(Core::Word::False).size()
				)
			) {
				if(
					const std::string_view Text = GetView(Child);
					GetProfile().IsSpelling(Text, Core::Word::True) || GetProfile().IsSpelling(Text, Core::Word::False)
				) {
					if(BoolScopes.back().ShouldCollect && !Has(Core::Role::FieldName)) {
						uint32_t NativeIdx = static_cast<uint32_t>(Parent.Next - 1); // パーサーの木での子の番号（内側のエラーから移したコメントを数えない）
						if(HasMovedComments) while(ts_node_child(Parent.Node, NativeIdx).id != Child.id) --NativeIdx;
						// 最内のフィールドと外側のフィールドを取り違えず，遮蔽候補だけの名前の役割を照会する
						if(
							const char *const NameField = ts_node_field_name_for_child(Parent.Node, NativeIdx);
							NameField && Profile.GetChildRoleOf(std::string_view(NameField)) == Core::ChildRole::Name
						) AddBoolName(Child, BoolScopes.back().NameStart, BoolScopes.back().NameEnd);
					}
				}
			}
			if(
				HasDeclCandidates && (
					Has(Core::Role::PotentialExprDecl) || Has(Core::Role::ParamDecl) || Has(Core::Role::GenericFunction) ||
					Has(Core::Role::TemplateInstantiationType) && ParentHas(Core::Role::QualifiedIdentifier) || Has(Core::Role::CastExpr) ||
					Has(Core::Role::SizeofExpr) || CanReadParenthesized && (Has(Core::Role::ExprStmt) || Has(Core::Role::InitHeader)) ||
					(Has(Core::Role::BinaryOperation) || Has(Core::Role::ConditionalExpr) || Has(Core::Role::AssignmentOperation)) &&
					ParentHas(Core::Role::AngleBracketList)
				)
			) Relations.DeclCandidates.push_back(static_cast<uint32_t>(ChildRelation));
			if(HasDeclCandidates && Has(Core::Role::FunctionDeclarator)) {
				Relations.FunctionDeclarators.push_back(static_cast<uint32_t>(ChildRelation));
			}
			if(Reading.CanMisreadSoftKeywordCalls) {
				if(Frames.size() <= SoftKeywordDepth) SoftKeywordDepth = 0;
				if(!SoftKeywordDepth && Has(Core::Role::TypeAlias)) {
					Relations.SoftKeywordCandidates.push_back(static_cast<uint32_t>(ChildRelation));
					SoftKeywordDepth = Frames.size();
				}
			}
			if(
				Reading.ShouldRequireFunctionDeclarator &&
				(Has(Core::Role::FunctionDef) || Has(Core::Role::VarDeclStmt) || Has(Core::Role::FieldDef))
			) Relations.FunctionDefCandidates.push_back(static_cast<uint32_t>(ChildRelation));
			// 括弧の外では継続先のコメントの後の改行が論理行を終える為，文の途中では受理しない
			if(
				Reading.CanAcceptContinuationComment && !Relations.ContinuationComment && !Relations.OpenDepth &&
				Has(Core::Role::LineContinuation) && !ParentHas(Core::Role::IndentContainer)
			) if(const TSNode Next = ts_node_next_sibling(Child); !ts_node_is_null(Next) && Is(Next, Core::Role::Comment)) {
				Relations.ContinuationComment = GetStart(Next);
			}
			if(HasAdmission) RecordAdmission(Child, Roles, ChildCount, Slot);
			if(Reading.HasLineSensitiveBoundary && !ChildCount && Relations.Children[Slot].GetStart() < Relations.Children[Slot].End) {
				Relations.LeafEnds.push_back(static_cast<uint32_t>(Slot));
			}
			ReadingCtx Ctx = Parent.Ctx;
			if(HasScopedErrors) {
				if(!Ctx.IsInModule && Ctx.CanReachModule) {
					if(Has(Core::Role::ModuleRule)) Ctx.IsInModule = true;
					else if(!Has(Core::Role::Error)) Ctx.CanReachModule = false;
				}
				if(Ctx.IsInModule && Has(Core::Role::Error)) {
					Ctx.HasClause = Ctx.HasClause || IsModuleClause(Child);
					if(Ctx.HasClause) Relations.ModuleErrors.insert(Child.id);
				}
				Ctx.IsInUrl = Ctx.IsInUrl || IsCssUrlArgs(Child);
				if(
					const bool IsMissingUrl = Ctx.IsInUrl && Relations.Children[Slot].IsMissing && Has(Core::Role::NestingSelector);
					IsMissingUrl
				) Relations.UrlValErrors.insert(Child.id);
				if(!Reading.RejectedSyntax.empty() && Ctx.IsInUrl && Has(Core::Role::Error) && !ts_node_is_error(Child)) {
					Relations.UrlValErrors.insert(Child.id);
				}
			}
			// ブロックと根の直接子を保護単位とし，内側の補間へ同じ所有者を継ぐ
			size_t ErrorOwner = Parent.ErrorOwner;
			if(!Reading.RejectedSyntax.empty()) {
				if(Parent.Relation == RootRelation || ParentHas(Core::Role::StmtHost)) ErrorOwner = Slot;
				if(
					Has(Core::Role::Error) && !ts_node_is_error(Child) && !Ctx.IsInUrl && !IsCommentInterior &&
					ErrorOwner != std::numeric_limits<size_t>::max()
				) Relations.Children[ErrorOwner].IsProtectedError = true;
			}
			const bool ShouldDescend = ChildCount && (HasBranches || ts_tree_cursor_goto_first_child(&Cursor));
			// 葉の方言のエラーは，此の訪問で直接親へ１度だけ渡す
			if(HasRecordedErrors && !ShouldDescend && Relations.Children[Slot].HasError) {
				if(Frames.size() == 1) Relations.Root.HasError = true;
				else Relations.Children[Parent.Slot].HasError = true;
			}
			if(HasBoolNames) {
				BoolScope Bools = BoolScopes.back();
				Bools.ShouldCollect = Bools.ShouldCollect && Relations.Children[Slot].IsNamed;
				PrepareBoolScope(Child, Parent.Node, Roles, Bools);
				if(ShouldDescend) BoolScopes.push_back(Bools);
				else RecordBoolNames(Child, ChildRelation, Bools);
			}
			if(ShouldDescend) {
				Frames.push_back(
					{
						Child,
						Ctx,
						Begin,
						0,
						Slot,
						IsCommentInterior || Has(Core::Role::Comment),
						ChildRelation,
						ErrorOwner,
						Kind,
						Parent.IsInTokens || Has(Core::Role::PreservedTokenSeq)
					}
				);
				continue;
			}
			if constexpr(HasBranches) {
				// 合流後の子を読み終えた親から順に抜ける
				while(!Frames.empty() && Frames.back().Next == Relations.Parents.Records[Frames.back().Relation].Count) FinishFrame();
				IsDone = Frames.empty();
				continue;
			}
			// 子を全て外側へ移したエラーの中のコメントへの降下
			if(HasMovedComments && !ChildCount && Relations.ErrorEnds.contains(Child.id) && ts_tree_cursor_goto_first_child(&Cursor)) {
				continue;
			}
			while(!ts_tree_cursor_goto_next_sibling(&Cursor)) {
				if(!ts_tree_cursor_goto_parent(&Cursor)) {
					IsDone = true;
					break;
				}
				// 後のコメントの前で終えたエラーでは，終わりの処理を繰り返さない
				if(!HasMovedComments || ts_node_eq(ts_tree_cursor_current_node(&Cursor), Frames.back().Node)) FinishFrame();
			}
		}
	}
	// 演算子のフィールドの子を持つ親の被演算子のフィールドと，文の並びの直下を占める記号のトークンは，パーサーの読みを確かめれない葉として記録する（整形仕様 2.1，5.4）
	// パーサーのエラーのフラグへは含めない（入力側の読直は其のフラグで修復の対象を選び，読直が直す誤読を修復の前に除かない為）
	// フィールドは隠れた規則の内側の物も含めてパーサーのフィールドの照会で求める
	const uint64_t OperatorBits =
	Profile.GetFieldBits(Core::ChildRole::Operator) | Profile.GetFieldBits(Core::ChildRole::OperatorField);
	if(OperatorBits) {
		const auto IsLeafToken = [&Relations](const ParsedChild &Part) -> bool {
			// 子を持たない記号のトークンかの返戻
			return !Part.IsNamed && !Relations.Parents.Records[Part.Relation].Count;
		};
		// 演算の記号の字だけから成る綴りのトークンの記録（語・括弧・区切の記号は，パーサーの読みを疑わない）
		const auto RecordUnread = [this, &Relations, &IsLeafToken](const ParsedChild &Part) -> void {
			// 子を持たない記号のトークンでない子の終了
			if(!IsLeafToken(Part)) return;
			const std::string_view Spelling = GetView(Part.Node);
			if(
				!Spelling.empty() && Spelling.find_first_not_of("!%&*+-/<=>?^|~") == std::string_view::npos &&
				Relations.UnreadOperands.insert(Part.GetStart()).second
			) Relations.HasUnreadLeaves = true;
			// 終了
			return;
		};
		for(size_t Owner = 0; Owner < Relations.Parents.Records.size(); ++Owner) {
			const NodeRelation &Record = Relations.Parents.Records[Owner];
			// 照合する子を持たないノードの読飛し
			if(!Record.Count) continue;
			const std::span<ParsedChild> Parts = Relations.Children.subspan(Record.Begin, Record.Count);
			const ParsedChild &Parent = Owner == RootRelation ? Relations.Root : Relations.Children[Record.Slot];
			const Core::KindDef &Kind = Profile.GetKindOf(Parent.Symbol);
			if(Kind.Roles.test(static_cast<size_t>(Core::Role::StmtHost))) {
				for(const ParsedChild &Part : Parts) {
					// 文法が葉を包む別名の記号（Swift の `?`）は，包まれた葉を記録する（被演算子の位置の別名は正しい式の後置の記号の為に含めない）
					const NodeRelation &Token = Relations.Parents.Records[Part.Relation];
					RecordUnread(!Part.IsNamed && Token.Count == 1 ? Relations.Children[Token.Begin] : Part);
				}
				continue;
			}
			// 言語仕様は型の合成の先頭の記号を型の始まりにだけ認める為，型の演算の先頭でない被演算子の位置で，親の要する強さを超えない合成が持つ先頭の記号を記録する
			if(const Core::TypeBindingDef &Outer = Kind.TypeBinding; Outer.HasOperand && !Outer.IsIndex) {
				for(size_t Idx = 1; Idx < Parts.size(); ++Idx) {
					if(
						Is(Parts[Idx].Node, Core::Role::TypeCombination) &&
						Profile.GetKindOf(GetSymbol(Parts[Idx].Node)).TypeBinding.Precedence <= Outer.OperandPrecedence
					) RecordUnread(Relations.Children[Relations.Parents.Records[Parts[Idx].Relation].Begin]);
				}
			}
			// 被演算子のフィールドの記号のトークンは演算子のトークンと隣り合う為，子を持たない記号のトークンが隣り合わない親は調べない
			if(
				std::ranges::adjacent_find(
					Parts,
					[&IsLeafToken](const ParsedChild &Left, const ParsedChild &Right) -> bool {
						// 隣り合う記号のトークンかの返戻
						return IsLeafToken(Left) && IsLeafToken(Right);
					}
				) == Parts.end()
			) continue;
			// 子毎のフィールドの役割（カーソルの最内のフィールドと，隠れた規則の内側の物を含むパーサーのフィールドの照会の和）
			std::vector<uint64_t> Bits(Parts.size());
			for(size_t Idx = 0; Idx < Parts.size(); ++Idx) Bits[Idx] = Parts[Idx].Fields;
			for(const std::pair<TSFieldId, uint64_t> &Field : Relations.SemanticFields) {
				if(const TSNode Child = ts_node_child_by_field_id(Parent.Node, Field.first); !ts_node_is_null(Child)) {
					for(size_t Idx = 0; Idx < Parts.size(); ++Idx) if(Parts[Idx].Node.id == Child.id) Bits[Idx] |= Field.second;
				}
			}
			if(
				std::ranges::none_of(
					Bits,
					[OperatorBits](const uint64_t Part) -> bool {
						// 演算子のフィールドの子かの返戻
						return Part & OperatorBits;
					}
				)
			) continue;
			for(size_t Idx = 0; Idx < Parts.size(); ++Idx) if(Bits[Idx] & ~OperatorBits) RecordUnread(Parts[Idx]);
		}
	}
	if(HasBoolNames && !RootCount) RecordBoolNames(Root, RootRelation, BoolScopes.front());
	// ネストした遮蔽の範囲を統合し，使用位置を二分探索で照会する
	if(HasBoolNames) for(std::vector<std::pair<uint32_t, uint32_t>> &Ranges : BoolShadows) {
		std::ranges::sort(Ranges);
		size_t Count = 0;
		for(const std::pair<uint32_t, uint32_t> &Range : Ranges) {
			if(Count && Range.first <= Ranges[Count - 1].second) {
				Ranges[Count - 1].second = std::max(Ranges[Count - 1].second, Range.second);
			} else Ranges[Count++] = Range;
		}
		Ranges.resize(Count);
	}
	if(!Rejected.empty() && !IsInOuterText && !Relations.RejectedSpace) {
		if(const std::string_view Code = GetCodeText(); AdmissionEnd < Code.size()) {
			if(const size_t Pos = Code.substr(AdmissionEnd).find_first_of(Rejected); Pos != std::string_view::npos) {
				Relations.RejectedSpace = static_cast<uint32_t>(AdmissionEnd + Pos);
			}
		}
	}
	if(size() > PrevEnd) AddGap(static_cast<uint32_t>(size()));
	Syntax.HasParents = Syntax.HasCommentNodes = true;
	// 終了
	return;
}

template void ParsedTree::RecordRelations<true>(const std::span<const BranchNode> Nodes) const; // 条件の木を合流する場合の実体化

/**
 * 投影前に隠れた外側のフィールドと最初の子を確定する関数
 * カーソルの最内のフィールドへ外側の役割を加え，後の照会には変更しない表を返す
 * 親の生成規則が割り当てないフィールドの照会は常に空を返す為，親の記号の生成規則が割り当て得るフィールドだけを照会する
 * 親の記号が割り当て得るフィールド数 F，親子表の費用 R に対し初回平均 O(F + Q + R)，補完済なら平均 O(1)（パーサーのフィールド照会の総費用 Q）
 * @param Node 投影する親
 * @param Relation 同じ木で取得済の記録番号（無ければ識別子で探す）
 * @throws std::out_of_range 記録番号が親子表の範囲外か，言語が生成したフィールドの表の範囲外の場合
 * @throws std::bad_alloc 親子表又は最初の子の表を確保出来ない場合
 * @throws std::length_error 表の要素数が上限を超える場合
 */
void ParsedTree::PrepareChildFields(const TSNode Node, const size_t Relation) const {
	// 空のノードの終了
	if(ts_node_is_null(Node)) return;
	RecordNodeRelations();
	NodeRelations &Relations = *Syntax.Relations;
	NodeRelation *const Found =
	Relation == std::string::npos ? Relations.Parents.Find(Node.id) : &Relations.Parents.Records.at(Relation);
	// 此の木に属さないノードと補完済の親の終了
	if(!Found || Found->HasFieldsReady) return;
	NodeRelation &Parent = *Found;
	const size_t ParentRelation = static_cast<size_t>(Found - Relations.Parents.Records.data());
	// 最内のフィールドが無い親は，外側のフィールドも補わない
	if(Parent.HasInnerFields) {
		if(Relations.FirstFields.size() > std::numeric_limits<uint32_t>::max()) throw std::length_error("field index exceeds capacity");
		Parent.FieldsBegin = static_cast<uint32_t>(Relations.FirstFields.size());
		for(const TSFieldId Field : GetProfile().GetFieldsOfSymbol(ts_node_grammar_symbol(Node))) {
			// 中核の役割を持たないフィールドの除外
			const uint64_t Bits = GetProfile().GetFieldBits(Field);
			if(!Bits) continue;
			const TSNode First = ts_node_child_by_field_id(Node, Field);
			if(ts_node_is_null(First)) continue;
			// 短い直接子列は既知の格納先で照合し，隠れた子孫と長い子列だけ識別子の表を引く
			const NodeRelation *Child = nullptr;
			if(Parent.Count < 9) for(const ParsedChild &Part : GetChildrenAt(ParentRelation)) if(Part.Node.id == First.id) { // ８子以下は短い列として直接探索する
				Child = &Relations.Parents.Records[Part.Relation];
				break;
			}
			if(!Child) Child = Relations.Parents.Find(First.id);
			const TSNode Stored = Child ? GetNodeAt(static_cast<size_t>(Child - Relations.Parents.Records.data())).Node : TSNode{};
			if(const bool IsStored = Child && First.tree == Stored.tree && std::ranges::equal(First.context, Stored.context); IsStored) {
				Relations.FirstFields.push_back({Field, true, static_cast<uint32_t>(Child - Relations.Parents.Records.data())});
			} else {
				if(Relations.FieldNodes.size() > std::numeric_limits<uint32_t>::max() - 1) {
					throw std::length_error("parser field nodes exceed their index range");
				}
				Relations.FirstFields.push_back({Field, false, static_cast<uint32_t>(Relations.FieldNodes.size())});
				Relations.FieldNodes.push_back(First);
			}
			if(Child && Child->Parent == ParentRelation && Node.tree == Syntax.CachedRoot.tree) {
				Relations.Children[Child->Slot].Fields |= Bits;
			}
		}
		Parent.FieldsCount = static_cast<uint16_t>(Relations.FirstFields.size() - Parent.FieldsBegin);
		Parent.HasFieldsReady = true;
	}
	// 終了
	return;
}

/**
 * 区間の列を世代の共有メモリーへ置く生成関数
 * O(1), 要素は最初の束縛の追加で確保する
 * @param Storage 列の破棄迄生存する共有メモリー
 */
ParsedTree::NameIndex::NameIndex(std::pmr::memory_resource *const Storage) : Bindings(Storage), MaxEnds(Storage) {}

/**
 * 使用位置で有効な最寄の区間の取得関数
 * 区間数 D に対し O(log(D + 1))
 * @param Use 使用位置
 * @param ValidUntil 結果が変わり得る次の位置の最小値（不要なら無）
 * @return 使用位置より前で有効な最寄の区間，無ければ無
 */
const ParsedTree::NameBinding *ParsedTree::NameIndex::Find(const uint32_t Use, uint32_t *const ValidUntil) const {
	// 区間の木を持たない単一の束縛の，位置と終端の直接照合
	if(Capacity == 1) {
		// 束縛の無い範囲の返戻
		if(Bindings.empty()) return nullptr;
		// 使用位置より後の宣言の返戻
		if(Bindings.front().Pos >= Use) {
			if(ValidUntil && Bindings.front().Pos != std::numeric_limits<uint32_t>::max()) {
				*ValidUntil = std::min(*ValidUntil, Bindings.front().Pos + 1);
			}
			// 使用位置では未だ有効でない宣言の返戻
			return nullptr;
		}
		// 使用位置より前に終了した束縛の返戻
		if(Use >= Bindings.front().End) return nullptr;
		if(ValidUntil) *ValidUntil = std::min(*ValidUntil, Bindings.front().End);
		// 使用位置を含む単一の束縛の返戻
		return &Bindings.front();
	}
	const std::pmr::vector<NameBinding>::const_iterator After = std::lower_bound(
		Bindings.begin(),
		Bindings.end(),
		Use,
		[](const NameBinding &Decl, const uint32_t Pos) -> bool {
			// 使用位置より前の宣言かの返戻
			return Decl.Pos < Pos;
		}
	);
	if(ValidUntil && After != Bindings.end()) if(After->Pos != std::numeric_limits<uint32_t>::max()) {
		*ValidUntil = std::min(*ValidUntil, After->Pos + 1);
	}
	// 使用位置より前の列を右から区間単位で調べ，終了済の区間全体を飛ばす
	for(
		size_t Begin = Capacity, End = Capacity + static_cast<size_t>(After - Bindings.begin());
		Begin < End;
		Begin >>= 1, End >>= 1
	) {
		size_t Idx = End & 1 ? --End : Begin & 1 ? Begin++ : 0;
		if(!Idx || MaxEnds[Idx] <= Use) continue;
		while(Idx < Capacity) {
			Idx <<= 1;
			if(MaxEnds[Idx | 1] > Use) Idx |= 1;
		}
		// 使用位置より前で有効な最も右の束縛
		const NameBinding &Binding = Bindings[Idx - Capacity];
		if(ValidUntil) *ValidUntil = std::min(*ValidUntil, Binding.End);
		// 最も右の束縛の返戻
		return &Binding;
	}
	// 使用位置で有効な宣言が無い事の返戻
	return nullptr;
}

/**
 * 同名の宣言と有効範囲の区間インデックスの追加関数
 * 同名の宣言数 D に対し償却 O(log(D + 1))，追加領域 O(D)
 * @param Binding 位置順に追加する宣言
 * @throws std::bad_alloc 束縛と区間のメモリーを確保出来ない場合
 * @throws std::length_error 記録の要素数の上限を超える場合
 */
void ParsedTree::NameIndex::Add(const NameBinding &Binding) {
	// 最大終端の表を確保しない最初の束縛の追加
	if(Bindings.empty()) {
		Bindings.push_back(Binding);
		// 単一の束縛の登録の終了
		return;
	}
	// 容量を倍増し，既存の葉から区間の最大値を１度組み立てる
	if(Bindings.size() == Capacity) {
		// 容量と区間の要素数のシフト前の上限検査
		if(Capacity > MaxEnds.max_size() >> 2) throw std::length_error("binding index exceeds the element limit");
		Capacity <<= 1;
		MaxEnds.assign(Capacity << 1, 0);
		for(size_t Idx = 0; Idx < Bindings.size(); ++Idx) MaxEnds[Capacity + Idx] = Bindings[Idx].End;
		for(size_t Idx = Capacity; --Idx;) MaxEnds[Idx] = std::max(MaxEnds[Idx << 1], MaxEnds[Idx << 1 | 1]);
	}
	size_t Idx = Capacity + Bindings.size();
	Bindings.push_back(Binding);
	MaxEnds[Idx] = Binding.End;
	// 追加した葉の経路だけを更新する
	while(Idx >>= 1) MaxEnds[Idx] = std::max(MaxEnds[Idx << 1], MaxEnds[Idx << 1 | 1]);
	// 終了
	return;
}

/**
 * ２つの所属の最も近い共通の外側の取得関数
 * 所属の深さ H に対し O(H)
 * @param Left 第１の所属
 * @param Right 第２の所属
 * @return 共通の外側の所属
 */
size_t ParsedTree::GetCommonNameScope(size_t Left, size_t Right) const {
	// ２つの所属の深さの照合
	while(NameData->Bindings[Left].Depth > NameData->Bindings[Right].Depth) Left = NameData->Bindings[Left].Parent;
	while(NameData->Bindings[Right].Depth > NameData->Bindings[Left].Depth) Right = NameData->Bindings[Right].Parent;
	while(Left != Right) {
		Left = NameData->Bindings[Left].Parent;
		Right = NameData->Bindings[Right].Parent;
	}
	// 最も近い共通の外側の返戻
	return Left;
}

/**
 * 導入辺の追加と，此の所属へ達する経路だけへの差分の登録関数
 * 影響する所有者数 S，照合する区間数 R に対し平均 O(S log(R + 1) + R)
 * @param Owner 導入を置く所属
 * @param Import 新たな導入先と有効範囲
 * @throws std::bad_alloc 導入辺又は差分のメモリーを確保出来ない場合
 * @throws std::length_error 導入辺又は差分の要素数上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 */
void ParsedTree::AddNameImport(const size_t Owner, const NameBinding &Import) const {
	// 自身への導入又は空の有効範囲なら登録しない事の返戻
	if(Import.Namespace == Owner || Import.Pos >= Import.End) return;
	NamespaceBindings &Scope = NameData->Bindings[Owner];
	if(Import.Namespace == std::string::npos) {
		Scope.UnknownImports.Add(Import);
		NameData->HasUnknownImports = true;
	} else Scope.Imports.push_back(Import);
	if(Scope.HasRoutes) Scope.PendingRoutes.push_back(Import);
	// 構築済の経路が此の所属へ達する範囲だけへ，追加した辺を伝播する
	for(const size_t User : Scope.RouteUsers) {
		NamespaceBindings &Reader = NameData->Bindings[User];
		const std::map<uint32_t, uint32_t> &Windows = Reader.RouteWindows.at(Owner);
		std::map<uint32_t, uint32_t>::const_iterator Next = Windows.upper_bound(Import.Pos);
		if(Next != Windows.begin()) --Next;
		for(; Next != Windows.end() && Next->first < Import.End; ++Next) {
			if(Next->second <= Import.Pos) continue;
			Reader.PendingRoutes.push_back(
				{std::max(Import.Pos, Next->first), std::min(Import.End, Next->second), false, Import.Namespace}
			);
		}
	}
	// 終了
	return;
}

/**
 * 所属毎に共有する導入先と有効範囲の差分の反映関数
 * 追加経路区間数 R，影響する導入辺数 E，所属の深さ H に対し平均 O((E + R) log(E + R + 1) + RH)
 * @param Scope 探索を開始する所属
 * @throws std::bad_alloc 導入先と作業列のメモリーを確保出来ない場合
 * @throws std::length_error 作業列の要素数上限を超える場合
 */
void ParsedTree::BuildNameRoutes(const size_t Scope) const {
	// 共有した導入経路の確認
	const NamespaceBindings &Owner = NameData->Bindings[Scope];
	// 確定した経路を読む場合の終了
	if(Owner.HasRoutes && Owner.PendingRoutes.empty()) return;
	if(!Owner.HasRoutes) {
		for(const NameBinding &Import : Owner.Imports) Owner.PendingRoutes.push_back(Import);
		for(const NameBinding &Import : Owner.UnknownImports.Bindings) Owner.PendingRoutes.push_back(Import);
		Owner.HasRoutes = true;
	}
	std::vector<NameBinding> &Pending = Owner.PendingRoutes;
	// 早い開始と長い終端を先に伝播し，既に覆った経路を再走査しない
	const auto IsLater = [](const NameBinding &Left, const NameBinding &Right) -> bool {
		// 遅い開始又は同じ開始で短い終端かの返戻
		return Left.Pos > Right.Pos || Left.Pos == Right.Pos && Left.End < Right.End;
	};
	std::make_heap(Pending.begin(), Pending.end(), IsLater);
	while(!Pending.empty()) {
		std::pop_heap(Pending.begin(), Pending.end(), IsLater);
		const NameBinding Route = Pending.back();
		Pending.pop_back();
		if(Route.Namespace == Scope || Route.Pos >= Route.End) continue;
		const auto [Found, Added] = Owner.RouteWindows.try_emplace(Route.Namespace);
		std::map<uint32_t, uint32_t> &Windows = Found->second;
		std::map<uint32_t, uint32_t>::iterator NextWindow = Windows.upper_bound(Route.Pos);
		const std::map<uint32_t, uint32_t>::iterator Before = NextWindow == Windows.begin() ? Windows.end() : std::prev(NextWindow);
		if(Before != Windows.end() && Route.End <= Before->second) continue;
		// 区間の合併は被覆判定だけへ使い，位置順の探索インデックスは差分だけを追加する
		uint32_t Start = Route.Pos, End = Route.End;
		if(Before != Windows.end() && Start <= Before->second) {
			Start = Before->first;
			NextWindow = Windows.erase(Before);
		}
		while(NextWindow != Windows.end() && NextWindow->first <= End) {
			End = std::max(End, NextWindow->second);
			NextWindow = Windows.erase(NextWindow);
		}
		Windows.emplace(Start, End);
		NameBinding Export = Route;
		Export.Target = Route.Namespace == std::string::npos || Owner.IsClass ? Scope : GetCommonNameScope(Scope, Route.Namespace);
		NameIndex &Index = Route.Namespace == std::string::npos ?
		Owner.UnknownRoutes :
		Owner.Routes.try_emplace(Route.Namespace, &NameData->Texts.Storage).first->second;
		Index.Add(Export);
		if(Route.Namespace == std::string::npos) continue;
		if(Added) NameData->Bindings[Route.Namespace].RouteUsers.push_back(Scope);
		for(const NameBinding &Next : NameData->Bindings[Route.Namespace].Imports) {
			Pending.push_back({std::max(Route.Pos, Next.Pos), std::min(Route.End, Next.End), false, Next.Namespace});
			std::push_heap(Pending.begin(), Pending.end(), IsLater);
		}
		for(const NameBinding &Next : NameData->Bindings[Route.Namespace].UnknownImports.Bindings) {
			Pending.push_back({std::max(Route.Pos, Next.Pos), std::min(Route.End, Next.End), false, std::string::npos});
			std::push_heap(Pending.begin(), Pending.end(), IsLater);
		}
	}
	// 終了
	return;
}

/**
 * 所属内の直接の宣言と導入した名前の解決関数
 * 名前長 N，導入先数 R，同名の所属数 S，同名の宣言数 D に対し，経路構築後は平均 O(N + min(R, S)(N + log(D + R + 1)))
 * @param Scope 探索する所属
 * @param Name 名前
 * @param Use 使用位置
 * @param ShouldUseMembersOnly 限定名としてメンバーだけを調べるか
 * @param Tier 任意の非限定名の探索階層の格納先
 * @param ValidUntil 結果が変わり得る次の位置の最小値（不要なら無）
 * @return 有効な束縛，曖昧なら未確定の束縛，無ければ無
 * @throws std::bad_alloc 導入経路のメモリーを確保出来ない場合
 * @throws std::length_error 導入経路の要素数上限を超える場合
 */
const ParsedTree::NameBinding *ParsedTree::GetScopeBinding(
	const size_t Scope,
	const std::string_view Name,
	const uint32_t Use,
	const bool ShouldUseMembersOnly,
	size_t *const Tier,
	uint32_t *const ValidUntil
) const {
	// 所属内の名前の解決の準備
	static constexpr NameBinding Unknown{0, 0, false, 0, false};
	const NamespaceBindings &Owner = NameData->Bindings[Scope];
	if(Tier) *Tier = Scope;
	size_t ResultTier = Scope;
	using NameMap = std::pmr::unordered_map<std::string_view, NameIndex>; // 名前毎の宣言の表
	const NameMap &Names = ShouldUseMembersOnly ? Owner.Members : Owner.Names;
	const NameMap::const_iterator Direct = Names.find(Name);
	const NameBinding *Result = Direct == Names.end() ? nullptr : Direct->second.Find(Use, ValidUntil);
	// 完全なクラスのメンバーは，本体内の定義から宣言の前後に依らず見える
	if(!Result && Owner.IsClass && !ShouldUseMembersOnly) {
		const NameMap::const_iterator Member = Owner.Members.find(Name);
		if(Member != Owner.Members.end()) Result = Member->second.Find(Use, ValidUntil);
	}
	// 未確定の列挙子の導入より後で宣言した名前以外は，型又は値と推測しない
	// 導入した列挙子の名前を確定出来ない場合の返戻
	if(
		const NameBinding *const UnknownEnum = Owner.UnknownEnumerators.Find(Use, ValidUntil);
		UnknownEnum && (!Result || Result->Pos <= UnknownEnum->Pos)
	) return &Unknown;
	// ローカルの宣言とクラス自身のメンバーは導入先より先に名前を隠す
	// 導入先を隠す直接の束縛の返戻
	if(Result && (!Result->IsMember || Owner.IsClass || ShouldUseMembersOnly && !Owner.HasInline)) return Result;
	// 所属又は導入先が未確定なら，外側の名前を採って推測しない事の返戻
	if(Owner.IsUnresolved || Owner.UnknownImports.Find(Use, ValidUntil)) return &Unknown;
	if(NameData->HasUnknownImports && !Owner.Imports.empty()) {
		BuildNameRoutes(Scope);
		// 未確定の導入先へ達する経路が有効な場合の返戻
		if(Owner.UnknownRoutes.Find(Use, ValidUntil)) return &Unknown;
	}
	const std::pmr::unordered_map<std::string_view, std::vector<size_t>>::const_iterator Sources =
	NameData->MemberOwners.find(Name);
	// 自身だけが持つ名前には，導入先の探索を行わない
	if(
		Sources == NameData->MemberOwners.end() || Owner.Imports.empty() ||
		Sources->second.size() == 1 && Sources->second.front() == Scope
	// 導入先に候補が無い場合の返戻
	) return Result;
	BuildNameRoutes(Scope);
	// 導入先と同名の所属の小さい方だけを調べ，名前の無い所属全体を繰り返し走査しない
	const auto Consider = [&](const size_t Source, const NameIndex &Window) -> void {
		// 導入先の有効範囲の確認
		const NameBinding *const Route = Window.Find(Use, ValidUntil);
		// 導入の有効範囲外の返戻
		if(!Route) return;
		const size_t NewTier = ShouldUseMembersOnly ? Scope : Route->Target;
		// 直接の宣言又は近い導入が見付かって居る場合の返戻
		if(Result && NameData->Bindings[NewTier].Depth < NameData->Bindings[ResultTier].Depth) return;
		const NameMap::const_iterator Found = NameData->Bindings[Source].Members.find(Name);
		// 対象名を持たない所属の返戻
		if(Found == NameData->Bindings[Source].Members.end()) return;
		if(const NameBinding *Binding = Found->second.Find(Use, ValidUntil); Binding) {
			if(!Result || NameData->Bindings[NewTier].Depth > NameData->Bindings[ResultTier].Depth) {
				Result = Binding;
				ResultTier = NewTier;
			} else if(
				Result->Origin != Binding->Origin && !(Result->Target != std::string::npos && Result->Target == Binding->Target) ||
				!Result->IsKnown || !Binding->IsKnown
			) Result = &Unknown;
		}
		// 終了
		return;
	};
	if(Sources->second.size() < Owner.Routes.size()) for(const size_t Source : Sources->second) {
		const std::pmr::unordered_map<size_t, NameIndex>::const_iterator Route = Owner.Routes.find(Source);
		if(Route != Owner.Routes.end()) Consider(Source, Route->second);
	} else for(const auto &[Source, Window] : Owner.Routes) Consider(Source, Window);
	if(Tier) *Tier = ResultTier;
	// 同じ元の宣言の複数の導入は１つとして扱う束縛の返戻
	return Result;
}

/**
 * 使用位置で共有出来る名前の解決結果の取得関数
 * 同じ所属・名前の使用区間数 E に対し O(log(E + 1))
 * @param Table 使用位置順の解決結果
 * @param Use 使用位置
 * @return 此の位置でも有効な結果，無ければ無
 */
const ParsedTree::NameResolution *ParsedTree::NameCache::Find(const Results &Table, const uint32_t Use) {
	// 使用位置より後の解決結果の探索
	const NameCache::Results::const_iterator After = Table.upper_bound(Use);
	// 此の位置より前の結果が無い場合の返戻
	if(After == Table.begin()) return nullptr;
	const NameResolution &Result = std::prev(After)->second;
	// 束縛が変わり得る位置より前の結果だけを共有する返戻
	return Use < Result.End ? &Result : nullptr;
}

/**
 * 世代内で所有した名前の共通ビューの取得関数
 * 名前の長さ B に対し平均 O(B)，新しい綴りだけを１度複写する
 * @param Name 所有する名前
 * @return 木と本文の移動で無効に為らない世代内のビュー
 * @throws std::bad_alloc 名前の共有メモリーを確保出来ない場合
 * @throws std::length_error 名前又は集合の要素数上限を超える場合
 */
std::string_view ParsedTree::StoreName(const std::string_view Name) const {
	// 保存済の名前の照会
	using ValuesType = std::pmr::unordered_set<std::pmr::string, NameHash, std::equal_to<>>;
	const ValuesType &Values = NameData->Texts.Values;
	// 既に所有する名前の返戻
	if(const ValuesType::const_iterator Found = Values.find(Name); Found != Values.end()) return *Found;
	// 新しい綴りの１度だけの所有と其のビューの返戻
	return *NameData->Texts.Values.emplace(Name).first;
}

/**
 * 名前の無い外側の所属を共有結果で飛ばす関数
 * 未解決の所属数 H，所属内の照合費用 Q，名前長 B，使用区間数 E に対し平均 O(H(B + log(E + 1)) + Q)，共有済なら平均 O(B + log(E + 1))
 * @param Scope 探索を始める所属
 * @param Name 使用する名前
 * @param Use 使用位置
 * @param Stop 其れ以上外側へ持ち越せない導入の階層（無ければ根）
 * @return 最初に束縛を持つ外側の所属と導入の階層及び有効区間
 * @throws std::bad_alloc 名前・解決結果又は作業列のメモリーを確保出来ない場合
 * @throws std::length_error 名前・解決結果又は作業列の要素数上限を超える場合
 */
ParsedTree::NameResolution ParsedTree::GetInheritedBinding(
	const size_t Scope,
	const std::string_view Name,
	const uint32_t Use,
	const size_t Stop
) const {
	// 共有する名前の解決の準備
	const bool CanCache = !Syntax.IsCollectingNames && !IsReadingNamesInParallel;
	NameResolution Result;
	std::vector<std::pair<size_t, uint32_t>> Pending;
	for(size_t Owner = Scope;;) {
		const NamespaceBindings &Bindings = NameData->Bindings[Owner];
		// 並列の読取では既存の結果だけを読み，収集中の未確定の表は共有しない
		if(!Syntax.IsCollectingNames) {
			const std::pmr::unordered_map<std::string_view, NameCache> &Results = Bindings.NameResults;
			if(
				const std::pmr::unordered_map<std::string_view, NameCache>::const_iterator Found = Results.find(Name);
				Found != Results.end()
			) if(const NameResolution *Cached = NameCache::Find(Found->second.Inherited, Use); Cached) {
				Result = *Cached;
				// 既存の解決先も，今回の導入の階層より外側なら参照しない
				if(NameData->Bindings[Result.Scope].Depth < NameData->Bindings[Stop].Depth) {
					Result.Binding = nullptr;
					Result.Scope = Result.Tier = Stop;
					break;
				}
				if(Result.Binding || Result.Scope == Stop) break;
				// 名前の無い共有区間の先だけを，今回必要な階層迄延ばす
				if(CanCache) Pending.emplace_back(Owner, Result.End);
				Owner = NameData->Bindings[Result.Scope].Parent;
				continue;
			}
		}
		Result.Scope = Result.Tier = Owner;
		Result.End = std::numeric_limits<uint32_t>::max();
		Result.Binding = GetScopeBinding(Owner, Name, Use, false, &Result.Tier, CanCache ? &Result.End : nullptr);
		if(CanCache) Pending.emplace_back(Owner, Result.End);
		if(Result.Binding || Owner == Stop) break;
		Owner = NameData->Bindings[Owner].Parent;
	}
	// 未読だった所属だけに同じ解決先を登録し，子から次の照会で祖先を辿り直さない
	if(!Pending.empty()) {
		const std::string_view Key = StoreName(Name);
		for(size_t Idx = Pending.size(); Idx--;) {
			Result.End = std::min(Result.End, Pending[Idx].second);
			NameData->Bindings[Pending[Idx].first].NameResults[Key].Inherited[Use] = Result;
		}
	}
	// 使用位置で最初に名前を持つ所属の返戻
	return Result;
}

/**
 * 修復先の文法の記号を１度だけ取得する関数
 * 初回は文法の記号数 G に対し O(G)，以後は O(1)
 * @return 同じ木の文法に属する型と宣言の記号
 */
const ParsedTree::TemplateSymbols &ParsedTree::GetTemplateSymbols() const {
	// 文法の修復先の初回取得
	if(!TemplateKinds) {
		const GrammarProfile &Profile = GetProfile();
		TemplateKinds.emplace(
			TemplateSymbols{
				Profile.FindSymbolWithRole(Core::Role::TypeArgList),
				Profile.FindSymbolWithRole(Core::Role::BinaryOperation),
				Profile.FindSymbolWithRole(Core::Role::LeadingConstDecl),
				Profile.FindSymbolWithRole(Core::Role::Identifier),
				Profile.FindSymbolWithRole(Core::Role::NamespaceName),
				Profile.FindSymbolWithRole(Core::Role::QualifiedIdentifier),
				Profile.FindSymbolWithRole(Core::Role::TemplateInstantiationType),
				Profile.FindSymbolWithRole(Core::Role::TypeName)
			}
		);
	}
	// 共有する文法の記号の返戻
	return *TemplateKinds;
}

/**
 * 使用位置で有効な入力のマクロの記録の取得関数
 * 名前の長さ B と同名の記録数 N に対し O(B + log(N + 1))（入力の定義表が空なら O(1)）
 * @param Name 対象名
 * @param Use 使用位置
 * @param Limit 同じ記録が有効な区間の終わりを前へ縮める先（空なら求めない）
 * @return 最後の記録（入力に定義・取消の記録が無ければ `nullptr`）
 */
const ParsedTree::MacroDef *ParsedTree::FindMacroDef(
	const std::string_view Name,
	const uint32_t Use,
	uint32_t *const Limit
) const {
	// 未収集又は空の入力の定義表には記録が無い事の返戻
	if(!NameData || NameData->MacroDefs.empty()) return nullptr;
	const std::pmr::unordered_map<std::string_view, std::vector<MacroDef>>::const_iterator Found = NameData->MacroDefs.find(Name);
	// 記録の無い名前の返戻
	if(Found == NameData->MacroDefs.end()) return nullptr;
	const std::vector<MacroDef>::const_iterator Next = std::upper_bound(
		Found->second.begin(),
		Found->second.end(),
		Use,
		[](const uint32_t Pos, const MacroDef &Item) -> bool {
			// 使用位置より後の記録かの返戻
			return Pos < Item.Start;
		}
	);
	if(Limit && Next != Found->second.end()) *Limit = std::min(*Limit, Next->Start);
	// 使用位置以前の最後の記録の返戻
	return Next == Found->second.begin() ? nullptr : &*std::prev(Next);
}

/**
 * 入力の定義に依るマクロ置換が介在し得るかの判定関数
 * 未読のインクルードに依る括弧保護の状態は呼出の解決へ渡さない
 * 名前の長さ B と同名の記録数 N に対し O(B + log(N + 1))（入力の定義表が空なら O(1)）
 * @param Name 対象名
 * @param Use 使用位置
 * @return 定義済又は未確定なら `true`
 */
bool ParsedTree::HasMacroBinding(const std::string_view Name, const uint32_t Use) const {
	const MacroDef *const Input = FindMacroDef(Name, Use);
	// 入力の束縛だけを読み，事前定義とインクルードの世代は求めない判定結果の返戻
	return Input && (Input->InputState == MacroState::Defined || Input->InputState == MacroState::Unknown);
}

/**
 * 使用位置に書かれた名前を，入力の定義に依るマクロが置換し得るかの判定関数
 * 名前の長さ B，同名の記録数 N，後の空白・コメントと次のトークンの長さ W に対し O(B + log(N + 1) + W)（入力の定義表が空なら O(1)）
 * @param Name 使用位置に在る名前
 * @param Use 使用位置
 * @return 定義済又は未確定なら `true`（関数形式と確定した名前は，実引数列の続く時に限る）
 * @throws std::bad_alloc 生文字列の閉じの綴りを確保出来ない場合
 */
bool ParsedTree::IsMacroUse(const std::string_view Name, const uint32_t Use) const {
	const MacroDef *const Input = FindMacroDef(Name, Use);
	if(Input && Input->InputState == MacroState::Defined && Input->IsFunctionLike) {
		size_t Next = Use + Name.size();
		MacroToken Token{};
		// コメントと改行を越えた次のトークンが，実引数列の開始かの返戻
		return ReadMacroToken(*this, Next, Token) && Token.Text == "(";
	}
	// 入力の束縛の返戻
	return Input && (Input->InputState == MacroState::Defined || Input->InputState == MacroState::Unknown);
}

/**
 * 根からの降下を繰り返さない直接親の取得関数
 * ノード数 N に対し木の世代毎に初回 O(N)，以後平均 O(1)，追加領域 O(N)
 * @param Node 対象のノード
 * @return 同じ木での直接親（根又は空のノードなら空）
 * @throws std::bad_alloc 直接親の表を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 */
TSNode ParsedTree::GetParentOf(const TSNode Node) const {
	// 空のノードの親の返戻
	if(ts_node_is_null(Node)) return {};
	RecordNodeRelations();
	const NodeRelation *const Parent = Syntax.Relations->Parents.Find(Node.id);
	// 記録済の直接親又は根の空の親の返戻
	return !Parent || Parent->Parent == std::numeric_limits<uint32_t>::max() ? TSNode{} : GetNodeAt(Parent->Parent).Node;
}

/**
 * 保護本文の構造種別の取得関数
 * 構造種別は本文の中で始まる最初のコメントでない子（兄弟）の記号とし，コメントの種別を空行の比較に使わない（読取がコメントと誤読したコードを除く）
 * エラーの子は構造種別を確定しない為に採らず，名前の無いトークンは開いた条件コンパイルの分岐の子なら其の分岐の記号とし，其れ以外は不明とする
 * 先頭のトークンを欠き，演算子の字が続く子は，前の構文の続きかを確定出来ない為，エラーの子と同じく採らない（整形仕様 5.4）
 * ノード数 N，本文の先頭に並ぶコメントの数 K，先頭の子の深さ D に対し木の世代毎に初回 O(N)，以後平均 O(K + D)
 * @param First 本文で最初に始まる子
 * @param End 本文の終わりのバイト
 * @param IsOwnerOpened 子の親を開き，本文が其の内側に在るか
 * @return 構造種別の記号（不明なら０）
 * @throws std::bad_alloc 直接親の表を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 */
TSSymbol ParsedTree::GetProtectedLeadSymbol(const TSNode First, const uint32_t End, const bool IsOwnerOpened) const {
	RecordNodeRelations();
	const NodeRelation *const Record = Syntax.Relations->Parents.Find(First.id);
	// 兄弟の無い根と記録の無い子の返戻
	if(!Record || Record->Parent == std::numeric_limits<uint32_t>::max()) return 0;
	const NodeRelation &Owner = Syntax.Relations->Parents.Records.at(Record->Parent);
	for(uint32_t Slot = Record->Slot; Slot < Owner.Begin + Owner.Count; ++Slot) {
		const ParsedChild &Child = Syntax.Relations->Children[Slot];
		// 本文の後の子での打切
		if(Child.GetStart() >= End) break;
		if(Is(Child.Node, Core::Role::Comment) && !IsMisreadCode(Child)) continue;
		// 前順の記録に依る先頭の葉の探索
		const std::vector<NodeRelation> &Records = Syntax.Relations->Parents.Records;
		size_t Leaf = Child.Relation;
		while(Records[Leaf].Count) ++Leaf;
		// エラーの子と，先頭のトークンを欠き演算子の字が続く子の返戻
		if(
			IsError(Child.Node) || GetNodeAt(Leaf).IsMissing && Leaf + 1 < Records.size() &&
			GetRules().CanFuseOperatorChar(static_cast<unsigned char>((*this)[GetNodeAt(Leaf + 1).GetStart()]))
		) return 0;
		// 名前付の子の返戻
		if(Child.IsNamed) return Child.Symbol;
		const ParsedChild &Parent = GetNodeAt(Record->Parent);
		// 名前の無いトークンの返戻
		return IsOwnerOpened && Is(Parent.Node, Core::Role::PreprocBranch) ? Parent.Symbol : 0;
	}
	// 本文にコメントでない子の無い事の返戻
	return 0;
}

/**
 * ノードのテキストが役割を持つトークンの綴りかの判定関数（エラーの回復がトークンをエラー領域のテキストだけで残す形を含む）
 * テキスト長 L と固定の候補数 K に対し O(K L)
 * @param Node パーサーのノード
 * @param Wanted トークンの役割
 * @return テキストと同じ綴りのトークンが文法の定義で役割を持てば `true`（言語の指定が無ければ `false`）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列又は作業表の要素数上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 */
bool ParsedTree::IsTokenSpelling(const TSNode Node, const Core::Role Wanted) const {
	// 言語の指定が無いかノードの無い事の返戻
	if(!Grammar || ts_node_is_null(Node)) return false;
	const TSSymbol Symbol = Grammar->GetTokenSymbol(GetView(Node));
	// 同じ綴りのトークンの役割の返戻
	return Symbol && Grammar->GetKindOf(Symbol).Roles.test(static_cast<size_t>(Wanted));
}

/**
 * 解析済判定関数
 * O(1)
 * @return 構文木を保持して居れば `true`
 */
bool ParsedTree::IsParsed() const {
	// 構文木を保持して居るかの返戻
	return Syntax.Tree != nullptr;
}

/**
 * インクルードの世代に依らない前処理状態の取得関数
 * 名前の長さ B，名前の記録数 N に対し O(B + log(N + 1))
 * @param Name 対象名
 * @param Use 使用位置
 * @param Limit 同じ状態が有効な区間の終わりを前へ縮める先（空なら求めない）
 * @return 使用位置以前の最後の記録（入力の記録が無ければ翻訳開始時の状態）
 */
ParsedTree::MacroDef ParsedTree::GetInputMacroDef(
	const std::string_view Name,
	const uint32_t Use,
	uint32_t *const Limit
) const {
	// 入力の記録の返戻
	if(const MacroDef *const Input = FindMacroDef(Name, Use, Limit); Input) return *Input;
	// マクロの既定の状態の準備
	MacroDef Def{0, 0, MacroState::Undefined, {}, false};
	// 翻訳開始時の標準の事前定義（ヘッダーに依る定義を含めない）
	if(const ReadingRules &Reading = GetReading(); Reading.PredefinedMacroNames.contains(Name)) Def.State = MacroState::Defined;
	else if(Reading.ConditionalMacroNames.contains(Name)) Def.State = MacroState::Unknown;
	// 翻訳開始時の状態の返戻
	return Def;
}

/**
 * 使用位置のインクルードの世代の取得関数
 * 世代の数 E に対し O(log(E + 1))
 * @param Use 使用位置
 * @return 使用位置で有効な世代（未読のインクルードより前なら０）
 */
uint32_t ParsedTree::GetMacroEpoch(const uint32_t Use) const {
	// 前処理の状態の収集前の返戻
	if(!NameData) return 0;
	const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Epoch = std::upper_bound(
		NameData->MacroEpochs.begin(),
		NameData->MacroEpochs.end(),
		Use,
		[](const uint32_t Pos, const std::pair<uint32_t, uint32_t> &Item) -> bool {
			// 走査の継続に用いる位置関係の返戻
			return Pos < Item.first;
		}
	);
	// 使用位置以前の最後の世代の返戻
	return Epoch == NameData->MacroEpochs.begin() ? 0 : std::prev(Epoch)->second;
}

/**
 * 使用位置の前処理状態の取得関数
 * 名前の長さ B，名前の記録数 N，インクルードの世代の数 E に対し O(B + log(N + 1) + log(E + 1))
 * @param Name 対象名
 * @param Use 使用位置
 * @return 使用位置の定義・未確定・未定義・取消済の記録
 */
ParsedTree::MacroDef ParsedTree::GetMacroDef(const std::string_view Name, const uint32_t Use) const {
	// 入力の状態と，後のインクルードに依る未確定の状態の合成
	MacroDef Def = GetInputMacroDef(Name, Use);
	if(Def.Epoch != GetMacroEpoch(Use)) {
		Def.State = MacroState::Unknown;
		Def.IsRedefinable = true;
	}
	// 判定結果の返戻
	return Def;
}

/**
 * 条件枝の合流で残る本体の追加関数
 * 置換トークンの記録の長さ N に対し期待値 O(N)
 * @param Body 列に無い本体
 * @throws std::bad_alloc 列を確保出来ない場合
 * @throws std::length_error 列の要素数上限を超える場合
 */
void ParsedTree::MacroBranches::Add(const std::shared_ptr<const MacroBody> &Body) {
	Indices.emplace(Body->Signature, Bodies.size());
	Bodies.push_back(Body);
	// 終了
	return;
}

/**
 * 条件枝で残る全ての置換本体の取得関数
 * O(1)
 * @param Body 使用位置の定義の置換本体
 * @return 合流した記録なら互いに一致しない全ての本体，其の他は其の本体（無ければ空）
 */
std::span<const std::shared_ptr<const ParsedTree::MacroBody>> ParsedTree::GetMacroBranches(
	const std::shared_ptr<const MacroBody> &Body
) {
	// 置換本体の無い定義の返戻
	if(!Body) return {};
	// 合流した記録の範囲又は本体其の物の返戻
	return Body->Branches ? std::span(Body->Branches->Bodies).first(Body->BranchCount) : std::span(&Body, 1);
}

/**
 * 到達し得る条件枝の定義を合流する関数
 * 異なる本体は不確定な状態とし，何方かの枝で必要な保護の性質を共有した記録へ残す
 * 一致する本体は１つに纏め，数の多い方の記録の列へ他方の本体だけを加える
 * 置換トークンの記録の長さ N，数の少ない方の本体の数 K に対し期待値 O(N K)（列を他の枝が既に伸ばして居れば，多い方の本体の数も加える）
 * @param Other 合流する枝の定義
 * @param Joined 合流先
 * @throws std::bad_alloc 合流の記録のメモリーを確保出来ない場合
 * @throws std::length_error 合流の記録の要素数上限を超える場合
 */
void ParsedTree::JoinMacroDef(const MacroDef &Other, MacroDef &Joined) {
	// 呼出の置換状態はインクルードの世代から独立して合流
	if(Joined.InputState != Other.InputState) Joined.InputState = MacroState::Unknown;
	Joined.IsRedefinable = Joined.IsRedefinable || Other.IsRedefinable;
	// 同じ状態と置換トークンを持つ定義の合流の終了
	if(
		Joined.State == Other.State && Joined.Alias == Other.Alias && Joined.IsFunctionLike == Other.IsFunctionLike && (
			Joined.Body == Other.Body ||
			Joined.Body && Other.Body && !Joined.Body->Branches && !Other.Body->Branches && Joined.Body->Signature == Other.Body->Signature
		)
	) return;
	Joined.State = MacroState::Unknown;
	const bool IsLarger = GetMacroBranches(Joined.Body).size() < GetMacroBranches(Other.Body).size();
	const std::shared_ptr<const MacroBody> Base = IsLarger ? Other.Body : Joined.Body, Rest = IsLarger ? Joined.Body : Other.Body;
	Joined.Body = Base;
	// 加える本体の無い合流と，同じ列の先頭の範囲との合流の終了
	if(!Rest || Base->Branches && Base->Branches == Rest->Branches) return;
	const std::span<const std::shared_ptr<const MacroBody>> Bodies = GetMacroBranches(Base);
	std::shared_ptr<MacroBranches> Branches = Base->Branches;
	if(!Branches) {
		Branches = std::make_shared<MacroBranches>();
		Branches->Add(Base);
	}
	size_t Count = Bodies.size();
	for(const std::shared_ptr<const MacroBody> &Body : GetMacroBranches(Rest)) {
		const std::unordered_map<std::string_view, size_t>::const_iterator Known = Branches->Indices.find(Body->Signature);
		if(Known != Branches->Indices.end() && Known->second < Count) continue;
		// 別の枝が既に伸ばした列は，自身の範囲だけを新しい列へコピーする
		if(Branches->Bodies.size() > Count) {
			Branches = std::make_shared<MacroBranches>();
			for(const std::shared_ptr<const MacroBody> &Own : Bodies) Branches->Add(Own);
		}
		Branches->Add(Body);
		++Count;
	}
	// 新しい本体の無い合流の終了
	if(Count == Bodies.size()) return;
	std::shared_ptr<MacroBody> Merged = std::make_shared<MacroBody>();
	Merged->Branches = std::move(Branches);
	Merged->BranchCount = Count;
	Joined.Body = std::move(Merged);
	// 終了
	return;
}

/**
 * コメントと引用領域を区分する次の１トークンの読取関数
 * 前処理と同じく，改行と行継続とコメントを空白として読み飛ばす
 * 読み進めた長さ N に対し O(N)
 * @param Text 読む本文
 * @param Pos 読み始める位置（読み終えた位置へ進める）
 * @param Token 読んだトークン
 * @return トークンが在れば `true`
 * @throws std::bad_alloc 生文字列の閉じの綴りを確保出来ない場合
 */
bool ParsedTree::ReadMacroToken(const std::string_view Text, size_t &Pos, MacroToken &Token) const {
	// ディレクティブの途中のブロックコメントの開きに置いた解析用のマーカー
	const unsigned char Marker = GetAnalysisMark();
	while(Pos < Text.size()) {
		if(std::isspace(static_cast<unsigned char>(Text[Pos])) || Text.substr(Pos, 2) == "\\\n") {
			Pos += Text[Pos] == '\\' ? 2 : 1;
			continue;
		}
		// 原記号と解析用のマーカーの両方でのブロックコメントの読飛し
		if(Text[Pos] == '/' && Pos + 1 < Text.size() && (Text[Pos + 1] == '*' || Marker && Text[Pos + 1] == Marker)) {
			const size_t End = Text.find("*/", Pos + 2);
			Pos = End == std::string_view::npos ? Text.size() : End + 2;
			continue;
		}
		if(Text.substr(Pos, 2) != "//") break;
		while(Pos < Text.size() && (Text[Pos] != '\n' || Pos && Text[Pos - 1] == '\\')) ++Pos;
	}
	// 本文の終わりの返戻
	if(Pos >= Text.size()) return false;
	const size_t Start = Pos;
	const bool IsIdentifier = IsIdentifierChar(Text[Pos]) && !std::isdigit(static_cast<unsigned char>(Text[Pos]));
	if(IsIdentifierChar(Text[Pos])) {
		while(Pos < Text.size() && (IsIdentifierChar(Text[Pos]) || !IsIdentifier && Text[Pos] == '\'')) ++Pos;
	}
	const std::string_view Prefix = Text.substr(Start, Pos - Start);
	const bool IsRawPrefix = std::ranges::find(GetReading().RawStrPrefixes, Prefix) != GetReading().RawStrPrefixes.end();
	const bool IsRaw =
	IsRawPrefix && std::ranges::find(GetReading().MacroRawStrPrefixes, Prefix) != GetReading().MacroRawStrPrefixes.end() &&
	Pos < Text.size() && Text[Pos] == '"';
	if(
		const bool IsPrefixed =
		IsRaw || !IsRawPrefix && std::ranges::find(GetReading().StrPrefixes, Prefix) != GetReading().StrPrefixes.end();
		Pos < Text.size() && (Text[Pos] == '"' || Text[Pos] == '\'') && (Pos == Start || IsPrefixed)
	) {
		const unsigned char Quote = Text[Pos++];
		bool IsUnclosed = true; // 閉じを未だ読んで居ないか
		if(IsRaw) {
			const size_t Delimiter = Pos;
			while(Pos < Text.size() && Text[Pos] != '(' && Pos - Delimiter < 17) ++Pos;
			if(Pos < Text.size() && Text[Pos] == '(') {
				const std::string Close = ")" + std::string(Text.substr(Delimiter, Pos - Delimiter)) + "\"";
				const size_t End = Text.find(Close, Pos + 1);
				IsUnclosed = End == std::string_view::npos;
				Pos = IsUnclosed ? Text.size() : End + Close.size();
			} else Pos = Text.size();
		} else while(IsUnclosed && Pos < Text.size() && Text[Pos] != '\n') {
			const unsigned char Byte = Text[Pos++];
			IsUnclosed = Byte != Quote;
			if(Byte == '\\' && Pos < Text.size()) ++Pos;
		}
		Token = {Text.substr(Start, Pos - Start), false, true, IsUnclosed};
	} else if(Pos > Start) Token = {Prefix, IsIdentifier, false};
	else {
		// 連結・文字列化の演算子は代替の綴りも含めて最長一致の１トークンとし，其の他の記号は１文字ずつとする
		size_t Len = 1;
		for(const Core::Word Operator : {Core::Word::MacroConcatenation, Core::Word::MacroStringizing}) {
			for(const std::string_view Spelling : GetRules().Words[static_cast<size_t>(Operator)]) {
				if(Spelling.size() > Len && Text.substr(Pos).starts_with(Spelling)) Len = Spelling.size();
			}
		}
		Pos += Len;
		Token = {Text.substr(Start, Pos - Start), false, false};
	}
	// トークンを読んだ事の返戻
	return true;
}

/**
 * マクロの置換本体のトークン化関数
 * 本文の長さ N に対し O(N)
 * @param Body 置換本体
 * @return 引用領域を分離しコメントを除いたトークン列
 * @throws std::bad_alloc トークン列を確保出来ない場合
 * @throws std::length_error トークン列が要素数上限を超える場合
 */
std::vector<ParsedTree::MacroToken> ParsedTree::TokenizeMacroBody(const std::string_view Body) const {
	// 先頭からの順の読取
	std::vector<MacroToken> Tokens;
	MacroToken Token{};
	for(size_t Pos = 0; ReadMacroToken(Body, Pos, Token);) Tokens.push_back(Token);
	// 引用領域を分離したトークン列の返戻
	return Tokens;
}

/**
 * 値の終わりで，後のトークンとの結合が定まるかの照会関数
 * 被演算子を待つ演算子と，閉じない角括弧・波括弧で終わる値は，後のトークンを自身へ取り込む
 * O(1)
 * @return 結合が定まれば原子の優先順位，定まらなければ番兵
 */
int8_t ParsedTree::MacroOperand::GetEndPrec() const {
	// 後のトークンを取り込む値かの返戻
	return Depth || HasToken && !HasOperand ? UnsettledPrec : AtomPrec;
}

/**
 * 閉じた括弧の，型変換の演算子としての優先順位の確定関数
 * 型の予約語だけを囲む括弧は，語の演算子の被演算子と呼出の実引数列を除いて型変換の演算子で，後のトークンを被演算子とする
 * O(1)
 * @param Inner 括弧の中を読み終えた状態
 * @return 型変換の演算子なら前置の優先順位，其の他は原子の優先順位
 */
int8_t ParsedTree::MacroOperand::CloseGroup(const MacroOperand &Inner) {
	// 型変換の演算子でない括弧の返戻
	if(!IsGroup || !Inner.IsType) return AtomPrec;
	HasOperand = IsGroup = false;
	// 型変換の演算子の返戻
	return PrefixPrec;
}

/**
 * 値の括弧の外の演算子の優先順位の読取関数（整形仕様 6.4.1，6.4.4）
 * 優先順位は中核の括弧の判定と同じ表から引き，前に被演算子の無い演算子を前置とする
 * 角括弧と波括弧の中は被演算子の一部とし，丸括弧の中は呼出側が別の状態で読む
 * 演算子を挟まずに並ぶ値は，型変換の被演算子と並ぶ文字列だけが結合を決める
 * 型の予約語だけを囲む括弧と，型変換の語に続く山括弧だけを，型と確定する
 * トークンの長さ L，複合の記号の種類の数 K に対し O(L + K)
 * @param Text トークンを参照する本文
 * @param Token 読むトークン
 * @param State 前のトークン迄の状態（読んだ後の状態へ進める）
 * @return 演算子の優先順位（演算子でなければ原子の優先順位，結合が定まらなければ番兵）
 * @throws std::bad_alloc 語の意味の照会のメモリーを確保出来ない場合
 */
int8_t ParsedTree::ReadMacroOperator(const std::string_view Text, const MacroToken &Token, MacroOperand &State) const {
	const size_t Start = static_cast<size_t>(Token.Text.data() - Text.data());
	// 読み終えた綴りの残りの返戻
	if(Start < State.End) return AtomPrec;
	const bool IsOpening = Token.Text == "[" || Token.Text == "{";
	if(State.Depth) {
		if(State.IsAngle ? Token.Text == "<" : IsOpening) ++State.Depth;
		else if(State.IsAngle ? Token.Text == ">" : Token.Text == "]" || Token.Text == "}") --State.Depth;
		// 角括弧・波括弧の中のトークンの返戻
		return AtomPrec;
	}
	const MacroOperand Before = std::exchange(State, {Start + Token.Text.size(), IsOpening ? 1U : 0U, true, true});
	// 添字・初期化子の並びの始まりの返戻
	if(IsOpening) return AtomPrec;
	if(Token.Text == "(") {
		State.IsGroup = !Before.HasOperand && !Before.IsWord;
		// 括弧に続く括弧は，型変換の被演算子とも読める事の返戻
		return Before.IsGroup ? PrefixPrec : AtomPrec;
	}
	if(GetProfile().IsSpelling(Token.Text, Core::Word::MacroConcatenation)) {
		State.IsJoined = true;
		// 値の端のトークンだけを連結し，演算子の綴りは連結で変わる事の返戻
		return Before.HasOperand ? AtomPrec : UnsettledPrec;
	}
	const std::unordered_map<std::string_view, int> &Precs = GetRules().OperatorPrec;
	const std::unordered_set<std::string_view> &Prefixes = GetReading().PrefixOperators;
	const bool IsStringized = !Token.IsOpaque && GetProfile().IsSpelling(Token.Text, Core::Word::MacroStringizing);
	const auto IsDigit = [Text](const size_t Pos) -> bool {
		// 数字の有無の返戻
		return Pos < Text.size() && std::isdigit(static_cast<unsigned char>(Text[Pos]));
	};
	const bool IsNum = !Token.IsOpaque && (IsDigit(Start) || Text[Start] == '.' && IsDigit(Start + 1));
	if(IsNum) {
		// 前処理の数値は，小数点と桁の区切と指数の符号を含む
		for(; State.End < Text.size(); ++State.End) {
			const char Char = Text[State.End], Last = Text[State.End - 1];
			if(
				!IsIdentifierChar(Char) && Char != '.' && Char != '\'' &&
				!((Char == '+' || Char == '-') && std::string_view("eEpP").find(Last) != std::string_view::npos)
			) break;
		}
	}
	// 語の演算子は，其の言語のトークンである物に限る
	const bool IsOperatorWord =
	Token.IsIdentifier && (Prefixes.contains(Token.Text) || Precs.contains(Token.Text) && GetProfile().GetTokenSymbol(Token.Text));
	if(Token.IsOpaque || IsNum || IsStringized || Token.IsIdentifier && !IsOperatorWord) {
		State.IsText = IsStringized || Token.Text.ends_with('"');
		State.IsCast = GetProfile().IsSpelling(Token.Text, Core::Word::Cast);
		State.IsType = (!Before.HasToken || Before.IsType) && GetProfile().IsReservedTypeWord(Token.Text);
		// 前の値と並ばない値の返戻
		if(!Before.HasOperand || Before.IsJoined || Before.IsText && State.IsText) return AtomPrec;
		// 型変換の被演算子と，結合の定まらない並ぶ値の返戻
		return Before.IsGroup ? PrefixPrec : UnsettledPrec;
	}
	if(Before.IsCast && Token.Text == "<") {
		State.Depth = 1;
		State.IsAngle = true;
		// 型引数の始まりの返戻
		return AtomPrec;
	}
	State.IsWord = Token.IsIdentifier;
	State.IsType = Before.IsType && Token.Text == "*";
	std::string_view Spelling = Token.Text;
	if(!Token.IsIdentifier) {
		const std::vector<std::string_view> &Compounds = GetReading().CondPunctuators;
		const std::vector<std::string_view>::const_iterator Compound = std::ranges::find_if(
			Compounds,
			[Text, Start](const std::string_view Candidate) -> bool {
				// 此の位置の最長の複合の記号かの返戻
				return Text.substr(Start).starts_with(Candidate);
			}
		);
		if(Compound != Compounds.end()) Spelling = *Compound;
		State.End = Start + Spelling.size();
	}
	State.HasOperand = false;
	// 最も強く結合するメンバーの参照・名前の修飾の返戻
	if(Spelling == "." || Spelling == "->" || Spelling == "::") return AtomPrec;
	const bool IsUpdate = Spelling == "++" || Spelling == "--";
	if(IsUpdate || Spelling == "...") {
		State.HasOperand = Before.HasOperand;
		// 前置の増減と，後置の増減・展開の返戻
		return IsUpdate && !Before.HasOperand ? PrefixPrec : AtomPrec;
	}
	// 全ての演算子より弱いカンマの返戻
	if(Spelling == ",") return 0;
	// 前置の演算子の返戻
	if(!Before.HasOperand && Prefixes.contains(Spelling)) return PrefixPrec;
	const std::unordered_map<std::string_view, int>::const_iterator Found = Precs.find(Spelling);
	// 中置の演算子の優先順位と，結合の定まらない記号の返戻
	return Found == Precs.end() || Before.IsJoined ? UnsettledPrec : static_cast<int8_t>(Found->second);
}

/**
 * 世代で共有する直接子の範囲の取得関数
 * 初回は関係の収集費用 Q，以後平均 O(1)
 * @param Node 対象のノード
 * @return 原文順の子・フィールド・記号（木を編集する迄有効）
 * @throws std::bad_alloc 世代の表を確保出来ない場合
 * @throws std::length_error 表又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 */
std::span<const ParsedChild> ParsedTree::GetChildrenOf(const TSNode Node) const {
	// 空ノードの子の返戻
	if(ts_node_is_null(Node)) return {};
	RecordNodeRelations();
	const NodeRelation *const Found = Syntax.Relations->Parents.Find(Node.id);
	// 所属する木に子が無い場合の返戻
	if(!Found || !Found->Count) return {};
	// １度収集した直接子の範囲の返戻
	return std::span<const ParsedChild>(Syntax.Relations->Children).subspan(Found->Begin, Found->Count);
}

/**
 * 定義のトークンから直接の性質と転送関係を収集する関数
 * 本体は１度だけトークン化し，参照先の性質は使用位置で解決する
 * 本体の中の値の流れは，連結で名前を作り得る本体だけを此処で集め，其の他は初めて辿る時に集める
 * 定義のトークン数 N とテキスト長 B に対し O(N + B)
 * @param Node マクロの定義
 * @param Tokens 置換本体のトークン列
 * @return 定義に属する性質と参照先
 * @throws std::bad_alloc 定義の記録用のメモリーを確保出来ない場合
 * @throws std::length_error 記録の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
std::shared_ptr<const ParsedTree::MacroBody> ParsedTree::ReadMacroBody(
	const TSNode Node,
	const std::span<const MacroToken> Tokens
) const {
	// マクロの置換本体の構築
	std::shared_ptr<MacroBody> Body = std::make_shared<MacroBody>();
	const bool IsFunctionLike = Is(Node, Core::Role::PreprocFunctionDef);
	Body->IsFunctionLike = IsFunctionLike;
	Body->Def = Node;
	std::unordered_set<std::string_view> Params;
	if(IsFunctionLike) {
		Params.emplace(GetReading().VariadicParam);
		bool HasParam = false;
		for(const MacroToken &Token : TokenizeMacroBody(GetView(GetFieldChild(Node, Core::ChildRole::ParamsField)))) {
			Body->Signature.append(Token.Text).push_back('\0');
			if(Token.IsIdentifier) {
				Params.emplace(Token.Text);
				++Body->ParamCount;
				HasParam = true;
			} else if(Token.Text == ",") HasParam = false;
			else if(Token.Text == "." && Body->VariadicParam == std::numeric_limits<uint32_t>::max()) {
				Body->VariadicParam = HasParam ? Body->ParamCount - 1 : Body->ParamCount++;
			}
		}
	}
	Body->Signature.push_back('\0');
	for(const MacroToken &Token : Tokens) Body->Signature.append(Token.Text).push_back('\0');
	// 次のトークンが実引数列の開括弧かの判定
	const auto IsCalled = [&Tokens](const size_t Pos) -> bool {
		// 直後の開括弧の有無の返戻
		return Pos + 1 < Tokens.size() && Tokens[Pos + 1].Text == "(";
	};
	// 宣言の名前に為り得る名前の収集（属性と添字の括弧の中の名前は，宣言の名前に為らない）
	if(!IsFunctionLike) for(size_t Pos = 0, Depth = 0; Pos < Tokens.size(); ++Pos) {
		const std::string_view Text = Tokens[Pos].Text;
		if(Text == "[" || Text == "(" && (Depth || Pos && Tokens[Pos - 1].IsIdentifier)) ++Depth;
		else if(Depth) Depth -= Text == "]" || Text == ")";
		else if(Tokens[Pos].IsIdentifier && !IsCalled(Pos) && !GetProfile().GetTokenSymbol(Text)) {
			Body->DeclNames.push_back(StoreName(Text));
		}
	}
	constexpr uint8_t Stmt = static_cast<uint8_t>(MacroProp::Stmt), Declarator = static_cast<uint8_t>(MacroProp::Declarator);
	constexpr uint8_t Unsettled = static_cast<uint8_t>(MacroProp::Unsettled), Symbol = static_cast<uint8_t>(MacroProp::Symbol);
	constexpr uint8_t Else = static_cast<uint8_t>(MacroProp::Else);
	if(
		!Tokens.empty() && Tokens.front().IsIdentifier &&
		std::ranges::find(GetReading().StmtWords, Tokens.front().Text) != GetReading().StmtWords.end()
	) Body->Props |= Stmt;
	int Depth = 0;
	bool IsLeading = true; // 空に展開し得る名前だけを読んだか
	for(const MacroToken &Token : Tokens) {
		IsLeading = IsLeading && Token.IsIdentifier;
		if(Token.IsOpaque) continue;
		if(IsLeading && GetProfile().IsSpelling(Token.Text, Core::Word::AlternateBranch)) Body->Props |= Else;
		if(!Token.IsIdentifier) {
			if(Token.Text == ";" || Token.Text == "{") Body->Props |= Stmt;
			if(Token.Text == "*" || Token.Text == "&" || Token.Text == "[" || Token.Text == "(") Body->Props |= Declarator;
			if(Token.Text == "(" || Token.Text == "[") ++Depth;
			else if(Token.Text == ")" || Token.Text == "]") --Depth;
			// 指定子・属性は，括弧の外に記号と数値を持たない
			else if(!Depth) Body->Props |= Symbol;
		} else if(!Params.contains(Token.Text)) {
			Body->Refs.emplace_back(
				StoreName(Token.Text),
				static_cast<uint8_t>(Stmt | Declarator | (!Depth ? Unsettled | Symbol : 0) | (IsLeading ? Else : 0))
			);
		}
	}
	// 連結で作る名前の有無は，値の流れを辿る前に全ての定義から定める
	if(
		std::ranges::any_of(
			Tokens,
			[this](const MacroToken &Token) -> bool {
				// 連結の演算子の綴りかの返戻
				return GetProfile().IsSpelling(Token.Text, Core::Word::MacroConcatenation);
			}
		)
	) GetBodyFlows(*Body);
	// 定義の記録の返戻
	return Body;
}

/**
 * 置換本体の中の値の流れの取得関数
 * 仮引数・実引数・呼出先・展開の結果をノードとし，前処理の置換で値の流れる向きを辺とする
 * 初回は定義のトークン数 N とテキスト長 B に対し O(N + B)，以後は O(1)
 * @param Body 同じ世代の定義の記録（合流した記録を除く）
 * @return 定義が所有する値の流れ
 * @throws std::bad_alloc 流れの記録用のメモリーを確保出来ない場合
 * @throws std::length_error 記録の要素数上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 */
const ParsedTree::BodyFlows &ParsedTree::GetBodyFlows(const MacroBody &Body) const {
	// 収集済の流れの返戻
	if(Body.Flows) return *Body.Flows;
	// 仮引数の番号と置換本体のトークン列
	std::shared_ptr<BodyFlows> Flows = std::make_shared<BodyFlows>();
	std::unordered_map<std::string_view, uint32_t> ParamIndices;
	if(Body.IsFunctionLike) {
		uint32_t Count = 0;
		for(const MacroToken &Token : TokenizeMacroBody(GetView(GetFieldChild(Body.Def, Core::ChildRole::ParamsField)))) {
			if(Token.IsIdentifier) ParamIndices.emplace(Token.Text, Count++);
			// 名前の無い可変仮引数の番号
			else if(Token.Text == "." && Count == Body.VariadicParam) ++Count;
		}
		if(Body.VariadicParam != std::numeric_limits<uint32_t>::max()) {
			ParamIndices.emplace(GetReading().VariadicParam, Body.VariadicParam);
		}
	}
	const std::string_view Text = GetView(GetFieldChild(Body.Def, Core::ChildRole::Val));
	const std::vector<MacroToken> Tokens = TokenizeMacroBody(Text);
	Flows->ArgNodes = Body.ParamCount * 2;
	// 値の流れるノードの追加
	const auto AddNode = [&Flows] -> uint32_t {
		// 番号の上限の検査
		if(Flows->ArgNodes == std::numeric_limits<uint32_t>::max()) {
			throw std::length_error("macro argument flow exceeds its node range");
		}
		// 追加したノードの番号の返戻
		return Flows->ArgNodes++;
	};
	Flows->ParamUses.assign(Body.ParamCount, 0);
	constexpr uint32_t None = std::numeric_limits<uint32_t>::max();
	constexpr uint8_t Stringized = static_cast<uint8_t>(MacroUse::Stringized);
	constexpr uint8_t Pasted = static_cast<uint8_t>(MacroUse::Pasted) | static_cast<uint8_t>(MacroUse::Half);
	const uint32_t Output = AddNode(); // 展開の結果のノード
	// 仮引数のトークンは直属の実引数へ，ネストした実引数は外側へ辺で渡し，子孫の仮引数集合を複写しない
	struct CallFrame {
		uint32_t Node; // 現在の項又は囲みの内側のノード
		uint32_t Text; // 現在の実引数の，可変長の実引数を並べる項でない最後の項のノード
		size_t Call = std::string::npos; // 呼出の番号（呼出でなければ番兵）
		uint32_t Previous = std::numeric_limits<uint32_t>::max(); // 呼出先の値の前に並ぶ値のノード（無ければ番兵）
		uint32_t Number = 0; // 現在の実引数の番号の下限
		uint32_t Optionals = 0; // 可変長の実引数の有る時だけ現れたカンマの数
		uint32_t Splices = 0; // 並べた可変長の実引数の数
		bool IsOptional = false; // 可変長の実引数のグループか
		bool IsElided = false; // 直前のカンマが，可変長の実引数の無い時に省かれるか
		bool IsAdded = false; // 現在の項を加え終え，次のトークンから新しい項とするか
		bool IsSolid = false; // 現在の項が空に為らないか
		bool IsLeading = true; // 現在の実引数又は囲みのトークンを未だ読んで居ないか
		MacroOperand Operand{}; // 現在の実引数又は囲みの演算子の読取の状態
	};
	std::vector<CallFrame> Calls{{Output, Output}};
	const std::string_view Optional = GetReading().VariadicOptional;
	uint32_t Prior = None, Previous = None; // 直前の値と，其の前に並ぶ値のノード（次のトークンと値が続かなければ番兵）
	bool IsPriorLeading = false; // 直前の値が，属するノードの最初のトークンか
	uint32_t Product = None; // 読取中の連結の結果のノード（連結の外なら番兵）
	bool IsProductLeading = false, IsBlank = true; // 読取中の連結が属するノードの最初のトークンかと，展開の結果が空に為り得るか
	size_t OptionalClose = Tokens.size(); // 直前に閉じた可変長の実引数のグループの閉括弧の位置
	// 値の括弧の外の演算子を加える関数
	const auto AddOperator = [&Flows](const CallFrame &Frame, const int8_t Prec) -> void {
		// 結合を争う演算子の追加
		if(Prec < AtomPrec) Flows->Operators.push_back({Frame.Node, Prec, Frame.IsOptional});
		// 終了
		return;
	};
	// 仮引数の番号の取得関数
	const auto FindParam = [&](const size_t Pos) -> uint32_t {
		// 仮引数でないトークンの返戻
		if(Pos >= Tokens.size() || !Tokens[Pos].IsIdentifier) return std::numeric_limits<uint32_t>::max();
		const std::unordered_map<std::string_view, uint32_t>::const_iterator Found = ParamIndices.find(Tokens[Pos].Text);
		// 綴りの一致する仮引数の番号の返戻
		return Found == ParamIndices.end() ? std::numeric_limits<uint32_t>::max() : Found->second;
	};
	// 隣のトークンを連結する演算子かの判定
	// カンマの直後の演算子は，可変長の実引数が無い時にカンマを省くマーカーで，トークンを連結しない
	const auto IsPaste = [&](const size_t Pos) -> bool {
		// 連結の綴りとカンマの有無の返戻
		return Pos < Tokens.size() && GetProfile().IsSpelling(Tokens[Pos].Text, Core::Word::MacroConcatenation) &&
		!(Pos && Tokens[Pos - 1].Text == ",");
	};
	// 次のトークンが実引数列の開括弧かの判定
	const auto IsCalled = [&Tokens](const size_t Pos) -> bool {
		// 直後の開括弧の有無の返戻
		return Pos + 1 < Tokens.size() && Tokens[Pos + 1].Text == "(";
	};
	// 次のトークンが実引数列又は並ぶ値の始まりかの判定
	const auto IsFollowed = [&](const size_t Pos) -> bool {
		// 直後の開括弧又は値の有無の返戻
		return IsCalled(Pos) || Pos + 1 < Tokens.size() && Tokens[Pos + 1].IsIdentifier && Tokens[Pos + 1].Text != Optional;
	};
	// 呼出の現在の項を確定する関数
	const auto AddArgument = [&Flows](const CallFrame &Call) -> void {
		// 並べた可変長の実引数の後にトークンの無い項の終了
		if(Call.IsAdded) return;
		Flows->Calls[Call.Call].Args.push_back({Call.Node, Call.Number, Call.Optionals, Call.Splices, false, Call.IsSolid});
		Flows->HasOptionals = Flows->HasOptionals || Call.Optionals;
		// 終了
		return;
	};
	// 同じ呼出の次の項を始める関数
	// 前の項の中の番号の定まらないカンマは，後の項の番号も定まらなくする
	const auto StartArgument = [&](CallFrame &Call) -> void {
		// 次の項のノードの追加
		const uint32_t Next = AddNode();
		Flows->ArgFlows.push_back({Call.Node, Next, MacroFlow::Next, false});
		Flows->ArgFlows.push_back({Next, Flows->Calls[Call.Call].Container, MacroFlow::Inner, false});
		Call.Node = Next;
		Call.IsAdded = Call.IsSolid = false;
		// 終了
		return;
	};
	// 並ぶ２つの値を，後の値を実引数列とし得る呼出として記録する関数
	const auto JoinValues = [&](const uint32_t Before, const uint32_t After, const uint32_t Container) -> void {
		// 前の値を呼出先とする記録の追加
		Flows->Calls.push_back({Before, Container, None, false, static_cast<uint16_t>(MacroTrait::Opening), {{After}}});
		// 終了
		return;
	};
	// 名前（空なら流れる元のノード）の値を現在のノードへ流し，呼出又は並ぶ値に為り得る時だけ値のノードを作る関数
	const auto AddValue =
	[&](const size_t Pos, const std::string_view Name, const uint32_t From, const MacroFlow Kind, const bool IsLeading) -> void {
		// 値の流れる辺の追加
		const auto AddFlow = [&](const MacroArgFlow &Flow) -> void {
			// 名前は使用位置の定義で，其の他はノードで値を決める
			if(Name.empty()) Flows->ArgFlows.push_back(Flow);
			else Flows->Names.emplace_back(Name, Flow);
			// 終了
			return;
		};
		const CallFrame &Frame = Calls.back();
		const uint32_t Container = Frame.Text;
		AddFlow({From, Frame.Node, Kind, IsLeading, IsCalled(Pos), false, static_cast<bool>(Frame.Operand.Depth), !Frame.IsSolid});
		Previous = std::exchange(Prior, None);
		IsPriorLeading = IsLeading;
		// 他の値と並ばない値の終了
		if(Previous == None && !IsFollowed(Pos)) return;
		Prior = AddNode();
		AddFlow({From, Prior, Kind == MacroFlow::Splice ? MacroFlow::Param : Kind, true, false, true});
		if(Previous != None) JoinValues(Previous, Prior, Container);
		// 終了
		return;
	};
	for(size_t Pos = 0; Pos < Tokens.size(); ++Pos) {
		const MacroToken &Token = Tokens[Pos];
		CallFrame &Current = Calls.back();
		// 連結の演算子の両側の仮引数は，実引数のトークンを展開の後の文脈の分からないトークンへ渡す
		// 可変長の実引数のグループは連結の被演算子と為る仮引数と同じに扱い，グループの中の端のトークンを連結する
		if(GetProfile().IsSpelling(Token.Text, Core::Word::MacroConcatenation)) {
			if(!IsPaste(Pos)) continue;
			AddOperator(Current, ReadMacroOperator(Text, Token, Current.Operand));
			const size_t Before = Pos - 1 == OptionalClose ? Pos - 2 : Pos - 1;
			const size_t After = Pos + 1 < Tokens.size() && Tokens[Pos + 1].Text == Optional ? Pos + 3 : Pos + 1;
			for(const size_t Side : {Before, After}) {
				if(const uint32_t Param = FindParam(Side); Param != std::numeric_limits<uint32_t>::max()) Flows->ParamUses[Param] |= Pasted;
				else if(Side < Tokens.size() && !Tokens[Side].IsOpaque && IsIdentifierChar(Tokens[Side].Text.front())) {
					Flows->Halves.push_back(StoreName(Tokens[Side].Text));
				}
			}
			continue;
		}
		// 可変長の実引数のグループの名前は，中のトークンを外側の列へ置く
		if(Token.Text == Optional && IsCalled(Pos)) {
			Prior = Previous = None;
			continue;
		}
		if(Current.IsAdded && Token.Text != "," && Token.Text != ")") {
			// 並べた可変長の実引数の後のトークンは，新しい項に属する
			StartArgument(Current);
			Current.Text = Current.Node;
			Current.IsLeading = false;
		}
		// 実引数の区切，対の閉括弧と，可変長の実引数のグループの開括弧は，値のトークンでない
		if(
			!(Token.Text == ")" && Calls.size() > 1) && !(Token.Text == "," && Current.Call != std::string::npos) &&
			!(Token.Text == "(" && Pos && Tokens[Pos - 1].Text == Optional)
		) AddOperator(Current, ReadMacroOperator(Text, Token, Current.Operand));
		const bool IsNested = static_cast<bool>(Current.Operand.Depth); // 角括弧・波括弧の中か
		if(!Token.IsOpaque && IsIdentifierChar(Token.Text.front())) {
			const bool IsLeading = std::exchange(Current.IsLeading, false);
			const uint32_t Param = FindParam(Pos);
			if(Param == std::numeric_limits<uint32_t>::max()) Flows->Words.emplace_back(Current.Node, StoreName(Token.Text));
			if(Pos && IsPaste(Pos - 1) || IsPaste(Pos + 1)) {
				// 連結の項の値は，被演算子の仮引数の値と，綴りを繋いで作る名前の値とする
				if(Product == None) {
					Product = AddNode();
					IsProductLeading = IsLeading;
					Flows->Products.push_back(Product);
					Flows->Traits.emplace_back(Product, static_cast<uint16_t>(MacroTrait::Blank));
				}
				if(Param != std::numeric_limits<uint32_t>::max()) {
					Flows->ArgFlows.push_back({Param, Current.Node, MacroFlow::Param, IsLeading, false, false, IsNested});
					Flows->ArgFlows.push_back({Param, Product, MacroFlow::Param, true, false, true});
				}
				if(IsPaste(Pos + 1)) continue;
				const uint32_t Joined = std::exchange(Product, None);
				if(Param != std::numeric_limits<uint32_t>::max()) {
					// 作った名前は，最後の被演算子の残りの括弧の列を実引数列とし得る
					const uint32_t Rest = AddNode();
					Flows->ArgFlows.push_back({Param, Rest, MacroFlow::Param, true, false, true});
					Flows->Calls.push_back({Joined, Joined, None, false, static_cast<uint16_t>(MacroTrait::Grouped), {{Rest}}});
				}
				AddValue(Pos, {}, Joined, MacroFlow::Result, IsProductLeading);
			} else if(Param != std::numeric_limits<uint32_t>::max()) {
				// 呼出の実引数列へ直に並べる可変長の実引数は，文字の項と分けて１つの項とする
				const bool IsSplice = Param == Body.VariadicParam && Current.Call != std::string::npos;
				if(IsSplice && !IsLeading) {
					AddArgument(Current);
					StartArgument(Current);
				}
				AddValue(Pos, {}, Param, IsSplice ? MacroFlow::Splice : MacroFlow::Param, IsLeading);
				if(Prior != None) Flows->Traits.emplace_back(Prior, static_cast<uint16_t>(MacroTrait::Blank));
				if(!IsSplice) continue;
				// 可変長の実引数の有る時だけ現れるカンマは，並べる項の前には必ず在る
				const uint32_t Elided = Current.IsElided ? 1 : 0;
				Flows->Calls[Current.Call].Args.push_back(
					{Current.Node, Current.Number + Current.Optionals + Elided, 0, Current.Splices++, true}
				);
				Flows->HasSplices = true;
				Current.Optionals += Elided;
				Current.IsElided = false;
				Current.IsAdded = true;
			} else if(Token.IsIdentifier) AddValue(Pos, StoreName(Token.Text), 0, MacroFlow::Result, IsLeading);
			else {
				Prior = Previous = None;
				Current.IsSolid = true;
				IsBlank = IsBlank && Calls.size() > 1;
			}
			continue;
		}
		const uint32_t Called = std::exchange(Prior, None), Before = std::exchange(Previous, None);
		if(Token.Text == "(") {
			// 可変長の実引数のグループは，外側と同じノードへ中のトークンを置く
			if(Pos && Tokens[Pos - 1].Text == Optional) {
				CallFrame Group = Current;
				Group.IsOptional = true;
				Calls.push_back(Group);
				continue;
			}
			const bool IsLeading = std::exchange(Current.IsLeading, false);
			const uint32_t Outer = Current.Node, Inner = AddNode();
			Flows->ArgFlows.push_back({Inner, Outer, Called == None ? MacroFlow::Tokens : MacroFlow::Inner, false});
			// 定義の有る名前の呼出は，実引数列を展開の結果に残さない
			if(Called == None || !Tokens[Pos - 1].IsIdentifier || FindParam(Pos - 1) != None || Pos > 1 && IsPaste(Pos - 2)) {
				Flows->Traits.emplace_back(Outer, static_cast<uint16_t>(MacroTrait::Grouped));
			}
			CallFrame Call{Inner, Inner};
			if(Called == None) {
				if(IsLeading) Flows->Traits.emplace_back(Outer, static_cast<uint16_t>(MacroTrait::Opening));
				Current.IsSolid = true;
				IsBlank = IsBlank && Calls.size() > 1;
			} else {
				Call.Call = Flows->Calls.size();
				Call.Previous = Before;
				Flows->Calls.push_back({Called, Outer, None, IsPriorLeading, 0, {}, IsNested, !Current.IsSolid});
			}
			Calls.push_back(Call);
			continue;
		}
		if(Token.Text == ")" && Calls.size() > 1) {
			CallFrame Call = Current;
			Calls.pop_back();
			CallFrame &Outer = Calls.back();
			if(Call.IsOptional) {
				// 中のカンマは，可変長の実引数の有る時だけ後の項の番号を進める
				const uint32_t Inside = Call.Number - Outer.Number;
				if(Inside) AddArgument(Call);
				Call.Number = Outer.Number;
				Call.Optionals += Inside;
				Call.IsAdded = Call.IsAdded || Inside;
				Call.IsSolid = Outer.IsSolid && !Call.IsAdded;
				Call.IsOptional = false;
				Outer = Call;
				OptionalClose = Pos;
			} else if(Call.Call != std::string::npos) {
				AddOperator(Call, Call.Operand.GetEndPrec());
				if(!Flows->Calls[Call.Call].Args.empty() || !Call.IsLeading) AddArgument(Call);
				Previous = Call.Previous;
				IsPriorLeading = Flows->Calls[Call.Call].IsLeading;
				if(Previous == None && !IsFollowed(Pos)) continue;
				// 展開の結果は，前の値の実引数列又は次の実引数列の呼出先に為り得る
				Flows->Calls[Call.Call].Following = Prior = AddNode();
				if(Previous == None) continue;
				for(const MacroArg &Arg : Flows->Calls[Call.Call].Args) Flows->ArgFlows.push_back({Arg.Node, Prior, MacroFlow::Inner, false});
				JoinValues(Previous, Prior, Outer.Node);
			} else AddOperator(Outer, Outer.Operand.CloseGroup(Call.Operand));
			continue;
		}
		if(Token.Text == ",") {
			if(Current.Call != std::string::npos) {
				AddOperator(Current, Current.Operand.GetEndPrec());
				Current.Operand = {};
				AddArgument(Current);
				StartArgument(Current);
				const bool IsElided =
				Pos + 1 < Tokens.size() && GetProfile().IsSpelling(Tokens[Pos + 1].Text, Core::Word::MacroConcatenation) &&
				Body.VariadicParam != std::numeric_limits<uint32_t>::max() && FindParam(Pos + 2) == Body.VariadicParam;
				if(!IsElided) ++Current.Number;
				// 次のトークンと連結する可変長の実引数は，並べる項に為らない
				else if(IsPaste(Pos + 3)) ++Current.Optionals;
				else Current.IsElided = true;
				Current.Text = Current.Node;
				Current.IsLeading = true;
				continue;
			}
			// 可変長の実引数のグループの中と展開の結果の直属のカンマは，外側の呼出の実引数を区切り得る
			if(Current.Node == Output) Flows->Traits.emplace_back(Output, static_cast<uint16_t>(MacroTrait::Split));
		} else if(!Token.IsOpaque && GetProfile().IsSpelling(Token.Text, Core::Word::MacroStringizing)) {
			// 文字列化の演算子と其の仮引数又は可変長の実引数のグループは，１つの文字列のトークンと為る
			if(const uint32_t Param = FindParam(Pos + 1); Param != std::numeric_limits<uint32_t>::max()) {
				Flows->ParamUses[Param] |= Stringized;
				++Pos;
			} else if(Pos + 1 < Tokens.size() && Tokens[Pos + 1].Text == Optional && IsCalled(Pos + 1)) {
				size_t Depth = 1;
				for(Pos += 3; Pos < Tokens.size(); ++Pos) {
					if(const uint32_t Inside = FindParam(Pos); Inside != std::numeric_limits<uint32_t>::max()) {
						Flows->ParamUses[Inside] |= Stringized;
					} else if(Tokens[Pos].Text == "(") ++Depth;
					else if(Tokens[Pos].Text == ")" && !--Depth) break;
				}
			}
		}
		Current.IsLeading = false;
		Current.IsSolid = true;
		IsBlank = IsBlank && Calls.size() > 1;
	}
	if(IsBlank) Flows->Traits.emplace_back(Output, static_cast<uint16_t>(MacroTrait::Blank));
	NameData->HasPastedNames = NameData->HasPastedNames || !Flows->Products.empty();
	AddOperator(Calls.front(), Calls.front().Operand.GetEndPrec());
	// 閉じて居ない置換本体の呼出も，展開の後のトークンで閉じ得る呼出として確定する
	for(; Calls.size() > 1; Calls.pop_back()) {
		const CallFrame &Call = Calls.back();
		if(Call.IsOptional) continue;
		Flows->Traits.emplace_back(Output, static_cast<uint16_t>(MacroTrait::Unclosed));
		AddOperator(Calls.front(), UnsettledPrec);
		if(Call.Call != std::string::npos) {
			if(!Flows->Calls[Call.Call].Args.empty() || !Call.IsLeading) AddArgument(Call);
			Flows->ArgFlows.push_back({Flows->Calls[Call.Call].Callee, Output, MacroFlow::Result, false});
		}
	}
	Flows->IsPlaced.assign(Body.ParamCount, false);
	for(const MacroArgFlow &Flow : Flows->ArgFlows) if(Flow.From < Body.ParamCount) Flows->IsPlaced[Flow.From] = true;
	Body.Flows = std::move(Flows);
	// 完成した流れの返戻
	return *Body.Flows;
}

/**
 * 条件枝毎の前処理状態の収集関数
 * 各枝の変更名だけを戻し，合流では到達する枝の一致を取る
 * 通常の宣言は此の状態を変更しない
 * ノード数 V，ディレクティブのテキストの総長 B，ディレクティブ数 M，条件のネストの深さ D，名前の長さ L に対し O(V + B + M D (L + log(M + 1)))
 * @throws std::bad_alloc 状態と走査列を確保出来ない場合
 * @throws std::length_error 状態又は走査列が上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
void ParsedTree::CollectMacroStates() const {
	// 収集済又は木が無い場合の終了
	if(Syntax.HasMacroStates || !IsParsed()) return;
	// 未反映編集の再解析は，世代の表を確保する前に済ませる
	const TSNode Root = GetRoot();
	NameData = std::make_unique<NameTables>();
	RecordNodeRelations();
	if(!Syntax.Relations->HasMacroCandidates) {
		Syntax.HasMacroStates = true;
		// マクロの状態を変えるノードが無い木の終了
		return;
	}
	// 条件が調べる名前は，入力の最初から外部の定義が有り得る（整形仕様 5.7.2）
	for(const ParsedChild &Part : Syntax.Relations->Children) {
		if(!Is(Part.Node, Core::Role::PreprocBranch)) continue;
		const TSNode Tested = GetFieldChild(Part.Node, Core::ChildRole::Name);
		TSNode Cond = GetFieldChild(Part.Node, Core::ChildRole::Cond);
		if(ts_node_is_null(Cond)) Cond = Tested;
		// 定義の有無を調べる演算子とヘッダー名を除く，名前の構文だけの走査（真偽の語は，値としては名前でない）
		for(std::vector<TSNode> Words{Cond}; !Words.empty();) {
			const TSNode Word = Words.back();
			Words.pop_back();
			if(!Is(Word, Core::Role::Identifier)) {
				for(const ParsedChild &Child : GetChildrenOf(Word)) if(Child.IsNamed) Words.push_back(Child.Node);
				continue;
			}
			const std::string_view Name = GetView(Word);
			const bool IsLiteral = GetProfile().IsSpelling(Name, Core::Word::True) || GetProfile().IsSpelling(Name, Core::Word::False);
			if(
				(
					!IsLiteral || ts_node_eq(Word, Tested) ||
					GetProfile().IsSpelling(GetView(ts_node_child(GetParentOf(Word), 0)), Core::Word::PreprocDefined)
				) && GetMacroDef(Name, 0).State == MacroState::Undefined
			) NameData->MacroDefs[StoreName(Name)].push_back({0, 0, MacroState::Unknown, {}, false, {}, MacroState::Unknown, true});
		}
	}
	// 分岐毎の定義の合流
	struct Vote {
		MacroDef Outer; // 分岐の全体の前の定義
		MacroDef Before; // 次の枝へ渡る定義（先の枝の条件の否定が示す状態を含む）
		MacroDef Joined; // 到達した分岐から合流した定義
		size_t Count = 0; // 合流した分岐の数
		size_t IncludeCount = 0; // 合流済の枝の内，取込の有る物の数
	};
	// 前処理分岐の状態
	struct Branch {
		std::unordered_map<std::string_view, Vote> Names;
		std::unordered_set<std::string_view> Changed;
		std::string_view Denied; // 後の枝と何れの枝も選ばれない経路で未定義と確定する名前（無ければ空）
		uint32_t Epoch;
		uint32_t Start;
		size_t Count = 0;
		bool CanContinue = true;
		bool IsReachable = true;
		size_t IncludeCount = 0; // 取込の有る到達済の枝の数
	};
	// 走査の訪問状態
	struct Visit {
		TSNode Node;
		uint8_t Phase; // ０は進入，１は条件の判定，２は各枝の終了，３は分岐全体の合流
	};
	std::vector<Branch> Branches;
	std::vector<Visit> Pending{{Root, 0}};
	uint32_t Epoch = 0;
	// 条件の否定が示す名前の未定義の状態
	const auto GetDenied = [&Epoch](const uint32_t Pos) -> MacroDef {
		// 取消済と同じ状態の返戻
		return {Pos, Epoch, MacroState::Cancelled, {}, false};
	};
	// 位置と世代を除く全ての事実が等しい定義かの判定関数
	const auto IsSameDef = [](const MacroDef &Left, const MacroDef &Right) -> bool {
		// 状態と置換本体の一致の返戻
		return Left.State == Right.State && Left.InputState == Right.InputState && Left.IsRedefinable == Right.IsRedefinable &&
		Left.Alias == Right.Alias && Left.IsFunctionLike == Right.IsFunctionLike && Left.Body == Right.Body;
	};
	// 名前を変えなかった到達済の枝を，分岐の前の定義で合流する関数
	const auto JoinUnchanged = [](const Branch &Frame, Vote &Val) -> void {
		// 全ての枝を合流した名前の終了
		if(Val.Count >= Frame.Count) return;
		if(!Val.Count) Val.Joined = Val.Before;
		else JoinMacroDef(Val.Before, Val.Joined);
		if(Val.IncludeCount < Frame.IncludeCount) {
			Val.Joined.State = MacroState::Unknown;
			Val.Joined.IsRedefinable = true;
		}
		Val.Count = Frame.Count;
		Val.IncludeCount = Frame.IncludeCount;
		// 終了
		return;
	};
	// 位置から有効な定義を記録する関数
	const auto Append = [&](const std::string_view Name, MacroDef Def, const uint32_t Pos) -> void {
		Def.Start = Pos;
		Def.Epoch = Epoch;
		NameData->MacroDefs[Name].push_back(std::move(Def));
		// 終了
		return;
	};
	// 最も内側の分岐へ定義を記録する関数（外側の分岐へは，内側の合流で渡す）
	const auto Record = [&](const std::string_view Name, MacroDef Def, const uint32_t Pos) -> void {
		if(!Branches.empty()) {
			Branch &Frame = Branches.back();
			if(!Frame.Names.contains(Name)) {
				const MacroDef Before = GetMacroDef(Name, Frame.Start);
				Frame.Names.emplace(Name, Vote{Before, Before, Before});
			}
			Frame.Changed.insert(Name);
		}
		Append(Name, std::move(Def), Pos);
		// 終了
		return;
	};
	// 記録時に確定した部分木のフラグを読み，状態を変えないコードの降下を省く
	const auto HasMacroDescendant = [this](const ParsedChild &Child) -> bool {
		// 同じ子の列内の格納先に対応するフラグの返戻
		return Syntax.Relations->HasMacroSubtree[static_cast<size_t>(&Child - Syntax.Relations->Children.data())];
	};
	while(!Pending.empty()) {
		const Visit Item = Pending.back();
		Pending.pop_back();
		const TSNode Node = Item.Node;
		const uint32_t Start = GetStart(Node), End = GetEnd(Node);
		if(Item.Phase == 2) {
			Branch &Frame = Branches.back();
			const TSNode Alt = GetFieldChild(Node, Core::ChildRole::Alternative);
			const uint32_t Pos = ts_node_is_null(Alt) ? End : GetStart(Alt);
			// 否定の示す状態は後の枝だけに及ぶ為，先の枝を分岐の前の定義で合流する
			if(!Frame.Denied.empty()) JoinUnchanged(Frame, Frame.Names.at(Frame.Denied));
			if(Frame.IsReachable) ++Frame.Count;
			const bool HasInclude = Frame.IsReachable && Epoch != Frame.Epoch;
			if(HasInclude) ++Frame.IncludeCount;
			for(const std::string_view Name : Frame.Changed) {
				Vote &Val = Frame.Names.at(Name);
				const MacroDef Current = GetMacroDef(Name, Pos);
				if(Frame.IsReachable) {
					if(!Val.Count) Val.Joined = Current;
					else JoinMacroDef(Current, Val.Joined);
					++Val.Count;
					if(HasInclude) ++Val.IncludeCount;
				}
				if(Name == Frame.Denied) Val.Before = GetDenied(Pos);
				MacroDef Before = Val.Before;
				Before.Start = Pos;
				Before.Epoch = Frame.Epoch;
				NameData->MacroDefs[Name].push_back(std::move(Before));
			}
			Frame.Changed.clear();
			Frame.Denied = {};
			Epoch = Frame.Epoch;
			NameData->MacroEpochs.emplace_back(Pos, Epoch);
			continue;
		}
		if(Item.Phase == 3) { // 前処理の条件分岐の全体を合流する段階
			Branch Frame = std::move(Branches.back());
			Branches.pop_back();
			if(Frame.CanContinue) ++Frame.Count;
			Epoch = Frame.IncludeCount ? End : Frame.Epoch;
			NameData->MacroEpochs.emplace_back(End, Epoch);
			for(auto &[Name, Val] : Frame.Names) {
				JoinUnchanged(Frame, Val);
				// 取込の後に確定し直した名前は，同じ状態へ戻っても外側へ渡す
				if(!Frame.IncludeCount && IsSameDef(Val.Outer, Val.Joined)) Append(Name, std::move(Val.Joined), End);
				else Record(Name, std::move(Val.Joined), End);
			}
			continue;
		}
		if(Item.Phase == 1) {
			Branch &Frame = Branches.back();
			TSNode Cond = GetFieldChild(Node, Core::ChildRole::Cond);
			if(ts_node_is_null(Cond)) Cond = GetFieldChild(Node, Core::ChildRole::Name);
			const std::string_view Directive = GetView(ts_node_child(Node, 0)), Text = GetView(Cond);
			const std::vector<MacroToken> Tokens = TokenizeMacroBody(Text);
			// 条件の値は，０又は１と確定した整数のリテラルを基数・桁区切・型接尾辞に依らず読む
			std::optional<bool> IsTrue;
			std::string_view Tested; // 定義の有無だけを調べる，未確定の名前（無ければ空）
			bool IsTestedDefined = false; // 其の名前の定義の有る時に条件が真に為るか
			if(GetProfile().IsSpelling(Directive, Core::Word::PreprocAlternateBranch)) IsTrue = true;
			else if(const std::optional<bool> Unit = GetProfile().ReadUnitInt(Text)) IsTrue = Unit;
			else if(
				GetProfile().IsSpelling(Directive, Core::Word::PreprocDefinedBranch) ||
				GetProfile().IsSpelling(Directive, Core::Word::PreprocUndefinedBranch)
			) {
				IsTestedDefined = GetProfile().IsSpelling(Directive, Core::Word::PreprocDefinedBranch);
				if(const MacroDef Def = GetMacroDef(Text, Start); Def.State != MacroState::Unknown) {
					IsTrue = Def.State == MacroState::Defined == IsTestedDefined;
				} else Tested = StoreName(Text);
			} else {
				size_t At = 0;
				bool IsNegated = false;
				while(At < Tokens.size() && (Tokens[At].Text == "!" || Tokens[At].Text == "(")) {
					if(Tokens[At].Text == "!") IsNegated ^= true;
					++At;
				}
				const bool IsDefined = At < Tokens.size() && GetProfile().IsSpelling(Tokens[At].Text, Core::Word::PreprocDefined);
				if(IsDefined) {
					++At;
					if(At < Tokens.size() && Tokens[At].Text == "(") ++At;
				}
				if(At < Tokens.size()) {
					const MacroToken Token = Tokens[At++];
					while(At < Tokens.size() && Tokens[At].Text == ")") ++At;
					if(At == Tokens.size()) {
						if(const std::optional<bool> Unit = GetProfile().ReadUnitInt(Token.Text)) IsTrue = Unit;
						else if(Token.IsIdentifier) {
							if(const MacroDef Def = GetMacroDef(Token.Text, Start); Def.State != MacroState::Unknown) {
								if(IsDefined) IsTrue = Def.State == MacroState::Defined;
								// 置換されない名前は，真を表す綴りだけを真と読む
								else if(Def.State != MacroState::Defined) IsTrue = GetProfile().IsSpelling(Token.Text, Core::Word::True);
								else IsTrue = GetProfile().ReadUnitInt(Def.Alias);
							} else if(IsDefined) {
								Tested = StoreName(Token.Text);
								IsTestedDefined = !IsNegated;
							}
						}
					}
				}
				if(IsTrue && IsNegated) IsTrue = !*IsTrue;
			}
			Frame.IsReachable = Frame.CanContinue && IsTrue != false;
			Frame.CanContinue = Frame.CanContinue && IsTrue != true;
			// 条件が偽と示す名前を，其の枝の始まり又は後の枝から未定義と確定する（整形仕様 5.7.2）
			if(Frame.IsReachable && !Tested.empty()) {
				Record(Tested, IsTestedDefined ? GetMacroDef(Tested, Start) : GetDenied(Start), Start);
				if(IsTestedDefined) Frame.Denied = Tested;
			}
			Pending.push_back({Node, 2});
			const TSNode Alt = GetFieldChild(Node, Core::ChildRole::Alternative);
			const std::span<const ParsedChild> Children = GetChildrenOf(Node);
			for(size_t Idx = Children.size(); Idx; --Idx) {
				if(
					const TSNode Child = Children[Idx - 1].Node;
					HasMacroDescendant(Children[Idx - 1]) && ts_node_is_named(Child) && !ts_node_eq(Child, Alt) && !ts_node_eq(Child, Cond)
				) Pending.push_back({Child, 0});
			}
			continue;
		}
		if(Is(Node, Core::Role::PreprocConditional)) {
			Branches.push_back({{}, {}, {}, Epoch, Start});
			Pending.push_back({Node, 3}); // 子の各枝を読んだ後に条件分岐全体を合流する
			std::vector<TSNode> Arms;
			for(TSNode Arm = Node; !ts_node_is_null(Arm); Arm = GetFieldChild(Arm, Core::ChildRole::Alternative)) Arms.push_back(Arm);
			for(std::vector<TSNode>::const_reverse_iterator It = Arms.crbegin(); It != Arms.crend(); ++It) Pending.push_back({*It, 1});
			continue;
		}
		// ヘッダーユニットのインポートは，`#include` と同じくヘッダーのマクロを導入する
		const bool IsImport = Is(Node, Core::Role::ImportDeclNode);
		const TSNode Path = GetFieldChild(Node, Core::ChildRole::Path);
		if(IsImport && ts_node_is_null(Path)) {
			// 名前付モジュールのインポートは，マクロを導入せず宣言だけを加える
			NameData->FirstModuleImport = std::min(NameData->FirstModuleImport, End);
			continue;
		}
		// 一般のディレクティブの名前（`#` と其の後の空白を除く）
		std::string_view Directive =
		Is(Node, Core::Role::PreprocCall) ? GetView(GetFieldChild(Node, Core::ChildRole::DirectiveField)) : std::string_view();
		Directive.remove_prefix(std::min(Directive.find_first_not_of("# \t"), Directive.size()));
		if(
			IsImport || Is(Node, Core::Role::PreprocInclude) ||
			std::ranges::find(GetReading().InclusionDirectives, Directive) != GetReading().InclusionDirectives.end()
		) {
			const std::string_view Header = GetView(Path);
			const bool IsBoolHeader = !GetReading().BoolNameHeader.empty() && Header == GetReading().BoolNameHeader;
			// 真偽値の名前を定義しない標準ヘッダーは，インクルードの前の定義を引き継ぐ
			const MacroDef True = IsBoolHeader ? GetMacroDef(GetRules().GetSpelling(Core::Word::True), Start) : MacroDef{};
			const MacroDef False = IsBoolHeader ? GetMacroDef(GetRules().GetSpelling(Core::Word::False), Start) : MacroDef{};
			// ディレクティブの効果は其の終わりから及ぼす（同じ位置から始まる親のノードの照会を，前に置いたコメントの有無で変えない）
			Epoch = End;
			NameData->MacroEpochs.emplace_back(End, Epoch);
			if(IsBoolHeader) {
				Record(GetRules().GetSpelling(Core::Word::True), True, End);
				Record(GetRules().GetSpelling(Core::Word::False), False, End);
			}
			continue;
		}
		const bool IsDef = Is(Node, Core::Role::MacroDef);
		const bool IsUndef = !Directive.empty() && Directive == GetReading().UndefinitionDirective;
		if(IsDef || IsUndef) {
			const std::vector<MacroToken> Names =
			TokenizeMacroBody(GetView(GetFieldChild(Node, IsDef ? Core::ChildRole::Name : Core::ChildRole::ArgField)));
			if(Names.size() != 1 || !Names.front().IsIdentifier) continue;
			const std::string_view Name = StoreName(Names.front().Text);
			MacroDef Def{Start, Epoch, IsDef ? MacroState::Defined : MacroState::Cancelled, {}, Is(Node, Core::Role::PreprocFunctionDef)};
			Def.InputState = IsDef ? MacroState::Defined : MacroState::Undefined;
			if(IsDef) {
				const std::vector<MacroToken> Tokens = TokenizeMacroBody(GetView(GetFieldChild(Node, Core::ChildRole::Val)));
				if(!Def.IsFunctionLike && Tokens.size() == 1) if(const MacroToken &Token = Tokens.front(); !Token.IsOpaque) {
					Def.Alias = StoreName(Token.Text);
				}
				Def.Body = ReadMacroBody(Node, Tokens);
			}
			Record(Name, std::move(Def), End);
			continue;
		}
		if(Is(Node, Core::Role::SrcLeaf)) continue;
		const std::span<const ParsedChild> Children = GetChildrenOf(Node);
		for(size_t Idx = Children.size(); Idx; --Idx) {
			if(const TSNode Child = Children[Idx - 1].Node; HasMacroDescendant(Children[Idx - 1]) && ts_node_is_named(Child)) {
				Pending.push_back({Child, 0});
			}
		}
	}
	Syntax.HasMacroStates = true;
	// 終了
	return;
}

/**
 * 解析用に補った改行と其の後の同じ行のコメントを飛ばした位置の取得関数
 * 補った改行は原文に無い為，行末に数えず其の後の空白と同じ行の解析済のコメントを飛ばし，続くコメントからは其のコメントの表の位置を継ぐ
 * 飛ばす補った改行の数 K，読み飛ばす空白の長さ B，空白の記法の総長 S，補った改行の数 I，範囲の表の要素数 N に対し O(K log(I + N + 1) + B S)
 * @param Spans 原文順のコメントの範囲の表（`From` 以降の要素は行末の位置を確定済）
 * @param Pos 後の空白とコメントを飛ばした位置
 * @param From 表の中で続くコメントを探す始まり
 * @return 補った改行の後の空白と同じ行のコメントを飛ばした位置（補った改行が無ければ `Pos`）
 */
uint32_t ParsedTree::SkipInsertedBreaks(
	const std::vector<CommentSpan> &Spans,
	const uint32_t Pos,
	const std::vector<CommentSpan>::const_iterator From
) const {
	// 補った改行の後の空白の読飛し
	const std::string_view Code = GetCodeText();
	uint32_t Scan = Pos;
	while(Scan < Code.size() && Code[Scan] == '\n' && std::binary_search(InsertedBreaks.begin(), InsertedBreaks.end(), Scan)) {
		Scan = TextEdit::SkipSpaceRight(Code, GetReading(), Scan + 1);
		const std::vector<CommentSpan>::const_iterator Following = std::lower_bound(
			From,
			Spans.end(),
			Scan,
			[](const CommentSpan &Entry, const uint32_t At) -> bool {
				// コメントの始まりとの比較の返戻
				return Entry.Start < At;
			}
		);
		// 続くコメントが確定済の行末の位置の返戻
		if(Following != Spans.end() && Following->Start == Scan && Following->End > Scan) return Following->LineEnd;
	}
	// 補った改行を飛ばした位置の返戻
	return Scan;
}

/**
 * コメントの種類の判定の共通関数
 * 行の前に空白とブロックコメントだけが在れば行頭，後に空白とコメントだけが続いて改行（PHP は閉タグ `?>` も）に至れば行末とする
 * 解析用の本文へ移したコメントは，移した先の前後の字に依らず，記録した種類とする
 * 範囲の表の要素数 N に対し O(log N)（表に無いコメントだけ其の場で前後の空白と補った改行を見る）
 * @param Spans 原文順のコメントの範囲の表
 * @param Start コメントの本文の始まり
 * @param End コメントの本文の終わり
 * @param IsAtLineStart 行頭に在るか（不要なら `nullptr`）
 * @param AfterComments 後の空白と解析済コメントを飛ばした位置（不要なら `nullptr`）
 * @return 原文でのコメントの種類
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
CommentKind ParsedTree::ClassifyComment(
	const std::vector<CommentSpan> &Spans,
	const uint32_t Start,
	const uint32_t End,
	bool *const IsAtLineStart,
	uint32_t *const AfterComments
) const {
	// コメントの前後の本文の参照
	const std::string &Self = *this;
	// 表の中の対象の位置（前後の並びの状態は表が持つ）
	const std::vector<CommentSpan>::const_iterator Span = std::lower_bound(
		Spans.begin(),
		Spans.end(),
		Start,
		[](const CommentSpan &Entry, const uint32_t Pos) -> bool {
			// コメントの始まりとの比較の返戻
			return Entry.Start < Pos;
		}
	);
	// 同じ行の前が行頭かブロックコメントだけかと，後の空白とコメントを飛ばした位置と，更に解析用に補った改行を飛ばした位置
	uint32_t Run, Scan;
	const bool IsLineHead = [&] -> bool {
		// 記録済のコメントの行頭の状態の返戻
		if(Span != Spans.end() && Span->Start == Start) {
			const bool IsHead = Span->IsLineHead;
			Run = Span->RunEnd;
			Scan = Span->LineEnd;
			// 収集済の行頭の状態の返戻
			return IsHead;
		}
		// 表に無いコメントの前後の空白の確認
		const uint32_t Lead = TextEdit::SkipSpaceLeft(Self, GetReading(), Start);
		const bool IsHead = !Lead || Self[Lead - 1] == '\n';
		Run = TextEdit::SkipSpaceRight(Self, GetReading(), End);
		Scan = SkipInsertedBreaks(Spans, Run, Span);
		// 行頭の状態の返戻
		return IsHead;
	}();
	// 所属の判定へ渡す位置は解析用に補った改行も境界として残す
	if(AfterComments) *AfterComments = Run;
	// 行コメントの本文を終えるテキスト（PHP の閉タグ `?>`）はコードの行を終える為，行末に数える
	const size_t CodeEnd = GetCodeText().size();
	const std::string_view Terminator = GetRules().Notation.LineCommentTerminator;
	const bool IsAtLineEnd = Scan >= CodeEnd || Self[Scan] == '\n' || Self[Scan] == '\r' ||
	!Terminator.empty() && !Self.compare(Scan, Terminator.size(), Terminator);
	// 行頭の状態を求めた呼出側への引渡（文中のコメントは種類から行頭かを引けない）
	if(IsAtLineStart) *IsAtLineStart = IsLineHead;
	// 移したコメントの記録した種類の返戻
	if(Span != Spans.end() && Span->Start == Start && Span->Kind) return *Span->Kind;
	// 種類の返戻
	return !IsAtLineEnd ? CommentKind::Inline : IsLineHead ? CommentKind::OwnLine : CommentKind::Trailing;
}

/**
 * コメントのノードとトークンの隙間に残ったコメントの範囲の収集関数（整形仕様 8.1）
 * スキャナーがノードにせずトークンの間の隙間へ残した囲み・行コメントも，隙間のテキストから拾う
 * 隙間は文法のコメントの記法の開始記号で始まる物だけとし，文字列等の内部のテキストを保つノードの中の隙間（テキストの一部）は読まない
 * 同じ木の世代ではコメントノード・隙間・祖先・後続兄弟を１度だけ収集し，照会する本体の範囲を絞る
 * ノード数 V とテキスト長 N に対し初回 O(V + N)，コメント範囲数 C に対し以後 O(C log(C + 1))
 * @param BodyEnd PHP の本体の終わり（其の後の地の文の中の物は，パーサーがコメントと読んでも地の文の為に集めない）
 * @return 位置順の範囲（末尾の改行を除く）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
std::vector<std::pair<uint32_t, uint32_t>> ParsedTree::CollectCommentRanges(const uint32_t BodyEnd) const {
	// 構文木を持たないテキストの返戻
	if(!IsParsed()) return {};
	// 親子・フィールド・コメントの事実を同じカーソルの１度の訪問から得る
	RecordNodeRelations();
	const std::string_view Text = *this;
	// 本体の範囲だけを返戻し，PHP の地の文を同じ木の別のコメント照会に混ぜない
	std::vector<std::pair<uint32_t, uint32_t>> Ranges;
	for(const CommentFacts::Range &Range : Syntax.Comments->Ranges) {
		if(Range.At < BodyEnd) {
			if(
				const uint32_t End = !ts_node_is_null(Range.GapHost) && BodyEnd < Range.End ?
				static_cast<uint32_t>(Text.find_last_not_of(" \t\r\n", BodyEnd - 1) + 1) :
				Range.End;
				Range.Start < End
			) Ranges.emplace_back(Range.Start, End);
		}
	}
	std::sort(Ranges.begin(), Ranges.end());
	Ranges.erase(std::unique(Ranges.begin(), Ranges.end()), Ranges.end());
	// 範囲の返戻
	return Ranges;
}

/**
 * 原文順のコメントの範囲の表の取得関数
 * コメントの種類の判定（行頭・行末で前後のコメントを飛ばす）を二分探索にし，位置からノードを引き直す費用を避ける
 * 木の世代毎に１度だけ作り，木・本文の差替で捨てる（並列の区間へ入る前に呼ぶ事）
 * ノード数 V，コメント数 C，位置と隙間の読取量 R，補った改行の数 I，退避したコメントの数 E，デコードデータの数 D に対し初回 O(V + (C + E) log(C + 1) + C log(D + 1) + R + I log(I + C + 1))，以後 O(1)
 * @return 始まりと，末尾の改行を除いた終わりの対の列（始まりの順）
 * @throws std::bad_alloc コメントの位置表のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
const std::vector<ParsedTree::CommentSpan> &ParsedTree::GetCommentSpans() const {
	// 原文順のコメントの範囲の表の取得
	if(!Syntax.HasCommentSpans) {
		// 未反映の編集が有れば此処で再解析が走り，表とマーカーを捨てる為，マーカーは作った後に立てる
		if(IsParsed()) {
			const ReadingRules &Reading = GetReading();
			if(!Syntax.HasCommentNodes) CollectCommentRanges(0);
			const std::string_view Code = GetCodeText();
			// 原文順に，同じ行の前のコメントを継いだ行頭の判定（`/* a */ /* b */` の `/* b */` も行頭）と，密着して並ぶコメントの始まり
			// 読めない構文と空のマクロの使用を置き換えたコメントは同じ行のコードの為，前後のコメントは其の行の状態を継がない（整形仕様 5.4，8.1.1）
			const auto IsCode = [this, &Reading](const CommentSpan &Span) -> bool {
				const LexemeRestoration *const Original = GetRestorationAt(Span.Start, Span.End, true);
				// 元の綴りを記録したコメントかの返戻
				return Original && (Original->IsMacroAttribute || Reading.CanMisreadCustomProperties);
			};
			for(size_t Idx = 0; Idx < Syntax.CommentSpans.size(); ++Idx) {
				CommentSpan &Span = Syntax.CommentSpans[Idx];
				const uint32_t Lead = TextEdit::SkipSpaceLeft(*this, Reading, Span.Start);
				Span.IsLineHead =
				!Lead || at(Lead - 1) == '\n' || Idx && Syntax.CommentSpans[Idx - 1].End == Lead && Syntax.CommentSpans[Idx - 1].IsLineHead &&
				!IsCode(Syntax.CommentSpans[Idx - 1]);
				if(Idx && Syntax.CommentSpans[Idx - 1].End == Span.Start) Span.JointStart = Syntax.CommentSpans[Idx - 1].JointStart;
			}
			// 逆順に，後の空白と続くコメントを飛ばした位置と，更に補った改行を飛ばした位置（鎖の末尾から継ぎ，補った改行の後も続くコメントから継ぐ）と，密着して並ぶコメントの終わり
			for(size_t Idx = Syntax.CommentSpans.size(); Idx--;) {
				CommentSpan &Span = Syntax.CommentSpans[Idx];
				const uint32_t After = TextEdit::SkipSpaceRight(Code, Reading, Span.End);
				const bool IsChained = Idx + 1 < Syntax.CommentSpans.size() && Syntax.CommentSpans[Idx + 1].Start == After &&
				Syntax.CommentSpans[Idx + 1].End > After && !IsCode(Syntax.CommentSpans[Idx + 1]);
				if(IsChained && After == Span.End) Span.JointEnd = Syntax.CommentSpans[Idx + 1].JointEnd;
				Span.RunEnd = IsChained ? Syntax.CommentSpans[Idx + 1].RunEnd : After;
				Span.LineEnd = IsChained ?
				Syntax.CommentSpans[Idx + 1].LineEnd :
				SkipInsertedBreaks(Syntax.CommentSpans, After, Syntax.CommentSpans.cbegin() + static_cast<std::ptrdiff_t>(Idx + 1));
			}
			// 解析用の本文へ移したコメントの種類の対応付
			for(const EscapedComment &Comment : EscapedComments) if(Comment.Placed) {
				const std::vector<CommentSpan>::iterator Span =
				std::ranges::lower_bound(Syntax.CommentSpans, *Comment.Placed, std::less<uint32_t>(), &CommentSpan::Start);
				if(Span != Syntax.CommentSpans.end() && Span->Start == *Comment.Placed) Span->Kind = Comment.Kind;
			}
		}
		Syntax.HasCommentSpans = true;
	}
	// コメントの範囲の表の返戻
	return Syntax.CommentSpans;
}

/**
 * コードの行を終える最初の改行の検索関数
 * コメントの中の改行と，解析用に補った改行は，コードの行を終えない（整形仕様 2.2，5.2）
 * 範囲の長さ G，コメントの総数 C，補った改行の総数 I と範囲の中の数 K に対し O(G + log(C + 1) + K log(I + 1))（コメントの範囲の表を作る初回の費用は `GetCommentSpans` と同じ）
 * @param From 範囲の始まり
 * @param To 範囲の終わり
 * @return 改行の位置（無ければ空）
 * @throws std::bad_alloc コメントの位置表のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
std::optional<uint32_t> ParsedTree::FindLineBreak(const uint32_t From, const uint32_t To) const {
	const std::string_view Text = std::string_view(*this).substr(0, To);
	// 位置以後の，原文に在る最初の改行の検索
	const auto FindSrcBreak = [this, Text](const uint32_t Pos) -> size_t {
		size_t Found = Text.find('\n', Pos);
		while(Found != std::string_view::npos && std::ranges::binary_search(InsertedBreaks, Found)) Found = Text.find('\n', Found + 1);
		// 改行の位置か範囲の終わりの返戻
		return std::min(Found, Text.size());
	};
	size_t Break = FindSrcBreak(From);
	// 改行の無い範囲の返戻
	if(Break == Text.size()) return std::nullopt;
	// 改行を含むコメントの後からの検索
	const std::vector<CommentSpan> &Comments = GetCommentSpans();
	for(
		std::vector<CommentSpan>::const_iterator Comment =
		std::ranges::lower_bound(Comments, From, std::less<uint32_t>(), &CommentSpan::Start);
		Comment != Comments.end() && Comment->Start < Break;
		++Comment
	) if(Comment->End > Break) Break = FindSrcBreak(Comment->End);
	// コメントの外の改行の返戻
	return Break < Text.size() ? std::optional<uint32_t>(static_cast<uint32_t>(Break)) : std::nullopt;
}

/**
 * 原文でのコメントの種類の判定関数
 * 行の前に空白とブロックコメントだけが在れば行頭，後に空白とコメントだけが続いて改行（PHP は閉タグ `?>` も）に至れば行末とする
 * ノード数 N とコメント数 C に対し初回 O(N)，以後 O(log(C + 1))
 * @param Comment コメントのノード
 * @return 原文でのコメントの種類
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
CommentKind ParsedTree::GetKindOf(const TSNode Comment) const {
	// コメントの本文の範囲（表と同じキーで引く為，末尾の改行とエラー回復の頭の空白を除いた位置）
	const std::pair<uint32_t, uint32_t> Range = GetCommentRangeOf(Comment);
	// 種類の返戻
	return ClassifyComment(GetCommentSpans(), Range.first, Range.second);
}

/**
 * 指定された役割を持つ最初の名前付子ノード取得関数
 * 直接の子数 C に対し O(C)
 * @param Node 親ノード
 * @param Role 子の役割
 * @return 対応する最初の名前付子ノード（無ければ空ノード）
 */
TSNode ParsedTree::GetFirstNamedChild(const TSNode Node, const Core::Role Role) const {
	// 対応する項目の探索
	TSNode Found{};
	ForEachNamedChild(
		Node,
		[&](const TSNode Child) -> bool {
			// 対象の役割を持つ子の探索
			if(Is(Child, Role)) Found = Child;
			// 役割を持つ最初の子を見付ける迄読み続ける事の返戻
			return ts_node_is_null(Found);
		}
	);
	// 役割を持つ最初の子（無ければ空）の返戻
	return Found;
}

/**
 * 修飾と型引数を除いた，定義の名前の取得関数
 * 名前の修飾と型引数の段数 D，１段の名前の照会費用 Q に対し O(D×Q)
 * @param Node 名前の子を持つ定義のノード
 * @return 定義の名前（名前が無ければ空）
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 */
std::string_view ParsedTree::GetDefinedName(const TSNode Node) const {
	// 最も内側の名前の探索
	TSNode Name{};
	for(
		TSNode Part = GetFieldChild(Node, Core::ChildRole::Name);
		!ts_node_is_null(Part);
		Part = GetFieldChild(Part, Core::ChildRole::Name)
	) Name = Part;
	// 定義の名前の返戻
	return GetView(Name);
}

/**
 * 使用位置で最寄の宣言の束縛の取得関数
 * 新しい所属・名前・有効区間の初回は宣言収集費用 C と所属の照合費用 Q を加え，共有済なら名前長 B，所属区間数 K，使用区間数 E に対し平均 O(B + log(K + 1) + log(E + 1))
 * @param Name 名前
 * @param Use 使用位置
 * @return 使用位置で有効な最寄の束縛，曖昧なら未確定，無ければ無
 * @throws std::bad_alloc 導入経路のメモリーを確保出来ない場合
 * @throws std::length_error 導入経路の要素数上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
const ParsedTree::NameBinding *ParsedTree::GetNameBinding(const std::string_view Name, const uint32_t Use) const {
	// 使用する名前の宣言の収集
	// 使う名前が在る時だけ，型と値の遮蔽を共通に解決する表を作る
	if(!Syntax.HasNameBindings && !Syntax.IsCollectingNames) CollectDeclaredNames();
	// 木が無い場合の返戻
	if(!NameData || NameData->Bindings.empty()) return nullptr;
	const NameBinding *const Region = NameData->Regions.Find(Use);
	const size_t StartScope = Region ? Region->Namespace : 0;
	if(!Syntax.IsCollectingNames) {
		const std::pmr::unordered_map<std::string_view, NameCache> &Results = NameData->Bindings[StartScope].NameResults;
		if(
			const std::pmr::unordered_map<std::string_view, NameCache>::const_iterator Found = Results.find(Name);
			Found != Results.end()
		// 同じ所属・名前・有効区間で照合を終えた束縛の返戻
		) if(const NameResolution *Cached = NameCache::Find(Found->second.Resolved, Use); Cached) return Cached->Binding;
	}
	NameResolution Result;
	const NameBinding *Pending = nullptr;
	size_t PendingTier = 0;
	static constexpr NameBinding Unknown{0, 0, false, 0, false};
	// ディレクティブの導入名は最も近い共通の外側で直接の宣言と合わせて解決する
	for(size_t Scope = StartScope;;) {
		const NameResolution Inherited = GetInheritedBinding(Scope, Name, Use, Pending ? PendingTier : 0);
		Result.End = std::min(Result.End, Inherited.End);
		Scope = Inherited.Scope;
		const size_t Tier = Inherited.Tier;
		const NameBinding *const Binding = Inherited.Binding;
		// 名前の無い所属を飛ばした時も，導入の階層へ達した候補を外側へ持ち越さない
		if(!Binding) {
			Result.Binding = Pending;
			break;
		}
		// ローカルの束縛又はクラス内の最寄の束縛
		if(!Binding->IsMember || NameData->Bindings[Scope].IsClass) {
			Result.Binding = Binding;
			break;
		}
		if(!Pending || NameData->Bindings[Tier].Depth > NameData->Bindings[PendingTier].Depth) {
			Pending = Binding;
			PendingTier = Tier;
		} else if(
			Tier == PendingTier && Pending->Origin != Binding->Origin &&
			!(Pending->Target != std::string::npos && Pending->Target == Binding->Target)
		) Pending = &Unknown;
		// 導入の探索階層へ到達した束縛
		if(Pending && PendingTier == Scope) {
			Result.Binding = Pending;
			break;
		}
		if(!Scope) break;
		Scope = NameData->Bindings[Scope].Parent;
	}
	if(!Syntax.IsCollectingNames && !IsReadingNamesInParallel) {
		NameData->Bindings[StartScope].NameResults[StoreName(Name)].Resolved.emplace(Use, Result);
	}
	// 有効区間で確定した最寄の束縛（無ければ無）の返戻
	return Result.Binding;
}

/**
 * 束縛で確定した型引数付宣言の構造の取得関数
 * 文全体が宣言済の型と型引数と単一の導入名から成る場合だけ，比較・シフト・エラーの読違を型の構造へ戻す
 * 閉じのトークンの分割と空白で構造を変えない
 * 候補のノード数 N，トークン数 T，名前のバイト数 B，束縛照会の総費用 Q に対し O(N + T + B + Q)
 * @param Node 宣言又は式文の候補
 * @param DeclaredName 確定した導入名の格納先
 * @return 型・型引数・宣言子の先行順の投影計画（未確定なら空）
 * @throws std::bad_alloc 束縛又は投影計画のメモリーを確保出来ない場合
 * @throws std::length_error 投影計画の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
std::vector<ParsedTree::TemplatePart> ParsedTree::ReadTemplateDecl(const TSNode Node, TSNode &DeclaredName) const {
	// 型の宣言の修復の準備
	using Core::ChildRole;
	using Core::Role;
	const GrammarProfile &Profile = GetProfile();
	// 宣言又は式文でない候補の返戻
	if(!Is(Node, Role::ExprStmt) && !Is(Node, Role::LeadingConstDecl)) return {};
	// 型の定義の本体を候補として再走査せず，宣言の型の範囲だけで絞る
	// 型本体と型引数の無い候補の返戻
	if(
		const TSNode Type = Is(Node, Role::LeadingConstDecl) ? GetFieldChild(Node, ChildRole::Type) : Node;
		Is(Type, Role::ClassLike) || GetView(Type).find('<') == std::string_view::npos
	) return {};
	const TemplateSymbols &Symbols = GetTemplateSymbols();
	// 宣言の読違を修復しない文法の返戻
	if(!Profile.GetProjectionChecks(Symbols.Binary).CanReadTemplateDecl) return {};
	// 修復対象のトークンの範囲と名前・基本型の区分
	struct Token {
		uint32_t Start;
		uint32_t End;
		TSSymbol Symbol;
		bool IsName;
		bool IsPrimitive;
		TSNode Original;
	};
	std::vector<Token> Tokens;
	bool IsMissing = false;
	size_t Bytes = 0;
	WalkChildrenCursor(
		Node,
		[&](const TSNode Part) -> bool {
			// トークンの収集
			if(Is(Part, Role::Comment)) {
				for(const unsigned char Char : GetView(Part)) Bytes += !std::isspace(Char);
				// コメントをトークンに含めず，子へ降りない事の返戻
				return false;
			}
			if(ts_node_is_missing(Part)) {
				IsMissing = true;
				// 欠落したトークンから子へ降りない事の返戻
				return false;
			}
			// 葉以外は子のトークンを読む事の返戻
			if(ts_node_child_count(Part)) return true;
			const uint32_t Start = ts_node_start_byte(Part), End = ts_node_end_byte(Part);
			const std::string_view Text = GetView(Part);
			// 結合した閉じは，後で文全体の対応が確定した場合だけ採用する
			if(!Text.empty() && Text.find_first_not_of('>') == std::string_view::npos) for(uint32_t Pos = Start; Pos < End; ++Pos) {
				Tokens.push_back({Pos, Pos + 1, Profile.GetTokenSymbol(">"), false, false, Part});
			} else {
				Tokens.push_back(
					{
						Start,
						End,
						ts_node_symbol(Part),
						Is(Part, Role::Identifier) || Is(Part, Role::NamespaceName) || Is(Part, Role::TypeName),
						Is(Part, Role::PrimitiveType),
						Part
					}
				);
			}
			for(const unsigned char Char : Text) Bytes += !std::isspace(Char);
			// 葉の後の子は無い事の返戻
			return false;
		}
	);
	// 欠落又は宣言に足りないトークン列の返戻
	if(IsMissing || Tokens.size() < 5) return {}; // 型・名前・２つの山括弧・文終端の最小の５トークン
	// 修復のトークンを積む関数
	const auto TextOf = [&](const size_t Idx) -> std::string_view {
		// 対象トークンの原文の返戻
		return std::string_view(*this).substr(Tokens[Idx].Start, Tokens[Idx].End - Tokens[Idx].Start);
	};
	// 導入名と終端が無い物，又は宣言子がマクロに置換される候補の返戻
	if(
		TextOf(Tokens.size() - 1) != ";" || !Tokens[Tokens.size() - 2].IsName ||
		HasMacroBinding(TextOf(Tokens.size() - 2), Tokens[Tokens.size() - 2].Start)
	) return {};
	// パーサーが読み飛ばしたコードも含め，文全体のトークンを覆う事を確認する
	size_t CodeBytes = 0;
	for(const unsigned char Char : GetView(Node)) CodeBytes += !std::isspace(Char);
	// 元のコードを完全には覆わない候補の返戻
	if(Bytes != CodeBytes) return {};
	std::vector<size_t> Closes(Tokens.size(), std::string::npos), Opens;
	for(size_t Idx = 0; Idx + 2 < Tokens.size(); ++Idx) {
		if(TextOf(Idx) == "<") Opens.push_back(Idx);
		else if(TextOf(Idx) == ">") {
			// 対応する開きの無い候補の返戻
			if(Opens.empty()) return {};
			Closes[Opens.back()] = Idx;
			Opens.pop_back();
		}
	}
	// 閉じの足りない候補の返戻
	if(!Opens.empty()) return {};
	const TSSymbol Declaration = Symbols.Declaration, Qualified = Symbols.Qualified, Template = Symbols.Template;
	const TSSymbol Arguments = Symbols.Arguments, TypeName = Symbols.TypeName, NamespaceName = Symbols.NamespaceName;
	// 型の構造を投影する記号の無い文法の返戻
	if(!Declaration || !Symbols.Identifier || !Qualified || !Template || !Arguments || !TypeName || !NamespaceName) return {};
	// 修復の文法の記号を選ぶ関数
	const auto Field = [&](const ChildRole Role) -> uint64_t {
		// 投影可能なフィールドのビットの返戻
		return Role == ChildRole::None ? 0 : uint64_t{1} << static_cast<uint8_t>(Role) & Profile.GetChildRoleMask();
	};
	const uint64_t ScopeField = Profile.GetFieldBits(ChildRole::ScopeField);
	std::vector<TemplatePart> Parts;
	// 宣言子の修復結果を組み立てる関数
	const auto Add = [&](
		const uint32_t Parent,
		const size_t Begin,
		const size_t End,
		const TSSymbol Symbol,
		const uint64_t Fields,
		const bool IsLeaf
	) -> uint32_t {
		// 宣言子の修復結果への追加
		const uint32_t Id = static_cast<uint32_t>(Parts.size());
		Parts.push_back({Symbol, Tokens[Begin].Start, Tokens[End - 1].End, Parent, Fields, IsLeaf});
		// 追加した構造の番号の返戻
		return Id;
	};
	Add(std::numeric_limits<uint32_t>::max(), 0, Tokens.size(), Declaration, 0, false);
	// 宣言子の修復の作業区間（右から積み，原文順に作る部分型又はトークン）
	struct Task {
		size_t Begin;
		size_t End;
		uint32_t Parent;
		uint64_t Fields;
		TSSymbol Symbol; // ０は型の構文，其の他は葉
	};
	std::vector<Task> Pending{
		{Tokens.size() - 1, Tokens.size(), 0, 0, Tokens.back().Symbol},
		{Tokens.size() - 2, Tokens.size() - 1, 0, Field(ChildRole::Declarator), Symbols.Identifier},
		{0, Tokens.size() - 2, 0, Field(ChildRole::Type), 0}
	};
	std::vector<Task> Children;
	while(!Pending.empty()) {
		const Task Cur = Pending.back();
		Pending.pop_back();
		if(Cur.Symbol) {
			Add(Cur.Parent, Cur.Begin, Cur.End, Cur.Symbol, Cur.Fields, true);
			continue;
		}
		size_t NameEnd = Cur.Begin;
		std::string Name;
		if(TextOf(NameEnd) == "::") Name = std::string(TextOf(NameEnd++));
		while(NameEnd < Cur.End && (Tokens[NameEnd].IsName || Tokens[NameEnd].IsPrimitive)) {
			// マクロに置換される名前の候補の返戻
			if(HasMacroBinding(TextOf(NameEnd), Tokens[NameEnd].Start)) return {};
			Name += TextOf(NameEnd++);
			if(NameEnd == Cur.End || TextOf(NameEnd) != "::") break;
			Name += TextOf(NameEnd++);
		}
		// 名前又は基本型で終わらない名前の並びの返戻
		if(NameEnd == Cur.Begin || NameEnd > Cur.End || !Tokens[NameEnd - 1].IsName && !Tokens[NameEnd - 1].IsPrimitive) return {};
		const bool HasArguments = NameEnd < Cur.End && TextOf(NameEnd) == "<" && Closes[NameEnd] == Cur.End - 1;
		// 宣言の型引数の外に別の演算が残る候補の返戻
		if((NameEnd != Cur.End || !Cur.Parent) && !HasArguments) return {};
		if(
			const uint32_t Use = Tokens[Cur.Begin].Start;
			HasArguments ? !IsDeclaredTemplateName(Name, Use) : !Tokens[Cur.Begin].IsPrimitive && !IsDeclaredTypeName(Name, Use)
		// 使用位置で型と確定しない名前の候補の返戻
		) return {};
		// 修飾名は右の名前へ繋ぎ，型引数の型と値のフィールドを混同しない
		uint32_t Parent = Cur.Parent;
		uint64_t Fields = Cur.Fields;
		size_t Begin = Cur.Begin;
		if(TextOf(Begin) == "::") {
			Parent = Add(Parent, Begin, Cur.End, Qualified, Fields, false);
			Add(Parent, Begin, Begin + 1, Tokens[Begin].Symbol, 0, true);
			Fields = Field(ChildRole::Name);
			++Begin;
		}
		while(Begin + 1 < NameEnd) {
			Parent = Add(Parent, Begin, Cur.End, Qualified, Fields, false);
			Add(Parent, Begin, Begin + 1, NamespaceName, ScopeField, true);
			Add(Parent, Begin + 1, Begin + 2, Tokens[Begin + 1].Symbol, 0, true);
			Fields = Field(ChildRole::Name);
			Begin += 2;
		}
		if(!HasArguments) {
			Add(Parent, Begin, Cur.End, Tokens[Begin].IsPrimitive ? Tokens[Begin].Symbol : TypeName, Fields, true);
			continue;
		}
		Parent = Add(Parent, Begin, Cur.End, Template, Fields, false);
		Add(Parent, Begin, NameEnd, TypeName, Field(ChildRole::Name), true);
		Parent = Add(Parent, NameEnd, Cur.End, Arguments, Field(ChildRole::Args), false);
		Add(Parent, NameEnd, NameEnd + 1, Tokens[NameEnd].Symbol, 0, true);
		Children.clear();
		for(size_t Arg = NameEnd + 1, Pos = Arg; Pos < Cur.End; ++Pos) {
			if(TextOf(Pos) == "<") {
				Pos = Closes[Pos];
				continue;
			}
			if(TextOf(Pos) == "," || Pos == Cur.End - 1) {
				// 空の型引数を持つ候補の返戻
				if(Pos == Arg) return {};
				Children.push_back({Arg, Pos, Parent, 0, 0});
				Children.push_back({Pos, Pos + 1, Parent, 0, Tokens[Pos].Symbol});
				Arg = Pos + 1;
			}
		}
		Pending.insert(Pending.end(), Children.rbegin(), Children.rend());
	}
	DeclaredName = Tokens[Tokens.size() - 2].Original;
	// 同じ宣言へ確定した構造だけの返戻
	return Parts;
}

/**
 * 修飾先を含む使用位置の束縛の取得関数
 * 修飾の要素数 P と束縛の解決費用 Q に対し O(PQ)
 * @param Name 修飾付又は修飾の無い名前
 * @param Use 使用位置
 * @return 可視の束縛，未確定の修飾先なら無
 * @throws std::bad_alloc 束縛のメモリーを確保出来ない場合
 * @throws std::length_error 束縛の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
const ParsedTree::NameBinding *ParsedTree::GetQualifiedNameBinding(const std::string_view Name, const uint32_t Use) const {
	// 限定名の区切位置の取得
	const size_t Separator = Name.rfind("::");
	// 修飾の無い名前は既存の有効範囲の探索を共有する返戻
	if(Separator == std::string_view::npos) return GetNameBinding(Name, Use);
	if(!Syntax.HasNameBindings && !Syntax.IsCollectingNames) CollectDeclaredNames();
	const size_t Scope = Separator ? ResolveNameScope(Name.substr(0, Separator), Use) : 0;
	// 解決した修飾先の宣言の返戻（最も外の修飾はローカルの遮蔽を受けない）
	return Scope == std::string::npos ? nullptr : GetScopeBinding(Scope, Name.substr(Separator + 2), Use, true);
}

/**
 * 限定名が指すクラス・列挙型又は名前空間の所属の解決関数
 * 限定名の要素数 P，各要素の束縛の解決費用 Q に対し O(PQ)
 * @param Name 限定名（依存する型引数は解決しない）
 * @param Use 使用位置
 * @return 確定した所属，解決出来なければ `std::string::npos`
 * @throws std::bad_alloc 導入経路のメモリーを確保出来ない場合
 * @throws std::length_error 導入経路の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
size_t ParsedTree::ResolveNameScope(std::string_view Name, const uint32_t Use) const {
	// 限定名の各部の空白の除去
	// 名前と区切の前後の空白だけを除き，型引数の中を限定名として読まない
	const auto Trim = [](const std::string_view Text) -> std::string_view {
		// 名前の前後の空白の除去
		const size_t Pos = Text.find_first_not_of(" \t\r\n");
		// 空の名前又は前後の空白を除いた名前の返戻
		return Pos == std::string_view::npos ? std::string_view{} : Text.substr(Pos, Text.find_last_not_of(" \t\r\n") - Pos + 1);
	};
	Name = Trim(Name);
	// 依存する限定名の解決を見送る返戻
	if(Name.empty() || Name.find_first_of("<>()[]*&") != std::string_view::npos) return std::string::npos;
	bool IsQualified = Name.starts_with("::");
	size_t Scope = 0;
	if(IsQualified) Name.remove_prefix(2);
	while(!Name.empty()) {
		const size_t End = Name.find("::");
		const std::string_view Part = Trim(Name.substr(0, End));
		const NameBinding *const Binding = IsQualified ? GetScopeBinding(Scope, Part, Use, true) : GetNameBinding(Part, Use);
		// 確定した所属を持たない名前の返戻
		if(!Binding || !Binding->IsKnown || Binding->Target == std::string::npos) return std::string::npos;
		Scope = Binding->Target;
		// 限定名の最後の所属の返戻
		if(End == std::string_view::npos) return Scope;
		IsQualified = true;
		Name.remove_prefix(End + 2);
	}
	// 未確定の所属の返戻
	return std::string::npos;
}

/**
 * 使う位置で有効な型宣言を同じファイルに持つ名前かの判定関数
 * 修飾の要素数 P と束縛の解決費用 Q に対し O(PQ)
 * @param Name 修飾付又は修飾の無い名前
 * @param Use 使う位置
 * @return 最寄の束縛が型なら `true`
 * @throws std::bad_alloc 導入経路のメモリーを確保出来ない場合
 * @throws std::length_error 導入経路の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParsedTree::IsDeclaredTypeName(const std::string_view Name, const uint32_t Use) const {
	const NameBinding *const Binding = GetQualifiedNameBinding(Name, Use);
	// 最寄の束縛の区分の返戻（同じ名前のマクロの置換は，宣言より先に働く）
	return Binding && Binding->IsKnown && Binding->IsType && !IsMacroUse(Name, Use);
}

/**
 * 使用位置を囲む名前空間へ未読のヘッダー・モジュールが足す同名の宣言で，外側の束縛が隠され得るかの判定関数
 * 名前空間は開き直せる為，ヘッダー・モジュールより後の本体は，其の名前空間の全ての宣言を持つとは限らない（整形仕様 2.1）
 * 所属の深さ H と１つの所属の照会費用 Q に対し O(HQ)
 * @param Name 修飾付又は修飾の無い名前
 * @param Use 使用位置
 * @return 束縛を持つ所属より内側に，ヘッダー・モジュールより後の名前空間が在れば `true`
 * @throws std::bad_alloc 導入経路のメモリーを確保出来ない場合
 * @throws std::length_error 導入経路の要素数上限を超える場合
 */
bool ParsedTree::CanHeaderHideName(std::string_view Name, const uint32_t Use) const {
	// 大域の所属から始まる限定名と，未読のヘッダー・モジュールより前の使用の返戻
	if(Name.starts_with("::") || !GetMacroEpoch(Use) && Use < NameData->FirstModuleImport) return false;
	Name = Name.substr(0, Name.find("::"));
	Name = Name.substr(0, Name.find_first_of(" \t\r\n"));
	const NameBinding *const Region = NameData->Regions.Find(Use);
	for(size_t Scope = Region ? Region->Namespace : 0; Scope; Scope = NameData->Bindings[Scope].Parent) {
		// 使用位置に最も近い宣言を持つ所属の返戻
		if(GetScopeBinding(Scope, Name, Use, false)) return false;
		// 本体の中で宣言の揃うクラスより外側に在る名前空間の返戻
		if(!NameData->Bindings[Scope].IsClass && !NameData->Bindings[Scope].IsEnum) return true;
	}
	// 名前空間を隔てない束縛の返戻
	return false;
}

/**
 * 最寄の束縛が値又はテンプレートでない型と確定する名前かの判定関数
 * 修飾の要素数 P と束縛の解決費用 Q に対し O(PQ)
 * @param Name 修飾付又は修飾の無い名前
 * @param Use 使う位置
 * @param IsType 型の名前を問うか（偽は値の名前を問う）
 * @return マクロの置換が無く，使う位置より前の宣言から問う区分と確定すれば `true`
 * @throws std::bad_alloc 導入経路のメモリーを確保出来ない場合
 * @throws std::length_error 導入経路の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParsedTree::IsSettledName(const std::string_view Name, const uint32_t Use, const bool IsType) const {
	const NameBinding *const Binding = GetQualifiedNameBinding(Name, Use);
	// 最寄の束縛の区分の返戻
	return Binding && Binding->IsKnown && Binding->IsType == IsType && !Binding->IsNamespace && !(IsType && Binding->IsTemplate) &&
	Binding->Origin != Use && !HasMacroBinding(Name, Use) && !CanHeaderHideName(Name, Use);
}

/**
 * 宣言又は宣言の型の位置から型と確定した名前かの判定関数
 * 入力に束縛の無い名前も，同じ宣言又は有効範囲の中の先の宣言が型の位置に置けば，其の位置から型と確定する
 * 名前の中の空白は，語を区切る物だけを区別する（折返の有無で判定を変えない，整形仕様 2.3）
 * 宣言の候補の総数 D，名前の長さの和 L，修飾の要素数 P，束縛の解決費用 Q に対し初回 O(D(log(D + 1) + Q) + L)，再照会は O(PQ + log(D + 1))
 * @param Name 名前のノード
 * @return 型の名前なら `true`
 * @throws std::bad_alloc 位置の表又は導入経路のメモリーを確保出来ない場合
 * @throws std::length_error 位置の表又は導入経路の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParsedTree::IsKnownTypeName(const TSNode Name) const {
	const uint32_t Use = GetStart(Name);
	// 入力の束縛を持つ名前の区分の返戻
	if(const NameBinding *const Binding = GetQualifiedNameBinding(GetView(Name), Use)) {
		return Binding->IsKnown && Binding->IsType && !IsMacroUse(GetView(Name), Use);
	}
	// 語を区切る空白だけを１つのスペースで残した，名前の綴りの取得
	const auto GetSpelling = [this](const TSNode Node) -> std::string {
		std::string Spelling;
		bool HasGap = false; // 直前に空白が在るか
		for(const char Char : GetView(Node)) {
			const bool IsSpace = std::isspace(static_cast<unsigned char>(Char));
			if(!IsSpace) {
				if(HasGap && !Spelling.empty() && IsWordChar(Spelling.back()) && IsWordChar(Char)) Spelling.push_back(' ');
				Spelling.push_back(Char);
			}
			HasGap = IsSpace;
		}
		// 折返に依らない綴りの返戻
		return Spelling;
	};
	RecordNodeRelations();
	std::optional<TypeUseMap> &Uses = Syntax.Relations->TypeUses;
	if(!Uses) {
		Uses.emplace();
		for(const uint32_t Relation : Syntax.Relations->DeclCandidates) {
			const ParsedChild &Decl = GetNodeAt(Relation);
			if(!Is(Decl.Node, Core::Role::PotentialExprDecl) || Decl.HasError || IsAmbiguousDecl(Decl.Node)) continue;
			const TSNode Type = GetFieldChild(Decl.Node, Core::ChildRole::Type);
			if(
				!Is(Type, Core::Role::TypeName) && !Is(Type, Core::Role::QualifiedIdentifier) &&
				!Is(Type, Core::Role::TemplateInstantiationType)
			) continue;
			// 有効範囲は入れ子に為る為，記録済の範囲の内側を省いて重ならない昇順の列とする
			std::vector<std::pair<uint32_t, uint32_t>> &Spans = (*Uses)[GetSpelling(Type)];
			if(Spans.empty() || Spans.back().second <= Decl.GetStart()) Spans.emplace_back(Decl.GetStart(), GetEnd(GetParentOf(Decl.Node)));
		}
	}
	const TypeUseMap::const_iterator Found = Uses->find(GetSpelling(Name));
	// 宣言の型の位置に無い名前の返戻
	if(Found == Uses->end()) return false;
	const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Next =
	std::ranges::upper_bound(Found->second, Use, {}, &std::pair<uint32_t, uint32_t>::first);
	// 使う位置を含む有効範囲を持つかの返戻
	return Next != Found->second.begin() && Use < std::prev(Next)->second;
}

/**
 * 使用位置で有効な型のテンプレート名かの判定関数
 * 修飾の要素数 P と束縛の解決費用 Q に対し O(PQ)
 * @param Name 修飾付又は修飾の無い名前
 * @param Use 使用位置
 * @return 最寄の束縛が確定した型のテンプレートなら `true`
 * @throws std::bad_alloc 束縛のメモリーを確保出来ない場合
 * @throws std::length_error 束縛の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParsedTree::IsDeclaredTemplateName(const std::string_view Name, const uint32_t Use) const {
	const NameBinding *const Binding = GetQualifiedNameBinding(Name, Use);
	// 値と非テンプレートの型を区別した結果の返戻
	return Binding && Binding->IsKnown && Binding->IsType && Binding->IsTemplate;
}

/**
 * 取得済の型から宣言と式の曖昧性を判定する関数
 * 型名と宣言子の間に演算子又は型引数が在る場合は，同じファイルの型宣言で型の読みに確証を要する
 * 修飾名と宣言子の深さ D，宣言と型引数の子数 C，各名前の宣言判定の費用 Q に対し O(D + C + Q)
 * @param Node 式とも読める宣言の候補
 * @param Type 宣言の型のフィールド
 * @return 型の読みを確定出来ない宣言なら `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParsedTree::IsAmbiguousDeclType(const TSNode Node, const TSNode Type) const {
	// 型の役割の共有定義の取得
	// 型の記号から変更不能な役割の定義を１度だけ引く
	const auto GetTypeRoles = [this](const TSNode TypeNode) -> const Core::RoleSet * {
		// 文法又は型ノードが無い場合の返戻
		if(!Grammar || ts_node_is_null(TypeNode)) return nullptr;
		// 同じ型の判定で共有する固定定義の返戻
		return &Grammar->GetKindOf(GetSymbol(TypeNode)).Roles;
	};
	const bool IsKnown = TemplateDecls.contains(Node.id);
	const Core::RoleSet *const TypeRoles = IsKnown ? nullptr : GetTypeRoles(Type);
	// 宣言子を読まずに確定出来る形の返戻（頻出する組込型から確かめ，型の名前の無いデストラクター・変換関数等の宣言は，式とも読める名前の並びを持たない）
	if(
		IsKnown || ts_node_is_null(Type) || TypeRoles && (
			TypeRoles->test(static_cast<size_t>(Core::Role::PrimitiveType)) ||
			TypeRoles->test(static_cast<size_t>(Core::Role::SizedTypeSpecifier)) ||
			TypeRoles->test(static_cast<size_t>(Core::Role::ClassLike)) ||
			TypeRoles->test(static_cast<size_t>(Core::Role::EnumSpecifier)) ||
			TypeRoles->test(static_cast<size_t>(Core::Role::PlaceholderTypeSpecifier)) ||
			TypeRoles->test(static_cast<size_t>(Core::Role::ValCategoryType))
		)
	) return false;
	const TSNode Item = GetFieldChild(Node, Core::ChildRole::Declarator);
	TSNode Last = Type;
	// 初期化子を除いた宣言子（`T x = 1` も名前が並ぶ為に式に為らない）と，修飾名の最後の成分（`ns::T<1>` の型引数付の名前）
	const bool HasInit = Is(Item, Core::Role::InitDeclarator);
	const TSNode Declarator = HasInit ? GetFieldChild(Item, Core::ChildRole::Declarator) : Item;
	const Core::RoleSet *LastRoles = TypeRoles;
	while(LastRoles && LastRoles->test(static_cast<size_t>(Core::Role::QualifiedIdentifier))) {
		Last = GetFieldChild(Last, Core::ChildRole::Name);
		LastRoles = GetTypeRoles(Last);
	}
	const bool IsTemplate = LastRoles && LastRoles->test(static_cast<size_t>(Core::Role::TemplateInstantiationType));
	TSNode Binding = Declarator, Lead = Declarator;
	while(Is(Binding, Core::Role::RefDeclarator)) Binding = LastNamedChild(Binding);
	// 配列・関数の宣言子は名前の後へ続く為，宣言子の先頭は其の名前（`T x[2]`，`T f(a)` も名前が並ぶ，エラーを含む宣言は並びを確定しない）
	if(!ts_node_has_error(Node)) while(Is(Lead, Core::Role::ArrayDeclarator) || Is(Lead, Core::Role::FunctionDeclarator)) {
		Lead = GetFieldChild(Lead, Core::ChildRole::Declarator);
	}
	// ２つの名前が並ぶ形又は構造化束縛の返戻
	if(!IsTemplate && Is(Lead, Core::Role::Identifier) || Is(Binding, Core::Role::StructuredBindingDeclarator)) return false;
	for(const ParsedChild &Child : GetChildrenOf(Node)) {
		// 型の限定子又はストレージクラス指定子を持つ宣言（指定子の語が式に為らない，解析の為に補った限定子は原文に無い）の返戻
		if(
			Is(Child.Node, Core::Role::MemberStorageSpecifier) ||
			Is(Child.Node, Core::Role::TypeQualifier) && !GetRestorationAt(Child.GetStart(), Child.End)
		) return false;
	}
	if(IsTemplate) {
		const uint32_t Start = GetStart(Type);
		const NameBinding *const Bound =
		GetQualifiedNameBinding(std::string_view(*this).substr(Start, GetEnd(ts_node_named_child(Last, 0)) - Start), Start);
		// 値のテンプレートと確定した名前は，型引数に依らず型に為らない事の返戻
		if(Bound && Bound->IsKnown && !Bound->IsType && !Bound->IsNamespace) return true;
		// 値のテンプレートと名前又は呼出の演算とも読める宣言子の判定
		TSNode Target = Binding;
		while(Is(Target, Core::Role::PtrDeclarator) || Is(Target, Core::Role::RefDeclarator)) {
			Target = Is(Target, Core::Role::PtrDeclarator) ? GetFieldChild(Target, Core::ChildRole::Declarator) : LastNamedChild(Target);
		}
		// 配列の宣言子は，名前の要素を取る式とも読める
		while(Is(Target, Core::Role::ArrayDeclarator)) Target = GetFieldChild(Target, Core::ChildRole::Declarator);
		const bool IsFunction = Is(Target, Core::Role::FunctionDeclarator);
		const TSNode Callee = IsFunction ? GetFieldChild(Target, Core::ChildRole::Declarator) : Target;
		const bool CanBeOperation =
		!ts_node_eq(Target, Declarator) && !(Bound && Bound->IsKnown && Bound->IsType) && Is(Callee, Core::Role::DeclaratorCallee) &&
		(!HasInit || Is(GetFieldChild(Item, Core::ChildRole::Val), Core::Role::ArgSeq)) && (
			!IsFunction || std::ranges::none_of(
				GetChildrenOf(GetFieldChild(Target, Core::ChildRole::ParamsField)),
				[this](const ParsedChild &Param) -> bool {
					// 仮引数の宣言子と型の取得
					const TSNode Part = GetFieldChild(Param.Node, Core::ChildRole::Declarator);
					const TSNode ParamType = GetFieldChild(Param.Node, Core::ChildRole::Type);
					// 式に為らない，型と名前が並ぶ仮引数又は型変換の括弧を持たない組込型かの返戻
					return Is(Part, Core::Role::Identifier) ||
					(Is(ParamType, Core::Role::PrimitiveType) || Is(ParamType, Core::Role::SizedTypeSpecifier)) &&
					!Is(Part, Core::Role::AbstractFunction) && !Is(Part, Core::Role::ParenthesizedDeclarator);
				}
			)
		);
		std::vector<TSNode> Pending{Last};
		while(!Pending.empty()) {
			const TSNode Args = GetFieldChild(Pending.back(), Core::ChildRole::Args);
			Pending.pop_back();
			for(uint32_t Idx = 0; Idx < ts_node_named_child_count(Args); ++Idx) {
				TSNode Arg = GetFieldChild(ts_node_named_child(Args, Idx), Core::ChildRole::Type);
				// 型引数に組込型を持つ形（`<` を比較と読むと組込型の語が式に為らない）の返戻
				if(!CanBeOperation && (Is(Arg, Core::Role::PrimitiveType) || Is(Arg, Core::Role::SizedTypeSpecifier))) return false;
				while(Is(Arg, Core::Role::QualifiedIdentifier)) Arg = GetFieldChild(Arg, Core::ChildRole::Name);
				if(Is(Arg, Core::Role::TemplateInstantiationType)) Pending.push_back(Arg);
			}
		}
	}
	const TSNode Name = IsTemplate ? ts_node_named_child(Last, 0) : Type;
	// 裸の型名でない型（修飾名等）は式を否定出来ない事の返戻
	if(
		const bool IsTypeName =
		IsTemplate ? Is(Name, Core::Role::TypeName) : TypeRoles && TypeRoles->test(static_cast<size_t>(Core::Role::TypeName));
		!IsTypeName
	) return true;
	// 値の宣言が先行する名前と，使用位置で型の宣言を確認出来ない名前は式を否定出来ない事の返戻
	return !IsDeclaredTypeName(GetView(Name), ts_node_start_byte(Node));
}

/**
 * 式と区別出来ない宣言かの判定関数
 * 型名と宣言子の間に演算子又は型引数が在る場合は，同じファイルの型宣言で型の読みに確証を要する
 * 修飾名の深さ D，型引数の子数 C，各名前の宣言判定の費用 Q に対し O(D + C + Q)
 * @param Node 宣言の候補
 * @return 型の読みを確定出来ない宣言なら `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParsedTree::IsAmbiguousDecl(const TSNode Node) const {
	// 宣言の構文の確認
	// 宣言の種類を絞ってから，共通の判定へ型のフィールドを渡す
	if(!Is(Node, Core::Role::PotentialExprDecl)) return false;
	// 型と宣言子に依る曖昧性の返戻
	return IsAmbiguousDeclType(Node, GetFieldChild(Node, Core::ChildRole::Type));
}

/**
 * 空の仮引数の `void` を省くと，仮引数の並びを直接の初期化の実引数とも読めるかの判定関数
 * 型の名前へ `*`，`&`，`&&`，括弧の何れかで始まる宣言子を続ける仮引数と型だけの仮引数は，乗算・論理積・呼出・名前の式とも読める
 * 括弧付宣言子を持たない並びと，全ての型を確定した並び（`RepairParamLists` が宣言と読む形）は，宣言と読まれる
 * 並びのノード数 N と名前の照会の費用 Q に対し O(N Q)
 * @param Params 仮引数の並び
 * @return 宣言と確定出来ない並びなら `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParsedTree::CanReadParamsAsArgs(const TSNode Params) const {
	bool HasParenthesized = false, AreTypesDeclared = true;
	for(std::vector<TSNode> Pending{Params}; !Pending.empty();) {
		const TSNode List = Pending.back();
		Pending.pop_back();
		for(const ParsedChild &Param : GetChildrenOf(List)) {
			if(Is(Param.Node, Core::Role::Comment)) continue;
			// 括弧・カンマ以外の記号（可変長の仮引数の `...`）を持つ並びの返戻
			if(!Param.IsNamed && Param.End - Param.GetStart() > 1) return false;
			if(!Param.IsNamed) continue;
			const TSNode Type = GetFieldChild(Param.Node, Core::ChildRole::Type);
			// 名前以外の型と，型の前に指定子を持つ仮引数の返戻
			if(
				!Is(Param.Node, Core::Role::ParamDecl) || !ts_node_eq(ts_node_child(Param.Node, 0), Type) ||
				!Is(Type, Core::Role::TypeName) && !Is(Type, Core::Role::QualifiedIdentifier) &&
				!Is(Type, Core::Role::TemplateInstantiationType)
			) return false;
			AreTypesDeclared = AreTypesDeclared && IsKnownTypeName(Type);
			TSNode Part = GetFieldChild(Param.Node, Core::ChildRole::Declarator);
			bool HasOperator = ts_node_is_null(Part);
			while(!ts_node_is_null(Part) && !Is(Part, Core::Role::Identifier)) {
				const bool IsParenthesized = Is(Part, Core::Role::ParenthesizedDeclarator);
				HasParenthesized = HasParenthesized || IsParenthesized;
				if(IsParenthesized || Is(Part, Core::Role::PtrDeclarator) || Is(Part, Core::Role::RefDeclarator)) {
					// 名前の無い宣言子と，修飾子を持つ宣言子の返戻
					if(ts_node_named_child_count(Part) != 1) return false;
					HasOperator = true;
					Part = ts_node_named_child(Part, 0);
				} else if(Is(Part, Core::Role::ArrayDeclarator)) Part = GetFieldChild(Part, Core::ChildRole::Declarator);
				else if(const TSNode Nested = GetFirstNamedChild(Part, Core::Role::DeclaratorParams); !ts_node_is_null(Nested)) {
					const TSNode Declarator = GetFieldChild(Part, Core::ChildRole::Declarator);
					// 並びの後に指定子を持つ宣言子の返戻
					if(ts_node_named_child_count(Part) != (ts_node_is_null(Declarator) ? 1 : 2)) return false; // 宣言子と並びの２子
					HasOperator = HasOperator || ts_node_is_null(Declarator);
					const TSNode Only = ts_node_named_child(Nested, 0);
					if(
						ts_node_named_child_count(Nested) && !(
							ts_node_named_child_count(Nested) == 1 && ts_node_named_child_count(Only) == 1 &&
							Is(ts_node_named_child(Only, 0), Core::Role::PrimitiveType) && GetProfile().IsSpelling(GetView(Only), Core::Word::VoidType)
						)
					) {
						AreTypesDeclared = false;
						Pending.push_back(Nested);
					}
					AreTypesDeclared = AreTypesDeclared && !ts_node_is_null(Declarator);
					Part = Declarator;
				// 式と読めない宣言子の返戻
				} else return false;
			}
			// 型と名前を隣に並べる仮引数の返戻
			if(!HasOperator) return false;
		}
	}
	// 宣言と読む根拠を持たない並びの返戻
	return HasParenthesized && !AreTypesDeclared;
}

/**
 * ========== 構文情報収集 ==========
 */
/**
 * 式と読まれた括弧付宣言の構成の確定関数
 * 宣言のノード数 N と名前の照会量 Q に対し O(N + Q)
 * @param Stmt 宣言の位置の式文
 * @return 型と全宣言子を確定した構成，宣言と確定出来ない場合は無
 * @throws std::bad_alloc 宣言子とラッパーの列を確保出来ない場合
 * @throws std::length_error 宣言子又はラッパーの列の上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
std::optional<ParsedTree::ParenthesizedDecl> ParsedTree::ReadParenthesizedDecl(const TSNode Stmt) const {
	// 宣言を置けない文の場合の返戻
	if(!GetReading().HasPreprocMacros || !Is(Stmt, Core::Role::ExprStmt) || ts_node_has_error(Stmt)) return std::nullopt;
	if(const std::vector<Core::Role> &Owners = GetReading().ParenthesizedDeclOwners; !Owners.empty()) if(
		const TSNode Owner = GetParentOf(Stmt); !std::ranges::any_of(
			Owners,
			[this, Owner](const Core::Role Shape) -> bool {
				// 所有構文が登録した宣言の場かの返戻
				return Is(Owner, Shape);
			}
		)
	// 所有構文が宣言を許さない場合の返戻
	) return std::nullopt;
	ParenthesizedDecl Result;
	Result.Stmt = Stmt;
	// 単一の式は作業列を確保せずに読み，カンマ式の右側だけを保留する
	std::vector<TSNode> Pending;
	TSNode Expr = ts_node_named_child(Stmt, 0);
	while(true) {
		while(Is(Expr, Core::Role::CommaExpr)) {
			Result.Wrappers.push_back(Expr);
			Pending.push_back(GetFieldChild(Expr, Core::ChildRole::Right));
			Pending.push_back(ts_node_child(Expr, 1));
			Expr = GetFieldChild(Expr, Core::ChildRole::Left);
		}
		if(Is(Expr, Core::Role::CommaToken)) {
			Result.Commas.push_back(Expr);
			if(Pending.empty()) break;
			Expr = Pending.back();
			Pending.pop_back();
			continue;
		}
		DeclaratorItem Item;
		Item.Expr = Expr;
		const bool HasInitializer = Is(Expr, Core::Role::AssignmentOperation);
		// 代入記号でない初期化の返戻
		if(HasInitializer && !IsTokenSpelling(ts_node_child(Expr, 1), Core::Role::AssignmentToken)) return std::nullopt;
		TSNode Node = HasInitializer ? GetFieldChild(Expr, Core::ChildRole::Left) : Expr;
		Item.Val = HasInitializer ? GetFieldChild(Expr, Core::ChildRole::Right) : TSNode{};
		if(!HasInitializer && Is(Node, Core::Role::CallExpr)) {
			// 仮引数と読まれなかった実引数は，括弧に依る直接の初期化である（先頭の要素では，型への呼出の結果を呼び出す形に限る）
			const TSNode Args = GetFieldChild(Node, Core::ChildRole::Args), Callee = ts_node_named_child(Node, 0);
			if(
				Is(Args, Core::Role::ArgSeq) && ts_node_named_child_count(Args) &&
				(!Result.Items.empty() || Is(Callee, Core::Role::CallExpr) || Is(Callee, Core::Role::SubscriptExprNode))
			) {
				Item.Val = Args;
				Node = Callee;
			}
		}
		Item.Root = Node;
		if(Result.Items.empty()) {
			if(Is(Node, Core::Role::BinaryOperation)) {
				// 型とポインター・参照から始まる宣言列の修復
				if(const TSNode Token = ts_node_child(Node, 1); IsTokenSpelling(Token, Core::Role::AsteriskToken)) {
					Item.Parts.push_back({Node, Core::Role::PtrDeclarator});
				} else if(IsTokenSpelling(Token, Core::Role::AmpersandToken) && GetProfile().FindSymbolWithRole(Core::Role::RefDeclarator)) {
					Item.Parts.push_back({Node, Core::Role::RefDeclarator});
				// 宣言子を表す演算子でない形の返戻
				} else return std::nullopt;
				Result.Type = GetFieldChild(Node, Core::ChildRole::Left);
				Node = GetFieldChild(Node, Core::ChildRole::Right);
			} else {
				while(Is(Node, Core::Role::SubscriptExprNode) || Is(Node, Core::Role::CallExpr)) {
					if(Is(Node, Core::Role::CallExpr)) {
						const TSNode Args = GetFieldChild(Node, Core::ChildRole::Args);
						if(ts_node_named_child_count(Args)) break;
						Item.Parts.push_back({Node, Core::Role::FunctionDeclarator});
						Item.Parts.push_back({Args, Core::Role::DeclaratorParams});
					} else Item.Parts.push_back({Node, Core::Role::ArrayDeclarator});
					Node = ts_node_named_child(Node, 0);
				}
				// 型と括弧付宣言子を持たない形の返戻
				if(!Is(Node, Core::Role::CallExpr)) return std::nullopt;
				Result.Call = Node;
				Result.Type = ts_node_named_child(Node, 0);
				Result.Args = GetFieldChild(Node, Core::ChildRole::Args);
				// 宣言子を１つに確定出来ない型の呼出の返戻
				if(ts_node_named_child_count(Result.Args) != 1) return std::nullopt;
				if(ts_node_eq(Item.Root, Result.Call)) Item.Root = Result.Args;
				Item.Parts.push_back({Result.Args, Core::Role::ParenthesizedDeclarator});
				Node = ts_node_named_child(Result.Args, 0);
			}
			// 宣言へ戻せる型の構文以外の返戻
			if(
				!Is(Result.Type, Core::Role::IdentifierLeafLike) && !Is(Result.Type, Core::Role::PrimitiveType) &&
				!Is(Result.Type, Core::Role::SizedTypeSpecifier)
			) return std::nullopt;
		}
		while(!ts_node_is_null(Node) && !Is(Node, Core::Role::IdentifierLeafLike)) {
			if(Is(Node, Core::Role::AssignableWrapper) && ts_node_named_child_count(Node) == 1) {
				Item.Parts.push_back({Node, Core::Role::ParenthesizedDeclarator});
			} else if(Is(Node, Core::Role::AddressOperation) && ts_node_named_child_count(Node) == 1) {
				if(const TSNode Operator = ts_node_child(Node, 0); IsTokenSpelling(Operator, Core::Role::AsteriskToken)) {
					Item.Parts.push_back({Node, Core::Role::PtrDeclarator});
				} else if(IsTokenSpelling(Operator, Core::Role::AmpersandToken) && GetProfile().FindSymbolWithRole(Core::Role::RefDeclarator)) {
					Item.Parts.push_back({Node, Core::Role::RefDeclarator});
				} else break;
			} else if(Is(Node, Core::Role::SubscriptExprNode)) Item.Parts.push_back({Node, Core::Role::ArrayDeclarator});
			else if(Is(Node, Core::Role::CallExpr) && !ts_node_named_child_count(GetFieldChild(Node, Core::ChildRole::Args))) {
				Item.Parts.push_back({Node, Core::Role::FunctionDeclarator});
				Item.Parts.push_back({GetFieldChild(Node, Core::ChildRole::Args), Core::Role::DeclaratorParams});
			} else break;
			Node = ts_node_named_child(Node, 0);
		}
		// 宣言名を持たない形の返戻
		if(!Is(Node, Core::Role::IdentifierLeafLike)) return std::nullopt;
		Item.Name = Node;
		for(const DeclaratorPart &Part : Item.Parts) {
			if(Part.Shape == Core::Role::ArrayDeclarator) {
				if(
					const TSNode Dimension = ts_node_named_child(Part.Node, 1);
					Is(Dimension, Core::Role::ArgSeq) ?
					ts_node_named_child_count(Dimension) > 1 || Is(ts_node_named_child(Dimension, 0), Core::Role::ObjectLike) :
					Is(Dimension, Core::Role::ObjectLike)
				// 宣言の寸法でない形の返戻
				) return std::nullopt;
			}
		}
		// 宣言子の構文を確定してから，値の名前又は未確認の型を除く返戻
		if(
			Result.Items.empty() && Is(Result.Type, Core::Role::IdentifierLeafLike) &&
			!IsDeclaredTypeName(GetView(Result.Type), ts_node_start_byte(Result.Type))
		) return std::nullopt;
		Result.Items.push_back(std::move(Item));
		if(Pending.empty()) break;
		Expr = Pending.back();
		Pending.pop_back();
	}
	// 文全体を確定した宣言の返戻
	return Result;
}

/**
 * 宣言した値と型の名前の収集関数 (C / C++ / C#)
 * 位置は照会する時の構文木の位置と比べる為 (`IsDeclaredName`)，コメントの除去や編集の後の構文木から照会の直前に集め直す
 * （コメントを除く前に集めると，コメントの長さの分だけ宣言と使う位置の前後が入れ替わり，コメントの有無で括弧の要否が変わる）
 * パーサーが予約語を名前と読んだ宣言は，其の予約語が型を導入し得る為，宣言子の名前を値と確定しない（整形仕様 5.4）
 * ソース長 N，走査ノード数 V，収集する名前の総長 B，値・型の宣言数 M，所属の領域数 K，有効範囲の照会費用 Q
 * 平均 O(N + V + B + M log(M + 1) + K log(K + 1) + Q)
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
void ParsedTree::CollectDeclaredNames() const {
	// 名前の収集に使う役割の指定
	using Core::Role;
	// 収集済・位置順の収集中・木が無い場合の終了
	if(Syntax.HasNameBindings || Syntax.IsCollectingNames || !IsParsed()) return;
	// 未反映編集の再解析で無効に為る表は，此の木から改めて作る
	const TSNode Root = GetRoot();
	const bool HasNameSummary = GetReading().HasPreprocMacros;
	// 無名の直接子の語を，文法が定める意味で照合する
	const auto HasWordChild = [this](const TSNode Node, const Core::Word Meaning) -> bool {
		// 語の意味に対応する子の有無の返戻
		return HasChildOf(
			Node,
			[&](const TSNode Child) -> bool {
				// 名前付の構文を除いた直接の語の一致の返戻
				return !ts_node_is_named(Child) && GetProfile().IsSpelling(GetView(Child), Meaning);
			}
		);
	};
	// マクロだけを読む工程の収集結果を保ち，宣言の表は最初の照会で作る
	CollectMacroStates();
	ReboundDecls.clear();
	TemplateDecls.clear();
	NameData->Bindings.clear();
	NameData->MemberOwners.clear();
	NameData->Regions.Bindings.clear();
	NameData->Regions.MaxEnds.clear();
	NameData->Regions.Capacity = 1;
	NameData->HasUnknownImports = false;
	// 収集中の位置順の照会は，公開済の束縛だけを読む
	struct CollectionGuard {
		bool &IsActive; // 収集中のフラグ

		/**
		 * 収集の終了又は例外での再入フラグの復元
		 * O(1)
		 */
		~CollectionGuard() {
			// 宣言の収集中の状態の解除
			IsActive = false;
			// 終了
			return;
		}
	};
	Syntax.IsCollectingNames = true;
	const CollectionGuard Guard{Syntax.IsCollectingNames};
	NameData->Bindings.emplace_back(&NameData->Texts.Storage);
	// 宣言した名前の位置との記録
	// 宣言した名前が見える最も内側の範囲の終端（仮引数は関数・テンプレートの定義又は宣言の終わり，其の他は本体・クラスの終わり，名前空間の所属は物理的なブロックから分離）
	struct DeclScope {
		uint32_t BlockEnd;
		uint32_t ParamEnd;
		uint32_t BranchEnd;
		uint32_t EnumEnd; // 列挙子を導入する範囲の終端
		uint32_t NamespaceEnd; // 所属に直接導入するブロックの終端（定義の本体は０）
		size_t Namespace; // 現在の所属の識別番号
		size_t EnumNamespace = std::string::npos; // 限定名で列挙子を解決する所属
		uint32_t DefinitionPos = 0; // 限定名の後で所属を切り替える位置
		size_t DefinitionNamespace = 0; // 限定名が指す定義の所属
		size_t LexicalNamespace = 0; // 限定名より前の戻値の型を読む所属
		std::string_view ClassName{}; // 最も内側のクラスの名前（コンストラクターの名前）
		const Core::RoleSet *Roles = nullptr; // 子へ引き継ぐ固定の役割の集合
	};
	// 所有者から先に得た宣言を，本来の有効位置で公開する為の登録待の束縛
	struct PendingBinding {
		std::string_view Name; // 収集中の本文を参照する名前
		NameBinding Binding; // 共通の位置・範囲・区分
	};
	std::vector<PendingBinding> Pending;
	std::vector<NameBinding> PendingRegions;
	// 限定名の前の戻値の型に属する領域も，開始位置順で公開する
	const auto IsLaterRegion = [](const NameBinding &Left, const NameBinding &Right) -> bool {
		// 後の開始位置かの返戻
		return Left.Pos > Right.Pos;
	};
	const auto RegisterRegion = [&](const NameBinding &Region) -> void {
		// 所属の公開待の範囲の登録
		PendingRegions.push_back(Region);
		std::push_heap(PendingRegions.begin(), PendingRegions.end(), IsLaterRegion);
		// 終了
		return;
	};
	// 有効位置の早い束縛を先頭に置く比較
	const auto IsLater = [](const PendingBinding &Left, const PendingBinding &Right) -> bool {
		// 後の有効位置かの返戻
		return Left.Binding.Pos > Right.Binding.Pos;
	};
	const uint32_t RootEnd = ts_node_end_byte(Root);
	// 使用位置に達した宣言と所属を位置順のインデックスへ公開
	const auto PublishBefore = [&](const uint32_t Use) -> void {
		// 使用位置に達した名前の公開
		while(!PendingRegions.empty() && PendingRegions.front().Pos < Use) {
			std::pop_heap(PendingRegions.begin(), PendingRegions.end(), IsLaterRegion);
			NameData->Regions.Add(PendingRegions.back());
			PendingRegions.pop_back();
		}
		while(!Pending.empty() && Pending.front().Binding.Pos < Use) {
			std::pop_heap(Pending.begin(), Pending.end(), IsLater);
			const PendingBinding &Site = Pending.back();
			NamespaceBindings &Owner = NameData->Bindings[Site.Binding.Namespace];
			const std::string_view Name = StoreName(Site.Name);
			Owner.Names.try_emplace(Name, &NameData->Texts.Storage).first->second.Add(Site.Binding);
			if(Site.Binding.IsMember) {
				const auto [Member, Added] = Owner.Members.try_emplace(Name, &NameData->Texts.Storage);
				NameBinding Export = Site.Binding;
				if(Owner.IsClass && Export.End == RootEnd) Export.Pos = Owner.Start;
				Member->second.Add(Export);
				if(Added) NameData->MemberOwners[Name].push_back(Site.Binding.Namespace);
			}
			Pending.pop_back();
		}
		// 終了
		return;
	};
	// 宣言の有効位置と区分を１度だけ登録
	const auto Register = [&](const std::string_view Name, const NameBinding &Binding) -> void {
		// 宣言の公開待の束縛の登録
		Pending.push_back({Name, Binding});
		std::push_heap(Pending.begin(), Pending.end(), IsLater);
		// 終了
		return;
	};
	// 最上位の所属はブロックを持たない為，末尾で閉じるローカル範囲と終端を共有しない
	std::vector<DeclScope> Scopes{{0, RootEnd, RootEnd, RootEnd, 0, 0}};
	Scopes.front().Roles = &GetProfile().GetKindOf(ts_node_symbol(Root)).Roles;
	DeclScope Cur{0, RootEnd, RootEnd, RootEnd, 0, 0};
	// 名前の有効範囲の終端の取得
	const auto ScopeEndOf = [&](const TSNode Owner) -> uint32_t {
		// スコープ付の列挙型の列挙子は列挙内部だけへ導入する事の返戻
		if(Is(Owner, Core::Role::EnumerationItem)) {
			// 列挙子の所属先で有効な終端の返戻
			return std::min(Cur.BranchEnd, Cur.EnumEnd == Cur.NamespaceEnd ? RootEnd : Cur.EnumEnd);
		}
		// 範囲 `for` 自身が導入名の有効範囲の終端である事の返戻
		if(Is(Owner, Core::Role::ForRangeLoop)) return std::min(Cur.BranchEnd, ts_node_end_byte(Owner));
		// 所有者の親から継いだ最寄の有効範囲の返戻
		return std::min(
			Cur.BranchEnd,
			Is(Owner, Core::Role::ParamDecl) || Is(Owner, Core::Role::CaptureInitializer) || Is(Owner, Core::Role::TemplateTypeParam) ||
			Is(Owner, Core::Role::TemplateValParam) ? Cur.ParamEnd : Cur.BlockEnd == Cur.NamespaceEnd ? RootEnd : Cur.BlockEnd
		);
	};
	// 宣言子を指定の名前迄解包したノード（無ければ空）
	const auto NameOf = [&](TSNode Declarator, const Core::Role Wanted) -> TSNode {
		bool HasMemberPointer = false;
		// 値を導入する名前の判定
		// メンバーポインターの終端は型の宣言子として解析されるが，導入する名前は値である
		const auto IsName = [&](const TSNode Node) -> bool {
			// 指定した型名又は値の導入名かの返戻
			return Is(Node, Wanted) || Wanted == Core::Role::Identifier && (
				Is(Node, Core::Role::FieldName) || Is(Node, Core::Role::StructuredBindingDeclarator) ||
				HasMemberPointer && Is(Node, Core::Role::TypeName)
			);
		};
		while(!ts_node_is_null(Declarator) && !IsName(Declarator)) {
			HasMemberPointer = HasMemberPointer || Is(Declarator, Core::Role::PtrTypeDeclarator);
			TSNode Next = GetFieldChild(Declarator, Core::ChildRole::Declarator);
			// メンバーポインターの修飾は宣言子の一部として辿り，修飾されたメンバー自身の所属の解決とは区別する
			if(ts_node_is_null(Next) && Is(Declarator, Core::Role::QualifiedIdentifier)) {
				const TSNode Name = GetFieldChild(Declarator, Core::ChildRole::Name);
				if(Is(Name, Core::Role::PtrTypeDeclarator) || Is(Name, Core::Role::QualifiedIdentifier)) Next = Name;
			}
			if(ts_node_is_null(Next) && Is(Declarator, Core::Role::UnfieldedDeclarator)) {
				ForEachNamedChild(
					Declarator,
					[&](const TSNode Child) -> void {
						// 宣言子の発見後の終了
						if(!ts_node_is_null(Next)) return;
						if(Is(Child, Core::Role::DeclaratorPart)) Next = Child;
						// 終了
						return;
					}
				);
			}
			Declarator = Next;
		}
		// 名前のノードの返戻
		return Declarator;
	};
	uint32_t UnresolvedEnd = 0; // 区分の決まらないテンプレート仮引数の有効範囲の最大終端
	// 宣言した名前の位置と有効範囲の終端の記録
	const auto Declare =
	[&](const TSNode Name, const TSNode Owner, const bool IsType, const bool IsUnresolvedParam = false) -> void {
		// 導入する名前の有効範囲の確認
		if(!ts_node_is_null(Name)) {
			// 範囲 `for` の導入名は反復対象の評価後，本体から有効に為る
			const uint32_t Pos =
			Is(Owner, Core::Role::ForRangeLoop) ? GetEnd(GetFieldChild(Owner, Core::ChildRole::Right)) : ts_node_start_byte(Name);
			NameBinding Binding{Pos, ScopeEndOf(Owner), IsType, Cur.Namespace};
			Binding.Origin = ts_node_start_byte(Name);
			Binding.IsConcept = Is(Owner, Core::Role::NonValDecl) && Is(Owner, Core::Role::InitialValDecl);
			Binding.IsUnresolvedParam = IsUnresolvedParam;
			if(IsUnresolvedParam) UnresolvedEnd = std::max(UnresolvedEnd, Binding.End);
			Binding.IsMember =
			Cur.BlockEnd == Cur.NamespaceEnd && !Is(Owner, Core::Role::ParamDecl) && !Is(Owner, Core::Role::TemplateTypeParam) &&
			!Is(Owner, Core::Role::TemplateValParam);
			// 関数の名前の後の `<` は，見えないテンプレートの多重定義が在り得る為に型引数の開きとも読める ([temp.names])
			Binding.IsTemplate =
			Is(GetParentOf(Owner), Core::Role::TypeParamScope) || !IsType && Is(GetParentOf(Name), Core::Role::FunctionDeclarator) ||
			Is(Owner, Core::Role::TemplateTypeParam) && !ts_node_is_null(GetFirstNamedChild(Owner, Core::Role::GenericParams));
			if(IsType && Is(Owner, Core::Role::AliasDecl)) {
				Binding.Target = ResolveNameScope(GetView(GetFieldChild(Owner, Core::ChildRole::Type)), Pos);
			}
			Register(GetView(Name), Binding);
		}
		// 終了
		return;
	};
	const auto IsReservedName = [&](const TSNode Name) -> bool {
		// 予約語の綴りを持つ名前かの返戻
		return Is(Name, Core::Role::Identifier) && GetProfile().GetTokenSymbol(GetView(Name));
	};
	// 名前と読まれた予約語は，宣言の直下のエラーに為るか，終端を原文に持たない直前の宣言の名前に為る
	const auto HasMisreadWord = [&](const ParsedChild &Decl) -> bool {
		// 直下のエラーの照合
		if(Decl.HasError) for(const ParsedChild &Child : GetChildrenAt(Decl.Relation)) {
			// エラーが予約語を読み飛ばした宣言の返戻
			if(IsError(Child.Node) && std::ranges::any_of(GetChildrenAt(Child.Relation), IsReservedName, &ParsedChild::Node)) return true;
		}
		const std::vector<NodeRelation> &Records = Syntax.Relations->Parents.Records;
		const NodeRelation &Own = Records[Decl.Relation];
		const std::span<const ParsedChild> Siblings = GetChildrenAt(Own.Parent);
		size_t Prev = Own.Slot - Records[Own.Parent].Begin;
		while(Prev && Is(Siblings[Prev - 1].Node, Core::Role::Comment)) --Prev;
		// 直前の宣言の名前が予約語でない宣言の返戻
		if(
			!Prev || !Is(Siblings[Prev - 1].Node, Core::Role::NameDecl) ||
			!IsReservedName(GetFieldChild(Siblings[Prev - 1].Node, Core::ChildRole::Declarator))
		) return false;
		const ParsedChild &Last = GetChildrenAt(Siblings[Prev - 1].Relation).back();
		// 直前の宣言の終端が原文に無いかの返戻
		return OffsetInInput(Last.GetStart()) == OffsetInInput(Last.End, true);
	};
	// １つの宣言子が導入する値の名前（構造化束縛は其々の導入名）を記録
	const auto DeclareVals = [&](const TSNode Declarator, const TSNode Owner) -> void {
		// 宣言子の値の名前の収集
		if(const TSNode Name = NameOf(Declarator, Core::Role::Identifier); Is(Name, Core::Role::StructuredBindingDeclarator)) {
			ForEachNamedChild(
				Name,
				[&](const TSNode Binding) -> void {
					// 構造化束縛の名前の登録
					Declare(Binding, Owner, false);
					// 終了
					return;
				}
			);
		} else Declare(Name, Owner, false);
		// 終了
		return;
	};
	// 型・非型・既定値・パックの名前の抽出を，テンプレートと定義の所属で共有する
	const auto DeclareTemplateParams = [&](const TSNode Params) -> void {
		// テンプレートの仮引数の収集
		ForEachNamedChild(
			Params,
			[&](const TSNode Param) -> void {
				// 型の仮引数の確認
				if(Is(Param, Core::Role::TemplateTypeParam)) {
					TSNode Name = GetFieldChild(Param, Core::ChildRole::Name);
					if(ts_node_is_null(Name)) {
						ForEachNamedChild(
							Param,
							[&](const TSNode Child) -> void {
								// 型の名前と既定値の識別
								if(ts_node_is_null(Name) && Is(Child, Core::Role::TypeName)) Name = Child;
								else if(ts_node_is_null(Name) && Is(Child, Core::Role::TemplateTypeParam)) {
									Name = GetFieldChild(Child, Core::ChildRole::Name);
									if(ts_node_is_null(Name)) Name = GetFirstNamedChild(Child, Core::Role::TypeName);
								}
								// 終了
								return;
							}
						);
					}
					Declare(Name, Param, true);
				} else if(Is(Param, Core::Role::TemplateValParam)) {
					// 型制約と非型の仮引数は同じ構文である為，指定した名前の束縛で区別する
					const TSNode Type = GetFieldChild(Param, Core::ChildRole::Type);
					const TSNode Declarator = GetFieldChild(Param, Core::ChildRole::Declarator);
					TSNode Last = Type;
					while(Is(Last, Core::Role::QualifiedIdentifier)) Last = GetFieldChild(Last, Core::ChildRole::Name);
					const bool IsTemplate = Is(Last, Core::Role::TemplateInstantiationType);
					if(Is(Last, Core::Role::TypeName) || IsTemplate) {
						const uint32_t Start = GetStart(Type), End = GetEnd(IsTemplate ? ts_node_named_child(Last, 0) : Last);
						const std::string_view Specifier = std::string_view(*this).substr(Start, End - Start);
						PublishBefore(Start);
						const NameBinding *const Bound = GetQualifiedNameBinding(Specifier, Start);
						const bool IsKnown = Bound && Bound->IsKnown && !IsMacroUse(Specifier, Start);
						Declare(
							NameOf(Declarator, Core::Role::Identifier),
							Param,
							IsKnown && Bound->IsConcept,
							!IsKnown || !Bound->IsType && !Bound->IsConcept
						);
					} else DeclareVals(Declarator, Param);
				}
				// 終了
				return;
			}
		);
		// 終了
		return;
	};
	// 所属を跨ぐ導入の有効位置と終端だけを登録し，宣言列はコピーしない
	const auto Import = [&](const size_t Owner, const size_t Target, const uint32_t Pos, const uint32_t End) -> void {
		// 所属を跨ぐ名前の導入の登録
		if(Target != std::string::npos) AddNameImport(Owner, {Pos, End, false, Target});
		// 終了
		return;
	};
	// 導入した型・名前空間の別名も元の宣言の同一性を保つ
	const auto RegisterAlias =
	[&](const std::string_view Name, const NameBinding *const Source, const uint32_t Pos, const uint32_t End) -> void {
		// 導入した名前の別名の構築
		NameBinding Binding = Source ? *Source : NameBinding{Pos, End, false, Cur.Namespace, false};
		Binding.Pos = Pos;
		Binding.End = End;
		Binding.Namespace = Cur.Namespace;
		Binding.IsMember = Cur.BlockEnd == Cur.NamespaceEnd;
		Register(Name, Binding);
		// 終了
		return;
	};
	WalkRecordedChildren(
		*this,
		Root,
		[&](const ParsedChild &Record, const std::span<const TSNode> Ancestors) -> bool {
			// 葉の省略数だけを記録して降りない，宣言と所属の無い部分木の選別
			// 収集する操作の無い部分木の返戻
			if(HasNameSummary && !Syntax.Relations->Parents.Records[Record.Relation].HasNameWork) return false;
			const TSNode Node = Record.Node;
			const uint32_t Start = Record.GetStart();
			PublishBefore(Start);
			Scopes.resize(Ancestors.size());
			Cur = Scopes.back();
			// 現在の記号は１度だけ引き，親の役割は祖先から継いだ同じ定義を読む
			const Core::RoleSet &Roles = GetProfile().GetKindOf(Record.Symbol).Roles, &ParentRoles = *Cur.Roles;
			// ノードの役割を判定する関数
			const auto HasRole = [&Roles](const Core::Role Wanted) -> bool {
				// 固定定義の役割の返戻
				return Roles.test(static_cast<size_t>(Wanted));
			};
			const auto HasParentRole = [&ParentRoles](const Core::Role Wanted) -> bool {
				// 親から継いだ固定定義の役割の返戻
				return ParentRoles.test(static_cast<size_t>(Wanted));
			};
			if(Cur.DefinitionPos) Cur.Namespace = Start < Cur.DefinitionPos ? Cur.LexicalNamespace : Cur.DefinitionNamespace;
			const TSNode Parent = Ancestors.back();
			const bool IsBlockScope =
			HasParentRole(Role::CompoundBody) || HasParentRole(Role::LexicalBlock) || HasParentRole(Role::NamespaceDef) ||
			HasParentRole(Role::ClassLike) || HasParentRole(Role::Loop) || HasParentRole(Role::Conditional) ||
			HasParentRole(Role::SwitchStmt) || HasParentRole(Role::CatchClause);
			if(IsBlockScope) Cur.BlockEnd = ts_node_end_byte(Parent);
			if(
				IsBlockScope || HasParentRole(Role::FunctionScope) || HasParentRole(Role::PotentialExprDecl) ||
				HasParentRole(Role::TypeParamScope)
			) Cur.ParamEnd = ts_node_end_byte(Parent);
			// 外側の条件枝の終端を継ぎ，直接親の条件枝だけを重ねる
			if(HasParentRole(Role::PreprocBranch)) {
				const TSNode Alternative = GetFieldChild(Parent, Core::ChildRole::Alternative);
				const uint32_t End = !ts_node_is_null(Alternative) && Start < ts_node_start_byte(Alternative) ?
				ts_node_start_byte(Alternative) :
				ts_node_end_byte(Parent);
				Cur.BranchEnd = std::min(Cur.BranchEnd, End);
			}
			// `enum class` / `enum struct` だけを列挙内部へ限り，通常の列挙は外側へ導入する
			if(HasRole(Core::Role::EnumSpecifier)) {
				const TSNode Name = GetFieldChild(Node, Core::ChildRole::Name);
				const TSNode Body = GetFieldChild(Node, Core::ChildRole::Body);
				Cur.EnumNamespace = std::string::npos;
				if(HasRole(Core::Role::BareTypeDecl) && Is(Name, Core::Role::TypeName)) {
					const size_t Owner = Cur.Namespace;
					NameBinding Binding{ts_node_start_byte(Name), ScopeEndOf(Node), true, Owner};
					Binding.IsMember = Cur.BlockEnd == Cur.NamespaceEnd;
					Binding.Origin = ts_node_start_byte(Name);
					const NamespaceBindings &Enclosing = NameData->Bindings[Owner];
					const std::pmr::unordered_map<std::string_view, NameIndex>::const_iterator Found = Enclosing.Names.find(GetView(Name));
					const NameBinding *const Previous = Found != Enclosing.Names.end() ? Found->second.Find(Start) : nullptr;
					// 同じ所属・有効範囲の再宣言だけを共有し，ローカルの列挙型が外側を遮蔽する事を保つ
					Binding.Target = Previous && Previous->IsType && Previous->IsMember == Binding.IsMember && Previous->End == Binding.End ?
					Previous->Target :
					std::string::npos;
					if(Binding.Target == std::string::npos || !NameData->Bindings[Binding.Target].IsEnum) {
						Binding.Target = NameData->Bindings.size();
						NameData->Bindings.emplace_back(&NameData->Texts.Storage);
						NameData->Bindings.back().Parent = Owner;
						NameData->Bindings.back().Depth = NameData->Bindings[Owner].Depth + 1;
						NameData->Bindings.back().IsEnum = true;
					}
					if(!ts_node_is_null(Body)) NameData->Bindings[Binding.Target].HasEnumBody = true;
					Cur.EnumNamespace = Binding.Target;
					Register(GetView(Name), Binding);
				}
				Cur.EnumEnd = HasWordChild(Node, Core::Word::ScopedEnumModifier) ? ts_node_end_byte(Node) : Cur.BlockEnd;
			}
			// 名前空間の同一性は外側の所属と名前で共有し，物理的なブロックは区間で記録
			if(HasRole(Core::Role::NamespaceDef)) {
				Cur.DefinitionPos = 0;
				const TSNode Name = GetFieldChild(Node, Core::ChildRole::Name);
				// 内側の名前空間を導入する関数
				const auto Enter = [&](const std::string_view Part, const bool IsInline) -> void {
					// 内側の名前空間の導入
					const size_t Parent = Cur.Namespace;
					const auto [Found, Added] = NameData->Bindings[Parent].Children.try_emplace(StoreName(Part), NameData->Bindings.size());
					Cur.Namespace = Found->second;
					if(Added) {
						NameData->Bindings.emplace_back(&NameData->Texts.Storage);
						NameData->Bindings.back().Parent = Parent;
						NameData->Bindings.back().Depth = NameData->Bindings[Parent].Depth + 1;
					}
					if(!Part.empty()) {
						NameBinding Binding{Start, RootEnd, false, Parent};
						Binding.IsNamespace = true;
						Binding.IsMember = true;
						Binding.Target = Cur.Namespace;
						Binding.Origin = Start;
						Register(Part, Binding);
					}
					if(Part.empty() || IsInline) {
						if(IsInline) NameData->Bindings[Parent].HasInline = true;
						Import(Parent, Cur.Namespace, Start, std::min(RootEnd, Cur.BranchEnd));
					}
					// 終了
					return;
				};
				if(ts_node_is_null(Name)) Enter({}, false);
				else if(Is(Name, Core::Role::NamespaceName) || Is(Name, Core::Role::Identifier) || Is(Name, Core::Role::ExprTypeName)) {
					Enter(GetView(Name), HasWordChild(Node, Core::Word::InlineNamespace));
				} else {
					// ネストの綴りでは `inline` の直後の名前だけを暗黙に導入する
					bool IsInline = HasWordChild(Node, Core::Word::InlineNamespace);
					for(uint32_t Idx = 0; Idx < ts_node_child_count(Name); ++Idx) {
						if(const TSNode Part = ts_node_child(Name, Idx); Is(Part, Core::Role::NamespaceName)) {
							Enter(GetView(Part), IsInline);
							IsInline = false;
						} else if(!ts_node_is_named(Part) && GetProfile().IsSpelling(GetView(Part), Core::Word::InlineNamespace)) IsInline = true;
					}
				}
				Cur.NamespaceEnd = ts_node_end_byte(Node);
				RegisterRegion({Start, Cur.NamespaceEnd, false, Cur.Namespace});
			}
			if(HasRole(Core::Role::ClassLike)) Cur.ClassName = GetDefinedName(Node);
			// クラスの宣言位置と所有するメンバーの範囲を，外側のローカル範囲から分離する
			if(HasRole(Core::Role::ClassLike) && HasRole(Core::Role::BareTypeDecl)) if(
				const TSNode Name = GetFieldChild(Node, Core::ChildRole::Name);
				Is(Name, Core::Role::TypeName) || Is(Name, Core::Role::Identifier)
			) {
				const size_t Owner = Cur.Namespace;
				NameBinding Binding{ts_node_start_byte(Name), ScopeEndOf(Node), true, Owner};
				Binding.IsMember = Cur.BlockEnd == Cur.NamespaceEnd;
				Binding.Origin = ts_node_start_byte(Name);
				Binding.IsTemplate = HasParentRole(Role::TypeParamScope);
				const NamespaceBindings &Enclosing = NameData->Bindings[Owner];
				const std::pmr::unordered_map<std::string_view, NameIndex>::const_iterator Found = Enclosing.Names.find(GetView(Name));
				const NameBinding *const Previous = Found != Enclosing.Names.end() ? Found->second.Find(Start) : nullptr;
				Binding.Target = Binding.IsMember && Previous && Previous->IsType ? Previous->Target : std::string::npos;
				if(Binding.Target == std::string::npos) {
					Binding.Target = NameData->Bindings.size();
					NameData->Bindings.emplace_back(&NameData->Texts.Storage);
					NameData->Bindings.back().Parent = Owner;
					NameData->Bindings.back().Depth = NameData->Bindings[Owner].Depth + 1;
					NameData->Bindings.back().IsClass = true;
					NameData->Bindings.back().Start = Start;
				}
				Register(GetView(Name), Binding);
				Cur.Namespace = Binding.Target;
				Cur.DefinitionPos = 0;
				Cur.BlockEnd = Cur.NamespaceEnd = ts_node_end_byte(Node);
				RegisterRegion({Start, Cur.NamespaceEnd, false, Cur.Namespace});
				if(HasParentRole(Role::TypeParamScope)) DeclareTemplateParams(GetFirstNamedChild(Parent, Core::Role::GenericParams));
				// 完全なクラスの本体で後の型を使える様に，直接の型名だけを先に共有する
				// 関数の本体とネストしたクラスの内部は再走査しない
				const auto ExportType = [&](const TSNode Name) -> void {
					// クラスの直接の型の公開
					if(!ts_node_is_null(Name)) {
						NamespaceBindings &Owner = NameData->Bindings[Cur.Namespace];
						NameBinding Type{Owner.Start, std::min(RootEnd, Cur.BranchEnd), true, Cur.Namespace};
						Type.IsMember = true;
						Type.Origin = ts_node_start_byte(Name);
						Type.IsTemplate = Is(GetParentOf(GetParentOf(Name)), Core::Role::TypeParamScope);
						const std::string_view Text = StoreName(GetView(Name));
						const auto [Member, Added] = Owner.Members.try_emplace(Text, &NameData->Texts.Storage);
						Member->second.Add(Type);
						if(Added) NameData->MemberOwners[Text].push_back(Cur.Namespace);
					}
					// 終了
					return;
				};
				// 前方宣言は本体を持たない
				if(const TSNode Body = GetFieldChild(Node, Core::ChildRole::Body); !ts_node_is_null(Body)) {
					ForEachNamedChild(
						Body,
						[&](TSNode Member) -> void {
							// メンバーの探索
							if(Is(Member, Core::Role::TypeParamScope) && ts_node_named_child_count(Member)) {
								Member = ts_node_named_child(Member, ts_node_named_child_count(Member) - 1);
							}
							if(Is(Member, Core::Role::BareTypeDecl)) {
								if(Is(Member, Core::Role::TypeDef)) {
									const TSNode Type = GetFieldChild(Member, Core::ChildRole::Type);
									ForEachNamedChild(
										Member,
										[&](const TSNode Part) -> void {
											// 直接の型名の収集
											if(!ts_node_eq(Part, Type)) ExportType(NameOf(Part, Core::Role::TypeName));
											// 終了
											return;
										}
									);
								} else ExportType(GetFieldChild(Member, Core::ChildRole::Name));
							}
							// 終了
							return;
						}
					);
				}
			}
			// クラス外の定義では，限定名の後の仮引数・戻値・本体へクラスの所属を渡す
			if(HasRole(Core::Role::FunctionScope)) {
				TSNode Name = GetFieldChild(Node, Core::ChildRole::Declarator);
				while(!ts_node_is_null(Name) && !Is(Name, Core::Role::QualifiedIdentifier)) {
					Name = GetFieldChild(Name, Core::ChildRole::Declarator);
				}
				if(!ts_node_is_null(Name)) {
					const std::string_view Text = GetView(Name);
					const size_t Lexical = Cur.Namespace;
					size_t Target = ResolveNameScope(Text.substr(0, Text.rfind("::")), Start);
					if(Target == std::string::npos) {
						Target = NameData->Bindings.size();
						NameData->Bindings.emplace_back(&NameData->Texts.Storage);
						NameData->Bindings.back().Parent = Lexical;
						NameData->Bindings.back().Depth = NameData->Bindings[Lexical].Depth + 1;
						NameData->Bindings.back().IsUnresolved = true;
					}
					Cur.Namespace = Target;
					Cur.DefinitionPos = ts_node_end_byte(Name);
					Cur.DefinitionNamespace = Target;
					Cur.LexicalNamespace = Lexical;
					Cur.BlockEnd = ts_node_end_byte(Node);
					Cur.NamespaceEnd = 0; // 非公開の本体の名前をメンバーへ含めない
					RegisterRegion({Cur.DefinitionPos, ts_node_end_byte(Node), false, Target});
					if(Target != Lexical && HasParentRole(Role::TypeParamScope)) {
						DeclareTemplateParams(GetFirstNamedChild(Parent, Core::Role::GenericParams));
					}
				}
			}
			// 基底はクラスのメンバーだけを導入し，依存する型の綴りから所属を推測しない
			if(HasRole(Core::Role::BindingBaseClause)) {
				ForEachNamedChild(
					Node,
					[&](const TSNode Base) -> void {
						// 基底の所属の解決
						if(
							const size_t Target = ResolveNameScope(GetView(Base), Start);
							Target == std::string::npos && (Is(Base, Core::Role::TypeName) || Is(Base, Core::Role::QualifiedIdentifier))
						) AddNameImport(Cur.Namespace, {Start, RootEnd, false, std::string::npos});
						else Import(Cur.Namespace, Target, Start, RootEnd);
						// 終了
						return;
					}
				);
			}
			// 宣言の名前と同じく最後のトークン (`;`) の開始を有効位置にし，直後に空白が無くても次のトークンから見える様にする
			const auto TerminatorStart = [](const TSNode Owner) -> uint32_t {
				// 最後のトークンの開始位置の返戻
				return ts_node_start_byte(ts_node_child(Owner, ts_node_child_count(Owner) - 1));
			};
			// 名前空間の別名は導入位置以降にだけ有効にする（別名の対象はフィールドを持たない最後の名前付子）
			if(HasRole(Core::Role::NamespaceAliasDef)) {
				const size_t Target = ResolveNameScope(GetView(LastNamedChild(Node)), Start);
				NameBinding Binding{Start, ScopeEndOf(Node), false, Cur.Namespace, Target != std::string::npos};
				Binding.IsNamespace = true;
				Binding.Target = Target;
				Binding.Origin = Start;
				RegisterAlias(GetView(GetFieldChild(Node, Core::ChildRole::Name)), &Binding, TerminatorStart(Node), ScopeEndOf(Node));
			}
			// 明示のディレクティブと単一の名前の導入を区別する
			if(HasRole(Core::Role::ScopeImport) && ts_node_named_child_count(Node)) {
				const TSNode Name = ts_node_named_child(Node, ts_node_named_child_count(Node) - 1);
				const std::string_view Text = GetView(Name);
				if(HasWordChild(Node, Core::Word::UsingNamespace)) {
					if(const size_t Target = ResolveNameScope(Text, Start); Target == std::string::npos) {
						AddNameImport(Cur.Namespace, {TerminatorStart(Node), ScopeEndOf(Node), false, std::string::npos});
					} else Import(Cur.Namespace, Target, TerminatorStart(Node), ScopeEndOf(Node));
				} else if(HasWordChild(Node, Core::Word::EnumImport)) {
					const size_t Target = ResolveNameScope(Text, Start);
					if(
						const NamespaceBindings *const Enumeration = Target != std::string::npos ? &NameData->Bindings[Target] : nullptr;
						!Enumeration || !Enumeration->IsEnum || !Enumeration->HasEnumBody
					) {
						const NameBinding Uncertain{TerminatorStart(Node), ScopeEndOf(Node), false, std::string::npos, false};
						NameData->Bindings[Cur.Namespace].UnknownEnumerators.Add(Uncertain);
						AddNameImport(Cur.Namespace, Uncertain);
					} else for(const auto &[Part, Index] : NameData->Bindings[Target].Members) {
						if(const NameBinding *const Source = Index.Find(Start); Source) {
							RegisterAlias(Part, Source, TerminatorStart(Node), ScopeEndOf(Node));
						}
					}
				} else if(const size_t Sep = Text.rfind("::"); Sep != std::string_view::npos) {
					const size_t Target = ResolveNameScope(Text.substr(0, Sep), Start);
					const TSNode Last = GetFieldChild(Name, Core::ChildRole::Name);
					const std::string_view Part = ts_node_is_null(Last) ? Text.substr(Sep + 2) : GetView(Last);
					const NameBinding *Source = Target == std::string::npos ? nullptr : GetScopeBinding(Target, Part, Start, true);
					RegisterAlias(Part, Source, TerminatorStart(Node), ScopeEndOf(Node));
				}
			}
			// 定義・メンバー・値を宣言出来ない戻値型の仮引数は，直接の初期化の実引数に為らない
			if(Start < UnresolvedEnd && HasRole(Core::Role::ParamDecl) && HasParentRole(Role::DeclaratorParams)) {
				const TSNode Type = GetFieldChild(Node, Core::ChildRole::Type);
				if(Is(Type, Core::Role::TypeName)) {
					const std::string_view Text = GetView(Type);
					if(const NameBinding *const Bound = GetNameBinding(Text, Start); Bound && Bound->IsUnresolvedParam) {
						const TSNode Function = GetParentOf(Parent);
						TSNode Host = Function;
						while(Is(Host, Core::Role::DeclaratorPart)) Host = GetParentOf(Host);
						TSNode Owner = GetParentOf(Host);
						while(Is(Owner, Core::Role::TypeParamScope)) Owner = GetParentOf(Owner);
						if(
							Is(Host, Core::Role::FunctionDef) || Is(Owner, Core::Role::FieldList) || ts_node_eq(Host, GetParentOf(Function)) &&
							GetProfile().IsSpelling(GetView(GetFieldChild(Host, Core::ChildRole::Type)), Core::Word::VoidType)
						) {
							NameBinding Confirmed = *Bound;
							Confirmed.Pos = GetStart(Parent);
							Confirmed.IsType = true;
							Confirmed.IsUnresolvedParam = false;
							Register(Text, Confirmed);
						}
					}
				}
			}
			// 葉として投影する仮引数の導入名だけを登録する
			if(
				HasRole(Core::Role::GenericParams) &&
				(HasParentRole(Role::TypeParamScope) || HasParentRole(Role::FunctionScope) || HasParentRole(Role::ClassLike))
			) DeclareTemplateParams(Node);
			Cur.Roles = &Roles;
			Scopes.push_back(Cur);
			if(HasRole(Core::Role::BareTypeDecl) && !HasRole(Core::Role::ClassLike) && !HasRole(Core::Role::EnumSpecifier)) {
				if(HasRole(Core::Role::TypeDef)) {
					const TSNode Type = GetFieldChild(Node, Core::ChildRole::Type);
					ForEachNamedChild(
						Node,
						[&](const TSNode Declarator) -> void {
							// 型の子を除き，宣言子を型名迄解包して記録
							if(!ts_node_eq(Declarator, Type)) Declare(NameOf(Declarator, Core::Role::TypeName), Node, true);
							return;
						}
					);
				} else if(
					const TSNode Name = GetFieldChild(Node, Core::ChildRole::Name);
					Is(Name, Core::Role::TypeName) || Is(Name, Core::Role::Identifier)
				) Declare(Name, Node, true);
			}
			// テンプレート直下で名前に制約式を与える宣言はコンセプトを導入する
			if(HasParentRole(Role::TypeParamScope) && HasRole(Core::Role::NonValDecl) && HasRole(Core::Role::InitialValDecl)) {
				Declare(GetFieldChild(Node, Core::ChildRole::Name), Node, false);
			}
			// 列挙子・初期化捕捉・範囲 `for`・宣言の名前を有効範囲へ収集
			bool HasDeclaredValues = false;
			if(HasRole(Core::Role::EnumerationItem)) {
				const TSNode Name = GetFieldChild(Node, Core::ChildRole::Name);
				Declare(Name, Node, false);
				if(Cur.EnumNamespace != std::string::npos && !ts_node_is_null(Name)) {
					NameBinding Binding{ts_node_start_byte(Name), RootEnd, false, Cur.EnumNamespace};
					Binding.IsMember = true;
					Binding.Origin = ts_node_start_byte(Name);
					Register(GetView(Name), Binding);
				}
			} else if(HasRole(Core::Role::CaptureInitializer)) {
				// 初期化捕捉の名前は初期値の外側，ラムダの本体から見える
				if(const std::string_view Name = GetView(GetFieldChild(Node, Core::ChildRole::Left)); !Name.empty()) {
					Register(
						Name,
						{
							ts_node_end_byte(Node),
							ScopeEndOf(Node),
							false,
							Cur.Namespace,
							true,
							false,
							false,
							std::string::npos,
							ts_node_start_byte(Node)
						}
					);
				}
			// 反復対象と本体の名前を導入名へ含めない
			} else if(HasRole(Core::Role::ForRangeLoop)) DeclareVals(GetFieldChild(Node, Core::ChildRole::Declarator), Node);
			else if(HasRole(Core::Role::NameDecl) && !IsAmbiguousDecl(Node) && !HasMisreadWord(Record)) {
				HasDeclaredValues = true;
				// 名前フィールドを持つ宣言は其の名前だけを収集し，型と初期化子の参照を導入名へ含めない
				DeclareVals(GetFieldChild(Node, Core::ChildRole::Name), Node);
				// コンストラクターと，型の無いメンバーの関数の名前は，値の名前としない
				// コンストラクターは，前のマクロを型と読む形と，テンプレートの形が在る為，クラスの名前とも照らす
				const bool IsUntypedMember = HasParentRole(Role::FieldList) && ts_node_is_null(GetFieldChild(Node, Core::ChildRole::Type));
				for(const ParsedChild &Child : GetChildrenOf(Node)) {
					if(Grammar->GetChildRoleOf(Child.Field) == Core::ChildRole::Declarator) {
						if(
							Is(Child.Node, Core::Role::FunctionDeclarator) &&
							(IsUntypedMember || GetView(GetFieldChild(Child.Node, Core::ChildRole::Declarator)) == Cur.ClassName)
						) continue;
						DeclareVals(Child.Node, Node);
					}
				}
			}
			if(HasRole(Core::Role::ExprStmt)) if(std::optional<ParenthesizedDecl> Decl = ReadParenthesizedDecl(Node); Decl) {
				for(const DeclaratorItem &Item : Decl->Items) Declare(Item.Name, Node, false);
				ReboundDecls.push_back(std::move(*Decl));
			}
			// 読違から確定した導入名も，同じ有効範囲の値として後続の照会へ渡す
			TSNode Name{};
			if(std::vector<TemplatePart> Parts = ReadTemplateDecl(Node, Name); !Parts.empty()) {
				if(!HasDeclaredValues) Declare(Name, Node, false);
				TemplateDecls.emplace(Node.id, std::move(Parts));
			}
			// マクロの定義本文と葉以外へ降りる事の返戻
			return !HasRole(Core::Role::MacroDef) && !HasRole(Core::Role::SrcLeaf);
		}
	);
	// 末尾の宣言を位置順に公開して収集を確定
	PublishBefore(RootEnd);
	Syntax.HasNameBindings = true;
	// 終了
	return;
}

/**
 * 使用位置の束縛から確定した宣言の共有関数
 * 初回は宣言収集費用 C，以後は平均 O(1)
 * @param Node 宣言又は式文の候補
 * @return 同じ世代で１度だけ確定した投影計画（対象外又は未確定なら空）
 * @throws std::bad_alloc 束縛又は投影計画のメモリーを確保出来ない場合
 * @throws std::length_error 投影計画の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
const std::vector<ParsedTree::TemplatePart> &ParsedTree::GetTemplateDecl(const TSNode Node) const {
	// 同じ世代の修復結果の照会
	static const std::vector<TemplatePart> Empty;
	// 対象外の構文又は文法へ修復を広げない事の返戻
	if(
		const GrammarProfile &Profile = GetProfile();
		!Is(Node, Core::Role::ExprStmt) && !Is(Node, Core::Role::LeadingConstDecl) ||
		!Profile.GetProjectionChecks(GetTemplateSymbols().Binary).CanReadTemplateDecl
	) return Empty;
	if(!Syntax.HasNameBindings) {
		// 型本体と型引数の無い候補は名前の表を要求しない事の返戻
		if(
			const TSNode Type = Is(Node, Core::Role::LeadingConstDecl) ? GetFieldChild(Node, Core::ChildRole::Type) : Node;
			Is(Type, Core::Role::ClassLike) || GetView(Type).find('<') == std::string_view::npos
		) return Empty;
		CollectDeclaredNames();
	}
	const std::unordered_map<const void *, std::vector<TemplatePart>>::const_iterator Found = TemplateDecls.find(Node.id);
	// 確定した候補だけの返戻
	return Found == TemplateDecls.end() ? Empty : Found->second;
}

/**
 * 空白・タブへデコードされる数値文字参照の長さと其の文字の取得関数
 * `Pos` 以降の長さ N に対し O(N)
 * @param Text 本文
 * @param Pos 判定する位置
 * @return Pos から始まる `&#32;` / `&#x20;` / `&#9;` 等の長さとデコードした文字（該当しなければ長さ 0）
 */
std::pair<size_t, unsigned char> ParsedTree::BlankRef(const std::string_view Text, const size_t Pos) {
	// 数値文字参照でない事の返戻
	if(Text.substr(Pos, 2) != "&#") return {0, '\0'};
	// 数字部又は基数の接頭辞の位置
	size_t At = Pos + 2;
	// １６進文字参照か
	const bool IsHex = At < Text.size() && (Text[At] == 'x' || Text[At] == 'X');
	// 基数の接頭辞の読飛し
	if(IsHex) ++At;
	// 数字部の開始位置
	const size_t Digits = At;
	// デコード途中の符号値
	char32_t Code = 0;
	for(; At < Text.size() && Code < 0X110000; ++At) { // Unicode のコードポイントの上限の次
		// 数値文字参照の桁の累積
		if(const unsigned char Char = Text[At]; Char >= '0' && Char <= '9') {
			// 数字の取込
			Code = (IsHex ? Code << 4 : 10 * Code) + static_cast<uint32_t>(Char - '0');
		} else if(IsHex && (Char | 0X20) >= 'a' && (Char | 0X20) <= 'f') {
			// １６進英字の取込
			Code = Code << 4 | static_cast<uint32_t>((Char | 0X20) + 10 - 'a');
		} else break;
	}
	// 空白・タブへデコードされる完結した文字参照でない事の返戻
	if(At == Digits || At >= Text.size() || Text[At] != ';' || Code != ' ' && Code != '\t') return {0, '\0'};
	// 文字参照の長さとデコードした文字の返戻
	return {At - Pos + 1, static_cast<unsigned char>(Code)};
}

/**
 * 本文差替と未反映状態の共通更新関数
 * 旧木へ編集毎の範囲，又は編集の組を覆う１つの範囲を反映し，範囲の外の部分木を次の再解析が再利用出来る様にする
 * 編集毎の反映は，旧木で各編集の位置迄辿る段毎の子の位置に１を加えた数の和が，覆う範囲のバイト数に１を加えた量以下の場合だけ選ぶ
 * 新旧の本文長 B，控えの要素数 N，編集数 E，覆う範囲のバイト数 R と旧木の１回の編集の費用 Q に対し O(B + N + E + R + Q)
 * @tparam Str 新しい本文の文字列型
 * @param NewSrc 新しいソース文字列（右辺値なら所有権を移す）
 * @param Batch 旧本文へ適用した重ならない編集の組（位置順，`NewSrc` は旧本文に此の編集を適用した物）
 * @throws std::bad_alloc 新しい本文のメモリーを確保出来ない場合
 * @throws std::length_error 新しい本文が文字列の最大長を超える場合
 */
template<typename Str> void ParsedTree::AssignSrc(Str &&NewSrc, const std::span<const AppliedEdit> Batch) {
	// 本文が同一の場合の返戻
	if(NewSrc == static_cast<const std::string &>(*this)) return;
	// 旧木が持つコードの座標の編集（編集毎，又は組の最初の編集の始まりから最後の編集の終わり迄を覆う１つの編集，位置順）
	std::vector<TSInputEdit> Edits;
	if(Syntax.Tree) {
		const size_t DataLength = HaltedData == std::string::npos ? 0 : size() - HaltedData;
		const std::string_view OldText = GetCodeText(), NewText(NewSrc.data(), NewSrc.size() - DataLength);
		if(NewText.size() > std::numeric_limits<uint32_t>::max()) throw std::length_error("source exceeds the parser's position range");
		// 行内の列はコードポイント数でなく UTF-8 のバイト数とする
		const auto AdvancePoint = [](TSPoint Point, const std::string_view Text) -> TSPoint {
			for(const char Char : Text) {
				if(Char == '\n') {
					++Point.row;
					Point.column = 0;
				} else ++Point.column;
			}
			// 末尾の座標の返戻
			return Point;
		};
		// 逐語データを書き換える編集は木の座標の外（コードの終わりへの挿入はコードの編集で，逐語データが無ければコードの終わりは本文の終わり）
		const std::span<const AppliedEdit>::iterator CodeEnd = std::ranges::partition_point(
			Batch,
			[&OldText](const AppliedEdit &Applied) -> bool {
				// コードの中の編集である事の返戻
				return Applied.End <= OldText.size();
			}
		);
		if(CodeEnd != Batch.begin()) {
			const AppliedEdit &First = Batch.front(), &Last = *std::prev(CodeEnd);
			// 編集毎の木の編集は各編集の位置を含む枝を根から辿る為，旧木を同じ様に辿って段毎の子の位置に１を加えた数の和を量り，覆う範囲のバイト数（覆う１つの編集で解析し直す量）に１を加えた量以下の場合だけ採る
			const TSNode Root = ts_tree_root_node(Syntax.Tree.get());
			const uint64_t CoveredBytes = Last.End - First.Start + 2; // 量った和の上限（覆う範囲のバイト数に１を加えた量）の次の値
			uint64_t Steps = 0;
			HeldCursor Cursor(Root);
			for(std::span<const AppliedEdit>::iterator It = Batch.begin(); It != CodeEnd && Steps < CoveredBytes; ++It) {
				ts_tree_cursor_reset(&Cursor, Root);
				for(int64_t Child = 0; Child > -1 && Steps < CoveredBytes; Steps += static_cast<uint64_t>(Child) + 1) {
					Child = ts_tree_cursor_goto_first_child_for_byte(&Cursor, It->Start);
				}
			}
			if(Steps < CoveredBytes) {
				TSPoint Point{};
				uint32_t At = 0;
				for(std::span<const AppliedEdit>::iterator It = Batch.begin(); It != CodeEnd; ++It) {
					Point = AdvancePoint(Point, OldText.substr(At, It->Start - At));
					const TSPoint OldEnd = AdvancePoint(Point, OldText.substr(It->Start, It->End - It->Start));
					Edits.push_back(
						{
							It->Start,
							It->End,
							It->Start + (It->NewEnd - It->NewStart),
							Point,
							OldEnd,
							AdvancePoint(Point, NewText.substr(It->NewStart, It->NewEnd - It->NewStart))
						}
					);
					Point = OldEnd;
					At = It->End;
				}
			} else {
				const TSPoint StartPoint = AdvancePoint({}, OldText.substr(0, First.Start));
				Edits.push_back(
					{
						First.Start,
						Last.End,
						First.Start + (Last.NewEnd - First.NewStart),
						StartPoint,
						AdvancePoint(StartPoint, OldText.substr(First.Start, Last.End - First.Start)),
						AdvancePoint(StartPoint, NewText.substr(First.NewStart, Last.NewEnd - First.NewStart))
					}
				);
			}
		}
	}
	// 本文の差替
	const size_t DataLen = HaltedData == std::string::npos ? 0 : size() - HaltedData;
	std::string::operator=(std::forward<Str>(NewSrc));
	// 本文差替後の位置と解析状態の更新
	if(HaltedData != std::string::npos) HaltedData = size() - DataLen;
	// 後の編集から反映し，前の編集の旧本文の座標を保つ
	for(std::vector<TSInputEdit>::reverse_iterator It = Edits.rbegin(); It != Edits.rend(); ++It) {
		ts_tree_edit(Syntax.Tree.get(), &*It);
		Syntax.IsDirty = true;
	}
	// 本文と共に古く為るコメントの位置表の破棄
	Syntax.Lexemes.reset();
	Syntax.CommentSpans.clear();
	Syntax.HasCommentNodes = false;
	Syntax.HasCommentSpans = false;
	Syntax.Relations.reset();
	Syntax.HasParents = false;
	Syntax.HasNameBindings = false;
	Syntax.HasMacroStates = false;
	NameData.reset();
	ReboundDecls.clear();
	TemplateDecls.clear();
	TemplateKinds.reset();
	HasUnrepairedInputError.reset();
	// 終了
	return;
}

/**
 * 適用前の本文位置への逆マッピング関数（整形仕様 4.3 の診断位置）
 * 修復の編集の組を適用の逆順に辿り，置き換えたテキストの中の位置は置き換えた範囲の始まりへ戻す
 * 終わりの位置としては，其の位置で始まる編集を含めず，置き換えたテキストの中又は終わりの位置を置き換えた範囲の終わりへ戻す
 * 編集の組の数 B と組毎の編集の数 E に対し O(B log E)
 * @param Offset 現在の本文の位置
 * @param Batches 適用順の編集の組
 * @param IsEnd 直前の字の終わりの位置として戻すか
 * @return 修復を加える前の本文の位置
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
uint32_t ParsedTree::OffsetBeforeBatches(uint32_t Offset, const AppliedEditBatches &Batches, const bool IsEnd) {
	// 対象範囲の走査
	for(AppliedEditBatches::const_reverse_iterator Batch = Batches.rbegin(); Batch != Batches.rend(); ++Batch) {
		// 位置より前から始まる最後の編集（終わりの位置では，其の位置で始まる編集を含めない）
		const std::vector<AppliedEdit>::const_iterator After = std::upper_bound(
			Batch->begin(),
			Batch->end(),
			Offset,
			[IsEnd](const uint32_t Pos, const AppliedEdit &Edit) -> bool {
				// 編集後の始まりとの比較の返戻
				return IsEnd ? Pos <= Edit.NewStart : Pos < Edit.NewStart;
			}
		);
		if(After == Batch->begin()) continue;
		const AppliedEdit &Edit = *std::prev(After);
		if(IsEnd) Offset = Offset <= Edit.NewEnd ? Edit.End : Offset + Edit.End - Edit.NewEnd;
		else Offset = Offset < Edit.NewEnd ? Edit.Start : Offset + Edit.End - Edit.NewEnd;
	}
	// 修復前の本文の位置の返戻
	return Offset;
}

/**
 * 此の世代で記録したノードの数の取得関数
 * O(1)
 * @return 根を含む前順の記録の数（未収集なら０）
 */
size_t ParsedTree::GetRelationCount() const noexcept {
	// 未収集の場合は０とする記録の数の返戻
	return Syntax.Relations ? Syntax.Relations->Parents.Records.size() : 0;
}

/**
 * 此の世代の宣言と所属の表を収集済かの取得関数
 * O(1)
 * @return 名前の照会に必要な表を生成済なら真
 */
bool ParsedTree::HasCollectedNames() const noexcept {
	// 現在の木の収集状態の返戻
	return Syntax.HasNameBindings;
}

/**
 * 並列区間が読む宣言と導入経路の事前構築関数
 * 宣言の収集費用 C，全所属の導入経路の構築費用 Q に対し O(C + Q)
 * @throws std::bad_alloc 宣言又は経路のメモリーを確保出来ない場合
 * @throws std::length_error 名前又は経路の要素数が上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
void ParsedTree::PrepareNameReads() const {
	// 名前の表と，照会時にも遅延して作る導入経路の確定
	CollectMacroStates();
	CollectDeclaredNames();
	if(NameData) for(size_t Scope = 0; Scope < NameData->Bindings.size(); ++Scope) BuildNameRoutes(Scope);
	// 終了
	return;
}

/**
 * 名前の表を確定して共有木の並列照会へ入る生成関数
 * 名前と導入経路の構築費用 Q に対し O(Q)
 * @param Src 読む木（並列区間中は差替と再解析を行わない）
 * @throws std::bad_alloc 名前又は経路の領域を確保出来ない場合
 * @throws std::length_error 名前又は経路の要素数が上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
ParsedTree::NameReadGuard::NameReadGuard(const ParsedTree &Src) : HasOuterReader(Src.IsReadingNamesInParallel), Src(Src) {
	// 作業スレッドの起動前の収集と，遅延構築の停止
	Src.PrepareNameReads();
	Src.IsReadingNamesInParallel = true;
	// 終了
	return;
}

/**
 * 全作業スレッドの合流又は例外の後の読取状態の復元関数
 * O(1)
 */
ParsedTree::NameReadGuard::~NameReadGuard() {
	// 並列の読取状態の復元
	Src.IsReadingNamesInParallel = HasOuterReader;
	// 終了
	return;
}

/**
 * 使う位置で有効な宣言を同じファイルに持つ名前かの判定関数
 * 名前の束縛の解決費用 Q に対し O(Q)
 * @param Name 名前
 * @param Use 使う位置
 * @return 最寄の束縛が変数・仮引数・関数・列挙子なら `true`
 * @throws std::bad_alloc 導入経路のメモリーを確保出来ない場合
 * @throws std::length_error 導入経路の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParsedTree::IsDeclaredName(const std::string_view Name, const uint32_t Use) const {
	const NameBinding *const Binding = GetNameBinding(Name, Use);
	// 最寄の束縛の区分の返戻
	return Binding && Binding->IsKnown && !Binding->IsType && !Binding->IsNamespace;
}

/**
 * 後の `<` を型引数の開きと読み得る名前かの判定関数
 * 使う位置の最寄の束縛が型引数を受けない値なら，後の `<` は比較の演算子に限る
 * 修飾の要素数 P と名前の束縛の解決費用 Q に対し O(PQ)
 * @param Name 修飾付又は修飾の無い名前
 * @param Use 使う位置
 * @return 型引数を受けない値と確定した名前でなければ `true`
 * @throws std::bad_alloc 導入経路のメモリーを確保出来ない場合
 * @throws std::length_error 導入経路の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParsedTree::CanTakeTypeArgs(const std::string_view Name, const uint32_t Use) const {
	const NameBinding *const Binding = GetQualifiedNameBinding(Name, Use);
	// 型引数を受けない値と確定しない名前かの返戻
	return !Binding || !Binding->IsKnown || Binding->IsType || Binding->IsNamespace || Binding->IsTemplate;
}

/**
 * 後の `<` を型引数の開きと確定出来る名前かの判定関数
 * 使う位置の最寄の束縛がテンプレート又は関数なら，後の `<` を比較の演算子と読まない
 * 修飾の要素数 P と名前の束縛の解決費用 Q に対し O(PQ)
 * @param Name 修飾付又は修飾の無い名前
 * @param Use 使う位置
 * @return 型引数を受け得る型・値の宣言を確認出来れば `true`
 * @throws std::bad_alloc 導入経路のメモリーを確保出来ない場合
 * @throws std::length_error 導入経路の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParsedTree::HasTemplateBinding(const std::string_view Name, const uint32_t Use) const {
	const NameBinding *const Binding = GetQualifiedNameBinding(Name, Use);
	// 確定した束縛が型引数を受け得る宣言かの返戻
	return Binding && Binding->IsKnown && Binding->IsTemplate;
}

/**
 * 型引数を比較の被演算子とも読めるかの判定関数
 * 型だけを表す型引数（組込型，型の修飾子を持つ型，ポインター・参照の型等）は被演算子に為らず，型引数の中の実体化も，其の型引数を同じ条件で読む
 * 子列を収集済の型引数の部分の総数 N に対し O(N)
 * @param Arg 型引数の並びの要素
 * @return 式の被演算子とも読めれば `true`
 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
 */
bool ParsedTree::CanBeOperand(const ParsedChild &Arg) const {
	for(std::vector<const ParsedChild *> Args{&Arg}; !Args.empty();) {
		const ParsedChild *const Current = Args.back();
		Args.pop_back();
		std::span<const ParsedChild> Parts = GetChildrenAt(Current->Relation);
		if(Parts.empty() || !Parts.front().IsNamed) continue;
		// 組込型と，型を導入する語で始まる型（依存型名・`decltype`・種別付の型名）
		const TSNode Head = Parts.front().Node;
		const std::span<const ParsedChild> Words = GetChildrenAt(Parts.front().Relation);
		const bool HasTypeHead = Is(Head, Core::Role::PrimitiveType) || GetProfile().IsBuiltinCastType(GetView(Head)) ||
		Is(Head, Core::Role::DeclTypeChild) && !Is(Head, Core::Role::QualifiedIdentifier) && !Words.empty() && !Words.front().IsNamed;
		const ParsedChild *Tail = &Parts.back();
		const bool IsPtrOrRef = Is(Tail->Node, Core::Role::AbstractPtr) || Is(Tail->Node, Core::Role::RefDeclarator);
		while(Is(Tail->Node, Core::Role::AbstractPtr) || Is(Tail->Node, Core::Role::RefDeclarator)) {
			Tail = &GetChildrenAt(Tail->Relation).back();
		}
		// 宣言子の無い型と，型の修飾子を持つ型と，ポインター・参照の記号で終わる型と，其れらの配列の型の返戻
		if(
			HasTypeHead && Parts.size() == 1 || Is(Head, Core::Role::TypeQualifier) || Is(Tail->Node, Core::Role::TypeQualifier) ||
			IsPtrOrRef && !Tail->IsNamed || (HasTypeHead || IsPtrOrRef) && Is(Tail->Node, Core::Role::AbstractArray)
		) return false;
		// 型引数の中の実体化も，同じ比較の連なりの続きに為る
		const ParsedChild *Inner = Current;
		while(Parts.size() == 1 || Is(Inner->Node, Core::Role::QualifiedIdentifier)) {
			Inner = &Parts.back();
			Parts = GetChildrenAt(Inner->Relation);
		}
		if(!Is(Inner->Node, Core::Role::TemplateInstantiationType)) continue;
		const std::span<const ParsedChild>::iterator List = std::ranges::find_if(
			Parts,
			[this](const ParsedChild &Child) -> bool {
				// 名前付の型引数リストかの返戻
				return Child.IsNamed && Is(Child.Node, Core::Role::AngleBracketList);
			}
		);
		if(List == Parts.end()) continue;
		const std::span<const ParsedChild> Nested = GetChildrenAt(List->Relation);
		// 被演算子の無い並びの返戻
		if(std::ranges::none_of(Nested, &ParsedChild::IsNamed)) return false;
		for(const ParsedChild &Child : Nested) Args.push_back(&Child);
	}
	// 全ての部分を被演算子とも読める事の返戻
	return true;
}

/**
 * 名前のハッシュ算出関数
 * 名前の長さ N に対し O(N)
 * @param Name 所有する名前又は本文から得た名前のビュー
 * @return 名前のテキストに対応するハッシュ値
 */
size_t ParsedTree::NameHash::operator()(const std::string_view Name) const noexcept {
	// 文字列とビューの照会を同じハッシュで扱う為の返戻
	return std::hash<std::string_view>()(Name);
}

/**
 * マクロ置換の有無が未確定かの判定関数
 * 展開の事実の取得費用 Q に対し O(Q)
 * @param Name 対象名
 * @param Use 使用位置
 * @return インクルード・条件枝又は別名の循環に依って未確定なら `true`
 * @throws std::bad_alloc 展開の事実を確保出来ない場合
 * @throws std::length_error 展開の事実の要素数上限を超える場合
 */
bool ParsedTree::IsMacroUncertain(const std::string_view Name, const uint32_t Use) const {
	const MacroFacts Facts = GetMacroFacts(Name, Use);
	// 別名の先が未確定であるか，解決が確定しない事の返戻
	return Facts.State == MacroState::Unknown || Facts.IsCyclic;
}

/**
 * 使用位置で関数形式マクロ又は其の別名に束縛される名前かの判定関数
 * 展開の事実の取得費用 Q に対し O(Q)
 * @param Name 呼出先の名前
 * @param Use 使用位置
 * @return 有効な定義を辿って関数形式マクロへ達するなら `true`
 * @throws std::bad_alloc 展開の事実を確保出来ない場合
 * @throws std::length_error 展開の事実の要素数上限を超える場合
 */
bool ParsedTree::IsFunctionMacro(const std::string_view Name, const uint32_t Use) const {
	const MacroFacts Facts = GetMacroFacts(Name, Use);
	// 別名の先の有効な定義が関数形式である事の返戻
	return Facts.State == MacroState::Defined && Facts.IsFunctionLike;
}

/**
 * 使用位置から見えて，事実に使える最寄の束縛の取得関数
 * 事実に使わない束縛を飛ばし，其の前で見える束縛を辿る
 * 名前の解決費用 Q，辿った束縛の数 S，束縛毎の飛ばしの判定費用 R，控えの数 F に対し O(S(Q + R + log(F + 1)))
 * @param Name 名前
 * @param Use 使用位置
 * @param SkipTo 束縛を事実に使わない時に其の前の束縛を辿る位置を返す関数（空なら全ての束縛を使い，返す位置が今の照会位置より前でなければ束縛無とする）
 * @param Facts 辿った位置毎の結果の控え（空なら控えない）
 * @return 区分の確定した束縛（無ければ空）
 * @throws std::bad_alloc 導入経路又は控えのメモリーを確保出来ない場合
 * @throws std::length_error 導入経路の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
const ParsedTree::NameBinding *ParsedTree::GetUsableBinding(
	const std::string_view Name,
	const uint32_t Use,
	const std::function<std::optional<uint32_t>(const NameBinding &)> &SkipTo,
	BindingMemo *const Facts
) const {
	// 辿った位置の記録と，使える束縛の探索
	std::vector<uint32_t> Visited;
	const NameBinding *Usable = nullptr;
	for(uint32_t At = Use; true;) {
		if(Facts) {
			if(const BindingMemo::const_iterator Known = Facts->find({At, Name}); Known != Facts->end()) {
				Usable = Known->second;
				break;
			}
			Visited.push_back(At);
		}
		const NameBinding *const Binding = GetNameBinding(Name, At);
		// 束縛が無いか，区分を確定出来ない名前の終了
		if(!Binding || !Binding->IsKnown) break;
		const std::optional<uint32_t> Before = SkipTo ? SkipTo(*Binding) : std::nullopt;
		if(!Before) {
			Usable = Binding;
			break;
		}
		// 前へ進まない場合の終了
		if(*Before >= At) break;
		At = *Before;
	}
	if(Facts) for(const uint32_t Visit : Visited) Facts->emplace(std::pair{Visit, Name}, Usable);
	// 使える束縛の返戻
	return Usable;
}

/**
 * 使用位置で非マクロの事実を持つ名前かの判定関数
 * 通常の宣言・標準契約と，使用位置でのマクロ置換の有無を別に照会する
 * 名前の解決費用 Q，インクルード数 I，辿った束縛の数 S，束縛毎の飛ばしの判定費用 R，控えの数 F に対し O(S(Q + R + log(F + 1)) + log(I + 1))
 * @param Name 名前
 * @param Use 使用位置
 * @param SkipTo 束縛を事実に使わない時に其の前の束縛を辿る位置を返す関数（空なら全ての束縛を使い，返す位置が今の照会位置より前でなければ事実無とする）
 * @param Facts 辿った位置毎の結果の控え（空なら控えない）
 * @return プリプロセッサーディレクティブの影響を受けない有効な宣言が有れば `true`
 * @throws std::bad_alloc 導入経路のメモリーを確保出来ない場合
 * @throws std::length_error 導入経路の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParsedTree::IsNonMacroName(
	const std::string_view Name,
	const uint32_t Use,
	const std::function<std::optional<uint32_t>(const NameBinding &)> &SkipTo,
	BindingMemo *const Facts
) const {
	// 前処理の状態の確定
	// 非マクロの照会は，宣言の遅延収集より先に前処理の状態を確定する
	CollectMacroStates();
	if(const MacroState State = GetMacroDef(Name, Use).State; State != MacroState::Undefined && State != MacroState::Cancelled) {
		// マクロ置換の可能性を除けない場合の返戻
		return false;
	}
	// 登録済の標準契約の名前の返戻
	if(GetProfile().IsSpelling(Name, Core::Word::NonMacroName)) return true;
	const NameBinding *const Binding = GetUsableBinding(Name, Use, SkipTo, Facts);
	// 名前を宣言する其の位置自身を宣言から解決した使用に数えず，通常の束縛が確定したかの返戻
	return Binding && Binding->Origin != Use;
}

/**
 * 前の編集迄の対応への次の編集の組の合成関数
 * 組の最初の編集より前の区間は変えず，後の区間だけを組の編集に沿って作り直す
 * 区間数 P，組の編集数 E，組の最初の編集から後の区間数 T に対し O(log(P + 1) + E + T)，追加領域 O(T)
 * @param Pieces 前の編集迄の対応（始まりの順，組を合成した対応に替える）
 * @param Batch 前の編集の後の本文へ適用した，重ならない編集の組（位置順）
 * @param IsEnd 直前の字の終わりの位置として戻す対応か
 * @throws std::bad_alloc 対応の区間の領域を確保出来ない場合
 * @throws std::length_error 対応の区間の要素数上限を超える場合
 */
void ParsedTree::ComposeOffsets(std::vector<OffsetPiece> &Pieces, const std::span<const AppliedEdit> Batch, const bool IsEnd) {
	const std::vector<OffsetPiece>::iterator First =
	std::ranges::lower_bound(Pieces, Batch.front().NewStart, {}, &OffsetPiece::Begin);
	OffsetPiece Cur = First == Pieces.begin() ? OffsetPiece() : *std::prev(First); // 読む位置を含む，前の編集迄の対応の区間
	const std::vector<OffsetPiece> Tail(First, Pieces.end());
	Pieces.erase(First, Pieces.end());
	size_t Next = 0; // `Cur` の次の区間
	const auto OriginOf = [&Cur](const uint32_t Pos) -> uint32_t {
		// 読む位置に対応する編集前の位置の返戻
		return Cur.IsFixed ? Cur.Origin : Cur.Origin + Pos - Cur.Begin;
	};
	for(size_t Idx = 0; Idx < Batch.size(); ++Idx) {
		const AppliedEdit &Edit = Batch[Idx];
		// 置き換えた字は，全て置き換える前の範囲の端へ戻す
		if(Edit.NewStart < Edit.NewEnd) {
			const uint32_t Edge = IsEnd ? Edit.End : Edit.Start;
			while(Next < Tail.size() && (IsEnd ? Tail[Next].Begin < Edge : Tail[Next].Begin <= Edge)) Cur = Tail[Next++];
			Pieces.push_back({Edit.NewStart, OriginOf(Edge), true});
		}
		const bool IsLast = Idx + 1 == Batch.size();
		// 次の編集が接すれば，間に残る字は無い
		if(!IsLast && Batch[Idx + 1].Start == Edit.End) continue;
		while(Next < Tail.size() && Tail[Next].Begin <= Edit.End) Cur = Tail[Next++];
		Pieces.push_back({Edit.NewEnd, OriginOf(Edit.End), Cur.IsFixed});
		for(; Next < Tail.size() && (IsLast || Tail[Next].Begin < Batch[Idx + 1].Start); ++Next) {
			Cur = Tail[Next];
			Pieces.push_back({Cur.Begin - Edit.End + Edit.NewEnd, Cur.Origin, Cur.IsFixed});
		}
	}
	// 終了
	return;
}

/**
 * 準備だけを戻した位置の取得関数
 * 同じ方向へ適用した重ならない編集を１組へ纏めて順に合成し，合成した１つの対応を二分探索する（後ろから前への編集で接する物は，同じ位置へ補った字の前へ先に除いた字が戻る為，組を分けて順に戻す）
 * 初回の編集数 P と，各組の最初の編集から後に在る区間数の和 T に対し O(P log(P + 1) + T)，以後は O(log(P + 1))，追加領域 O(P)
 * @param Offset 修復前の解析用の位置
 * @param IsEnd 直前の字の終わりの位置として戻すか（其の位置で始まる編集を含めない）
 * @return 準備前のテキストの位置
 * @throws std::bad_alloc 準備の組の領域を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
uint32_t ParsedTree::OffsetBeforePreparation(const uint32_t Offset, const bool IsEnd) const {
	// 初回の対応の合成
	if(PreparationPieces.front().empty() && !PreparationEdits.empty()) {
		std::array<std::vector<OffsetPiece>, 2> Composed;
		for(size_t Begin = 0; Begin < PreparationEdits.size();) {
			size_t End = Begin + 1;
			const bool IsForward = End == PreparationEdits.size() || PreparationEdits[End].Start > PreparationEdits[Begin].Start;
			for(; End < PreparationEdits.size(); ++End) {
				if(
					const AppliedEdit &Prev = PreparationEdits[End - 1], &Cur = PreparationEdits[End];
					IsForward ? Cur.Start < Prev.NewEnd : Cur.End >= Prev.Start
				) break;
			}
			std::vector<AppliedEdit> Batch(
				PreparationEdits.begin() + static_cast<std::ptrdiff_t>(Begin),
				PreparationEdits.begin() + static_cast<std::ptrdiff_t>(End)
			);
			int64_t Delta = 0;
			if(IsForward) for(AppliedEdit &Edit : Batch) {
				const int64_t Change = static_cast<int64_t>(Edit.End - Edit.Start) - (Edit.NewEnd - Edit.NewStart);
				Edit.Start = static_cast<uint32_t>(Edit.Start + Delta);
				Edit.End = static_cast<uint32_t>(Edit.End + Delta);
				Delta += Change;
			} else {
				std::reverse(Batch.begin(), Batch.end());
				for(AppliedEdit &Edit : Batch) {
					const int64_t Change = static_cast<int64_t>(Edit.NewEnd - Edit.NewStart) - (Edit.End - Edit.Start);
					Edit.NewStart = static_cast<uint32_t>(Edit.NewStart + Delta);
					Edit.NewEnd = static_cast<uint32_t>(Edit.NewEnd + Delta);
					Delta += Change;
				}
			}
			for(const bool IsEndPos : {false, true}) ComposeOffsets(Composed[IsEndPos], Batch, IsEndPos);
			Begin = End;
		}
		PreparationPieces = std::move(Composed);
	}
	const std::vector<OffsetPiece> &Pieces = PreparationPieces[IsEnd];
	const std::vector<OffsetPiece>::const_iterator After = std::upper_bound(
		Pieces.begin(),
		Pieces.end(),
		Offset,
		[IsEnd](const uint32_t Pos, const OffsetPiece &Piece) -> bool {
			// 区間の始まりとの比較（終わりの位置では，其の位置で始まる区間を含めない）の返戻
			return IsEnd ? Pos <= Piece.Begin : Pos < Piece.Begin;
		}
	);
	// 最初の編集より前の位置の返戻
	if(After == Pieces.begin()) return Offset;
	const OffsetPiece &Piece = *std::prev(After);
	// 準備前の位置の返戻
	return Piece.IsFixed ? Piece.Origin : Piece.Origin + Offset - Piece.Begin;
}

/**
 * 修復前の本文の位置の取得関数
 * 編集の組の数 B と組毎の編集数 E に対し O(B log(E + 1))
 * @param Offset 修復後の位置
 * @param IsEnd 直前の字の終わりの位置として戻すか（其の位置で始まる編集を含めない）
 * @return 修復前の本文の位置
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
uint32_t ParsedTree::OffsetBeforeEdits(const uint32_t Offset, const bool IsEnd) const {
	// 修復だけを戻した位置の返戻
	return OffsetBeforeBatches(Offset, EditBatches, IsEnd);
}

/**
 * 標準ヘッダーのインクルードで導入し得る文字列化するアサーションへ解決するかの判定関数（整形仕様 2.1, 5.6, 5.7）
 * 綴りの一致だけでなく，使用位置のマクロの状態が未確定（入力の定義・取消の後の未読のインクルード，又は状態の異なる条件枝の合流）の名前だけを対象とする
 * 未読のインクルードは標準ヘッダーの `assert` を導入し得る為，未定義・取消済・入力の定義で確定した名前は対象にしない
 * 名前の長さ B に対し O(B)
 * @param Name 対象名
 * @param Def 使用位置の定義
 * @return 標準ヘッダーの `assert` へ解決し得れば `true`
 */
bool ParsedTree::IsStandardAssertion(const std::string_view Name, const MacroDef &Def) const {
	// 未確定の状態のアサーションの綴りかの返戻
	return Def.State == MacroState::Unknown && GetProfile().IsSpelling(Name, Core::Word::StringizingAssertion);
}

/**
 * 使用位置の定義の展開を辿って確定した事実の共有取得関数（整形仕様 5.7.2，10.2）
 * 本体の名前は同じ使用位置の定義で更に展開し，条件枝で分かれる定義は全ての枝の本体を読む
 * 参照する名前を１度ずつ集め，展開の性質と宣言の名前の有無を参照元へ逆向に伝え，別名の先を求める
 * 辿った全ての名前の事実を記録し，其の束縛が何れも変わらない区間では読み直さない
 * インクルードに依る状態は世代を比べて決め，世代が変わっても記録を保つ
 * 初回に辿る名前の数 N，其の本体の大きさと名前の長さの和 B，同名の記録数 M，世代の数 E に対し期待値 O(B + N log(M + 1) + log(E + 1))，共有時は名前の長さ L に対し期待値 O(L + log(E + 1))
 * @param Name 対象名
 * @param Use 使用位置
 * @return 使用位置で確定した事実
 * @throws std::bad_alloc 作業列又は事実の記録を確保出来ない場合
 * @throws std::length_error 作業列又は事実の記録の要素数上限を超える場合
 */
ParsedTree::MacroFacts ParsedTree::GetMacroFacts(const std::string_view Name, const uint32_t Use) const {
	// 未読のインクルードの後の状態を，使用位置の世代で確定する関数
	const auto Settle = [&](MacroFacts Facts) -> MacroFacts {
		const uint32_t Epoch = GetMacroEpoch(Use);
		if(Facts.Epoch != Epoch) Facts.State = MacroState::Unknown;
		// 入力の置換本体から後のインクルードが定義し直し得る名前は，本体の性質に依らず結合が定まらない
		if(Facts.Origin && *Facts.Origin != Epoch) Facts.Props |= static_cast<uint8_t>(MacroProp::Unsettled);
		// 使用位置の事実の返戻
		return Facts;
	};
	// 使用位置で有効な記録の取得関数
	const auto FindKnown = [&](const std::string_view Target) -> const MacroFacts * {
		// 前処理の状態の収集前の返戻
		if(!NameData) return nullptr;
		const std::unordered_map<std::string_view, MacroFacts>::const_iterator Known = NameData->Facts.find(Target);
		// 束縛の変わらない区間の記録の返戻
		return Known != NameData->Facts.end() && Known->second.Start <= Use && Use < Known->second.Limit ? &Known->second : nullptr;
	};
	// 定義其の物の事実の取得関数
	const auto ReadOwn = [Use](const std::string_view Target, const MacroDef &Def) -> MacroFacts {
		// 参照先を辿る前の事実の返戻
		return {
			Use,
			std::numeric_limits<uint32_t>::max(),
			Def.Epoch,
			Def.State,
			Def.Body.get(),
			Def.Body ? Target : std::string_view(),
			Def.IsFunctionLike
		};
	};
	// 記録済の事実の返戻
	if(const MacroFacts *const Known = FindKnown(Name); Known) return Settle(*Known);
	// 置換本体の無い名前の返戻
	if(const MacroDef Def = GetInputMacroDef(Name, Use); !Def.Body) return Settle(ReadOwn(Name, Def));
	constexpr uint8_t Naming = 32; // 宣言の名前を与えない事を伝えるビット（展開の性質のビットと重ならない）
	// 展開で辿る名前
	struct Expansion {
		std::string_view Name; // 展開する名前
		MacroDef Def; // 使用位置の入力の定義
		MacroFacts Facts; // 求める事実
		bool IsKnown; // 記録済の事実か
		size_t Alias = std::string::npos; // 未だ辿って居ない別名の先の番号（無ければ番兵）
		size_t Unread = 0; // 宣言の名前を与えない事が未だ確定して居ない項目の数
		bool IsOnPath = false; // 別名を辿って居る途中か
		std::vector<std::pair<size_t, uint8_t>> Users{}; // 参照元の番号と，参照元へ伝わるビット
	};
	std::vector<Expansion> Items;
	std::unordered_map<std::string_view, size_t> Indices;
	std::vector<std::pair<size_t, uint8_t>> Pending; // 参照元へ未だ伝えて居ないビット
	uint32_t Limit = std::numeric_limits<uint32_t>::max();
	// 辿る名前の番号の取得関数
	const auto Add = [&](const std::string_view Target) -> size_t {
		const auto [Found, IsNew] = Indices.try_emplace(Target, Items.size());
		// 既に加えた名前の返戻
		if(!IsNew) return Found->second;
		if(const MacroFacts *const Known = FindKnown(Target); Known) {
			Limit = std::min(Limit, Known->Limit);
			Items.push_back({Target, {}, *Known, true});
		} else {
			MacroDef Def = GetInputMacroDef(Target, Use, &Limit);
			const MacroFacts Own = ReadOwn(Target, Def);
			Items.push_back({Target, std::move(Def), Own, false});
		}
		// 加えた名前の番号の返戻
		return Found->second;
	};
	Add(StoreName(Name));
	for(size_t Idx = 0; Idx < Items.size(); ++Idx) {
		if(!Items[Idx].IsKnown) {
			const MacroDef Def = Items[Idx].Def;
			if(Def.Body) Items[Idx].Facts.Origin = Def.IsRedefinable ? std::numeric_limits<uint32_t>::max() : Def.Epoch;
			bool HasName = !Def.Body || Def.InputState == MacroState::Undefined;
			for(const std::shared_ptr<const MacroBody> &Body : GetMacroBranches(Def.Body)) {
				// 関数形式の定義は，実引数列を伴わない名前を置き換えない
				HasName = HasName || Body->IsFunctionLike;
				Items[Idx].Facts.Props |= Body->Props;
				for(const auto &[Ref, Mask] : Body->Refs) {
					const size_t Target = Add(Ref);
					Items[Target].Users.emplace_back(Idx, Mask);
				}
				for(const std::string_view Ref : Body->DeclNames) {
					const size_t Target = Add(Ref);
					Items[Target].Users.emplace_back(Idx, Naming);
					++Items[Idx].Unread;
				}
			}
			if(Def.State == MacroState::Defined && !Def.Alias.empty()) {
				const size_t Target = Add(Def.Alias);
				Items[Idx].Alias = Target;
			}
			if(HasName) ++Items[Idx].Unread;
			Items[Idx].Facts.IsNameless = !Items[Idx].Unread;
		}
		const MacroFacts &Facts = Items[Idx].Facts;
		Pending.emplace_back(Idx, static_cast<uint8_t>(Facts.Props | (Facts.IsNameless ? Naming : 0)));
	}
	// 各ビットは名前毎に高々１度だけ伝わり，循環する展開では，自身の名前が残る為に宣言の名前を与えない事が伝わらない
	while(!Pending.empty()) {
		const auto [Idx, Bits] = Pending.back();
		Pending.pop_back();
		for(const auto &[User, Mask] : Items[Idx].Users) {
			MacroFacts &Facts = Items[User].Facts;
			const uint8_t Passed = Bits & Mask;
			uint8_t Added = Passed & static_cast<uint8_t>(~(Facts.Props | Naming));
			Facts.Props |= Added;
			if(Passed & Naming && !--Items[User].Unread) {
				Facts.IsNameless = true;
				Added |= Naming;
			}
			if(Added) Pending.emplace_back(User, Added);
		}
	}
	// 本体の括弧の外の参照先の世代の，参照元への伝達（各項目の世代は高々１度だけ番兵へ変わる）
	std::vector<size_t> Origins(Items.size());
	std::iota(Origins.begin(), Origins.end(), static_cast<size_t>(0));
	while(!Origins.empty()) {
		const size_t Idx = Origins.back();
		Origins.pop_back();
		const std::optional<uint32_t> Origin = Items[Idx].Facts.Origin;
		if(Origin) for(const auto &[User, Mask] : Items[Idx].Users) {
			std::optional<uint32_t> &Known = Items[User].Facts.Origin;
			if(!(Mask & static_cast<uint8_t>(MacroProp::Unsettled)) || Known == Origin || Known == std::numeric_limits<uint32_t>::max()) {
				continue;
			}
			Known = std::numeric_limits<uint32_t>::max();
			Origins.push_back(User);
		}
	}
	std::vector<size_t> Path;
	for(size_t First = 0; First < Items.size(); ++First) {
		size_t Idx = First;
		for(; Items[Idx].Alias != std::string::npos && !Items[Idx].IsOnPath; Idx = Items[Idx].Alias) {
			Items[Idx].IsOnPath = true;
			Path.push_back(Idx);
		}
		// 辿って居る途中の名前へ戻る別名は循環し，何の名前からも循環の全ての記録を辿る
		if(MacroFacts &Facts = Items[Idx].Facts; Items[Idx].Alias != std::string::npos) {
			Facts.IsCyclic = true;
			for(size_t Pos = Path.size(); Path[--Pos] != Idx;) if(Items[Path[Pos]].Facts.Epoch != Facts.Epoch) {
				Facts.Epoch = std::numeric_limits<uint32_t>::max();
			}
		}
		for(; !Path.empty(); Path.pop_back()) {
			Expansion &Item = Items[Path.back()];
			const MacroFacts Target = Items[Item.Alias].Facts;
			Item.Facts.State = Target.State;
			Item.Facts.Body = Target.Body;
			Item.Facts.IsFunctionLike = Target.IsFunctionLike;
			Item.Facts.IsCyclic = Target.IsCyclic;
			if(Item.Facts.Epoch != Target.Epoch) Item.Facts.Epoch = std::numeric_limits<uint32_t>::max();
			// 標準のアサーションと為り得る名前は，別名の先と異なる呼出先を持ち得る
			if(!Target.Last.empty() && !GetProfile().IsSpelling(Item.Name, Core::Word::StringizingAssertion)) Item.Facts.Last = Target.Last;
			Item.Alias = std::string::npos;
		}
	}
	for(Expansion &Item : Items) if(!Item.IsKnown && Item.Def.Body) {
		Item.Facts.Limit = Limit;
		NameData->Facts.insert_or_assign(Item.Name, Item.Facts);
	}
	// 辿って確定した事実の返戻
	return Settle(Items.front().Facts);
}

/**
 * 使用位置の定義と参照先，先頭の `else` では代入する実引数も，指定した性質を持つかの判定関数
 * 展開の事実の取得費用 Q，次のトークンと呼出の読取費用 T に対し O(Q + T)
 * @param Name 対象名
 * @param Use 使用位置
 * @param Prop 照会する性質
 * @return 使用位置で性質を持つ場合は `true`
 * @throws std::bad_alloc 走査のメモリーを確保出来ない場合
 * @throws std::length_error 走査列が要素数上限を超える場合
 * @throws std::out_of_range 照会するテキストが範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParsedTree::HasMacroProp(const std::string_view Name, const uint32_t Use, const MacroProp Prop) const {
	// 入力に定義の無い名前は，事前定義やインクルードに依る状態に拘らず置換本体の性質を持たない
	if(!NameData || !NameData->MacroDefs.contains(Name)) return false;
	// 定義と参照先から決まる性質の返戻
	if(GetMacroFacts(Name, Use).Props & static_cast<uint8_t>(Prop)) return true;
	// 使用位置の実引数を要しない性質の返戻
	if(Prop != MacroProp::Else) return false;
	// 構文上の実引数列が無い場合も，前処理のトークンで開括弧を確かめ，同じ呼出の記録を使う
	size_t Next = Use + Name.size();
	MacroToken Token{};
	if(ReadMacroToken(*this, Next, Token) && Token.Text == "(") {
		GetMacroCall(static_cast<uint32_t>(Next - 1), static_cast<uint32_t>(Use + Name.size()), TSNode{});
	}
	// 先頭へ届いた実引数の性質の返戻
	return NameData->ElseCalls.contains(Use);
}

/**
 * マクロの名前と呼出の並ぶ綴りが，其の先頭又は実引数の先頭に，綴り又は展開で `else` を持つかの判定関数
 * 解析用のテキストへ置き換えた呼出は，本文に実引数が残らない為，元の綴りから読む
 * マクロの名前と呼出は越え，呼出の実引数の先頭も，本体に現れない仮引数の実引数を除き，其の呼出の位置と同じに扱う
 * 実引数の先頭と定義の本体に在る綴りを繋いで `else` に為る呼出も，連結で `else` を作り得る物に数える
 * 綴りの長さ N と，先頭の名前毎の展開の事実と，初めて読む本体の値の流れの取得費用 Q に対し O(N + Q)
 * @param Text 名前から始まる綴り
 * @param Use 綴りの位置
 * @return 先頭に `else` を持ち得れば `true`
 * @throws std::bad_alloc 走査のメモリーを確保出来ない場合
 * @throws std::length_error 走査列が要素数上限を超える場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParsedTree::HasElseLead(const std::string_view Text, const uint32_t Use) const {
	size_t Pos = 0;
	MacroToken Token{};
	// 閉じを待つ括弧
	struct OpenGroup {
		bool IsLeading; // 開括弧の前が先頭か
		const MacroBody *Body; // 呼び出す定義の本体（確定しない呼出は `nullptr`）
		uint32_t Arg; // 読取中の実引数の番号
	};
	std::vector<OpenGroup> Groups;
	const MacroBody *Callee = nullptr; // 直前の名前の，確定した関数形式の定義の本体
	const std::vector<std::string_view> &Words = GetRules().Words[static_cast<size_t>(Core::Word::AlternateBranch)];
	std::unordered_set<std::string_view> Parts; // 実引数の先頭の，`else` の一部の綴り
	bool CanPaste = NameData && NameData->HasPastedNames; // 呼出が実引数を連結し得るか
	// `else` の一部の綴りの追加
	const auto AddPart = [&Words](const std::string_view Word, std::unordered_set<std::string_view> &Found) -> void {
		// 一部と一致する綴りの追加
		if(
			!Word.empty() && std::ranges::any_of(
				Words,
				[Word](const std::string_view Branch) -> bool {
					// 一部かの返戻
					return Branch.find(Word) != std::string_view::npos;
				}
			)
		) Found.insert(Word);
		// 終了
		return;
	};
	// 読取中の実引数の先頭が，呼出の先頭に為り得るかの照合
	const auto CanArgLead = [this](const OpenGroup &Group) -> bool {
		// 先頭でない呼出と，本体を確定出来ない呼出の返戻
		if(!Group.IsLeading || !Group.Body) return Group.IsLeading;
		const uint32_t Param = std::min(Group.Arg, Group.Body->VariadicParam);
		const std::vector<bool> &IsPlaced = GetBodyFlows(*Group.Body).IsPlaced;
		// 対応する仮引数が本体に現れる事の返戻
		return Param < IsPlaced.size() && IsPlaced[Param];
	};
	for(bool IsLeading = true; (IsLeading || !Groups.empty()) && ReadMacroToken(Text, Pos, Token);) {
		const MacroBody *const Called = std::exchange(Callee, nullptr);
		if(Token.IsIdentifier) {
			// 綴り又は展開で先頭に `else` を持つ事の返戻
			if(
				IsLeading && (
					GetProfile().IsSpelling(Token.Text, Core::Word::AlternateBranch) ||
					HasMacroBinding(Token.Text, Use) && GetMacroFacts(Token.Text, Use).Props & static_cast<uint8_t>(MacroProp::Else)
				)
			) return true;
			// 展開してから繋ぐ名前は，別名の先の綴りで調べる
			if(IsLeading && !Groups.empty()) {
				AddPart(HasMacroBinding(Token.Text, Use) ? GetMacroDef(Token.Text, Use).Alias : Token.Text, Parts);
			}
			// 先頭の語は，定義の見えない名前でも後の実引数を調べる
			if(IsLeading && IsFunctionMacro(Token.Text, Use)) {
				const MacroBody *const Body = GetMacroFacts(Token.Text, Use).Body;
				if(Body && !Body->Branches) Callee = Body;
			}
		} else if(Token.Text == "(") {
			Groups.push_back({IsLeading, Called, 0});
			CanPaste = CanPaste || !Called;
			IsLeading = CanArgLead(Groups.back());
		} else if(Token.Text == "," && !Groups.empty()) {
			++Groups.back().Arg;
			IsLeading = CanArgLead(Groups.back());
		} else if(Token.Text == ")" && !Groups.empty()) {
			IsLeading = Groups.back().IsLeading;
			Groups.pop_back();
		} else IsLeading = false;
	}
	// 連結で `else` を作る綴りの無い事の返戻
	if(Parts.empty() || !CanPaste) return false;
	if(NameData && !std::exchange(NameData->HasElseParts, true)) {
		for(const auto &[Name, Defs] : NameData->MacroDefs) for(const MacroDef &Def : Defs) {
			AddPart(Def.Alias, NameData->ElseParts);
			if(Def.Body) for(const std::string_view Half : GetBodyFlows(*Def.Body).Halves) AddPart(Half, NameData->ElseParts);
		}
	}
	if(NameData) Parts.insert(NameData->ElseParts.begin(), NameData->ElseParts.end());
	// 集めた綴りを先頭から繋いで `else` を作れる事の返戻
	return std::ranges::any_of(
		Words,
		[&Parts](const std::string_view Branch) -> bool {
			std::vector<bool> IsJoined(Branch.size() + 1, false); // 繋いだ綴りが其の長さの接頭辞に為るか
			IsJoined.front() = true;
			for(size_t Size = 0; Size < Branch.size(); ++Size) if(IsJoined[Size]) {
				for(const std::string_view Part : Parts) if(Branch.substr(Size).starts_with(Part)) IsJoined[Size + Part.size()] = true;
			}
			// 綴りの全てを作れたかの返戻
			return IsJoined.back();
		}
	);
}

/**
 * 後に続く宣言・式の一部と確定するマクロの名前かの判定関数
 * 記号を含まない置換の決まる名前は，其れだけで完結する項目に為らず，原文の改行に依らず後に続く（整形仕様 2.1，5.4）
 * マクロの記録の数 M と，展開の事実の取得費用 Q に対し O(log(M + 1) + Q)
 * @param Name 対象名
 * @param Use 使用位置
 * @return 使用位置で確定した定義の置換が記号を含まなければ `true`
 * @throws std::bad_alloc 走査のメモリーを確保出来ない場合
 * @throws std::length_error 走査列が要素数上限を超える場合
 */
bool ParsedTree::IsStmtPart(const std::string_view Name, const uint32_t Use) const {
	// 記号を含まない置換の決まる名前かの返戻
	return GetMacroDef(Name, Use).State == MacroState::Defined && !HasMacroProp(Name, Use, MacroProp::Symbol);
}

/**
 * 使用位置の定義の展開が宣言の名前を与えないかの判定関数（整形仕様 5.7.2）
 * 空・属性・修飾語へ展開する定義の名前は，宣言の名前の位置に在っても名前を導入しない
 * 展開の事実の取得費用 Q に対し O(Q)
 * @param Name 対象名
 * @param Use 使用位置
 * @return 関数形式でない定義が在り，展開に宣言の名前に為り得る名前が残らなければ `true`
 * @throws std::bad_alloc 展開の事実を確保出来ない場合
 * @throws std::length_error 展開の事実の要素数上限を超える場合
 */
bool ParsedTree::IsNamelessMacro(const std::string_view Name, const uint32_t Use) const {
	// 展開に宣言の名前が残らない事の返戻
	return GetMacroFacts(Name, Use).IsNameless;
}

/**
 * 呼び出さない名前の展開の括弧の外に現れる演算子の優先順位の取得関数（整形仕様 6.4.4）
 * 展開の事実と値の取得費用 Q に対し O(Q)
 * @param Name 対象名
 * @param Use 使用位置
 * @return 最も弱い優先順位（演算子が現れなければ原子の優先順位，結合が定まらなければ番兵）
 * @throws std::bad_alloc 定義・辺又は結果を所有するメモリーを確保出来ない場合
 * @throws std::length_error ノード・辺又は結果の要素数が上限を超える場合
 * @throws std::out_of_range 照会するテキスト又はノードが範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
int8_t ParsedTree::GetMacroPrec(const std::string_view Name, const uint32_t Use) const {
	// 後のインクルードが定義し直し得る名前の返戻
	if(HasMacroProp(Name, Use, MacroProp::Unsettled)) return UnsettledPrec;
	const MacroArgUses *const Uses = GetMacroArgUses(Name, Use, std::numeric_limits<uint32_t>::max());
	// 使用位置の定義で確定した優先順位の返戻
	return Uses ? Uses->Prec : AtomPrec;
}

/**
 * 対象内の括弧へ現れるマクロの演算子と，宣言子又は文へ展開するマクロの使用位置を収集する関数
 * 採用した文法の引用領域とコメントの内部は名前として読まず，方言で引用の読みが変わる為に保護した別の読みのトークンはマスク前へ戻す
 * 括弧毎に，中の他の括弧の外に在る名前と呼出の展開が現す演算子の，最も弱い優先順位を求める（整形仕様 6.4.4）
 * テキスト長 N，消費する復元数 R，名前毎の展開の事実と値の取得費用と，未読の呼出の解析費用の和 Q に対し期待値 O(N + R + Q)，定義表が空なら O(1)
 * @param Node 対象ノード
 * @param ParenPrecs 丸括弧の開きの位置と優先順位の追記先（位置順）
 * @param DeclaratorUses 宣言子又は文へ展開するマクロの使用位置の追記先
 * @param RestorationIdx 原文順の対象範囲と共に前進する復元のカーソル
 * @throws FormatLimitExceeded 復元する範囲が読取範囲を越えるか重なる場合
 * @throws std::bad_alloc トークン列・マクロの照会又は使用位置の追記先を確保出来ない場合
 * @throws std::length_error 作業列又は使用位置の追記先が要素数上限を超える場合
 */
void ParsedTree::CollectMacroUses(
	const TSNode Node,
	std::vector<std::pair<uint32_t, int8_t>> &ParenPrecs,
	std::vector<uint32_t> &DeclaratorUses,
	size_t &RestorationIdx
) const {
	// 置換本体の無い定義表の場合の終了
	if(!NameData || NameData->MacroDefs.empty()) return;
	std::string_view Text = GetView(Node);
	const uint32_t Start = GetStart(Node), End = GetEnd(Node);
	std::string Restored;
	std::vector<std::pair<size_t, const LexemeRestoration *>> Ranges;
	uint32_t Copied = Start;
	// 解析用の属性と方言で引用の読みが変わるリテラルの保護を，元の名前を読む１つの本文へ戻す
	while(RestorationIdx < LexemeRestorations.size() && LexemeRestorations[RestorationIdx].End <= Start) ++RestorationIdx;
	while(RestorationIdx < LexemeRestorations.size() && LexemeRestorations[RestorationIdx].Start < End) {
		const LexemeRestoration &Original = LexemeRestorations[RestorationIdx++];
		if(!Original.HasMacroBinding) continue;
		if(Original.Start < Copied || Original.End > End) {
			throw FormatLimitExceeded("a macro restoration crosses its reading range", FailureReason::FormatterDefect);
		}
		Restored.append(Text.substr(Copied - Start, Original.Start - Copied));
		Ranges.emplace_back(Restored.size(), &Original);
		Restored.append(Original.Original);
		Copied = Original.End;
	}
	if(!Ranges.empty()) {
		Restored.append(Text.substr(Copied - Start));
		Text = Restored;
	}
	std::vector<size_t> Opens; // 開いて居る括弧の，優先順位の追記先の番号（角括弧と波括弧は番兵）
	// 最も内の括弧へ優先順位を反映する関数
	const auto AddPrec = [&ParenPrecs, &Opens](const int8_t Prec) -> void {
		// 丸括弧の中の値の反映
		if(!Opens.empty() && Opens.back() != std::string::npos) {
			ParenPrecs[Opens.back()].second = std::min(ParenPrecs[Opens.back()].second, Prec);
		}
		// 終了
		return;
	};
	size_t RangeIdx = 0, ReadBase = 0;
	uint32_t ParsedBase = Start, NameEnd = 0; // 読み戻した範囲の後の構文木の位置と，直前の名前の終わり（直前のトークンが名前でなければ０）
	for(const MacroToken &Token : TokenizeMacroBody(Text)) {
		const uint32_t CalledEnd = std::exchange(NameEnd, 0);
		if(Token.Text == "[" || Token.Text == "{") Opens.push_back(std::string::npos);
		else if(!Opens.empty() && (Token.Text == ")" || Token.Text == "]" || Token.Text == "}")) Opens.pop_back();
		if(!Token.IsIdentifier && Token.Text != "(") continue;
		const size_t Offset = static_cast<size_t>(Token.Text.data() - Text.data());
		// 読み戻した名前の位置を，長さの変わった属性を跨いでも構文木の座標へ戻す
		while(RangeIdx < Ranges.size() && Ranges[RangeIdx].first + Ranges[RangeIdx].second->Original.size() <= Offset) {
			ReadBase = Ranges[RangeIdx].first + Ranges[RangeIdx].second->Original.size();
			ParsedBase = Ranges[RangeIdx++].second->End;
		}
		uint32_t Use = ParsedBase + static_cast<uint32_t>(Offset - ReadBase);
		if(RangeIdx < Ranges.size() && Ranges[RangeIdx].first <= Offset) {
			const LexemeRestoration &Original = *Ranges[RangeIdx].second;
			Use = Original.Start;
			if(!Original.IsMacroAttribute) Use += static_cast<uint32_t>(Offset - Ranges[RangeIdx].first);
		}
		if(!Token.IsIdentifier) {
			// 実引数の演算子は，呼出を読んで，展開の結果の括弧の外に現れる物だけを数える
			if(CalledEnd) GetMacroCall(Use, CalledEnd, TSNode{});
			const std::unordered_map<uint32_t, int8_t>::const_iterator Found = NameData->CallPrecs.find(Use);
			if(Found != NameData->CallPrecs.end()) AddPrec(Found->second);
			Opens.push_back(ParenPrecs.size());
			ParenPrecs.emplace_back(Use, AtomPrec);
			continue;
		}
		// 読み戻した名前と其の呼出の実引数は，解析用の本文に無い
		const bool IsRestored = RangeIdx < Ranges.size() && Ranges[RangeIdx].first <= Offset;
		if(!IsRestored) NameEnd = Use + static_cast<uint32_t>(Token.Text.size());
		AddPrec(IsRestored && GetMacroFacts(Token.Text, Use).IsFunctionLike ? UnsettledPrec : GetMacroPrec(Token.Text, Use));
		if(HasMacroProp(Token.Text, Use, MacroProp::Declarator) || HasMacroProp(Token.Text, Use, MacroProp::Stmt)) {
			DeclaratorUses.push_back(Use);
		}
	}
	// 終了
	return;
}

/**
 * Ruby の符号を密着させても読みが変わらない被演算子かの判定関数
 * 被演算子と其の子のテキストの総長 L に対し O(L)
 * @param Operand 符号の被演算子
 * @return 密着させても読みが変わらなければ `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
bool ParsedTree::CanAttachRubySign(TSNode Operand) const {
	// 冪は底で判定し，数値を受手とする後置の式は，包む括弧を整形で外す為，中身で判定する
	const TSNode Base =
	Is(Operand, Core::Role::Binary) && Is(GetFieldChild(Operand, Core::ChildRole::OperatorField), Core::Role::ExponentToken) ?
	ts_node_named_child(Operand, 0) :
	Operand;
	TSNode Inner = Base;
	while(true) {
		if(Is(Inner, Core::Role::PostfixReceiverChain)) {
			const TSNode Receiver = ts_node_child(Inner, 0);
			Operand = Inner;
			// 整形で保つ，添字の対象の括弧の脱出
			if(Is(Inner, Core::Role::ElementRef) && Is(Receiver, Core::Role::GroupingParen)) break;
			Inner = Receiver;
			continue;
		}
		// 括弧でない受手の脱出
		if(!Is(Inner, Core::Role::GroupingParen)) break;
		// コメントを除く中身
		TSNode Content{};
		uint32_t Count = 0;
		for(const ParsedChild &Child : GetChildrenOf(Inner)) {
			if(!Child.IsNamed || Is(Child.Node, Core::Role::Comment)) continue;
			Content = Child.Node;
			++Count;
		}
		// 中身が１つでない括弧の脱出
		if(Count != 1) break;
		Inner = Content;
	}
	// 数字で始まる被演算子の検査
	if(
		ts_node_is_null(Operand) || GetStart(Operand) >= size() || !std::isdigit(static_cast<unsigned char>(at(GetStart(Operand))))
	// 空のノードと数字で始まらない被演算子の返戻（空のノードは位置も親も求めれない）
	) return true;
	// 空ノードの親は引けない為，先に確かめてから外側を辿る
	// 後置の受手と読まれた離れた符号の返戻
	if(
		const TSNode Unary = GetParentOf(Operand), Outer = ts_node_is_null(Unary) ? TSNode{} : GetParentOf(Unary);
		!ts_node_is_null(Unary) && Is(Unary, Core::Role::UnaryVal) && GetStart(Unary) + 1 < GetStart(Operand) &&
		Is(Outer, Core::Role::PostfixReceiverChain) && ts_node_eq(ts_node_named_child(Outer, 0), Unary)
	) return false;
	// 数値だけか，数値を底とする冪かの返戻
	return Is(Base, Core::Role::NumLiteral) || Is(Base, Core::Role::NumericUnitSuffix);
}

/**
 * 行端の扱いが TypeScript と Babel で分かれる JSX 本文かの判定関数
 * 本文長 N に対し O(N)
 * @param Text 処理系が１つの本文と読むテキスト（前後の子の間）
 * @return 行端を動かすと何方かの表示が変わるなら `true`
 */
bool ParsedTree::HasDisputedJsxLineEdges(const std::string_view Text) const {
	// 最後に通過した空白の文字参照の終わり
	size_t LastBlankRefEnd = std::string_view::npos;
	// JSX 本文の各トークンの走査
	for(size_t Pos = 0; Pos < Text.size();) {
		if(Text[Pos] == '&') {
			const size_t Len = BlankRef(Text, Pos).first;
			LastBlankRefEnd = Len ? Pos + Len : std::string_view::npos;
		}
		// 次のコードポイント位置
		size_t Next = Pos;
		// 現在のコードポイント
		char32_t Point = 0;
		if(!TextEdit::IsUtf8Decoded(Text, Next, Point)) Next = Pos + 1;
		// Babel が改行と読まない行の区切の返戻
		if(Point == 0X2028 || Point == 0X2029) return true; // Unicode の行区切と段落区切
		if(Point == '\n' || Point == '\r') {
			const ReadingRules &Reading = GetReading();
			// 改行の前の半角空白・タブを除いた行末の字
			size_t Left = Pos;
			while(Left && (Text[Left - 1] == ' ' || Text[Left - 1] == '\t')) --Left;
			if(Left) {
				// 行末コードポイントの先頭候補
				size_t Lead = Left - 1;
				while(Lead && (static_cast<unsigned char>(Text[Lead]) & 0XC0) == 0X80) --Lead; // UTF-8 の継続バイトの上位２ビット
				size_t After = Lead;
				// 改行直前のコードポイント
				char32_t Before = 0;
				TextEdit::IsUtf8Decoded(Text, After, Before);
				// 行末に在る半角空白・タブ以外の空白又は空白の文字参照の返戻
				if(Reading.IsJsxSpace(Before) || Before == ';' && LastBlankRefEnd == Left) return true;
			}
			// 改行の後の半角空白・タブを除いた行頭の字
			size_t Right = Next;
			while(Right < Text.size() && (Text[Right] == ' ' || Text[Right] == '\t')) ++Right;
			// 行頭コードポイントの次位置
			size_t After = Right;
			// 改行直後のコードポイント
			if(char32_t Head = 0; TextEdit::IsUtf8Decoded(Text, After, Head) && Reading.IsJsxSpace(Head) || BlankRef(Text, Right).first) {
				// 行頭に在る半角空白・タブ以外の空白又は空白の文字参照の返戻
				return true;
			}
		}
		// 次のコードポイントへの前進
		Pos = Next;
	}
	// 両者の読みが同じ本文の返戻
	return false;
}

/**
 * ソース移動代入関数
 * 新旧の本文長 B，控えの要素数 N，編集数 E と旧木の１回の編集の費用 Q に対し O(B + N + log E + Q)
 * @param NewSrc 新しいソース文字列（ムーブ済）
 * @param Batch 旧本文へ適用した重ならない編集の組（位置順）
 */
void ParsedTree::Assign(std::string &&NewSrc, const std::span<const AppliedEdit> Batch) {
	// 移動本文の共通代入処理
	AssignSrc(std::move(NewSrc), Batch);
	// 解析用の挿入・置換位置と修復の編集・退避したコメントは，本文を全面差し替えた後のトークンの由来を表さない
	InsertedBreaks.clear();
	SyntheticGroups.clear();
	ProtectedOperatorChains.clear();
	UnwrappedOffsets.clear();
	LexemeRestorations.clear();
	DirectiveLines.clear();
	EditBatches.clear();
	PreparationEdits.clear();
	for(std::vector<OffsetPiece> &Pieces : PreparationPieces) Pieces.clear();
	EscapedComments.clear();
	OwnedRegions.clear();
	// 終了
	return;
}

/**
 * 準備と修復を戻した入力位置の取得関数
 * 初回の準備の対応の合成費用 C に対し O(C)，以後は準備の編集数 P，修復の組数 B，組毎の編集数 E に対し O(log(P + 1) + B log(E + 1))
 * @param Offset 準備・修復後の位置
 * @param IsEnd 直前の字の終わりの位置として戻すか（其の位置で始まる編集を含めない）
 * @return 正規化した入力の位置
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
uint32_t ParsedTree::OffsetInInput(const uint32_t Offset, const bool IsEnd) const {
	// 修復と準備を順に戻した入力位置の返戻
	return OffsetBeforePreparation(OffsetBeforeEdits(Offset, IsEnd), IsEnd);
}

/**
 * 修復が補った，入力に無い空白の位置かの判定関数
 * 入力位置の照会費用 Q に対し O(Q)
 * @param Pos 準備・修復後の位置
 * @return 入力に無い空白の位置なら `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
bool ParsedTree::IsRepairedSpace(const uint32_t Pos) const {
	// 空白で，前後の位置が入力の同じ位置へ戻る事の返戻
	return Pos < size() && (*this)[Pos] == ' ' && OffsetInInput(Pos) == OffsetInInput(Pos + 1, true);
}

/**
 * ========== 構文木管理 ==========
 */
/**
 * デストラクター（スレッド終了時の貯留カーソル解放）
 * 貯留カーソル数 K と其の領域の解放に対し O(K)
 */
CursorPool::~CursorPool() {
	// 貯留カーソルの解放
	Clear();
	// 終了
	return;
}

/**
 * 貯留カーソルの全ての解放関数
 * 貯留数 K に対し O(K)
 */
void CursorPool::Clear() {
	// 貯留カーソルの解放
	for(TSTreeCursor &Cursor : Free) ts_tree_cursor_delete(&Cursor);
	Free.clear();
	// 終了
	return;
}

/**
 * 区間の終わりで作業領域の全ての領域を解放するかの判定関数
 * O(1)
 * @return 此のスレッドの最外の区間なら `true`
 */
bool ParserWorkspace::IsOuter() const {
	// 最外の区間かの返戻
	return Memory.IsOuter();
}

/**
 * 区間の開始関数
 * 此のスレッドのパーサーの確保を作業領域へ向ける
 * O(1)
 */
ParserWorkspace::ParserWorkspace() {
	// 終了
	return;
}

/**
 * 区間の終了関数
 * 最外の区間は，作業領域から確保したカーソルの走査列が領域と共に失われる為，貯留を先に解放する
 * 貯留数 K に対し O(K)
 */
ParserWorkspace::~ParserWorkspace() {
	// 最外の区間の貯留カーソルの解放
	if(Memory.IsOuter()) CursorPool::GetCurrent().Clear();
	// 終了
	return;
}

/**
 * 実行停止後の逐語データの開始位置の取得関数
 * 原文長 B と試行解析・照会の総費用 Q に対し O(B + Q)
 * @return データの開始位置（無ければ `std::string::npos`）
 */
size_t ParsedTree::GetHaltedDataStart() const {
	// 保護する末尾の開始位置の返戻
	return HaltedData;
}

/**
 * 解析済の本文へ逐語データを付ける関数
 * 解析対象の本文を変えずに後置データだけを加える為，構文木の世代を保つ
 * 既存の本文長 B と追加のデータ長 D に対し O(B + D)
 * @param Data 実行停止後の逐語データ
 */
void ParsedTree::AttachTrailingData(const std::string_view Data) {
	// 逐語データの開始位置の記録
	// 解析済の本文へ逐語データを付ける
	HaltedData = size();
	std::string::append(Data);
	// 終了
	return;
}

/**
 * 解析済の本文の位置から後を逐語データとして解析から除く関数
 * 本文と編集の履歴を変えずに，位置より前だけを解析し直す
 * 位置迄の本文長 B と解析費用 P に対し O(B + P)
 * @param Start 逐語データの開始位置（逐語データを持たない本文の中）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
void ParsedTree::HaltAt(const size_t Start) {
	// 逐語データの開始位置の記録
	HaltedData = Start;
	// 位置より前の本文の解析
	ReplaceTree(Syntax.Parser->Parse(std::string_view(data(), HaltedData), Syntax.IsParseExpired));
	// 終了
	return;
}

/**
 * Sass のモジュールの節に属する許容エラーかの判定関数
 * 木の世代毎に初回 O(N + B)，以後平均 O(1)（ノード数 N，節の語の照合バイト数 B）
 * @param Node 対象のエラーノード
 * @return 最上位のモジュールの節又は其の節のエラーの内側なら `true`
 * @throws std::bad_alloc 直接親と許容エラーの表を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 */
bool ParsedTree::IsToleratedModuleError(const TSNode Node) const {
	// Sass のモジュールの節に属する許容エラーかの判定
	RecordNodeRelations();
	// 同じ木で１度確認したモジュールの節への所属の返戻
	return Syntax.Relations->ModuleErrors.contains(Node.id);
}

/**
 * 逐語の URL 値に属する偽の欠落と補間の誤読の判定関数
 * ノード数 N と照合するテキストの総長 B に対し初回平均 O(N + B)，以後平均 O(1)
 * @param Node 判定するノード
 * @return 引用符の無い URL 値の本文に属する偽の欠落又は補間の誤読なら `true`
 * @throws std::bad_alloc 木の世代毎の直接親と許容エラーの表を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
bool ParsedTree::IsToleratedCssUrlVal(const TSNode Node) const {
	// 逐語の URL 値の候補と異なるノードの返戻
	if(
		!(Is(Node, Core::Role::NestingSelector) && ts_node_is_missing(Node)) &&
		!(!GetReading().RejectedSyntax.empty() && Is(Node, Core::Role::Error) && !ts_node_is_error(Node))
	) return false;
	RecordNodeRelations();
	// 同じ木で１度確認した逐語の URL 値への所属の返戻
	return Syntax.Relations->UrlValErrors.contains(Node.id);
}

/**
 * 見出の部品を指すフィールドの子かの判定関数
 * 本体を指すフィールド (`body` / `consequence` / `alternative` / `clauses` / `else`) は含めない
 * 同じ問いを２箇所で書くと一覧が乖離する為，フィールドの名前の一覧を此処だけで定める
 * 見出の役割数 F（固定）と各役割の子取得の費用 T に対し O(F + T)
 * @param Node 親のノード
 * @param Child 判定する子
 * @return 見出の部品なら `true`
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 */
bool ParsedTree::IsHeaderField(const TSNode Node, const TSNode Child) const {
	// 見出の部品を指すフィールドの名前
	static constexpr Core::ChildRole HeaderFields[] = {
		Core::ChildRole::Cond,
		Core::ChildRole::Exceptions,
		Core::ChildRole::Guard,
		Core::ChildRole::Name,
		Core::ChildRole::ObjectField,
		Core::ChildRole::ParamsField,
		Core::ChildRole::Pattern,
		Core::ChildRole::Superclass,
		Core::ChildRole::Val,
		Core::ChildRole::Var
	};
	// フィールドの名前毎の子の照合
	for(const Core::ChildRole Field : HeaderFields) {
		// 見出の部品である事の返戻
		if(const TSNode Part = GetFieldChild(Node, Field); !ts_node_is_null(Part) && ts_node_eq(Part, Child)) return true;
	}
	// 見出の部品でない事の返戻
	return false;
}

/**
 * 解析の打切の判定関数
 * O(1)
 * @return 解析が時間の上限で打ち切られて居れば `true`
 */
bool ParsedTree::HasExpiredParse() const {
	// 打切の有無の返戻
	return Syntax.IsParseExpired;
}

/**
 * 同一親内の直前の名前付非コメント子取得関数（親を遡らない）
 * ノード数 N と前の名前付兄弟数 C に対し初回 O(N + C)，以後 O(C)
 * @param Node 基準ノード
 * @return 直前の名前付非コメント子（見付からなければ空ノード）
 * @throws std::bad_alloc 直接親の表を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
TSNode ParsedTree::GetSiblingBeforeImmediate(const TSNode Node) const {
	// 現在のノードの親の取得
	const TSNode Parent = GetParentOf(Node);
	// 親の無いノードの直前の兄弟の返戻
	if(ts_node_is_null(Parent)) return {};
	TSNode Prev{};
	ForEachChild(
		Parent,
		[&](const TSNode Child) -> bool {
			// 対象自身に達した時の走査打切の返戻
			if(ts_node_eq(Child, Node)) return false;
			if(ts_node_is_named(Child) && !Is(Child, Core::Role::Comment)) Prev = Child;
			// 次の兄弟へ進む事の返戻
			return true;
		}
	);
	// 直前の名前付非コメント子又は空のノードの返戻
	return Prev;
}

/**
 * ========== トークン・文脈判定 ==========
 */
/**
 * 文へ展開するマクロの呼出の文かの判定関数
 * 置換本体が複数の文や開いた `if` に為るマクロ (`#define SWAP(a, b) t = a; a = b; b = t`) の呼出は，単文の本体に置くと先頭の文だけが本体に為る
 * テキスト長 L と名前の検索費用 Q に対し O(L + Q)
 * @param Stmt 判定する文
 * @return 使用位置で文へ展開するマクロの呼出だけの式文なら `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列又は作業表の要素数上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 */
bool ParsedTree::IsStmtMacroCall(const TSNode Stmt) const {
	// 式文でない場合の返戻
	if(!Is(Stmt, Core::Role::ExprStmt)) return false;
	// 式文の先頭式
	TSNode Name = ts_node_named_child(Stmt, 0);
	if(!ts_node_is_null(Name) && Is(Name, Core::Role::CallExpr)) Name = GetFieldChild(Name, Core::ChildRole::FunctionField);
	// マクロの名前かの返戻
	return !ts_node_is_null(Name) && Is(Name, Core::Role::Identifier) &&
	HasMacroProp(GetView(Name), GetStart(Name), MacroProp::Stmt);
}

/**
 * 終端の無いマクロの呼出又は本体を従えるマクロの呼出の項目かの判定関数
 * 文の並びで先頭の名前を型と読んでも，宣言子を生成し得ない関数形式マクロの呼出なら本体を従える項目である（整形仕様 5.7.2）
 * 終端の無い呼出は，解析用に補った終端で終わる文・宣言であり，実引数を仮引数と読めない本体を従える呼出は，解析用に補った語で始まる文である
 * 条件付前処理の枝は項目を並べる構文である為，枝の直下の呼出へ補った終端で終わっても項目でない
 * 条件付前処理の枝の深さ D，復元データ数 R，未確定の見出数 H と展開の事実の取得費用 Q に対し O(D + log(R + H + 1) + Q)
 * @param Node 判定するノード
 * @return 補った語で始まるか補った終端で終わる項目か，文の並びに在るマクロの呼出か型の見出とも読める定義なら `true`
 * @throws std::bad_alloc 直接親の表又は展開の事実を確保出来ない場合
 * @throws std::length_error 直接親の表又は展開の事実の要素数上限を超える場合
 */
bool ParsedTree::IsMacroItem(const TSNode Node) const {
	// マクロの無い言語の返戻
	if(!GetReading().HasPreprocMacros) return false;
	const uint32_t Count = LexemeRestorations.empty() || Is(Node, Core::Role::PreprocBranch) ? 0 : ts_node_child_count(Node);
	if(Count) for(const uint32_t Idx : {0U, Count - 1}) {
		const TSNode Edge = ts_node_child(Node, Idx);
		const LexemeRestoration *const Added = GetRestorationAt(GetStart(Edge), GetEnd(Edge));
		// マクロの項目へ補った語又は終端を直接の子に持つ事の返戻
		if(Added && Added->Original.empty() && Added->HasMacroBinding) return true;
	}
	// 関数の定義以外の構文の返戻
	if(!Is(Node, Core::Role::FunctionDef)) return false;
	const bool HasType = !ts_node_is_null(GetFieldChild(Node, Core::ChildRole::Type));
	// 定義の成立条件を調べた木で，型の見出とも読める使用の返戻
	if(!HasType && Syntax.Relations && std::ranges::binary_search(Syntax.Relations->MacroHeaders, GetStart(Node))) return true;
	TSNode Parent = GetParentOf(Node);
	while(Is(Parent, Core::Role::PreprocBranch)) Parent = GetParentOf(Parent);
	// 文の並びの外の定義の返戻
	if(!Is(Parent, Core::Role::CompoundBody)) return false;
	// 文の並びに在る，型の無い見出の返戻
	if(!HasType) return true;
	const TSNode Declarator = GetFieldChild(Node, Core::ChildRole::Declarator);
	// 関数の宣言子を持たない定義の返戻
	if(!Is(Declarator, Core::Role::FunctionDeclarator)) return false;
	const TSNode Name = GetFieldChild(Declarator, Core::ChildRole::Declarator);
	// 名前でない宣言子を持つ定義の返戻
	if(!Is(Name, Core::Role::Identifier)) return false;
	const MacroFacts Facts = GetMacroFacts(GetView(Name), GetStart(Name));
	// 入れ子の関数の宣言子に為り得ない関数形式マクロの呼出である事の返戻
	return Facts.State == MacroState::Defined && Facts.IsFunctionLike &&
	!(Facts.Props & static_cast<uint8_t>(MacroProp::Declarator));
}

/**
 * 使用位置の真偽値名の束縛の判定関数
 * C 系は前処理状態，Go は宣言の有効範囲を使い，其の他は予約されたリテラルを使う
 * 名前毎の記録数 N とマクロの置換テキスト長 L に対し O(log(N + 1) + L)
 * @param Name 真偽値の名前
 * @param Use 使用位置
 * @return 同じ真偽値を表す名前を使える場合は `true`
 * @throws std::bad_alloc マクロの定義のコピー用のメモリーを確保出来ない場合
 * @throws std::length_error マクロの定義のテキスト長が上限を超える場合
 */
bool ParsedTree::HasBoolNameAt(const std::string_view Name, const uint32_t Use) const {
	// 遮蔽の対象でない綴りの返戻
	if(!GetProfile().IsSpelling(Name, Core::Word::True) && !GetProfile().IsSpelling(Name, Core::Word::False)) return true;
	const BoolNameSource Source = GetBoolNameSource();
	if(Source == BoolNameSource::Macro) {
		const MacroDef Def = GetMacroDef(Name, Use);
		if(Def.State == MacroState::Defined) {
			// 組込の真偽値と同じ値へ展開する定義の返戻
			return !Def.IsFunctionLike && GetProfile().ReadUnitInt(Def.Alias) == GetProfile().IsSpelling(Name, Core::Word::True);
		}
		// マクロ置換の無い予約語を使える事の返戻
		return Def.State == MacroState::Undefined || Def.State == MacroState::Cancelled;
	}
	if(Source == BoolNameSource::Shadow) {
		const std::vector<std::pair<uint32_t, uint32_t>> &Ranges = BoolShadows[GetProfile().IsSpelling(Name, Core::Word::True)];
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Found =
		std::upper_bound(Ranges.begin(), Ranges.end(), std::pair<uint32_t, uint32_t>(Use, std::numeric_limits<uint32_t>::max()));
		// 使用位置を含む遮蔽範囲が無い事の返戻
		return Found == Ranges.begin() || Use >= std::prev(Found)->second;
	}
	// 遮蔽出来ないリテラルを使える事の返戻
	return true;
}

/**
 * 真偽値名の束縛が変わり得る次の位置の取得関数
 * 前処理の世代・両方の名前の定義，又は遮蔽の開始・終了で区間を切る
 * 各記録列の長さの最大値 D に対し O(log(D + 1))，追加領域 O(1)
 * @param Use 今回判定した使用位置
 * @return 同じ束縛を使える半開区間の終端，後続の変更が無ければ最大値
 */
uint32_t ParsedTree::GetBoolNameLimit(const uint32_t Use) const {
	// 真偽値名の有効範囲の照会
	uint32_t Limit = std::numeric_limits<uint32_t>::max();
	if(const BoolNameSource Source = GetBoolNameSource(); Source == BoolNameSource::Macro) {
		// 収集前の表を別の照会で作り得る場合の，同じ位置だけで共有する期限の返戻
		if(!Syntax.HasMacroStates) return Use + (Use != std::numeric_limits<uint32_t>::max());
		if(NameData) {
			if(
				const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Epoch = std::upper_bound(
					NameData->MacroEpochs.begin(),
					NameData->MacroEpochs.end(),
					Use,
					[](const uint32_t Pos, const std::pair<uint32_t, uint32_t> &Item) -> bool {
						// 使用位置より後に始まる世代かの返戻
						return Pos < Item.first;
					}
				); Epoch != NameData->MacroEpochs.end()
			) Limit = Epoch->first;
			for(const std::string_view Name : {GetRules().GetSpelling(Core::Word::False), GetRules().GetSpelling(Core::Word::True)}) {
				const std::pmr::unordered_map<std::string_view, std::vector<MacroDef>>::const_iterator Found = NameData->MacroDefs.find(Name);
				if(Found == NameData->MacroDefs.end()) continue;
				if(
					const std::vector<MacroDef>::const_iterator Next = std::upper_bound(
						Found->second.begin(),
						Found->second.end(),
						Use,
						[](const uint32_t Pos, const MacroDef &Item) -> bool {
							// 使用位置より後に始まる定義かの返戻
							return Pos < Item.Start;
						}
					); Next != Found->second.end()
				) Limit = std::min(Limit, Next->Start);
			}
		}
	} else if(Source == BoolNameSource::Shadow) for(const std::vector<std::pair<uint32_t, uint32_t>> &Ranges : BoolShadows) {
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Next =
		std::upper_bound(Ranges.begin(), Ranges.end(), std::pair<uint32_t, uint32_t>(Use, std::numeric_limits<uint32_t>::max()));
		if(Next != Ranges.end()) Limit = std::min(Limit, Next->first);
		if(Next != Ranges.begin() && Use < std::prev(Next)->second) Limit = std::min(Limit, std::prev(Next)->second);
	}
	// 次の変化位置の返戻
	return Limit;
}

/**
 * 見出の本体の始まりと紛れる式の判定関数
 * 制御見出で本体の波括弧と誤読される式の包含判定関数
 * 実引数・配列・添字・文字列等の区切の中と，関数・クロージャーの本体の中の物は紛れない（要素１つの括弧は外れ得る為に透過して見る）
 * 部分木のノード数 N に対し O(N)
 * @param Node 対象ノード
 * @return 紛れる式を持つなら `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 */
bool ParsedTree::HasBodyLikeExpr(const TSNode Node) const {
	// 入力の読取規則
	const ReadingRules &Reading = GetReading();
	// 本体の始まりと紛れる式の判定
	const auto IsBodyLike = [this, &Reading](const TSNode Target) -> bool {
		// 本体の始まりと紛れる式かの返戻
		return Reading.HasCompositeHeaderExpr && Is(Target, Core::Role::CompositeLiteral) &&
		Is(GetFieldChild(Target, Core::ChildRole::Type), Core::Role::CompositeTypeName) ||
		Reading.HasStructHeaderExpr && Is(Target, Core::Role::StructExpr) ||
		Reading.HasLambdaHeaderExpr && Is(Target, Core::Role::LambdaLiteral);
	};
	// 紛れる式其の物の返戻
	if(IsBodyLike(Node)) return true;
	// 子孫の探索状態の準備
	bool IsFound = false;
	WalkChildrenCursor(
		Node,
		[&](const TSNode Child) -> bool {
			// 見付けた後に降りない事の返戻
			if(IsFound) return false;
			// 紛れる式の検出と探索打切
			if(IsBodyLike(Child)) {
				IsFound = true;
				// 見付けた為に降りない事の返戻
				return false;
			}
			// 区切トークンを持つ子の降下可否判定
			const TSNode First = ts_node_child(Child, 0);
			// 区切の括弧・引用符のトークンで始まるノード（要素１つの括弧を除く）の中へは降りない事の返戻
			return ts_node_is_null(First) || ts_node_is_named(First) || !IsTokenSpelling(First, Core::Role::BodyDelimiterLead) ||
			Is(Child, Core::Role::ValParens) ||
			Reading.HasLambdaHeaderExpr && Is(Child, Core::Role::TupleExpr) && ts_node_named_child_count(Child) == 1;
		}
	);
	// 紛れる式を持つかの返戻
	return IsFound;
}

/**
 * Ruby の実引数の先頭の曖昧さの判定関数
 * 空白を挟んだ単項の `-`・単項の `+`・範囲演算子で始まる値は，前の語との二項式・範囲と読み得る（括弧の中の，出力に残らない空文とコメントを除く先頭も見る）
 * 実引数の先頭へ辿る部分木の深さと括弧の子の数の和 D，符号の密着判定の費用 Q に対し O(D + Q)
 * @param Lead 実引数の値
 * @return 先頭が曖昧なら `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
bool ParsedTree::HasAmbiguousRubyLead(TSNode Lead) const {
	// 実引数先頭の葉迄降下してテキストを取得
	while(!ts_node_is_null(Lead) && ts_node_child_count(Lead)) {
		// 空白を挟んで残る符号の返戻
		if(
			Is(Lead, Core::Role::UnaryVal) && GetView(ts_node_child(Lead, 0)) == GetRules().Operators.Minus &&
			!CanAttachRubySign(GetFieldChild(Lead, Core::ChildRole::Operand))
		) return true;
		// 括弧を透過して最左子へ移動
		const TSNode Outer = Lead;
		uint32_t Idx = 0;
		if(!Is(Outer, Core::Role::GroupingParen)) Lead = ts_node_child(Outer, 0);
		else {
			do Lead = ts_node_named_child(Outer, Idx++);
			while(Is(Lead, Core::Role::EmptyStmt) || Is(Lead, Core::Role::Comment));
		}
	}
	// 単項加算又は範囲演算子かの返戻
	return !ts_node_is_null(Lead) && (GetView(Lead).starts_with(GetRules().Operators.Plus) || Is(Lead, Core::Role::RangeOperator));
}

/**
 * 語の字で終わる，名前でないトークンの取得関数（木の世代毎に集めたトークン末尾の表で引く）
 * 葉数 F，初回の親子表の準備費用 R に対し O(log(F + 1) + R)
 * @param End トークンの終わり
 * @return トークンの記録（語の字で終わらない位置と，名前・リテラルの終わりは `nullptr`）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
const ParsedChild *ParsedTree::FindWordBefore(const uint32_t End) const {
	// 語の字で終わらない位置の返戻
	if(!End || !IsIdentifierChar(static_cast<unsigned char>(at(End - 1)))) return nullptr;
	RecordNodeRelations();
	const NodeRelations &Relations = *Syntax.Relations;
	const std::vector<uint32_t>::const_iterator Found = std::lower_bound(
		Relations.LeafEnds.begin(),
		Relations.LeafEnds.end(),
		End,
		[&Relations](const uint32_t Slot, const uint32_t Wanted) -> bool {
			// 求める終端より前の葉かの返戻
			return Relations.Children[Slot].End < Wanted;
		}
	);
	// 後ろに葉の終わりの無い位置の返戻
	if(Found == Relations.LeafEnds.end()) return nullptr;
	const ParsedChild &Leaf = Relations.Children[*Found];
	// 名前でないトークンの終わりなら其の記録の返戻
	return Leaf.End == End && !Leaf.IsNamed ? &Leaf : nullptr;
}

/**
 * トークンの間の改行で読みが変わるかの判定関数（改行を含むブロックコメントも改行と読む言語で，其のコメントを置き又は外す所の検査）
 * Go は名前・リテラル・閉括弧・後置の増減・`return` 等の後の改行に自動の `;` を補い，Swift も其処の改行で文を終える
 * Kotlin は改行の有無をコメントを読み飛ばして判定する為，コメントの中の改行で読みが変わらない
 * JS / TS は続くトークンを読める限り改行で文を終えず，制限された語（`return` / `yield` 等）の後と `=>`・後置の増減の前だけで読みが変わる
 * 境界間のテキスト長 L，葉数 F，初回の親子表の準備費用 R に対し O(L + log(F + 1) + R)
 * @param PrevEnd 前のトークンの終わり
 * @param NextStart 後のトークンの始まり
 * @return 改行で読みが変わるなら `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
bool ParsedTree::CanChangeReadingAt(const uint32_t PrevEnd, const uint32_t NextStart) const {
	// 対象文法の記法
	const Core::SyntaxRules &Rules = GetRules();
	const ReadingRules &Reading = GetReading();
	// 改行を読まない言語と，既に改行の後の位置の返戻
	if(!Reading.HasLineSensitiveBoundary || !PrevEnd || at(PrevEnd - 1) == '\n') return false;
	const std::string_view Code = GetCodeText(), Next = Code.substr(std::min<size_t>(NextStart, Code.size()));
	// 前に改行を禁じるトークン（矢印・後置の増減）の前の返戻
	if(
		Reading.HasRestrictedLineWords && (
			Next.starts_with(Reading.RestrictedLineArrow) || Next.starts_with(Rules.Operators.Increment) ||
			Next.starts_with(Rules.Operators.Decrement)
		)
	) return true;
	// Swift は後に空白の在る二項演算子（前の改行も空白）の前の改行で式を続ける事の返戻
	if(
		const size_t Operator = Next.find_first_not_of(Reading.LeadingBinaryOperatorChars);
		Reading.HasLeadingBinaryOperators && Operator && Operator < Next.size() &&
		(Next[Operator] == ' ' || Next[Operator] == '\t' || Next[Operator] == '\n')
	) return false;
	const unsigned char Prev = at(PrevEnd - 1);
	if(Reading.ExprContinuationChars.find(Prev) != std::string_view::npos) {
		// 演算子・開括弧・区切の後は式が続き，後置の増減の後だけ式を終える事の返戻
		return PrevEnd > 1 && (Prev == '+' || Prev == '-') && at(PrevEnd - 2) == Prev;
	}
	if(const ParsedChild *const Word = FindWordBefore(PrevEnd)) {
		const Core::RoleSet &Roles = GetProfile().GetKindOf(Word->Symbol).Roles;
		// 後続を要する語（`else` / `typeof` 等）の後の返戻
		if(Roles.test(static_cast<size_t>(Core::Role::ContinuingWord))) return false;
		// JS / TS は後に改行を挟めない語の後だけ読みが変わる事の返戻
		return !Reading.HasRestrictedLineWords || Roles.test(static_cast<size_t>(Core::Role::RestrictedLineWord));
	}
	// 名前・リテラル・閉括弧の後は，其処の改行で文を終える言語 (Go, Swift) だけが読みを変える事の返戻
	return !Reading.HasRestrictedLineWords;
}

/**
 * トークンの間へ改行を加えれる位置かの判定関数（整形仕様 2.1，8.6）
 * パーサーは，後の改行で読みの変わる語（TypeScript の `type` / `private` 等）の後も，改行を越えて同じ構文と読む
 * 其の為，言語仕様が同じ行を求める語と後続を構文毎の定義で引き，其の他の位置を認める
 * 境界間のテキスト長 L，葉数 F，構文毎の語と後続の総長 W，初回の親子表の準備費用 R に対し O(L + W + log(F + 1) + R)
 * @param PrevEnd 前のトークンの終わり
 * @param NextStart 後のトークンの始まり
 * @param Parent 間の属する構文
 * @param Grandparent 其の構文の親
 * @return 改行を加えても前後の読みが変わらないなら `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
bool ParsedTree::CanAddLineBreakAt(
	const uint32_t PrevEnd,
	const uint32_t NextStart,
	const TSNode Parent,
	const TSNode Grandparent
) const {
	const ReadingRules &Reading = GetReading();
	// 改行を読まない言語と，前にトークンの無い位置の返戻
	if(!Reading.HasLineSensitiveBoundary || !PrevEnd) return true;
	// 後に改行を挟めない語の後・前に改行を挟めない記号の前と，名前の後の改行が必ず文を終える言語の其の位置の返戻
	if((Reading.HasRestrictedLineWords || !Reading.CanDeclSpanLines) && CanChangeReadingAt(PrevEnd, NextStart)) return false;
	// 演算子・開括弧・区切の後の返戻
	if(Reading.ExprContinuationChars.find(at(PrevEnd - 1)) != std::string_view::npos) return true;
	// パーサーがコメントの中の改行でも分けるメンバーの中の返戻
	if(Reading.CanCommentBreaksSplitMembers && Is(Grandparent, Core::Role::ClassMembers)) return false;
	const TSSymbol Symbol = ts_node_is_null(Parent) ? 0 : GetSymbol(Parent);
	const std::string_view Code = GetCodeText(), Next = Code.substr(std::min<size_t>(NextStart, Code.size()));
	// 外の構文が改行を越えて続ける語
	const std::vector<std::string_view> &Continuing =
	GetProfile().GetKindOf(ts_node_is_null(Grandparent) ? 0 : GetSymbol(Grandparent)).ContinuingWords;
	// 前のトークンと同じ行に在る時だけ構文を続ける後続の前（外の構文が続ける語を除く）の返戻
	if(
		std::ranges::any_of(
			GetProfile().GetKindOf(Symbol).SameLineFollowers,
			[Next, &Continuing](const std::string_view Follower) -> bool {
				// 後続の先頭と一致し，語の途中で終わらないかの返戻
				return Next.starts_with(Follower) && std::ranges::find(Continuing, Follower) == Continuing.end() && !(
					IsWordChar(static_cast<unsigned char>(Follower.back())) && Follower.size() < Next.size() &&
					IsWordChar(static_cast<unsigned char>(Next[Follower.size()]))
				);
			}
		)
	) return false;
	if(const ParsedChild *const Word = FindWordBefore(PrevEnd)) {
		const std::string_view Text = GetView(Word->Node);
		const std::vector<std::string_view> Absent;
		const std::vector<std::string_view> &Words = Symbol < Reading.SameLineWords.size() ? Reading.SameLineWords[Symbol] : Absent;
		// 同じ行の後続へだけ掛かる宣言の先頭の語・修飾語の後でないかの返戻
		return std::ranges::find(Words, Text) == Words.end() &&
		std::ranges::find(Reading.SeparatingModifiers, Text) == Reading.SeparatingModifiers.end();
	}
	// 改行が要素を区切る，文・メンバーの並びの要素の間でないかの返戻
	return !Is(Parent, Core::Role::StmtOrMemberSeq);
}

/**
 * 行端の扱いが処理系で分かれる本文を持つ JSX 要素かの判定関数
 * 処理系は前後の子（タグ・式・要素）の間のテキストを１つの本文と読む為，子の間毎に判定する
 * 此の要素は子の並べ方を変えると何方かの処理系で表示が変わる為，整形せずに原文の並びで保つ
 * 子の数 C と本文総長 N に対し O(C + N)
 * @param Container JSX の要素
 * @return 行端の扱いが分かれる本文を持つなら `true`
 */
bool ParsedTree::HasDisputedJsxText(const TSNode Container) const {
	// 要素内の本文の確認
	const std::string_view Text = *this;
	// 次に調べる本文隙間の開始
	uint32_t Gap = ts_node_start_byte(Container);
	// 処理系差の検出結果
	bool IsDisputed = false;
	ForEachNamedChild(
		Container,
		[&](const TSNode Child) -> bool {
			// 本文と文字参照はテキストで読む為，次の子へ進む事の返戻
			if(Is(Child, Core::Role::RenderedText)) return true;
			// 子直前の本文判定
			IsDisputed = HasDisputedJsxLineEdges(Text.substr(Gap, ts_node_start_byte(Child) - Gap));
			// 次の本文隙間の開始
			Gap = ts_node_end_byte(Child);
			// 分かれる本文が見付かる迄走査を続ける事の返戻
			return !IsDisputed;
		}
	);
	// 判定結果の返戻
	return IsDisputed;
}

/**
 * 退避したコメントも含む入力座標の範囲の収集関数
 * 同じ読取で消したコメントの入力範囲と，解析用の本文に残るコメントの範囲を合成する
 * 残るコメント数 C，退避数 E，位置の逆マッピング費用 Q に対し O(CQ + (C + E) log(C + E + 1))，初回の収集費用は `CollectCommentRanges` と同じ
 * @param BodyEnd 解析用の本文の終端（其の後の地の文は集めない）
 * @return 準備と修復を戻した入力座標で開始順に並ぶコメント範囲
 * @throws std::bad_alloc 範囲又は位置表のメモリーを確保出来ない場合
 * @throws std::length_error 範囲又は位置表の要素数上限を超える場合
 * @throws std::out_of_range 本文又は位置表の範囲外を参照した場合
 */
std::vector<std::pair<uint32_t, uint32_t>> ParsedTree::CollectInputCommentRanges(const uint32_t BodyEnd) const {
	// コメントの範囲の入力座標への復元
	// 解析用の本文の範囲を入力の座標へ戻す
	std::vector<std::pair<uint32_t, uint32_t>> Ranges = CollectCommentRanges(BodyEnd);
	for(auto &[Start, End] : Ranges) {
		Start = OffsetInInput(Start);
		End = OffsetInInput(End);
	}
	// 同じ入力の読取で退避した範囲は既に入力座標であり，編集を逆適用しない
	for(const EscapedComment &Comment : EscapedComments) if(Comment.Pos <= BodyEnd && Comment.InputRange) {
		Ranges.push_back(*Comment.InputRange);
	}
	std::sort(Ranges.begin(), Ranges.end());
	Ranges.erase(std::unique(Ranges.begin(), Ranges.end()), Ranges.end());
	// 入力の範囲の返戻
	return Ranges;
}

/**
 * 解析用の本文に残したコメントの収集関数
 * 退避したコメントの数 E に対し期待値 O(E + 1)
 * @return 解析用の本文に残したコメントの，其の位置毎の記録（記録の列を変える迄有効）
 * @throws std::bad_alloc 表のメモリーを確保出来ない場合
 */
std::unordered_map<uint32_t, const EscapedComment *> ParsedTree::CollectPlacedComments() const {
	// 解析用の本文に残したコメントだけの収集
	std::unordered_map<uint32_t, const EscapedComment *> Placed;
	for(const EscapedComment &Comment : EscapedComments) if(Comment.Placed) Placed.emplace(*Comment.Placed, &Comment);
	// 位置毎の記録の返戻
	return Placed;
}

/**
 * 独立したコードとして整形した埋込の出力の取得関数（整形仕様 5.6）
 * 期待値 O(1)
 * @param RawText 埋込の中身のノード
 * @return 整形した出力（整形しなかった埋込と埋込の中身でないノードは `nullptr`）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
std::shared_ptr<const Core::OwnedRegion> ParsedTree::GetOwnedRegionOf(const TSNode RawText) const {
	// 所有する埋込領域の探索
	const std::unordered_map<const void *, std::shared_ptr<const Core::OwnedRegion>>::const_iterator Found =
	OwnedRegions.find(RawText.id);
	// 整形した出力の返戻
	return Found == OwnedRegions.end() ? nullptr : Found->second;
}

/**
 * 独立したコードとして整形した埋込の出力の控関数（整形仕様 5.6，親の原文へ書き戻さず投影が所有領域とする）
 * 領域の移動構築の費用 Q に対し期待値 O(1 + Q)
 * @param RawText 埋込の中身のノード
 * @param Region 整形した出力と其の逐語の中から始まる行
 */
void ParsedTree::SetOwnedRegion(const TSNode RawText, Core::OwnedRegion &&Region) {
	// 独立したコードとして整形した埋込の出力の控関数（整形仕様 5.6，親の原文へ書き戻さず投影が所有領域とする）
	OwnedRegions.insert_or_assign(RawText.id, std::make_shared<const Core::OwnedRegion>(std::move(Region)));
	// 終了
	return;
}

/**
 * 呼出先に為り得る定義の追加関数
 * 定義の数 N に対し O(N)
 * @param Callee 加える定義（標準のアサーションは `nullptr`）
 * @return 未だ持たない定義なら `true`
 * @throws std::bad_alloc 定義の列を確保出来ない場合
 * @throws std::length_error 定義の列が要素数上限を超える場合
 */
bool ParsedTree::MacroValue::AddCallee(const MacroBody *const Callee) {
	// 昇順の位置の探索
	const std::vector<const MacroBody *>::iterator Place = std::ranges::lower_bound(Callees, Callee, std::less<>());
	// 既に持つ定義の返戻
	if(Place != Callees.end() && *Place == Callee) return false;
	Callees.insert(Place, Callee);
	// 加えた事の返戻
	return true;
}

/**
 * 呼出先と実引数の値から，文字列化・連結される実引数と展開の結果を求める関数
 * 前処理の置換と同じく，展開した実引数を仮引数へ代入し，其の結果の名前と実引数列を再び呼出として読む
 * 呼出先に為り得る名前と値の形を順向に辿って呼出を確定し，文字列化・連結から元の実引数への到達を逆向に辿る
 * 可変長の実引数は，数の定まる間は要素毎に次の呼出の実引数の番号へ渡す
 * 同じ場所の呼出が異なる数を渡す時と，展開で現れるカンマの後の実引数は，番号の下限以後の全ての仮引数へ届くとする
 * 連結は，被演算子へ届き得る綴りを２つ以上繋いで作れる，全ての定義済の名前を作り得るとする
 * 到達する呼出の場所の数 M，状態検索費用 Q，ノードに届く値の数 V と其の流れる辺の数 E，連結で作る名前の接頭辞の数 P，綴りの数 H，定義数 D に対し O(M Q + V log(V + 1) + E + P H log(D + 1))
 * @param Use 使用位置
 * @param Name 呼出名（空なら `Callee` を呼び出す）
 * @param Callee 呼出先の値
 * @param Args 実引数毎の値
 * @param Form 名前だけの値・呼出・並ぶ値を実引数列とし得る呼出の何れを解析するか
 * @return 実引数毎の観測と，呼出名と展開の結果の値
 * @throws std::bad_alloc 定義・辺又は結果を所有するメモリーを確保出来ない場合
 * @throws std::length_error ノード・辺又は結果の要素数が上限を超える場合
 * @throws std::out_of_range 照会するテキスト又はノードが範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
ParsedTree::MacroArgUses ParsedTree::TraceMacroCall(
	const uint32_t Use,
	const std::string_view Name,
	const MacroValue &Callee,
	const std::span<const MacroValue> Args,
	const MacroForm Form
) const {
	// 使用位置の定義の解決
	MacroArgUses Result;
	// 条件枝の先に在る定義を，同じ照会では名前毎に１度だけ解決する
	std::unordered_map<std::string_view, std::vector<const MacroBody *>> Targets;
	// 置換本体の候補の取得関数
	const auto Resolve = [&](const std::string_view Target) -> const std::vector<const MacroBody *> & {
		const auto [Found, Added] = Targets.try_emplace(Target);
		std::vector<const MacroBody *> &Output = Found->second;
		// 解決済の名前の返戻
		if(!Added) return Output;
		FindMacroDef(Target, Use, &Result.Limit);
		const MacroDef Def = GetMacroDef(Target, Use);
		if(IsStandardAssertion(Target, Def)) Output.push_back(nullptr);
		for(const std::shared_ptr<const MacroBody> &Body : GetMacroBranches(Def.Body)) Output.push_back(Body.get());
		// 使用位置で有効な定義の返戻
		return Output;
	};
	if(
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Epoch = std::upper_bound(
			NameData->MacroEpochs.begin(),
			NameData->MacroEpochs.end(),
			Use,
			[](const uint32_t Position, const std::pair<uint32_t, uint32_t> &Entry) -> bool {
				// 先行の有効区間を終えるインクルード世代かの返戻
				return Position < Entry.first;
			}
		); Epoch != NameData->MacroEpochs.end()
	) Result.Limit = Epoch->first;
	constexpr uint16_t Comma = static_cast<uint16_t>(MacroTrait::Comma), Split = static_cast<uint16_t>(MacroTrait::Split);
	constexpr uint16_t Else = static_cast<uint16_t>(MacroTrait::Else), Opening = static_cast<uint16_t>(MacroTrait::Opening);
	constexpr uint16_t Blank = static_cast<uint16_t>(MacroTrait::Blank), Unclosed = static_cast<uint16_t>(MacroTrait::Unclosed);
	constexpr uint16_t Enclosing = static_cast<uint16_t>(MacroTrait::Enclosing), Solid = static_cast<uint16_t>(MacroTrait::Solid);
	constexpr uint16_t Grouped = static_cast<uint16_t>(MacroTrait::Grouped);
	constexpr uint8_t Stringized = static_cast<uint8_t>(MacroUse::Stringized), Pasted = static_cast<uint8_t>(MacroUse::Pasted);
	constexpr uint8_t Half = static_cast<uint8_t>(MacroUse::Half), InResult = static_cast<uint8_t>(MacroUse::Result);
	constexpr uint8_t BeforeComma = static_cast<uint8_t>(MacroUse::Comma), Deep = static_cast<uint8_t>(MacroUse::Deep);
	constexpr uint8_t Span = static_cast<uint8_t>(MacroUse::Span), Exposed = static_cast<uint8_t>(MacroUse::Exposed);
	constexpr uint8_t All = Stringized | Pasted | Half | InResult | Deep | Exposed;
	// 値の流れる元
	struct FlowSource {
		size_t Node; // 元のノード
		uint8_t Mask; // 辿る観測のビット
		MacroFlow Kind; // 辺の種類
	};
	// 値の流れるノード
	struct FlowNode {
		MacroValue Value{}; // 届いた値
		uint8_t Observed = 0; // 逆向に届いた観測
		size_t Place = 0; // 属する呼出の場所の番号
		size_t Item = 0; // 実引数の項の番号
		bool IsElement = false; // 可変長の実引数の要素か
		const MacroInvocation *Owner = nullptr; // 実引数の項として属する呼出
		std::vector<const MacroInvocation *> Calls{}; // 呼出先として属する呼出
		std::vector<std::pair<size_t, MacroArgFlow>> Targets{}; // 値の流れる先
		std::vector<FlowSource> Sources{}; // 値の流れる元
		std::vector<std::string_view> Words{}; // 中に現れる名前と数値の綴り
	};
	// 定義を呼び出す場所（同じ定義の別の場所の呼出の実引数を混ぜない）
	struct CallPlace {
		const MacroBody *Body; // 呼び出す定義（照会する呼出は `nullptr`）
		size_t Offset; // 本体のノードの始まり
		size_t Elements = 0; // 可変長の実引数の要素のノードの始まり
		uint32_t Count = std::numeric_limits<uint32_t>::max(); // 可変長の実引数の数（未だ呼び出して居なければ番兵）
		bool IsLoose = false; // 可変長の実引数の数が定まらないか
		bool IsCertain = true; // 可変長の実引数の有無が定まるか
	};
	std::vector<FlowNode> Nodes(Args.size() + 2);
	std::vector<CallPlace> Places{CallPlace{nullptr, 0, 0, 0}};
	std::map<std::pair<const MacroBody *, const MacroInvocation *>, size_t> PlaceIndices;
	// ノードへ届いた１つの事実（形のビットが無ければ呼出先）
	struct FlowFact {
		size_t Node; // 届いたノード
		const MacroBody *Callee; // 呼出先に為り得る定義
		uint16_t Trait; // 値の形のビット
	};
	std::vector<FlowFact> Facts;
	std::vector<std::pair<size_t, uint8_t>> Seeds;
	std::vector<size_t> Pending, Products, Lists; // 本体を未だ反映しない場所と，連結で作る名前のノードと，カンマで並ぶ可変長の実引数のノード
	std::unordered_set<std::string_view> Halves, PastedNames; // 連結の被演算子へ届いた綴りと，作り得る名前
	bool HasNewHalf = false;
	// 連続するノードの追加関数
	const auto AddNodes = [&Nodes](const uint32_t Count) -> size_t {
		// 数の上限の検査
		if(Count > Nodes.max_size() - Nodes.size()) throw std::length_error("macro argument flow exceeds its node range");
		const size_t First = Nodes.size();
		Nodes.resize(First + Count);
		// 追加したノードの始まりの返戻
		return First;
	};
	// 事実をノードへ高々１度だけ届ける関数
	const auto Reach = [&](const size_t Node, const MacroBody *const Target, const uint16_t Trait) -> void {
		// ノードの値への追加
		MacroValue &Value = Nodes[Node].Value;
		// 既に届いた事実の終了
		if(Trait ? Value.Traits & Trait : !Value.AddCallee(Target)) return;
		Value.Traits |= Trait;
		Facts.push_back({Node, Target, Trait});
		// 終了
		return;
	};
	// 辺の種類に従い，事実を流れる先へ届ける関数
	const auto Pass =
	[&](const size_t From, const size_t To, const MacroArgFlow &Flow, const MacroBody *const Target, const uint16_t Trait) -> void {
		// 流れる先での形の確定
		if(Flow.Kind == MacroFlow::Tokens || Flow.Kind == MacroFlow::Inner) {
			// 括弧の中の閉じない開括弧と其の前の呼出先だけは，括弧の外の代入でも呼出に為り得る
			if(!(Nodes[From].Value.Traits & Unclosed) || Trait && Trait != Unclosed) return;
			const std::vector<const MacroBody *> Callees = Nodes[From].Value.Callees;
			for(const MacroBody *const Callee : Callees) Reach(To, Callee, 0);
			Reach(To, nullptr, Unclosed);
		} else if(Flow.Kind == MacroFlow::Next) {
			if(Trait == Split) Reach(To, nullptr, Split);
		} else if(!Trait) {
			if(!Flow.IsCalled) Reach(To, Target, 0);
		} else if(Trait == Else) {
			if(Flow.IsLeading || Flow.MayLead) Reach(To, nullptr, Else);
		} else if(Trait == Opening) {
			if(Flow.IsLeading) Reach(To, nullptr, Opening);
		} else if(Trait == Blank) {
			if(Flow.IsWhole && Flow.Kind == MacroFlow::Result) Reach(To, nullptr, Blank);
		} else if(Trait == Grouped) Reach(To, nullptr, Grouped);
		else if(Trait == Unclosed) {
			Reach(To, nullptr, Unclosed);
			if(Flow.Kind == MacroFlow::Param || Flow.Kind == MacroFlow::Splice) Reach(To, nullptr, Enclosing);
		} else if(Flow.Kind == MacroFlow::Result && Trait != Enclosing) Reach(To, nullptr, Comma);
		else if(Trait == Comma && Flow.Kind != MacroFlow::Splice) Reach(To, nullptr, Flow.Kind == MacroFlow::Param ? Split : Comma);
		// 終了
		return;
	};
	// 流れる元へ逆向の観測を届ける関数
	// 括弧の中の値は，展開の結果の括弧の外に現れない
	// 連結は値の端のトークンだけに及び，並ぶ値の中の実引数では括弧の中にも及ぶ
	// 展開の結果からは綴りと連結だけを辿り，文字列化は呼出の実引数の側の辺で辿る
	const auto Observe = [&Seeds](const FlowSource &Source, const uint8_t Uses) -> void {
		// 辺を通る観測の選択
		uint8_t Passed = Uses & Source.Mask;
		if(Source.Mask & Span && Uses & Stringized) Passed |= BeforeComma;
		if(Source.Kind == MacroFlow::Tokens || Source.Kind == MacroFlow::Inner) {
			Passed &= static_cast<uint8_t>(Passed & Deep ? ~Exposed : ~(Pasted | Half | Exposed));
		}
		if(Source.Kind == MacroFlow::Inner) Passed &= static_cast<uint8_t>(~InResult);
		if(Source.Kind == MacroFlow::Result) Passed &= static_cast<uint8_t>(~(Stringized | BeforeComma));
		if(Source.Kind == MacroFlow::Near && Passed & (Pasted | Half)) Passed |= Deep;
		if(Passed & static_cast<uint8_t>(~Deep)) Seeds.emplace_back(Source.Node, Passed);
		// 終了
		return;
	};
	// 流れの辺を加え，既に届いた事実を流す関数
	const auto Connect = [&](const size_t From, const size_t To, MacroArgFlow Flow, const uint8_t Mask) -> void {
		// 置換順に辺を結び，空に為らない実引数の後の値は展開の先頭から除く
		if(Nodes[To].Value.Traits & Solid) Flow.MayLead = false;
		if(Flow.Kind == MacroFlow::Arg || Flow.Kind == MacroFlow::Param) Nodes[To].Value.Traits |= Nodes[From].Value.Traits & Solid;
		// 値の元の記録
		if(Flow.Kind != MacroFlow::Next) {
			Nodes[To].Sources.push_back({From, static_cast<uint8_t>(Flow.IsNested ? Mask & ~Exposed : Mask), Flow.Kind});
			Observe(Nodes[To].Sources.back(), Nodes[To].Observed);
		}
		Nodes[From].Targets.emplace_back(To, Flow);
		const MacroValue Value = Nodes[From].Value;
		for(const MacroBody *const Target : Value.Callees) Pass(From, To, Flow, Target, 0);
		for(const uint16_t Trait : {Comma, Split, Opening, Blank, Unclosed, Grouped, Else}) if(Value.Traits & Trait) {
			Pass(From, To, Flow, nullptr, Trait);
		}
		// 終了
		return;
	};
	// 呼出の場所毎に置換本体を登録する関数
	const auto AddBody = [&](const MacroBody *const Body, const MacroInvocation *const Call) -> size_t {
		// 呼出の場所の共有番号の登録
		const auto [Found, Added] = PlaceIndices.try_emplace({Body, Call}, Places.size());
		if(Added) {
			Pending.push_back(Places.size());
			Places.push_back({Body, AddNodes(GetBodyFlows(*Body).ArgNodes)});
		}
		// 同じ場所の番号の返戻
		return Found->second;
	};
	// 名前の値をノードへ流す関数
	const auto AddName = [&](const std::string_view Target, const size_t To, const MacroArgFlow &Flow) -> void {
		// 関数形式の定義は呼出先，其の他は置換本体の展開の結果
		if((Flow.IsLeading || Flow.MayLead) && GetProfile().IsSpelling(Target, Core::Word::AlternateBranch)) Reach(To, nullptr, Else);
		for(const MacroBody *const Body : Resolve(Target)) {
			if(!Body || Body->IsFunctionLike) Pass(To, To, Flow, Body, 0);
			else Connect(Places[AddBody(Body, nullptr)].Offset, To, Flow, All);
		}
		// 終了
		return;
	};
	// 連結で作る項へ流れる名前の辺と，仮引数へ流れる実引数の辺
	constexpr MacroArgFlow WholeResult{0, 0, MacroFlow::Result, true, false, true}, Argument{0, 0, MacroFlow::Arg, true};
	// 可変長の実引数の数又は有無の定まらない場所の，番号の定まらない項を示す関数
	const auto Loosen = [&](const size_t Index, const bool IsLoose) -> void {
		CallPlace &Place = Places[Index];
		// 既に示した場所の終了
		if(Place.Body->VariadicParam == std::numeric_limits<uint32_t>::max() || Place.IsLoose || !IsLoose && !Place.IsCertain) return;
		Place.IsLoose = IsLoose;
		Place.IsCertain = false;
		if(Place.Count == std::numeric_limits<uint32_t>::max()) Place.Count = 0;
		if(IsLoose) {
			Lists.push_back(Place.Offset + Place.Body->VariadicParam);
			Reach(Lists.back(), nullptr, Comma);
		}
		for(const MacroInvocation &Call : GetBodyFlows(*Place.Body).Calls) for(const MacroArg &Arg : Call.Args) {
			if(Arg.Optionals || IsLoose && Arg.IsSplice) Reach(Place.Offset + Arg.Node, nullptr, Split);
		}
		// 終了
		return;
	};
	// 番号の定まらない実引数を，番号の下限以後の全ての仮引数へ流す関数
	const auto Spread =
	[&](const size_t Node, const uint32_t Number, const size_t Index, const MacroFlow Kind, const uint8_t Mask) -> void {
		const MacroBody &Target = *Places[Index].Body;
		Loosen(Index, true);
		const uint32_t Param = std::min(Number, Target.VariadicParam);
		// 届く仮引数の無い実引数の終了
		if(Param >= Target.ParamCount) return;
		Connect(Node, Places[Index].Offset + Target.ParamCount + Param, {0, 0, Kind, true}, Mask);
		// 終了
		return;
	};
	// 番号の定まる実引数を，其の仮引数又は可変長の実引数の要素へ流す関数
	const auto BindArgument = [&](const size_t Node, const size_t Number, const size_t Index, const bool HasSourceComma) -> void {
		// 固定の仮引数への束縛
		const CallPlace &Place = Places[Index];
		const MacroBody &Target = *Place.Body;
		if(Number < Target.VariadicParam) {
			if(Number < Target.ParamCount) Connect(Node, Place.Offset + Number, Argument, All);
			// 終了
			return;
		}
		const size_t Element = Number - Target.VariadicParam;
		const bool IsLater = HasSourceComma && Element;
		if(!Place.IsLoose && Element < Place.Count) {
			Connect(Node, Place.Elements + Element, Argument, IsLater ? All | BeforeComma : All);
		} else Connect(Node, Place.Offset + Target.VariadicParam, Argument, IsLater ? All | Span : All);
		// 終了
		return;
	};
	// 番号の定まる項の番号の取得関数
	const auto GetNumber = [&Places](const MacroArg &Arg, const size_t From) -> size_t {
		const size_t Count = Places[From].Count;
		// 可変長の実引数の数だけ進めた番号の返戻
		return Arg.Number + (Count ? Arg.Optionals : 0) + Arg.Splices * (Count ? Count - 1 : 0);
	};
	// 呼出が渡す可変長の実引数の数を定め，要素のノードを作る関数
	const auto CountArguments = [&](const MacroInvocation &Call, const size_t From, const size_t Index) -> void {
		const MacroBody &Target = *Places[Index].Body;
		// 可変長の仮引数の無い定義の終了
		if(Target.VariadicParam == std::numeric_limits<uint32_t>::max()) return;
		const size_t Offset = Places[From].Offset, Length = std::max<size_t>(Places[From].Count, 1);
		const bool IsFirst = Places[Index].Count == std::numeric_limits<uint32_t>::max();
		size_t End = 0, Splices = 0;
		bool IsLoose = false;
		for(const MacroArg &Arg : Call.Args) {
			IsLoose = IsLoose || Nodes[Offset + Arg.Node].Value.Traits & Split;
			Splices += Arg.IsSplice;
			End = std::max(End, GetNumber(Arg, From) + (Arg.IsSplice ? Length : 1));
		}
		// 繰り返して並べる可変長の実引数を更に並べる定義では，要素の数が呼出の深さの指数に為る為，要素に分けない
		if(IsLoose || GetBodyFlows(Target).HasSplices && Splices > 1) {
			Loosen(Index, true);
			// 終了
			return;
		}
		uint32_t Count = End > Target.VariadicParam ? static_cast<uint32_t>(End - Target.VariadicParam) : 0;
		bool IsCertain = Count != 1;
		if(!IsCertain) {
			// 空の１つの実引数は，可変長の実引数の無い事と同じ
			bool IsEmpty = true;
			for(const MacroArg &Arg : Call.Args) if(GetNumber(Arg, From) + (Arg.IsSplice ? Length : 1) == End) {
				IsEmpty = IsEmpty && Arg.IsSplice && !Places[From].Count;
				IsCertain = IsCertain || (Arg.IsSplice ? Places[From].Count == 1 && Places[From].IsCertain : Arg.IsSolid);
			}
			if(IsEmpty) Count = 0;
			IsCertain = IsCertain || IsEmpty;
		}
		if(IsFirst) {
			const size_t Elements = AddNodes(Count), Whole = Places[Index].Offset + Target.VariadicParam;
			Places[Index].Count = Count;
			Places[Index].Elements = Elements;
			for(size_t Element = 0; Element < Count; ++Element) {
				Nodes[Elements + Element].Place = Index;
				Nodes[Elements + Element].IsElement = true;
				Connect(Elements + Element, Whole, Argument, Element ? All | Span : All);
			}
			if(Count > 1) {
				Lists.push_back(Whole);
				Reach(Whole, nullptr, Comma);
			}
		} else if(Places[Index].Count < Count || Places[Index].Count > Count) Loosen(Index, true);
		if(!IsCertain) Loosen(Index, false);
		// 終了
		return;
	};
	// 呼出を１つの呼出先へ結ぶ関数
	const auto Bind = [&](const MacroInvocation &Call, const size_t From, const MacroBody *const Target) -> void {
		// 本体を読めない標準のアサーションの観測の記録
		const size_t Offset = Places[From].Offset;
		if(!Target) {
			for(const MacroArg &Arg : Call.Args) Seeds.emplace_back(Offset + Arg.Node, static_cast<uint8_t>(Stringized | BeforeComma));
			// 終了
			return;
		}
		const size_t Index = AddBody(Target, &Call), Output = Places[Index].Offset + Target->ParamCount * 2;
		Connect(
			Output,
			Offset + Call.Container,
			{0, 0, MacroFlow::Result, Call.IsLeading, false, !From, Call.IsNested, Call.MayLead},
			All
		);
		if(Call.Following != std::numeric_limits<uint32_t>::max()) Connect(Output, Offset + Call.Following, WholeResult, All);
		if(Call.Adjacent) {
			for(const MacroArg &Arg : Call.Args) Spread(Offset + Arg.Node, 0, Index, MacroFlow::Near, All);
			// 並ぶ値の中の実引数の終了
			return;
		}
		CountArguments(Call, From, Index);
		for(size_t Item = 0; Item < Call.Args.size(); ++Item) {
			const MacroArg &Arg = Call.Args[Item];
			const size_t Node = Offset + Arg.Node;
			if(Arg.IsSolid) Nodes[Node].Value.Traits |= Solid;
			if(Nodes[Node].Value.Traits & Split) Spread(Node, Arg.Number, Index, MacroFlow::Arg, !From && Item ? All | Span : All);
			else if(!Arg.IsSplice) BindArgument(Node, GetNumber(Arg, From), Index, !From);
			else for(size_t Element = 0; Element < Places[From].Count; ++Element) {
				BindArgument(Places[From].Elements + Element, GetNumber(Arg, From) + Element, Index, Element);
			}
		}
		// 終了
		return;
	};
	// 呼出のノードの所属を記録する関数
	const auto AddCall = [&](const MacroInvocation &Call, const size_t Index) -> void {
		// 呼出先と実引数のノードの所属
		const size_t Offset = Places[Index].Offset;
		Nodes[Offset + Call.Callee].Calls.push_back(&Call);
		Nodes[Offset + Call.Callee].Place = Index;
		for(size_t Item = 0; Item < Call.Args.size(); ++Item) {
			FlowNode &Node = Nodes[Offset + Call.Args[Item].Node];
			Node.Owner = &Call;
			Node.Place = Index;
			Node.Item = Item;
		}
		// 終了
		return;
	};
	// 綴りを，届いた観測の求める集合へ加える関数
	const auto RecordWords = [&](const std::span<const std::string_view> Words, const uint8_t Uses) -> void {
		// 連結の被演算子と，展開の結果に現れる綴り
		if(Uses & Half) for(const std::string_view Word : Words) HasNewHalf |= Halves.insert(Word).second;
		if(NameData->HasPastedNames && Uses & InResult) Result.Words.insert(Result.Words.end(), Words.begin(), Words.end());
		// 終了
		return;
	};
	// 置換本体の辺と呼出をノードへ反映する関数
	const auto InstallBody = [&](const size_t Index) -> void {
		// 値の流れる辺より先の，呼出と綴りの所属の記録
		const MacroBody &Body = *Places[Index].Body;
		const BodyFlows &Flows = GetBodyFlows(Body);
		const size_t Offset = Places[Index].Offset;
		Result.HasOptionals = Result.HasOptionals || Flows.HasOptionals;
		for(const MacroInvocation &Call : Flows.Calls) AddCall(Call, Index);
		if(NameData->HasPastedNames) for(const auto &[Node, Word] : Flows.Words) {
			Nodes[Offset + Node].Words.push_back(Word);
			RecordWords(std::span(&Word, 1), Nodes[Offset + Node].Observed);
		}
		RecordWords(Flows.Halves, Half);
		for(const auto &[Node, Trait] : Flows.Traits) Reach(Offset + Node, nullptr, Trait);
		// 仮引数毎の，本体での直接の観測と，番号の定まらない実引数の届く其れ以後の全ての仮引数
		for(size_t Param = 0; Param < Body.ParamCount; ++Param) {
			Seeds.emplace_back(Offset + Param, Flows.ParamUses[Param]);
			const size_t Following = Offset + Body.ParamCount + Param;
			Connect(Following, Offset + Param, Argument, All);
			if(Param + 1 < Body.ParamCount) Connect(Following, Following + 1, Argument, All);
		}
		for(const MacroArgFlow &Flow : Flows.ArgFlows) Connect(Offset + Flow.From, Offset + Flow.To, Flow, All);
		for(const auto &[Target, Flow] : Flows.Names) {
			// 定義の無い名前の呼出は，実引数列を括弧の列として残す
			if(Flow.IsCalled && Resolve(Target).empty()) Reach(Offset + Flow.To, nullptr, Grouped);
			AddName(Target, Offset + Flow.To, Flow);
		}
		for(const uint32_t Product : Flows.Products) {
			Products.push_back(Offset + Product);
			for(const std::string_view Target : PastedNames) AddName(Target, Offset + Product, WholeResult);
		}
		// 終了
		return;
	};
	// 代入した値の中の閉じない開括弧の前の呼出先を，同じ値の後のトークンを実引数列とし得る呼出として結ぶ関数
	const auto Enclose = [&](const size_t Node, const MacroBody *const Target) -> void {
		// 本体を読めない標準のアサーションの観測の記録
		if(!Target) {
			Seeds.emplace_back(Node, Stringized);
			// 終了
			return;
		}
		const size_t Index = AddBody(Target, nullptr);
		Connect(Places[Index].Offset + Target->ParamCount * 2, Node, {0, 0, MacroFlow::Result, true}, All);
		Spread(Node, 0, Index, MacroFlow::Near, All);
		// 終了
		return;
	};
	// ノードへ届いた事実を，流れる先と属する呼出へ反映する関数
	const auto ApplyFact = [&](const FlowFact &Fact) -> void {
		// 流れる先への反映
		for(size_t Idx = 0; Idx < Nodes[Fact.Node].Targets.size(); ++Idx) {
			const std::pair<size_t, MacroArgFlow> Target = Nodes[Fact.Node].Targets[Idx];
			Pass(Fact.Node, Target.first, Target.second, Fact.Callee, Fact.Trait);
		}
		const size_t From = Nodes[Fact.Node].Place, Offset = Places[From].Offset;
		// 要素の展開がカンマを含めば，後の要素の番号が定まらない
		if(Fact.Trait == Comma && Nodes[Fact.Node].IsElement) Loosen(From, true);
		if(Fact.Trait == Enclosing) {
			const std::vector<const MacroBody *> Callees = Nodes[Fact.Node].Value.Callees;
			for(const MacroBody *const Target : Callees) Enclose(Fact.Node, Target);
		}
		if(!Fact.Trait) {
			// 呼出先の確定した呼出の束縛
			if(Nodes[Fact.Node].Value.Traits & Enclosing) Enclose(Fact.Node, Fact.Callee);
			for(size_t Idx = 0; Idx < Nodes[Fact.Node].Calls.size(); ++Idx) {
				const MacroInvocation &Call = *Nodes[Fact.Node].Calls[Idx];
				if(!Call.Adjacent) {
					Bind(Call, From, Fact.Callee);
					continue;
				}
				const size_t Value = Offset + Call.Args.front().Node;
				if(Nodes[Value].Value.Traits & Call.Adjacent) Bind(Call, From, Fact.Callee);
				if(Call.Adjacent == Opening && Nodes[Value].Value.Traits & Blank) Reach(Value, Fact.Callee, 0);
			}
			// 終了
			return;
		}
		const MacroInvocation *const Owner = Nodes[Fact.Node].Owner;
		// 呼出の形を変えない事実の終了
		if(!Owner || !(Fact.Trait & (Owner->Adjacent == Opening ? Opening | Blank : Owner->Adjacent ? Owner->Adjacent : Split))) return;
		const std::vector<const MacroBody *> Callees = Nodes[Offset + Owner->Callee].Value.Callees;
		for(const MacroBody *const Target : Callees) {
			if(Owner->Adjacent && Fact.Trait == Blank) Reach(Fact.Node, Target, 0);
			else if(Owner->Adjacent) Bind(*Owner, From, Target);
			else if(
				const std::map<std::pair<const MacroBody *, const MacroInvocation *>, size_t>::const_iterator Index =
				PlaceIndices.find({Target, Owner});
				Index != PlaceIndices.end()
			) {
				const size_t Item = Nodes[Fact.Node].Item;
				Spread(Fact.Node, Owner->Args[Item].Number, Index->second, MacroFlow::Arg, !From && Item ? All | Span : All);
			}
		}
		// 終了
		return;
	};
	// 届いた綴りを繋いで作れる名前を，連結の項へ流す関数
	const auto AddPastedNames = [&] -> void {
		// 再展開する名前と枝を始める語の昇順の収集
		std::vector<std::string_view> &Names = NameData->PastableNames;
		if(Names.empty()) {
			Names = GetRules().Words[static_cast<size_t>(Core::Word::AlternateBranch)];
			for(const auto &[Defined, Defs] : NameData->MacroDefs) Names.push_back(Defined);
			std::ranges::sort(Names);
		}
		// 繋いだ綴りは，候補の接頭辞に為る間だけ伸ばす
		std::vector<std::string> Heads(Halves.begin(), Halves.end());
		std::unordered_set<std::string> Seen(Heads.begin(), Heads.end());
		while(!Heads.empty()) {
			const std::string Head = std::move(Heads.back());
			Heads.pop_back();
			const std::vector<std::string_view>::const_iterator Longer = std::ranges::upper_bound(Names, std::string_view(Head));
			if(Longer == Names.end() || !Longer->starts_with(Head)) continue;
			for(const std::string_view Tail : Halves) {
				std::string Joined = Head;
				Joined.append(Tail);
				const std::vector<std::string_view>::const_iterator Target = std::ranges::lower_bound(Names, std::string_view(Joined));
				if(Target == Names.end() || !Target->starts_with(Joined)) continue;
				if(*Target == Joined && PastedNames.insert(*Target).second) for(const size_t Product : Products) {
					AddName(*Target, Product, WholeResult);
				}
				if(Seen.insert(Joined).second) Heads.push_back(std::move(Joined));
			}
		}
		// 終了
		return;
	};
	// 照会する呼出は，呼出先・展開の結果・実引数の順のノードとする
	MacroInvocation Root{
		0,
		1,
		std::numeric_limits<uint32_t>::max(),
		true,
		Form == MacroForm::Adjacent ? Opening : static_cast<uint16_t>(0)
	};
	if(Form != MacroForm::Name) {
		for(uint32_t Number = 0; Number < Args.size(); ++Number) {
			Root.Args.push_back({Number + 2, Number, 0, 0, false, static_cast<bool>(Args[Number].Traits & Solid)});
		}
		AddCall(Root, 0);
	}
	// 照会する値をノードへ届ける関数
	const auto AddValue = [&](const size_t Node, const MacroValue &Value) -> void {
		// 呼出先に為り得る定義と，値の形と，綴り
		Nodes[Node].Words.assign(Value.Words.begin(), Value.Words.end());
		for(const MacroBody *const Target : Value.Callees) Reach(Node, Target, 0);
		for(const uint16_t Trait : {Comma, Opening, Unclosed, Grouped, Else}) if(Value.Traits & Trait) Reach(Node, nullptr, Trait);
		// 終了
		return;
	};
	for(const size_t Node : {0, 1}) Seeds.emplace_back(Node, InResult);
	Seeds.emplace_back(Form == MacroForm::Name ? 0 : 1, Exposed);
	if(!Name.empty()) AddName(Name, 0, WholeResult);
	AddValue(0, Callee);
	for(size_t Item = 0; Item < Args.size(); ++Item) AddValue(Item + 2, Args[Item]);
	while(true) {
		if(!Pending.empty()) {
			const size_t Index = Pending.back();
			Pending.pop_back();
			InstallBody(Index);
		} else if(!Facts.empty()) {
			const FlowFact Fact = Facts.back();
			Facts.pop_back();
			ApplyFact(Fact);
		} else if(!Seeds.empty()) {
			// 各ノードは観測の種類毎に高々１度だけ辿る
			const size_t Node = Seeds.back().first;
			const uint8_t Uses = Seeds.back().second & static_cast<uint8_t>(~Nodes[Node].Observed);
			Seeds.pop_back();
			if(!Uses) continue;
			Nodes[Node].Observed |= Uses;
			RecordWords(Nodes[Node].Words, Uses);
			for(const FlowSource &Source : Nodes[Node].Sources) Observe(Source, Nodes[Node].Observed);
		} else if(HasNewHalf && !Products.empty()) {
			HasNewHalf = false;
			AddPastedNames();
		} else break;
	}
	for(size_t Item = 0; Item < Args.size(); ++Item) {
		Result.Args.push_back(Nodes[Item + 2].Observed & static_cast<uint8_t>(Stringized | Pasted | InResult | BeforeComma | Exposed));
	}
	// 観測の確定した後に，展開の結果の括弧の外に現れる演算子だけを数える
	for(const size_t Node : Lists) if(Nodes[Node].Observed & Exposed) Result.Prec = std::min(Result.Prec, static_cast<int8_t>(0));
	for(const CallPlace &Place : Places) if(Place.Body) for(const MacroOperator &Operator : GetBodyFlows(*Place.Body).Operators) {
		const bool IsAbsent = Operator.IsOptional && !Place.Count && Place.IsCertain;
		if(!IsAbsent && Nodes[Place.Offset + Operator.Node].Observed & Exposed) Result.Prec = std::min(Result.Prec, Operator.Prec);
	}
	Result.Name = std::move(Nodes[0].Value);
	Result.Result = std::move(Nodes[1].Value);
	for(MacroValue *const Value : {&Result.Name, &Result.Result}) {
		Value->Traits &= static_cast<uint16_t>(Comma | Opening | Blank | Unclosed | Grouped | Else);
	}
	Result.HasPastedNames = !Products.empty();
	std::ranges::sort(Result.Words);
	const std::ranges::subrange Repeated = std::ranges::unique(Result.Words);
	Result.Words.erase(Repeated.begin(), Repeated.end());
	// 使用位置で確定した対象の返戻
	return Result;
}

/**
 * 実引数の値に依らない文字列化・連結の対象の共有取得関数
 * 参照した名前の次の変更で有効区間を切り，同じ区間では辺・本文・依存先を読み直さない
 * 初回の解析費用 T，区間数 K に対し O(T + log(K + 1))，共有時は O(log(K + 1))
 * @param Name 名前
 * @param Use 使用位置
 * @param ArgCount 空に為らない実引数の数（呼び出さない名前だけの値なら番兵）
 * @return 使用位置の文字列化・連結の対象（マクロの定義を持たなければ `nullptr`）
 * @throws std::bad_alloc 定義・辺又は結果を所有するメモリーを確保出来ない場合
 * @throws std::length_error ノード・辺又は結果の要素数が上限を超える場合
 * @throws std::out_of_range 照会するテキスト又はノードが範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
const ParsedTree::MacroArgUses *ParsedTree::GetMacroArgUses(
	const std::string_view Name,
	const uint32_t Use,
	const uint32_t ArgCount
) const {
	// 使用位置の定義の取得
	const MacroDef Def = GetMacroDef(Name, Use);
	// 使用位置でマクロに為り得ない名前の返戻
	if(!Def.Body && !IsStandardAssertion(Name, Def)) return nullptr;
	std::map<std::pair<uint32_t, uint32_t>, MacroArgUses> &Cached = NameData->ArgUses[StoreName(Name)];
	const std::map<std::pair<uint32_t, uint32_t>, MacroArgUses>::iterator After = Cached.upper_bound({ArgCount, Use});
	if(After != Cached.begin()) {
		const auto &[Key, Shared] = *std::prev(After);
		// 有効区間の共有結果の返戻
		if(Key.first == ArgCount && Use < Shared.Limit) return &Shared;
	}
	// 連結で名前を作る定義が無ければ，別名の綴りは対象を変えず，先のマクロの対象に，名前だけの本体が空に為り得る事を加えた物と等しい
	if(const MacroFacts Facts = GetMacroFacts(Name, Use); !Facts.Last.empty() && Facts.Last != Name && !NameData->HasPastedNames) {
		MacroArgUses Uses = *GetMacroArgUses(Facts.Last, Use, ArgCount);
		if(ArgCount == std::numeric_limits<uint32_t>::max()) Uses.Name.Traits |= static_cast<uint16_t>(MacroTrait::Blank);
		Uses.Limit = std::min(Uses.Limit, Facts.Limit);
		// 別名の有効区間で所有する結果の返戻
		return &Cached.emplace_hint(After, std::pair(ArgCount, Use), std::move(Uses))->second;
	}
	std::vector<MacroValue> Args(ArgCount == std::numeric_limits<uint32_t>::max() ? 0 : ArgCount);
	for(MacroValue &Arg : Args) Arg.Traits = static_cast<uint16_t>(MacroTrait::Solid);
	const MacroForm Form = ArgCount == std::numeric_limits<uint32_t>::max() ? MacroForm::Name : MacroForm::Call;
	// 有効区間の順に所有し，依存先の再照合を共有時へ持ち込まない結果の返戻
	return &Cached.emplace_hint(After, std::pair(ArgCount, Use), TraceMacroCall(Use, Name, {}, Args, Form))->second;
}

/**
 * 開括弧の始める，文字列化・連結する実引数を持つ呼出の取得関数
 * 前処理は構文を見ない為，本文のトークンだけで対の閉括弧と実引数の区切を読み，構文木の形に依らない
 * 最も外の呼出から対の閉括弧迄を１度だけ読み，中の呼出と，展開の結果を呼出先とする後の実引数列も同時に確定する
 * 実引数の演算子は，其の実引数が展開の結果の括弧の外に現れる呼出で，定義の中の演算子と共に記録する（整形仕様 6.4.4）
 * 構文からマクロの呼出と確定する項目の定義を入力から読めない時は，文の並ぶ本体を持たない全ての実引数を文字列化され得る物とする（整形仕様 2.1，5.6）
 * 全ての照会で読む長さの和 N，呼出毎の解析費用の和 T，読んだ範囲の数 K に対し合計 O(N + T)，読取済の範囲は O(log(K + 1))
 * @param Open 開括弧の位置
 * @param NameEnd 開括弧の直前のトークンの終端
 * @param ItemArgs 構文からマクロの呼出と確定する項目の実引数列（其の項目の呼出でなければ空のノード）
 * @return 対の閉括弧と，文字列化・連結する実引数を持つ呼出（無ければ `nullptr`）
 * @throws std::bad_alloc 読取列又は結果を所有するメモリーを確保出来ない場合
 * @throws std::length_error ノード・辺又は結果の要素数が上限を超える場合
 * @throws std::out_of_range 照会するテキスト又はノードが範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
const ParsedTree::MacroCall *ParsedTree::GetMacroCall(
	const uint32_t Open,
	const uint32_t NameEnd,
	const TSNode ItemArgs
) const {
	// 前処理の状態の確定
	CollectMacroStates();
	const std::map<uint32_t, uint32_t>::const_iterator Range = NameData->CallRanges.upper_bound(Open);
	if(Range != NameData->CallRanges.begin() && Open < std::prev(Range)->second) {
		const std::unordered_map<uint32_t, MacroCall>::const_iterator Found = NameData->Calls.find(Open);
		// 読取済の範囲の呼出の返戻
		return Found == NameData->Calls.end() ? nullptr : &Found->second;
	}
	const std::string_view Text = *this;
	uint32_t NameStart = NameEnd;
	while(NameStart && IsIdentifierChar(at(NameStart - 1))) --NameStart;
	// 呼出名を取得出来ない場合の返戻
	if(NameStart == NameEnd) return nullptr;
	std::string_view Named = Text.substr(NameStart, NameEnd - NameStart); // 直前の値を展開する前の名前（他の値と並ぶ時と名前でない時は空）
	const MacroArgUses *const Head = GetMacroArgUses(Named, NameStart, std::numeric_limits<uint32_t>::max());
	const bool IsUnread = !Head || Head->Name.Callees.empty();
	// 関数形式の定義へ展開しない名前の返戻
	if(IsUnread && ts_node_is_null(ItemArgs)) return nullptr;
	constexpr uint16_t Else = static_cast<uint16_t>(MacroTrait::Else), Opening = static_cast<uint16_t>(MacroTrait::Opening);
	constexpr uint16_t Blank = static_cast<uint16_t>(MacroTrait::Blank), Solid = static_cast<uint16_t>(MacroTrait::Solid);
	constexpr uint16_t Grouped = static_cast<uint16_t>(MacroTrait::Grouped), Unclosed = static_cast<uint16_t>(MacroTrait::Unclosed);
	constexpr uint8_t Exposed = static_cast<uint8_t>(MacroUse::Exposed);
	// 読取中の括弧
	struct CallFrame {
		MacroValue Callee; // 呼出先の値（呼出でなければ空）
		MacroValue Previous; // 呼出先の値の前に並ぶ値
		std::string_view Name; // 呼出名（名前で呼び出さなければ空）
		std::vector<MacroValue> Args; // 実引数毎の値（呼出でなければ括弧の中の全体の値だけ）
		std::vector<size_t> Words; // 実引数毎の綴りの始まり
		std::vector<uint32_t> Commas; // 実引数を区切るカンマの位置
		uint32_t Open; // 開括弧の位置
		bool IsHeadLeading; // 呼出先の値が，外側の実引数の最初のトークンか
		bool IsLeading = true; // 現在の実引数のトークンを未だ読んで居ないか
		MacroOperand Operand{}; // 現在の実引数の演算子の読取の状態
		std::vector<int8_t> Precs = std::vector<int8_t>(1, AtomPrec); // 実引数毎の，括弧の外の演算子の最も弱い優先順位
		std::string Openers{}; // 閉じを待つ角括弧と波括弧（外側から順）
		bool IsPaired = true; // 読み終えた角括弧と波括弧が対を成すか
	};
	std::vector<CallFrame> Frames;
	std::vector<std::string_view> Words; // 原文の順の，名前と数値と，展開の結果に現れ得る綴り
	MacroValue Value = IsUnread ? MacroValue{{nullptr}} : Head->Name, Previous; // 直前の値と，其の前に並ぶ値
	// 角括弧と波括弧の外の演算子を，現在の実引数へ反映する関数
	const auto AddPrec = [&Frames](const int8_t Prec) -> void {
		// 読取中の括弧の中の値の反映
		if(!Frames.empty() && !Frames.back().Operand.Depth) Frames.back().Precs.back() = std::min(Frames.back().Precs.back(), Prec);
		// 終了
		return;
	};
	// 前に並ぶ値を，直前の値を実引数列とする呼出又は空の値の後の呼出先として反映する関数
	const auto JoinPrevious = [&](const uint32_t Start, const size_t FirstWord) -> uint8_t {
		// 前に呼出先の無い値の返戻
		if(Previous.Callees.empty()) return 0;
		uint8_t Uses = 0;
		if(Value.Traits & Opening) {
			Value.Words = std::span(Words).subspan(FirstWord);
			const MacroArgUses Joined = TraceMacroCall(Start, {}, Previous, std::span(&Value, 1), MacroForm::Adjacent);
			Value.Words = {};
			Words.insert(Words.end(), Joined.Words.begin(), Joined.Words.end());
			for(const MacroBody *const Target : Joined.Result.Callees) Value.AddCallee(Target);
			Value.Traits |= Joined.Result.Traits & static_cast<uint16_t>(~Blank);
			// 並ぶ値の括弧の中の演算子は，括弧の外に現れれば結合が定まらない
			AddPrec(Joined.Args.front() & Exposed ? UnsettledPrec : Joined.Prec);
			Uses = Joined.Args.front() & static_cast<uint8_t>(~Exposed);
		}
		if(Value.Traits & Blank) for(const MacroBody *const Target : Previous.Callees) Value.AddCallee(Target);
		// 前の値を呼び出す時の，直前の値の中の観測の返戻
		return Uses;
	};
	bool HasValue = true, IsValueLeading = false; // 直前のトークンがマクロの名前又は呼出の終わりかと，直前の値が現在の実引数の最初のトークンか
	size_t Pos = Open;
	MacroToken Token{};
	uint32_t End = Open;
	while(ReadMacroToken(Text, Pos, Token)) {
		const uint32_t Start = static_cast<uint32_t>(Token.Text.data() - Text.data());
		const bool IsOpen = Token.Text == "(", IsCall = IsOpen && !Value.Callees.empty();
		// 展開の結果に実引数列の続かない呼出の後の終了
		if(Frames.empty() && !IsCall) break;
		End = static_cast<uint32_t>(Pos);
		// 直前の値は，呼び出す名前を除いて現在の実引数に属する
		if(!Frames.empty()) {
			MacroValue &Arg = Frames.back().Args.back();
			if(!(Arg.Traits & Solid)) Arg.Traits |= Value.Traits & Else;
			Arg.Traits |= Value.Traits & static_cast<uint16_t>(~(Blank | Else | (IsValueLeading ? 0 : Opening)));
			if(HasValue && !IsCall && !(Value.Traits & Blank)) Arg.Traits |= Solid;
			if(!IsCall) for(const MacroBody *const Target : Value.Callees) Arg.AddCallee(Target);
		}
		MacroValue Callee = std::exchange(Value, {}), Before = std::exchange(Previous, {});
		const std::string_view CallName = std::exchange(Named, {});
		HasValue = false;
		if(IsOpen) {
			if(!Frames.empty()) {
				CallFrame &Current = Frames.back();
				if(!IsCall) Current.Args.back().Traits |= static_cast<uint8_t>(Solid | Grouped | (Current.IsLeading ? Opening : 0));
				Current.IsLeading = false;
				AddPrec(ReadMacroOperator(Text, Token, Current.Operand));
			}
			Frames.push_back(
				{std::move(Callee), std::move(Before), CallName, std::vector<MacroValue>(1), {Words.size()}, {}, Start, IsValueLeading}
			);
			continue;
		}
		CallFrame &Current = Frames.back();
		const bool IsSeparator = Token.Text == "," && !Current.Callee.Callees.empty();
		if(IsSeparator || Token.Text == ")") Current.Precs.back() = std::min(Current.Precs.back(), Current.Operand.GetEndPrec());
		if(IsSeparator) {
			Current.Commas.push_back(Start);
			Current.Args.emplace_back();
			Current.Words.push_back(Words.size());
			Current.Precs.push_back(AtomPrec);
			Current.Operand = {};
			Current.IsLeading = true;
			continue;
		}
		IsValueLeading = std::exchange(Current.IsLeading, false);
		if(Token.Text == ")") {
			CallFrame Call = std::move(Current);
			Frames.pop_back();
			Call.IsPaired = Call.IsPaired && Call.Openers.empty();
			if(!Frames.empty()) Frames.back().IsPaired = Frames.back().IsPaired && Call.IsPaired;
			for(const MacroValue &Arg : Call.Args) if(!Frames.empty() && Arg.Traits & Unclosed) {
				// 括弧の中の閉じない開括弧と其の前の呼出先は，括弧の外の代入でも呼出に為り得る
				MacroValue &Outer = Frames.back().Args.back();
				Outer.Traits |= Unclosed;
				for(const MacroBody *const Target : Arg.Callees) Outer.AddCallee(Target);
			}
			if(Call.Callee.Callees.empty()) {
				if(!Frames.empty()) AddPrec(Frames.back().Operand.CloseGroup(Call.Operand));
				continue;
			}
			// トークンの無い１つの実引数は，実引数の無い事と同じ
			if(Call.Args.size() == 1 && IsValueLeading) Call.Args.clear();
			// 呼出先に為り得る名前と，区切又は開括弧を持つ値の無い実引数は，綴りと有無に依らない限り名前と数だけで決まる対象を共有する
			bool IsPlain = !Call.Name.empty(), IsSolid = true;
			for(const MacroValue &Arg : Call.Args) {
				IsPlain = IsPlain && Arg.Callees.empty() && !(Arg.Traits & static_cast<uint16_t>(~(Solid | Grouped)));
				IsSolid = IsSolid && Arg.Traits & Solid;
			}
			const bool IsUnreadCall = IsUnread && Frames.empty();
			const MacroArgUses *Shared =
			IsPlain && !IsUnreadCall ? GetMacroArgUses(Call.Name, Call.Open, static_cast<uint32_t>(Call.Args.size())) : nullptr;
			if(Shared && (Shared->HasPastedNames || Shared->HasOptionals && !IsSolid)) Shared = nullptr;
			MacroArgUses Traced;
			bool HasBodies = false;
			if(IsUnreadCall) {
				// 宣言との境界が未確定な呼出では，可変長の実引数全体を文字列化する読みも区切を観測する
				const LexemeRestoration *const End = GetRestorationAt(Start + 1, Start + 2);
				uint8_t Uses = static_cast<uint8_t>(MacroUse::Stringized);
				if(End && End->IsSplitStmtEnd) Uses |= static_cast<uint8_t>(MacroUse::Comma);
				Traced.Args.assign(Call.Args.size(), Uses);
				for(const ParsedChild &Child : GetChildrenOf(ItemArgs)) {
					// 前処理の読む閉括弧より後は，構文の実引数列に在っても呼出の実引数でない
					if(Child.GetStart() > Start) break;
					const bool HasBody = HasDescendantOf(
						Child.Node,
						[this](const TSNode Sub) -> bool {
							// 文の並ぶ本体かの返戻
							return Is(Sub, Core::Role::CompoundBody);
						}
					);
					if(!HasBody) continue;
					// 本体の中のカンマも前処理では実引数を分ける
					HasBodies = true;
					std::fill(
						Traced.Args.begin() + (std::ranges::lower_bound(Call.Commas, Child.GetStart()) - Call.Commas.begin()),
						Traced.Args.begin() + (std::ranges::lower_bound(Call.Commas, Child.End) - Call.Commas.begin()) + 1,
						static_cast<uint8_t>(0)
					);
				}
			} else if(!Shared) {
				Call.Words.push_back(Words.size());
				for(size_t Argument = 0; Argument < Call.Args.size(); ++Argument) {
					Call.Args[Argument].Words = std::span(Words).subspan(Call.Words[Argument], Call.Words[Argument + 1] - Call.Words[Argument]);
				}
				Traced = TraceMacroCall(Call.Open, {}, Call.Callee, Call.Args, MacroForm::Call);
			}
			const MacroArgUses &Uses = Shared ? *Shared : Traced;
			Value = Uses.Result;
			if(Value.Traits & Else && !Call.Name.empty()) NameData->ElseCalls.insert(static_cast<uint32_t>(Call.Name.data() - Text.data()));
			HasValue = true;
			Previous = std::move(Call.Previous);
			IsValueLeading = Call.IsHeadLeading;
			const size_t FirstWord = Call.Words.front();
			Words.insert(Words.end(), Uses.Words.begin(), Uses.Words.end());
			MacroCall Record{Uses.Args, JoinPrevious(Start, FirstWord), Start, std::move(Call.Commas), HasBodies, Call.IsPaired};
			// 並ぶ前の値の実引数列と為る値は，中のカンマも前の値の実引数に属する
			if(Record.Uses & static_cast<uint8_t>(MacroUse::Stringized)) Record.Uses |= static_cast<uint8_t>(MacroUse::Comma);
			for(uint8_t &Arg : Record.Args) Arg |= Record.Uses;
			// 展開の結果の括弧の外への現れだけの呼出は，文字列化・連結する実引数を持たない
			for(const uint8_t Arg : Record.Args) Record.Uses |= Arg & static_cast<uint8_t>(~Exposed);
			if(Record.Uses & ~static_cast<uint8_t>(MacroUse::Result)) NameData->Calls.emplace(Call.Open, std::move(Record));
			int8_t Prec = Uses.Prec;
			for(size_t Argument = 0; Argument < Uses.Args.size(); ++Argument) if(Uses.Args[Argument] & Exposed) {
				Prec = std::min(Prec, Call.Precs[Argument]);
			}
			if(Prec < AtomPrec) NameData->CallPrecs.emplace(Call.Open, Prec);
			AddPrec(Prec);
			continue;
		}
		if(const char Char = Token.Text.front(); !Token.IsOpaque && IsOpenBracketChar(Char)) Current.Openers.push_back(Char);
		else if(!Token.IsOpaque && IsCloseBracketChar(Char)) {
			if(Current.Openers.ends_with(MatchingBracketChar(Char))) Current.Openers.pop_back();
			else Current.IsPaired = false;
		}
		if(NameData->HasPastedNames && !Token.IsOpaque && IsIdentifierChar(Token.Text.front())) Words.push_back(Token.Text);
		// 型引数の並びの山括弧は，比較でなく囲みとする
		if((Token.Text == "<" || Token.Text == ">") && Is(GetParentOf(GetInnermostAt(Start).Node), Core::Role::AngleBracketList)) {
			const uint32_t Depth = Current.Operand.Depth;
			Current.Operand = {Start + 1, Token.Text == "<" ? Depth + 1 : Depth - (Depth ? 1 : 0), true, true};
		} else AddPrec(ReadMacroOperator(Text, Token, Current.Operand));
		const MacroArgUses *const Shared =
		Token.IsIdentifier ? GetMacroArgUses(Token.Text, Start, std::numeric_limits<uint32_t>::max()) : nullptr;
		if(!Shared) {
			if(
				!(Current.Args.back().Traits & Solid) && Token.IsIdentifier && GetProfile().IsSpelling(Token.Text, Core::Word::AlternateBranch)
			) Current.Args.back().Traits |= Else;
			Current.Args.back().Traits |= Solid;
			continue;
		}
		AddPrec(GetMacroPrec(Token.Text, Start));
		Value = Shared->Name;
		HasValue = true;
		Previous = std::move(Callee);
		// 前の値を引き継ぎ得る名前は，名前だけでは呼出先が決まらない
		if(Previous.Callees.empty()) Named = Token.Text;
		const size_t FirstWord = Words.size();
		Words.insert(Words.end(), Shared->Words.begin(), Shared->Words.end());
		JoinPrevious(Start, FirstWord);
	}
	NameData->CallRanges.emplace(Open, End);
	const std::unordered_map<uint32_t, MacroCall>::const_iterator Found = NameData->Calls.find(Open);
	// 照会した開括弧の呼出の返戻
	return Found == NameData->Calls.end() ? nullptr : &Found->second;
}

/**
 * 修復の編集を適用した本文の差替関数
 * 本文を全面差し替えた時と同じく古い位置の記録を捨て，編集後の位置へ移した解析用の区切・囲み・トークンと編集の組を残す
 * エスケープコメント数 C，編集区間数 E，本文長 B，読んだ構造の数 R，本文の差替・編集履歴の格納費用 Q に対し O(C log(E + 1) + B + E + R + Q)
 * @param NewSrc 編集を適用した本文
 * @param Breaks 編集後の本文に対応する解析用の区切の位置
 * @param Groups 編集後の本文に対応する解析用の囲みの位置の組
 * @param Restorations 編集後の本文に対応するトークンのデコードデータ
 * @param Batch 適用した編集の組（位置順）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
void ParsedTree::AssignEdited(
	std::string &&NewSrc,
	std::vector<uint32_t> &&Breaks,
	std::vector<std::pair<uint32_t, uint32_t>> &&Groups,
	std::vector<LexemeRestoration> &&Restorations,
	std::vector<AppliedEdit> &&Batch
) {
	// 旧編集履歴と退避コメントの保存
	AppliedEditBatches Batches = std::move(EditBatches);
	std::vector<AppliedEdit> Preparation = std::move(PreparationEdits);
	std::vector<EscapedComment> Escaped = std::move(EscapedComments);
	std::vector<std::pair<uint32_t, uint32_t>> OperatorChains = std::move(ProtectedOperatorChains);
	std::vector<uint32_t> Unwrapped = std::move(UnwrappedOffsets);
	// 前処理の論理行は原文の位置で記録して居る為，解析用の編集で動かさない（整形仕様 5.2）
	std::vector<std::pair<uint32_t, uint32_t>> Directives = std::move(DirectiveLines);
	Assign(std::move(NewSrc), Batch);
	DirectiveLines = std::move(Directives);
	ProtectedOperatorChains = std::move(OperatorChains);
	UnwrappedOffsets = std::move(Unwrapped);
	PreparationEdits = std::move(Preparation);
	InsertedBreaks = std::move(Breaks);
	SyntheticGroups = std::move(Groups);
	// 編集前の位置の編集後の位置への移動（置き換えた範囲の中の物は置き換えたテキストの始まり）
	const auto MovePos = [&Batch](const uint32_t Offset) -> uint32_t {
		const std::vector<AppliedEdit>::const_iterator After = std::upper_bound(
			Batch.begin(),
			Batch.end(),
			Offset,
			[](const uint32_t Pos, const AppliedEdit &Edit) -> bool {
				// 適用前の始まりとの比較の返戻
				return Pos < Edit.Start;
			}
		);
		// 編集より前の位置の返戻
		if(After == Batch.begin()) return Offset;
		const AppliedEdit &Edit = *std::prev(After);
		// 編集後の位置の返戻
		return Offset < Edit.End ? Edit.NewStart : Offset + Edit.NewEnd - Edit.End;
	};
	// 退避したコメントの位置と，移した先の位置の移動
	for(EscapedComment &Comment : Escaped) {
		Comment.Pos = MovePos(Comment.Pos);
		if(Comment.Placed) Comment.Placed = MovePos(*Comment.Placed);
	}
	// 編集後の控えと履歴の確定
	EscapedComments = std::move(Escaped);
	LexemeRestorations = std::move(Restorations);
	EditBatches = std::move(Batches);
	EditBatches.push_back(std::move(Batch));
	// 終了
	return;
}

/**
 * 受理判定で確定した欠落本体の有無の取得関数
 * O(1)
 * @return 幅０の本体を検出した場合 `true`
 */
bool ParsedTree::HasEmptyBlock() const {
	// 記録済の欠落本体の有無の返戻
	return HasMissingBody;
}

/**
 * 解析用に補った文の区切の位置の取得関数
 * O(1)
 * @return 現在の本文に対応する位置の並び
 */
const std::vector<uint32_t> &ParsedTree::GetInsertedBreaks() const {
	// 解析用の位置の返戻
	return InsertedBreaks;
}

/**
 * 解析用に挿入した囲みの位置の組の取得関数
 * O(1)
 * @return 現在の本文に対応する開きと閉じの位置の組
 */
const std::vector<std::pair<uint32_t, uint32_t>> &ParsedTree::GetSyntheticGroups() const {
	// 解析用の括弧の位置の組の返戻
	return SyntheticGroups;
}

/**
 * 解析用に置き換えたトークンのデコードデータの取得関数
 * O(1)
 * @return 現在の本文に対応する置換後の範囲と原文のテキスト
 */
const std::vector<LexemeRestoration> &ParsedTree::GetLexemeRestorations() const {
	// トークンのデコードデータの返戻
	return LexemeRestorations;
}

/**
 * コード行の比較でデコードする状態を持つかの判定関数
 * 復元するトークン，解析用の括弧又は本来の字へ戻すマーカーが無ければ，断片のデコードは本文を変更しない
 * O(1)
 * @return コード行の断片のデコードが本文を変更し得る状態なら `true`
 */
bool ParsedTree::HasCodeTextDecoding() const {
	// 復元するトークンを持つ事の返戻
	if(!LexemeRestorations.empty()) return true;
	const ReadingRules &Reading = GetReading();
	// 解析用の括弧又は本来の字へ戻すマーカーを持つ事の返戻
	return !Reading.TrailingDataMarker.empty() && !PreparationEdits.empty() ||
	AnalysisMark && (Reading.ShouldMaskEscapedBackslashes || GetRules().HasLineDirectives);
}

/**
 * 範囲に対応するトークンのデコードデータの取得関数
 * デコードデータの数 R に対し O(log R)
 * @param Start 解析用の本文に於けるトークンの始まり
 * @param End 解析用の本文に於けるトークンの終わり
 * @param ShouldIncludeTextOnly 種類を変えず本文だけ戻す記録も含めるか
 * @return 同じ範囲のトークンのデコードデータ（無ければ `nullptr`）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
const LexemeRestoration *ParsedTree::GetRestorationAt(
	const uint32_t Start,
	const uint32_t End,
	const bool ShouldIncludeTextOnly
) const {
	// 復元した範囲の二分探索
	const std::vector<LexemeRestoration>::const_iterator Found =
	std::ranges::lower_bound(LexemeRestorations, Start, std::less<uint32_t>(), &LexemeRestoration::Start);
	// 同じ範囲のデコードデータの返戻
	return Found != LexemeRestorations.end() && Found->Start == Start && Found->End == End &&
	(ShouldIncludeTextOnly || Found->HasKindRestoration) ? &*Found : nullptr;
}

/**
 * 指定した位置で終わる，両方の文法で読みの分かれる範囲の取得関数（整形仕様 3.1）
 * デコードデータの数 R に対し O(log R)
 * @param End 構文の終わり
 * @return 同じ位置で終わる範囲（無ければ `nullptr`）
 */
const LexemeRestoration *ParsedTree::GetSplitReadingBefore(const uint32_t End) const {
	// 重ならず始まりの順に並ぶ範囲の，終わりの二分探索
	const std::vector<LexemeRestoration>::const_iterator Found =
	std::ranges::lower_bound(LexemeRestorations, End, std::less<uint32_t>(), &LexemeRestoration::End);
	// 見付けた範囲の返戻
	return Found != LexemeRestorations.end() && Found->End == End && Found->IsSplitReading ? &*Found : nullptr;
}

/**
 * 両方の文法で読みの分かれる範囲を持つかの判定関数（整形仕様 3.1）
 * デコードデータの数 R，構文の中のデコードデータの数 K に対し O(log R + K)
 * @param Start 構文の始まり
 * @param End 構文の終わり
 * @return 読みの分かれる範囲が構文の中に在れば `true`
 */
bool ParsedTree::HasSplitReadingIn(const uint32_t Start, const uint32_t End) const {
	const std::vector<LexemeRestoration>::const_iterator First =
	std::ranges::lower_bound(LexemeRestorations, Start, std::less<uint32_t>(), &LexemeRestoration::Start);
	// 構文の中の範囲の有無の返戻
	return std::any_of(
		First,
		std::ranges::lower_bound(First, LexemeRestorations.end(), End, std::less<uint32_t>(), &LexemeRestoration::Start),
		[](const LexemeRestoration &Restoration) -> bool {
			// 読みの分かれる範囲かの返戻
			return Restoration.IsSplitReading;
		}
	);
}

/**
 * 解析用に置き換えたトークンの記録関数
 * デコードデータ数 R に対し O(R)
 * @param Start 置換後のトークンの始まり
 * @param End 置換後のトークンの終わり
 * @param Original 原文のテキスト
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
void ParsedTree::AddLexemeRestoration(const uint32_t Start, const uint32_t End, std::string Original) {
	// 前進する走査位置
	const std::vector<LexemeRestoration>::const_iterator Pos =
	std::ranges::upper_bound(LexemeRestorations, Start, std::less<uint32_t>(), &LexemeRestoration::Start);
	LexemeRestorations.insert(Pos, {Start, End, std::move(Original)});
	// 終了
	return;
}

/**
 * 世代の共有メモリーを名前の表へ渡す生成関数
 * O(1), 要素は初回の登録で確保する
 * @param Storage 表の破棄迄生存する世代の共有メモリー
 */
ParsedTree::NamespaceBindings::NamespaceBindings(std::pmr::memory_resource *const Storage) : Routes(Storage),
UnknownRoutes(Storage),
NameResults(Storage),
Names(Storage),
Members(Storage),
Children(Storage),
UnknownImports(Storage),
UnknownEnumerators(Storage) {}

/**
 * 受理の区分の取得関数
 * O(1)
 * @return 継続，見送又は失敗
 */
ParseDecision ParsedTree::GetParseDecision() const {
	// 記録済の区分の返戻
	return Decision;
}

/**
 * 受理しない理由の取得関数
 * O(1)
 * @return 見送又は失敗の理由
 */
FailureReason ParsedTree::GetParseFailure() const {
	// 記録済の理由の返戻
	return Failure;
}

/**
 * 入力エラーと未識別構文の区分の取得関数
 * O(1)
 * @return 受理時に記録した破損の原因の区分
 */
ParseIssue ParsedTree::GetParseIssue() const {
	// 破損の原因の区分の返戻
	return Issue;
}

/**
 * 準備と修復を戻した破損位置の取得関数
 * 準備の編集数 P，修復の組数 E と１組の編集数 M に対し O(P + E log(M + 1))
 * @return 最初の破損位置（破損又は位置情報が無ければ空）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
std::optional<uint32_t> ParsedTree::GetIssueOffset() const {
	// 修復前の破損位置又は位置不在の返戻
	return IssueOffset ? std::optional<uint32_t>(OffsetInInput(*IssueOffset)) : std::nullopt;
}

/**
 * 読違を修復しても残る入力の構文エラーの有無の取得関数
 * 束縛と文全体から確定した宣言の中のエラーだけを除き，未確定の式と其の他の破損は残す
 * 初回は宣言収集費用 C と訪問ノード数 N に対し O(C + N)，以後は O(1)
 * @return 修復した宣言の外に入力エラーが残れば `true`
 * @throws std::bad_alloc 束縛又は走査のメモリーを確保出来ない場合
 * @throws std::length_error 束縛又は走査の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParsedTree::HasOriginalInputError() const {
	// 正常入力又は処理を続けない入力の既存の分類の返戻
	if(!Grammar || !HasInputError || Decision != ParseDecision::Continue) return HasInputError;
	// 宣言の読違を修復しない文法の既存の分類の返戻
	if(!GetProfile().GetProjectionChecks(GetTemplateSymbols().Binary).CanReadTemplateDecl) return true;
	if(!HasUnrepairedInputError) {
		CollectDeclaredNames();
		bool IsBroken = false;
		WalkChildrenCursor(
			GetRoot(),
			[&](const TSNode Node) -> bool {
				// 修復した宣言又は破損確定後の子へは降りない事の返戻
				if(IsBroken || TemplateDecls.contains(Node.id)) return false;
				IsBroken = Is(Node, Core::Role::Error) || ts_node_is_missing(Node);
				// 確定した宣言の外のエラーを保つ事の返戻
				return !IsBroken;
			}
		);
		HasUnrepairedInputError = IsBroken;
	}
	// 同じ世代で１度だけ確定した結果の返戻
	return *HasUnrepairedInputError;
}

/**
 * 受理の結果の記録関数
 * O(1)
 * @param NewDecision 継続，見送又は失敗
 * @param Reason 見送又は失敗の理由
 * @param HasSyntaxError 構文エラーを含むか
 * @param HasProtectedError 外側の単位で保護する入力エラーを確定済か
 */
void ParsedTree::SetParseDecision(
	const ParseDecision NewDecision,
	const FailureReason Reason,
	const bool HasSyntaxError,
	const bool HasProtectedError
) {
	// 受理の結果の記録
	Decision = NewDecision;
	Failure = Reason;
	HasInputError = HasSyntaxError;
	HasUnrepairedInputError = HasProtectedError ? std::optional<bool>(true) : std::nullopt;
	// 終了
	return;
}

/**
 * 編集後の最初の読取で解析する試行の生成関数
 * O(1)
 * @param Profile 解析に用いる文法
 * @param Text 編集前のソース文字列
 * @return 本文を解析せず，パーサーだけを準備した試行
 * @throws std::length_error 原文がパーサーの位置の範囲を超える場合
 * @throws std::bad_alloc パーサーのメモリーを確保出来ない場合
 */
ParsedTree ParsedTree::CreateUnparsed(const GrammarProfile &Profile, std::string Text) {
	// ３２ビット位置に収まらないソースのパーサー生成前の拒否
	if(Text.size() > std::numeric_limits<uint32_t>::max()) throw std::length_error("source exceeds the parser's position range");
	ParsedTree Result;
	static_cast<std::string &>(Result) = std::move(Text);
	Result.Grammar = &Profile;
	Result.Syntax.Parser.emplace();
	Result.Syntax.IsDirty = Result.Syntax.Parser->CanSetGrammar(Profile.GetLang().GetTreeSitterLang());
	// 編集後の本文で解析を始める試行の返戻
	return Result;
}

/**
 * 確定した文法でソースを直ちに解析するコンストラクター
 * 原文長 B と解析費用 P に対し O(B + P)
 * @param Profile 解析に用いる文法
 * @param Text ソース文字列
 * @param DataStart パーサーから除く逐語データの開始位置
 * @throws std::length_error 原文がパーサーの位置の範囲を超える場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
ParsedTree::ParsedTree(const GrammarProfile &Profile, std::string Text, const size_t DataStart) :
ParsedTree(CreateUnparsed(Profile, std::move(Text))) {
	// 解析の対象範囲の設定
	HaltedData = DataStart;
	// 文法と実行時ライブラリーが非互換で未解析の儘とする場合の終了
	if(!Syntax.IsDirty) return;
	ReplaceTree(
		Syntax.Parser->Parse(std::string_view(data(), HaltedData == std::string::npos ? size() : HaltedData), Syntax.IsParseExpired)
	);
	// 終了
	return;
}
