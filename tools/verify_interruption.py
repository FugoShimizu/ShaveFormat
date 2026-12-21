#! /usr/bin/env python3
"""実バイナリーの標準入力の待機中に中断信号を送り，応答を検査する"""

import argparse

from contextlib import contextmanager, redirect_stderr, redirect_stdout

import ctypes
import errno
import io
import os
import pathlib
import select
import signal
import subprocess
import sys
import tempfile
import time

from typing import Callable, Iterator

@contextmanager
def child_process(
	command: list[str],
	is_shell: bool = False,
	has_input: bool = False,
	inherited_fds: tuple[int, ...] = (),
	environment: dict[str, str]|None = None
) -> Iterator[subprocess.Popen[bytes]]:
	"""検査専用の子を生成し，全終了経路で子とパイプを回収する
	引数：
		command: 起動するコマンド
		is_shell: 専用グループも回収するか
		has_input: 標準入力のパイプを作るか
		inherited_fds: 検査入口だけへ渡す同期用の記述子
		environment: 子へ渡す環境，`None` は呼出元の環境
	戻値：
		所有する子プロセスを１度渡すイテレーター
	送出例外：
		OSError: 起動・回収又は呼出元の入出力が失敗する場合
		subprocess.SubprocessError: 子の起動・回収又は呼出元の処理が失敗する場合
	"""
	# 検査用の子プロセスの起動
	process: subprocess.Popen[bytes] = subprocess.Popen(
		command,
		stdin=subprocess.PIPE if has_input else None,
		stdout=subprocess.PIPE,
		stderr=subprocess.PIPE,
		bufsize=0,
		start_new_session=is_shell,
		pass_fds=inherited_fds,
		env=environment,
		pipesize=8192 if sys.platform == "linux" else -1
	)
	try:
		yield process
	finally:
		try:
			if is_shell:
				try:
					os.killpg(process.pid, signal.SIGKILL)
				except ProcessLookupError:
					pass
			elif process.poll() is None:
				process.kill()
			process.wait()
		finally:
			for stream in process.stdin, process.stdout, process.stderr:
				if stream is not None:
					stream.close()

@contextmanager
def write_process(
	command: list[str],
	is_shell: bool,
	is_synchronized: bool
) -> Iterator[tuple[subprocess.Popen[bytes], int, int]]:
	"""検査の開始位置の公開通知と読込待機のパイプを，子と共に所有する
	O(1)
	引数：
		command: 起動するコマンド
		is_shell: 専用グループも回収するか
		is_synchronized: 検査入口の同期を使うか
	戻値：
		子・公開通知の読取記述子・読込待機の解除記述子，同期を使わない記述子は `-1`
	送出例外：
		OSError: パイプ又は子の準備・回収に失敗する場合
		subprocess.SubprocessError: 子の準備・回収に失敗する場合
	"""
	# 同期の有無に応じたパイプと子の生成
	if not is_synchronized:
		with child_process(command, is_shell) as process:
			yield process, -1, -1
		# 同期を使わない入口の終了
		return
	descriptors: list[int] = []
	try:
		notify, notify_child = os.pipe()
		descriptors.extend((notify, notify_child))
		gate_child, gate = os.pipe()
		descriptors.extend((gate_child, gate))
		environment: dict[str, str] = os.environ.copy()
		environment["SHAVEFMT_TEST_WRITE_GATE"] = str(gate_child)
		environment["SHAVEFMT_TEST_WRITE_NOTIFY"] = str(notify_child)
		with child_process(command, is_shell, inherited_fds=(gate_child, notify_child), environment=environment) as process:
			for descriptor in gate_child, notify_child:
				os.close(descriptor)
				descriptors.remove(descriptor)
			yield process, notify, gate
	finally:
		for descriptor in descriptors:
			os.close(descriptor)

