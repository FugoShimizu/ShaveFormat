#pragma once

#include "FormatLimitExceeded.hpp"
#include "Lang.hpp"
#include "ParserAllocator.hpp"
#include "SyntaxParser.hpp"
#include "../Core/CommentRepository.hpp"
#include "../Core/SyntaxModel.hpp"
#include <tree_sitter/api.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Core {
	class SourceProjector;
} // namespace Core

// 投影の前に参照する文法と読取の定義
class GrammarProfile;

struct AutomaticTerminatorReading;
struct ReadingRules;

enum class BoolNameSource : uint8_t; // 読取規則が定義する真偽値名の判定の供給元

// 解析用の入力の記録と受理の区分
// パーサーの読違を避ける為に解析用の入力から退避したコメント（所属と配置はコメント経路が決める，整形仕様 5.2，8.5）
struct EscapedComment {
	uint32_t Pos; // 退避した位置（現在の本文の位置で，所属する構文の端）
	std::string Text; // コメントのテキスト
	CommentKind Kind; // 原文での種類
	std::optional<std::pair<uint32_t, uint32_t>> InputRange = std::nullopt; // 退避前の入力上のコメント範囲（所属の位置とは別に保つ）
	bool IsTokenJoint = false; // 前後へ区切の空白を挟まずに置くか（地の文の間のコメントタグ，整形仕様 8.6）
	std::optional<uint32_t> Placed = std::nullopt; // 解析用の本文にコメントとして残した物の位置（コメント経路は其処のコメントとして扱う）
	size_t LeadingTabCount = 0; // 行末の物の前置区切の水平タブの数（整形仕様 8.1.1）
	bool ShouldShareEnclosure = false; // 論理行毎の囲みへ分けずに１つの囲みで置くか（行に独りの時だけ直後の改行を除く読みのコメントタグ，整形仕様 3.1，8.5.2）
};

// 解析用の修復が本文へ加えた編集（位置を修復前の本文へ戻す為に，適用前と適用後の範囲を持つ）
struct AppliedEdit {
	uint32_t Start; // 適用前の本文の始まり
	uint32_t End; // 適用前の本文の終わり
	uint32_t NewStart; // 適用後の本文の始まり
	uint32_t NewEnd; // 適用後の本文の終わり
};

using AppliedEditBatches = std::vector<std::vector<AppliedEdit>>; // 適用順の編集の組

// 本文の位置を編集前の位置へ戻す対応の区間（次の区間の始まり迄を占める）
struct OffsetPiece {
	uint32_t Begin = 0; // 本文の始まり
	uint32_t Origin = 0; // 始まりに対応する編集前の位置
	bool IsFixed = false; // 区間の全ての位置を `Origin` へ戻すか（始まりからの距離を足さない）
};

// 解析用に別のテキストへ置き換えたトークンのデコードデータ
// 置換後のトークンの範囲
struct LexemeRestoration {
	uint32_t Start;
	uint32_t End;
	std::string Original; // 原文のテキスト
	bool HasKindRestoration = true; // テキストだけでなくトークンの種類も戻す置換か
	bool IsIdentifier = false; // 元の綴りを演算子でなく識別子として戻すか
	bool HasMacroBinding = false; // 保護した本文にマクロ置換が介在し得るか
	bool IsMacroAttribute = false; // 解析用の属性全体を元の修飾語へ戻すか
	bool IsSplitReading = false; // 両方の文法で読めてトークンの列が異なり，行コメントで終わる原文の範囲を表す解析用の葉又は空白か，一方の読みだけで後の改行が文を終える語か
	bool IsSplitStmtEnd = false; // 読みの分かれる範囲の内，行コメントで終わらず，一方の読みだけが其処で文を終える物か
	bool IsUnclosedLine = false; // 行を跨げない閉じないリテラルの，開きから行の終わり迄を表す解析用のリテラルか
	bool IsUnclosedTail = false; // 閉じないコメントの，開きから本文の終わり迄を表す解析用の行コメントか
	bool IsTemplateBoundary = false; // テンプレートの地の文と其の両側のタグの区切を表す解析用の語か
	bool HasBrokenTemplateCode = false; // テンプレートの境界の後のタグの内容が改行を持つか
	bool IsTemplateLineFixed = false; // テンプレートの境界の後のタグの内容の改行の有無が出力本文を変えるか
	bool IsTemplateOpenless = false; // テンプレートの境界が後にコードのタグを開かないか（コメントタグの前の地の文）
	bool IsTemplateLineTail = false; // テンプレートの境界が前のコードと同じ行に続くコメントから始まるか（行の終わり迄が原文の儘の行末コメント）
	bool IsTemplateSilent = false; // テンプレートの境界が出力の文と逐語のコードを持たず，前後のタグを区切るだけか
	bool IsSettledEnd = false; // 使用位置で確定した置換列が終端で終わるマクロの項目へ補った，解析用の終端か
	bool HasMisreadEnd = false; // エラーが文末の区切を取り込み，終わりを誤って読んだ宣言を表す解析用のコメントか
	bool IsLineBound = false; // 行の中の位置が元の綴りの読みを決め，前後の間隙の改行の有無を保つ範囲を表す解析用の値か
	uint32_t TemplateSpan = 0; // テンプレートの境界が表す原文の長さ（除くコメントタグを含む）
	std::vector<std::pair<uint32_t, uint32_t>> MacroUses{}; // １つの綴りへ纏めた空の使用の範囲（元のテキストの先頭から）
};

enum class ParseIssue : uint8_t {None, InputSyntax, UnrecognizedSyntax, SplitReading}; // 入力エラーが確定した破損，未識別構文と，処理系で読みが分かれる継続又は整形した結果で終わりが変わる埋込内容の保護（入力の構文と言語のバージョンにエラーが無い）の区分
enum class ParseDecision : uint8_t {Continue, Fail, Skip}; // 入力の適応と受理の区分（継続・見送・失敗）

// 木の世代で１度読む直接子の構文情報
struct ParsedChild {
	TSNode Node; // 子のノード
	TSFieldId Field; // 親の中のフィールド
	TSSymbol Symbol; // 記号別の固定定義のキー
	uint32_t Relation; // 同じ木の親子表の記録番号
	uint64_t Fields; // 最内と隠れた外側のフィールドの役割
	uint32_t End; // 同じ木での終了バイト
	bool IsNamed; // 名前付の構文か
	bool IsMissing; // 必須トークンの欠落か
	bool HasError; // 子孫を含むエラーの有無
	bool IsProtectedError; // 方言のエラーを含み，全体を保持する最小の構文単位か

	/**
	 * ノードに保持した開始バイトの取得関数
	 * O(1)
	 * @return 同じ木での開始バイト
	 */
	inline uint32_t GetStart() const {
		// パーサーのノードに含まれる開始位置の返戻
		return ts_node_start_byte(Node);
	}
};

// 解析用の本文と構文木を所有し，受理の判定を併せて持つ解析結果（整形仕様 4.3 の `ParsedTree`）
class ParsedTree : public std::string {
private:

	// 解析状態へのアクセス権限
	friend struct TextEdit; // 編集で保護した演算子連鎖の範囲も移動する為，位置の控えへ触れる
	friend class ParseAdapter; // 入力の適応は解析用のマーカーと其の控えを本文と共に更新する為，内側の状態へ触れる
	friend class SyntaxParser; // 受理の判定だけが解析結果の区分を記録する
	friend struct ParsedTreeAccess; // フィールドの補完とコメントの共通走査の結果を検査から照合する
	friend class Core::SourceProjector; // 原文を変更せず投影用のフィールドを確定し，コメントの範囲・種類と解析用の控えを読む為，内側の状態へ触れる

	// 本文の差替は `Assign` だけを通す（直接書き換えると構文木の世代と本文がずれる為，継いだ変更操作を型の段階で閉じる）
	using std::string::append;
	using std::string::assign;
	using std::string::clear;
	using std::string::erase;
	using std::string::insert;
	using std::string::pop_back;
	using std::string::push_back;
	using std::string::replace;
	using std::string::resize;
	using std::string::operator+=;

	// マクロと真偽値名の読取の区分
	using BoolNameSource = ::BoolNameSource; // 読取規則と共有する真偽値名の判定の供給元

	// 束縛の型の前方宣言
	struct NameBinding;

	using BindingMemo = std::map<std::pair<uint32_t, std::string_view>, const NameBinding *>; // 照会位置と名前毎の，事実に使える最寄の束縛（無ければ空）の控え
	using TypeUseMap = std::map<std::string, std::vector<std::pair<uint32_t, uint32_t>>, std::less<>>; // 宣言の型の位置に在る名前毎の，宣言の始まりと有効範囲の終わり

	enum class MacroProp : uint8_t {Declarator = 1, Unsettled = 2, Stmt = 4, Symbol = 8, Else = 16}; // 宣言子に為り得る // 後のインクルードが定義し直し得て，前後のトークンとの結合が定まらない // 文を始めるか終える // 括弧の外に記号を持つ // 前の文の分岐へ続く `else` で始まる // マクロの展開の性質（独立したビット）
	enum class MacroState {Undefined, Cancelled, Defined, Unknown}; // 前処理で確定する名前の状態
	enum class MacroFlow : uint8_t {Tokens, Inner, Param, Result, Arg, Next, Splice, Near}; // マクロの展開で値の流れる辺（括弧の中の綴り，呼出の実引数の綴り，代入する仮引数，展開の結果，呼出先の仮引数への実引数，同じ呼出の次の項，並べる可変長の実引数，並ぶ値の中の実引数）
	enum class MacroForm : uint8_t {Name, Call, Adjacent}; // 解析する値（呼び出さない名前，実引数列を伴う呼出，並ぶ値を実引数列とし得る呼出）

	enum class MacroTrait : uint16_t {
		Comma = 1, // 展開の後に区切のカンマを持つ
		Split = 2, // 番号の定まらない区切のカンマを持つ
		Opening = 4, // 開括弧で始まる
		Blank = 8, // 空に為り得る
		Unclosed = 16, // 閉じない開括弧を持つ
		Enclosing = 32, // 閉じない開括弧を代入で受け取る
		Solid = 64, // 空に為らない
		Grouped = 128, // 括弧の列を持つ
		Else = 256 // 展開の先頭に `else` が現れ得る
	}; // マクロの値の形

	enum class MacroUse : uint8_t {
		Stringized = 1, // 文字列化
		Pasted = 2, // 連結
		Half = 4, // 連結で作る名前の一部
		Result = 8, // 呼出名又は展開の結果に現れる綴り
		Comma = 16, // 直前のカンマの文字列化
		Deep = 32, // 値の括弧の中にも及ぶ連結
		Span = 64, // 並べた値の全体の文字列化に依る，直前のカンマの文字列化
		Exposed = 128 // 展開の結果の括弧の外
	}; // マクロの値の観測

	// 式と読まれた括弧付宣言の確定した構成（名前の登録と中核への投影が共有する）
	struct DeclaratorPart {
		TSNode Node{}; // 宣言子へ読み直す入力の部品
		Core::Role Shape = Core::Role::Identifier; // 部品の宣言子の種別
	};

	// 中置の字の規則と評価が及ぶ位置の事実（親から子へ継承し，呼出・補間・値の始まりで決め直す）
	struct SpacedInfixReach {
		bool IsInScope: 1 = false; // 中置の字の規則が及ぶ位置か
		bool IsInCssValue: 1 = false; // 実引数を CSS の値として読む特別な関数の中か
		bool IsArgList: 1 = false; // 呼出の実引数の並び自身か
		bool IsInPrelude: 1 = false; // アット規則・インポートの本体より前の内側か
		bool DoesObserveVal: 1 = false; // 値のトークンの綴り自体が実行時に観測される宣言自身か
		bool IsInObservedVal: 1 = false; // トークンの綴りの儘観測される値の内側か
		bool IsInRawVal: 1 = false; // 演算を評価せず，成分の綴りの儘出力する値又は前置部の内側か
	};

