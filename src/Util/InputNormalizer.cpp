#include "InputNormalizer.hpp"
#include "CharClass.hpp"
#include "HtmlTag.hpp"
#include "LayoutTypes.hpp"
#include "ParseAdapter.hpp"
#include "ParserAllocator.hpp"
#include "TextEdit.hpp"
#include "../Core/CommentRepository.hpp"
#include "../Profile/GrammarProfile.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * 入力の診断位置の取得関数
 * @param Offset 正規化済のテキストの位置（位置が無ければ無）
 * @return 原文の行とバイト桁（位置が無ければ無）
 */
std::optional<Core::OutputPoint> InputNormalizer::NormalizedInput::GetPoint(const std::optional<uint32_t> Offset) const {
	// 診断位置が無い場合の返戻
	if(!Offset) return std::nullopt;
	const uint32_t Pos = std::min<uint32_t>(*Offset, static_cast<uint32_t>(Text.size()));
	const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Bound =
	std::upper_bound(Offsets.begin(), Offsets.end(), std::pair<uint32_t, uint32_t>(Pos, std::numeric_limits<uint32_t>::max()));
	const std::pair<uint32_t, uint32_t> &Delta = *std::prev(Bound);
	const uint32_t Raw = Pos + Delta.second - Delta.first;
	const std::vector<uint32_t>::const_iterator Line = std::upper_bound(LineStarts.begin(), LineStarts.end(), Raw);
	// 原文上の診断位置の返戻
	return Core::OutputPoint{static_cast<uint32_t>(Line - LineStarts.begin() - 1), Raw - *std::prev(Line)};
}

/**
 * 正規化した位置と原文の位置の対応が変わる境界の取得関数
 * O(1)
 * @return 正規化した位置と原文の位置の組（原文順）
 */
std::span<const std::pair<uint32_t, uint32_t>> InputNormalizer::NormalizedInput::GetOffsets() const {
	// 位置の対応の返戻
	return Offsets;
}

/**
 * Unicode の区切を改行と読む入力に其の区切が在るかの判定関数
 * NEL・行区切・段落区切は正規化で LF に為る為，見送る時に原文へ戻せる様に控える要否の判定にも用いる
 * 原文長 B と登録した区切の総長 S に対し O(B S)
 * @param Profile 対象の文法
 * @param Src 原文
 * @return 文法が改行と読む Unicode の区切を原文が含めば `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
bool InputNormalizer::HasUnicodeSeparator(const GrammarProfile &Profile, const std::string_view Src) {
	// 文法が改行と読む Unicode 記法の取得
	const std::vector<std::string_view> &Separators = Profile.GetReading().UnicodeLineSeparators;
	// 改行と読む区切の有無の返戻
	return std::any_of(
		Separators.begin(),
		Separators.end(),
		[&Src](const std::string_view Separator) -> bool {
			// 改行に読む区切を含むかの返戻
			return Src.find(Separator) != std::string_view::npos;
		}
	);
}

/**
 * 単独の CR を行の終わりとして読む記法かの判定関数（整形仕様 5.1）
 * O(1)
 * @param Profile 対象の文法
 * @return 単独の CR を LF へ揃える記法なら `true`
 */
bool InputNormalizer::ShouldReadLoneCrAsNewline(const GrammarProfile &Profile) {
	// 文法が定める改行の読みの返戻
	return Profile.GetReading().ShouldReadLoneCrAsNewline;
}

/**
 * CRLF の正規化関数
 * リテラルとドキュメントの逐語内容の内側の CR は値其の物の為に保ち，其れ以外では LF の直前に続く CR の列を除く
 * 原文長 B と逐語範囲数 R に対し O(B + R)
 * @param Src 正規化対象の原文（CRLF を含む，結果で上書きされる）
 * @param Literals 改行を値其の物として保つ範囲（原文順）
 * @return 逐語領域の外で LF の直前に続く CR の列を除いた場合 `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
bool InputNormalizer::HasFoldedCrLfOutside(std::string &Src, const std::vector<std::pair<uint32_t, uint32_t>> &Literals) {
	// 正規化先と変更状態の準備
	std::string Normalized;
	size_t LiteralIdx = 0, Copied = 0, CrEnd = 0;
	bool IsFolded = false;
	// 原文バイトの走査
	for(size_t Idx = 0; Idx < Src.size(); ++Idx) {
		if(!(Idx & 0XFFF)) ParserAllocator::CheckInterruption(); // 中断確認を間引く下位１２ビット
		while(LiteralIdx < Literals.size() && Literals[LiteralIdx].second <= Idx) ++LiteralIdx;
		if(Src[Idx] == '\r' && Idx >= CrEnd) CrEnd = std::min(Src.find_first_not_of('\r', Idx), Src.size());
		// リテラルの先頭が LF なら，直前のトークンに含まれた CR も同じ改行に属する
		if(
			Src[Idx] == '\r' && CrEnd < Src.size() && Src[CrEnd] == '\n' &&
			!(LiteralIdx < Literals.size() && Literals[LiteralIdx].first <= Idx + (Idx + 1 == CrEnd))
		) {
			if(!IsFolded) Normalized.reserve(Src.size());
			Normalized.append(Src, Copied, Idx - Copied);
			Copied = Idx + 1;
			IsFolded = true;
		}
	}
	// 保護範囲内の CRLF だけなら，本文の再構築と置換を行わない
	if(IsFolded) {
		Normalized.append(Src, Copied, std::string::npos);
		Src = std::move(Normalized);
	}
	// リテラルの外の CRLF を畳んだか（書戻で改行様式が変わるか）の返戻
	return IsFolded;
}

/**
 * 先頭の UTF-8 の BOM の数の取得関数
 * 先頭の BOM の数 C に対し O(C)
 * @param Src 原文又は其の一部（入力の最初のコードのトークンより前の保持した間隙と其のトークンの先頭の元のバイト列を含む）
 * @return 先頭に続く BOM (EF BB BF) の数（リテラル・コメントの中の物は数えない）
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
size_t InputNormalizer::CountBom(const std::string_view Src) {
	// 先頭のエンコーディング標識の計数準備
	size_t Count = 0;
	while(Src.substr(3 * Count).starts_with("\xEF\xBB\xBF")) {
		if(!(Count & 0XFFF)) ParserAllocator::CheckInterruption(); // 中断確認を間引く下位１２ビット
		++Count;
	}
	// BOM の数の返戻
	return Count;
}

/**
 * 先頭の UTF-16，UTF-32 の BOM の有無の判定関数（整形仕様 5.1）
 * UTF-16 のマーカーと，其れに前が重ならない UTF-32 ビッグエンディアンのマーカーを読む
 * O(1)
 * @param Src 原文又は其の一部（入力の最初のコードのトークンより前の保持した間隙と其のトークンの先頭の元のバイト列を含む）
 * @return 先頭が UTF-16，UTF-32 の BOM なら `true`
 */
bool InputNormalizer::HasWideBom(const std::string_view Src) {
	// UTF-16 の両方の順と UTF-32 ビッグエンディアンのマーカーの返戻
	return Src.starts_with("\xFF\xFE") || Src.starts_with("\xFE\xFF") || Src.starts_with(std::string_view("\0\0\xFE\xFF", 4));
}

/**
 * 標準のラベルの正準名の取得関数
 * ラベル長 L と固定のラベル表の総長 E に対し O(L + E)
 * @param Reading 宣言の読取定義
 * @param Text 宣言に書かれたラベル
 * @return 実際の読みに対応する正準名（未知のラベルなら空）
 * @throws std::bad_alloc ラベルの正規化用のメモリーを確保出来ない場合
 * @throws std::length_error ラベルの長さが格納先の上限を超える場合
 */
std::string_view InputNormalizer::ReadEncodingLabel(const ReadingRules &Reading, const std::string_view Text) {
	// ASCII の空白と大小文字だけの正規化
	const size_t Start = Text.find_first_not_of(AsciiWhitespace);
	// 空白だけのラベルの返戻
	if(Start == std::string_view::npos) return std::string_view();
	std::string Name(Text.substr(Start, Text.find_last_not_of(AsciiWhitespace) - Start + 1));
	ToLowerAscii(Name);
	// 標準のラベルと，宣言の読みに適用する対応の照合
	for(const auto &[Canonical, Labels] : Reading.EncodingLabels) if(std::ranges::find(Labels, Name) != Labels.end()) {
		// 宣言の読みに対応する正準名の返戻
		for(const auto &[From, To] : Reading.EncodingPrescanReplacements) if(Canonical == From) return To;
		// 登録された正準名の返戻
		return Canonical;
	}
	// 未知のラベルの返戻
	return std::string_view();
}

/**
 * バイト列の prescan で属性を読む関数
 * 名前と値の ASCII 大小文字は呼出側で照合し，参照は未読のバイト列の中だけを指す
 * 消費するバイト数 B に対し O(B)，追加領域 O(1)
 * @param View 未読のバイト列（読んだ範囲だけ進める）
 * @return 属性の名前と値（タグの終端又は先頭範囲の終端なら無）
 */
