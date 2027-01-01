#include "CommentRepository.hpp"
#include "CommentFormat.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include "../Profile/ReadingRules.hpp"
#include "../Util/CharClass.hpp"
#include "../Util/CommentNormalizer.hpp"
#include "../Util/FormatLimitExceeded.hpp"
#include "../Util/LayoutTypes.hpp"
#include "../Util/LineSplice.hpp"
#include "../Util/ParseAdapter.hpp"
#include "../Util/StableOrder.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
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

namespace Core {
	/**
	 * 囲みの記法かの判定関数
	 * @param Notation 記法
	 * @return 終端記号で閉じる囲みの記法なら `true`
	 */
	bool CommentRepository::IsBlockNotation(const CommentNotation Notation) {
		// 囲みの記法かの返戻
		return Notation == CommentNotation::Block || Notation == CommentNotation::DoubleStarBlock ||
		Notation == CommentNotation::StarBangBlock || Notation == CommentNotation::GoLineBlock ||
		Notation == CommentNotation::ErbCommentTag || Notation == CommentNotation::HtmlBlock;
	}

	/**
	 * 囲みの開始記号と終端記号の内側の取得関数（整形仕様 5.3，8.5）
	 * ドキュメントの囲みでは，空白の後で終端記号に密着する単独の `*` も終端記号の字として読み，本文に含めない
	 * 終端の前の区切空白のバイト数 N に対し O(N + 1)
	 * @param Notation 囲みの記法
	 * @param Text 開始記号で始まり終端記号で終わるコメントのテキスト
	 * @return 記号の内側のテキスト
	 */
	std::string_view CommentRepository::GetBlockInterior(const CommentNotation Notation, const std::string_view Text) {
		// 開始記号と終端記号の除去
		const size_t Opener = GetOpenerOf(Notation).size();
		const std::string_view Interior = Text.substr(Opener, Text.size() - Opener - GetCloserOf(Notation).size());
		// 終端が `*/` だけの記法と，`*` で終わらない内側の返戻
		if(Notation != CommentNotation::DoubleStarBlock && Notation != CommentNotation::StarBangBlock || !Interior.ends_with('*')) {
			return Interior;
		}
		const std::string_view Rest = Interior.substr(0, Interior.size() - 1);
		// 空白の後の `**/` を終端記号として除いた内側と，本文の `*` を保つ内側の返戻
		return Rest.ends_with('\n') || TrimTrailingSeparator(Rest).size() < Rest.size() ? Rest : Interior;
	}

	/**
	 * 全ての論理行が空白と区切子だけから成るかの判定関数（整形仕様 8.3.2）
	 * 本文のバイト数 N に対し O(N + 1)
	 * @param Text コメントの本文
	 * @return 正規化で本文が空に為れば `true`
	 */
	static bool IsBlankBody(const std::string_view Text) {
		for(size_t Begin = 0; Begin < Text.size();) {
			const size_t End = std::min(Text.find('\n', Begin), Text.size());
			// 本文の在る論理行の返戻
			if(!CommentNormalizer::IsSeparatorsOnly(Text.substr(Begin, End - Begin))) return false;
			Begin = End + 1;
		}
		// 全ての論理行が空白と区切子だけから成る事の返戻
		return true;
	}

	/**
	 * 本文の無い囲みかの判定関数（整形仕様 8.3，8.6）
	 * テキストの長さ N に対し O(N)
	 * @param Notation テキストの記法
	 * @param Text コメントのテキスト
	 * @return 囲みの記法で，正規化で本文が空に為れば `true`
	 */
	bool CommentRepository::IsEmptyBlock(const CommentNotation Notation, const std::string_view Text) {
		// 囲みでない記法の返戻
		if(!IsBlockNotation(Notation)) return false;
		// 正規化で本文が空に為るかの返戻
		return Text.size() <= GetOpenerOf(Notation).size() + GetCloserOf(Notation).size() ||
		IsBlankBody(GetBlockInterior(Notation, Text));
	}

	/**
	 * 複数の論理行を論理行毎に閉じた囲みの並びで合成する記録かの判定関数（整形仕様 8.5）
	 * 改行を持たず並びに分けれる文中の囲みと，一般の囲みの行末の物・改行を持たない物が当たる（其の他の囲みは継続行の `*` を持つ１つの囲み）
	 * O(1)
	 * @param Record コメントの記録
	 * @param Notation 合成する記法
	 * @return 閉じた囲みの並びにする囲みの記録なら `true`
	 */
	bool CommentRepository::IsClosedBlockRun(const CommentRecord &Record, const CommentNotation Notation) {
		// 種別と記法と改行の条件の返戻
		return IsBlockNotation(Notation) && (
			Record.Kind == CommentKind::Inline ?
			!Record.Format.ShouldSeparateLogicalLines && !Record.Format.ShouldShareEnclosure :
			Notation == CommentNotation::Block && (Record.Kind == CommentKind::Trailing || !Record.Format.ShouldSeparateLogicalLines)
		);
	}

	/**
	 * 記録の記法の定義の取得関数
	 * @param Record 記法の定義を記録したコメントの記録
	 * @return 共有する言語の記法の定義
	 * @throws FormatLimitExceeded 記法の定義を記録して居ない場合（フォーマッターの不具合）
	 */
	const NotationRules &CommentRepository::GetRulesOf(const CommentRecord &Record) {
		// 記法の定義の有無の確認
		// 記法の定義を持たない記録はフォーマッターの不具合とする
		if(!Record.Format.Rules) throw FormatLimitExceeded("a comment record has no notation rules", FailureReason::FormatterDefect);
		// 記法の定義の返戻
		return *Record.Format.Rules;
	}

	/**
	 * 前の区切空白を除いたテキストの取得関数（整形仕様 8.5）
	 * 半角スペース・全角スペース・タブの有無・個数・混在に依らず，行頭の空白の並びを区切空白とする
	 * 先頭の区切空白のバイト数 N に対し O(N + 1)
	 * @param Line 記号の後のテキスト
	 * @return 行頭の半角スペース・全角スペース・タブを除いたテキスト
	 */
	std::string_view CommentRepository::TrimLeadingSeparator(std::string_view Line) {
		// 全角スペースのテキスト
		constexpr std::string_view WideSpace = "\u3000";
		while(true) {
			if(Line.starts_with(' ') || Line.starts_with('\t')) Line.remove_prefix(1);
			else if(Line.starts_with(WideSpace)) Line.remove_prefix(WideSpace.size());
			// 区切空白を除いたテキストの返戻
			else return Line;
		}
	}

	/**
	 * 後の区切空白を除いたテキストの取得関数（整形仕様 8.5）
	 * 半角スペース・全角スペース・タブの有無・個数・混在に依らず，行末の空白の並びを区切空白とする
	 * 末尾の区切空白のバイト数 N に対し O(N + 1)
	 * @param Line 終端記号の前のテキスト
	 * @return 行末の半角スペース・全角スペース・タブを除いたテキスト
	 */
	std::string_view CommentRepository::TrimTrailingSeparator(std::string_view Line) {
		// 全角スペースのテキスト
		constexpr std::string_view WideSpace = "\u3000";
		while(true) {
			if(Line.ends_with(' ') || Line.ends_with('\t')) Line.remove_suffix(1);
			else if(Line.ends_with(WideSpace)) Line.remove_suffix(WideSpace.size());
			// 後置の区切空白を除いたテキストの返戻
			else return Line;
		}
	}

	/**
	 * 記法の開始記号の取得関数（整形仕様 4.2）
	 * @param Notation 記法
	 * @return 開始記号
	 */
	std::string_view CommentRepository::GetOpenerOf(const CommentNotation Notation) {
		// コメント記法毎の開始記号の選択
		switch(Notation) {
		case CommentNotation::SlashLine:
			// 一般の行コメントの記号の返戻
			return "//";
		case CommentNotation::TripleSlashLine:
			// ３個のスラッシュの記号の返戻
			return "///";
		case CommentNotation::SlashBangLine:
			// `//!` の記号の返戻
			return "//!";
		case CommentNotation::HashLine:
			// `#` の記号の返戻
			return "#";
		case CommentNotation::HashBangLine:
			// シバンの記号の返戻
			return "#!";
		case CommentNotation::Block:
			// 一般の囲みの記号の返戻
			return "/*";
		case CommentNotation::DoubleStarBlock:
			// ドキュメントの囲みの記号の返戻
			return "/**";
		case CommentNotation::StarBangBlock:
			// `/*!` の記号の返戻
			return "/*!";
		case CommentNotation::RubyEmbeddedDocument:
			// 埋込ドキュメントの記号の返戻
			return "=begin";
		case CommentNotation::ErbCommentTag:
			// テンプレートのコメントタグの記号の返戻
			return "<%#";
		case CommentNotation::HtmlBlock:
		case CommentNotation::HtmlOpenLine:
			// HTML のコメントと HTML 風コメントの開きの記号の返戻
			return "<!--";
		case CommentNotation::HtmlCloseLine:
			// HTML 風コメントの閉じの記号の返戻
			return "-->";
		case CommentNotation::GoBuildLine:
			// ビルド制約の記号の返戻
			return "//go:build";
		case CommentNotation::GoDebugLine:
			// 実行時の設定の記号の返戻
			return "//go:debug";
		case CommentNotation::GoEmbedLine:
			// 埋込リソースの記号の返戻
			return "//go:embed";
		case CommentNotation::GoFixLine:
			// 書換の指示の記号の返戻
			return "//go:fix";
		case CommentNotation::GoGenerateLine:
			// 生成命令の記号の返戻
			return "//go:generate";
		case CommentNotation::GoLinknameLine:
			// リンク名の記号の返戻
			return "//go:linkname";
		case CommentNotation::GoNoescapeLine:
			// エスケープ解析の指示の記号の返戻
			return "//go:noescape";
		case CommentNotation::GoNoinlineLine:
			// インライン化禁止の記号の返戻
			return "//go:noinline";
		case CommentNotation::GoNoraceLine:
			// 競合検出の除外の記号の返戻
			return "//go:norace";
		case CommentNotation::GoNosplitLine:
			// スタックの分割チェックの除外の記号の返戻
			return "//go:nosplit";
		case CommentNotation::GoUintptrescapesLine:
			// 整数の指す先のエスケープの記号の返戻
			return "//go:uintptrescapes";
		case CommentNotation::GoWasmexportLine:
			// WebAssembly のエクスポートの記号の返戻
			return "//go:wasmexport";
		case CommentNotation::GoWasmimportLine:
			// WebAssembly のインポートの記号の返戻
			return "//go:wasmimport";
		case CommentNotation::GoLineLine:
			// 行の位置の指示の記号の返戻
			return "//line";
		case CommentNotation::GoLineBlock:
			// 囲みの位置の指示の記号の返戻
			return "/*line";
		case CommentNotation::CgoExportLine:
			// エクスポートのディレクティブの記号の返戻
			return "//export";
		case CommentNotation::GccgoExternLine:
			break;
		}
		// 外部名の指示の記号の返戻
		return "//extern";
	}

	/**
	 * 記法の終端記号の取得関数（整形仕様 4.2）
	 * @param Notation 記法
	 * @return 終端記号（行末迄を本文とする記法は空）
	 */
	std::string_view CommentRepository::GetCloserOf(const CommentNotation Notation) {
		// 埋込ドキュメントの行頭の終端記号の返戻
		if(Notation == CommentNotation::RubyEmbeddedDocument) return "=end";
		// テンプレートのコメントタグの終了の区切の返戻
		if(Notation == CommentNotation::ErbCommentTag) return "%>";
		// HTML のコメントの終端記号の返戻
		if(Notation == CommentNotation::HtmlBlock) return "-->";
		// 囲みの終端記号と，行の記法の空の返戻
		return IsBlockNotation(Notation) ? "*/" : "";
	}

	/**
	 * 終端記号を含み，コメントを閉じない本文の綴りの取得関数（整形仕様 4.2，5.2）
	 * 標準ライブラリーの ERB は，タグの中の `%%>` を終了の区切としない（最初の `%>` で閉じる読みのコメントタグは，本文に此の綴りを持たない）
	 * @param Notation 記法
	 * @return コメントを閉じない綴り（無い記法は空）
	 */
	std::string_view CommentRepository::GetEscapedCloserOf(const CommentNotation Notation) {
		// テンプレートのコメントタグの綴りと，其の他の記法の空の返戻
		return Notation == CommentNotation::ErbCommentTag ? "%%>" : "";
	}

	/**
	 * 実行時設定の組の並びの取得関数（整形仕様 5.1，組の名前で書くエンコーディング宣言を読む）
	 * 処理系と同じく，囲みのマーカーが在れば其の中の区切った組を，無ければ注記全体を１つの組として読み，全体が組に為らない注記は組の並びとしない
	 * 名前は空白・引用符・区切で終え，値は値を囲む引用符の内側か，引用符・組の区切・空白の前迄とする
	 * コメントの長さ L に対し O(L)
	 * @param Forms 行コメントの登録形の判定条件
	 * @param Text コメント全文
	 * @param MarkerAt 開始記号を除いた本文の囲みの開始位置（無ければ探し，`std::string_view::npos` なら囲無）
	 * @return 組の並び（組として読めない注記と実行時設定を持たない言語は無）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::optional<std::vector<MagicCommentPair>> CommentRepository::MagicCommentPairsOf(
		const RegisteredLineForms &Forms,
		std::string_view Text,
		const std::optional<size_t> MarkerAt
	) {
		// 組の区切と引用符を定めない（実行時設定を持たない）言語の返戻
		if(Forms.MagicCommentSeparators.empty() || Forms.MagicCommentQuotes.empty()) return std::nullopt;
		Text.remove_prefix(std::min(GetOpenerOf(CommentNotation::HashLine).size(), Text.size()));
		// 囲みのマーカーの内側への組の並びの限定
		const std::string_view Marker = Forms.MagicCommentMarker;
		const size_t Open = MarkerAt ? *MarkerAt : Text.find(Marker);
		const bool IsModeline = Open != std::string_view::npos;
		if(IsModeline) {
			const size_t Close = Text.find(Marker, Open + Marker.size());
			// 閉じのマーカーの無い囲みの返戻
			if(Close == std::string_view::npos) return std::nullopt;
			Text = Text.substr(Open + Marker.size(), Close - Open - Marker.size());
		}
		const std::string_view Quotes = Forms.MagicCommentQuotes, Separators = Forms.MagicCommentSeparators;
		const std::string_view Delimiters = Forms.MagicCommentDelimiters, Joiners = Forms.MagicCommentNameJoiners;
		// 名前を終える字か
		const auto IsNameEnd = [&](const unsigned char Char) -> bool {
			// 空白・引用符・区切かの返戻
			return std::isspace(Char) || Quotes.find(Char) != std::string_view::npos || Separators.find(Char) != std::string_view::npos ||
			Delimiters.find(Char) != std::string_view::npos;
		};
		std::vector<MagicCommentPair> Pairs;
		size_t Pos = 0;
		// 空白の読飛し
		const auto SkipSpaces = [&Text, &Pos] -> void {
			// 組の間の空白の読飛し
			while(Pos < Text.size() && std::isspace(static_cast<unsigned char>(Text[Pos]))) ++Pos;
			// 終了
			return;
		};
		// 設定名と値の組の読取
		while(Pos < Text.size()) {
			while(Pos < Text.size() && IsNameEnd(Text[Pos])) ++Pos;
			const size_t NameStart = Pos;
			while(Pos < Text.size() && !IsNameEnd(Text[Pos])) ++Pos;
			const size_t NameEnd = Pos;
			SkipSpaces();
			if(Pos == Text.size()) break;
			if(Separators.find(Text[Pos]) == std::string_view::npos) {
				// 注記全体が組に為らない事の返戻
				if(!IsModeline) return std::nullopt;
				continue;
			}
			++Pos;
			SkipSpaces();
			if(Pos == Text.size()) break;
			// 引用符の有無に応じた値の範囲の取得
			const std::string_view Val = [&] -> std::string_view {
				// 引用符の有無に応じた値の範囲の返戻
				if(Text[Pos] == Quotes.front()) {
					// 引用符の内側（バックスラッシュの次の字を値に含める）
					const size_t ValStart = ++Pos;
					while(Pos < Text.size() && Text[Pos] != Quotes.front()) Pos += Text[Pos] == '\\' ? 2 : 1;
					Pos = std::min(Pos, Text.size());
					const std::string_view Value = Text.substr(ValStart, Pos - ValStart);
					if(Pos < Text.size()) ++Pos;
					// 読取位置を進める前に確定した範囲の返戻
					return Value;
				} else {
					const size_t ValStart = Pos;
					while(
						Pos < Text.size() && Text[Pos] != Quotes.front() && Delimiters.find(Text[Pos]) == std::string_view::npos &&
						!std::isspace(static_cast<unsigned char>(Text[Pos]))
					) ++Pos;
					// 引用符の無い値の範囲の返戻
					return Text.substr(ValStart, Pos - ValStart);
				}
			}();
			if(IsModeline) {
				while(
					Pos < Text.size() &&
					(Delimiters.find(Text[Pos]) != std::string_view::npos || std::isspace(static_cast<unsigned char>(Text[Pos])))
				) ++Pos;
			} else {
				SkipSpaces();
				// 組の後に続く字を持つ注記の返戻
				if(Pos < Text.size()) return std::nullopt;
			}
			// 大小文字と連結の字を揃えた名前
			std::string Name(Text.substr(NameStart, NameEnd - NameStart));
			ToLowerAscii(Name);
			for(char &Char : Name) if(Joiners.find(Char) != std::string_view::npos) Char = Joiners.back();
			Pairs.push_back({std::move(Name), Val});
		}
		// 組の並びの返戻
		return Pairs;
	}

	/**
	 * エンコーディング宣言の開始位置の取得関数（整形仕様 5.1）
	 * 登録語と区切と名前を処理系毎の登録定義（登録語の大小文字，区切の前の空白，名前の字）で探す
	 * 本文長 L と登録語長 W に対し O((W + 1)(L + 1))
	 * @param Forms 行コメントの登録形の判定条件
	 * @param Text コメント全文
	 * @param ShouldFindLast 最後の登録語迄探すか（成立だけを見る時は最初の一致で終える）
	 * @return 条件に従う最初又は最後の登録語と名前の範囲（無ければ無）
	 */
	std::optional<CommentRepository::EncodingDecl> CommentRepository::FindEncodingDecl(
		const RegisteredLineForms &Forms,
		const std::string_view Text,
		const bool ShouldFindLast
	) {
		// エンコーディング宣言の登録語の取得
		const std::string_view Word = Forms.EncodingDeclWord;
		// 登録語を持たない言語の返戻
		if(Word.empty()) return std::nullopt;
		// 登録語と照合する字だけを小文字化し，照合用の本文コピーを持たない
		// 登録語の次の開始位置を探すローカル関数
		// @param Begin 探索の開始位置
		// @return 次の一致の位置，無ければ `std::string_view::npos`
		const auto FindWord = [&](const size_t Begin) -> size_t {
			// 大小文字を区別する登録語の位置の返戻
			if(!Forms.IsEncodingWordCaseless) return Text.find(Word, Begin);
			const std::string_view::const_iterator Found = std::search(
				Text.begin() + Begin,
				Text.end(),
				Word.begin(),
				Word.end(),
				[](const unsigned char Char, const char Expected) -> bool {
					// 本文の文字を小文字化して照合した一致の返戻
					return static_cast<char>(std::tolower(Char)) == Expected;
				}
			);
			// 登録語の開始位置の返戻
			return Found == Text.end() ? std::string_view::npos : static_cast<size_t>(Found - Text.begin());
		};
		std::optional<EncodingDecl> Last;
		for(size_t Found = FindWord(0); Found != std::string_view::npos; Found = FindWord(Found + 1)) {
			size_t Pos = Found + Word.size();
			if(Forms.CanAllowEncodingSeparatorSpace) while(Pos < Text.size() && std::isspace(static_cast<unsigned char>(Text[Pos]))) ++Pos;
			if(Pos == Text.size() || Forms.EncodingDeclSeparators.find(Text[Pos]) == std::string_view::npos) continue;
			while(++Pos < Text.size() && (Text[Pos] == ' ' || Text[Pos] == '\t'));
			// 登録語と区切の後に名前が続く事の照合
			if(
				Pos < Text.size() && (
					Forms.EncodingNameChars.empty() ?
					!std::isspace(static_cast<unsigned char>(Text[Pos])) :
					std::isalnum(static_cast<unsigned char>(Text[Pos])) || Forms.EncodingNameChars.find(Text[Pos]) != std::string_view::npos
				)
			) {
				size_t End = Pos;
				while(
					End < Text.size() && (
						Forms.EncodingNameChars.empty() ?
						!std::isspace(static_cast<unsigned char>(Text[End])) :
						std::isalnum(static_cast<unsigned char>(Text[End])) || Forms.EncodingNameChars.find(Text[End]) != std::string_view::npos
					)
				) ++End;
				Last = EncodingDecl{Found, Pos, End};
				// 成立だけを見る照会への最初の一致の返戻
				if(!ShouldFindLast) return Last;
			}
		}
		// 最後の成立する登録語の位置の返戻
		return Last;
	}