	// 原文順のコメントの範囲と，其の前後の並びから決まる状態（コメントの種類の判定を鎖の走査無で引く為，木の世代毎に１度作る）
	struct CommentSpan {
		uint32_t Start; // コメントの始まり
		uint32_t End; // 末尾の改行を除いた終わり
		uint32_t RunEnd; // 後の空白と，空白だけを挟んで続くコメントを飛ばした位置（所属の判定に使う）
		uint32_t LineEnd; // `RunEnd` から更に解析用に補った改行と，其の後の同じ行のコメントを飛ばした位置（行末の判定に使う）
		uint32_t JointStart; // 空白を挟まずに並ぶコメントの最初の物の始まり
		uint32_t JointEnd; // 空白を挟まずに並ぶコメントの最後の物の終わり
		bool IsLineHead; // 行の前が行頭か，同じ行の前のコメントだけか
		std::optional<CommentKind> Kind = std::nullopt; // 解析用の本文へ移したコメントの，記録した種類（移して居ない物は空）
	};

	// ノードと隙間のコメントを同じ世代の１度の走査で収集した事実
	struct CommentFacts {
		// 収集したコメントの範囲
		struct Range {
			uint32_t Start; // 本文の始まり
			uint32_t End; // 本文の終わり
			uint32_t At; // 本体内かを判断する位置（コメントノードは其の始まり）
			TSNode GapHost{}; // 本体の終わりで切る隙間のコメントを直に囲むノード（隙間の物でなければ空）
		};

		// 同じ世代で共有するコメントの表
		std::pmr::monotonic_buffer_resource Storage; // 此の世代のコメントの表の共有メモリー
		std::pmr::vector<Range> Ranges{&Storage}; // ノード・マクロ・隙間のコメントの範囲
		std::pmr::vector<TSNode> Nodes{&Storage}; // 原文順のコメントノード
		std::pmr::unordered_set<const void *> Parents{std::pmr::polymorphic_allocator<const void *>(&Storage)}; // コメントノードを子孫に持つ祖先（`&Storage` は要素の型へ変換される為にアロケーターを明示）
		std::pmr::unordered_map<const void *, TSNode> Following{&Storage}; // 同親の後続の名前付非コメント子（無ければ空）
	};

	// 構文木の削除子（解放を所有者へ任せ，ムーブ・破棄を既定の物にし，解放の本体を全ての翻訳単位へ見せて所有者の破棄の展開を翻訳単位毎に変えない）
	struct TreeDeleter {
		/**
		 * 構文木解放関数
		 * 解放対象の構文木のノード数 V に対し O(V)
		 * @param Target 解放する構文木
		 */
		inline void operator()(TSTree *const Target) const {
			// 所有構文木の解放
			ts_tree_delete(Target);
			// 終了
			return;
		}
	};

	// 括弧付宣言子の導入名と初期化子の部品
	struct DeclaratorItem {
		TSNode Expr{}; // 初期化子を含む要素の全体
		TSNode Root{}; // 初期化子を除いた宣言子
		TSNode Name{}; // 導入名
		TSNode Val{}; // 初期化子（無ければ無）
		std::vector<DeclaratorPart> Parts{}; // 外側からの宣言子の部品
	};

	// 親と，世代の子の列の直接の範囲
	struct NodeRelation {
		uint32_t Parent = std::numeric_limits<uint32_t>::max(); // 直接親の記録番号（根は番兵）
		uint32_t Begin = 0; // 子の列の先頭
		uint32_t Count = 0; // 直接の子の数
		uint32_t Slot = 0; // 親の子列内での此のノードの格納先
		uint32_t FieldsBegin = 0; // フィールド毎の最初の子の格納先
		uint16_t FieldsCount = 0; // 記録した非空のフィールド数（文法のフィールド番号の種類数以下）
		bool HasFieldsReady: 1; // 隠れた外側のフィールドを補完済か
		bool HasInnerFields: 1; // カーソルの最内のフィールドを持つ直接子が在るか
		bool HasNameWork: 1; // 宣言又は所属の収集を要するノードを部分木に含むか
		uint32_t FirstNamedSlot = std::numeric_limits<uint32_t>::max(); // 名前付の最初の直接子の格納先（無ければ番兵）

		// 直接子の記録の構築
		NodeRelation(const uint32_t Parent, const uint32_t Begin, const uint32_t Count, const uint32_t Slot = 0) noexcept; // 直接子の範囲の記録の生成関数
		NodeRelation() noexcept; // 空の記録の生成関数
	};

	// 識別子の平坦なインデックスと前順の記録（削除・再ハッシュは世代内で行わない）
	struct ParentTable {
		std::vector<uint32_t> Slots; // 子の格納先＋１（根は０，空は番兵），使用率は２分の１以下
		std::vector<NodeRelation> Records; // 前順の番号で読む親と子の範囲
		const void *RootId = nullptr; // 子列に属さない根の識別子
		std::span<const ParsedChild> Children; // 記録済の子が保持する識別子の参照先
		static size_t GetHash(const void *const Id); // 解析ノードの識別子を分散するハッシュの計算関数
		size_t GetSlot(const void *const Id) const; // 識別子又は空のスロットの探索関数
		const NodeRelation *Find(const void *const Id) const; // 記録の読取専用の取得関数
		NodeRelation *Find(const void *const Id); // 構築中の記録の取得関数
		void Reserve(const size_t Count); // 世代のノード数に合わせた２列の確保関数
		size_t Add(const void *const Id, const NodeRelation Record); // 前順の記録とインデックスの追加関数
	};

	// フィールドの最初の子は，既存の記録か異なる解析文脈を持つノードだけの列を引く
	struct FieldChild {
		TSFieldId Field; // 文法のフィールド
		bool IsStored; // 親子表と同じ解析文脈か
		uint32_t Index; // 親子表又は別の文脈の列の位置
	};

	// 木の世代に属する親・子・トークン・許容エラーの表（列の伸長では旧領域を解放する）
	struct NodeRelations {
		std::unique_ptr<TSTree, TreeDeleter> Directives; // 並びの子を選ぶ条件の構文木
		std::pmr::monotonic_buffer_resource Storage; // 許容エラーの集合の要素とバケットの共有メモリー
		std::vector<uint32_t> LeafEnds; // 終端の昇順に並ぶ長さの在る葉の子列内の位置
		ParentTable Parents; // 直接親の前順の記録と識別子の平坦なインデックス
		std::vector<uint32_t> DirectiveParts; // 見出の終端を照合する前処理の部品の前順の記録番号
		ParsedChild Root{}; // 子列に属さない根の同じ形式の記録
		std::unique_ptr<ParsedChild[]> ChildData; // 木のノード数で１度だけ確保する直接子の所有権
		std::span<ParsedChild> Children; // 親毎の直接子（原文順，所有する列の記録済の範囲）
		std::vector<std::pair<TSFieldId, uint64_t>> SemanticFields; // 意味を持つ文法のフィールドと役割
		std::vector<FieldChild> FirstFields; // 親毎のフィールドの最初の子の番号（フィールド順）
		std::vector<TSNode> FieldNodes; // 親子表と異なる解析文脈を持つフィールドの子だけの保持
		std::vector<uint32_t> DeclCandidates; // 原文順の曖昧な宣言・括弧付宣言と，型引数を伴う関数・修飾名の前の型と読んだ式・型引数に置いた式（二項式・条件式・代入）・型の変換・大きさの測定の記録番号
		std::vector<uint32_t> FunctionDeclarators; // 後置語の非マクロの事実を照会する関数の宣言子の前順の記録番号
		std::vector<uint32_t> FunctionDefCandidates; // 宣言子の成立を確認する関数の定義・変数の宣言・フィールドの前順の記録番号
		std::optional<TypeUseMap> TypeUses; // 宣言の型の位置に在る名前の表（同じ世代の最初の照会で収集する）
		std::optional<std::vector<uint32_t>> BraceMatches; // 実在する波括弧のトークンの対（同じ世代の最初の照会で収集する）
		std::optional<std::optional<uint32_t>> UnclosedComment; // コードの中の最初の閉じの無いコメントの開き（同じ世代の最初の照会で求める）
		bool HasPrefixTypeCandidates = false; // 前置型の読直を始めるトークンが在るか
		bool HasFunctionDefFacts = false; // 同じ木と前処理から定義の成立条件を収集済か
		std::vector<uint32_t> MacroHeaders; // 関数と型の見出を区別出来ないマクロの使用の開始位置（原文順）
		std::vector<std::pair<uint32_t, uint32_t>> MalformedFunctionDefs; // 関数の宣言子を確認出来ない定義と，名前に為り得ない語を宣言子の名前と読んだ宣言の範囲（前順）
		std::optional<uint32_t> MalformedFunctionDef; // 不正な関数定義の最初の位置
		std::optional<uint32_t> UncertainFunctionDef; // 前処理が未確定の関数定義の最初の位置
		std::vector<uint32_t> SoftKeywordCandidates; // 型の別名の文と読まれた最外の候補の記録番号
		std::optional<uint32_t> EmptyBlock; // 最初の幅０のインデントの本体
		std::optional<uint32_t> ArrowOperand; // 最初の括弧無のアロー関数の被演算子
		std::optional<uint32_t> ContinuationComment; // 最初の行継続の直後のコメント
		std::optional<uint32_t> RejectedTerminator; // 自動の文終端が構文の内部へ入る最初の位置
		std::optional<uint32_t> UnterminatedFollower; // 前の完結した文・宣言との間に文終端を持たない最初の文・宣言の始まり
		std::vector<std::pair<uint32_t, uint32_t>> UnterminatedRuns; // 間に文終端を持たずに続く文・宣言の並びの範囲
		std::optional<uint32_t> RejectedSpace; // 最初の処理系が拒むトークン間の空白
		std::optional<uint32_t> ExtraRootVal; // 単一の値を要求する文法の２個目の値
		std::optional<uint32_t> RejectedVal; // 最初の読取規則が拒む値・構文の位置
		std::vector<uint32_t> RejectedVals; // 読取規則が拒む値・構文の開始位置
		std::vector<std::pair<uint32_t, uint32_t>> UnboundPrefixes; // 文の並びで対象を持たずに空の文へ続く前置属性の範囲
		int OpenDepth = 0; // エラーを持つ木の根を除く括弧の開閉数の差
		std::vector<size_t> AdmissionLeaves; // 文の改行判定で使う原文順の葉の格納先
		std::vector<bool> HasMacroSubtree; // 子の格納先毎の前処理の状態を持つ部分木か（前処理の言語だけ）
		bool HasMacroCandidates = false; // 前処理の状態を変更するノードが在るか
		bool HasUnreadLeaves = false; // 読めない入力として扱う葉（幅０の名前・演算子の被演算子のフィールドと文の位置の記号のトークン）が在るか
		std::pmr::unordered_set<uint32_t> UnreadOperands{&Storage}; // 演算子の被演算子のフィールドと文の位置を占める記号のトークンの始まり（パーサーの読みを確かめれない葉）
		std::pmr::unordered_set<const void *> ModuleErrors{std::pmr::polymorphic_allocator<const void *>(&Storage)}; // 許容するモジュールのエラー（`&Storage` は要素の型へ変換される為にアロケーターを明示）
		std::pmr::unordered_set<const void *> DocTokens{std::pmr::polymorphic_allocator<const void *>(&Storage)}; // マクロのトークン列の中のドキュメントコメント（`&Storage` は要素の型へ変換される為にアロケーターを明示）
		std::unordered_map<const void *, uint32_t> ErrorEnds; // 後のコメントを外側の並びの子としたエラーの，最後のコードの終わり
		std::pmr::unordered_set<const void *> UrlValErrors{std::pmr::polymorphic_allocator<const void *>(&Storage)}; // 許容する URL の欠落（`&Storage` は要素の型へ変換される為にアロケーターを明示）
	};

	// 同じ本文と木の世代で共有する字句解析の範囲
	struct LexemeRanges {
		std::vector<std::pair<uint32_t, uint32_t>> Comments; // 原文順のコメントの範囲
		std::vector<std::pair<uint32_t, uint32_t>> Strings; // 閉じた順の文字列の範囲
	};

