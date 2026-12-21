#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace StableOrder {
	/**
	 * 固定幅の符号無整数のキーに依る安定な並替関数
	 * キーは優先順の配列とし，下位のキーと下位のバイトから安定に振り分ける
	 * 要素数 N，キー数 K と整数のバイト数 B に対し O(K B (N + 256))，追加メモリー O(K N + N + 256)
	 * @tparam Value 並べ替える要素の型
	 * @tparam Projection 要素から優先順のキーの配列を返す関数の型
	 * @param Values 並べ替える要素
	 * @param KeyOf 要素の優先順のキーの取得関数
	 * @throws std::bad_alloc キー又は作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 作業表の要素数が格納先の上限を超える場合
	 */
	template<class Value, class Projection> void ByKey(const std::span<Value> Values, const Projection &KeyOf) {
		// 並替の要らない範囲の終了
		if(Values.size() < 2) return;
		// 要素毎のキーと初期の順序
		using Keys = std::invoke_result_t<Projection, const Value &>;
		std::vector<Keys> KeyList;
		std::vector<size_t> Order, Next(Values.size());
		KeyList.reserve(Values.size());
		Order.reserve(Values.size());
		for(size_t Idx = 0; Idx < Values.size(); ++Idx) {
			KeyList.push_back(KeyOf(Values[Idx]));
			Order.push_back(Idx);
		}
		// 下位の桁からの安定な振分
		for(size_t Key = std::tuple_size_v<Keys>; Key--;) {
			size_t Varying = 0;
			for(const size_t Idx : Order) Varying |= KeyList[Idx][Key] ^ KeyList.front()[Key];
			for(size_t Byte = 0; Byte < sizeof(size_t); ++Byte) {
				const size_t Shift = Byte << 3;
				if(!(Varying >> Shift & 0XFF)) continue;
				std::array<size_t, 256> Counts {};
				for(const size_t Idx : Order) ++Counts[KeyList[Idx][Key] >> Shift & 0XFF];
				for(size_t Idx = 0, Begin = 0; Idx < Counts.size(); ++Idx) {
					const size_t Count = Counts[Idx];
					Counts[Idx] = Begin;
					Begin += Count;
				}
				for(const size_t Idx : Order) Next[Counts[KeyList[Idx][Key] >> Shift & 0XFF]++] = Idx;
				Order.swap(Next);
			}
		}
		// 並べ替えた要素の書戻
		std::vector<Value> Output;
		Output.reserve(Values.size());
		for(const size_t Idx : Order) Output.push_back(std::move(Values[Idx]));
		for(size_t Idx = 0; Idx < Values.size(); ++Idx) Values[Idx] = std::move(Output[Idx]);
		// 終了
		return;
	}
} // namespace StableOrder
