#include "Util/FileIO.hpp"
#include "Util/FormatLimitExceeded.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <ios>
#include <iterator>
#include <new>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#if defined(_WIN32)

#include <windows.h>

#else

#include <unistd.h>
#include <sys/stat.h>
#include <sys/xattr.h>

#if defined(__linux__)

#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>

#endif

#endif

// ファイルシステム名前空間の別名
namespace Filesystem = std::filesystem;

// 公開競合テストの鉤状態
static Filesystem::path HookTarget;
static Filesystem::path HookReplacement;
static Filesystem::path HookHeld;
static constexpr char AttributeVal[] = "latest attribute";
static bool ShouldFailAllocation = false; // 確保を全て失敗させる間は true

/**
 * 確保の失敗を注入出来る確保関数
 * 処理系の確保の費用 Q に対し O(Q)
 * @param Size 確保するバイト数
 * @return 確保した領域
 * @throws std::bad_alloc 注入中又は確保出来ない場合
 */
void *operator new(const std::size_t Size) {
	// 注入中の確保の失敗の送出
	if(ShouldFailAllocation) throw std::bad_alloc();
	// 確保出来た領域の返戻
	if(void *const Block = std::malloc(Size ? Size : 1)) return Block;
	throw std::bad_alloc();
}

/**
 * 注入出来る確保関数と対の解放関数
 * O(1)
 * @param Block 解放する領域
 */
void operator delete(void *const Block) noexcept {
	// 領域の解放
	std::free(Block);
	// 終了
	return;
}

/**
 * 注入出来る確保関数と対の寸法付の解放関数
 * O(1)
 * @param Block 解放する領域
 * @param Size 確保時の寸法（malloc の領域の解放には使わない）
 */
void operator delete(void *const Block, [[maybe_unused]] const std::size_t Size) noexcept {
	// 領域の解放
	std::free(Block);
	// 終了
	return;
}

/**
 * テスト条件の検査関数
 * O(1)
 * @param IsSatisfied 成功条件
 * @param Msg 失敗箇所の説明
 * @throws std::runtime_error 条件が成り立たない場合
 */
static void Check(const bool IsSatisfied, const char *const Msg) {
	// 最初の不一致でのテスト停止と例外文面への失敗位置保存
	if(!IsSatisfied) throw std::runtime_error(Msg);
	// 終了
	return;
}

// テスト専用の排他的な一時領域
class TestDir {
public:

	Filesystem::path Path; // 此のテストだけの一時領域

	// テストの作業ディレクトリーの所有権
	TestDir &operator=(const TestDir &) = delete; // コピー代入演算子（禁止）
	TestDir(const TestDir &) = delete; // コピーコンストラクター（禁止）

	/**
	 * テスト領域の生成コンストラクター
	 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
	 * @throws std::runtime_error テスト用のディレクトリーを作れない場合
	 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
	 */
	TestDir() {
		// 一時領域の正規化と無作為名に依る生成
		std::random_device Random;
		const Filesystem::path Root = Filesystem::canonical(Filesystem::temp_directory_path());
		// 無作為名と既存リソースの衝突時だけの再試行
		for(uint32_t Attempt = 0; Attempt < 100; ++Attempt) { // 一時名生成の最大試行回数
			Path = Root / ("shavefmt-fileio-" + std::to_string(Random()));
			// 自分が生成出来た領域だけを取得しての返戻
			if(Filesystem::create_directory(Path)) return;
		}
		throw std::runtime_error("cannot create test directory");
	}

	/**
	 * テスト領域の解放デストラクター
	 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
	 */
	~TestDir() {
		// 例外送出中も継続する一時領域の解放
		std::error_code Error;
		Filesystem::remove_all(Path, Error);
		if(Error) std::fprintf(stderr, "[warn] test directory left behind: %s\n", Path.string().c_str());
		// 終了
		return;
	}
};

/**
 * 差替保存の再現関数
 * ２つのパスの総長 P に対し O(P)
 * @param From 移動元
 * @param To 差替先
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 */
static void Replace(const Filesystem::path &From, const Filesystem::path &To) {
	// 各環境のアトミック置換手段に依る外部保存の再現
	#if defined(_WIN32)
	// 保存中の口が削除を共有して開いた儘の差替先も，名前を直ちに外す削除の後に置き換える
	const bool IsReplaced = DeleteFileW(To.c_str()) && MoveFileExW(From.c_str(), To.c_str(), 0);
	Check(IsReplaced, ("fixture replacement failed: " + To.filename().string() + " " + std::to_string(GetLastError())).c_str());
	#else
	Filesystem::rename(From, To);
	#endif
	// 終了
	return;
}

/**
 * 公開直前の原本差替再現関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 */
static void ReplaceTargetAtPublish() {
	// 公開直前の鉤で読込後に別の実体へ差替
	Replace(HookReplacement, HookTarget);
	// 終了
	return;
}

/**
 * 公開後の領域確保失敗の注入関数
 * O(1)
 * @throws std::bad_alloc 公開後の照合の確保失敗の再現
 */
static void FailPublishedAllocation() {
	// 公開後の領域確保失敗の注入
	throw std::bad_alloc();
}

/**
 * 外部保存の再現関数
 * 保存するテキスト長 B に対し O(B)
 * @param Path 保存先
 * @param Bytes 保存する生バイト
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 */
static void Save(const Filesystem::path &Path, const std::string &Bytes) {
	// 改行変換を伴わないテストケースの生バイト置換
	std::ofstream Output(Path, std::ios::binary | std::ios::trunc);
	Output.write(Bytes.data(), static_cast<std::streamsize>(Bytes.size()));
	Output.close();
	Check(!Output.fail(), "fixture write failed");
	// 終了
	return;
}

/**
 * 外部読込の再現関数
 * 保存したテキスト長 B に対し O(B)
 * @param Path 読込元
 * @return 生バイトの全内容
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 */
static std::string Load(const Filesystem::path &Path) {
	// 保存後実体の改行変換を伴わない終端迄の読込
	std::ifstream Input(Path, std::ios::binary);
	Check(Input.is_open(), "fixture open failed");
	const std::string Bytes { std::istreambuf_iterator<char>(Input), std::istreambuf_iterator<char>() };
	Check(!Input.bad(), "fixture read failed");
	// 原本の返戻
	return Bytes;
}

/**
 * 外部保存と公開後の領域確保失敗の注入関数
 * 固定した名前変更の費用 Q に対し O(Q)
 * @throws std::filesystem::filesystem_error 外部保存の名前変更に失敗した場合
 * @throws std::bad_alloc 外部保存の後の照合の確保失敗の再現
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 */
static void ReplaceTargetAndFailPublishedAllocation() {
	// 外部保存と公開後の領域確保失敗の注入
	ReplaceTargetAtPublish();
	FailPublishedAllocation();
	// 終了
	return;
}

/**
 * 外部保存と公開後の全ての確保の失敗の注入関数
 * 固定した名前変更の費用 Q に対し O(Q)
 * @throws std::filesystem::filesystem_error 外部保存の名前変更に失敗した場合
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 */
static void ReplaceTargetAndFailAllocations() {
	// 外部保存の後の書戻の残りの確保を全て失敗させる
	ReplaceTargetAtPublish();
	ShouldFailAllocation = true;
	// 終了
	return;
}

/**
 * 公開直後に上限を超える外部保存へ差し替える再現関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 */
static void ReplaceOversizedTargetAtPublish() {
	// 読込上限を超える外部実体への差替
	// 外部の新しい実体を読込上限を超える寸法にし，公開名を差し替える
	Save(HookReplacement, "external after publication");
	Filesystem::resize_file(HookReplacement, MaxInputBytes + 1);
	Replace(HookReplacement, HookTarget);
	// 終了
	return;
}

/**
 * 公開直前の拡張属性更新再現関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 */
static void ChangeAttributeAtPublish() {
	// 本文を変えない拡張属性更新に依るメタデータ競合の生成
	#if defined(__APPLE__)
	Check(
		!::setxattr(HookTarget.c_str(), "user.shavefmt-test", AttributeVal, sizeof(AttributeVal), 0, 0),
		"attribute update failed"
	);
	#elif defined(__linux__)
	Check(!::setxattr(HookTarget.c_str(), "user.shavefmt-test", AttributeVal, sizeof(AttributeVal), 0), "attribute update failed");
	#endif
	// 終了
	return;
}

#if !defined(_WIN32)

/**
 * 公開直前の本文変更再現関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 * @throws std::runtime_error テストケースの保存に失敗した場合
 */
static void ChangeBytesAtPublish() {
	// 元の実体を保持した本文だけの外部更新
	Save(HookTarget, "changed body");
	// 終了
	return;
}

/**
 * 公開直前の日時変更再現関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 * @throws std::filesystem::filesystem_error 更新日時を変更出来ない場合
 */
static void ChangeTimestampAtPublish() {
	// 本文を保つ更新日時の変更
	// 本文の不変な原本の更新日時を２秒前へ変更する
	Filesystem::last_write_time(HookTarget, Filesystem::last_write_time(HookTarget) - std::chrono::seconds(2));
	// 終了
	return;
}

/**
 * 復旧中の公開名差替再現関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 * @throws std::filesystem::filesystem_error 実体の移動に失敗した場合
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 */
static void ReplaceTargetDuringRecovery() {
	// 差替前の実体も別名に残し，第３の実体の公開名へ移動
	Replace(HookTarget, HookHeld);
	Replace(HookReplacement, HookTarget);
	// 終了
	return;
}

/**
 * 属性競合と復旧直前の再競合の予約関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 * @throws std::runtime_error 属性を変更出来ない場合
 */
static void ChangeAttributeAndScheduleRecoveryConflict() {
	// 属性競合と復旧直前の再競合の予約
	ChangeAttributeAtPublish();
	FileIO::SetTestHook(ReplaceTargetDuringRecovery);
	// 終了
	return;
}

/**
 * 初回交換の後で復旧直後の再競合を予約する関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 */
static void ScheduleConflictAfterRecovery() {
	// 復旧直後の競合の予約
	// 既存の１度限りの鉤を，次の名前変更へ設定する
	FileIO::SetAfterTestHook(ReplaceTargetDuringRecovery);
	// 終了
	return;
}

#if defined(__APPLE__)

/**
 * 公開直前の macOS のフラグ変更再現関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 * @throws std::runtime_error フラグを取得又は変更出来ない場合
 */
static void ChangeFlagsAtPublish() {
	// 更新前のファイルの付帯属性の格納準備
	struct stat Metadata {};
	Check(!::stat(HookTarget.c_str(), &Metadata), "publication flag read failed");
	Check(!::chflags(HookTarget.c_str(), Metadata.st_flags ^ UF_NODUMP), "publication flag update failed");
	// 終了
	return;
}

#endif

/**
 * 拡張属性取得関数
 * 属性の値長 B に対し O(B)
 * @param Path 対象ファイル
 * @param Name 属性名
 * @return 属性値
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 */
static std::string LoadAttribute(const Filesystem::path &Path, const char *const Name) {
	// 属性値の必要量取得と受取領域の確保
	#if defined(__APPLE__)
	const ssize_t Size = ::getxattr(Path.c_str(), Name, nullptr, 0, 0, 0);
	#else
	const ssize_t Size = ::getxattr(Path.c_str(), Name, nullptr, 0);
	#endif
	Check(Size > -1, "attribute size read failed");
	std::string Val(static_cast<size_t>(Size), '\0');
	// 読込量との一致に依る取得間寸法変化の失敗化
	#if defined(__APPLE__)
	const ssize_t Read = ::getxattr(Path.c_str(), Name, Val.data(), Val.size(), 0, 0);
	#else
	const ssize_t Read = ::getxattr(Path.c_str(), Name, Val.data(), Val.size());
	#endif
	Check(Read == Size, "attribute value read failed");
	// 属性値の返戻
	return Val;
}