	// 本文に対応する構文木と其の控え（差替は `ReplaceTree` へ集約する）
	struct SyntaxState {
		std::optional<LexemeRanges> Lexemes; // 本文と木の差替で失効する字句解析の範囲
		TSNode CachedRoot{}; // ルートノードのキャッシュ
		bool HasCachedRoot = false; // ルートキャッシュ有効フラグ
		std::vector<CommentSpan> CommentSpans; // 原文順のコメントの範囲の表（コメントの種類の判定で二分探索する）
		std::unique_ptr<CommentFacts> Comments; // 移動後も共有メモリーのアドレスを保つ同じ世代のコメントの事実
		bool HasMacroStates = false; // 此の世代のマクロの状態を収集済か
		bool IsCollectingNames = false; // 位置順の束縛の収集中か
		bool HasNameBindings = false; // 此の世代の宣言と所属の位置インデックスを収集済か
		std::unique_ptr<NodeRelations> Relations; // 移動後も共有メモリーのアドレスを保つ表の所有権
		bool HasParents = false; // 直接親の表を作ったか
		bool HasCommentNodes = false; // コメントのノードの範囲を共有走査で収集済か
		bool HasCommentSpans = false; // コメントの位置表を作ったか
		std::optional<SyntaxParser> Parser; // 指定文法に依るパーサー（整形仕様 4.1）
		std::unique_ptr<TSTree, TreeDeleter> Tree; // 解析済構文木
		bool IsDirty = false; // 未反映編集の有無
		bool IsParseExpired = false; // 解析が時間の上限で打ち切られたか（言語の設定の失敗と区別する）
	};

	// 式と読まれた括弧付宣言の構成
	struct ParenthesizedDecl {
		TSNode Stmt{}; // 読み違えた式文
		TSNode Type{}; // 共有する型
		TSNode Call{}; // 型への呼出と読まれたラッパー（ポインター・参照で始まる場合は無）
		TSNode Args{}; // 型への呼出で最初の括弧付宣言子（ポインター・参照で始まる場合は無）
		std::vector<DeclaratorItem> Items{}; // 原文順の全宣言子
		std::vector<TSNode> Commas{}; // 原文順の区切
		std::vector<TSNode> Wrappers{}; // 宣言へ戻すカンマ式のラッパー
	};

	// 同じ文法で共有する修復先の記号
	struct TemplateSymbols {
		TSSymbol Arguments; // 型引数の並び
		TSSymbol Binary; // 読違を修復する文法の二項式
		TSSymbol Declaration; // 型付の宣言
		TSSymbol Identifier; // 宣言子の名前
		TSSymbol NamespaceName; // 修飾先の名前
		TSSymbol Qualified; // 修飾付の名前
		TSSymbol Template; // 型のテンプレートの適用
		TSSymbol TypeName; // 型名のトークン
	};

	// 束縛と山括弧の対応から確定した，型と宣言子の投影計画
	struct TemplatePart {
		TSSymbol Symbol; // 確定した型又はトークンの文法の記号
		uint32_t Start; // 原文の始まり
		uint32_t End; // 原文の終わり
		uint32_t Parent; // 投影の計画内の親（先行順，最初は最大値）
		uint64_t Fields; // 親の中のフィールド
		bool IsLeaf; // トークンとして本文を持つか
	};

	// 所有する名前と本文のビューを同じ値で引く為のハッシュ
	struct NameHash {
		using is_transparent = void; // 標準コンテナーの異種検索を有効にする型名

		size_t operator()(const std::string_view Name) const noexcept; // 名前のハッシュ算出関数
	};

	// 木の世代の名前を１度だけ所有し，本文と木の移動から寿命を分離する共有メモリー
	struct NameTexts {
		std::pmr::monotonic_buffer_resource Storage; // 文字列・集合の要素・バケットの共有メモリー
		std::pmr::unordered_set<std::pmr::string, NameHash, std::equal_to<>> Values{&Storage}; // 異なる綴り毎の所有名
	};

	// 使用位置で値と型を共通に解決する宣言の束縛
	struct NameBinding {
		uint32_t Pos; // 宣言の有効位置
		uint32_t End; // 有効範囲の終端
		bool IsType; // 型の名前か
		size_t Namespace; // クラス・列挙型又は名前空間の所属の識別番号
		bool IsKnown = true; // 区分を確定出来る束縛か
		bool IsNamespace = false; // 名前空間の名前か
		bool IsMember = false; // 所属の外から導入出来る宣言か
		size_t Target = std::string::npos; // 名前が指すクラス・列挙型又は名前空間の所属
		uint32_t Origin = 0; // 導入前の宣言位置（同じ宣言の複数の導入を区別しない）
		bool IsTemplate = false; // 型引数を受け得る型・値の宣言か
		bool IsConcept = false; // コンセプトの定義か
		bool IsUnresolvedParam = false; // 型制約と非型の仮引数の型を区別出来ないか
	};

	// 宣言位置順の束縛と，区間毎の有効範囲の終端の最大値
	struct NameIndex {
		std::pmr::vector<NameBinding> Bindings; // 同名の値と型の宣言（有効位置順）
		std::pmr::vector<uint32_t> MaxEnds; // 完全二分木の区間毎の終端の最大値
		size_t Capacity = 1; // 葉の数（２の冪）
		const NameBinding *Find(const uint32_t Use, uint32_t *const ValidUntil = nullptr) const; // 使用位置で有効な束縛の取得関数
		void Add(const NameBinding &Binding); // 宣言の追加と区間インデックスの更新関数

		explicit NameIndex(std::pmr::memory_resource *const Storage); // 区間の列を世代の共有メモリーへ置く生成関数
	};

	// 名前の解決結果と，其の参照元の所属・導入の階層・有効区間の終端
	struct NameResolution {
		const NameBinding *Binding = nullptr; // 世代内の束縛（無ければ無）
		size_t Scope = 0; // 束縛を取得した所属
		size_t Tier = 0; // 導入を比較する階層
		uint32_t End = std::numeric_limits<uint32_t>::max(); // 此の解決結果が変わり得る次の使用位置
	};

	// 名前の無い所属を飛ばす共有結果と，使用元で確定した最寄の束縛
	struct NameCache {
		using Results = std::map<uint32_t, NameResolution>; // 最初に解決した使用位置順の共有結果

		// 使用位置毎の名前の解決結果
		Results Inherited; // 外側で最初に名前を持つ所属
		Results Resolved; // 遮蔽・導入の競合を照合済の束縛
		static const NameResolution *Find(const Results &Table, const uint32_t Use); // 使用位置で共有出来る解決結果の取得関数
	};

	// 名前空間・クラス・列挙型の同一性と所属する宣言
	struct NamespaceBindings {
		mutable bool HasRoutes = false; // 導入経路の初回構築を終えたか
		mutable std::vector<NameBinding> PendingRoutes; // 未反映の導入経路だけ
		mutable std::unordered_map<size_t, std::map<uint32_t, uint32_t>> RouteWindows; // 導入先毎の被覆済の区間
		mutable std::vector<size_t> RouteUsers; // 此の所属へ達する構築済の経路の所有者
		mutable std::pmr::unordered_map<size_t, NameIndex> Routes; // 共有する導入先毎の有効範囲
		mutable NameIndex UnknownRoutes; // 未確定の導入先へ達する共有の有効範囲
		mutable std::pmr::unordered_map<std::string_view, NameCache> NameResults; // 名前と使用区間毎の解決結果
		size_t Parent = 0; // 外側の名前空間の識別番号
		size_t Depth = 0; // 所属のネストの深さ
		bool IsClass = false; // クラスの所属か
		bool IsEnum = false; // 列挙型の所属か
		bool HasEnumBody = false; // 列挙子を確定する本体を持つか
		bool IsUnresolved = false; // 限定名の所属を確定出来ない本体か
		bool HasInline = false; // 内側のインライン名前空間を暗黙に導入するか
		uint32_t Start = 0; // 完全なクラスのメンバーを解決する開始位置
		std::pmr::unordered_map<std::string_view, NameIndex> Names; // 名前毎の宣言インデックス
		std::pmr::unordered_map<std::string_view, NameIndex> Members; // 外側から導入する名前のインデックス
		std::pmr::unordered_map<std::string_view, size_t> Children; // 同名の内側の名前空間
		std::vector<NameBinding> Imports; // 導入位置・終端・導入先の所属
		NameIndex UnknownImports; // 導入先を確定出来ないディレクティブの有効範囲
		NameIndex UnknownEnumerators; // 導入名を確定出来ない列挙子の有効範囲

		explicit NamespaceBindings(std::pmr::memory_resource *const Storage); // 世代の共有メモリーを名前の表へ渡す生成関数
	};

	struct MacroBody;
	struct MacroBranches;

	// マクロの展開で値の流れる辺
	struct MacroArgFlow {
		uint32_t From; // 流れる元のノード
		uint32_t To; // 流れる先のノード
		MacroFlow Kind; // 流れる値の種類
		bool IsLeading; // 流れる先の最初のトークンに為り得るか
		bool IsCalled = false; // 直後の実引数列を伴って呼び出す値か（呼出先の名前は流れず，形だけが流れる）
		bool IsWhole = false; // 流れる先の値の全体か
		bool IsNested = false; // 流れる先の値の角括弧・波括弧の中か
		bool MayLead = false; // 先行する値が空なら先頭に為り得るか
	};

	// 呼出の実引数列の項
	struct MacroArg {
		uint32_t Node; // 値のノード
		uint32_t Number = 0; // 実引数の番号の下限
		uint32_t Optionals = 0; // 前に在る，可変長の実引数の有る時だけ現れるカンマの数
		uint32_t Splices = 0; // 前に並べた可変長の実引数の数
		bool IsSplice = false; // 可変長の実引数を並べる項か
		bool IsSolid = false; // 空に為らない項か
	};

	// 置換本体の中の呼出
	struct MacroInvocation {
		uint32_t Callee; // 呼出先の値のノード
		uint32_t Container; // 展開の結果の属するノード
		uint32_t Following = std::numeric_limits<uint32_t>::max(); // 展開の結果を呼出先とする次の値のノード（無ければ番兵）
		bool IsLeading = false; // 属するノードの最初のトークンか
		uint16_t Adjacent = 0; // 並ぶ値を実引数列とする時に，其の値の要る形（実引数列を伴う呼出は０）
		std::vector<MacroArg> Args{}; // 原文順の項
		bool IsNested = false; // 属するノードの値の角括弧・波括弧の中か
		bool MayLead = false; // 先行する値が空なら先頭に為り得るか
	};

	// 実引数又は展開の結果から，呼出先の解析へ渡す事実
	struct MacroValue {
		std::vector<const MacroBody *> Callees{}; // 呼出先に為り得る関数形式の定義（昇順，標準のアサーションは `nullptr`）
		uint16_t Traits = 0; // 値の形のビット
		std::span<const std::string_view> Words{}; // 原文の実引数に現れ得る名前と数値の綴り
		bool AddCallee(const MacroBody *const Callee); // 呼出先に為り得る定義の追加関数
	};

	// 値の括弧の外を先頭から読む時の，次のトークンの働きを決める状態
	struct MacroOperand {
		size_t End = 0; // 読み終えた綴りの終わり（複合の記号と数値の残りのトークンを読み飛ばす）
		uint32_t Depth = 0; // 開いて居る角括弧・波括弧（型引数の中では山括弧）の数
		bool HasToken = false; // トークンを読んだか
		bool HasOperand = false; // 直前のトークンで被演算子が終わるか
		bool IsGroup = false; // 其の被演算子が，呼出の実引数列でない括弧か
		bool IsText = false; // 其の被演算子が文字列か
		bool IsJoined = false; // 其の被演算子が次のトークンと連結するか
		bool IsWord = false; // 直前のトークンが語の演算子か
		bool IsCast = false; // 直前のトークンが，型引数を取る型変換の語か
		bool IsAngle = false; // 開いて居る括弧が型引数の山括弧か
		bool IsType = false; // 読んだトークンが，型の予約語と其のポインターだけか
		int8_t GetEndPrec() const; // 値の終わりで，後のトークンとの結合が定まるかの照会関数
		int8_t CloseGroup(const MacroOperand &Inner); // 閉じた括弧の，型変換の演算子としての優先順位の確定関数
	};

	// 置換本体の括弧の外の演算子
	struct MacroOperator {
		uint32_t Node; // 属する値のノード
		int8_t Prec; // 優先順位（前後のトークンとの結合を確定出来なければ番兵）
		bool IsOptional = false; // 可変長の実引数の有る時だけ現れるか
	};

