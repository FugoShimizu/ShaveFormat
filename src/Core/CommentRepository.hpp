#pragma once

#include "CommentFormat.hpp"
#include "NodeId.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include "../Util/MarkupReferences.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

using BoolView = std::ranges::subrange<std::vector<bool>::const_iterator>; // 真偽値の列の読取専用の範囲

// 文法の読取規則の前方宣言
struct ReadingRules;

// 確定したコード配置の前方宣言
class LaidOutCode;
// 共有するコメント本文構造の前方宣言
class CommentStructure;
// コメント本文の正規化の前方宣言
class CommentNormalizer;

enum class CommentKind : uint8_t {OwnLine, Inline, Trailing}; // 原文でのコメントの種別（整形仕様 4.2，整形後も同じ種別の位置へ置く）

// コメントの所属（整形仕様 4.2，アンカーとの関係と，其の関係の中の位置）
struct CommentPlacement {
	enum Relation : uint8_t {Before, After, Inside}; // アンカーとの関係 // アンカーの前 // アンカーの後 // アンカーの中の区切・閉じのトークンの前
	Relation Side = Before; // アンカーとの関係
	uint16_t TokensBefore = 0; // 原文で先行コメントとアンカーの間に在った無名トークンの数（配置の段は其のトークンの前へ置き，アンカーの中の物は其の前のアンカーの無名トークンの数，文中の末尾コメントはアンカーとの間の数で其のトークンの後へ置く）
	bool IsEmptyBody = false; // 畳んで空に為る本体の中に在った独立コメントか（アンカーの頭でなく畳んだ本体の在る行の前へ置く）
	bool IsAfterOpening = false; // 構文正規化で除いた開括弧の後に在ったか（同じ位置へ継続括弧を補う時は其の開きの行末へ置く）
	Core::NodeId Head = Core::NoNode; // アンカーで終わる宣言子の最初の部品（文中のコメントの所属する構文がアンカーだけで表せない時だけ持つ）
	Core::NodeId Enclosed = Core::NoNode; // 構文正規化で除いた閉括弧の前に在った独立コメントの，括弧の中身（同じ位置へ継続括弧を補う時は其の閉じの行の前へ置き，補わない配置では同期の入口で解く）
};

enum class CommentNotation : uint8_t {
	SlashLine, // `//`
	TripleSlashLine, // `///`
	SlashBangLine, // `//!`
	HashLine, // `#`
	HashBangLine, // `#!`
	Block, // `/* ... */`
	DoubleStarBlock, // `/** ... */`
	StarBangBlock, // `/*! ... */`
	RubyEmbeddedDocument, // 行頭の `=begin` から行頭の `=end` 迄
	ErbCommentTag, // `<%# ... %>`
	HtmlBlock, // `<!-- ... -->`
	HtmlOpenLine, // 古典スクリプトの `<!--`
	HtmlCloseLine, // 古典スクリプトの行頭の `-->`
	GoBuildLine, // `//go:build`
	GoDebugLine, // `//go:debug`
	GoEmbedLine, // `//go:embed`
	GoFixLine, // `//go:fix`
	GoGenerateLine, // `//go:generate`
	GoLinknameLine, // `//go:linkname`
	GoNoescapeLine, // `//go:noescape`
	GoNoinlineLine, // `//go:noinline`
	GoNoraceLine, // `//go:norace`
	GoNosplitLine, // `//go:nosplit`
	GoUintptrescapesLine, // `//go:uintptrescapes`
	GoWasmexportLine, // `//go:wasmexport`
	GoWasmimportLine, // `//go:wasmimport`
	GoLineLine, // `//line`
	GoLineBlock, // `/*line ... */`
	CgoExportLine, // `//export`
	GccgoExternLine // `//extern`
}; // コメントの記法（整形仕様 4.2，開始・終端を表す３０値で，種別・所属とは独立して記録し，`GoBuildLine` 以降は名前迄を開始記号に含む）

