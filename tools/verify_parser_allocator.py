#! /usr/bin/env python3
"""仕様の原文保持と一時名の後始末を，確保失敗の注入で照合する"""

import argparse
import pathlib
import subprocess
import sys
import tempfile

# 原文保持とリソース不足の通知の，条文から手記述した期待
FAILURE_REASON: bytes = b"Error: formatting could not be completed (out of memory or execution resources), left unchanged: "

WRITE_SUMMARY: bytes = (
	b"Formatting check: 0 unchanged, 1 would change, 0 partial, 0 skipped (not checked), 1 failed, "
	b"0 warning(s), 3 path(s) excluded by name, 4 symbolic link(s) not followed.\n"
)

def is_case_passed(
	binary: pathlib.Path,
	original: bytes,
	mode: str,
	countdown: int,
	language: str,
	target: pathlib.Path|None = None,
	is_diff: bool = False
) -> bool:
	"""子プロセスの終了状態・原文・通知を独立した期待と照合する
	引数：
		binary: 失敗を注入する検査用バイナリー
		original: 標準入力へ渡し，保持を照合する全バイト
		mode: 通常実行又は失敗を注入する工程の識別子
		countdown: 失敗迄に許す確保の回数
		language: 入力の言語キー
		target: 書戻の検査対象のパス，標準入力だけの検査では `None`
		is_diff: 差分表示の非常時の要約を検査するか
	戻値：
		確保失敗を実際に注入出来た場合は真，通常に完了した場合は偽
	送出例外：
		RuntimeError: 終了値・通知・原文・書戻の結果又は一時名の後始末が期待と違う場合
		OSError: 検査用バイナリーの起動又は書き戻したファイルの読取に失敗する場合
		subprocess.TimeoutExpired: 子プロセスが３０秒以内に終了しない場合
	"""
	# 検査用バイナリーの起動引数の準備
	args: list[str] = [str(binary), mode, str(countdown), language]
	if target is not None:
		args.append(str(target))
	if is_diff:
		args.append("--diff")
	result: subprocess.CompletedProcess[bytes] = subprocess.run(args, input=original, capture_output=True, check=False, timeout=30)
	if target is not None:
		expected_summary: bytes = (
			WRITE_SUMMARY if
			mode == "write-before" else
			b"Done. 1 formatted, 0 partial, 0 unchanged, 0 skipped, 1 file(s) could not be processed, 2 path(s) could not be read, "
			b"3 path(s) excluded by name, 4 symbolic link(s) not followed.\n"
		)
		if result.returncode != 1 or result.stdout != (b"" if is_diff else expected_summary):
			raise RuntimeError(f"write failure changed its exit status or summary: {result!r}")
		if target.read_bytes() != b"int X;\n":
			raise RuntimeError("write failure changed the publication result")
		if pathlib.Path(str(target) + ".parsing.cpp").read_bytes() != b"int   Y;":
			raise RuntimeError("allocation failure changed the source being parsed")
		if any(target.parent.glob(".shavefmt-*")):
			raise RuntimeError("write failure left a temporary name")
	elif result.returncode not in (0, 1) or result.stdout != original:
		raise RuntimeError(f"parser allocation changed the exit status or original bytes: {result!r}")
	if result.returncode == 1:
		label: bytes = (str(target) + ".parsing.cpp").encode("UTF-8") if target is not None else b"<stdin>"
		expected: bytes = FAILURE_REASON + label + b"\n"
		if is_diff and target is not None:
			expected += expected_summary
		if result.stderr != expected:
			raise RuntimeError(f"resource failure changed its fixed notice, path or remedy: {result!r}")
	elif result.stderr:
		raise RuntimeError(f"successful parsing emitted a failure notice: {result!r}")
	# 確保失敗を実際に注入出来たかの返戻
	return result.returncode == 1

