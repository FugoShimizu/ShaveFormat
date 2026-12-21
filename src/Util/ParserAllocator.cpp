#include "ParserAllocator.hpp"
#include "FormatLimitExceeded.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <string_view>
#include <thread>

#if defined(_WIN32)

#include <windows.h>

#else

#include <unistd.h>

#endif

// 非常終了のスレッドローカル状態
thread_local size_t ParserAllocator::WriteDepth = 0;
thread_local std::string_view ParserAllocator::DisplayName;
std::atomic_flag ParserAllocator::WasInterrupted = ATOMIC_FLAG_INIT;
// 非常終了の選出と公開中の書戻の完了監視（非常経路ではロックを使わない）
std::atomic<bool> ParserAllocator::HasFailed(false);
std::atomic<size_t> ParserAllocator::ActiveWrites(0);
CompletionCounts<std::atomic<size_t>> ParserAllocator::Completed;
size_t ParserAllocator::ReadFailures = 0;
size_t ParserAllocator::TotalFiles = 0;
size_t ParserAllocator::ExcludedByName = 0;
size_t ParserAllocator::UnusableNamedPaths = 0;
size_t ParserAllocator::UnfollowedLinks = 0;
bool ParserAllocator::ShouldCheck = false;
bool ParserAllocator::ShouldWrite = false;
bool ParserAllocator::ShouldShowDiff = false;
std::string_view ParserAllocator::StdinText;

static_assert(std::atomic<bool>::is_always_lock_free && std::atomic<size_t>::is_always_lock_free);

namespace {
	// パーサーの作業領域から切り出す領域とブロックの大きさ
	constexpr size_t BlockHeaderBytes = sizeof(uint64_t); // 領域の前に置く区分と区間の番号（０は libc の領域）
	constexpr size_t BlockClassCount = 32; // 作業領域で再使用する領域の大きさの区分の数（見出を含めて 16 バイト毎）
	constexpr size_t LargestBlockBytes = BlockClassCount << 4; // 作業領域から切り出す最大の領域（見出を含む）
	constexpr size_t FirstChunkBytes = 0X10000; // 区間の最初のブロックの大きさ (64 KiB)
	constexpr size_t LargestChunkBytes = 0X400000; // ブロックの大きさの上限 (4 MiB)
	constexpr uint64_t LargeBlockClass = 0XFF; // 区間の中で libc から確保した領域の区分

	// 作業領域のブロックの先頭に置く連結（領域の先頭を 16 バイト境界に揃える大きさ）
	struct alignas(16) BatchChunk {
		BatchChunk *Next; // 先に確保したブロック
	};

	// 区間の中で libc から確保した領域の前に置く連結と見出（見出は利用部分の直前に置く）
	struct alignas(16) LargeBlock {
		LargeBlock *Prev; // 後に確保した領域
		LargeBlock *Next; // 先に確保した領域
		size_t Size; // 利用部分のバイト数
		uint64_t Tag; // 区間の番号と区分
	};

	static_assert(sizeof(LargeBlock) == 32 && offsetof(LargeBlock, Tag) + BlockHeaderBytes == sizeof(LargeBlock));

	// スレッド毎の作業領域（自明な初期化だけを持ち，スレッドの終了時の後始末を要しない）
	struct BatchArena {
		uint64_t Serial; // 有効な区間の番号（区間外は０）
		size_t Depth; // 区間のネストの深さ
		char *Cursor; // 現在のブロックの未使用の先頭
		char *Limit; // 現在のブロックの終端
		BatchChunk *Chunks; // 此の区間で確保したブロックの連結
		LargeBlock *Large; // 此の区間で libc から確保した領域の連結（最後に確保した領域が先頭）
		size_t NextChunkBytes; // 次に確保するブロックの大きさ
		std::array<void *, BlockClassCount> Freed; // 区分毎の解放済の領域の連結（領域の先頭に次の領域を置く）
	};

	thread_local constinit BatchArena Arena {}; // 此のスレッドの作業領域
	std::atomic<uint64_t> BatchSerials(0); // 全スレッドで重ならない区間の番号の発行元

	/**
	 * 領域の見出の読取関数
	 * O(1)
	 * @param Ptr 確保器が返した領域
	 * @return 領域の見出（libc の領域は０）
	 */
	uint64_t ReadBlockTag(const void *const Ptr) {
		uint64_t Tag = 0;
		std::memcpy(&Tag, static_cast<const char *>(Ptr) - BlockHeaderBytes, sizeof(Tag));
		// 見出の返戻
		return Tag;
	}

