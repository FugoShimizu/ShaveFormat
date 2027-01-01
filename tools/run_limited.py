#! /usr/bin/env python3
"""子プロセスの実時間を制限し，時間切れを終了コード１２４で報告する"""

import argparse
import math
import subprocess
import sys

def run(command: list[str], seconds: float) -> int:
	"""入出力を継承して子を実行し，期限を超えた子を回収する
	引数：
		command: 実行ファイルと実引数，`seconds`: 正の有限な制限秒数
	戻値：
		子の終了値，信号終了は１２８＋信号番号，時間切は１２４
	送出例外：
		OSError: 子プロセスを起動出来ない場合
	"""
	# 制限時間付の子プロセスの実行
	try:
		result: subprocess.CompletedProcess[bytes] = subprocess.run(command, timeout=seconds, check=False)
	except subprocess.TimeoutExpired:
		print(f"timed out after {seconds:g}s: {command[0]}", file=sys.stderr)
		# 時間切の終了値の返戻
		return 124
	# 子の終了値の返戻
	return result.returncode if result.returncode > -1 else 128 - result.returncode

def main() -> int:
	"""コマンドと制限時間を受け取り，実行の終了値を返す
	戻値：
		子の終了値，時間切は１２４，起動失敗は１２７
	送出例外：
		SystemExit: 制限時間又はコマンドが不正な場合
	"""
	# コマンドと制限時間の解釈
	parser: argparse.ArgumentParser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--seconds", type=float, default=30)
	parser.add_argument("command", nargs=argparse.REMAINDER)
	args: argparse.Namespace = parser.parse_args()
	if not math.isfinite(args.seconds) or args.seconds <= 0.0:
		parser.error("--seconds must be finite and positive")
	command: list[str] = args.command[1:] if args.command[:1] == ["--"] else args.command
	if not command:
		parser.error("a command is required")
	try:
		# 実行の終了値の返戻
		return run(command, args.seconds)
	except OSError as e:
		print(f"could not execute {command[0]}: {e}", file=sys.stderr)
		# 起動の失敗の終了値の返戻
		return 127

if __name__ == "__main__":
	sys.exit(main())