std::optional<std::pair<std::string_view, std::string_view>> InputNormalizer::ReadEncodingAttribute(std::string_view &View) {
	// 属性名の開始位置の取得
	View.remove_prefix(std::min(View.find_first_not_of(AsciiWhitespaceAnd<'/'>), View.size()));
	// 属性が無い事の返戻
	if(View.empty() || View.front() == '>') return std::nullopt;
	// 属性名を終える ASCII の空白と記号（先頭の `=` は名前に含める）
	size_t End = std::min(View.find_first_of(AsciiWhitespaceAnd<'/', '>', '='>, 1), View.size());
	const std::string_view Name = View.substr(0, End);
	View.remove_prefix(End);
	View.remove_prefix(std::min(View.find_first_not_of(AsciiWhitespace), View.size()));
	// 値を持たない属性の返戻
	if(View.empty() || View.front() != '=') return std::pair(Name, std::string_view());
	View.remove_prefix(1);
	View.remove_prefix(std::min(View.find_first_not_of(AsciiWhitespace), View.size()));
	// 未完の属性又は空の属性値の返戻
	if(View.empty() || View.front() == '>') return std::pair(Name, std::string_view());
	// 引用された値又は空白迄の値の読取
	const bool IsQuoted = View.front() == '\'' || View.front() == '"';
	const char Quote = View.front();
	if(IsQuoted) View.remove_prefix(1);
	End = IsQuoted ? View.find(Quote) : View.find_first_of(AsciiWhitespaceAnd<'>'>);
	// 先頭範囲の終端に達した属性の返戻（prescan を中断する）
	if(End == std::string_view::npos) {
		View = std::string_view();
		// 未完の属性の返戻
		return std::nullopt;
	}
	const std::string_view Value = View.substr(0, End);
	View.remove_prefix(End + static_cast<size_t>(IsQuoted));
	// 名前と値の返戻
	return std::pair(Name, Value);
}

/**
 * `content` 属性からエンコーディングを抽出する関数
 * `charset` の ASCII 大小文字を区別せずに属性値を読む
 * 属性値の長さ B と固定のラベル表の総長 E に対し O(B + E)
 * @param Reading 宣言の読取定義
 * @param View `content` 属性の未読の値
 * @return 最初に成立した `charset` の正準名（未知又は未成立なら空）
 * @throws std::bad_alloc ラベルの正規化用のメモリーを確保出来ない場合
 * @throws std::length_error ラベルの長さが格納先の上限を超える場合
 */
std::string_view InputNormalizer::ReadContentEncoding(const ReadingRules &Reading, std::string_view View) {
	// `charset` と等号の位置の走査
	while(!View.empty()) {
		size_t Start = 0;
		while(View.size() - Start > 6 && !IsHtmlNameEqual(View.substr(Start, 7), "charset")) ++Start;
		if(View.size() - Start < 7) break;
		View.remove_prefix(Start + 7); // `charset` の７バイトを通過
		View.remove_prefix(std::min(View.find_first_not_of(AsciiWhitespace), View.size()));
		if(View.empty()) break;
		if(View.front() != '=') continue;
		View.remove_prefix(1);
		View.remove_prefix(std::min(View.find_first_not_of(AsciiWhitespace), View.size()));
		if(View.empty()) break;
		// 引用されたラベル又は次の空白・セミコロン迄のラベルの取得
		if(View.front() == '\'' || View.front() == '"') {
			const char Quote = View.front();
			View.remove_prefix(1);
			const size_t End = View.find(Quote);
			// 引用符の閉じを持つラベルだけの返戻
			return End == std::string_view::npos ? std::string_view() : ReadEncodingLabel(Reading, View.substr(0, End));
		}
		// 引用符を持たないラベルの返戻
		return ReadEncodingLabel(Reading, View.substr(0, View.find_first_of(AsciiWhitespaceAnd<';'>)));
	}
	// 成立する宣言が無い事の返戻
	return std::string_view();
}

/**
 * prescan の終了時に先頭の XML 宣言を読む関数
 * 先頭範囲の長さ B と固定のラベル表の総長 E に対し O(B + E)
 * @param Reading 宣言の読取定義
 * @param View 先頭範囲のバイト列
 * @return XML 宣言の正準名（未知又は未成立なら空）
 * @throws std::bad_alloc ラベルの正規化用のメモリーを確保出来ない場合
 * @throws std::length_error ラベルの長さが格納先の上限を超える場合
 */
std::string_view InputNormalizer::ReadXmlEncoding(const ReadingRules &Reading, std::string_view View) {
	// 大小文字を区別する XML 宣言と最初の `encoding` の識別
	const size_t Close = View.find('>'), Start = View.find("encoding");
	// XML 宣言を持たないバイト列の返戻
	if(!View.starts_with("<?xml") || Close == std::string_view::npos || Start == std::string_view::npos || Start > Close) {
		// XML 宣言が無い事の返戻
		return std::string_view();
	}
	View.remove_prefix(Start + 8); // `encoding` の８バイトを通過
	while(!View.empty() && static_cast<unsigned char>(View.front()) < 0X21) View.remove_prefix(1);
	// 値の区切を持たない宣言の返戻
	if(View.empty() || View.front() != '=') return std::string_view();
	View.remove_prefix(1);
	while(!View.empty() && static_cast<unsigned char>(View.front()) < 0X21) View.remove_prefix(1);
	// 引用された値を持たない宣言の返戻
	if(View.empty() || View.front() != '\'' && View.front() != '"') return std::string_view();
	const char Quote = View.front();
	View.remove_prefix(1);
	const size_t End = View.find(Quote);
	// 閉じた値を持たない宣言の返戻
	if(End == std::string_view::npos) return std::string_view();
	View = View.substr(0, End);
	// XML の宣言値が空白又は制御文字を含む場合の宣言無の返戻
	for(const unsigned char Byte : View) if(Byte < 0X21) return std::string_view();
	// ラベルに対応する正準名の返戻
	return ReadEncodingLabel(Reading, View);
}

/**
 * 先頭の UTF-16 の XML 開始記法の読取関数（`meta` の UTF-16 ラベルとは異なる）
 * O(1)
 * @param Text BOM を除いたドキュメント又は出力のバイト列
 * @return 開始記法が示す正準名（無ければ空）
 */
std::string_view InputNormalizer::ReadWideXmlOpener(const std::string_view Text) {
	// UTF-16 リトルエンディアンの開始記法の返戻
	if(Text.starts_with(std::string_view("<\0?\0x\0", 6))) return "utf-16le";
	// UTF-16 ビッグエンディアンの開始記法と，開始記法が無い事の返戻
	return Text.starts_with(std::string_view("\0<\0?\0x", 6)) ? "utf-16be" : std::string_view();
}

