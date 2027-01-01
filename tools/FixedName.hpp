#pragma once

#include <cstddef>
#include <string>

/**
 * 入力の大きさの検査が使う，番号に依らず長さの等しい名前の取得関数
 * O(1)
 * @param Idx 名前の番号（２６の４乗未満）
 * @return 英小文字４字の名前
 */
inline std::string GetFixedName(size_t Idx) {
	// 番号の２６進の４桁
	std::string Name(4, 'a');
	for(size_t Pos = Name.size(); Pos--; Idx /= 26) Name[Pos] = static_cast<char>('a' + Idx % 26);
	// 名前の返戻
	return Name;
}
