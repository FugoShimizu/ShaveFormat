#pragma once

#include "FormatIR.hpp"
#include "NodeId.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include <algorithm>
#include <array>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <initializer_list>
#include <memory>
#include <memory_resource>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Core {
	// 正規化した構文から幅非依存の中間表現を生成するクラス（整形仕様 4.1，7.1）
	class Canonicalizer {
	private:

		friend struct CanonicalizerAccess; // フレームの領域と文脈の要約の判定を検査から照合する

		// 構築と空白の作業型
		struct SpacingCandidates; // 各照会元の空白規則の候補
		struct SpacingPair; // 記号の組の固定の候補と密着条件

		// 定義の組で引く空白候補の列
		using SpacingPairRow = std::pmr::vector<SpacingPair>; // 後の記号の定義の番号で引く行
		using SpacingRoleIdx = std::array<SpacingCandidates, static_cast<size_t>(Role::Count)>; // 役割から引く固定のインデックス

		enum class BreakSide : uint8_t {None, Head, Tail}; // トークンの折返位置 // 折返無 // トークンの前 // トークンの後
		enum class SpacingSite : uint8_t {Parent, Cur, Following, CurToken, FollowingToken, FollowingEdge, Count}; // 規則の照会元（ノード・トークン・端の照会の並びを表し，種類別のインデックスの添字にも使う為に順を保つ）
		enum class CodeTagLayout : uint8_t {None, Flat, Broken, Chosen, Ranged, Spanning}; // 埋込コードのタグの中の改行の配置（整形仕様 7.2.2） // タグの境界でない // 改行を置かず，開きの後と閉じの前を空白とする // 開きの後と閉じの前を必須改行とする // 開きの後と閉じの前を，中身と同じグループの選択可能な境界とする // 中身が１つの部分木に纏まらず，開きの後と閉じの前だけを，タグの全体が１行に収まるかで選ぶグループの境界とする // 閉じが開きと別の並びに在り，開きの後と閉じの前を，中身の文を包む同じグループの選択可能な境界とする

		enum class SpacingRule : uint8_t {
			AttachedPostfix,
			TokenFusion,
			Deconstruction,
			AwaitOperand,
			CodeBoundary,
			AlternateColon,
			IndivisibleType,
			SelectorOperands,
			RenderedContent,
			NumericUnit,
			WordArrayElements,
			EmptyStmt,
			CaptureElements,
			ControlBody,
			GeneratorName,
			IndivisibleSyntax,
			AttributesAndTypes,
			CastBoundary,
			LiteralInterior,
			WordInfixOperator,
			CompositeBrace,
			MacroRuleBody,
			ElementAttachment,
			AnnotationArgs,
			LambdaParams,
			ListCall,
			GenericArgs,
			ListOpen,
			ExceptionStar,
			PostfixPtr,
			PtrDeclarator,
			PrefixOperator,
			PostfixOperator,
			ConditionalColon,
			OptionalAndRange,
			BinaryOperands,
			TagInterior,
			TightAssignment,
			DestructorName,
			SpacedAssignment,
			BodyInterior,
			AttachedSeparator,
			AfterSeparator,
			PipeDelimiter,
			BeforeColon,
			KeywordAndInt,
			MemberAccess,
			ArrowOperator,
			TypeBody,
			BodyBrace,
			ValCall,
			TypeQuery,
			DeclParen,
			KeywordParen,
			Count
		}; // 意味保存・構文の区切・融合・通常の名前の順で選ぶ空白規則

		// 記号の組だけで決まる候補と密着の条件（親・名前付の条件は境界で照合する）
		struct SpacingPair {
			uint64_t Candidates = 0; // 前後のトークン全体が選ぶ候補の和
			bool IsCurAttached = false; // 前の無名トークンに常に密着するか
			bool IsFollowingAttached = false; // 後の無名トークンへ常に密着するか
			bool IsKnown = false; // 此の記号の組を合成済か
		};

		// １つの定義が各照会元で選ぶ規則（同じ順位の定義は１つの `switch` の分岐だけを共有する）
		struct SpacingCandidates {
			std::array<uint64_t, static_cast<size_t>(SpacingSite::Count)> Masks{}; // 固定の順位を位とした候補
			size_t PairIndex = 0; // 記号の組の表の番号（定義無は０）
		};

		// 組立の端の要素（平坦時に字を持つ葉又は行端空白の平坦形と其のトークンのノード）
		struct EdgeItem {
			uint32_t Item = NoItem; // 葉の要素の識別番号（端の無い組立は無）
			NodeId Node = NoNode; // トークンのノード
			FormatItemKind Kind = FormatItemKind::Token; // 葉の要素の種類
			GeneratedToken Generated = GeneratedToken::None; // 規則から生成したトークンの種類
			// 要素を作る時に記録した両端の字
			unsigned char FirstChar = '\0';
			unsigned char LastChar = '\0';
			// 原文のトークン全体と末尾の改行・空白の事実
			bool IsWholeToken = false;
			bool DoesEndWithNewline = false;
			bool DoesEndWithSpace = false;
			bool ShouldBreakAfter = false; // ヒアドキュメント，行を占めるディレクティブ・ドキュメントコメントのトークン，行コメント又は後の括弧と分ける属性の終端として後続のトークンの前に改行を要するか
			bool IsCodeEdge = false; // 埋込コードのタグの開きの後に置いた，改行か其の選択可能な境界か
			bool ShouldBreakBefore = false; // 行を占めるディレクティブ又はドキュメントコメントのトークンの先頭として前のトークンの後に改行を要するか
		};

		// 組立の開いた深さの範囲（内容が来た時に開始を書く）
		struct OpenRange {
			uint32_t Before = NoItem; // 開始の直前の要素の番号（区間の先頭なら無）
			uint32_t Begin = NoItem; // 書いた開始の要素の番号
			bool IsWritten = false; // 開始を書いたか
			bool IsFirm = false; // 条件付断片以外の内容を持つか
			bool IsConditional = false; // 組立のグループを展開した時だけ内容を深くするか
		};

		// 組立の完了時に所属グループを決めるか省く要素の並び（条件付断片と，其れだけを持つか展開時だけ深くする範囲の開始又は終了）
		struct ConditionalRun {
			uint32_t Before = NoItem; // 並びの直前の要素の番号（書いた時に区間の先頭なら無）
			uint32_t First = NoItem; // 並びの最初の要素の番号
			uint32_t Last = NoItem; // 並びの最後の要素の番号
		};

		// 条件付断片の部品（展開時又は平坦時だけ出すトークン・空白・必須改行）
		struct FragmentPart {
			FormatItemKind Kind = FormatItemKind::Token; // 部品の種類
			GeneratedToken Generated = GeneratedToken::None; // 規則から生成したトークンの種類
			std::string_view Text{}; // 部品のテキスト
		};

		// 空行の規則（前後の宣言の何方かが複数行か，常に置くか）
		struct BlankRule {
			NodeId Before = NoNode; // 前の宣言
			NodeId After = NoNode; // 後の宣言
			bool IsForced = false; // 常に空行を置くか
			const BlankRule *Next = nullptr; // 前の宣言と同じ行で続き前の単位の一部としたエラー領域を前とする，同じ位置の規則（無ければ無）
		};

		// エラー領域の括弧が開いた本体に対する子の位置
		struct ErrorBodyPos {
			bool IsOpener = false; // 後のエラー領域で閉じる括弧を開くか
			bool IsCloser = false; // 前のエラー領域が開いた括弧を閉じるか
			bool IsInStmts = false; // 文を並べる本体の中に在るか
		};

		struct BuiltSlot; // 構造化の控えを置く再使用可能な枠

		// 構造化・空行・括弧の対を持つノードだけの作業記録
		struct NodeCtxExtra {
			BuiltSlot *Structured = nullptr; // 此のノードの構造化の控え（未使用は無）
			BlankRule *BlankBefore = nullptr; // 此のノードの前に置く空行の規則
			uint32_t ClosingGroup = NoGroup; // 自身の閉トークンを折るグループ（無ければ番兵）
			uint32_t ChainGroup = NoGroup; // 連鎖で共有するグループ（未登録は番兵）
			uint32_t ScopeCloser = NoDetail; // 同じ親の開きに対応する閉じの子番号（対を持たなければ番兵）
			uint32_t OpensCodeGroup = NoGroup; // 閉じが開きと別の並びに在るタグと，タグの全体で改行を選ぶタグを開く境界の，開きの後と閉じの前を所属させるグループ（無ければ番兵）
			uint32_t ClosesCodeGroup = NoGroup; // 閉じが開きと別の並びに在るタグと，タグの全体で改行を選ぶタグを閉じる境界の，開きの後と閉じの前を所属させるグループ（無ければ番兵）
		};

		// ノード毎に共有する子列と外側の継続の要約
		struct NodeCtx {
			NodeCtxExtra *Extra = nullptr; // 構築状態の共有領域に在る稀な作業記録
			const SpacingCandidates *SpacingTokenRules = nullptr; // トークン全体が選ぶ空白候補
			const SpacingCandidates *SpacingLeadingRules = nullptr; // 先頭の端が選ぶ空白候補
			const SpacingCandidates *SpacingKind = nullptr; // ノードの種別から１度引いた変更不能な空白候補
			const KindDef *SpacingToken = nullptr; // トークンの綴りから１度照会した定義
			LexicalEdge FirstEdge; // 部分木の先頭のトークン
			LexicalEdge LastEdge; // 部分木の末尾のトークン
			NodeId SingleToken = NoNode; // 内容が１つの非空のトークンだけなら其のノード
			NodeId FirstPathLeaf = NoNode; // 最初の子だけを辿る経路の末端
			NodeId LastPathLeaf = NoNode; // 最後の子だけを辿る経路の末端
			uint32_t ContentCount = 0; // 文の役割を持つトークンも含む直接の内容子数
			uint32_t NamedCount = 0; // 名前付の直接の子数
			uint32_t BracketContents = 0; // 括弧の中の名前付の内容子数
			uint32_t FirstNamed = 0; // 最初の名前付の子の位置
			uint32_t LastNamed = 0; // 最後の名前付の子の位置
			NodeId ArrowChainRoot = NoNode; // `else if` の連鎖の根
			uint8_t Bits = 0; // 展開要因の判定の控え
			uint8_t BodyStmtCount = 3; // 本体の文数（０・１・２以上，３は未照会）
			unsigned char Preceding = '\0'; // 所有範囲の直前のトークンの字
			unsigned char Following = '\0'; // 所有範囲の直後のトークンの字
			bool IsContinuationBlocked = false; // 外側の式又は括弧が継続を担うか
			bool IsLineJoined = false; // 此のノードの外側で行が続くか
			bool IsMemberSequence: 1; // メンバー又はアクセサーを要素として並べる本体か
			bool HasStatementBody: 1; // 文を並べる本体を自身又は子孫に持つか
			bool HasAccessSection: 1; // 子列にアクセスセクションの見出を持つか
			bool HasKeywordClose: 1; // 直接の無名の子に本体を閉じる語を持つか
			bool HasBlankRules: 1; // 此のコンテナーの空行の規則を収集済か
			bool IsSpacingTokenKnown: 1; // トークン全体を照会したか
			bool HasSpacingTokenLookup: 1; // 空白のトークンの定義を照会済か
			bool HasPreceding: 1; // 祖先から継ぐ直前の字を確定済か
			bool HasFollowing: 1; // 祖先から継ぐ直後の字を確定済か
			bool IsLeadingParenType: 1; // 名前付の先頭経路に括弧で始まる型を持つか
			bool HasBraceOpen: 1; // オブジェクトの直接の無名の開波括弧を持つか
			bool HasBraceClose: 1; // オブジェクトの直接の無名の閉波括弧を持つか
			bool HasParenOpen: 1; // 一括宣言の直接の無名の開括弧を持つか
			bool HasColon: 1; // コロンで始める本体の直接の無名のコロンを持つか
			bool HasDirectError: 1; // エラー領域を直接の子に持つか
			bool HasErrorChild: 1; // エラーを含む名前付の直接の子を持つか
			bool HasRenderedChild: 1; // JSX の内容を持つ名前付の直接の子を持つか
			bool HasElseChild: 1; // `else` 系の節を直接の子に持つか
			bool HasElseGrandchild: 1; // `else` 系の節を孫に持つか
			bool HasExceptionChild: 1; // `rescue` 又は `ensure` の直接の子を持つか
			bool ShouldWrap: 1; // 此の式に継続括弧を選ぶか
			bool IsAnnotation: 1; // 本体の境界より内側の型注釈か
			bool IsTypeUnion: 1; // 二項式と値の括弧だけを介して型のフィールドに属するか
			bool IsOptionalBody: 1; // 親の生成形式が幅で波括弧を付ける本体か
			bool IsBareBody: 1; // 波括弧の増減で結付が変わる為に波括弧を付けない制御本体か
			bool HasFollowingClause: 1; // 最後の制御本体が外側の後続節へ接続するか
			bool IsArrowVal: 1; // `->` の後の値としてラッパーを揃える `if` 式か
			bool IsInFlatCode: 1; // 末尾が改行を持たない埋込コードの中に在るか（其のコードを開く境界の葉を含む）
			bool IsSealedFlatCode: 1; // 改行を持たない１つの埋込コードの中で完結する部分木か（境界の葉を含まない）
			bool ContinuesFlatCode: 1; // 部分木の前の境界が，改行を持たない１つの埋込コードのトークンの間に在るか
			bool HasCodeBoundaryLeaf: 1; // 埋込コードの境界の葉を部分木に含むか
			bool HasBrokenCodeEdge: 1; // 改行を持つタグを開く又は閉じる境界と，開きの組立のグループで改行を選ぶタグを閉じる境界を部分木に含むか
			bool IsCodeTagEdge: 1; // 埋込コードのタグを開く又は閉じる境界か其の子孫か
			bool IsInBody: 1; // 文の間を改行又は区切で分ける本体の中に在るか
			uint8_t OpensCodeLayout: 3; // 此の境界が開くタグの改行の配置 (`CodeTagLayout`)
			uint8_t ClosesCodeLayout: 3; // 此の境界が閉じるタグの改行の配置 (`CodeTagLayout`)
			const NodeCtxExtra &GetExtra() const; // 稀な作業記録の取得関数

			NodeCtx() noexcept; // コンストラクター（文脈のフラグを既定値にする）
		};

		// 組立済の要素（平坦時の端の要素と必須改行の有無を持つ）
		// 書込済の要素はドキュメント順に繋いだ区間を持ち，親が前に置く要素を書いた後へ其の区間を繋ぐ
		struct Built {
			FormatSpan Span{}; // 書込済の要素の区間（空の組立は無）
			uint32_t Group = NoGroup; // 完了時に包んだグループ（包まなければ無）
			// 平坦時の先頭・末尾・末尾の直前の要素
			EdgeItem Head;
			EdgeItem Tail;
			EdgeItem BeforeTail;
			bool HasBreak = false; // 必須改行か改行を含む逐語を含むか
			bool IsExpanded = false; // 子の境界を必須改行にしたドキュメントの要素か
			bool HasClauseBoundary = false; // 末尾が後続節へ接続する本体の境界か
			bool HasExpandedKeywordTail = false; // 最後の語で区切る節の本体を複数文で展開したか
		};

		// 控えの参照を保持した儘，一定数の枠を纏めて確保する
		struct BuiltSlot {
			Built Value; // 構造化の控え
			BuiltSlot *Next = nullptr; // 取出済の次の空き枠
		};

		// 展開要因の後行走査で再使用する作業枠
		struct ExpansionFrame {
			NodeId Id; // 対象のノード
			uint32_t Next = 0; // 次に検査する子の番号
			bool IsReady = false; // 自身の展開要因を判定済か
			bool IsResult = false; // 展開要因を含むか
		};

		// 部分木のヒアドキュメントの開始と本文の数
		struct HeredocSummary {
			uint32_t Begins = 0; // 開始の数
			uint32_t Bodies = 0; // 本文の数
			uint32_t OpenBefore = 0; // 部分木より前で開き本文が未だ無いヒアドキュメントの数（本文は開いた順に続く為，部分木の本文は先ず此の数の開始に対応する）
		};

		// 完了した組立だけを外し，結果の所有者が破棄する迄中断する
		struct FinalPause : std::suspend_always {
			template<class Promise> void await_suspend(const std::coroutine_handle<Promise> Completed) const noexcept; // 完了した組立を作業列から外す関数
		};

		// 同じ大きさの解放済フレームを構築単位で再使用する作業領域
		class FramePool {
		private:

			struct alignas(std::max_align_t) Header {
				// 空きフレームの接続と返却先
				Header *Next; // 同じサイズの次の空きフレーム
				Header **FreeList; // 再ハッシュでも位置を保つ，同じサイズの空き列の先頭
			};

			// フレームの再使用と一括解放
			std::unordered_map<size_t, Header *> Free; // サイズ毎の空きフレームの先頭
			std::vector<Header *> Blocks; // 一括解放する全ての確保済フレーム

		public:

			// フレームの返却と確保
			static void Release(void *const Buffer) noexcept; // 所有者の空き列へフレームを戻す関数
			void *Allocate(const size_t Size); // 同じサイズのフレームを再使用する確保関数

			// 所有権の複製の禁止と既定の構築
			FramePool &operator=(const FramePool &) = delete; // コピー代入演算子（禁止）
			FramePool(const FramePool &) = delete; // コピーコンストラクター（禁止）
			FramePool() = default; // コンストラクター（空の作業領域）

			~FramePool(); // デストラクター（此の構築のフレームを全て解放する）
		};

		// 構築中の状態
		struct Builder {
			static constexpr size_t StructuredBlockSize = 64; // 参照の位置を保って一括確保する控えの枠数
			const SyntaxModel &Syntax; // 読取専用の期待構文
			FormatWriter &IR; // ドキュメント順の列を書く中間表現
			std::deque<BlankRule> BlankRules{}; // 空行の規則を持つノードだけの，位置を保つ共有領域
			std::deque<NodeCtxExtra> ContextExtras{}; // ノード毎の記録を位置を保つブロックで纏めて確保する領域
			std::vector<NodeCtx> Contexts{}; // 構築の走査で対応付けたノード毎の要約
			std::array<std::byte, 4096> SpacingBuffer{}; // 小さな定義表を個別確保せず保持する領域
			std::pmr::monotonic_buffer_resource SpacingMemory{SpacingBuffer.data(), SpacingBuffer.size()}; // 定義表の一括解放
			std::pmr::unordered_map<const KindDef *, SpacingCandidates> SpacingKinds{&SpacingMemory}; // 定義毎の空白候補
			std::pmr::vector<SpacingPairRow> SpacingPairs{&SpacingMemory}; // 定義の番号で直接引く記号の組の表
			uint32_t NextGroup = 0; // 次に振るグループの番号
			uint32_t NextItem = 0; // 次に振る端の要素の識別番号
			uint32_t OpenEndedGroup = NoGroup; // 入力の終わり迄続くタグの，タグの全体で改行を選ぶグループ（無ければ無）
			uint32_t SpanningGroup = NoGroup; // 開きと別の並びで閉じるタグの組立を完了するグループ（組立中のタグが無ければ無）
			std::vector<std::vector<ConditionalRun>> SpareRuns{}; // 組立が使い終えた条件付の要素の並びの領域（構築の間だけ再使用する，整形仕様 10.2）
			std::vector<std::vector<OpenRange>> SpareRanges{}; // 組立が使い終えた深さの範囲の並びの領域（構築の間だけ再使用する，整形仕様 10.2）
			uint32_t NoBreakDepth = 0; // 選択可能な境界を作らない部分木の深さ（プリプロセッサーディレクティブの行・ヒアドキュメントの開始行・エラー領域・観測されるテキスト・改行を許さない補間）
			std::vector<std::unique_ptr<std::array<BuiltSlot, StructuredBlockSize>>> StructuredBlocks{}; // 参照の位置を保つ控えの領域
			BuiltSlot *FreeStructured = nullptr; // 取出済の枠を繋ぐ空き列
			size_t NextStructured = StructuredBlockSize; // 最後の領域の次の未使用の枠
			std::pmr::unsynchronized_pool_resource BoundaryMemory{}; // ネストした候補列を別々に保ち，解放済の領域を再使用する
			std::vector<ExpansionFrame> ExpansionStack{}; // 展開要因の走査毎に再使用する作業列
			std::vector<HeredocSummary> Heredocs{}; // ノード毎の部分木のヒアドキュメントの数（本文を後送する記法だけが持つ）
			FramePool Frames{}; // 此の構築だけで所有するフレームの作業領域
			std::vector<std::coroutine_handle<>> Work{}; // 再開を待つ組立の作業列（整形仕様 10.2）
			NameReferenceIndex NameReferences{}; // 宣言の分割の判定が共有する部分木の名前の位置の表
			NodeId EdgeLeaf = NoNode; // 開きの後の境界を置いた，最後のタグの開きの葉
			NodeId LastLeaf = NoNode; // 最後に組み立てた葉（ドキュメント順に組み立てる為，空の組立の前の位置を表す）
		};

		// 作業列で再開する組立の前方宣言
		template<class Val> class Pending;

		// 作業列で再開する組立の状態（整形仕様 10.2，言語仕様が綴りを定める約束の名前は外部契約として其の儘用いる）
		template<class Val> struct PendingPromise {
			std::vector<std::coroutine_handle<>> *Work = nullptr; // 積む作業列
			std::optional<Val> Result{}; // 組立の結果
			std::exception_ptr Error{}; // 組立中に送出した例外
			std::suspend_always initial_suspend() const noexcept; // 開始前の中断関数（作業列から再開する迄始めない）
			FinalPause final_suspend() const noexcept; // 完了後の中断関数（待つ側が結果を受け取る迄状態を残す）
			Pending<Val> get_return_object(); // 組立の取得関数
			void return_value(Val Completed); // 結果の格納関数
			void unhandled_exception() noexcept; // 送出した例外の格納関数（待つ側で送出し直す）

			/**
			 * 構築中の作業領域からコルーチンのフレームを確保する関数
			 * 作業領域の確保費用 Q に対し O(Q)
			 * @tparam Args 組立の其の他の引数の型の並び
			 * @param Size コンパイラーが要求するフレームのバイト数
			 * @param State 構築中の状態
			 * @param Rest コルーチンの其の他の引数（使わない）
			 * @return 再使用又は新規確保したフレーム
			 * @throws std::bad_alloc フレーム又は管理用のメモリーを確保出来ない場合
			 * @throws std::length_error 管理用の列の要素数が上限を超える場合
			 */
			template<class ...Args> static void *operator new(const size_t Size, Builder &State, [[maybe_unused]] const Args &...Rest) {
				// 此の構築のフレームの返戻
				return State.Frames.Allocate(Size);
			}

			static void operator delete(void *const Buffer) noexcept; // 破棄済のフレームを作業領域へ戻す関数

			/**
			 * コンストラクター（組立の状態の作業列を受け取る）
			 * @tparam Args 組立の其の他の引数の型の並び
			 * @param State 構築中の状態
			 * @param Rest 組立の其の他の引数（使わない）
			 */
			template<class ...Args> explicit PendingPromise(Builder &State, [[maybe_unused]] const Args &...Rest) : Work(&State.Work) {
				// 終了
				return;
			}
		};

		// 平坦時の端の要素と構文上の選択を記録し，要素をドキュメント順に繋いだ区間を作る中間表現のビルダー
		// 包みの開始は完了時に区間の前へ繋ぎ，親が前に置く要素は親が子の区間を繋ぐ前に書く
		class Emitter {
		private:

			// 要素の区間と包み
			Builder *State; // 構築中の状態（要素を作る中間表現と端の識別番号を持つ）
			NodeId RootNode = NoNode; // 根の組立のアンカーのノード（根でなければ無）
			bool IsOmittable = true; // 字を持たなければ生成時に省く子の組立か
			bool HasWrap = true; // 包みの開始を完了時に決めるか（根の組立は開始時にアンカーを書く）
			bool HasStarted = false; // 区間の開始を書いたか
			FormatSpan Span{}; // 書いた要素の区間
			std::vector<OpenRange> Scopes; // 開いた深さの範囲
			uint32_t ErrorZoneScopes = 0; // エラー領域の閉じない開きの括弧で開いて閉じて居ない深さの範囲の数
			std::vector<ConditionalRun> Conditions; // 所属グループを完了時に決める条件付断片
			std::vector<ConditionalRun> ConditionalScopes; // 条件付断片だけを持つか，グループの展開時だけ深くする範囲の開始と終了
			// 先頭・末尾・末尾の直前の要素
			EdgeItem Head;
			EdgeItem Tail;
			EdgeItem BeforeTail;
			bool HasPendingSpace = false; // 後続の内容を待つ空白
			bool HasClauseBoundary = false; // 末尾の本体が後続節の境界を持つか
			bool HasHardBreak = false; // 必須改行を出したか
			bool HasSoft = false; // 選択可能な境界を出したか
			void Start(); // 区間の開始の書込関数
			void Enter(const bool IsFirm); // 内容の前に置く区間と深さの範囲の開始の書込関数
			uint32_t WriteItem(const FormatItem &Element, const ItemAttributes &Attributes = ItemAttributes()); // 内容の要素の書込関数
			void Push(const FormatItem &Element, const std::string_view Flat, const bool IsBreak); // 要素の追加関数
			bool HasPlacedCodeEdge(); // 埋込コードのタグの開きの後の境界の配置関数
			void FlushSpace(); // 後続が確定した空白の生成関数

		public:

			// 組立の状態の照会と要素の追加
			bool HasItems() const; // 要素を書いたかの判定関数
			uint32_t GetEnd() const; // 区間の末尾の要素の取得関数
			bool IsEmpty() const; // 字を持つ要素の無い組立かの判定関数
			bool IsAtLineStart() const; // 末尾が改行かの判定関数
			bool HasTrailingSpace() const; // 末尾が空白かの判定関数
			bool IsAtClauseBoundary() const; // 末尾が後続節へ接続する本体の境界かの判定関数
			bool IsInFlatCode() const; // 出力の位置が改行を持たない埋込コードの中に在るかの判定関数
			bool IsTailRole(const SyntaxModel &Syntax, const Role Role, const GeneratedToken Generated = GeneratedToken::None) const; // 末尾の役割の判定関数
			EdgeItem GetLast() const; // 末尾の要素の取得関数
			EdgeItem GetPreceding() const; // 末尾の直前の要素の取得関数
			void Break(); // 必須改行の追加関数
			void BreakOpening(); // 始まりの選択可能な境界を必須改行へ変える関数
			void AppendGenerated(const SyntaxModel &Syntax, const GeneratedToken Token); // 種類で指定した固定トークンの追加関数

			void AppendGenerated(
				const SyntaxModel &Syntax,
				const Word Meaning,
				const bool ShouldSpaceBefore = false,
				const bool ShouldSpaceAfter = false
			); // 語の追加関数

			void Space(); // 空白の追加関数
			void AppendCodeEdge(const uint32_t Group, const std::string_view Flat, const bool CanBreak); // 埋込コードのタグの全体で改行を選ぶ境界の追加関数
			void Gap(const SemanticBoundary &Boundary); // 由来に従い原文の間隙を追加する関数
			void Blank(const NodeId Before, const NodeId After, const bool IsForced); // 空行の規則の追加関数
			void Soft(const std::string_view Flat, const uint32_t Group = NoGroup); // 選択可能な境界の追加関数
			void IfBroken(const std::initializer_list<FragmentPart> Fragment, const bool IsActivatedWhenFlat = false); // グループの選択形だけ出す断片の追加関数
			void Append(Built &&Subtree); // 組立済の要素の追加関数
			void OmitSpace(); // 後続へ密着させる為の未生成の空白の省略関数
			void OpenScope(const bool IsConditional = false); // 深さの範囲の開始関数
			void CloseScope(); // 深さの範囲の終了関数
			void ShiftErrorZoneScopes(const int Balance); // エラー領域の括弧の過不足に依る深さの範囲の開閉関数
			void WriteMarker(const FormatItem &Element); // 端と改行の状態を変えない構造の要素の書込関数
			void Merge(const Built &Part); // 書込済の部分の端と改行の状態の合成関数
			void Adopt(const Built &Part); // 書込済の部分の区間の接続関数
			void Insert(const uint32_t After, const FormatSpan &Part); // 区間の中の要素の後への要素の区間の接続関数
			Built Finish(const NodeId Node, const uint32_t Group); // 組立の完了関数

			Built Finish(
				const NodeId Node,
				const uint32_t Group,
				const NodeId GroupNode,
				const std::optional<FormOperation> Operation,
				const ItemAttributes &Attributes
			); // 生成形式の操作を持つグループの組立の完了関数

			Emitter &operator=(const Emitter &Other) = default; // コピー代入演算子
			Emitter &operator=(Emitter &&Other) noexcept = default; // ムーブ代入演算子

			explicit Emitter(Builder &Owner); // コンストラクター（要素を書く構築中の状態を受け取る）
			Emitter(Builder &Owner, const NodeId Root); // コンストラクター（根の組立のアンカーのノードを受け取る）
			Emitter(Builder &Owner, const bool IsPart); // コンストラクター（統合宣言の部分の様に，字の有無に依らず保つ組立）

			Emitter(const Emitter &Other) = default; // コピーコンストラクター
			Emitter(Emitter &&Other) noexcept = default; // ムーブコンストラクター

			~Emitter(); // デストラクター（使い終えた並びの領域を構築中の状態の作業領域へ返す）
		};

		// 子のグループを組み立てる間の外側の組立
		struct OuterOutput {
			Emitter Output; // 子のグループを受け取る組立
			uint32_t End; // 子のグループの最後の子の番号
		};

		// 作業列で再開する組立（整形仕様 10.2，子の組立を明示した作業列へ積み，呼出の段数をネストの段数に依らず一定に保つ）
		// 言語仕様が綴りを定める待機の名前（`await_ready` 等）と約束の型の名前 `promise_type` は外部契約として其の儘用いる
		template<class Val> class Pending {
		private:

			friend struct PendingPromise<Val>;

			std::coroutine_handle<PendingPromise<Val>> Handle; // 組立の状態

			explicit Pending(const std::coroutine_handle<PendingPromise<Val>> Started); // コンストラクター（組立の状態を所有する）

		public:

			using promise_type = PendingPromise<Val>; // 言語仕様が約束の型に要求する名前

			// 中断と再開に依る組立の実行
			bool await_ready() const noexcept; // 待つ前に完了して居るかの判定関数
			void await_suspend([[maybe_unused]] const std::coroutine_handle<> Waiting) const; // 待つ側を中断して此の組立を作業列へ積む関数
			Val await_resume(); // 結果の取出関数
			Val Run(); // 作業列の実行関数（整形仕様 10.2）

			// 組立の所有権の複製と代入の禁止
			Pending &operator=(const Pending &) = delete; // コピー代入演算子（禁止）
			Pending &operator=(Pending &&) = delete; // ムーブ代入演算子（禁止）
			Pending(const Pending &) = delete; // コピーコンストラクター（禁止）

			// 組立の所有権の移管と破棄
			Pending(Pending &&Other) noexcept; // ムーブコンストラクター
			~Pending(); // デストラクター（組立の状態を解放する）
		};

		// 組立の状態と展開要因のマーカー
		static constexpr uint32_t PendingGroup = NoGroup - 1; // 組立の完了時に所属グループを決める条件付断片のマーカー
		static constexpr uint8_t ContainsBit = 0X1; // 展開要因を含むマーカー
		static constexpr uint8_t ContainsComputedBit = 0X2; // 展開要因の算出済のマーカー
		static std::string_view GetGeneratedSpelling(const SyntaxModel &Syntax, const GeneratedToken Token); // 生成トークンの綴りの取得関数
		static NodeCtxExtra &EditContext(Builder &State, const NodeId Id); // 共有領域からノードの作業記録を取得する関数
		static bool IsEmptyStmt(const SyntaxModel &Syntax, const NodeId Id); // セミコロンだけの空文かの判定関数
		static bool IsDetachedTerminator(const SyntaxModel &Syntax, const NodeId Id); // 直前の兄弟の終端のセミコロンかの判定関数
		static size_t GetBodyStmtCount(Builder &State, const NodeId Id); // 本体の文の数の取得関数
		static const KindDef *GetSpacingTokenOf(Builder &State, const NodeId Id); // トークンの綴りの定義の取得関数
		static const SpacingRoleIdx &GetSpacingRoles(); // 役割毎の空白規則の固定インデックスの取得関数
		static bool IsGluedBefore(const SyntaxModel &Syntax, const NodeId Parent, const uint32_t Idx); // 子の前の境界が原文で密着して居たかの判定関数

		static bool IsAdjacencyBoundOperator(
			const SyntaxModel &Syntax,
			const NodeId Parent,
			const NodeId Operator,
			const unsigned char First,
			const bool IsLeadJoined = false
		); // 原文の隣接で読みが決まる中置式の演算子かの判定関数

		static bool IsEdgeRole(
			const SyntaxModel &Syntax,
			const EdgeItem Edge,
			const Role Role,
			const GeneratedToken Generated = GeneratedToken::None
		); // 端のトークンの役割の判定関数

		static bool IsBlockClose(const SyntaxModel &Syntax, const EdgeItem Edge); // 本体のブロックを閉じる端かの判定関数
		static bool HasBodyStmt(Builder &State, const NodeId Id); // 本体の文を持つかの判定関数
		static const SemanticBoundary *GetPreservedAt(const SyntaxModel &Syntax, const NodeId Parent, const uint32_t Idx); // 保持する境界の取得関数
		static unsigned char GetAdjacentChar(Builder &State, const NodeId Id, const bool IsBefore); // 所有範囲の前後のトークンの字の取得関数
		static bool HasSingleTokenRole(const Builder &State, const NodeId Id, const Role Wanted); // 単独のトークンを包む部分木の役割の判定関数
		static bool IsRole(const KindDef *const Def, const Role Wanted); // 定義が役割を持つかの判定関数
		static const KindDef *GetBreakTokenOf(Builder &State, const NodeId Id); // 折返で使うトークンの定義の取得関数
		static BreakSide SplitSide(const SyntaxModel &Syntax, const NodeId Id, const KindDef *const Def, const bool IsFirst); // 折返の側
		static bool IsTagCloserStart(const SyntaxModel &Syntax, const NodeId Id, const NodeId Prev); // タグの閉じの最初のトークンかの判定関数
		static const KindDef *GetSpacingEdgeOf(Builder &State, const LexicalEdge Edge, const KindDef *const KnownToken); // 端のトークンの定義の取得関数
		static const SpacingCandidates &GetSpacingRulesOf(Builder &State, const KindDef *const Kind); // 該当する規則の取得関数

		static const SpacingCandidates &GetNodeSpacingRules(
			Builder &State,
			const KindDef *const Kind,
			const SpacingCandidates *&Cached
		); // ノードに対応付けた空白候補の取得関数

		static const SpacingPair &GetSpacingPairOf(
			Builder &State,
			const KindDef *const Cur,
			const KindDef *const Following,
			const SpacingCandidates &CurRules,
			const SpacingCandidates &FollowingRules
		); // 記号の組の固定の候補と密着条件の取得関数

		static bool HasTrailingOpenRange(const Builder &State, const NodeId Id); // 開いた範囲演算子で終わるかの判定関数
		static bool HasLeadingParenType(const Builder &State, const NodeId Id); // `(` で始まる型かの判定関数
		static NodeId GetFirstElement(const SyntaxModel &Syntax, const NodeId Id); // 最初の要素の子の取得関数
		static bool IsSyntaxElement(const SyntaxModel &Syntax, const NodeId Id); // 構文の要素かの判定関数
		static bool CanAttachNumericSign(const SyntaxModel &Syntax, const NodeId Operand); // Ruby の符号を密着させても読みが変わらない被演算子かの判定関数
		static bool IsArrowValBody(const Builder &State, const NodeId Id); // Kotlin の `->` の後の値の `if` 式かの判定関数
		static FragmentPart GeneratedPart(const SyntaxModel &Syntax, const GeneratedToken Token); // 展開時に選ぶ生成トークンの部品の取得関数

		/**
		 * 再使用する空の並びの取得関数
		 * 使い終えた並びが在れば其の領域を再使用し，返却を受ける枠も此処で確保する
		 * 返却を受ける枠の伸長時は保持する並びの数 S に対し O(S)，其の他は O(1)
		 * @tparam Val 並びの要素の型
		 * @param Spare 使い終えた並びの領域
		 * @return 空の並び（再使用した領域を持つ場合が在る）
		 * @throws std::bad_alloc 返却を受ける枠のメモリーを確保出来ない場合
		 * @throws std::length_error 返却を受ける枠の要素数上限を超える場合
		 */
		template<class Val> static std::vector<Val> TakeList(std::vector<std::vector<Val>> &Spare) {
			// 使い終えた並びの領域の再使用
			if(!Spare.empty()) {
				std::vector<Val> List = std::move(Spare.back());
				Spare.pop_back();
				// 再使用する並びの返戻
				return List;
			}
			// 返却を確保無で受ける枠の準備
			if(Spare.size() == Spare.capacity()) Spare.reserve(std::max<size_t>(16, Spare.capacity() << 1));
			// 新しい空の並びの返戻
			return {};
		}

		/**
		 * 使い終えた並びの返却関数
		 * 領域を持つ並びだけを，確保済の枠に空きが在る間だけ受け取る（枠が無ければ其の儘解放する）
		 * O(1)
		 * @tparam Val 並びの要素の型
		 * @param List 使い終えた並び
		 * @param Spare 使い終えた並びの領域
		 */
		template<class Val> static void ReturnList(std::vector<Val> &&List, std::vector<std::vector<Val>> &Spare) noexcept {
			// 領域を持たない並びと，受ける枠の無い場合の終了
			if(!List.capacity() || Spare.size() == Spare.capacity()) return;
			List.clear();
			Spare.push_back(std::move(List));
			// 終了
			return;
		}

		static FormatItem MakeVerbatim(
			FormatWriter &IR,
			const std::string_view Text,
			const NodeId Node = NoNode,
			const bool DoesExcludeCodeNewlines = false,
			const bool DoesExcludeBlankNewlines = false
		); // 逐語の要素の生成関数

		static bool EndsLine(const SyntaxModel &Syntax, const std::string_view Text); // テキストが論理行を終える改行で終わるかの判定関数
		static bool IsEdgeBracket(const SyntaxModel &Syntax, const EdgeItem Edge, const bool IsOpening); // 端の括弧の判定関数
		static int GetErrorZoneBalance(const SyntaxModel &Syntax, const NodeId Child); // エラー領域の開きの括弧の数から閉じの括弧の数を引いた数の取得関数
		static bool ShouldExpandKeywordBody(Builder &State, const NodeId Id); // Ruby の展開を続けるかの判定関数
		static const SemanticBoundary *GetPreservedBefore(const SyntaxModel &Syntax, const NodeId Child); // 子の前の保持する境界の取得関数
		static const SemanticBoundary *GetErrorGapBefore(const SyntaxModel &Syntax, const NodeId Child); // 子の前のエラー領域の間隙を保つ境界の取得関数
		static bool IsSameLineGap(const SyntaxModel &Syntax, const NodeId Child); // 子の前の原文の間隙を保つ境界が改行を持たないかの判定関数
		static bool ContinuesLine(const SemanticBoundary &Boundary); // 境界の間隙が改行の前に読み飛ばした字を挟むかの判定関数
		static Built BuildLeaf(Builder &State, const NodeId Id); // トークンの葉の組立関数
		static bool IsOpenAfter(const Builder &State, const NodeId Id); // 部分木の後の境界が本文を控えたヒアドキュメントの開始行の続きに在るかの判定関数
		static bool IsOnOpenLine(const Builder &State, const NodeId Id); // 部分木の最初のトークンが本文を控えたヒアドキュメントの開始行の続きに在るかの判定関数
		static bool StartsWithDeferredBody(const SyntaxModel &Syntax, const NodeId Id); // 最初の子が後送の本文の部分木かの判定関数
		static bool IsContentOnOpenLine(const Builder &State, const NodeId Id); // 部分木の最初の子が本文を控えたヒアドキュメントの開始行の続きに在るかの判定関数
		static bool IsWithinOpenLine(const Builder &State, const NodeId Id); // 部分木の全体が本文を控えたヒアドキュメントの開始行の続きに在るかの判定関数
		static bool IsClosedAfterInheritedBody(const Builder &State, const NodeId Owner, const NodeId Child); // 開始行の続きで開き本文の後の行で閉じる括弧の閉じかの判定関数
		static NodeId GetHeaderEndingBody(const Builder &State, const NodeId Id); // 見出の開始行を先頭の改行で終える後送の本文の取得関数
		static bool IsUnbreakable(const Builder &State, const NodeId Id); // 選択可能な境界を作らない領域かの判定関数
		static bool CanBreakTightBoundary(const SyntaxModel &Syntax, const NodeId Id, const uint32_t Idx); // 密着する括弧内で改行が合法かの判定関数
		static bool HasExpansionReason(Builder &State, const NodeId Id); // 展開要因の包含の判定関数
		static std::pmr::vector<bool> BreakBoundaries(Builder &State, const NodeId Id); // 子の間の選択可能な境界の判定関数
		static uint32_t GetBareListStart(const SyntaxModel &Syntax, const NodeId Id); // 囲みの無い並びの最初の要素の判定関数

		static uint32_t ElementGroupEnd(
			const Builder &State,
			const NodeId Id,
			const std::pmr::vector<bool> &IsCandidate,
			const uint32_t Idx
		); // 並びの要素の子のグループの範囲の判定関数

		static uint32_t LinkGroupEnd(Builder &State, const NodeId Id, const std::pmr::vector<bool> &IsCandidate, const uint32_t Idx); // コロン・アローと其の前の並びの子のグループの範囲の判定関数

		static std::vector<uint32_t> OperationEnds(
			Builder &State,
			const NodeId Id,
			const std::pmr::vector<bool> &IsCandidate,
			const uint32_t Idx
		); // 演算と括弧の対の子のグループの範囲の判定関数

		static void EnterChildGroups(
			Builder &State,
			const NodeId Id,
			const std::pmr::vector<bool> &IsCandidate,
			const uint32_t Idx,
			std::vector<OuterOutput> &Outers,
			Emitter &Output
		); // 要素と演算の子のグループの開始関数

		static void LeaveChildGroups(Builder &State, const uint32_t Idx, std::vector<OuterOutput> &Outers, Emitter &Output); // 要素と演算の子のグループの終了関数
		static void AppendPreservedGap(Builder &State, const NodeId Prev, const SemanticBoundary &Boundary, Emitter &Output); // 保持する境界の追加関数

		static bool ShouldInsertSpace(
			Builder &State,
			const NodeId Parent,
			const NodeId CurNode,
			const NodeId Next,
			const SemanticBoundary *const Boundary
		); // トークン間の空白の判定関数

		static const CanonicalForm *TrailingCommaForm(
			const SyntaxModel &Syntax,
			const NodeId Container,
			const NodeId Last,
			const NodeId Closer,
			const bool IsBroken
		); // 多行の並びの末尾のカンマの生成形式の取得関数

		static Built BuildBraceGroup(Builder &State, const NodeId Parent, const NodeId Child, Built &&Body); // 行幅で波括弧を付ける制御本体のグループの組立関数
		static bool ShouldBreakAfterExpandedBrace(const SyntaxModel &Syntax, const EdgeItem NextHead, const Emitter &Output); // 閉括弧後の改行の判定関数
		static bool IsBranchOpenedBody(const SyntaxModel &Syntax, const NodeId Id); // 開きを条件付前処理の各枝が持ち，閉じを共有する本体かの判定関数
		static bool IsDirectiveLineBoundary(const SyntaxModel &Syntax, const NodeId Prev, const NodeId Next); // 行を占めるディレクティブとの境界かの判定関数
		static bool IsDetachedAttribute(const SyntaxModel &Syntax, const NodeId Id); // 後の改行が読みを決める属性・アノテーションかの判定関数
		static bool DoesDirectiveEndBranch(const SyntaxModel &Syntax, const NodeId Branch); // 条件の枝が本体でなくディレクティブの行で終わるかの判定関数
		static bool IsRequiredLineBoundary(const EdgeItem Last, const EdgeItem Head); // 組立済の端の間が必須の改行かの判定関数
		static void AppendHeredocPendingSeparator(const SyntaxModel &Syntax, Emitter &Output); // 本文を控えたヒアドキュメントの後の文の区切の追加関数
		static bool IsAbsorbingSection(const SyntaxModel &Syntax, const NodeId Id); // 後の語・式を呑む見出（例外の並び・パターン）の節かの判定関数
		static bool NeedsHeaderSeparator(const SyntaxModel &Syntax, const NodeId Id); // 同じ行で続く本体の前の，見出を終える区切の要否の判定関数
		static bool NeedsStmtSeparator(const SyntaxModel &Syntax, const NodeId Left, const NodeId Right, const bool IsLeftHeader); // 同じ行で続く２つの要素の間の文の区切の要否の判定関数
		static void AppendStmtBreak(Builder &State, Emitter &Output); // 文の間の境界の追加関数
		static void AppendChild(Builder &State, const NodeId Child, Built &&Piece, Emitter &Output); // 子の組立済の要素の追加関数
		static void AppendKeywordBoundary(Builder &State, Emitter &Output); // 独立した節境界の追加関数
		static unsigned char GetEdgeChar(const EdgeItem Edge, const bool IsFirst); // 端のトークン自身の字の取得関数
		static bool IsAlternateBodyOpener(const SyntaxModel &Syntax, const NodeId Parent, const NodeId Colon); // 代替構文の本体の判定関数
		static void AppendCloserBoundary(Builder &State, const NodeId Closer, Emitter &Output); // タグを閉じる境界の前の追加関数

		static bool HasProcessedCodeBoundary(
			Builder &State,
			const NodeId Prev,
			const NodeId Next,
			Emitter &Output,
			std::optional<Emitter> *const Run
		); // 地の文との境界の追加関数

		static bool HasBrokenForm(const uint8_t Layout); // タグの境界が改行に為り得る配置かの判定関数
		static bool IsChosenCodeEdge(const Builder &State, const NodeId Prev, const NodeId Next, const bool HasRun); // 中身と同じグループで改行を選ぶタグの開きの後又は閉じの前かの判定関数
		static bool HasPlacedCloserBoundary(Builder &State, const EdgeItem Head, Emitter &Output); // タグを閉じる境界で始まる本体の前の追加関数
		static void FinishSpanningRun(Builder &State, std::optional<Emitter> &Run, Emitter &Output); // 開きと別の並びで閉じるタグの組立の完了関数
		static void FinishClosedRun(Builder &State, const NodeId Closer, std::optional<Emitter> &Run, Emitter &Output); // エラー領域の後又は其の先頭で閉じるタグの組立の完了関数
		static void FinishOpenEndedRun(Builder &State, std::optional<Emitter> &Run, Emitter &Output); // 入力の終わり迄続くタグの組立の完了関数
		static bool HasTrailingColonBody(const Builder &State, const NodeId Id); // PHP の代替構文の本体で終わるかの判定関数
		static void AppendErrorTerminators(Builder &State, const NodeId Prev, const NodeId Next, Emitter &Output); // エラー領域に接する区切の追加関数

		static bool HasPlacedErrorGap(
			Builder &State,
			const NodeId Prev,
			const NodeId Child,
			Emitter &Output,
			std::optional<Emitter> *const Run
		); // エラー領域に接する境界の追加関数

		static void AppendErrorGapAfter(Builder &State, const NodeId Id, const NodeId Prev, Emitter &Output); // 文の並びの末尾の保持する境界の追加関数
		static bool CanJoinAcrossNewline(const SyntaxModel &Syntax, const NodeId Prev, const NodeId Stmt, const EdgeItem Head); // 改行を跨いで前の文へ繋がる文の判定関数
		static void AppendStmtSeparator(Builder &State, const NodeId Prev, const NodeId Stmt, const EdgeItem Head, Emitter &Output); // 前の文との区切の追加関数
		static void AppendTrailingSeparator(Builder &State, const NodeId Id, Emitter &Output); // 末尾の区切の追加関数
		static Pending<Built> BuildHeredocBody(Builder &State, const NodeId Body); // ヒアドキュメントの本体の組立関数
		static Built ReleaseStructured(Builder &State, const NodeId Id); // 使用済の構造化の控えの取出関数
		static Pending<Built> BuildFlat(Builder &State, const NodeId Id); // 平坦形の組立関数
		static Pending<Built> BuildSealedFlat(Builder &State, const NodeId Id); // 内部を折らない平坦形の組立関数
		static Pending<Built> BuildExpandedContainer(Builder &State, const NodeId Id); // 展開形のコンテナーの組立関数
		static Pending<bool> HasExpandedMarkup(Builder &State, const NodeId Child); // ドキュメントの子が必須改行を持つかの判定関数
		static Pending<Built> BuildMarkup(Builder &State, const NodeId Id); // ドキュメントの表示境界に従う組立関数

		static Pending<Built> BuildKeywordSection(
			Builder &State,
			const NodeId Id,
			const bool HasLeadingBoundary,
			const bool ShouldBreakBefore
		); // Ruby の節と其の独立した先頭境界の組立関数

		static Pending<Built> BuildKeywordBlock(Builder &State, const NodeId Id); // Ruby のブロックの組立関数

		static Pending<Built> BuildGenericStructure(
			Builder &State,
			const NodeId Id,
			const bool HasStmtBlock,
			const bool ShouldExpand,
			const bool IsElse
		); // 汎用の構造化の組立関数

		static bool HasMultipleDeclarators(const SyntaxModel &Syntax, const NodeId Id); // 併記した宣言子が在るかの判定関数
		static bool CanSplitDecl(const SyntaxModel &Syntax, const CommaDecl &Shape, NameReferenceIndex *const References = nullptr); // 宣言の分割で束縛が変わらないかの判定関数
		static Pending<Built> BuildStructuredCore(Builder &State, const NodeId Id); // 構造化の本体の組立関数
		static Pending<Built> BuildStructured(Builder &State, const NodeId Id); // 構造化の組立関数
		static const Built *StoreStructured(Builder &State, const NodeId Id, Built &&Piece); // 構造化の控えの格納関数
		static Pending<const Built *> GetStructured(Builder &State, const NodeId Id); // 構造化の控えの取得関数
		static Pending<Built> TakeStoredStructured(Builder &State, const NodeId Id); // 構造化の控えを作業列で取り出す関数
		static Pending<Built> TakeStructured(Builder &State, const NodeId Id); // 構造化の控えの取出関数
		static Pending<Built> TakeStmt(Builder &State, const NodeId Id); // 文の組立関数
		static Pending<Built> BuildPreprocBlock(Builder &State, const NodeId Id); // プリプロセッサーディレクティブの条件のブロックの組立関数
		static Pending<Built> BuildCommaDecl(Builder &State, const NodeId Id, const CommaDecl &Shape); // カンマで並べる統合宣言の組立関数
		static bool IsBraceOptionalBody(const Builder &State, const CanonicalForm &Form, const NodeId Parent, const NodeId Child); // 波括弧を選べる本体の判定関数
		static void StoreBlankRule(Builder &State, const NodeId Id, const BlankRule Rule); // ノードの空行の規則を共有領域へ記録する関数
		static std::vector<ErrorBodyPos> LocateErrorBodies(const SyntaxModel &Syntax, const std::vector<NodeId> &Children); // エラー領域の括弧が開いた本体に対する子の位置の取得関数
		static void CollectBlankRules(Builder &State, const NodeId Container, const bool IsRootCall); // 空行の規則の収集関数
		static void PrepareCodeTags(Builder &State); // 埋込コードのタグの改行の配置の決定関数
		static void PrepareContexts(Builder &State); // 子列と継続の文脈の共有要約の構築関数
		static Pending<Built> BuildTopLevel(Builder &State, const NodeId Root); // 最上位の組立関数

	public:

		static FormatIR Build(const SyntaxModel &Syntax); // 中間表現の構築関数

		Canonicalizer() = delete; // コンストラクター（禁止）
	};
} // namespace Core