	/**
	 * 作業領域からの領域の切出関数
	 * O(1)（新しいブロックの確保は libc の確保費用 Q に対し O(Q)）
	 * @param Class 領域の大きさの区分
	 * @return 見出を書いた領域の利用部分（ブロックを確保出来なければ `nullptr`）
	 */
	void *AllocateFromArena(const size_t Class) {
		void *Block = Arena.Freed[Class];
		const size_t Bytes = Class + 1 << 4;
		if(Block) std::memcpy(&Arena.Freed[Class], Block, sizeof(void *));
		else {
			if(static_cast<size_t>(Arena.Limit - Arena.Cursor) < Bytes) {
				// 区間のブロックを倍々に大きくし，ブロックの数を入力の大きさの対数に抑える
				const size_t ChunkBytes = Arena.NextChunkBytes;
				char *const Chunk = static_cast<char *>(std::malloc(ChunkBytes));
				// ブロックを確保出来なかった事の返戻（呼出元が libc の領域へ切り替える）
				if(!Chunk) return nullptr;
				Arena.Chunks = ::new (Chunk) BatchChunk { Arena.Chunks };
				Arena.Cursor = Chunk + sizeof(BatchChunk);
				Arena.Limit = Chunk + ChunkBytes;
				Arena.NextChunkBytes = std::min(ChunkBytes << 1, LargestChunkBytes);
			}
			Block = Arena.Cursor;
			Arena.Cursor += Bytes;
		}
		const uint64_t Tag = Arena.Serial << 8 | Class + 1;
		std::memcpy(Block, &Tag, sizeof(Tag));
		// 見出の後の利用部分の返戻
		return static_cast<char *>(Block) + BlockHeaderBytes;
	}

	/**
	 * 区間の終わりに纏めて解放する libc の領域の確保関数
	 * libc の確保費用 Q に対し O(Q)
	 * @param Size 要求バイト数
	 * @param IsZeroed 零初期化するか
	 * @return 見出を書いた領域の利用部分（確保出来なければ `nullptr`）
	 */
	void *AllocateLarge(const size_t Size, const bool IsZeroed) {
		// 見出を足した大きさが上限を超える場合の返戻
		if(Size > std::numeric_limits<size_t>::max() - sizeof(LargeBlock)) return nullptr;
		void *const Raw = IsZeroed ? std::calloc(1, Size + sizeof(LargeBlock)) : std::malloc(Size + sizeof(LargeBlock));
		// 確保出来なかった事の返戻
		if(!Raw) return nullptr;
		LargeBlock *const Block = ::new (Raw) LargeBlock { nullptr, Arena.Large, Size, Arena.Serial << 8 | LargeBlockClass };
		if(Arena.Large) Arena.Large->Prev = Block;
		Arena.Large = Block;
		// 見出の後の利用部分の返戻
		return Block + 1;
	}

	/**
	 * 区間の連結からの libc の領域の切離関数
	 * O(1)
	 * @param Block 此の区間で確保した領域
	 */
	void UnlinkLarge(const LargeBlock *const Block) {
		// 前後の領域の繋ぎ直し
		if(Block->Prev) Block->Prev->Next = Block->Next;
		else Arena.Large = Block->Next;
		if(Block->Next) Block->Next->Prev = Block->Prev;
		// 終了
		return;
	}
} // namespace

#if defined(ShaveFormatParserAllocationTestHooks)

// 確保の注入は他のスレッドの書戻を妨げない
thread_local size_t ParserAllocator::FailureCountdown = std::numeric_limits<size_t>::max();

/**
 * 確保失敗の注入関数
 * O(1)
 * @return 此の確保を失敗させるなら `true`
 */
bool ParserAllocator::ShouldFailAllocation() {
	// 注入を無効にした場合の返戻
	if(FailureCountdown == std::numeric_limits<size_t>::max()) return false;
	// 注入位置に達した事の返戻
	if(!FailureCountdown) return true;
	--FailureCountdown;
	// 次の確保位置迄継続する事の返戻
	return false;
}

/**
 * 確保失敗迄の回数の設定関数
 * O(1)
 * @param Count 失敗前に成功させる確保回数
 */
void ParserAllocator::SetFailureCountdown(const size_t Count) {
	FailureCountdown = Count;
	// 終了
	return;
}

/**
 * 非常経路の開始の照合関数
 * O(1)
 * @return 非常終了を開始して居れば `true`
 */
