#include "Lang.hpp"
#include "AssociationRegex.hpp"
#include "CharClass.hpp"
#include "VscodeAssociations.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>

// tree-sitter の各言語の文法の取得関数
extern "C" {
	// 言語毎の文法の入口
	const TSLanguage *tree_sitter_c(); // C の文法の取得関数
	const TSLanguage *tree_sitter_cpp(); // C++ の文法の取得関数
	const TSLanguage *tree_sitter_c_sharp(); // C# の文法の取得関数
	const TSLanguage *tree_sitter_java(); // Java の文法の取得関数
	const TSLanguage *tree_sitter_go(); // Go の文法の取得関数
	const TSLanguage *tree_sitter_rust(); // Rust の文法の取得関数
	const TSLanguage *tree_sitter_kotlin(); // Kotlin の文法の取得関数
	const TSLanguage *tree_sitter_swift(); // Swift の文法の取得関数
	const TSLanguage *tree_sitter_php(); // PHP の文法の取得関数
	const TSLanguage *tree_sitter_javascript(); // JavaScript の文法の取得関数
	const TSLanguage *tree_sitter_typescript(); // TypeScript の文法の取得関数
	const TSLanguage *tree_sitter_tsx(); // TSX の文法の取得関数
	const TSLanguage *tree_sitter_ruby(); // Ruby の文法の取得関数
	const TSLanguage *tree_sitter_python(); // Python の文法の取得関数
	const TSLanguage *tree_sitter_json(); // JSON の文法の取得関数
	const TSLanguage *tree_sitter_html(); // HTML の文法の取得関数
	const TSLanguage *tree_sitter_css(); // CSS の文法の取得関数
	const TSLanguage *tree_sitter_scss(); // SCSS の文法の取得関数
}

/**
 * 言語種別生成関数（ID から `Lang` を取得）
 * O(1)
 * @param Id 言語 ID
 * @return 対応する `Lang`（範囲外は `Unknown`）
 */
::Lang Lang::Get(const ID Id) {
	// 符号無型へのキャストで負値も１回の比較で範囲外判定する事の返戻（負値はラップアラウンドして N 以上に為る）
	return {static_cast<size_t>(Id) <= static_cast<size_t>(Unknown) ? Id : Unknown};
}

/**
 * C 系判定関数
 * O(1)
 * @return C 又は C++ なら `true`
 */
bool Lang::IsCFamily() const {
	// C と C++ だけを同族とする判定の返戻
	return Id == C || Id == Cpp;
}

/**
 * tree-sitter 言語定義取得関数
 * O(1)
 * @return 対応する `TSLanguage` ポインター（未対応言語では `nullptr`）
 */
const TSLanguage *Lang::GetTreeSitterLang() const {
	// リンク済の文法の選択
	// 各識別子をリンク済の文法定義へ結び，パーサーの生成側へ所有権を渡さない
	switch(Id) {
	case Lang::C:
		return tree_sitter_c();
	case Lang::Cpp:
		return tree_sitter_cpp();
	case Lang::CSharp:
		return tree_sitter_c_sharp();
	case Lang::Java:
		return tree_sitter_java();
	case Lang::Go:
		return tree_sitter_go();
	case Lang::Rust:
		return tree_sitter_rust();
	case Lang::Kotlin:
		return tree_sitter_kotlin();
	case Lang::Swift:
		return tree_sitter_swift();
	case Lang::PHP:
		return tree_sitter_php();
	case Lang::JavaScript:
		// JSX の有無に依らない JavaScript の文法の返戻（JSX の有無は同じ言語識別子の付加情報で文法だけを切り替える）
		return tree_sitter_javascript();
	case Lang::TypeScript:
		return IsJsx ? tree_sitter_tsx() : tree_sitter_typescript();
	case Lang::Ruby:
		return tree_sitter_ruby();
	case Lang::Python:
		return tree_sitter_python();
	case Lang::JSON:
		return tree_sitter_json();
	case Lang::HTML:
		return tree_sitter_html();
	case Lang::CSS:
		// CSS は SCSS と構文表を共有し，補間を読まないスキャナーだけが違う
		{
			static const TSLanguage *const Css = tree_sitter_css();
			return IsScss ? tree_sitter_scss() : Css;
		}
	default:
		return nullptr;
	}
}