def main() -> int:
	"""既存のゴールデンテストの入力と，公開前後の書戻を順に検査する
	戻値：
		全ての対象言語・工程・原文保持・書戻の条件が通過した場合は０
	送出例外：
		SystemExit: 必須の `--binary` が無い等，コマンドラインの引数が不正な場合
		RuntimeError: テストケースが欠けるか，確保失敗の注入又は保持の検査が失敗する場合
		OSError: 入力・一時ファイルの操作又は検査用バイナリーの起動が失敗する場合
		subprocess.TimeoutExpired: 子プロセスが３０秒以内に終了しない場合
	"""
	# コマンドラインの引数の読取
	parser: argparse.ArgumentParser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--binary", type=pathlib.Path, required=True)
	args: argparse.Namespace = parser.parse_args()
	root: pathlib.Path = pathlib.Path(__file__).resolve().parents[1]
	binary: pathlib.Path = args.binary.resolve()
	languages: tuple[str, ...] = (
		"c",
		"cpp",
		"csharp",
		"java",
		"go",
		"rust",
		"kotlin",
		"swift",
		"php",
		"javascript",
		"typescript",
		"typescriptreact",
		"ruby",
		"python",
		"json",
		"html",
		"css",
		"scss"
	)
	cases: int = 0
	for language in languages:
		fixtures: list[pathlib.Path] = sorted((root / "test_data" / "golden" / language).glob("*.in"))
		if not fixtures:
			raise RuntimeError(f"missing allocation fixture: {language}")
		original: bytes = fixtures[0].read_bytes()
		if is_case_passed(binary, original, "normal", 0, language):
			raise RuntimeError(f"normal parsing injected an allocation failure: {language}")
		cases += 1
		# 確保失敗の非常終了は確保の位置に依らない為，生成では３種の確保関数と外部スキャナーの生成・最初の解析の確保迄，解析では外部スキャナーの生成と最初の解析の確保迄を注入する
		for mode, countdowns in ("parser", 12), ("parse", 4):
			failed: int = 0
			for countdown in range(countdowns):
				failed += is_case_passed(binary, original, mode, countdown, language)
				cases += 1
			if not failed:
				raise RuntimeError(f"allocation failure was not injected: {mode}, {language}")
	# 失敗時だけ BOM・CRLF・末尾改行無も原文の全バイトで保持する
	for original in b"", b"\xef\xbb\xbfint X;\r\n", b"int X;":
		if not is_case_passed(binary, original, "parser", 0, "cpp"):
			raise RuntimeError(f"byte preservation did not inject an allocation failure: {original!r}")
		cases += 1
	with tempfile.TemporaryDirectory(prefix="shavefmt-parser-allocation-") as directory:
		target: pathlib.Path = pathlib.Path(directory).resolve() / "source.cpp"
		for mode in "cancel-before", "cancel-after", "cancel-nested":
			target.write_bytes(b"int   X;")
			if (
				result := subprocess.run([str(binary), mode, "0", "cpp", str(target)], input=b"", capture_output=True, check=False, timeout=30)
			).returncode or result.stdout or result.stderr:
				raise RuntimeError(f"cancelled publication changed its completion contract: {result!r}")
			if target.read_bytes() != b"int X;\n":
				raise RuntimeError("cancelled publication changed the published content")
			if any(target.parent.glob(".shavefmt-*")):
				raise RuntimeError("cancelled publication left a temporary name")
			cases += 1
		for mode in "write-before", "write-after":
			for is_diff in False, True:
				target.write_bytes(b"int   X;")
				pathlib.Path(str(target) + ".parsing.cpp").write_bytes(b"int   Y;")
				if not is_case_passed(binary, b"", mode, 0, "cpp", target, is_diff):
					raise RuntimeError(f"publication did not inject an allocation failure: {mode}, diff={is_diff}")
				cases += 1
	print(f"parser allocation: {cases} cases passed")
	# 全条件の検査成功の返戻
	return 0

if __name__ == "__main__":
	sys.exit(main())
