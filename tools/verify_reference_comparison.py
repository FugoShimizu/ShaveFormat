#! /usr/bin/env python3
"""観測付とテスト専用の基準側の全テストケース・幅の変種を照合する（整形仕様 12.1）
終了コード・整形結果・標準出力・警告を含む標準エラーの全行を照合する
使方：`python3 tools/verify_reference_comparison.py [フォーマッター] [基準側] [失敗数の保存先]`
"""

from __future__ import annotations

from format_batch import Batch, run_batch
from golden_settings import read_settings
from verify_case_variants import WIDE, WIDTHS

import os
import subprocess
import sys
import concurrent.futures

from pathlib import Path

# 検査のパスと実行設定
ROOT: Path = Path(__file__).resolve().parent.parent
GOLDEN: Path = ROOT / "test_data/golden"
JOBS: int = min(max(int(os.environ.get("SHAVEFMT_JOBS", "2")), 1), 2)

def differences(first: Batch, second: Batch) -> list[str]:
	"""両側の全ての契約上の出力を照合し，不一致の説明を返す
	出力長 B に対して O(B)
	引数：
		first: 観測付の結果
		second: 基準側の結果
	戻値：
		不一致の説明
	"""
	# 終了コードと出力の照合
	problems: list[str] = []
	if first.status != second.status:
		problems.append(f"exit status differs: {first.status} / {second.status}")
	if first.files != second.files or first.stdout != second.stdout:
		problems.append("the output differs")
	# 観測は量が多い為，行の位置は不一致の時だけ求める
	if first.stderr != second.stderr:
		first_lines: list[bytes] = first.stderr.split(b"\n")
		second_lines: list[bytes] = second.stderr.split(b"\n")
		pos: int = next(
			(idx for idx, pair in enumerate(zip(first_lines, second_lines)) if pair[0] != pair[1]),
			min(len(first_lines), len(second_lines))
		)
		problems.append(f"warnings or observations differ at line {pos + 1}")
	# 不一致の返戻
	return problems

def compare(observed: str, reference: str, sources: list[Path], width: str) -> list[str]:
	"""言語と行幅の同じ入力を両側で順に整形し，実行の失敗と不一致の説明を返す
	不一致は１入力ずつ照合し直して原因の入力を示す
	入出力長 B と両側の実行時間 T に対して O(B + T)
	引数：
		observed: 観測付の実行ファイル
		reference: 基準側の実行ファイル
		sources: 言語の同じ入力のパス
		width: 行幅
	戻値：
		不一致又は実行の失敗の説明（入力と行幅を前に付ける）
	"""
	# 両側の整形と照合
	problems: list[str]
	try:
		texts: list[bytes] = [src.read_bytes() for src in sources]
		first, second = (run_batch(binary, texts, sources[0].parent.name, ("--chars", width)) for binary in (observed, reference))
		problems = differences(first, second)
	except (OSError, subprocess.SubprocessError) as e:
		problems = [f"execution failed: {e}"]
	if not problems or len(sources) == 1:
		# 入力の決まる結果の返戻
		return [f"{sources[0].relative_to(ROOT)}, width {width}: {problem}" for problem in problems]
	# 原因の入力の特定
	found: list[str] = [problem for src in sources for problem in compare(observed, reference, [src], width)]
	# 纏めて整形した時だけの不一致も失敗とする一覧の返戻
	return found or [f"{sources[0].parent.name}, width {width}, only in one launch: {problem}" for problem in problems]

def main() -> int:
	"""`test_data/golden` の全テストケースと共有の幅の変種を照合し，失敗数を報告する
	テストケース数 F，幅数 W，総入出力長 B，総実行時間 T に対して O(FW + B + T)
	戻値：
		全比較の一致は０，不一致又は未実施は１
	送出例外：
		OSError: テストケース・幅・失敗数の記録を読書き出来ない場合
		UnicodeDecodeError: 読み込んだファイルを指定の文字コードで解釈出来ない場合
		ValueError: テストケースの一覧に不正な行が在る場合
	"""
	# 実行引数と検査の準備
	product: Path = Path(sys.argv[1]).absolute() if len(sys.argv) > 1 else ROOT / "build/shavefmt"
	reference: str = sys.argv[2] if len(sys.argv) > 2 else str(product.with_name("shavefmt_reference" + product.suffix))
	observed: str = str(product.with_name("shavefmt_observed" + product.suffix))
	groups: dict[tuple[str, str], list[Path]] = {}
	settings: dict[Path, dict[str, str]] = read_settings(GOLDEN)
	for src in sorted(GOLDEN.glob("*/*.in")):
		width: str = settings.get(src, {}).get("chars", "128")
		for variant in dict.fromkeys((width, WIDE, *WIDTHS)):
			groups.setdefault((src.parent.name, variant), []).append(src)
	failures: list[str] = []
	# 各スレッドの中では両側を順に実行し，機械全体で本検査の実行を２本迄にする
	with concurrent.futures.ThreadPoolExecutor(max_workers=JOBS) as pool:
		for problems in pool.map(lambda group: compare(observed, reference, group[1], group[0][1]), groups.items()):
			failures += problems
	if not groups:
		failures.append("no inputs selected")
	for failure in failures:
		print(f"FAIL reference comparison: {failure}", file=sys.stderr)
	print(f"reference comparison: {sum(map(len, groups.values()))} cases, {len(failures)} failed")
	if len(sys.argv) > 3:
		Path(sys.argv[3]).write_text(f"{len(failures)}\n")
	# 検査の終了状態の返戻
	return int(bool(failures))

if __name__ == "__main__":
	sys.exit(main())