	/**
	 * 登録定義に従うエンコーディング宣言の値の取得関数
	 * 本文長 B と登録語長 W に対し O((W + 1)(B + 1))
	 * @param Forms 行コメントの登録定義
	 * @param Text コメント全文
	 * @return 宣言の名前（組の並びなら最後の指定，其れ以外は最初の指定，無ければ空）
	 * @throws std::bad_alloc 実行時設定の組を確保出来ない場合
	 * @throws std::length_error 組の名前又は並びの長さが格納先の上限を超える場合
	 */
	std::string_view CommentRepository::GetEncodingName(const RegisteredLineForms &Forms, const std::string_view Text) {
		// 登録形の名前と値からのエンコーディング名の取得
		if(const std::optional<std::vector<MagicCommentPair>> Pairs = MagicCommentPairsOf(Forms, Text)) {
			std::string_view Name;
			for(const MagicCommentPair &Pair : *Pairs) {
				if(std::ranges::find(Forms.EncodingMagicCommentNames, Pair.Name) != Forms.EncodingMagicCommentNames.end()) Name = Pair.Val;
			}
			// 成立した組の並びの最後の指定の返戻
			return Name;
		}
		const std::optional<EncodingDecl> Found = FindEncodingDecl(Forms, Text, false);
		// 登録された名前の字の範囲の返戻
		return Found ? Text.substr(Found->NameStart, Found->NameEnd - Found->NameStart) : std::string_view();
	}

	/**
	 * 原文のエンコーディング宣言の位置と値の範囲の読取関数
	 * 行の成立条件・シバン・区切・名前の範囲を入力検査と投影へ同じ形で渡す
	 * 頭部の長さ B と固定の登録語長 W に対し O((W + 1)(B + 1))
	 * @param Reading 文法の読取規則
	 * @param Forms 行コメントの登録定義
	 * @param Text BOM を除いた原文
	 * @return 処理系が読む頭部と，最初の有効な宣言の名前の範囲
	 * @throws std::bad_alloc 実行時設定の組のメモリーを確保出来ない場合
	 * @throws std::length_error 組の名前又は並びの長さが格納先の上限を超える場合
	 */
	CommentRepository::EncodingHeader CommentRepository::ReadEncodingHeader(
		const ReadingRules &Reading,
		const RegisteredLineForms &Forms,
		const std::string_view Text
	) {
		// 原文のエンコーディング宣言の範囲の初期化
		EncodingHeader Header;
		const std::string_view Breaks = Reading.ShouldReadLoneCrAsNewline ? "\r\n" : "\n";
		Header.FirstLineEnd = std::min(Text.find_first_of(Breaks), Text.size());
		// テンプレートの処理系は，先頭から続く改行を含まないコメントタグ（行頭の `%` をコードとする読みは `%#` の行も）の本文の宣言を後の物で読む（整形仕様 5.1.2）
		if(Reading.HasTemplateTags) {
			for(size_t Start = 0; Start < Text.size();) {
				size_t Body = Start + 2, BodyEnd = 0, Next = 0;
				const size_t Newline = std::min(Text.find('\n', Start), Text.size());
				if(Text.substr(Start).starts_with("<%#")) {
					BodyEnd = std::min(Text.rfind("%>", Newline), Newline);
					if(BodyEnd < Body + 1 || BodyEnd == Newline) break;
					Next = BodyEnd + 2;
				} else if(Text.substr(Start).starts_with("%#") && Newline < Text.size()) {
					Body = Start + 1;
					BodyEnd = Newline;
					Next = Newline + 1;
				} else break;
				Header.End = Next;
				if(const std::string_view Name = GetEncodingName(Forms, Text.substr(Body, BodyEnd - Body)); !Name.empty()) {
					Header.DeclarationStart = Body;
					Header.NameStart = static_cast<size_t>(Name.data() - Text.data());
					Header.NameEnd = Header.NameStart + Name.size();
				}
				Start = Next;
			}
			// テンプレートの頭部の宣言の範囲の返戻
			return Header;
		}
		// エンコーディング宣言を読む頭部を持たない文法の返戻
		if(!Reading.HasSingleLineEncodingHeader && !Reading.HasConditionalSecondLineEncoding) return Header;
		size_t Start = 0;
		if(Reading.HasSingleLineEncodingHeader && Text.starts_with(GetOpenerOf(CommentNotation::HashBangLine))) {
			Start = Header.FirstLineEnd;
			if(Start < Text.size() && Text[Start++] == '\r' && Start < Text.size() && Text[Start] == '\n') ++Start;
		}
		const size_t Rows = Reading.HasConditionalSecondLineEncoding ? 2 : 1;
		size_t Row = 0;
		for(; Row < Rows && Start < Text.size(); ++Row) {
			const size_t End = std::min(Text.find_first_of(Breaks, Start), Text.size());
			const size_t CommentStart =
			Start + std::min(Text.substr(Start, End - Start).find_first_not_of(Reading.EncodingLineIndent), End - Start);
			const std::string_view Line = Text.substr(CommentStart, End - CommentStart);
			// コードに続く行の宣言を読まない
			if(!Line.empty() && !Line.starts_with(GetOpenerOf(CommentNotation::HashLine))) break;
			Header.End = End;
			if(const std::string_view Name = GetEncodingName(Forms, Line); !Name.empty() && Header.NameStart == Header.NameEnd) {
				Header.DeclarationStart = CommentStart;
				Header.NameStart = static_cast<size_t>(Name.data() - Text.data());
				Header.NameEnd = Header.NameStart + Name.size();
			}
			Start = End;
			if(Start < Text.size() && Text[Start++] == '\r' && Start < Text.size() && Text[Start] == '\n') ++Start;
		}
		Header.IsOpen = Header.NameStart == Header.NameEnd && Row < Rows && Start == Text.size();
		// 原文上の宣言の位置と値の範囲の返戻
		return Header;
	}

	/**
	 * シバンの起動オプションから原文のエンコーディングを読む関数
	 * 引数の語をオプションと誤読せず，同じ語の連結と後の指定を登録定義に従って読む
	 * 頭部の長さ B と固定の登録定義の総長 R に対し O((R + 1)(B + 1))
	 * @param Reading 処理系の起動オプションの読取定義
	 * @param Line １行目のシバン
	 * @return 先の指定を読む処理系と後の指定を読む処理系の原文のエンコーディング（指定が無ければ空）
	 */
	std::pair<std::string_view, std::string_view> CommentRepository::ReadShebangEncoding(
		const ReadingRules &Reading,
		std::string_view Line
	) {
		// シバンの起動オプションを読まない処理系での返戻
		if(Reading.ShebangInterpreterName.empty()) return {};
		Line = Line.substr(0, std::min(Line.find('\0'), Line.size()));
		const size_t Interpreter = Line.find(Reading.ShebangInterpreterName);
		// 登録された処理系名が無い行での返戻
		if(Interpreter == std::string_view::npos) return {};
		const size_t Options = Line.find(" -", Interpreter);
		// 起動オプションの開始が無い行での返戻
		if(Options == std::string_view::npos) return {};
		Line.remove_prefix(Options + 1);
		std::string_view Encoding, First;
		// 処理系が使う ASCII の空白だけで次の語を切り出す
		const auto TakeWord = [&Line] -> std::string_view {
			// 先頭の空白を除いた語の取得
			Line.remove_prefix(std::min(Line.find_first_not_of(AsciiWhitespaceAnd<'\v'>), Line.size()));
			const size_t End = std::min(Line.find_first_of(AsciiWhitespaceAnd<'\v'>), Line.size());
			const std::string_view Word = Line.substr(0, End);
			Line.remove_prefix(End);
			// 空白で区切った語の返戻
			return Word;
		};
		while(!Line.empty()) {
			std::string_view Word = TakeWord();
			if(Word.size() < 2 || Word.front() != '-' || Word == "--") break;
			if(Word.starts_with("--")) {
				Word.remove_prefix(2);
				bool IsKnown = false;
				for(const ShebangOptionReading &Option : Reading.ShebangOptions) {
					if(Option.Name.size() < 2 || !Word.starts_with(Option.Name)) continue;
					const std::string_view Tail = Word.substr(Option.Name.size());
					if(!Tail.empty() && Option.Separators.find(Tail.front()) == std::string_view::npos) continue;
					IsKnown = true;
					if(Tail.empty() && Option.Argument == ShebangArgument::Required) TakeWord();
					break;
				}
				if(!IsKnown) break;
				continue;
			}
			for(size_t Pos = 1; Pos < Word.size();) {
				const char Name = Word[Pos++];
				if(Name == Reading.ShebangEncodingOption) {
					if(Pos < Word.size()) {
						const char Val = Word[Pos++];
						for(const auto &[Code, Canonical] : Reading.ShebangEncodingNames) if(Code == Val) {
							Encoding = Canonical;
							if(First.empty()) First = Canonical;
						}
					}
					continue;
				}
				if(Reading.ShebangFlagOptions.find(Name) != std::string_view::npos) continue;
				const ShebangOptionReading *Found = nullptr;
				for(const ShebangOptionReading &Option : Reading.ShebangOptions) if(Option.Name.size() == 1 && Option.Name.front() == Name) {
					Found = &Option;
					break;
				}
				// 処理系が認識しないオプションに達した場合の読取位置とエンコーディング名の返戻
				if(!Found) return {First, Encoding};
				if(Found->ArgumentChars.empty() || Pos < Word.size() && Found->Separators.find(Word[Pos]) != std::string_view::npos) {
					if(Pos == Word.size() && Found->Argument == ShebangArgument::Required) TakeWord();
					break;
				}
				for(
					uint8_t Count = 0;
					Count < Found->ArgumentLimit && Pos < Word.size() && Found->ArgumentChars.find(Word[Pos]) != std::string_view::npos;
					++Count
				) ++Pos;
			}
		}
		// 登録された起動オプションの値の返戻
		return {First, Encoding};
	}

	/**
	 * エンコーディング宣言の判定関数
	 * 本文長 N と登録語長 W に対し O((W + 1)(N + 1))
	 * @param Forms 行コメントの登録形の判定条件
	 * @param Text コメント全文
	 * @return 登録語・区切・値が続くなら `true`
	 */
	bool CommentRepository::HasEncodingDecl(const RegisteredLineForms &Forms, const std::string_view Text) {
		// 共通の登録形の照合結果の返戻
		return FindEncodingDecl(Forms, Text, false).has_value();
	}

	/**
	 * 空白除去に依るエンコーディング宣言の新設の判定関数
	 * 値の最初の字迄を共通の登録定義で照合し，無効な区切を有効化する空白除去を避ける
	 * 登録語長 W と区切後の空白長 G に対し O(W + G + 1)
	 * @param Forms 行コメントの登録形の判定条件
	 * @param Text 正規化中の本文
	 * @param GapStart 区切前の空白の開始
	 * @param GapEnd 区切前の空白の終わり
	 * @return 空白を除くと登録形が現れるなら `true`
	 * @throws std::bad_alloc 照合用のテキストのメモリーを確保出来ない場合
	 * @throws std::length_error 照合用のテキストの長さが格納先の上限を超える場合
	 */
	bool CommentRepository::WouldJoinEncodingDecl(
		const RegisteredLineForms &Forms,
		const std::string_view Text,
		const size_t GapStart,
		const size_t GapEnd
	) {
		// エンコーディングの登録語の境界の確認
		const size_t Width = Forms.EncodingDeclWord.size();
		// 登録語の直後の区切を必要としない場合の返戻
		if(
			!Width || Forms.CanAllowEncodingSeparatorSpace || GapStart < Width || GapEnd == Text.size() ||
			Forms.EncodingDeclSeparators.find(Text[GapEnd]) == std::string_view::npos
		) return false;
		// 区切と値の最初の字だけを持つ候補（本文の末尾全体は複写しない）
		size_t End = GapEnd + 1;
		while(End < Text.size() && (Text[End] == ' ' || Text[End] == '\t')) ++End;
		std::string Joined(Text.substr(GapStart - Width, Width));
		Joined.append(Text.substr(GapEnd, std::min(End + 1, Text.size()) - GapEnd));
		// 元の登録語と区切が成立するかの返戻
		return HasEncodingDecl(Forms, Joined);
	}