/**
 * VS Code 1.149.0 の名前・型・拡張子の関連付と，同梱の拡張が関連付けない対象言語の整形仕様 3.1 の拡張子に依るパスからの言語判定関数
 * パス長 P と関連付の数 K に対し O(KP)，追加領域 O(P)
 * @param Path ファイルパス（言語名の別名は先頭に `.` を付けた名前）
 * @return 関連付けた言語（対応外の言語は `Unknown`，関連付が無ければ無）
 * @throws std::bad_alloc 照合するパス又は正規表現を確保出来ない場合
 * @throws std::invalid_argument 生成した正規表現が不正な場合
 * @throws std::length_error 照合するパスが文字列の上限を超える場合
 * @throws std::system_error 関連付の正規表現の状態の組立を待てない場合
 */
std::optional<::Lang> Lang::FromPath(const std::string_view Path) {
	// VS Code と同じく小文字のパスと其の最後の成分で照合
	std::string Lowered(Path);
	ToLowerAscii(Lowered);
	std::replace(Lowered.begin(), Lowered.end(), '\\', '/');
	const std::string_view Name = std::string_view(Lowered).substr(Lowered.rfind('/') + 1);
	// 名前の完全一致で確定した言語の返戻
	for(const std::pair<std::string_view, std::string_view> &Entry : VscodeAssociations::Names) if(Name == Entry.first) {
		return FromId(Entry.second);
	}
	// 型の正規表現は初めて照合する時に字の並びだけを集め，状態は字の並びを満たすパスを初めて照合する時に其の型だけ組み立てる
	static std::deque<std::pair<AssociationRegex, std::string_view>> Patterns =
	[] -> std::deque<std::pair<AssociationRegex, std::string_view>> {
		std::deque<std::pair<AssociationRegex, std::string_view>> Result;
		for(const std::pair<std::string_view, std::string_view> &Entry : VscodeAssociations::Patterns) {
			Result.emplace_back(std::piecewise_construct, std::forward_as_tuple(Entry.first), std::forward_as_tuple(Entry.second));
		}
		// 共有する正規表現の返戻
		return Result;
	}();
	// 長い型から照合し，最初に一致した型で確定した言語の返戻
	for(std::pair<AssociationRegex, std::string_view> &Entry : Patterns) if(Entry.first.IsMatched(Lowered)) {
		return FromId(Entry.second);
	}
	// 長い拡張子から照合し，拡張子由来の読みの目標を付加
	for(const std::pair<std::string_view, std::string_view> &Entry : VscodeAssociations::Extensions) {
		if(!Name.ends_with(Entry.first)) continue;
		::Lang Result = FromId(Entry.second);
		Result.Goal = Entry.first == ".mjs" || Entry.first == ".mts" ?
		SrcGoal::Module :
		Entry.first == ".cjs" ? SrcGoal::Script : SrcGoal::Undetermined;
		Result.IsCommonJs = Entry.first == ".cjs" || Entry.first == ".cts";
		Result.IsErb = Entry.first == ".erb";
		// 拡張子で確定した言語の返戻
		return Result;
	}
	// 同梱の拡張が関連付けない対象言語の，整形仕様 3.1 の拡張子
	static constexpr std::pair<std::string_view, ID> SpecExtensions[] = {{".kt", Kotlin}, {".kts", Kotlin}};
	// 整形仕様 3.1 の拡張子で確定した言語の返戻
	for(const std::pair<std::string_view, ID> &Entry : SpecExtensions) if(Name.ends_with(Entry.first)) return Get(Entry.second);
	// 関連付の無いパスの返戻
	return std::nullopt;
}

/**
 * 言語 ID からの言語判定関数（VS Code の `languageId` と整形仕様 3.1 の言語 ID）
 * 言語 ID 長 L に対し平均 O(L)
 * @param Id 小文字の言語 ID
 * @return 対応する `Lang`（対象外の言語 ID は `Lang::Unknown`）
 */
