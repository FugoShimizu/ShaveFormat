#! /usr/bin/env python3
"""期待出力との整形回帰テストのケースの段
入力を既定幅（一覧 `test_data/golden/cases.tsv` に `chars` が在る場合は其の行幅）で整形し，同名の `.out` とバイト単位で比較する
同名の `.warn` が在る場合は静的解析の警告の一覧（`行:桁: 本文` 形式）も比較し，無い場合は警告を比較しない
入力の無い `.out` 等の残りは，照合されない期待として失敗とする
一覧に `skip` が在る場合は其の理由での見送，`fail` が在る場合は其の理由での失敗と原文の返戻を検証する（整形仕様 9.1）
一覧の `partial` の有無と部分整形経路の使用が一致する事，整形結果を再度整形して変わらない事（不動点）も検証する
見送は出力が入力と同一に為り，比較だけでは退行を検出出来ない為，`skip` が無いのに見送られたら失敗とする
テストケースの名前は `対象_条件_必要な区別` を英小文字の `snake_case` で表し，言語に共通の観点には同じ名前を使う
名前の語は `documentation`，`statement`，`parameter`，`argument`，`paren`，`narrow`（狭い行幅），`unlimited`（行幅０），`error`（構文エラー），`unclosed`（閉じないリテラル・括弧）等に揃える
同じ観点の条件の違いは既存のテストケースへ足し，行幅・見送・失敗・部分整形の期待が違う物，又は別の失敗原因を区別する物だけを分ける
言語の仕様に無い構文のテストケースは作らず，言語に固有の機能は其の機能の名前とする
使方：`python3 tools/golden_cases.py フォーマッター 失敗数の保存先 [言語 ...]`
"""

from __future__ import annotations

from format_batch import format_batch, Formatted
from golden_settings import read_settings

import difflib
import re
import sys

from pathlib import Path
from typing import NamedTuple

# テストケースのパス
GOLDEN: Path = Path(__file__).resolve().parent.parent / "test_data/golden"
# 失敗の報告に出す差分の行数の上限
DIFF_LINES: int = 40
# 同じ行の中身の無い囲みのコメント（`/**/`，`/* */`，`/*!*/` 等，説明の無いドキュメントへ概要を書く為の空の論理行を持つ `/** */` は整形仕様 8.3 の例外の為に数えない）
EMPTY_COMMENT: re.Pattern[bytes] = re.compile(rb"/\*\*/|/\*!?[ \t]*\*/")
# 部分整形の通知
PARTIAL: re.Pattern[str] = re.compile(r"formatting is partial|Embedded code was left as is:")
# 見送の通知
SKIP: re.Pattern[str] = re.compile(r"^\[skip\] <stdin>(?::[0-9]+:[0-9]+)?: ")

class Case(NamedTuple):
	"""１つのテストケース"""

	path: Path # 入力のパス
	source: bytes # 入力
	options: tuple[str, ...] # 行幅の指定
	settings: dict[str, str] # 一覧の設定と期待

def diff(expected: bytes, actual: bytes) -> str:
	"""期待と実際の差分を上限の行数迄で返す
	両者の行数 N, M に対して最悪 O(NM)
	引数：
		expected: 期待するバイト列
		actual: 実際のバイト列
	戻値：
		差分のテキスト
	"""
	# 改行の有無を区別する差分の組立
	lines: list[str] = list(
		difflib.unified_diff(
			expected.decode("UTF-8", errors="backslashreplace").splitlines(keepends=True),
			actual.decode("UTF-8", errors="backslashreplace").splitlines(keepends=True),
			"expected",
			"actual"
		)
	)
	# 上限迄の差分の返戻
	return "".join(line if line.endswith("\n") else line + "\n\\ No newline at end of file\n" for line in lines[:DIFF_LINES])

