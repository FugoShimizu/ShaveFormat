#pragma once

#include "../Core/NodeId.hpp"
#include "../Core/OutputPosition.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Core {
	// コメントの配置の前方宣言
	class CommentPlacer;
} // namespace Core

enum class CommentSlotKind : uint8_t {BeforeLine, DocEnd, Inline, LineEnd, OwnLine}; // コメントを置ける零幅の位置の種類（宣言の順は同じ行での出力順）

// 配置枠の識別子（`LaidOutCode` が与え，所属する出力を識別する，整形仕様 4.2）
struct CommentSlotId {
	uint64_t Owner = 0; // 配置枠を与えた `LaidOutCode` の識別番号
	uint32_t Fragment = 0; // 配置枠の在るコード行の断片の番号（ドキュメントの末尾は断片の数）
	uint32_t Offset = 0; // 文中の配置枠のテキストの位置（其の他の種類は０）
	CommentSlotKind Kind = CommentSlotKind::DocEnd; // 配置枠の種類
};

// 確定したコードの出力の１行（空行も前後の構文境界に結び付いた断片として固定する）
struct CodeFragment {
	uint32_t Start = 0; // テキストの中の行頭
	uint32_t End = 0; // テキストの中の行末（改行を含まない）
	bool IsBlank = false; // 構造から決めた空行か
	std::shared_ptr<const std::string> Storage; // 行の範囲と親子の配置で共有する変更不能な本文のメモリー
	std::string_view Text; // 共有する行のテキスト（追加のインデントと改行を含まない）
	uint32_t PrefixTabs = 0; // 共有するテキストの前へ加えるタブの数
	void AppendTo(uint32_t Offset, uint32_t Size, std::string &Dst) const; // インデントを含む行内の範囲の追記関数

	CodeFragment(
		const uint32_t Start,
		const uint32_t End,
		const bool IsBlank,
		std::shared_ptr<const std::string> Storage,
		const uint32_t PrefixTabs = 0
	); // 行のテキストを共有するコンストラクター
};

// ノードの出力上の範囲（テキストの位置は断片の頭からでなくテキスト全体の中の位置）
struct NodeSpan {
	uint32_t StartFragment = 0; // 始まりの断片
	uint32_t Start = 0; // 始まりのテキストの位置
	uint32_t EndFragment = 0; // 終わりの断片
	uint32_t End = 0; // 終わりのテキストの位置
	bool IsPlaced = false; // 出力に現れたか
};

// 出力したトークン片（`CodeLayout` が行毎のトークン片を位置順に記録し，`CommentPlacer` が挿入位置の前後の繋がりの判断に読む，整形仕様 8.5）
struct CodePiece {
	enum Shape : uint16_t {
		StartsClosingBracket = 0X1, // 閉括弧で始まる
		StartsClosingBrace = 0X2, // 閉波括弧で始まる
		StartsColon = 0X4, // 前の語に付く区切のコロンで始まる
		StartsSeparator = 0X8, // 並び又は文の区切で始まる
		StartsEmptyParens = 0X10, // 空の丸括弧で始まる
		IsOpenParen = 0X20, // 開丸括弧だけから成る
		StartsRestrictedLine = 0X40, // 前の改行で構文を続けないトークンで始まる
		StartsTightOperand = 0X80, // 前の演算子・被演算子との間に空白を置けないトークンで始まる
		StartsContinuationClose = 0X100, // 規則から補った継続括弧の閉じで始まる
		EndsOpeningBracket = 0X200, // 開括弧で終わる
		EndsOpeningBrace = 0X400, // ブロックを開く波括弧で終わる
		EndsContinuationParen = 0X800, // 規則から補った継続括弧の開きで終わる
		EndsLine = 0X1000, // 後の改行で文を終えるトークンで終わる
		EndsRestrictedWord = 0X2000, // 後の改行で後続を読まない語で終わる
		EndsAmbiguousComparison = 0X4000, // 後の改行で型引数を閉じる比較演算子で終わる
		Leads = 0X1FF, // 先頭のトークンの形の集合
		Tails = 0X7E00 // 末尾のトークンの形の集合
	}; // トークン片の端のトークンの形（先頭・末尾の連続ビットと其の集合を数値で対応付ける為，順を保つ）