	/**
	 * 行コメントの登録形の判定関数（整形仕様 5.1）
	 * 注記を１度だけ実行時設定の名前と値の組として読む
	 * 組の名前がエンコーディングの登録語ならエンコーディングの指定の形とする
	 * 組として読めない注記は，登録語・区切・名前が続く時にエンコーディングの指定の形とする
	 * 形だけを見る為，処理系が読む先頭の行に在るかは呼出側が確かめる（Python は先頭の２行，Ruby は１行目とシバンの次の行だけを読む）
	 * コメントの長さ L，登録語数 W に対し O((W + 1) · L)
	 * @param Forms 行コメントの登録形の判定条件
	 * @param Text コメント全文
	 * @param MarkerAt 開始記号を除いた本文の囲みの開始位置（無ければ探し，`std::string_view::npos` なら囲無）
	 * @param HasEncoding 共有したエンコーディング宣言の成立（無ければ探す）
	 * @return 実行時設定の組の並びと，エンコーディングの指定の形か
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	CommentRepository::RegisteredLineForm CommentRepository::RegisteredLineFormOf(
		const RegisteredLineForms &Forms,
		const std::string_view Text,
		const std::optional<size_t> MarkerAt,
		const std::optional<bool> HasEncoding
	) {
		// 実行時設定の組の読取
		RegisteredLineForm Form{MagicCommentPairsOf(Forms, Text, MarkerAt)};
		// 名前が表に在る組を持つか
		const auto HasPair = [&Form](const std::vector<std::string_view> &Names) -> bool {
			// 名前の照合結果の返戻
			return Form.Pairs && std::ranges::any_of(
				*Form.Pairs,
				[&Names](const MagicCommentPair &Pair) -> bool {
					// 表に在る名前かの返戻
					return std::ranges::find(Names, Pair.Name) != Names.end();
				}
			);
		};
		Form.IsEncoding = Form.Pairs ?
		HasPair(Forms.EncodingMagicCommentNames) :
		HasEncoding ? *HasEncoding : FindEncodingDecl(Forms, Text, false).has_value();
		// 判定結果の返戻
		return Form;
	}

	/**
	 * 行記法の登録形へ読み替わる後続文の開始位置の取得関数
	 * エンコーディング宣言の最後の位置と，隣接する囲マーカー間の判定結果を共有する
	 * 囲みの無い組は先頭の名前と値で照合し，末尾全体を記録・合成しない
	 * 本文長 N，文境界数 S，固定した登録定義の照合費用 R に対し O(N + S + R)
	 * @param Forms 行コメントの登録形の判定条件
	 * @param Text 物理改行の無い共有本文
	 * @param Starts 位置順の後続文の開始位置
	 * @return 行記法へ変えると登録形に為る後続文の位置
	 * @throws std::bad_alloc 共有本文又は位置表のメモリーを確保出来ない場合
	 * @throws std::length_error 共有本文又は位置表の要素数が格納先の上限を超える場合
	 */
	std::vector<size_t> CommentRepository::GetRegisteredSentenceStarts(
		const RegisteredLineForms &Forms,
		const std::string_view Text,
		const std::span<const size_t> Starts
	) {
		// 後続文の無い本文に対する空の開始位置列の返戻
		if(Starts.empty()) return {};
		// 先頭記号を除いた共通の本文ビューを得る為の，１バイトの共有する前置
		const std::string Headed = std::string(GetOpenerOf(CommentNotation::HashLine)).append(Text);
		std::optional<size_t> LastEncoding;
		bool HasReadEncoding = false;
		const std::string_view Marker = Forms.MagicCommentMarker;
		std::vector<size_t> Markers;
		if(!Marker.empty()) for(size_t Pos = Text.find(Marker); Pos != std::string_view::npos;) {
			Markers.push_back(Pos);
			Pos = Text.find(Marker, Pos + Marker.size());
		}
		// 共有する判定の区間は隣接するマーカーで終わり，各バイトが属する区間は高々２つ
		size_t CachedMarker = std::string_view::npos;
		RegisteredLineForm CachedForm;
		std::vector<size_t> Result;
		for(size_t NextMarker = 0; const size_t Start : Starts) {
			while(NextMarker < Markers.size() && Markers[NextMarker] < Start) ++NextMarker;
			bool IsRegistered = false, NeedsEncoding = false;
			if(NextMarker + 1 < Markers.size()) {
				if(CachedMarker != NextMarker) {
					const size_t Begin = Markers[NextMarker];
					CachedForm = RegisteredLineFormOf(
						Forms,
						std::string_view(Headed).substr(Begin, Markers[NextMarker + 1] + Marker.size() - Begin + 1),
						0,
						false
					);
					CachedMarker = NextMarker;
				}
				IsRegistered = CachedForm.IsEncoding;
				NeedsEncoding = !CachedForm.Pairs;
			} else if(NextMarker < Markers.size()) NeedsEncoding = true;
			else {
				// 記号の１バイトを除く読取へ，同じ本文の先行１バイトを渡す
				const RegisteredLineForm Form =
				RegisteredLineFormOf(Forms, std::string_view(Headed).substr(Start), std::string_view::npos, false);
				IsRegistered = Form.IsEncoding;
				NeedsEncoding = !Form.Pairs;
			}
			// 組の名前で判定出来ない時だけ，共通の登録語の位置を１度求める
			if(NeedsEncoding) {
				if(!HasReadEncoding) {
					if(const std::optional<EncodingDecl> Found = FindEncodingDecl(Forms, Text, true)) LastEncoding = Found->Start;
					HasReadEncoding = true;
				}
				IsRegistered = LastEncoding && Start <= *LastEncoding;
			}
			if(IsRegistered) Result.push_back(Start);
		}
		// 登録形の後続文の位置の返戻
		return Result;
	}

	/**
	 * 前のメンバーのドキュメントかの判定関数
	 * 記号へ密着する本文の先頭で前のメンバーを指すドキュメント（Doxygen の `///<`，`//!<` 等の行と囲みのドキュメント）は，次の宣言のドキュメントにも通常コメントにも揃えない
	 * 記号の後に区切空白を置いた頭（`/// <pre>` の要素）は前のメンバーを指さない
	 * 記号の頭のバイト数 N に対し O(N + 1)
	 * @param Rules 投影済の記法
	 * @param Record コメントの記録
	 * @return 前のメンバーを指す頭が記号へ密着する本文なら `true`
	 */
	bool CommentRepository::IsMemberDoc(const NotationRules &Rules, const CommentRecord &Record) {
		// 前のメンバーを指す頭を持つ文法で其の頭が記号へ密着するかの返戻
		return !Rules.MemberDocHead.empty() && Record.Format.ShouldAttachFirstLine && Record.Text.starts_with(Rules.MemberDocHead);
	}

	/**
	 * ドキュメントの記法の記録の通常コメントへの変換関数（整形仕様 8.1, 8.4, 8.5）
	 * 前のメンバーのドキュメントの記号へ密着する頭（行記法は各論理行，囲みは最初の論理行の物）と其の後の区切空白を除き，囲みは一般の囲み，行記法は採用記法の行コメントとし，入力のドキュメント形式を解除する（残すと行記法が囲みのドキュメントへ揃えられる）
	 * 行末へ積んだ論理行の記号も，前置区切を保って採用記法の記号へ変える（整形仕様 8.5.5）
	 * 本文のバイト数 N と本文構造の判定費用 Q に対し平均 O(N + Q + 1)
	 * @param Rules 投影済の記法
	 * @param Record 変換する記録（本文・記法・密着・概要の空の論理行の有無・入力のドキュメント形式を書き換える）
	 * @throws FormatLimitExceeded 通常コメントの採用記法が無い場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 変換する本文のメモリーを確保出来ない場合
	 * @throws std::length_error 変換する本文の長さが格納先の上限を超える場合
	 */
	void CommentRepository::ConvertDoc(const NotationRules &Rules, CommentRecord &Record) {
		// 変換後の採用記法の取得
		const CommentOutputForm *const Plain = Rules.GetAdoptedFormOf(CommentUse::Plain);
		if(!Plain) {
			throw FormatLimitExceeded("a converted documentation comment has no ordinary notation", FailureReason::FormatterDefect);
		}
		// 囲みの継続行は記号を持たず，行頭の頭は本文の字
		const bool IsBlock = IsBlockNotation(Record.Notation);
		// 行末へ積んだ論理行の記号の位置
		static const std::vector<bool> IsDocument(1);
		const std::span<const CommentRecord> Own{&Record, 1};
		const std::vector<size_t> Stacked =
		CommentNormalizer::GetStackedLineStarts(CommentNormalizer::Inspect(ReadOnlyCommentView(Own, IsDocument)), Own, IsDocument)
		.front();
		const size_t MarkerSize = CommentNormalizer::GetStackMarkerOf(Record, Record.Notation).size();
		// 前のメンバーを指す頭（其の他のドキュメントは空）を除いた本文
		const std::string_view Head = IsMemberDoc(Rules, Record) ? Rules.MemberDocHead : std::string_view();
		std::string Body;
		Body.reserve(Record.Text.size());
		for(size_t Start = 0, Next = 0; Start <= Record.Text.size();) {
			const size_t End = std::min(Record.Text.find('\n', Start), Record.Text.size());
			if(Start) Body.push_back('\n');
			if(!Head.empty() && (!Start || !IsBlock) && std::string_view(Record.Text).substr(Start, End - Start).starts_with(Head)) {
				Start += Head.size();
				if(Start < End && Record.Text[Start] == ' ') ++Start;
			}
			for(; Next < Stacked.size() && Stacked[Next] < End; ++Next) {
				Body.append(Record.Text, Start, Stacked[Next] - Start).append(GetOpenerOf(Plain->Notation)).push_back(' ');
				Start = Stacked[Next] + MarkerSize;
			}
			Body.append(Record.Text, Start, End - Start);
			Start = End + 1;
		}
		Record.Text = std::move(Body);
		Record.Format.ShouldAttachFirstLine = false;
		Record.Format.HasSummaryPlaceholder = false;
		Record.Format.InputDocument.reset();
		Record.Notation = IsBlock ? CommentNotation::Block : Plain->Notation;
		// 終了
		return;
	}

	/**
	 * 記号自体を内容とするディレクティブ記法かの判定関数（整形仕様 5.3，8.3）
	 * 名前迄を開始記号に含む `GoBuildLine` 以降の値とシバンを対象とする
	 * O(1)
	 * @param Notation 記法
	 * @return ディレクティブ記法なら `true`
	 */
	bool CommentRepository::IsDirectiveNotation(const CommentNotation Notation) {
		// 名前迄を開始記号に含む記法かシバンかの返戻
		return Notation >= CommentNotation::GoBuildLine || Notation == CommentNotation::HashBangLine;
	}

	/**
	 * 正規化で本文が空に為り，出力に残らないコメントかの判定関数（整形仕様 8.3.2，8.3.4）
	 * 通常コメントと，空の論理行を概要の要素の中にだけ置く形式の囲みのドキュメントが当たる
	 * 本文のバイト数 N に対し O(N + 1)
	 * @param Record 記法の定義を記録し，本文へ分解したコメントの記録
	 * @return 全ての論理行が空白と区切子だけから成り，出力に残らないコメントなら `true`
	 * @throws FormatLimitExceeded 記法の定義を記録して居ない場合（フォーマッターの不具合）
	 */
	bool CommentRepository::IsVanishing(const CommentRecord &Record) {
		// 記号自体を内容とする記法と，本文が空でも出力に残るドキュメントの返戻
		if(
			IsDirectiveNotation(Record.Notation) || Record.Format.InputDocument && !(
				IsBlockNotation(Record.Notation) &&
				VocabularyOf(GetRulesOf(Record).Vocabulary, DocDescription::Summary).Form == DocItemForm::XmlElement
			)
		) return false;
		// 正規化後に本文が残らない事の返戻
		return IsBlankBody(Record.Text);
	}

	/**
	 * 空のコメントかの判定関数（整形仕様 8.3，空のコメント行は置かない）
	 * 記号自体を内容とするディレクティブ記法（名前迄を開始記号に含む `GoBuildLine` 以降の値とシバン，整形仕様 5.3）は内容の在る行とする
	 * 三重スラッシュディレクティブは記号の後の `<` で識別する為，本文が空の `TripleSlashLine` はディレクティブ記法でない
	 * 前のメンバーのドキュメントの記号へ密着する頭（行記法は各論理行，囲みは最初の論理行の物）は記号の一部とし，本文に数えない
	 * 本文のバイト数 N に対し O(N + 1)
	 * @param Record コメントの記録
	 * @return 本文が空白と改行だけで，記法がディレクティブ記法でないコメントなら `true`
	 * @throws FormatLimitExceeded 記号へ密着する本文の記録が記法の定義を持たない場合（フォーマッターの不具合）
	 */
	bool CommentRepository::IsContentless(const CommentRecord &Record) {
		// 記号自体を内容とするディレクティブ記法の返戻
		if(IsDirectiveNotation(Record.Notation)) return false;
		const std::string_view Text = Record.Text;
		const std::string_view Head = Record.Format.ShouldAttachFirstLine ? GetSymbolHeadOf(Record, Text) : std::string_view();
		for(size_t Begin = 0; Begin <= Text.size();) {
			const size_t End = std::min(Text.find('\n', Begin), Text.size());
			std::string_view Line = Text.substr(Begin, End - Begin);
			// 囲みの継続行は記号を持たず，行頭の頭は本文の字
			if((!Begin || !IsBlockNotation(Record.Notation)) && Line.starts_with(Head)) Line.remove_prefix(Head.size());
			// 本文の在る論理行の返戻
			if(Line.find_first_not_of(" \t") != std::string_view::npos) return false;
			Begin = End + 1;
		}
		// 全ての論理行の本文が空である事の返戻
		return true;
	}

	/**
	 * コメント記法の判定関数
	 * 使用可能な記法の登録数 W に対し O(W + 1)（開始記号は固定長）
	 * @param Rules 投影済の記法
	 * @param Text コメントのテキスト
	 * @param IsSrcHead 原文の先頭か
	 * @return 記号に対応する記法
	 */
	CommentNotation CommentRepository::NotationOf(const NotationRules &Rules, const std::string_view Text, const bool IsSrcHead) {
		// 名前迄を開始記号に含む記法（`GoBuildLine` 以降の値）の登録形の照合
		for(const AvailableNotation &Available : Rules.AvailableNotations) {
			if(Available.Notation < CommentNotation::GoBuildLine) continue;
			const std::string_view Opener = GetOpenerOf(Available.Notation);
			if(!Text.starts_with(Opener)) continue;
			// 名前の後に区切が続く記法の返戻
			if(
				const unsigned char After = Text.size() == Opener.size() ? '\n' : Text[Opener.size()];
				After == '\n' || After == ' ' || Available.IsTabSeparated && After == '\t'
			) return Available.Notation;
		}
		// 開始記号だけで定まる記法（行頭の埋込ドキュメント，テンプレートのコメントタグ，HTML のコメント，HTML 風コメント，囲みの `!`）
		static constexpr std::array<CommentNotation, 6> Prefixed{
			CommentNotation::RubyEmbeddedDocument,
			CommentNotation::ErbCommentTag,
			CommentNotation::HtmlBlock,
			CommentNotation::HtmlOpenLine,
			CommentNotation::HtmlCloseLine,
			CommentNotation::StarBangBlock
		};
		// 行頭の埋込ドキュメント，テンプレートのコメントタグ，HTML のコメント，HTML 風コメントと，囲みの `!` を本文へ分けない記法（C / C++ の Doxygen，Rust の内部ドキュメント，SCSS の出力へ残すコメント）の返戻
		for(const CommentNotation Notation : Prefixed) if(Rules.IsAvailable(Notation) && Text.starts_with(GetOpenerOf(Notation))) {
			return Notation;
		}
		// 囲記法の場合
		if(Text.starts_with(GetOpenerOf(CommentNotation::Block))) {
			// ドキュメントの開始記号の後に続く字（整形仕様 5.3.1 の記法毎の境界）
			const std::string_view Doc = GetOpenerOf(CommentNotation::DoubleStarBlock);
			const unsigned char Following = Text.size() > Doc.size() ? Text[Doc.size()] : '\0';
			// ドキュメントの囲みを持つ言語の専用記法と，本文を持たない空の囲み・飾りを区別した記法の返戻（ドキュメントの対象かは別に判定する）
			return Rules.IsAvailable(CommentNotation::DoubleStarBlock) && Text.starts_with(Doc) && Following != '/' &&
			(Following != '*' || Rules.CanDocBlockStartWithStar) ? CommentNotation::DoubleStarBlock : CommentNotation::Block;
		}
		// 行記法 `//` の場合
		if(Text.starts_with(GetOpenerOf(CommentNotation::SlashLine))) {
			if(Rules.IsAvailable(CommentNotation::SlashBangLine) && Text.starts_with(GetOpenerOf(CommentNotation::SlashBangLine))) {
				// `!` を本文へ分けない専用記法の返戻
				return CommentNotation::SlashBangLine;
			}
			const std::string_view Triple = GetOpenerOf(CommentNotation::TripleSlashLine);
			// ３個のスラッシュを記号に定める言語の記法を飾りの罫線（４個以上）と区別した記法の返戻（C / C++ の Doxygen，C#，Java，Rust，Swift のドキュメント，TypeScript の三重スラッシュディレクティブ）
			// ドキュメントに使わない言語では，記号の後に区切空白を挟み得る `<` が続く物だけを其の記法とする（整形仕様 4.2，5.3）
			return Rules.IsAvailable(CommentNotation::TripleSlashLine) && Text.starts_with(Triple) &&
			(Text.size() == Triple.size() || Text[Triple.size()] != Triple.back()) &&
			(Rules.GetDocFormOf(CommentNotation::TripleSlashLine) || TrimLeadingSeparator(Text.substr(Triple.size())).starts_with('<')) ?
			CommentNotation::TripleSlashLine :
			CommentNotation::SlashLine;
		}
		// 原文の先頭のシバンを一般の行コメントと区別した記法の返戻
		if(
			IsSrcHead && Rules.IsAvailable(CommentNotation::HashBangLine) && Text.starts_with(GetOpenerOf(CommentNotation::HashBangLine))
		) return CommentNotation::HashBangLine;
		// 残る行記法 `#` の返戻
		return CommentNotation::HashLine;
	}

	/**
	 * 行頭の語かの判定関数（整形仕様 5.3，行頭の開始・終端の行条件を持つ埋込ドキュメントの記号）
	 * 処理系と同じく，語の後に空白（改行・書式送等を含む）か行末が続く物だけを語とする
	 * 行頭語の長さ N に対し O(N)
	 * @param Line 行のテキスト
	 * @param Word 語
	 * @return 行が語で始まり，後に空白か行末が続けば `true`
	 */
	bool CommentRepository::IsLineHeadWord(const std::string_view Line, const std::string_view Word) {
		// 語の後が空白か行末かの返戻
		return Line.starts_with(Word) && (Line.size() == Word.size() || std::isspace(static_cast<unsigned char>(Line[Word.size()])));
	}

	/**
	 * 開始記号の一部として密着させる本文の先頭の取得関数（整形仕様 8.5）
	 * 前のメンバーのドキュメントの頭（Doxygen の `///<` 等）だけを記号の一部として開始記号へ密着させ，其の他の記号で始まる本文は区切空白の後の本文とする
	 * 独立したコメントで同じ行に閉じる要素のタグ (`///<summary>`) を始める `<` は，頭でなく本文の字とする
	 * 本文のバイト数 N，記法の登録語数 W に対し O((W + 1)(N + 1))
	 * @param Record 記法の定義を記録したコメントの記録（此の記法で頭を判定する）
	 * @param Body 開始記号の直後のテキスト
	 * @return 本文が始まる記号の一部の頭（無ければ空）
	 * @throws FormatLimitExceeded 記法の定義を記録して居ない場合（フォーマッターの不具合）
	 */
	std::string_view CommentRepository::GetSymbolHeadOf(const CommentRecord &Record, const std::string_view Body) {
		// 採用記法と密着する本文の先頭の取得
		if(
			const NotationRules &Rules = GetRulesOf(Record);
			!Rules.MemberDocHead.empty() && Rules.GetDocFormOf(Record.Notation) && Body.starts_with(Rules.MemberDocHead)
		) {
			const unsigned char Protected = 0; // 保護範囲に無い `<` の標識
			// 要素のタグを始めない，ドキュメントの記法の前のメンバーのドキュメントの頭の返戻
			if(
				Record.Kind != CommentKind::OwnLine || CommentNormalizer::GetTagNameEnd(
					Body,
					{&Protected, 1},
					0,
					std::min(Body.find('\n'), Body.size()),
					CommentNormalizer::TagReach::Line
				) == std::string_view::npos
			) return Rules.MemberDocHead;
		}
		// 頭の無い本文の返戻
		return {};
	}

