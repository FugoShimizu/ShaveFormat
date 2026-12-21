#include "Util/FileIO.hpp"
#include "Util/CharClass.hpp"
#include "Util/FormatLimitExceeded.hpp"
#include "Util/HiddenDisplay.hpp"
#include "Util/ParserAllocator.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <exception>
#include <fcntl.h>
#include <filesystem>
#include <functional>
#include <iterator>
#include <mutex>
#include <new>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <sys/stat.h>

#if defined(_WIN32)

#include <io.h>
#include <process.h>
#include <windows.h>

#else

#include <dirent.h>
#include <unistd.h>

#if defined(__APPLE__)

#include <copyfile.h>
#include <sys/acl.h>
#include <sys/stdio.h>
#include <sys/xattr.h>

#elif defined(__linux__)

#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/xattr.h>

#endif

#endif

// ファイルシステム名前空間の別名
namespace Filesystem = std::filesystem;

/**
 * 対象毎の通知の行の書出関数（再競合の行は整形仕様 11.2，11.3）
 * 確保を伴わず，公開の後と例外の巻戻の中でも書き出せる
 * 対象と名前の表示用のパスの総長 P に対し O(P)
 * @param Label 対象の表示用のパス（再競合の行だけが使う）
 * @param Name 通知する名前の表示用のパス（無ければ空）
 * @param Kind 通知の種別
 * @param Code システムコールの失敗の番号
 * @param Stream 書出先
 */
void FileIO::PrintNotice(
	const std::string_view Label,
	const std::string_view Name,
	const NoticeKind Kind,
	const unsigned long Code,
	std::FILE *const Stream
) {
	// 種別毎の本文と，システムコールの失敗の番号の語の選択
	std::string_view Text, CodeLabel;
	switch(Kind) {
	case NoticeKind::None:
		// 未使用の枠を出さない終了
		return;
	case NoticeKind::AclReleaseFailed:
		Text = "failed to release ACL";
		CodeLabel = "errno";
		break;
	case NoticeKind::BackupLeftBehind:
		Text = "temporary backup left behind";
		break;
	case NoticeKind::BackupUninspectable:
		Text = "could not inspect replacement backup";
		break;
	case NoticeKind::ConcurrentChange:
	case NoticeKind::OldContent:
		{
			// 残した物の種別に依る経緯と内容の語の選択
			const bool IsOldContent = Kind == NoticeKind::OldContent;
			const std::string_view Event = IsOldContent ? " and the old content was not restored" : "";
			const std::string_view Content = IsOldContent ? "the old content" : "the concurrent change";
			const int NameSize = static_cast<int>(Name.size());
			// 対象，経緯，残した物と対処の書出
			std::fprintf(
				Stream,
				"[notice] %.*s: the write conflicted with a concurrent change%.*s; %.*s keeps %.*s; move %.*s to the file if the file is missing; "
				"otherwise compare them and keep the right content\n",
				static_cast<int>(Label.size()),
				Label.data(),
				static_cast<int>(Event.size()),
				Event.data(),
				NameSize,
				Name.data(),
				static_cast<int>(Content.size()),
				Content.data(),
				NameSize,
				Name.data()
			);
			// 再競合の行を書き出した終了
			return;
		}
	case NoticeKind::DescriptorCloseFailed:
		Text = "failed to close file descriptor";
		CodeLabel = "errno";
		break;
	case NoticeKind::DirectoryCloseFailed:
		Text = "failed to close directory stream";
		CodeLabel = "system error";
		break;
	case NoticeKind::FailedReplacementPreserved:
		Text = "failed replacement was preserved as a backup";
		break;
	case NoticeKind::HandleCloseFailed:
		Text = "failed to close file handle";
		CodeLabel = "system error";
		break;
	case NoticeKind::PublicationFilesLeftBehind:
		Text = "publication conflict; replacement files left behind";
		break;
	case NoticeKind::PublicationTempLeftBehind:
		Text = "publication conflict; temporary file left behind";
		break;
	case NoticeKind::PublishedCloseFailed:
		Text = "formatted output was published but closing it failed";
		CodeLabel = "errno";
		break;
	case NoticeKind::ReplacedOriginalLeftBehind:
		Text = "replaced original left behind";
		break;
	case NoticeKind::ReplacementPreserved:
		Text = "replacement was preserved after an interrupted verification";
		break;
	case NoticeKind::TempCloseFailed:
		Text = "failed to close temporary output";
		CodeLabel = "errno";
		break;
	case NoticeKind::TempLeftBehind:
		Text = "temporary file left behind";
		break;
	}
	// 名前，本文とシステムコールの失敗の番号の書出（名前が無ければ名前の部分を省く）
	std::fputs("[notice] ", Stream);
	if(!Name.empty()) std::fprintf(Stream, "%.*s: ", static_cast<int>(Name.size()), Name.data());
	std::fprintf(Stream, "%.*s", static_cast<int>(Text.size()), Text.data());
	if(!CodeLabel.empty()) std::fprintf(Stream, " (%.*s %lu)", static_cast<int>(CodeLabel.size()), CodeLabel.data(), Code);
	std::fputc('\n', Stream);
	// 終了
	return;
}

namespace {
	thread_local std::vector<FileIO::Notice> *NoticeSink = nullptr; // 此のスレッドで処理中の対象の通知の受け先（無ければ標準エラーへ出す）
	thread_local size_t HeldReleases = 0; // 受け先へ解放の通知の枠を確保した未解放のリソースの数

	/**
	 * リソースを開く前の解放の通知の枠の確保関数
	 * 受け先の容量を，積んだ通知と未解放のリソースの各々の枠が収まる迄伸ばす
	 * 償却 O(1)
	 * @throws std::bad_alloc 枠の領域を確保出来ない場合
	 * @throws std::length_error 枠の要素数上限を超える場合
	 */
	void ReserveRelease() {
		// 受け先の枠の確保と未解放のリソースの計上
		if(NoticeSink) {
			NoticeSink->reserve(NoticeSink->size() + HeldReleases + 1);
			++HeldReleases;
		}
		// 終了
		return;
	}

	/**
	 * 開けなかったリソースと，通知せずに解放したリソースの枠の返却関数
	 * O(1)
	 */
	void ReturnRelease() {
		// 未解放のリソースの計上の取消
		if(NoticeSink && HeldReleases) --HeldReleases;
		// 終了
		return;
	}

	/**
	 * 名前を持たない解放の失敗の通知の記録関数
	 * 処理中の対象の受け先へ，リソースを開く前に確保した枠の中で積む（確保しない）
	 * 受け先が無い主スレッドの収集では標準エラーへ出す
	 * O(1)
	 * @param Kind 通知の種別
	 * @param Code システムコールの失敗の番号
	 */
	void Notify(const FileIO::NoticeKind Kind, const unsigned long Code) {
		// 確保した枠への記録又は標準エラーへの書出
		if(NoticeSink) {
			ReturnRelease();
			NoticeSink->push_back({ std::string(), Kind, Code });
		} else FileIO::PrintNotice(std::string_view(), std::string_view(), Kind, Code, stderr);
		// 終了
		return;
	}
} // namespace

/**
 * 対象の結果の通知の列を受け先に登録するコンストラクター
 * 解放の通知の枠はリソースを開く時に確保し，通知を積む時は確保しない
 * O(1)
 * @param Notices 対象の処理を終える迄寿命を保つ通知の列
 */
FileIO::NoticeGuard::NoticeGuard(std::vector<Notice> &Notices) {
	NoticeSink = &Notices;
	HeldReleases = 0;
	// 終了
	return;
}

/**
 * 受け先の登録を解除し，通知が無ければ枠の領域を返すデストラクター
 * O(1)
 */
FileIO::NoticeGuard::~NoticeGuard() {
	// 通知の無い対象の枠の領域の解放（空の列との交換は確保しない）
	if(NoticeSink->empty()) std::vector<Notice>().swap(*NoticeSink);
	NoticeSink = nullptr;
	HeldReleases = 0;
	// 終了
	return;
}

/**
 * 表示でテキストを持たないコードポイントの判定関数
 * 幅を持たないコードポイントは端末で名前を別の名前に見せる為，表示から落とす
 * O(1)
 * @param Point 判定するコードポイント
 * @return 表示から落とすかの真偽
 */
bool FileIO::IsHiddenPoint(const char32_t Point) {
	// 非表示のコードポイントの範囲の選択
	using DisplaySafety::HiddenRange;
	// 範囲に当たった事の返戻
	for(const HiddenRange &Range : DisplaySafety::Hidden) if(Point > Range.Below && Point < Range.Above) return true;
	// 何れの範囲にも当たらない事の返戻
	return false;
}

/**
 * 前の字の見た目だけを選ぶコードポイントの判定関数
 * 異体字セレクターは字を隠さず並べ替えもしない為，ソースの本文を見せる時は原文の儘残す
 * O(1)
 * @param Point 判定するコードポイント
 * @return 異体字セレクターなら `true`
 */
bool FileIO::IsVariationSelector(const char32_t Point) {
	// 基本多言語面の１６個と，漢字の字体差に使う補助の２４０個かの返戻
	return Point > 0XFDFF && Point < 0XFE10 || Point > 0XE00FF && Point < 0XE01F0;
}

/**
 * 端末制御列の無害化関数（パス名や表示する本文に紛れ込んだ制御文字を落とす）
 * 利用者入力の制御列と，テキストを持たず名前を化けさせるコードポイントを無害化する
 * ソースの本文では水平タブと異体字セレクターを残す（名前の取違を防ぐ必要が無く，落とすと絵文字や漢字の字体が化けて見える）
 * テキスト長 L に対し O(L)
 * @param Text 表示対象の文字列
 * @param IsBody ソースの本文の表示か（`--diff` の行，パス名・警告の文面では偽）
 * @return 制御文字 (C0 / DEL) と `IsHiddenPoint` が落とすコードポイントと不正な UTF-8 のバイトを `?` へ置き換えた文字列
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
std::string FileIO::ForDisplay(const std::string_view Text, const bool IsBody) {
	// UTF-8 の先頭バイトに残るコードポイントのビットの取得
	static constexpr auto GetLeadingMask = [](const size_t Len) -> int {
		// バイト数に対応する先頭ビットの返戻
		switch(Len) {
		case 2:
			return 0X1F;
		case 3:
			return 0XF;
		default:
			return 0X7;
		}
	};
	// UTF-8 の第２バイトだけに在るコードポイントの範囲制約の取得
	static constexpr auto GetContinuationBounds = [](const unsigned char Lead) -> std::pair<unsigned char, unsigned char> {
		// 冗長なエンコーディング・サロゲート・範囲外を除く境界の返戻
		switch(Lead) {
		case 0XE0:
			return { 0X9F, 0XC0 };
		case 0XED:
			return { 0X7F, 0XA0 };
		case 0XF0:
			return { 0X8F, 0XC0 };
		case 0XF4:
			return { 0X7F, 0X90 };
		default:
			return { 0X7F, 0XC0 };
		}
	};
	// 端末で安全に表示するテキストの構築準備
	std::string Safe;
	Safe.reserve(Text.size());
	// ASCII と多バイト列の分離と無効列の１バイト読飛
	// 表示用文字列のバイト走査
	for(size_t Pos = 0; Pos < Text.size();) {
		// 符号の先頭バイト
		const unsigned char Lead = static_cast<unsigned char>(Text[Pos]);
		// ASCII バイトの無害化
		if(Lead < 0X80) {
			Safe += Lead < 0X20 && !(IsBody && Lead == '\t') || Lead == 0X7F ? '?' : static_cast<char>(Lead);
			++Pos;
			continue;
		}
		// 整形式の UTF-8 の並び（Unicode 表 3-7：冗長なエンコーディング・サロゲート・範囲外は第２バイトの範囲で除く）だけの複写
		const size_t Len = Lead > 0XC1 && Lead < 0XE0 ? 2 : Lead > 0XDF && Lead < 0XF0 ? 3 : Lead > 0XEF && Lead < 0XF5 ? 4 : 0;
		bool IsValidRead = Len && Pos + Len <= Text.size();
		char32_t Point = Lead & GetLeadingMask(Len);
		for(size_t Idx = 1; IsValidRead && Idx < Len; ++Idx) {
			const unsigned char Follow = static_cast<unsigned char>(Text[Pos + Idx]);
			const auto [Low, High] = Idx > 1 ? std::pair<unsigned char, unsigned char>{ 0X7F, 0XC0 } : GetContinuationBounds(Lead);
			IsValidRead = Follow > Low && Follow < High;
			Point = Point << 6 | Follow & 0X3F;
		}
		// テキストを持たないコードポイントの `?` への置換（ソースの本文では異体字セレクターだけ原文の儘残す）
		if(!IsValidRead || IsHiddenPoint(Point) && !(IsBody && IsVariationSelector(Point))) {
			Safe += '?';
			Pos += IsValidRead ? Len : 1;
			continue;
		}
		Safe.append(Text.data() + Pos, Len);
		// 妥当なコードポイントだけ元の UTF-8 バイト列を保つ
		Pos += Len;
	}
	// 無害化した文字列の返戻
	return Safe;
}

/**
 * 失敗した入出力の処理系の原因の記録関数
 * O(1)
 * @param Error 原因を必要とする場合の格納先
 */
void FileIO::RecordNativeError(std::error_code *const Error) {
	// 失敗した入出力の処理系の原因の記録
	if(Error) {
		#if defined(_WIN32)
		*Error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
		#else
		*Error = std::error_code(errno, std::generic_category());
		#endif
	}
	// 終了
	return;
}

#if defined(_WIN32)

/**
 * 処理系専用の接頭辞を除いたパスの WTF-8 のテキストの取得関数
 * 処理系専用の接頭辞を表示・収集順に使う通常の絶対名へ統一し，対を成すサロゲートは１文字として，其の他の UTF-16 のコードユニットは其の値を UTF-8 と同じ形でコピーする
 * パス長 P に対し O(P)
 * @param Path 処理系のパス
 * @param IsWellFormed 対を成さないサロゲートが無いかの格納先
 * @return WTF-8 のパス
 * @throws std::bad_alloc テキストの領域を確保出来ない場合
 */
std::string FileIO::GetWtf8Text(const Filesystem::path &Path, bool &IsWellFormed) {
	// 処理系専用の接頭辞の統一
	std::wstring_view Units(Path.native());
	std::string Text;
	if(Units.starts_with(ExtendedUncPrefix)) {
		Text = "\\\\";
		Units.remove_prefix(ExtendedUncPrefix.size());
	} else if(Units.starts_with(ExtendedPathPrefix)) Units.remove_prefix(ExtendedPathPrefix.size());
	Text.reserve(Text.size() + 3 * Units.size());
	IsWellFormed = true;
	// コードユニットの WTF-8 へのコピー
	for(size_t Pos = 0; Pos < Units.size(); ++Pos) {
		uint32_t Point = Units[Pos];
		if(Point > 0XD7FF && Point < 0XE000) {
			if(Point < 0XDC00 && Pos + 1 < Units.size() && Units[Pos + 1] > 0XDBFF && Units[Pos + 1] < 0XE000) {
				Point = 0X10000 + (Point - 0XD800 << 10) + (Units[++Pos] - 0XDC00);
			} else IsWellFormed = false;
		}
		if(Point < 0X80) Text += static_cast<char>(Point);
		else if(Point < 0X800) {
			Text += static_cast<char>(0XC0 | Point >> 6);
			Text += static_cast<char>(0X80 | Point & 0X3F);
		} else if(Point < 0X10000) {
			Text += static_cast<char>(0XE0 | Point >> 12);
			Text += static_cast<char>(0X80 | Point >> 6 & 0X3F);
			Text += static_cast<char>(0X80 | Point & 0X3F);
		} else {
			Text += static_cast<char>(0XF0 | Point >> 18);
			Text += static_cast<char>(0X80 | Point >> 12 & 0X3F);
			Text += static_cast<char>(0X80 | Point >> 6 & 0X3F);
			Text += static_cast<char>(0X80 | Point & 0X3F);
		}
	}
	// WTF-8 のパスの返戻
	return Text;
}

#endif

/**
 * パスの UTF-8 のテキストの取得関数
 * パス長 P に対し O(P)
 * @param Path 処理系のパス
 * @return ANSI 符号ページを経由しない UTF-8 のパス
 * @throws std::bad_alloc テキストの領域を確保出来ない場合
 * @throws std::system_error パスのエンコーディングの変換に失敗した場合
 */
std::string FileIO::GetPathText(const std::filesystem::path &Path) {
	#if defined(_WIN32)
	// 対を成さないサロゲートを持たない名前の WTF-8 は UTF-8 と同じ
	bool IsWellFormed = true;
	std::string Text = GetWtf8Text(Path, IsWellFormed);
	if(!IsWellFormed) throw std::system_error(ERROR_NO_UNICODE_TRANSLATION, std::system_category(), "path is not valid UTF-16");
	// UTF-8 のパスの返戻
	return Text;
	#else
	// 処理系のバイト列の儘の UTF-8 のパスの取得
	const std::u8string Text = Path.u8string();
	// UTF-8 のパスの返戻
	return std::string(Text.begin(), Text.end());
	#endif
}

/**
 * 収集順のキーの取得関数
 * 正しい名前では `GetPathText` と同じ UTF-8 を返し，Windows の対を成さないサロゲートを持つ名前も変換に失敗せず WTF-8 で区別する
 * パス長 P に対し O(P)
 * @param Path 処理系のパス
 * @return パスのバイト列のキー
 * @throws std::bad_alloc キーの領域を確保出来ない場合
 */
std::string FileIO::GetPathKey(const std::filesystem::path &Path) {
	#if defined(_WIN32)
	bool IsWellFormed = true;
	// WTF-8 のキーの返戻
	return GetWtf8Text(Path, IsWellFormed);
	#else
	// UTF-8 のキーの返戻
	return GetPathText(Path);
	#endif
}

