#! /usr/bin/env python3
"""期待出力との整形回帰テストのテストケース毎の設定と期待の一覧を読む，検査のツールの共通の処理
一覧 `test_data/golden/cases.tsv` は１行に１件で，テストケースの `言語/名前`・種類・内容をタブで区切り，名前と種類の昇順に並べる
既定幅で整形し，全体が整形されるテストケースは一覧に載せない
"""

from __future__ import annotations

from pathlib import Path

# 種類（行幅，失敗の理由，部分整形で原文の儘に保つ箇所の説明，見送の理由）
KINDS: frozenset[str] = frozenset({"chars", "fail", "partial", "skip"})
# 原文を其の儘返す期待の種類
REJECTIONS: frozenset[str] = frozenset({"fail", "skip"})

def read_settings(golden: Path) -> dict[Path, dict[str, str]]:
	"""一覧を読み，入力毎の設定と期待を返す
	一覧のバイト数 B に対して期待値 O(B)
	引数：
		golden: テストケースのパス
	戻値：
		入力のパス → 種類 → 内容
	送出例外：
		OSError: 一覧を読めない場合
		UnicodeDecodeError: 一覧を UTF-8 として読めない場合
		ValueError: ３列でない行，種類の不正な行，内容の無い行，昇順でない行又は入力の無い名前が在る場合
	"""
	# 行毎の照合と，入力毎の振分
	settings: dict[Path, dict[str, str]] = {}
	last: tuple[str, ...] = ()
	for line in (golden / "cases.tsv").read_text(encoding="UTF-8").splitlines():
		name, kind, text = (*line.split("\t"), "", "")[:3]
		path: Path = golden / (name + ".in")
		if line.count("\t") != 2 or kind not in KINDS or not text or (name, kind) <= last or not path.is_file():
			raise ValueError("invalid line in cases.tsv: " + line)
		last = name, kind
		settings.setdefault(path, {})[kind] = text
	# 入力毎の設定と期待の返戻
	return settings
