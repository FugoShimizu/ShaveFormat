#! /usr/bin/env python3
"""Python, Ruby, HTML, CSS のエンコーディング宣言のデコード表の生成
CPython 3.13 のコーデックと Ruby 3.4 の文字対応から，宣言の名前・バイト列・文字の対応を固定し，実行環境の変換器に依らない
HTML, CSS の宣言の表は，WHATWG の Encoding Standard の `indexes.json` と `encodings.json` から作る
Unicode の名前の表は，Python の文字名と Unicode の `NameAliases.txt` の内で Python が引ける別名から作る
実行：`python3 tools/generate_source_encodings.py <NameAliases.txt> <indexes.json> <encodings.json>`
生成物は `src/Util/SourceEncodingData.inc` に置く
"""

import codecs
import encodings
import itertools
import json

from pathlib import Path

import pkgutil
import subprocess
import sys
import unicodedata
import encodings.aliases

PYTHON_VERSION: tuple[int, int] = 3, 13 # 表の出所の CPython のバージョン
RUBY_VERSION: str = "3.4." # 表の出所の Ruby のバージョンの接頭部
UNICODE_VERSION: str = "15.1.0" # Python 3.13 が使う Unicode のバージョン

# 複数バイトの文字を持つ CPython のコーデック（２バイト目と EUC の３バイトの列を数える）
MULTIBYTE_CODECS: frozenset[str] = frozenset(
	{
		"big5",
		"big5hkscs",
		"cp932",
		"cp949",
		"cp950",
		"euc_jis_2004",
		"euc_jisx0213",
		"euc_jp",
		"euc_kr",
		"gb18030",
		"gb2312",
		"gbk",
		"johab",
		"shift_jis",
		"shift_jis_2004",
		"shift_jisx0213"
	}
)

# CPython が宣言を拒む為，宣言の名前として受理しないコーデック
# UTF-16，UTF-32 の原文は ASCII の文字に NUL のバイトを含み，処理系は其の原文を読まない
REJECTED_CODECS: frozenset[str] = (
	frozenset({ "undefined", "utf-16", "utf-16-be", "utf-16-le", "utf-32", "utf-32-be", "utf-32-le" })
)

# 状態・エスケープを持つ物と Unicode のエンコーディングで，表でなく実装の経路で読む CPython のコーデック
SPECIAL_CODECS: frozenset[str] = frozenset(
	{
		"hz",
		"idna",
		"iso2022_jp",
		"iso2022_jp_1",
		"iso2022_jp_2",
		"iso2022_jp_2004",
		"iso2022_jp_3",
		"iso2022_jp_ext",
		"iso2022_kr",
		"punycode",
		"raw-unicode-escape",
		"unicode-escape",
		"utf-7",
		"utf-8",
		"utf-8-sig"
	}
)

# HTML, CSS の宣言で受理する Encoding Standard のエンコーディング（整形仕様 5.1.2）
# 0x00~0x7F のバイトが常に ASCII の同じ文字だけを表し，多バイト文字の一部や状態の切替に使われない物で，UTF-8 は表でなく実装の経路で読む
WHATWG_SINGLE_BYTE_HEADING: str = "Legacy single-byte encodings" # 単一バイトのエンコーディングを纏める `encodings.json` の見出
WHATWG_SHARED_INDEXES: dict[str, str] = { "iso-8859-8-i": "iso-8859-8" } # 他の名前の `index` で読む単一バイトのエンコーディング
WHATWG_EUC_JP: str = "euc-jp" # JIS X 0208, 0212 の `index` と半角片仮名で読むエンコーディング
WHATWG_USER_DEFINED: str = "x-user-defined" # 0x80 以上のバイトを U+F780 からの私用面の文字へ読むエンコーディング
SYNTHETIC_START: int = 0XF0000 # 合成の文字の範囲の先頭（第１５面の私用面）
SYNTHETIC_COUNT: int = 0XFFFE # 合成の文字の範囲の数（第１５面の私用面の U+FFFFD 迄）