	/**
	 * 本文の無い記号だけの行かの判定関数
	 * 論理行のバイト数 N に対し O(N + 1)
	 * @param Line 論理行
	 * @return ASCII の記号だけから成れば `true`（空の行を含む）
	 */
	bool CommentRepository::IsSymbolsOnly(const std::string_view Line) {
		// 記号以外の字の有無の返戻
		return std::all_of(
			Line.begin(),
			Line.end(),
			[](const unsigned char Char) -> bool {
				// ASCII の記号かの返戻
				return std::ispunct(Char);
			}
		);
	}

	/**
	 * 入力の記号を保つ記法かの判定関数（整形仕様 8.5，行・囲みに依らず，各論理行を其の記法で保てるかを本文で決める）
	 * ドキュメントの記法・一般の行記法・一般の囲み・埋込ドキュメントを除く記法を対象とする
	 * ドキュメント形式の登録数 D に対し O(D + 1)
	 * @param Rules 文法の記法の定義
	 * @param Notation 記法
	 * @return 入力の記号を保つ記法なら `true`
	 */
	bool CommentRepository::IsKeptNotation(const NotationRules &Rules, const CommentNotation Notation) {
		// ドキュメント・一般の行記法・一般の囲み・埋込ドキュメントでない記法かの返戻
		return Notation != CommentNotation::RubyEmbeddedDocument && !Rules.GetDocFormOf(Notation) &&
		Notation != CommentNotation::SlashLine && Notation != CommentNotation::HashLine && Notation != CommentNotation::HtmlOpenLine &&
		Notation != CommentNotation::HtmlCloseLine && Notation != CommentNotation::Block &&
		Notation != CommentNotation::DoubleStarBlock;
	}

	/**
	 * 配置の段が採用する行記法で置く記録の種類の取得関数（整形仕様 8.5 の記法の選択，行毎に保てるかは本文で決める）
	 * 一般の囲みと，採用する行記法でドキュメントを書く文法のドキュメントの囲み（何れも記法を保つドキュメントを除く），ドキュメントでない位置のドキュメントの囲み，採用記法の行コメントと埋込ドキュメントの独立した記録，採用しない行記法（記号へ密着しない物）とドキュメントでない位置のドキュメントの行記法を，採用する行記法で置く
	 * 入力の記号を保つ記法（行・囲み）の独立した記録も，各論理行を其の記法で保てるかを本文で決める
	 * 採用記法が囲みの文法は揃えない
	 * 本文のバイト数 N，記法の登録語数 W に対し O((W + 1)(N + 1))
	 * @param Record コメントの記録
	 * @param IsDoc 配置先の説明対象が確定したドキュメントの記録か
	 * @return 行記法で置く記録の種類（揃えない記録は `None`）
	 * @throws FormatLimitExceeded 記法の定義を記録して居ない場合（フォーマッターの不具合）
	 */
	CommentRepository::LinePlacement CommentRepository::GetLinePlacementOf(const CommentRecord &Record, const bool IsDoc) {
		// 採用する行記法と記録の種類の取得
		const NotationRules &Rules = GetRulesOf(Record);
		const CommentOutputForm *const Plain = Rules.GetAdoptedFormOf(CommentUse::Plain);
		const CommentOutputForm *const Doc = Rules.GetAdoptedFormOf(CommentUse::Doc);
		// 揃えない記録の返戻
		if(!Plain || IsBlockNotation(Plain->Notation)) return LinePlacement::None;
		// ドキュメントでない位置のドキュメントの記法（メンバーの後のドキュメント `///<` 等を除いて通常コメントとする）
		const bool IsUndocumented = !IsDoc && !IsMemberDoc(Rules, Record) &&
		(Rules.GetDocFormOf(Record.Notation) || Record.Notation == CommentNotation::DoubleStarBlock);
		if(
			IsBlockNotation(Record.Notation) && (
				IsUndocumented || !(IsDoc && Record.ShouldKeepNotation) &&
				(Record.Notation == CommentNotation::Block || Doc && Doc->Notation == Plain->Notation && Rules.GetDocFormOf(Record.Notation))
			)
		// 一般の囲みの返戻
		) return LinePlacement::GeneralBlock;
		// 論理行毎に記法を選ぶ採用記法の行コメント，入力の記号を保つ記法（ドキュメントの記法と一般の記法を除き，囲みは改行を持たない物だけ）と埋込ドキュメントの独立した記録の返戻
		// 改行を持つ独立の囲みは，一般の囲みと同じく継続行の `*` を持つ１つの囲みとする（整形仕様 8.5）
		if(
			Record.Kind == CommentKind::OwnLine && (
				Record.Notation == Plain->Notation || Record.Notation == CommentNotation::RubyEmbeddedDocument ||
				IsKeptNotation(Rules, Record.Notation) && (!IsBlockNotation(Record.Notation) || !Record.Format.ShouldSeparateLogicalLines)
			)
		) return LinePlacement::LineRecord;
		// 採用しない行記法（一般の行記法は記号へ密着しない物，ドキュメントでない位置のドキュメントの記法は密着に依らず，密着は配置の段が保つ）の返戻
		if(
			Record.Notation != Plain->Notation && (
				IsUndocumented || !Record.Format.ShouldAttachFirstLine && (
					Record.Notation == CommentNotation::SlashLine || Record.Notation == CommentNotation::HashLine ||
					Record.Notation == CommentNotation::HtmlOpenLine || Record.Notation == CommentNotation::HtmlCloseLine
				)
			)
		) return LinePlacement::OtherLine;
		// 行形式へ揃える対象でない記録の返戻
		return LinePlacement::None;
	}

	/**
	 * 出力記法の取得関数（整形仕様 8.5 の記法の選択，記録をコピーしない）
	 * 未確定の出力記法の選択費用 Q に対し O(Q + 1)（確定済は O(1)）
	 * @param Record 記法の定義を記録したコメントの記録
	 * @return 出力する記法
	 */
	CommentNotation CommentRepository::GetOutputNotationOf(const CommentRecord &Record) {
		// 変方に従う出力記法の返戻
		return Record.Output ? Record.Output->Notation : Record.Notation;
	}

	/**
	 * 囲みのドキュメントへ揃える行形式のドキュメントかの判定関数（整形仕様 8.5 の記法の選択，記号だけでなく本文のドキュメント形式も照合する）
	 * 採用する囲みのドキュメントと同じドキュメント形式の独立した説明の行形式のドキュメントを対象とし，C / C++ のメンバーの後の `///<`，`//!<` は行末のドキュメントで除く
	 * 本文のバイト数 N，記法の登録語数 W に対し O((W + 1)(N + 1))
	 * @param Record 記法の定義を記録したコメントの記録
	 * @return 囲みのドキュメントへ揃える行形式のドキュメントなら `true`
	 * @throws FormatLimitExceeded 記法の定義を記録して居ない場合（フォーマッターの不具合）
	 */
	bool CommentRepository::IsBlockLineDoc(const CommentRecord &Record) {
		// 囲みへ揃える行形式のドキュメントの条件の取得
		const NotationRules &Rules = GetRulesOf(Record);
		const CommentOutputForm *const Doc = Rules.GetAdoptedFormOf(CommentUse::Doc, Rules.IsInnerDoc(Record.Notation));
		// 採用する囲みのドキュメントと同じドキュメント形式を持つ独立した行形式のドキュメントかの返戻
		return Record.Kind == CommentKind::OwnLine && !IsBlockNotation(Record.Notation) && Record.Format.InputDocument && Doc &&
		IsBlockNotation(Doc->Notation) && Record.Format.InputDocument == Rules.GetDocFormOf(Doc->Notation) &&
		!IsMemberDoc(Rules, Record);
	}

	/**
	 * テキストの先頭に在るコメントの長さの取得関数
	 * 同じ位置から始まる記法の内，最も早く閉じる物で読み，中で開いた囲みの数だけ閉じを読み進める
	 * 行の記法は改行の前迄，閉じの無い囲みと行頭の語で閉じる埋込ドキュメントはテキストの終わり迄とする
	 * 記法の登録数 W，テキストのバイト数 N に対し O(W(N + 1))
	 * @param Rules 文法の記法の定義
	 * @param Text コメントの始まり得る位置からのテキスト
	 * @return コメントの長さ（開始記号で始まらなければ０）
	 */
	size_t CommentRepository::GetLeadingSize(const NotationRules &Rules, const std::string_view Text) {
		// 位置から始まる記法毎の閉じの照合
		size_t Size = 0;
		for(const AvailableNotation &Available : Rules.AvailableNotations) {
			const std::string_view Opener = GetOpenerOf(Available.Notation), Closer = GetCloserOf(Available.Notation);
			if(Opener.empty() || !Text.starts_with(Opener)) continue;
			size_t End = Closer.empty() ? Text.find('\n') : Text.size();
			if(IsBlockNotation(Available.Notation)) {
				const std::string_view Inner = GetOpenerOf(CommentNotation::Block);
				End = Text.find(Closer, Opener.size());
				if(Rules.IsBlockCommentNested) {
					for(size_t At = Text.find(Inner, Opener.size()); At < End && End < Text.size(); At = Text.find(Inner, At + Inner.size())) {
						End = Text.find(Closer, End + Closer.size());
					}
				}
				if(End < Text.size()) End += Closer.size();
			}
			End = std::min(End, Text.size());
			Size = Size ? std::min(Size, End) : End;
		}
		// 最も早く閉じる記法の長さの返戻
		return Size;
	}

	/**
	 * 本文を囲みのドキュメントへ入れれるかの判定関数（整形仕様 8.5，8.6）
	 * ネストを持つ記法では本文中の囲みの対応も確かめ，最外の囲みを途中で閉じる本文と，閉じない内側の囲みを区別する
	 * 本文のバイト数 N に対し O(N + 1)
	 * @param Rules 文法の記法の定義
	 * @param Text ドキュメントの本文
	 * @return 本文中の囲みが対応し，ドキュメントが途中で閉じなければ `true`
	 */
	bool CommentRepository::CanFrame(const NotationRules &Rules, const std::string_view Text) {
		const std::string_view Opener = GetOpenerOf(CommentNotation::Block), Closer = GetCloserOf(CommentNotation::DoubleStarBlock);
		// ネストを持たない囲みの本文が終端を含まない事の返戻
		if(!Rules.IsBlockCommentNested) return Text.find(Closer) == std::string_view::npos;
		// 最外の囲みを閉じず，本文中で開いた囲みを全て閉じれるかの走査
		size_t Depth = 1;
		for(size_t Pos = 0; Pos < Text.size(); ++Pos) {
			const std::string_view Tail = Text.substr(Pos);
			if(Tail.starts_with(Opener)) {
				++Depth;
				Pos += Opener.size() - 1;
			} else if(Tail.starts_with(Closer)) {
				// 最外の囲みを途中で閉じる本文の返戻
				if(Depth == 1) return false;
				--Depth;
				Pos += Closer.size() - 1;
			}
		}
		// 本文中の囲みを全て閉じた事の返戻
		return Depth == 1;
	}

	/**
	 * 同じドキュメント形式と説明対象を持つ行記法又は囲記法の取得関数（整形仕様 8.5）
	 * 囲み又は行コメントに入れれない本文を，同じ形式と説明対象のドキュメントの儘で保つ記法を選ぶ
	 * 文法のドキュメント記法の数 F に対し O(F + 1)
	 * @param Rules 文法の記法の定義
	 * @param Form ドキュメント形式
	 * @param IsInner 囲む本体を説明するか
	 * @param IsBlock 囲記法を選ぶか（偽なら行記法）
	 * @return 行記法又は囲記法（文法に無ければ無）
	 */
	std::optional<CommentNotation> CommentRepository::FindDocNotation(
		const NotationRules &Rules,
		const DocumentFormId Form,
		const bool IsInner,
		const bool IsBlock
	) {
		for(const DocumentNotation &Candidate : Rules.DocumentForms) {
			// 同じ形式と説明対象を保つ求める形の記法の返戻
			if(Candidate.Form == Form && IsBlockNotation(Candidate.Notation) == IsBlock && Candidate.IsInner == IsInner) {
				return Candidate.Notation;
			}
		}
		// 求める形の記法を持たない形式の返戻
		return std::nullopt;
	}

	/**
	 * 通常コメントの行のテキストかの判定関数（整形仕様 5.1, 5.3, 8.5）
	 * 記法を変えた通常コメントの各行が，別の記法（シバン・三重スラッシュ等）にも，処理系が宣言を読む頭部ではエンコーディング宣言にも為らない事を確かめる
	 * テキストの長さ L と登録語の数 W に対し O(W · L)
	 * @param Rules 投影済の記法と其の成立条件
	 * @param Text 行コメントのテキスト（複数行は行毎に見る）
	 * @param Notation 行コメントの記法
	 * @param CanBeEncodingHeader 処理系がエンコーディング宣言を読む頭部に置かれ得るか
	 * @return 全ての行を其の記法の通常コメントとして読むなら `true`
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	bool CommentRepository::IsPlainLineText(
		const NotationRules &Rules,
		const std::string_view Text,
		const CommentNotation Notation,
		const bool CanBeEncodingHeader
	) {
		// 論理行毎の通常コメントの記法の照合
		for(size_t Cursor = 0; Cursor <= Text.size();) {
			const size_t End = std::min(Text.find('\n', Cursor), Text.size());
			const std::string_view Line = Text.substr(Cursor, End - Cursor);
			// 行の登録形の判定
			// 別の記法かエンコーディング宣言に為る行を持つ事の返戻
			if(
				NotationOf(Rules, Line, true) != Notation ||
				CanBeEncodingHeader && RegisteredLineFormOf(Rules.OutputForms.Conditions, Line).IsEncoding
			) return false;
			Cursor = End + 1;
		}
		// 全ての行を通常コメントとして読む事の返戻
		return true;
	}

	/**
	 * 記号と本文の合成関数（整形仕様 8.5）
	 * 非空の本文との区切空白をスペース１つとし，本文の無い形と記号の一部の頭に密着する最初の論理行には区切空白を出さない（記号・タブで始まる本文は本文の一部）
	 * 囲みの複数の論理行は，改行を持たず並びに分けれる文中の物と，一般の囲みの行末の物・改行を持たない物を閉じた囲みの並びにし，其の他を継続行の `*` を持つ１つの囲みにする
	 * 埋込ドキュメントは行頭の開始記号と終端記号の行の間へ本文の行を置く（行頭の終端記号に読める本文の行はインデントする）
	 * 本文と開始・終端記号のバイト数の和 N に対し O(N + 1)
	 * @param Record コメントの記録
	 * @return 記録の記法で記号と本文を合成したテキスト
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws FormatLimitExceeded 記法の定義を記録して居ない場合（フォーマッターの不具合）
	 */
	std::string CommentRepository::Compose(const CommentRecord &Record) {
		// 開始・終端記号と本文の取得
		const std::string_view Opener = GetOpenerOf(Record.Notation), Closer = GetCloserOf(Record.Notation), Text = Record.Text;
		// 埋込ドキュメントの開始行と本文と終端行の合成
		if(Record.Notation == CommentNotation::RubyEmbeddedDocument) {
			std::string Output(Opener);
			for(size_t Cursor = 0; Cursor <= Text.size();) {
				const size_t End = std::min(Text.find('\n', Cursor), Text.size());
				const std::string_view Line = Text.substr(Cursor, End - Cursor);
				// 行頭の終端記号に読める本文の行のインデント
				Output.append(IsLineHeadWord(Line, Closer) ? "\n\t" : "\n").append(Line);
				Cursor = End + 1;
			}
			// 行頭の開始記号と終端記号の行で本文の行を囲む埋込ドキュメントの返戻
			return Output.append("\n").append(Closer);
		}
		std::string Output;
		std::vector<std::string_view> Lines;
		// 概要を記述する為の空の論理行だけを本文の前へ置く
		if(Record.Format.HasSummaryPlaceholder && !Text.empty()) Lines.emplace_back();
		for(size_t Cursor = 0;;) {
			const size_t End = std::min(Text.find('\n', Cursor), Text.size());
			Lines.push_back(Text.substr(Cursor, End - Cursor));
			if(End == Text.size()) break;
			Cursor = End + 1;
		}
		// 空のコメントは，概要を記述する為の空の論理行の他に論理行を持たない（整形仕様 8.3，ディレクティブ記法は記号だけの行とする）
		if(Text.empty() && !Record.Format.HasSummaryPlaceholder && IsContentless(Record)) Lines.clear();
		// 記号へ密着する論理行か（文毎に分けた続きの行は最初の論理行と同じ記号の一部の頭で始まる）
		const std::string_view Run =
		Record.Format.ShouldAttachFirstLine && !Lines.empty() ? GetSymbolHeadOf(Record, Lines.front()) : std::string_view();
		// 行記号へ密着する論理行の判定
		const auto IsGluedLine = [&Lines, &Record, Run](const size_t Idx) -> bool {
			// 密着する論理行かの返戻
			return Record.Format.ShouldAttachFirstLine && (!Idx || !Run.empty() && Lines[Idx].starts_with(Run));
		};
		if(IsBlockNotation(Record.Notation)) {
			// １行の囲み（記号へ密着する記号だけの本文は本文を持たない形として終端記号とも密着させる）
			const auto Single = [Opener, Closer, &Record](const std::string_view Line, const bool IsGlued) -> std::string {
				// 開始記号と終端記号を密着させると別の記法と読まれる空の本文（`/**` と `*/` が `/***/` に為る物）は，記号の間に空白を置く（整形仕様 2.3，8.5）
				if(Line.empty() && !IsGlued && Record.Format.Rules) {
					const std::string Joined = std::string(Opener).append(Closer);
					// 区切空白で隔てた記号だけの囲みの返戻
					if(NotationOf(GetRulesOf(Record), Joined, false) != Record.Notation) return std::string(Opener).append(" ").append(Closer);
				}
				// 区切空白を挟んだ囲みの返戻
				return std::string(Opener).append(Line.empty() || IsGlued ? "" : " ").append(Line).append(
					IsSymbolsOnly(Line) && (Line.empty() || IsGlued) ? "" : " "
				).append(Closer);
			};
			// １行の囲みの返戻
			if(Lines.size() == 1 && !Record.Format.ShouldSeparateLogicalLines) return Single(Lines.front(), IsGluedLine(0));
			// 改行を持たず並びに分けれる文中の囲み，行末と改行を持たない一般の囲みの閉じた囲みの並び（行末は文毎に積み，融合する境界の物は空白を挟まずに並べる）
			if(IsClosedBlockRun(Record, Record.Notation)) {
				for(size_t Idx = 0; Idx < Lines.size(); ++Idx) {
					// 開始記号・終端記号だけの行に当たる空の論理行は閉じた囲みにしない
					if(Lines[Idx].empty() || Lines[Idx] == Run) continue;
					// 続きの囲みも，最初の囲みの説明対象を示す記号の一部の頭を継ぐ
					const std::string Line =
					Run.empty() || IsGluedLine(Idx) ? std::string(Lines[Idx]) : GetHeadedLine(std::string(Run).append(Lines[Idx]), Run);
					Output.append(Output.empty() || Record.Format.IsTokenJoint ? "" : Record.Kind == CommentKind::OwnLine ? "\n" : " ").append(
						Single(Line, IsGluedLine(Idx) || !Run.empty())
					);
				}
				// 閉じた囲みの並びの返戻
				return Output;
			}
			// 開始・終端記号の行は本文の空の論理行とは別に合成し，一般の囲みへドキュメントの枠を補わない
			// 本文の無い囲みは，開始記号の行と分ける論理行を持たない（整形仕様 8.3）
			const bool ShouldSeparateOpener = Record.Format.ShouldSeparateOpener && (!Text.empty() || Record.Format.HasSummaryPlaceholder);
			Output.append(Opener);
			for(size_t Idx = 0; Idx < Lines.size(); ++Idx) {
				if(!Idx && !ShouldSeparateOpener) Output.append(Lines[Idx].empty() || IsGluedLine(Idx) ? "" : " ").append(Lines[Idx]);
				else {
					Output.append("\n *");
					if(!Lines[Idx].empty()) Output.append(" ").append(Lines[Idx]);
				}
			}
			// 本文が１行へ減っても，投影済の囲み内の改行条件を失わない
			Output.append(
				Record.Format.ShouldSeparateCloser || Lines.size() == 1 && Record.Format.ShouldSeparateLogicalLines && !ShouldSeparateOpener ?
				"\n " :
				" "
			).append(Closer);
			// 継続行の `*` を持つ囲みの返戻
			return Output;
		}
		for(size_t Idx = 0; Idx < Lines.size(); ++Idx) {
			if(Idx) Output += '\n';
			Output.append(Opener);
			// 記号の一部の頭に密着する行の区切空白を省く（記号・タブで始まる本文も区切空白の後に置く）
			if(!Lines[Idx].empty()) Output.append(IsGluedLine(Idx) ? "" : " ").append(Lines[Idx]);
		}
		// 行記法の返戻
		return Output;
	}