def write_input(process: subprocess.Popen[bytes], data: bytes) -> None:
	"""入力を非ブロックで渡し，読まずに終わった子への書込は其の終了で打ち切る
	入力のバイト数 B に対して O(B)
	引数：
		process: 所有する子
		data: 渡すバイト列
	送出例外：
		OSError: パイプが無い又は読む前に子が読取側を閉じた等で書込が失敗する場合
	"""
	# 入力パイプの検査
	if process.stdin is None:
		raise OSError(errno.EIO, "missing input pipe")
	descriptor: int = process.stdin.fileno()
	os.set_blocking(descriptor, False)
	position: int = 0
	while position < len(data):
		# 読取側が読むか閉じる迄待ち，閉じた場合は書込の失敗で打ち切る
		select.select([], [descriptor], [])
		try:
			position += os.write(descriptor, data[position:position + 8192])
		except BlockingIOError:
			continue
	# 終了
	return

def read_diff(process: subprocess.Popen[bytes]) -> bytes:
	"""完了した最初の差分を非ブロックで読み，未終端の儘で終わった出力は其の終端で打ち切る
	差分のバイト数 B ≤ 64 KiB に対して O(B)
	引数：
		process: 所有する子
	戻値：
		最初の書換を含む標準出力の接頭辞
	送出例外：
		OSError: パイプ又は差分が無い場合
	"""
	# 差分の出力パイプの検査
	if process.stdout is None:
		raise OSError(errno.EIO, "missing output pipe")
	descriptor: int = process.stdout.fileno()
	os.set_blocking(descriptor, False)
	prefix: bytearray = bytearray()
	marker: bytes = b"-int  X;\n+int X;\n"
	while len(prefix) < 65536:
		# 出力か終端が届く迄待つ
		select.select([descriptor], [], [])
		try:
			part: bytes = os.read(descriptor, 65536 - len(prefix))
		except BlockingIOError:
			continue
		if not part:
			raise OSError(errno.EIO, "output ended before the complete diff")
		prefix.extend(part)
		if prefix.find(marker, max(0, len(prefix) - len(part) - len(marker) + 1)) > -1:
			# 完了した最初の差分の返戻
			return bytes(prefix)
	raise OSError(errno.EIO, "the first diff exceeded the test limit")

def is_signal_handled(binary: pathlib.Path, interrupted: int) -> bool:
	"""標準入力を閉じずに読ませた子へ信号を送り，既定の終了動作を照合する
	引数：
		binary: 標準入力の待機を検査する実バイナリーのパス
		interrupted: 子へ送る POSIX 信号
	戻値：
		パイプの容量を超える入力を子が読んだ後に送った信号で終了し，何も書かなかった場合は真，起動・実行の失敗は偽
	"""
	# 入力の終端を渡さない儘での信号の送信
	try:
		with child_process([str(binary), "--stdin", "--lang", "cpp"], has_input=True) as process:
			write_input(process, b"//" + b"x" * 0X40000 + b"\n")
			process.send_signal(interrupted)
			# 入力の終端が無いので，信号の他に子を終わらせる事象は無い
			output, errors = process.communicate()
			is_passed: bool = process.returncode == -interrupted and not output
			print(f"signal {interrupted}: code={process.returncode}")
			if not is_passed:
				print(f"unexpected completion: stdout={len(output)} bytes, stderr={errors!r}", file=sys.stderr)
	except (OSError, subprocess.SubprocessError) as e:
		print(f"FAIL signal {interrupted}: {e}", file=sys.stderr)
		# 準備又は中断の失敗の返戻
		return False
	# 信号応答の検査結果の返戻
	return is_passed

def is_diff_interrupted(binary: pathlib.Path) -> bool:
	"""後続の解析中に中断しても，完了済の差分が残る事を照合する
	引数：
		binary: 差分出力を検査する実バイナリーのパス
	戻値：
		最初の差分の受信後に送った `SIGTERM` で終了し，完了済の差分を保持した場合は真，実行の失敗は偽
	送出例外：
		OSError: 一時ファイルの作成又は削除が失敗する場合
	"""
	# 差分出力の検査用の入力の作成
	with tempfile.TemporaryDirectory(prefix="shavefmt-diff-signal-") as directory:
		root: pathlib.Path = pathlib.Path(directory).resolve()
		first: pathlib.Path = root / "a.cpp"
		second: pathlib.Path = root / "b.cpp"
		first.write_bytes(b"int  X;\n")
		second.write_text("".join(f"int V{index} = {index};\n" for index in range(20000)), encoding="utf-8")
		try:
			with child_process([str(binary), "--diff", "--no-lint", str(first), str(second)]) as process:
				prefix: bytes = read_diff(process)
				process.send_signal(signal.SIGTERM)
				output: bytes = prefix + process.communicate()[0]
				is_passed: bool = (
					process.returncode == -signal.SIGTERM and b"--- a/" in output and b"a.cpp\n" in output and b"-int  X;\n+int X;\n" in output
				)
				print(f"diff before SIGTERM: retained={is_passed}, code={process.returncode}")
		except (OSError, subprocess.SubprocessError) as e:
			print(f"FAIL diff preparation or interruption: {e}", file=sys.stderr)
			# 準備又は中断の失敗の返戻
			return False
	# 完了済の差分の保持の検査結果の返戻
	return is_passed