# ASCII 互換の Ruby のエンコーディング毎に，有効な１文字のバイト列と Unicode の対応を JSON の行で出す
# Unicode へ変換出来ない有効な文字は，Ruby が読む文字境界を保つ為に第１５面の私用面の合成の文字へ順に対応させる
# 合成の文字は表の範囲を連続させる為の値で，デコードは入力毎に固有の私用面の文字へ読み替える為，範囲の数を超えた分は先頭へ戻る
# 変換出来る文字が合成の範囲以上に読める場合は，合成の文字と区別出来ない為に生成を止める
RUBY_SCRIPT: str = r"""
require 'json'
Encoding.list.select(&:ascii_compatible?).each do |enc|
  next if enc.name.start_with?('UTF') || enc.name == 'CESU-8'
  points = {}
  synthetic = 0
  add = lambda do |bytes|
    text = bytes.pack('C*').force_encoding(enc)
    next unless text.valid_encoding? && text.length == 1
    begin
      value = text.encode('UTF-8').codepoints
      raise "#{enc.name} decodes #{bytes} to a synthetic point" if value.any? { |point| point >= SYNTHETIC_START }
    rescue EncodingError
      value = bytes.size == 1 && bytes[0] < 128 ? bytes : [SYNTHETIC_START + synthetic % SYNTHETIC_COUNT]
      synthetic += 1 unless bytes.size == 1 && bytes[0] < 128
    end
    key = bytes.reduce(1) { |key, byte| (key << 8) | byte }
    points[key] = value
  end
  256.times { |a| add.call([a]) }
  (128..255).each { |a| 256.times { |b| add.call([a,b]) } }
  if enc.name.start_with?('EUC','euc','CP51932') || enc.name == 'Emacs-Mule' || enc.name.start_with?('stateless')
    [0x8e,0x8f,0x90,0x91,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99].each do |a|
      (0xa0..0xff).each { |b| (0xa0..0xff).each { |c| add.call([a,b,c]) } }
    end
  end
  if enc.name == 'EUC-TW'
    (0xa1..0xb0).each { |b| (0xa1..0xfe).each { |c| (0xa1..0xfe).each { |d| add.call([0x8e,b,c,d]) } } }
  end
  puts JSON.generate([enc.name, enc.names.reject { |n| ['locale','external','internal','filesystem'].include?(n) }, points])
  STDOUT.flush
end
"""

def add_table(
	points: dict[int, list[int]],
	names: set[str],
	registry: str,
	ranges: list[list[int]],
	tables: list[tuple[int, int]],
	seen: dict[tuple[tuple[int, ...], ...], int],
	aliases: list[tuple[str, int, str]]
) -> None:
	"""バイト列のキー順の対応を連続範囲へ纏め，同じ対応の表を共有して名前を登録する
	対応の数 N に対し O(N log N)
	引数：
		points: 先頭に１を置いたバイト列のキーと文字の並び
		names: 表を引く宣言の名前
		registry: 名前を定める処理系（`EncodingRegistry` の列挙子の名前）
		ranges: 全ての表の範囲の格納先
		tables: 表毎の範囲の開始と数の格納先
		seen: 同じ対応の表の格納先
		aliases: 名前と表の対応の格納先
	"""
	rows: list[list[int]] = []
	for key, sequence in sorted(points.items()):
		if not sequence or len(sequence) > 3: # 各２１ビットに３文字迄を格納する
			continue
		value: int = sum(point + 1 << 21 * index for index, point in enumerate(sequence))
		if rows and key == rows[-1][1] + 1 and value == rows[-1][2] + key - rows[-1][0] and value < 0X200000: # １文字の連続だけを纏める
			rows[-1][1] = key
		else:
			rows.append([key, key, value])
	signature: tuple[tuple[int, ...], ...] = tuple(map(tuple, rows))
	if signature not in seen:
		seen[signature] = len(tables)
		tables.append((len(ranges), len(rows)))
		ranges.extend(rows)
	for name in names:
		aliases.append((name.lower() if registry == "Ruby" else name.lower().replace("_", "-"), seen[signature], registry))
	# 終了
	return

