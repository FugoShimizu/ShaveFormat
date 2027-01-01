#! /usr/bin/env python3
# 各配布環境で全言語の起動・再整形・原文保持を確認する
from __future__ import annotations

from format_batch import format_batch, Formatted
from tree_work import evaluate, Work

import ast
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading

from functools import lru_cache
from pathlib import Path
from typing import Any
from collections.abc import Sequence

if os.name == "posix":
	import resource
	import signal

# 検査のパスと実行設定
ROOT: Path = Path(__file__).resolve().parent.parent
COMMAND_TIMEOUT: int = 120 # 子プロセスを待つ上限の秒数

def run_process(*args: Any, timeout: float = COMMAND_TIMEOUT, **keyword_args: Any) -> subprocess.CompletedProcess[Any]:
	"""時間上限付で子プロセスを実行する
	子プロセスの実行時間 T に対して O(T)
	引数：
		args: `subprocess.run` へ渡す位置引数
		timeout: 子プロセスを待つ上限の秒数
		keyword_args: `subprocess.run` へ渡す名前付引数
	戻値：
		子プロセスの実行結果
	送出例外：
		subprocess.TimeoutExpired: 待機の上限時間を超えた場合
		subprocess.CalledProcessError: `check` を有効にし，子プロセスが失敗した場合
		OSError: 子プロセスを起動出来ない場合
	"""
	# 実行結果の返戻
	return subprocess.run(*args, timeout=timeout, **keyword_args)

def require(cond: object, msg: object = None) -> None:
	"""検査条件を確認する
	引数：
		cond: 成功条件
		msg: 失敗時の内容
	送出例外：
		AssertionError: 条件を満たさない場合
	"""
	# 検査条件の照合
	if not cond:
		raise AssertionError(msg)
	# 終了
	return

def format_sources(binary: Path, lang: str, options: tuple[str, ...], sources: Sequence[bytes]) -> list[Formatted]:
	"""言語と設定の同じ入力を１回の起動で整形し，見送・失敗の無い結果を返す
	入出力のバイト数 B・フォーマッターの実行時間 T に対して O(B+T)
	引数：
		binary: フォーマッターの実行ファイル
		lang: 入力の言語
		options: 行幅等の追加の実引数
		sources: 入力の並び
	戻値：
		入力の順の整形結果と通知
	送出例外：
		AssertionError: 見送又は失敗が在る場合
		OSError: 一時ファイルを読書き出来ないか，フォーマッターを起動出来ない場合
	"""
	# 纏めた整形と見送・失敗の確認
	results: list[Formatted] = format_batch(str(binary), sources, lang, options)
	for source, result in zip(sources, results):
		require(not any(line.startswith(("Error: ", "[skip]")) for line in result.messages), (lang, options, source, result.messages))
	# 整形結果の返戻
	return results

def core_outputs(binary: Path, lang: str, options: tuple[str, ...], sources: Sequence[bytes]) -> list[bytes]:
	"""整形した時の中核の出力（コメントを置かないテキスト）を返す
	入出力のバイト数 B・フォーマッターの実行時間 T に対して O(B+T)
	引数：
		binary: フォーマッターの実行ファイル（同じディレクトリーの観測用の実行ファイルを使う）
		lang: 入力の言語
		options: 行幅等の追加の実引数
		sources: 整形する原文（コードを含む物）の並び
	戻値：
		入力の順の中核の出力のテキスト
	送出例外：
		ValueError: 観測の行が１６進のテキストでない場合
		AssertionError: 中核の出力を観測出来ない場合
		OSError: 一時ファイルを読書き出来ないか，フォーマッターを起動出来ない場合
	"""
	# 整形時の中核出力の観測
	outputs: list[bytes] = []
	for (
		source,
		result
	) in zip(sources, format_sources(binary.with_name("shavefmt_observed" + binary.suffix), lang, options, sources)):
		lines: list[bytes] = [
			bytes.fromhex(line.removeprefix("[layout] ")) + b"\n" for line in result.messages if line.startswith("[layout] ")
		]
		# 空の観測同士の一致で比較を通さない為の観測の有無の確認
		require(lines, (lang, source, "core output was not observed", result.messages))
		outputs.append(b"".join(lines))
	# 中核の出力の返戻
	return outputs

# 渡したスクリプトの並びを，１つずつ新しい実行環境で実行し，標準出力の並びを返す Node.js のプログラム（構文エラー・例外は `null`）
SCRIPT_RUNNER: str = r"""
const { Console } = require("console"), { readFileSync } = require("fs"), { Writable } = require("stream"), vm = require("vm");
let output = "";
process.on("unhandledRejection", () => { output = null; });
(async () => {
	const outputs = [];
	for(const source of JSON.parse(readFileSync(0, "UTF-8"))) {
		output = "";
		const stream = new Writable({ write(chunk, encoding, done) { output += chunk; done(); } });
		try {
			new vm.Script(source).runInContext(vm.createContext({ console: new Console(stream) }), { timeout: 10000 });
			await new Promise(setImmediate);
		} catch {
			output = null;
		}
		outputs.push(output);
	}
	process.stdout.write(JSON.stringify(outputs));
})();
"""

def script_outputs(sources: Sequence[str]) -> list[str|None]:
	"""JavaScript のスクリプトを，互いに独立した実行環境で実行した標準出力を返す
	実行時間の和 T に対して O(T)
	引数：
		sources: 実行するスクリプトの並び
	戻値：
		入力の順の標準出力（構文エラー又は例外で終わる物は `None`）
	送出例外：
		subprocess.CalledProcessError: 実行のプログラムが失敗した場合
		subprocess.TimeoutExpired: 実行の時間上限を超えた場合
		OSError: Node.js を起動出来ない場合
	"""
	# 言語・行幅の違う整形結果の多くは同じテキストに為る為，異なる物だけの実行
	unique: list[str] = list(dict.fromkeys(sources))
	outputs: dict[str, str|None] = dict(
		zip(
			unique,
			json.loads(
				run_process(["node", "-e", SCRIPT_RUNNER], input=json.dumps(unique).encode(), capture_output=True, check=True).stdout
			)
		)
	)
	# 入力の順の標準出力の返戻
	return [outputs[source] for source in sources]

@lru_cache(maxsize=None) # 言語・行幅の違う整形結果の多くは同じテキストに為る
def module_output(source: str) -> bytes:
	"""JavaScript のモジュールを独立した Node.js のプロセスで実行した標準出力を返す
	実行時間 T に対して O(T)
	引数：
		source: 実行するモジュール
	戻値：
		標準出力
	送出例外：
		subprocess.CalledProcessError: 実行が失敗した場合
		subprocess.TimeoutExpired: 実行の時間上限を超えた場合
		OSError: Node.js を起動出来ない場合
	"""
	# 標準出力の返戻
	return run_process(["node", "--input-type=module", "-e", source], capture_output=True, check=True).stdout

def command_output(*args: Any, timeout: float = COMMAND_TIMEOUT, **keyword_args: Any) -> bytes|str:
	"""時間上限付で子プロセスの標準出力を得る
	子プロセスの実行時間 T に対して O(T)
	引数：
		args: `subprocess.check_output` へ渡す位置引数
		timeout: 子プロセスを待つ上限の秒数
		keyword_args: `subprocess.check_output` へ渡す名前付引数
	戻値：
		子プロセスの標準出力（`text` 等の指定に依り `bytes` 又は `str`）
	送出例外：
		subprocess.TimeoutExpired: 待機の上限時間を超えた場合
		subprocess.CalledProcessError: 子プロセスが失敗した場合
		OSError: 子プロセスを起動出来ない場合
	"""
	# 標準出力の返戻
	return subprocess.check_output(*args, timeout=timeout, **keyword_args)

def look_up_until(paths: list[Path], stop: threading.Event) -> None:
	"""停止を指示される迄，パスの名前解決を繰り返す（外部の処理が別名の片方を引き続ける状態を作る）
	繰返の回数 R とパスの数 N に対して O(RN)
	引数：
		paths: 名前解決を繰り返すパス
		stop: 繰返を止める指示
	送出例外：
		OSError: パスの状態を取得出来ない場合
	"""
	# 停止の指示迄の名前解決の繰返
	while not stop.is_set():
		for path in paths:
			os.lstat(path)
	# 終了
	return

def python_tree(src: str|bytes) -> str:
	"""Python の構文木のテキストを返す（関数の末尾に補う値の無い `return` は処理を変えない為に除いて比べる）
	原文の文字数 L・構文木のノード数 N に対して O(L+N)
	引数：
		src: 原文
	戻値：
		構文木のテキスト
	送出例外：
		SyntaxError: 解析する入力が対象の言語バージョンの有効な構文でない場合
	"""
	# 構文木の生成と末尾の空返戻の除去
	tree: ast.Module = ast.parse(src)
	for node in ast.walk(tree):
		if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)) and len(node.body) > 1:
			if isinstance(node.body[-1], ast.Return) and node.body[-1].value is None:
				node.body.pop()
	# フィールド名と子の数を保持した先行順の指紋
	pending: list[object] = [tree]
	parts: list[tuple[object, ...]] = []
	while pending:
		if isinstance(item := pending.pop(), ast.AST):
			fields: list[tuple[str, object]] = list(ast.iter_fields(item))
			parts.append(("node", type(item).__name__, tuple(name for name, _ in fields)))
			pending.extend(value for _, value in reversed(fields))
		elif isinstance(item, list):
			parts.append(("list", len(item)))
			pending.extend(reversed(item))
		else:
			parts.append(("value", type(item).__name__, item))
	# 深さに依らず比較出来る構文木の指紋の返戻
	return repr(parts)

def verify_python_wrapping(binary: Path) -> None:
	"""Python の折返でアノテーションの評価値と型引数を保持する事を検査する
	テストケース数 F・フォーマッターの最大実行時間 T に対して O(FT)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 呼出先の検査で期待した契約との不一致を検出した場合
		OSError: 参照するファイルの読み書き又は子プロセスの起動が失敗する場合
		subprocess.CalledProcessError: 呼び出した子プロセスが非零の終了値を返す場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
		ValueError: 読み込んだ値が呼出先の受け入れる形式でない場合
	"""
	# 型注釈の構文を持つ入力の準備
	annotation: str = " + ".join(f"value_{i}" for i in range(24))
	future_annotation: str = f"from __future__ import annotations\nx: {annotation}\n"
	generic_tuple: str = (
		"class Meta(type):\n"
		"    def __getitem__(cls, item):\n"
		"        return item\n"
		"class Receiver(metaclass=Meta): pass\n"
		"x: Receiver[int,]\n"
		"print(type(__annotations__[\"x\"]).__name__)\n"
	)
	outputs: dict[tuple[str, str], bytes] = {}
	for src in future_annotation, generic_tuple:
		width: str = "20"
		command: list[str] = [str(binary), "--stdin", "--lang", "python", "--chars", width, "--no-lint", "--fail-on-skip"]
		outputs[src, width] = run_process(command, input=src.encode(), capture_output=True, check=True).stdout
	# アノテーションの評価値と型引数の保持確認
	width: str = "20"
	future_observer: bytes = b"\nprint(__annotations__)\n"
	require(
		run_process([sys.executable, "-I", "-"], input=future_annotation.encode() + future_observer, capture_output=True, check=True)
		.stdout == run_process(
			[sys.executable, "-I", "-"],
			input=outputs[future_annotation, width] + future_observer,
			capture_output=True,
			check=True
		).stdout,
		(width, "deferred annotation changed")
	)
	require(
		run_process([sys.executable, "-I", "-"], input=generic_tuple.encode(), capture_output=True, check=True).stdout ==
		run_process([sys.executable, "-I", "-"], input=outputs[generic_tuple, width], capture_output=True, check=True).stdout,
		(width, "annotation tuple argument changed")
	)
	print("Python wrapping: 2 cases, native annotation values OK")
	# 終了
	return

def verify_python_annotations(binary: Path) -> None:
	"""型注釈と実体型を区別して括弧を保持する事を検査する
	テストケース数 F・フォーマッターと解釈器の最大実行時間 T に対して O(FT)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 呼出先の検査で期待した契約との不一致を検出した場合
		OSError: 参照するファイルの読み書き又は子プロセスの起動が失敗する場合
		subprocess.CalledProcessError: 呼び出した子プロセスが非零の終了値を返す場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
		ValueError: 読み込んだ値が呼出先の受け入れる形式でない場合
	"""
	# 型注釈と実体型のテストケースの構築
	cases: list[tuple[str, str]] = [
		("value: bool = 1\n", "int 1 False False\n"),
		("value: bool = 0\n", "int 0 False False\n"),
		("value: bool = True\n", "bool True True False\n"),
		("value: bool = False\n", "bool False False True\n"),
		("value: \"bool\" = 1\n", "int 1 False False\n"),
		("from __future__ import annotations\nvalue: bool = 0\n", "int 0 False False\n"),
		("bool = int\nvalue: bool = True\n", "bool True True False\n"),
		("def f(value: bool = 1) -> bool:\n    return value\nvalue = f()\n", "int 1 False False\n"),
		("def f():\n    value: bool = 0\n    return value\nvalue = f()\n", "int 0 False False\n"),
		("class C:\n    item: bool = 1\nvalue = C.item\n", "int 1 False False\n"),
		("class C:\n    ((item)): bool = 1\nvalue = C.__annotations__\n", "dict {} False False\n"),
		("(value): bool = 1\n", "int 1 False False\n"),
		("value: list[bool] = [1, 0, True, False]\n", "list [1, 0, True, False] False False\n"),
		("value: tuple[bool, ...] = (1, 0, True, False)\n", "tuple (1, 0, True, False) False False\n")
	]
	observer: str = "\nprint(type(value).__name__, str(value), value is True, value is False)\n"
	# 原文と整形結果の実行結果の照合
	observed: dict[bytes, str] = {}
	for idx, (src, expected) in enumerate(cases):
		outputs: list[bytes] = [src.encode()]
		width: str = "20"
		command: list[str] = [str(binary), "--stdin", "--lang", "python", "--chars", width, "--no-lint", "--fail-on-skip"]
		first: bytes = run_process(command, input=src.encode(), capture_output=True, check=True).stdout
		outputs.append(first)
		for output in outputs:
			if output not in observed:
				completed: subprocess.CompletedProcess[bytes] = (
					run_process([sys.executable, "-I", "-"], input=output + observer.encode(), capture_output=True, check=True, timeout=10)
				)
				observed[output] = completed.stdout.decode().replace("\r\n", "\n")
			require(observed[output] == expected, (idx, "Python value or type changed", observed[output], expected))
	print(f"Python annotations: {len(cases)} cases, narrow wrapping, native values and types OK")
	# 終了
	return

def verify_postfix_chains(binary: Path) -> None:
	"""後置連鎖の括弧の正規化が，言語と受手の形に依らず見送らずに名前と操作の順を保つ事を検査する
	言語・構文の組数 F・最大ノード数 N・実行時間 T に対し O(F(N+T))
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 見送・出力の不一致が在る場合
		subprocess.CalledProcessError: フォーマッターが失敗した場合
		subprocess.TimeoutExpired: 時間上限を超えた場合
		OSError: 実行ファイルを起動出来ない場合
	"""
	# 言語毎の式のラッパーの準備
	wrappers: tuple[tuple[str, str, str], ...] = (
		("c", "void f(){r=", ";}\n"),
		("cpp", "void f(){r=", ";}\n"),
		("csharp", "class C{void F(){r=", ";}}\n"),
		("java", "class C{void f(){r=", ";}}\n"),
		("go", "package p\nfunc f(){r=", "}\n"),
		("rust", "fn f(){r=", ";}\n"),
		("kotlin", "fun f(){r=", "}\n"),
		("swift", "func f(){r=", "}\n"),
		("php", "<?php $r=", ";\n"),
		("javascript", "r=", ";\n"),
		("javascriptreact", "r=", ";\n"),
		("typescript", "r=", ";\n"),
		("typescriptreact", "r=", ";\n"),
		("ruby", "r=", "\n"),
		("python", "r=", "\n")
	)
	for lang, head, tail in wrappers:
		member: str = "->b" if lang == "php" else ".b"
		call: str = ".call()" if lang == "ruby" else ".apply()" if lang == "java" else "()"
		shapes: list[str] = [member, "[0]", call + member, member + "()"]
		if lang in ("javascript", "javascriptreact", "typescript", "typescriptreact"):
			shapes += ["?.b", "!.b"] if lang in ("typescript", "typescriptreact") else ["?.b"]
		contexts: list[tuple[str, str]] = [(head, tail)]
		if lang in ("javascript", "javascriptreact", "typescript", "typescriptreact"):
			contexts.append((head + "new (", ")()" + tail))
		name: str = "$a" if lang == "php" else "a"
		cases: list[tuple[str, str, int]] = [
			(begin + "(" * count + name + (")" + suffix) * count + end, suffix, count) for begin, end in contexts for suffix in
			sorted(shapes) for count in (128, 256, 512)
		]
		results: list[Formatted] = format_sources(binary, lang, ("--chars", "0", "--no-lint"), [src.encode() for src, *_ in cases])
		for (_, suffix, count), result in zip(cases, results):
			# マクロ抑止と短絡の必須括弧は残り得る為，名前・操作の順を照合する
			require(
				not result.messages and re.sub(rb"[\s()]", b"", (name + suffix * count).encode()) in re.sub(rb"[\s()]", b"", result.output),
				(lang, suffix, count, "receiver operations changed", result.messages)
			)
	# 終了
	return

def verify_keyword_names(binary: Path) -> None:
	"""文脈で識別子に為る語の呼出と，真の待機・生成の式の実行結果を照合する
	入力数 F・言語数 L・幅数 W・各実行の時間 T に対し O(FLWT)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 呼出の値又は構文を保持しない場合
		subprocess.CalledProcessError: 処理系又はフォーマッターが失敗した場合
		subprocess.TimeoutExpired: 実行の時間上限を超えた場合
		OSError: 実行ファイルを起動出来ない場合
	"""
	# 文脈依存の名前を持つ入力の準備
	cases: list[str] = []
	for name in "await", "yield":
		for source in (
			"var NAME = x => x; console.log(NAME(1));",
			"function f() { var NAME = x => x; return NAME(1); } console.log(f());",
			"function f(NAME) { return NAME(1); } console.log(f(x => x));",
			"function NAME(x) { return x; } console.log(NAME(1));",
			"var NAME = x => x; function f() { return NAME(1); } console.log(f());",
			"var NAME = x => x; const f = x => x; console.log(f(NAME(1)));",
			"var NAME = x => x; if(NAME(1)) console.log(1);",
			"var NAME = x => ({value:x}); console.log(NAME(1).value);",
			"var NAME = x => [x]; console.log(NAME(1)[0]);",
			"var NAME = x => () => x; console.log(NAME(1)());",
			"async function f() { function g(NAME) { return NAME(1); } console.log(g(x => x)); } f();",
			"var NAME = x => x; console.log(NAME(/* value */1));",
			"var NAME = (...x) => x.length; console.log(NAME() + NAME(1,2) - 1);",
			"var NAME = x => x; console.log((NAME)(1));"
		):
			cases.append(source.replace("NAME", name))
	cases.extend(
		(
			"async function f() { return await (Promise.resolve(1)); } f().then(console.log);",
			"async function f() { return (await (0, Promise.resolve.bind(Promise))(1)).valueOf(); } f().then(console.log);",
			"function* f() { yield (1); } console.log(f().next().value);",
			"function* f() { function g(yield) { return yield(1); } yield g(x => x); } console.log(f().next().value);",
			"async function f() { function g() { var await = x => x; return await(1); } return await (g()); } f().then(console.log);"
		)
	)
	# 短絡の境界・構築の結合・受手の演算は，共有する括弧判定でも保持する
	cases.extend(
		(
			"let a = null, v; try { v = (a?.b).c; } catch(e) { v = 1; } console.log(v);",
			"let a = null, v; try { v = (a?.b)(); } catch(e) { v = 1; } console.log(v);",
			"let a = null, v; try { v = (a?.b)[0]; } catch(e) { v = 1; } console.log(v);",
			"const f = () => ({C: class {v = 1;}}); console.log(new (f().C)().v);",
			"const a = {C: class {v = 1;}}; console.log(new (a?.C)().v);",
			"class C {m() {return 1;}} console.log((new C).m());",
			"const a = 2, b = 1; console.log((a - b).valueOf());"
		)
	)
	cases.append("var {f: await} = {f: x => x}; console.log(await(1));")
	modules: list[str] = [
		"export {}; console.log(await Promise.resolve(1));",
		"console.log(await Promise.resolve(1));",
		"const f = x => x; console.log(await (0, f)(1));"
	]
	# 原文と，言語・行幅毎の整形結果の実行値の照合
	labels: list[tuple[object, ...]] = [("original", source) for source in cases]
	scripts: list[str] = list(cases)
	require([module_output(source) for source in modules] == [b"1\n"] * len(modules), modules)
	for lang in "javascript", "javascriptreact", "typescript", "typescriptreact":
		for width in "0", "20", "128":
			results: list[Formatted] = (
				format_sources(binary, lang, ("--chars", width, "--no-lint"), [source.encode() for source in cases + modules])
			)
			for source, result in zip(cases + modules, results):
				require(not result.messages, (lang, width, source, result.messages))
			for source, result in zip(modules, results[len(cases):]):
				require(module_output(result.output.decode()) == b"1\n", (lang, width, source, result.output))
			labels += [(lang, width, source) for source in cases]
			scripts += [result.output.decode() for result in results[:len(cases)]]
	for label, script, output in zip(labels, scripts, script_outputs(scripts)):
		require(output == "1\n", (label, script, output))
	print(f"keyword names and postfix preservation: {len(cases) + len(modules)} inputs, 4 routes, 3 widths, native values OK")
	# 終了
	return

def verify_required_return_comments(binary: Path) -> None:
	"""返戻コメントの省略条件を，必須境界と幅だけの展開で区別する
	入力数 F・幅数 W・１回の整形時間 T に対して O(FWT)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 必須行数から定めた警告数又は静的解析の独立性と異なる場合
		subprocess.CalledProcessError: フォーマッターが失敗した場合
		subprocess.TimeoutExpired: 実行の時間上限を超えた場合
		OSError: 実行ファイルを起動出来ない場合
	"""
	# 既存の返戻コメントの `golden` は既定幅を固定する為，幅間の同じ判定を通常経路で照合する
	cases: list[tuple[str, str, int]] = []
	for lang, prefix, suffix, name in (
		("c", "int alpha(int count){", "}", "count"),
		("cpp", "int alpha(int count){", "}", "count"),
		("csharp", "class Box{int Alpha(int count){", "}}", "count"),
		("java", "class Box{int alpha(int count){", "}}", "count"),
		("kotlin", "fun alpha(count:Int):Int{", "}", "count"),
		("php", "<?php function alpha($count){", "}", "$count"),
		("javascript", "function alpha(count){", "}", "count"),
		("typescript", "function alpha(count:number):number{", "}", "count")
	):
		for body, warnings in (
			("if(NAME > 1) abcdefghijk();return NAME;", 0),
			("while(NAME > 1) abcdefghijk();return NAME;", 0),
			("if(NAME > 1) abcdefghijk();else beta();return NAME;", 1),
			("if(NAME > 1) return 1;else return 2;", 0),
			("if(NAME > 1){}else{}return NAME;", 0)
		):
			if lang == "kotlin":
				body: str = body.replace(";else", "\nelse").replace("}return", "};return")
			cases.append((lang, prefix + body.replace("NAME", name) + suffix, warnings))
		if lang != "kotlin":
			cases.append((lang, prefix + "for(;" + name + " > 1;) abcdefghijk();return " + name + ";" + suffix, 0))
			cases.append((lang, prefix + "do abcdefghijk();while(" + name + " > 1);return " + name + ";" + suffix, 1))
		if lang != "kotlin":
			cases.append((lang, prefix + "{return 1;}" + suffix, 1))
	cases.extend(
		[
			("go", "package p\nfunc alpha() int { for { return 1 } }", 1),
			("rust", "fn alpha() -> i32 { loop { return 1; } }", 1),
			("kotlin", "fun alpha(count:Any):Int { synchronized(count) { return 1 } }", 1),
			("swift", "func alpha() -> Int { while true { return 1 } }", 1),
			("swift", "func alpha(_ count:Int) { switch count {case 0:break;default:return;} }", 1),
			("ruby", "def alpha(count)\n begin\n  return 1\n end\nend\n", 1),
			("ruby", "def alpha(count)\n if count then return 1 else return 2 end\nend\n", 0),
			("python", "def alpha(count):\n with count:\n  return 1\n", 0),
			("python", "def alpha(count):\n value = 1 if count else 2\n return value\n", 0),
			("ruby", "def alpha(count);return case count when 1 then 2 end;end", 0),
			("ruby", "def alpha\n count=<<~TEXT\nalpha\nTEXT\n return count\nend\n", 0),
			("ruby", "def alpha\n consume <<~TEXT; beta; return 1\nalpha\nTEXT\nend\n", 0),
			("ruby", "def alpha;return 1;rescue;return 2;end", 2),
			("ruby", "def alpha;return 1;ensure;end", 0),
			("ruby", "def alpha;consume{beta};return 1;end", 0),
			("ruby", "def alpha;consume{beta;gamma};return 1;end", 1),
			("swift", "\"p\\({ alpha(); beta(); return 1 }())q\"", 0),
			("cpp", "int alpha(){struct Box{int count;};return 1;}", 1),
			("cpp", "int alpha(){struct Box{};return 1;}", 0),
			("cpp", "int alpha(){{\n// 値の返戻\nreturn 1;}}", 0)
		]
	)
	for lang in dict.fromkeys(lang for lang, *_ in cases):
		group: list[tuple[bytes, int]] = [(source.encode(), warnings) for case_lang, source, warnings in cases if case_lang == lang]
		for width in 0, 1, 5, 10, 12, 15, 20, 40, 80, 128:
			options: tuple[str, ...] = "--chars", str(width)
			linted: list[Formatted] = format_sources(binary, lang, options, [source for source, _ in group])
			unlinted: list[Formatted] = format_sources(binary, lang, (*options, "--no-lint"), [source for source, _ in group])
			for (source, warnings), result, without_lint in zip(group, linted, unlinted):
				require(
					sum("Add the required comment before this `return`" in line for line in result.messages) == warnings,
					(lang, width, source, result.messages)
				)
				require(result.output == without_lint.output and not without_lint.messages, (lang, width, source, without_lint))
	print(f"return comments: {len(cases)} inputs, {len(cases) * 10} width conditions passed")
	# 終了
	return

