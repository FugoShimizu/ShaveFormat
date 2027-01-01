#pragma once

#include <tree_sitter/api.h>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

// 言語の表現と判定
class Lang {
private:

	// 言語 ID に依る言語判定
	static ::Lang FromId(const std::string_view Id); // 言語 ID からの言語判定関数

public:

	enum ID {C, Cpp, CSharp, Java, Go, Rust, Kotlin, Swift, PHP, JavaScript, TypeScript, Ruby, Python, JSON, HTML, CSS, Unknown}; // 言語種別
	enum class SrcGoal : uint8_t {Undetermined, Module, Script}; // JavaScript のソースを読む目標（古典スクリプトかモジュールか，定まらなければ中身で決める）
	static constexpr size_t FirstLineLength = 1000; // VS Code が先頭行の関連付に照合する UTF-16 のコード単位の数
	static constexpr size_t FirstLineBytes = 2 * 3 + 3 * FirstLineLength; // 先頭行の照合に読む原文の最大バイト数（単位に数えない先頭の２つの U+FEFF と，１コード単位当り最大３バイト）
	ID Id; // 自身の言語種別
	SrcGoal Goal = SrcGoal::Undetermined; // 拡張子 (`.cjs` / `.mjs` / `.mts`) から定まる読みの目標
	bool IsCommonJs = false; // 関数に包んで実行する CommonJS の入力か（`.cjs` / `.cts`, 古典スクリプトの最上位の束縛を他のスクリプトと共有しない）
	bool IsJsx = false; // TypeScript を JSX 付の文法で読むか（`.tsx`, JSX と衝突する型アサーション `<T>x`・ジェネリックのアロー関数 `<T>(x) => x` は `.ts` の文法で読む）
	bool IsScss = false; // CSS の文法で読む入力が SCSS か（Sass はコメントを空白と読み，CSS のコメントはトークンを生まない）
	bool IsErb = false; // Ruby の入力を ERB のテンプレートとして読むか（`.erb` の入力と `erb` の指定）
	bool IsInMarkup = false; // 親が文字でなくマークアップとして読む `script` の内容か（外来内容と XML，`<!--` から `-->` 迄は親のコメントで，スクリプトの字でない）
	static ::Lang Get(const ID Id); // 言語種別生成関数
	static ::Lang FromName(const std::string_view Name); // 言語名判定関数
	static ::Lang FromFirstLine(const std::string_view Text); // 先頭行を JavaScript の正規表現の読みで照合する関数
	static std::optional<::Lang> FromPath(const std::string_view Path); // 生成した名前・型・拡張子の関連付と整形仕様 3.1 の拡張子に依るパスからの言語判定関数

	#if defined(_WIN32)

	static std::optional<::Lang> FromPath(const std::wstring_view Path); // 名前全体を UTF-8 へ移さずに同じ関連付で判定する関数

	#endif

	// 言語の属性と文法の照会
	bool IsCFamily() const; // C 系判定関数
	const TSLanguage *GetTreeSitterLang() const; // tree-sitter 言語定義取得関数
	bool IsJsTs() const; // JS / TS 判定関数
	bool operator==(const ID Target) const; // 等価比較演算子（`!=` は C++20 が書換で自動導出）
};
