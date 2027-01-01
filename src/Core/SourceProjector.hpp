#pragma once

#include "CommentRepository.hpp"
#include "OwnedInputRoutes.hpp"
#include "SyntaxModel.hpp"
#include "../Util/InputIssues.hpp"
#include "../Util/ParsedTree.hpp"
#include <tree_sitter/api.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class GrammarProfile;

// 入力の表現と読取規則の前方宣言
struct ParseInput;
struct ReadingRules;

namespace Core {
	// 投影の結果（整形仕様 4.3，呼出側が所有物を受け取る為の結果で，中核へ結果全体を渡さない）
	struct ProjectionResult {
		SyntaxModel Syntax; // 独自のノード表
		CommentRepository Comments; // アンカーのノード毎のコメント
		InputIssues Issues; // 入力のエラー領域と診断（中核へ渡さない）
		size_t RegisteredCount = 0; // ドキュメント化対象の判定を終えたノード数
		void RegisterDocSites(); // 前回の判定後に追加した定義の登録関数
	};

	// 構文・コメント・入力の問題の分離クラス（整形仕様 4.1）
	class SourceProjector {
	private:

		friend struct SourceProjectorAccess;

		using ParsedChild = ::ParsedChild; // 解析結果で共有する直接子の情報

		enum class MemberFactMode : uint8_t {Input, Modifiers}; // 収集する事実の利用段階 // 入力の参照と宣言呼出 // 静的解析の修飾
		enum class HiddenTextKind : uint8_t {StmtEnd, LineContinuation, Token, Opaque}; // 文法が子に出さないテキストの扱い // 文を終える区切 // 行継続の記号 // トークンのノードにする物 // 原文の間隙として保つ物

		// パーサーの読違は投影の作業中だけ持ち，意味を持つ境界と役割へ変換する
		struct ReadingFact {
			bool IsCall: 1; // ジェネリック呼出を比較と誤読したか
			bool IsComparison: 1; // 比較を型引数と誤読したか
			bool IsLeadArgParen: 1; // 外すと型引数リストが比較と読まれる最初の型引数の括弧か
			bool HasCallContext: 1; // 祖先の呼出の所属を確定済か
			bool IsInCallArguments: 1; // 先頭の子の経路を介して誤読した呼出に属するか

			ReadingFact() noexcept; // コンストラクター（判定と所属を未取得にする）
		};

		// 子の間のテキストを読む時に除く範囲と位置（投影の最初に１度作って共有する）
		struct GapExclusions {
			std::vector<std::pair<uint32_t, uint32_t>> CommentRanges; // 原文のコメントの範囲（原文順）
			std::vector<uint32_t> SyntheticPositions; // 解析用の括弧と原文に無い解析用のトークンの位置（昇順）
			std::vector<uint32_t> Inserted{}; // 解析用に補った文の区切と，上の位置の和（昇順）
			std::vector<std::pair<uint32_t, uint32_t>> Tokens{}; // 本文を１度だけ分割したトークンの範囲
			std::vector<std::pair<uint32_t, uint32_t>> Buffer{}; // 端を切る照会とコメント内の照会の再使用する作業領域
			bool HasTokens = false; // 本文の分割表を照会の為に作成済か
		};

		// 投影の間だけ持つコメントの分離の結果（入力の解析結果を書き換えずに投影が所有する，整形仕様 4.4，8.1）
		struct CommentSeparation {
			// 分離したコメントを除く原文の範囲と，除いた跡へ補う区切（投影は原文のテキストを此の範囲を除いて読む）
			struct Range {
				uint32_t Begin; // 除く範囲の始まり
				uint32_t End; // 除く範囲の終わり
				std::string_view Separator; // 跡へ補う区切（トークンの融合・文の境界を保つ空白・改行，要らなければ空）
				bool IsJoint; // 除いたコメントを，前後のトークンの境界へ空白を挟まずに置き直すか（整形仕様 5.3.3，8.5.3）
				bool DoesEndEscape; // 直前の綴りの１６進数のエスケープを終えて居て，跡に残る空白の前にエスケープを終える空白を要するか（整形仕様 2.1）
			};

