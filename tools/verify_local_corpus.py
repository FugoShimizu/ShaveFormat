#! /usr/bin/env python3
"""`vendor` の文法のコーパスと例を整形し，パーサーがエラー無で読む入力に見送・部分整形・失敗が無い事と，全ての入力が再適用で変わらない事を確かめる
言語の処理系が拒む入力は，`REJECTED` に挙げた物だけ見送・部分整形を認める
拡張した文法が読む範囲と元の文法が読む範囲の違いは，`verify_grammar_extensions.py` で照合する
"""

from __future__ import annotations

from format_batch import format_batch
from verify_grammar_extensions import corpus_cases, ERROR_NODE, EXTENSIONS, sexpression

import argparse
import re
import sys

from pathlib import Path
from typing import NamedTuple

# リポジトリの最上位
ROOT: Path = Path(__file__).resolve().parent.parent

# 言語の ID と，文法の登録名と，コーパス・例を持つ `vendor` の文法のディレクトリー
LANGUAGES: tuple[tuple[str, str, str], ...] = (
	("c", "c", "tree-sitter-c"),
	("cpp", "cpp", "tree-sitter-cpp"),
	("csharp", "c-sharp", "tree-sitter-c-sharp"),
	("java", "java", "tree-sitter-java"),
	("go", "go", "tree-sitter-go"),
	("rust", "rust", "tree-sitter-rust"),
	("kotlin", "kotlin", "tree-sitter-kotlin"),
	("swift", "swift", "tree-sitter-swift"),
	("php", "php", "tree-sitter-php"),
	("javascript", "javascript", "tree-sitter-javascript"),
	("typescript", "typescript", "tree-sitter-typescript"),
	("typescriptreact", "tsx", "tree-sitter-typescript"),
	("ruby", "ruby", "tree-sitter-ruby"),
	("python", "python", "tree-sitter-python"),
	("json", "json", "tree-sitter-json"),
	("html", "html", "tree-sitter-html"),
	("css", "css", "tree-sitter-scss"),
	("scss", "scss", "tree-sitter-scss")
)

# 言語の処理系が拒む為に見送・部分整形を認める入力（言語の ID，コーパスの見出又は例のファイル名）
REJECTED: frozenset[tuple[str, str]] = frozenset(
	(
		("kotlin", "JetBrains PSI: kdoc/Simple"), # 閉じたコメントの後の `line 6 */`
		("kotlin", "NUL byte in unterminated multiline comment (regression: scanner must make progress)"), # 閉じないコメント
		("kotlin", "Annotation on its own line before a parenthesized expression"), # 実引数を閉じた後に，アノテーションを付ける式が無い
		("kotlin", "Annotation then a parenthesized expression on one line"), # 同上
		("kotlin", "Annotation then a parenthesized string on one line"), # 同上
		("javascript", "Yield expressions"), # ジェネレーターの外の `yield` の被演算子
		("javascript", "HTML Comments"), # 行の途中の `-->`
		("ruby", "call with array and block"), # 丸括弧の無い呼出の配列の実引数の後の波括弧のブロック
		("ruby", "un-terminated heredocs"), # 閉じないヒアドキュメント
		("python", "Function definitions"), # Python 2 の仮引数の分割代入
		("python", "Empty blocks"), # 本体の無いブロック
		("python", "mixed-spaces-tabs.py"), # タブと空白の混在に依るインデントの不一致
		("python", "python3.8_grammar.py"), # インデントの無い関数の本体
		("json", "Multiple top-level objects"), # 複数の最上位の値
		("css", "Mixins with interpolations and content"), # SCSS だけの補間
		("css", "Mixins with at-root"), # SCSS だけの補間
		("css", "Single-line comments"), # SCSS だけの行コメント
		("css", "Interpolation"), # SCSS だけの補間
		("css", "Each statements") # SCSS だけの変数
	)
)

# １回の起動で整形する入力の最大数
BATCH: int = 200

class Sample(NamedTuple):
	"""整形する１入力"""

	path: str # 入力を持つファイルのパス
	title: str # コーパスの見出又は例のファイル名
	source: str # 入力の本文（UTF-8 でないバイトはサロゲートのコードポイントで表す）
	is_error: bool # パーサーが構文エラーを示す入力か