#if defined(_WIN32)

#if defined(ShaveFormatFileIoTestHooks)

/**
 * 識別 API の非対応を再現するフックの設定関数
 * O(1)
 * @param IsUnsupported 非対応を再現するか
 */
void FileIO::SetUnsupportedIdentity(const bool IsUnsupported) {
	// 非対応の識別 API の再現状態の設定
	HasUnsupportedIdentity = IsUnsupported;
	// 終了
	return;
}

#endif

/**
 * UTF-16 のコードユニットから安全な表示名を作る関数
 * パス長 P に対し O(P)
 * @param Path 表示だけに使う処理系のパス
 * @return 有効な文字は UTF-8，変換不能なコードユニットはエスケープした表示名
 * @throws std::bad_alloc 表示名の領域を確保出来ない場合
 * @throws std::length_error 表示名の上限を超える場合
 */
std::string FileIO::GetPathDisplay(const Filesystem::path &Path) {
	// 表示名の変換領域の準備
	std::wstring_view Text(Path.native());
	std::string Display;
	// 有効な名前の表示と同じ綴りへ統一してから，変換不能なコードユニットを表示する
	if(Text.starts_with(ExtendedUncPrefix)) {
		Display = "\\\\";
		Text.remove_prefix(ExtendedUncPrefix.size());
	} else if(Text.starts_with(ExtendedPathPrefix)) Text.remove_prefix(ExtendedPathPrefix.size());
	for(size_t Pos = 0; Pos < Text.size();) {
		const bool HasPair =
		Text[Pos] > 0XD7FF && Text[Pos] < 0XDC00 && Pos + 1 < Text.size() && Text[Pos + 1] > 0XDBFF && Text[Pos + 1] < 0XE000;
		const int Units = HasPair ? 2 : 1;
		std::array<char, 8> Buffer {}; // UTF-8 の１文字又はエスケープ `\uFFFF` と終端を収める
		if(
			const int Bytes =
			WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Text.data() + Pos, Units, Buffer.data(), 4, nullptr, nullptr)
		) Display.append(Buffer.data(), static_cast<size_t>(Bytes));
		else {
			std::snprintf(Buffer.data(), Buffer.size(), "\\u%04X", static_cast<unsigned int>(Text[Pos]));
			Display.append(Buffer.data());
		}
		Pos += static_cast<size_t>(Units);
	}
	// 表示だけに制御文字の無害化を適用した返戻
	return ForDisplay(Display);
}

/**
 * 領域番号と１２８ビットの実体番号の取得関数
 * O(1)
 * @param Handle 識別対象のハンドル
 * @param Identity 取得した識別子の格納先
 * @param Error 取得失敗の格納先
 * @return 識別子を取得出来れば `true`
 */
bool FileIO::IsIdentityReadSuccessful(const NativeFile Handle, FileIdentity &Identity, std::error_code *const Error) {
	#if defined(ShaveFormatFileIoTestHooks)
	// 非対応の識別 API の再現
	if(HasUnsupportedIdentity) {
		if(Error) *Error = std::error_code(ERROR_NOT_SUPPORTED, std::system_category());
		// 非対応の API の再現の返戻
		return false;
	}
	#endif
	// ファイルシステムが保証する全桁の識別子の取得
	FILE_ID_INFO Info {};
	if(!GetFileInformationByHandleEx(Handle, FileIdInfo, &Info, sizeof(Info))) {
		RecordNativeError(Error);
		// 識別子を取得出来ない場合の返戻
		return false;
	}
	Identity[0] = Info.VolumeSerialNumber;
	std::memcpy(&Identity[1], Info.FileId.Identifier, sizeof(uint64_t));
	std::memcpy(&Identity[2], Info.FileId.Identifier + sizeof(uint64_t), sizeof(uint64_t));
	// 全桁の識別子を取得した事の返戻
	return true;
}

/**
 * 読取専用で非対応の識別子を未知として扱う関数
 * O(1)
 * @param Handle 識別対象のハンドル
 * @param Identity 取得した識別子（非対応では０）
 * @param Error 取得失敗の格納先
 * @return 識別子を取得出来たか，API が非対応なら `true`
 */
bool FileIO::IsReadIdentitySuccessful(const NativeFile Handle, FileIdentity &Identity, std::error_code *const Error) {
	// 実体識別の失敗理由の準備
	std::error_code Failure;
	// 全桁の識別子を取得した読取の成功の返戻
	if(IsIdentityReadSuccessful(Handle, Identity, &Failure)) return true;
	if(
		Failure.value() != ERROR_INVALID_FUNCTION && Failure.value() != ERROR_INVALID_PARAMETER &&
		Failure.value() != ERROR_NOT_SUPPORTED
	) {
		if(Error) *Error = Failure;
		// 非対応以外の失敗の返戻
		return false;
	}
	Identity = {};
	// 実体共有の根拠にしない未知の識別子の返戻
	return true;
}

/**
 * 既存のエラーを保ち，ハンドル解放の失敗を記録する関数
 * O(1)
 * @param Handle 解放対象のハンドル
 */
void FileIO::Close(void *const Handle) {
	// 解放前のエラー状態の退避
	const int SavedErrno = errno;
	const DWORD SavedError = GetLastError();
	// ハンドル解放失敗の警告
	bool IsClosed = CloseHandle(Handle);
	#if defined(ShaveFormatFileIoTestHooks)
	// 解放の失敗の通知を再現する鉤
	if(ShouldFailRelease && IsClosed) {
		IsClosed = false;
		SetLastError(ERROR_GEN_FAILURE);
	}
	#endif
	if(IsClosed) ReturnRelease();
	else Notify(NoticeKind::HandleCloseFailed, GetLastError());
	errno = SavedErrno;
	// `SavedError` の `SetLastError` 設定
	SetLastError(SavedError);
	// 終了
	return;
}

#endif

/**
 * 既存のエラーを保ち，記述子解放の失敗を記録する関数
 * O(1)
 * @param Descriptor 解放対象の記述子
 */
void FileIO::Close(const int Descriptor) {
	// 呼出前のエラー状態の保存
	const int SavedError = errno;
	// 中断時も再試行せず，再利用された記述子の二重解放を防ぐ
	#if defined(_WIN32)
	int Status = ::_close(Descriptor);
	#else
	int Status = ::close(Descriptor);
	#endif
	#if defined(ShaveFormatFileIoTestHooks)
	// 解放の失敗の通知を再現する鉤
	if(ShouldFailRelease && !Status) {
		Status = -1;
		errno = EIO;
	}
	#endif
	if(!Status) ReturnRelease();
	else Notify(NoticeKind::DescriptorCloseFailed, static_cast<unsigned long>(errno));
	errno = SavedError;
	// 終了
	return;
}

// 領域確保を伴わない終了処理の所有者
// 呼出可能な型は捕捉を持つ無名関数の型から推論される
template<class Action> struct ScopeExit {
	const Action &Cleanup; // 終了時に呼ぶ処理

	/**
	 * デストラクター（所有するリソースの後始末）
	 * 後始末の費用 Q に対し O(Q)
	 */
	~ScopeExit() {
		// 終了時の後始末の実行
		Cleanup();
		// 終了
		return;
	}
};

#if !defined(_WIN32)

// 列挙用のディレクトリーのストリームの例外時も含む所有者
struct DirectoryStreamGuard {
	DIR *const Stream; // 列挙中のストリーム

	/**
	 * デストラクター（既存のエラーを保ち，ストリームの解放の失敗を通知する）
	 * O(1)
	 */
	~DirectoryStreamGuard() {
		// 解放前のエラー状態の退避と解放
		const int SavedError = errno;
		if(!::closedir(Stream)) ReturnRelease();
		else Notify(FileIO::NoticeKind::DirectoryCloseFailed, static_cast<unsigned long>(errno));
		errno = SavedError;
		// 終了
		return;
	}
};

#endif

// 読込・照合用の実体記述子の例外時も含む所有者
struct FileIO::NativeFileGuard {
	#if defined(_WIN32)

	void *Handle; // Windows の実体

	#else

	int Handle; // POSIX の実体

	#endif

	// 記述子の所有状態
	bool HasClosed = false; // 明示的に解放済か
	void Close(); // 所有する実体記述子の解放関数

	~NativeFileGuard(); // 例外時を含めて記述子を解放するデストラクター
};

/**
 * 所有する実体記述子の解放関数
 * O(1)
 */
void FileIO::NativeFileGuard::Close() {
	// 所有する実体記述子の解放
	#if defined(_WIN32)
	const bool IsValid = Handle != INVALID_HANDLE_VALUE;
	#else
	const bool IsValid = Handle > -1;
	#endif
	if(!HasClosed && IsValid) FileIO::Close(Handle);
	HasClosed = true;
	// 終了
	return;
}

/**
 * デストラクター（例外時を含めて記述子を解放する）
 * O(1)
 */
FileIO::NativeFileGuard::~NativeFileGuard() {
	// 所有する記述子の解放
	Close();
	// 終了
	return;
}

#if defined(_WIN32)

/**
 * 処理系の失敗理由の UTF-8 の取得関数
 * 理由の長さ L に対し O(L)
 * @param Error 処理系の失敗理由
 * @return Unicode の理由（取得出来ない場合は安全に表示した処理系のテキスト）
 * @throws std::bad_alloc 理由の領域を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
std::string FileIO::GetNativeErrorText(const std::error_code &Error) {
	// 処理系の理由の取得領域の準備
	wchar_t Text[2048]; // 処理系の理由を最大２０４８コードユニットで受ける
	DWORD Len = Error.category() == std::system_category() ?
	FormatMessageW(
		FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
		nullptr,
		static_cast<DWORD>(Error.value()),
		0,
		Text,
		static_cast<DWORD>(std::size(Text)),
		nullptr
	) :
	0;
	// 表示用変換前の末尾の改行・空白の除去
	while(Len && std::iswspace(Text[Len - 1])) --Len;
	const int Bytes = Len ? WideCharToMultiByte(CP_UTF8, 0, Text, static_cast<int>(Len), nullptr, 0, nullptr, nullptr) : 0;
	if(!Bytes) {
		// 処理系の代替テキストも，末尾の空白を除いてから表示用へ渡す
		const std::string Message = Error.message();
		const size_t End = Message.find_last_not_of(AsciiWhitespaceAnd<'\v'>);
		// Unicode の理由を取得出来ない場合の返戻
		return ForDisplay(End == std::string::npos ? std::string_view() : std::string_view(Message).substr(0, End + 1));
	}
	std::string Result(static_cast<size_t>(Bytes), '\0');
	WideCharToMultiByte(CP_UTF8, 0, Text, static_cast<int>(Len), Result.data(), Bytes, nullptr, nullptr);
	// 安全な UTF-8 の理由の返戻
	return ForDisplay(Result);
}

/**
 * 名前を転送する再解析点かの判定関数
 * O(1)
 * @param Handle リンクを辿らずに開いた実体
 * @param Error 属性取得失敗の格納先（失敗も拒否する）
 * @return シンボリックリンク又はジャンクションの様に名前を転送するタグか，不明なら `true`
 */
bool FileIO::IsNameSurrogate(void *const Handle, std::error_code *const Error) {
	// 名前を転送する再解析点かの判定
	FILE_ATTRIBUTE_TAG_INFO Info {};
	if(!GetFileInformationByHandleEx(Handle, FileAttributeTagInfo, &Info, sizeof(Info))) {
		if(Error) *Error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
		// タグを確定出来ない実体の拒否の返戻
		return true;
	}
	// 名前を転送する再解析点かの返戻
	return Info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT && IsReparseTagNameSurrogate(Info.ReparseTag);
}

#endif

#if defined(ShaveFormatFileIoTestHooks)

/**
 * 保存競合再現用フック設定関数
 * O(1)
 * @param Hook 次の名前変更の直前に１回呼ぶ関数
 */
void FileIO::SetTestHook(void (*const Hook)()) {
	// 公開又は復旧の直前の競合再現用フックの保持
	TestHook = Hook;
	// 終了
	return;
}

/**
 * 公開後競合再現用フック設定関数
 * O(1)
 * @param Hook 次の名前変更の直後に１回呼ぶ関数
 */
void FileIO::SetAfterTestHook(void (*const Hook)()) {
	// 公開又は復旧の直後の競合再現用フックの保持
	AfterTestHook = Hook;
	// 終了
	return;
}

/**
 * 解放の失敗の再現用フック設定関数
 * O(1)
 * @param IsFailing 記述子・ハンドルの解放を失敗と扱う間は `true`
 */
void FileIO::SetReleaseFailure(const bool IsFailing) {
	// 解放の失敗の再現の切替
	ShouldFailRelease = IsFailing;
	// 終了
	return;
}

#endif

/**
 * UTF-8 のパスのテキストの処理系のパスへの変換関数
 * テキスト長 P に対し O(P)
 * @param Text UTF-8 のパスのテキスト
 * @return ANSI 符号ページを経由しない処理系のパス
 * @throws std::bad_alloc パスの領域を確保出来ない場合
 * @throws std::system_error パスのエンコーディングの変換に失敗した場合
 */
Filesystem::path FileIO::PathOf(const std::string_view Text) {
	// UTF-8 のバイト列を文字８型のコードユニットとして渡し，処理系の符号ページへの変換を避ける
	// UTF-8 として読んだパスの返戻
	return Filesystem::path(std::u8string_view(reinterpret_cast<const char8_t *>(Text.data()), Text.size()));
}

/**
 * 元のパスの成分を畳まない絶対パスの取得関数
 * 相対パスの基準だけを解決し，リンクの後の `..` を全成分の非追跡の検査より先に隠さない（整形仕様 11.2）
 * パス長 P に対し O(P)，追加領域 O(P)
 * @param Text 元のパスの UTF-8 のテキスト
 * @param Error 現在地又はパスの根を取得出来ない場合の原因
 * @return 元のパスの成分を保持する絶対パス（取得出来ない場合は空）
 * @throws std::bad_alloc パスの領域を確保出来ない場合
 * @throws std::filesystem::filesystem_error パスのエンコーディングを変換出来ない場合
 * @throws std::length_error パスの格納先の上限を超える場合
 * @throws std::system_error パスのエンコーディングを変換出来ない場合
 */
Filesystem::path FileIO::GetAbsolutePath(const std::string_view Text, std::error_code &Error) {
	// 前回のパス取得エラーの消去
	Error.clear();
	#if defined(_WIN32)
	const Filesystem::path Path = PathOf(GetPathText(PathOf(Text)));
	#else
	const Filesystem::path Path = PathOf(Text);
	#endif
	// 元から絶対パスの場合の返戻
	if(Path.is_absolute()) return Path;
	// 現在地，指定したドライブの現在地，又はドライブ内の根だけの解決
	const Filesystem::path Root =
	Path.has_root_path() ? Filesystem::absolute(Path.root_path(), Error) : Filesystem::current_path(Error);
	// 基準の取得に失敗した場合の返戻
	if(Error) return {};
	// 元のパスの各成分を畳まず付けた絶対パスの返戻
	return Root / Path.relative_path();
}

/**
 * 成分検査済の絶対パスを長いパス対応の API へ渡す関数
 * 元の成分列は呼出側に残し，リンクを検査した前置範囲の `.`，`..` だけを API 用に畳む
 * パス長 P に対し O(P)
 * @param Path 根から順に成分を検査した絶対パス（既存の拡張パスも可）
 * @param ShouldExtend 短い走査根でも拡張パスを使うなら `true`
 * @return 長い Windows パスは拡張パス，其の他は元のパス
 * @throws std::bad_alloc API 用パスの領域を確保出来ない場合
 * @throws std::filesystem::filesystem_error パスのエンコーディングを変換出来ない場合
 */
Filesystem::path FileIO::GetNativePath(const Filesystem::path &Path, [[maybe_unused]] const bool ShouldExtend) {
	#if defined(_WIN32)
	// 強制しない短いパスと既存の拡張パスの其の儘の返戻
	if(!ShouldExtend && Path.native().size() < MAX_PATH || Path.native().starts_with(ExtendedPathPrefix)) return Path;
	// 拡張パスでは処理系が展開しない区切・相対成分の解決
	const std::wstring Text = Path.lexically_normal().make_preferred().native();
	// UNC の共有名を保つ拡張パスの返戻
	if(Text.starts_with(L"\\\\")) return Filesystem::path(std::wstring(ExtendedUncPrefix) + Text.substr(2));
	// ドライブの絶対パスの返戻
	return Filesystem::path(std::wstring(ExtendedPathPrefix) + Text);
	#else
	// 処理系専用の変換が不要なパスの返戻
	return Path;
	#endif
}

/**
 * 原本の同一性と更新情報の取得関数
 * O(1)
 * @param Handle 読込対象の記述子
 * @param Metadata 比較情報の格納先
 * @param FileState POSIX の付帯情報も必要な場合の格納先
 * @param ReadFailure 原因を必要とする場合の格納先
 * @param ShouldVerifyIdentity 非対応の識別 API を書戻の照合で拒否するか
 * @return 通常ファイルの情報を取得出来れば `true`
 */
