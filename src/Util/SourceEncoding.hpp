#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

enum class EncodingRegistry : uint8_t {None, Python, Ruby, Whatwg}; // 宣言の名前とデコードの対応を定める処理系 // 宣言で読みを変えない // CPython // CRuby // HTML, CSS の Encoding Standard

// 入力の文字境界と元のバイト表現を所有するデコード経路
class SourceEncoding {
private:

	friend class InputNormalizer; // 実行停止後のデータを入力の境界で引き継ぐ
	friend class OutputEncoding; // 書出で元の表現へ戻し，書いたバイトを読み直す

	enum class DecodeKind : uint8_t {Table, Opaque, Special, Utf8}; // 読取の経路 // 固定したデコード表 // UTF-8 として不正なバイトを独立した文字として読む // 状態又はエスケープを持つ実装 // UTF-8

	// 元の文字列を照合する木のノード
	struct RunNode {
		std::unordered_map<unsigned char, uint32_t> Next; // 次のバイトの遷移
		size_t Match = std::string::npos; // 此処で終わる元の文字列（無ければ無）
	};

	// 元の表現を保つ連続した文字列
	struct OriginalRun {
		std::string Text; // デコードした文字列
		std::vector<std::string> Bytes; // 同じ文字列を表す元のバイト列
		std::vector<std::pair<uint32_t, uint32_t>> Sequence; // 表現のインデックスと続いた回数
		std::unordered_map<std::string, uint32_t> ByteIdx; // 元のバイト列の共有インデックス
	};

	// デコードした入力だけが所有する元の表現
	struct SourceSpellings {
		std::unordered_map<std::string, size_t> RunIdx; // 文字列から共有する表現への対応
		std::vector<OriginalRun> Runs; // 同じ文字の元の表現と順序
		std::vector<RunNode> RunTree; // 元の文字列を照合する木（書出の全ての書込で共有する）
		size_t LongestRun = 0; // 最長の元の文字列のバイト数
		std::unordered_map<char32_t, std::string> Spellings; // 新たに組み合わせる文字の元のバイト列
		std::unordered_map<std::string, std::pair<char32_t, char32_t>> PrivatePoints; // 私用面の文字へ読んだ元のバイト列と其の文字（１文字なら２文字目は０）
	};

	std::string TrailingData; // エンコーディングの対象にしない実行停止後のデータ
	std::string Name; // 宣言で確定したエンコーディング
	uint32_t Table = 0; // 固定したデコード表のインデックス
	char32_t OpaqueBase = 0; // 不透明なバイトの 0x80 を表す字（不透明なバイトを読まない経路は０）
	DecodeKind Kind = DecodeKind::Table; // 読取の経路
	EncodingRegistry Registry = EncodingRegistry::None; // 宣言の名前とデコードの対応を定めた処理系
	std::unique_ptr<SourceSpellings> Storage; // 必要なデコード時だけ確保する表現の対応
	static char32_t ChooseOpaqueBase(const std::string_view Text); // 不透明なバイトを表す字の範囲の選択関数
	SourceEncoding CopyReading() const; // 同じ読みで別の文字列を読む経路の複製関数
	std::string SpellPoint(const char32_t Point) const; // 状態又はエスケープを持つエンコーディングの，１文字だけを表すバイト列の生成関数
	bool EncodePoint(const char32_t Point, std::string &Output) const; // １文字の出力の表現への変換関数
	void RecordRun(const std::string_view Text, const std::string_view Bytes); // 同じ文字の表現と出現順の記録関数
	void ReadOwnSpelling(const std::string &Bytes, std::array<char32_t, 3> &Points, size_t &Count); // 元のバイト列毎に異なる文字への読替関数

	bool ReadChar(
		const std::string_view Text,
		size_t &Pos,
		std::array<char32_t, 3> &Points,
		size_t &Count,
		const bool ShouldRecord
	); // １つのバイト列の文字へのデコード関数

	bool DecodeSpecial(
		const std::string_view Text,
		std::string &Output,
		std::vector<std::pair<uint32_t, uint32_t>> &Offsets,
		const bool CanSubstitute
	); // 状態又はエスケープを持つ文字列のデコード関数

public:

	static bool DecodeWide(const std::string_view Text, std::string &Output, std::vector<std::pair<uint32_t, uint32_t>> &Offsets); // BOM 付の UTF-16，UTF-32 のデコード関数
	static std::optional<SourceEncoding> Find(const EncodingRegistry Registry, const std::string_view Label); // 処理系の名前から読取経路を取得する関数
	static std::string RestoreOpaqueBytes(const std::string_view Text, const char32_t Base); // 不透明なバイトを表す字を元のバイトへ戻す関数
	static std::optional<SourceEncoding> Opaque(const std::string_view Text); // 不正なバイトだけを１文字ずつ保つ経路の構築関数
	bool HasOpaqueBytes() const; // 不透明なバイトを読む経路かの取得関数
	char32_t GetOpaqueBase() const; // 不透明なバイトを表す字の先頭の取得関数
	std::optional<char> ReadStandIn(const std::string_view Text, size_t &Pos) const; // 不透明なバイトを表す字の読取関数
	bool CanEncode(const std::string_view Text) const; // 内部の文字を全て表せるかの判定関数

	bool Decode(
		const std::string_view Text,
		std::string &Output,
		std::vector<std::pair<uint32_t, uint32_t>> &Offsets,
		const bool CanSubstitute
	); // 宣言の文字境界に従うデコード関数
};

// 出力のエンコーディングと，受理規則が出力の BOM とエンコーディング宣言から選ぶ読みを持つ値（整形仕様 4.2.4，5.1.1）
class OutputEncoding {
private:

	friend class InputNormalizer; // 出力の BOM とエンコーディング宣言から読みを定める

	enum class ReadingKind : uint8_t {Undeclared, Output, Declared}; // 選んだ読み // BOM も宣言も無く，書いたバイト列が UTF-8 として不正かで選ぶ // 出力のエンコーディング // 出力と異なる宣言のエンコーディング
	std::shared_ptr<const SourceEncoding> Encoding; // 出力のエンコーディング（無ければ BOM 無の UTF-8）
	std::optional<SourceEncoding> Declared; // 出力と異なる宣言のエンコーディング（読みが其れでなければ無）
	ReadingKind Reading = ReadingKind::Undeclared; // 選んだ読み
	size_t DataSize = 0; // 原文の儘書き，読み直さない実行停止後のデータのバイト数

public:

	class Writer;
};

// 内部の UTF-8 の文字を書く順に出力のエンコーディングへ変え，書いたバイトを選んだ読みで読み直す書出（整形仕様 5.1.1，7.4）
class OutputEncoding::Writer {
private:

	// 書いたバイトの読直の状態
	struct Reader {
		SourceEncoding Decoder; // 書いたバイトの読み
		std::string Written; // 書いて未だ読み直して居ない文字
		size_t WrittenPos = 0; // 未だ読み直して居ない最初の書いた文字の位置
		size_t Pos = 0; // 次に読む出力の位置
		bool IsSame = true; // 読んだ文字が書いた文字と一致し続けて居るか
		bool IsValid = true; // 書いたバイトを読めて居るか
	};

	const OutputEncoding &Spec; // 出力のエンコーディングと読み
	std::string &Output; // 出力のエンコーディングのバイト列
	std::string Pending; // 未だ変えて居ない内部の文字
	std::string Whole; // 全体で変換又は読直するエンコーディングの内部の文字（其の他は空）
	std::unordered_map<size_t, std::pair<size_t, uint32_t>> Used; // 使った元の文字列毎の表現の進み
	std::vector<Reader> Readers; // 選んだ読みと，UTF-8 として不正な時の読み
	size_t Consumed = 0; // 変えた内部の文字のバイト数
	size_t TextEnd = 0; // 実行停止後のデータの内部の開始位置
	size_t OutputEnd = std::string::npos; // 実行停止後のデータの出力の開始位置（未だ書いて居なければ無）
	bool IsVerbatim = true; // 内部の文字を其の儘書くか
	bool IsWhole = false; // 全体で変換又は読直するエンコーディングか
	bool IsLead = false; // 実行停止後のデータの前の先頭のバイト列だけを書き，読み直さないか
	bool IsShiftOpen = false; // 書いたバイト列が閉じる「-」の無い UTF-7 の base64 の列で終わるか
	void Step(const std::string_view Text, size_t &Pos); // １文字又は元の文字列の変換関数
	void Advance(Reader &Target, const bool IsLast); // 書いたバイトの読直関数
	void EndText(); // 実行停止後のデータの前の文字列の確定関数

public:

	size_t GetLength() const; // 書いた内部の文字のバイト数の取得関数
	std::string &GetBuffer(); // 内部の文字の追記先の取得関数
	void Flush(); // 追記した内部の文字の変換関数
	void Finish(); // 書出の完了関数

	Writer(const OutputEncoding &Value, std::string &Bytes, const size_t Size, const bool ShouldRead); // 書出の準備のコンストラクター
};
