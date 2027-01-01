#include "Formatter.hpp"
#include "Core/Canonicalizer.hpp"
#include "Core/CodeLayout.hpp"
#include "Core/CommentPlacer.hpp"

#if defined(ShaveFormatObservationTestHooks)

#include "Core/CoreObservation.hpp"

#endif

#include "Core/DocCommentSynchronizer.hpp"
#include "Core/SourceProjector.hpp"
#include "Core/SyntaxNormalizer.hpp"
#include "Util/CommentNormalizer.hpp"
#include "Util/FormatLimitExceeded.hpp"
#include "Util/InputNormalizer.hpp"
#include "Util/MarkupReferences.hpp"
#include "Util/OutputFinalizer.hpp"
#include "Util/ParseAdapter.hpp"
#include "Util/ParsedTree.hpp"
#include "Util/SyntaxParser.hpp"
#include "Util/TextEdit.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace {
	/**
	 * 最終テキストの位置と警告一覧の行順への警告の整列関数
	 * 行毎の桶へ検出順に分け，同じ行の中だけを列と警告一覧の行順で安定に並べる
	 * 警告数 W，最大の行 R，行毎の警告数 Wᵣ に対し O(W + R + Σ Wᵣ log Wᵣ)
	 * @param Warnings 並べる警告と通知
	 * @throws std::bad_alloc 桶又は並べた列を確保出来ない場合
	 * @throws std::length_error 桶又は並べた列の要素数上限を超える場合
	 */
	void SortWarnings(std::vector<LintWarning> &Warnings) {
		// 並べ替えの無い列の終了
		if(Warnings.size() < 2) return;
		std::vector<size_t> Starts; // 行毎の桶の先頭（末尾に全体の終端）
		for(const LintWarning &Warning : Warnings) {
			if(Starts.size() < size_t{Warning.Row} + 2) Starts.resize(size_t{Warning.Row} + 2);
			++Starts[Warning.Row + 1];
		}
		for(size_t Row = 1; Row < Starts.size(); ++Row) Starts[Row] += Starts[Row - 1];
		std::vector<size_t> Order(Warnings.size()), Next(Starts.begin(), Starts.end() - 1); // 並べた位置毎の元の位置と，行毎の次の書込位置
		for(size_t Idx = 0; Idx < Warnings.size(); ++Idx) Order[Next[Warnings[Idx].Row]++] = Idx;
		std::vector<LintWarning> Sorted;
		Sorted.reserve(Warnings.size());
		for(const size_t Idx : Order) Sorted.push_back(std::move(Warnings[Idx]));
		for(size_t Row = 0; Row + 1 < Starts.size(); ++Row) if(Starts[Row + 1] - Starts[Row] > 1) {
			std::stable_sort(Sorted.begin() + Starts[Row], Sorted.begin() + Starts[Row + 1]);
		}
		Warnings = std::move(Sorted);
		// 終了
		return;
	}
} // namespace

/**
 * 子の見送時に原文保持を許す理由の判定関数（整形仕様 5.6）
 * O(1)
 * @param Reason 子の見送理由（失敗の分類には適用しない）
 * @return 同じ理由の警告を伴って子の原文を保持出来るか
 */
bool Formatter::CanPreserveEmbedded(const FailureReason Reason) {
	// 固定の理由表の照合
	switch(Reason.Val) {
	case FailureReason::ParserUnreadable:
	case FailureReason::InputSyntaxError:
	case FailureReason::UnrecognizedSyntax:
		// 子の原文保持を許す理由の返戻
		return true;
	default:
		// リソース上限等，親へ伝える理由の返戻
		return false;
	}
}

/**
 * 破損の区分と対処の付加診断の取得関数
 * 通知長 L に対し O(L)
 * @param Issue 入力エラーが確定したか，未識別構文か，入力の構文にエラーの無い保護か
 * @return 部分整形の理由と利用者が確認する条件（入力の構文にエラーの無い保護は空）
 * @throws std::bad_alloc 通知の領域を確保出来ない場合
 */
std::string Formatter::GetParseNotice(const ParseIssue Issue) {
	// 処理系で読みが分かれる継続と整形した結果で終わりが変わる埋込内容の保護は，入力の構文を確かめる対処に当たらない為の返戻
	if(Issue == ParseIssue::SplitReading) return std::string();
	// 診断の区分の取得
	const FailureReason Reason =
	Issue == ParseIssue::InputSyntax ? FailureReason::InputSyntaxError : FailureReason::UnrecognizedSyntax;
	// 見送と部分整形で共有する区分と対処の返戻
	return std::string(Reason.GetRemedy());
}