bool ParserAllocator::IsFailing() {
	return HasFailed.load();
}

#endif

/**
 * 動的確保を行わない非常書出関数
 * 本文長 B に対し O(B)
 * @param Text 書き出す保持済の本文
 * @param Descriptor 標準出力又は標準エラーの記述子
 * @return 全バイトを書ければ `true`
 */
bool ParserAllocator::IsEmergencyWriteSuccessful(const std::string_view Text, const int Descriptor) {
	// 短い書込と割込を扱う固定領域からの書出
	for(size_t Pos = 0; Pos < Text.size();) {
		#if defined(_WIN32)
		DWORD Count = 0;
		// CRT の遅延確保を避け，処理系の記述子へ直接バイト列を渡す
		if(
			!WriteFile(
				GetStdHandle(Descriptor == 1 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE),
				Text.data() + Pos,
				static_cast<DWORD>(std::min(Text.size() - Pos, size_t{ 0X10000 })), // １回の書出を 64 KiB に制限
				&Count,
				nullptr
			)
		// 非常書出に失敗した事の返戻
		) return false;
		#else
		const ssize_t Count = ::write(Descriptor, Text.data() + Pos, Text.size() - Pos);
		if(Count < 0 && errno == EINTR) continue;
		#endif
		// 書出が失敗又は進行しない場合の返戻
		if(Count < 1) return false;
		Pos += static_cast<size_t>(Count);
	}
	// 全バイト書出成功の返戻
	return true;
}

/**
 * 件数を固定長の領域から書き出す関数
 * `Count` の桁数 D に対し O(D)
 * @param Count 書き出す件数
 * @param Descriptor 標準ストリームの記述子
 * @return 全桁を書ければ `true`
 */
bool ParserAllocator::IsCountWriteSuccessful(const size_t Count, const int Descriptor) {
	// １０進数の桁の書出領域の準備
	std::array<char, std::numeric_limits<size_t>::digits10 + 1> Buffer;
	size_t Pos = Buffer.size(), Rest = Count;
	do Buffer[--Pos] = static_cast<char>(Rest % 10 + '0');
	while(Rest /= 10);
	// 全桁の書出結果の返戻
	return IsEmergencyWriteSuccessful(std::string_view(Buffer.data() + Pos, Buffer.size() - Pos), Descriptor);
}

/**
 * 通常時と非常時に，同じ件数・書式で要約を書き出す関数
 * メモリーとロックを使わず，呼出側が通常の標準出力のバッファーを先に書き出す
 * 件数の桁数 D に対し O(D)
 * @param Summary 完了数・失敗数と入口・除外の条件
 * @return 全本文を書ければ `true`
 */