bool FileIO::IsMetadataReadSuccessful(
	const NativeFile Handle,
	std::array<uint64_t, 10> &Metadata,
	[[maybe_unused]] struct stat *const FileState,
	std::error_code *const ReadFailure,
	[[maybe_unused]] const bool ShouldVerifyIdentity
) {
	// 実行環境毎の原本情報の取得
	#if defined(_WIN32)
	BY_HANDLE_FILE_INFORMATION Info {};
	FILE_BASIC_INFO Basic {};
	FileIdentity Identity {};
	// 書戻の全桁照合と，読取専用の非対応の区別
	// 必要な識別を取得出来ない場合の返戻
	if(
		const bool HasIdentity = ShouldVerifyIdentity ?
		IsIdentityReadSuccessful(Handle, Identity, ReadFailure) :
		IsReadIdentitySuccessful(Handle, Identity, ReadFailure);
		!HasIdentity
	) return false;
	if(!GetFileInformationByHandle(Handle, &Info) || !GetFileInformationByHandleEx(Handle, FileBasicInfo, &Basic, sizeof(Basic))) {
		RecordNativeError(ReadFailure);
		// 情報取得失敗の返戻
		return false;
	}
	if(
		Info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ||
		Info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT && IsNameSurrogate(Handle, ReadFailure)
	) {
		if(ReadFailure && !*ReadFailure) *ReadFailure = std::make_error_code(std::errc::operation_not_supported);
		// 通常ファイル以外の失敗の返戻
		return false;
	}
	// 差替検出用の実体識別子と全更新時刻の退避
	// ファイル状態の領域・実体・寸法・各日時・属性・別名数
	Metadata = {
		Identity[0],
		Identity[1],
		static_cast<uint64_t>(Info.nFileSizeHigh) << 32 | Info.nFileSizeLow,
		static_cast<uint64_t>(Basic.LastWriteTime.QuadPart),
		static_cast<uint64_t>(Basic.ChangeTime.QuadPart),
		static_cast<uint64_t>(Basic.CreationTime.QuadPart),
		Info.dwFileAttributes,
		Info.nNumberOfLinks,
		0,
		Identity[2]
	};
	#else
	struct stat Info {};
	if(::fstat(Handle, &Info)) {
		RecordNativeError(ReadFailure);
		// 情報取得失敗の返戻
		return false;
	}
	if(!S_ISREG(Info.st_mode) || Info.st_size < 0) {
		if(ReadFailure) *ReadFailure = std::make_error_code(std::errc::operation_not_supported);
		// 通常ファイル以外の失敗の返戻
		return false;
	}
	#if defined(__APPLE__)
	const timespec Modified = Info.st_mtimespec, Changed = Info.st_ctimespec;
	#else
	const timespec Modified = Info.st_mtim, Changed = Info.st_ctim;
	#endif
	uint32_t Flags = 0;
	#if defined(__APPLE__)
	Flags = Info.st_flags;
	#elif defined(__linux__)
	int InodeFlags = 0;
	if(::ioctl(Handle, FS_IOC_GETFLAGS, &InodeFlags) && errno != ENOTTY && errno != EOPNOTSUPP) {
		RecordNativeError(ReadFailure);
		// フラグを持たないファイルシステム以外の取得失敗の返戻
		return false;
	}
	Flags = static_cast<uint32_t>(InodeFlags);
	#endif
	if(FileState) *FileState = Info;
	// 秒とナノ秒の個別保持に依る更新見逃しの防止
	// ファイル状態の領域・実体・寸法・各日時・モード
	Metadata = {
		static_cast<uint64_t>(Info.st_dev),
		static_cast<uint64_t>(Info.st_ino),
		static_cast<uint64_t>(Info.st_size),
		static_cast<uint64_t>(Modified.tv_sec),
		static_cast<uint64_t>(Modified.tv_nsec),
		static_cast<uint64_t>(Changed.tv_sec),
		static_cast<uint64_t>(Changed.tv_nsec),
		static_cast<uint64_t>(Info.st_mode),
		Flags
	};
	#endif
	// 取得成功の返戻
	return true;
}

/**
 * 親ディレクトリーを固定するコンストラクター
 * パス成分のシンボリックリンクを辿らず差替競合を拒む
 * 成分数 C とパス長 P に対し O(CP)，追加領域 O(C + P)
 * @param Path 対象パス
 * @param Expected 収集時の親成分と対象の実体（収集の呼出では空）
 * @param Accepted 原文の保持前に求めた大きさと原文の状態
 * @throws std::bad_alloc パス又は実体の識別子の領域を確保出来ない場合
 * @throws std::filesystem::filesystem_error パスのエンコーディングを変換出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::system_error パスのエンコーディングの変換に失敗した場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
FileIO::FileIO(
	const std::string &Path,
	const std::span<const FileIdentity> Expected,
	const std::optional<InputInspection> Accepted
) : InspectionMetadata(Accepted ? std::optional<std::array<uint64_t, 10>>(Accepted->Metadata) : std::nullopt) {
	// 未移管の記述子と一時名の後始末
	const auto Cleanup = [&] -> void {
		// 対象の状態の更新
		if(std::uncaught_exceptions()) {
			#if defined(_WIN32)
			for(void *const Handle : DirHandles) Close(Handle);
			#else
			if(ParentDescriptor > -1) Close(ParentDescriptor);
			#endif
		}
		// 終了
		return;
	};
	const ScopeExit<decltype(Cleanup)> CleanupGuard { Cleanup };
	// 対象パスの絶対名への固定
	std::error_code Error;
	const Filesystem::path Target = GetAbsolutePath(Path, Error);
	if(Error) {
		ReadError = Error;
		// パス解決失敗時の終了
		return;
	}
	// 後続の成分検査と差替で同じ絶対名を使う
	TargetPath = Target;
	#if defined(_WIN32)
	// Windows の親パスハンドル列の構築
	Filesystem::path Parent = Target.root_path();
	const Filesystem::path Relative = Target.parent_path().relative_path();
	Filesystem::path::iterator Part = Relative.begin();
	// UNC のサーバー名だけを開かず，共有名迄を最初の親に含める
	if(Target.root_name().native().starts_with(L"\\\\")) {
		const Filesystem::path Components = Target.relative_path();
		if(Components.empty()) {
			ReadError = std::make_error_code(std::errc::invalid_argument);
			// 共有名の無い UNC の終了
			return;
		}
		Parent /= *Components.begin();
		if(Part != Relative.end()) ++Part;
	}
	// 属性参照だけでは削除共有の検査に参加しない為，通過権限も持って各親成分を固定
	while(true) {
		if(!ParserAllocator::IsWriting()) ParserAllocator::CheckInterruption();
		ReserveRelease();
		const HANDLE Handle = CreateFileW(
			GetNativePath(Parent).c_str(),
			FILE_READ_ATTRIBUTES | FILE_TRAVERSE,
			FILE_SHARE_READ | FILE_SHARE_WRITE,
			nullptr,
			OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
			nullptr
		);
		if(Handle == INVALID_HANDLE_VALUE) {
			ReturnRelease();
			ReadError = std::error_code(static_cast<int>(GetLastError()), std::system_category());
			// 親パスを開けない場合の終了
			return;
		}
		// 固定した親ディレクトリーハンドルの保持
		NativeFileGuard HandleGuard { Handle };
		DirHandles.push_back(Handle);
		HandleGuard.HasClosed = true;
		BY_HANDLE_FILE_INFORMATION Info {};
		if(!GetFileInformationByHandle(Handle, &Info)) {
			ReadError = std::error_code(static_cast<int>(GetLastError()), std::system_category());
			// 親の実体を取得出来ない場合の終了
			return;
		}
		if(Info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT && IsNameSurrogate(Handle, &ReadError)) {
			if(!ReadError) ReadError = std::make_error_code(std::errc::too_many_symbolic_link_levels);
			// 名前を転送する又はタグ不明の親パスでの終了
			return;
		}
		FileIdentity Identity {};
		// 親の全桁の識別子を取得出来ない場合の終了
		if(!IsReadIdentitySuccessful(Handle, Identity, &ReadError)) return;
		ParentIdentities.push_back(Identity);
		if(Part == Relative.end()) break;
		Parent /= *Part;
		++Part;
	}
	#else
	// POSIX の親ディレクトリー記述子の構築
	#if defined(__APPLE__)
	constexpr int DirAccess = O_SEARCH;
	#elif defined(__linux__)
	constexpr int DirAccess = O_PATH;
	#else
	constexpr int DirAccess = O_RDONLY;
	#endif
	ReserveRelease();
	ParentDescriptor = ::open(Target.root_path().c_str(), DirAccess | O_DIRECTORY | O_CLOEXEC);
	if(ParentDescriptor < 0) {
		ReturnRelease();
		ReadError = std::error_code(errno, std::generic_category());
		// 根を開けない場合の終了
		return;
	}
	struct stat RootInfo {};
	if(::fstat(ParentDescriptor, &RootInfo)) {
		ReadError = std::error_code(errno, std::generic_category());
		// 根の実体を確認出来ない場合の終了
		return;
	}
	ParentIdentities.push_back({ static_cast<uint64_t>(RootInfo.st_dev), static_cast<uint64_t>(RootInfo.st_ino), 0 });
	// 親迄の各成分を記述子から相対的に開き，名前解決の差替を防ぐ
	for(const Filesystem::path &Part : Target.parent_path().relative_path()) {
		if(!ParserAllocator::IsWriting()) ParserAllocator::CheckInterruption();
		// 成分毎にリンクを拒否し，確認と次の成分への移動を同じ記述子上で行う
		ReserveRelease();
		const int Next = ::openat(ParentDescriptor, Part.c_str(), DirAccess | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if(Next < 0) {
			ReturnRelease();
			ReadError = std::error_code(errno, std::generic_category());
			// 親成分を開けない場合の終了
			return;
		}
		NativeFileGuard NextGuard { Next };
		struct stat Info {};
		if(::fstat(Next, &Info)) {
			ReadError = std::error_code(errno, std::generic_category());
			// 親成分の実体を確認出来ない場合の終了
			return;
		}
		ParentIdentities.push_back({ static_cast<uint64_t>(Info.st_dev), static_cast<uint64_t>(Info.st_ino), 0 });
		Close(ParentDescriptor);
		ParentDescriptor = Next;
		NextGuard.HasClosed = true;
	}
	#endif
	if(!Expected.empty()) {
		if(!std::ranges::equal(ParentIdentities, Expected.first(Expected.size() - 1))) {
			ReadError = std::make_error_code(std::errc::state_not_recoverable);
			// 収集後の親成分の差替での終了
			return;
		}
		ExpectedIdentity = Expected.back();
	}
	IsReady = true;
	// 終了
	return;
}

/**
 * 生存中の走査親から子の取得を始めるコンストラクター
 * 親は此の子の破棄迄生存し，列挙した実体の固定を維持する必要が有る
 * パス長 P と親成分数 D に対し O(P + D)，追加領域 O(P + D)
 * @param Parent 列挙済の親ディレクトリーの所有者
 * @param Entry 親から列挙した子の名前と実体
 * @param Expected 親成分と子の収集時の実体
 * @throws std::bad_alloc パス又は実体の領域を確保出来ない場合
 * @throws std::length_error パス又は実体の上限を超える場合
 * @throws std::system_error パスを変換出来ない場合
 */
FileIO::FileIO(const FileIO &Parent, const DirectoryEntry &Entry, const std::span<const FileIdentity> Expected) {
	// 固定した走査親と収集した子の対応の確認
	if(
		!Parent.DirectoryIdentity || Expected.size() < 2 || Expected[Expected.size() - 2] != *Parent.DirectoryIdentity ||
		Expected.back() != Entry.Identity
	) {
		ReadError = std::make_error_code(std::errc::state_not_recoverable);
		// 走査親を確認出来ない場合の終了
		return;
	}
	TargetPath = Parent.TargetPath / Entry.Path.filename();
	ParentIdentities.assign(Expected.begin(), Expected.end() - 1);
	// 列挙時に未知の実体は照合しない
	if(Entry.Identity != FileIdentity()) ExpectedIdentity = Entry.Identity;
	#if !defined(_WIN32)
	// 固定済の親の複製に依る全成分の再走査の防止
	ReserveRelease();
	ParentDescriptor = ::fcntl(Parent.DirectoryDescriptor, F_DUPFD_CLOEXEC, 0);
	if(ParentDescriptor < 0) {
		RecordNativeError(&ReadError);
		ReturnRelease();
		// 親の記述子を複製出来ない場合の終了
		return;
	}
	#endif
	IsReady = true;
	// 終了
	return;
}

/**
 * 固定したパスの実体識別子の取得関数
 * パス長 P に対し O(P)
 * @return 実体の領域と番号（取得出来ない場合は空）
 * @throws std::bad_alloc パスの領域を確保出来ない場合
 * @throws std::filesystem::filesystem_error パスのエンコーディングを変換出来ない場合
 * @throws std::system_error パスのエンコーディングの変換に失敗した場合
 */