/**
 * 計画に無い通常コメントの脱落の通知関数（整形仕様 8.6，11.3）
 * 配置と同じ判定で置けずに除いた記録又は其の一部の行を，所有記録の順に其の理由と合成テキストのバイト数で通知する（空のコメント行と論理行に含めない縁は脱落に数えない）
 * バイト数は合成テキストを出力のエンコーディングで書いた時の数とする（不透明なバイトを表す字は元の１バイト，整形仕様 5.1.1）
 * 親子の記録の数 C，通知する記録の合成テキストの総長 N，最長の元の文字列の長さ L と固定した表の範囲数 E に対し平均 O(C + N (L + E))（全体で変換するエンコーディングは平均 O(C + N log N + N (L + E))）
 * @param Code 子の所有領域を持つコード配置
 * @param Comments 親の通常記録と子の独立した所有経路
 * @param Reasons 配置時に確定した所有者毎の脱落理由
 * @param Input 正規化した入力
 * @param Diagnostics 脱落の通知の格納先
 * @throws FormatLimitExceeded 記録が記法の定義を持たない場合と，合成テキストを出力のエンコーディングで表せない場合（フォーマッターの不具合）
 * @throws std::bad_alloc 通知又は作業表のメモリーを確保出来ない場合
 * @throws std::length_error 通知又は作業表の要素数が格納先の上限を超える場合
 * @throws std::out_of_range 所有者の脱落理由又は所有領域の子の記録が格納先に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void Formatter::NoticeDrops(
	const LaidOutCode &Code,
	const Core::CommentRepository &Comments,
	const std::unordered_map<Core::NodeId, std::vector<Core::CommentDrop>> &Reasons,
	const InputNormalizer::NormalizedInput &Input,
	std::vector<FormatDiagnostic> &Diagnostics
) {
	// 所有記録毎の脱落の通知
	const auto Notice = [&](const Core::CommentRepository &Repository, const Core::NodeId Region) -> void {
		const std::span<const CommentRecord> Records = Repository.GetRecords();
		const std::vector<Core::CommentDrop> &Found = Reasons.at(Region);
		for(size_t Idx = 0; Idx < Found.size(); ++Idx) if(const Core::CommentDrop &Drop = Found[Idx]; !Drop.Reason.empty()) {
			// 除いた範囲の合成テキストを出力のエンコーディングで書いた時のバイト数（整形仕様 5.1.1，11.3）
			const std::string Text =
			Drop.Lines.empty() ? Core::CommentRepository::Compose(Core::CommentRepository::GetOutputFormOf(Records[Idx])) : Drop.Lines;
			const size_t Size = InputNormalizer::GetWrittenSize(Input, Text);
			Diagnostics.push_back({std::nullopt, "comment dropped (" + std::string(Drop.Reason) + "): " + std::to_string(Size) + " bytes"});
		}
		// 終了
		return;
	};
	Notice(Comments, Core::NoNode);
	for(const OwnedRegionSpan &Region : Code.GetAnchors().OwnedRegions) Notice(Comments.GetOwnedChild(Region.Node), Region.Node);
	// 終了
	return;
}

/**
 * 中核の工程の適用関数（整形仕様 4.4）
 * 投影→構文の正規化とアンカーの移譲→中間表現→行分割→インデントの具体化→ドキュメントの同期→本文の正規化の順に，各段は前の段の結果だけを受け取る
 * 入力・出力長 N，ノード数 V，コメント数 C に依る各工程の費用 T_i に対し O(Σ T_i)
 * @param Profile 入力で確定した文法
 * @param OpaqueBase 親又は此の入力が不透明なバイトを表した字の先頭（読まなければ０）
 * @param CanWiden 出力のエンコーディングが全角の区切子を表せるか
 * @param Input 適応済の入力と修復前のテキスト（子の所有経路は投影へ移す）
 * @param Parsed 受理済の入力解析（投影後に所有を手放す）
 * @param ParserMemory 入力解析の作業領域（入力解析と共に手放す）
 * @return 正規化した構文・コード・コメント・入力の問題と観測の所有結果
 * @throws FormatLimitExceeded コメントのノードが中核の工程へ残る場合，アンカーが不整合の場合，出力が大きさの上限を超える場合，又は子の所有経路の対応が無い場合
 * @throws std::bad_alloc 投影・中間表現・配置又はコメントのメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::system_error 呼出先の同期処理がシステムのエラーで失敗した場合
 */