#endif

#if defined(__linux__)

/**
 * リトルエンディアン１６ビット値追加関数
 * O(1)
 * @param Val 値
 * @param Bytes 格納先
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
static void AppendLe16(const uint16_t Val, std::string &Bytes) {
	// ACL 外部表現に合わせた下位バイトからの格納
	Bytes.push_back(static_cast<char>(Val));
	Bytes.push_back(static_cast<char>(Val >> 8)); // １バイトのビット数
	// 終了
	return;
}

/**
 * リトルエンディアン３２ビット値追加関数
 * O(1)
 * @param Val 値
 * @param Bytes 格納先
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
static void AppendLe32(const uint32_t Val, std::string &Bytes) {
	// ホストのエンディアンに依存しない４バイトシリアライズ
	for(uint32_t Shift = 0; Shift < 32; Shift += 8) Bytes.push_back(static_cast<char>(Val >> Shift)); // ３２ビットを８ビット単位でシリアライズ
	// 終了
	return;
}

/**
 * POSIX ACL 項目追加関数
 * O(1)
 * @param Tag 項目種別
 * @param Permission 権限
 * @param Qualifier 利用者又は集団識別子
 * @param Bytes 格納先
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
static void AppendAclEntry(const uint16_t Tag, const uint16_t Permission, const uint32_t Qualifier, std::string &Bytes) {
	// カーネルの項目順に従う種別・権限・識別子の連結
	AppendLe16(Tag, Bytes);
	AppendLe16(Permission, Bytes);
	AppendLe32(Qualifier, Bytes);
	// 終了
	return;
}

/**
 * 既定 ACL と競合用アクセス ACL の外部表現の生成関数
 * 固定の５項目に対し O(1)
 * @return 所有者・指定利用者・集団・マスク・其の他のアクセス制御表
 * @throws std::bad_alloc 外部表現の領域を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
static std::string MakeAcl() {
	// テストケースのアクセス制御情報の構築準備
	std::string Acl;
	AppendLe32(2, Acl); // Linux のアクセス制御表バージョン
	// 所有者・指定利用者・集団・マスク・其の他の最小構成生成
	AppendAclEntry(0X01, 7, UINT32_MAX, Acl); // 所有者の全権限
	AppendAclEntry(0X02, 4, 65534, Acl); // 指定利用者の読込権限
	AppendAclEntry(0X04, 0, UINT32_MAX, Acl); // 所有集団の権限無
	AppendAclEntry(0X10, 4, UINT32_MAX, Acl); // 指定項目へ掛ける読込マスク
	AppendAclEntry(0X20, 0, UINT32_MAX, Acl); // 其の他の権限無
	// アクセス制御表の返戻
	return Acl;
}

/**
 * 既定 ACL 設定関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 * @param Path 対象ディレクトリー
 * @throws std::runtime_error 既定 ACL を設定出来ない場合
 * @throws std::bad_alloc 外部表現の領域を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
static void SetDefaultAcl(const Filesystem::path &Path) {
	// 既定の ACL の設定
	const std::string Acl = MakeAcl();
	Check(!::setxattr(Path.c_str(), "system.posix_acl_default", Acl.data(), Acl.size(), 0), "default ACL setup failed");
	// 終了
	return;
}

/**
 * 公開直前のアクセス ACL 変更再現関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 * @throws std::runtime_error アクセス ACL を設定出来ない場合
 * @throws std::bad_alloc 外部表現の領域を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
static void ChangeAclAtPublish() {
	// 公開時の ACL の変更
	const std::string Acl = MakeAcl();
	Check(!::setxattr(HookTarget.c_str(), "system.posix_acl_access", Acl.data(), Acl.size(), 0), "access ACL update failed");
	// 終了
	return;
}

/**
 * 公開直前の Linux のフラグ変更再現関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 * @throws std::runtime_error フラグを変更出来ない場合
 */
static void ChangeFlagsAtPublish() {
	// テストケースのファイルの記述子の取得
	const int Descriptor = ::open(HookTarget.c_str(), O_RDONLY | O_CLOEXEC);
	Check(Descriptor > -1, "cannot open publication flag fixture");
	int Flags = 0;
	const bool IsRead = !::ioctl(Descriptor, FS_IOC_GETFLAGS, &Flags);
	Flags ^= FS_NODUMP_FL;
	const bool HasChanged = IsRead && !::ioctl(Descriptor, FS_IOC_SETFLAGS, &Flags);
	Check(!::close(Descriptor) && HasChanged, "publication flag update failed");
	// 終了
	return;
}

#endif

/**
 * 一時名の探索関数
 * 保存先ディレクトリーの項目数 N に対し O(N)
 * @return 保存先と同じディレクトリーに在るフォーマッターの一時名
 * @throws std::runtime_error 一時ファイルの名前が見付からない場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::filesystem::filesystem_error 項目の列挙に失敗した場合
 */
static Filesystem::path FindTemp() {
	// 保存先と同じディレクトリーに在る一時名の探索
	for(const Filesystem::directory_entry &Entry : Filesystem::directory_iterator(HookTarget.parent_path())) {
		// 一時名の返戻
		if(const std::string Name = Entry.path().filename().string(); Name.starts_with(".shavefmt-") && Name.ends_with(".tmp")) {
			return Entry.path();
		}
	}
	// 一時名探索失敗の送出
	throw std::runtime_error("temporary publication name not found");
}

/**
 * 公開直前の一時名差替再現関数
 * 保存先ディレクトリーの項目数 N に対し O(N)
 * @param IsOversized 上限超過の一時実体へ差し替える場合は true
 * @param ForeignContent 差替後の外部実体の本文
 * @throws std::runtime_error 公開前の一時ファイルの名前が見付からない場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
static void ReplaceTemp(const bool IsOversized, const std::string &ForeignContent) {
	// 整形済実体の退避と外部実体への差替及び必要時の寸法拡張
	const Filesystem::path Temp = FindTemp();
	Replace(Temp, HookHeld);
	Save(Temp, ForeignContent);
	if(IsOversized) Filesystem::resize_file(Temp, MaxInputBytes + 1);
	// 終了
	return;
}

/**
 * 公開直前の一時名差替再現関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 */
static void ReplaceTempAtPublish() {
	// 通常寸法の外部実体への交換
	ReplaceTemp(false, "foreign temporary content");
	// 終了
	return;
}

/**
 * 公開直前の同寸法一時名差替再現関数
 * 保存先ディレクトリーの項目数 N に対し O(N)
 * @throws std::runtime_error 公開前の一時名が見付からない場合
 * @throws std::filesystem::filesystem_error 一時実体の移動に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
static void ReplaceSameSizeTempAtPublish() {
	// 候補と同じ寸法の別実体への交換
	ReplaceTemp(false, "foreign result!!");
	// 終了
	return;
}

/**
 * 公開直前の上限超過一時名差替再現関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 */
static void ReplaceOversizedTempAtPublish() {
	// 上限超過の外部実体への交換
	ReplaceTemp(true, "");
	// 終了
	return;
}

#if !defined(_WIN32)

/**
 * 復旧直後の一時名差替再現関数
 * 保存先ディレクトリーの項目数 N に対し O(N)
 * @throws std::runtime_error 一時名の探索又はテストケースの保存に失敗した場合
 * @throws std::filesystem::filesystem_error 実体の移動に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
static void ReplaceTempDuringRecovery() {
	// 復旧直後の一時名差替再現
	ReplaceTemp(false, "recovery temporary external");
	// 終了
	return;
}

/**
 * 公開直後の対象名の削除再現関数
 * O(1)
 * @throws std::filesystem::filesystem_error 対象名を削除出来ない場合
 */
static void RemoveTargetAtPublish() {
	// 公開直後の対象名の外部の削除
	Filesystem::remove(HookTarget);
	// 終了
	return;
}

/**
 * 公開直後の退避名の削除再現関数
 * 保存先ディレクトリーの項目数 N に対し O(N)
 * @throws std::runtime_error 一時名が見付からない場合
 * @throws std::filesystem::filesystem_error 一時名を削除出来ない場合
 */
static void RemoveTempAtPublish() {
	// 公開直後の退避名の外部の削除
	Filesystem::remove(FindTemp());
	// 終了
	return;
}

/**
 * 公開直後の対象名と退避名の差替再現関数
 * 保存先ディレクトリーの項目数 N に対し O(N)
 * @throws std::runtime_error 一時名の探索又はテストケースの保存に失敗した場合
 * @throws std::filesystem::filesystem_error 実体の移動に失敗した場合
 */
static void ReplaceTargetAndTempAtPublish() {
	// 公開直後の両名の外部の差替
	ReplaceTargetAtPublish();
	ReplaceTemp(false, "external temporary after publication");
	// 終了
	return;
}

/**
 * 公開直後の対象名から退避名への移動再現関数
 * 保存先ディレクトリーの項目数 N に対し O(N)
 * @throws std::runtime_error 一時名が見付からない場合
 * @throws std::filesystem::filesystem_error 実体の移動に失敗した場合
 */
static void MoveTargetToTempAtPublish() {
	// 公開直後の対象名の退避名への外部の改名
	Replace(HookTarget, FindTemp());
	// 終了
	return;
}

/**
 * 属性競合と復旧直前の一時名の再競合の予約関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 * @throws std::runtime_error 属性を変更出来ない場合
 */
static void ChangeAttributeAndScheduleTempConflict() {
	// 属性競合と復旧直前の一時名の再競合の予約
	ChangeAttributeAtPublish();
	FileIO::SetTestHook(ReplaceTempDuringRecovery);
	// 終了
	return;
}

/**
 * 初回交換の後で復旧直後の一時名の再競合を予約する関数
 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
 */
static void ScheduleTempConflictAfterRecovery() {
	// 復旧直後の一時名の競合の予約
	// 初回交換の後で復旧直後の一時名の再競合を予約する
	FileIO::SetAfterTestHook(ReplaceTempDuringRecovery);
	// 終了
	return;
}

#endif

/**
 * 競合時に保全された一時リソースの除去関数
 * 保存先ディレクトリーの項目数 N に対し O(N)
 * @param Path 対象ファイル
 * @param Expected 保全された内容
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 */
static void RemovePreservedFiles(const Filesystem::path &Path, const std::string &Expected) {
	// 保全リソースの探索・検査・除去数
	size_t Removed = 0;
	for(const Filesystem::directory_entry &Entry : Filesystem::directory_iterator(Path.parent_path())) {
		if(!Entry.path().filename().string().starts_with(".shavefmt-")) continue;
		Check(Load(Entry.path()) == Expected, "preserved file bytes differ");
		Check(Filesystem::remove(Entry.path()), "preserved file cleanup failed");
		++Removed;
	}
	// 個数に依る保全リソースの欠落・重複検出
	Check(Removed == 1, "preserved file count differs");
	// 終了
	return;
}

/**
 * 確認付の復旧後の一時リソースの不在検査関数
 * 保存先ディレクトリーの項目数 N に対し O(N)
 * @param Path 対象ファイル
 * @throws std::runtime_error フォーマッターの一時リソースが残って居る場合
 * @throws std::filesystem::filesystem_error 項目の列挙に失敗した場合
 * @throws std::bad_alloc 項目の名前の領域を確保出来ない場合
 */