def is_write_interrupted(binary: pathlib.Path, interrupted: int, is_shell: bool = False, is_synchronized: bool = False) -> bool:
	"""公開済の書戻と後始末を保ち，中断の理由・要約・信号及び呼出元の終了を照合する
	原文の総長 B と処理時間 T に対し O(B + T)
	引数：
		binary: 検査する実バイナリー
		interrupted: 子又は子の専用グループへ送る信号
		is_shell: bash の後続のコマンドが実行されない事も検査するか
		is_synchronized: 検査の開始位置で残りの読込を信号の送信迄待機させるか
	戻値：
		全ての保持・通知・終了の条件を満たせば真，起動・実行・回収の失敗は偽
	送出例外：
		OSError: 検査対象の作成又は一時ディレクトリーの削除に失敗する場合
	"""
	# 書戻の検査用の入力の作成
	with tempfile.TemporaryDirectory(prefix="shavefmt-write-signal-") as directory:
		root: pathlib.Path = pathlib.Path(directory).resolve()
		first: pathlib.Path = root / "a.cpp"
		# 原文の大きさで最初に割り当てられ，構文は小さい１件を用意する（１スレッドでも公開を先に確認する）
		first.write_bytes(b"int  X;\n" + b" " * 0X100000)
		original: bytes = "".join(f"int V{index} = {index};\n" for index in range(30000)).encode()
		others: list[pathlib.Path] = [root / f"b{index}.cpp" for index in range(3)]
		for path in others:
			path.write_bytes(original)
		command: list[str] = [str(binary), "-w", "--no-lint", str(root)]
		if is_shell:
			command = ["bash", "-c", "\"$1\" -w --no-lint \"$2\"; printf \"continued\\n\" > \"$2/continued\"", "_", str(binary), str(root)]
		deadline: float = time.monotonic() + 10
		try:
			with write_process(command, is_shell, is_synchronized) as (process, notify, gate):
				# 送信時刻を固定せず，１件の公開を確認してから解析中の残りを中断する
				if not is_synchronized:
					while process.poll() is None and first.read_bytes() != b"int X;\n" and time.monotonic() < deadline:
						time.sleep(0.005)
				elif not select.select([notify], [], [], max(0, deadline - time.monotonic()))[0] or os.read(notify, 1) != b"p":
					raise OSError(errno.EIO, "publication notification was not received")
				is_published: bool = first.read_bytes() == b"int X;\n"
				started: float = time.monotonic()
				if process.poll() is None:
					if is_shell:
						# 新しいセッションに作った此の検査のグループだけへ，端末と同じ `SIGINT` を送る
						os.killpg(process.pid, interrupted)
					else:
						process.send_signal(interrupted)
					if is_synchronized:
						os.write(gate, b"p" * len(others))
				output, errors = process.communicate()
				# 文型は既存の未完了・原文保持の物を使い，理由は処理系の中断理由から独立して定める
				reason: bytes = os.strerror(errno.ECANCELED).encode()
				expected_errors: bytes = b"".join(
					b"Error: formatting could not be completed (" + reason + b"), left unchanged: " + str(path).encode() + b"\n" for path in others
				)
				expected_summary: bytes = b"Done. 1 formatted, 0 partial, 0 unchanged, 0 skipped, 3 file(s) could not be processed.\n"
				is_kept: bool = first.read_bytes() == b"int X;\n" and all(path.read_bytes() == original for path in others)
				is_clean: bool = not list(root.glob(".shavefmt-*"))
				is_stopped: bool = not (root / "continued").exists()
				is_passed: bool = (
					is_published and process.returncode == -interrupted and is_kept and is_clean and is_stopped and
					output == b"Formatted: " + str(first).encode() + b"\n" + expected_summary and errors == expected_errors
				)
				print(
					f"write signal {interrupted}: shell={is_shell}, passed={is_passed}, kept={is_kept}, clean={is_clean}, stopped={is_stopped}, "
					f"code={process.returncode}"
				)
				if not is_passed:
					print(f"unexpected write completion: stdout={output!r}, stderr={errors!r}", file=sys.stderr)
		except (OSError, subprocess.SubprocessError) as e:
			print(f"FAIL write preparation or interruption: {e}", file=sys.stderr)
			# 準備又は中断の失敗の返戻
			return False
	# 書戻と中断の契約を照合した返戻
	return is_passed