	// 使用位置で確定した文字列化・連結の対象
	struct MacroArgUses {
		std::vector<uint8_t> Args; // 実引数毎の観測のビット
		MacroValue Name; // 呼出名だけの値
		MacroValue Result; // 呼出の展開の結果
		std::vector<std::string_view> Words; // 呼出名と展開の結果に現れ得る，定義の中の名前と数値の綴り
		bool HasPastedNames = false; // 連結で作る名前が，実引数の綴りに依り得るか
		bool HasOptionals = false; // 実引数の番号が，可変長の実引数の有無に依り得るか
		int8_t Prec = AtomPrec; // 展開の結果（呼び出さない名前は其の値）の括弧の外に現れる，定義の中の演算子と実引数を並べるカンマの最も弱い優先順位
		uint32_t Limit = std::numeric_limits<uint32_t>::max(); // 同じ入力事実を共有出来る区間の終わり（参照した名前の次の変更位置）
	};

	// 文字列化・連結する実引数を持つ原文の呼出
	struct MacroCall {
		std::vector<uint8_t> Args; // 実引数毎の観測のビット
		uint8_t Uses; // 全ての実引数の観測のビット
		uint32_t Close; // 閉括弧の位置
		std::vector<uint32_t> Commas; // 実引数を区切るカンマの位置（昇順）
		bool HasBodies = false; // 構文の規則で整える，文の並ぶ本体を持つ実引数が在るか
		bool IsPaired = true; // 中の角括弧と波括弧が，其れだけで対を成すか
	};

	// 置換本体の中の値の流れ
	struct BodyFlows {
		bool HasSplices = false; // 可変長の実引数を中の呼出の実引数列へ並べるか
		bool HasOptionals = false; // 可変長の実引数の有る時だけ現れるカンマの後の項を持つか
		uint32_t ArgNodes = 0; // 値の流れるノードの総数（仮引数，仮引数毎の其れ以後の全ての仮引数，展開の結果，本体の中の値の順）
		std::vector<MacroArgFlow> ArgFlows; // 本体の中の値の流れの辺
		std::vector<MacroInvocation> Calls; // 本体の中の呼出
		std::vector<std::pair<std::string_view, MacroArgFlow>> Names; // 本体の中の仮引数でない名前と，其の値の流れる先（元は使わない）
		std::vector<std::pair<uint32_t, uint16_t>> Traits; // 本体の綴りで決まる値の形
		std::vector<std::pair<uint32_t, std::string_view>> Words; // 本体の中の仮引数でない名前と数値の，属するノードと綴り
		std::vector<std::string_view> Halves; // 連結の演算子の両側の，仮引数でない綴り
		std::vector<uint32_t> Products; // 連結で作る名前のノード
		std::vector<MacroOperator> Operators; // 本体の中の値の，括弧の外の演算子
		std::vector<uint8_t> ParamUses; // 仮引数毎の，本体で直接文字列化・連結する観測のビット
		std::vector<bool> IsPlaced; // 仮引数毎の，値が本体の何れかへ流れるか
	};

	// 定義毎の直接の性質と，使用位置で解決する参照先
	struct MacroBody {
		mutable std::shared_ptr<const BodyFlows> Flows{}; // 本体の中の値の流れ（初めて辿る迄は `nullptr`）
		std::string Signature; // 仮引数と置換トークンの一致を判定する記録
		uint8_t Props = 0; // 本体から直接確定した性質
		bool IsFunctionLike = false; // 仮引数へ束縛する定義か
		uint32_t ParamCount = 0; // 仮引数の数
		uint32_t VariadicParam = std::numeric_limits<uint32_t>::max(); // 可変仮引数の番号
		TSNode Def{}; // 値の流れを読む定義（同じ世代の木のノード，合流した記録は空）
		std::vector<std::pair<std::string_view, uint8_t>> Refs; // 性質を引き継ぐ名前とビット
		std::vector<std::string_view> DeclNames; // 関数形式でない本体の，宣言の名前に為り得る名前（実引数列を伴う名前と，実引数列・角括弧の中の名前を除く）
		std::shared_ptr<MacroBranches> Branches{}; // 条件枝の合流で残る本体の列（合流した記録でなければ `nullptr`）
		size_t BranchCount = 0; // 列の先頭から此の記録に属する本体の数
	};

	// 条件枝の合流で残る本体の列（後の合流は末尾へ加え，前の記録は先頭からの数で自身の範囲を保つ）
	struct MacroBranches {
		std::vector<std::shared_ptr<const MacroBody>> Bodies; // 一致しない本体（加えた順）
		std::unordered_map<std::string_view, size_t> Indices; // 一致を判定する記録毎の番号
		void Add(const std::shared_ptr<const MacroBody> &Body); // 本体の追加関数
	};

	// 使用位置で照会するマクロの定義
	struct MacroDef {
		uint32_t Start; // 定義の位置
		uint32_t Epoch; // 未読のインクルードを区別する世代
		MacroState State; // 定義・未確定・未定義・取消済
		std::string_view Alias; // 単一トークンの置換本体（其の他は空）
		bool IsFunctionLike; // 関数形式か
		std::shared_ptr<const MacroBody> Body{}; // 使用位置の状態に属する置換本体
		MacroState InputState = MacroState::Undefined; // 入力の定義・取消と条件枝だけで決まる呼出の置換状態
		bool IsRedefinable = false; // 到達し得る枝の何れかで，未読のインクルード又は入力の外の定義が定義し得るか
	};

	// 使用位置の定義の展開を辿って確定した事実
	struct MacroFacts {
		uint32_t Start; // 事実を求めた使用位置
		uint32_t Limit; // 事実を共有出来る区間の終わり（辿った名前の次の変更位置）
		uint32_t Epoch; // 別名の辿った全ての記録に共通するインクルードの世代（異なる世代を含めば番兵）
		MacroState State; // 別名の先の状態
		const MacroBody *Body; // 別名の先の置換本体（無ければ `nullptr`）
		std::string_view Last; // 同じ展開の結果を持つ，別名の先の最後のマクロの名前（置換本体が無ければ空）
		bool IsFunctionLike; // 別名の先が関数形式か
		bool IsCyclic = false; // 別名が循環するか
		bool IsNameless = false; // 展開が宣言の名前を与えないか
		uint8_t Props = 0; // 展開の性質のビット
		std::optional<uint32_t> Origin{}; // 結合・宣言子の性質を決める，置換本体の在る全ての記録に共通するインクルードの世代（置換本体が無ければ空，異なる世代を含めば番兵）
	};

	// 置換本体のトークン（本文のテキストを参照する）
	struct MacroToken {
		std::string_view Text; // トークンの本文
		bool IsIdentifier; // 名前に為れるトークンか
		bool IsOpaque; // 引用領域か
		bool IsUnclosed = false; // 閉じの無い引用領域か
	};

	// 名前の所有メモリーと其のビューを使う全ての表を，同じ世代として移動・破棄する
	struct NameTables {
		NameTexts Texts; // 表より先に作り，表を破棄した後に解放する共有メモリー
		std::vector<NamespaceBindings> Bindings; // 値と型を共通に解決する所属毎の表
		NameIndex Regions{&Texts.Storage}; // 所属の領域の区間インデックス
		std::pmr::unordered_map<std::string_view, std::vector<size_t>> MemberOwners{&Texts.Storage}; // 名前を導入する所属
		bool HasUnknownImports = false; // 未確定の導入先を持つ関係が在るか
		std::pmr::unordered_map<std::string_view, std::vector<MacroDef>> MacroDefs{&Texts.Storage}; // 原文順の定義と別名
		std::vector<std::pair<uint32_t, uint32_t>> MacroEpochs; // 位置毎のインクルード世代
		uint32_t FirstModuleImport = std::numeric_limits<uint32_t>::max(); // 最初の名前付モジュールのインポートの終わり（無ければ上限値）
		std::unordered_map<std::string_view, std::map<std::pair<uint32_t, uint32_t>, MacroArgUses>> ArgUses; // 名前毎の，実引数の数（呼び出さない名前は番兵）と有効区間の開始で引く，実引数の値に依らない文字列化・連結の対象
		std::unordered_map<std::string_view, MacroFacts> Facts; // 名前毎の，展開を辿って確定した最後の事実
		std::unordered_map<uint32_t, MacroCall> Calls; // 開括弧の位置毎の，文字列化・連結する実引数を持つ呼出（外側の呼出の参照を，内側の呼出の追加で動かさない）
		std::unordered_set<uint32_t> ElseCalls; // 実引数の代入で `else` が先頭に現れ得る呼出の名前の位置
		std::unordered_map<uint32_t, int8_t> CallPrecs; // 開括弧の位置毎の，呼出の展開の結果の括弧の外に現れる演算子の最も弱い優先順位（現れない呼出は無い）
		std::map<uint32_t, uint32_t> CallRanges; // 呼出を読み終えた範囲の開始と終わり
		std::vector<std::string_view> PastableNames; // 連結で名前を作る定義が在る時の，全ての定義の名前（昇順，最初に使う時に集める）
		std::unordered_set<std::string_view> ElseParts; // 本体の連結の両側に在る，`else` の一部の綴り（最初に使う時に集める）
		bool HasElseParts = false; // `else` の一部の綴りを集めたか
		bool HasPastedNames = false; // 連結で名前を作る定義が在るか
	};

	// 先行順に合流した構文木の１ノード
	struct BranchNode {
		TSNode Node; // パーサーが読んだノード
		TSFieldId Field; // 親の中のフィールド
		uint32_t Count; // 合流後の子の数
	};

	// 同じ木を読む並列区間だけで，遅延構築を止める
	struct NameReadGuard {
		const bool HasOuterReader; // 入る前の並列照会の状態
		const ParsedTree &Src; // 読む木

		NameReadGuard &operator=(const NameReadGuard &) = delete; // 区間の所有権を代入しない

		explicit NameReadGuard(const ParsedTree &Src); // 名前の表を確定して読取専用の区間へ入る生成関数

		NameReadGuard(const NameReadGuard &) = delete; // 区間の所有権を複製しない

		~NameReadGuard(); // 合流又は例外の後に元の読取状態を戻す破棄関数
	};

