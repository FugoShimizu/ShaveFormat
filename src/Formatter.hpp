#pragma once

#include "Core/CommentPlacer.hpp"
#include "Core/CommentRepository.hpp"
#include "Core/LineBreaker.hpp"
#include "Core/OutputPosition.hpp"
#include "Core/OwnedInputRoutes.hpp"
#include "Core/SourceProjector.hpp"
#include "Lint/LintAnalyzer.hpp"
#include "Profile/GrammarProfile.hpp"
#include "Util/InputIssues.hpp"
#include "Util/InputNormalization.hpp"
#include "Util/InputNormalizer.hpp"
#include "Util/Lang.hpp"
#include "Util/LayoutTypes.hpp"
#include "Util/MarkupReferences.hpp"
#include "Util/ParseAdapter.hpp"
#include "Util/ParsedTree.hpp"
#include "Util/SourceEncoding.hpp"
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

enum class FormatClassification {Unchanged, Changed, Failed, Partial, Skipped}; // 完全整形・部分整形・見送・失敗の分類

using LintWarningList = std::vector<LintWarning>; // 整形結果の規約警告列

// `Main` が表示する付加診断（理由又は規約警告とは別の１行）
struct FormatDiagnostic {
	std::optional<Core::OutputPoint> Point; // 得れた場合のテキスト上の位置
	std::string Text; // 区分・原因と対処
};

// 整形結果と其の診断情報（整形仕様 4.3，本文も結果が持ちソースを書き換えない）
struct FormatResult {
	std::string Text; // 整形後のテキスト（整形しなかった場合は原文）
	FormatClassification Classification = FormatClassification::Unchanged; // 整形の結果の分類
	LintWarningList Warnings; // 最終候補の静的解析の警告
	InputNormalization Normalization; // 出力へ反映した入力表現の正規化
	std::vector<FormatDiagnostic> Diagnostics; // `Main` が表示する付加診断

	#if defined(ShaveFormatObservationTestHooks)

	std::string Observed; // `Main` が表示する読取専用な観測

	#endif

	ParseIssue InputIssue = ParseIssue::None; // 部分整形と見送の破損の確度
	std::optional<Core::OutputPoint> ReasonPoint; // 原文の見送・失敗位置（位置が得れた場合）
	FailureReason Reason = FailureReason::None; // 見送又は失敗の理由と例外の文言
};

// 整形パイプライン制御クラス
class Formatter {
private:

	// HTML に埋め込んだコードの処理状況（ドキュメント順の埋込毎）
	struct EmbeddedCode {
		std::string Note; // 部分整形又は見送の通知
		InputNormalization Normalization; // 親の最終候補へ反映する子の表現の正規化
		std::string Diagnostic; // 区分と対処を１度だけ表示する付加診断

		#if defined(ShaveFormatObservationTestHooks)

		std::string Observed; // 子の中核モデルの読取専用な観測

		#endif
	};

	// 子のコードとコメントの別々の所有経路
	struct EmbeddedOutput {
		std::shared_ptr<const Core::SyntaxModel> Syntax; // 親の静的解析と観測だけが子の所有記録と共に読む正規化後の構文
		std::shared_ptr<const LaidOutCode> Code; // 親の中核へ渡すコードだけの経路
		std::shared_ptr<const Core::CommentRepository> Comments; // 子の配置と静的解析だけへ渡す所有記録
		MarkupReferences References; // 親の内容の文字参照から字へ換えた対応（出力の字を親が同じ字に読む綴りで書く）
		bool HasSharedReferences = false; // 字の儘の中身が，XML の読みでは文字参照を持つか
		std::span<const std::pair<std::string_view, std::string_view>> ServerTags; // 親の文書で別の処理系が綴りの儘読むサーバー側のタグの開きと閉じ
		bool CanWiden = true; // 親の出力のエンコーディングが全角の区切子を表せるか
	};

	// 確定した子の結果（同じ入力を整形し直す時に共有する）
	struct EmbeddedChild {
		FormatResult Result; // 子の整形の分類・通知
		EmbeddedOutput Output; // 子の出力の所有経路
	};

	// 埋込の要素の，正規化したテキストでの位置毎の確定済の事実
	struct EmbeddedState {
		std::unordered_map<uint32_t, ParseIssue> ChangedEnds; // 整形した結果を置くと中身の終わりが変わる要素と，其の中身の破損の区分
		std::unordered_map<uint32_t, EmbeddedChild> Children; // 整形した中身
	};

	// 此の候補の各工程の所有結果
	struct CoreRun {
		std::shared_ptr<Core::SyntaxModel> Normalized; // １度だけ正規化した構文
		std::shared_ptr<const LaidOutCode> Code; // 確定した変更不能なコード
		Core::CommentRepository Comments; // 同期・本文正規化済のコメント
		InputIssues Issues; // 部分整形で警告する位置と理由

		#if defined(ShaveFormatObservationTestHooks)

		std::string Observed; // 中核の読取専用な観測

		#endif
	};

	// 入力構文破損の固定通知
	static constexpr std::string_view SyntaxErrorWarning = "Parser could not read part of the source; formatting is partial";
	const Core::LineBreaker Breaker; // 行幅を持つ `LineBreaker`（行幅を知るのは此のオブジェクトだけで，工程へは値を渡さない）
	static bool CanPreserveEmbedded(const FailureReason Reason); // 子の見送時に原文保持を許す理由の判定関数
	static std::string GetParseNotice(const ParseIssue Issue); // 破損の区分と対処の付加診断の取得関数

	static void NoticeDrops(
		const LaidOutCode &Code,
		const Core::CommentRepository &Comments,
		const std::unordered_map<Core::NodeId, std::vector<Core::CommentDrop>> &Reasons,
		const InputNormalizer::NormalizedInput &Input,
		std::vector<FormatDiagnostic> &Diagnostics
	); // 計画に無い通常コメントの脱落の通知関数

	#if defined(ShaveFormatObservationTestHooks)

	std::string ObservedCore(const LaidOutCode &Code, const char32_t OpaqueBase, const OutputEncoding &Encoding) const; // 中核の出力の観測のテキストの取得関数

	#endif

	CoreRun RunCore(
		const GrammarProfile &Profile,
		const char32_t OpaqueBase,
		const bool CanWiden,
		ParseInput &Input,
		std::optional<ParsedTree> &Parsed,
		std::optional<ParserWorkspace> &ParserMemory
	) const; // 中核の工程を適用し，各工程の所有結果を返す関数

	FormatClassification FormatEmbeddedCode(
		ParsedTree &Src,
		const std::span<const ParseAdapter::EmbeddedContent> Contents,
		const std::span<const std::pair<uint32_t, uint32_t>> ProtectedRanges,
		const bool ShouldLint,
		const char32_t OpaqueBase,
		const bool CanWiden,
		std::vector<EmbeddedCode> &Embeds,
		Core::OwnedInputRoutes &Owned,
		EmbeddedState &State,
		FormatResult &Result
	) const; // HTML に埋め込んだコードの整形関数

	FormatClassification FormatCode(
		const GrammarProfile &Profile,
		std::string &Src,
		const bool ShouldLint,
		FormatResult &Result,
		EmbeddedOutput *const Embedded,
		const char32_t OpaqueBase = 0,
		EmbeddedState State = EmbeddedState()
	) const; // コードの整形関数

public:

	// 原文の整形と実行設定の受取
	FormatResult Format(const std::string &RawSrc, const ::Lang Lang, const bool ShouldLint) const; // ソース整形関数

	explicit Formatter(const Core::LineBreaker &LineBreaking); // コンストラクター（`LineBreaker` の受取）
};