/**
 * タグを持つドキュメントの先頭の読みと解析中の宣言の照合関数
 * BOM 無で出力した結果を読む為，原文の BOM に依らず，確度を確定する最初の `meta` 宣言迄，同じ走査を続ける（整形仕様 5.1）
 * 原文長 B と固定のラベル表の総長 E に対し O(B E)，追加領域は最大のラベル長に比例する
 * @param Reading 宣言の読取定義
 * @param Text BOM を除いたドキュメント
 * @param HasEncodingConflict 解析中の宣言が先頭の読みと異なるかの格納先
 * @param ParsedEncoding 解析中の最初の要素の宣言の正準名の格納先（無ければ空）
 * @return 宣言から得た正準名（宣言が無ければ空）
 * @throws std::bad_alloc prescan 又はラベルの正規化用のメモリーを確保出来ない場合
 * @throws std::length_error 原文又はラベルの長さが格納先の上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::string_view InputNormalizer::ReadMarkupEncoding(
	const ReadingRules &Reading,
	const std::string_view Text,
	bool &HasEncodingConflict,
	std::string_view &ParsedEncoding
) {
	// バイト数で制限した prescan の準備
	const std::string_view Head = Text.substr(0, Reading.EncodingPrescanBytes);
	// UTF-16 の XML 開始記法の返戻
	if(const std::string_view Wide = ReadWideXmlOpener(Head); !Wide.empty()) return Wide;
	std::string_view View(Text), FirstParsed, RawElement;
	HtmlNameBuf NameBuf;
	bool IsEscaped = false, IsDoubleEscaped = false;
	const auto IsRawName = [&Reading, &RawElement](const std::string_view Tail) -> bool {
		// 名前の後に区切を持つ一致の返戻
		return IsHtmlNameEqual(Tail.substr(0, RawElement.size()), RawElement) && Tail.size() > RawElement.size() &&
		Reading.RawTextNameTerminators.find(Tail[RawElement.size()]) != std::string_view::npos;
	}; // 本文の終端名と区切の照合
	const auto ReplaceMetaEncoding = [&Reading](const std::string_view Name) -> std::string_view {
		// `meta` 要素だけの置換を適用した正準名の返戻
		for(const auto &[From, To] : Reading.MetaEncodingReplacements) if(Name == From) return To;
		// 置換を要しない正準名の返戻
		return Name;
	}; // 解析中と先頭範囲の宣言に共通する置換
	const auto IsTagNameStart = [](const unsigned char Byte) -> bool {
		// ASCII の英字だけがタグ名を開始する事の返戻
		return (Byte | 0X20) >= 'a' && (Byte | 0X20) <= 'z';
	}; // ASCII の大小文字を区別しないタグ名の開始条件
	// コメント・タグ・其の他のバイトの走査
	while(!View.empty()) {
		if(!(View.size() & 0XFFF)) ParserAllocator::CheckInterruption(); // 中断確認を間引く下位１２ビット
		// 先頭の確定に必要な範囲を読み終え，解析中の確度も確定した場合の走査終了
		if(!FirstParsed.empty() && Text.size() - View.size() >= Reading.EncodingPrescanBytes) break;
		if(!RawElement.empty()) {
			const bool IsClosingTag = View.starts_with(Reading.RawTextEndOpen) && IsRawName(View.substr(Reading.RawTextEndOpen.size()));
			if(RawElement == Reading.RawTextEscapeElement) {
				if(View.starts_with(Reading.RawTextEscapeOpen)) IsEscaped = true;
				else if(View.starts_with("-->")) IsEscaped = IsDoubleEscaped = false;
				else if(IsEscaped && View.starts_with('<') && IsRawName(View.substr(1))) IsDoubleEscaped = true;
			}
			if(IsClosingTag && !IsDoubleEscaped) RawElement = std::string_view();
			else {
				if(IsClosingTag) IsDoubleEscaped = false;
				View.remove_prefix(1);
				continue;
			}
		}
		if(View.starts_with("<!--")) {
			const size_t End = View.find("-->", 2);
			if(End == std::string_view::npos) break;
			View.remove_prefix(End + 2);
		} else if(
			View.starts_with('<') && IsHtmlNameEqual(View.substr(1, Reading.EncodingElementName.size()), Reading.EncodingElementName) &&
			View.size() > Reading.EncodingElementName.size() + 1 &&
			AsciiWhitespaceAnd<'/'>.find(View[Reading.EncodingElementName.size() + 1]) != std::string_view::npos
		) {
			View.remove_prefix(Reading.EncodingElementName.size() + 1);
			bool HasCharset = false, HasContent = false, HasPragma = false, WasPragmaRead = false;
			std::optional<bool> NeedsPragma;
			std::string_view Charset, ContentCharset;
			while(const std::optional<std::pair<std::string_view, std::string_view>> Attribute = ReadEncodingAttribute(View)) {
				if(const auto &[Name, Value] = *Attribute; IsHtmlNameEqual(Name, Reading.EncodingPragmaAttribute) && !HasPragma) {
					HasPragma = true;
					WasPragmaRead = IsHtmlNameEqual(Value, Reading.EncodingPragmaVal);
				} else if(IsHtmlNameEqual(Name, Reading.EncodingContentAttribute) && !HasContent) {
					HasContent = true;
					if(!NeedsPragma || FirstParsed.empty() && Charset.empty()) ContentCharset = ReadContentEncoding(Reading, Value);
					if(!NeedsPragma) {
						Charset = ContentCharset;
						if(!Charset.empty()) NeedsPragma = true;
					}
				} else if(IsHtmlNameEqual(Name, Reading.EncodingCharsetAttribute) && !HasCharset) {
					HasCharset = true;
					Charset = ReadEncodingLabel(Reading, Value);
					NeedsPragma = false;
				}
			}
			if(View.empty()) break;
			const bool IsPrescanned = Text.size() - View.size() < Reading.EncodingPrescanBytes;
			// 解析中は未知の `charset` の後でも有効な pragma の宣言を読む
			if(FirstParsed.empty()) {
				const std::string_view Parsed = HasCharset && !Charset.empty() ? Charset : WasPragmaRead ? ContentCharset : std::string_view();
				FirstParsed = ReplaceMetaEncoding(Parsed);
			}
			// 先頭範囲の読取では，未知の `charset` から pragma の宣言へ戻らない
			if(NeedsPragma && (!*NeedsPragma || WasPragmaRead) && !Charset.empty()) {
				Charset = ReplaceMetaEncoding(Charset);
				if(IsPrescanned) {
					HasEncodingConflict = !FirstParsed.empty() && FirstParsed != Charset;
					ParsedEncoding = FirstParsed;
					// 最初に成立した先頭範囲の宣言の返戻
					return Charset;
				}
			}
		} else if(
			View.size() > 1 && View[0] == '<' && (IsTagNameStart(View[1]) || View.size() > 2 && View[1] == '/' && IsTagNameStart(View[2]))
		) {
			const size_t End = View.find_first_of(AsciiWhitespaceAnd<'/', '>'>, 1);
			if(End == std::string_view::npos) break;
			const std::string_view Name = HtmlLowerName(View.substr(1, End - 1), NameBuf);
			View.remove_prefix(End);
			while(ReadEncodingAttribute(View)) {}
			if(View.empty() || Name == "plaintext") break;
			if(
				GrammarProfile::GetMarkupTraits(Name) & GrammarProfile::Raw || Name == Reading.RawTextEscapeElement ||
				Name == Reading.RawTextPlainElement
			) {
				RawElement = Name;
				IsEscaped = IsDoubleEscaped = false;
			}
		} else if(View.starts_with("<!") || View.starts_with("</") || View.starts_with("<?")) {
			const size_t End = View.find('>');
			if(End == std::string_view::npos) break;
			View.remove_prefix(End);
		}
		View.remove_prefix(1);
	}
	// 先頭範囲に `meta` 宣言が無ければ，XML 宣言又は入力の既定の UTF-8 と比較する
	const std::string_view Initial = ReadXmlEncoding(Reading, Head);
	HasEncodingConflict = !FirstParsed.empty() && FirstParsed != (Initial.empty() ? Reading.BomEncodingName : Initial);
	ParsedEncoding = FirstParsed;
	// 解析中の宣言との食違を記録した先頭の読みの返戻
	return Initial;
}

/**
 * 先頭の厳密なバイト列のエンコーディング宣言の読取関数
 * 固定長の先頭範囲 B と固定のラベル表の総長 E に対し O(B + E)
 * @param Reading 宣言の読取定義
 * @param Text BOM を除いたドキュメント
 * @return 有効な宣言の正準名（未成立又は未知のラベルなら空）
 * @throws std::bad_alloc ラベルの正規化用のメモリーを確保出来ない場合
 * @throws std::length_error ラベルの長さが格納先の上限を超える場合
 */
std::string_view InputNormalizer::ReadByteEncoding(const ReadingRules &Reading, const std::string_view Text) {
	// 厳密な先頭バイト列と ASCII のラベルの照合
	std::string_view View = Text.substr(0, Reading.EncodingPrescanBytes);
	// 宣言の開始記法が無い事の返戻
	if(!View.starts_with(Reading.EncodingBytePrefix)) return std::string_view();
	View.remove_prefix(Reading.EncodingBytePrefix.size());
	for(size_t End = 0; End < View.size(); ++End) {
		// 最初の引用符を閉じとし，後続のセミコロンも同時に照合する
		if(View[End] == Reading.EncodingByteSuffix.front()) {
			// 成立した宣言だけの返戻
			return View.substr(End).starts_with(Reading.EncodingByteSuffix) ?
			ReadEncodingLabel(Reading, View.substr(0, End)) :
			std::string_view();
		}
		// ASCII 外のバイトを含むラベルの返戻
		if(static_cast<unsigned char>(View[End]) > 0X7F) return std::string_view();
	}
	// 先頭範囲内で閉じない宣言の返戻
	return std::string_view();
}

/**
 * 先頭の範囲又は先頭のバイト列のコードで宣言を読む文法かの判定関数（整形仕様 5.1.2）
 * O(1)
 * @param Reading 宣言の読取定義
 * @return HTML の `meta` 要素又は CSS の `@charset` 規則の様に，宣言をコメントでなくコードで読む文法なら `true`
 */
bool InputNormalizer::IsPrescanDeclaration(const ReadingRules &Reading) {
	// 要素の走査又は厳密なバイト列で宣言を読むかの返戻
	return Reading.HasMarkupEncodingPrescan || !Reading.EncodingBytePrefix.empty();
}

/**
 * 入力のエンコーディング宣言の位置と値の受理判定関数
 * 宣言を処理系が読む範囲だけを調べ，登録された組の順と名前の規則を保つ
 * 原文長 B と固定の名前表の総長 E に対し O(B E)
 * @param Profile 対象の文法
 * @param Text BOM を除いた入力
 * @param HasFilePreamble ファイル全体のバイト列として読む入力か（偽は親がデコードした埋込内容）
 * @param HasBom 原文の先頭に UTF-8 の BOM が在るか
 * @param Declaration 宣言の値の範囲と，受理したソースのデコード対応の格納先
 * @return BOM と宣言の矛盾又は対応外の読みの見送理由（受理すれば無）
 * @throws std::bad_alloc 名前の読取又は正規化用のメモリーを確保出来ない場合
 * @throws std::length_error 名前の長さが格納先の上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
 */