bool ParserAllocator::WriteSummary(const FormattingSummary &Summary) {
	// 入口の出力先と，数値も同じ記述子へ出す条件
	const int Descriptor = Summary.ShouldShowDiff || Summary.Kind == SummaryKind::NoSupportedCheck ? 2 : 1;
	bool IsSuccessful = false;
	switch(Summary.Kind) {
	case SummaryKind::NoSupportedCheck:
		IsSuccessful = IsEmergencyWriteSuccessful("Error: no supported files found\n", Descriptor);
		break;
	case SummaryKind::NoSupportedFiles:
		IsSuccessful = IsEmergencyWriteSuccessful("No supported files found", Descriptor);
		break;
	case SummaryKind::Check:
		IsSuccessful =
		IsEmergencyWriteSuccessful("Formatting check: ", Descriptor) && IsCountWriteSuccessful(Summary.Counts.Unchanged, Descriptor) &&
		IsEmergencyWriteSuccessful(" unchanged, ", Descriptor) && IsCountWriteSuccessful(Summary.Counts.Changed, Descriptor) &&
		IsEmergencyWriteSuccessful(" would change, ", Descriptor) && IsCountWriteSuccessful(Summary.Counts.Partial, Descriptor) &&
		IsEmergencyWriteSuccessful(" partial, ", Descriptor) && IsCountWriteSuccessful(Summary.Counts.Skipped, Descriptor) &&
		IsEmergencyWriteSuccessful(" skipped (not checked), ", Descriptor) && IsCountWriteSuccessful(Summary.Failed, Descriptor) &&
		IsEmergencyWriteSuccessful(" failed, ", Descriptor) && IsCountWriteSuccessful(Summary.Counts.Warnings, Descriptor) &&
		IsEmergencyWriteSuccessful(" warning(s)", Descriptor);
		break;
	default:
		// 検査の要約と同じ分類の件数
		IsSuccessful = IsEmergencyWriteSuccessful("Done. ", Descriptor) && IsCountWriteSuccessful(Summary.Counts.Changed, Descriptor) &&
		IsEmergencyWriteSuccessful(Summary.ShouldWrite ? " formatted, " : " would be formatted, ", Descriptor) &&
		IsCountWriteSuccessful(Summary.Counts.Partial, Descriptor) && IsEmergencyWriteSuccessful(" partial, ", Descriptor) &&
		IsCountWriteSuccessful(Summary.Counts.Unchanged, Descriptor) && IsEmergencyWriteSuccessful(" unchanged, ", Descriptor) &&
		IsCountWriteSuccessful(Summary.Counts.Skipped, Descriptor) && IsEmergencyWriteSuccessful(" skipped", Descriptor);
		if(Summary.Failed) {
			IsSuccessful =
			IsSuccessful && IsEmergencyWriteSuccessful(", ", Descriptor) && IsCountWriteSuccessful(Summary.Failed, Descriptor) &&
			IsEmergencyWriteSuccessful(" file(s) could not be processed", Descriptor);
		}
		if(Summary.ReadFailures) {
			IsSuccessful =
			IsSuccessful && IsEmergencyWriteSuccessful(", ", Descriptor) && IsCountWriteSuccessful(Summary.ReadFailures, Descriptor) &&
			IsEmergencyWriteSuccessful(" path(s) could not be read", Descriptor);
		}
		if(Summary.Counts.Warnings) {
			IsSuccessful =
			IsSuccessful && IsEmergencyWriteSuccessful(", ", Descriptor) && IsCountWriteSuccessful(Summary.Counts.Warnings, Descriptor) &&
			IsEmergencyWriteSuccessful(" warning(s)", Descriptor);
		}
		break;
	}
	// 検査対象無だけは，各除外件数を標準エラーの独立行へ出す
	const bool IsSeparate = Summary.Kind == SummaryKind::NoSupportedCheck;
	if(Summary.ExcludedByName) {
		IsSuccessful = IsSuccessful && IsEmergencyWriteSuccessful(IsSeparate ? "[notice] " : ", ", Descriptor) &&
		IsCountWriteSuccessful(Summary.ExcludedByName, Descriptor) &&
		IsEmergencyWriteSuccessful(" path(s) excluded by name", Descriptor) &&
		(!IsSeparate || IsEmergencyWriteSuccessful("\n", Descriptor));
	}
	if(Summary.UnfollowedLinks) {
		IsSuccessful = IsSuccessful && IsEmergencyWriteSuccessful(IsSeparate ? "[notice] " : ", ", Descriptor) &&
		IsCountWriteSuccessful(Summary.UnfollowedLinks, Descriptor) &&
		IsEmergencyWriteSuccessful(" symbolic link(s) not followed", Descriptor) &&
		(!IsSeparate || IsEmergencyWriteSuccessful("\n", Descriptor));
	}
	if(Summary.UnusableNamedPaths) {
		IsSuccessful = IsSuccessful && IsEmergencyWriteSuccessful(", ", Descriptor) &&
		IsCountWriteSuccessful(Summary.UnusableNamedPaths, Descriptor) &&
		IsEmergencyWriteSuccessful(" named path(s) could not be used", Descriptor);
	}
	// 全本文と，通常の要約だけに付く終端の書出結果の返戻
	return IsSuccessful && (IsSeparate || IsEmergencyWriteSuccessful(".\n", Descriptor));
}

/**
 * 原文返戻と公開済の後始末を保全する非常終了関数
 * C のパーサーと外部スキャナーの途中状態を巻き戻さず，１つの失敗スレッドだけが終了を担当する
 * 進行中の書戻の費用 Q と保持済原文長 B に対し O(Q + B)
 */