Formatter::CoreRun Formatter::RunCore(
	const GrammarProfile &Profile,
	const char32_t OpaqueBase,
	const bool CanWiden,
	ParseInput &Input,
	std::optional<ParsedTree> &Parsed,
	std::optional<ParserWorkspace> &ParserMemory
) const {
	// 投影（以後は原文・構文木・コメントと中核の構文を遮断する）
	Core::ProjectionResult Projection = Core::SourceProjector::Project(Profile, *Parsed, Input);
	// 子の所有経路は投影へ移した経路だけで保持し，適応側の共有を此処で手放す
	Input.Owned = Core::OwnedInputRoutes();
	CoreRun Run;
	Run.Issues = Projection.Issues;
	// 投影を終えた解析結果のメモリーと其の作業領域を空ける（最外の作業領域で解析した構文木はノード毎に解放せず，作業領域と纏めて解放する）
	if(ParserMemory->IsOuter()) Parsed->LeaveTreeToWorkspace();
	Parsed.reset();
	ParserMemory.reset();
	#if defined(ShaveFormatObservationTestHooks)
	Core::CoreObservation Observation(Projection.Syntax);
	#endif
	// 構文の正規化とアンカーの移譲
	const Core::RewriteTrace Trace = Core::SyntaxNormalizer().Normalize(Projection.Syntax);
	#if defined(ShaveFormatObservationTestHooks)
	Observation.ObserveSyntax(Projection.Syntax, Trace);
	#endif
	Projection.Comments.Remap(Trace);
	Projection.RegisterDocSites();
	Run.Normalized = std::make_shared<Core::SyntaxModel>(std::move(Projection.Syntax));
	// 移譲の表を使い終え，中間表現と重ねて保持しない
	Core::FormatIR IR = Core::Canonicalizer::Build(*Run.Normalized);
	// 中間表現の構築を終えた構文の順序の修復の作業列を手放す
	Run.Normalized->ReleaseOrderWork();
	// 行分割とコード配置の確定
	#if defined(ShaveFormatObservationTestHooks)
	Observation.ObserveFormat(IR);
	#endif
	// 親がマークアップとして読む字は，行分割の前に出力の綴りとし，行幅を出力の字で数える（整形仕様 5.6）
	if(Input.References) IR.Encode(*Input.References);
	Core::BrokenIR Broken = Breaker.Resolve(std::move(IR));
	#if defined(ShaveFormatObservationTestHooks)
	Observation.ObserveBroken(Broken);
	#endif
	Run.Code = std::make_shared<const LaidOutCode>(Core::CodeLayout::Materialize(std::move(Broken)));
	#if defined(ShaveFormatObservationTestHooks)
	Observation.ObserveLayout(*Run.Normalized, *Run.Code);
	#endif
	// 解決済の要素は配置へコピーし終えた為，メモリーを空ける
	Broken = Core::BrokenIR();
	// 確定済のコード配置に従うドキュメントの同期と本文の正規化
	Run.Comments = std::move(Projection.Comments);
	Core::DocCommentSynchronizer::Synchronize(
		*Run.Normalized,
		*Run.Code,
		Run.Comments,
		OpaqueBase,
		CanWiden,
		Input.HasSharedReferences
	);
	CommentNormalizer::Normalize(*Run.Code, Run.Comments);
	if(Input.References) Run.Comments.SetReferences(*Input.References);
	#if defined(ShaveFormatObservationTestHooks)
	Run.Observed = Observation.Take();
	#endif
	// 中核の所有結果の返戻
	return Run;
}

#if defined(ShaveFormatObservationTestHooks)

/**
 * コメントを置かない配置の観測のエンコーディングの取得関数（整形仕様 5.1.1）
 * 観測を受理規則で再入力出来るテキストにする為，コードの宣言でデコードした入力は，配置にも残る其の宣言のエンコーディングで書く
 * コメントの宣言でデコードした入力と其の他の入力は，宣言の無い配置を内部の UTF-8 の儘書く
 * O(1)
 * @param Profile 対象の文法
 * @param Input 正規化した入力
 * @return 観測の書出のエンコーディングと読み
 */
OutputEncoding InputNormalizer::ResolveLayoutEncoding(const GrammarProfile &Profile, const NormalizedInput &Input) {
	OutputEncoding Result;
	// 宣言はコードの為，コメントを除いても配置の同じ位置又は前に残り，先頭の範囲の中で読まれる
	if(IsPrescanDeclaration(Profile.GetReading()) && Input.Encoding && !Input.Encoding->HasOpaqueBytes()) {
		Result.Encoding = Input.Encoding;
		Result.Reading = OutputEncoding::ReadingKind::Output;
	}
	// 観測の書出のエンコーディングの返戻
	return Result;
}