	// 置換本体の値の優先順位の定数
	static constexpr int8_t AtomPrec = Core::RareSyntaxFacts::AtomPrec; // 括弧の外に演算子を持たない値の優先順位
	static constexpr int8_t PrefixPrec = 16; // 前置の演算子の優先順位
	static constexpr int8_t UnsettledPrec = -1; // 括弧の外での前後のトークンとの結合を確定出来ない値の番兵
	// 入力世代に従属する解析状態
	mutable SyntaxState Syntax; // 本文に従属する解析状態
	mutable std::array<std::vector<OffsetPiece>, 2> PreparationPieces; // 準備の全ての編集を合成した逆マッピング（字の始まりとしての位置と，直前の字の終わりとしての位置）
	mutable bool IsReadingNamesInParallel = false; // 共有木の並列照会中は遅延構築を行わない
	mutable std::vector<ParenthesizedDecl> ReboundDecls{}; // 入力の読違から確定した宣言
	mutable std::unordered_map<const void *, std::vector<TemplatePart>> TemplateDecls{}; // 同じ世代の束縛で確定した型引数付宣言
	mutable std::optional<bool> HasUnrepairedInputError; // 束縛で修復した宣言を除く入力エラーの共有結果
	mutable std::optional<Lang::SrcGoal> DecidedGoal; // 中身から決めた読みの目標（未確定なら無い，修復の前後で変えない）
	mutable std::optional<TemplateSymbols> TemplateKinds; // 木の世代で共有する修復先の文法の記号
	mutable std::unique_ptr<NameTables> NameData; // 宣言を読む時だけ作る世代の所有権（移動後もビューを保つ）
	mutable std::array<std::vector<std::pair<uint32_t, uint32_t>>, 2> BoolShadows; // 共通走査で確定する真偽値名の宣言位置と遮蔽の有効範囲（名前毎の半開区間）
	std::vector<std::pair<uint32_t, uint32_t>> ProtectedOperatorChains; // 結合を確定出来ない演算子連鎖と，両方の文法で読めて構造の異なる構文だけを逐語保持する範囲
	std::vector<uint32_t> UnwrappedOffsets; // 解析用の囲みで読みを直せず元の読みへ戻した位置（修復前の入力の位置，保護工程へ渡す）
	const GrammarProfile *Grammar = nullptr; // 解析に用いる文法の定義（言語の指定が無ければ無い）
	size_t HaltedData = std::string::npos; // 実行停止後の逐語データの開始位置（無ければ無い）
	std::vector<uint32_t> InsertedBreaks; // 解析用に補った文の区切（Kotlin の `;` と改行を含むブロックコメントの後の改行）の現在の本文位置（昇順）
	std::vector<std::pair<uint32_t, uint32_t>> SyntheticGroups; // 解析用に挿入した囲みの開きと閉じの現在の本文位置の組（開きの順）
	std::vector<LexemeRestoration> LexemeRestorations; // パーサーのトークン種別を直す為に置き換えたテキストのデコードデータ（始まりの順）
	std::vector<std::pair<uint32_t, uint32_t>> DirectiveLines; // 入力の走査で確定した前処理の見出の範囲（修復の始めに入力の位置へ移し，以後の編集で動かさない）
	AppliedEditBatches EditBatches; // 修復の編集の組（適用順，組の中は位置順で重ならない）
	std::vector<AppliedEdit> PreparationEdits; // テキストの準備から正規化した入力へ戻す対応（適用順）
	std::vector<EscapedComment> EscapedComments; // 解析用の入力から退避したコメント（位置は修復の編集に合わせて動かす）
	unsigned char AnalysisMark = '\0'; // 解析の為に原文へ置いたマーカー（C / C++ の連結指定と前処理リテラル，CSS のエスケープのバックスラッシュ，Ruby の埋込ドキュメント，置いて居なければ無い）
	// 独立したコードとして整形した HTML の埋込の出力（埋込の中身のノードで引く，整形仕様 5.6）
	std::unordered_map<const void *, std::shared_ptr<const Core::OwnedRegion>> OwnedRegions; // 独立して整形した子の所有領域（ノードの識別子で参照する）
	ParseDecision Decision = ParseDecision::Continue; // 受理の区分
	FailureReason Failure; // 受理しない理由
	bool HasInputError = false; // 受理した入力の構文エラーの有無
	ParseIssue Issue = ParseIssue::None; // 破損の原因の確度
	bool HasMissingBody = false; // 受理判定で確定した幅０の本体の有無
	std::optional<uint32_t> IssueOffset; // 最初の破損の修復後の本文位置
	// 読取定義と位置の共有操作
	static AutomaticTerminatorReading GetAutomaticTerminatorReading(const ReadingRules &Reading, const TSSymbol Symbol); // 自動の文終端の読取定義の取得関数
	static std::pair<size_t, unsigned char> BlankRef(const std::string_view Text, const size_t Pos); // 空白・タブへデコードされる数値文字参照の長さと其の文字の取得関数
	static uint32_t OffsetBeforeBatches(uint32_t Offset, const AppliedEditBatches &Batches, const bool IsEnd = false); // 適用前の本文位置への逆マッピング関数
	static void ComposeOffsets(std::vector<OffsetPiece> &Pieces, const std::span<const AppliedEdit> Batch, const bool IsEnd); // 前の編集迄の対応への次の編集の組の合成関数
	static std::span<const std::shared_ptr<const MacroBody>> GetMacroBranches(const std::shared_ptr<const MacroBody> &Body); // 条件枝で残る全ての置換本体の取得関数
	static void JoinMacroDef(const MacroDef &Other, MacroDef &Joined); // 条件枝で異なる定義の性質を合流する関数
	std::string_view StoreName(const std::string_view Name) const; // 世代内で所有した名前の共通ビューの取得関数
	BoolNameSource GetBoolNameSource() const; // 真偽値名の判定の供給元の取得関数
	const MacroDef *FindMacroDef(const std::string_view Name, const uint32_t Use, uint32_t *const Limit = nullptr) const; // 使用位置の入力のマクロの記録の取得関数
	MacroDef GetInputMacroDef(const std::string_view Name, const uint32_t Use, uint32_t *const Limit = nullptr) const; // インクルードの世代に依らないマクロ状態の取得関数
	bool CanHeaderHideName(std::string_view Name, const uint32_t Use) const; // 未読のヘッダー・モジュールが足す宣言で外側の束縛が隠され得るかの判定関数
	uint32_t GetMacroEpoch(const uint32_t Use) const; // 使用位置のインクルードの世代の取得関数
	MacroDef GetMacroDef(const std::string_view Name, const uint32_t Use) const; // 使用位置のマクロ状態の取得関数
	uint32_t GetBoolNameLimit(const uint32_t Use) const; // 真偽値名の束縛が変わり得る次の位置の取得関数
	bool IsAmbiguousDeclType(const TSNode Node, const TSNode Type) const; // 取得済の型から宣言と式の曖昧性を判定する関数
	MacroFacts GetMacroFacts(const std::string_view Name, const uint32_t Use) const; // 使用位置の定義の展開を辿って確定した事実の共有取得関数
	bool IsStandardAssertion(const std::string_view Name, const MacroDef &Def) const; // 標準ヘッダーのインクルードで導入し得る文字列化するアサーションへ解決するかの判定関数
	bool HasMacroProp(const std::string_view Name, const uint32_t Use, const MacroProp Prop) const; // 使用位置の定義と参照先が性質を持つかの判定関数
	bool HasElseLead(const std::string_view Text, const uint32_t Use) const; // マクロの名前と呼出の並ぶ綴りが `else` で始まり得るかの判定関数
	bool IsStmtPart(const std::string_view Name, const uint32_t Use) const; // 後に続く宣言・式の一部と確定するマクロの名前かの判定関数
	bool IsNamelessMacro(const std::string_view Name, const uint32_t Use) const; // 使用位置の定義の展開が宣言の名前を与えないかの判定関数
	bool ReadMacroToken(const std::string_view Text, size_t &Pos, MacroToken &Token) const; // コメントと引用領域を区分する次の１トークンの読取関数
	std::vector<MacroToken> TokenizeMacroBody(const std::string_view Body) const; // 置換本体のトークン化関数
	int8_t ReadMacroOperator(const std::string_view Text, const MacroToken &Token, MacroOperand &State) const; // 値の括弧の外の演算子の優先順位の読取関数
	int8_t GetMacroPrec(const std::string_view Name, const uint32_t Use) const; // 呼び出さない名前の展開の括弧の外に現れる演算子の優先順位の取得関数

	MacroArgUses TraceMacroCall(
		const uint32_t Use,
		const std::string_view Name,
		const MacroValue &Callee,
		const std::span<const MacroValue> Args,
		const MacroForm Form
	) const; // 呼出先と実引数の値から文字列化・連結する仮引数と展開の結果を求める関数

	const MacroArgUses *GetMacroArgUses(const std::string_view Name, const uint32_t Use, const uint32_t ArgCount) const; // 実引数の値に依らない文字列化・連結の対象の共有取得関数

	void CollectMacroUses(
		const TSNode Node,
		std::vector<std::pair<uint32_t, int8_t>> &ParenPrecs,
		std::vector<uint32_t> &DeclaratorUses,
		size_t &RestorationIdx
	) const; // 対象内の括弧へ現れるマクロの演算子と，宣言子マクロの使用位置の共通収集関数

	std::pair<uint32_t, uint32_t> GetCommentRangeOf(const TSNode Node) const; // コメントの本文の範囲の取得関数
	std::unordered_map<const void *, uint32_t> MoveErrorComments() const; // 最外のエラーの後のコメントを外側の並びの子とする為の収集関数

	template<bool HasBranches> void RecordRelations(const std::span<const BranchNode> Nodes) const; // 通常の木又は条件付の木の親子関係の収集関数

	void RecordNodeRelations() const; // 木の世代毎の親・子・記号・トークン末尾・許容するエラーの所属，値の受理・括弧の開閉数と真偽値名の遮蔽範囲の収集関数
	const ParsedChild &GetNodeAt(const size_t Relation) const; // 収集済の記録番号からノードの事実を読む関数
	const ParsedChild &GetInnermostAt(const uint32_t Pos) const; // 位置の字を含む最も内側のノードの事実を読む関数
	void PrepareChildFields(const TSNode Node, const size_t Relation = std::string::npos) const; // 所有スレッドで投影前に外側のフィールドと最初の子を確定する関数
	TSNode GetParentOf(const TSNode Node) const; // 根からの降下を繰り返さない直接親の取得関数
	TSSymbol GetProtectedLeadSymbol(const TSNode First, const uint32_t End, const bool IsOwnerOpened) const; // 保護本文の構造種別の取得関数
	void ReplaceTree(TSTree *const NewTree) const; // 構文木と其の控えの差替関数
	const std::vector<CommentSpan> &GetCommentSpans() const; // 原文順のコメントの範囲の表の取得関数（木の世代毎に１度だけ作る）
	std::optional<uint32_t> FindLineBreak(const uint32_t From, const uint32_t To) const; // コードの行を終える最初の改行の検索関数
	bool HasDisputedJsxLineEdges(const std::string_view Text) const; // 行端の扱いが TypeScript と Babel で分かれる JSX 本文かの判定関数
	size_t GetCommonNameScope(size_t Left, size_t Right) const; // ２つの所属の共通の外側の取得関数
	void BuildNameRoutes(const size_t Scope) const; // 導入関係の未反映の差分だけを共有区間へ纏める関数
	std::shared_ptr<const MacroBody> ReadMacroBody(const TSNode Node, const std::span<const MacroToken> Tokens) const; // 定義のトークンから性質と参照先を収集する関数
	const BodyFlows &GetBodyFlows(const MacroBody &Body) const; // 置換本体の中の値の流れの取得関数
	void CollectMacroStates() const; // 条件枝毎の前処理状態の収集関数
	void PrepareNameReads() const; // 並列区間が読む宣言と導入経路を所有スレッドで確定する関数

	const NameBinding *GetScopeBinding(
		const size_t Scope,
		const std::string_view Name,
		const uint32_t Use,
		const bool ShouldUseMembersOnly = false,
		size_t *const Tier = nullptr,
		uint32_t *const ValidUntil = nullptr
	) const; // 所属内の名前の解決関数（限定名はメンバーだけを対象とする）

	NameResolution GetInheritedBinding(
		const size_t Scope,
		const std::string_view Name,
		const uint32_t Use,
		const size_t Stop
	) const; // 名前の無い外側の所属を共有結果で飛ばす関数

	const NameBinding *GetNameBinding(const std::string_view Name, const uint32_t Use) const; // 使用位置で最寄の束縛の取得関数
	const TemplateSymbols &GetTemplateSymbols() const; // 修復先の文法の記号を１度だけ取得する関数
	size_t ResolveNameScope(std::string_view Name, const uint32_t Use) const; // 限定名が指す所属の解決関数
	uint32_t GetOuterTextEnd(const TSNode Node) const; // 地の文を持つ文法のノードの終了バイト取得関数
	const NameBinding *GetQualifiedNameBinding(const std::string_view Name, const uint32_t Use) const; // 修飾先を含む使用位置の束縛の取得関数
	bool IsDeclaredTemplateName(const std::string_view Name, const uint32_t Use) const; // 使用位置で有効な型のテンプレート名かの判定関数
	std::vector<TemplatePart> ReadTemplateDecl(const TSNode Node, TSNode &DeclaredName) const; // 型引数付宣言と導入名の確定関数
	const std::vector<TemplatePart> &GetTemplateDecl(const TSNode Node) const; // 使用位置の束縛から確定した宣言の共有関数
	bool IsToleratedModuleError(const TSNode Node) const; // Sass のモジュールの節に属する許容エラーかの判定関数
	bool IsToleratedCssUrlVal(const TSNode Node) const; // 逐語の URL 値に属する偽の欠落又は補間の誤読かの判定関数
	size_t GetVendorPrefixSize(const std::string_view Name) const; // 関数の名前の頭のベンダー接頭辞の長さの取得関数
	bool IsCalculationSafe(const TSNode Node) const; // 計算に安全な値かの判定関数
	std::string GetCallName(const TSNode Node) const; // 誤読で前に繋がった値・条件を除く関数の小文字の名前の取得関数
	SpacedInfixReach GetSpacedInfixReach(const TSNode Node, const SpacedInfixReach Parent) const; // 親の事実から求めるノードの中置の字の規則と評価の範囲の取得関数

