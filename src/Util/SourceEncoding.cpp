#include "SourceEncoding.hpp"
#include "CharClass.hpp"
#include "FormatLimitExceeded.hpp"
#include "ParserAllocator.hpp"
#include "TextEdit.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
	// バイト列の連続範囲と Unicode の対応
	struct EncodingRange {
		uint64_t First; // 長さを含む先頭のバイト列
		uint64_t Last; // 長さを含む末尾のバイト列
		uint64_t Point; // 先頭の文字列（各コードポイントに１を加え２１ビットずつ格納する）
	};

	// 同じデコード対応を共有する表
	struct EncodingTable {
		uint32_t Offset; // 詰めた範囲のバイト列の開始位置
		uint32_t Size; // 表の範囲数
	};

	// 入力宣言の名前と固定した表の対応
	struct EncodingAlias {
		std::string_view Name; // 処理系が読む名前
		uint32_t Table; // 対応する表のインデックス
		EncodingRegistry Registry; // 名前を定める処理系
		bool IsRegistryAlias; // 点を区切として照合する別名か
	};

	// Unicode 系の宣言の対応
	struct SpecialAlias {
		std::string_view Name; // 宣言の綴り
		std::string_view Canonical; // デコード経路の名前
		bool IsRegistryAlias; // 点を区切として照合する別名か
	};

	#include "SourceEncodingData.inc"

	constexpr uint16_t WideSet = 0X100; // ２バイトの文字集合を終端のバイトと区別するマーカー
	constexpr uint16_t AsciiSet = 'B'; // ASCII を表す１バイトの文字集合
	constexpr std::string_view Utf7Digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; // UTF-7 の base64 の字
	constexpr char32_t ReplacementPoint = 0XFFFD; // 読めない字の代用の字
	constexpr char32_t OpaqueBases[]{0X400, 0X1401, 0X1481, 0X1501, 0X1581, 0XA500}; // 不透明なバイトの 0x80~0xFF を表す字の候補の先頭（何れも名前に使える半角の字が１２８個続く，整形仕様 5.1.1）

	// CPython の ISO-2022 の各コーデックが受け付ける文字集合
	struct Iso2022Variant {
		std::string_view Name; // デコード経路の名前
		std::array<uint16_t, 8> Sets; // ASCII の他に指示出来る文字集合（０は終端）
	};

	constexpr Iso2022Variant Iso2022Variants[]{
		{"iso2022_jp", {'B' | WideSet, '@' | WideSet, 'J'}},
		{"iso2022_jp_1", {'B' | WideSet, '@' | WideSet, 'D' | WideSet, 'J'}},
		{"iso2022_jp_2", {'B' | WideSet, '@' | WideSet, 'D' | WideSet, 'C' | WideSet, 'A' | WideSet, 'J', 'A', 'F'}},
		{"iso2022_jp_2004", {'B' | WideSet, 'Q' | WideSet, 'P' | WideSet}},
		{"iso2022_jp_3", {'B' | WideSet, 'O' | WideSet, 'P' | WideSet}},
		{"iso2022_jp_ext", {'B' | WideSet, '@' | WideSet, 'D' | WideSet, 'J', 'I'}},
		{"iso2022_kr", {'C' | WideSet}}
	};

	// 状態付の整数から読んだ文字と元の位置
	struct PunyPoint {
		char32_t Point; // デコードしたコードポイント
		uint32_t Start; // 元のバイト列の開始
		uint32_t End; // 元のバイト列の終端
	};

	/**
	 * 可変長整数の次のしきい値の取得関数
	 * @param Step 整数の桁の基準
	 * @param Bias 分布の補正値
	 * @return 次の桁を継続するしきい値
	 */
	uint64_t PunyThreshold(const uint64_t Step, const uint64_t Bias) {
		// 計算した値の返戻
		return Step < Bias + 1 ? 1 : Step > Bias + 25 ? 26 : Step - Bias;
	}

	/**
	 * 可変長整数の分布の更新関数
	 * @param Delta 直前の整数
	 * @param Count 文字数
	 * @param IsFirst 最初の非 ASCII の文字か
	 * @return 更新した分布の補正値
	 */
	uint64_t AdaptPunyBias(uint64_t Delta, const uint64_t Count, const bool IsFirst) {
		Delta /= IsFirst ? 700 : 2;
		Delta += Delta / Count;
		uint64_t Step = 0;
		while(Delta > 455) {
			Delta /= 35;
			Step += 36;
		}
		// 次の分布の返戻
		return Step + 36 * Delta / (Delta + 38);
	}

	/**
	 * 累積数の追加関数
	 * O(1)（入力上限の２４ビット以内の固定段数）
	 * @param Pos 更新する位置
	 * @param Change 加算する数
	 * @param Tree 累積数の格納先
	 */
	void AddPunyCount(const size_t Pos, const int Change, std::vector<uint32_t> &Tree) {
		for(size_t At = Pos + 1; At < Tree.size(); At += At & ~At + 1) {
			if(Change > 0) ++Tree[At];
			else --Tree[At];
		}
		// 終了
		return;
	}

	/**
	 * 位置より前の累積数の取得関数
	 * @param Tree 累積数
	 * @param End 終端位置
	 * @return 終端より前の合計
	 */
	uint32_t PunyCountBefore(const std::vector<uint32_t> &Tree, size_t End) {
		uint32_t Count = 0;
		for(; End; End -= End & ~End + 1) Count += Tree[End];
		// 終端より前の合計の返戻
		return Count;
	}

	/**
	 * 挿入順の整数を文字列へ戻す関数
	 * 文字列を挿入毎に移動せず，逆順で空き位置を選ぶ
	 * 本文長 B に対し O(B log B)，位置の探索は入力上限の２４段以内
	 * @param Text エンコードしたバイト列
	 * @param Output 文字と元の位置の格納先
	 * @return 全ての整数とコードポイントが有効なら `true`
	 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
	 */
	bool DecodePunycode(const std::string_view Text, std::vector<PunyPoint> &Output) {
		const size_t Delimiter = Text.rfind('-'), Basic = Delimiter == std::string_view::npos ? 0 : Delimiter;
		// 文字列の読取を完了出来ない場合の返戻
		for(size_t Pos = 0; Pos < Basic; ++Pos) if(static_cast<unsigned char>(Text[Pos]) > 0X7F) return false;
		// 元の文字列を移動しない挿入記録
		struct Insertion {
			PunyPoint Character; // 挿入する文字
			size_t Position; // 挿入時点の位置
		};
		std::vector<Insertion> Insertions;
		uint64_t Point = 128, Index = 0, Bias = 72;
		for(size_t Pos = Delimiter == std::string_view::npos ? 0 : Delimiter + 1; Pos < Text.size();) {
			const size_t Start = Pos;
			const uint64_t Old = Index;
			uint64_t Weight = 1;
			for(uint64_t Step = 36;; Step += 36) {
				// 文字列の読取を完了出来ない場合の返戻
				if(Pos == Text.size()) return false;
				const unsigned char Byte = static_cast<unsigned char>(Text[Pos++]);
				const uint64_t Digit = Byte >= 'a' && Byte <= 'z' ?
				Byte - 'a' :
				Byte >= 'A' && Byte <= 'Z' ? Byte - 'A' : Byte >= '0' && Byte <= '9' ? Byte - '0' + 26 : 36;
				// 文字列の読取を完了出来ない場合の返戻
				if(Digit > 35 || Digit > (std::numeric_limits<uint64_t>::max() - Index) / Weight) return false;
				Index += Digit * Weight;
				const uint64_t Threshold = PunyThreshold(Step, Bias);
				if(Digit < Threshold) break;
				// 文字列の読取を完了出来ない場合の返戻
				if(Weight > std::numeric_limits<uint64_t>::max() / (36 - Threshold)) return false;
				Weight *= 36 - Threshold;
			}
			const uint64_t Count = Basic + Insertions.size() + 1;
			Bias = AdaptPunyBias(Index - Old, Count, !Old);
			// 文字列の読取を完了出来ない場合の返戻
			if(Index / Count > 0X10FFFF - Point) return false;
			Point += Index / Count;
			// 文字列の読取を完了出来ない場合の返戻
			if(Point > 0XD7FF && Point < 0XE000) return false;
			Index %= Count;
			Insertions.push_back(
				{{static_cast<char32_t>(Point), static_cast<uint32_t>(Start), static_cast<uint32_t>(Pos)}, static_cast<size_t>(Index)}
			);
			++Index;
		}
		Output.assign(Basic + Insertions.size(), {std::numeric_limits<char32_t>::max(), 0, 0});
		std::vector<uint32_t> Free(Output.size() + 1);
		for(size_t Pos = 1; Pos < Free.size(); ++Pos) Free[Pos] = static_cast<uint32_t>(Pos & ~Pos + 1);
		for(std::vector<Insertion>::const_reverse_iterator Item = Insertions.rbegin(); Item != Insertions.rend(); ++Item) {
			size_t Position = 0, Rank = Item->Position + 1, Step = 1;
			while(Step < Free.size()) Step <<= 1;
			for(Step >>= 1; Step; Step >>= 1) if(Position + Step < Free.size() && Free[Position + Step] < Rank) {
				Position += Step;
				Rank -= Free[Position];
			}
			// 文字列の読取を完了出来ない場合の返戻
			if(Position >= Output.size()) return false;
			Output[Position] = Item->Character;
			AddPunyCount(Position, -1, Free);
		}
		for(size_t Pos = 0, Source = 0; Pos < Output.size(); ++Pos) if(Output[Pos].Point == std::numeric_limits<char32_t>::max()) {
			Output[Pos] = {static_cast<unsigned char>(Text[Source]), static_cast<uint32_t>(Source), static_cast<uint32_t>(Source + 1)};
			++Source;
		}
		// 挿入を全て反映した文字列の返戻
		return true;
	}

	/**
	 * 文字列を挿入順の整数へ変換する関数
	 * 同じコードポイントの位置を３回の基数ソートで纏め，既読の前方の文字数を累積表で読む
	 * 文字数 N に対し O(N log N)，累積表の探索は入力上限の２４段以内
	 * @param Text UTF-8 の文字列
	 * @param Output バイト列の格納先
	 * @return UTF-8 と全ての整数が有効なら `true`
	 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
	 */
	bool EncodePunycode(const std::string_view Text, std::string &Output) {
		std::vector<char32_t> Points;
		std::vector<std::pair<char32_t, size_t>> NonAscii;
		for(size_t Pos = 0; Pos < Text.size();) {
			char32_t Point = 0;
			// 文字列の読取を完了出来ない場合の返戻
			if(!TextEdit::IsUtf8Decoded(Text, Pos, Point)) return false;
			if(Point < 0X80) Output += static_cast<char>(Point);
			else NonAscii.emplace_back(Point, Points.size());
			Points.push_back(Point);
		}
		if(Output.size()) Output += '-';
		std::vector<std::pair<char32_t, size_t>> Buffer(NonAscii.size());
		for(uint32_t Shift = 0; Shift < 24; Shift += 8) {
			std::array<size_t, 256> Counts{};
			for(const auto &[Point, Position] : NonAscii) ++Counts[Point >> Shift & 0XFF];
			size_t Total = 0;
			for(size_t &Count : Counts) {
				const size_t Size = Count;
				Count = Total;
				Total += Size;
			}
			for(const std::pair<char32_t, size_t> &Item : NonAscii) Buffer[Counts[Item.first >> Shift & 0XFF]++] = Item;
			NonAscii.swap(Buffer);
		}
		std::vector<uint32_t> Active(Points.size() + 1);
		uint64_t Count = Points.size() - NonAscii.size(), Point = 128, Delta = 0, Bias = 72;
		const uint64_t Basic = Count;
		for(size_t Pos = 0; Pos < Points.size(); ++Pos) if(Points[Pos] < 0X80) AddPunyCount(Pos, 1, Active);
		for(size_t Idx = 0; Idx < NonAscii.size();) {
			const char32_t Next = NonAscii[Idx].first;
			Delta += (Next - Point) * (Count + 1);
			Point = Next;
			size_t Previous = 0;
			while(Idx < NonAscii.size() && NonAscii[Idx].first == Next) {
				const size_t Pos = NonAscii[Idx++].second;
				Delta += PunyCountBefore(Active, Pos) - PunyCountBefore(Active, Previous);
				uint64_t Value = Delta;
				for(uint64_t Step = 36;; Step += 36) {
					const uint64_t Threshold = PunyThreshold(Step, Bias);
					if(Value < Threshold) break;
					const uint64_t Digit = Threshold + (Value - Threshold) % (36 - Threshold);
					Output += static_cast<char>(Digit < 26 ? 'a' + Digit : '0' + Digit - 26);
					Value = (Value - Threshold) / (36 - Threshold);
				}
				Output += static_cast<char>(Value < 26 ? 'a' + Value : '0' + Value - 26);
				Bias = AdaptPunyBias(Delta, Count + 1, Count == Basic);
				Delta = 0;
				++Count;
				AddPunyCount(Pos, 1, Active);
				Previous = Pos + 1;
			}
			Delta += PunyCountBefore(Active, Points.size()) - PunyCountBefore(Active, Previous) + 1;
			++Point;
		}
		// 全てのコードポイントを表した事の返戻
		return true;
	}

	/**
	 * ７ビット単位の可変長整数の読取関数
	 * @param Bytes 生成した表のバイト列
	 * @param Pos 読む位置（読んだ整数の後へ進める）
	 * @return 読んだ整数
	 */
	uint64_t ReadVarint(const std::span<const unsigned char> Bytes, size_t &Pos) {
		uint64_t Value = 0;
		for(uint32_t Shift = 0; Pos < Bytes.size(); Shift += 7) {
			const unsigned char Byte = Bytes[Pos++];
			Value |= static_cast<uint64_t>(Byte & 0X7F) << Shift;
			if(!(Byte & 0X80)) break;
		}
		// 読んだ整数の返戻
		return Value;
	}

	/**
	 * 固定した表の文字対応を其の表の初回の参照だけで展開する関数
	 * 他の表の範囲は読まず，並列の参照も同じ展開を１度だけ共有する
	 * 表の範囲数 E に対し初回 O(E)，以降 O(1)
	 * @param Table 固定したデコード表のインデックス
	 * @return 共有する読取専用の文字対応
	 * @throws std::bad_alloc 対応表のメモリーを確保出来ない場合
	 */
	std::span<const EncodingRange> GetEncodingRanges(const uint32_t Table) {
		static std::array<std::once_flag, std::size(EncodingTables)> Flags;
		static std::array<std::vector<EncodingRange>, std::size(EncodingTables)> Ranges;
		std::call_once(
			Flags[Table],
			[Table] -> void {
				// 表の範囲だけを可変長整数から読む
				const EncodingTable &Encoding = EncodingTables[Table];
				std::vector<EncodingRange> &Result = Ranges[Table];
				Result.reserve(Encoding.Size);
				size_t Pos = Encoding.Offset;
				uint64_t First = 0;
				for(uint32_t Idx = 0; Idx < Encoding.Size; ++Idx) {
					First += ReadVarint(PackedSourceRanges, Pos);
					const uint64_t Last = First + ReadVarint(PackedSourceRanges, Pos), Point = ReadVarint(PackedSourceRanges, Pos);
					Result.push_back({First, Last, Point});
				}
				// 終了
				return;
			}
		);
		// 同じ表の共有の対応の返戻
		return Ranges[Table];
	}

	/**
	 * 固定した表から１文字を読む関数
	 * 表の範囲数 E に対し O(log E)
	 * @param Ranges 固定した表の文字対応
	 * @param Text 原文
	 * @param Pos 読む位置（読んだバイト列の後へ進める）
	 * @return 表に在るバイト列なら其の文字列（各コードポイントに１を加え２１ビットずつ格納する），無ければ０
	 */
	uint64_t ReadTableValue(const std::span<const EncodingRange> Ranges, const std::string_view Text, size_t &Pos) {
		uint64_t Key = 1;
		for(size_t Len = 1; Len < 5 && Pos < Text.size(); ++Len) {
			Key = Key << 8 | static_cast<unsigned char>(Text[Pos++]);
			const std::span<const EncodingRange>::iterator Bound = std::upper_bound(
				Ranges.begin(),
				Ranges.end(),
				Key,
				[](const uint64_t Key, const EncodingRange &Range) -> bool {
					// 範囲の先頭との比較結果の返戻
					return Key < Range.First;
				}
			);
			// 表に在るバイト列の文字列の返戻
			if(Bound != Ranges.begin() && Key <= std::prev(Bound)->Last) return std::prev(Bound)->Point + Key - std::prev(Bound)->First;
		}
		// 表に無いバイト列の返戻
		return 0;
	}

	/**
	 * 固定した表で短いバイト列の全体を読む関数
	 * バイト列の長さ B と表の範囲数 E に対し O(B log E)
	 * @param Ranges 固定した表の文字対応
	 * @param Bytes 読むバイト列
	 * @param Decoded UTF-8 の追記先（読めるかだけを確かめる場合は `nullptr`）
	 * @return 全てのバイトを読めれば `true`
	 * @throws std::bad_alloc 文字列のメモリーを確保出来ない場合
	 */
	bool DecodeTableBytes(const std::span<const EncodingRange> Ranges, const std::string_view Bytes, std::string *const Decoded) {
		for(size_t Pos = 0; Pos < Bytes.size();) {
			uint64_t Value = ReadTableValue(Ranges, Bytes, Pos);
			// 読取を完了出来ない場合の返戻
			if(!Value) return false;
			for(; Decoded && Value; Value >>= 21) TextEdit::EncodeUtf8(static_cast<char32_t>((Value & 0X1FFFFF) - 1), *Decoded);
		}
		// 全てのバイトを読めた事の返戻
		return true;
	}

	/**
	 * Unicode の名前から文字を取得する関数
	 * 固定した名前の表は最初の名前付きエスケープだけで展開する
	 * 固定した名前の総長 E と照会長 B に対し初回 O(E)，照合 O(B log E)
	 * @param Name 文字の名前
	 * @return 名前が有効ならコードポイント
	 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
	 */
	std::optional<char32_t> FindUnicodeName(const std::string_view Name) {
		static const std::vector<std::pair<std::string, char32_t>> Names = [] -> std::vector<std::pair<std::string, char32_t>> {
			const std::span<const unsigned char> Bytes = PackedUnicodeNames;
			std::vector<std::pair<std::string, char32_t>> Result;
			size_t Pos = 0;
			std::string Previous;
			while(Pos < Bytes.size()) {
				Previous.resize(ReadVarint(Bytes, Pos));
				while(Pos < Bytes.size() && Bytes[Pos]) Previous += static_cast<char>(Bytes[Pos++]);
				++Pos;
				Result.emplace_back(Previous, static_cast<char32_t>(ReadVarint(Bytes, Pos)));
			}
			// 前方一致で詰めた名前を戻した表の返戻
			return Result;
		}();
		std::string Upper(Name);
		for(char &Byte : Upper) if(Byte >= 'a' && Byte <= 'z') Byte -= 'a' - 'A';
		const std::vector<std::pair<std::string, char32_t>>::const_iterator Found = std::lower_bound(
			Names.begin(),
			Names.end(),
			Upper,
			[](const std::pair<std::string, char32_t> &Entry, const std::string &Key) -> bool {
				// 名前の辞書順の比較結果の返戻
				return Entry.first < Key;
			}
		);
		// 名前の照合結果の返戻
		if(Found == Names.end() || Found->first != Upper) return std::nullopt;
		// 名前の照合結果の返戻
		return Found->second;
	}

	/**
	 * GB18030 の４バイトの列を読む表かの判定関数（別名の表も同じ表を引く）
	 * 固定した名前の数 A に対し O(A)
	 * @param Table 固定したデコード表のインデックス
	 * @return GB18030 の表なら `true`
	 */
	bool IsGb18030Table(const uint32_t Table) {
		// 処理系の正準名の表との照合結果の返戻
		return std::ranges::any_of(
			EncodingAliases,
			[Table](const EncodingAlias &Alias) -> bool {
				// 正準名と表の一致の返戻
				return Alias.Name == "gb18030" && Alias.Table == Table;
			}
		);
	}

	/**
	 * バイト列のキーから元の表現を取り出す関数
	 * @param Key 長さを含むバイト列
	 * @return 元のバイト列
	 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
	 */
	std::string EncodingBytes(uint64_t Key) {
		// 終端の１ビット迄のバイト抽出
		std::string Bytes;
		while(Key > 1) {
			Bytes += static_cast<char>(Key & 0XFF);
			Key >>= 8;
		}
		std::reverse(Bytes.begin(), Bytes.end());
		// 原文順のバイト列の返戻
		return Bytes;
	}

	/**
	 * 固定した表で１文字を表すバイト列の取得関数
	 * 表の範囲数 E に対し O(E)
	 * @param Ranges 固定した表の文字対応
	 * @param Point 表す文字
	 * @return 表の順で最初のバイト列（表に無い文字は空）
	 * @throws std::bad_alloc 文字列のメモリーを確保出来ない場合
	 */
	std::string FindTableBytes(const std::span<const EncodingRange> Ranges, const char32_t Point) {
		for(const EncodingRange &Range : Ranges) {
			if(Point + 1 > Range.Point - 1 && Point + 1 < Range.Point + Range.Last - Range.First + 1) {
				// 範囲の中の文字のバイト列の返戻
				return EncodingBytes(Range.First + Point + 1 - Range.Point);
			}
		}
		// 表に無い文字の返戻
		return {};
	}

	/**
	 * １文字だけを表す UTF-7 の base64 の列の生成関数
	 * O(1)
	 * @param Point 表す文字
	 * @return 閉じる「-」の無い列
	 * @throws std::bad_alloc 文字列のメモリーを確保出来ない場合
	 */
	std::string SpellUtf7(const char32_t Point) {
		std::string Spelling = "+";
		const char32_t Units[]{Point > 0XFFFF ? 0XD7C0 + (Point >> 10) : Point, 0XDC00 | Point & 0X3FF}; // UTF-16 の符号単位（上位・下位のサロゲート）
		uint32_t Pending = 0, Width = 0;
		for(size_t Idx = 0; Idx < (Point > 0XFFFF ? 2 : 1); ++Idx) {
			Pending = Pending << 16 | Units[Idx];
			for(Width += 16; Width > 5; Width -= 6) Spelling += Utf7Digits[Pending >> Width - 6 & 0X3F]; // １６ビットの符号単位を６ビットずつ base64 の字へ
		}
		if(Width) Spelling += Utf7Digits[Pending << 6 - Width & 0X3F]; // 残りのビットは０で埋めた６ビット
		// 生成した列の返戻
		return Spelling;
	}

	/**
	 * 文字集合と同じ対応を持つエンコーディングの表の取得関数
	 * 固定した名前の数 A に対し O(A)，表の範囲数 E の初回の展開は O(E)
	 * @param Codec 表を持つエンコーディングの処理系の名前
	 * @return 文字対応の表（登録の無い名前は空）
	 * @throws std::bad_alloc 対応表のメモリーを確保出来ない場合
	 */
	std::span<const EncodingRange> FindCodecRanges(const std::string_view Codec) {
		const EncodingAlias *const Alias = std::ranges::find_if(
			EncodingAliases,
			[Codec](const EncodingAlias &Entry) -> bool {
				// 処理系の名前との一致の返戻
				return Entry.Registry == EncodingRegistry::Python && Entry.Name == Codec;
			}
		);
		// 登録した名前の表の返戻
		return Alias == std::end(EncodingAliases) ? std::span<const EncodingRange>() : GetEncodingRanges(Alias->Table);
	}
} // namespace

