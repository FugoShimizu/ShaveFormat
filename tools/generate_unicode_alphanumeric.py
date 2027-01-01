#! /usr/bin/env python3
"""Unicode の英数字・表音文字の固定区間表の生成
既存の正規化表と同じ Unicode のバージョンを使う
実行：`python3 tools/generate_unicode_alphanumeric.py`
生成物は `src/Profile/UnicodeAlphanumeric.hpp`, `UnicodePhonetic.hpp`, `UnicodeBracket.hpp`, `UnicodeCurrency.hpp`, `UnicodeCaseFolding.hpp` に置く
"""

from generate_unicode_normalization import array_text, VERSION

import sys
import unicodedata

from pathlib import Path
from tempfile import TemporaryDirectory
from collections.abc import Callable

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

def interval_list(kind_of: Callable[[str], str], marked: str = "") -> list[int]:
	"""ASCII の外で同じ種類の続く区間の取得
	ASCII は既存の判定を使う為に含めない
	Unicode のコードポイント数 U と種類の判定の費用 K に対して O(UK)
	引数：
		kind_of: 文字の種類の取得，区間に含めない字は空の文字列
		marked: 最上位ビットで表す種類
	戻値：
		最上位ビットのフラグ，先頭，下位２１ビットの末尾を持つ値の，末尾の昇順の並び
	"""
	# 種類の変わる位置での区間の区切
	found: list[int] = []
	begin: int = 0
	kind: str = ""
	for point in range(0X80, 0X110001):
		current: str
		if (current := kind_of(chr(point)) if point < 0X110000 else "") != kind: # Unicode の上限の次は区間を閉じる番兵
			if kind:
				found.append((0X8000000000000000 if kind == marked else 0) | begin << 21 | point - 1)
			begin = point
			kind = current
	# 区間の並びの返戻
	return found

def write_table(root: Path, name: str, table: str, values: list[int]) -> None:
	"""整数の表だけを持つヘッダーの書出
	表の要素数 N に対して O(N)
	引数：
		root: 生成先の作業木の根
		name: ヘッダーと名前空間の名前
		table: 表の変数の名前
		values: 表の要素
	送出例外：
		OSError: 書込に失敗する場合
	"""
	# ヘッダーの書出
	header: str = f"#pragma once\n\n#include <array>\n#include <cstdint>\n\nnamespace Core::{name} {{\n"
	(root / f"src/Profile/{name}.hpp").write_text(
		header + array_text(table, "uint64_t", values) + "}\n",
		encoding="UTF-8",
		newline="\n"
	)
	# 書出を終えた後の終了
	return

def bracket_kind(char: str) -> str:
	"""括弧・クォートの一般カテゴリーの種類の取得
	O(1)
	引数：
		char: 判定する１文字
	戻値：
		開きは O，閉じは C，其の他は空の文字列
	"""
	# 一般カテゴリーに依る種類の返戻
	return {"Ps": "O", "Pi": "O", "Pe": "C", "Pf": "C"}.get(unicodedata.category(char), "")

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
	# 文字・数字の区間：最上位ビットは数字，残る上位ビットは先頭，下位２１ビットは末尾，末尾の昇順
	ranges: list[int] = interval_list(alphanumeric_kind, "N")
	write_table(root, "UnicodeAlphanumeric", "Ranges", ranges)
	# 表音文字と結合文字の区間：上位ビットは先頭，下位２１ビットは末尾，末尾の昇順
	phonetic_ranges: list[int] = interval_list(lambda char: "P" if is_phonetic_letter(char) else "")
	write_table(root, "UnicodePhonetic", "Ranges", phonetic_ranges)
	# 空白整理の括弧類の判定に使う一般カテゴリー Ps, Pi, Pe, Pf の区間（整形仕様 8.3）：最上位ビットは閉じ (Pe, Pf)
	bracket_ranges: list[int] = interval_list(bracket_kind, "C")
	write_table(root, "UnicodeBracket", "Ranges", bracket_ranges)
	# 半角語として扱う，全角形でない通貨記号の区間（整形仕様 8.3）
	currency_ranges: list[int] = interval_list(lambda char: "S" if is_half_width_currency(char) else "")
	write_table(root, "UnicodeCurrency", "Ranges", currency_ranges)
	# 大文字・小文字を区別しない名前の順に使う，単純な畳込の対応：上位ビットは元のコードポイント，下位２１ビットは畳み込んだコードポイント
	case_foldings: list[int] = [
		point << 21 | ord(folded) for point in range(0X80, 0X110000) if (folded := simple_case_fold(chr(point))) != chr(point)
	]
	write_table(root, "UnicodeCaseFolding", "Mappings", case_foldings)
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
