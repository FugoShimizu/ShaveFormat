#include "DocCommentReader.hpp"
#include "BodyStructure.hpp"
#include "CommentFormat.hpp"
#include "CommentRepository.hpp"
#include "SignatureExtractor.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include "../Util/CharClass.hpp"
#include "../Util/CommentNormalizer.hpp"
#include "../Util/TextEdit.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Core {
	/**
	 * 説明項目を始めるタグの名前の取得関数（整形仕様 8.4.4，8.4.6）
	 * 名前の長さ L，登録名の数 N，対のコマンドの名前の総長 M に対し O(L log(N + 2) + M)
	 * @param Rules 投影済の記法
	 * @param Line 行頭の空白を除いた本文
	 * @return タグの名前（項目を始めない時は空）
	 */
	std::string_view DocCommentReader::GetItemTagName(const NotationRules &Rules, const std::string_view Line) {
		// タグの記号と英字で始まらない行の返戻
		if(
			Line.size() < 2 || Rules.CodeExamples.TagMarks.find(Line.front()) == std::string_view::npos ||
			!std::isalpha(static_cast<unsigned char>(Line[1]))
		) return {};
		const std::string_view TagName = Line.substr(1, Line.find_first_not_of(TagNameChars, 1) - 1);
		// インラインのコマンドと未登録のコマンドの返戻
		if(
			std::ranges::binary_search(Rules.DocInlineTagNames, TagName) ||
			!Rules.DocCommandNames.empty() && !std::ranges::binary_search(Rules.DocCommandNames, TagName)
		) return {};
		// 対のコマンドの開始・終了の名前の英数字の部分（`f$` 等は `f`）が行頭の名前と一致するかの述語
		const auto IsPairedName = [&TagName](const std::string_view Name) -> bool {
			// 名前の英数字の部分の一致の返戻
			return Name.substr(0, Name.find_first_not_of(TagNameChars)) == TagName;
		};
		// 段落を分けない対のコマンドの照合
		for(const PairedCommand &Command : Rules.CodeExamples.PairedCommands) {
			// 項目を始めない名前の返戻
			if(IsPairedName(Command.Open) || IsPairedName(Command.Close)) return {};
		}
		// 項目を始める名前の返戻
		return TagName;
	}

	/**
	 * タグの語の消費関数（`View` を語の直後へ進める）
	 * 候補語の長さの和 L に対し O(L)
	 * @param Rules 投影済の記法
	 * @param Words 認めるタグの語（同義の語を含む）
	 * @param View 走査対象の `string_view`（破壊的に先頭を進める）
	 * @return 登録した語境界でタグを消費したら `true`（別のタグ `@paramXxx` 等は `View` 不変で `false`）
	 */
	bool DocCommentReader::HasConsumedTagWord(
		const NotationRules &Rules,
		const std::span<const std::string_view> Words,
		std::string_view &View
	) {
		// 候補語と本文の先頭語の照合
		for(const std::string_view Word : Words) {
			const size_t Length = DocTagWordLength(Rules, View, Word);
			if(!Length) continue;
			View.remove_prefix(Length);
			// 消費成功の返戻
			return true;
		}
		// タグでない事の返戻
		return false;
	}

	/**
	 * `View` の先頭の区切空白の破壊的削除関数
	 * 取り除く先頭空白の長さ L に対し O(L)
	 * @param View 走査対象の `string_view`（破壊的に先頭を進める）
	 */
	void DocCommentReader::SkipSpace(std::string_view &View) {
		// `View` からの先頭除去
		View = CommentRepository::TrimLeadingSeparator(View);
		// 終了
		return;
	}

	/**
	 * ネスト・引用・エスケープを含む括弧範囲の破壊的削除関数
	 * 読み飛ばす括弧範囲のバイト数 N に対し O(N + 1)，追加メモリー O(1)
	 * @param Open 開括弧文字
	 * @param Close 閉括弧文字
	 * @param View 走査対象（対応する閉じの直後へ進め，閉じが無ければ全範囲を消費する）
	 */
	void DocCommentReader::SkipBracketed(const unsigned char Open, const unsigned char Close, std::string_view &View) {
		// 対象括弧が無い場合の終了
		if(View.empty() || View.front() != Open) return;
		size_t Depth = 1, Pos = 1;
		unsigned char Quote = 0;
		bool IsEscaped = false;
		for(; Pos < View.size() && Depth; ++Pos) {
			const unsigned char Char = View[Pos];
			if(IsEscaped) IsEscaped = false;
			else if(Char == '\\') IsEscaped = true;
			else if(Quote) {
				if(Char == Quote) Quote = 0;
			} else if(Char == '"' || Char == '\'' || Char == '`') Quote = Char;
			else if(Char == Open) ++Depth;
			else if(Char == Close) --Depth;
		}
		View.remove_prefix(Pos);
		// 終了
		return;
	}

	/**
	 * `View` 先頭非空白トークン（最初の空白／タブ又は終端迄）長の取得関数
	 * 先頭の語の長さ L に対し O(L)
	 * @param View 走査対象の `string_view`
	 * @return 先頭トークンの長さ
	 */
	size_t DocCommentReader::TokenLen(const std::string_view View) {
		// 空白・タブの手前迄の先頭トークンの終わり
		size_t End = 0;
		while(End < View.size() && View[End] != ' ' && View[End] != '\t') ++End;
		// トークン長の返戻
		return End;
	}

	/**
	 * 仮引数のタグの見出と Doxygen `[in]`／YARD `[型]`／JSDoc `{型}` の消費関数（`View` を引数名先頭へ進める）
	 * 見出の長さ L，候補語と修飾子の長さの和 W，括弧の読飛しの総費用 Q に対し O(L W + Q)
	 * @param Rules 投影済の記法
	 * @param View 走査対象の論理行（行頭に空白を持たず，破壊的に先頭を進める）
	 * @return 消費成功なら `true`，仮引数のタグでないか別タグなら `false`
	 * @throws std::bad_alloc 入出力指定の作業文字列のメモリーを確保出来ない場合
	 * @throws std::length_error 入出力指定の作業文字列の長さが上限を超える場合
	 */
	bool DocCommentReader::HasConsumedParamHeader(const NotationRules &Rules, std::string_view &View) {
		// 仮引数のタグ（Doxygen の `\param`，JSDoc の `@arg` を含む）でなければ消費失敗の返戻
		if(!ConsumeDocItemTag(Rules, DocDescription::Param, View)) return false;
		// Doxygen の入出力指定 (`[in]` / `[out]` / `[in,out]`) の消費
		SkipSpace(View);
		if(
			const size_t Close = View.starts_with('[') ? View.find(']') : std::string_view::npos;
			HasDocumentForm(Rules, DocumentFormId::Doxygen) && Close != std::string_view::npos
		) {
			std::string Direction;
			for(const unsigned char Char : View.substr(1, Close - 1)) if(Char != ' ' && Char != '\t') {
				Direction += static_cast<char>(std::tolower(Char));
			}
			if(
				const std::array<std::string_view, 5> &Qualifiers = VocabularyOf(Rules.TagVocabulary, DocDescription::Param).Qualifiers;
				std::find(Qualifiers.begin(), Qualifiers.end(), std::string_view(Direction)) != Qualifiers.end()
			) {
				View.remove_prefix(Close + 1);
				SkipSpace(View);
			}
		}
		// YARD の型の消費（其の他の言語の `[` は JSDoc の省略可能な仮引数名）
		if(Rules.HasBracketedDocType) {
			SkipBracketed('[', ']', View);
			SkipSpace(View);
		}
		// JSDoc の型の消費
		if(HasDocumentForm(Rules, DocumentFormId::JSDoc)) SkipBracketed('{', '}', View);
		SkipSpace(View);
		// 仮引数名のマーカーか可変長・参照渡のマーカーで始まるか
		// 裸の型を前置するドキュメントだけ型を仮引数名のマーカー迄読み飛ばし，他言語の説明内の同じ字は保持
		if(
			// 仮引数名のマーカーを判定するラムダ
			const auto HasParamPrefix = [&Rules](const std::string_view Text) -> bool {
				// 仮引数名を始めるマーカーで始まるかの返戻
				return !Rules.DocParamSigil.empty() && Text.starts_with(Rules.DocParamSigil) || std::ranges::any_of(
					Rules.DocParamMarks,
					[&Text](const std::string_view Mark) -> bool {
						// マーカーで始まるかの返戻
						return Text.starts_with(Mark);
					}
				);
			}; Rules.HasBareDocType && !View.empty() && !HasParamPrefix(View)
		) {
			// 型名走査ビューの準備
			std::string_view Scan = View;
			// 閉じない括弧の後は空白だけで分ける
			bool IsClosed = true;
			// 引数名迄の型の読飛し
			do {
				if(IsClosed) IsClosed = HasSkippedArgument(Rules, false, Scan);
				else Scan.remove_prefix(TokenLen(Scan));
				Scan = CommentRepository::TrimLeadingSeparator(Scan);
			} while(!Scan.empty() && !HasParamPrefix(Scan));
			if(!Scan.empty()) View = Scan;
		}
		// 仮引数のタグと名前の前の区切の消費成功の返戻
		return true;
	}

	/**
	 * ドキュメントの区切又はバッククォートの引用に従う先頭の名前の取得関数
	 * 調べる先頭部分の長さ L に対し O(L)
	 * @param View 走査対象
	 * @param Consumed 先頭空白と引用の閉じを含む消費範囲の格納先（不要なら `nullptr`）
	 * @param Terminators 引用しない名前を終える字
	 * @return Unicode の名前又は引用の内側（閉じの無い引用は空）
	 */
	std::string_view DocCommentReader::GetLeadingName(
		std::string_view View,
		size_t *const Consumed,
		const std::string_view Terminators
	) {
		// 先頭の名前と消費範囲の抽出
		const size_t Size = View.size();
		SkipSpace(View);
		size_t Begin = 0, End = 0;
		if(View.starts_with('`')) {
			const size_t Close = View.find('`', 1);
			if(Consumed) *Consumed = Size + (Close == std::string_view::npos ? View.size() : Close + 1) - View.size();
			// 閉じの無い引用は名前を持たない事の返戻
			if(Close == std::string_view::npos) return {};
			Begin = 1;
			End = Close;
		} else {
			// 名前の文字種でなく，名前を終える字で範囲を確定
			End = std::min(View.find_first_of(Terminators), View.size());
			// 空白で終わる名前は，全角スペースでも終える（整形仕様 8.3.2）
			if(Terminators.find(' ') != std::string_view::npos) End = std::min(View.substr(0, End).find("　"), End);
			if(Consumed) *Consumed = Size + End - View.size();
			// 空白で終わらない名前の，終える字の前の空白の除去
			while(End && (View[End - 1] == ' ' || View[End - 1] == '\t')) --End;
		}
		// 引用を除いた名前の範囲の返戻
		return View.substr(Begin, End - Begin);
	}

	/**
	 * ドキュメント形式の規則に従う仮引数名の取得関数（整形仕様 8.4.6）
	 * 既存の項目の読取と新しい項目の生成で共有する
	 * 調べる先頭部分の長さ L に対し O(L)
	 * @param Rules 投影済の記法
	 * @param View 走査対象
	 * @param Consumed 先頭空白と引用の閉じを含む消費範囲の格納先（不要なら `nullptr`）
	 * @return 仮引数名（形式の名前で始まらなければ空）
	 */
	std::string_view DocCommentReader::GetParamName(
		const NotationRules &Rules,
		const std::string_view View,
		size_t *const Consumed
	) {
		// KDoc の引用しない名前は識別子であり，数字で始まる語は名前でない
		const size_t Head = std::min(View.find_first_not_of(" \t"), View.size());
		if(HasDocumentForm(Rules, DocumentFormId::KDoc) && Head < View.size() && std::isdigit(static_cast<unsigned char>(View[Head]))) {
			if(Consumed) *Consumed = Head;
			// 名前で始まらない事の返戻
			return {};
		}
		// Doxygen のカンマで続く対象名の範囲（整形仕様 8.4.6，8.4.7）
		size_t End = 0;
		std::string_view Name = GetLeadingName(View, &End, Rules.DocParamNameTerminators);
		if(HasDocumentForm(Rules, DocumentFormId::Doxygen) && !View.substr(Head).starts_with('`')) while(Name.ends_with(',')) {
			size_t Length = 0;
			const std::string_view Next = GetLeadingName(View.substr(End), &Length, Rules.DocParamNameTerminators);
			if(Next.empty()) break;
			End += Length;
			Name = View.substr(Head, End - Head);
		}
		if(Consumed) *Consumed = End;
		// 仮引数名の返戻
		return Name;
	}

	/**
	 * Swift の説明項目のラベルの取得関数
	 * 説明項目の先頭部分の長さ L に対し O(L)
	 * @param Line 論理行
	 * @param Rest 語の後の残りの格納先
	 * @param Terminators 引用しない語を終える字
	 * @return 行頭の箇条のマーカー (`-` / `*` / `+`) に続く語（箇条でなければ空）
	 */
	std::string_view DocCommentReader::Callout(
		const std::string_view Line,
		std::string_view &Rest,
		const std::string_view Terminators
	) {
		// 箇条でない行の返戻
		if(Line.size() < 2 || Line[0] != '-' && Line[0] != '*' && Line[0] != '+' || Line[1] != ' ' && Line[1] != '\t') return {};
		std::string_view View = Line.substr(2);
		SkipSpace(View);
		size_t Consumed = 0;
		const std::string_view Name = GetLeadingName(View, &Consumed, Terminators);
		Rest = View.substr(Consumed);
		// 箇条の語の返戻
		return Name;
	}

	/**
	 * ドキュメント形式の語彙の項目の語かの判定関数
	 * 項目の同義の綴りの長さの和 L に対し O(L)
	 * @param Rules 投影済の記法
	 * @param Word 照合する語
	 * @param Item 照合する説明項目
	 * @return 項目の同義の綴りの何れかと一致すれば `true`
	 */
	bool DocCommentReader::IsItemWord(const NotationRules &Rules, const std::string_view Word, const DocDescription Item) {
		// 項目の同義の綴りの何れかとの一致の返戻
		return std::ranges::any_of(
			VocabularyOf(Rules.Vocabulary, Item).Aliases,
			[&Rules, Word](const std::string_view Alias) -> bool {
				// 綴りとの一致の返戻
				return !Alias.empty() && IsSameDocWord(Rules, Word, Alias);
			}
		);
	}

	/**
	 * 説明項目の要素名・ラベルかの判定関数（整形仕様 8.4.1）
	 * 語彙の項目の数 V と同義の綴りの長さの和 L に対し O(V² + L)
	 * @param Rules 投影済の記法
	 * @param Name 要素名又はラベル
	 * @return 語彙の何れかの説明項目の要素名又はラベルなら `true`
	 */
	bool DocCommentReader::IsItemElement(const NotationRules &Rules, const std::string_view Name) {
		// 語彙の何れかの項目の同義の綴りとの一致の返戻
		return std::ranges::any_of(
			Rules.Vocabulary,
			[&Rules, Name](const DocVocabularyEntry &Entry) -> bool {
				// 項目の同義の綴りとの一致の返戻
				return IsItemWord(Rules, Name, Entry.Item);
			}
		);
	}

	/**
	 * 箇条で書く説明項目の論理行かの判定関数（整形仕様 8.4.1）
	 * Markdown の見出の形式は，仮引数の一覧の見出の節の中の仮引数名で始まる箇条を項目とし，Swift の一覧の形式は，語彙の語のラベルと仮引数の一覧の中の箇条を項目とする
	 * 見出・ラベルで変わる節の文脈を引き継ぐ
	 * 論理行の長さ N と語彙の照合の総費用 Q に対し O(N + Q)
	 * @param Rules 投影済の記法
	 * @param Line 行頭の空白を除いた論理行
	 * @param IsInList 仮引数の一覧の節の中か（前の論理行迄の文脈を受け，此の論理行の後の文脈へ更新する）
	 * @param ParamName 仮引数の項目の名前の格納先（不要なら `nullptr`，仮引数の項目でなければ変えない）
	 * @return 箇条で書く説明項目の論理行なら `true`
	 */
	bool DocCommentReader::IsListItemLine(
		const NotationRules &Rules,
		const std::string_view Line,
		bool &IsInList,
		std::string_view *const ParamName
	) {
		// 仮引数の項目の形式の取得
		const DocItemForm Form = VocabularyOf(Rules.Vocabulary, DocDescription::Param).Form;
		if(Form == DocItemForm::HeadingList) {
			if(IsHeadingLine(Line)) {
				// 第１階層の見出の題
				std::string_view Title = Line.substr(1);
				SkipSpace(Title);
				while(!Title.empty() && (Title.back() == ' ' || Title.back() == '\t')) Title.remove_suffix(1);
				IsInList = IsItemWord(Rules, Title, DocDescription::ParamList);
				// 見出は項目の箇条でない事の返戻
				return false;
			}
			// 仮引数の一覧の節の中の箇条でない論理行の返戻
			if(!IsInList || Line.size() < 2 || Line[0] != '*' && Line[0] != '-' && Line[0] != '+' || Line[1] != ' ' && Line[1] != '\t') {
				return false;
			}
			const std::string_view Name = GetParamName(Rules, Line.substr(2));
			if(ParamName) *ParamName = Name;
			// 先頭に仮引数名を持つ箇条かの返戻
			return !Name.empty();
		}
		// 箇条書の形式でない事の返戻
		if(Form != DocItemForm::List) return false;
		// ラベルと残りの分離
		std::string_view Rest;
		const std::string_view Word = Callout(Line, Rest);
		SkipSpace(Rest);
		// ラベルを持たない論理行の返戻
		if(Word.empty()) return false;
		const bool HasLabelColon = Rest.starts_with(':'), IsList = HasLabelColon && IsItemWord(Rules, Word, DocDescription::ParamList);
		if(
			IsList || HasLabelColon && (
				IsItemWord(Rules, Word, DocDescription::Return) || IsItemWord(Rules, Word, DocDescription::Failure) ||
				IsItemWord(Rules, Word, DocDescription::Other)
			)
		) {
			IsInList = IsList;
			// 語彙の語のラベルの説明項目の返戻
			return true;
		}
		// 単独の仮引数の説明項目はラベルの後，仮引数の一覧の中の箇条は記号の後からの，仮引数名と `:` の読取
		const bool IsSingle = !HasLabelColon && IsItemWord(Rules, Word, DocDescription::Param);
		if(!IsSingle) Rest = Line.substr(2);
		size_t Consumed = 0;
		const std::string_view Name = IsSingle || IsInList ? GetParamName(Rules, Rest, &Consumed) : std::string_view();
		Rest.remove_prefix(Consumed);
		SkipSpace(Rest);
		// 仮引数名と `:` の続かない論理行の返戻
		if(Name.empty() || !Rest.starts_with(':')) return false;
		if(IsSingle) IsInList = false;
		if(ParamName) *ParamName = Name;
		// 仮引数の説明項目の返戻
		return true;
	}

	/**
	 * 仮引数のタグの論理行の引数名取得関数
	 * 見出の長さ L，仮引数記号の長さの和 M，仮引数見出の判定費用 Q に対し O(L + M + Q)
	 * @param Rules 投影済の記法
	 * @param LogicalLine 記号除去済のドキュメント論理行
	 * @return 引数名（JSDoc の `[名=既定値]` は名前，PHP の `...` / `&` は除く，Doxygen の `x,y` は其の儘，仮引数のタグでなければ空）
	 * @throws std::bad_alloc 入出力指定の作業文字列のメモリーを確保出来ない場合
	 * @throws std::length_error 入出力指定の作業文字列の長さが上限を超える場合
	 */
	std::string_view DocCommentReader::GetParamTagName(const NotationRules &Rules, const std::string_view LogicalLine) {
		// 引数タグの走査ビューの準備
		std::string_view View = LogicalLine;
		// 仮引数のタグで始まらない行の空の返戻
		if(!HasConsumedParamHeader(Rules, View)) return {};
		if(
			View.starts_with('[') && (
				HasDocumentForm(Rules, DocumentFormId::JSDoc) ||
				HasDocumentForm(Rules, DocumentFormId::KDoc) && View.find(']') != std::string_view::npos
			)
		) {
			// KDoc のリンク又は JSDoc の省略可能な仮引数から既定値と空白を除いた名前
			std::string_view Name = View.substr(1, View.find_first_of("=]") - 1);
			while(!Name.empty() && (Name.back() == ' ' || Name.back() == '\t')) Name.remove_suffix(1);
			SkipSpace(Name);
			// 省略可能な仮引数名の返戻
			return Name.starts_with('`') ? GetLeadingName(Name) : Name;
		}
		// 参照渡・可変長のマーカーの文法の順の除去（`&...$x` 等）
		for(const std::string_view Mark : Rules.DocParamMarks) if(View.starts_with(Mark)) View.remove_prefix(Mark.size());
		// 仮引数名の返戻
		return GetParamName(Rules, View);
	}

	/**
	 * 戻値のタグの見出と JSDoc `{型}` の消費関数（`View` を説明文又は YARD，PHPDoc の型の先頭へ進める）
	 * @param Rules 投影済の記法
	 * @param View 走査対象の論理行（行頭に空白を持たず，破壊的に先頭を進める）
	 * @return 消費成功なら `true`，戻値のタグでないか別タグなら `false`
	 */
	bool DocCommentReader::HasConsumedReturnHeader(const NotationRules &Rules, std::string_view &View) {
		// 戻値のタグ（Doxygen の `\return` / `\returns` / `\result` を含む）でなければ消費失敗の返戻
		if(!ConsumeDocItemTag(Rules, DocDescription::Return, View)) return false;
		SkipSpace(View);
		if(HasDocumentForm(Rules, DocumentFormId::JSDoc)) SkipBracketed('{', '}', View);
		SkipSpace(View);
		// 戻値のタグと型の囲みの消費成功の返戻
		return true;
	}

	/**
	 * 説明項目の引数（型・名前・参照先・値）の破壊的削除関数（整形仕様 8.3.2）
	 * 括弧・クォートの対応が全て閉じた後の最初の空白（全角スペースを含む）・改行迄を１つの引数とし，裸の型は `callable(int): string` の戻値の型を含める
	 * 名前の字に続かない `<` と矢印の `>` は括弧とせず，名前の字に続く物と行内で閉じない物はクォートとしない
	 * 走査対象のバイト数 N に対し O(N + 1)
	 * @param Rules 投影済の記法
	 * @param IsType 引数を型と定める項目か
	 * @param View 走査対象（引数の直後へ進め，閉じない括弧が在れば最初の空白の前迄を引数とする）
	 * @return 括弧の対応が全て閉じれば `true`
	 * @throws std::bad_alloc 開いた括弧の作業文字列のメモリーを確保出来ない場合
	 * @throws std::length_error 開いた括弧の作業文字列の長さが上限を超える場合
	 */
	bool DocCommentReader::HasSkippedArgument(const NotationRules &Rules, const bool IsType, std::string_view &View) {
		// 開いた括弧の閉じ（内側の物程後ろ）
		std::string Closers;
		size_t Pos = 0;
		for(; Pos < View.size(); ++Pos) {
			const char Char = View[Pos], Prior = Pos ? View[Pos - 1] : ' ';
			if(Closers.empty() && (Char == ' ' || Char == '\t' || Char == '\n' || Pos && View.substr(Pos).starts_with("　"))) {
				// 仮引数の並びの後の `:`（型では前に行内の空白を挟む物を含む）の後が型の字で始まらなければ，引数を終える
				const size_t Colon = IsType && Prior == ')' ? View.find_first_not_of(" \t", Pos) : Pos - 1;
				if(
					!Rules.HasBareDocType || Colon >= View.size() || View[Colon] != ':' || !View.substr(0, std::min(Pos, Colon)).ends_with(')')
				) break;
				const std::string_view Type = CommentRepository::TrimLeadingSeparator(View.substr(Colon + 1));
				const size_t Name = Type.find_first_not_of('?');
				if(
					Name == std::string_view::npos ||
					!IsIdentifierChar(Type[Name]) && std::string_view("\"'(\\").find(Type[Name]) == std::string_view::npos
				) break;
				Pos = View.size() - Type.size() - 1;
				continue;
			}
			// 行内で閉じるクォートの読飛し
			if((Char == '\'' || Char == '"') && !IsIdentifierChar(Prior) && Prior != '\\') {
				size_t Close = Pos + 1;
				while(Close < View.size() && View[Close] != Char && View[Close] != '\n') Close += View[Close] == '\\' ? 2 : 1;
				if(Close < View.size() && View[Close] == Char) Pos = Close;
				continue;
			}
			const size_t Pair = NestingPairChars.find(Char);
			if(Pair == std::string_view::npos || Char == '<' && !IsIdentifierChar(Prior) || Char == '>' && (Prior == '-' || Prior == '=')) {
				continue;
			}
			if(!(Pair % 2)) {
				Closers += NestingPairChars[Pair + 1];
				continue;
			}
			// 他の括弧の中で閉じない `<` は括弧としない
			while(Char != '>' && Closers.ends_with('>')) Closers.pop_back();
			if(Closers.ends_with(Char)) Closers.pop_back();
		}
		View.remove_prefix(Closers.empty() ? Pos : TokenLen(View));
		// 括弧の対応が全て閉じたかの返戻
		return Closers.empty();
	}

	/**
	 * 裸の型の記法で書く引数の並びの終わりの取得関数（整形仕様 8.4.1）
	 * 型・名前と，型を繋ぐ記号の語を行の終わり迄読み，名前だけでない最後の型の直後を並びの終わりとする
	 * 型の括弧は後の行で閉じれ，引用符の値は並びの頭か繋ぐ記号の後だけで型とし，繋ぐ記号の無い引用符だけの語は型に数えない
	 * 調べる範囲のバイト数 N に対し O(N + 1)
	 * @param Text 論理行を改行で繋いだ本文
	 * @param Begin 並びの始まり
	 * @param LineEnd 並びの始まる行の終わり
	 * 制約：`Begin` ≤ `LineEnd` ≤ `Text.size()`
	 * @return 並びの直後の位置（名前だけでない型が無ければ `Begin`）
	 * @throws std::bad_alloc 開いた括弧の作業表のメモリーを確保出来ない場合
	 */
	size_t DocCommentReader::GetTypeWordsEnd(const std::string_view Text, const size_t Begin, const size_t LineEnd) {
		// 名前の字の判定
		const auto IsNameChar = [](const char Char) -> bool {
			// 名前空間の区切と変数の記号を含む名前の字かの返戻
			return IsIdentifierChar(Char) || Char == '\\' || Char == '$';
		};
		// 型を終える字か（本文の終わりを含む）
		const auto IsEnd = [Text](const size_t Pos) -> bool {
			// 空白・改行・本文の終わりかの返戻
			return Pos >= Text.size() || Text[Pos] == ' ' || Text[Pos] == '\t' || Text[Pos] == '\n' || Text.substr(Pos).starts_with("　");
		};
		// 開いた括弧の位置
		std::vector<size_t> Opens;
		// 位置から始まる型の終わりの読取（型でなければ０）
		const auto ReadType = [&](size_t Pos, const bool CanQuote) -> size_t {
			Opens.clear();
			// 次に型の項を要するか
			bool IsOperand = true;
			for(const size_t Start = Pos;;) {
				if(Opens.empty() && !IsOperand) {
					// 仮引数の並びの閉じの後は，空白を挟んでも同じ行の `:` で戻値の型へ続く
					const size_t Colon = Pos > Start && Text[Pos - 1] == ')' ? Text.find_first_not_of(" \t", Pos) : std::string_view::npos;
					if(Colon < LineEnd && Text[Colon] == ':') {
						IsOperand = true;
						Pos = std::min(Text.find_first_not_of(" \t", Colon + 1), Text.size());
						continue;
					}
					// 項の後の型の終わりの返戻
					if(IsEnd(Pos)) return Pos;
				}
				// 閉じない括弧と項の無い型の返戻
				if(Pos >= Text.size()) return 0;
				const char Char = Text[Pos], Prior = Pos > Start ? Text[Pos - 1] : ' ';
				if(Char == '\'' || Char == '"') {
					size_t Close = Pos + 1;
					while(Close < Text.size() && Text[Close] != Char && Text[Close] != '\n') Close += Text[Close] == '\\' ? 2 : 1;
					// 行内で閉じない引用符と項の後の引用符を持つ物の返戻
					if(
						Close >= Text.size() || Text[Close] != Char || IsNameChar(Prior) || !IsOperand && Opens.empty() || Pos == Start && !CanQuote
					) return 0;
					Pos = Close + 1;
					IsOperand = false;
					continue;
				}
				if(IsNameChar(Char) && (IsOperand || !Opens.empty())) {
					// 名前の中の `-` と `::` を含む名前の読取
					while(Pos < Text.size()) {
						const size_t Joint = Text.substr(Pos).starts_with("::") ? 2 : Text[Pos] == '-' ? 1 : 0;
						if(
							!IsNameChar(Text[Pos]) && (!Joint || Pos + Joint >= Text.size() || !IsNameChar(Text[Pos + Joint]) && Text[Pos + Joint] != '*')
						) break;
						Pos += Joint + 1;
					}
					while(Pos < Text.size() && Text[Pos] == '*') ++Pos;
					IsOperand = false;
					continue;
				}
				const size_t Pair = NestingPairChars.find(Char);
				if(Pair != std::string_view::npos && !(Pair % 2)) {
					// 名前に続かない型引数と形の括弧，項に続かない添字を持つ物の返戻
					if((Char == '<' || Char == '{') && !IsNameChar(Prior) || Opens.empty() && IsOperand != (Char == '(' && !IsNameChar(Prior))) {
						return 0;
					}
					Opens.push_back(Pos++);
					continue;
				}
				if(Pair != std::string_view::npos) {
					// 開きと対応しない閉じを持つ物の返戻
					if(Opens.empty() || Text[Opens.back()] != NestingPairChars[Pair - 1]) return 0;
					Opens.pop_back();
					++Pos;
					IsOperand = false;
					continue;
				}
				if(Opens.empty()) {
					if(IsOperand && Char == '?') ++Pos;
					else if(!IsOperand && (Char == '|' || Char == '&')) {
						IsOperand = true;
						++Pos;
					// 型の記号でない字を持つ物の返戻
					} else return 0;
					continue;
				}
				if(IsEnd(Pos) || std::string_view("|&?:*-").find(Char) != std::string_view::npos) {
					++Pos;
					continue;
				}
				// 囲む括弧の種類（名前に続かない丸括弧は１つの型だけを囲む）
				const size_t Open = Opens.back();
				if((Char == ',' || Char == '=') && (Text[Open] != '(' || Open > Start && IsNameChar(Text[Open - 1]))) {
					Pos += Text.substr(Pos).starts_with("=>") ? 2 : 1;
					continue;
				}
				if(Text.substr(Pos).starts_with("...")) {
					Pos += 3;
					continue;
				}
				// 型引数と形の中の，和文の記号でない全角の字の名前（`、` 等と全角形の字を除く）の他の，型の記号でない字を持つ物の返戻
				if(
					static_cast<unsigned char>(Char) < 0X80 || Text[Open] == '(' || Text.substr(Pos).starts_with("\xE3\x80") ||
					Text.substr(Pos).starts_with("\xEF\xBC") || Text.substr(Pos).starts_with("\xEF\xBD")
				) return 0;
				++Pos;
			}
		};
		size_t End = Begin;
		// 並びの頭か型を繋ぐ記号の後かと，型を繋ぐ記号が在ったか
		bool CanQuote = true, HasJoint = false;
		for(size_t Pos = Begin; Pos < LineEnd;) {
			if(const size_t Width = Text.substr(Pos).starts_with("　") ? 3 : Text[Pos] == ' ' || Text[Pos] == '\t' ? 1 : 0) {
				Pos += Width;
				continue;
			}
			if(std::string_view("=|&").find(Text[Pos]) != std::string_view::npos && IsEnd(Pos + 1)) {
				CanQuote = HasJoint = true;
				++Pos;
				continue;
			}
			const size_t Close = ReadType(Pos, CanQuote);
			if(!Close) break;
			// 名前だけの語と，繋ぐ記号の無い引用符だけの語は，説明文の語と区別出来ない
			const bool IsQuoted = !HasJoint && (Text[Pos] == '\'' || Text[Pos] == '"') && Text.find(Text[Pos], Pos + 1) + 1 == Close;
			if(!IsQuoted && !std::ranges::all_of(Text.substr(Pos, Close - Pos), IsNameChar)) End = Close;
			CanQuote = false;
			Pos = Close;
		}
		// 名前だけでない最後の型の直後の返戻
		return End;
	}

	/**
	 * 説明項目の引数の終わりの取得関数（整形仕様 8.3.2）
	 * 括弧が行内で閉じなければ，次の説明項目の前迄の後の行で閉じを探す
	 * 引数の始まる行から次の説明項目の前迄のバイト数 N に対し O(N + 1)
	 * @param Rules 投影済の記法
	 * @param Text 論理行を改行で繋いだ本文
	 * @param Begin 引数の始まり
	 * @param LineEnd 引数の始まる行の終わり
	 * 制約：`Begin` ≤ `LineEnd` ≤ `Text.size()`
	 * @return 引数の直後の位置（閉じない括弧が在れば０）
	 * @throws std::bad_alloc 開いた括弧の作業文字列のメモリーを確保出来ない場合
	 * @throws std::length_error 開いた括弧の作業文字列の長さが上限を超える場合
	 * @throws std::out_of_range `Begin` が本文の外を指す場合
	 */
	size_t DocCommentReader::GetArgumentEnd(
		const NotationRules &Rules,
		const std::string_view Text,
		const size_t Begin,
		const size_t LineEnd
	) {
		size_t End = LineEnd;
		std::string_view Rest = Text.substr(Begin, End - Begin);
		// 行内で閉じる引数の終わりの返戻
		if(HasSkippedArgument(Rules, Rules.HasBareDocType, Rest)) return End - Rest.size();
		// 次の説明項目の行の前迄の範囲の取得
		while(End < Text.size()) {
			const size_t Head = std::min(Text.find_first_not_of(" \t", End + 1), Text.size());
			if(
				Head + 1 < Text.size() && Rules.CodeExamples.TagMarks.find(Text[Head]) != std::string_view::npos &&
				std::isalpha(static_cast<unsigned char>(Text[Head + 1]))
			) break;
			End = std::min(Text.find('\n', Head), Text.size());
		}
		Rest = Text.substr(Begin, End - Begin);
		// 後の行で閉じる引数の終わり，又は閉じない事の返戻
		return HasSkippedArgument(Rules, Rules.HasBareDocType, Rest) ? End - Rest.size() : 0;
	}

	/**
	 * 説明項目の記法と引数の後の本文位置の取得関数
	 * 見出と後の行の引数の長さの和 N と語彙の照合の総費用 Q に対し O(N + Q)
	 * @param Rules 投影済の記法
	 * @param Text 行頭の空白を除いた論理行
	 * @param Following 其の論理行から後を改行で繋いだ本文（後の行の引数を読まなければ空）
	 * @return 記法と引数の後の空白を除いた本文位置（項目でなければ０，後の行で閉じる引数は其の直後）
	 * @throws std::bad_alloc 見出の照合に必要なメモリーを確保出来ない場合
	 * @throws std::length_error 作業文字列の長さが上限を超える場合
	 */
	size_t DocCommentReader::GetDescriptionStart(
		const NotationRules &Rules,
		const std::string_view Text,
		const std::string_view Following
	) {
		// XML の説明項目の開始タグと属性の読飛し
		if(VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form == DocItemForm::XmlElement && Text.starts_with('<')) {
			const size_t NameEnd = std::min(Text.find_first_of(" />\t", 1), Text.size());
			// 説明項目の開始タグでない行の返戻
			if(!IsItemElement(Rules, Text.substr(1, NameEnd - 1))) return 0;
			char Quote = 0;
			for(size_t Pos = NameEnd; Pos < Text.size(); ++Pos) {
				if(Quote) {
					if(Text[Pos] == Quote) Quote = 0;
				} else if(Text[Pos] == '\'' || Text[Pos] == '"') Quote = Text[Pos];
				else if(Text[Pos] == '>') {
					std::string_view Rest = Text.substr(Pos + 1);
					SkipSpace(Rest);
					// 開始タグの後の本文位置の返戻
					return Text.size() - Rest.size();
				}
			}
			// 閉じない開始タグの返戻
			return 0;
		}
		std::string_view View = Text;
		// 仮引数名と其れに付く記号の読飛し
		if(HasConsumedParamHeader(Rules, View)) {
			if(View.starts_with('[')) SkipBracketed('[', ']', View);
			else if(Rules.HasBareDocType) HasSkippedArgument(Rules, true, View);
			else {
				size_t Consumed = 0;
				GetParamName(Rules, View, &Consumed);
				View.remove_prefix(Consumed);
			}
			if(View.starts_with(':') && Rules.DocParamNameTerminators.find(':') != std::string_view::npos) View.remove_prefix(1);
			SkipSpace(View);
			if(Rules.HasBracketedDocType) SkipBracketed('[', ']', View);
		} else if(View = Text; HasConsumedReturnHeader(Rules, View)) {
			if(Rules.HasBareDocType) HasSkippedArgument(Rules, true, View);
			SkipSpace(View);
			if(Rules.HasBracketedDocType) SkipBracketed('[', ']', View);
		} else if(View = Text; ConsumeDocItemTag(Rules, DocDescription::Failure, View)) {
			SkipSpace(View);
			if(View.starts_with('{')) SkipBracketed('{', '}', View);
			else if(View.starts_with('[')) SkipBracketed('[', ']', View);
			else if(!Rules.HasOptionalFailureType) HasSkippedArgument(Rules, true, View);
		} else if(VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form == DocItemForm::List) {
			std::string_view Rest;
			// 説明項目のラベルでない行の返戻
			if(
				const std::string_view Label = Callout(Text, Rest);
				Label.empty() || Rest.find(':') == std::string_view::npos || !IsItemElement(Rules, Label)
			) return 0;
			View = Rest.substr(Rest.find(':') + 1);
		} else {
			// 其の他の説明項目の記法と，形式が定める名前・参照先・値の引数の読飛し
			bool IsTag = false, HasTarget = false, IsListed = false;
			for(const DocDescription Kind : {DocDescription::Other, DocDescription::Summary, DocDescription::TypeParam}) {
				if(std::string_view Rest = Text; ConsumeDocItemTag(Rules, Kind, Rest)) {
					View = Rest;
					HasTarget = Kind == DocDescription::TypeParam;
					IsTag = IsListed = true;
					break;
				}
			}
			if(!IsTag) if(const std::string_view Name = GetItemTagName(Rules, Text); !Name.empty()) {
				View = Text.substr(Name.size() + 1);
				IsTag = true;
			}
			// 説明項目を始めない行の返戻
			if(!IsTag) return 0;
			for(const DocItemOrderEntry &Entry : Rules.DocItemOrder) if(const size_t Length = DocTagLength(Rules, Text, Entry.Spelling)) {
				HasTarget = HasTarget || Entry.HasTarget;
				IsListed = true;
				View = Text.substr(Length);
				break;
			}
			// 形式の表に無いタグの，`-` で繋ぐ名前 (`@phpstan-return`) の残りの読飛し
			while(!IsListed && View.size() > 1 && View.front() == '-' && IsIdentifierChar(View[1])) {
				View.remove_prefix(std::min(View.find_first_not_of(TagNameChars, 1), View.size()));
			}
			const bool IsApart = View.starts_with(' ') || View.starts_with('\t');
			SkipSpace(View);
			// 裸の型を前置する形式の，型の記法の引数の並びの読取
			if(Rules.HasBareDocType && (HasTarget || !IsListed && IsApart)) {
				const size_t Begin = Text.size() - View.size(), End = GetTypeWordsEnd(Following.empty() ? Text : Following, Begin, Text.size());
				// 後の行で閉じる型の直後の位置の返戻
				if(End > Text.size()) return End;
				if(End > Begin) {
					View.remove_prefix(End - Begin);
					HasTarget = false;
					IsListed = true;
				}
			}
			// 形式の表に無い項目の１語目の，名前に隙間無く続くか語の頭の括弧が後の行で閉じる引数の読取
			if(!IsListed && IsApart && Following.size() > Text.size()) {
				const size_t Open = View.find_first_of("(<[{");
				if(Open != std::string_view::npos && (Open ? IsIdentifierChar(View[Open - 1]) : View.front() == '(')) {
					const size_t End = GetArgumentEnd(Rules, Following, Text.size() - View.size(), Text.size());
					// 後の行で閉じる引数の直後の位置の返戻
					if(End > Text.size()) return End;
				}
			}
			// 形式の表に無い項目では，型の囲みと，スコープを指定した名前・裸の型の空値を許す名前を引数とする
			if(
				HasTarget || !IsListed && (
					Rules.HasBracketedDocType && View.starts_with('[') ||
					HasDocumentForm(Rules, DocumentFormId::JSDoc) && View.starts_with('{') && !View.starts_with("{@")
				)
			) HasSkippedArgument(Rules, false, View);
			else if(!IsListed && IsApart) for(bool IsClosed = true;; SkipSpace(View)) {
				const size_t Name = View.starts_with("::") ? 2 : Rules.HasBareDocType && View.starts_with('?') ? 1 : 0;
				if(!Name || Name == View.size() || !IsIdentifierChar(View[Name]) && View[Name] != '\\') break;
				if(IsClosed) IsClosed = HasSkippedArgument(Rules, false, View);
				else View.remove_prefix(TokenLen(View));
			}
		}
		SkipSpace(View);
		// JSDoc の名前の後の説明の区切の読飛し
		if(View.starts_with("- ") || View.starts_with("-\t")) {
			View.remove_prefix(1);
			SkipSpace(View);
		}
		// 元の行での本文位置の返戻
		return Text.size() - View.size();
	}

	/**
	 * 項目の行内テキストの取得関数
	 * O(1)
	 * @param Item 同じ本文世代の行内範囲を持つ項目
	 * @param Lines ドキュメントの論理行列
	 * @param Idx 項目に属する論理行の位置
	 * 制約：`Item.Begin` ≤ `Idx` < `Item.End`，行内位置は該当行のバイト範囲内
	 * @return 項目の開始・終端で区切った行のテキスト
	 */
	std::string_view DocCommentReader::GetLineOf(const DocItem &Item, const std::vector<std::string> &Lines, const size_t Idx) {
		// 項目の最初と最後の行内の範囲
		const size_t Begin = Idx == Item.Begin ? Item.BeginOffset : 0;
		// 行内のテキストの返戻
		return std::string_view(
			Lines[Idx].data() + Begin,
			std::min(Idx + 1 == Item.End ? Item.EndOffset : std::string_view::npos, Lines[Idx].size()) - Begin
		);
	}

	/**
	 * XML の文字参照の読取関数
	 * 参照のバイト数 N に対し O(N)
	 * @param Text 本文又は属性値
	 * @param Pos 参照の開始位置（成功時は其の直後へ進める）
	 * @return 参照の字（不正な参照なら無い）
	 */
	std::optional<char32_t> DocCommentReader::ReadXmlReference(const std::string_view Text, size_t &Pos) {
		// XML で宣言無に使用出来る実体参照（名前順）
		static constexpr std::pair<std::string_view, char32_t> Entities[] =
		{{"amp", '&'}, {"apos", '\''}, {"gt", '>'}, {"lt", '<'}, {"quot", '"'}};
		const size_t End = Text.find(';', Pos + 1);
		// 終端の無い文字参照の返戻
		if(End == std::string_view::npos) return std::nullopt;
		std::string_view Ref = Text.substr(Pos + 1, End - Pos - 1);
		char32_t Point = 0;
		if(Ref.starts_with('#')) {
			Ref.remove_prefix(1);
			const bool IsHex = Ref.starts_with('x');
			if(IsHex) Ref.remove_prefix(1);
			uint32_t Value = 0;
			// 未完了・範囲外又は XML で許されないコードポイントの場合の返戻
			if(
				const std::from_chars_result Parsed = std::from_chars(Ref.data(), Ref.data() + Ref.size(), Value, IsHex ? 16 : 10);
				Parsed.ec != std::errc() || Parsed.ptr != Ref.data() + Ref.size() || !(
					Value == 9 || Value == 10 || Value == 13 || Value > 0X1F && Value < 0XD800 || Value > 0XDFFF && Value < 0XFFFE || // XML で許す制御文字と BMP の範囲
					Value > 0XFFFF && Value < 0X110000 // XML で許す補助平面の範囲
				)
			) return std::nullopt;
			Point = static_cast<char32_t>(Value);
		} else {
			for(const std::pair<std::string_view, char32_t> &Entity : Entities) if(Entity.first == Ref) {
				Point = Entity.second;
				break;
			}
			// 未知の実体参照の返戻
			if(!Point) return std::nullopt;
		}
		Pos = End + 1;
		// 参照の字の返戻
		return Point;
	}

	/**
	 * 論理行の本文開始のコード判定に従う項目への分割関数
	 * 項目は其の続きの行を含み，並替時もコード例の帰属を保つ
	 * 論理行数 N，本文の長さの和 L，シグネチャの仮引数名の長さの和 P，語彙の照合・コード領域の判定の総費用 Q に対し期待 O(N + L + P + Q)
	 * @param Rules 投影済の記法
	 * @param Lines ドキュメントの論理行列（記号除去済）
	 * @param FunctionSig 実シグネチャ
	 * @param CodeStarts 項目の解析から除くコード行の並び（読取を止める未閉鎖の範囲を持つドキュメントは無い）
	 * @param GroupStarts 原文のドキュメント毎の最初の論理行（空なら１つのドキュメント）
	 * @param ParamIdx 同じシグネチャの本文世代と静的解析で共有する名前のインデックス（初回の照合時に構築）
	 * 制約：`ParamIdx` が参照する `FunctionSig.Params` のテキストは，インデックスの使用中は生存し，変更しない
	 * 制約：返戻する `Name` は `Lines` のテキストを参照する為，利用中は `Lines` を生存させ，テキストを変更しない
	 * 制約：`CodeStarts` を持つ時は `CodeStarts->Code.size()` = `Lines.size()`
	 * @return 原文の順の項目（最初は概要，同期出来ないドキュメントは空）
	 * @throws std::bad_alloc 項目又はインデックスのメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::optional<std::vector<DocItem>> DocCommentReader::ItemsOf(
		const NotationRules &Rules,
		const std::vector<std::string> &Lines,
		const Signature &FunctionSig,
		const std::optional<DocReading> &CodeStarts,
		const std::span<const size_t> GroupStarts,
		DocParamIdx &ParamIdx
	) {
		// ドキュメントの項目の書式
		const DocItemForm Form = VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form;
		// 其の形式として読めないドキュメントを保つ事の返戻（整形仕様 8.4.8）
		if(!CodeStarts) return std::nullopt;
		// 内側のシグネチャを持つドキュメント形式（未知のタグを持つ其の他の形式へ適用しない）
		const bool HasNestedSigs = Form == DocItemForm::Tag && std::ranges::any_of(
			Rules.DocumentForms,
			[](const DocumentNotation &Entry) -> bool {
				// 内側のシグネチャを持つドキュメント形式の判定
				switch(Entry.Form) {
				case DocumentFormId::JSDoc:
				case DocumentFormId::Yard:
					// 内側のシグネチャを持つ形式である事の返戻
					return true;
				default:
					// 其の他の形式である事の返戻
					return false;
				}
			}
		);
		// 行内のタグ `{@` に対応する `}` が無い本文を其の形式として読めない物とするドキュメント形式（整形仕様 8.4 の「同期を止める定義」，其の他の形式では設けない）
		const bool ShouldCloseInlineTags = Form == DocItemForm::Tag && std::ranges::any_of(
			Rules.DocumentForms,
			[](const DocumentNotation &Entry) -> bool {
				// 行内のタグの閉じを要する形式の判定
				switch(Entry.Form) {
				case DocumentFormId::JSDoc:
				case DocumentFormId::Javadoc:
				case DocumentFormId::JavadocMarkdown:
				case DocumentFormId::PHPDoc:
					// 閉じを要する形式である事の返戻
					return true;
				default:
					// 其の他の形式である事の返戻
					return false;
				}
			}
		);
		// コードの範囲と収集する項目
		const std::vector<bool> &Code = CodeStarts->Code;
		// 前の行から開いた波括弧（行内のタグ `{@` を除く）の内側の論理行は，其の波括弧を開いた項目の説明とし，行頭のタグで項目を始めない（WordPress のハッシュの記法等，整形仕様 8.3 の括弧の対応，8.4）
		// 対応する閉記号の無い開記号は囲みを開かない為，閉じた時に開いた行の後から閉じの行迄を差分の列で記録する
		std::vector<int32_t> HashEdges(Lines.size() + 1, 0); // 論理行毎の前の行から開いた波括弧の深さ（累積前は差分）
		if(Form == DocItemForm::Tag) {
			std::vector<std::pair<size_t, bool>> Opens; // 開いた行と行内のタグか
			for(size_t Idx = 0; Idx < Lines.size(); ++Idx) {
				if(Code[Idx]) continue;
				const std::string_view Line = Lines[Idx];
				const std::vector<unsigned char> &Protected = CodeStarts->Protected[Idx];
				for(size_t Pos = 0; Pos < Line.size(); ++Pos) {
					if(Protected[Pos]) continue;
					if(Line[Pos] == '{') Opens.emplace_back(Idx, Pos + 1 < Line.size() && Line[Pos + 1] == '@');
					else if(Line[Pos] == '}' && !Opens.empty()) {
						const auto [OpenLine, IsInlineTag] = Opens.back();
						Opens.pop_back();
						if(IsInlineTag || OpenLine == Idx) continue;
						++HashEdges[OpenLine + 1];
						--HashEdges[Idx + 1];
					}
				}
			}
			for(size_t Idx = 1; Idx < HashEdges.size(); ++Idx) HashEdges[Idx] += HashEdges[Idx - 1];
		}
		std::vector<DocItem> Items;
		Items.push_back({0, Lines.size(), DocItemKind::Summary, {}});
		// 項目を始める行の登録
		const auto Start =
		[&Items, &Lines](const size_t Idx, const DocItemKind Kind, const std::string_view Name, const size_t Offset) -> void {
			Items.back().End = Idx + (Offset ? 1 : 0);
			Items.back().EndOffset = Offset ? Offset : std::string_view::npos;
			Items.push_back({Idx, Lines.size(), Kind, Name});
			Items.back().BeginOffset = Offset;
			// 終了
			return;
		};
		// ドキュメント形式の語彙へ共通項目を対応付ける判定
		const auto IsItemWord = [&Rules](const std::string_view Word, const DocDescription Item) -> bool {
			// 項目の語かの返戻
			return DocCommentReader::IsItemWord(Rules, Word, Item);
		};
		// 空白の後に `:` が続くか（Swift の項目ラベルの区切）
		const auto IsColonNext = [](std::string_view View) -> bool {
			// 本文の先頭空白の読飛し
			SkipSpace(View);
			// `:` で始まるかの返戻
			return View.starts_with(':');
		};
		enum class AttributePhase : uint8_t {Name, Equals, Val, Separator}; // 属性名・等号・引用された値・名前又は値の後の空白を待つ段
		// 位置から始まる XML の名前の長さ（名前で始まらなければ 0）
		const auto XmlNameLength = [](const std::string_view Text, const size_t Begin) -> size_t {
			size_t End = Begin;
			while(End < Text.size()) {
				const unsigned char Char = Text[End];
				if(
					!std::isalpha(Char) && Char != '_' && Char != ':' && Char < 0X80 &&
					(End == Begin || !std::isdigit(Char) && Char != '-' && Char != '.')
				) break;
				++End;
			}
			// 名前の長さの返戻
			return End - Begin;
		};
		// XML のタグ・属性・要素の状態を論理行間で引き継ぐ
		AttributePhase Phase = AttributePhase::Name;
		size_t TagLine = 0, TagPos = 0, ValLine = 0, ValStart = 0;
		std::string_view Element, ParamName;
		unsigned char Quote = 0, LastTagChar = 0;
		bool IsInTag = false, IsClosingTag = false, IsTopLevelTag = false, IsNameAttribute = false, IsInCdata = false;
		bool IsInXmlComment = false, IsInArgs = false, IsInNestedSig = false, IsReferenceAttribute = false;
		std::optional<uint32_t> ParamDepth; // 仮引数の一覧の最も浅い項目の深さ
		bool IsParamListEmpty = false, HasReference = false;
		// 開いて居る要素の名前（閉じのタグを最も内側の物と照合する）と，読んで居るタグの属性名（重複を照合する）
		std::vector<std::string_view> OpenElements, TagAttributes;
		// Swift の仮引数の箇条の照合と，本文変更後の照合・静的解析が同じシグネチャのインデックスを読む
		const auto IsParamName = [&FunctionSig, &ParamIdx](const std::string_view Name) -> bool {
			// シグネチャの仮引数名のインデックスの構築
			if(!ParamIdx) ParamIdx.emplace(FunctionSig.Params.begin(), FunctionSig.Params.end());
			// シグネチャの仮引数名の有無の返戻
			return ParamIdx->contains(Name);
		};
		// 次の元のドキュメントの開始位置
		size_t Group = !GroupStarts.empty() && !GroupStarts.front() ? 1 : 0, InlineDepth = 0;
		const auto IsOpen = [&] -> bool {
			// 未完了の XML の構造又は閉じの無い行内のタグの中に在るかの返戻
			return IsInTag || IsInCdata || IsInXmlComment || !OpenElements.empty() || ShouldCloseInlineTags && InlineDepth;
		};
		// 論理行毎のドキュメント形式に応じた項目の識別
		for(size_t Idx = 0; Idx < Lines.size(); ++Idx) {
			// 別のドキュメントの概要・箇条・内側のシグネチャを，前の項目の説明へ取り込まない
			if(Group < GroupStarts.size() && GroupStarts[Group] == Idx) {
				// 前のドキュメントの未閉鎖の XML・行内のタグを，次のドキュメントで閉じない事の返戻
				if(IsOpen()) return std::nullopt;
				Items.back().End = Idx;
				Items.push_back({Idx, Lines.size(), DocItemKind::Summary, {}});
				IsInArgs = IsInNestedSig = false;
				ParamDepth.reset();
				InlineDepth = 0;
				++Group;
			}
			// 論理行の本文（本文はインデントを持たない，整形仕様 8.5）
			const std::string_view Body = Lines[Idx];
			if(Body.empty()) continue;
			if(Form == DocItemForm::XmlElement) {
				// コード例の要素の中も XML として読み，整形式の判定に含める（項目はコード例の行から始めない，整形仕様 8.4 の「同期を止める定義」）
				// 行の区切は空白として，名前又は値の後の区切に数える
				if(IsInTag && !Quote && Phase == AttributePhase::Separator) Phase = AttributePhase::Name;
				static constexpr std::string_view CdataEnd = "]]>"; // CDATA の終端
				for(size_t Pos = 0; Pos < Body.size();) {
					if(IsInCdata || IsInXmlComment) {
						const std::string_view ClosingMarker = IsInCdata ? CdataEnd : "-->";
						// XML コメントの中の `--` は終端の `-->` の頭だけに許す
						const size_t Close = Body.find(IsInCdata ? ClosingMarker : "--", Pos);
						// 終端でない `--` を持つ整形式でない本文の返戻
						if(IsInXmlComment && Close != std::string_view::npos && !Body.substr(Close).starts_with(ClosingMarker)) return std::nullopt;
						// CDATA の内容だけを説明に数え，XML コメントと空白だけの内容は数えない
						if(
							IsInCdata && (!OpenElements.empty() || Items.back().OpenLine == std::string_view::npos) &&
							Body.substr(Pos, std::min(Close, Body.size()) - Pos).find_first_not_of(" \t\r") != std::string_view::npos
						) Items.back().HasXmlDescription = true;
						if(Close == std::string_view::npos) break;
						IsInCdata = false;
						IsInXmlComment = false;
						Pos = Close + ClosingMarker.size();
						continue;
					}
					if(!IsInTag) {
						if(Body[Pos] != '<') {
							// 文字データ中の CDATA 終端を含む整形式でない本文の返戻（XML 1.0 第２章，整形仕様 8.4.8）
							if(Body.substr(Pos).starts_with(CdataEnd)) return std::nullopt;
							// 説明の有無は文字参照の表す字で判定し，参照の綴りは保つ（整形仕様 8.3）
							char32_t Point = static_cast<unsigned char>(Body[Pos]);
							if(Body[Pos] != '&') ++Pos;
							else if(const std::optional<char32_t> Read = ReadXmlReference(Body, Pos)) Point = *Read;
							// エスケープの無い `&` と定義の無い参照を持つ整形式でない本文の返戻（整形仕様 8.4 の「同期を止める定義」）
							else return std::nullopt;
							if(
								!Items.back().HasXmlDescription && (!OpenElements.empty() || Items.back().OpenLine == std::string_view::npos) && Point != ' ' &&
								Point != '\t' && Point != '\r' && Point != '\n'
							) Items.back().HasXmlDescription = true;
							continue;
						}
						const std::string_view Rest = Body.substr(Pos);
						if(Rest.starts_with("<![CDATA[")) {
							IsInCdata = true;
							Pos += std::string_view("<![CDATA[").size();
							continue;
						}
						if(Rest.starts_with("<!--")) {
							IsInXmlComment = true;
							Pos += std::string_view("<!--").size();
							continue;
						}
						IsClosingTag = Rest.starts_with("</");
						const size_t NameStart = Pos + (IsClosingTag ? 2 : 1);
						Element = Body.substr(NameStart, XmlNameLength(Body, NameStart));
						// 名前の無いタグ（エスケープの無い `<`）を持つ整形式でない本文の返戻
						if(Element.empty()) return std::nullopt;
						IsTopLevelTag = OpenElements.empty() && !IsClosingTag && !Code[Idx];
						TagLine = Idx;
						TagPos = Pos;
						ParamName = {};
						Phase = AttributePhase::Separator;
						LastTagChar = 0;
						IsNameAttribute = false;
						IsReferenceAttribute = HasReference = false;
						TagAttributes.clear();
						IsInTag = true;
						Pos = NameStart + Element.size();
						continue;
					}
					const unsigned char Char = Body[Pos];
					if(Quote) {
						if(Char == '&') {
							const std::optional<char32_t> Point = ReadXmlReference(Body, Pos);
							// 属性値のエスケープの無い `&` と定義の無い参照を持つ整形式でない本文の返戻
							if(!Point) return std::nullopt;
							// 参照先は参照が表す字で判定する（整形仕様 8.3）
							HasReference = HasReference || IsReferenceAttribute && *Point != ' ' && *Point != '\t' && *Point != '\r' && *Point != '\n';
							continue;
						}
						// 属性値のエスケープの無い `<` を持つ整形式でない本文の返戻
						if(Char == '<') return std::nullopt;
						// 参照先を持つ要素は，説明文を持たない自己終了形式でも説明として扱う
						if(IsReferenceAttribute && Char != Quote && Char != ' ' && Char != '\t' && Char != '\r') HasReference = true;
						if(Char == Quote) {
							if(IsNameAttribute) {
								// 行を跨いだ対象名はシグネチャと対応付けれない為，同期しない事の返戻
								if(ValLine != Idx) return std::nullopt;
								ParamName = Body.substr(ValStart, Pos - ValStart);
							}
							Quote = 0;
							Phase = AttributePhase::Separator;
						}
						++Pos;
						continue;
					}
					// 未完了のタグに別のタグが現れたドキュメントは，残りを探し直さず保持する事の返戻
					if(Char == '<') return std::nullopt;
					if(Char == '>') {
						// 属性名の後の等号又は引用された値を欠くタグを持つ整形式でない本文の返戻
						if(Phase == AttributePhase::Equals || Phase == AttributePhase::Val) return std::nullopt;
						if(!OpenElements.empty() && !IsClosingTag && HasReference) Items.back().HasXmlDescription = true;
						if(IsClosingTag) {
							// 最も内側の開いて居る要素と名前の対応しない閉じを持つドキュメントは同期しない事の返戻
							if(OpenElements.empty() || OpenElements.back() != Element) return std::nullopt;
							OpenElements.pop_back();
							if(OpenElements.empty()) {
								Items.back().CloseLine = TagLine;
								Items.back().CloseOffset = TagPos;
							}
						} else if(LastTagChar != '/') OpenElements.push_back(Element);
						if(IsTopLevelTag) {
							if(IsItemWord(Element, DocDescription::Summary)) Start(TagLine, DocItemKind::Summary, {}, TagPos);
							else if(IsItemWord(Element, DocDescription::Param) && !ParamName.empty()) Start(TagLine, DocItemKind::Param, ParamName, TagPos);
							else if(IsItemWord(Element, DocDescription::TypeParam) && !ParamName.empty()) {
								Start(TagLine, DocItemKind::TypeParam, ParamName, TagPos);
							} else if(IsItemWord(Element, DocDescription::Return)) Start(TagLine, DocItemKind::Return, {}, TagPos);
							else if(IsItemWord(Element, DocDescription::Failure)) Start(TagLine, DocItemKind::Failure, {}, TagPos);
							else {
								// 名前を読めない仮引数・型仮引数の要素も，タグで表す形式と同じく其の他の項目とする
								const bool IsItem = IsItemWord(Element, DocDescription::Other) || IsItemWord(Element, DocDescription::Param) ||
								IsItemWord(Element, DocDescription::TypeParam);
								Start(TagLine, IsItem ? DocItemKind::Other : DocItemKind::Inline, {}, TagPos);
							}
							Items.back().OpenLine = Idx;
							Items.back().OpenOffset = Pos;
							Items.back().IsSelfClosing = LastTagChar == '/';
						}
						IsInTag = false;
						++Pos;
						continue;
					}
					if(Char == ' ' || Char == '\t' || Char == '\r') {
						if(Phase == AttributePhase::Separator) Phase = AttributePhase::Name;
						++Pos;
						continue;
					}
					// 閉じのタグの名前の後に空白と `>` 以外の字を持つ整形式でない本文の返戻
					if(IsClosingTag) return std::nullopt;
					LastTagChar = Char;
					if(Char == '/') {
						// 属性の途中か直後に `>` が続かない `/` を持つ整形式でない本文の返戻
						if(Phase == AttributePhase::Equals || Phase == AttributePhase::Val || Pos + 1 >= Body.size() || Body[Pos + 1] != '>') {
							return std::nullopt;
						}
						++Pos;
						continue;
					}
					// 属性の読取段階毎の消費
					switch(Phase) {
					case AttributePhase::Name:
						{
							const size_t Length = XmlNameLength(Body, Pos);
							// 属性名で始まらない字を持つ整形式でない本文の返戻
							if(!Length) return std::nullopt;
							const std::string_view Attribute = Body.substr(Pos, Length);
							Pos += Length;
							// 同じタグに同じ名前の属性を持つ整形式でない本文の返戻
							if(std::ranges::find(TagAttributes, Attribute) != TagAttributes.end()) return std::nullopt;
							TagAttributes.push_back(Attribute);
							IsNameAttribute = Attribute == VocabularyOf(
								Rules.Vocabulary,
								IsItemWord(Element, DocDescription::TypeParam) ? DocDescription::TypeParam : DocDescription::Param
							).Attribute;
							IsReferenceAttribute =
							std::ranges::find(Rules.DocReferenceAttributes, std::pair(Element, Attribute)) != Rules.DocReferenceAttributes.end();
							Phase = AttributePhase::Equals;
							continue;
						}
					case AttributePhase::Equals:
						// 属性名の後に等号を欠く整形式でない本文の返戻
						if(Char != '=') return std::nullopt;
						Phase = AttributePhase::Val;
						++Pos;
						continue;
					case AttributePhase::Val:
						// 引用符で始まらない属性値を持つ整形式でない本文の返戻
						if(Char != '\"' && Char != '\'') return std::nullopt;
						Quote = Char;
						ValStart = Pos + 1;
						ValLine = Idx;
						++Pos;
						continue;
					case AttributePhase::Separator:
						// 名前又は値の後に空白を挟まず続く字を持つ整形式でない本文の返戻
						return std::nullopt;
					}
				}
				continue;
			}
			// 形式が行内のタグを読む箇所（コード例の行と保持範囲の内の読む物を含む）で，行内のタグの深さを数える（整形仕様 8.4 の「同期を止める定義」）
			if(ShouldCloseInlineTags) {
				const std::vector<unsigned char> &Protected = CodeStarts->Protected[Idx];
				for(size_t Pos = 0; Pos < Body.size(); ++Pos) {
					if(Protected[Pos] & CodeStarts->UnreadRanges) continue;
					if(Body[Pos] == '{' && (InlineDepth || Pos + 1 < Body.size() && Body[Pos + 1] == '@')) ++InlineDepth;
					else if(Body[Pos] == '}' && InlineDepth) --InlineDepth;
				}
			}
			if(Code[Idx]) continue;
			// 見出は，本文の正規化が除く行末の句点の前迄で読む（整形仕様 8.3.2，8.4.4）
			const bool IsDeep = !CodeStarts->DeepLines.empty() && CodeStarts->DeepLines[Idx];
			const std::string_view Heading = CodeStarts->HasHeadings && !IsDeep && Body.starts_with('#') ?
			Body.substr(0, CommentNormalizer::GetTrailingPeriodStart(Body)) :
			std::string_view();
			// 項目を始めない見出も説明を終える（整形仕様 8.4.4）
			if(GetHeadingLevel(Heading)) Items.back().HeadingLine = std::min(Items.back().HeadingLine, Idx);
			if(Form == DocItemForm::Heading) {
				if(IsHeadingLine(Heading)) {
					// 第１階層の見出の題
					std::string_view Title = Heading.substr(1);
					SkipSpace(Title);
					while(!Title.empty() && (Title.back() == ' ' || Title.back() == '\t')) Title.remove_suffix(1);
					// 見出は説明を終えて項目を始め，採用したドキュメント項目でない見出は其の他の項目とする（整形仕様 8.4 の「説明」）
					const bool IsArgs = IsItemWord(Title, DocDescription::ParamList), IsReturn = IsItemWord(Title, DocDescription::Return);
					const bool IsFailure = IsItemWord(Title, DocDescription::Failure);
					IsInArgs = IsArgs;
					Start(
						Idx,
						IsArgs ? DocItemKind::ParamList : IsReturn ? DocItemKind::Return : IsFailure ? DocItemKind::Failure : DocItemKind::Other,
						{},
						0
					);
					continue;
				}
				if(!IsInArgs || Body.size() < 2 || Body[0] != '*' && Body[0] != '-' && Body[0] != '+' || Body[1] != ' ' && Body[1] != '\t') {
					continue;
				}
				// 箇条の先頭の仮引数名
				if(const std::string_view Name = GetParamName(Rules, Body.substr(2)); !Name.empty()) Start(Idx, DocItemKind::Param, Name, 0);
				continue;
			}
			// インデントの無い箇条の，項目ラベルより先のシグネチャの仮引数名の照合
			if(Form == DocItemForm::List) {
				// 一覧の項目より浅い箇条で一覧を閉じる（最初の項目が親より深い一覧は，親と同じ深さの箇条でも閉じる，整形仕様 8.4.2）
				const uint32_t Indent = CodeStarts->Indents.empty() ? 0 : CodeStarts->Indents[Idx];
				if(ParamDepth && GetListMarkSize(Body)) {
					if(IsParamListEmpty && Indent > *ParamDepth) ++*ParamDepth;
					IsParamListEmpty = false;
					if(Indent < *ParamDepth) ParamDepth.reset();
				}
				// 項目ラベルと後続の本文
				std::string_view Rest;
				if(
					const std::string_view Name = Callout(Body, Rest, Rules.DocParamNameTerminators);
					ParamDepth && IsColonNext(Rest) && IsParamName(Name)
				) {
					Start(Idx, DocItemKind::Param, Name, 0);
					continue;
				}
				const std::string_view Word = Callout(Body, Rest);
				if(Word.empty()) continue;
				// 項目の開始（一覧の項目の下に在る，より深い項目では一覧を閉じない）
				const auto StartItem = [&](const DocItemKind Kind, const std::string_view Name) -> void {
					if(ParamDepth && Indent <= *ParamDepth) ParamDepth.reset();
					Start(Idx, Kind, Name, 0);
				};
				if(const bool HasColon = IsColonNext(Rest); IsItemWord(Word, DocDescription::Param) && !HasColon) {
					// 単独の仮引数の説明項目が指定する仮引数名
					size_t Consumed = 0;
					const std::string_view Name = GetParamName(Rules, Rest, &Consumed);
					if(Name.empty() || !IsColonNext(Rest.substr(Consumed))) continue;
					StartItem(DocItemKind::Param, Name);
				} else if(!HasColon) continue;
				else if(IsItemWord(Word, DocDescription::ParamList)) {
					ParamDepth = Indent;
					IsParamListEmpty = true;
					Start(Idx, DocItemKind::ParamList, {}, 0);
				} else if(IsItemWord(Word, DocDescription::Return)) StartItem(DocItemKind::Return, {});
				else if(IsItemWord(Word, DocDescription::Failure)) StartItem(DocItemKind::Failure, {});
				else if(IsItemWord(Word, DocDescription::Other)) StartItem(DocItemKind::Other, {});
				else if(ParamDepth) Start(Idx, DocItemKind::Param, Word, 0);
				continue;
			}
			if(Form != DocItemForm::Tag) continue;
			// 外側のシグネチャと照合しない内側のシグネチャの開始と項目の，原文順を保った分類
			if(
				std::string_view Nested = Body;
				HasNestedSigs && HasConsumedTagWord(Rules, VocabularyOf(Rules.Vocabulary, DocDescription::NestedSig).Aliases, Nested)
			) {
				Start(Idx, DocItemKind::NestedSig, {}, 0);
				IsInNestedSig = true;
				continue;
			}
			// コード例を除いた行頭のタグ（内外の項目と同義の綴りの統一で共有，メンバーのグループを開閉する Doxygen の `@{`，`@}` は項目でない）
			// 形式が説明の本文を示すタグと段落を分けないインラインのタグ・対のコマンドに定める名前と，形式の公式の文書のコマンドの一覧に無い名前は，行頭でも説明の本文とする（整形仕様 8.4.4，8.4.6）
			const std::string_view TagName = GetItemTagName(Rules, Body);
			const bool IsTag = !TagName.empty();
			if(IsInNestedSig) {
				if(IsTag) Start(Idx, DocItemKind::NestedSig, {}, 0);
				continue;
			}
			// Doxygen, Javadoc, KDoc, PHPDoc, JSDoc, YARD のタグ（タグ・ディレクティブを始める字の後に英字が続く行，Doxygen の `\` のコマンドを含む，前の行から開いた波括弧の内側の物を除く）
			// ドキュメントの対象と其の属性・区間を示すコマンドは，説明を終えず他の項目だけを終える（整形仕様 8.4.4）
			if(
				!IsTag || HashEdges[Idx] ||
				Items.back().Kind == DocItemKind::Summary && Idx < Items.back().HeadingLine && FindAttributeCommand(Rules, TagName)
			) continue;
			// 仮引数名と見出を除く前の本文
			if(std::string_view TypeParam = Body; ConsumeDocItemTag(Rules, DocDescription::TypeParam, TypeParam)) {
				// 型の制約と空白を除いた型仮引数名（複数名は項目内の順を保つ）
				SkipSpace(TypeParam);
				SkipBracketed('{', '}', TypeParam);
				SkipSpace(TypeParam);
				size_t NameLen = TokenLen(TypeParam);
				while(NameLen && TypeParam[NameLen - 1] == ',') {
					// カンマの後の空白を含めた名前列（説明文は取り込まない）
					std::string_view Rest = TypeParam.substr(NameLen);
					SkipSpace(Rest);
					if(Rest.empty()) break;
					NameLen = TypeParam.size() + TokenLen(Rest) - Rest.size();
				}
				if(NameLen) Start(Idx, DocItemKind::TypeParam, TypeParam.substr(0, NameLen), 0);
				else Start(Idx, DocItemKind::Other, {}, 0);
				continue;
			}
			const std::string_view Name = GetParamTagName(Rules, Body);
			std::string_view Rest = Body;
			if(!Name.empty()) Start(Idx, DocItemKind::Param, Name, 0);
			else if(std::string_view ReturnText = Body; HasConsumedReturnHeader(Rules, ReturnText)) Start(Idx, DocItemKind::Return, {}, 0);
			else if(std::string_view FailureText = Body; ConsumeDocItemTag(Rules, DocDescription::Failure, FailureText)) {
				Start(Idx, DocItemKind::Failure, {}, 0);
			// 概要のタグの項目は，寄せで変わる前の項目の種類に依らず概要とする（整形仕様 8.4.1）
			} else Start(Idx, ConsumeDocItemTag(Rules, DocDescription::Summary, Rest) ? DocItemKind::Summary : DocItemKind::Other, {}, 0);
		}
		// 未完了の XML の構造と閉じの無い行内のタグを持つドキュメントは同期しない事の返戻
		if(IsOpen()) return std::nullopt;
		// 複数行に亘る型の閉じに続く仮引数名を，次の項目の前迄で照合する
		if(Rules.HasBareDocType) for(DocItem &Item : Items) {
			if(Item.Kind != DocItemKind::Param || Item.End <= Item.Begin + 1) continue;
			std::string_view Type = Lines[Item.Begin];
			if(!ConsumeDocItemTag(Rules, DocDescription::Param, Type)) continue;
			SkipSpace(Type);
			if(HasSkippedArgument(Rules, true, Type)) continue;
			std::string Header(Lines[Item.Begin]);
			for(size_t Line = Item.Begin + 1; Line < Item.End; ++Line) {
				Header += ' ';
				Header += Lines[Line];
			}
			if(const std::string_view Name = GetParamTagName(Rules, Header); Name.starts_with(Rules.DocParamSigil)) {
				Item.DecodedName = std::make_shared<const std::string>(Name);
				Item.Name = *Item.DecodedName;
			}
		}
		Items.back().IsOpen = CodeStarts->IsOpen;
		// 原文の順の項目の返戻
		return Items;
	}

	/**
	 * 仮引数のメンバーの項目の親の名前の取得関数
	 * 項目名のバイト数 N に対し O(N + 1)
	 * @param ItemName 項目の仮引数名
	 * @return JSDoc の `opts.name` / `opts[].name` の `opts`（メンバーの項目でなければ空）
	 */
	std::string_view DocCommentReader::GetParentName(const std::string_view ItemName) {
		// メンバー名を区切る字の探索
		const size_t Cut = ItemName.find_first_of(".[");
		// メンバーの区切の前の名前の返戻
		return Cut == std::string_view::npos ? std::string_view() : ItemName.substr(0, Cut);
	}

	/**
	 * 項目の解析から除くコード行の判定関数
	 * 行のバイト数 N，コード要素名の長さの和 K に対し O(N(K + 1))
	 * @param IsXmlDoc 最上位の要素を XML として読むドキュメントか
	 * @param Line ドキュメントの論理行
	 * @param Protected 同じ行の共有済の保護マスク
	 * @param CodeElements テキストを保つコード要素の登録名
	 * 制約：`Protected.size()` = `Line.size()`
	 * @return コードの行で項目を解析しない場合は `true`
	 */
	bool DocCommentReader::IsCodeLine(
		const bool IsXmlDoc,
		const std::string_view Line,
		const std::span<const unsigned char> Protected,
		const std::span<const std::string_view> CodeElements
	) {
		// 行の最初の非空白字のコード判定
		const size_t First = Line.find_first_not_of(" \t");
		// コードで始まらない行の返戻
		if(First == std::string_view::npos || !Protected[First]) return false;
		// 行内の保護（コードスパン・文字参照等）の外の字を持つ行は本文の行とし，XML では同行のコード要素の後に続く項目も識別する（行単位のコード例の行だけを跨がない，整形仕様 8.3.2，8.3.3）
		for(size_t Idx = First; Idx < Line.size(); ++Idx) {
			// コード要素外のテキスト，又は XML で深さを継ぐコード要素の開閉を持つ行の返戻
			if(
				!Protected[Idx] && Line[Idx] != ' ' && Line[Idx] != '\t' || IsXmlDoc && Line[Idx] == '<' && Idx + 1 < Line.size() &&
				std::ranges::find(CodeElements, GetLeadingName(Line.substr(Idx + (Line[Idx + 1] == '/' ? 2 : 1)))) != CodeElements.end()
			) return false;
		}
		// コードだけの行の返戻
		return true;
	}

	/**
	 * 仮引数・戻値・失敗条件の項目の説明の有無の判定関数
	 * XML は共有する内容の有無を参照して O(1)，其の他は本文の長さの和 L，項目見出の判定費用 Q に対し O(L + Q)
	 * @param Rules 投影済の記法
	 * @param Item 仮引数・戻値・失敗条件の項目
	 * @param Lines ドキュメントの論理行列（記号除去済）
	 * 制約：参照する項目は 0 ≤ `Item.Begin` < `Item.End` ≤ `Lines.size()`
	 * @return タグ・見出・項目ラベルの後か続きの行に説明が有れば `true`
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	bool DocCommentReader::HasItemDescription(
		const NotationRules &Rules,
		const DocItem &Item,
		const std::vector<std::string> &Lines
	) {
		// 展開後の値で確定した同じ項目から読んだ説明の有無の返戻
		if(Item.ReadingItem) return HasItemDescription(Rules, *Item.ReadingItem, *Item.ReadingLines);
		// XML は項目の読取で確定した内容を共有し，引用された属性を本文として読み直さない事の返戻
		if(VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form == DocItemForm::XmlElement) return Item.HasXmlDescription;
		// 項目の最初の論理行の取得
		const std::string_view First = GetLineOf(Item, Lines, Item.Begin);
		// 続きの行に本文が有るか
		const auto HasContinuation = [&Lines, &Item] -> bool {
			// 続きの行の説明の探索
			for(size_t Idx = Item.Begin + 1; Idx < Item.End; ++Idx) if(Lines[Idx].find_first_not_of(" \t") != std::string::npos) {
				// 本文を持つ行が有る事の返戻
				return true;
			}
			// 続きの行に本文の無い事の返戻
			return false;
		};
		switch(VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form) {
		case DocItemForm::Heading:
			if(Item.Kind == DocItemKind::Param) {
				// 箇条のマーカーと仮引数名の後の区切 (`-` / `:` / `–` / `—`) の読飛し
				std::string_view View = First.substr(1);
				SkipSpace(View);
				size_t Consumed = 0;
				GetParamName(Rules, View, &Consumed);
				View.remove_prefix(Consumed);
				for(SkipSpace(View); !View.empty() && (View.front() == '-' || View.front() == ':'); SkipSpace(View)) View.remove_prefix(1);
				if(View.starts_with("–") || View.starts_with("—")) View.remove_prefix(std::string_view("—").size());
				SkipSpace(View);
				// 同じ行の説明の返戻
				if(!View.empty()) return true;
			}
			// 続きの行の説明の返戻
			return HasContinuation();
		case DocItemForm::List:
			{
				// 項目ラベル又は仮引数名の後の `:` の後に同じ行の説明が在る場合の返戻
				if(
					const size_t Colon = First.find(':', First.find(Item.Name) + Item.Name.size());
					Colon != std::string_view::npos && First.find_first_not_of(" \t", Colon + 1) != std::string_view::npos
				) return true;
				return HasContinuation();
			}
		default:
			{
				const size_t Start = GetDescriptionStart(Rules, First);
				// 見出の後又は続きの行の説明の有無の返戻
				return Start && (Start < First.size() || HasContinuation());
			}
		}
	}

	/**
	 * 値として作る物のメンバーかの判定関数（整形仕様 8.1 の「既存ドキュメントの認識」）
	 * メンバーを直接並べる値の子と，添字でなくメンバーを指定して初期化する項目をメンバーとし，位置と添字で並べる要素を含めない
	 * O(1)
	 * @param Syntax 読取専用の構文
	 * @param Node ノード
	 * @return 値として作る物のメンバーなら `true`
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	bool DocCommentReader::IsValMember(const SyntaxModel &Syntax, const NodeId Node) {
		const NodeId Parent = Syntax.GetParentOf(Node);
		// メンバーを直接並べる値の子か，添字で始まらないメンバーの初期化（代入の式はメンバーを初期化する初期化子の中の物）かの返戻
		return Syntax.Is(Parent, Role::ObjectVal) || Syntax.Is(Node, Role::MemberInitializer) &&
		!Syntax.Is(Syntax.GetChild(Syntax.GetChild(Node, 0), 0), Role::OpeningBracketToken) && (
			!Syntax.Is(Node, Role::AssignmentOperation) ||
			Syntax.Is(Parent, Role::InitializerExpr) && Syntax.Is(Syntax.GetParentOf(Parent), Role::ObjectInitializerHost)
		);
	}

	/**
	 * 宣言の初期値かの判定関数（整形仕様 8.1）
	 * 値のフィールドの子と，値のフィールドを持たない宣言・メンバーで代入の記号の直後に置く子を初期値とする
	 * O(1)
	 * @param Syntax 読取専用の構文
	 * @param Node ノード
	 * @return 宣言の部分としての初期値なら `true`
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	bool DocCommentReader::IsInitialVal(const SyntaxModel &Syntax, const NodeId Node) {
		// 値のフィールドの子か，値のフィールドを持たない宣言・メンバーで代入の記号の直後に在る名前付の子かの返戻
		return Syntax.HasField(Node, ChildRole::Val) ||
		Syntax.IsAny(Syntax.GetParentOf(Node), {Role::InitialValDecl, Role::MemberInitializer, Role::ObjectVal}) &&
		Syntax.IsNamed(Node) && Syntax.Is(Syntax.GetPrevSibling(Node), Role::AssignmentToken);
	}

	/**
	 * 宣言の部分でない所かの判定関数（整形仕様 8.1）
	 * 初期値の式と，実引数・属性の並びの内側は，囲む宣言・定義の所属を引き継がない
	 * O(1)
	 * @param Syntax 読取専用の構文
	 * @param Node ノード
	 * @return 内側の項目が囲む宣言に所属しないノードなら `true`
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	bool DocCommentReader::IsOutsideDecl(const SyntaxModel &Syntax, const NodeId Node) {
		// 型の本体でない初期値か，実引数・属性の並びかの返戻
		return IsInitialVal(Syntax, Node) && !IsTypeMemberSeq(Syntax, Node) ||
		Syntax.IsAny(Node, {Role::Annotation, Role::ArgSeq, Role::Attribute, Role::CallArgs, Role::ValArgs});
	}

	/**
	 * 型のメンバーの並びかの判定関数（整形仕様 8.1）
	 * @param Syntax 読取専用の期待構文
	 * @param Node ノード
	 * @return 型の本体（関数の本体を兼ねる物を除く）・フィールドの並び・型のメンバーの本体・列挙子の並びなら `true`
	 */
	bool DocCommentReader::IsTypeMemberSeq(const SyntaxModel &Syntax, const NodeId Node) {
		// メンバーを並べる型の本体かの返戻
		return Syntax.Is(Node, Role::ClassBodyContainer) && !Syntax.Is(Node, Role::DefBody) || Syntax.Is(Node, Role::FieldList) ||
		Syntax.Is(Node, Role::TypeMemberBody) || Syntax.Is(Node, Role::EnumeratorSeq);
	}

	/**
	 * 宣言の部分を選ぶ条件付前処理の枝かの判定関数（整形仕様 8.1）
	 * 文・メンバーを並べる場の枝は其の項目を並べ，其の他の構文の中の枝は囲む構文の部分を選ぶ
	 * O(1)
	 * @param Syntax 読取専用の構文
	 * @param Node ノード
	 * @return 文・メンバーを並べる場でない構文の中の枝なら `true`
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	bool DocCommentReader::IsDeclPartBranch(const SyntaxModel &Syntax, const NodeId Node) {
		// 枝でない事の返戻
		if(!Syntax.Is(Node, Role::PreprocBranch)) return false;
		const NodeId Host = Syntax.GetConstructOf(Node);
		// 枝を囲む構文が項目を並べる場でないかの返戻
		return Host != NoNode && !Syntax.Is(Host, Role::DocHostSeq) && !IsTypeMemberSeq(Syntax, Host);
	}

	/**
	 * ノードの所属する宣言の取得関数（整形仕様 8.1）
	 * 宣言子・仮引数・値として作る物のメンバー等の宣言の部分からは所属する宣言へ辿り，文・値の位置の式・並びと宣言の本体の宣言でない項目で止める
	 * 呼出と代入はアンカー自身が宣言として働く物だけを採り，名前だけのノードは型の列挙項目だけを採る
	 * 型のメンバーの並びに直接置く関係のメンバー（インタフェースの埋込の要素）と，メンバーだけの並びに直接置く項目（位置で並べるフィールド，アクセサー等）は，其のメンバー自身を宣言とする
	 * 条件付前処理の枝で選ぶ宣言の部分は，枝の外の部分と同じく囲む宣言へ所属する（枝で選ぶ定義の本体は見出の部分でない）
	 * 名前の探索と宣言の判定で読むノード数 N に対し O(N + 1)
	 * @param Syntax 読取専用の期待構文
	 * @param Node ノード
	 * @param IsAnchor アンカー自身か（子から辿り着いた物でないか）
	 * @param Inherited 親のノードへ子から辿り着いた時の宣言
	 * @return 所属する宣言（ドキュメントの位置でなければ無い）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	NodeId DocCommentReader::GetDeclTargetOf(
		const SyntaxModel &Syntax,
		const NodeId Node,
		const bool IsAnchor,
		const NodeId Inherited
	) {
		// 宣言の親と役割の取得
		const NodeId Parent = Syntax.GetParentOf(Node);
		// 値の位置の式・文，閉じを別行に置く型・名前空間の本体の終端境界と，内側の項目へ所属を引き継がない宣言の部分でない所の返戻
		if(
			Syntax.Is(Node, Role::ExprStmt) || Syntax.Is(Node, Role::Control) ||
			Syntax.Is(Node, Role::CloserToken) && (Syntax.Is(Parent, Role::ClassLike) || Syntax.Is(Parent, Role::NamespaceLike)) &&
			Syntax.ShouldSeparateBeforeClose(Parent) || !IsAnchor && IsOutsideDecl(Syntax, Node)
		) return NoNode;
		// 初期値の先頭に付く説明の，初期値を持つ宣言（名前と値を直接並べる値のメンバーは名前）の返戻
		if(IsInitialVal(Syntax, Node) && !IsTypeMemberSeq(Syntax, Node)) {
			return Syntax.Is(Parent, Role::ObjectVal) ? Syntax.GetPrevSibling(Syntax.GetPrevSibling(Node)) : Inherited;
		}
		// 値として作る物のメンバーと，置換が未確定で，何の読みでも宣言又は其の一部に為るマクロの行の返戻（整形仕様 5.4，8.1.2）
		if(IsValMember(Syntax, Node) || Syntax.Is(Node, Role::MacroCall) && Syntax.GetNode(Node).Facts.GetExtra().IsUnterminated) {
			return Node;
		}
		if(Syntax.Is(Node, Role::DocumentableDecl) || Syntax.Is(Node, Role::ImportItem)) {
			if(Syntax.Is(Node, Role::AssignmentExpr)) {
				// 代入はアンカー自身の定数の束縛だけが宣言と為る事の返戻
				return IsAnchor && Syntax.Is(Syntax.GetNamedChild(Node, 0), Role::ConstantName) ? Node : NoNode;
			}
			// アンカー自身が宣言として働く呼出名かの返戻
			if(Syntax.Is(Node, Role::ReceiverCall)) return IsAnchor && Syntax.Is(Node, Role::MemberDocumentableCall) ? Node : NoNode;
			if(!Syntax.GetChildCount(Node)) {
				// 名前だけのノードは型の列挙項目かの返戻
				return Syntax.Is(Parent, Role::ClassBodyContainer) && Syntax.Is(Syntax.GetParentOf(Parent), Role::ClassLike) ? Node : NoNode;
			}
			// 型・メンバー・最上位の宣言（宣言の部分を選ぶ枝へ子から辿り着いた時は，枝を囲む宣言）の返戻
			return !IsAnchor && IsDeclPartBranch(Syntax, Node) ? Inherited : Node;
		}
		// ドキュメントを並べる場（宣言の部分を選ぶ枝の，条件と定義の本体を除く部分には当たらない）か
		const bool IsInHostSeq = Syntax.Is(Parent, Role::DocHostSeq) && !(
			Syntax.IsNamed(Node) && !Syntax.Is(Node, Role::DefBody) && !BodyStructure::IsHeaderField(Syntax, Node) &&
			IsDeclPartBranch(Syntax, Parent)
		);
		// 型のメンバーの並びに直接置く関係のメンバー（インタフェースの埋込の要素）と，メンバーだけの並びに直接置く項目（位置で並べるフィールド，アクセサー等）の返戻
		if(IsTypeMemberSeq(Syntax, Parent) && (Syntax.Is(Node, Role::MemberRelation) || !IsInHostSeq && Syntax.IsNamed(Node))) {
			return Node;
		}
		// 宣言の部分を選ぶ条件付前処理の開始のトークンの前の説明の，条件付前処理自身の返戻
		if(!Syntax.GetNode(Node).Idx && Syntax.Is(Parent, Role::DocumentableDecl) && IsDeclPartBranch(Syntax, Parent)) return Parent;
		// 並びを兼ねる宣言（前処理の条件分岐等）の開始のトークンか
		const bool IsDeclHead = Inherited == Parent && !Syntax.GetNode(Node).Idx;
		// 並び・宣言の本体の宣言でない項目と，宣言の部分の所属する宣言の返戻
		return Parent == NoNode || (IsInHostSeq || Syntax.HasField(Parent, ChildRole::Body)) && !IsDeclHead ? NoNode : Inherited;
	}

	/**
	 * 定義の見出を終える子かの判定関数（整形仕様 8.4）
	 * 本体と，本体のノードを持たない定義の空でない本体の開きの波括弧（Kotlin のセカンダリーコンストラクター）・定義を終える閉じのトークン（Ruby の空の `def ... end` 等）から後は見出でない（仮引数の並びを直に持つ定義の丸括弧の閉じは，見出の途中に在る）
	 * 空の本体を見出と同じ行へ畳む定義の閉じのトークンは，其の前の物が定義の前へ移る為に見出とする（移動で成立する統合）
	 * 見出の開始行の後に本文を置くヒアドキュメントを持つ定義の閉じは，本文の後の行に在り見出の行へ畳まない（整形仕様 5.6，8.1.1）
	 * 子数 C に対し O(C)
	 * @param Syntax 読取専用の期待構文
	 * @param Def 定義
	 * @param Child 定義の子
	 * @return 本体，空でない本体の開きの波括弧又は畳めない定義の閉じのトークンなら `true`
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	bool DocCommentReader::IsHeaderEnd(const SyntaxModel &Syntax, const NodeId Def, const NodeId Child) {
		// 本体，空でない本体の開きの波括弧又は畳めない定義の閉じのトークンかの返戻
		return Syntax.IsNamed(Child) && SignatureExtractor::IsDefBodyChild(Syntax, Child) ||
		Syntax.IsTokenRole(Child, Role::OpeningBraceToken) && Syntax.GetNextNamedSibling(Child) != NoNode ||
		Syntax.Is(Child, Role::CloserToken) && Syntax.GetNode(Child).Idx + 1 == Syntax.GetChildCount(Def) &&
		(Syntax.ShouldSeparateBeforeClose(Def) || Syntax.GetFirstNamedChildWithRole(Def, Role::DeferredLiteralBody) != NoNode);
	}

	/**
	 * 記録の出力がドキュメント専用の囲みの記法かの判定関数
	 * 本文の長さ B に対し O(B)
	 * @param Record 投影済のコメント
	 * @return ドキュメント専用の囲記法 `DoubleStarBlock`，`StarBangBlock` なら `true`
	 */
	bool DocCommentReader::IsDocBlock(const CommentRecord &Record) {
		// 出力記法の囲みの種類の判定
		switch(CommentRepository::GetOutputNotationOf(Record)) {
		case CommentNotation::DoubleStarBlock:
		case CommentNotation::StarBangBlock:
			// 区切と空の縁を除くドキュメントの囲みかの返戻
			return !Record.IsEmbeddedEdge;
		default:
			// ドキュメントの囲みでない記法の返戻
			return false;
		}
	}

	/**
	 * 記録の出力のドキュメントの行記号の取得関数
	 * O(1)
	 * @param Record 投影済のコメント
	 * @return 行形式のドキュメントの記号（其れ以外は空）
	 * @throws FormatLimitExceeded 記法の定義が無い場合
	 */
	std::string_view DocCommentReader::GetDocLineMarker(const CommentRecord &Record) {
		// 記録の出力記法とドキュメント形式の取得
		const NotationRules &Rules = CommentRepository::GetRulesOf(Record);
		const CommentNotation Notation = CommentRepository::GetOutputNotationOf(Record);
		const bool IsLineDoc = !Record.IsEmbeddedEdge && !CommentRepository::IsBlockNotation(Notation) && Rules.GetDocFormOf(Notation);
		// 行形式のドキュメント記号の返戻
		return IsLineDoc ? CommentRepository::GetOpenerOf(Notation) : std::string_view();
	}

	/**
	 * ドキュメントを通常コメントと同じ記法で書く形式かの判定関数（整形仕様 8.4，8.5）
	 * O(1)
	 * @param Rules 投影済の記法
	 * @return Go の `//` 等の様に，ドキュメントと通常コメントの採用記法が同じなら `true`
	 */
	bool DocCommentReader::IsPlainDocForm(const NotationRules &Rules) {
		const CommentOutputForm *const Plain = Rules.GetAdoptedFormOf(CommentUse::Plain);
		const CommentOutputForm *const Doc = Rules.GetAdoptedFormOf(CommentUse::Doc);
		// 採用記法が一致するかの返戻
		return Plain && Doc && Plain->Notation == Doc->Notation;
	}

	/**
	 * 新しいドキュメントを書く行形式の記号の取得関数（整形仕様 8.4，8.5）
	 * @param Rules 投影済の記法
	 * @return 採用するドキュメントの記法が行形式なら其の記号（囲みのドキュメントとドキュメントを作らない文法は空）
	 */
	std::string_view DocCommentReader::GetNewDocMarker(const NotationRules &Rules) {
		// 新しいドキュメントの採用記法の取得
		const CommentOutputForm *const Doc = Rules.GetAdoptedFormOf(CommentUse::Doc);
		// 行形式の採用記法の記号の返戻
		return Doc && !CommentRepository::IsBlockNotation(Doc->Notation) ?
		CommentRepository::GetOpenerOf(Doc->Notation) :
		std::string_view();
	}

	/**
	 * 説明項目の新しい論理行の生成関数
	 * 引用しない綴りを形式の規則で読むと別の名前に為る仮引数名は，引用して書く（整形仕様 8.4.6）
	 * 仮引数名と項目記号のバイト数の和 N に対し O(N + 1)
	 * @param Rules `Profile` が登録した記法と語彙
	 * @param Item 仮引数・戻値・失敗条件・仮引数の一覧の説明項目
	 * @param Name 仮引数名（名前を持たない項目は空）
	 * @return 説明を持たない項目の論理行
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::string DocCommentReader::NewItemLine(const NotationRules &Rules, const DocDescription Item, const std::string_view Name) {
		// 説明項目の語彙の取得
		const DocVocabularyEntry &Entry = VocabularyOf(Rules.Vocabulary, Item);
		const std::string Spelling = GetParamName(Rules, Name) == Name ? std::string(Name) : "`" + std::string(Name) + "`";
		// 書式の語彙で囲んだ項目の返戻
		return std::string(Entry.Prefix) + Spelling + std::string(Entry.Suffix);
	}

	/**
	 * 記録の出力がドキュメントかの判定関数
	 * 行の位置で処理系に読まれるエンコーディング宣言の行は，ドキュメントの組立で行を移せない為，ドキュメントとしない（整形仕様 2.1，5.1.2）
	 * 本文の長さ B に対し O(B)
	 * @param Record 投影済のコメント
	 * @return 囲み・行形式のドキュメントか，godoc がドキュメントとする Go のブロックコメントなら `true`
	 * @throws FormatLimitExceeded 記法の定義が無い場合
	 */
	bool DocCommentReader::IsDoc(const CommentRecord &Record) {
		// 囲み・行形式のドキュメントか，一般の囲みをドキュメントに使う文法の囲みかの返戻
		const NotationRules &Rules = CommentRepository::GetRulesOf(Record);
		const std::string_view Marker = GetDocLineMarker(Record);
		// 通常記法と共通の行末・文中コメントを除いたドキュメントの返戻
		return !Record.Format.HasFixedEncodingLine && (
			IsDocBlock(Record) || !Marker.empty() && (Record.Kind == CommentKind::OwnLine || Marker != GetNewDocMarker(Rules)) ||
			Record.Kind == CommentKind::OwnLine && !Record.IsEmbeddedEdge &&
			CommentRepository::GetOutputNotationOf(Record) == CommentNotation::Block && Rules.GetDocFormOf(CommentNotation::Block)
		);
	}

	/**
	 * ドキュメントの論理行を格納先へ直接追加する関数
	 * 記録のテキスト長 L に対し O(L)
	 * @param Record 本文を持つドキュメントの記録
	 * @param Lines 開始・終端記号の空行を除いた論理行の追加先
	 * @throws std::bad_alloc 論理行のメモリーを確保出来ない場合
	 * @throws std::length_error 論理行の要素数が格納先の上限を超える場合
	 */
	void DocCommentReader::AppendLogicalLines(const CommentRecord &Record, std::vector<std::string> &Lines) {
		// 論理行の追加の準備
		const std::string_view Text = Record.Text;
		ForLogicalLines(
			Record,
			[&](const size_t Begin, const size_t Len) -> void {
				// 論理行のテキストの追加
				Lines.emplace_back(Text.substr(Begin, Len));
				// 終了
				return;
			}
		);
		// 終了
		return;
	}

	/**
	 * 見出の中の物の所属先の取得関数（整形仕様 8.1 の「既存ドキュメントの認識」，8.4.5）
	 * アンカーから定義を含む祖先の手前迄で，型・値として作る物のメンバー（メンバー自身を含む）と，宣言の部分でない所の内側の，先に当たる物で決める
	 * アンカーから定義迄の祖先の数 D に対し O(D + 1)
	 * @param Syntax 読取専用の期待構文
	 * @param Def アンカーの所属する定義
	 * @param Anchor アンカー
	 * @return アンカーが所属するメンバー（宣言の部分でない所の内側なら無く，其の他は定義）
	 * @throws std::bad_alloc 所属又は採番の作業列を確保出来ない場合
	 * @throws std::length_error 所属又は採番の作業列の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	NodeId DocCommentReader::GetHeaderTargetOf(const SyntaxModel &Syntax, const NodeId Def, const NodeId Anchor) {
		for(NodeId Up = Anchor; Up != NoNode && !Syntax.HasNodeWithin(Up, Def); Up = Syntax.GetParentOf(Up)) {
			// メンバーの並び又は値として作る物の中の，前置の属性でないメンバーの返戻
			if(
				const NodeId Parent = Syntax.GetParentOf(Up);
				Parent != NoNode && Parent != Def &&
				(IsTypeMemberSeq(Syntax, Parent) && !SignatureExtractor::IsLeadPrefix(Syntax, Up) || IsValMember(Syntax, Up))
			) return Up;
			// 宣言の部分でない所の内側の物が，定義へも所属しない事の返戻
			if(Up != Anchor && IsOutsideDecl(Syntax, Up)) return NoNode;
		}
		// 定義の返戻
		return Def;
	}

	/**
	 * 型を宣言するノードかの判定関数（整形仕様 8.1 のローカルの型）
	 * 型・メンバーの並びを持つ宣言，型の名前を宣言する宣言（別名・型定義），型の部分にメンバーの並びを持つ宣言と，其れ等を名前付の子に持つ宣言を型の宣言とする
	 * 宣言の子と名前の探索で読むノード数 N，名前のバイト数 B に対し O(N + B + 1)
	 * @param Syntax 読取専用の期待構文
	 * @param Node ノード
	 * @return 型を宣言するノードなら `true`
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	bool DocCommentReader::IsTypeDecl(const SyntaxModel &Syntax, const NodeId Node) {
		// 型のメンバーの並びの判定
		// 型かメンバーの並びを子に持つノードか
		const auto HasTypeBody = [&Syntax](const NodeId Part) -> bool {
			// 型かメンバーの並びを持つかの返戻
			return Syntax.Is(Part, Role::ClassLike) || std::ranges::any_of(
				Syntax.GetChildrenOf(Part),
				[&Syntax](const NodeId Child) -> bool {
					// メンバーの並びかの返戻
					return IsTypeMemberSeq(Syntax, Child);
				}
			);
		};
		// 型を宣言する宣言か
		const auto IsType = [&Syntax, &HasTypeBody](const NodeId Decl) -> bool {
			// 型の名前・型の本体・型の部分の本体を持つ宣言かの返戻
			return Syntax.Is(Decl, Role::DocumentableDecl) && (
				Syntax.Is(Syntax.GetFieldChild(Decl, ChildRole::Name), Role::TypeName) ||
				Syntax.Is(Syntax.GetFieldChild(Decl, ChildRole::Declarator), Role::TypeName) || HasTypeBody(Decl) ||
				HasTypeBody(Syntax.GetFieldChild(Decl, ChildRole::Type))
			);
		};
		// 自身か名前付の子が型の宣言かの返戻
		return IsType(Node) || std::ranges::any_of(
			Syntax.GetChildrenOf(Node),
			[&Syntax, &IsType](const NodeId Child) -> bool {
				// 型の部分の宣言かの返戻
				return Syntax.IsNamed(Child) && IsType(Child);
			}
		);
	}

	/**
	 * XML 属性の文字参照をデコードした比較名の取得関数（原文の属性値は変更しない）
	 * 属性値のバイト数 N に対し O(N)
	 * @param Name 引用符を除いた属性値
	 * @return 比較名（未知の実体参照・不正な文字参照を持つ場合は空）
	 * @throws std::bad_alloc 比較名のメモリーを確保出来ない場合
	 * @throws std::length_error 比較名が文字列の上限を超える場合
	 */
	std::optional<std::string> DocCommentReader::DecodeXmlName(const std::string_view Name) {
		std::string Result;
		Result.reserve(Name.size());
		for(size_t Pos = 0; Pos < Name.size();) {
			if(Name[Pos] != '&') {
				Result.push_back(Name[Pos++]);
				continue;
			}
			const std::optional<char32_t> Point = ReadXmlReference(Name, Pos);
			// 不正な参照の返戻
			if(!Point) return std::nullopt;
			TextEdit::EncodeUtf8(*Point, Result);
		}
		// 所有する比較名の返戻
		return Result;
	}

	/**
	 * ドキュメントの論理行の項目への分割関数（整形仕様 8.4）
	 * 同じ本文世代の共有構造から取り出したコード例の判定に従って分ける
	 * 論理行の長さの和 B とシグネチャ照合の費用 S に対し O(B + S)
	 * @param Rules 投影済の記法
	 * @param Lines ドキュメントの論理行列（記号除去済）
	 * @param FunctionSig 実シグネチャ
	 * @param CodeStarts 同じ本文世代の論理行毎のコード判定
	 * @param ParamIdx 同じシグネチャの本文世代と静的解析で共有する仮引数名のインデックス
	 * @param GroupStarts 原文のドキュメント毎の最初の論理行（空なら１つのドキュメント）
	 * 制約：`ParamIdx` が参照する `FunctionSig.Params` のテキストは，インデックスの使用中は生存し，変更しない
	 * 制約：返戻する `Name`，`Names`，`Parent` は項目が所有する読取行・デコード済の比較名又は `Lines` を参照する為，利用中は項目と `Lines` を生存させ，テキストを変更しない
	 * @return 原文の順の項目（最初は概要，同期出来ないドキュメントは空）
	 * @throws std::bad_alloc 項目・照合名・インデックスのメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::optional<std::vector<DocItem>> DocCommentReader::ParseItems(
		const NotationRules &Rules,
		const std::vector<std::string> &Lines,
		const Signature &FunctionSig,
		const std::optional<DocReading> &CodeStarts,
		DocParamIdx &ParamIdx,
		const std::span<const size_t> GroupStarts
	) {
		// 既存ドキュメントの項目の分割
		const std::vector<std::string> &ReadingLines = CodeStarts && CodeStarts->Lines ? *CodeStarts->Lines : Lines;
		const std::span<const size_t> ReadingGroups =
		CodeStarts && CodeStarts->Lines ? std::span<const size_t>(CodeStarts->GroupStarts) : GroupStarts;
		std::optional<std::vector<DocItem>> Items = ItemsOf(Rules, ReadingLines, FunctionSig, CodeStarts, ReadingGroups, ParamIdx);
		if(Items) {
			// 名前を XML の属性値で書く形式か
			const bool IsXmlName = VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form == DocItemForm::XmlElement;
			for(DocItem &Item : *Items) if(Item.Kind == DocItemKind::Param || Item.Kind == DocItemKind::TypeParam) {
				// XML の属性の原文を論理行へ残し，比較に使う名前だけを１度デコードする
				// 解釈出来ない参照の名前は原文の綴りを保ち，他の項目の照合と不足判定を妨げない
				if(IsXmlName && Item.Name.find('&') != std::string_view::npos) {
					if(std::optional<std::string> Name = DecodeXmlName(Item.Name); Name) {
						Item.DecodedName = std::make_shared<const std::string>(std::move(*Name));
						Item.Name = *Item.DecodedName;
					}
				}
				Item.Parent = GetParentName(Item.Name);
				// 全体がシグネチャの仮引数名の項目は，読点で名前を分けない
				if(Item.Name.find(',') != std::string_view::npos) {
					if(!ParamIdx) ParamIdx.emplace(FunctionSig.Params.begin(), FunctionSig.Params.end());
					if(ParamIdx->contains(Item.Name)) {
						Item.Names.push_back(Item.Name);
						continue;
					}
				}
				for(size_t Pos = 0; Pos < Item.Name.size() + 1;) {
					const size_t End = std::min(Item.Name.find(',', Pos), Item.Name.size());
					std::string_view Part = Item.Name.substr(Pos, End - Pos);
					SkipSpace(Part);
					while(!Part.empty() && (Part.back() == ' ' || Part.back() == '\t')) Part.remove_suffix(1);
					// 本文の正規化が句点として除く末尾の句点を，同じ判定で照合する名前へ含めない（整形仕様 8.3）
					// 後に空白・行末が続く最後の部分だけを見る（読点が続く部分と XML の属性値の点は句点でない）
					if(Item.Kind == DocItemKind::TypeParam && !IsXmlName && End == Item.Name.size()) {
						Part = Part.substr(0, CommentNormalizer::GetTrailingPeriodStart(Part));
					}
					Item.Names.push_back(Part);
					Pos = End + 1;
				}
			}
		}
		// JSDoc の分解の仮引数は，項目の順に付けた名前を仮引数全体の導入名へ対応付ける
		if(Items && FunctionSig.HasDestructure && HasDocumentForm(Rules, DocumentFormId::JSDoc)) {
			std::unordered_map<std::string_view, size_t> Owners, Aliases;
			const std::vector<ParamShape> &Shapes = FunctionSig.ParamShapes;
			for(size_t Idx = 0; Idx < Shapes.size(); ++Idx) {
				const size_t End = Idx + 1 < Shapes.size() ? Shapes[Idx + 1].NameBegin : FunctionSig.Params.size();
				for(size_t Name = Shapes[Idx].NameBegin; Name < End; ++Name) Owners.emplace(FunctionSig.Params[Name], Idx);
			}
			size_t Next = 0;
			for(DocItem &Item : *Items) {
				if(Item.Kind != DocItemKind::Param || !Item.Parent.empty() || Item.Names.size() != 1) continue;
				if(const std::unordered_map<std::string_view, size_t>::const_iterator Owner = Owners.find(Item.Name); Owner != Owners.end()) {
					Next = std::max(Next, Owner->second + 1);
					continue;
				}
				const auto [Alias, IsNew] = Aliases.try_emplace(Item.Name, Next);
				if(IsNew && Next < Shapes.size()) ++Next;
				const size_t Idx = Alias->second;
				if(Idx == Shapes.size() || !Shapes[Idx].IsDestructure) continue;
				Item.ParamOrdinal = Shapes[Idx].Ordinal;
			}
		}
		// 読取範囲を所有し，出力用の範囲だけを元の綴りへ対応付ける
		if(Items && CodeStarts && CodeStarts->Lines) for(DocItem &Item : *Items) {
			Item.ReadingLines = CodeStarts->Lines;
			Item.ReadingItem = std::make_shared<const DocItem>(Item);
			// 展開後の行内位置を原文の行内位置へ対応付けるラムダ
			const auto Position = [&CodeStarts](const size_t Line, const size_t Offset) -> std::pair<size_t, size_t> {
				// 展開した位置の原文への対応付
				const std::vector<std::pair<size_t, size_t>> &Positions = CodeStarts->OriginalPositions[Line];
				// 指定無の終端は読取行の末尾へ対応付ける事の返戻
				return Positions[Offset == std::string_view::npos ? Positions.size() - 1 : Offset];
			};
			if(Item.HeadingLine != std::string_view::npos) Item.HeadingLine = Position(Item.HeadingLine, 0).first;
			if(Item.Begin == Item.End) {
				const std::pair<size_t, size_t> Empty = Position(Item.Begin, Item.BeginOffset);
				Item.Begin = Item.End = Empty.first;
				Item.BeginOffset = Item.EndOffset = Empty.second;
				continue;
			}
			const std::pair<size_t, size_t> Begin = Position(Item.Begin, Item.BeginOffset), End = Position(Item.End - 1, Item.EndOffset);
			Item.Begin = Begin.first;
			Item.BeginOffset = Begin.second;
			Item.End = End.first + 1;
			Item.EndOffset = End.second;
			if(Item.OpenLine != std::string_view::npos) {
				const std::pair<size_t, size_t> Open = Position(Item.OpenLine, Item.OpenOffset);
				Item.OpenLine = Open.first;
				Item.OpenOffset = Open.second;
			}
			if(Item.CloseLine != std::string_view::npos) {
				const std::pair<size_t, size_t> Close = Position(Item.CloseLine, Item.CloseOffset);
				Item.CloseLine = Close.first;
				Item.CloseOffset = Close.second;
			}
		}
		// コード例と名前の構造を共有する項目の返戻
		return Items;
	}

	/**
	 * 括弧・クォートの対応を決める本文の境界の取得関数（整形仕様 8.3）
	 * １つのドキュメントの説明と各項目（概要を要素で表す形式では，説明でない要素の外の本文をブロックの要素で区切った区間も各１つ）を其々１つの本文とする
	 * 論理行の長さの和 B と項目の読取費用 Q に対し O(B + Q + 1)
	 * @param Rules 投影済の記法
	 * @param Lines 正規化の前のドキュメントの論理行列（記号除去済）
	 * @param CodeStarts 同じ本文世代の論理行毎のコード判定
	 * @return 本文の境界の論理行と行内の位置（昇順，項目へ読めないドキュメントは空）
	 * @throws std::bad_alloc 項目と境界のメモリーを確保出来ない場合
	 * @throws std::length_error 項目と境界の要素数が格納先の上限を超える場合
	 */
	std::vector<std::pair<size_t, size_t>> DocCommentReader::GetBodyStarts(
		const NotationRules &Rules,
		const std::vector<std::string> &Lines,
		const std::optional<DocReading> &CodeStarts
	) {
		std::vector<std::pair<size_t, size_t>> Starts;
		DocParamIdx ParamIdx;
		// 要素で表す形式は最上位の要素を，其の他の形式は語彙の項目を始めるタグだけを境界とする（行頭に置ける行内のタグは本文の中に書く物の為に除く）
		const bool IsXmlDoc = VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form == DocItemForm::XmlElement;
		if(const std::optional<std::vector<DocItem>> Items = ParseItems(Rules, Lines, Signature(), CodeStarts, ParamIdx); Items) {
			for(const DocItem &Item : *Items) {
				if(!IsXmlDoc && (Item.Kind == DocItemKind::Failure || Item.Kind == DocItemKind::Other)) continue;
				if(Item.Begin || Item.BeginOffset) Starts.emplace_back(Item.Begin, Item.BeginOffset);
				// 要素の閉じタグの後の要素の外の本文は，要素の内容と別の本文とする
				if(Item.CloseLine != std::string_view::npos) Starts.emplace_back(Item.CloseLine, Item.CloseOffset);
			}
		}
		std::ranges::sort(Starts);
		Starts.erase(std::ranges::unique(Starts).begin(), Starts.end());
		// 昇順の境界の返戻
		return Starts;
	}

	/**
	 * 形式が行内のタグを読まない保持範囲の種類の取得関数（整形仕様 8.4.8）
	 * ドキュメント形式の登録数 D に対し O(D + 1)
	 * @param Rules 投影済の記法
	 * @param Form ドキュメントの形式（無ければ言語の何れかの形式が読まない範囲）
	 * @return `CodeRangeKind` の和
	 */
	uint8_t DocCommentReader::GetUnreadRangesOf(const NotationRules &Rules, const std::optional<DocumentFormId> Form) {
		uint8_t Ranges = 0;
		for(const DocumentNotation &Entry : Rules.DocumentForms) if(!Form || Entry.Form == *Form) Ranges |= Entry.UnreadRanges;
		// 読まない範囲の種類の返戻
		return Ranges;
	}

	/**
	 * 形式が見出行を読むかの判定関数（整形仕様 8.4.4）
	 * ドキュメント形式の登録数 D に対し O(D + 1)
	 * @param Rules 投影済の記法
	 * @param Form ドキュメントの形式（無ければ言語の何れかの形式）
	 * @return CommonMark の ATX 見出の行を読む形式なら `true`
	 */
	bool DocCommentReader::HasHeadingsOf(const NotationRules &Rules, const std::optional<DocumentFormId> Form) {
		// 見出行を読む形式の有無の返戻
		return std::ranges::any_of(
			Rules.DocumentForms,
			[Form](const DocumentNotation &Entry) -> bool {
				// 対象の形式が見出行を読むかの返戻
				return (!Form || Entry.Form == *Form) && Entry.Heading != HeadingIndent::None;
			}
		);
	}

	/**
	 * 箇条の項目を始める記号の長さの取得関数（整形仕様 8.4.4 の CommonMark の見出行が数える，箇条の中のインデント）
	 * 番号の桁数 D に対し O(D + 1)
	 * @param Line インデントを除いた論理行
	 * @return `-`, `+`, `*` 又は９桁迄の番号と `.`, `)` の後が空白か行末の行なら記号の長さ（其の他は０）
	 */
	size_t DocCommentReader::GetListMarkSize(const std::string_view Line) {
		const size_t Digits = std::min(Line.find_first_not_of("0123456789"), Line.size());
		const std::string_view Marks = Digits ? ".)" : "-+*";
		// 記号と其の後の区切の無い論理行の返戻
		if(Digits > 9 || Digits == Line.size() || Marks.find(Line[Digits]) == std::string_view::npos) return 0;
		// 区切の空白又は行末の前の記号の長さの返戻
		return Digits + 1 == Line.size() || Line[Digits + 1] == ' ' || Line[Digits + 1] == '\t' ? Digits + 1 : 0;
	}

	/**
	 * 見出と読めない桁迄下げた論理行の判定関数（整形仕様 8.4.4 の CommonMark の ATX 見出）
	 * 見出のインデントは３桁迄で，４桁以上下げた行は段落の続き又はインデントのコード例である
	 * 桁は，元のドキュメントの全ての論理行に共通のインデントを除き，行を含む箇条の項目では其の本文の始まりから数える
	 * 行数 L，本文長 B に対し O(L + B)
	 * @param Lines ドキュメントの論理行列
	 * @param Indents 論理行毎のインデントの桁数
	 * @param GroupStarts 原文のドキュメント毎の最初の論理行（空なら１つのドキュメント）
	 * @param Code 論理行毎のコード判定
	 * 制約：`Indents.size()` = `Code.size()` = `Lines.size()`
	 * @return 見出と読めない桁迄下げた論理行なら `true` の並び
	 * @throws std::bad_alloc 標識又は箇条の項目の列のメモリーを確保出来ない場合
	 * @throws std::length_error 標識又は箇条の項目の列の要素数が格納先の上限を超える場合
	 */
	std::vector<bool> DocCommentReader::GetDeepLines(
		const std::vector<std::string> &Lines,
		const std::span<const uint32_t> Indents,
		const std::span<const size_t> GroupStarts,
		const std::vector<bool> &Code
	) {
		std::vector<bool> Result(Lines.size());
		// 行を含む箇条の項目の本文の始まりの桁（外側の項目の順）
		std::vector<size_t> Contents;
		for(size_t Begin = 0, End = 0, Group = 0; Begin < Lines.size(); Begin = End) {
			while(Group < GroupStarts.size() && GroupStarts[Group] <= Begin) ++Group;
			End = Group < GroupStarts.size() ? GroupStarts[Group] : Lines.size();
			// 元のドキュメントの空でない論理行に共通のインデント
			size_t Common = std::string_view::npos;
			for(size_t Idx = Begin; Idx < End; ++Idx) if(!Lines[Idx].empty()) Common = std::min<size_t>(Common, Indents[Idx]);
			Contents.clear();
			for(size_t Idx = Begin; Idx < End; ++Idx) {
				std::string_view Line = Lines[Idx];
				if(Line.empty() || Code[Idx]) continue;
				size_t Column = Indents[Idx] - Common;
				while(!Contents.empty() && Column < Contents.back()) Contents.pop_back();
				Result[Idx] = Column - (Contents.empty() ? 0 : Contents.back()) > 3;
				if(Result[Idx]) continue;
				// 其の行が始める箇条の項目（項目の本文が別の項目を始める物を含む）
				while(const size_t Size = GetListMarkSize(Line)) {
					Line.remove_prefix(Size);
					Column += Size;
					size_t Start = Column;
					for(; Line.starts_with(' ') || Line.starts_with('\t'); Line.remove_prefix(1)) {
						Start = Line.starts_with(' ') ? Start + 1 : Start / 4 * 4 + 4;
					}
					// 本文の無い項目と，インデントのコード例で始まる項目の本文は，記号の後の空白１つの後から始まる
					const bool IsCode = Line.empty() || Start - Column > 4;
					Contents.push_back(IsCode ? Column + 1 : Start);
					if(IsCode) break;
					Column = Start;
				}
			}
		}
		// 論理行毎の判定の返戻
		return Result;
	}

	/**
	 * 項目の解析から除くコード行の判定関数（整形仕様 4.3, 8.3, 8.4）
	 * 元のドキュメント毎の論理行を１つの記録として，正規化と同じ本文構造の判定 (`CommentNormalizer::Inspect`) で読む
	 * 統合・整合で論理行が変わる度に判定し直す
	 * 行数 L，本文長 B，コード要素名長の和 K，１記録の `Inspect` の費用 I に対し O(L + B(K + 1) + I)
	 * @param Rules 投影済の記法
	 * @param Form ドキュメントの形式（無ければ言語の何れかの形式が読まない範囲を行内のタグの照合から除く）
	 * @param Lines ドキュメントの論理行列
	 * @param Previous 共有する本文世代の構造（無ければ初回）
	 * @param GroupStarts 原文のドキュメント毎の最初の論理行（空なら１つのドキュメント）
	 * @param Indents 論理行毎の原文のインデントの桁数（正規化の後の本文では空）
	 * @return 項目の解析から除くコード行なら `true` の並び（読取を止める未閉鎖の範囲を持つドキュメントは無い）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::optional<DocReading> DocCommentReader::CodeLineStarts(
		const NotationRules &Rules,
		const std::optional<DocumentFormId> Form,
		const std::vector<std::string> &Lines,
		const CommentStructure *const Previous,
		const std::span<const size_t> GroupStarts,
		const std::span<const uint32_t> Indents
	) {
		// ドキュメント毎のコード領域の判定
		// 元のドキュメント毎に本文とコード例の範囲を判定し，別のドキュメントへ開いた儘の範囲を継がない
		// 記録の記法は形式の最初の記法とし，形式の定義で本文を読む
		const std::vector<DocumentNotation>::const_iterator Entry =
		std::ranges::find(Rules.DocumentForms, Form, &DocumentNotation::Form);
		std::vector<CommentRecord> Docs;
		const auto AddDoc = [&Rules, &Docs, Entry] -> void {
			// 空の本文の記録の追加
			Docs.push_back({{}, {CommentPlacement::Before}});
			Docs.back().Format.Rules = &Rules;
			if(Entry != Rules.DocumentForms.end()) Docs.back().Notation = Entry->Notation;
			// 終了
			return;
		};
		AddDoc();
		size_t Group = !GroupStarts.empty() && !GroupStarts.front() ? 1 : 0;
		for(size_t Idx = 0; Idx < Lines.size(); ++Idx) {
			if(Group < GroupStarts.size() && GroupStarts[Group] == Idx) {
				AddDoc();
				++Group;
			} else if(Idx) Docs.back().Text += '\n';
			Docs.back().Text += Lines[Idx];
		}
		// ドキュメントの本文として読む記録の標識
		const std::vector<bool> IsDocs(Docs.size(), true);
		const CommentStructure Structure = CommentNormalizer::Inspect(ReadOnlyCommentView(Docs, IsDocs), Previous);
		// 読取を止める未閉鎖の範囲を持つドキュメントの返戻
		for(size_t Idx = 0; Idx < Docs.size(); ++Idx) if(Structure.HasUnclosedCode(Idx)) return std::nullopt;
		// 本文のコードの範囲と論理行毎の判定
		const bool IsXmlDoc = VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form == DocItemForm::XmlElement;
		bool HasReading = false;
		for(size_t Idx = 0; Idx < Docs.size(); ++Idx) if(Structure.GetReadBody(Idx)) HasReading = true;
		DocReading Result;
		Result.UnreadRanges = GetUnreadRangesOf(Rules, Form);
		Result.HasHeadings = HasHeadingsOf(Rules, Form);
		Result.IsOpen = Structure.HasOpenCode(Docs.size() - 1);
		Result.Code.reserve(Lines.size());
		if(HasReading) {
			std::shared_ptr<std::vector<std::string>> Values = std::make_shared<std::vector<std::string>>();
			size_t FirstLine = 0;
			for(size_t Doc = 0; Doc < Docs.size(); ++Doc) {
				Result.GroupStarts.push_back(Values->size());
				const std::optional<CommentStructure::ReadBody> Reading = Structure.GetReadBody(Doc);
				const std::string_view Text = Reading ? Reading->Text : std::string_view(Docs[Doc].Text);
				const std::span<const unsigned char> Protected = Reading ? Reading->Code : Structure.GetCodeMask(Doc);
				size_t RawPos = 0, RawLine = FirstLine, RawStart = 0;
				// コード領域の位置を原文の行内位置へ対応付けるラムダ
				const auto Position = [&](const size_t At) -> std::pair<size_t, size_t> {
					// 原文の位置に依る保護範囲の照合
					const size_t Offset = Reading ? Reading->OriginalOffsets[At] - Reading->SourceOffset : At;
					while(RawPos < Offset) if(Docs[Doc].Text[RawPos++] == '\n') {
						++RawLine;
						RawStart = RawPos;
					}
					// 元の論理行と其の行内の位置の返戻
					return {RawLine, Offset - RawStart};
				};
				for(size_t Pos = 0;;) {
					const size_t End = std::min(Text.find('\n', Pos), Text.size());
					Values->emplace_back(Text.substr(Pos, End - Pos));
					Result.Protected.emplace_back(Protected.begin() + Pos, Protected.begin() + End);
					Result.Code.push_back(IsCodeLine(IsXmlDoc, Values->back(), Protected.subspan(Pos, End - Pos), Rules.CodeExamples.CodeElements));
					std::vector<std::pair<size_t, size_t>> &Positions = Result.OriginalPositions.emplace_back();
					Positions.reserve(End - Pos + 1);
					for(size_t At = Pos; At <= End; ++At) Positions.push_back(Position(At));
					// 元の綴りで改行のエスケープを持つ終端も，前の項目の範囲へ残す
					if(Reading && End < Text.size() && Reading->OriginalOffsets[End + 1] - Reading->OriginalOffsets[End] > 1) {
						Positions.back() = Position(End + 1);
					}
					if(End == Text.size()) break;
					Pos = End + 1;
				}
				FirstLine += std::ranges::count(Docs[Doc].Text, '\n') + 1;
			}
			if(Result.HasHeadings && !Indents.empty()) {
				// 展開後の論理行の始まりの在る元の論理行のインデント
				std::vector<uint32_t> &ReadingIndents = Result.Indents;
				ReadingIndents.reserve(Values->size());
				for(const std::vector<std::pair<size_t, size_t>> &Positions : Result.OriginalPositions) {
					ReadingIndents.push_back(Indents[Positions.front().first]);
				}
				Result.DeepLines = GetDeepLines(*Values, ReadingIndents, Result.GroupStarts, Result.Code);
			}
			Result.Lines = std::move(Values);
		} else {
			size_t Offset = 0, Doc = 0;
			Group = !GroupStarts.empty() && !GroupStarts.front() ? 1 : 0;
			// ドキュメントの論理行走査
			for(size_t Idx = 0; Idx < Lines.size(); ++Idx) {
				if(Group < GroupStarts.size() && GroupStarts[Group] == Idx) {
					++Doc;
					++Group;
					Offset = 0;
				}
				const std::string &Line = Lines[Idx];
				const std::span<const unsigned char> Protected = Structure.GetCodeMask(Doc);
				Result.Protected.emplace_back(Protected.begin() + Offset, Protected.begin() + Offset + Line.size());
				Result.Code.push_back(IsCodeLine(IsXmlDoc, Line, Protected.subspan(Offset, Line.size()), Rules.CodeExamples.CodeElements));
				Offset += Line.size() + 1;
			}
			if(Result.HasHeadings && !Indents.empty()) {
				Result.Indents.assign(Indents.begin(), Indents.end());
				Result.DeepLines = GetDeepLines(Lines, Indents, GroupStarts, Result.Code);
			}
		}
		// 各行のコード判定の返戻
		return Result;
	}

	/**
	 * 定義の見出を終える子の位置の取得関数（整形仕様 8.4）
	 * 初回は定義の子の数 K に対し O(K + 1)，再利用はハッシュ操作の期待値で O(1)
	 * @param Syntax 読取専用の構文
	 * @param Def 定義
	 * @param Tables 同じ構文の所属の控え
	 * @return 見出を終える最初の子の位置（無ければ子の数）
	 * @throws std::bad_alloc 控えのメモリーを確保出来ない場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	uint32_t DocCommentReader::GetHeaderEndOf(const SyntaxModel &Syntax, const NodeId Def, TargetTables &Tables) {
		// 控え済の位置の返戻
		if(
			const std::unordered_map<NodeId, uint32_t>::const_iterator Found = Tables.HeaderEnds.find(Def);
			Found != Tables.HeaderEnds.end()
		) return Found->second;
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Def);
		uint32_t End = 0;
		while(End < Children.size() && !IsHeaderEnd(Syntax, Def, Children[End])) ++End;
		Tables.HeaderEnds.emplace(Def, End);
		// 見出を終える子の位置の返戻
		return End;
	}

	/**
	 * 前置の属性の後の，見出に属さない定義の内の最後の物の取得関数（整形仕様 8.4）
	 * 前置の属性は，其の後の名前付の兄弟が前置の属性である限り続く並びと其の次の兄弟の内，見出に属さないドキュメント化対象の定義の最後の物の見出とする
	 * 同じ並びの前置の属性を１度の走査で控え，並びの各属性から並びの終わり迄を読み直さない
	 * 控えの無い前置の属性の並びの長さ R と其の各々の定義の判定費用 F に対し，ハッシュ操作の期待値で O(R + F + 1)
	 * @param Syntax 読取専用の構文
	 * @param Prefix 前置の属性
	 * @param End 親の見出を終える子の位置（親が定義でなければ０）
	 * @param Tables 同じ構文の所属の控え
	 * @return 前置の属性を見出に含む定義（無ければ無）
	 * @throws std::bad_alloc 控え又は並びのメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・控え・並びの要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	NodeId DocCommentReader::GetLeadDefOf(
		const SyntaxModel &Syntax,
		const NodeId Prefix,
		const uint32_t End,
		TargetTables &Tables
	) {
		// 控え済の定義の返戻
		if(
			const std::unordered_map<NodeId, NodeId>::const_iterator Found = Tables.LeadDefs.find(Prefix);
			Found != Tables.LeadDefs.end()
		) return Found->second;
		// 見出に属さないドキュメント化対象の定義か
		const auto IsUnheadedDef = [&Syntax, End](const NodeId Node) -> bool {
			// 見出を終えた後の定義かの返戻
			return Syntax.GetNode(Node).Idx >= End && SignatureExtractor::GetDocumentationFact(Syntax, Node).IsDocumentable;
		};
		// 控えの有る前置の属性か並びの終わり迄の前置の属性と，最後の属性の後の定義
		std::vector<NodeId> Run{Prefix};
		NodeId Def = NoNode;
		for(NodeId Next = Syntax.GetNextNamedSibling(Prefix); Next != NoNode; Next = Syntax.GetNextNamedSibling(Next)) {
			if(!SignatureExtractor::IsLeadPrefix(Syntax, Next)) {
				if(IsUnheadedDef(Next)) Def = Next;
				break;
			}
			if(
				const std::unordered_map<NodeId, NodeId>::const_iterator Found = Tables.LeadDefs.find(Next);
				Found != Tables.LeadDefs.end()
			) {
				Def = Found->second != NoNode ? Found->second : IsUnheadedDef(Next) ? Next : NoNode;
				break;
			}
			Run.push_back(Next);
		}
		// 後の属性から前へ，其の後の最後の定義を控える
		for(std::vector<NodeId>::const_reverse_iterator Up = Run.crbegin(); Up != Run.crend(); ++Up) {
			Tables.LeadDefs.emplace(*Up, Def);
			if(Def == NoNode && *Up != Prefix && IsUnheadedDef(*Up)) Def = *Up;
		}
		// 前置の属性を見出に含む定義の返戻
		return Tables.LeadDefs.at(Prefix);
	}

	/**
	 * ノードの走査で決まる所属の取得関数（整形仕様 8.1）
	 * 根から子へ辿る走査が決める所属（所属する宣言，囲む本体の所有者，定義の本体の中か，ドキュメント化対象の定義か，アンカー，見出の定義）を，ノードから控えの有る祖先迄の経路の各ノードで１度だけ求めて控える
	 * 解析出来ない構文の子孫と根に繋がらないノードは走査が訪れず，解析出来ない構文と其の子孫を囲む本体の所有者は，其の構文を囲む物とする
	 * 見出（前置の属性と本体の手前迄の子の部分木）の中のノードは最も外の定義の見出とし，見出に属さない定義の前置の属性（兄弟の装飾子等）は其の定義の見出とする
	 * 控えの無い祖先の数 D と，其の各々の定義・宣言の判定，見出を終える子・前置の属性の兄弟の照合で読むノード・辺の延数 A に対し，ハッシュ操作の期待値で O(D + A + 1)
	 * @param Syntax 読取専用の構文
	 * @param Node ノード
	 * @param Tables 同じ構文の所属の控え
	 * @return ノードの所属
	 * @throws std::bad_alloc 控え又は経路のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・控え・経路の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	const DocTargetFacts &DocCommentReader::GetFactsOf(const SyntaxModel &Syntax, const NodeId Node, TargetTables &Tables) {
		// 控え済の所属の返戻
		if(
			const std::unordered_map<NodeId, DocTargetFacts>::const_iterator Found = Tables.Facts.find(Node);
			Found != Tables.Facts.end()
		) return Found->second;
		// 控えの有る祖先（無ければ最も外の祖先）迄の経路
		std::vector<NodeId> Path;
		for(NodeId Up = Node; Up != NoNode && !Tables.Facts.contains(Up); Up = Syntax.GetParentOf(Up)) Path.push_back(Up);
		for(std::vector<NodeId>::const_reverse_iterator Down = Path.crbegin(); Down != Path.crend(); ++Down) {
			const NodeId Current = *Down, Parent = Syntax.GetParentOf(Current);
			const NodeId Scope = Parent == NoNode ? NoNode : Syntax.GetParentOf(Parent);
			const DocTargetFacts *const Outer = Parent == NoNode ? nullptr : &Tables.Facts.at(Parent);
			DocTargetFacts Own;
			if(!Outer) Own.Enclosing = Syntax.GetRoot();
			else if(Outer->IsVisited && (Syntax.Is(Parent, Role::DocHostSeq) || Syntax.Is(Parent, Role::DefBody))) {
				Own.Enclosing = Scope == NoNode ? Parent : Scope;
			} else Own.Enclosing = Outer->Enclosing;
			// 根と，子へ進む親の子だけを走査が訪れる
			Own.IsReached = Outer ? Outer->IsVisited : Current == Syntax.GetRoot();
			if(Own.IsReached) {
				const DocumentationFact Fact = SignatureExtractor::GetDocumentationFact(Syntax, Current);
				Own.IsDef = Fact.IsDocumentable;
				Own.Anchor = Fact.Anchor;
				// 解析出来ない構文の内部へは進まない
				Own.IsVisited = !Syntax.Is(Current, Role::Error);
			}
			// 本体の手前迄の子の見出への所属（見出の中のノードの子は外の定義の見出の儘）
			if(Outer && Own.IsReached && Outer->Header != NoNode) Own.Header = Outer->Header;
			else if(Outer && Own.IsReached) {
				const uint32_t End = Outer->IsDef ? GetHeaderEndOf(Syntax, Parent, Tables) : 0;
				if(Syntax.GetNode(Current).Idx < End) Own.Header = Parent;
				// 前置の属性（兄弟の装飾子等）の，見出に属さない後の定義の見出への所属替（同じ前置の属性を持つ定義は後の物を採る）
				if(Syntax.IsNamed(Current) && SignatureExtractor::IsLeadPrefix(Syntax, Current)) {
					if(const NodeId Def = GetLeadDefOf(Syntax, Current, End, Tables); Def != NoNode) Own.Header = Def;
				}
			}
			if(Own.IsVisited) {
				Own.Decl = GetDeclTargetOf(Syntax, Current, false, Outer ? Outer->Decl : NoNode);
				// ローカルの型と値として作る物の本体から先はメンバーの並びとして本体の外に戻す（整形仕様 8.1）
				// 型・名前空間・ラッパーの宣言（TypeScript の `declare global`）の本体と同じノードの定義の本体は，宣言を並べる場として定義の本体に数えない
				// 定義の見出の後の閉じのトークン（Ruby の `def ... end` の `end`）は本体の終端境界の為，其処のアンカーは本体の中の物とする
				// 本体のノードを持たないラムダの値（Kotlin, Swift の `{ x -> ... }`）の文の並びも，他のラムダの本体と同じく定義の本体とする
				if(Outer) {
					Own.IsInDefBody = !Syntax.Is(Parent, Role::ClassLike) && !IsTypeMemberSeq(Syntax, Parent) && !IsValMember(Syntax, Current) && (
						Syntax.Is(Parent, Role::DefBody) && !Syntax.Is(Scope, Role::ClassLike) && !Syntax.Is(Scope, Role::NamespaceLike) &&
						!Syntax.Is(Scope, Role::DocWrapper) || Outer->IsInDefBody ||
						Outer->IsDef && Own.Header == NoNode && Syntax.Is(Current, Role::CloserToken) ||
						Syntax.Is(Parent, Role::LambdaLiteral) && Syntax.Is(Current, Role::InnerFunctionStmts)
					);
				}
				// 未展開のトークン列から，実在する宣言の本体への所属は確定しない
				if(Syntax.GetNode(Current).Facts.TokenSpacing != TokenSpacingMode::None) Own.Enclosing = NoNode;
			}
			Tables.Facts.emplace(Current, Own);
		}
		// ノードの所属の返戻
		return Tables.Facts.at(Node);
	}

	/**
	 * 説明対象を求める所属の控えの作成関数（整形仕様 8.1）
	 * 投影が作ったドキュメント化対象の定義（整形仕様 4.2）の内，走査が訪れる定義毎に，定義自身・其のアンカーと，アンカーから最初の子である限り親へ上る祖先を其の定義の頭として１度だけ控える
	 * 定義の数 S，其の各々の所属の取得費用 F と頭の祖先の数 H の和に対し，ハッシュ操作の期待値で O(S + F + H)
	 * @param Syntax 読取専用の構文
	 * @param Sites 同じ構文のドキュメント化対象の定義
	 * @return 定義の頭を控えた所属の控え
	 * @throws std::bad_alloc 控え又は経路のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・控え・経路の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	DocCommentReader::TargetTables DocCommentReader::TablesOf(
		const SyntaxModel &Syntax,
		const std::span<const DocumentationSite> Sites
	) {
		TargetTables Tables;
		for(const DocumentationSite &Site : Sites) {
			const DocTargetFacts &Facts = GetFactsOf(Syntax, Site.Anchor, Tables);
			// 走査が訪れない定義と，構文正規化の後にドキュメント化対象でない物の読飛し
			if(!Facts.IsVisited || !Facts.IsDef) continue;
			Tables.SiteDefs.emplace(Site.Anchor, Site.Anchor);
			for(NodeId Up = Facts.Anchor; Up != NoNode; Up = Syntax.GetNode(Up).Idx ? NoNode : Syntax.GetParentOf(Up)) {
				Tables.SiteDefs.emplace(Up, Site.Anchor);
			}
		}
		// 定義の頭を控えた所属の控えの返戻
		return Tables;
	}

	/**
	 * アンカー・ラッパー・見出のノードが属する定義の取得関数（整形仕様 8.1）
	 * 見出の中のノードは最も外の定義へ，見出に属さない定義の頭（アンカーと其れを最初の子に持つラッパー）は其の定義へ属し，属する定義を持つラッパー・見出の子は，実定義の本体の境界迄同じ定義へ属する
	 * 控えの無い祖先の数 D，其の各々の所属の取得費用 F，包む宣言の判定費用 W に対し，ハッシュ操作の期待値で O(D + F + W + 1)
	 * @param Syntax 読取専用の構文
	 * @param Node ノード
	 * @param Tables 同じ構文の所属の控え（`TablesOf` で作った物）
	 * @return 属する定義（無ければ無）
	 * @throws std::bad_alloc 控え又は経路のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・控え・経路の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	NodeId DocCommentReader::GetDefOf(const SyntaxModel &Syntax, const NodeId Node, TargetTables &Tables) {
		// 親の属する定義を受け継ぐノードの経路と，其の上で属する定義の決まる祖先
		std::vector<NodeId> Path;
		NodeId Def = NoNode;
		for(NodeId Up = Node; Up != NoNode; Up = Syntax.GetParentOf(Up)) {
			if(const std::unordered_map<NodeId, NodeId>::const_iterator Found = Tables.Defs.find(Up); Found != Tables.Defs.end()) {
				Def = Found->second;
				break;
			}
			const DocTargetFacts &Facts = GetFactsOf(Syntax, Up, Tables);
			// 見出の定義と，見出に属さない定義の頭
			if(Facts.IsReached && Facts.Header != NoNode) Def = Facts.Header;
			else if(
				const std::unordered_map<NodeId, NodeId>::const_iterator Head = Tables.SiteDefs.find(Up);
				Facts.IsReached && Head != Tables.SiteDefs.end()
			) Def = Head->second;
			if(!Facts.IsReached || Def != NoNode || Syntax.GetParentOf(Up) == NoNode) {
				Tables.Defs.emplace(Up, Def);
				break;
			}
			Path.push_back(Up);
		}
		// 親の定義の見出（定義自身は見出を終える子の前迄，包む宣言と定義を含まない祖先は全ての子）の子への伝播
		for(std::vector<NodeId>::const_reverse_iterator Down = Path.crbegin(); Down != Path.crend(); ++Down) {
			const NodeId Parent = Syntax.GetParentOf(*Down);
			if(
				Def != NoNode && (
					Parent == Def ?
					Syntax.GetNode(*Down).Idx >= GetHeaderEndOf(Syntax, Def, Tables) :
					!SignatureExtractor::IsDocWrapper(Syntax, Parent) && Syntax.HasNodeWithin(Parent, Def)
				)
			) Def = NoNode;
			Tables.Defs.emplace(*Down, Def);
		}
		// 属する定義の返戻
		return Def;
	}

	/**
	 * 先行コメントとアンカーの間の無名トークンの内，正規化後の構文に残る物の数の取得関数（整形仕様 8.2，8.4）
	 * 投影が数えたトークンを，アンカーから前の兄弟（無ければ親）へ遡って読み，各ノードの前で除いたトークンを位置を動かさずに先に数える
	 * 記録した無名トークンの数 K と辿る祖先の数 D に対し平均 O(K + D + 1)
	 * @param Syntax 正規化後の構文
	 * @param Removed 移譲先毎の除いた無名トークンの数
	 * @param Anchor アンカー
	 * @param TokensBefore 原文で先行コメントとアンカーの間に在った無名トークンの数
	 * @return 原文の数から除いたトークンの数を引いた数
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	uint16_t DocCommentReader::KeptTokensBefore(
		const SyntaxModel &Syntax,
		const CommentRepository::RemovedTokenCounts &Removed,
		const NodeId Anchor,
		const uint16_t TokensBefore
	) {
		// 除いたトークンの無い構文の数の返戻
		if(Removed.empty()) return TokensBefore;
		uint16_t Remaining = TokensBefore, Taken = 0;
		for(NodeId Node = Anchor; Remaining && Node != NoNode;) {
			if(const CommentRepository::RemovedTokenCounts::const_iterator Found = Removed.find(Node); Found != Removed.end()) {
				const uint16_t Count = std::min(Found->second, Remaining);
				Remaining = static_cast<uint16_t>(Remaining - Count);
				Taken = static_cast<uint16_t>(Taken + Count);
			}
			if(!Remaining) break;
			const NodeId Prev = Syntax.GetPrevSibling(Node);
			if(Prev == NoNode) {
				Node = Syntax.GetParentOf(Node);
				continue;
			}
			if(Syntax.IsNamed(Prev)) break;
			--Remaining;
			Node = Prev;
		}
		// 構文に残るトークンの数の返戻
		return static_cast<uint16_t>(TokensBefore - Taken);
	}

	/**
	 * 先行コメントとアンカーの間の，役割を持つ無名トークンの取得関数（整形仕様 8.1，8.4）
	 * 投影は後続のトークンとラッパーを越えて後の兄弟・中の最初の子をアンカーとし，越えた無名トークンの数を記録する為，其の数の範囲を読む
	 * 記録した無名トークンの数 K と辿る祖先の数 D に対し O(K + D + 1)
	 * @param Syntax 読取専用の構文
	 * @param Anchor アンカー
	 * @param TokensBefore 原文で先行コメントとアンカーの間に在った無名トークンの数
	 * @param Kind トークンの役割
	 * @return 役割を持つトークンの内，先行コメントに最も近い物（無ければ `NoNode`）
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	NodeId DocCommentReader::GetCrossedToken(
		const SyntaxModel &Syntax,
		const NodeId Anchor,
		const uint16_t TokensBefore,
		const Role Kind
	) {
		// アンカーの前の無名トークンを，前の兄弟が無ければ親の前へ上がって数える
		uint32_t Remaining = TokensBefore;
		NodeId Found = NoNode;
		for(NodeId Node = Anchor; Remaining && Node != NoNode;) {
			const NodeId Prev = Syntax.GetPrevSibling(Node);
			if(Prev == NoNode) {
				Node = Syntax.GetParentOf(Node);
				continue;
			}
			// 名前付の兄弟の手前で数え終える
			if(Syntax.IsNamed(Prev)) break;
			if(Syntax.Is(Prev, Kind)) Found = Prev;
			--Remaining;
			Node = Prev;
		}
		// 越えた無名トークンの返戻
		return Found;
	}

	/**
	 * 前のメンバーのドキュメントが説明するメンバーの取得関数（整形仕様 8.1.2）
	 * 記録した無名トークンの数 K と辿る祖先の数 D に対し平均 O(K + D + 1)
	 * @param Syntax 正規化後の構文
	 * @param Removed 移譲先毎の除いた無名トークンの数
	 * @param Record 前のメンバーのドキュメントの記録
	 * @return 記録の前の名前付のノード（囲む本体の開きより後の最初の物なら `NoNode`）
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	NodeId DocCommentReader::GetPrevMemberOf(
		const SyntaxModel &Syntax,
		const CommentRepository::RemovedTokenCounts &Removed,
		const CommentRecord &Record
	) {
		// アンカーの後の物が説明するアンカー自身の返戻
		if(Record.Placement.Side != CommentPlacement::Before) {
			return Record.Anchor == Syntax.GetRoot() ? Syntax.GetLastNamedChild(Record.Anchor) : Record.Anchor;
		}
		uint16_t Crossed = KeptTokensBefore(Syntax, Removed, Record.Anchor, Record.Placement.TokensBefore);
		for(NodeId Node = Record.Anchor; Node != NoNode;) {
			const NodeId Prev = Syntax.GetPrevSibling(Node);
			if(Prev == NoNode) {
				Node = Syntax.GetParentOf(Node);
				continue;
			}
			// 前の名前付の兄弟の返戻
			if(Syntax.IsNamed(Prev)) return Prev;
			if(!Crossed && Syntax.Is(Prev, Role::OpeningBraceToken)) break;
			if(Crossed) --Crossed;
			Node = Prev;
		}
		// 前のメンバーの無い事の返戻
		return NoNode;
	}

	/**
	 * アンカーのドキュメントの説明対象の取得関数（整形仕様 8.1）
	 * ドキュメントを同期する定義（其のアンカー・ラッパーと見出の中のノードを含む）と，定義の本体の外で型・メンバー・最上位の宣言に所属するアンカーをドキュメントの位置とし，ラッパーは包む宣言と同じ対象とする
	 * 独立した物は後続の構文だけで決め，其の他の物は前後のトークンを囲む構文でも決める
	 * 所属の取得費用 F，宣言・ラッパー・祖先・先行の属性・型の判定で読むノード・辺の延数 A と語の照合長の和 B に対し O(F + A + B + 1)
	 * @param Syntax 読取専用の構文
	 * 制約：`Anchor` < `Syntax.NodeCount()`
	 * @param Anchor アンカー
	 * @param Kind ドキュメントの種別
	 * @param Tables 同じ構文の所属の控え
	 * @return 説明対象の宣言（ドキュメントの位置でなければ無い）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	NodeId DocCommentReader::GetDocTargetOf(
		const SyntaxModel &Syntax,
		const NodeId Anchor,
		const CommentKind Kind,
		TargetTables &Tables
	) {
		// 囲む宣言の見出又は本体として解釈しない未展開のトークン列・閉トークンと，定義・型・保護領域・ラッパーの包む値の何れでもない初期値を後続の構文とする独立した物の，所属先の無い事の返戻（整形仕様 8.1.1, 8.1.2, 8.4.8）
		if(
			Syntax.GetNode(Anchor).Facts.TokenSpacing != TokenSpacingMode::None || Syntax.Is(Anchor, Role::CloserToken) ||
			Kind == CommentKind::OwnLine && IsInitialVal(Syntax, Anchor) && !Syntax.IsAny(Anchor, {Role::ClassLike, Role::Error}) &&
			!Syntax.Is(Syntax.GetParentOf(Anchor), Role::DocWrapper) && !GetFactsOf(Syntax, Anchor, Tables).IsDef
		) return NoNode;
		// アンカーの所属する定義の取得（見出の中の物は其の所属先）
		NodeId Target = GetDefOf(Syntax, Anchor, Tables);
		if(Target == NoNode) {
			// 本体の中でもドキュメントを持てるドキュメントを同期する定義
			if(GetFactsOf(Syntax, Anchor, Tables).IsDef) Target = Anchor;
			else {
				Target = Anchor;
				// 先行する属性・前置の語の断片（宣言の部分として枝で選ぶ物を除く）の後の宣言又は宣言でない並びの先頭・宣言を包む式文（TypeScript の名前空間）の最初の項目への移動
				// 構文を確定出来ない保護領域の中へは降りない
				while(
					SignatureExtractor::IsLeadPrefix(Syntax, Target) && !IsDeclPartBranch(Syntax, Syntax.GetParentOf(Target)) ||
					!Syntax.Is(Target, Role::Error) && Syntax.Is(Target, Role::DocHostSeq) && !Syntax.Is(Target, Role::DocumentableDecl) &&
					!IsTypeMemberSeq(Syntax, Target) ||
					Syntax.Is(Target, Role::ExprStmt) && Syntax.Is(Syntax.GetNamedChild(Target, 0), Role::DocumentableDecl)
				) {
					Target =
					SignatureExtractor::IsLeadPrefix(Syntax, Target) ? Syntax.GetNextNamedSibling(Target) : Syntax.GetNamedChild(Target, 0);
				}
				// 構文を確定出来ない保護領域は，通常の文に付いた物と決めれない為に其の領域を説明対象とし，同期はしない（整形仕様 5.4, 8.1, 8.4）
				if(Target != NoNode && Syntax.Is(Target, Role::Error)) return Target;
				// 項目の無いアンカーと，定義の本体の中のローカルの型でない宣言はドキュメントの位置でない
				if(Target != NoNode && GetFactsOf(Syntax, Target, Tables).IsInDefBody && !IsTypeDecl(Syntax, Target)) Target = NoNode;
				// アンカー自身から所属する宣言
				else if(Target != NoNode) {
					const NodeId Parent = Syntax.GetParentOf(Target);
					const NodeId Decl = GetDeclTargetOf(Syntax, Target, true, Parent == NoNode ? NoNode : GetFactsOf(Syntax, Parent, Tables).Decl);
					Target = Decl;
				}
			}
		} else Target = GetHeaderTargetOf(Syntax, Target, Anchor);
		// 見出の種類に依らず，仮引数・型仮引数（並びの括弧等の無名のトークンを除き，枝の中の物は其れを囲む枝でなく仮引数自身）は其の部分を説明対象とする
		for(
			NodeId Part = Anchor, Decl = Target;
			Decl != NoNode && Part != NoNode && !Syntax.HasNodeWithin(Part, Decl);
			Part = Syntax.GetParentOf(Part)
		) {
			if(
				const NodeId Container = Syntax.GetConstructOf(Syntax.GetParentOf(Part));
				Syntax.IsNamed(Part) && (Part == Anchor || !Syntax.Is(Part, Role::PreprocBranch)) && (
					Syntax.Is(Part, Role::Param) ||
					Syntax.IsAny(Container, {Role::GenericParams, Role::ParamContainer, Role::PrimaryConstructor, Role::TypeParamList})
				)
			) Target = Part;
		}
		while(Target != NoNode) {
			const NodeId Wrapper = SignatureExtractor::GetDocWrapperOf(Syntax, Target);
			if(Wrapper == NoNode) break;
			Target = Wrapper;
		}
		// 説明対象の返戻
		return Target;
	}

	/**
	 * 確定した配置でノードが行の最初の内容から始まるかの判定関数（整形仕様 8.5）
	 * 出力に現れないノード（範囲の表の外のノードを含む）は行の途中に置かれない為に行の最初とする
	 * @param Code 変更不能なコードの出力
	 * @param Node ノード
	 * @return 出力に現れないノードか，ノードの始まりが其の行のインデントの直後なら `true`
	 */
	bool DocCommentReader::IsAtLineStart(const LaidOutCode &Code, const NodeId Node) {
		const AnchorPositionMap &Anchors = Code.GetAnchors();
		// 範囲の表の外のノードの返戻
		if(Node >= Anchors.Nodes.size()) return true;
		const NodeSpan &Span = Anchors.Nodes[Node];
		// 出力に現れないノードか，始まりが行のインデントの直後かの返戻
		return !Span.IsPlaced ||
		Span.Start == Code.GetFragments()[Span.StartFragment].Start + Code.GetFragments()[Span.StartFragment].PrefixTabs;
	}

	/**
	 * ドキュメントへ統合し得る独立コメント又は同期する既存ドキュメントかの判定関数
	 * 行コメントにすると別の記法・登録形に為る為に入力の囲みの儘とする埋込ドキュメント（整形仕様 8.5）は，記法を変える統合をしない
	 * 行の位置で処理系に読まれるエンコーディング宣言の行は，統合で行を移さない（整形仕様 2.1，5.1.2）
	 * ドキュメント形式の登録数 D に対し O(D + 1)
	 * @param Comment コメントの記録
	 * @return 埋込ドキュメントと行の位置を保つ宣言を除く独立コメント又は既存ドキュメントなら `true`
	 */
	bool DocCommentReader::IsMergeable(const CommentRecord &Comment) {
		// 説明を統合する独立コメント又は同期するドキュメントで，埋込記法でも行の位置を保つ宣言でもないかの返戻
		return !Comment.Format.HasFixedEncodingLine && (Comment.Kind == CommentKind::OwnLine || IsDoc(Comment)) &&
		CommentRepository::GetOutputNotationOf(Comment) != CommentNotation::RubyEmbeddedDocument;
	}

	/**
	 * ドキュメントの論理行の範囲の訪問関数
	 * 記録のテキスト長 L と訪問の総費用 Q に対し O(L + Q)
	 * @param Record 本文を持つドキュメントの記録
	 * @param Write 論理行の開始と長さを受け取る処理
	 * @throws std::bad_alloc 訪問先のメモリーを確保出来ない場合
	 * @throws std::length_error 訪問先の要素数が格納先の上限を超える場合
	 */
	template<class Append> void DocCommentReader::ForLogicalLines(const CommentRecord &Record, Append &&Write) {
		// 記法に従う論理行の訪問
		const std::string_view Text = Record.Text;
		const bool IsBlock = CommentRepository::IsBlockNotation(CommentRepository::GetOutputNotationOf(Record));
		bool HasLines = false;
		for(size_t Cursor = 0;;) {
			const size_t End = std::min(Text.find('\n', Cursor), Text.size());
			// ブロックの先頭の空行と最後の空行だけを除く
			if(!IsBlock || End > Cursor || HasLines && End < Text.size()) {
				Write(Cursor, End - Cursor);
				HasLines = true;
			}
			if(End == Text.size()) break;
			Cursor = End + 1;
		}
		// 終了
		return;
	}

	/**
	 * 同じ論理行の連続範囲をコピーせずに取得する関数
	 * 囲みの先頭の空行数 E に対し O(E + 1)，其の他の記法は O(1)，追加メモリー O(1)
	 * @param Record 本文を持つドキュメントの記録
	 * @return 記法に従う論理行範囲の参照（ブロックの開始・終端の空行だけを除き，本文の寿命と世代に従う）
	 */
	std::string_view DocCommentReader::GetLogicalText(const CommentRecord &Record) {
		// 共有する論理テキストの範囲の抽出
		const std::string_view Text = Record.Text;
		// 行形式又は埋込ドキュメントで論理行毎に本文を探し直さず全範囲を共有する場合の返戻
		if(!CommentRepository::IsBlockNotation(CommentRepository::GetOutputNotationOf(Record))) return Text;
		// 囲みの最初の内容と最後の空行だけで連続範囲を確定
		size_t First = 0;
		while(First < Text.size()) {
			if(Text[First] != '\n') break;
			++First;
		}
		// 内容を持たない囲みの場合の元の本文末尾の空範囲の返戻
		if(First == Text.size()) return Text.substr(First);
		// 中間の空行を含む元の本文の範囲の返戻
		return Text.substr(First, Text.size() - (Text.back() == '\n') - First);
	}

	/**
	 * 共有する本文構造からドキュメントの論理行のコード判定を取り出す関数
	 * 本文長 B，コード要素名長の和 K に対し O(B(K + 1))
	 * @param Record 最終テキストから投影したドキュメントの記録
	 * @param Protected 同じ記録の共有構造の保護マスク
	 * @return 開始・終端の空の論理行を除いたコード判定と保護範囲
	 * @throws std::bad_alloc 論理行の判定のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	DocReading DocCommentReader::DocCodeStarts(const CommentRecord &Record, const std::span<const unsigned char> Protected) {
		const std::string_view Text = Record.Text;
		const bool IsBlock = CommentRepository::IsBlockNotation(CommentRepository::GetOutputNotationOf(Record));
		const NotationRules &Rules = CommentRepository::GetRulesOf(Record);
		const bool IsXmlDoc = VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form == DocItemForm::XmlElement;
		DocReading Result;
		const std::optional<DocumentFormId> Form = Rules.GetDocFormOf(CommentRepository::GetOutputNotationOf(Record));
		Result.UnreadRanges = GetUnreadRangesOf(Rules, Form);
		Result.HasHeadings = HasHeadingsOf(Rules, Form);
		for(size_t Cursor = 0;;) {
			const size_t End = std::min(Text.find('\n', Cursor), Text.size());
			if(!IsBlock || !Result.Code.empty() || End > Cursor) {
				Result.Protected.emplace_back(Protected.begin() + Cursor, Protected.begin() + End);
				Result.Code.push_back(
					IsCodeLine(
						IsXmlDoc,
						Text.substr(Cursor, End - Cursor),
						Protected.subspan(Cursor, End - Cursor),
						Rules.CodeExamples.CodeElements
					)
				);
			}
			if(End == Text.size()) break;
			Cursor = End + 1;
		}
		if(IsBlock && Text.ends_with('\n') && !Result.Code.empty()) {
			Result.Code.pop_back();
			Result.Protected.pop_back();
		}
		// 論理行毎のコード判定の返戻
		return Result;
	}

	/**
	 * ドキュメントの対象と其の属性・区間を示すコマンドの取得関数
	 * コマンドの数 G，名前の長さ L に対し O(L log G)
	 * @param Rules 投影済の記法
	 * @param Name 記号を除いたコマンドの名前
	 * @return 一致する定義（無ければ無効値）
	 */
	const DocAttributeCommand *DocCommentReader::FindAttributeCommand(const NotationRules &Rules, const std::string_view Name) {
		// 名前の文字コード順の表の探索
		const std::span<const DocAttributeCommand>::iterator Found =
		std::ranges::lower_bound(Rules.DocAttributeCommands, Name, {}, &DocAttributeCommand::Name);
		// 名前の一致する定義の返戻
		return Found != Rules.DocAttributeCommands.end() && Found->Name == Name ? &*Found : nullptr;
	}

	/**
	 * ドキュメントの対象と其の属性・区間を示すコマンドだけの論理行かの判定関数（形式で説明の本文を作らない行，整形仕様 8.4.6）
	 * 論理行の長さ N，コマンドの数 G に対し O(N log G)
	 * @param Rules 投影済の記法
	 * @param Line 記号除去済の論理行
	 * @return タグを始める字とコマンドの名前・オプション・引数だけの論理行なら `true`
	 */
	bool DocCommentReader::IsAttributeCommandLine(const NotationRules &Rules, const std::string_view Line) {
		// 最初の空白でない字の位置
		const size_t First = Line.find_first_not_of(" \t\r");
		// 空白だけの論理行の返戻
		if(First == std::string_view::npos) return false;
		// 前後の空白を除いた本文
		const std::string_view Body = Line.substr(First, Line.find_last_not_of(" \t\r") + 1 - First);
		// タグを始める字の無い論理行の返戻
		if(Rules.CodeExamples.TagMarks.find(Body[0]) == std::string_view::npos) return false;
		// 名前（英数字の並び，又は記号１字）の終わり
		const size_t End = std::min(std::max<size_t>(Body.find_first_not_of(TagNameChars, 1), 2), Body.size());
		const DocAttributeCommand *const Command = FindAttributeCommand(Rules, Body.substr(1, End - 1));
		// 他の論理行の返戻
		if(!Command) return false;
		// オプションと引数の読飛し
		std::string_view Rest = Body.substr(End);
		SkipBracketed('{', '}', Rest);
		for(size_t Idx = 0; Idx < Command->ArgumentWords && !Rest.empty(); ++Idx) {
			SkipSpace(Rest);
			Rest.remove_prefix(TokenLen(Rest));
		}
		// 残る本文の無い事の返戻
		return Rest.empty();
	}

	/**
	 * ドキュメントの概要の有無の判定関数
	 * 項目数 M，概要の連結後の長さ B，関数名の長さ N に対し XML は O(M)，其の他は O(M + B + N)
	 * @param Rules 投影済の記法
	 * @param Lines ドキュメントの論理行列（記号除去済）
	 * 制約：各項目は 0 ≤ `Begin` ≤ `End` ≤ `Lines.size()`
	 * @param Items ドキュメントの項目
	 * @param Name 関数名（godoc の書出の名前は概要に数えない）
	 * @return 概要の本文（先頭の地の文，XML のドキュメントの `<summary>`，`@brief` 等のタグの後）が有れば `true`
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	bool DocCommentReader::HasSummary(
		const NotationRules &Rules,
		const std::vector<std::string> &Lines,
		const std::vector<DocItem> &Items,
		const std::string_view Name
	) {
		// 概要の語彙の照合
		const DocVocabularyEntry &Summary = VocabularyOf(Rules.Vocabulary, DocDescription::Summary);
		const bool HasTag = VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form == DocItemForm::Tag;
		// XML の概要も項目の内容の判定を共有し，属性付・自己終了の外側のタグを説明に数えない
		if(Summary.Form == DocItemForm::XmlElement) {
			// 解析済の概要の内容が在る事の返戻
			for(const DocItem &Item : Items) if(Item.Kind == DocItemKind::Summary && Item.HasXmlDescription) return true;
			// 概要の本文が無い事の返戻
			return false;
		}
		// タグの概要は，連結した空白を除く本文の有無だけを参照する
		if(Summary.Policy != DocStylePolicy::NameSummary) {
			for(const DocItem &Item : Items) {
				if(Item.Kind != DocItemKind::Summary) continue;
				const DocItem &Reading = Item.ReadingItem ? *Item.ReadingItem : Item;
				const std::vector<std::string> &Text = Item.ReadingLines ? *Item.ReadingLines : Lines;
				for(size_t Idx = Reading.Begin; Idx < std::min(Reading.End, Reading.HeadingLine); ++Idx) {
					std::string_view Line = GetLineOf(Reading, Text, Idx);
					if(Idx == Reading.Begin && HasTag) ConsumeDocItemTag(Rules, DocDescription::Summary, Line);
					// 概要の本文が在る事の返戻（ドキュメントの対象と其の属性・区間を示すコマンドだけの行は本文に数えない）
					if(Line.find_first_not_of(" \t") != std::string_view::npos && !IsAttributeCommandLine(Rules, Line)) return true;
				}
			}
			// 概要の本文が無い事の返戻
			return false;
		}
		// godoc の書出は連結した範囲を照合する
		std::string Text;
		for(const DocItem &Item : Items) {
			if(Item.Kind != DocItemKind::Summary) continue;
			for(size_t Idx = Item.Begin; Idx < Item.End; ++Idx) {
				std::string_view Line = GetLineOf(Item, Lines, Idx);
				// 概要のタグの語の除去
				if(Idx == Item.Begin && VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form == DocItemForm::Tag) {
					ConsumeDocItemTag(Rules, DocDescription::Summary, Line);
				}
				Text.append(Line).push_back(' ');
			}
		}
		std::string_view View = Text;
		SkipSpace(View);
		// godoc の書出の名前の除去
		if(
			VocabularyOf(Rules.Vocabulary, DocDescription::Summary).Policy == DocStylePolicy::NameSummary && !Name.empty() &&
			View.starts_with(Name) &&
			(View.size() == Name.size() || !std::isalnum(static_cast<unsigned char>(View[Name.size()])) && View[Name.size()] != '_')
		) View.remove_prefix(Name.size());
		// 本文の有無の返戻
		return View.find_first_not_of(" \t") != std::string_view::npos;
	}

	/**
	 * 記録毎のドキュメントの説明対象の取得関数（整形仕様 8.1）
	 * ドキュメントと認識する記録は記法と，移譲済のアンカーの宣言への所属の双方から決め（配置先の行では決めない），ラッパーは包む宣言と同じ対象とする
	 * 配置のドキュメントの判定と静的解析が同じ規則を用いる
	 * 記録数 C，`GetDocTargetOf` と所属の取得の費用 A，出力記法の判定費用 B，開きとの比較で遡るトークン・祖先の延数 W に対し平均 O(C + A + B + W)
	 * @param Syntax 読取専用の構文
	 * @param Comments アンカーのノード毎のコメント
	 * @param SharedTables 同じ構文の同期が共有する所属の控え（無ければ作り，指定が無ければ此の呼出だけで使う）
	 * @return 記録毎の説明対象（ドキュメントと認識しない記録は無い）
	 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	std::vector<NodeId> DocCommentReader::GetDocTargets(
		const SyntaxModel &Syntax,
		const CommentRepository &Comments,
		std::optional<DocTargetTables> *const SharedTables
	) {
		// 説明対象を求める所属の控え（ドキュメントの記法の記録が有る時に初めて作る）
		std::optional<TargetTables> LocalTables;
		std::optional<TargetTables> &Tables = SharedTables ? *SharedTables : LocalTables;
		// 共有済のアンカーのインデックスで記録を取り出し，同じアンカーの説明対象を，独立した物と其の他の物で１度ずつ求める
		const std::span<const CommentRecord> Records = Comments.GetRecords();
		const NotationRules &Rules = Syntax.GetRules().Notation;
		std::vector<NodeId> Targets(Records.size(), NoNode);
		for(const auto &[Anchor, Indices] : Comments.AnchorIdx) {
			std::array<std::optional<NodeId>, 2> Found;
			for(const size_t Idx : Indices) {
				const CommentRecord &Record = Records[Idx];
				if(
					Record.Placement.Side == CommentPlacement::Inside ||
					Record.Placement.Side != CommentPlacement::Before && !Rules.IsInnerDoc(Record.Notation) || Record.IsEmbeddedEdge ||
					Record.Format.HasFixedEncodingLine || !Rules.GetDocFormOf(CommentRepository::GetOutputNotationOf(Record)) ||
					Record.Kind != CommentKind::OwnLine && !IsDoc(Record)
				) continue;
				if(!Tables) Tables = TablesOf(Syntax, Comments.GetDocumentationSites());
				if(Rules.IsInnerDoc(Record.Notation)) Targets[Idx] = GetFactsOf(Syntax, Anchor, *Tables).Enclosing;
				else {
					const uint16_t Kept = KeptTokensBefore(Syntax, Comments.RemovedTokens, Anchor, Record.Placement.TokensBefore);
					// 代入の記号の前の独立した物は，後続のトークンである記号の所属に従う（整形仕様 8.1.1，8.1.2）
					if(
						const NodeId Assignment =
						Record.Kind == CommentKind::OwnLine ? GetCrossedToken(Syntax, Anchor, Kept, Role::AssignmentToken) : NoNode;
						Assignment != NoNode
					) Targets[Idx] = GetDocTargetOf(Syntax, Assignment, Record.Kind, *Tables);
					// 波括弧の開きの前の物の所属は，開きの中のアンカーの所属と異なる
					else if(GetCrossedToken(Syntax, Anchor, Kept, Role::OpeningBraceToken) == NoNode) {
						std::optional<NodeId> &Target = Found[Record.Kind == CommentKind::OwnLine];
						if(!Target) Target = GetDocTargetOf(Syntax, Anchor, Record.Kind, *Tables);
						Targets[Idx] = *Target;
					}
				}
			}
		}
		// 記録毎の説明対象の返戻
		return Targets;
	}

	/**
	 * 所属確定済の説明を関数の定義へ対応付ける取得関数
	 * 説明対象のラッパーを所属の控えの定義へ対応付け，同じ控えで所属を求める
	 * 記録数 C，所属の取得費用 F に対し O(C + F)
	 * @param Syntax 読取専用の構文
	 * @param Comments 同じ構文の所属を確定済のコメント
	 * 制約：説明対象の数は記録数と同じ
	 * @return 記録毎の所属する関数の定義（関数を説明しない記録は無い）
	 * @throws FormatLimitExceeded 記法の定義が無い場合
	 * @throws std::bad_alloc 必要な記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	std::vector<NodeId> DocCommentReader::GetDocDefinitionTargets(const SyntaxModel &Syntax, const CommentRepository &Comments) {
		// 此の呼出の所属の控え（説明対象が有る時に初めて作り，記録を読む工程は共有の控えを変えない）と定義への対応
		std::optional<TargetTables> Tables;
		const std::span<const NodeId> Recognized = Comments.GetDocTargets();
		std::vector<NodeId> Targets(Comments.GetRecords().size(), NoNode);
		for(const auto &[Anchor, Indices] : Comments.AnchorIdx) for(const size_t Idx : Indices) {
			if(Recognized[Idx] == NoNode) continue;
			if(!Tables) Tables = TablesOf(Syntax, Comments.GetDocumentationSites());
			const NodeId Target = Recognized[Idx];
			// 宣言の部分は囲む関数の説明でなく，定義自身と其れを包む宣言だけを関数へ対応付ける
			const NodeId Def = GetFactsOf(Syntax, Target, *Tables).IsDef ?
			Target :
			SignatureExtractor::IsDocWrapper(Syntax, Target) ? GetDefOf(Syntax, Target, *Tables) : NoNode;
			Targets[Idx] = Def;
		}
		// 関数の定義への対応の返戻
		return Targets;
	}

	/**
	 * 確定した配置でドキュメントとして置く記録毎の位置の取得関数（整形仕様 8.5）
	 * 独立行のドキュメントは，置く位置（内側のドキュメントはアンカー，其の他は前置の属性を含む説明対象の頭）が出力の行の最初の内容から始まる時だけドキュメントとし，其の位置を配置の段へ渡す
	 * 行幅で分けた宣言の後の宣言の宣言子に付く物は，其の宣言子を置く位置とする（整形仕様 8.2）
	 * 説明対象の前の文中のドキュメントは，独立した行へ出る時に独立行の物と同じ位置（其の位置が行の最初の内容でなければアンカー）へ置く
	 * 説明対象の本体を畳み本体の中に行を持てない内側のドキュメントは，説明対象の頭を置く位置とする（記法は所属確定の段が外側へ揃える）
	 * 畳んだ本体のメンバー等の前に独立行を持てない物は通常コメントとする
	 * 行末のドキュメント（前のメンバーの物を除く）は，アンカーの行の終わりへ出て説明対象より後に為る時（アンカーが行の途中から始まる時）は，保護領域を説明対象とする物を除いて通常コメントとする（整形仕様 8.1.1, 8.4.8, 8.5.3）
	 * 記録数 C と，前置の属性の頭を求める時に読む名前付・未命名の先行兄弟の延数 A に対し O(C + A)
	 * @param Syntax 読取専用の正規化後の構文
	 * @param Code 変更不能なコードの出力
	 * @param Records 記録の並び
	 * 制約：`Targets.size() = Records.size()`, `Targets` は `Syntax` に対する `GetDocTargets` の結果
	 * @param Targets 記録毎のドキュメントの説明対象（`GetDocTargets` の結果）
	 * @return 記録毎のドキュメントとして置く位置（独立行の物と説明対象の前の文中の物は独立した行を置くノード，其の他は説明対象，ドキュメントとして置かない記録は無い）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	std::vector<NodeId> DocCommentReader::PlacedTargets(
		const SyntaxModel &Syntax,
		const LaidOutCode &Code,
		const std::span<const CommentRecord> Records,
		std::vector<NodeId> Targets
	) {
		const AnchorPositionMap &Anchors = Code.GetAnchors();
		// 独立した行へ置くドキュメントの位置と，其処が行の最初の内容でない独立行の物の除外
		for(size_t Idx = 0; Idx < Targets.size(); ++Idx) {
			const CommentRecord &Record = Records[Idx];
			const NotationRules &Rules = CommentRepository::GetRulesOf(Record);
			const bool IsInline = Record.Kind == CommentKind::Inline && Record.Placement.Side == CommentPlacement::Before;
			if(
				Targets[Idx] != NoNode && Record.Kind == CommentKind::Trailing && Record.Placement.Side == CommentPlacement::Before &&
				!Syntax.Is(Targets[Idx], Role::Error) && !Rules.IsInnerDoc(Record.Notation) && !CommentRepository::IsMemberDoc(Rules, Record) &&
				!IsAtLineStart(Code, Record.Anchor)
			) Targets[Idx] = NoNode;
			if(Targets[Idx] == NoNode || Record.Kind != CommentKind::OwnLine && !IsInline) continue;
			NodeId Lead =
			Rules.IsInnerDoc(Record.Notation) ? Record.Anchor : SignatureExtractor::GetDocLeadOf(Syntax, Targets[Idx], Record.Anchor);
			// 畳んだ本体の中の内側のドキュメントは，其の本体を持つ説明対象の頭（外側のドキュメントの位置）へ置く
			if(Lead == Record.Anchor && !IsAtLineStart(Code, Lead) && Syntax.GetParentOf(Syntax.GetParentOf(Lead)) == Targets[Idx]) {
				Lead = SignatureExtractor::GetDocLeadOf(Syntax, Targets[Idx], Record.Anchor);
			}
			// 行幅で分けた宣言の後の宣言の宣言子に付く物は，其の宣言子の在る行の前へ置く（整形仕様 8.2）
			if(
				!Anchors.DeclRows.GetRowsOf(Targets[Idx]).empty() &&
				Anchors.Nodes[Record.Anchor].StartFragment > Anchors.Nodes[Lead].StartFragment
			) Targets[Idx] = Record.Anchor;
			else if(IsAtLineStart(Code, Lead)) Targets[Idx] = Lead;
			else Targets[Idx] = IsInline ? Record.Anchor : NoNode;
		}
		// 記録毎のドキュメントとして置く位置の返戻
		return Targets;
	}
} // namespace Core
