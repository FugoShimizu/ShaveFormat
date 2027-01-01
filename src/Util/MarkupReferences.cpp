#include "MarkupReferences.hpp"
#include "CommentReferences.hpp"
#include "TextEdit.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
	// セミコロンを省いて読む名前（HTML の名前付文字参照の表，文字コード順）
	constexpr std::string_view UnterminatedNames[]{
		"AElig",
		"AMP",
		"Aacute",
		"Acirc",
		"Agrave",
		"Aring",
		"Atilde",
		"Auml",
		"COPY",
		"Ccedil",
		"ETH",
		"Eacute",
		"Ecirc",
		"Egrave",
		"Euml",
		"GT",
		"Iacute",
		"Icirc",
		"Igrave",
		"Iuml",
		"LT",
		"Ntilde",
		"Oacute",
		"Ocirc",
		"Ograve",
		"Oslash",
		"Otilde",
		"Ouml",
		"QUOT",
		"REG",
		"THORN",
		"Uacute",
		"Ucirc",
		"Ugrave",
		"Uuml",
		"Yacute",
		"aacute",
		"acirc",
		"acute",
		"aelig",
		"agrave",
		"amp",
		"aring",
		"atilde",
		"auml",
		"brvbar",
		"ccedil",
		"cedil",
		"cent",
		"copy",
		"curren",
		"deg",
		"divide",
		"eacute",
		"ecirc",
		"egrave",
		"eth",
		"euml",
		"frac12",
		"frac14",
		"frac34",
		"gt",
		"iacute",
		"icirc",
		"iexcl",
		"igrave",
		"iquest",
		"iuml",
		"laquo",
		"lt",
		"macr",
		"micro",
		"middot",
		"nbsp",
		"not",
		"ntilde",
		"oacute",
		"ocirc",
		"ograve",
		"ordf",
		"ordm",
		"oslash",
		"otilde",
		"ouml",
		"para",
		"plusmn",
		"pound",
		"quot",
		"raquo",
		"reg",
		"sect",
		"shy",
		"sup1",
		"sup2",
		"sup3",
		"szlig",
		"thorn",
		"times",
		"uacute",
		"ucirc",
		"ugrave",
		"uml",
		"uuml",
		"yacute",
		"yen",
		"yuml"
	};

	constexpr char32_t PrivateUseFirst = 0XF0000; // 参照を表す字に選ぶ私用面の先頭（後に他の用途の字の無い面）
	constexpr size_t LongestUnterminatedName = 6; // セミコロンを省いて読む名前の最大の長さ

	/**
	 * ASCII の英数字かの判定関数
	 * O(1)
	 * @param Char 判定する字
	 * @return 英数字なら `true`
	 */
	bool IsAsciiAlnum(const unsigned char Char) {
		// 英字又は数字かの返戻
		return Char >= '0' && Char <= '9' || Char >= 'A' && Char <= 'Z' || Char >= 'a' && Char <= 'z';
	}

	/**
	 * ASCII の英字かの判定関数
	 * O(1)
	 * @param Char 判定する字
	 * @return 英字なら `true`
	 */
	bool IsAsciiAlpha(const unsigned char Char) {
		// 数字を除く英数字かの返戻
		return IsAsciiAlnum(Char) && Char > '9';
	}

	/**
	 * 文字参照の生成関数
	 * 改行 (LF)，タブと ASCII の印字文字だけは，本文の何処に置いても親が同じ字に読む（CR と NUL は別の字に読まれる）
	 * O(1)
	 * @param Start `&` の位置
	 * @param End 参照の終わり
	 * @param Val 表す字（１つの字を表さない参照は無）
	 * @return 文字参照
	 */
	MarkupReferences::Reference MakeReference(const size_t Start, const size_t End, const std::optional<char32_t> Val) {
		// 字の儘置けるかを添えた参照の返戻
		return {Start, End, Val, Val && (*Val == '\n' || *Val == '\t' || *Val >= ' ' && *Val <= '~')};
	}

	/**
	 * 位置から始まる文字参照の読取関数（HTML 仕様の文字参照のトークン化と，XML の参照の構文に従う）
	 * 参照の長さ L と名前数 R に対し O(L log R)
	 * @param Text 埋込内容
	 * @param Start `&` の位置
	 * @param IsXml XML の構文で読むか（終端のセミコロンを要し，表に無い名前も文書型の定義する参照とする）
	 * @return 文字参照（参照でなければ無）
	 */
	std::optional<MarkupReferences::Reference> ReadReference(const std::string_view Text, const size_t Start, const bool IsXml) {
		size_t End = Start + 1;
		if(End < Text.size() && Text[End] == '#') {
			++End;
			const bool IsHex = End < Text.size() && (Text[End] == 'x' || Text[End] == 'X');
			End += IsHex;
			const size_t Digits = End;
			const uint32_t Base = IsHex ? 16 : 10;
			uint32_t Point = 0;
			for(; End < Text.size(); ++End) {
				const unsigned char Char = Text[End];
				const uint32_t Digit = Char >= '0' && Char <= '9' ?
				Char - '0' :
				Char >= 'a' && Char <= 'f' ? Char + 10U - 'a' : Char >= 'A' && Char <= 'F' ? Char + 10U - 'A' : Base;
				if(Digit >= Base) break;
				Point = std::min(Point * Base + Digit, uint32_t{0X110000});
			}
			const bool IsTerminated = End < Text.size() && Text[End] == ';';
			// 数字の無い綴りと，XML の終端の無い綴りの返戻
			if(End == Digits || IsXml && !IsTerminated) return std::nullopt;
			// 数値の参照の返戻
			return MakeReference(Start, End + IsTerminated, Point);
		}
		// 名前の始まらない `&` の返戻
		if(End == Text.size() || !IsAsciiAlpha(Text[End])) return std::nullopt;
		while(End < Text.size() && IsAsciiAlnum(Text[End])) ++End;
		std::string_view Name = Text.substr(Start + 1, End - Start - 1);
		const auto FindVal = [](const std::string_view Name) -> const CommentReferences::Entry * {
			const CommentReferences::Entry *const Found =
			std::ranges::lower_bound(CommentReferences::Entries, Name, {}, &CommentReferences::Entry::Name);
			// 名前の行（無ければ `nullptr`）の返戻
			return Found == std::end(CommentReferences::Entries) || Found->Name != Name ? nullptr : Found;
		};
		const auto GetVal = [](const CommentReferences::Entry *const Found) -> std::optional<char32_t> {
			size_t Pos = 0;
			char32_t Point = 0;
			// 表に無い名前と，２つ以上の字を表す名前の返戻
			if(!Found || !TextEdit::IsUtf8Decoded(Found->Value, Pos, Point) || Pos < Found->Value.size()) return std::nullopt;
			// １つの字の返戻
			return Point;
		};
		if(End < Text.size() && Text[End] == ';') {
			const CommentReferences::Entry *const Found = FindVal(Name);
			// 終端の在る名前付の参照の返戻
			if(Found || IsXml) return MakeReference(Start, End + 1, GetVal(Found));
		}
		// 終端を要する XML の参照でない綴りの返戻
		if(IsXml) return std::nullopt;
		// セミコロンを省いて読む最長の名前の照合
		for(Name = Name.substr(0, LongestUnterminatedName); !Name.empty(); Name.remove_suffix(1)) {
			// 名前の後の字に依らない参照の返戻
			if(std::ranges::binary_search(UnterminatedNames, Name)) {
				return MakeReference(Start, Start + 1 + Name.size(), GetVal(FindVal(Name)));
			}
		}
		// 参照でない `&` の返戻
		return std::nullopt;
	}
} // namespace