			// コメントの所属と分離した原文の範囲
			std::unordered_map<const void *, std::vector<CommentRecord>> LeadingByNode; // アンカーのノード毎の先行コメント
			std::unordered_map<const void *, std::vector<CommentRecord>> TrailingByNode; // アンカーのノード毎の末尾コメント
			std::vector<uint8_t> AttachmentsByRelation; // 前順の記録毎の紐付先（先行は１，末尾は２，抽出後は過大側に保つ）
			bool HasUnindexedAttachments = false; // 記録番号の無いアンカーが在り，識別子の表で照会する必要が有るか
			std::set<uint32_t> AttachedStartBytes; // 紐付けたアンカーの始まりの昇順の集合（部分木の枝刈専用）
			std::vector<Range> Separations; // 分離したコメントを除く範囲（原文順，重ならない）
			std::vector<uint32_t> SeparatedStarts; // 分離したコメントのノードの始まり（昇順）
			std::unordered_set<const void *> GapHosts; // エラー領域でパーサーが読み飛ばした間隙に残ったコメントを直に囲むノード
			std::vector<std::pair<uint32_t, uint32_t>> RecordRanges; // 原文順の記録毎の修復前の範囲（投影の間だけ所有）
			std::vector<std::pair<uint32_t, uint32_t>> EscapedRanges; // 記録か保護本文がテキストを持つ退避したコメントの，退避前の入力の範囲（原文順，領域の間隙へ戻さない）

			static const std::vector<CommentRecord> &FindAttached(
				const std::unordered_map<const void *, std::vector<CommentRecord>> &AttachedByNode,
				const TSNode Node,
				const bool ShouldFind = true
			); // アンカー毎のコメントの検索関数

			const std::vector<CommentRecord> &GetLeading(const TSNode Node) const; // 先行コメント取得関数
			const std::vector<CommentRecord> &GetLeading(const ParsedChild &Node) const; // 記録番号で未紐付の表の検索を省く先行コメント取得関数
			const std::vector<CommentRecord> &GetTrailing(const TSNode Node) const; // 末尾コメント取得関数
			const std::vector<CommentRecord> &GetTrailing(const ParsedChild &Node) const; // 記録番号で未紐付の表の検索を省く末尾コメント取得関数
			const Range *FindSeparation(const uint32_t Pos) const; // 位置を含む分離したコメントの除く範囲の取得関数
			bool HasAttachedCommentInRange(const uint32_t From, const uint32_t To) const; // 範囲内紐付コメント有無の判定関数
			bool IsSeparatedComment(const ::ParsedTree &Src, const TSNode Node) const; // 分離したコメントのノードかの判定関数
			bool IsSeparatedAt(const uint32_t Pos) const; // 分離したコメントを除く範囲の中の位置かの判定関数
			bool IsJointSeparatedAt(const uint32_t Pos) const; // 前後のトークンの境界へ密着の儘置き直すコメントを除く範囲の中の位置かの判定関数

			template<class Append> std::string JoinFragments(const uint32_t From, const uint32_t To, Append &&Fragment) const; // 分離したコメントを除いた範囲のテキストの合成関数

			std::string BuildSeparatedText(const std::string &Src, const uint32_t From, const uint32_t To) const; // 分離したコメントを除いた範囲のテキストの取得関数

			std::string BuildInputText(
				const ::ParsedTree &Src,
				const std::string_view Input,
				const uint32_t From,
				const uint32_t To,
				const bool IsInError,
				std::unordered_set<uint32_t> &Restored
			) const; // 分離したコメントを除き，解析の準備が除いた字と置き換えた字を断片毎に原文のバイトへ戻した範囲のテキストの取得関数

			std::string GetDecodedText(const ::ParsedTree &Src, const uint32_t From, const uint32_t To) const; // 分離したコメントを除き断片毎にデコードした範囲のテキストの取得関数
			void Attach(const ::ParsedTree &Src, const TSNode Node, const bool IsLeading, CommentRecord &&Comment); // アンカーへのコメントの紐付関数
		};

		// 投影したノードの原文の出所（文法が子に出さない隠れたトークンはパーサーのノードを持たず，原文の範囲だけを持つ）
		struct Origin {
			uint32_t NodeIdx; // 記録列又は例外列のノードの位置（例外列は `ExtraNodeBit` を足した値，隠れたトークンは `NoNode`）
			uint32_t Start; // 原文の開始位置
			uint32_t End; // 原文の終了位置
		};