FailureReason::Kind InputNormalizer::GetEncodingDeclFailure(
	const GrammarProfile &Profile,
	const std::string_view Text,
	const bool HasFilePreamble,
	const bool HasBom,
	EncodingDeclaration &Declaration
) {
	// 入力のエンコーディング規則の取得
	const ReadingRules &Reading = Profile.GetReading();
	// 親がデコード済の埋込内容と宣言を制限しない文法で，バイト列の宣言を読まない事の返戻
	if(!HasFilePreamble || Reading.BomEncodingName.empty() && Reading.DeclaredEncodings == EncodingRegistry::None) {
		return FailureReason::None;
	}
	const auto Judge = [&](const std::string_view Name, const size_t Offset, const bool HasLeadingBom) -> FailureReason::Kind {
		// 宣言の名前と BOM の整合の検査
		// 原文の BOM と異なる宣言で，BOM を除くと読みが変わる入力の見送理由の返戻
		if(HasLeadingBom && !Reading.BomEncodingName.empty() && Name != Reading.BomEncodingName) {
			return FailureReason::UnsupportedEncoding;
		}
		if(Reading.DeclaredEncodings != EncodingRegistry::None && !SourceEncoding::Find(Reading.DeclaredEncodings, Name)) {
			Declaration.Start = Offset;
			// 処理系が登録しない名前の見送の返戻
			return Offset == std::string::npos ? FailureReason::UnsupportedEncoding : FailureReason::UnsupportedEncodingDeclaration;
		}
		// 受理の返戻
		return FailureReason::None;
	}; // 正準名の BOM との矛盾と受理の判定
	if(IsPrescanDeclaration(Reading)) {
		bool HasEncodingConflict = false;
		const std::string_view Name = Reading.HasMarkupEncodingPrescan ?
		ReadMarkupEncoding(Reading, Text, HasEncodingConflict, Declaration.ParsedEncoding) :
		ReadByteEncoding(Reading, Text);
		// 先頭の読みを変える解析中の宣言の見送理由の返戻
		if(HasEncodingConflict) return FailureReason::UnsupportedEncoding;
		// 宣言が無い入力の返戻
		if(Name.empty()) return FailureReason::None;
		const FailureReason::Kind Reason = Judge(Name, std::string::npos, HasBom);
		if(Reason == FailureReason::None) Declaration.Name = Name;
		// 先頭範囲又は先頭のバイト列の宣言の判定の返戻
		return Reason;
	}
	const Core::CommentRepository::EncodingHeader Header =
	Core::CommentRepository::ReadEncodingHeader(Reading, Profile.GetRules().Notation.OutputForms.Conditions, Text);
	const std::string_view Declared = Text.substr(Header.NameStart, Header.NameEnd - Header.NameStart);
	std::string_view EncodingName = Declared, AlternateEncodingName;
	// 通常の宣言が無い場合だけ，処理系の起動オプションを読む
	if(
		Declared.empty() && Reading.HasSingleLineEncodingHeader &&
		Text.starts_with(Core::CommentRepository::GetOpenerOf(CommentNotation::HashBangLine))
	) {
		const auto [First, Last] = Core::CommentRepository::ReadShebangEncoding(Reading, Text.substr(0, Header.FirstLineEnd));
		EncodingName = Last;
		if(First != Last) AlternateEncodingName = First;
	}
	for(const std::string_view Encoding : {EncodingName, AlternateEncodingName}) {
		if(Encoding.empty()) continue;
		std::string Name(Encoding);
		for(char &Byte : Name) {
			Byte = Reading.EncodingNameJoiners.find(Byte) != std::string_view::npos ?
			'-' :
			static_cast<char>(std::tolower(static_cast<unsigned char>(Byte)));
		}
		for(const auto &[Prefix, Canonical] : Reading.EncodingNamePrefixes) if(Name.starts_with(Prefix)) {
			Name = Canonical;
			break;
		}
		// 行の宣言は値の位置を，起動オプションは位置無で判定し，見送の理由の返戻
		if(
			const FailureReason::Kind Reason = Judge(Name, Declared.empty() ? std::string::npos : Header.NameStart, HasBom);
			Reason != FailureReason::None
		) return Reason;
		// 宣言の読みを UTF-8 の検査より前に確定する
		if(Encoding == EncodingName) {
			Declaration.Start = Header.NameStart;
			Declaration.Name =
			Reading.DeclaredEncodings == EncodingRegistry::None ? Name : SourceEncoding::Find(Reading.DeclaredEncodings, Name)->Name;
		}
	}
	// 宣言が無い入力と，原文の BOM と読みを保てる宣言の受理の返戻
	return FailureReason::None;
}

/**
 * 出力のエンコーディングと，出力の BOM とエンコーディング宣言から選ぶ読みの取得関数（整形仕様 4.4, 5.1.1, 5.1.2, 10.2）
 * 配置の確定した出力の先頭を行頭の位置表から断片の順に１度だけ読み，出力のエンコーディングで書いたバイト列を入力と同じ受理規則で読み，見送の条件の内で BOM と宣言の位置・値で決まる物を書出の前に判定する
 * 先頭は，BOM と，ドキュメントの先頭の範囲又は処理系が宣言を読む先頭の２行を書き終える迄読み，先頭の範囲も書いたバイト数で数える
 * 頭部の宣言は，入力の受理と同じく，書いたバイトで読んだ名前と書いた文字で読んだ名前が一致する物だけを受理する
 * 書いたバイトが其の読みで書いた文字に読まれるかは書出が判定する
 * BOM と宣言を読む位置迄の出力の内部の文字のバイト数 H，最長の元の文字列の長さ L と固定の名前表の総長 E に対し O(H (L + E))
 * @param Profile 対象の文法
 * @param Input 正規化した入力
 * @param Code 配置したコードの出力
 * @param Plan 位置表を持つ配置計画
 * @return 出力のエンコーディングと選んだ読み
 * @throws FormatLimitExceeded 出力の BOM 又はエンコーディング宣言が見送の条件に当たる場合，書いたバイトと書いた文字で頭部の宣言が異なる場合と，先頭の文字を出力のエンコーディングで表せない場合（フォーマッターの不具合）
 * @throws std::bad_alloc 先頭の文字・バイト列又は名前のメモリーを確保出来ない場合
 * @throws std::length_error 先頭の文字・バイト列又は名前の長さが格納先の上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
 */
OutputEncoding InputNormalizer::ResolveOutputEncoding(
	const GrammarProfile &Profile,
	const NormalizedInput &Input,
	const LaidOutCode &Code,
	const CommentPlacementPlan &Plan
) {
	const ReadingRules &Reading = Profile.GetReading();
	OutputEncoding Result;
	Result.Encoding = Input.Encoding;
	Result.DataSize = Input.DataStart == std::string::npos ? 0 : Input.Text.size() - Input.DataStart;
	const Core::OutputLineTable &Lines = Plan.GetLineTable();
	const bool IsPrescan = IsPrescanDeclaration(Reading);
	const bool IsHeader =
	!IsPrescan && (Reading.HasSingleLineEncodingHeader || Reading.HasConditionalSecondLineEncoding || Reading.HasTemplateTags);
	// 出力の先頭の内部の文字と，其れを出力のエンコーディングで書いたバイト列（BOM と宣言を読む位置を書き終える迄，倍の長さずつ読む）
	std::string Head, Lead;
	OutputEncoding::Writer LeadWriter(Result, Lead, Lines.GetSize(), false);
	size_t Chunk = 0X40, Newlines = 0, Segment = 0; // 最初に読む内部の文字のバイト数
	for(uint32_t Read = 0; Read < Lines.GetSize(); Chunk *= 2) {
		const size_t Written = Lead.size(), Appended = Head.size();
		const uint32_t End = Read + static_cast<uint32_t>(std::min<size_t>(Chunk, Lines.GetSize() - Read));
		Lines.AppendText(Code, Plan, Segment, Read, End, Head);
		LeadWriter.GetBuffer().append(Head, Appended, std::string::npos);
		LeadWriter.Flush();
		Read = End;
		Newlines += static_cast<size_t>(std::count(Lead.begin() + static_cast<std::ptrdiff_t>(Written), Lead.end(), '\n'));
		// BOM と宣言を読む位置を書き終えた先頭の終了
		// テンプレートの頭部は，続くコメントタグの並びの後の行を書き終えれば決まる
		const bool IsHeaderRead = !Reading.HasTemplateTags ? Newlines > 1 : Lead.find(
			'\n',
			Core::CommentRepository::ReadEncodingHeader(Reading, Profile.GetRules().Notation.OutputForms.Conditions, Lead).End
		) != std::string::npos;
		if(Lead.size() > 3 && (IsPrescan ? Lead.size() + 1 > Reading.EncodingPrescanBytes : !IsHeader || IsHeaderRead)) break; // 最長の BOM (UTF-32) の４バイトを書き終えたか
	}
	const auto Reject = [] -> void {
		// 入力と異なる読みを選ぶ出力の不具合の送出
		throw FormatLimitExceeded("the output is read as a different text", FailureReason::FormatterDefect);
	}; // 見送の条件に当たる出力
	// 先頭の BOM で読みが変わる出力の送出（BOM をエンコーディングの指定と見做さない文法を除く）
	if(Reading.WideBom != WideBomReading::Opaque && (CountBom(Lead) || HasWideBom(Lead))) Reject();
	EncodingDeclaration Declaration;
	if(IsPrescan) {
		Lead.resize(std::min<size_t>(Lead.size(), Reading.EncodingPrescanBytes));
		// 先頭の範囲又は先頭のバイト列の宣言を受理しない出力の送出
		if(GetEncodingDeclFailure(Profile, Lead, true, false, Declaration) != FailureReason::None) Reject();
		const std::string_view Read = Declaration.Name;
		// 先頭の範囲より後の `meta` 要素の宣言が先頭の範囲で決めたエンコーディングと異なる出力の送出
		if(
			Reading.HasMarkupEncodingPrescan && !Input.ParsedEncoding.empty() &&
			Input.ParsedEncoding != (Read.empty() ? Reading.BomEncodingName : Read)
		) Reject();
		// 宣言は 0x00~0x7F のバイトを ASCII と読み，出力のエンコーディングの宣言では書いたバイトを其の読みで読む
		// 其の他の宣言では宣言のエンコーディングで読み，宣言の無い出力は UTF-8 として不正かで読みを選ぶ
		if(!Read.empty()) {
			const std::string_view Written = !Result.Encoding ?
			std::string_view("utf-8") :
			Result.Encoding->HasOpaqueBytes() ? std::string_view() : std::string_view(Result.Encoding->Name);
			if(Read == Written) Result.Reading = OutputEncoding::ReadingKind::Output;
			else {
				Result.Reading = OutputEncoding::ReadingKind::Declared;
				Result.Declared = SourceEncoding::Find(Reading.DeclaredEncodings, Read);
				// 登録の無い名前の送出（受理した宣言は登録された名前に限る）
				if(!Result.Declared) Reject();
			}
		}
		// 先頭の範囲又は先頭のバイト列で選ぶ読みの返戻
		return Result;
	}
	// 宣言を行で読まない文法の BOM も宣言も無い読みの返戻
	if(!IsHeader) return Result;
	// 処理系が宣言を読む頭部（シバンの次の行を含む先頭の２行，テンプレートは先頭から続くコメントタグ）を書いたバイトで読み，頭部の宣言を受理しない出力の送出
	if(GetEncodingDeclFailure(Profile, Lead, true, false, Declaration) != FailureReason::None) Reject();
	const std::string_view Read = Declaration.Name == "utf-8" ? std::string_view() : std::string_view(Declaration.Name);
	EncodingDeclaration Decoded;
	// 書いた文字で読むと宣言が異なる出力の送出（入力の受理が，宣言の行を宣言のエンコーディングで同じ宣言と読めない入力を見送る為）
	if(
		!Read.empty() &&
		(GetEncodingDeclFailure(Profile, Head, true, false, Decoded) != FailureReason::None || Decoded.Name != Declaration.Name)
	) Reject();
	const bool IsOpaque = Input.Encoding && Input.Encoding->HasOpaqueBytes();
	if(Read == (Input.Encoding ? std::string_view(Input.Encoding->Name) : std::string_view()) && !IsOpaque) {
		Result.Reading = OutputEncoding::ReadingKind::Output;
	} else if(!Read.empty()) {
		Result.Reading = OutputEncoding::ReadingKind::Declared;
		Result.Declared = SourceEncoding::Find(Reading.DeclaredEncodings, Read);
		// 登録の無い名前の送出（受理した宣言は登録された名前に限る）
		if(!Result.Declared) Reject();
	}
	// 頭部の宣言で選ぶ読みの返戻
	return Result;
}