std::optional<FileIdentity> FileIO::GetIdentity() const {
	// 固定出来ないパスの返戻
	if(!IsReady) return std::nullopt;
	#if defined(_WIN32)
	ReserveRelease();
	const HANDLE Handle = CreateFileW(
		GetNativePath(TargetPath).c_str(),
		FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr,
		OPEN_EXISTING,
		FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr
	);
	// 開けない実体の返戻
	if(Handle == INVALID_HANDLE_VALUE) {
		RecordNativeError(&ReadError);
		ReturnRelease();
		// 実体を開けない事の返戻
		return std::nullopt;
	}
	BY_HANDLE_FILE_INFORMATION Info {};
	FileIdentity Identity {};
	const bool HasInfo = GetFileInformationByHandle(Handle, &Info) &&
	(!(Info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || !IsNameSurrogate(Handle)) &&
	IsReadIdentitySuccessful(Handle, Identity, &ReadError);
	Close(Handle);
	// 不明な実体の返戻
	if(!HasInfo) return std::nullopt;
	// Windows の領域とファイル番号の返戻
	return Identity;
	#else
	struct stat Info {};
	if(
		(
			TargetPath.has_filename() ?
			::fstatat(ParentDescriptor, TargetPath.filename().c_str(), &Info, AT_SYMLINK_NOFOLLOW) :
			::fstat(ParentDescriptor, &Info)
		) || !S_ISREG(Info.st_mode) && !S_ISDIR(Info.st_mode)
	// 不明な実体の返戻
	) return std::nullopt;
	// POSIX の領域と i ノードの返戻
	return FileIdentity{ static_cast<uint64_t>(Info.st_dev), static_cast<uint64_t>(Info.st_ino) };
	#endif
}

/**
 * 実際の名前解決に従う絶対パスの取得関数
 * 大小文字・字の同一視は実体記述子のパスへ反映された結果を用い，別名の実体番号だけでは纏めない（整形仕様 10.3，11.2）
 * 元のパスの各成分は構築時にリンクを辿らず固定し，終端もリンクを辿らず開く
 * パス長 P と，複数の名前を持つ実体の記述子のパスが開いた綴りと異なる場合の親の項目数 E に対し O(P + E)，追加領域 O(P)
 * @return ファイルシステムが返す名前の絶対パスの収集順のキー（`GetPathKey` の形，取得出来ない場合は空）
 * @throws std::bad_alloc パスの領域を確保出来ない場合
 * @throws std::filesystem::filesystem_error パスのエンコーディングを変換出来ない場合
 * @throws std::length_error パスの格納先の上限を超える場合
 * @throws std::system_error パスのエンコーディングを変換出来ない場合
 */
std::optional<std::string> FileIO::GetNormalizedPath() const {
	// 固定出来ないパスの返戻
	if(!IsReady) return std::nullopt;
	#if defined(_WIN32)
	ReserveRelease();
	const HANDLE Handle = CreateFileW(
		GetNativePath(TargetPath).c_str(),
		FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr,
		OPEN_EXISTING,
		FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr
	);
	if(Handle == INVALID_HANDLE_VALUE) {
		RecordNativeError(&ReadError);
		ReturnRelease();
		// 終端を開けない場合の返戻
		return std::nullopt;
	}
	const NativeFileGuard Guard { Handle };
	BY_HANDLE_FILE_INFORMATION Info {};
	if(!GetFileInformationByHandle(Handle, &Info)) {
		RecordNativeError(&ReadError);
		// 実体を識別出来ない場合の返戻
		return std::nullopt;
	}
	if(Info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT && IsNameSurrogate(Handle, &ReadError)) {
		if(!ReadError) ReadError = std::make_error_code(std::errc::too_many_symbolic_link_levels);
		// 名前を転送する終端の返戻
		return std::nullopt;
	}
	FileIdentity Identity {};
	// 全桁の識別子を取得出来ない場合の返戻
	if(!IsReadIdentitySuccessful(Handle, Identity, &ReadError)) return std::nullopt;
	#else
	#if defined(__APPLE__)
	constexpr int Access = O_EVTONLY;
	#elif defined(__linux__)
	constexpr int Access = O_PATH;
	#else
	constexpr int Access = O_RDONLY;
	#endif
	ReserveRelease();
	const int Handle = ::openat(ParentDescriptor, TargetPath.filename().c_str(), Access | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
	if(Handle < 0) {
		RecordNativeError(&ReadError);
		ReturnRelease();
		// 終端を開けない場合の返戻
		return std::nullopt;
	}
	const NativeFileGuard Guard { Handle };
	struct stat Info {};
	if(::fstat(Handle, &Info)) {
		RecordNativeError(&ReadError);
		// 実体を識別出来ない場合の返戻
		return std::nullopt;
	}
	if(!S_ISREG(Info.st_mode)) {
		ReadError = std::make_error_code(std::errc::operation_not_supported);
		// 通常ファイル以外の終端の返戻
		return std::nullopt;
	}
	const FileIdentity Identity { static_cast<uint64_t>(Info.st_dev), static_cast<uint64_t>(Info.st_ino) };
	#endif
	if(ExpectedIdentity && *ExpectedIdentity != Identity) {
		ReadError = std::make_error_code(std::errc::state_not_recoverable);
		// 収集した終端の差替の返戻
		return std::nullopt;
	}
	#if defined(_WIN32)
	// ファイルシステムの正規名の寸法取得と転写
	const DWORD Size = GetFinalPathNameByHandleW(Handle, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
	if(!Size) {
		RecordNativeError(&ReadError);
		// パスの寸法を取得出来ない場合の返戻
		return std::nullopt;
	}
	std::wstring Path(Size, L'\0');
	const DWORD Len = GetFinalPathNameByHandleW(Handle, Path.data(), Size, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
	if(!Len || Len > Size - 1) {
		if(!Len) RecordNativeError(&ReadError);
		else ReadError = std::make_error_code(std::errc::filename_too_long);
		// パスを転写出来ない場合の返戻
		return std::nullopt;
	}
	Path.resize(Len);
	// 実際の名前解決が返した絶対パスの返戻
	return GetPathKey(Filesystem::path(Path));
	#else
	std::array<char, PATH_MAX> Path {};
	#if defined(__APPLE__)
	if(::fcntl(Handle, F_GETPATH, Path.data())) {
		RecordNativeError(&ReadError);
		// パスを取得出来ない場合の返戻
		return std::nullopt;
	}
	const std::string Resolved = Path.data();
	// 名前が１つの実体の，実際の名前解決が返した絶対パスの返戻
	if(Info.st_nlink < 2) return Resolved;
	// 複数の名前を持つ実体の記述子のパスは，他の処理が後から引いた別名へ変わる為，固定した親のパスと開いた項目から求める
	if(::fcntl(ParentDescriptor, F_GETPATH, Path.data())) {
		RecordNativeError(&ReadError);
		// 親のパスを取得出来ない場合の返戻
		return std::nullopt;
	}
	const std::string_view Parent = Path.data();
	const std::string Prefix = Parent.ends_with('/') ? std::string(Parent) : std::string(Parent) + '/',
	Name = TargetPath.filename().native();
	// 開いた綴りの儘の項目の返戻
	if(Resolved == Prefix + Name) return Resolved;
	// 大小文字等を同一視した綴りは，同じ実体を指す親の項目の名前へ揃え，別の項目へは纏めない
	ReserveRelease();
	const int ScanDescriptor = ::openat(ParentDescriptor, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if(ScanDescriptor < 0) ReturnRelease();
	NativeFileGuard ScanGuard { ScanDescriptor };
	DIR *const Stream = ScanDescriptor < 0 ? nullptr : ::fdopendir(ScanDescriptor);
	// 親の項目を列挙出来ない場合の開いた綴りの返戻
	if(!Stream) return Prefix + Name;
	ScanGuard.HasClosed = true;
	const DirectoryStreamGuard StreamGuard { Stream };
	std::vector<std::string> Names;
	while(true) {
		errno = 0;
		const struct dirent *const Entry = ::readdir(Stream);
		if(!Entry) {
			// 列挙が途切れた場合の開いた綴りの返戻
			if(errno) return Prefix + Name;
			break;
		}
		if(Entry->d_ino == Info.st_ino) Names.emplace_back(Entry->d_name);
	}
	// 開いた綴りの項目が在るか，同じ実体の項目が無い場合の開いた綴りのパスの返戻
	if(Names.empty() || std::ranges::find(Names, Name) != Names.end()) return Prefix + Name;
	// 同じ実体の項目が１つの場合の其の名前のパスの返戻
	if(Names.size() == 1) return Prefix + Names.front();
	// 名前解決が返したパスの親より後の部分
	const std::string_view Tail = std::string_view(Resolved).substr(std::min(Resolved.size(), Prefix.size()));
	// 同じ親に複数の別名が在る場合は，名前解決が返した同じ親の項目の名前を使い，其れ以外は開いた綴りのパスの返戻
	return Resolved.starts_with(Prefix) && std::ranges::find(Names, Tail) != Names.end() ? Resolved : Prefix + Name;
	#elif defined(__linux__)
	// 記述子が指す名前の取得（別のハードリンクの名前へ置き換えない）
	const ssize_t Len = ::readlink(("/proc/self/fd/" + std::to_string(Handle)).c_str(), Path.data(), Path.size());
	if(Len < 0 || static_cast<size_t>(Len) == Path.size()) {
		if(Len < 0) RecordNativeError(&ReadError);
		else ReadError = std::make_error_code(std::errc::filename_too_long);
		// パスを取得出来ない場合の返戻
		return std::nullopt;
	}
	// 実際の名前解決が返した絶対パスの返戻
	return std::string(Path.data(), static_cast<size_t>(Len));
	#else
	ReadError = std::make_error_code(std::errc::operation_not_supported);
	// 実体からのパス取得を持たない処理系の返戻
	return std::nullopt;
	#endif
	#endif
}

/**
 * 読込中の更新を検査する原本取得・照合関数
 * O(B)（B は原本のバイト数）
 * @param Handle 読込対象の記述子
 * @param ShouldCompare 取得済の控えと照合する場合は `true`
 * @param MaxSize 読込を許す最大寸法
 * @param Bytes 原本の格納先又は照合元
 * @param Metadata 比較情報の格納先又は照合元
 * @param ReadFailure 原因を必要とする場合の格納先
 * @param Expected 収集時の実体識別（状態全体の期待が無い場合だけ照合する）
 * @param ExpectedMetadata 大きさを確かめた時の原文の状態（指定時は実体識別より優先する）
 * @param ShouldReadPrefix 原本の先頭の `MaxSize` バイト迄だけを読むか（照合と併用しない）
 * @return 読込前後で更新が無く，照合時は内容も一致すれば `true`
 * @throws std::bad_alloc 初回取得で確定寸法の領域を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
bool FileIO::IsStableReadSuccessful(
	const NativeFile Handle,
	const bool ShouldCompare,
	const size_t MaxSize,
	std::string &Bytes,
	std::array<uint64_t, 10> &Metadata,
	std::error_code *const ReadFailure,
	const FileIdentity *const Expected,
	const std::array<uint64_t, 10> *const ExpectedMetadata,
	const bool ShouldReadPrefix
) {
	// 読込前後の状態格納域の準備
	std::array<uint64_t, 10> Before {}, After {};
	// 記述子情報を取得出来ない場合の失敗の返戻
	if(!IsMetadataReadSuccessful(Handle, Before, nullptr, ReadFailure)) return false;
	if(ExpectedMetadata ? Before != *ExpectedMetadata : Expected && FileIdentity{ Before[0], Before[1], Before[9] } != *Expected) {
		if(ReadFailure) *ReadFailure = std::make_error_code(std::errc::state_not_recoverable);
		// 収集後の対象の差替の拒否の返戻
		return false;
	}
	if(ShouldCompare ? Before != Metadata : !ShouldReadPrefix && Before[2] > MaxSize) {
		if(ReadFailure) {
			*ReadFailure = std::make_error_code(ShouldCompare ? std::errc::state_not_recoverable : std::errc::file_too_large);
		}
		// 原本変化又は入力上限の超過時の失敗の返戻
		return false;
	}
	// 先頭だけを読む場合は，上限を超える分を読まない
	const size_t Size = static_cast<size_t>(ShouldReadPrefix ? std::min<uint64_t>(Before[2], MaxSize) : Before[2]);
	// 初回取得だけ確定寸法へ伸ばし，照合時は控えの領域を変更しない
	if(!ShouldCompare) Bytes.resize(Size);
	#if defined(_WIN32)
	// Windows の読込位置を先頭へ戻せない場合の失敗の返戻（同一記述子で再照合する為）
	if(!SetFilePointerEx(Handle, LARGE_INTEGER{}, nullptr, FILE_BEGIN)) {
		RecordNativeError(ReadFailure);
		// 読込位置を戻せない場合の失敗の返戻
		return false;
	}
	#endif
	// 原本の追加複写せず，固定長の領域で分割照合
	std::array<char, 65536> Buf {}; // 原文を 64 KiB ずつ読み進める固定領域
	for(size_t Done = 0;;) {
		// 先頭だけを読む場合は，後続の有無を問わず読み終える
		if(ShouldReadPrefix && Done == Size) break;
		// 読み終えた後も１バイト試し，寸法取得直後の追記の検出
		const size_t Requested = Done < Size ? std::min(Buf.size(), Size - Done) : 1;
		#if defined(_WIN32)
		DWORD Count = 0;
		if(!::ReadFile(Handle, Buf.data(), static_cast<DWORD>(Requested), &Count, nullptr)) {
			RecordNativeError(ReadFailure);
			// Windows の読込失敗の返戻
			return false;
		}
		#else
		const ssize_t Count = ::pread(Handle, Buf.data(), Requested, static_cast<off_t>(Done));
		// 割込に因る POSIX 読込の再試行
		if(Count < 0 && errno == EINTR) continue;
		if(Count < 0) {
			RecordNativeError(ReadFailure);
			// POSIX の読込失敗の返戻
			return false;
		}
		#endif
		// 予定寸法読込後の追記検査
		if(Done == Size) {
			if(Count) {
				if(ReadFailure) *ReadFailure = std::make_error_code(std::errc::state_not_recoverable);
				// 寸法確認後に追記された場合の失敗の返戻
				return false;
			}
			break;
		}
		if(!Count) {
			if(ReadFailure) *ReadFailure = std::make_error_code(std::errc::state_not_recoverable);
			// 予定寸法より前に終端した場合の失敗の返戻
			return false;
		}
		const size_t ReadSize = static_cast<size_t>(Count);
		if(ShouldCompare && !std::equal(Buf.data(), Buf.data() + ReadSize, Bytes.data() + Done)) {
			if(ReadFailure) *ReadFailure = std::make_error_code(std::errc::state_not_recoverable);
			// 原本の内容が変化した場合の失敗の返戻
			return false;
		// 初回読込バイト列への転写
		} else if(!ShouldCompare) std::copy_n(Buf.data(), ReadSize, Bytes.data() + Done);
		// 部分読込の分だけ次の照合位置を進める
		Done += ReadSize;
	}
	// 読込後の情報を取得出来ない場合の失敗の返戻
	if(!IsMetadataReadSuccessful(Handle, After, nullptr, ReadFailure)) return false;
	if(Before != After) {
		if(ReadFailure) *ReadFailure = std::make_error_code(std::errc::state_not_recoverable);
		// 読込中に原本が更新された場合の失敗の返戻
		return false;
	}
	Metadata = Before;
	// 原本取得・照合成功の返戻
	return true;
}

/**
 * 親ディレクトリーの固定を解除するデストラクター
 * 保持する親の記述子数 D に対し O(D)
 */
FileIO::~FileIO() {
	// 構築途中で保持した親リソースの全解放
	#if defined(_WIN32)
	for(void *const Handle : DirHandles) Close(Handle);
	#else
	if(DirectoryDescriptor > -1) Close(DirectoryDescriptor);
	if(ParentDescriptor > -1) Close(ParentDescriptor);
	#endif
	// 終了
	return;
}

/**
 * 原文を読まず解析前の大きさと状態を求める関数
 * パス長 P に対し O(P)
 * @return 原文の寸法と状態（入力上限超過は上限と１の和，開けない場合と収集後の同一性の照合に失敗した場合は空）
 * @throws std::bad_alloc パスの変換の領域を確保出来ない場合
 * @throws std::system_error 呼出先の入出力が失敗した場合
 */
std::optional<FileIO::InputInspection> FileIO::InspectInput() const {
	// 親を固定出来ない原文の返戻
	if(!IsReady) return std::nullopt;
	ReserveRelease();
	#if defined(_WIN32)
	const NativeFile Handle = CreateFileW(
		GetNativePath(TargetPath).c_str(),
		GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr,
		OPEN_EXISTING,
		FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr
	);
	const bool IsOpen = Handle != INVALID_HANDLE_VALUE;
	#else
	const NativeFile Handle =
	::openat(ParentDescriptor, TargetPath.filename().c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
	const bool IsOpen = Handle > -1;
	#endif
	const NativeFileGuard Guard { Handle };
	if(!IsOpen) {
		RecordNativeError(&ReadError);
		ReturnRelease();
		// 読込口を取得出来ない事の返戻
		return std::nullopt;
	}
	InputInspection Result;
	// 原文の状態を取得出来ない事の返戻
	if(!IsMetadataReadSuccessful(Handle, Result.Metadata, nullptr, &ReadError)) return std::nullopt;
	if(ExpectedIdentity && FileIdentity{ Result.Metadata[0], Result.Metadata[1], Result.Metadata[9] } != *ExpectedIdentity) {
		ReadError = std::make_error_code(std::errc::state_not_recoverable);
		// 収集後に対象の実体が変わった事の返戻
		return std::nullopt;
	}
	Result.Bytes = Result.Metadata[2] > MaxInputBytes ? MaxInputBytes + 1 : static_cast<size_t>(Result.Metadata[2]);
	// 原文の寸法と状態の返戻
	return Result;
}

/**
 * 親成分と対象の収集時の実体の取得関数
 * 親成分数 D に対し O(D)，追加領域 O(D)
 * @return 親成分と対象の識別子（対象を取得出来なければ空）
 * @throws std::bad_alloc 識別子の領域を確保出来ない場合
 * @throws std::filesystem::filesystem_error パスの変換又は対象の列挙に失敗した場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
std::vector<FileIdentity> FileIO::GetPathIdentity() const {
	// 保持する原本の実体の取得
	const std::optional<FileIdentity> Identity = GetIdentity();
	// 収集時の対象を開けない事の返戻
	if(!Identity) return {};
	if(*Identity == FileIdentity() || std::ranges::find(ParentIdentities, FileIdentity()) != ParentIdentities.end()) {
		ReadError = std::make_error_code(std::errc::operation_not_supported);
	}
	std::vector<FileIdentity> Result = ParentIdentities;
	Result.push_back(*Identity);
	// 取得済の成分は照合し，未知の番号を実体共有へ使わない成分列の返戻
	return Result;
}

/**
 * 固定したディレクトリーからのエントリー列挙関数
 * 親成分と終端をリンク非追跡で取得し，収集時の実体と一致した対象だけを列挙する
 * エントリー数 E とパス長 P，親成分数 D に対し O(EP + D)，追加領域 O(EP + D)
 * @param Entries エントリーと個別の読取失敗の格納先
 * @param Identity 列挙したディレクトリー迄の実体列の格納先
 * @param ShouldCollect 実体の識別が必要なエントリーの選択（空なら全て）
 * @return 列挙を完了すれば `true`，起点又は列挙の取得失敗なら `false`
 * @throws std::bad_alloc エントリー又はパスの領域を確保出来ない場合
 * @throws std::filesystem::filesystem_error パスを変換出来ない場合
 * @throws std::length_error エントリー又はパスの上限を超える場合
 * @throws std::system_error パスを変換出来ない場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
bool FileIO::IsDirectoryReadSuccessful(
	std::vector<DirectoryEntry> &Entries,
	std::vector<FileIdentity> &Identity,
	const std::function<bool(const DirectoryEntry &)> &ShouldCollect
) {
	// 出力先の初期化と，親成分を固定出来なかった対象の拒否
	Entries.clear();
	Identity.clear();
	DirectoryIdentity.reset();
	// 親成分を保持出来なかった失敗の返戻
	if(!IsReady) return false;
	ReadError.clear();
	const Filesystem::path &Target = TargetPath;
	#if defined(_WIN32)
	// 属性参照だけでは削除共有の検査に参加しない為，通過権限も持って終端を固定
	ReserveRelease();
	const HANDLE Handle = CreateFileW(
		GetNativePath(Target).c_str(),
		FILE_READ_ATTRIBUTES | FILE_TRAVERSE,
		FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr,
		OPEN_EXISTING,
		FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr
	);
	if(Handle == INVALID_HANDLE_VALUE) {
		RecordNativeError(&ReadError);
		ReturnRelease();
		// 終端を固定出来ない失敗の返戻
		return false;
	}
	NativeFileGuard HandleGuard { Handle };
	DirHandles.push_back(Handle);
	HandleGuard.HasClosed = true;
	BY_HANDLE_FILE_INFORMATION Info {};
	if(!GetFileInformationByHandle(Handle, &Info)) {
		RecordNativeError(&ReadError);
		// 終端の状態を取得出来ない失敗の返戻
		return false;
	}
	if(Info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT && IsNameSurrogate(Handle, &ReadError)) {
		if(!ReadError) ReadError = std::make_error_code(std::errc::too_many_symbolic_link_levels);
		// 名前を転送する終端の拒否
		return false;
	}
	if(!(Info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
		ReadError = std::make_error_code(std::errc::not_a_directory);
		// ディレクトリー以外の拒否
		return false;
	}
	FileIdentity Actual {};
	// 識別失敗の返戻
	if(!IsReadIdentitySuccessful(Handle, Actual, &ReadError)) return false;
	const bool HasSharedRoot = Target.root_name().native().starts_with(L"\\\\") && Target.parent_path().relative_path().empty();
	#else
	// 確認と列挙を同じディレクトリー記述子へ固定
	ReserveRelease();
	const int Handle = ::openat(
		ParentDescriptor,
		Target.has_filename() ? Target.filename().c_str() : ".",
		O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC
	);
	if(Handle < 0) {
		RecordNativeError(&ReadError);
		ReturnRelease();
		// 終端を固定出来ない失敗の返戻
		return false;
	}
	NativeFileGuard HandleGuard { Handle };
	struct stat Info {};
	if(::fstat(Handle, &Info)) {
		RecordNativeError(&ReadError);
		// 終端の実体を取得出来ない失敗の返戻
		return false;
	}
	const FileIdentity Actual { static_cast<uint64_t>(Info.st_dev), static_cast<uint64_t>(Info.st_ino), 0 };
	constexpr bool HasSharedRoot = false;
	#endif
	// 既知の収集時の終端の照合（未知の番号は，削除共有を禁じた Windows の保持中だけ許す）
	if(ExpectedIdentity && *ExpectedIdentity != Actual) {
		ReadError = std::make_error_code(std::errc::state_not_recoverable);
		// 収集後の終端の差替の拒否
		return false;
	}
	DirectoryIdentity = Actual;
	Identity = ParentIdentities;
	if(Target.has_filename() && !HasSharedRoot) Identity.push_back(Actual);
	#if defined(_WIN32)
	// 全成分を削除共有無で保持した名前からの列挙
	std::error_code ScanError;
	Filesystem::directory_iterator Iter(GetNativePath(Target, true), ScanError);
	const Filesystem::directory_iterator End;
	while(!ScanError && Iter != End) {
		ParserAllocator::CheckInterruption();
		DirectoryEntry Entry;
		Entry.Path = Iter->path();
		bool IsSelected = !ShouldCollect, HasSelection = IsSelected;
		// 名前の除外に不要な実体照会を始めず，必要なディレクトリーだけ削除共有を禁じる
		const DWORD Attributes = GetFileAttributesW(Entry.Path.c_str());
		if(Attributes == INVALID_FILE_ATTRIBUTES) RecordNativeError(&Entry.Error);
		else {
			const bool HasDirectory = Attributes & FILE_ATTRIBUTE_DIRECTORY;
			if(!(Attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
				Entry.Status = Filesystem::file_status(HasDirectory ? Filesystem::file_type::directory : Filesystem::file_type::regular);
				if(!HasSelection) {
					IsSelected = ShouldCollect(Entry);
					HasSelection = true;
				}
			}
			if(!HasSelection || IsSelected) {
				ReserveRelease();
				const HANDLE Child = CreateFileW(
					Entry.Path.c_str(),
					FILE_READ_ATTRIBUTES | (HasDirectory ? FILE_TRAVERSE : 0),
					FILE_SHARE_READ | FILE_SHARE_WRITE | (HasDirectory ? 0 : FILE_SHARE_DELETE),
					nullptr,
					OPEN_EXISTING,
					FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
					nullptr
				);
				if(Child == INVALID_HANDLE_VALUE) {
					RecordNativeError(&Entry.Error);
					ReturnRelease();
				} else {
					NativeFileGuard ChildGuard { Child };
					BY_HANDLE_FILE_INFORMATION ChildInfo {};
					if(!GetFileInformationByHandle(Child, &ChildInfo)) RecordNativeError(&Entry.Error);
					else {
						const bool IsDirectory = ChildInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
						const bool IsLinked = ChildInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT && IsNameSurrogate(Child, &Entry.Error);
						Entry.IsDirectoryLink = IsLinked && IsDirectory;
						const Filesystem::file_status ActualStatus(
							IsLinked ? Filesystem::file_type::symlink : IsDirectory ? Filesystem::file_type::directory : Filesystem::file_type::regular
						);
						if(Entry.Status.type() != Filesystem::file_type::none && Entry.Status.type() != ActualStatus.type()) {
							Entry.Error = std::make_error_code(std::errc::state_not_recoverable);
						}
						Entry.Status = ActualStatus;
						if(IsDirectory && !HasDirectory) Entry.Error = std::make_error_code(std::errc::state_not_recoverable);
						if(!HasSelection) {
							IsSelected = ShouldCollect(Entry);
							HasSelection = true;
						}
						if(
							IsSelected && !IsLinked && !Entry.Error && IsReadIdentitySuccessful(Child, Entry.Identity, &Entry.Error) && IsDirectory &&
							Entry.Identity == FileIdentity()
						) {
							DirHandles.push_back(Child);
							ChildGuard.HasClosed = true;
						}
					}
				}
			}
		}
		if(!HasSelection) IsSelected = ShouldCollect(Entry);
		if(IsSelected) Entries.push_back(std::move(Entry));
		Iter.increment(ScanError);
	}
	ReadError = ScanError;
	#else
	// 親から子へ同じ実体を渡す記述子と，読進位置を持つストリームの所有権の分離
	if(DirectoryDescriptor > -1) Close(DirectoryDescriptor);
	DirectoryDescriptor = Handle;
	HandleGuard.HasClosed = true;
	ReserveRelease();
	const int ScanDescriptor = ::fcntl(Handle, F_DUPFD_CLOEXEC, 0);
	if(ScanDescriptor < 0) {
		RecordNativeError(&ReadError);
		ReturnRelease();
		// 列挙用の記述子を複製出来ない失敗の返戻
		return false;
	}
	NativeFileGuard ScanGuard { ScanDescriptor };
	DIR *const Stream = ::fdopendir(ScanDescriptor);
	if(!Stream) {
		RecordNativeError(&ReadError);
		// 列挙用ストリームを取得出来ない失敗の返戻
		return false;
	}
	ScanGuard.HasClosed = true;
	const DirectoryStreamGuard StreamGuard { Stream };
	while(true) {
		ParserAllocator::CheckInterruption();
		errno = 0;
		const struct dirent *const NativeEntry = ::readdir(Stream);
		if(!NativeEntry) {
			if(errno) RecordNativeError(&ReadError);
			break;
		}
		const std::string_view Name(NativeEntry->d_name);
		if(Name == "." || Name == "..") continue;
		DirectoryEntry Entry;
		Entry.Path = Target / NativeEntry->d_name;
		struct stat ChildInfo {};
		if(::fstatat(Handle, NativeEntry->d_name, &ChildInfo, AT_SYMLINK_NOFOLLOW)) RecordNativeError(&Entry.Error);
		else {
			const Filesystem::file_type Type = S_ISLNK(ChildInfo.st_mode) ? Filesystem::file_type::symlink : S_ISDIR(ChildInfo.st_mode) ?
			Filesystem::file_type::directory :
			S_ISREG(ChildInfo.st_mode) ? Filesystem::file_type::regular : Filesystem::file_type::unknown;
			Entry.Status = Filesystem::file_status(Type);
			Entry.Identity = { static_cast<uint64_t>(ChildInfo.st_dev), static_cast<uint64_t>(ChildInfo.st_ino), 0 };
			// リンク先の種類だけを計数用に照会し，配下の列挙には使わない
			if(Type == Filesystem::file_type::symlink) {
				struct stat LinkedInfo {};
				Entry.IsDirectoryLink = !::fstatat(Handle, NativeEntry->d_name, &LinkedInfo, 0) && S_ISDIR(LinkedInfo.st_mode);
			}
		}
		if(!ShouldCollect || ShouldCollect(Entry)) Entries.push_back(std::move(Entry));
	}
	#endif
	// 途中迄の列挙も呼出側へ渡し，読めた兄弟を失わない結果の返戻
	return !ReadError;
}

/**
 * 書戻前の別名の数の取得関数
 * O(1)
 * @return 固定した親上の別名の数（Windows では読込時の数，取得出来なければ０）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::system_error パスのエンコーディングの変換に失敗した場合
 */
uint64_t FileIO::GetLinkCount() const {
	// 書戻前の別名の数の取得
	#if defined(_WIN32)
	// 読込時の別名数の返戻
	return LastRead ? LastRead->Metadata[7] : 0;
	#else
	struct stat Info {};
	// 固定した親上の別名数の返戻
	return !::fstatat(ParentDescriptor, TargetPath.filename().c_str(), &Info, AT_SYMLINK_NOFOLLOW) ?
	static_cast<uint64_t>(Info.st_nlink) :
	0;
	#endif
}

/**
 * 読込失敗の原因の取得関数
 * O(1)
 * @return 記録した読込失敗の原因
 */
std::error_code FileIO::GetReadError() const {
	// 読込失敗の原因の返戻
	return ReadError;
}

/**
 * 書戻の照合の読込関数
 * メモリーを確保出来ない読込も照合出来なかった物とし，公開名の交換の前後で例外で抜けずに復旧・警告のパスへ進める
 * 読込上限 B に対し O(B)
 * @param Handle 読込対象の記述子
 * @param MaxSize 読込を許す最大寸法
 * @param State 内容と比較情報の格納先
 * @return 読込前後で更新が無く読めれば `true`
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
bool FileIO::IsReadBackSuccessful(const NativeFile Handle, const size_t MaxSize, ReadState &State) {
	// 失敗の通知を伴う処理の実行
	try {
		// 読込の成否の返戻
		return IsStableReadSuccessful(Handle, false, MaxSize, State.Bytes, State.Metadata);
	} catch(const std::bad_alloc &) {
		// メモリーを確保出来ない読込の失敗の返戻
		return false;
	}
}

/**
 * ファイル読込関数
 * 原文長 B と保持する親パスの成分数 D に対し O(B + D)
 * @param Src 読み込んだ内容の格納先（BOM を含む原本の儘）
 * @param ShouldKeepWriteBaseline 書戻の照合の為に原本を保持するか
 * @param Prefix 言語判定の為に先頭の此のバイト数迄だけを読み，書戻の基準を保持しない場合の上限（無ければ全体を読む）
 * @return 読込成功時 `true`
 * @throws std::bad_alloc 読込領域を確保出来ない場合
 * @throws std::filesystem::filesystem_error 処理系のパスの取得又は変換に失敗した場合
 * @throws std::system_error パスのエンコーディングの変換に失敗した場合
 */
bool FileIO::IsFileReadSuccessful(
	std::string &Src,
	const bool ShouldKeepWriteBaseline,
	const std::optional<size_t> Prefix
) const {
	// 前回読込の基準の無効化
	LastRead.reset();
	// 親パスを固定出来ない読込の失敗の返戻
	if(!IsReady) return false;
	ReadError.clear();
	// 固定した親からの対象ファイルの取得
	ReserveRelease();
	#if defined(_WIN32)
	const NativeFile Handle = CreateFileW(
		GetNativePath(TargetPath).c_str(),
		GENERIC_READ,
		FILE_SHARE_READ,
		nullptr,
		OPEN_EXISTING,
		FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr
	);
	if(Handle == INVALID_HANDLE_VALUE) {
		ReadError = std::error_code(static_cast<int>(GetLastError()), std::system_category());
		ReturnRelease();
		// Windows の開込失敗の返戻
		return false;
	}
	#else
	const NativeFile Handle =
	::openat(ParentDescriptor, TargetPath.filename().c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
	if(Handle < 0) {
		ReadError = std::error_code(errno, std::generic_category());
		ReturnRelease();
		// POSIX の開込失敗の返戻
		return false;
	}
	#endif
	// 更新を検出する安定読込と記述子の解放
	ReadState State;
	bool IsReadOk = false;
	try {
		IsReadOk = IsStableReadSuccessful(
			Handle,
			false,
			Prefix.value_or(MaxInputBytes),
			State.Bytes,
			State.Metadata,
			&ReadError,
			ExpectedIdentity ? &*ExpectedIdentity : nullptr,
			InspectionMetadata ? &*InspectionMetadata : nullptr,
			Prefix.has_value()
		);
	} catch(...) {
		Close(Handle);
		throw;
	}
	Close(Handle);
	// 読込中の変更又は取得を検証出来ない場合の返戻
	if(!IsReadOk) return false;
	// 書戻時だけ原本を控え，其の他の入口は読込領域を渡す
	if(ShouldKeepWriteBaseline && !Prefix) {
		LastRead = std::move(State);
		Src = LastRead->Bytes;
	} else Src = std::move(State.Bytes);
	// 読込成功の返戻
	return true;
}

/**
 * 処理番号取得関数（一時ファイル名の一意化に用いる）
 * O(1)
 * @return 現在の処理番号
 */
unsigned long FileIO::GetProcessId() {
	// 実行環境毎の処理番号の取得
	#if defined(_WIN32)
	const int Raw = _getpid();
	#else
	const pid_t Raw = getpid();
	#endif
	// 処理番号の返戻
	return static_cast<unsigned long>(Raw);
}

/**
 * 一時ファイル名の乱数部生成関数（予測可能な名前を狙った先回作成を成立させない為）
 * O(1)
 * @return １６桁の１６進文字列
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
std::string FileIO::RandomSuffix() {
	// 名前毎に OS から乱数６４ビットを取得し，既知の名前から次を予測する先回作成を防止
	static std::random_device Device;
	static std::mutex Lock;
	uint64_t Val = 0;
	{
		// `random_device` の同時利用をシリアライズし，１つの接尾辞の一括取得
		const std::lock_guard<std::mutex> Guard(Lock);
		Val = static_cast<uint64_t>(Device()) << 32 | Device();
	}
	std::string Text(16, '0');
	// 乱数値の下位桁から１６進化
	for(int Idx = 15; Idx > -1; --Idx, Val >>= 4) Text[static_cast<size_t>(Idx)] = "0123456789ABCDEF"[Val & 0XF];
	// 乱数部の返戻
	return Text;
}

/**
 * 終了時に削除する排他的な一時ストリームの作成関数
 * 一時パス長 P に対し O(P)
 * @return 読書き用のバイナリーストリーム，作成出来なければ `nullptr`（成功時は呼出側が `fclose` で閉じる）
 * @throws std::bad_alloc 一時パスを確保出来ない場合
 * @throws std::length_error 一時パスが文字列の上限を超える場合
 * @throws std::system_error 一時パスの変換又は乱数の取得に失敗した場合
 */
std::FILE *FileIO::OpenTemporaryStream() {
	#if defined(_WIN32)
	// 新しい API は動的に解決し，未対応の Windows でも既存の一時パス API を使う
	using TempPathFunction = DWORD(WINAPI *)(DWORD, LPWSTR); // 一時ディレクトリーの取得 API の型
	const HMODULE Kernel = GetModuleHandleW(L"kernel32.dll");
	const FARPROC Address = Kernel ? GetProcAddress(Kernel, "GetTempPath2W") : nullptr;
	static_assert(sizeof(TempPathFunction) == sizeof(Address));
	TempPathFunction ReadTempPath = &GetTempPathW;
	if(Address) std::memcpy(&ReadTempPath, &Address, sizeof(ReadTempPath));
	std::array<wchar_t, MAX_PATH + 2> Buffer;
	const DWORD Len = ReadTempPath(static_cast<DWORD>(Buffer.size()), Buffer.data());
	// 利用出来る一時ディレクトリーを取得出来ない場合の返戻
	if(!Len || Len >= Buffer.size()) return nullptr;
	const Filesystem::path Directory(std::wstring_view(Buffer.data(), Len));
	for(size_t Attempt = 0; Attempt < 16; ++Attempt) { // 一時名の衝突の再試行を１６回迄に制限する
		const Filesystem::path Path = GetNativePath(Directory / ("shavefmt-replay-" + RandomSuffix() + ".tmp"), true);
		ReserveRelease();
		NativeFileGuard File {
			CreateFileW(
				Path.c_str(),
				GENERIC_READ | GENERIC_WRITE,
				0,
				nullptr,
				CREATE_NEW,
				FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
				nullptr
			)
		};
		if(File.Handle == INVALID_HANDLE_VALUE) {
			ReturnRelease();
			if(const DWORD Error = GetLastError(); Error == ERROR_FILE_EXISTS || Error == ERROR_ALREADY_EXISTS) continue;
			// 作成先・共有・アクセス権等で退避出来ない場合の返戻
			return nullptr;
		}
		const int Descriptor = _open_osfhandle(reinterpret_cast<intptr_t>(File.Handle), _O_BINARY | _O_NOINHERIT | _O_RDWR);
		// CRT へ所有権を渡せない場合の返戻（ガードがハンドルを閉じて削除する）
		if(Descriptor < 0) return nullptr;
		File.HasClosed = true;
		std::FILE *const Stream = _fdopen(Descriptor, "w+b");
		// ストリームへ移した記述子は `fclose` が閉じ，此の解放の通知の枠を使わない
		if(!Stream) Close(Descriptor);
		else ReturnRelease();
		// 成功時は `fclose` が記述子とハンドルを閉じ，退避先を削除するストリームの返戻
		return Stream;
	}
	// 名前の衝突が続き作成出来ない場合の返戻
	return nullptr;
	#else
	// 排他的に作成され，閉じる時に削除される標準の一時ストリームの返戻
	return std::tmpfile();
	#endif
}

#if !defined(_WIN32)

#if defined(__APPLE__)

/**
 * 拡張 ACL 空判定関数
 * 属性の項目数 A に対し O(A)
 * @param Descriptor 対象記述子
 * @return 拡張 ACL が空なら `true`
 * @throws std::bad_alloc 解放の通知の枠を確保出来ない場合
 * @throws std::length_error 解放の通知の枠の要素数上限を超える場合
 */
bool FileIO::HasNoExtendedAcl(const int Descriptor) {
	// 解放の通知の枠の確保
	ReserveRelease();
	// 拡張 ACL 問合せ前のエラー状態の初期化
	errno = 0;
	// ACL 本体の取得と不在・取得失敗の区別
	const acl_t Access = ::acl_get_fd_np(Descriptor, ACL_TYPE_EXTENDED);
	if(!Access) ReturnRelease();
	// 拡張 ACL 不在時だけの空扱の返戻
	if(!Access) return errno == ENOENT;
	// ACL 先頭項目の問合せ
	acl_entry_t Entry;
	errno = 0;
	const int EntryResult = ::acl_get_entry(Access, ACL_FIRST_ENTRY, &Entry), AccessError = errno;
	// 判定後の取得済 ACL の解放
	if(!::acl_free(Access)) ReturnRelease();
	else Notify(NoticeKind::AclReleaseFailed, static_cast<unsigned long>(errno));
	if(!EntryResult) {
		errno = 0;
		// 登録項目が有る場合の返戻
		return false;
	}
	// 空一覧と問合せ失敗の識別
	if(AccessError == EINVAL) {
		errno = 0;
		// 登録項目が無い場合の返戻
		return true;
	}
	errno = AccessError;
	// 取得失敗の返戻
	return false;
}

#endif

/**
 * 拡張属性の複写関数（原本の付帯情報を差替先へ引き継ぐ）
 * 属性名・値の総長 B と属性数 A に対し O(B + A)
 * @param SrcDescriptor 原本の記述子
 * @param DstDescriptor 複写先の記述子
 * @param Error システムコールが失敗した場合の理由（属性の競合なら空）
 * @return 属性を全て保持出来れば `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
bool FileIO::IsExtendedAttributeCopySuccessful(const int SrcDescriptor, const int DstDescriptor, std::error_code &Error) {
	// 複写結果格納域の初期化
	Error.clear();
	#if defined(__APPLE__)
	// 全属性を引き継げた場合の返戻
	if(!::fcopyfile(SrcDescriptor, DstDescriptor, nullptr, COPYFILE_XATTR)) return true;
	Error = std::error_code(errno, std::generic_category());
	// 複写失敗の返戻
	return false;
	#elif defined(__linux__)
	// 属性名列の必要寸法照会
	const ssize_t NamesLen = ::flistxattr(SrcDescriptor, nullptr, 0);
	if(NamesLen < 0) {
		// 拡張属性に未対応のファイルシステムを属性無と看做す事の返戻
		if(errno == ENOTSUP) return true;
		Error = std::error_code(errno, std::generic_category());
		// 属性名の寸法取得失敗の返戻
		return false;
	}
	if(NamesLen) {
		// 属性名一覧の固定長読込
		// 最初に確定した長さを使い，属性名一覧の途中変更の後で照合
		std::string Names(static_cast<size_t>(NamesLen), '\0');
		// 属性名列の確定
		const ssize_t ReadNamesLen = ::flistxattr(SrcDescriptor, Names.data(), Names.size());
		if(ReadNamesLen < 0) {
			Error = std::error_code(errno, std::generic_category());
			// 属性名の取得失敗の返戻
			return false;
		}
		// 読込中に属性名の寸法が変化した場合の返戻
		if(ReadNamesLen != NamesLen) return false;
		// 属性毎の値取得と複写
		for(size_t Pos = 0; Pos < Names.size();) {
			// 次の属性名と値寸法の取得
			const char *const Name = Names.data() + Pos;
			Pos += std::strlen(Name) + 1;
			// 属性値の必要寸法照会
			const ssize_t ValLen = ::fgetxattr(SrcDescriptor, Name, nullptr, 0);
			if(ValLen < 0) {
				Error = std::error_code(errno, std::generic_category());
				// 属性値の寸法取得失敗の返戻
				return false;
			}
			std::string Val(static_cast<size_t>(ValLen), '\0');
			// 属性値の固定長読込と複写
			// 値の長さも再読して属性の同時更新を拒む
			const ssize_t ReadValLen = ::fgetxattr(SrcDescriptor, Name, Val.data(), Val.size());
			if(ReadValLen < 0) {
				Error = std::error_code(errno, std::generic_category());
				// 属性値の取得失敗の返戻
				return false;
			}
			// 読込中に属性値の寸法が変化した場合の返戻
			if(ReadValLen != ValLen) return false;
			// 拡張属性値の複写失敗処理
			if(::fsetxattr(DstDescriptor, Name, Val.data(), Val.size(), 0)) {
				Error = std::error_code(errno, std::generic_category());
				// 属性値の複写失敗の返戻
				return false;
			}
		}
	}
	// 全属性を引き継げたかの返戻
	return true;
	#else
	static_cast<void>(SrcDescriptor);
	static_cast<void>(DstDescriptor);
	static_cast<void>(Error);
	// 拡張属性を持たない環境での正常の返戻
	return true;
	#endif
}

/**
 * 拡張属性一覧取得関数
 * 属性名・値の総長 B と属性数 A に対し O(B + A)
 * @param Descriptor 対象記述子
 * @param Attributes 属性名と値の格納先
 * @return 全属性を取得出来れば `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
bool FileIO::IsExtendedAttributeReadSuccessful(
	const int Descriptor,
	std::vector<std::pair<std::string, std::string>> &Attributes
) {
	// 実行環境毎の属性名一覧の必要寸法の取得
	#if defined(__APPLE__)
	const ssize_t NamesLen = ::flistxattr(Descriptor, nullptr, 0, 0);
	#else
	const ssize_t NamesLen = ::flistxattr(Descriptor, nullptr, 0);
	#endif
	// 拡張属性に未対応のファイルシステムは属性無と看做す結果の返戻
	if(NamesLen < 0) return errno == ENOTSUP;
	// 属性名列の読取
	std::string Names(static_cast<size_t>(NamesLen), '\0');
	#if defined(__APPLE__)
	// 属性名の読取に失敗した事の返戻
	if(NamesLen && ::flistxattr(Descriptor, Names.data(), Names.size(), 0) != NamesLen) return false;
	#else
	// 属性名の読取に失敗した事の返戻
	if(NamesLen && ::flistxattr(Descriptor, Names.data(), Names.size()) != NamesLen) return false;
	#endif
	// 属性毎の値取得
	for(size_t Pos = 0; Pos < Names.size();) {
		// NUL 区切の属性名を順に値との組へ変換する
		const std::string Name(Names.data() + Pos);
		Pos += Name.size() + 1;
		#if defined(__APPLE__)
		const ssize_t ValLen = ::fgetxattr(Descriptor, Name.c_str(), nullptr, 0, 0, 0);
		#else
		const ssize_t ValLen = ::fgetxattr(Descriptor, Name.c_str(), nullptr, 0);
		#endif
		// 属性値の大きさの取得に失敗した事の返戻
		if(ValLen < 0) return false;
		std::string Val(static_cast<size_t>(ValLen), '\0');
		#if defined(__APPLE__)
		// 属性値の読取に失敗した事の返戻
		if(::fgetxattr(Descriptor, Name.c_str(), Val.data(), Val.size(), 0, 0) != ValLen) return false;
		#else
		// 属性値の読取に失敗した事の返戻
		if(::fgetxattr(Descriptor, Name.c_str(), Val.data(), Val.size()) != ValLen) return false;
		#endif
		Attributes.emplace_back(Name, std::move(Val));
	}
	// 公開前後の比較に向けた属性の名前順整列
	std::sort(Attributes.begin(), Attributes.end());
	// 取得成功の返戻
	return true;
}

/**
 * 公開前後の付帯属性一致判定関数
 * 属性数 A と属性名・値の総長 B に対し O(A log(A + 1) + B)
 * @param Original 交換された原本記述子
 * @param Formatted 公開した整形結果記述子
 * @return 保持対象の属性が一致すれば `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
bool FileIO::HasSameExtendedAttributes(const int Original, const int Formatted) {
	// 所有者・グループ・モードの拡張属性と分けた直接比較
	struct stat OriginalState {}, FormattedState {};
	if(
		::fstat(Original, &OriginalState) || ::fstat(Formatted, &FormattedState) || OriginalState.st_uid != FormattedState.st_uid ||
		OriginalState.st_gid != FormattedState.st_gid || (OriginalState.st_mode & 07777) != (FormattedState.st_mode & 07777)
	// 属性が一致しない事の返戻
	) return false;
	#if defined(__APPLE__)
	if(OriginalState.st_flags != FormattedState.st_flags || !HasNoExtendedAcl(Original) || !HasNoExtendedAcl(Formatted)) {
		// ファイルのフラグ・拡張 ACL の不一致の返戻
		return false;
	}
	#endif
	// 拡張属性列の取得と比較
	std::vector<std::pair<std::string, std::string>> OriginalAttributes, FormattedAttributes;
	// 属性一致の返戻
	return IsExtendedAttributeReadSuccessful(Original, OriginalAttributes) &&
	IsExtendedAttributeReadSuccessful(Formatted, FormattedAttributes) && OriginalAttributes == FormattedAttributes;
}

#endif

#if !defined(_WIN32)

/**
 * ２つの名前をアトミックに交換する関数
 * ２つの名前の総長 P に対し O(P)
 * @param Dir 親ディレクトリー記述子
 * @param Left 一方の名前
 * @param Right 他方の名前
 * @return 交換成功時 `true`
 */
bool FileIO::IsNameExchangeSuccessful(const int Dir, const Filesystem::path &Left, const Filesystem::path &Right) {
	// 実行環境毎の名前交換
	#if defined(__APPLE__)
	// 交換結果の返戻
	return !::renameatx_np(Dir, Left.c_str(), Dir, Right.c_str(), RENAME_SWAP);
	#elif defined(__linux__)
	// 交換結果の返戻
	return !::syscall(SYS_renameat2, Dir, Left.c_str(), Dir, Right.c_str(), RENAME_EXCHANGE);
	#else
	// 名前のアトミックな交換を持たない環境では失敗として扱う
	static_cast<void>(Dir);
	static_cast<void>(Left);
	static_cast<void>(Right);
	errno = ENOTSUP;
	// 交換出来ない事の返戻
	return false;
	#endif
}

/**
 * 名前交換後の同一実体・状態判定関数
 * O(1)
 * @param Left 一方の情報
 * @param Right 他方の情報
 * @return 名前変更で変わり得る属性変更日時を除いて一致すれば `true`
 */
bool FileIO::HasSameFileState(const std::array<uint64_t, 10> &Left, const std::array<uint64_t, 10> &Right) {
	// 状態一致の返戻
	return Left[0] == Right[0] && Left[1] == Right[1] && Left[2] == Right[2] && Left[3] == Right[3] && Left[4] == Right[4] &&
	Left[7] == Right[7] && Left[8] == Right[8];
}

/**
 * 親ディレクトリー同期関数
 * O(1)
 * @param Dir 親ディレクトリー記述子
 * @return 同期成功時 `true`
 */
bool FileIO::IsDirSyncSuccessful(const int Dir) {
	// 同期対象ディレクトリーの再取得
	// 名前交換の永続化対象に為る親自身を別記述子で開く
	const int Handle = ::openat(Dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	// ディレクトリーを開けない事の返戻
	if(Handle < 0) return false;
	// 親ディレクトリーの同期と解放
	int Result;
	while((Result = ::fsync(Handle)) && errno == EINTR);
	const int SyncError = Result ? errno : 0, CloseResult = ::close(Handle);
	if(SyncError) errno = SyncError;
	// 同期結果の返戻
	return !Result && !CloseResult;
}

#endif

/**
 * 保持中の実体と現在の名前の照合関数
 * 名前の長さ P に対し O(P)
 * @param Handle 復旧の判断が終わる迄保持する実体記述子
 * @param Name Windows では絶対パス，POSIX では固定した親内の名前
 * @return 名前が保持中の実体を指せば `true`（取得不能も不一致として扱う）
 */
bool FileIO::IsNamedFile(const NativeFile Handle, const Filesystem::path &Name) const {
	// 保持中の実体と現在の名前の照合
	#if defined(_WIN32)
	// 解放の通知の枠を確保出来ない名前は，開けない名前と同じく不一致とする（公開の後に例外を出さない）
	try {
		ReserveRelease();
	} catch(const std::exception &) {
		// 名前を確かめれない事の返戻
		return false;
	}
	const NativeFile Named = CreateFileW(
		Name.c_str(),
		FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr,
		OPEN_EXISTING,
		FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr
	);
	if(Named == INVALID_HANDLE_VALUE) ReturnRelease();
	const NativeFileGuard NamedGuard { Named };
	FileIdentity HeldInfo {}, NamedInfo {};
	// 保持中のハンドルと名前から取得した実体の一致の返戻
	return Named != INVALID_HANDLE_VALUE && IsIdentityReadSuccessful(Handle, HeldInfo) &&
	IsIdentityReadSuccessful(Named, NamedInfo) && HeldInfo == NamedInfo;
	#else
	struct stat HeldInfo {}, NamedInfo {};
	// リンクを辿らない名前と保持中の記述子の一致の返戻
	return !::fstat(Handle, &HeldInfo) && !::fstatat(ParentDescriptor, Name.c_str(), &NamedInfo, AT_SYMLINK_NOFOLLOW) &&
	HeldInfo.st_dev == NamedInfo.st_dev && HeldInfo.st_ino == NamedInfo.st_ino;
	#endif
}

/**
 * ファイル書込関数
 * 再競合で対象名の外に残した物と後始末の通知は，此のスレッドの通知の受け先へ積む（呼出側が収集順に出す）
 * 原文・候補・付帯属性の総長 B，パス長 P と成分数 C に対し O(B + CP)
 * @param Src 書き出す内容
 * @param IsHardLinkBroken 原本が別名と実体を共有して居た場合に `true` を設定
 * @param OutputError 処理系の失敗の理由を設定（外部の保存との競合・内容の照合の失敗では空の儘とし，`errno` を当推量で載せない）
 * @return 書込成功時 `true`（公開後の確保・照合失敗は復旧又は実体保全を行い `false`）
 * @throws std::bad_alloc 公開前に内容・属性・パスの確保に失敗した場合
 * @throws std::filesystem::filesystem_error パスのエンコーディングを変換出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::system_error パスのエンコーディングの変換に失敗した場合
 */
bool FileIO::IsFileWriteSuccessful(
	const std::string &Src,
	bool *const IsHardLinkBroken,
	std::error_code *const OutputError
) const {
	// 出力状態と失敗理由の初期化
	if(IsHardLinkBroken) *IsHardLinkBroken = false;
	if(OutputError) OutputError->clear();
	// パーサーの非常終了前に開始した書戻だけの保全
	const ParserAllocator::WriteGuard Publication;
	if(!Publication.CanWrite()) {
		if(OutputError) {
			*OutputError =
			std::make_error_code(ParserAllocator::IsInterrupted() ? std::errc::operation_canceled : std::errc::not_enough_memory);
		}
		// 非常終了開始後の新しい書戻の拒否の返戻
		return false;
	}
	// 親を固定出来ないか，対応する読込が無い場合の失敗の返戻
	if(!LastRead) return false;
	std::error_code ErrorCode, WriteError;
	const FileIO CurPath(GetPathText(TargetPath));
	if(!CurPath.IsReady || CurPath.ParentIdentities != ParentIdentities) {
		if(OutputError) *OutputError = std::make_error_code(std::errc::state_not_recoverable);
		// 読込後の親成分の差替の拒否の返戻
		return false;
	}
	const Filesystem::path Target = GetNativePath(TargetPath);
	#if !defined(_WIN32)
	// POSIX 原本の記述子と状態の確保
	// 原本の状態を控える（権限・所有・別名の共有の有無は差替で失われる為，書出前に取る）
	struct stat OriginalState {};
	const Filesystem::path TargetName = Target.filename();
	ReserveRelease();
	const int OriginalDescriptor = ::openat(ParentDescriptor, TargetName.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
	if(OriginalDescriptor < 0) {
		if(OutputError) *OutputError = std::error_code(errno, std::generic_category());
		ReturnRelease();
		// 原本を開けなかった事の返戻
		return false;
	}
	// 書戻の間保持する原本記述子の所有者
	struct OriginalGuard {
		int Descriptor; // 原本を保持する記述子

		/**
		 * 原本の記述子を解放するデストラクター
		 * O(1)
		 */
		~OriginalGuard() {
			// 原本記述子の解放
			if(Descriptor > -1) Close(Descriptor);
			// 終了
			return;
		}
	};
	const OriginalGuard Guard { OriginalDescriptor };
	// 原本の同一性・種別・書込権限の検証
	std::array<uint64_t, 10> OriginalMetadata {};
	// 原本が通常ファイルでないか書込不可の場合の失敗の返戻（一時ファイル差替でも利用者の書込禁止を尊重）
	errno = 0;
	if(!IsMetadataReadSuccessful(OriginalDescriptor, OriginalMetadata, &OriginalState)) {
		if(OutputError && errno) *OutputError = std::error_code(errno, std::generic_category());
		// 原本の種別又は情報を検証出来ない場合の返戻
		return false;
	}
	#if defined(__linux__)
	if(OriginalMetadata[8] & (FS_APPEND_FL | FS_IMMUTABLE_FL)) {
		if(OutputError) *OutputError = std::make_error_code(std::errc::operation_not_permitted);
		// 追記専用又は変更禁止の原本を置換しない事の返戻
		return false;
	}
	#endif
	if(::faccessat(ParentDescriptor, TargetName.c_str(), W_OK, 0)) {
		if(OutputError) *OutputError = std::error_code(errno, std::generic_category());
		// 原本を書き換えれない場合の返戻
		return false;
	}
	// 別名と実体を共有して居たファイルは差替で切り離され，別名は旧内容の儘取り残される為，呼出側へ知らせる
	if(IsHardLinkBroken) *IsHardLinkBroken = OriginalState.st_nlink > 1;
	#else
	// Windows 原本ハンドルの排他的な確保
	// 書込共有を禁じ，差替が完了する迄原本の実体の保持
	ReserveRelease();
	const NativeFile OriginalDescriptor = CreateFileW(
		Target.c_str(),
		GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_DELETE,
		nullptr,
		OPEN_EXISTING,
		FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr
	);
	if(OriginalDescriptor == INVALID_HANDLE_VALUE) {
		RecordNativeError(OutputError);
		ReturnRelease();
		// 原本を開けない場合の失敗の返戻
		return false;
	}
	// 公開前の競合の照合迄保持する原本記述子の所有者
	struct OriginalGuard {
		NativeFile Handle; // 原本を保持するハンドル

		/**
		 * 原本の記述子を解放するデストラクター
		 * O(1)
		 */
		~OriginalGuard() {
			// 元のファイルのハンドルの解放
			Close(Handle);
			// 終了
			return;
		}
	};
	const OriginalGuard Guard { OriginalDescriptor };
	// 全桁の識別子を保証出来ない書戻の拒否の返戻
	if(FileIdentity WriteIdentity {}; !IsIdentityReadSuccessful(OriginalDescriptor, WriteIdentity, OutputError)) return false;
	if(std::ranges::find(ParentIdentities, FileIdentity()) != ParentIdentities.end()) {
		if(OutputError) *OutputError = std::make_error_code(std::errc::operation_not_supported);
		// 全ての親の同一性を検証出来ない書戻の拒否の返戻
		return false;
	}
	if(IsHardLinkBroken) *IsHardLinkBroken = LastRead->Metadata[7] > 1;
	#endif
	// 読込時基準と現在の原本の再照合
	ReadState &Baseline = *LastRead;
	// 読込済の原本が消えた場合や，原本が読込時から変化した場合の失敗の返戻
	if(!IsStableReadSuccessful(OriginalDescriptor, true, Baseline.Bytes.size(), Baseline.Bytes, Baseline.Metadata)) return false;
	#if !defined(_WIN32)
	// 複写する権限・所有の取得時点と基準確定時点で状態が異なる場合の失敗の返戻
	if(OriginalMetadata != Baseline.Metadata) return false;
	#endif
	// 同一ディレクトリーへの排他・リンク追随無の一時書出
	// 一時ファイル名の生成
	static std::atomic<unsigned long> TempSeq(0);
	const Filesystem::path TempPath = GetNativePath(
		Target.parent_path() / (
			".shavefmt-" + std::to_string(GetProcessId()) + "-" + std::to_string(TempSeq.fetch_add(1, std::memory_order_relaxed)) + "-" +
			RandomSuffix() + ".tmp"
		)
	);
	#if defined(_WIN32)
	// 競合実体の退避パス
	const Filesystem::path BackupPath = GetNativePath(Filesystem::path(TempPath).concat(".backup"));
	const std::string SafeBackup = ForDisplay(GetPathText(BackupPath));
	#else
	const std::string SafeBackup;
	#endif
	const std::string SafeTemp = ForDisplay(GetPathText(TempPath)), SafeTarget = ForDisplay(GetPathText(TargetPath));
	enum NoticeSlot : size_t { TempSlot, BackupSlot, TargetSlot }; // 自身の名前の通知の枠の位置（一時名・退避名・対象名の順に，名前の表示を作った時に受け先へ積み，公開の後と例外の巻戻の中では確保しない）
	const std::array<const std::string *, 3> SlotNames { &SafeTemp, &SafeBackup, &SafeTarget };
	std::vector<Notice> *const Sink = NoticeSink;
	const size_t SlotBase = Sink ? Sink->size() : 0;
	if(Sink) {
		Sink->reserve(Sink->size() + HeldReleases + 3);
		Sink->insert(Sink->end(), { Notice{ SafeTemp }, Notice{ SafeBackup }, Notice{ SafeTarget } });
	}
	// 全ての終了経路での未使用の枠の除去（例外の巻戻で通知を書く後始末より後に動く様，先に登録する）
	const auto DropUnusedSlots = [&] -> void {
		// 種別を書かなかった枠の除去
		if(Sink) {
			Sink->erase(
				std::remove_if(
					Sink->begin() + static_cast<std::ptrdiff_t>(SlotBase),
					Sink->end(),
					[](const Notice &Item) -> bool {
						// 未使用の枠かの返戻
						return Item.Kind == NoticeKind::None;
					}
				),
				Sink->end()
			);
		}
		// 終了
		return;
	};
	const ScopeExit<decltype(DropUnusedSlots)> DropGuard { DropUnusedSlots };
	// 自身の名前の通知（受け先が在れば枠へ種別を書き，無ければ標準エラーへ出す）
	const auto Report = [&](const size_t Slot, const NoticeKind Kind, const unsigned long Code = 0) -> void {
		if(!Sink) PrintNotice(SafeTarget, *SlotNames[Slot], Kind, Code, stderr);
		else {
			(*Sink)[SlotBase + Slot].Kind = Kind;
			(*Sink)[SlotBase + Slot].Code = Code;
		}
		// 終了
		return;
	};
	size_t PreservationSlot = TempSlot;
	bool HasPublished = false, ShouldKeepTemp = false;
	#if defined(_WIN32)
	// 原本アクセス制御の取得
	// 内容を書き始める前に原本のアクセス制御を適用し，公開権限の一時ファイルを作らない
	constexpr SECURITY_INFORMATION SecurityParts =
	OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
	DWORD SecurityBytes = 0;
	if(!GetKernelObjectSecurity(OriginalDescriptor, SecurityParts, nullptr, 0, &SecurityBytes)) {
		if(const DWORD SecurityError = GetLastError(); SecurityError != ERROR_INSUFFICIENT_BUFFER) {
			if(OutputError) *OutputError = std::error_code(static_cast<int>(SecurityError), std::system_category());
			// 寸法照会以外の失敗の返戻
			return false;
		}
	}
	std::vector<unsigned char> Security(SecurityBytes);
	if(
		!SecurityBytes || !GetKernelObjectSecurity(OriginalDescriptor, SecurityParts, Security.data(), SecurityBytes, &SecurityBytes)
	) {
		if(OutputError) *OutputError = std::error_code(static_cast<int>(GetLastError()), std::system_category());
		// アクセス制御を取得出来ない場合の失敗の返戻
		return false;
	}
	SECURITY_ATTRIBUTES Attributes { sizeof(SECURITY_ATTRIBUTES), Security.data(), FALSE };
	// 原本と同じアクセス制御を持つ一時ファイルの生成
	ReserveRelease();
	const HANDLE TempHandle = CreateFileW(
		TempPath.c_str(),
		GENERIC_WRITE,
		0,
		&Attributes,
		CREATE_NEW,
		FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr
	);
	// 一時ファイルを作成出来ない場合（書込不可のディレクトリー・共有違反等）は，其の場の理由を返す
	if(TempHandle == INVALID_HANDLE_VALUE) {
		if(OutputError) *OutputError = std::error_code(static_cast<int>(GetLastError()), std::system_category());
		ReturnRelease();
		// 一時ファイル作成失敗の返戻
		return false;
	}
	// Windows の所有ハンドルを，実行時の記述子の生成 API が受ける整数表現へ渡す
	const int Descriptor = _open_osfhandle(reinterpret_cast<intptr_t>(TempHandle), _O_WRONLY | _O_BINARY);
	// 一時ハンドルの記述子への移管
	if(Descriptor < 0) {
		if(OutputError) *OutputError = std::error_code(errno, std::generic_category());
		Close(TempHandle);
		if(!DeleteFileW(TempPath.c_str())) Report(TempSlot, NoticeKind::TempLeftBehind);
		// 記述子へ移管出来ない場合の失敗の返戻
		return false;
	}
	#else
	// POSIX 一時ファイルの排他的な生成
	const Filesystem::path TempName = TempPath.filename();
	ReserveRelease();
	const int Descriptor =
	::openat(ParentDescriptor, TempName.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, S_IRUSR | S_IWUSR);
	#endif
	// 一時ファイル作成失敗（書込不可・同名の先回作成等）の返戻（容量不足・中断で原本を壊す直接書込への退避は禁止）
	if(Descriptor < 0) {
		if(OutputError) *OutputError = std::error_code(errno, std::generic_category());
		ReturnRelease();
		// 一時ファイルを作れなかった事の返戻
		return false;
	}
	// 失敗時に用いる一時ファイル削除処理の準備
	const auto IsTempRemovalSuccessful = [&] -> bool {
		// 一時ファイルの削除
		#if defined(_WIN32)
		// 一時ファイルを消せたか，既に存在しない事の返戻
		return DeleteFileW(TempPath.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND;
		#else
		// 一時ファイルを消せたか，既に存在しない事の返戻
		return !::unlinkat(ParentDescriptor, TempName.c_str(), 0) || errno == ENOENT;
		#endif
	};
	// 一時記述子は名前の公開前後とも同じ所有者が解放する
	bool HasClosedTemp = false;
	// 終了時の一時ファイルと記述子の後始末
	const auto Cleanup = [&] -> void {
		// 一時ファイルの解放と後始末
		if(!HasClosedTemp) Close(Descriptor);
		if(std::uncaught_exceptions()) {
			if(HasPublished || ShouldKeepTemp) Report(PreservationSlot, NoticeKind::ReplacementPreserved);
			else if(!IsTempRemovalSuccessful()) Report(TempSlot, NoticeKind::TempLeftBehind);
		}
		// 終了
		return;
	};
	const ScopeExit<decltype(Cleanup)> CleanupGuard { Cleanup };
	// 残量が尽きる迄の書出の反復
	bool IsWriteOk = true;
	#if defined(__linux__)
	// ファイルシステムの内部形式のビットを継承せず，利用者が指定する通常ファイルの属性だけを継承
	constexpr uint32_t PreservedFlags =
	FS_APPEND_FL | FS_COMPR_FL | FS_DAX_FL | FS_IMMUTABLE_FL | FS_JOURNAL_DATA_FL | FS_NOATIME_FL | FS_NOCOMP_FL | FS_NOCOW_FL |
	FS_NODUMP_FL | FS_NOTAIL_FL | FS_SECRM_FL | FS_SYNC_FL | FS_UNRM_FL;
	if(int TempFlags = 0; !::ioctl(Descriptor, FS_IOC_GETFLAGS, &TempFlags)) {
		if(
			const int DesiredFlags =
			static_cast<int>(static_cast<uint32_t>(TempFlags) & ~PreservedFlags | OriginalMetadata[8] & PreservedFlags);
			DesiredFlags != TempFlags && ::ioctl(Descriptor, FS_IOC_SETFLAGS, &DesiredFlags)
		) {
			IsWriteOk = false;
			WriteError = std::error_code(errno, std::generic_category());
		}
	} else if(errno != ENOTTY && errno != EOPNOTSUPP || OriginalMetadata[8] & PreservedFlags) {
		IsWriteOk = false;
		WriteError = std::error_code(errno, std::generic_category());
	}
	#endif
	#if defined(__APPLE__)
	// 一時ファイルの公開前アクセス制御の制限
	// 親から継承した ACL がモード `0600` を越えて読込を許す場合が有る為，内容を書く前に空の ACL へ固定する
	ReserveRelease();
	const acl_t TempAccess = ::acl_init(0);
	if(!TempAccess) ReturnRelease();
	IsWriteOk = TempAccess && !::acl_set_fd_np(Descriptor, TempAccess, ACL_TYPE_EXTENDED);
	if(!IsWriteOk) WriteError = std::error_code(errno, std::generic_category());
	if(TempAccess) {
		const int SavedError = errno;
		if(!::acl_free(TempAccess)) ReturnRelease();
		else Notify(NoticeKind::AclReleaseFailed, static_cast<unsigned long>(errno));
		errno = SavedError;
	}
	#elif defined(__linux__)
	// 親から継承した既定 ACL の除去
	// 親の既定 ACL を消してから原本の拡張属性だけを複写し，原本に無い権限を公開しない
	if(::fremovexattr(Descriptor, "system.posix_acl_access") && errno != ENODATA && errno != ENOTSUP) {
		IsWriteOk = false;
		WriteError = std::error_code(errno, std::generic_category());
	}
	#endif
	// 整形済内容の全量書出
	for(size_t Done = 0; IsWriteOk && Done < Src.size();) {
		#if defined(_WIN32)
		const int Wrote = _write(Descriptor, Src.data() + Done, static_cast<unsigned int>(Src.size() - Done));
		#else
		const ssize_t Wrote = ::write(Descriptor, Src.data() + Done, Src.size() - Done);
		#endif
		// 信号に依る中断は失敗ではない為，其の儘書き続ける（一律の失敗扱は整形結果を通知せずに捨てる）
		if(Wrote < 0 && errno == EINTR) continue;
		if(Wrote < 1) {
			IsWriteOk = false;
			WriteError = std::error_code(Wrote < 0 ? errno : EIO, std::generic_category());
			break;
		}
		Done += static_cast<size_t>(Wrote);
	}
	#if !defined(_WIN32)
	// POSIX 付帯情報の引継と永続化
	if(IsWriteOk) {
		// 所有・権限・属性の継承失敗時の原本保持
		if(::fchown(Descriptor, OriginalState.st_uid, OriginalState.st_gid)) {
			IsWriteOk = false;
			WriteError = std::error_code(errno, std::generic_category());
		}
		#if defined(__APPLE__)
		// 削除拒否等のアクセス制御を複写前に検査し，後始末不能と引継不能な権限の破棄を防止
		if(IsWriteOk && !HasNoExtendedAcl(OriginalDescriptor)) {
			IsWriteOk = false;
			// 問合せ自体の失敗は其の理由を，拡張 ACL が有る（書戻を扱わない）場合は非対応を理由に返す（空だと競合と報告される）
			WriteError = errno ? std::error_code(errno, std::generic_category()) : std::make_error_code(std::errc::not_supported);
		}
		#endif
		std::error_code AttributeError;
		// 拡張属性とファイルモードの引継
		// 拡張属性複写失敗の保存結果への反映
		if(IsWriteOk && !IsExtendedAttributeCopySuccessful(OriginalDescriptor, Descriptor, AttributeError)) {
			IsWriteOk = false;
			WriteError = AttributeError;
		}
		if(IsWriteOk && ::fchmod(Descriptor, OriginalState.st_mode & 07777)) {
			IsWriteOk = false;
			WriteError = std::error_code(errno, std::generic_category());
		}
		#if defined(__APPLE__)
		// macOS ファイルフラグの引継
		if(IsWriteOk && ::fchflags(Descriptor, OriginalState.st_flags)) {
			IsWriteOk = false;
			WriteError = std::error_code(errno, std::generic_category());
		}
		#endif
		if(IsWriteOk) {
			// 一時ファイル内容の永続化
			// 同期失敗時の原本差替の抑止
			int SyncResult;
			while((SyncResult = ::fsync(Descriptor)) && errno == EINTR);
			IsWriteOk = !SyncResult;
			if(!IsWriteOk) WriteError = std::error_code(errno, std::generic_category());
		}
	}
	#endif
	// 公開前照合に用いる一時ファイル状態の取得
	std::array<uint64_t, 10> TempMetadata {};
	#if defined(_WIN32)
	// Windows 一時ファイルの確定と解放
	// 記述子が所有する整数表現を，同じ Windows のハンドルとして借りる
	if(const NativeFile NativeTemp = reinterpret_cast<NativeFile>(_get_osfhandle(Descriptor)); IsWriteOk) {
		IsWriteOk =
		NativeTemp != INVALID_HANDLE_VALUE && IsMetadataReadSuccessful(NativeTemp, TempMetadata, nullptr, &WriteError, true);
	}
	if(IsWriteOk && _commit(Descriptor)) {
		IsWriteOk = false;
		WriteError = std::error_code(errno, std::generic_category());
	}
	HasClosedTemp = true;
	if(_close(Descriptor)) {
		// 先行する書込失敗の理由を保ち，重なる解放失敗は別に記録する
		if(IsWriteOk) {
			WriteError = std::error_code(errno, std::generic_category());
			ReturnRelease();
		} else Notify(NoticeKind::TempCloseFailed, static_cast<unsigned long>(errno));
		IsWriteOk = false;
	} else ReturnRelease();
	#else
	if(IsWriteOk) IsWriteOk = IsMetadataReadSuccessful(Descriptor, TempMetadata);
	#endif
	#if defined(__linux__)
	if(IsWriteOk && (OriginalMetadata[8] & PreservedFlags) != (TempMetadata[8] & PreservedFlags)) {
		IsWriteOk = false;
		WriteError = std::make_error_code(std::errc::operation_not_supported);
	}
	#endif
	if(IsWriteOk) {
		// 公開直前の原本不変性の再確認
		// 同じ記述子の内容だけでは，別実体へ差し替えられた保存を検出出来ない
		IsWriteOk = IsStableReadSuccessful(OriginalDescriptor, true, Baseline.Bytes.size(), Baseline.Bytes, Baseline.Metadata);
		ReserveRelease();
		#if defined(_WIN32)
		const NativeFile Cur = CreateFileW(
			Target.c_str(),
			FILE_READ_ATTRIBUTES,
			FILE_SHARE_READ | FILE_SHARE_DELETE,
			nullptr,
			OPEN_EXISTING,
			FILE_FLAG_OPEN_REPARSE_POINT,
			nullptr
		);
		NativeFileGuard CurGuard { Cur };
		const bool IsOpened = Cur != INVALID_HANDLE_VALUE;
		if(!IsOpened) ReturnRelease();
		#else
		const NativeFile Cur = ::openat(ParentDescriptor, TargetName.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
		NativeFileGuard CurGuard { Cur };
		const bool IsOpened = Cur > -1;
		if(!IsOpened) ReturnRelease();
		#endif
		std::array<uint64_t, 10> CurMetadata {};
		// 公開名が読込時と同じ実体を指す事の照合
		IsWriteOk = IsWriteOk && IsOpened && IsMetadataReadSuccessful(Cur, CurMetadata, nullptr, &WriteError, true) &&
		CurMetadata == Baseline.Metadata;
		CurGuard.Close();
	}
	if(!IsWriteOk) {
		// 未公開一時ファイルの後始末
		// システムコールの失敗だけ其の場で控えた理由を返し，照合不一致へ残存 `errno` を当てない
		if(OutputError) *OutputError = WriteError;
		#if !defined(_WIN32)
		HasClosedTemp = true;
		Close(Descriptor);
		#endif
		// 一時ファイルの削除失敗は UTF-8 の安全なパスで報告する
		if(!IsTempRemovalSuccessful()) Report(TempSlot, NoticeKind::TempLeftBehind);
		// 書出に失敗した一時ファイルを片付けての失敗の返戻
		return false;
	}
	#if defined(ShaveFormatFileIoTestHooks)
	// 公開直前競合を再現するテストフックの実行
	if(TestHook) {
		// １度だけ実行する競合再現フックの取得
		void (*const Hook)() = TestHook;
		TestHook = nullptr;
		Hook();
	}
	#endif
	// 公開する名前が，書き出して同期した候補自身を指す事の照合
	ReserveRelease();
	#if defined(_WIN32)
	const NativeFile Candidate = CreateFileW(
		TempPath.c_str(),
		FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr,
		OPEN_EXISTING,
		FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr
	);
	const bool IsCandidateOpened = Candidate != INVALID_HANDLE_VALUE;
	#else
	const NativeFile Candidate = ::openat(ParentDescriptor, TempName.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
	const bool IsCandidateOpened = Candidate > -1;
	#endif
	if(!IsCandidateOpened) ReturnRelease();
	NativeFileGuard CandidateGuard { Candidate };
	std::array<uint64_t, 10> CandidateMetadata {};
	std::error_code CandidateError;
	if(!IsCandidateOpened) RecordNativeError(&CandidateError);
	const bool IsOwnCandidate =
	IsCandidateOpened && IsMetadataReadSuccessful(Candidate, CandidateMetadata, nullptr, &CandidateError, true) &&
	CandidateMetadata[0] == TempMetadata[0] && CandidateMetadata[1] == TempMetadata[1] && CandidateMetadata[9] == TempMetadata[9];
	#if !defined(_WIN32)
	CandidateGuard.Close();
	#endif
	if(!IsOwnCandidate) {
		// 別実体又は実体を確かめれない一時名は削除も公開もせず，原本を其の儘保つ
		ShouldKeepTemp = true;
		if(OutputError) *OutputError = CandidateError;
		Report(TempSlot, NoticeKind::TempLeftBehind);
		// 候補の同一性を確認出来ない事の返戻
		return false;
	}
	// 名前の不在の判定（取得不能は実体が在る物として残す）
	const auto IsNameMissing = [&](const Filesystem::path &Name) -> bool {
		#if defined(_WIN32)
		// 名前が無い事の返戻
		return GetFileAttributesW(Name.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND;
		#else
		struct stat NamedInfo {};
		// 名前が無い事の返戻
		return ::fstatat(ParentDescriptor, Name.c_str(), &NamedInfo, AT_SYMLINK_NOFOLLOW) && errno == ENOENT;
		#endif
	};
	// 公開を確かめれない時に自身の名前が指す実体の判定
	// 保持中の候補なら真を返して後始末させ，其の他の実体は残して名前の枠へ通知する（再競合でなければ `Unchanged` の種別）
	const auto IsCandidateName = [&](const Filesystem::path &Name, const size_t Slot, const NoticeKind Unchanged) -> bool {
		#if defined(_WIN32)
		const NativeFile Own = Candidate;
		#else
		const NativeFile Own = Descriptor;
		#endif
		// 保持中の候補を指す名前の後始末の要求の返戻
		if(IsNamedFile(Own, Name)) return true;
		// 残す実体が無い事の返戻
		if(IsNameMissing(Name)) return false;
		if(Unchanged != NoticeKind::None) Report(Slot, Unchanged);
		else Report(Slot, IsNamedFile(OriginalDescriptor, Name) ? NoticeKind::OldContent : NoticeKind::ConcurrentChange);
		// 実体を残した事の返戻
		return false;
	};
	// 検証本文の領域は公開前に準備し，公開後の付帯属性・パスの確保失敗は復旧へ合流させる
	ReadState OutputState, ReplacedState;
	OutputState.Bytes.reserve(Src.size());
	ReplacedState.Bytes.reserve(Baseline.Bytes.size());
	#if defined(_WIN32)
	// 置換候補の復旧用の付帯属性の領域の準備
	PreservationSlot = BackupSlot;
	std::vector<unsigned char> ReplacedSecurity(Security.size());
	// 置換の直前に対象名が指す実体（置換の後に退避名が指すべき交換直後の実体）の保持
	ReserveRelease();
	const NativeFile Replaced = CreateFileW(
		Target.c_str(),
		FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr,
		OPEN_EXISTING,
		FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr
	);
	if(Replaced == INVALID_HANDLE_VALUE) ReturnRelease();
	const NativeFileGuard ReplacedGuard { Replaced };
	const NativeFile RestoreSrc = Replaced != INVALID_HANDLE_VALUE ? Replaced : OriginalDescriptor;
	// 公開の後に同時に持つハンドル（退避名と対象名の照合，名前の照合の１つ）の解放の通知の枠を，置換の前に確保する
	if(Sink) Sink->reserve(Sink->size() + HeldReleases + 3);
	const bool HasReplaced = ReplaceFileW(Target.c_str(), TempPath.c_str(), BackupPath.c_str(), 0, nullptr, nullptr);
	// アトミック置換結果と退避状態の記録
	const DWORD ReplacementError = HasReplaced ? ERROR_SUCCESS : GetLastError();
	HasPublished = HasReplaced;
	// 元へ戻す移動が外部の変更が無い儘システムコールの失敗で止まったか，自身の名前の実体を判定するか
	bool IsPublished = HasReplaced, ShouldKeepBackup = !HasReplaced, HasRecoveryFailed = false, ShouldInspectNames = false;
	const NoticeKind UnchangedNotice =
	HasReplaced ? NoticeKind::PublicationFilesLeftBehind : NoticeKind::FailedReplacementPreserved;
	if(IsPublished) {
		NativeFileGuard BackupGuard { INVALID_HANDLE_VALUE }, CurGuard { INVALID_HANDLE_VALUE };
		try {
			// 公開名と退避原本の交換後照合
			#if defined(ShaveFormatFileIoTestHooks)
			if(AfterTestHook) {
				void (*const Hook)() = AfterTestHook;
				AfterTestHook = nullptr;
				Hook();
			}
			#endif
			const FileIO PublishedPath(GetPathText(TargetPath));
			// 公開先と退避先の読込
			ReserveRelease();
			BackupGuard.Handle = CreateFileW(
				BackupPath.c_str(),
				GENERIC_READ,
				FILE_SHARE_READ | FILE_SHARE_DELETE,
				nullptr,
				OPEN_EXISTING,
				FILE_FLAG_OPEN_REPARSE_POINT,
				nullptr
			);
			if(BackupGuard.Handle == INVALID_HANDLE_VALUE) ReturnRelease();
			ReserveRelease();
			CurGuard.Handle = CreateFileW(
				Target.c_str(),
				GENERIC_READ,
				FILE_SHARE_READ | FILE_SHARE_DELETE,
				nullptr,
				OPEN_EXISTING,
				FILE_FLAG_OPEN_REPARSE_POINT,
				nullptr
			);
			if(CurGuard.Handle == INVALID_HANDLE_VALUE) ReturnRelease();
			const bool IsOwnOutput =
			CurGuard.Handle != INVALID_HANDLE_VALUE && IsReadBackSuccessful(CurGuard.Handle, Src.size(), OutputState) &&
			OutputState.Bytes == Src && OutputState.Metadata[0] == TempMetadata[0] && OutputState.Metadata[1] == TempMetadata[1] &&
			OutputState.Metadata[9] == TempMetadata[9];
			DWORD ReplacedSecurityBytes = 0;
			const bool HasOriginalSecurity = BackupGuard.Handle != INVALID_HANDLE_VALUE && GetKernelObjectSecurity(
				BackupGuard.Handle,
				SecurityParts,
				ReplacedSecurity.data(),
				static_cast<DWORD>(ReplacedSecurity.size()),
				&ReplacedSecurityBytes
			) && ReplacedSecurityBytes == Security.size() && ReplacedSecurity == Security;
			IsPublished =
			PublishedPath.IsReady && PublishedPath.ParentIdentities == ParentIdentities && HasOriginalSecurity && IsOwnOutput &&
			IsReadBackSuccessful(BackupGuard.Handle, Baseline.Bytes.size(), ReplacedState) && ReplacedState.Bytes == Baseline.Bytes &&
			ReplacedState.Metadata[0] == Baseline.Metadata[0] && ReplacedState.Metadata[1] == Baseline.Metadata[1] &&
			ReplacedState.Metadata[9] == Baseline.Metadata[9] && ReplacedState.Metadata[3] == Baseline.Metadata[3] &&
			ReplacedState.Metadata[5] == Baseline.Metadata[5] && ReplacedState.Metadata[6] == Baseline.Metadata[6] &&
			ReplacedState.Metadata[7] == Baseline.Metadata[7];
		} catch(const std::bad_alloc &) {
			IsPublished = false;
			ErrorCode = std::make_error_code(std::errc::not_enough_memory);
		} catch(const std::system_error &E) {
			IsPublished = false;
			ErrorCode = E.code();
		}
		if(!IsPublished) {
			ShouldInspectNames = true;
			// 親ハンドルの保持下で候補と退避名が交換直後の実体を指す事を確かめ，読めない退避・照合の確保失敗でも復旧する
			if(IsNamedFile(Candidate, Target) && IsNamedFile(RestoreSrc, BackupPath)) {
				#if defined(ShaveFormatFileIoTestHooks)
				if(TestHook) {
					void (*const Hook)() = TestHook;
					TestHook = nullptr;
					Hook();
				}
				#endif
				// 両移動に置換のフラグを付けず，再出現した名前を上書きしない
				if(!MoveFileExW(Target.c_str(), TempPath.c_str(), MOVEFILE_WRITE_THROUGH)) {
					RecordNativeError(&ErrorCode);
					// 名前が移動前の儘なら外部の変更の無い移動の失敗とする
					HasRecoveryFailed = IsNamedFile(Candidate, Target) && IsNamedFile(RestoreSrc, BackupPath) && IsNameMissing(TempPath);
				} else if(IsNamedFile(Candidate, TempPath) && IsNamedFile(RestoreSrc, BackupPath)) {
					if(MoveFileExW(BackupPath.c_str(), Target.c_str(), MOVEFILE_WRITE_THROUGH)) {
						PreservationSlot = TempSlot;
						#if defined(ShaveFormatFileIoTestHooks)
						if(AfterTestHook) {
							void (*const Hook)() = AfterTestHook;
							AfterTestHook = nullptr;
							Hook();
						}
						#endif
					} else {
						RecordNativeError(&ErrorCode);
						// 名前が移動前の儘なら外部の変更の無い移動の失敗とする
						HasRecoveryFailed = IsNameMissing(Target) && IsNamedFile(Candidate, TempPath) && IsNamedFile(RestoreSrc, BackupPath);
					}
				}
			}
		}
		BackupGuard.Close();
		CurGuard.Close();
	}
	// 置換失敗時に残った退避原本の復旧（再競合した対象名を置換しない）
	if(!HasReplaced) {
		const DWORD BackupAttributes = GetFileAttributesW(BackupPath.c_str());
		const DWORD BackupError = BackupAttributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
		if(BackupAttributes != INVALID_FILE_ATTRIBUTES) {
			ShouldKeepTemp = true;
			ShouldInspectNames = true;
			// 対象名が無く退避名が原本を指す場合だけ戻し，戻せない時に名前が置換の失敗の直後の儘なら外部の変更の無い失敗とする
			if(
				const DWORD TargetError = GetFileAttributesW(Target.c_str()) == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
				TargetError == ERROR_FILE_NOT_FOUND && IsNamedFile(RestoreSrc, BackupPath) &&
				MoveFileExW(BackupPath.c_str(), Target.c_str(), MOVEFILE_WRITE_THROUGH)
			) PreservationSlot = TempSlot;
			else HasRecoveryFailed = IsNameMissing(Target) && IsNamedFile(RestoreSrc, BackupPath);
		} else if(BackupError != ERROR_FILE_NOT_FOUND) {
			ShouldKeepTemp = true;
			Report(BackupSlot, NoticeKind::BackupUninspectable);
		}
	}
	// 自身の名前の実体の判定（候補は後始末し，古い内容と別の編集は残す）
	if(ShouldInspectNames) {
		const NoticeKind Unchanged = HasRecoveryFailed ? UnchangedNotice : NoticeKind::None;
		ShouldKeepTemp = !IsCandidateName(TempPath, TempSlot, Unchanged);
		ShouldKeepBackup = !IsCandidateName(BackupPath, BackupSlot, Unchanged);
	}
	if(!IsPublished && ReplacementError) ErrorCode = std::error_code(static_cast<int>(ReplacementError), std::system_category());
	// 確認済の公開の後の退避した旧原本と，退避名に残る自身の候補を除く
	if(!ShouldKeepBackup && !DeleteFileW(BackupPath.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
		Report(BackupSlot, NoticeKind::BackupLeftBehind);
	}
	#else
	// 交換の直前に対象名が指す実体（交換の後に退避名が指すべき交換直後の実体）の保持
	ReserveRelease();
	const NativeFile Replaced = ::openat(ParentDescriptor, TargetName.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
	if(Replaced < 0) ReturnRelease();
	const NativeFileGuard ReplacedGuard { Replaced };
	const NativeFile RestoreSrc = Replaced > -1 ? Replaced : OriginalDescriptor;
	// 検証済の候補と公開名のアトミックな交換
	int ExchangeFailure = 0;
	bool IsPublished = IsNameExchangeSuccessful(ParentDescriptor, TempName, TargetName);
	HasPublished = IsPublished;
	if(!IsPublished) ExchangeFailure = errno;
	// 名前の交換の失敗の理由は其の場でしか確定しない（後続の照合・復旧・解放が `errno` を書き換える）
	// 交換後の公開結果と退避原本の照合
	if(IsPublished) {
		NativeFileGuard CurGuard { -1 }, BackupGuard { -1 };
		try {
			#if defined(ShaveFormatFileIoTestHooks)
			if(AfterTestHook) {
				void (*const Hook)() = AfterTestHook;
				AfterTestHook = nullptr;
				Hook();
			}
			#endif
			const FileIO PublishedPath(GetPathText(TargetPath));
			ReserveRelease();
			CurGuard.Handle = ::openat(ParentDescriptor, TargetName.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
			if(CurGuard.Handle < 0) ReturnRelease();
			ReserveRelease();
			BackupGuard.Handle = ::openat(ParentDescriptor, TempName.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
			if(BackupGuard.Handle < 0) ReturnRelease();
			// 読めたか否かは復旧の判断に要る為，両実体の再読込の可否を個別に保つ
			const bool IsCurRead = CurGuard.Handle > -1 && IsReadBackSuccessful(CurGuard.Handle, Src.size(), OutputState);
			const bool IsReplacedRead =
			BackupGuard.Handle > -1 && IsReadBackSuccessful(BackupGuard.Handle, Baseline.Bytes.size(), ReplacedState);
			// 両実体の内容・状態・付帯属性の一致確認
			IsPublished = PublishedPath.IsReady && PublishedPath.ParentIdentities == ParentIdentities && IsCurRead && IsReplacedRead &&
			HasSameFileState(OutputState.Metadata, TempMetadata) && OutputState.Bytes == Src &&
			HasSameFileState(ReplacedState.Metadata, Baseline.Metadata) && ReplacedState.Bytes == Baseline.Bytes &&
			HasSameExtendedAttributes(BackupGuard.Handle, CurGuard.Handle) && IsDirSyncSuccessful(ParentDescriptor);
		} catch(const std::bad_alloc &) {
			IsPublished = false;
			ErrorCode = std::make_error_code(std::errc::not_enough_memory);
		} catch(const std::system_error &E) {
			IsPublished = false;
			ErrorCode = E.code();
		}
		if(!IsPublished) {
			// 再交換が外部の変更が無い儘システムコールの失敗で止まったか
			bool HasRecoveryFailed = false;
			// 固定した親記述子内の両名が交換直後の実体を指す事を照合し，読取・パスの確保失敗でも復旧する
			if(IsNamedFile(Descriptor, TargetName) && IsNamedFile(RestoreSrc, TempName)) {
				#if defined(ShaveFormatFileIoTestHooks)
				if(TestHook) {
					void (*const Hook)() = TestHook;
					TestHook = nullptr;
					Hook();
				}
				#endif
				const bool IsRestored = IsNameExchangeSuccessful(ParentDescriptor, TempName, TargetName);
				if(!IsRestored) {
					ErrorCode = std::error_code(errno, std::generic_category());
					// 両名が交換直後の儘なら外部の変更の無い再交換の失敗とする
					HasRecoveryFailed = IsNamedFile(Descriptor, TargetName) && IsNamedFile(RestoreSrc, TempName);
				}
				#if defined(ShaveFormatFileIoTestHooks)
				if(IsRestored && AfterTestHook) {
					void (*const Hook)() = AfterTestHook;
					AfterTestHook = nullptr;
					Hook();
				}
				#endif
			}
			// 退避名が保持中の候補を指す場合だけ後始末し，古い内容と別の編集は再交換も削除もせずに残す
			ShouldKeepTemp =
			!IsCandidateName(TempName, TempSlot, HasRecoveryFailed ? NoticeKind::PublicationTempLeftBehind : NoticeKind::None);
		}
		CurGuard.Close();
		BackupGuard.Close();
	}
	// 名前の後始末迄作成記述子を保持し，通常の返戻で１度だけ解放する
	const auto CloseTemp = [&] -> void {
		// 一時ファイルの閉状態の更新
		HasClosedTemp = true;
		if(::close(Descriptor)) {
			Report(
				TargetSlot,
				IsPublished ? NoticeKind::PublishedCloseFailed : NoticeKind::TempCloseFailed,
				static_cast<unsigned long>(errno)
			);
		}
		// 解放の失敗は名前の枠へ書いた為，一時出力の記述子の枠を返す
		ReturnRelease();
		// 終了
		return;
	};
	// 名前の交換の失敗だけが処理系の理由を持つ（内容の照合の不一致は `errno` を持たず，此処へ来る迄に `close` 等が上書きして居る）
	if(!IsPublished && ExchangeFailure) ErrorCode = std::error_code(ExchangeFailure, std::generic_category());
	#endif
	// 公開失敗時の保存物とエラー状態の整理
	if(!IsPublished) {
		if(!ShouldKeepTemp && !IsTempRemovalSuccessful()) Report(TempSlot, NoticeKind::TempLeftBehind);
		#if !defined(_WIN32)
		// 復旧と候補の除去の名前変更を共に永続化する
		if(HasPublished && !ShouldKeepTemp && !IsDirSyncSuccessful(ParentDescriptor)) {
			ErrorCode = std::error_code(errno, std::generic_category());
		}
		CloseTemp();
		#endif
		// システムコールの失敗だけ理由を返し，競合・照合の不一致は理由を持たない失敗として区別する
		if(OutputError && ErrorCode) *OutputError = ErrorCode;
		// 差替又は公開後の照合に失敗した事の返戻（復旧不能時の残留先は上で報告）
		return false;
	}
	#if !defined(_WIN32)
	// 交換済原本の一時名からの除去
	if(!IsTempRemovalSuccessful()) Report(TempSlot, NoticeKind::ReplacedOriginalLeftBehind);
	CloseTemp();
	#endif
	// 公開後の読込基準の破棄
	LastRead.reset();
	// 書込成功の返戻
	return true;
}
