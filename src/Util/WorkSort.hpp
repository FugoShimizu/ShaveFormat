#pragma once

#include <algorithm>
#include <cstddef>
#include <span>
#include <utility>
#include <vector>

namespace WorkSort {
	/**
	 * 隣接した要素を前から１度ずつ比較する整列済の判定関数
	 * 要素数 N に対し O(N)
	 * @param Values 要素列
	 * @param IsBefore 昇順の比較
	 * @return 逆順の隣接要素が無ければ `true`
	 * @throws std::exception 比較関数から伝わるエラーの場合
	 */
	template<class T, class Less> bool IsSorted(const std::span<const T> Values, const Less &IsBefore) {
		// 隣接要素の逆順の検査
		for(size_t Idx = 1; Idx < Values.size(); ++Idx) if(IsBefore(Values[Idx], Values[Idx - 1])) return false;
		// 整列済である事の返戻
		return true;
	}

	/**
	 * 比較する位置を列の中央に固定した境界の探索関数
	 * 比較は受け取った述語に任せる
	 * 要素数 N に対し O(log(N + 1))
	 * @param Values 整列済の要素列
	 * @param Value 探索する境界
	 * @param IsBefore 境界より前かの比較
	 * @return 境界以上の最初の要素の位置（無ければ要素数）
	 * @throws std::exception 比較関数から伝わるエラーの場合
	 */
	template<class T, class Key, class Less> size_t LowerBound(
		const std::span<const T> Values,
		const Key &Value,
		const Less &IsBefore
	) {
		// 探索区間の二分
		size_t Begin = 0, Count = Values.size();
		while(Count) {
			const size_t Half = Count >> 1, Middle = Begin + Half;
			if(IsBefore(Values[Middle], Value)) {
				Begin = Middle + 1;
				Count -= Half + 1;
			} else Count = Half;
		}
		// 境界以上の最初の位置の返戻
		return Begin;
	}

	/**
	 * 比較と移動の順が処理系に依存しない安定整列関数
	 * 要素数 N に対し O(N log(N + 1))，作業メモリー O(N)
	 * @param Values 整列する要素列
	 * @param IsBefore 昇順の比較
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::exception 要素の操作又は比較関数から伝わるエラーの場合
	 */
	template<class T, class Less> void Stable(const std::span<T> Values, const Less &IsBefore) {
		// 単一要素以下の列の除外
		const size_t Count = Values.size();
		// 空又は単一要素の列での終了
		if(Count < 2) return;
		std::vector<T> Buffer(Count);
		bool IsFromBuffer = false;
		// 隣接する２列を，等しい要素では左を先にして合成する
		for(size_t Width = 1; Width < Count;) {
			const std::span<T> Source = IsFromBuffer ? std::span<T>(Buffer) : Values, Target = IsFromBuffer ? Values : std::span<T>(Buffer);
			for(size_t Begin = 0; Begin < Count;) {
				const size_t Middle = Begin + std::min(Width, Count - Begin), End = Middle + std::min(Width, Count - Middle);
				size_t Left = Begin, Right = Middle, Output = Begin;
				while(Left < Middle && Right < End) {
					Target[Output++] = std::move(IsBefore(Source[Right], Source[Left]) ? Source[Right++] : Source[Left++]);
				}
				while(Left < Middle) Target[Output++] = std::move(Source[Left++]);
				while(Right < End) Target[Output++] = std::move(Source[Right++]);
				Begin = End;
			}
			IsFromBuffer ^= true;
			// 最後の合成で桁上りを生じさせない
			if(Width > Count >> 1) break;
			Width <<= 1;
		}
		if(IsFromBuffer) for(size_t Idx = 0; Idx < Count; ++Idx) Values[Idx] = std::move(Buffer[Idx]);
		// 終了
		return;
	}
} // namespace WorkSort
