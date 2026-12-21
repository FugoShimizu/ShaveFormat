#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <sys/stat.h>

using FileIdentity = std::array<uint64_t, 3>; // 領域番号と１２８ビットの実体番号（POSIX は末尾０）

// ファイル入出力クラス
class FileIO {
private: // 記述子と保存時状態の内部管理

	#if defined(_WIN32) // Windows の実体記述子

	using NativeFile = void *; // 読込対象の記述子（Windows の HANDLE）

	#else // POSIX の実体記述子

	using NativeFile = int; // 読込対象の記述子

	#endif

	struct NativeFileGuard; // 読込・照合用の実体記述子の例外時も含む所有者

	// 保存時の競合検査に使う読込原本の状態
	struct ReadState {
		std::string Bytes; // BOM を含む読込時の原本
		std::array<uint64_t, 10> Metadata {}; // 同一性・寸法・更新情報（読取日時は除外）
	};

	#if defined(_WIN32)

	// 長いパスの接頭辞
	static constexpr std::wstring_view ExtendedPathPrefix = L"\\\\?\\"; // 拡張パスの接頭辞
	static constexpr std::wstring_view ExtendedUncPrefix = L"\\\\?\\UNC\\"; // 拡張 UNC パスの接頭辞

	#endif

	#if defined(ShaveFormatFileIoTestHooks)

	#if defined(_WIN32)

	static inline bool HasUnsupportedIdentity = false; // 識別 API が非対応の読取経路の再現

	#endif

	// 保存競合の再現用フック
	static inline void (*TestHook)() = nullptr; // 名前変更の直前に１回呼ぶ保存競合再現用フック
	static inline void (*AfterTestHook)() = nullptr; // 名前変更の直後に１回呼ぶ競合再現用フック
	static inline bool ShouldFailRelease = false; // 記述子・ハンドルの解放を失敗と扱う解放の通知の再現用フック

	#endif

	// 原本とパスの検査状態
	mutable std::error_code ReadError; // 読込の原因の Main へ受渡
	mutable std::optional<ReadState> LastRead; // 成功した読込の控え（保存後に消費）
	std::vector<FileIdentity> ParentIdentities; // 収集から読込迄を照合する親成分
	std::optional<std::array<uint64_t, 10>> InspectionMetadata; // 大きさを確かめた原文の状態
	std::optional<FileIdentity> DirectoryIdentity; // 列挙用に固定したディレクトリーの実体
	std::optional<FileIdentity> ExpectedIdentity; // 収集時の対象の実体
	std::filesystem::path TargetPath; // 対象のネイティブな絶対パス（最終ファイルのリンクは辿らない）
	bool IsReady = false; // 親ディレクトリーを固定出来たか

	#if defined(_WIN32)

	std::vector<void *> DirHandles; // 削除共有を禁じた走査・親ディレクトリーグループ

	#else

	int DirectoryDescriptor = -1; // 子の列挙を相対的に開始する固定済の実体
	int ParentDescriptor = -1; // 書換の間保持する親ディレクトリー記述子

	#endif

	#if defined(_WIN32)

	// ハンドルの解放
	static void Close(void *const Handle); // 既存のエラーを保つハンドル解放関数

	#endif

	// 記述子の解放とエラーの記録
	static void Close(const int Descriptor); // 既存のエラーを保つ記述子解放関数
	static void RecordNativeError(std::error_code *const Error); // 失敗した入出力の処理系の原因の記録関数

	#if defined(_WIN32)

	static bool IsIdentityReadSuccessful(const NativeFile Handle, FileIdentity &Identity, std::error_code *const Error = nullptr); // 領域番号と１２８ビットの実体番号の取得関数

	#endif

	#if defined(_WIN32)

	static bool IsReadIdentitySuccessful(const NativeFile Handle, FileIdentity &Identity, std::error_code *const Error = nullptr); // 読取では非対応の識別子だけを未知として扱う関数

	#endif

	// 原本の読込と照合
	static bool IsMetadataReadSuccessful(
		const NativeFile Handle,
		std::array<uint64_t, 10> &Metadata,
		struct stat *const FileState = nullptr,
		std::error_code *const ReadFailure = nullptr,
		const bool ShouldVerifyIdentity = false
	); // 原本の同一性と更新情報の取得関数

	static bool IsStableReadSuccessful(
		const NativeFile Handle,
		const bool ShouldCompare,
		const size_t MaxSize,
		std::string &Bytes,
		std::array<uint64_t, 10> &Metadata,
		std::error_code *const ReadFailure = nullptr,
		const FileIdentity *const Expected = nullptr,
		const std::array<uint64_t, 10> *const ExpectedMetadata = nullptr,
		const bool ShouldReadPrefix = false
	); // 読込中の更新を検査する原本取得・照合関数

