#pragma once

#include "../Profile/UnicodeAlphanumeric.hpp"
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

/**
 * Unicode の行内空白（一般カテゴリー Zs）の判定関数
 * O(1)
 * @param Point コードポイント
 * @return Zs の字なら `true`
 */
inline bool IsUnicodeSpace(const char32_t Point) {
	// Unicode の行内空白かの返戻
	return Point == 0X20 || Point == 0XA0 || Point == 0X1680 || Point > 0X1FFF && Point < 0X200B || Point == 0X202F ||
	Point == 0X205F || Point == 0X3000;
}

template<char ...Extra> inline constexpr char AsciiWhitespaceChars[] = {'\t', '\n', '\f', '\r', ' ', Extra...}; // HTML, CSS の ASCII の空白（タブ・改行・改ページ・復帰・空白）と加えた区切の字

template<char ...Extra> inline constexpr std::string_view AsciiWhitespaceAnd =
std::string_view(AsciiWhitespaceChars<Extra...>, sizeof(AsciiWhitespaceChars<Extra...>)); // ASCII の空白と加えた区切の字の集合

inline constexpr std::string_view AsciiWhitespace = AsciiWhitespaceAnd<>; // ASCII の空白の集合

/**
 * CSS の空白の判定関数
 * O(1)
 * @param Char 判定する字
 * @return ASCII の空白（空白・タブ・改行・復帰・改ページ）の何れかなら `true`
 */
inline bool IsCssWhitespace(const char Char) {
	// CSS の空白かの返戻
	return AsciiWhitespace.find(Char) != std::string_view::npos;
}

enum class UnicodeAlnumKind : uint8_t {None, Letter, Number}; // Unicode の英数字の種類 // 英数字でない字 // 英字 // 数字

/**
 * 詰めた Unicode の固定表からコードポイントを含む区間を探す関数
 * 区間は末尾の昇順とし，最上位の種類ビットを除く上位ビットに先頭，下位２１ビットに末尾を持つ
 * 区間数 R に対し O(log R)，追加メモリー O(1)
 * @param Ranges 照合する固定区間表
 * @param Point 判定するコードポイント
 * @return 含む区間へのポインター，無ければ `nullptr`
 */
inline const uint64_t *FindUnicodeRange(const std::span<const uint64_t> Ranges, const char32_t Point) {
	// 空の表の返戻
	if(Ranges.empty()) return nullptr;
	const uint64_t *const End = Ranges.data() + Ranges.size();
	const uint64_t *const Found = std::lower_bound(
		Ranges.data(),
		End,
		Point,
		[](const uint64_t Range, const char32_t Value) -> bool {
			// 区間の末尾と照会するコードポイントの比較の返戻
			return (Range & 0X1FFFFF) < Value;
		}
	);
	// 末尾を通過して居ない最初の区間に含まれるかの返戻
	return Found == End || (*Found & 0X7FFFFFFFFFFFFFFF) >> 21 > Point ? nullptr : Found;
}

/**
 * Unicode の英数字の種類の取得関数
 * ラテン文字・其の互換形と各文字種の数字を固定表で読み，仮名・漢字を英字に含めない
 * 固定区間の数 R に対し O(log R)，追加メモリー O(1)
 * @param Point 判定するコードポイント
 * @return 英字・数字・其の他の種類
 */
inline UnicodeAlnumKind GetUnicodeAlnumKind(const char32_t Point) {
	// 文字種の判定
	if(Point < 0X80) {
		// ASCII の既存の分類の返戻
		return std::isdigit(static_cast<unsigned char>(Point)) ?
		UnicodeAlnumKind::Number :
		std::isalpha(static_cast<unsigned char>(Point)) ? UnicodeAlnumKind::Letter : UnicodeAlnumKind::None;
	}
	const uint64_t *const Found = FindUnicodeRange(Core::UnicodeAlphanumeric::Ranges, Point);
	// 末尾を通過して居ない最初の区間に含まれない事の返戻
	if(!Found) return UnicodeAlnumKind::None;
	// 固定表へ記録した文字・数字の種類の返戻
	return *Found >> 63 ? UnicodeAlnumKind::Number : UnicodeAlnumKind::Letter;
}