// 本文世代に対して１度確定する出力記法
struct CommentOutput {
	enum class Change : uint8_t {None, DocLine, DocNotation, Frame, PlainLine}; // 記法への変方
	Change Transformation = Change::None; // 確定した変方
	CommentNotation Notation = CommentNotation::SlashLine; // 出力の記法
	bool ShouldAttachFirstLine = false; // 出力の開始記号への密着
	bool ShouldFrame = false; // 論理行の確定後に囲みの枠を付けるか
	bool ShouldKeepLine = false; // 改行を加えれない位置の１つの囲みとして，文毎に分けないか（整形仕様 8.5.2，8.6）
};

// コメントの本文・所属・入力記法・出力記法の記録
struct CommentRecord {
	std::string Text; // コメント本文
	CommentPlacement Placement; // アンカーとの関係（整形仕様 4.2）
	size_t OriginalOrder = 0; // 原文での順（配置位置が一致するコメントの整列と，グループ内の並びの保持に用いる，整形仕様 4.2）
	CommentKind Kind = CommentKind::OwnLine; // 原文でのコメントの種類（整形で補ったコメントは独立コメント）
	CommentNotation Notation = CommentNotation::SlashLine; // 開始・終端を表す記法（整形仕様 4.2）
	Core::CommentFormat Format{}; // 投影時に確定する記法とドキュメントの構造
	Core::NodeId Anchor = Core::NoNode; // アンカーのノード（整形仕様 4.2，ノード表の識別子）
	bool IsEmbeddedEdge = false; // ドキュメントの論理行に含めない埋込ドキュメントの空の縁
	bool ShouldKeepNotation = false; // 同期・纏めを行わないドキュメントの入力記法を保つか（整形仕様 8.4.6，8.4.8）
	bool IsFromBody = false; // 本体の中から定義の行の頭へ後続境界を移した記録（見出の中の物として統合する，整形仕様 8.2，8.4）
	std::optional<size_t> StructureIndex{}; // 共有構造の記録位置（本文変更時に解除し，構造確定時に更新する）
	std::optional<CommentOutput> Output{}; // 本文世代に対して確定した出力記法
	std::vector<uint32_t> SplitLines{}; // 文毎の分割で頭を作った本文の論理行の番号（昇順，原文の行頭でない行頭，整形仕様 8.3）
	std::optional<std::string> InputText{}; // 行頭の区切子を除く前の出力の本文（除いた記録だけが持ち，統合・纏めの後の並びで読み直す時に戻す，整形仕様 8.3.2，8.4.6）
};

using CommentRecordList = std::vector<CommentRecord>; // 原文順のコメントの記録

namespace Core {
	// ドキュメント化対象の定義（整形仕様 4.2，コメントの有無に依らず投影が作り，アンカーは整形仕様 8.2 の移譲に従う）
	struct DocumentationSite {
		NodeId Anchor = NoNode; // 定義のアンカー
		const NotationRules *Rules = nullptr; // 共有する言語の記法の定義
	};

	// 実行時設定の組（整形仕様 5.1）
	struct MagicCommentPair {
		std::string Name; // 大小文字と連結の字を揃えた名前
		std::string_view Val; // 引用符の内側の値
	};