		// 外部の値の列と，同じ構文木の記録への参照列を，コピーせず同じ取得口で読む
		class ParsedNodes {
		private:

			// 値の列と記録済のノード列の参照
			std::span<const TSNode> Nodes; // 呼出側が所有する値の列
			std::span<const TSNode *const> References; // 構文木又は別の解析文脈が所有するノードの参照列

		public:

			// ノード列の照会
			size_t GetSize() const; // ノード数の取得関数
			TSNode operator[](const size_t Idx) const; // 元の解析文脈を保つノードの取得関数

			// 参照するノード列の指定
			explicit ParsedNodes(const std::span<const TSNode> Nodes); // 外部の値の列を参照する生成関数
			ParsedNodes(const std::vector<const TSNode *> &References); // 構文木の記録の参照列からの生成関数
		};

		// 読違のマーカーと構文の投影
		static constexpr uint8_t MisreadTemplate = 1; // 比較を型引数と誤読した実体化・型引数リスト（山括弧の読みの控えの値）
		static constexpr uint8_t KeptLeadParen = 2; // 外すと比較と読まれる最初の型引数の括弧（山括弧の読みの控えの値）
		static constexpr uint32_t ExtraNodeBit = 0X80000000U; // 出所の位置が記録列でなく例外列を指すマーカー
		static bool IsCodeTripleReadSuccessful(const ::ParsedTree &SrcTree, const TSNode Node, std::array<TSNode, 3> &Children); // コメント以外の３つの子を取得する関数
		static bool IsMisparsedGenericCall(const ::ParsedTree &SrcTree, const TSNode Node); // 比較と誤読したジェネリック呼出の判定関数

		static void ProjectReadings(
			SyntaxModel &Syntax,
			const ReadingRules &Reading,
			const std::span<const Origin> Sources,
			const std::span<const uint16_t> FirstChars,
			const bool HasReadingCalls,
			std::vector<ReadingFact> &Readings
		); // パーサーの読違を，実引数・値の並びと意味を保つ境界へ変換する関数

		static void CollectHiddenTokens(
			const ::ParsedTree &SrcTree,
			const uint32_t From,
			const uint32_t To,
			const GapExclusions &Gaps,
			std::vector<std::pair<uint32_t, uint32_t>> &Tokens
		); // 空白・コメント・解析用の括弧を除くトークンの範囲の収集関数

		static std::span<const std::pair<uint32_t, uint32_t>> HiddenTokens(
			const ::ParsedTree &SrcTree,
			const uint32_t From,
			const uint32_t To,
			GapExclusions &Gaps
		); // 子の間の隠れたトークンの範囲の取得関数

		static int GetHiddenBracketBalance(const ::ParsedTree &SrcTree, const uint32_t From, const uint32_t To, GapExclusions &Gaps); // 隠れたトークンの開きの括弧の数から閉じの括弧の数を引いた数の取得関数
		static bool HasLopsidedOperator(const ::ParsedTree &SrcTree, const std::span<const ParsedChild> Children); // 片側空白の演算子の判定関数
		static bool IsDividend(const std::string_view Text, size_t End); // 数と単位の直後に除算の記号が続くかの判定関数

		static bool HasQuotedServerTag(
			const std::string_view Literal,
			const std::span<const std::pair<std::string_view, std::string_view>> Tags
		); // 二重引用符を含むサーバー側のタグを持つ文字列かの判定関数

		static bool HasNamedCodeChild(const ::ParsedTree &SrcTree, const CommentSeparation &Separated, const TSNode Node); // アンカーへ紐付けたコメントを除いた名前付の子の有無の判定関数
		static bool HasCompleteErrorUnit(const ::ParsedTree &SrcTree, const TSSymbol Symbol, const TSNode Parent); // 外側の境界と種別が確定した完全なエラー単位かの判定関数
		static TSNode SrcNode(const Origin &Src, const ParsedNodes RecordedNodes, const std::span<const TSNode> ExtraNodes); // 出所のパーサーノードの取得関数
		static bool IsValComparison(const ::ParsedTree &SrcTree, const TSNode Node); // 値の名前の後の `<` の比較かの判定関数
		static std::unordered_map<const void *, uint8_t> PrepareTemplateContexts(const ::ParsedTree &SrcTree); // 比較を型引数と誤読した山括弧の一括判定関数
		static bool IsPreprocDirectiveAt(const std::string_view Raw, const size_t Pos); // プリプロセッサーディレクティブかの判定関数