[[noreturn]] void ParserAllocator::Fail() {
	// 新しい書戻の遮断と，非常終了するスレッドの選出
	if(HasFailed.exchange(true)) while(true) std::this_thread::yield();
	// 一時名を作った書戻自身に，公開・復旧・後始末を完了させる
	while(ActiveWrites.load()) std::this_thread::yield();
	const FailureReason Reason(FailureReason::ResourceFailure);
	IsEmergencyWriteSuccessful("Error: formatting could not be completed (", 2);
	IsEmergencyWriteSuccessful(Reason.GetText(), 2);
	IsEmergencyWriteSuccessful(")", 2);
	if(!DisplayName.empty()) {
		IsEmergencyWriteSuccessful(", left unchanged: ", 2);
		IsEmergencyWriteSuccessful(DisplayName, 2);
	}
	IsEmergencyWriteSuccessful("\n", 2);
	if(!IsEmergencyWriteSuccessful(StdinText, 1)) IsEmergencyWriteSuccessful("Error: failed to write stdout\n", 2);
	if(TotalFiles) {
		// 未完了は成功へ含めず，保持済の分類だけを同じ要約へ渡す
		const ResultCounts Counts {
			Completed.Unchanged.load(),
			Completed.Changed.load(),
			Completed.Partial.load(),
			Completed.Skipped.load(),
			Completed.Warnings.load()
		};
		const FormattingSummary Summary {
			.Counts = Counts,
			.Failed = TotalFiles - std::min(TotalFiles, Counts.Unchanged + Counts.Changed + Counts.Partial + Counts.Skipped),
			.UnusableNamedPaths = UnusableNamedPaths,
			.ReadFailures = ReadFailures,
			.ExcludedByName = ExcludedByName,
			.UnfollowedLinks = UnfollowedLinks,
			.Kind = ShouldCheck ? SummaryKind::Check : SummaryKind::Done,
			.ShouldWrite = ShouldWrite,
			.ShouldShowDiff = ShouldShowDiff
		};
		if(!WriteSummary(Summary) && !ShouldShowDiff) IsEmergencyWriteSuccessful("Error: failed to write stdout\n", 2);
	}
	std::_Exit(1);
}

/**
 * 作業領域又は libc からの見出付の領域の確保関数
 * 区間内の小さな領域は作業領域から切り出し，区間内の其の他の領域は区間の連結へ繋いで区間の終わりに纏めて解放し，区間外は libc から見出の分を足して確保する
 * 作業領域は O(1)，其の他は libc の確保費用 Q に対し O(Q)
 * @param Size 要求バイト数
 * @return 見出の後の利用部分（失敗は非常終了）
 */
void *ParserAllocator::AllocateBlock(const size_t Size) {
	// 区間内の小さな領域の作業領域からの切出
	if(Arena.Serial) {
		if(Size <= LargestBlockBytes - BlockHeaderBytes) {
			// 作業領域から切り出した領域の返戻
			if(void *const Ptr = AllocateFromArena((Size + BlockHeaderBytes + 0XF >> 4) - 1)) return Ptr;
		}
		void *const Ptr = AllocateLarge(Size, false);
		if(!Ptr) Fail();
		// 区間の終わりに纏めて解放する libc の領域の返戻
		return Ptr;
	}
	if(Size > std::numeric_limits<size_t>::max() - BlockHeaderBytes) Fail();
	char *const Block = static_cast<char *>(std::malloc(Size + BlockHeaderBytes));
	if(!Block) Fail();
	const uint64_t Tag = 0;
	std::memcpy(Block, &Tag, sizeof(Tag));
	// libc の領域の利用部分の返戻
	return Block + BlockHeaderBytes;
}

/**
 * tree-sitter の確保関数
 * 作業領域は O(1)，其の他は libc の確保費用 Q に対し O(Q)
 * @param Size 要求バイト数
 * @return 此の確保器の解放関数で返す領域（失敗は非常終了）
 */
void *ParserAllocator::Allocate(const size_t Size) {
	// 確保失敗の注入とメモリー確保
	#if defined(ShaveFormatParserAllocationTestHooks)
	if(ShouldFailAllocation()) Fail();
	#endif
	// 確保した領域の返戻
	return AllocateBlock(Size);
}

/**
 * tree-sitter の零初期化付の確保関数
 * 要求バイト数 B と libc の確保費用 Q に対し O(B + Q)
 * @param Count 要素数
 * @param Size 要素のバイト数
 * @return 此の確保器の解放関数で返す零初期化済の領域（失敗は非常終了）
 */