	bool CanSeparateBySpace(
		const unsigned char Last,
		const std::string_view After,
		const SpacedInfixReach Reach,
		const bool IsBeforeInfix
	) const; // コメントの跡の融合する境界を空白１つで表せるかの判定関数

	TSNode GetSiblingBeforeImmediate(const TSNode Node) const; // 直前の兄弟ノード取得関数

	CommentKind ClassifyComment(
		const std::vector<CommentSpan> &Spans,
		const uint32_t Start,
		const uint32_t End,
		bool *const IsAtLineStart = nullptr,
		uint32_t *const AfterComments = nullptr
	) const; // コメントの種類の判定の共通関数

	uint32_t SkipInsertedBreaks(
		const std::vector<CommentSpan> &Spans,
		const uint32_t Pos,
		const std::vector<CommentSpan>::const_iterator From
	) const; // 解析用に補った改行と其の後の同じ行のコメントを飛ばした位置の取得関数

	void AddNameImport(const size_t Owner, const NameBinding &Import) const; // 導入辺の追加と影響する経路への差分の登録関数
	void Reparse() const; // 構文木の再解析関数

	template<typename Str> void AssignSrc(Str &&NewSrc, const std::span<const AppliedEdit> Batch); // 本文差替と未反映状態の共通更新関数

	// 入力と受理状態の更新
	void AttachTrailingData(const std::string_view Data); // 解析済の本文へ逐語データを付ける関数
	void HaltAt(const size_t Start); // 解析済の本文の位置から後を逐語データとして解析から除く関数

	void SetParseDecision(
		const ParseDecision NewDecision,
		const FailureReason Reason,
		const bool HasSyntaxError,
		const bool HasProtectedError = false
	); // 受理の結果の記録関数

	void Assign(std::string &&NewSrc, const std::span<const AppliedEdit> Batch); // ソース移動代入関数

	ParsedTree() = default; // 解析用の本文とパーサーを持たない生成関数

public:

	static ParsedTree CreateUnparsed(const GrammarProfile &Profile, std::string Text); // 編集後の最初の読取で解析する試行の生成関数
	// 収集済の構文と束縛の照会
	bool HasRecordedRelations() const noexcept; // 子列の収集を終えた現在の世代かの判定関数
	const ParsedChild *FindRecordedNode(const TSNode Node) const; // 収集済の世代のノードの取得関数（未収集・空・別の木なら無）
	TSSymbol GetSymbol(const TSNode Node) const; // ノードの記号の取得関数
	bool IsNamed(const TSNode Node) const; // パーサーの名前付フラグの取得関数
	bool IsMissing(const TSNode Node) const; // 必須トークンの欠落の判定関数
	bool HasUnreadLeaves() const; // 読めない入力として扱う葉の有無の取得関数
	bool IsUnreadOperand(const TSNode Node) const; // 演算子の被演算子のフィールド又は文の位置を占める記号のトークンかの判定関数
	bool IsProtectedError(const TSNode Node) const; // 方言のエラーを含む保護単位かの判定関数
	bool IsError(const TSNode Node) const; // パーサーのエラーノードフラグの取得関数
	bool IsMisreadCode(const ParsedChild &Record) const; // コメントと読んだコードかの判定関数
	bool HasError(const TSNode Node) const; // 方言の受理判定を含む部分木のエラーフラグの取得関数
	uint32_t GetChildCount(const TSNode Node) const; // パーサーの直接子数の取得関数
	TSNode GetChild(const TSNode Node, const uint32_t Index) const; // パーサーの直接子の取得関数
	TSNode GetNextSibling(const TSNode Node) const; // パーサーの次の直接兄弟の取得関数
	uint32_t GetStart(const TSNode Node) const; // ノードの開始バイト取得関数
	uint32_t GetEnd(const TSNode Node) const; // ノードの終了バイト取得関数
	std::string_view GetView(const TSNode Node) const; // ノード範囲のビュー取得関数
	CommentKind GetKindOf(const TSNode Comment) const; // 原文でのコメントの種類の判定関数
	uint32_t OffsetBeforePreparation(const uint32_t Offset, const bool IsEnd = false) const; // 準備だけを戻した位置の取得関数
	uint32_t OffsetBeforeEdits(const uint32_t Offset, const bool IsEnd = false) const; // 修復前の本文の位置の取得関数
	bool Is(const TSNode Node, const Core::Role Wanted) const; // パーサーのノードの記号が文法の定義で役割を持つかの判定関数
	TSNode GetFieldChild(const TSNode Node, const Core::ChildRole Role) const; // 指定されたフィールドの役割を持つ最初の子ノード取得関数
	unsigned char GetAnalysisMark() const; // 解析の為に原文へ置いたマーカーの取得関数
	size_t GetRelationCount() const noexcept; // 此の世代で記録したノードの数の取得関数
	bool HasCollectedNames() const noexcept; // 此の世代の宣言と所属の表を収集済かの取得関数
	std::span<const ParsedChild> GetChildrenAt(const size_t Relation) const; // 同じ木で取得済の記録番号から子列を読む関数
	std::span<const ParsedChild> GetChildrenOf(const TSNode Node) const; // 世代で共有する直接子の範囲の取得関数
	bool IsParsed() const; // 解析済判定関数
	TSNode GetRoot() const; // ルートノード取得関数
	const ReadingRules &GetReading() const; // 入力の読取規則の取得関数
	const GrammarProfile &GetProfile() const; // 解析に用いる文法の定義の取得関数
	TSNode GetFirstNamedChild(const TSNode Node, const Core::Role Role) const; // 指定された役割を持つ最初の名前付子ノード取得関数
	std::string_view GetDefinedName(const TSNode Node) const; // 修飾と型引数を除いた，定義の名前の取得関数
	bool IsAmbiguousDecl(const TSNode Node) const; // 式と区別出来ない宣言かの判定関数
	bool CanReadParamsAsArgs(const TSNode Params) const; // 仮引数の並びを直接の初期化の実引数とも読めるかの判定関数
	bool IsTokenSpelling(const TSNode Node, const Core::Role Wanted) const; // ノードのテキストが役割を持つトークンの綴りかの判定関数
	bool IsDeclaredTypeName(const std::string_view Name, const uint32_t Use) const; // 最寄の束縛が型の名前かの判定関数
	bool IsSettledName(const std::string_view Name, const uint32_t Use, const bool IsType) const; // 最寄の束縛が値又はテンプレートでない型と確定する名前かの判定関数
	bool IsKnownTypeName(const TSNode Name) const; // 宣言又は宣言の型の位置から型と確定した名前かの判定関数
	std::optional<ParenthesizedDecl> ReadParenthesizedDecl(const TSNode Stmt) const; // 括弧付宣言の構成の確定関数
	void CollectDeclaredNames() const; // 宣言した値と型の名前の収集関数 (C / C++ / C#)
	bool IsDeclaredName(const std::string_view Name, const uint32_t Use) const; // 最寄の束縛が値の名前かの判定関数
	bool CanTakeTypeArgs(const std::string_view Name, const uint32_t Use) const; // 後の `<` を型引数の開きと読み得る名前かの判定関数
	bool HasTemplateBinding(const std::string_view Name, const uint32_t Use) const; // 後の `<` を型引数の開きと確定出来る名前かの判定関数
	bool CanBeOperand(const ParsedChild &Arg) const; // 型引数を比較の被演算子とも読めるかの判定関数

	const NameBinding *GetUsableBinding(
		const std::string_view Name,
		const uint32_t Use,
		const std::function<std::optional<uint32_t>(const NameBinding &)> &SkipTo,
		BindingMemo *const Facts
	) const; // 使用位置から見えて，事実に使える最寄の束縛の取得関数

	bool IsNonMacroName(
		const std::string_view Name,
		const uint32_t Use,
		const std::function<std::optional<uint32_t>(const NameBinding &)> &SkipTo = nullptr,
		BindingMemo *const Facts = nullptr
	) const; // 使用位置で非マクロの事実を持つ名前かの判定関数

	bool HasMacroBinding(const std::string_view Name, const uint32_t Use) const; // 入力の定義に依るマクロ置換が介在し得るかの判定関数
	bool IsMacroUse(const std::string_view Name, const uint32_t Use) const; // 使用位置に書かれた名前を，入力の定義に依るマクロが置換し得るかの判定関数
	bool IsMacroUncertain(const std::string_view Name, const uint32_t Use) const; // 置換の有無が未確定かの判定関数
	bool IsFunctionMacro(const std::string_view Name, const uint32_t Use) const; // 使用位置で有効な関数形式マクロ又は其の別名かの判定関数
	uint32_t OffsetInInput(const uint32_t Offset, const bool IsEnd = false) const; // 準備と修復を戻した入力位置の取得関数
	bool IsRepairedSpace(const uint32_t Pos) const; // 修復が補った，入力に無い空白の位置かの判定関数
	const Core::SyntaxRules &GetRules() const; // 文法の構文・意味の固定の定義の取得関数
	bool CanAttachRubySign(TSNode Operand) const; // Ruby の符号を密着させても読みが変わらない被演算子かの判定関数
	std::string_view GetCodeText() const; // 逐語データを除いた解析対象の本文の取得関数
	uint32_t GetMacroLineCommentStart(const TSNode Body) const; // マクロの本体のトークンが呑んだ行コメントの開始位置の取得関数
	const std::vector<uint32_t> &GetInsertedBreaks() const; // 解析用の文の区切の位置の取得関数
	const std::vector<std::pair<uint32_t, uint32_t>> &GetSyntheticGroups() const; // 解析用の囲みの位置の組の取得関数
	const std::vector<LexemeRestoration> &GetLexemeRestorations() const; // 解析用に置き換えたトークンのデコードデータの取得関数
	bool HasCodeTextDecoding() const; // コード行の比較でデコードする状態を持つかの判定関数
	ParseDecision GetParseDecision() const; // 受理の区分の取得関数
	FailureReason GetParseFailure() const; // 受理しない理由の取得関数
	ParseIssue GetParseIssue() const; // 入力エラーと未識別構文の区分の取得関数
	std::optional<uint32_t> GetIssueOffset() const; // 準備と修復を戻した入力の破損位置の取得関数
	bool HasOriginalInputError() const; // 読違を修復しても残る入力の構文エラーの有無の取得関数
	bool IsHeaderField(const TSNode Node, const TSNode Child) const; // 見出の部品を指すフィールドの子かの判定関数
	bool HasDisputedJsxText(const TSNode Container) const; // 行端の扱いが処理系で分かれる本文を持つ JSX 要素かの判定関数
	bool HasExpiredParse() const; // 解析の打切の判定関数
	uint32_t GetLen(const TSNode Node) const; // ノード範囲のバイト長取得関数
	bool IsStmtMacroCall(const TSNode Stmt) const; // 文へ展開するマクロの呼出の文かの判定関数
	bool IsMacroItem(const TSNode Node) const; // 終端の無いマクロの呼出又は本体を従えるマクロの呼出の項目かの判定関数
	bool HasBoolNameAt(const std::string_view Name, const uint32_t Use) const; // 使用位置で真偽値名が組込の定数と同じ値へ束縛されるかの判定関数
	bool IsCssUrlArgs(const TSNode Node) const; // CSS の引用符の無い `url(...)` の引数の並びかの判定関数
	bool IsAfterSelectorMark(const TSNode HeadPrev, const TSNode Parent) const; // セレクターの接頭記号と名前の間のコメントかの判定関数
	bool HasBodyLikeExpr(const TSNode Node) const; // 見出の本体の始まりと紛れる式の判定関数
	bool HasAmbiguousRubyLead(TSNode Lead) const; // Ruby の実引数の先頭の曖昧さの判定関数
	size_t GetHaltedDataStart() const; // 実行停止後の逐語データの開始位置の取得関数
	const ParsedChild *FindWordBefore(const uint32_t End) const; // 語の字で終わる，名前でないトークンの取得関数
	bool CanChangeReadingAt(const uint32_t PrevEnd, const uint32_t NextStart) const; // トークンの間の改行で読みが変わるかの判定関数
	bool CanAddLineBreakAt(const uint32_t PrevEnd, const uint32_t NextStart, const TSNode Parent, const TSNode Grandparent) const; // トークンの間へ改行を加えれる位置かの判定関数
	std::shared_ptr<const Core::OwnedRegion> GetOwnedRegionOf(const TSNode RawText) const; // 独立したコードとして整形した埋込の出力の取得関数
	std::vector<std::pair<uint32_t, uint32_t>> CollectCommentRanges(const uint32_t BodyEnd) const; // コメントのノードとトークンの隙間に残ったコメントの範囲の収集関数
	std::vector<std::pair<uint32_t, uint32_t>> CollectInputCommentRanges(const uint32_t BodyEnd) const; // 退避したコメントも含む入力座標の範囲の収集関数
	std::unordered_map<uint32_t, const EscapedComment *> CollectPlacedComments() const; // 解析用の本文に残したコメントの収集関数
	const MacroCall *GetMacroCall(const uint32_t Open, const uint32_t NameEnd, const TSNode ItemArgs) const; // 開括弧の始める，文字列化・連結する実引数を持つ呼出の取得関数
	bool HasEmptyBlock() const; // 受理判定で確定した欠落本体の有無の取得関数