		static HiddenTextKind ClassifyHiddenText(
			const ::ParsedTree &SrcTree,
			const TSNode Host,
			const TokenSpacingMode Spacing,
			const std::pair<uint32_t, uint32_t> &Range
		); // 隠れたテキストの扱いの分類関数

		static bool HasOpaqueHidden(
			const ::ParsedTree &SrcTree,
			const TSNode Host,
			const TokenSpacingMode Spacing,
			const uint32_t From,
			const uint32_t To,
			GapExclusions &Gaps
		); // トークンにしない隠れたテキストを持つ間隙かの判定関数

		static uint8_t GetTemplateReading(const std::unordered_map<const void *, uint8_t> &Misreads, const TSNode Node); // 山括弧の読みの控えの取得関数
		static bool IsMisparsedGenericOpener(const ::ParsedTree &SrcTree, const TSNode Node); // 一覧の要素へ分けて誤読したジェネリック呼出の型引数の開きの判定関数
		static TSNode GetMisreadFunctionBody(const ::ParsedTree &SrcTree, const ParsedChild &Decl); // メンバーの初期値と誤読した関数の本体の取得関数
		static TSNode GetSlotNeighbor(const ::ParsedTree &SrcTree, const TSNode Node, const bool IsLater); // 型引数列に見え得る一覧の要素の隣の要素の取得関数

		static std::optional<std::string> CommentFreeGap(
			const ::ParsedTree &SrcTree,
			const CommentSeparation &Separated,
			const uint32_t From,
			const uint32_t To,
			const std::vector<std::pair<uint32_t, uint32_t>> &CommentRanges
		); // コメントを除いた間隙の取得関数

		static bool ShouldPreserveAdjacency(const SyntaxModel &Syntax, const NodeId Parent, const NodeId Next); // 原文の隣接が読みを決める境界かの判定関数
		static void RecordGoBindingFacts(SyntaxModel &Syntax); // Go の短い宣言の既存束縛への代入の記録関数
		static bool HasDecodedIdentifierEscape(const ReadingRules &Reading, const std::string_view Name, size_t &Pos, char32_t &Point); // 識別子の中の Unicode のエスケープのデコード関数
		static bool IsFormatChar(const char32_t Point); // 識別子の書式文字の判定関数
		static bool HasEmptyFinalBody(const ::ParsedTree &Src, TSNode Node); // 構文の末尾が空の波括弧の本体かの判定関数
		static TSNode GetBlockOwner(const ::ParsedTree &Src, const TSNode Node, const TSNode Parent); // 括弧・ブロックの所有構文の取得関数
		static bool IsBodilessFunction(const ::ParsedTree &Src, const TSNode Node); // 本体の無い関数の宣言かの判定関数
		static bool IsAbsent(const TSNode Node); // パーサーがエラーの回復で補った，原文に文字の無い構文かの判定関数
		static bool IsDetached(const ::ParsedTree &Src, const TSNode Node); // 出力の行に文・見出として残らない子かの判定関数
		static bool DoesCommentOwnEnd(const ::ParsedTree &SrcTree, const CommentSeparation &Separated); // 分離したコメントが入力の末尾を所有するかの判定関数
		static bool DoesEndInLiteral(const ::ParsedTree &SrcTree, const ParseInput &Input, const uint32_t End); // エラー領域が閉じないリテラルの内容で終わるかの判定関数
		static bool DoesStartWithCodeCloser(const ::ParsedTree &SrcTree, const uint32_t Start); // エラー領域がコードの終了タグで始まるかの判定関数
		static bool DoesOpenBrokenBlankTag(const ::ParsedTree &SrcTree, const uint32_t Start); // 開始の区切の後のタグが，コードを持たずに改行を持つかの判定関数
		static bool DoesStartWithHeaderEnd(const ::ParsedTree &SrcTree, const uint32_t Start); // エラー領域が見出を終える語・区切で始まるかの判定関数