/**
 * 埋込内容の文字参照の収集関数
 * CDATA の区間とコメントの中は参照を読まず，次の字に依りタグ・処理命令・宣言を始める `<` と，字の儘の `<` を分ける
 * 内容の長さ N と名前数 R に対し O(N log R)
 * @param Text 埋込内容
 * @param IsXml XML の構文で読むか
 * @return 文字参照と，字の儘読まれない綴りの有無
 * @throws std::bad_alloc 参照の列を確保出来ない場合
 * @throws std::length_error 参照の列の要素数上限を超える場合
 */
MarkupReferences::Content MarkupReferences::Read(const std::string_view Text, const bool IsXml) {
	Content Found;
	for(size_t Pos = Text.find_first_of("&<"); Pos != std::string_view::npos;) {
		size_t Next = Pos + 1;
		if(Text[Pos] == '&') {
			if(const std::optional<Reference> Ref = ReadReference(Text, Pos, IsXml)) {
				Found.References.push_back(*Ref);
				Next = Ref->End;
			} else Found.HasPlainMark = true;
		} else if(const std::string_view Rest = Text.substr(Pos); Rest.starts_with("<![CDATA[") || Rest.starts_with("<!--")) {
			const std::string_view Close = Rest.starts_with("<!--") ? "-->" : "]]>";
			Found.HasSection = true;
			const size_t End = Text.find(Close, Pos);
			Next = End == std::string_view::npos ? Text.size() : End + Close.size();
		} else if(Rest.size() > 1 && (IsAsciiAlpha(Rest[1]) || Rest[1] == '!' || Rest[1] == '/' || Rest[1] == '?')) Found.HasTag = true;
		else Found.HasPlainMark = true;
		Pos = Text.find_first_of("&<", Next);
	}
	// 収集した参照の返戻
	return Found;
}