::Lang Lang::FromId(const std::string_view Id) {
	// 言語 ID の照合
	// 静的な表を共有し，呼出毎の表の再構築を避ける
	static const std::unordered_map<std::string_view, Lang::ID> Map = {
		{"c", Lang::C},
		{"cpp", Lang::Cpp},
		{"csharp", Lang::CSharp},
		{"java", Lang::Java},
		{"go", Lang::Go},
		{"rust", Lang::Rust},
		{"kotlin", Lang::Kotlin},
		{"swift", Lang::Swift},
		{"php", Lang::PHP},
		{"javascript", Lang::JavaScript},
		{"javascriptreact", Lang::JavaScript},
		{"typescript", Lang::TypeScript},
		{"typescriptreact", Lang::TypeScript},
		{"ruby", Lang::Ruby},
		{"python", Lang::Python},
		{"json", Lang::JSON},
		{"jsonc", Lang::JSON},
		{"html", Lang::HTML},
		{"css", Lang::CSS},
		{"scss", Lang::CSS}
	};
	const std::unordered_map<std::string_view, Lang::ID>::const_iterator Iter = Map.find(Id);
	::Lang Result = Lang::Get(Iter == Map.end() ? Lang::Unknown : Iter->second);
	// 言語 ID が区別する方言の付加
	Result.IsJsx = Id == "typescriptreact";
	Result.IsScss = Id == "scss";
	// 言語 ID から定まる `Lang` の返戻（対象外なら `Unknown`）
	return Result;
}

/**
 * 言語名判定関数（言語 ID と，対応する拡張子の別名を受付）
 * 言語名長 L と関連付の数 K に対し O(KL)
 * @param Name 言語 ID 又は拡張子の別名
 * @return 対応する `Lang`（未知の場合 `Lang::Unknown`）
 * @throws std::bad_alloc 照合するテキストの確保に失敗した場合
 * @throws std::invalid_argument 生成した正規表現が不正な場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::system_error 関連付の正規表現の状態の組立を待てない場合
 */
::Lang Lang::FromName(const std::string_view Name) {
	// エディターや作業手順書は `TypeScript` / `C` の様に大文字を混ぜる為，照合前に小文字へ揃える
	std::string Key(Name);
	ToLowerAscii(Key);
	::Lang Result = FromId(Key);
	// 言語 ID に無い名前の内，点・区切の無い物と，拡張子から先頭の `.` を除いた綴り其の物を，先頭に `.` を付けた名前の関連付（拡張子と名前の関連付の定義を共有する）で判定（整形仕様 11.1）
	if(
		Result == Lang::Unknown && (
			Key.find_first_of("./\\") == std::string::npos || std::ranges::any_of(
				VscodeAssociations::Extensions,
				[&Key](const std::pair<std::string_view, std::string_view> &Entry) -> bool {
					// 先頭の `.` を除いた拡張子の綴りとの一致の返戻
					return Entry.first.substr(Entry.first.starts_with('.')) == Key;
				}
			)
		)
	) Result = FromPath("." + Key).value_or(Lang::Get(Lang::Unknown));
	// 言語名から `Lang` の返戻（見付からなければ `Unknown`）
	return Result;
}

/**
 * 生成した先頭行の関連付からの言語判定関数
 * 先頭行の照合する字数 L と関連付の正規表現の状態数の和 S に対し O(SL)
 * @param Text BOM を含み得る原文の先頭（先頭行を照合する字数を超えれば，其の先は読まない）
 * @return 一致した言語（関連付が無いか対象外なら `Unknown`）
 * @throws std::bad_alloc 先頭行又は正規表現を確保出来ない場合
 * @throws std::invalid_argument 生成した正規表現が不正な場合
 * @throws std::system_error 関連付の正規表現の状態の組立を待てない場合
 */