	// テキストの中の始まりと終わり（区切の空白を除く）
	uint32_t Start = 0; // 最初のバイト位置
	uint32_t End = 0; // 最後のバイトの次の位置
	uint16_t Shapes = 0; // 端のトークンの形の集合
};

namespace Core {
	// コード配置と構文表の前方宣言
	class CodeLayout;
	class SyntaxModel;

	// コメントの記法の規則の前方宣言
	struct NotationRules;
} // namespace Core

bool IsLiteralAnchor(const Core::SyntaxModel &Syntax, const Core::NodeId Node); // 配置で本文の内部を保護するリテラルのアンカーかの判定関数

// 確定したコードの出力の前方宣言
class LaidOutCode;

// 親のコード断片へ置いた所有領域の範囲（子のコメントを含まない）
struct OwnedRegionSpan {
	Core::NodeId Node = Core::NoNode; // 所有するノード
	uint32_t FirstFragment = 0; // 最初の断片
	uint32_t EndFragment = 0; // 最後の断片の次
	std::shared_ptr<const LaidOutCode> Placement{}; // 親の深さを具体化した子のコードと配置枠（子のノード番号は親と分ける）
	std::optional<CommentSlotId> Terminal{}; // 子の末尾に対応する親の配置枠（同じ行のタグの間では閉タグの前の文中の位置，何れも無い時は無い）
};

// 幅で２つ以上の宣言へ分けた統合宣言毎の，各宣言の最初の宣言子の番号の表（統合宣言のノード番号で引く）
struct DeclRowTable {
	std::vector<uint32_t> Starts; // ノード番号毎の番号の列の先頭（分けた宣言が無ければ空で，有れば分けた宣言の最大のノード番号に２を足した数）
	std::vector<uint32_t> Rows; // 分けた統合宣言毎の各宣言の最初の宣言子の番号（ノード番号の順に連ねる）
	std::vector<Core::NodeId> Heads; // 分けた統合宣言毎の各宣言の最後の宣言子の頭のノード（`Rows` と同じ並び）
	std::vector<bool> HasNextSpec; // 分けた統合宣言毎の各宣言の最後の宣言子の直後に，共有する指定が続くか（`Rows` と同じ並び）
	std::span<const uint32_t> GetRowsOf(const Core::NodeId Node) const; // 統合宣言の各宣言の最初の宣言子の番号の取得関数
	Core::NodeId GetLastHeadOf(const Core::NodeId Node) const; // 幅で分けた統合宣言の最後の宣言子の頭のノードの取得関数
};

// アンカーと出力の断片の位置表（`CommentPlacer` がアンカーの位置と所属から配置枠と行毎の深さを引く為に読む）
struct AnchorPositionMap {
	enum VerbatimBreak : uint8_t {EndsInVerbatim = 0X1, NextInVerbatim = 0X2, KeepsNextIndent = 0X4}; // 断片の行末が逐語の中 // 次の断片の前が逐語の中 // 次の断片のインデントが逐語
	std::vector<NodeSpan> Nodes; // ノードの識別子で引く出力上の範囲（アンカーの位置）
	std::vector<uint32_t> FragmentTabs; // 断片毎の深さのタブの段数（独立コメントは後続の行の段数に置き，インデントが逐語の行の生成したタブの数は `CodeFragment::PrefixTabs` に在る）
	std::vector<uint8_t> VerbatimBreaks; // 断片毎の終わりの改行と逐語の領域の関係（差込禁止領域で，行末・行の後と次の断片の前へコメントを置けない）
	std::vector<CodePiece> Pieces; // 出力したトークン片（位置順，区切の空白とインデントを除き，行を跨がない）
	std::vector<OwnedRegionSpan> OwnedRegions; // 親の断片内に在る所有領域の範囲
	DeclRowTable DeclRows; // 幅で２つ以上の宣言へ分けた統合宣言毎の，各宣言の最初の宣言子の番号
};

// 出力が与える配置枠の表（整形仕様 4.3 の GetSlots，置ける零幅の位置だけを与え，其れ以外を拒む）
class CommentSlotTable {
private:

	friend class Core::CodeLayout;

	// 配置枠の所属と位置
	uint64_t Owner = 0; // 配置枠を与える出力の識別番号
	std::vector<uint8_t> LineKinds; // 断片毎の行単位の配置枠の種類の集合（種類毎のビット，空行と差込禁止領域に接する物は持たない）
	std::vector<std::pair<uint32_t, uint32_t>> InlineSlots; // 文中の配置枠のテキストの位置と断片（ノードの出力の端，位置順）
	bool HasDocEnd = true; // 独立した末尾の行を置けるか（埋込の末尾は親の構文境界で決める）

public:

	// 配置枠の照合と取得
	bool IsOwnedSlot(const CommentSlotId &Slot) const; // 此の表の配置枠かの判定関数
	std::optional<CommentSlotId> Find(const CommentSlotKind Kind, const uint32_t Fragment, const uint32_t Offset) const; // 配置枠の取得関数
};

// 出力の終端契約（整形仕様 7.4）
struct EndingContract {
	bool DoesEndWithNewline = false; // 空でない出力を改行で終えるか
};

// 変更不能なコードの出力（`CodeLayout` だけが構築し，空行を断片として固定する，整形仕様 4.2）
class LaidOutCode {
private:

	friend class Core::CodeLayout;

	// 確定したコードと配置位置
	uint64_t Identity = 0; // 識別番号（配置枠の所属の照合に使う）
	std::vector<CodeFragment> Fragments; // 行毎の断片
	AnchorPositionMap Anchors; // アンカーと断片の位置表
	CommentSlotTable Slots; // 配置枠の表
	EndingContract Ending;
	std::optional<uint32_t> TailTabs; // 埋込の末尾の独立行の深さ（コメントの種別や有無と独立した配置の事実）
	size_t CodeByteCount = 0; // 断片と其の間の改行の合計バイト数（終端契約の改行を除く）

	LaidOutCode(); // コンストラクター（識別番号を振る，`CodeLayout` だけが使う）

public:

	// 確定したコードと配置情報の取得
	const CodePiece *GetPieceFrom(const uint32_t Offset) const; // テキストの位置より後で終わる最初のトークン片の取得関数
	const CommentSlotTable &GetSlots() const; // 配置枠の表の取得関数
	const AnchorPositionMap &GetAnchors() const; // アンカーと断片の位置表の取得関数
	const EndingContract &GetEnding() const; // 終端契約の取得関数
	std::span<const CodeFragment> GetFragments() const; // 断片の読取専用の並びの取得関数
	size_t GetCodeByteCount() const; // コードの合計バイト数の取得関数
	bool IsContinuationOpen(const uint32_t Offset) const; // 位置の字が，補った継続括弧の開きの行末かの判定関数
	std::optional<uint32_t> GetContinuationCloseAfter(const uint32_t Offset) const; // 範囲を閉じる補った継続括弧の行の取得関数
	std::optional<uint32_t> GetTailTabs() const; // 埋込の末尾の独立行の深さの取得関数
	uint64_t GetIdentity() const; // 識別番号の取得関数
	const CodePiece *GetPieceAt(const uint32_t Offset) const; // テキストの位置から始まるトークン片の取得関数
	uint32_t GetNextCodeFragment(uint32_t Fragment) const; // 後のコードの断片の取得関数
};

// 確定した記法に従うコメント行の列（空行を要素として持たない，同じ行の後続コードの前で行を終える列だけは最後の要素に後続コードの行頭のインデントを持つ，整形仕様 4.2）
class CommentBlock {
private:

	friend class Core::CommentPlacer;

	// コメント行と配置条件
	std::vector<std::string> Lines; // 物理行の並び
	CommentSlotId Slot; // 記法の成立を確認した配置枠
	bool NeedsLineEnd = false; // 行末を必要とする記法を持つか
	bool HasLineHeadNotation = false; // 行頭で開く記法を持つか

	static bool CanReadNotation(
		const Core::NotationRules &Rules,
		const std::span<const std::string> Lines,
		const std::string_view Decoded,
		const bool IsOutputHead,
		bool &NeedsLineEnd,
		bool &HasLineHeadNotation
	); // コメント行の記法と終端条件の確認関数