		static bool HasCodeText(
			const ::ParsedTree &SrcTree,
			const uint32_t Start,
			const uint32_t End,
			const std::optional<uint32_t> OpenFrom
		); // 範囲がコメント以外にコードのテキストを持つかの判定関数

		static bool HasOpaqueComment(
			const ::ParsedTree &SrcTree,
			const CommentSeparation &Separated,
			const TSNode Node,
			const std::span<const ParsedChild> Children
		); // エラー領域の不透明な本文として分離しなかったコメントを直に囲むノードかの判定関数

		static bool HasOnlyDirectiveLines(const ::ParsedTree &SrcTree, const ParseInput &Input, const uint32_t From, const uint32_t To); // 範囲の先頭の行の後に，読めなかったディレクティブの行だけが続くかの判定関数
		static bool DoesCloseBindIndent(const ::ParsedTree &SrcTree, const TSNode Node); // 閉じの前のインデントを，補間を含む全ての行へ要求する引用かの判定関数

		static std::optional<bool> GetStructuralVerbatim(
			const ::ParsedTree &SrcTree,
			const TSNode Node,
			const RoleSet &Roles,
			const std::span<const ParsedChild> Children,
			const bool HasFilePreamble
		); // 原文の構造だけで子へ降りずテキストを保つかを決めるノードの判定関数

		static bool IsTemplateBoundaryToken(const ::ParsedTree &SrcTree, const uint32_t Start, const uint32_t End); // テンプレートの地の文と区切を表す解析用のトークンかの判定関数

		static bool IsVerbatimNode(
			const ::ParsedTree &SrcTree,
			const CommentSeparation &Separated,
			const TSNode Node,
			const RoleSet &Roles,
			const std::span<const ParsedChild> Children,
			const bool HasFilePreamble
		); // 子へ降りずテキストを保つノードかの判定関数

		template<class Fragment> static std::string JoinUninserted(
			const std::vector<uint32_t> &Inserted,
			const uint32_t From,
			const uint32_t To,
			const Fragment &Piece
		); // 解析用に補った位置を除く範囲の断片を繋いだテキストの合成関数

		static std::string GetVerbatimText(
			const ::ParsedTree &SrcTree,
			const CommentSeparation &Separated,
			const std::vector<uint32_t> &Inserted,
			const TSNode Node,
			const uint32_t End
		); // テキストを保つノードのテキストの取得関数

		static void RebindParenthesizedDecls(
			const ::ParsedTree &SrcTree,
			const GrammarProfile &Profile,
			const ParsedNodes RecordedNodes,
			const std::span<const TSNode> ExtraNodes,
			std::vector<Origin> &Sources,
			ProjectionResult &Result
		); // 呼出又は其れへの代入と読まれた括弧付宣言子の投影の修復関数

		static void RecordAngleParens(SyntaxModel &Syntax, const std::vector<ReadingFact> &Readings); // 型引数の中の比較・シフトの括弧の保持条件の記録関数

		static void RecordFacts(
			const GrammarProfile &Profile,
			const ::ParsedTree &SrcTree,
			const ParseInput &Input,
			SyntaxModel &Syntax,
			const CommentSeparation &Separated,
			const std::vector<Origin> &Sources,
			const std::span<const TSSymbol> Symbols,
			const ParsedNodes RecordedNodes,
			const std::span<const TSNode> ExtraNodes,
			const std::unordered_set<const void *> &BrokenMissingParents,
			const std::unordered_set<const void *> &BrokenSubtrees,
			const std::vector<bool> &IsSeparatedBefore,
			GapExclusions &Gaps
		); // 構文事実の記録関数

		static size_t GetFrontMatterEnd(const std::string_view Text); // ファイルの先頭のメタデータの終わりの取得関数
		static size_t GetKeptEnd(const std::span<const std::pair<size_t, size_t>> Kept, const size_t Pos); // 位置を含む原文の儘保つ範囲の終わりの取得関数

		static std::vector<std::pair<size_t, size_t>> RecordMarkupFacts(
			const ::ParsedTree &SrcTree,
			SyntaxModel &Syntax,
			const std::vector<Origin> &Sources,
			const ParsedNodes RecordedNodes,
			const std::span<const TSNode> ExtraNodes,
			const bool HasFilePreamble
		); // ドキュメントの表示境界の投影関数

