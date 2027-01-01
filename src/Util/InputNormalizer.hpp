#pragma once

#include "FormatLimitExceeded.hpp"
#include "InputNormalization.hpp"
#include "ParsedTree.hpp"
#include "SourceEncoding.hpp"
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

class GrammarProfile;

struct ParsePreparation;
struct ReadingRules;

// 解析の前に入力の表現だけを正規化するクラス（AST の判断も整形の判断も行わない）
class InputNormalizer {
private:

	friend struct ParsedTreeAccess; // 試行解析の未完了と位置の不適合を検査で区別する

	// 原文の宣言の位置と受理した正準名
	struct EncodingDeclaration {
		size_t Start = std::string::npos; // 宣言の値の開始位置（宣言が無ければ無）
		std::string_view ParsedEncoding; // 解析中の最初の要素の宣言の正準名（無ければ空）
		std::string Name; // 宣言の正準名
	};

	// 入力の表現とエンコーディングの判定
	static bool HasUnicodeSeparator(const GrammarProfile &Profile, const std::string_view Src); // Unicode の区切の有無の判定関数
	static bool HasFoldedCrLfOutside(std::string &Src, const std::vector<std::pair<uint32_t, uint32_t>> &Literals); // CRLF の正規化関数
	static std::string_view ReadEncodingLabel(const ReadingRules &Reading, const std::string_view Text); // 標準のラベルから正準名を取得する関数
	static std::optional<std::pair<std::string_view, std::string_view>> ReadEncodingAttribute(std::string_view &View); // エンコーディングの prescan の属性と値の読取関数
	static std::string_view ReadContentEncoding(const ReadingRules &Reading, std::string_view View); // `content` 属性の宣言の読取関数
	static std::string_view ReadXmlEncoding(const ReadingRules &Reading, std::string_view View); // prescan の XML 宣言の読取関数
	static std::string_view ReadWideXmlOpener(const std::string_view Text); // 先頭の UTF-16 の XML 開始記法の読取関数

	static std::string_view ReadMarkupEncoding(
		const ReadingRules &Reading,
		const std::string_view Text,
		bool &HasEncodingConflict,
		std::string_view &ParsedEncoding
	); // 先頭の読みと解析中の `meta` 宣言の照合関数

	static std::string_view ReadByteEncoding(const ReadingRules &Reading, const std::string_view Text); // 厳密なバイト列の宣言の読取関数

	static FailureReason::Kind GetEncodingDeclFailure(
		const GrammarProfile &Profile,
		const std::string_view Text,
		const bool HasFilePreamble,
		const bool HasBom,
		EncodingDeclaration &Declaration
	); // 入力のエンコーディング宣言の位置と値の受理判定関数

	static size_t CountBom(const std::string_view Src); // 先頭の UTF-8 の BOM の数の取得関数
	static bool HasWideBom(const std::string_view Src); // 先頭の UTF-16，UTF-32 の BOM の有無の判定関数

	static bool HasNormalizedNewlines(
		const GrammarProfile &Profile,
		std::string &Src,
		const bool HasDataBoundary,
		const bool HasUnicodeSeparator,
		FailureReason &Reason,
		std::optional<ParsedTree> &Trial,
		std::shared_ptr<ParsePreparation> &Preparation,
		InputNormalization &Changes
	); // 改行コードの正規化関数

	static std::vector<std::pair<uint32_t, uint32_t>> GetRejectedOpaqueUnits(
		const GrammarProfile &Profile,
		const std::string &Src,
		const bool HasDataBoundary,
		const char32_t Base,
		std::optional<ParsedTree> &Trial
	); // 受理する位置の外の不透明な文字を含む最小のノードの取得関数

	static size_t GetDecodedDataStart(
		const GrammarProfile &Profile,
		SourceEncoding &Encoding,
		const std::string &Src,
		std::string &Decoded,
		std::vector<std::pair<uint32_t, uint32_t>> &Offsets,
		FailureReason &Reason
	); // 宣言に従ってデコードした文字で読む実行停止後のデータの開始位置の取得関数

public:

	// 入力の表現の正規化の結果（整形仕様 4.3 の `NormalizedInput`，原文は書き換えない）
	struct NormalizedInput {
	private:

		friend struct InputNormalizerAccess; // 原文の行頭表を検査から観測する
		friend class InputNormalizer;

		// 正規化した位置から原文への対応
		std::vector<std::pair<uint32_t, uint32_t>> Offsets; // 正規化位置と原文位置の対応が変わる境界
		std::vector<uint32_t> LineStarts; // 原文上の論理行の開始

	public:

		// 正規化した本文と受理の結果
		bool HasFilePreamble = true; // ファイル先頭の BOM を持ち得る入力か
		std::string Text; // 正規化したテキスト
		std::optional<Core::OutputPoint> ReasonPoint; // 受理しない宣言の原文上の位置
		FailureReason Reason; // 受理しない入力の見送の理由（受理すれば無）
		std::optional<ParsedTree> Trial; // 同じテキストと文法の試行解析の結果
		std::shared_ptr<ParsePreparation> Preparation; // 同じ入力世代の解析用の準備の結果
		bool IsFormChanged = false; // エンコーディング・BOM・改行様式を変えたか（入力表現の変換も整形差分に含める）
		std::shared_ptr<SourceEncoding> Encoding; // 出力を元のバイト表現へ戻す対応（出力のエンコーディングと共有する）
		InputNormalization Changes; // 表現の正規化で実際に変えた事実
		size_t DataStart = std::string::npos; // 実行停止後のデータの正規化済ソースでの開始位置（無ければ無）
		std::string_view ParsedEncoding; // 解析中の最初の要素の宣言の正準名（無ければ空）
		char32_t OpaqueBase = 0; // 親又は此の入力が不透明なバイトを表した字の先頭（不透明なバイトを読まなければ０）
		std::vector<std::pair<uint32_t, uint32_t>> OpaqueUnits; // 受理する位置の外の不透明な文字を含む最小のノードの正規化したテキストの範囲
		std::optional<Core::OutputPoint> GetPoint(const std::optional<uint32_t> Offset) const; // 入力の診断位置の取得関数
		std::span<const std::pair<uint32_t, uint32_t>> GetOffsets() const; // 正規化した位置と原文の位置の対応が変わる境界の取得関数
	};

	// 改行の読取と入力の正規化
	static bool ShouldReadLoneCrAsNewline(const GrammarProfile &Profile); // 単独の CR を行の終わりに読む記法かの判定関数
	static bool IsPrescanDeclaration(const ReadingRules &Reading); // 先頭の範囲又は先頭のバイト列のコードで宣言を読む文法かの判定関数

	static OutputEncoding ResolveOutputEncoding(
		const GrammarProfile &Profile,
		const NormalizedInput &Input,
		const LaidOutCode &Code,
		const CommentPlacementPlan &Plan
	); // 出力のエンコーディングと，出力の BOM とエンコーディング宣言から選ぶ読みの取得関数

	static std::optional<bool> IsEncodingKept(
		const GrammarProfile &Profile,
		const NormalizedInput &Input,
		const std::string_view Head
	); // 出力の先頭の行が処理系の読むエンコーディングを入力から変えないかの判定関数

	static size_t GetWrittenSize(const NormalizedInput &Input, const std::string_view Text); // 内部の文字を出力のエンコーディングで書いた時のバイト数の取得関数

	#if defined(ShaveFormatObservationTestHooks)

	static OutputEncoding ResolveLayoutEncoding(const GrammarProfile &Profile, const NormalizedInput &Input); // コメントを置かない配置の観測のエンコーディングの取得関数

	#endif

	static NormalizedInput Normalize(
		const GrammarProfile &Profile,
		const std::string &RawSrc,
		const bool HasFilePreamble = true,
		const char32_t OpaqueBase = 0
	); // 入力の受理の判定と表現の正規化関数

	InputNormalizer() = delete; // コンストラクター（禁止）
};
