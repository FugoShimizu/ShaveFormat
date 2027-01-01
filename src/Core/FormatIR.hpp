#pragma once

#include "NodeId.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include "../Util/LayoutTypes.hpp"
#include "../Util/MarkupReferences.hpp"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Core {
	// 中間表現の範囲外を表すマーカー
	inline constexpr uint32_t NoGroup = std::numeric_limits<uint32_t>::max(); // グループの無いマーカー
	inline constexpr uint32_t NoItem = std::numeric_limits<uint32_t>::max(); // 要素・位置の無いマーカー
	inline constexpr uint32_t NoDetail = std::numeric_limits<uint32_t>::max(); // 属性の無いマーカー

	enum class FormatItemKind : uint8_t {
		AnchorBegin, // ノードへ戻れる出力上のアンカーの開始
		AnchorEnd, // アンカーの終了
		BlankLine, // 構造から決めた空行
		DeclBegin, // 行幅に依り複数の宣言へ分ける統合宣言の開始（行分割仕様 3.1）
		DeclEnd, // 統合宣言の終了
		DeclPart, // 統合宣言の部分の開始（次の部分又は統合宣言の終了迄が其の部分）
		GroupBegin, // 共通の選択単位の開始
		GroupEnd, // 共通の選択単位の終了
		HardBreak, // 必須の改行
		IfBrokenBegin, // 指定したグループの選択形だけ出す断片の開始
		IfBrokenEnd, // 断片の終了
		IndentBegin, // 構文上の本体又は継続範囲の深さの開始
		IndentEnd, // 深さの終了
		OwnedRegion, // 所有領域の出力を置く位置（アンカーのノードの所有領域の行を配置の段が此の深さへ置く）
		SoftBreak, // 平坦時と折返時の表現を持つ選択可能な境界（最も内のグループに所属する）
		Space, // トークンの区切又は規約が要求する空白
		Token, // デコード済のトークン又は規則から生成する固定トークン
		Verbatim // 変更不能な値・照合対象
	}; // ドキュメント順の要素の種類（整形仕様 7.1）

	enum class DeclPartRole : uint8_t {Prefix, Name, Separator, Middle, Val, Tail, Borrow, Type, Rest, Terminator}; // 統合宣言の部分の役割 // 共有する接頭部 // 宣言子の名前（宣言子を丸ごと並べる宣言は宣言子） // 宣言子の区切 // 共有する中間部 // 初期化子 // 共有する終端部 // 後続の宣言子の型注釈を借りる位置（内容を持たず，借りる型注釈は其の後で最初の型注釈） // 前の宣言子が借りる型注釈の始まり // 借りられる型注釈の後の宣言子の残り // 後に宣言が続く区分だけで出す終端
	enum class GeneratedToken : uint8_t {None, BlockClose, BlockOpen, CallClose, CallOpen, ListSeparator, StmtTerminator}; // 規則から生成したトークンの構文上の種類 // ノード由来のトークン又はトークン以外の要素 // 本体を閉じる波括弧 // 本体を包む開波括弧 // 呼出又は一覧を閉じる丸括弧 // 呼出又は一覧を開く丸括弧 // 展開した並びの末尾の区切 // 規則から補う文の終端

	// 共有領域の中の連続範囲（テキストのバイトの範囲）
	struct FormatRange {
		uint32_t Begin = 0; // 先頭の位置
		uint32_t Size = 0; // 要素の数
	};

	// ドキュメント順の要素が持つ固定の性質
	inline constexpr uint8_t HasNewlineTrait = 0X1; // テキストに改行を含む
	inline constexpr uint8_t IsActivatedWhenFlatTrait = 0X2; // 条件付断片が平坦時に有効
	inline constexpr uint8_t HasHeadContentTrait = 0X4; // 先頭行に内容が在る
	inline constexpr uint8_t HasTailContentTrait = 0X8; // 末尾行に内容が在る
	inline constexpr uint8_t HasCodeNewlineTrait = 0X10; // 逐語の改行がコードの境界に為る
	inline constexpr uint8_t HasBlankNewlineTrait = 0X20; // 逐語の改行を空行の比較で数える
	inline constexpr uint8_t HasCodeTraits = HasHeadContentTrait | HasTailContentTrait | HasCodeNewlineTrait | HasBlankNewlineTrait; // コードの内容か改行を持つ（テキストが在って何れも立たない逐語は，通常のコメントだけを持つ）
	inline constexpr uint8_t IsBlockAnchorTrait = 0X40; // 語で閉じる構文のアンカー
	inline constexpr uint8_t IsElementTextTrait = IsBlockAnchorTrait; // 空白保持要素でない要素の本文の逐語（アンカーだけが使うビットを，逐語では此の性質に使う）
	inline constexpr uint8_t IsPreformattedTrait = IsActivatedWhenFlatTrait; // 空白保持要素の本文の逐語（条件付断片だけが使うビットを，逐語では此の性質に使う）
	inline constexpr uint8_t IsTokenGapTrait = 0X80; // コードのトークンの間の空白と改行だけの逐語
	// 行分割が要素へ書き込む採否
	inline constexpr uint8_t IsHiddenResolution = 0X1; // 出さない要素（選ばなかった形の断片，行端の区切空白）
	inline constexpr uint8_t IsBrokenResolution = 0X2; // 展開を選んだグループ又は改行に為る選択可能な境界
	// 列の完了時に要素へ書くアンカーのノードの性質（配置の段が構文を読まずに使う）
	inline constexpr uint8_t IsSectionHeaderRole = 0X1; // 名前付の節見出のノード
	inline constexpr uint8_t IsIndentedBodyRole = 0X2; // インデントで閉じる本体のノード
	inline constexpr uint8_t IsLiteralRole = 0X4; // 配置で本文の内部を保護するリテラルのノード
	inline constexpr uint8_t IsStmtTerminatorRole = 0X8; // 文の終端のトークン
	inline constexpr uint8_t IsCommaRole = 0X10; // カンマのトークン
	inline constexpr uint8_t IsEmptyRegionRole = 0X20; // コード０行の子の所有領域のノード
	inline constexpr uint8_t IsOpenEndingRole = 0X40; // 終端契約の改行を補わずに終えるドキュメントの最後の要素
	inline constexpr uint8_t IsCodeEdgeRole = 0X80; // 埋込コードのタグを開く境界（地の文を挟む境界は前のタグの終了の区切で始まる）

	// ドキュメント順の要素（整形仕様 7.1，グループ・深さ・アンカー・条件付断片・統合宣言は開始と終了の対で表す）
	struct FormatItem {
		FormatItemKind Kind = FormatItemKind::Token; // 要素の種類
		GeneratedToken Generated = GeneratedToken::None; // 規則から生成したトークンの種類
		uint8_t Traits = 0; // 固定の性質の和
		uint8_t Resolution = 0; // 行分割の採否の和（列の完了前は此の要素の後で閉じる包みの数）
		uint8_t Form = 0; // グループの生成形式の操作（`FormOperation` に１を足した値，無は０）又は統合宣言の部分の役割
		uint8_t Roles = 0; // アンカーのノードの性質の和（列の完了時に書く）
		uint16_t Shapes = 0; // ノードのトークン・逐語の端のトークンの形の和（`CodePiece::Shape`, 列の完了時に書く）
		uint32_t Group = NoGroup; // 後行順のグループ番号（グループ・条件付断片の参照先・選択可能な境界と，展開時だけ内容を深くする範囲の所属）
		NodeId Node = NoNode; // アンカーのノード（トークンの葉と逐語領域は其のテキストの要素自身がアンカーを兼ねる）
		FormatRange Text{}; // トークン・分離記法・逐語のテキストと，選択可能な境界の平坦時のテキスト
		uint32_t Match = NoItem; // 対の相手の列の位置（統合宣言の部分は次の部分又は終了の位置，列の完了前は区間で後に繋いだ要素の番号）
		uint32_t Detail = NoDetail; // 一部の要素だけが持つ属性の番号（無ければ無）
	};

	using FormatItemList = std::deque<FormatItem>; // 作った要素を位置を動かさずに置く格納（番号で引き，追加で既存の要素を移さない）

	// ドキュメント順の一部の要素だけが持つ属性（グループの開始は決定単位の種類と参照先を生成形式から引いた値を持つ）
	struct FormatItemDetail {
		uint32_t UnitOwner = NoGroup; // 同時に確定する決定単位の代表のグループ
		uint32_t Prefix = NoGroup; // 継続括弧又は制御見出の連鎖で参照する外側のグループ
		uint32_t Annotation = NoGroup; // 右辺より先にラッパーを確定する型注釈の継続グループ
		uint32_t ExpansionDependency = NoGroup; // 此のグループの展開を必要とする先行グループ
		uint32_t Provider = NoGroup; // 測定区間に条件付断片を持ち，先に確定する後続のグループ
		NodeId Before = NoNode; // 空行の規則の前の宣言
		NodeId After = NoNode; // 空行の規則の後の宣言
		bool IsForced = false; // 構造種別の違い等で常に空行を置く規則か
		bool IsChainBody = false; // 本体が制御見出の連鎖か
		bool IsCodeTag = false; // 埋込コードのタグの全体で改行を選ぶグループか
		bool IsContinuationContent = false; // 継続単位の括弧外の候補を所有するか
		bool IsContinuationList = false; // 継続括弧と要素区切を同じコンテナーとして選ぶか
		bool IsContinuationMember = false; // 後続のコンテナーより先に確定するメンバー参照か
		bool IsContinuationType = false; // 型の内側の評価で未確定の継続境界を保つか
	};

	// 所有領域の要素の属性（所有領域のノード毎の子のコードと，子の末尾の独立行の行先とする閉タグ）
	struct RegionAttribute {
		NodeId Node = NoNode; // 所有領域のノード
		std::shared_ptr<const LaidOutCode> Code; // 子が確定したコード
		NodeId Close = NoNode; // 所有領域と同じ親の閉タグ（無ければ無）
	};

	// 幅非依存の中間表現（整形仕様 7.1，要素は作った位置から動かさず，ドキュメント順の列は要素の番号で表す）
	struct FormatIR {
		FormatItemList Items; // 作った順に置き，置いた位置から動かさない要素（列から外した要素も残る）
		std::vector<FormatItem *> Sequence; // ドキュメント順の列（作った位置の要素への参照）
		std::vector<FormatItemDetail> Details; // 一部の要素だけが持つ属性
		std::string Texts; // 共有するテキスト
		std::vector<RegionAttribute> Regions; // 所有領域の要素の属性（列の順）
		uint32_t GroupCount = 0; // グループの数（番号は後行順）
		const FormatItem &At(const uint32_t Pos) const; // 列の位置の要素の参照関数
		uint32_t GetSize() const; // 列の長さの取得関数
		std::string_view GetTextOf(const FormatItem &Item) const; // 要素のテキストの取得関数
		const FormatItemDetail &GetDetailOf(const FormatItem &Item) const; // 要素の属性の取得関数
		FormatItem &At(const uint32_t Pos); // 列の位置の要素の変更関数
		void Encode(const MarkupReferences &References); // 要素のテキストの文字参照への変換関数
		FormatIR &operator=(const FormatIR &Other); // コピー代入演算子（列の参照を複製した要素へ付け替える）

		FormatIR &operator=(FormatIR &&Other) noexcept = default; // ムーブ代入演算子

		FormatIR(const FormatIR &Other); // コピーコンストラクター（列の参照を複製した要素へ付け替える）

		FormatIR(FormatIR &&Other) noexcept = default; // ムーブコンストラクター
		FormatIR() = default; // コンストラクター（空の中間表現）
	};

	// 一部の要素の出現毎に生成形式から決まる属性（グループの開始と空行の規則が要素と共に書く）
	struct ItemAttributes {
		uint32_t ExpansionDependency = NoGroup; // 此のグループの展開を必要とする先行グループ
		NodeId BodyParent = NoNode; // 幅で包む本体の構文上の親
		NodeId Before = NoNode; // 空行の規則の前の宣言（何方かが複数行なら空行を置く）
		NodeId After = NoNode; // 空行の規則の後の宣言
		bool IsForced = false; // 構造種別の違い等で常に空行を置く規則か
		bool IsChainBody = false; // 本体が制御見出の連鎖か
		bool IsCodeTag = false; // 埋込コードのタグの全体で改行を選ぶグループか
	};

	// ドキュメント順に繋いだ要素の区間（無ければ両端が無）
	struct FormatSpan {
		uint32_t First = NoItem; // 先頭の要素の番号
		uint32_t Last = NoItem; // 末尾の要素の番号
	};

	// 中間表現をドキュメント順の列として書く書込器（整形仕様 7.1，行分割仕様 2.4）
	// 要素は作った時に１度だけ書き，組立の区間を前後の要素の番号で繋いで順を表す
	// 包みの開始と親が前に置く要素は区間の前へ定数時間で繋ぎ，完了時に列を１度辿って位置・対・所属・決定単位の参照先を付ける
	class FormatWriter {
	private:

		// 開始と終了の対の内側の文脈（列へ置いた開始の要素毎に積む）
		struct Context {
			FormatItemKind Kind = FormatItemKind::AnchorBegin; // 開始の要素の種類
			uint32_t Enclosing = NoGroup; // 外側のグループ
			uint32_t Cond = NoGroup; // 条件付断片のグループ
			NodeId Control = NoNode; // 見出と本体を対応付ける制御構文
			bool IsBody = false; // 制御本体の内側か
			uint32_t Segment = 0; // 開始時の必須境界の区間
			uint32_t Entry = 0; // グループの開始順
			uint32_t Continuation = NoGroup; // 所属する継続単位
			int ContinuationDepth = 0; // 継続単位へ入った時の括弧の深さ
			uint32_t ChainPrefix = NoGroup; // 直に囲む連鎖本体のグループ
			uint32_t Begin = NoItem; // 開始要素の位置
			uint32_t ParentGroup = NoGroup; // グループの開始時の外側のグループ
			uint32_t Part = NoItem; // 統合宣言の直前の部分の位置
			uint32_t Names = 0; // 統合宣言の名前の部分の数
			uint32_t Vals = 0; // 統合宣言の初期化子の部分の数
		};

		// 生成元のグループ毎の構造と生成形式の記録
		struct GroupRecord {
			uint32_t Entry = 0; // 最後の出現の開始順
			uint32_t Parent = NoGroup; // 最後の出現を囲むグループ
			uint32_t Prefix = NoGroup; // 継続括弧又は制御見出の連鎖で参照する外側のグループ
			uint32_t Annotation = NoGroup; // 先にラッパーを確定する型注釈のグループ
			uint32_t ExpansionDependency = NoGroup; // 展開を必要とする先行グループ
			uint32_t Detail = NoDetail; // 列の属性の番号
			uint32_t Rank = NoGroup; // 後行順の番号
			uint8_t Form = 0; // 生成形式の操作に１を足した値（制御本体と継続括弧だけ）
			bool IsSeen = false; // 出現したか
			bool IsChainBody = false; // 本体が制御見出の連鎖か
			bool IsCodeTag = false; // 埋込コードのタグの全体で改行を選ぶグループか
			bool IsContinuationContent = false; // 継続単位の括弧外の候補を所有するか
			bool IsContinuationList = false; // 継続括弧と要素区切を同じコンテナーとして選ぶか
			bool IsContinuationMember = false; // 後続のコンテナーより先に確定するメンバー参照か
			bool IsContinuationType = false; // 型の内側の評価で未確定の継続境界を保つか
		};

		// 見出の所属区間とグループ列
		struct HeaderRecord {
			std::vector<uint32_t> Groups; // 同じ見出の区間に属するグループの出現順
			uint32_t Segment = 0; // 必須境界で区切った区間
		};

		// 書く列と其の構文
		FormatIR Result; // 作った要素と完了時の列
		const SyntaxModel &Syntax; // 読取専用の構文
		// 要素の属性
		std::vector<ItemAttributes> Attributes; // グループの開始と空行の規則の属性（要素の属性の番号で引く）
		size_t PendingEnds = 0; // 列の完了時に置く包みの終了の数
		// 列へ置いた要素の文脈と決定単位の材料
		std::vector<Context> Contexts; // 開いて居る開始の文脈の積（先頭は根）
		std::vector<GroupRecord> Records; // 生成元の番号で引くグループの記録
		std::unordered_map<NodeId, HeaderRecord> Headers; // 制御構文毎の見出の区間
		std::unordered_map<NodeId, uint32_t> AnnotationGroups; // 代入毎の型注釈の継続グループ
		std::vector<std::pair<uint32_t, uint32_t>> UnitMembers; // 代表と所属するグループ（生成元の番号）
		std::vector<std::pair<uint32_t, uint32_t>> LeftDependencies; // 左の境界の受手と条件付断片のグループ
		std::vector<std::pair<uint32_t, uint32_t>> RightDependencies; // 右の境界の受手と条件付断片のグループ
		std::vector<uint32_t> PendingConditions; // 右の境界を待つ条件付断片のグループ
		std::vector<uint32_t> GroupEnds; // グループの終了の位置（列の順）
		std::vector<uint32_t> GroupRefs; // 生成元のグループの番号を持つ要素の位置
		uint32_t PrevBoundary = NoGroup; // 直前の通常境界のグループ
		uint32_t Segment = 0; // 必須境界で区切った区間の番号
		uint32_t NextEntry = 0; // 次のグループの開始順
		int Depth = 0; // 開閉の符号付の差の累積（外側から続く断片の負の深さも保持）
		static uint16_t GetEdgeShapesOf(const SyntaxModel &Syntax, const NodeId Node); // ノードの端のトークンの形の取得関数
		Context Inherit() const; // 開始の要素の内側の文脈の取得関数
		uint32_t &LinkOf(const uint32_t Id); // 要素の後の要素の番号の参照関数
		void Describe(FormatItem &Item); // 配置の段が読むノードの性質と端の形の書込関数
		void Place(FormatItem &Item); // 要素の列への配置関数
		void PlaceEnds(const uint32_t Count); // 包みの終了の列への配置関数
		GroupRecord &RecordOf(const uint32_t Group); // 生成元のグループの記録の取得関数
		void RecordBoundary(const uint32_t Group, const uint32_t Cond, const bool IsHard); // 条件付断片の境界の記録関数
		void Close(const FormatItemKind Opening, FormatItem &Item); // 終了の要素の配置と開始との対応付関数

	public:

		// テキストの共有
		FormatRange Keep(const std::string_view Text); // テキストの追加関数
		// 要素の作成と区間の繋ぎ
		uint32_t Write(const FormatItem &Item, const ItemAttributes &Attribute = ItemAttributes()); // 要素の作成関数
		FormatItem &Edit(const uint32_t Id); // 作った要素の変更関数
		void Append(const uint32_t Id, FormatSpan &Span); // 区間の末尾への要素の接続関数
		void Prepend(const uint32_t Id, FormatSpan &Span); // 区間の先頭への要素の接続関数
		void Join(const FormatSpan &Tail, FormatSpan &Span); // 区間の末尾への区間の接続関数
		void Insert(const uint32_t After, const FormatSpan &Inserted, FormatSpan &Span); // 区間の中の要素の後への区間の接続関数
		void Unlink(const uint32_t Before, const uint32_t Last, FormatSpan &Span); // 区間からの要素の範囲の切離関数
		void CloseAfter(const FormatItemKind Kind, FormatSpan &Span); // 区間を包む開始の終了の配置関数
		FormatIR Finish(const FormatSpan &Root); // 列の完了関数

		explicit FormatWriter(const SyntaxModel &NormalizedSyntax); // コンストラクター（構文を読んで空の列を作る）
	};

	// 出力順の位置（統合宣言を区分した時だけ要素の順と異なる）
	struct FormatOrderEntry {
		uint32_t Element = NoItem; // 要素の列の位置（宣言の間の改行は無）
		bool IsRepeated = false; // 元の要素とは別の宣言で再び出す共有部分又は型注釈のコピーか
	};

	// 全ての選択を解決した中間表現（整形仕様 7.1，未解決の選択を持たず，採否は要素へ書き込む）
	struct BrokenIR {
		FormatItemList Items; // 採否を書き込んだ要素（中間表現から引き継ぐ）
		std::vector<FormatItem *> Sequence; // ドキュメント順の列（作った位置の要素への参照）
		std::vector<FormatItemDetail> Details; // 一部の要素だけが持つ属性
		std::string Texts; // 中間表現から引き継いだテキスト
		std::vector<FormatOrderEntry> Order; // 統合宣言を区分した時の出力順（区分が無ければ空で，要素の順に出す）
		std::vector<uint8_t> OrderResolution; // 出力順の位置毎の採否（区分が無ければ空）
		std::vector<bool> IsMultilineDecl; // 解決済の要素の出力時に確定した複数行の宣言（ノード番号で引く）
		DeclRowTable DeclRows; // 幅で２つ以上の宣言へ分けた統合宣言毎の，各宣言の最初の宣言子の番号
		std::vector<RegionAttribute> Regions; // 中間表現から引き継いだ所有領域の要素の属性
		const FormatItem &At(const uint32_t Pos) const; // 列の位置の要素の参照関数
		uint32_t GetSize() const; // 列の長さの取得関数
		std::string_view GetTextOf(const FormatItem &Item) const; // 要素のテキストの取得関数
		const FormatItemDetail &GetDetailOf(const FormatItem &Item) const; // 要素の属性の取得関数
		bool IsMultiline(const NodeId Node) const; // 複数行の宣言かの判定関数
		BrokenIR &operator=(const BrokenIR &Other); // コピー代入演算子（列の参照を複製した要素へ付け替える）

		BrokenIR &operator=(BrokenIR &&Other) noexcept = default; // ムーブ代入演算子

		BrokenIR(const BrokenIR &Other); // コピーコンストラクター（列の参照を複製した要素へ付け替える）

		BrokenIR(BrokenIR &&Other) noexcept = default; // ムーブコンストラクター
		BrokenIR() = default; // コンストラクター（空の解決済の中間表現）
	};
} // namespace Core
