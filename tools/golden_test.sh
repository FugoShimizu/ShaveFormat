#!/bin/bash
# 期待出力との整形回帰テスト
# テストケースと付随ファイルの照合は `tools/golden_cases.py` が行い，其の後に条文の性質を確かめる検査を続ける
# 期待結果は仕様から人が作る
# 整形結果から期待結果を作る手段は用意しない
# 実行結果を期待結果にすると其の時点の実装のエラーが正解として固定され，此の検査が退行を検出出来なく為る
# 検査が落ちたら，実装と期待結果の何方が仕様に沿うかを条文と照らして１件ずつ吟味する
# 使方：
# tools/golden_test.sh # 全件チェック
# tools/golden_test.sh cpp javascript # 言語フィルター
# SHAVEFMT_BIN=build_release/shavefmt tools/golden_test.sh # 検査するフォーマッターの指定（既定は build/shavefmt）
# SHAVEFMT_JOBS=4 tools/golden_test.sh # 同時に走らせる検査の数（既定は２，作業機の負荷の上限）
# SHAVEFMT_SKIP_STATIC=1 tools/golden_test.sh # フォーマッターを実行しない静的な段を飛ばす（入力も判定も環境に依らない為，CI は１環境だけで流す）
set -u;
export LC_ALL=C;
ROOT="$(cd "$(dirname "$0")/.." && pwd)";
FMT="${SHAVEFMT_BIN:-${ROOT}/build/shavefmt}";
SKIP_STATIC="${SHAVEFMT_SKIP_STATIC:-0}";
GOLDEN="${ROOT}/test_data/golden";

FILTERS=("$@");

if [ ! -x "${FMT}" ]; then
	echo "missing formatter: ${FMT}" >&2;
	exit 1;
fi

if [ ! -d "${GOLDEN}" ]; then
	echo "missing fixtures dir: ${GOLDEN}" >&2;
	exit 1;
fi