/**
 * 処理系の名前から読取経路を取得する関数
 * @param Registry 宣言の名前とデコードの対応を定める処理系
 * @param Label 宣言の名前
 * @return 受理する名前なら其の読取経路
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 */
std::optional<SourceEncoding> SourceEncoding::Find(const EncodingRegistry Registry, const std::string_view Label) {
	// 処理系毎の名前の正規化
	std::string Name(Label);
	ToLowerAscii(Name);
	if(Registry == EncodingRegistry::Python) {
		std::string Normalized;
		bool HasSeparator = false;
		for(const char Byte : Name) {
			if(Byte == '_' || Byte == '-') HasSeparator = !Normalized.empty();
			else {
				if(HasSeparator) Normalized += '-';
				HasSeparator = false;
				Normalized += Byte;
			}
		}
		Name = std::move(Normalized);
		if(Name == "iso-latin-1") Name = "iso-8859-1";
	} else if(Registry == EncodingRegistry::Ruby && Name.starts_with("utf-8")) Name = "utf-8"; // 処理系は UTF-8 で始まる名前を接尾辞に依らず UTF-8 のバイト列と読む
	SourceEncoding Encoding;
	Encoding.Registry = Registry;
	if(Registry == EncodingRegistry::Ruby && Name == "cesu-8") {
		Encoding.Name = Name;
		Encoding.Kind = DecodeKind::Special;
		// 確定したエンコーディングの返戻
		return Encoding;
	}
	if(
		Name == "utf-8" || Name == "cp65001" ||
		Registry == EncodingRegistry::Python && (Name == "utf8" || Name == "u8" || Name == "utf") ||
		Registry == EncodingRegistry::Ruby &&
		(Name == "utf8-docomo" || Name == "utf8-kddi" || Name == "utf8-mac" || Name == "utf8-softbank")
	) {
		Encoding.Name = "utf-8";
		Encoding.Kind = DecodeKind::Utf8;
		// 確定したエンコーディングの返戻
		return Encoding;
	}
	std::string AliasName = Name;
	if(Registry == EncodingRegistry::Python) std::ranges::replace(AliasName, '.', '-');
	for(const EncodingAlias &Alias : EncodingAliases) {
		if((Alias.Name == Name || Alias.IsRegistryAlias && Alias.Name == AliasName) && Alias.Registry == Registry) {
			Encoding.Name = Name;
			Encoding.Table = Alias.Table;
			// 処理系の固定した対応の返戻
			return Encoding;
		}
	}
	if(Registry == EncodingRegistry::Python) {
		for(const SpecialAlias &Alias : SpecialAliases) if(Name == Alias.Name || Alias.IsRegistryAlias && AliasName == Alias.Name) {
			Encoding.Name = Alias.Canonical == "utf-8-sig" ? "utf-8" : Alias.Canonical;
			Encoding.Kind = Encoding.Name == "utf-8" ? DecodeKind::Utf8 : DecodeKind::Special;
			// 確定したエンコーディングの返戻
			return Encoding;
		}
	}
	// 未登録の名前の返戻
	return std::nullopt;
}