/**
 * 中核の出力の観測のテキストの取得関数
 * 検査用の翻訳では，コメントを置かない配置計画で終端処理したテキストを行毎に１６進で表す（整形仕様 2.2，12.1）
 * 整形結果・分類は変えず，デコードすると再入力出来るテキストにする
 * コードの断片数 F，テキストの長さ N に対し O(F + N)
 * @param Code `CodeLayout` が確定した変更不能なコードの出力
 * @param OpaqueBase 親又は此の入力が不透明なバイトを表した字の先頭（観測を元のバイトで表し，同じ読みで再入力出来る様にする，読まなければ０）
 * @param Encoding 観測の書出のエンコーディングと読み
 * @return 標準エラーへ出す観測の行
 * @throws FormatLimitExceeded 中核のテキストが出力の大きさの上限を超える場合
 * @throws std::bad_alloc 観測のテキストの確保に失敗した場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
std::string Formatter::ObservedCore(const LaidOutCode &Code, const char32_t OpaqueBase, const OutputEncoding &Encoding) const {
	// コメントを除いた配置結果の観測のエンコーディングでの取得（不透明な文字は元のバイトへ戻す，整形仕様 5.1）
	std::string Text = OutputFinalizer::Finalize(Code, CommentPlacementPlan(Code), Encoding);
	if(OpaqueBase) Text = SourceEncoding::RestoreOpaqueBytes(Text, OpaqueBase);
	std::string Observed;
	// 行毎の出力（制御文字等を表示へ出さず，テキストを其の儘再入力出来る様にバイト毎の１６進で表す，整形仕様 11.3）
	for(size_t Start = 0; Start < Text.size();) {
		const size_t End = std::min(Text.find('\n', Start), Text.size());
		Observed.append("[layout] ");
		for(size_t Pos = Start; Pos < End; ++Pos) {
			const unsigned char Byte = static_cast<unsigned char>(Text[Pos]);
			Observed.push_back("0123456789ABCDEF"[Byte >> 4]);
			Observed.push_back("0123456789ABCDEF"[Byte & 0XF]);
		}
		Observed.push_back('\n');
		Start = End + 1;
	}
	// 観測の行の返戻
	return Observed;
}

#endif

/**
 * HTML に埋め込んだコードの整形関数（整形仕様 5.6，単独のコードと同じ工程へ通し，結果を親の原文へ書き戻さず所有するノードの中身とする）
 * 中身の読めないコードは其の儘残し，部分整形の通知の理由を控える
 * 埋込数 E，中身の総長 M，各中身の整形費用 T_i に対し O(E + M + Σ T_i)
 * @param Src 解析済の HTML（整形した中身を埋込の中身のノードで引ける様に控える）
 * @param Contents 入力側で列挙したドキュメント順の埋込の中身
 * @param ProtectedRanges 親の不透明な本文に含める入力範囲
 * @param ShouldLint 子の静的解析の事実を残すか
 * @param OpaqueBase 親が不透明なバイトを表した字の先頭（読まなければ０）
 * @param CanWiden 親の出力のエンコーディングが全角の区切子を表せるか
 * @param Embeds ドキュメント順の埋込毎の整形結果の格納先
 * @param Owned 子のコードとコメントの所有経路を投影へ渡す入力の所有者
 * @param State 確定済の子の結果と，終わりが変わる要素の格納先
 * @param Result 中身の整形が失敗した場合の理由の格納先
 * @return 子の見送又は失敗を親へ伝える場合は其の分類，成功時は原文保持又は子の部分整形を含めば `Partial`，他は `Changed`
 * @throws FormatLimitExceeded 子の最終テキストが出力の大きさの上限を超える場合
 * @throws std::bad_alloc 埋込のテキスト・通知又は所有記録の確保に失敗した場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
FormatClassification Formatter::FormatEmbeddedCode(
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
) const {
	// 対象範囲の走査
	bool HasPartial = false;
	for(const ParseAdapter::EmbeddedContent &Content : Contents) {
		EmbeddedCode &Embed = Embeds.emplace_back();
		const std::span<const std::pair<uint32_t, uint32_t>>::iterator Protected = std::upper_bound(
			ProtectedRanges.begin(),
			ProtectedRanges.end(),
			std::pair<uint32_t, uint32_t>(Src.GetStart(Content.Element), std::numeric_limits<uint32_t>::max())
		);
		// 保護された開始境界を持つ要素は子の所有領域を作らない（暗黙の閉じの末尾空白は保護本文の外の境界へ渡される）
		if(Protected != ProtectedRanges.begin() && Src.GetStart(Content.Element) < std::prev(Protected)->second) continue;
		// 未対応内容は，入力側で保持境界を確定した物を逐語保持して部分整形する（整形仕様 5.6，9.1）
		if(Content.Lang == Lang::Unknown) {
			if(!ts_node_is_null(Content.RawText)) {
				Embed.Note = "Embedded code was left as is: unsupported embedded content";
				HasPartial = true;
			}
			continue;
		}
		// 中身の無い要素の読飛し
		if(ts_node_is_null(Content.RawText)) continue;
		// 埋込の中身の単独のコードとしての整形（中身は JS / CSS / JSON で，PHP の後置データを持たない）
		const uint32_t Start = Src.OffsetInInput(Src.GetStart(Content.Element));
		const auto [Found, IsNew] = State.Children.try_emplace(Start);
		FormatResult &Sub = Found->second.Result;
		EmbeddedOutput &Inner = Found->second.Output;
		if(IsNew) {
			Sub.Text = Src.GetView(Content.RawText);
			// 親がマークアップとして読む中身の，実行される字への変換（字の列で表せない中身は，未対応の埋込内容として逐語保持する）
			std::optional<MarkupReferences> References = ParseAdapter::ReadMarkupText(Content, Sub.Text, Inner.HasSharedReferences);
			if(!References) {
				Embed.Note = "Embedded code was left as is: unsupported embedded content";
				HasPartial = true;
				State.Children.erase(Found);
				continue;
			}
			Inner.References = std::move(*References);
			Inner.ServerTags = Src.GetReading().ServerTags;
			Inner.CanWiden = CanWiden;
			Sub.Classification = FormatCode(GrammarProfile::Resolve(Content.Lang), Sub.Text, ShouldLint, Sub, &Inner, OpaqueBase);
		}
		// 読めない中身は其の儘残し，理由の控え
		if(Sub.Classification == FormatClassification::Skipped && CanPreserveEmbedded(Sub.Reason)) {
			Embed.Note = "Embedded code was left as is: ";
			Embed.Note += Sub.Reason.GetText();
			Embed.Diagnostic = Sub.Reason.GetRemedy();
			HasPartial = true;
			continue;
		}
		// 中身の整形の失敗は HTML 全体の失敗とする（整形仕様 9.1）
		if(
			Sub.Classification != FormatClassification::Changed && Sub.Classification != FormatClassification::Unchanged &&
			Sub.Classification != FormatClassification::Partial
		) {
			Result.Reason = Sub.Reason;
			// 中身の整形が失敗した結果の返戻
			return Sub.Classification;
		}
		// 要素の終わりの読みは，要素の名前を持つ中身だけが変え得る為，名前を持つ新しい中身をコメントも置いた最終テキストで確かめる（整形仕様 5.6）
		if(
			IsNew && Src.Is(Content.Element, Core::Role::EmbeddedScriptElement) && !std::ranges::search(
				Src.GetView(Content.RawText),
				Src.GetReading().RawTextEscapeElement,
				[](const unsigned char Actual, const unsigned char Expected) -> bool {
					// 英字の大小を揃えた字の一致の返戻
					return std::tolower(Actual) == Expected;
				}
			).empty()
		) {
			std::unordered_map<Core::NodeId, std::vector<Core::CommentDrop>> DropReasons;
			const CommentPlacementPlan Plan = Core::CommentPlacer::Place(*Inner.Code, *Inner.Comments, DropReasons);
			if(!ParseAdapter::HasPreservedEmbeddedEnd(Src, Content, OutputFinalizer::Finalize(*Inner.Code, Plan, OutputEncoding()))) {
				State.ChangedEnds.emplace(Start, Sub.InputIssue);
				continue;
			}
		}
		HasPartial = HasPartial || Sub.Classification == FormatClassification::Partial;
		#if defined(ShaveFormatObservationTestHooks)
		Embed.Observed = Sub.Observed;
		#endif
		Embed.Normalization = Sub.Normalization;
		// 子のコードだけの所有領域の控え（コメントは別の経路）
		Src.SetOwnedRegion(Content.RawText, ParseAdapter::OwnEmbeddedOutput(Inner.Code));
		// エラー領域を保った中身の部分整形の通知（領域の行は配置の段が原文の儘保つ）
		if(Sub.Classification == FormatClassification::Partial && Sub.InputIssue != ParseIssue::None) {
			Embed.Note = "Embedded code: " + std::string(SyntaxErrorWarning);
			Embed.Diagnostic = GetParseNotice(Sub.InputIssue);
		}
		// 親が配置する子のコードとコメントの所有経路の控え
		Owned.Add(Inner.Syntax, Inner.Code, Inner.Comments, Embeds.size() - 1);
	}
	// 子の原文保持又は部分整形を含む処理状態の返戻
	return HasPartial ? FormatClassification::Partial : FormatClassification::Changed;
}

/**
 * コードの整形関数
 * テキストの総長 N，各工程・子整形の総費用 T，警告数 W，最大警告長 L に対し O(N + T + (L + 1) W log²(W + 1))
 * @param Profile 入力で選んだ文法
 * @param Src 整形対象のソース（呼出側が入力上限を確かめたテキストで，整形結果が原文と異なる時だけ其の結果で上書きされる）
 * @param ShouldLint `false` で規約検査を飛ばす
 * @param Result 警告・見送理由・入力の構文破損の格納先
 * @param Embedded HTML に埋め込んだ子の出力の格納先（中核の出力の観測は埋込先の出力だけで行う，其の他は `nullptr`）
 * @param OpaqueBase 親が不透明なバイトを表した字の先頭（読まなければ０）
 * @param State 同じ入力の前の整形で確定した，埋込の子の結果と終わりが変わる要素
 * @return 整形結果の種別（末尾改行の過不足だけでも `Changed`，許容したエラー領域を保った成功は `Partial`，整形仕様 9.1）
 */