def self_check() -> list[str]:
	"""読まない入力・未終端の差分・例外の後始末と正常な準備を実際の子で照合する
	経過時間でなく，子の終了・出力の終端・信号の受信の事象で判定する
	戻値：
		打切の理由・終了状態・パイプの回収と違う条件
	送出例外：
		OSError: 一時実行ファイルを作成又は削除出来ない場合
	"""
	# 異常な子の後始末の自己検査
	found: list[str] = []
	with tempfile.TemporaryDirectory(prefix="shavefmt-interruption-check-") as directory:
		# 異常な子は進まずに終わり，正常な子は信号を受ける迄終わらない（期待する打切の理由は手で定めた）
		for name, code, is_diff, reason in (
			("no_read", "pass", False, "Broken pipe"),
			("partial_diff", "import sys;sys.stdout.write('-');sys.stdout.flush()", True, "output ended before the complete diff"),
			("read_input", "import os\nwhile os.read(0,8192): pass", False, ""),
			(
				"complete_diff",
				"import signal,sys;sys.stdout.write('--- a/a.cpp\\n+++ b/a.cpp\\n-int  X;\\n+int X;\\n');sys.stdout.flush();signal.pause()",
				True,
				""
			)
		):
			binary: pathlib.Path = pathlib.Path(directory) / name
			binary.write_text("#!" + sys.executable + "\n" + code + "\n", encoding="utf-8")
			binary.chmod(0O700)
			diagnostics: io.StringIO = io.StringIO()
			with redirect_stdout(diagnostics), redirect_stderr(diagnostics):
				is_complete: bool = is_diff_interrupted(binary) if is_diff else is_signal_handled(binary, signal.SIGTERM)
			if is_complete == bool(reason) or reason not in diagnostics.getvalue():
				found.append(f"打切の理由又は正常な経路が違う：{name}")
	failure: OSError = BrokenPipeError(errno.EPIPE, "injected pipe failure")
	try:
		with child_process([sys.executable, "-c", "import time;time.sleep(5)"], has_input=True) as process:
			raise failure
	except (OSError, subprocess.SubprocessError):
		pass
	if (
		process.poll() is None or
		any(stream is not None and not stream.closed for stream in (process.stdin, process.stdout, process.stderr))
	):
		found.append(f"例外後に子又はパイプを残した：{type(failure).__name__}")
	# 有限な準備と後始末の照合結果の返戻
	return found