# 存在しない言語を指定して０件の検査を成功扱いしない
if (( ${#FILTERS[@]} )); then
	for filter in "${FILTERS[@]}"; do
		case "${filter}" in
			""|.|..|*/*)
				echo "invalid language filter: ${filter}" >&2;
				exit 1;
				;;
		esac
		if [ ! -d "${GOLDEN}/${filter}" ]; then
			echo "unknown language filter: ${filter}" >&2;
			exit 1;
		fi
	done
fi

# 段階の所要時間の表示（検査自体の時間を見て最適化する為）
timed() {
	local name="$1";
	shift;
	local start="${SECONDS}";
	"$@";
	local status=$?;
	echo "time ${name}: $((SECONDS - start))s" >&2;
	return "${status}";
}

# フォーマッターを実行しない静的な段の所要時間の表示（飛ばす指定が有れば実行しない）
static_timed() {
	if [ "${SKIP_STATIC}" = 1 ]; then return 0; fi
	timed "$@";
}

if ! TMP_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/golden.XXXXXX")"; then
	echo "golden: could not create the temporary root" >&2;
	exit 1;
fi

trap 'rm -rf "${TMP_ROOT}"' EXIT;
RECORD="${TMP_ROOT}/cases";

if ! timed cases python3 "${ROOT}/tools/golden_cases.py" "${FMT}" "${RECORD}" ${FILTERS[@]+"${FILTERS[@]}"}; then
	echo "golden: the case runner failed" >&2;
	exit 1;
fi

if ! read -r TOTAL FAIL < "${RECORD}"; then
	echo "golden: could not read the case counts" >&2;
	exit 1;
fi

# 使う標準記号に対するインクルードの不足（手元の推移的なインクルードに頼ると他環境で壊れる）
if ! static_timed includes python3 "$(dirname "${BASH_SOURCE[0]}")/verify_includes.py"; then : "$((++FAIL))"; fi
# 綴りの固定した名前付の葉の表と文法の定義の一致（文法の更新で表が古く為ると予約語・リテラルの空白が変わる）
if ! static_timed fixed_spelling python3 "$(dirname "${BASH_SOURCE[0]}")/verify_fixed_spelling_leaves.py" --build-dir "$(dirname "${FMT}")"; then
	: "$((++FAIL))";
fi
# 文法の全ての種別・役割・並びがテストケースの入力に現れるか（整形仕様 12.1，テストケースの統合・削除で失う形を見付ける）
if ! static_timed syntax_coverage python3 "$(dirname "${BASH_SOURCE[0]}")/verify_syntax_coverage.py" --build-dir "$(dirname "${FMT}")"; then
	: "$((++FAIL))";
fi
# 期待結果其の物が条文に適うか（フォーマッターを動かさず `.out` だけを読み，実行結果を期待結果にする過ちを防ぐ）
if ! static_timed golden_spec python3 "$(dirname "${BASH_SOURCE[0]}")/verify_golden_spec.py"; then : "$((++FAIL))"; fi
# 経路の分離・コメント非依存・空行の不変性（整形仕様 2.2, 12.1）は，中核の出力の観測をテストケース毎とディレクティブを含む記法の並びで比べて確かめる
if ! timed comment_separation python3 "$(dirname "${BASH_SOURCE[0]}")/verify_comment_separation.py" "${FMT}"; then
	: "$((++FAIL))";
fi
# テストケースに無い形の冪等性（整形仕様 2.3）は，人が書いたテストケースだけでは覆えない為に入力を組み立てて確かめる
if ! timed generated_idempotence python3 "$(dirname "${BASH_SOURCE[0]}")/verify_generated_idempotence.py" "${FMT}"; then
	: "$((++FAIL))";
fi
# 保護領域のトークンの綴りと順の保持（整形仕様 5.4）は，人が書いたエラーの形だけでは覆えない為に演算子・括弧を差し込んだ入力で確かめる
if ! timed error_tokens python3 "$(dirname "${BASH_SOURCE[0]}")/verify_error_tokens.py" "${FMT}"; then : "$((++FAIL))"; fi
# 行幅に依らない冪等性（整形仕様 2.3）とコメントの深さ（整形仕様 8.5），行末へ空白を足した入力の終了コードの契約（整形仕様 11.3）をテストケースの変種で確かめる
if ! timed case_variants python3 "$(dirname "${BASH_SOURCE[0]}")/verify_case_variants.py" "${FMT}"; then : "$((++FAIL))"; fi
# 型の後の `<` の括弧（整形仕様 6.4 の型と式の曖昧さ）は，文法が型の位置に許す種類の全数を人が書いたテストケースだけでは覆えない為に種類毎の入力で確かめる
if ! timed type_tail_angle python3 "$(dirname "${BASH_SOURCE[0]}")/verify_type_tail_angle.py" "${FMT}"; then : "$((++FAIL))"; fi

# 可変事実と幅要約の再利用をしないテスト専用の基準側との照合（時間は合否と分離する）
REFERENCE="$(dirname "${FMT}")/shavefmt_reference";

if [[ "${FMT}" == *.exe ]]; then REFERENCE="${REFERENCE}.exe"; fi

REFERENCE_COMMAND=(
	python3 "$(dirname "${BASH_SOURCE[0]}")/verify_reference_comparison.py"
	"${FMT}" "${REFERENCE}" "${TMP_ROOT}/reference-failures"
);

if ! timed reference_comparison "${REFERENCE_COMMAND[@]}"; then
	if [ -f "${TMP_ROOT}/reference-failures" ]; then
		REFERENCE_FAIL="$(cat "${TMP_ROOT}/reference-failures")";
		FAIL="$((FAIL + REFERENCE_FAIL))";
	else
		: "$((++FAIL))";
	fi
fi

# 工程の間の遮断（整形仕様 4）と，ドキュメント・コメントが引用する名前の実在は出力に現れない為，ソースの側から機械的に確かめる
if ! static_timed design_invariants python3 "$(dirname "${BASH_SOURCE[0]}")/verify_design_invariants.py"; then : "$((++FAIL))"; fi

echo "golden: ${TOTAL} cases, ${FAIL} failed";
(( !FAIL ));
