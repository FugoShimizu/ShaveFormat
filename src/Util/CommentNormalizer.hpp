#pragma once

#include "../Core/CommentRepository.hpp"
#include "../Core/SyntaxRole.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

struct LexemeReading; // トークン化前の値と元の境界の読取情報

// コメント本文の正規化の前方宣言
class CommentNormalizer;

// 本文構造の判定に読むコメントの記録の読取専用のビュー（記法とドキュメント形式の定義が示すコード例の書式・本文・記録の順序と所属だけを公開する，整形仕様 4.3）
class ReadOnlyCommentView {
private:

	friend class CommentNormalizer;

	// 本文構造の判定対象の記録と選択範囲
	std::span<const CommentRecord> Records; // 判定する記録の並び
	std::span<const size_t> Selection; // 選んだ記録の位置（空なら全記録）
	std::span<const uint8_t> Docs; // 記録毎のドキュメントとして読むか（全記録の位置で引く，空なら入力の記法のドキュメント形式の有無）
	std::optional<size_t> GetStructureIndex(const size_t Idx) const; // 未変更の本文が参照する構造の記録位置の取得関数
	bool IsDoc(const size_t Idx) const; // ドキュメントとして読む記録かの判定関数

public:

	const Core::CodeExampleForms &GetCodeExamples(const size_t Idx) const; // 記法の定義のコード例の書式の取得関数
	// 記録の読取操作
	size_t GetSize() const; // 記録の数の取得関数
	std::string_view GetText(const size_t Idx) const; // 本文の取得関数
	size_t GetOrder(const size_t Idx) const; // 原文での順の取得関数
	Core::CommentGroupId GetGroup(const size_t Idx) const; // 所属するグループの取得関数

	// 読取対象の全記録又は選択範囲の初期化
	ReadOnlyCommentView(
		const std::span<const CommentRecord> Src,
		const std::vector<size_t> &Indices,
		const std::span<const uint8_t> IsDocs
	); // グループの記録だけを読むコンストラクター

	ReadOnlyCommentView(const std::span<const CommentRecord> Src, const std::span<const uint8_t> IsDocs); // 記録のグループを所属とするコンストラクター
};

// コメントの本文構造の判定結果（変更不能，`CommentNormalizer::Inspect` だけが構築する，整形仕様 4.3）
class CommentStructure {
private:

	friend class CommentNormalizer;

	struct GroupFacts; // グループ全体の本文構造の前方宣言

	// 世代間で共有する本文構造と共有の表の型
	using SharedFacts = std::shared_ptr<const GroupFacts>; // グループ全体の変更不能な本文構造への共有参照
	using GroupCache = std::map<std::pair<const Core::CodeExampleForms *, bool>, std::unordered_map<std::string, SharedFacts>>; // 記法と所属毎の，本文からの共有結果

	// グループ全体のコード例と展開本文
	struct GroupFacts {
		const Core::CodeExampleForms *Forms = nullptr; // 判定に用いたコード例の書式
		bool IsDoc = false; // ドキュメントとして読んだか（囲みのコード例はドキュメント形式の定義が持つ時だけ読む，整形仕様 8.3）
		std::vector<unsigned char> Code; // 連結本文の保護標識
		bool IsUnclosed = false; // ドキュメントの読取を止める未閉鎖の範囲が在るか
		std::shared_ptr<const LexemeReading> Reading; // 展開後の読取値と元の綴りの境界
		std::vector<unsigned char> ReadingCode; // 展開後の本文のコード例の保護標識
		std::shared_ptr<const LexemeReading> ProseReading; // 表記の判定だけに用いる文字参照の展開値
		std::vector<unsigned char> ProseCode; // 文字参照を展開した本文の保持範囲
		std::vector<std::pair<size_t, size_t>> FenceSplits; // 文区切で行頭に出る囲みのコード例の開きの，文の始まりと開きの位置（連結本文上の昇順）
	};

	// 記録毎の共有結果と連結本文上の範囲
	struct RecordFacts {
		SharedFacts Data; // グループ全体の変更不能な本文構造
		size_t CodeOffset = 0; // 本文の保護マスクの始まり
		size_t CodeSize = 0; // 本文の保護マスクの長さ
		size_t ReadBegin = 0;
		size_t ReadEnd = 0; // 展開本文の始まりと終わり
		size_t ProseBegin = 0;
		size_t ProseEnd = 0; // 文字参照を展開した本文の始まりと終わり
	};