static void CheckNoPreservedFiles(const Filesystem::path &Path) {
	// 他のテストケースへ残留の持ち越さず，此の復旧の直後に確認
	for(const Filesystem::directory_entry &Entry : Filesystem::directory_iterator(Path.parent_path())) {
		Check(!Entry.path().filename().string().starts_with(".shavefmt-"), "confirmed recovery left a temporary file");
	}
	// 終了
	return;
}

/**
 * 通知の行の取得関数
 * 通知の行の長さ L に対し O(L)
 * @param Item 書戻が積んだ通知
 * @return 対象を `file` とした通知の行（改行を含む）
 * @throws std::runtime_error 書出先の一時ストリームを作れないか読めない場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
static std::string GetNoticeText(const FileIO::Notice &Item) {
	// 一時ストリームへの書出と読戻
	std::FILE *const Stream = FileIO::OpenTemporaryStream();
	Check(Stream, "notice stream could not be opened");
	FileIO::PrintNotice("file", Item.Path, Item.Kind, Item.Code, Stream);
	std::string Text;
	bool IsRead = !std::fflush(Stream) && !std::fseek(Stream, 0, SEEK_SET);
	for(int Char; IsRead && (Char = std::fgetc(Stream)) != EOF;) Text.push_back(static_cast<char>(Char));
	IsRead = IsRead && !std::ferror(Stream);
	std::fclose(Stream);
	Check(IsRead, "notice stream could not be read");
	// 通知の行の返戻
	return Text;
}

/**
 * 再競合で残した名前と通知の行の検査関数
 * 残した物の内容とパスの総長 B に対し O(B)
 * @param Kept 書戻が積んだ通知
 * @param Content 残した物の内容（空なら何も残さない事を確かめる）
 * @param IsOldContent 古い内容を残した場合は true，別の編集なら false
 * @throws std::runtime_error 残した物又は通知の行が期待と異なる場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
static void CheckKeptName(const std::vector<FileIO::Notice> &Kept, const std::string &Content, const bool IsOldContent) {
	if(Content.empty()) {
		Check(Kept.empty(), "conflict kept an unexpected name");
		// 何も残さない事を確かめた場合の返戻
		return;
	}
	Check(Kept.size() == 1, "conflict kept name count differs");
	const std::string &Name = Kept.front().Path;
	Check(FileIO::PathOf(Name).filename().string().starts_with(".shavefmt-"), "conflict kept a name the formatter does not own");
	Check(Load(FileIO::PathOf(Name)) == Content, "conflict kept name bytes differ");
	Check(
		Kept.front().Kind == (IsOldContent ? FileIO::NoticeKind::OldContent : FileIO::NoticeKind::ConcurrentChange),
		"conflict kept content kind differs"
	);
	// 整形仕様 11.3 の通知のテキストとの照合
	const std::string Expected = IsOldContent ?
	"[notice] file: the write conflicted with a concurrent change and the old content was not restored; " + Name +
	" keeps the old content; move " + Name +
	" to the file if the file is missing; otherwise compare them and keep the right content\n" :
	"[notice] file: the write conflicted with a concurrent change; " + Name + " keeps the concurrent change; move " + Name +
	" to the file if the file is missing; otherwise compare them and keep the right content\n";
	Check(GetNoticeText(Kept.front()) == Expected, "conflict notice text differs");
	// 終了
	return;
}

/**
 * 上限超過で保全された一時リソースの除去関数
 * 保存先ディレクトリーの項目数 N に対し O(N)
 * @param Path 対象ファイル
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 */
static void RemoveOversizedPreservedFile(const Filesystem::path &Path) {
	// 上限超過リソースの探索・検査・除去数
	size_t Removed = 0;
	for(const Filesystem::directory_entry &Entry : Filesystem::directory_iterator(Path.parent_path())) {
		if(!Entry.path().filename().string().starts_with(".shavefmt-")) continue;
		Check(Filesystem::file_size(Entry.path()) == MaxInputBytes + 1, "oversized preserved file size differs");
		Check(Filesystem::remove(Entry.path()), "oversized preserved file cleanup failed");
		++Removed;
	}
	// 単一保全の確認
	Check(Removed == 1, "oversized preserved file count differs");
	// 終了
	return;
}

/**
 * 外部保存後の競合検査関数
 * 原本と候補の総長 B，パス長 P に対し O(B + P)
 * @param Path 保存先
 * @param Original 読込時の内容
 * @param Updated 外部保存の内容
 * @param IsRestoreTime 元の更新日時に戻す場合は true
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::filesystem::filesystem_error パスの変換又は対象の列挙に失敗した場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::runtime_error 呼出先の検査又は入出力が失敗した場合
 * @throws std::system_error ファイルの属性又は状態の照会に失敗する場合
 */
static void CheckConflict(
	const Filesystem::path &Path,
	const std::string &Original,
	const std::string &Updated,
	const bool IsRestoreTime
) {
	// 読込時の実体と状態の記録
	Save(Path, Original);
	const Filesystem::file_time_type OriginalTime = Filesystem::last_write_time(Path);
	const FileIO File(Path.string());
	std::string Src;
	Check(File.IsFileReadSuccessful(Src), "read before external save failed");
	// 外部保存と必要時の更新日時復元に依る競合生成
	Save(Path, Updated);
	if(IsRestoreTime) Filesystem::last_write_time(Path, OriginalTime);
	// 古い整形結果の拒否と外部保存内容の保全の個別確認
	Check(!File.IsFileWriteSuccessful("stale result"), "external save was overwritten");
	Check(Load(Path) == Updated, "external bytes changed");
	// 再読込後の新しいスナップショットへの更新と通常保存への復帰
	Check(File.IsFileReadSuccessful(Src) && File.IsFileWriteSuccessful("fresh result"), "reread after conflict did not recover");
	Check(Load(Path) == "fresh result", "fresh save bytes differ");
	// 終了
	return;
}

#if defined(__linux__)

/**
 * Linux の付帯情報を保てない書戻の拒否の検査関数
 * テストケース長 B に対し O(B)
 * @param Path 通常ファイルのテストケース
 * @throws std::runtime_error nodump が失われるか，原文が書き換わる場合
 * @throws std::bad_alloc 読込又はパスの領域を確保出来ない場合
 * @throws std::filesystem::filesystem_error パスを操作出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::system_error ファイルの属性又は状態の照会に失敗する場合
 */
static void CheckLinuxFlags(const Filesystem::path &Path) {
	// Linux の付帯情報を保てない書戻の拒否の検査
	Save(Path, "original flags");
	int Descriptor = ::open(Path.c_str(), O_RDONLY | O_CLOEXEC);
	Check(Descriptor > -1, "cannot open flag fixture");
	// テストケースのファイルのフラグの復旧
	struct FlagGuard {
		bool HasChanged = false;
		int Descriptor;
		int Original = 0; // 設定前に取得した inode のフラグ

		/**
		 * 付けたフラグを戻し記述子を閉じるデストラクター
		 * テストケースのテキストとパスの総長 B，列挙するファイル数 F に対し O(B + F)
		 */
		~FlagGuard() {
			// 付けたフラグを戻し記述子を閉じるデストラクター
			if(HasChanged) ::ioctl(Descriptor, FS_IOC_SETFLAGS, &Original);
			::close(Descriptor);
			// 終了
			return;
		}
	} Guard { .Descriptor = Descriptor };
	if(::ioctl(Descriptor, FS_IOC_GETFLAGS, &Guard.Original)) {
		Check(errno == ENOTTY || errno == EOPNOTSUPP, "cannot read inode flags");
		std::puts("Linux inode flag fixture skipped: filesystem has no inode flags");
		// フラグを持たないファイルシステムのテストケースの終了
		return;
	}
	int Flags = Guard.Original | FS_NODUMP_FL;
	if(::ioctl(Descriptor, FS_IOC_SETFLAGS, &Flags)) {
		Check(errno == ENOTTY || errno == EOPNOTSUPP, "cannot set nodump fixture");
		std::puts("Linux inode flag fixture skipped: filesystem cannot set inode flags");
		// フラグを変更出来ないファイルシステムのテストケースの終了
		return;
	}
	Guard.HasChanged = true;
	const FileIO File(Path.string());
	std::string Src;
	Check(File.IsFileReadSuccessful(Src), "nodump file was not readable");
	std::error_code Error;
	Check(File.IsFileWriteSuccessful("formatted flags", nullptr, &Error), "nodump replacement was rejected");
	Check(!Error && Load(Path) == "formatted flags", "flag preservation changed content or reason");
	const int Published = ::open(Path.c_str(), O_RDONLY | O_CLOEXEC);
	Check(Published > -1, "cannot open published flag fixture");
	Check(!::ioctl(Published, FS_IOC_GETFLAGS, &Flags) && Flags & FS_NODUMP_FL, "replacement cleared nodump");
	const int PublishedOriginal = Flags & ~FS_NODUMP_FL | Guard.Original & FS_NODUMP_FL;
	Check(!::ioctl(Published, FS_IOC_SETFLAGS, &PublishedOriginal), "cannot restore published fixture flags");
	Check(!::ioctl(Descriptor, FS_IOC_SETFLAGS, &Guard.Original), "cannot restore fixture flags");
	Check(!::close(Descriptor), "cannot close replaced fixture handle");
	Descriptor = Published;
	Guard.Descriptor = Published;
	Guard.Original = PublishedOriginal;
	Guard.HasChanged = false;
	// 交換出来るフラグの公開直前更新は，交換後の照合から復旧する
	Save(Path, "original flags");
	const FileIO RecoverableFile(Path.string());
	Check(RecoverableFile.IsFileReadSuccessful(Src), "read before publication flag conflict failed");
	HookTarget = Path;
	FileIO::SetTestHook(ChangeFlagsAtPublish);
	Guard.HasChanged = true;
	Check(!RecoverableFile.IsFileWriteSuccessful("formatted flags", nullptr, &Error), "publication flag conflict succeeded");
	Check(!Error && Load(Path) == "original flags", "flag recovery changed original or reason");
	Check(
		!::ioctl(Descriptor, FS_IOC_GETFLAGS, &Flags) && Flags == (Guard.Original ^ FS_NODUMP_FL),
		"flag recovery lost external flags"
	);
	CheckNoPreservedFiles(Path);
	Check(!::ioctl(Descriptor, FS_IOC_SETFLAGS, &Guard.Original), "cannot restore recovered fixture flags");
	Guard.HasChanged = false;
	// 終了
	return;
}

#endif