FormatClassification Formatter::FormatCode(
	const GrammarProfile &Profile,
	std::string &Src,
	const bool ShouldLint,
	FormatResult &Result,
	EmbeddedOutput *const Embedded,
	const char32_t OpaqueBase,
	EmbeddedState State
) const {
	// 原文を保つ見送結果の構築
	const auto Skip = [&Result](const FailureReason Reason) -> FormatClassification {
		// 対象の状態の更新
		Result.Reason = Reason;
		// 原文を書き換えずに見送る結果の返戻
		return FormatClassification::Skipped;
	};
	// メモリー・スレッド不足時は原文保持で失敗報告（原文を書き換えるのは整形結果の格納だけ）
	try {
		// 入力解析の作業領域は呼出毎に纏めて確保し，解析結果と共に纏めて解放する（整形仕様 10.2，解析結果より先に作り，後に破棄する）
		std::optional<ParserWorkspace> ParserMemory(std::in_place);
		// 入力の受理の判定と表現の正規化（整形仕様 4.4 の `Normalize`，原文は書き換えない）
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Src, !Embedded, OpaqueBase);
		Result.ReasonPoint = Normalized.ReasonPoint;
		// 受理しない入力の見送の返戻
		if(Normalized.Reason != FailureReason::None) return Skip(Normalized.Reason);
		const bool IsOpaqueDecoded = Normalized.Encoding && Normalized.Encoding->HasOpaqueBytes(); // 此の入力の不正なバイトを不透明な文字として読んだか
		// 出力のエンコーディングが全角の区切子を表せるか（子は親の出力の一部と為る，整形仕様 5.1.1）
		const bool CanWiden =
		Embedded ? Embedded->CanWiden : !Normalized.Encoding || CommentNormalizer::CanWidenSeparators(*Normalized.Encoding);
		// 解析用の入力の適応（整形仕様 4.4 の `Adapt`，通常の見送とパーサー故障を分ける）
		ParseInput Adapted = ParseAdapter::Adapt(Profile, Normalized, State.ChangedEnds);
		Result.ReasonPoint = Normalized.GetPoint(Adapted.IssueOffset);
		// 通常見送の返戻
		if(Adapted.Decision == ParseDecision::Skip) return Skip(Adapted.Failure);
		if(Adapted.Decision == ParseDecision::Fail) {
			Result.Reason = Adapted.Failure;
			// パーサー故障の返戻
			return FormatClassification::Failed;
		}
		// 後続工程の共通ソースと確定した言語
		const GrammarProfile &Effective = *Adapted.Profile;
		// 構文木の１回走査に依る受理しない構文エラーの検査（整形仕様 4.4）
		std::optional<ParsedTree> Parsed(SyntaxParser::Parse(Effective, Adapted));
		bool HasInputError = Parsed->HasOriginalInputError();
		Result.InputIssue = Parsed->GetParseIssue();
		const ParseDecision Decision = Parsed->GetParseDecision();
		if(Decision == ParseDecision::Skip) {
			Result.ReasonPoint = Normalized.GetPoint(Parsed->GetIssueOffset());
			// 解析で得た位置を伴う見送の返戻
			return Skip(Parsed->GetParseFailure());
		}
		if(Decision == ParseDecision::Fail) {
			Result.Reason = Parsed->GetParseFailure();
			// 受理失敗の返戻
			return FormatClassification::Failed;
		}
		// HTML に埋め込んだコードの単独のコードと同じ工程での整形（整形仕様 5.6）
		std::vector<EmbeddedCode> Embeds;
		Core::OwnedInputRoutes Owned;
		bool HasEmbeddedPartial = false;
		if(Parsed->GetReading().HasEmbeddedScripts) {
			const size_t KnownCount = State.ChangedEnds.size();
			const FormatClassification EmbeddedClass = FormatEmbeddedCode(
				*Parsed,
				Adapted.Embeds,
				Adapted.ProtectedRanges,
				ShouldLint,
				Normalized.OpaqueBase,
				CanWiden,
				Embeds,
				Owned,
				State,
				Result
			);
			// 子の見送又は失敗を親へ伝える処理状態の返戻
			if(EmbeddedClass == FormatClassification::Skipped || EmbeddedClass == FormatClassification::Failed) return EmbeddedClass;
			// 終わりが変わる要素を保護領域とし，他の子の確定した結果を使う整形の返戻
			if(State.ChangedEnds.size() > KnownCount) {
				return FormatCode(Profile, Src, ShouldLint, Result, Embedded, OpaqueBase, std::move(State));
			}
			State.Children.clear();
			HasEmbeddedPartial = EmbeddedClass == FormatClassification::Partial;
		}
		Adapted.Owned = std::move(Owned);
		Adapted.ShouldLint = ShouldLint;
		Adapted.HasSharedReferences = Embedded && Embedded->HasSharedReferences;
		// 親の文字参照の対応は，正規化した本文の位置で引く
		if(Embedded && !Embedded->References.IsEmpty()) {
			Embedded->References.Relocate(Normalized.GetOffsets());
			Adapted.References = &Embedded->References;
		}
		Adapted.ServerTags = Embedded ? Embedded->ServerTags : Effective.GetReading().ServerTags;
		// 宣言の無い頭部が選ぶ読み（整形仕様 5.1.2）
		Adapted.HasFreeEncodingDecl = InputNormalizer::IsEncodingKept(Profile, Normalized, "\n\n").value_or(false);
		// 中核の工程の適用
		CoreRun Run = RunCore(Effective, Normalized.OpaqueBase, CanWiden, Adapted, Parsed, ParserMemory);
		// 投影で確定した，構文のエラーに依らない保護領域の合流（整形仕様 5.4）
		if(!HasInputError && Run.Issues.FirstError) {
			HasInputError = true;
			Result.InputIssue = Run.Issues.Diagnostic;
		}
		// 子の所有経路は親が配置するコードとコメントだけを渡す
		if(Embedded) {
			Embedded->Syntax = Run.Normalized;
			Embedded->Code = Run.Code;
			Embedded->Comments = std::make_shared<const Core::CommentRepository>(std::move(Run.Comments));
			#if defined(ShaveFormatObservationTestHooks)
			Run.Observed.append(ObservedCore(*Run.Code, Normalized.OpaqueBase, OutputEncoding()));
			Result.Observed = std::move(Run.Observed);
			#endif
			Result.Normalization = Normalized.Changes;
			// 親が配置する子の処理状態の返戻
			return HasInputError || HasEmbeddedPartial ? FormatClassification::Partial : FormatClassification::Changed;
		}
		// 全てのコメントの配置枠への割当
		std::unordered_map<Core::NodeId, std::vector<Core::CommentDrop>> DropReasons;
		const CommentPlacementPlan Plan = Core::CommentPlacer::Place(
			*Run.Code,
			Run.Comments,
			DropReasons,
			[&Profile, &Normalized](const std::string_view Head) -> std::optional<bool> {
				// 出力の先頭の行が入力と同じエンコーディングを選ぶかの返戻
				return InputNormalizer::IsEncodingKept(Profile, Normalized, Head);
			}
		);
		// 出力の BOM とエンコーディング宣言が選ぶ読みと，其の位置・値で決まる見送の条件の判定（整形仕様 4.4，5.1.1）
		const OutputEncoding Encoding = InputNormalizer::ResolveOutputEncoding(Profile, Normalized, *Run.Code, Plan);
		// コード断片を出力のエンコーディングで直接書き出し，書いたバイトの読みを判定する終端処理
		std::string FinalText = OutputFinalizer::Finalize(*Run.Code, Plan, Encoding);
		// 置けずに除いた通常コメントの通知（整形仕様 8.6，11.3）
		NoticeDrops(*Run.Code, Run.Comments, DropReasons, Normalized, Result.Diagnostics);
		#if defined(ShaveFormatObservationTestHooks)
		Run.Observed.append(
			ObservedCore(*Run.Code, Normalized.OpaqueBase, InputNormalizer::ResolveLayoutEncoding(Profile, Normalized))
		);
		#endif
		// 静的解析と部分整形・埋込の通知が読む，配置の確定時に作った最終テキストの行頭の位置表
		const Core::OutputLineTable &Lines = Plan.GetLineTable();
		// 構文の正規化結果・コード配置・コメントの配置計画からの静的解析（整形仕様 9.2）
		if(ShouldLint) Result.Warnings = LintAnalyzer::Analyze(*Run.Normalized, *Run.Code, Run.Comments, Plan);
		// 最初の破損の位置での部分整形の通知
		const Core::SyntaxModel &Syntax = *Run.Normalized;
		if(HasInputError) {
			const Core::OutputPoint Point = Run.Issues.FirstError ?
			Lines.GetPointOfNode(Syntax, *Run.Code, Run.Issues.FirstError->Owner, Run.Issues.FirstError->Offset) :
			Core::OutputPoint();
			Result.Warnings.push_back({Point.Row, Point.Column, std::string(SyntaxErrorWarning)});
			if(std::string Notice = GetParseNotice(Run.Issues.Diagnostic); !Notice.empty()) {
				Result.Diagnostics.push_back({Point, std::move(Notice)});
			}
		}
		// 埋込コードの通知を構文が記録した所有要素の位置へ置く（整形仕様 5.6，9.2）
		const std::vector<Core::NodeId> Elements = Syntax.GetEmbedOwners(Embeds.size());
		for(size_t Ordinal = 0; Ordinal < Embeds.size(); ++Ordinal) {
			if(const EmbeddedCode &Embed = Embeds[Ordinal]; !Embed.Note.empty()) {
				const Core::NodeId Element = Elements[Ordinal];
				const Core::OutputPoint Point = Lines.GetPointOfNode(Syntax, *Run.Code, Element, 0);
				Result.Warnings.push_back({Point.Row, Point.Column, Embed.Note});
				if(!Embed.Diagnostic.empty()) Result.Diagnostics.push_back({Point, Embed.Diagnostic});
			}
		}
		#if defined(ShaveFormatObservationTestHooks)
		for(size_t Idx = 0; Idx < Embeds.size(); ++Idx) if(!Embeds[Idx].Observed.empty()) {
			Run.Observed.append("[embedded] " + std::to_string(Idx) + " begin\n");
			Run.Observed.append(Embeds[Idx].Observed);
			Run.Observed.append("[embedded] " + std::to_string(Idx) + " end\n");
		}
		#endif
		// 終端契約を満たす最終テキストと，元の表現の原文又は正規化した入力の比較（解析用のマーカーは投影で本来のトークンへデコード済）
		const bool IsSame = Normalized.Encoding ? FinalText == Src : !Normalized.IsFormChanged && FinalText == Normalized.Text;
		const FormatClassification Outcome = IsSame ? FormatClassification::Unchanged : FormatClassification::Changed;
		if(IsOpaqueDecoded) {
			const char32_t Base = Normalized.Encoding->GetOpaqueBase();
			// 不透明なバイトを表す字を元の１バイトで数えた行内の位置（其の他の字は其の UTF-8 のバイト数で数える）
			const std::span<const uint32_t> LineStarts = Lines.GetLineStarts();
			const auto ByteColumn = [&Lines, &Run, &Plan, &LineStarts, Base](const uint32_t Row, const uint32_t Column) -> uint32_t {
				uint32_t Bytes = 0;
				const uint32_t End = LineStarts[Row] + Column;
				for(uint32_t Pos = LineStarts[Row]; Pos < End;) {
					std::string Char(1, Lines.GetCharAt(*Run.Code, Plan, Pos));
					const unsigned char Lead = static_cast<unsigned char>(Char.front());
					const uint32_t Size = Lead < 0XC0 ? 1 : Lead < 0XE0 ? 2 : Lead < 0XF0 ? 3 : 4; // 先頭のバイトが示す字のバイト数
					for(uint32_t Idx = 1; Idx < Size && Pos + Idx < End; ++Idx) Char += Lines.GetCharAt(*Run.Code, Plan, Pos + Idx);
					size_t At = 0;
					char32_t Point = 0;
					const bool IsOpaque = TextEdit::IsUtf8Decoded(Char, At, Point) && Point >= Base && Point - Base < 0X80;
					Bytes += IsOpaque ? 1 : static_cast<uint32_t>(Char.size());
					Pos += static_cast<uint32_t>(Char.size());
				}
				// 出力のバイト数の返戻
				return Bytes;
			}; // 内部の文字の位置から実際のバイト位置への対応
			for(LintWarning &Warning : Result.Warnings) {
				Warning.Column = ByteColumn(Warning.Row, Warning.Column);
				Warning.Msg = SourceEncoding::RestoreOpaqueBytes(Warning.Msg, Base);
				for(LintSortVal &Value : Warning.Vals) if(std::string *const Text = std::get_if<std::string>(&Value)) {
					*Text = SourceEncoding::RestoreOpaqueBytes(*Text, Base);
				}
			}
			for(FormatDiagnostic &Diagnostic : Result.Diagnostics) {
				if(Diagnostic.Point) Diagnostic.Point->Column = ByteColumn(Diagnostic.Point->Row, Diagnostic.Point->Column);
				Diagnostic.Text = SourceEncoding::RestoreOpaqueBytes(Diagnostic.Text, Base);
			}
		}
		// 静的解析の警告と部分整形の通知を最終テキストの位置と警告一覧の行順に並べる（整形仕様 9.2，11.3）
		SortWarnings(Result.Warnings);
		Result.Normalization = Normalized.Changes;
		for(const EmbeddedCode &Embed : Embeds) {
			InputNormalization &Changes = Result.Normalization;
			Changes.HasFoldedCrLf = Changes.HasFoldedCrLf || Embed.Normalization.HasFoldedCrLf;
			Changes.HasNormalizedCrOnly = Changes.HasNormalizedCrOnly || Embed.Normalization.HasNormalizedCrOnly;
			Changes.HasNormalizedUnicodeSeparator =
			Changes.HasNormalizedUnicodeSeparator || Embed.Normalization.HasNormalizedUnicodeSeparator;
			Changes.HasMixedNewlines = Changes.HasMixedNewlines || Embed.Normalization.HasMixedNewlines;
		}
		const FormatClassification Classification = HasInputError || HasEmbeddedPartial ? FormatClassification::Partial : Outcome;
		#if defined(ShaveFormatObservationTestHooks)
		if(!Run.Observed.empty()) {
			Run.Observed.append("[classification] " + std::to_string(static_cast<unsigned>(Classification)) + "\n");
		}
		Result.Observed = std::move(Run.Observed);
		#endif
		// 送出し得る通知の構築を終えた整形結果の変更有無の判定と反映
		if(Outcome == FormatClassification::Changed) Src = std::move(FinalText);
		// 完全整形又は部分整形の結果の返戻
		return Classification;
	} catch(const FormatLimitExceeded &E) {
		// 制限超過時の原文復元と結果分類
		Result.Warnings.clear();
		Result.Diagnostics.clear();
		Result.Reason = {E.Kind, E.Reason};
		// リソース上限は見送，到達不能防壁と保持契約の不成立は失敗として原文を返す分類の返戻
		return Result.Reason.IsResourceLimit() ? FormatClassification::Skipped : FormatClassification::Failed;
	} catch(const std::exception &E) {
		Result.Warnings.clear();
		Result.Diagnostics.clear();
		// 途中の段が控えた理由をリソース枯渇又は内部のエラーの通知へ持ち込まない
		Result.Reason = FailureReason::FromException(E);
	}
	// 例外に依って整形を完了出来なかった事の返戻
	return FormatClassification::Failed;
}

