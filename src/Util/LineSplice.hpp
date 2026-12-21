#pragma once

#include <algorithm>
#include <cstddef>
#include <span>
#include <string_view>

/**
 * 位置の行継続の記法の後の改行の位置の取得関数（整形仕様 5.2）
 * 対象のバージョン・処理系で読みが分かれる物（２字以上の継続記法（三連字））は其の旨を返す
 * 水平空白を挟む形は，其れを行継続と読む文法 (`CanSpliceAfterSpaces`) でだけ行継続とする（翻訳段階１・２）
 * 継続記法の総長 P と飛ばす水平空白の長さ H に対し O(P + H)
 * @param Text 対象のテキスト
 * @param At 継続記法の候補の位置
 * @param Splices 文法の継続記法
 * @param CanSpliceAfterSpaces 継続記法と改行の間に水平空白を挟む形を行継続と読むか
 * @param IsSplit 読みが分かれる継続記法か（行継続の時だけ書く）
 * @return 何れかの読みが繋ぐ改行の位置（行継続でなければ `npos`）
 */
inline size_t FindLineSpliceBreak(
	const std::string_view Text,
	const size_t At,
	const std::span<const std::string_view> Splices,
	const bool CanSpliceAfterSpaces,
	bool &IsSplit
) {
	for(const std::string_view Splice : Splices) {
		if(Text.compare(At, Splice.size(), Splice)) continue;
		size_t End = At + Splice.size();
		while(
			CanSpliceAfterSpaces && End < Text.size() && (Text[End] == ' ' || Text[End] == '\t' || Text[End] == '\f' || Text[End] == '\v')
		) ++End;
		if(End < Text.size() && (Text[End] == '\n' || Text[End] == '\r')) {
			IsSplit = Splice.size() > 1;
			// 何れかの読みが繋ぐ改行の位置の返戻
			return End;
		}
	}
	// 行継続でない事の返戻
	return std::string_view::npos;
}

/**
 * テキストの末尾の継続記法の長さの取得関数（整形仕様 5.2）
 * 継続記法の数 S・総長 P に対し O(S + P)
 * @param Text 改行の前で終わるテキスト
 * @param Splices 文法の継続記法
 * @return 末尾の継続記法の長さ（無ければ 0）
 */
inline size_t GetEndingSpliceWidth(const std::string_view Text, const std::span<const std::string_view> Splices) {
	// 末尾の継続記法の長さの返戻
	for(const std::string_view Splice : Splices) if(Text.ends_with(Splice)) return Splice.size();
	// 継続記法で終わらない事の返戻
	return 0;
}

/**
 * 行（改行を除く）の末尾の継続記法が何れかの読みで次の行を繋ぐかの判定関数（整形仕様 5.2）
 * 行の長さ L と継続記法の数 S・総長 P に対し O(L + S P)
 * @param Text 行と其の後の改行を含むテキスト
 * @param LineStart 行の始まり
 * @param LineEnd 行の終わり（改行の位置）
 * @param Splices 文法の継続記法
 * @param CanSpliceAfterSpaces 継続記法と改行の間に水平空白を挟む形を行継続と読むか
 * @param IsSplitOnly 読みが分かれる継続記法だけを対象にするか
 * @return 行末の継続記法が次の行を繋げば `true`
 */
inline bool EndsWithLineSplice(
	const std::string_view Text,
	const size_t LineStart,
	const size_t LineEnd,
	const std::span<const std::string_view> Splices,
	const bool CanSpliceAfterSpaces,
	const bool IsSplitOnly
) {
	const size_t Last = Text.substr(LineStart, LineEnd - LineStart).find_last_not_of(" \t\f\v\r");
	// 空白だけの行の返戻
	if(Last == std::string_view::npos) return false;
	const size_t TailEnd = LineStart + Last + 1;
	// 行末に何れかの読みが繋ぐ継続記法が在るかの返戻
	return std::ranges::any_of(
		Splices,
		[Text, TailEnd, Splices, CanSpliceAfterSpaces, IsSplitOnly](const std::string_view Splice) -> bool {
			bool IsSplit = false;
			// 対象の継続記法で終わり，其の後の改行を繋ぐかの返戻（位置から始まる別の継続記法は前の行の物で，此の行の末尾でない）
			return TailEnd >= Splice.size() && !Text.compare(TailEnd - Splice.size(), Splice.size(), Splice) &&
			FindLineSpliceBreak(Text, TailEnd - Splice.size(), Splices, CanSpliceAfterSpaces, IsSplit) != std::string_view::npos &&
			(!IsSplitOnly || IsSplit);
		}
	);
}

/**
 * テキストが論理行を終える改行で終わるかの判定関数（整形仕様 5.2）
 * 行継続の記法（水平空白を挟む形は，其れを行継続と読む文法でだけ）の後の改行は次の物理行を同じ論理行へ繋ぎ，論理行を終えない
 * 最後の行の長さ L と継続記法の数 S・総長 P に対し O(L + S P)
 * @param Text 判定するテキスト
 * @param Splices 文法の継続記法
 * @param CanSpliceAfterSpaces 継続記法と改行の間に水平空白を挟む形を行継続と読むか
 * @return 改行で終わり，其の改行が行継続でなければ `true`
 */
inline bool EndsLogicalLine(
	const std::string_view Text,
	const std::span<const std::string_view> Splices,
	const bool CanSpliceAfterSpaces
) {
	// 改行 (LF, CRLF) で終わらない事の返戻（正規化した入力に残る単独の CR は，其の言語が行境界と読まない内容，整形仕様 5.1）
	if(!Text.ends_with('\n')) return false;
	// 最後の行の終わりと其の前の改行
	const size_t LineEnd = Text.size() - (Text.ends_with("\r\n") ? 2 : 1);
	const size_t Before = LineEnd ? Text.rfind('\n', LineEnd - 1) : std::string_view::npos;
	// 行末の行継続が無い事の返戻
	return !EndsWithLineSplice(
		Text,
		Before == std::string_view::npos ? 0 : Before + 1,
		LineEnd,
		Splices,
		CanSpliceAfterSpaces,
		false
	);
}