	static bool CanUseSlot(
		const Core::NotationRules &Rules,
		const LaidOutCode &Code,
		const CommentSlotId &Slot,
		const bool NeedsLineEnd,
		const bool HasLineHeadNotation
	); // 確認済の記法を配置枠で使えるかの判定関数

	bool IsRebindingSuccessful(const Core::NotationRules &Rules, const LaidOutCode &Code, const CommentSlotId &Dst); // 配置枠の変更関数
	void BreakLineAt(const CommentSlotId &Dst, const uint32_t Tabs, const bool IsFirst); // 独立行を置く文中の配置枠への変更関数

	CommentBlock(std::vector<std::string> &&Src, const CommentSlotId &Dst, const bool NeedsLineEnd, const bool HasLineHeadNotation); // コンストラクター

public:

	// コメント行の構築と配置条件の照合
	static std::optional<CommentBlock> Make(
		const Core::NotationRules &Rules,
		const LaidOutCode &Code,
		std::vector<std::string> Lines,
		const CommentSlotId &Slot,
		const bool IsOutputHead
	); // 条件を満たすコメント行の列の構築関数

	std::span<const std::string> GetLines() const; // 物理行の取得関数
	bool CanPlaceAt(const CommentSlotId &Dst) const; // 確認済の配置枠と一致するか
};

// 割当のコメントの元の記録の識別子（静的解析が出力位置とコメントの記録を対応付ける，整形仕様 4.2）
struct CommentRecordId {
	Core::NodeId Region = Core::NoNode; // 子の記録を所有する所有領域のノード（親の記録は無）
	size_t Index = 0; // 記録の所有者の記録列の添字
};

// 配置枠へのコメントの割当（整形仕様 4.2）
class CommentInsertion {
private:

	// 配置計画とコメント配置へのアクセス
	friend class CommentPlacementPlan;
	friend class Core::CommentPlacer;

	// 割当先とコメントと元の記録
	CommentSlotId Slot;
	CommentBlock Comment; // コメント行の列
	CommentRecordId Record; // 元の記録の識別子

	CommentInsertion(const CommentSlotId &Slot, CommentBlock &&Comment, const CommentRecordId &Record); // 計画だけの構築口

public:

	// 割当内容の取得
	const CommentSlotId &GetSlot() const; // 配置枠の取得関数
	const CommentBlock &GetComment() const; // コメント行の取得関数
	const CommentRecordId &GetRecord() const; // 元の記録の識別子の取得関数
	bool ShouldBreakBefore(const CommentInsertion *const Prev) const; // 最初の物理行の前で行を終えるかの判定関数
};

// コメントの配置計画（配置枠とコメント行の列の組だけを持ち，空行・コードの変更を表せない，整形仕様 4.2）
class CommentPlacementPlan {
private:

	// コメント配置へのアクセス
	friend class Core::CommentPlacer;

	// 配置計画の所属と割当
	uint64_t Owner = 0; // 所属するコードの出力の識別番号（０は未設定）
	std::vector<CommentInsertion> Insertions; // 出力の順の割当の並び
	size_t CommentByteCount = 0; // 割当のコメント行と其の区切の改行の合計バイト数（ドキュメントの末尾の行の前の改行を含む）
	Core::OutputLineTable LineStarts; // 最終テキストの行頭の位置表（配置の確定時に１度作る）

public:

	// 配置計画の照会と割当の追加
	uint64_t GetOwner() const; // 所属する出力の識別番号の取得関数
	std::span<const CommentInsertion> GetInsertions() const; // 割当の読取専用の並びの取得関数
	size_t GetCommentByteCount() const; // 出力コメントの合計バイト数の取得関数
	const Core::OutputLineTable &GetLineTable() const; // 最終テキストの行頭の位置表の取得関数
	bool IsInsertionSuccessful(const CommentSlotId &Slot, CommentBlock &&Comment, const CommentRecordId &Record); // 割当の追加関数

	explicit CommentPlacementPlan(const LaidOutCode &Code); // コンストラクター
};
