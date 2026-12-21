#! /usr/bin/env python3
"""Unicode の英数字・表音文字の固定区間表の生成
既存の正規化表と同じ Unicode のバージョンを使う
実行：`python3 tools/generate_unicode_alphanumeric.py`
生成物は `src/Profile/UnicodeAlphanumeric.hpp`, `UnicodePhonetic.hpp`, `UnicodeBracket.hpp`, `UnicodeCurrency.hpp`, `UnicodeCaseFolding.hpp` に置く
"""

from generate_unicode_normalization import array_text, VERSION
from pathlib import Path

import sys

from tempfile import TemporaryDirectory

import unicodedata

# 括弧・クォートの一般カテゴリー（開きと始めの引用符，閉じと終わりの引用符）
OPENING_CATEGORIES: tuple[str, ...] = "Ps", "Pi"
CLOSING_CATEGORIES: tuple[str, ...] = "Pe", "Pf"
# 全角形を表す Unicode の分解の種類
FULL_WIDTH_TAG: str = "<wide>"

def is_half_width_currency(char: str) -> bool:
	"""半角語として扱う通貨記号（一般カテゴリー Sc の内，全角形でない字）の判定
	O(1)
	引数：
		char: 判定する１文字
	戻値：
		該当する字なら `True`
	"""
	# 一般カテゴリーと分解の種類に依る判定の返戻
	return unicodedata.category(char) == "Sc" and not unicodedata.decomposition(char).startswith(FULL_WIDTH_TAG)

def alphanumeric_kind(char: str) -> str:
	"""ラテン文字・互換形と Unicode の数字の種類の取得
	仮名・漢字等の文字は英字に含めず，数字の文字種は変えない
	固定した Unicode の分解長の上限に対し O(1)
	引数：
		char: 判定する１文字
	戻値：
		英字は L，数字は N，其の他は空の文字列
	"""
	# 文字カテゴリーの確認
	category: str = unicodedata.category(char)[0]
	if category == "N":
		if (
			unicodedata.east_asian_width(char) == "W" and
			not any(part.isascii() and part.isalnum() for part in unicodedata.normalize("NFKD", char))
		):
			# 和文の漢数字の返戻
			return ""
		# 各文字種の数字の返戻
		return "N"
	if category != "L":
		# 英字以外の文字の返戻
		return ""
	# ラテン文字とラテン文字に分解する互換形の種類の返戻
	return "L" if any("LATIN" in unicodedata.name(part, "") for part in unicodedata.normalize("NFKD", char)) else ""

def is_phonetic_letter(char: str) -> bool:
	"""語を空白で区切る文字と其の結合文字の判定
	文字カテゴリーと文字名で字母・音節・合字と其の結合文字を読み，和文の文字・全角形を除く
	ハングルは全角の幅属性を持つが，語を空白で区切る表音文字として含む
	Unicode の文字名の固定長に対し O(1)
	引数：
		char: 判定する１文字
	戻値：
		表音文字又は其の結合文字なら `True`
	"""
	# 表音文字の属性の取得
	category: str = unicodedata.category(char)
	name: str = unicodedata.name(char, "")
	width: str = unicodedata.east_asian_width(char)
	is_letter: bool = category in ("Ll", "Lt", "Lu") or category.startswith("M") or category.startswith("L") and (
		name.startswith("HANGUL ") or any(
			unicodedata.category(part) in ("Ll", "Lt", "Lu") or
			any(kind in unicodedata.name(part, "") for kind in ("LETTER", "LIGATURE", "SYLLAB")) for part in
			unicodedata.normalize("NFKD", char)
		)
	)
	# 字母・音節・合字の種類から，全角形・仮名・漢字を除いた判定の返戻
	return is_letter and width != "F" and (name.startswith("HANGUL ") or width != "W" and "KATAKANA" not in name)