	const LexemeRestoration *GetRestorationAt(
		const uint32_t Start,
		const uint32_t End,
		const bool ShouldIncludeTextOnly = false
	) const; // 範囲に対応するトークンのデコードデータの取得関数

	const LexemeRestoration *GetSplitReadingBefore(const uint32_t End) const; // 指定した位置で終わる，両方の文法で読みの分かれる範囲の取得関数
	bool HasSplitReadingIn(const uint32_t Start, const uint32_t End) const; // 両方の文法で読みの分かれる範囲を持つかの判定関数
	void SetOwnedRegion(const TSNode RawText, Core::OwnedRegion &&Region); // 独立したコードとして整形した埋込の出力の控関数

	void AssignEdited(
		std::string &&NewSrc,
		std::vector<uint32_t> &&Breaks,
		std::vector<std::pair<uint32_t, uint32_t>> &&Groups,
		std::vector<LexemeRestoration> &&Restorations,
		std::vector<AppliedEdit> &&Batch
	); // 修復の編集を適用した本文の差替関数

	void AddLexemeRestoration(const uint32_t Start, const uint32_t End, std::string Original); // 解析用に置き換えたトークンの記録関数
	void LeaveTreeToWorkspace(); // 構文木の領域を作業領域の纏めた解放へ任せる関数

	ParsedTree &operator=(ParsedTree &&Other) = default; // 移動代入演算子

	ParsedTree(const GrammarProfile &Profile, std::string Text, const size_t DataStart = std::string::npos); // 確定した文法で本文を直ちに解析する生成関数

	ParsedTree(const ParsedTree &) = delete;
	ParsedTree(ParsedTree &&Other) = default;
};

// 取得時の `ts_tree_cursor_reset` 迄参照せず，確保済領域を再利用するスレッドローカルカーソルプール
struct CursorPool {
	std::vector<TSTreeCursor> Free; // 返却済カーソルの積重

	/**
	 * 此のスレッドのプールの取得関数
	 * 初期化の記号を翻訳単位毎に持つと，リンク時最適化で失われる環境が在る為，実体を関数の中に置く
	 * O(1)
	 * @return 此のスレッドのプール
	 */
	static inline CursorPool &GetCurrent() {
		thread_local CursorPool Pool; // スレッドローカルのプール実体
		// プールの返戻
		return Pool;
	}

	/**
	 * プールからのカーソル取得関数
	 * O(1)
	 * @param Node 走査対象ノード
	 * @return 対象ノードに位置付いたカーソル
	 */
	inline TSTreeCursor AcquireCursor(const TSNode Node) {
		// カーソル貯留状態に応じた取得元の選択
		// 貯留が無い場合に新規生成したカーソルの返戻
		if(Free.empty()) return ts_tree_cursor_new(Node);
		// 貯留カーソルの取出と走査対象への再標的化
		TSTreeCursor Cursor = Free.back();
		Free.pop_back();
		ts_tree_cursor_reset(&Cursor, Node);
		// 再標的化済カーソルの返戻
		return Cursor;
	}

	/**
	 * プールへのカーソル返却関数
	 * O(1)
	 * @param Cursor 返却するカーソル（以後呼出側では使用しない）
	 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
	 */
	inline void ReleaseCursor(const TSTreeCursor &Cursor) {
		// 返却カーソルの貯留
		Free.push_back(Cursor);
		// 終了
		return;
	}

	void Clear(); // 貯留カーソルの全ての解放関数

	~CursorPool(); // デストラクター（スレッド終了時の貯留カーソル解放）
};

// 呼出毎のパーサーの作業領域の区間（最外の区間の終わりで，区間内に貯留したカーソルを領域より先に解放する，整形仕様 10.2）
class ParserWorkspace {
private:

	ParserAllocator::Batch Memory; // パーサーの確保を纏める区間

public:

	bool IsOuter() const; // 区間の終わりで作業領域の全ての領域を解放するかの判定関数

	// 作業領域の区間の代入とコピーの禁止
	ParserWorkspace &operator=(const ParserWorkspace &) = delete; // 区間の代入禁止
	ParserWorkspace(const ParserWorkspace &) = delete; // 区間の複写禁止

	// 作業領域の区間の生成と終了
	ParserWorkspace(); // 区間の開始関数
	~ParserWorkspace(); // 区間の終了関数
};

// 例外時も借用カーソルを返すインライン保持子
struct HeldCursor {
	TSTreeCursor Cursor; // 借りたカーソル

	/**
	 * カーソルの位置取得演算子
	 * O(1)
	 * @return 借りたカーソルへの位置
	 */
	inline TSTreeCursor *operator&() {
		// カーソルの位置の返戻
		return &Cursor;
	}

	HeldCursor &operator=(const HeldCursor &) = delete; // 複写代入演算子（禁止）
	/**
	 * カーソルの借用のコンストラクター
	 * O(1)
	 * @param Node 走査対象ノード
	 */
	explicit inline HeldCursor(const TSNode Node) : Cursor(CursorPool::GetCurrent().AcquireCursor(Node)) {}
	HeldCursor(const HeldCursor &) = delete; // 複写コンストラクター（禁止）

	/**
	 * カーソルの返却のデストラクター
	 * 走査中に保持する深さ D に対し O(D)
	 */
	inline ~HeldCursor() noexcept {
		// カーソルのプールへの返却
		// プールへの積直が失敗した場合は例外を出さずに解放する
		try {
			CursorPool::GetCurrent().ReleaseCursor(Cursor);
		} catch(...) {
			ts_tree_cursor_delete(&Cursor);
		}
		// 終了
		return;
	}
};

/**
 * 子ノードの線形走査の共通関数
 * 訪問関数又は述語が送出する例外は捕捉せず，同じ型と発生条件で呼出元へ伝える
 * 子数 C と `Visit` の総費用 F に対し O(C + F)
 * @param Node 走査対象ノード
 * @param Visit 各子に適用する関数（`bool` 戻値の偽で打切，`void` なら最後迄走査）
 */
template<bool IsNamedOnly, typename F> inline void ForEachChildImpl(const TSNode Node, F &&Visit) {
	// 対象ノードに位置付けたカーソルの借用
	// 先頭子からの兄弟走査
	if(HeldCursor Cursor(Node); ts_tree_cursor_goto_first_child(&Cursor)) {
		do {
			const TSNode Child = ts_tree_cursor_current_node(&Cursor);
			// 名前付限定バージョンは無名トークン（`{`, `,` 等）の読飛し
			if(IsNamedOnly && !ts_node_is_named(Child)) continue;
			// 戻値型に応じた打切可否の適用
			if constexpr(!std::is_same_v<std::invoke_result_t<F, TSNode>, bool>) Visit(Child);
			else if(!Visit(Child)) break;
		} while(ts_tree_cursor_goto_next_sibling(&Cursor));
	}
	// 終了
	return;
}

/**
 * 子ノードの線形走査関数
 * 訪問関数又は述語が送出する例外は捕捉せず，同じ型と発生条件で呼出元へ伝える
 * 走査する子数 C とコールバックの総費用 F に対し O(C + F)
 * @param Node 走査対象ノード
 * @param Visit 各子に適用する関数（`bool` 戻値の偽で打切，`void` なら最後迄走査）
 */
template<typename F> inline void ForEachChild(const TSNode Node, F &&Visit) {
	// 全ての子を対象にする共通走査の呼出
	ForEachChildImpl<false>(Node, std::forward<F>(Visit));
	// 終了
	return;
}

/**
 * 名前付子限定の線形走査関数
 * 訪問関数又は述語が送出する例外は捕捉せず，同じ型と発生条件で呼出元へ伝える
 * 無名を含む子数 C とコールバックの総費用 F に対し O(C + F)
 * @param Node 走査対象ノード
 * @param Visit 各名前付子に適用する関数（`bool` 戻値の偽で打切）
 */
template<typename F> inline void ForEachNamedChild(const TSNode Node, F &&Visit) {
	// 無名トークン（`{`, `,` 等）を読み飛ばす名前付限定バージョンへ委譲
	ForEachChildImpl<true>(Node, std::forward<F>(Visit));
	// 終了
	return;
}

/**
 * 最後の名前付子の取得関数
 * 直接の子数 C に対し O(C)
 * @param Node 走査対象ノード
 * @return 最後の名前付子（子が無ければ空ノード，添字を符号無で巻き戻さない）
 */
inline TSNode LastNamedChild(const TSNode Node) {
	// 名前付子の数
	const uint32_t Count = ts_node_named_child_count(Node);
	// 最後の名前付子又は空ノードの返戻
	return Count ? ts_node_named_child(Node, Count - 1) : TSNode{};
}

