# 出力先の文字コードを生成用の実行ファイルの引数変換へ依存させず，成功した表だけを公開する
execute_process(
	COMMAND ${PROFILE_EMULATOR} "${PROFILE_GENERATOR}"
	OUTPUT_FILE "${PROFILE_OUTPUT}.tmp"
	COMMAND_ERROR_IS_FATAL ANY
)
file(RENAME "${PROFILE_OUTPUT}.tmp" "${PROFILE_OUTPUT}")