def simple_case_fold(char: str) -> str:
	"""Unicode の単純な大文字・小文字の畳込（`CaseFolding.txt` の状態 C, S の対応）
	完全な畳込が１字なら其の字とし，複数の字に為る字は小文字化が１字の時だけ其の字，其れ以外は元の字とする
	固定した Unicode の対応長の上限に対し O(1)
	引数：
		char: 畳み込む１文字
	戻値：
		畳み込んだ１文字
	"""
	if len(folded := char.casefold()) == 1:
		# 完全な畳込が１字に留まる字の返戻
		return folded
	lowered: str = char.lower()
	# 単純な畳込を小文字化から得た字又は元の字の返戻
	return lowered if len(lowered) == 1 else char

def main(root: Path|None = None) -> int:
	"""英字・数字の連続区間の生成
	英数字の ASCII は呼出側の既存の判定を使い，英数字の表へ重ねない
	Unicode のコードポイント数 U に対して O(U)
	引数：
		root: 生成先の作業木の根，`None` なら此のスクリプトを持つ作業木
	戻値：
		正常終了は０
	送出例外：
		OSError: 生成物の書込に失敗する場合
		RuntimeError: 固定した Unicode のバージョンと一致しない場合
	"""
	# Unicode のバージョンの確認
	if unicodedata.unidata_version != VERSION:
		raise RuntimeError(f"Unicode {VERSION} is required, got {unicodedata.unidata_version}")
	if root is None:
		root = Path(__file__).resolve().parent.parent
	ranges: list[int] = []
	begin: int = 0
	kind: str = ""
	for point in range(0X80, 0X110001): # ASCII は既存の判定を使い，最後の区間を閉じる番兵を加える
		current: str
		if (current := alphanumeric_kind(chr(point)) if point < 0X110000 else "") != kind: # Unicode の上限の次は区間を閉じる番兵
			if kind:
				ranges.append((0X8000000000000000 if kind == "N" else 0) | begin << 21 | point - 1) # 最上位ビットは数字の区間を表す
			begin = point
			kind = current
	header: str = "#pragma once\n\n#include <array>\n#include <cstdint>\n\n" "namespace Core::UnicodeAlphanumeric {\n"
	# 文字・数字の区間：最上位ビットは数字，残る上位ビットは先頭，下位２１ビットは末尾，末尾の昇順
	header += array_text("Ranges", "uint64_t", ranges)
	header += "}\n"
	(root / "src/Profile/UnicodeAlphanumeric.hpp").write_text(header, encoding="utf-8", newline="\n")
	phonetic_ranges: list[int] = []
	begin = 0
	is_in_range: bool = False
	for point in range(0X80, 0X110001): # ASCII の次から最終区間の番兵迄を走査する
		is_phonetic: bool
		if (is_phonetic := point < 0X110000 and is_phonetic_letter(chr(point))) != is_in_range: # 上限の次では文字の属性を照会しない
			if is_in_range:
				phonetic_ranges.append(begin << 21 | point - 1) # 各端のコードポイントを２１ビットで格納する
			begin = point
			is_in_range = is_phonetic
	phonetic_header: str = "#pragma once\n\n#include <array>\n#include <cstdint>\n\n" "namespace Core::UnicodePhonetic {\n"
	# 表音文字と結合文字の区間：上位ビットは先頭，下位２１ビットは末尾，末尾の昇順
	phonetic_header += array_text("Ranges", "uint64_t", phonetic_ranges)
	phonetic_header += "}\n"
	(root / "src/Profile/UnicodePhonetic.hpp").write_text(phonetic_header, encoding="utf-8", newline="\n")
	# 括弧・クォートの一般カテゴリーの字の区間は，空白整理の括弧類の判定に使う（整形仕様 8.3）
	bracket_ranges: list[int] = []
	begin = 0
	kind = ""
	for point in range(0X80, 0X110001): # ASCII は既存の判定を使い，最後の区間を閉じる番兵を加える
		category: str = unicodedata.category(chr(point)) if point < 0X110000 else "" # Unicode の上限の次は区間を閉じる番兵
		if (current := "O" if category in OPENING_CATEGORIES else "C" if category in CLOSING_CATEGORIES else "") != kind:
			if kind:
				bracket_ranges.append((0X8000000000000000 if kind == "C" else 0) | begin << 21 | point - 1) # 最上位ビットは閉じの区間を表す
			begin = point
			kind = current
	bracket_header: str = "#pragma once\n\n#include <array>\n#include <cstdint>\n\n" "namespace Core::UnicodeBracket {\n"
	# 一般カテゴリー Ps, Pi, Pe, Pf の区間：最上位ビットは閉じ (Pe, Pf)，残る上位ビットは先頭，下位２１ビットは末尾，末尾の昇順
	bracket_header += array_text("Ranges", "uint64_t", bracket_ranges)
	bracket_header += "}\n"
	(root / "src/Profile/UnicodeBracket.hpp").write_text(bracket_header, encoding="utf-8", newline="\n")
	# 全角形でない通貨記号の区間は，半角語として扱う通貨記号の判定に使う（整形仕様 8.3）
	currency_ranges: list[int] = []
	begin = 0
	is_in_range = False
	for point in range(0X80, 0X110001): # ASCII の次から最終区間の番兵迄を走査する
		is_currency: bool
		if (is_currency := point < 0X110000 and is_half_width_currency(chr(point))) != is_in_range: # 上限の次では文字の属性を照会しない
			if is_in_range:
				currency_ranges.append(begin << 21 | point - 1) # 各端のコードポイントを２１ビットで格納する
			begin = point
			is_in_range = is_currency
	currency_header: str = "#pragma once\n\n#include <array>\n#include <cstdint>\n\n" "namespace Core::UnicodeCurrency {\n"
	# 通貨記号の区間：上位ビットは先頭，下位２１ビットは末尾，末尾の昇順
	currency_header += array_text("Ranges", "uint64_t", currency_ranges)
	currency_header += "}\n"
	(root / "src/Profile/UnicodeCurrency.hpp").write_text(currency_header, encoding="utf-8", newline="\n")
	# ASCII の外の字の単純な畳込の対応は，大文字・小文字を区別しない名前の順に使う
	case_foldings: list[int] = [
		point << 21 | ord(folded) for point in range(0X80, 0X110000) if (folded := simple_case_fold(chr(point))) != chr(point) # ASCII は既存の判定を使う
	]
	case_folding_header: str = "#pragma once\n\n#include <array>\n#include <cstdint>\n\n" "namespace Core::UnicodeCaseFolding {\n"
	# 単純な畳込の対応：上位ビットは元のコードポイント，下位２１ビットは畳み込んだコードポイント，元のコードポイントの昇順
	case_folding_header += array_text("Mappings", "uint64_t", case_foldings)
	case_folding_header += "}\n"
	(root / "src/Profile/UnicodeCaseFolding.hpp").write_text(case_folding_header, encoding="utf-8", newline="\n")
	print(
		f"Unicode {VERSION}: {len(ranges)} alphanumeric ranges, {len(phonetic_ranges)} phonetic ranges, "
		f"{len(bracket_ranges)} bracket ranges, {len(currency_ranges)} currency ranges, "
		f"{len(case_foldings)} case foldings"
	)
	# 正常終了の返戻
	return 0

def entry_self_check() -> list[str]:
	"""一時領域への生成の終了値・内容を確認する
	生成費用 P と生成物の総バイト数 B に対して O(P+B)
	戻値：
		起動契約又は既存の生成物と違う結果
	送出例外：
		OSError: 既存の生成物又は一時領域を読み書き出来ない場合
	"""
	# 生成物の照合の準備
	original_file: str = __file__
	root: Path = Path(original_file).resolve().parent.parent
	found: list[str] = []
	files: tuple[str, ...] = (
		"src/Profile/UnicodeAlphanumeric.hpp",
		"src/Profile/UnicodePhonetic.hpp",
		"src/Profile/UnicodeBracket.hpp",
		"src/Profile/UnicodeCurrency.hpp",
		"src/Profile/UnicodeCaseFolding.hpp"
	)
	expected: dict[str, bytes] = { name: (root / name).read_bytes() for name in files }
	if unicodedata.unidata_version != VERSION:
		try:
			main()
		except RuntimeError:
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
				found.append("英数字・表音文字の生成の終了値又は内容が変わった")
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