	// 配置の段が辿るノードの所属と性質（同期が構文から書き，配置の段が構文を読まずに引く，整形仕様 4.2，8.5）
	struct NodeMembership {
		enum Trait : uint32_t {
			AssignedArray = 0X4, // 代入の式の右辺の最初の子である配列の値
			BracketCloser = 0X1, // 本体の波括弧でない囲みの閉じ
			BracketOpener = 0X2, // 本体の波括弧でない囲みの開き
			CloserToken = 0X8, // 構文を閉じるトークン
			ClosingBrace = 0X10, // 閉波括弧の綴りのトークン
			ClosingParen = 0X20, // 閉丸括弧の綴りのトークン
			ClosingSquare = 0X40, // 閉角括弧の綴りのトークン
			Colon = 0X80, // コロンの綴りのトークン
			Comma = 0X100, // カンマの綴りのトークン
			CondBranch = 0X100000, // 宣言・文を子として持つ条件付前処理の枝
			DirectiveLine = 0X2000000, // 宣言・文を子として持たない，１行を占めるディレクティブ
			FixedHead = 0X200, // 直前にコメントを置けない頭を持つノード（リテラルの中で補間の開きと１つのトークンに為る物，前の境界を保護するエラー領域に接する物，枝をノードに纏めない条件付前処理の終わり）
			Inserted = 0X400, // 原文のノードを含まない生成部分木
			KeywordBlock = 0X800, // 語で閉じるブロック
			KeywordSection = 0X1000, // 語で始まる節
			Label = 0X4000000, // 文の頭に付くラベル
			LiteralAnchor = 0X2000, // 配置で本文の内部を保護するリテラル
			LiteralInterior = 0X4000, // リテラルの内部
			MarkupElement = 0X8000, // 要素
			MarkupExpr = 0X10000, // 埋込の式
			MarkupOpen = 0X20000, // 開タグ
			MemberAccess = 0X8000000, // 前に空白・コメントを置けるメンバーの参照の境界のノード（記号の後の部分，記号の後に置けない記法では記号）
			MemberBody = 0X40000, // メンバーの本体
			Named = 0X80000, // 名前付のノード
			OpenDirective = 0X10000000, // 枝の宣言・文を後の兄弟に並べる条件付前処理のディレクティブ
			SelfClosingTag = 0X200000, // 自己終了タグ
			SpacedVal = 0X20000000, // 前の値の後へ空白だけを挟んで並べる値
			StmtHost = 0X400000, // 文の並び
			StmtTerminator = 0X800000, // 文の終端の綴りのトークン
			TransparentSection = 0X1000000 // 語を出さない本体
		}; // ノードの役割と構文事実の性質（各値が性質の集合のビット位置を表す）

		NodeId Parent = NoNode; // 親（根は無）
		NodeId Prev = NoNode; // 前の兄弟
		NodeId Next = NoNode; // 後の兄弟
		NodeId First = NoNode; // 最初の子
		NodeId Following = NoNode; // 構文の順で後に続く物（要素の区切を飛ばす）
		uint32_t Traits = 0; // 性質の和
		uint16_t RemovedBefore = 0; // 原文で直前に在り，構文正規化で除いた無名トークンの数
		uint16_t RemovedAfter = 0; // 原文で直後に在り，構文正規化で除いた無名トークンの数
	};

	// 記録のアンカーから配置の段が辿るノードの所属と役割毎のノードの列（同期が確定した記録の所属，整形仕様 4.2，8.5）
	struct AnchorMembership {
		NodeId Root = NoNode; // 構文の根
		size_t NodeCount = 0; // 構文のノード表の大きさ
		std::vector<std::pair<NodeId, NodeMembership>> Members; // アンカー・其の祖先・其れ等の子と，文中の記録のアンカーを含む最小の文・宣言（無ければ根）と空の本体の記録のアンカーの部分木の所属（番号順）
		std::vector<NodeId> OwnStmts; // 記録毎の，文中のコメントのアンカーを含む最小の文・宣言（無ければ根，原文順，文中の記録が無ければ空，文中でない記録は無）
		std::vector<NodeId> BlockFreeLines; // 囲みのコメントを置けないディレクティブの行を始めるノード（番号順）
		std::vector<NodeId> CodeBoundaries; // コードの境界のノード（番号順）
		std::vector<NodeId> CodeOpeners; // 埋込コードを開くトークンのノード（番号順）
		std::vector<NodeId> InlineTexts; // 地の文（本体の外の地の文を含む）のノード（番号順）
		std::vector<NodeId> OpaqueLines; // 読めなかった領域のノード（番号順，行形式のコメントが再読込で本文へ紛れる）
		std::vector<NodeId> OpenLiterals; // 閉じないリテラルの内容で終わるエラー領域のノード（番号順）
		std::vector<NodeId> ObservedDecls; // 値の綴り自体が観測される宣言のノード（番号順，値の途中の行形式のコメントが値へ紛れる）
		std::vector<NodeId> ProtectedRegions; // 行末コメントを本文へ取り込む要素とリテラル（番号順）
	};

