#include "FormatLimitExceeded.hpp"
#include <cstddef>
#include <exception>
#include <iterator>
#include <new>
#include <stdexcept>
#include <string_view>
#include <system_error>

/**
 * 例外の原因から失敗理由を決める関数
 * 確保を伴わず，例外の寿命にも依存しない理由を返す
 * O(1)
 * @param Error 捕捉した例外
 * @return メモリー・保持領域・実行リソースの不足，又は内部の不具合
 */
FailureReason FailureReason::FromException(const std::exception &Error) {
	// 実行リソースの不足を表す例外の確認
	const std::system_error *const System = dynamic_cast<const std::system_error *>(&Error);
	// 保持領域の上限と，スレッド等を開始出来ないエラーコードだけをリソース不足と確定する
	const bool IsResource = dynamic_cast<const std::bad_alloc *>(&Error) || dynamic_cast<const std::length_error *>(&Error) ||
	System && (System->code() == std::errc::not_enough_memory || System->code() == std::errc::resource_unavailable_try_again);
	// 原因をリソース不足と確定出来ない例外は不具合として報告する理由の返戻
	return IsResource ?
	FailureReason(ResourceFailure) :
	FailureReason(FormatterDefect, "an internal exception interrupted formatting");
}

/**
 * 表示文言の取得関数
 * O(1)
 * @return 理由に対応する表示文言
 */
std::string_view FailureReason::GetText() const {
	// 添字に使う理由の列挙値の順での表示文言の定義
	static constexpr std::string_view Texts[] = {
		{},
		"input exceeds size limit",
		"unsupported encoding",
		"unsupported encoding",
		"parsing exceeds the time limit",
		"parser initialization failed",
		"nesting exceeds parser limit",
		"parser could not read the source",
		"parser could not read the source",
		"parser could not read the source",
		"leading U+FEFF text cannot be preserved without a BOM",
		{},
		{},
		"out of memory or execution resources"
	};
	static_assert(std::size(Texts) == static_cast<size_t>(ResourceFailure) + 1);
	const size_t Idx = static_cast<size_t>(Val);
	// 例外の詳細と未知の分類の其の儘の返戻
	if(Texts[Idx].empty() && Val != None) return Detail;
	// 定義済の表示文言の返戻
	return Texts[Idx];
}

/**
 * 原文を保持した後の対処の取得関数（整形仕様 11.3 の対処の表と解析の付加診断）
 * O(1)
 * @return 原因に対応する実行可能な対処（表に無い失敗は空）
 */
std::string_view FailureReason::GetRemedy() const {
	// 失敗区分毎の対処の定義
	static constexpr std::string_view Remedies[] = {
		{},
		{},
		{},
		{},
		{},
		{},
		{},
		"parser recognition failed; verify the source syntax",
		"input syntax error; correct the input syntax before retrying",
		"parser recognition failed; verify the source syntax",
		{},
		{},
		{},
		{}
	};
	static_assert(std::size(Remedies) == static_cast<size_t>(ResourceFailure) + 1);
	// 原因に対応する対処の返戻
	return Remedies[static_cast<size_t>(Val)];
}

/**
 * リソース上限の理由かの判定関数（整形仕様 4.2，第１０章）
 * O(1)
 * @return 入力・出力の大きさ・解析の期限・パーサーの上限に依る理由なら true
 */
bool FailureReason::IsResourceLimit() const {
	// リソース上限の理由の返戻
	return Val == InputSizeExceeded || Val == ParseTimeExceeded || Val == ParserNestingExceeded || Val == LimitExceeded;
}

/**
 * 打切の例外の構築関数
 * O(1)
 * @param Text 利用者へ示す理由のテキスト（文法の静的領域か文字列リテラルを渡す）
 * @param Code 理由の種類（上限の超過，発火しては為らない防壁の不具合，又は保持契約の不成立）
 */
FormatLimitExceeded::FormatLimitExceeded(const std::string_view Text, const FailureReason::Kind Code) : Reason(Text),
Kind(Code) {}
