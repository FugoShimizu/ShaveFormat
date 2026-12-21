#! /usr/bin/env python3
"""tools の Python が構築の要件の下限 (Python 3.10) の文法で読める事の検査
Python 3.12 から f-string の式の部分に外側と同じ引用符・バックスラッシュ・コメント・改行を書ける (PEP 701)
3.12 以降の処理系では其の形を字句解析で探し，其れより前の処理系では其の処理系の解析で確かめる
f-string 以外の新しい構文は，解析の対象のバージョン (3.10) で確かめる
"""

import ast
import io

from pathlib import Path

import sys
import tokenize

# 検査するファイルと下限のバージョン
TOOLS: Path = Path(__file__).resolve().parent
MINIMUM: tuple[int, int] = 3, 10
# 3.12 以降の字句解析だけが f-string を分けて返す
FSTRING_START: int|None = getattr(tokenize, "FSTRING_START", None)
FSTRING_MIDDLE: int|None = getattr(tokenize, "FSTRING_MIDDLE", None)
FSTRING_END: int|None = getattr(tokenize, "FSTRING_END", None)

def fstring_violations(source: str) -> list[int]:
	"""3.12 より前の f-string の文法で読めない f-string の開始行を返す
	本文長 N に対して O(N + T D)（T はトークン数，D は f-string のネストの深さ）
	引数：
		source: Python の本文
	戻値：
		外側と同じ区切の文字列・バックスラッシュ・コメント・三重でない f-string の改行を式の部分に持つ，最も外側の f-string の開始行
	送出例外：
		SyntaxError: 本文を字句解析出来ない場合
		tokenize.TokenError: 本文を字句解析出来ない場合
	"""
	# ネストした f-string の区切と開始行の走査
	found: list[int] = []
	stack: list[tuple[str, int]] = []
	for token in tokenize.generate_tokens(io.StringIO(source).readline):
		if token.type == FSTRING_END:
			stack.pop()
			continue
		# 最も内側の f-string の文字列の部分は，其の外側の式の部分に当たる
		enclosing: list[tuple[str, int]] = stack[:-1] if token.type == FSTRING_MIDDLE else stack
		if enclosing and (
			"\\" in token.string or token.type == tokenize.COMMENT or
			token.type == tokenize.NL and any(len(delimiter) == 1 for delimiter, _ in enclosing) or
			any(delimiter in token.string for delimiter, _ in enclosing)
		) and (not found or found[-1] != stack[0][1]):
			found.append(stack[0][1])
		if token.type == FSTRING_START:
			stack.append((token.string.lstrip("fFrR"), token.start[0]))
	# 違反の開始行の返戻
	return found

def file_violations(path: Path) -> list[str]:
	"""１ファイルを下限のバージョンの文法で読めるか確かめる
	本文長 N に対して O(N + T D)
	引数：
		path: 検査する Python のファイル
	戻値：
		読めない箇所の `パス:行: 理由` の一覧
	送出例外：
		OSError: ファイルを読めない場合
		UnicodeDecodeError: ファイルが UTF-8 でない場合
	"""
	# 下限のバージョンの構文と f-string の検査
	source: str = path.read_text(encoding="utf-8")
	try:
		ast.parse(source, str(path), feature_version=MINIMUM)
	except SyntaxError as e:
		# 処理系か下限のバージョンで読めない構文の返戻
		return [f"{path.name}:{e.lineno}: {e.msg}"]
	if FSTRING_START is None:
		# 3.12 より前の処理系が読めた本文の返戻
		return []
	# f-string の式の部分に 3.12 からの形を持つ箇所の返戻
	return [f"{path.name}:{line}: f-string requires Python 3.12" for line in fstring_violations(source)]

def main() -> int:
	"""tools の全ての Python を検査する
	戻値：
		全て読める場合は０，読めない箇所が在る場合は１
	送出例外：
		OSError: ファイルを読めない場合
	"""
	# 全ファイルの検査
	problems: list[str] = []
	for path in sorted(TOOLS.glob("*.py")):
		problems.extend(file_violations(path))
	for problem in problems:
		print(f"FAIL {problem}", file=sys.stderr)
	print(f"python syntax: {len(problems)} problems, Python {sys.version_info[0]}.{sys.version_info[1]}")
	# 検査結果の返戻
	return 1 if problems else 0

if __name__ == "__main__":
	sys.exit(main())