	// 根から子へ辿る走査で決まるノードのドキュメントの所属
	struct DocTargetFacts {
		NodeId Decl = NoNode; // 所属する宣言
		NodeId Enclosing = NoNode; // アンカーの囲む本体の所有者
		NodeId Header = NoNode; // 親の走査で決まる見出の定義（前置の属性は其の後の定義）
		NodeId Anchor = NoNode; // 定義の先行する属性・ラッパーを含むアンカー
		bool IsReached = false; // 走査が訪れるか（根と，解析出来ない構文でない訪れた親の子）
		bool IsVisited = false; // 訪れて子へ進むか（解析出来ない構文でない）
		bool IsInDefBody = false; // 定義の本体の中か
		bool IsDef = false; // ノード自身がドキュメント化対象の定義か
	};

	// コメント経路が共有する，照会したノードと其の祖先だけのドキュメントの所属
	struct DocTargetTables {
		std::unordered_map<NodeId, DocTargetFacts> Facts; // ノード毎の走査で決まる所属
		std::unordered_map<NodeId, NodeId> Defs; // アンカー・ラッパー・見出のノードが属する定義
		std::unordered_map<NodeId, NodeId> SiteDefs; // ドキュメント化対象の定義毎の，定義自身・アンカーと其れを最初の子に持つ祖先（定義の頭）の定義
		std::unordered_map<NodeId, uint32_t> HeaderEnds; // 定義毎の見出を終える子の位置（無ければ子の数）
		std::unordered_map<NodeId, NodeId> LeadDefs; // 前置の属性毎の其れを見出に含む後の定義
	};

	// アンカーのノード毎のコメント記録の管理クラス（整形仕様 4.2，本文と配置は此処だけが持ち，中核の工程へ渡さない）
	class CommentRepository {
	private:

		// 記録へ直接アクセスするコメントの工程
		friend class ::CommentNormalizer;
		friend class CommentPlacer;
		friend class DocCommentSynchronizer;
		friend class DocCommentReader;
		friend class SourceProjector;

		using OutputChange = CommentOutput::Change; // 出力記法への変方
		using RemovedTokenCounts = std::unordered_map<NodeId, uint16_t>; // 原文でノードの隣に在り，構文正規化で除いた無名トークンの数（数の上限で飽和）

		// 登録語とエンコーディングの名前の範囲
		struct EncodingDecl {
			size_t Start; // 登録語の位置
			size_t NameStart; // 名前の始まり
			size_t NameEnd; // 名前の終わり
		};

		// 構文正規化がアンカーを隣のノードへ移して除いたノード（同期の入口で除いた無名トークンだけを数える）
		struct RemovedNeighbor {
			NodeId Removed; // 除いたノード
			NodeId Neighbor; // アンカーの移譲先
		};

		// 子所有の記録と埋込の順
		struct OwnedComments {
			size_t Ordinal; // 入力時に確定した親ドキュメントの埋込の順
			std::shared_ptr<const CommentRepository> Records; // 子が所有する記録
		};

		// 所属と本文世代を共有する記録と構造
		std::optional<DocTargetTables> TargetTables; // 同じ構文の同期と所属確定が共有する所属の控え
		std::vector<NodeId> DocTargets; // 所属確定済の説明対象
		std::vector<NodeId> PlacementTargets; // 確定した配置でドキュメントを置く位置（独立行の物と説明対象の前の文中の物は独立した行を置くノード，其の他は説明対象）
		AnchorMembership Membership; // 記録のアンカーから配置の段が辿るノードの所属
		std::vector<RemovedNeighbor> RemovedNeighbors; // 構文正規化が独立したコメントの先行のアンカーを後のノードの前へ移して除いたノード
		std::vector<RemovedNeighbor> RemovedFollowers; // 構文正規化が文中のコメントの先行のアンカーを前のノードの後へ移して除いたノード
		RemovedTokenCounts RemovedTokens; // 構文正規化で除いた無名トークンの移譲先毎の数（同期の入口で１度だけ数え，同期・説明対象・所属の記録が共有する）
		RemovedTokenCounts RemovedTokensAfter; // 構文正規化で除き，アンカーを前のノードの後へ移した無名トークンの移譲先毎の数（所属の記録が読む）
		std::shared_ptr<const CommentStructure> Structure; // 同じ本文世代の共有構造
		CommentRecordList Records; // 原文順の記録
		std::unordered_map<NodeId, std::vector<size_t>> AnchorIdx; // 同じ記録世代のアンカーのインデックス
		std::vector<DocumentationSite> DocumentationSites; // ドキュメント化対象の定義（原文順）
		MarkupReferences References; // 親がマークアップとして読む所有領域の，字へ換えた文字参照の対応
		std::unordered_map<NodeId, OwnedComments> OwnedChildren; // 子が所有する記録（通常記録の取得・同期・正規化へ公開せず，配置と静的解析だけが読む）
		// 記法の分解と出力記法の内部操作
		static std::string_view TrimTrailingSeparator(std::string_view Line); // 後の区切空白を除いたテキストの取得関数
		static std::optional<size_t> GetDecorationWidth(const std::string_view Line, const LineMark Mark, bool &IsDecorated); // 継続行の装飾と区切空白の長さの取得関数
		static uint32_t GetIndentWidth(std::string_view Head, uint32_t Width); // 字の並びの後の桁数の取得関数