void *ParserAllocator::AllocateZeroed(const size_t Count, const size_t Size) {
	// 確保失敗の注入と零初期化付の確保
	#if defined(ShaveFormatParserAllocationTestHooks)
	if(ShouldFailAllocation()) Fail();
	#endif
	if(Size && Count > std::numeric_limits<size_t>::max() / Size) Fail();
	const size_t Bytes = Count * Size;
	// 区間内の大きな領域は区間の終わりに纏めて解放する libc の零初期化の領域とする
	if(Arena.Serial && Bytes > LargestBlockBytes - BlockHeaderBytes) {
		void *const Ptr = AllocateLarge(Bytes, true);
		if(!Ptr) Fail();
		// 零初期化済の libc の領域の返戻
		return Ptr;
	}
	// 区間外の領域は libc の零初期化を使い，見出の０も同時に得る
	if(!Arena.Serial) {
		if(Bytes > std::numeric_limits<size_t>::max() - BlockHeaderBytes) Fail();
		char *const Block = static_cast<char *>(std::calloc(1, Bytes + BlockHeaderBytes));
		if(!Block) Fail();
		// 零初期化済の libc の領域の返戻
		return Block + BlockHeaderBytes;
	}
	void *const Ptr = AllocateBlock(Bytes);
	std::memset(Ptr, 0, Bytes);
	// 零初期化済の領域の返戻
	return Ptr;
}

/**
 * tree-sitter の再確保関数
 * 作業領域から切り出した領域は区分の大きさに収まれば其の儘返し，超えれば新しい領域へコピーして元の領域を解放する
 * 区間の連結へ繋いだ libc の領域は，同じ区間なら連結を保って再確保し，別の区間なら此の区間の新しい領域へコピーする
 * コピーするバイト数 B と libc の再確保費用 Q に対し O(B + Q)
 * @param Ptr 変更する既存領域（無は新規の確保）
 * @param Size 要求バイト数
 * @return 此の確保器の解放関数で返す領域（失敗は非常終了）
 */
void *ParserAllocator::Reallocate(void *const Ptr, const size_t Size) {
	// 確保失敗の注入と再確保
	#if defined(ShaveFormatParserAllocationTestHooks)
	if(ShouldFailAllocation()) Fail();
	#endif
	// 既存領域の無い場合の新規の確保の返戻
	if(!Ptr) return AllocateBlock(Size);
	if(const uint64_t Tag = ReadBlockTag(Ptr); (Tag & 0XFF) == LargeBlockClass) {
		LargeBlock *const Block = static_cast<LargeBlock *>(Ptr) - 1;
		// 別の区間の領域は其の区間の終わりに解放される為，此の区間の新しい領域へコピーする
		if(Tag >> 8 != Arena.Serial) {
			void *const Moved = AllocateBlock(Size);
			std::memcpy(Moved, Ptr, std::min(Size, Block->Size));
			// コピーした領域の返戻
			return Moved;
		}
		if(Size > std::numeric_limits<size_t>::max() - sizeof(LargeBlock)) Fail();
		LargeBlock *const Prev = Block->Prev, *const Next = Block->Next;
		LargeBlock *const Moved = static_cast<LargeBlock *>(std::realloc(Block, Size + sizeof(LargeBlock)));
		if(!Moved) Fail();
		Moved->Size = Size;
		if(Prev) Prev->Next = Moved;
		else Arena.Large = Moved;
		if(Next) Next->Prev = Moved;
		// 連結を繋ぎ直した領域の返戻
		return Moved + 1;
	} else if(Tag) {
		const size_t Capacity = ((Tag & 0XFF) << 4) - BlockHeaderBytes;
		// 区分の大きさに収まる領域の返戻
		if(Size <= Capacity) return Ptr;
		void *const Moved = AllocateBlock(Size);
		std::memcpy(Moved, Ptr, Capacity);
		Release(Ptr);
		// コピーした領域の返戻
		return Moved;
	}
	if(Size > std::numeric_limits<size_t>::max() - BlockHeaderBytes) Fail();
	char *const Block = static_cast<char *>(std::realloc(static_cast<char *>(Ptr) - BlockHeaderBytes, Size + BlockHeaderBytes));
	if(!Block) Fail();
	// 再確保した libc の領域の返戻
	return Block + BlockHeaderBytes;
}

/**
 * tree-sitter の解放関数
 * 作業領域から切り出した領域は同じ区間の同じ区分で再使用し，区間の連結へ繋いだ libc の領域は同じ区間なら連結から外して解放し，別の区間・スレッドの領域は其の区間の終わりに纏めて解放する
 * 作業領域は O(1)，其の他は libc の解放費用 Q に対し O(Q)
 * @param Ptr 此の確保器が返した領域（無は何もしない）
 */