def samples(directory: Path, grammar: str, dumpast: Path) -> list[Sample]:
	"""文法のコーパスの入力と，例のファイルを集める
	ファイル数 F・総文字数 L・解析量 P に対して O(F log F+L+P)
	引数：
		directory: `vendor` の文法のディレクトリー
		grammar: 文法の登録名
		dumpast: 構文エラーの有無を調べる `dumpast`
	戻値：
		入力の並び
	送出例外：
		OSError: 入力を読めないか，パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
		ValueError: コーパスの構造が不正な場合
	"""
	# 見出の属性で他の方言の文法だけに限る物を除いた，コーパスの入力
	found: list[tuple[Path, str, str]] = []
	for path in sorted((directory / "test/corpus").rglob("*.txt")):
		for title, source in corpus_cases(path.read_bytes().decode("UTF-8")):
			if not (dialects := re.findall(r"^:language\((\w+)\)$", title, re.M)) or grammar in dialects:
				found.append((path, title, source))
	# 例のファイル
	for path in sorted(directory.rglob("*." + EXTENSIONS.get(grammar, grammar))):
		if path.relative_to(directory).parts[0] in ("examples", "test"):
			found.append((path, path.name, path.read_bytes().decode("UTF-8", "surrogateescape")))
	# 構文エラーの有無を添えた入力の返戻
	return [
		Sample(
			str(path.relative_to(ROOT)),
			title,
			source,
			ERROR_NODE.search(sexpression(dumpast, source, grammar)) is not None
		) for path, title, source in found
	]

def problems_of(formatter: str, language: str, group: list[Sample], unused: set[tuple[str, str]]) -> list[str]:
	"""入力を整形し，違反を返す
	処理系が拒む入力の見送・部分整形は違反とせず，`unused` から除く
	入出力の総バイト数 B・実行時間 T に対して O(B+T)
	引数：
		formatter: フォーマッターの実行ファイル
		language: 言語の ID
		group: 入力の並び
		unused: 見送・部分整形を未だ見て居ない，処理系が拒む入力
	戻値：
		違反の説明
	送出例外：
		OSError: フォーマッターを起動出来ない場合
	"""
	# 初回と再度の整形
	firsts: list = (
		format_batch(formatter, [sample.source.encode("UTF-8", "surrogateescape") for sample in group], language, ("--no-lint",))
	)
	seconds: list = format_batch(formatter, [first.output for first in firsts], language, ("--no-lint",))
	found: list[str] = []
	for sample, first, second in zip(group, firsts, seconds):
		refused: list[str] = [line for line in first.messages if line.startswith("[skip]") or "formatting is partial" in line]
		if refused and (language, sample.title) in REJECTED:
			unused.discard((language, sample.title))
		elif refused and not sample.is_error:
			found.append(f"{sample.path}: {sample.title}: {refused[0]}")
		if errors := [line for line in first.messages if line.startswith("Error: ")]:
			found.append(f"{sample.path}: {sample.title}: {errors[0]}")
		elif second.output != first.output:
			found.append(f"{sample.path}: {sample.title}: not idempotent")
	# 違反の返戻
	return found

def main() -> int:
	"""指定した言語（既定は全て）のコーパスと例を整形し，違反が有れば非零で終える
	入力数 F・整形の最大実行時間 T に対して O(FT)
	戻値：
		成功なら０，違反が有れば１
	送出例外：
		OSError: 入力を読めないか，子プロセスを起動出来ない場合
		RuntimeError: パーサーが失敗したか，言語の入力が無い場合
		ValueError: コーパスの構造が不正な場合
	"""
	# 引数の読取
	parser: argparse.ArgumentParser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
	parser.add_argument("languages", nargs="*", help="言語の ID")
	args: argparse.Namespace = parser.parse_args()
	if unknown := set(args.languages) - {language for language, _, _ in LANGUAGES}:
		parser.error("unknown language: " + ", ".join(sorted(unknown)))
	total: int = 0
	failed: int = 0
	# 言語毎の整形と照合
	for language, grammar, directory in LANGUAGES:
		if args.languages and language not in args.languages:
			continue
		found: list[Sample] = samples(ROOT / "vendor" / directory, grammar, args.build_dir / "dumpast")
		if not found:
			raise RuntimeError(f"{language}: no samples")
		unused: set[tuple[str, str]] = {entry for entry in REJECTED if entry[0] == language}
		problems: list[str] = []
		for start in range(0, len(found), BATCH):
			problems += problems_of(str(args.build_dir / "shavefmt"), language, found[start:start + BATCH], unused)
		problems += [f"{title}: rejected input is formatted or missing" for _, title in sorted(unused)]
		for problem in problems:
			print(f"FAIL local corpus: {language}: {problem}", file=sys.stderr)
		print(f"{language}: {len(found)} samples ({sum(sample.is_error for sample in found)} with errors), {len(problems)} failed")
		total += len(found)
		failed += len(problems)
	print(f"local corpus: {total} samples, {failed} failed")
	# 違反が有れば非零の返戻
	return 1 if failed else 0

if __name__ == "__main__":
	sys.exit(main())