def verify_restricted_line_breaks(binary: Path) -> None:
	"""改行で終わる文と，改行を禁じる送出・委譲を４文法で照合する
	入力数 F・言語数 L・幅数 W・各実行の時間 T に対し O(FLWT)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 文の境界・実行値又は見送を保持しない場合
		subprocess.CalledProcessError: 処理系又はフォーマッターが失敗した場合
		subprocess.TimeoutExpired: 実行の時間上限を超えた場合
		OSError: 実行ファイルを起動出来ない場合
	"""
	# 自動セミコロン挿入の境界の検査
	# 期待する値は自動セミコロン挿入の規則から定める
	breaks: tuple[str, ...] = "\n", "\r", "\r\n", "\u2028", "\u2029", "/*\n*/", "/*\r*/", "// note\n"
	originals: list[str] = [
		"function f(){return" + separator + value + ";} function* g(){yield" + separator + value +
		";} console.log(f(), g().next().value);" for separator in breaks for value in
		("(1)", "[1]", "-1", "+1", "/a/.test('a')", "`text`")
	]
	languages: tuple[str, ...] = "javascript", "javascriptreact", "typescript", "typescriptreact"
	labels: list[tuple[object, ...]] = [("original", original) for original in originals]
	scripts: list[str] = list(originals)
	expected: list[str|None] = ["undefined undefined\n"] * len(originals)
	for lang in languages:
		for width in "0", "20":
			results: list[Formatted] = (
				format_sources(binary, lang, ("--chars", width, "--no-lint"), [original.encode() for original in originals])
			)
			labels += [(lang, width, original) for original in originals]
			scripts += [result.output.decode() for result in results]
			expected += ["undefined undefined\n"] * len(originals)
	# 不正な改行を含む文は保持し，外側の関数だけを整形する（構文エラーの実行の結果は `None`）
	rejected: list[tuple[str, str]] = [
		(head + "{" + statement + "}", statement) for separator in breaks for head, statement in
		(("function f()", "throw" + separator + "(1);"), ("function* g()", "yield" + separator + "*[1];"))
	]
	for lang in "original", *languages:
		sources: list[str] = [original for original, _ in rejected]
		if lang != "original":
			results = format_sources(binary, lang, ("--no-lint",), [original.encode() for original in sources])
			for (original, statement), result in zip(rejected, results):
				# 保持する文も，コメントの内部を含めて入力時の LF 正規化を適用する（整形仕様 5.1.1）
				protected: bytes = re.sub("\r\n|[\r\u2028\u2029]", "\n", statement).encode()
				require(
					result.output.count(protected) == 1 and any("formatting is partial" in line for line in result.messages),
					(lang, original, result)
				)
			sources = [result.output.decode() for result in results]
		labels += [(lang, original) for original, _ in rejected]
		scripts += sources
		expected += [None] * len(rejected)
	# ラベルを次の行から取り込まず，通常の同じ行の値は保持する
	labeled: list[tuple[str, str]] = [
		("let n=0; outer:for(let i=0;i<2;i++){for(let j=0;j<2;j++){n++;break\nouter;}}console.log(n);", "2\n"),
		("let n=0; outer:for(let i=0;i<2;i++){for(let j=0;j<2;j++){n++;continue\nouter;}}console.log(n);", "4\n"),
		("function f(){return (1);}function* g(){yield (2);}console.log(f(),g().next().value);", "1 2\n")
	]
	# クラスの改行はフィールドを作り，同じ行と `static`，`get` の改行は修飾を保つ
	# `readonly` は TypeScript でも，後に改行が続けばフィールドの名前と為る
	members: list[tuple[str, str]] = [
		("class C{async\n[\"isAdmin\"](){return false;}}console.log(new C().isAdmin(),Object.keys(new C()));", "false [ 'async' ]\n"),
		("class C{static async\n*g(){yield 1;}}console.log(new C().g().next().value,Object.keys(C));", "1 [ 'async' ]\n"),
		("class C{async/*\r*/[\"x\"](){return 1;}}console.log(new C().x(),Object.keys(new C()));", "1 [ 'async' ]\n"),
		("class C{static\n*g(){yield 1;}get\nx(){return 2;}}console.log(C.g().next().value,new C().x);", "1 2\n"),
		("class C{async [\"x\"](){return 1;}}new C().x().then(console.log);", "1\n"),
		("class C{async\n(){return 1;}}console.log(new C().async());", "1\n"),
		("class C{readonly\n*g(){yield 1;}}console.log(new C().g().next().value,Object.keys(new C()));", "1 [ 'readonly' ]\n")
	]
	for lang, cases in (
		("original", labeled + members),
		("javascript", labeled + members),
		("javascriptreact", labeled),
		("typescript", labeled + members),
		("typescriptreact", labeled)
	):
		labels += [(lang, original) for original, _ in cases]
		scripts += [original for original, _ in cases] if lang == "original" else [
			result.output.decode() for result in format_sources(binary, lang, ("--no-lint",), [original.encode() for original, _ in cases])
		]
		expected += [value for _, value in cases]
	# 改行を許さない位置の `async` は，入力の全体を見送る
	skipped: list[str] = ["const o={async\n*g(){}};", "const f=async\n(x)=>x;"]
	labels += [("original", original) for original in skipped]
	scripts += skipped
	expected += [None] * len(skipped)
	for lang in "javascript", "typescript":
		for (
			original,
			result
		) in zip(skipped, format_batch(str(binary), [original.encode() for original in skipped], lang, ("--no-lint",))):
			require(
				result.output == original.encode() and any(line.startswith("[skip]") for line in result.messages),
				(lang, original, result)
			)
	for label, script, value, output in zip(labels, scripts, expected, script_outputs(scripts)):
		require(output == value, (label, script, value, output))
	for lang in "typescript", "typescriptreact":
		result = format_sources(binary, lang, ("--no-lint",), [b"abstract\nclass C {}\n"])[0]
		require(re.search(rb"abstract;\s+class C", result.output), (lang, result))
	print("restricted line breaks: native values, rejected syntax and modifier boundaries OK")
	# 終了
	return