/**
 * コンストラクター（`LineBreaker` の受取）
 * 行幅は此の器だけが知り，整形の途中で変わらない
 * O(1)
 * @param LineBreaking 行幅を持つ `LineBreaker`
 */
Formatter::Formatter(const Core::LineBreaker &LineBreaking) : Breaker(LineBreaking) {}

/**
 * 原文・言語・静的解析設定を受け取るフォーマッターの入口
 * 整形の総費用 Q に対し O(Q)
 * @param RawSrc 原文
 * @param Lang 元の入口の言語条件
 * @param ShouldLint 静的解析を行うか
 * @return 整形の本文・分類・通知
 * @throws std::bad_alloc 原文の返戻領域を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
FormatResult Formatter::Format(const std::string &RawSrc, const ::Lang Lang, const bool ShouldLint) const {
	// 結果の格納先
	FormatResult Result;
	std::string &Src = Result.Text;
	Src = RawSrc;
	try {
		Result.Classification = FormatCode(GrammarProfile::Resolve(Lang), Src, ShouldLint, Result, nullptr);
	} catch(const std::exception &E) {
		// 予期しない例外の失敗分類
		Result.Classification = FormatClassification::Failed;
		Result.Reason = FailureReason::FromException(E);
	}
	// 整形結果の返戻
	return Result;
}