/**
 * 出力の先頭の行が処理系の読むエンコーディングを入力から変えないかの判定関数（整形仕様 5.1.2, 8.5.2, 8.6）
 * 頭部の行の宣言を入力の受理と同じ規則で読み，正準名が入力の物と異なれば，本文を同じ文字列に読むかを確かめる
 * 頭部の長さ B，固定の名前表の総長 E と本文の読取の費用 D に対し O((B + 1) E + D)
 * @param Profile 対象の文法
 * @param Input 正規化した入力
 * @param Head 出力の先頭から続く行（各行の終わりに LF を持つ）
 * @return 変えなければ `true`，変えれば `false`（宣言を読む行が後に残り，未だ決まらなければ無）
 * @throws std::bad_alloc 名前の読取のメモリーを確保出来ない場合
 * @throws std::length_error 名前の長さが格納先の上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
 */
std::optional<bool> InputNormalizer::IsEncodingKept(
	const GrammarProfile &Profile,
	const NormalizedInput &Input,
	const std::string_view Head
) {
	const ReadingRules &Reading = Profile.GetReading();
	// 宣言をコメントの行で読まない文法の返戻
	if(!Reading.HasSingleLineEncodingHeader && !Reading.HasConditionalSecondLineEncoding) return true;
	// 宣言を読む行が後に残る頭部の返戻
	if(Core::CommentRepository::ReadEncodingHeader(Reading, Profile.GetRules().Notation.OutputForms.Conditions, Head).IsOpen) {
		return std::nullopt;
	}
	EncodingDeclaration Declaration;
	// 処理系が拒む名前の宣言の返戻
	if(GetEncodingDeclFailure(Profile, Head, true, false, Declaration) != FailureReason::None) return false;
	const std::string_view Read = Declaration.Name == "utf-8" ? std::string_view() : std::string_view(Declaration.Name);
	const std::string_view Kept =
	Input.Encoding && !Input.Encoding->HasOpaqueBytes() ? std::string_view(Input.Encoding->Name) : std::string_view();
	// 入力を読んだエンコーディングと一致する宣言の返戻
	if(Read == Kept) return true;
	std::optional<SourceEncoding> Declared = SourceEncoding::Find(Reading.DeclaredEncodings, Read.empty() ? Kept : Read);
	std::string Decoded;
	std::vector<std::pair<uint32_t, uint32_t>> Offsets;
	// 異なるエンコーディングでも本文を同じ文字列に読むか（ASCII だけの本文等）の返戻
	return Declared && Declared->Decode(Input.Text, Decoded, Offsets, false) && Decoded == Input.Text;
}