void ParserAllocator::Release(void *const Ptr) {
	// 解放する領域の無い場合の終了
	if(!Ptr) return;
	char *const Block = static_cast<char *>(Ptr) - BlockHeaderBytes;
	const uint64_t Tag = ReadBlockTag(Ptr);
	if(!Tag) std::free(Block);
	else if((Tag & 0XFF) == LargeBlockClass) {
		// 別の区間の領域は其の区間の終わりに解放する
		if(Tag >> 8 == Arena.Serial) {
			LargeBlock *const Large = static_cast<LargeBlock *>(Ptr) - 1;
			UnlinkLarge(Large);
			std::free(Large);
		}
	} else if(Tag >> 8 == Arena.Serial) {
		const size_t Class = (Tag & 0XFF) - 1;
		std::memcpy(Block, &Arena.Freed[Class], sizeof(void *));
		Arena.Freed[Class] = Block;
	}
	// 終了
	return;
}

/**
 * 確保器を最初のパーサー生成前に登録する関数
 * 登録後の領域は全て見出を持ち，此の確保器の解放関数で返す
 * O(1)
 */
void ParserAllocator::Install() {
	// パーサー用のアロケーターの初回登録
	// C++ の静的ローカル初期化で，並列のパーサー生成より先に１度だけ登録する
	static const bool IsInstalled = [] -> bool {
		ts_set_allocator(Allocate, AllocateZeroed, Reallocate, Release);
		return true;
	}();
	static_cast<void>(IsInstalled);
	// 終了
	return;
}

/**
 * 区間の終わりで作業領域を解放するかの判定関数
 * O(1)
 * @return 此のスレッドの最外の区間なら `true`
 */
bool ParserAllocator::Batch::IsOuter() const {
	return IsOutermost;
}

/**
 * 此のスレッドのパーサーの確保を作業領域へ向ける区間の開始関数
 * 最外の区間だけが新しい区間の番号を受け，ネストした区間は其の領域を共有する
 * O(1)
 */
ParserAllocator::Batch::Batch() : IsOutermost(!Arena.Depth) {
	++Arena.Depth;
	if(IsOutermost) {
		Arena.Serial = BatchSerials.fetch_add(1, std::memory_order_relaxed) + 1;
		Arena.NextChunkBytes = FirstChunkBytes;
	}
	// 終了
	return;
}

/**
 * 区間の終了関数
 * 最外の区間は，区間内に確保したブロックと libc の領域を纏めて解放し，以後の確保を libc へ戻す
 * ブロックと libc の領域の数 K に対し O(K)
 */
ParserAllocator::Batch::~Batch() {
	--Arena.Depth;
	// ネストした区間の終了
	if(!IsOutermost) return;
	for(LargeBlock *Large = Arena.Large; Large;) {
		LargeBlock *const Next = Large->Next;
		std::free(Large);
		Large = Next;
	}
	for(BatchChunk *Chunk = Arena.Chunks; Chunk;) {
		BatchChunk *const Next = Chunk->Next;
		std::free(Chunk);
		Chunk = Next;
	}
	Arena = BatchArena{};
	// 終了
	return;
}

/**
 * 非常返戻する標準入力の原文の登録関数
 * O(1)
 * @param Text 解析前に全バイトを保持した原文（登録解除迄寿命を保つ）
 */
void ParserAllocator::SetStdin(const std::string_view Text) {
	StdinText = Text;
	// 終了
	return;
}

/**
 * 此のスレッドの書戻の範囲の判定関数
 * O(1)
 * @return 公開と後始末を保全する範囲を保持中なら `true`
 */
bool ParserAllocator::IsWriting() {
	return static_cast<bool>(WriteDepth);
}

/**
 * 中断要求の照合関数
 * O(1)
 * @return 中断を要求済なら `true`
 */
bool ParserAllocator::IsInterrupted() {
	return WasInterrupted.test();
}

/**
 * 新しい処理の遮断の判定関数
 * O(1)
 * @return 中断又は非常終了を開始済なら `true`
 */
bool ParserAllocator::IsStopping() {
	return IsInterrupted() || HasFailed.load();
}

/**
 * 非常終了との競合を照合して書戻区間へ入る関数
 * 外側の区間を保持して居れば継続し，新しい区間だけ遮断と照合する
 * O(1)
 * @return 非常終了前に開始出来たなら `true`
 */
bool ParserAllocator::CanEnterWrite() {
	// 遮断との競合を含む書戻区間への進入
	ActiveWrites.fetch_add(1);
	const bool IsEntered = IsWriting() || !HasFailed.load() && !IsInterrupted();
	if(!IsEntered) ActiveWrites.fetch_sub(1);
	// 非常終了前に開始出来たかの返戻
	return IsEntered;
}

