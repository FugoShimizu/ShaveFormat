#! /usr/bin/env python3
"""配布物の項目・権限の検査が正常な書庫を受理し，不正な書庫を拒む事を確かめる"""

from generate_third_party_notices import GRAMMARS

import io

from pathlib import Path

import subprocess
import sys
import tarfile
import tempfile
import zipfile

def main() -> int:
	"""自作の小さな書庫だけで配布物の検査を実行する
	書庫数 K・検査の実行費用 Q に対して O(K Q)
	戻値：
		全ての検査に成功すれば０
	送出例外：
		AssertionError: 正常な書庫を拒否するか，不正な書庫を受理した場合
		OSError: 一時書庫を作成又は検査を実行出来ない場合
	"""
	# 通知の検査を通る最小の本文を用意し，書庫の構造だけを変える
	notices: bytes = b"Permission is hereby granted\nUNICODE LICENSE V3\n" + b"".join(
		name.encode() + b"\n" + b"=" * 72 + b"\n" for name in (
			"tree-sitter runtime",
			*("tree-sitter-" + grammar for grammar in GRAMMARS),
			"Unicode 15.1.0 Character Database (normalization and alphanumeric tables)"
		)
	) + b"tree-sitter runtime: ICU (lib/src/unicode)\n" + b"=" * 72 + b"\nCOPYRIGHT AND PERMISSION NOTICE (ICU 58 and later)\n"
	verifier: Path = Path(__file__).with_name("verify_release_notices.py")
	count: int = 0
	with tempfile.TemporaryDirectory(prefix="shaveformat-release-archives-") as temporary:
		root: Path = Path(temporary)
		release: Path = root / "release"
		release.mkdir()
		# VSIX の固有の項目は CLI の名前の制限へ巻き込まない
		with zipfile.ZipFile(release / "shavefmt-darwin-x64-0.2.0.vsix", "w") as archive:
			archive.writestr("extension/package.json", b"{}\n")
			archive.writestr("extension/THIRD_PARTY_NOTICES", notices)
		# 名前・種類・所有者・権限の各条件を独立に変える
		for variant in (
			"absolute",
			"directory",
			"duplicate",
			"extra",
			"gid",
			"gname",
			"hardlink",
			"license-executable",
			"missing",
			"not-executable",
			"parent",
			"setgid",
			"setuid",
			"sticky",
			"symlink",
			"uid",
			"uname",
			"valid",
			"writable"
		):
			archive_path: Path = release / "shavefmt-darwin-x64.tar.gz"
			with tarfile.open(archive_path, "w:gz") as archive:
				for name in "LICENSE", "THIRD_PARTY_NOTICES", "shavefmt":
					if name == "shavefmt" and variant == "missing":
						continue
					info: tarfile.TarInfo = tarfile.TarInfo(name)
					info.uname: str = "root"
					info.gname: str = "root"
					info.mode: int = 0O755 if name == "shavefmt" else 0O644
					data: bytes = notices if name == "THIRD_PARTY_NOTICES" else b"alpha\n"
					if name == "shavefmt":
						if variant in ("absolute", "parent"):
							info.name: str = "/shavefmt" if variant == "absolute" else "../shavefmt"
						elif variant in ("directory", "hardlink", "symlink"):
							info.type: bytes = { "directory": tarfile.DIRTYPE, "hardlink": tarfile.LNKTYPE, "symlink": tarfile.SYMTYPE }[variant]
							info.linkname: str = "LICENSE"
						elif variant in ("gid", "gname", "uid", "uname"):
							setattr(info, variant, "alpha" if variant.endswith("name") else 1)
						elif variant in ("not-executable", "setgid", "setuid", "sticky", "writable"):
							info.mode: int = { "not-executable": 0O644, "setgid": 0O2755, "setuid": 0O4755, "sticky": 0O1755, "writable": 0O777 }[variant]
					elif name == "LICENSE" and variant == "license-executable":
						info.mode: int = 0O755
					info.size: int = len(data) if info.isfile() else 0
					archive.addfile(info, io.BytesIO(data))
					if name == "shavefmt" and variant in ("duplicate", "extra"):
						if variant == "extra":
							info.name: str = "alpha"
						archive.addfile(info, io.BytesIO(data))
			result: subprocess.CompletedProcess[bytes] = (
				subprocess.run([sys.executable, "-B", str(verifier), str(release)], capture_output=True, check=False)
			)
			if (not result.returncode) != (variant == "valid"):
				raise AssertionError((variant, result))
			count += 1
		archive_path.unlink()
		# ZIP も名前の集合と重複を照合する
		for variant in "extra", "missing", "parent", "valid":
			archive_path = release / "shavefmt-win32-x64.zip"
			with zipfile.ZipFile(archive_path, "w") as archive:
				archive.writestr("LICENSE", b"alpha\n")
				archive.writestr("THIRD_PARTY_NOTICES", notices)
				if variant != "missing":
					archive.writestr("../shavefmt.exe" if variant == "parent" else "shavefmt.exe", b"alpha\n")
				if variant == "extra":
					archive.writestr("alpha", b"alpha\n")
			result = subprocess.run([sys.executable, "-B", str(verifier), str(release)], capture_output=True, check=False)
			if (not result.returncode) != (variant == "valid"):
				raise AssertionError((variant, result))
			count += 1
	print(f"release archives: {count} cases verified")
	# 検査成功の返戻
	return 0

if __name__ == "__main__":
	sys.exit(main())