def is_ignored_write_kept(binary: pathlib.Path, interrupted: int) -> bool:
	"""背景ジョブと同じ無視を継承した書戻が，信号を受けても完了する事を照合する
	原文の総長 B と処理時間 T に対し O(B + T)
	引数：
		binary: 検査する実バイナリー
		interrupted: 起動時に無視し，公開後に送る信号
	戻値：
		信号を実際に送り，両対象の書戻と要約が完了すれば真
	送出例外：
		OSError: 検査対象の操作・子の起動・信号送信に失敗する場合
	"""
	# 継承する信号の無視の設定
	def prepare() -> None:
		"""此の検査の子だけに，背景ジョブと同じ信号の無視を継承させる"""
		# 信号の無視を継承する書戻の入力の準備
		signal.signal(interrupted, signal.SIG_IGN)
		# 終了
		return
	with tempfile.TemporaryDirectory(prefix="shavefmt-ignored-signal-") as directory:
		root: pathlib.Path = pathlib.Path(directory).resolve()
		first: pathlib.Path = root / "a.cpp"
		second: pathlib.Path = root / "b.cpp"
		first.write_bytes(b"int  X;\n" + b" " * 0X100000)
		original: bytes = "".join(f"int  V{index} = {index};\n" for index in range(30000)).encode()
		second.write_bytes(original)
		with subprocess.Popen(
			[str(binary), "-w", "--no-lint", str(root)],
			stdout=subprocess.PIPE,
			stderr=subprocess.PIPE,
			preexec_fn=prepare
		) as process:
			# 処理器の登録後である事を，１件の公開を確認してから照合する
			while process.poll() is None and first.read_bytes() != b"int X;\n":
				time.sleep(0.005)
			is_sent: bool = process.poll() is None and first.read_bytes() == b"int X;\n"
			if is_sent:
				process.send_signal(interrupted)
			output, errors = process.communicate()
			expected: bytes = (
				b"Formatted: " + str(first).encode() + b"\nFormatted: " + str(second).encode() +
				b"\nDone. 2 formatted, 0 partial, 0 unchanged, 0 skipped.\n"
			)
			is_passed: bool = (
				is_sent and not process.returncode and output == expected and not errors and first.read_bytes() == b"int X;\n" and
				second.read_bytes() != original and not list(root.glob(".shavefmt-*"))
			)
			print(f"ignored write signal {interrupted}: sent={is_sent}, passed={is_passed}, code={process.returncode}")
			if not is_passed:
				print(f"unexpected ignored completion: stdout={output!r}, stderr={errors!r}", file=sys.stderr)
	# 継承した無視と公開・後始末・要約の検査結果の返戻
	return is_passed

def console_cancel_result(binary: pathlib.Path) -> tuple[int, int]:
	"""此のプロセスのコンソールを共有する子に標準入力を読ませ，コンソールの Ctrl+C を生成する（Windows の新しいコンソールの中で動かす）
	入力のバイト数 B と処理時間 T に対し O(B + T)
	引数：
		binary: 標準入力の待機を検査する実バイナリーのパス
	戻値：
		子の終了コード（制限時間内に終わらなければ -1）と標準出力のバイト数
	送出例外：
		OSError: Ctrl+C の処理の設定・子の起動・パイプの入出力又は Ctrl+C の生成が失敗する場合
		subprocess.SubprocessError: 子の起動又は回収が失敗する場合
	"""
	# 継承した Ctrl+C の無視を解いて子へ継承させ，此のプロセスだけは Ctrl+C を処理済として続ける
	kernel32: ctypes.WinDLL = ctypes.WinDLL("kernel32", use_last_error=True)
	handler: Callable[[int], int] = ctypes.WINFUNCTYPE(ctypes.c_int, ctypes.c_uint)(lambda event: 1)
	if not kernel32.SetConsoleCtrlHandler(None, False) or not kernel32.SetConsoleCtrlHandler(handler, True):
		raise ctypes.WinError(ctypes.get_last_error())
	with child_process([str(binary), "--stdin", "--lang", "cpp"], has_input=True) as process:
		if process.stdin is None or process.stdout is None:
			raise OSError(errno.EIO, "missing pipe")
		# パイプの容量を超える入力を書き終えた時，子は中断の登録を終えて標準入力を読んで居る
		data: memoryview = memoryview(b"//" + b"x" * 0X40000 + b"\n")
		while data:
			data = data[process.stdin.write(data):]
		# 此のコンソールの全プロセスへの `CTRL_C_EVENT` (0) の生成
		if not kernel32.GenerateConsoleCtrlEvent(0, 0):
			raise ctypes.WinError(ctypes.get_last_error())
		# 入力の終端が無いので，Ctrl+C の他に子を終わらせる事象は無い
		try:
			code: int = process.wait(timeout=30)
		except subprocess.TimeoutExpired:
			code = -1
		output: bytes = process.stdout.read() if code > -1 else b""
	# 終了コードと出力の長さの返戻
	return code, len(output)