		static std::vector<std::string> GetBlockLines(
			const NotationRules &Rules,
			const std::string_view Interior,
			const std::optional<DocumentFormId> Form,
			const LineMark Mark,
			const HeadingIndent Heading,
			const uint32_t Column,
			std::vector<uint32_t> &Indents
		); // 囲みの内側の論理行の取得関数

		static std::string GetHeadedLine(const std::string_view Line, const std::string_view Head); // 記号の一部の頭と本文の間の区切空白を揃えた論理行の取得関数
		static bool IsSymbolsOnly(const std::string_view Line); // 本文の無い記号だけの行かの判定関数

		static std::optional<EncodingDecl> FindEncodingDecl(
			const RegisteredLineForms &Forms,
			const std::string_view Text,
			const bool ShouldFindLast
		); // エンコーディング宣言の登録語と名前の範囲の取得関数

		static bool HasEncodingDecl(const RegisteredLineForms &Forms, const std::string_view Text); // 組として読めない注記のエンコーディングの宣言の判定関数

		static std::optional<std::vector<MagicCommentPair>> MagicCommentPairsOf(
			const RegisteredLineForms &Forms,
			std::string_view Text,
			const std::optional<size_t> MarkerAt = std::nullopt
		); // 実行時設定の組の並びの取得関数

		static CommentOutput OutputOf(const CommentRecord &Record); // 本文を保持出来る出力記法と変方の取得関数
		void CountRemovedTokens(const SyntaxModel &Syntax); // 構文正規化で除いた無名トークンの移譲先毎の数の確定関数
		void Reindex(); // 所有者が更新した記録のアンカーのインデックスの確定

	public:

		enum class LinePlacement : uint8_t {None, GeneralBlock, LineRecord, OtherLine}; // 配置の段が採用する行記法で置く記録の種類（整形仕様 8.5） // 行記法へ揃えない記録 // 一般の囲みとドキュメントでない位置のドキュメントの囲み // 論理行毎に記法を選ぶ採用記法の行コメントと埋込ドキュメントの独立した記録 // 採用しない行記法とドキュメントでない位置のドキュメントの行記法

		// 原文のエンコーディング宣言の位置と値の範囲
		struct EncodingHeader {
			size_t End = 0; // 処理系が宣言を読む範囲の終わり
			size_t FirstLineEnd = 0; // １行目の終わり
			size_t DeclarationStart = 0; // 最初の有効な宣言を含むコメントの始まり
			size_t NameStart = 0; // 最初の有効な名前の始まり
			size_t NameEnd = 0; // 名前の終わり（始まりと等しければ宣言無）
			bool IsOpen = false; // 宣言を持たず，処理系が宣言を読む行がテキストの後に残るか
		};

		// 行コメントの登録形の判定結果（整形仕様 5.1）
		struct RegisteredLineForm {
			std::optional<std::vector<MagicCommentPair>> Pairs; // 実行時設定の組の並び（組として読めない注記は無い）
			bool IsEncoding = false; // 処理系がエンコーディングの指定として読む形か
		};

