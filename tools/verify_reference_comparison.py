#! /usr/bin/env python3
"""観測付とテスト専用の基準側の全テストケース・幅の変種を照合する（整形仕様 12.1）
終了コード・標準出力・警告を含む標準エラーの全行を照合する
使方：`python3 tools/verify_reference_comparison.py [フォーマッター] [基準側] [失敗数の保存先]`
"""

from __future__ import annotations

from verify_case_variants import WIDE, WIDTHS

import os

from pathlib import Path

import subprocess
import sys

from typing import NamedTuple
from collections.abc import Iterator

import concurrent.futures

# 検査のパスと実行設定
ROOT: Path = Path(__file__).resolve().parent.parent
GOLDEN: Path = ROOT / "test_data/golden"
JOBS: int = min(max(int(os.environ.get("SHAVEFMT_JOBS", "2")), 1), 2)

class Comparison(NamedTuple):
	"""１入力・１幅の独立した比較結果"""

	label: str # テストケースと幅
	problems: list[str] # 不一致又は実行失敗

def execute(binary: str, src: bytes, lang: str, width: str) -> subprocess.CompletedProcess[bytes]:
	"""指定した側を実行し，終了結果を返す
	入力・出力長 B と実行時間 T に対して O(B + T)
	引数：
		binary: フォーマッターの実行ファイル
		src: 入力のバイト列
		lang: 入力の言語
		width: 行幅
	戻値：
		終了結果
	送出例外：
		OSError: 子プロセスを起動出来ない場合
		subprocess.TimeoutExpired: 実行時間の上限を超える場合
	"""
	# 子プロセスの終了結果の返戻
	return subprocess.run((binary, "--stdin", "--lang", lang, "--chars", width), input=src, capture_output=True, timeout=30)

def compare(observed: str, reference: str, src: Path, width: str) -> Comparison:
	"""１入力・１幅を両側で順に実行し，実行の失敗と全ての契約上の出力を照合する
	入出力長 B と両側の実行時間 T に対して O(B + T)
	引数：
		observed: 観測付の実行ファイル
		reference: 基準側の実行ファイル
		src: 入力のパス
		width: 行幅
	戻値：
		失敗の説明
	"""
	# １テストケース・１幅の両手順の照合の準備
	label: str = f"{src.relative_to(ROOT)}, width {width}"
	try:
		text: bytes = src.read_bytes()
	except OSError as e:
		# 入力の準備の失敗の返戻
		return Comparison(label, [f"input failed: {e}"])
	results: list[subprocess.CompletedProcess[bytes]] = []
	problems: list[str] = []
	for side, binary in ("observed", observed), ("reference", reference):
		try:
			results.append(execute(binary, text, src.parent.name, width))
		except subprocess.TimeoutExpired as e:
			problems.append(f"{side} timed out after {e.timeout:g}s")
		except (OSError, subprocess.SubprocessError) as e:
			problems.append(f"{side} execution failed: {e}")
	if problems:
		# 側毎に区別した実行の失敗の返戻
		return Comparison(label, problems)
	first, second = results
	if first.returncode != second.returncode:
		problems.append(f"exit status differs: {first.returncode} / {second.returncode}")
	if first.stdout != second.stdout:
		problems.append("standard output differs")
	first_lines: list[bytes] = first.stderr.splitlines()
	if first_lines != (second_lines := second.stderr.splitlines()):
		pos: int = next(
			(idx for idx, pair in enumerate(zip(first_lines, second_lines)) if pair[0] != pair[1]),
			min(len(first_lines), len(second_lines))
		)
		problems.append(f"warnings or observations differ at line {pos + 1}")
	# 一致判定の返戻
	return Comparison(label, problems)

def main() -> int:
	"""`test_data/golden` の全テストケースと共有の幅の変種を照合し，失敗数を報告する
	テストケース数 F，幅数 W，総入出力長 B，総実行時間 T に対して O(FW + B + T)
	戻値：
		全比較の一致は０，不一致又は未実施は１
	送出例外：
		OSError: テストケース・幅・失敗数の記録を読書き出来ない場合
		UnicodeDecodeError: 読み込んだファイルを指定の文字コードで解釈出来ない場合
	"""
	# 実行引数と検査の準備
	product: Path = Path(sys.argv[1]).absolute() if len(sys.argv) > 1 else ROOT / "build/shavefmt"
	reference: str = sys.argv[2] if len(sys.argv) > 2 else str(product.with_name("shavefmt_reference" + product.suffix))
	observed: str = str(product.with_name("shavefmt_observed" + product.suffix))
	cases: list[tuple[Path, str]] = []
	for src in sorted(GOLDEN.glob("*/*.in")):
		chars: Path = src.with_suffix(".chars")
		width: str = chars.read_text().strip() if chars.exists() else "128"
		cases.extend((src, variant) for variant in dict.fromkeys((width, WIDE, *WIDTHS)))
	failures: int = 0
	# 各工程の中では両側を順に実行し，機械全体で本検査の実行を２本迄にする
	with concurrent.futures.ThreadPoolExecutor(max_workers=JOBS) as pool:
		results: Iterator[Comparison] = pool.map(
			compare,
			(observed for _ in cases),
			(reference for _ in cases),
			(src for src, _ in cases),
			(width for _, width in cases)
		)
		for result in results:
			if result.problems:
				failures += 1
				for problem in result.problems:
					print(f"FAIL reference comparison: {result.label}: {problem}", file=sys.stderr)
	if not cases:
		failures += 1
		print("FAIL reference comparison: no inputs selected", file=sys.stderr)
	print(f"reference comparison: {len(cases)} cases, {failures} failed")
	if len(sys.argv) > 3:
		Path(sys.argv[3]).write_text(f"{failures}\n")
	# 検査の終了状態の返戻
	return int(bool(failures))

if __name__ == "__main__":
	sys.exit(main())
