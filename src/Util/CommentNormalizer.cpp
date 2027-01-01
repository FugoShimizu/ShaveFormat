#include "CommentNormalizer.hpp"
#include "CharClass.hpp"
#include "CommentReferences.hpp"
#include "LayoutTypes.hpp"
#include "MarkupReferences.hpp"
#include "ParseAdapter.hpp"
#include "ParserAllocator.hpp"
#include "SourceEncoding.hpp"
#include "StableOrder.hpp"
#include "TextEdit.hpp"
#include "../Core/CommentFormat.hpp"
#include "../Core/CommentPlacer.hpp"
#include "../Core/CommentRepository.hpp"
#include "../Core/DocCommentReader.hpp"
#include "../Core/SyntaxRole.hpp"
#include "../Profile/UnicodeBracket.hpp"
#include "../Profile/UnicodeCurrency.hpp"
#include "../Profile/UnicodePhonetic.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
	constexpr std::pair<char, std::string_view> WideMarks[] = {{',', "，"}, {':', "："}, {';', "；"}, {'?', "？"}, {'!', "！"}}; // 区切子の半角の字と全角の字の対
	constexpr unsigned char ReferenceMark = 8; // 表す字で読む文字参照の綴りの保護の値（保持範囲の種類の値と重ならない，整形仕様 8.3.2）
	constexpr unsigned char KeptMark = 0X20; // 区切子・積んだ記号としない本文の字の保護の値（保持範囲の種類の値と重ならない）
	constexpr unsigned char AttachedPoint = 0X40; // 句点としない半角の点の，直後の密着だけを保つ保護の値（保持範囲の種類の値と重ならず，字は本文の字として読む）
	constexpr unsigned char NumberPoint = AttachedPoint | KeptMark; // 句点としない半角の点の内，番号・数値に含まれて前の空白も補わない物の保護の値
	constexpr unsigned char EscapedSpelling = 0X80; // Unicode のエスケープの綴りの保護の値（保持範囲の種類の値と重ならない）
	constexpr unsigned char OpaqueMark = EscapedSpelling | KeptMark; // 不透明なバイトを含む範囲の字の保護の値（保持範囲の種類の値と重ならず，字は変えずに本文の字として読む，整形仕様 5.1.1）
	constexpr unsigned char StructureMark = static_cast<unsigned char>(Core::CodeRangeKind::Structure); // ドキュメントの構造の保護の値

	constexpr unsigned char CodeMarks =
	static_cast<unsigned char>(Core::CodeRangeKind::Other) | static_cast<unsigned char>(Core::CodeRangeKind::MarkdownCode) |
	static_cast<unsigned char>(Core::CodeRangeKind::LiteralTag); // 半角の字と読むコード例・トークン・数式・値の保護の値の和（整形仕様 8.3.2）

	constexpr unsigned char FenceMark = static_cast<unsigned char>(Core::CodeRangeKind::FencedCode); // 囲みのコード例の保護の値

	/**
	 * 本文の字として読まない保持範囲の字かの判定関数
	 * 不透明なバイトを含む範囲の字は変えない事だけが本文の字と違い，括弧・区切子・文末記号としては本文の字と同じく読む（整形仕様 5.1.1）
	 * O(1)
	 * @param Mark 字の保護標識
	 * @return 不透明なバイトを含む範囲の外の保護した字なら `true`
	 */
	bool IsHeldMark(const unsigned char Mark) {
		// 読まない保護の値かの返戻
		return Mark && Mark != OpaqueMark;
	}

	/**
	 * 行頭の区切子の列の空白のバイト幅の取得関数（整形仕様 8.3.2）
	 * スペース・タブ・全角スペースだけを列の空白とする
	 * O(1)
	 * @param Text 本文
	 * @param Pos 読取位置（末尾も可）
	 * @return 列の空白の UTF-8 のバイト数，其れ以外は０
	 */
	size_t GetRunSpaceWidth(const std::string_view Text, const size_t Pos) {
		// 本文末尾の返戻
		if(Pos >= Text.size()) return 0;
		// スペース・タブの幅の返戻
		if(Text[Pos] == ' ' || Text[Pos] == '\t') return 1;
		// 全角スペースの幅の返戻
		return Text.substr(Pos, 3) == "\xE3\x80\x80" ? 3 : 0;
	}

	/**
	 * 行頭の区切子の列の空白の読飛し関数（整形仕様 8.3.2）
	 * 読み飛ばすバイト数 W に対し O(W + 1)
	 * @param Text 本文
	 * @param Protected 保護標識（空なら保持範囲でも読み飛ばす）
	 * @param Pos 読み始める位置
	 * @param End 読み終える位置 (`End` ≤ `Text.size()`)
	 * @return 続く列の空白の直後の位置（空白が無ければ `Pos`）
	 */
	size_t SkipRunSpaces(
		const std::string_view Text,
		const std::span<const unsigned char> Protected,
		size_t Pos,
		const size_t End
	) {
		while(Pos < End && (Protected.empty() || !Protected[Pos])) {
			const size_t Width = GetRunSpaceWidth(Text, Pos);
			if(!Width) break;
			Pos += Width;
		}
		// 空白の直後の位置の返戻
		return Pos;
	}

	/**
	 * 半角のクォートの字かの判定関数（整形仕様 8.3.3）
	 * 半角のクォートは語・括弧類でなく規約の独立した範囲を作らず，全角のクォート（一般カテゴリー Pi と Pf）は括弧類として範囲を作る
	 * O(1)
	 * @param Point 字
	 * @return `"`, `'` なら `true`
	 */
	bool IsQuotePoint(const char32_t Point) {
		// 半角のクォートの字かの返戻
		return Point == '"' || Point == '\'';
	}

	/**
	 * 対応を取るクォートの字かの判定関数（整形仕様 8.3.3）
	 * O(1)
	 * @param Point 字
	 * @return 半角のクォートと `‘’`，`“”` なら `true`
	 */
	bool IsPairedQuotePoint(const char32_t Point) {
		// 対応を取るクォートの字かの返戻
		return IsQuotePoint(Point) || Point == 0X2018 || Point == 0X2019 || Point == 0X201C || Point == 0X201D;
	}

	/**
	 * 空白整理で読む字の取得関数（整形仕様 8.3.2）
	 * コード例・トークン・数式・値の保持範囲の字と句点としない半角の点は半角の語の字とし，区切子としない記号と不透明なバイトを含む範囲の字は其の幅の語の字とする
	 * O(1)
	 * @param Text 本文
	 * @param Protected 保護標識
	 * @param Pos 字の始まり（末尾も可）
	 * @return 空白整理で読む字（末尾と不正な並びは 0）
	 */
	char32_t ReadSpacingPoint(const std::string_view Text, const std::span<const unsigned char> Protected, const size_t Pos) {
		size_t End = Pos;
		char32_t Point = 0;
		// 字の無い位置の返戻
		if(Pos >= Text.size() || !TextEdit::IsUtf8Decoded(Text, End, Point)) return 0;
		// 本文の字の返戻
		if(!Protected[Pos]) return Point;
		// 保護した字を表す語の字の返戻
		return Protected[Pos] & KeptMark && Point > 0X7F ? U'字' : U'x';
	}

	/**
	 * 整えた字で除く直前の空白のバイト幅の取得関数（整形仕様 8.3.2）
	 * スペースと全角スペースだけを除き，タブは整えない
	 * O(1)
	 * @param Text 本文
	 * @param End 調べる境界 (`End` ≤ `Text.size()`)
	 * @return 境界の直前のスペース・全角スペースの UTF-8 のバイト数，其れ以外は０
	 */
	size_t GetTrimmedSpaceWidthBefore(const std::string_view Text, const size_t End) {
		// 本文頭の返戻
		if(!End) return 0;
		// スペースの幅の返戻
		if(Text[End - 1] == ' ') return 1;
		// 全角スペースの幅の返戻
		return End > 2 && Text.substr(End - 3, 3) == "\xE3\x80\x80" ? 3 : 0;
	}

	// 記号の連なりの範囲（直前に続く記号の数を位置毎に数え直さず，連なり毎に１度だけ求める）
	struct MarkRun {
		size_t Begin = 0; // 最後に求めた連なりの開始位置
		size_t End = 0; // 最後に求めた連なりの直後の位置（無ければ開始位置と同じ）
	};

	/**
	 * エスケープされた記号の判定関数
	 * 記号を２つ続けた字のエスケープの後の記号（直前に奇数個の記号が続く物）を判定する
	 * 位置が最後に求めた連なりの外なら其の位置を含む連なりを求め直す為，左から走査する呼出では各連なりを１度だけ辿る
	 * 求め直す連なりの長さ R に対し O(R + 1)
	 * @param Forms コード例の書式
	 * @param Text 本文
	 * @param Pos 位置
	 * @param Run 最後に求めた連なり（求め直した物へ更新する）
	 * 制約：`Pos` < `Text.size()`
	 * @return 其の位置の字がエスケープされた記号なら `true`
	 */
	bool IsEscapedMark(const Core::CodeExampleForms &Forms, const std::string_view Text, const size_t Pos, MarkRun &Run) {
		// 記号でない字の返戻
		if(Forms.TagMarks.find(Text[Pos]) == std::string_view::npos) return false;
		if(Pos < Run.Begin || Pos >= Run.End) {
			Run = {Pos, Pos + 1};
			while(Run.Begin && Forms.TagMarks.find(Text[Run.Begin - 1]) != std::string_view::npos) --Run.Begin;
			while(Run.End < Text.size() && Forms.TagMarks.find(Text[Run.End]) != std::string_view::npos) ++Run.End;
		}
		// 直前に続く記号の数の偶奇の返戻
		return (Pos - Run.Begin) % 2;
	}

	/**
	 * 対のコマンドの綴りの照合関数
	 * エスケープされた記号と，別の行内記法の内部の記号はコマンドを始めない
	 * 名前の長さ L と行内記法の接頭辞の長さ P に対し O(L + P + 1)
	 * @param Forms コード例の書式
	 * @param Text 本文
	 * @param Pos 記号の位置
	 * @param Name 記号を除くコマンドの名前
	 * @param IsEscaped 其の位置の記号をエスケープされた字と読むか
	 * 制約：`Pos` < `Text.size()`
	 * @return 其の位置で名前のコマンドを読むなら名前の直後の位置，其の他は０
	 */
	size_t GetCommandEnd(
		const Core::CodeExampleForms &Forms,
		const std::string_view Text,
		const size_t Pos,
		const std::string_view Name,
		const bool IsEscaped
	) {
		const std::string_view Prefix = Forms.CommandExcludedPrefix;
		// 記号でない字・エスケープされた字・別の行内記法の内部の記号の返戻
		if(
			Forms.TagMarks.find(Text[Pos]) == std::string_view::npos || IsEscaped ||
			!Prefix.empty() && Pos + 1 >= Prefix.size() && !Text.compare(Pos + 1 - Prefix.size(), Prefix.size(), Prefix)
		) return 0;
		const size_t After = Pos + 1 + Name.size();
		// 名前が一致しないか，名前の字が後に続く別の名前の返戻
		if(
			Name.empty() || Text.compare(Pos + 1, Name.size(), Name) ||
			IsIdentifierChar(Name.back()) && After < Text.size() && IsIdentifierChar(Text[After])
		) return 0;
		// 名前の直後の位置の返戻
		return After;
	}

	/**
	 * 対のコマンドの終了の探索関数
	 * 内容を本文として読む対の終了だけがエスケープを読み，内容を逐語で読む対の終了は直前の記号に依らず照合する
	 * 探索する本文のバイト数 B，終了の名前の長さ L と行内記法の接頭辞の長さ P に対し O(B (L + P + 1))
	 * @param Forms コード例の書式
	 * @param Text 本文
	 * @param From 探索の開始位置
	 * @param Command 対のコマンド
	 * @return 最初の終了コマンドの直後の位置（無ければ `npos`）
	 */
	size_t FindPairedClose(
		const Core::CodeExampleForms &Forms,
		const std::string_view Text,
		const size_t From,
		const Core::PairedCommand &Command
	) {
		const bool IsEscapable = Command.Role == Core::PairedCommandRole::Text;
		MarkRun Run;
		for(size_t Pos = From; Pos < Text.size(); ++Pos) {
			// 終了コマンドの直後の位置の返戻
			if(const size_t End = GetCommandEnd(Forms, Text, Pos, Command.Close, IsEscapable && IsEscapedMark(Forms, Text, Pos, Run))) {
				return End;
			}
		}
		// 終了が無い事の返戻
		return std::string_view::npos;
	}

	/**
	 * 対のコマンドの未閉鎖判定関数
	 * コマンドを始める記号の字だけを照合する
	 * 終了を待つ間の別の開始は本文として読み，開始と終了が同じコマンドの物も開始の後の最初の終了で閉じる
	 * 形式がコマンドを読まないコードスパン・囲みのコード例の中では開始を探さない（整形仕様 8.4.8）
	 * 本文のバイト数 B，対のコマンドの名前の総バイト数 M と行内記法の接頭辞の長さ P に対し O(B (M + P + 1))，追加メモリー O(1)
	 * @param Forms コード例の書式
	 * @param Text １つのドキュメントの本文
	 * @param Code 本文の位置別の保護標識
	 * @return 対応する終了の無い開始コマンドが在れば `true`
	 */
	bool HasUnclosedPairedCommand(
		const Core::CodeExampleForms &Forms,
		const std::string_view Text,
		const std::span<const unsigned char> Code
	) {
		MarkRun Run;
		for(size_t Pos = 0; Pos < Text.size(); ++Pos) {
			if(
				Forms.TagMarks.find(Text[Pos]) == std::string_view::npos ||
				Code[Pos] & static_cast<unsigned char>(Core::CodeRangeKind::MarkdownCode)
			) continue;
			const bool IsEscaped = IsEscapedMark(Forms, Text, Pos, Run);
			for(const Core::PairedCommand &Command : Forms.PairedCommands) {
				const size_t After = GetCommandEnd(Forms, Text, Pos, Command.Open, IsEscaped);
				if(!After) continue;
				const size_t End = FindPairedClose(Forms, Text, After, Command);
				// 終了の無い開始の返戻
				if(End == std::string_view::npos) return true;
				Pos = End - 1;
				break;
			}
		}
		// 全ての開始が閉じて居る事の返戻
		return false;
	}
} // namespace

/**
 * ドキュメントの説明文の文字参照を表す字で読む記法かの判定関数（整形仕様 8.3.2）
 * Doxygen，C# の XML，従来の Javadoc，本文を Markdown で読む形式（Java の Markdown 形式・Rust・KDoc・Swift・PHPDoc），JSDoc が参照を読む
 * 登録する記法数 F に対し O(F)
 * @param Rules 投影済の記法
 * @return 参照を表す字で読む記法なら `true`
 */
bool CommentNormalizer::IsReadingReferences(const Core::NotationRules &Rules) {
	// 参照を読む形式を持つかの返戻
	return std::ranges::any_of(
		Rules.DocumentForms,
		[](const Core::DocumentNotation &Entry) -> bool {
			// 参照を読む形式かの返戻
			return Entry.Form != Core::DocumentFormId::Godoc && Entry.Form != Core::DocumentFormId::Yard;
		}
	);
}

/**
 * ドキュメント形式が読む文字参照の取得関数（整形仕様 8.3.2）
 * 参照を読む形式と読む参照の種類は此処で決める（Doxygen は HTML Commands の表の名前，C# の XML は定義済の５つの名前と数値，其の他は HTML の名前と数値）
 * 参照の綴りの長さ L と固定した名前数 R に対し O(L + log R)
 * @param Rules 投影済の記法
 * @param Text 読取対象の本文
 * @param Pos 参照候補の先頭
 * @return 参照の終わりと表す文字列（参照でなければ無い）
 * @throws std::bad_alloc デコードした字のメモリーを確保出来ない場合
 * @throws std::length_error 文字列の長さが上限を超える場合
 */
std::optional<std::pair<size_t, std::string>> CommentNormalizer::ReadCharacterReference(
	const Core::NotationRules &Rules,
	const std::string_view Text,
	const size_t Pos
) {
	// 参照を始めない位置と参照を読まない形式の返戻
	if(Pos >= Text.size() || Text[Pos] != '&' || !IsReadingReferences(Rules)) return std::nullopt;
	size_t End = Pos + 1;
	while(End < Text.size() && (std::isalnum(static_cast<unsigned char>(Text[End])) || Text[End] == '#')) ++End;
	// セミコロンで閉じない候補の返戻
	if(End == Text.size() || Text[End] != ';') return std::nullopt;
	std::string Value;
	if(Core::HasDocumentForm(Rules, Core::DocumentFormId::XmlDoc)) {
		size_t After = Pos;
		const std::optional<char32_t> Point = Core::DocCommentReader::ReadXmlReference(Text, After);
		// XML が読まない参照の返戻
		if(!Point) return std::nullopt;
		TextEdit::EncodeUtf8(*Point, Value);
		// XML の参照の終わりと表す文字列の返戻
		return std::pair(After, std::move(Value));
	}
	const bool IsDoxygen = Core::HasDocumentForm(Rules, Core::DocumentFormId::Doxygen);
	std::string_view Name = Text.substr(Pos + 1, End - Pos - 1);
	if(Name.starts_with('#')) {
		// 数値の参照を読まない Doxygen の返戻
		if(IsDoxygen) return std::nullopt;
		Name.remove_prefix(1);
		const bool IsHex = Name.starts_with('x') || Name.starts_with('X');
		if(IsHex) Name.remove_prefix(1);
		uint32_t Point = 0;
		const std::from_chars_result Parsed = std::from_chars(Name.data(), Name.data() + Name.size(), Point, IsHex ? 16 : 10);
		// 不正な数値の返戻
		if(
			Parsed.ec != std::errc() || Parsed.ptr != Name.data() + Name.size() || Point > 0X10FFFF || Point > 0XD7FF && Point < 0XE000
		) return std::nullopt;
		TextEdit::EncodeUtf8(Point ? Point : 0XFFFD, Value);
	} else {
		// Doxygen が追加した名前の参照の返戻
		if(IsDoxygen && Name == "tm") return std::pair(End + 1, std::string("™"));
		const CommentReferences::Entry *const Found =
		std::ranges::lower_bound(CommentReferences::Entries, Name, {}, &CommentReferences::Entry::Name);
		// 形式が読まない名前の返戻
		if(Found == std::end(CommentReferences::Entries) || Found->Name != Name || IsDoxygen && !Found->DoxygenPoint) {
			return std::nullopt;
		}
		if(IsDoxygen) TextEdit::EncodeUtf8(Found->DoxygenPoint, Value);
		else Value = Found->Value;
	}
	// 参照の終わりと表す文字列の返戻
	return std::pair(End + 1, std::move(Value));
}

/**
 * 保持範囲の外の文字参照を展開する読取値の取得関数
 * 本文長 N と名前数 R に対し O(N log R)
 * @param Rules 投影済の記法
 * @param Text 元の綴りの本文
 * @param Protected 参照を読まないコード・値の保持範囲
 * @param ReadProtected 展開後の本文の保持範囲の格納先（空の物を渡し，参照が無ければ変えない）
 * @return 展開後の本文と元の境界（参照が無ければ無い）
 * @throws std::bad_alloc 読取値と境界のメモリーを確保出来ない場合
 * @throws std::length_error 文字列と境界の長さが上限を超える場合
 */
std::optional<LexemeReading> CommentNormalizer::ReadCharacterReferences(
	const Core::NotationRules &Rules,
	const std::string_view Text,
	const std::span<const unsigned char> Protected,
	std::vector<unsigned char> &ReadProtected
) {
	std::optional<LexemeReading> Reading;
	size_t Copied = 0;
	for(size_t Pos = Text.find('&'); Pos != std::string_view::npos;) {
		const std::optional<std::pair<size_t, std::string>> Ref =
		Protected[Pos] ? std::nullopt : ReadCharacterReference(Rules, Text, Pos);
		if(Ref) {
			if(!Reading) {
				Reading.emplace();
				Reading->Text.reserve(Text.size());
				Reading->OriginalOffsets.reserve(Text.size() + 1);
				ReadProtected.reserve(Text.size());
			}
			Reading->Text.append(Text.substr(Copied, Pos - Copied));
			ReadProtected.insert(ReadProtected.end(), Protected.begin() + Copied, Protected.begin() + Pos);
			for(size_t At = Copied; At < Pos; ++At) Reading->OriginalOffsets.push_back(At);
			Reading->Text += Ref->second;
			ReadProtected.resize(Reading->Text.size(), 0);
			Reading->OriginalOffsets.insert(Reading->OriginalOffsets.end(), Ref->second.size(), Pos);
			Copied = Ref->first;
		}
		Pos = Text.find('&', Ref ? Ref->first : Pos + 1);
	}
	// 参照の無い本文の返戻
	if(!Reading) return std::nullopt;
	Reading->Text.append(Text.substr(Copied));
	ReadProtected.insert(ReadProtected.end(), Protected.begin() + Copied, Protected.begin() + Text.size());
	for(size_t At = Copied; At <= Text.size(); ++At) Reading->OriginalOffsets.push_back(At);
	// 展開値と元の境界の返戻
	return Reading;
}

/**
 * 空白整理で読む本文の取得関数（整形仕様 8.3.2）
 * 文字参照を表す字へ展開し，参照の句点は句点としない字，空白・改行を表す参照は整えない字とする
 * 本文のバイト数 N と名前数 R に対し O(N log R)
 * @param Rules 投影済の記法
 * @param Text 元の綴りの本文
 * @param IsPlain 括弧類としない対応の無い半角の括弧の標識（文字参照は綴りの始まりの物）
 * @param Protected 本文の保護標識
 * @param IsPlainRead 展開後の本文の対応の無い半角の括弧の標識の格納先（空の物を渡し，参照が無ければ変えない）
 * @param ReadProtected 展開後の本文の保護標識の格納先（空の物を渡し，参照が無ければ変えない）
 * @return 展開後の本文と元の境界（参照が無ければ無い）
 * @throws std::bad_alloc 読取値と標識のメモリーを確保出来ない場合
 * @throws std::length_error 文字列と標識の長さが上限を超える場合
 */
std::optional<LexemeReading> CommentNormalizer::ReadSpacingReferences(
	const Core::NotationRules &Rules,
	const std::string_view Text,
	const std::vector<bool> &IsPlain,
	const std::span<const unsigned char> Protected,
	std::vector<bool> &IsPlainRead,
	std::vector<unsigned char> &ReadProtected
) {
	const auto IsReference = [](const unsigned char Mark) -> bool {
		// 文字参照の綴りの標識かの返戻
		return Mark & ReferenceMark;
	};
	// 参照の無い本文の返戻
	if(std::ranges::none_of(Protected, IsReference)) return std::nullopt;
	std::vector<unsigned char> Code(Protected.begin(), Protected.end());
	std::ranges::replace_if(Code, IsReference, 0);
	std::optional<LexemeReading> Refs = ReadCharacterReferences(Rules, Text, Code, ReadProtected);
	// 形式が読む参照の無い本文の返戻
	if(!Refs) return std::nullopt;
	IsPlainRead.resize(Refs->Text.size());
	char32_t Point = 0;
	for(size_t Pos = 0; Pos < Refs->Text.size();) {
		const size_t Start = Pos, Begin = Refs->OriginalOffsets[Start];
		const bool IsAfterNumber = GetUnicodeAlnumKind(Point) == UnicodeAlnumKind::Number;
		if(!TextEdit::IsUtf8Decoded(Refs->Text, Pos, Point)) Pos = Start + 1;
		IsPlainRead[Start] = IsPlain[Begin];
		if(!IsReference(Protected[Begin])) continue;
		IsPlainRead[Start] = IsPlain[Begin] && IsHalfWidthBracket(Refs->Text[Start]);
		// 区切子としない連なりの字の標識は残し，参照の句点は句点としない字とする
		unsigned char Mark = Protected[Begin] & KeptMark;
		if(IsBlankPoint(Point)) Mark = ReferenceMark;
		else if(IsPointChar(Point)) Mark = Point != '.' ? KeptMark : IsAfterNumber ? NumberPoint : AttachedPoint;
		std::fill(ReadProtected.begin() + Start, ReadProtected.begin() + Pos, Mark);
		// 改行を表す参照は論理行を分けない
		if(Point == '\n') Refs->Text[Start] = ' ';
	}
	// 展開後の本文と元の境界の返戻
	return Refs;
}

/**
 * 直前の本文の空白（スペース・タブ・全角スペース）のバイト幅の取得関数
 * UTF-8 の先頭へ戻り，行頭の区切子の列と同じ空白判定を用いる
 * O(1)
 * @param Text コメント本文
 * @param End 調べる境界 (`End` ≤ `Text.size()`)
 * @return 境界の直前の空白のバイト数，空白でなければ０
 */
size_t CommentNormalizer::GetSpaceWidthBefore(const std::string_view Text, const size_t End) {
	// 本文頭の返戻
	if(!End) return 0;
	size_t Start = End - 1;
	while(Start && End - Start < 4 && (static_cast<unsigned char>(Text[Start]) & 0XC0) == 0X80) --Start; // UTF-8 の最大幅と継続バイトの上位ビット
	const size_t Width = GetRunSpaceWidth(Text, Start);
	// 境界で終わる空白の幅の返戻
	return Start + Width == End ? Width : 0;
}

/**
 * 文末の記号の幅の取得関数
 * 文末の記号の集合は此処だけで定める
 * @param Text 走査対象
 * @param Pos 判定位置
 * @return 全角の疑問符・感嘆符・句点なら３，半角の `?`，`!`，`.` なら１，其の他は０
 */
size_t CommentNormalizer::GetSentenceMarkWidth(const std::string_view Text, const size_t Pos) {
	// 半角の文末の記号の幅の返戻
	if(Text[Pos] == '.' || Text[Pos] == '?' || Text[Pos] == '!') return 1;
	// 全角形を持たない ASCII の字の返戻
	if(static_cast<unsigned char>(Text[Pos]) < 0X80) return 0;
	const std::string_view Cell = Text.substr(Pos, 3); // 全角の文末記号の UTF-8 のトークン長
	// 全角の文末の記号の幅の返戻
	return Cell == "。" || Cell == "．" || Cell == "？" || Cell == "！" ? 3 : 0;
}

/**
 * 空白・改行の判定関数（整形仕様 8.3）
 * O(1)
 * @param Point 判定するコードポイント
 * @return ASCII の空白・改行，Unicode の Zs 又は行・段落の区切なら `true`
 */
bool CommentNormalizer::IsBlankPoint(const char32_t Point) {
	// 空白・改行かの返戻
	return Point < 0X80 ?
	static_cast<bool>(std::isspace(static_cast<unsigned char>(Point))) :
	IsUnicodeSpace(Point) || Point == 0X2028 || Point == 0X2029;
}

/**
 * 文末の記号の後ろが文の区切に為るかの判定関数（整形仕様 8.3）
 * 記号の後ろに空白・行末又は閉じが続く場合に真とする
 * O(1)
 * @param Text 走査対象
 * @param End 記号の後ろの位置 (`End` ≤ `Text.size()`)
 * @param IsEnding 閉じの位置の表（閉じが無ければ空の表）
 * @return 後ろに空白・行末又は閉じが続くなら `true`
 */
bool CommentNormalizer::IsSentenceBreakAt(const std::string_view Text, const size_t End, const std::vector<bool> &IsEnding) {
	size_t Next = End;
	char32_t Point = 0;
	// 行末・空白・閉じとの一致の返戻
	return End == Text.size() || TextEdit::IsUtf8Decoded(Text, Next, Point) && IsBlankPoint(Point) ||
	!IsEnding.empty() && IsEnding[End];
}

/**
 * 表音文字と其の結合文字の判定関数
 * 仮名・漢字・全角形と，文字でない記号を含めない
 * 固定した区間数 R に対し O(log R)，追加メモリー O(1)
 * @param Point 判定するコードポイント
 * @return 該当する文字なら `true`
 */
bool CommentNormalizer::IsPhoneticLetter(const char32_t Point) {
	// ASCII の英字の返戻
	if(Point < 0X80) return static_cast<bool>(std::isalpha(static_cast<unsigned char>(Point)));
	// Unicode の文字種で確認した表音文字の区間に含まれるかの返戻
	return static_cast<bool>(FindUnicodeRange(Core::UnicodePhonetic::Ranges, Point));
}

/**
 * 字形を持たない書式制御の判定関数
 * O(1)
 * @param Point 判定するコードポイント
 * @return 該当する文字なら `true`
 */
bool CommentNormalizer::IsFormatControl(const char32_t Point) {
	// 書式の制御かの返戻
	return Point == 0XAD || Point > 0X200A && Point < 0X2010 || Point > 0X2029 && Point < 0X202F ||
	Point > 0X205F && Point < 0X2070 || Point > 0XFDFF && Point < 0XFE10 || Point == 0XFEFF || Point > 0XDFFFF && Point < 0XE01F0;
}

/**
 * 例示の可否を示すマーカーの判定関数（規約 12.5）
 * O(1)
 * @param Point 判定するコードポイント
 * @return 該当する文字なら `true`
 */
bool CommentNormalizer::IsExampleMark(const char32_t Point) {
	// 例示の可否を示すマーカーかの返戻
	return Point == U'❌' || Point == U'✅' || Point == U'⚠';
}

/**
 * 数値との間に空白を置かない単位記号の判定関数（規約 12.5）
 * O(1)
 * @param Point 判定するコードポイント
 * @return 該当する文字なら `true`
 */
bool CommentNormalizer::IsTightUnitMark(const char32_t Point) {
	// パーセント・パーミル・度・分・秒かの返戻
	return Point == '%' || Point == 0XB0 || Point == 0X2030 || Point > 0X2031 && Point < 0X2034;
}

/**
 * 半角語として扱う単位・通貨記号の判定関数
 * 通貨記号は Unicode 15.1.0 の一般カテゴリー Sc の内，全角形（分解の種類が `<wide>`）でない字とする
 * 区間数 R に対し O(log R)
 * @param Point 判定するコードポイント
 * @return 該当する文字なら `true`
 */
bool CommentNormalizer::IsHalfWidthQuantityMark(const char32_t Point) {
	// 数式の上付・下付の数字，パーセント・パーミル・度・分・秒又は全角形でない通貨記号かの返戻
	return Point > 0XB1 && Point < 0XB4 || Point == 0XB9 || Point == 0X2070 || Point > 0X2073 && Point < 0X207A ||
	Point > 0X207F && Point < 0X208A || IsTightUnitMark(Point) || Point == '$' ||
	static_cast<bool>(FindUnicodeRange(Core::UnicodeCurrency::Ranges, Point));
}

/**
 * 空白・書式制御を除く全角文字の判定関数
 * O(1)
 * @param Point 判定するコードポイント
 * @return 該当する文字なら `true`
 */
bool CommentNormalizer::IsFullWidth(const char32_t Point) {
	// ASCII・表音文字・空白・書式の制御の何れでもないかの返戻
	return Point > 0XA0 && !IsPhoneticLetter(Point) && !IsFormatControl(Point) && !IsHalfWidthQuantityMark(Point) &&
	!IsUnicodeSpace(Point) && (Point < 0X2028 || Point > 0X2029);
}

/**
 * 全角の括弧類の判定関数（整形仕様 8.3）
 * 全角の括弧 (`（）`, `［］`, `｛｝`, `＜＞`)・全角のクォート (`＂`, `＇`) と，全角で表す字の内の Unicode 15.1.0 の一般カテゴリー Ps，Pe，Pi，Pf の字を，対応の有無に依らず括弧類とする
 * 区間数 R に対し O(log R)
 * @param Point 判定するコードポイント
 * @param IsClosing 閉じ（`＞` と一般カテゴリー Pe，Pf）だけを判定するか
 * @return 該当する文字なら `true`
 */
bool CommentNormalizer::IsFullWidthBracket(const char32_t Point, const bool IsClosing) {
	// 一般カテゴリーが Sm の全角の山括弧の返戻
	if(Point == 0XFF1C || Point == 0XFF1E) return !IsClosing || Point == 0XFF1E;
	// 一般カテゴリーが Po の全角のクォート（開閉を字で区別せず閉じとしない）の返戻
	if(Point == 0XFF02 || Point == 0XFF07) return !IsClosing;
	const uint64_t *const Found = IsFullWidth(Point) ? FindUnicodeRange(Core::UnicodeBracket::Ranges, Point) : nullptr;
	// 一般カテゴリーの区間に含まれ，閉じだけを判定する時は閉じの区間かの返戻
	return Found && (!IsClosing || *Found >> 63);
}

/**
 * 全角の区切記号・括弧類・連結記号の判定関数
 * 括弧類は `IsFullWidthBracket` で判定する（整形仕様 8.3）
 * 区切記号は疑問符・感嘆符・コロン・セミコロン・句点・読点とする
 * 区間数 R に対し O(log R)
 * @param Point 判定するコードポイント
 * @return 該当する文字なら `true`
 */
bool CommentNormalizer::IsFullWidthMark(const char32_t Point) {
	// 全角の区切記号・括弧類・連結記号の判定結果の返戻
	return IsFullWidthBracket(Point, false) || Point == 0X3001 || Point == 0X3002 || Point == 0X30FB || Point == 0XFF01 ||
	Point > 0XFF09 && Point < 0XFF10 || Point > 0XFF19 && Point < 0XFF1C || Point == 0XFF1D || Point == 0XFF1F ||
	Point > 0X200F && Point < 0X2014 || Point == 0X301C || Point == 0XFF5E || Point == 0XD7 || Point == 0XF7 || Point == 0XFF06;
}

/**
 * 読点を除く区切子（疑問符・感嘆符・コロン・セミコロン）の半角の字の取得関数
 * 句点は文末で除く為に含めない
 * O(1)
 * @param Point 本文のコードポイント
 * @return 区切子なら其の半角の字（区切子でなければ 0）
 */
char CommentNormalizer::GetSeparatorMark(const char32_t Point) {
	// 半角・全角の区切子の半角の字の返戻
	switch(Point) {
	case ':':
	case 0XFF1A:
		return ':';
	case ';':
	case 0XFF1B:
		return ';';
	case '?':
	case 0XFF1F:
		return '?';
	case '!':
	case 0XFF01:
		return '!';
	default:
		return 0;
	}
}

/**
 * 記号に接して除く空白かの判定関数
 * 開括弧の後，閉括弧・区切子の前と，全角の区切子・括弧類・連結記号の前後の空白を除く
 * 半角の括弧は対応した物だけを括弧類とする（整形仕様 8.3）
 * 区切子としない連なりの字は，区切子の字として渡さない（`ReadSpacingPoint` が語の字として読む）
 * O(1)
 * @param Last 空白の前の字
 * @param Next 空白の後の字
 * @param IsLastPlain 空白の前の字が対応の無い半角の括弧か
 * @param IsNextPlain 空白の後の字が対応の無い半角の括弧か
 * @return 除く空白なら `true`
 */
bool CommentNormalizer::IsMarkSpaceRemovable(
	const char32_t Last,
	const char32_t Next,
	const bool IsLastPlain,
	const bool IsNextPlain
) {
	// 記号に接する空白かの返戻
	return !IsLastPlain && (Last == '(' || Last == '[' || Last == '{') ||
	!IsNextPlain && (Next == ')' || Next == ']' || Next == '}') || Next == ',' || GetSeparatorMark(Next) || IsFullWidthMark(Last) ||
	IsFullWidthMark(Next);
}

/**
 * 位置で終わるコードポイントの始まりの取得関数
 * 制約：0 < `End` ≤ `Text.size()`
 * O(1), 読取は最大４バイト
 * @param Text 走査対象
 * @param End コードポイントの終わり
 * @return コードポイントの始まり（不正な並びでは継続バイトを最大３つ遡った位置）
 */
size_t CommentNormalizer::GetCharacterStart(const std::string_view Text, const size_t End) {
	size_t Start = End - 1;
	while(Start && End - Start < 4 && (static_cast<unsigned char>(Text[Start]) & 0XC0) == 0X80) --Start; // UTF-8 の最大幅と継続バイトの上位ビット
	// コードポイントの始まりの返戻
	return Start;
}

/**
 * ドキュメント化タグの直後かの判定関数
 * タグと説明の間の区切（`@return （甲）` の空白を詰めるとタグの本文が失われ，同期が空のタグを足す）を保つ
 * 本文の行頭からの長さ L に対し O(L)
 * @param Prefix 空白の前迄の本文
 * @param TagMarks ドキュメントのタグ・ディレクティブを始める字
 * @return 行の初めのタグの直後なら `true`
 */
bool CommentNormalizer::IsAfterDocTag(const std::string_view Prefix, const std::string_view TagMarks) {
	size_t At = Prefix.size();
	// タグ名の後方走査
	while(At && IsIdentifierChar(Prefix[At - 1])) --At;
	// タグの名前とタグ・ディレクティブを始める字を持たない事の返戻
	if(At == Prefix.size() || !At || TagMarks.find(Prefix[At - 1]) == std::string_view::npos) return false;
	--At;
	// タグの前の空白の後方走査
	while(At && (Prefix[At - 1] == ' ' || Prefix[At - 1] == '\t')) --At;
	// 行の初めのタグかの返戻
	return !At || Prefix[At - 1] == '\n';
}

/**
 * 本文の空白整理で除く空白かの判定関数
 * タグの後の空白は残す
 * 本文の行頭からの長さ L に対し O(L)
 * @param Last 空白の前の字
 * @param Next 空白の後の字
 * @param Prefix 空白の前迄の本文
 * @param TagMarks ドキュメントのタグ・ディレクティブを始める字（項目を持たない通常コメントは空）
 * @param IsLastPlain 空白の前の字が対応の無い半角の括弧か
 * @param IsNextPlain 空白の後の字が対応の無い半角の括弧か
 * @return 除く空白なら `true`
 */
bool CommentNormalizer::IsBodySpaceRemovable(
	const char32_t Last,
	const char32_t Next,
	const std::string_view Prefix,
	const std::string_view TagMarks,
	const bool IsLastPlain,
	const bool IsNextPlain
) {
	// タグの後を除く，記号に接する空白又は全角文字同士の空白かの返戻
	return !IsAfterDocTag(Prefix, TagMarks) &&
	(IsMarkSpaceRemovable(Last, Next, IsLastPlain, IsNextPlain) || IsFullWidth(Last) && IsFullWidth(Next));
}

/**
 * タグの名前の終わりの取得関数（整形仕様 8.3）
 * 保持範囲の外の `<` 又は `</` と ASCII の名前で始まり，名前の後に空白・`/`・`>`・行末が続き，引用の外の `>` で閉じる物だけをタグとする
 * 閉じずに引用の外の `<` 又は本文の終わりに至る物と，タグを読まない本文（通常コメント）の物は本文の字とする
 * 名前の後から閉じ又は本文の終わり迄の長さ L に対し O(L + 1)
 * @param Text 走査対象
 * @param Protected コードの保護標識
 * @param Pos `<` の位置
 * @param LineEnd 同じ行の終わり
 * @param Reach タグを読む範囲（`Line` なら閉じの `>` を同じ行の中だけで探す，別の記録に為る行を越えて読まない）
 * @param Close 閉じの `>` の位置の書出先（タグの時だけ書く，要らなければ空）
 * @return タグの名前の終わり（タグでなければ `std::string_view::npos`）
 */
size_t CommentNormalizer::GetTagNameEnd(
	const std::string_view Text,
	const std::span<const unsigned char> Protected,
	const size_t Pos,
	const size_t LineEnd,
	const TagReach Reach,
	size_t *const Close
) {
	// タグを読まない本文と，名前を始める位置の無いタグの返戻
	if(Reach == TagReach::None || Pos + 1 >= LineEnd || Protected[Pos] && Text[Pos + 1] != '/') return std::string_view::npos;
	const size_t Start = Pos + (Text[Pos + 1] == '/' ? 2 : 1);
	// 名前で始まらないタグの返戻
	if(Start >= LineEnd || !std::isalpha(static_cast<unsigned char>(Text[Start])) && Text[Start] != '_') {
		return std::string_view::npos;
	}
	size_t End = Start;
	while(End < LineEnd && (IsIdentifierChar(Text[End]) || Text[End] == ':' || Text[End] == '-')) ++End;
	// 名前の後に区切の無いタグの返戻
	if(End < LineEnd && !std::isspace(static_cast<unsigned char>(Text[End])) && Text[End] != '/' && Text[End] != '>') {
		return std::string_view::npos;
	}
	// 引用の外の `>` で閉じるかの確認
	unsigned char Quote = 0;
	for(size_t At = End; At < (Reach == TagReach::Lines ? Text.size() : LineEnd); ++At) {
		const unsigned char Char = Text[At];
		if(Quote) {
			if(Char == Quote) Quote = 0;
			continue;
		}
		if(Char == '"' || Char == '\'') Quote = Char;
		else if(Char == '>' || Char == '<') {
			if(Char == '>' && Close) *Close = At;
			// 閉じるタグの名前の終わりと閉じないタグの返戻
			return Char == '>' ? End : std::string_view::npos;
		}
	}
	// 閉じの無いタグの返戻
	return std::string_view::npos;
}

/**
 * 位置から始まるコードポイントの終わりの取得関数
 * 制約：`Pos` < `Text.size()`
 * O(1), 読取は最大４バイト
 * @param Text 走査対象
 * @param Pos コードポイントの始まり
 * @return コードポイントの終わり（不正な並びでは `Pos + 1`）
 */
size_t CommentNormalizer::GetCharacterEnd(const std::string_view Text, const size_t Pos) {
	size_t End = Pos;
	char32_t Point = 0;
	// コードポイントの終わりの返戻
	return TextEdit::IsUtf8Decoded(Text, End, Point) ? End : Pos + 1;
}

/**
 * 英数字の判定関数（整形仕様 8.3）
 * 表音文字と，一般カテゴリー N の字の内で東アジアの幅が W で ASCII の英数字へ分解しない字を除く数字とする
 * 固定区間の数 R に対し O(log R)，追加メモリー O(1)
 * @param Point 判定するコードポイント
 * @return 表音文字又は数字なら `true`
 */
bool CommentNormalizer::IsAlphanumeric(const char32_t Point) {
	// 表音文字又は数字かの返戻
	return IsPhoneticLetter(Point) || GetUnicodeAlnumKind(Point) == UnicodeAlnumKind::Number;
}

/**
 * 本文へ残す文末の記号の判定関数
 * 記号自身が意味を持つ物は文末でも除かない
 * @param Mark 判定する記号
 * @return 疑問符又は感嘆符なら `true`
 */
bool CommentNormalizer::IsKeptSentenceMark(const std::string_view Mark) {
	// 疑問符と感嘆符との一致の返戻
	return Mark == "？" || Mark == "！" || Mark == "?" || Mark == "!";
}

/**
 * 指定境界の前後の英数字の判定関数（整形仕様 8.3）
 * 直前の字は UTF-8 の先頭へ戻して読む
 * 固定区間の数 R に対し O(log R)，読取は最大４バイト，追加メモリー O(1)
 * @param Text 判定する本文
 * @param Pos 調べる境界（前側では末尾も可）
 * @param IsBefore 境界の直前の字を読むか（`false` なら境界から始まる字）
 * @return 境界に接する字が英数字なら `true`
 */
bool CommentNormalizer::IsAlnumAt(const std::string_view Text, const size_t Pos, const bool IsBefore) {
	// 本文の外側の境界の返戻
	if(IsBefore && (!Pos || Pos > Text.size())) return false;
	size_t End = IsBefore ? GetCharacterStart(Text, Pos) : Pos;
	char32_t Point = 0;
	// 境界に接する字が英数字かの返戻
	return TextEdit::IsUtf8Decoded(IsBefore ? Text.substr(0, Pos) : Text, End, Point) && (!IsBefore || End == Pos) &&
	IsAlphanumeric(Point);
}

/**
 * エスケープした並びのバイト数の取得関数
 * バックスラッシュと次の字を１つの並びとして読む
 * 制約：`Pos` < `Text.size()`
 * 例外を送出しない
 * O(1)
 * @param Text 走査対象
 * @param Pos 判定位置
 * @return エスケープした並びのバイト数，其の他は０
 */
size_t CommentNormalizer::GetEscapeWidth(const std::string_view Text, const size_t Pos) {
	// バックスラッシュでない字の返戻
	if(Text[Pos] != '\\') return 0;
	const size_t Escaped = GetCharacterEnd(Text, Pos);
	// エスケープする並びの幅の返戻
	return Escaped < Text.size() ? GetCharacterEnd(Text, Escaped) - Pos : 0;
}

/**
 * クォートの前の `\` の読飛しの幅の取得関数（整形仕様 8.3.3）
 * 奇数個の連続する `\` の直後のクォートだけを開閉に使わない為，続く `\` かクォートは `\` と１つの並びとして読み，其の他の字は別に読む
 * 制約：`Pos` < `Text.size()`
 * O(1)
 * @param Text 走査対象
 * @param Pos 判定位置
 * @return `\` から読み飛ばすバイト数（`\` でなければ０）
 */
size_t CommentNormalizer::GetQuoteEscapeWidth(const std::string_view Text, const size_t Pos) {
	// `\` でない字の返戻
	if(Text[Pos] != '\\') return 0;
	size_t End = Pos + 1;
	char32_t Next = 0;
	// 続く `\` 又はクォートを含む並びの幅の返戻
	return End < Text.size() && TextEdit::IsUtf8Decoded(Text, End, Next) && (Next == '\\' || IsPairedQuotePoint(Next)) ?
	End - Pos :
	1;
}

/**
 * 区切子の選んだ文字種の字の取得関数（整形仕様 8.3.2）
 * O(1)
 * @return 選んだ文字種の字
 */
std::string_view CommentNormalizer::SeparatorChange::GetSelectedMark() const {
	// 全角の字の返戻
	if(IsWide) for(const std::pair<char, std::string_view> &Wide : WideMarks) if(Wide.first == Mark) return Wide.second;
	// 半角の字の返戻
	return {&Mark, 1};
}

/**
 * 離す２字かの判定関数（整形仕様 8.3.2）
 * 隣り合うと開閉・アポストロフィ・エスケープ・保持範囲の読みが変わる２字を判定し，除いた句点の位置の空白と空白整理で保持する空白が共有する
 * 続く `\` と空白の字数 R，形式の綴りの長さの和 M に対し O(R + M)
 * @param Forms コード例の書式
 * @param Escapes 形式の記法が `\` でエスケープする綴り（通常コメントは空）
 * @param Head 前の字で終わる本文（空でない）
 * @param Tail 後の字で始まる本文（空でない，区切子は選んだ文字種の字とする）
 * @param CanSkipSpaces 単引用符の反対側の隣の字を，空白を跨いで読むか（空白整理）
 * @param IsReference 後の字が文字参照を表す字で読んだ物か（隣り合うと書かれた字の `&` に為る）
 * @return 離す２字なら `true`
 */
bool CommentNormalizer::ShouldStayApart(
	const Core::CodeExampleForms &Forms,
	const std::span<const std::string_view> Escapes,
	const std::string_view Head,
	const std::string_view Tail,
	const bool CanSkipSpaces,
	const bool IsReference
) {
	// 境の前後の字と其の位置
	const size_t Start = GetCharacterStart(Head, Head.size());
	size_t PriorEnd = Start, End = 0;
	char32_t Prior = 0, Next = 0;
	TextEdit::IsUtf8Decoded(Head, PriorEnd, Prior);
	TextEdit::IsUtf8Decoded(Tail, End, Next);
	// 奇数個の連続する `\` の最後の字と，クォート又は形式の記法がエスケープする字から成る，エスケープに変わる２字の返戻
	if(
		Prior == '\\' && (Head.size() - Head.find_last_not_of('\\') - 1) % 2 && (
			IsPairedQuotePoint(Next) || std::ranges::any_of(
				Escapes,
				[Written = IsReference ? std::string_view("&") : Tail](const std::string_view Escape) -> bool {
					// エスケープする綴りで始まるかの返戻
					return Written.starts_with(Escape);
				}
			)
		)
	) return true;
	// 単引用符と英数字で，単引用符の反対側の隣の字も英数字である物
	const auto IsApostrophe = [](const char32_t Point) -> bool {
		// アポストロフィに為り得る単引用符かの返戻
		return Point == '\'' || Point == 0X2019;
	};
	const auto IsAlnumBeyond = [CanSkipSpaces](const std::string_view Side, size_t At, const bool IsBefore) -> bool {
		while(CanSkipSpaces) {
			const size_t Width = IsBefore ? GetSpaceWidthBefore(Side, At) : GetRunSpaceWidth(Side, At);
			if(!Width) break;
			At = IsBefore ? At - Width : At + Width;
		}
		// 反対側の隣の字が英数字かの返戻
		return IsAlnumAt(Side, At, IsBefore);
	};
	// アポストロフィに変わる２字の返戻
	if(
		IsApostrophe(Prior) && IsAlphanumeric(Next) && IsAlnumBeyond(Head, Start, true) ||
		IsApostrophe(Next) && IsAlphanumeric(Prior) && IsAlnumBeyond(Tail, End, false)
	) return true;
	// ２字の境で分かれた，保持範囲の開始の綴りか（行内のタグは名前の後に空白か閉じが続く）
	const auto IsDivided = [Head, Tail](const std::string_view Opening, const bool IsTag) -> bool {
		for(size_t Size = 1; Size < Opening.size() + IsTag; ++Size) {
			if(!Head.ends_with(Opening.substr(0, Size)) || !Tail.starts_with(Opening.substr(Size))) continue;
			const std::string_view After = Tail.substr(Opening.size() - Size);
			// ２字の境で分かれた開始である事の返戻
			if(!IsTag || After.starts_with('}') || !After.empty() && std::isspace(static_cast<unsigned char>(After.front()))) return true;
		}
		// 開始の綴りを分けない事の返戻
		return false;
	};
	// 保持範囲の変わる２字かの返戻
	return std::ranges::any_of(
		Forms.InlineTags,
		[&IsDivided](const std::string_view Tag) -> bool {
			// 行内のタグの開始を分けるかの返戻
			return IsDivided(Tag, true);
		}
	) || std::ranges::any_of(
		Forms.MarkupSections,
		[&IsDivided](const std::pair<std::string_view, std::string_view> &Section) -> bool {
			// マークアップの領域の開始を分けるかの返戻
			return IsDivided(Section.first, false);
		}
	);
}

/**
 * 読点候補の判定関数
 * O(1)
 * @param Point 本文のコードポイント
 * @return 半角・全角のカンマ又は読点なら `true`
 */
bool CommentNormalizer::IsComma(const char32_t Point) {
	// 読点候補との一致の返戻
	return Point == ',' || Point == 0XFF0C || Point == 0X3001;
}

/**
 * 句点の字かの判定関数
 * O(1)
 * @param Point 判定するコードポイント
 * @return 半角の点・全角の句点 (`．`, `。`) なら `true`
 */
bool CommentNormalizer::IsPointChar(const char32_t Point) {
	// 句点の字かの返戻
	return Point == '.' || Point == 0XFF0E || Point == 0X3002;
}

/**
 * 行頭の区切子の除去で除く字かの判定関数（整形仕様 8.3.2）
 * O(1)
 * @param Point 判定するコードポイント
 * @return 疑問符・感嘆符・コロン・セミコロン・句点・読点と和文の句点・読点なら `true`
 */
bool CommentNormalizer::IsLeadingSeparator(const char32_t Point) {
	// 区切子の字かの返戻
	return IsComma(Point) || GetSeparatorMark(Point) || IsPointChar(Point);
}

/**
 * 正規化で除く区切子だけの論理行かの判定関数（整形仕様 8.3.2）
 * 空白以外の字が全て区切子の論理行は，行頭の区切子の除去で内容の無い行に為る
 * 半角の `.` の並びは，直後が空白・行末か全角の句点の時だけ句点とし，其れ以外は区切子としない
 * 論理行のバイト数 N に対し O(N + 1)
 * @param Line 論理行
 * @return 空白と区切子だけから成れば `true`（空の行を含む）
 */
bool CommentNormalizer::IsSeparatorsOnly(const std::string_view Line) {
	for(size_t Pos = 0; Pos < Line.size();) {
		if(const size_t Width = Line[Pos] == '\r' ? 1 : GetRunSpaceWidth(Line, Pos)) {
			Pos += Width;
			continue;
		}
		char32_t Point = 0;
		// 区切子でない字を含む事の返戻
		if(!TextEdit::IsUtf8Decoded(Line, Pos, Point) || !IsLeadingSeparator(Point)) return false;
		if(Point != '.') continue;
		Pos = std::min(Line.find_first_not_of('.', Pos), Line.size());
		size_t After = Pos;
		char32_t Follow = 0;
		// 句点としない半角の点を含む事の返戻
		if(
			Pos < Line.size() && Line[Pos] != '\r' && !GetRunSpaceWidth(Line, Pos) &&
			(!TextEdit::IsUtf8Decoded(Line, After, Follow) || !IsPointChar(Follow))
		) return false;
	}
	// 空白と区切子だけから成る事の返戻
	return true;
}

/**
 * 半角語との境界を持つ全角文字の判定関数
 * 矢印・ダッシュも規約の全角の字として含める
 * 区間数 R に対し O(log R)
 * @param Point 判定するコードポイント
 * @return 該当する文字なら `true`
 */
bool CommentNormalizer::IsFullWidthWord(const char32_t Point) {
	// 区切子・括弧類・連結記号でない全角の字かの返戻
	return IsFullWidth(Point) && !IsFullWidthMark(Point);
}

/**
 * 半角語の端に該当する文字の判定関数
 * O(1)
 * @param Point 判定するコードポイント
 * @return 該当する文字なら `true`
 */
bool CommentNormalizer::IsWordEdgeChar(const char32_t Point) {
	// 英数字・`_`・`+`・`#`・表音文字かの返戻
	return Point < 0X80 ?
	std::isalnum(static_cast<int>(Point)) || Point == '_' || Point == '+' || Point == '#' || IsHalfWidthQuantityMark(Point) :
	IsPhoneticLetter(Point) || IsHalfWidthQuantityMark(Point);
}

/**
 * 論理行の本文頭の取得関数
 * 行頭の空白と，ドキュメントの説明項目の見出（項目の記法と引数，其れ等に隙間無く付く記号と後ろの空白）を読み飛ばした位置を求める
 * 本文長 N と項目の見出の照合費用 Q に対し O(N + Q)
 * @param Rules 投影済の記法
 * @param Text 入力の論理行又は文区切後の論理行
 * @param Protected コード・値の保護標識
 * @param IsDoc ドキュメントの本文か
 * @return 本文頭の位置
 * @throws std::bad_alloc 項目の見出の照合に必要なメモリーを確保出来ない場合
 * @throws std::length_error 作業文字列の長さが上限を超える場合
 */
size_t CommentNormalizer::GetLeadingBodyStart(
	const Core::NotationRules &Rules,
	const std::string_view Text,
	const std::span<const unsigned char> Protected,
	const bool IsDoc
) {
	// 行頭の空白と説明項目の見出の読飛し
	size_t Head = SkipRunSpaces(Text, Protected, 0, Text.size());
	if(IsDoc) {
		const size_t Start = Core::DocCommentReader::GetDescriptionStart(Rules, Text.substr(Head));
		Head += Start;
		// 項目の記法・引数の名前に隙間無く付く記号（`@return:` の `:` 等）は其の記法の記号とし，其の後ろの空白と共に本文に含めない
		if(Start && IsIdentifierChar(Text[Head - 1])) while(Head < Text.size() && !Protected[Head] && !GetRunSpaceWidth(Text, Head)) {
			size_t Next = Head;
			char32_t Point = 0;
			if(!TextEdit::IsUtf8Decoded(Text, Next, Point) || !IsLeadingSeparator(Point)) break;
			Head = Next;
		}
		Head = SkipRunSpaces(Text, Protected, Head, Text.size());
	}
	// 本文頭の返戻
	return Head;
}

/**
 * 論理行の本文頭から除く区切子と空白の範囲の取得関数
 * 本文長 N と項目の見出の照合費用 Q に対し O(N + Q)
 * @param Rules 投影済の記法
 * @param Text 入力の論理行又は文区切後の論理行
 * @param Protected コード・値の保護標識
 * @param Roles 確定済の括弧・クォートの対応の役割（無ければ空）
 * @param IsDoc ドキュメントの本文か
 * @param IsReferenceChar 文字参照を表す字で読んだ本文の，参照を読んだ字の標識（参照を読まない本文は空）
 * @return 除去範囲（除かない場合は始まりと終わりが同じ）
 * @throws std::bad_alloc 項目の見出の照合に必要なメモリーを確保出来ない場合
 * @throws std::length_error 作業文字列の長さが上限を超える場合
 */
std::pair<size_t, size_t> CommentNormalizer::GetLeadingSeparators(
	const Core::NotationRules &Rules,
	const std::string_view Text,
	const std::span<const unsigned char> Protected,
	const std::span<const unsigned char> Roles,
	const bool IsDoc,
	const BoolView IsReferenceChar
) {
	// 列と空白に含めない保持範囲の字・文字参照か（整形仕様 8.3.2）
	const auto IsHeld = [&Protected, &IsReferenceChar](const size_t At) -> bool {
		// 保持範囲の字か参照を読んだ字かの返戻
		return Protected[At] || !IsReferenceChar.empty() && IsReferenceChar[At];
	};
	size_t Head = GetLeadingBodyStart(Rules, Text, Protected, IsDoc);
	const size_t Begin = Head;
	size_t End = Head;
	while(Head < Text.size() && !IsHeld(Head)) {
		if(const size_t Width = GetRunSpaceWidth(Text, Head)) {
			Head += Width;
			continue;
		}
		size_t Next = Head;
		char32_t Point = 0;
		if(!TextEdit::IsUtf8Decoded(Text, Next, Point) || !IsLeadingSeparator(Point)) break;
		// 半角の `.` の並びは，直後が空白・行末・閉じか右に全角の句点が続く時だけ句点として列に含める（整形仕様 8.3.2 の点列）
		if(Point == '.') {
			while(Next < Text.size() && Text[Next] == '.' && !IsHeld(Next)) ++Next;
			if(Next < Text.size()) {
				size_t After = Next;
				char32_t Follow = 0;
				TextEdit::IsUtf8Decoded(Text, After, Follow);
				if(IsDoc && Follow == '&') {
					// 形式が読む文字参照は表す字で判定する
					if(const std::optional<std::pair<size_t, std::string>> Ref = ReadCharacterReference(Rules, Text, Next)) {
						size_t RefPos = 0;
						TextEdit::IsUtf8Decoded(Ref->second, RefPos, Follow);
					}
				}
				const bool IsClosing = !Roles.empty() && Roles[Next] == 2;
				if(
					(IsHeld(Next) || Follow != 0XFF0E && Follow != 0X3002) && Follow != ' ' && Follow != '\t' && Follow != 0X3000 && !IsClosing
				) break;
			}
		}
		End = Head = Next;
	}
	// 区切子の無い頭の返戻
	if(End == Begin) return {Begin, Begin};
	// 項目の記法を除いた本文頭の前後の空白を含む除去範囲の返戻
	return {Begin, Head};
}

/**
 * 文境界での論理行の分割関数（整形仕様 8.3）
 * 文毎に論理行を分け，文末の句点を除く（疑問符・感嘆符は残す）
 * 記号の一部の頭で始まる最初の論理行から分けた行は，行記法では同じ頭を継ぐ
 * 本文の長さ N と境界で補うテキストの総長 S に対し O(N + S)
 * @param Rules 投影済の記法
 * @param Text 本文の論理行（破壊的に書き換えられる）
 * @param Boundaries 文境界の位置順の並び
 * @param StackHeads 原文の行末へ積んだ論理行の記号の位置
 * @param Roles 確定済の括弧・クォートの対応の役割
 * @param StackMarker 行末へ積んだ次の文の始まりのテキスト（行記法の記号と空白，囲みは空）
 * @param SymbolHead 最初の論理行が始まる記号の一部の頭（行記法で最初の論理行から分けた行も継ぐ，無ければ空）
 * @param IsDoc ドキュメントの本文か
 * @param Protected コードの保護標識（書換に合わせて更新される）
 * @param IsPlain 括弧類としない対応の無い半角の括弧の標識（書換に合わせて更新される）
 * @param OutputStackHeads 転写後の本文に残した積んだ記号の位置の格納先（不要なら `nullptr`）
 * @param Changes 文区切の前に決めた区切子の文字種の変更（原文の位置の昇順）
 * @param OutputChanges 転写後の本文に残した区切子の変更の格納先（不要なら `nullptr`）
 * @throws std::bad_alloc 描画する本文のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
 */
void CommentNormalizer::SplitSentences(
	const Core::NotationRules &Rules,
	std::string &Text,
	const std::span<const SentenceBoundary> Boundaries,
	const std::span<const size_t> StackHeads,
	const std::span<const unsigned char> Roles,
	const std::string_view StackMarker,
	const std::string_view SymbolHead,
	const bool IsDoc,
	std::vector<unsigned char> &Protected,
	std::vector<bool> &IsPlain,
	std::vector<size_t> *const OutputStackHeads,
	const std::span<const SeparatorChange> Changes,
	std::vector<SeparatorChange> *const OutputChanges
) {
	// 文区切後の論理行の頭で除く範囲の確定（整形仕様 8.3.2）
	// 本文が空の論理行（除去で空に為った物を含む）は，其の前の積んだ記号（出力の物理行の最初の物なら，本文を残す次の積んだ論理行の記号）と共に除く
	std::vector<bool> IsLeading(Text.size());
	// 読んで居る論理行の前の積んだ記号の位置（入力の物理行の最初の物と，文区切で分けた物は `npos`）
	size_t BoundaryAt = 0, StackAt = 0, Marker = std::string_view::npos, PhysicalEnd = std::min(Text.find('\n'), Text.size());
	bool HasKept = false; // 出力の同じ物理行で前に本文を残した論理行の有無
	for(size_t Begin = GetSymbolBodyStart(Rules, StackMarker, Text, 0); Begin < Text.size() || Marker != std::string_view::npos;) {
		while(BoundaryAt < Boundaries.size() && (!Boundaries[BoundaryAt].IsSplit || Boundaries[BoundaryAt].Next <= Begin)) ++BoundaryAt;
		while(StackAt < StackHeads.size() && StackHeads[StackAt] < Begin) ++StackAt;
		const size_t SplitEnd = BoundaryAt < Boundaries.size() ? Boundaries[BoundaryAt].Next : Text.size();
		const size_t StackEnd = StackAt < StackHeads.size() ? StackHeads[StackAt] : Text.size();
		const size_t End = std::min({PhysicalEnd, SplitEnd, StackEnd});
		const std::pair<size_t, size_t> Range = GetLeadingSeparators(
			Rules,
			std::string_view(Text).substr(Begin, End - Begin),
			std::span<const unsigned char>(Protected).subspan(Begin, End - Begin),
			Roles.empty() ? Roles : Roles.subspan(Begin, End - Begin),
			IsDoc
		);
		std::fill(IsLeading.begin() + Begin + Range.first, IsLeading.begin() + Begin + Range.second, true);
		// 除去の後に空白でない字が残る位置
		size_t Content = SkipRunSpaces(Text, {}, Begin, Begin + Range.first);
		if(Content == Begin + Range.first) Content = SkipRunSpaces(Text, {}, Begin + Range.second, End);
		// 論理行の終わりでの，空の本文と記号の除去（入力の記号を保つ記法の行は空のコメント行でなく，記号も除かない，整形仕様 8.3.2，8.5.2）
		const bool HasKeptSymbol = Marker != std::string_view::npos && Core::CommentRepository::IsKeptNotation(
			Rules,
			Core::CommentRepository::NotationOf(Rules, std::string_view(Text).substr(Marker), false)
		);
		const bool HasContent = Content < End || HasKeptSymbol;
		if(!HasContent) std::fill(IsLeading.begin() + Begin, IsLeading.begin() + End, true);
		if(Marker != std::string_view::npos && !HasKeptSymbol && !(HasContent && HasKept)) {
			std::fill(IsLeading.begin() + Marker, IsLeading.begin() + Begin, true);
		}
		if(End == StackEnd && StackEnd < PhysicalEnd) {
			// 記号の後の空白は記号との区切の半角スペース１つだけを残す（整形仕様 8.5.2）
			const size_t MarkerEnd = End + GetStackedMarkerSize(Rules, StackMarker, std::string_view(Text).substr(End));
			HasKept = HasKept || HasContent;
			Marker = End;
			Begin = SkipRunSpaces(Text, Protected, MarkerEnd, PhysicalEnd);
			std::fill(IsLeading.begin() + MarkerEnd, IsLeading.begin() + Begin, true);
			++StackAt;
		} else {
			// 文区切と入力の改行の後は，出力の新たな物理行とする
			HasKept = false;
			Marker = std::string_view::npos;
			Begin = End;
			if(End == PhysicalEnd && ++Begin < Text.size()) {
				PhysicalEnd = std::min(Text.find('\n', Begin), Text.size());
				Begin = GetSymbolBodyStart(Rules, StackMarker, Text, Begin);
			}
		}
	}
	std::string Output;
	std::vector<unsigned char> OutputProtected;
	std::vector<bool> IsOutputPlain;
	Output.reserve(Text.size());
	OutputProtected.reserve(Text.size());
	IsOutputPlain.reserve(Text.size());
	// 転写の位置と，次に移す積んだ記号・区切子の変更の添字
	size_t Copied = 0, OutputLine = 0, HeadAt = 0, ChangeAt = 0;
	if(OutputStackHeads) OutputStackHeads->clear();
	if(OutputChanges) OutputChanges->clear();
	// 除去で空に為った論理行（記号の一部の頭だけが残る物を含む）の即時除去
	const auto FinishLine = [&](const bool HasBreak) -> void {
		if(SkipRunSpaces(Output, {}, GetSymbolBodyStart(Rules, StackMarker, Output, OutputLine), Output.size()) == Output.size()) {
			Output.resize(OutputLine);
			OutputProtected.resize(OutputLine);
			IsOutputPlain.resize(OutputLine);
		} else if(HasBreak) {
			Output += '\n';
			OutputProtected.push_back(0);
			IsOutputPlain.push_back(false);
		}
		OutputLine = Output.size();
		// 終了
		return;
	};
	// 除いた句点の位置と積んだ記号の前の空白と，分けた論理行の頭の追記
	const auto Insert = [&](const std::string_view Added) -> void {
		// 追加テキストと標識の追記
		Output += Added;
		OutputProtected.resize(Output.size(), 0);
		IsOutputPlain.resize(Output.size());
		// 終了
		return;
	};
	// 原文と標識の同時転写
	const auto Copy = [&](const size_t To) -> void {
		// 原文と標識の転写
		while(Copied < To) {
			if(IsLeading[Copied]) {
				++Copied;
				continue;
			}
			if(Text[Copied] == '\n') {
				FinishLine(true);
				++Copied;
				continue;
			}
			// 残した積んだ記号の前の区切の空白（文末記号の直後の物は補う）と，転写後の位置の記録（位置は昇順）
			while(HeadAt < StackHeads.size() && StackHeads[HeadAt] < Copied) ++HeadAt;
			if(HeadAt < StackHeads.size() && StackHeads[HeadAt] == Copied) {
				if(Output.size() > OutputLine && !GetSpaceWidthBefore(Output, Output.size())) Insert(" ");
				if(OutputStackHeads) OutputStackHeads->push_back(Output.size());
			}
			// 残した区切子の変更の転写後の位置の記録（保持範囲へ入った字は変えない，位置は昇順）
			while(ChangeAt < Changes.size() && Changes[ChangeAt].Pos < Copied) ++ChangeAt;
			if(
				OutputChanges && ChangeAt < Changes.size() && Changes[ChangeAt].Pos == Copied &&
				(!Protected[Copied] || Protected[Copied] == ReferenceMark)
			) {
				OutputChanges->push_back(Changes[ChangeAt]);
				OutputChanges->back().Pos = Output.size();
			}
			Output += Text[Copied];
			// 記号の名指しの字は区切子としない（整形仕様 8.3.2）
			OutputProtected.push_back(!Protected[Copied] && !Roles.empty() && Roles[Copied] == 3 ? KeptMark : Protected[Copied]);
			IsOutputPlain.push_back(IsPlain[Copied]);
			++Copied;
		}
		// 終了
		return;
	};
	for(const SentenceBoundary &Boundary : Boundaries) {
		// 非句点の点だけを保護し，直後の密着を保ちながら其の次の文字との空白は通常通り整理する（番号・数値に含まれる点は其の前の空白も補わない）
		if(Boundary.IsAttached) Protected[Boundary.Pos] = Boundary.IsNumber ? NumberPoint : AttachedPoint;
		Copy(Boundary.Pos);
		// 行頭の除去で除く記号は除去の範囲だけを除き，記号の中の文字参照（表す字で読んだ空白等）はコピーする（整形仕様 8.3.2）
		if(!IsLeading[Boundary.Pos] && Boundary.IsRemoved) {
			Copied = Boundary.MarkEnd;
			// 纏めて１つとする次の除く句点迄の空白（文字参照を除く）の除去
			if(Boundary.HasNextPeriod) while(Copied < Boundary.Next && !Protected[Copied]) ++Copied;
			if(Boundary.IsSpace) Insert(" ");
		}
		Copy(Boundary.RunEnd);
		if(Boundary.IsSplit && Boundary.Next < Boundary.LineEnd) {
			FinishLine(true);
			if(!Boundary.LineBegin && !SymbolHead.empty()) {
				Insert(SymbolHead);
				Insert(" ");
			}
			Copied = Boundary.Next;
		}
	}
	Copy(Text.size());
	FinishLine(false);
	Text = std::move(Output);
	Protected = std::move(OutputProtected);
	IsPlain = std::move(IsOutputPlain);
	// 終了
	return;
}

/**
 * 囲みのコード例の区切と中の行の読取関数（整形仕様 8.3.2，8.4）
 * 開いた区切と同じ字が同じ数以上続き，後ろに空白だけが在る行で閉じる
 * 行の長さ N に対し O(N)
 * @param Fence 開いて居る囲みのコード例の区切（行毎に更新される）
 * @param Line 行頭の空白の後の論理行
 * @param CanOpen 囲みのコード例を読む本文か
 * @return 囲みのコード例の行（開き・中・閉じ）なら `true`
 */
bool CommentNormalizer::ReadFenceLine(FenceState &Fence, const std::string_view Line, const bool CanOpen) {
	// 行頭の区切の字の連なりの長さ
	size_t Run = 0;
	if(!Line.empty() && (Line.front() == '`' || Line.front() == '~')) while(Run < Line.size() && Line[Run] == Line.front()) ++Run;
	if(Fence.Len) {
		// 閉区切の行（区切の字の連続を持つ行だけを読み，空行の字を読まない）
		if(Run >= Fence.Len && Line.front() == Fence.Mark && Line.find_first_not_of(" \t", Run) == std::string_view::npos) Fence = {};
		// 囲みの中の行である事の返戻
		return true;
	}
	// 開区切の行でない事の返戻
	if(!CanOpen || Run < 3 || Line.front() == '`' && Line.find('`', Run) != std::string_view::npos) return false;
	Fence = {Run, static_cast<unsigned char>(Line.front())};
	// 開区切の行である事の返戻
	return true;
}

/**
 * 半角の括弧の字かの判定関数（整形仕様 8.3）
 * O(1)
 * @param Char 判定する字
 * @return `(`, `)`, `[`, `]`, `{`, `}` なら `true`
 */
bool CommentNormalizer::IsHalfWidthBracket(const char Char) {
	// 半角の括弧かの返戻
	return std::string_view("()[]{}").find(Char) != std::string_view::npos;
}

/**
 * 括弧類としない対応の無い半角の括弧の標識の取得関数（整形仕様 8.3）
 * 半角の括弧の内側は対応する閉括弧迄と定められて居る為，対応の単位で対応しなかった半角の括弧の位置を標識とする
 * 文字参照の綴りは，表す字を読む前の候補として対応しなかった位置を標識とする
 * 本文のバイト数 N に対し O(N + 1)
 * @param Text 本文
 * @param Roles 本文の位置毎の対応の役割
 * @param Protected コードの保護標識
 * @return 本文と同じ長さの標識
 * @throws std::bad_alloc 標識のメモリーを確保出来ない場合
 * @throws std::length_error 標識の要素数が格納先の上限を超える場合
 */
std::vector<bool> CommentNormalizer::GetPlainMarks(
	const std::string_view Text,
	const std::span<const unsigned char> Roles,
	const std::span<const unsigned char> Protected
) {
	// 本文の位置毎の標識
	std::vector<bool> IsPlain(Text.size());
	for(size_t Pos = 0; Pos < Text.size(); ++Pos) {
		IsPlain[Pos] = !Roles[Pos] && (Protected[Pos] == ReferenceMark || !Protected[Pos] && IsHalfWidthBracket(Text[Pos]));
	}
	// 括弧類としない字の標識の返戻
	return IsPlain;
}

/**
 * 点列の後ろの区切子の判定関数
 * 点列の直後から最初の句点又は区切子の連なりの終わり迄が，疑問符・感嘆符と空白だけで，疑問符・感嘆符を含むかを判定する
 * 読む範囲の長さ N に対し O(N)，記録済の位置は O(1)
 * @param Text 読む本文
 * @param Protected 保持範囲
 * @param End 点列の終わり
 * @param Known 点列の後ろの判定の記録（０は未読，１は偽，２は真とし，空なら作る）
 * @return 疑問符・感嘆符だけが続くなら `true`
 * @throws std::bad_alloc 判定の記録のメモリーを確保出来ない場合
 */
bool CommentNormalizer::IsMarkAfterPoints(
	const std::string_view Text,
	const std::span<const unsigned char> Protected,
	const size_t End,
	std::vector<unsigned char> &Known
) {
	if(Known.empty()) Known.assign(Text.size() + 1, 0);
	// 記録済の判定の返戻
	if(Known[End]) return Known[End] == 2;
	bool HasMark = false;
	for(size_t At = End; At < Text.size() && !IsHeldMark(Protected[At]);) {
		if(const size_t Width = GetRunSpaceWidth(Text, At)) {
			At += Width;
			continue;
		}
		char32_t Point = 0;
		// 句点・区切子の連なりの終わりで読み終える
		if(!TextEdit::IsUtf8Decoded(Text, At, Point) || !IsComma(Point) && !GetSeparatorMark(Point)) break;
		if(Point != '?' && Point != '!' && Point != 0XFF1F && Point != 0XFF01) {
			Known[End] = 1;
			// 疑問符・感嘆符でない区切子が続く事の返戻
			return false;
		}
		HasMark = true;
	}
	Known[End] = HasMark ? 2 : 1;
	// 疑問符・感嘆符が続くかの返戻
	return HasMark;
}

/**
 * 区切子の後ろの字の読取関数（整形仕様 8.3.2）
 * 隙間無く又は空白を挟んで続く除く句点は，間の空白と共に纏めて除く為，其の後ろの字の位置と字を求める
 * 読み飛ばす字数 N に対し O(N)
 * @param Text 読む本文
 * @param Protected 本文の保持範囲
 * @param Periods 文区切の前の本文で除く句点の標識（文区切の後の本文は空）
 * @param Roles 確定済の括弧・クォートの役割
 * @param Start 読み始める位置
 * @return 句点除去の後の本文で `Start` に続く字の位置と字（末尾は `Text.size()` と０，コードの保持範囲の字・対応の無い半角の括弧・閉じでない半角のクォートは半角の語の字，前へ空白を補わない不透明なバイトを含む範囲の字は空白）
 */
std::pair<size_t, char32_t> CommentNormalizer::ReadSeparatorFollow(
	const std::string_view Text,
	const std::span<const unsigned char> Protected,
	const std::span<const unsigned char> Periods,
	const std::span<const unsigned char> Roles,
	const size_t Start
) {
	size_t End = Start;
	for(size_t At = Start; !Periods.empty() && At < Text.size() && !Protected[At];) {
		if(Periods[At]) End = ++At;
		else {
			// 句点の後ろの空白は，次の除く句点が続く時だけ除く
			const size_t Width = End > Start ? GetRunSpaceWidth(Text, At) : 0;
			if(!Width) break;
			At += Width;
		}
	}
	char32_t Point = 0;
	if(size_t At = End; At < Text.size()) {
		TextEdit::IsUtf8Decoded(Text, At, Point);
		// 半角のクォートは語・括弧類でなく，閉じでない物の前は規約の半角の区切子の後ろの空白を補う（整形仕様 8.3.3）
		if(
			Protected[End] & CodeMarks ||
			!Protected[End] && !Roles.empty() && (!Roles[End] && IsHalfWidthBracket(Text[End]) || Roles[End] != 2 && IsQuotePoint(Point))
		) Point = U'x';
		else if(Protected[End] == OpaqueMark) Point = U' ';
	}
	// 除く句点の後ろの字の位置と字の返戻
	return {End, Point};
}

/**
 * 空白を挟む区切子の連なりの読取関数
 * 連なりの長さ N に対し O(N)
 * @param Text 読む本文
 * @param Protected 本文の保持範囲
 * @param Periods 文区切の前の本文で除く句点の標識（後ろに文境界を置かない句点（１）は除いた後の字で読む，文区切の後の本文は空）
 * @param Roles 確定済の括弧・クォートの役割
 * @param Start 最初の区切子の位置
 * @return 連なりの範囲と直後の字
 */
CommentNormalizer::SeparatorRun CommentNormalizer::ReadSeparatorRun(
	const std::string_view Text,
	const std::span<const unsigned char> Protected,
	const std::span<const unsigned char> Periods,
	const std::span<const unsigned char> Roles,
	const size_t Start
) {
	// 除く句点のバイトか（連なりは句点除去の後の字で読み，連なりの中の句点の後ろの文境界で切らない）
	const auto IsRemoved = [&Periods](const size_t At) -> bool {
		// 除く句点のバイトかの返戻
		return !Periods.empty() && Periods[At];
	};
	// 連なりの結果と，読んで居る字と其の直後の位置
	SeparatorRun Run;
	char32_t Char = 0;
	size_t After = Start;
	TextEdit::IsUtf8Decoded(Text, After, Char);
	bool IsRunning = true;
	while(IsRunning) {
		Run.HasWide = Run.HasWide || Char > 0X7F;
		size_t Candidate = After;
		while(Candidate < Text.size() && !Protected[Candidate]) {
			const size_t Width = IsRemoved(Candidate) ? 1 : GetRunSpaceWidth(Text, Candidate);
			if(!Width) break;
			Candidate += Width;
		}
		size_t CandidateEnd = Candidate;
		char32_t Next = 0;
		if(Candidate < Text.size()) TextEdit::IsUtf8Decoded(Text, CandidateEnd, Next);
		IsRunning = Candidate < Text.size() && !IsHeldMark(Protected[Candidate]) && (IsComma(Next) || GetSeparatorMark(Next));
		if(IsRunning) {
			After = CandidateEnd;
			Char = Next;
		}
	}
	Run.End = After;
	const auto [Follow, Point] = ReadSeparatorFollow(Text, Protected, Periods, Roles, Run.End);
	// 後ろの字の無い連なりの返戻
	if(Follow == Text.size()) return Run;
	Run.Follow = Point;
	Run.IsBeforeWord = std::isalnum(static_cast<unsigned char>(Text[Follow])) || Text[Follow] == '_';
	// 連なりの返戻
	return Run;
}

/**
 * 半角の区切子の後ろへ空白を補う字かの判定関数（括弧・区切子・閉じのクォートとは空白を挟まない，句点は除く為に残る点は区切子でない）
 * O(log R)（固定した区間数 R）
 * @param Next 区切子の後ろの字
 * @return 空白を補う字なら `true`
 */
bool CommentNormalizer::IsSpacedAfterHalfSeparator(const char32_t Next) {
	// 語・数量・残る句点の字・全角の記号でない字かの返戻
	return Next < 0X80 && !std::isspace(static_cast<unsigned char>(Next)) &&
	std::string_view("()[]{}<>,:;!?\"'").find(static_cast<char>(Next)) == std::string_view::npos || IsPhoneticLetter(Next) ||
	IsHalfWidthQuantityMark(Next) || IsPointChar(Next) || Next > 0X7F && IsFullWidth(Next) && !IsFullWidthMark(Next);
}

/**
 * 同じ本文世代の UTF-8 と区切子の候補の共通走査関数
 * 本文のバイト数 B に対し O(B)，追加メモリー O(1)
 * @param Text 正規化前の本文
 * @return UTF-8 の成立と区切子の候補の有無
 */
CommentNormalizer::BodyFacts CommentNormalizer::GetBodyFacts(const std::string_view Text) {
	// 本文の UTF-8 と区切子の候補の走査
	BodyFacts Facts;
	for(size_t Pos = 0; Pos < Text.size();) {
		char32_t Point = 0;
		if(!TextEdit::IsUtf8Decoded(Text, Pos, Point)) {
			Facts.IsValidUtf8 = false;
			// 不正な並びを含む本文の事実の返戻
			return Facts;
		}
		Facts.HasSeparators = Facts.HasSeparators || IsComma(Point) || GetSeparatorMark(Point);
	}
	// 同じ本文世代を１度だけ読んだ事実の返戻
	return Facts;
}

/**
 * 区切子の文字種の決定関数（整形仕様 8.3）
 * 読点は列挙全体の文字種，其の他の区切子は前の一区切（前の区切子・行頭・開括弧の内側から，閉じた括弧の中の区切子と，読点が２つ以上続いて列挙と決まった読点・読点が１つで半角の字に決まる読点は一区切を区切らない）の文字種で選ぶ
 * 文境界の判定と区切子の正規化が同じ一区切の決方を使う為の，唯一の一区切の走査
 * 本文長 N，タグと仮引数名のマーカーと積む記号の長さの和 K と，連なりの在る論理行の項目の見出の照合費用の和 Q に対し O(N(K + 1) + Q)
 * @param Rules 投影済のドキュメント記法と名前・型の書式
 * @param DocRules 行頭の区切子の除去で読み飛ばす説明項目の見出の記法（ドキュメントでなければ `nullptr`）
 * @param Text UTF-8 を確認済の本文
 * @param StackMarker 行末へ積んだ次の文の始まりのテキスト（論理行の区切として読む，積まない本文は空）
 * @param EnclosedHeads 括弧・クォートの中に在り，論理行の区切でなく本文の字とする記号の位置（昇順）
 * @param Protected 同じ本文世代のコードの保護標識
 * @param Periods 文の分割の前の本文で除く句点と，除かない句点の後ろで文を改める空白の標識（字は読まず，文を改める物の最初のバイトは改行と同じく読む，分割の後の本文は空）
 * @param Roles 確定済の括弧・クォートの対応の役割（無ければ空）
 * @param Runs 連なり毎の範囲と文字種の決定を本文の順に積む格納先（記さない場合は `nullptr`）
 * @param IsReferenceChar 文字参照を表す字で読んだ本文の，参照を読んだ字の標識（参照を読まない本文は空）
 * @param CanWiden 出力のエンコーディングが全角の区切子を表せるか（表せなければ区切子を全角へ変えない，整形仕様 5.1.1）
 * @return 文字種を変える区切子の原文位置の昇順の並び
 * @throws std::bad_alloc 読点と作業表のメモリーを確保出来ない場合
 * @throws std::length_error 作業表の要素数が格納先の上限を超える場合
 */
std::vector<CommentNormalizer::SeparatorChange> CommentNormalizer::FindSeparatorChanges(
	const Core::NotationRules &Rules,
	const Core::NotationRules *const DocRules,
	const std::string_view Text,
	const std::string_view StackMarker,
	const std::span<const size_t> EnclosedHeads,
	const std::span<const unsigned char> Protected,
	const std::span<const unsigned char> Periods,
	const std::span<const unsigned char> Roles,
	std::vector<SeparatorDecision> *const Runs,
	const BoolView IsReferenceChar,
	const bool CanWiden
) {
	// 記号の名指しの字か（区切子とせず，連なりに含めず，語も区切らない，整形仕様 8.3.2）
	const auto IsNamed = [&Roles](const size_t At) -> bool {
		// 対応で記した名指しの字かの返戻
		return !Roles.empty() && Roles[At] == 3;
	};
	// 語を区切らずに其の範囲の字で読む保持範囲の字か（不透明なバイトを含む範囲の字は，本文の字と同じく字毎に幅と区切子を読み，字を変えない事だけが違う，整形仕様 5.1.1）
	const auto IsHeld = [&Protected](const size_t At) -> bool {
		// 不透明なバイトを含む範囲の外の保護した字かの返戻
		return IsHeldMark(Protected[At]);
	};
	// 全角のクォート（アポストロフィとした `’` を除く）か（空白整理の括弧類で，語に含めない，整形仕様 8.3.3）
	const auto IsQuoteBracket = [&Roles](const char32_t Point, const size_t At) -> bool {
		// 対応の有無に依らない全角のクォートと，対応で開閉と記した右単引用符かの返戻
		return Point == 0X2018 || Point == 0X201C || Point == 0X201D ||
		Point == 0X2019 && !Roles.empty() && (Roles[At] == 1 || Roles[At] == 2);
	};
	enum class HeaderTokenKind : uint8_t {None, Param, Type}; // ドキュメントの名前・型のトークンの役割
	HeaderTokenKind Header = HeaderTokenKind::None; // 変換しない次のドキュメントトークンの役割
	// 読点だけの連なり（決めた区切子の列の添字）
	struct CommaRun {
		size_t First; // 最初の読点
		size_t Last; // 最後の読点
	};
	std::vector<SeparatorChange> Changes;
	std::vector<CommaRun> Enumeration;
	// ドキュメント化タグの走査状態と，前の区切子からの一区切・確定前の読点の並びの最後の読点迄の一区切が記法でない全角の字を含むか（語を列挙する読点は一区切を区切らない），論理行で区切子を読んだか，仮引数の項目を箇条で書く形式 (Rust, Swift) で其の行が説明項目の箇条か（行の最初のコロンは項目の記法）と，仮引数の一覧の節の中か（整形仕様 8.4.1）
	bool IsTagHead = false, HasWideSegment = false, HasWideListSegment = false, HasLineSeparator = false, IsItemLine = false;
	bool IsInItemList = false;
	// 最後に照会した位置から次の改行迄に読む本文の行の終わり
	size_t PhysicalEnd = std::min(Text.find('\n'), Text.size());
	// 本文の行の終わりを，照会する位置が其の行を越えた時だけ探し直す（位置は本文の順に照会する）
	const auto GetPhysicalEnd = [&Text, &PhysicalEnd](const size_t At) -> size_t {
		if(PhysicalEnd < At) PhysicalEnd = std::min(Text.find('\n', At), Text.size());
		// 行の終わりの返戻
		return PhysicalEnd;
	};
	// 論理行の頭の読まない範囲（文区切の後の除く区切子と，例示の可否を示すマーカー）の終わりと，マーカーの後に続かない事を確かめた記号の列の終わり
	size_t LeadEnd = 0, Unmarked = 0;
	// 論理行の頭で，其の行が説明項目の箇条かを節の文脈で読む（コード片の行は項目としない）
	const auto ReadItemLine = [&](const size_t Head) -> void {
		const size_t LineEnd = GetPhysicalEnd(Head);
		if(
			const size_t End =
			GetBodyHeadEnd(Rules, {}, Text.substr(0, LineEnd), Protected.first(LineEnd), Head, DocRules != nullptr, &Unmarked);
			End != std::string_view::npos
		) LeadEnd = End;
		std::string_view Line = Text.substr(Head, LineEnd - Head);
		const size_t Lead = std::min(Line.find_first_not_of(" \t"), Line.size());
		Line.remove_prefix(Lead);
		IsItemLine = !Line.empty() && !Protected[Head + Lead] && Core::DocCommentReader::IsListItemLine(Rules, Line, IsInItemList);
		// 終了
		return;
	};
	// 句点の残りと空白，行頭から除く区切子を過ぎた位置で次の論理行を読む（整形仕様 8.3.2）
	const auto ReadNextLine = [&](size_t Next) -> void {
		// 空白はスペース・タブ・全角スペース（整形仕様 8.3.2）
		while(Next < Text.size()) {
			const size_t Width = !Periods.empty() && Periods[Next] == 1 ? 1 : GetRunSpaceWidth(Text, Next);
			if(!Width) break;
			Next += Width;
		}
		// 文区切の後の論理行の頭の区切子（行頭の区切子の除去で除く物）は，其の後の形で読む為に読まない（整形仕様 8.3.2）
		const size_t LineEnd = GetPhysicalEnd(Next);
		if(Next < LineEnd) {
			const std::pair<size_t, size_t> Lead = GetLeadingSeparators(
				Rules,
				Text.substr(Next, LineEnd - Next),
				Protected.subspan(Next, LineEnd - Next),
				Roles.empty() ? Roles : Roles.subspan(Next, LineEnd - Next),
				false,
				IsReferenceChar.empty() ? IsReferenceChar : BoolView(IsReferenceChar.begin() + Next, IsReferenceChar.begin() + LineEnd)
			);
			if(Lead.first < Lead.second && Next + Lead.second < LineEnd) Next += Lead.second;
		}
		LeadEnd = Next;
		ReadItemLine(Next);
		// 終了
		return;
	};
	ReadItemLine(0);
	// 連続した区切子（間に字を挟まない区切子の並び）の終わり・直後の字
	size_t RunEnd = 0;
	char32_t RunFollow = 0;
	// 連なり全体で１度だけ決める区切子か・文字種・読点だけか
	bool IsRunSeparator = false, IsRunWide = false, IsCommaRun = false;
	// 一区切を区切らない語を列挙する読点か（区切子とした読点だけの連なりが２つ以上続く読点の並び）
	const auto IsJoiningComma = [&] -> bool {
		// 語を繋ぐ列挙の読点かの返戻
		return Enumeration.size() > 1;
	};
	// 半角の儘の連なりの最後の字の後ろへ空白を補うか（区切子の前の空白は空白の正規化が除く）
	const auto IsHalfSpacing = [&](const size_t AtEnd) -> bool {
		// 後ろの空白を補う字かの返戻
		return !IsRunWide && AtEnd == RunEnd && IsSpacedAfterHalfSeparator(RunFollow);
	};
	// 連続した区切子を１つの区切子として，区切子かと文字種を前の一区切で決める（連なりの字数 R に対し O(R)）
	const auto ReadRun = [&](const size_t Start) -> void {
		const SeparatorRun Run = ReadSeparatorRun(Text, Protected, Periods, Roles, Start);
		RunEnd = Run.End;
		RunFollow = Run.Follow;
		// 読点だけの連なり（字数は連なりの字数に比例）は，読点の並びの前の連なりで一区切を区切らずに読む
		// 文を改める句点より後ろの字は分割で次の論理行へ移る為，読点だけかは文区切の後の同じ論理行に残る其の前の字で読む（整形仕様 8.3.2）
		IsCommaRun = true;
		for(size_t At = Start; At < Run.End && IsCommaRun;) {
			const size_t Begin = At;
			if(!Periods.empty() && Periods[Begin] > 1) break;
			char32_t Point = 0;
			if(!TextEdit::IsUtf8Decoded(Text, At, Point)) At = Begin + 1;
			IsCommaRun = IsComma(Point) || GetRunSpaceWidth(Text, Begin) || !Periods.empty() && Periods[Begin];
		}
		IsRunWide = CanWiden && (HasWideSegment || HasWideListSegment && (IsJoiningComma() || IsCommaRun && !Enumeration.empty()));
		// 同じ論理行で空白を挟んで連なりの前に在る除く句点（連なりの字，文を改める句点は前の論理行の字，字数は連なりの字数に比例）
		bool HasPeriod = false;
		for(size_t At = Start; !Periods.empty() && At;) {
			const size_t Prior = GetCharacterStart(Text, At);
			if(Protected[Prior] || Periods[Prior] > 1 || !Periods[Prior] && !GetRunSpaceWidth(Text, Prior)) break;
			HasPeriod = HasPeriod || Periods[Prior];
			At = Prior;
		}
		// 連なりの中で除く句点も連なりの句点とする（字数は連なりの字数に比例）
		for(size_t At = Start; !Periods.empty() && !HasPeriod && At < Run.End; ++At) HasPeriod = Periods[At];
		// 連なりの後ろに空白を挟んで隙間無く続く除く句点も連なりの句点とする（整形仕様 8.3.2 の「句点として連なりに入れ」，字数は空白と句点の字数に比例）
		for(size_t At = Run.End; !Periods.empty() && !HasPeriod && At < Text.size() && !Protected[At];) {
			HasPeriod = Periods[At];
			const size_t Width = GetRunSpaceWidth(Text, At);
			if(!Width) break;
			At += Width;
		}
		// 句点と全角の字を含まない半角の儘の連なりの後ろに半角の語の字が隙間無く続く形 (`key:value`, `a;b`) は，コードのトークンと同じく区切子としない
		IsRunSeparator = Run.HasWide || HasPeriod || IsRunWide || !Run.IsBeforeWord;
		if(Runs) Runs->push_back({Start, RunEnd, !IsRunSeparator ? RunKind::Kept : IsRunWide ? RunKind::Wide : RunKind::Half});
		// 終了
		return;
	};
	// 同じ論理行で閉じた括弧の対の他端（開きの始まりには閉じの終わり，閉じの始まりには開きの始まり，対でなければ最大値）と，内側の範囲で決めた後の字に全角の字が在るか，各位置の論理行の番号（最初の括弧を閉じる時に作り，閉じる毎に子の括弧を読み飛ばして１度だけ決める）
	std::vector<size_t> GroupOther, LineOf;
	std::vector<bool> IsGroupWide;
	// 範囲の字（区切子は決めた文字種の字とし，除く句点は数えず，閉じた子の括弧は決めた結果で読む）に全角の字が在るか（決めた区切子は位置の順に並ぶ為，子を除く範囲の長さ R と区切子の数 C に対し O(R + log C)）
	const auto HasWideCharacter =
	[&Text, &Protected, &Periods, &Changes, &GroupOther, &IsGroupWide](const size_t Begin, const size_t End) -> bool {
		std::vector<SeparatorChange>::iterator Change = std::ranges::lower_bound(Changes, Begin, {}, &SeparatorChange::Pos);
		for(size_t Pos = Begin; Pos < End;) {
			if(Pos != Begin && !GroupOther.empty() && GroupOther[Pos] != std::numeric_limits<size_t>::max() && GroupOther[Pos] > Pos) {
				// 全角の字を含む子の括弧の返戻
				if(IsGroupWide[Pos]) return true;
				Pos = GroupOther[Pos];
				Change = std::ranges::lower_bound(Change, Changes.end(), Pos, {}, &SeparatorChange::Pos);
				continue;
			}
			char32_t Point = 0;
			const size_t Start = Pos;
			if(!TextEdit::IsUtf8Decoded(Text, Pos, Point)) Pos = Start + 1;
			// コードの保持範囲の字は半角とする（整形仕様 8.3.2）
			if(!Periods.empty() && Periods[Start] || Protected[Start] & CodeMarks) continue;
			while(Change != Changes.end() && Change->Pos < Start) ++Change;
			// 全角の字を含む範囲である事の返戻
			if(Change != Changes.end() && Change->Pos == Start && !Change->IsKept ? Change->IsWide : IsFullWidth(Point)) return true;
		}
		// 半角の字だけの範囲である事の返戻
		return false;
	};
	// 閉じた括弧の開き（`IsClosing` が偽）又は閉じの字の位置から，対の他端の位置（開きの始まり又は閉じの終わり，閉じた括弧の字でなければ `At`）
	const auto FindPairEnd = [&GroupOther](const size_t At, const bool IsClosing) -> size_t {
		// 閉じた括弧の字でない位置の返戻
		if(GroupOther.empty() || GroupOther[At] == std::numeric_limits<size_t>::max() || GroupOther[At] < At != IsClosing) return At;
		// 対の他端の返戻
		return GroupOther[At];
	};
	// 空白と，語の字に数えない字（後ろで論理行を分けずに除く句点・半角のクォート）の幅（無ければ０）
	const auto GetGapWidth = [&Text, &Protected, &Periods](const size_t At, const bool IsBefore) -> size_t {
		// 本文の端の返戻
		if(At == (IsBefore ? 0 : Text.size())) return 0;
		const size_t Begin = IsBefore ? GetCharacterStart(Text, At) : At;
		// 文を改める位置の返戻
		if(!Periods.empty() && Periods[Begin] > 1) return 0;
		// 除く句点・半角のクォートの幅の返戻
		if(!Periods.empty() && Periods[Begin] == 1 || !Protected[Begin] && IsQuotePoint(static_cast<unsigned char>(Text[Begin]))) {
			return GetCharacterEnd(Text, Begin) - Begin;
		}
		// 空白の幅の返戻
		return IsBefore ? GetSpaceWidthBefore(Text, At) : GetRunSpaceWidth(Text, At);
	};
	// 読点の前又は後ろの語に全角の字が在るか（語は空白と半角・全角の境で区切り，保持範囲の中では区切らず，同じ論理行で対応した括弧は開きから閉じ迄を内側の範囲で決めた後の字と共に空白を挟んでも直前の語と共に１つの語とし，区切子と外側の括弧で終え，各語を前後の読点から高々２度読む）
	const auto IsWideNeighbor = [&](size_t At, const bool IsBefore) -> bool {
		bool IsWide = false, HasChar = false, IsCharWide = false, IsJoined = false;
		while(const size_t Width = GetGapWidth(At, IsBefore)) At = IsBefore ? At - Width : At + Width;
		while(IsBefore ? At && Text[At - 1] != '\n' : At < Text.size() && Text[At] != '\n') {
			// 除く句点と半角のクォートは語の字に数えず語の境ともせず，文を改める位置で語を終える（整形仕様 8.3.2，8.3.3）
			if(!Periods.empty() && Periods[IsBefore ? GetCharacterStart(Text, At) : At] > 1) break;
			// 空白を挟む括弧は前の語と共に１つの語とする
			if(IsBefore ? GetSpaceWidthBefore(Text, At) : GetRunSpaceWidth(Text, At)) {
				size_t Next = At;
				while(const size_t Width = GetGapWidth(Next, IsBefore)) Next = IsBefore ? Next - Width : Next + Width;
				if(IsBefore ? !IsJoined || !Next || Text[Next - 1] == '\n' : Next == Text.size() || FindPairEnd(Next, false) == Next) break;
				At = Next;
				continue;
			}
			const size_t Begin = IsBefore ? GetCharacterStart(Text, At) : At;
			if(const size_t Width = GetGapWidth(At, IsBefore)) {
				At = IsBefore ? At - Width : At + Width;
				continue;
			}
			if(IsHeld(Begin)) {
				// 保持範囲の語は其の範囲の字で読む
				size_t First = Begin, Last = GetCharacterEnd(Text, Begin);
				while(First && IsHeld(First - 1) && Text[First - 1] != '\n') --First;
				while(Last < Text.size() && IsHeld(Last) && Text[Last] != '\n') ++Last;
				IsWide = IsWide || HasWideCharacter(First, Last);
				break;
			}
			size_t End = Begin;
			char32_t Point = 0;
			if(!TextEdit::IsUtf8Decoded(Text, End, Point)) End = Begin + 1;
			// 対応した括弧は内側の字と共に語に含め，開きの前の字は文字種に依らず同じ語とし，閉じの後ろは閉じの字との半角・全角の境で区切る
			if(const size_t Other = FindPairEnd(Begin, IsBefore); Other != Begin) {
				if(IsBefore && HasChar && !IsJoined && IsFullWidth(Point) != IsCharWide) break;
				IsWide = IsWide || IsGroupWide[Begin];
				if(!IsBefore) {
					size_t Close = GetCharacterStart(Text, Other);
					char32_t Closing = 0;
					IsCharWide = TextEdit::IsUtf8Decoded(Text, Close, Closing) && IsFullWidth(Closing);
				}
				At = Other;
				HasChar = true;
				IsJoined = IsBefore;
				continue;
			}
			// 範囲の外側の括弧（前へ読む時の開き，後ろへ読む時の閉じ）と区切子，半角・全角の境で語を終える
			if(
				!Roles.empty() && Roles[Begin] == (IsBefore ? 1 : 2) || !IsNamed(Begin) && (IsComma(Point) || GetSeparatorMark(Point)) ||
				HasChar && !IsJoined && IsFullWidth(Point) != IsCharWide
			) break;
			IsCharWide = IsFullWidth(Point);
			IsWide = IsWide || IsCharWide;
			HasChar = true;
			IsJoined = false;
			At = IsBefore ? Begin : End;
		}
		// 語に全角の字が在るかの返戻
		return IsWide;
	};
	// 読点の並びの全ての読点の文字種の決定（何れかの連なりの直前又は直後の語に全角の字が在れば全角，無ければ半角とし，内側の範囲の区切子を決めた後に読む）
	const auto DecideList = [&Changes, &IsWideNeighbor, CanWiden](const std::vector<CommaRun> &List) -> void {
		// 連なりが１つ迄の列の終了
		if(List.size() < 2) return;
		const bool IsListWide = CanWiden && std::ranges::any_of(
			List,
			[&Changes, &IsWideNeighbor](const CommaRun &Run) -> bool {
				// 連なりの前後の語に全角の字が在るかの返戻
				return IsWideNeighbor(Changes[Run.First].Pos, true) || IsWideNeighbor(Changes[Run.Last].Pos + Changes[Run.Last].Width, false);
			}
		);
		for(const CommaRun &Run : List) for(size_t Idx = Run.First; Idx <= Run.Last; ++Idx) Changes[Idx].IsWide = IsListWide;
		// 終了
		return;
	};
	// 括弧の内側の読点の並びと，外側の一区切を分けて持つ
	struct CommaScope {
		size_t Open; // 開きの始まり
		std::vector<CommaRun> Enumeration; // 外側の読点の並びの連なり
		bool HasWideSegment; // 外側の一区切が全角の字を含むか
		bool HasWideListSegment; // 外側の確定前の読点の並びの読点迄の一区切が全角の字を含むか
	};
	std::vector<CommaScope> Scopes;
	// 最後に読んだ数字とカンマの並びの終わりと桁区切の成否
	size_t NumericEnd = 0;
	bool IsGroupedNumber = false;
	// 読点の並びの確定（読点数 C に対し O(C)）
	const auto Finish = [&] -> void {
		// 語を繋ぐ列挙の読点は一区切を区切らない為，読点より前の一区切の文字種を後ろの一区切へ引き継ぐ
		HasWideSegment = HasWideSegment || HasWideListSegment && IsJoiningComma();
		DecideList(Enumeration);
		HasWideListSegment = false;
		Enumeration.clear();
		// 終了
		return;
	};
	// 開いた括弧の外側の一区切と読点の並びは論理行で終える（括弧の対応は行を跨ぐが，一区切と読点の並びは跨がない，整形仕様 8.3.2）
	const auto EndScopeLines = [&] -> void {
		for(CommaScope &Scope : Scopes) {
			DecideList(Scope.Enumeration);
			Scope.Enumeration.clear();
			Scope.HasWideSegment = Scope.HasWideListSegment = false;
		}
		// 終了
		return;
	};
	// 入力の論理行（行末へ積んだ物は其の記号の後）の始まりと，次に読む本文の字とする記号の番号
	// 疑問符・感嘆符を含む連なりの終わりで次の論理行を始める
	size_t LineBegin = 0, HeadAt = 0, SentenceEnd = std::string_view::npos;
	// 語・記法・読点の１度の走査
	for(size_t Pos = 0; Pos < Text.size();) {
		if(Pos == SentenceEnd) {
			ReadNextLine(Pos);
			HasLineSeparator = false;
		}
		if(Pos < LeadEnd) {
			Pos = LeadEnd;
			continue;
		}
		const size_t Begin = Pos;
		const unsigned char Byte = Text[Pos];
		// 文の分割の前の本文で除く句点は読まず，文を改める句点・空白は分割の後の改行と同じく次の一区切を始める
		if(!Periods.empty() && Periods[Pos]) {
			if(Periods[Pos] > 1) {
				// 連なりの途中の句点の後ろの字も次の論理行の字として，其の論理行の一区切で読む（整形仕様 8.3.2）
				Finish();
				EndScopeLines();
				IsTagHead = HasWideSegment = HasLineSeparator = false;
				Header = HeaderTokenKind::None;
				RunEnd = std::min(RunEnd, Pos);
				ReadNextLine(Pos + 1);
			}
			++Pos;
			continue;
		}
		// 空白（全角スペースを含む）は語でなく，一区切の文字種に数えない
		if(const size_t Width = Byte == '\r' ? 1 : GetRunSpaceWidth(Text, Pos)) {
			Pos += Width;
			continue;
		}
		// 行末へ積んだ記号は論理行の区切であり，前後の論理行の語を同じ列挙に含めない（括弧・クォートの中の物は本文の字として読む，整形仕様 8.5）
		while(HeadAt < EnclosedHeads.size() && EnclosedHeads[HeadAt] < Pos) ++HeadAt;
		if(
			const StackedMarker Marker = Protected[Pos] || HeadAt < EnclosedHeads.size() && EnclosedHeads[HeadAt] == Pos ?
			StackedMarker() :
			ReadStackedMarker(Rules, StackMarker, true, Text, LineBegin, Pos);
			Marker.Size
		) {
			IsTagHead = false;
			Header = HeaderTokenKind::None;
			Pos += Marker.Size;
			// 本文の字とする記号の字は区切子とせず，一区切を区切らない
			if(Marker.IsBody) continue;
			Finish();
			HasWideSegment = false;
			LineBegin = Pos;
			ReadItemLine(Pos);
			continue;
		}
		// ドキュメント化タグ直後の型・方向の記法を，説明文の列挙として変換しない
		if(
			IsTagHead && (
				Byte == '[' && (
					Rules.HasBracketedDocType || Core::HasDocumentForm(Rules, Core::DocumentFormId::Doxygen) ||
					Core::HasDocumentForm(Rules, Core::DocumentFormId::JSDoc)
				) || Byte == '{' && Core::HasDocumentForm(Rules, Core::DocumentFormId::JSDoc)
			)
		) {
			const unsigned char Close = Byte == '[' ? ']' : '}';
			size_t Depth = 1;
			for(Pos = GetCharacterEnd(Text, Pos); Pos < Text.size() && Depth && Text[Pos] != '\n'; Pos = GetCharacterEnd(Text, Pos)) {
				if(Text[Pos] == Byte) ++Depth;
				else if(Text[Pos] == Close) --Depth;
			}
			if(Byte == '[' && Header == HeaderTokenKind::Param && !Depth) {
				if(
					const std::span<const std::string_view> Directions =
					Core::VocabularyOf(Rules.TagVocabulary, Core::DocDescription::Param).Qualifiers; !Rules.HasBracketedDocType && !(
						Core::HasDocumentForm(Rules, Core::DocumentFormId::Doxygen) && std::ranges::any_of(
							Directions,
							// 入出力の修飾語と省略可能な仮引数名の区別
							[&Text, Begin, Pos](const std::string_view Direction) -> bool {
								// 空白・大文字を除いた修飾語の照合（修飾語長 L に対し O(L)）
								size_t At = 0;
								for(size_t Idx = Begin + 1; Idx + 1 < Pos; ++Idx) {
									const unsigned char Char = static_cast<unsigned char>(Text[Idx]);
									if(Char == ' ' || Char == '\t') continue;
									// 修飾語と一致しない事の返戻
									if(At == Direction.size() || std::tolower(Char) != Direction[At++]) return false;
								}
								// 修飾語と一致する事の返戻
								return At == Direction.size();
							}
						)
					)
				) Header = HeaderTokenKind::None;
			} else if(Header == HeaderTokenKind::Type) Header = HeaderTokenKind::None;
			continue;
		}
		// 仮引数の名前・裸の型のトークンを，説明文の列挙として変換しない
		if(Header != HeaderTokenKind::None && Byte != '\n') {
			size_t Depth = 0;
			for(; Pos < Text.size() && Text[Pos] != '\n'; Pos = GetCharacterEnd(Text, Pos)) {
				if(!Depth && GetRunSpaceWidth(Text, Pos)) break;
				const size_t Pair = NestingPairChars.find(Text[Pos]);
				if(Pair == std::string_view::npos) continue;
				if(!(Pair % 2)) ++Depth;
				else if(Depth) --Depth;
			}
			const std::string_view Token(Text.data() + Begin, Pos - Begin);
			IsTagHead = Header == HeaderTokenKind::Param && Rules.HasBracketedDocType;
			if(
				Header == HeaderTokenKind::Type || !Rules.HasBareDocType ||
				!Rules.DocParamSigil.empty() && Token.starts_with(Rules.DocParamSigil) || std::ranges::any_of(
					Rules.DocParamMarks,
					// 型トークンと名前トークンを区別する名前のマーカーの照合述語
					[Token](const std::string_view Mark) -> bool {
						// 仮引数名を始めるマーカーかの返戻
						return Token.starts_with(Mark);
					}
				)
			) Header = HeaderTokenKind::None;
			Finish();
			continue;
		}
		char32_t Point = 0;
		size_t End = Pos;
		TextEdit::IsUtf8Decoded(Text, End, Point);
		// 読点の字の幅（全角は UTF-8 の３バイト）
		if(const size_t CommaWidth = IsComma(Point) ? Point == ',' ? 1 : 3 : 0; CommaWidth && !IsHeld(Pos) && !IsNamed(Pos)) {
			const bool IsRunHead = Pos >= RunEnd;
			if(IsRunHead) ReadRun(Pos);
			// 数字とカンマの最長の並びを１度だけ読み，３桁毎の桁区切だけを保持
			if(Byte == ',' && Pos >= NumericEnd) {
				size_t BeginNumber = Pos;
				while(
					BeginNumber && (
						std::isdigit(static_cast<unsigned char>(Text[BeginNumber - 1])) ||
						Text[BeginNumber - 1] == ',' && BeginNumber > 1 && std::isdigit(static_cast<unsigned char>(Text[BeginNumber - 2]))
					)
				) --BeginNumber;
				size_t Digits = 0, Groups = 0, Before = BeginNumber;
				// 直前の字は除く句点を跨いで読む（整形仕様 8.3.2 の桁区切，字数は句点の字数に比例）
				while(Before && !Periods.empty() && Periods[Before - 1]) --Before;
				IsGroupedNumber = !Before || Text[Before - 1] != '.';
				NumericEnd = BeginNumber;
				while(NumericEnd < Text.size()) {
					const unsigned char Char = Text[NumericEnd];
					if(std::isdigit(Char)) ++Digits;
					else if(Char == ',' && NumericEnd + 1 < Text.size() && std::isdigit(static_cast<unsigned char>(Text[NumericEnd + 1]))) {
						IsGroupedNumber = IsGroupedNumber && (Groups ? Digits == 3 : Digits && Digits < 4);
						++Groups;
						Digits = 0;
					} else break;
					++NumericEnd;
				}
				IsGroupedNumber = IsGroupedNumber && Groups && Digits == 3;
			}
			// 区切子としない連なりと桁区切の読点は，空白整理で区切子として扱わない
			if(!IsRunSeparator || Byte == ',' && Pos < NumericEnd && IsGroupedNumber) {
				Changes.push_back({Pos, CommaWidth, false, ',', true});
				Pos = End;
				continue;
			}
			// 他の区切子と連なる読点は，連なりを１つの区切子として前の一区切で選び，連なりの他の字と同じく文字種の変わる物だけを書き換える
			if(!IsCommaRun) {
				Finish();
				if(IsRunWide ? Point != 0XFF0C : CommaWidth == 3 || IsHalfSpacing(End)) {
					Changes.push_back({Pos, CommaWidth, IsRunWide, ',', Protected[Pos] == OpaqueMark});
				}
				IsTagHead = HasWideSegment = false;
				Pos = End;
				continue;
			}
			// 区切子とした読点だけの連なりを読点の並びへ加え，読点の並びと決まれば続ける読点の前の一区切の文字種を控える（整形仕様 8.3.2）
			if(IsRunHead) Enumeration.push_back({Changes.size(), Changes.size()});
			else Enumeration.back().Last = Changes.size();
			HasWideListSegment = HasWideListSegment || HasWideSegment;
			// 並びと為らない読点は前の一区切で選ぶ
			Changes.push_back({Pos, CommaWidth, IsRunWide, ',', Protected[Pos] == OpaqueMark});
			HasWideSegment = false;
			Pos = End;
			continue;
		}
		Pos = End;
		// 規約の独立した範囲は括弧類（全角のクォートを含む）の内側だけで，半角のクォートは範囲を作らず一区切の字とする（整形仕様 8.3.3）
		if(!IsHeld(Begin) && !IsQuotePoint(Point)) {
			if(!Roles.empty() && Roles[Begin] == 2 && !Scopes.empty()) {
				Finish();
				CommaScope Parent = std::move(Scopes.back());
				Scopes.pop_back();
				if(GroupOther.empty()) {
					GroupOther.assign(Text.size(), std::numeric_limits<size_t>::max());
					IsGroupWide.assign(Text.size(), false);
					LineOf.resize(Text.size());
					for(size_t At = 0, Line = 0; At < Text.size(); Line += Text[At++] == '\n') LineOf[At] = Line;
				}
				// 同じ論理行で閉じた括弧の対と，内側の範囲で決めた後の字の全角の字の有無を１度だけ記録する
				if(LineOf[Parent.Open] == LineOf[Begin]) {
					GroupOther[Parent.Open] = Pos;
					GroupOther[Begin] = Parent.Open;
					IsGroupWide[Parent.Open] = IsGroupWide[Begin] = HasWideCharacter(Parent.Open, Pos);
				}
				Enumeration = std::move(Parent.Enumeration);
				// 外側の一区切は内側の範囲の区切子で区切らず，内側の範囲の字を含めない（全角の括弧・引用符は其れ自身が外側の全角の字）
				HasWideSegment = Parent.HasWideSegment || IsFullWidth(Point);
				HasWideListSegment = Parent.HasWideListSegment;
				continue;
			}
			if(!Roles.empty() && Roles[Begin] == 1) {
				Scopes.push_back({Begin, std::move(Enumeration), HasWideSegment, HasWideListSegment});
				Enumeration.clear();
				IsTagHead = HasWideSegment = HasWideListSegment = false;
				Header = HeaderTokenKind::None;
				continue;
			}
		}
		// 区切子は前の一区切（前の区切子・行頭・開括弧の内側から，列挙と決まった読点は区切らない）の記法を除いた文字種で選び，空の一区切は全て半角の一区切とする（箇条の項目の見出の区切は記法で，対象外とする）
		// 文字種の変わる物だけを書き換える（半角の儘の物の前の空白は空白の正規化で除く）
		const char Mark = IsHeld(Begin) || IsNamed(Begin) ? 0 : GetSeparatorMark(Point);
		// 説明項目の箇条の行の最初の区切子のコロンは項目の記法とする
		if(Mark && (Mark != ':' || !IsItemLine || HasLineSeparator)) {
			if(Begin >= RunEnd) ReadRun(Begin);
			if(!IsRunSeparator) {
				// 区切子としない連なりは其の範囲の読点の並びを切る
				Finish();
				Changes.push_back({Begin, Pos - Begin, false, Mark, true});
				continue;
			}
			if((Mark == '?' || Mark == '!') && Scopes.empty()) SentenceEnd = RunEnd;
			// 連なりの全ての字へ同じ判定と文字種を当てる
			// 半角の区切子の連なりは，文字種を変えなくても後ろの空白を同じ転写で補う
			if(Point > 0X7F != IsRunWide || IsHalfSpacing(Pos)) {
				Changes.push_back({Begin, Pos - Begin, IsRunWide, Mark, Protected[Begin] == OpaqueMark});
			}
		}
		if(
			Byte == '\n' || !IsHeld(Begin) && !IsNamed(Begin) && (
				std::string_view("()[]{}<>:;!?\"").find(Byte) != std::string_view::npos || Point > 0X3007 && Point < 0X301C ||
				Point == 0XFF08 || Point == 0XFF09 || Point == 0XFF1A || Point == 0XFF1B || Point == 0XFF01 || Point == 0XFF1F ||
				IsQuoteBracket(Point, Begin)
			)
		) {
			// 対応の無い括弧・クォートは囲みでなく（整形仕様 8.3.3），区切子と改行だけが読点の並びを切る（整形仕様 8.3.2）
			// 区切子と改行は次の一区切を始め，其の他の全角の括弧・引用符は一区切の全角の字とする（連続した区切子は最初の字で連なり全体を決める）
			if(Byte == '\n' || Mark) {
				Finish();
				HasWideSegment = false;
			} else if(IsFullWidth(Point)) HasWideSegment = true;
			IsTagHead = false;
			HasLineSeparator = Byte != '\n' && (HasLineSeparator || Mark);
			if(Byte == '\n') {
				EndScopeLines();
				ReadItemLine(Pos);
				LineBegin = Pos;
			}
			Header = HeaderTokenKind::None;
			continue;
		}
		// コード片は１つの語とし，内側の読点を保護する
		bool IsWide = false;
		if(IsHeld(Begin)) while(Pos < Text.size() && IsHeld(Pos) && Text[Pos] != '\n') Pos = GetCharacterEnd(Text, Pos);
		else {
			// 直前の字
			char32_t Prior = 0;
			// 読み飛ばした除く句点の始まり（後ろの字が語を閉じれば語は其の句点の前で終わる，無ければ最大値）
			size_t PeriodFrom = std::numeric_limits<size_t>::max();
			for(size_t At = Begin;;) {
				// 文境界を置かずに除く句点（標識が１）は除いた後の本文で読み，其の後ろに字が続けば語を閉じない（字数は句点の字数に比例，整形仕様 8.3.2）
				if(!Periods.empty() && Periods[At] == 1) {
					size_t Skip = At;
					while(Skip < Text.size() && !Protected[Skip] && Periods[Skip] == 1) ++Skip;
					if(Skip < Text.size() && !IsHeld(Skip)) {
						PeriodFrom = At;
						Pos = Skip;
						TextEdit::IsUtf8Decoded(Text, Pos, Point);
						At = Skip;
						continue;
					}
				}
				// 囲み・保護境界・空白（全角スペースを含む）・区切記号・除く句点で語を閉じる
				// 全角の語の字の直後の ASCII の英数字・`_` と，半角の字の直後の全角の字は，空白の整理が境界に空白を補う語の始まりとして語を分ける
				if(
					!Roles.empty() && Roles[At] == 2 && !IsQuotePoint(Point) && !Scopes.empty() || Point == '\n' ||
					!Periods.empty() && Periods[At] || Point == ' ' || Point == '\t' || Point == '\r' || Point == 0X3000 ||
					Point < 0X80 && (std::isalnum(static_cast<unsigned char>(Point)) || Point == '_') && IsFullWidthWord(Prior) ||
					Prior && !IsFullWidth(Prior) && IsFullWidth(Point) || !IsNamed(At) && (
						Point == ',' || Point == 0XFF0C || Point == 0X3001 ||
						Point < 0X80 && std::string_view("()[]{}<>:;!?\"").find(static_cast<char>(Point)) != std::string_view::npos ||
						Point > 0X3007 && Point < 0X301C || Point == 0XFF08 || Point == 0XFF09 || Point == 0XFF1A || Point == 0XFF1B ||
						Point == 0XFF01 || Point == 0XFF1F || IsQuoteBracket(Point, At)
					)
				) {
					Pos = std::min(At, PeriodFrom);
					break;
				}
				PeriodFrom = std::numeric_limits<size_t>::max();
				IsWide = IsWide || IsFullWidth(Point);
				Prior = Point;
				if(Pos == Text.size() || IsHeld(Pos)) break;
				const size_t Next = Pos;
				TextEdit::IsUtf8Decoded(Text, Pos, Point);
				At = Next;
			}
		}
		const std::string_view Term(Text.data() + Begin, Pos - Begin);
		// 通常コメントはドキュメントのタグを持たない
		IsTagHead = DocRules && !Term.empty() && Rules.CodeExamples.TagMarks.find(Term.front()) != std::string_view::npos;
		if(IsTagHead) {
			const std::string_view Rest = Text.substr(Begin, GetPhysicalEnd(Begin) - Begin);
			Header = Core::DocItemTagLength(Rules, Rest, Core::DocDescription::Param) == Term.size() ?
			HeaderTokenKind::Param :
			Rules.HasBareDocType && Core::DocItemTagLength(Rules, Rest, Core::DocDescription::Return) == Term.size() ||
			!Rules.HasOptionalFailureType && Core::DocItemTagLength(Rules, Rest, Core::DocDescription::Failure) == Term.size() ?
			HeaderTokenKind::Type :
			HeaderTokenKind::None;
		}
		// ドキュメントのタグ（記法）は一区切の文字種に数えず，コード片の字は全て半角とする
		HasWideSegment = HasWideSegment || !IsTagHead && IsWide;
	}
	Finish();
	EndScopeLines();
	// 各変更の直後の字（展開の読みでは参照の表す字）を空白の整理へ運び，参照を読み直さない（変更の数と除く句点の字数に比例）
	// 空白整理は句点除去の後の本文に掛かる為，除く句点は読み飛ばす（整形仕様 8.3.2）
	for(SeparatorChange &Change : Changes) {
		Change.Follow = ReadSeparatorFollow(Text, Protected, Periods, Roles, Change.Pos + Change.Width).second;
		// 文字参照は変えない為，選んだ文字種に依らず表す字の幅とする
		if(!IsReferenceChar.empty() && IsReferenceChar[Change.Pos]) Change.IsWide = Change.Width > 1;
	}
	// 前向きの走査で集めた原文順の変更の返戻
	return Changes;
}

/**
 * 括弧・クォートの対応の走査関数（整形仕様 8.3）
 * 保持範囲・タグ・エスケープを除いて開記号を積み，同じ対の最も内側の開記号と閉記号を対応させる（間の開記号は対応の無い開記号とする）
 * 対応の単位の本文を記録毎に続けて読み，開いた記号を記録を跨いで引き継ぐ（ドキュメントの説明・項目の境界と，囲みのコード例の行では引き継がない）
 * 本文のバイト数 N と境界の数 K，始まりの読取費用 Q に対し O(N + K + Q + 1)，追加メモリー O(N + 1)
 * @param Pairing 単位の走査状態（本文の役割を末尾へ足す）
 * @param Text 単位の中の１つの本文
 * @param StackMarker 行末へ積んだ論理行の開始記号（積まない本文は空）
 * @param Protected コードの保護標識
 * @param ReadBodyStarts 前の開いた記号を引き継がない本文の始まり（昇順）の読取（開いた記号が在る時に初めて呼び出す，空なら全体を１つの本文とする）
 * @param Tags タグを読む範囲（通常コメントは読まない，別の記録に為る本文は閉じを同じ行の中だけで探す）
 * @throws std::bad_alloc 役割又は開いた記号のメモリーを確保出来ない場合
 * @throws std::length_error 役割の要素数が格納先の上限を超える場合
 */
void CommentNormalizer::PairEnclosures(
	SentencePairing &Pairing,
	const std::string_view Text,
	const std::string_view StackMarker,
	const std::span<const unsigned char> Protected,
	const std::function<std::span<const size_t>()> &ReadBodyStarts,
	const TagReach Tags
) {
	const size_t Offset = Pairing.Pairs.size();
	Pairing.Pairs.resize(Offset + Text.size(), 0);
	// 前の本文から引き継ぐ種類毎の開記号数
	Pairing.OpenCounts.resize(std::size(SentenceBrackets) + 2, 0);
	std::vector<size_t> &OpenCounts = Pairing.OpenCounts;
	// 開いて居る最も内側の開記号の後ろに，区切子の字と空白以外の字が在る事の記録
	const auto EndNaming = [&Pairing] -> void {
		// 最も内側の開記号への記録
		if(!Pairing.Opens.empty()) Pairing.Opens.back().IsNaming = false;
		// 終了
		return;
	};
	// 開記号の積上（外側の開記号の後ろに，区切子の字と空白以外の字が在る事に為る）
	const auto PushOpen = [&Pairing, &OpenCounts, &EndNaming, Offset](const size_t Pos, const size_t Kind) -> void {
		// 開記号と其の種類の数の登録
		EndNaming();
		Pairing.Opens.push_back({Offset + Pos, Kind, Pairing.Line, true});
		++OpenCounts[Kind];
		// 終了
		return;
	};
	// 同じ種類の開いて居る開記号との対応（間の開記号は対応の無い開記号として降ろす）
	// 同じ入力の論理行で対応し，間が区切子の字と空白だけの対の区切子の字は記号の名指しとする（整形仕様 8.3.2）
	const auto CloseOpen = [&Pairing, &OpenCounts, &Text, Offset](const size_t Pos, const size_t Kind) -> void {
		while(true) {
			const SentenceOpen Open = Pairing.Opens.back();
			Pairing.Opens.pop_back();
			--OpenCounts[Open.Kind];
			if(Open.Kind == Kind) {
				Pairing.Pairs[Open.Pos] = 1;
				Pairing.Pairs[Offset + Pos] = 2;
				if(Open.IsNaming && Open.Line == Pairing.Line) for(size_t At = GetCharacterEnd(Text, Open.Pos - Offset); At < Pos;) {
					const size_t Width = GetRunSpaceWidth(Text, At), End = Width ? At + Width : GetCharacterEnd(Text, At);
					if(!Width) std::fill(Pairing.Pairs.begin() + Offset + At, Pairing.Pairs.begin() + Offset + End, 3);
					At = End;
				}
				break;
			}
		}
		// 終了
		return;
	};
	// タグの属性値を説明文と区別する走査状態
	unsigned char TagQuote = 0;
	bool IsInTag = false;
	std::optional<std::span<const size_t>> BodyStarts; // 読んだ本文の始まり
	size_t NextBody = 0, Reached = 0; // 次の本文の番号と，本文の始まりを確かめ終えた位置
	for(size_t LineBegin = 0; LineBegin < Text.size();) {
		const size_t LineEnd = std::min(Text.find('\n', LineBegin), Text.size());
		++Pairing.Line;
		for(size_t Pos = LineBegin; Pos < LineEnd;) {
			// 別の本文の始まりでは前の本文の開いた記号を対応の無い開記号とする
			if(ReadBodyStarts && !Pairing.Opens.empty()) {
				if(!BodyStarts) BodyStarts = ReadBodyStarts();
				while(NextBody < BodyStarts->size() && (*BodyStarts)[NextBody] < Reached) ++NextBody;
				if(NextBody < BodyStarts->size() && (*BodyStarts)[NextBody] <= Pos) {
					Pairing.Opens.clear();
					std::ranges::fill(OpenCounts, 0);
				}
			}
			Reached = Pos + 1;
			// 行単位のコード例の行は対応を跨がせず，前の開いた記号を対応の無い開記号とする（整形仕様 8.3.3）
			if((Protected[Pos] & FenceMark) == FenceMark) {
				Pairing.Opens.clear();
				std::ranges::fill(OpenCounts, 0);
				while(Pos < LineEnd && (Protected[Pos] & FenceMark) == FenceMark) ++Pos;
				continue;
			}
			// 積んだ記号の読飛し
			if(
				Pairing.Opens.empty() && !IsInTag && !StackMarker.empty() && Pos > LineBegin && !Protected[Pos] &&
				GetSpaceWidthBefore(Text, Pos) && Text.substr(Pos).starts_with(StackMarker)
			) {
				Pos += StackMarker.size();
				continue;
			}
			// 属性値のクォートを説明文の囲みとして読まない
			if(IsInTag) {
				const unsigned char Char = Text[Pos];
				if(!TagQuote) switch(Char) {
				case '"':
				case '\'':
					TagQuote = Char;
					break;
				case '>':
					IsInTag = false;
					break;
				case '<':
					IsInTag = false;
					break;
				} else if(Char == TagQuote) TagQuote = 0;
				if(Char != '<' || TagQuote) {
					Pos = GetCharacterEnd(Text, Pos);
					continue;
				}
			}
			// 名前を持つタグの開始の識別（保護要素の終了タグの属性も説明文へ混ぜない）
			if(Text[Pos] == '<') if(const size_t End = GetTagNameEnd(Text, Protected, Pos, LineEnd, Tags); End != std::string_view::npos) {
				EndNaming();
				IsInTag = true;
				TagQuote = 0;
				Pos = End;
				continue;
			}
			// 保護範囲の読飛し
			if(IsHeldMark(Protected[Pos])) {
				EndNaming();
				++Pos;
				continue;
			}
			// エスケープしたクォートを開閉記号として読まない
			if(const size_t Width = GetQuoteEscapeWidth(Text, Pos)) {
				EndNaming();
				Pos += Width;
				continue;
			}
			// 英数字間のアポストロフィと，開いて居るクォートの閉じを優先する判定
			if(Text[Pos] == '"' || Text[Pos] == '\'') {
				const bool HasAlnumBefore = IsAlnumAt(Text, Pos, true);
				const size_t Kind = std::size(SentenceBrackets) + (Text[Pos] == '\''), End = GetCharacterEnd(Text, Pos);
				if(Text[Pos] != '\'' || !HasAlnumBefore || !IsAlnumAt(Text, End, false)) {
					if(OpenCounts[Kind]) CloseOpen(Pos, Kind);
					else if(Text[Pos] == '"' || !HasAlnumBefore) PushOpen(Pos, Kind);
					else EndNaming();
				} else EndNaming();
				Pos = End;
				continue;
			}
			// 括弧・引用の開閉
			bool IsBracket = false;
			if(BracketHeads[static_cast<unsigned char>(Text[Pos])]) for(size_t Kind = 0; Kind < std::size(SentenceBrackets); ++Kind) {
				if(
					const std::string_view Opening = SentenceBrackets[Kind].first, Closing = SentenceBrackets[Kind].second;
					!Text.compare(Pos, Opening.size(), Opening)
				) {
					PushOpen(Pos, Kind);
					IsBracket = true;
				} else if(!Text.compare(Pos, Closing.size(), Closing)) {
					// 英数字の間の右単引用符は `'` と同じくアポストロフィとし，開閉に使わない
					if((Closing != "’" || !IsAlnumAt(Text, Pos, true) || !IsAlnumAt(Text, GetCharacterEnd(Text, Pos), false)) && OpenCounts[Kind]) {
						CloseOpen(Pos, Kind);
					} else EndNaming();
					IsBracket = true;
				}
				if(IsBracket) break;
			}
			if(IsBracket) Pos = GetCharacterEnd(Text, Pos);
			else if(const size_t Width = GetSentenceMarkWidth(Text, Pos)) Pos += Width;
			else if(const size_t SpaceWidth = GetRunSpaceWidth(Text, Pos)) Pos += SpaceWidth;
			else {
				// 区切子の字でない字の後ろは記号の名指しでない
				size_t End = Pos;
				char32_t Point = 0;
				if(!TextEdit::IsUtf8Decoded(Text, End, Point) || !IsLeadingSeparator(Point)) EndNaming();
				Pos = GetCharacterEnd(Text, Pos);
			}
		}
		LineBegin = LineEnd + 1;
	}
	// 終了
	return;
}

/**
 * 文境界の収集関数（整形仕様 8.3）
 * 保持範囲を除いてネストした囲みを確定し，点列を後ろから１度処理する
 * 括弧・クォート内の句点も除くが，其の内側では論理行を分けない
 * 除いた句点の位置へ置く半角スペースは，離す２字 (`ShouldStayApart`) と前後の字の種類で決める
 * ドキュメントのタグで始まる入力の論理行は，タグの見出（仮引数のタグは仮引数名迄）の後を説明の本文頭とし，文区切で行頭に為る物は入力の論理行の頭でない為に列挙番号を読まない
 * 本文のバイト数 N，ドキュメントのタグの語彙の照合の総費用 T，タグと仮引数名のマーカーと積む記号の長さの和 K に対し O(N(K + 1) + T)，追加メモリーは O(N + 1)
 * @param DocRules ドキュメントの本文の記法（ドキュメントでなければ `nullptr`）
 * @param Text コメント本文
 * @param StackMarker 行末へ積んだ論理行の開始記号（積まない本文は空）
 * @param Protected コードの保護標識
 * @param IsBodyHead 本文頭を含む範囲か（記法の枠を除いた後の先頭も含む）
 * @param Pairs 対応の単位で確定した本文の括弧・クォートの役割（空なら本文だけで対応を決める）
 * @param Tags タグを読む範囲（通常コメントは読まない，別の記録に為る本文は閉じを同じ行の中だけで探す）
 * @param SplitLines 文毎の分割で頭を作った論理行の番号（昇順，原文の行頭でない為に列挙番号を読まない）
 * @param StackHeads 積んだ記号の位置の格納先（区切子の記法が無ければ文境界を求めずに此れだけを求める）
 * @param SeparatorRules 区切子の正規化で本文に当てる記法（無ければ記法の構文を持たない本文とする）
 * @param StackMarkers 記録の開始位置と其の記法の積む記号（空なら共通の記号）
 * @param Changes 区切子の連なり毎に１度だけ決めた文字種の変更の格納先（文区切の前の本文の位置，不要なら `nullptr`）
 * @param IsReferenceChar 文字参照を表す字で読んだ本文の，参照を読んだ字の標識（参照を読まない本文は空）
 * @param Escapes ドキュメント形式の記法が `\` でエスケープする綴り（通常コメントは空）
 * @param SymbolRules 積んだ記号の位置だけを求める時に，記号の一部の頭を読む記法（無ければ `SeparatorRules` で読む）
 * @param CanWiden 出力のエンコーディングが全角の区切子を表せるか（表せなければ区切子を全角へ変えない，整形仕様 5.1.1）
 * @param EnclosedHeads 積んだ記号の綴りの内，括弧・クォートの中に在り，本文の字とする物の位置の格納先（不要なら `nullptr`）
 * @return 文境界の位置順の並び
 * @throws std::bad_alloc 文境界又は開いた記号のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
 */
std::vector<CommentNormalizer::SentenceBoundary> CommentNormalizer::FindSentenceBoundaries(
	const Core::NotationRules *const DocRules,
	const std::string_view Text,
	const std::string_view StackMarker,
	const std::span<const unsigned char> Protected,
	const bool IsBodyHead,
	const SentencePairs &Pairs,
	const TagReach Tags,
	const std::span<const size_t> SplitLines,
	std::vector<size_t> *const StackHeads,
	const Core::NotationRules *const SeparatorRules,
	const std::span<const std::pair<size_t, std::string_view>> StackMarkers,
	std::vector<SeparatorChange> *const Changes,
	const BoolView IsReferenceChar,
	const std::span<const std::string_view> Escapes,
	const Core::NotationRules *const SymbolRules,
	const bool CanWiden,
	std::vector<size_t> *const EnclosedHeads
) {
	// 記号・閉じの判定を本文の位置へ対応付ける作業表
	std::vector<SentenceBoundary> Boundaries;
	std::vector<bool> IsEnding;
	// 括弧・クォートの閉じは，後続の文末判定で同じ事実として参照する
	const auto MarkEnding = [&IsEnding, &Text](const size_t Pos) -> void {
		// 閉記号の位置の登録
		if(IsEnding.empty()) IsEnding.resize(Text.size());
		IsEnding[Pos] = true;
		// 終了
		return;
	};
	static const Core::NotationRules PlainRules; // 記法の構文を持たない本文の規則
	const Core::NotationRules &DecisionRules = SeparatorRules ? *SeparatorRules : PlainRules;
	// 積んだ記号の頭を読む記法
	const Core::NotationRules &MarkerRules = SymbolRules ? *SymbolRules : DecisionRules;
	// 行末へ積んだ記号の位置（積んだ論理行の区切を，次の境界を探す範囲の行末とする）と，括弧・クォートの中の同じ綴りの位置（本文の字とする，整形仕様 8.5.5）
	std::vector<size_t> StackStarts, EnclosedStarts;
	// 対応の単位で決めた役割が無ければ，本文だけで開閉の対応を確定する（整形仕様 8.3）
	SentencePairing Pairing;
	if(Pairs.Roles.empty()) PairEnclosures(Pairing, Text, StackMarker, Protected, {}, Tags);
	// 対応した開記号（１）と閉記号（２）の位置（対応の無い開閉記号は０で，囲みを開閉せず閉じともしない）
	const std::span<const unsigned char> Roles = Pairs.Roles.empty() ? std::span<const unsigned char>(Pairing.Pairs) : Pairs.Roles;
	// 対応した開閉記号だけで数える囲みの深さ
	size_t Depth = Pairs.Roles.empty() ? 0 : Pairs.Depth;
	// タグの属性値を説明文と区別する走査状態
	unsigned char TagQuote = 0;
	bool IsInTag = false;
	// 文字参照を表す字で読んだ字か
	const auto IsReference = [&IsReferenceChar](const size_t At) -> bool {
		// 参照を読んだ字かの返戻
		return !IsReferenceChar.empty() && IsReferenceChar[At];
	};
	// 対応した開閉記号だけで囲みの深さを数えて文末記号を読む（整形仕様 8.3）
	// 文毎の分割で頭を作った論理行を照合する位置
	size_t SplitCursor = 0, MarkerCursor = 0;
	std::string_view ActiveMarker = StackMarker;
	bool IsInParamList = false; // 見出で始まる仮引数の一覧の中か
	for(size_t LineBegin = 0, LineNumber = 0; LineBegin < Text.size(); ++LineNumber) {
		const size_t LineEnd = std::min(Text.find('\n', LineBegin), Text.size());
		bool HasBody = false, HasBodyHead = false;
		// 記号の一部の頭を除いた本文頭と，説明の本文頭から除く区切子の列の終わり（列の区切子は本文の字としない，整形仕様 8.3.2）
		size_t BodyHead = SkipRunSpaces(Text, Protected, GetSymbolBodyStart(MarkerRules, StackMarker, Text, LineBegin), LineEnd);
		size_t LeadingEnd = BodyHead;
		if(DocRules && BodyHead < LineEnd && !Protected[BodyHead]) {
			const std::string_view Line = Text.substr(BodyHead, LineEnd - BodyHead);
			std::string_view Name;
			if(
				Core::DocCommentReader::IsListItemLine(*DocRules, Line, IsInParamList, &Name) && !Name.empty() &&
				Core::VocabularyOf(DocRules->Vocabulary, Core::DocDescription::Param).Form == Core::DocItemForm::HeadingList
			) {
				// 箇条の仮引数名と説明の区切の後を本文頭とする（整形仕様 8.3.2）
				BodyHead = static_cast<size_t>(Name.data() - Text.data()) + Name.size();
				if(Text[BodyHead - Name.size() - 1] == '`') ++BodyHead;
				BodyHead = SkipRunSpaces(Text, Protected, BodyHead, LineEnd);
				if(BodyHead + 1 < LineEnd && Text[BodyHead] == '-' && GetRunSpaceWidth(Text, BodyHead + 1)) ++BodyHead;
			} else BodyHead += Core::DocCommentReader::GetDescriptionStart(*DocRules, Line);
			const size_t Lead = GetLeadingSeparators(
				*DocRules,
				Text.substr(BodyHead, LineEnd - BodyHead),
				Protected.subspan(BodyHead, LineEnd - BodyHead),
				{},
				false,
				IsReferenceChar.empty() ? IsReferenceChar : BoolView(IsReferenceChar.begin() + BodyHead, IsReferenceChar.begin() + LineEnd)
			).second;
			LeadingEnd = BodyHead + (BodyHead + Lead < LineEnd ? Lead : 0);
		}
		// 分割で頭を作った論理行か（入力の論理行の頭でない為，列挙番号を読まない）
		while(SplitCursor < SplitLines.size() && SplitLines[SplitCursor] < LineNumber) ++SplitCursor;
		const bool IsSplitHead = SplitCursor < SplitLines.size() && SplitLines[SplitCursor] == LineNumber;
		// 列挙番号の始まり得る本文頭（ドキュメントのタグで始まる時は，タグの見出の後の説明の頭，読み始める位置の後の空白を除き，番号を読まない論理行は行末，整形仕様 8.3，8.4）
		const size_t NumberBegin = IsBodyHead && !IsSplitHead ? SkipRunSpaces(Text, Protected, BodyHead, LineEnd) : LineEnd;
		// 行末へ積んだ論理行の本文の始まり（積んだ記号の前は行末）
		size_t StackBody = LineEnd;
		// 最後に読んだ点の前の番号の段の種類（段でなければ英数字でない字）と，其の番号の始まり・点の終わり
		UnicodeAlnumKind Level = UnicodeAlnumKind::None;
		size_t NumberHead = LineEnd, LevelEnd = LineEnd;
		// 数字の段の有無と，２段以上の番号か
		bool HasDigits = false, HasLevels = false;
		// 点の前の番号の段（同じ幅の数字列又は英大文字１字）を読み，前の段の点に隙間無く続く段を同じ番号へ繋ぐ（段の字数に比例，整形仕様 8.3.4）
		const auto ReadLevel = [&](const size_t Pos) -> void {
			UnicodeAlnumKind Kind = UnicodeAlnumKind::None;
			bool IsWide = false;
			size_t Head = Pos;
			while(Head > LineBegin) {
				const size_t At = GetCharacterStart(Text, Head);
				size_t End = At;
				char32_t Point = 0;
				const UnicodeAlnumKind Next = TextEdit::IsUtf8Decoded(Text, End, Point) ? GetUnicodeAlnumKind(Point) : UnicodeAlnumKind::None;
				if(Next == UnicodeAlnumKind::None) break;
				// 英大文字でない英字は段とせず，半角・全角の境は語の境で（整形仕様 8.3.2），其れを跨ぐ数字の並びは１つの番号としない
				if(
					Next == UnicodeAlnumKind::Letter && !(Point >= 'A' && Point <= 'Z' || Point > 0XFF20 && Point < 0XFF3B) ||
					Head < Pos && (Kind != UnicodeAlnumKind::Number || Next != Kind || IsFullWidth(Point) != IsWide)
				) {
					Kind = UnicodeAlnumKind::None;
					break;
				}
				Kind = Next;
				IsWide = IsFullWidth(Point);
				Head = At;
			}
			HasLevels = Level != UnicodeAlnumKind::None && Head == LevelEnd;
			HasDigits = HasLevels && HasDigits || Kind == UnicodeAlnumKind::Number;
			if(!HasLevels) NumberHead = Head;
			Level = Kind;
			LevelEnd = Pos + 1;
			// 終了
			return;
		};
		// 読んだ番号の点が，論理行の先頭の列挙番号の点か（英字だけの段を繋いだ物は番号とせず，行末へ積んだ記号の直後も論理行の先頭とする，整形仕様 8.5）
		const auto IsLeadingNumber = [&] -> bool {
			// 論理行の先頭の番号かの返戻
			return Level != UnicodeAlnumKind::None && (HasDigits || !HasLevels) && (NumberHead == NumberBegin || NumberHead == StackBody);
		};
		for(size_t Pos = LineBegin; Pos < LineEnd;) {
			while(MarkerCursor < StackMarkers.size() && StackMarkers[MarkerCursor].first <= Pos) {
				ActiveMarker = StackMarkers[MarkerCursor++].second;
			}
			if(!HasBodyHead && Pos >= BodyHead) {
				HasBody = false;
				HasBodyHead = true;
			}
			// 括弧・クォートの中の記号は本文の字として読み，外の積んだ記号の後は別の論理行の本文頭として文末記号を読む（整形仕様 8.5.5）
			if(
				const StackedMarker Marker = IsInTag || Protected[Pos] ?
				StackedMarker() :
				ReadStackedMarker(MarkerRules, ActiveMarker, SeparatorRules, Text, StackBody < LineEnd ? StackBody : LineBegin, Pos);
				Marker.Size && Depth
			) EnclosedStarts.push_back(Pos);
			else if(Marker.Size) {
				// 本文の字とする記号の字は文末記号とせず，論理行を区切る記号は，後の空白の終わりを本文の始まりとする（整形仕様 8.5.2）
				HasBody = Marker.IsBody;
				if(!Marker.IsBody) StackStarts.push_back(Pos);
				Pos += Marker.Size;
				if(!Marker.IsBody) StackBody = Pos = SkipRunSpaces(Text, Protected, Pos, LineEnd);
				continue;
			}
			// 属性値のクォートと句点を説明文の囲み・文末記号として読まない
			if(IsInTag) {
				const unsigned char Char = Text[Pos];
				if(!TagQuote) switch(Char) {
				case '"':
				case '\'':
					TagQuote = Char;
					break;
				case '>':
					// タグは文末記号・句点・空白でない本文の字であり（整形仕様 8.3.2 の文区切），自己閉タグは説明文の閉括弧でもない
					HasBody = true;
					IsInTag = false;
					break;
				case '<':
					IsInTag = false;
					break;
				} else if(Char == TagQuote) TagQuote = 0;
				if(Char != '<' || TagQuote) {
					Pos = GetCharacterEnd(Text, Pos);
					continue;
				}
			}
			// 名前を持つタグの開始の識別（保護要素の終了タグの属性も説明文へ混ぜない）
			if(Text[Pos] == '<') if(const size_t End = GetTagNameEnd(Text, Protected, Pos, LineEnd, Tags); End != std::string_view::npos) {
				IsInTag = true;
				TagQuote = 0;
				Pos = End;
				continue;
			}
			// 保護範囲の読飛し（保持する範囲を終える括弧・クォート・バッククォートの字は，後の文末記号の前の閉じとする）
			if(IsHeldMark(Protected[Pos])) {
				if(!std::isspace(static_cast<unsigned char>(Text[Pos]))) HasBody = true;
				if(Pos + 1 == LineEnd || !IsHeldMark(Protected[Pos + 1])) {
					// 範囲の最後の字の始まりから読んで判定する
					const size_t Start = GetCharacterStart(Text, Pos + 1);
					const std::string_view Last = Text.substr(Start, Pos + 1 - Start);
					if(
						Last.starts_with("\"") || Last.starts_with("'") || Last.starts_with("`") || std::ranges::any_of(
							SentenceBrackets,
							[Last](const std::pair<std::string_view, std::string_view> &Pair) -> bool {
								// 保持する範囲の最後の字の先頭の字が括弧・クォートの閉記号かの返戻
								return Last.starts_with(Pair.second);
							}
						)
					) MarkEnding(Start);
				}
				++Pos;
				continue;
			}
			// 対応した開閉記号の囲みの深さと閉じの記録（開閉に使わないクォートは役割を持たない）
			if(Roles[Pos] == 1) ++Depth;
			else if(Roles[Pos] == 2) {
				--Depth;
				MarkEnding(Pos);
			}
			if(Text[Pos] == '"' || Text[Pos] == '\'') {
				HasBody = true;
				++Pos;
				continue;
			}
			// 括弧・引用の字
			bool IsBracket = false;
			if(BracketHeads[static_cast<unsigned char>(Text[Pos])]) for(size_t Kind = 0; Kind < std::size(SentenceBrackets); ++Kind) {
				const std::string_view Opening = SentenceBrackets[Kind].first, Closing = SentenceBrackets[Kind].second;
				IsBracket = !Text.compare(Pos, Opening.size(), Opening) || !Text.compare(Pos, Closing.size(), Closing);
				if(IsBracket) break;
			}
			// 括弧の字と，文を終えない記号の名指しの字は本文の字とする（整形仕様 8.3.2）
			if(IsBracket || Roles[Pos] == 3) {
				HasBody = true;
				Pos = GetCharacterEnd(Text, Pos);
				continue;
			}
			// 参照の句点は句点とせず，本文の字とする（整形仕様 8.3.2）
			if(
				const size_t Width = GetSentenceMarkWidth(Text, Pos);
				Width && (!IsReference(Pos) || IsKeptSentenceMark(Text.substr(Pos, Width)))
			) {
				Boundaries.push_back({Pos, Pos + Width, Pos + Width, LineBegin, LineEnd, Pos + Width, static_cast<bool>(Depth), HasBody});
				SentenceBoundary &Boundary = Boundaries.back();
				// 番号・数値に含まれる点は，列挙番号の点と，直前の字が数字の点と，番号の英字の段の点で直後に数字の続く物とする
				char32_t Prior = 0, Follow = 0;
				if(size_t At = Pos ? GetCharacterStart(Text, Pos) : 0; At < Pos) TextEdit::IsUtf8Decoded(Text, At, Prior);
				if(size_t At = Pos + Width; At < LineEnd) TextEdit::IsUtf8Decoded(Text, At, Follow);
				if(Text[Pos] == '.') ReadLevel(Pos);
				const bool IsEnumeration = Text[Pos] == '.' && IsLeadingNumber();
				Boundary.IsNumber = IsEnumeration || GetUnicodeAlnumKind(Prior) == UnicodeAlnumKind::Number ||
				Text[Pos] == '.' && Level == UnicodeAlnumKind::Letter && GetUnicodeAlnumKind(Follow) == UnicodeAlnumKind::Number;
				// 列挙番号の点（直後が空白・行末の物）の保持
				Boundary.IsAttached = IsEnumeration && IsSentenceBreakAt(Text.substr(0, LineEnd), Pos + Width, {});
				Pos += Width;
			} else {
				const size_t SpaceWidth = GetRunSpaceWidth(Text, Pos);
				HasBody =
				HasBody || !SpaceWidth && !std::isspace(static_cast<unsigned char>(Text[Pos])) && (Pos < BodyHead || Pos >= LeadingEnd);
				Pos = SpaceWidth ? Pos + SpaceWidth : GetCharacterEnd(Text, Pos);
			}
		}
		LineBegin = LineEnd + 1;
	}
	if(EnclosedHeads) *EnclosedHeads = EnclosedStarts;
	// 積んだ記号の位置の格納（文境界も求める場合は後の論理行の終わりの判定でも読む為に複写する）
	if(StackHeads) {
		if(!SeparatorRules) {
			*StackHeads = std::move(StackStarts);
			// 積んだ記号だけを求める場合の，文末の判定を行わない空の列の返戻
			return {};
		}
		*StackHeads = StackStarts;
	}
	if(Boundaries.empty()) {
		// 文末記号の無い本文は，除く句点の無い入力の論理行で連なり毎に１度だけ決める（整形仕様 8.3.2）
		if(Changes) {
			*Changes = FindSeparatorChanges(
				DecisionRules,
				DocRules,
				Text,
				StackMarker,
				EnclosedStarts,
				Protected,
				{},
				Roles,
				nullptr,
				IsReferenceChar,
				CanWiden
			);
		}
		// 文末記号の無い本文の空の境界列の返戻
		return Boundaries;
	}
	// 連続した文末の記号（間に字を挟まない記号の並び）が全角の記号を含むか（連続した区切子は１つの区切子とする）
	std::vector<bool> HasWideRun(Boundaries.size());
	for(size_t First = 0, Last = 0; First < Boundaries.size(); First = ++Last) {
		bool HasWide = static_cast<unsigned char>(Text[Boundaries[First].Pos]) > 0X7F;
		for(; Last + 1 < Boundaries.size() && Boundaries[Last + 1].Pos == Boundaries[Last].MarkEnd; ++Last) {
			HasWide = HasWide || static_cast<unsigned char>(Text[Boundaries[Last + 1].Pos]) > 0X7F;
		}
		std::fill(HasWideRun.begin() + First, HasWideRun.begin() + Last + 1, HasWide);
	}
	// 点列の後ろの判定の記録（点列毎に１度だけ読む）
	std::vector<unsigned char> MarkKnown;
	// 点列は後ろから１度処理し，右側の句点除去・文区切を反映した直後の文字又は行末で半角の記号を判定する
	const auto ReadPoints = [&] -> void {
		size_t RightPos = Text.size(), RightNext = Text.size();
		bool HasRightBreak = false, HasRightEnd = false;
		for(size_t Idx = Boundaries.size(); Idx--;) {
			SentenceBoundary &Boundary = Boundaries[Idx];
			const size_t Pos = Boundary.Pos;
			const bool IsAdjacent = Boundary.MarkEnd == RightPos;
			const size_t Following = IsAdjacent ? RightNext : Boundary.MarkEnd;
			const bool IsKept = IsKeptSentenceMark(Text.substr(Pos, Boundary.MarkEnd - Pos));
			// 全角の記号（先頭の字が非 ASCII）と，全角の記号に連なる半角の疑問符・感嘆符は位置に依らず，半角の記号は後ろに空白・行末又は閉じが続く場合に文末記号・句点とし，連続する文末記号は１つの境界とする
			Boundary.IsSentenceEnd = !Boundary.IsAttached && (
				HasWideRun[Idx] && Text[Pos] != '.' || IsAdjacent && (HasRightBreak || HasRightEnd && IsKept) ||
				IsSentenceBreakAt(Text, Following, IsEnding)
			);
			Boundary.IsPeriod = Boundary.IsSentenceEnd && !IsKept;
			// 不透明なバイトを含む範囲の句点は，文末の句点として読むが除かない（整形仕様 5.1.1）
			Boundary.IsRemoved = Boundary.IsPeriod && Protected[Pos] != OpaqueMark;
			Boundary.IsAttached = Text[Pos] == '.' && !Boundary.IsPeriod;
			RightNext = Boundary.IsPeriod ? Following : Pos;
			// 括弧・クォートの外側の句点は，点列の中で左に在る半角の点を句点とする（整形仕様 8.3.2 の点列）
			HasRightBreak = Boundary.IsPeriod && (IsAdjacent && HasRightBreak || !Boundary.IsEnclosed);
			HasRightEnd = Boundary.IsSentenceEnd;
			RightPos = Pos;
		}
		// 終了
		return;
	};
	// 疑問符・感嘆符を含む区切子の連なりは，区切子かと文字種を区切子の正規化と同じ一区切の走査で連なり毎に１度だけ決め，変換後の連なりから文末かを決める（整形仕様 8.3.4）
	const auto IsQuestionAt = [&Text](const size_t At) -> bool {
		char32_t Head = 0;
		size_t HeadEnd = At;
		TextEdit::IsUtf8Decoded(Text, HeadEnd, Head);
		// 疑問符・感嘆符の字かの返戻
		return Head == '?' || Head == '!' || Head == 0XFF1F || Head == 0XFF01;
	};
	bool HasQuestion = false;
	for(const SentenceBoundary &Boundary : Boundaries) HasQuestion = HasQuestion || IsQuestionAt(Boundary.Pos);
	ReadPoints();
	// 句点としない半角の点は本文の字とし，同じ論理行の後の記号迄に本文が在るとする（整形仕様 8.3.4 の句点としない点）
	bool HasAttached = false;
	for(size_t Idx = 1, Stack = 0; Idx < Boundaries.size(); ++Idx) {
		const SentenceBoundary &Prior = Boundaries[Idx - 1];
		SentenceBoundary &Boundary = Boundaries[Idx];
		while(Stack < StackStarts.size() && StackStarts[Stack] <= Prior.Pos) ++Stack;
		const bool IsSameBody =
		Prior.LineBegin == Boundary.LineBegin && (Stack == StackStarts.size() || StackStarts[Stack] > Boundary.Pos);
		HasAttached = IsSameBody && (HasAttached || Prior.IsAttached);
		Boundary.HasBody = Boundary.HasBody || HasAttached;
	}
	// 同じ区切子の連なりの中で次の文末の記号が続く記号か（連なりの境界は連なりの後ろの１つとする，整形仕様 8.3.4）
	std::vector<bool> IsRunInner(Boundaries.size());
	// 区切子の連なりの決定は，文境界と文区切の後の文字種の選択・空白の整理が共有する唯一の決定とする（整形仕様 8.3.2）
	if(HasQuestion || Changes) {
		// 分割の後の本文と同じく，除く句点を読まず，文を改める句点（後ろが句点か，最初の句点又は連なりの終わり迄が疑問符・感嘆符と空白だけの物を除く）で次の一区切を始める
		const auto GetPeriods = [&] -> std::vector<unsigned char> {
			std::vector<unsigned char> Marks(Text.size(), 0);
			for(size_t Idx = 0; Idx < Boundaries.size(); ++Idx) {
				const SentenceBoundary &Boundary = Boundaries[Idx];
				if(!Boundary.IsPeriod) continue;
				// 空白はスペース・タブ・全角スペース（整形仕様 8.3.2）
				const size_t After = SkipRunSpaces(Text, Protected, Boundary.MarkEnd, Text.size());
				// 論理行の始まりから記号迄が文末記号・句点と空白だけの句点は文を改めない（整形仕様 8.3.2 の文区切）
				const bool IsBreak = !Boundary.IsEnclosed && Boundary.HasBody && !(
					Idx + 1 < Boundaries.size() && Boundaries[Idx + 1].Pos == After &&
					(Boundaries[Idx + 1].IsPeriod || IsQuestionAt(After) && IsMarkAfterPoints(Text, Protected, After, MarkKnown))
				);
				// 除かない句点の後ろで文を改める時は，分割で除く其の後ろの空白の最初の字で改める（隙間無く続く字の前では改めない，整形仕様 5.1.1）
				const size_t MarkBegin = Boundary.IsRemoved ? Boundary.Pos : Boundary.MarkEnd;
				const size_t MarkEnd = Boundary.IsRemoved ? Boundary.MarkEnd : MarkBegin + GetRunSpaceWidth(Text, MarkBegin);
				if(MarkBegin == MarkEnd || !Boundary.IsRemoved && !IsBreak) continue;
				std::fill(Marks.begin() + MarkBegin, Marks.begin() + MarkEnd, 1);
				Marks[MarkBegin] = IsBreak ? 2 : 1;
			}
			// 除く句点と，文を改める句点・空白の標識の返戻
			return Marks;
		};
		std::vector<SeparatorDecision> Runs;
		std::vector<SeparatorChange> Decided = FindSeparatorChanges(
			DecisionRules,
			DocRules,
			Text,
			StackMarker,
			EnclosedStarts,
			Protected,
			GetPeriods(),
			Roles,
			HasQuestion ? &Runs : nullptr,
			IsReferenceChar,
			CanWiden
		);
		if(Changes) *Changes = std::move(Decided);
		// 連なりの決定の文境界への反映（境界数と連なりの数の和に比例）
		const auto ApplyRuns = [&] -> void {
			// 文末記号と連なりの前向きの対応付
			size_t Cursor = 0;
			for(size_t Idx = 0; Idx < Boundaries.size(); ++Idx) {
				SentenceBoundary &Boundary = Boundaries[Idx];
				// 区間に本文の無い句点は，連なりの残りの字を其の後ろの境界の前へ保つ（整形仕様 8.3.2 の文区切）
				if(!IsQuestionAt(Boundary.Pos) && Boundary.HasBody) continue;
				while(Cursor < Runs.size() && Runs[Cursor].End <= Boundary.Pos) ++Cursor;
				if(Cursor == Runs.size() || Boundary.Pos < Runs[Cursor].Begin) {
					Boundary.IsSentenceEnd = false;
					continue;
				}
				const SeparatorDecision &Run = Runs[Cursor];
				const RunKind Kind = Run.Kind;
				if(Kind != RunKind::Half && Kind != RunKind::Wide) {
					Boundary.IsSentenceEnd = false;
					continue;
				}
				// 変換後の連なりは，全角なら其の位置で文末，半角なら後ろに空白・行末又は閉じが続く（半角の区切子の後ろへ補う空白を含む）場合に文末
				// 連なりの中の次の文末の記号迄，又は連なりの終わり迄を１つの記号とし，文の分割で記号の後の読点・区切子も転写する
				const size_t Next = Idx + 1 < Boundaries.size() && Boundaries[Idx + 1].Pos < Run.End ? Boundaries[Idx + 1].Pos : Run.End;
				Boundary.IsSentenceEnd = !Boundary.IsAttached;
				Boundary.RunEnd = Boundary.Next = Next;
				IsRunInner[Idx] = Next < Run.End;
			}
			// 終了
			return;
		};
		ApplyRuns();
	}
	// 文末記号・句点の外の字（保持範囲の字を含む）かの判定
	const auto IsBodyAt = [&Text, &Protected](const size_t At) -> bool {
		// 保持範囲の字は空白以外を本文とする
		if(Protected[At]) return !std::isspace(static_cast<unsigned char>(Text[At]));
		size_t End = At;
		char32_t Point = 0;
		// 読めない字と，空白・改行以外の字かの返戻
		return !TextEdit::IsUtf8Decoded(Text, End, Point) || !IsBlankPoint(Point);
	};
	// 後続の本文位置と外側の文末位置の共有（文末記号・句点としない記号の字は本文の字とし，文末位置は連なりの終わりとする，整形仕様 8.3.2）
	std::vector<size_t> FollowingBody(Text.size() + 1, Text.size()), FollowingEnd(Boundaries.size() + 1, Text.size());
	for(size_t End = Text.size(), Mark = Boundaries.size(); End;) {
		const size_t Begin = GetCharacterStart(Text, End);
		while(Mark && Boundaries[Mark - 1].Pos > Begin) --Mark;
		const bool IsEndMark = Mark && Boundaries[Mark - 1].Pos == Begin && Boundaries[Mark - 1].IsSentenceEnd;
		const size_t Next = !IsEndMark && IsBodyAt(Begin) ? Begin : FollowingBody[End];
		std::fill(FollowingBody.begin() + Begin, FollowingBody.begin() + End, Next);
		End = Begin;
	}
	for(size_t Idx = Boundaries.size(); Idx--;) {
		const SentenceBoundary &Boundary = Boundaries[Idx];
		FollowingEnd[Idx] =
		Boundary.IsSentenceEnd && !Boundary.IsEnclosed && !IsRunInner[Idx] ? Boundary.RunEnd : FollowingEnd[Idx + 1];
	}
	// 範囲の字が文末記号・句点と空白だけか（範囲の長さに比例）
	const auto HasOnlyMarks = [&Text](size_t At, const size_t End) -> bool {
		while(At < End) {
			const size_t Width = GetSentenceMarkWidth(Text, At) + GetRunSpaceWidth(Text, At);
			// 文末記号・句点と空白以外の字を含む事の返戻
			if(!Width) return false;
			At += Width;
		}
		// 文末記号・句点と空白だけである事の返戻
		return true;
	};
	// 記号から其の区切子の連なりの終わり迄が文末記号・句点と空白だけか（連なりの後ろの区切子を含む文末記号でないか，連なりの字数に比例）
	const auto IsMarksOnly = [&HasOnlyMarks, &Boundaries, &IsRunInner](size_t Idx) -> bool {
		const size_t Begin = Boundaries[Idx].Pos;
		while(IsRunInner[Idx]) ++Idx;
		// 連なりの終わり迄の字の判定の返戻
		return HasOnlyMarks(Begin, Boundaries[Idx].RunEnd);
	};
	size_t StackCursor = 0;
	// 文末記号・句点の後ろを境界とし，空白だけを挟んで続く文末記号・句点と纏めて実際に改行を置く後続の位置を共有する
	for(size_t First = 0; First < Boundaries.size();) {
		size_t Last = First;
		bool IsSplit = false;
		while(true) {
			SentenceBoundary &Boundary = Boundaries[Last];
			IsSplit = IsSplit || Boundary.IsSentenceEnd && !Boundary.IsEnclosed;
			Boundary.Next = SkipRunSpaces(Text, Protected, Boundary.Next, Boundary.LineEnd);
			if(
				!Boundary.IsSentenceEnd || Last + 1 == Boundaries.size() || !Boundaries[Last + 1].IsSentenceEnd ||
				Boundary.LineEnd != Boundaries[Last + 1].LineEnd || Boundary.Next != Boundaries[Last + 1].Pos ||
				!IsRunInner[Last] && !IsMarksOnly(Last + 1)
			) break;
			++Last;
		}
		SentenceBoundary &Boundary = Boundaries[Last];
		// 論理行の始まりから境界迄と，境界から次の境界又は行末（行末へ積んだ記号の前を含む）迄の何方かに本文の字が無ければ，記号だけの論理行を作らない為に其の境界を置かない
		// 不透明なバイトを含む範囲の前又は後ろに隙間の無い境界も，其処へ改行を加えない為に置かず（整形仕様 5.1.1），行末へ積む本文では，後ろの記号（空白の後の物，整形仕様 8.5.5）の前で新たな行を作らない
		while(StackCursor < StackStarts.size() && StackStarts[StackCursor] < Boundary.Next) ++StackCursor;
		const size_t LogicalEnd =
		StackCursor == StackStarts.size() ? Boundary.LineEnd : std::min(StackStarts[StackCursor], Boundary.LineEnd);
		const bool HasFollowingBody = FollowingBody[Boundary.Next] < std::min(LogicalEnd, FollowingEnd[Last + 1]);
		Boundary.IsSplit = IsSplit && (Boundaries[First].HasBody || Boundary.HasBody || !IsMarksOnly(Last)) && HasFollowingBody && (
			Boundary.RunEnd < Boundary.Next ?
			!GetStackedMarkerSize(MarkerRules, StackMarker, Text.substr(Boundary.Next)) :
			Protected[Boundary.RunEnd - 1] != OpaqueMark && Protected[Boundary.Next] != OpaqueMark
		);
		First = Last + 1;
	}
	// 除いた句点の直前と直後の字から，其の位置へ半角スペースを置くか（整形仕様 8.3.2，規約で除く空白は空白整理が除く）
	const auto ShouldPlaceSpace = [&](const size_t Begin, const size_t End) -> bool {
		// 論理行の端の返戻
		if(!Begin || Text[Begin - 1] == '\n' || End == Text.size() || Text[End] == '\n') return false;
		const size_t Start = GetCharacterStart(Text, Begin);
		size_t PriorEnd = Start, NextEnd = End;
		char32_t Prior = 0, Next = 0;
		TextEdit::IsUtf8Decoded(Text, PriorEnd, Prior);
		TextEdit::IsUtf8Decoded(Text, NextEnd, Next);
		// 空白に接する句点の返戻
		if(IsBlankPoint(Prior) || IsBlankPoint(Next)) return false;
		// 後の字（区切子は選んだ文字種の字）で始まる本文
		std::string_view Tail = Text.substr(End);
		if(Changes) {
			const std::vector<SeparatorChange>::const_iterator Change = std::ranges::lower_bound(*Changes, End, {}, &SeparatorChange::Pos);
			if(Change != Changes->end() && Change->Pos == End) Tail = Change->GetSelectedMark();
		}
		// 保持範囲の字と区切子としない字は，空白整理と同じく語の字とする
		Prior = ReadSpacingPoint(Text, Protected, Start);
		Next = ReadSpacingPoint(Text, Protected, End);
		// 離す２字か，何れも区切子の字でなく開きの後でも閉じの前でもない２字かの返戻
		return ShouldStayApart(DecisionRules.CodeExamples, Escapes, Text.substr(0, Begin), Tail, false, IsReference(End)) ||
		!IsLeadingSeparator(Prior) && !IsLeadingSeparator(Next) && Roles[Start] != 1 && Roles[End] != 2;
	};
	// 隙間無く又は空白を挟んで続く除く句点を纏めて１つとし，後ろで論理行を分けない物の空白を決める
	for(size_t First = 0, Last = 0; First < Boundaries.size(); First = ++Last) {
		if(!Boundaries[First].IsRemoved) continue;
		while(
			Last + 1 < Boundaries.size() && Boundaries[Last + 1].IsRemoved && !Boundaries[Last].IsSplit &&
			Boundaries[Last].Next == Boundaries[Last + 1].Pos && HasOnlyMarks(Boundaries[Last].MarkEnd, Boundaries[Last].Next)
		) Boundaries[Last++].HasNextPeriod = true;
		Boundaries[Last].IsSpace = !Boundaries[Last].IsSplit && ShouldPlaceSpace(Boundaries[First].Pos, Boundaries[Last].MarkEnd);
	}
	// 位置順の句点除去・空白保持・文区切の返戻
	return Boundaries;
}

/**
 * 本文の末尾の句点の始まりの取得関数（整形仕様 8.3）
 * 本文の正規化と同じ文境界の判定で，末尾に続く句点の列の始まりを求める
 * 本文長 N に対し O(N + 1)
 * @param Text 保護範囲を持たない本文
 * @return 末尾の句点の列の始まり（句点が無ければ `Text.size()`）
 * @throws std::bad_alloc 作業表のメモリーを確保出来ない場合
 * @throws std::length_error 作業表の要素数が格納先の上限を超える場合
 */
size_t CommentNormalizer::GetTrailingPeriodStart(const std::string_view Text) {
	const std::vector<unsigned char> Protected(Text.size(), 0); // 保護範囲の無い標識
	const std::vector<SentenceBoundary> Boundaries = FindSentenceBoundaries(nullptr, Text, {}, Protected, false, {});
	size_t End = Text.size();
	for(size_t Idx = Boundaries.size(); Idx-- && Boundaries[Idx].MarkEnd == End && Boundaries[Idx].IsPeriod;) {
		End = Boundaries[Idx].Pos;
	}
	// 末尾の句点の列の始まりの返戻
	return End;
}

/**
 * 言語の使う行記法の開始記号（`//!` 等，前のメンバーのドキュメントの頭を含む）の長さの取得関数
 * 記法の登録数と記号の長さの和 K に対し O(K + 1)
 * @param Rules 投影済の記法
 * @param Rest 記号を読む位置から始まる本文の残り
 * @return 記号の長さ（行記法の記号で始まらなければ０）
 */
size_t CommentNormalizer::GetLineSymbolSize(const Core::NotationRules &Rules, const std::string_view Rest) {
	// 行記法の記号でない本文の返戻
	if(
		const Core::CommentOutputForm *const Plain = Rules.GetAdoptedFormOf(Core::CommentUse::Plain);
		!Plain || Core::CommentRepository::IsBlockNotation(Plain->Notation) ||
		!Rest.starts_with(Core::CommentRepository::GetOpenerOf(Plain->Notation))
	) return 0;
	const CommentNotation Notation = Core::CommentRepository::NotationOf(Rules, Rest, false);
	const size_t Size = Core::CommentRepository::GetOpenerOf(Notation).size();
	const bool HasHead = Rules.GetDocFormOf(Notation) && Rest.substr(Size).starts_with(Rules.MemberDocHead);
	// 頭を含む記号の長さの返戻
	return Size + (HasHead ? Rules.MemberDocHead.size() : 0);
}

/**
 * 本文の前の，例示の可否を示すマーカーの終わりの取得関数（規約 12.5）
 * マーカーの前には箇条・引用・見出の記号が在って良く，マーカーは後に続く書式の制御を含む
 * 記号・空白・箇条の番号・書式の制御の長さの和 L に対し O(L + 1)（同じ `Unmarked` を渡す照会の全体で，読む記号の列は重ならない）
 * @param Text 本文
 * @param Protected 保護標識
 * @param Begin 論理行の本文の始まり
 * @param Unmarked 後にマーカーが無い事を前の照会で確かめた記号の列の終わり（読んだ列の終わりへ進める，引継がない照会は `nullptr`）
 * @return マーカーの終わり（マーカーで始まらない本文は `std::string_view::npos`）
 */
size_t CommentNormalizer::GetExampleMarkEnd(
	const std::string_view Text,
	const std::span<const unsigned char> Protected,
	const size_t Begin,
	size_t *const Unmarked
) {
	// 前の照会で読んだ記号の列の途中から始まり，マーカーの無い本文の返戻
	if(Unmarked && Begin < *Unmarked) return std::string_view::npos;
	size_t At = SkipRunSpaces(Text, Protected, Begin, Text.size()), End = std::string_view::npos;
	while(At < Text.size()) {
		if(const size_t Size = Core::DocCommentReader::GetListMarkSize(Text.substr(At))) At += Size;
		else if(Text[At] == '>' || Text[At] == '#') ++At;
		else {
			char32_t Point = 0;
			if(!TextEdit::IsUtf8Decoded(Text, At, Point) || !IsExampleMark(Point)) break;
			for(size_t Next = At; Next < Text.size() && TextEdit::IsUtf8Decoded(Text, Next, Point) && IsFormatControl(Point);) At = Next;
			End = At;
		}
		At = SkipRunSpaces(Text, Protected, At, Text.size());
	}
	if(Unmarked) *Unmarked = At;
	// 最後のマーカーの終わりの返戻
	return End;
}

/**
 * 論理行の本文の前に続く記号と説明項目の見出の終わりの取得関数（規約 11.2，12.5，整形仕様 8.3.2）
 * 記号は，前のメンバーのドキュメントの記号の一部の頭，言語の使う行記法の記号（コメントの中のコメント，記号の最後の字を繰り返す飾りを含む）と，例示の可否を示すマーカーとする
 * 見出は，ドキュメントの説明項目の記法と引数，其れ等に付く記号とする
 * 記号・見出の後の空白は本文との区切であり，本文の空白として詰めない
 * 記号と其の後の空白の長さ L，記法の登録数と記号の長さの和 K，論理行の長さ N と見出の照合費用 Q に対し O((L + 1)(K + 1) + N + Q)
 * @param Rules 投影済の記法
 * @param MemberHead 論理行を始め得る，前のメンバーのドキュメントの記号の一部の頭（其の他の論理行は空）
 * @param Text 本文
 * @param Protected 保護標識
 * @param LineBegin 論理行の始まり
 * @param IsDoc ドキュメントの本文か
 * @param Unmarked 行末迄の入力からマーカーの在る時だけ位置を返す照会で引継ぐ，後にマーカーが無い記号の列の終わり（其の他の照会は `nullptr`）
 * @return 最後の記号又は見出の終わり（何れでも始まらない論理行は `std::string_view::npos`）
 * @throws std::bad_alloc 見出の照合に必要なメモリーを確保出来ない場合
 * @throws std::length_error 作業文字列の長さが上限を超える場合
 */
size_t CommentNormalizer::GetBodyHeadEnd(
	const Core::NotationRules &Rules,
	const std::string_view MemberHead,
	const std::string_view Text,
	const std::span<const unsigned char> Protected,
	const size_t LineBegin,
	const bool IsDoc,
	size_t *const Unmarked
) {
	size_t End = LineBegin + (Text.substr(LineBegin).starts_with(MemberHead) ? MemberHead.size() : 0);
	size_t At = SkipRunSpaces(Text, Protected, End, Text.size());
	while(const size_t Size = GetLineSymbolSize(Rules, Text.substr(At))) {
		End = std::min(Text.find_first_not_of(Text[At + Size - 1], At + Size), Text.size());
		At = SkipRunSpaces(Text, Protected, End, Text.size());
	}
	if(IsDoc) {
		const std::string_view Line = Text.substr(End, Unmarked ? std::string_view::npos : Text.find('\n', End) - End);
		size_t ItemEnd = End + GetLeadingBodyStart(Rules, Line, Protected.subspan(End, Line.size()), true);
		// 箇条の仮引数名は保護済の名前と説明の区切迄を見出とする（整形仕様 8.3.2）
		if(
			const size_t Size = Core::DocCommentReader::GetListMarkSize(Line);
			Size && ItemEnd == End &&
			Core::VocabularyOf(Rules.Vocabulary, Core::DocDescription::Param).Form == Core::DocItemForm::HeadingList
		) {
			size_t Name = SkipRunSpaces(Text, Protected, End + Size, Text.size());
			if(Name < Text.size() && Protected[Name]) {
				while(Name < Text.size() && Protected[Name] && Text[Name] != '\n') ++Name;
				Name = SkipRunSpaces(Text, Protected, Name, Text.size());
				if(Text.substr(Name).starts_with("- ") || Text.substr(Name).starts_with(':')) ItemEnd = Name + 1;
			}
		}
		while(const size_t Width = ItemEnd > End ? GetSpaceWidthBefore(Text, ItemEnd) : 0) ItemEnd -= Width;
		End = ItemEnd;
	}
	const size_t MarkEnd = GetExampleMarkEnd(Text, Protected, End, Unmarked);
	// マーカーの終わりの返戻
	if(Unmarked || MarkEnd != std::string_view::npos) return MarkEnd;
	// 記号・見出の終わりか，何れも無い事の返戻
	return End > LineBegin ? End : std::string_view::npos;
}

/**
 * 行末へ積んだ論理行の開始記号の長さの取得関数（整形仕様 8.5.5）
 * 記録自身の記法の記号と，同じ行へ集まった他の記録が持ち得る，言語の使う行記法の記号を読む
 * 直後に半角スペースの無い記号は積んだ記号でなく本文の字とする
 * 記法の登録数と記号の長さの和 K に対し O(K + 1)
 * @param Rules 投影済の記法
 * @param StackMarker 記録自身の行末へ積む記号（積まない本文は空）
 * @param Rest 記号を読む位置から始まる本文の残り
 * @return 記号と其の後の半角スペース１つの長さ（積んだ記号で始まらなければ 0）
 */
size_t CommentNormalizer::GetStackedMarkerSize(
	const Core::NotationRules &Rules,
	const std::string_view StackMarker,
	const std::string_view Rest
) {
	// 積まない本文の返戻
	if(StackMarker.empty()) return 0;
	// 記録自身の記号の長さの返戻
	if(Rest.starts_with(StackMarker)) return StackMarker.size();
	const size_t Size = GetLineSymbolSize(Rules, Rest);
	// 半角スペースの続く記号の長さの返戻
	return Size && Rest.substr(Size).starts_with(' ') ? Size + 1 : 0;
}

/**
 * 行末へ積む記法の論理行の，記号の一部の頭の終わりの取得関数（整形仕様 8.3.2，8.5）
 * 頭は前のメンバーのドキュメントの記号の一部（Doxygen の `//!<` 等の `<`）とする
 * 頭の長さ H と積む記号の長さ M に対し O(H + M + 1)
 * @param Rules 投影済の記法
 * @param StackMarker 記録自身の行末へ積む記号（積まない本文は空）
 * @param Text 本文
 * @param LineBegin 論理行の始まり
 * @return 頭の終わり（頭の無い論理行は `LineBegin`）
 */
size_t CommentNormalizer::GetSymbolHeadEnd(
	const Core::NotationRules &Rules,
	const std::string_view StackMarker,
	const std::string_view Text,
	const size_t LineBegin
) {
	const std::string_view Head = Rules.MemberDocHead;
	const bool HasHead = !Head.empty() && StackMarker.substr(0, StackMarker.find_last_not_of(' ') + 1).ends_with(Head) &&
	Text.substr(LineBegin).starts_with(Head);
	// 頭の終わりの返戻
	return LineBegin + (HasHead ? Head.size() : 0);
}

/**
 * 行末へ積む記法の論理行の本文の始まりの取得関数（整形仕様 8.3.2，8.5）
 * 前のメンバーのドキュメントの頭と其の後の空白は，記号の一部として本文に含めない
 * 頭の後の空白の長さ W と積む記号の長さ M に対し O(W + M + 1)
 * @param Rules 投影済の記法
 * @param StackMarker 記録自身の行末へ積む記号（積まない本文は空）
 * @param Text 本文
 * @param LineBegin 論理行の始まり
 * @return 本文の始まり（頭の無い論理行は `LineBegin`）
 */
size_t CommentNormalizer::GetSymbolBodyStart(
	const Core::NotationRules &Rules,
	const std::string_view StackMarker,
	const std::string_view Text,
	const size_t LineBegin
) {
	const size_t HeadEnd = GetSymbolHeadEnd(Rules, StackMarker, Text, LineBegin);
	// 頭と其の後の空白の直後の返戻
	return HeadEnd == LineBegin ? LineBegin : SkipRunSpaces(Text, {}, HeadEnd, Text.size());
}

/**
 * 論理行を区切る記号かの判定関数
 * @return 積んだ論理行の記号で，前の論理行の本文の字としない物なら `true`
 */
bool CommentNormalizer::StackedMarker::IsSeparator() const {
	// 本文の字としない記号の有無の返戻
	return Size && !IsBody;
}

/**
 * 論理行の区切の位置に在る，行末へ積んだ論理行の開始記号の読取関数（整形仕様 8.5.5）
 * 行末へ積む本文では，空白の後の記号と，出力で空白の後に為る記号（行頭の区切子の除去で論理行の本文の先頭に為る物と，後ろを文境界とする文末記号・句点の直後の物）を読む
 * 行末へ積まない本文（統合・変換する通常コメント）では，記録自身の記号の内，前後に本文の字が在る空白の後の物だけを読む
 * 空の論理行は出力に残らない為，直後に別の積んだ記号が続く記号と，論理行の終わりに在る記号は，前の論理行の本文の字とする
 * 本文の字とする記号は，前の空白が全角の記号に接して除かれても同じ物として読む為，全角の記号の直後の物も読む（整形仕様 8.3.2）
 * 記法の登録数，記号の長さ，記号の後の空白の長さと，直前の空白・区切子の列の長さの和 K に対し O(K + 1)（論理行の頭から読み直さず，１つの論理行の全ての候補で，記法の登録数と記号の長さの和と本文長の積に比例する）
 * @param Rules 投影済の記法
 * @param StackMarker 記録自身の行末へ積む記号（積まない本文は空）
 * @param IsStacked 行末へ積む本文か
 * @param Text 本文
 * @param LineBegin 読む位置を含む論理行の始まり（行末へ積んだ論理行は其の記号の後）
 * @param Pos 読む位置
 * @return 記号の長さと，本文の字とする記号か（積んだ記号で始まらなければ長さは０）
 */
CommentNormalizer::StackedMarker CommentNormalizer::ReadStackedMarker(
	const Core::NotationRules &Rules,
	const std::string_view StackMarker,
	const bool IsStacked,
	const std::string_view Text,
	const size_t LineBegin,
	const size_t Pos
) {
	const std::string_view Rest = Text.substr(Pos);
	const size_t StackedSize = IsStacked || Rest.starts_with(StackMarker) ? GetStackedMarkerSize(Rules, StackMarker, Rest) : 0;
	const size_t Size = StackedSize || !IsStacked || StackMarker.empty() ? StackedSize : GetLineSymbolSize(Rules, Rest);
	// 積んだ記号でも論理行の終わりの記号でもない位置の返戻
	if(!Size || !StackedSize && Size < Rest.size() && Rest[Size] != '\n') return {};
	const std::string_view Body = Rest.substr(SkipRunSpaces(Rest, {}, Size, Rest.size())); // 記号の後の空白を除いた残り
	const StackedMarker Marker{Size, !StackedSize || GetStackedMarkerSize(Rules, StackMarker, Body)};
	const size_t Head = GetSymbolHeadEnd(Rules, StackMarker, Text, LineBegin);
	size_t Before = Pos; // 記号の前の空白の始まり
	while(const size_t Width = Before > Head ? GetSpaceWidthBefore(Text, Before) : 0) Before -= Width;
	// 行末へ積まない本文の，前後に本文の字が在る記号の返戻
	if(!IsStacked) {
		return Marker.IsSeparator() && Before > Head && Before < Pos && !Body.empty() && Body.front() != '\n' ?
		Marker :
		StackedMarker();
	}
	char32_t Prior = 0;
	if(size_t At = Before > Head ? GetCharacterStart(Text, Before) : Before; At < Before) TextEdit::IsUtf8Decoded(Text, At, Prior);
	// 空白の後の記号と，全角の記号の直後の本文の字とする記号の返戻
	if(Before < Pos || Marker.IsBody && IsFullWidthMark(Prior)) return Marker;
	// 記号の直前から，隙間無く又は空白を挟んで続く区切子の列（整形仕様 8.3.2，8.3.4）を記号の一部の頭の後迄読む
	bool IsAdjacent = true, IsPeriodEnd = false; // 記号へ隙間無く続く列の中か // 後ろに続く字が，半角の点を句点とする空白・句点か
	for(size_t At = Pos; At > Head;) {
		const size_t Start = GetCharacterStart(Text, At);
		size_t End = Start;
		char32_t Point = 0;
		const bool IsSpace = GetRunSpaceWidth(Text, Start);
		// 区切子の字でない字と句点としない半角の点の後の，本文の字とする記号の返戻
		if(!TextEdit::IsUtf8Decoded(Text, End, Point) || !IsSpace && !IsLeadingSeparator(Point) || Point == '.' && !IsPeriodEnd) {
			return {};
		}
		// 文境界の直後の記号の返戻
		if(IsAdjacent && GetSentenceMarkWidth(Text, Start)) return Marker;
		IsAdjacent = IsAdjacent && !IsSpace;
		IsPeriodEnd = IsSpace || Point == '.' || Point == 0XFF0E || Point == 0X3002;
		At = Start;
	}
	// 行頭の区切子の除去で論理行の本文の先頭に為る記号の返戻
	return Marker;
}

/**
 * 区切子の文字種と後ろの空白の正規化関数（整形仕様 8.3）
 * 文区切の前に連なり毎に１度だけ決めた変更を，文区切の後の本文へ転写する
 * 本文長 N，区切子の数 C，形式の綴り・行記法の記号の長さと記法の登録数の和 M，説明項目の見出の照合費用の和 Q に対し O((N + C + 1)(M + 1) + Q)
 * @param Rules 投影済の記法
 * @param Escapes 形式の記法が `\` でエスケープする綴り（通常コメントは空）
 * @param Text UTF-8 を確認済の本文
 * @param StackMarker 行末へ積んだ次の文の始まりのテキスト（論理行の区切として読む，積まない本文は空）
 * @param MemberHead 前のメンバーのドキュメントの記号の一部の頭（其の他の本文は空）
 * @param HasSymbolLines 最初の論理行の他の論理行も，記号の一部の頭で始まるか
 * @param IsDoc ドキュメントの本文か
 * @param Protected 同じ本文世代のコードの保護標識（書換に合わせて更新する）
 * @param IsPlain 対応の無い括弧の標識（転写に追従する）
 * @param Changes 文区切の後の本文の位置へ移した区切子の変更（位置の昇順）
 * @throws std::bad_alloc 読点と転写する本文のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・作業表の要素数が格納先の上限を超える場合
 */
void CommentNormalizer::NormalizeSeparators(
	const Core::NotationRules &Rules,
	const std::span<const std::string_view> Escapes,
	std::string &Text,
	const std::string_view StackMarker,
	const std::string_view MemberHead,
	const bool HasSymbolLines,
	const bool IsDoc,
	std::vector<unsigned char> &Protected,
	std::vector<bool> &IsPlain,
	const std::span<const SeparatorChange> Changes
) {
	// 書き換える区切子の無い本文の終了
	if(Changes.empty()) return;
	// 原文と保護標識を，区切子の幅の変更も含めて１度で転写
	std::string Output;
	std::vector<unsigned char> OutputProtected;
	std::vector<bool> IsOutputPlain;
	Output.reserve(Text.size());
	OutputProtected.reserve(Text.size());
	// 転写済の原文の終わりと，論理行の本文の前に続く記号・説明項目の見出の終わり（何れも無い論理行は `npos`）
	size_t Copied = 0, HeadEnd = GetBodyHeadEnd(Rules, MemberHead, Text, Protected, 0, IsDoc);
	for(const SeparatorChange &Change : Changes) {
		if(
			const size_t Break = std::string_view(Text).substr(Copied, Change.Pos - Copied).rfind('\n');
			Break != std::string_view::npos
		) HeadEnd = GetBodyHeadEnd(Rules, HasSymbolLines ? MemberHead : std::string_view(), Text, Protected, Copied + Break + 1, IsDoc);
		Output.append(Text, Copied, Change.Pos - Copied);
		OutputProtected.insert(OutputProtected.end(), Protected.begin() + Copied, Protected.begin() + Change.Pos);
		IsOutputPlain.insert(IsOutputPlain.end(), IsPlain.begin() + Copied, IsPlain.begin() + Change.Pos);
		if(Change.IsKept) {
			// 区切子としない連なりの字と範囲の字は変えず，字と密着を保つ様に保護する（範囲の標識は残る）
			Output.append(Text, Change.Pos, Change.Width);
			Copied = Change.Pos + Change.Width;
			OutputProtected.resize(Output.size(), Protected[Change.Pos] | KeptMark);
			IsOutputPlain.resize(Output.size());
			continue;
		}
		// 区切子の前の非保護のスペース・全角スペース（整えた字と同じ字，整形仕様 8.3.2）と全角の区切子の後の非保護の区切空白の除去
		size_t Left = Output.size();
		while(const size_t Width = !Left || OutputProtected[Left - 1] ? 0 : GetTrimmedSpaceWidthBefore(Output, Left)) Left -= Width;
		// 記号・説明項目の見出と本文の区切の空白（規約 11.2），選んだ文字種の区切子と離す２字を成す字の後ろの空白と，不透明なバイトを含む範囲と全角の区切子の間の空白は保つ（整形仕様 5.1.1，8.3.2）
		const std::string_view Mark = Change.GetSelectedMark();
		const bool IsReference = Protected[Change.Pos] & ReferenceMark;
		if(
			!Left || Left + Change.Pos - Output.size() != HeadEnd && !(Change.IsWide && OutputProtected[Left - 1] == OpaqueMark) &&
			!ShouldStayApart(Rules.CodeExamples, Escapes, std::string_view(Output).substr(0, Left), Mark, true, IsReference)
		) {
			Output.resize(Left);
			OutputProtected.resize(Left);
			IsOutputPlain.resize(Left);
		}
		// 文字参照は元の綴りと標識の儘とし，前後の空白だけを整える
		Output += IsReference ? std::string_view(Text).substr(Change.Pos, Change.Width) : Mark;
		OutputProtected.resize(Output.size(), Protected[Change.Pos]);
		Copied = Change.Pos + Change.Width;
		if(Change.IsWide) {
			size_t After = Copied;
			// 全角の区切子の後ろの空白（スペース・全角スペース）は除く
			while(After < Text.size() && Text[After] != '\t' && !Protected[After]) {
				const size_t Width = GetRunSpaceWidth(Text, After);
				if(!Width) break;
				After += Width;
			}
			// 行末へ積んだ記号の前の論理行の区切の空白は本文の空白でなく保ち，不透明なバイトを含む範囲との間の空白も保つ（整形仕様 5.1.1，8.5）
			if(
				After == Text.size() || Protected[After] != OpaqueMark &&
				(Protected[After] || !GetStackedMarkerSize(Rules, StackMarker, std::string_view(Text).substr(After)))
			) Copied = After;
		// 半角の区切子の後ろの空白は，同じ論理行に続く，連なりの決定で読んだ直後の字で判定する（整形仕様 8.3.2）
		} else if(Copied < Text.size() && Text[Copied] != '\n' && IsSpacedAfterHalfSeparator(Change.Follow)) Output += ' ';
		OutputProtected.resize(Output.size(), 0);
		IsOutputPlain.resize(Output.size());
	}
	Output.append(Text, Copied, Text.size() - Copied);
	OutputProtected.insert(OutputProtected.end(), Protected.begin() + Copied, Protected.end());
	IsOutputPlain.insert(IsOutputPlain.end(), IsPlain.begin() + Copied, IsPlain.end());
	Text = std::move(Output);
	Protected = std::move(OutputProtected);
	IsPlain = std::move(IsOutputPlain);
	// 終了
	return;
}

/**
 * コメント本文の空白の正規化関数（規約の半角と全角の境界のスペースの規則を本文へ適用する）
 * 保持範囲は種類毎に読み，コード例・トークン・数式・値の字は半角の語の字とし，ドキュメントの構造に接する空白は整えない（整形仕様 8.3.2）
 * 離す２字の間の空白は除かない
 * 文字参照は表す字で判定し，元の綴りの儘転写する（整形仕様 8.3.2）
 * 不透明なバイトを含む範囲は，前後へ空白を足さず，前後の U+0080 以上の字との間の空白を除かない（整形仕様 5.1.1）
 * 本文のバイト数 N，記法の登録数とタグの開始記号・形式の綴り・積む記号のバイト数の和 M，登録語長 W と固定した名前数 R，説明項目の見出の照合費用の和 Q に対し O((M + W + log R)(N + 1) + Q)
 * @param Rules 投影済の記法（行コメントの登録形の判定条件とコード例の書式）
 * @param Escapes 形式の記法が `\` でエスケープする綴り（通常コメントは空）
 * @param Text 対象テキスト（破壊的に書き換えられる）
 * @param StackMarker 行末へ積んだ次の文の始まりのテキスト（論理行の区切として読む，積まない本文は空）
 * @param CanBeEncodingHeader 処理系がエンコーディング宣言を読む頭部に置かれ得る本文か（偽なら宣言の新設を照合しない）
 * @param TagMarks ドキュメントのタグ・ディレクティブを始める字（項目を持たない通常コメントは空）
 * @param MemberHead 前のメンバーのドキュメントの記号の一部の頭（其の他の本文は空）
 * @param HasSymbolLines 最初の論理行の他の論理行も，記号の一部の頭で始まるか
 * @param IsDoc ドキュメントの本文か
 * @param IsPlain 括弧類としない対応の無い半角の括弧の標識（本文と同じ長さ）
 * @param Protected コードの保護標識（書換に合わせて更新される）
 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
void CommentNormalizer::NormalizeSpaces(
	const Core::NotationRules &Rules,
	const std::span<const std::string_view> Escapes,
	std::string &Text,
	const std::string_view StackMarker,
	const bool CanBeEncodingHeader,
	const std::string_view TagMarks,
	const std::string_view MemberHead,
	const bool HasSymbolLines,
	const bool IsDoc,
	const std::vector<bool> &IsPlain,
	std::vector<unsigned char> &Protected
) {
	// 括弧・引用符・カンマ・セミコロン以外の半角可視文字を語の続きとして判定
	const auto IsWordChar = [](const unsigned char Char) -> bool {
		// 半角の語の続きの字かの返戻
		return Char >= '!' && Char <= '~' && std::string_view("()[]{}\"'`,;").find(Char) == std::string_view::npos;
	};
	// 文字参照を表す字で読む本文と其の標識（参照が無ければ元の本文）
	std::vector<bool> IsRefPlain;
	std::vector<unsigned char> RefProtected;
	const std::optional<LexemeReading> Refs = ReadSpacingReferences(Rules, Text, IsPlain, Protected, IsRefPlain, RefProtected);
	const std::string_view Read = Refs ? std::string_view(Refs->Text) : std::string_view(Text);
	const std::vector<bool> &IsPlainRead = Refs ? IsRefPlain : IsPlain;
	const std::span<const unsigned char> ReadProtected = Refs ? std::span<const unsigned char>(RefProtected) : Protected;
	const auto GetOriginal = [&Refs](const size_t At) -> size_t {
		// 読んだ位置に当たる元の位置の返戻
		return Refs ? Refs->OriginalOffsets[At] : At;
	};
	// 位置から始まる半角の語が字（英字・表音文字）を含むか
	const auto HasLetterAt = [&Read, &IsWordChar](size_t Pos) -> bool {
		// 位置から続く半角の語の字の走査
		for(
			char32_t Point = 0;
			Pos < Read.size() && TextEdit::IsUtf8Decoded(Read, Pos, Point) &&
			(Point < 0X80 ? IsWordChar(static_cast<char>(Point)) : IsPhoneticLetter(Point));
		// 字を含む語である事の返戻
		) if(Point > 0X7F || std::isalpha(static_cast<unsigned char>(Point))) return true;
		// 字を含まない語である事の返戻
		return false;
	};
	std::string Output;
	// 正規化後位置別の保護標識
	std::vector<unsigned char> OutputProtected;
	bool HasChanges = false;
	size_t Copied = 0;
	// 変更が確定する迄は原文の連続範囲を参照し，最初の変更時だけ転写先を作る
	const auto Materialize = [&] -> void {
		// 転写先を作成済の場合の終了
		if(HasChanges) return;
		Output.reserve(Text.size() + (Text.size() >> 4)); // 空白の補完用に原文の１／１６の余裕
		OutputProtected.reserve(Output.capacity());
		Output.append(Text, 0, Copied);
		OutputProtected.insert(OutputProtected.end(), Protected.begin(), Protected.begin() + Copied);
		HasChanges = true;
		// 終了
		return;
	};
	// 判定時点で転写済と同じ本文の接頭範囲の参照
	const auto Written = [&] -> std::string_view {
		// 遅延中は原文，変更後は転写先の同じ範囲の返戻
		return HasChanges ? std::string_view(Output) : std::string_view(Text).substr(0, Copied);
	};
	// 読んだ範囲に当たる原文範囲と保護標識の同時転写
	const auto Emit = [&](const size_t ReadBegin, const size_t ReadEnd) -> void {
		const size_t Begin = GetOriginal(ReadBegin), End = GetOriginal(ReadEnd);
		// 原文範囲と保護標識の転写
		if(!HasChanges && Begin == Copied) Copied = End;
		else {
			Materialize();
			Output.append(Text, Begin, End - Begin);
			OutputProtected.insert(OutputProtected.end(), Protected.begin() + Begin, Protected.begin() + End);
		}
		// 終了
		return;
	};
	// 補完済空白の転写
	const auto EmitSpace = [&] -> void {
		// 空白の追記
		Materialize();
		Output += ' ';
		// 挿入空白の非保護標識追加
		OutputProtected.push_back(0);
		// 終了
		return;
	};
	// 直前に空白を挟まずに書いた本文の字（行頭と空白の後は 0）
	char32_t Last = 0;
	// 直前文字の種類（対応の無い括弧・コードの保持範囲・ドキュメントの構造・直後へ空白を補わない字）・半角語と，英字を含む語の状態
	bool IsLastPlain = false, IsLastCode = false, IsLastStructure = false, IsLastTight = false, IsLastWord = false;
	bool HasLetterWord = false;
	// 半角語の始点（語の `>` と記法の `>` を区別）と，論理行の本文の前に続く記号・説明項目の見出の終わり（何れも無い論理行は `npos`）
	size_t WordStart = 0, HeadEnd = std::string_view::npos;
	// 本文のコードポイント毎の空白と保護範囲の走査
	for(size_t Pos = 0; Pos < Read.size();) {
		if(!Pos || Read[Pos - 1] == '\n') {
			Last = 0;
			IsLastStructure = IsLastTight = IsLastCode = IsLastWord = IsLastPlain = false;
			HeadEnd =
			GetBodyHeadEnd(Rules, !Pos || HasSymbolLines ? MemberHead : std::string_view(), Text, Protected, GetOriginal(Pos), IsDoc);
		}
		const unsigned char Char = Read[Pos];
		const size_t Start = Pos;
		// 半角の空白と，半角へ揃える全角スペースの幅
		const auto GetBodySpaceWidth = [&Read, &ReadProtected](const size_t At) -> size_t {
			// 保護範囲の外の空白の幅の返戻
			return ReadProtected[At] ? 0 : Read[At] == ' ' ? 1 : Read.compare(At, 3, "　") ? 0 : 3;
		};
		if(GetBodySpaceWidth(Pos)) {
			bool IsHalfWidthRun = true;
			while(Pos < Read.size()) {
				const size_t Width = GetBodySpaceWidth(Pos);
				if(!Width) break;
				IsHalfWidthRun = IsHalfWidthRun && Width == 1;
				Pos += Width;
			}
			// 不透明なバイトを含む範囲と，前後の U+0080 以上の字との間の空白か
			const bool IsOpaqueGap =
			Start && Pos < Read.size() && (ReadProtected[Start - 1] == OpaqueMark || ReadProtected[Pos] == OpaqueMark) &&
			static_cast<unsigned char>(Read[Start - 1]) > 0X7F && static_cast<unsigned char>(Read[Pos]) > 0X7F;
			// ドキュメントの構造の周辺，本文との区切である記号・説明項目の見出の後（整形仕様 8.3.2，8.5.2）と行末へ積んだ記号の前（整形仕様 8.5.5）は縮約に留め，半角の区切子の前と日本語字・全角記号間の不要な空白を，離す２字の間を除いて除去
			if(
				const bool IsRemovable = Last && GetOriginal(Start) != HeadEnd &&
				!(HeadEnd != std::string_view::npos && GetOriginal(Start) < HeadEnd && IsExampleMark(Last)) && !IsOpaqueGap &&
				Pos < Read.size() && Read[Pos] != '\n' && !IsLastStructure && !(ReadProtected[Pos] & StructureMark) &&
				(ReadProtected[Pos] || !GetStackedMarkerSize(Rules, StackMarker, Read.substr(Pos)));
				IsRemovable && !(
					CanBeEncodingHeader &&
					Core::CommentRepository::WouldJoinEncodingDecl(Rules.OutputForms.Conditions, Text, GetOriginal(Start), GetOriginal(Pos))
				) &&
				IsBodySpaceRemovable(Last, ReadSpacingPoint(Read, ReadProtected, Pos), Written(), TagMarks, IsLastPlain, IsPlainRead[Pos]) &&
				!ShouldStayApart(
					Rules.CodeExamples,
					Escapes,
					Read.substr(0, Start),
					Read.substr(Pos),
					true,
					Protected[GetOriginal(Pos)] & ReferenceMark
				)
			) continue;
			// 行末へ積んだ記号の後のマーカーの後の空白も，本文との区切として保つ
			if(
				const size_t Size = Pos < Read.size() && !ReadProtected[Pos] ? GetStackedMarkerSize(Rules, StackMarker, Read.substr(Pos)) : 0;
				Size
			) HeadEnd = GetBodyHeadEnd(Rules, {}, Text, Protected, GetOriginal(Pos) + Size, IsDoc);
			// 行末を除く連続空白の半角の空白１文字への縮約
			if(!Last || Pos >= Read.size() || Read[Pos] == '\n') Emit(Start, Pos);
			else if(IsHalfWidthRun) Emit(Start, Start + 1);
			else EmitSpace();
			Last = 0;
			IsLastStructure = IsLastTight = IsLastCode = IsLastWord = IsLastPlain = false;
			continue;
		}
		char32_t Point = 0;
		if(!TextEdit::IsUtf8Decoded(Read, Pos, Point)) Pos = Start + 1;
		// 書式の制御は字の判定を前の字の儘に引き継ぐ（`❤️OK` は `❤` と `O` の間）
		if(IsFormatControl(Point)) {
			Emit(Start, Pos);
			continue;
		}
		// 句点としない半角の点は，前を半角の語の字とし，直後の密着を保つ（後の空白は前後の字との境界に従って整える，整形仕様 8.3.2）
		const bool IsPoint = ReadProtected[Start] & AttachedPoint, IsFullWidthLast = !IsLastTight && IsFullWidthWord(Last);
		if(Char == '\n' || ReadProtected[Start] && !IsPoint) {
			// コードの保持範囲は全角の語の字との境界へ空白を補い，其の他の保護した文字は原文の儘転写
			const bool IsCode = ReadProtected[Start] & CodeMarks;
			if(IsCode && IsFullWidthLast) EmitSpace();
			Emit(Start, Pos);
			Last = Char == '\n' ? 0 : ReadSpacingPoint(Read, ReadProtected, Start);
			IsLastCode = IsCode;
			IsLastStructure = ReadProtected[Start] & StructureMark;
			IsLastTight = !IsCode;
			IsLastPlain = IsLastWord = false;
			continue;
		}
		// 半角語・半角括弧と全角字の境界への空白の補完
		const bool IsWord = !IsPoint && (Point < 0X80 ? IsWordChar(Char) : IsPhoneticLetter(Point) || IsHalfWidthQuantityMark(Point));
		if(IsWord && !IsLastWord) {
			// 新しい半角語の英字保持有無
			HasLetterWord = HasLetterAt(Start) || IsHalfWidthQuantityMark(Point);
			WordStart = Start;
		}
		// 前の語の端（英数字・`C++` の記号，`vector<int>` の様に英数字で始まる語の `>`）
		const bool IsLastWordEdge = IsWordEdgeChar(Last) || Last == '>' && IsAlnumAt(Read, WordStart, false);
		// 英字・数字を含む半角の語と全角の語の境界の空白（数との間へ空白を置かない単位記号の前は除き，全角へ揃えない半角の数字も全角の語との間を区切る）
		// 対応の無い半角の括弧は括弧類とせず半角の語とする為，括弧の外側の空白でなく全角の字との境界の空白を補う（整形仕様 8.3）
		const bool IsBracket = !IsPlainRead[Start] && (Char == '(' || Char == '{' || Char == '[');
		const bool ShouldInsert = Last && (
			IsFullWidthWord(Point) && (
				IsLastCode || IsLastPlain || Last == ')' || Last == ']' || Last == '}' || IsLastWord && IsLastWordEdge &&
				(HasLetterWord || IsHalfWidthQuantityMark(Last) || GetUnicodeAlnumKind(Last) == UnicodeAlnumKind::Number)
			) || IsFullWidthLast && (
				ReadProtected[Start] == AttachedPoint || IsWord && (HasLetterWord || GetUnicodeAlnumKind(Point) == UnicodeAlnumKind::Number) &&
				(std::isalnum(Char) || Char == '_' || Point > 0X7F || IsHalfWidthQuantityMark(Point)) &&
				!(IsTightUnitMark(Point) && GetUnicodeAlnumKind(Last) == UnicodeAlnumKind::Number) || IsBracket || IsPlainRead[Start]
			)
		);
		// 本文の前のマーカーと本文の境界は，文字種に依る空白の対象としない
		if(ShouldInsert && (GetOriginal(Start) != HeadEnd || !IsExampleMark(Last))) EmitSpace();
		Emit(Start, Pos);
		Last = Point;
		IsLastPlain = IsPlainRead[Start];
		// 通常文字転写後の保護状態解除
		IsLastStructure = IsLastTight = IsLastCode = false;
		// 句点としない半角の点も語の続きとし，点の直後から同じ半角語を再走査しない
		IsLastWord = IsPoint ? IsLastWord : IsWord;
	}
	if(!HasChanges && Copied != Text.size()) Materialize();
	if(HasChanges) {
		Text = std::move(Output);
		Protected = std::move(OutputProtected);
	}
	// 終了
	return;
}

/**
 * 記録の数の取得関数
 * @return ビューが持つ記録の数
 */
size_t ReadOnlyCommentView::GetSize() const {
	// 記録の数の返戻
	return Selection.empty() ? Records.size() : Selection.size();
}

/**
 * 所属するグループの取得関数
 * @param Idx 記録の位置
 * @return ビューが与える所属又は記録のグループ（単独の記録は `NoCommentGroup`）
 */
Core::CommentGroupId ReadOnlyCommentView::GetGroup(const size_t Idx) const {
	const size_t At = Selection.empty() ? Idx : Selection[Idx];
	// 所属するグループの返戻
	return Groups.empty() ? Records[At].Format.Group : Groups[At];
}

/**
 * ドキュメントとして読む記録かの判定関数
 * 所属の確定前は入力の記法がドキュメント形式を持つかで読み，確定後はビューが与える所属で読む（整形仕様 8.3，8.4）
 * @param Idx 記録の位置
 * @return ドキュメントとして読む記録なら `true`
 */
bool ReadOnlyCommentView::IsDoc(const size_t Idx) const {
	const size_t At = Selection.empty() ? Idx : Selection[Idx];
	// 所属又は入力の記法のドキュメント形式の有無の返戻
	return HasDocForm.empty() ? Records[At].Format.InputDocument.has_value() : HasDocForm[At];
}

/**
 * 囲みのコード例を読む記録かの判定関数
 * ドキュメントは出力の記法のドキュメント形式（通常コメントの記法では言語の採用形式）の定義に従い，通常コメントは形式に依らず読む（整形仕様 8.3.2）
 * @param Idx 記録の位置
 * @return 囲みのコード例を読む記録なら `true`
 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
 */
bool ReadOnlyCommentView::IsReadingFences(const size_t Idx) const {
	const CommentRecord &Record = Records[Selection.empty() ? Idx : Selection[Idx]];
	const Core::NotationRules &Rules = Core::CommentRepository::GetRulesOf(Record);
	// 通常コメントか，囲みのコード例を読むドキュメント形式かの返戻
	return !IsDoc(Idx) || Rules.IsReadingFences(Rules.GetDocFormOf(Core::CommentRepository::GetOutputNotationOf(Record)));
}

/**
 * 同じ本文世代の共有構造の記録位置の取得関数
 * O(1)
 * @param Idx 記録の位置
 * @return 未変更の本文が参照する前の構造の位置（本文変更時は無）
 */
std::optional<size_t> ReadOnlyCommentView::GetStructureIndex(const size_t Idx) const {
	// 前の構造の記録位置の返戻
	return Records[Selection.empty() ? Idx : Selection[Idx]].StructureIndex;
}

/**
 * 原文での順の取得関数
 * @param Idx 記録の位置
 * @return 原文での順
 */
size_t ReadOnlyCommentView::GetOrder(const size_t Idx) const {
	// 原文での順の返戻
	return Records[Selection.empty() ? Idx : Selection[Idx]].OriginalOrder;
}

/**
 * 本文の取得関数
 * @param Idx 記録の位置
 * @return 記号を除いた本文
 */
std::string_view ReadOnlyCommentView::GetText(const size_t Idx) const {
	// 本文の返戻
	return Records[Selection.empty() ? Idx : Selection[Idx]].Text;
}

/**
 * 本文を変更せずに独立した後続文の開始位置を得る関数
 * 括弧・クォート内はインラインタグも含めて分けない
 * ドキュメントの説明文の文字参照は，正規化の段と同じく表す字で読む（整形仕様 8.3.2）
 * 文境界の収集費用 Q，本文長 N と固定した名前数 R に対し O(Q + N log R)
 * @param Text 記号を除いた本文
 * @param Protected 同じ本文世代の共有構造の保護標識（文字参照の標識を含む）
 * @param DocRules ドキュメントの本文として読む記法（通常の本文なら無い）
 * @param BodyStarts 括弧・クォートの対応を引き継がない本文の始まり（昇順，空なら全体を１つの本文とする）
 * @param CanWiden 出力のエンコーディングが全角の区切子を表せるか（表せなければ区切子を全角へ変えない，整形仕様 5.1.1）
 * @return 括弧・引用・インラインタグを継がない後続文の開始位置
 * @throws std::bad_alloc 文境界と位置のメモリーを確保出来ない場合
 * @throws std::length_error 文境界又は位置の要素数が格納先の上限を超える場合
 */
std::vector<size_t> CommentNormalizer::GetSentenceStarts(
	const std::string_view Text,
	const std::span<const unsigned char> Protected,
	const Core::NotationRules *const DocRules,
	const std::span<const size_t> BodyStarts,
	const bool CanWiden
) {
	// ドキュメントの説明文の文字参照を表す字で読む本文と其の保持範囲（参照の標識を除いた保持範囲で参照を読む）
	std::optional<LexemeReading> Refs;
	std::vector<unsigned char> ReadCode;
	std::vector<bool> IsReferenceChar;
	std::vector<size_t> ReadStarts;
	if(DocRules && IsReadingReferences(*DocRules) && Text.find('&') != std::string_view::npos) {
		std::vector<unsigned char> Code(Protected.begin(), Protected.end());
		for(unsigned char &Mask : Code) Mask &= static_cast<unsigned char>(~ReferenceMark);
		Refs = ReadCharacterReferences(*DocRules, Text, Code, ReadCode);
		if(Refs) {
			IsReferenceChar.reserve(Refs->Text.size());
			for(size_t Pos = 0; Pos < Refs->Text.size(); ++Pos) {
				// 参照を読んだ字（元の綴りが `&` で始まり１バイトでない字）
				IsReferenceChar.push_back(
					Text[Refs->OriginalOffsets[Pos]] == '&' && Refs->OriginalOffsets[Pos + 1] != Refs->OriginalOffsets[Pos] + 1
				);
			}
			ReadStarts.reserve(BodyStarts.size());
			size_t Cursor = 0;
			for(const size_t Start : BodyStarts) {
				while(Cursor < Refs->Text.size() && Refs->OriginalOffsets[Cursor] < Start) ++Cursor;
				ReadStarts.push_back(Cursor);
			}
		}
	}
	const std::string_view Read = Refs ? std::string_view(Refs->Text) : Text;
	const std::span<const unsigned char> ReadProtected = Refs ? std::span<const unsigned char>(ReadCode) : Protected;
	const std::span<const size_t> ReadBodyStarts = Refs ? std::span<const size_t>(ReadStarts) : BodyStarts;
	// 本文毎の括弧・クォートの対応（通常の本文はタグを読まない）
	const TagReach Tags = DocRules ? TagReach::Lines : TagReach::None;
	SentencePairing Pairing;
	if(!ReadBodyStarts.empty()) {
		PairEnclosures(
			Pairing,
			Read,
			{},
			ReadProtected,
			[ReadBodyStarts] -> std::span<const size_t> {
				// 確定済の本文の始まりの返戻
				return ReadBodyStarts;
			},
			Tags
		);
	}
	// 独立した後続文の開始位置の収集（読んだ本文の位置を元の綴りの位置へ戻す）
	std::vector<size_t> Starts;
	for(
		const SentenceBoundary &Boundary :
		FindSentenceBoundaries(
			DocRules,
			Read,
			{},
			ReadProtected,
			true,
			{Pairing.Pairs, 0},
			Tags,
			{},
			nullptr,
			nullptr,
			{},
			nullptr,
			IsReferenceChar,
			{},
			nullptr,
			CanWiden
		)
	) {
		if(!Boundary.IsSplit) continue;
		if(const size_t Pos = Boundary.Next; Pos < Boundary.LineEnd) Starts.push_back(Refs ? Refs->OriginalOffsets[Pos] : Pos);
	}
	// 後続文の開始位置の返戻
	return Starts;
}

/**
 * 不透明なバイトを含む範囲の標識の取得関数（整形仕様 5.1.1）
 * 不透明なバイトは元のエンコーディングの字の境界を決めれない為，全角スペースでない U+0080 以上の字と隙間無く続く範囲を１つに纏める
 * 本文のバイト数 N に対し O(N + 1)
 * @param Text 本文
 * @param OpaqueBase 不透明なバイトを表した字の先頭（読まなければ０）
 * @return 本文の位置毎の標識（範囲の字は `OpaqueMark`，其の他は０，範囲が無ければ空）
 * @throws std::bad_alloc 標識のメモリーを確保出来ない場合
 */
std::vector<unsigned char> CommentNormalizer::GetOpaqueMarks(const std::string_view Text, const char32_t OpaqueBase) {
	std::vector<unsigned char> Marks;
	for(size_t Pos = 0; OpaqueBase && Pos < Text.size();) {
		const size_t Begin = Pos;
		bool HasOpaque = false;
		while(Pos < Text.size() && static_cast<unsigned char>(Text[Pos]) > 0X7F) {
			size_t End = Pos;
			char32_t Point = 0;
			if(!TextEdit::IsUtf8Decoded(Text, End, Point)) End = Pos + 1;
			else if(Point == 0X3000) break;
			HasOpaque = HasOpaque || Point >= OpaqueBase && Point - OpaqueBase < 0X80;
			Pos = End;
		}
		if(HasOpaque) {
			Marks.resize(Text.size(), 0);
			std::fill(Marks.begin() + Begin, Marks.begin() + Pos, OpaqueMark);
		}
		// 範囲を終える字の読飛し
		if(Pos < Text.size()) Pos = GetCharacterEnd(Text, Pos);
	}
	// 範囲の標識の返戻
	return Marks;
}

/**
 * コメント内コードの保護範囲取得関数
 * 採用したコード記法から，本文中のコード例を判定する（整形仕様 8.3，8.4）
 * 囲みのコード例は，ドキュメントでは形式の定義が持つ時だけ読み，通常コメントでは形式に依らず保持範囲とする（整形仕様 8.3 の表）
 * ドキュメント・通常コメントとも行頭の空白の全てを区切空白とする（囲みのコード例の中の行も同じ）
 * コード例の保護は区切空白の後から始め，区切空白は出力の記法の区切へ揃える（整形仕様 8.5）
 * 囲みのコード例の開閉は論理行を単位とし，行末へ積んだ記号も論理行の区切として読む（整形仕様 8.5.5）
 * ドキュメントの説明項目の引数はドキュメントの構造として保護し，括弧書は中身ごと保護する（整形仕様 8.3.4）
 * 引数の括弧が行内で閉じず，次の説明項目の前迄の後の行で閉じれば，其の閉じを含む引数の終わり迄を引数とする（整形仕様 8.3.2）
 * 本文のバイト数 N，コード記法・仮引数のタグ・名前のマーカー・積む記号の登録テキストの総バイト数 M に対し期待 O((M + 1)(N + 1))
 * @param Rules 文法のコード例の書式と仮引数のタグ・名前のマーカーを持つ記法
 * @param Text 記号を除いた本文の論理行（改行で繋いだ物）
 * @param IsDoc ドキュメントの本文か
 * @param CanOpenFence 囲みのコード例を読む本文か
 * @param Open 本文の終わり迄に終了の無い範囲の出力先（不要なら `nullptr`）
 * @param FenceSplits 文区切で行頭に出る囲みのコード例の開きの位置（分ける位置と開きの始まりの組）の出力先（不要なら `nullptr`）
 * @param Opaque 不透明なバイトを含む範囲と，親が XML では文字参照として読む綴りの標識（何れも無ければ空）
 * @param StackMarker 行末へ積む記号（積まない本文は空）
 * @param CanWiden 出力のエンコーディングが全角の区切子を表せるか（表せなければ区切子を全角へ変えない，整形仕様 5.1.1）
 * @return コード又は其のインデントに属するバイトの保護標識（保持範囲の種類 `CodeRangeKind` の値，保持範囲の外は `Opaque` の値，保護しないバイトは０）
 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
 */
std::vector<unsigned char> CommentNormalizer::GetCodeMask(
	const Core::NotationRules &Rules,
	const std::string_view Text,
	const bool IsDoc,
	const bool CanOpenFence,
	OpenRanges *const Open,
	std::vector<std::pair<size_t, size_t>> *const FenceSplits,
	const std::span<const unsigned char> Opaque,
	const std::string_view StackMarker,
	const bool CanWiden
) {
	// 文法のコード例の書式
	const Core::CodeExampleForms &Forms = Rules.CodeExamples;
	// 論理行の開始・終端の位置の型
	struct LineInfo {
		size_t Start; // 本文中の行開始位置
		size_t End; // 本文中の行終端位置
	};
	// 同じ属性範囲の終端を共有し，引用内では対応する閉引用符の後の終端を使う作業表
	std::vector<size_t> TagEnds;
	// 引用内の閉じを読み飛ばすタグの終端の取得
	const auto TagEnd = [&Text, &TagEnds](const size_t Start) -> size_t {
		// 最初のタグ候補でだけ，接尾範囲の終端を後ろから確定
		if(TagEnds.empty()) {
			TagEnds.resize(Text.size() + 1);
			TagEnds.back() = Text.size();
			// 後続の単引用符・二重引用符の位置（引用の種類に対応する順）
			std::array<size_t, 2> QuoteEnds{Text.size(), Text.size()};
			for(size_t Pos = Text.size(); Pos--;) {
				if(const char Char = Text[Pos]; Char == '\'' || Char == '"') {
					const size_t Kind = Char == '\'' ? 0 : 1, Close = QuoteEnds[Kind];
					TagEnds[Pos] = Close == Text.size() ? Text.size() : TagEnds[Close + 1];
					QuoteEnds[Kind] = Pos;
				} else TagEnds[Pos] = Char == '>' ? Pos : TagEnds[Pos + 1];
			}
		}
		// 引用を開いて居ない開始位置からの終端の返戻
		return TagEnds[Start];
	};
	// 各開始位置から，ネストと引用を読み飛ばした最初の閉括弧を共有する作業表
	std::vector<std::array<size_t, 3>> AnnotationEnds;
	// アノテーション引数の閉括弧の取得（本文長 N に対し初回 O(N)，以降 O(1)）
	const auto AnnotationEnd = [&Text, &AnnotationEnds](const size_t Start) -> size_t {
		// 引用の外・単引用の中・二重引用の中を，後続の確定済の結果から逆順に計算
		if(AnnotationEnds.empty()) {
			AnnotationEnds.resize(Text.size() + 1, {Text.size(), Text.size(), Text.size()});
			for(size_t Pos = Text.size(); Pos--;) {
				std::array<size_t, 3> &Ends = AnnotationEnds[Pos];
				const char Char = Text[Pos];
				const size_t Width = GetEscapeWidth(Text, Pos);
				for(size_t Kind = 1; Kind < Ends.size(); ++Kind) {
					Ends[Kind] = Width ? AnnotationEnds[Pos + Width][Kind] : Char == (Kind == 1 ? '\'' : '"') ? Pos : AnnotationEnds[Pos + 1][Kind];
				}
				const size_t Close =
				Char == '(' ? AnnotationEnds[Pos + 1][0] : Char == '\'' || Char == '"' ? AnnotationEnds[Pos + 1][Char == '\'' ? 1 : 2] : Pos;
				Ends[0] = Char == ')' ? Pos : Close == Text.size() ? Text.size() : AnnotationEnds[Close + 1][0];
			}
		}
		// 未閉鎖を含む探索結果の返戻
		return AnnotationEnds[Start][0];
	};
	// 論理行別の位置情報
	std::vector<LineInfo> Lines;
	for(size_t Start = 0; Start <= Text.size();) {
		const size_t Newline = Text.find('\n', Start), End = Newline == std::string::npos ? Text.size() : Newline;
		Lines.push_back({Start, End});
		if(Newline == std::string::npos) break;
		Start = End + 1;
	}
	// 連結本文位置別のコード標識
	std::vector<unsigned char> Code(Text.size(), 0);
	// 発見済コード範囲の連結本文上の標識への転写
	const auto Protect =
	[&](const size_t Begin, const size_t End, const Core::CodeRangeKind Kind = Core::CodeRangeKind::Other) -> void {
		// コード範囲の種類の保護標識の設定
		std::fill(Code.begin() + Begin, Code.begin() + End, static_cast<unsigned char>(Kind));
		// 終了
		return;
	};
	// 開いて居る囲みのコード例の区切
	FenceState Fence;
	// バッククォートの有無の状態
	bool HasTicks = false;
	// 囲みのコード例を読む物理行の，積んだ記号の位置と長さ（囲みの中の物を含む）と読み終えた数
	std::vector<std::pair<size_t, size_t>> StackMarks;
	size_t MarkedLine = std::string_view::npos, MarkCursor = 0;
	// 囲みのコード例の，閉じる論理行又は物理行の終わり迄の読取と保護（始まりの論理行が囲みを開かなければ読まず，読んだ範囲の終わりを返す）
	// 中の行へ積んだ記号と其の前の空白も，論理行の区切として読んだ上で其の儘保つ
	const auto ReadFence = [&](const size_t Start, const LineInfo &Line) -> size_t {
		// 囲みの中でも開きの区切でもない位置の返戻
		if(const std::string_view Rest = Text.substr(Start); !Fence.Len && !Rest.starts_with("```") && !Rest.starts_with("~~~")) {
			return Start;
		}
		if(!StackMarker.empty() && MarkedLine != Line.Start) {
			MarkedLine = Line.Start;
			StackMarks.clear();
			MarkCursor = 0;
			for(size_t Begin = Line.Start, Pos = Begin; Pos < Line.End;) {
				if(const StackedMarker Marker = ReadStackedMarker(Rules, StackMarker, true, Text, Begin, Pos); Marker.IsSeparator()) {
					StackMarks.emplace_back(Pos, Marker.Size);
					Begin = Pos += Marker.Size;
				} else ++Pos;
			}
		}
		size_t Begin = Start, End = Line.End;
		do {
			// 積んだ記号の前の空白の始まり迄の論理行と，次の論理行の始まり
			while(MarkCursor < StackMarks.size() && StackMarks[MarkCursor].first < Begin) ++MarkCursor;
			size_t Next = Line.End;
			End = Line.End;
			if(MarkCursor < StackMarks.size()) {
				End = StackMarks[MarkCursor].first;
				Next = End + StackMarks[MarkCursor].second;
				while(End > Begin && GetSpaceWidthBefore(Text, End)) End -= GetSpaceWidthBefore(Text, End);
			}
			// 囲みを開かない論理行の返戻
			if(!ReadFenceLine(Fence, Text.substr(Begin, End - Begin), true)) return Start;
			Begin = Next;
		} while(Fence.Len && Begin < Line.End);
		// 閉じた囲みは閉じの論理行迄，開いた儘の囲みは物理行の終わり迄を保護する
		if(Fence.Len) End = Line.End;
		Protect(Start, End, Core::CodeRangeKind::FencedCode);
		// 読んだ範囲の終わりの返戻
		return End;
	};
	// 行頭の区切子の列を読む為の保護の無い標識（開きの候補の行の長さ迄だけ確保する）
	std::vector<unsigned char> Unprotected;
	// 囲コードの行単位での先行保護（入力の論理行を前から順に読み，開いて居ない行は行頭の区切子の除去の後の形で開きを読む，整形仕様 8.3.2）
	for(const LineInfo &Line : Lines) {
		if(!HasTicks) {
			const size_t Tick = Text.substr(Line.Start, Line.End - Line.Start).find('`');
			HasTicks = Tick != std::string_view::npos;
		}
		// 行頭の空白（区切空白）の後の本文の始まり（コード例の保護の始まり）
		const size_t First = std::min(Text.find_first_not_of(" \t", Line.Start), Line.End);
		// 開いて居る囲みのコード例の行の区切空白の後の原文保持
		const size_t Begin = Fence.Len ? ReadFence(First, Line) : First;
		const std::string_view Body = Text.substr(Begin, Line.End - Begin);
		// 開きの区切の字を持たない行の読飛し
		if(!CanOpenFence || Body.find_first_of("`~") == std::string_view::npos) continue;
		// 行頭の区切子の列の後の開き（区切子だけの行は内容の無い行として除く為に開かない）
		if(Unprotected.size() < Body.size()) Unprotected.resize(Body.size(), 0);
		const std::pair<size_t, size_t> Range = GetLeadingSeparators(Rules, Body, Unprotected);
		const size_t Head = Range.first < Range.second && Range.second < Body.size() ? Range.second : 0;
		// 読み終えた範囲の終わり（前の行から開いた囲みの後は論理行の頭でない）
		size_t End = Begin == First ? ReadFence(Begin + Head, Line) : Begin;
		// 積んだ記号の後の開きと，文区切で行頭に出る開き（其の行だけの保持範囲で文の始まりを読み，開きの前で論理行を分ける）
		if(
			!FenceSplits || Text.substr(0, Line.End).find("```", End + 1) == std::string_view::npos &&
			Text.substr(0, Line.End).find("~~~", End + 1) == std::string_view::npos
		) continue;
		const std::vector<unsigned char> LineCode =
		GetCodeMask(Rules, Body, IsDoc, CanOpenFence, nullptr, nullptr, Opaque.empty() ? Opaque : Opaque.subspan(Begin, Body.size()));
		// 論理行の始まりと，其の前で論理行を分ける物か（積んだ記号の後は既に論理行の頭）
		std::vector<std::pair<size_t, bool>> Starts;
		if(!StackMarker.empty()) {
			std::vector<size_t> StackHeads;
			FindSentenceBoundaries(
				IsDoc ? &Rules : nullptr,
				Body,
				StackMarker,
				LineCode,
				false,
				{},
				IsDoc ? TagReach::Line : TagReach::None,
				{},
				&StackHeads,
				&Rules
			);
			for(const size_t Start : StackHeads) {
				const size_t MarkerEnd = Start + GetStackedMarkerSize(Rules, StackMarker, Body.substr(Start));
				Starts.emplace_back(SkipRunSpaces(Body, LineCode, MarkerEnd, Body.size()), false);
			}
		}
		for(const size_t Start : GetSentenceStarts(Body, LineCode, IsDoc ? &Rules : nullptr, {}, CanWiden)) {
			Starts.emplace_back(Start, true);
		}
		std::ranges::sort(Starts);
		for(const auto &[Start, IsSplit] : Starts) {
			if(Begin + Start <= End) continue;
			const std::pair<size_t, size_t> Part =
			GetLeadingSeparators(Rules, Body.substr(Start), std::span<const unsigned char>(LineCode).subspan(Start));
			const size_t Opening = Start + (Part.first < Part.second ? Part.second : 0);
			if(Opening == Body.size()) continue;
			const size_t Next = ReadFence(Begin + Opening, Line);
			if(Next == Begin + Opening) continue;
			if(IsSplit) FenceSplits->emplace_back(Begin + Start, Begin + Opening);
			End = Next;
		}
	}
	// 閉じない囲みのコード例の記録
	if(Open) Open->HasCode = Fence.Len;
	// ドキュメントのコード例のタグ（JSDoc の `@example`）の次の行から次のブロックタグの行の前迄の保護（整形仕様 8.3.4，8.4.6）
	if(IsDoc && !Forms.CodeBlockTags.empty()) {
		bool IsInBlock = false;
		for(const LineInfo &Line : Lines) {
			const size_t First = std::min(Text.find_first_not_of(" \t", Line.Start), Line.End);
			if(First == Line.End || Code[First]) continue;
			if(
				First + 1 < Line.End && Forms.TagMarks.find(Text[First]) != std::string_view::npos &&
				std::isalpha(static_cast<unsigned char>(Text[First + 1]))
			) {
				// ブロックタグの名前
				size_t NameEnd = First + 1;
				while(NameEnd < Line.End && IsIdentifierChar(Text[NameEnd])) ++NameEnd;
				IsInBlock = std::ranges::find(Forms.CodeBlockTags, Text.substr(First + 1, NameEnd - First - 1)) != Forms.CodeBlockTags.end();
				// タグの行の名前の後の中身もコード例とする
				const size_t ContentStart = std::min(Text.find_first_not_of(" \t", NameEnd), Line.End);
				if(IsInBlock && ContentStart < Line.End) Protect(ContentStart, Line.End);
			} else if(IsInBlock) Protect(First, Line.End);
		}
	}
	// ドキュメントの説明項目の引数（タグの後の名前・型・参照先等の語と，JSDoc の `{型}` と `[名=既定値]`，Doxygen の `[in]`，YARD の `[型]` 等の中身を含む括弧書）を保つ（整形仕様 8.3.4 の表のドキュメントの構造）
	const bool HasTagItems = Core::VocabularyOf(Rules.Vocabulary, Core::DocDescription::Other).Form == Core::DocItemForm::Tag;
	// 仮引数の一覧の節の中か（論理行の頭で節の文脈を引き継ぐ）
	bool IsInParamList = false;
	if(IsDoc) for(const LineInfo &Line : Lines) {
		const size_t Head = std::min(Text.find_first_not_of(" \t", Line.Start), Line.End);
		if(Head == Line.End || Code[Head]) continue;
		const std::string_view Item = Text.substr(Head, Line.End - Head);
		// 箇条で書く仮引数の項目の名前を，前後の空白を本文と同じく整える本文の字として保つ（引用した名前はコードスパンとして保つ）
		if(std::string_view Name; Core::DocCommentReader::IsListItemLine(Rules, Item, IsInParamList, &Name) && !Name.empty()) {
			const size_t Begin = static_cast<size_t>(Name.data() - Text.data());
			if(Text[Begin - 1] != '`') std::fill_n(Code.begin() + Begin, Name.size(), KeptMark);
		}
		const size_t ArgsEnd = Head + Core::DocCommentReader::GetDescriptionStart(Rules, Item, Text.substr(Head));
		bool IsInTag = true, ShouldReadArgs = HasTagItems;
		for(size_t Pos = Head; Pos < ArgsEnd; ++Pos) {
			const bool IsSpace = Text[Pos] == ' ' || Text[Pos] == '\t';
			IsInTag = IsInTag && !IsSpace;
			// 括弧の対応が閉じる引数は，行末の空白を除いて中身ごと保ち，閉じない物は字毎に保つ
			if(ShouldReadArgs && !IsInTag && !IsSpace) {
				size_t End = Core::DocCommentReader::GetArgumentEnd(Rules, Text, Pos, Line.End);
				ShouldReadArgs = End;
				if(End <= Line.End) End = std::min(End, ArgsEnd);
				while(Pos < End) {
					const size_t Break = std::min(Text.substr(0, End).find('\n', Pos), End);
					const size_t Length = Core::CommentRepository::TrimTrailingSeparator(Text.substr(Pos, Break - Pos)).size();
					Protect(Pos, Pos + Length, Core::CodeRangeKind::Structure);
					Pos = std::min(Break + 1, End);
				}
				if(End) {
					// 引数の直後の字の読取の継続
					--Pos;
					continue;
				}
			}
			if(Text[Pos] != '{' && Text[Pos] != '[') {
				if(HasTagItems && !IsInTag && !IsSpace) Protect(Pos, Pos + 1, Core::CodeRangeKind::Structure);
				continue;
			}
			const char Open = Text[Pos], Close = Open == '{' ? '}' : ']';
			size_t End = Pos + 1;
			for(size_t Depth = 1; End < ArgsEnd && Depth; ++End) Depth = Depth + (Text[End] == Open) - (Text[End] == Close);
			Protect(Pos, End, Core::CodeRangeKind::Structure);
			Pos = End - 1;
		}
	}
	// 同長の次区切の一括収集に依る反復探索の回避
	std::unordered_map<size_t, size_t> PrevTicks, NextTicks;
	// 概要を要素で表す形式のドキュメントか（説明項目の要素の開始・終了のタグは各項目の本文を区切る，整形仕様 8.3.3）
	const bool IsXmlDoc =
	IsDoc && Core::VocabularyOf(Rules.Vocabulary, Core::DocDescription::Other).Form == Core::DocItemForm::XmlElement;
	// 仮引数の一覧の節の中か（論理行の頭で節の文脈を引き継ぐ）
	bool IsInItemList = false;
	// 論理行が見出又は箇条で書く説明項目で始まるか（見出は仮引数の項目を箇条で書く Markdown の見出の形式の物，コード例の行を除く，整形仕様 8.3.3，8.4.1）
	const auto IsItemHead = [&](const size_t Head) -> bool {
		std::string_view Line = Text.substr(Head, std::min(Text.find('\n', Head), Text.size()) - Head);
		const size_t Lead = std::min(Line.find_first_not_of(" \t"), Line.size());
		Line.remove_prefix(Lead);
		const bool IsHeading = Core::IsHeadingLine(Line) &&
		Core::VocabularyOf(Rules.Vocabulary, Core::DocDescription::Param).Form == Core::DocItemForm::HeadingList;
		// ドキュメントのコード例でない行の，説明項目の箇条か見出かの返戻
		return IsDoc && !Line.empty() && !Code[Head + Lead] &&
		(Core::DocCommentReader::IsListItemLine(Rules, Line, IsInItemList) || IsHeading);
	};
	if(HasTicks) IsItemHead(0);
	// 同一段落内の同長バッククォートの対応付
	for(size_t Pos = 0; HasTicks && Pos < Text.size();) {
		if(Code[Pos]) {
			// コード保護範囲での未対応区切破棄
			PrevTicks.clear();
			++Pos;
		} else if(Text[Pos] == '`') {
			// バッククォート列の終端位置
			size_t End = Pos + 1;
			while(End < Text.size() && Text[End] == '`') ++End;
			// バッククォート区切の長さ
			const size_t Len = End - Pos;
			if(const std::unordered_map<size_t, size_t>::const_iterator Found = PrevTicks.find(Len); Found != PrevTicks.end()) {
				// 開始区切に対応する閉位置の登録
				NextTicks[Found->second] = Pos;
			}
			// 同じ長さの最新開始位置の記録
			PrevTicks[Len] = Pos;
			// 区切列終端への移動
			Pos = End;
		} else {
			if(Text[Pos] == '\n') {
				// 説明項目の境界での未対応区切の破棄（整形仕様 8.4.4）
				const size_t Next = Pos + 1;
				if(IsItemHead(Next) || !Core::DocCommentReader::GetItemTagName(Rules, Text.substr(Next)).empty()) PrevTicks.clear();
			} else if(IsXmlDoc && Text[Pos] == '<') {
				// 説明項目の要素のタグを境界とするコードスパンの区分
				const size_t NameBegin = Pos + 1 + (Pos + 1 < Text.size() && Text[Pos + 1] == '/');
				const size_t NameEnd = std::min(Text.find_first_of(" />\t\n", NameBegin), Text.size());
				if(Core::DocCommentReader::IsItemElement(Rules, Text.substr(NameBegin, NameEnd - NameBegin))) PrevTicks.clear();
			}
			++Pos;
		}
	}
	// 登録した開始バイトだけを候補とし，通常の字でタグの文字列を照合しない
	std::array<uint64_t, 4> InlineHeads{};
	for(const std::string_view Tag : Forms.InlineTags) if(!Tag.empty()) {
		const unsigned char Head = static_cast<unsigned char>(Tag.front());
		InlineHeads[Head >> 6] |= uint64_t{1} << (Head & 63);
	}
	// 区切長の一致するコードスパンとドキュメント用コードタグだけの保護
	// マークアップの開始の再探索を防ぐ終端位置
	size_t MarkupEnd = 0;
	// 最後に求めた記号の連なり（エスケープの判定で共有）
	MarkRun Marks;
	// コード例・数式の対のコマンドの終端の取得関数（終了が無ければ本文の終端）
	const auto GetPairedEnd = [&](const size_t Start, const bool IsEscaped) -> size_t {
		for(const Core::PairedCommand &Command : Forms.PairedCommands) {
			if(Command.Role == Core::PairedCommandRole::Text) continue;
			const size_t After = GetCommandEnd(Forms, Text, Start, Command.Open, IsEscaped);
			// 最初に一致した開始に対応する終了の返戻
			if(After) return std::min(FindPairedClose(Forms, Text, After, Command), Text.size());
		}
		// 対の開始でない事の返戻
		return 0;
	};
	for(size_t Pos = 0; Pos < Text.size();) {
		if(Code[Pos]) {
			++Pos;
			continue;
		}
		// マークアップの開始・終端の記号を，説明文の括弧から分離
		if(Pos >= MarkupEnd && Text[Pos] == '<') for(const auto &[Open, Close] : Forms.MarkupSections) {
			if(Text.compare(Pos, Open.size(), Open)) continue;
			const size_t After = Pos + Open.size(), End = Text.find(Close, After);
			Protect(Pos, After, Core::CodeRangeKind::Structure);
			MarkupEnd = End == std::string_view::npos ? Text.size() : End + Close.size();
			if(End != std::string_view::npos) Protect(End, MarkupEnd, Core::CodeRangeKind::Structure);
			break;
		}
		const unsigned char Byte = static_cast<unsigned char>(Text[Pos]);
		// ドキュメント生成系コード引用の保護範囲への追加
		// ドキュメント用コードタグの開始長
		size_t InlineTag = 0;
		if(InlineHeads[Byte >> 6] >> (Byte & 63) & 1) for(const std::string_view Tag : Forms.InlineTags) {
			if(Tag.empty() || Text.compare(Pos, Tag.size(), Tag)) continue;
			InlineTag = Tag.size();
			break;
		}
		if(
			InlineTag && Pos + InlineTag < Text.size() &&
			(std::isspace(static_cast<unsigned char>(Text[Pos + InlineTag])) || Text[Pos + InlineTag] == '}')
		) {
			// ドキュメント用コードタグの走査位置と波括弧深さ
			size_t End = Pos + 1, Depth = 1;
			while(End < Text.size() && Depth) {
				if(Text[End] == '{') ++Depth;
				else if(Text[End] == '}') --Depth;
				++End;
			}
			if(Depth && Open) Open->HasTag = true;
			// ドキュメント用コードタグ範囲の保護
			Protect(Pos, End, Core::CodeRangeKind::LiteralTag);
			// タグ終端への移動
			Pos = End;
			continue;
		}
		if(Forms.TagMarks.find(Text[Pos]) != std::string_view::npos) {
			const bool IsEscaped = IsEscapedMark(Forms, Text, Pos, Marks);
			if(const size_t End = GetPairedEnd(Pos, IsEscaped)) {
				Protect(Pos, End);
				Pos = End;
				continue;
			}
			// フレームワークが実行時に読むアノテーション引数の括弧範囲の原文保持（名前はアノテーションを始める字からだけ読む）
			size_t NameEnd = Pos + 1;
			if(Text[Pos] == Forms.AnnotationMark) {
				while(NameEnd < Text.size() && (IsIdentifierChar(Text[NameEnd]) || Text[NameEnd] == '\\')) ++NameEnd;
			}
			if(NameEnd > Pos + 1 && NameEnd < Text.size() && Text[NameEnd] == '(') {
				// 各候補に共通する括弧探索の結果の取得
				const size_t Close = AnnotationEnd(NameEnd + 1), End = Close + (Close < Text.size());
				// 閉じない括弧はアノテーションの引数でなく説明文（`CHECK-LABEL: @f(` 等）であり，後続の行のタグを保護へ取り込まない
				if(Close < Text.size()) {
					// アノテーション引数の括弧範囲の保護（記号と名前は説明の先頭のエスケープの対象に残す）
					Protect(NameEnd, End);
					// アノテーション引数終端への移動
					Pos = End;
					continue;
				}
			}
		}
		if(const size_t Width = GetEscapeWidth(Text, Pos)) {
			Pos += Width;
			continue;
		}
		if(Text[Pos] == '`') {
			// 対応する閉マーカーを持つコードスパンだけの保護
			size_t End = Pos + 1;
			while(End < Text.size() && Text[End] == '`') ++End;
			if(const std::unordered_map<size_t, size_t>::const_iterator Next = NextTicks.find(Pos); Next != NextTicks.end()) {
				// コードスパン区切の長さを加えた閉区切直後への拡張
				End = Next->second + (End - Pos);
				// 対応するコードスパンの保護
				Protect(Pos, End, Core::CodeRangeKind::MarkdownCode);
			}
			// コードスパン終端への移動
			Pos = End;
			continue;
		}
		// 内容をテキストの儘読むドキュメントの要素の検出有無
		bool IsTagged = false;
		// 内容をテキストの儘読むドキュメントの要素の同名ネスト数に依る閉位置の決定
		if(Text[Pos] == '<') for(const std::string_view Tag : Forms.CodeElements) {
			if(Text.compare(Pos + 1, Tag.size(), Tag)) continue;
			// 開始タグ名の終端位置
			const size_t NameEnd = Pos + Tag.size() + 1;
			if(NameEnd >= Text.size() || Text[NameEnd] != '>' && Text[NameEnd] != ' ' && Text[NameEnd] != '\t' && Text[NameEnd] != '\n') {
				continue;
			}
			// 開始タグの終端位置
			const size_t OpenEnd = TagEnd(NameEnd);
			if(OpenEnd < Text.size() && Text[OpenEnd - 1] == '/') continue;
			// コード要素の保護終端と同名タグ深さ
			size_t End = Text.size(), Depth = 1;
			for(size_t Scan = OpenEnd < Text.size() ? OpenEnd + 1 : Text.size(); Scan < Text.size();) {
				Scan = Text.find('<', Scan);
				if(Scan == std::string::npos) break;
				if(
					const std::vector<std::pair<std::string_view, std::string_view>>::const_iterator Section = std::ranges::find_if(
						Forms.MarkupSections,
						[&Text, Scan](const std::pair<std::string_view, std::string_view> &Markup) -> bool {
							// 領域の開始かの返戻
							return !Text.compare(Scan, Markup.first.size(), Markup.first);
						}
					); Section != Forms.MarkupSections.end()
				) {
					// 要素の対応付で読み飛ばす領域の閉位置
					const size_t Close = Text.find(Section->second, Scan + Section->first.size());
					Scan = Close == std::string::npos ? Text.size() : Close + Section->second.size();
					continue;
				}
				// 終了タグの該当有無
				const bool IsClosing = Scan + 1 < Text.size() && Text[Scan + 1] == '/';
				// 名前の字で始まらない `<` は比較等の本文の字でタグの候補としない
				if(
					const size_t NameHead = Scan + 1 + IsClosing;
					NameHead >= Text.size() || !std::isalpha(static_cast<unsigned char>(Text[NameHead]))
				) {
					++Scan;
					continue;
				}
				// タグ候補の終端位置
				const size_t Close = TagEnd(Scan + 1);
				if(Close == Text.size()) break;
				if(
					const size_t NameStart = Scan + (IsClosing ? 2 : 1), AfterName = NameStart + Tag.size();
					!Text.compare(NameStart, Tag.size(), Tag) && AfterName <= Close &&
					(AfterName == Close || Text[AfterName] == ' ' || Text[AfterName] == '\t' || Text[AfterName] == '\n')
				) {
					if(IsClosing) --Depth;
					else if(Text[Close - 1] != '/') ++Depth;
				}
				Scan = Close + 1;
				if(!Depth) {
					// 対応する終了タグ直後の記録
					End = Scan;
					break;
				}
			}
			if(Depth && Open) Open->HasCode = true;
			// コード要素の中で始まり，外で閉じる対のコマンドも，未閉鎖の判定と同じ範囲を保つ（整形仕様 8.4.8）
			if(!Forms.PairedCommands.empty()) for(size_t At = Pos; At < End; ++At) {
				if(Forms.TagMarks.find(Text[At]) == std::string_view::npos) continue;
				if(const size_t Close = GetPairedEnd(At, IsEscapedMark(Forms, Text, At, Marks))) {
					End = std::max(End, Close);
					At = Close - 1;
				}
			}
			// HTML コード要素範囲の保護
			Protect(Pos, End);
			// コード要素終端への移動
			Pos = End;
			// HTML コード要素の検出状態設定
			IsTagged = true;
			break;
		}
		if(!IsTagged) Pos = GetCharacterEnd(Text, Pos);
	}
	// 通常コメントの行頭の空白（区切空白）は行を跨ぐ保持範囲にも含めず，出力の記法の区切へ揃える（整形仕様 8.3，8.5）
	if(!IsDoc) for(const LineInfo &Line : Lines) {
		std::fill(Code.begin() + Line.Start, Code.begin() + std::min(Text.find_first_not_of(" \t", Line.Start), Line.End), 0);
	}
	// 不透明なバイトを含む範囲と，親が XML では文字参照として読む綴りの内，コードの保持範囲の外の字の標識
	for(size_t Pos = 0; Pos < Opaque.size(); ++Pos) if(!Code[Pos]) Code[Pos] = Opaque[Pos];
	// 保護標識の返戻
	return Code;
}

/**
 * 記法の定義のコード例の書式の取得関数
 * @param Idx 記録の位置
 * @return 記録が共有する文法のコード例の書式
 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
 */
const Core::CodeExampleForms &ReadOnlyCommentView::GetCodeExamples(const size_t Idx) const {
	// 記法の定義のコード例の書式の返戻
	return Core::CommentRepository::GetRulesOf(Records[Selection.empty() ? Idx : Selection[Idx]]).CodeExamples;
}

/**
 * 出力のエンコーディングが全角の区切子を表せるかの取得関数
 * @return 区切子を全角へ変えれるなら `true`
 */
bool CommentStructure::CanWidenSeparators() const {
	// 世代間で継いだ値の返戻
	return CanWiden;
}

/**
 * 記録の本文のコード例の保護標識の取得関数
 * @param Idx 記録の位置
 * @return 本文の位置別の保護標識（グループに属さない記録は保護しない）
 */
std::span<const unsigned char> CommentStructure::GetCodeMask(const size_t Idx) const {
	// 本文の保護マスクの返戻
	return std::span<const unsigned char>(Records[Idx].Data->Code).subspan(Records[Idx].CodeOffset, Records[Idx].CodeSize);
}

/**
 * 記録の本文の文区切で行頭に出る囲みのコード例の開きの取得関数（整形仕様 8.3.2）
 * グループの開きの数 F に対し O(log F + 記録の開きの数)
 * @param Idx 記録の位置
 * @return 記録の本文上の文の始まりと開きの位置（昇順）
 * @throws std::bad_alloc 位置の格納先を確保出来ない場合
 */
std::vector<std::pair<size_t, size_t>> CommentStructure::GetFenceSplits(const size_t Idx) const {
	const RecordFacts &Record = Records[Idx];
	std::vector<std::pair<size_t, size_t>> Splits;
	for(
		std::vector<std::pair<size_t, size_t>>::const_iterator Split =
		std::ranges::lower_bound(Record.Data->FenceSplits, Record.CodeOffset, {}, &std::pair<size_t, size_t>::first);
		Split != Record.Data->FenceSplits.end() && Split->first < Record.CodeOffset + Record.CodeSize;
		++Split
	) Splits.emplace_back(Split->first - Record.CodeOffset, Split->second - Record.CodeOffset);
	// 記録の本文上の位置の返戻
	return Splits;
}

/**
 * 記録のグループをドキュメントとして読んだかの判定関数
 * @param Idx 記録の位置
 * @return ドキュメントとして読んだグループの記録なら `true`
 */
bool CommentStructure::IsDoc(const size_t Idx) const {
	// 判定に用いた所属の返戻
	return Records[Idx].Data->IsDoc;
}

/**
 * 論理行の端と行末へ積む記号の前置区切の正規化関数
 * 独立・文中の本文は同じバッファーで詰め，行末へ積む本文だけ転写先を持つ
 * 本文長 N と，記法の登録数と記号の長さの和 M に対し O((M + 1)(N + 1))
 * @param Rules 投影済の記法
 * @param Text 正規化中の本文
 * @param Protected 同じ本文世代の保護標識（詰め直す前の位置）
 * @param StackMarker 行末へ積む記号
 * @param IsLineEnd 行末コメントか
 * @throws std::bad_alloc 行末へ積む転写先を確保出来ない場合
 * @throws std::length_error 転写先の長さが上限を超える場合
 */
void CommentNormalizer::FinishBody(
	const Core::NotationRules &Rules,
	std::string &Text,
	const std::span<const unsigned char> Protected,
	const std::string_view StackMarker,
	const bool IsLineEnd
) {
	// コードの範囲の外の行末の空白と，行の終わりに読まない単独の CR の除去（CR はコードの範囲でも除き，出力の改行と CRLF を成さない，生成コードと同じ扱い）
	std::string Output;
	const bool ShouldStack = IsLineEnd && !StackMarker.empty();
	if(ShouldStack) Output.reserve(Text.size());
	size_t Write = 0;
	for(size_t LineStart = 0; LineStart <= Text.size();) {
		const size_t LineEnd = std::min(Text.find('\n', LineStart), Text.size());
		size_t Kept = LineEnd;
		while(Kept > LineStart) {
			if(Text[Kept - 1] == '\r') --Kept;
			else {
				const size_t Width = GetSpaceWidthBefore(Text, Kept);
				if(!Width || Protected[Kept - 1]) break;
				Kept -= Width;
			}
		}
		// 行頭で除く空白はスペース・タブ・全角スペースだけとし，其の他の Unicode の空白 (Zs) は整えない（整形仕様 8.3.2）
		size_t BodyStart = LineStart, ContentStart = LineStart;
		while(ContentStart < Kept) {
			const size_t Width = GetRunSpaceWidth(Text, ContentStart);
			if(!Width) break;
			if(BodyStart == ContentStart && !Protected[ContentStart]) BodyStart += Width;
			ContentStart += Width;
		}
		if(ContentStart == Kept) {
			LineStart = LineEnd + 1;
			continue;
		}
		if(ShouldStack) {
			if(!Output.empty()) Output += '\n';
		} else if(Write) Text[Write++] = '\n';
		// 行末へ積んだ記号の前置区切は，タブが在れば其の数のタブだけ，無ければ半角スペース１つ（行頭と空白を挟まない物を除く，整形仕様 8.1，8.5）
		if(!ShouldStack) {
			// 読取位置より前だけへ移し，本文と制御文字を行単位で其の儘保つ
			if(Write != BodyStart && Kept != BodyStart) {
				std::char_traits<char>::move(Text.data() + Write, Text.data() + BodyStart, Kept - BodyStart);
			}
			Write += Kept - BodyStart;
		} else {
			for(size_t At = BodyStart; At < Kept;) {
				size_t End = At, Tabs = 0;
				while(End < Kept && !Protected[End]) {
					const size_t Width = GetRunSpaceWidth(Text, End);
					if(!Width) break;
					if(Text[End] == '\t') ++Tabs;
					End += Width;
				}
				if(
					End > At && End < Kept && !Protected[End] && ReadStackedMarker(Rules, StackMarker, true, Text, LineStart, End).IsSeparator()
				) Output.append(Tabs ? Tabs : 1, Tabs ? '\t' : ' ');
				else Output.append(Text, At, std::max(End, At + 1) - At);
				At = std::max(End, At + 1);
			}
		}
		if(LineEnd == Text.size()) break;
		LineStart = LineEnd + 1;
	}
	if(ShouldStack) Text = std::move(Output);
	else Text.resize(Write);
	// 終了
	return;
}

/**
 * 文を分ける事で宣言の前に増える行の数の取得関数（整形仕様 5.1.2，8.3）
 * 文境界の数 B に対し O(B)
 * @param Boundaries グループの先頭から宣言を持つ記録迄の文境界の位置順の並び
 * @param Own 宣言を持つ記録の最初の文境界の番号
 * @param DeclStart 宣言の始まりの，其の記録の本文の位置
 * @return 物理行の途中で行を分ける，宣言の前の文境界の数
 */
size_t CommentNormalizer::CountAddedLines(
	const std::span<const SentenceBoundary> Boundaries,
	const size_t Own,
	const size_t DeclStart
) {
	size_t Count = 0;
	for(size_t Idx = 0; Idx < Boundaries.size(); ++Idx) {
		const SentenceBoundary &Boundary = Boundaries[Idx];
		if(Boundary.IsSplit && Boundary.Next < Boundary.LineEnd && (Idx < Own || Boundary.Next <= DeclStart)) ++Count;
	}
	// 増える行の数の返戻
	return Count;
}

/**
 * エンコーディング宣言の読みを保つ為に綴りを残す範囲の取得関数（整形仕様 5.1.2）
 * 宣言の文の頭の区切子と空白を除き，名前の後の区切子を空白を挟まずに続けた形で，処理系が同じ名前を読まない宣言は，前後の字を含む物理行の全体を残す
 * 本文長 N と固定した登録定義の照合費用 R に対し O(N + R)
 * @param Rules 投影済の記法
 * @param Text 正規化の前の本文
 * @param Boundaries 本文の文境界の位置順の並び
 * @param Protected コード・値の保護標識
 * @param Decl 登録語の始まりと名前の範囲
 * @param IsFixedLine 宣言の行を分けず，前の文を同じ行に残すか
 * @return 残す範囲
 * @throws std::bad_alloc 照合用のテキストのメモリーを確保出来ない場合
 * @throws std::length_error 照合用のテキストの長さが格納先の上限を超える場合
 */
std::pair<size_t, size_t> CommentNormalizer::GetEncodingDeclRange(
	const Core::NotationRules &Rules,
	const std::string_view Text,
	const std::span<const SentenceBoundary> Boundaries,
	const std::span<const unsigned char> Protected,
	const Core::CommentRepository::EncodingDecl &Decl,
	const bool IsFixedLine
) {
	// 宣言の物理行と，其の中の宣言の文の範囲
	const size_t LineBegin = Text.rfind('\n', Decl.Start) + 1, LineEnd = std::min(Text.find('\n', Decl.NameEnd), Text.size());
	size_t Begin = LineBegin, End = LineEnd;
	for(const SentenceBoundary &Boundary : Boundaries) if(Boundary.IsSplit) {
		if(Boundary.Next <= Decl.Start) Begin = IsFixedLine ? Begin : std::max(Begin, Boundary.Next);
		else if(Boundary.Pos >= Decl.NameEnd) End = std::min(End, Boundary.MarkEnd);
	}
	Begin += GetLeadingSeparators(Rules, Text.substr(Begin, End - Begin), Protected.subspan(Begin, End - Begin), {}, false).second;
	// 名前の後の空白と句点を除き，其の他の区切子を続けた形
	std::string Written(Core::CommentRepository::GetOpenerOf(CommentNotation::HashLine));
	Written.append(Text, Begin, Decl.NameEnd - Begin);
	size_t Tail = Decl.NameEnd;
	while(Tail < End) {
		const size_t Start = Tail, Space = GetRunSpaceWidth(Text, Tail);
		Tail += Space;
		if(Space) continue;
		char32_t Point = 0;
		if(!TextEdit::IsUtf8Decoded(Text, Tail, Point) || !IsLeadingSeparator(Point)) {
			Tail = Start;
			break;
		}
		if(Point != '.' && Point != U'．' && Point != U'。') Written.append(Text, Start, Tail - Start);
	}
	// 他の字を持つ文と，整えた形でも同じ名前を読む文の，登録語から名前迄の返戻
	if(
		Tail < End || Core::CommentRepository::GetEncodingName(Rules.OutputForms.Conditions, Written) ==
		Text.substr(Decl.NameStart, Decl.NameEnd - Decl.NameStart)
	) return {Decl.Start, Decl.NameEnd};
	// 行末の空白を除く物理行の返戻
	return {LineBegin, Text.find_last_not_of(" \t", LineEnd - 1) + 1};
}

/**
 * コメント本文の正規化関数（読点の文字種の統一・文毎の論理行への分割と句点の除去・空白の規約への正規化・行末へ積んだ記号の前置区切の統一・行末の空白の除去）
 * 処理系が読む注記は投影の段が役割を分け，此処へは通常コメントの本文だけが来る（整形仕様 4.1，8.3）
 * 本文のバイト数 N，タグの開始記号のバイト数 M に対し O((M + 1)(N + 1))
 * @param Rules 投影済のドキュメント記法と名前・型の書式
 * @param Escapes ドキュメント形式の記法が `\` でエスケープする綴り（通常コメントは空）
 * @param Text 記号を除いた本文の論理行（破壊的に書き換えられる）
 * @param Boundaries グループ全体で確定し，此の記録の本文位置へ対応付けた文境界
 * @param StackHeads 原文の行末へ積んだ論理行の記号の位置
 * @param Changes グループ全体で連なり毎に１度だけ決め，此の記録の本文位置へ対応付けた区切子の変更
 * @param Roles 確定済の括弧・クォートの対応の役割
 * @param StackMarker 行末へ積んだ次の文の始まりのテキスト（行記法の記号と空白，囲みは空）
 * @param SymbolHead 最初の論理行が始まる記号の一部の頭（行記法で最初の論理行から分けた行も継ぐ，無ければ空）
 * @param MemberHead 前のメンバーのドキュメントの記号の一部の頭（囲みの物を含む，其の他の記録は空）
 * @param IsLineEnd 行末コメントの本文か（積んだ記号の前置区切を揃える）
 * @param CanBeEncodingHeader 処理系がエンコーディング宣言を読む頭部に置かれ得る本文か
 * @param Tags タグを読む範囲（通常コメントは読まない，別の記録に為る本文は閉じを同じ行の中だけで探す）
 * @param Facts 同じ本文世代で確認済の UTF-8 と読点候補
 * @param Protected コードの保護標識
 * @param IsPlain 括弧類としない対応の無い半角の括弧の標識（本文と同じ長さ）
 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
void CommentNormalizer::NormalizeBody(
	const Core::NotationRules &Rules,
	const std::span<const std::string_view> Escapes,
	std::string &Text,
	const std::span<const SentenceBoundary> Boundaries,
	const std::span<const size_t> StackHeads,
	const std::span<const SeparatorChange> Changes,
	const std::span<const unsigned char> Roles,
	const std::string_view StackMarker,
	const std::string_view SymbolHead,
	const std::string_view MemberHead,
	const bool IsLineEnd,
	const bool CanBeEncodingHeader,
	const TagReach Tags,
	const BodyFacts &Facts,
	std::vector<unsigned char> Protected,
	std::vector<bool> IsPlain
) {
	// 有効な UTF-8 の本文の記号の正規化
	// UTF-8 を確認出来ない本文は３バイトのウィンドウの誤検出を避け，記号の正規化を省く
	if(Facts.IsValidUtf8) {
		// 読んだタグの名前の後から閉じの `>` の前迄（属性と区切）は保持範囲として，文区切の前に確定し，空白・読点の整理で書き換えない（整形仕様 8.3）
		// タグの記号と名前，閉じの `>` は本文の字として前後の空白を整える
		for(size_t LineBegin = 0; Tags != TagReach::None && LineBegin < Text.size();) {
			const size_t LineEnd = std::min(Text.find('\n', LineBegin), Text.size());
			size_t Next = LineEnd + 1;
			for(size_t Pos = LineBegin; Pos < LineEnd; ++Pos) {
				size_t Close = Text.size();
				const size_t NameEnd = Text[Pos] == '<' ? GetTagNameEnd(Text, Protected, Pos, LineEnd, Tags, &Close) : std::string_view::npos;
				if(NameEnd == std::string_view::npos) continue;
				// 行を跨ぐ要素の続きの行の行頭の空白は本文の行頭のインデントとし，保持範囲に含めない
				for(size_t At = NameEnd, Indent = 0; At < Close && At < Text.size(); ++At) {
					if(Text[At] == '\n') Indent = At + 1;
					else if(Indent == At && (Text[At] == ' ' || Text[At] == '\t')) {
						++Indent;
						continue;
					}
					Protected[At] = StructureMark;
				}
				if(Close >= LineEnd) {
					Next = Text.find('\n', Close);
					Next = Next == std::string::npos ? Text.size() : Next + 1;
					break;
				}
				Pos = Close;
			}
			LineBegin = Next;
		}
		// 文境界を先に確定してからの文毎の論理行への分割と句点の除去（整形仕様 8.3）
		std::vector<size_t> WrittenStackHeads;
		std::vector<SeparatorChange> WrittenChanges;
		SplitSentences(
			Rules,
			Text,
			Boundaries,
			StackHeads,
			Roles,
			StackMarker,
			SymbolHead,
			Tags != TagReach::None,
			Protected,
			IsPlain,
			&WrittenStackHeads,
			Changes,
			&WrittenChanges
		);
		// 行末へ積んだ記号の後の空白は記号と本文の区切であり，論理行の先頭と同じく本文の空白として詰めない（整形仕様 8.5）
		if(IsLineEnd && StackMarker.ends_with(' ')) {
			for(const size_t Head : WrittenStackHeads) if(GetSpaceWidthBefore(Text, Head) && !Protected[Head]) {
				// 本文の無い記号の後の空白は，行末の空白として除く
				const size_t BodyStart = Head + GetStackedMarkerSize(Rules, StackMarker, std::string_view(Text).substr(Head));
				if(BodyStart > Head && BodyStart < Text.size() && Text[BodyStart] != '\n') Protected[BodyStart - 1] = StructureMark;
			}
		}
		// 入力の連なりで決めた文字種を転写してからの空白整理（行末へ積まない本文は論理行の区切の記号を持たない）
		const std::string_view LineMarker = IsLineEnd ? StackMarker : std::string_view();
		if(Facts.HasSeparators) {
			NormalizeSeparators(
				Rules,
				Escapes,
				Text,
				LineMarker,
				MemberHead,
				!SymbolHead.empty(),
				Tags != TagReach::None,
				Protected,
				IsPlain,
				WrittenChanges
			);
		}
		NormalizeSpaces(
			Rules,
			Escapes,
			Text,
			LineMarker,
			CanBeEncodingHeader,
			Tags == TagReach::None ? std::string_view() : Rules.CodeExamples.TagMarks,
			MemberHead,
			!SymbolHead.empty(),
			Tags != TagReach::None,
			IsPlain,
			Protected
		);
	}
	FinishBody(Rules, Text, Protected, StackMarker, IsLineEnd);
	// 終了
	return;
}

/**
 * グループ毎の記録の位置の取得関数
 * @return 空でないグループ毎の記録の位置（原文の順）
 */
std::span<const std::vector<size_t>> CommentStructure::GetGroups() const {
	// グループ毎の記録の位置の返戻
	return Groups;
}

/**
 * 行末へ積んだ次の文の始まりのテキストの取得関数
 * @param Record 記号に密着するメンバーの説明の頭を持ち得る記録
 * @param Notation 記号を読む本文の記法（入力又は出力の記法）
 * @return 行記法の記号と空白（行毎の記号を持たない囲み・埋込ドキュメントは空）
 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
 */
std::string CommentNormalizer::GetStackMarkerOf(const CommentRecord &Record, const CommentNotation Notation) {
	// 終端記号を持ち行毎の記号を持たない記法の返戻
	if(!Core::CommentRepository::GetCloserOf(Notation).empty()) return {};
	std::string Marker(Core::CommentRepository::GetOpenerOf(Notation));
	if(
		const Core::NotationRules &Rules = Core::CommentRepository::GetRulesOf(Record);
		Core::CommentRepository::IsMemberDoc(Rules, Record)
	) Marker += Rules.MemberDocHead;
	// 行記法の記号と空白の返戻
	return Marker + ' ';
}

/**
 * 出力で行末へ積む次の文の始まりのテキストの取得関数（整形仕様 8.5.5）
 * 配置の段が採用する行記法で置く行末の囲みは，次の整形で行コメントの記号を区切と読む為，其の行記法の記号とする
 * 本文のバイト数 N，記法の登録語数 W に対し O((W + 1)(N + 1))
 * @param Record コメントの記録
 * @param IsDoc 配置先の説明対象が確定したドキュメントの記録か
 * @return 出力で置く行記法の記号と空白（囲みの儘置く記録は空）
 * @throws FormatLimitExceeded 記法の定義が無い場合
 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
 */
std::string CommentNormalizer::GetOutputStackMarkerOf(const CommentRecord &Record, const bool IsDoc) {
	const CommentNotation Notation = Core::CommentRepository::GetOutputNotationOf(Record);
	if(
		Record.Kind == CommentKind::Trailing && !IsDoc && Core::CommentRepository::IsBlockNotation(Notation) &&
		Core::CommentRepository::GetLinePlacementOf(Record, false) != Core::CommentRepository::LinePlacement::None
	) {
		// 行記法の行末へ積む記号の返戻
		return GetStackMarkerOf(
			Record,
			Core::CommentRepository::GetRulesOf(Record).GetAdoptedFormOf(Core::CommentUse::Plain)->Notation
		);
	}
	// 出力記法の記号の返戻
	return GetStackMarkerOf(Record, Notation);
}

/**
 * 本文構造の判定関数（整形仕様 4.3, 8.3, 8.4, 8.6）
 * 投影済の原文記録をドキュメント位置の確定後に所属（`CommentFormat::Group` 又はビューが与える所属，整形仕様 4.3，4.4）でグループ分けし，本文を改行で繋ぐ
 * コード例の範囲を判定する
 * ビューの記録を読むだけで書き換えず，同じ記法・本文・順序・所属には同じ結果を返す（投影・同期・配置・静的解析・正規化が共有する）
 * 記録の数 C，グループの数 G，記法数 K，本文の長さの和 L，各グループのコード構造の判定費用の和 Q に対し平均 O(C + 256 + G log(K + 1) + L + Q)（整列は２つのキーの基数ソート，共有結果の表は記法と所属で引く）
 * @param View 記録の読取専用のビュー
 * @param Previous 共有する前の本文世代（無ければ初回，不透明なバイトを表した字の先頭，全角の区切子を表せるか，親が XML では文字参照として読む綴りを持つかを継ぐ）
 * @return 変更不能な判定結果
 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
 */
CommentStructure CommentNormalizer::Inspect(const ReadOnlyCommentView &View, const CommentStructure *const Previous) {
	// グループの所属と，前の構造を参照する記録の対応
	CommentStructure Structure;
	Structure.OpaqueBase = Previous ? Previous->OpaqueBase : 0;
	Structure.CanWiden = !Previous || Previous->CanWiden;
	Structure.HasSharedReferences = Previous && Previous->HasSharedReferences;
	Structure.Cache = Previous ? Previous->Cache : nullptr;
	Structure.Groups = GetGroupsOf(View);
	Structure.Records.resize(View.GetSize());
	Structure.RecordGroups.resize(View.GetSize());
	for(size_t GroupIdx = 0; GroupIdx < Structure.Groups.size(); ++GroupIdx) {
		const std::vector<size_t> &Group = Structure.Groups[GroupIdx];
		for(const size_t Idx : Group) Structure.RecordGroups[Idx] = GroupIdx;
		const CommentRecord &Leading = View.Records[View.Selection.empty() ? Group.front() : View.Selection[Group.front()]];
		// 行末へ積んだ記号も論理行の区切として読む（整形仕様 8.5.5）
		std::string StackMarker =
		Leading.Kind == CommentKind::Trailing ? GetOutputStackMarkerOf(Leading, View.IsDoc(Group.front())) : std::string();
		const std::optional<size_t> First = View.GetStructureIndex(Group.front());
		// 記録の並びとコード例の書式と所属が同じ未変更のグループの共有
		bool CanShare = Previous && First;
		if(CanShare) {
			const std::vector<size_t> &Prior = Previous->Groups[Previous->RecordGroups[*First]];
			CanShare = Prior.size() == Group.size() && Previous->Records[*First].Data->Forms == &View.GetCodeExamples(Group.front()) &&
			Previous->Records[*First].Data->IsDoc == View.IsDoc(Group.front()) &&
			Previous->Records[*First].Data->CanOpenFence == View.IsReadingFences(Group.front()) &&
			Previous->Records[*First].Data->StackMarker == StackMarker;
			for(size_t Pos = 0; CanShare && Pos < Group.size(); ++Pos) CanShare = View.GetStructureIndex(Group[Pos]) == Prior[Pos];
			if(CanShare) for(size_t Pos = 0; Pos < Group.size(); ++Pos) Structure.Records[Group[Pos]] = Previous->Records[Prior[Pos]];
		}
		if(CanShare) continue;
		// 変更されたグループだけを連結（各記録の最後にも改行を置く）
		std::string Joined;
		size_t Size = 0;
		for(const size_t Idx : Group) Size += View.GetText(Idx).size() + 1;
		Joined.reserve(Size);
		for(const size_t Idx : Group) {
			const std::string_view Text = View.GetText(Idx);
			CommentStructure::RecordFacts &Record = Structure.Records[Idx];
			Record.CodeOffset = Joined.size();
			Record.CodeSize = Text.size();
			Joined.append(Text).push_back('\n');
		}
		// 同じ記法・所属・本文の判定に成功した，変更不能な結果の共有
		if(!Structure.Cache) Structure.Cache = std::make_shared<CommentStructure::GroupCache>();
		const Core::CodeExampleForms *const Forms = &View.GetCodeExamples(Group.front());
		const bool IsDoc = View.IsDoc(Group.front()), CanOpenFence = View.IsReadingFences(Group.front());
		const std::unordered_map<std::string, CommentStructure::SharedFacts>::iterator Found =
		(*Structure.Cache)[{Forms, IsDoc, CanOpenFence, StackMarker}].try_emplace(std::move(Joined)).first;
		// 初めて読む本文の構造の確定
		if(!Found->second) {
			std::shared_ptr<CommentStructure::GroupFacts> Facts = std::make_shared<CommentStructure::GroupFacts>();
			Facts->Forms = Forms;
			Facts->IsDoc = IsDoc;
			Facts->CanOpenFence = CanOpenFence;
			Facts->StackMarker = std::move(StackMarker);
			// コード例の書式を持つ記法の定義（書式毎に１つ）
			const Core::NotationRules &Rules = Core::CommentRepository::GetRulesOf(Leading);
			std::optional<LexemeReading> Reading;
			const std::string &KeyText = Found->first;
			if(Rules.ShouldDecodeUnicodeEscapes && KeyText.find("\\u") != std::string::npos) {
				Reading = ParseAdapter::ReadUnicodeEscapes(KeyText);
				if(Reading && Reading->Text == KeyText) Reading.reset();
			}
			OpenRanges Open;
			const std::string_view Initial = Reading ? std::string_view(Reading->Text) : std::string_view(KeyText);
			// 不透明なバイトを含む範囲は元の綴りで決め，展開後の本文の同じ字へ移す
			std::vector<unsigned char> Opaque = GetOpaqueMarks(KeyText, Structure.OpaqueBase);
			// 親が XML では文字参照として読む綴りは，ドキュメント形式が表す字で読む物を除き，区切子としない本文の字とする（整形仕様 2.1，8.3.2）
			if(Structure.HasSharedReferences) {
				for(const MarkupReferences::Reference &Ref : MarkupReferences::Read(KeyText, true).References) {
					if(IsDoc && ReadCharacterReference(Rules, KeyText, Ref.Start)) continue;
					Opaque.resize(KeyText.size(), 0);
					std::fill(Opaque.begin() + Ref.Start, Opaque.begin() + Ref.End, KeptMark);
				}
			}
			if(Reading && !Opaque.empty()) {
				std::vector<unsigned char> Mapped(Reading->Text.size(), 0);
				for(size_t Pos = 0; Pos < Mapped.size(); ++Pos) if(Reading->OriginalOffsets[Pos + 1] == Reading->OriginalOffsets[Pos] + 1) {
					Mapped[Pos] = Opaque[Reading->OriginalOffsets[Pos]];
				}
				Opaque = std::move(Mapped);
			}
			std::vector<unsigned char> Code = GetCodeMask(
				Rules,
				Initial,
				Facts->IsDoc,
				Facts->CanOpenFence,
				&Open,
				&Facts->FenceSplits,
				Opaque,
				Facts->StackMarker,
				Structure.CanWiden
			);
			if(Reading) for(std::pair<size_t, size_t> &Split : Facts->FenceSplits) {
				Split = {Reading->OriginalOffsets[Split.first], Reading->OriginalOffsets[Split.second]};
			}
			if(Facts->IsDoc && IsReadingReferences(Rules)) {
				std::vector<unsigned char> ReadCode;
				if(std::optional<LexemeReading> Refs = ReadCharacterReferences(Rules, Initial, Code, ReadCode)) {
					if(Reading) for(size_t &Offset : Refs->OriginalOffsets) Offset = Reading->OriginalOffsets[Offset];
					Facts->ProseReading = std::make_shared<const LexemeReading>(std::move(*Refs));
					Facts->ProseCode = std::move(ReadCode);
				}
			}
			if(Reading) {
				Facts->Reading = std::make_shared<const LexemeReading>(std::move(*Reading));
				Facts->ReadingCode = std::move(Code);
			}
			if(!Facts->Reading && !Facts->ProseReading) Facts->Code = std::move(Code);
			else {
				const LexemeReading &Mapped = Facts->ProseReading ? *Facts->ProseReading : *Facts->Reading;
				const std::vector<unsigned char> &MappedCode = Facts->ProseReading ? Facts->ProseCode : Facts->ReadingCode;
				Facts->Code.resize(KeyText.size(), 0);
				// 展開後の保持範囲を元へ移し，文字参照（保持範囲の外だけで読む）と Unicode エスケープの綴りを保つ
				for(size_t Pos = 0; Pos < Mapped.Text.size(); ++Pos) {
					const size_t Begin = Mapped.OriginalOffsets[Pos], End = Mapped.OriginalOffsets[Pos + 1];
					if(End == Begin) continue;
					const unsigned char Mask = End == Begin + 1 && KeyText[Begin] == Mapped.Text[Pos] ?
					MappedCode[Pos] :
					static_cast<unsigned char>(KeyText[Begin] == '&' ? ReferenceMark : EscapedSpelling | MappedCode[Pos]);
					std::fill(Facts->Code.begin() + Begin, Facts->Code.begin() + End, Mask);
				}
			}
			// 開いた儘のコード例とドキュメントの読取を止める範囲（整形仕様 8.4.8）を分け，同じグループの全ての記録で結果を共有
			Facts->IsOpen = Open.HasCode;
			Facts->IsUnclosed = Open.HasTag || HasUnclosedPairedCommand(Rules.CodeExamples, KeyText, Facts->Code);
			Found->second = std::move(Facts);
		}
		const CommentStructure::SharedFacts &Facts = Found->second;
		// 記録の境界と展開位置の前向きの対応付
		size_t ReadAt = 0, ProseAt = 0;
		for(const size_t Idx : Group) {
			CommentStructure::RecordFacts &Record = Structure.Records[Idx];
			Record.Data = Facts;
			const auto MapRange =
			[&Record](const std::shared_ptr<const LexemeReading> &Reading, size_t &Cursor, size_t &Begin, size_t &End) -> void {
				// 展開の無い本文の終了
				if(!Reading) return;
				while(Cursor < Reading->Text.size() && Reading->OriginalOffsets[Cursor] < Record.CodeOffset) ++Cursor;
				Begin = Cursor;
				while(Cursor < Reading->Text.size() && Reading->OriginalOffsets[Cursor] < Record.CodeOffset + Record.CodeSize) ++Cursor;
				End = Cursor;
				// 終了
				return;
			};
			MapRange(Facts->Reading, ReadAt, Record.ReadBegin, Record.ReadEnd);
			MapRange(Facts->ProseReading, ProseAt, Record.ProseBegin, Record.ProseEnd);
		}
	}
	// 判定結果の返戻
	return Structure;
}

/**
 * 全ての記録を読むコンストラクター
 * @param Src 判定する記録の並び（ビューの存続中は書き換えない）
 * @param IsDocs 記録毎のドキュメントとして読むか（ビューの存続中は生存する，空なら入力の記法のドキュメント形式の有無）
 * @param Memberships 記録毎の所属（ビューの存続中は生存する，空なら記録のグループ）
 */
ReadOnlyCommentView::ReadOnlyCommentView(
	const std::span<const CommentRecord> Src,
	const BoolView IsDocs,
	const std::span<const Core::CommentGroupId> Memberships
) : Records(Src), HasDocForm(IsDocs), Groups(Memberships) {}

/**
 * グループの記録だけを読むコンストラクター
 * @param Src 所有する記録（ビューの存続中は書き換えない）
 * @param Indices 選んだ記録の位置（ビューの存続中は生存する）
 * @param IsDocs 全記録の位置毎のドキュメントとして読むか（ビューの存続中は生存する，空なら入力の記法のドキュメント形式の有無）
 */
ReadOnlyCommentView::ReadOnlyCommentView(
	const std::span<const CommentRecord> Src,
	const std::vector<size_t> &Indices,
	const BoolView IsDocs
) : Records(Src), Selection(Indices), HasDocForm(IsDocs) {}

/**
 * グループ毎の記録の位置の取得関数
 * ビューの所属（ドキュメントの位置が確定した後のグループ，グループを持たない記録は単独）毎に，記録を原文の順に並べる（同期で順の揃った記録は記録の並びの順）
 * 記録の数 C に対し O(C + 256)（整列は２つのキーの基数ソート）
 * @param View 記録の読取専用のビュー
 * @return 空でないグループ毎の記録の位置
 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
 */
std::vector<std::vector<size_t>> CommentNormalizer::GetGroupsOf(const ReadOnlyCommentView &View) {
	// 記録毎に１度読む所属と原文順の，比較用の照合キーの収集
	struct Position {
		size_t Idx; // ビューの中の記録位置
		Core::CommentGroupId Group;
		size_t Order; // 原文での順
	};
	std::vector<Position> Order;
	Order.reserve(View.GetSize());
	for(size_t Idx = 0; Idx < View.GetSize(); ++Idx) Order.push_back({Idx, View.GetGroup(Idx), View.GetOrder(Idx)});
	StableOrder::ByKey(
		std::span(Order),
		[](const Position &Entry) -> std::array<size_t, 2> {
			return {Entry.Group, Entry.Order};
		}
	);
	// 同じグループの範囲毎のグループ
	std::vector<std::vector<size_t>> Groups;
	for(size_t Begin = 0; Begin < Order.size();) {
		const Core::CommentGroupId Group = Order[Begin].Group;
		size_t End = Begin + 1;
		if(Group != Core::NoCommentGroup) while(End < Order.size() && Order[End].Group == Group) ++End;
		std::vector<size_t> &Indices = Groups.emplace_back();
		Indices.reserve(End - Begin);
		for(size_t Pos = Begin; Pos < End; ++Pos) Indices.push_back(Order[Pos].Idx);
		Begin = End;
	}
	// 原文順の記録を纏めたグループの返戻
	return Groups;
}

/**
 * 括弧・クォートと保持範囲の外の積んだ記号の位置の取得関数
 * 同じ対応の単位の通常コメントを繋いで読み，記録毎の区切を元の記録の位置へ戻す
 * 記録数 C，本文長 N，記号の長さ M に対し平均 O(C + 256 + (M + 1)(N + 1))（整列は３つのキーの基数ソート）
 * @param Structure 同じ記録の本文構造
 * @param Records 統合前のコメントの記録
 * @param IsDocs 記録毎のドキュメントか
 * @return 記録毎の積んだ記号の開始位置（各列は昇順）
 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
 * @throws std::bad_alloc 本文又は走査状態のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は走査状態の要素数が格納先の上限を超える場合
 */
std::vector<std::vector<size_t>> CommentNormalizer::GetStackedLineStarts(
	const CommentStructure &Structure,
	const std::span<const CommentRecord> Records,
	const BoolView IsDocs
) {
	// 同じアンカーの同じ側に続く通常コメントの対応の単位
	std::vector<size_t> Order;
	for(size_t Idx = 0; Idx < Records.size(); ++Idx) if(!IsDocs[Idx]) Order.push_back(Idx);
	StableOrder::ByKey(
		std::span(Order),
		[Records](const size_t Idx) -> std::array<size_t, 3> {
			const Core::CommentGroupId Group = Records[Idx].Format.PairingGroup;
			// 単位・単独の記録・原文順のキーの返戻
			return {Group, Group == Core::NoCommentGroup ? Idx : 0, Records[Idx].OriginalOrder};
		}
	);
	std::vector<std::vector<size_t>> Result(Records.size());
	for(size_t Begin = 0; Begin < Order.size();) {
		size_t End = Begin + 1;
		const Core::CommentGroupId Group = Records[Order[Begin]].Format.PairingGroup;
		if(Group != Core::NoCommentGroup) while(End < Order.size() && Records[Order[End]].Format.PairingGroup == Group) ++End;
		const std::span<const size_t> Indices = std::span<const size_t>(Order).subspan(Begin, End - Begin);
		Begin = End;
		// 区切の候補を持つ行形式の記録だけを読む
		std::vector<std::string> Markers;
		bool HasMarker = false;
		for(const size_t Idx : Indices) {
			// 論理行を積むのは行末コメントだけで，其の他のコメントの記号は本文の字（整形仕様 8.5.5）
			std::string &Marker = Markers.emplace_back();
			if(Records[Idx].Kind == CommentKind::Trailing) Marker = GetStackMarkerOf(Records[Idx], Records[Idx].Notation);
			if(Records[Idx].Text.find(Marker) == std::string::npos) Marker.clear();
			HasMarker = HasMarker || !Marker.empty();
		}
		if(!HasMarker) continue;
		// 記録を跨ぐ括弧・クォートと，元の記録への境界の共有
		std::string Text;
		std::vector<unsigned char> Protected;
		std::vector<size_t> Offsets;
		std::vector<std::pair<size_t, std::string_view>> StackMarkers;
		for(const size_t Idx : Indices) {
			Offsets.push_back(Text.size());
			StackMarkers.emplace_back(Text.size(), Markers[StackMarkers.size()]);
			Text.append(Records[Idx].Text).push_back('\n');
			const std::span<const unsigned char> Mask = Structure.GetCodeMask(Idx);
			Protected.insert(Protected.end(), Mask.begin(), Mask.end());
			Protected.push_back(0);
		}
		std::vector<size_t> Starts;
		FindSentenceBoundaries(
			nullptr,
			Text,
			{},
			Protected,
			false,
			{},
			TagReach::None,
			{},
			&Starts,
			nullptr,
			StackMarkers,
			nullptr,
			{},
			{},
			&Core::CommentRepository::GetRulesOf(Records[Indices.front()])
		);
		// 区切の属する記録への前向きの対応付
		size_t Pos = 0;
		for(size_t Part = 0; Part < Indices.size(); ++Part) {
			const size_t End = Part + 1 < Offsets.size() ? Offsets[Part + 1] : Text.size(), Idx = Indices[Part];
			for(; Pos < Starts.size() && Starts[Pos] < End; ++Pos) Result[Idx].push_back(Starts[Pos] - Offsets[Part]);
		}
	}
	// 記録毎の論理行の区切の返戻
	return Result;
}

/**
 * コメントの間のテキストが空白だけかの判定関数
 * 空行はソースの構造だけから決まる為，コメント同士の間の空行を境界にしない（整形仕様 2.2）
 * 間隙のバイト数 N に対し O(N + 1)
 * @param Gap 原文でのコメント間の文字列
 * @return 空白と改行だけなら `true`
 */
bool CommentNormalizer::IsCommentGap(const std::string_view Gap) {
	// 空白と改行だけの間隙かの返戻
	return Gap.find_first_not_of(" \t\r\n") == std::string::npos;
}

/**
 * ドキュメントの括弧・クォートの対応を決める本文の始まりの取得関数（整形仕様 8.3，8.4）
 * 説明と各項目を其々１つの本文とする
 * 本文長 B と項目の読取費用 Q に対し O(B + Q + 1)
 * @param Rules 投影済の記法
 * @param Structure 確定済の保持範囲を共有する本文構造
 * @param Form ドキュメントの形式
 * @param Text 論理行を改行で繋いだ正規化の前のドキュメントの本文
 * @return 本文の始まり（先頭を含む昇順の位置）
 * @throws std::bad_alloc 論理行と位置のメモリーを確保出来ない場合
 * @throws std::length_error 論理行又は位置の要素数が格納先の上限を超える場合
 */
std::vector<size_t> CommentNormalizer::GetDocBodyStarts(
	const Core::NotationRules &Rules,
	const CommentStructure &Structure,
	const std::optional<Core::DocumentFormId> Form,
	const std::string_view Text
) {
	// 論理行と其の始まり
	std::vector<std::string> Lines;
	std::vector<size_t> LineStarts;
	for(size_t Cursor = 0;;) {
		if(Cursor && Cursor == Text.size()) break;
		const size_t End = std::min(Text.find('\n', Cursor), Text.size());
		LineStarts.push_back(Cursor);
		Lines.emplace_back(Text.substr(Cursor, End - Cursor));
		if(End == Text.size()) break;
		Cursor = End + 1;
	}
	std::vector<size_t> Starts{0};
	for(
		const std::pair<size_t, size_t> &Start :
		Core::DocCommentReader::GetBodyStarts(Rules, Lines, Core::DocCommentReader::CodeLineStarts(Rules, Form, Lines, &Structure))
	) Starts.push_back(LineStarts[Start.first] + Start.second);
	// 本文の始まりの返戻
	return Starts;
}

/**
 * 括弧・クォートの対応の単位毎のグループの取得関数（整形仕様 8.3）
 * 投影が記録した対応の単位（同じアンカーの同じ側にコードを挟まずに続くコメント）の内，通常コメントの記録を持つグループを記法に依らず纏め，グループを最初の記録の原文の順（同期で同じ順に揃えた記録は記録の並びの順）に並べる
 * 配置の段が同じ配置枠へ置く記録は，間に `LaidOutCode` のコードを挟まない為，同じ単位とする
 * ドキュメントは前後の記録と対応しない為，単独の儘とする
 * 記録の数 C，グループの数 G，返す単位の数 U に対し平均 O(C log(G + 1) + 256 U)（グループの合併は大きさに依らず繋いで経路を半分に縮める素集合，単位毎の整列は２つのキーの基数ソート）
 * @param Records 記録の並び
 * @param Groups 本文構造のグループ毎の記録の位置
 * @param PlacementTargets 記録毎のドキュメントを置く位置（通常コメントは `NoNode`）
 * @param Slots 記録毎の配置枠の番号（置かない記録は無）
 * @return 単位毎のグループの位置（１つのグループだけの単位を含む）
 * @throws std::bad_alloc 作業表のメモリーを確保出来ない場合
 * @throws std::length_error 作業表の要素数が格納先の上限を超える場合
 */
std::vector<std::vector<size_t>> CommentNormalizer::GetPairingUnits(
	const std::span<const CommentRecord> Records,
	const std::span<const std::vector<size_t>> Groups,
	const std::span<const Core::NodeId> PlacementTargets,
	const std::span<const std::optional<uint32_t>> Slots
) {
	// 同じ単位の記録を持つグループの合併（素集合の代表）
	std::vector<size_t> Parents(Groups.size());
	for(size_t GroupIdx = 0; GroupIdx < Groups.size(); ++GroupIdx) Parents[GroupIdx] = GroupIdx;
	// 代表のグループの取得（経路を半分に縮める）
	const auto Find = [&Parents](size_t GroupIdx) -> size_t {
		while(Parents[GroupIdx] != GroupIdx) GroupIdx = Parents[GroupIdx] = Parents[Parents[GroupIdx]];
		// 代表の返戻
		return GroupIdx;
	};
	// 投影が記録した単位（最下位の桁は０）と配置枠（最下位の桁は１）毎の最初のグループ
	std::unordered_map<uint64_t, size_t> FirstGroups;
	const auto Merge = [&Parents, &Find, &FirstGroups](const uint64_t Key, const size_t GroupIdx) -> void {
		// 同じキーの最初のグループとの合併
		if(const auto [Found, IsNew] = FirstGroups.emplace(Key, GroupIdx); !IsNew) Parents[Find(GroupIdx)] = Find(Found->second);
		// 終了
		return;
	};
	for(size_t GroupIdx = 0; GroupIdx < Groups.size(); ++GroupIdx) for(const size_t Idx : Groups[GroupIdx]) {
		if(PlacementTargets[Idx] != Core::NoNode) continue;
		if(const Core::CommentGroupId Group = Records[Idx].Format.PairingGroup; Group != Core::NoCommentGroup) {
			Merge(uint64_t{Group} << 1, GroupIdx);
		}
		if(Slots[Idx]) Merge(uint64_t{*Slots[Idx]} << 1 | 1, GroupIdx);
	}
	// 代表毎の単位
	std::vector<std::vector<size_t>> Units(Groups.size());
	for(size_t GroupIdx = 0; GroupIdx < Groups.size(); ++GroupIdx) Units[Find(GroupIdx)].push_back(GroupIdx);
	std::erase_if(
		Units,
		[](const std::vector<size_t> &Unit) -> bool {
			// 他のグループの単位へ合併したグループかの返戻
			return Unit.empty();
		}
	);
	for(std::vector<size_t> &Unit : Units) {
		StableOrder::ByKey(
			std::span(Unit),
			[&Records, &Groups](const size_t Idx) -> std::array<size_t, 2> {
				return {Records[Groups[Idx].front()].OriginalOrder, Groups[Idx].front()};
			}
		);
	}
	// 単位毎のグループの返戻
	return Units;
}

/**
 * グループの本文の読取関数（整形仕様 8.3）
 * 記録の本文を改行で繋ぎ，文境界を読む本文（展開後の本文が在れば其れ）と保護標識，タグを読む範囲を決める
 * ドキュメントの本文の始まりは，括弧・クォートの対応の走査が初めて求める時に読む
 * 本文長 B に対し O(B + 1)
 * @param Comments 所属と出力記法を確定したコメント
 * @param Group グループの記録の位置
 * @param View 読んだ本文の空の格納先（本文は此の格納先と記録の中を参照する為，格納先を移さない）
 * @throws FormatLimitExceeded 記法の定義が無い場合
 * @throws std::bad_alloc 本文と位置のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・作業表の要素数が格納先の上限を超える場合
 */
void CommentNormalizer::ReadGroup(const Core::CommentRepository &Comments, const std::vector<size_t> &Group, GroupView &View) {
	const std::span<const CommentRecord> Records = Comments.GetRecords();
	const CommentStructure &Structure = Comments.GetOutputStructure();
	View.Bodies.reserve(Group.size());
	for(const size_t Idx : Group) {
		const std::string_view Text = Records[Idx].Text;
		const BodyFacts Facts = GetBodyFacts(Text);
		View.Bodies.push_back({View.Joined.size(), Facts});
		if(Group.size() == 1) continue;
		const std::span<const unsigned char> Protected = Structure.GetCodeMask(Idx);
		View.Joined.append(Text).push_back('\n');
		View.JoinedProtected.insert(View.JoinedProtected.end(), Protected.begin(), Protected.end());
		View.JoinedProtected.push_back(0);
		// 不正な UTF-8 の記録は既存の本文を転写するだけで，囲みの判定にも参加させない
		if(!Facts.IsValidUtf8) for(size_t Pos = View.Bodies.back().Offset; Pos + 1 < View.Joined.size(); ++Pos) {
			if(View.Joined[Pos] != '\n') View.Joined[Pos] = ' ';
			View.JoinedProtected[Pos] = 1;
		}
	}
	const CommentRecord &First = Records[Group.front()];
	const bool IsDoc = Comments.PlacementTargets[Group.front()] != Core::NoNode;
	View.StackMarker = First.Kind == CommentKind::Trailing ? GetOutputStackMarkerOf(First, IsDoc) : std::string();
	// 展開後の役割で文境界を確定し，出力の変更範囲だけを元の綴りへ戻す
	if(Group.size() > 1) {
		const CommentStructure::GroupFacts &Facts = *Structure.Records[Group.front()].Data;
		const std::shared_ptr<const LexemeReading> &Reading = Facts.ProseReading ? Facts.ProseReading : Facts.Reading;
		if(Reading) {
			View.Reading = CommentStructure::ReadBody{
				Reading->Text,
				Reading->OriginalOffsets,
				Facts.ProseReading ? Facts.ProseCode : Facts.ReadingCode,
				0
			};
		}
		View.Text = View.Joined;
		View.Protected = View.JoinedProtected;
	} else if(View.Bodies.front().Facts.IsValidUtf8) {
		View.Reading = Structure.GetReadBody(Group.front(), true);
		View.Text = First.Text;
		View.Protected = Structure.GetCodeMask(Group.front());
	}
	if(View.Reading) {
		View.Text = View.Reading->Text;
		View.Protected = View.Reading->Code;
	}
	// ドキュメントは説明と各項目を其々１つの本文とする
	if(IsDoc) {
		View.ReadBodyStarts = [&Structure, &First, &View] -> std::span<const size_t> {
			// 論理行の構造からの始まりの読取
			const Core::NotationRules &Rules = Core::CommentRepository::GetRulesOf(First);
			View.BodyStarts = GetDocBodyStarts(
				Rules,
				Structure,
				Rules.GetDocFormOf(Core::CommentRepository::GetOutputNotationOf(First)),
				View.Bodies.size() > 1 ? std::string_view(View.Joined) : std::string_view(First.Text)
			);
			if(View.Reading) {
				size_t Cursor = 0;
				for(size_t &Start : View.BodyStarts) {
					while(Cursor < View.Reading->Text.size() && View.Reading->OriginalOffsets[Cursor] < Start + View.Reading->SourceOffset) {
						++Cursor;
					}
					Start = Cursor;
				}
			}
			// 本文の始まりの返戻
			return View.BodyStarts;
		};
	}
	// 通常コメントはタグを読まず，記法の変換で行毎の記録に分かれるドキュメント（配置の段が採用する行記法で置く物）は，タグの閉じを別の記録に為る行を越えて読まない（整形仕様 2.3, 8.3, 8.5）
	View.Tags =
	!IsDoc ? TagReach::None : Core::CommentRepository::IsBlockNotation(Core::CommentRepository::GetOutputNotationOf(First)) &&
	Core::CommentRepository::GetLinePlacementOf(First, true) == Core::CommentRepository::LinePlacement::None ?
	TagReach::Lines :
	TagReach::Line;
	// 終了
	return;
}

/**
 * 対応の単位の括弧・クォートの対応の確定関数（整形仕様 8.3.3）
 * 単位の本文をグループ毎に原文の順で読み，対応を単位の本文全体で決める
 * 開いた儘の開記号は `Pairing` に残り，１つも残さない本文の後の対応は，其の本文と同じ単位に在るかに依らず変わらない
 * 単位の本文長 B に対し O(B + 1)
 * @param Views グループ毎の本文（単位のグループの役割の位置と深さを更新する）
 * @param Unit 単位のグループの位置（原文の順）
 * @param Pairing 走査状態（単位の役割を末尾へ足す）
 * @throws std::bad_alloc 役割又は開いた記号のメモリーを確保出来ない場合
 * @throws std::length_error 役割の要素数が格納先の上限を超える場合
 */
void CommentNormalizer::PairUnit(
	const std::span<GroupView> Views,
	const std::span<const size_t> Unit,
	SentencePairing &Pairing
) {
	// 開いた儘の開記号の破棄（別の本文と対応させない）
	const auto CloseBody = [&Pairing] -> void {
		// 開いた儘の開記号が無い場合の終了
		if(Pairing.Opens.empty()) return;
		Pairing.Opens.clear();
		std::ranges::fill(Pairing.OpenCounts, 0);
		// 終了
		return;
	};
	CloseBody();
	size_t Cursor = Pairing.Pairs.size(), Depth = 0;
	for(const size_t GroupIdx : Unit) {
		GroupView &View = Views[GroupIdx];
		View.PairOffset = Pairing.Pairs.size();
		PairEnclosures(Pairing, View.Text, View.StackMarker, View.Protected, View.ReadBodyStarts, View.Tags);
		// ドキュメントは説明と各項目を其々１つの本文とし，前後の記録の開いた記号と対応させない
		if(View.ReadBodyStarts) CloseBody();
	}
	// グループの本文の始まりで開いて居る対応した開記号の数
	for(const size_t GroupIdx : Unit) {
		for(; Cursor < Views[GroupIdx].PairOffset; ++Cursor) {
			Depth = Depth + (Pairing.Pairs[Cursor] == 1) - (Pairing.Pairs[Cursor] == 2);
		}
		Views[GroupIdx].Depth = Depth;
	}
	// 終了
	return;
}

/**
 * 括弧・クォートの中で行末へ積む行末コメントの統合関数（整形仕様 2.3, 8.3.3, 8.5.5）
 * 行末へ行記法で積む通常コメントの，対応した括弧・クォートの中で始まる論理行は，積んだ記号が次の整形で論理行の区切に為らない為，前置区切と記号を本文の字として前の論理行へ続ける
 * 同じコード行の行末へ続けて積む通常コメントの内，行記法の前の記録から続く対応した括弧・クォートの中で始まる物も，同じく前の記録の論理行へ続ける
 * 行記法で保てない論理行と，行コメントで始まらない記録の前の囲みと，囲みのドキュメントは，囲みの儘置いて後の記号を次の整形でも論理行の区切と読む為，続けない
 * 続けた記録は，記法に依らず空の通常コメントとし，配置の段が除く
 * 単位のグループ数 G，行末の本文と続ける本文の長さの和 N，本文構造の判定費用 Q に対し平均 O(G + N + Q)
 * @param Comments 所属と出力記法を確定したコメント（続けた論理行が在れば本文と本文構造を更新する）
 * @param Units 括弧・クォートの対応の単位毎のグループの位置
 * @param IsDocs 記録毎のドキュメントか
 * @param Slots 記録毎の配置枠の番号（置かない記録は無）
 * @param CanStack 記録毎の，行形式で行末へ積む配置枠か
 * @param Views 単位の対応を確定したグループ毎の本文
 * @param Roles 全てのグループの本文の対応の役割
 * @return 続けた論理行が在れば `true`
 * @throws FormatLimitExceeded 記法の定義が無い場合
 * @throws std::bad_alloc 本文と構造のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
 */
bool CommentNormalizer::JoinEnclosedStacks(
	Core::CommentRepository &Comments,
	const std::span<const std::vector<size_t>> Units,
	const BoolView IsDocs,
	const std::span<const std::optional<uint32_t>> Slots,
	const BoolView CanStack,
	const std::span<const GroupView> Views,
	const std::span<const unsigned char> Roles
) {
	const std::span<CommentRecord> Records = Comments.Records;
	const CommentStructure &Structure = Comments.GetOutputStructure();
	// 行末で使う記法の取得
	const auto GetNotation = [](const CommentRecord &Record) -> CommentNotation {
		const Core::NotationRules &Rules = Core::CommentRepository::GetRulesOf(Record);
		// 採用する行記法か，入力の記号を保つ記法の返戻
		return Core::CommentRepository::GetLinePlacementOf(Record, false) != Core::CommentRepository::LinePlacement::None ||
		Core::CommentRepository::IsMemberDoc(Rules, Record) ?
		Rules.GetAdoptedFormOf(Core::CommentUse::Plain)->Notation :
		Core::CommentRepository::GetOutputNotationOf(Record);
	};
	// 内容の在る行末の通常コメントかの判定（行末コメントは単独のグループを成す）
	const auto IsStacked = [&Records, &IsDocs](const size_t Idx) -> bool {
		// 行末へ積む記録かの返戻
		return !IsDocs[Idx] && Records[Idx].Kind == CommentKind::Trailing && !Core::CommentRepository::IsContentless(Records[Idx]);
	};
	// 記録の囲みの中の改行の，前の論理行へ続ける空白と開始記号への置換（置き換えた改行が在れば真，空の論理行は配置の段と同じく除く）
	const auto JoinLines = [&Roles](CommentRecord &Record, const GroupView &View, const std::string_view Opener) -> bool {
		std::string Joined;
		size_t Copied = 0, Depth = View.Depth;
		for(size_t Pos = 0; Pos < View.Text.size(); ++Pos) {
			const unsigned char Role = Roles[View.PairOffset + Pos];
			Depth = Depth + (Role == 1) - (Role == 2);
			if(!Depth || View.Text[Pos] != '\n') continue;
			// 展開した字でない，未だ転写して居ない改行だけの読取
			const size_t Break = View.Reading ? View.Reading->OriginalOffsets[Pos] - View.Reading->SourceOffset : Pos;
			if(Break < Copied || Record.Text[Break] != '\n') continue;
			Joined.append(Record.Text, Copied, Break - Copied);
			Joined.erase(Joined.find_last_not_of(" \t") + 1);
			Copied = std::min(Record.Text.find_first_not_of(" \t\n", Break), Record.Text.size());
			if(!Joined.empty() && Copied < Record.Text.size()) Joined.append(1, ' ').append(Opener).append(1, ' ');
		}
		// 囲みの中の改行が無い事の返戻
		if(!Copied) return false;
		Record.Text = Joined.append(Record.Text, Copied);
		Record.StructureIndex.reset();
		// 本文を変えた事の返戻
		return true;
	};
	// 末尾の空白を除いた全ての論理行を行コメントで保てるかの判定
	const auto CanHoldLines = [](const Core::NotationRules &Rules, const std::string_view Text) -> bool {
		for(size_t Pos = 0; Pos < Text.size();) {
			const std::string_view Line = Text.substr(Pos, Text.find('\n', Pos) - Pos);
			Pos += Line.size() + 1;
			// 保てない論理行が在る事の返戻
			if(!Core::CommentRepository::CanHoldInLineComment(Rules, Line.substr(0, Line.find_last_not_of(" \t") + 1))) return false;
		}
		// 全ての論理行を保てる事の返戻
		return true;
	};
	// 記録毎の，行末で行コメントから始まるか（配置の段と同じく，後の記録が囲みで始まる囲みは囲みの儘置く，整形仕様 8.5）
	std::vector<bool> DoesStartLine(Records.size());
	bool HasJoined = false;
	for(const std::vector<size_t> &Unit : Units) {
		std::optional<size_t> Next; // 後に続く行末コメント
		for(size_t Pos = Unit.size(); Pos--;) {
			const size_t Idx = Structure.GetGroups()[Unit[Pos]].front();
			const CommentRecord &Record = Records[Idx];
			if(!IsStacked(Idx)) continue;
			DoesStartLine[Idx] = CanStack[Idx] && (!Next || Slots[*Next] != Slots[Idx] || DoesStartLine[*Next]) &&
			CanHoldLines(Core::CommentRepository::GetRulesOf(Record), Record.Text);
			Next = Idx;
		}
		std::optional<size_t> Host; // 論理行を続ける先の行末コメント
		bool CanContinue = false; // 続ける先の最後の論理行を行コメントで保てるか
		for(const size_t GroupIdx : Unit) {
			const size_t Idx = Structure.GetGroups()[GroupIdx].front();
			CommentRecord &Record = Records[Idx];
			if(!IsStacked(Idx)) continue;
			const CommentNotation Notation = GetNotation(Record);
			const Core::NotationRules &Rules = Core::CommentRepository::GetRulesOf(Record);
			const std::string_view Closer = Core::CommentRepository::GetCloserOf(Notation);
			if(DoesStartLine[Idx] && Closer.empty() && JoinLines(Record, Views[GroupIdx], Core::CommentRepository::GetOpenerOf(Notation))) {
				HasJoined = true;
			}
			const bool CanJoin =
			std::exchange(CanContinue, CanHoldLines(Rules, std::string_view(Record.Text).substr(Record.Text.rfind('\n') + 1)));
			// 囲みの記録は，後の囲みを行コメントへ入れない為と，本文を行記法で保てない時に囲みの儘置く為，終端記号を続けない
			if(
				!Host || !CanJoin || !Views[GroupIdx].Depth || !Slots[Idx] || Slots[Idx] != Slots[*Host] ||
				!Core::CommentRepository::GetCloserOf(GetNotation(Records[*Host])).empty() ||
				Core::CommentRepository::IsBlockNotation(Records[*Host].Notation) &&
				(!CanStack[*Host] || !DoesStartLine[Idx] || !Closer.empty() || !Core::CommentRepository::CanFrame(Rules, Record.Text))
			) {
				Host = Idx;
				continue;
			}
			// 前置区切と記号を本文の字とした，前の記録の論理行の続き（前のメンバーのドキュメントの記号の一部は除く）
			CommentRecord &Previous = Records[*Host];
			std::string_view Body = Record.Text;
			if(Core::CommentRepository::IsMemberDoc(Rules, Record)) Body.remove_prefix(Rules.MemberDocHead.size());
			Body.remove_prefix(std::min(Body.find_first_not_of(" \t"), Body.size()));
			const size_t Tabs = Record.Format.LeadingTabCount;
			Previous.Text.erase(Previous.Text.find_last_not_of(" \t") + 1);
			Previous.Text.append(Tabs ? Tabs : 1, Tabs ? '\t' : ' ').append(Core::CommentRepository::GetOpenerOf(Notation));
			if(!Body.empty()) Previous.Text.append(1, ' ').append(Body);
			if(!Closer.empty()) Previous.Text.append(1, ' ').append(Closer);
			Previous.StructureIndex.reset();
			// 記号と本文を移した記録は，通常コメントの採用記法の空のコメントとする（記号自体を内容とする記法の儘では，記号が重ねて残る）
			Record.Text.clear();
			Record.Notation = Rules.GetAdoptedFormOf(Core::CommentUse::Plain)->Notation;
			Core::CommentRepository::ResolveOutput(Record);
			HasJoined = true;
		}
	}
	// 続けた本文の構造の確定（未変更のグループは共有する）
	if(HasJoined) Comments.SetStructure(Inspect(ReadOnlyCommentView(Comments.GetRecords(), IsDocs), &Structure));
	// 続けた論理行の有無の返戻
	return HasJoined;
}

/**
 * 記録のグループがドキュメントの読取を止める未閉鎖の範囲を持つかの判定関数
 * @param Idx 記録の位置
 * @return ドキュメントの読取を止める未閉鎖の範囲が在れば `true`
 */
bool CommentStructure::HasUnclosedCode(const size_t Idx) const {
	// ドキュメントの読取を止める未閉鎖の範囲の有無の返戻
	return Records[Idx].Data->IsUnclosed;
}

/**
 * 記録のグループが本文の終わり迄開いた儘のコード例を持つかの判定関数
 * @param Idx 記録の位置
 * @return 開いた儘のコード例が在れば `true`
 */
bool CommentStructure::HasOpenCode(const size_t Idx) const {
	// 開いた儘のコード例の有無の返戻
	return Records[Idx].Data->IsOpen;
}

/**
 * 記録の展開後の本文と元の位置の取得関数
 * O(1)
 * @param Idx 記録の位置
 * @param IsProse 記法を読む為の値と区別して，文字参照を表記の判定へ展開するか
 * @return 展開後の本文と位置（展開が無ければ無い）
 */
std::optional<CommentStructure::ReadBody> CommentStructure::GetReadBody(const size_t Idx, const bool IsProse) const {
	// 記録の共有する展開本文の取得
	const RecordFacts &Record = Records[Idx];
	const bool HasProse = IsProse && Record.Data->ProseReading;
	const std::shared_ptr<const LexemeReading> &Value = HasProse ? Record.Data->ProseReading : Record.Data->Reading;
	// 展開の無い本文の返戻
	if(!Value) return std::nullopt;
	const LexemeReading &Reading = *Value;
	const std::vector<unsigned char> &Code = HasProse ? Record.Data->ProseCode : Record.Data->ReadingCode;
	const size_t Begin = HasProse ? Record.ProseBegin : Record.ReadBegin, End = HasProse ? Record.ProseEnd : Record.ReadEnd;
	// 同じ記録の読取本文と元の境界の返戻
	return ReadBody{
		std::string_view(Reading.Text).substr(Begin, End - Begin),
		std::span<const size_t>(Reading.OriginalOffsets).subspan(Begin, End - Begin + 1),
		std::span<const unsigned char>(Code).subspan(Begin, End - Begin),
		Record.CodeOffset
	};
}

/**
 * 行頭の区切子を除く前の本文への復帰関数
 * O(1)
 * @param Record コメントの記録（除いた本文を元の本文へ戻す）
 */
void CommentNormalizer::RestoreInputText(CommentRecord &Record) {
	// 除いて居ない記録の終了
	if(!Record.InputText) return;
	Record.Text = std::move(*Record.InputText);
	Record.InputText.reset();
	Record.StructureIndex.reset();
	// 終了
	return;
}

/**
 * 論理行の頭の区切子の除去関数（整形仕様 8.3.2）
 * 本文構造 (`GetCodeMask`) が入力の論理行を前から順に読んで確定した囲みのコード例の中の行は，保持範囲として其の儘保つ
 * 前のメンバーのドキュメントの記号へ密着する頭（行記法は各論理行，囲みは最初の論理行の物）は記号の一部とし，其の後を論理行の本文として読む
 * 其れ以外の論理行は頭の区切子を除く（除去で空白だけが残る論理行は空のコメント行として其の場で除き，説明だけが空に為る説明項目の行の区切子と，行末へ積んだ記号の前で空に為る論理行の記号と本文は，正規化の段が除く）
 * 文区切で行頭に出る囲みのコード例の開きは，本文構造が記録した文の始まりで論理行を分ける（説明項目の見出は，通常コメントへ変わる物も入力の記法で読む）
 * 除く前の本文を記録に残し，統合・纏めをする記録は対象の決まる同期の段が読み直す (`SettleMergedLineHeads`)
 * 本文長 N と項目の見出の照合費用 Q に対し O(N + Q + 1)
 * @param Structure 記録を含む本文構造
 * @param Idx 本文構造での記録の位置
 * @param Record コメントの記録（本文を更新する）
 * @return 本文を変えたら `true`（UTF-8 を確認出来ない本文は変えない）
 * @throws FormatLimitExceeded 記法の定義が無い場合
 * @throws std::bad_alloc 本文のメモリーを確保出来ない場合
 * @throws std::length_error 本文の長さが格納先の上限を超える場合
 */
bool CommentNormalizer::SettleText(const CommentStructure &Structure, const size_t Idx, CommentRecord &Record) {
	const std::string_view Text = Record.Text;
	// UTF-8 を確認出来ない本文の返戻
	if(!GetBodyFacts(Text).IsValidUtf8) return false;
	const Core::NotationRules &Rules = Core::CommentRepository::GetRulesOf(Record);
	const std::span<const unsigned char> Mask = Structure.GetCodeMask(Idx);
	const std::vector<std::pair<size_t, size_t>> Splits = Structure.GetFenceSplits(Idx);
	// 行末へ積んだ論理行の記号（積んだ論理行の本文の空に為る除去は正規化の段が記号と共に行う）
	const std::string StackMarker =
	Record.Kind == CommentKind::Trailing ? GetOutputStackMarkerOf(Record, Structure.Records[Idx].Data->IsDoc) : std::string();
	const std::string_view StackHead = std::string_view(StackMarker).substr(0, StackMarker.find_last_not_of(" \t") + 1);
	// 前のメンバーのドキュメントの記号の一部の頭（囲みの継続行は記号を持たず，行頭の頭は本文の字）
	const std::string_view SymbolHead =
	Core::CommentRepository::IsMemberDoc(Rules, Record) ? Rules.MemberDocHead : std::string_view();
	const bool IsBlock = Core::CommentRepository::IsBlockNotation(Record.Notation);
	std::string Output;
	Output.reserve(Text.size() + Splits.size());
	size_t SplitAt = 0;
	for(size_t Begin = 0; Begin <= Text.size();) {
		const size_t End = std::min(Text.find('\n', Begin), Text.size());
		const std::string_view Line = Text.substr(Begin, End - Begin);
		const size_t First = std::min(Line.find_first_not_of(" \t"), Line.size());
		// 記号の一部の頭の終わり（頭で始まらない論理行は０）
		const size_t HeadEnd = !SymbolHead.empty() && (!Begin || !IsBlock) && Line.starts_with(SymbolHead) ? SymbolHead.size() : 0;
		// 論理行の頭（ドキュメントの説明項目の行では項目の記法と引数の後）の区切子と其の前後の空白の範囲
		std::pair<size_t, size_t> Range = GetLeadingSeparators(
			Rules,
			Line.substr(HeadEnd),
			Mask.subspan(Begin + HeadEnd, Line.size() - HeadEnd),
			{},
			Structure.IsDoc(Idx)
		);
		Range.first += HeadEnd;
		Range.second += HeadEnd;
		// 除去で空白だけが残る論理行の，改行を含めた空のコメント行としての除去（最後の論理行なら前の論理行の改行を除く）
		if(Range.first < Range.second && Range.second == Line.size() && SkipRunSpaces(Line, {}, 0, Range.first) == Range.first) {
			if(End == Text.size() && !Output.empty()) Output.pop_back();
			Begin = End + 1;
			continue;
		}
		// 記号の一部の頭だけが残る論理行の，頭の後の空白を含めた除去
		const bool IsHeadOnly = HeadEnd && Range.second == Line.size() && SkipRunSpaces(Line, {}, HeadEnd, Range.first) == Range.first;
		if(IsHeadOnly) Range.first = HeadEnd;
		// 説明だけが空に為る説明項目の行の区切子と，行末へ積んだ記号の前で空に為る論理行の除去は正規化の段に任せる
		if(
			Range.second == Line.size() && !IsHeadOnly || !StackHead.empty() && (
				Line.substr(Range.second).starts_with(StackHead) ||
				ReadStackedMarker(Rules, StackMarker, true, Line, 0, Range.second).IsSeparator()
			)
		) Range.second = Range.first;
		const size_t Head = Range.first < Range.second ? Range.second : First;
		Output.append(Line.substr(0, Range.first < Range.second ? Range.first : First));
		// 文区切で行頭に出る開きの前での分割（開きの前の空白は前の論理行に含めない）
		while(SplitAt < Splits.size() && Splits[SplitAt].first < Begin) ++SplitAt;
		size_t From = Head;
		for(; SplitAt < Splits.size() && Splits[SplitAt].first < End; ++SplitAt) {
			size_t Cut = Splits[SplitAt].first - Begin;
			while(Cut > From && (Line[Cut - 1] == ' ' || Line[Cut - 1] == '\t')) --Cut;
			Output.append(Line.substr(From, Cut - From));
			Output.push_back('\n');
			From = Splits[SplitAt].second - Begin;
		}
		Output.append(Line.substr(From));
		if(End < Text.size()) Output.push_back('\n');
		Begin = End + 1;
	}
	// 変わらない本文の返戻
	if(Output == Text) return false;
	Record.InputText = std::exchange(Record.Text, std::move(Output));
	Record.StructureIndex.reset();
	// 変えた事の返戻
	return true;
}

/**
 * 出力のエンコーディングが全角の区切子を表せるかの判定関数（整形仕様 5.1.1）
 * 全角の区切子を含む文字集合は其の全てを含む為，全ての字を表せるかで決める
 * 固定した表の範囲数 E に対し O(E)
 * @param Encoding 出力のエンコーディング
 * @return 全ての全角の区切子を表せるなら `true`
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 */
bool CommentNormalizer::CanWidenSeparators(const SourceEncoding &Encoding) {
	// 全ての全角の区切子の判定の返戻
	return std::ranges::all_of(
		WideMarks,
		[&Encoding](const std::pair<char, std::string_view> &Wide) -> bool {
			// 全角の字を表せるかの返戻
			return Encoding.CanEncode(Wide.second);
		}
	);
}

/**
 * 入力の論理行の頭の区切子の除去と行頭に出るコード例の開きの確定関数（整形仕様 8.3.2）
 * 同期と正規化の段は除いた後の形で読む
 * ドキュメントと通常コメントの囲みのコード例を互いに継がない様に，種別で分けた所属で本文構造を読む
 * 本文構造を初めて確定する段で，記録は未だ本文構造を参照して居ない事を前提とする
 * 各記録の本文を１度ずつ読み，変えた本文の構造を最後に１度だけ確定する
 * 記録数 C，本文長 N，本文構造の判定と項目の見出の照合の費用の和 Q に対し O(C + 256 + N + Q)（所属の整列は２つのキーの基数ソート）
 * @param Comments 投影済のコメント（本文と本文構造を更新する）
 * @param IsDocs 記録毎のドキュメントとして読むか
 * @param OpaqueBase 入力が不透明なバイトを表した字の先頭（読まなければ０）
 * @param CanWiden 出力のエンコーディングが全角の区切子を表せるか（表せなければ区切子を全角へ変えない，整形仕様 5.1.1）
 * @param HasSharedReferences 親が XML では文字参照として読む綴りを，字の儘持つ入力か（持てば其の綴りを変えない，整形仕様 2.1）
 * @throws FormatLimitExceeded 記法の定義が無い場合
 * @throws std::bad_alloc 本文と構造のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
 */
void CommentNormalizer::SettleLineHeads(
	Core::CommentRepository &Comments,
	const BoolView IsDocs,
	const char32_t OpaqueBase,
	const bool CanWiden,
	const bool HasSharedReferences
) {
	// 種別で分けた所属で読む本文構造の確定
	const std::vector<Core::CommentGroupId> Groups = Core::CommentRepository::MembershipOf(Comments.GetRecords(), IsDocs);
	CommentStructure Origin; // 後の世代へ継ぐ値だけを持つ，記録の無い世代
	Origin.OpaqueBase = OpaqueBase;
	Origin.CanWiden = CanWiden;
	Origin.HasSharedReferences = HasSharedReferences;
	Comments.SetStructure(Inspect(ReadOnlyCommentView(Comments.GetRecords(), IsDocs, Groups), &Origin));
	const CommentStructure &Structure = Comments.GetOutputStructure();
	bool HasChanged = false;
	for(size_t Idx = 0; Idx < Comments.Records.size(); ++Idx) if(SettleText(Structure, Idx, Comments.Records[Idx])) {
		HasChanged = true;
	}
	// 変えた本文の構造の確定
	if(HasChanged) Comments.SetStructure(Inspect(ReadOnlyCommentView(Comments.GetRecords(), IsDocs, Groups), &Structure));
	// 終了
	return;
}

/**
 * １つのドキュメントに為る記録の行頭の区切子の除去と積んだ記号の位置の取得関数（整形仕様 8.3.3，8.4.6）
 * 行頭の区切子を除く前の本文へ戻した全ての記録を，記録の順に繋いだ１つのドキュメントとして読む
 * 記録数 C，本文長 N，記号の長さ M，本文構造の判定と項目の見出の照合の費用の和 Q に対し平均 O(C + 256 + (M + 1)(N + 1) + Q)（整列は３つのキーの基数ソート）
 * @param Records １つのドキュメントに為る記録（原文での順は並びの順とし，本文を更新する）
 * @param IsDocs 記録毎の，統合の前にドキュメントか
 * @param Previous 記録が参照する本文構造（無ければ初回）
 * @return 記録毎の積んだ記号の開始位置（各列は昇順）
 * @throws FormatLimitExceeded 記法の定義が無い場合
 * @throws std::bad_alloc 本文と構造のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
 */
std::vector<std::vector<size_t>> CommentNormalizer::SettleMergedLineHeads(
	const std::span<CommentRecord> Records,
	const BoolView IsDocs,
	const CommentStructure *const Previous
) {
	// 行頭の区切子を除く前の本文への復帰
	for(CommentRecord &Record : Records) RestoreInputText(Record);
	// １つのドキュメントとしての読取
	const std::vector<bool> HasDocForm(Records.size(), true);
	const std::vector<Core::CommentGroupId> Groups(Records.size(), 0);
	const CommentStructure Structure = Inspect(ReadOnlyCommentView(Records, HasDocForm, Groups), Previous);
	bool HasChanged = false;
	for(size_t Idx = 0; Idx < Records.size(); ++Idx) if(SettleText(Structure, Idx, Records[Idx])) HasChanged = true;
	// 変えなかった本文での積んだ記号の位置の返戻
	if(!HasChanged) return GetStackedLineStarts(Structure, Records, IsDocs);
	// 変えた本文での積んだ記号の位置の返戻
	return GetStackedLineStarts(Inspect(ReadOnlyCommentView(Records, HasDocForm, Groups), Previous), Records, IsDocs);
}

/**
 * 通常コメント本文の表記の正規化関数
 * 所属確定後の構造を共有し，本文が変わったグループだけを更新する
 * ドキュメントの枠の条件は，所属確定で保存した条件と本文の分割後の行数で決める
 * 記録数 C，本文長 B，構造判定・本文正規化・枠の合成の総費用 Q と，開いた儘の開記号を残すグループか，囲みと改行を持つ行末の通常コメントが在る時の配置枠と対応の単位の決定の費用 T に対し平均 O(C + B + Q + T)
 * @param Code 確定済のコード配置（括弧・クォートの対応の単位を，配置の段が記録を置く配置枠で決める）
 * @param Comments 所属と出力記法を確定したコメント
 * @throws FormatLimitExceeded 記法の定義が無い場合，又は配置枠の決定がフォーマッターの不具合を報告する場合
 * @throws std::bad_alloc 本文と構造のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
 * @throws std::out_of_range 読む識別子が位置表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void CommentNormalizer::Normalize(const LaidOutCode &Code, Core::CommentRepository &Comments) {
	// 工程の入口での中断の確認
	ParserAllocator::CheckInterruption();
	const std::span<CommentRecord> Records = Comments.Records;
	// 変えた本文の構造を確定した所属で読み直す為の記録毎のドキュメントか
	std::vector<bool> IsDocs(Records.size());
	for(size_t Idx = 0; Idx < Records.size(); ++Idx) IsDocs[Idx] = Comments.PlacementTargets[Idx] != Core::NoNode;
	// グループの本文と，括弧・クォートの対応
	std::vector<GroupView> Views;
	SentencePairing Pairing;
	// 全てのグループを単独の単位として読む（開いた儘の開記号を残すグループか，囲みと改行を持つ行末の通常コメントが在れば真）
	const auto ReadGroups = [&Comments, &Records, &IsDocs, &Views, &Pairing] -> bool {
		const std::span<const std::vector<size_t>> Groups = Comments.GetOutputStructure().GetGroups();
		Views = std::vector<GroupView>(Groups.size());
		bool NeedsSlots = false;
		for(size_t GroupIdx = 0; GroupIdx < Groups.size(); ++GroupIdx) {
			const size_t First = Groups[GroupIdx].front();
			GroupView &View = Views[GroupIdx];
			ReadGroup(Comments, Groups[GroupIdx], View);
			PairUnit(Views, std::span<const size_t>(&GroupIdx, 1), Pairing);
			const std::span<const unsigned char> Roles = std::span<const unsigned char>(Pairing.Pairs).subspan(View.PairOffset);
			NeedsSlots = NeedsSlots || !Pairing.Opens.empty() ||
			!IsDocs[First] && Records[First].Kind == CommentKind::Trailing && View.Text.find('\n') != std::string_view::npos &&
			std::ranges::find(Roles, 1) != Roles.end();
		}
		// 後のグループと対応し得る開記号か，囲みの中に在り得る行末の改行の有無の返戻
		return NeedsSlots;
	};
	// 何のグループも開記号と囲みの中の改行を残さなければ，対応は単位に依らず変わらず，配置枠と単位を求めない（整形仕様 8.3.3）
	if(ReadGroups()) {
		std::vector<bool> CanStack;
		const std::vector<std::optional<uint32_t>> Slots = Core::CommentPlacer::GetSlotNumbers(Code, Comments, CanStack);
		const std::vector<std::vector<size_t>> Units =
		GetPairingUnits(Records, Comments.GetOutputStructure().GetGroups(), Comments.PlacementTargets, Slots);
		// 対応の単位の本文全体での対応の確定（１つのグループだけの単位は確定済）
		const auto PairUnits = [&Units, &Views, &Pairing] -> void {
			for(const std::vector<size_t> &Unit : Units) if(Unit.size() > 1) PairUnit(Views, Unit, Pairing);
			// 終了
			return;
		};
		PairUnits();
		// 記録の統合は所属と単位を変えない為，本文だけを読み直す
		if(JoinEnclosedStacks(Comments, Units, IsDocs, Slots, CanStack, Views, Pairing.Pairs)) {
			ReadGroups();
			PairUnits();
		}
	}
	// 通常コメントの記録の本文構造の取得
	const CommentStructure &Structure = Comments.GetOutputStructure();
	const std::span<const std::vector<size_t>> Groups = Structure.GetGroups();
	std::optional<CommentStructure> Next;
	for(size_t GroupIdx = 0; GroupIdx < Groups.size(); ++GroupIdx) {
		const std::vector<size_t> &Group = Groups[GroupIdx];
		const GroupView &View = Views[GroupIdx];
		const std::span<const unsigned char> ViewRoles =
		std::span<const unsigned char>(Pairing.Pairs).subspan(View.PairOffset, View.Text.size());
		bool HasContent = false;
		// 囲みの状態は記録境界と対応の単位のグループの境界を越えて共有し，元の改行と記録の区切は残す
		std::vector<SentenceBoundary> Boundaries;
		std::vector<size_t> StackHeads, EnclosedHeads;
		// 有効な本文の記録が在れば，連なり毎の決定を文区切の前に１度だけ行い，記録へ運ぶ（整形仕様 8.3.2）
		std::vector<SeparatorChange> Changes;
		const bool HasValidBody = std::ranges::any_of(
			View.Bodies,
			[](const GroupView::BodyRange &Body) -> bool {
				// 有効な本文かの返戻
				return Body.Facts.IsValidUtf8;
			}
		);
		const CommentRecord &First = Records[Group.front()];
		const Core::NotationRules &FirstRules = Core::CommentRepository::GetRulesOf(First);
		const bool IsDoc = Comments.PlacementTargets[Group.front()] != Core::NoNode;
		// 出力の形式の記法がエスケープする綴り（通常コメントは記法を持たない）
		const std::span<const std::string_view> Escapes = [&] -> std::span<const std::string_view> {
			if(IsDoc) for(const Core::DocumentNotation &Entry : FirstRules.DocumentForms) {
				// 出力記法の形式の綴りの返戻
				if(Entry.Notation == Core::CommentRepository::GetOutputNotationOf(First)) return Entry.Escapes;
			}
			// 形式を持たない事の返戻
			return {};
		}();
		// 文字参照を表す字で読んだ本文の，参照を読んだ字（元の綴りが `&` で始まり１バイトでない字，本文長に比例）
		std::vector<bool> IsReferenceChar;
		if(!View.Text.empty()) {
			// 同期の段が文毎の分割で頭を作った論理行の，グループの本文での番号（記録毎の本文の論理行の数で移す，整形仕様 8.3）
			std::vector<size_t> SplitLines;
			if(
				std::ranges::any_of(
					Group,
					[&Records](const size_t Idx) -> bool {
						// 分割で頭を作った論理行を持つ記録かの返戻
						return !Records[Idx].SplitLines.empty();
					}
				)
			) for(size_t Line = 0; const size_t Idx : Group) {
				for(const uint32_t Split : Records[Idx].SplitLines) SplitLines.push_back(Line + Split);
				Line += static_cast<size_t>(std::ranges::count(Records[Idx].Text, '\n')) + 1;
			}
			if(View.Reading) {
				const CommentStructure::ReadBody &Reading = *View.Reading;
				const std::string_view Original = Group.size() > 1 ? std::string_view(View.Joined) : std::string_view(First.Text);
				IsReferenceChar.resize(Reading.Text.size());
				for(size_t Pos = 0; Pos < Reading.Text.size(); ++Pos) {
					const size_t Begin = Reading.OriginalOffsets[Pos] - Reading.SourceOffset;
					IsReferenceChar[Pos] =
					Begin < Original.size() && Original[Begin] == '&' && Reading.OriginalOffsets[Pos + 1] != Reading.OriginalOffsets[Pos] + 1;
				}
			}
			Boundaries = FindSentenceBoundaries(
				IsDoc ? &FirstRules : nullptr,
				View.Text,
				View.StackMarker,
				View.Protected,
				true,
				{ViewRoles, View.Depth},
				View.Tags,
				SplitLines,
				&StackHeads,
				&FirstRules,
				{},
				HasValidBody ? &Changes : nullptr,
				IsReferenceChar,
				Escapes,
				nullptr,
				Structure.CanWidenSeparators(),
				&EnclosedHeads
			);
		}
		// 展開後の位置の元の綴りへの対応付けと，元の綴りでの対応の役割
		std::vector<unsigned char> MappedRoles;
		std::span<const unsigned char> Roles = ViewRoles;
		if(View.Reading) {
			const CommentStructure::ReadBody &Reading = *View.Reading;
			MappedRoles.resize(Group.size() > 1 ? View.Joined.size() : First.Text.size(), 0);
			for(size_t Pos = 0; Pos < Reading.Text.size(); ++Pos) {
				// 元の１バイトを其の儘読んだ位置だけ役割を移す（エスケープを展開した字は元の綴りに括弧を持たない）
				if(
					const size_t Begin = Reading.OriginalOffsets[Pos] - Reading.SourceOffset;
					Reading.OriginalOffsets[Pos + 1] == Reading.OriginalOffsets[Pos] + 1 ||
					ViewRoles[Pos] && (Group.size() > 1 ? View.JoinedProtected[Begin] : Structure.GetCodeMask(Group.front())[Begin]) & ReferenceMark
				) MappedRoles[Begin] = ViewRoles[Pos];
			}
			Roles = MappedRoles;
			for(std::vector<size_t> *const Heads : {&StackHeads, &EnclosedHeads}) for(size_t &Head : *Heads) {
				Head = Reading.OriginalOffsets[Head] - Reading.SourceOffset;
			}
			for(SentenceBoundary &Boundary : Boundaries) {
				Boundary.Pos = Reading.OriginalOffsets[Boundary.Pos] - Reading.SourceOffset;
				Boundary.MarkEnd = Reading.OriginalOffsets[Boundary.MarkEnd] - Reading.SourceOffset;
				Boundary.RunEnd = Reading.OriginalOffsets[Boundary.RunEnd] - Reading.SourceOffset;
				Boundary.LineBegin = Reading.OriginalOffsets[Boundary.LineBegin] - Reading.SourceOffset;
				Boundary.LineEnd = Reading.OriginalOffsets[Boundary.LineEnd] - Reading.SourceOffset;
				Boundary.Next = Reading.OriginalOffsets[Boundary.Next] - Reading.SourceOffset;
			}
			// エスケープを展開した字の変更は捨てて元の綴りを変えず，文字参照の変更は綴りの幅で残して前後の空白だけを整える（整形仕様 8.3.2）
			size_t Kept = 0;
			for(const SeparatorChange &Change : Changes) {
				const size_t Begin = Reading.OriginalOffsets[Change.Pos], End = Reading.OriginalOffsets[Change.Pos + Change.Width];
				if(End - Begin != Change.Width && !IsReferenceChar[Change.Pos]) continue;
				Changes[Kept] = Change;
				Changes[Kept].Pos = Begin - Reading.SourceOffset;
				Changes[Kept++].Width = End - Begin;
			}
			Changes.resize(Kept);
		}
		size_t BoundaryPos = 0, StackPos = 0, EnclosedPos = 0, ChangePos = 0;
		bool HasChanged = false;
		for(size_t Pos = 0; Pos < Group.size(); ++Pos) {
			const size_t Idx = Group[Pos];
			CommentRecord &Record = Records[Idx];
			const GroupView::BodyRange &Body = View.Bodies[Pos];
			const std::string StackMarker = GetOutputStackMarkerOf(Record, IsDoc);
			// 本文を編集へ移す前に，記録の本文から前のメンバーのドキュメントの頭を読む
			const std::string_view MemberHead = Core::CommentRepository::IsMemberDoc(Core::CommentRepository::GetRulesOf(Record), Record) ?
			Core::CommentRepository::GetRulesOf(Record).MemberDocHead :
			std::string_view();
			// 連結済の有効な本文を比較元に共有し，記録の所有バッファーを編集
			const bool CanMove = Group.size() > 1 && Body.Facts.IsValidUtf8;
			const std::string_view Original =
			CanMove ? std::string_view(View.Joined).substr(Body.Offset, Record.Text.size()) : std::string_view(Record.Text);
			const std::span<const unsigned char> Code = Structure.GetCodeMask(Idx);
			std::vector<unsigned char> Protected(Code.begin(), Code.end());
			std::string Text = CanMove ? std::move(Record.Text) : Record.Text;
			const size_t BoundaryBegin = BoundaryPos;
			// 位置順の境界を１度だけ対応付け，記録毎に全境界を探し直さない
			while(BoundaryPos < Boundaries.size() && Boundaries[BoundaryPos].Pos < Body.Offset + Text.size()) {
				SentenceBoundary &Boundary = Boundaries[BoundaryPos++];
				Boundary.Pos -= Body.Offset;
				Boundary.MarkEnd -= Body.Offset;
				Boundary.RunEnd -= Body.Offset;
				Boundary.LineBegin -= Body.Offset;
				Boundary.LineEnd -= Body.Offset;
				Boundary.Next -= Body.Offset;
				// 文毎に分けない囲みでは，本文の続く文境界で論理行を分けず，文を区切る句点を残す（整形仕様 8.5.2）
				if(Record.Output->ShouldKeepLine && Boundary.IsSplit) Boundary.IsSplit = Boundary.IsRemoved = false;
			}
			const size_t StackBegin = StackPos;
			while(StackPos < StackHeads.size() && StackHeads[StackPos] < Body.Offset + Text.size()) StackHeads[StackPos++] -= Body.Offset;
			// 括弧・クォートの中の記号を，後の段が論理行の区切と読まない本文の字とする（整形仕様 8.5.5）
			while(EnclosedPos < EnclosedHeads.size() && EnclosedHeads[EnclosedPos] < Body.Offset + Text.size()) {
				Protected[EnclosedHeads[EnclosedPos++] - Body.Offset] |= KeptMark;
			}
			const size_t ChangeBegin = ChangePos;
			while(ChangePos < Changes.size() && Changes[ChangePos].Pos < Body.Offset + Text.size()) Changes[ChangePos++].Pos -= Body.Offset;
			// 処理系が読むエンコーディングの宣言は，登録語から名前迄の綴りを保つ（整形仕様 5.1.2）
			// 文を分けて宣言を読む行の後へ移り，読まなくても本文の読みが変わらない宣言は，其の他の本文と同じく整える
			if(Record.Format.HasEncodingDecl) if(
				const std::optional<Core::CommentRepository::EncodingDecl> Decl =
				Core::CommentRepository::FindEncodingDecl(Core::CommentRepository::GetRulesOf(Record).OutputForms.Conditions, Original, false);
				Decl &&
				CountAddedLines(std::span(Boundaries).first(BoundaryPos), BoundaryBegin, Decl->Start) < Record.Format.EncodingRowMargin + 1ULL
			) {
				const std::span<SentenceBoundary> Own = std::span(Boundaries).subspan(BoundaryBegin, BoundaryPos - BoundaryBegin);
				const auto [Begin, End] = GetEncodingDeclRange(
					Core::CommentRepository::GetRulesOf(Record),
					Original,
					Own,
					Protected,
					*Decl,
					Record.Format.HasFixedEncodingLine
				);
				std::fill(Protected.begin() + Begin, Protected.begin() + End, StructureMark);
				// 宣言だけを残す時は，名前の後の空白を本文の字の後と同じく整える（整形仕様 8.3.2）
				if(Begin == Decl->Start && End == Decl->NameEnd) std::fill(Protected.begin() + Begin + 1, Protected.begin() + End, KeptMark);
				// 前の文を分けると処理系が宣言を読まない記録では，宣言の行の頭から文境界を保つ（整形仕様 5.1.2，8.6）
				const size_t KeptBegin = Record.Format.HasFixedEncodingLine ? Original.rfind('\n', Decl->Start) + 1 : Begin;
				for(SentenceBoundary &Boundary : Own) if(KeptBegin <= Boundary.Pos && Boundary.Pos < End) {
					Boundary.IsRemoved = false;
					Boundary.IsSplit = false;
				}
				for(size_t Change = ChangeBegin; Change < ChangePos; ++Change) {
					Changes[Change].IsKept = Changes[Change].IsKept || Begin <= Changes[Change].Pos && Changes[Change].Pos < End;
				}
			}
			const CommentNotation Notation = Core::CommentRepository::GetOutputNotationOf(Record);
			// 括弧類としない対応の無い半角の括弧の標識
			std::vector<bool> IsPlain = Roles.size() < Body.Offset + Original.size() ?
			std::vector<bool>(Original.size()) :
			GetPlainMarks(Original, Roles.subspan(Body.Offset, Original.size()), Protected);
			NormalizeBody(
				Core::CommentRepository::GetRulesOf(Record),
				Escapes,
				Text,
				std::span<const SentenceBoundary>(Boundaries).subspan(BoundaryBegin, BoundaryPos - BoundaryBegin),
				std::span<const size_t>(StackHeads).subspan(StackBegin, StackPos - StackBegin),
				std::span<const SeparatorChange>(Changes).subspan(ChangeBegin, ChangePos - ChangeBegin),
				Roles.size() < Body.Offset + Original.size() ? std::span<const unsigned char>() : Roles.subspan(Body.Offset, Original.size()),
				StackMarker,
				Record.Format.ShouldAttachFirstLine && (
					!Core::CommentRepository::IsBlockNotation(Notation) ||
					!Record.Output->ShouldFrame && Core::CommentRepository::IsClosedBlockRun(Record, Notation)
				) ?
				std::string(Core::CommentRepository::GetSymbolHeadOf(Record, std::string_view(Text).substr(0, Text.find('\n')))) :
				std::string(),
				MemberHead,
				Record.Kind == CommentKind::Trailing,
				Record.Format.CanBeEncodingHeader,
				View.Tags,
				Body.Facts,
				std::move(Protected),
				std::move(IsPlain)
			);
			// 本文が空に為った前のメンバーのドキュメントは，記号の一部の頭だけの空のコメントとして残し，概要の空の論理行を持たせず配置の段で除く（整形仕様 8.3.4）
			if(Text.empty()) Text = MemberHead;
			HasContent = HasContent || !Text.empty();
			// 記法を保つ行形式のドキュメントの内，正規化の後の論理行を行コメントで保てない物は，採用形式の囲みで置く（整形仕様 8.5.2，8.6）
			if(
				const Core::NotationRules &Rules = Core::CommentRepository::GetRulesOf(Record);
				IsDoc && MemberHead.empty() && !Record.Output->ShouldFrame && Core::CommentRepository::IsBlockLineDoc(Record) &&
				Core::CommentRepository::CanFrame(Rules, Text)
			) for(size_t Cursor = 0; !Record.Output->ShouldFrame && Cursor <= Text.size();) {
				const size_t End = std::min(Text.find('\n', Cursor), Text.size());
				if(!Core::CommentRepository::CanHoldInLineComment(Rules, std::string_view(Text).substr(Cursor, End - Cursor))) {
					Record.Output->Transformation = CommentOutput::Change::Frame;
					Record.Output->Notation = Rules.GetAdoptedFormOf(Core::CommentUse::Doc, Rules.IsInnerDoc(Record.Notation))->Notation;
					Record.Output->ShouldAttachFirstLine = false;
					Record.Output->ShouldFrame = true;
				}
				Cursor = End + 1;
			}
			if(
				Record.Output->ShouldFrame &&
				(Record.Format.ShouldSeparateLogicalLines || Record.Kind == CommentKind::OwnLine || Text.find('\n') != std::string::npos)
			) {
				Record.Format.ShouldSeparateLogicalLines = true;
				Record.Format.ShouldSeparateOpener = true;
				Record.Format.ShouldSeparateCloser = true;
			}
			if(Text != Original) {
				if(!CanMove) Record.Text = std::move(Text);
				HasChanged = true;
			}
			if(CanMove) Record.Text = std::move(Text);
		}
		// 概要を要素で表す形式の空の論理行は概要の要素の内容とし，其の要素の無い既存のドキュメントには置かない（整形仕様 8.3）
		if(
			!HasContent && IsDoc &&
			Core::VocabularyOf(FirstRules.Vocabulary, Core::DocDescription::Summary).Form != Core::DocItemForm::XmlElement
		) Records[Group.front()].Format.HasSummaryPlaceholder = true;
		if(!HasChanged) continue;
		// 変更されたグループだけを差し替え，未変更の本文と保護マスクは参照の儘共有
		for(const size_t Idx : Group) Records[Idx].StructureIndex.reset();
		if(!Next) Next.emplace(Structure);
		CommentStructure Updated = Inspect(ReadOnlyCommentView(Records, Group, IsDocs), &Structure);
		for(size_t Pos = 0; Pos < Group.size(); ++Pos) Next->Records[Group[Pos]] = std::move(Updated.Records[Pos]);
	}
	if(Next) Comments.SetStructure(std::move(*Next));
	// 終了
	return;
}