	// 世代間の共有結果と記録の所属
	std::shared_ptr<GroupCache> Cache; // 記法と所属と本文が一致する世代間の共有結果
	std::vector<std::vector<size_t>> Groups; // グループ毎の記録の位置（原文の順）
	std::vector<RecordFacts> Records; // 記録毎の共有構造への参照（本文とマスクをコピーしない）
	std::vector<size_t> RecordGroups; // 記録位置からグループへの対応

	CommentStructure() = default; // コンストラクター（`Inspect` だけが使う）

public:

	// 展開後の本文と元の綴りの対応
	struct ReadBody {
		std::string_view Text; // 展開後の本文
		std::span<const size_t> OriginalOffsets; // 展開後の境界に対応する元の本文の位置
		std::span<const unsigned char> Code; // 展開後の本文の保護標識
		size_t SourceOffset; // グループ内の元の本文の開始位置
	};

	// 記録の本文構造の読取操作
	std::optional<ReadBody> GetReadBody(const size_t Idx, const bool IsProse = false) const; // 展開後の本文と元の位置の取得関数（展開が無ければ無い）
	std::span<const std::vector<size_t>> GetGroups() const; // グループ毎の記録の位置の取得関数
	bool HasUnclosedCode(const size_t Idx) const; // 記録のグループがドキュメントの読取を止める未閉鎖の範囲を持つかの判定関数
	std::span<const unsigned char> GetCodeMask(const size_t Idx) const; // 記録の本文のコード例の保護標識の取得関数
	std::vector<std::pair<size_t, size_t>> GetFenceSplits(const size_t Idx) const; // 記録の本文の文区切で行頭に出る囲みのコード例の開きの取得関数
	bool IsDoc(const size_t Idx) const; // 記録のグループをドキュメントとして読んだかの判定関数

	// 共有結果の生成と代入の禁止
	CommentStructure &operator=(const CommentStructure &) = delete;
	CommentStructure &operator=(CommentStructure &&) = delete;
	CommentStructure(const CommentStructure &) = default;
	CommentStructure(CommentStructure &&) = default;
};

// コメントの本文構造の判定と本文の正規化を集約するクラス（配置と出力記法の選択は `CommentPlacer` が持つ，整形仕様 4.3，8.3）
class CommentNormalizer {
private:

	// 検査と所属確定の為の内部アクセス
	friend struct CommentNormalizerAccess;
	friend class Core::CommentRepository;

	enum class TagReach : uint8_t { None, Line, Lines }; // タグを読む範囲（通常コメントは読まない，別の記録に為る行を越えない，行を越える）
	enum class RunKind : uint8_t { None, Half, Wide, Kept }; // 連なりの最初の字へ記す文字種の決定（区切子の文字種の決定関数が読まなかった位置は `None`，区切子でない連なりは `Kept`）

	// 開いた説明文の括弧・引用（ドキュメントのインラインタグも括弧として数える）
	struct SentenceOpen {
		size_t Pos; // 開記号の位置
		size_t Kind; // 括弧の対の添字（`"` と `'` は対の数と其の次）
		size_t Line; // 開記号の在る入力の論理行の通番
		bool IsNaming; // 開記号の後ろが区切子の字と空白だけか
	};

	// 括弧・クォートの対応の走査状態（整形仕様 8.3 の対応の単位の本文を記録毎に読み，開いた記号を記録を跨いで引き継ぐ）
	struct SentencePairing {
		std::vector<SentenceOpen> Opens; // 開いて居る開記号（単位の本文での位置）
		std::vector<size_t> OpenCounts; // 種類毎の開いて居る記号の数
		std::vector<unsigned char> Pairs; // 単位の本文の位置毎の役割（対応した開記号は１，閉記号は２，記号の名指しの字は３，其の他は０）
		size_t Line = 0; // 読んだ入力の論理行の通番
	};

	// 対応の単位で確定した括弧・クォートの役割の内，１つの本文に当たる範囲
	struct SentencePairs {
		std::span<const unsigned char> Roles; // 本文の位置毎の役割（空なら本文だけで対応を決める）
		size_t Depth = 0; // 本文の始まりで開いて居る対応した開記号の数
	};

