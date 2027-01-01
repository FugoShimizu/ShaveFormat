#pragma once

#include <tree_sitter/api.h>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

// 文法と入力の前方宣言
class GrammarProfile;
class ParsedTree;

struct ParseInput;
struct ParsedChild;

// 指定文法に依る構文解析と適応済の解析結果の受理を担うクラス（整形仕様 4.1，4.4 の `Parse`）
class SyntaxParser {
private:

	// パーサーの削除子（解放を所有者へ任せ，ムーブ・破棄を既定の物にし，解放の本体を全ての翻訳単位へ見せて所有者の破棄の展開を翻訳単位毎に変えない）
	struct Deleter {
		/**
		 * パーサー解放関数
		 * O(1)
		 * @param Target 解放するパーサー
		 */
		inline void operator()(TSParser *const Target) const {
			// 所有するパーサーの解放
			ts_parser_delete(Target);
			// 終了
			return;
		}
	};

	// パーサーの所有と入力の受理判定
	std::unique_ptr<TSParser, Deleter> Handle; // tree-sitter のパーサー

	static TSTree *ParseUntil(
		TSParser *const Parser,
		const TSInput Input,
		const TSTree *const OldTree,
		const std::chrono::steady_clock::time_point &Until
	); // 期限を使う解析関数

	static bool IsToleratedBreak(const ParsedTree &Src, const TSNode Node, const std::span<const TSNode> Ancestors); // 許容破損の判定関数
	static bool HasContinuationComment(const ParsedTree &Src, std::optional<uint32_t> &IssueOffset); // 行継続の直後のコメントの有無の判定関数
	static bool HasArrowOperandMisuse(const ParsedTree &Src, std::optional<uint32_t> &IssueOffset); // アロー関数を被演算子に置いたエラーの有無の判定関数
	static bool HasImplicitTerminatorMisuse(const ParsedTree &Src, std::optional<uint32_t> &IssueOffset, ParseInput &Input); // 自動の文終端が構文の内部へ入るか，文の間に終端の無い入力エラーの判定関数
	static bool HasStmtLineBreak(const ParsedTree &Src, std::optional<uint32_t> &IssueOffset, std::vector<uint32_t> &Offsets); // 論理行の改行とインデントの成立条件の判定関数
	static bool HasRejectedVal(const ParsedTree &Src, std::optional<uint32_t> &IssueOffset); // 処理系が拒む値の数とトークンの有無の判定関数
	static bool HasRejectedNul(const ParsedTree &Src, std::optional<uint32_t> &IssueOffset); // 破損又は名前の無いトークンへ入った NUL の有無の判定関数
	static bool HasRejectedSpace(const ParsedTree &Src, std::optional<uint32_t> &IssueOffset); // 処理系が拒むトークンの間の空白の字の有無の判定関数
	static std::optional<uint32_t> EmptyBlockAt(const ParsedTree &Src); // 本体を失ったインデントのブロックの有無の判定関数
	static bool IsContentLexeme(const ParsedTree &Src, const TSNode Node); // 中身を持つトークンのノードかの判定関数
	static bool HasDiscardedSyntax(const ParsedTree &Src, const uint32_t Relation); // 回復で捨てた構文（コメントとエラーのラッパーを除く）を持つエラーかの判定関数
	static bool IsLostHeaderToken(const ParsedTree &Src, const uint32_t Relation); // 関数の見出の直下で構文を伴わずにトークンだけを捨てたエラーかの判定関数
	static bool HasBodyLikeFollower(const ParsedTree &Src, const uint32_t Function); // 関数の後の兄弟が其の関数の本体と同じ記号で始まるかの判定関数
	static void ProtectBrokenDeferredLines(const ParsedTree &Src, ParseInput &Input); // 開始行の文の境界を確定出来ないヒアドキュメントを保護範囲として渡す関数

public:

	// 解析の期限と構文の受理
	static constexpr int64_t DeadlineBaseMicros = 5000000; // 解析１回の期限の固定分（整形仕様 10.1 の５秒）
	static bool IsBrokenNode(const ParsedTree &Src, const TSNode Node, const std::span<const TSNode> Ancestors); // 構文破損ノードの判定関数
	static TSNode JsonTrailingCommaToken(const ParsedTree &Src, const TSNode Node); // JSON の末尾カンマを表す破損からカンマを得る関数
	static bool MarkUntrustedErrors(const ParsedTree &Src, std::vector<uint8_t> &Wide); // 境界を確定出来ないエラー領域の記録関数
	static const ParsedChild *GetNextCodeSibling(const ParsedTree &Src, const uint32_t Relation); // コメントを除く次の兄弟の取得関数
	static std::optional<std::pair<uint32_t, uint32_t>> MissingDeferredEndAt(const ParsedTree &Src); // 終端を持たないヒアドキュメントの取得関数
	static std::optional<uint32_t> UnclosedAttributeValAt(const ParsedTree &Src); // タグを持つドキュメントの閉じない属性値の開きの取得関数
	static std::optional<uint32_t> UnclosedCommentAt(const ParsedTree &Src); // コードの中の閉じの無いコメントの開きの取得関数
	static bool IsErrorValBrace(const ParsedTree &Src, const uint32_t Relation); // エラーの直下で `=` の直後に開く波括弧かの判定関数
	static bool IsFunctionDeclarator(const ParsedTree &Src, const TSNode Node, TSNode &Declarator); // 宣言子のラッパーと派生を名前迄辿り，名前に最も近い派生が関数であるかを確認する関数
	static bool IsLocalMissingValue(const ParsedTree &Src, const TSNode Node, const std::span<const TSNode> Ancestors); // 実在する宣言の区切で範囲を限定出来る初期値だけの欠落かの判定関数
	static uint32_t CountBrokenNodes(const ParsedTree &Src, const TSNode Node, std::vector<uint32_t> *const Starts = nullptr); // 壊れたノード (`ERROR` / `MISSING`) の計数関数
	static uint32_t CountMalformedCDefs(const ParsedTree &Src); // 宣言子の成立を確認出来ない定義と宣言の共有計数関数
	static std::string_view ReadDirective(const ParsedTree &Src, const ParsedChild &Node); // 前処理の指示の葉の名前の取得関数
	static ParsedTree Parse(const GrammarProfile &Profile, ParseInput &Input); // 適応済の木を受理する関数
	TSTree *Parse(const std::string_view Text, bool &IsExpired) const; // 期限付の構文解析関数
	TSTree *Parse(const std::string_view Text, const TSTree *const OldTree, bool &IsExpired) const; // 編集済の木を共有する期限付の構文解析関数
	bool CanSetGrammar(const TSLanguage *const Grammar); // 文法の設定関数（実行時ライブラリーと非互換なら `false`）

	SyntaxParser(); // コンストラクター（文法を設定しないパーサーの構築）
};