	/**
	 * 本文を保持出来る出力記法と変方の取得関数
	 * 囲みに入れれない本文は，同じドキュメント形式と説明対象を持つ行記法で表す
	 * 囲みのドキュメントへ揃える行形式のドキュメントは，本文を保持出来る場合に１つの囲みへ揃える
	 * 採用する囲みのドキュメントと同じドキュメント形式の別の囲み（C / C++ の感嘆符付の囲み）は其のドキュメントの記法へ揃える
	 * 行毎の記号を持たない埋込ドキュメントと，採用しない一般の行記法は通常コメントの記法へ揃える（行コメントが別の記法・登録形に為る物は除く）
	 * 其の他は入力の記法の儘とする（入力の記法は記録に残し，配置に依る通常コメントの行形式は配置の段が選ぶ，整形仕様 5.3 の記法はドキュメントの形式を持たない為に入力の記号を保つ）
	 * 本文のバイト数 N，記法の登録語数 W に対し O((W + 1)(N + 1))
	 * @param Record 記法の定義を記録したコメントの記録
	 * @return 本文を保持する出力記法と変方
	 * @throws FormatLimitExceeded 記法の定義を記録して居ない場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	CommentOutput CommentRepository::OutputOf(const CommentRecord &Record) {
		const NotationRules &Rules = GetRulesOf(Record);
		// 囲みに入れれない本文を保つ，同じ形式と説明対象を持つ行記法の選択
		if(Record.Format.InputDocument && IsBlockNotation(Record.Notation) && !CanFrame(Rules, Record.Text)) {
			if(
				const std::optional<CommentNotation> Line =
				FindDocNotation(Rules, *Record.Format.InputDocument, Rules.IsInnerDoc(Record.Notation), false)
			// 同じ形式と説明対象を保つ行記法の返戻
			) return {OutputChange::DocLine, *Line};
		}
		if(IsBlockLineDoc(Record) && CanFrame(Rules, Record.Text)) {
			// 囲みのドキュメントへ揃える行形式のドキュメントの返戻
			return {OutputChange::Frame, Rules.GetAdoptedFormOf(CommentUse::Doc, Rules.IsInnerDoc(Record.Notation))->Notation};
		}
		// 採用する囲みのドキュメントと同じドキュメント形式の別の囲みの独立した説明のドキュメント（C / C++ のメンバーの後の `///<`，`//!<` は行末のドキュメントで除く）の返戻
		if(
			const CommentOutputForm *const Doc = Rules.GetAdoptedFormOf(CommentUse::Doc, Rules.IsInnerDoc(Record.Notation));
			Record.Kind == CommentKind::OwnLine && !IsMemberDoc(Rules, Record) && Doc && IsBlockNotation(Doc->Notation) &&
			IsBlockNotation(Record.Notation) && Record.Notation != Doc->Notation && Record.Format.InputDocument &&
			Record.Format.InputDocument == Rules.GetDocFormOf(Doc->Notation) && !Record.Format.ShouldAttachFirstLine
		) return {OutputChange::DocNotation, Doc->Notation};
		// 空の論理行も記号付の行で表し，行コメントが別の記法・登録形に為らない埋込ドキュメントと，採用しない一般の行記法の返戻（整形仕様 5.1, 5.3, 8.3, 8.5）
		if(
			const CommentOutputForm *const Plain = Rules.GetAdoptedFormOf(CommentUse::Plain);
			Plain && (
				Record.Notation == CommentNotation::RubyEmbeddedDocument ||
				GetLinePlacementOf(Record, false) == LinePlacement::OtherLine && !Rules.GetDocFormOf(Record.Notation)
			)
		) {
			CommentRecord Line = Record;
			Line.Notation = Plain->Notation;
			// 通常コメントの行のテキストに為る記録の返戻
			if(IsPlainLineText(Rules, Compose(Line), Plain->Notation, Record.Format.CanBeEncodingHeader)) {
				return {OutputChange::PlainLine, Plain->Notation};
			}
		}
		// 入力の記法の儘の記録の返戻
		return {OutputChange::None, Record.Notation};
	}

	/**
	 * 継続行の装飾と区切空白の長さの取得関数
	 * 最初の空でない行で `*` と区切空白を確認し，続く行では同じ装飾を読む
	 * 行末の区切空白を除いて `*` だけが２つ以上並ぶ行は本文との区切空白の有無を示さない為，装飾の確認に使わない
	 * 行頭の `*` と行頭・行末の区切空白のバイト数 N に対し O(N + 1)
	 * @param Line 行頭のインデントを除いた継続行
	 * @param Mark 継続行の頭の `*` を除く読み
	 * @param IsDecorated 最初の装飾を確認済か（装飾を確認した時に `true` を記録する）
	 * @return 装飾と区切空白の長さ（空の行と入れ子のコメントを閉じる行は０，装飾の揃わない行は無い）
	 */
	std::optional<size_t> CommentRepository::GetDecorationWidth(
		const std::string_view Line,
		const LineMark Mark,
		bool &IsDecorated
	) {
		// 空の行と，入れ子のコメントを閉じる行は装飾の揃方を変えない事の返戻
		if(Line.empty() || Line.starts_with("*/")) return 0;
		// 継続記号の無い行の返戻
		if(!Line.starts_with('*')) return std::nullopt;
		size_t Stars = Line.find_first_not_of('*');
		// 入れ子の終端の星は継続記号に含めない
		if(Stars < Line.size() && Line[Stars] == '/') --Stars;
		// 装飾の確認に使わない `*` だけの行の継続記号の長さの返戻
		if(Stars != 1 && Line.size() > 1 && TrimLeadingSeparator(Line.substr(std::min(Stars, Line.size()))).empty()) return 1;
		const size_t MarkWidth = Mark == LineMark::Run && Line.size() > 1 ? Stars : 1;
		const std::string_view AfterStar = TrimLeadingSeparator(Line.substr(MarkWidth));
		// 最初の継続記号が本文と密着して居る行の返戻
		if(!IsDecorated && Line.size() > 1 && AfterStar.size() == Line.size() - MarkWidth) return std::nullopt;
		IsDecorated = true;
		// 継続記号と其の区切空白の長さの返戻
		return Line.size() - AfterStar.size();
	}

	/**
	 * 字の並びの後の桁数の取得関数（整形仕様 8.4.4 の CommonMark の見出行）
	 * 水平タブは４桁毎の桁へ進め，本文の字である全角スペースも見出のインデントに収まらない同じ桁へ進める
	 * 並びのバイト数 N に対し O(N + 1)
	 * @param Head 桁を数える字の並び
	 * @param Width 並びの始まりの桁数
	 * @return 並びの後の桁数
	 */
	uint32_t CommentRepository::GetIndentWidth(std::string_view Head, uint32_t Width) {
		for(; !Head.empty(); Head.remove_prefix(1)) {
			// UTF-8 の２バイト目以降は字を始めない
			if((static_cast<unsigned char>(Head.front()) & 0XC0) == 0X80) continue;
			Width = Head.starts_with('\t') || Head.starts_with("　") ? Width / 4 * 4 + 4 : Width + 1;
		}
		// 並びの後の桁数の返戻
		return Width;
	}

	/**
	 * 囲みの内側の論理行の取得関数
	 * 開始記号の後と終端記号の前の区切空白，継続行のインデントを除く
	 * 装飾を確認した時だけ，飾りの `*` と其の後の区切空白も除く（行毎に除く処理系は `*` で始まる継続行，其の他は継続行全体で確認する）
	 * 飾りの `*` の後は其の行を記号の後のテキストとし，飾りの無い継続行は行頭の空白を除いた後のテキストとする
	 * コード例の判定は，物理行のインデントと継続記号を除いた本文で行う
	 * 囲みの内側のバイト数 N とコード例の判定費用 Q に対し O(N + Q + 1)
	 * @param Rules 投影済の記法
	 * @param Interior 開始記号と終端記号の間
	 * @param Form ドキュメントの記法の囲みのドキュメント形式（通常コメントの囲みは無）
	 * @param Mark 継続行の頭の `*` を除く読み（ドキュメントでない囲みは全ての継続行に在る時だけ除く）
	 * @param Heading 見出行のインデントを数える起点
	 * @param Column 囲みの内側の始まりの桁数
	 * @param Indents 物理行毎のインデントの桁数の追加先（見出行を読まなければ加えない）
	 * @return 論理行（開始記号・終端記号だけの行は空の行）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::vector<std::string> CommentRepository::GetBlockLines(
		const NotationRules &Rules,
		const std::string_view Interior,
		const std::optional<DocumentFormId> Form,
		const LineMark Mark,
		const HeadingIndent Heading,
		const uint32_t Column,
		std::vector<uint32_t> &Indents
	) {
		// 論理行へ変換する本文の準備
		std::optional<LexemeReading> Reading;
		if(Rules.ShouldDecodeUnicodeEscapes && Interior.find("\\u") != std::string_view::npos) {
			Reading = ParseAdapter::ReadUnicodeEscapes(Interior);
		}
		const std::string_view ReadText = Reading ? std::string_view(Reading->Text) : Interior;
		// 元の物理行で囲みの枠を識別し，展開が作る改行はコード例の判定後に分ける
		std::vector<std::string_view> Physical;
		bool HasEscapedBreak = false;
		for(size_t Cursor = 0;;) {
			size_t End = std::min(ReadText.find_first_of("\r\n", Cursor), ReadText.size());
			while(End < ReadText.size()) {
				const bool IsEscaped = Reading && Reading->OriginalOffsets[End + 1] - Reading->OriginalOffsets[End] > 1;
				HasEscapedBreak = HasEscapedBreak || IsEscaped;
				if(!IsEscaped && ReadText[End] == '\n') break;
				End = std::min(ReadText.find_first_of("\r\n", End + 1), ReadText.size());
			}
			Physical.push_back(ReadText.substr(Cursor, End - Cursor));
			if(End == ReadText.size()) break;
			Cursor = End + 1;
		}
		// 最初の空でない継続行の `*` と区切空白，及び継続行全体の揃った装飾を確認する（行毎に除く処理系では，`*` の無い継続行は他の行の飾りの読みを変えない）
		bool IsDecorated = false, CanDecorate = true;
		for(size_t Idx = 1; Idx < Physical.size(); ++Idx) {
			const std::string_view Line = TrimLeadingSeparator(Physical[Idx]);
			if((Mark == LineMark::Frame || Line.starts_with('*')) && !GetDecorationWidth(Line, Mark, IsDecorated)) {
				IsDecorated = false;
				CanDecorate = false;
				break;
			}
		}
		std::vector<std::string> Lines;
		Lines.reserve(Physical.size());
		// 物理行毎の，インデントとして数える本文の前の字の並び
		std::vector<std::string_view> Heads;
		// 枠を除いた本文だけがコード例の判定へ進み，展開済の文字と元の綴りの対応を継ぐ
		std::string Body;
		LexemeReading Logical;
		if(HasEscapedBreak) {
			Body.reserve(Interior.size());
			Logical.Text.reserve(ReadText.size());
			Logical.OriginalOffsets.reserve(Reading->OriginalOffsets.size());
		}
		for(size_t Idx = 0; Idx < Physical.size(); ++Idx) {
			// 行頭の空白と，飾りの `*` 及び其の後の区切空白の除去
			std::string_view Line = TrimLeadingSeparator(Physical[Idx]);
			std::string_view Blanks = Physical[Idx].substr(0, Physical[Idx].size() - Line.size());
			const bool HasMark = Idx && IsDecorated && Line.starts_with('*');
			if(HasMark) {
				Blanks = Line.substr(0, *GetDecorationWidth(Line, Mark, IsDecorated));
				Line.remove_prefix(Blanks.size());
				Blanks.remove_prefix(std::min(Blanks.find_first_not_of('*'), Blanks.size()));
			}
			if(Heading == HeadingIndent::Row) Blanks = Physical[Idx].substr(0, Physical[Idx].size() - Line.size());
			if(Heading == HeadingIndent::Mark && !HasMark) Blanks = {};
			if(Heading != HeadingIndent::None) Heads.push_back(Blanks);
			if(Idx + 1 == Physical.size()) Line = TrimTrailingSeparator(Line);
			const size_t Begin = Line.data() - ReadText.data(), End = Begin + Line.size();
			const size_t RawBegin = Reading ? Reading->OriginalOffsets[Begin] : Begin;
			Lines.emplace_back(Interior.substr(RawBegin, (Reading ? Reading->OriginalOffsets[End] : End) - RawBegin));
			if(HasEscapedBreak) {
				if(Idx) {
					Logical.Text += '\n';
					Logical.OriginalOffsets.push_back(Body.size());
					Body += '\n';
				}
				const size_t Offset = Body.size();
				Logical.Text.append(Line);
				Body.append(Lines.back());
				for(size_t At = Begin; At < End; ++At) Logical.OriginalOffsets.push_back(Offset + Reading->OriginalOffsets[At] - RawBegin);
			}
		}
		// 処理系が各行から除くインデント（Doxygen は物理行の桁，他は空白の字数で数える）
		const bool IsRow = Heading == HeadingIndent::Row;
		size_t Removed = Heading == HeadingIndent::Mark ? 1 : std::string_view::npos;
		for(size_t Idx = 0; Heading != HeadingIndent::Mark && Idx < Heads.size(); ++Idx) if(!Lines[Idx].empty()) {
			const size_t Blanks = std::min(Heads[Idx].find_first_not_of(" \t"), Heads[Idx].size());
			Removed = std::min<size_t>(Removed, IsRow ? GetIndentWidth(Heads[Idx], Idx ? 0 : Column) : Blanks);
			if(Heading == HeadingIndent::First) break;
		}
		// 除いた後の本文の始まりの桁（除く桁を跨ぐ水平タブは，越えた分の空白を残す）
		for(size_t Idx = 0; Idx < Heads.size(); ++Idx) {
			std::string_view Head = Heads[Idx];
			size_t Position = IsRow && !Idx ? Column : 0;
			for(; !Head.empty() && Position < Removed; Head.remove_prefix(1)) {
				Position = IsRow ? GetIndentWidth(Head.substr(0, 1), static_cast<uint32_t>(Position)) : Position + 1;
			}
			Indents.push_back(GetIndentWidth(Head, static_cast<uint32_t>(Position - std::min(Position, Removed))));
		}
		// 翻訳段階の改行が無い本文に対する物理行から確定した論理行の返戻
		if(!HasEscapedBreak) return Lines;
		Logical.OriginalOffsets.push_back(Body.size());
		// 元の枠への参照と転写済の行を破棄し，枠を除いた本文だけをコード例の判定へ渡す
		Physical.clear();
		Lines.clear();
		Reading.reset();
		// 文区切で行頭に出る囲みのコード例の開きも，本文構造と同じ読みで保持範囲とする（分ける位置は使わない）
		std::vector<std::pair<size_t, size_t>> FenceSplits;
		const std::vector<unsigned char> Protected = CommentNormalizer::GetCodeMask(
			Rules,
			Logical.Text,
			Form.has_value(),
			!Form || Rules.IsReadingFences(Form),
			nullptr,
			&FenceSplits
		);
		const std::string_view Text = Logical.Text;
		// 元の物理行の枠は除去済の為，展開が作った継続行だけで装飾を判定する
		std::vector<size_t> DecorationWidths;
		bool IsGenerated = false;
		for(size_t Cursor = 0;;) {
			size_t End = std::min(Text.find_first_of("\r\n", Cursor), Text.size());
			while(End < Text.size()) {
				if(
					const bool IsEscaped = Logical.OriginalOffsets[End + 1] - Logical.OriginalOffsets[End] > 1;
					IsEscaped ? !Protected[End] : Text[End] == '\n'
				) break;
				End = std::min(Text.find_first_of("\r\n", End + 1), Text.size());
			}
			Physical.push_back(Text.substr(Cursor, End - Cursor));
			DecorationWidths.push_back(0);
			if(IsGenerated) {
				Physical.back() = TrimLeadingSeparator(Physical.back());
				// 行毎に除く処理系では，`*` の無い継続行は飾りの読みを変えない
				if(Mark == LineMark::Frame || Physical.back().starts_with('*')) {
					if(const std::optional<size_t> Width = GetDecorationWidth(Physical.back(), Mark, IsDecorated)) DecorationWidths.back() = *Width;
					else CanDecorate = false;
				}
			}
			if(End == Text.size()) break;
			Cursor = End + 1;
			IsGenerated = Logical.OriginalOffsets[Cursor] - Logical.OriginalOffsets[End] > 1;
			if(Text[End] == '\r' && Cursor < Text.size() && Text[Cursor] == '\n') {
				IsGenerated = Logical.OriginalOffsets[Cursor + 1] - Logical.OriginalOffsets[Cursor] > 1;
				++Cursor;
			}
		}
		for(size_t Idx = 0; Idx < Physical.size(); ++Idx) {
			std::string_view Line = Physical[Idx];
			if(CanDecorate && IsDecorated) Line.remove_prefix(DecorationWidths[Idx]);
			const size_t Begin = Line.data() - Text.data();
			Lines.emplace_back(
				Body.substr(Logical.OriginalOffsets[Begin], Logical.OriginalOffsets[Begin + Line.size()] - Logical.OriginalOffsets[Begin])
			);
		}
		// 論理行の返戻
		return Lines;
	}

	/**
	 * 記号の一部の頭と本文の間の区切空白を揃えた論理行の取得関数（整形仕様 8.5）
	 * 頭は記号の一部の為，頭と本文の間も区切の有無・個数・混在に依らず半角スペース１つとする
	 * 行と記号の頭のバイト数の和 N に対し O(N + 1)
	 * @param Line 頭で始まる論理行
	 * @param Head 記号の一部の頭
	 * @return 頭と区切空白と本文を繋いだ論理行
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::string CommentRepository::GetHeadedLine(const std::string_view Line, const std::string_view Head) {
		// 記号の頭の後の区切空白の除去
		const std::string_view Rest = TrimLeadingSeparator(Line.substr(Head.size()));
		// 頭の後に本文が在れば半角スペース１つを挟んだ論理行の返戻
		return std::string(Head).append(Rest.empty() ? "" : " ").append(Rest);
	}

	/**
	 * グループを纏める記法の取得関数（整形仕様 4.3, 8.3, 8.5）
	 * 配置の段が採用する行記法で置く記録は出力で隣接する其の記法のグループと並ぶ為に採用する行記法とし，其の他は出力記法とする（囲みの記法はグループを作らない）
	 * 囲みのドキュメントへ揃える行形式のドキュメントは，行毎に揃えるかを決めず入力の記法で纏める（投影が１つのドキュメントの記録へ統合する行と同じグループ）
	 * 本文のバイト数 N，記法の登録語数 W に対し O((W + 1)(N + 1))
	 * @param Record 記法の定義を記録し本文を分解したコメントの記録
	 * @param IsDoc 配置先の説明対象が確定したドキュメントの記録か
	 * @return グループを纏める記法
	 * @throws FormatLimitExceeded 記法の定義を記録して居ない場合（フォーマッターの不具合）
	 */
	CommentNotation CommentRepository::GetGroupNotationOf(const CommentRecord &Record, const bool IsDoc) {
		// 配置に採用する記法の選択
		if(GetLinePlacementOf(Record, IsDoc) != LinePlacement::None) {
			// 採用する行記法で置く記録の採用記法の返戻
			return GetRulesOf(Record).GetAdoptedFormOf(CommentUse::Plain)->Notation;
		}
		const OutputChange Change = Record.Output ? Record.Output->Transformation : OutputChange::None;
		// 囲みのドキュメントへ揃える行形式のドキュメントの入力の記法と，其の他の出力記法の返戻
		return Change == OutputChange::Frame ? Record.Notation : GetOutputNotationOf(Record);
	}