	// 文末記号毎の判定と，記号の後ろの文区切
	struct SentenceBoundary {
		size_t Pos; // 記号の始まり
		size_t MarkEnd; // 記号の終わり
		size_t RunEnd; // 境界の前へ残す字の終わり（記号の終わり，区切子の連なりの記号は連なりの中の次の記号の前又は連なりの終わり）
		size_t LineBegin; // 所属する物理行の始まり
		size_t LineEnd; // 所属する物理行の終わり
		size_t Next; // 記号の後の空白を除いた本文の始まり
		bool IsEnclosed; // 説明文の括弧・クォートの中か
		bool HasBody; // 文末記号の前に本文が在るか
		bool IsPeriod = false; // 除く句点か
		bool IsSentenceEnd = false; // 文末記号・句点か
		bool IsSpace = false; // 除いた位置へ半角スペースを置くか
		bool HasNextPeriod = false; // 空白だけを挟んで，纏めて１つとする次の除く句点が続くか
		bool IsSplit = false; // 記号の後で論理行を分けるか
		bool IsAttached = false; // 非句点の点と直後の密着を保つか（収集中は列挙番号の点）
		bool IsNumber = false; // 番号・数値に含まれる点か（前後に空白を補わない）
	};

	// 同じ本文世代の文字列の検査結果
	struct BodyFacts {
		bool IsValidUtf8 = true; // 本文のデコードが成功したか
		bool HasSeparators = false; // 区切子の候補が在るか
	}; // 同じ本文世代を読む段の共通の事実

	// 開いて居る囲みのコード例の区切
	struct FenceState {
		size_t Len = 0; // 区切の字の数（閉じて居れば０）
		unsigned char Mark = 0; // 区切の字
	};

	// 連続した区切子（間に字を挟まない読点・区切子の並び）を１つの区切子として読んだ結果
	struct SeparatorRun {
		size_t End = 0; // 連なりの終わり
		char32_t Follow = 0; // 連なりの後ろの字（行末なら 0）
		bool HasWide = false; // 連なりが全角の字を含むか
		bool IsBeforeWord = false; // 連なりの後ろに半角の語の字（英数字・`_`）が隙間無く続くか
	};

	struct SeparatorDecision {
		size_t Begin;
		size_t End; // 連なりの開始と終わり
		RunKind Kind; // 区切子かと文字種
	}; // 文字種と文境界が共有する連なりの判定

	// 区切子の原文位置と確定する文字種
	struct SeparatorChange {
		size_t Pos; // 原文の開始位置
		size_t Width; // 原文のバイト数
		bool IsWide; // 全角へ揃えるか
		char Mark = ','; // 区切子の半角の字
		bool IsKept = false; // 区切子としない連なりの字か（字を変えず，空白の整理で区切子として扱わない）
		char32_t Follow = 0; // 連なりの決定で読んだ直後の字（文字参照は表す字，整形仕様 8.3.2）
		std::string_view GetSelectedMark() const; // 選んだ文字種の字の取得関数
	};

	// 説明文の括弧・引用の対（開き，閉じ，半角の `"` は開閉が同じ字の為に別に数え，半角の `<`，`>` は比較・シフト等の演算子と区別出来ない為に含めない）
	static constexpr std::pair<std::string_view, std::string_view> SentenceBrackets[] = {
		{ "(", ")" },
		{ "[", "]" },
		{ "{", "}" },
		{ "‘", "’" },
		{ "“", "”" },
		{ "〈", "〉" },
		{ "《", "》" },
		{ "「", "」" },
		{ "『", "』" },
		{ "【", "】" },
		{ "〔", "〕" },
		{ "〖", "〗" },
		{ "〘", "〙" },
		{ "〚", "〛" },
		{ "（", "）" },
		{ "＜", "＞" },
		{ "［", "］" },
		{ "｛", "｝" }
	};

	// 説明文の括弧・引用の対の先頭バイトの候補（通常の字に１８組を照合しない）
	static constexpr std::array<bool, 256> BracketHeads = [] -> std::array<bool, 256> {
		// 開閉候補の先頭バイトの登録
		std::array<bool, 256> Heads {};
		for(const std::pair<std::string_view, std::string_view> &Pair : SentenceBrackets) {
			Heads[static_cast<unsigned char>(Pair.first.front())] = true;
			Heads[static_cast<unsigned char>(Pair.second.front())] = true;
		}
		// 開閉の候補の返戻
		return Heads;
	}();

	static bool IsReadingReferences(const Core::NotationRules &Rules); // ドキュメントの説明文の文字参照を表す字で読む記法かの判定関数

	static std::optional<std::pair<size_t, std::string>> ReadCharacterReference(
		const Core::NotationRules &Rules,
		const std::string_view Text,
		const size_t Pos
	); // 形式が読む文字参照の終わりと表す字の取得関数

