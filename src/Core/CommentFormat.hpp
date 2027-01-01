#pragma once

#include "SyntaxRole.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace Core {
	using CommentGroupId = uint32_t; // 本文構造を纏めて判定するコメントのグループの識別子（整形仕様 4.3）

	inline constexpr CommentGroupId NoCommentGroup = std::numeric_limits<CommentGroupId>::max(); // グループを持たない単独の記録のマーカー

	// 投影時に定める記法の構造（本文の正規化と出力の記法の選択が読み，グループはドキュメントの位置が確定した後に分け直す）
	struct CommentFormat {
		const NotationRules *Rules = nullptr; // 共有する言語の記法の定義
		std::optional<DocumentFormId> InputDocument{}; // 入力の記法をドキュメントと読む時のドキュメント形式（ドキュメントに使わない記法は無，通常コメントと記号を兼ねる記法のドキュメントかはアンカーと所属で決める）
		bool HasEncodingDecl = false; // 処理系が原文のエンコーディングの宣言として読む綴りを本文に持つか（整形仕様 5.1.2）
		bool HasFixedEncodingLine = false; // 其の宣言の行を後の行へ移すと，処理系が宣言を読まないか（整形仕様 5.1.2）
		uint32_t EncodingRowMargin = std::numeric_limits<uint32_t>::max(); // 其の宣言の行を後へ移しても，処理系が宣言を読む行の数（宣言を読まないと本文の読みが変わる物は，移す数に依らず宣言を保つ為の上限）
		CommentGroupId Group = NoCommentGroup; // 本文構造を共有するグループ（投影が続く独立コメントを記録，位置確定後に記法の続き毎に分割，同期後の行形式のドキュメントは１グループ）
		CommentGroupId InputGroup = NoCommentGroup; // 原文のドキュメントの境界（本文正規化のグループとは独立し，同期時だけ読む）
		CommentGroupId PairingGroup = NoCommentGroup; // 括弧・クォートの対応の単位（投影が同じアンカーの同じ側にコードを挟まずに続くコメントを記法に依らず記録，整形仕様 8.3）
		bool HasSummaryPlaceholder = false; // 概要を記述する為に空の論理行を補ったか
		bool CanBeEncodingHeader = false; // 処理系がエンコーディング宣言を読む頭部に出力で置かれ得るか（宣言を読む文法の原文で全てのコードより前の独立コメント，整形仕様 5.1）
		bool ShouldAttachFirstLine = false; // 最初の論理行が区切空白を挟まず記号へ密着するか（前のメンバーのドキュメントの記号の一部）
		bool ShouldSeparateLogicalLines = false; // 囲みの論理行を改行で分けるか（偽は文毎に分けた閉じた囲みの並びで，文中の囲みの改行は自動セミコロン挿入等の読みに関わる）
		bool ShouldShareEnclosure = false; // 文中の囲みを，文毎に分けた閉じた囲みの並びにせず１つの囲みで置くか（並びにすると出力本文の変わるコメントタグ，整形仕様 3.1，8.5.2）
		bool CanAddLineBreaks = false; // 改行を加えても前後のコードの読みが変わらない境界の文中の物か（整形仕様 8.5.2 の意味上の改行条件）
		bool ShouldSeparateOpener = false; // 囲みの開始記号を本文の前の独立行へ置くか（本文の空の論理行とは区別する）
		bool ShouldSeparateCloser = false; // 囲みの終端記号を本文の後の独立行へ置くか（本文の空の論理行とは区別する）
		bool IsTokenJoint = false; // 其の境界へ空白を挟まずに置く文中の物か（除くと前後のトークンが融合し，又は演算子の読みが変わる物と，出力で前の密着を保つ演算子の直前に密着した物，整形仕様 5.3.3，8.5.3）
		bool DoesJointFuse = false; // 除くと前後のトークンが融合し，又は演算子の読みが変わる境界の物か（脱落させない，整形仕様 5.3.3）
		size_t LeadingTabCount = 0; // 行末の物の同じ行の先行コード又はコメントとの区切空白の水平タブの数（其れ以外は０，整形仕様 8.1，8.5）
		std::vector<uint32_t> LineIndents{}; // 見出行を読む形式のドキュメントの原文の論理行毎のインデントの桁数（其の他の記録は空，統合・纏めの前の見出行の判定が読む，整形仕様 8.4.4，8.4.6）
		std::vector<uint32_t> UnseparatedLines{}; // 行記法の原文で記号と本文の間に区切空白の無い論理行の番号（昇順，説明へ統合する時に原文の字の儘記号を付ける，整形仕様 8.4.4）
	};

	inline constexpr DocVocabularyEntry EmptyVocabulary{DocDescription::Other, DocItemForm::Prose, "", "", "", {}}; // 項目の定義が無い時の空の語彙

	/**
	 * ドキュメント形式と共通項目に対応する語彙の取得関数
	 * @param Vocabulary `Profile` が登録した変更不能な語彙
	 * @param Item 共通項目
	 * @return 対応する語彙（定義が無ければ空の語彙）
	 */
	constexpr const DocVocabularyEntry &VocabularyOf(
		const std::span<const DocVocabularyEntry> Vocabulary,
		const DocDescription Item
	) {
		// ドキュメント形式と説明項目に一致する語彙の探索
		const std::span<const DocVocabularyEntry>::iterator Found = std::ranges::find_if(
			Vocabulary,
			[Item](const DocVocabularyEntry &Entry) -> bool {
				// 形式と項目の一致の返戻
				return Entry.Item == Item;
			}
		);
		// 対応する語彙か，定義の無い組合せの空の語彙の返戻
		return Found == Vocabulary.end() ? EmptyVocabulary : *Found;
	}

	/**
	 * 登録済のドキュメント形式の判定関数
	 * 登録する記法数 F に対し O(F)
	 * @param Rules 投影済の記法
	 * @param Form ドキュメント形式
	 * @return 其の形式を登録する記法が在れば `true`
	 */
	inline bool HasDocumentForm(const NotationRules &Rules, const DocumentFormId Form) {
		// 投影済の形式との一致の返戻
		return std::ranges::any_of(
			Rules.DocumentForms,
			[Form](const DocumentNotation &Entry) -> bool {
				// 登録形式との一致の返戻
				return Entry.Form == Form;
			}
		);
	}

	/**
	 * ドキュメントの項目の記法の語の一致判定関数（整形仕様 8.4）
	 * 大文字・小文字を区別しないドキュメント形式では ASCII の大小を同じ字として照合する
	 * 語の長さ L に対し O(L)
	 * @param Rules 投影済の記法
	 * @param Text 本文の語
	 * @param Word 記法の綴り
	 * @return 同じ語なら `true`
	 */
	constexpr bool IsSameDocWord(const NotationRules &Rules, const std::string_view Text, const std::string_view Word) {
		const auto Fold = [](const unsigned char Char) -> unsigned char {
			// ASCII の大文字を小文字へ揃えた字の返戻
			return Char >= 'A' && Char <= 'Z' ? Char - 'A' + 'a' : Char;
		};
		// 形式の区別に従う一致の返戻
		return Rules.AreDocTagsCaseSensitive ? Text == Word : std::ranges::equal(Text, Word, {}, Fold, Fold);
	}

	/**
	 * タグの綴りと後続の区切に依る長さの取得関数
	 * 綴りの照合は `IsSameDocWord` に従う（整形仕様 8.4，8.5）
	 * 綴りの長さ L に対し O(L)
	 * @param Rules 投影済の記法
	 * @param Text タグから始まる本文
	 * @param Word タグの綴り
	 * @return 区切迄一致するタグの長さ（該当しなければ０）
	 */
	constexpr size_t DocTagWordLength(const NotationRules &Rules, const std::string_view Text, const std::string_view Word) {
		// 綴りが無いか一致しない事の返戻
		if(Word.empty() || Text.size() < Word.size() || !IsSameDocWord(Rules, Text.substr(0, Word.size()), Word)) return 0;
		const std::string_view Rest = Text.substr(Word.size());
		// タグの終端の返戻
		if(Rest.empty()) return Word.size();
		const unsigned char Char = Rest.starts_with("\u3000") ? ' ' : Rest.front();
		// 登録した区切文字との一致の返戻
		if(!Rules.DocTagTerminators.empty()) return Rules.DocTagTerminators.find(Char) == std::string_view::npos ? 0 : Word.size();
		const bool IsNameChar = Char >= 'A' && Char <= 'Z' || Char >= 'a' && Char <= 'z' || Char >= '0' && Char <= '9' || Char == '_';
		// 英数字と下線で構成するタグ名の終端の返戻
		return IsNameChar ? 0 : Word.size();
	}

	/**
	 * 正規タグと登録済の同義タグの長さの取得関数
	 * 綴りの照合は `IsSameDocWord` に従う（整形仕様 8.4，8.5）
	 * 登録数 S，候補の綴りの長さ L に対し O(S L + 1)
	 * @param Rules 投影済の記法
	 * @param Text タグから始まる本文
	 * @param Canonical 正規タグ
	 * @return 正規タグか其の同義タグの長さ（該当しなければ０）
	 */
	inline size_t DocTagLength(const NotationRules &Rules, const std::string_view Text, const std::string_view Canonical) {
		// 正規タグの長さの返戻
		if(DocTagWordLength(Rules, Text, Canonical)) return Canonical.size();
		const std::vector<DocTagSynonym>::const_iterator Found = std::ranges::find_if(
			Rules.DocTagSynonyms,
			[&Rules, Canonical, Text](const DocTagSynonym &Synonym) -> bool {
				// 正規タグと登録済の同義タグとの一致の返戻
				return Synonym.To == Canonical && DocTagWordLength(Rules, Text, Synonym.From);
			}
		);
		// 登録済の同義タグの長さ，又は登録されて居ないタグの０の返戻
		return Found == Rules.DocTagSynonyms.end() ? 0 : Found->From.size();
	}

	/**
	 * 登録済の項目タグの長さの取得関数
	 * 正規タグと投影済の同義タグだけを読み，別形式の綴りを項目へ読み替えない
	 * 登録数 S，候補の綴りの長さ L に対し O(S L + 1)
	 * @param Rules 投影済の記法
	 * @param Text タグから始まる本文
	 * @param Item 説明項目
	 * @return 登録済のタグの長さ（該当しなければ０）
	 */
	inline size_t DocItemTagLength(const NotationRules &Rules, const std::string_view Text, const DocDescription Item) {
		// タグ以外のドキュメント形式の返戻
		if(VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form != DocItemForm::Tag) return 0;
		const std::string_view Canonical = [&](const std::string_view Fallback) -> std::string_view {
			// 共通項目に対応する正規タグの返戻
			switch(Item) {
			case DocDescription::Failure:
				return Rules.FailureTag;
			case DocDescription::Summary:
				return Rules.SummaryTag;
			case DocDescription::TypeParam:
				return Rules.TypeParamTag;
			default:
				return Fallback;
			}
		}(VocabularyOf(Rules.TagVocabulary, Item).Canonical);
		// 其の形式に項目のタグが無い事の返戻
		if(Canonical.empty()) return 0;
		// JSDoc の短い概要は説明の同義語へ変換せず，別の綴りの概要として読む
		if(Item == DocDescription::Summary && !Rules.AlternateSummaryTag.empty()) {
			// 既存の短い概要のタグの長さの返戻
			if(const size_t Length = DocTagWordLength(Rules, Text, Rules.AlternateSummaryTag)) return Length;
		}
		// 正規タグ又は同義タグの長さの返戻
		return DocTagLength(Rules, Text, Canonical);
	}

	/**
	 * 登録済の項目タグの消費関数
	 * @param Rules 投影済の記法
	 * @param Item 説明項目
	 * @param View 読取位置（成功時だけタグの直後へ進める）
	 * @return 登録済のタグを消費したら `true`
	 */
	inline bool ConsumeDocItemTag(const NotationRules &Rules, const DocDescription Item, std::string_view &View) {
		// 登録済の項目タグの長さの取得
		const size_t Length = DocItemTagLength(Rules, View, Item);
		// 該当するタグが無い事の返戻
		if(!Length) return false;
		View.remove_prefix(Length);
		// 登録済のタグの消費成功の返戻
		return true;
	}

	// 一覧の語・見出の題の表の綴りへの揃え先（整形仕様 8.5 の同義の記法）
	struct DocItemWordSpelling {
		size_t Begin; // 論理行の中の項目の記法の開始位置（一覧は語，見出は `#`，整形仕様 8.4.1）
		size_t Offset; // 論理行の中の語の開始位置
		size_t Length; // 語の長さ
		std::string_view Spelling; // 揃える綴り
		DocDescription Item; // 語が表す説明項目
	};

	/**
	 * CommonMark の ATX 見出の階層の取得関数（整形仕様 8.4.4，題の無い見出を含む）
	 * 先頭の `#` の数 H に対し O(H + 1)
	 * @param Line 行頭の空白を除いた論理行
	 * @return １〜６個の `#` の直後が空白・タブ・行末の論理行なら `#` の数（其の他は０）
	 */
	inline size_t GetHeadingLevel(const std::string_view Line) {
		// 開始の記号の数の取得
		const size_t Level = std::min(Line.find_first_not_of('#'), Line.size());
		// 記号の直後の字で見出と読む行の階層の返戻
		return Level < 7 && (Level == Line.size() || Line[Level] == ' ' || Line[Level] == '\t') ? Level : 0;
	}

	/**
	 * 説明項目を始める Markdown の第１階層の見出の行かの判定関数（整形仕様 8.4.4 の ATX 見出，題の無い見出を含む）
	 * 先頭の `#` の数 H に対し O(H + 1)
	 * @param Line 行頭の空白を除いた論理行
	 * @return 第１階層の見出の論理行なら `true`
	 */
	inline bool IsHeadingLine(const std::string_view Line) {
		// 第１階層かの返戻
		return GetHeadingLevel(Line) == 1;
	}

	/**
	 * 一覧の語・見出の題の表の綴りへの揃え先の取得関数（整形仕様 8.4，8.5）
	 * Swift の一覧の語と Markdown の見出の題を，照合で同じ物と為る項目の内，採用するドキュメント形式が綴りを定める物の綴りと比べる
	 * 仮引数を見出の下の箇条で表す形式では，仮引数の見出を表が綴りを示す項目とする
	 * 項目の綴りの数 S，行の長さ L に対し O(S L)
	 * @param Rules 投影済の記法
	 * @param Line 項目の最初の論理行
	 * @return 綴りの違う語の位置と揃える綴り（一致するか該当する語が無ければ無い）
	 */
	inline std::optional<DocItemWordSpelling> FindDocItemWordSpelling(const NotationRules &Rules, const std::string_view Line) {
		const size_t Start = std::min(Line.find_first_not_of(" \t"), Line.size());
		const std::string_view View = Line.substr(Start);
		const DocItemForm Form = VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form;
		size_t Begin = 0, Offset = 0, Length = 0;
		if(
			Form == DocItemForm::List && View.size() > 1 && (View[0] == '-' || View[0] == '*' || View[0] == '+') &&
			(View[1] == ' ' || View[1] == '\t')
		) {
			Begin = Offset = std::min(View.find_first_not_of(" \t", 1), View.size());
			Length = Offset;
			while(Length < View.size() && (View[Length] >= 'A' && View[Length] <= 'Z' || View[Length] >= 'a' && View[Length] <= 'z')) {
				++Length;
			}
			Length -= Offset;
		} else if(Form == DocItemForm::Heading && IsHeadingLine(View)) {
			Offset = std::min(View.find_first_not_of(" \t", 1), View.size());
			Length = std::min(View.find_last_not_of(" \t") + 1, View.size()) - std::min(Offset, View.size());
		}
		// 語の無い行の返戻
		if(!Length) return std::nullopt;
		const std::string_view Word = View.substr(Offset, Length);
		const DocDescription ParamItem =
		VocabularyOf(Rules.Vocabulary, DocDescription::Param).Canonical.empty() ? DocDescription::ParamList : DocDescription::Param;
		for(const DocDescription Item : {ParamItem, DocDescription::Return, DocDescription::Failure}) {
			const DocVocabularyEntry &Entry = VocabularyOf(Rules.Vocabulary, Item);
			if(!Entry.Canonical.empty() && IsSameDocWord(Rules, Word, Entry.Canonical)) {
				// 正規の綴りへの揃え先の返戻（一致すれば無い）
				return Word == Entry.Canonical ?
				std::nullopt :
				std::optional(DocItemWordSpelling{Start + Begin, Start + Offset, Length, Entry.Canonical, Item});
			}
			for(const std::string_view Alias : Entry.Aliases) {
				if(Alias.empty() || !IsSameDocWord(Rules, Word, Alias)) continue;
				// 表の綴りの別名は其の綴りへ，小文字だけで登録した読取語は正規の綴りへ揃える
				const std::string_view Spelling = Alias.front() >= 'A' && Alias.front() <= 'Z' ? Alias : Entry.Canonical;
				// 揃え先の返戻（一致すれば無い）
				return Word == Spelling ?
				std::nullopt :
				std::optional(DocItemWordSpelling{Start + Begin, Start + Offset, Length, Spelling, Item});
			}
		}
		// 表が綴りを示す項目でない事の返戻
		return std::nullopt;
	}
} // namespace Core