def check(case: Case, result: Formatted) -> str|None:
	"""初回の整形の結果を期待と照合し，違反の説明を返す
	入出力のバイト数 B に対し，一致する場合は O(B)
	引数：
		case: テストケース
		result: 整形の結果
	戻値：
		違反の説明（違反が無ければ `None`）
	送出例外：
		OSError: 期待のファイルを読めない場合
	"""
	# 保持契約を満たす配置の無い失敗は，理由の通知と原文の返戻の双方を検証し，整形結果の検査は行わない
	msg: str = "\n".join(result.messages)
	failure: str|None = case.settings.get("fail")
	if failure is not None:
		if f"Error: formatter defect, left unchanged: <stdin>: {failure}" not in result.messages:
			# 理由の違う結果の返戻
			return f"expected the formatting to fail ({failure})\n{msg}"
		# 原文を保った失敗かの返戻
		return None if result.output == case.source else "the failed formatting did not return the input unchanged"
	if any(line.startswith("Error: ") for line in result.messages):
		# 予期しない失敗の返戻
		return f"shavefmt exited non-zero\n{msg}"
	output: Path = case.path.with_suffix(".out")
	if not output.exists():
		# 期待の無い事の返戻
		return "missing .out (write the expected output from the specification)"
	# 見送の有無と理由の照合
	skip: str|None = case.settings.get("skip")
	skipped: list[str] = [line[match.end():] for line in result.messages if (match := SKIP.match(line))]
	if skip is not None:
		if not skipped:
			# 見送られなかった事の返戻
			return "expected skip but the file was formatted"
		if "\n".join(skipped) != skip:
			# 理由の違う見送の返戻
			return f"skip reason changed\n  expected: {skip}\n  actual:   {skipped[0]}"
	elif skipped:
		# 予期しない見送の返戻
		return f"unexpected skip ({skipped[0]})"
	# 部分整形の有無の照合
	is_partial: bool = PARTIAL.search(msg) is not None
	if ("partial" in case.settings) != is_partial:
		# 部分整形の有無の違いの返戻
		return (
			"unexpected partial formatting (the input contains a protected region)" if
			is_partial else
			"expected partial formatting of a protected region but the whole file was formatted"
		)
	# 製品は中身の無いコメントを生成しない為，入力に元から在る物を超える数を期待結果と整形結果の双方で失敗とする
	expected: bytes = output.read_bytes()
	counts: list[int] = [len(EMPTY_COMMENT.findall(text)) for text in (case.source, expected, result.output)]
	if max(counts) > counts[0]:
		# 中身の無いコメントの増加の返戻
		return f"an empty comment that the input does not have (input {counts[0]}, expected {counts[1]}, actual {counts[2]})"
	if result.output != expected:
		# 期待との差分の返戻
		return "\n" + diff(expected, result.output)
	# 違反の無い事の返戻
	return None

def check_warnings(case: Case, result: Formatted) -> str|None:
	"""静的解析の警告を期待と照合し，違反の説明を返す
	警告のバイト数 B に対し，一致する場合は O(B)
	引数：
		case: テストケース
		result: 初回の整形の結果
	戻値：
		違反の説明（違反が無ければ `None`）
	送出例外：
		OSError: 期待のファイルを読めない場合
	"""
	# 警告を比較するケースかの確認
	path: Path = case.path.with_suffix(".warn")
	if not path.exists():
		# 比較しない事の返戻
		return None
	# 名前を除いた警告の並びの照合
	expected: bytes = path.read_bytes()
	actual: bytes = (
		"".join(line.removeprefix("[warn] <stdin>:").removeprefix("[warn] ") + "\n" for line in result.messages).encode()
	)
	# 差分の返戻
	return None if actual == expected else "\n" + diff(expected, actual)