// 数値トークンの基数と，値を表す部分の終端
struct NumericHead {
	uint32_t Base = 10; // 整数の基数
	size_t End = 0; // 接尾辞又は小数点・指数の開始
};

/**
 * 数値トークンの基数の読取関数
 * O(1)
 * @param Text 数値トークン
 * @param HasLeadingZeroOctal 先頭の零が８進を指定するか
 * @return 基数と接頭辞の終端
 */
inline NumericHead ReadNumericPrefix(const std::string_view Text, const bool HasLeadingZeroOctal) {
	// 基数と接頭辞の初期化
	NumericHead Head;
	if(Text.size() > 1 && Text[0] == '0') {
		// 接頭辞の記号に対応する整数の基数
		const auto GetBase = [](const unsigned char Mark) -> uint32_t {
			// 接頭辞の記号に依る基数の選択
			switch(Mark) {
			case 'b':
				return 2;
			case 'o':
				return 8;
			case 'x':
				return 16;
			default:
				return 10;
			}
		};
		Head.Base = GetBase(static_cast<unsigned char>(Text[1] | 0X20));
		if(Head.Base != 10) Head.End = 2;
		else if(HasLeadingZeroOctal && std::isdigit(static_cast<unsigned char>(Text[1]))) Head.Base = 8;
	}
	// 基数と接頭辞の返戻
	return Head;
}

/**
 * 数値トークンの整数部の読取関数
 * 桁区切と基数を先に読み，１６進の桁を型の接尾辞と区別する
 * 整数部のテキスト長 L に対し O(L)
 * @param Text 数値トークン
 * @return 基数と整数部の終端
 */
inline NumericHead ReadNumericHead(const std::string_view Text) {
	// 基数と整数部の走査の準備
	NumericHead Head = ReadNumericPrefix(Text, false);
	for(; Head.End < Text.size(); ++Head.End) {
		const unsigned char Char = Text[Head.End];
		if(Char == '_' || Char == '\'') continue;
		const int Lower = std::tolower(Char);
		if(
			const uint32_t Digit = std::isdigit(Char) ?
			static_cast<uint32_t>(Char - '0') :
			Lower >= 'a' && Lower <= 'f' ? static_cast<uint32_t>(Lower + 10 - 'a') : Head.Base;
			Digit >= Head.Base
		) break;
	}
	// 型の接尾辞を含めない整数部の返戻
	return Head;
}

/**
 * 数値トークンの小数部と指数の読取関数
 * 整数部の後のテキスト長 L に対し O(L)
 * @param Text 数値トークン
 * @param Head 基数と整数部の終端
 * @return 小数部と指数の終端（何れも無ければ整数部の終端）
 */
inline size_t ReadNumericTail(const std::string_view Text, const NumericHead &Head) {
	// 小数部と指数の走査の準備
	size_t Pos = Head.End;
	if(Pos < Text.size() && Text[Pos] == '.') {
		++Pos;
		while(
			Pos < Text.size() && (
				(
					Head.Base == 16 ? std::isxdigit(static_cast<unsigned char>(Text[Pos])) : std::isdigit(static_cast<unsigned char>(Text[Pos]))
				) || Text[Pos] == '_' || Text[Pos] == '\''
			)
		) ++Pos;
	}
	if(Pos < Text.size() && (Head.Base == 16 ? Text[Pos] == 'p' || Text[Pos] == 'P' : Text[Pos] == 'e' || Text[Pos] == 'E')) {
		++Pos;
		if(Pos < Text.size() && (Text[Pos] == '+' || Text[Pos] == '-')) ++Pos;
		while(Pos < Text.size() && (std::isdigit(static_cast<unsigned char>(Text[Pos])) || Text[Pos] == '_' || Text[Pos] == '\'')) {
			++Pos;
		}
	}
	// 型の接尾辞を含めない数値の終端の返戻
	return Pos;
}