/**
 * 文字参照が文字列の引用符の読みを変えるかの判定関数
 * 字の儘の読みと参照を字へ換えた読みのエスケープの状態を並べて進め，字の儘の引用符の位置で状態が異なるか，エスケープされて居ない引用符を参照が表す物を探す
 * 文字列の長さ N と名前数 R に対し O(N log R)
 * @param Literal 引用符を含む文字列の綴り（XML の構文で読む）
 * @return ２つの読みで引用符の読みが異なるなら `true`
 * @throws std::bad_alloc 参照の列を確保出来ない場合
 * @throws std::length_error 参照の列の要素数上限を超える場合
 */
bool MarkupReferences::CanChangeQuoteReading(const std::string_view Literal) {
	// 字の儘の読みと，参照を字へ換えた読みで，次の字がエスケープされるか
	bool IsEscaped = false, IsDecodedEscaped = false;
	const std::vector<Reference> References = Read(Literal, true).References;
	std::vector<Reference>::const_iterator Next = References.begin();
	for(size_t Pos = 0; Pos < Literal.size();) {
		const bool IsReference = Next != References.end() && Next->Start == Pos;
		const std::optional<char32_t> Char = IsReference ? Next->Val : std::optional<char32_t>(Literal[Pos]);
		// 引用符の読みが異なる事の返戻
		if((Char == '"' || Char == '\'') && (IsReference ? !IsDecodedEscaped : IsEscaped != IsDecodedEscaped)) return true;
		// 参照の綴りはバックスラッシュを含まず，字の儘の読みのエスケープを終える
		IsEscaped = !IsReference && Char == '\\' && !IsEscaped;
		IsDecodedEscaped = Char == '\\' && !IsDecodedEscaped;
		Pos = IsReference ? (Next++)->End : Pos + 1;
	}
	// 引用符の読みが同じ事の返戻
	return false;
}

/**
 * 文字参照を字へ換えた本文の取得関数
 * 字の儘置かない参照は，本文に無い私用面の１文字へ換えて綴りを控える
 * 書き出す時に元と異なる綴りに為る字は，位置と元の綴りも控える
 * 本文の長さ N に対し平均 O(N)
 * @param Text 埋込内容
 * @param Found 同じ内容から収集した参照（換えた本文での位置を書き込む）
 * @return 参照を換えた本文
 * @throws std::bad_alloc 本文又は綴りの表を確保出来ない場合
 * @throws std::length_error 本文又は綴りの表が長さの上限を超える場合
 */
std::string MarkupReferences::Decode(const std::string_view Text, Content &Found) {
	// 本文が既に持つ字
	std::unordered_set<char32_t> Used;
	for(size_t Pos = 0; Pos < Text.size();) {
		char32_t Point = 0;
		if(TextEdit::IsUtf8Decoded(Text, Pos, Point)) {
			if(Point >= PrivateUseFirst) Used.insert(Point);
		} else ++Pos;
	}
	std::string Decoded;
	size_t Copied = 0;
	char32_t Point = PrivateUseFirst;
	// 綴り毎の私用面の字
	std::unordered_map<std::string, char32_t> Chars;
	// 綴りを書く私用面の字の取得（初めての綴りへは，本文に無い次の字を割り当てる）
	const auto GetChar = [this, &Used, &Point, &Chars](std::string Spelling) -> char32_t {
		const std::pair<std::unordered_map<std::string, char32_t>::iterator, bool> Known = Chars.try_emplace(Spelling);
		if(Known.second) {
			while(Used.contains(Point)) ++Point;
			Known.first->second = Point;
			Spellings.emplace_back(Point++, std::move(Spelling));
		}
		// 綴りの字の返戻
		return Known.first->second;
	};
	// 参照の間の字のコピー（`Encode` が参照で書く字は，字の儘の綴りを控える）
	const auto CopyPlain = [this, Text, &Decoded, &Copied, &GetChar](const size_t End) -> void {
		for(; Copied < End; ++Copied) {
			const char Char = Text[Copied];
			if(Char == '&' || Char == '<' || Char == '>' && Text.substr(0, Copied).ends_with("]]")) {
				Originals.emplace_back(Decoded.size(), GetChar(std::string(1, Char)));
			}
			Decoded.push_back(Char);
		}
		// 終了
		return;
	};
	for(Reference &Ref : Found.References) {
		CopyPlain(Ref.Start);
		Copied = Ref.End;
		Ref.Pos = Decoded.size();
		std::string Spelling(Text.substr(Ref.Start, Ref.End - Ref.Start));
		const bool IsTerminated = Spelling.ends_with(';');
		if(Ref.IsPlain || !IsTerminated) Originals.emplace_back(Decoded.size(), GetChar(Spelling));
		if(Ref.IsPlain) {
			// 親は参照を読む前に改行を揃える為，字の儘の CR の並びを，後に続く参照の LF と繋がらない様に LF で書く
			for(size_t Pos = Decoded.size(); Ref.Val == '\n' && Pos && Decoded[Pos - 1] == '\r'; --Pos) Decoded[Pos - 1] = '\n';
			TextEdit::EncodeUtf8(*Ref.Val, Decoded);
			continue;
		}
		// 後の字に依らず同じ参照と読まれる様に，終端を補った綴り
		if(!IsTerminated) Spelling.push_back(';');
		TextEdit::EncodeUtf8(GetChar(std::move(Spelling)), Decoded);
	}
	CopyPlain(Text.size());
	IsDecoded = true;
	// 換えた本文の返戻
	return Decoded;
}