/**
 * 不透明なバイトを表す字の元のバイトへ戻す関数
 * 本文長 B に対し O(B)
 * @param Text 不透明なバイトを字で表したテキスト
 * @param Base 不透明なバイトを表す字の先頭
 * @return 元の不透明なバイトを含むテキスト
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 */
std::string SourceEncoding::RestoreOpaqueBytes(const std::string_view Text, const char32_t Base) {
	std::string Output;
	for(size_t Pos = 0; Pos < Text.size();) {
		const size_t Start = Pos;
		char32_t Point = 0;
		if(!TextEdit::IsUtf8Decoded(Text, Pos, Point)) Pos = Start + 1;
		if(Point >= Base && Point - Base < 0X80) Output += static_cast<char>(Point - Base + 0X80);
		else Output += Text.substr(Start, Pos - Start);
	}
	// 元の表現へ戻したテキストの返戻
	return Output;
}

/**
 * 不透明なバイトの読取経路の構築関数（整形仕様 5.1.1）
 * UTF-8 として不正なバイト列の各バイトを，原文の有効な UTF-8 の文字に無い字の範囲の１文字として読む
 * 原文長 B に対し O(B)
 * @param Text 原文（先頭の BOM を除く）
 * @return 不正なバイトだけを１文字ずつ保つ経路（字の範囲を全て原文が使えば無）
 */
std::optional<SourceEncoding> SourceEncoding::Opaque(const std::string_view Text) {
	const char32_t Base = ChooseOpaqueBase(Text);
	// 原文が全ての候補の範囲を使う事の返戻
	if(!Base) return std::nullopt;
	// 不透明な読取指定の構築
	SourceEncoding Encoding;
	Encoding.Kind = DecodeKind::Opaque;
	Encoding.OpaqueBase = Base;
	// 不透明な読取経路の返戻
	return Encoding;
}

/**
 * 不透明なバイトを表す字の範囲の選択関数（整形仕様 5.1.1）
 * 原文長 B に対し O(B)
 * @param Text 原文（UTF-8 として不正なバイトは数えない）
 * @return 有効な UTF-8 の文字が使わない最初の候補の範囲の先頭（全て使えば０）
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
char32_t SourceEncoding::ChooseOpaqueBase(const std::string_view Text) {
	// テキストの有効な文字が使う候補の範囲
	std::array<bool, std::size(OpaqueBases)> Used{};
	for(size_t Pos = 0; Pos < Text.size();) {
		if(!(Pos & 0XFFF)) ParserAllocator::CheckInterruption(); // 中断確認を間引く下位１２ビット
		const size_t Start = Pos;
		char32_t Point = 0;
		if(!TextEdit::IsUtf8Decoded(Text, Pos, Point)) {
			Pos = Start + 1;
			continue;
		}
		for(size_t Idx = 0; Idx < Used.size(); ++Idx) {
			Used[Idx] = Used[Idx] || Point >= OpaqueBases[Idx] && Point - OpaqueBases[Idx] < 0X80;
		}
	}
	const std::array<bool, std::size(OpaqueBases)>::const_iterator Free = std::ranges::find(Used, false);
	// 使われない最初の範囲の返戻
	return Free == Used.end() ? 0 : OpaqueBases[Free - Used.begin()];
}

/**
 * 不透明なバイトを表す字の読取関数
 * O(1)
 * @param Text 内部の文字
 * @param Pos 読む位置（不透明なバイトを表す字なら其の字の後へ進める）
 * @return 字が表す元のバイト（不透明なバイトを表す字でなければ無）
 */
std::optional<char> SourceEncoding::ReadStandIn(const std::string_view Text, size_t &Pos) const {
	size_t Next = Pos;
	char32_t Point = 0;
	// 不透明なバイトを読まない経路と，其の範囲の外の字の返戻
	if(!OpaqueBase || !TextEdit::IsUtf8Decoded(Text, Next, Point) || Point < OpaqueBase || Point - OpaqueBase > 0X7F) {
		return std::nullopt;
	}
	Pos = Next;
	// 元のバイトの返戻
	return static_cast<char>(Point - OpaqueBase + 0X80);
}

/**
 * 不透明なバイトを表す字の先頭の取得関数
 * @return 不透明なバイトの 0x80 を表す字（不透明なバイトを読まない経路は０）
 */
char32_t SourceEncoding::GetOpaqueBase() const {
	// 字の範囲の先頭の返戻
	return OpaqueBase;
}

/**
 * BOM 付の UTF-16，UTF-32 のデコード関数
 * 原文長 B に対し O(B)
 * @param Text BOM を含む原文
 * @param Output UTF-8 の格納先
 * @param Offsets 各文字境界の元のバイト位置の格納先
 * @return BOM と文字列が有効なら `true`
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 */
bool SourceEncoding::DecodeWide(
	const std::string_view Text,
	std::string &Output,
	std::vector<std::pair<uint32_t, uint32_t>> &Offsets
) {
	// 長い BOM を先に照合し，UTF-16 の先頭との重なりを除く
	const bool IsLittle = Text.starts_with("\xFF\xFE");
	const size_t Unit =
	Text.starts_with(std::string_view("\xFF\xFE\0\0", 4)) || Text.starts_with(std::string_view("\0\0\xFE\xFF", 4)) ? 4 : 2;
	size_t Pos = Unit;
	Offsets.emplace_back(0, static_cast<uint32_t>(Pos));
	const auto ReadUnit = [&] -> char32_t {
		// エンディアンに従う固定幅の読取
		char32_t Point = 0;
		for(size_t Idx = 0; Idx < Unit; ++Idx) {
			Point |= static_cast<char32_t>(static_cast<unsigned char>(Text[Pos + Idx])) << (IsLittle ? Idx : Unit - Idx - 1) * 8;
		}
		Pos += Unit;
		// 読み進めた文字の返戻
		return Point;
	}; // 固定幅の文字の読取
	while(Pos < Text.size()) {
		// 読取を完了出来ない場合の返戻
		if(Text.size() - Pos < Unit) return false;
		char32_t Point = ReadUnit();
		if(Unit == 2 && Point > 0XD7FF && Point < 0XDC00) {
			// 読取を完了出来ない場合の返戻
			if(Text.size() - Pos < Unit) return false;
			const char32_t Tail = ReadUnit();
			// 読取を完了出来ない場合の返戻
			if(Tail < 0XDC00 || Tail > 0XDFFF) return false;
			Point = 0X10000 + (Point - 0XD800 << 10) + Tail - 0XDC00;
		}
		// 読取を完了出来ない場合の返戻
		if(Point > 0X10FFFF || Point > 0XD7FF && Point < 0XE000) return false;
		TextEdit::EncodeUtf8(Point, Output);
		Offsets.emplace_back(static_cast<uint32_t>(Output.size()), static_cast<uint32_t>(Pos));
	}
	// 全ての文字境界が成立した事の返戻
	return true;
}

/**
 * 同じ文字の表現と出現順の記録関数
 * 新しい文字列は，書出が最長一致で照合する前方の木へも加える
 * 文字列の長さ B に対し O(B)
 * @param Text デコードした文字列
 * @param Bytes 同じ文字列を表した元のバイト列
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 */
void SourceEncoding::RecordRun(const std::string_view Text, const std::string_view Bytes) {
	const auto [Found, Added] = Storage->RunIdx.try_emplace(std::string(Text), Storage->Runs.size());
	if(Added) {
		Storage->Runs.push_back({std::string(Text), {}, {}, {}});
		std::vector<RunNode> &Tree = Storage->RunTree;
		if(Tree.empty()) Tree.emplace_back();
		uint32_t Node = 0;
		for(const char Byte : Text) {
			const auto [Edge, IsNew] = Tree[Node].Next.try_emplace(static_cast<unsigned char>(Byte), static_cast<uint32_t>(Tree.size()));
			Node = Edge->second;
			if(IsNew) Tree.emplace_back();
		}
		Tree[Node].Match = Found->second;
		Storage->LongestRun = std::max(Storage->LongestRun, Text.size());
	}
	OriginalRun &Run = Storage->Runs[Found->second];
	const auto [Spelling, IsNew] = Run.ByteIdx.try_emplace(std::string(Bytes), static_cast<uint32_t>(Run.Bytes.size()));
	if(IsNew) Run.Bytes.emplace_back(Bytes);
	if(!Run.Sequence.empty() && Run.Sequence.back().first == Spelling->second) ++Run.Sequence.back().second;
	else Run.Sequence.emplace_back(Spelling->second, 1);
	// 終了
	return;
}