	/**
	 * 本文世代の出力記法の確定関数
	 * 本文長 B と登録語数 W に対し O((W + 1)(B + 1))
	 * @param Record 記法・本文を確定した記録
	 * @throws FormatLimitExceeded 記法の定義が無い場合
	 * @throws std::bad_alloc 変換する本文のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	void CommentRepository::ResolveOutput(CommentRecord &Record) {
		// 本文世代の出力記法の確定
		Record.StructureIndex.reset();
		CommentOutput Output;
		// 記法を保つのは入力がドキュメントの記法の記録だけとし，其の他の記録は通常コメントの記法を選ぶ（整形仕様 5.3.1, 8.4.8, 8.5.2）
		if(Record.ShouldKeepNotation && GetRulesOf(Record).GetDocFormOf(Record.Notation)) Output.Notation = Record.Notation;
		else Output = OutputOf(Record);
		Output.ShouldAttachFirstLine = Record.Format.ShouldAttachFirstLine;
		switch(Output.Transformation) {
		case OutputChange::Frame:
			Output.ShouldAttachFirstLine = false;
			break;
		case OutputChange::None:
		case OutputChange::DocLine:
		case OutputChange::DocNotation:
		case OutputChange::PlainLine:
			break;
		}
		Record.Output = std::move(Output);
		// 終了
		return;
	}

	/**
	 * 内側のドキュメントに対応する外側の記法の取得関数（整形仕様 8.4，8.5）
	 * 同じドキュメント形式と囲みの有無を持つ外側の記法を選ぶ
	 * 記法の登録数 F に対し O(F)
	 * @param Record 内側のドキュメントの記録
	 * @return 対応する外側の記法
	 * @throws FormatLimitExceeded 記法の定義が無いか，同じ形式の外側の記法が無い場合（フォーマッターの不具合）
	 */
	CommentNotation CommentRepository::GetOuterNotationOf(const CommentRecord &Record) {
		// 同じ形式と囲みの有無を持つ外側の記法の探索
		const std::optional<CommentNotation> Outer = Record.Format.InputDocument ?
		FindDocNotation(GetRulesOf(Record), *Record.Format.InputDocument, false, IsBlockNotation(Record.Notation)) :
		std::nullopt;
		if(!Outer) throw FormatLimitExceeded("an inner documentation has no outer notation", FailureReason::FormatterDefect);
		// 対応する外側の記法の返戻
		return *Outer;
	}

	/**
	 * 説明対象の前へ置く内側のドキュメントの出力記法の確定関数（整形仕様 8.4，8.5）
	 * 本体の中に行を持てない内側のドキュメントは，同じドキュメント形式と囲みの有無を持つ外側の記法の記録と同じ出力記法を選ぶ
	 * 記法の登録数 F，本文長 B と登録語数 W に対し O(F + (W + 1)(B + 1))
	 * @param Record 記法・本文を確定した内側のドキュメントの記録
	 * @throws FormatLimitExceeded 記法の定義が無いか，同じ形式の外側の記法が無い場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 変換する本文のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	void CommentRepository::ResolveOuterOutput(CommentRecord &Record) {
		// 外側の記法の記録としての出力記法の確定（入力の記法は記録に残す）
		CommentRecord Placed = Record;
		Placed.Notation = GetOuterNotationOf(Record);
		ResolveOutput(Placed);
		if(Placed.Output->Transformation == OutputChange::None) Placed.Output->Transformation = OutputChange::DocNotation;
		Record.StructureIndex.reset();
		Record.Output = std::move(Placed.Output);
		// 終了
		return;
	}

	/**
	 * 原文の形のテキストから記号と区切空白を除いた本文への分解関数（整形仕様 4.2，5.3）
	 * 区切空白は記号と本文の間の半角スペース・全角スペース・タブの並びとする
	 * 区切空白の無い本文の内，記号の一部の頭（前のメンバーのドキュメント）に密着する本文は密着として記録する
	 * インデントは記号の前に置く物で本文に持たない為，各論理行の行頭の空白を除く（本文は記法に依らない）
	 * 行毎の記号を持たない埋込ドキュメントは物理行毎の論理行とする（開始記号・終端記号だけの行は空の行）
	 * 原文のバイト数 N，開始記号の行の行頭からのバイト数 P，記法の登録語数 W に対し O((W + 1)(N + 1) + P)
	 * @param Record テキストを本文に持つコメントの記録（本文・密着・改行の有無を書き換える）
	 * @param Preceding コメントの前の原文（囲みの開始記号の行の桁だけを読む）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws FormatLimitExceeded 記法の定義を記録して居ない場合（フォーマッターの不具合）
	 */
	void CommentRepository::Decompose(CommentRecord &Record, const std::string_view Preceding) {
		// 原文のテキストと記法の分解条件の取得
		const std::string Raw = std::move(Record.Text);
		const std::string_view View = Raw, Opener = GetOpenerOf(Record.Notation);
		Record.StructureIndex.reset();
		Record.Text.clear();
		Record.Format.ShouldAttachFirstLine = false;
		Record.Format.ShouldSeparateLogicalLines = View.find('\n') != std::string_view::npos;
		Record.Format.ShouldSeparateOpener = false;
		Record.Format.ShouldSeparateCloser = false;
		Record.Format.LineIndents.clear();
		Record.Format.UnseparatedLines.clear();
		const std::string_view Closer = GetCloserOf(Record.Notation);
		const NotationRules &Rules = GetRulesOf(Record);
		// 其の記法で書くドキュメントの定義（ドキュメントに使わない記法は末尾）
		const std::vector<DocumentNotation>::const_iterator Doc =
		std::ranges::find(Rules.DocumentForms, Record.Notation, &DocumentNotation::Notation);
		const HeadingIndent Heading =
		Record.Format.InputDocument && Doc != Rules.DocumentForms.end() ? Doc->Heading : HeadingIndent::None;
		if(Record.Notation == CommentNotation::RubyEmbeddedDocument) {
			// 物理行毎の論理行（開始記号の行の残り，本文の行，行頭の終端記号の行の残り）
			std::vector<std::string_view> Lines;
			for(size_t Cursor = std::min(Opener.size(), View.size());;) {
				const size_t End = std::min(View.find('\n', Cursor), View.size());
				Lines.push_back(View.substr(Cursor, End - Cursor));
				if(End == View.size()) break;
				Cursor = End + 1;
			}
			// ２行目以降の最後の行が空白か行末の続く行頭の終端記号で始まるか
			if(Lines.size() > 1 && IsLineHeadWord(Lines.back(), Closer)) Lines.back().remove_prefix(Closer.size());
			for(size_t Idx = 0; Idx < Lines.size(); ++Idx) {
				std::string_view Line = Lines[Idx];
				// 開始記号・終端記号の後の区切空白と，本文の行のインデントの除去
				Line = TrimLeadingSeparator(Line);
				Record.Text.append(Idx ? "\n" : "").append(Line);
			}
			// 埋込ドキュメントの本文の分解の終了
			return;
		}
		if(IsBlockNotation(Record.Notation) && View.size() >= Opener.size() + Closer.size() && View.ends_with(Closer)) {
			std::string_view Interior = GetBlockInterior(Record.Notation, View);
			// 開始記号に続く星の列を許し，星を連続して除く形式では，両端の星の列を枠として読む
			if(Rules.CanDocBlockStartWithStar && Doc != Rules.DocumentForms.end() && Doc->Mark == LineMark::Run) {
				Interior.remove_prefix(std::min(Interior.find_first_not_of('*'), Interior.size()));
				Interior = Interior.substr(0, Interior.find_last_not_of('*') + 1);
			}
			const std::string_view Head = GetSymbolHeadOf(Record, Interior);
			Record.Format.ShouldAttachFirstLine = !Head.empty();
			// ドキュメントの記法では，其の処理系が継続行の `*` を除く条件で読む
			// 開始記号の行の桁は２行以上の囲みだけが他の行と比べる（１つの物理行から始まる物は１つ迄の為，行頭からの走査を重ねない）
			const bool HasColumn = Heading == HeadingIndent::Row && Record.Format.ShouldSeparateLogicalLines;
			const std::string_view Row = HasColumn ? Preceding.substr(Preceding.rfind('\n') + 1) : std::string_view();
			std::vector<std::string> Lines = GetBlockLines(
				Rules,
				Interior,
				Record.Format.InputDocument,
				Record.Format.InputDocument && Doc != Rules.DocumentForms.end() ? Doc->Mark : LineMark::Frame,
				Heading,
				GetIndentWidth(Row, 0) + static_cast<uint32_t>(Opener.size()),
				Record.Format.LineIndents
			);
			Record.Format.ShouldSeparateLogicalLines = Record.Format.ShouldSeparateLogicalLines || Lines.size() > 1;
			Record.Format.ShouldSeparateOpener = Lines.size() > 1 && Lines.front().empty();
			Record.Format.ShouldSeparateCloser = Lines.size() > 1 && Lines.back().empty();
			// 記号の一部の頭と本文の間の区切空白
			if(!Head.empty()) Lines.front() = GetHeadedLine(Lines.front(), Head);
			for(const std::string &Line : Lines) Record.Text.append(Line).push_back('\n');
			Record.Text.pop_back();
			// 囲みの本文の分解の終了
			return;
		}
		// 行記法の行毎の記号と区切空白の除去
		for(size_t Cursor = 0, Idx = 0;; ++Idx) {
			const size_t End = std::min(View.find('\n', Cursor), View.size());
			std::string_view Line = View.substr(Cursor, End - Cursor);
			if(Line.starts_with(Opener)) Line.remove_prefix(Opener.size());
			// 記号と本文の間の空白の並び（区切空白）の除去と，区切空白の無い本文の密着の記録（記号の一部の頭だけを密着させる）
			const std::string_view Body = TrimLeadingSeparator(Line);
			if(Body.size() == Line.size() && !Line.empty()) Record.Format.UnseparatedLines.push_back(static_cast<uint32_t>(Idx));
			if(Heading != HeadingIndent::None) {
				// 記号との区切の空白１つの後の桁
				const std::string_view Blanks = Line.substr(0, Line.size() - Body.size());
				Record.Format.LineIndents.push_back(GetIndentWidth(Blanks.substr(std::min<size_t>(Blanks.size(), 1)), 0));
			}
			if(Body.size() == Line.size() && !Cursor && !Line.empty()) {
				Record.Format.ShouldAttachFirstLine = !GetSymbolHeadOf(Record, Line).empty();
			}
			Line = Body;
			// 記号の一部の頭で始まる最初の論理行の区切空白の統一
			if(!Cursor && Record.Format.ShouldAttachFirstLine) Record.Text.append(GetHeadedLine(Line, GetSymbolHeadOf(Record, Line)));
			else Record.Text.append(Line);
			if(End == View.size()) break;
			Record.Text.push_back('\n');
			Cursor = End + 1;
		}
		// 終了
		return;
	}

	/**
	 * 記録への記法の定義と入力のドキュメント形式の記録関数（整形仕様 4.2）
	 * ドキュメントに使う記法には其のドキュメント形式を記録し，ドキュメントに使わない記法には記録しない
	 * ドキュメント形式の登録数 D に対し O(D + 1)
	 * @param Rules 共有する言語の記法の定義
	 * @param Record 記法を定めた記録
	 */
	void CommentRepository::AttachRules(const NotationRules &Rules, CommentRecord &Record) {
		// 共有する記法の定義とドキュメント形式の確定
		Record.Format.Rules = &Rules;
		Record.Format.InputDocument = Rules.GetDocFormOf(Record.Notation);
		// 終了
		return;
	}

	/**
	 * 入力の読取と出力の行形式が共有する行コメントの終端の判定関数
	 * 本文のバイト数 N，終端の登録数 W に対し O(W(N + 1))
	 * @param Rules 記法の定義
	 * @param Text 照合するテキスト
	 * @return LF 以外の行コメントの終端を含む場合 `true`
	 */
	bool CommentRepository::HasLineCommentBreak(const NotationRules &Rules, const std::string_view Text) {
		// 登録された終端を含むかの返戻
		return std::ranges::any_of(
			Rules.LineCommentBreaks,
			[Text](const std::string_view Break) -> bool {
				// 終端の綴りとの一致の返戻
				return Text.find(Break) != std::string_view::npos;
			}
		);
	}

