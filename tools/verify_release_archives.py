#! /usr/bin/env python3
"""配布物の項目・権限・通知の検査が正常な書庫を受理し，不正な書庫を其の理由で拒む事を確かめる"""

from __future__ import annotations

from generate_third_party_notices import GRAMMARS
from verify_release_notices import verify_directory

import io
import sys
import tarfile
import tempfile
import zipfile

from pathlib import Path
from typing import NamedTuple

class Member(NamedTuple):
	"""書庫の１項目"""

	name: str # 名前
	data: bytes # 本文
	mode: int = 0O644 # 権限
	type: bytes = tarfile.REGTYPE # 種類
	uid: int = 0 # 所有者の番号
	gid: int = 0 # グループの番号
	uname: str = "root" # 所有者の名前
	gname: str = "root" # グループの名前

def notices(names: tuple[str, ...]) -> bytes:
	"""通知の検査を通る最小の本文を組み立てる
	部品数 N に対して O(N)
	引数：
		names: 通知に含める部品の名前
	戻値：
		通知の本文
	"""
	# 許諾の本文と部品毎の見出の返戻
	return (
		b"Permission is hereby granted\nUNICODE LICENSE V3\n" + b"".join(name.encode() + b"\n" + b"=" * 72 + b"\n" for name in names) +
		b"tree-sitter runtime: ICU (lib/src/unicode)\n" + b"=" * 72 + b"\nCOPYRIGHT AND PERMISSION NOTICE (ICU 58 and later)\n"
	)

def write_archive(path: Path, members: list[Member]) -> None:
	"""名前の拡張子の形式で書庫を書き出す
	本文の総バイト数 B に対して O(B)
	引数：
		path: 書庫のパス
		members: 書庫の項目
	送出例外：
		OSError: 書庫を書き出せない場合
	"""
	# ZIP と VSIX は名前と本文だけを持つ
	if not path.name.endswith(".tar.gz"):
		with zipfile.ZipFile(path, "w") as archive:
			for member in members:
				archive.writestr(member.name, member.data)
		# 終了
		return
	with tarfile.open(path, "w:gz") as archive:
		for member in members:
			info: tarfile.TarInfo = tarfile.TarInfo(member.name)
			info.mode, info.type, info.uid, info.gid, info.uname, info.gname = member[2:]
			info.linkname: str = "LICENSE" if member.type in (tarfile.LNKTYPE, tarfile.SYMTYPE) else ""
			info.size: int = len(member.data) if info.isfile() else 0
			archive.addfile(info, io.BytesIO(member.data))
	# 終了
	return

def main() -> int:
	"""自作の小さな書庫だけで配布物の検査を実行する
	書庫数 K・検査の実行費用 Q に対して O(K Q)
	戻値：
		全ての検査に成功すれば０
	送出例外：
		AssertionError: 正常な書庫を拒否するか，不正な書庫を受理したか，別の理由で拒んだ場合
		OSError: 一時書庫を作成出来ない場合
	"""
	# 正常な書庫の項目
	parts: tuple[str, ...] = (
		"tree-sitter runtime",
		*("tree-sitter-" + grammar for grammar in GRAMMARS),
		"Unicode 15.1.0 Character Database (normalisation and alphanumeric tables)"
	)
	complete: bytes = notices(parts)
	license: Member = Member("LICENSE", b"alpha\n")
	notice: Member = Member("THIRD_PARTY_NOTICES", complete)
	binary: Member = Member("shavefmt", b"alpha\n", 0O755)
	windows: Member = binary._replace(name="shavefmt.exe")
	# VSIX の固有の項目は CLI の名前の制限へ巻き込まない
	extension: list[Member] = [Member("extension/package.json", b"{}\n"), notice._replace(name="extension/THIRD_PARTY_NOTICES")]
	names_error: str = "unexpected, missing or duplicate CLI members"
	attributes_error: str = "invalid CLI member type, owner or permissions"
	# 名前・種類・所有者・権限・通知の各条件を独立に変えた書庫と，拒む理由（受理する書庫は空文字列）
	cases: list[tuple[str, list[Member], str]] = [
		("darwin-x64.tar.gz", [license, notice, binary], ""),
		*(
			("darwin-x64.tar.gz", [license, notice, *members], names_error) for members in (
				[],
				[binary, binary],
				[binary, binary._replace(name="alpha")],
				[binary._replace(name="/shavefmt")],
				[binary._replace(name="../shavefmt")]
			)
		),
		*(
			("darwin-x64.tar.gz", [license, notice, member], attributes_error) for member in (
				*(binary._replace(type=kind) for kind in (tarfile.DIRTYPE, tarfile.LNKTYPE, tarfile.SYMTYPE)),
				*(binary._replace(mode=mode) for mode in (0O644, 0O777, 0O1755, 0O2755, 0O4755)),
				binary._replace(uid=1),
				binary._replace(gid=1),
				binary._replace(uname="alpha"),
				binary._replace(gname="alpha")
			)
		),
		("darwin-x64.tar.gz", [license._replace(mode=0O755), notice, binary], attributes_error),
		("darwin-x64.tar.gz", [license._replace(data=b"\n"), notice, binary], "empty project license"),
		("darwin-x64.tar.gz", [license, notice._replace(data=notices(parts[:-1])), binary], "missing notice for Unicode 15.1.0"),
		(
			"darwin-x64.tar.gz",
			[license, notice._replace(data=complete.replace(b"UNICODE LICENSE V3", b"")), binary],
			"missing license text"
		),
		("darwin-x64.tar.gz", [license, notice._replace(data=complete + b"alpha\n"), binary], "CLI and VSIX notices differ"),
		("linux-x64.tar.gz", [license, notice, binary], "missing statically linked GCC runtime notices"),
		(
			"linux-x64.tar.gz",
			[license, notice._replace(data=complete + b"GCC runtime: COPYING3\nGCC runtime: COPYING.RUNTIME\n"), binary],
			""
		),
		("alpha.tar.gz", [license, notice, binary], "unrecognised target"),
		("win32-x64.zip", [license, notice, windows], ""),
		*(
			("win32-x64.zip", [license, notice, *members], names_error) for members in
			([], [windows, windows._replace(name="alpha")], [windows._replace(name="../shavefmt.exe")])
		),
		("win32-x64.zip", [license._replace(data=b""), notice, windows], "empty project license"),
		("linux-arm64.vsix", extension[:1], "missing or duplicate notices")
	]
	with tempfile.TemporaryDirectory(prefix="shaveformat-release-archives-") as temporary:
		release: Path = Path(temporary)
		problems: list[str] = []
		# 書庫の無いディレクトリーの拒否
		try:
			verify_directory(release)
			problems.append("empty directory: accepted")
		except ValueError:
			pass
		# 正常な VSIX と並べた書庫毎の照合
		write_archive(release / "shavefmt-darwin-x64-0.2.0.vsix", extension)
		for idx, (suffix, members, expected) in enumerate(cases):
			path: Path = release / f"shavefmt-{suffix}"
			write_archive(path, members)
			found: str = ""
			try:
				verify_directory(release)
			except ValueError as e:
				found = str(e)
			path.unlink()
			if expected not in found or not expected and found:
				problems.append(f"case {idx} ({suffix}): expected {expected or 'acceptance'}, found {found or 'acceptance'}")
	if problems:
		raise AssertionError("\n".join(problems))
	print(f"release archives: {len(cases) + 1} cases verified")
	# 検査成功の返戻
	return 0

if __name__ == "__main__":
	sys.exit(main())