/**
 * 元のバイト列毎に異なる文字への読替関数
 * Ruby は文字列リテラルと識別子を原文のバイト列の儘で扱う為，同じ文字に読める別のバイト列を別の文字として読む
 * 既に別のバイト列が読んだ文字，ASCII へ読める複数バイトの列，複数の文字と合成の文字へ読める列は，入力毎に固有の私用面の文字へ読む
 * 私用面の文字は U+100000 から順に割り当て，U+10FF00 からの文字は２文字目と組んで続きを表す先頭の文字とする
 * O(1)
 * @param Bytes 元のバイト列
 * @param Points 表から読んだ文字（私用面へ読んだ場合は其の文字へ置き換える）
 * @param Count 表から読んだ文字数（私用面へ読んだ場合は其の文字数へ置き換える）
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 */
void SourceEncoding::ReadOwnSpelling(const std::string &Bytes, std::array<char32_t, 3> &Points, size_t &Count) {
	if(Count == 1 && Points[0] < SyntheticPointStart && (Points[0] > 0X7F || Bytes.size() == 1)) {
		const auto [Found, Added] = Storage->Spellings.try_emplace(Points[0], Bytes);
		// 他のバイト列が読んで居ない文字の終了
		if(Added || Found->second == Bytes) return;
	}
	// 異なる１バイトの列は 256 個迄で，其の他の列は２バイト以上を占める為，入力の上限内の列は全て私用面の文字か其の組へ読める
	static_assert(0X100 + MaxInputBytes / 2 < 0XFF00 + (0X10FFFE - 0X10FF00) * 0XFFFE);
	auto [Found, Added] = Storage->PrivatePoints.try_emplace(Bytes);
	if(Added) {
		const size_t Ordinal = Storage->PrivatePoints.size() - 1;
		if(Ordinal < 0XFF00) {
			Found->second = {static_cast<char32_t>(0X100000 + Ordinal), 0};
			Storage->Spellings.try_emplace(Found->second.first, Bytes);
		} else {
			const size_t Pair = Ordinal - 0XFF00;
			Found->second = {static_cast<char32_t>(0X10FF00 + Pair / 0XFFFE), static_cast<char32_t>(0X100000 + Pair % 0XFFFE)};
		}
	}
	Points = {Found->second.first, Found->second.second, 0};
	Count = Found->second.second ? 2 : 1;
	// 終了
	return;
}

/**
 * １つのバイト列の文字へのデコード関数
 * 不透明な文字・UTF-8・固定した表の何れかで１つのバイト列を読み，其の元の表現と出現順を記録する
 * 固定した表の範囲数 E に対し O(log E)
 * @param Text 原文
 * @param Pos 読む位置（読んだバイト列の後へ進める）
 * @param Points 読んだ文字の格納先
 * @param Count 読んだ文字数の格納先
 * @param ShouldRecord 元の表現と出現順を記録するか（偽は書いたバイトの読直で，Ruby の読替に要る対応だけを記録する）
 * @return バイト列が有効なら `true`
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 */
bool SourceEncoding::ReadChar(
	const std::string_view Text,
	size_t &Pos,
	std::array<char32_t, 3> &Points,
	size_t &Count,
	const bool ShouldRecord
) {
	if(Kind != DecodeKind::Opaque && !Storage) Storage = std::make_unique<SourceSpellings>();
	const size_t Start = Pos;
	uint64_t Value = 0;
	if(Kind == DecodeKind::Opaque) {
		// UTF-8 の文字は其の儘，不正なバイト列の各バイトは字の範囲の１文字として読む
		char32_t Point = 0;
		if(!TextEdit::IsUtf8Decoded(Text, Pos, Point)) Point = OpaqueBase + static_cast<unsigned char>(Text[Pos++]) - 0X80;
		Value = Point + 1;
	} else if(Kind == DecodeKind::Utf8) {
		char32_t Point = 0;
		// 読取を完了出来ない場合の返戻
		if(!TextEdit::IsUtf8Decoded(Text, Pos, Point)) return false;
		Value = Point + 1;
	} else {
		Value = ReadTableValue(GetEncodingRanges(Table), Text, Pos);
		if(!Value && Pos - Start == 4 && IsGb18030Table(Table)) {
			const auto Byte = [&](const size_t Idx) -> uint32_t {
				// デコードした値の返戻
				return static_cast<unsigned char>(Text[Start + Idx]);
			};
			if(
				Byte(0) > 0X80 && Byte(0) < 0XFF && Byte(1) > 0X2F && Byte(1) < 0X3A && Byte(2) > 0X80 && Byte(2) < 0XFF && Byte(3) > 0X2F &&
				Byte(3) < 0X3A
			) {
				const uint64_t Pointer = ((Byte(0) - 0X81) * 10 + Byte(1) - 0X30) * 1260 + (Byte(2) - 0X81) * 10 + Byte(3) - 0X30;
				const EncodingRange *const Bound = std::upper_bound(
					std::begin(Gb18030Ranges),
					std::end(Gb18030Ranges),
					Pointer,
					[](const uint64_t Key, const EncodingRange &Range) -> bool {
						// デコードした値の返戻
						return Key < Range.First;
					}
				);
				if(Bound != std::begin(Gb18030Ranges) && Pointer <= std::prev(Bound)->Last) {
					Value = std::prev(Bound)->Point + Pointer - std::prev(Bound)->First + 1;
				}
			}
		}
		// 読取を完了出来ない場合の返戻
		if(!Value) return false;
	}
	const std::string Bytes(Text.substr(Start, Pos - Start));
	Points = {};
	Count = 0;
	for(; Value; Value >>= 21) Points[Count++] = static_cast<char32_t>((Value & 0X1FFFFF) - 1);
	if(Registry == EncodingRegistry::Ruby) ReadOwnSpelling(Bytes, Points, Count);
	else if(ShouldRecord && Kind != DecodeKind::Opaque) Storage->Spellings.try_emplace(Points[0], Bytes);
	if(ShouldRecord && Kind != DecodeKind::Opaque) {
		std::string Run;
		for(size_t Idx = 0; Idx < Count; ++Idx) TextEdit::EncodeUtf8(Points[Idx], Run);
		RecordRun(Run, Bytes);
	}
	// 読んだ事の返戻
	return true;
}

/**
 * 宣言又は不透明な文字の境界に従うデコード関数
 * 読めない字を代用する場合は，其の字を代用の字１つとして記録せずに書き，次のバイトから読み続ける
 * 原文長 B と固定した表の範囲数 E に対し O(B log E)
 * @param Text 原文
 * @param Output UTF-8 の格納先
 * @param Offsets 文字境界と原文位置の対応の格納先
 * @param CanSubstitute 読めない字を代用の字にして読み続けるか（偽は読めない字で読み終える）
 * @return 全ての文字が有効なら `true`
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
bool SourceEncoding::Decode(
	const std::string_view Text,
	std::string &Output,
	std::vector<std::pair<uint32_t, uint32_t>> &Offsets,
	const bool CanSubstitute
) {
	if(Kind != DecodeKind::Opaque && !Storage) Storage = std::make_unique<SourceSpellings>();
	// デコードした値の返戻
	if(Kind == DecodeKind::Special) return DecodeSpecial(Text, Output, Offsets, CanSubstitute);
	const auto Record = [&](const size_t Position, const size_t Raw) -> void {
		if(Offsets.empty() || Position - Offsets.back().first + Offsets.back().second != Raw) {
			Offsets.emplace_back(static_cast<uint32_t>(Position), static_cast<uint32_t>(Raw));
		}
		// 終了
		return;
	}; // 傾きが変わる位置だけの記録
	// 位置対応の準備
	Record(0, 0);
	bool IsValid = true;
	for(size_t Pos = 0; Pos < Text.size();) {
		if(!(Pos & 0XFFF)) ParserAllocator::CheckInterruption();
		const size_t Start = Pos;
		std::array<char32_t, 3> Points{};
		size_t Count = 0;
		if(!ReadChar(Text, Pos, Points, Count, true)) {
			// 読取を完了出来ない場合の返戻
			if(!CanSubstitute) return false;
			IsValid = false;
			Pos = Start + 1;
			Points[0] = ReplacementPoint;
			Count = 1;
		}
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			const size_t Begin = Output.size();
			TextEdit::EncodeUtf8(Points[Idx], Output);
			for(size_t At = Begin + 1; At < Output.size(); ++At) Record(At, Start);
		}
		Record(Output.size(), Pos);
	}
	// 全文字の読取の有効性の返戻
	return IsValid;
}

/**
 * 同じ読みで別の文字列を読む経路の複製関数
 * Ruby は原文のバイト列毎に割り当てた文字（読替の対応）だけを引き継ぎ，同じ文字列に読める事を元のバイト列と一致する事と同値にし，其の他は原文の対応を使わない
 * Ruby の原文の読替の対応の大きさ R に対し O(R)
 * @return 名前・表・経路・処理系が同じ経路
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 */
SourceEncoding SourceEncoding::CopyReading() const {
	SourceEncoding Copy;
	Copy.Name = Name;
	Copy.Table = Table;
	Copy.Kind = Kind;
	Copy.Registry = Registry;
	Copy.OpaqueBase = OpaqueBase;
	if(Registry == EncodingRegistry::Ruby && Storage) {
		Copy.Storage = std::make_unique<SourceSpellings>();
		Copy.Storage->Spellings = Storage->Spellings;
		Copy.Storage->PrivatePoints = Storage->PrivatePoints;
	}
	// 複製した経路の返戻
	return Copy;
}

/**
 * 状態又はエスケープを持つエンコーディングの，１文字だけを表すバイト列の生成関数
 * 切替を要する文字は ASCII の状態へ戻して終え，前後の文字に依らずに読める綴りとする
 * 固定した表の範囲数 E に対し O(E)
 * @param Point 表す文字
 * @return 表すバイト列（表せない文字は空）
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 */
std::string SourceEncoding::SpellPoint(const char32_t Point) const {
	const bool IsUtf7 = Name == "utf-7", IsHz = Name == "hz", IsIso2022 = Name.starts_with("iso2022");
	if(Point < 0X80) {
		// 切替・エスケープを始める字の綴りの返戻
		if(IsUtf7 && Point == '+') return "+-";
		// 切替・エスケープを始める字の綴りの返戻
		if(IsHz && Point == '~') return "~~";
		// 切替・エスケープを始める字の綴りの返戻
		if(Name == "unicode-escape" && Point == '\\') return "\\\\";
		// 単独では切替の開始と読まれる ESC を除く，１バイトの儘書く字の返戻
		return IsIso2022 && Point == 0X1B ? std::string() : std::string(1, static_cast<char>(Point));
	}
	// 切替を含む列の返戻
	if(IsUtf7) return SpellUtf7(Point);
	if(Name == "unicode-escape" || Name == "raw-unicode-escape") {
		std::string Spelling = Point > 0XFFFF ? "\\U" : "\\u";
		for(int Shift = Point > 0XFFFF ? 28 : 12; Shift > -1; Shift -= 4) Spelling += "0123456789abcdef"[Point >> Shift & 0XF];
		// エスケープの返戻
		return Spelling;
	}
	// 切替もエスケープも持たないエンコーディングの返戻
	if(!IsHz && !IsIso2022) return {};
	// ２バイトの文字集合 (GB2312, KS X 1001, JIS X 0208) の文字は，同じ対応を持つ EUC の２バイトの最上位のビットを除いて書く
	const bool IsKorean = Name == "iso2022_kr";
	std::string Bytes = FindTableBytes(FindCodecRanges(IsHz ? "gb2312" : IsKorean ? "euc-kr" : "euc-jp"), Point);
	// 文字集合に無い文字の返戻
	if(Bytes.size() != 2 || static_cast<unsigned char>(Bytes.front()) < 0XA1) return {};
	for(char &Byte : Bytes) Byte = static_cast<char>(Byte & 0X7F);
	// 文字集合の切替で挟んだ文字の返戻
	return (IsHz ? "~{" : IsKorean ? "\x1B$)C\x0E" : "\x1B$B") + Bytes + (IsHz ? "~}" : IsKorean ? "\x0F" : "\x1B(B");
}