	/**
	 * 論理行の本文を行コメントで保てるかの判定関数（整形仕様 8.5，8.6）
	 * 行コメントの本文を行の途中で終えるテキスト・改行（トークン化前に展開する Unicode のエスケープで書いた物を含む）と，行末で次の行を繋ぐテキストを持つ本文は保てない
	 * 本文のバイト数 N，記法の登録語数 W に対し O((W + 1)(N + 1))
	 * @param Rules 投影済の記法
	 * @param Body 論理行の本文
	 * @param IsDecoded 既にトークン化前のエスケープを展開したテキストか
	 * @return 行コメントの本文として同じ行で終わるなら `true`
	 */
	bool CommentRepository::CanHoldInLineComment(const NotationRules &Rules, const std::string_view Body, const bool IsDecoded) {
		// 行を終えるテキスト・繋ぐテキストの返戻
		if(
			!Rules.LineCommentTerminator.empty() && Body.find(Rules.LineCommentTerminator) != std::string_view::npos ||
			HasLineCommentBreak(Rules, Body) || GetEndingSpliceWidth(Body, Rules.LineSplices)
		) return false;
		// トークン化前に LF，CR へ展開するエスケープを持たず行コメントで保てるかの返戻
		return IsDecoded || !Rules.ShouldDecodeUnicodeEscapes || !ParseAdapter::HasEscapedLineBreak(Body);
	}

	/**
	 * グループの所属の取得関数（整形仕様 4.3，8.3）
	 * 投影が記録した原文で続く独立行の説明のコメントの並び（同じアンカーの同じ側で空白だけを挟む物）を，ドキュメントの位置に従うグループを纏める記法の同じ続き毎のグループに分ける
	 * 前のメンバーのドキュメントは，後の宣言のドキュメントと説明対象が違う為に，互いのグループを分ける（整形仕様 8.1.2）
	 * 記録の数 C に対し O(C + 256)（整列は２つのキーの基数ソート）
	 * @param Records 記録の並び
	 * @param IsDocs 記録毎のドキュメントの位置に在る独立した記録か
	 * @return 記録毎のグループ（並びに属さない記録は `NoCommentGroup`）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws FormatLimitExceeded 記法の定義を記録して居ない場合（フォーマッターの不具合）
	 */
	std::vector<CommentGroupId> CommentRepository::MembershipOf(
		const std::span<const CommentRecord> Records,
		const BoolView IsDocs
	) {
		// 原文のグループと順に従う記録の整列
		std::vector<size_t> Order;
		Order.reserve(Records.size());
		for(size_t Idx = 0; Idx < Records.size(); ++Idx) if(Records[Idx].Format.Group != NoCommentGroup) Order.push_back(Idx);
		StableOrder::ByKey(
			std::span(Order),
			[&Records](const size_t Idx) -> std::array<size_t, 2> {
				return {Records[Idx].Format.Group, Records[Idx].OriginalOrder};
			}
		);
		std::vector<CommentGroupId> Groups(Records.size(), NoCommentGroup);
		CommentGroupId Next = 0;
		CommentNotation PrevNotation = {};
		bool IsPrevMember = false;
		// 並びの中のグループを纏める記法の同じ続き（囲みの記法は単独）
		for(size_t Pos = 0; Pos < Order.size(); ++Pos) {
			const size_t Idx = Order[Pos];
			const CommentNotation Notation = GetGroupNotationOf(Records[Idx], IsDocs[Idx]);
			const bool IsMember = IsMemberDoc(GetRulesOf(Records[Idx]), Records[Idx]);
			const bool ShouldJoin =
			Pos && Records[Order[Pos - 1]].Format.Group == Records[Idx].Format.Group && !IsBlockNotation(Notation) &&
			PrevNotation == Notation && IsPrevMember == IsMember;
			Groups[Idx] = ShouldJoin ? Groups[Order[Pos - 1]] : Next++;
			PrevNotation = Notation;
			IsPrevMember = IsMember;
		}
		// 記録毎のグループの返戻
		return Groups;
	}

	/**
	 * 出力記法の記録の取得関数（整形仕様 8.5 の記法の選択）
	 * 元の記録と出力記法の本文のバイト数の和 N に対し O(N + 1)
	 * @param Record 記法の定義を記録したコメントの記録
	 * @return 出力する記法と本文を持つ記録のコピー
	 * @throws std::bad_alloc 記録又は本文のコピーに必要なメモリーを確保出来ない場合
	 */
	CommentRecord CommentRepository::GetOutputFormOf(const CommentRecord &Record) {
		// 出力記法で読む記録のコピー
		CommentRecord Output = Record;
		Output.Notation = GetOutputNotationOf(Record);
		if(Record.Output) Output.Format.ShouldAttachFirstLine = Record.Output->ShouldAttachFirstLine;
		// 出力記法の記録の返戻
		return Output;
	}

	/**
	 * アンカーのインデックスを更新済の記録から確定する関数
	 * 記録数 C に対し平均 O(C)
	 * @throws std::bad_alloc アンカーのインデックス又は記録位置の列のメモリーを確保出来ない場合
	 */
	void CommentRepository::Reindex() {
		// 所有記録のアンカーインデックスの再構築
		AnchorIdx.clear();
		for(size_t Idx = 0; Idx < Records.size(); ++Idx) AnchorIdx[Records[Idx].Anchor].push_back(Idx);
		// 終了
		return;
	}

	/**
	 * アンカーに属する記録を原文順に取得する関数
	 * @param Anchor アンカーのノード
	 * @return 本文世代と同時に確定したインデックスで引いた記録の列
	 * @throws std::bad_alloc 記録の列又は本文のコピーに必要なメモリーを確保出来ない場合
	 */
	CommentRecordList CommentRepository::Get(const NodeId Anchor) const {
		// アンカーに属する記録の収集
		CommentRecordList Result;
		if(
			const std::unordered_map<NodeId, std::vector<size_t>>::const_iterator Found = AnchorIdx.find(Anchor);
			Found != AnchorIdx.end()
		) {
			Result.reserve(Found->second.size());
			for(const size_t Idx : Found->second) Result.push_back(Records[Idx]);
		}
		// アンカーの記録の返戻
		return Result;
	}

	/**
	 * 原文順の全記録の取得関数
	 * @return 読取専用の記録の並び
	 */
	std::span<const CommentRecord> CommentRepository::GetRecords() const {
		// 記録の並びの返戻
		return Records;
	}

	/**
	 * 未判定を含む共有本文構造の取得関数
	 * O(1)
	 * @return 確定済の構造へのポインター（未判定なら `nullptr`）
	 */
	const CommentStructure *CommentRepository::GetStructure() const {
		// 未判定なら空の共有構造の返戻
		return Structure.get();
	}

	/**
	 * 所有領域の子が所有する記録の取得関数
	 * 期待値 O(1)
	 * @param Region 所有領域のノード
	 * @return 子の記録
	 * @throws std::out_of_range 所有領域の記録が無い場合
	 */
	const CommentRepository &CommentRepository::GetOwnedChild(const NodeId Region) const {
		// 所有領域の子の記録の返戻
		return *OwnedChildren.at(Region).Records;
	}

	/**
	 * 本文更新段で確定した構造の取得関数
	 * 本文構造が確定済である事を前提とする
	 * @return 配置・静的解析が共有する構造
	 */
	const CommentStructure &CommentRepository::GetOutputStructure() const {
		// 共有本文構造の返戻
		return *Structure;
	}

	/**
	 * 所属確定済の説明対象の取得関数
	 * O(1)
	 * @return 記録毎の説明対象
	 */
	std::span<const NodeId> CommentRepository::GetDocTargets() const {
		// 説明対象の返戻
		return DocTargets;
	}

	/**
	 * 配置確定済の説明対象の取得関数
	 * O(1)
	 * @return 記録毎の配置対象
	 */
	std::span<const NodeId> CommentRepository::GetPlacementTargets() const {
		// 配置対象の返戻
		return PlacementTargets;
	}

	/**
	 * 記録のアンカーから配置の段が辿るノードの所属の取得関数
	 * O(1)
	 * @return アンカーから辿るノードの所属と役割毎のノードの列（記録が無ければ空）
	 */
	const AnchorMembership &CommentRepository::GetMembership() const {
		// 所属の返戻
		return Membership;
	}

	/**
	 * 構文正規化で除いた無名トークンの移譲先毎の数の確定関数（整形仕様 8.2）
	 * 移譲の記録の内，独立したコメントの先行のアンカーを後のノードの前へ移して除いた子の無い無名のノードは移譲先のノードの前に，文中のコメントの先行のアンカーを前のノードの後へ移して除いた物は移譲先のノードの後に数える
	 * 同期の入口で１度だけ数え，同期・説明対象の取得・所属の記録が同じ表を読む
	 * 除いたノードの記録数 R に対し平均 O(R + 1)
	 * @param Syntax 正規化後の構文
	 * @throws std::bad_alloc 表のメモリーを確保出来ない場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	void CommentRepository::CountRemovedTokens(const SyntaxModel &Syntax) {
		// 構文から除かれた子の無い無名のノードの，移譲先毎の計数
		RemovedTokens.clear();
		RemovedTokensAfter.clear();
		for(const auto &[Removed, Neighbor] : RemovedNeighbors) {
			if(!Syntax.IsRemovedNode(Removed) || Syntax.IsNamed(Removed) || !Syntax.GetChildrenOf(Removed).empty()) continue;
			if(uint16_t &Count = RemovedTokens[Neighbor]; Count < std::numeric_limits<uint16_t>::max()) ++Count;
		}
		for(const auto &[Removed, Neighbor] : RemovedFollowers) {
			if(!Syntax.IsRemovedNode(Removed) || Syntax.IsNamed(Removed) || !Syntax.GetChildrenOf(Removed).empty()) continue;
			if(uint16_t &Count = RemovedTokensAfter[Neighbor]; Count < std::numeric_limits<uint16_t>::max()) ++Count;
		}
		// 終了
		return;
	}

	/**
	 * 記録のアンカーから配置の段が辿るノードの所属の記録関数（整形仕様 4.2，8.5，同期の最後に呼び，配置の段は構文を読まずに此の所属を引く）
	 * アンカーと其の祖先は根から其のアンカーへ至る経路として，其れ等の子は兄弟・前後のトークンとして記録し，文中の記録はアンカーを含む最小の文・宣言（無ければ根），空の本体の独立した記録はアンカーの部分木も記録する
	 * 役割毎のノードの列は，配置の段が行・位置で引く物（コードの境界・地の文・要素・行末迄を本文が飲むノード・囲みのコメントを置けないディレクティブの行）と，閉じないリテラルの内容で終わるエラー領域だけを全てのノードから集める
	 * 構文正規化で除いた無名トークンは，アンカーの移譲先の所属へ原文で其の前に在ったトークンの数として記録する
	 * ノード数 V，経路のノードの子の数の和 S，部分木を記録する文・宣言とアンカーの部分木の大きさの和 T，所属の数 M，アンカーを後のノードの前へ移して除いたノードの数 R に対し平均 O(V + S + T + (M + R) log(M + 1))（記録が無ければ O(1)）
	 * @param Syntax 正規化後の構文
	 * @throws std::bad_alloc 所属又は列のメモリーを確保出来ない場合
	 * @throws std::length_error 所属又は列の要素数が上限を超える場合
	 * @throws std::out_of_range 構文の照会がノード表の範囲外を参照する場合
	 */
	void CommentRepository::RecordMembership(const SyntaxModel &Syntax) {
		// 前の記録の消去
		Membership = AnchorMembership();
		// 記録の無い所有記録の終了
		if(Records.empty()) return;
		// ノードの種別の役割と性質の対応
		static constexpr std::pair<Role, uint32_t> KindTraits[] = {
			{Role::CloserToken, NodeMembership::CloserToken},
			{Role::HardLineDirective, NodeMembership::OpenDirective},
			{Role::JumpLabel, NodeMembership::Label},
			{Role::KeywordBlock, NodeMembership::KeywordBlock},
			{Role::KeywordSection, NodeMembership::KeywordSection},
			{Role::LiteralInterior, NodeMembership::LiteralInterior},
			{Role::MarkupElement, NodeMembership::MarkupElement},
			{Role::MarkupExpr, NodeMembership::MarkupExpr},
			{Role::MarkupOpen, NodeMembership::MarkupOpen},
			{Role::MemberBody, NodeMembership::MemberBody},
			{Role::PreprocBranch, NodeMembership::CondBranch},
			{Role::PreprocLine, NodeMembership::DirectiveLine},
			{Role::SelfClosingTag, NodeMembership::SelfClosingTag},
			{Role::StmtHost, NodeMembership::StmtHost},
			{Role::TransparentSection, NodeMembership::TransparentSection}
		};
		// 実際の綴りのトークンの役割と性質の対応
		static constexpr std::pair<Role, uint32_t> TokenTraits[] = {
			{Role::ClosingBraceToken, NodeMembership::ClosingBrace},
			{Role::ClosingParenToken, NodeMembership::ClosingParen},
			{Role::ClosingSquareToken, NodeMembership::ClosingSquare},
			{Role::ColonToken, NodeMembership::Colon},
			{Role::CommaToken, NodeMembership::Comma},
			{Role::StmtTerminatorToken, NodeMembership::StmtTerminator}
		};
		Membership.Root = Syntax.GetRoot();
		Membership.NodeCount = Syntax.GetNodeCount();
		// 配置の段が行・位置で引く役割毎のノードの列（何れの役割も持たない大半のノードは役割の集合の照合１度で飛ばす）
		RoleSet Listed;
		for(
			const Role Wanted :
			{
				Role::CodeBoundary,
				Role::CodeOpener,
				Role::Error,
				Role::InlineText,
				Role::InterpolatedLiteral,
				Role::MarkupElement,
				Role::OuterText
			}
		) Listed.set(static_cast<size_t>(Wanted));
		// ディレクティブの行を始めるノード（其の行に囲みのコメントを置けない記法だけが集める）
		RoleSet Directives;
		if(Syntax.GetRules().HasBlockFreeDirectives) {
			for(const Role Wanted : {Role::Preproc, Role::PreprocDirectiveClose}) Directives.set(static_cast<size_t>(Wanted));
			Listed |= Directives;
		}
		for(NodeId Id = 0; Id < Membership.NodeCount; ++Id) {
			const KindDef *const Kind = Syntax.GetNode(Id).Kind.Def;
			if(Syntax.GetNode(Id).Facts.GetExtra().DoesEndInLiteral) Membership.OpenLiterals.push_back(Id);
			if(Syntax.GetNode(Id).Facts.DoesObserveValTokens) Membership.ObservedDecls.push_back(Id);
			if(!Kind || !(Kind->Roles & Listed).any()) continue;
			if((Kind->Roles & Directives).any()) Membership.BlockFreeLines.push_back(Id);
			if(Kind->Roles.test(static_cast<size_t>(Role::CodeBoundary))) Membership.CodeBoundaries.push_back(Id);
			if(Kind->Roles.test(static_cast<size_t>(Role::CodeOpener))) Membership.CodeOpeners.push_back(Id);
			if(Kind->Roles.test(static_cast<size_t>(Role::InlineText)) || Kind->Roles.test(static_cast<size_t>(Role::OuterText))) {
				Membership.InlineTexts.push_back(Id);
			}
			if(
				Kind->Roles.test(static_cast<size_t>(Role::InterpolatedLiteral)) || Kind->Roles.test(static_cast<size_t>(Role::MarkupElement))
			) Membership.ProtectedRegions.push_back(Id);
			if(Kind->Roles.test(static_cast<size_t>(Role::Error))) Membership.OpaqueLines.push_back(Id);
		}
		enum Mark : uint8_t {Enrolled = 0X1, InSubtree = 0X2, OnPath = 0X4}; // ノード毎のマーカー（各値がマーカーの集合のビット位置を表す） // 所属を記録済 // 部分木を辿る対象 // 経路を辿り済
		std::vector<uint8_t> Marks(Membership.NodeCount, 0); // ノード毎のマーカーの和
		// 波括弧を直に持つ構文が，文・宣言の並びの本体を囲むか（並び自身か，並びを子に持つ構文か，空でも本体を波括弧で囲む構文）
		const auto IsBody = [&Syntax](const NodeId Node) -> bool {
			// 並びと本体の役割の返戻
			return Syntax.IsAny(Node, {Role::DeclSeq, Role::DirectBraceLayout, Role::DirectControlBraceLayout, Role::LambdaLiteral}) ||
			std::ranges::any_of(
				Syntax.GetChildrenOf(Node),
				[&Syntax](const NodeId Child) -> bool {
					// 並びの子かの返戻
					return Syntax.Is(Child, Role::DeclSeq);
				}
			);
		};
		// 囲みの開き・閉じの性質（本体の波括弧は括弧に数えない，整形仕様 8.2，8.5.3）
		const auto BracketOf = [&Syntax, &IsBody](const NodeId Id, const NodeId Up) -> uint32_t {
			// 丸括弧・角括弧の閉じの返戻
			if(Syntax.IsTokenRole(Id, Role::ClosingParenToken) || Syntax.IsTokenRole(Id, Role::ClosingSquareToken)) {
				return NodeMembership::BracketCloser;
			}
			// 丸括弧・角括弧の開きの返戻
			if(Syntax.IsTokenRole(Id, Role::OpeningParenToken) || Syntax.IsTokenRole(Id, Role::OpeningBracketToken)) {
				return NodeMembership::BracketOpener;
			}
			// 波括弧の閉じの返戻
			if(Syntax.IsTokenRole(Id, Role::ClosingBraceToken)) return IsBody(Up) ? NodeMembership::Trait{} : NodeMembership::BracketCloser;
			// 波括弧の開きの返戻
			if(Syntax.IsTokenRole(Id, Role::OpeningBraceToken)) return IsBody(Up) ? NodeMembership::Trait{} : NodeMembership::BracketOpener;
			// 行分割仕様 1.2 の開き・閉じの区切に当たらない事の返戻
			return 0;
		};
		// ノードの所属と性質の記録（記録済のノードは其の儘）
		const auto Enroll = [&](const NodeId Id) -> void {
			// 記録済のノードの終了
			if(Marks[Id] & Enrolled) return;
			Marks[Id] |= Enrolled;
			NodeMembership &Member = Membership.Members.emplace_back(Id, NodeMembership()).second;
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
			Member.Parent = Syntax.GetParentOf(Id);
			Member.Prev = Syntax.GetPrevSibling(Id);
			Member.Next = Syntax.GetNextSibling(Id);
			Member.First = Children.empty() ? NoNode : Children.front();
			Member.Following = Syntax.GetFollowingOf(Id);
			if(const KindDef *const Kind = Syntax.GetNode(Id).Kind.Def) {
				for(const auto &[Wanted, Trait] : KindTraits) if(Kind->Roles.test(static_cast<size_t>(Wanted))) Member.Traits |= Trait;
			}
			for(const auto &[Wanted, Trait] : TokenTraits) if(Syntax.IsTokenRole(Id, Wanted)) Member.Traits |= Trait;
			// 名前と１つの単純セレクターを成すコロンは，節の区切でない
			if(Syntax.Is(Member.Parent, Role::AttachedSelector)) Member.Traits &= ~static_cast<uint32_t>(NodeMembership::Colon);
			if(Syntax.IsNamed(Id)) {
				Member.Traits |= NodeMembership::Named;
				// 値を空白で並べる記法の，区切を挟まない値（文・宣言の並びを除く）
				if(Syntax.GetRules().IsWhitespaceSemantic && Syntax.IsNamed(Member.Prev) && !Syntax.Is(Member.Parent, Role::DeclSeq)) {
					Member.Traits |= NodeMembership::SpacedVal;
				}
			} else Member.Traits |= BracketOf(Id, Member.Parent);
			// メンバーの参照の記号の後の部分（記号の後に置けない記法では記号）
			if(Syntax.IsTokenRole(Syntax.GetRules().HasTightOperators ? Id : Member.Prev, Role::MemberAccessTail)) {
				Member.Traits |= NodeMembership::MemberAccess;
			}
			if(Syntax.IsInsertedNode(Id)) Member.Traits |= NodeMembership::Inserted;
			if(IsLiteralAnchor(Syntax, Id)) Member.Traits |= NodeMembership::LiteralAnchor;
			// 補間の開きと１つのトークンに為る頭，保護するトークン境界の後の頭（整形仕様 5.4，8.6），直前が枝の中に為る条件付前処理の終わり（枝をノードに纏めない記法，整形仕様 8.5.3）
			if(
				const SemanticBoundary *const Boundary =
				Member.Parent == NoNode ? nullptr : Syntax.GetNode(Member.Parent).Facts.GetBoundaryBefore(Syntax.GetNode(Id).Idx);
				Syntax.Is(Id, Role::HardLineDirective) && Syntax.Is(Member.First, Role::CloserToken) || Boundary && (
					Boundary->Kind == BoundaryKind::NoBreak && IsLiteralAnchor(Syntax, Member.Parent) ||
					Boundary->Kind == BoundaryKind::Preserved &&
					(Boundary->Src == PreservedSrc::ErrorBoundary || Boundary->Src == PreservedSrc::ErrorContent)
				)
			) Member.Traits |= NodeMembership::FixedHead;
			if(
				Syntax.Is(Member.Parent, Role::AssignmentExpr) && Syntax.GetFieldChild(Member.Parent, ChildRole::Right) == Id &&
				Syntax.Is(Id, Role::ArrayVal)
			) Member.Traits |= NodeMembership::AssignedArray;
			// 終了
			return;
		};
		// 根からアンカーへ至る経路のノードと其の子（同じ経路は１度だけ辿る）
		const auto EnrollPath = [&](NodeId Node) -> void {
			for(; Node != NoNode && !(Marks[Node] & OnPath); Node = Syntax.GetParentOf(Node)) {
				Marks[Node] |= OnPath;
				Enroll(Node);
				for(const NodeId Child : Syntax.GetChildrenOf(Node)) Enroll(Child);
			}
			// 終了
			return;
		};
		EnrollPath(Membership.Root);
		std::vector<NodeId> Pending;
		const bool HasInline = std::ranges::any_of(
			Records,
			[](const CommentRecord &Record) -> bool {
				// 文中の記録かの返戻
				return Record.Kind == CommentKind::Inline;
			}
		);
		// ノード毎の，自身を含む最小の文・宣言（無ければ根，同じ祖先を辿り直さない，整形仕様 10.2）
		static constexpr NodeId Unknown = NoNode - 1;
		std::vector<NodeId> StmtOf(HasInline ? Membership.NodeCount : 0, Unknown), Climbed;
		// 文・宣言の並びに直に置く，ディレクティブとトークンでないノードを文・宣言とする（整形仕様 8.5.3）
		const auto GetStmtOf = [&Syntax, &StmtOf, &Climbed](NodeId Node) -> NodeId {
			// 辿り済か，文・宣言に達する迄の遡行
			NodeId Stmt = Syntax.GetRoot();
			for(Climbed.clear(); Node != NoNode; Node = Syntax.GetParentOf(Node)) {
				if(StmtOf[Node] != Unknown) {
					Stmt = StmtOf[Node];
					break;
				}
				Climbed.push_back(Node);
				if(
					Syntax.IsNamed(Node) && !Syntax.Is(Node, Role::Preproc) && !Syntax.Is(Node, Role::HardLineDirective) &&
					Syntax.Is(Syntax.GetParentOf(Node), Role::DeclSeq)
				) {
					Stmt = Node;
					break;
				}
			}
			for(const NodeId Known : Climbed) StmtOf[Known] = Stmt;
			// 最小の文・宣言（無ければ根）の返戻
			return Stmt;
		};
		Membership.OwnStmts.assign(HasInline ? Records.size() : 0, NoNode);
		for(size_t Idx = 0; Idx < Records.size(); ++Idx) {
			const CommentRecord &Record = Records[Idx];
			if(Record.IsEmbeddedEdge || Record.Anchor == NoNode) continue;
			EnrollPath(Record.Anchor);
			// アンカーの中の最後のトークン・語を出さない本体の中の節を辿る記録のアンカーの部分木（文中の記録は，前に在る置場を探す範囲の部分木）
			if(Record.Kind == CommentKind::Inline) Membership.OwnStmts[Idx] = GetStmtOf(Record.Anchor);
			const NodeId Top = Record.Kind == CommentKind::Inline ? Membership.OwnStmts[Idx] : Record.Anchor;
			if(
				Record.Kind != CommentKind::Inline &&
				(Record.Kind == CommentKind::Trailing || Record.Placement.Side == CommentPlacement::Before || !Record.Placement.IsEmptyBody) ||
				Marks[Top] & InSubtree
			) continue;
			Marks[Top] |= InSubtree;
			for(Pending.assign(1, Top); !Pending.empty();) {
				const NodeId Node = Pending.back();
				Pending.pop_back();
				Enroll(Node);
				for(const NodeId Child : Syntax.GetChildrenOf(Node)) if(!(Marks[Child] & InSubtree)) {
					Marks[Child] |= InSubtree;
					Pending.push_back(Child);
				}
			}
		}
		// 番号で引く為の所属の整列
		std::sort(
			Membership.Members.begin(),
			Membership.Members.end(),
			[](const std::pair<NodeId, NodeMembership> &Left, const std::pair<NodeId, NodeMembership> &Right) -> bool {
				// 番号の比較の返戻
				return Left.first < Right.first;
			}
		);
		// 構文正規化で除いた無名トークンの移譲先の所属への記録（同期の段と同じ数を読む）
		for(const auto &[Neighbor, Count] : RemovedTokens) {
			const std::vector<std::pair<NodeId, NodeMembership>>::iterator Found = std::lower_bound(
				Membership.Members.begin(),
				Membership.Members.end(),
				Neighbor,
				[](const std::pair<NodeId, NodeMembership> &Member, const NodeId Wanted) -> bool {
					// 番号の比較の返戻
					return Member.first < Wanted;
				}
			);
			if(Found != Membership.Members.end() && Found->first == Neighbor) Found->second.RemovedBefore = Count;
		}
		for(const auto &[Neighbor, Count] : RemovedTokensAfter) {
			const std::vector<std::pair<NodeId, NodeMembership>>::iterator Found = std::lower_bound(
				Membership.Members.begin(),
				Membership.Members.end(),
				Neighbor,
				[](const std::pair<NodeId, NodeMembership> &Member, const NodeId Wanted) -> bool {
					// 番号の比較の返戻
					return Member.first < Wanted;
				}
			);
			if(Found != Membership.Members.end() && Found->first == Neighbor) Found->second.RemovedAfter = Count;
		}
		// 終了
		return;
	}

