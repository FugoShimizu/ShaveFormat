#! /usr/bin/env python3
"""多くの入力を１回の起動で整形する，検査のツールの共通の処理
検査の時間の殆どが１入力毎のプロセスの起動で占められる為，言語と行幅の同じ入力を纏めて渡す
"""

from __future__ import annotations

import re
import subprocess
import tempfile

from pathlib import Path
from typing import NamedTuple
from collections.abc import Sequence

# １回の起動の実行の上限の秒数（複数の入力，１つの入力）
TIMEOUTS: tuple[int, int] = 300, 30
# 通知の行の入力の名前 (`[warn] 0.in:1:1: …`, `Error: …: 0.in: …`)
NAME: re.Pattern[str] = re.compile(r"^(?:\[[a-z]+\] |Error: (?:[^:]+: )?)([0-9]+)\.in(?=:)")

class Formatted(NamedTuple):
	"""１入力の整形の結果"""

	output: bytes # 整形結果（見送・失敗・無変更は入力の儘）
	messages: list[str] # 標準入力の時と同じ名前へ換えた通知の行（異常な終了と時間切も `Error: ` の行にする）

class Batch(NamedTuple):
	"""１回の起動の結果"""

	status: int # 終了コード
	files: list[bytes] # 入力の順の整形結果
	stdout: bytes # 標準出力の全体
	stderr: bytes # 標準エラーの全体

def run_batch(binary: str, sources: Sequence[bytes], lang: str, options: Sequence[str]) -> Batch:
	"""言語と設定の同じ入力を１回の起動で整形し，プロセスの結果を其の儘返す
	入出力の総バイト数 B・実行時間 T に対して O(B + T)
	引数：
		binary: フォーマッターの実行ファイル
		sources: 入力のバイト列の並び
		lang: 入力の言語
		options: 行幅等の追加の実引数
	戻値：
		終了コード・整形結果・標準出力・標準エラー
	送出例外：
		OSError: 一時ファイルを読書き出来ないか，フォーマッターを起動出来ない場合
		subprocess.TimeoutExpired: 実行時間の上限を超える場合
	"""
	# 入力の一時ファイルへの書出と整形
	with tempfile.TemporaryDirectory(prefix="format_batch.") as name:
		paths: list[Path] = [Path(name) / f"{idx}.in" for idx in range(len(sources))]
		for path, source in zip(paths, sources):
			path.write_bytes(source)
		result: subprocess.CompletedProcess[bytes] = subprocess.run(
			(str(Path(binary).absolute()), "--write", "--lang", lang, *options, "--", *(path.name for path in paths)),
			cwd=name,
			capture_output=True,
			timeout=TIMEOUTS[len(sources) == 1]
		)
		files: list[bytes] = [path.read_bytes() for path in paths]
	# プロセスの結果の返戻
	return Batch(result.returncode, files, result.stdout, result.stderr)

def split_messages(batch: Batch) -> list[list[str]]|None:
	"""通知の行を入力毎に振り分ける
	名前の無い観測の行は，直前の `[input]` が示す入力の物とする
	通知のバイト数 B・入力数 F に対して O(B + F)
	引数：
		batch: １回の起動の結果
	戻値：
		入力の順の通知の行（終了コードと全ての行を入力毎の通知で説明出来なければ `None`）
	"""
	# 名前に依る振分
	messages: list[list[str]] = [[] for _ in batch.files]
	has_failure: bool = False
	observed: int|None = None
	for line in batch.stderr.decode("UTF-8", errors="replace").removesuffix("\n").split("\n") if batch.stderr else []:
		if (match := NAME.match(line)) is None:
			if observed is None:
				# 帰せない行の在る事の返戻
				return None
			messages[observed].append(line)
		elif line.startswith("[input] "):
			observed = int(match[1])
		else:
			messages[int(match[1])].append(line[:match.start(1)] + "<stdin>" + line[match.end():])
			has_failure = has_failure or line.startswith("Error: ")
	# 失敗の通知と終了コードが揃う場合の返戻
	return messages if batch.status == int(has_failure) else None

def format_batch(binary: str, sources: Sequence[bytes], lang: str, options: Sequence[str]) -> list[Formatted]:
	"""言語と設定の同じ入力を１回の起動で整形し，入力毎の結果と通知を返す
	入力に帰せない異常な終了と時間切は，１入力ずつ整形し直して原因の入力の失敗とする
	入出力の総バイト数 B・実行時間 T に対して O(B + T)
	引数：
		binary: フォーマッターの実行ファイル
		sources: 入力のバイト列の並び
		lang: 入力の言語
		options: 行幅等の追加の実引数
	戻値：
		入力の順の整形結果と通知
	送出例外：
		OSError: 一時ファイルを読書き出来ないか，フォーマッターを起動出来ない場合
	"""
	# 纏めた整形と通知の振分
	try:
		batch: Batch = run_batch(binary, sources, lang, options)
		if (messages := split_messages(batch)) is not None:
			# 入力の順の結果の返戻
			return [Formatted(output, lines) for output, lines in zip(batch.files, messages)]
		problem: str = f"status {batch.status}: {batch.stderr.decode('UTF-8', errors='replace')}"
	except subprocess.TimeoutExpired as e:
		problem = f"timed out after {e.timeout:g}s"
	# 原因の入力の特定
	if len(sources) == 1:
		# 異常な終了を入力の失敗とした結果の返戻
		return [Formatted(sources[0], [f"Error: {problem}"])]
	# １入力ずつの結果の返戻
	return [result for source in sources for result in format_batch(binary, [source], lang, options)]