	static std::optional<LexemeReading> ReadCharacterReferences(
		const Core::NotationRules &Rules,
		const std::string_view Text,
		const std::span<const unsigned char> Protected,
		std::vector<unsigned char> &ReadProtected
	); // 保持範囲の外の文字参照を展開する読取値の取得関数

	static size_t GetSpaceWidthBefore(const std::string_view Text, const size_t End); // 直前の行端空白幅の取得関数
	static size_t GetSentenceMarkWidth(const std::string_view Text, const size_t Pos); // 文末の記号の字の幅の取得関数
	static bool IsSentenceBreakAt(const std::string_view Text, const size_t End, const std::span<const unsigned char> Endings); // 文末の記号の後ろが文の区切に為るかの判定関数
	static char GetSeparatorMark(const char32_t Point); // 読点を除く区切子の半角の字の取得関数
	static bool IsMarkSpaceRemovable(const char32_t Last, const char32_t Next, const bool IsLastPlain, const bool IsNextPlain); // 記号に接して除く空白かの判定関数
	static bool IsAfterDocTag(const std::string_view Prefix, const std::string_view TagMarks); // ドキュメント化タグの直後かの判定関数

	static bool IsBodySpaceRemovable(
		const char32_t Last,
		const char32_t Next,
		const std::string_view Prefix,
		const std::string_view TagMarks,
		const bool IsLastPlain,
		const bool IsNextPlain
	); // 本文の空白整理で除く空白かの判定関数

	// 本文の文字種と読点の内部操作
	static bool IsPhoneticLetter(const char32_t Point); // 表音文字の判定関数
	static bool IsBlankPoint(const char32_t Point); // 空白・改行の判定関数
	static size_t GetCharacterStart(const std::string_view Text, const size_t End); // 位置で終わるコードポイントの始まりの取得関数
	static size_t GetCharacterEnd(const std::string_view Text, const size_t Pos); // 位置から始まるコードポイントの終わりの取得関数

	static size_t GetTagNameEnd(
		const std::string_view Text,
		const std::span<const unsigned char> Protected,
		const size_t Pos,
		const size_t LineEnd,
		const TagReach Reach,
		size_t *const Close = nullptr
	); // タグの名前の終わりの取得関数

	static bool IsAlphanumeric(const char32_t Point); // 英数字の判定関数
	static bool IsFormatControl(const char32_t Point); // 字形を持たない書式制御の判定関数
	static bool IsHalfWidthQuantityMark(const char32_t Point); // 半角語として扱う単位・通貨記号の判定関数
	static bool IsKeptSentenceMark(const std::string_view Mark); // 本文へ残す文末の記号の判定関数
	static bool IsFullWidth(const char32_t Point); // 全角文字の判定関数
	static bool IsFullWidthBracket(const char32_t Point, const bool IsClosing); // 全角の括弧類の判定関数
	static bool IsFullWidthMark(const char32_t Point); // 全角の区切記号・括弧類・連結記号の判定関数
	static bool IsFullWidthWord(const char32_t Point); // 半角語との境界を持つ全角文字の判定関数
	static bool IsWordEdgeChar(const char32_t Point); // 半角語の端に該当する文字の判定関数
	static bool IsAlnumAt(const std::string_view Text, const size_t Pos, const bool IsBefore); // 指定境界の前後の英数字の判定関数
	// 文境界と本文構造の内部操作
	static size_t GetEscapeWidth(const std::string_view Text, const size_t Pos); // エスケープした並びのバイト数の取得関数
	static size_t GetQuoteEscapeWidth(const std::string_view Text, const size_t Pos); // クォートの前の `\` の読飛の幅の取得関数

	static bool ShouldStayApart(
		const Core::CodeExampleForms &Forms,
		const std::span<const std::string_view> Escapes,
		const std::string_view Head,
		const std::string_view Tail,
		const bool CanSkipSpaces,
		const bool IsReference = false
	); // 離す２字かの判定関数

	static void SplitSentences(
		const Core::NotationRules &Rules,
		std::string &Text,
		const std::span<const SentenceBoundary> Boundaries,
		const std::span<const size_t> StackHeads,
		const std::span<const unsigned char> Roles,
		const std::string_view StackMarker,
		const std::string_view SymbolHead,
		const bool IsDoc,
		std::vector<unsigned char> &Protected,
		std::vector<unsigned char> &Plain,
		std::vector<size_t> *const OutputStackHeads = nullptr,
		const std::span<const SeparatorChange> Changes = std::span<const SeparatorChange>(),
		std::vector<SeparatorChange> *const OutputChanges = nullptr
	); // 文境界での論理行の分割関数