::Lang Lang::FromFirstLine(const std::string_view Text) {
	// 登録順を保ち，言語 ID を既存の受付へ通す
	static std::deque<std::pair<AssociationRegex, ::Lang>> Associations = [] -> std::deque<std::pair<AssociationRegex, ::Lang>> {
		std::deque<std::pair<AssociationRegex, ::Lang>> Result;
		for(const std::pair<std::string_view, std::string_view> &Entry : VscodeAssociations::FirstLines) {
			Result.emplace_back(
				std::piecewise_construct,
				std::forward_as_tuple(Entry.first.starts_with("^") ? std::string(Entry.first) : "^" + std::string(Entry.first)),
				std::forward_as_tuple(FromId(Entry.second))
			);
		}
		// １度だけ構築する関連付の返戻
		return Result;
	}();
	// VS Code と同じく UTF-16 の BOM，先頭の `SniffBytes` バイトの NUL の配置（奇数番目だけなら UTF-16LE，偶数番目だけなら UTF-16BE），UTF-8 の BOM の順にエンコーディングを決める
	constexpr size_t SniffBytes = 512; // VS Code が NUL の配置を見る先頭のバイト数
	bool IsLittleEndian = Text.starts_with("\xFF\xFE"), IsUtf16 = IsLittleEndian || Text.starts_with("\xFE\xFF");
	if(!IsUtf16) {
		bool HasNul = false, IsLittleEndianLayout = true, IsBigEndianLayout = true;
		for(size_t At = 0; At < Text.size() && At < SniffBytes; ++At) {
			const bool IsNul = !Text[At], IsEven = !(At % 2);
			HasNul = HasNul || IsNul;
			IsLittleEndianLayout = IsLittleEndianLayout && IsNul != IsEven;
			IsBigEndianLayout = IsBigEndianLayout && IsNul == IsEven;
		}
		IsLittleEndian = HasNul && IsLittleEndianLayout;
		IsUtf16 = IsLittleEndian || HasNul && IsBigEndianLayout;
	}
	// BOM 付の UTF-8 は iconv-lite-umd のデコーダーで読む：末尾で途切れた列は纏めて U+FFFD の１字，其の他の不正なバイトは１バイト毎に U+FFFD の１字
	const bool IsIconv = !IsUtf16 && Text.starts_with("\xEF\xBB\xBF");
	size_t Held = 0;
	for(size_t Back = 1; IsIconv && Back < 4 && Back <= Text.size(); ++Back) {
		const unsigned char Byte = static_cast<unsigned char>(Text[Text.size() - Back]);
		if(Byte >> 6 == 2) continue;
		const size_t Need = Byte >> 5 == 6 ? 2 : Byte >> 4 == 14 ? 3 : Byte >> 3 == 30 ? 4 : 0;
		if(Need > Back) Held = Back;
		break;
	}
	const size_t End = Text.size() - Held;
	// 先頭の U+FEFF をデコード・本文の構築・先頭行の照合で１つずつ除き，`FirstLineLength` の UTF-16 のコード単位で切った最初の改行の前迄を照合する
	// JavaScript の空白を ASCII の空白へ，行区切を改行へ対応付け，\b を ASCII の語境界に固定
	std::string Line;
	for(size_t Pos = 0, Units = 0, Removed = 0; Pos < Text.size() && Units < FirstLineLength;) {
		uint32_t Point = static_cast<unsigned char>(Text[Pos++]);
		if(IsUtf16) {
			if(Pos == Text.size()) break;
			const uint32_t Next = static_cast<unsigned char>(Text[Pos++]);
			Point = IsLittleEndian ? Point | Next << 8 : Point << 8 | Next;
		} else if(Point > 0X7F && IsIconv) {
			// 先頭のバイトが示す長さの列が後続のバイトで揃い，最短の表現でサロゲートでも範囲外でもなければ其の字，其の他は先頭のバイトだけの U+FFFD
			const size_t Length = Pos > End ? 0 : Point > 0XEF ? 4 : Point > 0XDF ? 3 : Point > 0XBF ? 2 : 1;
			uint32_t Value = Point & (Length == 2 ? 0X1F : 0X0F);
			bool IsValid = Length > 1 && Pos - 1 + Length <= End;
			for(size_t Offset = 0; IsValid && Offset + 1 < Length; ++Offset) {
				const unsigned char Byte = static_cast<unsigned char>(Text[Pos + Offset]);
				IsValid = Byte >> 6 == 2;
				Value = Value << 6 | Byte & 0X3F;
			}
			IsValid = IsValid && (
				Length == 2 ?
				Value > 0X7F :
				Length == 3 ? Value > 0X7FF && (Value < 0XD800 || Value > 0XDFFF) : Value > 0XFFFF && Value < 0X110000
			);
			Point = IsValid ? Value : 0XFFFD;
			if(IsValid) Pos += Length - 1;
			else if(Pos > End) Pos = Text.size();
		} else if(Point > 0X7F) {
			// UTF-8 は WHATWG のデコードと同じく，先頭のバイトが求める後続の数と，最初の後続の範囲（冗長な表現・サロゲート・範囲外を除く）で不正な列毎に U+FFFD とする
			size_t Follow = Point > 0XC1 && Point < 0XE0 ? 1 : Point > 0XDF && Point < 0XF0 ? 2 : Point > 0XEF && Point < 0XF5 ? 3 : 0;
			unsigned Lower = Point == 0XE0 ? 0XA0 : Point == 0XF0 ? 0X90 : 0X80, Upper = Point == 0XED ? 0X9F : Point == 0XF4 ? 0X8F : 0XBF;
			Point = Follow ? Point & 0X3F >> Follow : 0XFFFD;
			for(; Follow; --Follow) {
				const unsigned Byte = Pos < Text.size() ? static_cast<unsigned char>(Text[Pos]) : 0;
				// 後続でないバイトは消費せず，其処迄の列を U+FFFD とする
				if(Byte < Lower || Byte > Upper) {
					Point = 0XFFFD;
					break;
				}
				Point = Point << 6 | Byte & 0X3F;
				++Pos;
				Lower = 0X80;
				Upper = 0XBF;
			}
		}
		if(Point == '\r' || Point == '\n') break;
		// 単位に数えるのは，切った後の先頭行の照合で除く３つ目だけ
		if(Point == 0XFEFF && Line.empty() && Removed < 3) {
			Units += Removed++ / 2;
			continue;
		}
		if(Point == 0X2028 || Point == 0X2029) Line += '\n';
		else if(IsUnicodeSpace(static_cast<char32_t>(Point)) || Point == 0XFEFF) Line += ' ';
		else Line += Point < 0X80 ? static_cast<char>(Point) : '\x80'; // 上限で切れたサロゲートの片方も，同じ語を作らない字
		Units += Point > 0XFFFF ? 2 : 1;
	}
	// VS Code と同じく後に登録した関連付を先に照合
	for(std::pair<AssociationRegex, ::Lang> &Association : Associations | std::views::reverse) {
		if(!Association.first.IsMatched(Line)) continue;
		// 一致した先頭行の関連付の返戻
		return Association.second;
	}
	// 先頭行にも関連付の無い事の返戻
	return Get(Unknown);
}