/**
 * 列挙した実体の保持と，収集後の終端・親の差替の検査関数
 * 固定したエントリー数に対し O(1)
 * @throws std::bad_alloc パス又はエントリーの領域を確保出来ない場合
 * @throws std::filesystem::filesystem_error テスト用のパスを操作出来ない場合
 * @throws std::length_error パス又はエントリーの上限を超える場合
 * @throws std::runtime_error 別の実体を列挙するか，通常の対象を読めない場合
 * @throws std::system_error パスを変換出来ない場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckDirectoryCollection() {
	// 此の検査だけの中立な名前のディレクトリーと通常ファイルの準備
	const TestDir Dir;
	const Filesystem::path Root = Dir.Path / "alpha", Branch = Root / "Box", Moved = Dir.Path / "held";
	Check(Filesystem::create_directories(Branch), "scan fixture creation failed");
	Save(Root / "alpha.cpp", "int Count;\n");
	Save(Branch / "count.cpp", "int Count;\n");
	std::vector<FileIdentity> Expected;
	#if defined(_WIN32)
	// 終端を列挙する前から，保持した親成分の差替を拒否
	{
		const FileIO Input(Branch.string());
		std::error_code Error;
		Filesystem::rename(Root, Moved, Error);
		Check(static_cast<bool>(Error), "directory ancestor was not locked before scanning");
	}
	#endif
	{
		FileIO Input(Root.string());
		std::vector<FileIO::DirectoryEntry> Entries;
		std::vector<FileIdentity> Identity;
		Check(Input.IsDirectoryReadSuccessful(Entries, Identity), "ordinary directory scan failed");
		Check(Entries.size() == 2 && !Identity.empty(), "directory entries or ancestry were lost");
		for(const FileIO::DirectoryEntry &Entry : Entries) {
			Check(!Entry.Error, "ordinary directory entry was rejected");
			if(Entry.Path.filename() == "Box") {
				Check(Filesystem::is_directory(Entry.Status), "directory kind was lost");
				Expected = Identity;
				Expected.push_back(Entry.Identity);
				FileIO Child(Input, Entry, Expected);
				std::vector<FileIO::DirectoryEntry> Children;
				std::vector<FileIdentity> ChildIdentity;
				Check(Child.IsDirectoryReadSuccessful(Children, ChildIdentity), "fixed parent could not open its child");
				Check(ChildIdentity == Expected && Children.size() == 1, "fixed parent changed its child identity");
				#if defined(_WIN32)
				// 子の列挙が完了しても，子の所有者が生存する間は終端の改名を拒否
				std::error_code Error;
				Filesystem::rename(Branch, Moved, Error);
				Check(static_cast<bool>(Error), "child directory scan released its deletion lock");
				#endif
			} else {
				Check(Entry.Path.filename() == "alpha.cpp" && Filesystem::is_regular_file(Entry.Status), "file kind or name changed");
				std::vector<FileIdentity> FileIdentities = Identity;
				FileIdentities.push_back(Entry.Identity);
				const FileIO File(Entry.Path.string(), FileIdentities);
				std::string Src;
				Check(File.IsFileReadSuccessful(Src) && Src == "int Count;\n", "collected file could not be read");
			}
		}
		Check(!Expected.empty(), "child identity was not recorded");
		#if !defined(_WIN32)
		// 走査親の改名後も，新しい同名の親を列挙せず固定済の実体から子を開く
		Filesystem::rename(Root, Moved);
		Check(Filesystem::create_directories(Branch), "foreign scan ancestry creation failed");
		Save(Branch / "alpha.cpp", "int Alpha;\n");
		for(const FileIO::DirectoryEntry &Entry : Entries) if(Entry.Path.filename() == "Box") {
			FileIO Child(Input, Entry, Expected);
			std::vector<FileIO::DirectoryEntry> Children;
			std::vector<FileIdentity> ChildIdentity;
			Check(Child.IsDirectoryReadSuccessful(Children, ChildIdentity), "renamed fixed parent could not open its child");
			Check(Children.size() == 1 && Children.front().Path.filename() == "count.cpp", "foreign parent was enumerated");
		}
		Check(Filesystem::remove_all(Root) == 3, "foreign scan ancestry cleanup failed");
		Filesystem::rename(Moved, Root);
		#endif
		#if defined(_WIN32)
		// 列挙後も走査フレームが生存する間は終端を差し替えれない
		std::error_code Error;
		Filesystem::rename(Root, Moved, Error);
		Check(static_cast<bool>(Error), "directory scan released its deletion lock");
		#endif
	}
	#if defined(_WIN32)
	// 識別 API が非対応の子も，収集したフレームが生存する間は差し替えれない
	{
		FileIO::SetUnsupportedIdentity(true);
		FileIO Input(Root.string());
		std::vector<FileIO::DirectoryEntry> Entries;
		std::vector<FileIdentity> Identity;
		Check(Input.IsDirectoryReadSuccessful(Entries, Identity), "unknown identity prevented a safe directory scan");
		FileIO::SetUnsupportedIdentity(false);
		std::error_code Error;
		Filesystem::rename(Branch, Moved, Error);
		Check(static_cast<bool>(Error), "unknown child identity was released before descent");
	}
	#endif
	// 選択を１度だけ適用し，対象外の枝を実体の収集へ渡さない
	{
		FileIO Input(Root.string());
		std::vector<FileIO::DirectoryEntry> Entries;
		std::vector<FileIdentity> Identity;
		size_t Seen = 0;
		// 通常ファイルだけを選択する述語
		const auto ShouldCollect = [&Seen](const FileIO::DirectoryEntry &Entry) -> bool {
			++Seen;
			// 指定した通常ファイルかの返戻
			return Entry.Path.filename() == "alpha.cpp";
		};
		Check(Input.IsDirectoryReadSuccessful(Entries, Identity, ShouldCollect), "filtered directory scan failed");
		Check(
			Seen == 2 && Entries.size() == 1 && Entries.front().Path.filename() == "alpha.cpp",
			"directory selector was repeated or ignored"
		);
	}
	// 記録した親と終端が一致する通常の子の列挙
	{
		FileIO Input(Branch.string(), Expected);
		std::vector<FileIO::DirectoryEntry> Entries;
		std::vector<FileIdentity> Identity;
		Check(Input.IsDirectoryReadSuccessful(Entries, Identity), "unchanged child directory was rejected");
		Check(
			Identity == Expected && Entries.size() == 1 && Entries.front().Path.filename() == "count.cpp",
			"child scan changed its ancestry"
		);
	}
	// 収集済の子の名前に別の通常ディレクトリーが現れた場合の拒否
	Filesystem::rename(Branch, Moved);
	Check(Filesystem::create_directory(Branch), "replacement directory creation failed");
	Save(Branch / "count.cpp", "int Alpha;\n");
	{
		FileIO Input(Branch.string(), Expected);
		std::vector<FileIO::DirectoryEntry> Entries;
		std::vector<FileIdentity> Identity;
		Check(!Input.IsDirectoryReadSuccessful(Entries, Identity), "replacement directory was enumerated");
		Check(Entries.empty() && Identity.empty(), "replacement directory leaked entries");
		Check(Input.GetReadError() == std::errc::state_not_recoverable, "directory replacement lost its cause");
	}
	Check(Filesystem::remove_all(Branch) == 2, "replacement directory cleanup failed");
	Filesystem::rename(Moved, Branch);
	// 収集した親成分の差替も，子の列挙前に拒否
	Filesystem::rename(Root, Moved);
	Check(Filesystem::create_directories(Branch), "replacement ancestry creation failed");
	{
		FileIO Input(Branch.string(), Expected);
		std::vector<FileIO::DirectoryEntry> Entries;
		std::vector<FileIdentity> Identity;
		Check(!Input.IsDirectoryReadSuccessful(Entries, Identity) && Entries.empty(), "replacement ancestor was enumerated");
		Check(Input.GetReadError() == std::errc::state_not_recoverable, "ancestor replacement lost its cause");
	}
	#if !defined(_WIN32)
	// 親を固定した後に終端がリンクへ替わっても，行先の内容を列挙しない
	{
		FileIO Input(Branch.string());
		Check(Filesystem::remove(Branch), "empty branch cleanup failed");
		Filesystem::create_directory_symlink(Moved / "Box", Branch);
		std::vector<FileIO::DirectoryEntry> Entries;
		std::vector<FileIdentity> Identity;
		Check(!Input.IsDirectoryReadSuccessful(Entries, Identity) && Entries.empty(), "directory symlink was enumerated");
	}
	#endif
	// 終了
	return;
}

/**
 * ファイル保存の回帰検査関数
 * 呼び出す処理・検査の総費用 Q に対し O(Q)
 * @return 全検査成功時は０，失敗時は１
 */