/**
 * 内部の文字を出力のエンコーディングで書いた時のバイト数の取得関数（整形仕様 5.1.1，11.3）
 * 入力が確定した出力のエンコーディングで，実行停止後のデータを持たない断片として，読み直さない出力の書出と同じ変換で書いて数える（不透明なバイトを表す字は元の１バイト）
 * 断片のバイト数 B，最長の元の文字列の長さ L と固定した表の範囲数 E に対し O(B (L + E))（全体で変換するエンコーディングは O(B log B + B (L + E))）
 * @param Input 正規化した入力
 * @param Text 書く内部の文字
 * @return 出力のエンコーディングで書いたバイト数
 * @throws FormatLimitExceeded 文字を出力のエンコーディングで表せない場合（フォーマッターの不具合）
 * @throws std::bad_alloc 書いたバイト列のメモリーを確保出来ない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
size_t InputNormalizer::GetWrittenSize(const NormalizedInput &Input, const std::string_view Text) {
	// 実行停止後のデータを持たない出力のエンコーディングでの書出
	OutputEncoding Fragment;
	Fragment.Encoding = Input.Encoding;
	std::string Bytes;
	OutputEncoding::Writer Lead(Fragment, Bytes, Text.size(), false);
	Lead.GetBuffer().append(Text);
	Lead.Flush();
	// 書いたバイト数の返戻
	return Bytes.size();
}

/**
 * 改行コードの LF 基準の正規化関数
 * 逐語領域の内側の改行を原文の儘保ち，其れ以外の改行を LF へ揃える
 * 末尾の改行の数は揃えない（中身に為る末尾は投影が保ち，其の他は出力の終端契約が揃える）
 * 原文長 N と保護範囲の収集・解析の総費用 Q に対し O(N + Q)
 * @param Profile 対象の文法
 * @param Src 正規化対象の原文（結果で上書きされる）
 * @param HasDataBoundary 確定したデータ境界を末尾に持つ原文か
 * @param HasUnicodeSeparator 原文が文法で改行と読む Unicode の区切を含むか
 * @param Reason 改行を値として保つ範囲を確定出来ず正規化しなかった理由の格納先
 * @param Trial 同じテキストを解析済なら再利用する試行解析の結果
 * @param Preparation 同じ入力世代の解析用の準備の結果の格納先
 * @param Changes 実際に変えた表現の格納先
 * @return 末尾の改行の数以外の改行の姿（CRLF・単独の CR・文法が読む Unicode の区切）を変えた場合 `true`
 * @throws FormatLimitExceeded 解析用の準備の試行解析が時間の上限を超えるか，パーサーを初期化出来ない場合
 * @throws std::bad_alloc 正規化するテキストと保護範囲の確保に失敗した場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
bool InputNormalizer::HasNormalizedNewlines(
	const GrammarProfile &Profile,
	std::string &Src,
	const bool HasDataBoundary,
	const bool HasUnicodeSeparator,
	FailureReason &Reason,
	std::optional<ParsedTree> &Trial,
	std::shared_ptr<ParsePreparation> &Preparation,
	InputNormalization &Changes
) {
	// 改行表現を変えたマーカー
	bool IsFormChanged = false;
	// 単独 CR を改行と読む言語だけ LF 化し，空白・地の文・リテラルの CR は保持
	const bool IsLoneCrNewline = ShouldReadLoneCrAsNewline(Profile);
	bool IsLoneCr = false, HasCrLf = false, HasBareLf = false;
	for(size_t Pos = 0; Pos < Src.size(); ++Pos) {
		if(!(Pos & 0XFFF)) ParserAllocator::CheckInterruption(); // 中断確認を間引く下位１２ビット
		if(Src[Pos] == '\n') {
			if(Pos && Src[Pos - 1] == '\r') HasCrLf = true;
			else HasBareLf = true;
		} else if(IsLoneCrNewline && Src[Pos] == '\r' && (Pos + 1 == Src.size() || Src[Pos + 1] != '\n')) IsLoneCr = true;
	}
	Changes.HasMixedNewlines = HasCrLf && HasBareLf;
	// 個別の改行列を含む場合
	if(IsLoneCr || HasUnicodeSeparator) {
		// 保護範囲列（確定出来なければリテラルの中を書き換えない様に正規化しない）
		const std::optional<ParseAdapter::LiteralRangeList> Protected =
		ParseAdapter::LiteralRanges(Profile, Src, HasDataBoundary, Trial, Preparation, Reason);
		// 保護範囲を確定出来ない事の返戻
		if(!Protected) return false;
		const std::vector<std::pair<uint32_t, uint32_t>> &Literals = *Protected;
		const std::vector<std::string_view> &Separators = Profile.GetReading().UnicodeLineSeparators;
		// 個別改行を LF 化する出力
		std::string Normalized;
		size_t LiteralIdx = 0, Copied = 0;
		for(size_t Idx = 0; Idx < Src.size(); ++Idx) {
			if(!(Idx & 0XFFF)) ParserAllocator::CheckInterruption(); // 中断確認を間引く下位１２ビット
			while(LiteralIdx < Literals.size() && Literals[LiteralIdx].second <= Idx) ++LiteralIdx;
			// 保護範囲内の場合
			if(LiteralIdx < Literals.size() && Literals[LiteralIdx].first <= Idx) continue;
			// 単独 CR の LF 化
			if(IsLoneCr && Src[Idx] == '\r' && (Idx + 1 == Src.size() || Src[Idx + 1] != '\n')) {
				if(!IsFormChanged) Normalized.reserve(Src.size());
				Normalized.append(Src, Copied, Idx - Copied);
				Normalized += '\n';
				Copied = Idx + 1;
				Changes.HasNormalizedCrOnly = !HasCrLf && !HasBareLf;
				IsFormChanged = true;
				continue;
			}
			if(HasUnicodeSeparator) if(
				const std::vector<std::string_view>::const_iterator Separator = std::find_if(
					Separators.begin(),
					Separators.end(),
					[&Src, Idx](const std::string_view Candidate) -> bool {
						// 此処から改行に読む区切が始まるかの返戻
						return !Src.compare(Idx, Candidate.size(), Candidate);
					}
				); Separator != Separators.end()
			) {
				// 文法が読む Unicode の区切の LF 化
				if(!IsFormChanged) Normalized.reserve(Src.size());
				Normalized.append(Src, Copied, Idx - Copied);
				Normalized += '\n';
				Idx += Separator->size() - 1;
				Copied = Idx + 1;
				Changes.HasNormalizedUnicodeSeparator = true;
				IsFormChanged = true;
			}
		}
		// 変更の無い本文は組み直さず，同じ試行解析と其のテキストを保つ
		if(IsFormChanged) {
			Normalized.append(Src, Copied, std::string::npos);
			Src = std::move(Normalized);
			Trial.reset();
			Preparation.reset();
		}
	}
	// リテラル外の CRLF の正規化
	if(Src.find("\r\n") != std::string::npos) {
		// 値を構成するリテラルの内側の CRLF を保つ為の保護範囲（整形仕様 5.1）
		const std::optional<ParseAdapter::LiteralRangeList> Literals =
		ParseAdapter::LiteralRanges(Profile, Src, HasDataBoundary, Trial, Preparation, Reason);
		// 保護範囲を確定出来ない事の返戻
		if(!Literals) return false;
		Changes.HasFoldedCrLf = HasFoldedCrLfOutside(Src, *Literals);
		if(Changes.HasFoldedCrLf) {
			Trial.reset();
			Preparation.reset();
		}
		// 改行の姿を変えた事の返戻
		return Changes.HasFoldedCrLf || IsFormChanged;
	}
	// 改行の姿を変えたかの返戻（末尾の改行の数は出力の終端契約が揃え，中身の改行は投影が保つ）
	return IsFormChanged;
}

/**
 * 入力の表現の受理の判定と正規化関数（整形仕様 4.4 の `Normalize`，5.1）
 * エンコーディング・BOM・改行様式を受理の条件と照らし，正規化したテキストを新しい値として返す（原文は書き換えない）
 * 原文長 N とテキストの正規化・試行解析の総費用 Q に対し O(N + Q)
 * @param Profile 対象の文法
 * @param RawSrc 整形対象の原文
 * @param HasFilePreamble ファイル全体のバイト列として読む入力か（偽は親がデコードした埋込内容）
 * @param OpaqueBase 親が不透明なバイトを表した字の先頭（親が不透明なバイトを読まなければ０）
 * @return 正規化の結果（受理しない入力は見送理由を持つ）
 * @throws std::bad_alloc 正規化するテキストと解析結果の確保に失敗した場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws FormatLimitExceeded 入力受理の試行解析を初期化出来ない場合又は解析の期限を超えた場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
InputNormalizer::NormalizedInput InputNormalizer::Normalize(
	const GrammarProfile &Profile,
	const std::string &RawSrc,
	const bool HasFilePreamble,
	const char32_t OpaqueBase
) {
	// 入力の正規化の結果の構築準備
	NormalizedInput Input;
	Input.HasFilePreamble = HasFilePreamble;
	// UTF-16, UTF-32 の BOM の読みを文法と入力契約から確定する（UTF-16 のマーカーと，其れに前が重ならない UTF-32 ビッグエンディアンのマーカー）
	// 空文字は一律に拒まず，文法が受理するかで判る（整形仕様 5.1）
	const ReadingRules &Reading = Profile.GetReading();
	std::string EncodingSource;
	std::vector<std::pair<uint32_t, uint32_t>> EncodingOffsets;
	const bool IsWideBom = HasWideBom(RawSrc);
	if(IsWideBom && (!HasFilePreamble || Reading.WideBom == WideBomReading::Reject)) {
		Input.Reason = FailureReason::UnsupportedEncoding;
		// 対応外エンコーディングの見送の返戻
		return Input;
	}
	const bool IsWideChanged = IsWideBom && Reading.WideBom == WideBomReading::Decode;
	if(IsWideChanged) {
		if(!SourceEncoding::DecodeWide(RawSrc, EncodingSource, EncodingOffsets)) {
			Input.Reason = FailureReason::UnsupportedEncoding;
			// 入力の読みを確定出来ない事の返戻
			return Input;
		}
		Input.Text = EncodingSource;
	} else Input.Text = RawSrc;
	// ファイル先頭の UTF-8 の BOM １個だけの除去（BOM をエンコーディングの指定と見做さない文法は地の文の内容として残す）
	const size_t BomCount = HasFilePreamble && !IsWideChanged && Reading.WideBom != WideBomReading::Opaque ? CountBom(RawSrc) : 0;
	Input.Changes.HasDecodedWideBom = IsWideChanged;
	Input.Changes.HasRemovedBom = BomCount;
	if(BomCount) Input.Text.erase(0, 3);
	// ２個目以降は普通の U+FEFF であり，パーサーへ新しい先頭の BOM として渡さない
	if(BomCount > 1 && !Profile.GetReading().CanReadByteOrderMarkAsSpace) {
		// 処理系がコード内の U+FEFF を拒む入力と，BOM 無の出力の先頭では BOM と区別出来ない本文の U+FEFF を保てない入力（整形仕様 5.1）
		if(Profile.GetReading().ShouldRejectExtraLeadingBom) {
			Input.Reason = FailureReason::InputSyntaxError;
			Input.ReasonPoint = Core::OutputPoint{0, 3};
		} else Input.Reason = FailureReason::LeadingTextLost;
		// 先頭の U+FEFF を読めない又は保てない入力の見送の返戻
		return Input;
	}
	// 宣言は処理系がデータの境界より前の頭部から読む為，データを切り離す前のテキストで読む
	EncodingDeclaration Declaration;
	Input.Reason = GetEncodingDeclFailure(Profile, Input.Text, HasFilePreamble, static_cast<bool>(BomCount), Declaration);
	if(Input.Reason != FailureReason::None && Declaration.Start != std::string::npos) {
		// 正規化前の頭部だけで診断位置を確定し，未構築の位置対応表を参照しない
		Core::OutputPoint Point;
		const size_t RawOffset = Declaration.Start + (BomCount ? 3 : 0);
		const bool IsLoneCrNewline = ShouldReadLoneCrAsNewline(Profile);
		for(size_t Pos = 0; Pos < RawOffset; ++Pos) {
			if(!(Pos & 0XFFF)) ParserAllocator::CheckInterruption(); // 中断確認を間引く下位１２ビット
			if(RawSrc[Pos] == '\n' || RawSrc[Pos] == '\r' && IsLoneCrNewline) {
				if(RawSrc[Pos] == '\r' && Pos + 1 < RawOffset && RawSrc[Pos + 1] == '\n') ++Pos;
				++Point.Row;
				Point.Column = 0;
			} else ++Point.Column;
		}
		Input.ReasonPoint = Point;
	}
	// 原文の BOM と宣言の有効性・値を確定出来ない入力の見送の返戻
	if(Input.Reason != FailureReason::None) return Input;
	// 解析中の最初の宣言（整形仕様 5.1.2）
	Input.ParsedEncoding = Declaration.ParsedEncoding;
	// 宣言のエンコーディングでデコードし，宣言も BOM も無い不正な UTF-8 だけを不透明な文字として読む（整形仕様 5.1）
	bool IsEncodingChanged = IsWideChanged;
	const bool IsDeclaredUtf8 = Declaration.Name == "utf-8";
	const bool IsDeclared =
	HasFilePreamble && !Declaration.Name.empty() && !IsDeclaredUtf8 && Reading.DeclaredEncodings != EncodingRegistry::None;
	if(IsDeclared) if(std::optional<SourceEncoding> Found = SourceEncoding::Find(Reading.DeclaredEncodings, Declaration.Name)) {
		Input.Encoding = std::make_shared<SourceEncoding>(std::move(*Found));
	}
	// コードの後の逐語データを正規化とエンコーディング検査の対象から外す（試行解析は BOM を除いたテキストで行い，後の解析で再利用する）
	// 宣言のエンコーディングで読む入力は，宣言に従ってデコードした文字でデータの境界を読み，境界が無ければ其のデコードを再利用する（整形仕様 5.1.2，5.2）
	std::string WholeText; // 境界を読んだデコードの文字（境界が無い時に再利用する）
	std::vector<std::pair<uint32_t, uint32_t>> WholeOffsets; // 境界を読んだデコードの文字境界と原文位置の対応
	const size_t DataStart = Input.Encoding ?
	GetDecodedDataStart(Profile, *Input.Encoding, Input.Text, WholeText, WholeOffsets, Input.Reason) :
	ParseAdapter::GetHaltedDataStart(Profile, Input.Text, Input.Trial, Input.Reason);
	// 初期化失敗は通常の見送へ落とさず，呼出側の失敗処理へ渡す
	if(Input.Reason == FailureReason::ParserInitFailed) throw FormatLimitExceeded(Input.Reason.GetText(), Input.Reason.Val);
	// 境界解析の期限切又は境界の無い原文の読めない字で正規化を始めない事の返戻
	if(Input.Reason != FailureReason::None) return Input;
	std::string Data;
	if(DataStart != std::string::npos) {
		Data.assign(Input.Text, DataStart);
		Input.Text.resize(DataStart);
		Input.Trial.reset();
	}
	if(!IsDeclared && !TextEdit::IsValidUtf8(Input.Text)) {
		std::optional<SourceEncoding> Opaque;
		if(HasFilePreamble && !BomCount && !IsDeclaredUtf8) Opaque = SourceEncoding::Opaque(Input.Text);
		if(!Opaque) {
			Input.Reason = FailureReason::UnsupportedEncoding;
			// UTF-8 として読めない入力の返戻
			return Input;
		}
		Input.Encoding = std::make_shared<SourceEncoding>(std::move(*Opaque));
	}
	if(Input.Encoding) {
		// 境界を読んだデコードが全体を読んで居れば，同じ原文をデコードし直さない
		const bool IsDecoded = !WholeOffsets.empty();
		if(IsDecoded) {
			EncodingSource = std::move(WholeText);
			EncodingOffsets = std::move(WholeOffsets);
		} else if(!Input.Encoding->Decode(Input.Text, EncodingSource, EncodingOffsets, false)) {
			Input.Reason = FailureReason::UnsupportedEncoding;
			// 宣言のエンコーディングとして不正なバイト列を持つ入力の返戻
			return Input;
		}
		// 先頭の範囲又は先頭のバイト列の宣言は，0x00~0x7F を ASCII と読むエンコーディングだけを受理し，宣言のバイト列の読みが変わらない為に読み直さない
		if(!Input.Encoding->HasOpaqueBytes() && !IsPrescanDeclaration(Reading)) {
			// デコードした文字で宣言を読み直し，宣言の行を同じ宣言と読めないエンコーディングを見送る
			EncodingDeclaration Decoded;
			if(
				GetEncodingDeclFailure(Profile, EncodingSource, HasFilePreamble, false, Decoded) != FailureReason::None ||
				Decoded.Name != Declaration.Name
			) {
				Input.Reason = FailureReason::UnsupportedEncoding;
				// 宣言の行を宣言のエンコーディングで読めない入力の返戻
				return Input;
			}
		}
		Input.Text = EncodingSource;
		Input.Trial.reset();
		Input.Preparation.reset();
		IsEncodingChanged = true;
	}
	// 地の文と文字列・コメントの本文の NUL をパーサーの終端と区別する準備（エンコーディングの読みに依らない）
	const auto PrepareNuls = [&Profile, &Reading, &Input, DataStart] -> void {
		if(!(Reading.HasOuterText || Reading.CanQuoteNul || Reading.CanCommentNul) || Input.Text.find('\0') == std::string::npos) {
			// NUL を区別しない文法と NUL の無い本文の返戻
			return;
		}
		Input.Preparation = std::make_shared<ParsePreparation>();
		ParseAdapter::PrepareTextNuls(Profile, Input.Text, DataStart != std::string::npos, *Input.Preparation);
		Input.Trial.reset();
		// 終了
		return;
	};
	PrepareNuls();
	// 改行の正規化（改行を値として保つ範囲を確定出来なければ正規化せずに見送る）
	const bool IsNewlineChanged = HasNormalizedNewlines(
		Profile,
		Input.Text,
		DataStart != std::string::npos,
		HasUnicodeSeparator(Profile, Input.Text),
		Input.Reason,
		Input.Trial,
		Input.Preparation,
		Input.Changes
	);
	Input.IsFormChanged = IsEncodingChanged || IsNewlineChanged || Input.Changes.HasRemovedBom;
	// 保護範囲の解析の初期化失敗は呼出側の失敗処理へ渡す
	if(Input.Reason == FailureReason::ParserInitFailed) throw FormatLimitExceeded(Input.Reason.GetText(), Input.Reason.Val);
	// 改行を正規化出来ない入力の見送の返戻
	if(Input.Reason != FailureReason::None) return Input;
	// 改行の正規化で本文と共に捨てた準備の作り直し
	if(IsNewlineChanged) PrepareNuls();
	// 文法が受理する位置の外に在る不透明なバイトを含む最小のノードを保護する単位（整形仕様 5.1.1，5.4，埋込データは其の外）
	Input.OpaqueBase = OpaqueBase ? OpaqueBase : Input.Encoding ? Input.Encoding->GetOpaqueBase() : 0;
	if(Input.OpaqueBase) {
		// NUL を区別する準備を伴う本文は，準備の無い試行解析を後の解析へ渡さない
		std::optional<ParsedTree> Unprepared;
		Input.OpaqueUnits = GetRejectedOpaqueUnits(
			Profile,
			Input.Text,
			DataStart != std::string::npos,
			Input.OpaqueBase,
			Input.Preparation ? Unprepared : Input.Trial
		);
	}
	// コードの後の逐語データの復帰
	if(DataStart != std::string::npos) Input.DataStart = Input.Text.size();
	Input.Text += Data;
	if(Input.Encoding) Input.Encoding->TrailingData = Data;
	if(IsEncodingChanged) EncodingSource += Data;
	// 正規化した本文と位置対応の記録
	// 正規化で確定したテキストと原文の対応を所有する（逐語範囲を再判定しない）
	Input.LineStarts.push_back(0);
	const std::string &PositionSource = IsEncodingChanged ? EncodingSource : RawSrc;
	size_t RawPos = IsEncodingChanged ? 0 : Input.Changes.HasRemovedBom ? 3 : 0, EncodingIdx = 0;
	const auto OriginalPosition = [&](const size_t Pos) -> uint32_t {
		// 単調に進むデコード位置から原文の位置への対応
		if(!IsEncodingChanged) return static_cast<uint32_t>(Pos);
		while(EncodingIdx + 1 < EncodingOffsets.size() && EncodingOffsets[EncodingIdx + 1].first <= Pos) ++EncodingIdx;
		// 原文上のバイト位置の返戻
		return static_cast<uint32_t>(Pos - EncodingOffsets[EncodingIdx].first + EncodingOffsets[EncodingIdx].second);
	}; // 正規化前の各バイト境界の原文上の位置
	uint32_t OriginalPos = OriginalPosition(RawPos);
	Input.Offsets.emplace_back(0, OriginalPos);
	// 原文と同じテキストは位置の差分を持たず，改行位置だけを検索して同じ行頭表を作る
	if(!Input.IsFormChanged) {
		for(size_t End = Input.Text.find('\n'); End != std::string::npos; End = Input.Text.find('\n', End + 1)) {
			Input.LineStarts.push_back(static_cast<uint32_t>(End + 1));
		}
		// テキストを変えて居ない正規化結果の返戻
		return Input;
	}
	for(size_t Pos = 0; Pos < Input.Text.size(); ++Pos) {
		if(!(Pos & 0XFFF)) ParserAllocator::CheckInterruption(); // 中断確認を間引く下位１２ビット
		size_t RawEnd = RawPos + 1;
		if(Input.Text[Pos] == '\n' && PositionSource[RawPos] != '\n') {
			if(PositionSource[RawPos] == '\r' && RawEnd < PositionSource.size() && PositionSource[RawEnd] == '\n') ++RawEnd;
			else if(const unsigned char Byte = static_cast<unsigned char>(PositionSource[RawPos]); Byte > 0XBF) {
				RawEnd = RawPos + (Byte > 0XDF ? 3 : 2);
			}
		}
		const uint32_t OriginalEnd = OriginalPosition(RawEnd);
		if(Input.Text[Pos] == '\n') Input.LineStarts.push_back(OriginalEnd);
		if(OriginalEnd != OriginalPos + 1) Input.Offsets.emplace_back(static_cast<uint32_t>(Pos + 1), OriginalEnd);
		RawPos = RawEnd;
		OriginalPos = OriginalEnd;
	}
	// 正規化の結果の返戻
	return Input;
}

/**
 * 受理する位置の外の不透明な文字を含む最小のノードの取得関数（整形仕様 5.1.1, 5.2, 5.4）
 * 各不透明な文字を，其の位置を含む最も内側のノード（子の間の隙間は親）が受理する内容に属するかで照合し，属さなければ其の位置を含む最小の名前付のノードを返す
 * トークン化前にエスケープを展開する文法は，展開後の構造で位置を読み，展開で生じた文字でなく元の不透明な文字だけを照合する
 * 本文長 B，ノード数 V と試行解析の費用 P に対し O(B + V + P)
 * @param Profile 対象の文法
 * @param Src 不透明な文字を可逆に表したテキスト
 * @param HasDataBoundary 確定したデータ境界を末尾に持つテキストか
 * @param Base 不透明なバイトを表す字の先頭
 * @param Trial 同じテキストの試行解析の結果（無ければ此処で解析して格納し，展開後の構造で読む場合は使わない）
 * @return 受理する位置の外の不透明な文字を含む最小の名前付のノードの原文順の範囲（重なる物は外側だけ）
 * @throws FormatLimitExceeded 試行解析の初期化が失敗した場合又は解析の期限を超えた場合
 * @throws std::bad_alloc 試行解析又は走査のメモリーを確保出来ない場合
 * @throws std::length_error 展開後のテキスト又は境界の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::vector<std::pair<uint32_t, uint32_t>> InputNormalizer::GetRejectedOpaqueUnits(
	const GrammarProfile &Profile,
	const std::string &Src,
	const bool HasDataBoundary,
	const char32_t Base,
	std::optional<ParsedTree> &Trial
) {
	const OpaqueByteScope Scope = Profile.GetReading().OpaqueBytes;
	std::vector<std::pair<uint32_t, uint32_t>> Units;
	// 全ての位置を受理する文法の返戻
	if(Scope == OpaqueByteScope::All) return Units;
	// トークン化前の展開（不正なエスケープは展開せず，元のテキストの構造で読む）
	std::optional<LexemeReading> Expanded;
	std::optional<ParsedTree> ExpandedTrial;
	if(Profile.GetRules().Notation.ShouldDecodeUnicodeEscapes && Src.find("\\u") != std::string::npos) {
		Expanded = ParseAdapter::ReadUnicodeEscapes(Src);
	}
	// テンプレートは処理系の変換したプログラムで読み，地の文と区切を其のプログラムの語の内容とする（整形仕様 3.1）
	std::optional<ParsedTree> TemplateTrial;
	if(Expanded) ExpandedTrial.emplace(Profile, Expanded->Text);
	else if(Profile.GetReading().HasTemplateTags) TemplateTrial = ParseAdapter::ParseTemplateTrial(Profile, Src, HasDataBoundary);
	if(!ExpandedTrial && !TemplateTrial && !Trial) Trial.emplace(Profile, Src);
	const ParsedTree &Tree = ExpandedTrial ? *ExpandedTrial : TemplateTrial ? *TemplateTrial : *Trial;
	// 解析の未完了理由を，位置の不適合と区別して例外境界へ渡す
	if(!Tree.IsParsed()) {
		const FailureReason Reason(Tree.HasExpiredParse() ? FailureReason::ParseTimeExceeded : FailureReason::ParserInitFailed);
		throw FormatLimitExceeded(Reason.GetText(), Reason.Val);
	}
	// 開いたノード
	struct Region {
		uint32_t End; // ノードの終わり
		bool IsContent; // 不透明な文字を受理する内容か
		std::pair<uint32_t, uint32_t> Unit; // ノードを含む最小の名前付のノードの範囲
	};
	std::vector<Region> Regions;
	const auto ToSource = [&Expanded, &TemplateTrial, &Src](const size_t Offset) -> uint32_t {
		// 準備した本文の位置の元のバイト位置の返戻
		if(TemplateTrial) return TemplateTrial->OffsetInInput(static_cast<uint32_t>(Offset));
		// 展開後の位置の元のバイト位置の返戻
		return static_cast<uint32_t>(
			!Expanded ? Offset : Offset < Expanded->OriginalOffsets.size() ? Expanded->OriginalOffsets[Offset] : Src.size()
		);
	}; // 展開後又は準備した本文の位置から元のバイト位置への対応
	size_t Pos = 0;
	const auto Scan = [&](const size_t End, const bool IsContent, const std::pair<uint32_t, uint32_t> &Unit) -> void {
		// 展開後の位置は元のバイトへ戻す（エスケープから生じた文字は其のエスケープの `\` に対応する）
		for(; Pos < End; ++Pos) {
			if(IsContent) continue;
			// 準備した本文は地の文と区切を語へ置き換えて居る為，其の本文の字を読む
			const std::string &Read = TemplateTrial ? static_cast<const std::string &>(*TemplateTrial) : Src;
			size_t At = TemplateTrial ? Pos : ToSource(Pos);
			char32_t Point = 0;
			if(
				At >= Read.size() || static_cast<unsigned char>(Read[At]) < 0X80 || !TextEdit::IsUtf8Decoded(Read, At, Point) || Point < Base ||
				Point - Base > 0X7F
			) continue;
			// 前の単位に含まれる単位は加えない
			if(Units.empty() || Units.back().second <= Unit.first) Units.push_back(Unit);
			else if(Unit.first <= Units.back().first && Units.back().second <= Unit.second) Units.back() = Unit;
		}
		// 終了
		return;
	}; // 照合済の位置から終端迄の内外の照合
	const std::pair<uint32_t, uint32_t> RootUnit(0, static_cast<uint32_t>(Src.size()));
	WalkChildrenCursor(
		Tree.GetRoot(),
		[&](const TSNode Node) -> bool {
			const uint32_t Start = Tree.GetStart(Node), End = Tree.GetEnd(Node);
			// 閉じたノードの残りを其のノードの内外で照合する
			while(!Regions.empty() && Regions.back().End <= Start) {
				Scan(Regions.back().End, Regions.back().IsContent, Regions.back().Unit);
				Regions.pop_back();
			}
			const bool IsParentContent = !Regions.empty() && Regions.back().IsContent;
			const std::pair<uint32_t, uint32_t> ParentUnit = Regions.empty() ? RootUnit : Regions.back().Unit;
			Scan(Start, IsParentContent, ParentUnit);
			// 文字列の補間はコードとして読み，テンプレートの地の文と区切は地の文として読む
			const LexemeRestoration *const Restored = Profile.GetReading().HasTemplateTags && !ts_node_child_count(Node) ?
			Tree.GetRestorationAt(ts_node_start_byte(Node), ts_node_end_byte(Node)) :
			nullptr;
			const bool IsContent = !Tree.Is(Node, Core::Role::StrInterpolation) && (
				IsParentContent || Scope != OpaqueByteScope::None && Tree.Is(Node, Core::Role::Comment) ||
				Scope == OpaqueByteScope::Content && Tree.Is(Node, Core::Role::OpaqueByteHost) || Restored && Restored->IsTemplateBoundary
			);
			const std::pair<uint32_t, uint32_t> Unit = ts_node_is_named(Node) ? std::pair(ToSource(Start), ToSource(End)) : ParentUnit;
			if(ts_node_child_count(Node)) {
				Regions.push_back({End, IsContent, Unit});
				// 子への走査の継続の返戻
				return true;
			}
			Scan(End, IsContent, Unit);
			// 葉の照合を終えた事の返戻
			return false;
		}
	);
	for(; !Regions.empty(); Regions.pop_back()) Scan(Regions.back().End, Regions.back().IsContent, Regions.back().Unit);
	// 根の外の照合
	Scan(Tree.size(), false, RootUnit);
	// 受理する位置の外の不透明な文字を含む最小のノードの返戻
	return Units;
}

/**
 * 宣言に従ってデコードした文字で読む実行停止後のデータの開始位置の取得関数（整形仕様 5.1.2，5.6）
 * データは宣言のエンコーディングで読めなくても良い為，読めない字は代用の字１つとして読み飛ばし，其の後のトークンの対応を保った全体で境界を読み，原文のバイト位置へ戻す
 * 境界が在ればデータの記録を含むデコードを捨て，境界が無ければ全体のデコードを後の解析へ渡し，読めない字の在る原文を見送る
 * 原文長 B，固定した表の範囲数 E と境界の試行解析の費用 Q に対し O(B log E + Q)
 * @param Profile 対象の文法
 * @param Encoding 宣言のエンコーディング（境界が無ければ全体のデコードの記録を持つ）
 * @param Src 原文（先頭の BOM を除く）
 * @param Decoded 境界が無い場合のデコードした文字の格納先
 * @param Offsets 境界が無い場合の文字境界と原文位置の対応の格納先（境界が在れば空）
 * @param Reason 試行解析の期限切・初期化失敗又は境界の無い原文の読めない字の格納先
 * @return データの原文での開始位置（無ければ `std::string::npos`）
 * @throws FormatLimitExceeded テンプレートの試行解析が上限を超える場合
 * @throws std::bad_alloc デコードした文字・位置の対応又は試行解析のメモリーを確保出来ない場合
 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
size_t InputNormalizer::GetDecodedDataStart(
	const GrammarProfile &Profile,
	SourceEncoding &Encoding,
	const std::string &Src,
	std::string &Decoded,
	std::vector<std::pair<uint32_t, uint32_t>> &Offsets,
	FailureReason &Reason
) {
	const ReadingRules &Reading = Profile.GetReading();
	// データを持たない文法と，マーカーの無い原文の返戻（宣言を読む処理系は ASCII の文字を同じ１バイトからだけ読む）
	if(
		!Reading.HasHaltedData && (Reading.TrailingDataMarker.empty() || Src.find(Reading.TrailingDataMarker) == std::string::npos)
	) return std::string::npos;
	const bool IsValid = Encoding.Decode(Src, Decoded, Offsets, true);
	std::optional<ParsedTree> Trial;
	const size_t DataStart = ParseAdapter::GetHaltedDataStart(Profile, Decoded, Trial, Reason);
	if(DataStart == std::string::npos) {
		// 境界の無い原文の読めない字は，コードの字として宣言のエンコーディングで読めない
		if(!IsValid && Reason == FailureReason::None) Reason = FailureReason::UnsupportedEncoding;
		// 境界の無い原文の返戻
		return std::string::npos;
	}
	const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Bound = std::upper_bound(
		Offsets.begin(),
		Offsets.end(),
		std::pair<uint32_t, uint32_t>(static_cast<uint32_t>(DataStart), std::numeric_limits<uint32_t>::max())
	);
	const size_t RawStart = DataStart - std::prev(Bound)->first + std::prev(Bound)->second;
	// コードの部分を読み直す為に，データの記録を含むデコードを捨てる
	Encoding.Storage.reset();
	Offsets.clear();
	// 境界の原文上のバイト位置の返戻
	return RawStart;
}