/**
 * 控えた位置の，正規化した本文での位置への変換関数
 * 控えた位置の数 K と境界の数 B に対し O(K + B)
 * @param Offsets 正規化した本文の位置と，換えた本文の位置の対応が変わる境界（本文の始まりを含む原文順）
 */
void MarkupReferences::Relocate(const std::span<const std::pair<uint32_t, uint32_t>> Offsets) {
	size_t Idx = 0;
	for(std::pair<size_t, char32_t> &Original : Originals) {
		while(Idx + 1 < Offsets.size() && Offsets[Idx + 1].second <= Original.first) ++Idx;
		Original.first = Original.first - Offsets[Idx].second + Offsets[Idx].first;
	}
	// 終了
	return;
}

/**
 * 換えた本文の断片の，元の綴りの儘書く字への変換関数（整形仕様 5.4）
 * 断片の長さ N，控えた位置の数 K に対し O(N + log(K + 1))
 * @param Text 換えた本文の断片
 * @param Start 断片の始まりの，換えた本文での位置
 * @return `Encode` が元の綴りの儘書く断片
 * @throws std::bad_alloc 変換した断片を確保出来ない場合
 * @throws std::length_error 断片が長さの上限を超える場合
 */
std::string MarkupReferences::Restore(const std::string_view Text, const size_t Start) const {
	std::string Restored;
	size_t Copied = 0;
	for(
		std::vector<std::pair<size_t, char32_t>>::const_iterator Original =
		std::ranges::lower_bound(Originals, Start, {}, &std::pair<size_t, char32_t>::first);
		Original != Originals.end() && Original->first - Start < Text.size();
		++Original
	) {
		size_t Pos = Original->first - Start;
		Restored.append(Text, Copied, Pos - Copied);
		TextEdit::EncodeUtf8(Original->second, Restored);
		// 換えた字の読飛し
		char32_t Point = 0;
		if(!TextEdit::IsUtf8Decoded(Text, Pos, Point)) ++Pos;
		Copied = Pos;
	}
	Restored.append(Text.substr(Copied));
	// 元の綴りの儘書く断片の返戻
	return Restored;
}

/**
 * 字へ換えた文字参照が無いかの判定関数
 * O(1)
 * @return 本文を字の儘置くなら `true`
 */
bool MarkupReferences::IsEmpty() const {
	// 参照を換えて居ない事の返戻
	return !IsDecoded;
}

/**
 * 出力の字の文字参照への変換関数
 * `&` と `<` を参照で書き，私用面の字を元の綴りへ戻す（`>` は `]]>` を作る位置の物だけを参照で書く）
 * 本文の長さ N，控えた綴りの数 S に対し O(N log(S + 1))
 * @param Text 出力の断片
 * @return 親が元の字に読む綴り
 * @throws std::bad_alloc 変換した断片を確保出来ない場合
 * @throws std::length_error 断片が長さの上限を超える場合
 */
std::string MarkupReferences::Encode(const std::string_view Text) const {
	std::string Encoded;
	Encoded.reserve(Text.size());
	for(size_t Pos = 0; Pos < Text.size();) {
		if(Text[Pos] == '&') Encoded += "&amp;";
		else if(Text[Pos] == '<') Encoded += "&lt;";
		else if(Text[Pos] == '>' && Text.substr(0, Pos).ends_with("]]")) Encoded += "&gt;";
		else {
			size_t End = Pos;
			char32_t Point = 0;
			// 私用面より前の字は綴りを引かずにコピーする
			if(TextEdit::IsUtf8Decoded(Text, End, Point) && Point >= PrivateUseFirst) {
				const std::vector<std::pair<char32_t, std::string>>::const_iterator Found =
				std::ranges::lower_bound(Spellings, Point, {}, &std::pair<char32_t, std::string>::first);
				if(Found != Spellings.end() && Found->first == Point) {
					Encoded += Found->second;
					Pos = End;
					continue;
				}
			}
			Encoded.push_back(Text[Pos]);
		}
		++Pos;
	}
	// 変換した断片の返戻
	return Encoded;
}
