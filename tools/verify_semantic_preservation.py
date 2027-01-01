#! /usr/bin/env python3
# 整形前後の意味等価の検証
# Shave Format の整形前後で，空白等を除いた構文木の意味構造を比較する
# 構造・演算子・内容の比較で変質を検出するが，型解決や実行時の等価性を証明する物ではない
# 括弧除去に依る構造の変化は頂点ノード型の差として検出する
# 正しい冗長括弧除去（`(a + b)` → `a + b`）は両者から括弧を剥がせば一致し，誤検出しない
# 使方：
# python3 tools/verify_semantic_preservation.py # 独立した正誤対・全ゴールデンテストの照合
# python3 tools/verify_semantic_preservation.py ruby cpp # 言語フィルター
from __future__ import annotations

from semantic_core import AUXILIARY_PARSERS, DUMPAST
from semantic_golden import golden_semantic_check, ruby_spelling_check
from semantic_self_check import self_check
from semantic_tables import LANGS

import sys

def main() -> int:
	"""独立した正誤対・ゴールデンテストを検証し結果を返す
	対象テストケース数 F・１テストケースの最大検査時間 T に対して O(FT)
	戻値：
		検証成功なら０，失敗なら１
	送出例外：
		OSError: 参照するファイルの読書き又は子プロセスの起動が失敗する場合
		RuntimeError: 呼出先の整形又は検証が失敗する場合
		ValueError: 読み込んだ値が呼出先の受け入れる形式でない場合
		json.JSONDecodeError: 読み込んだ内容が有効な JSON でない場合
		subprocess.TimeoutExpired: 呼び出した子プロセスが制限時間内に完了しない場合
	"""
	# 検査環境と対象言語の確認
	if not DUMPAST.is_file():
		print(f"missing binary: {DUMPAST}", file=sys.stderr)
		# バイナリー欠如の異常終了の返戻
		return 1
	filters: set[str] = set(sys.argv[1:])
	if unknown := filters - LANGS.keys():
		print(f"invalid arguments: {sorted(unknown)}", file=sys.stderr)
		# 不正な引数の失敗の返戻
		return 1
	keys: list[str] = [key for key in LANGS if not filters or key in filters]
	for key, parser in AUXILIARY_PARSERS.items():
		if key in keys:
			print("AUXILIARY " + key + ": " + parser.get_identity())
	# 比較ツールの誤検出・見逃しの確認
	comparison_excluded: list[str] = []
	comparison_failures: list[str] = self_check(keys, comparison_excluded)
	for reason in comparison_excluded:
		print("EXCLUDED semantic self check: " + reason)
	for problem in comparison_failures:
		print(f"FAIL semantic self check: {problem}", file=sys.stderr)
	# 全ての既存の候補で構造・内容・ドキュメントの保存を独立に照合する
	golden_count: int
	golden_failures: list[str]
	golden_excluded: list[str]
	golden_count, golden_failures, golden_excluded = golden_semantic_check(keys)
	for reason in golden_excluded:
		print("EXCLUDED golden structure: " + reason)
	for problem in golden_failures:
		print("FAIL golden semantic: " + problem, file=sys.stderr)
	# 宣言付の Ruby のトークンのバイト列の照合
	spelling_count: int
	spelling_failures: list[str]
	spelling_excluded: list[str]
	spelling_count, spelling_failures, spelling_excluded = ruby_spelling_check() if "ruby" in keys else (0, [], [])
	for reason in spelling_excluded:
		print("EXCLUDED golden spelling: " + reason)
	for problem in spelling_failures:
		print("FAIL golden spelling: " + problem, file=sys.stderr)
	print("\n=== 検証結果 ===")
	print(f"自己検査の正誤対の対象外 {len(comparison_excluded)} 件")
	print(f"golden {golden_count} 件: {len(golden_failures)} 件の不一致，全体の構造照合の対象外 {len(golden_excluded)} 件")
	print(f"宣言付の Ruby のトークンのバイト列 {spelling_count} 件: {len(spelling_failures)} 件の不一致，対象外 {len(spelling_excluded)} 件")
	print("FAILED" if comparison_failures or golden_failures or spelling_failures else "ALL_OK")
	# 失敗が無い場合の `0` の返戻
	return 1 if comparison_failures or golden_failures or spelling_failures else 0

if __name__ == "__main__":
	sys.exit(main())