/**
 * 非常終了前に開始した書戻区間を保持するコンストラクター
 * O(1)
 */
ParserAllocator::WriteGuard::WriteGuard() : IsEntered(CanEnterWrite()) {
	if(IsEntered) ++WriteDepth;
	// 終了
	return;
}

/**
 * 非常終了前に開始済の書戻かの判定関数
 * O(1)
 * @return 非常終了前に区間へ入れたなら `true`
 */
bool ParserAllocator::WriteGuard::CanWrite() const {
	return IsEntered;
}

/**
 * 公開・復旧・後始末の完了を通知するデストラクター
 * O(1)
 */
ParserAllocator::WriteGuard::~WriteGuard() {
	// 開始した書戻区間の完了通知
	if(IsEntered) {
		--WriteDepth;
		ActiveWrites.fetch_sub(1);
	}
	// 終了
	return;
}

/**
 * 中断要求の登録関数
 * O(1)
 */
void ParserAllocator::RequestInterruption() {
	WasInterrupted.test_and_set();
	// 終了
	return;
}

/**
 * 書戻区間以外の処理の中断関数
 * 通常 O(1)，非常終了後は其の完了迄待機
 * @throws ProcessingInterrupted 中断を要求済の場合
 */
void ParserAllocator::CheckInterruption() {
	// 非常終了と中断の確認
	// 確保失敗後には例外の領域も求めず，非常終了を担当するスレッドを待つ
	while(HasFailed.load()) std::this_thread::yield();
	if(IsInterrupted()) throw ProcessingInterrupted();
	// 終了
	return;
}

/**
 * 非常経路へ渡す表示名の登録関数
 * O(1)
 * @param Name 此のスレッドの解析が完了する迄寿命を保つ無害化済の表示名
 */
void ParserAllocator::SetDisplayName(const std::string_view Name) {
	DisplayName = Name;
	// 終了
	return;
}

/**
 * 解析前に非常用の要約を初期化する関数
 * O(1)
 * @param Count 全対象の数
 * @param IsCheck 検査の要約を使うか
 * @param IsWrite 書戻の要約を使うか
 * @param ByName 名前で除いたパス数
 * @param Links 辿らなかったリンク数
 * @param ReadErrors 名指又は走査中に報告した読込失敗数
 * @param IsDiff 差分以外の報告を標準エラーへ出すか
 * @param UnusablePaths 不在・対応外で使えなかった明示パス数
 */
void ParserAllocator::SetSummary(
	const size_t Count,
	const bool IsCheck,
	const bool IsWrite,
	const size_t ByName,
	const size_t Links,
	const size_t ReadErrors,
	const bool IsDiff,
	const size_t UnusablePaths
) {
	// 要約の起点と件数の設定
	TotalFiles = Count;
	ReadFailures = ReadErrors;
	ExcludedByName = ByName;
	UnusableNamedPaths = UnusablePaths;
	UnfollowedLinks = Links;
	ShouldCheck = IsCheck;
	ShouldWrite = IsWrite;
	ShouldShowDiff = IsDiff;
	Completed.Unchanged.store(0);
	Completed.Changed.store(0);
	Completed.Partial.store(0);
	Completed.Skipped.store(0);
	Completed.Warnings.store(0);
	// 終了
	return;
}

/**
 * 非常用の分類別の完了数へ足す関数
 * O(1)
 * @param Counts 完了した分類・表示済の警告の件数
 */
void ParserAllocator::RecordResult(const ResultCounts &Counts) {
	// 完了した分類毎の件数の加算
	Completed.Unchanged.fetch_add(Counts.Unchanged);
	Completed.Changed.fetch_add(Counts.Changed);
	Completed.Partial.fetch_add(Counts.Partial);
	Completed.Skipped.fetch_add(Counts.Skipped);
	Completed.Warnings.fetch_add(Counts.Warnings);
	// 終了
	return;
}

/**
 * 表示名を登録するコンストラクター
 * O(1)
 * @param Name 所有者より長く生きる無害化済の表示名
 */
ParserAllocator::DisplayGuard::DisplayGuard(const std::string_view Name) {
	SetDisplayName(Name);
	// 終了
	return;
}

/**
 * 表示名の参照を解除するデストラクター
 * O(1)
 */
ParserAllocator::DisplayGuard::~DisplayGuard() {
	SetDisplayName(std::string_view());
	// 終了
	return;
}