		// 記録の記法とドキュメントの判定
		static bool IsBlockNotation(const CommentNotation Notation); // 囲みの記法かの判定関数
		static std::string_view GetBlockInterior(const CommentNotation Notation, const std::string_view Text); // 囲みの開始記号と終端記号の内側の取得関数
		static bool IsEmptyBlock(const CommentNotation Notation, const std::string_view Text); // 本文の無い囲みかの判定関数
		static bool IsClosedBlockRun(const CommentRecord &Record, const CommentNotation Notation); // 論理行毎に閉じた囲みの並びで合成する記録かの判定関数
		static const NotationRules &GetRulesOf(const CommentRecord &Record); // 記録の記法の定義の取得関数
		static bool IsMemberDoc(const NotationRules &Rules, const CommentRecord &Record); // 前のメンバーのドキュメントかの判定関数
		static void ConvertDoc(const NotationRules &Rules, CommentRecord &Record); // ドキュメントの記法の記録の通常コメントへの変換関数
		static bool IsContentless(const CommentRecord &Record); // 空のコメントかの判定関数
		static bool IsVanishing(const CommentRecord &Record); // 正規化で本文が空に為り，出力に残らないコメントかの判定関数
		static bool IsDirectiveNotation(const CommentNotation Notation); // 記号自体を内容とするディレクティブ記法かの判定関数
		// コメント記法と本文の共通操作
		static std::string_view GetEncodingName(const RegisteredLineForms &Forms, const std::string_view Text); // 登録定義に従うエンコーディング宣言の値の取得関数
		static std::string_view TrimLeadingSeparator(std::string_view Line); // 前の区切空白を除いたテキストの取得関数
		static std::string_view GetOpenerOf(const CommentNotation Notation); // 記法の開始記号の取得関数
		static std::string_view GetCloserOf(const CommentNotation Notation); // 記法の終端記号の取得関数
		static std::string_view GetEscapedCloserOf(const CommentNotation Notation); // 終端記号を含み，コメントを閉じない本文の綴りの取得関数
		static size_t GetLeadingSize(const NotationRules &Rules, const std::string_view Text); // テキストの先頭に在るコメントの長さの取得関数

		static EncodingHeader ReadEncodingHeader(
			const ReadingRules &Reading,
			const RegisteredLineForms &Forms,
			const std::string_view Text
		); // 原文から処理系が読むエンコーディング宣言の位置と値の範囲を得る関数

		static std::pair<std::string_view, std::string_view> ReadShebangEncoding(const ReadingRules &Reading, std::string_view Line); // シバンの先の指定と後の指定のエンコーディングの値を得る関数
		static LinePlacement GetLinePlacementOf(const CommentRecord &Record, const bool IsDoc); // 配置の段が採用する行記法で置く記録の種類の取得関数
		static bool IsKeptNotation(const NotationRules &Rules, const CommentNotation Notation); // 入力の記号を保つ記法かの判定関数
		static CommentNotation GetOutputNotationOf(const CommentRecord &Record); // 出力記法の取得関数（記録をコピーしない）
		static bool IsLineHeadWord(const std::string_view Line, const std::string_view Word); // 行頭の語かの判定関数
		static std::string_view GetSymbolHeadOf(const CommentRecord &Record, const std::string_view Body); // 開始記号の一部として密着させる本文の先頭の取得関数

		static RegisteredLineForm RegisteredLineFormOf(
			const RegisteredLineForms &Forms,
			const std::string_view Text,
			const std::optional<size_t> MarkerAt = std::nullopt,
			const std::optional<bool> HasEncoding = std::nullopt
		); // 行コメントの登録形の判定関数

		static bool WouldJoinEncodingDecl(
			const RegisteredLineForms &Forms,
			const std::string_view Text,
			const size_t GapStart,
			const size_t GapEnd
		); // 空白を除くとエンコーディング宣言に為る区切かの判定関数

		static std::vector<size_t> GetRegisteredSentenceStarts(
			const RegisteredLineForms &Forms,
			const std::string_view Text,
			const std::span<const size_t> Starts
		); // 行記法の登録形へ読み替わる後続文の開始位置の取得関数

