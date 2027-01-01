#! /usr/bin/env python3
"""Python 3.13 の識別子用の Unicode 15.1.0 正規化表の生成
実行：`python3 tools/generate_unicode_normalization.py`
生成物は `src/Profile/UnicodeNormalization.hpp` に置く
"""

import sys
import unicodedata

from pathlib import Path
from tempfile import TemporaryDirectory

VERSION: str = "15.1.0" # Python 3.13 が使う Unicode のバージョン

def array_text(name: str, type_name: str, values: list[int]) -> str:
	"""コードポイント順又は組のキー順の固定表の出力
	要素数 N に対し O(N)
	引数：
		name: 表の名前
		type_name: 要素の整数型
		values: 順序済の整数列
	戻値：C++ の配列定義
	"""
	# 固定表の各要素のテキストの生成
	rows: list[str] = [f"\t\t0X{value:X}" for value in values]
	# 固定表の定義の返戻
	return f"\tinline constexpr std::array<{type_name}, {len(values)}> {name}{{\n" + ",\n".join(rows) + "\n\t};\n"

def main() -> int:
	"""固定した Unicode の表の生成
	互換分解を再帰的に展開し，合成除外を確認した正準合成だけを登録する
	Unicode のコードポイント数 U と展開後の要素数 D に対し O(U + D)
	戻値：正常終了は０
	送出例外：
		OSError: 生成物の書込又はサイズの取得に失敗する場合
		RuntimeError: Unicode のバージョン又は展開した表の範囲が対応外の場合
	"""
	# 使用する Unicode のバージョンの照合
	if unicodedata.unidata_version != VERSION:
		raise RuntimeError(f"Unicode {VERSION} is required, got {unicodedata.unidata_version}")
	decompositions: list[int] = []
	points: list[int] = []
	classes: list[int] = []
	compositions: list[int] = []
	for point in range(0X110000): # Unicode の最大コードポイント U+10FFFF 迄の走査
		char: str = chr(point)
		combining: int
		if combining := unicodedata.combining(char):
			classes.append(point << 8 | combining) # 下位８ビットは正準結合クラス
		# Hangul の分解と合成は実装側で算術的に行う（音節の分解を返す Python のバージョンでも表へ入れない）
		if 0XABFF < point < 0XD7A4: # 算術的に扱うハングル音節の範囲
			continue
		expanded: str
		if (expanded := unicodedata.normalize("NFKD", char)) != char:
			if len(expanded) > 255 or len(points) > 0XFFFFFF: # 長さ８ビットと開始添字２４ビットの上限
				raise RuntimeError("decomposition table exceeds its packed range")
			decompositions.append(point << 32 | len(points) << 8 | len(expanded)) # 上位３２ビットはコードポイント，下位は開始添字と長さ
			points.extend(map(ord, expanded))
		mapping: str
		if (mapping := unicodedata.decomposition(char)) and not mapping.startswith("<"):
			pair: list[int]
			if (
				len(pair := [int(word, 16) for word in mapping.split()]) == 2 and unicodedata.normalize("NFC", "".join(map(chr, pair))) == char
			):
				compositions.append(pair[0] << 42 | pair[1] << 21 | point) # 第１・第２・合成結果を各２１ビットに格納
	compositions.sort() # 合成の第１・第２コードポイントをキーとする照会順
	header: str = "#pragma once\n\n#include <array>\n#include <cstdint>\n\n" "namespace Core::UnicodeNormalization {\n"
	# 互換分解：上位３２ビットはコードポイント，下位３２ビットは開始添字２４ビットと長さ８ビット
	header += array_text("Decompositions", "uint64_t", decompositions) + "\n"
	# 完全に展開した互換分解のコードポイント
	header += array_text("Points", "char32_t", points) + "\n"
	# 正準結合クラス：上位２４ビットはコードポイント，下位８ビットはクラス
	header += array_text("CombiningClasses", "uint32_t", classes) + "\n"
	# 正準合成：第１・第２・結果のコードポイントを各２１ビットで格納
	header += array_text("Compositions", "uint64_t", compositions)
	header += "}\n"
	output: Path = Path(__file__).resolve().parent.parent / "src/Profile/UnicodeNormalization.hpp"
	# 改行は環境に依らず LF（Windows の既定の CRLF へ変えない）
	output.write_text(header, encoding="UTF-8", newline="\n")
	print(
		f"Unicode {VERSION}: {len(decompositions)} decompositions, {len(points)} points, "
		f"{len(classes)} classes, {len(compositions)} compositions"
	)
	print(
		f"table bytes: {(len(decompositions) << 3) + (len(points) << 2) + (len(classes) << 2) + (len(compositions) << 3)}; "
		f"header bytes: {output.stat().st_size}"
	)
	# 正常終了の返戻
	return 0

def entry_self_check() -> list[str]:
	"""一時領域への生成の終了値・内容を確認する
	生成費用 P と生成物の総バイト数 B に対して O(P+B)
	戻値：起動契約又は既存の生成物と違う結果
	送出例外：OSError: 既存の生成物又は一時領域を読み書き出来ない場合
	"""
	# 生成先と既存の生成物の準備
	original_file: str = __file__
	root: Path = Path(original_file).resolve().parent.parent
	found: list[str] = []
	files: tuple[str, ...] = "src/Profile/UnicodeNormalization.hpp",
	expected: dict[str, bytes] = {name: (root / name).read_bytes() for name in files}
	if unicodedata.unidata_version != VERSION:
		try:
			main()
		except RuntimeError as error:
			print(f"not verified: {Path(original_file).name}: {error}", file=sys.stderr)
			# 未対応のバージョンで書込前に拒否した結果の返戻
			return []
		# 未対応のバージョンを受理した不一致の返戻
		return ["未対応の Unicode のバージョンを受理した"]
	try:
		with TemporaryDirectory(prefix="shavefmt-generator-") as temp:
			temporary_root: Path = Path(temp)
			for name in files:
				(temporary_root / name).parent.mkdir(parents=True, exist_ok=True)
			globals()["__file__"] = str(temporary_root / "tools" / Path(original_file).name)
			generated_status: int
			if (
				type(generated_status := main()) is not int or generated_status or
				any((temporary_root / name).read_bytes() != expected[name] for name in files)
			):
				found.append("生成の終了値又は内容が変わった")
			original_version: str = VERSION
			try:
				globals()["VERSION"] = "unsupported"
				try:
					main()
				except RuntimeError:
					pass
				else:
					found.append("未対応の Unicode のバージョンを受理した")
			finally:
				globals()["VERSION"] = original_version
	finally:
		globals()["__file__"] = original_file
	# 起動契約の不一致の返戻
	return found

if __name__ == "__main__":
	sys.exit(main())