def whatwg_points(indexes: dict[str, list[int|None]], encodings: list[dict]) -> dict[str, dict[int, list[int]]]:
	"""Encoding Standard の各デコーダーが１文字に読むバイト列の対応の作成
	デコーダーがエラーを返すバイト列は登録しない
	`index` の要素の総数 N に対し O(N)
	引数：
		indexes: `indexes.json` の `index` 毎のコードポイント（空きは `None`）
		encodings: `encodings.json` の見出毎のエンコーディング
	戻値：
		エンコーディングの名前毎の，先頭に１を置いたバイト列のキーと文字の並び
	"""
	ascii_points: dict[int, list[int]] = { 0X100 | byte: [byte] for byte in range(0X80) }
	result: dict[str, dict[int, list[int]]] = {}
	single_byte: list[str] = [
		encoding["name"].lower() for group in encodings if group["heading"] == WHATWG_SINGLE_BYTE_HEADING for encoding in
		group["encodings"]
	]
	for name in single_byte:
		points: dict[int, list[int]] = dict(ascii_points)
		for pointer, point in enumerate(indexes[WHATWG_SHARED_INDEXES.get(name, name)]):
			if point is not None: # `index` の空きのバイトはエラー
				points[0X180 + pointer] = [point]
		result[name] = points
	result[WHATWG_USER_DEFINED] = ascii_points | { 0X180 + offset: [0XF780 + offset] for offset in range(0X80) }
	# EUC-JP は 0x8E の後の 0xA1~0xDF を半角片仮名，0xA1~0xFE の２バイトを JIS X 0208，0x8F の後の２バイトを JIS X 0212 で読む
	points = dict(ascii_points)
	for byte in range(0XA1, 0XE0):
		points[0X18E00 | byte] = [0XFF61 - 0XA1 + byte]
	for prefix, index in (0X1, "jis0208"), (0X18F, "jis0212"):
		for pointer, point in enumerate(indexes[index][:94 * 94]): # 先頭・後続のバイトが 0xA1~0xFE に収まる `index` の範囲
			if point is not None:
				points[prefix << 16 | 0XA1 + pointer // 94 << 8 | 0XA1 + pointer % 94] = [point]
	result[WHATWG_EUC_JP] = points
	# 名前毎の対応の返戻
	return result

def pack_varints(values: list[int]) -> bytes:
	"""非負整数の７ビット単位の可変長の連結
	値の数 N に対し O(N)
	引数：
		values: エンコードする値
	戻値：
		下位から７ビット毎に継続ビットを付けたバイト列
	"""
	data: bytearray = bytearray()
	for value in values:
		while value > 127: # ７ビットを超える値は継続ビットを立てる
			data.append(value & 127 | 128)
			value >>= 7
		data.append(value)
	# 連結したバイト列の返戻
	return bytes(data)

def packed_text(name: str, data: bytes) -> str:
	"""バイト列を１行に２４個ずつの符号無の文字の配列として出力する
	文字列への参照の配列にすると起動時に要素毎のアドレスの再配置が要る為，参照を持たない配列で持つ
	バイト数 B に対し O(B)
	引数：
		name: 配列の名前
		data: 格納するバイト列
	戻値：
		C++ の配列定義
	"""
	# 配列定義の返戻
	return (
		f"static constexpr unsigned char {name}[] {{\n" +
		",\n".join("\t" + ", ".join(map(str, data[at:at + 24])) for at in range(0, len(data), 24)) + "\n};\n"
	)

def main(argv: list[str]) -> int:
	"""宣言のデコード表の生成
	コーデック数 C と各コーデックの列挙するバイト列の数 E，Unicode のコードポイント数 U に対し O(C E + U)
	引数：
		argv: 起動引数（１番目は Unicode の `NameAliases.txt`，２番目は Encoding Standard の `indexes.json`，３番目は `encodings.json`）
	戻値：
		正常終了は０
	送出例外：
		OSError: 資料又は生成物の読み書きに失敗する場合
		json.JSONDecodeError: Encoding Standard の資料を JSON として読めない場合
		RuntimeError: Python, Ruby, Unicode のバージョンが表の出所と一致しない場合
		subprocess.CalledProcessError: Ruby の列挙が失敗した場合
	"""
	# 表の出所のバージョンの照合
	if sys.version_info[:2] != PYTHON_VERSION or unicodedata.unidata_version != UNICODE_VERSION:
		raise RuntimeError(f"Python {PYTHON_VERSION} with Unicode {UNICODE_VERSION} is required")
	ruby_version: str = subprocess.run(["ruby", "-e", "print RUBY_VERSION"], capture_output=True, check=True, text=True).stdout
	if not ruby_version.startswith(RUBY_VERSION):
		raise RuntimeError(f"Ruby {RUBY_VERSION}x is required, got {ruby_version}")
	ranges: list[list[int]] = []
	tables: list[tuple[int, int]] = []
	seen: dict[tuple[tuple[int, ...], ...], int] = {}
	aliases: list[tuple[str, int, bool]] = []
	names: set[str] = (
		set(encodings.aliases.aliases.values()) | { module.name for module in pkgutil.iter_modules(encodings.__path__) }
	)
	by_codec: dict[str, set[str]] = {}
	for name in sorted(names | set(encodings.aliases.aliases)):
		try:
			codec: codecs.CodecInfo = codecs.lookup(name)
		except LookupError:
			continue
		if codec._is_text_encoding:
			by_codec.setdefault(codec.name, set()).add(name)
	for codec_name, labels in sorted(by_codec.items()):
		if codec_name in SPECIAL_CODECS or codec_name in REJECTED_CODECS:
			continue
		points: dict[int, list[int]] = {}
		def add(sequence: list[int]) -> None:
			"""１文字に読めるバイト列の登録
			バイト列の長さに対し O(1)
			引数：
				sequence: 読むバイト列
			"""
			try:
				value: str = bytes(sequence).decode(codec_name)
			except (LookupError, UnicodeError):
				# 読めないバイト列を登録しない事の返戻
				return
			if value and len(value) < 4: # ３文字迄の並びを１つの範囲へ格納する
				points[int.from_bytes(b"\1" + bytes(sequence), "big")] = list(map(ord, value))
			# 終了
			return
		for lead in range(256):
			add([lead])
		if codec_name in MULTIBYTE_CODECS:
			for lead in range(128, 256): # ASCII より上の先頭バイトだけが後続を持つ
				if 0X100 | lead in points:
					continue
				for trail in range(256):
					add([lead, trail])
			if codec_name.startswith("euc_"):
				for second, third in itertools.product(range(0XA1, 0XFF), repeat=2): # JIS X 0212, 0213 の第２面の範囲
					add([0X8F, second, third])
		add_table(points, labels | { codec_name }, "Python", ranges, tables, seen, aliases)
	ruby: subprocess.CompletedProcess[str] = subprocess.run(
		["ruby", "-e", f"SYNTHETIC_START = {SYNTHETIC_START}\nSYNTHETIC_COUNT = {SYNTHETIC_COUNT}\n" + RUBY_SCRIPT],
		capture_output=True,
		check=True,
		text=True
	)
	for line in ruby.stdout.splitlines():
		encoding_name: str
		labels_list: list[str]
		ruby_points: dict[str, list[int]]
		encoding_name, labels_list, ruby_points = json.loads(line)
		add_table({ int(key): value for key, value in ruby_points.items() }, set(labels_list), "Ruby", ranges, tables, seen, aliases)
	for whatwg_name, whatwg_table in (
		whatwg_points(json.loads(Path(argv[2]).read_text(encoding="utf-8")), json.loads(Path(argv[3]).read_text(encoding="utf-8")))
		.items()
	):
		add_table(whatwg_table, { whatwg_name }, "Whatwg", ranges, tables, seen, aliases)
	# GB18030 の４バイトの列は，ポインターの連続範囲として別に持つ
	wide: list[list[int]] = []
	for (
		first,
		second,
		third,
		fourth
	) in itertools.product(range(0X81, 0XFF), range(0X30, 0X3A), range(0X81, 0XFF), range(0X30, 0X3A)):
		try:
			point: int = ord(bytes([first, second, third, fourth]).decode("gb18030"))
		except UnicodeError:
			continue
		pointer: int = (((first - 0X81) * 10 + second - 0X30) * 126 + third - 0X81) * 10 + fourth - 0X30
		if wide and pointer == wide[-1][1] + 1 and point == wide[-1][2] + pointer - wide[-1][0]:
			wide[-1][1] = pointer
		else:
			wide.append([pointer, pointer, point])
	registry: set[str] = { name.replace("_", "-") for name in encodings.aliases.aliases }
	special: list[tuple[str, str]] = sorted(
		{ (label.lower().replace("_", "-"), name) for name in SPECIAL_CODECS & by_codec.keys() for label in by_codec[name] | { name } }
	)
	# 範囲は先頭の差・長さ・文字の可変長整数で詰め，表毎に先頭の差を０から数えて其の表の範囲だけを読める様にする
	# 表の開始は範囲の番号でなく，詰めたバイト列の位置で持つ
	range_data: bytearray = bytearray()
	offsets: list[int] = []
	for start, size in tables:
		offsets.append(len(range_data))
		previous: int = 0
		for first, last, point in ranges[start:start + size]:
			range_data += pack_varints([first - previous, last - first, point])
			previous = first
	unicode_names: dict[str, int] = {
		unicodedata.name(chr(point)): point for point in range(0X110000) if unicodedata.name(chr(point), None)
	}
	for line in Path(argv[1]).read_text(encoding="utf-8").splitlines():
		if not line or line.startswith("#"):
			continue
		alias: str = line.split(";")[1]
		try:
			unicode_names[alias] = ord(unicodedata.lookup(alias))
		except KeyError:
			continue
	name_data: bytearray = bytearray()
	previous_name: str = ""
	for name, point in sorted(unicode_names.items()):
		prefix: int = next(
			(index for index, pair in enumerate(zip(previous_name, name)) if pair[0] != pair[1]),
			min(len(previous_name), len(name))
		)
		name_data += pack_varints([prefix]) + name[prefix:].encode("ascii") + b"\0" + pack_varints([point])
		previous_name = name
	text: str = packed_text("PackedSourceRanges", bytes(range_data))
	text += (
		"\nconstexpr EncodingTable EncodingTables[] {\n" +
		",\n".join(f"\t{{ {offset}, {size} }}" for offset, (_, size) in zip(offsets, tables)) + "\n};\n"
	)
	text += f"\nconstexpr char32_t SyntheticPointStart = 0X{SYNTHETIC_START:X};\n"
	alias_rows: list[str] = []
	for name, index, alias_registry in sorted(set(aliases)):
		alias_rows.append(
			f"\t{{ \"{name}\", {index}, EncodingRegistry::{alias_registry}, "
			f"{str(alias_registry == 'Python' and name in registry).lower()} }}"
		)
	text += "\nconstexpr EncodingAlias EncodingAliases[] {\n" + ",\n".join(alias_rows) + "\n};\n"
	text += (
		"\nconstexpr EncodingRange Gb18030Ranges[] {\n" +
		",\n".join(f"\t{{ 0X{first:X}, 0X{last:X}, 0X{point:X} }}" for first, last, point in wide) + "\n};\n"
	)
	text += (
		"\nconstexpr SpecialAlias SpecialAliases[] {\n" +
		",\n".join(f"\t{{ \"{label}\", \"{codec_name}\", {str(label in registry).lower()} }}" for label, codec_name in special) +
		"\n};\n"
	)
	text += "\n" + packed_text("PackedUnicodeNames", bytes(name_data))
	output: Path = Path(__file__).resolve().parent.parent / "src/Util/SourceEncodingData.inc"
	# 改行は環境に依らず LF（Windows の既定の CRLF へ変えない）
	output.write_text(text, encoding="utf-8", newline="\n")
	print(
		f"{len(tables)} tables, {len(ranges)} ranges, {len(set(aliases))} aliases, {len(wide)} GB18030 ranges, "
		f"{len(special)} special aliases, {len(unicode_names)} Unicode names; {output.stat().st_size} bytes"
	)
	# 正常終了の返戻
	return 0

if __name__ == "__main__":
	sys.exit(main(sys.argv))