	static bool IsHiddenPoint(const char32_t Point); // 表示を隠す制御文字の判定関数
	static bool IsVariationSelector(const char32_t Point); // 異体字セレクターの判定関数
	static bool IsReadBackSuccessful(const NativeFile Handle, const size_t MaxSize, ReadState &State); // 書戻の照合の読込関数
	static unsigned long GetProcessId(); // 処理番号取得関数
	static std::string RandomSuffix(); // 一時ファイル名の乱数部生成関数

	#if !defined(_WIN32)

	#if defined(__APPLE__)

	static bool HasNoExtendedAcl(const int Descriptor); // 拡張 ACL 空判定関数

	#endif

	// 付帯属性の複写と公開前後の照合
	static bool IsExtendedAttributeCopySuccessful(const int SrcDescriptor, const int DstDescriptor, std::error_code &Error); // 拡張属性の複写関数

	static bool IsExtendedAttributeReadSuccessful(
		const int Descriptor,
		std::vector<std::pair<std::string, std::string>> &Attributes
	); // 拡張属性一覧取得関数

	static bool HasSameExtendedAttributes(const int Original, const int Formatted); // 公開前後の付帯属性一致判定関数
	static bool IsNameExchangeSuccessful(const int Dir, const std::filesystem::path &Left, const std::filesystem::path &Right); // ２つの名前をアトミックに交換する関数
	static bool HasSameFileState(const std::array<uint64_t, 10> &Left, const std::array<uint64_t, 10> &Right); // 名前交換後の同一実体・状態判定関数
	static bool IsDirSyncSuccessful(const int Dir); // 親ディレクトリー同期関数

	#endif

	bool IsNamedFile(const NativeFile Handle, const std::filesystem::path &Name) const; // 保持中の実体と現在の名前の照合関数

public: // 呼出側へ公開する入出力操作

	enum class NoticeKind : uint8_t {
		None, // 未使用の枠
		AclReleaseFailed, // ACL の解放の失敗
		BackupLeftBehind, // 退避名の後始末の失敗
		BackupUninspectable, // 置換の失敗の後の退避名を確かめれない
		ConcurrentChange, // 再競合で別の編集を対象名の外に残した
		DescriptorCloseFailed, // 記述子の解放の失敗
		DirectoryCloseFailed, // ディレクトリーのストリームの解放の失敗
		FailedReplacementPreserved, // 置換の失敗の後に戻せない退避を残した
		HandleCloseFailed, // ハンドルの解放の失敗
		OldContent, // 再競合で古い内容を対象名の外に残した
		PublicationFilesLeftBehind, // 再競合でない復旧の失敗で置換の名前を残した
		PublicationTempLeftBehind, // 再競合でない復旧の失敗で一時名を残した
		PublishedCloseFailed, // 公開した出力の記述子の解放の失敗
		ReplacedOriginalLeftBehind, // 交換済の原本の後始末の失敗
		ReplacementPreserved, // 照合の中断で置換の結果を残した
		TempCloseFailed, // 一時出力の記述子の解放の失敗
		TempLeftBehind // 一時名の後始末の失敗
	}; // 対象毎に収集順で出す通知の種別

	// 解析前に確かめた原文の大きさと，其の原文の実体・更新状態
	struct InputInspection {
		size_t Bytes = 0; // 既知の原文長
		std::array<uint64_t, 10> Metadata {}; // 大きさを確かめた原文の状態
	};

	// 固定したディレクトリー上で取得したエントリーの状態
	struct DirectoryEntry {
		std::filesystem::path Path; // 列挙元からの対象名
		std::filesystem::file_status Status; // リンクを辿らず取得した種類
		FileIdentity Identity {}; // 列挙時の実体（未知の番号は０）
		std::error_code Error; // 此のエントリーの取得失敗
		bool IsDirectoryLink = false; // 対応対象として数えるディレクトリーのリンク
	};

	// 書戻の再競合で対象名の外に残した物，後始末とシステムコールの失敗の通知
	struct Notice {
		std::string Path; // 通知する名前の表示用のパス（無ければ空）
		NoticeKind Kind = NoticeKind::None; // 通知の種別
		unsigned long Code = 0; // システムコールの失敗の番号
	};

	// 此のスレッドで処理中の対象の通知の受け先を登録する所有者（登録の無い間は標準エラーへ出す）
	class NoticeGuard {
	public:

		NoticeGuard &operator=(const NoticeGuard &) = delete; // 受け先の所有者の代入禁止

		explicit NoticeGuard(std::vector<Notice> &Notices); // 対象の結果の通知の列を受け先に登録するコンストラクター

		NoticeGuard(const NoticeGuard &) = delete; // 受け先の所有者の複写禁止