		static CommentNotation NotationOf(const NotationRules &Rules, const std::string_view Text, const bool IsSrcHead); // コメント記法の判定関数
		static CommentNotation GetGroupNotationOf(const CommentRecord &Record, const bool IsDoc); // グループを纏める記法の取得関数
		static void ResolveOutput(CommentRecord &Record); // 本文世代の出力記法の確定関数
		static CommentNotation GetOuterNotationOf(const CommentRecord &Record); // 内側のドキュメントに対応する外側の記法の取得関数
		static void ResolveOuterOutput(CommentRecord &Record); // 説明対象の前へ置く内側のドキュメントの出力記法の確定関数
		static void Decompose(CommentRecord &Record, const std::string_view Preceding); // 原文の形のテキストから記号と区切空白を除いた本文への分解関数
		static std::string Compose(const CommentRecord &Record); // 記号と本文の合成関数
		static void AttachRules(const NotationRules &Rules, CommentRecord &Record); // 記録への記法の定義と入力のドキュメント形式の記録関数
		static bool HasLineCommentBreak(const NotationRules &Rules, const std::string_view Text); // 行コメントを途中で終える LF 以外の改行を含むかの判定関数
		static bool CanHoldInLineComment(const NotationRules &Rules, const std::string_view Body, const bool IsDecoded = false); // 論理行の本文を行コメントで保てるかの判定関数

		static bool IsPlainLineText(
			const NotationRules &Rules,
			const std::string_view Text,
			const CommentNotation Notation,
			const bool CanBeEncodingHeader
		); // 通常コメントの行のテキストかの判定関数

		static bool IsBlockLineDoc(const CommentRecord &Record); // 囲みのドキュメントへ揃える行形式のドキュメントかの判定関数
		static bool CanFrame(const NotationRules &Rules, const std::string_view Text); // 本文を囲みのドキュメントへ入れれるかの判定関数

		static std::optional<CommentNotation> FindDocNotation(
			const NotationRules &Rules,
			const DocumentFormId Form,
			const bool IsInner,
			const bool IsBlock
		); // 同じドキュメント形式と説明対象を持つ行記法又は囲記法の取得関数

		static std::vector<CommentGroupId> MembershipOf(const std::span<const CommentRecord> Records, const BoolView IsDocs); // グループの所属の取得関数
		static CommentRecord GetOutputFormOf(const CommentRecord &Record); // 出力記法の記録の取得関数
		// 確定した記録と共有構造の読取・更新操作
		const CommentStructure *GetStructure() const; // 未判定を含む共有構造の取得関数
		const CommentStructure &GetOutputStructure() const; // 出力記法の共有本文構造の取得関数
		const CommentRepository &GetOwnedChild(const NodeId Region) const; // 所有領域の子が所有する記録の取得関数
		CommentRecordList Get(const NodeId Anchor) const; // アンカーに属する記録を原文順に取得する操作
		std::span<const CommentRecord> GetRecords() const; // 全ての記録の取得関数
		std::span<const DocumentationSite> GetDocumentationSites() const; // ドキュメント化対象の定義の取得関数
		std::span<const NodeId> GetDocTargets() const; // 所属確定済の説明対象の取得関数
		std::span<const NodeId> GetPlacementTargets() const; // 配置確定済の説明対象の取得関数
		const AnchorMembership &GetMembership() const; // 記録のアンカーから配置の段が辿るノードの所属の取得関数
		void AddDocSite(const DocumentationSite &Site); // ドキュメント化対象の定義の追加関数
		void Add(CommentRecord &&Record); // 記録の追加関数
		void Update(CommentRecordList &&Replacement); // 記録の差替関数
		void SetStructure(CommentStructure &&Replacement); // 本文構造の確定関数
		std::span<CommentRecord> EditRecords(); // 本文更新段の記録の取得関数
		void SetReferences(MarkupReferences Found); // 字へ換えた文字参照の対応の設定関数
		void Remap(const RewriteTrace &Trace); // アンカーの移譲の適用関数
		void RecordMembership(const SyntaxModel &Syntax); // 記録のアンカーから配置の段が辿るノードの所属の記録関数
	};
} // namespace Core