/**
 * １文字の出力の表現への変換関数
 * 入力に在る文字は其の元のバイト列で，其の他の文字はエンコーディングの定義に従って書く
 * 固定した表の範囲数 E に対し O(E)
 * @param Point 変える文字
 * @param Output バイト列の追記先（表せない文字では変えない）
 * @return 表せる文字なら `true`
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 */
bool SourceEncoding::EncodePoint(const char32_t Point, std::string &Output) const {
	if(Kind == DecodeKind::Opaque || Kind == DecodeKind::Utf8 || Name == "utf-8-sig" || Name == "idna" || Name == "cesu-8") {
		TextEdit::EncodeUtf8(Point, Output);
		// UTF-8 の綴りで書いた事の返戻
		return true;
	}
	std::string Bytes = Kind == DecodeKind::Special && Point < 0X80 ? SpellPoint(Point) : std::string();
	if(Bytes.empty() && Storage) {
		if(
			const std::unordered_map<char32_t, std::string>::const_iterator Found = Storage->Spellings.find(Point);
			Found != Storage->Spellings.end()
		) Bytes = Found->second;
	}
	if(Bytes.empty()) Bytes = Kind == DecodeKind::Special ? SpellPoint(Point) : FindTableBytes(GetEncodingRanges(Table), Point);
	Output += Bytes;
	// 表せる文字かの返戻
	return !Bytes.empty();
}

/**
 * 内部の文字を全て表せるかの判定関数（整形仕様 5.1.1）
 * 文字数 N と固定した表の範囲数 E に対し O(N E)
 * @param Text 内部の文字
 * @return 全ての文字を此のエンコーディングで書けるなら `true`
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 */
bool SourceEncoding::CanEncode(const std::string_view Text) const {
	// 全体の変換で全ての文字を表すエンコーディングの返戻
	if(Name == "punycode") return true;
	std::string Bytes;
	for(size_t Pos = 0; Pos < Text.size();) {
		char32_t Point = 0;
		// 表せない文字を含む事の返戻
		if(!TextEdit::IsUtf8Decoded(Text, Pos, Point) || !EncodePoint(Point, Bytes)) return false;
	}
	// 全ての文字を表せる事の返戻
	return true;
}

/**
 * 書出の準備のコンストラクター
 * 元の文字列を照合する木は入力のデコードが作った物を共有する
 * O(1)（Ruby の読直は原文の読替の対応の大きさ R に対し O(R)）
 * @param Value 出力のエンコーディングと読み
 * @param Bytes 出力のエンコーディングのバイト列の格納先
 * @param Size 書く内部の文字のバイト数
 * @param ShouldRead 書いたバイトを選んだ読みで読み直すか
 * @throws std::bad_alloc 読直の状態のメモリーを確保出来ない場合
 */
OutputEncoding::Writer::Writer(const OutputEncoding &Value, std::string &Bytes, const size_t Size, const bool ShouldRead) :
Spec(Value), Output(Bytes) {
	const SourceEncoding *const Encoding = Spec.Encoding.get();
	IsLead = !ShouldRead;
	IsVerbatim = !Encoding && (Spec.Reading != ReadingKind::Declared || IsLead);
	// 内部の文字を其の儘書く出力の終了
	if(IsVerbatim) return;
	TextEnd = Size - std::min(Spec.DataSize, Size);
	IsWhole = Encoding && Encoding->Name == "punycode";
	// 読み直さない先頭のバイト列の終了
	if(IsLead) return;
	const auto AddReader = [this](SourceEncoding Decoder) -> void {
		IsWhole = IsWhole || Decoder.Kind == SourceEncoding::DecodeKind::Special;
		Readers.push_back({std::move(Decoder), {}, 0, 0, true, true});
		// 終了
		return;
	}; // 読直の状態の追加
	if(Spec.Reading == ReadingKind::Output) AddReader(Encoding->CopyReading());
	else if(Spec.Reading == ReadingKind::Declared) AddReader(Spec.Declared->CopyReading());
	else {
		// UTF-8 の読みと，UTF-8 として不正な場合の不透明なバイトの読みを同時に進める
		SourceEncoding Utf8;
		Utf8.Kind = SourceEncoding::DecodeKind::Utf8;
		AddReader(std::move(Utf8));
		if(Encoding && Encoding->HasOpaqueBytes()) AddReader(Encoding->CopyReading());
	}
	// 終了
	return;
}

/**
 * 内部の文字の追記先の取得関数
 * @return 追記した文字を `Flush` で出力へ変える格納先（其の儘書く出力では出力其の物）
 */
std::string &OutputEncoding::Writer::GetBuffer() {
	// 追記先の返戻
	return IsVerbatim ? Output : Pending;
}

/**
 * 書いた内部の文字のバイト数の取得関数
 * @return 追記した内部の文字のバイト数
 */
size_t OutputEncoding::Writer::GetLength() const {
	// 追記した長さの返戻
	return IsVerbatim ? Output.size() : Consumed + Pending.size();
}

/**
 * １文字又は元の文字列の変換関数
 * 元の文字列の最長一致を先に照合し，其の他の文字は出力のエンコーディングの表現へ変える
 * 最長の元の文字列の長さ L と固定した表の範囲数 E に対し O(L + E)
 * @param Text 変える内部の文字（其の後の照合に要る文字を含む）
 * @param Pos 変える位置（変えた文字の後へ進める）
 * @throws FormatLimitExceeded 文字を出力のエンコーディングで表せない場合（フォーマッターの不具合）
 * @throws std::bad_alloc 出力又は読直の状態のメモリーを確保出来ない場合
 */
void OutputEncoding::Writer::Step(const std::string_view Text, size_t &Pos) {
	const SourceEncoding *const Encoding = Spec.Encoding.get();
	const size_t Start = Pos;
	size_t OutputStart = Output.size();
	if(!Encoding || Encoding->Name == "punycode") {
		// UTF-8 の儘書く文字と，全体で変換する文字（全体の変換は ASCII の文字を其の順で先頭に書く為，先頭のバイト列は其の文字だけを書く）
		Pos = Text.size();
		if(!Encoding) Output.append(Text);
		else if(IsLead) for(const char Byte : Text) if(static_cast<unsigned char>(Byte) < 0X80) Output += Byte;
	} else if(
		(Encoding->Name == "unicode-escape" || Encoding->Name == "utf-7" || Encoding->Name == "raw-unicode-escape") && Text[Pos] == '\n'
	) {
		Output += '\n';
		++Pos;
	// 不透明なバイトを表す字は元のバイトで書く（整形仕様 5.1.1）
	} else if(const std::optional<char> Opaque = Encoding->ReadStandIn(Text, Pos)) Output += *Opaque;
	else {
		size_t Match = std::string::npos;
		if(Encoding->Storage && !Encoding->Storage->RunTree.empty()) {
			const std::vector<SourceEncoding::RunNode> &RunTree = Encoding->Storage->RunTree;
			uint32_t Node = 0;
			for(size_t Idx = Pos; Idx < Text.size(); ++Idx) {
				const std::unordered_map<unsigned char, uint32_t>::const_iterator Found =
				RunTree[Node].Next.find(static_cast<unsigned char>(Text[Idx]));
				if(Found == RunTree[Node].Next.end()) break;
				Node = Found->second;
				if(RunTree[Node].Match != std::string::npos) Match = RunTree[Node].Match;
			}
		}
		if(Match != std::string::npos) {
			// 元の文字列は出現順の元の表現で書く
			const SourceEncoding::OriginalRun &Run = Encoding->Storage->Runs[Match];
			std::pair<size_t, uint32_t> &Use = Used[Match];
			const size_t Part = std::min(Use.first, Run.Sequence.size() - 1);
			Output += Run.Bytes[Run.Sequence[Part].first];
			if(Use.first < Run.Sequence.size() && ++Use.second == Run.Sequence[Part].second) {
				++Use.first;
				Use.second = 0;
			}
			Pos += Run.Text.size();
		} else {
			char32_t Point = 0;
			if(!TextEdit::IsUtf8Decoded(Text, Pos, Point) || !Encoding->EncodePoint(Point, Output)) {
				// 表せない文字の不具合の送出
				throw FormatLimitExceeded("the output has a character outside the input encoding", FailureReason::FormatterDefect);
			}
		}
	}
	// UTF-7 の閉じない base64 の列に続けて base64 の字か「-」を書く時は，先に列を閉じる「-」を書く
	if(Encoding && Encoding->Name == "utf-7" && Output.size() > OutputStart) {
		if(IsShiftOpen && (Output[OutputStart] == '-' || Utf7Digits.find(Output[OutputStart]) != std::string_view::npos)) {
			Output.insert(OutputStart++, 1, '-');
		}
		IsShiftOpen = Output[OutputStart] == '+' && Output.back() != '-';
	}
	// 変えた文字を読直へ渡す
	const std::string_view Char = Text.substr(Start, Pos - Start);
	if(IsWhole) Whole.append(Char);
	for(Reader &Target : Readers) if(Target.IsSame && Target.Decoder.Kind != SourceEncoding::DecodeKind::Special) {
		Target.Written.append(Char);
	}
	// 終了
	return;
}