def is_console_cancel_handled(binary: pathlib.Path) -> bool:
	"""新しいコンソールの中で標準入力を読む子へ Ctrl+C を送り，取消の終了コード１を照合する (Windows)
	`CTRL_C_EVENT` はプロセスグループへ限れずコンソールの全プロセスへ届く為，検査を新しいコンソールの中の補助プロセスで行う
	入力のバイト数 B と処理時間 T に対し O(B + T)
	引数：
		binary: 標準入力の待機を検査する実バイナリーのパス
	戻値：
		Ctrl+C で子が終了コード１で終わり，何も書かなかった場合は真，準備・実行の失敗は偽
	"""
	# 窓を表示しない新しいコンソールでの補助プロセスの実行
	try:
		completed: subprocess.CompletedProcess[bytes] = subprocess.run(
			[sys.executable, str(pathlib.Path(__file__).resolve()), "--console-child", str(binary)],
			stdin=subprocess.DEVNULL,
			capture_output=True,
			timeout=60,
			creationflags=subprocess.CREATE_NEW_CONSOLE,
			startupinfo=subprocess.STARTUPINFO(dwFlags=subprocess.STARTF_USESHOWWINDOW, wShowWindow=subprocess.SW_HIDE)
		)
	except (OSError, subprocess.SubprocessError) as e:
		print(f"FAIL console cancel preparation: {e}", file=sys.stderr)
		# 準備又は実行の失敗の返戻
		return False
	result: list[str] = completed.stdout.decode(errors="replace").split()
	is_passed: bool = not completed.returncode and result == ["1", "0"]
	print(f"console Ctrl+C: code={result[0] if result else None}")
	if not is_passed:
		print(f"unexpected console cancel: stdout={completed.stdout!r}, stderr={completed.stderr!r}", file=sys.stderr)
	# 取消の終了コードの検査結果の返戻
	return is_passed

def main() -> int:
	"""読取専用と書戻の入口を，`SIGINT` と `SIGTERM` の双方で検査する
	戻値：
		全検査が合格した場合は０，不合格が在る場合は１
	Windows は POSIX 信号の対象外で，コンソールの Ctrl+C に依る読取専用の入口の取消だけを検査する
	送出例外：
		SystemExit: 必須の `--binary` が無い等，引数が不正な場合
		OSError: 一時ファイルの操作・子の起動・パイプの入出力・信号送信が失敗する場合
	"""
	# 検査対象の引数の読取
	parser: argparse.ArgumentParser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--binary", type=pathlib.Path)
	parser.add_argument("--write-binary", type=pathlib.Path)
	parser.add_argument("--self-check", action="store_true")
	parser.add_argument("--console-child", type=pathlib.Path)
	args: argparse.Namespace = parser.parse_args()
	if args.console_child is not None:
		code, length = console_cancel_result(args.console_child)
		print(code, length)
		# 新しいコンソールの中の補助プロセスの終了
		return 0
	if args.binary is None and not args.self_check:
		parser.error("--binary is required")
	if sys.platform == "win32":
		# POSIX 信号の対象でない環境のコンソールの取消の検査結果の返戻
		return 0 if args.self_check or is_console_cancel_handled(args.binary.resolve()) else 1
	problems: list[str] = self_check()
	for problem in problems:
		print(f"FAIL interruption self check: {problem}", file=sys.stderr)
	if args.self_check or problems:
		# 自己検査の終了値の返戻
		return bool(problems)
	binary: pathlib.Path = args.binary.resolve()
	write_binary: pathlib.Path = args.write_binary.resolve() if args.write_binary is not None else binary
	is_passed: bool = True
	for interrupted in signal.SIGINT, signal.SIGTERM:
		if not is_signal_handled(binary, interrupted):
			is_passed = False
	if not is_diff_interrupted(binary):
		is_passed = False
	for interrupted in signal.SIGINT, signal.SIGTERM:
		if not is_write_interrupted(write_binary, interrupted, is_synchronized=args.write_binary is not None):
			is_passed = False
	if not is_write_interrupted(write_binary, signal.SIGINT, True, args.write_binary is not None):
		is_passed = False
	for interrupted in signal.SIGINT, signal.SIGTERM:
		if not is_ignored_write_kept(binary, interrupted):
			is_passed = False
	# 全信号の検査結果の返戻
	return 0 if is_passed else 1

if __name__ == "__main__":
	sys.exit(main())