		~NoticeGuard(); // 受け先の登録を解除し，通知が無ければ枠の領域を返すデストラクター
	};

	// パスと端末表示の変換
	static std::string ForDisplay(const std::string_view Text, const bool IsBody = false); // 端末制御列の無害化関数
	static std::string GetPathText(const std::filesystem::path &Path); // パスの UTF-8 のテキストの取得関数
	static std::string GetPathKey(const std::filesystem::path &Path); // 収集順のキーの取得関数
	static std::filesystem::path PathOf(const std::string_view Text); // UTF-8 のパスのテキストの処理系のパスへの変換関数
	static std::filesystem::path GetNativePath(const std::filesystem::path &Path, const bool ShouldExtend = false); // 成分検査済の絶対パスを長いパス対応の API へ渡す関数
	static std::filesystem::path GetAbsolutePath(const std::string_view Text, std::error_code &Error); // 元のパスの成分を畳まない絶対パスの取得関数

	#if defined(ShaveFormatFileIoTestHooks)

	#if defined(_WIN32)

	static void SetUnsupportedIdentity(const bool IsUnsupported); // 識別 API の非対応を再現するフックの設定関数

	#endif

	// 競合再現用フックの設定
	static void SetTestHook(void (*const Hook)()); // 保存競合再現用フック設定関数
	static void SetAfterTestHook(void (*const Hook)()); // 公開後競合再現用フック設定関数
	static void SetReleaseFailure(const bool IsFailing); // 解放の失敗の再現用フック設定関数

	#endif

	#if defined(_WIN32)

	// Windows のパスと処理系の状態の取得
	static std::string GetPathDisplay(const std::filesystem::path &Path); // 不正な UTF-16 のコードユニットも識別出来る表示用パスの取得関数
	static std::string GetWtf8Text(const std::filesystem::path &Path, bool &IsWellFormed); // 処理系専用の接頭辞を除いたパスの WTF-8 のテキストの取得関数
	static std::string GetNativeErrorText(const std::error_code &Error); // 処理系の失敗理由の UTF-8 の取得関数
	static bool IsNameSurrogate(void *const Handle, std::error_code *const Error = nullptr); // 名前を転送する再解析点かの判定関数

	#endif

	// ファイルの受理・読込・書戻
	static std::FILE *OpenTemporaryStream(); // 排他的な退避先の作成関数（呼出側が fclose で閉じる）

	static void PrintNotice(
		const std::string_view Label,
		const std::string_view Name,
		const NoticeKind Kind,
		const unsigned long Code,
		std::FILE *const Stream
	); // 対象毎の通知の行の書出関数

	std::optional<std::string> GetNormalizedPath() const; // 実際の名前解決に従う絶対パスの取得関数
	std::optional<FileIdentity> GetIdentity() const; // 固定したパスの実体識別子の取得関数
	std::optional<InputInspection> InspectInput() const; // 原文を読まず解析前の大きさと状態を求める関数
	std::vector<FileIdentity> GetPathIdentity() const; // 親成分と対象の収集時の実体の取得関数
	uint64_t GetLinkCount() const; // 書戻前の別名の数の取得関数
	std::error_code GetReadError() const; // 読込失敗の原因の取得関数

	bool IsFileReadSuccessful(
		std::string &Src,
		const bool ShouldKeepWriteBaseline = true,
		const std::optional<size_t> Prefix = std::nullopt
	) const; // 固定した親パス上でのファイル読込関数

	bool IsFileWriteSuccessful(
		const std::string &Src,
		bool *const IsHardLinkBroken = nullptr,
		std::error_code *const OutputError = nullptr
	) const; // アトミック書込関数（再保存には再読込が必要）

	bool IsDirectoryReadSuccessful(
		std::vector<DirectoryEntry> &Entries,
		std::vector<FileIdentity> &Identity,
		const std::function<bool(const DirectoryEntry &)> &ShouldCollect = std::function<bool(const DirectoryEntry &)>()
	); // リンクを辿らず固定した実体からのエントリー列挙関数

	FileIO &operator=(const FileIO &) = delete; // 記述子の代入禁止

	explicit FileIO(
		const std::string &Path,
		const std::span<const FileIdentity> Expected = std::span<const FileIdentity>(),
		const std::optional<InputInspection> Accepted = std::nullopt
	); // 親ディレクトリーを固定するコンストラクター

	FileIO(const FileIO &Parent, const DirectoryEntry &Entry, const std::span<const FileIdentity> Expected); // 生存中の走査親から子の取得を始めるコンストラクター

	FileIO(const FileIO &) = delete; // 記述子の複写禁止

	~FileIO(); // 親ディレクトリーの固定を解除するデストラクター
};