int main() {
	// 全検査の例外境界
	try {
		// パス・診断・差分本文で同じ不可視の制御符号を除き，通常の文字と異体字セレクターを保持する
		for(const bool IsBody : { false, true }) {
			Check(FileIO::ForDisplay("a\uFFF9\uFFFA\uFFFBb", IsBody) == "a???b", "annotation controls reached display");
			Check(FileIO::ForDisplay("日本語\uFFFC\uFFFD", IsBody) == "日本語\uFFFC\uFFFD", "visible text changed in display");
		}
		Check(FileIO::ForDisplay("a\uFE0F", true) == "a\uFE0F", "a body variation selector was removed");
		CheckDirectoryCollection();
		// 全テストケースを隔離する一時領域
		const TestDir Dir;
		// 全パスでの保存先再利用に依る読込状態の消費・再取得検査
		const Filesystem::path Path = Dir.Path / "source.cpp", Replacement = Dir.Path / "replacement.cpp";
		#if defined(__linux__)
		CheckLinuxFlags(Path);
		#endif
		{
			const FileIO Missing((Dir.Path / "missing.cpp").string());
			std::string Src;
			Check(!Missing.IsFileReadSuccessful(Src), "missing file was reported as read");
			Check(Missing.GetReadError() == std::errc::no_such_file_or_directory, "read failure lost its native cause");
		}
		#if defined(_WIN32)
		{
			// 長いパスの読込と保存の検査
			// レジストリー設定を前提にせず，長いパスの読込・公開・後始末を通す
			FileIO::SetUnsupportedIdentity(true);
			{
				Save(Path, "readonly original");
				const FileIO Readonly(FileIO::GetPathText(Path));
				std::string Text;
				Check(Readonly.GetNormalizedPath().has_value(), "unsupported identity prevented path normalization");
				Check(
					!Readonly.GetPathIdentity().empty() && Readonly.GetReadError() == std::errc::operation_not_supported,
					"unknown identity was not marked"
				);
				Check(Readonly.IsFileReadSuccessful(Text) && Text == "readonly original", "unsupported identity prevented read");
				std::error_code Error;
				Check(!Readonly.IsFileWriteSuccessful("replacement", nullptr, &Error), "unsupported identity allowed write");
				Check(Error.value() == ERROR_NOT_SUPPORTED && Load(Path) == "readonly original", "identity rejection changed original");
				CheckNoPreservedFiles(Path);
			}
			FileIO::SetUnsupportedIdentity(false);
			const Filesystem::path InvalidName(std::wstring(1, static_cast<wchar_t>(0XD800)) + L".cpp");
			Check(FileIO::GetPathDisplay(InvalidName) == "\\uD800.cpp", "unpaired surrogate display was ambiguous");
			Filesystem::path Deep = Dir.Path;
			for(size_t Idx = 0; Idx < 4; ++Idx) Deep /= std::string(80, 'x');
			Check(Filesystem::create_directories(FileIO::GetNativePath(Deep)), "long directory could not be created");
			const Filesystem::path LongFile = Deep / "source.cpp";
			Save(FileIO::GetNativePath(LongFile), "long original");
			{
				const FileIO File(FileIO::GetPathText(LongFile));
				std::string Src;
				Check(File.IsFileReadSuccessful(Src) && Src == "long original", "long file could not be read");
				Check(File.IsFileWriteSuccessful("long formatted"), "long file could not be published");
				Check(Load(FileIO::GetNativePath(LongFile)) == "long formatted", "long file publication lost bytes");
			}
			size_t Found = 0;
			for(
				const Filesystem::directory_entry &Entry :
				Filesystem::recursive_directory_iterator(FileIO::GetNativePath(Dir.Path, true))
			) if(Entry.path() == FileIO::GetNativePath(LongFile, true)) ++Found;
			Check(Found == 1, "short scan root could not enumerate long descendants");
			Check(Filesystem::remove(FileIO::GetNativePath(LongFile)), "long file cleanup failed");
			while(Deep != Dir.Path) {
				Check(Filesystem::remove(FileIO::GetNativePath(Deep)), "long directory cleanup failed");
				Deep = Deep.parent_path();
			}
		}
		{
			// システムの通知末尾を，表示用の疑問符へ変える前に除く
			const std::string Text = FileIO::GetNativeErrorText(std::error_code(ERROR_ACCESS_DENIED, std::system_category()));
			Check(!Text.empty() && Text.back() != '?' && Text.back() != ' ', "native error kept its trailing line break or space");
		}
		{
			// ファイル識別子の上位ビットの照合
			// 下位６４ビットが同じでも，上位６４ビットの異なる実体を拒む
			Save(Path, "identity original");
			std::vector<FileIdentity> Identity = FileIO(Path.string()).GetPathIdentity();
			Check(!Identity.empty(), "full identity could not be collected");
			Identity.back()[2] ^= 1;
			const FileIO File(Path.string(), Identity);
			std::string Src;
			Check(!File.IsFileReadSuccessful(Src), "different high file identity was accepted");
			Check(Load(Path) == "identity original", "identity rejection changed the original");
		}
		{
			// 共有違反時の保存の拒否の検査
			// 読込後の共有違反を，競合の固定文で隠さず書込失敗理由へ渡す
			Save(Path, "locked original");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before sharing conflict failed");
			const HANDLE Locked = CreateFileW(Path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
			Check(Locked != INVALID_HANDLE_VALUE, "sharing lock could not be acquired");
			std::error_code Error;
			const bool IsWritten = File.IsFileWriteSuccessful("unpublished candidate", nullptr, &Error), IsClosed = CloseHandle(Locked);
			Check(!IsWritten && IsClosed, "sharing conflict was overwritten or leaked a handle");
			Check(Error == std::error_code(ERROR_SHARING_VIOLATION, std::system_category()), "write failure lost its native cause");
			Check(Load(Path) == "locked original", "sharing failure changed original bytes");
		}
		#endif
		{
			// 収集した対象名を別の実体へ交換してから読む場合の拒否
			Save(Path, "collected original");
			const std::vector<FileIdentity> Identity = FileIO(Path.string()).GetPathIdentity();
			Check(!Identity.empty(), "collection identity was not recorded");
			Filesystem::rename(Path, Replacement);
			Save(Path, "replacement after collection");
			const FileIO Collected(Path.string(), Identity);
			std::string Src;
			Check(!Collected.IsFileReadSuccessful(Src), "replacement after collection was read");
			Check(Collected.GetReadError() == std::errc::state_not_recoverable, "collection replacement lost its cause");
			Check(Load(Path) == "replacement after collection", "collection replacement was modified");
			Check(Filesystem::remove(Replacement), "collected original cleanup failed");
		}
		{
			// 親の改名と同名の新しい親の作成の，収集時の親の実体と照合
			const Filesystem::path Parent = Dir.Path / "collected", Moved = Dir.Path / "moved";
			Check(Filesystem::create_directory(Parent), "collection parent creation failed");
			const Filesystem::path Child = Parent / "child.cpp", MovedChild = Moved / "child.cpp";
			Save(Child, "original in collected parent");
			const std::vector<FileIdentity> Identity = FileIO(Child.string()).GetPathIdentity();
			Filesystem::rename(Parent, Moved);
			Check(Filesystem::create_directory(Parent), "replacement parent creation failed");
			Save(Child, "foreign parent content");
			{
				// Windows の親の保持も検査の終了で解除する
				const FileIO Collected(Child.string(), Identity);
				std::string Src;
				Check(!Collected.IsFileReadSuccessful(Src), "replacement parent was followed");
			}
			Check(Load(Child) == "foreign parent content", "replacement parent content changed");
			Check(Load(MovedChild) == "original in collected parent", "moved parent content changed");
			// 検査した２つの実体と空にした親だけを此のテストケース内で除く
			Check(
				Filesystem::remove(Child) && Filesystem::remove(Parent) && Filesystem::remove(MovedChild) && Filesystem::remove(Moved),
				"parent replacement fixture cleanup failed"
			);
		}
		{
			// 本文の大きさと状態の共有の検査
			// 原文を読まずに確かめた状態は，本文を取得する時の更新状態と照合する
			Save(Path, "inspected source");
			const FileIO Collected(Path.string());
			const std::optional<FileIO::InputInspection> Inspection = Collected.InspectInput();
			Check(Inspection && Inspection->Bytes == 16, "inspection bytes differ");
			const FileIO Accepted(Path.string(), Collected.GetPathIdentity(), Inspection);
			std::string Src;
			Check(Accepted.IsFileReadSuccessful(Src, false) && Src == "inspected source", "accepted bytes were not shared");
			Save(Path, "changed after inspection");
			const FileIO Changed(Path.string(), Collected.GetPathIdentity(), Inspection);
			Check(!Changed.IsFileReadSuccessful(Src), "changed inspected bytes were accepted");
		}
		{
			// 別名を持つ原文の大きさと状態の検査
			// 別名毎に確かめた同じ実体の状態で，同じ原文を読む
			Save(Path, "linked inspection");
			std::vector<Filesystem::path> Aliases;
			for(size_t Idx = 0; Idx < 16; ++Idx) {
				const Filesystem::path Alias = Dir.Path / ("inspected-alias-" + std::to_string(Idx) + ".cpp");
				Filesystem::create_hard_link(Path, Alias);
				Aliases.push_back(Alias);
			}
			const FileIO First(Path.string());
			const std::optional<FileIO::InputInspection> Inspection = First.InspectInput();
			Check(Inspection && Inspection->Bytes == 17, "linked inspection has the wrong source size");
			for(const Filesystem::path &Alias : Aliases) {
				const FileIO Collected(Alias.string());
				Check(Collected.GetIdentity() == First.GetIdentity(), "hard-link identity changed between aliases");
				const std::optional<FileIO::InputInspection> Shared = Collected.InspectInput();
				Check(Shared && Shared->Metadata == Inspection->Metadata, "an alias changed the inspected state");
				const FileIO Accepted(Alias.string(), Collected.GetPathIdentity(), Shared);
				std::string Src;
				Check(Accepted.IsFileReadSuccessful(Src, false) && Src == "linked inspection", "an alias lost the shared source");
			}
			// 別名の削除に依る状態の失効の検査
			// 別名の削除で実体の状態が変われば，前の状態で原文を読まない
			Check(Filesystem::remove(Aliases.front()), "linked inspection cleanup failed");
			for(size_t Idx = 1; Idx < Aliases.size(); ++Idx) {
				const FileIO Collected(Aliases[Idx].string());
				const FileIO Changed(Aliases[Idx].string(), Collected.GetPathIdentity(), Inspection);
				std::string Src;
				Check(!Changed.IsFileReadSuccessful(Src, false), "changed source reused an old inspection");
			}
			for(size_t Idx = 1; Idx < Aliases.size(); ++Idx) Check(Filesystem::remove(Aliases[Idx]), "linked inspection cleanup failed");
		}
		// 空入力・分割読込境界・NUL・BOM・CRLF の通常経路（読込は原本のバイト列を其の儘返し，BOM はフォーマッターの入力の正規化が除く）
		// 空入力から境界跨を経て BOM 付入力へ進め，同じ保存先の読込状態を順に確かめる
		// 零バイト入力と読込失敗の区別
		// 内部読込ブロックの境界越の NUL
		// 先頭の BOM と CRLF
		const std::string ReadCases[] = { "", std::string(65537, '\0'), "\xEF\xBB\xBF\xEF\xBB\xBF" "line\r\n" };
		for(const std::string &Original : ReadCases) {
			// 各テストケースを同じパスへ新規保存し，前のテストケースの状態を残さない
			Save(Path, Original);
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "normal read failed");
			Check(Src == Original, "raw read contract failed");
			// 読込と同じ原本の書戻に依る無変更時の生バイト保持
			Check(File.IsFileWriteSuccessful(Original), "normal write failed");
			Check(Load(Path) == Original, "normal write changed bytes");
			// 成功した保存の読込権の消費と二重公開の拒否
			Check(!File.IsFileWriteSuccessful("stale result"), "consumed read was reused");
			Check(Load(Path) == Original, "consumed read changed bytes");
			// 明示的な再読込に依る次の保存権取得検査
			Check(File.IsFileReadSuccessful(Src) && File.IsFileWriteSuccessful(Original), "reread after save failed");
		}
		{
			// 整形で増えた出力を除く入力上限の読込保護限定
			Save(Path, "large output source");
			const FileIO File(Path.string());
			std::string Src;
			// 入力上限を越える出力
			const std::string LargeResult(MaxInputBytes + 1, 'x');
			Check(File.IsFileReadSuccessful(Src), "read before large output failed");
			// 上限を１バイト越える出力の公開境界検査
			Check(File.IsFileWriteSuccessful(LargeResult), "large permitted output save failed");
			Check(Load(Path) == LargeResult, "large permitted output bytes differ");
			Check(!File.IsFileReadSuccessful(Src), "oversized input was read");
			Check(File.GetReadError() == std::errc::file_too_large, "oversized input lost its exact cause");
			const std::optional<FileIO::InputInspection> Oversized = File.InspectInput();
			Check(Oversized && Oversized->Bytes == MaxInputBytes + 1, "oversized preflight lost its classification");
		}
		// 空への外部切詰を含む通常更新の競合検出
		CheckConflict(Path, "original", "", false);
		// 更新日時復元後の内容差に依る競合検出
		CheckConflict(Path, "original", "external", true);
		// BOM 除去後に本文が一致する原本バイト差の検出
		CheckConflict(Path, "\xEF\xBB\xBF" "original", "original", false);
		// 比較ブロック境界より後だけが異なる外部更新の検出
		CheckConflict(Path, std::string(65536, 'x') + "a", std::string(65536, 'x') + "b", true); // 内部比較ブロックの境界
		{
			// 公開直前の実体交換の検査
			// 公開直前に保存先の実体を交換し，古い結果の上書を拒ませる
			Save(Path, "original");
			Save(Replacement, "external at publication");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before publication conflict failed");
			HookTarget = Path;
			HookReplacement = Replacement;
			// 一時リソース準備後且つ公開前への外部差替の注入
			FileIO::SetTestHook(ReplaceTargetAtPublish);
			// 無関係なシステムエラーの受取先
			std::error_code WriteError;
			Check(!File.IsFileWriteSuccessful("stale result", nullptr, &WriteError), "publication conflict was overwritten");
			Check(!WriteError, "publication conflict reported an unrelated system error");
			Check(Load(Path) == "external at publication", "verified recovery did not restore external bytes");
			// 実体を確認した競合原本を元へ戻し，候補を製品側で除く
			CheckNoPreservedFiles(Path);
		}
		for(const bool HasExternalSave : { false, true }) {
			// 公開後の確保失敗からの復旧の検査
			// 公開後の確保失敗でも，確認した候補だけを戻し，別の保存と退避原本を保持する
			Save(Path, "allocation original");
			Save(Replacement, "allocation external");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before published allocation failure failed");
			HookTarget = Path;
			HookReplacement = Replacement;
			FileIO::SetAfterTestHook(HasExternalSave ? ReplaceTargetAndFailPublishedAllocation : FailPublishedAllocation);
			std::error_code WriteError;
			std::vector<FileIO::Notice> Kept;
			const FileIO::NoticeGuard Notices(Kept);
			Check(!File.IsFileWriteSuccessful("allocation formatted", nullptr, &WriteError), "published allocation failure succeeded");
			Check(WriteError == std::errc::not_enough_memory, "published allocation failure lost its cause");
			// 対象名を差し替えた場合だけ，古い内容を残した名前を返す
			CheckKeptName(Kept, HasExternalSave ? "allocation original" : "", true);
			Check(
				Load(Path) == (HasExternalSave ? "allocation external" : "allocation original"),
				"published allocation failure changed confirmed public bytes"
			);
			if(HasExternalSave) RemovePreservedFiles(Path, "allocation original");
			else {
				CheckNoPreservedFiles(Path);
				Check(Filesystem::remove(Replacement), "allocation external fixture cleanup failed");
			}
		}
		{
			// 公開後の全ての確保が失敗しても，再競合で残した古い内容の名前を false と共に返す
			Save(Path, "exhausted original");
			Save(Replacement, "exhausted external");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before exhausted allocation race failed");
			HookTarget = Path;
			HookReplacement = Replacement;
			FileIO::SetAfterTestHook(ReplaceTargetAndFailAllocations);
			std::error_code WriteError;
			std::vector<FileIO::Notice> Kept;
			const FileIO::NoticeGuard Notices(Kept);
			bool IsWritten = true;
			try {
				IsWritten = File.IsFileWriteSuccessful("exhausted formatted", nullptr, &WriteError);
			} catch(...) {
				ShouldFailAllocation = false;
				throw;
			}
			ShouldFailAllocation = false;
			Check(!IsWritten, "exhausted allocation race succeeded");
			Check(WriteError == std::errc::not_enough_memory, "exhausted allocation race lost its cause");
			Check(Load(Path) == "exhausted external", "exhausted allocation race changed the target");
			CheckKeptName(Kept, "exhausted original", true);
			RemovePreservedFiles(Path, "exhausted original");
		}
		// 以下の付帯属性と名前交換の競合注入は POSIX に限定
		#if !defined(_WIN32)
		{
			// 公開待一時名の外部実体への交換に依る名前再利用の検出
			Save(Path, "original");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before temporary replacement failed");
			HookTarget = Path;
			HookHeld = Dir.Path / "held-result.tmp";
			// 公開直前の同名交換
			FileIO::SetTestHook(ReplaceTempAtPublish);
			std::error_code WriteError;
			Check(!File.IsFileWriteSuccessful("formatted result", nullptr, &WriteError), "foreign temporary file was published");
			Check(!WriteError, "temporary replacement conflict reported an unrelated system error");
			Check(Load(Path) == "original", "temporary replacement changed original");
			// 元の一時実体に残る整形結果の識別検査
			Check(Load(HookHeld) == "formatted result", "prepared output identity changed");
			Check(Filesystem::remove(HookHeld), "held result cleanup failed");
			RemovePreservedFiles(Path, "foreign temporary content");
		}
		{
			// 後始末の通知は作業の完了順に依らず対象毎の受け先へ積まれ，標準エラーへ直に出ずに収集順で出せる（整形仕様 10.3）
			const std::array<Filesystem::path, 2> Dirs { Dir.Path / "notice-first", Dir.Path / "notice-second" };
			std::array<std::vector<FileIO::Notice>, 2> Notices;
			std::array<std::string, 2> Names;
			// 書戻の間の標準エラーの一時ファイルへの付替
			std::fflush(stderr);
			std::FILE *const Captured = std::tmpfile();
			Check(Captured, "stderr capture could not be opened");
			const int SavedStderr = ::dup(STDERR_FILENO);
			if(SavedStderr < 0 || ::dup2(::fileno(Captured), STDERR_FILENO) < 0) {
				if(SavedStderr > -1) ::close(SavedStderr);
				std::fclose(Captured);
				Check(false, "stderr capture could not be installed");
			}
			try {
				// 収集順と逆の完了順での，一時名を外部の実体へ差し替えた書戻
				for(size_t Order = 0; Order < Dirs.size(); ++Order) {
					const size_t Idx = Dirs.size() - 1 - Order;
					Check(Filesystem::create_directory(Dirs[Idx]), "notice order fixture directory creation failed");
					const Filesystem::path Source = Dirs[Idx] / "source.cpp";
					Save(Source, "notice order original");
					const FileIO::NoticeGuard Guard(Notices[Idx]);
					const FileIO File(Source.string());
					std::string Src;
					Check(File.IsFileReadSuccessful(Src), "read before notice order write failed");
					HookTarget = Source;
					HookHeld = Dirs[Idx] / "held.tmp";
					FileIO::SetTestHook(ReplaceTempAtPublish);
					Check(!File.IsFileWriteSuccessful("notice order formatted"), "notice order foreign temporary file was published");
					Names[Idx] = FileIO::ForDisplay(FileIO::GetPathText(FindTemp()));
				}
			} catch(...) {
				std::fflush(stderr);
				::dup2(SavedStderr, STDERR_FILENO);
				::close(SavedStderr);
				std::fclose(Captured);
				throw;
			}
			std::fflush(stderr);
			const bool IsRestored = ::dup2(SavedStderr, STDERR_FILENO) > -1;
			::close(SavedStderr);
			const bool IsEmpty = !std::fseek(Captured, 0, SEEK_END) && !std::ftell(Captured);
			std::fclose(Captured);
			Check(IsRestored, "stderr capture could not be removed");
			Check(IsEmpty, "cleanup notice was written to stderr by the writing thread");
			// 収集順に出した通知の行と，手で書いた期待の照合
			std::string Printed, Expected;
			for(size_t Idx = 0; Idx < Dirs.size(); ++Idx) {
				for(const FileIO::Notice &Item : Notices[Idx]) Printed += GetNoticeText(Item);
				Expected += "[notice] " + Names[Idx] + ": temporary file left behind\n";
			}
			Check(Printed == Expected, "cleanup notices differ from the collection order");
			for(const Filesystem::path &NoticeDir : Dirs) {
				Check(Load(NoticeDir / "held.tmp") == "notice order formatted", "notice order prepared output identity changed");
				Check(Filesystem::remove(NoticeDir / "held.tmp"), "notice order held result cleanup failed");
				RemovePreservedFiles(NoticeDir / "source.cpp", "foreign temporary content");
				Check(Load(NoticeDir / "source.cpp") == "notice order original", "notice order original changed");
				Check(Filesystem::remove(NoticeDir / "source.cpp") && Filesystem::remove(NoticeDir), "notice order fixture cleanup failed");
			}
		}
		{
			// リソースを開く時に確保した枠だけで，全ての解放の失敗と再競合の通知を，公開後の確保の失敗の下でも対象毎に積み，確保せずに収集順で出す
			const std::array<Filesystem::path, 2> Dirs { Dir.Path / "reserved-first", Dir.Path / "reserved-second" };
			std::array<std::vector<FileIO::Notice>, 2> Notices;
			std::FILE *const Printed = std::tmpfile();
			Check(Printed, "reserved notice stream could not be opened");
			try {
				// 収集順と逆の完了順での，事前検査・読込・書戻の１件の作業
				for(size_t Order = 0; Order < Dirs.size(); ++Order) {
					const size_t Idx = Dirs.size() - 1 - Order;
					Check(Filesystem::create_directory(Dirs[Idx]), "reserved notice fixture directory creation failed");
					const Filesystem::path Source = Dirs[Idx] / "source.cpp";
					Save(Source, "reserved original");
					Save(Replacement, "reserved external");
					const FileIO::NoticeGuard Guard(Notices[Idx]);
					FileIO::SetReleaseFailure(true);
					{
						const FileIO Inspected(Source.string());
						Check(Inspected.InspectInput().has_value(), "reserved notice inspection failed");
					}
					{
						const FileIO File(Source.string());
						std::string Src;
						Check(File.IsFileReadSuccessful(Src), "read before reserved notice write failed");
						HookTarget = Source;
						HookReplacement = Replacement;
						FileIO::SetAfterTestHook(ReplaceTargetAndFailAllocations);
						Check(!File.IsFileWriteSuccessful("reserved formatted"), "reserved notice race succeeded");
					}
					ShouldFailAllocation = false;
					FileIO::SetReleaseFailure(false);
				}
				// 報告の例外の経路と同じく，確保を全て失敗させた儘で収集順に書き出す
				ShouldFailAllocation = true;
				for(size_t Idx = 0; Idx < Dirs.size(); ++Idx) for(const FileIO::Notice &Item : Notices[Idx]) {
					FileIO::PrintNotice("file", Item.Path, Item.Kind, Item.Code, Printed);
				}
				ShouldFailAllocation = false;
			} catch(...) {
				ShouldFailAllocation = false;
				FileIO::SetReleaseFailure(false);
				std::fclose(Printed);
				throw;
			}
			// 書き出した行と，種別毎に手で書いた期待の照合
			std::string Text;
			bool IsRead = !std::fflush(Printed) && !std::fseek(Printed, 0, SEEK_SET);
			for(int Char; IsRead && (Char = std::fgetc(Printed)) != EOF;) Text.push_back(static_cast<char>(Char));
			IsRead = IsRead && !std::ferror(Printed);
			std::fclose(Printed);
			Check(IsRead, "reserved notice stream could not be read");
			std::string Expected;
			for(size_t Idx = 0; Idx < Dirs.size(); ++Idx) {
				size_t Conflicts = 0, Releases = 0;
				for(const FileIO::Notice &Item : Notices[Idx]) {
					if(Item.Kind == FileIO::NoticeKind::OldContent) {
						++Conflicts;
						Check(FileIO::PathOf(Item.Path).parent_path() == Dirs[Idx], "reserved conflict notice belongs to another target");
						Expected += "[notice] file: the write conflicted with a concurrent change and the old content was not restored; " + Item.Path +
						" keeps the old content; move " + Item.Path +
						" to the file if the file is missing; otherwise compare them and keep the right content\n";
					} else {
						++Releases;
						Check(
							Item.Kind == FileIO::NoticeKind::DescriptorCloseFailed && Item.Path.empty() && Item.Code == EIO,
							"reserved notice kind differs"
						);
						Expected += "[notice] failed to close file descriptor (errno " + std::to_string(EIO) + ")\n";
					}
				}
				Check(Conflicts == 1 && Releases, "reserved notice count differs");
			}
			Check(Text == Expected, "reserved notices differ from the collection order");
			for(const Filesystem::path &NoticeDir : Dirs) {
				Check(Load(NoticeDir / "source.cpp") == "reserved external", "reserved notice race changed the external save");
				RemovePreservedFiles(NoticeDir / "source.cpp", "reserved original");
				Check(Filesystem::remove(NoticeDir / "source.cpp") && Filesystem::remove(NoticeDir), "reserved notice fixture cleanup failed");
			}
		}
		{
			// リソースを持つ間だけ解放の通知の枠を持ち，通知の無い対象は受け先の登録を解く時に枠の領域を返す
			Save(Path, "returned original");
			std::vector<FileIO::Notice> Returned;
			{
				const FileIO::NoticeGuard Guard(Returned);
				const FileIO File(Path.string());
				Check(Returned.empty() && Returned.capacity(), "release notice slot was not reserved while a resource was held");
				std::string Src;
				Check(File.IsFileReadSuccessful(Src) && File.IsFileWriteSuccessful("returned formatted"), "notice slot return write failed");
				Check(Returned.empty(), "successful work produced a notice");
			}
			Check(!Returned.capacity(), "release notice slots were kept after the work");
			Check(Load(Path) == "returned formatted", "notice slot return write changed the bytes");
		}
		{
			// 寸法だけでは区別出来ない一時名の別実体への交換
			Save(Path, "original");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before same-size temporary replacement failed");
			HookTarget = Path;
			HookHeld = Dir.Path / "held-same-size-result.tmp";
			FileIO::SetTestHook(ReplaceSameSizeTempAtPublish);
			std::error_code WriteError;
			Check(!File.IsFileWriteSuccessful("formatted result", nullptr, &WriteError), "same-size foreign temporary file was published");
			Check(!WriteError, "same-size temporary replacement reported an unrelated system error");
			Check(Load(Path) == "original", "same-size temporary replacement changed original");
			Check(Load(HookHeld) == "formatted result", "same-size prepared output identity changed");
			Check(Filesystem::remove(HookHeld), "same-size held result cleanup failed");
			RemovePreservedFiles(Path, "foreign result!!");
		}
		{
			// 入力上限を越える差替後一時実体の公開前検査
			Save(Path, "original");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before oversized temporary replacement failed");
			HookTarget = Path;
			HookHeld = Dir.Path / "held-oversized-result.tmp";
			// 上限超過実体への交換
			FileIO::SetTestHook(ReplaceOversizedTempAtPublish);
			Check(!File.IsFileWriteSuccessful("oversized formatted"), "oversized foreign temporary file was published");
			Check(Load(Path) == "original", "oversized temporary replacement changed original");
			Check(Load(HookHeld) == "oversized formatted", "oversized prepared output identity changed");
			Check(Filesystem::remove(HookHeld), "oversized held result cleanup failed");
			// 大きな外部実体を切り詰めない保全の寸法検査
			RemoveOversizedPreservedFile(Path);
		}
		{
			// 公開成功直後の外部保存の保全の検査
			// 公開成功直後の外部保存を再現し，利用者の新しい実体を差し戻さない
			Save(Path, "original before later save");
			Save(Replacement, "later external save");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before post-publication conflict failed");
			HookTarget = Path;
			HookReplacement = Replacement;
			// 公開後照合の直前への外部差替の注入
			FileIO::SetAfterTestHook(ReplaceTargetAtPublish);
			std::error_code WriteError;
			std::vector<FileIO::Notice> Kept;
			const FileIO::NoticeGuard Notices(Kept);
			Check(!File.IsFileWriteSuccessful("formatted before later save", nullptr, &WriteError), "post-publication conflict succeeded");
			Check(!WriteError, "post-publication conflict reported an unrelated system error");
			Check(Load(Path) == "later external save", "later external save was overwritten");
			CheckKeptName(Kept, "original before later save", true);
			// 公開前の原本が別名に保全され，復旧可能である事を探す
			bool IsPreserved = false;
			for(const Filesystem::directory_entry &Entry : Filesystem::directory_iterator(Dir.Path)) {
				if(Entry.path() == Path || Entry.path() == Replacement || Load(Entry.path()) != "original before later save") continue;
				// 原本の別名保全を確認
				IsPreserved = true;
				Check(Filesystem::remove(Entry.path()), "post-publication backup cleanup failed");
			}
			Check(IsPreserved, "original backup was not preserved");
		}
		{
			// 読込上限を超える外部保存の保全の検査
			// 公開後の外部保存が読込上限を超えても其の名前を奪わない
			Save(Path, "original before oversized save");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before oversized post-publication save failed");
			HookTarget = Path;
			HookReplacement = Replacement;
			FileIO::SetAfterTestHook(ReplaceOversizedTargetAtPublish);
			std::error_code WriteError;
			std::vector<FileIO::Notice> Kept;
			const FileIO::NoticeGuard Notices(Kept);
			Check(
				!File.IsFileWriteSuccessful("formatted before oversized save", nullptr, &WriteError),
				"oversized external save succeeded"
			);
			CheckKeptName(Kept, "original before oversized save", true);
			Check(!WriteError, "oversized external save reported an unrelated system error");
			Check(Filesystem::file_size(Path) == MaxInputBytes + 1, "oversized external save was displaced");
			Check(Load(Path).starts_with("external after publication"), "oversized external save bytes changed");
			RemovePreservedFiles(Path, "original before oversized save");
		}
		{
			// 本文・日時一致時の拡張属性更新の外部変更扱
			Save(Path, "attribute original");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before attribute conflict failed");
			HookTarget = Path;
			// 公開直前の属性更新
			FileIO::SetTestHook(ChangeAttributeAtPublish);
			Check(!File.IsFileWriteSuccessful("attribute formatted"), "attribute conflict succeeded");
			Check(Load(Path) == "attribute original", "attribute conflict changed bytes");
			Check(
				LoadAttribute(Path, "user.shavefmt-test") == std::string(AttributeVal, sizeof(AttributeVal)),
				"attribute conflict lost latest value"
			);
			// 復旧で退避した候補の製品側の後始末の検査
			CheckNoPreservedFiles(Path);
		}
		{
			// 最後の照合の後に更新された本文を元の公開名へ戻す
			Save(Path, "body original");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before body publication conflict failed");
			HookTarget = Path;
			FileIO::SetTestHook(ChangeBytesAtPublish);
			std::error_code WriteError;
			std::vector<FileIO::Notice> Kept;
			const FileIO::NoticeGuard Notices(Kept);
			Check(!File.IsFileWriteSuccessful("body formatted", nullptr, &WriteError), "body publication conflict succeeded");
			Check(!WriteError && Load(Path) == "changed body", "body recovery lost the external edit");
			// 確かめて元へ戻した競合は再競合ではない
			CheckKeptName(Kept, "", false);
			CheckNoPreservedFiles(Path);
		}
		{
			// 本文の変えない日時更新も同じ復旧経路で保持
			Save(Path, "timestamp original");
			const Filesystem::file_time_type ChangedTime = Filesystem::last_write_time(Path) - std::chrono::seconds(2);
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before timestamp publication conflict failed");
			HookTarget = Path;
			FileIO::SetTestHook(ChangeTimestampAtPublish);
			std::error_code WriteError;
			Check(!File.IsFileWriteSuccessful("timestamp formatted", nullptr, &WriteError), "timestamp publication conflict succeeded");
			Check(!WriteError && Load(Path) == "timestamp original", "timestamp recovery changed original");
			Check(Filesystem::last_write_time(Path) == ChangedTime, "timestamp recovery lost external timestamp");
			CheckNoPreservedFiles(Path);
		}
		#if defined(__APPLE__)
		{
			// 交換を妨げないフラグの更新を，原本の実体と共に戻す
			Save(Path, "flags original");
			struct stat Metadata {};
			Check(!::stat(Path.c_str(), &Metadata), "flag fixture read failed");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before flag publication conflict failed");
			HookTarget = Path;
			FileIO::SetTestHook(ChangeFlagsAtPublish);
			std::error_code WriteError;
			Check(!File.IsFileWriteSuccessful("flags formatted", nullptr, &WriteError), "flag publication conflict succeeded");
			Check(!WriteError && Load(Path) == "flags original", "flag recovery changed original or reason");
			struct stat Recovered {};
			Check(
				!::stat(Path.c_str(), &Recovered) && Recovered.st_flags == (Metadata.st_flags ^ UF_NODUMP),
				"flag recovery lost external flags"
			);
			CheckNoPreservedFiles(Path);
			Check(!::chflags(Path.c_str(), Metadata.st_flags), "flag fixture cleanup failed");
		}
		#endif
		constexpr bool IsRecoveryPhases[] = { false, true };
		for(const bool IsAfterRecovery : IsRecoveryPhases) {
			// 復旧直前と直後に第３の実体を注入し，再交換で上書きしない事を確かめる
			// 前のテストケースの拡張属性を継承しない新規実体の生成
			Check(Filesystem::remove(Path), "recovery fixture reset failed");
			Save(Path, "recovery original");
			Save(Replacement, "recovery external");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before recovery race failed");
			HookTarget = Path;
			HookReplacement = Replacement;
			HookHeld = Dir.Path / "held-recovery.tmp";
			if(IsAfterRecovery) {
				FileIO::SetTestHook(ChangeAttributeAtPublish);
				FileIO::SetAfterTestHook(ScheduleConflictAfterRecovery);
			} else FileIO::SetTestHook(ChangeAttributeAndScheduleRecoveryConflict);
			std::error_code WriteError;
			std::vector<FileIO::Notice> Kept;
			const FileIO::NoticeGuard Notices(Kept);
			Check(!File.IsFileWriteSuccessful("recovery formatted", nullptr, &WriteError), "recovery race succeeded");
			Check(!WriteError, "recovery race reported an unrelated system error");
			// 再交換の前の差替は別の編集を退避名に残し，再交換の後の差替は自身の名前に何も残さない
			CheckKeptName(Kept, IsAfterRecovery ? "" : "recovery external", false);
			Check(Load(Path) == (IsAfterRecovery ? "recovery external" : "recovery original"), "recovery race changed public bytes");
			Check(Load(HookHeld) == (IsAfterRecovery ? "recovery original" : "recovery formatted"), "recovery race lost held bytes");
			const Filesystem::path OriginalPath = IsAfterRecovery ? HookHeld : Path;
			Check(
				LoadAttribute(OriginalPath, "user.shavefmt-test") == std::string(AttributeVal, sizeof(AttributeVal)),
				"recovery race lost original attributes"
			);
			// 自身の候補は製品が除き，別実体だけテストケースが後始末する
			if(IsAfterRecovery) CheckNoPreservedFiles(Path);
			else RemovePreservedFiles(Path, "recovery external");
			Check(Filesystem::remove(HookHeld), "recovery held fixture cleanup failed");
		}
		for(const bool IsAfterRecovery : IsRecoveryPhases) {
			// 復旧時の退避名の差替の検査
			// 復旧直前と直後の退避名の差替で，候補と原本と外部実体の保全を確かめる
			Check(Filesystem::remove(Path), "temporary recovery fixture reset failed");
			Save(Path, "temporary recovery original");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before temporary recovery race failed");
			HookTarget = Path;
			HookHeld = Dir.Path / "held-temporary-recovery.tmp";
			if(IsAfterRecovery) {
				FileIO::SetTestHook(ChangeAttributeAtPublish);
				FileIO::SetAfterTestHook(ScheduleTempConflictAfterRecovery);
			} else FileIO::SetTestHook(ChangeAttributeAndScheduleTempConflict);
			std::error_code WriteError;
			std::vector<FileIO::Notice> Kept;
			const FileIO::NoticeGuard Notices(Kept);
			Check(!File.IsFileWriteSuccessful("temporary recovery formatted", nullptr, &WriteError), "temporary recovery race succeeded");
			Check(!WriteError, "temporary recovery race reported an unrelated system error");
			// 再交換の後の退避名の差替だけ，別の編集を退避名に残す
			CheckKeptName(Kept, IsAfterRecovery ? "recovery temporary external" : "", false);
			Check(
				Load(Path) == (IsAfterRecovery ? "temporary recovery original" : "recovery temporary external"),
				"temporary recovery race changed public bytes"
			);
			Check(
				Load(HookHeld) == (IsAfterRecovery ? "temporary recovery formatted" : "temporary recovery original"),
				"temporary recovery race lost held bytes"
			);
			const Filesystem::path OriginalPath = IsAfterRecovery ? Path : HookHeld;
			Check(
				LoadAttribute(OriginalPath, "user.shavefmt-test") == std::string(AttributeVal, sizeof(AttributeVal)),
				"temporary recovery race lost original attributes"
			);
			if(IsAfterRecovery) RemovePreservedFiles(Path, "recovery temporary external");
			else CheckNoPreservedFiles(Path);
			Check(Filesystem::remove(HookHeld), "temporary recovery held fixture cleanup failed");
		}
		{
			// 公開直後に対象名が消えた再競合で，古い内容を退避名に残して返す
			Save(Path, "removed target original");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before target removal race failed");
			HookTarget = Path;
			FileIO::SetAfterTestHook(RemoveTargetAtPublish);
			std::vector<FileIO::Notice> Kept;
			const FileIO::NoticeGuard Notices(Kept);
			Check(!File.IsFileWriteSuccessful("removed target formatted"), "target removal race succeeded");
			Check(!Filesystem::exists(Path), "target removal race recreated the target");
			CheckKeptName(Kept, "removed target original", true);
			RemovePreservedFiles(Path, "removed target original");
		}
		{
			// 公開直後に退避名が消えた再競合は，残す物が無く候補を対象名に置いた儘とする
			Save(Path, "removed temporary original");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before temporary removal race failed");
			HookTarget = Path;
			FileIO::SetAfterTestHook(RemoveTempAtPublish);
			std::vector<FileIO::Notice> Kept;
			const FileIO::NoticeGuard Notices(Kept);
			Check(!File.IsFileWriteSuccessful("removed temporary formatted"), "temporary removal race succeeded");
			Check(Load(Path) == "removed temporary formatted", "temporary removal race changed the target");
			CheckKeptName(Kept, "", false);
			CheckNoPreservedFiles(Path);
		}
		{
			// 公開直後に対象名と退避名の両方が差し替わった再競合で，退避名の別の編集を残して返す
			Save(Path, "both names original");
			Save(Replacement, "both names external");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before both names race failed");
			HookTarget = Path;
			HookReplacement = Replacement;
			HookHeld = Dir.Path / "held-both-names.tmp";
			FileIO::SetAfterTestHook(ReplaceTargetAndTempAtPublish);
			std::vector<FileIO::Notice> Kept;
			const FileIO::NoticeGuard Notices(Kept);
			Check(!File.IsFileWriteSuccessful("both names formatted"), "both names race succeeded");
			Check(Load(Path) == "both names external", "both names race changed the target");
			Check(Load(HookHeld) == "both names original", "both names race lost the moved original");
			CheckKeptName(Kept, "external temporary after publication", false);
			RemovePreservedFiles(Path, "external temporary after publication");
			Check(Filesystem::remove(HookHeld), "both names held fixture cleanup failed");
		}
		{
			// 公開直後に退避名が差し替わった再競合で，差し替わった実体を対象名へ戻さずに退避名へ残して返す
			Save(Path, "replaced temporary original");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before temporary replacement race failed");
			HookTarget = Path;
			HookHeld = Dir.Path / "held-replaced-temporary.tmp";
			FileIO::SetAfterTestHook(ReplaceTempAtPublish);
			std::vector<FileIO::Notice> Kept;
			const FileIO::NoticeGuard Notices(Kept);
			Check(!File.IsFileWriteSuccessful("replaced temporary formatted"), "temporary replacement race succeeded");
			Check(Load(Path) == "replaced temporary formatted", "temporary replacement race restored a foreign file");
			Check(Load(HookHeld) == "replaced temporary original", "temporary replacement race lost the moved original");
			CheckKeptName(Kept, "foreign temporary content", false);
			RemovePreservedFiles(Path, "foreign temporary content");
			Check(Filesystem::remove(HookHeld), "replaced temporary held fixture cleanup failed");
		}
		{
			// 公開直後に対象名が退避名へ改名された再競合で，退避名に在る自身の候補を消す
			Save(Path, "renamed target original");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before target rename race failed");
			HookTarget = Path;
			FileIO::SetAfterTestHook(MoveTargetToTempAtPublish);
			std::vector<FileIO::Notice> Kept;
			const FileIO::NoticeGuard Notices(Kept);
			Check(!File.IsFileWriteSuccessful("renamed target formatted"), "target rename race succeeded");
			Check(!Filesystem::exists(Path), "target rename race recreated the target");
			CheckKeptName(Kept, "", false);
			CheckNoPreservedFiles(Path);
		}
		#if defined(__linux__)
		{
			// 既定 ACL の新規実体への継承と既存値保全の個別検査
			const Filesystem::path AclDir = Dir.Path / "acl", AclPath = AclDir / "source.cpp";
			Check(Filesystem::create_directory(AclDir), "ACL fixture directory creation failed");
			Save(AclPath, "ACL original");
			SetDefaultAcl(AclDir);
			// 探査用ファイルでの既定 ACL の継承確認
			const Filesystem::path Probe = AclDir / "probe";
			Save(Probe, "probe");
			Check(::getxattr(Probe.c_str(), "system.posix_acl_access", nullptr, 0) > -1, "default ACL was not inherited");
			const std::string ProbeAcl = LoadAttribute(Probe, "system.posix_acl_access");
			// 通常保存後の既存アクセス制御表の値保持
			const FileIO ProbeFile(Probe.string());
			std::string ProbeSrc;
			Check(
				ProbeFile.IsFileReadSuccessful(ProbeSrc) && ProbeFile.IsFileWriteSuccessful("formatted probe"),
				"existing ACL save failed"
			);
			Check(LoadAttribute(Probe, "system.posix_acl_access") == ProbeAcl, "existing ACL value was not preserved");
			Check(Filesystem::remove(Probe), "ACL probe cleanup failed");
			// 差替保存の新実体への親の既定 ACL 漏出検査
			const FileIO File(AclPath.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src) && File.IsFileWriteSuccessful("ACL formatted"), "default ACL save failed");
			errno = 0;
			Check(
				::getxattr(AclPath.c_str(), "system.posix_acl_access", nullptr, 0) < 0 && errno == ENODATA,
				"inherited ACL leaked to output"
			);
			// 最後の照合の後に付いた ACL も原本の実体と共に戻す
			const FileIO ConflictingFile(AclPath.string());
			Check(ConflictingFile.IsFileReadSuccessful(Src), "read before ACL publication conflict failed");
			HookTarget = AclPath;
			FileIO::SetTestHook(ChangeAclAtPublish);
			std::error_code WriteError;
			Check(!ConflictingFile.IsFileWriteSuccessful("ACL rejected", nullptr, &WriteError), "ACL publication conflict succeeded");
			Check(!WriteError && Load(AclPath) == "ACL formatted", "ACL recovery changed original or reason");
			Check(LoadAttribute(AclPath, "system.posix_acl_access") == MakeAcl(), "ACL recovery lost external access control");
			CheckNoPreservedFiles(AclPath);
			Check(Filesystem::remove(AclPath) && Filesystem::remove(AclDir), "ACL fixture cleanup failed");
		}
		#endif
		{
			// 読込後の更新日時の変更の検査
			// 本文が同じでも読込後の更新日時変更を競合として拒む
			Save(Path, "original");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before metadata change failed");
			Filesystem::last_write_time(Path, Filesystem::last_write_time(Path) - std::chrono::seconds(2)); // 更新日時を戻す秒数
			Check(!File.IsFileWriteSuccessful("stale result"), "metadata change was ignored");
			Check(Load(Path) == "original", "metadata change allowed overwrite");
		}
		{
			// 同内容・同日時の差替に於ける実体識別に依る検出
			Save(Path, "original");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before replacement failed");
			Save(Replacement, "original");
			Filesystem::last_write_time(Replacement, Filesystem::last_write_time(Path));
			// 内容と日時の比較を通過する保存先実体交換の競合生成
			Replace(Replacement, Path);
			Check(!File.IsFileWriteSuccessful("stale result"), "replacement was overwritten");
			Check(Load(Path) == "original", "replacement bytes changed");
		}
		{
			// 古い保存権に依る読込後削除・同名再作成の上書拒否
			Save(Path, "original");
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "read before removal failed");
			Check(Filesystem::remove(Path), "fixture removal failed");
			Check(!File.IsFileWriteSuccessful("stale result") && !Filesystem::exists(Path), "deleted file was resurrected");
			// 削除後に別の利用者が作った同名実体の新規実体としての保護
			Save(Path, "external");
			Check(!File.IsFileWriteSuccessful("stale result"), "recreated file was overwritten");
			Check(Load(Path) == "external", "recreated bytes changed");
		}
		{
			// 再読込失敗時の旧スナップショットの破棄
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src), "initial read failed");
			Check(Filesystem::remove(Path), "fixture removal failed");
			Check(!File.IsFileReadSuccessful(Src), "failed read succeeded");
			Save(Path, "external");
			Check(!File.IsFileWriteSuccessful("stale result"), "failed read retained old snapshot");
			Check(Load(Path) == "external", "failed read allowed overwrite");
		}
		{
			// 先行する読込が無い保存の拒否の検査
			// 対応する読込が無い保存要求は現在の実体へ触れず拒む
			const FileIO File(Path.string());
			const std::string Before = Load(Path);
			Check(!File.IsFileWriteSuccessful("direct save"), "save without a matching read succeeded");
			Check(Load(Path) == Before, "save without a read changed bytes");
		}
		{
			// 読込無の不存在パスに対する新規作成の拒否
			Check(Filesystem::remove(Path), "fixture removal failed");
			const FileIO File(Path.string());
			Check(!File.IsFileWriteSuccessful("new file") && !Filesystem::exists(Path), "save without an existing read created a file");
			Save(Path, "new file");
		}
		{
			// ハードリンク先への差替保存に依る別名の旧実体残留通知
			const Filesystem::path Alias = Dir.Path / "hard-link.cpp";
			Save(Path, "linked original");
			Filesystem::create_hard_link(Path, Alias);
			const FileIO File(Path.string());
			std::string Src;
			bool IsHardLinkBroken = false;
			Check(
				File.IsFileReadSuccessful(Src) && File.IsFileWriteSuccessful("linked formatted", &IsHardLinkBroken),
				"hard-link save failed"
			);
			Check(IsHardLinkBroken && Load(Path) == "linked formatted" && Load(Alias) == "linked original", "hard-link notice failed");
			Check(Filesystem::remove(Alias), "hard-link cleanup failed");
		}
		{
			// 特殊権限を含む全モードビットの差替後実体への移行
			Save(Path, "mode original");
			Check(!::chmod(Path.c_str(), 01700), "special mode setup failed"); // 特殊権限付のテストケースモード
			const FileIO File(Path.string());
			std::string Src;
			Check(File.IsFileReadSuccessful(Src) && File.IsFileWriteSuccessful("mode formatted"), "special mode save failed");
			struct stat Info {};
			// 全モードビットの比較
			Check(!::stat(Path.c_str(), &Info) && (Info.st_mode & 07777) == 01700, "special mode was not preserved");
		}
		{
			// 最終ファイルのリンクは辿らず，読書きとも失敗させて実体を書き換えない
			// 相対リンクに依る保存先ディレクトリー基準解決時の拒否確認
			const Filesystem::path Link = Dir.Path / "alias.cpp";
			Filesystem::create_symlink(Path.filename(), Link);
			Save(Path, "link target");
			const FileIO Linked(Link.string());
			std::string Src;
			Check(!Linked.IsFileReadSuccessful(Src) && !Linked.IsFileWriteSuccessful("stale result"), "symlink was followed");
			Check(Filesystem::is_symlink(Link) && Load(Path) == "link target", "symlink target was changed");
			Check(Filesystem::remove(Link), "symlink cleanup failed");
		}
		#endif
		// テスト領域の自動削除前に於ける一時ファイル・控えの残留検出
		for(const Filesystem::directory_entry &Entry : Filesystem::directory_iterator(Dir.Path)) {
			Check(Entry.path() == Path, "unexpected temporary file remains");
		}
		// 最後の原本の明示削除とテスト領域の空状態検査
		Check(Filesystem::remove(Path) && Filesystem::is_empty(Dir.Path), "fixture cleanup failed");
		std::puts("FileIO normal saves and external update preservation passed");
	} catch(const std::exception &E) {
		std::fprintf(stderr, "FileIO verification failed: %s\n", E.what());
		// 検査失敗の返戻
		return 1;
	}
	// 全検査成功の返戻
	return 0;
}