def check_group(binary: str, lang: str, cases: list[Case]) -> list[str]:
	"""言語と行幅の同じテストケースを纏めて整形し，違反の一覧を返す
	入出力の総バイト数 B・整形の実行時間 T に対し，違反が無い場合は O(B + T)
	引数：
		binary: フォーマッターの実行ファイル
		lang: 入力の言語
		cases: 言語と行幅の同じテストケース
	戻値：
		違反の報告の一覧（違反したテストケース毎に１つ）
	送出例外：
		OSError: 入力・期待を読めないか，フォーマッターを起動出来ない場合
	"""
	# 初回の整形と期待の照合
	options: tuple[str, ...] = cases[0].options
	results: list[Formatted] = format_batch(binary, [case.source for case in cases], lang, options)
	problems: dict[Path, str] = {}
	for case, result in zip(cases, results):
		if (problem := check(case, result)) is not None:
			problems[case.path] = f": {problem}"
	# 初回が無変更なら同じ入力の再実行と為る為，不動点の追加検証は不要
	changed: list[tuple[Case, Formatted]] = [
		(case, result) for case, result in zip(cases, results) if case.path not in problems and result.output != case.source
	]
	# 出力の比較だけでは，非不動点の１巡目の姿を期待値として固定して仕舞い，振動が検出出来ない
	if changed:
		for (case, result), second in zip(changed, format_batch(binary, [result.output for _, result in changed], lang, options)):
			# ２巡目の見送は原文を返して一致として通る為，失敗に数える
			if any(line.startswith(("Error: ", "[skip]")) for line in second.messages):
				problems[case.path] = " (idempotence): second pass exited non-zero or skipped"
			elif second.output != result.output:
				problems[case.path] = f" (idempotence): second pass differs\n{diff(result.output, second.output)}"
	for case, result in zip(cases, results):
		if case.path not in problems and (problem := check_warnings(case, result)) is not None:
			problems[case.path] = f" (warnings):{problem}"
	# 違反の報告の返戻
	return [f"FAIL {lang}/{path.stem}{problem}" for path, problem in problems.items()]

def main() -> int:
	"""選んだ言語のテストケースを検査し，件数と失敗数を書く
	テストケースの総入出力バイト数 B・整形の実行時間 T に対し，違反が無い場合は O(B + T)
	戻値：
		検査を完了した場合は０，テストケースが無い場合は１
	送出例外：
		OSError: 入力・期待・記録を読書き出来ないか，フォーマッターを起動出来ない場合
		UnicodeDecodeError: 一覧を UTF-8 として読めない場合
		ValueError: 一覧に不正な行が在る場合
	"""
	# 言語と行幅の同じテストケースの収集
	binary, record, *langs = sys.argv[1:]
	settings: dict[Path, dict[str, str]] = read_settings(GOLDEN)
	groups: dict[tuple[str, tuple[str, ...]], list[Case]] = {}
	total: int = 0
	for path in sorted(GOLDEN.glob("*/*.in")):
		if langs and path.parent.name not in langs:
			continue
		own: dict[str, str] = settings.get(path, {})
		options: tuple[str, ...] = ("--chars", own["chars"]) if "chars" in own else ()
		groups.setdefault((path.parent.name, options), []).append(Case(path, path.read_bytes(), options, own))
		total += 1
	if not total:
		print("golden: no test cases selected", file=sys.stderr)
		# テストケースの無い事の返戻
		return 1
	# 入力の無い期待は照合されない為，改名・削除の残りとして失敗に数える
	orphans: list[Path] = [
		path for path in sorted(GOLDEN.glob("*/*")) if (not langs or path.parent.name in langs) and
		(path.suffix not in {".in", ".out", ".warn"} or not path.with_suffix(".in").is_file())
	]
	for path in orphans:
		print(f"FAIL {path.parent.name}/{path.name}: no input for this file", file=sys.stderr)
	# 纏まり毎の検査と報告
	failed: int = len(orphans)
	for (lang, _), cases in groups.items():
		for problem in check_group(binary, lang, cases):
			failed += 1
			print(problem, file=sys.stderr)
	Path(record).write_text(f"{total} {failed}\n", encoding="UTF-8", newline="\n")
	# 検査の完了の返戻
	return 0

if __name__ == "__main__":
	sys.exit(main())