	static bool IsHalfWidthBracket(const char Char); // 半角の括弧の字かの判定関数
	static bool ReadFenceLine(FenceState &Fence, const std::string_view Line, const bool CanOpen); // 囲みのコード例の区切と中の行の読取関数

	static std::vector<unsigned char> GetPlainMarks(
		const std::string_view Text,
		const std::span<const unsigned char> Roles,
		const std::span<const unsigned char> Protected
	); // 括弧類としない対応の無い半角の括弧の標識の取得関数

	static std::vector<size_t> GetDocBodyStarts(
		const Core::NotationRules &Rules,
		const CommentStructure &Structure,
		const std::optional<Core::DocumentFormId> Form,
		const std::string_view Text
	); // ドキュメントの括弧・クォートの対応を決める本文の始まりの取得関数

	static bool IsComma(const char32_t Point); // 読点候補の判定関数
	static bool IsPointChar(const char32_t Point); // 句点の字かの判定関数
	static bool IsLeadingSeparator(const char32_t Point); // 行頭の区切子の除去で除く字かの判定関数

	static bool IsMarkAfterPoints(
		const std::string_view Text,
		const std::span<const unsigned char> Protected,
		const size_t End,
		std::vector<unsigned char> &Known
	); // 点列の後ろが疑問符・感嘆符だけで最初の句点又は連なりの終わりに至るかの判定関数

	static std::pair<size_t, char32_t> ReadSeparatorFollow(
		const std::string_view Text,
		const std::span<const unsigned char> Protected,
		const std::span<const unsigned char> Periods,
		const std::span<const unsigned char> Roles,
		const size_t Start
	); // 区切子の後ろの字の読取関数

	static SeparatorRun ReadSeparatorRun(
		const std::string_view Text,
		const std::span<const unsigned char> Protected,
		const std::span<const unsigned char> Periods,
		const std::span<const unsigned char> Roles,
		const size_t Start
	); // 連続した区切子の読取関数

	static bool IsSpacedAfterHalfSeparator(const char32_t Next); // 半角の区切子の後ろへ空白を補う字かの判定関数
	static BodyFacts GetBodyFacts(const std::string_view Text); // UTF-8 と区切子の候補の共通走査関数

	static std::vector<SeparatorChange> FindSeparatorChanges(
		const Core::NotationRules &Rules,
		const Core::NotationRules *const DocRules,
		const std::string_view Text,
		const std::string_view StackMarker,
		const std::span<const unsigned char> Protected,
		const std::span<const unsigned char> Periods,
		const std::span<const unsigned char> Roles,
		std::vector<SeparatorDecision> *const Runs,
		const std::span<const unsigned char> References = std::span<const unsigned char>()
	); // 区切子の文字種の決定関数

	static void PairEnclosures(
		SentencePairing &Pairing,
		const std::string_view Text,
		const std::string_view StackMarker,
		const std::span<const unsigned char> Protected,
		const std::span<const size_t> BodyStarts = std::span<const size_t>(),
		const TagReach Tags = TagReach::Lines
	); // 括弧・クォートの対応の走査関数

	static std::vector<SentenceBoundary> FindSentenceBoundaries(
		const Core::NotationRules *const DocRules,
		const std::string_view Text,
		const std::string_view StackMarker,
		const std::span<const unsigned char> Protected,
		const bool IsBodyHead,
		const SentencePairs &Pairs,
		const TagReach Tags = TagReach::Lines,
		const std::span<const size_t> SplitLines = std::span<const size_t>(),
		std::vector<size_t> *const StackHeads = nullptr,
		const Core::NotationRules *const SeparatorRules = nullptr,
		const std::span<const std::pair<size_t, std::string_view>> StackMarkers =
		std::span<const std::pair<size_t, std::string_view>>(),
		std::vector<SeparatorChange> *const Changes = nullptr,
		const std::span<const unsigned char> References = std::span<const unsigned char>(),
		const std::span<const std::string_view> Escapes = std::span<const std::string_view>()
	); // 文境界の収集関数

	static void NormalizeSeparators(
		const Core::CodeExampleForms &Forms,
		const std::span<const std::string_view> Escapes,
		std::string &Text,
		const std::string_view StackMarker,
		std::vector<unsigned char> &Protected,
		std::vector<unsigned char> &Plain,
		const std::span<const SeparatorChange> Changes
	); // 区切子の文字種と後ろの空白の正規化関数

