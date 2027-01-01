#! /usr/bin/env python3
"""CLI と VSIX に第三者の通知が在る事と，同じ対象の本文が一致する事と，CLI の項目の名前・種類と tar の所有者・権限が配布条件を満たす事を確かめる"""

from generate_third_party_notices import GRAMMARS

import argparse
import re
import stat
import sys
import tarfile
import zipfile

from pathlib import Path

def verify_notice(data: bytes, archive: Path) -> None:
	"""必要な全ての部品の通知の欠落を検出する
	引数：
		data: 通知の本文
		archive: 対象のアーカイブ
	送出例外：
		ValueError: 通知の部品又は許諾の本文が欠ける場合
	"""
	# 必須の部品の通知の照合
	for name in (
		"tree-sitter runtime",
		"tree-sitter runtime: ICU (lib/src/unicode)",
		*("tree-sitter-" + grammar for grammar in GRAMMARS),
		"Unicode 15.1.0 Character Database (normalisation and alphanumeric tables)"
	):
		if name.encode() + b"\n" + b"=" * 72 not in data:
			raise ValueError(f"{archive}: missing notice for {name}")
	icu: bytes = (
		b"tree-sitter runtime: ICU (lib/src/unicode)\n" + b"=" * 72 + b"\nCOPYRIGHT AND PERMISSION NOTICE (ICU 58 and later)"
	)
	if b"Permission is hereby granted" not in data or b"UNICODE LICENSE V3" not in data or icu not in data:
		raise ValueError(f"{archive}: missing license text")
	if "linux-" in archive.name and (b"GCC runtime: COPYING3" not in data or b"GCC runtime: COPYING.RUNTIME" not in data):
		raise ValueError(f"{archive}: missing statically linked GCC runtime notices")
	# 終了
	return

def verify_directory(directory: Path) -> int:
	"""展開せずに配布物の通知と項目を照合する
	引数：
		directory: 配布物のディレクトリー
	戻値：
		照合したアーカイブの数
	送出例外：
		OSError: アーカイブを読み取れない場合
		ValueError: 通知・許諾の本文又は tar の項目の所有者・権限に不備が有る場合
		tarfile.TarError: tar のアーカイブに不備が有る場合
		zipfile.BadZipFile: ZIP のアーカイブに不備が有る場合
	"""
	# 形式毎の名前を確認し，１つだけの通知を読む
	notices: dict[str, bytes] = {}
	cnt: int = 0
	for path in sorted((*directory.glob("*.tar.gz"), *directory.glob("*.zip"), *directory.glob("*.vsix"))):
		member: str = "extension/THIRD_PARTY_NOTICES" if path.suffix == ".vsix" else "THIRD_PARTY_NOTICES"
		if path.name.endswith(".tar.gz"):
			with tarfile.open(path) as archive:
				members: list[tarfile.TarInfo] = archive.getmembers()
				if len(members) != 3 or {info.name for info in members} != {"LICENSE", "THIRD_PARTY_NOTICES", "shavefmt"}:
					raise ValueError(f"{path}: unexpected, missing or duplicate CLI members")
				if any(
					not info.isfile() or info.uid or info.gid or info.uname != "root" or info.gname != "root" or
					stat.S_IMODE(info.mode) != (0O755 if info.name == "shavefmt" else 0O644) for info in members
				):
					raise ValueError(f"{path}: invalid CLI member type, owner or permissions")
				licenses: list[tarfile.TarInfo] = [info for info in members if info.name == "LICENSE"]
				license_stream: tarfile.ExFileObject|None = archive.extractfile(licenses[0])
				if license_stream is None:
					raise ValueError(f"{path}: unreadable project license")
				with license_stream:
					if not license_stream.read().strip():
						raise ValueError(f"{path}: empty project license")
				stream: tarfile.ExFileObject|None = archive.extractfile(member)
				if stream is None:
					raise ValueError(f"{path}: unreadable notices")
				with stream:
					data: bytes = stream.read()
		else:
			with zipfile.ZipFile(path) as archive:
				names: list[str] = archive.namelist()
				if path.suffix != ".vsix" and (len(names) != 3 or set(names) != {"LICENSE", "THIRD_PARTY_NOTICES", "shavefmt.exe"}):
					raise ValueError(f"{path}: unexpected, missing or duplicate CLI members")
				if names.count(member) != 1:
					raise ValueError(f"{path}: missing or duplicate notices")
				data = archive.read(member)
				if path.suffix != ".vsix" and not archive.read("LICENSE").strip():
					raise ValueError(f"{path}: empty project license")
		verify_notice(data, path)
		match: re.Match[str]|None = re.search(r"(?:darwin|linux|win32)-(?:arm64|x64)", path.name)
		if not match:
			raise ValueError(f"{path}: unrecognised target")
		target: str = match.group().replace("win32-arm64", "win32-x64")
		if target in notices and notices[target] != data:
			raise ValueError(f"{path}: CLI and VSIX notices differ")
		notices[target] = data
		cnt += 1
	if not cnt:
		raise ValueError("no packaged notices to verify")
	# 照合した数の返戻
	return cnt

def main() -> int:
	"""実引数のディレクトリーの配布物を照合する
	戻値：
		全ての照合に成功すれば０
	送出例外：
		OSError: アーカイブを読み取れない場合
		ValueError: 通知・許諾の本文又は tar の項目の所有者・権限に不備が有る場合
		tarfile.TarError: tar のアーカイブに不備が有る場合
		zipfile.BadZipFile: ZIP のアーカイブに不備が有る場合
	"""
	# 検査対象の引数の読取と照合
	parser: argparse.ArgumentParser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("directory", type=Path)
	print(f"third-party notices: {verify_directory(parser.parse_args().directory)} archives verified")
	# 照合の成功の返戻
	return 0

if __name__ == "__main__":
	sys.exit(main())