/**
 * 書いたバイトの読直関数
 * 選んだ読みで出力のバイトを読み，書いた文字と比べる（状態又はエスケープを持つ読みは，実行停止後のデータの前の文字列を書き終えた後に全体を読む）
 * 読むバイト数 B と固定した表の範囲数 E に対し O(B log E)
 * @param Target 読直の状態
 * @param IsLast 実行停止後のデータの前の文字列を書き終えたか（偽は後の文字と組み得る末尾の４バイトを読まない）
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void OutputEncoding::Writer::Advance(Reader &Target, const bool IsLast) {
	const size_t End = OutputEnd == std::string::npos ? Output.size() : OutputEnd;
	if(Target.Decoder.Kind == SourceEncoding::DecodeKind::Special) {
		// 全体を読む読みの終了
		if(!IsLast) return;
		std::string Decoded;
		std::vector<std::pair<uint32_t, uint32_t>> Offsets;
		Target.IsValid = Target.Decoder.Decode(std::string_view(Output).substr(0, End), Decoded, Offsets, false);
		Target.IsSame = Target.IsValid && Decoded == Whole;
		// 終了
		return;
	}
	const std::string_view Text(Output.data(), End);
	std::string Read;
	// UTF-8 として不正かは，書いた文字と食い違った後も最後迄確かめる
	while(Target.IsValid && Target.Pos < End && (IsLast || End - Target.Pos > 3)) {
		if(!(Target.Pos & 0XFFF)) ParserAllocator::CheckInterruption();
		std::array<char32_t, 3> Points{};
		size_t Count = 0;
		if(!Target.Decoder.ReadChar(Text, Target.Pos, Points, Count, false)) {
			Target.IsValid = false;
			break;
		}
		if(!Target.IsSame) continue;
		Read.clear();
		for(size_t Idx = 0; Idx < Count; ++Idx) TextEdit::EncodeUtf8(Points[Idx], Read);
		if(Target.Written.compare(Target.WrittenPos, Read.size(), Read)) {
			Target.IsSame = false;
			Target.Written.clear();
			Target.WrittenPos = 0;
		} else Target.WrittenPos += Read.size();
	}
	if(Target.WrittenPos > 0XFFF && Target.WrittenPos * 2 > Target.Written.size()) {
		Target.Written.erase(0, Target.WrittenPos);
		Target.WrittenPos = 0;
	}
	// 読み残した書いた文字は読みと食い違う
	if(IsLast && Target.WrittenPos != Target.Written.size()) Target.IsSame = false;
	// 終了
	return;
}

/**
 * 実行停止後のデータの前の文字列の確定関数
 * 全体で変換するエンコーディングの文字列を書き，読直を其の文字列の終わり迄進める
 * 書いた文字列の長さ B と固定した表の範囲数 E に対し O(B log E)（全体で変換・読直する経路は O(B log B + B log E)）
 * @throws FormatLimitExceeded 文字を出力のエンコーディングで表せない場合（フォーマッターの不具合）
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void OutputEncoding::Writer::EndText() {
	if(Spec.Encoding && Spec.Encoding->Name == "punycode") {
		// 先頭のバイト列は，書いた ASCII の文字を全体の変換で置き換える
		if(IsLead) Output.clear();
		if(!EncodePunycode(Whole, Output)) {
			// 表せない文字の不具合の送出
			throw FormatLimitExceeded("the output has a character outside the input encoding", FailureReason::FormatterDefect);
		}
	}
	OutputEnd = Output.size();
	for(Reader &Target : Readers) Advance(Target, true);
	// 終了
	return;
}

/**
 * 追記した内部の文字の変換関数
 * 後の文字と照合し得る末尾を残し，其の前の文字を出力のエンコーディングへ変え，書いたバイトを読み直す
 * 変える文字のバイト数 B，最長の元の文字列の長さ L と固定した表の範囲数 E に対し O(B (L + E))
 * @throws FormatLimitExceeded 文字を出力のエンコーディングで表せない場合と，実行停止後のデータが原文と異なる場合（フォーマッターの不具合）
 * @throws std::bad_alloc 出力又は読直の状態のメモリーを確保出来ない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void OutputEncoding::Writer::Flush() {
	// 其の儘書く出力の終了
	if(IsVerbatim) return;
	const size_t Lookahead = std::max<size_t>(Spec.Encoding && Spec.Encoding->Storage ? Spec.Encoding->Storage->LongestRun : 0, 4);
	size_t Pos = 0;
	while(Pos < Pending.size()) {
		const size_t At = Consumed + Pos;
		if(At + 1 > TextEnd) {
			// 先頭のバイト列は実行停止後のデータの前で終える
			if(IsLead) break;
			// 実行停止後のデータは原文の儘書く（入力をデコードした読みでは原文のデータと照らす）
			if(OutputEnd == std::string::npos) EndText();
			const size_t Size = Pending.size() - Pos;
			if(
				Spec.Encoding && (
					At - TextEnd + Size > Spec.Encoding->TrailingData.size() ||
					Pending.compare(Pos, Size, Spec.Encoding->TrailingData, At - TextEnd, Size)
				)
			) throw FormatLimitExceeded("the output has a character outside the input encoding", FailureReason::FormatterDefect);
			Output.append(Pending, Pos, Size);
			Pos = Pending.size();
			break;
		}
		const size_t Available = std::min(Pending.size() - Pos, TextEnd - At);
		if(Available < Lookahead && At + Available < TextEnd) break;
		size_t Offset = 0;
		Step(std::string_view(Pending).substr(Pos, Available), Offset);
		Pos += Offset;
	}
	Pending.erase(0, Pos);
	Consumed += Pos;
	// 実行停止後のデータの前の文字列を全て受けた先頭のバイト列は，全体で変換するエンコーディングの文字列も書く
	if(IsLead && Consumed == TextEnd && OutputEnd == std::string::npos) EndText();
	for(Reader &Target : Readers) Advance(Target, false);
	// 終了
	return;
}

/**
 * 書出の完了関数（整形仕様 5.1.1，10.1）
 * 残りの文字を書き，書いたバイトが選んだ読みで書いた文字に読まれるかを判定する
 * BOM も宣言も無い出力は，書いたバイト列が UTF-8 として不正なら不透明なバイトの読みを，其の他は UTF-8 の読みを用いる
 * 残りの文字のバイト数 B，最長の元の文字列の長さ L と固定した表の範囲数 E に対し O(B (L + E))
 * @throws FormatLimitExceeded 書いたバイトが書いた文字に読まれない場合（フォーマッターの不具合）と，出力が大きさの上限を超える場合
 * @throws std::bad_alloc 出力又は読直の状態のメモリーを確保出来ない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void OutputEncoding::Writer::Finish() {
	// 其の儘書く出力の終了
	if(IsVerbatim) return;
	Flush();
	if(OutputEnd == std::string::npos) EndText();
	const auto IsRead = [](const Reader &Target) -> bool {
		// 書いた文字に読まれたかの返戻
		return Target.IsValid && Target.IsSame;
	}; // 読直の結果
	// 出力のエンコーディングの読みで書いた文字に読まれない出力と，実行停止後のデータを書き終えない出力の送出
	if(!Pending.empty() || Consumed != TextEnd + Spec.DataSize || Spec.Reading == ReadingKind::Output && !IsRead(Readers.front())) {
		throw FormatLimitExceeded("the output has a character outside the input encoding", FailureReason::FormatterDefect);
	}
	if(Output.size() > MaxInputBytes) throw FormatLimitExceeded("output exceeds size limit");
	const bool IsSame = Spec.Reading != ReadingKind::Undeclared ?
	IsRead(Readers.front()) :
	Readers.front().IsValid ? Readers.front().IsSame : Readers.size() > 1 && IsRead(Readers.back());
	// 選んだ読みで書いた文字に読まれない出力の送出
	if(!IsSame) throw FormatLimitExceeded("the output is read as a different text", FailureReason::FormatterDefect);
	// 終了
	return;
}

/**
 * 不透明なバイトを読む経路かの取得関数
 * @return UTF-8 として不正なバイトを独立して読むなら `true`
 */
bool SourceEncoding::HasOpaqueBytes() const {
	// 読取指定の返戻
	return Kind == DecodeKind::Opaque;
}

