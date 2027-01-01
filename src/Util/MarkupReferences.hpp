#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// 親がマークアップとして読む埋込内容の文字参照の読書き（整形仕様 2.1, 5.3.2, 5.4, 5.6）
// ASCII の印字文字・タブ・改行，トークンの間の空白とコメントの中の行の区切を表す参照は其の字で読み，其の他の参照は本文に無い私用面の１文字で読んで元の綴りへ戻す
// 保護領域の本文は，全ての参照と，参照で書く字を，元の綴りの儘書く
class MarkupReferences {
private:

	// 書戻の対応
	std::vector<std::pair<char32_t, std::string>> Spellings; // 私用面の字（コードポイント順）と，其の字で書く綴り
	std::vector<std::pair<size_t, char32_t>> Originals; // 元の綴りと異なる綴りで書く字の，換えた本文での位置（原文順）と，元の綴りを書く私用面の字
	bool IsDecoded = false; // 文字参照を字へ換えた本文を持つか

public:

	// １つの文字参照
	struct Reference {
		size_t Start; // `&` の位置
		size_t End; // 参照の終わり
		std::optional<char32_t> Val; // 表す字（１つの字を表さない参照は無）
		bool IsPlain = false; // 表す字を其の儘本文へ置くか（置かない参照は私用面の字へ換える）
		size_t Pos = 0; // 換えた本文での位置（`Decode` が定める）
	};

	// 埋込内容の中の，親が字の儘読まない綴り
	struct Content {
		std::vector<Reference> References; // CDATA の区間とコメントの外の文字参照（原文順）
		bool HasTag = false; // タグ・処理命令・宣言として読まれる `<` を持つか
		bool HasSection = false; // CDATA の区間又はコメントを持つか
		bool HasPlainMark = false; // 参照を始めない `&` 又はマークアップを始めない `<`（XML では許されない）を持つか
	};

	// 文字参照の読書き
	static Content Read(const std::string_view Text, const bool IsXml); // 埋込内容の文字参照の収集関数
	static bool CanChangeQuoteReading(const std::string_view Literal); // 文字参照が文字列の引用符の読みを変えるかの判定関数
	bool IsEmpty() const; // 字へ換えた文字参照が無いかの判定関数
	std::string Encode(const std::string_view Text) const; // 出力の字の文字参照への変換関数
	std::string Restore(const std::string_view Text, const size_t Start) const; // 換えた本文の断片の，元の綴りの儘書く字への変換関数
	std::string Decode(const std::string_view Text, Content &Found); // 文字参照を字へ換えた本文の取得関数
	void Relocate(const std::span<const std::pair<uint32_t, uint32_t>> Offsets); // 控えた位置の，正規化した本文での位置への変換関数
};