/**
 * 識別子構成文字の判定関数
 * O(1)
 * @param Char 判定対象の文字
 * @return 英数字又は下線なら `true`
 */
inline bool IsIdentifierChar(const unsigned char Char) {
	// 識別子を構成し得る文字かの返戻
	return std::isalnum(Char) || Char == '_';
}

/**
 * 語を構成する文字の判定関数
 * O(1)
 * @param Char 判定対象の文字
 * @return 英数字・下線・`$`・UTF-8 の多バイト文字のバイトなら `true`
 */
inline bool IsWordChar(const unsigned char Char) {
	// 隣り合うと一続きの語に為る文字かの返戻
	return IsIdentifierChar(Char) || Char == '$' || Char > 0X7F;
}

inline constexpr std::string_view NestingPairChars = "()[]{}<>"; // ネストを数える対の区切の字（開きと其の閉じを順に並べる）

/**
 * 閉括弧文字の判定関数
 * O(1)
 * @param Char 判定対象の文字
 * @return 閉括弧文字 (`)`, `]`, `}`) なら `true`
 */
inline bool IsCloseBracketChar(const unsigned char Char) {
	// 閉括弧の判定の返戻
	return Char == ')' || Char == ']' || Char == '}';
}

/**
 * 開括弧文字の判定関数
 * O(1)
 * @param Char 判定対象の文字
 * @return 開括弧文字 (`(`, `[`, `{`) なら `true`
 */
inline bool IsOpenBracketChar(const unsigned char Char) {
	// 開括弧の判定の返戻
	return Char == '(' || Char == '[' || Char == '{';
}

/**
 * 丸括弧で囲んだテキストかの判定関数
 * O(1)
 * @param Text テキスト
 * @return `(` で始まり `)` で終わる２字以上のテキストなら `true`
 */
inline bool IsParenthesized(const std::string_view Text) {
	// 丸括弧の対で囲んだかの返戻
	return Text.size() > 1 && Text.front() == '(' && Text.back() == ')';
}

/**
 * 並びの区切文字の判定関数
 * O(1)
 * @param Char 判定対象の文字
 * @return カンマ又はセミコロンなら `true`
 */
inline bool IsListSeparatorChar(const unsigned char Char) {
	// 並びの区切の判定の返戻
	return Char == ',' || Char == ';';
}

/**
 * 括弧の対の字の取得関数
 * O(1)
 * @param Char 開き又は閉じの括弧
 * @return 対の字（括弧でなければ零文字）
 */
inline unsigned char MatchingBracketChar(const unsigned char Char) {
	// 対に為る括弧の選択
	switch(Char) {
	case '(':
		return ')';
	case ')':
		return '(';
	case '[':
		return ']';
	case ']':
		return '[';
	case '{':
		return '}';
	case '}':
		return '{';
	default:
		return '\0';
	}
}

/**
 * 演算子を成す記号の判定関数（記号同士が接すると１トークンへ繋がり，別の演算子に読まれる）
 * O(1)
 * @param Char 文字
 * @return 演算子を成す記号なら `true`
 */
inline bool IsOperatorChar(const unsigned char Char) {
	// 演算子を成す記号かの返戻
	return std::string_view("!%&*+-/:<=>?^|~").find(Char) != std::string_view::npos;
}

/**
 * ASCII 小文字化関数（大小文字を問わない照合の共通前処理，其の場変換）
 * テキスト長 L に対し O(L)
 * @param Text 変換対象の文字列
 */
inline void ToLowerAscii(std::string &Text) {
	// ASCII の大文字だけを変換し，其の他のバイトは保持
	for(char &Char : Text) if(Char >= 'A' && Char <= 'Z') Char += 'a' - 'A';
	// 終了
	return;
}