/**
 * 状態又はエスケープを持つ文字列のデコード関数
 * 状態を持たない CESU-8 は，読めない字を代用する場合に其の字を代用の字１つとして記録せずに書き，次のバイトから読み続ける
 * 本文長 B と固定した表の範囲数 E に対し O(B log B + B log E)
 * @param Text 原文
 * @param Output UTF-8 の格納先
 * @param Offsets 文字境界と原文位置の対応の格納先
 * @param CanSubstitute 読めない字を代用の字にして読み続けるか（偽と状態を持つ読みは読めない字で読み終える）
 * @return 全ての文字列が有効なら `true`
 * @throws std::bad_alloc 文字列又は対応表のメモリーを確保出来ない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
bool SourceEncoding::DecodeSpecial(
	const std::string_view Text,
	std::string &Output,
	std::vector<std::pair<uint32_t, uint32_t>> &Offsets,
	const bool CanSubstitute
) {
	// 文字単位の出力と元の表現の記録
	Offsets.emplace_back(0, 0);
	const bool IsUnicodeEscape = Name == "unicode-escape" || Name == "raw-unicode-escape";
	size_t Steps = 0;
	const auto CheckInterruption = [&Steps] -> void {
		if(!(Steps++ & 0XFFF)) ParserAllocator::CheckInterruption();
		// 終了
		return;
	}; // 読取の各段での中断の確認
	const auto Emit = [&](const char32_t Point, const size_t Start, const size_t End) -> void {
		const size_t Begin = Output.size();
		TextEdit::EncodeUtf8(Point, Output);
		for(size_t At = Begin + 1; At < Output.size(); ++At) {
			Offsets.emplace_back(static_cast<uint32_t>(At), static_cast<uint32_t>(Start));
		}
		Offsets.emplace_back(static_cast<uint32_t>(Output.size()), static_cast<uint32_t>(End));
		// 終了
		return;
	}; // 文字と原文位置だけの書込
	const auto Append = [&](const char32_t Point, const size_t Start, const size_t End) -> bool {
		// 読取を完了出来ない場合の返戻
		if(Point > 0X10FFFF || Point > 0XD7FF && Point < 0XE000) return false;
		Storage->Spellings.try_emplace(Point, Text.substr(Start, End - Start));
		std::string Character;
		if(IsUnicodeEscape) {
			TextEdit::EncodeUtf8(Point, Character);
			RecordRun(Character, Text.substr(Start, End - Start));
		}
		Emit(Point, Start, End);
		// 読取を終えた事の返戻
		return true;
	}; // 文字と原文位置の記録
	if(Name == "punycode") {
		std::vector<PunyPoint> Points;
		// 文字列の読取を完了出来ない場合の返戻
		if(!DecodePunycode(Text, Points)) return false;
		// 文字列の読取を完了出来ない場合の返戻
		for(const PunyPoint &Point : Points) if(!Append(Point.Point, Point.Start, Point.End)) return false;
		// 整数から全ての文字を読んだ事の返戻
		return true;
	}
	if(Name == "cesu-8") {
		bool IsValid = true;
		for(size_t Pos = 0; Pos < Text.size();) {
			CheckInterruption();
			const size_t Start = Pos, Begin = Output.size();
			char32_t Point = 0;
			// 補助面の文字は UTF-8 の４バイトでなくサロゲートの３バイトの対で読む
			if(!TextEdit::IsUtf8Decoded(Text, Pos, Point) || Point > 0XFFFF) {
				Pos = Start;
				Point = 0;
				const auto Unit = [&] -> char32_t {
					const unsigned char First = static_cast<unsigned char>(Text[Pos++]), Second = static_cast<unsigned char>(Text[Pos++]);
					const unsigned char Third = static_cast<unsigned char>(Text[Pos++]);
					// デコードした値の返戻
					if(First != 0XED || Second < 0X80 || Second > 0XBF || Third < 0X80 || Third > 0XBF) return 0;
					// デコードした値の返戻
					return (First & 0XF) << 12 | (Second & 0X3F) << 6 | Third & 0X3F;
				}; // サロゲートの３バイトの読取
				if(Text.size() - Pos > 5) {
					const char32_t Lead = Unit(), Tail = Unit();
					if(Lead > 0XD7FF && Lead < 0XDC00 && Tail > 0XDBFF && Tail < 0XE000) Point = 0X10000 + (Lead - 0XD800 << 10) + Tail - 0XDC00;
				}
				if(!Point) {
					// 読取を完了出来ない場合の返戻
					if(!CanSubstitute) return false;
					IsValid = false;
					Pos = Start + 1;
					Emit(ReplacementPoint, Start, Pos);
					continue;
				}
			}
			// 読取を完了出来ない場合の返戻
			if(!Append(Point, Start, Pos)) return false;
			RecordRun(Output.substr(Begin), Text.substr(Start, Pos - Start));
		}
		// 全ての文字の読取の有効性の返戻
		return IsValid;
	}
	const auto AppendDecoded = [&](
		const std::string_view Decoded,
		const size_t Start,
		const size_t End,
		const std::initializer_list<std::string_view> Spelling
	) -> bool {
		for(size_t At = 0; At < Decoded.size();) {
			char32_t Point = 0;
			// 読取を完了出来ない場合の返戻
			if(!TextEdit::IsUtf8Decoded(Decoded, At, Point) || !Append(Point, Start, End)) return false;
			std::string &Recorded = Storage->Spellings[Point];
			Recorded.clear();
			for(const std::string_view Part : Spelling) Recorded += Part;
		}
		// 全ての文字を記録した事の返戻
		return true;
	}; // 切替を含む表現で読んだ文字の記録
	if(Name == "hz") {
		// ASCII の状態は「~~」を「~」，「~」と改行を行の継続と読み，「~{」から「~}」迄の GB2312 の状態は全てのバイトを２バイトの文字と読む
		const std::span<const EncodingRange> Gb2312 = FindCodecRanges("gb2312");
		size_t RunStart = 0, RunOutput = 0;
		bool IsGb = false;
		for(size_t Pos = 0; Pos < Text.size();) {
			CheckInterruption();
			const size_t Start = Pos;
			const unsigned char Byte = static_cast<unsigned char>(Text[Pos++]);
			if(Byte == '~') {
				// 読取を完了出来ない場合の返戻
				if(Pos == Text.size()) return false;
				const char Next = Text[Pos++];
				if(Next == '{' && !IsGb) {
					RunStart = Start;
					RunOutput = Output.size();
					IsGb = true;
				} else if(Next == '}' && IsGb) {
					if(Output.size() > RunOutput) RecordRun(Output.substr(RunOutput), Text.substr(RunStart, Pos - RunStart));
					IsGb = false;
				} else if(Next == '~' && !IsGb) {
					// 読取を完了出来ない場合の返戻
					if(!Append('~', Start, Pos)) return false;
				// 読取を完了出来ない場合の返戻
				} else if(Next != '\n' || IsGb) return false;
				continue;
			}
			// 読取を完了出来ない場合の返戻
			if(Byte > 0X7F) return false;
			if(!IsGb) {
				// 読取を完了出来ない場合の返戻
				if(!Append(Byte, Start, Pos)) return false;
				continue;
			}
			// 読取を完了出来ない場合の返戻
			if(Pos == Text.size()) return false;
			const unsigned char Tail = static_cast<unsigned char>(Text[Pos++]);
			// 読取を完了出来ない場合の返戻
			if(Byte < 0X21 || Byte > 0X7E || Tail < 0X21 || Tail > 0X7E) return false;
			const char Pair[]{static_cast<char>(Byte | 0X80), static_cast<char>(Tail | 0X80)};
			std::string Decoded;
			// 読取を完了出来ない場合の返戻
			if(
				!DecodeTableBytes(Gb2312, std::string_view(Pair, 2), &Decoded) ||
				!AppendDecoded(Decoded, Start, Pos, {"~{", Text.substr(Start, 2), "~}"})
			) return false;
		}
		// 閉じない GB2312 の状態は ASCII へ戻す切替を補って記録し，後続の文字を ASCII で読める様にする
		if(IsGb && Output.size() > RunOutput) RecordRun(Output.substr(RunOutput), std::string(Text.substr(RunStart)) + "~}");
		// 読取を終えた事の返戻
		return true;
	}
	if(Name.starts_with("iso2022")) {
		// G0~G2 の指示，シフト（ISO-2022-KR だけ），単一シフト（ISO-2022-JP-2 だけ）の状態を CPython のコーデックと同じく読む
		const Iso2022Variant *const Variant = std::ranges::find(Iso2022Variants, Name, &Iso2022Variant::Name);
		// 未登録の経路の返戻
		if(Variant == std::end(Iso2022Variants)) return false;
		const bool IsKorean = Name == "iso2022_kr", HasSingleShift = Name == "iso2022_jp_2";
		const bool IsJisX0213 = Name == "iso2022_jp_2004" || Name == "iso2022_jp_3";
		const auto AcceptedRanges = [&](const uint16_t Set, const std::string_view Codec) -> std::span<const EncodingRange> {
			// 経路が指示を受け付ける文字集合の表の返戻（受け付けなければ空の対応）
			return std::ranges::find(Variant->Sets, Set) != Variant->Sets.end() ? FindCodecRanges(Codec) : std::span<const EncodingRange>();
		}; // 経路が読む文字集合の表の取得
		// 経路が読む文字集合の表だけを入口で求める（JIS X 0213 の１面の指示は ISO-2022-JP-3 が `'O'`，ISO-2022-JP-2004 が `'Q'` だけを受け付ける）
		const std::span<const EncodingRange> JisX0208 = AcceptedRanges('B' | WideSet, "euc-jp");
		const std::span<const EncodingRange> JisX0213 =
		IsJisX0213 ? FindCodecRanges(Name == "iso2022_jp_3" ? "euc-jisx0213" : "euc-jis-2004") : std::span<const EncodingRange>();
		const std::span<const EncodingRange> JisX0213Plane2 = AcceptedRanges('P' | WideSet, "euc-jis-2004");
		const std::span<const EncodingRange> Gb2312 = AcceptedRanges('A' | WideSet, "gb2312");
		const std::span<const EncodingRange> Ksc5601 = AcceptedRanges('C' | WideSet, "euc-kr");
		const std::span<const EncodingRange> Greek = AcceptedRanges('F', "iso8859-7");
		std::array<uint16_t, 3> Sets{AsciiSet, AsciiSet, AsciiSet};
		std::array<std::string, 3> SetEscapes; // 各集合を指示した原文のエスケープ
		bool IsShifted = false, IsEscaped = false;
		size_t RunStart = 0, RunOutput = 0, EscapedStart = 0, EscapedOutput = 0;
		std::string RunPrefix, SingleShiftPrefix;
		bool HasRunSingleShift = false;
		const auto IsNeutral = [](const std::array<uint16_t, 3> &State, const bool Shifted) -> bool {
			// 後続の ASCII の文字を其の儘読める状態かの返戻
			return State[0] == AsciiSet && (!Shifted || State[1] == AsciiSet);
		}; // ASCII の文字を読む状態の判定
		const auto Finish = [&](const size_t End, const size_t OutputEnd, const std::string_view Suffix) -> void {
			if(OutputEnd > RunOutput) {
				RecordRun(
					std::string_view(Output).substr(RunOutput, OutputEnd - RunOutput),
					(HasRunSingleShift ? SingleShiftPrefix : "") + RunPrefix + std::string(Text.substr(RunStart, End - RunStart)) +
					std::string(Suffix)
				);
			}
			// 終了
			return;
		}; // 元の切替を含む文字列の記録
		const auto DecodeSet =
		[&](const uint16_t Set, const unsigned char Lead, const unsigned char Tail, std::string &Decoded) -> bool {
			const char Bytes[]{'\x8F', static_cast<char>(Lead | 0X80), static_cast<char>(Tail | 0X80)};
			const std::string_view Plane(Bytes, 3), Pair = Plane.substr(1);
			const uint16_t Code = static_cast<uint16_t>(Lead << 8 | Tail);
			if(Set == ('B' | WideSet) || Set == ('@' | WideSet)) {
				// JIS X 0208 の文字の返戻
				if(!IsJisX0213) return DecodeTableBytes(JisX0208, Pair, &Decoded);
				// JIS X 0213 の経路で JIS X 0208 の範囲だけを JIS X 0213 の対応で読んだ文字の返戻
				return DecodeTableBytes(JisX0208, Pair, nullptr) && DecodeTableBytes(JisX0213, Pair, &Decoded);
			}
			// JIS X 0212 の文字の返戻
			if(Set == ('D' | WideSet)) return DecodeTableBytes(JisX0208, Plane, &Decoded);
			// GB2312 の文字の返戻
			if(Set == ('A' | WideSet)) return DecodeTableBytes(Gb2312, Pair, &Decoded);
			if(Set == ('C' | WideSet)) {
				// コーデックは補充の字母の埋め字を単独の文字として読む
				if(Code == 0X2454) {
					TextEdit::EncodeUtf8(0X3164, Decoded);
					// 埋め字の返戻
					return true;
				}
				// KS X 1001 の文字の返戻
				return DecodeTableBytes(Ksc5601, Pair, &Decoded);
			}
			if(Set == ('O' | WideSet) || Set == ('Q' | WideSet)) {
				// コーデックは JIS X 0213 の１面１区１８点を ASCII のチルダと読む
				if(Code == 0X2232) {
					Decoded += '~';
					// チルダの返戻
					return true;
				}
				// JIS X 0213 の１面の文字の返戻
				return DecodeTableBytes(JisX0213, Pair, &Decoded);
			}
			// 読取を完了出来ない場合の返戻
			if(Set != ('P' | WideSet)) return false;
			constexpr uint32_t Plane2Rows = 1U << 1 | 1U << 3 | 1U << 4 | 1U << 5 | 1U << 8 | 1U << 12 | 1U << 13 | 1U << 14 | 1U << 15;
			const unsigned Row = Lead - 0X20;
			// JIS X 0213 の２面の文字の返戻
			return (Row > 77 || Row < 16 && Plane2Rows >> Row & 1) && DecodeTableBytes(JisX0213Plane2, Plane, &Decoded);
		}; // ２バイトの文字集合の読取
		for(size_t Pos = 0; Pos < Text.size();) {
			CheckInterruption();
			const size_t Start = Pos, OutputStart = Output.size();
			const unsigned char Byte = static_cast<unsigned char>(Text[Pos++]);
			const std::array<uint16_t, 3> BeforeSets = Sets;
			const bool WasShifted = IsShifted;
			size_t Designated = 3;
			std::string PreviousEscape;
			// 指示でないエスケープは終端の英字迄の各バイトを ISO-8859-1 の文字と読む
			if(IsEscaped) {
				// 読取を完了出来ない場合の返戻
				if(!Append(Byte, Start, Pos)) return false;
				if(Byte == '@' || Byte > 'A' - 1 && Byte < 'Z' + 1) {
					IsEscaped = false;
					if(IsNeutral(Sets, IsShifted)) RecordRun(Output.substr(EscapedOutput), Text.substr(EscapedStart, Pos - EscapedStart));
				}
				continue;
			}
			if(Byte == 0X1B) {
				// 読取を完了出来ない場合の返戻
				if(Pos == Text.size()) return false;
				const char Next = Text[Pos];
				if(std::string_view("()$.&").find(Next) != std::string_view::npos) {
					size_t Len = 0;
					for(size_t Idx = 1; Idx < 16; ++Idx) {
						// 読取を完了出来ない場合の返戻
						if(Start + Idx > Text.size() - 1) return false;
						const char Mark = Text[Start + Idx];
						if(Mark == '@' || Mark > 'A' - 1 && Mark < 'Z' + 1) {
							Len = Idx + 1;
							break;
						}
						if(!IsKorean && Mark == '&' && Start + Idx + 1 < Text.size() && Text[Start + Idx + 1] == '@') Idx += 2;
					}
					const std::string_view Escape = Text.substr(Start, Len);
					uint16_t Set = 0;
					if(Len == 3 && Escape[1] == '$') {
						Set = static_cast<uint16_t>(static_cast<unsigned char>(Escape[2]) | WideSet);
						Designated = 0;
					} else if(Len == 3) {
						Set = static_cast<unsigned char>(Escape[2]);
						Designated = Escape[1] == '(' ? 0 : Escape[1] == ')' ? 1 : HasSingleShift && Escape[1] == '.' ? 2 : 3;
					} else if(Len == 4 && Escape[1] == '$') {
						Set = static_cast<uint16_t>(static_cast<unsigned char>(Escape[3]) | WideSet);
						Designated = Escape[2] == '(' ? 0 : Escape[2] == ')' ? 1 : 3;
					} else if(Len == 6 && !IsKorean && Escape.substr(3) == "\x1B$B") {
						Set = 'B' | WideSet;
						Designated = 0;
					}
					// 読取を完了出来ない場合の返戻
					if(Designated > 2 || Set != AsciiSet && std::ranges::find(Variant->Sets, Set) == Variant->Sets.end()) return false;
					Sets[Designated] = Set;
					PreviousEscape = std::exchange(SetEscapes[Designated], std::string(Escape));
					Pos = Start + Len;
				} else if(HasSingleShift && Next == 'N') {
					// 読取を完了出来ない場合の返戻
					if(Text.size() - Start < 3) return false;
					const unsigned char Code = static_cast<unsigned char>(Text[Start + 2]);
					const char Upper = static_cast<char>(Code ^ 0X80);
					Pos = Start + 3;
					HasRunSingleShift = HasRunSingleShift || !IsNeutral(Sets, IsShifted);
					std::string Decoded;
					if(Sets[2] == AsciiSet && Code < 0X80) Decoded += static_cast<char>(Code);
					else if(Sets[2] == 'A' && Code < 0X80) TextEdit::EncodeUtf8(Code + 0X80, Decoded);
					// 読取を完了出来ない場合の返戻（コーデックの ISO-8859-7 は 2003 年バージョンで加わった３文字を持たない）
					else if(
						Sets[2] != 'F' || Code == 0X24 || Code == 0X25 || Code == 0X2A ||
						!DecodeTableBytes(Greek, std::string_view(&Upper, 1), &Decoded)
					) return false;
					// 読取を完了出来ない場合の返戻
					if(!AppendDecoded(Decoded, Start, Pos, {SetEscapes[2], Text.substr(Start, 3)})) return false;
				} else {
					IsEscaped = true;
					EscapedStart = Start;
					EscapedOutput = OutputStart;
					// 読取を完了出来ない場合の返戻
					if(!Append(Byte, Start, Pos)) return false;
				}
			} else if(IsKorean && (Byte == 0XE || Byte == 0XF)) IsShifted = Byte == 0XE;
			else if(Byte == '\n') {
				IsShifted = false;
				// 読取を完了出来ない場合の返戻
				if(!Append(Byte, Start, Pos)) return false;
			} else {
				const uint16_t Set = Sets[IsShifted];
				// 読取を完了出来ない場合の返戻
				if(Byte > 0X7F) return false;
				if(Byte < 0X20 || Set == AsciiSet) {
					// 読取を完了出来ない場合の返戻
					if(!Append(Byte, Start, Pos)) return false;
					continue;
				}
				const std::string_view Shift = IsShifted ? "\x0E" : "", Suffix = IsShifted ? "\x0F" : "\x1B(B";
				std::string Decoded;
				if(Set == 'J') TextEdit::EncodeUtf8(Byte == 0X5C ? 0XA5 : Byte == 0X7E ? 0X203E : Byte, Decoded);
				else if(Set == 'I' && Byte > 0X20 && Byte < 0X60) TextEdit::EncodeUtf8(0XFF61 + Byte - 0X21, Decoded);
				else if(Set & WideSet) {
					// 読取を完了出来ない場合の返戻
					if(Pos == Text.size()) return false;
					const unsigned char Tail = static_cast<unsigned char>(Text[Pos++]);
					// 読取を完了出来ない場合の返戻
					if(Byte < 0X21 || Byte > 0X7E || Tail < 0X21 || Tail > 0X7E || !DecodeSet(Set, Byte, Tail, Decoded)) return false;
				// 読取を完了出来ない場合の返戻
				} else return false;
				// 読取を完了出来ない場合の返戻
				if(!AppendDecoded(Decoded, Start, Pos, {SetEscapes[IsShifted], Shift, Text.substr(Start, Pos - Start), Suffix})) return false;
				continue;
			}
			// ASCII を読む状態との境で元の切替を含む文字列を区切り，始まりには其の前の状態を作る切替を補う
			const bool WasNeutral = IsNeutral(BeforeSets, WasShifted);
			if(WasNeutral == IsNeutral(Sets, IsShifted)) continue;
			if(!WasNeutral) {
				Finish(Pos, Output.size(), "");
				continue;
			}
			RunStart = Start;
			RunOutput = OutputStart;
			RunPrefix = BeforeSets[0] == AsciiSet ? "" : !Designated ? PreviousEscape : SetEscapes[0];
			// G1 はシフトする ISO-2022-KR だけ，G2 は単一シフトを含む場合だけ読みに関わる
			if(IsKorean && BeforeSets[1] != AsciiSet) RunPrefix += Designated == 1 ? PreviousEscape : SetEscapes[1];
			if(WasShifted) RunPrefix += '\x0E';
			SingleShiftPrefix = BeforeSets[2] == AsciiSet ? "" : SetEscapes[2];
			HasRunSingleShift = false;
		}
		if(IsEscaped && IsNeutral(Sets, IsShifted)) RecordRun(Output.substr(EscapedOutput), Text.substr(EscapedStart));
		// 閉じない状態は ASCII へ戻す切替を補って記録し，後続の文字を ASCII で読める様にする
		if(!IsNeutral(Sets, IsShifted)) {
			Finish(Text.size(), Output.size(), std::string(IsShifted ? "\x0F" : "") + (Sets[0] != AsciiSet ? "\x1B(B" : ""));
		}
		// 読取を終えた事の返戻
		return true;
	}
	if(Name == "utf-8-sig") {
		size_t Pos = Text.starts_with("\xEF\xBB\xBF") ? 3 : 0;
		while(Pos < Text.size()) {
			CheckInterruption();
			const size_t Start = Pos;
			char32_t Point = 0;
			// 読取を完了出来ない場合の返戻
			if(!TextEdit::IsUtf8Decoded(Text, Pos, Point) || !Append(Point, Start, Pos)) return false;
		}
		// 読取を終えた事の返戻
		return true;
	}
	if(Name == "idna") {
		for(size_t Pos = 0; Pos < Text.size(); ++Pos) {
			CheckInterruption();
			const unsigned char Byte = static_cast<unsigned char>(Text[Pos]);
			// 読取を完了出来ない場合の返戻
			if(Byte > 0X7F || !Append(Byte, Pos, Pos + 1)) return false;
		}
		// デコードした値の返戻
		return Text.find("xn--") == std::string_view::npos;
	}
	for(size_t Pos = 0; Pos < Text.size();) {
		CheckInterruption();
		const size_t Start = Pos;
		char32_t Point = static_cast<unsigned char>(Text[Pos++]);
		if(Name == "utf-7") {
			// 読取を完了出来ない場合の返戻
			if(Point > 0X7F) return false;
			if(Point == '+' && Pos < Text.size() && Text[Pos] == '-') ++Pos;
			else if(Point == '+') {
				const size_t RunStart = Output.size();
				uint32_t Bits = 0, Count = 0;
				char32_t Lead = 0;
				bool HasPoint = false;
				while(Pos < Text.size()) {
					const size_t Digit = Utf7Digits.find(Text[Pos]);
					if(Digit == std::string_view::npos) break;
					++Pos;
					Bits = Bits << 6 | static_cast<uint32_t>(Digit);
					Count += 6;
					if(Count < 16) continue;
					Count -= 16;
					Point = Bits >> Count & 0XFFFF;
					if(Point > 0XD7FF && Point < 0XDC00) {
						// 読取を完了出来ない場合の返戻
						if(Lead) return false;
						Lead = Point;
						continue;
					}
					if(Lead) {
						// 読取を完了出来ない場合の返戻
						if(Point < 0XDC00 || Point > 0XDFFF) return false;
						Point = 0X10000 + (Lead - 0XD800 << 10) + Point - 0XDC00;
						Lead = 0;
					}
					// 読取を完了出来ない場合の返戻
					if(!Append(Point, Start, Pos)) return false;
					HasPoint = true;
					// 元の列の文字は前後の文字とビットを分け合う為，其の文字だけを表す base64 の列を記録する（閉じる「-」は書出が後続の字で補う）
					Storage->Spellings[Point] = SpellUtf7(Point);
				}
				// 読取を完了出来ない場合の返戻
				if(!HasPoint || Lead || Count > 5 || Bits & (1U << Count) - 1) return false;
				if(Pos < Text.size() && Text[Pos] == '-') ++Pos;
				if(Output.size() - RunStart > 1 || static_cast<unsigned char>(Output[RunStart]) > 0X7F) {
					RecordRun(Output.substr(RunStart), Text.substr(Start, Pos - Start));
				}
				continue;
			}
		} else if(Name == "unicode-escape" || Name == "raw-unicode-escape") {
			if(Point == '\\' && Pos < Text.size()) {
				const char Escape = Text[Pos];
				if(Escape == 'u' || Escape == 'U' || Name == "unicode-escape" && Escape == 'x') {
					++Pos;
					const size_t Digits = Escape == 'u' ? 4 : Escape == 'U' ? 8 : 2;
					Point = 0;
					for(size_t Idx = 0; Idx < Digits; ++Idx) {
						// 読取を完了出来ない場合の返戻
						if(Pos == Text.size()) return false;
						const char Byte = Text[Pos++];
						const size_t Digit =
						std::string_view("0123456789abcdef").find(static_cast<char>(std::tolower(static_cast<unsigned char>(Byte))));
						// 読取を完了出来ない場合の返戻
						if(Digit == std::string_view::npos) return false;
						Point = Point << 4 | static_cast<char32_t>(Digit);
					}
				} else if(Name == "unicode-escape" && Escape == 'N') {
					++Pos;
					// 名前の開始を読めない場合の返戻
					if(Pos == Text.size() || Text[Pos++] != '{') return false;
					const size_t End = Text.find('}', Pos);
					// 名前の終端を読めない場合の返戻
					if(End == std::string_view::npos) return false;
					const std::optional<char32_t> Named = FindUnicodeName(Text.substr(Pos, End - Pos));
					// 名前が登録されて居ない場合の返戻
					if(!Named) return false;
					Point = *Named;
					Pos = End + 1;
				} else if(Name == "unicode-escape") {
					const size_t Idx = std::string_view("abfnrtv\\\"'").find(Escape);
					if(Idx != std::string_view::npos) {
						Point = static_cast<unsigned char>(std::string_view("\a\b\f\n\r\t\v\\\"'")[Idx]);
						++Pos;
					} else if(Escape == '\n') {
						++Pos;
						continue;
					} else if(Escape > '0' - 1 && Escape < '8') {
						Point = 0;
						for(size_t Idx = 0; Idx < 3 && Pos < Text.size() && Text[Pos] > '0' - 1 && Text[Pos] < '8'; ++Idx) {
							Point = Point * 8 + Text[Pos++] - '0';
						}
					}
				}
			}
		// 未対応の文字列の返戻
		} else return false;
		// 読取を完了出来ない場合の返戻
		if(!Append(Point, Start, Pos)) return false;
	}
	// 読取を終えた事の返戻
	return true;
}