/**
 * 降下制御付の子ノード先行順走査関数
 * `Visit` の `bool` 戻値が真なら当該ノード内部に降り，偽なら次の兄弟ノードへ進む
 * 訪問関数又は述語が送出する例外は捕捉せず，同じ型と発生条件で呼出元へ伝える
 * 走査ノード数 V とコールバックの総費用 C に対し O(V + C)
 * @param Root 走査開始ノード（直下の子から処理し `Root` 自身には `Visit` を適用しない）
 * @param Visit 各ノードに適用し内部へ降りるか否かを返す関数（ノードと親を受ける形なら親を，ノードと祖先の並びを受ける形なら `Root` から親迄の並びも渡す）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
template<typename F> inline void WalkChildrenCursor(const TSNode Root, F &&Visit) {
	// 先行順走査の呼出形式の確認
	// 親配列を降下・上昇と共に更新し，`ts_node_parent` の２乗走査を避ける
	constexpr bool ShouldVisitAncestors = std::is_invocable_r_v<bool, F, TSNode, std::span<const TSNode>>;
	constexpr bool ShouldVisitParent = ShouldVisitAncestors || std::is_invocable_r_v<bool, F, TSNode, TSNode>;
	std::vector<TSNode> Parents;
	// 根直下からの先行順走査
	if(HeldCursor Cursor(Root); ts_tree_cursor_goto_first_child(&Cursor)) {
		if constexpr(ShouldVisitParent) Parents.push_back(Root);
		for(bool IsDone = false; !IsDone;) {
			ParserAllocator::CheckInterruption();
			const TSNode Node = ts_tree_cursor_current_node(&Cursor);
			// コールバック形に応じた親情報の供給
			const bool ShouldDescend = [&] -> bool {
				// コールバックの形に応じた降下の判定の返戻
				if constexpr(ShouldVisitAncestors) return Visit(Node, std::span<const TSNode>(Parents));
				// 親を渡した判定の返戻
				else if constexpr(ShouldVisitParent) return Visit(Node, Parents.back());
				// ノードだけを渡した判定の返戻
				else return Visit(Node);
			}();
			if(ShouldDescend && ts_tree_cursor_goto_first_child(&Cursor)) {
				// 降下時の親経路の更新
				if constexpr(ShouldVisitParent) Parents.push_back(Node);
				continue;
			}
			// 次の兄弟又は未走査の祖先兄弟への移動
			while(!ts_tree_cursor_goto_next_sibling(&Cursor)) {
				// 根到達時の走査終了判定
				if(!ts_tree_cursor_goto_parent(&Cursor)) {
					IsDone = true;
					break;
				}
				if constexpr(ShouldVisitParent) Parents.pop_back();
			}
		}
	}
	// 終了
	return;
}

/**
 * 綴りを含む部分木だけを辿る先行順走査関数
 * 綴りを範囲に含まないノードは，訪問も内部への降下もせずに次の兄弟へ進む
 * 訪問関数が送出する例外は捕捉せず，同じ型と発生条件で呼出元へ伝える
 * 本文の長さ B，綴りを含むノードと其の子の数 V，コールバックの総費用 C に対し O(B + V + C)
 * @param Src 解析結果（根の直下の子から処理する）
 * @param Spelling 探す綴り（空でない）
 * @param Visit 綴りを含むノードに適用し内部へ降りるか否かを返す関数（根から親迄の並びも渡す）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
template<typename F> inline void WalkSpellingHolders(const ParsedTree &Src, const std::string_view Spelling, F &&Visit) {
	size_t Next = Src.find(Spelling); // 訪問中のノードの始まり以後の最初の綴り
	WalkChildrenCursor(
		Src.GetRoot(),
		[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
			while(Next < Src.GetStart(Node)) Next = Src.find(Spelling, Next + 1);
			// 綴りを含むノードの訪問の結果の返戻
			return Next < Src.GetEnd(Node) && Visit(Node, Ancestors);
		}
	);
	// 終了
	return;
}

/**
 * 記録済の子列を優先する降下制御付の先行順走査関数
 * 未収集の木ではカーソルを使い，走査の為だけの表を作らない
 * 訪問数 V とコールバックの総費用 C に対し O(V + C)
 * @param Src 同じ世代の木と収集済の親子表
 * @param Root 直下の子から走査する根
 * @param Visit 降下を選ぶ訪問関数（記録を受ける形は表を収集し，走査中は木を差し替えない）
 * @throws std::bad_alloc 作業列を確保出来ない場合
 * @throws std::length_error 作業列の長さが上限を超える場合
 * @throws std::out_of_range 記録済の子列が表の範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
template<typename F> inline void WalkRecordedChildren(const ParsedTree &Src, const TSNode Root, F &&Visit) {
	// 走査に必要な呼出形式の確認
	constexpr bool NeedsRecord = std::is_invocable_r_v<bool, F, const ParsedChild &, std::span<const TSNode>>;
	// 記録済の子列の取得と，未収集の木の代替走査
	const std::optional<std::span<const ParsedChild>> FoundChildren = [&] -> std::optional<std::span<const ParsedChild>> {
		// 記録を要する呼出形式の子列の返戻
		if constexpr(NeedsRecord) return Src.GetChildrenOf(Root);
		else {
			// 収集済の世代の記録の取得
			const ParsedChild *const Record = Src.HasRecordedRelations() ? Src.FindRecordedNode(Root) : nullptr;
			// 収集済の子列の返戻（空の列も取得済とする）
			if(Record) return Src.GetChildrenAt(Record->Relation);
			// 未収集の木のカーソル走査
			WalkChildrenCursor(Root, Visit);
			// カーソルで走査済である事を表す空の返戻
			return std::nullopt;
		}
	}();
	// 未収集の木を既に走査した場合の終了
	if(!FoundChildren) return;
	const std::span<const ParsedChild> Children = *FoundChildren;
	constexpr bool NeedsAncestors = NeedsRecord || std::is_invocable_r_v<bool, F, TSNode, std::span<const TSNode>>;
	// 直接子の走査状態
	struct Frame {
		std::span<const ParsedChild> Children; // 同じ世代で確定した直接子
		size_t Next = 0; // 次に訪問する子の位置
	};
	std::vector<Frame> Frames;
	std::vector<TSNode> Ancestors;
	if(!Children.empty()) {
		Frames.push_back({Children});
		if constexpr(NeedsAncestors) Ancestors.push_back(Root);
	}
	while(!Frames.empty()) {
		ParserAllocator::CheckInterruption();
		Frame &Current = Frames.back();
		if(Current.Next == Current.Children.size()) {
			Frames.pop_back();
			if constexpr(NeedsAncestors) Ancestors.pop_back();
			continue;
		}
		const ParsedChild &Child = Current.Children[Current.Next++];
		const bool ShouldDescend = [&] -> bool {
			// コールバックの形に応じた降下の判定の返戻
			if constexpr(NeedsRecord) return Visit(Child, std::span<const TSNode>(Ancestors));
			// 祖先を渡した判定の返戻
			else if constexpr(NeedsAncestors) return Visit(Child.Node, std::span<const TSNode>(Ancestors));
			// ノードだけを渡した判定の返戻
			else return Visit(Child.Node);
		}();
		if(!ShouldDescend || NeedsRecord && !Src.GetChildCount(Child.Node)) continue;
		const std::span<const ParsedChild> Nested = Src.GetChildrenAt(Child.Relation);
		if(Nested.empty()) continue;
		Frames.push_back({Nested});
		if constexpr(NeedsAncestors) Ancestors.push_back(Child.Node);
	}
	// 終了
	return;
}

/**
 * 名前付のノードかの判定関数
 * O(1)
 * @param Node 判定対象のノード（子や兄弟を引いた結果の空ノードも受ける）
 * @return 空でない名前付のノードなら `true`
 */
inline bool IsNamedNode(const TSNode Node) {
	// 空ノードは構文木を辿れず名前も持たない事の返戻
	return !ts_node_is_null(Node) && ts_node_is_named(Node);
}

/**
 * 構文木の根の判定関数
 * 木の深さ D に対し O(D)
 * @param Node 判定対象ノード
 * @return 木の根なら `true`
 */
inline bool IsTreeRoot(const TSNode Node) {
	// 空ノードは木を持たず，根の問合せが落ちる事の返戻
	if(ts_node_is_null(Node)) return false;
	// 親の有無で判定すると `ts_node_parent` が根から降下し直す為，根ノードとの同一性で判定する事の返戻
	return ts_node_eq(Node, ts_tree_root_node(Node.tree));
}

/**
 * 述語を満たす直接子の有無の判定関数
 * 名前付／無名の区別無く最初の発見で打ち切る
 * 訪問関数又は述語が送出する例外は捕捉せず，同じ型と発生条件で呼出元へ伝える
 * 走査する子数 C と述語の総費用 F に対し O(C + F)
 * @param Node 走査開始ノード
 * @param PredicateFunction ノードを受取 `bool` を返す述語
 * @return 直接子に述語充足が有れば `true`
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
template<typename Predicate> inline bool HasChildOf(const TSNode Node, Predicate PredicateFunction) {
	// 空ノードは `false` の返戻
	if(ts_node_is_null(Node)) return false;
	// 直接子を走査するカーソルと発見状態の準備
	bool IsFound = false;
	// 最初の述語充足迄の直接子走査
	// 直接子への述語の適用
	if(HeldCursor Cursor(Node); ts_tree_cursor_goto_first_child(&Cursor)) {
		do ParserAllocator::CheckInterruption();
		while(!(IsFound = PredicateFunction(ts_tree_cursor_current_node(&Cursor))) && ts_tree_cursor_goto_next_sibling(&Cursor));
	}
	// 直接子の述語充足有無の返戻
	return IsFound;
}

/**
 * 述語を満たす子孫の有無の判定関数
 * 訪問関数又は述語が送出する例外は捕捉せず，同じ型と発生条件で呼出元へ伝える
 * 走査ノード数 V と述語の総費用 F に対し O(V + F)
 * @param Node 走査開始ノード
 * @param PredicateFunction ノードを受取 `bool` を返す述語
 * @return 述語を満たす子孫が見付かれば `true`（自身も含む）
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
template<typename Predicate> inline bool HasDescendantOf(const TSNode Node, Predicate PredicateFunction) {
	// 空ノードは述語を満たさない事の返戻
	if(ts_node_is_null(Node)) return false;
	// `TSTreeCursor` で反復的に先行順走査し再帰呼出と `ts_node_child` の累積 O(C²) を回避する
	HeldCursor Cursor(Node);
	bool IsFound = false;
	// 部分木内の先行順述語照合
	while(true) {
		ParserAllocator::CheckInterruption();
		// 現在ノードへの述語適用
		if(PredicateFunction(ts_tree_cursor_current_node(&Cursor))) {
			IsFound = true;
			break;
		}
		if(ts_tree_cursor_goto_first_child(&Cursor)) continue;
		// 未走査兄弟を持つ祖先迄の上昇
		while(!ts_tree_cursor_goto_next_sibling(&Cursor)) {
			// 部分木内に述語充足子孫無の返戻
			if(!ts_tree_cursor_goto_parent(&Cursor) || ts_node_eq(ts_tree_cursor_current_node(&Cursor), Node)) return false;
		}
	}
	// 部分木内の発見有無の返戻
	return IsFound;
}

/**
 * 祖先を伴う述語を満たす子孫の有無の判定関数
 * 訪問関数又は述語が送出する例外は捕捉せず，同じ型と発生条件で呼出元へ伝える
 * 走査ノード数 V と述語の総費用 F に対し O(V + F)
 * @param Node 走査開始ノード（其の祖先は渡さない）
 * @param PredicateFunction ノードと其の祖先の並び（走査開始ノードから親迄，末尾が親，開始ノードでは空）を受取 `bool` を返す述語
 * @param ShouldPruneHealthy エラーと欠落ノードだけを調べる述語で，健全な部分木の内側を省くか
 * @return 述語を満たす子孫が見付かれば `true`（自身も含む）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
template<typename Predicate> inline bool HasDescendantWithAncestorsOf(
	const TSNode Node,
	Predicate PredicateFunction,
	const bool ShouldPruneHealthy = false
) {
	// 空ノードの返戻
	if(ts_node_is_null(Node)) return false;
	HeldCursor Cursor(Node);
	std::vector<TSNode> Path;
	bool IsFound = false;
	// 祖先経路を伴う部分木の先行順走査
	while(true) {
		ParserAllocator::CheckInterruption();
		// `ts_node_parent` は呼出毎に根から降り直し，子孫毎に呼ぶと深さの２乗の費用に為る為，走査の道筋を積んで祖先の並びを渡す
		const TSNode Cur = ts_tree_cursor_current_node(&Cursor);
		// 現在ノードへの祖先列付述語適用
		if(PredicateFunction(Cur, std::span<const TSNode>(Path))) {
			IsFound = true;
			break;
		}
		if((!ShouldPruneHealthy || ts_node_has_error(Cur)) && ts_tree_cursor_goto_first_child(&Cursor)) {
			// 降下先へ渡す祖先経路の更新
			Path.push_back(Cur);
			continue;
		}
		// 子無なら兄弟へ，兄弟無なら親へ戻り次の兄弟を試す（開始 Node より上には行かない）
		while(!ts_tree_cursor_goto_next_sibling(&Cursor)) {
			// 部分木内に述語充足子孫無の返戻
			if(!ts_tree_cursor_goto_parent(&Cursor) || ts_node_eq(ts_tree_cursor_current_node(&Cursor), Node)) return false;
			Path.pop_back();
		}
	}
	// 部分木内の発見有無の返戻
	return IsFound;
}

/**
 * 部分木の先行順走査関数
 * 訪問関数又は述語が送出する例外は捕捉せず，同じ型と発生条件で呼出元へ伝える
 * 走査ノード数 V とコールバックの総費用 F に対し O(V + F)
 * @param Node 走査開始ノード（此の部分木のみを対象とし外へは出ない）
 * @param Visit 各ノードに適用する関数
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
template<typename F> inline void WalkAst(const TSNode Node, const F &Visit) {
	// 構文木のカーソル走査の準備
	// `TSTreeCursor` の反復走査で `ts_node_child` の累積 O(C²) と再帰を避ける
	HeldCursor Cursor(Node);
	while(true) {
		ParserAllocator::CheckInterruption();
		Visit(ts_tree_cursor_current_node(&Cursor));
		if(ts_tree_cursor_goto_first_child(&Cursor)) continue;
		// 子無なら兄弟へ，兄弟無なら親へ戻り次の兄弟を試す（Node の親より上には行かない）
		while(!ts_tree_cursor_goto_next_sibling(&Cursor)) {
			// 開始ノードへ戻った場合の返戻
			if(!ts_tree_cursor_goto_parent(&Cursor) || ts_node_eq(ts_tree_cursor_current_node(&Cursor), Node)) return;
		}
	}
}