	static void NormalizeSpaces(
		const Core::NotationRules &Rules,
		const std::span<const std::string_view> Escapes,
		std::string &Text,
		const bool CanBeEncodingHeader,
		const std::span<const unsigned char> Plain,
		std::vector<unsigned char> &Protected
	); // コメント本文の空白の正規化関数

	static void FinishBody(
		std::string &Text,
		const std::span<const unsigned char> Protected,
		const std::string_view StackMarker,
		const bool IsLineEnd
	); // 論理行の端と積む記号の前置区切の正規化関数

	static void NormalizeBody(
		const Core::NotationRules &Rules,
		const std::span<const std::string_view> Escapes,
		std::string &Text,
		const std::span<const SentenceBoundary> Boundaries,
		const std::span<const size_t> StackHeads,
		const std::span<const SeparatorChange> Changes,
		const std::span<const unsigned char> Roles,
		const std::string_view StackMarker,
		const std::string_view SymbolHead,
		const bool IsLineEnd,
		const bool CanBeEncodingHeader,
		const TagReach Tags,
		const BodyFacts &Facts,
		std::vector<unsigned char> Protected,
		std::vector<unsigned char> Plain
	); // コメント本文の正規化関数

	static std::vector<unsigned char> GetCodeMask(
		const Core::NotationRules &Rules,
		const std::string_view Text,
		const bool IsDoc,
		bool &IsUnclosed,
		std::vector<std::pair<size_t, size_t>> *const FenceSplits
	); // コメント内コードの保護範囲取得関数

	static std::vector<std::vector<size_t>> GetGroupsOf(const ReadOnlyCommentView &View); // 所属順の記録

	static std::vector<std::vector<size_t>> GetPairingUnits(
		const LaidOutCode &Code,
		const std::span<const CommentRecord> Records,
		const std::span<const std::vector<size_t>> Groups,
		const std::span<const Core::NodeId> PlacementTargets
	); // 括弧・クォートの対応の単位毎のグループの取得関数

public:

	static CommentStructure Inspect(const ReadOnlyCommentView &View, const CommentStructure *Previous = nullptr); // 本文構造の判定関数
	// 本文構造の共有と通常コメントの正規化の公開操作
	static std::string GetStackMarkerOf(const CommentRecord &Record); // 行末へ積んだ次の文の始まりのテキストの取得関数
	static bool IsCommentGap(const std::string_view Gap); // コメントの間のテキストが空白だけかの判定関数
	static bool IsSeparatorsOnly(const std::string_view Line); // 正規化で除く区切子だけの論理行かの判定関数
	static size_t GetTrailingPeriodStart(const std::string_view Text); // 本文の末尾の句点の始まりの取得関数

	static size_t GetLeadingBodyStart(
		const Core::NotationRules &Rules,
		const std::string_view Text,
		const std::span<const unsigned char> Protected,
		const bool IsDoc
	); // 論理行の本文頭の取得関数

	static std::pair<size_t, size_t> GetLeadingSeparators(
		const Core::NotationRules &Rules,
		const std::string_view Text,
		const std::span<const unsigned char> Protected,
		const std::span<const unsigned char> Roles,
		const bool IsDoc,
		const std::span<const unsigned char> References = std::span<const unsigned char>()
	); // 論理行の本文頭から除く区切子と空白の範囲の取得関数

	static void SettleLineHeads(Core::CommentRepository &Comments); // 入力の論理行の頭の区切子の除去と行頭に出るコード例の開きの確定関数

	static std::vector<std::vector<size_t>> GetStackedLineStarts(
		const std::span<const CommentRecord> Records,
		const std::span<const uint8_t> IsDocs,
		const CommentStructure *const Previous
	); // 括弧・クォートと保持範囲の外の積んだ記号の位置の取得関数

	static std::vector<size_t> GetSentenceStarts(
		const std::string_view Text,
		const std::span<const unsigned char> Protected,
		const Core::NotationRules *const DocRules = nullptr,
		const std::span<const size_t> BodyStarts = std::span<const size_t>()
	); // 本文を変更せずに独立した後続文の開始位置を得る関数

	static void Normalize(const LaidOutCode &Code, Core::CommentRepository &Comments); // 通常コメント本文の表記の正規化関数

	CommentNormalizer() = delete;
};