		static void RecordOwnedRegions(
			const ::ParsedTree &SrcTree,
			const std::vector<Origin> &Sources,
			const ParsedNodes RecordedNodes,
			const std::span<const TSNode> ExtraNodes,
			const OwnedInputRoutes &Owned,
			const std::span<const std::pair<size_t, size_t>> Kept,
			ProjectionResult &Result
		); // 子の所有領域とコード・コメントの所有経路の投影関数

		static void RecordEmbeddedElements(
			SyntaxModel &Syntax,
			const ParseInput &Input,
			const std::vector<Origin> &Sources,
			const ParsedNodes RecordedNodes,
			const std::span<const TSNode> ExtraNodes
		); // 埋込内容を所有する要素の順の記録関数

		static void RebindDeferredLiteralBodies(SyntaxModel &Syntax, const std::vector<Origin> &Sources); // 閉括弧の内側へ読まれた逐語本文を文の後へ移す関数
		static void RebindEmbeddedBranches(SyntaxModel &Syntax, CommentRepository &Comments); // 埋込コードと枝の所属の修復関数
		static void RebindBinaryOperators(SyntaxModel &Syntax, const ReadingRules &Reading, std::vector<Origin> &Sources); // 誤読した二項演算子の連鎖を優先順位で結び直す関数
		static void RebindSwiftPostfix(SyntaxModel &Syntax); // Swift の後置の式の結付の修復関数
		static void RecordImportFields(SyntaxModel &Syntax); // 関数インポートの対象・別名と名前空間の投影関数
		static void RecordBindingFields(SyntaxModel &Syntax, const NodeId Id); // 束縛構造から子のフィールドを補う関数
		static std::string GetCmpNameOf(const ReadingRules &Reading, std::string_view Name, const bool IsLabel); // 識別子の比較用の名前の取得関数
		static void RecordNames(SyntaxModel &Syntax, const ReadingRules &Reading); // 比較名と綴りの事実の記録関数
		static void RecordUnreadNames(const GrammarProfile &Profile, SyntaxModel &Syntax); // 読みの分かれる範囲が影響し得る名前の記録関数
		static void RecordMemberRoles(const GrammarProfile &Profile, SyntaxModel &Syntax, const MemberFactMode Mode); // 確認済の標準対象の効果を役割へ投影する関数
		static void RecordLintFacts(const GrammarProfile &Profile, SyntaxModel &Syntax); // 静的解析だけが読む事実の記録関数
		static void RestoreEmbeddedDoc(std::string &Text, const unsigned char Marker); // マーカー除去
		static CommentSeparation SeparateComments(const ::ParsedTree &Src, const ParseInput &Input); // 原文のコメント分離関数

		static void CollectBrokenNodes(
			const ::ParsedTree &SrcTree,
			const ParseInput &Input,
			const ParsedNodes Nodes,
			const std::span<const std::pair<uint32_t, uint32_t>> TemplateDecls,
			std::unordered_set<const void *> &BrokenMissingParents,
			std::unordered_set<const void *> &BrokenSubtrees
		); // 許容対象外の破損を含むノードと，補完トークンを直接持つノードの収集関数

		static InputIssues CollectIssues(
			const ::ParsedTree &SrcTree,
			const SyntaxModel &Syntax,
			const ParseInput &Input,
			const std::vector<Origin> &Sources
		); // 部分整形で警告する入力の問題の収集関数

		static ProjectionResult ProjectNodes(
			const GrammarProfile &Profile,
			const ::ParsedTree &SrcTree,
			const ParseInput &Input,
			CommentSeparation &Separated
		); // コメントを分離した解析結果のノード表への投影関数

		static const KindDef &GetProtectionRootKind(); // 独立した最上位の構文単位を並べる種別の取得関数

	public:

		// 投影
		static ProjectionResult Project(const GrammarProfile &Profile, const ::ParsedTree &SrcTree, const ParseInput &Input); // 構文・コメント・入力の問題への投影関数

		SourceProjector() = delete; // コンストラクター（禁止）
	};
} // namespace Core
