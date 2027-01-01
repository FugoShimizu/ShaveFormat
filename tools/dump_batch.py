#! /usr/bin/env python3
"""構文木を続けて求める，検査のツールの共通の処理
構文木の照合の時間の殆どが１入力毎の `dumpast` の起動で占められる為，出力の形の同じ要求を１つのプロセスへ続けて渡す
"""

from __future__ import annotations

import os
import subprocess
import threading

from pathlib import Path

TIMEOUT: int = 120 # １つの要求の応答の上限の秒数
# スレッド毎の，起動したプロセスの番号，プログラムと出力の形から続けて要求を受ける `dumpast` への対応
LOCAL: threading.local = threading.local()

def ask_server(command: tuple[str, ...], source: bytes, ext: str) -> bytes|None:
	"""続けて要求を受ける `dumpast` から，完全な構文木の出力を得る
	入出力のバイト数 B・パーサーの実行時間 T に対して O(B + T)
	引数：
		command: プログラムのパスと出力の形の実引数
		source: 解析するソース
		ext: 入力言語の拡張子
	戻値：
		`dumpast` の標準出力（完全な応答を得れなければ `None`）
	送出例外：
		OSError: 子プロセスの起動が失敗する場合
	"""
	# 分岐元のプロセスの `dumpast` は共有しない
	if getattr(LOCAL, "owner", None) != os.getpid():
		LOCAL.owner, LOCAL.servers = os.getpid(), {}
	if command not in LOCAL.servers:
		LOCAL.servers[
			command
		] = subprocess.Popen([*command, "--serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
	server: subprocess.Popen[bytes] = LOCAL.servers[command]
	# 応答の上限の時間で止める要求と，終わりの行迄の応答の読取
	timer: threading.Timer = threading.Timer(TIMEOUT, server.kill)
	timer.start()
	lines: list[bytes] = []
	line: bytes = b""
	try:
		server.stdin.write(f"{ext} {len(source)}\n".encode() + source)
		server.stdin.flush()
		for line in server.stdout:
			if line in (b"=\n", b"!\n"):
				break
			lines.append(line)
	except BrokenPipeError:
		line = b""
	finally:
		timer.cancel()
	if line == b"=\n":
		# 完全な応答の返戻
		return b"".join(lines)
	# 失敗した `dumpast` の後始末
	del LOCAL.servers[command]
	server.kill()
	server.communicate()
	# 応答を得れない事の返戻
	return None

def dump_source(binary: str|Path, options: tuple[str, ...], source: str, ext: str) -> str:
	"""ソースの構文木を，指定した形で得る
	応答を得れない入力は，単独の起動で失敗の内容を確かめる
	入出力のバイト数 B・パーサーの実行時間 T に対して O(B + T)
	引数：
		binary: `dumpast` のパス
		options: 出力の形の実引数（`--spans`・`--sexp`，罫線の木なら空）
		source: 解析するソース（UTF-8 でないバイトはサロゲートのコードポイントで表す）
		ext: 入力言語の拡張子
	戻値：
		`dumpast` の標準出力
	送出例外：
		OSError: 子プロセスの起動が失敗する場合
		RuntimeError: `dumpast` が失敗した場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
	"""
	# 続けて要求を受けるプロセス，又は単独の起動からの構文木の取得
	content: bytes = source.encode("UTF-8", "surrogateescape")
	if (dump := ask_server((str(binary), *options), content, ext)) is None:
		completed: subprocess.CompletedProcess[bytes] = (
			subprocess.run([str(binary), *options, "-", ext], input=content, capture_output=True, timeout=TIMEOUT)
		)
		if completed.returncode:
			raise RuntimeError(f"dumpast failed ext={ext}: {completed.stderr.decode('UTF-8', 'replace').strip()}")
		dump = completed.stdout
	# 構文木の文字列の返戻
	return dump.decode("UTF-8", "surrogateescape")