def verify_javascript_comparisons(binary: Path) -> None:
	"""JS / TS の `typeof` 比較が結果を保つ事を検査する
	テストケース数 F・フォーマッターと解釈器の最大実行時間 T に対して O(FT)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 呼出先の検査で期待した契約との不一致を検出した場合
		OSError: 参照するファイルの読み書き又は子プロセスの起動が失敗する場合
		subprocess.CalledProcessError: 呼び出した子プロセスが非零の終了値を返す場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
		ValueError: 読み込んだ値が呼出先の受け入れる形式でない場合
	"""
	# 比較演算のテストケースの構築
	cases: list[tuple[str, str]] = []
	for operator, result in ("==", "true"), ("!=", "false"):
		cases += [
			(f"const x = 1, y = 2; console.log({expr});", result) for expr in
			(f"typeof x {operator} \"number\"", f"\"number\" {operator} typeof x", f"typeof x {operator} typeof y")
		]
		cases += [
			(f"const x = 1, kind = {val}; console.log(typeof x {operator} kind);", result) for val in
			("new String(\"number\")", "{toString() { return \"number\"; }}")
		]
	# 各言語経路の整形結果の照合
	sources: list[str] = [src for src, _ in cases]
	labels: list[tuple[object, ...]] = [("original", src) for src in sources]
	scripts: list[str] = list(sources)
	# `javascriptreact` は `javascript` と同じ文法・言語の別名の為，文法の異なる３経路で見る
	for lang in "javascript", "typescript", "typescriptreact":
		labels += [(lang, src) for src in sources]
		scripts += [
			result.output.decode() for result in
			format_sources(binary, lang, ("--chars", "20", "--no-lint"), [src.encode() for src in sources])
		]
	# 処理系での比較結果の照合
	expected: list[str] = [result + "\n" for _, result in cases] * (len(scripts) // len(cases))
	for label, script, wanted, output in zip(labels, scripts, expected, script_outputs(scripts)):
		require(output == wanted, (label, "native comparison result changed", script, wanted, output))
	print(f"JavaScript comparisons: {len(cases)} cases, 3 language routes, narrow wrapping, native results OK")
	# 終了
	return

def merge_items(items: list[object]) -> Work:
	"""子の値の評価を元の順に要求する
	子の数 N に対して O(N)
	引数：
		items: 子の値の並び
	戻値：
		評価した値の並び
	"""
	# 子の結果の収集
	result: list[object] = []
	for item in items:
		result.append((yield merge_text_work(item)))
	# 子の結果の返戻
	return result

def merge_text_work(val: object) -> Work:
	"""JSX の隣接する文字列の子を連結する
	値のノード数 N と文字列の総文字数 B に対して O(N+B)
	引数：
		val: JSX の実行結果
	戻値：
		文字列の子を連結した値
	"""
	# 子要素とテキストの統合
	if isinstance(val, list):
		# 各要素を連結した列の返戻
		return (yield from merge_items(val))
	if not isinstance(val, dict):
		# 要素でも列でもない値の返戻
		return val
	# JSX の文字列の子の結合
	merged: dict[object, object] = {}
	for key, item in val.items():
		if key != "children":
			merged[key] = yield merge_text_work(item)
	if "children" in val:
		children: list[object] = []
		text_parts: list[str] = []
		for child in (yield merge_text_work(val["children"])):
			if isinstance(child, str):
				text_parts.append(child)
			else:
				if text_parts:
					children.append("".join(text_parts))
					text_parts.clear()
				children.append(child)
		if text_parts:
			children.append("".join(text_parts))
		merged["children"] = children
	# 文字列の子を連結した要素の返戻
	return merged

def merge_text(val: object) -> object:
	"""JSX の隣接する文字列の子を連結する
	値のノード数 N と文字列の総文字数 B に対して O(N+B)
	引数：
		val: JSX の実行結果
	戻値：
		文字列の子を連結した値
	"""
	# 隣接する文字列の子を連結した値の返戻
	return evaluate(merge_text_work(val))

def verify_jsx_comments(binary: Path) -> None:
	"""JSX のコメントと描画する子の並びを保持する事を検査する
	テストケース数 F・フォーマッターと解釈器の最大実行時間 T に対して O(FT)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 呼出先の検査で期待した契約との不一致を検出した場合
		OSError: 参照するファイルの読み書き又は子プロセスの起動が失敗する場合
		json.JSONDecodeError: 読み込んだ内容が有効な JSON でない場合
		subprocess.CalledProcessError: 呼び出した子プロセスが非零の終了値を返す場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
		ValueError: 読み込んだ値が呼出先の受け入れる形式でない場合
	"""
	# 隣接する本文の結合の検査
	# 空の本文も含む隣接だけを結合し，要素の境界は保つ
	require(
		merge_text({"children": ["a", "", {"children": ["b", "c"]}, "d", ""]}) == {"children": ["a", {"children": ["bc"]}, "d"]},
		"JSX の本文の結合又は要素の境界が違う"
	)
	require(merge_text({"children": ["", ""]}) == {"children": [""]}, "JSX の空の本文が消えた")
	# JSX のコメントと子要素のテストケースの構築
	exprs: list[str] = [
		"<> a &amp; {} b </>",
		"<><a/>{/* jsxMarkerA */}<b/></>",
		"<Widget>\n a \n\n b \n</Widget>",
		"<Widget>    {}    </Widget>",
		"<Widget> {} </Widget>",
		"<Widget>&#32;&#32;{}  x  </Widget>",
		"<Widget>a\tb{}\t c</Widget>",
		"<Widget>a&#123;b&#125;{}c</Widget>",
		"<Widget>a&#13;b{}c</Widget>",
		"<Widget>a&amp;{/* jsxMarkerA */}b</Widget>",
		"<Widget>a&nbsp;b{}&#32;c</Widget>",
		"<Widget>a{/* jsxMarkerA */}b</Widget>",
		"<Widget>a{}b</Widget>",
		"<Widget> x　{}  y　</Widget>",
		"<a title=\"/* literal */\">{/* jsxMarkerA */}/* text */</a>",
		"<a title={<b>{/* jsxMarkerA */}</b>}>X</a>",
		"<a>A {/* jsxMarkerA */} B</a>",
		"<a>{/* jsxMarkerA\njsxMarkerB */}</a>",
		"<a>{/* jsxMarkerA */ /* jsxMarkerB */}</a>",
		"<a>{/* jsxMarkerA */}</a>",
		"<a>{// jsxMarkerA\n// jsxMarkerB\n}</a>",
		"<a>{// jsxMarkerA\n}</a>",
		"<a>{// jsxMarkerA */ tail\n}</a>",
		"<a>{flag && (/* jsxMarkerA */<b/>)}</a>",
		"<a>{}</a>",
		"<pre>a {} b</pre>",
		"[`A\nB`, <a>{/* jsxMarkerA */}</a>]"
	]
	# 各経路の整形とコメント保持の照合
	sources: list[str] = [f"const value = {expr};\n" for expr in exprs]
	comparisons: list[tuple[int, int, str]] = []
	originals: list[bytes] = [src.encode() for src in sources]
	options: tuple[str, ...] = "--chars", "20", "--no-lint"
	for lang in "javascriptreact", "typescriptreact":
		formatted: list[bytes] = [result.output for result in format_sources(binary, lang, options, originals)]
		directs: list[bytes] = core_outputs(binary, lang, options, originals)
		require(core_outputs(binary, lang, options, formatted) == directs, (lang, "core output changed on the second pass"))
		for idx, (src, first, direct) in enumerate(zip(originals, formatted, directs)):
			for marker in b"jsxMarkerA", b"jsxMarkerB":
				require(first.count(marker) == src.count(marker), (idx, lang, "comment lost or duplicated", first))
				require(marker not in direct, (idx, lang, "comment removal failed", direct))
			for output in first, direct:
				comparisons.append((idx, len(sources), lang))
				sources.append(output.decode())
	# 拡張機能の既存の固定依存を使用し，JSX を実際の関数呼出へ変換して子の形も照合する
	runner: str = r"""
const ts = require(process.argv[1]);
const vm = require("node:vm");
const sources = JSON.parse(require("node:fs").readFileSync(0, "UTF-8"));
const cache = new Map();
const prefix = "const Widget = \"Widget\", fragment = \"fragment\", flag = true; " +
	"function create(tag, props, ...children) {\n\treturn { tag, props, children };\n}\n";
const nativeRenders = sources.map(
	source => {
		if(!cache.has(source)) {
			const tree = ts.createSourceFile("case.tsx", source, ts.ScriptTarget.Latest, true, ts.ScriptKind.TSX);
			if(tree.parseDiagnostics.length) throw new Error(JSON.stringify(tree.parseDiagnostics.map(d => d.messageText)));
			const compiled = ts.transpileModule(
				source,
				{
					compilerOptions: {
						target: ts.ScriptTarget.ES2020,
						jsx: ts.JsxEmit.React,
						jsxFactory: "create",
						jsxFragmentFactory: "fragment"
					}
				}
			).outputText;
			cache.set(source, vm.runInNewContext(prefix + compiled + "\nJSON.stringify(value);", {}, { timeout: 10000 }));
		}
		return cache.get(source);
	}
);
process.stdout.write(JSON.stringify(nativeRenders));
"""
	completed: subprocess.CompletedProcess[bytes] = run_process(
		["node", "-e", runner, str(ROOT / "vscode-extension/node_modules/typescript")],
		input=json.dumps(sources).encode(),
		capture_output=True,
		check=True,
		timeout=120
	)
	results: list[str] = json.loads(completed.stdout)
	require(len(results) == len(sources), "JSX native results missing")
	# 変換した JSX の実行結果の照合
	for original, output, lang in comparisons:
		require(
			merge_text(json.loads(results[original])) == merge_text(json.loads(results[output])),
			(original, lang, "JSX props or children changed", results[output])
		)
	print(f"jsx comments: {len(exprs)} cases, 2 language routes, narrow wrapping, native children OK")
	# 終了
	return

def verify_type_combinations(binary: Path) -> None:
	"""型の結合の正規化が直接の型と条件型の結果を保つ事を処理系で検査する
	テストケース数 F・フォーマッターの最大実行時間 T・型検査の実行時間 C に対して O(FT+C)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		subprocess.CalledProcessError: 整形又は型の同値性の検査が失敗した場合
		subprocess.TimeoutExpired: 子プロセスが所要時間の上限を超えた場合
		AssertionError: 型比較の実施件数が不足した場合
		OSError: フォーマッター又は Node.js を起動出来ない場合
		ValueError: 型検査の出力が JSON でない場合
		json.JSONDecodeError: 読み込んだ内容が有効な JSON でない場合
	"""
	# 合併型と交差型の意味の比較
	# 再結合を許す合併と，簡約の時点を保つ交差を同じ比較経路へ通す
	sources: tuple[str, ...] = (
		"type X = string | (number | boolean);\n",
		"type X = {} | (string | \"foo\");\n",
		"type X = { a: 1 } | ({ b: 2 } | { c: 3 });\n",
		"type X = & (string & {});\n",
		"type X = string & ({} & {});\n",
		"type X = (string & {}) & {};\n",
		"type X = | (string | {});\n",
		"type X = | (string & {});\n",
		"type X = keyof (readonly string[]) | number;\n",
		"type X = keyof (readonly string[]) & string;\n",
		"type X = keyof (readonly string[]) extends string ? 1 : 2;\n",
		"type X = keyof (readonly string[]) | number | boolean;\n",
		"type X = boolean | keyof (readonly string[]) | number;\n",
		"type X = number | keyof (readonly string[]);\n",
		"type X = keyof (readonly [string, number]) | boolean;\n",
		"type X = (keyof (readonly string[]))[];\n",
		"type X = keyof readonly string[] | number;\n",
		"type X = (keyof readonly string[])[];\n"
	)
	comparisons: list[tuple[str, str, str, int]] = []
	for lang in "typescript", "typescriptreact":
		for width in 0, 32, 128:
			results: list[Formatted] = format_sources(binary, lang, ("--chars", str(width), "--no-lint"), [src.encode() for src in sources])
			for src, result in zip(sources, results):
				require(not result.messages, (src, lang, width, "type formatting was not complete", result.messages))
				comparisons.append((src, result.output.decode(), lang, width))
	# 既存の固定依存の型チェッカーで，名前を分けた元と出力を同じ環境で比較する
	runner: str = r"""
const ts = require(process.argv[1]);
const comparisons = JSON.parse(require("node:fs").readFileSync(0, "UTF-8"));
const prelude = "type Equal<A, B> = (<T>() => T extends A ? 1 : 2) extends " +
	"(<T>() => T extends B ? 1 : 2) ? true : false;\n";
const source = prelude + comparisons.map(([original, formatted], index) =>
	original.replace(/\bX\b/, `Original${index}`) + formatted.replace(/\bX\b/, `Formatted${index}`) +
	`type Direct${index} = Equal<Original${index}, Formatted${index}>;\n` +
	`type Extracted${index} = Equal<Extract<Original${index} | "foo", "foo">, ` +
	`Extract<Formatted${index} | "foo", "foo">>;\n`
).join("");
let checked = 0;
for(const strict of [true, false]) {
	const file = "type-semantics.ts", options = { strict, noEmit: true, target: ts.ScriptTarget.ESNext };
	const host = ts.createCompilerHost(options), getSourceFile = host.getSourceFile.bind(host);
	host.getSourceFile = (name, version, ...rest) => name === file ?
		ts.createSourceFile(file, source, version, true) : getSourceFile(name, version, ...rest);
	const program = ts.createProgram([file], options, host), checker = program.getTypeChecker();
	const diagnostics = ts.getPreEmitDiagnostics(program).map(d => ts.flattenDiagnosticMessageText(d.messageText, "\n"));
	if(diagnostics.length) throw new Error(JSON.stringify(diagnostics));
	const types = new Map();
	for(const node of program.getSourceFile(file).statements) {
		if(ts.isTypeAliasDeclaration(node)) types.set(node.name.text, checker.typeToString(checker.getTypeFromTypeNode(node.type)));
	}
	for(let index = 0; index < comparisons.length; ++index) {
		if(types.get(`Direct${index}`) !== "true" || types.get(`Extracted${index}`) !== "true") {
			throw new Error(
				JSON.stringify(
					{
						comparison: comparisons[index], strict,
						direct: types.get(`Direct${index}`), extracted: types.get(`Extracted${index}`)
					}
				)
			);
		}
		++checked;
	}
}
process.stdout.write(JSON.stringify({ checked, version: ts.version }));
"""
	completed: subprocess.CompletedProcess[str] = run_process(
		["node", "-e", runner, str(ROOT / "vscode-extension/node_modules/typescript")],
		input=json.dumps(comparisons),
		text=True,
		capture_output=True,
		check=True
	)
	checked: dict[str, Any] = json.loads(completed.stdout)
	count: int = checked["checked"]
	version: str = checked["version"]
	require(count == len(comparisons) << 1, "type equivalence comparisons missing") # 厳密モードの有無の２通り
	print(f"type combinations: {count} comparisons, TypeScript {version}, direct and Extract types equal")
	# 終了
	return

def verify_control_bodies(binary: Path) -> None:
	"""宣言本体・波括弧の書換とアンカーが元の配置・コメントに依存しない事を検査する
	テストケース数 F・フォーマッターと解釈器の最大実行時間 T に対して O(FT)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		subprocess.CalledProcessError: フォーマッター又は Node.js が失敗の終了コードを返した場合
		subprocess.TimeoutExpired: 子プロセスが所要時間の上限を超えた場合
		AssertionError: 中核の出力を観測出来ないか，出力・実行結果・冪等性が期待と異なる場合
		OSError: フォーマッター又は Node.js を起動出来ない場合
		ValueError: 中核の出力の観測又は Node.js の出力を読めない場合
		json.JSONDecodeError: 読み込んだ内容が有効な JSON でない場合
	"""
	# 制御節と本体のテストケースの構築
	clauses: tuple[str, ...] = (
		"do BODY while(false);",
		"for(;false;) BODY",
		"if(c) BODY",
		"if(c) if(c) BODY",
		"if(c) {} else BODY",
		"while(false) BODY"
	)
	# 波括弧の有無に依らない中核出力の照合
	sources: list[str] = []
	comparisons: list[tuple[int, int, str, str, str]] = []
	bodies: tuple[str, ...] = "var x = 1;", "{ var x = 1; }", "{ /* marker */ var x = 1; }"
	originals: list[bytes] = [
		("function f(c) { " + clause.replace("BODY", body) + " return typeof x; }\n").encode() for clause in clauses for body in bodies
	]
	options: tuple[str, ...] = "--chars", "20", "--no-lint"
	for lang in "javascript", "typescript":
		formatted: list[bytes] = [result.output for result in format_sources(binary, lang, options, originals)]
		directs: list[bytes] = core_outputs(binary, lang, options, originals)
		require(core_outputs(binary, lang, options, formatted) == directs, (lang, "core output changed on the second pass"))
		for idx, (original, first, direct) in enumerate(zip(originals, formatted, directs)):
			clause: str = clauses[idx // len(bodies)]
			# 同じ見出の，波括弧の無い入力の中核の出力と比べる
			require(
				re.search(rb"\{\s*var x = 1;\s*\}", direct) and direct == directs[idx - idx % len(bodies)],
				(lang, clause, "source layout changed output", direct)
			)
			comparisons.append((len(sources), len(sources) + 1, lang, clause, "20"))
			sources.extend((original.decode(), first.decode()))
		# 条件を割る見出は閉括弧の行へ本体を続け，其の行も行幅を超える時だけ本体を波括弧で次行へ送る
		for width, body, required in (
			("20", b"return 1234567890123;", rb"\)\s*\{\s*return 1234567890123;"),
			("20", b"return 1;", rb"\n\t\) return 1;"),
			("128", b"return 1;", rb"\) return 1;")
		):
			original: bytes = b"function f(c) { if(c && c && c && c && c && c) " + body + b" return 0; }\n"
			command: list[str] = [str(binary), "--stdin", "--lang", lang, "--chars", width, "--no-lint", "--fail-on-skip"]
			first: bytes = run_process(command, input=original, capture_output=True, check=True).stdout
			require(re.search(required, first), (lang, width, "whole control width ignored", first))
			comparisons.append((len(sources), len(sources) + 1, lang, "condition width", width))
			sources.extend((original.decode(), first.decode()))
		# タグ付文字列の枝に依る実行結果の照合
		for branch in "else if(!c)", "if(!c)":
			original: bytes = (
				("function tag(x) { return x; } function f(c) { if(c) return tag`x`; " + branch + " return tag`x`; return null; }\n")
				.encode()
			)
			width: str = "20"
			command: list[str] = [str(binary), "--stdin", "--lang", lang, "--chars", width, "--no-lint", "--fail-on-skip"]
			first: bytes = run_process(command, input=original, capture_output=True, check=True).stdout
			comparisons.append((len(sources), len(sources) + 1, lang, "template identity", width))
			sources.extend((original.decode(), first.decode()))
	# 制御本体の実行結果の照合
	script: str = r"""
const fs = require("node:fs"), vm = require("node:vm");
const sources = JSON.parse(fs.readFileSync(0, "UTF-8"));
process.stdout.write(
	JSON.stringify(
		sources.map(
			source => vm.runInNewContext(source + "\nJSON.stringify([f(true), f(false), f(true) === f(false)])", {}, { timeout: 1000 })
		)
	)
);
"""
	results: list[str] = (
		json.loads(run_process(["node", "-e", script], input=json.dumps(sources), text=True, capture_output=True, check=True).stdout)
	)
	require(len(results) == len(sources))
	for original, output, lang, clause, width in comparisons:
		require(results[original] == results[output], (lang, clause, width, "control body result changed"))
	print("control bodies: 6 clauses, 2 languages, narrow wrapping, native results and layout invariance OK")
	# 終了
	return

def verify_nested_decls(binary: Path) -> None:
	"""初期化式の中に在る宣言の分割を，検証を有効にした通常経路で確認する
	テストケース数 F・設定幅数 W・処理系の最大実行時間 T に対して O(FWT)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		subprocess.CalledProcessError: フォーマッター又は Node.js が失敗の終了コードを返した場合
		subprocess.TimeoutExpired: 子プロセスが所要時間の上限を超えた場合
		AssertionError: 見送が起きたか，冪等でないか，実行結果が期待と異なる場合
		OSError: フォーマッター又は Node.js を起動出来ない場合
	"""
	# 外側と内側の宣言が共に分割されるテストケースと，外側だけが単独宣言の対照テストケース
	src: str = """function Outer() {
const env = { painting: 1, stage: 2, viewer: { position: { clone: () => 3 }, quaternion: { clone: () => 4 } }, handlers: 5 };
const assembleOverviewImage = () => {
const { painting, stage, viewer, handlers } = env, storedOrigins = viewer.position.clone();
const storedRotations = viewer.quaternion.clone();
return [painting, stage, handlers, storedOrigins, storedRotations];
}, onSnapshotDone = assembleOverviewImage;
console.log(JSON.stringify(onSnapshotDone()));
return 0;
}
Outer();
"""
	control: str = src.replace("}, onSnapshotDone = assembleOverviewImage;", "};\nconst onSnapshotDone = assembleOverviewImage;")
	require(control != src, "the declaration control did not replace the outer declaration")
	# 期待する実行結果は入力の値と返戻順から定める（フォーマッターの出力を期待テキストにしない）
	expected: bytes = b"[1,2,5,3,4]\n"
	observed: dict[bytes, bytes] = {}
	for idx, original in enumerate((src.encode(), control.encode())):
		for lang in "javascript", "typescript", "typescriptreact":
			for width in "32", "0":
				command: list[str] = [str(binary), "--stdin", "--lang", lang, "--chars", width, "--no-lint", "--fail-on-skip"]
				first: subprocess.CompletedProcess[bytes] = run_process(command, input=original, capture_output=True, check=True)
				require(b"[skip]" not in first.stderr, (idx, lang, width, first.stderr))
				for code in original, first.stdout:
					if code not in observed:
						observed[code] = run_process(["node", "--input-type=module", "-"], input=code, capture_output=True, check=True).stdout
					require(observed[code] == expected, (idx, lang, width, "nested declaration result changed", observed[code]))
	print("nested declarations: 2 cases, 3 language routes, 2 widths, native values OK")
	# 終了
	return

def write_sources(paths: Sequence[Path], source: bytes) -> None:
	"""同じ内容のテストケースを，置場を作って書き出す
	パスの数 F・内容のバイト数 B に対して O(FB)
	引数：
		paths: 書き出すパス
		source: 内容
	送出例外：
		OSError: テストケースを書き出せない場合
	"""
	# 置場の作成と書出
	for path in paths:
		path.parent.mkdir(parents=True, exist_ok=True)
		path.write_bytes(source)
	# 終了
	return

def verify_first_line_associations(binary: Path) -> None:
	"""先頭行の関連付とパスの優先を，名指・走査・拡張機能と同じ明示言語の入口で検査する
	入力数 F と子プロセスの最大実行時間 T に対し O(F+T)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 言語の関連付又は手期待の出力と食い違う場合
		OSError: 入力の作成又は子プロセスの起動に失敗した場合
		subprocess.TimeoutExpired: 子プロセスが時間上限を超えた場合
	"""
	# 先頭行は VS Code の原文の正規表現，出力はコメントの空白と呼出の括弧・セミコロンの規則から手で導出
	cases: tuple[tuple[str, str, bytes, bytes], ...] = (
		("php", "php", b"<?php\n\necho  1;\n", b"<?php echo 1;\n"),
		("javascript", "node", b"alpha( 1 )\n", b"alpha(1);\n"),
		("javascript", "nodejs", b"alpha( 1 )\n", b"alpha(1);\n"),
		("typescript", "deno", b"alpha( 1 )\n", b"alpha(1);\n"),
		("typescript", "bun", b"alpha( 1 )\n", b"alpha(1);\n"),
		("typescript", "ts-node", b"alpha( 1 )\n", b"alpha(1);\n"),
		("ruby", "ruby", b"alpha( 1 )\n", b"alpha(1)\n"),
		("python", "python3.12", b"alpha( 1 )\n", b"alpha(1)\n")
	)
	with tempfile.TemporaryDirectory(prefix="first-line-associations-") as temp:
		directory: Path = Path(temp).resolve()
		tools: list[tuple[Path, str, bytes, bytes]] = []
		for index, (lang, interpreter, body, expected_body) in enumerate(cases):
			header: bytes = f"#! /usr/bin/env {interpreter}\n".encode()
			tools.append((directory / str(index) / "tool", lang, header + body, header + expected_body))
		# ファイル名の判定を通す入口と，VS Code が決めた言語 ID を渡す入口を同じ手期待と照合
		for targets in [path for path, _, _, _ in tools], [path.parent for path, _, _, _ in tools]:
			for path, _, src, _ in tools:
				write_sources([path], src)
			result: subprocess.CompletedProcess[bytes] = (
				run_process([str(binary), "-w", "--no-lint", "--fail-on-skip", *map(str, targets)], capture_output=True)
			)
			require(not result.returncode and not result.stderr, result)
			for path, lang, _, expected in tools:
				require(path.read_bytes() == expected, (lang, path, path.read_bytes()))
		for _, lang, src, expected in tools:
			result = run_process([str(binary), "--stdin", "--lang", lang, "--no-lint", "--fail-on-skip"], input=src, capture_output=True)
			require(not result.returncode and not result.stderr and result.stdout == expected, (lang, "extension entry", result))
		# 原文のバイト列と，先頭行の関連付が決まるか
		utf8: bytes = b"\xef\xbb\xbf"
		heads: tuple[tuple[bytes, bool], ...] = (
			# JavaScript の空白・語境界・ドットの読みは，Unicode の字の前後でも変えない
			*(
				(head.encode(), is_supported) for head, is_supported in (
					("#!\u00a0/usr/bin/php", True),
					("#!\u2028/usr/bin/php", True),
					("#!\u0085/usr/bin/php", False),
					("#! /usr/bin/\u2028php", False),
					("#! /usr/bin/épython3", True),
					("#! /usr/bin/python3é", True),
					("#! /usr/bin/python3_", False),
					# VS Code と同じく UTF-16 の１０００コード単位で切った先頭行だけを照合する（`python3` の手前で切れれば語の途中の `pytho` に為り一致しない）
					("#!" + " " * 991 + "python3", True),
					("#!" + " " * 993 + "python3", False),
					("#!" + "\u3042" * 991 + "python3", True),
					("#!" + "\u3042" * 993 + "python3", False),
					("#!" + "\U0001f600" * 495 + " python3", True),
					("#!" + "\U0001f600" * 496 + " python3", False),
					("#!" + " " * 1100 + "/usr/bin/env python3", False),
					("#!/usr/bin/env " + "a" * 990 + " python3", False)
				)
			),
			# 先頭の U+FEFF をデコード・本文の構築・先頭行の照合で１つずつ除き，３つ目だけを１０００単位に数える
			*(
				(utf8 * count + head.encode(), is_supported) for count, head, is_supported in (
					(1, "#! /usr/bin/env python3", True),
					(1, "#!" + " " * 991 + "python3", True),
					(2, "#!/usr/bin/env python3", True),
					(3, "#!/usr/bin/env python3", True),
					(4, "#!/usr/bin/env python3", False),
					(2, "#!" + " " * 992 + "python3", True),
					(2, "#!" + " " * 993 + "python3", False),
					(3, "#!" + " " * 991 + "python3", True),
					(3, "#!" + " " * 992 + "python3", False)
				)
			),
			# BOM の無い不正な UTF-8 は WHATWG のデコードと同じく，先頭が不正なバイト・途中で終わる列・範囲外の後続毎に U+FFFD の１単位と数える
			(b"#!" + b"\x80" * 991 + b"python3", True),
			(b"#!" + b"\x80" * 993 + b"python3", False),
			(b"#!" + b"\xe3\x81 " * 495 + b" python3", True),
			(b"#!" + b"\xe3\x81 " * 496 + b" python3", False),
			(b"#!" + b"\xf0\x9f\x98" * 991 + b"python3", True),
			(b"#!" + b"\xf0\x9f\x98" * 993 + b"python3", False),
			(b"#!" + b"\xed\xa0\x80" * 330 + b"python3", True),
			(b"#!" + b"\xed\xa0\x80" * 331 + b"python3", False),
			# BOM 付の UTF-8 は VS Code と同じく iconv-lite-umd のデコードで読み，途中で終わる列の各バイトを U+FFFD の１単位と数える（BOM の無い同じ列は上限に届かない）
			(utf8 + b"#!" + b"\xe3\x81 " * 330 + b"python3", True),
			(utf8 + b"#!" + b"\xe3\x81 " * 331 + b"python3", False),
			(b"#!" + b"\xe3\x81 " * 331 + b"python3", True),
			(utf8 + b"#!" + b"\xf0\x9f\x98 " * 248 + b"python3", True),
			(utf8 + b"#!" + b"\xf0\x9f\x98 " * 249 + b"python3", False),
			(b"#!" + b"\xf0\x9f\x98 " * 249 + b"python3", True)
		)
		inputs: list[tuple[bytes, bool]] = [(head + b"\nalpha(1)\n", is_supported) for head, is_supported in heads]
		# UTF-16 も，BOM 又は先頭の NUL の配置から VS Code と同じく先頭行を読む
		for encoding, bom in ("UTF-16LE", b"\xff\xfe"), ("UTF-16BE", b"\xfe\xff"):
			for head, count, count_bare in (
				("#!/usr/bin/env python3", True, True),
				("#!" + " " * 991 + "python3", True, True),
				("#!" + " " * 992 + "python3", None, True),
				("#!" + " " * 993 + "python3", False, False)
			):
				text: bytes = (head + "\nalpha(1)\n").encode(encoding)
				if count is not None:
					inputs.append((bom + text, count))
				inputs.append((text, count_bare))
		paths: list[Path] = [directory / "heads" / f"tool{index:02}" for index in range(len(inputs))]
		for path, (src, _) in zip(paths, inputs):
			write_sources([path], src)
		result = run_process([str(binary), "-c", "--no-lint", *map(str, paths)], capture_output=True)
		reports: list[str] = result.stderr.decode().splitlines()
		for path, (src, is_supported) in zip(paths, inputs):
			# BOM が示すエンコーディングを受理しないか，其のエンコーディングとして不正な入力は，関連付が決まった後に見送る（整形仕様 11.3）
			is_unreadable: bool = src[:2] in (b"\xff\xfe", b"\xfe\xff") or src.startswith(utf8) and "\ufffd" in src.decode(errors="replace")
			require(
				(f"Error: unsupported file type: {path}" in reports) != is_supported and
				(f"[skip] {path}: unsupported encoding" in reports) == (is_supported and is_unreadable),
				(src[:80], is_supported, [line for line in reports if str(path) in line])
			)
		# 走査は関連付の無い大きなファイルも先頭行の分だけを読み，入力上限を超えても対象外として扱う
		scan: Path = directory / "scan"
		scan.mkdir()
		(scan / "alpha.py").write_bytes(b"alpha(1)\n")
		(scan / "long").write_bytes(("#!" + " " * 993 + "python3\nalpha(1)\n").encode())
		with (scan / "blob").open("wb") as blob:
			blob.truncate(0X1000000 + 0X100000)
		result = run_process([str(binary), "-c", "--no-lint", "--fail-on-skip", str(scan)], capture_output=True)
		require(not result.returncode and b"1 unchanged, 0 would change" in result.stdout and not result.stderr, result)
		# 後に登録した先頭行の関連付を優先し，Python の呼出へ JavaScript のセミコロンを補わない
		path = directory / "mixed"
		path.write_bytes(b"#! /usr/bin/env node python3\nalpha(1)\n")
		result = run_process([str(binary), "-c", "--no-lint", "--fail-on-skip", str(path)], capture_output=True)
		require(not result.returncode and b"1 unchanged" in result.stdout and not result.stderr, result)
		# ファイル名・拡張子の既知の関連付は先頭行より先に採る
		priority: Path = directory / "priority"
		priority.mkdir()
		paths = [priority / "alpha.py", priority / "Gemfile"]
		write_sources(paths, b"#! /usr/bin/env node\nalpha(1)\n")
		result = run_process([str(binary), "-c", "--no-lint", "--fail-on-skip", *map(str, paths)], capture_output=True)
		require(not result.returncode and b"2 unchanged" in result.stdout and not result.stderr, result)
		result = run_process([str(binary), "-c", "--no-lint", "--fail-on-skip", str(priority)], capture_output=True)
		require(not result.returncode and b"2 unchanged" in result.stdout and not result.stderr, result)
		# 関連付の無い先頭行・２行目の `#!`・語境界の無い名前・大小の違いは推測しない
		unknown: Path = directory / "unknown"
		unknown.mkdir()
		for index, first in enumerate(
			(
				b"alpha(1)",
				b"",
				b"#! /usr/bin/env mypython",
				b"#! /usr/bin/env python_suffix",
				b"#! /usr/bin/env rubyist",
				b"#! /usr/bin/env bunx",
				b"#! /usr/bin/env NODE",
				b"<?xml version=\"1.0\"?>",
				b"#cloud-config"
			)
		):
			(unknown / f"tool{index}").write_bytes(first + b"\n#! /usr/bin/env python3\nalpha(1)\n")
		# 対象外の言語への名前・拡張子の関連付も先頭行で覆さない
		write_sources(
			[unknown / name for name in ("alpha.txt", "Makefile", "Dockerfile.alpha", "compose.alpha.yaml")],
			b"#! /usr/bin/env python3\nalpha(1)\n"
		)
		paths = sorted(unknown.iterdir())
		result = run_process([str(binary), "-c", *map(str, paths)], capture_output=True)
		require(
			result.returncode == 1 and result.stderr.decode() ==
			"".join(f"Error: unsupported file type: {path}\n[notice] {path}: use --lang ID to format it anyway\n" for path in paths),
			result
		)
		result = run_process([str(binary), "-c", str(unknown)], capture_output=True)
		require(result.returncode == 1 and result.stderr == b"Error: no supported files found\n", result)
	print("first-line associations: named files, directories, precedence and extension entry OK")
	# 終了
	return

def verify_unassociated_paths(binary: Path, paths: Sequence[Path]) -> None:
	"""関連付の無いパスを名指では拒み，言語を明示すると整形する事を検査する
	パスの数 F・子プロセスの最大実行時間 T に対して O(F+T)
	引数：
		binary: フォーマッターの実行ファイル
		paths: 関連付の無いパス（終了時は空白を含む JSON の配列の儘にする）
	送出例外：
		AssertionError: 通知・終了コード・出力が手期待と異なる場合
		OSError: テストケースの作成又は子プロセスの起動に失敗した場合
		subprocess.TimeoutExpired: 子プロセスが時間上限を超えた場合
	"""
	# パス毎の拒否の通知と，明示した言語での整形の照合
	write_sources(paths, b"[ 1 ]\n")
	result: subprocess.CompletedProcess[bytes] = run_process([str(binary), "-w", *map(str, paths)], capture_output=True)
	require(
		result.returncode == 1 and result.stderr.decode() ==
		"".join(f"Error: unsupported file type: {path}\n[notice] {path}: use --lang ID to format it anyway\n" for path in paths) and
		all(path.read_bytes() == b"[ 1 ]\n" for path in paths),
		result
	)
	result = run_process([str(binary), "-w", "--lang", "json", *map(str, paths)], capture_output=True)
	require(not result.returncode and all(path.read_bytes() == b"[1]\n" for path in paths), result)
	write_sources(paths, b"[ 1 ]\n")
	# 終了
	return

def verify_filename_associations(binary: Path) -> None:
	"""ファイル名の関連付を，名指・走査・明示言語指定の各経路で検査する
	名前数 F・子プロセスの最大実行時間 T に対して O(F+T)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 言語・方言・出力又は終了コードが手期待と異なる場合
		OSError: テストケースの作成又は子プロセスの起動に失敗した場合
		subprocess.TimeoutExpired: 子プロセスが時間上限を超えた場合
	"""
	# 名前と出力の手期待（製品の表・実行結果を読み出して期待を作らない）
	cases: tuple[tuple[str, tuple[str, ...], bytes, bytes], ...] = (
		("cpp", ("x.h", "x.h.in", "x.hpp.in"), b"int  count;\n", b"int count;\n"),
		("php", ("x.ctp",), b"<?php\n\necho  1;\n", b"<?php echo 1;\n"),
		("javascript", ("jakefile",), b"alpha(1)\n", b"alpha(1);\n"),
		(
			"ruby",
			(
				"Gemfile",
				"appfile",
				"appraisals",
				"berksfile",
				"berksfile.lock",
				"brewfile",
				"capfile",
				"cheffile",
				"dangerfile",
				"deliverfile",
				"fastfile",
				"guardfile",
				"gymfile",
				"hobofile",
				"matchfile",
				"podfile",
				"puppetfile",
				"rakefile",
				"rantfile",
				"scanfile",
				"snapfile",
				"thorfile",
				"vagrantfile",
				"x.erb"
			),
			b"alpha(1)\n",
			b"alpha(1)\n"
		),
		("python", ("SConscript", "SConstruct", "x.rpy"), b"alpha(1)\n", b"alpha(1)\n"),
		(
			"json",
			(
				".babelrc",
				".bowerrc",
				".code-workspace",
				".ember-cli",
				".eslintrc",
				".hintrc",
				".jscsrc",
				".jsfmtrc",
				".jshintrc",
				".jslintrc",
				".swcrc",
				".vuerc",
				".watchmanconfig",
				"bun.lock",
				"composer.lock",
				"tsconfig.tsbuildinfo",
				"x.babelrc",
				"x.bowerrc",
				"x.code-profile",
				"x.code-workspace",
				"x.css.map",
				"x.eslintrc",
				"x.har",
				"x.hintrc",
				"x.ipynb",
				"x.js.map",
				"x.jscsrc",
				"x.jsfmtrc",
				"x.jshintrc",
				"x.jslintrc",
				"x.swcrc",
				"x.ts.map",
				"x.tsbuildinfo",
				"x.vuerc"
			),
			b"[ 1 ]\n",
			b"[1]\n"
		),
		(
			"html",
			("x.asp", "x.aspx", "x.ejs", "x.jshtm", "x.jsp", "x.rhtml", "x.volt"),
			b"<div   class=\"a\">x</div>\n",
			b"<div class=\"a\">x</div>\n"
		)
	)
	with tempfile.TemporaryDirectory(prefix="filename-associations-") as temp:
		dir: Path = Path(temp).resolve()
		for lang, names, src, expected in cases:
			# 完全一致・接尾辞・パターンの全てで大文字小文字を区別しない（綴りを区別しないファイルシステムの為に置場を分ける）
			group: Path = dir / lang
			paths: list[Path] = [group / name for name in names] + [group / "upper" / name.upper() for name in names]
			other: str = "ruby" if lang != "ruby" else "json"
			for override in [], ["--lang", lang], ["--lang", other]:
				write_sources(paths, src)
				result: subprocess.CompletedProcess[bytes] = (
					run_process([str(binary), "-w", "--no-lint", "--fail-on-skip", *override, *map(str, paths)], capture_output=True)
				)
				if other in override:
					require(
						result.returncode == 2 and result.stderr.decode() == "".join(
							f"Error: --lang conflicts with the file name or extension: {path}\n"
							f"[notice] {path}: omit --lang for files with a known name or extension\n" for path in paths
						),
						(lang, override, result)
					)
				else:
					require(not result.returncode and not result.stderr, (lang, override, result))
				for path in paths:
					require(path.read_bytes() == (src if other in override else expected), (path, override, path.read_bytes()))
			# ディレクトリー指定では明示言語に依らず各ファイルの名前で判定する
			result = run_process([str(binary), "-w", "--lang", "c", "--no-lint", "--fail-on-skip", str(group)], capture_output=True)
			require(
				not result.returncode and result.stderr ==
				f"[notice] {group}: --lang is ignored for directories; each file uses its name, extension, or first line\n".encode(),
				(lang, result)
			)
			# 走査から除くロックファイルは原文の儘とし，名指での整形とは区別する
			for path in paths:
				require(path.read_bytes() == (src if path.name.lower().endswith(".lock") else expected), (path, path.read_bytes()))
		# 関連付の無い名前は走査で無視し，名指では未知の言語として扱う
		unknown: Path = dir / "unknown"
		paths = [
			unknown / name for name in (
				".babelrc.jsonx",
				".code-snippets",
				".eslintrc.jsonx",
				"Snakefile",
				"gemfile.alpha",
				"tsconfig.jsonx",
				"x.code-snippets",
				"x.ember-cli",
				"x.sconstruct",
				"x.watchmanconfig"
			)
		]
		verify_unassociated_paths(binary, paths)
		# 既知の拡張子の１件だけを処理し，未知の名前を推測して収集しない
		(unknown / "alpha.json").write_bytes(b"[1]\n")
		result = run_process([str(binary), "-c", "--fail-on-skip", str(unknown)], capture_output=True)
		require(not result.returncode and b"1 unchanged, 0 would change" in result.stdout and not result.stderr, result)
		for path in unknown.iterdir():
			require(path.read_bytes() == (b"[1]\n" if path.name == "alpha.json" else b"[ 1 ]\n"), path)
		# 名前の一部が似て居るだけなら `.json` の既存の読みを使う
		paths = [dir / name for name in ("tsconfigx.json", "x.babel.config.json", "x.settings.json", "x.tsconfig.json")]
		write_sources(paths, b"[ 1 ]\n")
		result = run_process([str(binary), "-w", "--lang", "json", *map(str, paths)], capture_output=True)
		require(not result.returncode and all(path.read_bytes() == b"[1]\n" for path in paths), result)
		# `.h` は C++ の拡張子で，C の明示指定は食違として拒む（整形仕様 3.1，11.1）
		header: Path = dir / "cpp" / "x.h"
		result = run_process([str(binary), "-w", "--lang", "c", "--no-lint", str(header)], capture_output=True)
		require(result.returncode == 2 and header.read_bytes() == b"int count;\n", result)
		# VS Code 1.149.0 がパスのパターンで対応外の言語 `snippets`，`dotenv`，`dockerfile` へ関連付ける JSON は，名指・作業位置・走査に依らず対応外とする（整形仕様 3.2）
		user: Path = dir / "User"
		snippets: list[Path] = [
			user / "snippets" / "x.json",
			user / "profiles" / "p" / "snippets" / "x.json",
			dir / "upper" / "USER" / "SNIPPETS" / "X.JSON",
			dir / "conf" / "snippets-x.json",
			dir / "conf" / ".env.json",
			dir / "conf" / "Dockerfile.json"
		]
		verify_unassociated_paths(binary, snippets)
		for path in snippets:
			result = run_process([str(binary), "-w", path.name], cwd=path.parent, capture_output=True)
			require(result.returncode == 1 and path.read_bytes() == b"[ 1 ]\n", (path, result))
		# ファイル名の関連付はパターンより先に適用し，パターンに合わないパスは `.json` の読みを使う
		paths = [
			user / "snippets" / "tsconfig.json",
			user / "snippets" / "x.jsonc",
			user / "snippets" / "sub" / "x.json",
			user / "profiles" / "snippets" / "x.json",
			dir / "MyUser" / "snippets" / "x.json"
		]
		write_sources(paths, b"[ 1 ]\n")
		result = run_process([str(binary), "-w", "--no-lint", *map(str, paths)], capture_output=True)
		require(not result.returncode and all(path.read_bytes() == b"[1]\n" for path in paths), result)
		# 両方のパターンに合うパスは，長いパターン（`**/.github/hooks/*.json` の JSONC）を採る
		hooks: Path = dir / "repo" / ".github" / "hooks" / "snippets.json"
		hooks.parent.mkdir(parents=True)
		hooks.write_bytes(b"[ 1 ]\n")
		result = run_process([str(binary), "-w", "--no-lint", str(hooks)], capture_output=True)
		require(not result.returncode and hooks.read_bytes() == b"[1]\n", (hooks, result))
		# 走査は関連付で対応外のファイルを収集しない
		result = run_process([str(binary), "-c", "--fail-on-skip", str(user)], capture_output=True)
		require(not result.returncode and b"4 unchanged, 0 would change" in result.stdout and not result.stderr, result)
		for path in snippets[:2]:
			require(path.read_bytes() == b"[ 1 ]\n", path)
	# 名前の表へ移した接尾辞を，従来の言語名の別名としても使える（コメントを保ち，区切だけの末尾カンマを除く）
	for alias in "babelrc", "bowerrc", "eslintrc", "hintrc", "jscsrc", "jsfmtrc", "jshintrc", "jslintrc", "swcrc", "vuerc":
		result = run_process(
			[str(binary), "--stdin", "--lang", alias, "--no-lint", "--fail-on-skip"],
			input=b"// alpha\n[ 1, ]\n",
			capture_output=True
		)
		require(not result.returncode and result.stdout == b"// alpha\n[1]\n" and not result.stderr, (alias, result))
	# 途中に点を持つ拡張子と，点で始まらない拡張子も，先頭の点を除いた綴りで大小を問わず指定出来る（整形仕様 3.1，11.1）
	for alias, source, expected in (
		("Color-Theme.json", b"[ 1, ]\n", b"[1]\n"),
		("css.map", b"[ 1, ]\n", b"[1]\n"),
		("eslintrc.json", b"[ 1, ]\n", b"[1]\n"),
		("h.in", b"int  a;\n", b"int a;\n"),
		("hpp.in", b"int  a;\n", b"int a;\n"),
		("icon-theme.json", b"[ 1, ]\n", b"[1]\n"),
		("js.map", b"[ 1, ]\n", b"[1]\n"),
		("language-configuration.json", b"[ 1, ]\n", b"[1]\n"),
		("toolset.jsonc", b"[ 1, ]\n", b"[1]\n"),
		("ts.map", b"[ 1, ]\n", b"[1]\n")
	):
		result = run_process(
			[str(binary), "--stdin", "--lang", alias, "--no-lint", "--fail-on-skip"],
			input=source,
			capture_output=True
		)
		require(not result.returncode and result.stdout == expected and not result.stderr, (alias, result))
	# ファイルパスや先頭にドットを付けた指定を，拡張子の別名へ読み替えない
	for alias in ".json", "alpha/.eslintrc", "alpha\\.eslintrc", "x.eslintrc", ".h.in", "x.h.in":
		result = run_process([str(binary), "--stdin", "--lang", alias], input=b"[1]\n", capture_output=True)
		require(result.returncode == 2 and not result.stdout, (alias, result))
	print("filename associations: named files, directory scan, case folding, suffixes, patterns and overrides OK")
	# 終了
	return

def verify_directory_scan(binary: Path) -> None:
	"""ディレクトリーの走査の範囲と，名前に依る除外，部分整形だけの点検の終了コードを検査する
	実行時間 T に対して O(T)
	引数：
		binary: 検査する実行ファイル
	送出例外：
		AssertionError: 走査の範囲・整形結果・集計・終了コードが期待と異なる場合
		OSError: 参照するファイルの読み書き又は子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
	"""
	# 最上位だけの `build` と，全ての深さの `node_modules`・隠しディレクトリー・ロックファイルの除外（整形仕様 11.2）
	source: bytes = b"\xef\xbb\xbfint  a;\n"
	with tempfile.TemporaryDirectory(prefix="shaveformat-scan-") as temp:
		dir: Path = Path(temp).resolve() / "scan"
		included: list[Path] = [dir / "a.c", dir / "src/build/included.c"]
		excluded: list[Path] = [
			dir / "build/excluded.c",
			dir / "node_modules/excluded.c",
			dir / ".hidden/excluded.c",
			dir / "package-lock.json"
		]
		for path in *included, *excluded:
			path.parent.mkdir(parents=True, exist_ok=True)
			path.write_bytes(source)
		for options, code, summary in (
			(["--check", "--fail-on-skip"], 1, b"Formatting check: 0 unchanged, 2 would change, 0 partial,"),
			(["--write"], 0, b"Done. 2 formatted, 0 partial, 0 unchanged,"),
			(["--check", "--fail-on-skip"], 0, b"Formatting check: 2 unchanged, 0 would change, 0 partial,")
		):
			result: subprocess.CompletedProcess[bytes] = run_process([str(binary), *options, str(dir)], capture_output=True)
			require(result.returncode == code and summary in result.stdout, result)
			require(b", 4 path(s) excluded by name." in result.stdout, result)
		require(all(path.read_bytes() == b"int a;\n" for path in included), "the scan did not format the included files")
		require(all(path.read_bytes() == source for path in excluded), "the scan formatted an excluded file")
		# 変わる所の在る部分整形だけの点検の失敗（整形仕様 11.3）
		partial: Path = dir / "partial.rs"
		partial.write_bytes(b"fn f(){\n@\nlet _=value;}\n")
		result = run_process([str(binary), "--check", "--no-lint", str(partial)], capture_output=True)
		require(result.returncode == 1 and b"0 unchanged, 0 would change, 1 partial," in result.stdout, result)
	print("directory scan: recursion, excluded names and partial results OK")
	# 終了
	return

def verify_html_encoding_declarations(binary: Path) -> None:
	"""HTML の先頭の読みと解析中の宣言の一致を検査する
	入力の総長 B と実行時間 T に対して O(B+T)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 分類・原文保持・診断が期待と異なる場合
		OSError: 一時ファイルの作成又は実行に失敗した場合
		subprocess.TimeoutExpired: 実行が時間上限を超えた場合
	"""
	# 先頭範囲の後と，範囲の境を跨ぐ宣言を同じ読取条件で検査する
	# BOM を持つ入力は，BOM 無の出力で解析中の宣言に依り読みが変わる物も見送る（整形仕様 5.1）
	padding: bytes = b" " * 1100
	cases: list[tuple[bytes, bool]] = [
		(padding + b"<META CHARSET=\" Shift_JIS \">\n", True),
		(padding + b"<META CONTENT=\"text/html; CHARSET=Shift_JIS\" HTTP-EQUIV=\"Content-Type\">\n", True),
		(padding + b"<SCRIPT>const alpha = '<meta charset=\"shift_jis\">';</SCRIPT>\n", False),
		(padding + b"<meta charset=\"shift_jis\">\n", True),
		(padding + b"<meta charset=\"iso-8859-1\">\n", True),
		(padding + b"<meta charset=\"x-user-defined\">\n", True),
		(padding + b"<meta content=\"text/html; charset=shift_jis\" http-equiv=\"Content-Type\">\n", True),
		(padding + b"<meta http-equiv=\"Content-Type\" content=\"text/html; charset=shift_jis\">\n", True),
		(padding + b"<meta charset=\"unknown\" content=\"charset=shift_jis\" http-equiv=\"Content-Type\">\n", True),
		(padding + b"<meta charset=\"unknown\"><meta charset=\"shift_jis\">\n", True),
		(b"<body>" + padding + b"<meta charset=\"shift_jis\"></body>\n", True),
		(b" " * 1001 + b"<meta charset=Shift_JIS>", True),
		(padding + b"<script></script><meta charset=\"shift_jis\">\n", True),
		(
			b"<meta charset=\"unknown\" content=\"charset=utf-8\" http-equiv=\"Content-Type\">" + padding +
			b"<meta charset=\"shift_jis\">\n",
			False
		),
		(
			b"<meta charset=\"unknown\" content=\"charset=iso-8859-1\" http-equiv=\"Content-Type\">" + padding +
			b"<meta charset=\"utf-8\">\n",
			True
		),
		(padding + b"<style>alpha { color: red; }</style><meta charset=\"shift_jis\">\n", True),
		(b"<script>const alpha = '<meta charset=\"shift_jis\">';</script>\n", False),
		(b"<style>alpha::before { content: '<meta charset=\"shift_jis\">'; }</style>\n", False),
		(b"\xef\xbb\xbf" + padding + b"<meta content=\"charset=shift_jis\" http-equiv=\"Content-Type\">\n", True),
		(padding + b"<meta charset=\"utf-8\">\n", False),
		(padding + b"<meta charset=\"unicode-1-1-utf-8\">\n", False),
		(padding + b"<meta charset=\"utf-16\">\n", False),
		(padding + b"<meta charset=\"utf-16be\">\n", False),
		(padding + b"<meta content=\"charset=utf-16le\" http-equiv=\"Content-Type\">\n", False),
		(padding + b"<meta content=\"charset=shift_jis\">\n", False),
		(padding + b"<meta charset=\"unknown\" charset=\"shift_jis\">\n", False),
		(padding + b"<meta http-equiv=\"unknown\" http-equiv=\"Content-Type\" content=\"charset=shift_jis\">\n", False),
		(padding + b"<meta charset=\"utf-8\"><meta charset=\"shift_jis\">\n", False),
		(b"<meta charset=\"utf-8\">" + padding + b"<meta charset=\"shift_jis\">\n", False),
		(b"\xef\xbb\xbf" + padding + b"<meta charset=\"shift_jis\">\n", True),
		(padding + b"<!-- <meta charset=\"shift_jis\"> -->\n", False),
		(b"<!--" + padding + b"<meta charset=\"shift_jis\"> -->\n", False),
		(padding + b"<script>const alpha = '<meta charset=\"shift_jis\">';</script>\n", False),
		(b"<script>const alpha = '" + padding + b"<meta charset=\"shift_jis\">';</script>\n", False),
		(padding + b"<style>alpha::before { content: '<meta charset=\"shift_jis\">'; }</style>\n", False),
		(padding + b"<div title='<meta charset=\"shift_jis\">'></div>\n", False),
		(padding + b"<textarea><meta charset=\"shift_jis\"></textarea>\n", False),
		(padding + b"<title><meta charset=\"shift_jis\"></title>\n", False),
		# 二重のエスケープで終わりを親の文法から確定出来ない `script` は其の終了タグ迄を保護し，後の要素を整形する（整形仕様 5.6）
		(padding + b"<script><!--<script></script><meta charset=\"shift_jis\">--></script>\n<p>alpha</p>\n", False)
	]
	with tempfile.TemporaryDirectory(prefix="shaveformat-html-encoding-") as directory:
		path: Path = Path(directory).resolve() / "alpha.html"
		for idx, (src, should_skip) in enumerate(cases):
			for strict in [], ["--fail-on-skip"]:
				result: subprocess.CompletedProcess[bytes] = (
					run_process([str(binary), "--stdin", "--lang", "html", "--no-lint", *strict], input=src, capture_output=True)
				)
				if should_skip:
					require(result.returncode == bool(strict) and result.stdout == src, (idx, result))
					require(result.stderr == b"[skip] <stdin>: unsupported encoding\n", (idx, result.stderr))
				else:
					require(not result.returncode and b"[skip]" not in result.stderr, (idx, result))
			# 書込の入口でも見送時は全バイトを保持し，同じ理由を返す（整形仕様 11.3 の対処の表に無い失敗は対処を出さない）
			if should_skip:
				path.write_bytes(src)
				result = run_process([str(binary), "-w", "--no-lint", str(path)], capture_output=True)
				label: bytes = str(path).encode()
				require(not result.returncode and path.read_bytes() == src, (idx, result))
				require(result.stderr == b"[skip] " + label + b": unsupported encoding\n", (idx, result.stderr))
	print("HTML encoding declarations: matching, conflicting, BOM and inert text OK")
	# 終了
	return

def verify_entry_consistency(binary: Path) -> None:
	"""入力・埋込・方言・通知が入力経路と静的解析の有無で変わらない事を検査する
	テストケース数 F・フォーマッターの最大実行時間 T・原文長 B に対して O(F(T+B))
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 出力・分類・通知又は原本保持が仕様と異なる場合
		OSError: 一時テストケースの作成又は実行に失敗した場合
		subprocess.TimeoutExpired: 実行が時間の上限を超えた場合
		subprocess.CalledProcessError: 呼び出した子プロセスが非零の終了値を返す場合
	"""
	observed: Path = binary.with_name("shavefmt_observed" + binary.suffix)
	# 部分整形と原文保持の契約の検査
	# 期待する分類と本文は原文と整形仕様 3.1, 5.1, 5.6, 9.1, 11.3, 12.2 から定める
	cases: list[tuple[str, str, bytes, int, bytes]] = [
		("js", "partial", b"let  x = 1;\nlet y = ;\n", 3, b"formatting is partial"),
		("html", "partial.html", b"<script>let x = ;</script>\n<p>a</p>\n", 3, b"Embedded code"),
		("html", "module.html", b"<script type=\"module\">let a = 1; a <!-- b</script>\n", 1, b""),
		("html", "classic.html", b"<script>let a = 1; a <!-- b</script>\n", 1, b""),
		("html", "mime.html", b"<script type=\"text/javascript\">let a = 1; a <!-- b</script>\n", 1, b"")
	]
	with tempfile.TemporaryDirectory(prefix="shaveformat-input-review-") as temp:
		dir: Path = Path(temp).resolve()
		for lang, name, src, classification, msg in cases:
			path: Path = dir / name
			path.write_bytes(src)
			for lint_args in [], ["--no-lint"]:
				stdin_result: subprocess.CompletedProcess[bytes] = (
					run_process([str(binary), "--stdin", "--lang", lang, *lint_args], input=src, capture_output=True)
				)
				require(not stdin_result.returncode, (name, stdin_result))
				observation: subprocess.CompletedProcess[bytes] = (
					run_process([str(observed), "--stdin", "--lang", lang, *lint_args], input=src, capture_output=True)
				)
				require(
					re.findall(rb"^\[classification\] (\d+)$", observation.stderr, re.M) == [str(classification).encode()],
					observation.stderr
				)
				require(msg.lower() in stdin_result.stderr.lower(), (name, stdin_result.stderr))
				# 古典スクリプトの `<!--` は行の終わり迄のコメント，モジュールでは演算子の並び（ECMAScript の言語仕様の附属書 B.1.1）
				if classification == 1:
					require(
						(b"a < !--b;" if name == "module.html" else b"a; // b\n") in stdin_result.stdout and
						b"Embedded code was left as is" not in stdin_result.stderr,
						stdin_result
					)
				# 同じ入力の入口間の一致を比較する（出力から正解の本文を生成しない）
				stdin_warnings: list[bytes] = re.findall(rb"^\[warn\] .*?:(\d+:\d+: .*)$", stdin_result.stderr, re.M)
				for entry in [], ["-c"], ["--diff"]:
					result: subprocess.CompletedProcess[bytes] = (
						run_process([str(binary), "--lang", lang, *lint_args, *entry, str(path)], capture_output=True)
					)
					require(result.returncode in (0, 1) and msg.lower() in result.stderr.lower(), (name, entry, result))
					observation = run_process([str(observed), "--lang", lang, *lint_args, *entry, str(path)], capture_output=True)
					require(
						re.findall(rb"^\[classification\] (\d+)$", observation.stderr, re.M) == [str(classification).encode()],
						observation.stderr
					)
					require(re.findall(rb"^\[warn\] .*?:(\d+:\d+: .*)$", result.stderr, re.M) == stdin_warnings, (entry, result.stderr))
					if entry == ["-c"] and classification == 3:
						require(b"1 partial" in result.stdout, result.stdout)
					require(path.read_bytes() == src, "a read-only entry changed the input")
			# 書戻も同じ部分整形を返し，完全整形に分類し直さない
			if classification == 3:
				written: subprocess.CompletedProcess[bytes] = (
					run_process([str(binary), "--write", "--lang", lang, "--no-lint", str(path)], capture_output=True)
				)
				require(not written.returncode and b"formatting is partial" in written.stderr, written)
				require(path.read_bytes() == stdin_result.stdout, "write and stdin produced different partial text")
		# 明示した方言・読みの目標と既知の拡張子の矛盾は使用法の誤り（整形仕様 3.2）
		for lang, name, src in (
			("mjs", "conflict.cjs", b"a <!-- b\n"),
			("mts", "conflict.cts", b"let rows = await (load(\"a\"));\n"),
			("cts", "conflict.mts", b"let rows = await (load(\"a\"));\n"),
			("tsx", "conflict.ts", b"const x = <div>hi</div>;\n"),
			("scss", "conflict.css", b"a { color: red; // note\n}\n")
		):
			path: Path = dir / name
			path.write_bytes(src)
			for entry in [], ["-c"], ["--diff"], ["-w"]:
				for lint_args in [], ["--no-lint"]:
					result: subprocess.CompletedProcess[bytes] = (
						run_process([str(binary), "--lang", lang, *entry, *lint_args, str(path)], capture_output=True)
					)
					require(result.returncode == 2 and not result.stdout and b"conflicts with the file name or extension" in result.stderr, result)
					require(path.read_bytes() == src, "a conflicting dialect changed the input")
		# JSON の全ての入力経路は同じ読みでコメントを受理し，JSON と JSONC の何方の明示も受理する
		src: bytes = b"{\n// comment\n\"a\": 1\n}\n"
		paths: list[Path] = [
			dir / name for name in (".babelrc", "data.geojson", "data.json", "data.jsonc", "data.jsonld", "data.webmanifest")
		]
		for override in [], ["--lang", "json"], ["--lang", "jsonc"]:
			for entry, code in ([], 0), (["-c"], 1), (["--diff"], 0), (["-w"], 0):
				write_sources(paths, src)
				result = run_process([str(binary), *override, *entry, "--no-lint", *map(str, paths)], capture_output=True)
				require(
					result.returncode == code and
					result.stderr == (b"Done. 6 would be formatted, 0 partial, 0 unchanged, 0 skipped.\n" if entry == ["--diff"] else b""),
					result
				)
				# 改行の位置はコメントに依らず決まる為，１行に収まる本体の中の独立コメントは其の行の前へ置く（整形仕様 8.5）
				for path in paths:
					require(
						path.read_bytes() == (b"// comment\n{\"a\": 1}\n" if entry == ["-w"] else src),
						(path, override, entry, path.read_bytes())
					)
		# 目標未指定の `.js` では明示した `Module` を使い，型無の埋込 `Script` と区別する
		path = dir / "explicit.js"
		path.write_bytes(b"a <!-- b\n")
		result = run_process([str(binary), "--lang", "mjs", "--diff", str(path)], capture_output=True)
		require(b"@@ -1,1 +1,1 @@\n-a <!-- b\n+a < !--b;\n" in result.stdout and b"[skip]" not in result.stderr, result)
		# `import` / `export` が無くても拡張子で確定した `Module` と，最上位の束縛を他のスクリプトと共有しない CommonJS の最上位を不変化する（整形仕様 3.1，6.3）
		lexical_src: bytes = b"let answer = 1;\nuse(answer);\n"
		for goal, spelling in ("mjs", b"const answer = 1;"), ("cjs", b"const answer = 1;"), ("js", b"let answer = 1;"):
			goal_path: Path = dir / ("binding." + goal)
			goal_path.write_bytes(lexical_src)
			for lint_args in [], ["--no-lint"]:
				stdin_goal: subprocess.CompletedProcess[bytes] = (
					run_process([str(binary), "--stdin", "--lang", goal, *lint_args], input=lexical_src, capture_output=True)
				)
				require(not stdin_goal.returncode and stdin_goal.stdout.startswith(spelling + b"\n"), stdin_goal)
				file_goal: subprocess.CompletedProcess[bytes] = (
					run_process([str(binary), "--lang", goal, *lint_args, str(goal_path)], capture_output=True)
				)
				require(not file_goal.returncode and goal_path.read_bytes() == lexical_src, file_goal)
				# 書き戻したコピーの本文は標準入力の結果と同じ（整形仕様 12.2 の入口間の同一結果）
				written_path: Path = dir / ("written." + goal)
				written_path.write_bytes(lexical_src)
				written_goal: subprocess.CompletedProcess[bytes] = (
					run_process([str(binary), "--lang", goal, "-w", *lint_args, str(written_path)], capture_output=True)
				)
				require(not written_goal.returncode and written_path.read_bytes() == stdin_goal.stdout, written_goal)
				written_path.unlink()
			goal_path.unlink()
		# TypeScript の `.mts` はモジュール，`.cts` は CommonJS の為，最上位の束縛を不変化し，目標の定まらない `.ts` は共有する（整形仕様 3.1，6.3）
		typed_src: bytes = b"let answer: number = 1;\nuse(answer);\n"
		typed_goals: list[tuple[str, bytes]] = [
			("mts", b"const answer: number = 1;"),
			("cts", b"const answer: number = 1;"),
			("ts", b"let answer: number = 1;")
		]
		for goal, spelling in typed_goals:
			typed_goal: subprocess.CompletedProcess[bytes] = (
				run_process([str(binary), "--stdin", "--lang", goal, "--no-lint"], input=typed_src, capture_output=True)
			)
			require(not typed_goal.returncode and typed_goal.stdout.startswith(spelling + b"\n"), typed_goal)
			typed_path: Path = dir / ("typed." + goal)
			typed_path.write_bytes(typed_src)
			typed_file: subprocess.CompletedProcess[bytes] = (
				run_process([str(binary), "--lang", "typescript", "-w", "--no-lint", str(typed_path)], capture_output=True)
			)
			require(not typed_file.returncode and typed_path.read_bytes() == typed_goal.stdout, typed_file)
			typed_path.unlink()
		# 改行・BOM の通知は実際に書き換えた表現だけ（整形仕様 5.1，11.3）
		normalizations: list[tuple[str, str, bytes, tuple[bytes, ...], tuple[bytes, ...]]] = [
			("json", "bom.json", b"\xef\xbb\xbf{ \"x\" : 1 }\r\n", (b"UTF-8 BOM", b"CRLF line endings"), ()),
			("json", "mixed.json", b"{\r\n\"x\": 1\n}\r\n", (b"mixes CRLF and LF",), ()),
			("js", "literal.js", b"const s = `a\rb`;\n", (), (b"CR-only",)),
			("js", "literal_crlf.js", b"const s = `a\r\nb`;\n", (), (b"line endings",)),
			("js", "lone.js", b"let x = 1;\rlet y = 2;\r", (b"CR-only",), ()),
			("js", "unicode.js", "let x = 1;\u2028let y = 2;\n".encode(), (b"Unicode line separators",), ()),
			("html", "embedded_crlf.html", b"<script>let x = 1;\r\n</script>\n", (b"mixes CRLF and LF",), ())
		]
		for lang, name, src, required, forbidden in normalizations:
			path = dir / name
			path.write_bytes(src)
			for lint_args in [], ["--no-lint"]:
				for entry in ["--stdin"], [], ["-c"], ["--diff"]:
					command: list[str] = [str(binary), "--lang", lang, *lint_args, *entry]
					if entry != ["--stdin"]:
						command.append(str(path))
					result = run_process(command, input=src if entry == ["--stdin"] else None, capture_output=True)
					require(result.returncode in (0, 1) and b"[skip]" not in result.stderr and b"Error:" not in result.stderr, result)
					for notice in required:
						require(result.stderr.count(notice) == 1, (name, notice, result.stderr))
					for notice in forbidden:
						require(notice not in result.stderr, (name, notice, result.stderr))
					if entry == ["--stdin"] and not required:
						require(b"\r" in result.stdout, ("a literal lost CR", result))
				require(path.read_bytes() == src, "normalisation notices changed a read-only input")
		# ファイルの入力経路でも宣言の値を指し，原文を保持する
		for name, src, position in (
			("encoding.rb", b"#!/usr/bin/env ruby\r\n# coding: nonexistent\r\nx=1\r\n", b"2:11"),
			("encoding.py", b"# coding: nonexistent\nx=1\n", b"1:11")
		):
			path = dir / name
			path.write_bytes(src)
			for entry in [], ["-c"], ["--diff"], ["-w"]:
				result = run_process([str(binary), *entry, "--no-lint", str(path)], capture_output=True)
				label: bytes = str(path).encode() + b":" + position
				expected: bytes = b"[skip] " + label + b": unsupported encoding\n"
				if entry == ["--diff"]:
					expected += b"Done. 0 would be formatted, 0 partial, 0 unchanged, 1 skipped.\n"
				require(not result.returncode and result.stderr == expected and path.read_bytes() == src, result)
	# NUL の周期はエンコーディングの根拠にせず，文字列の値を文法と最終検証で保つ
	for src, expected in (
		(b"\"" + b"\0a" * 15 + b"\0\"\n", b"\"" + b"\0a" * 15 + b"\0\"\n"),
		(b"\"" + b"\0\0\0a" * 7 + b"\0\0\0\"\n  ", b"\"" + b"\0\0\0a" * 7 + b"\0\0\0\"\n")
	):
		for bom in b"", b"\xef\xbb\xbf":
			result = run_process(
				[str(binary), "--stdin", "--lang", "ruby", "--no-lint", "--fail-on-skip"],
				input=bom + src,
				capture_output=True
			)
			require(not result.returncode and result.stdout == expected and b"[skip]" not in result.stderr, result)
	# BOM で確定する対応外の入力は引き続き拒否する
	for src in b"\xff\xfea\0", b"\xfe\xff\0a", b"\xff\xfe\0\0a\0\0\0", b"\0\0\xfe\xff\0\0\0a":
		result = run_process([str(binary), "--stdin", "--lang", "ruby", "--no-lint", "--fail-on-skip"], input=src, capture_output=True)
		require(result.returncode == 1 and result.stdout == src and b"unsupported encoding" in result.stderr, result)
	# Ruby の文字列の不透明なバイトは受理する位置の外の為，其のバイトを含む最小のノードを保護して部分整形とする（整形仕様 5.1.1，5.4）
	result = run_process(
		[str(binary), "--stdin", "--lang", "ruby", "--no-lint", "--fail-on-skip"],
		input=b"\"\xff\"\n",
		capture_output=True
	)
	require(
		not result.returncode and result.stdout == b"\"\xff\"\n" and b"formatting is partial" in result.stderr and
		b"input syntax error" in result.stderr,
		result
	)
	# PHP と ERB は BOM をエンコーディングの指定と見做さず，UTF-8 の BOM を地の文の内容として残し，其の他の BOM のバイトを不透明な文字として読む（整形仕様 5.1.1）
	boms: tuple[bytes, ...] = (
		b"\xef\xbb\xbf",
		b"\xef\xbb\xbf\xef\xbb\xbf",
		b"\xff\xfe",
		b"\xfe\xff",
		b"\xff\xfe\0\0",
		b"\0\0\xfe\xff",
		b"\xff\xfetext "
	)
	for lang, src, expected in ("php", b"<?php echo  1;\n", b"<?php echo 1;\n"), ("erb", b"<%=x%>\n", b"<%= x %>\n"):
		for bom in boms:
			result = run_process(
				[str(binary), "--stdin", "--lang", lang, "--no-lint", "--fail-on-skip"],
				input=bom + src,
				capture_output=True
			)
			require(not result.returncode and result.stdout == bom + expected and not result.stderr, result)
	# 宣言の値だけが対応外なら，原文の値の位置を報告する（整形仕様 11.3 の対処の表に無い為，対処は出さない）
	for lang, src, position in (
		("ruby", b"#!/usr/bin/env ruby\r\n# coding: nonexistent\r\nx=1\r\n", b"2:11"),
		("python", b"# coding: nonexistent\nx=1\n", b"1:11")
	):
		for strict in [], ["--fail-on-skip"]:
			result = run_process([str(binary), "--stdin", "--lang", lang, "--no-lint", *strict], input=src, capture_output=True)
			label: bytes = b"<stdin>:" + position
			expected: bytes = b"[skip] " + label + b": unsupported encoding\n"
			require(result.returncode == bool(strict) and result.stdout == src and result.stderr == expected, result)
	# 単独の CR は物理行の境界と読み，ヘッダー名を閉じずに終えた入力のエラーとして部分整形にする（整形仕様 5.1.1，5.4）
	# 行継続はトークン化の前に除き，ヘッダー名を分けない
	for lang in "c", "cpp", "h":
		for src, expected, is_partial in (
			(b"#include <alpha\r@interface>\n", b"#include <alpha\n\n@interface>\n", True),
			(b"#include <alpha\r@interface>\r", b"#include <alpha\n\n@interface>\n", True),
			(b"#inc\\\r\nlude <al\\\r\npha>\r", b"#include <alpha>\n", False)
		):
			result = run_process([str(binary), "--stdin", "--lang", lang, "--no-lint"], input=src, capture_output=True)
			require(not result.returncode and result.stdout == expected and b"[skip]" not in result.stderr, (lang, src, result))
			require((b"formatting is partial" in result.stderr) == is_partial, (lang, src, result.stderr))
	# 空行とコメントだけの行は深さ超過の連続範囲を切らず，最初のコードトークンだけを報告する（整形仕様 9.2）
	# 実装を持つメソッドで全ての型の本体を展開させ，生成するインデントの深さをネストした数と揃える
	for count, expected_count in (32, 0), (33, 1):
		src_text: str = "".join("\t" * depth + f"class A{depth} {{\n" for depth in range(count))
		src_text += "\t" * count + "int x = 1;\n\n"
		src_text += "\t" * count + "/** 写し */\n" + "\t" * count + "void y() {}\n"
		src_text += "".join("\t" * depth + "}\n" for depth in reversed(range(count)))
		result = run_process([str(binary), "--stdin", "--lang", "java"], input=src_text.encode(), capture_output=True)
		require(not result.returncode and b"[skip]" not in result.stderr, result)
		depth_warnings: list[tuple[bytes, bytes]] = (
			re.findall(rb"^\[warn\] <stdin>:(\d+):(\d+): Violation: Nesting depth", result.stderr, re.M)
		)
		require(len(depth_warnings) == expected_count, result.stderr)
		if depth_warnings:
			row: int = int(depth_warnings[0][0]) - 1
			col: int = int(depth_warnings[0][1]) - 1
			require(result.stdout.split(b"\n")[row][col:].startswith(b"int x"), (row, col, result.stdout))
	# 名前の無い仮引数をシグネチャ順で報告し，`void` と `...` を仮引数に数えない（整形仕様 9.2.3，9.2.4）
	for lang in "c", "cpp":
		param_src: bytes = (
			b"/** result */\nint Foo(int, /* marker */ int Second) { return Second; }\n" +
			b"/** end */\nvoid End(void) {}\n/** variadic */\nvoid Variadic(int First, ...) {}\n"
		)
		result = run_process([str(binary), "--stdin", "--lang", lang], input=param_src, capture_output=True)
		require(not result.returncode and b"[skip]" not in result.stderr, result)
		require(result.stderr.count(b"missing a description for parameter #1") == 1, result.stderr)
		require(result.stderr.count(b"missing a description for parameter 'Second'") == 1, result.stderr)
		require(result.stderr.count(b"missing a description for parameter #") == 1, result.stderr)
	# `Main` は並列の整形結果を，パスの辞書順で定めた収集順で表示する（明示の順 `z`，`a` に依らない，整形仕様 10.3）
	with tempfile.TemporaryDirectory(prefix="shaveformat-observation-review-") as temp:
		dir = Path(temp).resolve()
		first: Path = dir / "z.c"
		second: Path = dir / "a.c"
		first.write_bytes(b"int z;\n")
		second.write_bytes(b"int a;\n")
		result = run_process(
			[str(binary.with_name("shavefmt_observed" + binary.suffix)), "--no-lint", str(first), str(second)],
			capture_output=True
		)
		require(not result.returncode, result)
		lines: list[bytes] = [bytes.fromhex(line.decode()) for line in re.findall(rb"^\[layout\] (.*)$", result.stderr, re.M)]
		require(lines == [b"int a;", b"int z;"], result.stderr)
	# 終了
	return

def verify_path_encoding(binary: Path) -> None:
	"""Windows の処理系の名前で対象を判定し，必要な変換の失敗だけを一貫して報告する事を確認する
	固定件数のパス長 P と外部処理の時間 T に対し O(P + T)
	引数：
		binary: 検査するフォーマッター
	送出例外：
		AssertionError: 除外・通知・終了状態又は原文の保持が期待と異なる場合
		OSError: 検査する名前の作成又は実行ファイルの起動に失敗する場合
		subprocess.TimeoutExpired: 外部処理が時間上限を超えた場合
	"""
	# ワイド文字列の入口の対応環境の確認
	# POSIX はワイド文字列からの変換を持たない為，此の検査は Windows だけで行う
	if os.name != "nt":
		# ワイド文字列の入口を持たない環境の返戻
		return
	with tempfile.TemporaryDirectory(prefix="shaveformat-path-encoding-") as directory:
		root: Path = Path(directory).resolve()
		good: Path = root / "good.cpp"
		good.write_bytes(b"int X;\n")
		(root / "bad\ud800.png").write_bytes(b"opaque")
		(root / "bad\ud800.min.js").write_bytes(b"let  x=1;\n")
		hidden: Path = root / ".\ud800"
		hidden.mkdir()
		(hidden / "hidden.cpp").write_bytes(b"int  X;\n")
		for mode in "--check", "--diff":
			result: subprocess.CompletedProcess[bytes] = run_process([str(binary), mode, "--no-lint", str(root)], capture_output=True)
			summary_output: bytes = result.stderr if mode == "--diff" else result.stdout
			require(not result.returncode and summary_output.endswith(b", 2 path(s) excluded by name.\n"), result)
			require(not (result.stdout if mode == "--diff" else result.stderr), result)
		invalid: Path = root / "bad\ud800.cpp"
		invalid.write_bytes(b"int  X;\n")
		label: bytes = str(invalid).replace("\ud800", "\\uD800").encode()
		expected: bytes = b"Error: cannot read filesystem path: " + label + b"\n"
		# 起動引数の変換の失敗は，起動時に通知して原本を保持する
		result = run_process([str(binary), "--check", "--no-lint", str(invalid)], capture_output=True)
		require(result.returncode == 1 and result.stderr == expected and invalid.read_bytes() == b"int  X;\n", result)
		# 走査中の変換の失敗だけを読込失敗にし，兄弟の書戻を止めない
		for mode in "--check", "--write":
			good.write_bytes(b"int  X;\n")
			result = run_process([str(binary), mode, "--no-lint", str(root)], capture_output=True)
			lines: list[bytes] = result.stderr.splitlines()
			require(result.returncode == 1 and len(lines) == 2 and lines[0].startswith(b"Error reading: " + label + b": "), result)
			require(lines[1] == b"[notice] " + label + b": verify read access and retry after concurrent changes stop", result)
			summary: bytes = (
				b"Formatting check: 0 unchanged, 1 would change, 0 partial, 0 skipped (not ch"
				b"ecked), 0 failed, 0 warning(s), 2 path(s) excluded by name.\n" if
				mode == "--check" else
				b"Done. 1 formatted, 0 partial, 0 unchanged, 0 skipped, 1 path(s) could not be read, 2 path(s) excluded by name.\n"
			)
			require(result.stdout.endswith(summary) and invalid.read_bytes() == b"int  X;\n", result)
			require(good.read_bytes() == (b"int  X;\n" if mode == "--check" else b"int X;\n"), result)
		invalid.unlink()
		# ワイド文字の枝名を相対パスから表示し，ファイル名の変換例外も要約を失わせない
		branch: Path = root / "branch\ud800"
		branch.mkdir()
		for nested, excluded_count in ("", b"2"), ("alpha\udc00", b"4"):
			parent: Path = branch / nested
			if nested:
				parent.mkdir()
				(parent / "alpha.png").write_bytes(b"opaque")
				(parent / "alpha.min.js").write_bytes(b"let  x=1;\n")
				(parent / ".alpha").mkdir()
				(parent / ".alpha" / "hidden.cpp").write_bytes(b"int  X;\n")
			inside: Path = parent / "inside.cpp"
			inside.write_bytes(b"int  Y;\n")
			label = ("." + os.sep + str(inside.relative_to(root))).replace("\ud800", "\\uD800").replace("\udc00", "\\uDC00").encode()
			for mode in "--check", "--write":
				good.write_bytes(b"int  X;\n")
				result = run_process([str(binary), mode, "--no-lint", "."], cwd=root, capture_output=True)
				lines = result.stderr.splitlines()
				require(result.returncode == 1 and len(lines) == 2 and lines[0].startswith(b"Error reading: " + label + b": "), result)
				require(lines[1] == b"[notice] " + label + b": verify read access and retry after concurrent changes stop", result)
				summary = (
					b"Formatting check: 0 unchanged, 1 would change, 0 partial, 0 skipped (not checked), 0 failed, 0 warning(s), " if
					mode == "--check" else
					b"Done. 1 formatted, 0 partial, 0 unchanged, 0 skipped, 1 path(s) could not be read, "
				) + excluded_count + b" path(s) excluded by name.\n"
				require(result.stdout.endswith(summary) and inside.read_bytes() == b"int  Y;\n", result)
				require(good.read_bytes() == (b"int  X;\n" if mode == "--check" else b"int X;\n"), result)
				require(not list(root.rglob(".shavefmt-*")), result)
				if nested:
					require((parent / "alpha.png").read_bytes() == b"opaque", result)
					require((parent / "alpha.min.js").read_bytes() == b"let  x=1;\n", result)
					require((parent / ".alpha" / "hidden.cpp").read_bytes() == b"int  X;\n", result)
			inside.unlink()
	# 終了
	return

def verify_reports_and_aliases(binary: Path) -> None:
	"""差分・別名・診断・並列の回帰を仕様から検査する
	テストケース総長 B と実行時間 T に対して O(B+T)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 分類・通知・内容が仕様と異なる場合
		OSError: 一時テストケースの作成又は実行に失敗した場合
		subprocess.TimeoutExpired: 実行が時間上限を超えた場合
		subprocess.CalledProcessError: 呼び出した子プロセスが非零の終了値を返す場合
	"""
	# 入力の取得中のサイズ超過も，受理の見送と同じ理由を出し原文を返す（整形仕様 11.3 の対処の表に無い為，対処は出さない）
	oversized_input: bytes = b" " * 0X1000001
	for entry_args, expected_exit in ([], 0), (["--fail-on-skip"], 1):
		result: subprocess.CompletedProcess[bytes] = (
			run_process([str(binary), "--stdin", "--lang", "json", *entry_args], input=oversized_input, capture_output=True)
		)
		require(result.returncode == expected_exit and result.stdout == oversized_input, result.stderr)
		require(result.stderr == b"[skip] <stdin>: input exceeds size limit\n", result.stderr)
	del oversized_input
	# 静的解析の同一行の参照記号と，ドキュメント同期の多数の項目を線形に処理する
	for lang, src, lint_args in (
		("c", "// 規約 " + "§" * 80000 + "\nint x;\n", []),
		(
			"c",
			"/**\n * Summary\n" + "".join(" * @param a%d text\n" % idx for idx in range(8000)) + " */\nvoid f(" +
			", ".join("int a%d" % idx for idx in range(8000)) + ") {\n}\n",
			["--no-lint"]
		)
	):
		result = run_process(
			[str(binary), "--stdin", "--lang", lang, "--chars", "0", *lint_args],
			input=src.encode(),
			capture_output=True,
			timeout=10
		)
		require(not result.returncode and b"[skip]" not in result.stderr, result.stderr[:400])
	# パーサーの制限で出る `ERROR` を入力エラーと断定せず，未閉じの文字列・終了タグの無い埋込・JSON の文法違反は入力エラーと表示する
	for lang, src, msg, location in (
		("cpp", b"#if __has_include_next(<vector>)\nint a;\n#endif\n", b"parser recognition failed", None),
		("js", b"const value = \"unterminated\n", b"input syntax error", None),
		("json", b"1\n2\n", b"input syntax error", b"<stdin>:2:1:"),
		("json", b"{a:1}\n", b"input syntax error", b"<stdin>:1:2:"),
		("json", b"[1,2\n", b"input syntax error", b"<stdin>:1:5:"),
		("go", b"package p\n\vvar x int\n", b"input syntax error", b"<stdin>:2:1:"),
		("html", b"<p>alpha</p>\n<script><!--<script></script>\n<p>beta</p>\n", b"input syntax error", b"<stdin>:2:1:"),
		("html", b"<script>alpha();\n", b"input syntax error", b"<stdin>:1:1:")
	):
		result = run_process([str(binary), "--stdin", "--lang", lang, "--no-lint"], input=src, capture_output=True)
		require(not result.returncode and msg in result.stderr.lower(), result.stderr)
		reason_lines: list[bytes] = [line for line in result.stderr.splitlines() if line.startswith((b"[skip]", b"[warn]"))]
		parse_notices: list[bytes] = [
			line for line in result.stderr.splitlines() if line.startswith(b"[notice]") and msg in line.lower()
		]
		require(len(parse_notices) == 1, "parse cause or remedy was duplicated")
		require(
			all(b"; correct" not in line and b"; verify" not in line and msg not in line.lower() for line in reason_lines),
			result.stderr
		)
		if b"[skip]" in result.stderr:
			require(any(line.endswith(b"parser could not read the source") for line in reason_lines), result.stderr)
		else:
			require(
				any(line.endswith(b"Parser could not read part of the source; formatting is partial") for line in reason_lines),
				result.stderr
			)
		require(re.search(rb"<stdin>:[0-9]+:[0-9]+:", result.stderr), result.stderr)
		require(location is None or location in result.stderr, ("input syntax error lost its actual position", result.stderr))
	# 独立した先頭値を残す部分整形は，BOM 無・LF の出力位置を通知する
	located_src: bytes = b"\xef\xbb\xbf1 2\r\n"
	for extra in (), ("--fail-on-skip",):
		located_result: subprocess.CompletedProcess[bytes] = (
			run_process([str(binary), "--stdin", "--lang", "json", "--no-lint", *extra], input=located_src, capture_output=True)
		)
		require(not located_result.returncode and located_result.stdout == b"1 2\n", located_result)
		require(b"[skip]" not in located_result.stderr and b"formatting is partial" in located_result.stderr, located_result)
		require(b"<stdin>:1:3: input syntax error" in located_result.stderr, located_result)
	# 独立した値の無い全体保護だけは，BOM，CRLF と原文の位置を保持する
	protected_src: bytes = b"\xef\xbb\xbf\"\\q\"\r\n"
	protected_result: subprocess.CompletedProcess[bytes] = (
		run_process([str(binary), "--stdin", "--lang", "json", "--no-lint"], input=protected_src, capture_output=True)
	)
	require(not protected_result.returncode and protected_result.stdout == protected_src, protected_result)
	require(
		b"[skip]" in protected_result.stderr and b"<stdin>:1:6: input syntax error" in protected_result.stderr,
		protected_result
	)
	# 既存の反復 BOM の入力を全ての拒否経路と，内容保持の見送へ通す
	repeated_bom: bytes = (ROOT / "test_data/golden/c/bom_repeated.in").read_bytes()
	for lang in "c", "h", "cpp", "java", "python", "json":
		for count in 2, 3:
			src: bytes = b"\xef\xbb\xbf" * (count - 2) + repeated_bom
			for fail_args in [], ["--fail-on-skip"]:
				result = run_process([str(binary), "--stdin", "--lang", lang, "--no-lint", *fail_args], input=src, capture_output=True)
				require(result.returncode == bool(fail_args) and result.stdout == src, result)
				require(
					result.stderr == b"[skip] <stdin>:1:4: parser could not read the source\n" +
					b"[notice] <stdin>:1:4: input syntax error; correct the input syntax before retrying\n",
					result
				)
	for lang in "csharp", "html", "css", "scss":
		result = run_process([str(binary), "--stdin", "--lang", lang, "--no-lint"], input=repeated_bom, capture_output=True)
		require(not result.returncode and result.stdout == repeated_bom, result)
		require(result.stderr == b"[skip] <stdin>: leading U+FEFF text cannot be preserved without a BOM\n", result)
	# BOM だけの除去と，U+FEFF を空白として読める経路の正常出力を保つ
	for lang, count, text in (
		("c", 1, b"int count;\n"),
		("h", 1, b"int count;\n"),
		("cpp", 1, b"int count;\n"),
		("java", 1, b"class Box {}\n"),
		("python", 1, b"count = 1\n"),
		("json", 1, b"{}\n"),
		("javascript", 2, b"let count = 1;\n")
	):
		result = run_process(
			[str(binary), "--stdin", "--lang", lang, "--no-lint"],
			input=b"\xef\xbb\xbf" * count + text,
			capture_output=True
		)
		require(not result.returncode and result.stdout == text, result)
		require(result.stderr == b"[notice] <stdin>: Input has a UTF-8 BOM; successful output omits it\n", result)
	with tempfile.TemporaryDirectory(prefix="shaveformat-security-pm-") as temp:
		dir: Path = Path(temp).resolve()
		# UTF-8 の名前と実体の同一性を，通常の書戻経路で確認する
		case_root: Path = dir / "CaseRoot"
		case_root.mkdir()
		unicode_dir: Path = case_root / "枝😀"
		unicode_dir.mkdir()
		unicode_path: Path = unicode_dir / "値😀.c"
		unicode_path.write_bytes(b"int value=1;\n")
		selected_root: Path = dir / "caseroot"
		if not selected_root.exists():
			selected_root = case_root
		result = run_process([str(binary), "--write", "--no-lint", str(selected_root)], capture_output=True)
		require(not result.returncode and b"[skip]" not in result.stderr, result)
		require(unicode_path.read_bytes() == b"int value = 1;\n", "Unicode path or directory identity changed the result")
		unicode_path.write_bytes(b"int value=1;\n")
		result = run_process([str(binary), "--write", "--no-lint", str(unicode_path)], capture_output=True)
		require(not result.returncode and not result.stderr and unicode_path.read_bytes() == b"int value = 1;\n", result)
		unicode_path.unlink()
		unicode_dir.rmdir()
		case_root.rmdir()
		# 正規化形を同じ実体へ解決する環境では，テキストの違いでリンクと誤認しない
		normalized_root: Path = dir / "de\u0301"
		normalized_root.mkdir()
		normalized_file: Path = normalized_root / "value.c"
		normalized_file.write_bytes(b"int value=1;\n")
		selected_root = dir / "d\u00e9"
		if not selected_root.exists():
			selected_root = normalized_root
		result = run_process([str(binary), "--write", "--no-lint", str(selected_root)], capture_output=True)
		require(not result.returncode and b"[skip]" not in result.stderr, result)
		require(normalized_file.read_bytes() == b"int value = 1;\n", "normalisation form changed directory admission")
		normalized_file.unlink()
		normalized_root.rmdir()
		# 観測付と製品の標準出力・終了コード・固定警告は一致する（整形仕様 12.1）
		# 短い名前だけでなく，連なりの長い修飾名も通す
		diagnostic_inputs: list[tuple[str, bytes]] = [
			("c", b"int value=1; /* comment */\n"),
			("cpp", b"namespace A {namespace Next=::A;void G(){}}\nvoid F(){A::" + b"Next::" * 512 + b"G();}\n")
		]
		for diagnostic_lang, diagnostic_src in diagnostic_inputs:
			args: list[str] = [str(binary), "--stdin", "--lang", diagnostic_lang, "--chars", "0"]
			ordinary: subprocess.CompletedProcess[bytes] = run_process(args, input=diagnostic_src, capture_output=True)
			require(not ordinary.returncode and b"[skip]" not in ordinary.stderr, ordinary.stderr)
			result = run_process(
				[str(binary.with_name("shavefmt_observed" + binary.suffix)), *args[1:]],
				input=diagnostic_src,
				capture_output=True
			)
			require(b"[layout] " in result.stderr, result.stderr)
			require(
				result.returncode == ordinary.returncode and result.stdout == ordinary.stdout,
				"observed binary changed standard output or exit status"
			)
			require(
				[line for line in result.stderr.splitlines() if line.startswith((b"[warn]", b"[skip]", b"Error:"))] ==
				[line for line in ordinary.stderr.splitlines() if line.startswith((b"[warn]", b"[skip]", b"Error:"))],
				result.stderr
			)
		# 所有要素を移す整形でも，部分整形領域の警告と診断は同じ最終位置を使う
		src: bytes = b"<html><script>let value = ;\nlet other = 1;</script></html>\n"
		result = run_process([str(binary), "--stdin", "--lang", "html", "--no-lint"], input=src, capture_output=True)
		require(not result.returncode and b"Error:" not in result.stderr, result)
		warnings: list[bytes] = re.findall(
			rb"^\[warn\] (<stdin>:\d+:\d+): Embedded code: " + rb"Parser could not read part of the source; formatting is partial$",
			result.stderr,
			re.M
		)
		notices: list[bytes] = re.findall(rb"^\[notice\] (<stdin>:\d+:\d+):", result.stderr, re.M)
		owner: int = result.stdout.index(b"<script>")
		require(
			warnings == notices ==
			[b"<stdin>:%d:%d" % (result.stdout[:owner].count(b"\n") + 1, owner - result.stdout.rfind(b"\n", 0, owner))],
			(warnings, notices, result.stderr)
		)
		# BOM・改行の通知は静的解析と件数を分ける（整形仕様 9.2）
		result = run_process(
			[str(binary), "--lang", "json", "--stdin", "--no-lint"],
			input=b"\xef\xbb\xbf{\"x\": 1}\r\n",
			capture_output=True
		)
		require(result.stderr.count(b"[notice]") == 2 and b"[warn]" not in result.stderr, result.stderr)
		# ブロックの `}` の前で置場を失う文中コメントは整形仕様 8.6 の脱落とし，診断を入力名に結び付ける
		drop_src: bytes = (ROOT / "test_data/golden/go/comment_nested_closers.in").read_bytes()
		drop_expected: bytes = (ROOT / "test_data/golden/go/comment_nested_closers.out").read_bytes()
		path: Path = dir / "drop.go"
		path.write_bytes(drop_src)
		result = run_process([str(binary), "--write", "--no-lint", str(path)], capture_output=True)
		require(not result.returncode and path.read_bytes() == drop_expected, result)
		require(b"[notice] " + str(path).encode() + b": comment dropped (" in result.stderr, result.stderr)
		stdin_result: subprocess.CompletedProcess[bytes] = (
			run_process([str(binary), "--stdin", "--lang", "go", "--no-lint"], input=drop_src, capture_output=True)
		)
		require(not stdin_result.returncode and stdin_result.stdout == drop_expected, stdin_result)
		require(b"[notice] <stdin>: comment dropped (" in stdin_result.stderr, stdin_result.stderr)
		path.unlink()
		# 脱落の理由は配置が置場を失った判定から決まる（整形仕様 8.6，11.3，地の文の続き・PHP の閉タグ）
		# コードスパンの中の閉タグは正規化の後も残る為，行コメントの後へ置けない
		for drop_src, reason in (
			((ROOT / "test_data/golden/php/comment_head_text_drop.in").read_bytes(), b"no position outside inline text"),
			(b"<?php echo max(1, // a\n2); /* `?>` y */ ?>\n", b"a preceding line comment would expose a PHP close tag")
		):
			reason_result: subprocess.CompletedProcess[bytes] = (
				run_process([str(binary), "--stdin", "--lang", "php", "--no-lint"], input=drop_src, capture_output=True)
			)
			require(
				not reason_result.returncode and b"[notice] <stdin>: comment dropped (" + reason + b"): " in reason_result.stderr,
				(drop_src, reason_result.stderr)
			)
		# 同じ実体を２名で名指した場合とディレクトリーの並列処理を同じ内容にする（整形仕様 10.3）
		shared: Path = dir / "a.c"
		alias: Path = dir / "b.c"
		shared.write_bytes(b"int  value ;\n" * 20000)
		os.link(shared, alias)
		result = run_process([str(binary), "--write", "--no-lint", str(dir)], capture_output=True)
		require(not result.returncode and b"Error writing" not in result.stderr, result)
		require(shared.read_bytes() == alias.read_bytes() == b"int value;\n" * 20000, "hard-link aliases had different results")
		require(
			b"hard link was broken" not in result.stderr and b"warning(s)" not in result.stdout,
			"fully rewritten aliases reported old contents or warnings"
		)
		shared.unlink()
		alias.unlink()
		# 別々の実体を並列で処理し，本文・警告の位置順を単独の実行と比較する
		src: bytes = b"int  value ;\n"
		stdin_result: subprocess.CompletedProcess[bytes] = (
			run_process([str(binary), "--stdin", "--lang", "c"], input=src, capture_output=True)
		)
		require(not stdin_result.returncode and stdin_result.stdout == b"int value;\n", stdin_result)
		expected_warnings: list[bytes] = []
		for idx in range(30):
			path = dir / ("file%02d.c" % idx)
			path.write_bytes(src)
			expected_warnings.extend(
				line.replace(b"<stdin>", str(path).encode()) for line in stdin_result.stderr.splitlines() if line.startswith(b"[warn]")
			)
		result = run_process([str(binary), "--write", str(dir)], capture_output=True)
		require(not result.returncode, result)
		require([line for line in result.stderr.splitlines() if line.startswith(b"[warn]")] == expected_warnings, result.stderr)
		for path in dir.iterdir():
			require(path.read_bytes() == b"int value;\n", path)
			path.unlink()
		# VS Code が HTML へ関連付けるテンプレートは名指でも HTML として読み，読めない記号の領域だけを保ち，`--stdin --lang html` と同じ結果にする（整形仕様 3.2, 5.1, 5.4）
		template: bytes = b"<div   class=\"a\">x</div>\n<% if (a) { %>\n<p   >y</p>\n<% } %>\n"
		template_expected: bytes = b"<div class=\"a\">x</div>\n<% if (a) { %>\n<p>y</p>\n<% } %>\n"
		stdin_result = run_process([str(binary), "--stdin", "--lang", "html", "--no-lint"], input=template, capture_output=True)
		require(not stdin_result.returncode and stdin_result.stdout == template_expected, stdin_result)
		for suffix in ".asp", ".aspx", ".ejs", ".jshtm", ".jsp", ".rhtml", ".volt":
			path = dir / ("template" + suffix)
			path.write_bytes(template)
			result = run_process([str(binary), "--write", "--no-lint", str(path)], capture_output=True)
			require(not result.returncode and path.read_bytes() == template_expected, (suffix, result))
			require(
				result.stderr == stdin_result.stderr.replace(b"<stdin>", str(path).encode()),
				(suffix, result.stderr, stdin_result.stderr)
			)
			path.unlink()
		if os.name == "nt":
			# ジャンクションも名指したパスのリンクとして通知し，実体を書き換えない
			path = dir / "target.c"
			path.write_bytes(b"int  value ;\n")
			junction: Path = dir / "junction"
			created: subprocess.CompletedProcess[bytes] = (
				run_process(["cmd", "/c", "mklink", "/J", str(junction), str(dir)], capture_output=True)
			)
			require(not created.returncode, created)
			try:
				result = run_process([str(binary), "--write", str(junction / "target.c")], capture_output=True)
				require(not result.returncode and b"link component" in result.stderr, result)
				require(path.read_bytes() == b"int  value ;\n", "junction target was written")
				# 元のパスの再解析点は `..` で隠れても拒否し，通常の書戻だけを１件にする
				result = run_process(
					[str(binary), "--write", "--fail-on-skip", str(path), str(junction / ".." / dir.name / "target.c")],
					capture_output=True
				)
				require(result.returncode == 1 and b"1 symbolic link(s) not followed" in result.stdout, result)
				require(result.stdout.startswith(f"Formatted: {path}\nDone. 1 formatted, 0 partial, 0 unchanged, 0 skipped".encode()), result)
				require(path.read_bytes() == b"int value;\n" and b"link component" in result.stderr, result)
			finally:
				junction.rmdir()
			path.unlink()
	# 終了
	return

def verify_error_zone_loss(binary: Path) -> None:
	"""エラー領域の保持・区切のアンカーと独立した失敗の優先順位を照合する
	テストケース数 F と外部処理の最大実行時間 T に対し O(FT)
	引数：
		binary: 検査するフォーマッター
	送出例外：
		AssertionError: 分類・理由又は原文の返戻が整形仕様の保持契約と異なる場合
		OSError: 参照するテストケースの読取又は子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: 整形が時間上限を超えた場合
	"""
	# 行幅を超えるエラー領域の部分整形の検査
	# 行幅を超えるエラー領域も継続の括弧で包まずテキストの儘保ち，外側を部分整形する（整形仕様 5.4）
	chain: bytes = ("x = 1 if c else " * 8 + "0\n").encode()
	for src in chain, b"normal(1)\n" + chain + b"normal(2)\n", b"normal(1)\n# before\n" + chain + b"# after\nnormal(2)\n":
		result: subprocess.CompletedProcess[bytes] = (
			run_process([str(binary), "--stdin", "--lang", "python", "--no-lint"], input=src, capture_output=True)
		)
		require(not result.returncode and chain in result.stdout, result)
		require(b"formatting is partial" in result.stderr and b"[skip]" not in result.stderr, result)
	# 並びの最後の断片の前で保持する区切も元のアンカーを持ち，行末コメントを同じ文へ置く
	# 断片の後の閉じは保護領域の外のコードの為，各段のインデントを付け直す
	for nesting in 1, 2, 1000:
		src = ("if alpha {\n" * nesting + "beta()\nbeta() ; // gamma\n@\n" + "}\n" * nesting).encode()
		expected: bytes = (
			"".join("\t" * depth + "if alpha {\n" for depth in range(nesting)) +
			"".join("\t" * nesting + line + "\n" for line in ("beta()", "beta(); // gamma", "@")) +
			"".join("\t" * depth + "}\n" for depth in reversed(range(nesting)))
		).encode()
		for width in 0, 40:
			command: list[str] = [str(binary), "--stdin", "--lang", "swift", "--no-lint", "--chars", str(width)]
			result = run_process(command, input=src, capture_output=True)
			require(not result.returncode and result.stdout == expected, (nesting, width, result.stderr[:400]))
			require(b"formatting is partial" in result.stderr and b"[skip]" not in result.stderr, result.stderr)
			repeated: subprocess.CompletedProcess[bytes] = run_process(command, input=result.stdout, capture_output=True)
			require(not repeated.returncode and repeated.stdout == expected, (nesting, width, repeated.stderr[:400]))
	# 保護領域に接しない並びの最後の文の区切は，並びの他の場所にエラーが在っても通常の不要な区切として除く（整形仕様 5.4，6.2）
	for lang, src in (
		("swift", b"func f() {\nif x {\nlet = 1\n}\ngamma();\n}\n"),
		("swift", b"func f() {\nif x {\nlet = 1\n}\ngamma(); // c\n}\n"),
		("kotlin", b"fun f() {\nif (x) {\n@\n}\ngamma();\n}\n"),
		("kotlin", b"fun f() {\nif (x) {\n@\n}\ngamma() ;\n}\n")
	):
		command = [str(binary), "--stdin", "--lang", lang, "--no-lint"]
		result = run_process(command, input=src, capture_output=True)
		ending: bytes = b"\tgamma() // c\n}\n" if b"// c" in src else b"\tgamma()\n}\n"
		require(not result.returncode and result.stdout.endswith(ending), (lang, src, result.stdout[-200:], result.stderr[:400]))
		repeated = run_process(command, input=result.stdout, capture_output=True)
		require(
			not repeated.returncode and repeated.stdout == result.stdout,
			(lang, src, repeated.stdout[-200:], repeated.stderr[:400])
		)
	# パーサーが前の文を回復のエラーへ纏める長さの並びでも，最後の文の区切・行末コメントと断片の行を保ち，１巡目で不動点に為る
	for count in 11, 100:
		src = ("func gamma() {\n" + "".join("alpha(" + str(idx) + ") ; // beta\n" for idx in range(count)) + "@\n}\n").encode()
		command = [str(binary), "--stdin", "--lang", "swift", "--no-lint"]
		result = run_process(command, input=src, capture_output=True)
		tail: bytes = ("\talpha(" + str(count - 1) + "); // beta\n\t@\n}\n").encode()
		require(not result.returncode and result.stdout.endswith(tail), (count, result.stdout[-200:], result.stderr[:400]))
		require(b"formatting is partial" in result.stderr and b"[skip]" not in result.stderr, result.stderr)
		repeated = run_process(command, input=result.stdout, capture_output=True)
		require(not repeated.returncode and repeated.stdout == result.stdout, (count, repeated.stdout[-200:], repeated.stderr[:400]))
	# 保護領域を含む行は，行幅を超えても見送らず，部分整形でトークンの綴りと順を保つ（整形仕様 5.4）
	names: tuple[bytes, ...] = b"function_" + b"a" * 150, b"function_" + b"b" * 150
	args: bytes = b",".join(b"%d" % idx for idx in range(40))
	for lang, src, held in (
		("c", b"int (*x[2])(void) = { [0] = %s,\n#ifdef Y\n[1] = @ %s,\n#endif\n};\n" % names, names),
		("go", b"package p\n\nfunc main() {\n\t@ alpha(" + args + b")\n}\n", (args,))
	):
		result = run_process([str(binary), "--stdin", "--lang", lang, "--no-lint"], input=src, capture_output=True)
		require(not result.returncode and b"formatting is partial" in result.stderr and b"[skip]" not in result.stderr, result)
		require(all(text in b"".join(result.stdout.split()) for text in held), result.stdout)
	# 終了
	return

def verify_partial_reports(binary: Path) -> None:
	"""部分整形の付加診断の順と，通常実行・書込の要約の分類別の件数を照合する
	テストケース数 F と外部処理の最大実行時間 T に対し O(FT)
	引数：
		binary: 検査するフォーマッター
	送出例外：
		AssertionError: 診断の順・要約・書戻の結果が整形仕様 11.3 と異なる場合
		OSError: 一時ファイルの作成又は子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: 整形が時間上限を超えた場合
	"""
	# 解析の付加診断は，同じ位置の部分整形の警告の直後に出す（整形仕様 11.3）
	partial: bytes = b"int   x = ;\nint  y=2;\n"
	warning: bytes = b": Parser could not read part of the source; formatting is partial"
	notices: tuple[bytes, ...] = (
		b": input syntax error; correct the input syntax before retrying",
		b": parser recognition failed; verify the source syntax"
	)
	with tempfile.TemporaryDirectory(prefix="shaveformat-partial-reports-") as temp:
		dir: Path = Path(temp).resolve()
		# 前の行の規約警告の後で，部分整形の警告と付加診断を組で出す
		for src, lint_args in (partial, ["--no-lint"]), (b"#define LIMIT 10\n" + partial, []):
			(dir / "p.c").write_bytes(src)
			for entry, label in (["--stdin", "--lang", "c"], b"<stdin>"), (["p.c"], b"p.c"):
				result: subprocess.CompletedProcess[bytes] = (
					run_process([str(binary), *lint_args, *entry], cwd=dir, input=src if "--stdin" in entry else None, capture_output=True)
				)
				lines: list[bytes] = result.stderr.splitlines()
				require(not result.returncode and len(lines) > (1 if lint_args else 2) and lines[-2].endswith(warning), (entry, result))
				located: bytes = lines[-2][len(b"[warn] "):-len(warning)]
				require(lines[-2].startswith(b"[warn] " + label + b":") and located.count(b":") == 2, (entry, result))
				require(any(lines[-1] == b"[notice] " + located + notice for notice in notices), (entry, result))
				require(all(line.startswith(b"[warn] " + label + b":1:") for line in lines[:-2]), (entry, result))
		# 書込・通常実行の要約は，検査と同じ分類で変更・部分整形・変更無・見送を数える
		(dir / "p.c").unlink()
		sources: dict[str, bytes] = {"a.py": b"x  = 1\n", "b.py": b"def f(:\n", "c.c": partial, "d.py": b"x = 1\n"}
		prefix: bytes = ("." + os.sep).encode()
		changes: bytes = b"Would format: " + prefix + b"a.py\nWould partially format: " + prefix + b"c.c\n"
		is_written: bool = False
		# 原文から始める実行と，書き戻した結果を再び整形する実行
		for is_reset, entry, expected in (
			(
				True,
				["--check"],
				changes + b"Formatting check: 1 unchanged, 1 would change, 1 partial, 1 skipped (not checked), 0 failed, 1 warning(s).\n"
			),
			(True, [], changes + b"Done. 1 would be formatted, 1 partial, 1 unchanged, 1 skipped, 1 warning(s).\n"),
			(
				True,
				["-w"],
				b"Formatted: " + prefix + b"a.py\nPartially formatted: " + prefix + b"c.c\n" +
				b"Done. 1 formatted, 1 partial, 1 unchanged, 1 skipped, 1 warning(s).\n"
			),
			(False, ["-w"], b"Done. 0 formatted, 1 partial, 2 unchanged, 1 skipped, 1 warning(s).\n"),
			(False, [], b"Done. 0 would be formatted, 1 partial, 2 unchanged, 1 skipped, 1 warning(s).\n")
		):
			if is_reset:
				for name, src in sources.items():
					(dir / name).write_bytes(src)
			is_written = is_written and not is_reset or entry == ["-w"]
			result = run_process([str(binary), *entry, "--no-lint", "."], cwd=dir, capture_output=True)
			require(result.returncode == (1 if entry == ["--check"] else 0) and result.stdout == expected, (entry, result))
			require((dir / "b.py").read_bytes() == sources["b.py"] and (dir / "d.py").read_bytes() == sources["d.py"], result)
			for name in "a.py", "c.c":
				require(((dir / name).read_bytes() == sources[name]) != is_written, (name, entry, result))
	# 終了
	return

def verify_reading_boundaries(binary: Path) -> None:
	"""`.h` と `--lang h` の文法の判定の境界を検査する
	テストケース数 F・フォーマッターの最大実行時間 T に対して O(FT)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 文法の判定が整形仕様 3.1, 3.2, 11.1 と異なる場合
		OSError: 子プロセスの起動が失敗する場合
		subprocess.TimeoutExpired: 実行が時間の上限を超えた場合
	"""
	# 言語・原文・部分整形か・出力に含む本文を，整形仕様 3.1，5.4，11.1 から定める
	cases: list[tuple[str, bytes, bool, bytes]] = [
		# `.h` の別名は中身に依らず C++ として読み，`--lang c` は C++ へ移さない
		("h", b"int count;\nnamespace alpha { int beta; }\n", False, b"namespace alpha {\n"),
		("c", b"int count;\nnamespace alpha { int beta; }\n", True, b"namespace alpha { int beta; }"),
		("h", b"int count;\nint template = 1;\n", True, b"int template = 1;"),
		("cpp", b"int count;\nint template = 1;\n", True, b"int template = 1;"),
		# C++ の文法に無い Objective-C の宣言は保護領域とし，其の外を整形する
		("h", b"@interface Box\n@end\nint  count;\n", True, b"int count;"),
		("c", b"@interface Box\n@end\nint  count;\n", True, b"int count;")
	]
	for lang, src, is_partial, included in cases:
		result: subprocess.CompletedProcess[bytes] = (
			run_process([str(binary), "--stdin", "--lang", lang, "--no-lint"], input=src, capture_output=True)
		)
		require(not result.returncode and b"[skip]" not in result.stderr, (lang, src, result))
		require((b"formatting is partial" in result.stderr) == is_partial, (lang, src, result.stderr))
		require(included in result.stdout, (lang, src, result))
	# 終了
	return

def verify_empty_inputs(binary: Path) -> None:
	"""コードもコメントも無い入力を空の儘返す事を検査する（整形仕様 7.4）
	言語数 L・入力の種類数 K・フォーマッターの最大実行時間 T に対して O(LKT)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 終了状態又は出力が空の結果の契約と異なる場合
		OSError: 子プロセスの起動に失敗した場合
		subprocess.TimeoutExpired: 実行が時間の上限を超えた場合
	"""
	# 空白だけの入力の言語毎の受理の検査
	# PHP はタグの外の空白を出力する本文として保持する為，空のバイト列だけを照合する
	# 改ページは CSS の空白で，Go，JSON 等では不正な字である為，CSS だけで照合する
	for lang in "c", "php", "css":
		srcs: tuple[bytes, ...] = b"", b"\n", b" \t\r\n", b"\xEF\xBB\xBF", b"\xEF\xBB\xBF\r\n"
		if lang == "php":
			srcs = b"",
		elif lang == "css":
			srcs += (b"\f",)
		for src in srcs:
			for lint_args in [], ["--no-lint"]:
				result: subprocess.CompletedProcess[bytes] = (
					run_process([str(binary), "--stdin", "--lang", lang, *lint_args], input=src, capture_output=True)
				)
				require(not result.returncode and not result.stdout, (lang, src, result))
	# 終了
	return

def verify_duplicate_paths(binary: Path, parent: Path) -> None:
	"""元のパスの表示・言語と，正規名毎の処理・通知・集計を検査する（整形仕様 10.3, 11.2, 12.1）
	テストケース数 F・子プロセスの最大時間 T・パス総長 P に対して O(FT+P)
	引数：
		binary: フォーマッターの実行ファイル
		parent: 既存の検査が所有する一時ディレクトリー
	送出例外：
		AssertionError: 元のパス・正規名・言語・件数が仕様と異なる場合
		OSError: テストケースの作成又は子プロセスの起動に失敗した場合
		subprocess.TimeoutExpired: 子プロセスが時間上限を超えた場合
	"""
	# 同じ検査の一時領域内に，走査と明示指定が重なる原本を用意
	with tempfile.TemporaryDirectory(prefix="duplicate-paths-", dir=parent) as temp:
		dir: Path = Path(temp).resolve()
		files: Path = dir / "files"
		files.mkdir()
		path: Path = files / "a.c"
		src: bytes = b"\xef\xbb\xbfint  value;\r\n"
		# 表示は引数順の最初の元のパス，書戻・各改行通知・集計は１件
		for args, label in (
			(["files/a.c", "files/a.c"], "files/a.c"),
			(["./files/a.c", "files/../files/a.c", "files/a.c"], "./files/a.c"),
			(["files/a.c", str(path)], "files/a.c"),
			([str(path), "files/a.c"], str(path)),
			(["files", "files/a.c"], os.path.join("files", "a.c")),
			(["./files", "files/a.c"], os.path.join("./files", "a.c"))
		):
			path.write_bytes(src)
			result: subprocess.CompletedProcess[bytes] = (
				run_process([str(binary), "--write", "--no-lint", *args], cwd=dir, capture_output=True)
			)
			require(not result.returncode and path.read_bytes() == b"int value;\n", (args, result))
			require(
				result.stdout == f"Formatted: {label}\nDone. 1 formatted, 0 partial, 0 unchanged, 0 skipped.\n".encode(),
				(args, result)
			)
			require(result.stderr.count(b"Input has a UTF-8 BOM") == 1, result)
			require(result.stderr.count(b"Input uses CRLF line endings") == 1, result)
			require(all(line.startswith(f"[notice] {label}: ".encode()) for line in result.stderr.splitlines()), result)
		# 表示の綴りでなく正規化済の絶対パスの順で報告
		last: Path = files / "z.c"
		for item in path, last:
			item.write_bytes(b"int  value;\n")
		result = run_process([str(binary), "--write", "--no-lint", str(last), "files/a.c"], cwd=dir, capture_output=True)
		require(not result.returncode and not result.stderr, result)
		require(
			result.stdout == f"Formatted: files/a.c\nFormatted: {last}\nDone. 2 formatted, 0 partial, 0 unchanged, 0 skipped.\n".encode(),
			result
		)
		require(path.read_bytes() == last.read_bytes() == b"int value;\n", result)
		last.unlink()
		# 同じ実体の別名は２つのパスとして書き戻し，別名の分離の通知を重複へ取り違えない
		path.write_bytes(b"int  value;\n")
		alias: Path = files / "alias.c"
		os.link(path, alias)
		result = run_process([str(binary), "--write", "--no-lint", str(path), str(alias)], capture_output=True)
		require(not result.returncode and result.stdout.endswith(b"Done. 2 formatted, 0 partial, 0 unchanged, 0 skipped.\n"), result)
		require(result.stdout.count(b"Formatted: ") == 2 and path.read_bytes() == alias.read_bytes() == b"int value;\n", result)
		require(not result.stderr, result)
		alias.unlink()
		# 大小文字と Unicode の同一視を実行先の名前解決で確かめ，別名の同一視と別ファイルの区別を共に検査
		case_dir: Path = dir / "CaseDir"
		case_dir.mkdir()
		for first_name, second_name in ("MiXeD-é.c", "mixed-É.c"), ("é.c", "e\u0301.c"):
			first: Path = case_dir / first_name
			second: Path = case_dir / second_name
			first.write_bytes(b"int  value;\n")
			is_same: bool = second.exists() and os.path.samefile(first, second)
			if not is_same:
				second.write_bytes(b"int  other;\n")
			result = run_process([str(binary), "--write", "--no-lint", str(second), str(first)], capture_output=True)
			require(not result.returncode and first.read_bytes() == b"int value;\n", result)
			if is_same:
				require(result.stdout == f"Formatted: {second}\nDone. 1 formatted, 0 partial, 0 unchanged, 0 skipped.\n".encode(), result)
			else:
				require(
					second.read_bytes() == b"int other;\n" and result.stdout.endswith(b"Done. 2 formatted, 0 partial, 0 unchanged, 0 skipped.\n"),
					result
				)
				second.unlink()
			first.unlink()
		# 親成分の大小違も実際に同じディレクトリーへ解決される場合だけ纏める
		first = case_dir / "a.c"
		first.write_bytes(b"int  value;\n")
		second = dir / "casedir" / "a.c"
		if second.exists() and os.path.samefile(first, second):
			result = run_process([str(binary), "--write", "--no-lint", str(second), str(first)], capture_output=True)
			require(
				not result.returncode and
				result.stdout == f"Formatted: {second}\nDone. 1 formatted, 0 partial, 0 unchanged, 0 skipped.\n".encode(),
				result
			)
			require(first.read_bytes() == b"int value;\n", result)
		# `.h` を走査で先に収集しても，明示ファイルと１件に纏め，C++ の警告を１回保つ
		header_dir: Path = dir / "headers"
		header_dir.mkdir()
		(header_dir / "value.h").write_bytes(b"int Value = (int)Source;\n")
		for args, label in (
			(["headers", "headers/value.h"], os.path.join("headers", "value.h")),
			(["./headers/value.h", "headers"], "./headers/value.h")
		):
			result = run_process([str(binary), "--check", "--lang", "cpp", *args], cwd=dir, capture_output=True)
			require(not result.returncode, result)
			require(
				result.stdout ==
				b"Formatting check: 1 unchanged, 0 would change, 0 partial, 0 skipped (not checked), " + b"0 failed, 1 warning(s).\n",
				result
			)
			require(result.stderr.count(b"Replace the C-style cast with the appropriate C++ cast") == 1, result)
			require(f"[warn] {label}:".encode() in result.stderr and result.stderr.count(b"[warn]") == 1, result)
	# 終了
	return

def verify_argument_exit(binary: Path) -> None:
	"""使用法の拒否と表示優先を共通の終了処理で検査する
	引数の組数 A と各実行時間 T に対し O(AT)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 終了状態又は入力保持の契約に反する場合
		OSError: パイプ又は子プロセスの作成に失敗する場合
		subprocess.TimeoutExpired: 拒否又は表示が時間上限を超える場合
	"""
	# 使用法と入出力のエラーの分類の検査
	# 通常の診断は使用法エラー，書出失敗は入出力エラーとして区別する
	cases: list[list[str]] = [
		["--stdin", "--lang"],
		["--stdin", "-l"],
		["--stdin", "--chars"],
		["--stdin", "-m"],
		["--stdin", "--lang", "unsupported"],
		["--stdin", "--lang", ""],
		["--stdin", "--lang", "cpp", "--chars", "x"],
		["--stdin", "--chars", ""],
		["--stdin", "--chars", "-1"],
		["--stdin", "--chars", "9999999999999999999999999999999999"],
		["--unknown"],
		["--check", "--write"],
		["--stdin", "--check"],
		["--stdin", "--write"],
		["--stdin", "--diff"],
		["--stdin", "some.cpp"]
	]
	for args in cases:
		result: subprocess.CompletedProcess[bytes] = run_process([str(binary), *args], input=b"unprocessed input", capture_output=True)
		require(result.returncode == 2 and not result.stdout and result.stderr.startswith(b"Error:"), (args, result))
		if os.name == "posix":
			reader, writer = os.pipe()
			os.close(reader)
			try:
				failed: subprocess.CompletedProcess[bytes] = (
					run_process([str(binary), *args], input=b"unprocessed input", stdout=subprocess.PIPE, stderr=writer)
				)
				require(failed.returncode == 1 and not failed.stdout, (args, failed))
			finally:
				os.close(writer)
	# 指定した綴りと値を取る既知のオプションの報告の照合
	messages: list[tuple[list[str], str]] = [
		(["--wirte"], "Error: unknown option '--wirte'\n"),
		(["--unknown=100"], "Error: unknown option '--unknown=100'\n"),
		(["--write=1"], "Error: unknown option '--write=1'\n"),
		(["--check", "--write"], "Error: --check and --write are mutually exclusive\n"),
		(["-c", "--write"], "Error: -c and --write are mutually exclusive\n"),
		(["--check", "-w"], "Error: --check and -w are mutually exclusive\n"),
		(["-c", "-w"], "Error: -c and -w are mutually exclusive\n")
	]
	# 分ければ受理される値は，入力した指定名と値で分割の不足だけを報告する
	for options, values in (("--chars", "-m"), ("0", "000100", "100")), (("--lang", "-l"), ("CPP", "cpp", "ts")):
		for option in options:
			for value in values:
				separate: list[str] = (
					["--stdin", "--no-lint", "--lang", "json", option, value] if
					option in ("--chars", "-m") else
					["--stdin", "--no-lint", option, value]
				)
				result = run_process([str(binary), *separate], input=b"", capture_output=True)
				require(not result.returncode and not result.stdout and not result.stderr, (separate, result))
				messages.append(([f"{option}={value}"], f"Error: {option} requires a separate value, got '{value}'\n"))
	# 分けても不正な値は，分割の不足に続けて同じ値の原因を報告する
	messages += [
		(
			["--chars=abc"],
			"Error: --chars requires a separate value, got 'abc'\n" + "Error: --chars requires a non-negative integer, got 'abc'\n"
		),
		(
			["--chars=9999999999999999999999999999999999"],
			"Error: --chars requires a separate value, got '9999999999999999999999999999999999'\n" +
			"Error: --chars is out of range, got '9999999999999999999999999999999999'\n"
		),
		(
			["--lang=foo"],
			"Error: --lang requires a separate value, got 'foo'\n" +
			"Error: --lang unsupported language ID 'foo'\n[notice] run --help for the list\n"
		)
	]
	# 短い連結形は値が正しい時だけ分割の不足を報告し，既知の指定名は欠落した値として扱う
	for option, value in ("-m", "100"), ("-l", "cpp"):
		messages.append(([option + value], f"Error: {option} requires a separate value, got '{value}'\n"))
	for option in "--chars", "--lang", "-l", "-m":
		messages.append(([option + "="], f"Error: {option} requires a value\n"))
		for following in "--", "--check", "--diff", "--lang", "--stdin", "-c", "-m":
			messages.append(([option, following], f"Error: {option} requires a value\n"))
	for option in "-list", "-mbad":
		messages.append(([option], f"Error: unknown option '{option}'\n"))
	for option in "--chars", "-m":
		for value in "-5", "1e3", "9999999999999999999999999999999999", "bad", "１００":
			reason: str = "is out of range" if value == "9999999999999999999999999999999999" else "requires a non-negative integer"
			messages.append(([option, value], f"Error: {option} {reason}, got '{value}'\n"))
	for option in "--check", "--diff", "--write", "-c", "-w":
		messages.append((["--stdin", option], f"Error: --stdin cannot be combined with {option}\n"))
	for option in "--lang", "-l":
		messages.append(
			([option, "unsupported"], "Error: --lang unsupported language ID 'unsupported'\n[notice] run --help for the list\n")
		)
	for args, expected in messages:
		result = run_process([str(binary), *args], input=b"unprocessed input", capture_output=True)
		require(result.returncode == 2 and not result.stdout and result.stderr == expected.encode(), (args, result))
	# パス・指定値・差分本文の表示では行間アノテーションの制御符号を除き，保存本文を保持する
	for point in "日", "\uFFF9", "\uFFFA", "\uFFFB", "\uFFFC", "\uFFFD":
		shown: str = "?" if point in "\uFFF9\uFFFA\uFFFB" else point
		value: str = "a" + point + "b"
		result = run_process([str(binary), "--stdin", "--lang", value], input=b"", capture_output=True)
		require(result.returncode == 2 and ("'a" + shown + "b'").encode() in result.stderr, result)
		with tempfile.TemporaryDirectory(prefix="shaveformat-display-") as temporary:
			path: Path = Path(temporary).resolve() / (value + ".c")
			result = run_process([str(binary), str(path)], capture_output=True)
			require(result.returncode == 1 and ("a" + shown + "b.c").encode() in result.stderr, result)
			source: bytes = ("const char *alpha=\"" + point + "\";\n").encode()
			path.write_bytes(source)
			result = run_process([str(binary), "--diff", "--no-lint", str(path)], capture_output=True)
			require(not result.returncode and path.read_bytes() == source, result)
			require(("a" + shown + "b.c").encode() in result.stdout and ("\"" + shown + "\"").encode() in result.stdout, result)
			if shown == "?":
				require(point.encode() not in result.stdout + result.stderr, result)
	# 不正な引数より表示を優先し，入力の処理へ進まない
	for option in "--help", "--version":
		for args in ["--unknown", option], [option, "--chars", "x"]:
			result = run_process([str(binary), *args], input=b"unprocessed input", capture_output=True)
			require(not result.returncode and result.stdout and not result.stderr, (args, result))
			if option == "--help":
				require(all(len(line) < 80 for line in result.stdout.splitlines()), result.stdout)
				require(b"usage error (unknown option, missing or invalid value," in result.stdout, result.stdout)
				require(b"a file or directory could not be read or processed," in result.stdout, result.stdout)
				require(
					b"Language of stdin or a named file" in result.stdout and b"(a known file name or extension must agree)" in result.stdout,
					result.stdout
				)
				# 終了コード２の食違と行幅の説明は，README と同じ意味の語で７９桁以内に折り返す
				require(b"\n     --lang conflicting with a known file name or extension,\n" in result.stdout, result.stdout)
				require(
					b"\n  -m, --chars N    Line width excluding indentation (default: 128;\n                   0 = no width-based wrapping)\n" in
					result.stdout,
					result.stdout
				)
	# パス無の原因の新しい固定文は足さず，対応対象無の誤った流用を除いて使用法を保持する
	for args in [], ["--check"], ["--diff"], ["--no-lint"], ["-w"]:
		result = run_process([str(binary), *args], capture_output=True)
		require(
			result.returncode == 2 and not result.stdout and result.stderr.startswith(b"shavefmt ") and b"Usage:" in result.stderr,
			result
		)
		require(b"Formatting check: " not in result.stderr and b"Done. " not in result.stderr, result)
	# 名指したパスの不備でも残りの対象を処理して書戻し，使えなかった件数を何れの要約の末尾にも付ける
	with tempfile.TemporaryDirectory(prefix="shaveformat-path-rejection-") as temp:
		directory: Path = Path(temp).resolve()
		good: Path = directory / "good.c"
		unsupported: Path = directory / "plain.txt"
		missing: Path = directory / "missing.c"
		unsupported.write_bytes(b"unchanged\n")
		for rejected in ("",), (unsupported,), (missing,), (unsupported, missing), ("", missing):
			expected_error: bytes = b""
			for path in rejected:
				label: bytes = str(path).encode()
				expected_error += (
					b"Error: unsupported file type: " + label + b"\n[notice] " + label + b": use --lang ID to format it anyway\n" if
					path == unsupported else
					b"Error: path not found: " + label + b"\n"
				)
			suffix: bytes = f", {len(rejected)} named path(s) could not be used.\n".encode()
			for entry in [], ["--check"], ["--diff"], ["--check", "--diff"], ["--write"], ["--write", "--diff"]:
				good.write_bytes(b"int  value;\n")
				# 重複した正規パスは処理数で１件に纏め，不備は使えなかった明示パス数で数える
				result = run_process(
					[str(binary), *entry, "--no-lint", *map(str, rejected), str(good), str(directory) + os.sep + "." + os.sep + "good.c"],
					capture_output=True
				)
				require(result.returncode == 1 and result.stderr.startswith(expected_error), (entry, rejected, result))
				written: bytes = b"Formatted: " + str(good).encode() + b"\n" if "--write" in entry else b""
				summary: bytes = (
					b"Done. 1 formatted, 0 partial, 0 unchanged, 0 skipped" if
					"--write" in entry else
					b"Formatting check: 0 unchanged, 1 would change, 0 partial, 0 skipped (not checked), 0 failed, 0 warning(s)" if
					"--check" in entry else
					b"Done. 1 would be formatted, 0 partial, 0 unchanged, 0 skipped"
				) + suffix
				if "--diff" in entry:
					require(result.stderr == expected_error + written + summary and not result.stdout.endswith(summary), result)
					require(result.stdout.count(b"@@ -1,1 +1,1 @@\n-int  value;\n+int value;\n") == 1, result)
				elif "--write" in entry:
					require(result.stdout == written + summary and result.stderr == expected_error, result)
				else:
					require(result.stderr == expected_error, result)
					require(result.stdout == b"Would format: " + str(good).encode() + b"\n" + summary, result)
				require(good.read_bytes() == (b"int value;\n" if "--write" in entry else b"int  value;\n"), result)
				require(unsupported.read_bytes() == b"unchanged\n", result)
				require(not list(directory.glob(".shavefmt-*")), result)
			# 対象の無い不備も全モードで同じ件数を出し，対応対象無の別のエラーへ変えない
			for entry in [], ["--check"], ["--diff"], ["--check", "--diff"], ["--write"], ["--write", "--diff"]:
				result = run_process([str(binary), *entry, *map(str, rejected)], capture_output=True)
				summary = (
					b"Formatting check: 0 unchanged, 0 would change, 0 partial, 0 skipped (not checked), 0 failed, 0 warning(s)" if
					"--check" in entry else
					b"Done. 0 formatted, 0 partial, 0 unchanged, 0 skipped" if
					"--write" in entry else
					b"Done. 0 would be formatted, 0 partial, 0 unchanged, 0 skipped"
				) + suffix
				require(result.returncode == 1, result)
				require(
					(result.stdout, result.stderr) == ((b"", expected_error + summary) if "--diff" in entry else (summary, expected_error)),
					result
				)
		# 現在地の明示指定は空の引数と区別し，正規のディレクトリーの収集を保つ
		good.write_bytes(b"int value;\n")
		for entry in ["--check"], ["--write"]:
			result = run_process([str(binary), *entry, "--no-lint", "."], cwd=directory, capture_output=True)
			require(not result.returncode and good.read_bytes() == b"int value;\n" and not result.stderr, result)
		# ファイル名又は拡張子との食違は使用法の誤りとし，対処を対象毎に１度だけ出す
		for name, lang in ("b.c", "cpp"), ("b.cpp", "c"):
			path: Path = directory / name
			path.write_bytes(b"int count;\n")
			label = str(path).encode()
			for option in "--lang", "-l":
				result = run_process([str(binary), option, lang, str(path)], capture_output=True)
				require(
					result.returncode == 2 and not result.stdout and
					result.stderr == b"Error: --lang conflicts with the file name or extension: " + label + b"\n[notice] " + label +
					b": omit --lang for files with a known name or extension\n",
					result
				)
			result = run_process(
				[str(binary), "--lang", "c" if name.endswith(".c") else "cpp", "--no-lint", str(path)],
				capture_output=True
			)
			require(not result.returncode and not result.stderr, result)
	# 終了
	return

def verify_read_failures(binary: Path) -> None:
	"""読めない対象を結果に残し，読めない枝の兄弟も処理する事を照合する
	検査する入口数 K と各実行時間 T に対し O(K T)
	引数：
		binary: フォーマッターの実バイナリー
	送出例外：
		AssertionError: 読込の通知・継続・要約又は原本の保持に違反する場合
		OSError: 入力・権限又は子の操作に失敗する場合
		subprocess.TimeoutExpired: 処理が上限時間を超える場合
	"""
	# 管理者が権限を無視する POSIX の実行では，拒否を誘発したと扱わない終了
	if os.name == "posix" and not os.geteuid():
		# 此の権限条件で拒否を検査出来ない返戻
		return
	with tempfile.TemporaryDirectory(prefix="shaveformat-read-failure-") as temp:
		directory: Path = Path(temp).resolve()
		good: Path = directory / "a.c"
		bad: Path = directory / "b.c"
		bad.write_bytes(b"int  Y;\n")
		handle: object = None
		if os.name == "nt":
			import ctypes
			from ctypes import wintypes
			# 排他的な共有設定で，正規化と読込の何方からも同じ読込失敗を誘発する
			kernel: ctypes.WinDLL = ctypes.WinDLL("kernel32", use_last_error=True)
			kernel.CreateFileW.argtypes: list[Any] = [
				wintypes.LPCWSTR,
				wintypes.DWORD,
				wintypes.DWORD,
				wintypes.LPVOID,
				wintypes.DWORD,
				wintypes.DWORD,
				wintypes.HANDLE
			]
			kernel.CreateFileW.restype: type[wintypes.HANDLE] = wintypes.HANDLE
			kernel.CloseHandle.argtypes: list[Any] = [wintypes.HANDLE]
			kernel.CloseHandle.restype: type[wintypes.BOOL] = wintypes.BOOL
			handle = kernel.CreateFileW(str(bad), 0X80000000, 0, None, 3, 0X80, None)
			require(handle != ctypes.c_void_p(-1).value, ctypes.get_last_error())
		else:
			bad.chmod(0)
		try:
			for paths in [str(directory)], [str(bad), str(good)]:
				for entry in [], ["--check"], ["--diff"], ["--write"]:
					good.write_bytes(b"int  X;\n")
					result: subprocess.CompletedProcess[bytes] = run_process([str(binary), *entry, "--no-lint", *paths], capture_output=True)
					lines: list[bytes] = result.stderr.splitlines()[:-1] if "--diff" in entry else result.stderr.splitlines()
					label: bytes = str(bad).encode()
					require(result.returncode == 1 and len(lines) == 2, result)
					require(lines[0].startswith(b"Error reading: " + label + b": ") and len(lines[0]) > len(label) + 17, result)
					require(lines[1] == b"[notice] " + label + b": verify read access and retry after concurrent changes stop", result)
					summary: bytes = (
						b"Formatting check: 0 unchanged, 1 would change, 0 partial, 0 skipped (not checked), 1 failed, 0 warning(s).\n" if
						"--check" in entry else
						b"Done. 1 " + (b"formatted" if "--write" in entry else b"would be formatted") +
						b", 0 partial, 0 unchanged, 0 skipped, 1 file(s) could not be processed.\n"
					)
					if "--diff" in entry:
						require(result.stderr.endswith(summary) and not result.stdout.endswith(summary), result)
						require(b"@@ -1,1 +1,1 @@\n-int  X;\n+int X;\n" in result.stdout, result)
					else:
						prefix: bytes = b"Formatted: " if "--write" in entry else b"Would format: "
						require(result.stdout == prefix + str(good).encode() + b"\n" + summary, result)
					require(good.read_bytes() == (b"int X;\n" if "--write" in entry else b"int  X;\n"), result)
					require(not list(directory.glob(".shavefmt-*")), result)
			# 名指し・走査・相対・絶対・点の成分を重ねても，読込失敗は１件に纏めて収集順に出す
			later: Path = directory / "c.c"
			later.write_bytes(b"int  Q;\n")
			good.write_bytes(b"int  X;\n")
			result = run_process(
				[str(binary), "--check", "--no-lint", "b.c", "./b.c", "../" + directory.name + "/b.c", str(bad), "."],
				cwd=directory,
				stdout=subprocess.PIPE,
				stderr=subprocess.STDOUT
			)
			rows: list[bytes] = result.stdout.splitlines()
			prefix: bytes = ("." + os.sep).encode()
			require(result.returncode == 1 and len(rows) == 5, result)
			require(rows[0] == b"Would format: " + prefix + b"a.c", result)
			require(
				rows[1].startswith(b"Error reading: b.c: ") and
				rows[2] == b"[notice] b.c: verify read access and retry after concurrent changes stop",
				result
			)
			require(rows[3] == b"Would format: " + prefix + b"c.c", result)
			require(
				rows[4] == b"Formatting check: 0 unchanged, 2 would change, 0 partial, 0 skipped (not checked), 1 failed, 0 warning(s).",
				result
			)
			later.unlink()
		finally:
			if os.name == "nt":
				require(kernel.CloseHandle(handle), ctypes.get_last_error())
			else:
				bad.chmod(0O600)
		require(bad.read_bytes() == b"int  Y;\n", bad)
		# 読めない枝の前後に兄弟を置き，列挙順の何方でも全て報告する
		if os.name == "posix":
			branch: Path = directory / "blocked"
			branch.mkdir()
			(branch / "inside.c").write_bytes(b"int  Z;\n")
			other_branch: Path = directory / "blocked2"
			other_branch.mkdir()
			branch.chmod(0)
			other_branch.chmod(0)
			try:
				for paths in [str(directory)], ["."]:
					for mode in "--check", "--write":
						good.write_bytes(b"int  X;\n")
						bad.write_bytes(b"int  Y;\n")
						result = run_process([str(binary), mode, "--no-lint", *paths], cwd=directory, capture_output=True)
						lines = result.stderr.splitlines()
						prefix = ("." + os.sep).encode() if paths == ["."] else (str(directory) + os.sep).encode()
						require(result.returncode == 1 and len(lines) == 4, result)
						labels: set[bytes] = {prefix + b"blocked", prefix + b"blocked2"}
						for offset in 0, 2:
							label = lines[offset][len(b"Error reading: "):].split(b": ", 1)[0]
							require(label in labels and lines[offset].startswith(b"Error reading: " + label + b": "), result)
							labels.remove(label)
							require(lines[offset + 1] == b"[notice] " + label + b": verify read access and retry after concurrent changes stop", result)
						summary = (
							b"Formatting check: 0 unchanged, 2 would change, 0 partial, 0 skipped (not checked), 0 failed, 0 warning(s).\n" if
							mode == "--check" else
							b"Done. 2 formatted, 0 partial, 0 unchanged, 0 skipped, 2 path(s) could not be read.\n"
						)
						verb: bytes = b"Would format: " if mode == "--check" else b"Formatted: "
						require(result.stdout == verb + prefix + b"a.c\n" + verb + prefix + b"b.c\n" + summary, result)
						require(good.read_bytes() == (b"int  X;\n" if mode == "--check" else b"int X;\n"), result)
						require(bad.read_bytes() == (b"int  Y;\n" if mode == "--check" else b"int Y;\n"), result)
						require(not list(directory.glob(".shavefmt-*")), result)
				# 名指した状態の取得失敗も読込の理由と対処を出し，読めた対象は書戻す
				for mode in "--check", "--write":
					good.write_bytes(b"int  X;\n")
					result = run_process([str(binary), mode, "--no-lint", "blocked/inside.c", "a.c"], cwd=directory, capture_output=True)
					lines = result.stderr.splitlines()
					label = b"blocked/inside.c"
					require(result.returncode == 1 and len(lines) == 2 and lines[0].startswith(b"Error reading: " + label + b": "), result)
					require(lines[1] == b"[notice] " + label + b": verify read access and retry after concurrent changes stop", result)
					expected: bytes = (
						b"Would format: a.c\nFormatting check: 0 unchanged, 1 would change, 0 partial"
						b", 0 skipped (not checked), 0 failed, 0 warning(s).\n" if
						mode == "--check" else
						b"Formatted: a.c\nDone. 1 formatted, 0 partial, 0 unchanged, 0 skipped, 1 path(s) could not be read.\n"
					)
					require(result.stdout == expected, result)
					require(good.read_bytes() == (b"int  X;\n" if mode == "--check" else b"int X;\n"), result)
					require(not list(directory.glob(".shavefmt-*")), result)
				# 名指したディレクトリーだけが読めない場合も件数を保持する
				result = run_process([str(binary), "--write", "--no-lint", "blocked"], cwd=directory, capture_output=True)
				lines = result.stderr.splitlines()
				require(result.returncode == 1 and len(lines) == 2 and lines[0].startswith(b"Error reading: blocked: "), result)
				require(lines[1] == b"[notice] blocked: verify read access and retry after concurrent changes stop", result)
				require(result.stdout == b"Done. 0 formatted, 0 partial, 0 unchanged, 0 skipped, 1 path(s) could not be read.\n", result)
			finally:
				branch.chmod(0O700)
				other_branch.chmod(0O700)
			(branch / "inside.c").unlink()
			branch.rmdir()
			other_branch.rmdir()
		# 検査対象無の除外の通知も，`stderr` の通知の接頭辞を保持する
		good.unlink()
		bad.unlink()
		excluded: Path = directory / "vendor"
		excluded.mkdir()
		(excluded / "hidden.c").write_bytes(b"int X;\n")
		expected: bytes = b"Error: no supported files found\n[notice] 1 path(s) excluded by name\n"
		if os.name == "posix":
			(directory / "link.c").symlink_to(excluded / "hidden.c")
			expected += b"[notice] 1 symbolic link(s) not followed\n"
		result = run_process([str(binary), "--check", str(directory)], capture_output=True)
		require(result.returncode == 1 and not result.stdout and result.stderr == expected, result)
		# 通常実行と書込の対象無も，除外の件数を保持する
		for entry in [], ["--write"]:
			result = run_process([str(binary), *entry, str(directory)], capture_output=True)
			summary: bytes = b"No supported files found, 1 path(s) excluded by name"
			if os.name == "posix":
				summary += b", 1 symbolic link(s) not followed"
			require(not result.returncode and result.stdout == summary + b".\n" and not result.stderr, result)
	# 終了
	return

def unified_diff_cases() -> list[tuple[str, bytes, bytes, bytes]]:
	"""条文から手で定めた原文・整形本文・統一差分を返す
	固定件数に対して O(1)
	戻値：
		名前・原文・候補・見出を除いた領域の列
	"""
	# 行番号・個数・文脈と末尾改行の境界の返戻
	return [
		("crlf.c", b"int  x;\r\n", b"int x;\n", b"@@ -1,1 +1,1 @@\n-int  x;\r\n+int x;\n"),
		(
			"delete.cjs",
			b"const x = 1;\n\n\nconsole.log(x);\n",
			b"const x = 1;\n\nconsole.log(x);\n",
			b"@@ -1,4 +1,3 @@\n const x = 1;\n \n-\n console.log(x);\n"
		),
		("empty.c", b"\n", b"", b"@@ -1,1 +0,0 @@\n-\n"),
		(
			"insert.cjs",
			b"const x = 1;\nconsole.log(x);\n",
			b"const x = 1;\n\nconsole.log(x);\n",
			b"@@ -1,2 +1,3 @@\n const x = 1;\n+\n console.log(x);\n"
		),
		(
			"regions.py",
			b"print(0)\nprint( 1 )\nprint(2)\nprint(3)\nprint(4)\nprint(5)\nprint(6)\npri"
			b"nt(7)\nprint(8)\nprint(9)\nprint(10)\nprint( 11 )\n",
			b"print(0)\nprint(1)\nprint(2)\nprint(3)\nprint(4)\nprint(5)\nprint(6)\nprint(7)\nprint(8)\nprint(9)\nprint(10)\nprint(11)\n",
			b"@@ -1,5 +1,5 @@\n print(0)\n-print( 1 )\n+print(1)\n print(2)\n print(3)\n print(4)\n"
			b"@@ -9,4 +9,4 @@\n print(8)\n print(9)\n print(10)\n-print( 11 )\n+print(11)\n"
		),
		("sample.c", b"int  x;\n", b"int x;\n", b"@@ -1,1 +1,1 @@\n-int  x;\n+int x;\n"),
		("sample.json", b"{\"x\":1}", b"{\"x\": 1}\n", b"@@ -1,1 +1,1 @@\n-{\"x\":1}\n\\ No newline at end of file\n+{\"x\": 1}\n")
	]

def verify_diff_application(cases: list[tuple[str, bytes, bytes, bytes]], diff: bytes) -> None:
	"""独立した適用処理で差分のバイト単位の意味を確認する
	本文のバイト数 B と外部処理の時間 T に対して O(B + T)
	引数：
		cases: 原文と期待する候補
		diff: CLI 又は手で定めた統一差分
	送出例外：
		AssertionError: 適用結果が期待と違う場合
		OSError: 一時ファイル又は外部コマンドへアクセス出来ない場合
		subprocess.TimeoutExpired: 外部コマンドが時間上限を超えた場合
	"""
	# 配布環境に在る独立した適用処理を使用（製品の処理を検査へ複製しない）
	# Windows の `patch` も改行を変換せずバイト通りに当てる
	for command in ["patch", "-p1", "--batch", "--binary"], ["git", "apply", "--whitespace=nowarn", "-"]:
		if not shutil.which(command[0]):
			print(f"SKIP unified diff application: {command[0]} is unavailable")
			continue
		with tempfile.TemporaryDirectory() as directory:
			dir: Path = Path(directory)
			for name, src, _, _ in cases:
				(dir / name).write_bytes(src)
			result: subprocess.CompletedProcess[bytes] = run_process(command, input=diff, cwd=dir, capture_output=True)
			require(not result.returncode, (command, result))
			for name, _, expected, _ in cases:
				require((dir / name).read_bytes() == expected, (command, name))
	# 終了
	return

def verify_unified_diff(binary: Path) -> None:
	"""差分の形式・非破壊・複数ファイルの適用を確認する
	固定件数の本文長 B と外部処理の時間 T に対して O(B + T)
	引数：
		binary: 検査する実行ファイル
	送出例外：
		AssertionError: 形式又は適用結果が期待と違う場合
		OSError: ファイル又は実行ファイルへアクセス出来ない場合
		subprocess.TimeoutExpired: 外部コマンドが時間上限を超えた場合
	"""
	# 名前順で出る各ファイルの見出と領域を仕様から構成する
	cases: list[tuple[str, bytes, bytes, bytes]] = sorted(unified_diff_cases())
	expected: bytes = b"".join(b"--- a/" + name.encode() + b"\n+++ b/" + name.encode() + b"\n" + hunk for name, _, _, hunk in cases)
	with tempfile.TemporaryDirectory() as directory:
		dir: Path = Path(directory)
		for name, src, _, _ in cases:
			(dir / name).write_bytes(src)
		result: subprocess.CompletedProcess[bytes] = run_process(
			[str(binary.resolve()), "--diff", "--no-lint", *[name for name, _, _, _ in reversed(cases)]],
			cwd=dir,
			capture_output=True
		)
		require(not result.returncode, result)
		require(
			result.stdout == expected and result.stderr == b"[notice] crlf.c: Input uses CRLF line endings; generated output uses LF\n" +
			f"Done. {len(cases)} would be formatted, 0 partial, 0 unchanged, 0 skipped.\n".encode(),
			result
		)
		for name, src, _, _ in cases:
			require((dir / name).read_bytes() == src, ("--diff changed the source", name))
		verify_diff_application(cases, result.stdout)
		# 無変更の対象には見出と領域を出さない
		unchanged: Path = dir / "unchanged.c"
		unchanged.write_bytes(b"int x;\n")
		result = run_process([str(binary.resolve()), "--diff", "--no-lint", unchanged.name], cwd=dir, capture_output=True)
		require(
			not result.returncode and not result.stdout and
			result.stderr == b"Done. 0 would be formatted, 0 partial, 1 unchanged, 0 skipped.\n",
			result
		)
		# 検査・書戻との併用でも，標準出力を其の儘統一差分として使える
		for entry, status, summary in (
			(
				["--check"],
				1,
				b"Formatting check: 0 unchanged, 1 would change, 0 partial, 0 skipped (not checked), 0 failed, 0 warning(s).\n"
			),
			(["--write"], 0, b"Formatted: unchanged.c\nDone. 1 formatted, 0 partial, 0 unchanged, 0 skipped.\n")
		):
			unchanged.write_bytes(b"int  count;\n")
			result = run_process([str(binary.resolve()), "--diff", "--no-lint", *entry, unchanged.name], cwd=dir, capture_output=True)
			require(result.returncode == status and result.stderr == summary, result)
			require(result.stdout == b"--- a/unchanged.c\n+++ b/unchanged.c\n@@ -1,1 +1,1 @@\n-int  count;\n+int count;\n", result)
		# 対応対象の無い要約も各件数を０とした要約の書式で標準エラーへ出し，差分は空とする
		empty: Path = dir / "empty"
		empty.mkdir()
		result = run_process([str(binary.resolve()), "--diff", str(empty.resolve())], capture_output=True)
		require(not result.returncode and not result.stdout and result.stderr == b"No supported files found.\n", result)
		# 文脈の本文にも表示用の置換を適用し，タブと異体字セレクターを保持
		safe: Path = dir / "safe.cjs"
		safe.write_bytes("const s = \"\t❤\ufe0f\u200b\u202e\";\nconsole.log(s);\n".encode())
		result = run_process([str(binary.resolve()), "--diff", "--no-lint", safe.name], cwd=dir, capture_output=True)
		require(not result.returncode and "\"\t❤\ufe0f??\"".encode() in result.stdout, result)
		require("\u200b".encode() not in result.stdout and "\u202e".encode() not in result.stdout, result)
	# 終了
	return

def verify_diff_alias_resources(binary: Path) -> None:
	"""別名が離れて報告されても，記述子と退避先の不足を入力の失敗にせず，外部の処理が引いた別名へ纏めない事を確認する
	対象数 F・原文の総量 B・外部処理の時間 T に対し O(F + B + T)
	引数：
		binary: 検査する実行ファイル
	送出例外：
		AssertionError: 差分・集計・原文保持又は終了状態が仕様と異なる場合
		OSError: 一時ファイル又は実行ファイルへアクセス出来ない場合
		subprocess.TimeoutExpired: 外部処理が時間上限を超えた場合
	"""
	# 別名と記述子の上限の検査
	# 本文だけのゴールデンテストでは別名と記述子の上限を設定出来ない為，既存の CLI 検査へ追加する
	with tempfile.TemporaryDirectory(prefix="shaveformat-diff-alias-") as directory:
		dir: Path = Path(directory)
		for name in "a", "b":
			(dir / name).mkdir()
		# 別名の後半を全て離し，３００組が同時に再利用を待つ入力と，退避量が 16 MiB を超える入力
		for count, suffix, src, hunk in (
			(300, ".c", b"int  value ;\n", b"@@ -1,1 +1,1 @@\n-int  value ;\n+int value;\n"),
			(10, ".json", b"{\"value\": \"" + b"a" * 0X100000 + b"\"}\n", b"")
		):
			paths: list[str] = []
			for idx in range(count):
				name: str = "f%03d%s" % (idx, suffix)
				shared: Path = dir / "a" / name
				shared.write_bytes(src)
				os.link(shared, dir / "b" / name)
				paths.extend(["a/" + name, "b/" + name])
			paths.sort()
			expected: bytes = (
				b"".join(b"--- a/" + path.encode() + b"\n+++ b/" + path.encode() + b"\n" + hunk for path in paths) if hunk else b""
			)
			summary: bytes = (
				f"Done. {count << 1 if hunk else 0} would be formatted, 0 partial, {0 if hunk else count << 1} unchanged, 0 skipped.\n".encode()
			)
			command: list[str] = [str(binary.resolve()), "--diff", "--no-lint", "--chars", "0", "a", "b"]
			if os.name == "posix":
				# 上限は検査する子だけに適用し，親の記述子と其の他の実行を変えない
				command = [
					sys.executable,
					"-c",
					"import os, resource, sys; "
					"soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE); "
					"resource.setrlimit(resource.RLIMIT_NOFILE, (256 if soft == resource.RLIM_INFINITY else min(256, soft), hard)); "
					"os.execv(sys.argv[1], sys.argv[1:])",
					*command
				]
			# 外部の処理が前半の別名を引き続けても，後半の別名を前半のパスへ纏めない事の確認
			stop: threading.Event = threading.Event()
			lookup: threading.Thread = (
				threading.Thread(target=look_up_until, args=([dir / path for path in paths if path.startswith("a/")], stop))
			)
			lookup.start()
			try:
				result: subprocess.CompletedProcess[bytes] = run_process(command, cwd=dir, capture_output=True)
			finally:
				stop.set()
				lookup.join()
			require(not result.returncode and result.stdout == expected and result.stderr == summary, result)
			for path in paths:
				require((dir / path).read_bytes() == src, ("--diff changed an alias", path))
				(dir / path).unlink()
	# 終了
	return

def verify_bom_declaration(binary: Path) -> None:
	"""拡張機能が渡す BOM 付の本文と，BOM と異なるエンコーディングの宣言の見送を照合する
	固定件数の本文長 B と外部処理の時間 T に対して O(B + T)
	引数：
		binary: 検査するフォーマッター
	送出例外：
		AssertionError: BOM と異なる宣言の入力を整形したか，見送の理由・元のバイトが異なる場合
		OSError: 子プロセスを起動出来ない場合
		subprocess.TimeoutExpired: 子プロセスが時間上限を超えた場合
	"""
	# BOM と異なる宣言の併存は BOM を除くと読みが変わる為に見送り（整形仕様 5.1），理由は宣言で受理しない値とする（整形仕様 11.3）
	for header in "# coding: shift_jis", "# -*- coding: gbk -*-":
		source: bytes = b"\xef\xbb\xbf" + (header + "\nalpha=\"表\"\n").encode()
		result: subprocess.CompletedProcess[bytes] = (
			run_process([str(binary), "--stdin", "--lang", "python", "--no-lint", "--fail-on-skip"], input=source, capture_output=True)
		)
		require(result.returncode == 1 and result.stdout == source, result)
		require(result.stderr == b"[skip] <stdin>: unsupported encoding\n", result)
	# BOM と同じ宣言と宣言の無い本文は UTF-8 として整形し，BOM 無の UTF-8 で出力する（整形仕様 5.1）
	for lang, header in ("python", "# coding: utf-8\n"), ("python", ""), ("ruby", ""):
		result = run_process(
			[str(binary), "--stdin", "--lang", lang, "--no-lint", "--fail-on-skip"],
			input=b"\xef\xbb\xbf" + (header + "alpha=\"表\"\n").encode(),
			capture_output=True
		)
		require(not result.returncode and result.stdout == (header + "alpha = \"表\"\n").encode(), result)
	# BOM の後の不正な UTF-8 は不透明なバイトとして読まない
	source = b"\xef\xbb\xbfint alpha=1; // \xE9\n"
	result = run_process([str(binary), "--stdin", "--lang", "c", "--no-lint", "--fail-on-skip"], input=source, capture_output=True)
	require(result.returncode == 1 and result.stdout == source and b"unsupported encoding" in result.stderr, result)
	# 終了
	return

def format_in_time(binary: Path, lang: str, source: bytes, limit: float, *options: str) -> subprocess.CompletedProcess[bytes]:
	"""標準入力を整形し，処理時間が上限の内に終わる事を確かめる
	実時間は環境の負荷で延びる為，子の CPU 時間を測れる環境では其れを照合し，実時間は停止の検出だけに使う
	入出力のバイト数 B・フォーマッターの実行時間 T に対して O(B+T)
	引数：
		binary: フォーマッターの実行ファイル
		lang: 入力の言語
		source: 入力
		limit: 処理時間の上限の秒数
		options: 追加の実引数
	戻値：
		子プロセスの実行結果
	送出例外：
		AssertionError: 処理時間が上限を超えた場合
		subprocess.TimeoutExpired: 子プロセスが停止した場合
		OSError: フォーマッターを起動出来ない場合
	"""
	# 整形と処理時間の計測
	before: os.times_result = os.times()
	result: subprocess.CompletedProcess[bytes] = (
		run_process([str(binary), "--stdin", "--lang", lang, *options], input=source, capture_output=True, timeout=20 * limit)
	)
	after: os.times_result = os.times()
	spent: float = (
		after.children_user + after.children_system - before.children_user - before.children_system if
		os.name == "posix" else
		after.elapsed - before.elapsed
	)
	require(spent < limit, (lang, source[:40], "processing time exceeded the limit", spent, limit))
	# 整形結果の返戻
	return result

def verify_time_bounds(binary: Path) -> None:
	"""過去に超線形の時間を要した入力と深いネストが，処理時間の上限の内に終わる事を検査する
	テストケース数 F・フォーマッターの最大実行時間 T に対して O(FT)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 処理時間・終了状態・通知が期待と異なる場合
		OSError: フォーマッターを起動出来ない場合
		subprocess.TimeoutExpired: フォーマッターが停止した場合
	"""
	# 深い制御構文と冗長なブロックも，上限内に処理を終え，異常終了しない（整形仕様 10.1，10.2）
	# 同じ位置で終わるネストの本体の後の空行も，本体毎に読み直さない
	# エラー回復は入力の長さの２乗で膨らむ為，数 KB の閉じないコメントの記号の並びは期限で打ち切る
	for case_name, lang, src, reasons in (
		("unmatched comment closers", "c", "*/\n" * 4000, (b"parsing exceeds the time limit", b"parser could not read the source")),
		("deep unbraced controls", "c", "void f(int a) {\n" + "if(a) " * 3200 + "x();\n}\n", ()),
		("deep unbraced controls with blank tail", "c", "void f(int a) {\n" + "if (a) " * 4000 + "x();\n" + "\n" * 8000 + "}\n", ()),
		("deep JavaScript blocks", "javascript", "function f(a) {\n" + "if (a) { " * 4000 + "x();" + " }" * 4000 + "\n}\n", ()),
		("deep C blocks", "c", "void f(int a) {\nif (a) " + "{ " * 4000 + "x();" + " }" * 4000 + " else { y(); }\n}\n", ())
	):
		result: subprocess.CompletedProcess[bytes] = format_in_time(binary, lang, src.encode(), 30, "--no-lint")
		require(
			not result.returncode and (any(reason in result.stderr for reason in reasons) if reasons else b"[skip]" not in result.stderr),
			(case_name, lang, result.returncode, result.stderr[:200])
		)
	# 開いた要素の名前をパーサーが失い，誤った終了タグ又はエラー領域を持つ HTML は，保護領域が入力全体に及ぶ時だけ見送る（整形仕様 5.4，5.5，附属書 A.1）
	# パーサーの手間が膨らむ其の他の深いネストは，解析１回毎の期限で打ち切るか上限の内に整形を終える（整形仕様 10.1）
	for src, is_skipped in (
		("<li><p>" * 5000 + "x", False),
		("<div a=/>" * 10000 + "</div>" * 10000, True),
		("<html>" + "<div>" * 5000 + "&amp;" * 50000 + "</html>", False),
		("<div>" + "<my-element>" * 92 + "<li><p>x</p></li></div>", False),
		("<my-element>" * 85 + "x" + "</my-element>" * 85, True),
		("<div>" * 1100 + "x" + "</div>" * 1100, True),
		("\r" + "<li><p>" * 5000 + "x", False)
	):
		result = format_in_time(binary, "html", src.encode(), 60)
		require(not result.returncode, (src[:20], result.stderr[:200]))
		# 解析の期限は実時間で環境負荷に依り先に届き得る為（整形仕様 10.1），見送る入力は期限の見送りも認める
		is_unread: bool = b"parser could not read the source" in result.stderr
		require(
			is_unread == is_skipped or is_skipped and b"parsing exceeds the time limit" in result.stderr,
			(src[:20], result.stderr[:200])
		)
	# 過去に超線形時間を要した入力グループも上限内で終わる事の検証
	else_chain: str = (
		"func f(a: Int) {\n\tif a == 0 {\n\t\t// c\n\t}" + "".join(f" else if a == {i} {{\n\t\t// c\n\t}}" for i in range(1, 1000)) +
		"\n}\n"
	)
	for lang, src in (
		("cpp", "// " + "日[" * 20000 + "\nint x;\n"),
		("scss", "a {\n" * 200 + "@mixin m() {}\n" * 300 + "}\n" * 200),
		("swift", else_chain),
		("swift", "let y = " + "x!+" * 6000 + "1\n"),
		("swift", "let v = a" + "".join(" ?? b%d * c%d << d%d" % (idx, idx, idx) for idx in range(3000)) + "\n"),
		("typescript", "x = new a!." + ".".join("m%d" % idx for idx in range(6400)) + "();\n"),
		("typescript", "const x = new A!." + ".".join("m%d" % idx for idx in range(8000)) + ";\n"),
		("ruby", "x = a" + " + a" * 8000 + "\n"),
		("python", "x = 1 if c else " * 2000 + "0\n"),
		("javascript", ("a" + "(" * 4000 + " // c\n1" + ")" * 4000 + ";\n") * 5),
		("javascript", "\n".join("{ // note%d" % idx for idx in range(1000)) + "\nx;\n" + "}\n" * 1000),
		("css", ("a:not(" * 600 + "b /* c */" + ")" * 600 + " {}\n") * 20),
		("html", "<a x=\"1\" y=\"" * 3000),
		("html", "<!--" * 4000),
		("c", "".join("int f%d(int a) { return (A) / a; }\n" % idx for idx in range(4000))),
		("go", "package p\n\nfunc ExampleX() {\n\tx()\n" + "".join("\t// line %d\n" % idx for idx in range(20000)) + "}\n"),
		("cpp", "// " + "あ。" * 40000 + "\nint x;\n"),
		("python", "#x\n" * 40000 + "x = 1\n"),
		("c", "void f(int x) { switch(x) { case 1:\n" + "a();\n" * 10000 + "// c\n" * 10000 + "} }\n"),
		("kotlin", "fun f() {\n" + "a()\n" * 10000 + "// c\n" * 10000 + "}\n"),
		("go", "package p\n\nfunc f() {\n" + "a()\n" * 10000 + "// c\n" * 10000 + "}\n"),
		("javascript", "".join("x%d = /a*/ // c\n" % idx for idx in range(20000))),
		("javascript", "f(function () {\nx();\n" + "// eslint-disable-next-line\n" * 20000 + "}, y);\n"),
		("javascript", "function f() {\nx();\n" + ("// " + "c" * 400 + "\n") * 10000 + "}\n"),
		("javascript", "/*a*/ " * 32000 + "\nx();\n"),
		("c", "void f() {\nx();\n" + "// c\n" * 20000 + " " * 20000 + "y();\n}\n"),
		("c", "void f() {\nx();\n" + "/* NOLINTNEXTLINE */ " * 100000 + "\n}\n"),
		("c", "".join("#define T%d T%d\n" % (idx, idx - 1) for idx in range(4000, 0, -1)) + "#define T0 a + b\nint x = T4000;\n"),
		("cpp", "void g() { h(" + "f<N + 1>(" * 800 + "0" + ")" * 800 + "); }\n"),
		(
			"kotlin",
			"fun f(a: Int) {\n\tvar x = 0\n\tif (a == 0) { x = 0 } " +
			"".join("else if (a == %d) { x = %d } " % (idx, idx) for idx in range(1, 1600)) + "else { x = 1 }\n}\n"
		),
		(
			"kotlin",
			"fun f(a: Int): Int {\n\tval y = if (a == 0) 0 " + "".join("else if (a == %d) %d " % (idx, idx) for idx in range(1, 3200)) +
			"else 0\n\treturn y\n}\n"
		),
		("ruby", "x = [" + ", ".join(["if a then 1 else 2 end"] * 8000) + "]\n"),
		(
			"ruby",
			"def f(a)\n  if a == 0\n    0\n" + "".join("  elsif a == %d\n    %d\n" % (idx, idx) for idx in range(1, 8000)) + "  end\nend\n"
		),
		("ruby", "x = " + "if a then " * 800 + "1" + " else 2 end" * 800 + "\n"),
		("csharp", "class K {\n\tint " + ", ".join("A%d = F(/* c */ %d)" % (idx, idx) for idx in range(4000)) + ";\n}\n"),
		(
			"javascript",
			"var " + ", ".join("a%d = f(/* c */ %d, function() { /* d */ return 1; })" % (idx, idx) for idx in range(4000)) + ";\n"
		),
		("javascript", "x = " + "(( // c\n" * 8000 + "1" + "))" * 8000 + ";\n"),
		("c", "void f() {\n" + "while (a > 0) {\n" * 400 + "g();\n" + "}\n" * 400 + "}\n"),
		("kotlin", "fun f() {\n" + "if (a > 0) {\n" * 400 + "g()\n" + "}\n" * 400 + "}\n"),
		("c", "int x = " + "( /* c */ " * 4000 + "1" + ")" * 4000 + ";\n"),
		("python", "x = " + "(  # c\n" * 4000 + "1" + ")" * 4000 + "\n"),
		("c", "// " + "これはtestです" * 16000 + "\nint x;\n"),
		("c", "// " + "あa/b.c" * 16000 + "\nint x;\n"),
		(
			"c",
			"#define T a + b\n" + "".join("#define U%d T\n" % idx for idx in range(8000)) + "#define BIG (" +
			" ".join("U%d" % idx for idx in range(8000)) + ")\nint x = BIG;\n"
		)
	):
		# 時間だけを見ると異常終了や即時の見送も合格に為る為，終了状態と見送の有無も確かめる
		# 開きのトークンが閉じない HTML は，保護領域が入力全体に及ぶ為に見送る（整形仕様 5.4）
		# 解析の期限は実時間で，環境の負荷に依り先に届き得る（整形仕様 10.1）
		result = format_in_time(binary, lang, src.encode(), 10, "--no-lint")
		require(
			not result.returncode and
			((b"[skip]" in result.stderr) == (lang == "html") or b"parsing exceeds the time limit" in result.stderr),
			(lang, src[:40], result.returncode, result.stderr[:200])
		)
		# パーサーが読めない連鎖はネストの上限内の為見送らず，８段の連鎖と同じくエラー領域を保つ部分整形とする
		if lang == "python" and src.startswith("x = 1 if c else "):
			require(result.stdout == src.encode() and b"formatting is partial" in result.stderr, result.stderr[:200])
	# 静的解析自身も時間の上限の内に終わる（他の検査は `--no-lint` で整形の側だけを見る為，検査の走査の膨らみは此処でしか現れない）
	# ドキュメントコメントの並びを基準点から１つずつ遡ると，遡りが毎回根から降り直す為に並びの長さの２乗に膨らむ
	for lang, src in (
		("ruby", "# comment line\n" * 32000 + "def two\n\treturn 7\nend\n"),
		("ruby", "".join("# c\n" * 8 + "def f%d\n\treturn 1\nend\n" % idx for idx in range(4000))),
		("typescript", "function f(" + ",".join("p%d" % idx for idx in range(8192)) + "){ return 1; }\n")
	):
		# 時間だけを見ると，異常終了や即時の見送も合格に為る為，終了状態と検査の実施も確かめる
		# 仮引数の個別の先頭走査も検出し，折返の費用は既定の無効指定で除く
		args: list[str] = ["--chars", "0"] if lang == "typescript" else []
		result = format_in_time(binary, lang, src.encode(), 10, "--fail-on-skip", *args)
		require(not result.returncode and b"[skip]" not in result.stderr, result.stderr[:400])
		require(b"[warn]" in result.stderr, "the static checker did not run")
	# 終了
	return

def verify_deep_nesting(binary: Path) -> None:
	"""再帰する構文の深いネストが，主スレッドよりスタックの小さい作業スレッドでも，異常終了せずに終わる事を検査する
	入力の総バイト数 B・フォーマッターの実行時間 T に対して O(B+T)
	引数：
		binary: フォーマッターの実行ファイル
	送出例外：
		AssertionError: 終了状態が期待と異なる場合
		OSError: ファイルの書込又はフォーマッターの起動が失敗する場合
		subprocess.TimeoutExpired: フォーマッターが停止した場合
	"""
	with tempfile.TemporaryDirectory(prefix="shaveformat-deep-nesting-") as temp:
		# リンクを辿らないフォーマッターへ渡す，実体のパス
		dir: Path = Path(temp).resolve()
		for name, src in (
			("unclosed_interpolations.scss", "a { b: " + "\"#{" * 12000 + "\n"),
			("nested_interpolations.scss", "a { b: " + "\"#{" * 50000 + "1" + "}\"" * 50000 + "; }\n"),
			("long_calculation.scss", "a { b: min(" + " + ".join(["1"] * 40000) + ", 1); }\n"),
			("nested_calculation.scss", "a { b: min(" + "(" * 40000 + "1" + ")" * 40000 + ", 1); }\n"),
			("nested_declarators.c", "X_API void f(" + "T a(" * 20000 + "int*x" + ")" * 20000 + ");\n"),
			("misread_divisions.js", "var yield = 1, x;\n" + "x=yield / `/`;\n" * 500)
		):
			(dir / name).write_text(src, encoding="UTF-8", newline="")
		# 複数のファイルを作業スレッドで整形する（整形・見送の別は問わない）
		result: subprocess.CompletedProcess[bytes] = (
			run_process([str(binary), "--check", "--no-lint", str(dir)], capture_output=True, timeout=120)
		)
		require(result.returncode in (0, 1), (result.returncode, result.stderr[:400]))
	# 終了
	return

def main() -> int:
	"""実行ファイルを指定して通常経路と原文保持を検査する
	テストケース数 F・外部処理の最大実行時間 T に対して O(FT)
	戻値：
		終了コード
	送出例外：
		AssertionError: 呼出先の検査で期待した契約との不一致を検出した場合
		OSError: 参照するファイルの読み書き又は子プロセスの起動が失敗する場合
		json.JSONDecodeError: 読み込んだ内容が有効な JSON でない場合
		subprocess.CalledProcessError: 呼び出した子プロセスが非零の終了値を返す場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
		SyntaxError: 解析する入力が対象の言語バージョンの有効な構文でない場合
		ValueError: 読み込んだ値が呼出先の受け入れる形式でない場合
	"""
	# 一時ディレクトリーで起動する検査も同じ実行ファイルを指す様に，指定を絶対パスへ解決した個別検査の実行
	binary: Path = (Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "build/shavefmt").resolve()
	verify_bom_declaration(binary)
	verify_unified_diff(binary)
	verify_diff_alias_resources(binary)
	verify_argument_exit(binary)
	verify_read_failures(binary)
	verify_filename_associations(binary)
	verify_directory_scan(binary)
	verify_first_line_associations(binary)
	verify_entry_consistency(binary)
	verify_html_encoding_declarations(binary)
	verify_path_encoding(binary)
	verify_reports_and_aliases(binary)
	verify_python_wrapping(binary)
	verify_error_zone_loss(binary)
	verify_partial_reports(binary)
	verify_python_annotations(binary)
	verify_postfix_chains(binary)
	verify_keyword_names(binary)
	verify_required_return_comments(binary)
	verify_restricted_line_breaks(binary)
	verify_javascript_comparisons(binary)
	verify_jsx_comments(binary)
	verify_type_combinations(binary)
	verify_control_bodies(binary)
	verify_nested_decls(binary)
	verify_empty_inputs(binary)
	verify_reading_boundaries(binary)
	# 標準入力の制御文字を EOF と誤認しない事の照合
	src: str = "const text = \"a\u001ab\"; console.log(text);\n"
	command: list[str] = [str(binary), "--stdin", "--lang", "javascript", "--chars", "20", "--no-lint", "--fail-on-skip"]
	first: bytes = run_process(command, input=src.encode(), capture_output=True, check=True).stdout
	require(b"a\x1ab" in first, "stdin was truncated at control-Z")
	# コメントの除去・閉括弧の同行化・HTML の終端処理で本文やトークンを壊さない
	preserved: list[tuple[str, str, str]] = [
		("cpp", "int F(int a,int b){return a+/*c*/++b;}\n", "a\\s*\\+\\s+\\+\\+b"),
		("javascript", "const s = `}\nelse text`; console.log(s);\n", "`}\\nelse text`"),
		("javascript", "const s = `}\nwhile(x);`; console.log(s);\n", "`}\\nwhile\\(x\\);`"),
		("javascript", "function F(){return/*\n*/1;}\n", "return;\\s+1;"),
		("javascript", "function F(){return/*\r*/1;}\n", "return;\\s+1;"),
		("html", "<img src=/assets/>\n", "src=/assets/>")
	]
	for lang, src, pattern in preserved:
		first: bytes = core_outputs(binary, lang, ("--no-lint",), [src.encode()])[0]
		require(re.search(pattern, first.decode()), (lang, "content or token changed", first))
	verify_time_bounds(binary)
	verify_deep_nesting(binary)
	# 貯留の返却漏は出力も終了状態も変えない為，常駐量でしか気付けない（走査カーソルの漏れは入力の１０００倍に達した事が有る）
	# `RUSAGE_CHILDREN` は同じ処理が起こした全ての子の最大値の為，計測用の子を１つ起こして其の中で測る
	if os.name == "posix":
		src: str = "class C { int F(int x) { if (x > 0) { return x + 1; } return 0; } }\n" * 4000
		probe: str = (
			"import resource, subprocess, sys\n"
			"data = sys.stdin.buffer.read()\n"
			"subprocess.run(sys.argv[1:], input=data, capture_output=True, check=True, timeout=45)\n"
			"print(resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)\n"
		)
		measured: subprocess.CompletedProcess[bytes] = run_process(
			[sys.executable, "-c", probe, str(binary), "--stdin", "--lang", "java", "--no-lint", "--fail-on-skip"],
			input=src.encode(),
			capture_output=True,
			timeout=60,
			check=True
		)
		# macOS はバイト，Linux はキビバイトで返す
		peak: int = int(measured.stdout) if sys.platform == "darwin" else int(measured.stdout) << 10
		# 期待構文と独立に解析した出力の構文を含む常駐量を検査し，使用を終えた構文木や作業領域の保持の退行も検出する
		# 入力に比例する分が線形で漏れ（入力の１０００倍）と区別出来る様，基礎量へ入力の７６８倍を足した上限で見る
		limit: int = 768 * len(src) + 0X1000000
		require(peak < limit, ("peak memory grew far beyond the input", peak, limit, len(src)))
		print(f"peak memory: {peak >> 20} MiB for {len(src) >> 10} KiB of input")
	# Swift の演算子へ密着したコメントは全ての開きを纏めて１度の再解析で修復する（整形仕様 5.5）
	glued: str = "".join("let v%d = 1\n" % idx for idx in range(20000)) + "let b = y" + " +/* c */1" * 40 + "\n"
	result: subprocess.CompletedProcess[bytes] = (
		run_process([str(binary), "--stdin", "--lang", "swift", "--no-lint"], input=glued.encode(), capture_output=True, timeout=30)
	)
	require(not result.returncode and b"[skip]" not in result.stderr and result.stdout.count(b"/* c */") == 40, result.stderr[:200])
	# パーサーの手間がコメントの並びの長さの２乗に膨らむ入力も，解析１回毎の期限で打ち切るか上限の内に整形を終える（整形仕様 5.5，10.1）
	# Ruby，PHP のデータ境界の試行解析も同じ期限を持ち，未完了を通常の解析不一致へ落とさない
	for lang, src in (
		("kotlin", "fun f() {\nval a = foo\n" + "// c\n" * 16000 + ".bar()\n}\n"),
		("php", "<?php\n$a = $foo\n" + "// c\n" * 16000 + "->bar();\n__halt_compiler();\nDATA\n"),
		("javascript", "a = foo\n" + "// c\n" * 16000 + ".bar()\n"),
		("typescript", "a = foo\n" + "/**/ " * 16000 + "\n.bar()\n"),
		("ruby", "x = a\n" + "# c\n" * 64000 + ".b\n__END__\nDATA\n"),
		("python", "def f():\n" + "    # c\n" * 8000 + "    return 1\n")
	):
		result: subprocess.CompletedProcess[bytes] = (
			run_process([str(binary), "--stdin", "--lang", lang, "--no-lint"], input=src.encode(), capture_output=True, timeout=60)
		)
		require(
			not result.returncode and (b"[skip]" not in result.stderr or b"parsing exceeds the time limit" in result.stderr),
			(lang, result.stderr[:200])
		)
		if b"[skip]" in result.stderr:
			# 期限切は整形途中の候補を返さず原文を保持する（整形仕様 9.1，10.1）
			require(result.stdout == src.encode(), (lang, "trial timeout changed the original"))
		elif lang in ("php", "ruby"):
			# 期限の内に境界を読めた場合はデータの全体と終端を保持する（整形仕様 5.6）
			require(result.stdout.endswith(b"\nDATA\n"), (lang, "trial parsing lost trailing data"))
	for lang, src in (
		("javascript", "x = 1; /*\n" + "// old line: doSomething(a, b, c);\n" * 4000 + "*/\ny = 2;\n"),
		("typescript", "a = 1 " + "/* b\n*/" * 8000 + " + 2;\n"),
		("php", "<?php\n$x = 1; /*\n" + "# old line: doSomething($a);\n" * 4000 + "*/\n$y = 2;\n")
	):
		result: subprocess.CompletedProcess[bytes] = (
			run_process([str(binary), "--stdin", "--lang", lang, "--no-lint"], input=src.encode(), capture_output=True, timeout=10)
		)
		require(b"[skip]" not in result.stderr, (lang, result.stderr[:200]))
	# 開きの修復に依り新たに行コメントに為る長い本文も，コメントの量で整形の可否を変えない（整形仕様 5.5）
	result: subprocess.CompletedProcess[bytes] = run_process(
		[str(binary), "--stdin", "--lang", "swift", "--no-lint"],
		input=("//* " + "n" * 0X100000 + "\nlet value = 1\n").encode(), # 0X100000 は 1 MiB の本文の長さ
		capture_output=True,
		timeout=10
	)
	require(
		not result.returncode and b"[skip]" not in result.stderr and result.stdout.endswith(b"\nlet value = 1\n"),
		result.stderr[:200]
	)
	# 文法が受理しない NUL は入力のエラーとして前後の境界ごと保ち，BOM・改行様式は部分整形の出力でも正規化する（整形仕様 5.1，5.4）
	guarded: bytes = b"\xef\xbb\xbf{\x00}\r\n"
	result: subprocess.CompletedProcess[bytes] = (
		run_process([str(binary), "--stdin", "--lang", "json", "--fail-on-skip"], input=guarded, capture_output=True)
	)
	require(
		not result.returncode and result.stdout == b"{\x00}\n" and b"formatting is partial" in result.stderr and
		b"[skip]" not in result.stderr,
		result
	)
	# ファイル書戻経路の検査
	with tempfile.TemporaryDirectory(prefix="shaveformat-runtime-") as temp:
		# macOS の一時領域はシンボリックリンクの `/var` を経る為，明示指定でもリンクを辿らないフォーマッターへ実体のパスを渡す
		dir: Path = Path(temp).resolve()
		verify_duplicate_paths(binary.resolve(), dir)
		path: Path = dir / "sample.json"
		path.write_bytes(b"\xef\xbb\xbf{ \"x\" : 1 }\r\n")
		run_process([str(binary), "--write", str(path)], capture_output=True, check=True)
		result: bytes = path.read_bytes()
		# 成功した出力は BOM 無・LF とする（整形仕様 5.1）
		require(not result.startswith(b"\xef\xbb\xbf") and b"\r" not in result, result)
		require(list(dir.iterdir()) == [path], "temporary file was left behind")
		# 末尾区切文字はパスの表記に過ぎない為，通常ディレクトリーをシンボリックリンクと誤認しない
		scan_dir: Path = dir / "scan"
		scan_dir.mkdir()
		(scan_dir / "formatted.c").write_bytes(b"int x;\n")
		scan_result: subprocess.CompletedProcess[bytes] = (
			run_process([str(binary), "--check", "--fail-on-skip", f"{scan_dir}{os.sep}"], capture_output=True)
		)
		require(not scan_result.returncode and b"symbolic link(s) not followed" not in scan_result.stderr, scan_result)
		(scan_dir / "formatted.c").unlink()
		scan_dir.rmdir()
		# `.h` は C++ として読む（整形仕様 3.1）
		header: Path = dir / "template.h"
		header.write_bytes(b"template <typename T> void Set(T Value) { value_ = Value; }\n")
		header_result: subprocess.CompletedProcess[bytes] = run_process([str(binary), "--write", str(header)], capture_output=True)
		require(not header_result.returncode and b"parser could not read the source" not in header_result.stderr.lower())
		expected_header: bytes = (
			b"/**\n *\n * @param Value\n */\ntemplate<typename T> void Set(T Value) {\n\t" b"value_ = Value;\n\treturn;\n}\n"
		)
		require(header.read_bytes() == expected_header, "C++ header reading did not preserve the complete definition")
		header.unlink()
		# 指定した文法の保護領域は入口の違いで見送らず，部分整形する（整形仕様 5.4, 9.1, 12.2）
		assumed: Path = dir / "assumed"
		assumed_src: bytes = b"function f(body: T) {\nreturn   body;\n}\n"
		assumed.write_bytes(assumed_src)
		stdin_assumed: subprocess.CompletedProcess[bytes] = (
			run_process([str(binary), "--stdin", "--lang", "javascript", "--no-lint"], input=assumed_src, capture_output=True)
		)
		assumed_result: subprocess.CompletedProcess[bytes] = (
			run_process([str(binary), "--lang", "javascript", "--no-lint", "--write", str(assumed)], capture_output=True)
		)
		require(not assumed_result.returncode and b"formatting is partial" in assumed_result.stderr, assumed_result)
		require(not stdin_assumed.returncode and b"formatting is partial" in stdin_assumed.stderr, stdin_assumed)
		require(assumed.read_bytes() == stdin_assumed.stdout, "assumed language changed the classification or output by entry")
		require(b"body: T" in assumed.read_bytes(), "partial formatting did not preserve the unrecognised syntax")
		assumed.unlink()
		# ハードリンク切断は書戻の通知とし，静的解析の警告へ数えない（整形仕様 9.2）
		original: bytes = b"{ \"x\" : 1 }\n"
		path.write_bytes(original)
		alias: Path = dir / "hard-link.json"
		os.link(path, alias)
		hard_link_result: subprocess.CompletedProcess[bytes] = (
			run_process([str(binary), "--write", str(path)], capture_output=True, check=True)
		)
		require(b"[notice] " in hard_link_result.stderr and b"hard link was broken" in hard_link_result.stderr, hard_link_result)
		require(hard_link_result.stdout.endswith(b"Done. 1 formatted, 0 partial, 0 unchanged, 0 skipped.\n"), hard_link_result)
		require(alias.read_bytes() == original and path.read_bytes() != original, "hard link contents were not separated")
		alias.unlink()
		# `--lang h` は拡張子の別名として，ファイルの `.h` と同じく C++ で読む（整形仕様 11.1）
		for src, expected in (
			(b"template <typename T> void Set(T Value) { value_ = Value; }\n", expected_header),
			(b"int init(void);\n", b"int init();\n")
		):
			stdin_header: bytes = (
				run_process([str(binary), "--stdin", "--lang", "h", "--no-lint"], input=src, capture_output=True, check=True).stdout
			)
			require(stdin_header == expected, ("--lang h did not read the source as C++ like a .h file", stdin_header))
		# macOS の拡張属性と権限の確認
		if sys.platform == "darwin":
			import pwd
			original = b"{\"x\":1}\n"
			path.write_bytes(original)
			run_process(["xattr", "-w", "com.shaveformat.test", "preserved", str(path)], check=True)
			run_process([str(binary), "--write", str(path)], capture_output=True, check=True)
			require(command_output(["xattr", "-p", "com.shaveformat.test", str(path)]).strip() == b"preserved")
			path.write_bytes(original)
			run_process(["chmod", "+a", f"user:{pwd.getpwuid(os.getuid()).pw_name} allow read", str(path)], check=True)
			try:
				access: list[bytes] = command_output(["ls", "-le", str(path)]).splitlines()[1:]
				failed: subprocess.CompletedProcess[bytes] = run_process([str(binary), "--write", str(path)], capture_output=True)
				require(failed.returncode == 1 and path.read_bytes() == original)
				require(access == command_output(["ls", "-le", str(path)]).splitlines()[1:])
				require(list(dir.iterdir()) == [path], "temporary file was left behind")
			finally:
				run_process(["chmod", "-N", str(path)], check=True)
			run_process([str(binary), "--write", str(path)], capture_output=True, check=True)
		# 標準出力への書込失敗の確認
		if os.name == "posix":
			def limit_output() -> None:
				"""原本に触れず，子の標準出力だけを書込不能にする"""
				# 子の標準出力の書込上限の設定
				resource.setrlimit(resource.RLIMIT_FSIZE, (0, 0))
				signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
				# 終了
				return
			empty: Path = dir / "empty"
			empty.mkdir()
			for args in ["--check", str(path)], ["--help"], ["--version"], [str(empty)]:
				with (dir / "stdout").open("wb") as output:
					failed: subprocess.CompletedProcess[bytes] = (
						run_process([str(binary), *args], stdout=output, stderr=subprocess.PIPE, preexec_fn=limit_output)
					)
				require(failed.returncode == 1 and b"failed to write stdout" in failed.stderr, args)
			# 明示指定のパスもリンクを経れば辿らず（木の外の実体を書き換えない），名指した物を読まなかった事を `--fail-on-skip` で失敗に数える
			# シンボリックリンク経由の明示パスの拒否確認
			real: Path = dir / "real"
			real.mkdir()
			(real / "sample.c").write_bytes(b"int  x;\n")
			(real / "formatted.c").write_bytes(b"int x;\n")
			(dir / "link").symlink_to(real)
			linked: str = str(dir / "link" / "sample.c")
			for args, code in (
				(["--check", str(real / "formatted.c"), linked], 0),
				(["--check", "--fail-on-skip", str(real / "formatted.c"), linked], 1),
				(["--write", "--fail-on-skip", linked], 1)
			):
				result: subprocess.CompletedProcess[bytes] = run_process([str(binary), *args], capture_output=True)
				require(result.returncode == code and b"1 symbolic link(s) not followed" in result.stdout, (args, result))
				# 原因の成分だけを知らせ，対処の表に無い対処を通知しない（整形仕様 11.3）
				require(result.stderr.decode() == f"[skip] {linked}: link component {dir / 'link'} is not followed\n", (args, result))
			require((real / "sample.c").read_bytes() == b"int  x;\n", "file behind a symbolic link was rewritten")
			# リンクの後の `..` を畳む前に元のパスを拒否し，通常のパスだけを集計
			result = run_process(
				[str(binary), "--check", "--fail-on-skip", str(real / "formatted.c"), str(dir / "link" / ".." / "real" / "formatted.c")],
				capture_output=True
			)
			require(result.returncode == 1 and b"1 symbolic link(s) not followed" in result.stdout, result)
			require(b"Formatting check: 1 unchanged, 0 would change" in result.stdout, result)
			require(b"link component" in result.stderr, result)
			# 行先の無いリンクを名指したパスも，不在のパスでなく辿らないリンクとして数える
			(dir / "dangling.c").symlink_to(dir / "missing.c")
			for args, code in (
				(["--check", str(real / "formatted.c"), str(dir / "dangling.c")], 0),
				(["--check", "--fail-on-skip", str(real / "formatted.c"), str(dir / "dangling.c")], 1)
			):
				result: subprocess.CompletedProcess[bytes] = run_process([str(binary), *args], capture_output=True)
				require(
					result.returncode == code and b"1 symbolic link(s) not followed" in result.stdout and b"path not found" not in result.stderr,
					(args, result)
				)
	print("runtime: byte preservation OK")
	# 全検査を通過した事の返戻
	return 0

if __name__ == "__main__":
	sys.exit(main())