	/**
	 * 本文構造の確定関数
	 * 差替前の記録数 C とグループ数 G に対し O(C + G + 1)
	 * @param Replacement 同じ本文世代の構造
	 * @throws std::bad_alloc 共有する構造又はアンカーのインデックスのメモリーを確保出来ない場合
	 */
	void CommentRepository::SetStructure(CommentStructure &&Replacement) {
		// 共有する本文構造の差替
		Structure = std::make_shared<const CommentStructure>(std::move(Replacement));
		for(size_t Idx = 0; Idx < Records.size(); ++Idx) Records[Idx].StructureIndex = Idx;
		// 本文構造だけの更新はアンカーを変えず，既存のインデックスを共有
		if(AnchorIdx.empty() && !Records.empty()) Reindex();
		// 終了
		return;
	}

	/**
	 * 本文更新段の記録の取得関数
	 * O(1)
	 * @return 更新段が所有する記録
	 */
	std::span<CommentRecord> CommentRepository::EditRecords() {
		// 更新する記録の返戻
		AnchorIdx.clear();
		return Records;
	}

	/**
	 * ドキュメント化対象の定義の取得関数
	 * @return 原文順のドキュメント化対象の定義の読取専用の並び
	 */
	std::span<const DocumentationSite> CommentRepository::GetDocumentationSites() const {
		// ドキュメント化対象の定義の並びの返戻
		return DocumentationSites;
	}

	/**
	 * ドキュメント化対象の定義の追加関数（整形仕様 4.2）
	 * 登録済の定義数 D に対し最悪 O(D + 1)，償却 O(1)
	 * @param Site 定義のアンカーと記法の定義
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	void CommentRepository::AddDocSite(const DocumentationSite &Site) {
		// ドキュメント化対象の定義の登録
		DocumentationSites.push_back(Site);
		// 終了
		return;
	}

	/**
	 * 記録の追加関数
	 * 既存の記録数 C，出力記法の確定費用 Q，本文の長さ T に対し最悪 O(C + Q + T + 1)
	 * @param Record 追加する記録（アンカーのノードを持つ）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws FormatLimitExceeded 記法の定義が無い場合
	 */
	void CommentRepository::Add(CommentRecord &&Record) {
		// 出力記法の確定と記録の追加
		if(!Record.Output) ResolveOutput(Record);
		else Record.StructureIndex.reset();
		// 無効化済のインデックスへ一部だけを登録せず，次の確定で全記録を登録する
		if(!AnchorIdx.empty() || Records.empty()) AnchorIdx[Record.Anchor].push_back(Records.size());
		Records.push_back(std::move(Record));
		// 終了
		return;
	}

	/**
	 * 記録の差替関数
	 * ドキュメントの同期が作り直した記録の並びへ差し替える
	 * 旧記録と新記録の数の和 C，出力記法の確定費用の和 Q に対し O(C + Q + 1)
	 * @param Replacement 差し替える記録の並び
	 * @throws FormatLimitExceeded 記法の定義が無い場合
	 * @throws std::bad_alloc 変換する本文のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	void CommentRepository::Update(CommentRecordList &&Replacement) {
		// 差替前のアンカーインデックスの解除
		AnchorIdx.clear();
		// 出力記法の確定と記録の差替
		for(CommentRecord &Record : Replacement) if(!Record.Output) ResolveOutput(Record);
		Records = std::move(Replacement);
		Reindex();
		// 終了
		return;
	}

	/**
	 * 字へ換えた文字参照の対応の設定関数
	 * O(1)
	 * @param Found 所有領域の本文から字へ換えた文字参照の対応
	 */
	void CommentRepository::SetReferences(MarkupReferences Found) {
		References = std::move(Found);
		// 終了
		return;
	}

	/**
	 * アンカーの移譲の適用関数（整形仕様 8.2）
	 * 構文正規化が合成した最終の行先を記録毎に１度だけ引き，消えたノードの先行・末尾・内部のアンカーを行先のノードの前後へ移す
	 * 先行のアンカーを後のノードの前へ移したノードを控え，同期の入口で其の中の除いた無名トークンを数える
	 * 記録の数 K，合成した行先の数 M に対し平均 O(K + M)
	 * @param Trace 構文正規化のアンカーの移譲の記録
	 * @throws FormatLimitExceeded 移る先の無いアンカーが残る場合（構文変換の不具合で，置けないコメントとして隠さない，整形仕様 8.6）
	 * @throws std::bad_alloc アンカーのインデックス又は記録位置の列のメモリーを確保出来ない場合
	 */
	void CommentRepository::Remap(const RewriteTrace &Trace) {
		// 移譲の無い時の終了
		if(Trace.Moves.empty()) return;
		// 移譲前の構文への所属は，新しい構文から独立に求め直す
		TargetTables.reset();
		bool HasNewAnchor = false;
		// 記録の配置と置方の対応
		constexpr std::array<std::pair<CommentPlacement::Relation, AnchorSide>, 3> Sides{
			{
				{CommentPlacement::After, AnchorSide::After},
				{CommentPlacement::Before, AnchorSide::Before},
				{CommentPlacement::Inside, AnchorSide::Inside}
			}
		};
		// 記録毎の移譲先と配置関係の更新
		for(CommentRecord &Record : Records) {
			// 構文の後へ結び付けた空の本体の物は構文の中に在る為，其の構文が残る間はラッパーの後へ移さない
			if(Record.Placement.IsEmptyBody && Record.Placement.Side == CommentPlacement::After) {
				if(
					const std::unordered_map<uint64_t, AnchorMove>::const_iterator Inner =
					Trace.Moves.find(RewriteTrace::GetMoveKey(Record.Anchor, AnchorSide::Inside, Record.Kind == CommentKind::Inline));
					Inner != Trace.Moves.end() && Inner->second.Node == Record.Anchor
				) continue;
			}
			AnchorSide Side = AnchorSide::Before;
			for(const std::pair<CommentPlacement::Relation, AnchorSide> &Mapping : Sides) if(Record.Placement.Side == Mapping.first) {
				Side = Mapping.second;
			}
			const std::unordered_map<uint64_t, AnchorMove>::const_iterator Found =
			Trace.Moves.find(RewriteTrace::GetMoveKey(Record.Anchor, Side, Record.Kind == CommentKind::Inline));
			if(Found == Trace.Moves.end()) continue;
			const AnchorMove &Move = Found->second;
			if(Move.Node == NoNode) throw FormatLimitExceeded("a comment anchor has no transfer target", FailureReason::FormatterDefect);
			HasNewAnchor = HasNewAnchor || Record.Anchor != Move.Node;
			Record.Anchor = Move.Node;
			for(const std::pair<CommentPlacement::Relation, AnchorSide> &Mapping : Sides) if(Mapping.second == Move.Side) {
				Record.Placement.Side = Mapping.first;
			}
			Record.Placement.IsEmptyBody = Record.Placement.IsEmptyBody || Move.IsEmptyBody;
			Record.Placement.IsAfterOpening = Record.Placement.IsAfterOpening || Move.IsAfterOpening;
			if(Move.Head != NoNode) Record.Placement.Head = Move.Head;
			if(Record.Kind == CommentKind::OwnLine) Record.Placement.Enclosed = Move.Enclosed;
			if(Move.Reset == TokenReset::AllInsideAnchor) Record.Placement.TokensBefore = std::numeric_limits<uint16_t>::max();
		}
		// 先行のアンカーを隣のノードへ移したノード（独立した物を後のノードの前へ移した物は原文で其のノードの直前に，文中の物を前のノードの後へ移した物は直後に在った物，キーはアンカーの番号の一次式）
		const uint64_t Stride =
		RewriteTrace::GetMoveKey(1, AnchorSide::Before, false) - RewriteTrace::GetMoveKey(0, AnchorSide::Before, false);
		RemovedNeighbors.clear();
		RemovedFollowers.clear();
		for(const std::pair<const uint64_t, AnchorMove> &Entry : Trace.Moves) {
			const NodeId From = static_cast<NodeId>(Entry.first / Stride);
			const AnchorMove &Move = Entry.second;
			const bool IsInline = Entry.first == RewriteTrace::GetMoveKey(From, AnchorSide::Before, true);
			if(
				!IsInline && Entry.first != RewriteTrace::GetMoveKey(From, AnchorSide::Before, false) || Move.Node == NoNode ||
				Move.Node == From || Move.Reset != TokenReset::Preserve || Move.IsEmptyBody
			) continue;
			if(Move.Side == AnchorSide::Before && !IsInline) RemovedNeighbors.push_back({From, Move.Node});
			else if(Move.Side == AnchorSide::After && IsInline) RemovedFollowers.push_back({From, Move.Node});
		}
		// ドキュメント化対象の定義のアンカーは定義の前のアンカーと同じ移譲に従う
		for(DocumentationSite &Site : DocumentationSites) {
			const std::unordered_map<uint64_t, AnchorMove>::const_iterator Found =
			Trace.Moves.find(RewriteTrace::GetMoveKey(Site.Anchor, AnchorSide::Before, false));
			if(Found == Trace.Moves.end()) continue;
			if(Found->second.Node == NoNode) {
				throw FormatLimitExceeded("a documentation site has no transfer target", FailureReason::FormatterDefect);
			}
			Site.Anchor = Found->second.Node;
		}
		if(HasNewAnchor || AnchorIdx.empty() && !Records.empty()) Reindex();
		// 終了
		return;
	}
} // namespace Core