#if defined(_WIN32)

/**
 * 処理系の名前を UTF-8 へ変換せずにパスの関連付から言語を判定する関数
 * 名前長 P と関連付の数 K に対し O(KP)，追加領域 O(P)
 * @param Path ワイド文字列のパス又は名前
 * @return 関連付けた言語（対応外の言語は `Unknown`，関連付が無ければ無）
 * @throws std::bad_alloc 対応表又は照合するテキストを確保出来ない場合
 * @throws std::invalid_argument 生成した正規表現が不正な場合
 * @throws std::length_error 照合するテキストが文字列の上限を超える場合
 * @throws std::system_error 関連付の正規表現の状態の組立を待てない場合
 */
std::optional<::Lang> Lang::FromPath(const std::wstring_view Path) {
	// ASCII で照合する名前の作成
	// 表に無いバイトで ASCII 以外を置き換え，区切と拡張子を既存の判定へ渡す
	std::string Key;
	Key.reserve(Path.size());
	for(const wchar_t Point : Path) Key += static_cast<uint32_t>(Point) < 0X80 ? static_cast<char>(Point) : '\x80'; // ASCII の範囲外を表に存在しないバイトへ対応付ける
	// 同じ判定で確定した関連付の返戻
	return FromPath(Key);
}

#endif

/**
 * JS / TS 判定関数
 * O(1)
 * @return JavaScript 又は TypeScript なら `true`
 */
bool Lang::IsJsTs() const {
	// JS 又は TS であるかの返戻
	return Id == JavaScript || Id == TypeScript;
}

/**
 * 等価比較演算子（`Lang` と ID の一致判定）
 * O(1)
 * @param Target 比較対象の ID
 * @return `Id` が `Target` と一致する場合 `true`
 */
bool Lang::operator==(const ID Target) const {
	// 言語識別値の一致の返戻
	return Id == Target;
}
