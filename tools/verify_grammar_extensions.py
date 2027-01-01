#! /usr/bin/env python3
"""`vendor` のコーパスを元の文法と拡張した文法で解析し，意図しない構文木の変更を検出する"""

from dump_batch import dump_source
from format_batch import format_batch

import argparse
import collections
import itertools
import json
import pathlib
import re
import subprocess
import sys
import tempfile

from collections.abc import Iterator
from unittest.mock import patch

# S 式のエラーノード又は欠落の開始
ERROR_NODE: re.Pattern[str] = re.compile(r"\((?:ERROR|MISSING)(?:\s|\))")

# 不正な改行入の文字列の前の名前は，末尾区切の省略を認めると独立した指定へ読まれる
# 文字列のエラーは残し，正常な木又は他の入力の変化は許可しない
GO_STRING_PREFIX: str = (
	"(source_file (package_clause (package_identifier)) (const_declaration " +
	"(const_spec name: (identifier) value: (expression_list (interpreted_string_literal (interpreted_string_literal_content)))) " +
	"(const_spec name: (identifier) value: (expression_list (interpreted_string_literal (interpreted_string_literal_content) " +
	"(escape_sequence) (interpreted_string_literal_content)))) " +
	"(const_spec name: (identifier) value: (expression_list (interpreted_string_literal (escape_sequence)))) " +
	"(const_spec name: (identifier) value: (expression_list (raw_string_literal (raw_string_literal_content)))) "
)

# 標準入力の１行（スクリプトと其の実引数の JSON 配列）毎にスクリプトを新しく評価し，送出した例外の本文を JSON の１行で返す `node` の処理
# 捕まえない例外は `node` の失敗の終了コードに為る為，例外の有無が単独の起動の成否と一致する
PREPARATION_RUNNER: str = """
import * as ReadLine from "node:readline";
import { pathToFileURL } from "node:url";

let Idx = 0;
for await(const Line of ReadLine.createInterface({ input: process.stdin })) {
	const [Script, ...Args] = JSON.parse(Line);
	process.argv = [process.argv[0], Script, ...Args];
	const Failure = await import(`${pathToFileURL(Script)}?${++Idx}`).then(() => "", Caught => String(Caught?.stack ?? Caught));
	process.stdout.write(JSON.stringify(Failure) + "\\n");
}
"""

# 同じ入力の先行するメンバーの既定の定義と，比較演算子の仮引数
CPP_COMPARISON_PARAMETER: str = (
	"(parameter_declaration type: (type_identifier) (type_qualifier) declarator: (abstract_reference_declarator))"
)

CPP_COMPARISON_MEMBER: str = (
	"(translation_unit (struct_specifier name: (type_identifier) body: (field_declaration_list (function_definition " +
	"type: (placeholder_type_specifier (auto)) declarator: (function_declarator declarator: (operator_name) parameters: " +
	f"(parameter_list {CPP_COMPARISON_PARAMETER})) (default_method_clause)) (friend_declaration "
)

# 接合の検査の，`template` に続く型引数の比較の前と後の木
CPP_SPLICE_HEAD: str = (
	"(translation_unit (declaration (type_qualifier) type: (primitive_type) declarator: (init_declarator " +
	"declarator: (identifier) value: (qualified_identifier scope: (splice_type_specifier (splice_specifier " +
	"(reflect_expression (identifier)))) name: (identifier)))) (declaration (type_qualifier) type: " +
	"(primitive_type) declarator: (init_declarator declarator: (identifier) value: (qualified_identifier " +
	"scope: (splice_expression (splice_specifier (reflect_expression (identifier))) (template_argument_list " +
	"(type_descriptor type: (primitive_type)))) name: (identifier)))) (template_declaration parameters: " +
	"(template_parameter_list (parameter_declaration type: (placeholder_type_specifier (auto)) declarator: " +
	"(identifier))) (declaration (type_qualifier) type: (primitive_type) declarator: (init_declarator " +
	"declarator: (identifier) value: (splice_expression (splice_specifier (identifier)))))) (declaration " +
	"(type_qualifier) type: (primitive_type) declarator: (init_declarator declarator: (identifier) value: " +
	"(splice_expression (splice_specifier (reflect_expression (identifier))) (template_argument_list " +
	"(reflect_expression (type_descriptor type: (qualified_identifier scope: (namespace_identifier) name: " +
	"(type_identifier)))))))) (declaration (type_qualifier) type: (placeholder_type_specifier (auto)) " +
	"declarator: (init_declarator declarator: (identifier) value: (call_expression function: " +
	"(splice_type_specifier (splice_specifier (reflect_expression (type_descriptor type: (primitive_type))))) " +
	"arguments: (argument_list (number_literal))))) (declaration (type_qualifier) type: " +
	"(placeholder_type_specifier (auto)) declarator: (init_declarator declarator: (identifier) value: " +
	"(compound_literal_expression type: (splice_type_specifier (splice_specifier (reflect_expression " +
	"(type_descriptor type: (primitive_type))))) value: (initializer_list (number_literal))))) (declaration " +
	"(type_qualifier) type: (placeholder_type_specifier (auto)) declarator: (init_declarator declarator: " +
	"(identifier) value: (template_function name: (identifier) arguments: (template_argument_list " +
	"(parenthesized_expression (splice_expression (splice_specifier (reflect_expression (identifier))))))))) " +
	"(expression_statement (call_expression function: (splice_expression (splice_specifier (reflect_expression" +
	" (type_descriptor type: (qualified_identifier scope: (namespace_identifier) name: (type_identifier)))))) " +
	"arguments: (argument_list (number_literal) (number_literal)))) (declaration type: (type_identifier) " +
	"declarator: (init_declarator declarator: (pointer_declarator declarator: (identifier)) value: " +
	"(call_expression function: (splice_expression (splice_specifier (identifier)) (template_argument_list " +
	"(number_literal))) arguments: (argument_list)))) (declaration type: (template_type name: " +
	"(type_identifier) arguments: (template_argument_list (binary_expression left: (splice_expression " +
	"(splice_specifier (identifier))) right: (number_literal)))) declarator: (identifier)) " +
	"(template_declaration parameters: (template_parameter_list (parameter_declaration type: " +
	"(placeholder_type_specifier (auto)) declarator: (identifier)) (parameter_declaration type: " +
	"(placeholder_type_specifier (auto)) declarator: (identifier))) (function_definition type: " +
	"(primitive_type) declarator: (function_declarator declarator: (identifier) parameters: (parameter_list)) " +
	"body: (compound_statement (alias_declaration name: (type_identifier) type: (type_descriptor type: " +
	"(splice_type_specifier (splice_specifier (identifier)) (template_argument_list (number_literal))))) " +
	"(static_assert_declaration condition: "
)

CPP_SPLICE_TAIL: str = (
	"(qualified_identifier scope: (namespace_identifier) name: (identifier))))))) (expression_statement " +
	"(call_expression function: (template_function name: (identifier) arguments: (template_argument_list " +
	"(reflect_expression (type_descriptor type: (qualified_identifier scope: (namespace_identifier) name: " +
	"(type_identifier)))) (reflect_expression (identifier)))) arguments: (argument_list))) (declaration type: " +
	"(primitive_type) declarator: (init_declarator declarator: (identifier) value: (field_expression argument:" +
	" (identifier) field: (splice_expression (splice_specifier (subscript_expression argument: (identifier) " +
	"indices: (subscript_argument_list (identifier)))))))) (declaration type: (primitive_type) declarator: " +
	"(init_declarator declarator: (identifier) value: (field_expression argument: (identifier) field: " +
	"(splice_expression (splice_specifier (subscript_expression argument: (identifier) indices: " +
	"(subscript_argument_list (identifier)))))))))"
)

# 名前の型引数・型引数を持つ呼出の実引数・名前空間の修飾
CPP_NAME_ARGUMENTS: str = "(template_argument_list (type_descriptor type: (type_identifier)))"
CPP_MISREAD_ARGUMENTS: str = "(template_argument_list (identifier))"
CPP_NAMED_CALL: str = f"(template_function name: (identifier) arguments: {CPP_NAME_ARGUMENTS})"
CPP_NAMED_TYPE: str = f"(template_type name: (type_identifier) arguments: {CPP_NAME_ARGUMENTS})"
CPP_SCOPE: str = "scope: (namespace_identifier) name: "
CPP_NUMBER_FUNCTION: str = "(template_function name: (identifier) arguments: (template_argument_list (number_literal)))"
CPP_WRAPPED_ARGUMENT: str = "(template_argument_list (type_descriptor type: (qualified_identifier " + CPP_SCOPE
# 元の文法が値又は値のテンプレートと読んだ型引数を，型へ訂正する
CPP_NESTED_CLOSERS: tuple[tuple[str, str], ...] = (CPP_MISREAD_ARGUMENTS, CPP_NAME_ARGUMENTS),
CPP_NESTED_CLOSERS_DENSE: tuple[tuple[str, str], ...] = (CPP_NAMED_CALL, f"(type_descriptor type: {CPP_NAMED_TYPE})"),

# 元の文法が外側の型引数の並びの括弧を比較と読んだ文を，呼出と宣言へ訂正する
CPP_NESTED_SPACING: tuple[tuple[str, str], ...] = (
	*(
		(
			f"(binary_expression left: (binary_expression left: (qualified_identifier {CPP_SCOPE}(identifier)) " +
			f"right: (number_literal)) right: (parenthesized_expression {call}))",
			f"(call_expression function: (qualified_identifier {CPP_SCOPE}{function}) arguments: (argument_list {call}))"
		) for function, call in (
			(
				CPP_NUMBER_FUNCTION,
				f"(call_expression function: (qualified_identifier {CPP_SCOPE}{CPP_NAMED_CALL}) arguments: (argument_list (identifier)))"
			),
			(
				f"(dependent_name {CPP_NUMBER_FUNCTION})",
				f"(call_expression function: {CPP_NAMED_CALL} arguments: (argument_list (identifier)))"
			)
		)
	),
	(
		f"(expression_statement (binary_expression left: (binary_expression left: (qualified_identifier {CPP_SCOPE}(identifier)) " +
		f"right: (qualified_identifier {CPP_SCOPE}(template_function name: (identifier) arguments: {CPP_WRAPPED_ARGUMENT}" +
		f"{CPP_NAMED_TYPE})))))) right: (identifier)))",
		f"(declaration type: (qualified_identifier {CPP_SCOPE}(template_type name: (type_identifier) arguments: {CPP_WRAPPED_ARGUMENT}" +
		f"(template_type name: (type_identifier) arguments: {CPP_WRAPPED_ARGUMENT}{CPP_NAMED_TYPE}))))))))) declarator: (identifier))"
	),
	(
		f"(expression_statement (comma_expression left: (binary_expression left: (qualified_identifier {CPP_SCOPE}(identifier)) " +
		f"right: (identifier)) right: (binary_expression left: (qualified_identifier {CPP_SCOPE}(template_function name: " +
		f"(identifier) arguments: {CPP_WRAPPED_ARGUMENT}(template_type name: (type_identifier) arguments: (template_argument_list " +
		"(type_descriptor type: (type_identifier)) (type_descriptor type: (primitive_type))))))))) right: (call_expression " +
		"function: (identifier) arguments: (argument_list (number_literal))))))",
		f"(declaration type: (qualified_identifier {CPP_SCOPE}(template_type name: (type_identifier) arguments: (template_argument_list " +
		f"(type_descriptor type: (type_identifier)) (type_descriptor type: (qualified_identifier {CPP_SCOPE}(template_type name: " +
		f"(type_identifier) arguments: {CPP_WRAPPED_ARGUMENT}(template_type name: (type_identifier) arguments: (template_argument_list " +
		"(type_descriptor type: (type_identifier)) (type_descriptor type: (primitive_type))))))))))))) declarator: (init_declarator " +
		"declarator: (identifier) value: (argument_list (number_literal))))"
	)
)

# Kotlin のアノテーション付の文の検査の，最後の `for` の見出迄
KOTLIN_ANNOTATED_PREFIX: str = (
	"(source_file (line_comment) (function_declaration (simple_identifier) (function_value_parameters) " +
	"(function_body (statements (property_declaration (modifiers (annotation (user_type " +
	"(type_identifier)))) (binding_pattern_kind) (variable_declaration (simple_identifier)) " +
	"(call_expression (simple_identifier) (call_suffix (value_arguments)))) (annotated_expression " +
	"(annotation (user_type (type_identifier))) (line_comment) (multiline_comment) (assignment " +
	"(directly_assignable_expression (simple_identifier)) (call_expression (simple_identifier) " +
	"(call_suffix (value_arguments))))) (line_comment) (annotated_expression (annotation (user_type " +
	"(type_identifier))) (assignment (directly_assignable_expression (simple_identifier)) " +
	"(call_expression (simple_identifier) (call_suffix (value_arguments))))) (annotated_expression " +
	"(annotation (user_type (type_identifier))) (annotation (user_type (type_identifier))) (annotation " +
	"(user_type (type_identifier))) (assignment (directly_assignable_expression (simple_identifier)) " +
	"(call_expression (simple_identifier) (call_suffix (value_arguments))))) (for_statement " +
	"(variable_declaration (simple_identifier)) (range_expression (integer_literal) (integer_literal)) " +
	"(control_structure_body (statements (annotated_expression (annotation (user_type " +
	"(type_identifier))) (assignment (directly_assignable_expression (simple_identifier)) " +
	"(call_expression (simple_identifier) (call_suffix (value_arguments)))))))) (for_statement " +
	"(variable_declaration (simple_identifier)) (range_expression (integer_literal) (integer_literal))"
)

KOTLIN_ANNOTATED_NO_NEWLINE_PREFIX: str = (
	"(source_file (line_comment) (function_declaration (simple_identifier) (function_value_parameters) " +
	"(function_body (statements (property_declaration (modifiers (annotation (user_type " +
	"(type_identifier)))) (binding_pattern_kind) (variable_declaration (simple_identifier)) " +
	"(call_expression (simple_identifier) (call_suffix (value_arguments)))) (annotated_expression " +
	"(annotation (user_type (type_identifier))) (assignment (directly_assignable_expression " +
	"(simple_identifier)) (call_expression (simple_identifier) (call_suffix (value_arguments))))) " +
	"(annotated_expression (annotation (user_type (type_identifier))) (annotation (user_type " +
	"(type_identifier))) (assignment (directly_assignable_expression (simple_identifier)) " +
	"(call_expression (simple_identifier) (call_suffix (value_arguments))))) (for_statement " +
	"(variable_declaration (simple_identifier)) (range_expression (integer_literal) (integer_literal)) " +
	"(control_structure_body (statements (annotated_expression (annotation (user_type " +
	"(type_identifier))) (assignment (directly_assignable_expression (simple_identifier)) " +
	"(call_expression (simple_identifier) (call_suffix (value_arguments)))))))) (for_statement " +
	"(variable_declaration (simple_identifier)) (range_expression (integer_literal) (integer_literal))"
)

# 最後の `for` の次の行の代入の文と，元の文法が `for` の外の文と読んだ木，本体として読んだ木（`while`, `do` の本体と同じ形）
KOTLIN_ANNOTATED_STMT: str = (
	"(annotated_expression (annotation (user_type (type_identifier))) (assignment " +
	"(directly_assignable_expression (simple_identifier)) (call_expression (simple_identifier) " +
	"(call_suffix (value_arguments)))))"
)

KOTLIN_ANNOTATED_FOR_MISREAD: str = ") " + KOTLIN_ANNOTATED_STMT + " "
KOTLIN_ANNOTATED_FOR: str = " (control_structure_body " + KOTLIN_ANNOTATED_STMT + ")) "

# Kotlin のアノテーション付の文の検査の，`if` の本体の代入より後の文
KOTLIN_ANNOTATED_TAIL: str = (
	" (while_statement (boolean_literal) (control_structure_body (annotated_expression (annotation " +
	"(user_type (type_identifier))) (assignment (directly_assignable_expression (simple_identifier)) " +
	"(call_expression (simple_identifier) (call_suffix (value_arguments))))))) (do_while_statement " +
	"(control_structure_body (annotated_expression (annotation (user_type (type_identifier))) " +
	"(assignment (directly_assignable_expression (simple_identifier)) (call_expression " +
	"(simple_identifier) (call_suffix (value_arguments)))))) (boolean_literal)) (when_expression " +
	"(when_subject (integer_literal)) (when_entry (when_condition (integer_literal)) " +
	"(control_structure_body (annotated_expression (annotation (user_type (type_identifier))) " +
	"(assignment (directly_assignable_expression (simple_identifier)) (call_expression " +
	"(simple_identifier) (call_suffix (value_arguments)))))))) (call_expression (navigation_expression " +
	"(simple_identifier) (navigation_suffix (simple_identifier))) (call_suffix (annotated_lambda " +
	"(lambda_literal (statements (annotated_expression (annotation (user_type (type_identifier))) " +
	"(assignment (directly_assignable_expression (simple_identifier)) (call_expression " +
	"(simple_identifier) (call_suffix (value_arguments)))))))))) (prefix_expression (annotation " +
	"(user_type (type_identifier))) (elvis_expression (simple_identifier) (infix_expression " +
	"(simple_identifier) (simple_identifier) (additive_expression (simple_identifier) " +
	"(integer_literal))))) (prefix_expression (annotation (user_type (type_identifier))) " +
	"(jump_expression (integer_literal))) (prefix_expression (annotation (user_type (type_identifier))) " +
	"(as_expression (simple_identifier) (user_type (type_identifier))))))))"
)

# 元の文法が `if (1 > 2)` ⏎ `@ann41` ⏎ `x41 += foo41()` の `if` とアノテーションを代入の左辺と読んだ木
KOTLIN_ANNOTATED_IF_MISREAD: str = (
	"(assignment (directly_assignable_expression (if_expression condition: (comparison_expression " +
	"(integer_literal) (integer_literal)) consequence: (control_structure_body (prefix_expression " +
	"(annotation (user_type (type_identifier))) (simple_identifier))))) (call_expression " +
	"(simple_identifier) (call_suffix (value_arguments)))) (assignment (directly_assignable_expression " +
	"(if_expression condition: (comparison_expression (integer_literal) (integer_literal)) consequence: " +
	"(control_structure_body (annotated_expression (annotation (user_type (type_identifier))) " +
	"(assignment (directly_assignable_expression (simple_identifier)) (call_expression " +
	"(simple_identifier) (call_suffix (value_arguments)))))) alternative: (control_structure_body " +
	"(prefix_expression (annotation (user_type (type_identifier))) (simple_identifier))))) " +
	"(call_expression (simple_identifier) (call_suffix (value_arguments))))" + KOTLIN_ANNOTATED_TAIL
)

# 本体のアノテーション付の代入の文として読んだ木（`while`, `do`, `when` の本体と同じ形）
KOTLIN_ANNOTATED_IF: str = (
	"(if_expression condition: (comparison_expression (integer_literal) (integer_literal)) consequence: " +
	"(control_structure_body (annotated_expression (annotation (user_type (type_identifier))) " +
	"(assignment (directly_assignable_expression (simple_identifier)) (call_expression " +
	"(simple_identifier) (call_suffix (value_arguments))))))) (if_expression condition: " +
	"(comparison_expression (integer_literal) (integer_literal)) consequence: (control_structure_body " +
	"(annotated_expression (annotation (user_type (type_identifier))) (assignment " +
	"(directly_assignable_expression (simple_identifier)) (call_expression (simple_identifier) " +
	"(call_suffix (value_arguments)))))) alternative: (control_structure_body (annotated_expression " +
	"(annotation (user_type (type_identifier))) (assignment (directly_assignable_expression " +
	"(simple_identifier)) (call_expression (simple_identifier) (call_suffix (value_arguments)))))))" + KOTLIN_ANNOTATED_TAIL
)

# 括弧で囲むデコレーターの木（`{}` は受手の種類）
TYPESCRIPT_SUPER_DECORATOR: str = (
	"(program (class_declaration name: (type_identifier) body: (class_body decorator: (decorator " +
	"(parenthesized_expression (member_expression object: ({}) property: (property_identifier)))) " +
	"(method_definition name: (property_identifier) parameters: (formal_parameters) body: (statement_block)))))"
)

# `@at-root` の前置部の前後と補間の中の木
SCSS_AT_ROOT_PREFIX: str = "(stylesheet (mixin_statement name: (identifier) (parameters (parameter (variable))) (block "
SCSS_AT_ROOT_CALL: str = "(call_expression (function_name) (arguments (nesting_selector) (variable)))"
SCSS_AT_ROOT_TAIL: str = "(block (at_rule (at_keyword)))))))"
# `@content;` を，実引数を持つ `@content(…);` と同じ種類の文と読む（Sass の公式文書の `@content` の規則）
SCSS_CONTENT_STATEMENT: tuple[str, str] = "(block (at_rule (at_keyword)))", "(block (postcss_statement (at_keyword)))"
# 条件の関数 `selector` の名前を，予約語でなく関数の名前と読む
SCSS_SELECTOR_NAME: tuple[str, str] = "(selector_query (", "(selector_query (function_name) ("

# 空白とコメントの後のクラス名は子孫のセレクターである（後続の文の先頭迄を含め，空白の無い同じ木と区別する）
SCSS_COMMENT_DESCENDANTS: tuple[tuple[str, str], ...] = tuple(
	(
		"(class_selector (tag_name) (comment) (class_name))" + following,
		"(descendant_selector (tag_name) (comment) (class_selector (class_name)))" + following
	) for following in (
		") (block (rule_set (selectors (tag_name)) (block (declaration (property_name) (plain_value)))))) " +
		f"(supports_statement (selector_query (function_name) ({selector} (tag_name)" for selector in
		("child_selector", "class_selector")
	)
)

# エラーの入力の回復だけが変わる JavaScript のコーパスの，前後で同じ部分の木
JAVASCRIPT_STRING_PAIR: str = "(object (pair key: (property_identifier) value: (string (string_fragment))))"

JAVASCRIPT_FUNCTION_BLOCK: str = (
	"(statement_block (expression_statement (assignment_expression left: (identifier) right: (function_expression parameters: " +
	"(formal_parameters (identifier)) body: (statement_block (expression_statement (identifier))))) (MISSING \";\")) " +
	"(expression_statement (function_expression parameters: (formal_parameters (identifier)) body: (statement_block " +
	"(expression_statement (identifier))))))"
)

# 許可は入力の識別子と変更前後の S 式を完全一致で限定する
# 新しい拡張が既存のコーパスを直す場合だけ，仕様から定めた差を此処へ追加する
ALLOWED_CHANGES: dict[tuple[str, str, str], tuple[str, str]] = {
	# 次の行の文を `for` の本体へ，`if` の本体のアノテーション付の代入を，`if` を左辺とする代入でなく本体の代入の文へ訂正する
	("kotlin", "jetbrains/annotation/at/blockLevelExpressions.txt", "JetBrains PSI: annotation/at/blockLevelExpressions"): (
		KOTLIN_ANNOTATED_PREFIX + KOTLIN_ANNOTATED_FOR_MISREAD + KOTLIN_ANNOTATED_IF_MISREAD,
		KOTLIN_ANNOTATED_PREFIX + KOTLIN_ANNOTATED_FOR + KOTLIN_ANNOTATED_IF
	),
	(
		"kotlin",
		"jetbrains/annotation/at/blockLevelExpressionsNoNewLine.txt",
		"JetBrains PSI: annotation/at/blockLevelExpressionsNoNewLine"
	): (
		KOTLIN_ANNOTATED_NO_NEWLINE_PREFIX + KOTLIN_ANNOTATED_FOR_MISREAD + KOTLIN_ANNOTATED_IF_MISREAD,
		KOTLIN_ANNOTATED_NO_NEWLINE_PREFIX + KOTLIN_ANNOTATED_FOR + KOTLIN_ANNOTATED_IF
	),
	("go", "literals.txt", "String literals"): (
		GO_STRING_PREFIX + "(ERROR (identifier) (interpreted_string_literal_content))))",
		GO_STRING_PREFIX + "(const_spec name: (identifier)) (ERROR (interpreted_string_literal_content))))"
	),
	# 予約語の `default` を初期化子の名前と読んだ `friend` の比較演算子を，先行するメンバーと同じ既定の定義の節へ訂正する
	("cpp", "declarations.txt", "Default comparison declarations"): (
		CPP_COMPARISON_MEMBER + "(declaration type: (placeholder_type_specifier (auto)) declarator: (init_declarator declarator: " +
		f"(function_declarator declarator: (operator_name) parameters: (parameter_list {CPP_COMPARISON_PARAMETER} " +
		f"{CPP_COMPARISON_PARAMETER})) value: (identifier)))))))",
		CPP_COMPARISON_MEMBER + "(function_definition type: (placeholder_type_specifier (auto)) declarator: " +
		f"(function_declarator declarator: (operator_name) parameters: (parameter_list {CPP_COMPARISON_PARAMETER} " +
		f"{CPP_COMPARISON_PARAMETER})) (default_method_clause))))))"
	),
	# `template` に続く名前は常にテンプレートの名前なので，比較の連鎖を型引数の並びへ訂正する ([temp.names])
	("cpp", "reflection.txt", "Splice expressions"): (
		CPP_SPLICE_HEAD + "(binary_expression left: (binary_expression left: (binary_expression left: (qualified_identifier scope: " +
		"(splice_type_specifier (splice_specifier (identifier))) name: (identifier)) right: (number_literal)) right: " +
		"(qualified_identifier name: (identifier))) right: " + CPP_SPLICE_TAIL,
		CPP_SPLICE_HEAD +
		"(binary_expression left: (qualified_identifier scope: (splice_type_specifier (splice_specifier (identifier))) name: " +
		"(qualified_identifier scope: (dependent_name (template_type name: (type_identifier) arguments: (template_argument_list " +
		"(number_literal)))) name: (identifier))) right: " + CPP_SPLICE_TAIL
	),
	# Ruby が受理しない `rescue` の無い `else` を，`begin` の本体の節でなく入力のエラーへ訂正する
	("ruby", "control-flow.txt", "begin with else"):
	("(program (begin (identifier) (else (identifier))))", "(program (begin (ERROR (identifier)) (identifier)))"),
	# 後ろにも空白の在る行頭の `...` は中置の演算子で，右辺の無い入力は公式の構文解析も拒む為，エラーとする
	("swift", "expressions.txt", "Three dot operator after newline"): (
		"(source_file (call_expression (simple_identifier) (call_suffix (value_arguments))) (fully_open_range))",
		"(source_file (call_expression (simple_identifier) (call_suffix (value_arguments))) (ERROR))"
	),
	# 最上位の `throw` と後の式を，別々の文でなく，関数の中と同じ１つの文と読む
	("swift", "expressions.txt", "Multiple expressions on one line using semicolons"): (
		"(source_file (call_expression (simple_identifier) (call_suffix (value_arguments (value_argument value: (simple_identifier))))) " +
		"(throw_keyword) (simple_identifier))",
		"(source_file (call_expression (simple_identifier) (call_suffix (value_arguments (value_argument value: (simple_identifier))))) " +
		"(control_transfer_statement (throw_keyword) (simple_identifier)))"
	),
	# 条件の丸括弧の中に２つのオブジェクトを並べた入力は元からエラーで，ブロックとオブジェクトの開きを読み分ける文法では回復だけが変わる
	("javascript", "destructuring.txt", "Extra complex literals in expressions"): (
		"(program (if_statement condition: (parenthesized_expression (ERROR " + JAVASCRIPT_STRING_PAIR + ") " + JAVASCRIPT_STRING_PAIR +
		") consequence: " + JAVASCRIPT_FUNCTION_BLOCK + "))",
		"(program (if_statement condition: (parenthesized_expression " + JAVASCRIPT_STRING_PAIR +
		" (MISSING \")\")) consequence: (statement_block (labeled_statement label: (statement_identifier) body: (expression_statement (string (string_fragment)))))) (ERROR) " +
		JAVASCRIPT_FUNCTION_BLOCK + ")"
	),
	# `@at-root` の前置部の補間を，値でなく，本体を持つ規則と同じセレクターへ訂正し，本体の `@content;` を `@content` の文と読む
	("scss", "declarations.txt", "Mixins with at-root"): (
		SCSS_AT_ROOT_PREFIX + "(at_root_statement (interpolation " + SCSS_AT_ROOT_CALL + ") " + SCSS_AT_ROOT_TAIL,
		SCSS_AT_ROOT_PREFIX + "(at_root_statement (selectors (tag_name (interpolation " + SCSS_AT_ROOT_CALL + "))) " +
		SCSS_AT_ROOT_TAIL.replace(*SCSS_CONTENT_STATEMENT)
	),
	# 括弧で囲むデコレーターの `super` を，名前でなく予約語として読む
	**{
		(grammar, "declarations.txt", "Decorator with parenthesized expression"):
		(TYPESCRIPT_SUPER_DECORATOR.format("identifier"), TYPESCRIPT_SUPER_DECORATOR.format("super")) for grammar in
		("tsx", "typescript")
	}
}

# 先頭のクラスの誤読だけを訂正し，後続の木は全文を同一性の照合へ残す
ALLOWED_GOLDEN_PREFIXES: dict[tuple[str, str], tuple[str, str]] = {
	("typescript", "typescript/comment_declaration_anchors.in"): (
		"(program (class_declaration name: (type_identifier) body: (class_body " +
		"(public_field_definition (comment) name: (property_identifier) value: (number)) " +
		"(public_field_definition name: (property_identifier)) (comment) " +
		"(public_field_definition name: (property_identifier) value: (number)))) ",
		"(program (class_declaration name: (type_identifier) body: (class_body " +
		"(public_field_definition name: (property_identifier)) (comment) " +
		"(public_field_definition name: (property_identifier) value: (number)) " +
		"(public_field_definition name: (property_identifier)) (comment) " +
		"(public_field_definition name: (property_identifier) value: (number)))) "
	)
}

# 行頭と複数行のブロックコメントの後の HTML 風の閉じを，後置の `--` と比較へ読んだ元の木から訂正したゴールデンテストの拡張後の木
HTML_CLOSE_GOLDEN_TREE: str = (
	"(program (export_statement declaration: (lexical_declaration (variable_declarator name: (identifier) value: (number)))) " +
	"(variable_declaration (variable_declarator name: (identifier) " +
	"value: (parenthesized_expression (identifier) (html_comment)))) " +
	"(expression_statement (call_expression function: (identifier) arguments: (arguments (identifier) (html_comment)))) " +
	"(expression_statement (call_expression function: (identifier) arguments: (arguments (number)))))"
)

CSHARP_EMPTY_CLASS: str = "(class_declaration name: (identifier) body: (declaration_list))"

# `#region`，`#endregion`，`#warning`，`#error` の行の残りは，`//`，`/*` で始まる物もコメントでなく本文と読む（C# 言語仕様 6.5.6 と 6.5.7）
CSHARP_DIRECTIVE_MESSAGE_TREE: str = "(compilation_unit " + " ".join(
	(
		*("(preproc_region content: (preproc_arg))", CSHARP_EMPTY_CLASS, "(preproc_endregion content: (preproc_arg))") * 2,
		"(preproc_region)",
		CSHARP_EMPTY_CLASS,
		"(preproc_endregion)",
		"(preproc_warning (preproc_arg)) (preproc_warning) (preproc_warning (preproc_arg))",
		CSHARP_EMPTY_CLASS,
		"(preproc_error (preproc_arg)) (preproc_error)",
		CSHARP_EMPTY_CLASS,
		"(preproc_region content: (preproc_arg))",
		CSHARP_EMPTY_CLASS,
		"(preproc_endregion)"
	)
) + ")"

# 文法・ゴールデンテストの相対パス毎の，拡張後の木の全文
ALLOWED_GOLDEN_TREES: dict[tuple[str, str], str] = {
	(grammar, path + suffix): tree for grammar, path, tree in (
		("javascript", "javascript/comment_html_close_module", HTML_CLOSE_GOLDEN_TREE),
		("c-sharp", "csharp/directive_message_comment_mark", CSHARP_DIRECTIVE_MESSAGE_TREE)
	) for suffix in (".in", ".out")
}

# 既存の括弧テスト中の誤読だけを，型引数と実引数を持つ呼出へ訂正する
IMPORT_CALL: str = "(call_expression function: (import) arguments: (arguments (string (string_fragment))))"
IMPORT_QUERY: str = f"(type_query {IMPORT_CALL})"

# 元の Kotlin の文法が，公式の文法の予約語を名前と，又は型変換の型の後の `(` を呼出の開きと読むコーパスの入力（公式の処理系は構文又は意味の検査で拒む）
KOTLIN_REJECTED_CORPUS: frozenset[tuple[str, str, str]] = frozenset(
	(
		("kotlin", "annotations.txt", "An untargeted annotation alone before a package directive is an error\n:error"),
		("kotlin", "jetbrains/FunctionExpressions.txt", "JetBrains PSI: FunctionExpressions\n:error"),
		("kotlin", "jetbrains/LocalDeclarations.txt", "JetBrains PSI: LocalDeclarations\n:error"),
		("kotlin", "jetbrains/SimpleModifiers.txt", "JetBrains PSI: SimpleModifiers\n:error"),
		("kotlin", "jetbrains/SoftKeywords.txt", "JetBrains PSI: SoftKeywords\n:error"),
		("kotlin", "jetbrains/annotation/Annotations.txt", "JetBrains PSI: annotation/Annotations\n:error"),
		(
			"kotlin",
			"jetbrains/annotation/modifiersMigration/newModifiers.txt",
			"JetBrains PSI: annotation/modifiersMigration/newModifiers\n:error"
		),
		("kotlin", "jetbrains/examples/collections/ArrayList.txt", "JetBrains PSI: examples/collections/ArrayList"),
		("kotlin", "jetbrains/recovery/InterfaceInExpressionPosition.txt", "JetBrains PSI: recovery/InterfaceInExpressionPosition"),
		(
			"kotlin",
			"jetbrains/recovery/binaryExpression/SoftModifierAsInfixFunction.txt",
			"JetBrains PSI: recovery/binaryExpression/SoftModifierAsInfixFunction\n:error"
		),
		("kotlin", "types.txt", "Type constructor"),
		("kotlin", "types.txt", "Type constructor with trailing comma"),
		("kotlin", "types.txt", "Variance keywords naming each other")
	)
)

# 元の C# の文法が，条件付前処理の最初の枝だけを読み他の枝を読み飛ばして受理する入力と，関係パターンの弱い被演算子を受理する入力
# 製品の文法は全ての枝を読む為，単独で文として読めない枝，指示の後の余分な語，対の無い指示をエラーとする（C# 言語仕様 6.5.1 と 6.5.5）
CSHARP_REJECTED_INPUTS: frozenset[tuple[str, ...]] = frozenset(
	(
		*[
			("c-sharp", "csharp/" + name + suffix) for name in
			("error_directive_member_boundary", "pattern_relational_weak_operand", "preprocessor_branch_unbalanced_brace") for suffix in
			(".in", ".out")
		],
		*[
			("c-sharp", "classes.txt", title) for title in (
				"Active parameter after a conditional default in an unsafe destructor",
				"Conditional defaults in an unsafe destructor",
				"Disabled code in an unsafe destructor parameter list",
				"Unsafe destructor parameter after endif"
			)
		],
		*[
			("c-sharp", "preprocessor.txt", title) for title in (
				"A directive line without a directive name is preproc_invalid",
				"An unfinished #if condition ends with its line",
				"Bare CR ends directive lines and skipped text",
				"Nested skipped directives with Unicode indentation",
				"Nonbreaking space before a skipped branch terminator",
				"Orphan else and elif preserve subsequent declarations",
				"Text after an #if condition or #endif is unexpected"
			)
		]
	)
)

# 公式の Swift が拒む条件コンパイル
SWIFT_REJECTED_INPUTS: frozenset[tuple[str, ...]] = frozenset(
	(
		("swift", "statements.txt", "Directives around accessors"),
		("swift", "statements.txt", "Directives in an implicit getter remain statements")
	)
)

# 元の文法が受理し，拡張した文法がエラーとする入力（コーパスは文法・パス・見出，ゴールデンテストは文法・パス）
REJECTED_INPUTS: frozenset[tuple[str, ...]] = KOTLIN_REJECTED_CORPUS | CSHARP_REJECTED_INPUTS | SWIFT_REJECTED_INPUTS

# 元の Kotlin の文法が `val` / `var` の無い要素で始まる括弧を分解宣言と読んだ木
KOTLIN_NAME_DESTRUCTURING: re.Pattern[str] = re.compile(
	r"\(destructuring_declaration (?:\(modifiers (?:\([^()]*\) ?)*\) )?\(multi_variable_declaration \(variable_declaration \(simple_identifier"
)

# 元の Kotlin の文法が `if` の式を代入の左辺と読んだ木
KOTLIN_IF_ASSIGNMENT_TARGET: re.Pattern[str] = re.compile(r"\(directly_assignable_expression \(if_expression ")
# 元の Kotlin の文法が，後の `while` を名前と読む，アノテーションの前のラベル
KOTLIN_LABEL_BEFORE_ANNOTATION: re.Pattern[str] = re.compile(r"\w+@ (?=@\w+ while\b)")
# HTML の既存のトークンの拡張を当てた本文のトークン（元の本文の規則と，本文の単独の `&`，`<`，`>`）
HTML_LEXICAL_TEXT: re.Pattern[str] = re.compile(r"[^<>&\s]([^<>&]*[^<>&\s])?|[&<>]")
# 元の C++ の文法が，メンバーへのポインターの宣言子の名前を型の名前の綴りで読んだ木
CPP_MEMBER_POINTER: re.Pattern[str] = re.compile(r"name: \(pointer_type_declarator (.*?)\(type_identifier\)")

# HTML の既存のトークンの拡張を使う原文と，元の文法が同じ範囲を１つの本文又はコメントと読む同じ長さの置換
HTML_LEXICAL_PIECES: tuple[tuple[str, str], ...] = (
	("a & b > c < 1 ", "a x b x c x 1 "),
	("a & b", "a x b"),
	("<?xml version=\"1.0\"?>", "<!--" + "x" * 14 + "-->")
)

# HTML の構文木のエラーのノードの種類
HTML_ERROR_KINDS: tuple[str, ...] = "ERROR", "erroneous_end_tag", "MISSING"
# TypeScript の式の優先順位の誤読の訂正に使う子の木
TYPESCRIPT_PAIR: str = "(binary_expression left: (identifier) right: (identifier))"
TYPESCRIPT_MEMBER: str = "(member_expression object: (identifier) property: (property_identifier))"

# `as`，`satisfies` は，`await` より弱く，`??`，`||`，`&&`，`===` より強く結合する
TYPESCRIPT_CAST_REPLACEMENTS: tuple[tuple[str, str], ...] = (
	*[
		(
			"(await_expression (as_expression (identifier) (type_identifier)))",
			"(as_expression (await_expression (identifier)) (type_identifier))"
		)
	] * 2,
	(
		"(await_expression (satisfies_expression (identifier) (type_identifier)))",
		"(satisfies_expression (await_expression (identifier)) (type_identifier))"
	),
	(
		"(await_expression (as_expression (as_expression (identifier) (predefined_type)) (type_identifier)))",
		"(as_expression (as_expression (await_expression (identifier)) (predefined_type)) (type_identifier))"
	),
	*[
		(
			f"({kind} (binary_expression left: {TYPESCRIPT_MEMBER} right: {operand}) {target})",
			f"(binary_expression left: {TYPESCRIPT_MEMBER} right: ({kind} {operand} {target}))"
		) for kind, operand, target in (
			("as_expression", TYPESCRIPT_MEMBER, "(predefined_type)"),
			("satisfies_expression", TYPESCRIPT_MEMBER, "(predefined_type)"),
			("as_expression", "(array (number))", "(array_type (predefined_type))"),
			(
				"satisfies_expression",
				"(object (pair key: (property_identifier) value: (number)))",
				"(generic_type name: (type_identifier) type_arguments: (type_arguments (predefined_type) (predefined_type)))"
			)
		)
	]
)

# 型引数だけの式は，型引数の直前の一次式に掛かる
TYPESCRIPT_INSTANTIATION: str = "(instantiation_expression {} type_arguments: (type_arguments (predefined_type)))"
TYPESCRIPT_INSTANTIATED_NAME: str = TYPESCRIPT_INSTANTIATION.format("(identifier)")
TYPESCRIPT_APPLIED_NAME: str = "(instantiation_expression (identifier) type_arguments: (type_arguments (type_identifier)))"

TYPESCRIPT_INSTANTIATION_REPLACEMENTS: tuple[tuple[str, str], ...] = (
	(
		TYPESCRIPT_INSTANTIATION.format(TYPESCRIPT_PAIR),
		f"(binary_expression left: (identifier) right: {TYPESCRIPT_INSTANTIATED_NAME})"
	),
)

# Swift の宣言の文の共通の接頭部
SWIFT_DECLARATION: str = (
	"(property_declaration (value_binding_pattern) name: (pattern bound_identifier: (simple_identifier)) value: "
)

# 本体の終わりのブロックコメントの所属を，本体の外から最後の文の並びへ訂正する（順に，呼出・`case` の中の呼出・値を返す `return`・文字列を渡す呼出を値に持つ宣言・整数を値に持つ宣言・`if` の本体の最後の空の `while`・条件付前処理の閉じ）
SWIFT_CALL_TAIL_COMMENT: tuple[str, str] = (
	"(call_suffix (value_arguments)))) (multiline_comment)",
	"(call_suffix (value_arguments))) (multiline_comment))"
)

SWIFT_CASE_TAIL_COMMENT: tuple[str, str] = (
	"(call_suffix (value_arguments))))) (multiline_comment)",
	"(call_suffix (value_arguments))) (multiline_comment)))"
)

SWIFT_RESULT_TAIL_COMMENT: tuple[str, str] = (
	"(control_transfer_statement result: (integer_literal))) (multiline_comment)",
	"(control_transfer_statement result: (integer_literal)) (multiline_comment))"
)

SWIFT_ARGUMENT_TAIL_COMMENT: tuple[str, str] = (
	"(line_str_text)))))))) (multiline_comment)",
	"(line_str_text))))))) (multiline_comment))"
)

SWIFT_VALUE_TAIL_COMMENT: tuple[str, str] = (
	"value: (integer_literal))) (multiline_comment)",
	"value: (integer_literal)) (multiline_comment))"
)

SWIFT_LOOP_TAIL_COMMENT: tuple[str, str] = (
	"(while_statement condition: (simple_identifier))))) (multiline_comment)",
	"(while_statement condition: (simple_identifier)))) (multiline_comment))"
)

SWIFT_DIRECTIVE_TAIL_COMMENT: tuple[str, str] = "(directive)) (multiline_comment)", "(directive) (multiline_comment))"
# 直前の呼出に続くメンバーの鎖の，先頭の `.` と名前を改行が分ける枝
SWIFT_NAME_CALL: str = "(call_expression (simple_identifier) (call_suffix (value_arguments)))"

SWIFT_MEMBER_BRANCH: str = (
	"(directive (simple_identifier)) "
	"(call_expression (prefix_expression target: (simple_identifier)) (call_suffix (value_arguments))) (directive)"
)

SWIFT_MEMBER_LINE_BRANCH: tuple[str, str] = (
	f"(statements {SWIFT_NAME_CALL} {SWIFT_MEMBER_BRANCH})",
	f"(statements (postfix_if_config_expression target: {SWIFT_NAME_CALL} {SWIFT_MEMBER_BRANCH}))"
)

# 繰返の対象の `await`・`unsafe` の被演算子へ，他の位置と同じフィールドを付ける
SWIFT_AWAIT_COLLECTION: tuple[str, str] = "collection: (await_expression (", "collection: (await_expression expr: ("
SWIFT_TRY_AWAIT: tuple[str, str] = "(try_operator) expr: (await_expression (", "(try_operator) expr: (await_expression expr: ("
SWIFT_UNSAFE_COLLECTION: tuple[str, str] = "collection: (unsafe_expression (", "collection: (unsafe_expression expr: ("

# 式に密着する `?!` を，１つの独自演算子でなく，後置の記号の並びへ訂正する
SWIFT_POSTFIX_MARKS: tuple[str, str] = (
	"(infix_expression lhs: (simple_identifier) op: (custom_operator) rhs: (prefix_expression target: (simple_identifier)))",
	"(navigation_expression target: (postfix_expression target: (simple_identifier) operation: (bang)) "
	"suffix: (navigation_suffix suffix: (simple_identifier)))"
)

# 左の被演算子の無い除算を，前置の演算子の並びへ訂正する
SWIFT_PREFIX_SLASHES: tuple[tuple[str, str], ...] = (
	(
		"(multiplicative_expression rhs: (line_string_literal text: (line_str_text)))",
		"(prefix_expression target: (prefix_expression target: (line_string_literal text: (line_str_text))))"
	),
)

# 後ろに空白の無い行頭の演算子を，前の行へ続く中置の演算子でなく，次の文の前置の演算子へ訂正する
SWIFT_PREFIX_OPERATOR_LINES: tuple[tuple[str, str], ...] = tuple(
	(
		f"({infix} lhs: (call_expression (simple_identifier) (call_suffix (value_arguments))) rhs: (simple_identifier))",
		"(call_expression (simple_identifier) (call_suffix (value_arguments))) " +
		f"(prefix_expression {operation}target: (simple_identifier))"
	) for infix, operation in (("disjunction_expression", "operation: (custom_operator) "), ("bitwise_operation", ""))
)

# 属性を囲む条件コンパイルの `#if` を，前の文から，宣言の修飾子の並びの先頭へ移す
SWIFT_ATTRIBUTE_CONDITIONS: dict[str, tuple[str, str]] = {
	holder: (
		f"(directive (simple_identifier)) ({holder} (modifiers (attribute ",
		f"({holder} (modifiers (directive (simple_identifier)) (attribute "
	) for holder in ("import_declaration", "function_declaration", "enum_entry", "protocol_function_declaration")
}

# マクロの呼出の前の，実引数を持つ属性
SWIFT_MACRO_ATTRIBUTE: str = (
	"(modifiers (attribute (user_type (type_identifier)) (simple_identifier) (integer_literal))) (macro_invocation "
)

# Swift の名前のメンバーの参照
SWIFT_NAME_MEMBER: str = (
	"(navigation_expression target: (simple_identifier) suffix: (navigation_suffix suffix: (simple_identifier)))"
)

# 文と括弧の中の値の全体に付く `?` を式の節へ，最上位の `throw` と其の値を１つの文の節へ訂正する
SWIFT_EXPRESSION_STATEMENTS: tuple[tuple[str, str], ...] = (
	*(
		(
			f"({container} (simple_identifier) {SWIFT_NAME_MEMBER}",
			f"({container} (postfix_expression target: (simple_identifier)) (postfix_expression target: {SWIFT_NAME_MEMBER})"
		) for container in ("source_file", "statements")
	),
	(f"(throw_keyword) {SWIFT_NAME_MEMBER}", f"(control_transfer_statement (throw_keyword) {SWIFT_NAME_MEMBER})")
)

SWIFT_TUPLE_UNWRAP: tuple[str, str] = (
	"(tuple_expression value: (simple_identifier))",
	"(tuple_expression value: (postfix_expression target: (simple_identifier)))"
)

# 式に密着する `??` を，次の行・次の `.`・`[` を右辺とする演算子でなく，２つの後置の記号へ訂正する
SWIFT_NAME_CALL: str = (
	"(call_expression (simple_identifier) (call_suffix (value_arguments (value_argument value: (simple_identifier)))))"
)

SWIFT_LINE_END_UNWRAP: tuple[str, str] = (
	f"(nil_coalescing_expression value: (simple_identifier) if_nil: {SWIFT_NAME_CALL})",
	f"(postfix_expression target: (simple_identifier)) {SWIFT_NAME_CALL}"
)

SWIFT_NUMBER_CALL: str = (
	"(call_expression (simple_identifier) (call_suffix (value_arguments (value_argument value: (integer_literal)))))"
)

SWIFT_LONG_UNWRAP: tuple[str, str] = (
	f"(infix_expression lhs: (simple_identifier) op: (custom_operator) rhs: {SWIFT_NUMBER_CALL})",
	f"(postfix_expression target: (simple_identifier)) {SWIFT_NUMBER_CALL}"
)

SWIFT_MEMBER_UNWRAPS: tuple[tuple[str, str], ...] = (
	(
		"(nil_coalescing_expression value: (simple_identifier) if_nil: (prefix_expression target: (simple_identifier)))",
		SWIFT_NAME_MEMBER
	),
	(
		"(nil_coalescing_expression value: (simple_identifier) if_nil: (array_literal element: (integer_literal)))",
		"(call_expression (simple_identifier) (call_suffix (value_arguments (value_argument value: (integer_literal)))))"
	)
)

SWIFT_STATEMENT_UNWRAP: tuple[str, str] = (
	f"{SWIFT_NAME_CALL} (simple_identifier) (property_declaration",
	f"{SWIFT_NAME_CALL} (postfix_expression target: (simple_identifier)) (property_declaration"
)

SWIFT_MEMBER_NAME: str = "target: (simple_identifier) suffix: (navigation_suffix suffix: (simple_identifier))"

SWIFT_CLOSURE_SUFFIX: str = (
	"(call_suffix (lambda_literal (statements (comparison_expression lhs: (simple_identifier) rhs: (integer_literal)))))"
)

# クロージャーの属性の次の行の括弧を，属性の実引数でなく仮引数の並びへ訂正する（順に，型を伴う仮引数が２つ・１つ・名前だけの仮引数が１つ）
SWIFT_CLOSURE_ATTRIBUTE_LINES: tuple[tuple[str, str], ...] = tuple(
	(
		"(attribute (user_type (type_identifier)) " + " ".join(["(simple_identifier)"] * names) + ") (statements",
		"(attribute (user_type (type_identifier))) type: (lambda_function_type (lambda_function_type_parameters " + params +
		")) (statements"
	) for names, params in (
		(4, " ".join(["(lambda_parameter name: (simple_identifier) name: (user_type (type_identifier)))"] * 2)),
		(2, "(lambda_parameter name: (simple_identifier) name: (user_type (type_identifier)))"),
		(1, "(lambda_parameter name: (simple_identifier))")
	)
)

# 右の被演算子の呼出に続くクロージャーは，条件演算・nil 合体の全体でなく，其の被演算子の実引数である（Swift 言語仕様「Function Call Expression」）
SWIFT_OPERAND_CLOSURES: tuple[tuple[str, str], ...] = tuple(
	(
		f"(call_expression {head}(navigation_expression {SWIFT_MEMBER_NAME})) {SWIFT_CLOSURE_SUFFIX})",
		f"{head}(call_expression (navigation_expression {SWIFT_MEMBER_NAME}) {SWIFT_CLOSURE_SUFFIX}))"
	) for head in (
		"(ternary_expression condition: (simple_identifier) if_true: (simple_identifier) if_false: ",
		"(nil_coalescing_expression value: (simple_identifier) if_nil: "
	)
)

# C の関数型の型名（制約違反）と読んだ誤読だけを，同じトークン列の呼出の式へ訂正する
C_FUNCTION_TYPE_SIZEOF: tuple[tuple[str, str], ...] = (
	(
		"(sizeof_expression type: (type_descriptor type: (type_identifier) declarator: (abstract_function_declarator parameters: (parameter_list))))",
		"(sizeof_expression value: (parenthesized_expression (call_expression function: (identifier) arguments: (argument_list))))"
	),
)

C_FUNCTION_TYPE_PARAMETERS: str = (
	"declarator: (abstract_function_declarator parameters: " +
	"(parameter_list (parameter_declaration type: (type_identifier) declarator: (pointer_declarator declarator: (identifier)))))))"
)

C_PRODUCT_ARGUMENTS: str = "(argument_list (binary_expression left: (identifier) right: (identifier)))))))"

C_FUNCTION_TYPE_MACRO_ARGUMENTS: tuple[tuple[str, str], ...] = tuple(
	(
		"(macro_type_specifier name: (identifier) type: (type_descriptor type: (type_identifier) " + comment +
		C_FUNCTION_TYPE_PARAMETERS + following,
		"(expression_statement (call_expression function: (identifier) arguments: (argument_list (call_expression function: (identifier) " +
		comment + "arguments: " + C_PRODUCT_ARGUMENTS + following
	) for comment, following in (("", " (return_statement (number_literal))"), ("", " (macro_type_specifier"), ("(comment) ", ""))
)

# 型変換の式は `sizeof` の被演算子に為らない為，型名の `sizeof` に続く符号と数を，型変換した値でなく加減算の右の被演算子と読む（C11 6.5.3 と [expr.sizeof]）
C_SIZEOF_TYPE_ARITHMETIC: tuple[tuple[str, str], ...] = tuple(
	(
		f"(sizeof_expression value: (cast_expression type: (type_descriptor type: {measured}) value: (number_literal)))",
		f"(binary_expression left: (sizeof_expression type: (type_descriptor type: {measured})) right: (number_literal))"
	) for measured in
	("(primitive_type)", "(struct_specifier name: (type_identifier))", "(primitive_type) declarator: (abstract_pointer_declarator)")
)

# 関数型への型変換は無い為，括弧で囲む呼出に続く符号を，型変換した値でなく減算と読む（C11 6.5.4）
C_CALL_ARITHMETIC: tuple[tuple[str, str], ...] = (
	(
		"(cast_expression type: (type_descriptor type: (type_identifier) declarator: (abstract_parenthesized_declarator " +
		"(abstract_function_declarator parameters: (parameter_list (parameter_declaration type: (type_identifier)))))) " +
		"value: (unary_expression argument: (identifier)))",
		"(binary_expression left: (parenthesized_expression (call_expression function: (identifier) " +
		"arguments: (argument_list (parenthesized_expression (identifier))))) right: (identifier))"
	),
)

# `sizeof` の値の複合リテラルに，後置の演算 (`.`, `->`, `[]`, `()`, `++`, `--`) が直に続く形
# 複合リテラルは後置の式で，後置の演算の全体が `sizeof` の被演算子である（C11 6.5.2 と 6.5.3 と [expr.post]）
# 拡張の木は後置の演算の前で値を終えた中間の読みで，製品が後置の演算の受手を括弧で確定し，言語の規則の通りに読み直す
C_SIZEOF_LITERAL_POSTFIX: tuple[tuple[str, str], ...] = tuple(
	(
		f"(sizeof_expression value: ({operation} argument: {literal} {operand}))",
		f"({operation} argument: (sizeof_expression value: {literal}) {operand})"
	) for operation, literal, operand in (
		(
			"field_expression",
			"(compound_literal_expression type: (type_descriptor type: (struct_specifier name: (type_identifier))) " +
			"value: (initializer_list (number_literal)))",
			"field: (field_identifier)"
		),
		(
			"subscript_expression",
			"(compound_literal_expression type: (type_descriptor type: (primitive_type) declarator: (abstract_array_declarator)) " +
			"value: (initializer_list (number_literal) (number_literal)))",
			"index: (number_literal)"
		)
	)
)

# 条件付前処理の枝の先頭と `#endif` の後の `else` を，型の名前でなく，前の `if` の `else` の節と読む（C11 6.8.4.1 と [stmt.if]）
C_CALL_STATEMENT: str = "(expression_statement (call_expression function: (identifier) arguments: (argument_list)))"

# 宣言子の後に並ぶ属性を，１つずつ宣言子へ重ねて読む（木の深さが変わるだけで，属性の順と所属は同じ）
C_REPEATED_ATTRIBUTES: dict[str, tuple[str, str]] = {
	kind: (
		f"(attributed_declarator ({name}) (attribute_declaration ({kind} {value})) (attribute_declaration ({kind} {value})))",
		f"(attributed_declarator (attributed_declarator ({name}) (attribute_declaration ({kind} {value}))) (attribute_declaration ({kind} {value})))"
	) for kind, name, value in
	(("attribute", "field_identifier", "name: (identifier)"), ("annotation", "identifier", "(number_literal)"))
}

C_DETACHED_ELSE: tuple[str, str] = (
	"(declaration type: (type_identifier) declarator: (function_declarator declarator: (identifier) parameters: (parameter_list)))",
	f"(else_clause {C_CALL_STATEMENT})"
)

C_DETACHED_ELSE_IF_MISREAD: str = (
	"(function_definition type: (type_identifier) declarator: (function_declarator declarator: (identifier) parameters: " +
	"(parameter_list (parameter_declaration type: (type_identifier)))) body: "
)

C_DETACHED_ELSE_CHAIN: tuple[str, str] = (
	f"{C_DETACHED_ELSE_IF_MISREAD}(compound_statement {C_CALL_STATEMENT} {C_CALL_STATEMENT})) {C_DETACHED_ELSE[0]}",
	"(else_clause (if_statement condition: {} consequence: " +
	f"(compound_statement {C_CALL_STATEMENT} {C_CALL_STATEMENT}) alternative: {C_DETACHED_ELSE[1]}))"
)

CPP_NAME_CONDITION: str = "(condition_clause value: (identifier))"

CPP_NESTED_IF_BLOCK: str = (
	f"(compound_statement (if_statement condition: {CPP_NAME_CONDITION} consequence: {C_CALL_STATEMENT}))"
)

# `while` の本体で終わる２箇所を含む５箇所で，枝の先頭の宣言を `else` の節へ訂正する
CPP_DETACHED_ELSE_HOST: tuple[str, str] = (
	"(preproc_if condition: (identifier) " + C_DETACHED_ELSE[0],
	"(preproc_if condition: (identifier) " + C_DETACHED_ELSE[1]
)

CPP_DETACHED_ELSE_BRANCHES: tuple[tuple[str, str], ...] = (
	(f"alternative: (preproc_else {C_DETACHED_ELSE[0]}", f"alternative: (preproc_else {C_DETACHED_ELSE[1]}"),
	(
		f"{C_DETACHED_ELSE_IF_MISREAD}{CPP_NESTED_IF_BLOCK}))) {C_DETACHED_ELSE[0]}",
		f"(else_clause (if_statement condition: {CPP_NAME_CONDITION} consequence: {CPP_NESTED_IF_BLOCK})))) {C_DETACHED_ELSE[1]}"
	)
)

CPP_DETACHED_ELSE_HOSTS: tuple[tuple[str, str], ...] = CPP_DETACHED_ELSE_BRANCHES + (CPP_DETACHED_ELSE_HOST,) * 5

# `&&` は１つのトークンなので，アドレスのアドレスでなく，ラベルの値の演算子と読む（[lex.pptoken] と GCC の Labels as Values）
CPP_LABEL_ADDRESS: tuple[tuple[str, str], ...] = (
	(
		"(pointer_expression argument: (pointer_expression argument: (identifier)))",
		"(pointer_expression argument: (statement_identifier))"
	),
)

# 型とも式とも読める型引数を型と読む ([temp.arg])
CPP_NAME_TYPE: str = "(type_descriptor type: (type_identifier))"

CPP_LEADING_TYPE_ARGUMENT: tuple[str, str] = (
	"(template_argument_list (identifier) (type_descriptor type: (template_type ",
	f"(template_argument_list {CPP_NAME_TYPE} (type_descriptor type: (template_type "
)

# パックの展開を最も内側に持つ型引数の並びを，比較でなく型引数の並びと読む ([temp.names], [temp.variadic])
CPP_PACK_TYPE: str = (
	"(template_type name: (type_identifier) arguments: (template_argument_list (parameter_pack_expansion pattern: "
)

CPP_NESTED_TEMPLATE_PACK: tuple[tuple[str, str], ...] = (
	(
		f"(binary_expression left: (binary_expression left: (qualified_identifier {CPP_SCOPE}(identifier)) right: (qualified_identifier " +
		f"{CPP_SCOPE}(template_function name: (identifier) arguments: {CPP_WRAPPED_ARGUMENT}(type_identifier))) (type_descriptor type: " +
		f"(qualified_identifier {CPP_SCOPE}{CPP_PACK_TYPE}{CPP_NAME_TYPE}))))))))) right: (parenthesized_expression (compound_literal_expression",
		f"(call_expression function: (qualified_identifier {CPP_SCOPE}(template_function name: (identifier) arguments: " +
		f"{CPP_WRAPPED_ARGUMENT}(template_type name: (type_identifier) arguments: {CPP_WRAPPED_ARGUMENT}(type_identifier))) " +
		f"(type_descriptor type: (qualified_identifier {CPP_SCOPE}{CPP_PACK_TYPE}{CPP_NAME_TYPE})))))))))))) " +
		"arguments: (argument_list (compound_literal_expression"
	),
	*[CPP_LEADING_TYPE_ARGUMENT] * 5,
	(
		f"pattern: (template_function name: (identifier) arguments: {CPP_MISREAD_ARGUMENTS})",
		f"pattern: (type_descriptor type: {CPP_NAMED_TYPE})"
	),
	(
		f"pattern: (qualified_identifier {CPP_SCOPE}(identifier))",
		f"pattern: (type_descriptor type: (qualified_identifier {CPP_SCOPE}(type_identifier)))"
	)
)

# 名前の宣言を知らない文法には，`<` の後の並びが比較とも型引数とも読める ([temp.names], [temp.arg])
# 拡張の木は，修飾名の末尾の名前の `<` も閉じる並びが在れば型引数の並びと読む中間の読みで，製品が宣言した名前と実引数の形から比較へ戻す
CPP_FUNCTION_TYPE_ARGUMENT: str = "(type_descriptor type: {} declarator: (abstract_function_declarator "
CPP_NAME_COMPARISON: str = "(binary_expression left: (identifier) right: (identifier))"

CPP_MEMBER_COMPARISON: str = (
	"(binary_expression left: (field_expression argument: (identifier) field: (field_identifier)) right: (identifier))"
)

CPP_SCOPED_COMPARISON: str = f"(binary_expression left: (qualified_identifier {CPP_SCOPE}(identifier)) right: "
CPP_NAMED_CALL_TAIL: str = " arguments: (argument_list (identifier)))"

CPP_SCOPED_CALL: str = (
	f"(call_expression function: (qualified_identifier {CPP_SCOPE}(template_function name: (identifier) arguments: " +
	f"(template_argument_list {{}}))){CPP_NAMED_CALL_TAIL}"
)

CPP_COMPARISON_TYPE_ARGUMENTS: tuple[tuple[str, str], ...] = (
	(
		f"{CPP_NAME_TYPE} {CPP_NAME_COMPARISON})){CPP_NAMED_CALL_TAIL} {CPP_SCOPED_CALL.format('(number_literal)')}",
		f"{CPP_NAME_TYPE} {CPP_FUNCTION_TYPE_ARGUMENT.format(CPP_NAMED_TYPE)}parameters: (parameter_list (parameter_declaration type: " +
		f"(type_identifier))))) {CPP_SCOPED_COMPARISON}(number_literal)))){CPP_NAMED_CALL_TAIL}"
	),
	*[CPP_LEADING_TYPE_ARGUMENT] * 3,
	*[
		(
			CPP_FUNCTION_TYPE_ARGUMENT.format(f"(template_type name: (type_identifier) arguments: {CPP_MISREAD_ARGUMENTS})"),
			CPP_FUNCTION_TYPE_ARGUMENT.format(CPP_NAMED_TYPE)
		)
	] * 3,
	(
		f"{CPP_SCOPED_COMPARISON}(identifier)) (call_expression function: {CPP_NAMED_CALL}{CPP_NAMED_CALL_TAIL}",
		CPP_SCOPED_CALL.format(f"{CPP_NAME_TYPE} {CPP_NAME_COMPARISON}")
	),
	(
		f"{CPP_SCOPED_COMPARISON}(identifier))) {CPP_MEMBER_COMPARISON} (call_expression function: {CPP_NAMED_CALL}{CPP_NAMED_CALL_TAIL}",
		CPP_SCOPED_CALL.format(f"{CPP_NAME_TYPE} {CPP_MEMBER_COMPARISON} {CPP_NAME_COMPARISON}") + ")"
	)
)

# 型の別名の文と誤読した `type` の呼出に続く属性・添字への代入を，式文の代入へ訂正する
PYTHON_TYPE_CALL: str = "(call function: (identifier) arguments: (argument_list (identifier)))"

PYTHON_TYPE_CALL_ASSIGNMENTS: tuple[tuple[str, str], ...] = (
	(
		"(type_alias_statement left: (type (attribute object: (parenthesized_expression (identifier)) attribute: (identifier))) " +
		"right: (type (call function: (identifier) arguments: (argument_list (keyword_argument name: (identifier) value: (identifier))))))",
		f"(assignment left: (attribute object: {PYTHON_TYPE_CALL} attribute: (identifier)) " +
		"right: (call function: (identifier) arguments: (argument_list (keyword_argument name: (identifier) value: (identifier)))))"
	),
	(
		"(type_alias_statement left: (type (attribute object: (parenthesized_expression (identifier)) attribute: (identifier))) " +
		"right: (type (integer)))",
		f"(assignment left: (attribute object: {PYTHON_TYPE_CALL} attribute: (identifier)) right: (integer))"
	),
	(
		"(type_alias_statement left: (type (subscript value: (parenthesized_expression (identifier)) subscript: (integer))) " +
		"right: (type (integer)))",
		f"(assignment left: (subscript value: {PYTHON_TYPE_CALL} subscript: (integer)) right: (integer))"
	)
)

# 型検査の右辺を位置のパターンでなくタプルの式の定数パターンと読む誤読と，スライスの中身の関係パターンを範囲の式の比較と読む誤読の訂正（C# 言語仕様 11.2.5）
CSHARP_TUPLE_PATTERN: tuple[str, str] = (
	"(constant_pattern (tuple_expression (argument (integer_literal)) (argument (integer_literal))))",
	"(recursive_pattern (positional_pattern_clause (subpattern (constant_pattern (integer_literal))) (subpattern (constant_pattern (integer_literal)))))"
)

CSHARP_RELATIONAL_SLICE: tuple[str, str] = (
	"(constant_pattern (binary_expression left: (range_expression) right: (integer_literal)))",
	"(slice_pattern (relational_pattern (integer_literal)))"
)

# 型検査より強い演算の連なり (`e is 1 + 2 + 3`) の２つ目の演算を，型検査の結果でなくパターンの定数へ結び付ける訂正（C# 言語仕様 12.4.2）
CSHARP_NUMBER_SUM: str = "(binary_expression left: (integer_literal) right: (integer_literal))"
CSHARP_TEXT: str = "(string_literal (string_literal_content))"

CSHARP_CONSTANT_CHAINS: tuple[tuple[str, str], ...] = tuple(
	(
		"(binary_expression left: (is_pattern_expression expression: (identifier) pattern: " +
		f"(constant_pattern {left})) right: {right})",
		f"(is_pattern_expression expression: (identifier) pattern: (constant_pattern (binary_expression left: {left} right: {right})))"
	) for left, right in (
		*[(CSHARP_NUMBER_SUM, "(integer_literal)")] * 2,
		(f"(parenthesized_expression {CSHARP_NUMBER_SUM})", "(integer_literal)"),
		(f"(binary_expression left: {CSHARP_TEXT} right: {CSHARP_TEXT})", CSHARP_TEXT)
	)
)

# パターンにポインター型は書けず，スライスの後の `*` を乗算と読む訂正
CSHARP_SLICE_PRODUCT: tuple[str, str] = (
	"(slice_pattern (declaration_pattern type: (pointer_type type: (identifier)) name: (identifier)))",
	"(slice_pattern (constant_pattern (binary_expression left: (identifier) right: (identifier))))"
)

# `#endregion` の行の残りを，コメントでなく本文と読む訂正（C# 言語仕様 6.5.6）
CSHARP_ENDREGION_TEXT: tuple[str, str] = "(preproc_endregion (comment))", "(preproc_endregion content: (preproc_arg))"

# `#endif;` の後の行を，続く指示迄読み飛ばさず，全て文と読む違い
CSHARP_NUMBER_VARIABLE: str = (
	"(local_declaration_statement (variable_declaration type: (predefined_type) (variable_declarator name: (identifier) (integer_literal))))"
)

CSHARP_DIRECTIVE_LINE_REST: tuple[tuple[str, str], ...] = (
	(
		" ".join([CSHARP_NUMBER_VARIABLE] * 3),
		" ".join([CSHARP_NUMBER_VARIABLE] * 2 + ["(empty_statement)"] + [CSHARP_NUMBER_VARIABLE] * 2)
	),
)

# 元の文法が最初の枝だけを読む，枝毎に分けた `else` の節の連なりで，後の枝の `else` の節を其の枝の文と読む違い
CSHARP_CALL: str = "(expression_statement (invocation_expression function: (identifier) arguments: (argument_list)))"
CSHARP_NESTED_CALL: str = f"(block (if_statement condition: (identifier) consequence: {CSHARP_CALL}))"
CSHARP_DETACHED_IF: str = f"(if_statement condition: (identifier) consequence: {CSHARP_NESTED_CALL}"
CSHARP_DETACHED_CHAIN: str = f"{CSHARP_DETACHED_IF} alternative: {CSHARP_DETACHED_IF} alternative: {CSHARP_CALL}))"
CSHARP_DETACHED_ELSE: str = "(local_function_statement type: (identifier) name: (identifier) parameters: (parameter_list"

CSHARP_DETACHED_ELSE_CHAINS: tuple[tuple[str, str], ...] = (
	(
		f"body: (block {CSHARP_DETACHED_CHAIN}",
		f"body: (block {CSHARP_DETACHED_IF} alternative: {CSHARP_DETACHED_IF})) {CSHARP_DETACHED_ELSE}))"
	),
	(
		f"{CSHARP_CALL} {CSHARP_DETACHED_CHAIN}",
		f"{CSHARP_CALL} {CSHARP_DETACHED_IF}) {CSHARP_DETACHED_ELSE} (parameter name: (identifier))) " +
		f"body: {CSHARP_NESTED_CALL}) {CSHARP_DETACHED_ELSE}))"
	)
)

# 枝の終わりで閉じない `if` の後の `else` の節を，枝を選ばない経路の `if` へ所属させる訂正
CSHARP_DETACHED_ELSE_HOSTS: tuple[tuple[str, str], ...] = CSHARP_DETACHED_ELSE_CHAINS + (
	(
		f"consequence: (if_statement condition: (identifier) consequence: {CSHARP_CALL} alternative: {CSHARP_CALL}))",
		f"consequence: (if_statement condition: (identifier) consequence: {CSHARP_CALL}) alternative: {CSHARP_CALL})"
	),
	(f"{CSHARP_NESTED_CALL})) alternative: {CSHARP_CALL})", f"{CSHARP_NESTED_CALL} alternative: {CSHARP_CALL})))")
)

# クラスの本体の文 (JLS 8.1.7) と予約語の `try`，`catch` (JLS 3.9) を，コンストラクターの宣言と読む誤読の訂正
JAVA_CLASS_BODY_STATEMENT: tuple[tuple[str, str], ...] = (
	(
		"(compact_constructor_declaration name: (identifier) body: (block (expression_statement (method_invocation name: (identifier) arguments: (argument_list))))) " +
		"(constructor_declaration name: (identifier) parameters: (formal_parameters (formal_parameter type: (type_identifier) name: (identifier))) body: (constructor_body (expression_statement (method_invocation name: (identifier) arguments: (argument_list))))) " +
		"(field_declaration type: (integral_type) declarator: (variable_declarator name: (identifier))))",
		"(MISSING \"}\"))) " +
		"(try_statement body: (block (expression_statement (method_invocation name: (identifier) arguments: (argument_list)))) " +
		"(catch_clause (catch_formal_parameter (catch_type (type_identifier)) name: (identifier)) body: (block (expression_statement (method_invocation name: (identifier) arguments: (argument_list)))))) " +
		"(local_variable_declaration type: (integral_type) declarator: (variable_declarator name: (identifier))) " + "(ERROR"
	),
)

# 名前の無い変数の位置 (JLS 6.1) の外の `_` を，名前・`underscore_pattern` と読む誤読の訂正
JAVA_RESERVED_NAMES: tuple[tuple[str, str], ...] = (
	(
		"(class_declaration name: (identifier) body: (class_body)) " + "(class_declaration name: (identifier) body: (class_body)) " +
		"(class_declaration name: (identifier) body: (class_body)) " +
		"(class_declaration name: (identifier) body: (class_body (field_declaration type: (integral_type) declarator: (variable_declarator name: (identifier))) " +
		"(field_declaration type: (type_identifier) declarator: (variable_declarator name: (identifier))) " +
		"(field_declaration type: (integral_type) declarator: (variable_declarator name: (underscore_pattern))))) " +
		"(class_declaration name: (identifier) body: (class_body (method_declaration type: (void_type) name: (identifier) parameters: (formal_parameters (formal_parameter type: (integral_type) name: (underscore_pattern))) body: (block)))) " +
		"(record_declaration name: (identifier) parameters: (formal_parameters (formal_parameter type: (integral_type) name: (underscore_pattern",
		"(ERROR) (block) (class_declaration name: (identifier) body: (class_body)) " +
		"(class_declaration name: (identifier) body: (class_body)) " +
		"(class_declaration name: (identifier) body: (class_body (field_declaration type: (integral_type) declarator: (variable_declarator name: (identifier))) " +
		"(field_declaration type: (type_identifier) declarator: (variable_declarator name: (identifier))) " +
		"(ERROR (integral_type)))) " +
		"(class_declaration name: (identifier) body: (class_body (method_declaration type: (void_type) name: (identifier) parameters: (formal_parameters (ERROR (integral_type))) body: (block)))) " +
		"(record_declaration name: (identifier) parameters: (formal_parameters (ERROR (integral_type"
	),
)

# 前置の包含の範囲 `..=` を，範囲を左辺とする代入と読む誤読の訂正（rustc は `..=..` を `..=` の右辺の `..` と読む）
RUST_PREFIX_RANGES: tuple[tuple[str, str], ...] = (
	(
		"(let_declaration pattern: (identifier) value: (reference_expression value: (index_expression (array_expression " +
		"(assignment_expression left: (range_expression) right: (range_expression))) (range_expression))))",
		"(let_declaration pattern: (identifier) value: (reference_expression value: (index_expression (array_expression " +
		"(range_expression (range_expression))) (range_expression))))"
	),
	(
		"(let_declaration pattern: (identifier) value: (assignment_expression left: (assignment_expression left: (range_expression) " +
		"right: (range_expression)) right: (range_expression (range_expression))))",
		"(let_declaration pattern: (identifier) value: (range_expression (range_expression (range_expression (range_expression)))))"
	)
)

# 終端を省ける範囲の右辺の前置の記号を，元の文法は終端の無い範囲を左辺とする二項演算に読む
RUST_OPEN_RANGE_PREFIX_OPERANDS: tuple[tuple[str, str], ...] = (
	(
		"(let_declaration pattern: (identifier) value: (binary_expression left: (range_expression (integer_literal)) " +
		"right: (type_cast_expression value: (identifier) type: (primitive_type)))) " +
		"(let_declaration pattern: (identifier) value: (binary_expression left: (range_expression (integer_literal)) " +
		"right: (type_cast_expression value: (identifier) type: (primitive_type)))) " +
		"(let_declaration pattern: (identifier) value: (binary_expression left: (binary_expression left: (range_expression " +
		"(integer_literal)) right: (identifier)) right: (integer_literal))) " +
		"(let_declaration pattern: (identifier) value: (binary_expression left: (range_expression) " +
		"right: (type_cast_expression value: (identifier) type: (primitive_type))))",
		"(let_declaration pattern: (identifier) value: (range_expression (integer_literal) " +
		"(type_cast_expression value: (unary_expression (identifier)) type: (primitive_type)))) " +
		"(let_declaration pattern: (identifier) value: (range_expression (integer_literal) " +
		"(type_cast_expression value: (unary_expression (identifier)) type: (primitive_type)))) " +
		"(let_declaration pattern: (identifier) value: (range_expression (integer_literal) " +
		"(binary_expression left: (unary_expression (identifier)) right: (integer_literal)))) " +
		"(let_declaration pattern: (identifier) value: (range_expression " +
		"(type_cast_expression value: (unary_expression (identifier)) type: (primitive_type))))"
	),
)

# 値を取る脱出に続く括弧の値を，脱出を受手とする呼出と読む誤読の訂正（A.2 の `break (x) + 1` の拡張，rustc は括弧を `break` の値と読む）
RUST_JUMP_VALUE_PARENS: tuple[tuple[str, str], ...] = (
	(
		"(expression_statement (if_expression condition: (call_expression function: (break_expression) arguments: (arguments (generic_function function: (identifier) type_arguments: (type_arguments (type_identifier))))) consequence: (block)",
		"(expression_statement (if_expression condition: (break_expression (parenthesized_expression (generic_function function: (identifier) type_arguments: (type_arguments (type_identifier))))) consequence: (block)"
	),
	(
		"(expression_statement (if_expression condition: (call_expression function: (break_expression) arguments: (arguments (self))) consequence: (block)",
		"(expression_statement (if_expression condition: (break_expression (parenthesized_expression (self))) consequence: (block)"
	),
	(
		"(expression_statement (if_expression condition: (call_expression function: (break_expression) arguments: (arguments (block))) consequence: (block)",
		"(expression_statement (if_expression condition: (break_expression (parenthesized_expression (block))) consequence: (block)"
	),
	(
		"(expression_statement (if_expression condition: (call_expression function: (break_expression) arguments: (arguments (generic_function function: (scoped_identifier path: (crate) name: (identifier)) type_arguments: (type_arguments (primitive_type))))) consequence: (block)",
		"(expression_statement (if_expression condition: (break_expression (parenthesized_expression (generic_function function: (scoped_identifier path: (crate) name: (identifier)) type_arguments: (type_arguments (primitive_type))))) consequence: (block)"
	)
)

# 入力は括弧を外す対照（フィールド・括弧の後の演算・実引数の中のブロック）の訂正も含む
RUST_JUMP_VALUE_PARENS_INPUT: tuple[tuple[str, str], ...] = (
	(
		"(expression_statement (if_expression condition: (call_expression function: (break_expression) arguments: (arguments (generic_function function: (identifier) type_arguments: (type_arguments (type_identifier))))) consequence: (block)",
		"(expression_statement (if_expression condition: (break_expression (parenthesized_expression (generic_function function: (identifier) type_arguments: (type_arguments (type_identifier))))) consequence: (block)"
	),
	(
		"(expression_statement (if_expression condition: (call_expression function: (break_expression) arguments: (arguments (self))) consequence: (block)",
		"(expression_statement (if_expression condition: (break_expression (parenthesized_expression (self))) consequence: (block)"
	),
	(
		"(expression_statement (if_expression condition: (call_expression function: (break_expression) arguments: (arguments (block))) consequence: (block)",
		"(expression_statement (if_expression condition: (break_expression (parenthesized_expression (block))) consequence: (block)"
	),
	(
		"(expression_statement (if_expression condition: (call_expression function: (break_expression) arguments: (arguments (generic_function function: (scoped_identifier path: (crate) name: (identifier)) type_arguments: (type_arguments (primitive_type))))) consequence: (block)",
		"(expression_statement (if_expression condition: (break_expression (parenthesized_expression (generic_function function: (scoped_identifier path: (crate) name: (identifier)) type_arguments: (type_arguments (primitive_type))))) consequence: (block)"
	),
	(
		"(expression_statement (if_expression condition: (call_expression function: (break_expression) arguments: (arguments (field_expression value: (identifier) field: (field_identifier)))) consequence: (block)",
		"(expression_statement (if_expression condition: (break_expression (parenthesized_expression (field_expression value: (identifier) field: (field_identifier)))) consequence: (block)"
	),
	(
		"(expression_statement (if_expression condition: (binary_expression left: (call_expression function: (break_expression) arguments: (arguments (identifier))) right: (integer_literal)) consequence: (block)",
		"(expression_statement (if_expression condition: (break_expression (binary_expression left: (parenthesized_expression (identifier)) right: (integer_literal))) consequence: (block)"
	),
	(
		"arguments: (arguments (call_expression function: (break_expression) arguments: (arguments (block))) (integer_literal))",
		"arguments: (arguments (break_expression (parenthesized_expression (block))) (integer_literal))"
	)
)

# `let` の値の最上位の左辺の在る範囲 (R9) を，元の文法が `if let` の条件と読む誤読の訂正（rustc は `let` の文を式の位置に置いたエラーとして拒む為，拡張した文法はエラーと読む）
RUST_LET_RANGE_LEFT: tuple[tuple[str, str], ...] = (
	(
		"(expression_statement (if_expression condition: (let_condition pattern: (tuple_struct_pattern type: (identifier)) value: (range_expression (identifier) (identifier))) consequence: (block))) " +
		"(expression_statement (call_expression function: (identifier) arguments: (arguments (identifier))))",
		"(ERROR (tuple_struct_pattern type: (identifier)) (range_expression (identifier) (call_expression function: (struct_expression name: (type_identifier) " +
		"body: (field_initializer_list)) (ERROR (identifier)) arguments: (arguments (identifier))))) (empty_statement)"
	),
)

# 中身を文字として読む要素 (`title`, `textarea`, `xmp`) の中のコメント・タグの形を，元の文法のコメント・要素の読みから本文へ訂正する（HTML の構文解析の RCDATA，RAWTEXT）
HTML_TEXT_CONTENT_COMMENTS: tuple[tuple[str, str], ...] = (
	(
		"(start_tag (tag_name)) (text) (comment) (end_tag (tag_name))) (comment)",
		"(start_tag (tag_name)) (text) (text) (end_tag (tag_name))) (comment)"
	),
	(
		"(tag_name)) (comment) (end_tag (tag_name))) (element (start_tag (tag_name)) (comment) (end_tag (tag_name))) (element (start_tag (tag_name)) (comment) (element",
		"(tag_name)) (comment) (end_tag (tag_name))) (element (start_tag (tag_name)) (text) (end_tag (tag_name))) (element (start_tag (tag_name)) (comment) (element"
	)
)

HTML_TEXT_CONTENT_TAGS: tuple[tuple[str, str], ...] = (
	(
		"(text) (element (start_tag (tag_name) (attribute (attribute_name))) (element (start_tag (tag_name) (attribute (attribute_name) (quoted_attribute_value (attribute_value))) (attribute (attribute_name) (attribute_value))) (text)",
		"(text) (text)"
	),
	("(text) (end_tag (tag_name)))) (end_tag", "(text) (end_tag"),
	(
		"(start_tag (tag_name)) (text) (element (start_tag (tag_name) (attribute (attribute_name))) (text)) (end_tag (tag_name))) (element",
		"(start_tag (tag_name)) (text) (text) (end_tag (tag_name))) (element"
	),
	("(text) (element (start_tag (tag_name) (attribute (attribute_name))) (text)) (end_tag", "(text) (text) (end_tag")
)

HTML_TEXT_CONTENT_VERBATIM: tuple[tuple[str, str], ...] = (
	("(text) (comment) (element (start_tag (tag_name)) (text) (end_tag (tag_name))) (text)", "(text) (text)"),
	(
		"(element (start_tag (tag_name)) (text) (comment) (text) (end_tag (tag_name))) (element",
		"(element (start_tag (tag_name)) (text) (text) (end_tag (tag_name))) (element"
	)
)

# 空白・`/`・`>` の何れでもない `.` を，属性でなくタグの名前の続きとして読む（HTML 規格 13.2.5.8）
HTML_DOTTED_TAG_NAME: tuple[tuple[str, str], ...] = (
	("(element (start_tag (tag_name) (attribute (attribute_name))) (text))", "(element (start_tag (tag_name)) (text))"),
)

# `frameset` の中と閉じた後で無視される `svg` の子の `noframes` の内容を，元の文法の要素の読みから本文へ訂正する（HTML の構文解析の `in frameset` と `after frameset`）
HTML_FRAMESET_NOFRAMES: tuple[tuple[str, str], ...] = (
	("(text) (element (start_tag (tag_name)) (text)", "(text) (text)"),
	("(end_tag (tag_name))) (end_tag (tag_name))))", "(end_tag (tag_name))))")
)

# メソッドの本体の定数への代入（単独・多重代入・ブロックの中）を，代入の読みから入力のエラーへ訂正する（Ruby の「dynamic constant assignment」）
RUBY_METHOD_CONSTANT_ASSIGNMENTS: tuple[tuple[str, str], ...] = (
	(
		"(body_statement (assignment left: (constant) right: (integer))",
		"(body_statement (call method: (constant) (ERROR) arguments: (argument_list (integer)))"
	),
	("(left_assignment_list (identifier) (constant))", "(left_assignment_list (identifier)) (ERROR (constant))"),
	(
		"(block_body (assignment left: (constant) right: (integer))",
		"(block_body (call method: (constant) (ERROR) arguments: (argument_list (integer)))"
	)
)

# メソッドの仮引数の既定値の定数への代入を，代入の読みから入力のエラーへ訂正する
RUBY_METHOD_PARAMETER_ASSIGNMENTS: tuple[tuple[str, str], ...] = (
	(
		"(optional_parameter name: (identifier) value: (parenthesized_statements (assignment left: (constant) right: (integer))))",
		"(optional_parameter name: (identifier) value: (parenthesized_statements (call method: (constant) (ERROR) arguments: (argument_list (integer)))))"
	),
	(
		"(keyword_parameter name: (identifier) value: (parenthesized_statements (assignment left: (constant) right: (integer))))",
		"(keyword_parameter name: (identifier) value: (parenthesized_statements (call method: (constant) (ERROR) arguments: (argument_list (integer)))))"
	)
)

# メソッドの本体のヒアドキュメントの本文の補間の定数への代入を，代入の読みから入力のエラーへ訂正する
RUBY_METHOD_HEREDOC_ASSIGNMENTS: tuple[tuple[str, str], ...] = (
	(
		"(interpolation (assignment left: (constant) right: (integer)))",
		"(interpolation (call method: (constant) (ERROR) arguments: (argument_list (integer))))"
	),
)

# `return`・`break`・`next` の直後の括弧を，実引数の並びの囲みでなく値の括弧へ訂正する（Ruby の文法の `command_call`）
RUBY_NEGATION: str = "(unary operand: (identifier))"
RUBY_INTEGER_CALL: str = "(call receiver: (integer) method: (identifier))"
RUBY_NAME_SUM: str = "(binary left: (identifier) right: (identifier))"

RUBY_JUMP_VALUE_PARENS: dict[tuple[str, str], tuple[str, str]] = {
	(jump, value): (f"({jump} (argument_list {value}))", f"({jump} (argument_list (parenthesized_statements {value})))") for jump in
	("return", "break", "next") for value in (
		"(identifier)",
		"(identifier) (comment)",
		"(comment) (identifier)",
		RUBY_NEGATION,
		RUBY_INTEGER_CALL,
		f"(unary operand: {RUBY_INTEGER_CALL})",
		RUBY_NAME_SUM
	)
}

# 代入の右辺の展開に続く数値の符号は，メソッドの呼出の前の数値に属する (`*-2.abs`)
RUBY_SPLAT_NUMBER_RECEIVER: tuple[tuple[str, str], ...] = (
	(
		"(splat_argument (unary operand: (call receiver: (integer) method: (identifier))))",
		"(splat_argument (call receiver: (unary operand: (integer)) method: (identifier)))"
	),
)

# 括弧の後の演算・参照を，文の外でなく値の中へ訂正する
RUBY_JUMP_VALUE_TAILS: tuple[tuple[str, str], ...] = tuple(
	(
		f"({kind}: (return (argument_list {value})){tail})",
		f"(return (argument_list ({kind}: (parenthesized_statements {value}){tail})))"
	) for kind, value, tail in (
		("scope_resolution scope", RUBY_NEGATION, " name: (constant)"),
		("call receiver", RUBY_NAME_SUM, " method: (identifier)"),
		("element_reference object", RUBY_NEGATION, " (integer)"),
		("binary left", "(identifier)", " right: (integer)"),
		("binary left", RUBY_NEGATION, " right: (integer)")
	)
)

# 文字列・本文の途中で始まるヒアドキュメントの本文を，後続の文を取り込んだ読みから，開始の行の次の行に在る読みへ訂正する
RUBY_HEREDOC_BODY: str = "(heredoc_body (heredoc_content) (heredoc_end))"

# 開始行の継続に続く行はブロックの次の文でなく，ヒアドキュメントの本文である
RUBY_HEREDOC_CONTINUATION: tuple[tuple[str, str], ...] = (
	(
		f"(argument_list (heredoc_beginning))) (integer) {RUBY_HEREDOC_BODY})",
		f"(argument_list (heredoc_beginning)))) {RUBY_HEREDOC_BODY}"
	),
)

RUBY_SUM_INTERPOLATION: str = "(interpolation (binary left: (integer) right: (integer)))"
RUBY_HEREDOC_IN_STRING: str = f"(array (heredoc_beginning) (string (string_content) {RUBY_HEREDOC_BODY} (string_content))))"

# 式の本体の未束縛の名前に続くヒアドキュメントと配列を，演算と添字でなく，括弧の無い呼出の実引数と読む訂正
RUBY_BODY_COMMANDS: tuple[tuple[str, str], ...] = (
	(
		"body: (binary left: (identifier) right: (unary operand: (constant)))) (binary left: (identifier) right: (integer)) (comment) "
		"(call method: (identifier) arguments: (argument_list (parenthesized_statements (unary operand: (integer))))) (constant)",
		"body: (call method: (identifier) arguments: (argument_list (heredoc_beginning)))) (heredoc_body (heredoc_content) "
		f"{RUBY_SUM_INTERPOLATION} (heredoc_content) (heredoc_end))"
	),
	(
		"body: (element_reference object: (identifier) (integer) (integer)))",
		"body: (call method: (identifier) arguments: (argument_list (array (integer) (integer)))))"
	)
)

RUBY_HEREDOC_AFTER_STRING: tuple[tuple[str, str], ...] = (
	(
		"(array (heredoc_beginning) (string (string_content)))) " +
		f"(heredoc_body (heredoc_content) (interpolation (heredoc_beginning)) (heredoc_content) (heredoc_end)) {RUBY_HEREDOC_BODY})",
		f"{RUBY_HEREDOC_IN_STRING} (assignment left: (identifier) right: (heredoc_beginning)) " +
		f"(heredoc_body (heredoc_content) (interpolation (heredoc_beginning)) {RUBY_HEREDOC_BODY} (heredoc_content) (heredoc_end)))"
	),
)

# 引用符の種類に依り，本文の補間・エスケープの節だけが異なる
RUBY_NESTED_HEREDOCS: tuple[str, str] = (
	"(heredoc_content) (interpolation (binary left: (heredoc_beginning) right: (heredoc_beginning))) (heredoc_content) " +
	"(interpolation (heredoc_beginning)) (heredoc_content) (heredoc_end)) " +
	"(heredoc_body (heredoc_content) (interpolation (heredoc_beginning)) (heredoc_content) (heredoc_end)) " +
	f"(heredoc_body (heredoc_content) (escape_sequence) (heredoc_content) {RUBY_SUM_INTERPOLATION} (heredoc_content) (escape_sequence) " +
	f"(heredoc_content) {RUBY_SUM_INTERPOLATION} (heredoc_content) (escape_sequence) (heredoc_content) (heredoc_end)) " +
	f"(heredoc_body (heredoc_content) {{}} (heredoc_content) (escape_sequence) (heredoc_content) {RUBY_SUM_INTERPOLATION} " +
	f"(heredoc_content) {RUBY_SUM_INTERPOLATION} (heredoc_content) (heredoc_end)))",
	f"{RUBY_HEREDOC_BODY} (heredoc_content) (interpolation (binary left: (heredoc_beginning) right: (heredoc_beginning))) (heredoc_content) " +
	f"(heredoc_body (heredoc_content) (interpolation (heredoc_beginning)) {RUBY_HEREDOC_BODY} (heredoc_content) (heredoc_end)) " +
	f"{RUBY_HEREDOC_BODY} (heredoc_content) (heredoc_end)) (assignment left: (identifier) right: " +
	f"(string (string_content) (interpolation (heredoc_beginning)) (string_content) {RUBY_HEREDOC_BODY} (string_content))) " +
	f"(assignment left: (identifier) right: {RUBY_HEREDOC_IN_STRING} " +
	"(assignment left: (identifier) right: (array (heredoc_beginning) (heredoc_beginning) (string (string_content){} " +
	f"(heredoc_body (heredoc_content) {RUBY_SUM_INTERPOLATION} (heredoc_content) (escape_sequence) (heredoc_content) (heredoc_end)) " +
	f"{RUBY_HEREDOC_BODY} (string_content){{}}))) " + " ".join(
		f"(assignment left: (identifier) right: (array (heredoc_beginning) ({kind} (string_content) " +
		f"(heredoc_body (heredoc_content) {RUBY_SUM_INTERPOLATION} (heredoc_content) (heredoc_end)) (string_content))))" for kind in
		("regex", "delimited_symbol")
	) + ")"
)

RUBY_QUOTED_NESTED_HEREDOCS: tuple[tuple[str, str], ...] = (
	(RUBY_NESTED_HEREDOCS[0].format("(interpolation (identifier))"), RUBY_NESTED_HEREDOCS[1].format("", "")),
)

RUBY_ESCAPED_NESTED_HEREDOCS: tuple[tuple[str, str], ...] = (
	(
		RUBY_NESTED_HEREDOCS[0].format("(escape_sequence)"),
		RUBY_NESTED_HEREDOCS[1].format(" (escape_sequence)", " (escape_sequence) (string_content)" * 2)
	),
)

# アクセサーの属性の並びは監視の宣言と同じ修飾子の列に属する
SWIFT_ACCESSOR_ATTRIBUTE: str = "(attribute (user_type (type_identifier)))"
SWIFT_ACCESSOR_DIRECTIVES: str = f"(directive (simple_identifier)) {SWIFT_ACCESSOR_ATTRIBUTE} (directive)"

# 値を渡すアクセサー (`yielding borrow`) を，値を返すゲッターと分けて読む
SWIFT_YIELDING_ACCESSORS: tuple[tuple[str, str], ...] = tuple(
	tuple(f"{prefix}(computed_{name} {suffix}" for name in ("getter", "read")) for prefix, suffix in (
		(
			"(class_body (property_declaration (value_binding_pattern) name: (pattern bound_identifier: (simple_identifier)) " +
			"(type_annotation name: (user_type (type_identifier))) computed_value: (computed_property ",
			"(getter_specifier) (statements (control_transfer_statement result: (simple_identifier))"
		),
		("", "(getter_specifier (mutation_modifier))"),
		("name: (user_type (type_identifier)) (computed_property ", "(getter_specifier) ")
	)
)

# 初期値の呼出の後の `didSet` を，末尾クロージャーの中の呼出でなくアクセサーと読む訂正（`swiftc -dump-parse` で確認）
SWIFT_NAMED_CALL: str = (
	"(statements (call_expression (simple_identifier) (call_suffix (value_arguments (value_argument value: (simple_identifier)))"
)

# 期待結果の側は，整形で補う `return` を本体の終わりに含む
SWIFT_CALLED_OBSERVERS: dict[str, tuple[str, str]] = {
	extension: (
		f"(value_arguments) (lambda_literal {SWIFT_NAMED_CALL} (lambda_literal {SWIFT_NAMED_CALL})){end})))))))",
		f"(value_arguments))) (willset_didset_block (didset_clause (simple_identifier) {SWIFT_NAMED_CALL})){end}))"
	) for extension, end in (("in", ")"), ("out", " (control_transfer_statement))"))
}

# 範囲の `..` の後の斜線は，左辺が閉じて居ても除算でなく正規表現を始める（Ruby の構文木で確認）
RUBY_MISREAD_RANGE: str = "(binary left: (binary left: (range begin: {}) right: (identifier)) right: {})"
RUBY_RANGE_REGEX: str = "(range begin: {} end: (regex (string_content)))"

RUBY_RANGE_ASSIGNMENTS: tuple[str, str] = tuple(
	f"(assignment left: (identifier) right: {value})" for value in (
		RUBY_MISREAD_RANGE.format("(identifier)", "(unary operand: (integer))"),
		"(range begin: (identifier) end: (binary left: (regex (string_content)) right: (integer)))"
	)
)

RUBY_RANGE_REGEXES: tuple[tuple[str, str], ...] = (
	(
		RUBY_MISREAD_RANGE.format("(identifier)", RUBY_RANGE_ASSIGNMENTS[0]),
		f"{RUBY_RANGE_REGEX.format('(identifier)')} {RUBY_RANGE_ASSIGNMENTS[1]}"
	),
	(RUBY_MISREAD_RANGE.format("(identifier)", "(identifier)"), RUBY_RANGE_REGEX.format("(identifier)") + " (identifier)")
)

# 値の後の空白の無い `<<` を，後続の全ての行を本文に取り込むヒアドキュメントの開始から，シフトの演算子へ訂正する
RUBY_SHIFT_OPERATORS: tuple[tuple[str, str], ...] = (
	(
		"(call method: (instance_variable) arguments: (argument_list (heredoc_beginning)))",
		" ".join(
			f"(binary left: {left} right: {right})" for left, right in (
				("(instance_variable)", "(identifier)"),
				("(instance_variable)", "(identifier)"),
				("(class_variable)", "(constant)"),
				("(class_variable)", "(unary operand: (identifier))"),
				("(global_variable)", "(string (string_content))"),
				("(self)", "(identifier)"),
				("(call receiver: (identifier) method: (identifier))", "(constant)"),
				("(element_reference object: (identifier) (integer))", "(identifier)"),
				("(string (string_content))", "(identifier)"),
				("(binary left: (string (string_content)) right: (identifier))", "(identifier)"),
				("(identifier)", "(string (string_content))"),
				("(constant)", "(instance_variable)"),
				("(scope_resolution scope: (constant) name: (constant))", "(global_variable)"),
				("(call receiver: (identifier) method: (identifier))", "(class_variable)"),
				("(identifier)", "(instance_variable)")
			)
		) + " (call method: (identifier) arguments: (argument_list (heredoc_beginning)))"
	),
	# 名前の全ての字を終端語に読む為，ローカル変数の後の `<<値` を演算と読むかは，束縛を知る製品が決める
	(
		"(binary left: (identifier) right: (identifier)) (assignment left: (identifier) right: (integer)) " +
		"(call method: (identifier) arguments: (argument_list (heredoc_beginning))) (heredoc_body (heredoc_content) (heredoc_end)) " +
		"(identifier) (assignment left: (identifier) right: (array)) " +
		"(call method: (identifier) arguments: (argument_list (heredoc_beginning)))",
		"(call method: (identifier) arguments: (argument_list (heredoc_beginning)))"
	)
)

# 名前と待機の式の両方が成立する `await /x/ / b` は，正規表現リテラルを待つ式と読む
JAVASCRIPT_AWAIT_REGEX: tuple[str, str] = (
	"(expression_statement (binary_expression left: (binary_expression left: (binary_expression left: (identifier) right: (identifier)) " +
	"right: (regex pattern: (regex_pattern))) right: (identifier)))",
	"(expression_statement (binary_expression left: (await_expression (regex pattern: (regex_pattern))) right: (identifier))) (comment)"
)

# `await (1, x)(y)` は，括弧の中のカンマ演算子の値の呼出を待つ式と読む
JAVASCRIPT_AWAIT_CALL: tuple[str, str] = (
	"(call_expression function: (call_expression function: (identifier) arguments: (arguments (number) (identifier))) " +
	"arguments: (arguments (identifier)))",
	"(await_expression (call_expression function: (parenthesized_expression (sequence_expression (number) (identifier))) " +
	"arguments: (arguments (identifier))))"
)

# `await` の後のテンプレート文字列のメンバーと，配列の要素の更新を待つ式への訂正
JAVASCRIPT_AWAIT_OPERANDS: tuple[tuple[str, str], ...] = (
	(
		"(member_expression object: (call_expression function: (identifier) arguments: (template_string (string_fragment))) " +
		"property: (property_identifier))",
		"(await_expression (member_expression object: (template_string (string_fragment)) property: (property_identifier)))"
	),
	(
		"(update_expression argument: (subscript_expression object: (subscript_expression object: (identifier) index: (identifier)) " +
		"index: (number)))",
		"(await_expression (update_expression argument: (subscript_expression object: (array (identifier)) index: (number))))"
	)
)

# 行を跨ぐ `await` の後の正規表現リテラルを待つ式への訂正
JAVASCRIPT_AWAIT_SPLIT: tuple[tuple[str, str], ...] = (
	JAVASCRIPT_AWAIT_REGEX,
	(
		"value: (binary_expression left: (binary_expression left: (identifier) right: (identifier)) (comment) right: (number))",
		"value: (binary_expression left: (binary_expression left: (await_expression (regex pattern: (regex_pattern))) right: (identifier)) " +
		"(comment) right: (number))"
	),
	(
		"value: (binary_expression left: (binary_expression left: (identifier) right: (identifier)) right: (identifier))))",
		"value: (await_expression (regex pattern: (regex_pattern))))) (expression_statement (identifier))"
	)
)

# 非空要素の斜線を無視した `body` の子は，`div` の中の `p` と `span`（終端は `body` の終了タグ）
HTML_NONVOID_BODY: tuple[tuple[str, str], ...] = (
	(
		"(document (element (start_tag (tag_name)) (element (self_closing_tag (tag_name))) " +
		"(element (start_tag (tag_name)) (text) (end_tag (tag_name))) " +
		"(element (self_closing_tag (tag_name))) (text) (end_tag (tag_name))))",
		"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) " +
		"(element (start_tag (tag_name)) (text) (end_tag (tag_name))) " +
		"(element (start_tag (tag_name)) (text))) (end_tag (tag_name))))"
	),
)

# 非空要素の `div`，`span` は閉じず，`span` の子の `svg` だけが明示的に閉じる木への訂正
HTML_NONVOID_INLINE: tuple[tuple[str, str], ...] = (
	(
		"(document (element (self_closing_tag (tag_name))) (element (self_closing_tag (tag_name) (attribute (attribute_name) (quoted_attribute_value (attribute_value))) (attribute (attribute_name) (quoted_attribute_value (attribute_value))))) (element (start_tag (tag_name)) (element (self_closing_tag (tag_name))) (end_tag (tag_name))))",
		"(document (element (start_tag (tag_name)) (element (start_tag (tag_name) (attribute (attribute_name) (quoted_attribute_value (attribute_value))) (attribute (attribute_name) (quoted_attribute_value (attribute_value)))) (element (start_tag (tag_name)) (element (self_closing_tag (tag_name))) (end_tag (tag_name))))))"
	),
)

# 引用符の無い属性値を持つ非空要素の開始タグも，値の区切を保って自己終了から開始タグへ訂正
HTML_NONVOID_UNQUOTED: tuple[tuple[str, str], ...] = (
	(
		"(document (element (self_closing_tag (tag_name) (attribute (attribute_name) (attribute_value)))))",
		"(document (element (start_tag (tag_name) (attribute (attribute_name) (attribute_value)))))"
	),
)

# 終了タグを省いた表の行グループ・行・セルと，段落だけを持つ `li`，`dd` を，次の兄弟の開始タグの前で閉じる木への訂正（HTML の Optional tags）
HTML_OPTIONAL_END_TAGS: tuple[tuple[str, str], ...] = (
	(
		"(element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text))) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text)))))))))) (end_tag (tag_name))) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text))))) (end_tag (tag_name))) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text) (element (start_tag (tag_name)) (text)) (element (start_tag (tag_name)) (text)))) (end_tag (tag_name)))",
		"(element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text)))) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text))) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text)))) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text)))) (end_tag (tag_name))) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text))) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text))) (end_tag (tag_name))) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text))) (element (start_tag (tag_name)) (text)) (element (start_tag (tag_name)) (text)) (end_tag (tag_name)))"
	),
)

# 文の先頭の `{` はブロックを開き，式の文はオブジェクトで始まらない（ECMA-262 14.5）
# オブジェクトを文の先頭に書いたコーパスは，同じオブジェクトを丸括弧の中へ置いた入力で，元の木の保存を照合する
# Rust の `async`，`gen` のブロックはブロックを伴う式でない為，式の文を `;` で終えないコーパスは，`;` を足した入力で照合する
CORRECTED_CORPUS_SOURCES: dict[tuple[str, str, str], tuple[tuple[str, str], ...]] = {
	("javascript", "expressions.txt", "Objects"): (
		("{ a: \"b\" };", "({ a: \"b\" });"),
		("{ c: \"d\", \"e\": f, 1: 2 };", "({ c: \"d\", \"e\": f, 1: 2 });"),
		("{\n  g: h\n}", "({\n  g: h\n});"),
		("{\n  [methodName]() {\n  }\n}", "({\n  [methodName]() {\n  }\n});")
	),
	("javascript", "expressions.txt", "Objects with method definitions"):
	(("{\n  foo: true,", "({\n  foo: true,"), ("get() { return 1; }\n};", "get() { return 1; }\n});")),
	("javascript", "expressions.txt", "Objects with reserved words for keys"):
	(("{\n  finally() {},", "({\n  finally() {},"), ("await: true,\n};", "await: true,\n});")),
	("javascript", "expressions.txt", "Async Functions and Methods"):
	(("\n{\n  async bar() {\n  }\n}\n", "\n({\n  async bar() {\n  }\n});\n"),),
	("javascript", "literals.txt", "Unicode identifiers"): (("= 1\n{ 県: '大阪府', '': '' }", "= 1;\n({ 県: '大阪府', '': '' })"),),
	("javascript", "statements.txt", "Comments"): (
		("{\n\n  // This is a property", "({\n\n  // This is a property"),
		("aMethod: function() {}\n};", "aMethod: function() {}\n});")
	),
	**{
		(grammar, "expressions.txt", "Objects with reserved words as keys"): (
			("{\n  public: true,", "({\n  public: true,"),
			("readonly: true\n};", "readonly: true\n});"),
			("{\n  readonly: 1,", "({\n  readonly: 1,"),
			("static: 1\n};", "static: 1\n});")
		) for grammar in ("tsx", "typescript")
	},
	("rust", "async.txt", "Async Block"):
	(("async {}", "async {};"), ("async { let x = 10; }", "async { let x = 10; };"), ("async move {}", "async move {};")),
	("rust", "async.txt", "Gen Block"): (
		("gen {}", "gen {};"),
		("gen { let x = 10; }", "gen { let x = 10; };"),
		("gen { yield (); }", "gen { yield (); };"),
		("gen move {}", "gen move {};")
	)
}

# Kotlin の誤読の訂正の宣言に使う部分の木
KOTLIN_NAME: str = "(simple_identifier)"
KOTLIN_MEMBER: str = f"(navigation_expression {KOTLIN_NAME} (navigation_suffix {KOTLIN_NAME}))"

KOTLIN_NULLABLE_REFERENCES: str = (
	" ".join(f"(callable_reference (type_identifier) {marks} {KOTLIN_NAME})" for marks in ("(quest)", "(quest) (quest)"))
) # 省略出来る型の受手への参照の並び

KOTLIN_NULLABLE_ARGUMENTS: str = " ".join(["(type_projection (nullable_type (user_type (type_identifier)) (quest)))"] * 2) # 省略出来る型の実引数の並び
KOTLIN_CAST: str = f"(as_expression {KOTLIN_NAME} (user_type (type_identifier)))"
KOTLIN_TYPE_ARGUMENTS: str = "(type_arguments (type_projection (user_type (type_identifier))))"

SWIFT_PACK_MEMBER: tuple[tuple[str, str], ...] = (
	(
		"(tuple_type element: (tuple_type_item name: (type_parameter_pack (user_type (type_identifier)))))) constrained_type: (simple_identifier)",
		"(bracket_qualified_type (tuple_type element: (tuple_type_item name: (type_parameter_pack (user_type (type_identifier))))) "
		"(type_identifier)))"
	),
)

ALLOWED_CORPUS_REPLACEMENTS: dict[tuple[str, str, str], tuple[tuple[str, str], ...]] = {
	("cpp", "reflection.txt", "Annotations"): (C_REPEATED_ATTRIBUTES["annotation"],),
	# `nint`，`nuint` は予約語でなく，型の位置でも名前として読む（C# 言語仕様 6.4.4，8.3.1）
	("c-sharp", "type-fields.txt", "Class field declarations"): (
		(
			"(field_declaration (variable_declaration type: (predefined_type) (variable_declarator name: (identifier)))) " +
			"(field_declaration (variable_declaration type: (predefined_type) (variable_declarator name: (identifier)))) " +
			"(field_declaration (modifier) (modifier)",
			"(field_declaration (variable_declaration type: (identifier) (variable_declarator name: (identifier)))) " +
			"(field_declaration (variable_declaration type: (identifier) (variable_declarator name: (identifier)))) " +
			"(field_declaration (modifier) (modifier)"
		),
	),
	# `consume a + b { 1 } { 2 }` の初めの `{` は，本体でなく右辺の `b` の後置クロージャーである（swiftc の構文木で確かめた）
	# `as` の右の `[T].Type` は型全体のメンバーで，変換の結果のメンバーでない（swiftc の構文木で確認）
	("swift", "types.txt", "Metatypes"): (
		(
			"(navigation_expression target: (as_expression expr: (simple_identifier) (as_operator) name: (array_type name: (user_type "
			"(type_identifier)))) suffix: (navigation_suffix suffix: (simple_identifier)))",
			"(as_expression expr: (simple_identifier) (as_operator) name: (bracket_qualified_type (array_type name: (user_type (type_identifier))) "
			"(type_identifier)))"
		),
	),
	# 括弧で囲む型のメンバーは，制約の左辺でも他の型の位置と同じく型の側が持つ
	("swift", "functions.txt", "Parameter pack in type constraints"): SWIFT_PACK_MEMBER * 2,
	# `as` の左辺が名前でないパターンは，型変換の式を照合する（The Swift Programming Language, Expression Pattern）
	("swift", "statements.txt", "Values and ranges in `if case`"): (
		(
			"condition: (pattern (nil_literal)) name: (optional_type wrapped: (user_type (type_identifier)))",
			"condition: (as_expression expr: (nil_literal) (as_operator) name: (optional_type wrapped: (user_type (type_identifier))))"
		),
	),
	("swift", "statements.txt", "Consume binary operand in a condition followed by two blocks"): (
		(
			"(call_expression (if_statement condition: (additive_expression lhs: (consume_expression expr: " +
			"(simple_identifier)) rhs: (simple_identifier)) (statements (integer_literal))) (call_suffix (lambda_literal " +
			"(statements (integer_literal)))))",
			"(if_statement condition: (additive_expression lhs: (consume_expression expr: (simple_identifier)) rhs: " +
			"(call_expression (simple_identifier) (call_suffix (lambda_literal (statements (integer_literal)))))) " +
			"(statements (integer_literal)))"
		),
	),
	# `<-chan int(c)` は，受信専用のチャネルへの変換でなく，`chan int` への変換の受信である（Go 言語仕様「Conversions」）
	("go", "expressions.txt", "Type conversion expressions"): (
		(
			"(expression_list (type_conversion_expression type: (channel_type value: (type_identifier)) operand: (identifier)))",
			"(expression_list (unary_expression operand: (type_conversion_expression type: (channel_type value: (type_identifier)) " +
			"operand: (identifier))))"
		),
	),
	# 乗算は加算より強く結び付く
	("scss", "declarations.txt", "Binary arithmetic operators"): (
		(
			"(binary_expression (binary_expression (integer_value (unit)) (parenthesized_value (binary_expression (integer_value) " +
			"(integer_value)))) (parenthesized_value (binary_expression (parenthesized_value (binary_expression (integer_value (unit)) " +
			"(integer_value (unit)))) (parenthesized_value (binary_expression (integer_value) (integer_value))))))",
			"(binary_expression (integer_value (unit)) (binary_expression (parenthesized_value (binary_expression (integer_value) " +
			"(integer_value))) (parenthesized_value (binary_expression (parenthesized_value (binary_expression (integer_value (unit)) " +
			"(integer_value (unit)))) (parenthesized_value (binary_expression (integer_value) (integer_value)))))))"
		),
	),
	("scss", "declarations.txt", "Mixins with interpolations and content"): (SCSS_CONTENT_STATEMENT,),
	("scss", "statements.txt", "Supports statements"): (SCSS_SELECTOR_NAME,),
	# 値を渡すアクセサーを，値を返すゲッターと分けて読む
	("swift", "classes.txt", "Read and yielding accessors"):
	(("(computed_property (computed_getter (getter_specifier)", "(computed_property (computed_read (getter_specifier)"),) * 2,
	# 元の文法も拒む入力の，エラーの範囲の中の回復だけの違い
	("swift", "classes.txt", "Reject an associated type at file scope"): (("(ERROR)", "(ERROR (UNEXPECTED 'A'))"),),
	("swift", "classes.txt", "Reject an associated type in a struct"):
	(("(ERROR (ERROR) ", "(ERROR (type_identifier) (ERROR (UNEXPECTED 'A')) "),),
	("swift", "classes.txt", "Reject an associated type in an enum"): (("(ERROR)", "(ERROR (UNEXPECTED 'A'))"),),
	("swift", "types.txt", "Reject assignment in a type alias same-type requirement"):
	(("(type_identifier) (type_identifier))))", "(type_identifier) (type_identifier)) (UNEXPECTED 'I')))"),),
	("swift", "functions.txt", "Function without a parameter list"): (
		(
			"(function_declaration name: (simple_identifier) (ERROR) body: ",
			"(ERROR name: (simple_identifier)) (function_declaration name: (simple_identifier) body: "
		),
	),
	("swift", "literals.txt", "Raw strings are found again after a broken interpolation"): (
		(
			"(ERROR (raw_string_literal text: (raw_str_end_part))) (assignment target: (directly_assignable_expression (simple_identifier))",
			"(ERROR) (assignment target: (directly_assignable_expression (raw_string_literal text: (raw_str_end_part))) (ERROR (UNEXPECTED ' '))"
		),
	),
	("swift", "statements.txt", "Function type on the line after an attribute"): (SWIFT_CLOSURE_ATTRIBUTE_LINES[1],),
	("swift", "statements.txt", "For await in await"): (SWIFT_AWAIT_COLLECTION,),
	("swift", "statements.txt", "For unsafe in unsafe collection"): (SWIFT_UNSAFE_COLLECTION,),
	("swift", "expressions.txt", "Unsafe before a brace"): (SWIFT_UNSAFE_COLLECTION,),
	("swift", "statements.txt", "For-in over try on an operand with no call"): (SWIFT_TRY_AWAIT,),
	("swift", "expressions.txt", "Prefix operator at the start of a line starts a statement"): (
		(
			"(simple_identifier) (fully_open_range) (call_expression (simple_identifier) (call_suffix (value_arguments))))",
			"(range_expression start: (simple_identifier) end: (call_expression (simple_identifier) (call_suffix (value_arguments)))))"
		),
	),
	# `yield` は，同じ行に被演算子が続かない時は名前である
	("swift", "statements.txt", "Compiler directives after statements with an optional operand"): (
		(
			"(directive) (control_transfer_statement) (directive (simple_identifier))",
			"(directive) (simple_identifier) (directive (simple_identifier))"
		),
	),
	("swift", "statements.txt", "Operands that start with a hash on the line after a statement keyword"): (
		(
			"(control_transfer_statement result: (macro_invocation (simple_identifier) (call_suffix (value_arguments))))",
			"(simple_identifier) (macro_invocation (simple_identifier) (call_suffix (value_arguments)))"
		),
	),
	# `defer` の本体を，後置クロージャーでなく文の本体として読む
	("swift", "expressions.txt", "Unsafe expression in a defer body"): (
		(
			"(call_expression (simple_identifier) (call_suffix (lambda_literal (statements (unsafe_expression expr: (call_expression (simple_identifier) (call_suffix (value_arguments (value_argument value: (simple_identifier))))))))))",
			"(defer_statement (statements (unsafe_expression expr: (call_expression (simple_identifier) (call_suffix (value_arguments (value_argument value: (simple_identifier))))))))"
		),
	),
	# 前置の演算子は `consume` の被演算子を始めない為，エラーの範囲の中では後続の名前と波括弧だけの呼出として読む
	("swift", "statements.txt", "Consume operand cannot start with a prefix operator"): (
		(
			"(consume_expression expr: (call_expression (prefix_expression operation: (bang) target: (simple_identifier)) (call_suffix (lambda_literal))))",
			"(prefix_expression operation: (custom_operator) target: (constructor_expression constructed_type: (user_type (type_identifier)) (constructor_suffix (lambda_literal))))"
		),
	),
	("swift", "statements.txt", "Directive around an attribute on an import"): (SWIFT_ATTRIBUTE_CONDITIONS["import_declaration"],),
	("swift", "statements.txt", "Directive branches between an attribute and its declaration"):
	(SWIFT_ATTRIBUTE_CONDITIONS["function_declaration"],),
	("swift", "statements.txt", "Directives around attributes of local and switch declarations"): (
		(
			"(directive (simple_identifier)) (function_declaration (attribute ",
			"(function_declaration (directive (simple_identifier)) (attribute "
		),
	),
	("swift", "statements.txt", "Directives around attributes of type members"): (
		(
			"(directive (integer_literal) (integer_literal)) (function_declaration (modifiers (attribute ",
			"(function_declaration (modifiers (directive (integer_literal) (integer_literal)) (attribute "
		),
		SWIFT_ATTRIBUTE_CONDITIONS["enum_entry"],
		SWIFT_ATTRIBUTE_CONDITIONS["protocol_function_declaration"]
	),
	("swift", "classes.txt", "Attributes on computed property declarations"): (
		(
			"(computed_getter (attribute (user_type (type_identifier)) (simple_identifier))",
			"(computed_getter (modifiers (attribute (user_type (type_identifier)) (simple_identifier)))"
		),
	),
	("swift", "statements.txt", "Directives around accessor attributes"): (
		*(
			(f"(computed_{kind} {SWIFT_ACCESSOR_DIRECTIVES}", f"(computed_{kind} (modifiers {SWIFT_ACCESSOR_DIRECTIVES})") for kind in
			("getter", "setter")
		),
		(
			"(directive (simple_identifier)) (didset_clause (modifiers (attribute ",
			"(didset_clause (modifiers (directive (simple_identifier)) (attribute "
		)
	),
	# マクロの呼出と其の属性・修飾子は，１つの宣言である
	("swift", "macros.txt", "Attribute before a freestanding macro"): (
		(f"(source_file {SWIFT_MACRO_ATTRIBUTE}", f"(source_file (macro_declaration {SWIFT_MACRO_ATTRIBUTE}"),
		("(call_suffix (value_arguments))))))))", "(call_suffix (value_arguments)))))))))")
	),
	("swift", "macros.txt", "Freestanding macros and diagnostics among type members"): (
		(
			"(modifiers (visibility_modifier)) (macro_invocation (simple_identifier))",
			"(macro_declaration (modifiers (visibility_modifier)) (macro_invocation (simple_identifier)))"
		),
		(SWIFT_MACRO_ATTRIBUTE, "(macro_declaration " + SWIFT_MACRO_ATTRIBUTE),
		("(lambda_literal (statements (simple_identifier)))))", "(lambda_literal (statements (simple_identifier))))))")
	),
	# `case (1, 1)` は，定数式でないタプルの式の定数パターンでなく，位置パターンである (C# 言語仕様 11.2.5)
	("c-sharp", "statements.txt", "Switch statements"): (CSHARP_TUPLE_PATTERN,),
	# `#region` と `#endregion` の行の残りは，`//` で始まる物もコメントでなく本文である（C# 言語仕様 6.5.6）
	("c-sharp", "preprocessor.txt", "Region text starting a delimited comment"): (CSHARP_ENDREGION_TEXT,),
	("c-sharp", "preprocessor.txt", "A block comment opener is text on a directive line"):
	(CSHARP_ENDREGION_TEXT, ("(preproc_region (comment))", "(preproc_region content: (preproc_arg))")),
	# 上位型の委譲の式の後の `{` は，末尾のラムダでなくクラスの本体である
	("kotlin", "jetbrains/ByClauses.txt", "JetBrains PSI: ByClauses"): (
		(
			"(call_expression (integer_literal) (call_suffix (annotated_lambda (lambda_literal (statements (infix_expression " +
			"(simple_identifier) (simple_identifier) (lambda_literal))))))))))))",
			"(integer_literal))))) (class_body (companion_object (class_body))))"
		),
	),
	# 修飾子とアノテーション・宣言の間の改行は，修飾子を前の文の名前にしない（Kotlin の文法の `modifiers`）
	("kotlin", "jetbrains/annotation/options/java.txt", "JetBrains PSI: annotation/options/java"): (
		*[
			(
				"(simple_identifier) (class_declaration (modifiers (annotation ",
				"(class_declaration (modifiers (class_modifier) (annotation "
			)
		] * 2,
	),
	("kotlin", "jetbrains/contextParametersAndAnnotations.txt", "JetBrains PSI: contextParametersAndAnnotations"): tuple(
		(
			f"(simple_identifier) ({kind} (modifiers (context_receiver ",
			f"({kind} (modifiers (visibility_modifier) (context_receiver "
		) for kind in ("function_declaration", "property_declaration")
	),
	# 修飾子の後の行末コメントは，続く `constructor` を同じ宣言と読む間に，修飾子の並びの中に置く
	**{
		("kotlin", "primary_constructor_trivia.txt", "Primary constructor / " + title):
		(("(platform_modifier)) (line_comment)", "(platform_modifier) (line_comment))"),) for title in
		("minimal-reproductions-5-between_line_comment", "minimal-reproductions-17-between_line_and_block", "trivia-7-2")
	},
	# 処理系も拒否する，型仮引数を持つオブジェクト式の，エラーの後の名前の並びの纏まりだけが異なる
	(
		"kotlin",
		"jetbrains/recovery/objects/expressions/Everything.txt",
		"JetBrains PSI: recovery/objects/expressions/Everything\n:error"
	): (
		(
			"(ERROR (type_arguments (type_projection (user_type (type_identifier))) (type_projection (user_type " +
			"(type_identifier))))) (simple_identifier) (infix_expression (infix_expression (infix_expression " +
			"(simple_identifier) (ERROR) (simple_identifier) (ERROR) (simple_identifier)) (ERROR) (simple_identifier) (ERROR) " +
			"(simple_identifier)) (ERROR) (simple_identifier) (lambda_literal (statements (function_declaration " +
			"(simple_identifier) (function_value_parameters) (function_body))))))",
			"(type_arguments (type_projection (user_type (type_identifier))) (type_projection (user_type (type_identifier)))) " +
			"(ERROR) (value_argument (simple_identifier)) (ERROR (simple_identifier)) (value_argument (infix_expression " +
			"(simple_identifier) (ERROR) (simple_identifier) (ERROR) (simple_identifier))) (value_argument (call_expression " +
			"(simple_identifier) (call_suffix (annotated_lambda (lambda_literal (statements (function_declaration " +
			"(simple_identifier) (function_value_parameters) (function_body)))))))))"
		),
	),
	# ラベルの後の宣言を読む文法でも読めない，実引数の中の関数の宣言は，エラーの中の名前の種類だけが異なる
	(
		"kotlin",
		"jetbrains/annotation/values/arraysWithNonConstantValue.txt",
		"JetBrains PSI: annotation/values/arraysWithNonConstantValue\n:error"
	): (("(anonymous_function (ERROR (type_identifier)) ", f"(anonymous_function (ERROR {KOTLIN_NAME}) "),),
	# 型の実引数を持つ名前の後の `::` は，比較の右の参照でなく，其の名前の参照である
	# `?::` の前の型の実引数も同じく読み，其の関数の残りをエラーにしない
	("kotlin", "jetbrains/greatSyntacticShift/nullableTypes.txt", "JetBrains PSI: greatSyntacticShift/nullableTypes\n:error"): (
		(
			"(callable_reference (type_identifier) (quest) (ERROR (quest)) (quest) (simple_identifier))",
			"(callable_reference (type_identifier) (quest) (quest) (simple_identifier)) " +
			"(callable_reference (type_identifier) (quest) (quest) (simple_identifier))"
		),
	),
	# `?` と `::` の間の空白と，２つの `?` の間の空白は，参照の読みを変えない
	("kotlin", "jetbrains/DoubleColonWhitespaces.txt", "JetBrains PSI: DoubleColonWhitespaces\n:error"): (
		(
			"(callable_reference (type_identifier) (quest) (ERROR (quest)) (simple_identifier))",
			"(callable_reference (type_identifier) (quest) (quest) (simple_identifier))"
		),
		(
			"(statements (simple_identifier) (ERROR (quest)) (callable_reference (simple_identifier)))",
			"(statements (callable_reference (type_identifier) (quest) (simple_identifier)))"
		)
	),
	("kotlin", "jetbrains/DoubleColon.txt", "JetBrains PSI: DoubleColon\n:error"): (
		*(
			(
				f"(comparison_expression (comparison_expression {operand} {argument}) (callable_reference {KOTLIN_NAME}))",
				f"(navigation_expression {operand} (navigation_suffix (type_arguments (type_projection (user_type {name}))) {KOTLIN_NAME}))"
			) for operand, argument, name in (
				(KOTLIN_NAME, KOTLIN_NAME, "(type_identifier)"),
				(KOTLIN_MEMBER, KOTLIN_NAME, "(type_identifier)"),
				(KOTLIN_MEMBER, KOTLIN_MEMBER, "(type_identifier) (type_identifier)")
			)
		),
		(
			f"(ERROR {KOTLIN_NAME} (function_value_parameters) (statements {KOTLIN_NULLABLE_REFERENCES} " +
			f"(ERROR (directly_assignable_expression {KOTLIN_NAME} (navigation_suffix (type_arguments " +
			f"(type_projection (user_type (type_identifier)))) (ERROR (quest)) {KOTLIN_NAME}) (ERROR) (navigation_suffix (type_arguments " +
			f"{KOTLIN_NULLABLE_ARGUMENTS}) (ERROR (quest)) {KOTLIN_NAME})))",
			f"(function_declaration {KOTLIN_NAME} (function_value_parameters) (function_body (statements {KOTLIN_NULLABLE_REFERENCES} " +
			f"(navigation_expression {KOTLIN_NAME} (navigation_suffix (type_arguments (type_projection (user_type (type_identifier)))) " +
			f"(quest) {KOTLIN_NAME})) (navigation_expression {KOTLIN_NAME} (navigation_suffix (type_arguments {KOTLIN_NULLABLE_ARGUMENTS}) " +
			f"(quest) {KOTLIN_NAME})))))"
		),
		("(simple_identifier" + ")" * 13, "(simple_identifier" + ")" * 11)
	),
	# 括弧で囲んだ関数の型の後の `?::` は，処理系と同じく読まない
	# エラーの前後の `?` と名前の纏まりだけが異なる
	("kotlin", "expressions.txt", "Function type is not a callable reference receiver\n:error"): (
		("(elvis_expression ", "(navigation_expression "),
		("))) (ERROR) (simple_identifier)", "))) (navigation_suffix (quest) (simple_identifier))")
	),
	# `async`，`gen` のブロックの後の `;` は，別の空文でなく，式の文の終わりである
	("rust", "async.txt", "Async Block"): (*[(" (empty_statement)", "")] * 3,),
	("rust", "async.txt", "Gen Block"): (*[(" (empty_statement)", "")] * 4,),
	# ラムダの次の行の `{` は，前の行のラムダを呼び出す末尾のラムダでなく，次の文のラムダである
	("kotlin", "jetbrains/FunctionLiterals.txt", "JetBrains PSI: FunctionLiterals"): (
		(
			"(call_expression " * 7 + "(lambda_literal) (call_suffix (annotated_lambda (lambda_literal ",
			"(lambda_literal) (lambda_literal "
		),
		*[(")))))) (call_suffix (annotated_lambda (lambda_literal ", "))) (lambda_literal ")] * 6,
		("))))))) (line_comment)", ")))) (line_comment)")
	),
	# 型変換の型の後の `.` は，型変換の結果のメンバーの参照でなく，型の修飾である
	**{
		("kotlin", "types.txt", title): (
			(
				"(navigation_expression " * depth + KOTLIN_CAST + f" (navigation_suffix {KOTLIN_NAME}))" * depth,
				f"(as_expression {KOTLIN_NAME} (user_type (type_identifier){' (type_identifier)' * depth}))"
			),
		) for title, depth in (("Nested types", 1), ("Deeply nested types", 3))
	},
	# `*` は属性・添字・呼出の対象の名前でなく，被演算子の全体へ結び付く (Python 言語リファレンス 6.15)
	("python", "literals.txt", "Lists"): (
		(
			"(list (attribute object: (list_splat (identifier)) attribute: (identifier)))",
			"(list (list_splat (attribute object: (identifier) attribute: (identifier))))"
		),
		(
			"(list (attribute object: (subscript value: (list_splat (identifier)) subscript: (identifier)) attribute: (identifier)))",
			"(list (list_splat (attribute object: (subscript value: (identifier) subscript: (identifier)) attribute: (identifier))))"
		),
		(
			"(list (call function: (list_splat (identifier)) arguments: (argument_list)))",
			"(list (list_splat (call function: (identifier) arguments: (argument_list))))"
		)
	)
}

# コメントに密着する加減算を，値の並びでなく二項式と読む
SCSS_COMMENT_OPERANDS: tuple[tuple[str, str], ...] = tuple(
	tuple(
		" ".join(f"(declaration (property_name) {value})" for value in values) for values in (
			[operands for operands, _ in declarations],
			[f"(binary_expression {operands})" if is_binary else operands for operands, is_binary in declarations]
		)
	) for declarations in (
		(
			("(integer_value (unit)) (comment) (comment) (integer_value (unit))", True),
			*[("(integer_value (unit)) (comment) (integer_value (unit))", True)] * 2,
			("(integer_value (unit)) (comment) (integer_value (unit))", False),
			*[("(integer_value (unit)) (comment) (comment) (integer_value (unit))", True)] * 2
		),
		(
			("(integer_value (unit)) (comment) (integer_value (unit))", True),
			("(variable) (comment) (integer_value (unit))", True),
			*[("(integer_value (unit)) (comment) (integer_value (unit))", True)] * 2
		)
	)
)

# 引用符の無い `url` の中身を，対の無い引用符で分けずに１つの語と読む
SCSS_URL_QUOTES: tuple[tuple[str, str], ...] = (("(arguments (plain_value) (plain_value))", "(arguments (plain_value))"),) * 2

# 被演算子の間の `and` を，並びの語でなく論理演算と読む
SCSS_WORD_OPERATOR: tuple[tuple[str, str], ...] = (
	("(variable) (plain_value) (variable)", "(binary_expression (variable) (variable))"),
)

# `#define`，`#undef` の記号の後の `//` を，記号の続きでなくコメントと読む
CSHARP_DIRECTIVE_SYMBOL_COMMENTS: tuple[tuple[str, str], ...] = (
	(
		"(preproc_define (preproc_arg)) (preproc_define (preproc_arg)) (preproc_define (preproc_arg)) (preproc_undef (preproc_arg))",
		"(preproc_define (preproc_arg) (comment)) (preproc_define (preproc_arg) (comment)) (preproc_define (preproc_arg)) " +
		"(preproc_undef (preproc_arg) (comment))"
	),
)

# 開始タグ `<?php` は直後に空白・改行又は入力の終わりを要する（PHP マニュアルの「PHP タグ」）
# 直後にコメントの在るタグは，製品が入力のエラーとする形（タグの中のコメント）に読む
PHP_ATTACHED_COMMENT: tuple[tuple[str, str], ...] = ("(php_tag) (comment)", "(php_tag (comment))"),
PHP_ATTACHED_COMMENT_AFTER_TEXT: tuple[tuple[str, str], ...] = ("(text) (php_tag)) (comment)", "(text) (php_tag (comment)))"),
# 直後に語の在るタグは，空白の欠落，又はエラー領域と読む
PHP_CREATION: str = " (expression_statement (object_creation_expression "

PHP_ATTACHED_WORD: tuple[tuple[str, str], ...] = (
	(f"(php_tag){PHP_CREATION}", f"(php_tag (MISSING _php_tag_end)){PHP_CREATION}"),
)

PHP_ATTACHED_WORD_AFTER_LINES: tuple[tuple[str, str], ...] = (
	(f"(text_interpolation (php_end_tag) (php_tag)){PHP_CREATION}", f"(ERROR (php_end_tag)){PHP_CREATION}"),
)

PHP_ATTACHED_WORD_AFTER_TEXT: tuple[tuple[str, str], ...] = (
	(f"(text_interpolation (php_end_tag) (text) (php_tag)){PHP_CREATION}", f"(ERROR (php_end_tag) (text)){PHP_CREATION}"),
)

# 終了タグの後の `//` は，コメントでなく地の文である
PHP_SLASH_TEXT: tuple[tuple[str, str], ...] = ("(php_end_tag)) (comment)", "(php_end_tag) (text))"),

# 終了タグの後の `?>` は，終了タグでなく地の文である
PHP_END_TAG_TEXT: tuple[tuple[str, str], ...] = (
	(
		"(text_interpolation (php_end_tag) (text_interpolation (php_end_tag) (php_tag)) (text))",
		"(text_interpolation (php_end_tag) (text) (php_tag)) " +
		"(expression_statement (function_call_expression function: (name) arguments: (arguments))) (text_interpolation (php_end_tag) (text))"
	),
)

# 終端直前のコメントに見える各行も本文である
# ２行の末尾は１行の末尾を含む為，長い方を先に照合する
PHP_HEREDOC_TAILS: tuple[tuple[str, str], ...] = tuple(
	(")" + " (comment)" * count + " end_tag: (heredoc_end)", " (string_content)" * count + ") end_tag: (heredoc_end)") for count in
	(2, 1, 1)
)

# `print`・`yield`・`yield from` は `and`・`or`・`xor` より強く結合する（PHP の構文規則の優先順位）
PHP_VARIABLE: str = "(variable_name (name))"
PHP_WORD_OPERANDS: str = f"(binary_expression left: {PHP_VARIABLE} right: {PHP_VARIABLE})"

PHP_WORD_OPERATORS: tuple[tuple[str, str], ...] = tuple(
	(
		"(parenthesized_expression " + frame.replace("@", PHP_WORD_OPERANDS) + ")",
		"(parenthesized_expression (binary_expression left: " + frame.replace("@", PHP_VARIABLE) + f" right: {PHP_VARIABLE}))"
	) for frame in (
		"(print_intrinsic @)",
		"(yield_expression (array_element_initializer @))",
		f"(yield_expression (array_element_initializer {PHP_VARIABLE} @))",
		"(yield_expression @)"
	)
)

# 括弧の無い値では，代入の全体が `and` の左の項に為る
PHP_WORD_OPERATOR_VALUES: tuple[tuple[str, str], ...] = tuple(
	(
		f"(assignment_expression left: {PHP_VARIABLE} right: " + frame.replace("@", PHP_WORD_OPERANDS) + ")",
		f"(binary_expression left: (assignment_expression left: {PHP_VARIABLE} right: " + frame.replace("@", PHP_VARIABLE) +
		f") right: {PHP_VARIABLE})"
	) for frame in ("(print_intrinsic @)", "(yield_expression (array_element_initializer @))")
)

# `return` と `break` の後の改行を含むコメントは，後の `;` を次の空文とせず，其の `;` が文を終える（ECMA-262 12.10.1 と 14.9 と 14.10）
# 自動で `;` を補うのは，改行の後のトークンが，改行を許さない式又はラベルの最初のトークンに為る時だけである
JAVASCRIPT_RETURN_COMMENT: tuple[str, str] = "(return_statement) (comment) (empty_statement)", "(return_statement (comment))"
JAVASCRIPT_BREAK_COMMENT: tuple[str, str] = "(break_statement) (comment) (empty_statement)", "(break_statement (comment))"

# エクスポートと初期値の無い宣言も，改行を含むコメントの後の `;` で終える（ECMA-262 12.10.1）
JAVASCRIPT_EXPORT_COMMENT: tuple[str, str] = (
	"(export_statement (export_clause (export_specifier name: (identifier)))) (comment) (empty_statement)",
	"(export_statement (export_clause (export_specifier name: (identifier))) (comment))"
)

JAVASCRIPT_DECLARATION_COMMENT: tuple[str, str] = (
	"(lexical_declaration (variable_declarator name: (identifier))) (comment) (empty_statement)",
	"(lexical_declaration (variable_declarator name: (identifier)) (comment))"
)

# ブロックを本体とするアロー関数の後の改行は宣言を終え，次の行の配列・テンプレート・関数の括弧を後の文と読む (ECMA-262 12.10, 15.3)
JAVASCRIPT_EMPTY_ARROW: str = "(arrow_function parameters: (formal_parameters) body: (statement_block))"
JAVASCRIPT_EMPTY_FUNCTION: str = "(function_expression parameters: (formal_parameters) body: (statement_block))"

JAVASCRIPT_VALUE_ARROW: str = (
	"(arrow_function parameters: (formal_parameters) body: (statement_block (return_statement (number))))"
)

JAVASCRIPT_NAME_ARROW: str = "(arguments (arrow_function parameter: (identifier) body: (identifier)))"

JAVASCRIPT_ARROW_LINE_BREAKS: tuple[tuple[str, str], ...] = (
	(
		f"(call_expression function: (member_expression object: (subscript_expression object: {JAVASCRIPT_VALUE_ARROW} " +
		f"index: (sequence_expression (number) (number))) property: (property_identifier)) arguments: {JAVASCRIPT_NAME_ARROW})))",
		f"{JAVASCRIPT_VALUE_ARROW})) (expression_statement (call_expression function: (member_expression " +
		f"object: (array (number) (number)) property: (property_identifier)) arguments: {JAVASCRIPT_NAME_ARROW}))"
	),
	(
		f"(member_expression object: (call_expression function: {JAVASCRIPT_EMPTY_ARROW} " +
		"arguments: (template_string (string_fragment))) property: (property_identifier))))",
		f"{JAVASCRIPT_EMPTY_ARROW})) (expression_statement (member_expression " +
		"object: (template_string (string_fragment)) property: (property_identifier)))"
	),
	(
		f"(call_expression function: (call_expression function: {JAVASCRIPT_EMPTY_ARROW} " +
		f"arguments: (arguments {JAVASCRIPT_EMPTY_FUNCTION})) arguments: (arguments))))",
		f"{JAVASCRIPT_EMPTY_ARROW})) (expression_statement (call_expression " +
		f"function: (parenthesized_expression {JAVASCRIPT_EMPTY_FUNCTION}) arguments: (arguments)))"
	)
)

# 既定の値として公開する名前の無い関数は宣言で，次の行の括弧を後の文と読む (ECMA-262 16.2.3)
JAVASCRIPT_EXPORTED_FUNCTION: str = (
	"(function_expression parameters: (formal_parameters (identifier)) body: (statement_block (return_statement (identifier))))"
)

JAVASCRIPT_EXPORT_LINE_BREAK: tuple[str, str] = (
	f"(call_expression function: (member_expression object: (call_expression function: {JAVASCRIPT_EXPORTED_FUNCTION} " +
	"arguments: (arguments (identifier))) property: (property_identifier)) arguments: (arguments))",
	f"{JAVASCRIPT_EXPORTED_FUNCTION}) (expression_statement (call_expression function: (member_expression " +
	"object: (parenthesized_expression (identifier)) property: (property_identifier)) arguments: (arguments))"
)

# `return` の後の改行は文を終え，次の行を後の文と読む (ECMA-262 14.10)
JAVASCRIPT_NUMBER_GROUP: str = "(parenthesized_expression (binary_expression left: (number) right: (number)))"

JAVASCRIPT_RETURN_LINE_BREAK: tuple[str, str] = (
	f"(return_statement {JAVASCRIPT_NUMBER_GROUP})",
	f"(return_statement) (expression_statement {JAVASCRIPT_NUMBER_GROUP})"
)

# `async` の後の改行は `async` と言う名前のフィールドを終え，次の行を後のメソッドと読む (ECMA-262 15.8)
JAVASCRIPT_FIELD_LINE_BREAKS: tuple[tuple[str, str], ...] = tuple(
	(
		f"{before}member: (method_definition",
		f"{before}member: (field_definition property: (property_identifier)) member: (method_definition"
	) for before in ("(class_body ", "(statement_block (return_statement (false)))) ")
)

# `export` の後の改行は公開の並びへ続く (ECMA-262 16.2.3)
TYPESCRIPT_EXPORT_LINE_BREAK: tuple[str, str] = (
	"(expression_statement (identifier)) (statement_block (expression_statement (identifier))) (empty_statement)",
	"(export_statement (export_clause (export_specifier name: (identifier))))"
)

# 型引数の閉じの後の改行は型引数だけの式を終え，次の行を後の文と読む（TypeScript 4.7 のインスタンス化式）
TYPESCRIPT_LINE_CALL: str = "(call_expression function: (identifier) arguments: (arguments))"

TYPESCRIPT_INSTANTIATION_LINE_BREAK: tuple[tuple[str, str], ...] = (
	(
		f"right: (binary_expression left: {TYPESCRIPT_PAIR} right: {TYPESCRIPT_LINE_CALL})))",
		f"right: {TYPESCRIPT_APPLIED_NAME})) (expression_statement {TYPESCRIPT_LINE_CALL})"
	),
	(
		f"right: (binary_expression left: {TYPESCRIPT_PAIR} right: (assignment_expression left: " +
		"(subscript_expression object: (identifier) index: (identifier)) right: (identifier)))))",
		f"right: {TYPESCRIPT_APPLIED_NAME})) " +
		"(lexical_declaration (variable_declarator name: (array_pattern (identifier)) value: (identifier)))"
	)
)

# アノテーションの後のラベルに続く `while` を，名前とラムダを持つ呼出でなく繰返の文と読む（Kotlin の文法の `statement` と `loopStatement`）
KOTLIN_NUMBER_CALL: str = (
	"(call_expression (simple_identifier) (call_suffix (value_arguments (value_argument (integer_literal)))))"
)

KOTLIN_LABELLED_BODY: str = (
	f"(statements {KOTLIN_NUMBER_CALL} (while_statement (boolean_literal) (control_structure_body (statements {KOTLIN_NUMBER_CALL} " +
	"(jump_expression (label))))))"
)

KOTLIN_ANNOTATION_BEFORE_LABEL: tuple[tuple[str, str], ...] = (
	(
		"(prefix_expression (annotation (user_type (type_identifier))) (prefix_expression (label) (call_expression (simple_identifier) " +
		f"(call_suffix (value_arguments (value_argument (boolean_literal))) (annotated_lambda (lambda_literal {KOTLIN_LABELLED_BODY}))))))",
		"(annotated_expression (annotation (user_type (type_identifier))) (label) (while_statement (boolean_literal) " +
		f"(control_structure_body {KOTLIN_LABELLED_BODY})))"
	),
	(
		"(annotation (user_type (type_identifier))) (parenthesized_expression (integer_literal)) (label)",
		"(annotation (constructor_invocation (user_type (type_identifier)) (value_arguments (value_argument (integer_literal))))) (label)"
	)
)

# 委譲先の式の後の波括弧を，式の後置のラムダでなくクラスの本体と読む（Kotlin の文法の `explicitDelegation` と `classBody`）
KOTLIN_NUMBER_PROPERTY: str = (
	"(property_declaration (binding_pattern_kind) (variable_declaration (simple_identifier)) (integer_literal))"
)

KOTLIN_DELEGATION_BODIES: dict[str, tuple[str, str]] = {
	name: (
		f"({operation} (call_expression (simple_identifier) (call_suffix (annotated_lambda (lambda_literal (statements {misread}))))))))",
		f"({operation} (simple_identifier)))) (class_body {body})"
	) for name, operation, misread, body in (
		(
			"companion",
			"additive_expression (simple_identifier)",
			f"(infix_expression (simple_identifier) (simple_identifier) (lambda_literal (statements {KOTLIN_NUMBER_PROPERTY})))",
			f"(companion_object (class_body {KOTLIN_NUMBER_PROPERTY}))"
		),
		("prefix", "prefix_expression", KOTLIN_NUMBER_PROPERTY, KOTLIN_NUMBER_PROPERTY),
		("infix", "infix_expression (simple_identifier) (simple_identifier)", KOTLIN_NUMBER_PROPERTY, KOTLIN_NUMBER_PROPERTY),
		("sum", "additive_expression (simple_identifier)", KOTLIN_NUMBER_PROPERTY, KOTLIN_NUMBER_PROPERTY)
	)
}

# 文の先頭のアノテーションの後の前置の増減を，別の文でなくアノテーションの付く式と読む
KOTLIN_ANNOTATED_INCREMENT: tuple[str, str] = (
	"(annotation (constructor_invocation (user_type (type_identifier)) (value_arguments (value_argument (integer_literal))))) " +
	"(prefix_expression (simple_identifier)) (property_declaration",
	"(prefix_expression (annotation (constructor_invocation (user_type (type_identifier)) " +
	"(value_arguments (value_argument (integer_literal))))) (prefix_expression (simple_identifier))) (property_declaration"
)

# 制御構文の本体の先頭のアノテーションとラベルを，別の文でなく後の式に付く前置と読む
KOTLIN_ANNOTATED_BODIES: tuple[tuple[str, str], ...] = (
	(
		"(control_structure_body (annotation (constructor_invocation (user_type (type_identifier)) (value_arguments " +
		"(value_argument (integer_literal))))) (anonymous_function (function_value_parameters) (function_body)))",
		"(control_structure_body (prefix_expression (annotation (constructor_invocation (user_type (type_identifier)) " +
		"(value_arguments (value_argument (integer_literal))))) (anonymous_function (function_value_parameters) " + "(function_body))))"
	),
	(
		"(control_structure_body (annotation (constructor_invocation (user_type (type_identifier)) (value_arguments " +
		"(value_argument (string_literal (string_content)))))) (annotation (constructor_invocation (user_type " +
		"(type_identifier)) (value_arguments (value_argument (integer_literal))))) (label) (if_expression condition: " +
		"(simple_identifier) consequence: (control_structure_body (call_expression (simple_identifier) (call_suffix " +
		"(value_arguments)))) alternative: (control_structure_body (call_expression (simple_identifier) (call_suffix " +
		"(value_arguments))))))",
		"(control_structure_body (prefix_expression (annotation (constructor_invocation (user_type (type_identifier)) " +
		"(value_arguments (value_argument (string_literal (string_content)))))) (prefix_expression (annotation " +
		"(constructor_invocation (user_type (type_identifier)) (value_arguments (value_argument (integer_literal))))) " +
		"(prefix_expression (label) (if_expression condition: (simple_identifier) consequence: (control_structure_body " +
		"(call_expression (simple_identifier) (call_suffix (value_arguments)))) alternative: (control_structure_body " +
		"(call_expression (simple_identifier) (call_suffix (value_arguments)))))))))"
	),
	(
		"(control_structure_body (annotation (constructor_invocation (user_type (type_identifier)) (value_arguments " +
		"(value_argument (integer_literal))))) (annotation (constructor_invocation (user_type (type_identifier)) " +
		"(value_arguments (value_argument (integer_literal))))) (additive_expression (multiplicative_expression " +
		"(simple_identifier) (integer_literal)) (integer_literal)))",
		"(control_structure_body (prefix_expression (annotation (constructor_invocation (user_type (type_identifier)) " +
		"(value_arguments (value_argument (integer_literal))))) (prefix_expression (annotation (constructor_invocation " +
		"(user_type (type_identifier)) (value_arguments (value_argument (integer_literal))))) (additive_expression " +
		"(multiplicative_expression (simple_identifier) (integer_literal)) (integer_literal)))))"
	),
	(
		"(assignment (directly_assignable_expression (if_expression condition: (simple_identifier) consequence: " +
		"(control_structure_body (annotation (constructor_invocation (user_type (type_identifier)) (value_arguments " +
		"(value_argument (string_literal (string_content)))))) (navigation_expression (parenthesized_expression " +
		"(as_expression (simple_identifier) (user_type (type_identifier)))) (navigation_suffix (simple_identifier)))) " +
		"alternative: (control_structure_body (prefix_expression (label) (simple_identifier))))) (integer_literal))",
		"(if_expression condition: (simple_identifier) consequence: (control_structure_body (prefix_expression " +
		"(annotation (constructor_invocation (user_type (type_identifier)) (value_arguments (value_argument " +
		"(string_literal (string_content)))))) (navigation_expression (parenthesized_expression (as_expression " +
		"(simple_identifier) (user_type (type_identifier)))) (navigation_suffix (simple_identifier))))) alternative: " +
		"(control_structure_body (label) (assignment (directly_assignable_expression (simple_identifier)) " + "(integer_literal))))"
	),
	(
		"(annotation (constructor_invocation (user_type (type_identifier)) (value_arguments (value_argument " +
		"(string_literal (string_content)))))) (annotation (constructor_invocation (user_type (type_identifier)) " +
		"(value_arguments (value_argument (integer_literal))))) (label) (if_expression condition: (simple_identifier) " +
		"consequence: (control_structure_body (call_expression (simple_identifier) (call_suffix (value_arguments)))))",
		"(prefix_expression (annotation (constructor_invocation (user_type (type_identifier)) (value_arguments " +
		"(value_argument (string_literal (string_content)))))) (prefix_expression (annotation (constructor_invocation " +
		"(user_type (type_identifier)) (value_arguments (value_argument (integer_literal))))) (prefix_expression (label) " +
		"(if_expression condition: (simple_identifier) consequence: (control_structure_body (call_expression " +
		"(simple_identifier) (call_suffix (value_arguments))))))))"
	),
	(
		"(annotation (constructor_invocation (user_type (type_identifier)) (value_arguments (value_argument " +
		"(integer_literal))))) (parenthesized_expression (additive_expression (simple_identifier) (integer_literal)))",
		"(prefix_expression (annotation (constructor_invocation (user_type (type_identifier)) (value_arguments " +
		"(value_argument (integer_literal))))) (parenthesized_expression (additive_expression (simple_identifier) " +
		"(integer_literal))))"
	)
)

# 行を分けた修飾子を，名前の式でなく次の行の宣言の修飾子と読む (kotlinc 2.3.21)
KOTLIN_MODIFIER_LINES: tuple[str, str] = (
	"(object_literal) (simple_identifier) (lambda_literal) (simple_identifier) (class_declaration (type_identifier) " +
	"(primary_constructor (class_parameter (binding_pattern_kind) (simple_identifier) (user_type " +
	"(type_identifier))))) (simple_identifier) (class_declaration (type_identifier))",
	"(object_declaration (type_identifier) (class_body)) (class_declaration (modifiers (class_modifier)) " +
	"(type_identifier) (primary_constructor (class_parameter (binding_pattern_kind) (simple_identifier) (user_type " +
	"(type_identifier))))) (class_declaration (modifiers (class_modifier)) (type_identifier))"
)

# 名前の無い `$` を，後のコメントの一部でなく，読めない字のエラー領域と読む（Kotlin の文法の `Identifier`）
KOTLIN_STRAY_DOLLAR: tuple[tuple[str, str], ...] = (
	(
		"(statements (call_expression (simple_identifier) (call_suffix (value_arguments))) (multiline_comment) (property_declaration",
		"(ERROR (call_expression (simple_identifier) (call_suffix (value_arguments))) (UNEXPECTED '$')) (multiline_comment) " +
		"(statements (property_declaration"
	),
)

# 型の実引数を持つ呼出の対象を，演算子の式の全体でなく直前の後置の式と，型変換と型の検査の型の `.` をメンバーの参照でなく型の修飾と読む（Kotlin の文法の `postfixUnaryExpression`, `asExpression`, `infixOperation`）
KOTLIN_GENERIC_CALLS: tuple[str, str] = (
	f"(call_suffix {KOTLIN_TYPE_ARGUMENTS} (value_arguments))",
	f"(call_suffix {KOTLIN_TYPE_ARGUMENTS} (value_arguments (value_argument (integer_literal))))"
)

KOTLIN_GENERIC_SUM: tuple[str, str] = (
	f"(call_expression (additive_expression {KOTLIN_NAME} {KOTLIN_NAME}) {KOTLIN_GENERIC_CALLS[0]})",
	f"(additive_expression {KOTLIN_NAME} (call_expression {KOTLIN_NAME} {KOTLIN_GENERIC_CALLS[0]}))"
)

# 実引数の在るアノテーションの後のラベルを，文の直下に並べる読みから，実引数の無いアノテーションの後と同じ，式を包むネストへ揃える
KOTLIN_ARGUMENT_ANNOTATION: str = (
	"(annotation (constructor_invocation (user_type (type_identifier)) (value_arguments (value_argument (integer_literal)))))"
)

KOTLIN_SUM: str = f"(additive_expression {KOTLIN_NAME} (integer_literal))"

KOTLIN_STATEMENT_LABELS: tuple[tuple[str, str], ...] = tuple(
	(
		f"{KOTLIN_ARGUMENT_ANNOTATION} (prefix_expression (label) {operand})",
		f"(prefix_expression {KOTLIN_ARGUMENT_ANNOTATION} (prefix_expression (label) {operand}))"
	) for operand in (
		KOTLIN_SUM,
		f"(additive_expression (parenthesized_expression (multiplicative_expression {KOTLIN_NAME} (integer_literal))) (integer_literal))"
	)
)

KOTLIN_SPLIT_LABELS: tuple[tuple[str, str], ...] = tuple(
	(
		f"{KOTLIN_ARGUMENT_ANNOTATION} (label) {operand}",
		f"(prefix_expression {KOTLIN_ARGUMENT_ANNOTATION} (prefix_expression (label) {operand}))"
	) for operand in (f"(parenthesized_expression {KOTLIN_SUM})", f"(prefix_expression {KOTLIN_ARGUMENT_ANNOTATION} {KOTLIN_SUM})")
)

KOTLIN_GENERIC_OPERANDS: tuple[tuple[str, str], ...] = (
	KOTLIN_GENERIC_SUM,
	(
		f"(navigation_expression (call_expression (additive_expression {KOTLIN_NAME} {KOTLIN_NAME}) {KOTLIN_GENERIC_CALLS[1]}) " +
		f"(navigation_suffix {KOTLIN_NAME}))",
		f"(additive_expression {KOTLIN_NAME} (navigation_expression (call_expression {KOTLIN_NAME} {KOTLIN_GENERIC_CALLS[1]}) " +
		f"(navigation_suffix {KOTLIN_NAME})))"
	),
	*[
		(
			f"(call_expression ({left} {operand}) {KOTLIN_GENERIC_CALLS[index]})",
			f"({left} (call_expression {operand} {KOTLIN_GENERIC_CALLS[index]}))"
		) for left, operand, index in (
			(f"elvis_expression {KOTLIN_NAME}", KOTLIN_NAME, 0),
			(f"elvis_expression {KOTLIN_CAST}", KOTLIN_NAME, 0),
			(f"infix_expression {KOTLIN_NAME} {KOTLIN_NAME}", KOTLIN_NAME, 0),
			(f"check_expression {KOTLIN_NAME}", KOTLIN_NAME, 0),
			(f"additive_expression {KOTLIN_NAME}", KOTLIN_NAME, 1),
			*[(f"additive_expression {KOTLIN_NAME}", KOTLIN_MEMBER, 0)] * 2
		)
	],
	*[
		(
			f"(comparison_expression (comparison_expression (navigation_expression ({kind} {KOTLIN_NAME} (user_type (type_identifier))) " +
			f"(navigation_suffix {KOTLIN_NAME})) {KOTLIN_NAME}) (jump_expression)))",
			f"({kind} {KOTLIN_NAME} (user_type (type_identifier) (type_identifier) {KOTLIN_TYPE_ARGUMENTS}))) (jump_expression)"
		) for kind in ("as_expression", "check_expression")
	]
)

# 委譲の式の型の実引数を持つ呼出を，対象と実引数の２つの節でなく１つの呼出と読む
KOTLIN_DELEGATE_CALL: tuple[str, str] = (
	f"(call_expression {KOTLIN_NAME}) (call_expression {KOTLIN_TYPE_ARGUMENTS} (value_arguments))",
	f"(call_expression {KOTLIN_NAME} {KOTLIN_GENERIC_CALLS[0]})"
)

# 比較の連なりを，右からでなく左から結ぶ（Kotlin の文法の `comparison`）
KOTLIN_COMPARISON_CHAIN: tuple[str, str] = (
	f"(comparison_expression {KOTLIN_NAME} (comparison_expression {KOTLIN_NAME} {KOTLIN_NAME}))",
	f"(comparison_expression (comparison_expression {KOTLIN_NAME} {KOTLIN_NAME}) {KOTLIN_NAME})"
)

# 同じ行の `import` の前で文を終えず，`return` の値の名前と読む（Kotlin の文法の `simpleIdentifier`）
KOTLIN_IMPORT_NAME: tuple[tuple[str, str], ...] = (
	(f"(jump_expression))) {KOTLIN_NAME} (jump_expression)", f"(jump_expression {KOTLIN_NAME}))) (jump_expression)"),
	(
		f"(jump_expression) (additive_expression {KOTLIN_NAME} (integer_literal))",
		f"(jump_expression (additive_expression {KOTLIN_NAME} (integer_literal)))"
	)
)

# 名前空間付の変数に密着する比較の演算子を，語の一部でなく演算子と読む
SCSS_ATTACHED_COMPARISON: tuple[tuple[str, str], ...] = (
	("condition: (plain_value) (block", "condition: (binary_expression (plain_value) (integer_value)) (block"),
	# 名前空間付の変数に密着する演算子を，名前の一部でなく演算子と読む
	(
		"(declaration (property_name) (plain_value)) (declaration (property_name) (binary_expression (variable) (plain_value)))" +
		" (declaration (property_name) (plain_value))" * 3,
		"(declaration (property_name) (binary_expression (variable) (integer_value (unit)))) " +
		"(declaration (property_name) (binary_expression (binary_expression (variable) (variable)) (integer_value)))" +
		" (declaration (property_name) (binary_expression (variable) (integer_value)))" * 3
	),
	# 変数・括弧・呼出の後に密着する斜線を，後の値の一部でなく除算と読む
	(
		"(block (declaration (property_name) (variable) (plain_value)) " +
		"(declaration (property_name) (parenthesized_value (binary_expression (integer_value) (integer_value))) (plain_value)) " +
		"(declaration (property_name) (plain_value)) " +
		"(declaration (property_name) (call_expression (function_name) (arguments (integer_value))) (plain_value)) " +
		"(declaration (property_name) (variable) (plain_value)))",
		"(block (declaration (property_name) (binary_expression (variable) (integer_value (unit)))) " +
		"(declaration (property_name) (binary_expression " +
		"(parenthesized_value (binary_expression (integer_value) (integer_value))) (plain_value))) " +
		"(declaration (property_name) (binary_expression (variable) (color_value))) (declaration (property_name) " +
		"(binary_expression (call_expression (function_name) (arguments (integer_value))) (integer_value (unit)))) " +
		"(declaration (property_name) (binary_expression (variable) (plain_value))))"
	),
	# 乗算の後に密着する斜線と名前空間付の変数を，除算と読む
	(
		"(block (declaration (property_name) (plain_value)) (declaration (property_name) (integer_value (unit))))",
		"(block (declaration (property_name) (binary_expression (binary_expression (variable) (integer_value)) (plain_value))) " +
		"(declaration (property_name) (integer_value (unit))))"
	)
)

# 呼出へ密着する斜線を，後の名前の一部でなく除算と読む
SCSS_CALL: str = "(call_expression (function_name) (arguments (plain_value)))"

SCSS_CALL_DIVISION: tuple[tuple[str, str], ...] = (
	(f"(arguments {SCSS_CALL} {SCSS_CALL})", f"(arguments (binary_expression {SCSS_CALL} {SCSS_CALL}))"),
	(f"{SCSS_CALL} {SCSS_CALL} (plain_value)", f"{SCSS_CALL} (binary_expression {SCSS_CALL} (plain_value))")
)

# コメントの後の名前と密着する丸括弧を，語と括弧の値の並びでなく呼出と読む
CSS_COMMENT_CALL_NAME: tuple[tuple[str, str], ...] = (
	(
		"(identifier) (comment) (identifier) (parenthesized_value (plain_value))",
		"(call_expression (function_name (identifier) (comment) (identifier)) (arguments (plain_value)))"
	),
)

# 単位に密着する `+` を，単位の一部でなく二項演算子と読む
SCSS_UNIT_SIGN: tuple[tuple[str, str], ...] = (
	(
		"(arguments (integer_value) (plain_value) (parenthesized_value (integer_value (unit))))",
		"(arguments (binary_expression (integer_value (unit)) (parenthesized_value (integer_value (unit)))))"
	),
)

# スタイルシートの先頭の `---` の行から次の `---` の行迄を，後の規則のセレクターの一部でなく，終わりの区切の前に欠落を１つ持つ独自の構文と読む
SCSS_FRONT_MATTER: str = "(front_matter (plain_value) (MISSING \"@charset\") (plain_value))"

CSS_FRONT_MATTER_CLASS: tuple[tuple[str, str], ...] = (
	(
		"(rule_set (selectors (descendant_selector (descendant_selector (descendant_selector (pseudo_class_selector " +
		"(descendant_selector (tag_name) (tag_name)) (class_name)) (id_selector (id_name))) (tag_name)) (class_selector (class_name))))",
		SCSS_FRONT_MATTER + " (rule_set (selectors (class_selector (class_name)))"
	),
)

CSS_FRONT_MATTER_TYPE: tuple[tuple[str, str], ...] = (
	(
		"(rule_set (selectors (descendant_selector (descendant_selector (pseudo_class_selector " +
		"(descendant_selector (tag_name) (tag_name)) (class_name)) (tag_name)) (tag_name)))",
		SCSS_FRONT_MATTER + " (rule_set (selectors (tag_name))"
	),
)

SCSS_FRONT_MATTER_COMMENT: tuple[tuple[str, str], ...] = (
	(
		"(rule_set (selectors (descendant_selector (descendant_selector (tag_name) (tag_name)) (js_comment) (class_selector (class_name))))",
		SCSS_FRONT_MATTER + " (js_comment) (rule_set (selectors (class_selector (class_name)))"
	),
)

# アット規則の前置部の角括弧を含む名前を，中の引用符の対の空白で分けずに１つの語と読む
CSS_PRELUDE_QUOTED_GROUP: tuple[tuple[str, str], ...] = (
	(
		"(plain_value) (grid_value (call_expression (function_name) (arguments (string_value)))) (plain_value)",
		"(plain_value) (plain_value)"
	),
)

# 評価しない前置部の斜線を，除算の演算子でなく後の語の前の記号と読む
SCSS_PRELUDE_SLASH: tuple[tuple[str, str], ...] = (
	("(binary_expression (plain_value) (plain_value))", "(plain_value) (unary_expression (plain_value))"),
)

# 関数の外の `return` を，名前でなく戻値を持ち得る文として読む
SWIFT_TOP_LEVEL_RETURNS: tuple[tuple[str, str], ...] = (
	(
		"(additive_expression lhs: (simple_identifier) rhs: (integer_literal)) (simple_identifier) (call_expression",
		"(control_transfer_statement result: (prefix_expression target: (integer_literal))) (control_transfer_statement) (call_expression"
	),
	(
		"(simple_identifier) (macro_invocation (simple_identifier) (call_suffix (value_arguments " +
		"(value_argument value: (simple_identifier)))))",
		"(control_transfer_statement result: (macro_invocation (simple_identifier) (call_suffix (value_arguments " +
		"(value_argument value: (simple_identifier))))))"
	)
)

# 丸括弧で囲む変数の後置の増減に符号と乗除が続く式を，型変換と読まない
C_POSTFIX_UPDATE: tuple[str, str] = (
	"left: (cast_expression type: (type_descriptor type: (type_identifier)) " +
	"value: (update_expression argument: (unary_expression argument: (identifier)))) right: (identifier)",
	"left: (update_expression argument: (parenthesized_expression (identifier))) " +
	"right: (binary_expression left: (identifier) right: (identifier))"
)

# 点又は `<` で終わる後置演算子の後の範囲演算子を，中置演算子と前置の範囲に分けない
SWIFT_POSTFIX_RANGE: tuple[tuple[str, str], ...] = (
	(
		"(infix_expression lhs: (simple_identifier) op: (custom_operator) rhs: (open_start_range_expression end: (simple_identifier)))",
		"(range_expression start: (postfix_expression target: (simple_identifier) operation: (custom_operator)) end: (simple_identifier))"
	),
	(
		"(range_expression start: (simple_identifier) end: (open_start_range_expression end: (simple_identifier)))",
		"(range_expression start: (postfix_expression target: (simple_identifier) operation: (custom_operator)) end: (simple_identifier))"
	)
)

# 問合せ式の括弧に続く節と順序指定の語を，型変換の被演算子でなく，節・順序指定の始まりとして読む形（C# 言語仕様 12.23.1）
CSHARP_QUERY_CLAUSES: tuple[tuple[str, str], ...] = (
	(
		"(from_clause name: (identifier) (cast_expression type: (identifier) value: (invocation_expression " +
		"function: (identifier) arguments: (argument_list (argument (binary_expression left: (identifier) right: " +
		"(integer_literal)))))))",
		"(from_clause name: (identifier) (parenthesized_expression (identifier))) (where_clause " +
		"(parenthesized_expression (binary_expression left: (identifier) right: (integer_literal))))"
	),
	(
		"(from_clause name: (identifier) (binary_expression left: (cast_expression type: (identifier) value: " +
		"(invocation_expression function: (identifier) arguments: (argument_list (argument (binary_expression " +
		"left: (identifier) right: (integer_literal)))))) right: (parenthesized_expression (binary_expression " +
		"left: (identifier) right: (integer_literal)))))",
		"(from_clause name: (identifier) (parenthesized_expression (identifier))) (where_clause " +
		"(binary_expression left: (parenthesized_expression (binary_expression left: (identifier) right: " +
		"(integer_literal))) right: (parenthesized_expression (binary_expression left: (identifier) right: (integer_literal)))))"
	),
	(
		"(where_clause (cast_expression type: (qualified_name qualifier: (identifier) name: (identifier)) value: " +
		"(invocation_expression function: (identifier) arguments: (argument_list (argument " +
		"(member_access_expression expression: (identifier) name: (identifier)))))))",
		"(where_clause (parenthesized_expression (member_access_expression expression: (identifier) name: " +
		"(identifier)))) (order_by_clause (parenthesized_expression (member_access_expression expression: " +
		"(identifier) name: (identifier))))"
	),
	(
		"(let_clause name: (identifier) (cast_expression type: (identifier) value: (invocation_expression " +
		"function: (identifier) arguments: (argument_list (argument (identifier))))))",
		"(let_clause name: (identifier) (parenthesized_expression (identifier))) (where_clause " +
		"(parenthesized_expression (identifier)))"
	),
	(
		"(order_by_clause (cast_expression type: (qualified_name qualifier: (identifier) name: (identifier)) " +
		"value: (identifier)) (cast_expression type: (qualified_name qualifier: (identifier) name: (identifier)) " +
		"value: (identifier)))",
		"(order_by_clause (parenthesized_expression (member_access_expression expression: (identifier) name: " +
		"(identifier))) (parenthesized_expression (member_access_expression expression: (identifier) name: (identifier))))"
	)
)

# 後の枝の仮引数と，枝で選ぶ節のラベルと，枝から始まる連鎖を，欠けた要素でなく同じ並びの要素として読む
CSHARP_BRANCH_LISTS: tuple[tuple[str, str], ...] = (
	(
		"type: (array_type type: (predefined_type) rank: (array_rank_specifier)) name: (identifier)",
		"(parameter type: (array_type type: (predefined_type) rank: (array_rank_specifier)) name: (identifier))"
	),
	(
		"(switch_section (constant_pattern (integer_literal)) (return_statement (integer_literal))) (switch_section " +
		"(return_statement (integer_literal))) (switch_section (constant_pattern (integer_literal))) (switch_section " +
		"(return_statement (integer_literal)))",
		"(switch_section (constant_pattern (integer_literal))) (return_statement (integer_literal)) (switch_section) " +
		"(return_statement (integer_literal)) (switch_section (constant_pattern (integer_literal))) (switch_section) " +
		"(return_statement (integer_literal))"
	),
	(
		"(variable_declaration type: (predefined_type) (variable_declarator name: (identifier) (invocation_expression " +
		"function: (member_access_expression expression: (identifier) name: (identifier)) arguments: (argument_list " +
		"(argument (integer_literal))))))",
		"(variable_declaration type: (predefined_type) (variable_declarator name: (identifier) (identifier))) " +
		"(invocation_expression function: (member_access_expression name: (identifier)) arguments: (argument_list " +
		"(argument (integer_literal))))"
	),
	(
		"(variable_declaration type: (predefined_type) (variable_declarator name: (identifier) (invocation_expression " +
		"function: (member_access_expression expression: (invocation_expression function: (member_access_expression " +
		"expression: (identifier) name: (identifier)) arguments: (argument_list)) name: (identifier)) arguments: " +
		"(argument_list (argument (integer_literal))))))",
		"(variable_declaration type: (predefined_type) (variable_declarator name: (identifier) (invocation_expression " +
		"function: (member_access_expression expression: (identifier) name: (identifier)) arguments: (argument_list)))) " +
		"(invocation_expression function: (member_access_expression name: (identifier)) arguments: (argument_list " +
		"(argument (integer_literal))))"
	)
)

# 元の文法でもエラーの入力の内，エラーの範囲と前後の文が同じで，捨てるトークンの選び方だけが異なる回復 (文法，入力，拡張後の木)
ALLOWED_RECOVERIES: frozenset[tuple[str, str, str]] = frozenset(
	(
		(
			"cpp",
			"int alpha\n#if 1\n;\n#endif\n",
			"(translation_unit (declaration type: (primitive_type) declarator: (identifier) (ERROR)) (preproc_call directive: " +
			"(preproc_directive)))"
		),
		(
			"cpp",
			"int alpha = 1 2\n#if A\n;\n#elif B\n;\n#else\n;\n#endif\nint beta;\n",
			"(translation_unit (ERROR type: (primitive_type) (init_declarator declarator: (identifier) value: (number_literal))) " +
			"(preproc_if condition: (identifier) (expression_statement) alternative: (preproc_elif condition: (identifier) " +
			"(expression_statement) alternative: (preproc_else (expression_statement)))) (declaration type: (primitive_type) " +
			"declarator: (identifier)))"
		),
		(
			"cpp",
			"int alpha = 1 2\n#ifdef X\n#define Q 1\n;\n#endif\nint beta;\n",
			"(translation_unit (ERROR type: (primitive_type) (init_declarator declarator: (identifier) value: (number_literal))) " +
			"(preproc_ifdef name: (identifier) (preproc_def name: (identifier) value: (preproc_arg)) (expression_statement)) " +
			"(declaration type: (primitive_type) declarator: (identifier)))"
		),
		(
			"cpp",
			"int alpha = 1 2\n#if A\nint beta;\n#endif\n",
			"(translation_unit (ERROR type: (primitive_type) (init_declarator declarator: (identifier) value: (number_literal))) " +
			"(preproc_if condition: (identifier) (declaration type: (primitive_type) declarator: (identifier))))"
		),
		(
			"cpp",
			"int alpha(void) {\n\tint beta = 1 2\n#if 1\n\t;\n#endif\n\treturn 0;\n}\n",
			"(translation_unit (function_definition type: (primitive_type) declarator: (function_declarator declarator: " +
			"(identifier) parameters: (parameter_list (parameter_declaration type: (primitive_type)))) body: " +
			"(compound_statement (declaration type: (primitive_type) declarator: (init_declarator declarator: (identifier) " +
			"value: (number_literal)) (ERROR)) (preproc_call directive: (preproc_directive)) (return_statement " + "(number_literal)))))"
		)
	)
)

# 枝で選ぶ `for` の条件，枝から始まる `else if` と `?.` を，前の枝の構文へ入れずに同じ並びの要素として読む
CSHARP_BRANCH_HEADS: tuple[tuple[str, str], ...] = (
	(
		"condition: (binary_expression left: (identifier) right: (integer_literal)) update: (prefix_unary_expression " +
		"(identifier)) update: ",
		"update: (prefix_unary_expression (identifier)) update: "
	),
	(
		"consequence: (expression_statement (invocation_expression function: (identifier) arguments: (argument_list))) " +
		"alternative: (if_statement condition: (binary_expression left: (identifier) right: (integer_literal)) " +
		"consequence: (expression_statement (invocation_expression function: (identifier) arguments: (argument_list))) " +
		"alternative: (if_statement condition: (binary_expression left: (identifier) right: (integer_literal)) " +
		"consequence: (expression_statement (invocation_expression function: (identifier) arguments: (argument_list)))))",
		"consequence: (expression_statement (invocation_expression function: (identifier) arguments: (argument_list))) " +
		"condition: (binary_expression left: (identifier) right: (integer_literal)) alternative: (expression_statement " +
		"(invocation_expression function: (identifier) arguments: (argument_list)) alternative: (expression_statement " +
		"(invocation_expression function: (identifier) arguments: (argument_list)))) condition: (binary_expression left: " +
		"(identifier) right: (integer_literal))"
	),
	(
		"expression: (invocation_expression function: (conditional_access_expression condition: (identifier) " +
		"(member_binding_expression name: (identifier))) arguments: (argument_list))",
		"expression: (identifier) (invocation_expression function: (conditional_access_expression " +
		"(member_binding_expression name: (identifier))) arguments: (argument_list))"
	),
	(
		"(block (if_statement condition: (identifier) consequence: (if_statement condition: (identifier) consequence: " +
		"(if_statement condition: (identifier) consequence: (expression_statement (invocation_expression function: " +
		"(identifier) arguments: (argument_list)))))) ",
		"(block (if_statement condition: (identifier) condition: (identifier) condition: (identifier) consequence: " +
		"(expression_statement (invocation_expression function: (identifier) arguments: (argument_list)))) "
	),
	(
		"alternative: (if_statement condition: (identifier) consequence: (if_statement condition: (identifier) consequence: " +
		"(expression_statement (invocation_expression function: (identifier) arguments: (argument_list))))))",
		"condition: (identifier) condition: (identifier) alternative: (expression_statement (invocation_expression function: " +
		"(identifier) arguments: (argument_list))))"
	)
)

# 元の C++ の文法が式と読む，メンバーへのポインターの宣言子と，其れを仮引数に取る関数の宣言（C++23 6.8.1, 9.3.3）
CPP_MEMBER_NAME: str = (
	"(qualified_identifier scope: (namespace_identifier) name: (pointer_declarator declarator: (identifier)))"
)

CPP_MEMBER_POINTER_DECLARATIONS: tuple[tuple[str, str], ...] = (
	(
		"(expression_statement (assignment_expression left: (call_expression function: (call_expression function: (primitive_type) " +
		f"arguments: (argument_list {CPP_MEMBER_NAME})) arguments: (argument_list)) right: (number_literal)))",
		"(declaration type: (primitive_type) declarator: (init_declarator declarator: (function_declarator declarator: " +
		f"(parenthesized_declarator {CPP_MEMBER_NAME}) parameters: (parameter_list)) value: (number_literal)))"
	),
	(
		"(init_declarator declarator: (identifier) value: (argument_list (binary_expression left: (identifier) right: " +
		"(call_expression function: (parenthesized_expression (pointer_expression argument: (identifier))) arguments: " +
		"(argument_list))) (call_expression function: (call_expression function: (primitive_type) arguments: " +
		f"(argument_list {CPP_MEMBER_NAME})) arguments: (argument_list))))",
		"(function_declarator declarator: (identifier) parameters: (parameter_list (parameter_declaration type: " +
		"(type_identifier) declarator: (pointer_declarator declarator: (function_declarator declarator: " +
		"(parenthesized_declarator (pointer_declarator declarator: (identifier))) parameters: (parameter_list)))) " +
		"(parameter_declaration type: (primitive_type) declarator: (function_declarator declarator: " +
		f"(parenthesized_declarator {CPP_MEMBER_NAME}) parameters: (parameter_list)))))"
	),
	(
		"(expression_statement (binary_expression left: (identifier) right: (call_expression function: (identifier) arguments: " +
		"(argument_list (call_expression function: (call_expression function: (identifier) arguments: " +
		f"(argument_list {CPP_MEMBER_NAME})) arguments: (argument_list))))))",
		"(declaration type: (type_identifier) declarator: (pointer_declarator declarator: (function_declarator declarator: " +
		"(identifier) parameters: (parameter_list (parameter_declaration type: (type_identifier) declarator: " +
		f"(function_declarator declarator: (parenthesized_declarator {CPP_MEMBER_NAME}) parameters: (parameter_list)))))))"
	)
)

# 型変換とも読める丸括弧のパターンと名前 `when` を，元の文法と異なり型変換と読む（製品は投影の前の修復で，後の `when` 節から宣言のパターンと確定する）
CSHARP_WHEN_NAME: tuple[str, str] = (
	"(recursive_pattern (constant_pattern (identifier)) name: (identifier))",
	"(constant_pattern (cast_expression type: (identifier) value: (identifier)))"
)

# 先頭の `#!` と `[` の間に空白を挟む物を，シバンでなく内部属性と読む（The Rust Reference, Shebang）
RUST_SPACED_INNER_ATTRIBUTE: tuple[str, str] = (
	"(shebang)",
	"(inner_attribute_item (attribute (identifier) arguments: (token_tree (identifier))))"
)

# 文脈に依り名前に為る語（`X::default ()`, `union()` の `default`, `union`）を，マクロのトークン列の中でも名前として読む
ALLOWED_GOLDEN_REPLACEMENTS: dict[tuple[str, str], tuple[tuple[str, str], ...]] = {
	("c", "c/detached_else_after_block.out"):
	((C_DETACHED_ELSE_CHAIN[0], C_DETACHED_ELSE_CHAIN[1].format("(parenthesized_expression (identifier))")),),
	# 引用符で囲むヘッダー名のバックスラッシュは，エスケープを始めない (ISO/IEC 9899:2024 6.4.7)
	**{
		("c", f"c/declared_name_include.{extension}"): (
			(
				"(preproc_include path: (string_literal (string_content) (escape_sequence) (string_content)))",
				"(preproc_include path: (string_literal (string_content)))"
			),
		) for extension in ("in", "out")
	},
	("c", "c/sizeof_operand_paren.in"): C_SIZEOF_LITERAL_POSTFIX,
	("c", "c/sizeof_type_arithmetic.in"): C_SIZEOF_TYPE_ARITHMETIC,
	("c", "c/type_name_call_cast.in"): C_CALL_ARITHMETIC,
	("cpp", "cpp/comparison_before_type_argument.in"): CPP_COMPARISON_TYPE_ARGUMENTS,
	("cpp", "cpp/comparison_before_type_argument.out"): CPP_COMPARISON_TYPE_ARGUMENTS,
	("cpp", "cpp/comparison_type_argument_follower.in"): CPP_LABEL_ADDRESS,
	("cpp", "cpp/comparison_type_argument_follower.out"): CPP_LABEL_ADDRESS,
	("cpp", "cpp/declaration_function_pointer_parameter.out"): CPP_MEMBER_POINTER_DECLARATIONS,
	("cpp", "cpp/detached_else_after_block.out"):
	((C_DETACHED_ELSE_CHAIN[0], C_DETACHED_ELSE_CHAIN[1].format(CPP_NAME_CONDITION)),),
	("cpp", "cpp/detached_else_host.in"): CPP_DETACHED_ELSE_HOSTS,
	("cpp", "cpp/detached_else_host.out"): CPP_DETACHED_ELSE_HOSTS,
	("cpp", "cpp/nested_template_pack.in"): CPP_NESTED_TEMPLATE_PACK,
	("cpp", "cpp/nested_template_pack.out"): CPP_NESTED_TEMPLATE_PACK,
	("cpp", "cpp/sizeof_type_arithmetic.in"): C_SIZEOF_TYPE_ARITHMETIC,
	("kotlin", "kotlin/annotation_before_label.out"): KOTLIN_ANNOTATION_BEFORE_LABEL,
	("kotlin", "kotlin/annotation_class_body_line.in"): (KOTLIN_ANNOTATED_BODIES[0],),
	("kotlin", "kotlin/annotation_class_body_line.out"): (KOTLIN_ANNOTATED_INCREMENT, KOTLIN_ANNOTATED_BODIES[0]),
	("kotlin", "kotlin/class_body_same_line_companion.in"): (KOTLIN_MODIFIER_LINES,),
	("kotlin", "kotlin/class_delegation_body.in"): (*KOTLIN_DELEGATION_BODIES.values(), KOTLIN_DELEGATE_CALL),
	("kotlin", "kotlin/class_delegation_body.out"): (*KOTLIN_DELEGATION_BODIES.values(), KOTLIN_DELEGATE_CALL),
	("kotlin", "kotlin/class_delegation_paren.out"): (KOTLIN_DELEGATION_BODIES["sum"],),
	("kotlin", "kotlin/comparison_type_argument_list.out"): (KOTLIN_COMPARISON_CHAIN,),
	("kotlin", "kotlin/error_dollar_before_comment.in"): KOTLIN_STRAY_DOLLAR,
	("kotlin", "kotlin/control_body_brace.in"): (*KOTLIN_ANNOTATED_BODIES[1:3], KOTLIN_SPLIT_LABELS[1]),
	("kotlin", "kotlin/control_body_brace.out"): (*KOTLIN_ANNOTATED_BODIES[3:], KOTLIN_SPLIT_LABELS[1]),
	("kotlin", "kotlin/paren_forms.in"): (*KOTLIN_GENERIC_OPERANDS, *KOTLIN_STATEMENT_LABELS, KOTLIN_SPLIT_LABELS[0]),
	("kotlin", "kotlin/paren_forms.out"): (*KOTLIN_GENERIC_OPERANDS, KOTLIN_GENERIC_SUM, *KOTLIN_STATEMENT_LABELS),
	("kotlin", "kotlin/contextual_keyword_identifier.in"): KOTLIN_IMPORT_NAME,
	("kotlin", "kotlin/contextual_keyword_identifier.out"): KOTLIN_IMPORT_NAME,
	("php", "php/end_tag_slash_text.in"): PHP_SLASH_TEXT,
	("php", "php/end_tag_slash_text.out"): PHP_SLASH_TEXT,
	("php", "php/error_open_tag_comment.in"): PHP_ATTACHED_COMMENT,
	("php", "php/error_open_tag_comment.out"): PHP_ATTACHED_COMMENT,
	("php", "php/error_open_tag_comment_after_text.in"): PHP_ATTACHED_COMMENT_AFTER_TEXT,
	("php", "php/error_open_tag_comment_after_text.out"): PHP_ATTACHED_COMMENT_AFTER_TEXT,
	("php", "php/error_open_tag_word.in"): PHP_ATTACHED_WORD,
	("php", "php/error_open_tag_word.out"): PHP_ATTACHED_WORD,
	("php", "php/error_open_tag_word_after_lines.in"): PHP_ATTACHED_WORD_AFTER_LINES,
	("php", "php/error_open_tag_word_after_lines.out"): PHP_ATTACHED_WORD_AFTER_LINES,
	("php", "php/error_open_tag_word_after_text.in"): PHP_ATTACHED_WORD_AFTER_TEXT,
	("php", "php/error_open_tag_word_after_text.out"): PHP_ATTACHED_WORD_AFTER_TEXT,
	("php", "php/error_open_tag_word_text_first.in"): PHP_ATTACHED_WORD,
	("php", "php/error_open_tag_word_text_first.out"): PHP_ATTACHED_WORD,
	("php", "php/heredoc_comment_like_tail.in"): PHP_HEREDOC_TAILS,
	("php", "php/heredoc_comment_like_tail.out"): PHP_HEREDOC_TAILS,
	("php", "php/paren_word_operator_operand.in"): PHP_WORD_OPERATORS,
	("php", "php/paren_word_operator_operand.out"): (*PHP_WORD_OPERATORS, *PHP_WORD_OPERATOR_VALUES),
	("php", "php/text_end_tag.in"): PHP_END_TAG_TEXT,
	("php", "php/text_end_tag.out"): PHP_END_TAG_TEXT,
	("php", "php/text_less_than_tail.in"): PHP_SLASH_TEXT,
	("php", "php/text_less_than_tail.out"): PHP_SLASH_TEXT,
	("javascript", "javascript/arrow_body_statement_break.in"): JAVASCRIPT_ARROW_LINE_BREAKS,
	("javascript", "javascript/await_line_break.in"): (JAVASCRIPT_RETURN_LINE_BREAK, *JAVASCRIPT_FIELD_LINE_BREAKS),
	("javascript", "javascript/export_default_line_break.in"): (JAVASCRIPT_EXPORT_LINE_BREAK,),
	("javascript", "javascriptreact/contextual_keyword_identifier.in"): (JAVASCRIPT_RETURN_LINE_BREAK,),
	("javascript", "javascript/comment_after_final_statement.out"): (JAVASCRIPT_RETURN_COMMENT,),
	("javascript", "javascript/comment_break_restricted_boundary.in"): (JAVASCRIPT_RETURN_COMMENT,),
	("javascript", "javascript/comment_break_restricted_boundary.out"): (JAVASCRIPT_RETURN_COMMENT,),
	("javascript", "javascript/comment_line_break_statement_end.out"): (JAVASCRIPT_EXPORT_COMMENT,),
	("javascript", "javascript/comment_multiline_before_closer.out"): (JAVASCRIPT_RETURN_COMMENT,),
	("javascript", "javascript/comment_multiline_final_statement.in"): (JAVASCRIPT_BREAK_COMMENT,),
	("javascript", "javascript/comment_multiline_final_statement.out"): (*[JAVASCRIPT_BREAK_COMMENT] * 2,),
	("javascript", "javascript/comment_run_statement_break.out"): (JAVASCRIPT_DECLARATION_COMMENT,),
	("javascript", "javascript/await_module_goal.in"): JAVASCRIPT_AWAIT_OPERANDS,
	("javascript", "javascript/await_module_goal.out"): JAVASCRIPT_AWAIT_OPERANDS,
	("javascript", "javascript/await_regex_async.in"): (JAVASCRIPT_AWAIT_REGEX,),
	("javascript", "javascript/await_regex_async.out"): (JAVASCRIPT_AWAIT_REGEX,),
	("javascript", "javascript/await_split_line_break.in"): JAVASCRIPT_AWAIT_SPLIT,
	("javascript", "javascript/await_split_line_break.out"): JAVASCRIPT_AWAIT_SPLIT,
	("javascript", "javascript/paren_forms.in"): (*[JAVASCRIPT_AWAIT_CALL] * 3,),
	("javascript", "javascript/paren_forms.out"): (*[JAVASCRIPT_AWAIT_CALL] * 3,),
	# 予約語の `new` は名前に為らず，コメントを挟む次の行の型の構築と読む
	("typescript", "typescript/comment_joint_inline_follower.in"): (
		(
			"(expression_statement (identifier) (comment)) (expression_statement (call_expression function: (identifier) " +
			"arguments: (arguments (number))) (comment))",
			"(expression_statement (new_expression (comment) constructor: (identifier) arguments: (arguments (number))) (comment))"
		),
	),
	("typescript", "typescript/comment_joint_new_own_line.in"): (
		(
			"type_arguments: (type_arguments (type_identifier)))) value: (identifier))) (comment) (expression_statement (identifier))",
			"type_arguments: (type_arguments (type_identifier)))) value: (new_expression (comment) constructor: (identifier))))"
		),
	),
	("typescript", "typescript/instantiation_line_break.in"): TYPESCRIPT_INSTANTIATION_LINE_BREAK,
	("typescript", "typescript/import_list_sort.in"): (TYPESCRIPT_EXPORT_LINE_BREAK,),
	# 値の途中の行コメントを，値の語でなくコメントと読む
	("scss", "scss/comment_positions.in"): (
		*SCSS_COMMENT_OPERANDS,
		*(
			(
				f"(class_selector {ancestor} (comment) (class_name))",
				f"(descendant_selector {ancestor} (comment) (class_selector (class_name)))"
			) for ancestor in ("(class_selector (class_name))", "(nesting_selector)")
		),
		(
			"(block (declaration (property_name) (plain_value) (plain_value)) (declaration (property_name) (plain_value)) (js_comment))",
			"(block (declaration (property_name) (js_comment) (plain_value)) (declaration (property_name) (plain_value)) (js_comment))"
		)
	),
	**{
		("swift", f"swift/accessor_forms.{extension}"): SWIFT_YIELDING_ACCESSORS + (
			observer,
			(f"(computed_setter {SWIFT_ACCESSOR_ATTRIBUTE}", f"(computed_setter (modifiers {SWIFT_ACCESSOR_ATTRIBUTE})")
		) for extension, observer in SWIFT_CALLED_OBSERVERS.items()
	},
	("css", "css/url_unpaired_quote.in"): SCSS_URL_QUOTES,
	("css", "css/url_unpaired_quote.out"): SCSS_URL_QUOTES,
	("css", "css/calc_parenthesized_sum_glued.in"): SCSS_UNIT_SIGN + CSS_COMMENT_CALL_NAME,
	("css", "css/calc_parenthesized_sum_glued.out"): SCSS_UNIT_SIGN + CSS_COMMENT_CALL_NAME,
	("css", "css/call_division.in"): SCSS_CALL_DIVISION,
	("css", "css/comment_selector_condition.in"): (*[SCSS_SELECTOR_NAME] * 13, *SCSS_COMMENT_DESCENDANTS),
	("css", "css/comment_selector_condition.out"): (*[SCSS_SELECTOR_NAME] * 13,),
	# CSS Syntax 4.3.4 の関数トークンは識別子の直後に開括弧を取る
	("css", "css/comment_value_paren.in"): (
		(
			"(call_expression (function_name) (comment) (arguments (plain_value)))",
			"(plain_value) (comment) (parenthesized_value (plain_value))"
		),
	) * 2,
	("css", "css/front_matter.in"): CSS_FRONT_MATTER_CLASS,
	("css", "css/front_matter.out"): CSS_FRONT_MATTER_CLASS,
	("css", "css/front_matter_type_selector.in"): CSS_FRONT_MATTER_TYPE,
	("css", "css/front_matter_type_selector.out"): CSS_FRONT_MATTER_TYPE,
	("css", "css/prelude_quoted_group.in"): CSS_PRELUDE_QUOTED_GROUP,
	("css", "css/prelude_quoted_group.out"): CSS_PRELUDE_QUOTED_GROUP,
	("scss", "scss/attached_comparison.in"): SCSS_ATTACHED_COMPARISON,
	("scss", "scss/blank_general_at_rule.in"): SCSS_PRELUDE_SLASH,
	("scss", "scss/blank_general_at_rule.out"): SCSS_PRELUDE_SLASH,
	("scss", "scss/front_matter.in"): SCSS_FRONT_MATTER_COMMENT,
	("scss", "scss/front_matter.out"): SCSS_FRONT_MATTER_COMMENT,
	("scss", "scss/word_operator_narrow.in"): SCSS_WORD_OPERATOR,
	("scss", "scss/word_operator_narrow.out"): SCSS_WORD_OPERATOR,
	("html", "html/error_split_tag_name.in"): HTML_DOTTED_TAG_NAME,
	("html", "html/error_split_tag_name.out"): HTML_DOTTED_TAG_NAME,
	("html", "html/implicit_close_slash_tail.in"): HTML_NONVOID_BODY,
	("html", "html/implicit_close_slash_tail.out"): HTML_NONVOID_BODY,
	("html", "html/nonvoid_self_closing.in"): HTML_NONVOID_INLINE,
	("html", "html/nonvoid_self_closing.out"): HTML_NONVOID_INLINE,
	("html", "html/nonvoid_unquoted_tail_spaces.in"): HTML_NONVOID_UNQUOTED,
	("html", "html/nonvoid_unquoted_tail_spaces.out"): HTML_NONVOID_UNQUOTED,
	("html", "html/frameset_foreign_noframes.in"): HTML_FRAMESET_NOFRAMES,
	("html", "html/frameset_foreign_noframes.out"): HTML_FRAMESET_NOFRAMES,
	("html", "html/frameset_after_noframes.in"): HTML_FRAMESET_NOFRAMES,
	("html", "html/frameset_after_noframes.out"): HTML_FRAMESET_NOFRAMES,
	("html", "html/frameset_hidden_input_noframes.in"): HTML_FRAMESET_NOFRAMES,
	("html", "html/frameset_hidden_input_noframes.out"): HTML_FRAMESET_NOFRAMES,
	("html", "html/frameset_template_noframes.in"): HTML_FRAMESET_NOFRAMES,
	("html", "html/frameset_template_noframes.out"): HTML_FRAMESET_NOFRAMES,
	("html", "html/frameset_body_template_noframes.in"): HTML_FRAMESET_NOFRAMES,
	("html", "html/frameset_body_template_noframes.out"): HTML_FRAMESET_NOFRAMES,
	("html", "html/frameset_svg_template_noframes.in"): HTML_FRAMESET_NOFRAMES,
	("html", "html/frameset_svg_template_noframes.out"): HTML_FRAMESET_NOFRAMES,
	("html", "html/comment_in_place.in"): HTML_TEXT_CONTENT_COMMENTS,
	("html", "html/comment_in_place.out"): HTML_TEXT_CONTENT_COMMENTS,
	("html", "html/raw_content_tags.in"): HTML_TEXT_CONTENT_TAGS,
	("html", "html/raw_content_tags.out"): HTML_TEXT_CONTENT_TAGS,
	("html", "html/verbatim_content.in"): HTML_TEXT_CONTENT_VERBATIM,
	("html", "html/verbatim_content.out"): HTML_TEXT_CONTENT_VERBATIM,
	("html", "html/optional_end_tags.in"): HTML_OPTIONAL_END_TAGS,
	("html", "html/optional_end_tags.out"): HTML_OPTIONAL_END_TAGS,
	("java", "java/error_class_body_statement.in"): JAVA_CLASS_BODY_STATEMENT,
	("java", "java/error_class_body_statement.out"): JAVA_CLASS_BODY_STATEMENT,
	("java", "java/error_keyword_name.in"): JAVA_RESERVED_NAMES,
	("java", "java/error_keyword_name.out"): JAVA_RESERVED_NAMES,
	# 限定した上位型の参照で，予約語 `super` を型名の一部と読む誤読の訂正 (JLS 15.13)
	("java", "java/paren_forms.out"): (
		(
			"(method_reference (scoped_type_identifier (type_identifier) (type_identifier)) (identifier))",
			"(method_reference (identifier) (super) (identifier))"
		),
	),
	("python", "python/annotation_forms.in"): PYTHON_TYPE_CALL_ASSIGNMENTS,
	("python", "python/annotation_forms.out"): PYTHON_TYPE_CALL_ASSIGNMENTS,
	("c", "c/label_control_body.out"): (
		(
			"(if_statement condition: (parenthesized_expression (identifier)) consequence: " +
			"(case_statement (expression_statement) (return_statement)))",
			"(if_statement condition: (parenthesized_expression (identifier)) consequence: " +
			"(case_statement (expression_statement))) (return_statement)"
		),
	),
	("c", "c/return_explicit.in"): C_FUNCTION_TYPE_SIZEOF,
	("c", "c/return_explicit.out"): C_FUNCTION_TYPE_SIZEOF,
	("c", "c/stringize_macro_argument.in"): C_FUNCTION_TYPE_MACRO_ARGUMENTS,
	("c", "c/stringize_macro_argument.out"): C_FUNCTION_TYPE_MACRO_ARGUMENTS,
	("c", "c/paren_forms.in"): (
		(
			"(cast_expression type: (type_descriptor type: (type_identifier) declarator: " +
			"(abstract_function_declarator parameters: (parameter_list))) value: (parenthesized_expression (number_literal)))",
			"(call_expression function: (parenthesized_expression (call_expression function: (identifier) " +
			"arguments: (argument_list))) arguments: (argument_list (number_literal)))"
		),
		*[C_POSTFIX_UPDATE] * 2
	),
	("cpp", "cpp/nested_template_closers.in"): (*CPP_NESTED_CLOSERS, *CPP_NESTED_CLOSERS_DENSE),
	("cpp", "cpp/nested_template_spacing.in"): CPP_NESTED_SPACING,
	("cpp", "cpp/nested_template_spacing.out"): CPP_NESTED_SPACING,
	("c-sharp", "csharp/directive_control_body_head.in"): CSHARP_BRANCH_HEADS,
	("c-sharp", "csharp/directive_control_body_head.out"): CSHARP_BRANCH_HEADS,
	("c-sharp", "csharp/directive_list_branches.in"): CSHARP_BRANCH_LISTS,
	("c-sharp", "csharp/directive_list_branches.out"): CSHARP_BRANCH_LISTS,
	("c-sharp", "csharp/directive_symbol_comment.in"): CSHARP_DIRECTIVE_SYMBOL_COMMENTS,
	("c-sharp", "csharp/directive_symbol_comment.out"): CSHARP_DIRECTIVE_SYMBOL_COMMENTS,
	# 型の宣言の本体の後の `;` は，後続の空文でなく宣言の末尾である（C# 言語仕様 15.2.1）
	("c-sharp", "csharp/coverage_union_unsafe_label_forms.in"): ((" (empty_statement)", ""),),
	("c-sharp", "csharp/detached_else_host.in"): CSHARP_DETACHED_ELSE_HOSTS,
	("c-sharp", "csharp/detached_else_host.out"): CSHARP_DETACHED_ELSE_HOSTS,
	("c-sharp", "csharp/directive_line_rest_close.in"): CSHARP_DIRECTIVE_LINE_REST,
	("c-sharp", "csharp/directive_line_rest_close.out"): CSHARP_DIRECTIVE_LINE_REST,
	("c-sharp", "csharp/pattern_constant_operand_paren.in"): (CSHARP_WHEN_NAME,),
	("c-sharp", "csharp/pattern_constant_operand_paren.out"): (
		(
			"(range_expression (is_expression left: (identifier) right: (identifier)) (identifier))",
			"(is_pattern_expression expression: (identifier) pattern: (constant_pattern (range_expression (identifier) (identifier))))"
		),
	),
	("c-sharp", "csharp/pattern_constant_operator.in"): (*CSHARP_CONSTANT_CHAINS, CSHARP_SLICE_PRODUCT),
	("c-sharp", "csharp/pattern_constant_operator.out"): (*CSHARP_CONSTANT_CHAINS, CSHARP_SLICE_PRODUCT),
	("c-sharp", "csharp/pattern_logical_operand.in"): CSHARP_CONSTANT_CHAINS[2:3],
	("c-sharp", "csharp/pattern_logical_operand.out"): CSHARP_CONSTANT_CHAINS[2:3],
	("c-sharp", "csharp/pattern_type_argument_follower.in"): (*[CSHARP_TUPLE_PATTERN] * 2, CSHARP_RELATIONAL_SLICE),
	("c-sharp", "csharp/pattern_type_argument_follower.out"): (*[CSHARP_TUPLE_PATTERN] * 2, CSHARP_RELATIONAL_SLICE),
	("c-sharp", "csharp/query_operand_paren.in"): CSHARP_QUERY_CLAUSES,
	("swift", "swift/range_operand_forms.in"): SWIFT_POSTFIX_RANGE,
	("swift", "swift/range_operand_forms.out"): SWIFT_POSTFIX_RANGE,
	("swift", "swift/comment_expression_operator_anchors.out"): (
		(
			SWIFT_DECLARATION + "(additive_expression lhs: (simple_identifier) (multiline_comment) rhs: (integer_literal))) " +
			SWIFT_DECLARATION + "(additive_expression lhs: (postfix_expression target: (simple_identifier) operation: (bang)) " +
			"(multiline_comment) (multiline_comment) rhs: (integer_literal)))",
			SWIFT_DECLARATION + "(simple_identifier)) " + "(multiline_comment) " + "(prefix_expression target: (integer_literal)) " +
			SWIFT_DECLARATION + "(additive_expression lhs: (postfix_expression target: (simple_identifier) operation: (bang)) " +
			"(multiline_comment) (multiline_comment) rhs: (integer_literal)))"
		),
	),
	# 型の合成を，左から結合する並びとして読む
	**{
		("swift", "swift/composition_chain_narrow" + suffix): (
			(
				"(protocol_composition_type (user_type (type_identifier)) (protocol_composition_type (user_type (type_identifier)) (protocol_composition_type (user_type (type_identifier)) (user_type (type_identifier)))))",
				"(protocol_composition_type (protocol_composition_type (protocol_composition_type (user_type (type_identifier)) (user_type (type_identifier))) (user_type (type_identifier))) (user_type (type_identifier)))"
			),
		) for suffix in (".in", ".out")
	},
	# ディレクティブの閉括弧の後のコメントを，本文に含めずに分けて読む
	("swift", "swift/comment_operator_lexical_directive_function.in"):
	(("(multiplicative_expression lhs: (simple_identifier))", "(multiline_comment)"),),
	("swift", "swift/comment_operator_lexical_directive_function.out"):
	(("(statements (diagnostic) ", "(statements (diagnostic) (comment) "),),
	("swift", "swift/comment_operator_lexical_directive_comment.in"):
	(("(multiplicative_expression lhs: (simple_identifier))", "(multiline_comment)"),),
	("swift", "swift/comment_operator_lexical_directive_comment.out"):
	(("(source_file (diagnostic) ", "(source_file (diagnostic) (comment) "),),
	("swift", "swift/comment_operator_lexical_directive_comment_quote.in"):
	(("(multiplicative_expression lhs: (simple_identifier))", "(multiline_comment)"),),
	("swift", "swift/comment_operator_lexical_directive_comment_quote.out"):
	(("(source_file (diagnostic) ", "(source_file (diagnostic) (comment) "),),
	("swift", "swift/infix_operator_next_line.out"): SWIFT_PREFIX_OPERATOR_LINES,
	("swift", "swift/ternary_trailing_lambda.in"): (
		*SWIFT_OPERAND_CLOSURES,
		# 見出の呼出に続く末尾クロージャーは，改行とコメントの後の波括弧でなく直後の波括弧で，後の波括弧は本体である（swiftc の構文木で確認）
		(
			"(call_expression (if_statement condition: (simple_identifier) (statements (call_expression (simple_identifier) (call_suffix "
			"(value_arguments))))) (multiline_comment) (call_suffix (lambda_literal (statements (call_expression (simple_identifier) "
			"(call_suffix (value_arguments)))))))",
			"(if_statement condition: (call_expression (simple_identifier) (call_suffix (lambda_literal (statements (call_expression "
			"(simple_identifier) (call_suffix (value_arguments))))) (multiline_comment))) (statements (call_expression (simple_identifier) "
			"(call_suffix (value_arguments)))))"
		)
	),
	("swift", "swift/ternary_trailing_lambda.out"): (*SWIFT_OPERAND_CLOSURES, SWIFT_OPERAND_CLOSURES[1]),
	("swift", "swift/comment_directive_chain_branch.in"): (SWIFT_MEMBER_LINE_BRANCH,),
	("swift", "swift/comment_directive_end_apart.in"): (
		*[("(directive))) (multiline_comment)) (control_transfer", "(directive) (multiline_comment)))) (control_transfer")] * 2,
		*[("(directive))) (multiline_comment)))", "(directive)) (multiline_comment))))")] * 2
	),
	("swift", "swift/comment_directive_end_apart.out"):
	tuple([("(directive))) (multiline_comment)) (control_transfer", "(directive) (multiline_comment)))) (control_transfer")] * 2),
	("swift", "swift/lambda_attribute_next_line.in"): (*SWIFT_CLOSURE_ATTRIBUTE_LINES, *[SWIFT_CLOSURE_ATTRIBUTE_LINES[1]] * 2),
	("swift", "swift/lambda_attribute_next_line.out"):
	(*SWIFT_CLOSURE_ATTRIBUTE_LINES[:2], *[SWIFT_CLOSURE_ATTRIBUTE_LINES[1]] * 2),
	("swift", "swift/optional_expression_statement.in"):
	(*SWIFT_EXPRESSION_STATEMENTS, *[SWIFT_TUPLE_UNWRAP] * 4, SWIFT_LINE_END_UNWRAP, SWIFT_LONG_UNWRAP),
	("swift", "swift/optional_expression_statement.out"):
	(*SWIFT_EXPRESSION_STATEMENTS, SWIFT_TUPLE_UNWRAP, SWIFT_LINE_END_UNWRAP, SWIFT_LONG_UNWRAP, SWIFT_STATEMENT_UNWRAP),
	("swift", "swift/comment_inline_before_scope_closer.in"):
	(*[SWIFT_CALL_TAIL_COMMENT] * 4, SWIFT_CASE_TAIL_COMMENT, SWIFT_RESULT_TAIL_COMMENT),
	("swift", "swift/comment_multiline_before_closer.in"): (SWIFT_CALL_TAIL_COMMENT,),
	("swift", "swift/comment_after_directive_end.in"): (SWIFT_DIRECTIVE_TAIL_COMMENT,),
	("swift", "swift/comment_after_empty_body.in"): (SWIFT_LOOP_TAIL_COMMENT,),
	("swift", "swift/declaration_split_comment.in"): (*[SWIFT_ARGUMENT_TAIL_COMMENT] * 3, SWIFT_VALUE_TAIL_COMMENT),
	("swift", "swift/postfix_optional_narrow.out"): (
		*SWIFT_MEMBER_UNWRAPS,
		# 末尾の宣言の `???` は，同じ形に読む前の `?!` より先に訂正する
		(SWIFT_POSTFIX_MARKS[0] + "))", SWIFT_NAME_MEMBER + "))"),
		SWIFT_POSTFIX_MARKS,
		SWIFT_UNSAFE_COLLECTION
	),
	("swift", "swift/return_control.in"): SWIFT_TOP_LEVEL_RETURNS,
	("swift", "swift/prefix_operator_comment_gap.in"): (
		*SWIFT_PREFIX_SLASHES,
		(
			"(call_expression (multiplicative_expression lhs: (prefix_expression operation: (custom_operator) target: (simple_identifier))) " +
			"(call_suffix (lambda_literal (statements (boolean_literal)))))",
			"(prefix_expression operation: (bang) (multiline_comment) target: (lambda_literal (statements (boolean_literal))))"
		)
	),
	("swift", "swift/prefix_operator_comment_gap.out"): SWIFT_PREFIX_SLASHES,
	("rust", "rust/attribute_inner_file_head.in"): (RUST_SPACED_INNER_ATTRIBUTE,),
	("rust", "rust/error_keyword_statement_start.in"): RUST_LET_RANGE_LEFT,
	("rust", "rust/error_keyword_statement_start.out"): RUST_LET_RANGE_LEFT,
	("rust", "rust/paren_value_type_control_roles.in"): RUST_PREFIX_RANGES,
	("rust", "rust/paren_value_type_control_roles.out"): RUST_PREFIX_RANGES,
	("rust", "rust/jump_value_tail_paren.in"): RUST_JUMP_VALUE_PARENS_INPUT,
	("rust", "rust/jump_value_tail_paren.out"): RUST_JUMP_VALUE_PARENS,
	("rust", "rust/paren_open_range_operand.out"): RUST_OPEN_RANGE_PREFIX_OPERANDS,
	("typescript", "typescript/misread_generic_await.out"): (
		(
			"(binary_expression left: (binary_expression left: (await_expression (identifier)) " +
			f"right: (unary_expression argument: {IMPORT_CALL})) " +
			"right: (parenthesized_expression (sequence_expression (number) (number))))",
			"(await_expression (call_expression function: (identifier) " +
			f"type_arguments: (type_arguments {IMPORT_QUERY}) arguments: (arguments (number) (number))))"
		),
	),
	("typescript", "typescript/instantiation_paren_binary.in"): TYPESCRIPT_INSTANTIATION_REPLACEMENTS,
	("typescript", "typescript/instantiation_paren_binary.out"): TYPESCRIPT_INSTANTIATION_REPLACEMENTS + (
		(
			TYPESCRIPT_INSTANTIATION.format("(unary_expression argument: (identifier))"),
			f"(unary_expression argument: {TYPESCRIPT_INSTANTIATED_NAME})"
		),
	),
	("tsx", "typescriptreact/paren_forms.out"): TYPESCRIPT_CAST_REPLACEMENTS,
	("ruby", "ruby/method_body_constant_error.in"): RUBY_METHOD_CONSTANT_ASSIGNMENTS,
	("ruby", "ruby/method_body_constant_error.out"): RUBY_METHOD_CONSTANT_ASSIGNMENTS,
	("ruby", "ruby/method_parameter_constant_error.in"): RUBY_METHOD_PARAMETER_ASSIGNMENTS,
	("ruby", "ruby/method_parameter_constant_error.out"): RUBY_METHOD_PARAMETER_ASSIGNMENTS,
	("ruby", "ruby/method_heredoc_constant_error.in"): RUBY_METHOD_HEREDOC_ASSIGNMENTS,
	("ruby", "ruby/heredoc_block_continuation.in"): RUBY_HEREDOC_CONTINUATION,
	("ruby", "ruby/heredoc_crlf.in"): RUBY_HEREDOC_AFTER_STRING,
	("ruby", "ruby/heredoc_crlf.out"): RUBY_HEREDOC_AFTER_STRING,
	("ruby", "ruby/heredoc_forms.in"): (
		*RUBY_BODY_COMMANDS,
		(
			"(binary left: (identifier) right: (unary operand: (constant))) (identifier) (constant) (identifier))",
			"(call method: (identifier) arguments: (argument_list (heredoc_beginning))) (heredoc_body (heredoc_content) (heredoc_end)) (identifier))"
		)
	),
	("ruby", "ruby/heredoc_forms.out"): RUBY_BODY_COMMANDS,
	("ruby", "ruby/heredoc_nested_interpolation.in"): RUBY_QUOTED_NESTED_HEREDOCS,
	("ruby", "ruby/heredoc_nested_interpolation.out"): RUBY_ESCAPED_NESTED_HEREDOCS,
	("ruby", "ruby/method_heredoc_constant_error.out"): RUBY_METHOD_HEREDOC_ASSIGNMENTS,
	("ruby", "ruby/range_regex_end.in"): RUBY_RANGE_REGEXES,
	("ruby", "ruby/range_regex_end.out"): (
		(
			RUBY_MISREAD_RANGE.format(
				RUBY_MISREAD_RANGE.format(RUBY_MISREAD_RANGE.format("(identifier)", "(yield)"), "(identifier)"),
				RUBY_RANGE_ASSIGNMENTS[0]
			),
			" ".join(
				(*(RUBY_RANGE_REGEX.format(begin) for begin in ("(identifier)", "(yield)", "(identifier)")), RUBY_RANGE_ASSIGNMENTS[1])
			)
		),
		RUBY_RANGE_REGEXES[1]
	),
	("ruby", "ruby/shift_operator_spacing.in"): RUBY_SHIFT_OPERATORS,
	("ruby", "ruby/sign_attached_number_receiver.in"): RUBY_SPLAT_NUMBER_RECEIVER,
	("ruby", "ruby/sign_attached_number_receiver.out"): RUBY_SPLAT_NUMBER_RECEIVER,
	("ruby", "ruby/argument_lead_operator.in"): (RUBY_JUMP_VALUE_PARENS["return", RUBY_INTEGER_CALL],),
	("ruby", "ruby/jump_value_paren_comment.in"):
	(RUBY_JUMP_VALUE_PARENS["next", "(identifier) (comment)"], RUBY_JUMP_VALUE_PARENS["break", "(comment) (identifier)"]),
	("ruby", "ruby/jump_value_paren_space.in"): (
		*RUBY_JUMP_VALUE_TAILS[:3],
		*[RUBY_JUMP_VALUE_PARENS[jump, RUBY_NEGATION] for jump in ("next", "break", "return")],
		RUBY_JUMP_VALUE_PARENS["return", f"(unary operand: {RUBY_INTEGER_CALL})"],
		RUBY_JUMP_VALUE_PARENS["return", RUBY_NAME_SUM]
	),
	("ruby", "ruby/parameter_delimiter_forms.in"): (*RUBY_JUMP_VALUE_TAILS[3:], RUBY_JUMP_VALUE_PARENS["next", "(identifier)"])
}

# 文法の拡張に依らない構文木の保存を検査する対象
GRAMMARS: dict[str, tuple[str, str]] = {
	"c": ("c/src", "PrepareC.mjs"),
	"cpp": ("cpp/src", "PrepareCpp.mjs"),
	"c-sharp": ("c-sharp/src", "PrepareCSharp.mjs"),
	"java": ("java/src", "PrepareJava.mjs"),
	"go": ("go/src", "PrepareGo.mjs"),
	"rust": ("rust/src", "PrepareRust.mjs"),
	"kotlin": ("kotlin/src", "PrepareKotlin.mjs"),
	"swift": ("swift/src", "PrepareSwift.mjs"),
	"php": ("php/php/src", "PreparePhp.mjs"),
	"javascript": ("javascript/src", "PrepareJavascript.mjs"),
	"typescript": ("typescript/typescript/src", "PrepareTypescript.mjs"),
	"tsx": ("typescript/tsx/src", "PrepareTypescript.mjs"),
	"ruby": ("ruby/src", "PrepareRuby.mjs"),
	"python": ("python/src", "PreparePython.mjs"),
	"html": ("html/src", "PrepareHtml.mjs"),
	"scss": ("scss/src", "PrepareScss.mjs")
}

# 文法の登録名と違う，`dumpast` が文法を選ぶ拡張子
EXTENSIONS: dict[str, str] = {
	"c-sharp": "cs",
	"rust": "rs",
	"kotlin": "kt",
	"javascript": "js",
	"typescript": "ts",
	"python": "py",
	"ruby": "rb"
}

# 文法と，其の文法で読むゴールデンテストのディレクトリー
GOLDEN_GRAMMARS: tuple[tuple[str, str], ...] = (
	("c", "c"),
	("cpp", "cpp"),
	("cpp", "h"),
	("c-sharp", "csharp"),
	("java", "java"),
	("go", "go"),
	("rust", "rust"),
	("kotlin", "kotlin"),
	("swift", "swift"),
	("php", "php"),
	("javascript", "javascript"),
	("javascript", "javascriptreact"),
	("typescript", "typescript"),
	("tsx", "typescriptreact"),
	("ruby", "ruby"),
	("python", "python"),
	("html", "html"),
	("css", "css"),
	("scss", "scss")
)

def corpus_cases(text: str) -> Iterator[tuple[str, str]]:
	"""コーパスの見出と入力を取得し，不完全なテストケースを拒否する
	見出の後の `:error` の属性行は，期待の木を書かずにエラーを含む事だけを期待するテストケースを示す
	コーパスの文字数 L に対して O(L)
	引数：
		text: コーパスの全テキスト
	戻値：
		見出と入力の並び
	送出例外：
		ValueError: 見出又は期待の区切が欠ける場合
	"""
	# 見出と入力の対応の検査
	markers: list[re.Match[str]] = list(re.finditer(r"^={3,}[^\S\r\n]*\r?$", text, re.M))
	if not markers or len(markers) % 2:
		raise ValueError("corpus header is missing or incomplete")
	for opening, closing, following in zip(markers[0::2], markers[1::2], [*markers[2::2], None]):
		header: str = text[opening.end():closing.start()].strip()
		end: int = following.start() if following else len(text)
		body: str = text[closing.end():end]
		separator: re.Match[str]|None = re.search(r"^-{3,}[^\S\r\n]*\r?$", body, re.M)
		error_only: bool = ":error" in [line.strip() for line in header.splitlines()[1:]]
		if not header or separator is None or not error_only and not body[separator.end():].strip():
			raise ValueError("corpus input or expectation is missing: " + header)
		yield header, body[:separator.start()].strip("\r\n") + "\n"

def fold_element_layers(tree: str) -> str:
	"""S 式の連続した要素の開始と終了の層を各１層に畳み，ネストの深さだけが異なる木を同じ形にする
	S 式の長さ L に対して O(L)
	引数：
		tree: 名前と属性の無い要素の層を持つ S 式
	戻値：
		連続した層を畳んだ S 式
	"""
	# 連続した開始の層の畳込
	tree = re.sub(r"(\(element \(start_tag \(tag_name\)\) )+", r"\1", tree)
	# 連続した終了の層を畳んだ S 式の返戻
	return re.sub(r"( \(end_tag \(tag_name\)\)\))+", r"\1", tree)

def sexpression(binary: pathlib.Path, source: str, grammar: str, spans: bool = False) -> str:
	"""指定した文法の S 式又は全ノードの列を，解析の実行結果から取得する
	パーサーの処理量 P と出力長 L に対して O(P+L)
	引数：
		binary: 元又は拡張した文法をリンクした `dumpast`
		source: コーパスの入力
		grammar: 解析する文法
		spans: 無名のトークンとフィールド・範囲も比較するか
	戻値：
		パーサーが返した S 式又は全ノードの列
	送出例外：
		OSError: 子プロセスを起動出来ない場合
		RuntimeError: パーサーが失敗又は空の出力を返した場合
	"""
	# 独立したパーサーでの構文木の取得
	tree: str = dump_source(binary, ("--spans" if spans else "--sexp",), source, EXTENSIONS.get(grammar, grammar)).strip()
	if not tree:
		raise RuntimeError(f"{binary}: parser returned no tree")
	# 入力を加工しないパーサーの木の返戻
	return tree

def dropped_text(binary: pathlib.Path, source: str, grammar: str) -> str:
	"""構文木の葉に含まれない，空白以外の文字の並びを取得する
	パーサーの処理量 P・入力長 L・ノード数 N に対して O(P+L+N)
	引数：
		binary: 文法をリンクした `dumpast`
		source: パーサーへ渡す入力
		grammar: 解析する文法
	戻値：
		葉に含まれない文字の並び（全てが葉に在れば空）
	送出例外：
		OSError: 子プロセスを起動出来ない場合
		RuntimeError: パーサーが失敗又は空の出力を返した場合
	"""
	# 葉の範囲の空白への置換
	nodes: list[list] = [json.loads(line) for line in sexpression(binary, source, grammar, True).splitlines()]
	text: bytearray = bytearray(source, "UTF-8")
	for index, (depth, _, _, start, end, _) in enumerate(nodes):
		if index + 1 == len(nodes) or nodes[index + 1][0] <= depth:
			text[start:end] = b" " * (end - start)
	# 残った文字の返戻
	return b"".join(text.split()).decode("UTF-8", "replace")

def html_outputs(formatter: pathlib.Path, sources: list[str]) -> Iterator[tuple[str, str]]:
	"""HTML の入力を纏めて整形し，入力の順の整形結果と通知の本文を返す
	入出力の総文字数 L・整形の処理量 P に対して O(L+P)
	引数：
		formatter: フォーマッターの実行ファイル
		sources: HTML の本文の並び
	戻値：
		整形結果と，改行で繋いだ通知（失敗は `Error: ` の行）の反復
	送出例外：
		OSError: 一時ファイルを読書き出来ないか，フォーマッターを起動出来ない場合
	"""
	# １回の起動の時間の上限に収まる件数毎の整形
	for start in range(0, len(sources), 100):
		for result in format_batch(str(formatter), [source.encode("UTF-8") for source in sources[start:start + 100]], "html", ()):
			# １入力の整形結果と通知の返戻
			yield result.output.decode("UTF-8"), "\n".join(result.messages)
	# 終了
	return

def html_lexical_reading(original: pathlib.Path, source: str) -> list[list]:
	"""元の文法に HTML の既存のトークンの拡張（本文の単独の `&`，`<`，`>` と XML 宣言）を当てた文法の全ノードの列を，元の文法の木から作る
	トークンの拡張を使う原文を元の文法が同じ範囲の本文・コメントと読む置換で解析し，置換した本文を拡張の本文のトークンへ分け，コメントを XML 宣言とする
	パーサーの処理量 P と出力長 L に対して O(P+L)
	引数：
		original: 元の文法をリンクした `dumpast`
		source: トークンの拡張を `HTML_LEXICAL_PIECES` の原文で本文・文書の先頭に持つ入力
	戻値：
		範囲を含む全ノードの列
	送出例外：
		OSError: 子プロセスを起動出来ない場合
		RuntimeError: パーサーが失敗又は空の出力を返した場合
	"""
	# 拡張のトークンを使う原文の置換
	masked: str = source
	for piece, replacement in HTML_LEXICAL_PIECES:
		masked = masked.replace(piece, replacement)
	# 各位置より前で置換した文字の累計（ノードの範囲の置換の有無を定数時間で判定する）
	changed: list[int] = [0, *itertools.accumulate(letter != replaced for letter, replaced in zip(source, masked))]
	nodes: list[list] = []
	for node in (json.loads(line) for line in sexpression(original, masked, "html", True).splitlines()):
		depth, named, kind, start, end, field = node
		if kind == "comment" and source.startswith("<?xml", start):
			node = [depth, named, "xml_declaration", start, end, field]
		elif kind == "text" and changed[end] > changed[start]:
			# 置換した本文の範囲の，拡張の本文のトークン毎のノード
			nodes.extend(
				[depth, named, kind, match.start(), match.end(), field] for match in HTML_LEXICAL_TEXT.finditer(source, start, end)
			)
			continue
		nodes.append(node)
	# トークンの拡張を当てた木の全ノードの返戻
	return nodes

def has_open_if_assignment_target(spans: str) -> bool:
	"""代入の左辺の `if` の式で，最後の本体がブロックでない物（本体が後の代入を取り込む読み）を持つかを返す
	Kotlin の文法では波括弧で始まらない本体（後置のラムダを持つ呼出，ネストした `if` の式を含む）は代入を含む文を取り込む為，
	左辺の `if` の式は最後の本体がブロックの物だけが正しい読み
	全ノードの列の行数 L に対して O(L)
	引数：
		spans: `dumpast` の `--spans` の全ノードの列
	戻値：
		最後の本体がブロックでない左辺の `if` の式が在れば真
	"""
	rows: list[list] = [json.loads(line) for line in spans.splitlines() if line.startswith("[")]
	for idx, row in enumerate(rows):
		if row[1] != "N" or row[2] != "directly_assignable_expression":
			continue
		for at in range(idx + 1, len(rows)):
			if rows[at][0] <= row[0]:
				break
			if rows[at][0] != row[0] + 1 or rows[at][1] != "N" or rows[at][2] != "if_expression":
				continue
			# `if` の式の直下の最後の本体と，其の最初の子が開波括弧か
			last: int = -1
			for inner in range(at + 1, len(rows)):
				if rows[inner][0] <= rows[at][0]:
					break
				if rows[inner][0] == rows[at][0] + 1 and rows[inner][2] == "control_structure_body":
					last = inner
			# ブロックは開波括弧で始まり，同じ段の閉波括弧で終わる
			parts: list[list] = []
			for inner in range(last + 1 if last > -1 else len(rows), len(rows)):
				if rows[inner][0] <= rows[last][0]:
					break
				if rows[inner][0] == rows[last][0] + 1:
					parts.append(rows[inner])
			if not parts or parts[0][2] != "{" or parts[-1][2] != "}" or parts[-1][3] == parts[-1][4]:
				# 最後の本体が後の代入を取り込む左辺の `if` の式の返戻
				return True
	# 左辺の `if` の式の最後の本体が全てブロックの場合の偽の返戻
	return False

def has_bodiless_for(spans: str) -> bool:
	"""見出の閉括弧で終わり，本体も空の本体の `;` も持たない Kotlin の `for` の文を持つかを返す
	全ノードの列の行数 L に対して O(L)
	引数：
		spans: `dumpast` の `--spans` の全ノードの列
	戻値：
		本体も空の本体も持たない `for` の文が在れば真
	"""
	# 深さ毎の，直前のノードが `for` の文なら其の終わりの位置
	ends: dict[int, int|None] = {}
	for line in spans.splitlines():
		if not line.startswith("["):
			continue
		depth, _, kind, _, end, _ = json.loads(line)
		if kind == ")" and ends.get(depth - 1) == end:
			# 見出の閉括弧で終わる `for` の文の返戻
			return True
		ends[depth] = end if kind == "for_statement" else None
	# 全ての `for` の文が本体か空の本体を持つ場合の偽の返戻
	return False

def read_golden_text(path: pathlib.Path) -> str:
	"""構文木の比較用に，入力の BOM が示すエンコーディングで本文を読む
	製品のエンコーディングの受理条件とは分離し，改行と本文を保持する
	BOM も無く UTF-8 として不正な入力は，各上位バイトを１文字の不透明な文字として読む
	バイト数 B に対して O(B)
	引数：
		path: 入力又は手期待のパス
	戻値：
		BOM を除いた本文
	送出例外：
		OSError: ファイルを読み込めない場合
		UnicodeDecodeError: UTF-16, UTF-32 の BOM を持つ入力が其のエンコーディングとして不正な場合
	"""
	# UTF-16 と接頭辞が重なる UTF-32 を先に識別する
	data: bytes = path.read_bytes()
	encoding: str = (
		"UTF-32" if
		data.startswith((b"\xff\xfe\x00\x00", b"\x00\x00\xfe\xff")) else
		"UTF-16" if data.startswith((b"\xff\xfe", b"\xfe\xff")) else "UTF-8-SIG"
	)
	try:
		# 本文と改行を保持したテキストの返戻
		return data.decode(encoding)
	except UnicodeDecodeError:
		if encoding != "UTF-8-SIG":
			raise
	# 上位バイトを１文字ずつ識別子にも読める文字へ対応させたテキストの返戻
	return "".join(chr(0X400 + byte - 0X80) if byte > 0X7F else chr(byte) for byte in data)

def replace_declared(replacements: tuple[tuple[str, str], ...], tree: str) -> str|None:
	"""宣言した訂正を S 式又は入力へ順に適用する
	訂正の数 R・本文の長さ L に対して O(RL)
	引数：
		replacements: 元の部分と訂正した部分の組（同じ組を並べた数を，元の部分の出現数とする）
		tree: 元の文法の S 式又は入力
	戻値：
		訂正した本文（元の部分の出現数が宣言と異なれば `None`）
	"""
	for (old, new), count in collections.Counter(replacements).items():
		if tree.count(old) != count:
			# 訂正する形が宣言した出現数と異なる場合の返戻
			return None
		tree = tree.replace(old, new)
	# 訂正した全文の返戻
	return tree

def parse_sexpression(tree: str) -> list:
	"""S 式を，フィールドの名前・種類・子の並びの組のネストへ変換する
	S 式の長さ L に対して O(L)
	引数：
		tree: パーサーが返した S 式
	戻値：
		根の組
	"""
	# 開いたノードの積上と，直前に読んだフィールドの名前
	root: list = ["", "", []]
	stack: list[list] = [root]
	field: str = ""
	for part in re.findall(r"\"[^\"]*\"|'[^']*'|[()]|[^\s()]+", tree):
		if part == "(":
			node: list = [field, "", []]
			stack[-1][2].append(node)
			stack.append(node)
			field = ""
		elif part == ")":
			stack.pop()
		elif part.endswith(":"):
			field = part
		else:
			stack[-1][1] = " ".join(filter(None, (stack[-1][1], part)))
	# 根のノードの組の返戻
	return root[2][0]

def name_tuple(node: list) -> list:
	"""分解する変数の指定の並びを，ネストした並びも含めて名前の組へ変換する
	ノード数 N に対して O(N)
	引数：
		node: 変数の指定の並びの組
	戻値：
		名前の組の組
	"""
	# ネストした並びを変換した組の返戻
	return [
		node[0],
		"tuple_pattern",
		[name_tuple(child) if child[1] == "parenthesized_variable_designation" else child for child in node[2]]
	]

def fold_csharp_node(node: list) -> list[list]:
	"""上流と製品の文法で表し方だけが違う C# のノードを，子から順に共通の形へ変換する
	条件付前処理は両者が読む最初の枝の本体だけを残し，他の枝と指示の行を除く
	ノード数 N に対して O(N)
	引数：
		node: フィールドの名前・種類・子の並びの組
	戻値：
		元のノードの位置に置く組の並び
	"""
	# 子を変換し，連続するコメントを１つに纏めた並び
	field, kind, parts = node
	if kind.startswith("preproc_if"):
		parts = list(itertools.takewhile(lambda part: part[0] != "alternative:", parts))
	children: list[list] = []
	for part in parts:
		for child in fold_csharp_node(part):
			if not (child[1] == "comment" and children and children[-1][1] == "comment"):
				children.append(child)
	names: list[str] = [child[1] for child in children]
	if kind == "documentation_comment":
		# 連続する `///` の行を纏めたコメントの返戻
		return [[field, "comment", []]]
	if kind in ("preproc_elif", "preproc_else", "preproc_endif"):
		# 上流が本体を読まない枝と，枝を閉じる行の除去
		return []
	if kind.startswith("preproc_if"):
		# 最初の枝の本体の返戻
		return [[child[0] or field, *child[1:]] for child in children if child[0] != "condition:"]
	if kind in ("declaration_header", "global_statement"):
		# 製品の文法が分ける宣言の見出の中身と，枝の本体に置く形に合わせた最上位の文の返戻
		return children
	if kind == "if_statement":
		# 枝の中の分岐の条件は，前処理の条件と分ける為の条件の節を除いて，枝の外の条件と同じ形にする
		children = [part for child in children for part in (child[2] if child[1] == "condition_clause" else [child])]
		# `else` の節だけを包む条件付前処理の後に在る `else` の節は，包んだ `if` の文の節である
		clauses: list[list] = [child for child in children if child[1].endswith(("_statement", "block"))][1:]
		for outer, inner in itertools.pairwise(clauses):
			inner[0] = "alternative:"
			outer[2].append(inner)
			children.remove(inner)
		for clause in clauses[:1]:
			clause[0] = "alternative:"
		# 文の後の指示の行とコメントは，文の外へ置く
		tail: list[list] = []
		while children[-1][1] == "comment" or children[-1][1].startswith("preproc_"):
			tail.insert(0, children.pop())
		# 文と，後に続く指示の行の返戻
		return [[field, kind, children], *tail]
	if kind == "parenthesized_pattern" and names == ["constant_pattern"]:
		# 括弧で囲む定数と，定数を囲む括弧のパターンを同じ形にした定数パターンの返戻
		return [[field, "constant_pattern", [["", "parenthesized_expression", children[0][2]]]]]
	if kind == "verbatim_string_literal":
		# 中の引用符を分けない逐語的文字列の返戻
		return [[field, kind, []]]
	if kind == "file_scoped_namespace_declaration":
		# 宣言の行だけを持つ名前空間と，後に続く宣言の並びの返戻
		return [[field, kind, children[:1]], *children[1:]]
	if kind == "declaration_expression" and names[-1:] == ["parenthesized_variable_designation"]:
		# 分解する変数の型と名前の組の返戻
		return [children[0], [field, *name_tuple(children[1])[1:]]]
	if kind == "assignment_expression" and names[1:2] == ["tuple_pattern"] and children[0][0] == "type:":
		# 分解に依る変数の宣言の返戻
		return [
			[field, "variable_declaration", [children[0], ["", "variable_declarator", [["", *child[1:]] for child in children[1:]]]]]
		]
	if kind == "expression_statement" and names[:1] == ["variable_declaration"]:
		kind = "local_declaration_statement"
	if kind == "conditional_access_expression" and not names[-1].endswith("_binding_expression"):
		# `null` 条件のアクセスの後の鎖の左端の束縛
		binding: list = children[-1]
		while not binding[1].endswith("_binding_expression"):
			binding = next(child for child in binding[2] if child[1] != "comment")
		inner: list = [children[0], ["", *binding[1:]]]
		binding[1:] = kind, inner
		# 束縛迄のアクセスを左端に置いた鎖の返戻
		return [[field, *children[-1][1:]]]
	# 子だけを変換したノードの返戻
	return [[field, kind, children]]

def common_csharp_tree(tree: str) -> str:
	"""上流と製品の C# の S 式を，表し方だけの違いを除いた共通の形の S 式へ変換する
	S 式の長さ L に対して O(L)
	引数：
		tree: 上流又は製品の文法の S 式
	戻値：
		共通の形の S 式
	"""
	def render(node: list) -> str:
		"""組を S 式へ戻す
		ノード数 N に対して O(N)
		引数：
			node: フィールドの名前・種類・子の並びの組
		戻値：
			S 式
		"""
		# フィールドの名前と子を持つ S 式の返戻
		return (node[0] and node[0] + " ") + "(" + " ".join([node[1], *map(render, node[2])]) + ")"
	# 根を変換した S 式の返戻
	return render(fold_csharp_node(parse_sexpression(tree))[0])

def php_extras(source_dir: pathlib.Path) -> frozenset[str]:
	"""上流の文法から，文のフィールドに属さない名前付の規則を取得する
	文法のファイルの長さ L に対して O(L)
	引数：
		source_dir: プロジェクトのルート
	戻値：
		構文の間に現れる規則の名前の集合
	送出例外：
		OSError: 文法のファイルを読めない場合
		ValueError: 文法の JSON が不正な場合
	"""
	path: pathlib.Path = source_dir / "vendor" / ("tree-sitter-" + GRAMMARS["php"][0]) / "grammar.json"
	# 文法が指定した規則の名前の返戻
	return frozenset(rule["name"] for rule in json.loads(path.read_text(encoding="UTF-8"))["extras"] if rule["type"] == "SYMBOL")

def upstream_php_tree(tree: str, extras: frozenset[str]) -> str:
	"""代替構文の反復の本体を，上流の文法の各文にフィールドを付ける形へ戻す
	S 式の長さ L に対して O(L)
	引数：
		tree: 拡張した文法の S 式
		extras: 文のフィールドに属さない規則の名前
	戻値：
		各文の順と子を保った上流の形の S 式
	"""
	parts: list[str] = []
	def append_node(node: list) -> None:
		"""反復の本体のフィールドを各文へ移し，子の順に S 式を加える
		部分木の S 式の長さ L に対して O(L)
		引数：
			node: フィールドの名前・種類・子の並びの組
		"""
		field, kind, children = node
		parts.append((field and field + " ") + "(" + kind)
		for child in children:
			if kind == "for_statement" and child[:2] == ["body:", "colon_block"]:
				for item in child[2]:
					# 上流の文法の `extras` は文のフィールドを持たない
					parts.append(" " if item[1] in extras else " body: ")
					append_node(item)
			else:
				parts.append(" ")
				append_node(child)
		parts.append(")")
		# 終了
		return
	append_node(parse_sexpression(tree))
	# 本体の囲みを戻した木の返戻
	return "".join(parts)

def compared_trees(
	original: pathlib.Path,
	extended: pathlib.Path,
	source: str,
	grammar: str,
	extras: frozenset[str] = frozenset()
) -> tuple[str, str]:
	"""同じ入力を元と拡張した文法で解析し，表し方だけの違いを除いた木の対を返す
	PHP は代替構文の反復の本体を，元の文法の各文にフィールドを付ける形へ戻す
	C# は製品の扱う木の形へ戻す拡張を持つ為，エラーの無い木を共通の形へ変換する
	C++ はメンバーへのポインターの宣言子を，製品の読みに揃える
	パーサーの処理量 P と S 式の総長 S に対して O(P+S)
	引数：
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
		source: 解析する入力
		grammar: 解析する文法
		extras: 本体のフィールドを各文に戻す文法で，文の間に現れる規則の名前
	戻値：
		元の文法と拡張した文法の S 式
	送出例外：
		OSError: 子プロセスを起動出来ない場合
		RuntimeError: パーサーが失敗又は空の出力を返した場合
	"""
	trees: list[str] = [sexpression(binary, source, grammar) for binary in (original, extended)]
	if grammar == "php" and "body: (colon_block" in trees[1] and not ERROR_NODE.search(trees[1]):
		trees[1] = upstream_php_tree(trees[1], extras)
	if grammar == "c-sharp":
		trees = [tree if ERROR_NODE.search(tree) else common_csharp_tree(tree) for tree in trees]
	elif grammar == "cpp":
		trees = [CPP_MEMBER_POINTER.sub(r"name: (pointer_declarator \1(identifier)", tree) for tree in trees]
	# 元と拡張した文法の木の返戻
	return trees[0], trees[1]

def is_allowed_change(key: tuple[str, str, str], before: str, after: str) -> bool:
	"""同一の木，又は許可表の完全に一致する変更かを照合する
	S 式の長さ L に対して O(L)
	引数：
		key: 文法・コーパスの相対パス・見出
		before: 元の文法の S 式
		after: 拡張した文法の S 式
	戻値：
		保存又は意図した変更であれば真
	"""
	# 同一性又は限定した許可との一致の返戻
	return (
		before == after or ALLOWED_CHANGES.get(key) == (before, after) or
		key in ALLOWED_CORPUS_REPLACEMENTS and replace_declared(ALLOWED_CORPUS_REPLACEMENTS[key], before) == after
	)

def is_newly_accepted(before: str, after: str) -> bool:
	"""元の文法が拒んだ入力を，拡張後だけ正常に受理したかを判定する
	S 式の総長 L に対して O(L)
	引数：
		before: 同じ ABI で生成した元の文法の S 式
		after: 拡張した文法の S 式
	戻値：
		元の木だけにエラーノード又は欠落が在れば真
	"""
	# 拡張前後の受理範囲の差の返戻
	return bool(ERROR_NODE.search(before)) and not ERROR_NODE.search(after)

def is_allowed_golden_change(key: tuple[str, str], before: str, after: str) -> bool:
	"""宣言した誤読の訂正と，残りの全文の保存を照合する
	S 式の長さ L に対して O(L)
	引数：
		key: 文法・ゴールデンテストの相対パス
		before: 元の文法の S 式
		after: 拡張した文法の S 式
	戻値：
		保存又は限定した訂正であれば真
	"""
	# 宣言した期待の変更の照合
	if before == after:
		# 同一の木の返戻
		return True
	if key in ALLOWED_GOLDEN_TREES:
		# 宣言した木の全文との一致の返戻
		return after == ALLOWED_GOLDEN_TREES[key]
	if key in ALLOWED_GOLDEN_REPLACEMENTS:
		# 訂正した部分以外を含む全文の同一性の返戻
		return replace_declared(ALLOWED_GOLDEN_REPLACEMENTS[key], before) == after
	if key not in ALLOWED_GOLDEN_PREFIXES:
		# 宣言の無い変更の場合の返戻
		return False
	old, new = ALLOWED_GOLDEN_PREFIXES[key]
	# 先頭の訂正と，後続の全文の同一性の返戻
	return before.startswith(old) and after == new + before[len(old):]

def kotlin_misreading_problem(original: pathlib.Path, extended: pathlib.Path, source: str, plain: str) -> str|None:
	"""元の文法が誤って読む Kotlin の形を持つ入力を，誤読の無い期待と照合する
	入力の長さ L・解析量 P・構文木の長さ S に対して O(L+P+S)
	引数：
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
		source: 元の文法がエラー無で読む入力
		plain: 元の文法の S 式
	戻値：
		違反の説明（違反が無ければ空文字列，誤読する形を持たない入力は `None`）
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
	"""
	# 元の文法が代入を名前で始まる分解宣言と読む入力は，拡張後に其の読みが無く為る事だけを確かめる
	after: str = sexpression(extended, source, "kotlin")
	if KOTLIN_NAME_DESTRUCTURING.search(plain):
		# 残った誤読の説明の返戻
		return "destructuring misread kept" if KOTLIN_NAME_DESTRUCTURING.search(after) or ERROR_NODE.search(after) else ""
	# 元の文法が最後の本体がブロックでない `if` を代入の左辺と読む入力は，拡張後に其の読みが無く為る事だけを確かめる
	# 最後の本体がブロックの `if` の式の左辺 (`if(c) { a } += 1`) は正しい読みで，既存の木の保持で照らす
	before: str = sexpression(original, source, "kotlin", True)
	spans: str = sexpression(extended, source, "kotlin", True)
	if KOTLIN_IF_ASSIGNMENT_TARGET.search(plain) and has_open_if_assignment_target(before):
		# 残った誤読の説明の返戻
		return "assignment target misread kept" if has_open_if_assignment_target(spans) or ERROR_NODE.search(after) else ""
	# 元の文法がラベルとアノテーションの後の `while` を名前と読む入力は，ラベルを除いた形の木へラベルを足した木と照合する
	unlabelled, labels = KOTLIN_LABEL_BEFORE_ANNOTATION.subn("", source)
	if labels:
		unlabelled_tree: str = sexpression(original, unlabelled, "kotlin")
		expected: str = unlabelled_tree.replace("(annotated_expression ", "(label) (annotated_expression ")
		# ラベルを足した木と異なる場合の説明の返戻
		return (
			f"labelled annotation changed, expected: {expected}" if
			unlabelled_tree.count("(annotated_expression ") != labels or after != expected else
			""
		)
	# 元の文法が `for` の本体と空の本体の `;` を文の外と読む入力は，拡張後に其の読みが無く為る事だけを確かめる
	if has_bodiless_for(before):
		# 残った誤読の説明の返戻
		return "loop body misread kept" if has_bodiless_for(spans) or ERROR_NODE.search(after) else ""
	# 誤読する形を持たない事の返戻
	return None

# 上流が固定の綴りを名前付の葉に畳んだ規則と，拡張で無名の子に持つ綴り
FIXED_TOKEN_CHILDREN: dict[str, dict[str, frozenset[str]]] = {
	"swift": {
		"nil_literal": frozenset(("nil",)),
		"simple_identifier": frozenset(("any", "macro", "some", "yield")),
		"super_expression": frozenset(("super",)),
		"type_identifier": frozenset(("macro",))
	}
}

# 上流が葉に残さない綴りへ，拡張で付ける無名の葉（診断のディレクティブの本文と，名前を求める位置の予約語）
ADDED_TOKEN_LEAVES: dict[str, frozenset[str]] = {"swift": frozenset(("diagnostic_text", "keyword"))}

def expected_spans(grammar: str, source: str, spans: str) -> str:
	"""上流の全ノードの列に，拡張で復元する固定の綴りの子を加える
	入力の長さ L に対して O(L)
	引数：
		grammar: 文法名
		source: 解析した入力
		spans: 上流の `dumpast` の `--spans` の全ノードの列
	戻値：
		拡張後に要求する全ノードの列
	"""
	# 文法毎の固定の綴りの取得
	children: dict[str, frozenset[str]] = FIXED_TOKEN_CHILDREN.get(grammar, {})
	if not children:
		# 復元する子の無い文法は元の列を保つ
		return spans
	# 無名の子は親と同じ範囲の直下に１つだけ置く
	rows: list[str] = []
	data: bytes = source.encode("UTF-8", "surrogateescape")
	for line in spans.splitlines():
		rows.append(line)
		if not line.startswith("["):
			continue
		depth, kind, name, start, end, _ = json.loads(line)
		if kind == "N" and (word := data[start:end].decode("UTF-8", "replace")) in children.get(name, ()):
			rows.append(json.dumps([depth + 1, "U", word, start, end, ""], separators=(",", ":")))
	# 復元した子を含む全ノードの列の返戻
	return "\n".join(rows)

def without_added_leaves(grammar: str, spans: str) -> str:
	"""拡張した文法の全ノードの列から，拡張で付ける無名の葉を除く
	入力の長さ L に対して O(L)
	引数：
		grammar: 文法名
		spans: 拡張した `dumpast` の `--spans` の全ノードの列
	戻値：
		上流の列と照合する全ノードの列
	"""
	# 文法毎の無名の葉の種類の取得
	names: frozenset[str] = ADDED_TOKEN_LEAVES.get(grammar, frozenset())
	# 付けた葉を除いた全ノードの列の返戻
	return "\n".join(
		line for line in spans.splitlines() if not line.startswith("[") or json.loads(line)[1:3] not in [["U", name] for name in names]
	)

def verify_goldens(source_dir: pathlib.Path, original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""元の文法が正常に読むゴールデンテストの入力と期待の木を，宣言した誤読の訂正を除いて全文で保存する事を確認する
	ファイル数 F・パスの最大長 D・入力の総長 L・解析量 P・S 式の総長 S に対して O(F D log(F+1)+L+P+S)
	引数：
		source_dir: ゴールデンテストの入力と期待を持つ作業ツリー
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		照合した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗，又はゴールデンテストの入力が欠ける場合
		UnicodeDecodeError: 入力の BOM が示すエンコーディングとして不正な場合
	"""
	# 文法とゴールデンテストのディレクトリーの対毎の照合
	count: int = 0
	failures: int = 0
	used: set[tuple[str, ...]] = set()
	root: pathlib.Path = source_dir / "test_data/golden"
	extras: frozenset[str] = php_extras(source_dir)
	for grammar, language in GOLDEN_GRAMMARS:
		paths: list[pathlib.Path] = sorted(path for path in (root / language).glob("*") if path.suffix in (".in", ".out"))
		if not paths:
			raise RuntimeError("missing golden inputs: " + language)
		for path in paths:
			key: tuple[str, str] = grammar, path.relative_to(root).as_posix()
			# エンコーディングを判定した本文と，元のバイト列の儘の本文の双方を渡す
			for source in dict.fromkeys((read_golden_text(path), path.read_bytes().decode("UTF-8", "surrogateescape"))):
				before, after = compared_trees(original, extended, source, grammar, extras)
				if ERROR_NODE.search(before):
					continue
				count += 1
				if key in REJECTED_INPUTS and ERROR_NODE.search(after):
					used.add(key)
					continue
				problem: str|None = (
					kotlin_misreading_problem(original, extended, source, before) if
					grammar == "kotlin" and key not in ALLOWED_GOLDEN_REPLACEMENTS else
					None
				)
				if problem is None:
					problem = "" if is_allowed_golden_change(key, before, after) else "tree changed"
					if before != after and not problem:
						used.add(key)
					# 無名のトークン・フィールド・範囲も保つ文法では，全ノードの列も照合する
					if (
						before == after and grammar in ("kotlin", "swift") and
						expected_spans(grammar, source, sexpression(original, source, grammar, True)) !=
						without_added_leaves(grammar, sexpression(extended, source, grammar, True))
					):
						problem = "token or range changed"
				if problem:
					failures += 1
					print(f"FAIL golden {problem}:", path, "\nbefore:", before, "\nafter:", after)
	for key in sorted(
		(
			ALLOWED_GOLDEN_PREFIXES.keys() | ALLOWED_GOLDEN_REPLACEMENTS.keys() | ALLOWED_GOLDEN_TREES.keys() |
			{key for key in REJECTED_INPUTS if len(key) == 2}
		) - used
	):
		failures += 1
		print("FAIL unused golden allowance:", key)
	# 既存の木を照合した結果の返戻
	return count, failures

def verify_c_family_inputs(original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""無名の幅指定の役割と，C, C++ の既存の正常な形の木を照合する
	入力の総長 L・解析量 P・S 式の総長 S に対して O(L+P+S)
	引数：
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗した場合
	"""
	# 型・名前・幅の文法上の役割から手で定めた構文木
	cases: tuple[tuple[str, str], ...] = (
		("int : 0;", "type: (primitive_type) declarator: (bitfield_clause (number_literal))"),
		("unsigned : 5;", "type: (sized_type_specifier) declarator: (bitfield_clause (number_literal))"),
		("unsigned : count;", "type: (sized_type_specifier) declarator: (bitfield_clause (identifier))"),
		(
			"unsigned : (1 + 1);",
			"type: (sized_type_specifier) declarator: (bitfield_clause (parenthesized_expression " +
			"(binary_expression left: (number_literal) right: (number_literal))))"
		),
		(
			"unsigned : 1 ? 2 : 3;",
			"type: (sized_type_specifier) declarator: (bitfield_clause (conditional_expression " +
			"condition: (number_literal) consequence: (number_literal) alternative: (number_literal)))"
		),
		(
			"unsigned alpha : 3, : 5, beta : 1, : 0;",
			"type: (sized_type_specifier) declarator: (field_identifier) (bitfield_clause (number_literal)) " +
			"declarator: (bitfield_clause (number_literal)) declarator: (field_identifier) (bitfield_clause (number_literal)) " +
			"declarator: (bitfield_clause (number_literal))"
		)
	)
	count: int = 0
	failures: int = 0
	for grammar in "c", "cpp":
		for declaration, fields in cases:
			source: str = "struct Box { " + declaration + " };\n"
			expected: str = (
				"(translation_unit (struct_specifier name: (type_identifier) body: (field_declaration_list " + "(field_declaration " + fields +
				"))))"
			)
			after: str = sexpression(extended, source, grammar)
			count += 1
			if after != expected:
				failures += 1
				print("FAIL unnamed bitfield:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
		# 属性は宣言又は宣言子へ所属させ，幅指定の式へ取り込まない
		attribute: str = "(attribute_declaration (attribute name: (identifier)))"
		attributed_cases: tuple[tuple[str, str], ...]
		if grammar == "c":
			attributed_cases = (
				("[[maybe_unused]] unsigned : 1;", attribute + " type: (sized_type_specifier) declarator: (bitfield_clause (number_literal))"),
			)
		else:
			attributed: str = "declarator: (attributed_declarator " + attribute + " declarator: (bitfield_clause (number_literal)))"
			multiple: str = (
				"declarator: (attributed_declarator " + attribute + " " + attribute + " declarator: (bitfield_clause (number_literal)))"
			)
			attributed_cases = (
				(
					"unsigned : 1, [[maybe_unused]] : 2;",
					"type: (sized_type_specifier) declarator: (bitfield_clause (number_literal)) " + attributed
				),
				("unsigned [[maybe_unused]]: 2;", "type: (sized_type_specifier) " + attributed),
				(
					"unsigned : 1, [[maybe_unused]] [[deprecated]] : 2;",
					"type: (sized_type_specifier) declarator: (bitfield_clause (number_literal)) " + multiple
				),
				("unsigned [[maybe_unused]] [[deprecated]]: 2;", "type: (sized_type_specifier) " + multiple)
			)
		for declaration, fields in attributed_cases:
			source = "struct Box { " + declaration + " };\n"
			expected = (
				"(translation_unit (struct_specifier name: (type_identifier) body: (field_declaration_list " + "(field_declaration " + fields +
				"))))"
			)
			after = sexpression(extended, source, grammar)
			count += 1
			if after != expected:
				failures += 1
				print("FAIL unnamed bitfield attributes:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
		# 複合文の末尾では文を伴わない名前付ラベルを読む（C23・C++23）
		label: str = "(labeled_statement label: (statement_identifier))"
		for body, tree in (
			("e:", label),
			("e: f:", f"(labeled_statement label: (statement_identifier) {label})"),
			("[[maybe_unused]] e:", f"(attributed_statement {attribute} {label})"),
			("e: /* end */", f"{label} (comment)"),
			("\n#if A\ne:\n#endif\n", f"(preproc_if condition: (identifier) {label})")
		):
			source = "void f() {" + body + "}\n"
			after = sexpression(extended, source, grammar)
			count += 1
			if ERROR_NODE.search(after) or f"body: (compound_statement {tree})" not in after:
				failures += 1
				print("FAIL trailing label:", grammar, source.strip(), "\nafter:", after)
		# 節の文列の終端も複合文の終端と同じく，単独の本体では後続の文を要求する
		for body, ending in (
			("case 0: e:", label),
			("default: [[maybe_unused]] e:", f"(attributed_statement {attribute} {label})"),
			("default: g(); e: f:", f"(labeled_statement label: (statement_identifier) {label})")
		):
			source = "void f() { switch(0) {" + body + "} g(); }\n"
			after = sexpression(extended, source, grammar)
			count += 1
			if ERROR_NODE.search(after) or "(case_statement " not in after or ending + "))) (expression_statement" not in after:
				failures += 1
				print("FAIL trailing case label:", grammar, source, after)
		for (
			source,
			prefix
		) in ("typedef __declspec(align(16)) int I;", "type_definition"), ("enum __declspec(deprecated(\"a\")) E{A};", "enum_specifier"):
			after = sexpression(extended, source + " int next;\n", grammar)
			count += 1
			if ERROR_NODE.search(after) or f"({prefix} (ms_declspec_modifier (identifier) (argument_list " not in after:
				failures += 1
				print("FAIL type modifier:", grammar, source, after)
		source = "void f(int a) { if(a) beta: }\n"
		after = sexpression(extended, source, grammar)
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL missing labelled body:", grammar, source, after)
		# 同じコロンを持つ名前付フィールド・通常の宣言・ラベル・節・条件式の木の保存
		for source in (
			"struct Box { unsigned alpha : 3, beta : 1; int count, total; };\n",
			"struct Box { unsigned alpha [[maybe_unused]] : 3; };\n",
			"struct Box { unsigned [[maybe_unused]] alpha : 3; };\n",
			"struct Box { unsigned __attribute__((aligned(1))) alpha : 2; };\n",
			"void alpha(int count) { label: switch(count) { case 1: break; default: break; } }\n",
			"int alpha(int count) { return count ? 1 : 2; }\n",
			"int alpha(int count) { return count ^ 1; }\n"
		):
			before: str = sexpression(original, source, grammar)
			after = sexpression(extended, source, grammar)
			count += 1
			if before != after or ERROR_NODE.search(after):
				failures += 1
				print("FAIL existing field or colon changed:", grammar, source.strip(), "\nbefore:", before, "\nafter:", after)
		# ビットフィールドの名前の後の属性の並びの読み
		source = "struct Box { unsigned alpha [[maybe_unused]] [[deprecated]] : 3; };\n"
		after = sexpression(extended, source, grammar)
		count += 1
		if replace_declared((C_REPEATED_ATTRIBUTES["attribute"],), sexpression(original, source, grammar)) != after:
			failures += 1
			print("FAIL repeated declarator attributes:", grammar, source.strip(), "\nafter:", after)
		# 幅又は通常の宣言子が欠ける形を，拡張の枝で受理しない
		for source in "struct Box { unsigned :; };\n", "struct Box { unsigned = 1; };\n", "struct Box { int * : 1; };\n":
			after = sexpression(extended, source, grammar)
			count += 1
			if not ERROR_NODE.search(after):
				failures += 1
				print("FAIL missing field syntax accepted:", grammar, source.strip(), "\nafter:", after)
		# 関数の宣言子の後の条件付前処理の各枝の本体・宣言の区切は，本体を持つ枝が在れば定義の本体として読む
		for source in (
			"int *alpha(void)\n#ifdef A\n{ return 0; }\n#elif B\n{ return 0; }\n#endif\n",
			"int alpha(int count)\n#if A\n#if B\n{ return 1; }\n#else\n{ return 2; }\n#endif\n#else\n{ return 3; }\n#endif\n",
			"int alpha(int count)\n#if A\n{ return 1; }\n#else\n{ return 2; }\nint beta;\n#endif\n",
			"int alpha(int count)\n#if A\n;\n#else\n{ return 2; }\n#endif\n",
			"int alpha(int count)\n#if A\n;\n#elif B\n;\n#else\n{ return 2; }\n#endif\n",
			"int (alpha)(int count)\n#if A\n{ return 1; }\n#else\n{ return 2; }\n#endif\n",
			"int (*alpha(void))(int)\n#if A\n{ return 0; }\n#else\n;\n#endif\n",
			"int (*alpha(void))[3]\n#if A\n{ return 0; }\n#else\n{ return 0; }\n#endif\n"
		):
			after = sexpression(extended, source, grammar)
			count += 1
			if ERROR_NODE.search(after) or not re.search(r"\(function_definition .*body: \(preproc_if(?:def)? ", after):
				failures += 1
				print("FAIL conditional function body unread:", grammar, source.strip(), "\nafter:", after)
		# 本体を持つ枝が無い形（全ての枝が `;`，`#else` の無い `;`，関数へのポインターの変数）は，定義でなく宣言として読み，枝の先頭を定義と同じ本体の場の条件付前処理に置く
		for source in (
			"int alpha(int count)\n#if A\n;\n#elif B\n;\n#else\n;\n#endif\n",
			"int alpha(void)\n#if A\n;\n#endif\n",
			"int alpha(int count)\n#if A\n#ifdef B\n;\n#endif\n#else\n;\n#endif\n",
			"int (*alpha)(int)\n#if A\n;\n#else\n;\n#endif\nint (*beta)(int);\n"
		):
			after = sexpression(extended, source, grammar)
			count += 1
			if (
				ERROR_NODE.search(after) or "function_definition" in after or
				not re.match(r"\(translation_unit \(declaration .*body: \(preproc_if(?:def)? ", after)
			):
				failures += 1
				print("FAIL conditional function declaration misread:", grammar, source.strip(), "\nafter:", after)
		# C の旧形式の定義は，仮引数の宣言の並びの後の条件付前処理を本体として読む
		if grammar == "c":
			source = "int alpha(count)\nint count;\n#if A\n{ return count; }\n#else\n;\n#endif\n"
			after = sexpression(extended, source, grammar)
			count += 1
			if ERROR_NODE.search(after) or not re.search(r"\(function_definition .*\(declaration .*body: \(preproc_if ", after):
				failures += 1
				print("FAIL old style conditional body unread:", grammar, source.strip(), "\nafter:", after)
			# 全ての枝が `;` の旧形式は C の構文に無い（仮引数の宣言の並びは定義だけが持つ）為，定義とも宣言とも読まない
			source = "int alpha(count)\nint count;\n#if A\n;\n#else\n;\n#endif\n"
			after = sexpression(extended, source, grammar)
			count += 1
			if not ERROR_NODE.search(after) or "function_definition" in after:
				failures += 1
				print("FAIL old style conditional declaration accepted:", grammar, source.strip(), "\nafter:", after)
		# C++ の各枝の先頭には，C++ の構文が関数の宣言子の後に置ける物（初期化子の並びと本体・関数の `try` ブロック・既定・削除の節・純粋仮想の節・初期化子と，其の前の仮想指定子・`requires` 節・契約の指定）を置く
		if grammar == "cpp":
			for source in (
				"K::K()\n#ifdef A\n: a(1) {}\n#else\n{}\n#endif\n",
				"K::K(int x)\n#if A\ntry : a(x) {} catch(...) {}\n#elif B\n: a(x) {}\n#else\n= default;\n#endif\n",
				"int alpha(int count)\n#if A\ntry { return count; } catch(...) { return 0; }\n#else\n{ return 0; }\n#endif\n",
				"struct K {\n\tK()\n#if A\n\t: a(1) {}\n#else\n\t= delete;\n#endif\n\tint f()\n#ifdef A\n\ttry {} catch(...) {}\n#else\n\t= 0;\n#endif\n};\n",
				"void alpha()\n#if A\n= delete;\n#else\n{}\n#endif\n",
				"int alpha(int count)\n#if A\n: a(1) {}\n#else\n{ return 0; }\n#endif\nint beta;\n",
				"int alpha(int count)\n#if A\ntry : a(1) {} catch(...) {}\n#else\n{ return 0; }\n#endif\n",
				"int alpha(int count)\n#if A\n= 0;\n#else\n{ return 0; }\n#endif\n",
				"int alpha()\n#if A\n= 1;\n#else\n{ return 0; }\n#endif\n",
				"int alpha()\n#if A\n= default;\n#else\n{ return 0; }\n#endif\n",
				"K::K()\n#if A\n= 0;\n#else\n{}\n#endif\n",
				"struct K {\n\tK()\n#if A\n\t= 0;\n#else\n\t{}\n#endif\n\tint f()\n#if A\n\t= 1;\n#else\n\t{ return 0; }\n#endif\n};\n",
				"struct K {\n\tvoid f()\n#if A\n\toverride {}\n#else\n\toverride final;\n#endif\n};\n",
				"template <class T> void alpha(T x)\n#if A\nrequires true {}\n#else\nrequires true;\n#endif\n",
				"int alpha(int x)\n#if A\npre(x > 0) { return x; }\n#else\npre [[a]] (x > 0) post(r: r > 0);\n#endif\n",
				"int alpha()\n#if A\n= delete(\"reason\");\n#else\n{ return 0; }\n#endif\n",
				"struct K {\n\toperator int()\n#if A\n\t= delete;\n#else\n\t{ return 0; }\n#endif\n};\n",
				"K::operator int()\n#if A\n= default;\n#else\n{ return 0; }\n#endif\n"
			):
				after = sexpression(extended, source, grammar)
				count += 1
				if ERROR_NODE.search(after) or not re.search(r"\(function_definition .*body: \(preproc_if(?:def)? ", after):
					failures += 1
					print("FAIL conditional definition tail unread:", grammar, source.strip(), "\nafter:", after)
			# 純粋仮想の節・`;` だけの枝のメンバー関数とコンストラクターは，宣言として読む
			for source, kind in (
				("struct K {\n\tvirtual int f()\n#if A\n\t= 0;\n#else\n\t= 0;\n#endif\n};\n", "field_declaration"),
				("struct K {\n\tvirtual int f()\n#if A\n\t= 0;\n#else\n\toverride;\n#endif\n};\n", "field_declaration"),
				("struct K {\n\tint f()\n#if A\n\toverride final;\n#else\n\toverride = 0;\n#endif\n};\n", "field_declaration"),
				("int alpha()\n#if A\npre(true) post(r: r > 0);\n#else\n;\n#endif\n", "declaration"),
				("K::K()\n#if A\n;\n#else\n;\n#endif\n", "declaration")
			):
				after = sexpression(extended, source, grammar)
				count += 1
				if ERROR_NODE.search(after) or "function_definition" in after or not re.search(r"\(" + kind + r" .*body: \(preproc_if ", after):
					failures += 1
					print("FAIL conditional member declaration misread:", grammar, source.strip(), "\nafter:", after)
			# 名前空間の有効範囲・変換関数の定義も，クラスの中のメンバー関数の定義と同じ既定・削除の節を本体の位置に読む（元の文法は `= delete` の被演算子の欠落として読む）
			for source in (
				"void alpha() = delete;\n",
				"template<> void alpha<int>() = delete;\n",
				"int *beta(int count) = delete;\n",
				"K::operator int() = delete;\n",
				"struct K { operator int() = delete; };\n",
				"K::operator int() = default;\n"
			):
				after = sexpression(extended, source, grammar)
				count += 1
				if ERROR_NODE.search(after) or not re.search(r"\(function_definition .*\((?:default|delete)_method_clause\)", after):
					failures += 1
					print("FAIL namespace scope deleted definition unread:", grammar, source.strip(), "\nafter:", after)
			# C++26 の削除の理由 (`= delete("reason");`) は，括弧の式を被演算子とする `delete` 式でなく削除の節の文字列として読む
			signature: str = "(function_definition type: (primitive_type) declarator: (function_declarator declarator: "
			for source, expected in (
				(
					"void alpha() = delete(\"reason\");\n",
					"(translation_unit " + signature + "(identifier) parameters: (parameter_list)) " +
					"(delete_method_clause (string_literal (string_content)))))"
				),
				(
					"struct K { void alpha() = delete(\"reason\"); };\n",
					"(translation_unit (struct_specifier name: (type_identifier) body: (field_declaration_list " + signature +
					"(field_identifier) parameters: (parameter_list)) (delete_method_clause (string_literal (string_content)))))))"
				)
			):
				after = sexpression(extended, source, grammar)
				count += 1
				if after != expected:
					failures += 1
					print("FAIL deleted definition reason misread:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
			# 予約語の `default` を初期化子・代入の右辺の名前と読む元の文法の誤読は，クラスの中のメンバー関数の定義と同じ既定の定義の節へ訂正する
			qualified: str = "declarator: (qualified_identifier scope: (namespace_identifier) name: "
			for source, expected in (
				(
					"int alpha() = default;\n",
					"(translation_unit (function_definition type: (primitive_type) declarator: (function_declarator declarator: (identifier) " +
					"parameters: (parameter_list)) (default_method_clause)))"
				),
				(
					"K::K() = default;\n",
					"(translation_unit (function_definition declarator: (function_declarator " + qualified + "(identifier)) " +
					"parameters: (parameter_list)) (default_method_clause)))"
				),
				(
					"K::~K() = default;\n",
					"(translation_unit (function_definition declarator: (function_declarator " + qualified + "(destructor_name (identifier))) " +
					"parameters: (parameter_list)) (default_method_clause)))"
				),
				(
					"struct A { friend bool operator==(A, A) = default; };\n",
					"(translation_unit (struct_specifier name: (type_identifier) body: (field_declaration_list (friend_declaration " +
					"(function_definition type: (primitive_type) declarator: (function_declarator declarator: (operator_name) parameters: " +
					"(parameter_list (parameter_declaration type: (type_identifier)) (parameter_declaration type: (type_identifier)))) " +
					"(default_method_clause))))))"
				)
			):
				after = sexpression(extended, source, grammar)
				count += 1
				if after != expected:
					failures += 1
					print("FAIL defaulted definition misread:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
			# 関数でない宣言子の既定・削除の初期化子と，式文の `delete` 式は，元の文法の木を保存する
			for source in "int alpha = default;\n", "int beta = delete;\n", "void alpha() { delete (\"reason\"); }\n":
				before = sexpression(original, source, grammar)
				after = sexpression(extended, source, grammar)
				count += 1
				if before != after:
					failures += 1
					print("FAIL non function default or delete changed:", grammar, source.strip(), "\nbefore:", before, "\nafter:", after)
		# 関数の宣言子でない宣言子・終端を欠く宣言の後の条件付前処理と，C++ の関数の宣言子の後に無い `try` ブロックは，元の文法の木（エラーの回復を含む）を全文で保存する
		for source in (
			"int alpha\n#if 1\n;\n#endif\n",
			"int alpha = 1 2\n#if A\n;\n#elif B\n;\n#else\n;\n#endif\nint beta;\n",
			"int alpha = 1 2\n#ifdef X\n#define Q 1\n;\n#endif\nint beta;\n",
			"int alpha = 1 2\n#if A\nint beta;\n#endif\n",
			"int alpha(void) {\n\tint beta = 1 2\n#if 1\n\t;\n#endif\n\treturn 0;\n}\n",
			*(
				("extern \"C\" try { g(); } catch(...) { h(); }\n", "struct S {\n\tint a;\n\ttry { g(); } catch(...) { h(); }\n};\n") if
				grammar == "cpp" else
				()
			)
		):
			before = sexpression(original, source, grammar)
			after = sexpression(extended, source, grammar)
			count += 1
			if after != before and (grammar, source, after) not in ALLOWED_RECOVERIES:
				failures += 1
				print("FAIL declaration before conditional changed:", grammar, source.strip(), "\nbefore:", before, "\nafter:", after)
		# 最後の `else` を持たない `if` の直後の条件付前処理は，各枝の先頭と `#endif` の後の `else` の節をエラー無く読む
		value: str = "(parenthesized_expression (identifier))" if grammar == "c" else "(condition_clause value: (identifier))"
		called: str = "(expression_statement (call_expression function: (identifier) arguments: (argument_list)))"
		chain: str = "(if_statement condition: " + value + " consequence: "
		source = (
			"void alpha(int count) {\n\tif(count) beta();\n#if A\n\telse if(count) { beta(); }\n#elif B\n#ifdef D\n\telse beta();\n#endif\n" +
			"#else\n\telse { beta(); }\n\tbeta();\n#endif\n#if A\n\telse if(count) beta();\n#endif\n\telse beta();\n}\n"
		)
		expected = (
			"body: (compound_statement " + chain + called + ") (preproc_if condition: (identifier) (else_clause " + chain +
			"(compound_statement " + called + "))) alternative: (preproc_elif condition: (identifier) (preproc_ifdef name: (identifier) " +
			"(else_clause " + called + ")) alternative: (preproc_else (else_clause (compound_statement " + called + ")) " + called +
			"))) (preproc_if condition: (identifier) (else_clause " + chain + called + "))) " + "(else_clause " + called + ")))"
		)
		after = sexpression(extended, source, grammar)
		count += 1
		if expected not in after or "(ERROR" in after or "(MISSING" in after:
			failures += 1
			print("FAIL else branch:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
		# 前の `if` が条件付前処理の枝の中に在る時も，`#endif` の後の `else` の節をエラー無く読み，後続の文と関数を構文の通りに読む
		source = "void alpha(int count) {\n#if A\n\tif(count) beta();\n#endif\n\telse { beta(); }\n\tbeta();\n}\nint total;\n"
		expected = (
			"body: (compound_statement (preproc_if condition: (identifier) " + chain + called + ")) (else_clause (compound_statement " +
			called + ")) " + called + ")) (declaration type: (primitive_type) declarator: (identifier)))"
		)
		after = sexpression(extended, source, grammar)
		count += 1
		if expected not in after or "(ERROR" in after or "(MISSING" in after:
			failures += 1
			print("FAIL else after branch:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
		# 文字列で始まる隣接文字列の２つ目の項の，マクロの名前
		source = "void alpha(void) { beta(\"a\" TOTAL \"b\", \"c\" TOTAL, TOTAL \"d\"); }\n"
		text: str = "(string_literal (string_content))"
		expected = (
			"(argument_list (concatenated_string " + text + " (identifier) " + text + ") (concatenated_string " + text +
			" (identifier)) (concatenated_string (identifier) " + text + "))"
		)
		after = sexpression(extended, source, grammar)
		count += 1
		if expected not in after or "(ERROR" in after or "(MISSING" in after:
			failures += 1
			print("FAIL adjacent string macro:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
		# 最後の `else` を持つ `if` の後と，`if` の本体を閉じない儘の枝では，枝の先頭の節として読まない
		for source in (
			"void alpha(int count) {\n\tif(count) beta(); else beta();\n#if A\n\telse beta();\n#endif\n}\n",
			"void alpha(int count) {\n\tif(count) {\n\t\tbeta();\n#if A\n\t} else if(count) {\n\t\tbeta();\n#endif\n\t} else beta();\n}\n"
		):
			after = sexpression(extended, source, grammar)
			count += 1
			if "(preproc_if condition: (identifier) (else_clause" in after:
				failures += 1
				print("FAIL else outside branch:", grammar, source.strip(), "\nafter:", after)
		# 指示の行の余分なトークンは指示に含め，同じ行のコメントと次の行の宣言は分ける
		item: str = "(declaration type: (primitive_type) declarator: (identifier))"
		for source, expected in (
			(
				"#ifdef A\nint alpha;\n#else A\nint count;\n#endif A // note\nint total;\n",
				"(translation_unit (preproc_ifdef name: (identifier) " + item + " alternative: (preproc_else (preproc_arg) " + item +
				")) (comment) " + item + ")"
			),
			(
				"#ifdef A\nint alpha;\n#endif A/2 /* note */\nint total;\n",
				"(translation_unit (preproc_ifdef name: (identifier) " + item + ") (comment) " + item + ")"
			)
		):
			after = sexpression(extended, source, grammar)
			count += 1
			if after != expected:
				failures += 1
				print("FAIL directive tail:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
		# 関数形式の呼出の実引数の文字列は，名前に依らず呼出の実引数とする
		strings: str = (
			"(translation_unit (preproc_if condition: (binary_expression left: (call_expression function: (identifier) arguments: " +
			"(argument_list (string_literal (string_content)))) right: (call_expression function: (identifier) arguments: " +
			"(argument_list (string_literal (string_content)) (number_literal))))))"
		)
		for source in (
			"#if __has_include(\"alpha.h\") && CHECK(\"beta\", 1)\n#endif\n",
			"#if __has_embed(\"alpha\") && CHECK(\"beta\", 1)\n#endif\n",
			"#if __has_warning(\"-Walpha\") && CHECK(\"beta\", 1)\n#endif\n",
			"#if __has_include_next(\"alpha.h\") && CHECK(\"beta\", 1)\n#endif\n"
		):
			after = sexpression(extended, source, grammar)
			count += 1
			if after != strings:
				failures += 1
				print("FAIL directive string argument:", grammar, source.strip(), "\nexpected:", strings, "\nafter:", after)
		# 山括弧のヘッダー名は，標準の演算子の実引数だけで読む
		headers: str = (
			"(translation_unit (preproc_if condition: (binary_expression left: (call_expression function: (identifier) arguments: " +
			"(argument_list (system_lib_string))) right: (call_expression function: (identifier) arguments: " +
			"(argument_list (system_lib_string))))))"
		)
		source = "#if __has_include(<alpha/beta.h>) && __has_embed(<count>)\n#endif\n"
		after = sexpression(extended, source, grammar)
		count += 1
		if after != headers:
			failures += 1
			print("FAIL directive header argument:", grammar, source.strip(), "\nexpected:", headers, "\nafter:", after)
		for source in "#if __has_include_next(<alpha.h>)\n#endif\n", "#if CHECK(<alpha.h>)\n#endif\n":
			count += 1
			if not ERROR_NODE.search(after := sexpression(extended, source, grammar)):
				failures += 1
				print("FAIL directive header argument accepted:", grammar, source.strip(), "\nafter:", after)
		for source in (
			"#if defined(__has_include) && defined __has_embed && __has_include\n#endif\n",
			"#if defined(__has_warning) && __has_warning(alpha) || defined __has_include_next || __has_include_next(beta) > 1\n#endif\n"
		):
			before = sexpression(original, source, grammar)
			after = sexpression(extended, source, grammar)
			count += 1
			if before != after:
				failures += 1
				print("FAIL directive operator name changed:", grammar, source.strip(), "\nbefore:", before, "\nafter:", after)
		# 前置専用のマーカーも，型変換・間接参照・更新の既存の役割と結合性を保つ
		pointer: str = "(pointer_expression argument: (identifier))"
		index: str = "index: (number_literal)" if grammar == "c" else "indices: (subscript_argument_list (number_literal))"
		for operand, expected_operand in (
			("`*count", pointer),
			("`&count", pointer),
			("`++count", "(update_expression argument: (identifier))"),
			("`--count", "(update_expression argument: (identifier))"),
			("`++*count", "(update_expression argument: " + pointer + ")"),
			("`--(count)", "(update_expression argument: (parenthesized_expression (identifier)))"),
			("`*count++", "(pointer_expression argument: (update_expression argument: (identifier)))"),
			("`*count[0]", "(pointer_expression argument: (subscript_expression argument: (identifier) " + index + "))")
		):
			cast: str = "(cast_expression type: (type_descriptor type: (type_identifier)) value: " + expected_operand + ")"
			for suffix, expression in ("", cast), (" + 1", "(binary_expression left: " + cast + " right: (number_literal))"):
				source = "void alpha() { (Count)" + operand + suffix + "; }"
				expected = (
					"(translation_unit (function_definition type: (primitive_type) declarator: (function_declarator " +
					"declarator: (identifier) parameters: (parameter_list)) body: (compound_statement (expression_statement " + expression + "))))"
				)
				after = sexpression(extended, source, grammar)
				count += 1
				if after != expected:
					failures += 1
					print("FAIL cast operand marker:", grammar, source, "\nexpected:", expected, "\nafter:", after)
		pointer = "declarator: (abstract_pointer_declarator)"
		if grammar == "c":
			# 呼出の実引数の，式と読めない型名を型として読み，式と読める形は式の儘とする
			for argument, reading in (
				("char *", "(type_descriptor type: (primitive_type) " + pointer + ")"),
				("const char *", "(type_descriptor (type_qualifier) type: (primitive_type) " + pointer + ")"),
				("unsigned long", "(type_descriptor type: (sized_type_specifier))"),
				("struct Box *", "(type_descriptor type: (struct_specifier name: (type_identifier)) " + pointer + ")"),
				("Count *", "(type_descriptor type: (type_identifier) " + pointer + ")"),
				("Count **", "(type_descriptor type: (type_identifier) declarator: (abstract_pointer_declarator " + pointer + "))"),
				("int *total", "(parameter_declaration type: (primitive_type) declarator: (pointer_declarator declarator: (identifier)))"),
				("Count", "(identifier)"),
				("count * total", "(binary_expression left: (identifier) right: (identifier))"),
				("count * -total", "(binary_expression left: (identifier) right: (unary_expression argument: (identifier)))"),
				(
					"(gamma)(count * total)",
					"(call_expression function: (parenthesized_expression (identifier)) arguments: (argument_list " +
					"(binary_expression left: (identifier) right: (identifier))))"
				)
			):
				source = "void alpha() { count = beta(list, " + argument + ", 1); }"
				expected = "arguments: (argument_list (identifier) " + reading + " (number_literal))"
				after = sexpression(extended, source, grammar)
				count += 1
				if expected not in after or ERROR_NODE.search(after):
					failures += 1
					print("FAIL type argument:", grammar, source, "\nexpected:", expected, "\nafter:", after)
		# `sizeof` の後の括弧の型名を型変換の始まりと読まず，続く符号付の数を加減算の被演算子とする
		for operand, reading in (
			("int", "type: (primitive_type)"),
			("struct Box", "type: (struct_specifier name: (type_identifier))"),
			("char *", "type: (primitive_type) " + pointer)
		):
			for sign in "-", "+":
				source = "void alpha() { count = sizeof(" + operand + ")" + sign + "1; }"
				expected = (
					"right: (binary_expression left: (sizeof_expression type: (type_descriptor " + reading + ")) right: (number_literal))"
				)
				after = sexpression(extended, source, grammar)
				count += 1
				if expected not in after or ERROR_NODE.search(after):
					failures += 1
					print("FAIL sizeof type operand:", grammar, source, "\nexpected:", expected, "\nafter:", after)
		# マーカーの無い入力では，型か値かの判定を文法自身で推測しない
		for expression in (
			"(count)*total",
			"(count)&total",
			"(count)&(total[0]) == 1",
			"(count)++*total",
			"(count)--(total)",
			"(count)++",
			"sizeof(count)*total"
		):
			source = "void alpha() { " + expression + "; }"
			before = sexpression(original, source, grammar)
			after = sexpression(extended, source, grammar)
			count += 1
			if before != after:
				failures += 1
				print("FAIL unmarked cast operand changed:", grammar, source, "\nbefore:", before, "\nafter:", after)
	# 無名フィールドと既存の形の照合結果の返戻
	return count, failures

def verify_enum_base_inputs(original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""名前の無い列挙型の基底の型の役割・本体の必須範囲と，既存の正常な列挙型の木を照合する
	入力の総長 L・解析量 P・S 式の総長 S に対して O(L+P+S)
	引数：
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
	"""
	# 基底の型は名前付の列挙型と同じフィールドへ置き，宣言子・属性・修飾子は列挙型の外の役割に残す
	body: str = "body: (enumerator_list (enumerator name: (identifier)))"
	count: int = 0
	failures: int = 0
	for grammar, field in ("c", "underlying_type"), ("cpp", "base"):
		specifier: str = f"(enum_specifier {field}: (primitive_type) {body})"
		cases: list[tuple[str, str]] = [
			("enum : int { Alpha };", specifier),
			("enum : int { Alpha } value;", f"(declaration type: {specifier} declarator: (identifier))"),
			(
				"typedef enum : int { Alpha, Beta } Kind;",
				f"(type_definition type: (enum_specifier {field}: (primitive_type) body: (enumerator_list " +
				"(enumerator name: (identifier)) (enumerator name: (identifier)))) declarator: (type_identifier))"
			),
			(
				"const enum : int { Alpha } value = Alpha;",
				f"(declaration (type_qualifier) type: {specifier} declarator: (init_declarator declarator: (identifier) value: (identifier)))"
			),
			(
				"[[maybe_unused]] enum : int { Alpha } value;",
				f"(declaration (attribute_declaration (attribute name: (identifier))) type: {specifier} declarator: (identifier))"
			),
			(
				"enum : int { Alpha } __attribute__((packed));",
				f"(enum_specifier {field}: (primitive_type) {body} (attribute_specifier (argument_list (identifier))))"
			),
			(
				"struct Box { enum : int { Alpha = 0X1 }; };",
				"(struct_specifier name: (type_identifier) body: (field_declaration_list (field_declaration type: " +
				f"(enum_specifier {field}: (primitive_type) body: (enumerator_list (enumerator name: (identifier) value: (number_literal)))))))"
			)
		]
		rejected: list[str] = ["enum : int;", "enum : { Alpha };", "enum : int { Alpha"]
		if grammar == "cpp":
			cases += [
				("enum : unsigned long long { Alpha };", f"(enum_specifier base: (sized_type_specifier) {body})"),
				(
					"enum : std::uint8_t { Alpha };",
					f"(enum_specifier base: (qualified_identifier scope: (namespace_identifier) name: (type_identifier)) {body})"
				),
				("enum : Count { Alpha };", f"(enum_specifier base: (type_identifier) {body})")
			]
			rejected += ["enum class : int { Alpha };", "enum struct : int { Alpha };"]
		for source, tree in cases:
			expected: str = "(translation_unit " + tree + ")"
			after: str = sexpression(extended, source + "\n", grammar)
			count += 1
			if after != expected:
				failures += 1
				print("FAIL unnamed enum base:", grammar, source, "\nexpected:", expected, "\nafter:", after)
		# 名前の要る形と本体の欠ける形を，名前の無い枝で受理しない
		for source in rejected:
			after = sexpression(extended, source + "\n", grammar)
			count += 1
			if not ERROR_NODE.search(after):
				failures += 1
				print("FAIL incomplete unnamed enum accepted:", grammar, source, "\nafter:", after)
		# 名前付・本体だけ・不透明宣言・幅指定の型の列挙型の木の保存
		preserved: list[str] = [
			"enum { Alpha };",
			"enum Box { Alpha } value;",
			"enum Box : int { Alpha };",
			"enum Box : int;",
			"struct Box { enum Kind kind : 3; };"
		]
		if grammar == "cpp":
			preserved += ["enum class Box : int { Alpha };", "enum struct Box { Alpha };", "enum Box : std::uint8_t { Alpha };"]
		for source in preserved:
			before: str = sexpression(original, source + "\n", grammar)
			after = sexpression(extended, source + "\n", grammar)
			count += 1
			if before != after or ERROR_NODE.search(after):
				failures += 1
				print("FAIL existing enum changed:", grammar, source, "\nbefore:", before, "\nafter:", after)
	# 役割・受理範囲・既存の木の照合結果の返戻
	return count, failures

def verify_atomic_inputs(original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""C11 の `_Thread_local` と `_Atomic(T)`，C99 の複素数の型を C の文法で照合し，C++ を含む既存の正常な木の保存を確かめる
	入力の総長 L・解析量 P・S 式の総長 S に対して O(L+P+S)
	引数：
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
	"""
	# 括弧が直後に続く `_Atomic` は型を括弧で受け取る型指定子，`_Thread_local` は C のメモリーの指定，複素数の型は基本型を伴う型指定子とする (C11 6.7.1, 6.7.2, 6.7.2.4)
	atomic: str = "(macro_type_specifier name: (identifier) type: (type_descriptor type: {}))"
	complex_type: str = "(declaration type: (sized_type_specifier type: (primitive_type)) declarator: (identifier))"
	complex_declarations: tuple[str, ...] = (
		"double _Complex",
		"_Complex float",
		"long double _Imaginary",
		"double long _Complex",
		"_Imaginary long double",
		"int _Complex",
		"_Complex int"
	)
	cases: tuple[tuple[str, str, str], ...] = (
		(
			"c",
			"_Thread_local _Atomic(long) count = 0;",
			"(declaration (storage_class_specifier) type: " + atomic.format("(sized_type_specifier)") +
			" declarator: (init_declarator declarator: (identifier) value: (number_literal)))"
		),
		(
			"c",
			"static _Atomic(struct Box) *alpha;",
			"(declaration (storage_class_specifier) type: " + atomic.format("(struct_specifier name: (type_identifier))") +
			" declarator: (pointer_declarator declarator: (identifier)))"
		),
		(
			"c",
			"struct Box { _Atomic(int) count; };",
			"(struct_specifier name: (type_identifier) body: (field_declaration_list (field_declaration type: " +
			atomic.format("(primitive_type)") + " declarator: (field_identifier))))"
		),
		(
			"c",
			"int alpha = sizeof(_Atomic(int));",
			"(declaration type: (primitive_type) declarator: (init_declarator declarator: (identifier) value: " +
			"(sizeof_expression type: (type_descriptor type: " + atomic.format("(primitive_type)") + "))))"
		),
		*(("c", declaration + " alpha;", complex_type) for declaration in complex_declarations)
	)
	count: int = 0
	failures: int = 0
	for grammar, source, tree in cases:
		expected: str = "(translation_unit " + tree + ")"
		after: str = sexpression(extended, source + "\n", grammar)
		count += 1
		if after != expected:
			failures += 1
			print("FAIL C11 specifier extension:", grammar, source, "\nexpected:", expected, "\nafter:", after)
	# 型名でない括弧の中身，型を伴わない `_Thread_local` の括弧，基本型を伴わない C の複素数の型を拡張の枝で受理しない
	for grammar in "c", "cpp":
		rejected: list[str] = ["_Thread_local(int) alpha;", "_Atomic(1) alpha;"]
		if grammar == "c":
			rejected.append("_Complex alpha;")
		for source in rejected:
			after = sexpression(extended, source + "\n", grammar)
			count += 1
			if not ERROR_NODE.search(after):
				failures += 1
				print("FAIL C11 specifier extension accepted:", grammar, source, "\nafter:", after)
	# 括弧の無い `_Atomic` の型修飾子と，既存のメモリーの指定の木の保存
	for grammar in "c", "cpp":
		for source in (
			"_Atomic int alpha;",
			"int _Atomic *alpha;",
			"static __thread int alpha;",
			"extern thread_local int alpha;",
			"long double alpha; double long beta; float count;",
			"typedef double alpha;"
		):
			before: str = sexpression(original, source + "\n", grammar)
			after = sexpression(extended, source + "\n", grammar)
			count += 1
			if before != after or ERROR_NODE.search(after):
				failures += 1
				print("FAIL existing C11 specifier changed:", grammar, source, "\nbefore:", before, "\nafter:", after)
	# 基本型の無い，幅の指定だけとの組の複素数の型は，元の文法の木の儘とする
	for source in "unsigned _Complex alpha;", "short _Imaginary alpha;":
		before = sexpression(original, source + "\n", "c")
		after = sexpression(extended, source + "\n", "c")
		count += 1
		if before != after:
			failures += 1
			print("FAIL nonstandard complex type extended:", source, "\nbefore:", before, "\nafter:", after)
	# C++ の標準に無い `_Thread_local` と `_Atomic(T)` は拡張せず，元の文法の木の儘とする
	for source in "_Thread_local int alpha;", "static _Atomic(long) *alpha;":
		before = sexpression(original, source + "\n", "cpp")
		after = sexpression(extended, source + "\n", "cpp")
		count += 1
		if before != after:
			failures += 1
			print("FAIL C++ C11 specifier extended:", source, "\nbefore:", before, "\nafter:", after)
	# C11 の指定子と既存の木の照合結果の返戻
	return count, failures

def verify_literal_extensions(extended: pathlib.Path) -> tuple[int, int]:
	"""JSX の本文と Ruby の文字列の補間を，言語の構造から手で定めた木で照合する
	入力の総長 L・解析量 P・S 式の総長 S に対して O(L+P+S)
	引数：
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
	"""
	# 有効な文字参照と，アンパサンドだけの本文・空の式を区別する
	texts: tuple[tuple[str, str], ...] = (
		("&", "(jsx_text)"),
		("a&b", "(jsx_text) (jsx_text) (jsx_text)"),
		("&amp;", "(html_character_reference)"),
		("&#38;", "(html_character_reference)"),
		("&am{/* c */}p;", "(jsx_text) (jsx_text) (jsx_expression (comment)) (jsx_text)")
	)
	count: int = 0
	failures: int = 0
	for grammar in "javascript", "tsx":
		for text, tree in texts:
			source: str = "const alpha = <p>" + text + "</p>;\n"
			expected: str = (
				"(program (lexical_declaration (variable_declarator name: (identifier) value: (jsx_element " +
				"open_tag: (jsx_opening_element name: (identifier)) " + tree + " close_tag: (jsx_closing_element name: (identifier))))))"
			)
			after: str = sexpression(extended, source, grammar)
			count += 1
			if after != expected:
				failures += 1
				print("FAIL JSX text:", grammar, source.strip(), "\nexpected:\n", expected, "\nafter:\n", after)
	# 区切の同じ補間と異なる補間を重ね，各文字列の終わりと補間の終わりを内側から照合する（整形仕様 5.5，附属書 A.2）
	for depth, opening, closing in (205, "\"#{", "}\""), (205, "%Q(#{", "})"), (1024, "\"#{", "}\""), (1024, "%Q(#{", "})"):
		source = (
			(opening + "\"#{") * (depth // 2) + opening * (depth % 2) + "a" + closing * (depth % 2) + ("}\"" + closing) * (depth // 2)
		)
		expected = "(program " + "(string (interpolation " * depth + "(identifier)" + "))" * depth + ")"
		after = sexpression(extended, source, "ruby")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Ruby interpolation:", depth, opening)
	# 独立した期待との照合結果の返戻
	return count, failures

def verify_scanner_letters(original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""外部スキャナーが字を狭い型へ縮めて区切・語と比べない事と，ヒアドキュメントの開始・本文・終わりの語を Ruby・PHP のトークンの規則の位置だけで認める事を，字・語・空白を替えた木と期待する木で照合する
	入力の総長 L・解析量 P・S 式の総長 S に対して O(L+P+S)
	引数：
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: パーサーを起動出来ない場合
		RuntimeError: パーサーが失敗した場合
	"""
	# `&` の字を入替え，元の文法が正しく読む同じバイト長の字の木と，全ノードの範囲迄照合する
	cases: tuple[tuple[str, tuple[str, ...], tuple[tuple[str, str], ...]], ...] = (
		(
			"rust",
			(
				"/*&*/\nfn alpha() {}\n",
				"/* 1/& */\nfn alpha() {}\n",
				"/* &/beta */\nfn alpha() {}\n",
				"/* *& */\nfn alpha() {}\n",
				"/* /* & */ & */\nfn alpha() {}\n",
				"/**&*/\nfn alpha() {}\n"
			),
			(("į", "é"), ("Ī", "é"), ("ġ", "é"), ("个", "何"), ("丯", "何"), ("🐪", "🐩"))
		),
		(
			"ruby",
			(
				"alpha = :&\nbeta = 1\n",
				"alpha = :beta&\nbeta = 1\n",
				"alpha = :@&\nbeta = 1\n",
				"alpha = \"#&beta\"\nbeta = 1\n",
				"alpha = \"#@&\"\nbeta = 1\n",
				"alpha = \"#$&\"\nbeta = 1\n"
			),
			(("Ī", "é"), ("į", "é"), ("ŀ", "é"), ("Ĥ", "é"), ("个", "何"), ("中", "何"))
		),
		("kotlin", ("class Alpha\n&s()\n", "val alpha = beta\n&s()\n"), (("š", "é"),)),
		("kotlin", ("class Alpha\nb&()\n",), (("Ź", "é"),)),
		("kotlin", ("fun alpha() {\n\tclass Alpha\n\t&lse()\n}\n",), (("ť", "é"),)),
		(
			"swift",
			("let alpha = #\"&#(beta)\"#\n", "let alpha = ##\"\"\"\n&##(beta)\n\"\"\"##\n"),
			(("Ģ", "é"), ("Ŝ", "é"), ("丢", "何"), ("乜", "何"), ("🔢", "🔣"))
		)
	)
	count: int = 0
	failures: int = 0
	for grammar, sources, letters in cases:
		for source, (letter, other) in itertools.product(sources, letters):
			before: str = sexpression(original, source.replace("&", other), grammar, True)
			after: str = sexpression(extended, source.replace("&", letter), grammar, True)
			count += 1
			if "ERROR" in before or "MISSING" in before or before != after:
				failures += 1
				print("FAIL scanner letter:", grammar, source.replace("&", letter), "\nbefore:", before, "\nafter:", after)
	# 続く `/` の２字目以降も内側のコメントの開きの候補とし，１字目を空白に替えた木と照合する
	for source in "/*//**/beta*/\nfn alpha() {}\n", "/* ///**/*/\nfn alpha() {}\n", "/*//*/**/*/*/\nfn alpha() {}\n":
		before = sexpression(original, re.sub("/(?=/)", " ", source), "rust", True)
		after = sexpression(extended, source, "rust", True)
		count += 1
		if "ERROR" in before or "MISSING" in before or before != after:
			failures += 1
			print("FAIL Rust comment slashes:", source, "\nbefore:", before, "\nafter:", after)
	# Ruby のヒアドキュメントの語は ASCII の外の全ての字を持てる為，ASCII の語に替えた木と照合する
	for source, word in itertools.product(
		(
			"alpha = <<~&\n\tbeta\n&\nbeta = 1\n",
			"alpha = <<-'&'\n\tA\nA\n#beta\n\t&\nbeta = 1\n",
			"alpha = [<<~\"&\", <<~B]\n\t#{beta}\n&\n\tcount\nB\nbeta = 1\n"
		),
		("終", "Ł", "E个", "EOS中b", "🐪")
	):
		before = sexpression(original, source.replace("&", "EOS"), "ruby")
		after = sexpression(extended, source.replace("&", word), "ruby")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Ruby heredoc word:", source.replace("&", word), "\nbefore:", before, "\nafter:", after)
	# 単純な補間と波括弧の補間のフィールド・範囲を元の文法と照合する
	source = "<?php echo \"$alpha {$alpha} $beta[0] {$beta[0]}\";\n"
	before = sexpression(original, source, "php", True)
	after = sexpression(extended, source, "php", True)
	count += 1
	if "ERROR" in before or "MISSING" in before or before != after:
		failures += 1
		print("FAIL PHP interpolation:", source, "\nbefore:", before, "\nafter:", after)
	# ヒアドキュメントの終わりの行の外に在る語は本文とし，同じ長さの他の語に替えた木と照合する
	# 元の文法は `#\` を注記，`\` と CRLF を行継続と改行に分けて読む為，此の２つの形は拡張した文法の木と照合する
	for binary, grammar, source in (
		(original, "ruby", "alpha = <<EOS\n#{beta}&\n#{beta} &\n\\\n&\n\\t&\nEOS\nbeta = 1\n"),
		(original, "ruby", "alpha = <<-EOS\n\t#{beta}&\n& \n\t&\t\n&&\n\tEOS\nbeta = 1\n"),
		(original, "ruby", "alpha = <<~'EOS'\n\t&\\\n\t& #\n\tEOS\nbeta = 1\n"),
		(original, "php", "<?php\n$alpha = <<<EOS\n{$beta}&\n$beta &\n\\t&\n$beta[0]&\n{$beta}{$beta} &\nEOS;\n$beta = 1;\n"),
		(extended, "ruby", "alpha = <<EOS\n#\\\n&\n#{beta}#\\\n&\nEOS\nbeta = 1\n"),
		(extended, "ruby", "alpha = <<~EOS\r\n\tbeta\\\r\n\t&\r\n#{beta}\\\r\n&\r\nEOS\r\nbeta = 1\r\n")
	):
		before = sexpression(binary, source.replace("&", "EOT"), grammar, True)
		after = sexpression(extended, source.replace("&", "EOS"), grammar, True)
		count += 1
		if "ERROR" in before or "MISSING" in before or before != after:
			failures += 1
			print("FAIL heredoc end:", grammar, source.replace("&", "EOS"), "\nbefore:", before, "\nafter:", after)
	# Ruby の `<<` は，値の後と，前に空白の無い名前の後ではシフトと読む為，前後に空白を置いた木と照合する
	for frame, (left, gaps), word in itertools.product(
		("&\n", "def gamma\n\t&\nend\n"),
		(
			*((value, ("", " ", "\t")) for value in ("@alpha", "@@alpha", "$alpha", "self", "alpha[0]", "alpha()", "\"alpha\"", "1")),
			*((name, ("",)) for name in ("alpha", "Alpha", "alpha?", "alpha.beta", "Alpha::Beta", "super", "yield"))
		),
		("beta", "Beta", "値", "~beta", "-beta", "\"beta\"")
	):
		before = sexpression(original, frame.replace("&", f"{left} << {word}"), "ruby")
		for gap in gaps:
			after = sexpression(extended, frame.replace("&", f"{left}{gap}<<{word}"), "ruby")
			count += 1
			if ERROR_NODE.search(before) or before != after:
				failures += 1
				print("FAIL Ruby shift:", f"{left}{gap}<<{word}", "\nbefore:", before, "\nafter:", after)
	# Ruby の `<<` は，前に空白の在る名前の後と，値を持てる文の語の後ではヒアドキュメントの開始と読む為，代入の右辺に置いた開始と本文の木を持つ事を確かめる
	for frame, left, word in itertools.product(
		("&\n", "def gamma\n\t&\nend\n"),
		("alpha ", "Alpha ", "alpha.beta ", "super ", "yield ", "return", "break", "next", "return ", "break ", "next "),
		("EOS", "~EOS", "-'EOS'")
	):
		after = sexpression(extended, frame.replace("&", f"{left}<<{word}\n\tbeta\nEOS"), "ruby")
		count += 1
		if ERROR_NODE.search(after) or after.count("(heredoc_beginning)") != 1 or after.count("(heredoc_body") != 1:
			failures += 1
			print("FAIL Ruby heredoc start:", f"{left}<<{word}", "\nafter:", after)
	# Ruby のヒアドキュメントの本文は開いた行の終わりから始まる為，補間・文字列の途中で開いた本文を，外側の本文・文字列の途中に持つ木と照合する
	body: str = "(heredoc_body (heredoc_content) (heredoc_end))"
	inner: str = "(interpolation (heredoc_beginning))"
	for source, expected in (
		(
			"<<~A\n#{<<~B}c\nd\nB\ne\nA\n",
			f"(heredoc_beginning) (heredoc_body (heredoc_content) {inner} (heredoc_content) {body} (heredoc_content) (heredoc_end))"
		),
		(
			"<<~A\n#{<<~B}\\\nd\nB\nA\ne\nA\n",
			f"(heredoc_beginning) (heredoc_body (heredoc_content) {inner} (heredoc_content) {body} (heredoc_content) (heredoc_end))"
		),
		(
			"<<~A\n#{if a\n<<~B\nd\nB\nend}\ne\nA\n",
			"(heredoc_beginning) (heredoc_body (heredoc_content) (interpolation (if condition: (identifier) " +
			f"consequence: (then (heredoc_beginning) {body}))) (heredoc_content) (heredoc_end))"
		),
		(
			"<<~A\n#{<<~B + <<~C}\n#{<<~D}\nd\nD\nB\ne\nC\nf\nA\n",
			"(heredoc_beginning) (heredoc_body (heredoc_content) (interpolation (binary left: (heredoc_beginning) right: (heredoc_beginning))) " +
			f"(heredoc_body (heredoc_content) {inner} {body} (heredoc_content) (heredoc_end)) {body} (heredoc_content) (heredoc_end))"
		),
		("\"#{<<~B}c\nd\nB\ne\"\n", f"(string {inner} (string_content) {body} (string_content))"),
		("[<<~B, 'c\nd\nB\ne']\n", f"(array (heredoc_beginning) (string (string_content) {body} (string_content)))"),
		(
			"[<<~B, %w[c \nd\nB\ne]]\n",
			f"(array (heredoc_beginning) (string_array (bare_string (string_content)) {body} (bare_string (string_content))))"
		)
	):
		for before, after in (
			(f"(program {expected})", sexpression(extended, source, "ruby")),
			(
				f"(program (method name: (identifier) body: (body_statement {expected})))",
				sexpression(extended, f"def a\n{source}end\n", "ruby")
			)
		):
			count += 1
			if before != after:
				failures += 1
				print("FAIL Ruby nested heredoc:", source, "\nbefore:", before, "\nafter:", after)
	# 区切の隣の字と終わりの語の照合結果の返戻
	return count, failures

def verify_cpp_inputs(original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""クラスの実体化の役割・宣言子の必須範囲，メンバーへのポインター・演算子関数・`throw` 式・`co_return` のカンマ式の受理と，既存の正常な入力の木を照合する
	入力の総長 L・解析量 P・S 式の総長 S に対して O(L+P+S)
	引数：
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗した場合
	"""
	# 型指定子・名前・型引数の既存の役割から手で定めた構文木
	names: tuple[tuple[str, str], ...] = (
		(
			"A::B<C>",
			"(qualified_identifier scope: (namespace_identifier) name: (template_type name: (type_identifier) " +
			"arguments: (template_argument_list (type_descriptor type: (type_identifier)))))"
		),
		(
			"B<C>",
			"(template_type name: (type_identifier) arguments: (template_argument_list (type_descriptor type: (type_identifier))))"
		),
		(
			"B<C>::D<E>",
			"(qualified_identifier scope: (template_type name: (type_identifier) " +
			"arguments: (template_argument_list (type_descriptor type: (type_identifier)))) " +
			"name: (template_type name: (type_identifier) arguments: (template_argument_list (type_descriptor type: (type_identifier)))))"
		)
	)
	count: int = 0
	failures: int = 0
	for kind in "class", "struct", "union":
		for prefix in "", "extern ":
			for name, tree in names:
				source: str = f"{prefix}template {kind} {name};\n"
				expected: str = f"(translation_unit (template_instantiation type: ({kind}_specifier name: {tree})))"
				after: str = sexpression(extended, source, "cpp")
				count += 1
				if after != expected:
					failures += 1
					print("FAIL C++ class instantiation:", source.strip(), "\nexpected:", expected, "\nafter:", after)
	# クラスの指定子だけでない形では，宣言子の欠落の新しい見逃しを検出する
	for declaration in "class B<C> const", "class B<C> {}", "class [[attr]] B<C>", "const class B<C>", "enum E", "int", "void":
		for prefix in "", "extern ":
			source = f"{prefix}template {declaration};\n"
			before: str = sexpression(original, source, "cpp")
			after = sexpression(extended, source, "cpp")
			count += 1
			if is_newly_accepted(before, after):
				failures += 1
				print("FAIL C++ missing declarator newly accepted:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# 戻値型の無いコンストラクターと，型付の関数・変数の枝の保存
	for source in (
		"struct MethodBox { MethodBox() = default; MethodBox(const MethodBox &) = delete; virtual ~MethodBox() = 0; " +
		"bool operator==(const MethodBox &) const = default; void alpha() = delete; virtual int beta() = 0; };\n",
		"extern template int Value<int>;\n",
		"extern template void F<int>();\n",
		"template A<int>::A(int);\n",
		"template class B<C> F();\n",
		"template class B<C> Value;\n",
		"template int Value<int>;\n",
		"template void F<int>();\n"
	):
		before: str = sexpression(original, source, "cpp")
		after = sexpression(extended, source, "cpp")
		count += 1
		if before != after or ERROR_NODE.search(after):
			failures += 1
			print("FAIL C++ existing instantiation changed:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# メンバーへのポインターの `->*`・演算子関数の名前・`throw` 式・`co_return` のカンマ式を，元の文法の同じ役割のノードで読む
	for source, required in (
		(
			"void alpha(Box *beta, int Box::*count) { (beta->*count)(); }",
			"(parenthesized_expression (field_expression argument: (identifier) field: (field_identifier)))"
		),
		(
			"struct Box { int alpha(int count) { operator[](count) += 1; return operator()(count); } };",
			"(return_statement (call_expression function: (operator_name) arguments: (argument_list (identifier))))"
		),
		("int alpha(int count) { return count ? count : throw count; }", "alternative: (throw_expression (identifier))"),
		("void alpha() { return throw; }", "(return_statement (throw_expression))"),
		(
			"Task alpha(int beta, int gamma) { co_return beta, gamma; }",
			"(co_return_statement (comma_expression left: (identifier) right: (identifier)))"
		)
	):
		after = sexpression(extended, source, "cpp")
		count += 1
		if ERROR_NODE.search(after) or required not in after:
			failures += 1
			print("FAIL C++ expression extension:", source, "\nafter:", after, "\nrequired:", required)
	# 文の `throw`・`co_return`，例外の指定，演算子関数の宣言，名前付のメンバーへのポインター，`.*` の元の木の保存
	for source in (
		"void alpha() { throw 1; throw; throw beta = gamma; }\n",
		"Task alpha(int beta) { co_return; co_return beta; co_return (beta, beta); }\n",
		"void alpha() throw();\n",
		"struct Box { operator int(); Box operator+(Box beta); bool operator==(const Box &) const = default; };\n",
		"void alpha(int (Box::*beta)(), int Box::*gamma);\n",
		"int alpha(Box beta, int Box::*count) { return beta.*count; }\n",
		"template<class T> using Alpha = typename T::Box;\n"
	):
		before, after = compared_trees(original, extended, source, "cpp")
		count += 1
		if before != after or ERROR_NODE.search(after):
			failures += 1
			print("FAIL C++ existing expression changed:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# 型指定・抽象宣言子・型の修飾名を既存の種別とフィールドへ読む
	for grammar, source, required in (
		("cpp", "void f(const QL &e = {}, int b = 0);", "(initializer_list)"),
		("cpp", "void f(int **, Bx** = nullptr); void g(Bx * = nullptr);", "(abstract_pointer_declarator"),
		("cpp", "void f(int n) { new int *[n]; new int *[n - 3 + 1]; }", "(new_declarator"),
		("cpp", "typedef int (Bx::*Fn)(int) const;", "(type_qualifier)"),
		("cpp", "using Q::operator bool;", "(operator_cast"),
		("cpp", "template<int I, typename = int, bool = I >= 3> void f();", "(binary_expression"),
		("cpp", "void f() { typeid(void); typeid(int *); }", "(type_descriptor"),
		("cpp", "void f() { this->A::operator=(b); }", "(operator_name)"),
		("cpp", "template<class T> void f() { typename T::V(); typename T::V{}; }", "(compound_literal_expression"),
		("cpp", "struct A { inline friend int z(A); friend inline int y(A); };", "(friend_declaration"),
		("cpp", "void f() { new int[2]{1, 2}; new int[]{1, 2}; }", "(new_declarator)"),
		("cpp", "using v5 = int __attribute__((vector_size(16)));", "(attribute_specifier"),
		("cpp", "struct A { int a : 3 = 1; };", "(bitfield_clause"),
		("cpp", "void f(int *p) { ::delete p; ::new int; }", "(delete_expression"),
		("cpp", "void f() { register const wchar_t *a asm(\"r0\") = b; }", "(gnu_asm_expression"),
		("c", "#define E(f, a...) g(f, ##a)\n", "(preproc_params"),
		("c", "void f(int x) { switch(x) { case 1 ... 3: break; } }", "(case_statement"),
		("cpp", "#define E(f, a...) g(f, ##a)\n", "(preproc_params"),
		("cpp", "void f(int x) { switch(x) { case 1 ... 3: break; } }", "(case_statement"),
		("cpp", "void alpha(int count) { new char *[count]; new char **; }", "declarator: (abstract_pointer_declarator"),
		("cpp", "void alpha() { new const char('a'); new int const(1); }", "(new_expression (type_qualifier) type: (primitive_type)"),
		(
			"cpp",
			"void alpha(int ** = nullptr, int *& = beta, int = 1);",
			"(optional_parameter_declaration type: (primitive_type) declarator: (abstract_pointer_declarator"
		),
		("cpp", "void alpha(int (*)(int) = nullptr);", "declarator: (abstract_function_declarator"),
		("cpp", "struct Box {}; typedef int *Box::*Alpha;", "declarator: (pointer_declarator declarator: (qualified_identifier"),
		("cpp", "void f() { if(a) Beta b(1); else int c = 2; }", "alternative: (else_clause (declaration type:"),
		("cpp", "void f() { while(a) [[x]] Beta b(1); }", "body: (declaration (attribute_declaration"),
		*(
			(
				grammar,
				"struct A { int b; PAD(b, 2); TYPE c; };",
				"(expression_statement (call_expression function: (identifier) arguments: (argument_list"
			) for grammar in ("c", "cpp")
		),
		("c", "struct A { TYPE(int) b; TYPE(c); };", "(macro_type_specifier name: (identifier) type:"),
		("cpp", "struct A { A(B); A(2); };", "(declaration declarator: (function_declarator declarator: (identifier)"),
		*(
			(
				grammar,
				"int a = f(A B \"x\" C, 1);",
				"(concatenated_string (identifier) (identifier) (string_literal (string_content)) (identifier))"
			) for grammar in ("c", "cpp")
		),
		(
			"c",
			"#define alpha(beta, gamma...) beta\n#define delta(gamma...) gamma\n",
			"parameters: (preproc_params (identifier) (identifier))"
		),
		(
			"cpp",
			"#define alpha(beta, gamma...) beta\n#define delta(gamma...) gamma\n",
			"parameters: (preproc_params (identifier) (identifier))"
		)
	):
		after = sexpression(extended, source, grammar)
		count += 1
		if ERROR_NODE.search(after) or required not in after:
			failures += 1
			print("FAIL C family declarator extension:", grammar, source, "\nafter:", after, "\nrequired:", required)
	for source, required in (
		("void alpha(int = {}, int * = {nullptr});", "default_value: (initializer_list"),
		("void alpha() { new (int *); new (int (*[3])()); }", "type: (type_descriptor"),
		(
			"struct Box {}; typedef int (Box::*Alpha)();",
			"(qualified_identifier scope: (namespace_identifier) name: (pointer_type_declarator"
		)
	):
		after = sexpression(extended, source, "cpp")
		count += 1
		if ERROR_NODE.search(after) or required not in after:
			failures += 1
			print("FAIL C++ type name or initializer extension:", source, "\nafter:", after, "\nrequired:", required)
	# GNU のラベルの値・計算した `goto`・初期化子を伴う `asm` の名前は，C と C++ で同じ構造へ読む
	label: str = "(pointer_expression argument: (statement_identifier))"
	asm_name: str = (
		"(init_declarator declarator: (identifier) (gnu_asm_expression assembly_code: (string_literal (string_content))) "
	)
	aligned: str = (
		"(attribute_specifier (argument_list (call_expression function: (identifier) arguments: (argument_list (number_literal))))) "
	)
	for grammar in "c", "cpp":
		for source, required in (
			("void f() { g(&&L); L:; }", "arguments: (argument_list " + label + ")"),
			("void f() { void *p = &&L; L:; }", "value: " + label + ")"),
			("void f() { x = &&L - &&M; L:; M:; }", "(binary_expression left: " + label + " right: " + label + ")"),
			("void f() { goto *p; L:; }", "(goto_statement (pointer_expression argument: (identifier)))"),
			("void f() { goto **p; L:; }", "(goto_statement (pointer_expression argument: (pointer_expression argument: (identifier))))"),
			("void f() { goto *t[i]; L:; }", "(goto_statement (pointer_expression argument: (subscript_expression argument: (identifier) "),
			(
				"void f() { goto *p + 1; L:; }",
				"(goto_statement (pointer_expression argument: (binary_expression left: (identifier) right: (number_literal))))"
			),
			("int a __asm__(\"x\") = 1;", asm_name + "value: (number_literal))"),
			("int a __asm__(\"x\") __attribute__((aligned(8))) = 1;", asm_name + aligned + "value: (number_literal))")
		):
			after = sexpression(extended, source, grammar)
			count += 1
			if ERROR_NODE.search(after) or required not in after:
				failures += 1
				print("FAIL GNU C statement or declarator extension:", grammar, source, "\nafter:", after, "\nrequired:", required)
	# 初期化子の種類・長さを省く配列・依存型の値・型引数を持つ呼出とネスト型の宣言を，C++ の既存の構造へ読む
	dependent: str = "(dependent_type (qualified_identifier scope: (namespace_identifier) name: (type_identifier)))"
	wrapped: str = (
		f"(call_expression function: (qualified_identifier {CPP_SCOPE}{CPP_NAMED_CALL}) arguments: (argument_list (identifier)))"
	)
	called: str = (
		f"(call_expression function: (qualified_identifier {CPP_SCOPE}{CPP_NUMBER_FUNCTION}) arguments: (argument_list {wrapped}))"
	)
	for source, required in (
		("int a asm(\"x\"){1};", asm_name + "value: (initializer_list (number_literal)))"),
		("int a asm(\"x\")(1);", asm_name + "value: (argument_list (number_literal)))"),
		("struct A { int a : N = 1; };", "(bitfield_clause (identifier)) default_value: (number_literal)"),
		(
			"struct A { int a : 1 + 2 = 1; };",
			"(bitfield_clause (binary_expression left: (number_literal) right: (number_literal))) default_value: "
		),
		(
			"void f() { new const char *[]{\"a\", \"b\"}; }",
			"(new_expression (type_qualifier) type: (primitive_type) declarator: (abstract_pointer_declarator declarator: (new_declarator)) " +
			"arguments: (initializer_list "
		),
		(
			"void f() { new int **[]{p}; }",
			"declarator: (abstract_pointer_declarator declarator: (abstract_pointer_declarator declarator: (new_declarator)))"
		),
		("void f(void *p) { new (p) (T)(1); }", "(new_expression placement: (argument_list (identifier)) type: (type_descriptor "),
		(
			"void f(int x) { new (T)(x); }",
			"(new_expression type: (type_descriptor type: (type_identifier)) arguments: (argument_list (identifier)))"
		),
		(
			"template<class T> void f() { typename T::V(); }",
			"(expression_statement (call_expression function: " + dependent + " arguments: (argument_list)))"
		),
		(
			"template<class T> void f() { g(typename T::V(1)); }",
			"(argument_list (call_expression function: " + dependent + " arguments: (argument_list (number_literal))))"
		),
		(
			"template<class T> void f() { typename T::V{}; }",
			"(expression_statement (compound_literal_expression type: " + dependent + " value: (initializer_list)))"
		),
		(
			"void f() { T::template g<0>(w<T>(x)); }",
			"(compound_statement (expression_statement (call_expression function: (qualified_identifier "
		),
		(
			"void f() { s::g<0>(s::w<1>(x)); }",
			"(compound_statement (expression_statement (call_expression function: (qualified_identifier "
		),
		("void f() { std::get<0>(std::forward<T>(x)); }", f"(compound_statement (expression_statement {called}))"),
		(
			"void f() { std::get<0>(std::forward<T>(x)).run(); }",
			f"(call_expression function: (field_expression argument: {called} field: (field_identifier)) arguments: (argument_list))"
		),
		(
			"void f() { h(std::get<0>(std::forward<T>(x))); }",
			f"(call_expression function: (identifier) arguments: (argument_list {called}))"
		),
		(
			"void f() { if(std::get<0>(std::forward<T>(x)) == std::get<1>(std::forward<U>(y))) return; }",
			f"(condition_clause value: (binary_expression left: {called} right: {called}))"
		),
		(
			"void f() { V<T>::template g<0>(s::w<T>(x)); }",
			f"(call_expression function: (qualified_identifier scope: {CPP_NAMED_TYPE} name: (dependent_name {CPP_NUMBER_FUNCTION})) " +
			f"arguments: (argument_list {wrapped}))"
		),
		(
			"void f() { s::g<0>(s::w<T>(x), s::w<T>(x)); }",
			f"(call_expression function: (qualified_identifier {CPP_SCOPE}{CPP_NUMBER_FUNCTION}) arguments: (argument_list {wrapped} {wrapped}))"
		),
		(
			"void f() { std::vector<std::vector<std::vector<Foo>>> s; }",
			"(compound_statement (declaration type: (qualified_identifier scope: (namespace_identifier) name: (template_type "
		),
		(
			"void f() { std::map<Foo, std::vector<std::pair<Foo, Bar>>> s(1); }",
			"(compound_statement (declaration type: (qualified_identifier scope: (namespace_identifier) name: (template_type "
		),
		(
			"void f() { std::vector<std::vector<Foo>> s; }",
			"(template_argument_list (type_descriptor type: (qualified_identifier scope: (namespace_identifier) name: " +
			"(template_type name: (type_identifier) arguments: (template_argument_list (type_descriptor type: (type_identifier)))))))"
		),
		(
			"void f() { ns::A<B<C<D>>>::T g = 5; return; }",
			"(template_argument_list (type_descriptor type: (template_type name: (type_identifier) arguments: (template_argument_list " +
			"(type_descriptor type: (template_type name: (type_identifier) arguments: (template_argument_list (type_descriptor type: " +
			"(type_identifier)))))))))"
		),
		# 入れ子の型引数の中のパックの展開を，演算の途中と読まない
		*(
			(
				"template<class... T> void f() { " + source + " }",
				"(call_expression function: (template_function name: (identifier) arguments: (template_argument_list (type_descriptor type: " +
				"(template_type name: (type_identifier) arguments: (template_argument_list (type_descriptor type: (type_identifier)) "
			) for source in ("b<c<i, d<T...>>>(e);", "b<c<i, d<T...>>>();", "b<c<i, d<k<T...>>>>(e);")
		),
		("void f(T... a) { int b = a...[0]; }", "(subscript_expression argument: (parameter_pack_expansion pattern: (identifier)) "),
		(
			"void f() { g<typename m::h<E, a::k<b>>::type>(1); }",
			"(template_argument_list (type_descriptor type: (type_identifier)) (type_descriptor type: (qualified_identifier "
		),
		(
			"int f() { int y = g<(3 > 2)>(5); std::bitset<(8 > 4)> b; return y; }",
			"(declaration type: (qualified_identifier scope: (namespace_identifier) name: (template_type "
		)
	):
		after = sexpression(extended, source, "cpp")
		count += 1
		if ERROR_NODE.search(after) or required not in after:
			failures += 1
			print("FAIL C++ initializer, type or call extension:", source, "\nafter:", after, "\nrequired:", required)
	# 単項の式はメンバーへのポインターの演算子より強く結び付く ([expr.mptr.oper])
	for operator in "->*", ".*":
		source: str = "void f() { g = sizeof(a) " + operator + " b; }"
		required: str = (
			"(field_expression argument: (sizeof_expression value: (parenthesized_expression (identifier))) field: (field_identifier))"
		)
		after = sexpression(extended, source, "cpp")
		count += 1
		if ERROR_NODE.search(after) or required not in after:
			failures += 1
			print("FAIL C++ pointer to member operand:", source, "\nafter:", after, "\nrequired:", required)
	# 前の初期化子の後のカンマを欠く枝は，枝の構造を保ち，カンマを欠く初期化子だけをエラーにする
	after = sexpression(extended, "int alpha[] = { 1\n#ifdef BETA\n2,\n#endif\n3 };", "cpp")
	count += 1
	if (
		"(initializer_list (ERROR (number_literal)) (preproc_ifdef name: (identifier) (number_literal)) (number_literal))" not in after
	):
		failures += 1
		print("FAIL C++ missing separator before conditional branch:", after)
	for grammar in "c", "cpp":
		# カンマから始まる枝の初期化子と，名前・`#else` の後にコメントを挟み得る余分なトークンの在る条件の中の宣言を，枝の子として読む
		for source, required in (
			(
				"int alpha[] = { 1\n#ifdef BETA\n, 2\n#endif\n};",
				"(initializer_list (number_literal) (preproc_ifdef name: (identifier) (number_literal)))"
			),
			(
				"int alpha[] = { 1\n#if BETA\n, 2\n#endif\n};",
				"(initializer_list (number_literal) (preproc_if condition: (identifier) (number_literal)))"
			),
			(
				"#ifdef ALPHA || BETA\nint gamma;\n#endif\n",
				"(preproc_ifdef name: (identifier) (preproc_arg) (declaration type: (primitive_type) declarator: (identifier)))"
			),
			(
				"#ifdef ALPHA BETA/**/GAMMA   DELTA\nint gamma;\n#endif\n",
				"(preproc_ifdef name: (identifier) (preproc_arg) (comment) (preproc_arg) " +
				"(declaration type: (primitive_type) declarator: (identifier)))"
			),
			(
				"#ifndef ALPHA.h\nint gamma;\n#else /* c */ BETA\nint delta;\n#endif\n",
				"alternative: (preproc_else (comment) (preproc_arg) (declaration type: (primitive_type) declarator: (identifier)))"
			),
			(
				"#ifndef ALPHA.h\nint gamma;\n#endif\n",
				"(preproc_ifdef name: (identifier) (preproc_arg) (declaration type: (primitive_type) declarator: (identifier)))"
			),
			(
				"#ifdef ALPHA /* c */\nint gamma;\n#endif\n",
				"(preproc_ifdef name: (identifier) (comment) (declaration type: (primitive_type) declarator: (identifier)))"
			)
		):
			after = sexpression(extended, source, grammar)
			count += 1
			if ERROR_NODE.search(after) or required not in after:
				failures += 1
				print("FAIL C family conditional branch:", grammar, source, "\nafter:", after, "\nrequired:", required)
		after = sexpression(extended, "__const__ int alpha = 1; __volatile int beta; int * __restrict gamma;", grammar)
		count += 1
		if ERROR_NODE.search(after) or "(type_qualifier)" not in after:
			failures += 1
			print("FAIL GNU type qualifiers:", grammar, after)
	after = sexpression(extended, "float _Complex alpha; _Complex double beta; long double _Complex gamma;", "cpp")
	count += 1
	if ERROR_NODE.search(after) or "(sized_type_specifier type: (primitive_type))" not in after:
		failures += 1
		print("FAIL GNU C++ complex type:", after)
	# 各拡張に近い構文違反の入力は，欠落又はエラーを残す
	for grammar, source in (
		("cpp", "void f(int C::* =);"),
		("cpp", "using Q::operator;"),
		("cpp", "template<int I, bool = I >= > void f();"),
		("cpp", "void f() { typeid(int *; }"),
		("cpp", "void f() { this->A::operator= (; }"),
		("cpp", "template<class T> void f() { typename T::V{; }"),
		("cpp", "struct A { inline friend int z(; };"),
		("cpp", "void f() { new int[]; }"),
		("cpp", "using v5 = int __attribute__((;"),
		("cpp", "struct A { int a : 3 = ; };"),
		("cpp", "void f() { ::delete ; }"),
		("cpp", "void f() { int a asm(\"x\") = ; }"),
		("c", "void f(int x) { switch(x) { case 1 ... : break; } }"),
		("cpp", "void f(int x) { switch(x) { case ... 3: break; } }"),
		*(
			(grammar, source) for grammar in ("c", "cpp") for source in (
				"void f() { goto *; }",
				"void f() { goto &p; }",
				"void f() { goto p[0]; }",
				"void f() { goto (p); }",
				"void f() { g(&&); }",
				"void f() { g(&&1); }",
				"int a __asm__(\"x\") = ;",
				"int a __asm__() = 1;"
			)
		),
		("cpp", "int a asm(\"x\"){1;"),
		("cpp", "int a asm(\"x\")(;"),
		("cpp", "struct A { int a : = 1; };"),
		("cpp", "struct A { int a : true ? 8 : = 42; };"),
		("cpp", "void f() { new int *[]; }"),
		("cpp", "void f(int a) { x = new int * a; }"),
		("cpp", "void f() { if(a) Beta b(1) else c(); }"),
		("c", "void f() { if(a) int b; }"),
		("cpp", "void f() { new (p) (T; }"),
		("cpp", "template<class T> void f() { typename T(); }"),
		("cpp", "template<class T> void f() { typename T::V(; }"),
		("cpp", "template<class... T> auto f(T... a) { return (... >=); }"),
		("cpp", "void f() { T::template g<0>(w<T>(x); }"),
		("cpp", "void alpha() { new char *[; }"),
		("cpp", "void alpha() { new const *; }"),
		("cpp", "void alpha(int ** =);"),
		("cpp", "long float _Complex alpha;"),
		("c", "__const__ * alpha;"),
		("cpp", "__const__ * alpha;"),
		("cpp", "void alpha(int = {);"),
		("cpp", "void alpha() { new (int *; }"),
		("cpp", "void alpha(int (*)(int) =);"),
		("cpp", "struct Box {}; typedef int *Box::*;"),
		("c", "#define alpha(beta..., gamma) beta\n"),
		("cpp", "#define alpha(beta..., gamma) beta\n")
	):
		after = sexpression(extended, source, grammar)
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL C family malformed declarator accepted:", grammar, source, "\nafter:", after)
	# 全ての演算子の左・右・両側の畳込，型引数を持つ呼出と比較，既存の名前付・名前無の宣言子，K&R 形式，標準の可変長マクロの全ノードの保持
	fold_operators: list[str] = "+ - * / % ^ & | = < > << >> += -= *= /= %= ^= &= |= >>= <<= == != <= >= && || , .* ->*".split()
	for grammar, source in (
		*(
			("cpp", "template<class... T> auto f(T... a) { return (" + fold.replace("$", " " + operator + " ") + "); }") for operator in
			fold_operators for fold in ("a$...", "...$a", "0$...$a")
		),
		("cpp", "using A = X<T..., Y<U...>...>; using B = std::tuple<int, std::decay_t<T>...>; using C = X<T::value..., T *...>;"),
		(
			"cpp",
			"template<class... T> using A = X<static_cast<bool>(T::value)..., h<T>()[0]...>; X<int, s::h(1)...> y; X<R(int), T...> z;"
		),
		("cpp", "template<class... T> auto f(T... a) { h(g<T...>, sizeof(g<T...>)); return std::make_tuple<T...>(a...); }"),
		("cpp", "void f() { x = 1 < 2 > 1; }"),
		("cpp", "void f() { x = (a) < b > c; }"),
		("cpp", "void f() { x = a < b; y = c > d; }"),
		("cpp", "void f() { x = a < b && c > d; }"),
		("cpp", "void f() { g(a < b, c > (d)); }"),
		("cpp", "struct A { int a; int b : true ? 8 : a = 42; };"),
		("cpp", "struct A { int a : 1 || new int { 0 }; };"),
		("cpp", "template<class T> void f() { typename T::V(x); typename T::V(*y); typename T::V *z; typename T::V w(1); }"),
		("cpp", "template<class T> struct A { std::function<typename T::V()> x; std::function<typename T::V(int)> y; };"),
		("cpp", "template<class T> void f(typename T::V()); template<class T> typename T::V (g)(int);"),
		("cpp", "template<class T> void f() { new typename T::V(1); sizeof(typename T::V()); }"),
		("cpp", "void f() { T &&b = g(); auto &&c = g(); for(auto &&d : e) h(d); }"),
		*(
			(grammar, source) for grammar in ("c", "cpp") for source in (
				"void f() { (a) && b; sizeof(a) && b; g((a) && b); a++ && b; a & &b; }",
				"void f() { if((p) && q) g(); return (a) && b && c; }",
				"int a asm(\"x\"); int *b asm(\"y\"); int c(int) asm(\"z\") __attribute__((noreturn));"
			)
		),
		("cpp", "void alpha(int *beta = nullptr, int & = beta);"),
		("cpp", "void alpha() { new int[3]; new int(1); }"),
		("c", "typedef int Alpha; int alpha(Alpha, int);"),
		("c", "int alpha(beta) int beta; { return beta; }"),
		("c", "#define alpha(beta, ...) beta\n#define gamma(...) __VA_ARGS__\n"),
		("cpp", "#define alpha(beta, ...) beta\n#define gamma(...) __VA_ARGS__\n")
	):
		before = sexpression(original, source, grammar)
		after = sexpression(extended, source, grammar)
		count += 1
		if before != after or ERROR_NODE.search(after):
			failures += 1
			print("FAIL C family existing declarator changed:", grammar, source, "\nbefore:", before, "\nafter:", after)
	# 宣言の先頭の指定子は枝毎に省略出来るが，宣言自体を関数の本体には置けない
	for modifier, declaration, kind in (
		("__declspec(dllexport)", "extern \"C\" void f();", "linkage_specification"),
		("inline", "namespace alpha {}", "namespace_definition")
	):
		for branch in modifier + "\n#else", "#else\n" + modifier, "#if Y\n" + modifier + "\n#endif":
			source = f"#if X\n{branch}\n#endif\n{declaration}\n"
			after = sexpression(extended, source, "cpp")
			count += 1
			if ERROR_NODE.search(after) or not after.startswith(f"(translation_unit ({kind} (preproc_if "):
				failures += 1
				print("FAIL conditional modifier:", source, after)
		for scope in "namespace outer", "extern \"C\"":
			source = f"{scope} {{\n#if X\n#if Y\n{modifier}\n#endif\n{declaration}\n#endif\n}}\n"
			after = sexpression(extended, source, "cpp")
			count += 1
			if ERROR_NODE.search(after) or f"({kind} (preproc_if " not in after:
				failures += 1
				print("FAIL nested declaration:", source, after)
		source = f"void g() {{\n#ifdef X\n{modifier}\n#endif\n{declaration}\n}}\n"
		after = sexpression(extended, source, "cpp")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL declaration in function:", source, after)
	# 名前空間の予約語を型名として宣言や関数定義を組み立てない
	for declaration in "namespace a::b {}", "namespace a = b;":
		source = f"#if 0\ninline\n#endif\n{declaration}\n"
		after = sexpression(extended, source, "cpp")
		count += 1
		if "(function_definition " in after or "(declaration " in after:
			failures += 1
			print("FAIL namespace read as a type:", source, after)
	# 直接初期化と仮引数を持つ関数の宣言の区別
	for source, fragment in (
		("const char *s(BETA GAMMA \"x\");", "value: (argument_list (concatenated_string "),
		("const char (&s)[4](BETA GAMMA \"x\");", "value: (argument_list (concatenated_string "),
		("void f() { const char *s(BETA GAMMA \"x\"_s); }", "value: (argument_list (concatenated_string "),
		(
			"char *s(BETA gamma);",
			"(pointer_declarator declarator: (function_declarator declarator: (identifier) parameters: (parameter_list (parameter_declaration "
		)
	):
		after = sexpression(extended, source, "cpp")
		count += 1
		if ERROR_NODE.search(after) or fragment not in after:
			failures += 1
			print("FAIL declarator:", source, after)
	# 受理範囲・役割・既存の木の照合結果の返戻
	return count, failures

def verify_rust_inputs(original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""項目・型・パターン・マクロの拡張が作る木と，近い形の既存の木の保存を照合する
	入力の総長 L・解析量 P・S 式の総長 S に対して O(L+P+S)
	引数：
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗した場合
	"""
	# 公式の構文解析が受理して元の文法がエラーにする形は，既存のノードだけで読む
	count: int = 0
	failures: int = 0
	function: str = "(source_file (function_item name: (identifier) "
	alias: str = "(source_file (type_item name: (type_identifier) type: "
	macro: str = (
		"(macro_rule left: (token_tree_pattern (token_binding_pattern name: (metavariable) type: (fragment_specifier))) right: "
	)
	for source, expected in (
		(
			"extern \"C\" { pub type Alpha; }\n",
			"(source_file (foreign_mod_item (extern_modifier (string_literal (string_content))) body: (declaration_list " +
			"(associated_type (visibility_modifier) name: (type_identifier)))))"
		),
		(
			"pub(crate) extern \"C\" {}\n",
			"(source_file (foreign_mod_item (visibility_modifier (crate)) (extern_modifier (string_literal (string_content))) body: (declaration_list)))"
		),
		("pub impl Alpha {}\n", "(source_file (impl_item (visibility_modifier) type: (type_identifier) body: (declaration_list)))"),
		(
			"type Alpha: Beta = Count;\n",
			"(source_file (type_item name: (type_identifier) bounds: (trait_bounds (type_identifier)) type: (type_identifier)))"
		),
		(
			"fn alpha() where [(); N]:, {}\n",
			function +
			"parameters: (parameters) (where_clause (where_predicate left: (array_type element: (unit_type) length: (identifier)) " +
			"bounds: (trait_bounds))) body: (block)))"
		),
		("fn alpha<>() {}\n", function + "type_parameters: (type_parameters) parameters: (parameters) body: (block)))"),
		(
			"fn alpha(beta: for<> fn()) {}\n",
			function + "parameters: (parameters (parameter pattern: (identifier) type: (function_type (for_lifetimes) " +
			"parameters: (parameters)))) body: (block)))"
		),
		(
			"fn alpha() { beta::<>(); }\n",
			function + "parameters: (parameters) body: (block (expression_statement (call_expression function: " +
			"(generic_function function: (identifier) type_arguments: (type_arguments)) arguments: (arguments))))))"
		),
		(
			"type Alpha = Beta<1, -2>;\n",
			alias +
			"(generic_type type: (type_identifier) type_arguments: (type_arguments (integer_literal) (negative_literal (integer_literal))))))"
		),
		(
			"type Alpha = Beta<COUNT = 1>;\n",
			alias + "(generic_type type: (type_identifier) type_arguments: (type_arguments (type_binding name: (type_identifier) " +
			"type: (integer_literal))))))"
		),
		(
			"type Alpha = beta::Count::<Item>;\n",
			alias + "(generic_type type: (scoped_type_identifier path: (identifier) name: (type_identifier)) " +
			"type_arguments: (type_arguments (type_identifier)))))"
		),
		(
			"struct Alpha { beta: u8 = 1 }\n",
			"(source_file (struct_item name: (type_identifier) body: (field_declaration_list (field_declaration name: (field_identifier) " +
			"type: (primitive_type) value: (integer_literal)))))"
		),
		(
			"fn alpha() { Beta { count: 1, .. }; }\n",
			function + "parameters: (parameters) body: (block (expression_statement (struct_expression name: (type_identifier) " +
			"body: (field_initializer_list (field_initializer field: (field_identifier) value: (integer_literal)) (remaining_field_pattern)))))))"
		),
		(
			"fn alpha() { Beta { .. }; }\n",
			function + "parameters: (parameters) body: (block (expression_statement (struct_expression name: (type_identifier) " +
			"body: (field_initializer_list (remaining_field_pattern)))))))"
		),
		(
			"fn alpha() { let box beta = count; }\n",
			function +
			"parameters: (parameters) body: (block (let_declaration pattern: (reference_pattern (identifier)) value: (identifier)))))"
		),
		(
			"fn alpha(Beta { box count, .. }: Beta) {}\n",
			function + "parameters: (parameters (parameter pattern: (struct_pattern type: (type_identifier) " +
			"(field_pattern name: (shorthand_field_identifier)) (remaining_field_pattern)) type: (type_identifier))) body: (block)))"
		),
		(
			"pub macro alpha($beta: expr) { $beta }\n",
			"(source_file (macro_definition (visibility_modifier) name: (identifier) " + macro + "(token_tree (metavariable)))))"
		),
		(
			"macro alpha { ($beta: expr) => { $beta }, ($beta: expr) => { 1 }, }\n",
			"(source_file (macro_definition name: (identifier) " + macro + "(token_tree (metavariable))) " + macro +
			"(token_tree (integer_literal)))))"
		),
		(
			"fn alpha() { match x { 0 => {}\n&&y => z, 1 => if x {}\n<<A as B>::C>::D => z } }\n",
			function +
			"parameters: (parameters) body: (block (expression_statement (match_expression value: (identifier) body: (match_block " +
			"(match_arm pattern: (match_pattern (integer_literal)) value: (block)) " +
			"(match_arm pattern: (match_pattern (reference_pattern (reference_pattern (identifier)))) value: (identifier)) " +
			"(match_arm pattern: (match_pattern (integer_literal)) value: (if_expression condition: (identifier) consequence: (block))) " +
			"(match_arm pattern: (match_pattern (scoped_identifier path: (bracketed_type (scoped_type_identifier path: (bracketed_type " +
			"(qualified_type type: (type_identifier) alias: (type_identifier))) name: (type_identifier))) name: (identifier))) " +
			"value: (identifier))))))))"
		),
		(
			"fn alpha() { beta(7u, 0xfgh, 1.5px, 2.0e3_em); }\n",
			function + "parameters: (parameters) body: (block (expression_statement (call_expression function: (identifier) " +
			"arguments: (arguments (integer_literal) (integer_literal) (float_literal) (float_literal)))))))"
		),
		(
			"fn alpha() { beta![~]; }\n",
			function + "parameters: (parameters) body: (block (expression_statement (macro_invocation macro: (identifier) (token_tree))))))"
		)
	):
		before: str = sexpression(original, source, "rust")
		after: str = sexpression(extended, source, "rust")
		count += 1
		if not ERROR_NODE.search(before) or after != expected:
			failures += 1
			print("FAIL Rust extension:", source, "\nbefore:", before, "\nexpected:", expected, "\nafter:", after)
	# 文の位置のブロックで終わる式 (The Rust Reference, Expression statements) と波括弧のマクロ (同 MacroInvocationSemi) は其処で文を終える為，
	# 元の文法が二項演算・呼出・添字の右側と誤読するかエラーにする後の文を，独立に記述した別の文の木へ訂正する
	body: str = function + "parameters: (parameters) body: (block "
	operators: tuple[tuple[str, str], ...] = (
		("|| x", "(closure_expression parameters: (closure_parameters) body: (identifier))"),
		("|| { x }", "(closure_expression parameters: (closure_parameters) body: (block (identifier)))"),
		("&&x", "(reference_expression value: (reference_expression value: (identifier)))"),
		("&&mut x", "(reference_expression value: (reference_expression (mutable_specifier) value: (identifier)))"),
		(
			"<<A as B>::C>::x()",
			"(call_expression function: (scoped_identifier path: (bracketed_type (scoped_type_identifier path: (bracketed_type " +
			"(qualified_type type: (type_identifier) alias: (type_identifier))) name: (type_identifier))) name: (identifier)) arguments: (arguments))"
		)
	)
	for heads, tails in (
		(
			(
				("if x {}", "(expression_statement (if_expression condition: (identifier) consequence: (block)))"),
				("match x {}", "(expression_statement (match_expression value: (identifier) body: (match_block)))"),
				("while x {}", "(expression_statement (while_expression condition: (identifier) body: (block)))"),
				("for x in y {}", "(expression_statement (for_expression pattern: (identifier) value: (identifier) body: (block)))"),
				("loop {}", "(expression_statement (loop_expression body: (block)))"),
				("unsafe {}", "(expression_statement (unsafe_block (block)))"),
				("const {}", "(expression_statement (const_block body: (block)))"),
				("{}", "(expression_statement (block))")
			),
			operators
		),
		(
			(
				("beta! {}", "(macro_invocation macro: (identifier) (token_tree))"),
				(
					"beta::count! { x }",
					"(macro_invocation macro: (scoped_identifier path: (identifier) name: (identifier)) (token_tree (identifier)))"
				)
			),
			(
				*operators,
				("|x| y", "(closure_expression parameters: (closure_parameters (identifier)) body: (identifier))"),
				("&x", "(reference_expression value: (identifier))"),
				("*x = y", "(assignment_expression left: (unary_expression (identifier)) right: (identifier))"),
				("*x += 1", "(compound_assignment_expr left: (unary_expression (identifier)) right: (integer_literal))"),
				("-x", "(unary_expression (identifier))"),
				("(x, y) = z", "(assignment_expression left: (tuple_expression (identifier) (identifier)) right: (identifier))"),
				(
					"[1].x()",
					"(call_expression function: (field_expression value: (array_expression (integer_literal)) field: (field_identifier)) " +
					"arguments: (arguments))"
				),
				(
					"<A>::x()",
					"(call_expression function: (scoped_identifier path: (bracketed_type (type_identifier)) name: (identifier)) arguments: (arguments))"
				)
			)
		)
	):
		for head, statement in heads:
			for tail, following in tails:
				for gap in "\n", " ":
					source = "fn alpha() { " + head + gap + tail + "; }\n"
					expected = body + statement + " (expression_statement " + following + "))))"
					before = sexpression(original, source, "rust")
					after = sexpression(extended, source, "rust")
					count += 1
					if before == after or after != expected:
						failures += 1
						print("FAIL Rust statement end:", source, "\nbefore:", before, "\nexpected:", expected, "\nafter:", after)
	# 式として続く `.`・`?`，文の先頭でない位置のブロックと波括弧のマクロ，他の括弧のマクロの後の演算と，項目の並びのマクロは，元の文法の木を全文で保存する
	for source in (
		"beta!(x)\nmod count { beta!(x); beta![y] }\nbeta![z]\n",
		"fn alpha() { beta! { x }.y(); beta! { x }\n.y(); beta! { x }?; beta! { x }.y() || z; }\n",
		"fn alpha() { beta! { x }; beta! { x } count! { y } z; }\n",
		"fn alpha() { let x = beta! { y } + z; let x = beta! { y } || z; count(beta! { x } && y); (beta! { x } * y); }\n",
		"fn alpha() { beta!(x) + y; beta![x] * y; beta!(x) || y; beta![x] && y; beta!(x)(y); beta![x][y]; }\n",
		"fn alpha() { if x {}.y(); match x {}?; unsafe {}.y() || z; }\n",
		"fn alpha() { async { x } || y; async move { x } && y; gen { x } << y; }\n",
		"fn alpha() { let x = if y { 1 } else { 2 } || z; count(unsafe { x } && y); ({ x } << y); return { x } || y; }\n",
		"fn alpha() { if unsafe { x } || y {} while { x } && y {} match unsafe { x } || y {} }\n",
		"fn alpha() { x || y; x && y; x << y; x |= y; x &= y; x <<= y; x | y; x & y; x < y; x <= y; x || || y; x && &&y; }\n",
		"fn alpha() { let x = |&&y: &&Beta| y; let &&x = y; let x: &&Beta = <<A as B>::C>::y; }\n",
		"fn alpha() { match x { 1 | 2 => y || z, _ if x || y => y && z, _ => (unsafe { x } || y) } }\n"
	):
		before = sexpression(original, source, "rust", True)
		after = sexpression(extended, source, "rust", True)
		count += 1
		if before != after or ERROR_NODE.search(sexpression(extended, source, "rust")):
			failures += 1
			print("FAIL Rust operation changed:", source, "\nbefore:", before, "\nafter:", after)
	# ブロックを伴わない式の `async`，`gen` のブロックは文を終えない為，元の文法が別の文とする後の括弧・演算子を，式の続きの木へ訂正する
	for block, name in ("async {}", "async_block"), ("gen {}", "gen_block"):
		for tail, tree in (
			("(x)", f"(call_expression function: ({name} (block)) arguments: (arguments (identifier)))"),
			("[x]", f"(index_expression ({name} (block)) (identifier))"),
			("- x", f"(binary_expression left: ({name} (block)) right: (identifier))"),
			("..x", f"(range_expression ({name} (block)) (identifier))")
		):
			source = "fn alpha() { " + block + tail + "; }\n"
			expected = body + "(expression_statement " + tree + "))))"
			before = sexpression(original, source, "rust")
			after = sexpression(extended, source, "rust")
			count += 1
			if before == after or after != expected:
				failures += 1
				print("FAIL Rust open block:", source, "\nbefore:", before, "\nexpected:", expected, "\nafter:", after)
	# 型の `::` の後の型引数は，後に `::` が続けばパスの限定子の儘とする
	for source in (
		"type Alpha = beta::Count::<Item>::Value;\n",
		"fn alpha() { beta::Count::<Item>::new(); }\n",
		"fn alpha() { Beta { count, ..item }; }\n",
		"fn alpha() { let Beta { count, .. } = item; }\n",
		"fn alpha() { let &beta = count; let &mut beta = count; }\n",
		"macro_rules! alpha { ($beta: expr) => { $beta }; }\n",
		"use {alpha, beta::{self, Count}};\n",
		"fn alpha() { beta(1.max(2), 0..3, 0xff_u8, 1f32, 1e5f64, 1.5, 1., count.0.1); }\n",
		"fn alpha() { beta!(1em 1.5em 1.max(2) 0..3 1e+2f32); }\n",
		"fn alpha<'a>(beta: &'a str) { 'b: loop { gamma!(\"a\"1 'a'1 'a 'b'..='c' \"a\" x 'a' y \"\".z); } }\n"
	):
		before = sexpression(original, source, "rust", True)
		after = sexpression(extended, source, "rust", True)
		count += 1
		if before != after or ERROR_NODE.search(sexpression(extended, source, "rust")):
			failures += 1
			print("FAIL Rust tree changed:", source, "\nbefore:", before, "\nafter:", after)
	# 公式の構文解析が拒む近い形は，拡張の後もエラーとする
	for source in (
		"type Alpha = Beta<,>;\n",
		"type Alpha = Beta<-COUNT>;\n",
		"fn alpha<,>() {}\n",
		"fn alpha() { Beta { .., count: 1 }; }\n",
		"fn alpha() { Beta { count: 1, .., }; }\n",
		"fn alpha() { let beta = ~count; }\n",
		"fn alpha() { beta!(x) count(); }\n",
		"macro alpha[$beta: expr] { $beta }\n",
		"pub macro_rules! alpha { () => {} }\n"
	):
		after = sexpression(extended, source, "rust")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL Rust invalid source accepted:", source, "\nafter:", after)
	# 拡張と既存の木を照合した結果の返戻
	return count, failures

def verify_kotlin_inputs(original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""上位型のコンストラクターの改行を跨ぐ実引数と，改行後の文境界を照合する
	入力の総長 L・解析量 P・構文木の総長 S に対して O(L+P+S)
	引数：
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗した場合
	"""
	# 上位型の後の改行・コメントを跨ぐ実引数は，其の型のコンストラクターの呼出として読む
	count: int = 0
	failures: int = 0
	for gap, comment in (
		("\n", ""),
		("\n// alpha\n", "(line_comment) "),
		("\n/* alpha */\n", "(multiline_comment) "),
		("\n/* alpha /* beta */ */\n", "(multiline_comment) ")
	):
		source: str = "class Box: Alpha" + gap + "(1)\n"
		expected: str = (
			"(source_file (class_declaration (type_identifier) (delegation_specifier (constructor_invocation " +
			"(user_type (type_identifier)) " + comment + "(value_arguments (value_argument (integer_literal)))))))"
		)
		after: str = sexpression(extended, source, "kotlin")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Kotlin constructor arguments:", source, "\nexpected:", expected, "\nafter:", after)
	# 改行後の文は，明示したセミコロンで区切った独立の木と同じ構造を持つ
	for gap in "\n", "\n// alpha\n", "\n/* alpha */\n", "\n/* alpha /* beta */ */\n":
		source = "fun alpha(){beta()" + gap + "(count as Box).value = 1\n(delta as Box).value = 2}\n"
		expected = sexpression(original, source.replace(gap, ";" + gap, 1).replace("1\n", "1;\n"), "kotlin")
		after = sexpression(extended, source, "kotlin")
		count += 1
		if after != expected or ERROR_NODE.search(after):
			failures += 1
			print("FAIL Kotlin statement boundary:", source, "\nexpected:", expected, "\nafter:", after)
	# 改行の後の `{` は，呼出の接尾辞の直後と本体の開始の他では，明示したセミコロンで区切った独立の木と同じ文の区切を持つ
	for statement in (
		"if(count) { delta() }",
		"if(count) delta() else { delta() }",
		"while(count) { delta() }",
		"for(item in count) { delta() }",
		"do { delta() } while(count)",
		"when(count) { 1 -> delta() }",
		"try { delta() } catch(item: Item) { delta() }",
		"try { delta() } finally { delta() }",
		"object : Item {}",
		"fun() { delta() }",
		"fun item() { delta() }",
		"class Item {}",
		"{ delta() }",
		"val item = if(count) { 1 } else { 2 }",
		"val item: Item",
		"item[0]",
		"item()!!",
		"item() as Item",
		"(item)",
		"\"item\"",
		"1",
		"item",
		"item.count",
		"return"
	):
		for gap in "\n", "\n// item\n", "\n/* item /* count */ */\n":
			source = f"fun alpha() {{\n{statement}{gap}{{ beta() }}\n}}\n"
			expected = sexpression(original, source.replace(statement + gap, statement + ";" + gap), "kotlin")
			after = sexpression(extended, source, "kotlin")
			count += 1
			if after != expected or ERROR_NODE.search(after):
				failures += 1
				print("FAIL Kotlin brace after statement:", source, "\nexpected:", expected, "\nafter:", after)
	# ラベルの直後の修飾子と同じ綴りの語は式であり，次の行の宣言へ続けない
	for label in "item@ ", "@Item item@ ":
		for word in "data", "open", "inline", "infix", "suspend":
			for following in "class Box", "val box = 1", "fun box() {}":
				source = f"fun alpha() {{\n{label}{word}\n{following}\n}}\n"
				expected = sexpression(original, source.replace(word + "\n", word + ";\n"), "kotlin")
				after = sexpression(extended, source, "kotlin")
				count += 1
				if after != expected or ERROR_NODE.search(after):
					failures += 1
					print("FAIL Kotlin modifier word after label:", source, "\nexpected:", expected, "\nafter:", after)
	# 呼出の接尾辞の直後のラムダと，宣言・制御構文の本体は，改行を挟んでも同じ行に続く形と同じ木で読む
	for source in (
		"fun alpha() {\nbeta()\n{ delta() }\n}\n",
		"fun alpha() {\nbeta<Item>\n{ delta() }\n}\n",
		"fun alpha() {\nbeta(1) { item() }\n{ delta() }\n}\n",
		"fun alpha() {\nval item = beta.count { item() }\n{ delta() }\n}\n",
		"fun alpha() {\nif(count) beta()\n{ delta() }\n}\n",
		"fun alpha()\n{ beta() }\n",
		"fun alpha(): Item\n{ beta() }\n",
		"fun <Item> alpha() where Item : Count\n{ beta() }\n",
		"class Box\n{ val item = 1 }\n",
		"class Box : Item, Count()\n{ val item = 1 }\n",
		"class Box : Item by beta\n{ val item = 1 }\n",
		"enum class Box\n{ Item, Count }\n",
		"object Box\n{ val item = 1 }\n",
		"class Box {\ncompanion object\n{ val item = 1 }\n}\n",
		"class Box {\nconstructor() : this(1)\n{ beta() }\n}\n",
		"class Box {\nval item: Item\nget()\n{ return beta() }\n}\n",
		"val item = object\n{ val count = 1 }\n",
		"val item = object : Item\n{ val count = 1 }\n",
		"val item = fun(): Item\n{ beta() }\n"
	):
		expected = sexpression(original, source.replace("\n{", " {"), "kotlin")
		after = sexpression(extended, source, "kotlin")
		count += 1
		if after != expected or ERROR_NODE.search(after):
			failures += 1
			print("FAIL Kotlin brace continuation:", source, "\nexpected:", expected, "\nafter:", after)
	# プライマリーコンストラクター・アノテーションの改行の読みは元の文法の儘とする
	for source in "class Box\n(count: Int)\n", "@Mark\n(1) class Box\n":
		before: str = sexpression(original, source, "kotlin", True)
		after = sexpression(extended, source, "kotlin", True)
		count += 1
		if before != after:
			failures += 1
			print("FAIL Kotlin constructor boundary:", source, "\nbefore:", before, "\nafter:", after)
	# 上位型と委譲の型の，`suspend` と括弧の在る関数の型は，其れ等の無い関数の型と同じ木で読む
	for frame in (
		"class Box<T> : @\n",
		"class Box<T>(alpha: Beta) : @ by alpha\n",
		"class Box<T>(alpha: Beta) : @ by alpha { }\n",
		"class Box<T>(alpha: Beta) : Beta, @ by alpha, Count\n",
		"val count = object : @ by alpha { }\n"
	):
		expected = sexpression(original, frame.replace("@", "() -> T"), "kotlin")
		for supertype in "suspend () -> T", "(() -> T)", "(suspend () -> T)", "((suspend () -> T))":
			source = frame.replace("@", supertype)
			after = sexpression(extended, source, "kotlin")
			count += 1
			if after != expected or ERROR_NODE.search(after):
				failures += 1
				print("FAIL Kotlin function supertype:", source, "\nexpected:", expected, "\nafter:", after)
	# 上位型の委譲の式は括弧の外に末尾のラムダを持たず，後の `{` を宣言の本体とする
	for delegate in (
		"alpha + beta",
		"alpha * beta",
		"alpha .. beta",
		"alpha list beta",
		"alpha ?: beta",
		"alpha < beta",
		"alpha == beta",
		"alpha && beta",
		"alpha || beta",
		"-alpha",
		"alpha + -beta",
		"alpha + beta()",
		"alpha + (beta { })"
	):
		expected = sexpression(original, f"class Box : Item by {delegate}\n", "kotlin").removesuffix("))") + " (class_body)))"
		for gap in " ", "\n":
			source = f"class Box : Item by {delegate}{gap}{{ }}\n"
			after = sexpression(extended, source, "kotlin")
			count += 1
			if after != expected or ERROR_NODE.search(after):
				failures += 1
				print("FAIL Kotlin delegation body:", source, "\nexpected:", expected, "\nafter:", after)
	# 型の実引数を持つ接尾辞は，公式の文法の `postfixUnaryExpression` の通り直前の後置の式だけに付き，型の実引数の無い形と同じ結合で読む
	type_arguments: str = "(type_arguments (type_projection (user_type (type_identifier)))) "
	for operand in (
		"alpha<Item>()",
		"alpha<Item>(1) { 2 }",
		"alpha<Item> { 2 }",
		"alpha.beta<Item>()",
		"alpha?.beta<Item>(1).count",
		"alpha()<Item>()[0]",
		"alpha<Item>().beta<Item>()!!",
		"alpha<Item>.beta()"
	):
		source = "fun list() {\n" + "".join(
			frame.replace("@", operator).replace("#", operand) + "\n" for operator in
			"* / % + - .. ..< to ?: in !in < > <= >= == != === !== && ||".split() for frame in
			("box(delta @ #)", "box(# @ delta)", "box((delta @ #) * 3)", "box(3 - (delta @ #))", "box(-(delta @ #))")
		) + "".join(
			frame.replace("#", operand) + "\n" for frame in
			("box(!#)", "box(# as Item)", "box(delta as? Item ?: #)", "delta += #", "delta = delta + #", "return delta + #")
		) + "}\n"
		expected = sexpression(original, source.replace("<Item>", ""), "kotlin")
		after = sexpression(extended, source, "kotlin")
		count += 1
		if (
			after.replace(type_arguments, "") != expected or after.count(type_arguments) != source.count("<Item>") or
			ERROR_NODE.search(after)
		):
			failures += 1
			print("FAIL Kotlin type argument operand:", source, "\nexpected:", expected, "\nafter:", after)
	for delegate in "alpha<Item>()", "alpha.beta<Item>(1)", "alpha + beta<Item>()", "alpha<Item>().beta":
		expected = (
			sexpression(original, f"class Box : Item by {delegate.replace('<Item>', '')}\n", "kotlin").removesuffix("))") +
			" (class_body)))"
		)
		source = f"class Box : Item by {delegate} {{ }}\n"
		after = sexpression(extended, source, "kotlin")
		count += 1
		if after.replace(type_arguments, "") != expected or after.count(type_arguments) != 1 or ERROR_NODE.search(after):
			failures += 1
			print("FAIL Kotlin delegation type arguments:", source, "\nexpected:", expected, "\nafter:", after)
	# 比較の `<` は，型の並びを `>` 迄読める時だけ型の実引数の開きと為り，比較の連なりは左から結ぶ
	name: str = "(simple_identifier)"
	argument: str = "(type_projection (user_type (type_identifier)))"
	for value, tree in (
		("alpha < beta", f"(comparison_expression {name} {name})"),
		("alpha < beta < count", f"(comparison_expression (comparison_expression {name} {name}) {name})"),
		(
			"alpha < beta && count > delta",
			f"(conjunction_expression (comparison_expression {name} {name}) (comparison_expression {name} {name}))"
		),
		("alpha < beta == count", f"(equality_expression (comparison_expression {name} {name}) {name})"),
		("alpha + beta < count", f"(comparison_expression (additive_expression {name} {name}) {name})"),
		(
			"alpha < beta > (count)",
			f"(call_expression {name} (call_suffix (type_arguments {argument}) (value_arguments (value_argument {name}))))"
		),
		(
			"item(alpha < beta, count > (delta))",
			f"(call_expression {name} (call_suffix (value_arguments (value_argument (call_expression {name} " +
			f"(call_suffix (type_arguments {argument} {argument}) (value_arguments (value_argument {name}))))))))"
		)
	):
		source = f"val list = {value}\n"
		expected = f"(source_file (property_declaration (binding_pattern_kind) (variable_declaration {name}) {tree}))"
		after = sexpression(extended, source, "kotlin")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Kotlin comparison:", source, "\nexpected:", expected, "\nafter:", after)
	# 改行とコメントの後の `->` は，前の行のラムダの仮引数・関数の型・分岐の条件の続きとして，改行の無い形と同じ木で読む
	for source in (
		"val alpha = { beta\n\t-> beta }\n",
		"val alpha = { beta,\n\tcount\n\t->\n\tbeta }\n",
		"val alpha = { beta: Count\n\t-> beta }\n",
		"val alpha = { (beta, count)\n\t-> beta }\n",
		"val alpha = { beta /* count */\n\t-> beta }\n",
		"val alpha = { beta\n\t/* count */ -> beta }\n",
		"val alpha = { beta: (Count)\n\t-> Count\n\t-> beta }\n",
		"val alpha: (Beta)\n\t-> Beta = count\n",
		"val alpha = when(beta) {\n\t1\n\t-> 2\n\telse\n\t-> 3\n}\n"
	):
		expected = sexpression(original, source.replace("\n\t->", " ->").replace("\n\t/*", " /*"), "kotlin")
		after = sexpression(extended, source, "kotlin")
		count += 1
		if after != expected or ERROR_NODE.search(after):
			failures += 1
			print("FAIL Kotlin arrow after line break:", source, "\nexpected:", expected, "\nafter:", after)
	for source in "val alpha = { beta // count\n\t-> beta }\n", "val alpha = { beta\n\t// count\n\t-> beta }\n":
		expected = sexpression(original, "val alpha = { beta /* count */ -> beta }\n", "kotlin").replace(
			"multiline_comment",
			"line_comment"
		)
		after = sexpression(extended, source, "kotlin")
		count += 1
		if after != expected or ERROR_NODE.search(after):
			failures += 1
			print("FAIL Kotlin arrow after line comment:", source, "\nexpected:", expected, "\nafter:", after)
	# 改行とコメントの後の `;` は，コメントの前の文を終える物として，改行の無い形と同じ木で読む
	for source in (
		"fun alpha() { beta()@; count() }\n",
		"class Box {\nfun alpha() {}@; fun beta() {}\n}\n",
		"val alpha = beta@; get() = 1\n"
	):
		for comment in "/* count */", "/* count /* item */ */":
			expected = sexpression(original, source.replace("@", " " + comment), "kotlin")
			after = sexpression(extended, source.replace("@", "\n" + comment), "kotlin")
			count += 1
			if after != expected or ERROR_NODE.search(after):
				failures += 1
				print("FAIL Kotlin terminator after comment:", source, "\nexpected:", expected, "\nafter:", after)
	# `if` の本体と `else` の間の `;` は `if` の内側に読み，`;` の無い形と同じ木とする
	for source in (
		"fun alpha() { if(beta) count()@ else item() }\n",
		"fun alpha() { if(beta) count()@\nelse item()\n}\n",
		"fun alpha() { if(beta) count()\n@ else item() }\n",
		"fun alpha() { if(beta) count()@ // item\nelse item() }\n",
		"fun alpha() { if(beta) count()@ /* item */ else item() }\n",
		"fun alpha() { if(beta) count()\n/* item */@ else item() }\n",
		"fun alpha() { if(beta) count()\n/* item /* count */ */@ else item() }\n",
		"fun alpha() { if(beta) count()@ else;\nitem()\n}\n",
		"fun alpha() { if(beta) { count() }@ else { item() } }\n",
		"fun alpha() { if(beta) if(count) item()@ else item(1) }\n",
		"fun alpha() { if(beta) while(count) item()@ else item(1) }\n",
		"fun alpha() { if(beta) count = 1@ else count = 2 }\n",
		"fun alpha() { if(beta) return@ else count() }\n",
		"val alpha = if(beta) count@ else item\n",
		"fun alpha() = when(beta) { 1 -> if(count) item@ else 2\nelse -> 3 }\n",
		"if(beta) count()@ else item()\n"
	):
		expected = sexpression(original, source.replace("@", ""), "kotlin")
		after = sexpression(extended, source.replace("@", ";"), "kotlin")
		count += 1
		if after != expected or ERROR_NODE.search(after):
			failures += 1
			print("FAIL Kotlin terminator before else:", source, "\nexpected:", expected, "\nafter:", after)
	# 空の本体の `;` は文の区切を兼ね，同じ行の次の文を，改行の後の文と同じ木で読む
	for source in (
		"fun alpha() { if(beta);@ count() }\n",
		"fun alpha() { if(beta);@ item }\n",
		"fun alpha() { if(beta);@ /* item */ count() }\n",
		"fun alpha() { if(beta);@ val item = 1 }\n",
		"fun alpha() { while(beta);@ count() }\n",
		"fun alpha() { for(beta in count);@ item() }\n",
		"fun alpha() { if(beta) count() else;@ item() }\n",
		"fun alpha() { if(beta) count() else\n;@ return }\n",
		"fun alpha() { if(beta) count() else;@ ; item() }\n",
		"fun alpha() = when(beta) { 1 -> if(count);@ else -> 2 }\n"
	):
		expected = sexpression(original, source.replace("@", "\n"), "kotlin")
		after = sexpression(extended, source.replace("@", ""), "kotlin")
		count += 1
		if after != expected or ERROR_NODE.search(after):
			failures += 1
			print("FAIL Kotlin statement after empty body:", source, "\nexpected:", expected, "\nafter:", after)
	# 空の本体の後の行の `{` で始まるラムダは，空の本体を受手とする呼出の実引数でなく，次の文とする
	expected = sexpression(original, "fun alpha() { if(beta) {}; { count() } }\n", "kotlin").replace(
		" consequence: (control_structure_body)",
		""
	)
	for gap in " ", "\n", "\n// item\n", " /* item */ ":
		source = "fun alpha() { if(beta);" + gap + "{ count() } }\n"
		after = sexpression(extended, source, "kotlin")
		count += 1
		if re.sub(r"\((line|multiline)_comment\) ", "", after) != expected or ERROR_NODE.search(after):
			failures += 1
			print("FAIL Kotlin lambda after empty body:", source, "\nexpected:", expected, "\nafter:", after)
	# `for` の空の本体の `;` の後の `else` は，波括弧の空の本体の後の `else` と同じ `if` の枝とする
	expected = sexpression(original, "fun alpha() { if(beta) for(count in item) {} else list() }\n", "kotlin").replace(
		" (control_structure_body)",
		""
	)
	for gap in "", "\n", " /* item */":
		source = "fun alpha() { if(beta) for(count in item)" + gap + "; else list() }\n"
		after = sexpression(extended, source, "kotlin")
		count += 1
		if after.replace(" (multiline_comment)", "") != expected or ERROR_NODE.search(after):
			failures += 1
			print("FAIL Kotlin else after empty loop body:", source, "\nexpected:", expected, "\nafter:", after)
	# `for` の次の行に始まる本体を，見出と同じ行に始まる本体と同じ木で読む
	for source in (
		"fun alpha() { for(beta in count)@item()\nlist() }\n",
		"fun alpha() { for(beta in count)@list[beta] = item }\n",
		"fun alpha() { for((beta, count) in item)@list() }\n",
		"fun alpha() { for(beta in count)@{ item() } }\n",
		"fun alpha() { for(beta in count)@@Item list() }\n",
		"fun alpha() { for(beta in count) for(item in beta)@list() }\n",
		"fun alpha() { if(beta) for(count in item)@list() else count() }\n"
	):
		expected = sexpression(original, source.replace("@", " ", 1), "kotlin")
		for gap in "\n", "\n\n", " // text\n", "\n/* text */ ":
			after = sexpression(extended, source.replace("@", gap, 1), "kotlin")
			count += 1
			if re.sub(r"\((line|multiline)_comment\) ", "", after) != expected or ERROR_NODE.search(after):
				failures += 1
				print("FAIL Kotlin loop body on next line:", source, repr(gap), "\nexpected:", expected, "\nafter:", after)
	# `when` の節の前の `;`，`else` で始まる別の名前，`@` に続く名前・対象・`[` は元の文法の木の儘とする
	for source in (
		"fun alpha() = when(beta) { 1 -> count; else -> item }\n",
		"fun alpha() = when(beta) { 1 -> if(count) item; else -> 2 }\n",
		"fun alpha() = when(beta) { 1 -> count; else if item -> 2\nelse -> 3 }\n",
		"fun alpha() { if(beta) count(); elsewhere() }\n",
		"fun alpha() { if(beta) count(); `else`() }\n",
		"fun alpha() { if(beta); else count() }\n",
		"fun alpha() { if(beta) while(count); else item() }\n",
		"@file: Beta\n",
		"@get: Beta val alpha = 1\n",
		"@[Beta Count] val alpha = 1\n",
		"fun alpha(beta: @Count Item) { @Item beta() }\n"
	):
		before = sexpression(original, source, "kotlin")
		after = sexpression(extended, source, "kotlin")
		count += 1
		if before != after or ERROR_NODE.search(after):
			failures += 1
			print("FAIL Kotlin tree changed:", source, "\nbefore:", before, "\nafter:", after)
	# 公式の処理系が拒む近い形は，拡張の後もエラーとする
	for source in (
		"val alpha = { beta -> count\n\t-> beta }\n",
		"val alpha = beta\n-> count\n",
		"class Box : () by alpha\n",
		"fun alpha() { while(beta) count(); else item() }\n",
		"fun alpha() { for(beta in count) }\n",
		"fun alpha() { if(beta) count();; else item() }\n",
		"@ Beta val alpha = 1\n",
		"@\nBeta\nval alpha = 1\n",
		"@ [Beta] val alpha = 1\n",
		"@ file: Beta\n",
		"fun alpha() { @ Beta count() }\n"
	):
		after = sexpression(extended, source, "kotlin")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL Kotlin invalid source accepted:", source, "\nafter:", after)
	# 文の位置の括弧の中が名前で始まる形は代入として読み，`val` / `var` で始まる形とラムダの仮引数は元の文法の儘とする
	for source, expected in (
		(
			"fun f(){\ndata[key] = value\ng()\n}\n",
			"(source_file (function_declaration (simple_identifier) (function_value_parameters) (function_body (statements " +
			"(assignment (directly_assignable_expression (simple_identifier) (indexing_suffix (simple_identifier))) (simple_identifier)) " +
			"(call_expression (simple_identifier) (call_suffix (value_arguments)))))))"
		),
		(
			"fun f(){\n(item) = value\ng()\n}\n",
			"(source_file (function_declaration (simple_identifier) (function_value_parameters) (function_body (statements " +
			"(assignment (directly_assignable_expression (parenthesized_expression (simple_identifier))) (simple_identifier)) " +
			"(call_expression (simple_identifier) (call_suffix (value_arguments)))))))"
		)
	):
		after = sexpression(extended, source, "kotlin")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Kotlin destructuring assignment:", source, "\nexpected:", expected, "\nafter:", after)
	for source in "fun f(){\n(val a, val b) = p\n[val c, d] = q\n}\n", "val l = { (a, b) -> a }\nval m = { [a, b] -> a }\n":
		before = sexpression(original, source, "kotlin", True)
		after = sexpression(extended, source, "kotlin", True)
		count += 1
		if before != after:
			failures += 1
			print("FAIL Kotlin destructuring changed:", source, "\nbefore:", before, "\nafter:", after)
	# `else` の後の `if` の本体と `else` の枝の代入は，左辺の接尾辞・前置の単項演算子の有無と繰返の本体の中かに依らず，`if` を左辺と読まず本体の代入の文として読む
	call: str = "(call_expression (simple_identifier) (call_suffix (value_arguments)))"
	member: str = "(directly_assignable_expression (simple_identifier) (navigation_suffix (simple_identifier)))"
	index: str = "(directly_assignable_expression (simple_identifier) (indexing_suffix (integer_literal)))"
	prefix_target: str = "(assignment (prefix_expression (simple_identifier)) (integer_literal))"
	for body, consequence, alternative in (
		("p.r = null", "(assignment " + member + " (null_literal))", ""),
		("xs[0] = 1", "(assignment " + index + " (integer_literal))", ""),
		("p.n += 2", "(assignment " + member + " (integer_literal))", ""),
		("p.r = null else p.s = 1", "(assignment " + member + " (null_literal))", "(assignment " + member + " (integer_literal))"),
		("d() else p.s = 1", call, "(assignment " + member + " (integer_literal))"),
		("d() else xs[0] = 1", call, "(assignment " + index + " (integer_literal))"),
		("d() else p.n += 2", call, "(assignment " + member + " (integer_literal))"),
		("list() += 1", "(assignment (directly_assignable_expression " + call + ") (integer_literal))", ""),
		(
			"x.items() += 1",
			"(assignment (directly_assignable_expression (call_expression (navigation_expression (simple_identifier) " +
			"(navigation_suffix (simple_identifier))) (call_suffix (value_arguments)))) (integer_literal))",
			""
		),
		(
			"(x) = 1",
			"(assignment (directly_assignable_expression (parenthesized_expression (simple_identifier))) (integer_literal))",
			""
		),
		("this += 1", "(assignment (directly_assignable_expression (this_expression)) (integer_literal))", ""),
		("d() else g() += 1", call, "(assignment (directly_assignable_expression " + call + ") (integer_literal))"),
		(
			"if(d) g() += 1",
			"(if_expression condition: (simple_identifier) consequence: (control_structure_body " +
			"(assignment (directly_assignable_expression " + call + ") (integer_literal))))",
			""
		),
		(
			"while(d) p.r = 1",
			"(while_statement (simple_identifier) (control_structure_body (assignment " + member + " (integer_literal))))",
			""
		),
		(
			"d() else while(e) this += 1",
			call,
			"(while_statement (simple_identifier) (control_structure_body " +
			"(assignment (directly_assignable_expression (this_expression)) (integer_literal))))"
		),
		("-x += 1", prefix_target, ""),
		("--x -= 1", prefix_target, ""),
		(
			"-x.y += 1",
			"(assignment (prefix_expression (navigation_expression (simple_identifier) (navigation_suffix (simple_identifier)))) " +
			"(integer_literal))",
			""
		),
		("d() else !x += 4", call, prefix_target),
		("while(d) -x += 1", "(while_statement (simple_identifier) (control_structure_body " + prefix_target + "))", "")
	):
		source = "fun f(){\nif(a) g() else if(c) " + body + "\n}\n"
		expected = (
			"(source_file (function_declaration (simple_identifier) (function_value_parameters) (function_body (statements " +
			"(if_expression condition: (simple_identifier) consequence: (control_structure_body " + call + ") " +
			"alternative: (control_structure_body (if_expression condition: (simple_identifier) consequence: (control_structure_body " +
			consequence + ")" + (" alternative: (control_structure_body " + alternative + ")" if alternative else "") + ")))))))"
		)
		after = sexpression(extended, source, "kotlin")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Kotlin control body assignment:", source, "\nexpected:", expected, "\nafter:", after)
	# 文の位置の前置の単項演算子で始まる左辺の複合代入は，公式の文法の `assignableExpression` の通り代入の文として読む
	for line, target in (
		("-x += 1", "(prefix_expression (simple_identifier))"),
		("!x -= 1", "(prefix_expression (simple_identifier))"),
		("-!x *= 2", "(prefix_expression (prefix_expression (simple_identifier)))"),
		("-x[0] += 1", "(prefix_expression (indexing_expression (simple_identifier) (indexing_suffix (integer_literal))))")
	):
		source = "fun f(){\n" + line + "\n}\n"
		expected = (
			"(source_file (function_declaration (simple_identifier) (function_value_parameters) (function_body (statements " +
			"(assignment " + target + " (integer_literal))))))"
		)
		after = sexpression(extended, source, "kotlin")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Kotlin prefix compound assignment:", source, "\nexpected:", expected, "\nafter:", after)
	# `as` / `as?` の右辺の型の型引数で終わる２行の後にネストした `if` の本体の代入の行が続く入力は，型引数と本体の代入の文として読む
	cast_type: str = (
		"(as_expression (simple_identifier) (user_type (type_identifier) (type_identifier) (type_arguments (type_projection " +
		"(user_type (type_identifier))))))"
	)
	for operator in "as", "as?":
		source = (
			"fun f(){\nval v = q " + operator + " A.B<C>\nval p = q " + operator + " A.B<D>\n" +
			"if(a) g() else if(c) if(d) e else if(f) this += 1\n}\n"
		)
		expected = (
			"(source_file (function_declaration (simple_identifier) (function_value_parameters) (function_body (statements " +
			"(property_declaration (binding_pattern_kind) (variable_declaration (simple_identifier)) " + cast_type + ") " +
			"(property_declaration (binding_pattern_kind) (variable_declaration (simple_identifier)) " + cast_type + ") " +
			"(if_expression condition: (simple_identifier) consequence: (control_structure_body " + call + ") " +
			"alternative: (control_structure_body (if_expression condition: (simple_identifier) consequence: (control_structure_body " +
			"(if_expression condition: (simple_identifier) consequence: (control_structure_body (simple_identifier)) " +
			"alternative: (control_structure_body (if_expression condition: (simple_identifier) consequence: (control_structure_body " +
			"(assignment (directly_assignable_expression (this_expression)) (integer_literal))))))))))))))"
		)
		after = sexpression(extended, source, "kotlin")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Kotlin cast type arguments:", source, "\nexpected:", expected, "\nafter:", after)
	# 元の文法が正しく読む代入の左辺と本体の代入は，無名トークン・範囲・フィールドも含めて元の文法の儘とする
	for line in (
		"if(c) p.r = null",
		"if(c) x = 1 else y = 2",
		"x = if(c) a else b",
		"while(c) if(d) p.r = 1",
		"for(x in y) a.b += 1",
		"do a.b = 1 while(c)",
		"(a as B).x = 1",
		"a?.b = 1",
		"a!!.b = 1",
		"x[1][2] = 3",
		"this.x = 1",
		"super.x = 1",
		"f().x = 1",
		"l@ a.b = 1",
		"@A a.b = 1",
		"x.y++",
		"g() += 1",
		"a.g() += 1",
		"this += 1",
		"if(c) { a } else { b } += 1",
		"if(c) { a } += 1",
		"if(a) g() += 1 else h() += 2",
		"if(a) g() else if(c) x = 1",
		"if(a) g() else if(c) d else e = 1",
		"if(a) g() else if(c) while(d) { p.r = 1 }",
		"if(a) g() else this += 1",
		"x = -y",
		"x += -y",
		"if(c) -x else y",
		"val v = if(c) -x else -y",
		"a - x",
		"a\n-x",
		"a\n--x",
		"a // b\n-x",
		"a /* b */\n--x",
		"a\n/* b */ -x"
	):
		source = "fun f(){\n" + line + "\n}\n"
		before = sexpression(original, source, "kotlin", True)
		after = sexpression(extended, source, "kotlin", True)
		count += 1
		if before != after:
			failures += 1
			print("FAIL Kotlin assignment changed:", source, "\nbefore:", before, "\nafter:", after)
	# 公式の文法が予約する語は，其の語を置けない位置でも名前として読まない
	for source in (
		"val alpha = else\n",
		"val else = 1\n",
		"fun else() {}\n",
		"fun alpha() { beta(else) }\n",
		"fun alpha() { else.beta() }\n",
		"fun alpha(beta: Int) { when(beta) { 1 -> else } }\n",
		"fun alpha(beta: Int) { when(beta) {\n1 -> else \"b\"\ncount + 1 -> item\n} }\n",
		"fun alpha() { beta(typealias, val) }\n",
		"fun alpha() { return@else 1 }\n",
		"class Box { fun alpha() { this@else.beta() } }\n"
	):
		after = sexpression(extended, source, "kotlin")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL Kotlin reserved word accepted as name:", source, "\nafter:", after)
	# 予約語の正しい位置，バッククォートの名前，文字列の `$` に続く語，文脈依存の語は，元の文法の木を保つ
	for source in (
		"fun alpha(beta: Int) { when(beta) { is Int -> 1; !in 1..2 -> 2; else -> 3 } }\n",
		"val `else` = `when` + `fun`()\n",
		"val alpha = \"$this $data ${this} $`else`\"\n",
		"fun alpha() { beta@ while(true) { if(count) break@beta else continue@beta } }\n",
		"fun alpha() { items.forEach { return@forEach } }\n",
		"class Box { fun alpha() { this@Box.beta(); super@Box.beta(); super<Item>@Box.beta() } }\n",
		"val alpha = Box::class\n",
		"val alpha = object : Box by beta {}\n",
		"fun alpha() { val data = value; val open = inner + sealed; get(set, field, by, where, dynamic) }\n",
		"annotation class Alpha(val inline: Int, val value: Int)\n",
		"fun alpha() { do beta() while(count) }\n",
		"val alpha = beta as? Int ?: throw Box()\n",
		"val alpha: Box? = null\n"
	):
		before = sexpression(original, source, "kotlin", True)
		after = sexpression(extended, source, "kotlin", True)
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Kotlin name changed:", source, "\nbefore:", before, "\nafter:", after)
	# 名前を置ける位置の `import` は，同じ行でも前の文を終えず，普通の名前と同じ木で読む
	for source in (
		"fun alpha() { return % }\n",
		"fun alpha() { return % + 1 }\n",
		"fun alpha() { return %(1) }\n",
		"fun alpha() { return@alpha %.item }\n",
		"fun alpha() { return /* item */ %[0] }\n",
		"fun alpha() { if(count) return % else return % }\n",
		"fun alpha() { count % 2; item = count() % 2 % 3 }\n",
		"val alpha = count % %\n"
	):
		expected = sexpression(original, source.replace("%", "beta"), "kotlin")
		after = sexpression(extended, source.replace("%", "import"), "kotlin")
		count += 1
		if after != expected or ERROR_NODE.search(after):
			failures += 1
			print("FAIL Kotlin import as name:", source, "\nexpected:", expected, "\nafter:", after)
	# 見出の後の次の見出と宣言は，同じ行に在っても，改行の後の物と同じ木で読む
	for header in "package alpha.beta", "import alpha", "import alpha.beta", "import alpha.*", "import alpha as beta":
		for following in (
			"import count",
			"class Box",
			"class Box {}",
			"val count = 1",
			"fun count() {}",
			"typealias Box = Item",
			"private val count = 1",
			"@Item class Box",
			"/* item */ object Box"
		):
			expected = sexpression(original, f"{header}\n{following}\n", "kotlin")
			after = sexpression(extended, f"{header} {following}\n", "kotlin")
			count += 1
			if after != expected or ERROR_NODE.search(after):
				failures += 1
				print("FAIL Kotlin line after header:", header, following, "\nexpected:", expected, "\nafter:", after)
	# 代入と繰返の前に並べたラベルとアノテーションは，順を問わず，アノテーションが後続の全体に付く木に為る
	annotation: str = "(annotation (user_type (type_identifier)))"
	for statement in "while(item) beta()", "for(each in items) beta()", "do beta() while(item)", "item = 1":
		head, opening, tail = sexpression(original, f"fun alpha() {{ {statement} }}\n", "kotlin").partition("(statements ")
		body: str = tail.removesuffix("))))")
		for prefix, tree in (
			("alpha@ @Beta", f"(label) (annotated_expression {annotation} {body})"),
			("@Beta alpha@", f"(annotated_expression {annotation} (label) {body})"),
			("alpha@ @Beta count@", f"(label) (annotated_expression {annotation} (label) {body})"),
			("@Beta alpha@ @Beta", f"(annotated_expression {annotation} (label) (annotated_expression {annotation} {body}))")
		):
			after = sexpression(extended, f"fun alpha() {{ {prefix} {statement} }}\n", "kotlin")
			expected = f"{head}{opening}{tree}))))"
			count += 1
			if after != expected:
				failures += 1
				print("FAIL Kotlin labelled annotation:", prefix, statement, "\nexpected:", expected, "\nafter:", after)
	# コンストラクター・文境界の照合結果の返戻
	return count, failures

def verify_swift_inputs(source_dir: pathlib.Path, original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""既存の正常な木を保存し，読めなかった構文だけを新しく受理する事を確認する
	入力の総長 L・解析量 P・S 式の総長 S に対して O(L+P+S)
	引数：
		source_dir: ゴールデンテストの入力と期待を持つ作業ツリー
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: 入力が無い，又はパーサーが失敗した場合
		UnicodeDecodeError: ゴールデンテストの BOM が示すエンコーディングとして不正な場合
	"""
	# 空タプル以前の正常な宣言は元の木と照合し，修復する末尾は文法から定めた木と照合する
	path: pathlib.Path = source_dir / "test_data/golden/swift/lambda_argument.in"
	if not all(path.with_suffix(suffix).is_file() for suffix in (".in", ".out")):
		raise RuntimeError("missing Swift golden inputs")
	count: int = 0
	failures: int = 0
	for suffix in ".in", ".out":
		candidate: pathlib.Path = path.with_suffix(suffix)
		source: str = read_golden_text(candidate)
		prefix, separator, tail = source.partition("let emptyValue")
		if not separator or not tail:
			raise RuntimeError("missing Swift tuple regression tail")
		before: str = sexpression(original, prefix, "swift", True)
		after: str = sexpression(extended, prefix, "swift", True)
		count += 1
		if before != after:
			failures += 1
			print("FAIL Swift golden prefix changed:", candidate, "\nbefore:", before, "\nafter:", after)
		declaration: str = "(property_declaration (value_binding_pattern) name: (pattern bound_identifier: (simple_identifier)) value: "
		tuple_tree: str = "(tuple_expression)"
		parameter: str = "(lambda_parameter name: (simple_identifier) name: (user_type (type_identifier)))"
		expected_tail: str = " ".join(
			(
				declaration + tuple_tree + ")",
				declaration + "(call_expression (simple_identifier) (call_suffix (value_arguments (value_argument value: " + tuple_tree +
				")))))",
				declaration + "(tuple_expression value: " + tuple_tree + " value: (tuple_expression value: (integer_literal) value: " +
				tuple_tree + ")))",
				declaration + "(array_literal element: " + tuple_tree + "))",
				declaration + "(array_literal element: " + tuple_tree + " element: " + tuple_tree + "))",
				declaration + "(lambda_literal type: (lambda_function_type (lambda_function_type_parameters " + parameter + " " + parameter +
				")) " +
				"(statements (call_expression (simple_identifier) (call_suffix (value_arguments (value_argument value: (simple_identifier)) " +
				"(value_argument value: (simple_identifier))))))))",
				*[
					declaration + "(call_expression (call_expression (simple_identifier) (call_suffix (value_arguments))) " +
					"(call_suffix (lambda_literal (statements (call_expression (simple_identifier) (call_suffix (value_arguments " +
					"(value_argument value: (simple_identifier))))))))))"
				] * 2
			)
		)
		expected: str = sexpression(original, prefix, "swift")[:-1] + " " + expected_tail + ")"
		after = sexpression(extended, source, "swift")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Swift golden tuple or lambda tree:", candidate, "\nexpected:", expected, "\nafter:", after)
	# 条件コンパイルの専用構文を，元の文法と同じ木で読み，呼出又は中置の演算へ読み替えない
	for source, expected in (
		("#if hasFeature(Alpha)\n#endif\n", "(source_file (directive (simple_identifier)) (directive))"),
		("#if hasAttribute(Sendable)\n#endif\n", "(source_file (directive (simple_identifier)) (directive))"),
		("#if compiler(>=5.9)\n#endif\n", "(source_file (directive (integer_literal) (integer_literal)) (directive))"),
		("#if swift(<6)\n#endif\n", "(source_file (directive (integer_literal)) (directive))")
	):
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if not before == after == expected:
			failures += 1
			print("FAIL Swift compilation condition:", source.strip(), "\nexpected:", expected, "\nbefore:", before, "\nafter:", after)
	# 条件の関数は名前に依らず同じ行の `(` 迄を条件へ読み，次の行の `(` は後続の文とする
	named: str = "(simple_identifier)"
	release: str = "(integer_literal) (integer_literal)"
	called: str = f"(call_expression {named} (call_suffix (value_arguments)))"
	for source, expected in (
		("#if _alpha(beta)\ncount()\n#endif\n", f"(directive {named} {named}) {called} (directive)"),
		("#if _alpha (beta)\ncount()\n#endif\n", f"(directive {named} {named}) {called} (directive)"),
		("#if A\n#elseif _alpha(beta)\ncount()\n#endif\n", f"(directive {named}) (directive {named} {named}) {called} (directive)"),
		("#if A || alpha(beta)\n#endif\n", f"(directive {named} {named} {named}) (directive)"),
		("#if !(alpha(beta) && os(iOS))\n#endif\n", f"(directive {named} {named} {named}) (directive)"),
		("#if alpha(beta.count, item)\n#endif\n", f"(directive {named} {named} {named} {named}) (directive)"),
		("#if alpha(>=1.2, beta: 1.2)\n#endif\n", f"(directive {named} {release} {named} {release}) (directive)"),
		("#if alpha(\"1.2\",)\n#endif\n", f"(directive {named} (line_string_literal text: (line_str_text))) (directive)"),
		("#if hasFeature(\"1.2\")\n#endif\n", "(directive (line_string_literal text: (line_str_text))) (directive)"),
		("#if hasFeature\n(beta)\n#endif\n", f"(directive {named}) (tuple_expression value: {named}) (directive)"),
		("#if alpha(\n\tbeta\n)\n#endif\n", f"(directive {named} {named}) (directive)"),
		("#if os(iOS,) || swift(>=1.2,)\n#endif\n", f"(directive {named} {release}) (directive)"),
		("#if A\n(beta)\n#endif\n", f"(directive {named}) (tuple_expression value: {named}) (directive)"),
		("#if A && B\n(beta)\n#endif\n", f"(directive {named} {named}) (tuple_expression value: {named}) (directive)")
	):
		after = sexpression(extended, source, "swift")
		count += 1
		if after != f"(source_file {expected})":
			failures += 1
			print("FAIL Swift condition function:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 三項演算子は右結合で，偽の枝に続く三項演算子を其の枝の中へ読む
	ternary: str = "(ternary_expression condition: (simple_identifier) if_true: (integer_literal) if_false: "
	source = "let alpha = beta ? 1 : count ? 2 : 3\n"
	expected = (
		"(source_file (property_declaration (value_binding_pattern) name: (pattern bound_identifier: (simple_identifier)) value: " +
		ternary + ternary + "(integer_literal)))))"
	)
	after = sexpression(extended, source, "swift")
	count += 1
	if after != expected:
		failures += 1
		print("FAIL Swift right associative ternary:", source.strip(), "\nexpected:", expected, "\nafter:", after)
	# 実ソースの失敗から自作した最小入力は，拡張前の失敗と拡張後の受理を対で確認する
	for source in (
		"let alpha: nonisolated(nonsending) () async -> Void = make()\n",
		"prefix operator /\nlet alpha = /Box.alpha\n",
		"let alpha = { (alpha: Int!, count: Int!) in alpha }\n",
		"let alpha = [()]\n",
		"guard case alpha + 1 = count else { return }\n"
	):
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if not is_newly_accepted(before, after):
			failures += 1
			print("FAIL Swift syntax extension:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# 新しく読む形は，拡張前の失敗と拡張後の木の両方を照合する
	call: str = "(macro_invocation (simple_identifier) (call_suffix (value_arguments (value_argument value: (integer_literal)))))"
	alpha: str = "(attribute (user_type (type_identifier)))"
	holder: str = "(class_declaration name: (type_identifier) body: "
	local: str = "(function_declaration name: (simple_identifier) body: (function_body (statements "
	bound: str = "name: (pattern bound_identifier: (simple_identifier)) value: (integer_literal))"
	span: str = "(range_expression start: (integer_literal) end: (integer_literal))"
	total: str = "(additive_expression lhs: (simple_identifier) rhs: (integer_literal))"
	for source, expected in (
		("func beta() {\n\t@Alpha #make(1)\n}\n", f"{local}(macro_declaration {alpha} {call}))))"),
		(
			"func beta() {\n\tnonisolated class Box {}\n}\n",
			f"{local}(class_declaration (member_modifier) name: (type_identifier) body: (class_body)))))"
		),
		("#if canImport(Box,)\n#endif\n", "(directive (simple_identifier)) (directive)"),
		(
			"precedencegroup Alpha {\n\thigherThan: Beta, Count\n}\n",
			"(precedence_group_declaration (simple_identifier) (precedence_group_attributes "
			"(precedence_group_attribute (simple_identifier) (simple_identifier) (simple_identifier))))"
		),
		("if case alpha + 1 = count {}\n", f"(if_statement condition: {total} condition: (simple_identifier))"),
		("while case alpha + 1 = count {}\n", f"(while_statement condition: {total} condition: (simple_identifier))"),
		("for case 1...3 in counts {}\n", f"(for_statement item: (pattern {span}) collection: (simple_identifier))")
	):
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if not ERROR_NODE.search(before) or after != f"(source_file {expected})":
			failures += 1
			print("FAIL Swift extended tree:", source.strip(), "\nbefore:", before, "\nexpected:", expected, "\nafter:", after)
	# マクロの呼出の属性・修飾子と，属性を囲む条件コンパイルは，元の文法が宣言の外と読む物も含めて，１つの宣言に属する
	guarded: str = f"(directive (simple_identifier)) {alpha} (directive)"
	for source, expected in (
		("@Alpha\n#make(1)\n", f"(macro_declaration (modifiers {alpha}) {call})"),
		("public #make(1)\n", f"(macro_declaration (modifiers (visibility_modifier)) {call})"),
		("struct Box {\n\t@Alpha #make(1)\n}\n", f"{holder}(class_body (macro_declaration (modifiers {alpha}) {call})))"),
		(
			"protocol Box {\n\t@Alpha #make(1)\n}\n",
			f"(protocol_declaration name: (type_identifier) body: (protocol_body (macro_declaration (modifiers {alpha}) {call})))"
		),
		("#if A\n@Alpha\n#endif\nlet count = 1\n", f"(property_declaration (modifiers {guarded}) (value_binding_pattern) {bound}"),
		(
			"struct Box {\n#if A\n\t@Alpha\n#endif\n\tlet count = 1\n}\n",
			f"{holder}(class_body (property_declaration (modifiers {guarded}) (value_binding_pattern) {bound}))"
		),
		(
			"func beta() {\n#if A\n\t@Alpha\n#endif\n\tlet count = 1\n}\n",
			f"{local}(property_declaration {guarded} (value_binding_pattern) {bound})))"
		),
		(
			"#if A\n@Alpha\n#elseif B\n@Alpha\n#else\n@Alpha\n#endif\nlet count = 1\n",
			f"(property_declaration (modifiers (directive (simple_identifier)) {alpha} (directive (simple_identifier)) {alpha} "
			f"(directive) {alpha} (directive)) (value_binding_pattern) {bound}"
		),
		(
			"#if A\n#if B\n@Alpha\n#endif\n#endif\nlet count = 1\n",
			f"(property_declaration (modifiers (directive (simple_identifier)) {guarded} (directive)) (value_binding_pattern) {bound}"
		),
		(
			"enum Box {\n#if A\n\t@Alpha\n#endif\n\tcase beta\n}\n",
			f"{holder}(enum_class_body (enum_entry (modifiers {guarded}) name: (simple_identifier))))"
		)
	):
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(before) or after != f"(source_file {expected})":
			failures += 1
			print("FAIL Swift declaration prefix:", source.strip(), "\nbefore:", before, "\nexpected:", expected, "\nafter:", after)
	# 列挙子・束縛のパターンと，宣言・列挙子・節・文を囲む条件コンパイルと，型の本体のマクロの呼出・診断は，元の文法の木を保つ
	for source in (
		"if case Box.alpha(1) = count {}\n",
		"if case .alpha(beta(1), 2) = count {}\n",
		"if case alpha = count {}\n",
		"if case (alpha(1), 2) = count {}\n",
		"if case let .alpha(beta) = count {}\n",
		"for case Box.alpha(1) in counts {}\n",
		"switch alpha {\n#if A\ncase 1:\n\tbeta()\n#endif\ndefault:\n\tbreak\n}\n",
		"for case let beta? in counts {}\n",
		"#if A\n@Alpha\nlet count = 1\n#else\n@Alpha\nlet beta = 1\n#endif\n",
		"switch alpha {\ncase 1:\n\tbeta()\n#if A\n@unknown\n#endif\ndefault:\n\tbreak\n}\n",
		"#if A\n#if B\n#endif\n#endif\n",
		"enum Box {\n#if A\n\tcase alpha\n#else\n\t@Beta case count\n#endif\n\tcase item\n}\n",
		"enum Box {\n#if A\n#if B\n\tindirect case alpha\n#endif\n#endif\n}\n",
		"enum Box {\n#if A\n\tvar alpha: Int { 1 }\n\tfunc beta() {}\n#endif\n}\n",
		"switch alpha {\ncase 1:\n\tbeta()\n#if A\ncase 2:\n\tcount()\n#endif\n@unknown default:\n\tbreak\n}\n",
		"switch alpha {\ncase 1:\n\tbeta()\n\t#if A\n\t@Beta let count = 1\n\t#endif\ndefault:\n\tbreak\n}\n",
		"func alpha() {\n\t#if A\n\t#error(\"a\")\n\t#endif\n}\n",
		"nonisolated(unsafe) let count = 1\n",
		"func beta() {\n\tnonisolated(unsafe) let count = 1\n}\n",
		"#if canImport(Box, _version: 1.2.3)\n#endif\n",
		"#if canImport(Box, _version: \"1.2\")\n#endif\n",
		"#make(1)\n#make { alpha }\n",
		"struct Box {\n\t#make(1)\n}\n",
		"enum Box {\n\tcase beta\n\t#make(1)\n}\n",
		"protocol Box {\n\t#make(1)\n}\n",
		"class Box {\n\t#warning(\"a\")\n\tvar alpha = 1\n}\n"
	):
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift pattern or directive changed:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# 公式の処理系が拒む近い形は，拡張の後もエラーとする
	for source in (
		"func alpha() { public #make(1) }\n",
		"#if canImport(Box, _version 1)\n#endif\n",
		"#if canImport(Box, beta)\n#endif\n",
		"#if alpha(beta(1))\n#endif\n",
		"#if A\npublic\n#endif\nlet count = 1\n",
		"#if A\n@Alpha\n#endif\n",
		"struct Box {\n#if A\n\t@Alpha\n#endif\n}\n",
		"#if A\n@Alpha\n#else\nlet beta = 1\n#endif\nlet count = 1\n",
		"nonisolated(alpha) let count = 1\n",
		"struct Box { @Alpha beta() }\n",
		"func alpha(#beta: Int) {}\n",
		"class Box {\n\tfunc alpha() {} /* note */ func beta() {}\n}\n",
		"let alpha = =beta\n",
		"let alpha = ?beta\n",
		"alpha(*/)\n",
		"let alpha = beta ->count\n",
		"alpha->beta()\n",
		"alpha(beta\n(count))\n",
		"let alpha = [beta\n[0]]\n",
		"let alpha = (beta ...)\n",
		"let alpha = { beta ... }\n",
		"default: while alpha {}\n",
		"struct let {}\n"
	):
		after = sexpression(extended, source, "swift")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL Swift invalid source accepted:", source.strip(), "\nafter:", after)
	# エラー領域に入る型の宣言でも，名前を落とさない
	after = sexpression(extended, "class A { #if\n", "swift")
	count += 1
	if after != "(source_file (ERROR (type_identifier)))":
		failures += 1
		print("FAIL Swift type name in error region:", after)
	# 改行の後のコメントの後に改行・演算子・`{` が続く文の境界と，型の本体のメンバーの間のコメントは，元の文法の木を保つ
	body: str = "(source_file (function_declaration name: (simple_identifier) body: (function_body (statements "
	for source in (
		"func alpha() {\n\tcount\n\t/* note */\n}\n",
		"func alpha() {\n\tcount\n\t// note\n}\n",
		"func alpha() {\n\tlet count = 1\n\t/*\n\t// note\n\t*/\n}\n",
		"func alpha() {\n\tcount\n\t/* note */\n\t.beta()\n}\n",
		"func alpha() {\n\tcount\n\t/* note */ + 1\n}\n",
		"let alpha = [\n\t1\n\t/* note */\n]\n",
		"func alpha() {\n\tvar beta: Int\n\t/* note */ {\n\t\t\t\t\treturn 1\n\t}\n}\n",
		"class Box {\n\tvar alpha = 1\n\t/* note */ var beta: Int {\n\t\t\t\t\treturn 1\n\t}\n}\n",
		"class Box {\n\tfunc alpha() {} /*\n\tnote */ func beta() {}\n}\n",
		"class Box {\n\t/* alpha */\n\tvar beta = 1 /* count */\n\t/* item */\n\t// note\n\tvar total = 2\n\t/* last */\n}\n"
	):
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift comment boundary changed:", repr(source), "\nbefore:", before, "\nafter:", after)
	# ブロックコメントと同じ行に続く前置の演算子は，コメントの前又は中の改行で前の文から区切る
	expected = body + "(simple_identifier) (multiline_comment) (prefix_expression target: (integer_literal))))))"
	for source in "func alpha() {\n\tcount\n\t/* note */ -1\n}\n", "func alpha() {\n\tcount /*\n\tnote */ -1\n}\n":
		after = sexpression(extended, source, "swift")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Swift block comment with newline:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 改行の後又は中に改行の在るコメントの直後に空白無で続くトークンは，先頭の字から読む
	for template in "func alpha() {{\n\tcount\n\t/* note */{}{}\n}}\n", "func alpha() {{\n\tcount /*\n\tnote */{}{}\n}}\n":
		for token, rest in (
			("asset", ".load()"),
			("asynchronous", "()"),
			("isReady", ".toggle()"),
			("index", ".advance()"),
			("if", " ready {}"),
			("/item/", "")
		):
			source = template.format(token, rest)
			start: int = source.index(token)
			after = sexpression(extended, source, "swift", True)
			count += 1
			if "\"ERROR\"" in after or f",{start},{start + len(token)}," not in after:
				failures += 1
				print("FAIL Swift token after block comment:", repr(source), "\nafter:", after)
	# 型の本体のメンバーの途中のブロックコメントは，元の文法が最上位の宣言で読む木と同じ木に為る
	for source in (
		"let alpha = beta /* note */ + 1\n",
		"let alpha = beta\n\t/* note */\n\t.count\n",
		"var alpha: Int /* note */ = 1\n",
		"var alpha: Int\n\t/* note */ {\n\treturn 1\n}\n",
		"var alpha /* note */ : Int = 1\n",
		"var alpha = 1 /* note */, beta = 2\n"
	):
		before = sexpression(original, source, "swift")
		expected = f"(source_file {holder}(class_body {before.removeprefix('(source_file ')}))"
		after = sexpression(extended, f"class Box {{\n{source}}}\n", "swift")
		count += 1
		if ERROR_NODE.search(before) or after != expected:
			failures += 1
			print("FAIL Swift comment inside member:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 後ろにも空白の在る演算子と `is` は，改行・コメントの後でも同じ行の式と同じ木に為る
	for template in (
		"let alpha = beta{0}* 2\n",
		"let alpha = beta{0}% 2\n",
		"let alpha = beta{0}... 2\n",
		"let alpha = beta{0}..< 2\n",
		"let alpha = beta{0}=== count\n",
		"let alpha = beta{0}== count\n",
		"let alpha = beta{0}&& count\n",
		"let alpha = beta{0}|| count\n",
		"let alpha = beta{0}^ count\n",
		"let alpha = beta{0}+++ count\n",
		"let alpha = beta{0}is Int\n",
		"alpha{0}*= 2\n",
		"alpha{0}+= 2\n"
	):
		for gap in " ", " /* note */ ":
			before = sexpression(original, template.format(gap), "swift")
			after = sexpression(extended, template.format("\n\t" + gap.lstrip()), "swift")
			count += 1
			if ERROR_NODE.search(before) or before != after:
				failures += 1
				print("FAIL Swift infix operator after newline:", repr(template), "\nexpected:", before, "\nafter:", after)
	# 後ろに空白の無い演算子は前置の演算子で，改行の後と，改行の在るコメントの後では，其の前で文を終える
	for operator, operation in (
		("&&", "operation: (custom_operator) "),
		("||", "operation: (custom_operator) "),
		("+++", "operation: (custom_operator) "),
		(">=", "operation: (custom_operator) "),
		("<=", "operation: (custom_operator) "),
		("&-", "operation: (custom_operator) "),
		("&", ""),
		("-", "")
	):
		for gap, comment in ("\n", ""), ("\n/* note */ ", "(multiline_comment) "), (" /*\nnote */ ", "(multiline_comment) "):
			source = f"alpha(){gap}{operator}beta\n"
			expected = (
				"(source_file (call_expression (simple_identifier) (call_suffix (value_arguments))) " + comment +
				f"(prefix_expression {operation}target: (simple_identifier)))"
			)
			after = sexpression(extended, source, "swift")
			count += 1
			if after != expected:
				failures += 1
				print("FAIL Swift prefix operator after newline:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 前置の演算子に宣言出来る演算子を，式の頭では `-` と同じ前置の式と読み，中置と参照では元の文法の木を保つ
	prefix_operators: tuple[str, ...] = "%", "|", "^", ">>", "<<", "==", "===", "!=", "!==", "+=", "-=", "*=", "%="
	for operator in *prefix_operators, "/=":
		for template in (
			"let alpha = {0}beta\n",
			"alpha(beta, {0}count, item: {0}\\.count)\n",
			"alpha()\n{0}beta\n",
			"let alpha = [{0}beta(1)]\n"
		):
			expected = sexpression(original, template.format("-"), "swift")
			after = sexpression(extended, template.format(operator), "swift")
			count += 1
			if ERROR_NODE.search(expected) or after.replace("operation: (custom_operator) ", "") != expected:
				failures += 1
				print("FAIL Swift prefix operator:", repr(template.format(operator)), "\nexpected:", expected, "\nafter:", after)
	for operator in prefix_operators:
		for template in "alpha {0} beta\n", "alpha(beta, {0})\n", "let alpha = ({0})(1, 2)\n", "infix operator {0}\n":
			before = sexpression(original, template.format(operator), "swift")
			after = sexpression(extended, template.format(operator), "swift")
			count += 1
			if ERROR_NODE.search(before) or before != after:
				failures += 1
				print("FAIL Swift operator changed:", repr(template.format(operator)), "\nbefore:", before, "\nafter:", after)
	# 行頭の演算子は，`/` を含む物も元の文法の木の儘とし，コメントが続く物は空白が続く時と同じ木とし，何れも演算子の文字を木から落とさない
	for operator in "!^", "+-", "^^", "&&", "==", "!=", "+", "|", "<", "..<", "->*":
		for head in "alpha()\n", "let alpha = count\n", "alpha() // note\n":
			for tail in "/beta\n", "/ beta\n":
				source = head + operator + tail
				before = sexpression(original, source, "swift", True)
				after = sexpression(extended, source, "swift", True)
				count += 1
				if "\"ERROR\"" in before or before != after or dropped_text(extended, source, "swift"):
					failures += 1
					print("FAIL Swift line operator with slash:", repr(source), "\nbefore:", before, "\nafter:", after)
			for comment, node in ("/* note */", "(multiline_comment)"), ("// note\n", "(comment)"):
				source = f"{head}{operator}{comment} beta\n"
				expected = sexpression(extended, f"{head}{operator} {comment} beta\n", "swift")
				after = sexpression(extended, source, "swift")
				count += 1
				if ERROR_NODE.search(expected) or node not in expected or after != expected or dropped_text(extended, source, "swift"):
					failures += 1
					print("FAIL Swift line operator before comment:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 被演算子から離れた演算子の後に前置の演算子が続く入力は公式の処理系が拒む為，中置にも使う演算子では二項演算と読まずにエラーとし，`~` では前置式の木を保つ
	for operator in "%", "%=", "*=", "+=", "-=", "~":
		source = f"let alpha = {operator} -beta\n"
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if (
			after.replace("operation: (custom_operator) ", "") != before if
			operator == "~" else
			not ERROR_NODE.search(after) or "_expression rhs: " in after
		):
			failures += 1
			print("FAIL Swift separated operator changed:", repr(source), "\nbefore:", before, "\nafter:", after)
	# 式に接して後ろに空白の在る `...` は，後置の `++` と同じ形で，後の演算子の左の被演算子を成す
	for template in (
		*(
			f"let alpha = beta{{0}} {operator} count\n" for operator in
			("==", "!=", "===", "<", ">", "+", "-", "*", "&&", "||", "??", "~=", "? item :")
		),
		"let alpha = beta{0}\n\t== count\n",
		"if beta{0} == count {{ item() }}\n",
		"alpha(beta{0} == count, item: beta{0} , beta{0})\n"
	):
		expected = sexpression(original, template.format("++"), "swift").replace(
			"(postfix_expression target: (simple_identifier))",
			"(open_end_range_expression start: (simple_identifier))"
		)
		after = sexpression(extended, template.format("..."), "swift")
		count += 1
		if ERROR_NODE.search(expected) or after != expected:
			failures += 1
			print("FAIL Swift postfix range:", repr(template.format("...")), "\nexpected:", expected, "\nafter:", after)
	# 式に接して後ろに空白・閉じ括弧・区切の在る利用者定義の演算子は，後置の `++` と同じ形で，後の演算子の左の被演算子を成す
	for template in (
		"let alpha = beta{0} == count\n",
		"let alpha = beta{0}\nitem()\n",
		"alpha(beta{0}, item: beta{0})\n",
		"let alpha = [beta{0}: beta{0}]\n",
		"let alpha = beta.item(){0} + count[0]{0}\n"
	):
		expected = sexpression(original, template.format("++"), "swift")
		for operator in "%", "^", "^^", "/", "&", "|<", "=^":
			after = sexpression(extended, template.format(operator), "swift")
			count += 1
			if ERROR_NODE.search(expected) or after.replace(" operation: (custom_operator)", "") != expected:
				failures += 1
				print("FAIL Swift postfix operator:", repr(template.format(operator)), "\nexpected:", expected, "\nafter:", after)
	# 終わりが `<` の利用者定義の演算子も，空白の有無に依らず同じ中置の式を成す
	for operator in "&<<", "&<", "|<", "<<<":
		before = sexpression(original, f"let alpha = beta {operator} 3\n", "swift")
		after = sexpression(extended, f"let alpha = beta{operator}3\n", "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift operator end:", operator, "\nexpected:", before, "\nafter:", after)
	# `~` と識別子で始まる配列・辞書の要素は `-` と同じ前置の式と読み，型の制約の抑制は元の文法の木を保つ
	for source in (
		"let alpha = [~beta, count]\n",
		"let alpha = [~beta]\n",
		"let alpha = [~beta,]\n",
		"let alpha = [~beta: ~count]\n",
		"let alpha = [~beta.count, ~item(), ~list[0]]\n",
		"let alpha = [~beta & count]\n",
		"let alpha = [[~beta]]\n",
		"alpha([\n\t~beta,\n\tcount\n])\n"
	):
		expected = sexpression(original, source.replace("~", "-"), "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(expected) or after != expected:
			failures += 1
			print("FAIL Swift complement element:", repr(source), "\nexpected:", expected, "\nafter:", after)
	for source in (
		"let alpha = [~Beta]()\n",
		"let alpha = [~Beta].self\n",
		"let alpha = [(Beta) -> Count]()\n",
		"let alpha: [~Beta] = []\n",
		"let alpha: Box<~Beta> = beta\n",
		"struct Box<Beta: ~Count>: ~Count {}\n",
		"let alpha = beta & ~count\n",
		"let alpha = beta(1, ~)\n"
	):
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift suppressed constraint changed:", repr(source), "\nbefore:", before, "\nafter:", after)
	# 次の行の `(`・`[` は，空行・コメントを挟んでも前の行の本体・型の名前と読める式へ続けず，新しい文を始める
	name: str = "(simple_identifier)"
	called: str = f"(call_expression {name} (call_suffix (value_arguments)))"
	suffix: str = f"suffix: (navigation_suffix suffix: {name})"
	member: str = f"(navigation_expression target: {name} {suffix})"
	statements: str = f"(statements {called})"
	sides: tuple[tuple[str, str], ...] = (
		(
			"[1].count()",
			f"(call_expression (navigation_expression target: (array_literal element: (integer_literal)) {suffix}) (call_suffix (value_arguments)))"
		),
		(
			"(alpha).count()",
			f"(call_expression (navigation_expression target: (tuple_expression value: {name}) {suffix}) (call_suffix (value_arguments)))"
		),
		(
			"[1].count { beta() }",
			f"(call_expression (navigation_expression target: (array_literal element: (integer_literal)) {suffix}) " +
			f"(call_suffix (lambda_literal {statements})))"
		),
		(
			"(alpha).count { beta() }",
			f"(call_expression (navigation_expression target: (tuple_expression value: {name}) {suffix}) (call_suffix (lambda_literal {statements})))"
		),
		(
			"(alpha, count) = (count, alpha)",
			f"(assignment target: (directly_assignable_expression (tuple_expression value: {name} value: {name})) " +
			f"result: (tuple_expression value: {name} value: {name}))"
		)
	)
	for statement, tree in (
		("if alpha { beta() }", f"(if_statement condition: {name} {statements})"),
		("if alpha, count { beta() }", f"(if_statement condition: {name} condition: {name} {statements})"),
		("if await alpha { beta() }", f"(if_statement condition: (await_expression expr: {name}) {statements})"),
		("while alpha { beta() }", f"(while_statement condition: {name} {statements})"),
		("guard alpha else { beta() }", f"(guard_statement condition: {name} (else) {statements})"),
		("repeat { beta() } while alpha", f"(repeat_while_statement {statements} condition: {name})"),
		("repeat { beta() } while alpha.count", f"(repeat_while_statement {statements} condition: {member})"),
		("alpha.count", member),
		("alpha = beta.count", f"(assignment target: (directly_assignable_expression {name}) result: {member})")
	):
		for gap, comments in (
			("\n", ""),
			("\n\n", ""),
			("\n// note\n", "(comment) "),
			(" // note\n", "(comment) "),
			("\n/* note */ ", "(multiline_comment) "),
			("\n/* note *//* item */", "(multiline_comment) (multiline_comment) "),
			("\n/* note */ /* item */ /* total */ ", "(multiline_comment) (multiline_comment) (multiline_comment) "),
			("\n/* note */\n\n/* item */ ", "(multiline_comment) (multiline_comment) "),
			(" /*\nnote */ /* item */ ", "(multiline_comment) (multiline_comment) ")
		):
			for following, side in sides:
				source = f"{statement}{gap}{following}\n"
				expected = f"(source_file {tree} {comments}{side})"
				after = sexpression(extended, source, "swift")
				count += 1
				if after != expected:
					failures += 1
					print("FAIL Swift bracket on next line:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 本体の `{` の前の `try`・`await` 等は，被演算子を `{` の前で終える読みと，後置クロージャーを含める読みの，成り立つ方の木に為る
	# `consume`・`unsafe` は名前とも読める為，`[` の続く形は添字と区別出来る語だけで照合する
	closure: str = f"(call_expression {member} (call_suffix (lambda_literal (statements {name}))))"
	listed: str = f"(navigation_expression target: (array_literal element: {name}) {suffix})"
	postfix_forms: tuple[tuple[str, str], ...] = (
		("alpha", name),
		("alpha.count", member),
		("alpha()", called),
		("alpha.count { beta }", closure)
	)
	operands: tuple[tuple[str, str], ...] = *postfix_forms, ("alpha == beta", f"(equality_expression lhs: {name} rhs: {name})")
	macro_args: str = "(value_arguments (value_argument value: (integer_literal)))"
	marked: tuple[tuple[str, str], ...] = (
		("[alpha].count", listed),
		("[alpha].count { beta }", closure.replace(member, listed)),
		("#make(1)", f"(macro_invocation {name} (call_suffix {macro_args}))"),
		("#make(1) { beta }", f"(macro_invocation {name} (call_suffix {macro_args} (lambda_literal (statements {name}))))")
	)
	for effect, wrapper, forms in (
		("try", "(try_expression (try_operator) expr: {})", operands + marked),
		("await", "(await_expression expr: {})", operands + marked),
		# consume の対象は識別子又は後置式で，二項演算子は其の外に結合する
		("consume", "(consume_expression expr: {})", postfix_forms),
		("consume", f"(equality_expression lhs: (consume_expression expr: {{}}) rhs: {name})", (("alpha == beta", name),)),
		("unsafe", "(unsafe_expression expr: {})", operands),
		("try await", "(try_expression (try_operator) expr: (await_expression expr: {}))", operands + marked),
		("try copy", "(try_expression (try_operator) expr: (consume_expression expr: {}))", postfix_forms[:2])
	):
		for operand, tree in forms:
			value: str = wrapper.format(tree)
			for source, expected in (
				(f"if {effect} {operand} {{ beta() }}\n", f"(if_statement condition: {value} {statements})"),
				(f"if alpha, {effect} {operand} {{ beta() }}\n", f"(if_statement condition: {name} condition: {value} {statements})"),
				(f"while {effect} {operand} {{ beta() }}\n", f"(while_statement condition: {value} {statements})"),
				(
					f"for item in {effect} {operand} {{ beta() }}\n",
					f"(for_statement item: (pattern bound_identifier: {name}) collection: {value} {statements})"
				),
				(
					f"for item in beta where {effect} {operand} {{ beta() }}\n",
					f"(for_statement item: (pattern bound_identifier: {name}) collection: {name} (where_clause (where_keyword) {value}) {statements})"
				),
				(
					f"do {{ beta() }} catch where {effect} {operand} {{ beta() }}\n",
					f"(do_statement {statements} (catch_block (catch_keyword) (where_clause (where_keyword) {value}) {statements}))"
				),
				(
					f"switch {effect} {operand} {{ default: beta() }}\n",
					f"(switch_statement expr: {value} (switch_entry (default_keyword) {statements}))"
				)
			):
				after = sexpression(extended, source, "swift")
				count += 1
				if after != f"(source_file {expected})":
					failures += 1
					print("FAIL Swift operand before body:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# `switch` の本体の `default:` は，見出の後置クロージャーの中のラベルと読まず，`default` で始まる他の名前はラベルと読む
	for source, expected in (
		("alpha : while x {}\n", f"(statement_label) (while_statement condition: {name})"),
		("alpha /* note */ : while x {}\n", f"(statement_label (multiline_comment)) (while_statement condition: {name})"),
		("switch alpha() { default: beta() }\n", f"(switch_statement expr: {called} (switch_entry (default_keyword) {statements}))"),
		*(
			(f"{label}: while alpha {{ beta() }}\n", f"(statement_label) (while_statement condition: {name} {statements})") for label in
			("d", "item", "defaul", "defaults", "default_", "defer1", "Default", "_default", "defaulté", "défaut", "外側")
		)
	):
		after = sexpression(extended, source, "swift")
		count += 1
		if after != f"(source_file {expected})" or dropped_text(extended, source, "swift"):
			failures += 1
			print("FAIL Swift statement label:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 型の次の行の `(`・`[`・`async let` は，型の初期化・型に付く語でなく次の文を始める
	declared: str = f"(property_declaration (value_binding_pattern) name: (pattern bound_identifier: {name}) "
	annotated: str = declared + "(type_annotation name: (user_type (type_identifier))))"
	specialized: str = (
		"(constructor_expression constructed_type: (user_type (type_identifier) (type_identifier) " +
		"(type_arguments name: (user_type (type_identifier)))))"
	)
	for source, expected in (
		*((f"alpha.count<Beta>\n{following}\n", f"{specialized} {side}") for following, side in sides),
		*((f"let alpha: Beta\n{following}\n", f"{annotated} {side}") for following, side in sides),
		*(
			(f"let alpha: Beta\nasync {word} count = 1\n", f"{annotated} {declared}value: (integer_literal))") for word in ("let", "var")
		),
		(
			"let alpha: Beta\nasync let(beta, count) = item\n",
			f"{annotated} (property_declaration (value_binding_pattern) name: (pattern (pattern {name}) (pattern {name})) value: {name})"
		),
		(
			"let alpha: Beta\nasync let/* note */count = 1\n",
			annotated + " " + declared.replace("(value_binding_pattern)", "(value_binding_pattern) (multiline_comment)") +
			"value: (integer_literal))"
		)
	):
		after = sexpression(extended, source, "swift")
		count += 1
		if after != f"(source_file {expected})":
			failures += 1
			print("FAIL Swift statement after type:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 括弧の中と実引数の型だけの式は，要素の数・後続のトークンに依らず読み，カンマで並べた型のメタタイプはタプルの型の儘とする
	boxed_type: str = "(user_type (type_identifier) (type_arguments name: (user_type (type_identifier))))"
	type_value: str = f"value: (constructor_expression constructed_type: {boxed_type})"
	self_access: str = "suffix: (navigation_suffix suffix: (simple_identifier))"
	for source, expected in (
		(
			"alpha = (() -> Void).self\n",
			"(navigation_expression target: (tuple_expression value: (constructor_expression constructed_type: " +
			f"(function_type params: (tuple_expression) name: (user_type (type_identifier))))) {self_access})"
		),
		(
			"alpha = (beta, any Item)\n",
			f"(tuple_expression value: {name} value: (constructor_expression constructed_type: (existential_type (user_type (type_identifier)))))"
		),
		(
			"alpha = measure(Beta<Item>?)\n",
			f"(call_expression {name} (call_suffix (value_arguments (value_argument value: " +
			f"(postfix_expression {type_value.replace('value:', 'target:')})))))"
		),
		(
			"alpha = (Beta<Item>!).self\n",
			f"(navigation_expression target: (tuple_expression value: (postfix_expression {type_value.replace('value:', 'target:')} " +
			f"operation: (bang))) {self_access})"
		),
		("alpha = (Beta<Item>).self\n", f"(navigation_expression target: (tuple_expression {type_value}) {self_access})"),
		(
			"alpha = (Beta<Item>?).self\n",
			f"(navigation_expression target: (tuple_expression value: (postfix_expression {type_value.replace('value:', 'target:')})) " +
			f"{self_access})"
		),
		(
			"alpha = (1, count: Beta<Item>?)\n",
			f"(tuple_expression value: (integer_literal) name: {name} " +
			f"value: (postfix_expression {type_value.replace('value:', 'target:')}))"
		),
		("alpha = (Beta<Item>, 1)\n", f"(tuple_expression {type_value} value: (integer_literal))"),
		("alpha = (1, count: Beta<Item>)\n", f"(tuple_expression value: (integer_literal) name: {name} {type_value})"),
		(
			"alpha = (Beta<Item>, Item).self\n",
			f"(navigation_expression target: (tuple_type element: (tuple_type_item name: {boxed_type}) " +
			f"element: (tuple_type_item name: (user_type (type_identifier)))) {self_access})"
		),
		(
			"alpha = ((), Item).self\n",
			"(navigation_expression target: (tuple_type element: (tuple_type_item name: (tuple_type)) " +
			f"element: (tuple_type_item name: (user_type (type_identifier)))) {self_access})"
		),
		(
			"alpha = (Item, ()).self\n",
			f"(navigation_expression target: (tuple_expression value: {name} value: (tuple_expression)) {self_access})"
		),
		("alpha = ((), 1)\n", "(tuple_expression value: (tuple_expression) value: (integer_literal))"),
		("alpha = [(): 1]\n", "(dictionary_literal key: (tuple_expression) value: (integer_literal))"),
		("alpha = (beta).self\n", f"(navigation_expression target: (tuple_expression value: {name}) {self_access})"),
		(
			"alpha = beta(1, count: Beta<Item>)\n",
			f"(call_expression {name} (call_suffix (value_arguments (value_argument value: (integer_literal)) " +
			f"(value_argument name: (value_argument_label {name}) {type_value}))))"
		),
		(
			"alpha = [Beta<Item>, Beta<Item>]\n",
			f"(array_literal {type_value.replace('value:', 'element:')} {type_value.replace('value:', 'element:')})"
		),
		("alpha = [Beta<Item>: Beta<Item>]\n", f"(dictionary_literal {type_value.replace('value:', 'key:')} {type_value})")
	):
		after = sexpression(extended, source, "swift")
		expected = f"(source_file (assignment target: (directly_assignable_expression {name}) result: {expected}))"
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Swift parenthesised type:", source.strip(), "\nexpected:", expected, "\nafter:", after)
	# 属性の実引数の型だけの式も，ラベルの有無に依らず同じ節として読む
	source = "@Alpha(Beta<Item>, count: Beta<Item>) func gamma() {}\n"
	type_only: str = type_value.removeprefix("value: ")
	expected = (
		f"(source_file (function_declaration (modifiers (attribute (user_type (type_identifier)) {type_only} {name} {type_only})) " +
		f"name: {name} body: (function_body)))"
	)
	after = sexpression(extended, source, "swift")
	count += 1
	if after != expected:
		failures += 1
		print("FAIL Swift attribute argument type:", source.strip(), "\nexpected:", expected, "\nafter:", after)
	# 先頭の要素の空のタプルの式も，他の値の要素と同じパターンの木に為る
	source = "if case ((), _) = alpha {}\n"
	before = sexpression(original, source.replace("()", "nil"), "swift").replace("(nil_literal)", "(tuple_expression)")
	after = sexpression(extended, source, "swift")
	count += 1
	if ERROR_NODE.search(before) or before != after:
		failures += 1
		print("FAIL Swift empty tuple pattern:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# 型の次の行の，`(`・`[`・`.` の続く `async` は，同じ名前の呼出・添字・メンバーの参照として次の文を始め，他の名前と同じ木に為る
	for following in "async()", "async (beta)", "async[0]", "async.count", "async.count(beta) { item }":
		before = sexpression(original, f"let alpha: Beta\n{following.replace('async', 'gamma')}\n", "swift")
		after = sexpression(extended, f"let alpha: Beta\n{following}\n", "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift async name after type:", repr(following), "\nbefore:", before, "\nafter:", after)
	# 仮引数の並びの次の行の `async` は，後の空白の数・コメントに依らず語の字だけを範囲とし，同じ行の `async` と同じ木に為る
	for template in "typealias Alpha = (Beta){0}async{1}-> Count\n", "let alpha: (Beta){0}async{1}throws -> Count = item\n":
		expected = sexpression(original, template.format(" ", " "), "swift")
		for gap in "\n", "\n\n", "\n\t":
			for space in " ", "  ", "\t", "\n":
				source = template.format(gap, space)
				start = source.index("async")
				after = sexpression(extended, source, "swift")
				count += 1
				if (
					ERROR_NODE.search(expected) or after != expected or f",{start},{start + 5}," not in sexpression(extended, source, "swift", True)
				):
					failures += 1
					print("FAIL Swift async after newline:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 最上位の `throw` は，関数の中と同じく後の式と１つの文に為る
	enclosed: str = f"(tuple_expression value: {name})"
	for operand, tree in ("alpha", name), ("alpha.count", member), ("alpha()", called), ("(alpha)", enclosed):
		thrown: str = f"(control_transfer_statement (throw_keyword) {tree})"
		for source, expected in (
			(f"throw {operand}\n", thrown),
			(f"throw {operand}\nbeta()\n", f"{thrown} {called}"),
			(f"beta(); throw {operand}\n", f"{called} {thrown}")
		):
			after = sexpression(extended, source, "swift")
			count += 1
			if after != f"(source_file {expected})":
				failures += 1
				print("FAIL Swift throw at top level:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 後置クロージャーを呼出の引数に含め，見出の後の本体と其れに続く節を分ける
	args: str = f"(value_arguments (value_argument value: {name}))"
	macro_call: str = f"(macro_invocation {name} (call_suffix {args}))"
	macro_member: str = f"(navigation_expression target: {macro_call} {suffix})"
	condition_call: str = f"(call_expression {macro_member} (call_suffix (lambda_literal {statements})))"
	integer_body: str = "(statements (integer_literal))"
	with_closure: str = f"(macro_invocation {name} (call_suffix {args} (lambda_literal {integer_body})))"
	macro_target: str = f"(macro_invocation {name} (call_suffix {args} (lambda_literal (statements {name}))))"
	projection: str = f"(navigation_expression target: {macro_target} {suffix})"
	implicit_call: str = f"(call_expression (prefix_expression target: {name}) (call_suffix (lambda_literal)))"
	grouped_call: str = closure.replace(member, enclosed)
	chain: str = closure.replace(member, f"(navigation_expression target: {closure} {suffix})")
	item: str = f"item: (pattern bound_identifier: {name})"
	binding: str = f"(pattern (value_binding_pattern) bound_identifier: {name})"
	commented_infix: str = f"(infix_expression lhs: {name} op: (custom_operator) (multiline_comment) rhs: {name})"
	addition: str = f"(additive_expression lhs: {name} (multiline_comment) rhs: {name})"
	custom_infix: str = f"(infix_expression lhs: {name} op: (custom_operator) rhs: {name})"
	custom_prefix: str = f"(prefix_expression operation: (custom_operator) target: {name})"
	custom_postfix: str = f"(postfix_expression target: {name} operation: (custom_operator))"
	forced: str = f"(postfix_expression target: {name} operation: (bang))"
	open_range: str = f"(open_end_range_expression start: {name})"
	closure_call: str = f"(call_expression {name} (call_suffix (lambda_literal)))"
	member_call: str = f"(navigation_expression target: (tuple_expression value: {closure_call}) {suffix})"
	for source, expected in (
		# 二項の演算の右辺の呼出と，制御文の本体の区別
		("a == b {}\n", f"(equality_expression lhs: {name} rhs: {closure_call})"),
		(
			"a == .b {}\n",
			f"(equality_expression lhs: {name} rhs: (call_expression (prefix_expression target: {name}) (call_suffix (lambda_literal))))"
		),
		("if a == b {}\n", f"(if_statement condition: (equality_expression lhs: {name} rhs: {name}))"),
		("if case (a {}).c = x {}\n", f"(if_statement condition: {member_call} condition: {name})"),
		(
			"do {} catch [a {}] {}\n",
			f"(do_statement (catch_block (catch_keyword) error: (pattern (array_literal element: {closure_call}))))"
		),
		# 辞書の値に続くメンバの参照と，範囲を含む例外のパターン
		("[Beta:Gamma].self\n", f"(navigation_expression target: (dictionary_literal key: {name} value: {name}) {suffix})"),
		(
			"do {} catch 1...3 {}\n",
			"(do_statement (catch_block (catch_keyword) error: (pattern (range_expression start: (integer_literal) end: (integer_literal)))))"
		),
		# 左に接する `!`・`?` は１字ずつ読み，続く演算子の右の空白で文を終える
		("x??\n", f"(postfix_expression target: {name})"),
		("x!?\n", f"(postfix_expression target: {forced})"),
		("x?!\n", forced),
		("a+=\nb\n", f"{custom_postfix} {name}"),
		("a?+\nb\n", f"{custom_postfix} {name}"),
		*(
			(f"a!{operator}\nb\n", f"(postfix_expression target: {forced} operation: (custom_operator)) {name}") for operator in ("+", "==")
		),
		*(
			(f"a% {operator} b\n", f"(infix_expression lhs: {custom_postfix} op: (custom_operator) rhs: {name})") for operator in
			("!=", "~=")
		),
		("a% & b\n", f"(bitwise_operation lhs: {custom_postfix} rhs: {name})"),
		("a...\n??b\n", f"{open_range} {custom_prefix}"),
		("(a~\n/*c*/)\n", f"(tuple_expression value: {custom_postfix} (multiline_comment))"),
		("let alpha = beta..< == count\n", f"{SWIFT_DECLARATION}(equality_expression lhs: {custom_postfix} rhs: {name}))"),
		# 両側の空白が揃えば中置で，コメントも空白に数える
		("let a = y*-c\n", f"{SWIFT_DECLARATION}{custom_infix})"),
		("x ! y\n", custom_infix),
		("a ! (b)\n", f"(infix_expression lhs: {name} op: (custom_operator) rhs: (tuple_expression value: {name}))"),
		("alpha\n! -beta\n", f"(infix_expression lhs: {name} op: (custom_operator) rhs: (prefix_expression target: {name}))"),
		("a... (b)\n", f"(call_expression {open_range} (call_suffix {args}))"),
		*((f"a/*c*/...{gap}b\n", f"(range_expression start: {name} (multiline_comment) end: {name})") for gap in (" ", "\n")),
		("a/*c*/? b : c\n", f"(ternary_expression condition: {name} (multiline_comment) if_true: {name} if_false: {name})"),
		(
			"a/*c*/?/*d*/b : c\n",
			f"(ternary_expression condition: {name} (multiline_comment) (multiline_comment) if_true: {name} if_false: {name})"
		),
		# 前置の演算子の綴りには正規表現の開きを含めない
		*((f"{operator}flag\n", custom_prefix) for operator in ("..", "<<<")),
		*((f"alpha()\n{operator}flag\n", f"{called} {custom_prefix}") for operator in ("?+", "??=")),
		("alpha()\n-/beta\n", f"{called} {custom_prefix}"),
		("alpha()\n^^/beta/\n", f"{called} (prefix_expression operation: (custom_operator) target: (regex_literal))"),
		(
			"alpha()\n-/beta/.count()\n",
			f"{called} (prefix_expression target: (call_expression (navigation_expression target: (regex_literal) {suffix}) " +
			"(call_suffix (value_arguments))))"
		),
		("if .../bb/ { f() }\n", f"(if_statement condition: (open_start_range_expression end: (regex_literal)) {statements})"),
		(
			"if a += b { f() }\n",
			f"(if_statement condition: (assignment target: (directly_assignable_expression {name}) result: {name}) {statements})"
		),
		("if f { q } {} else { r }\n", f"(if_statement condition: {closure.replace(member, name)} (else) (statements {name}))"),
		("while (x) { q } {}\n", f"(while_statement condition: {grouped_call})"),
		(
			"if let a = (x) { q } {} else {}\n",
			f"(if_statement condition: (value_binding_pattern) bound_identifier: {name} condition: {grouped_call} (else))"
		),
		("if a.b { $0 }.c { $0 } { g() } else { h() }\n", f"(if_statement condition: {chain} {statements} (else) {statements})"),
		(
			"if #m(x).b { a() } { d() } else if #m(x).b { a() } { e() }\n",
			f"(if_statement condition: {condition_call} {statements} (else) (if_statement condition: {condition_call} {statements}))"
		),
		("if (x) { q } {} else { r }\n", f"(if_statement condition: {grouped_call} (else) (statements {name}))"),
		(
			"if a, (x).f { q } {} else { r }\n",
			f"(if_statement condition: {name} condition: {closure.replace(name, enclosed, 1)} (else) (statements {name}))"
		),
		(
			"if -#\"a\"# { d() }\n",
			f"(if_statement condition: (prefix_expression target: (raw_string_literal text: (raw_str_end_part))) {statements})"
		),
		(
			"if try #m(x) { 1 } { 2 }\n",
			f"(if_statement condition: (try_expression (try_operator) expr: {with_closure}) {integer_body})"
		),
		("while await #m(x) { 1 } { 2 }\n", f"(while_statement condition: (await_expression expr: {with_closure}) {integer_body})"),
		(
			"if try await unsafe #m(x) { y }.p {}\n",
			"(if_statement condition: (try_expression (try_operator) expr: " +
			f"(await_expression expr: (unsafe_expression expr: {projection}))))"
		),
		(
			"if try #m(x) { y }\n.p {}\n",
			f"(if_statement condition: (try_expression (try_operator) expr: {macro_call}) (statements {name})) {implicit_call}"
		),
		*(
			(f"if {ownership} {word} x {{}}\n", f"(if_statement condition: (consume_expression expr: {operand}))") for ownership in
			("consume", "copy") for word, operand in (
				("await", f"(await_expression expr: {name})"),
				("each", f"(value_parameter_pack {name})"),
				("unsafe", f"(unsafe_expression expr: {name})")
			)
		),
		*(
			(
				f"if {word} alpha {{ $0 }} {{ beta() }}\n",
				f"(if_statement condition: ({effect} expr: (call_expression {name} (call_suffix (lambda_literal (statements {name}))))) {statements})"
			) for word, effect in (("await", "await_expression"), ("try", "try_expression (try_operator)"))
		),
		(
			"struct Box { var x: Int { init {} get { 1 } } }\n",
			"(class_declaration name: (type_identifier) body: (class_body (property_declaration (value_binding_pattern) " +
			f"name: (pattern bound_identifier: {name}) (type_annotation name: (user_type (type_identifier))) " +
			f"computed_value: (computed_property (computed_init (init_specifier)) (computed_getter (getter_specifier) {integer_body})))))"
		),
		*(
			(
				f"{modifier}\nfinal var x = 1\n",
				f"(property_declaration (modifiers ({node}) (inheritance_modifier)) (value_binding_pattern) " +
				f"name: (pattern bound_identifier: {name}) value: (integer_literal))"
			) for modifier, node in (
				("lazy", "property_behavior_modifier"),
				("open", "visibility_modifier"),
				("package", "visibility_modifier"),
				("package(set)", "visibility_modifier"),
				("unowned( safe )", "ownership_modifier"),
				("unowned( unsafe )", "ownership_modifier")
			)
		),
		(
			"open(set)\nfinal var x = 1\n",
			f"(call_expression {name} (call_suffix {args})) (property_declaration (modifiers (inheritance_modifier)) " +
			f"(value_binding_pattern) name: (pattern bound_identifier: {name}) value: (integer_literal))"
		),
		("if repeat repeat x {}\n", f"(if_statement condition: (value_pack_expansion (value_pack_expansion {name})))"),
		(
			"for i in repeat repeat each x {}\n",
			f"(for_statement {item} collection: (value_pack_expansion (value_pack_expansion (value_parameter_pack {name}))))"
		),
		# 行継続は，次の行の本文と分けて１つのエスケープとして読む
		(
			"let x = \"\"\"\r\na\\\r\nb\r\n\"\"\"\n",
			f"{declared}value: (multi_line_string_literal text: (multi_line_str_text) " +
			"text: (str_escaped_char) text: (multi_line_str_text)))"
		),
		# 組の要素と列挙子の引数の束縛を，パターンの中に保つ
		("for case (let x, let z) in y {}\n", f"(for_statement item: (pattern {binding} {binding}) collection: {name})"),
		("if case .case(let c) = x {}\n", f"(if_statement condition: {name} condition: {binding} condition: {name})"),
		*(
			(
				f"switch x {{ case .{word}(let c): break }}\n",
				f"(switch_statement expr: {name} (switch_entry (switch_pattern (pattern {name} {binding})) " +
				"(statements (control_transfer_statement))))"
			) for word in ("Self", "false", "if", "nil", "self", "super", "switch", "true")
		),
		# 最上位の返戻も関数内と同じ文で，セミコロンの後の式は次の文である
		("return /#/abc/#\n", "(control_transfer_statement result: (prefix_expression target: (regex_literal)))"),
		("return -1\n", "(control_transfer_statement result: (prefix_expression target: (integer_literal)))"),
		("return consume(x)\n", f"(control_transfer_statement result: (call_expression {name} (call_suffix {args})))"),
		("return;g()\n", f"(control_transfer_statement) {called}"),
		("return\n#m(x)\n", f"(control_transfer_statement result: {macro_call})"),
		# 演算子の直後のコメントは空白として働く
		("unsafe +/*c*/x\n", addition),
		("unsafe +/* c */ x\n", addition),
		("unsafe ++/*c*/x\n", commented_infix),
		("unsafe !/*c*/x\n", commented_infix),
		("unsafe +x\n", f"(unsafe_expression expr: (prefix_expression target: {name}))")
	):
		after = sexpression(extended, source, "swift")
		count += 1
		if after != f"(source_file {expected})":
			failures += 1
			print("FAIL Swift statement or expression:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 無名の後置の `?` は S 式に現れない為，１字毎の範囲を確かめる
	for marks in "!?", "?!", "??":
		source = f"x{marks}\n"
		rows: list[list] = [json.loads(line) for line in sexpression(extended, source, "swift", True).splitlines()]
		ranges: list[tuple[int, int]] = [
			(start, end) for index, (depth, _, kind, start, end, _) in enumerate(rows) if kind == "?" and
			(index + 1 == len(rows) or rows[index + 1][0] <= depth)
		]
		count += 1
		if ranges != [(index, index + 1) for index, mark in enumerate(marks, 1) if mark == "?"]:
			failures += 1
			print("FAIL Swift postfix question mark:", repr(source), ranges)
	# 列挙子の名前は普通の名前と同じ葉で，キーワードを子に持たない
	for word in "Self", "case", "false", "if", "nil", "self", "super", "switch", "true":
		source = f"if case .{word}(let c) = x {{}}\n"
		before = sexpression(extended, source.replace("." + word, "." + "x" * len(word)), "swift", True)
		after = sexpression(extended, source, "swift", True)
		count += 1
		if "\"ERROR\"" in before or "\"MISSING\"" in before or before != after:
			failures += 1
			print("FAIL Swift case name:", repr(source), "\nexpected:", before, "\nafter:", after)
	# 列挙子の呼出に式が続く時は，束縛のパターンへ還元しない
	for source, expected in (
		("if case .self(x).y = z {}\n", "(navigation_expression target: (call_expression"),
		("switch x { case .true(x) + y: break }\n", "(additive_expression lhs: (call_expression")
	):
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(after) or expected not in after:
			failures += 1
			print("FAIL Swift expression in pattern:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 前に空白の在る行末の `...` は次の行の式へ続く中置の演算子で，式に接する `...` は其処で終わる後置の演算子である
	for template in (
		"alpha ...{0}beta\n",
		"let alpha = beta ...{0}count\n",
		"let alpha = beta ...{0}(count)\n",
		"let alpha = beta() ...{0}-count\n",
		"alpha()\n...{0}beta\n"
	):
		before = sexpression(original, " ".join(template.format(" ").split()) + "\n", "swift")
		for gap in "\n", "\n\n\t":
			after = sexpression(extended, template.format(gap), "swift")
			count += 1
			if ERROR_NODE.search(before) or before != after:
				failures += 1
				print("FAIL Swift range over newline:", repr(template.format(gap)), "\nexpected:", before, "\nafter:", after)
	for source in (
		"alpha...\nbeta\n",
		"let alpha = beta...\ncount\n",
		"alpha(beta...)\n",
		"alpha[beta..., count]\n",
		"switch alpha {\ncase beta...:\n\tcount()\ndefault:\n\titem()\n}\n"
	):
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift postfix range changed:", repr(source), "\nbefore:", before, "\nafter:", after)
	# 行末で終わるディレクティブの次の行の `{` は，前の構文へ続く末尾のクロージャーでなく，次の文を始める
	invoked: str = f"(call_expression (lambda_literal {statements}) (call_suffix (value_arguments)))"
	for line, tree in (
		("#if alpha", f"(directive {name})"),
		("#elseif alpha", f"(directive {name})"),
		("#else", "(directive)"),
		("#endif", "(directive)"),
		("#warning(\"alpha\")", "(diagnostic)"),
		("#error(\"alpha\")", "(diagnostic)"),
		("#sourceLocation(file: \"alpha\", line: 1)", "(diagnostic)")
	):
		for gap, comment in ("\n", ""), ("\n\n\t", ""), ("\n// note\n", "(comment) "), ("\n/* note */ ", "(multiline_comment) "):
			source = f"func count() {{\n{line}{gap}{{ beta() }}()\n}}\n"
			expected = f"(source_file (function_declaration name: {name} body: (function_body (statements {tree} {comment}{invoked}))))"
			after = sexpression(extended, source, "swift")
			count += 1
			if after != expected:
				failures += 1
				print("FAIL Swift closure after directive:", repr(source), "\nexpected:", expected, "\nafter:", after)
	for source in "alpha()\n{ beta() }\n", "#Alpha(1)\n{ beta() }\n", "func alpha()\n{ beta() }\n":
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift brace on the next line changed:", repr(source), "\nbefore:", before, "\nafter:", after)
	# クロージャーの属性の次の行の `(` は仮引数の並びを，同じ行の `(` は属性の実引数を始める
	param: str = f"(lambda_parameter name: {name} name: (user_type (type_identifier)))"
	typed: str = f"type: (lambda_function_type (lambda_function_type_parameters {param}))"
	for attributes, tree in (
		("@Alpha", alpha),
		("@Alpha.Beta", "(attribute (user_type (type_identifier) (type_identifier)))"),
		("@Alpha @Beta", f"{alpha} {alpha}")
	):
		for gap, comment in ("\n", ""), ("\n\n\t", ""), (" // note\n", " (comment)"), ("\n/* note */ ", " (multiline_comment)"):
			source = f"let count = {{ {attributes}{gap}(beta: Beta) in beta }}\n"
			expected = f"(source_file {declared}value: (lambda_literal {tree[:-1]}{comment}) {typed} (statements {name}))))"
			after = sexpression(extended, source, "swift")
			count += 1
			if after != expected:
				failures += 1
				print("FAIL Swift closure attribute:", repr(source), "\nexpected:", expected, "\nafter:", after)
	for source in (
		"let alpha = { @Beta(count: Count) in count }\n",
		"let alpha = { @Beta (count) in count }\n",
		"let alpha = { @Beta\ncount in count }\n",
		"let alpha = { @Beta\n[count] (item: Item) in count }\n",
		"@Alpha(1)\nfunc beta() {}\n",
		"@Alpha\nfunc beta() {}\n"
	):
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift attribute changed:", repr(source), "\nbefore:", before, "\nafter:", after)
	# `unsafe` は，空白を挟んだ同じ行の `(`・`[` の前では式の前の語，接した括弧・前置の演算子・`.` に付く時は名前である
	for operand, tree in (
		("(alpha)", enclosed),
		("(alpha, count)", f"(tuple_expression value: {name} value: {name})"),
		("[alpha]", f"(array_literal element: {name})"),
		("(alpha).count", f"(navigation_expression target: {enclosed} {suffix})")
	):
		unsafe: str = f"(unsafe_expression expr: {tree})"
		for source, expected in (
			(f"unsafe {operand}\n", unsafe),
			(f"let alpha = unsafe  {operand}\n", f"{declared}value: {unsafe})"),
			(f"try unsafe {operand}\n", f"(try_expression (try_operator) expr: {unsafe})"),
			(f"alpha(unsafe {operand})\n", f"(call_expression {name} (call_suffix (value_arguments (value_argument value: {unsafe}))))"),
			(f"alpha + unsafe {operand}\n", f"(additive_expression lhs: {name} rhs: {unsafe})"),
			(f"if unsafe {operand} {{ alpha() }}\n", f"(if_statement condition: {unsafe} {statements})")
		):
			after = sexpression(extended, source, "swift")
			count += 1
			if after != f"(source_file {expected})":
				failures += 1
				print("FAIL Swift unsafe operand:", repr(source), "\nexpected:", expected, "\nafter:", after)
	for source in (
		"unsafe(alpha)\n",
		"unsafe[alpha]\n",
		"unsafe\n(alpha)\n",
		"unsafe = alpha\n",
		"-unsafe (alpha)\n",
		"!unsafe (alpha)\n",
		"alpha(.unsafe (beta))\n",
		"alpha.unsafe (beta)\n",
		"switch alpha {\ncase .unsafe (let beta):\n\tcount()\n}\n",
		"func unsafe (alpha: Beta) {}\n"
	):
		before = sexpression(original, source.replace("unsafe", "total"), "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift unsafe name:", repr(source), "\nexpected:", before, "\nafter:", after)
	# 式の前の語と同じ綴りの名前は，接した記号・中置の演算子・次の行の `.` の前では，普通の名前と位置も同じ木に為る
	for word, spaced in ("consume", True), ("copy", True), ("each", True), ("unsafe", False):
		for following in (
			".count",
			"!",
			"/beta",
			"-beta",
			"..<beta",
			" != beta",
			" <= beta",
			" / beta",
			" ... beta",
			"\n\t.count",
			"\n\t!= beta",
			"\n\t/ beta",
			*((" .count", " (beta)", " [beta]") if spaced else ())
		):
			for around in "let alpha = &\n", "&\n", "if & { beta() }\n", "alpha(count: &)\n", "let alpha = !& || beta\n":
				source = around.replace("&", word + following)
				before = sexpression(extended, source.replace(word, "x" * len(word)), "swift", True)
				after = "\n".join(row for row in sexpression(extended, source, "swift", True).split("\n") if f'"U","{word}"' not in row)
				count += 1
				if "\"ERROR\"" in before or before != after:
					failures += 1
					print("FAIL Swift contextual name:", repr(source), "\nexpected:", before, "\nafter:", after)
	# 関数の本体の文の先頭の `nonisolated`・`yield` も，後に宣言・値が続かなければ，普通の名前と位置も同じ木に為る
	for word in "nonisolated", "yield":
		for following in (
			" = beta",
			" += beta",
			" == beta",
			" % beta",
			" as Beta",
			"!",
			"(beta)",
			".count()",
			"[beta] = 1",
			"\n\t\t.count()",
			"\n\tbeta()"
		):
			source = f"func alpha() {{\n\t{word}{following}\n}}\n"
			before = sexpression(extended, source.replace(word, "x" * len(word)), "swift", True)
			after = "\n".join(row for row in sexpression(extended, source, "swift", True).split("\n") if f'"U","{word}"' not in row)
			count += 1
			if "\"ERROR\"" in before or before != after:
				failures += 1
				print("FAIL Swift statement name:", repr(source), "\nexpected:", before, "\nafter:", after)
	# 括弧の外の後置クロージャーに直接 `else` は続かない
	for source in "guard alpha {}\n{ beta() } else { return }", "guard alpha() {} else { return }":
		count += 1
		if not ERROR_NODE.search(sexpression(extended, source, "swift")):
			failures += 1
			print("FAIL Swift guard:", repr(source))
	# 値を渡すアクセサーで値が続く `yield` は文の語である
	for operand in "alpha", "&alpha", "-alpha", ".alpha", "(alpha, beta)", "[alpha]":
		source = f"var count: Int {{ get {{ return alpha }} _modify {{\n\tyield {operand}\n}} }}\n"
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift yield statement:", repr(source), "\nexpected:", before, "\nafter:", after)
	# 宣言か其の属性が続く修飾語は改行を挟んでも修飾子である
	for modifier in "final", "lazy", "nonisolated", "nonisolated(unsafe)":
		for following in "func beta() {}", "var beta = 1", "final class Beta {}", "nonisolated(unsafe) var beta = 1":
			for note in "", " /* note */", " // note":
				for template in "func alpha() {{\n\t{}{}{}\n}}\n", "{}{}{}\n":
					source = template.format(modifier, "\n", following.replace(" ", note + "\n", 1))
					before = sexpression(extended, template.format(modifier, " ", following), "swift")
					after = re.sub(r" \((?:multiline_)?comment\)", "", sexpression(extended, source, "swift"))
					count += 1
					if ERROR_NODE.search(before) or "_modifier)" not in before or before != after:
						failures += 1
						print("FAIL Swift declaration modifier:", repr(source), "\nexpected:", before, "\nafter:", after)
	# 関数の本体に置けない修飾語も，型の本体の次の行で同じ宣言に付く
	for modifier in "final", "lazy", "nonisolated", "nonisolated(unsafe)":
		for following in "isolated var beta = 1", "package(set) var beta = 1":
			for note in "", " /* note */", " // note":
				source = "class Alpha {\n\t%s%s\n\t%s\n}\n" % (modifier, note, following.replace(" ", note + "\n", 1))
				before = sexpression(extended, "class Alpha {\n\t%s %s\n}\n" % (modifier, following), "swift")
				after = re.sub(r" \((?:multiline_)?comment\)", "", sexpression(extended, source, "swift"))
				count += 1
				if ERROR_NODE.search(before) or before != after:
					failures += 1
					print("FAIL Swift member modifier:", repr(source), "\nexpected:", before, "\nafter:", after)
	# 修飾語の後の属性は公式の処理系が拒む為，次の行の修飾語に属性が続いても，前の行の名前を宣言へ加えない
	for note in " ", " /* note */ ", " // note\n", "\n":
		source = f"nonisolated\nfinal{note}@Alpha class Beta {{}}\n"
		after = sexpression(extended, source, "swift")
		count += 1
		if not after.startswith("(source_file (simple_identifier) "):
			failures += 1
			print("FAIL Swift modifier before attribute:", repr(source), "\nafter:", after)
	# 文の途中へ続く語に `_` か ASCII でない字が続く時は，其の語で始まる名前として，次の行の文を始める
	for word in "as", "async", "catch", "default", "else", "in", "is", "rethrows", "throws", "where":
		for tail in "$0", "_beta", "é", "日":
			for template in "alpha\n{}\n", "alpha()\n{}()\n", "let alpha = beta\n{} = 1\n", "if alpha {{ beta() }}\n{}.count()\n":
				source = template.format(word + tail)
				before = sexpression(extended, template.format("count" + tail), "swift")
				after = sexpression(extended, source, "swift")
				count += 1
				if ERROR_NODE.search(before) or before != after:
					failures += 1
					print("FAIL Swift name after line:", repr(source), "\nexpected:", before, "\nafter:", after)
	# 宣言の続かない修飾語は，次の行の修飾語と合わせても，普通の名前と同じ木に為る
	for source in (
		"lazy\nactor\n0\n",
		"lazy\nactor\nif alpha { count() }\n",
		"lazy\nactor\nlet alpha = 1\n",
		"sending\nfunc alpha() {}\n",
		"sending\nvar alpha = 1\n",
		"lazy\nlazy // note\nalpha\n",
		"lazy\nnonisolated(unsafe)\nalpha()\n",
		"final\nlazy /* note */\nalpha()\n"
	):
		before = sexpression(extended, re.sub("actor|final|lazy|nonisolated|sending|unsafe", "beta", source), "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift modifier names:", repr(source), "\nexpected:", before, "\nafter:", after)
	# アクセサーの修飾語は，改行とコメントを挟んでも其のアクセサーに付く
	for modifier in "mutating", "nonmutating":
		for accessor in (
			"get { 1 }",
			"get async throws { 1 }",
			"set(count) { beta() }",
			"_modify { yield &beta }",
			"_read { yield beta }",
			"willSet { beta() }",
			"didSet(count) { beta() }"
		):
			for gap in "\n", " // note\n", " /* note */\n", "\n/* note */ ":
				template: str = "struct Box {{\n\tvar alpha: Int {{\n\t\t{}{}{}\n\t}}\n}}\n"
				before = sexpression(extended, template.format(modifier, " ", accessor), "swift")
				after = re.sub(r" \((?:multiline_)?comment\)", "", sexpression(extended, template.format(modifier, gap, accessor), "swift"))
				count += 1
				if ERROR_NODE.search(before) or "mutation_modifier" not in before or before != after:
					failures += 1
					print("FAIL Swift accessor modifier:", repr(modifier + gap + accessor), "\nexpected:", before, "\nafter:", after)
	# 宣言が続かなければ修飾語も名前で，次の行の型変換と型検査は其の名前に付く
	for modifier in (
		"convenience",
		"distributed",
		"dynamic",
		"final",
		"indirect",
		"infix",
		"lazy",
		"macro",
		"mutating",
		"nonisolated",
		"nonmutating",
		"open",
		"optional",
		"override",
		"package",
		"postfix",
		"prefix",
		"required",
		"unowned",
		"weak"
	):
		for tail in " = beta", "()", ".count", "\nas Int", "\nis Int":
			source = modifier + tail + "\n"
			before = sexpression(original, "alpha" + tail.replace("\n", " ") + "\n", "swift")
			after = sexpression(extended, source, "swift")
			count += 1
			if ERROR_NODE.search(before) or before != after:
				failures += 1
				print("FAIL Swift modifier name:", repr(source), "\nexpected:", before, "\nafter:", after)
	for word in "any", "some":
		for template in "({}, x) = y", "[{}, {}]", "[{}: {}]", "let f = {{ ({}, x) in x }}", "let f = {{ {}\n in x }}":
			source = template.format(word, word) + "\n"
			before = sexpression(original, template.format("alpha", "alpha").replace("\n", " ") + "\n", "swift")
			after = sexpression(extended, source, "swift")
			count += 1
			if ERROR_NODE.search(before) or before != after:
				failures += 1
				print("FAIL Swift contextual name:", repr(source), "\nexpected:", before, "\nafter:", after)
	# 暗黙のメンバーの `.` の後の `await`・`repeat`・`try` は，普通の名前と位置も同じ木に為り，他の前置の演算子の後では式の前の語の儘である
	for word in "await", "repeat", "try":
		for template in (
			"let alpha = .&(beta)\n",
			"let alpha = .&\nbeta()\n",
			"alpha(.&, .&(beta), count: .&!)\n",
			"if alpha == .& { beta() }\n",
			"if case .&(let beta) = alpha { count() }\n",
			"switch alpha {\ncase .&, .&(beta):\n\tcount()\ndefault:\n\tcount()\n}\n"
		):
			source = template.replace("&", word)
			before = sexpression(extended, template.replace("&", "x" * len(word)), "swift", True)
			after = "\n".join(row for row in sexpression(extended, source, "swift", True).split("\n") if f'"U","{word}"' not in row)
			count += 1
			if "\"ERROR\"" in before or before != after:
				failures += 1
				print("FAIL Swift member name:", repr(source), "\nexpected:", before, "\nafter:", after)
	for source in (
		"let alpha = !await beta()\n",
		"let alpha = !await (beta)\n",
		"let alpha = !try beta()\n",
		"let alpha = -repeat each beta\n"
	):
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift prefix before word:", repr(source), "\nexpected:", before, "\nafter:", after)
	# 範囲の演算子は，其れを受けない位置でも１つのトークンで，途中で分かれない
	for head in "final", "weak ", "unowned", "@Alpha", "beta: ":
		for operator in "...", "..<":
			for template in "func alpha() {{\n\t{}{}count\n}}\n", "{}{}count\n":
				source = template.format(head, operator)
				after = sexpression(extended, source, "swift", True)
				count += 1
				if f'"U","{operator}"' not in after:
					failures += 1
					print("FAIL Swift range operator split:", repr(source), "\nafter:", after)
	# `unsafe` の後の，空白を挟む前置の演算子と `.` は被演算子を始め，`await` と同じ木に為る
	for operand in ".count", "-alpha", "!alpha":
		for around in (
			"let alpha = &\n",
			"let alpha = & + beta\n",
			"if & == beta { beta() }\n",
			"for item in & { beta() }\n",
			"alpha(&, beta)\n"
		):
			source = around.replace("&", "unsafe " + operand)
			before = sexpression(extended, source.replace("unsafe", "await"), "swift").replace("await_expression", "unsafe_expression")
			after = sexpression(extended, source, "swift")
			count += 1
			if ERROR_NODE.search(before) or before != after:
				failures += 1
				print("FAIL Swift unsafe prefix:", repr(source), "\nexpected:", before, "\nafter:", after)
	# 文と括弧の中の値の全体に付く `?` は，式と１つの節に為る
	for operand, tree in ("alpha", name), ("alpha.count", member), ("alpha()", called), ("alpha?.count", member):
		unwrapped: str = f"(postfix_expression target: {tree})"
		for source, expected in (
			(f"{operand}?\n", unwrapped),
			(f"{operand}?\nalpha()\n", f"{unwrapped} {called}"),
			(f"{operand}?; alpha()\n", f"{unwrapped} {called}"),
			(f"alpha {{ {operand}? }}\n", f"(call_expression {name} (call_suffix (lambda_literal (statements {unwrapped}))))"),
			(f"if alpha {{ {operand}? }}\n", f"(if_statement condition: {name} (statements {unwrapped}))"),
			(f"({operand}?).count\n", f"(navigation_expression target: (tuple_expression value: {unwrapped}) {suffix})"),
			(f"({operand}?, {operand}?)\n", f"(tuple_expression value: {unwrapped} value: {unwrapped})")
		):
			after = sexpression(extended, source, "swift")
			count += 1
			if after != f"(source_file {expected})":
				failures += 1
				print("FAIL Swift optional statement:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 本体の `}` で終わる文の次の行の `.` は次の文を始め，後置クロージャーと `while` の条件の次の行の `.` は前の式へ続く
	implicit: str = f"(prefix_expression target: {name})"
	leading: tuple[tuple[str, str], ...] = (
		(".count", implicit),
		(".count()", f"(call_expression {implicit} (call_suffix (value_arguments)))"),
		(".count { beta() }", f"(call_expression {implicit} (call_suffix (lambda_literal {statements})))")
	)
	for statement, tree in (
		("if alpha { beta() }", f"(if_statement condition: {name} {statements})"),
		("if alpha.count { beta() }", f"(if_statement condition: {member} {statements})"),
		("if await alpha { beta() }", f"(if_statement condition: (await_expression expr: {name}) {statements})"),
		("if alpha { beta() } else { beta() }", f"(if_statement condition: {name} {statements} (else) {statements})"),
		("while alpha { beta() }", f"(while_statement condition: {name} {statements})"),
		("for item in alpha { beta() }", f"(for_statement item: (pattern bound_identifier: {name}) collection: {name} {statements})"),
		("switch alpha { default: beta() }", f"(switch_statement expr: {name} (switch_entry (default_keyword) {statements}))"),
		("guard alpha else { beta() }", f"(guard_statement condition: {name} (else) {statements})"),
		("do { beta() }", f"(do_statement {statements})")
	):
		for gap, comments in (
			("\n", ""),
			("\n\n", ""),
			("\n// note\n", "(comment) "),
			(" // note\n", "(comment) "),
			("\n/* note */ ", "(multiline_comment) "),
			("\n/* note */ /* item */ ", "(multiline_comment) (multiline_comment) ")
		):
			for following, side in leading:
				for source, expected in (
					(f"{statement}{gap}{following}\n", f"{tree} {comments}{side}"),
					(
						f"alpha {{\n{statement}{gap}{following}\n}}\n",
						f"(call_expression {name} (call_suffix (lambda_literal (statements {tree} {comments}{side}))))"
					)
				):
					after = sexpression(extended, source, "swift")
					count += 1
					if after != f"(source_file {expected})":
						failures += 1
						print("FAIL Swift member after body:", repr(source), "\nexpected:", expected, "\nafter:", after)
	for source in (
		"alpha { beta() }\n.count { item() }\n",
		"alpha.count { beta() }\n\t// note\n\t.count()\n",
		"let alpha = beta { count() }\n.item()\n",
		"repeat { alpha() } while beta\n.count()\n",
		"if (alpha.count { beta() }\n.item) { count() }\n",
		"alpha(beta { count() }\n.item)\n"
	):
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift member chain changed:", repr(source), "\nbefore:", before, "\nafter:", after)
	# 生文字列の補間の後も，`#` の数が１バイトの符号付の範囲を超える時を含め，開始と同じ数の `#` で閉じる
	for hashes, raw_string in itertools.product((128, 384), ("&\"\\&(beta)\"&", "&\"\\&(beta) \\&(count)\"&")):
		before = sexpression(original, "let alpha = " + raw_string.replace("&", "#") + "\nitem()\n", "swift")
		after = sexpression(extended, "let alpha = " + raw_string.replace("&", "#" * hashes) + "\nitem()\n", "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift raw string hashes:", hashes, repr(raw_string), "\nbefore:", before, "\nafter:", after)
	# １行の生文字列は，補間の後の空白と本文を挟んでも，閉じる前の改行を越えない
	for gap in "", " ", "\t", " // note", " /* note */", " count":
		source = f"let alpha = #\"\\#(beta){gap}\ncount\"#\n"
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(after) is None:
			failures += 1
			print("FAIL Swift raw string newline:", repr(source), "\nafter:", after)
	# 文字列の本文の `/*` は，本文の先頭と補間の後に在ってもコメントを始めず，他の字と同じ木に為る
	for template, text in itertools.product(
		("let alpha = \"{0}\"\n", "let alpha = \"\\(beta){0}\\(beta)\"\n", "let alpha = \"\"\"\n{0}\n\"\"\"\n"),
		("/* count */", "/*", " /** count */ item", "/**/", "*/")
	):
		before = sexpression(original, template.format("+" * len(text)), "swift")
		after = sexpression(extended, template.format(text), "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift comment marks in string:", repr(template.format(text)), "\nbefore:", before, "\nafter:", after)
	# 改行の後の１字の `<` は，後ろに空白が無くても型引数・型パラメーターの始まりとし，前の行の名前へ続ける
	for template in "let alpha = Box{0}<Int>()\n", "func alpha{0}<Beta>() {{}}\n", "let alpha: Box{0}<Int>\n":
		before = sexpression(original, template.format(""), "swift")
		after = sexpression(extended, template.format("\n"), "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift type arguments after newline:", repr(template), "\nexpected:", before, "\nafter:", after)
	# 文の区切を置けない位置の探索でも，後続の行コメントをディレクティブへ呑み込まない
	for source, expected in (
		("// alpha\n// beta\n#if DEBUG\n#endif\n", "(source_file (comment) (comment) (directive (simple_identifier)) (directive))"),
		(
			"func alpha() { beta()\n// alpha\n// beta\n#expect(count)\n}\n",
			body + "(call_expression (simple_identifier) (call_suffix (value_arguments))) (comment) (comment) " +
			"(macro_invocation (simple_identifier) (call_suffix (value_arguments (value_argument value: (simple_identifier)))))))))"
		)
	):
		after = sexpression(extended, source, "swift")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Swift line comments before directive:", source.strip(), "\nexpected:", expected, "\nafter:", after)
	# 正規表現は，演算子の字で始まる内容・エスケープ・`#` の数・複数行を含めて，公式のトークンの規則で終わる迄を１つのトークンとして読む
	regex: str = "(regex_literal)"
	named: str = "(property_declaration (value_binding_pattern) name: (pattern bound_identifier: (simple_identifier)) value: "
	for literal in (
		"/^alpha/",
		"/-\\d+/",
		"/<b>/",
		"/~beta/",
		"/=beta/",
		"/^/",
		"/alpha\\/beta/",
		"/\\/*/",
		"/alpha\\ /",
		"/(alpha)[)]\\)/",
		"##/alpha/#beta/##",
		"#/  \n\talpha\n/#",
		"#/\n/#",
		"##/\n\talpha\n\t/#\n\t/##"
	):
		after = sexpression(extended, f"let alpha = {literal}\n", "swift")
		count += 1
		if after != f"(source_file {named}{regex}))":
			failures += 1
			print("FAIL Swift regular expression:", repr(literal), "\nafter:", after)
	# 対応する開きの無い `)` と，コメントを始める `/` は，正規表現リテラルの一部でない
	for tail, note in ("//count", "(comment)"), ("/* count */", "(multiline_comment)"):
		after = sexpression(extended, f"let alpha = /beta{tail}\n", "swift")
		count += 1
		if after != f"(source_file {named}(prefix_expression target: (simple_identifier))) {note})":
			failures += 1
			print("FAIL Swift comment after regular expression:", repr(tail), "\nafter:", after)
	for literal, is_accepted in ("/beta)/", False), ("#/beta)/#", True), ("/[)]/", True), ("/\\)/", True):
		after = sexpression(extended, f"let alpha = {literal}\n", "swift")
		count += 1
		if (after == f"(source_file {named}{regex}))") != is_accepted or is_accepted == (ERROR_NODE.search(after) is not None):
			failures += 1
			print("FAIL Swift regular expression bracket:", repr(literal), "\nafter:", after)
	# 左だけに空白の在る行頭の `/` は次の文を始め，両側に空白の在る `/` と `/=` は前の行へ続く
	called: str = "(call_expression (simple_identifier) (call_suffix (value_arguments)))"
	member: str = (
		f"(call_expression (navigation_expression target: {regex} suffix: (navigation_suffix suffix: (simple_identifier))) " +
		"(call_suffix (value_arguments)))"
	)
	operand: str = "(value_argument value: (prefix_expression target: (simple_identifier)))"
	for source, expected in (
		("alpha()\n/beta/.count()\n", f"{called} {member}"),
		("alpha()\r\n/beta/.count()\r\n", f"{called} {member}"),
		("alpha()\n/^beta/\n", f"{called} {regex}"),
		("alpha()\n// note\n/beta/.count()\n", f"{called} (comment) {member}"),
		("alpha() // note\n/beta/.count()\n", f"{called} (comment) {member}"),
		("alpha()\n/* note */ /beta/\n", f"{called} (multiline_comment) {regex}"),
		("let alpha = /beta/\n/count/.beta()\n", f"{named}{regex}) {member}"),
		("alpha()\n/beta\n", f"{called} (prefix_expression target: (simple_identifier))"),
		(
			"alpha {\n\tbeta\n\t/count/\n}\n",
			f"(call_expression (simple_identifier) (call_suffix (lambda_literal (statements (simple_identifier) {regex}))))"
		),
		("alpha()\n/ beta\n", f"(multiplicative_expression lhs: {called} rhs: (simple_identifier))"),
		("alpha()\n/\nbeta\n", f"(multiplicative_expression lhs: {called} rhs: (simple_identifier))"),
		("alpha\n/= beta\n", "(assignment target: (directly_assignable_expression (simple_identifier)) result: (simple_identifier))"),
		(
			"func alpha() {\n\treturn\n\t/beta/\n}\n",
			f"(function_declaration name: (simple_identifier) body: (function_body (statements (control_transfer_statement) {regex})))"
		),
		("let alpha = [#/beta/#, #/count/#]\n", f"{named}(array_literal element: {regex} element: {regex}))"),
		(
			"alpha(/beta).count(/item)\n",
			f"(call_expression (navigation_expression target: (call_expression (simple_identifier) (call_suffix (value_arguments {operand}))) " +
			f"suffix: (navigation_suffix suffix: (simple_identifier))) (call_suffix (value_arguments {operand})))"
		)
	):
		after = sexpression(extended, source, "swift")
		count += 1
		if after != f"(source_file {expected})":
			failures += 1
			print("FAIL Swift slash at line start:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 演算子は，接するコメントの前で終わる
	infix: tuple[str, ...] = "let alpha = beta {0}{1}count\n", "let alpha = beta\n\t{0}{1}count\n"
	argument: str = "alpha({0}{1}, beta)\n"
	for operator, templates in (
		*((operator, (*infix, argument)) for operator in ("^^", "^", "+++", "|", "=!", "*", "%", "&", "==")),
		# 元の文法は，実引数に置く `..<` を演算子の参照として読まない
		("..<", infix)
	):
		for template in templates:
			for note, kind in (
				("/* note */ ", "multiline_comment"),
				("/* note */", "multiline_comment"),
				("// note\n", "comment"),
				("//* note\n", "comment")
			):
				source = template.format(operator, note)
				expected = sexpression(original, template.format(operator, " " if template.startswith("let alpha = beta") else ""), "swift")
				after = sexpression(extended, source, "swift")
				count += 1
				if ERROR_NODE.search(expected) or f"({kind})" not in after or after.replace(f" ({kind})", "") != expected:
					failures += 1
					print("FAIL Swift operator before comment:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 名前に密着する `*` は，名前の文字でなく演算子である
	for source in "let alpha = beta*count\n", "alpha.beta*0.5\n", "alpha*beta*count + beta\n":
		expected = sexpression(original, source.replace("*", " * "), "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(expected) or after != expected:
			failures += 1
			print("FAIL Swift operator after name:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 閉じない `/`・対応しない `)`・空白に依る演算子と，`/` を含む自作の演算子の宣言・参照は，元の文法の木を保つ
	for source in (
		"let alpha = beta(/, count) / 2\n",
		"let alpha = beta.count(1, /)\n",
		"let alpha = beta.count(1, /^)\n",
		"let alpha = beta /^ count\n",
		"let alpha = beta/^count\n",
		"let alpha = /^beta\n",
		"let alpha = /^beta / count\n",
		"infix operator /^\nfunc /^(alpha: Int, beta: Int) -> Int { alpha/beta }\n",
		"let alpha = beta/count/2\n",
		"let alpha = #/ beta // count \\/# item/#\n"
	):
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift slash operator changed:", repr(source), "\nbefore:", before, "\nafter:", after)
	# 右だけに被演算子の接する `/` は，元の文法が読む前置の `-` と同じ木に為る
	for template in "let alpha = {0}.beta / count\n", "let alpha = beta ? {0}count : {0}item\n":
		before = sexpression(original, template.format("-"), "swift")
		after = sexpression(extended, template.format("/"), "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift prefix slash:", repr(template), "\nexpected:", before, "\nafter:", after)
	# 公式の処理系が拒む正規表現と，区切の無い文の並びを新しく受理しない
	for source in (
		"let alpha = /beta /\n",
		"let alpha = /[/]/\n",
		"let alpha = /beta\\\ncount/\n",
		"let alpha = #/beta\\/#\n",
		"let alpha = #/\n\tbeta/#\n",
		"let alpha = ##/beta/#\n",
		"alpha() /beta/\n"
	):
		after = sexpression(extended, source, "swift")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL Swift invalid regular expression accepted:", repr(source), "\nafter:", after)
	# 既存の木と新しい受理範囲の照合結果の返戻
	return count, failures

def verify_javascript_inputs(original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""JSX の名前の予約語と，既存の正常な JavaScript の木を照合する
	入力の総長 L・解析量 P・S 式の総長 S に対して O(L+P+S)
	引数：
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗した場合
	"""
	# 属性・タグ・名前空間・メンバーの各位置を同じ名前の規則で照合する
	forms: tuple[tuple[str, str], ...] = (
		("<Box.{name} />", "(jsx_self_closing_element name: (member_expression object: (identifier) property: (property_identifier)))"),
		(
			"<span {name}='a' />",
			"(jsx_self_closing_element name: (identifier) attribute: (jsx_attribute (property_identifier) (string (string_fragment))))"
		),
		("<{name} />", "(jsx_self_closing_element name: (identifier))"),
		("<{name}.Box />", "(jsx_self_closing_element name: (member_expression object: (identifier) property: (property_identifier)))"),
		(
			"<{name}:alpha alpha:{name}='a' />",
			"(jsx_self_closing_element name: (jsx_namespace_name (identifier) (identifier)) " +
			"attribute: (jsx_attribute (jsx_namespace_name (identifier) (identifier)) (string (string_fragment))))"
		),
		(
			"<{name}></{name}>",
			"(jsx_element open_tag: (jsx_opening_element name: (identifier)) close_tag: (jsx_closing_element name: (identifier)))"
		)
	)
	count: int = 0
	failures: int = 0
	for name in "alpha", "class", "default", "for", "return":
		for form, tree in forms:
			source: str = "const alpha = " + form.format(name=name) + ";\n"
			expected: str = f"(program (lexical_declaration (variable_declarator name: (identifier) value: {tree})))"
			after: str = sexpression(extended, source, "javascript")
			count += 1
			if after != expected:
				failures += 1
				print("FAIL JavaScript JSX name:", source.strip(), "\nexpected:", expected, "\nafter:", after)
	# 元の文法の制限と，拡張に依る予約語・属性値の新しい誤受理を区別する
	for source in (
		"const alpha = <span alpha=\"a />;\n",
		"const alpha = <span alpha='a />;\n",
		"const alpha = <span alpha='alpha'beta' />;\n",
		"const alpha = <span class=\"a />;\n",
		"const alpha = <span class='a />;\n",
		"const alpha = <span class='alpha'beta' />;\n",
		"const alpha = <span class={class} />;\n",
		"const alpha = <span class={export} />;\n",
		"const class = 1;\n",
		"function alpha(export) {}\n"
	):
		# 属性名の受理範囲を広げた差と，値の式の誤受理を混同しない
		before: str = sexpression(original, source.replace("<span class=", "<span alpha="), "javascript")
		after = sexpression(extended, source, "javascript")
		count += 1
		if is_newly_accepted(before, after):
			failures += 1
			print("FAIL JavaScript invalid source newly accepted:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# 古典スクリプトの HTML 風の閉じ（言語仕様の附属書 B）を，演算子の位置でも行頭と複数行のブロックコメントの後でコメントとして読む
	# 行の終わりを挟む後置の `--` は無い為，複数行のブロックコメントの後の `--` の前で文を区切る
	for source, expected in (
		("(alpha\n--> beta\n);\n", "(program (expression_statement (parenthesized_expression (identifier) (html_comment))))"),
		(
			"f(alpha /*\n*/ --> beta\n);\n",
			"(program (expression_statement (call_expression function: (identifier) arguments: (arguments (identifier) (html_comment)))))"
		),
		(
			"alpha /*\n*/ --> beta\ngamma;\n",
			"(program (expression_statement (identifier)) (comment) (html_comment) (expression_statement (identifier)))"
		),
		(
			"alpha /*\n*/ --beta;\n",
			"(program (expression_statement (identifier)) (comment) (expression_statement (update_expression argument: (identifier))))"
		)
	):
		after = sexpression(extended, source, "javascript")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL JavaScript HTML-like close:", source.strip(), "\nexpected:", expected, "\nafter:", after)
	# タグ付テンプレートの不完全なエスケープ・括弧で囲むデコレーター・私的な名前と予約語の名前のデコレーター・`in` で始まる名前の行・文字列の中の `<!--`，`-->`・文の先頭とアロー関数の本体のブロックを読む
	for grammar in "javascript", "tsx", "typescript":
		name_kind: str = "(identifier)" if grammar == "javascript" else "(type_identifier)"
		for source, expected in (
			(
				"f`\\unicode \\x`;\n",
				"(expression_statement (call_expression function: (identifier) " +
				"arguments: (template_string (escape_sequence) (string_fragment) (escape_sequence))))"
			),
			(
				"@(a ?? b)\nclass L {}\n",
				"(class_declaration decorator: (decorator (parenthesized_expression " +
				f"(binary_expression left: (identifier) right: (identifier)))) name: {name_kind} body: (class_body))"
			),
			(
				"@a.#b.delete(1)\nclass L {}\n",
				"(class_declaration decorator: (decorator (call_expression function: (member_expression " +
				"object: (member_expression object: (identifier) property: (private_property_identifier)) " +
				"property: (property_identifier)) arguments: (arguments (number)))) " + f"name: {name_kind} body: (class_body))"
			),
			(
				"let p = a\nin2 = b\ninstanceof2()\n",
				"(lexical_declaration (variable_declarator name: (identifier) value: (identifier))) " +
				"(expression_statement (assignment_expression left: (identifier) right: (identifier))) " +
				"(expression_statement (call_expression function: (identifier) arguments: (arguments)))"
			),
			(
				"g(<p title=\"<!-- a -->\">b</p>);\n",
				"(expression_statement (call_expression function: (identifier) arguments: (arguments (jsx_element " +
				"open_tag: (jsx_opening_element name: (identifier) " +
				"attribute: (jsx_attribute (property_identifier) (string (string_fragment)))) (jsx_text) " +
				"close_tag: (jsx_closing_element name: (identifier))))))"
			),
			(
				"g(<p title=\"-->\" />);\n",
				"(expression_statement (call_expression function: (identifier) arguments: (arguments (jsx_self_closing_element " +
				"name: (identifier) attribute: (jsx_attribute (property_identifier) (string (string_fragment)))))))"
			),
			(
				"if(a) {\nb: c\n}\nelse d();\n",
				"(if_statement condition: (parenthesized_expression (identifier)) consequence: (statement_block " +
				"(labeled_statement label: (statement_identifier) body: (expression_statement (identifier)))) alternative: " +
				"(else_clause (expression_statement (call_expression function: (identifier) arguments: (arguments)))))"
			),
			(
				"a = () => { b: c };\n",
				"(expression_statement (assignment_expression left: (identifier) right: (arrow_function " +
				"parameters: (formal_parameters) body: (statement_block (labeled_statement label: (statement_identifier) " +
				"body: (expression_statement (identifier)))))))"
			),
			(
				"{ a: b }\n[c];\n",
				"(statement_block (labeled_statement label: (statement_identifier) body: (expression_statement (identifier)))) " +
				"(expression_statement (array (identifier)))"
			),
			(
				"a = { b: c }, { d } = e;\n",
				"(expression_statement (sequence_expression (assignment_expression left: (identifier) right: " +
				"(object (pair key: (property_identifier) value: (identifier)))) (assignment_expression left: " +
				"(object_pattern (shorthand_property_identifier_pattern)) right: (identifier))))"
			),
			(
				"a++ // b\n`c`;\n",
				"(expression_statement (update_expression argument: (identifier) (comment))) (expression_statement (template_string (string_fragment)))"
			),
			(
				"class L { a\nin = 1 }\n",
				f"(class_declaration name: {name_kind} body: (class_body " + (
					"member: (field_definition property: (property_identifier)) " +
					"member: (field_definition property: (property_identifier) value: (number))" if
					grammar == "javascript" else
					"(public_field_definition name: (property_identifier)) (public_field_definition name: (property_identifier) value: (number))"
				) + "))"
			)
		):
			# TypeScript の文法は JSX を読まない
			if grammar == "typescript" and source.startswith("g(<"):
				continue
			expected = f"(program {expected})"
			after = sexpression(extended, source, grammar)
			count += 1
			if after != expected:
				failures += 1
				print("FAIL ECMAScript lexical form:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
		# 再エクスポートの取込元の属性は，インポートと同じノードで読む
		attributes: str = "(import_attribute (object (pair key: (property_identifier) value: (string (string_fragment)))))"
		module: str = "source: (string (string_fragment))"
		for source, expected in (
			(
				"export { a } from \"m\" with { b: \"c\" };\n",
				f"(export_statement (export_clause (export_specifier name: (identifier))) {module} {attributes})"
			),
			("export * from \"m\" with { b: \"c\" };\n", f"(export_statement {module} {attributes})"),
			("export * as a from \"m\" with { b: \"c\" };\n", f"(export_statement (namespace_export (identifier)) {module} {attributes})"),
			*(
				(source, f"(export_statement declaration: (import_statement (import_require_clause (identifier) {module})))") for source in
				("export import a = require(\"m\");\n", "export import type a = require(\"m\");\n") if grammar != "javascript"
			)
		):
			before = sexpression(original, source, grammar)
			after = sexpression(extended, source, grammar)
			count += 1
			if not ERROR_NODE.search(before) or after != f"(program {expected})":
				failures += 1
				print("FAIL ECMAScript export form:", grammar, source.strip(), "\nbefore:", before, "\nexpected:", expected, "\nafter:", after)
		# 離して書いたタグの記号・属性値の `&`・演算子の語の名前・静的なメンバーの修飾子・続きの在り得ない位置の改行で終わる文とメンバーは，元の文法が読む近い形と同じ木とする
		tag_forms: tuple[tuple[str, str], ...] = (
			("a = <b / >;\n", "a = <b />;\n"),
			("a = <b c={d} /\n>;\n", "a = <b c={d} />;\n"),
			("a = <b c=\"&\" />;\n", "a = <b c=\"d\" />;\n"),
			("a = <b c='&' d='e' />;\n", "a = <b c='d' d='e' />;\n")
		)
		line_forms: tuple[tuple[str, str], ...] = (
			("a++\n(b).c();\n", "a++;\n(b).c();\n"),
			("a = b--\n[c, d] = e;\n", "a = b--;\n[c, d] = e;\n"),
			("a = () => {}\n+b;\n", "a = () => {};\n+b;\n"),
			("a = async () => {}\n/b/.c();\n", "a = async () => {};\n/b/.c();\n"),
			("import a from \"m\"\n`b`;\n", "import a from \"m\";\n`b`;\n"),
			("import \"m\"\n+a;\n", "import \"m\";\n+a;\n"),
			("export { a }\n`b`;\n", "export { a };\n`b`;\n"),
			("export * from \"m\"\n-a;\n", "export * from \"m\";\n-a;\n"),
			("let a\n/b/.c();\n", "let a;\n/b/.c();\n"),
			("debugger\n/a/.b();\n", "debugger;\n/a/.b();\n"),
			("class A { a\n*b() {} }\n", "class A { a;\n*b() {} }\n"),
			("class A { static #a\n*b() {} }\n", "class A { static #a;\n*b() {} }\n"),
			("class A { get\n*b() {} }\n", "class A { get;\n*b() {} }\n"),
			("export default function() {}\n(a).b();\n", "export default function() {};\n(a).b();\n"),
			("export default function*() {}\n[a].b();\n", "export default function*() {};\n[a].b();\n"),
			("export default async function() {}\n+a;\n", "export default async function() {};\n+a;\n"),
			("export default class {}\n/a/.b();\n", "export default class {};\n/a/.b();\n"),
			("export default class extends A {}\n`b`;\n", "export default class extends A {};\n`b`;\n"),
			("export default class {} /* a\n*/ /b/.c();\n", "export default class {}; /* a\n*/ /b/.c();\n"),
			("a() /* b\n*/ c();\n", "a(); /* b\n*/ c();\n"),
			("a++ /* b\n*/ (c).d();\n", "a++; /* b\n*/ (c).d();\n"),
			("a = () => {} /* b\n*/ [c].d();\n", "a = () => {}; /* b\n*/ [c].d();\n"),
			("a = b /* c\n*/ /* d */ ++e;\n", "a = b; /* c\n*/ /* d */ ++e;\n"),
			("class A { a = 1 /* b\n*/ c() {} }\n", "class A { a = 1; /* b\n*/ c() {} }\n"),
			("import a from \"m\"\nwith { b: \"c\" };\n", "import a from \"m\" with { b: \"c\" };\n")
		)
		script_forms: tuple[tuple[str, str], ...] = (
			("a = <b>c< / b>;\n", "a = <b>c</b>;\n"),
			("import a from \"m\"\n(b).c();\n", "import a from \"m\";\n(b).c();\n"),
			("let a\n[b].c();\n", "let a;\n[b].c();\n"),
			("class A { a\n[b]() {} }\n", "class A { a;\n[b]() {} }\n")
		)
		typed_forms: tuple[tuple[str, str], ...] = (
			("type A = B\n+a;\n", "type A = B;\n+a;\n"),
			("let a: B\n`c`;\n", "let a: B;\n`c`;\n"),
			("declare let a: B\n/c/.d();\n", "declare let a: B;\n/c/.d();\n"),
			("a\n.5.b();\n", "a;\n.5.b();\n"),
			("function a() {} /* b */ /* c\n*/ d();\n", "function a() {} /* b */\n/* c\n*/ d();\n"),
			("if(a) {} /* b */ /** c */ /* d\n*/ e();\n", "if(a) {} /* b */ /** c */\n/* d\n*/ e();\n"),
			("a = b as C /* d\n*/ [e].f();\n", "a = b as C; /* d\n*/ [e].f();\n"),
			("a = b satisfies C.D /* e\n*/ (f).g();\n", "a = b satisfies C.D; /* e\n*/ (f).g();\n"),
			("let a: B /* c\n*/ [d].e();\n", "let a: B; /* c\n*/ [d].e();\n"),
			("type A = B /* c\n*/ d();\n", "type A = B; /* c\n*/ d();\n"),
			("class A { a: B /* c\n*/ [d] = 1 }\n", "class A { a: B; /* c\n*/ [d] = 1 }\n"),
			("namespace A\n{ a; }\n", "namespace A { a; }\n"),
			("class A { a: B\n*c() {} }\n", "class A { a: B;\n*c() {} }\n"),
			("class A { a\n() {} }\n", "class A { a() {} }\n"),
			("class A { static\n[a] = 1 }\n", "class A { static [a] = 1 }\n"),
			("class A { static\n[a: string]: B }\n", "class A { [a: string]: B }\n"),
			("let as;\n", "let a;\n"),
			("let satisfies = 1, as: B;\n", "let a = 1, b: B;\n"),
			("let as!: B;\n", "let a!: B;\n"),
			("for(let as of b) c();\n", "for(let a of b) c();\n"),
			("type as<T> = B;\n", "type A<T> = B;\n"),
			("namespace as {}\n", "namespace a {}\n"),
			("module satisfies { a; }\n", "module b { a; }\n"),
			("async as => as;\n", "async a => a;\n"),
			("class A { static [a: string]: B; }\n", "class A { [a: string]: B; }\n"),
			("class A { static readonly [a: string]: B\nb: C }\n", "class A { readonly [a: string]: B\nb: C }\n"),
			("class A { static declare a: B; }\n", "class A { declare static a: B; }\n"),
			("class A { public static readonly declare a: B; }\n", "class A { public declare static readonly a: B; }\n"),
			("abstract class A { abstract declare readonly a: B; }\n", "abstract class A { declare abstract readonly a: B; }\n"),
			("function f(a? // b\n: B) {}\n", "function f(a // b\n?: B) {}\n"),
			("for(let of of a) b();\n", "for(let c of a) b();\n"),
			("a = (override - 1);\n", "a = (b - 1);\n"),
			("type A = (typeof type)[];\n", "type A = (typeof a)[];\n"),
			("type A = (number.B | C)[];\n", "type A = (a.B | C)[];\n"),
			("type A = (a: B) => asserts number;\n", "type A = (a: B) => asserts b;\n")
		)
		for source, plain in (
			*line_forms,
			*(() if grammar == "typescript" else tag_forms),
			*(script_forms if grammar == "javascript" else typed_forms)
		):
			before = sexpression(original, source, grammar)
			after = sexpression(extended, source, grammar)
			expected = sexpression(original, plain, grammar)
			count += 1
			if before == expected or ERROR_NODE.search(expected) or after != expected:
				failures += 1
				print("FAIL ECMAScript extended form:", grammar, repr(source), "\nbefore:", before, "\nexpected:", expected, "\nafter:", after)
		# 演算子・文・メンバーの名前と読む近い形は，元の木を保つ
		for source in (
			"export { a } from \"m\"\nwith(b) c();\n",
			"import a from \"m\"\nwithin = 1;\n",
			"a = b\n/ c > d;\n",
			"a\n(b);\n",
			"a = b\n[1].c();\n",
			"a = b\n`c`;\n",
			"a = b\n+ c;\n",
			"a\n++b;\n",
			"a = function() {}\n(b);\n",
			"a = class {}\n[b];\n",
			"a = () => b\n(c);\n",
			"class A { a = 1\n[b] = 2; }\n",
			"class A { static\n*a() {} }\n",
			"export default (function() {})\n(a);\n",
			"export default a\n[b];\n",
			"export default function a() {} // b\n(c).d()\n[e].f();\n",
			"export default async function* a() {}\n[b].c();\n",
			"export default class A {}\n/b/.c();\n",
			"a = b /* c\n*/ [d];\n",
			"a = b /* c\n*/ + d;\n",
			"a = b /* c */ /* d */ + e;\n",
			"async function a() { await /* b\n*/ c(); }\n",
			"a = b ? /* c */ (d) : e;\n",
			*(() if grammar == "typescript" else ("a = <b c=\"d && e &amp; f\" />;\n",)),
			*(
				("class A { a\n() {} }\n", "function a() {} /* b */ /* c\n*/ d();\n", "if(a) {} /* b */ /** c */ /* d\n*/ e();\n") if
				grammar == "javascript" else
				(
					"as = 1;\nf(as);\nas => as;\na as B;\na satisfies B;\n",
					"class A { static declare; }\n",
					"class A { static declare\na: B }\n",
					"class A { static declare(): B {} }\n",
					"class A { static [a]: B; static [b] = c; }\n",
					*(f"a = ({name} || b) && c;\na = ({name}.b / c) * d;\na = ({name});\n" for name in ("infer", "is", "keyof", "unique")),
					"type A = (is);\ntype B = (is | C)[];\ntype D = (is: E) => is is F;\n",
					"type A = B extends (infer as) ? C : D;\n",
					"interface A extends number, unknown<B> {}\n"
				)
			)
		):
			before = sexpression(original, source, grammar)
			after = sexpression(extended, source, grammar)
			count += 1
			if ERROR_NODE.search(before) or before != after:
				failures += 1
				print("FAIL ECMAScript near form changed:", grammar, repr(source), "\nbefore:", before, "\nafter:", after)
		# 公式の処理系が拒む近い形は，入力のエラーとする
		for source in (
			"export { a } with { b: \"c\" };\n",
			"a = < / b>;\n",
			*(
				("export { a } from \"m\" assert { b: \"c\" };\n",) if grammar == "javascript" else (
					"export { a } from \"m\" /* d\n*/ /* e */ assert { b: \"c\" };\n",
					"const a = new;\n",
					"let as B;\n",
					"let as const;\n",
					"interface A { static [a: string]: B; }\n",
					"a = <b>c< /b>;\n"
				)
			)
		):
			after = sexpression(extended, source, grammar)
			count += 1
			if not ERROR_NODE.search(after):
				failures += 1
				print("FAIL ECMAScript invalid form accepted:", grammar, repr(source), "\nafter:", after)
		# 行頭の `in`，`instanceof` の演算子は，後の空白の字と反復の見出の中かに依らず元の木を保つ
		# 後の改行で文・メンバーを終えない宣言の語の後の名前も，元の木を保つ
		for source in (
			*(
				f"a = b\n{word}{space}c;\n" for word in ("in", "instanceof") for space in
				"\u00A0\u1680\u2002\u2028\u2029\u202F\u205F\u3000\uFEFF"
			),
			*(f"a = b\nin{space}c;\n" for space in "\u200B\u2060"),
			*(f"for({word} a\nin b) {{}}\n" for word in ("let", "var")),
			*(f"let\n{name} = 2;\n" for name in ("in2", "in$", "instanceof_")),
			*(f"class A {{ static\n{name} = 1 }}\n" for name in ("in", "in2", "instanceof", "instanceof_")),
			*(f"class A {{ get\n{name}() {{ return 1 }} }}\n" for name in ("in", "in2", "instanceof", "instanceof_")),
			*(f"class A {{ set\n{name}(b) {{}} }}\n" for name in ("in", "in2", "instanceof", "instanceof_")),
			*(
				f"{head} {{ {word}\n{name}({parameter}): B }}\n" for head in ("interface A", "type A =") for word, parameter in
				(("get", ""), ("set", "b: B")) for name in ("in", "in2", "instanceof", "instanceof_")
			)
		):
			# 型の本体は JavaScript の構文ではない
			if grammar == "javascript" and source.startswith(("interface", "type")):
				continue
			before = sexpression(original, source, grammar)
			after = sexpression(extended, source, grammar)
			count += 1
			if ERROR_NODE.search(before) or before != after:
				failures += 1
				print("FAIL ECMAScript line start word changed:", grammar, repr(source), "\nbefore:", before, "\nafter:", after)
		# タグの無いテンプレートの不完全なエスケープは入力のエラーの儘とする
		for source in "x = `\\unicode`;\n", "x = `\\xg`;\n", "x = `\\u00g${a}`;\n":
			after = sexpression(extended, source, grammar)
			count += 1
			if not ERROR_NODE.search(after):
				failures += 1
				print("FAIL ECMAScript untagged escape newly accepted:", grammar, source.strip(), "\nafter:", after)
		# 配列と其の分割代入の空の要素・並びの末尾の区切・空の並びは，元の木を保つ
		for source in (
			"[, a,, b,,];\n",
			"[,];\n",
			"[, a] = b;\n",
			"let [a,, b,,] = c;\n",
			"f([a,, b], [,],);\n",
			"f();\nf(a,);\nf(...a,);\nnew F();\nnew F(a,);\na?.(b,);\nimport(\"a\",);\n",
			"({});\n({ a, });\n({ a, b: 1, c() {}, ...d, });\n",
			"let {} = a;\nlet { a, } = b;\nlet { a, b: [, c], d = 1, } = e;\n({ a, b, } = c);\nfor(const { a, } of b) {}\n"
		):
			before = sexpression(original, source, grammar)
			after = sexpression(extended, source, grammar)
			count += 1
			if ERROR_NODE.search(before) or before != after:
				failures += 1
				print("FAIL ECMAScript array hole or trailing comma changed:", grammar, source.strip(), "\nbefore:", before, "\nafter:", after)
		# 実引数・オブジェクト・オブジェクトの分割代入の空の要素は，入力のエラーとする
		for source in (
			"f(,);\n",
			"f(, a);\n",
			"f(a,,);\n",
			"f(a,, b);\n",
			"f(...a,, b);\n",
			"new F(a,,);\n",
			"a?.(b,,);\n",
			"import(\"a\",,);\n",
			"@d(a,,) class A {}\n",
			"({ , });\n",
			"({ a,, });\n",
			"({ a,, b });\n",
			"let { , } = a;\n",
			"let { a,, } = b;\n",
			"let { a,, b } = c;\n",
			"({ a,, b } = c);\n"
		):
			after = sexpression(extended, source, grammar)
			count += 1
			if not ERROR_NODE.search(after):
				failures += 1
				print("FAIL ECMAScript empty list element accepted:", grammar, source.strip(), "\nafter:", after)
	# 同じ行の閉じの後置の `--` と比較，及び元の文法が文の位置で読む閉じは，元の木を保つ
	for source in "(alpha /* c */ --> beta);\n", "alpha-->beta;\n", "alpha\n/* c */ --> beta\n":
		before = sexpression(original, source, "javascript")
		after = sexpression(extended, source, "javascript")
		count += 1
		if before != after:
			failures += 1
			print("FAIL JavaScript same-line close changed:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# 独立した期待と既存の木を照合した件数の返戻
	return count, failures

def verify_typescript_inputs(original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""束縛名・文境界・型問合せの型引数と，既存の正常な形の木を照合する
	入力の総長 L・解析量 P・S 式の総長 S に対して O(L+P+S)
	引数：
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗した場合
	"""
	# 束縛位置と待機の式の構文の照合
	# 束縛位置だけに識別子を認め，真の待機の式は元の読取を保つ
	patterns: tuple[tuple[str, str], ...] = (
		("[...await]", "(array_pattern (rest_pattern (identifier)))"),
		("[await]", "(array_pattern (identifier))"),
		("{...await}", "(object_pattern (rest_pattern (identifier)))"),
		(
			"{alpha: await = 1}",
			"(object_pattern (pair_pattern key: (property_identifier) value: (assignment_pattern left: (identifier) right: (number))))"
		),
		("{alpha: await}", "(object_pattern (pair_pattern key: (property_identifier) value: (identifier)))")
	)
	count: int = 0
	failures: int = 0
	for grammar, directory in ("typescript", "typescript"), ("tsx", "typescriptreact"):
		for pattern, tree in patterns:
			source: str = f"var {pattern} = alpha;\n"
			expected: str = f"(program (variable_declaration (variable_declarator name: {tree} value: (identifier))))"
			after: str = sexpression(extended, source, grammar)
			count += 1
			if after != expected:
				failures += 1
				print("FAIL TypeScript binding name:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
		# 型問合せを含む型引数は，比較とカンマ式へ分けず，通常の型引数と同じ呼出の子にする
		query: str = "(type_query (call_expression function: (import) arguments: (arguments (string (string_fragment)))))"
		options: str = (
			"(object (pair key: (property_identifier) value: (object " +
			"(pair key: (string (string_fragment)) value: (string (string_fragment))))))"
		)
		query_options: str = (
			"(type_query (call_expression function: (import) arguments: (arguments (string (string_fragment)) " + options + ")))"
		)
		for arguments, types in (
			("typeof import(\"x\")", query),
			("typeof import(\"x\"), B", query + " (type_identifier)"),
			("typeof import(\"x\", { assert: { \"resolution-mode\": \"import\" } }), B", query_options + " (type_identifier)"),
			("typeof import(\"x\", { with: { \"resolution-mode\": \"import\" } }), B", query_options + " (type_identifier)"),
			("A, typeof import(\"x\"), B", "(type_identifier) " + query + " (type_identifier)"),
			(
				"typeof import(\"x\").alpha, B",
				"(type_query (member_expression object: " + query[len("(type_query "):-1] +
				" property: (property_identifier))) (type_identifier)"
			),
			(
				"typeof import(\"x\").alpha<A>, B",
				"(type_query (instantiation_expression function: (member_expression object: " + query[len("(type_query "):-1] +
				" property: (property_identifier)) " + "type_arguments: (type_arguments (type_identifier)))) (type_identifier)"
			),
			(
				"Box<typeof import(\"x\")>, B",
				"(generic_type name: (type_identifier) type_arguments: (type_arguments " + query + ")) (type_identifier)"
			)
		):
			for (
				callee,
				function
			) in ("f", "(identifier)"), ("alpha.f", "(member_expression object: (identifier) property: (property_identifier))"):
				source = f"{callee}<{arguments}>(y);\n"
				call: str = (
					f"(call_expression function: {function} type_arguments: (type_arguments {types}) arguments: (arguments (identifier)))"
				)
				for opening, closing, expected in (
					("", "", f"(program (expression_statement {call}))"),
					("const alpha = ", "", f"(program (lexical_declaration (variable_declarator name: (identifier) value: {call})))"),
					(
						"function g() { return ",
						" }",
						"(program (function_declaration name: (identifier) parameters: (formal_parameters) body: " +
						f"(statement_block (return_statement {call}))))"
					)
				):
					after = sexpression(extended, opening + source.strip() + closing, grammar)
					count += 1
					if after != expected:
						failures += 1
						print(
							"FAIL TypeScript import type argument:",
							grammar,
							opening + source.strip() + closing,
							"\nexpected:",
							expected,
							"\nafter:",
							after
						)
		# 正当な比較・通常の型引数・型注釈・値の `typeof` と `import` の構文木は変えない
		for source in (
			"f < typeof import(\"x\"), B > y;\n",
			"f < typeof import(\"x\").alpha(), B > (y);\n",
			"f < typeof import(\"x\")?.alpha, B > (y);\n",
			"f < typeof import(\"x\")?.[\"alpha\"], B > (y);\n",
			"f < typeof import(\"x\")[\"alpha\"](), B > (y);\n",
			"f < typeof import(\"x\", { with: { alpha: \"y\" } }).alpha(), B > (y);\n",
			"f < typeof import(alpha()), B > (y);\n",
			"f < typeof import(\"x\" + \"y\"), B > (y);\n",
			"f < typeof import(\"x\", { alpha: 1 }), B > (y);\n",
			"f < typeof import(\"x\", { with: alpha() }), B > (y);\n",
			"f < typeof import(\"x\", { with: { ...alpha } }), B > (y);\n",
			"f < typeof import(\"x\", { with: { alpha: \"y\" } },), B > (y);\n",
			"(f < typeof import(\"x\")), B > (y);\n",
			"f<A, B>(y);\n",
			"new Box<typeof import(\"x\"), B>(y);\n",
			"type Alpha = typeof import(\"x\");\n",
			"type Alpha = typeof import(\"x\", { with: { \"resolution-mode\": \"import\" } });\n",
			"type Alpha = typeof import(alpha);\n",
			"type Alpha = typeof import(\"x\").alpha;\n",
			"type Alpha = typeof import(\"x\").alpha<A>;\n",
			"typeof import(\"x\");\n",
			"alpha(typeof import(\"x\"), beta);\n",
			"f<typeof alpha.beta, B>(y);\n",
			"f<typeof alpha[\"x\"], B>(y);\n",
			"type Alpha = typeof alpha.beta[\"x\"];\n",
			"x = a as T || b;\n",
			"x = a satisfies T && b;\n",
			"if (a as T[]\n|| b) c();\n",
			"interface A { a: B\n[c]: D }\n",
			"interface A { (a: B): C\n(d: E): F }\n",
			"class A { a?: B\n[c]() {} }\n",
			"class A { a: B\n[c] = d }\n",
			"let a: B\n[c] = d;\n",
			"x = a<b>// k\r(c);\n",
			"x = a<b>/* k\u2028 */(c);\n"
		):
			before = sexpression(original, source, grammar, True)
			after = sexpression(extended, source, grammar, True)
			count += 1
			if before != after:
				failures += 1
				print("FAIL TypeScript existing query tree changed:", grammar, source.strip(), "\nbefore:", before, "\nafter:", after)
		# 後置の `!`・型引数は直前の一次式，`as`，`satisfies` は関係演算子の優先順位で読み，値の呼出・オプショナルチェーンを含む型問合せは比較と読む
		for source, expected in (
			(
				"a || b! > c;\n",
				"(binary_expression left: (identifier) right: " +
				"(binary_expression left: (non_null_expression (identifier)) right: (identifier)))"
			),
			("-a!;\n", "(unary_expression argument: (non_null_expression (identifier)))"),
			("a || b as T;\n", "(binary_expression left: (identifier) right: (as_expression (identifier) (type_identifier)))"),
			(
				"a === b satisfies T;\n",
				"(binary_expression left: (identifier) right: (satisfies_expression (identifier) (type_identifier)))"
			),
			("a + b as T;\n", f"(as_expression {TYPESCRIPT_PAIR} (type_identifier))"),
			("await a as T;\n", "(as_expression (await_expression (identifier)) (type_identifier))"),
			(
				"await f<A, B>(y);\n",
				"(await_expression (call_expression function: (identifier) " +
				"type_arguments: (type_arguments (type_identifier) (type_identifier)) arguments: (arguments (identifier))))"
			),
			(
				"-f<T>(x);\n",
				"(unary_expression argument: (call_expression function: (identifier) " +
				"type_arguments: (type_arguments (type_identifier)) arguments: (arguments (identifier))))"
			),
			(
				"a + f<T>`x`;\n",
				"(binary_expression left: (identifier) right: (call_expression function: (identifier) " +
				"type_arguments: (type_arguments (type_identifier)) arguments: (template_string (string_fragment))))"
			),
			*(
				(
					f"a < {left} {operator} d > (e);\n",
					f"(binary_expression left: (binary_expression left: (identifier) right: {tree}) " +
					"right: (binary_expression left: (identifier) right: (parenthesized_expression (identifier))))"
				) for left, tree in (("b", "(identifier)"), ("b.c", TYPESCRIPT_MEMBER)) for operator in ("&&", "||")
			),
			("a<B>\n[c];\n", f"(subscript_expression object: {TYPESCRIPT_APPLIED_NAME} index: (identifier))"),
			*(
				(f"a<B>{gap}{operator} c;\n", f"(binary_expression left: {TYPESCRIPT_APPLIED_NAME} right: (identifier))") for gap in
				("", " ", "\n") for operator in ("<<", "<=")
			),
			*(
				(
					f"a<B>{gap}/c/d;\n",
					f"(binary_expression left: (binary_expression left: {TYPESCRIPT_APPLIED_NAME} right: (identifier)) right: (identifier))"
				) for gap in ("", " ", "\n")
			),
			*(
				(
					f"a < b > {operator}c;\n",
					f"(binary_expression left: {TYPESCRIPT_PAIR} right: (unary_expression argument: (identifier)))"
				) for operator in "!+-~"
			),
			*(
				(
					f"f < typeof {callee}(), B > (y);\n",
					"(sequence_expression (binary_expression left: (identifier) right: " +
					f"(unary_expression argument: (call_expression function: {function} arguments: (arguments)))) " +
					"(binary_expression left: (identifier) right: (parenthesized_expression (identifier))))"
				) for callee, function in (("alpha", "(identifier)"), ("alpha.beta", TYPESCRIPT_MEMBER))
			),
			*(
				(
					f"f < typeof {operand}, B > (y);\n",
					f"(sequence_expression (binary_expression left: (identifier) right: (unary_expression argument: {tree})) " +
					"(binary_expression left: (identifier) right: (parenthesized_expression (identifier))))"
				) for operand, tree in (
					("alpha?.beta", "(member_expression object: (identifier) optional_chain: (optional_chain) property: (property_identifier))"),
					(
						"alpha?.[\"x\"]",
						"(subscript_expression object: (identifier) optional_chain: (optional_chain) index: (string (string_fragment)))"
					)
				)
			)
		):
			expected = f"(program (expression_statement {expected}))"
			after = sexpression(extended, source, grammar)
			count += 1
			if after != expected:
				failures += 1
				print("FAIL TypeScript precedence:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
		# 型の演算子の位置の論理演算子と，型問合せの修飾のオプショナルチェーンは入力のエラーとする
		for source in "type A = b || c;\n", "type A = b && c;\n", "type A = typeof b?.c;\n", "type A = typeof b?.[\"c\"];\n":
			after = sexpression(extended, source, grammar)
			count += 1
			if not ERROR_NODE.search(after):
				failures += 1
				print("FAIL TypeScript invalid operator read as a type:", grammar, source.strip(), "\nafter:", after)
		# `import` の型・修飾子の並び・`in` で始まる名前の宣言と，括弧で囲むデコレーターを読む
		imported: str = (
			"(member_expression object: (call_expression function: (import) " +
			"arguments: (arguments (string (string_fragment)))) property: (property_identifier))"
		)
		for source, expected in (
			*(
				(
					f"type A = {{ [{name} in keyof B]: C }};\n",
					"(type_alias_declaration name: (type_identifier) value: (object_type (index_signature " +
					"(mapped_type_clause name: (type_identifier) type: (index_type_query (type_identifier))) " +
					"type: (type_annotation (type_identifier)))))"
				) for name in ("beta", "type", "module", "get")
			),
			("type A = import(\"a\").B[];\n", f"(type_alias_declaration name: (type_identifier) value: (array_type {imported}))"),
			(
				"type A = readonly import(\"a\").C[\"d\"][];\n",
				"(type_alias_declaration name: (type_identifier) value: (readonly_type (array_type " +
				f"(lookup_type {imported} (literal_type (string (string_fragment)))))))"
			),
			(
				"type A = keyof import(\"a\").D<E>;\n",
				"(type_alias_declaration name: (type_identifier) value: (index_type_query " +
				f"(generic_type name: {imported} type_arguments: (type_arguments (type_identifier)))))"
			),
			(
				"type A = import(\"a\")<E>;\n",
				"(type_alias_declaration name: (type_identifier) value: (generic_type " +
				"name: (call_expression function: (import) arguments: (arguments (string (string_fragment)))) " +
				"type_arguments: (type_arguments (type_identifier))))"
			),
			(
				"interface N { a?: B\nin2?: C }\n",
				"(interface_declaration name: (type_identifier) body: (interface_body" +
				" (property_signature name: (property_identifier) type: (type_annotation (type_identifier)))" * 2 + "))"
			),
			(
				"abstract class M { protected abstract override readonly d: C; }\n",
				"(abstract_class_declaration name: (type_identifier) body: (class_body (public_field_definition " +
				"(accessibility_modifier) (override_modifier) name: (property_identifier) type: (type_annotation (type_identifier)))))"
			),
			(
				"abstract class M { abstract accessor d: C; override accessor e = 1; }\n",
				"(abstract_class_declaration name: (type_identifier) body: (class_body " +
				"(public_field_definition name: (property_identifier) type: (type_annotation (type_identifier))) " +
				"(public_field_definition (override_modifier) name: (property_identifier) value: (number))))"
			),
			(
				"class L { static accessor c = 1; }\n",
				"(class_declaration name: (type_identifier) body: (class_body " +
				"(public_field_definition name: (property_identifier) value: (number))))"
			)
		):
			expected = f"(program {expected})"
			after = sexpression(extended, source, grammar)
			count += 1
			if after != expected:
				failures += 1
				print("FAIL TypeScript declaration form:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
		# メソッド名と仮引数の間の改行は，名前に依らずフィールドを作らない
		method: str = (
			"(program (class_declaration name: (type_identifier) body: (class_body " +
			"(method_definition name: (property_identifier) parameters: (formal_parameters) " +
			"body: (statement_block (return_statement (number)))))))"
		)
		for name in "abstract", "accessor", "alpha", "async", "get", "readonly", "set", "static":
			for gap in "", "\n":
				source = f"class Box{{{name}{gap}(){{return 1;}}}}\n"
				after = sexpression(extended, source, grammar)
				count += 1
				if after != method:
					failures += 1
					print("FAIL TypeScript method boundary:", grammar, source.strip(), "\nexpected:", method, "\nafter:", after)
		# 改行で終わるフィールド名と，後続のフィールドの独立した読み
		expected = (
			"(program (class_declaration name: (type_identifier) body: (class_body " +
			"(public_field_definition name: (property_identifier)) " +
			"(public_field_definition name: (property_identifier) value: (number)))))"
		)
		after = sexpression(extended, "class Box{accessor\nalpha=1}\n", grammar)
		count += 1
		if after != expected:
			failures += 1
			print("FAIL TypeScript field boundary:", grammar, "\nexpected:", expected, "\nafter:", after)
		# 修復で区切った名前の式文と，後続のクラスの宣言を別の構文へ読む
		expected = "(program (expression_statement (identifier)) (class_declaration name: (type_identifier) body: (class_body)))"
		after = sexpression(extended, "abstract;\nclass Box {}\n", grammar)
		count += 1
		if after != expected:
			failures += 1
			print("FAIL TypeScript declaration boundary:", grammar, "\nexpected:", expected, "\nafter:", after)
		# 明示した区切でメソッド名を失った入力の，新しい誤受理を検出する
		source = "class Box{alpha;\n(){}}\n"
		before: str = sexpression(original, source, grammar)
		after = sexpression(extended, source, grammar)
		count += 1
		if is_newly_accepted(before, after):
			failures += 1
			print("FAIL TypeScript missing method name newly accepted:", grammar, "\nbefore:", before, "\nafter:", after)
		# 型・関数シグネチャ・計算した名前・真の待機の式の木を保持する
		for source in (
			"abstract class Box {}\n",
			"class Box{alpha\n[1](){return 1;}}\n",
			"class Box{async alpha(){return await alpha();}}\n",
			"class Box{alpha: number\nbeta(): void;}\n",
			"type Alpha = number\n(alpha);\n",
			"function alpha(): number\n(alpha);\n",
			"async function alpha(){return await (alpha());}\n"
		):
			before: str = sexpression(original, source, grammar)
			after = sexpression(extended, source, grammar)
			count += 1
			if before != after:
				failures += 1
				print("FAIL TypeScript existing tree changed:", grammar, source.strip(), "\nbefore:", before, "\nafter:", after)
		# テンプレートリテラル型の本文のエスケープを，値のテンプレート文字列と同じエスケープのトークンで読む
		for source, parts in (
			(
				"type Alpha = `\\${{${string}}}`;\n",
				"(escape_sequence) (string_fragment) (template_type (predefined_type)) (string_fragment)"
			),
			(
				"type Alpha = `a\\n${number}\\``;\n",
				"(string_fragment) (escape_sequence) (template_type (predefined_type)) (escape_sequence)"
			)
		):
			expected = f"(program (type_alias_declaration name: (type_identifier) value: (template_literal_type {parts})))"
			after = sexpression(extended, source, grammar)
			count += 1
			if after != expected:
				failures += 1
				print("FAIL TypeScript template literal type escape:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
		# エスケープを含まないテンプレートリテラル型の木を保持する
		for source in "type Alpha = `a{${string}}`;\n", "type Alpha = `${string}-${number}`;\n", "type Alpha = ``;\n":
			before = sexpression(original, source, grammar)
			after = sexpression(extended, source, grammar)
			count += 1
			if before != after:
				failures += 1
				print("FAIL TypeScript template literal type changed:", grammar, source.strip(), "\nbefore:", before, "\nafter:", after)
	# 再現と既存の木の照合結果の返戻
	return count, failures

def verify_reading_inputs(source_dir: pathlib.Path, original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""文脈依存の識別子・`exec` の式・末尾の文を，独立した木と既存の正常な木で照合する
	ファイル数 F・パスの最大長 D・入力の総長 L・解析量 P・S 式の総長 S に対して O(F D log(F+1)+L+P+S)
	引数：
		source_dir: ゴールデンテストを持つ作業ツリー
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗又は入力が欠ける場合
	"""
	# 入力の式・文・フィールドから手で定めた期待
	count: int = 0
	failures: int = 0
	source: str
	expected: str
	for grammar in "javascript", "typescript", "tsx":
		for source, expected in (
			("using = alpha;\n", "(program (expression_statement (assignment_expression left: (identifier) right: (identifier))))"),
			(
				"using(alpha);\n",
				"(program (expression_statement (call_expression function: (identifier) arguments: (arguments (identifier)))))"
			),
			(
				"using.beta = alpha;\n",
				"(program (expression_statement (assignment_expression left: " +
				"(member_expression object: (identifier) property: (property_identifier)) right: (identifier))))"
			),
			(
				"using[0] = 1;\n",
				"(program (expression_statement (assignment_expression left: " +
				"(subscript_expression object: (identifier) index: (number)) right: (number))))"
			),
			(
				"using [alpha] = beta;\n",
				"(program (expression_statement (assignment_expression left: " +
				"(subscript_expression object: (identifier) index: (identifier)) right: (identifier))))"
			),
			(
				"using[alpha](beta);\n",
				"(program (expression_statement (call_expression function: " +
				"(subscript_expression object: (identifier) index: (identifier)) arguments: (arguments (identifier)))))"
			),
			(
				"using[alpha].beta = 1;\n",
				"(program (expression_statement (assignment_expression left: (member_expression object: " +
				"(subscript_expression object: (identifier) index: (identifier)) property: (property_identifier)) right: (number))))"
			),
			("var using = alpha;\n", "(program (variable_declaration (variable_declarator name: (identifier) value: (identifier))))"),
			("using alpha = beta;\n", "(program (using_declaration (variable_declarator name: (identifier) value: (identifier))))"),
			(
				"await using alpha = beta, gamma = delta;\n",
				"(program (using_declaration (variable_declarator name: (identifier) value: (identifier)) " +
				"(variable_declarator name: (identifier) value: (identifier))))"
			),
			(
				"for(using of = alpha; ; ) {}\n",
				"(program (for_statement initializer: (using_declaration (variable_declarator name: (identifier) value: (identifier))) " +
				"condition: (empty_statement) body: (statement_block)))"
			),
			*(
				() if grammar == "javascript" else (
					(
						"for(using as: Alpha = beta; ; ) {}\n",
						"(program (for_statement initializer: (using_declaration (variable_declarator name: (identifier) " +
						"type: (type_annotation (type_identifier)) value: (identifier))) condition: (empty_statement) body: (statement_block)))"
					),
				)
			)
		):
			after: str = sexpression(extended, source, grammar)
			count += 1
			if after != expected:
				failures += 1
				print("FAIL contextual using:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
	for source, code_tree in (
		("alpha()", "(call function: (identifier) arguments: (argument_list))"),
		("alpha.beta", "(attribute object: (identifier) attribute: (identifier))"),
		("alpha[0]", "(subscript value: (identifier) subscript: (integer))"),
		("alpha + beta", "(binary_operator left: (identifier) right: (identifier))")
	):
		for suffix, namespace_tree in ("", ""), (" in scope", " (identifier)"), (" in scope, local", " (identifier) (identifier)"):
			expected = f"(module (exec_statement code: {code_tree}{namespace_tree}))"
			after = sexpression(extended, f"exec {source}{suffix}\n", "python")
			count += 1
			if after != expected:
				failures += 1
				print("FAIL Python exec expression:", source, suffix, "\nexpected:", expected, "\nafter:", after)
	# 型の別名の文は名前と型仮引数の左辺だけで，其れ以外の `type` に続く文は式文として読む
	call_tree: str = "(call function: (identifier) arguments: (argument_list (identifier)))"
	generic_tree: str = "(type (generic_type (identifier) (type_parameter (type (identifier)))))"
	for source, expected, is_original in (
		(
			"type(x).y = 1\n",
			f"(module (assignment left: (attribute object: {call_tree} attribute: (identifier)) right: (integer)))",
			False
		),
		(
			"type(z)[0] = 2\n",
			f"(module (assignment left: (subscript value: {call_tree} subscript: (integer)) right: (integer)))",
			False
		),
		("type X = int\n", "(module (type_alias_statement left: (type (identifier)) right: (type (identifier))))", True),
		("type Alias[T] = list[T]\n", f"(module (type_alias_statement left: {generic_tree} right: {generic_tree}))", True)
	):
		after = sexpression(extended, source, "python")
		count += 1
		if after != expected or is_original and sexpression(original, source, "python") != expected:
			failures += 1
			print("FAIL Python type alias statement:", source.strip(), "\nexpected:", expected, "\nafter:", after)
	# `*` の被演算子は `or_expr` の全体を取り，`*` を置ける全ての位置で，元の文法が正しく読む名前の被演算子と同じ役割へ読む
	wrapped: str = "(parenthesized_expression (identifier))"
	make_tree: str = "(call function: (identifier) arguments: (argument_list (identifier)))"
	for position in (
		"for p in {}, a: pass",
		"for p in a, {}: pass",
		"for p in {},: pass",
		"y = {}, 1",
		"y = z = 1, {}",
		"y: int = {}, 1",
		"y += {}, 1",
		"def f(): return {}, 1",
		"def f(): yield {}, 1",
		"a[{}, 1]",
		"a[1, {}]",
		"{}, 1",
		"1, {}",
		"f\"{{{}, 1}}\"",
		"match {}, 1:\n\tcase _: pass"
	):
		# 後続の文が在っても，同じ範囲を読む別の並びへ替わらない事を含めて検査する
		before = sexpression(original, "x = 1\n" + position.format("*b") + "\nz = 1\n", "python")
		for operand, operand_tree in (
			("b", "(identifier)"),
			("(o)", wrapped),
			("[o]", "(list (identifier))"),
			("(o for o in b)", "(generator_expression body: (identifier) (for_in_clause left: (identifier) right: (identifier)))"),
			("{1: 2}", "(dictionary (pair key: (integer) value: (integer)))"),
			("f(x)", make_tree),
			("(o)(x)", f"(call function: {wrapped} arguments: (argument_list (identifier)))"),
			("f(x).c", f"(attribute object: {make_tree} attribute: (identifier))"),
			("f(x)[0]", f"(subscript value: {make_tree} subscript: (integer))"),
			("(o) + 1", f"(binary_operator left: {wrapped} right: (integer))"),
			("b | c", "(binary_operator left: (identifier) right: (identifier))"),
			("-b", "(unary_operator argument: (identifier))")
		):
			source = "x = 1\n" + position.format("*" + operand) + "\nz = 1\n"
			expected = before.replace("(list_splat (identifier))", f"(list_splat {operand_tree})")
			after = sexpression(extended, source, "python")
			count += 1
			if before.count("(list_splat (identifier))") != 1 or ERROR_NODE.search(before) or after != expected:
				failures += 1
				print("FAIL Python starred operand:", source.strip(), "\nexpected:", expected, "\nafter:", after)
	# 元の文法が `*` を属性・添字・呼出の対象の名前だけへ結び付けた形は，被演算子の全体へ結び付ける
	index_tree: str = "(subscript value: (identifier) subscript: (identifier) subscript: (ellipsis))"
	for source, expected in (
		(
			"*b.c, d = e\n",
			"(assignment left: (pattern_list (list_splat_pattern (attribute object: (identifier) attribute: (identifier))) (identifier)) " +
			"right: (identifier))"
		),
		(
			"[*b[0], c] = d\n",
			"(assignment left: (list_pattern (list_splat_pattern (subscript value: (identifier) subscript: (integer))) (identifier)) " +
			"right: (identifier))"
		),
		(
			"def f(*a: *b[c, ...]): pass\n",
			"(function_definition name: (identifier) parameters: (parameters (typed_parameter (list_splat_pattern (identifier)) type: " +
			f"(type (list_splat {index_tree})))) body: (block (pass_statement)))"
		),
		(
			"y: a[*b[c, ...]]\n",
			"(assignment left: (identifier) type: (type (generic_type (identifier) (type_parameter (type " +
			f"(list_splat {index_tree}))))))"
		),
		(
			"a[*b or c]\n",
			"(subscript value: (identifier) subscript: (list_splat (boolean_operator left: (identifier) right: (identifier))))"
		),
		(
			"a = [*f(b)]\n",
			"(assignment left: (identifier) right: (list (list_splat (call function: (identifier) arguments: (argument_list (identifier))))))"
		),
		(
			"with (*b, c): pass\n",
			"(with_statement (with_clause (with_item value: (tuple (list_splat (identifier)) (identifier)))) body: (block (pass_statement)))"
		)
	):
		after = sexpression(extended, "x = 1\n" + source, "python")
		count += 1
		if after != f"(module (assignment left: (identifier) right: (integer)) {expected})":
			failures += 1
			print("FAIL Python starred binding:", source.strip(), "\nexpected:", expected, "\nafter:", after)
	# 置換フィールドの直下の `:=` は `=` で始まる書式指定で，`:` で始まる書式指定と同じ木に為り，括弧の中では代入式の儘とする
	for value in "a", "print", "type", "a, b", "a if b else c", "not a", "a.b", "a[0]", "a!r", "a = ", "(a := 1)":
		for text in "=", "=05", "=^60", "=>10", "={w}", "=+5":
			before = sexpression(extended, f"x = f\"{{{value}:{text.replace('=', '*')}}}\"\n", "python")
			after = sexpression(extended, f"x = f\"{{{value}:{text}}}\"\n", "python")
			count += 1
			if ERROR_NODE.search(before) or before != after or after.count("named_expression") != value.count(":="):
				failures += 1
				print("FAIL Python format specifier:", f"{{{value}:{text}}}", "\nbefore:", before, "\nafter:", after)
	# `or_expr` より弱い演算と，`*` を置けない位置の `*` を拒む
	for source in (
		"y = 1, *b or c\n",
		"y = 1, *b if c else d\n",
		"y = 1, *not b\n",
		"y = 1, *b == c\n",
		"y = 1, *lambda: b\n",
		"y = 1, * *b\n",
		"y = 1 + *b\n",
		"y = -*b\n",
		"y = (*b)\n",
		"for p in *b or c, a: pass\n",
		"assert *b\n",
		"a[*b:c]\n"
	):
		after = sexpression(extended, "x = 1\n" + source, "python")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL Python starred expression accepted:", source.strip(), "\nafter:", after)
	for statement, statement_tree in (
		("@debug alpha", "(debug_statement (plain_value))"),
		("@error alpha", "(error_statement (plain_value))"),
		("@extend .alpha", "(extend_statement (class_selector (class_name)))"),
		("@include alpha", "(include_statement (identifier))"),
		("@include ns.alpha(1)", "(include_statement (qualified_mixin_name) (arguments (argument value: (integer_value))))"),
		("@return 1", "(return_statement (integer_value))"),
		("@warn alpha", "(warn_statement (plain_value))")
	):
		expected = f"(stylesheet (rule_set (selectors (class_selector (class_name))) (block {statement_tree})))"
		if statement.startswith("@return"):
			expected = f"(stylesheet (function_statement name: (identifier) (parameters) (block {statement_tree})))"
		for terminator in "", ";":
			source = (
				f"@function alpha() {{ {statement}{terminator} }}\n" if
				statement.startswith("@return") else
				f".alpha {{ {statement}{terminator} }}\n"
			)
			after = sexpression(extended, source, "scss")
			count += 1
			if after != expected:
				failures += 1
				print("FAIL SCSS final statement:", statement, terminator, "\nexpected:", expected, "\nafter:", after)
	# モジュールの文を含むファイル末尾の省略形を照合する
	for statement, statement_tree in (
		("@debug alpha", "(debug_statement (plain_value))"),
		("@forward \"alpha\"", "(forward_statement (string_value))"),
		("@include alpha", "(include_statement (identifier))"),
		("@use \"alpha\"", "(use_statement (string_value))")
	):
		expected = f"(stylesheet {statement_tree})"
		after = sexpression(extended, statement, "scss")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL SCSS final top-level statement:", statement, "\nexpected:", expected, "\nafter:", after)
	# 未知のアット規則と値だけの文は，区切の有無に依らず元の役割へ読む
	for statement, statement_tree in (
		("@alpha", "(at_rule (at_keyword))"),
		("@alpha 1", "(postcss_statement (at_keyword) (integer_value))"),
		("@alpha beta", "(at_rule (at_keyword) (keyword_query))"),
		("@alpha \"beta\"", "(postcss_statement (at_keyword) (string_value))")
	):
		for opening, closing in ("", ""), (".alpha { ", " }"):
			if opening:
				expected = f"(stylesheet (rule_set (selectors (class_selector (class_name))) (block {statement_tree})))"
			else:
				expected = f"(stylesheet {statement_tree})"
			before = sexpression(original, opening + statement + ";" + closing, "scss")
			count += 1
			if before != expected:
				failures += 1
				print("FAIL SCSS original at-rule reading:", statement, opening, "\nexpected:", expected, "\nbefore:", before)
			for terminator in "", ";":
				after = sexpression(extended, opening + statement + terminator + closing, "scss")
				count += 1
				if after != expected:
					failures += 1
					print("FAIL SCSS final at-rule reading:", statement, opening, terminator, "\nexpected:", expected, "\nafter:", after)
	# 既存の正しいリソースの宣言と Python 3 の式の読みを変えない
	for grammar, source in (
		("javascript", "using alpha = beta;\n"),
		("javascript", "async function alpha(){ await using beta = gamma; }\n"),
		("python", "exec(alpha())\n"),
		("python", "exec + alpha\n"),
		("python", "exec[alpha]\n"),
		("python", "x = 1\n*alpha, beta = gamma\n"),
		("python", "x = 1\nalpha, *beta.gamma = *delta, 1\n"),
		("python", "x = 1\nfor *alpha, beta in gamma: pass\n"),
		("python", "x = 1\nalpha = *beta,\nalpha = *beta, gamma\nalpha = *beta, gamma = delta\nalpha = 1\n"),
		("python", "x = 1\nalpha = beta,\nalpha = beta, gamma,\nalpha = beta, gamma = delta\nalpha = 1\n"),
		("python", "x = 1\nalpha += *beta,\nalpha: int = *beta,\nalpha = f\"{*beta, gamma}\"\nalpha = 1\n"),
		("python", "x = 1\nalpha = (*beta,)\nalpha = (*beta, gamma,)\nalpha = (beta)\nalpha = ()\nalpha = (yield)\n"),
		("python", "x = 1\nalpha = [*beta]\nalpha = { *beta }\nalpha = [(*beta), gamma]\nalpha((*beta))\n"),
		("python", "x = 1\nalpha(*beta or gamma, *beta(1))\n"),
		("python", "x = 1\nalpha: beta[*gamma]\n"),
		("python", "x = 1\nwith (alpha, beta): pass\nwith (alpha as beta, gamma): pass\nwith (alpha): pass\n"),
		("python", "x = 1\ndef alpha(*beta: *gamma, **delta: gamma): pass\n"),
		("python", "x = 1\nclass Alpha[*Beta](Gamma[*Beta]): pass\n"),
		("python", "x = 1\ntype Alpha[*Beta] = Gamma[*Beta]\n")
	):
		before: str = sexpression(original, source, grammar)
		after = sexpression(extended, source, grammar)
		count += 1
		if before != after or ERROR_NODE.search(after):
			failures += 1
			print("FAIL existing contextual reading:", grammar, source.strip(), "\nbefore:", before, "\nafter:", after)
	# Go の一括宣言は，閉括弧の前だけセミコロンを省ける
	for declaration in "const (alpha=1", "const (alpha=iota;beta", "var (alpha=1", "var (alpha=1;beta=2":
		for opening, closing in ("package p\n", "\n"), ("package p\nfunc Alpha() { ", "; }\n"):
			before = sexpression(original, opening + declaration + ";)" + closing, "go")
			after = sexpression(extended, opening + declaration + ")" + closing, "go")
			count += 1
			if before != after or ERROR_NODE.search(after):
				failures += 1
				print("FAIL Go final separator omission:", declaration, "\nbefore:", before, "\nafter:", after)
	for declaration in "const (alpha=1 beta=2)", "var (alpha=1 beta=2)":
		after = sexpression(extended, "package p\n" + declaration + "\n", "go")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL Go non-final separator missing:", declaration, after)
	# 予約語表を失って，別行の `else` と予約語の束縛を識別子へ読み替えない
	for source in "package p\nfunc Alpha(flag bool) { if flag {}\nelse {} }\n", "package p\nvar else=1\n", "package p\nvar if=1\n":
		after = sexpression(extended, source, "go")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL Go reserved keyword became an identifier:", source, after)
	for source in "package p\nvar elsewhere=1\n", "package p\nvar Else=1\n":
		before = sexpression(original, source, "go")
		after = sexpression(extended, source, "go")
		count += 1
		if before != after or ERROR_NODE.search(after):
			failures += 1
			print("FAIL Go ordinary identifier rejected:", source, before, after)
	# Go の `new`，`make` の先頭の実引数は，型の他に式と可変長の実引数も読む
	allocation: str = "package p\nvar alpha = {}\n"
	for source, arguments in (
		("new(1)", "(int_literal)"),
		("new(1,)", "(int_literal)"),
		("new(true)", "(true)"),
		("new(-1)", "(unary_expression operand: (int_literal))"),
		("new(*beta + 1)", "(binary_expression left: (unary_expression operand: (identifier)) right: (int_literal))"),
		("new(int32(0))", "(call_expression function: (identifier) arguments: (argument_list (int_literal)))"),
		(
			"new(beta.Alpha(1))",
			"(call_expression function: (selector_expression operand: (identifier) field: (field_identifier)) " +
			"arguments: (argument_list (int_literal)))"
		),
		("new([]byte(beta))", "(type_conversion_expression type: (slice_type element: (type_identifier)) operand: (identifier))"),
		(
			"new([]int{1, 2})",
			"(composite_literal type: (slice_type element: (type_identifier)) " +
			"body: (literal_value (literal_element (int_literal)) (literal_element (int_literal))))"
		),
		("new(func() {})", "(func_literal parameters: (parameter_list) body: (block))"),
		("make(beta...)", "(variadic_argument (identifier))"),
		("make([]int, beta...)", "(slice_type element: (type_identifier)) (variadic_argument (identifier))")
	):
		expected = (
			"(source_file (package_clause (package_identifier)) (var_declaration (var_spec name: (identifier) value: " +
			f"(expression_list (call_expression function: (identifier) arguments: (argument_list {arguments}))))))"
		)
		after = sexpression(extended, allocation.replace("{}", source), "go")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Go allocation argument:", source, "\nexpected:", expected, "\nafter:", after)
	# 型とも式とも読める名前は元の文法と同じく型と読み，並びの区切のエラーは入力のエラーの儘とする
	for source in (
		"new(Box)",
		"new(beta.Box)",
		"new((Box))",
		"new(*Box)",
		"new(Box[int])",
		"new(beta.Box[int])",
		"new([]int)",
		"new(func() int)",
		"new(struct{ alpha int })",
		"make(chan int)",
		"make(map[string]int)",
		"make([]int, 1, 2)"
	):
		before = sexpression(original, allocation.replace("{}", source), "go")
		after = sexpression(extended, allocation.replace("{}", source), "go")
		count += 1
		if before != after or ERROR_NODE.search(after):
			failures += 1
			print("FAIL Go allocation type changed:", source, "\nbefore:", before, "\nafter:", after)
	for source in "new(1 2)", "new(, 1)", "new(1,,)", "new([]int 1)":
		after = sexpression(extended, allocation.replace("{}", source), "go")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL Go allocation argument separator:", source, after)
	# Java の予約語と，名前の無い変数の位置以外の `_` を，識別子へ読み替えない
	for source in (
		"class Box {\n\ttry { g(); } catch(Exception e) { h(); }\n\tint count;\n}\n",
		"class Box { int try; }\n",
		"class Box { void alpha() { int catch = 1; } }\n",
		"class _ {}\n",
		"class Box { void _() {} }\n",
		"class Box { void alpha() { _ = 1; } }\n",
		"class Box { _ alpha; }\n",
		"class Box { int _; }\n",
		"interface Box { int _ = 1; }\n",
		"class Box { void alpha(int _) {} }\n",
		"class Box { Box(int _) {} }\n",
		"class Box { void alpha(int... _) {} }\n",
		"record Box(int _) {}\n",
		"class Box { Object alpha = (int... _) -> 1; }\n"
	):
		after = sexpression(extended, source, "java")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL Java reserved keyword became an identifier:", source, after)
	# 文脈依存の語と，名前の無い変数の `_` (JLS 6.1) は，元の木を保つ
	for source in (
		"class Box { int record; int yield; String module, open, with, sealed, permits, when, to, uses, exports, opens, provides; }\n",
		"class Box { int _count, constant, gotoAlpha; void alpha() { var count = 1; int _ = 1; yield(); } }\n",
		"class Box { void alpha() { try { alpha(); } catch(Exception _) {} for(int _ : counts) {} try(Box _ = open()) {} } }\n",
		"class Box { Object alpha = _ -> 1, beta = (_, count) -> count, gamma = (int _) -> 1; }\n",
		"class Box { void alpha(Object o) { if(o instanceof Box _) {} switch(o) { case Box(int _, _) -> {} case Integer _ -> {} default -> {} } } }\n",
		"record Box(int count) {}\n",
		"sealed interface Box permits Alpha {}\n"
	):
		before = sexpression(original, source, "java")
		after = sexpression(extended, source, "java")
		count += 1
		if before != after or ERROR_NODE.search(after):
			failures += 1
			print("FAIL Java contextual keyword changed:", source, "\nbefore:", before, "\nafter:", after)
	# モジュールのインポート (JLS 7.5.5) と，名前が `module` で始まるパッケージのインポートを区別する
	module_path: str = "(scoped_identifier scope: (identifier) name: (identifier))"
	for source, expected in (
		("import module alpha.beta;\n", f"(program (import_declaration {module_path}))"),
		("import module alpha;\n", "(program (import_declaration (identifier)))"),
		("import module module.alpha;\n", f"(program (import_declaration {module_path}))"),
		("import module.alpha;\n", f"(program (import_declaration {module_path}))"),
		("import module.*;\n", "(program (import_declaration (identifier) (asterisk)))"),
		("import static module.alpha;\n", f"(program (import_declaration {module_path}))")
	):
		after = sexpression(extended, source, "java")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Java module import:", source, "\nexpected:", expected, "\nafter:", after)
	# `case` のパターンの並びと `null, default` (JLS 14.11.1)，型のパターンの修飾子 (JLS 14.30.1)
	named: str = "(type_pattern (type_identifier) (identifier))"
	for label, expected in (
		("Alpha _, Beta _", f"(pattern {named}) (pattern {named})"),
		("Alpha _, Beta _, Box _", f"(pattern {named}) (pattern {named}) (pattern {named})"),
		(
			"Alpha _, Beta _ when flag > 1",
			f"(pattern {named}) (pattern {named}) (guard (binary_expression left: (identifier) right: (decimal_integer_literal)))"
		),
		(
			"Alpha(_), Beta(int _)",
			"(pattern (record_pattern (identifier) (record_pattern_body (record_pattern_component (underscore_pattern))))) " +
			"(pattern (record_pattern (identifier) (record_pattern_body (record_pattern_component (integral_type) (identifier)))))"
		),
		("null, default", "(null_literal)"),
		("final Alpha value", "(pattern (type_pattern (modifiers) (type_identifier) (identifier)))"),
		(
			"@Beta Alpha value",
			"(pattern (type_pattern (modifiers (marker_annotation name: (identifier))) (type_identifier) (identifier)))"
		)
	):
		expected = (
			"(program (switch_expression condition: (parenthesized_expression (identifier)) " +
			f"body: (switch_block (switch_rule (switch_label {expected}) (block)))))"
		)
		after = sexpression(extended, f"switch(o) {{ case {label} -> {{}} }}\n", "java")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Java case label:", label, "\nexpected:", expected, "\nafter:", after)
	after = sexpression(extended, "o = p instanceof @Beta final Alpha value;\n", "java")
	expected = (
		"(program (expression_statement (assignment_expression left: (identifier) right: (instanceof_expression " +
		"left: (identifier) (marker_annotation name: (identifier)) right: (type_identifier) name: (identifier)))))"
	)
	count += 1
	if after != expected:
		failures += 1
		print("FAIL Java instanceof modifiers:", "\nexpected:", expected, "\nafter:", after)
	# テキストブロックの本文の `//`・`/*` は，本文の先頭と行の先頭に在り，閉じが同じ行に続いてもコメントを始めない
	for text in "// count", "/* count", "count\n// item", "/* count */ // item":
		before = sexpression(extended, f"String alpha = \"\"\"\n{re.sub('[/*]', '+', text)}\"\"\";\n", "java")
		after = sexpression(extended, f"String alpha = \"\"\"\n{text}\"\"\";\n", "java")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Java comment marks in text block:", repr(text), "\nbefore:", before, "\nafter:", after)
	# JLS が受理しないモジュールのインポートと `case` の並びは，入力のエラーの儘とする
	for source in (
		"import module alpha.*;\n",
		"import static module alpha;\n",
		"import modules alpha;\n",
		"switch(o) { case 1, default -> {} }\n",
		"switch(o) { case null, default, 1 -> {} }\n",
		"switch(o) { case Alpha _, -> {} }\n",
		"switch(o) { case Alpha _, 1 -> {} }\n"
	):
		after = sexpression(extended, source, "java")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL Java invalid import or label accepted:", source, after)
	# 末尾以外の区切の欠落を，末尾の文の拡張で受理しない
	after = sexpression(extended, ".alpha { @include alpha @include beta; }\n", "scss")
	count += 1
	if not ERROR_NODE.search(after):
		failures += 1
		print("FAIL SCSS non-final separator missing:", after)
	# 中身を文字として読む要素の中で元の文法がタグ・コメントと読む `<` 以降は，自分の適切な終了タグの前迄の本文（HTML の構文解析の RAWTEXT，RCDATA）
	nested: str = "(element (start_tag (tag_name)) (text) (text) (end_tag (tag_name)))"
	for source, expected in (
		("<xmp>a</Box  >b</xmp>\n", f"(document {nested})"),
		("<div><xmp>a</div  >b</xmp></div>\n", f"(document (element (start_tag (tag_name)) {nested} (end_tag (tag_name))))"),
		("<div><xmp>a<b>x</xmp></div>\n", f"(document (element (start_tag (tag_name)) {nested} (end_tag (tag_name))))"),
		("<div><xmp>a</xmpx  >b</xmp></div>\n", f"(document (element (start_tag (tag_name)) {nested} (end_tag (tag_name))))"),
		("<title>a<!-- c -->b</title>\n", f"(document {nested})"),
		("<script>a</scripts  ><</script>\n", "(document (script_element (start_tag (tag_name)) (raw_text) (end_tag (tag_name))))"),
		("<style>a</style-b  >b</style>\n", "(document (style_element (start_tag (tag_name)) (raw_text) (end_tag (tag_name))))"),
		("<my-要素.b_c>a</my-要素.b_c>\n", "(document (element (start_tag (tag_name)) (text) (end_tag (tag_name))))"),
		("<textarea><p>x</p></textarea>\n", "(document (element (start_tag (tag_name)) (text) (end_tag (tag_name))))"),
		(
			"<math><mi><title>a<b>c</b></title></mi></math>\n",
			f"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) {nested} (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<svg><foreignObject><textarea><b>x</b></textarea></foreignObject></svg>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text) " +
			"(end_tag (tag_name))) (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<math><annotation-xml encoding=\"text/html\"><textarea><b>x</b></textarea></annotation-xml></math>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name) (attribute (attribute_name) " +
			"(quoted_attribute_value (attribute_value)))) (element (start_tag (tag_name)) (text) (end_tag (tag_name))) " +
			"(end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<math><annotation-xml encoding=\"TEXT/HTML\"><textarea><b>x</b></textarea></annotation-xml></math>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name) (attribute (attribute_name) " +
			"(quoted_attribute_value (attribute_value)))) (element (start_tag (tag_name)) (text) (end_tag (tag_name))) " +
			"(end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<svg><p><xmp>a</Box  >b</xmp></p></svg>\n",
			f"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) {nested} (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<svg><font color=\"red\"><xmp>a</Box  >b</xmp></font></svg>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name) (attribute (attribute_name) " +
			f"(quoted_attribute_value (attribute_value)))) {nested} (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<svg><p></p><xmp>a</Box  >b</xmp></svg>\n",
			f"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) (end_tag (tag_name))) {nested} (end_tag (tag_name))))"
		),
		(
			"<svg></p><xmp>a</Box  >b</xmp></svg>\n",
			f"(document (element (start_tag (tag_name)) (erroneous_end_tag (erroneous_end_tag_name)) {nested} (end_tag (tag_name))))"
		),
		(
			"<math><annotation-xml encoding=\"text&#47;html\"><textarea>a<b  >x</b  ></textarea></annotation-xml></math>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name) (attribute (attribute_name) " +
			f"(quoted_attribute_value (attribute_value)))) {nested} (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<math><annotation-xml><svg><title><textarea>a<b>c</b></textarea></title></svg></annotation-xml></math>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) " +
			f"(element (start_tag (tag_name)) {nested} (end_tag (tag_name))) (end_tag (tag_name))) (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<div><textarea/>a<b  >x</b  ></textarea></div>\n",
			f"(document (element (start_tag (tag_name)) {nested} (end_tag (tag_name))))"
		),
		("<div><xmp/>a</Box  >b</xmp></div>\n", f"(document (element (start_tag (tag_name)) {nested} (end_tag (tag_name))))"),
		("<textarea />a<b  >x</b  ></textarea>\n", f"(document {nested})"),
		(
			"<math><mi></foo><textarea>a<u2  >x</u2  ></textarea></mi></math>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) (erroneous_end_tag (erroneous_end_tag_name)) " +
			f"{nested} (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<svg><g><foreignObject><div></g><textarea>a<u2  >x</u2  ></textarea></div></foreignObject></g></svg>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) " +
			f"(element (start_tag (tag_name)) (erroneous_end_tag (erroneous_end_tag_name)) {nested} (end_tag (tag_name))) " +
			"(end_tag (tag_name))) (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<div><my-el><svg></foo><xmp>a<u2  >x</u2  ></xmp></svg></my-el></div>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) " +
			"(erroneous_end_tag (erroneous_end_tag_name)) (element (start_tag (tag_name)) (text) (element (start_tag (tag_name)) " +
			"(text) (end_tag (tag_name))) (end_tag (tag_name))) (end_tag (tag_name))) (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<math><annotation-xml encoding=\"text&#" + "0" * 300 +
			"47;html\"><textarea>a<u2  >x</u2  ></textarea></annotation-xml></math>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name) (attribute (attribute_name) " +
			f"(quoted_attribute_value (attribute_value)))) {nested} (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<frameset><svg><noframes>a<u2  >x</u2  ></noframes></svg></frameset>\n",
			f"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) {nested} (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<frameset></frameset><svg><noframes>a<u2  >x</u2  ></noframes></svg>\n",
			f"(document (element (start_tag (tag_name)) (end_tag (tag_name))) (element (start_tag (tag_name)) {nested} (end_tag (tag_name))))"
		),
		(
			"<div><frameset><svg><noframes>a<u2  >x</u2  ></noframes></svg></frameset></div>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) " +
			f"{nested} (end_tag (tag_name))) (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<input type=\"hid&#100;en\"><frameset><svg><noframes>a<u2  >x</u2  ></noframes></svg></frameset>\n",
			"(document (element (start_tag (tag_name) (attribute (attribute_name) (quoted_attribute_value (attribute_value))))) " +
			f"(element (start_tag (tag_name)) (element (start_tag (tag_name)) {nested} (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<template><br></template><frameset><svg><noframes>a<u2  >x</u2  ></noframes></svg></frameset>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name))) (end_tag (tag_name))) " +
			f"(element (start_tag (tag_name)) (element (start_tag (tag_name)) {nested} (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<template></template><div></div><frameset><svg><noframes>a<u2  >x</u2  ></noframes></svg></frameset>\n",
			"(document (element (start_tag (tag_name)) (end_tag (tag_name))) (element (start_tag (tag_name)) (end_tag (tag_name))) " +
			f"(element (start_tag (tag_name)) (element (start_tag (tag_name)) {nested} (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<svg><template><div><frameset><svg><noframes>a<u2  >x</u2  ></noframes></svg></frameset></div></template></svg>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) " +
			f"(element (start_tag (tag_name)) (element (start_tag (tag_name)) {nested} (end_tag (tag_name))) (end_tag (tag_name))) " +
			"(end_tag (tag_name))) (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<html><head><template></head><div></div></template><frameset><svg><noframes>a<u2  >x</u2  ></noframes></svg></frameset></html>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) " +
			"(erroneous_end_tag (erroneous_end_tag_name)) (element (start_tag (tag_name)) (end_tag (tag_name))) (end_tag (tag_name))) " +
			f"(element (start_tag (tag_name)) (element (start_tag (tag_name)) {nested} (end_tag (tag_name))) (end_tag (tag_name)))) " +
			"(end_tag (tag_name))))"
		),
		(
			"<html><template></html><img></template><frameset><svg><noframes>a<u2  >x</u2  ></noframes></svg></frameset>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) (erroneous_end_tag (erroneous_end_tag_name)) " +
			"(element (start_tag (tag_name))) (end_tag (tag_name))) " +
			f"(element (start_tag (tag_name)) (element (start_tag (tag_name)) {nested} (end_tag (tag_name))) (end_tag (tag_name)))))"
		),
		(
			"<math><mi><frameset></frameset></mi><noframes>a<u2  >x</u2  ></noframes></math>\n",
			"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (end_tag (tag_name))) " +
			f"(end_tag (tag_name))) {nested} (end_tag (tag_name))))"
		)
	):
		after = sexpression(extended, source, "html")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL HTML text content:", source.strip(), "\nexpected:", expected, "\nafter:", after)
	# 非空要素の斜線と EOF の閉じは，HTML の開始タグ・本文・暗黙の終端として読む
	for source, expected in (
		(
			"<script src=\"a\"/>\n",
			"(document (script_element (start_tag (tag_name) (attribute (attribute_name) (quoted_attribute_value (attribute_value)))) (raw_text)))"
		),
		("<style/>\n", "(document (style_element (start_tag (tag_name)) (raw_text)))"),
		("<div><script/></div>\n", "(document (element (start_tag (tag_name)) (script_element (start_tag (tag_name)) (raw_text))))"),
		(
			"<head><script src=\"a\"/></head>\n",
			"(document (element (start_tag (tag_name)) (script_element (start_tag (tag_name) (attribute (attribute_name) (quoted_attribute_value (attribute_value)))) (raw_text))))"
		),
		(
			"<p>a</p><script/>\n",
			"(document (element (start_tag (tag_name)) (text) (end_tag (tag_name))) (script_element (start_tag (tag_name)) (raw_text)))"
		),
		(
			"<p>a</p>\n<script/>let a = 1;\n",
			"(document (element (start_tag (tag_name)) (text) (end_tag (tag_name))) (script_element (start_tag (tag_name)) (raw_text)))"
		),
		(
			"<p>a</p>\n<script>\n<p>x</p>\n",
			"(document (element (start_tag (tag_name)) (text) (end_tag (tag_name))) (script_element (start_tag (tag_name)) (raw_text)))"
		),
		(
			"<p>a</p>\n<script src=\"a.js\"/>\n<p>x</p>\n",
			"(document (element (start_tag (tag_name)) (text) (end_tag (tag_name))) (script_element (start_tag (tag_name) (attribute (attribute_name) (quoted_attribute_value (attribute_value)))) (raw_text)))"
		),
		(
			"<p>a</p>\n<style>p{color:red}\n",
			"(document (element (start_tag (tag_name)) (text) (end_tag (tag_name))) (style_element (start_tag (tag_name)) (raw_text)))"
		)
	):
		after = sexpression(extended, source, "html")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL HTML implicit raw end:", source, "\nexpected:", expected, "\nafter:", after)
	# 開始タグを省いた `head`・`body`・`html` の終了タグ（HTML の Optional tags）は文書の最上位に置き，其の前の空要素と終了タグを省ける要素を閉じる
	stray: str = "(erroneous_end_tag (erroneous_end_tag_name))"
	closed: str = "(element (start_tag (tag_name)) (text) (end_tag (tag_name)))"
	opened: str = "(element (start_tag (tag_name)) (text))"
	void: str = "(element (start_tag (tag_name)))"
	for source, expected in (
		("<div>a</div>\n</body>\n</html>\n", f"(document {closed} {stray} {stray})"),
		("<div>a</div></BODY></HTML>\n", f"(document {closed} {stray} {stray})"),
		("<div>a</div>\n</html>\n", f"(document {closed} {stray})"),
		("<div>a</div>\n</body>\n", f"(document {closed} {stray})"),
		("</body></html>\n", f"(document {stray} {stray})"),
		("a</body></html>\n", f"(document (text) {stray} {stray})"),
		("<!-- a -->\n</body>\n<!-- b -->\n</html>\n<!-- c -->\n", f"(document (comment) {stray} (comment) {stray} (comment))"),
		("<script>a</script></body>\n", f"(document (script_element (start_tag (tag_name)) (raw_text) (end_tag (tag_name))) {stray})"),
		("<body>a</body></html>\n", f"(document {closed} {stray})"),
		("<title>a</title></head><body>b</body></html>\n", f"(document {closed} {stray} {closed} {stray})"),
		("<title>a</title></head><p>b</p></body></html>\n", f"(document {closed} {stray} {closed} {stray} {stray})"),
		("<title>a</title></head></body>\n", f"(document {closed} {stray} {stray})"),
		("<meta></head><p>a</p></html>\n", f"(document {void} {stray} {closed} {stray})"),
		(
			"<html><meta></head><body>a</body></html>\n",
			f"(document (element (start_tag (tag_name)) {void} {stray} {closed} (end_tag (tag_name))))"
		),
		("<html><p>a</body></html>\n", f"(document (element (start_tag (tag_name)) {opened} {stray} (end_tag (tag_name))))"),
		("<br></body></html>\n", f"(document {void} {stray} {stray})"),
		("<p>a<br></body>\n", f"(document (element (start_tag (tag_name)) (text) {void}) {stray})"),
		("<optgroup><option>a</body>\n", f"(document (element (start_tag (tag_name)) {opened}) {stray})"),
		("<body><p>a</html>\n", f"(document (element (start_tag (tag_name)) {opened}) {stray})"),
		("<head><title>a</title></body></html>\n", f"(document (element (start_tag (tag_name)) {closed}) {stray} {stray})"),
		*(
			(f"<{name}>a</{end}>\n", f"(document {opened} {stray})") for name in
			("dd", "dt", "li", "optgroup", "option", "p", "rb", "rp", "rt", "rtc") for end in ("body", "html")
		),
		# 終了タグを省けない要素・`template`・外来内容の要素の中の終了タグは，其の要素を閉じない
		*(
			(f"<{name}>a</body></{name}>\n", f"(document (element (start_tag (tag_name)) (text) {stray} (end_tag (tag_name))))") for name in
			("div", "a", "ul", "template", "svg")
		),
		(
			"<div><p>a</body></p></div>\n",
			f"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text) {stray} (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<svg><p></body></p></svg>\n",
			f"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) {stray} (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		("<p>a</head></p>\n", f"(document (element (start_tag (tag_name)) (text) {stray} (end_tag (tag_name))))"),
		("<br></head>\n", f"(document (element (start_tag (tag_name)) {stray}))"),
		("<br></section>\n", f"(document (element (start_tag (tag_name)) {stray}))")
	):
		after = sexpression(extended, source, "html")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL HTML omitted start tag:", source, "\nexpected:", expected, "\nafter:", after)
	# 終了タグを省いた要素は，HTML の Optional tags の組の開始タグと，親を閉じる開始タグの前で閉じる
	ended: str = "(end_tag (tag_name))"
	row: str = f"(element (start_tag (tag_name)) {opened})"
	for source, expected in (
		("<select><option>a<option>b</select>\n", f"(document (element (start_tag (tag_name)) {opened} {opened} {ended}))"),
		(
			"<select><optgroup><option>a<optgroup><option>b<hr><option>c</select>\n",
			f"(document (element (start_tag (tag_name)) {row} {row} {void} {opened} {ended}))"
		),
		(
			"<table><thead><tr><th>a<tbody><tr><td>b<tr><td>c<tbody><tr><td>d<tfoot><tr><td>e</table>\n",
			f"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) {row}) (element (start_tag (tag_name)) {row} {row})"
			f" (element (start_tag (tag_name)) {row}) (element (start_tag (tag_name)) {row}) {ended}))"
		),
		("<ul><li><p>a<li>b</ul>\n", f"(document (element (start_tag (tag_name)) {row} {opened} {ended}))"),
		("<dl><dt>a<dd><p>b<dt>c</dl>\n", f"(document (element (start_tag (tag_name)) {opened} {row} {opened} {ended}))"),
		(
			"<table><tr><td><p>a<td>b</table>\n",
			f"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) {row} {opened}) {ended}))"
		),
		# `select` の外でも，直前に開いた `option` は次の `option` の前で閉じる
		("<datalist><option>a<option>b</datalist>\n", f"(document (element (start_tag (tag_name)) {opened} {opened} {ended}))"),
		# 終了タグを省けない要素と外来内容の要素を越えて閉じない
		(
			"<table><tr><td><table><tbody></tbody></table></table>\n",
			f"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name))"
			f" (element (start_tag (tag_name)) (element (start_tag (tag_name)) {ended}) {ended}))) {ended}))"
		),
		(
			"<ul><li><a><p>b<li>c</a></ul>\n",
			f"(document (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (element (start_tag (tag_name)) (text) {opened}) {ended})) {ended}))"
		)
	):
		after = sexpression(extended, source, "html")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL HTML omitted end tag:", source, "\nexpected:", expected, "\nafter:", after)
	# 順の違う終了タグ，`</body>` の後の内容，`body` が始まった後の `</head>` と，其の他の要素の対の無い終了タグは，入力のエラーの儘とする
	for source in (
		"<div>a</div></html></body>\n",
		"<div>a</div></body></body>\n",
		"<div>a</div></html></html>\n",
		"<div>a</div></body><p>b</p>\n",
		"<title>a</title></head></head>\n",
		"<div>a</div></head>\n",
		"<div>a</div></section></body></html>\n",
		"<div>a</div></bodyx>\n",
		"<div>a</div></ body>\n"
	):
		after = sexpression(extended, source, "html")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL HTML invalid end tag accepted:", source, after)
	# XML の契約と外来内容の `script`，`style` の自己終了は要素を閉じ，対の開始タグの生の本文は元の文法の儘読む
	self_closed: str = "(element (self_closing_tag (tag_name)))"
	for source, expected in (
		("<svg><script/></svg>\n", f"(document (element (start_tag (tag_name)) {self_closed} (end_tag (tag_name))))"),
		("<svg><style/></svg>\n", f"(document (element (start_tag (tag_name)) {self_closed} (end_tag (tag_name))))"),
		("<math><script/></math>\n", f"(document (element (start_tag (tag_name)) {self_closed} (end_tag (tag_name))))"),
		("<math><style/></math>\n", f"(document (element (start_tag (tag_name)) {self_closed} (end_tag (tag_name))))"),
		(
			"<svg><script>a</script></svg>\n",
			"(document (element (start_tag (tag_name)) (script_element (start_tag (tag_name)) (raw_text) (end_tag (tag_name))) (end_tag (tag_name))))"
		),
		(
			"<html xmlns=\"http://www.w3.org/1999/xhtml\"><head><script src=\"a.js\"/><style/><title>t</title></head></html>\n",
			"(document (element (start_tag (tag_name) (attribute (attribute_name) (quoted_attribute_value (attribute_value)))) " +
			"(element (start_tag (tag_name)) (element (self_closing_tag (tag_name) (attribute (attribute_name) " +
			f"(quoted_attribute_value (attribute_value))))) {self_closed} (element (start_tag (tag_name)) (text) (end_tag (tag_name))) " +
			"(end_tag (tag_name))) (end_tag (tag_name))))"
		)
	):
		after = sexpression(extended, source, "html")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL HTML raw self-closing:", source, "\nexpected:", expected, "\nafter:", after)
	# 大文字の `XMLNS` は XML の契約を作らず，非空要素の斜線は要素を閉じない
	for name in "XMLNS", "Xmlns", "xmlnS":
		source = f'<span {name}="http://www.w3.org/1999/xhtml"/><em>x</em>\n'
		expected = (
			"(document (element (start_tag (tag_name) (attribute (attribute_name) " +
			"(quoted_attribute_value (attribute_value)))) (element (start_tag (tag_name)) (text) (end_tag (tag_name)))))"
		)
		after = sexpression(extended, source, "html")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL HTML namespace attribute case:", name, "\nafter:", after)
	# XML 宣言の有無は名前空間の自己終了の木を変えない
	xml_source: str = "<html xmlns=\"http://www.w3.org/1999/xhtml\"><body><div/><p>x</p><span/>y</body></html>\n"
	xml_expected: str = (
		"(document (xml_declaration) (element (start_tag (tag_name) (attribute (attribute_name) " +
		"(quoted_attribute_value (attribute_value)))) (element (start_tag (tag_name)) " +
		"(element (self_closing_tag (tag_name))) (element (start_tag (tag_name)) (text) (end_tag (tag_name))) " +
		"(element (self_closing_tag (tag_name))) (text) (end_tag (tag_name))) (end_tag (tag_name))))"
	)
	after = sexpression(extended, "<?xml version=\"1.0\"?>" + xml_source, "html")
	count += 1
	if after != xml_expected:
		failures += 1
		print("FAIL HTML XML declaration reading:", after)
	# `<` の直後が ASCII の英字・`/`・`!`・`?` の何れでもなければ `<` は本文の字（HTML の構文解析の tag open state）
	for source, texts in (
		("<p>a < b and c > d</p>\n", 5),
		("<p>1 < 2, it's ok</p>\n", 3),
		("<p>I <3 you</p>\n", 3),
		("<p>a <- b</p>\n", 3),
		("<p>a <</p>\n", 2),
		("<p>a<=b<é</p>\n", 5),
		("<p>a <% b</p>\n", 3)
	):
		after = sexpression(extended, source, "html")
		count += 1
		if after != "(document (element (start_tag (tag_name))" + " (text)" * texts + " (end_tag (tag_name))))":
			failures += 1
			print("FAIL HTML less-than sign in text:", source.strip(), "\nafter:", after)
	# 本文のサーバー側のタグは中のコードに依らず前後の本文と１つの本文で，開始タグの中の物は１つのエラーと為り，何れも囲む要素・後の要素の読みを変えない
	for code in "n", "a < b", "a > 'b'", "-- it's --", "'</p><b>'", "\"<i title='\"":
		for source, expected in (
			(
				f"<b>k</b>a <%{code}%>\n<%{code}%> b<p>x</p>\n",
				"(document (element (start_tag (tag_name)) (text) (end_tag (tag_name))) (text) " +
				"(element (start_tag (tag_name)) (text) (end_tag (tag_name))))"
			),
			(
				f"<br><%{code}%><p>x</p>\n",
				"(document (element (start_tag (tag_name)) (text)) (element (start_tag (tag_name)) (text) (end_tag (tag_name))))"
			),
			(
				f"<input <%{code}%>><p>x</p>\n",
				"(document (element (start_tag (tag_name) (ERROR))) (element (start_tag (tag_name)) (text) (end_tag (tag_name))))"
			),
			(
				f"<b c=\"1\" <%{code}%>>x</b>\n",
				"(document (element (start_tag (tag_name) (attribute (attribute_name) (quoted_attribute_value (attribute_value))) (ERROR)) " +
				"(text) (end_tag (tag_name))))"
			)
		):
			after = sexpression(extended, source, "html")
			count += 1
			if after != expected:
				failures += 1
				print("FAIL HTML server tag:", source.strip(), "\nexpected:", expected, "\nafter:", after)
	# 引用符の無い属性値の中のサーバー側のタグの `>` は，開始タグを閉じない
	after = sexpression(extended, "<script src=<%= a > b %>/c.js></script><p>x</p>\n", "html")
	count += 1
	if not re.fullmatch(
		r"\(document \(script_element \(start_tag \(tag_name\) \(attribute \(attribute_name\)\) \(ERROR.*\)\) \(raw_text\) " +
		r"\(end_tag \(tag_name\)\)\) \(element \(start_tag \(tag_name\)\) \(text\) \(end_tag \(tag_name\)\)\)\)",
		after
	):
		failures += 1
		print("FAIL HTML server tag in unquoted attribute value:", after)
	# 属性値の中のサーバー側のタグは，囲む引用符・`>` を持っても値の一部
	for quote, code in itertools.product("'\"", ("n", "f(Qx  yQ)", "-- itQs --", "QaQ > QbQ", "Q>Q")):
		source = f"<a t={quote}u <%{code.replace('Q', quote)}%> v{quote} w={quote}x{quote}>k</a>\n"
		expected = (
			"(document (element (start_tag (tag_name)" + " (attribute (attribute_name) (quoted_attribute_value (attribute_value)))" * 2 +
			") (text) (end_tag (tag_name))))"
		)
		after = sexpression(extended, source, "html")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL HTML server tag in attribute value:", source.strip(), "\nafter:", after)
	# 名前を保つ深さの無関係な構文エラーと，実際に名前を失う深さを区別
	formatter: pathlib.Path = extended.with_name("shavefmt" + extended.suffix)
	limits: list[tuple[str, int, bool, str]] = [
		(
			tag,
			depth,
			depth == lost,
			f"<{tag}>" + f"<{child}>" * depth + leaf + f"</{child}>" * depth + f"</{tag}>\n<p>a  b</p></bogus>\n"
		) for tag, child, leaf, depths, lost in
		(("svg", "g", "<path/>", (100, 260, 300, 330), 340), ("math", "mrow", "<mi>x</mi>", (150, 160), 170)) for depth in
		depths + (lost,)
	]
	for (tag, depth, is_lost, source), (output, notices) in zip(limits, html_outputs(formatter, [limit[-1] for limit in limits])):
		after = sexpression(extended, source, "html")
		count += 1
		if (
			"Error: " in notices or ("[skip]" in notices) != is_lost or
			is_lost and ("parser could not read the source" not in notices or output != source) or
			not is_lost and ("parser recognition failed" not in notices or after != sexpression(original, source, "html"))
		):
			failures += 1
			print("FAIL HTML serialized name limit:", tag, depth, notices)
	# 名前を失う深さの前後を連続して流し，元の文法が読み違えない深さで見送らず，読み違える深さで原文の儘見送る事を検査する
	# 元の文法と浅いネストで同じ木の系統は，元の文法の木と名前を失った位置のノードを除いた拡張後の木の一致と，元の文法の木の層を畳んだ形が浅いネストと同じ事で読み違えの無さを判定する
	# 浅いネストで既に元の文法と読みの異なる拡張の系統は，拡張後の木の層を畳んだ形が自身の浅いネストと同じ事で読み違えの無さを判定する
	# 其の系統でも，元の文法がエラー無く読み，名前を失った位置のノードを除いた拡張後の木が元の文法の木と一致する深さは読み違えとしない
	tail: str = "\n<p   class = \"b\" >y</p>\n"
	families: list[tuple[str, str, str, str, str, range]] = [
		("<div><svg>", "g", "<p   class = \"a\" >x</p>", "</g>", "</svg></div>" + tail, range(240, 346)),
		("<div><math>", "mrow", "<p   class = \"a\" >x</p>", "</mrow>", "</math></div>" + tail, range(130, 176)),
		("<div><svg>", "g", "</p>x", "</g>", "</svg></div>" + tail, range(240, 346)),
		("<div><svg>", "g", "<font color=\"r\">x</font>", "</g>", "</svg></div>" + tail, range(240, 346)),
		("<div><svg>", "g", "<br>x", "</g>", "</svg></div>" + tail, range(240, 346)),
		("<div><svg>", "g", "<br><rect/>", "</g>", "</svg></div>" + tail, range(240, 346)),
		("<div><svg>", "g", "<p>x</p><rect/>", "</g>", "</svg></div>" + tail, range(240, 346)),
		("<svg>", "g", "<path/><rect/>", "</g>", "</svg>" + tail, range(240, 346)),
		("<svg>", "g", "<title/>", "</g>", "</svg>" + tail, range(240, 346)),
		("<svg>", "g", "<plaintext/>", "</g>", "</svg>" + tail, range(240, 346)),
		("<svg>", "g", "<script/>", "</g>", "</svg>" + tail, range(320, 346)),
		("<html xmlns=\"http://www.w3.org/1999/xhtml\">", "div", "<textarea/>", "</div>", "</html>" + tail, range(1000, 1031)),
		("<html xmlns=\"http://www.w3.org/1999/xhtml\">", "div", "<script/>", "</div>", "</html>\n", range(1000, 1031)),
		("<html xmlns=\"http://www.w3.org/1999/xhtml\"><svg>", "g", "", "</g>", "</svg></html>\n", range(320, 346)),
		("<svg><foreignObject>", "div", "<p>x</p>", "</div>", "</foreignObject></svg>\n", range(990, 1031)),
		("<math>", "mrow", "<mi>x</mi>", "</mrow>", "</math>\n", range(150, 176))
	]
	sweeps: list[tuple[str, str, str]] = []
	for opening, child, leaf, closing, rest, depths in families:
		shallow: str = opening + f"<{child}>" + leaf + closing + rest
		sweeps.extend(
			(f"{opening} {leaf} {depth}", opening + f"<{child}>" * depth + leaf + closing * depth + rest, shallow) for depth in depths
		)
	# 上流の文法が深くネストした例として置くファイル
	sweeps.extend(
		(path.name, text, text) for path in
		sorted((source_dir / "vendor/tree-sitter-html/examples").glob("deeply-nested*.html")) for text in [path.read_text()]
	)
	shallow_trees: dict[str, tuple[str, str]] = {}
	for (name, source, shallow), (output, notices) in zip(sweeps, html_outputs(formatter, [source for _, source, _ in sweeps])):
		if shallow not in shallow_trees:
			shallow_lost: str = sexpression(extended, shallow, "html")
			shallow_trees[shallow] = sexpression(original, shallow, "html"), re.sub(r" \(lost_tag_names\)", "", shallow_lost)
		shallow_before, shallow_after = shallow_trees[shallow]
		before = sexpression(original, source, "html")
		after = re.sub(r" \(lost_tag_names\)", "", sexpression(extended, source, "html"))
		if shallow_before == shallow_after:
			is_misread: bool = after != before or fold_element_layers(before) != fold_element_layers(shallow_before)
		else:
			is_misread = (
				fold_element_layers(after) != fold_element_layers(shallow_after) and
				(after != before or re.search(r"\(ERROR|\(erroneous_end_tag|MISSING", before) is not None)
			)
		count += 1
		if (
			"Error: " in notices or ("[skip]" in notices) != is_misread or
			is_misread and ("parser could not read the source" not in notices or output != source)
		):
			failures += 1
			print("FAIL HTML lost name skip:", name, is_misread, notices)
	# 名前空間・XML の契約・文脈を開く要素や名前の要る終了タグ・葉が，元の文法の名前を失う深さの前後に在る形を流す
	# 自己終了の葉は，其の要素自身が名前を失う深さを含める
	# 外側の `html` を閉じない形は，内側を全て終了タグで閉じ，元の文法もエラー無く読む
	# 元の文法がエラー無く読む入力は，名前を失った位置のノードを除いた拡張後の木が元の木と一致して整形するか，其のノードとエラーを持ち原文の儘保つ
	# 原文の儘保つ形は，全体の見送か，ネストの前の確定出来る構文単位だけを整形する部分整形とする（整形仕様 5.4）
	# 部分整形では，ネストの始まりから後が原文の儘残る事を確かめる
	# 元の文法がエラーを持つ入力も，マーカーの在る範囲では双方の木の一致又はマーカーとエラーを持つ保持を検査する
	# 第６回の検証で見付けた系統の深さは，元の文法の保存の規則（見出４バイト，既知の名前１バイト，独自の名前 2＋長さ，１０２４バイト）で葉の最も深い要素が名前を失う最小の深さから流す
	boundaries: list[tuple[str, str, str, str, str, range]] = [
		("<div>", "<a>", "<svg><path/><rect/>x", "</div>\n", "", range(1012, 1031)),
		("<div>", "<a>", "<a xmlns=\"http://www.w3.org/1999/xhtml\"><span/>x", "</div>\n", "", range(1015, 1031)),
		("<div>", "<a>", "<math><mi/><mo/>x", "</div>\n", "", range(1012, 1031)),
		("<template><div>", "<a>", "<svg><path/>x", "</div></template>\n", "", range(1011, 1031)),
		("<div><svg>", "<g>", "<b><svg><g><g><g><path/><rect/>x", "</div>\n", "", range(333, 346)),
		("<span><svg>", "<g>", "<br>x</g>", "</span>\n", "", range(330, 346)),
		("<div>", "<x-a>", "<svg><path/><rect/>x", "</div>\n", "", range(198, 211)),
		("<div>\n", "<a>", "<svg><style/><rect/>\n<p   class = \"a\" >  y  </p>\n", "</div>\n", "", range(1015, 1021)),
		("<div>\n", "<a>", "<svg><script/><rect/>\n<p   class = \"a\" >  y  </p>\n", "</div>\n", "", range(1015, 1021)),
		("<span>", "<div>", "<li>x<li>y</div>", "</span>\n", "", range(1015, 1021)),
		("<span>", "<div>", "<p>x<p>y</div>", "</span>\n", "", range(1015, 1021)),
		("<span>", "<div>", "<textarea>a<b</textarea>", "</span>\n", "", range(1015, 1021)),
		("<div>", "<a>", "<br/>x", "</div>\n", "", range(1015, 1021)),
		("<div>", "<a>", "<title/>x", "</div>\n", "", range(1018, 1023)),
		("<div>", "<a>", "<path/><rect/>x", "</div>\n", "", range(1007, 1016)),
		("<html>", "<a>", "<br/>x", "\n", "</a>", range(1015, 1021)),
		("<div>", "<a><b>", "x", "</div>\n", "", range(505, 515)),
		("<div>", "<svg><b>", "x", "</div>\n", "", range(300, 306)),
		*(
			("<div>", "<a>", f"<svg><foreignObject><foreignObject>{inner}q</foreignObject>", "</div>\n", "", range(987, 1005)) for inner in
			("<p/>", "<span/>")
		),
		*(("<div>", "<a>", f"<svg><desc><desc>{inner}q</desc>", "</div>\n", "", range(1005, 1013)) for inner in ("<p/>", "<span/>")),
		*(("<div>", "<a>", f"<math><mi><mi>{inner}q</mi>", "</div>\n", "", range(1009, 1015)) for inner in ("<p/>", "<span/>")),
		*(
			("<div>", "<a>", f"<math><mtext><mtext>{inner}q</mtext>", "</div>\n", "", range(start, 1012)) for inner, start in
			(("<p/>", 1003), ("<div/>", 1003), ("<x-y/>", 999))
		),
		*(
			(
				"<div>",
				"<a>",
				"<math>" + "<annotation-xml encoding=\"text/html\">" * 2 + f"{inner}q</annotation-xml>",
				"</div>\n",
				"",
				range(start, 1003)
			) for inner, start in (("<p/>", 985), ("<div/>", 985), ("<x-y/>", 981))
		),
		("<span>", "<x-a>", "<svg><foreignObject><foreignObject><p/>q</foreignObject>", "</span>\n", "", range(198, 206)),
		("<div>", "<a><b>", "<svg><foreignObject><foreignObject><p/>q</foreignObject>", "</div>\n", "", range(494, 500)),
		(
			"<svg><foreignObject>",
			"<div>",
			"<svg><foreignObject><foreignObject><p/>q</foreignObject>",
			"</foreignObject></svg>\n",
			"",
			range(972, 980)
		)
	]
	# 元の文法と同じく空要素の `/>` を自己終了と読む葉と，状態の記録が領域に収まらない深さの繰返は，元の文法がエラー無く読む入力で元の木と一致して整形し，見送らない
	# 元の文法が誤る深さは他の系統と同じく，名前を失った位置のノードとエラーを双方持つ時だけ原文の儘見送る
	kept_boundaries: list[tuple[str, str, str, str, str, range]] = [
		*(("<div>", "<a>", leaf, "</div>\n", "", range(1015, 1031)) for leaf in ("<br/>x", "<img/>x")),
		*(("<html>", "<a>", leaf, "\n", "</a>", range(1015, 1031)) for leaf in ("<br/>x", "<img/>x")),
		*(("<div>", "<svg><b>", leaf, "</div>\n", "", range(250, 261)) for leaf in ("x", "<br/>x")),
		("<div>", "<svg><b>", "x", "</div>\n", "", range(415, 420)),
		# 元の読みへ切り替えた後の `template` の中の `</html>`，`</head>` は元の文法と同じく祖先を閉じ，元の文法がエラー無く読む入力を見送らない
		*(
			("<div>", repeated, leaf, rest, "", depths) for repeated, leaf, depths in
			(("<a>", "", range(1019, 1022)), ("<svg><b>", "x", range(255, 258))) for rest in
			("</div><html><body><template>q<p>y</p></html>\n", "</div><html><head><template>q</head><body>z</body></html>\n")
		)
	]
	# 本文の単独の `&`，`<`，`>` と XML 宣言（元の文法に当てた既存のトークンの拡張）を，名前の喪失・状態の溢れで元の読みへ切り替わる深さと組む
	# 閉じる形と入力の終わりで閉じる形の何方も，元の読みへ切り替えた文書はトークンの拡張を当てた元の文法の木と一致して整形するか，マーカーとエラーを持ち原文の儘見送る
	boundaries.extend(
		(prefix + opening, repeated, leaf, rest if is_closed else "", "", depths) for prefix in
		("a & b > c < 1 ", "<?xml version=\"1.0\"?>\n") for opening, repeated, rest, depths in (
			("<div>", "<a>", "</div>\n", range(1019, 1022)),
			("<div>", "<svg><b>", "</div>\n", range(255, 258)),
			("<p>", "<math><mi>", "</p>\n", range(204, 207)),
			("<span>", "<x-ab>", "</span>\n", range(170, 173))
		) for leaf in ("<p/>q", "<x-y/>q", "a & b", "<title><b>t</b></title>") for is_closed in (True, False)
	)
	# 元の読みへ切り替わった後の入力の終わりは，元の文法（既存のトークンの拡張を当てた物）のエラーを含む木と一致し，黙って異なる木を整形しない
	# 境界の系統と同じ原文は，境界の系統の１度の解析・整形で入力の終わりの条件も確かめる
	eof_cases: dict[str, tuple[str, str, str, str, int]] = {
		prefix + opening + repeated * depth + leaf: (prefix, opening, repeated, leaf, depth) for prefix in
		("", "<!DOCTYPE html>\n", "a & b > c < 1 ", "<?xml version=\"1.0\"?>\n") for opening, repeated, leaf, depths in (
			("<div>", "<a>", "<p/>q", (1019, 1020, 1100)),
			("<div>", "<svg><b>", "<p/>q", (255, 256, 300)),
			("<svg><foreignObject>", "<div>", "<svg><foreignObject><foreignObject><p/>q</foreignObject></foreignObject></svg>", (972, 973)),
			("", "<a>", "<svg><foreignObject><foreignObject>x</foreignObject>", (991, 992))
		) for depth in depths
	}
	# 元の読みの木は，元の文法に既存のトークンの拡張を当てた文法の木とし，範囲を含む全ノードで比べる
	for opening, repeated, leaf, rest, closing, depths, is_kept in [
		*((*boundary, False) for boundary in boundaries),
		*((*boundary, True) for boundary in kept_boundaries)
	]:
		nests: list[str] = [opening + repeated * depth + leaf + closing * depth + rest for depth in depths]
		for depth, source, (output, notices) in zip(depths, nests, html_outputs(formatter, nests)):
			before_nodes: list[list] = html_lexical_reading(original, source)
			after_nodes: list[list] = [json.loads(line) for line in sexpression(extended, source, "html", True).splitlines()]
			has_lost_marker: bool = any(node[2] == "lost_tag_names" for node in after_nodes)
			has_lost_error: bool = has_lost_marker and any(node[2] in HTML_ERROR_KINDS for node in after_nodes)
			is_kept_raw: bool = (
				"parser could not read the source" in notices and output == source if
				"[skip]" in notices else
				"formatting is partial" in notices and output.rstrip("\n").endswith(source[source.index(repeated):].rstrip("\n"))
			)
			is_correct: bool = not any(node[2] in HTML_ERROR_KINDS for node in before_nodes)
			is_matched: bool = [node for node in after_nodes if node[2] != "lost_tag_names"] == before_nodes
			is_eof: bool = eof_cases.pop(source, None) is not None
			count += 1
			if (
				"Error: " in notices or is_kept_raw != has_lost_error or
				(is_correct and is_kept or not has_lost_error and (is_correct or has_lost_marker)) and not is_matched or
				is_eof and not (has_lost_marker and is_matched)
			):
				failures += 1
				print("FAIL HTML lost name boundary:", opening, repeated, leaf, depth, has_lost_error, is_eof, notices)
	# 境界の系統に無い入力の終わりの原文
	for source, (prefix, opening, repeated, leaf, depth) in eof_cases.items():
		before_nodes = html_lexical_reading(original, source)
		after_nodes = [json.loads(line) for line in sexpression(extended, source, "html", True).splitlines()]
		count += 1
		if (
			not any(node[2] == "lost_tag_names" for node in after_nodes) or
			[node for node in after_nodes if node[2] != "lost_tag_names"] != before_nodes
		):
			failures += 1
			print("FAIL HTML original EOF reading:", prefix, opening, repeated, leaf, depth)
	# 状態の溢れで元の読みへ切り替わる形もマーカーを持ち，最上位の生の本文の開始タグの `/>` が元の文法と同じ位置でエラーに為る
	for repeated, depths in ("<svg><b>", (255, 256, 300)), ("<svg><foreignObject>", (64, 65, 100)), ("<math><mi>", (205, 206, 250)):
		for depth in depths:
			for sibling, tag, body in itertools.product(("", "\n<p>a</p>\n"), ("script", "style"), ("", "y", "<p>z</p>")):
				source = "<div>" + repeated * depth + "x</div>" + sibling + f"<{tag}/>" + body
				after_nodes = [json.loads(line) for line in sexpression(extended, source, "html", True).splitlines()]
				before_nodes = [json.loads(line) for line in sexpression(original, source, "html", True).splitlines()]
				slash: int = source.rindex("/>")
				count += 1
				if (
					not any(node[2] == "lost_tag_names" for node in after_nodes) or
					not any(node[2] == "ERROR" and node[3] <= slash < node[4] for node in after_nodes) or
					not any(node[2] == "ERROR" and node[3] <= slash < node[4] for node in before_nodes)
				):
					failures += 1
					print("FAIL HTML original raw delimiter:", repeated, depth, sibling, tag, body)
	# 元の文法が正しく読む本文・文字参照・空の中身，外来内容（HTML の統合点でない `annotation-xml`・外来内容を抜けない `font` の内側を含む）の中の同じ名前の要素，外来内容の規則で統合点を越えて閉じる終了タグ，採られない `frameset` と，其の他の要素の暗黙の閉じは，範囲を含めて元の木の儘
	for source in (
		"<html xmlns=\"http://www.w3.org/1999/xhtml\"><body><div/><p>x</p><span/>y</body></html>\n",
		"<div xmlns=\"http://www.w3.org/1999/xhtml\"/><p>x</p>\n",
		*(
			"<html xmlns=\"http://www.w3.org/1999/xhtml\">" + "<div>" * depth + "<span/><p>x</p>" + "</div>" * depth +
			"</html>\n" for depth in (510, 600, 1000)
		),
		"<div>" * 1018 + "<span xmlns=\"http://www.w3.org/1999/xhtml\"/>" + "</div>" * 1018 + "\n",
		*("<svg>" + "<g>" * depth + "<path/><rect/>" + "</g>" * depth + "</svg>\n" for depth in (255, 300, 337)),
		"<title>a &amp; b</title>\n",
		"<textarea>\n a \n</textarea>\n",
		"<iframe></iframe>\n",
		"<div><my-a><my-b>x</my-a></div>\n",
		"<ul><li>a<my-b>x</ul>\n",
		"<script>a<b</script><style>p{}</style>\n",
		"<svg><title>a<tspan class=\"x\">b</tspan>c</title></svg>\n",
		"<math><mtable><textarea><b>x</b></textarea></mtable></math>\n",
		"<math><annotation-xml><textarea><mrow>x</mrow></textarea></annotation-xml></math>\n",
		"<math><annotation-xml encoding=\"image/svg+xml\"><textarea><mi>x</mi></textarea></annotation-xml></math>\n",
		"<svg><font><xmp>a<b>x</b></xmp></font></svg>\n",
		"<svg><title>t</svg>\n",
		"<p><math><mi>x</math> y</p>\n",
		"<div><svg><foreignObject><div>x</div></svg></div>\n",
		"<math><mrow><mi>x</mrow></math>\n",
		"<svg><desc>d</desc><g><title>t</g></svg>\n",
		"<svg><g><title>x</g><rect  x=\"1\"  /></svg>\n",
		"<math><font data-color=\"r\"><mi></font><iframe>a<u2  >x</u2  ></iframe></math>\n",
		"<svg><foreignObject>a<br>b</foreignObject></svg>\n",
		"<svg><desc><g>x</desc></svg>\n",
		"<br><frameset><svg><noframes>a<u2  >x</u2  ></noframes></svg></frameset>\n",
		"<div></br></div><frameset><svg><noframes>a<u2  >x</u2  ></noframes></svg></frameset>\n",
		"<div><template></template></div><frameset><svg><noframes>a<u2  >x</u2  ></noframes></svg></frameset>\n",
		"<input type=\"text\"><frameset><svg><noframes>a<u2  >x</u2  ></noframes></svg></frameset>\n",
		"<template><svg><foreignObject></template><p>x</p>\n",
		"<template><math><mi></template><p  class=\"a\"  >x</p>\n",
		"<div><template><svg><foreignObject><span>a</span></template></div>\n"
	):
		before = sexpression(original, source, "html", True)
		after = sexpression(extended, source, "html", True)
		count += 1
		if before != after or ERROR_NODE.search(sexpression(extended, source, "html")):
			failures += 1
			print("FAIL HTML existing reading changed:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# 外来内容の要素の名前空間で決まる統合点の外（SVG の `mi`・MathML の `desc` 等，HTML でない長い `encoding`，`select` の中の `math`）と開始タグの中のエラーは，エラーを含めて元の木の儘
	# HTML の要素の文脈から名前の同じ統合点を閉じる終了タグ (`<math><mi><span></mi>`) も元の木の儘とする（HTML の構文解析は無視するが，直すと閉じない要素が残り元の文法が読めない入力が増える為）
	for source in (
		"<math><desc><textarea>a<mrow  >x</mrow  ></textarea></desc></math>\n",
		"<math><title><textarea>a<mrow  >x</mrow  ></textarea></title></math>\n",
		"<svg><mi><textarea>a<g  >x</g  ></textarea></mi></svg>\n",
		"<svg><mtext><textarea>a<g  >x</g  ></textarea></mtext></svg>\n",
		"<svg><annotation-xml encoding=\"text/html\"><textarea>a<g  >x</g  ></textarea></annotation-xml></svg>\n",
		"<math><annotation-xml encoding=\"x\" encoding=\"text/html\"><textarea>a<mrow  >x</mrow  ></textarea></annotation-xml></math>\n",
		"<math><mi><mglyph><textarea>a<mrow  >x</mrow  ></textarea></mglyph></mi></math>\n",
		"<math><svg><title><textarea>a<mrow  >x</mrow  ></textarea></title></svg></math>\n",
		"<svg><math><mi><textarea>a<mrow  >x</mrow  ></textarea></mi></math></svg>\n",
		"<math><mi><span></mi><textarea>a<u2  >x</u2  ></textarea></math>\n",
		"<math><annotation-xml encoding=\"" + "a" * 257 + "\"><textarea>a<u2  >x</u2  ></textarea></annotation-xml></math>\n",
		"<select><math><textarea>a<u2  >x</u2  ></textarea></math></select>\n"
	):
		before = sexpression(original, source, "html", True)
		after = sexpression(extended, source, "html", True)
		count += 1
		if before != after:
			failures += 1
			print("FAIL HTML foreign or error reading changed:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# 統合点と HTML の `template` の間に外来の `template` が在る `</template>` は，統合点で止まり，外来の `template` だけを閉じて後の内容を外来の要素と読む事をしない（木はエラーを持ってよいが，内容を文字として読む要素の中身は本文の儘）
	for source in (
		"<template><svg><template><foreignObject><div></template><textarea>a<u2  >x</u2  ></textarea></svg></template>\n",
		"<div><template><svg><template><foreignObject><span></template><textarea>a<u2  >x</u2  ></textarea></svg></template></div>\n",
		"<template><svg><template><foreignObject><p></template><noframes>a<u2  >x</u2  ></noframes></svg></template>\n",
		"<template><math><template><mi><b></template><textarea>a<u2  >x</u2  ></textarea></math></template>\n"
	):
		after = sexpression(extended, source, "html")
		count += 1
		if nested not in after:
			failures += 1
			print("FAIL HTML foreign template close rewrote text content:", source.strip(), "\nafter:", after)
	# コメント・改行・空白・名前の綴りだけが異なる入力は，コメントを除いて同じ木に為る
	comments: re.Pattern[str] = re.compile(r" \((?:block_comment|comment|line_comment|multiline_comment)\)")
	grammar: str
	variants: tuple[str, ...]
	for grammar, source, variants in (
		("swift", "let alpha = beta as? Int\n", ("let alpha = beta as?/* note */Int\n", "let alpha = beta as? /* note */ Int\n")),
		("swift", "let alpha = beta as! Int\n", ("let alpha = beta as!/* note */Int\n", "let alpha = beta as! /* note */ Int\n")),
		("swift", "let alpha: (Int).Type\n", ("let alpha: (Int)\n.Type\n", "let alpha: (Int) /* note */\n\t.Type\n")),
		(
			"swift",
			"if alpha { beta() } { gamma() }\n",
			("if alpha { beta() }\n/* note */ { gamma() }\n", "if alpha { beta() } /* note */\n/* next */ { gamma() }\n")
		),
		(
			"swift",
			"var alpha: Int { _read { func beta() { xxxxx(1) }; yield gamma } }\n",
			(
				"var alpha: Int { _read { func beta() { yield(1) }; yield gamma } }\n",
				"var alpha: Int { _read { func beta() { yield/* note */(1) }; yield gamma } }\n"
			)
		),
		("kotlin", "enum @Alpha class Beta\n", ("enum @Alpha\nclass Beta\n", "enum /* note */ @Alpha class Beta\n")),
		(
			"kotlin",
			"class Alpha { companion @Beta private object Gamma }\n",
			("class Alpha { companion @Beta\nprivate object Gamma }\n",)
		),
		("ruby", "alpha <<TEXT\n1\nTEXT\n", ("alpha\f<<TEXT\n1\nTEXT\n", "alpha\v<<TEXT\n1\nTEXT\n")),
		("ruby", f"alpha %({'x' * 600})\nbeta 1\n", (f"alpha %({'(' * 300}{')' * 300})\nbeta 1\n",)),
		("rust", "#!/usr/bin/env run\nfn alpha() {}\n", ("#!//usr/bin/env run\nfn alpha() {}\n",)),
		("rust", "#![alpha]\nfn beta() {}\n", ("#!// note\n[alpha]\nfn beta() {}\n", "#! /* note\nnext */ [alpha]\nfn beta() {}\n")),
		*(
			(grammar, first, rest) for grammar in ("typescript", "tsx") for first, rest in (
				("for(using of xs) {}\n", ("for(using of\nxs) {}\n", "for(using of/* note\n */xs) {}\n")),
				(
					"interface Alpha extends xxxxx.Beta {}\n",
					("interface Alpha extends infer.Beta {}\n", "interface Alpha extends keyof.Beta {}\n")
				),
				("type Alpha = (xxxxx: Beta) => xxxxx is Gamma;\n", ("type Alpha = (keyof: Beta) => keyof is Gamma;\n",)),
				(
					"type Alpha = { [Key in Beta]+? };\n",
					("type Alpha = { [Key in Beta]\n+? };\n", "type Alpha = { [Key in Beta]/* note\n */+? };\n")
				),
				("type Alpha = { [Key in Beta]-?: Gamma };\n", ("type Alpha = { [Key in Beta]\n-?: Gamma };\n",))
			)
		)
	):
		expected = sexpression(extended, source, grammar)
		if ERROR_NODE.search(expected):
			failures += 1
			print(f"FAIL {grammar} base reading:", repr(source), "\nafter:", expected)
		for variant in variants:
			after = comments.sub("", sexpression(extended, variant, grammar))
			count += 1
			if after != expected:
				failures += 1
				print(f"FAIL {grammar} variant reading:", repr(variant), "\nexpected:", expected, "\nafter:", after)
	# 独立した期待と既存の木を照合した件数の返戻
	return count, failures

def verify_scss_inputs(original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""CSS の値と SCSS の名前・文境界を確認し，既存の正常な木の変更を拒否する
	入力の総長 L・解析量 P・S 式の総長 S に対して O(L+P+S)
	引数：
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗した場合
	"""
	# 文法上の境界が異なる最小の入力を，言語処理系の値の規則から作る
	cases: tuple[str, ...] = (
		"@alpha beta @gamma;\n",
		"@alpha1 alpha 1.;\n",
		"@alpha beta @gamma {a{color:@delta;}}\n",
		"a{background:url(../alpha.svg) 0 -1px no-repeat;}\n",
		"a{background:url(?alpha=beta);mask:url(#alpha);}\n",
		"a{width:1px;;height:2px;}\n",
		"a{font-family:alpha,beta/* {value} */;width:1px;}\n",
		"a{content:\"{\";width:1px;}\n",
		"a{opacity:1.;}\n",
		"a{width:var(--alpha,{$beta});}\n",
		"[alpha=\"x\" i],[alpha=\"X\" s]{width:1px;}\n",
		"@container (width > 1px){a{width:1px;}}\n",
		"@media (1px < width < 3px){a{width:2px;}}\n",
		".#{$alpha}-2x{width:1px;}\n",
		"a{@include alpha}\n",
		"a{width:alpha-#{$alpha};height:2px;}\n",
		"a{width:alpha-#{$alpha}(1);}\n",
		"@alpha beta (&:is(.gamma *));\n",
		"@alpha beta (&:where(.gamma, .gamma *));\n",
		"@alpha beta (&::-webkit-gamma);\n"
	)
	count: int = 0
	failures: int = 0
	# 追加した構文は，文法から手で定めた最小の入力と，処理系が拒否する近い入力で検査する
	for source in (
		"a{*zoom:1;*width:2px}\n",
		"@apply inline-flex !overflow-hidden;\n",
		"@custom-media --a (width < 1px);\n",
		"@container (max-width: 820px){}\n",
		".a, .b, {}\n",
		"a{& > li > {b{color:red;}}}\n",
		".navbar-nav > {li{color:red;}}\n",
		"@media (screen and (a: b)){}\n",
		"a{@at-root .a #{&} b {color:red;}}\n",
		"@if $a == 0 {$a:0}\n",
		"$a:[1px 2px 3px 4px];\n",
		"$a:(#{$x}:1px,x:-$y,p:1px solid #fff);\n",
		"a{b:f($x:1px solid #fff);}\n",
		":where(a, a *){}\n",
		":nth-last-child(1 of .a){}\n",
		"<!-- a{color:red;} -->\n",
		"a{font-family:Tahoma,宋体;}\n",
		"a{b:1 - $c;d:-$e + 1;f:$g -(1px) * 2;h:- $i - -$j;}\n",
		"$alpha:(\nfont-family:alpha,size:1 2);\n",
		"$alpha:(1 + 2:3, alpha beta:4);\n",
		"a{width:(alpha);height:(1 2,3 4);}\n",
		"@keyframes alpha{$count:2;@each $v in from,to{#{$v}{opacity:1;}}}\n",
		"$alpha:(\"n\" + $key);\n",
		"a{width:(-$size);height:f(-$size,1);}\n",
		"@each $v in alpha,beta{a{color:$v;}}\n",
		"@each $a,$b,$c in (1,2,3){a{width:$c;}}\n",
		"@for $i from 1 to 3{a{width:$i;}}\n",
		"a{@include alpha (1);@extend .alpha !optional;}\n",
		"@function alpha($v){@return red($v),green($v);}\n",
		"@import \"alpha\",/* alpha */ \"beta\";\n",
		"a{font:{weight:700;}}\n",
		"%alpha-#{$v}{}\n",
		"&::#{$v}{}\n",
		"select[multiple]#{$v}{}\n",
		"select[multiple]#{$v}-#{$v}{}\n",
		"a{width:#{- f($v,3)};height:#{0 1px 2px};}\n",
		"a{@extend .alpha,.beta;@extend %alpha:disabled;}\n",
		"a:nth-child(n + 3),a:nth-child(1 of .alpha){}\n",
		">beta> ~ :is(.v) {x:y}\n",
		"@media (min-width:1#{$b}##{$a}-b / 2){}\n",
		"@scope (.alpha) to (.beta){a{color:red;}}\n",
		"a{width:$b%2;height:$b % 2;}\n",
		"a{width:100%;height:calc(#{$b}% - 1px);margin:0 #{$b * 2}% 1 %;}\n",
		"$a:$b // c\n;@if $a // c\n{b{c:d;}}\n",
		"$a:(b:1 // c\n,d:e // f\n);\n",
		"a{&-b{c:d;}&--#{$e}{c:d;}&-#{$e}{c:d;}}\n",
		"#{$a}__b{c:d;}\n",
		".a-#{$b}\\%{c:d;}\n",
		"##{$a}-b{c:d;}\n",
		"*#{$a},a:not(b)#{$c}{d:e;}\n",
		"a:not(b:not([c]):not(d)){e:f;}\n",
		".a _b,.a \u00b7b,.a %b{c:d;}\n",
		"a{>b>{c:d;}>{c:d;}}\n",
		"a{@at-root{b{c:d;}}}\n",
		"$a:\"\\\\\";$b:'\\\\';\n",
		"$a:b\n",
		"@include a{0%{b:c;}50.5%,to{b:c;}}\n",
		"$a:(b:c,//d e\nf:g);\n",
		"a{b:url(//c/#{$d}.e) f;}\n",
		"@media ($a) and ($b:c(d,1)){e{f:g;}}\n",
		"@media (#{$a}-width:b) AND (c:d){e{f:g;}}\n",
		"@media (screen and a:b,c){d{e:f;}}\n",
		"a{b:c,d,;e:f,}\n",
		"@each $a in (b,c),(d,e),{f{g:h;}}\n",
		"$a:#{b,c};\n",
		"a:nth-child(odd),a:nth-child(-n + #{$b}),a:nth-child(2n + 1 of .c,.d){e:f;}\n",
		"@import \"a.css\" layer(b) supports(display:flex) screen,print;\n",
		"a{&-1{c:d;}&-2x#{$b}{c:d;}&-#{$b}-c{c:d;}}\n",
		"@media (nth($a,1):nth($a,2)){b{c:d;}}\n",
		"a{--b: ;--c: ;--d:;e:f;}\n",
		"a{b:\"// c\" url('//d');e:$f - 1 + $g;}\n",
		"a{b:c(d=\"e(1, 2)\");}\n",
		"a{b:}\n",
		"a{--#{$b}: ;*c:;}\n",
		"a{--b:{{c}};}\n",
		"a{--b:{c:d};e:f}\n",
		"a{font:{b:c;};d:e}\n",
		"a{font:1px{b:c;}d:$e{f:g;}}\n",
		"a{b:#{0 1px 2px};c:#{$x 1px};d:#{a,b c};}\n",
		"a{b:(10px*#{$c});d:(10px*2 3px);}\n",
		"$a:[b*2 c/2];\n",
		"@return 1px /* b */ solid;\n",
		"@return 10px*2 b;\n",
		"@container (1px<width<3px){a{b:c;}}\n",
		"@media (width>=1px) and (height<2px){a{b:c;}}\n",
		"@import \"a.css\" supports(b:c d);\n",
		"a{@apply b-[10px] !b-[10px] [&>a]:b b:!c *:p-4;}\n",
		"$a:(b \"c\" d:1 \"e\" 2);\n",
		"$a:(#{$x} b:1);\n",
		"@if ($a and $b or $c){d{e:f;}}\n",
		"a{b:\"#{\"c\"}\";d:'e #{1px \"f\"} g';h:\"i #{j($k,\"l\")} m\";}\n",
		"a{b:12px/#{$c};d:#{$e}-1;f:#{$g}/#{$h};}\n",
		"a{@extend .b:c:d;@extend *:c:d(.e),.f:g:h;}\n",
		"a{b:1px/c#{$d};e:c#{$d}/2;f:2px+#{$g};h:2px*#{$g};i:2px-#{$g};}\n",
		"a:nth-child(2n + #{$b}),a:nth-child(2n-#{$b}),a:nth-child(-#{$b}n + 1),a:nth-child(-#{$b}n){c:d;}\n",
		"*a{b:c;}*a:b{c:d;}a{*b:c{d:e;}& *b:c{d:e;}*b: c{d:e;}*b:c;*d:e}\n",
		"a{b:/#fff;c:f(/#fff);}\n",
		"$a:(b:/#{$c});a{b:/#{$c}/d;e:/ $f;g:h(/#{$c});i:url(j) 1 / / 2px;}\n"
	):
		before: str = sexpression(original, source, "scss")
		after: str = sexpression(extended, source, "scss")
		count += 1
		if ERROR_NODE.search(after) or not ERROR_NODE.search(before) and before != after:
			failures += 1
			print("FAIL SCSS stylesheet syntax:", repr(source), "\nbefore:", before, "\nafter:", after)
	# 元の文法がエラー無で別の構文と読む入力は，公式の処理系の読みから定めた木と全文を照合する
	rule: str = "(stylesheet (rule_set (selectors (tag_name)) (block {})))"
	key: str = "(pair key: (plain_value) value: {})"
	# 関数の名前と引数を，条件のセレクター及び行コメントから区別する
	call: str = "(call_expression (function_name) (arguments {}))"
	property_rule: str = rule.format("(declaration (property_name) {})")
	number_call: str = call.format("(integer_value)")
	for grammar, source, expected in (
		("css", "a{x:src(//b)}", property_rule.format(SCSS_CALL)),
		("css", "a{x:src(//b/x)}", property_rule.format(SCSS_CALL)),
		("css", "a{x:src(a//b)}", property_rule.format(SCSS_CALL)),
		("css", "a{x:src(a //b)}", property_rule.format(call.format("(plain_value) (plain_value)"))),
		("css", "a{x:f(a-url(//b))}", property_rule.format(call.format(SCSS_CALL))),
		("css", "a{x:f(url-prefix(//b))}", property_rule.format(call.format(SCSS_CALL))),
		("css", "a{x:red /* c */url(//b)}", property_rule.format("(plain_value) (comment) " + SCSS_CALL)),
		("scss", "a{x:f(red /* c */url(//b))}", property_rule.format(call.format("(plain_value) (comment) " + SCSS_CALL))),
		("css", "a{x:1px/url(//b)}", property_rule.format(f"(binary_expression (integer_value (unit)) {SCSS_CALL})")),
		("scss", "a{x:$a/url(//b)}", property_rule.format(f"(binary_expression (variable) {SCSS_CALL})")),
		# 名前空間と変数の名前に含む負号を保ち，密着した演算子で被演算子を区切る
		*(
			("scss", f"a{{x:{value}}}", property_rule.format(f"(binary_expression (variable) {right})")) for value, right in (
				("math.$pi*1px", "(integer_value (unit))"),
				("math.$pi+1", "(integer_value)"),
				("math.$pi%2", "(integer_value)"),
				("math.$pi==1", "(integer_value)"),
				("math.$pi*math.$pi", "(variable)"),
				("-math.$pi*2", "(integer_value)"),
				("math.$pi/2", "(integer_value)")
			)
		),
		("scss", "a{x:calc(math.$pi*2)}", property_rule.format(call.format("(binary_expression (variable) (integer_value))"))),
		(
			"scss",
			"a{x:$bar*foo.$b*2}",
			property_rule.format("(binary_expression (binary_expression (variable) (variable)) (integer_value))")
		),
		("scss", "a{x:foo.$bar-1}", property_rule.format("(plain_value)")),
		("scss", "a{x:math.$a-math.$b}", property_rule.format("(plain_value)")),
		("scss", "a{x:(1) +1}", property_rule.format("(binary_expression (parenthesized_value (integer_value)) (integer_value))")),
		("scss", "a{x:(1) -1}", property_rule.format("(parenthesized_value (integer_value)) (integer_value)")),
		("scss", "a{x:selector(c)}", property_rule.format(SCSS_CALL)),
		("scss", "a{x:f(selector(c))}", property_rule.format(call.format(SCSS_CALL))),
		("scss", "a{x:(selector(c))}", property_rule.format(f"(parenthesized_value {SCSS_CALL})")),
		(
			"css",
			"@import \"a.css\" supports(selector(c));",
			"(stylesheet (import_statement (string_value) " + call.format("(selector_query (function_name) (tag_name))") + "))"
		),
		("scss", "a{x:色.abs(-1)}", property_rule.format(number_call)),
		("scss", "@include 色.a;", "(stylesheet (include_statement (qualified_mixin_name)))"),
		("scss", r'@use "sass:math" as m\61 ;', "(stylesheet (use_statement (string_value) (module_alias (module_name))))"),
		(
			"scss",
			"a{x:alpha(12)/beta(2)/count(3)}",
			property_rule.format(f"(binary_expression (binary_expression {number_call} {number_call}) {number_call})")
		),
		("scss", "a{x:1px/* c */% $d}", property_rule.format("(binary_expression (integer_value (unit)) (comment) (variable))")),
		(
			"scss",
			"a{b:c\n//x\n//y\n;d:e}",
			rule.format("(declaration (property_name) (plain_value) (js_comment) (js_comment)) (declaration (property_name) (plain_value))")
		),
		(
			"scss",
			"a:nth-child(-n + #{$b}){}",
			"(stylesheet (rule_set (selectors (pseudo_class_selector (tag_name) (class_name) "
			"(arguments (binary_expression (plain_value) (interpolation (variable)))))) (block)))"
		),
		(
			"scss",
			"a:not(n + #{$b} .c){}",
			"(stylesheet (rule_set (selectors (pseudo_class_selector (tag_name) (class_name) (arguments (descendant_selector "
			"(adjacent_sibling_selector (tag_name) (tag_name (interpolation (variable)))) (class_selector (class_name)))))) (block)))"
		)
	):
		after = sexpression(extended, source, grammar)
		count += 1
		if after != expected:
			failures += 1
			print("FAIL CSS function or operator:", grammar, repr(source), "\nexpected:", expected, "\nafter:", after)
	# コメントは１つずつ残し，文末の区切が無い場合は宣言の外へ置く
	declaration: str = "(declaration (property_name) (plain_value))"
	pseudo: str = "(stylesheet (rule_set (selectors (pseudo_class_selector (tag_name) (class_name) (arguments {}))) (block)))"
	difference: str = "(binary_expression (plain_value) (integer_value))"
	target_class: str = "(class_selector (class_name))"
	for grammar in "css", "scss":
		for source, expected in (
			("a{--b/*x*//*y*/:c}", rule.format("(declaration (property_name) (comment) (comment) (plain_value))")),
			# 式と成分値の何れの丸括弧も加算の左辺に為る
			*(
				(
					f"a{{x:expression(({left}) + {right})}}",
					property_rule.format(call.format(f"(binary_expression (parenthesized_value{' (plain_value)' * words}) ({kind}))"))
				) for left, words, right, kind in (
					("b", 1, "\"px\"", "string_value"),
					("b = c", 2, "\"px\"", "string_value"),
					("b = c", 2, "1", "integer_value"),
					("b ? c : d", 4, "\"px\"", "string_value")
				)
			),
			("a{b:c/*x*/ /*y*/ d}", property_rule.format("(plain_value) (comment) (comment) (plain_value)")),
			("a{b:c/*x*//*y*/;d:e}", rule.format(f"(declaration (property_name) (plain_value) (comment) (comment)) {declaration}")),
			("a{b:c/*x*//*y*/}", rule.format(f"{declaration} (comment) (comment)")),
			(
				"a{b:c d:e{h:i}}",
				rule.format(
					"(rule_set (selectors (pseudo_class_selector (descendant_selector "
					f"(pseudo_class_selector (tag_name) (class_name)) (tag_name)) (class_name))) (block {declaration}))"
				)
			),
			# 係数と整数は１つの和を成し，対象を絞るセレクターは其の外に置く
			("a:nth-child(n-2 of .a, .b){}", pseudo.format(f"{difference} (selectors {target_class} {target_class})")),
			("a:nth-child(-n-2 of .a){}", pseudo.format(f"{difference} (selectors {target_class})")),
			("a:nth-child(even of .a){}", pseudo.format(f"(plain_value) (selectors {target_class})")),
			("a:nth-child(odd of .a){}", pseudo.format(f"(plain_value) (selectors {target_class})")),
			("a:nth-last-child(n-2 of .a){}", pseudo.format(f"{difference} (selectors {target_class})")),
			# セレクターの名前と同じ綴りを持つ引数
			("a:has(n-2,even){}", pseudo.format("(tag_name) (tag_name)")),
			("a:is(n-2,even){}", pseudo.format("(tag_name) (tag_name)")),
			("a:not(n-2,even){}", pseudo.format("(tag_name) (tag_name)"))
		):
			after = sexpression(extended, source, grammar)
			count += 1
			if after != expected:
				failures += 1
				print("FAIL CSS declaration or selector:", grammar, repr(source), "\nexpected:", expected, "\nafter:", after)
		# 数字の係数を持つ An+B
		for prefix, head in ("a", "(tag_name)"), (".b", "(class_selector (class_name))"), ("#b", "(id_selector (id_name))"):
			for sign, note in ("-1", ""), (" + 1", ""), ("/* c */+1", " (comment)"):
				for tail, target in ("", ""), (" of .a", " (selectors (class_selector (class_name)))"):
					source = f"{prefix}:nth-child(2n{sign}{tail}){{}}"
					argument: str = f"(binary_expression (integer_value (unit)){note} (integer_value))"
					expected = (
						f"(stylesheet (rule_set (selectors (pseudo_class_selector {head} (class_name) " + f"(arguments {argument}{target}))) (block)))"
					)
					after = sexpression(extended, source, grammar)
					count += 1
					if after != expected:
						failures += 1
						print("FAIL CSS An+B:", grammar, repr(source), "\nexpected:", expected, "\nafter:", after)
		# 対応する囲みの中には宣言や式を成さない成分値も置ける
		for value in (
			"{beta;count}",
			">/* c */-2",
			"*/* c */(a)",
			"1px+",
			"<length>|<color>",
			"c (a:)",
			"(a:,b)",
			"(https://a.b/c)",
			"(a:not(.b))",
			"(a:b, c:.d)",
			"(a:-.b)",
			"(a:&b)",
			"(a:>)",
			"c /* c */(.d)",
			"{a: [(.b); c]}"
		):
			source = f"a{{--b:{value};x:y}}"
			after = sexpression(extended, source, grammar)
			count += 1
			if ERROR_NODE.search(after) or after.count("(declaration ") != 2 or "(function_name)" in after:
				failures += 1
				print("FAIL CSS component value:", grammar, repr(source), "\nafter:", after)
		for source in "a{--b:([)];}", "a{--b:{[}];}":
			after = sexpression(extended, source, grammar)
			count += 1
			if not ERROR_NODE.search(after):
				failures += 1
				print("FAIL CSS mismatched block:", grammar, repr(source), "\nafter:", after)
	for value in ".b", "~x", "#a":
		source = f"a{{x:if(style(--a: {value}):1;else:2)}}"
		condition: str = call.format("(plain_value) (plain_value)")
		expected = property_rule.format(call.format(f"{condition} (integer_value) (plain_value)"))
		after = sexpression(extended, source, "css")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL CSS style condition:", repr(source), "\nexpected:", expected, "\nafter:", after)
	for word in "through", "to":
		source = f"@for $i from 1 /* c */{word} 2 {{}}"
		expected = "(stylesheet (for_statement (variable) from: (integer_value) (comment) through: (integer_value) (block)))"
		after = sexpression(extended, source, "scss")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL SCSS loop:", repr(source), "\nexpected:", expected, "\nafter:", after)
	for source, expected in (
		(
			"$a:(x:1,// alpha\ny:(\nz:2));\n",
			"(stylesheet (declaration (property_name) (map " + key.format("(integer_value)") + " (js_comment) " +
			key.format("(map " + key.format("(integer_value)") + ")") + ")))"
		),
		(
			"a{@at-root (without:media){b{c:d;}}}\n",
			rule.format(
				"(at_root_statement (map " + key.format("(plain_value)") +
				") (block (rule_set (selectors (tag_name)) (block (declaration (property_name) (plain_value))))))"
			)
		),
		(
			"$a:$b/$c;$d:1 - $e;$f:$g -$h;\n",
			"(stylesheet " + " ".join(
				f"(declaration (property_name) (binary_expression ({left}) (variable)))" for left in ("variable", "integer_value", "variable")
			) + ")"
		),
		(
			"@custom-media --a (width<1px);\n",
			"(stylesheet (postcss_statement (at_keyword) (plain_value) (parenthesized_value " +
			"(binary_expression (plain_value) (integer_value (unit))))))"
		),
		(
			"$a:(b:f(1),c:-(1),d:(f(1) (2)));\n",
			"(stylesheet (declaration (property_name) (map " + " ".join(
				key.format(value) for value in (
					"(call_expression (function_name) (arguments (integer_value)))",
					"(unary_expression (parenthesized_value (integer_value)))",
					"(parenthesized_value (call_expression (function_name) (arguments (integer_value))) (parenthesized_value (integer_value)))"
				)
			) + ")))"
		),
		(
			"$a:(b:10%2,c:1px/#fff);\n",
			"(stylesheet (declaration (property_name) (map (pair key: (plain_value) value: (integer_value (unit)) value: (integer_value)) " +
			key.format("(binary_expression (integer_value (unit)) (color_value))") + ")))"
		),
		# キーのコロンは，値の始まりか行コメントが続く物だけで，其の他の字が密着する物は１つの語の一部である
		(
			"$a:(b:.5,c:#fff,d://e\nf);\n",
			"(stylesheet (declaration (property_name) (map " + key.format("(float_value)") + " " + key.format("(color_value)") +
			" (pair key: (plain_value) (js_comment) value: (plain_value)))))"
		),
		(
			"a{--b:(c::d);--e:(f:.g);}\n",
			rule.format(" ".join(["(declaration (property_name) (parenthesized_value (plain_value)))"] * 2))
		),
		("a{b:1 - $c;}\n", rule.format("(declaration (property_name) (binary_expression (integer_value) (variable)))")),
		(
			"a{b:-$c + 1;}\n",
			rule.format("(declaration (property_name) (binary_expression (unary_expression (variable)) (integer_value)))")
		),
		# 数値の単位は，密着した演算子と右の被演算子を吸収しない
		(
			"a{b:2px+$c;d:1em*$e;f:2px%$g;h:2px-3px;}\n",
			rule.format(
				" ".join(
					f"(declaration (property_name) (binary_expression (integer_value (unit)) ({right})))" for right in
					("variable", "variable", "variable", "integer_value (unit)")
				)
			)
		),
		# 値へ空白を挟まずに続く数の前の符号は加減算で，空白が在れば次の値の符号である
		(
			"a{b:c(1)-1px;d:1+.5;e:$f/* g */-1;}\n",
			rule.format(
				" ".join(
					f"(declaration (property_name) (binary_expression {operands}))" for operands in (
						"(call_expression (function_name) (arguments (integer_value))) (integer_value (unit))",
						"(integer_value) (float_value)",
						"(variable) (comment) (integer_value)"
					)
				)
			)
		),
		(
			"a{b:1 -2;c:2px -3px;d:2px-e;}\n",
			rule.format(
				" ".join(
					f"(declaration (property_name) {values})" for values in
					("(integer_value) (integer_value)", "(integer_value (unit)) (integer_value (unit))", "(integer_value) (plain_value)")
				)
			)
		),
		# 剰余の記号に密着する符号は，右の被演算子の符号である（数値の単位の `%` の後では加減算である）
		(
			"a{b:1px%-1px;c:$d%+1;e:(5)%-.5;f:10%-1%;}\n",
			rule.format(
				" ".join(
					f"(declaration (property_name) (binary_expression {operands}))" for operands in (
						"(integer_value (unit)) (integer_value (unit))",
						"(variable) (integer_value)",
						"(parenthesized_value (integer_value)) (float_value)",
						"(integer_value (unit)) (integer_value (unit))"
					)
				)
			)
		),
		# 値の無いカスタムプロパティーは，数値の欠落でなく値の無い宣言と読む
		("a{--alpha:;--beta: ;}\n", rule.format("(declaration (property_name)) (declaration (property_name))")),
		("a{--alpha:}\n", rule.format("(declaration (property_name))")),
		# カスタムプロパティーの値の `//` は，行コメントの始まりでなく値の字である
		("a{--alpha: // b\n1px;}\n", rule.format("(declaration (property_name) (plain_value))"))
	):
		after = sexpression(extended, source, "scss")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL SCSS corrected reading:", repr(source), "\nexpected:", expected, "\nafter:", after)
	for source in (
		"a{**zoom:1;}\n",
		"a{x:src(//b)}",
		"a{x:f(a-url(//b))}",
		"$a:[1px 2px;\n",
		"$a:(#{$x}:);\n",
		"@if $a == 0 {$a:}\n",
		"a{width; 100%;}\n",
		"a{<!-- color:red; -->}\n",
		"a{font-family:宋\";}\n",
		"$alpha:(alpha:);\n",
		"$alpha:(1 +);\n",
		"a{width:(-$);}\n",
		"@each $v in alpha,,beta{}\n",
		"@each $a,, $b in alpha{}\n",
		"@for $i from 1 to {}\n",
		"a{@include alpha (; }\n",
		"a{@extend .alpha !optional alpha;}\n",
		"@function alpha(){@return red(1),,green(1);}\n",
		"@import \"alpha\",;\n",
		"a{font:{weight;700%;}}\n",
		"%alpha-#{}{}\n",
		"&::#{}{}\n",
		"select[multiple]#{}{}\n",
		"a{width:#{0 +};}\n",
		"a{@extend .alpha,.;}\n",
		"a:nth-child(n +){}\n",
		"@scope (.alpha) to (.beta {}\n",
		"a:not(b)#{}{c:d;}\n",
		"a:not(b:not([c]):){d:e;}\n",
		"a{@at-root{b{c:d;}}\n",
		"@include a{50,{b:c;}}\n",
		"@media (a:){b{c:d;}}\n",
		"a{b:c,,d;}\n",
		"$a:#{b,,c};\n",
		"a:nth-child(2n of){b:c;}\n",
		"@import \"a.css\" supports(;\n"
	):
		after = sexpression(extended, source, "scss")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL SCSS invalid stylesheet syntax accepted:", repr(source), "\nafter:", after)
	# 宣言名の接頭記号を別の名前のノードへ分断しない
	spans: list[list] = [json.loads(line) for line in sexpression(extended, "a{*zoom:1;}", "scss", True).splitlines()]
	properties: list[tuple[int, int]] = [(row[3], row[4]) for row in spans if row[2] == "property_name"]
	count += 1
	if properties != [(2, 7)]:
		failures += 1
		print("FAIL SCSS hacked property name range:", properties)
	# 空の宣言は，最上位・本体の両方で同じ名前付ノードへ読み，通常の宣言終端と区別する
	source: str = ";;a{;width:1px;;height:2px;;};;\n"
	declaration: str = "(declaration (property_name) (integer_value (unit)))"
	expected: str = (
		"(stylesheet (empty_statement) (empty_statement) (rule_set (selectors (tag_name)) "
		f"(block (empty_statement) {declaration} (empty_statement) {declaration} (empty_statement))) "
		"(empty_statement) (empty_statement))"
	)
	after: str = sexpression(extended, source, "scss")
	count += 1
	if after != expected:
		failures += 1
		print("FAIL SCSS empty declaration boundary:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 補間を含むキーフレームの名前と，キーフレームの並びの中のアット規則・ミックスインの読込
	source = "@mixin k($n){@-o-keyframes #{$n}{@content;}@keyframes alpha-#{$n}{50%{b:c;}@include d;}}\n"
	expected = (
		"(stylesheet (mixin_statement name: (identifier) (parameters (parameter (variable))) (block " +
		"(keyframes_statement (at_keyword) (keyframes_name (interpolation (variable))) (keyframe_block_list (postcss_statement (at_keyword)))) " +
		"(keyframes_statement (keyframes_name (identifier) (interpolation (variable))) (keyframe_block_list " +
		"(keyframe_block (integer_value (unit)) (block (declaration (property_name) (plain_value)))) (include_statement (identifier)))))))"
	)
	after = sexpression(extended, source, "scss")
	count += 1
	if after != expected:
		failures += 1
		print("FAIL SCSS keyframes content:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 重要指定は感嘆符の後の空白・コメントと語の大文字・小文字に依らず同じノードとする
	for source, value in (
		("red ! important", "(plain_value) (important)"),
		("red !\n\timportant", "(plain_value) (important)"),
		("red ! /* alpha */ important", "(plain_value) (important (comment))"),
		("red !IMPORTANT", "(plain_value) (important)"),
		("red ! Important", "(plain_value) (important)")
	):
		expected = f"(stylesheet (rule_set (selectors (tag_name)) (block (declaration (property_name) {value}))))"
		after = sexpression(extended, f"a{{b: {source};}}\n", "scss")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL SCSS importance:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 感嘆符に密着した語に名前の文字が続く綴りは，元の文法の木を保つ
	for source in "red !importantly", "red !important-alpha":
		before = sexpression(original, f"a{{b: {source};}}\n", "scss")
		after = sexpression(extended, f"a{{b: {source};}}\n", "scss")
		count += 1
		if before != after:
			failures += 1
			print("FAIL SCSS glued importance changed:", repr(source), "\nbefore:", before, "\nafter:", after)
	after = sexpression(extended, "a{b: red ! alpha;}\n", "scss")
	count += 1
	if not ERROR_NODE.search(after):
		failures += 1
		print("FAIL SCSS invalid importance accepted:", after)
	# 宣言のコロン・本体の所属・値の囲みは，正常な小さい木を手で定めて検査する
	# 拡張前に読めない構文を同じファイルへ足しても，此の検査は省略しない
	declaration: str = "(declaration (property_name) (plain_value))"
	body: str = f"(block {declaration} {declaration})"
	for header, owner in (
		("@font-face", "at_rule (at_keyword)"),
		("@include alpha", "include_statement (identifier)"),
		("@mixin alpha", "mixin_statement name: (identifier)"),
		("@page", "at_rule (at_keyword)"),
		("a", "rule_set (selectors (tag_name))")
	):
		for gap in "", " ", "\n":
			source: str = f"{header}{{color:{gap}red;{gap}color:{gap}blue;}}\n"
			expected: str = f"(stylesheet ({owner} {body}))"
			after: str = sexpression(extended, source, "scss")
			count += 1
			if after != expected:
				failures += 1
				print("FAIL SCSS declaration boundary:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 値の受理を広げても，既存のコメントの読取を変えない
	for comment, node in ("/* alpha */", "comment"), ("// alpha\n", "js_comment"):
		for position in "before", "inside", "trailing":
			if position == "before":
				source = f"{comment}a{{color:red;}}\n"
				expected = f"(stylesheet ({node}) (rule_set (selectors (tag_name)) (block {declaration})))"
			elif position == "inside":
				source = f"a{{{comment}color:red;}}\n"
				expected = f"(stylesheet (rule_set (selectors (tag_name)) (block ({node}) {declaration})))"
			else:
				source = f"a{{color:red;}}{comment}\n"
				expected = f"(stylesheet (rule_set (selectors (tag_name)) (block {declaration})) ({node}))"
			after = sexpression(extended, source, "scss")
			count += 1
			if after != expected:
				failures += 1
				print("FAIL SCSS comment boundary:", repr(source), "\nexpected:", expected, "\nafter:", after)
	for value in "(alpha)", "alpha(1)":
		source = f"a{{width:{value};}}\n"
		expected_value: str = (
			"(parenthesized_value (plain_value))" if value == "(alpha)" else "(call_expression (function_name) (arguments (integer_value)))"
		)
		expected = f"(stylesheet (rule_set (selectors (tag_name)) (block (declaration (property_name) {expected_value}))))"
		after = sexpression(extended, source, "scss")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL SCSS value wrapper:", source.strip(), "\nexpected:", expected, "\nafter:", after)
	for source in cases:
		after: str = sexpression(extended, source, "scss")
		count += 1
		if ERROR_NODE.search(after):
			failures += 1
			print("FAIL SCSS component syntax:", source.strip(), "\nafter:", after)
	# 値の括弧として読める前置部は，ネストしたセレクターの開きへ読み替えず既存の木を保つ
	for source in "@alpha (beta, gamma);\n", "@alpha (&);\n", "@alpha beta (gamma);\n":
		before = sexpression(original, source, "scss")
		after = sexpression(extended, source, "scss")
		count += 1
		if before != after:
			failures += 1
			print("FAIL SCSS at-rule value group changed:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# 実引数の中の丸括弧は，式として読める中を式として，式として読めない中だけを成分値の列として読む
	for argument, expected in (
		("(2px- 3px)", "(parenthesized_value (binary_expression (integer_value (unit)) (integer_value (unit))))"),
		("(a) + (b)", "(binary_expression (parenthesized_value (plain_value)) (parenthesized_value (plain_value)))"),
		("(a = b ? c : d)", "(parenthesized_value (plain_value) (plain_value) (plain_value) (plain_value) (plain_value))")
	):
		source = f"a{{b:beta({argument});}}\n"
		after = sexpression(extended, source, "scss")
		count += 1
		if f"(arguments {expected})" not in after or ERROR_NODE.search(after):
			failures += 1
			print("FAIL SCSS argument group:", source.strip(), "\nexpected:", expected, "\nafter:", after)
	# 補間した名前を１つの関数へ読み，後続の宣言を同じ本体へ残す
	for name in "alpha-#{$alpha}", "#{$alpha}", "alpha-#{$alpha}-#{$beta}", r"\61 lpha-#{$alpha}-2x":
		source = f"a{{width:{name}(1);height:2px;}}\n"
		after = sexpression(extended, source, "scss")
		count += 1
		if ERROR_NODE.search(after) or after.count("(call_expression ") != 1 or after.count("(declaration ") != 2:
			failures += 1
			print("FAIL SCSS interpolated function boundary:", repr(source), "\nafter:", after)
	# 語の中の補間でない `#` と，名前のエスケープを持つ値の既存の読取は変えない
	for value in "alpha#beta", r"alpha\#beta":
		source = f"a{{width:{value};height:2px;}}\n"
		before = sexpression(original, source, "scss")
		after = sexpression(extended, source, "scss")
		count += 1
		if before != after:
			failures += 1
			print("FAIL SCSS non-interpolated value:", repr(source), "\nbefore:", before, "\nafter:", after)
	# 範囲の条件を値の括弧へ戻さず，規則のキーワードと条件の境界を保つ
	for header, owner in ("@container", "at_rule (at_keyword)"), ("@media", "media_statement"):
		for condition, operands in (
			("width > 1px", "(identifier) (integer_value (unit))"),
			("1px < width < 3px", "(integer_value (unit)) (identifier) (integer_value (unit))")
		):
			for ending, tail in (
				(";", ""),
				("{a{width:1px;}}", " (block (rule_set (selectors (tag_name)) (block (declaration (property_name) (integer_value (unit))))))")
			):
				if header == "@media" and ending == ";":
					continue
				source = f"{header} ({condition}){ending}\n"
				expected = f"(stylesheet ({owner} (feature_query {operands}){tail}))"
				after = sexpression(extended, source, "scss")
				count += 1
				if after != expected:
					failures += 1
					print("FAIL SCSS range query role:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 条件の関数の形の囲みを，元の文法が読めない全ての条件の位置で関数として読む
	for header, ending, owner, head, tail in (
		("@media", " {}", "media_statement", "", " (block)"),
		("@supports", " {}", "supports_statement", "", " (block)"),
		("@import url(\"alpha\")", ";", "import_statement", "(call_expression (function_name) (arguments (string_value))) ", "")
	):
		for condition, query in (
			("not -moz-alpha(\"beta\")", "(unary_query (call_expression (function_name) (arguments (string_value))))"),
			(
				"(beta: 1) and alpha(1 2)",
				"(binary_query (feature_query (feature_name) (integer_value)) (call_expression (function_name) (arguments (integer_value) (integer_value))))"
			)
		):
			source = f"{header} {condition}{ending}\n"
			expected = f"(stylesheet ({owner} {head}{query}{tail}))"
			before = sexpression(original, source, "scss")
			after = sexpression(extended, source, "scss")
			count += 1
			if not ERROR_NODE.search(before) or after != expected:
				failures += 1
				print("FAIL SCSS general enclosed query:", repr(source), "\nexpected:", expected, "\nbefore:", before, "\nafter:", after)
	# アットキーワードの末尾の数字を，別の値へ分断して居ない事も確認する
	expected: str = "(stylesheet (postcss_statement (at_keyword) (plain_value) (color_value)))"
	after = sexpression(extended, "@alpha1 beta #abcdef;\n", "scss")
	count += 1
	if after != expected:
		failures += 1
		print("FAIL SCSS at-keyword token:", "\nexpected:", expected, "\nafter:", after)
	# 引用符の無い `url` トークンの中の `//` は，コメントでなく `url` の一部として後続の宣言・規則・擬似クラスの判定へ渡す
	for template in (
		"a{{background:{0};}}\n.b:hover{{color:red;}}\n",
		"a{{background:{0} 0 0;mask:{0};}}\n",
		".a{{@include alpha($beta:{0});}}\n",
		"a{{filter:alpha(beta={0},gamma:{0},delta+{0});}}\n"
	):
		source = template.format("url(//x.test/a.png)")
		expected = sexpression(extended, template.format("url(x.test/a.png)"), "scss")
		after = sexpression(extended, source, "scss")
		count += 1
		if after != expected or ERROR_NODE.search(after):
			failures += 1
			print("FAIL SCSS url token:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# `data:` の URL の `;` で宣言を終えず，後続の擬似クラスの規則をネストしたセレクターと読まない
	source = "a{background:url(data:image/png;base64,AAAA);}\n.b:hover{color:red;}\n"
	after = sexpression(extended, source, "scss")
	count += 1
	if ERROR_NODE.search(after) or not after.endswith(
		"(rule_set (selectors (pseudo_class_selector (class_selector (class_name)) (class_name))) (block (declaration (property_name) (plain_value)))))"
	):
		failures += 1
		print("FAIL SCSS data url token:", repr(source), "\nafter:", after)
	# 補間を括弧に含むネストしたセレクターは，補間の中の字に依らず本体の開始でネストしたセレクターと読む
	for source in ".a{&:not(#{$b}){c:d;}}\n", ".a{&:is(#{$b}, #{$c}){c:d;}}\n":
		after = sexpression(extended, source, "scss")
		count += 1
		if ERROR_NODE.search(after) or "rule_set (selectors" not in after.split("block", 1)[1]:
			failures += 1
			print("FAIL SCSS interpolated nested selector:", repr(source), "\nafter:", after)
	# 直後が空白のコロンは Sass と同じく擬似クラスのセレクターと読まず，空白の無いコロンのネストしたセレクターは其の儘読む
	for source, is_selector in (
		("a{font: bold {family: x;}}\n", False),
		("a{font:\tbold {family: x;}}\n", False),
		("a{font: {family: x;}}\n", False),
		("a{font:bold {family: x;}}\n", True),
		("a{&:hover {c: d;}}\n", True)
	):
		after = sexpression(extended, source, "scss")
		count += 1
		if ("pseudo_class_selector" in after) != is_selector or is_selector and ERROR_NODE.search(after):
			failures += 1
			print("FAIL SCSS colon before nested body:", repr(source), "\nafter:", after)
	# 空白の後のコロンも，擬似クラス・擬似要素の名前が続かなければ宣言の区切とし，空白の無い形と同じ木へ読む
	for grammar, source in (
		("css", "a{--b :/*c*/{d:e};f:g}\n"),
		("css", "a{--b :{d:e};f:g}\n"),
		("css", "a{--b\n:/*c*/ /*d*/{e:f}}\n"),
		("scss", "a{--b :/*c*/{d:e};f:g}\n"),
		("scss", "a{font :{family:x}c:d}\n"),
		("scss", "a{font :1px{family:x}c:d}\n")
	):
		expected = sexpression(extended, re.sub(r"\s:", ":", source), grammar)
		after = sexpression(extended, source, grammar)
		count += 1
		if after != expected or ERROR_NODE.search(after):
			failures += 1
			print("FAIL SCSS spaced declaration colon:", grammar, repr(source), "\nexpected:", expected, "\nafter:", after)
	for grammar, source, kind in (
		("css", "a :/*b*/hover{c:d}\n", "pseudo_class_selector"),
		("css", "a ::before{c:d}\n", "pseudo_element_selector"),
		("css", "a{b :\\68over{c:d}}\n", "pseudo_class_selector"),
		("scss", "a{b :hover{c:d}}\n", "pseudo_class_selector"),
		("scss", "a{b ::#{$c}{d:e}}\n", "pseudo_element_selector")
	):
		after = sexpression(extended, source, grammar)
		count += 1
		if f"(descendant_selector (tag_name) ({kind} " not in after or ERROR_NODE.search(after):
			failures += 1
			print("FAIL SCSS spaced pseudo selector:", grammar, repr(source), "\nafter:", after)
	# 空白の後のコメントへ密着するセレクターを，コメントの後にも空白の在る形と同じ子孫セレクターへ読む
	for grammar in "css", "scss":
		for following in "*", ".b", "#b", "[b]", "b", "::before", ":hover":
			for before in "a", ".a", "[a]", "*":
				for note in "/*c*/", "/*c*//*d*/", "/** c **/":
					source = f"{before} {note}{following}{{c:d}}\n"
					expected = sexpression(extended, source.replace(note + following, note + " " + following), grammar)
					after = sexpression(extended, source, grammar)
					count += 1
					if after != expected or "(descendant_selector " not in after or ERROR_NODE.search(after):
						failures += 1
						print("FAIL SCSS comment before descendant:", grammar, repr(source), "\nexpected:", expected, "\nafter:", after)
	# 文字列の中の１６進のエスケープは，後の改行１つ迄を含む
	# ２つ目の改行は文字列を終える
	for grammar in "css", "scss":
		for quote in "'", "\"":
			for escape, is_valid in ("\\9", True), ("\\00263A", True), ("\\41 ", False), ("\\0026341", False), ("\\z", False):
				for newline in "\n", "\r\n":
					source = f"a{{b:{quote}c{escape}{newline}d{quote};e:f}}\n"
					expected = sexpression(extended, source.replace(newline + "d", " d"), grammar)
					after = sexpression(extended, source, grammar)
					count += 1
					if (after == expected and not ERROR_NODE.search(after)) != is_valid:
						failures += 1
						print("FAIL SCSS string escape newline:", grammar, repr(source), "\nafter:", after)
	# 関数を含む `url` は，`url` トークンでなく関数の呼出として読み，擬似クラスのセレクターと誤読しない
	for template in "a{{b:{0};c: d;}}\n", "a{{background:{0} no-repeat;c: d;}}\n":
		source = template.format("url(f(x))")
		expected = sexpression(extended, template.format("uri(f(x))"), "scss")
		after = sexpression(extended, source, "scss")
		count += 1
		if after != expected or ERROR_NODE.search(after):
			failures += 1
			print("FAIL SCSS url function call:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 閉じの無い `url` トークンを正常な木へ変えない
	for source in "a{background:url(https://x.test/a.png;}\n.b:hover{color:red;}\n", "a{background:url(//x.test/a.png;}\n":
		after = sexpression(extended, source, "scss")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL SCSS unclosed url token accepted:", repr(source), "\nafter:", after)
	# 引用符の無い `url` トークンの中身（CSS Syntax の consume a url token）は，波括弧・セミコロン・コメントの開きを含めて１つの値へ読む
	url_arguments: str = "(call_expression (function_name) (arguments (plain_value)))"
	# 対の無い引用符から後は，空白を含めて最初の閉じ迄を同じ中身へ読む（CSS Syntax の consume the remnants of a bad url）
	for value in (
		"url(a{b.png)",
		"url(a}b.png)",
		"URL( a{b.png )",
		"url(data:image/png;base64,AAAA)",
		"url(a/*b)",
		r"url(a\)b)",
		"url(a'b)",
		"url(a'b c)",
		"url(a b\"c)",
		"url(a'b'c)",
		"url(a\"b)c\")",
		"url(data:image/svg+xml,<svg/xmlns=\"a\"/>)"
	):
		source = f"a{{b:{value};c:d;}}\n"
		expected = f"(stylesheet (rule_set (selectors (tag_name)) (block (declaration (property_name) {url_arguments}) {declaration})))"
		after = sexpression(extended, source, "scss")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL SCSS unquoted url content:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 引用符・補間・関数・変数・内部の空白を含む `url` と空の `url` は `url` トークンでなく，関数の呼出として読む
	# 元の文法がエラー無く読めた木は其の儘保つ（引用符・補間の中の波括弧は，元の文法が擬似クラスのセレクターの本体と誤読する）
	for value, arguments in (
		("url(\"a{b.png\")", "(string_value)"),
		("url(\"a.png\")", "(string_value)"),
		("url(#{$alpha})", "(interpolation (variable))"),
		("url(f(x))", "(call_expression (function_name) (arguments (plain_value)))"),
		("url($alpha)", "(variable)"),
		("url(a b)", "(plain_value) (plain_value)"),
		("url()", "")
	):
		source = f"a{{b:{value};c:d;}}\n"
		expected = (
			"(stylesheet (rule_set (selectors (tag_name)) (block (declaration (property_name) " +
			f"(call_expression (function_name) (arguments{' ' if arguments else ''}{arguments}))) {declaration})))"
		)
		before = sexpression(original, source, "scss")
		after = sexpression(extended, source, "scss")
		count += 1
		if after != expected or before != expected and not ERROR_NODE.search(before):
			failures += 1
			print("FAIL SCSS url function arguments:", repr(source), "\nexpected:", expected, "\nbefore:", before, "\nafter:", after)
	# 連続する結合子は後の結合子を右の子に持ち，値の無い変数の宣言は名前だけを持つ
	for source, expected in (
		(
			"a > > b{c:d;}\n",
			"(rule_set (selectors (child_selector (tag_name) (child_selector (tag_name)))) (block (declaration (property_name) (plain_value))))"
		),
		(
			"a + ~ b,c{c:d;}\n",
			"(rule_set (selectors (adjacent_sibling_selector (tag_name) (sibling_selector (tag_name))) (tag_name)) " +
			"(block (declaration (property_name) (plain_value))))"
		),
		# `>>>` は３つの結合子でなく，１つの結合子である
		(
			"a>>>b{c:d;}\n",
			"(rule_set (selectors (child_selector (tag_name) (tag_name))) (block (declaration (property_name) (plain_value))))"
		),
		# 補間を含む属性の名前と，文字列のキーフレームの名前
		(
			"[#{$a}],b[c-#{$a}=\"d\"]{e:f;}\n",
			"(rule_set (selectors (attribute_selector (attribute_name (interpolation (variable)))) (attribute_selector (tag_name) " +
			"(attribute_name (identifier) (interpolation (variable))) (string_value))) (block (declaration (property_name) (plain_value))))"
		),
		(
			"@keyframes \"a\"{from{b:c;}}\n",
			"(keyframes_statement (string_value) (keyframe_block_list (keyframe_block (from) " +
			"(block (declaration (property_name) (plain_value))))))"
		),
		# 本体の仮引数の節は，実引数の有無に依らず本体の前に在る
		(
			"@include a using($b){c:$b;}\n",
			"(include_statement (identifier) (content_parameters (parameters (parameter (variable)))) " +
			"(block (declaration (property_name) (variable))))"
		),
		(
			"@include a() using (){b:c;}\n",
			"(include_statement (identifier) (arguments) (content_parameters (parameters)) (block (declaration (property_name) (plain_value))))"
		),
		# `attr()` の型の選択と，全ての型
		(
			"a{b:attr(c type(<length> | <color>),1px);d:attr(e type(*));}\n",
			"(rule_set (selectors (tag_name)) (block (declaration (property_name) (call_expression (function_name) (arguments (plain_value) " +
			"(call_expression (function_name) (arguments (plain_value) (plain_value))) (integer_value (unit))))) (declaration (property_name) " +
			"(call_expression (function_name) (arguments (plain_value) (call_expression (function_name) (arguments (plain_value))))))))"
		),
		# 前置部の名前は，斜線の前後の囲みと末尾の感嘆符を含めて１つのテキストである
		(
			"@a b-c/[0.5] b-(--c)/50 d(e)/f g!;\n",
			"(postcss_statement (at_keyword) (plain_value) (plain_value) (plain_value) (plain_value))"
		),
		("@a b!important;\n", "(postcss_statement (at_keyword) (plain_value) (important))"),
		# 呼出へ密着する斜線は除算である
		(
			"a{b:c(d)/e(f);}\n",
			"(rule_set (selectors (tag_name)) (block (declaration (property_name) (binary_expression " +
			"(call_expression (function_name) (arguments (plain_value))) (call_expression (function_name) (arguments (plain_value)))))))"
		),
		# `@elseif` は条件の後続の枝で，`@content` の括弧は実引数である
		(
			"@if $a{b:c;}@elseif $d{b:c;}\n",
			"(if_statement condition: (variable) (block (declaration (property_name) (plain_value))) " +
			"(else_if_clause condition: (variable) (block (declaration (property_name) (plain_value)))))"
		),
		(
			"@mixin a{@content($b);@content;}\n",
			"(mixin_statement name: (identifier) (block (postcss_statement (call_expression (function_name) " +
			"(arguments (argument value: (variable))))) (postcss_statement (at_keyword))))"
		),
		("$a:;\n", "(declaration (property_name))"),
		# 名前へ密着する斜線は，コメントを始めなければキーの字である
		("$a:(--b/2:1);\n", "(declaration (property_name) (map (pair key: (plain_value) value: (integer_value))))"),
		(
			"a{$b:;c:d;}\n",
			"(rule_set (selectors (tag_name)) (block (declaration (property_name)) (declaration (property_name) (plain_value))))"
		)
	):
		after = sexpression(extended, source, "scss")
		count += 1
		if after != f"(stylesheet {expected})":
			failures += 1
			print("FAIL SCSS incomplete part:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 閉じの欠落と，`@include` の後の文境界の欠落を正常な木へ変えない
	for source in (
		"a{width:1px;\n",
		"a{width:alpha(1;}\n",
		"a{@include alpha width:1px;}\n",
		"a{@include alpha using ($beta);}\n",
		"a % b{c:d;}\n",
		"<alpha type=\"beta\">a{width:1px;}</alpha>\n",
		"<alpha (beta)>a{width:1px;}</alpha>\n",
		"<alpha [beta]>a{width:1px;}</alpha>\n",
		"a{width:1px;} <!-- alpha -->\n",
		"a{--b/2:-->;c:d;}\n"
	):
		after = sexpression(extended, source, "scss")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL SCSS invalid boundary accepted:", source.strip(), "\nafter:", after)
	# 変数・アット規則が続く始まりの区切は，後の行の先頭に終わりの区切が在れば其の行迄，無ければ始まりの区切の行だけを，規則の前の区間と読む
	# 終わりの区切の後の行は，区切と同じ字の並びでも其の区間へ含めない
	for grammar in "css", "scss":
		for matter, rest in (
			("---\n$alpha: 1\n---\n", "beta{color:red}\n"),
			("---\n@alpha: 1\n...\n", "beta{color:red}\n"),
			("---  \n\n$alpha: 1\n----\n--- beta\n ---\n---  \n", "$gamma:1;\n"),
			("---\n$alpha: 1\n---\n", ""),
			("---\nalpha: 1\n---\n", "---\nbeta{color:red}\n"),
			("---\n", "$alpha:1;\n----\nbeta{color:red}\n"),
			("---\n", "@alpha;\n ---\nbeta{color:red}\n.gamma{color:red}\n")
		):
			source = matter + rest
			expected = sexpression(extended, rest, grammar).replace("(stylesheet", "(stylesheet " + SCSS_FRONT_MATTER, 1)
			after = sexpression(extended, source, grammar)
			count += 1
			if after != expected or f'"front_matter",0,{len(matter) - 1},' not in sexpression(extended, source, grammar, True):
				failures += 1
				print("FAIL SCSS front matter boundary:", grammar, repr(source), "\nexpected:", expected, "\nafter:", after)
	# 名前へ密着するコメントと，値のコメント・文字列・url の中の記号は，CDO・CDC で始まる値の読みを変えない
	# 密着する文字列と url の中身は，カスタムプロパティーの値の字の儘の語に含まれる
	for grammar in "css", "scss":
		for gap, name_notes, tail, tail_nodes in (
			("/*c*/", " (comment)", "/*d*/", " (comment)"),
			("/*c*//*d\ne*/", " (comment) (comment)", "", ""),
			("//c\n", " (js_comment)", "/*{*/", " (comment)"),
			(" /*c*/", " (comment)", "/*d:e;}*/", " (comment)"),
			("", "", "\"d:e;{\"/*}*/", " (comment)"),
			("", "", " url(//d.test/e)", " (plain_value)")
		):
			source = f"a{{--b{gap}:-->{tail};c:d;}}\ne{{c:d;}}\n"
			expected = (
				f"(stylesheet (rule_set (selectors (tag_name)) (block (declaration (property_name){name_notes} (plain_value){tail_nodes}) " +
				"(declaration (property_name) (plain_value)))) " +
				"(rule_set (selectors (tag_name)) (block (declaration (property_name) (plain_value)))))"
			)
			after = sexpression(extended, source, grammar)
			count += 1
			if after != expected:
				failures += 1
				print("FAIL SCSS marked value comment:", grammar, repr(source), "\nexpected:", expected, "\nafter:", after)
	# SCSS の補間の中の波括弧・区切も，CDO・CDC で始まる値の読みを変えない
	for value, nodes in (
		("--> #{$c}", "(interpolation (variable))"),
		("<!-- #{\"}\"} #{$c}", "(interpolation (string_value)) (interpolation (variable))"),
		("--> #{\"d;e\"}", "(interpolation (string_value))")
	):
		source = f"a{{--b: {value};c:d}}\n"
		expected = (
			f"(stylesheet (rule_set (selectors (tag_name)) (block (declaration (property_name) (plain_value) {nodes}) " +
			"(declaration (property_name) (plain_value)))))"
		)
		after = sexpression(extended, source, "scss")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL SCSS marked value interpolation:", repr(source), "\nexpected:", expected, "\nafter:", after)
	# 単位の `%` に密着した演算子・数値も，元の文法の二項式・値の並びの木を保つ
	for grammar, value in (
		("scss", "calc(100%/3 - 0.5rem)"),
		("scss", "calc(100%*2)"),
		("scss", "calc(50%/2)"),
		("css", "calc(100%-1px)"),
		("css", "calc(100%+1px)")
	):
		source = f"a{{width:{value};}}\n"
		before = sexpression(original, source, grammar)
		after = sexpression(extended, source, grammar)
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL SCSS percentage operand changed:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# ミックスイン名の補間は，公式の処理系が受理しない為に正常な木へ変えない
	for source in "a{@include alpha-#{$beta};}\n", "a{@include alpha.beta-#{$gamma};}\n", "@mixin alpha-#{$beta}{}\n":
		after = sexpression(extended, source, "scss")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL SCSS unsupported form accepted:", source.strip(), "\nafter:", after)
	# 値の受理と既存の形の照合結果の返戻
	return count, failures

def prepare_grammar(node: subprocess.Popen[str], script: pathlib.Path, src: pathlib.Path, output: pathlib.Path) -> str:
	"""`PREPARATION_RUNNER` を動かす `node` で，文法の拡張のスクリプトを１回実行する
	文法の文字数 L とスクリプトの処理量 P に対して O(L+P)
	引数：
		node: `PREPARATION_RUNNER` を実行中の `node`
		script: `Prepare*.mjs`
		src: 元の文法の `grammar.json`
		output: 拡張した文法を書くディレクトリー
	戻値：
		スクリプトの送出した例外の本文（正常に終われば空）
	送出例外：
		OSError: `node` へ要求を書けない場合
		RuntimeError: スクリプトが `node` を終わらせた場合
	"""
	# １件の要求と応答
	print(json.dumps([str(path.absolute()) for path in (script, src, output)]), file=node.stdin, flush=True)
	if not (answer := node.stdout.readline()):
		raise RuntimeError(f"{script.name}: node ended without an answer")
	# 例外の本文の返戻
	return json.loads(answer)

def verify_shapes(source_dir: pathlib.Path, work_dir: pathlib.Path) -> int:
	"""各拡張が正しい文法を受け入れ，形の異なる文法を生成前に拒む事を確認する
	文法の総文字数 L と子プロセスの処理量 P に対して O(L+P)
	引数：
		source_dir: 元の文法と拡張のスクリプトを持つ作業ツリー
		work_dir: 専用の一時ディレクトリーを作る場所
	戻値：
		照合した不一致の件数
	送出例外：
		OSError: 元の文法又は子プロセスを扱えない場合
		RuntimeError: 正常な文法を拒否，又は形の異なる文法を受理した場合
	"""
	# 文法の型・名前・位置の不一致の検査
	mutations: dict[str, tuple[tuple[str|int, ...], ...]] = {
		"c": (
			("preproc_params", "members", 0, "content", "value"),
			("type_qualifier", "type"),
			("pointer_expression", "value"),
			("pointer_expression", "content", "members", 0, "content", "members", 0, "value"),
			("pointer_expression", "content", "members", 1, "name"),
			("update_expression", "value"),
			("update_expression", "content", "members", 0, "members", 0, "content", "members", 0, "value"),
			("update_expression", "content", "members", 1, "members", 0, "name"),
			("type_descriptor", "members", 3, "content", "members", 0, "name"),
			("_abstract_declarator", "members", 1, "name"),
			("enum_specifier", "members", 1, "members", 0, "members", 1, "members", 0, "members", 0, "value"),
			("enum_specifier", "members", 1, "members", 0, "members", 1, "members", 0, "members", 1, "name"),
			("enum_specifier", "members", 1, "members", 1, "content", "name"),
			("field_declaration", "members", 1, "members", 0, "name"),
			("_field_declaration_declarator", "members", 0, "members", 0, "name"),
			("_field_declaration_declarator", "members", 1, "content", "members", 0, "value"),
			("bitfield_clause", "members", 0, "value"),
			("bitfield_clause", "members", 1, "name"),
			("preproc_argument_list", "members", 1, "members", 0, "members", 0, "name"),
			("preproc_call_expression", "content", "members", 0, "content", "name"),
			("preproc_defined", "members", 1, "members", 1, "name"),
			("_preproc_expression", "members", 0, "name"),
			("primitive_type", "content", "members", 3, "value"),
			("sized_type_specifier", "type"),
			("storage_class_specifier", "type"),
			("type_specifier", "type"),
			("macro_type_specifier", "content", "members", 0, "name"),
			("macro_type_specifier", "content", "members", 2, "content", "name"),
			("type_qualifier", "members", 6, "value"),
			("preproc_if_in_enumerator_list", "content", "members", 3, "content", "members", 1, "value"),
			("preproc_else_in_enumerator_list_no_comma", "content", "members", 1, "content", "name"),
			("enumerator_list", "members", 2, "members", 0, "members", 0, "members", 1, "value"),
			("declaration", "members", 1, "members", 0, "name"),
			("init_declarator", "members", 0, "name"),
			("_top_level_item", "type"),
			("_old_style_parameter_list", "members", 0, "value")
		),
		"cpp": (
			("optional_parameter_declaration", "members", 1, "content", "members", 0, "members", 1, "name"),
			("optional_parameter_declaration", "members", 3, "content", "name"),
			("new_expression", "content", "members", 4, "content", "members", 0, "name"),
			("abstract_pointer_declarator", "content", "content", "members", 3, "content", "members", 0, "name"),
			("qualified_identifier", "members", 0, "name"),
			("preproc_params", "members", 0, "content", "value"),
			("primitive_type", "content", "members", 3, "value"),
			("type_qualifier", "type"),
			("pointer_expression", "value"),
			("pointer_expression", "content", "members", 0, "name"),
			("pointer_expression", "content", "members", 1, "content", "name"),
			("update_expression", "content", "members", 0, "members", 1, "name"),
			("update_expression", "content", "members", 1, "members", 1, "content", "members", 1, "value"),
			("_expression_not_binary", "type"),
			("_declaration_modifiers", "members", 0, "members", 3, "name"),
			("_declaration_specifiers", "type"),
			("_declaration_specifiers", "content", "members", 0, "content", "name"),
			("_declaration_specifiers", "content", "members", 1, "name"),
			("_declaration_specifiers", "content", "members", 2, "type"),
			("bitfield_clause", "members", 0, "value"),
			("bitfield_clause", "members", 1, "name"),
			("class_specifier", "members", 0, "value"),
			("enum_specifier", "type"),
			("enum_specifier", "content", "members", 1, "members", 0, "type"),
			("enum_specifier", "content", "members", 2, "members", 0, "members", 1, "members", 0, "name"),
			("enum_specifier", "content", "members", 2, "members", 1, "content", "name"),
			("field_declaration", "members", 1, "members", 0, "members", 0, "members", 0, "name"),
			("field_declaration", "members", 1, "members", 0, "members", 1, "content", "members", 0, "value"),
			("struct_specifier", "members", 1, "name"),
			("union_specifier", "type"),
			("template_instantiation", "value"),
			("template_instantiation", "content", "members", 0, "members", 0, "value"),
			("template_instantiation", "content", "members", 2, "members", 0, "name"),
			("template_instantiation", "content", "members", 3, "name"),
			("template_instantiation", "content", "members", 3, "content", "name"),
			("template_instantiation", "content", "members", 4, "value"),
			("preproc_argument_list", "members", 1, "members", 0, "members", 1, "content", "members", 1, "name"),
			("field_expression", "members", 0, "content", "members", 1, "content", "members", 1, "value"),
			("operator_name", "value"),
			("throw_statement", "members", 1, "members", 0, "name"),
			("co_return_statement", "members", 1, "members", 0, "name"),
			("assignment_expression", "value"),
			("preproc_defined", "members", 0, "content", "members", 2, "name"),
			("operator_cast_definition", "members", 2, "members", 0, "name"),
			("delete_method_clause", "members", 1, "value"),
			("constructor_or_destructor_definition", "members", 2, "members", 4, "name"),
			("_function_postfix", "type"),
			("_string", "type"),
			("template_function", "members", 0, "name"),
			("variadic_parameter_declaration", "members", 0, "name"),
			("parameter_list", "members", 0, "value"),
			("template_template_parameter_declaration", "members", 2, "members", 2, "name")
		),
		"c-sharp": (
			("_case_expression", "content", "name"),
			("_collection_items", "members", 0, "members", 0, "content", "members", 0, "name"),
			("_complex_invocation_expression", "content", "members", 0, "name"),
			("_for_statement_initializer", "members", 1, "content", "name"),
			("_foreach_target", "members", 1, "content", "content", "content", "name"),
			("_function_body", "members", 1, "members", 0, "content", "name"),
			("_initializer_items", "members", 0, "members", 0, "content", "members", 0, "name"),
			("_list_pattern_body", "members", 1, "members", 0, "members", 0, "members", 0, "members", 0, "name"),
			("_parenthesized_pattern_with_designation", "members", 1, "name"),
			("_preproc_directive", "members", 0, "members", 1, "members", 0, "name"),
			("_preproc_expression", "members", 0, "name"),
			("_qualified_generic_name", "content", "members", 2, "content", "name"),
			("_range_tail", "content", "members", 1, "members", 0, "name"),
			("_switch_expression_body", "members", 1, "members", 0, "members", 1, "content", "members", 1, "name"),
			("_switch_expression_body", "members", 2, "members", 0, "value"),
			("_switch_expression_body", "type"),
			("_tight_binary_expression", "members", 0, "content", "members", 0, "content", "name"),
			("_top_level_item_no_statement", "type"),
			("_var_deconstruction", "members", 0, "content", "name"),
			("_var_deconstruction_assignment", "content", "members", 0, "content", "content", "name"),
			("_variable_designation", "content", "members", 2, "content", "name"),
			("argument_list", "members", 1, "members", 0, "members", 1, "content", "members", 1, "name"),
			("argument_list", "type"),
			("attribute_argument_list", "content", "members", 1, "members", 0, "members", 1, "content", "members", 1, "name"),
			("attribute_argument_list", "content", "type"),
			("comment", "content", "members", 0, "members", 1, "members", 0, "members", 0, "value"),
			("compilation_unit", "members", 0, "members", 0, "name"),
			("conditional_access_expression", "members", 0, "members", 0, "content", "members", 0, "content", "name"),
			("conditional_access_expression", "members", 1, "members", 0, "content", "members", 0, "content", "name"),
			("constant_pattern", "members", 0, "content", "content", "name"),
			("constant_pattern", "members", 1, "content", "content", "name"),
			("constant_pattern", "members", 4, "content", "content", "name"),
			("constant_pattern", "members", 6, "value"),
			("constant_pattern", "members", 7, "name"),
			("declaration", "type"),
			("declaration_pattern", "content", "members", 1, "name"),
			("enum_member_declaration_list", "members", 1, "members", 0, "members", 1, "content", "members", 1, "name"),
			("enum_member_declaration_list", "members", 2, "members", 0, "value"),
			("enum_member_declaration_list", "type"),
			("expression_statement", "members", 0, "members", 2, "content", "name"),
			("file_scoped_namespace_declaration", "members", 1, "content", "name"),
			("generic_name", "type"),
			("if_statement", "content", "members", 3, "members", 0, "members", 0, "members", 1, "content", "name"),
			("ignored_directive", "members", 2, "name"),
			("interpolation_format_clause", "members", 1, "members", 0, "members", 0, "name"),
			("is_pattern_expression", "members", 1, "content", "members", 2, "content", "members", 0, "content", "name"),
			("local_declaration_statement", "members", 3, "name"),
			("parenthesized_pattern", "members", 1, "name"),
			("pattern", "members", 10, "name"),
			("pattern", "members", 11, "name"),
			("pattern", "members", 6, "name"),
			("pattern", "members", 7, "content", "content", "name"),
			(
				"positional_pattern_clause",
				"content",
				"members",
				1,
				"members",
				0,
				"members",
				0,
				"members",
				1,
				"content",
				"members",
				1,
				"name"
			),
			("preproc_define", "members", 1, "name"),
			("preproc_define", "members", 2, "name"),
			("preproc_parenthesized_expression", "members", 2, "members", 1, "name"),
			("preproc_undef", "members", 1, "name"),
			("preproc_undef", "members", 2, "name"),
			("range_expression", "members", 0, "content", "members", 0, "name"),
			("range_expression", "members", 1, "content", "content", "name"),
			("relational_pattern", "content", "members", 0, "members", 1, "name"),
			("return_statement", "members", 1, "name"),
			("slice_pattern", "members", 1, "content", "members", 1, "name"),
			("statement", "content", "type"),
			("string_literal_encoding", "content", "type"),
			("subpattern", "content", "content", "members", 0, "members", 0, "members", 0, "members", 0, "name"),
			("subpattern", "content", "content", "members", 1, "name"),
			("var_pattern", "members", 1, "name"),
			("verbatim_string_literal", "members", 2, "content", "value"),
			("when_clause", "members", 1, "name")
		),
		"java": (
			("spread_parameter", "members", 2, "value"),
			("spread_parameter", "members", 3, "content", "name"),
			("record_pattern", "members", 0, "members", 2, "name"),
			("record_pattern_component", "members", 1, "members", 0, "name"),
			("constructor_body", "members", 1, "members", 0, "name"),
			("import_declaration", "members", 2, "name"),
			("switch_label", "members", 0, "members", 1, "members", 0, "name"),
			("instanceof_expression", "content", "members", 2, "members", 0, "value")
		),
		"go": (
			("const_declaration", "members", 0, "value"),
			("const_declaration", "members", 1, "members", 1, "members", 1, "content", "members", 0, "name"),
			("var_spec_list", "members", 1, "content", "members", 0, "name"),
			("var_spec_list", "members", 2, "value"),
			("_statement", "type"),
			("empty_statement", "value"),
			("statement_list", "members", 0, "members", 0, "name"),
			("argument_list", "members", 1, "members", 0, "members", 0, "members", 1, "name"),
			("special_argument_list", "members", 1, "members", 0, "members", 0, "name")
		),
		"rust": (
			("macro_invocation", "members", 0, "content", "members", 2, "name"),
			("field_pattern", "members", 1, "members", 0, "name"),
			("range_expression", "type"),
			("range_expression", "content", "members", 0, "members", 1, "members", 1, "value"),
			("range_expression", "content", "members", 2, "members", 0, "value"),
			("_expression", "members", 1, "name"),
			("closure_expression", "content", "members", 4, "members", 1, "content", "members", 0, "name"),
			("let_condition", "members", 3, "content", "content", "name"),
			("struct_expression", "type"),
			("struct_expression", "members", 0, "name"),
			("struct_expression", "members", 1, "content", "name"),
			("_reserved_identifier", "value"),
			("associated_type", "members", 0, "value"),
			("type_item", "members", 1, "value"),
			("impl_item", "members", 1, "value"),
			("foreign_mod_item", "members", 1, "name"),
			("trait_bounds", "members", 1, "type"),
			("type_parameters", "content", "members", 1, "type"),
			("for_lifetimes", "members", 2, "type"),
			("type_arguments", "members", 1, "members", 0, "type"),
			("type_binding", "members", 3, "content", "name"),
			("generic_type", "content", "members", 1, "name"),
			("field_declaration", "members", 2, "value"),
			("field_initializer_list", "members", 2, "members", 0, "value"),
			("remaining_field_pattern", "value"),
			("_pattern", "type"),
			("macro_definition", "members", 1, "content", "members", 0, "name"),
			("token_tree_pattern", "members", 0, "members", 0, "value"),
			("token_tree", "members", 2, "members", 0, "value"),
			("_non_special_token", "members", 7, "content", "content", "type"),
			("integer_literal", "content", "members", 1, "members", 0, "type"),
			("char_literal", "content", "members", 3, "value"),
			("closure_parameters", "members", 0, "value"),
			("reference_expression", "content", "members", 0, "value"),
			("reference_pattern", "members", 0, "value"),
			("reference_type", "members", 0, "value"),
			("self_parameter", "members", 0, "members", 0, "value"),
			("bracketed_type", "members", 0, "value"),
			("type_parameters", "content", "members", 0, "value"),
			("delim_token_tree", "members", 2, "members", 0, "value"),
			("_statement", "members", 1, "name"),
			("_declaration_statement", "members", 1, "name"),
			("source_file", "members", 1, "content", "name")
		),
		"kotlin": (
			("_interpolation", "members", 1, "members", 1, "content", "name"),
			("simple_identifier", "members", 0, "name"),
			("_lexical_identifier", "members", 0, "name"),
			("_statement", "members", 3, "members", 1, "members", 1, "name"),
			("_statement", "members", 4, "content", "name"),
			("_annotated_statement", "members", 0, "name"),
			("_annotated_statement", "members", 1, "members", 0, "name"),
			("constructor_invocation", "type"),
			("constructor_invocation", "members", 0, "name"),
			("constructor_invocation", "members", 1, "name"),
			("_primary_expression", "members", 1, "members", 1, "members", 0, "name"),
			("navigation_suffix", "members", 2, "members", 0, "members", 1, "members", 0, "name"),
			("navigation_suffix", "members", 2, "members", 3, "members", 1, "members", 0, "name"),
			("_block", "content", "members", 0, "value"),
			("class_body", "members", 0, "value"),
			("enum_class_body", "members", 0, "value"),
			("destructuring_declaration", "content", "members", 1, "content", "name"),
			("_multi_variable_declaration_expr", "members", 1, "members", 1, "members", 0, "content", "name"),
			("_positional_destructuring_entry", "content", "members", 0, "type"),
			("_postfix_unary_expression", "members", 1, "content", "name"),
			("directly_assignable_expression", "content", "members", 0, "name"),
			("_primary_expression", "type"),
			("_primary_expression", "members", 11, "name"),
			("prefix_expression", "members", 0, "content", "members", 0, "name"),
			("assignment", "members", 0, "content", "members", 0, "name"),
			("delegation_specifier", "content", "members", 3, "name"),
			("delegation_specifier", "content", "members", 4, "members", 1, "name"),
			("delegation_specifier", "content", "members", 5, "members", 0, "value"),
			("explicit_delegation", "members", 0, "members", 1, "name"),
			("_expression", "members", 0, "name"),
			("_unary_expression", "members", 1, "name"),
			("navigation_suffix", "members", 0, "members", 0, "name"),
			("navigation_suffix", "members", 1, "name"),
			("_postfix_unary_suffix", "members", 1, "name"),
			("call_suffix", "content", "members", 0, "members", 0, "name"),
			("_call_suffix_no_trailing_lambda", "members", 0, "members", 0, "name"),
			("_expression_no_trailing_lambda", "members", 2, "name"),
			("_expression_no_trailing_lambda", "members", 16, "name"),
			("postfix_expression", "content", "members", 0, "name"),
			("indexing_expression", "content", "members", 0, "name"),
			("navigation_expression", "content", "members", 0, "name"),
			("call_expression", "content", "members", 0, "name"),
			("call_expression_no_trailing_lambda", "content", "members", 0, "name"),
			("_generic_call_expression", "content", "content", "members", 0, "name"),
			("_generic_call_expression_no_trailing_lambda", "content", "content", "members", 1, "value"),
			("when_entry", "members", 3, "members", 0, "name"),
			("if_expression", "content", "members", 4, "members", 1, "members", 3, "members", 1, "value"),
			("if_expression", "content", "members", 4, "members", 2, "value"),
			("while_statement", "members", 4, "members", 0, "value"),
			("for_statement", "content", "members", 7, "members", 0, "name"),
			("package_header", "members", 3, "name"),
			("import_header", "members", 3, "name"),
			("_single_annotation", "members", 0, "value"),
			("_multi_annotation", "members", 0, "value"),
			("file_annotation", "members", 0, "content", "members", 0, "value"),
			("file_annotation", "members", 1, "content", "members", 0, "value")
		),
		"swift": (
			("_escaped_identifier", "value"),
			("_condition_value", "members", 0, "name"),
			("_if_let_binding", "members", 0, "type"),
			("_case_pattern", "members", 2, "name"),
			("_expression", "content", "members", 5, "name"),
			("control_transfer_statement", "members", 1, "content", "members", 0, "name"),
			("super_expression", "value"),
			("_condition_await_on_name", "content", "members", 1, "content", "members", 2, "name"),
			("_condition_name", "content", "members", 1, "name"),
			("_modifierless_class_declaration", "content", "members", 0, "members", 1, "content", "value"),
			("type_arguments", "type"),
			("type_arguments", "content", "value"),
			("type_arguments", "content", "content", "members", 0, "value"),
			("tuple_expression", "content", "members", 1, "members", 0, "members", 0, "members", 1, "name"),
			("array_literal", "members", 1, "members", 0, "members", 0, "name"),
			("array_literal", "members", 1, "members", 0, "members", 1, "content", "members", 1, "name"),
			("_dictionary_literal_item", "members", 0, "name"),
			("_dictionary_literal_item", "members", 2, "name"),
			("_attribute_argument", "members", 0, "members", 2, "name"),
			("_attribute_argument", "members", 1, "name"),
			("tuple_expression", "content", "members", 1, "members", 0, "members", 1, "content", "members", 1, "members", 1, "name"),
			("value_argument", "content", "members", 1, "members", 1, "members", 1, "content", "name"),
			("tuple_expression", "content", "members", 1, "members", 1, "type"),
			("regex_literal", "type"),
			("regex_literal", "members", 0, "name"),
			("type_modifiers", "content", "name"),
			("_multiplicative_operator", "members", 1, "content", "content", "value"),
			("_prefix_unary_operator", "content", "type"),
			("_operator_prefix_expression", "content", "members", 0, "name"),
			("prefix_expression", "content", "members", 0, "content", "name"),
			("_direct_or_indirect_binding", "members", 0, "members", 1, "members", 1, "members", 1, "name"),
			("lambda_parameter", "members", 0, "members", 2, "content", "members", 4, "content", "name"),
			("_possibly_implicitly_unwrapped_type", "members", 1, "members", 0, "type"),
			("bang", "members", 0, "name"),
			("precedence_group_attribute", "members", 2, "members", 0, "name"),
			("_type_name", "members", 0, "name"),
			("_word", "value"),
			("_type_name", "members", 3, "content", "members", 1, "value"),
			("_compilation_condition", "content", "members", 2, "members", 3, "type"),
			("_compilation_condition", "content", "members", 4, "members", 2, "type"),
			("_compilation_condition", "content", "members", 9, "members", 0, "value"),
			("_local_declaration", "type"),
			("member_modifier", "members", 3, "content", "members", 0, "value"),
			("_locally_permitted_modifier", "type"),
			("_contextual_simple_identifier", "type"),
			("_optionally_valueful_control_keyword", "members", 1, "value"),
			("_expression", "content", "members", 10, "value"),
			("_expression", "content", "members", 10, "content", "members", 1, "content", "name"),
			("_case_pattern", "members", 3, "name"),
			("directive", "value"),
			("_locally_permitted_modifiers", "content", "members", 0, "members", 0, "name"),
			("call_expression", "members", 0, "content", "value"),
			("call_expression", "members", 2, "content", "value"),
			("for_statement", "content", "members", 4, "content", "content", "name"),
			("switch_entry", "members", 0, "members", 0, "name"),
			("_expression", "type"),
			("try_expression", "type"),
			("await_expression", "content", "members", 0, "type"),
			("call_suffix", "content", "members", 2, "value"),
			("_pack_expansion_before_body", "members", 1, "name"),
			("unsafe_expression", "content", "type"),
			("if_statement", "content", "members", 1, "members", 0, "content", "name"),
			("while_statement", "content", "members", 1, "members", 1, "content", "members", 0, "value"),
			("switch_statement", "content", "members", 1, "content", "members", 1, "name"),
			("_for_statement_collection", "members", 1, "content", "name"),
			("where_clause", "content", "members", 1, "name"),
			("statement_label", "content", "members", 0, "value"),
			("_braced_statement_and_directive", "members", 0, "members", 0, "name"),
			("_labeled_statement", "members", 0, "members", 0, "name"),
			("computed_property", "members", 1, "members", 1, "members", 0, "content", "members", 2, "name"),
			("consume_expression", "content", "members", 1, "name"),
			("function_type", "members", 0, "content", "members", 0, "name"),
			("ownership_modifier", "members", 2, "value"),
			("visibility_modifier", "members", 1, "type"),
			("_navigable_type_expression", "members", 1, "name"),
			("constructor_expression", "content", "members", 0, "members", 1, "name"),
			("_parameter_ownership_modifier", "members", 2, "value"),
			("getter_specifier", "members", 0, "members", 0, "name"),
			("setter_specifier", "members", 0, "members", 0, "name"),
			("modify_specifier", "members", 0, "members", 0, "name"),
			("willset_clause", "members", 0, "members", 0, "name"),
			("didset_clause", "members", 0, "members", 0, "name")
		),
		"php": (
			("_dereferencable_subscript_expression", "members", 0, "name"),
			("_dereferencable_subscript_expression", "members", 1, "members", 0, "value"),
			("_dereferencable_subscript_expression", "members", 1, "members", 1, "members", 0, "name"),
			("_dereferencable_subscript_expression", "members", 1, "members", 2, "value"),
			("_variable", "type"),
			("php_tag", "value"),
			("comment", "content", "members", 0, "members", 0, "members", 1, "value"),
			("comment", "content", "members", 1, "value"),
			("expression_statement", "members", 0, "name"),
			("exit_statement", "type"),
			("exit_statement", "members", 0, "value"),
			("exit_statement", "members", 2, "name"),
			("text", "content", "type"),
			("heredoc_body", "members", 1, "content", "content", "members", 0, "content", "name"),
			("_argument_name", "members", 0, "content", "content", "type"),
			("_argument_name", "members", 1, "value"),
			("_list_destructing", "members", 0, "content", "value")
		),
		"javascript": (
			("_jsx_child", "members", 1, "name"),
			("_jsx_string", "members", 0, "members", 1, "content", "members", 0, "content", "name"),
			("_reserved_identifier", "type"),
			("_jsx_identifier", "members", 0, "value"),
			("_jsx_identifier", "members", 1, "name"),
			("nested_identifier", "content", "members", 0, "content", "members", 0, "name"),
			("nested_identifier", "content", "members", 1, "value"),
			("nested_identifier", "content", "members", 2, "content", "value"),
			("decorator", "members", 1, "type"),
			("member_expression", "content", "members", 2, "content", "members", 0, "name"),
			("decorator_member_expression", "content", "members", 2, "content", "value"),
			("template_string", "members", 1, "type"),
			("field_definition", "members", 2, "name"),
			("arguments", "members", 1, "members", 0, "members", 1, "content", "members", 0, "value"),
			("object", "content", "members", 1, "members", 0, "members", 0, "type"),
			("object_pattern", "content", "members", 1, "members", 0, "members", 1, "type"),
			("unescaped_double_jsx_string_fragment", "content", "content", "value"),
			("unescaped_single_jsx_string_fragment", "content", "content", "value"),
			("jsx_self_closing_element", "members", 3, "value"),
			("jsx_closing_element", "members", 0, "value"),
			("update_expression", "content", "members", 0, "members", 1, "name"),
			("arrow_function", "members", 3, "content", "members", 1, "name"),
			("export_statement", "members", 1, "members", 2, "members", 1, "members", 1, "members", 1, "members", 0, "content", "name"),
			("import_statement", "members", 2, "members", 0, "name")
		),
		"typescript": (
			("_jsx_child", "members", 1, "name"),
			("_jsx_string", "members", 1, "members", 1, "content", "members", 1, "name"),
			("_reserved_identifier", "type"),
			("_property_name", "members", 0, "value"),
			("_type_query_call_expression", "members", 0, "content", "members", 0, "name"),
			("_type_query_call_expression", "members", 0, "content", "members", 2, "content", "name"),
			("_type_query_call_expression", "members", 1, "content", "name"),
			("_type_query_instantiation_expression", "members", 0, "name"),
			("_type_query_member_expression", "members", 0, "name"),
			("_type_query_member_expression", "members", 1, "members", 1, "value"),
			("_type_query_subscript_expression", "members", 0, "content", "type"),
			("_type_query_subscript_expression", "members", 1, "members", 0, "value"),
			("type_query", "content", "members", 0, "value"),
			("type_query", "content", "members", 1, "type"),
			("assignment_expression", "content", "members", 0, "members", 0, "value"),
			("assignment_expression", "content", "members", 1, "name"),
			("assignment_expression", "content", "members", 1, "content", "members", 1, "name"),
			("pattern", "content", "members", 0, "name"),
			("rest_pattern", "content", "members", 0, "value"),
			("rest_pattern", "content", "members", 1, "name"),
			("mapped_type_clause", "members", 0, "content", "name"),
			("class_body", "members", 1, "content", "members", 3, "members", 0, "members", 3, "name"),
			("call_expression", "members", 1, "content", "members", 1, "content", "name"),
			("export_statement", "members", 1, "members", 2, "name"),
			("template_string", "members", 1, "type"),
			("instantiation_expression", "value"),
			("type", "members", 5, "value"),
			("generic_type", "content", "members", 0, "name"),
			("public_field_definition", "members", 2, "type"),
			("decorator", "members", 1, "members", 3, "value"),
			("decorator_member_expression", "content", "members", 2, "content", "type"),
			("union_type", "content", "members", 1, "value"),
			("non_null_expression", "value"),
			("as_expression", "value"),
			("type_assertion", "value"),
			("type_parameter", "members", 0, "members", 0, "value"),
			("property_signature", "members", 4, "content", "name"),
			("method_signature", "members", 7, "type"),
			("public_field_definition", "members", 1, "members", 0, "type"),
			("index_signature", "members", 2, "members", 1, "name"),
			("update_expression", "content", "members", 0, "members", 1, "name"),
			("arrow_function", "members", 3, "content", "members", 1, "name"),
			(
				"export_statement",
				"members",
				0,
				"members",
				1,
				"members",
				2,
				"members",
				1,
				"members",
				1,
				"members",
				1,
				"members",
				0,
				"content",
				"name"
			),
			("import_statement", "members", 2, "members", 1, "name"),
			("variable_declarator", "members", 1, "content", "members", 0, "content", "name"),
			("_for_header", "members", 1, "members", 2, "members", 1, "content", "members", 0, "name"),
			("type_alias_declaration", "members", 1, "content", "name"),
			("_module", "content", "members", 1, "content", "type"),
			("arrow_function", "members", 1, "members", 1, "name")
		),
		"tsx": (
			("_reserved_identifier", "type"),
			("_property_name", "members", 0, "value"),
			("_type_query_call_expression", "members", 0, "content", "members", 0, "name"),
			("_type_query_call_expression", "members", 0, "content", "members", 2, "content", "name"),
			("_type_query_call_expression", "members", 1, "content", "name"),
			("_type_query_instantiation_expression", "members", 0, "name"),
			("_type_query_member_expression", "members", 0, "name"),
			("_type_query_member_expression", "members", 1, "members", 1, "value"),
			("_type_query_subscript_expression", "members", 0, "content", "type"),
			("_type_query_subscript_expression", "members", 1, "members", 0, "value"),
			("type_query", "content", "members", 0, "value"),
			("type_query", "content", "members", 1, "type"),
			("assignment_expression", "content", "members", 0, "members", 1, "type"),
			("assignment_expression", "content", "members", 1, "content", "members", 0, "name"),
			("assignment_expression", "content", "members", 2, "value"),
			("pattern", "value"),
			("rest_pattern", "value"),
			("rest_pattern", "content", "members", 1, "type"),
			("mapped_type_clause", "members", 1, "value"),
			("class_body", "members", 1, "content", "members", 3, "members", 1, "members", 0, "name"),
			("call_expression", "members", 0, "content", "members", 1, "content", "members", 0, "name"),
			("namespace_export", "members", 1, "value"),
			("call_expression", "members", 1, "content", "members", 0, "content", "members", 1, "name"),
			("instantiation_expression", "content", "members", 0, "name"),
			("type", "members", 6, "content", "value"),
			("decorator", "members", 1, "members", 3, "content", "name"),
			("member_expression", "content", "members", 2, "content", "type"),
			("intersection_type", "content", "members", 1, "value"),
			("non_null_expression", "content", "members", 1, "value"),
			("satisfies_expression", "type"),
			("jsx_self_closing_element", "content", "members", 1, "value")
		),
		"ruby": (
			("_call", "type"),
			("_chained_command_call", "members", 2, "name"),
			("_method_name", "members", 0, "name"),
			("setter", "members", 0, "name"),
			("keyword_parameter", "content", "members", 0, "content", "name"),
			("keyword_pattern", "content", "members", 0, "content", "members", 0, "value"),
			("_body_statement", "members", 1, "members", 1, "type"),
			("case", "members", 3, "content", "name"),
			("_lhs", "content", "members", 0, "name"),
			("_lhs", "content", "members", 4, "name"),
			("_variable", "content", "members", 4, "name"),
			("singleton_method", "members", 1, "members", 0, "members", 0, "content", "name"),
			("return", "content", "members", 0, "value"),
			("break", "content", "members", 1, "members", 0, "name"),
			("next", "content", "type"),
			("method", "members", 1, "name"),
			("_call_operator", "members", 2, "type"),
			("_call", "content", "members", 1, "content", "name"),
			("_call", "content", "members", 2, "content", "members", 2, "name"),
			("assignment", "content", "members", 0, "members", 0, "name"),
			("_method_rest", "members", 1, "members", 1, "members", 0, "name"),
			("_method_rest", "members", 1, "members", 2, "members", 0, "members", 0, "name"),
			("heredoc_body", "members", 0, "name"),
			("heredoc_body", "members", 1, "content", "members", 1, "name")
		),
		"python": (
			("exec_statement", "members", 1, "name"),
			("exec_statement", "members", 1, "content", "type"),
			("type_alias_statement", "value"),
			("type_alias_statement", "content", "members", 1, "content", "name"),
			("except_clause", "members", 2, "members", 0, "members", 0, "members", 1, "members", 0, "members", 0, "value"),
			("except_clause", "members", 2, "members", 0, "members", 1, "members", 1, "type"),
			("primary_expression", "members", 25, "content", "name"),
			("subscript", "content", "members", 2, "members", 0, "content", "members", 0, "name"),
			("subscript", "content", "members", 2, "members", 1, "content", "members", 1, "content", "members", 0, "name"),
			("type", "members", 0, "value"),
			("_expressions", "members", 0, "name"),
			("_right_hand_side", "members", 4, "name"),
			("_f_expression", "members", 2, "name"),
			("tuple", "members", 1, "members", 0, "name"),
			("_collection_elements", "members", 0, "members", 0, "type")
		),
		"html": (
			("_node", "type"),
			("text", "type"),
			("script_start_tag", "members", 3, "value"),
			("start_tag", "members", 3, "value"),
			("style_start_tag", "members", 3, "value"),
			("script_element", "members", 2, "name"),
			("style_element", "members", 2, "name"),
			("document", "content", "name"),
			("erroneous_end_tag", "members", 1, "name")
		),
		"scss": (
			("color_value", "members", 1, "content", "value"),
			("for_statement", "members", 3, "content", "name"),
			("for_statement", "members", 4, "value"),
			("binary_query", "content", "members", 2, "name"),
			("parenthesized_query", "members", 1, "name"),
			("unary_query", "content", "members", 1, "name"),
			("declaration", "members", 3, "content", "members", 0, "members", 0, "value"),
			("last_declaration", "content", "members", 3, "content", "members", 0, "members", 0, "value"),
			("keyframes_statement", "members", 1, "value"),
			("keyframe_block_list", "members", 1, "content", "name"),
			("keyframe_block", "members", 0, "type"),
			("keyframe_block", "members", 0, "members", 0, "name"),
			("attribute_selector", "members", 2, "content", "members", 0, "name"),
			("declaration", "members", 4, "type"),
			("last_declaration", "content", "members", 4, "members", 0, "name"),
			("child_selector", "content", "members", 0, "name"),
			("parameters", "members", 1, "members", 0, "name"),
			("_block_item", "type"),
			("_concatenated_identifier", "members", 1, "members", 1, "content", "members", 0, "name"),
			("_query", "type"),
			("at_keyword", "type"),
			("call_expression", "members", 0, "content", "members", 0, "name"),
			("postcss_statement", "content", "members", 1, "content", "name"),
			("attribute_selector", "members", 3, "members", 0, "members", 1, "name"),
			("block", "members", 2, "members", 0, "value"),
			("rule_set", "members", 0, "name"),
			("stylesheet", "content", "name"),
			("block", "members", 2, "members", 0, "content", "name"),
			("charset_statement", "members", 2, "value"),
			("debug_statement", "members", 2, "value"),
			("error_statement", "members", 2, "value"),
			("extend_statement", "members", 2, "value"),
			("forward_statement", "members", 2, "value"),
			("import_statement", "members", 3, "value"),
			("include_statement", "members", 3, "members", 1, "value"),
			("namespace_statement", "members", 3, "value"),
			("postcss_statement", "value"),
			("postcss_statement", "content", "members", 2, "value"),
			("return_statement", "members", 2, "value"),
			("use_statement", "members", 2, "value"),
			("warn_statement", "members", 2, "value"),
			("at_rule", "members", 2, "members", 0, "value"),
			("selectors", "type"),
			("pseudo_element_arguments", "members", 2, "value"),
			("selector_query", "members", 0, "value")
		)
	}
	count: int = 0
	with (
		tempfile.TemporaryDirectory(prefix="grammar-shapes-", dir=work_dir) as temporary,
		subprocess.Popen(
			["node", "--input-type=module", "--eval", PREPARATION_RUNNER],
			stdin=subprocess.PIPE,
			stdout=subprocess.PIPE,
			encoding="UTF-8"
		) as node
	):
		base: pathlib.Path = pathlib.Path(temporary)
		for name, (relative, prepare) in GRAMMARS.items():
			original: pathlib.Path = source_dir / "vendor" / ("tree-sitter-" + relative) / "grammar.json"
			script: pathlib.Path = source_dir / "tools" / prepare
			for idx, route in enumerate(((),) + mutations[name]):
				grammar: dict = json.loads(original.read_text(encoding="UTF-8"))
				if route:
					rule: dict|list = grammar["rules"]
					for part in route[:-1]:
						rule = rule[part]
					rule[route[-1]] = "unexpected_shape"
				src: pathlib.Path = base / f"{name}-{idx}.json"
				output: pathlib.Path = base / f"{name}-{idx}"
				src.write_text(json.dumps(grammar), encoding="UTF-8")
				failure: str = prepare_grammar(node, script, src, output)
				if not route:
					if failure or not (output / "grammar.json").is_file():
						raise RuntimeError(f"valid grammar rejected: {name}: {failure}")
				elif "Grammar shape mismatch" not in failure or output.exists():
					raise RuntimeError(f"changed grammar shape accepted or written: {name}: {route}: {failure}")
				else:
					count += 1
		# 外部スキャナーも同じ入口で検査し，文法だけを書いて成功としない
		scanner_src: pathlib.Path = source_dir / "vendor/tree-sitter-scss/src/scanner.c"
		scanner: str = scanner_src.read_text(encoding="UTF-8")
		# 原文の改行に依らず全ての形式と変異を渡し，Windows でも同じバイト列を検査する
		for variant in range(4):
			for idx, needle in enumerate(
				("", "CONCAT,", "static inline void skip", "for (;;) {", "while (lexer->lookahead != ';'", "return false;\n}", "duplicate")
			):
				fixture: pathlib.Path = base / f"scss-scanner-{variant}-{idx}"
				fixture.mkdir()
				(fixture / "grammar.json").write_bytes((scanner_src.parent / "grammar.json").read_bytes())
				text: str = scanner + scanner if needle == "duplicate" else scanner.replace(needle, "changed_shape", 1) if needle else scanner
				if variant > 1:
					text = re.sub(r"(?m)^ +", "\t", text)
				if variant == 3:
					text = text.replace("for (;;) {", "for\t( ; ; )\n{")
					text = text.replace("static inline void skip", "static\tinline\nvoid skip")
				if variant % 2:
					text = text.replace("\n", "\r\n")
				(fixture / "scanner.c").write_bytes(text.encode("UTF-8"))
				output = fixture / "output"
				failure = prepare_grammar(node, source_dir / "tools/PrepareScss.mjs", fixture / "grammar.json", output)
				if not needle:
					if failure or not (output / "grammar.json").is_file() or not (output / "scanner.c").is_file():
						raise RuntimeError(f"valid SCSS scanner rejected ({variant}): " + failure)
					generated: str = (output / "scanner.c").read_text(encoding="UTF-8")
					if (
						generated.count("|| IsSelectorBody(state, lexer, !is_enclosed, is_enclosed);") != 1 or
						generated.count("&& !IsSelectorBody(state, lexer, !is_enclosed, true)) {") != 1
					):
						raise RuntimeError(f"SCSS scanner replacement missing ({variant})")
				elif "SCSS scanner shape mismatch" not in failure or output.exists():
					raise RuntimeError(f"changed SCSS scanner accepted or written ({variant}): " + needle + ": " + failure)
				else:
					count += 1
		# C++ の枝の始まりと Kotlin の文境界も，元のスキャナーの全置換箇所を検査する
		for name, needles in (
			(
				"cpp",
				(
					"RAW_STRING_CONTENT };",
					"void *tree_sitter_cpp_external_scanner_create() {",
					"        return scan_raw_string_content(scanner, lexer);\n    }\n\n    return false;"
				)
			),
			(
				"kotlin",
				(
					"  EXPRESSION_END_HINT,",
					"  return valid_symbols[EXPRESSION_END_HINT] && !in_delegate &&",
					"  CALL_LAMBDA_HINT,",
					"      return brace_starts_statement(in_delegate, valid_symbols);",
					"    case '{': return !brace_starts_statement",
					"      case '+':",
					"static bool scan_automatic_semicolon(",
					"    if (lexer->lookahead == ';') {",
					"  if (sameline) {",
					"        return true;\n\n      default:\n",
					"        return scan_for_word(lexer, \"mport\", 5);",
					"  if (valid_symbols[DELEGATE_START_HINT] && !valid_symbols[STRING_CONTENT]) {",
					"      if (first_identifier) { memcpy(first_word, word, sizeof(word)); first_identifier = false; }"
				)
			),
			(
				"rust",
				(
					"static inline bool process_string(TSLexer *lexer) {",
					"    if (lexer->lookahead != 'u' &&",
					"    lexer->result_symbol = RAW_STRING_LITERAL_END;",
					"        lexer->result_symbol = STRING_CLOSE;",
					"process_left_forward_slash(BlockCommentProcessing *processing, char current) {",
					"process_left_asterisk(BlockCommentProcessing *processing, char current, TSLexer *lexer) {",
					"process_continuing(BlockCommentProcessing *processing, char current) {",
					"    char first = (char)lexer->lookahead;",
					"            first = (char)lexer->lookahead;"
				)
			),
			(
				"ruby",
				(
					"static inline bool is_iden_char(char c) {",
					"        if (lexer->lookahead == '<') {\n            advance(lexer);\n            if (lexer->lookahead != '<') {",
					"is_iden_char((char)lexer->lookahead)",
					"    char start = (char)lexer->lookahead;",
					"            if (strchr(",
					"static inline void scan_heredoc_word(TSLexer *lexer, Heredoc *heredoc) {",
					"array_push(&word, lexer->lookahead);",
					"            if (iswalnum(lexer->lookahead) || lexer->lookahead == '_') {",
					"                while (iswalnum(lexer->lookahead) || lexer->lookahead == '_') {",
					"        if (lexer->lookahead == *array_get(&heredoc->word, position_in_word) && look_for_heredoc_end) {",
					"    bool look_for_heredoc_end = true;",
					"static inline bool scan_whitespace(Scanner *scanner, TSLexer *lexer, const bool *valid_symbols) {",
					"                    scanner->open_heredocs.contents[0].started = true;",
					"            array_push(&scanner->open_heredocs, heredoc);",
					"    Heredoc *heredoc = array_get(&scanner->open_heredocs, 0);",
					"array_erase(&scanner->open_heredocs, 0);",
					"    bool stop_on_space = ",
					"            advance(lexer);\n            advance(lexer);\n",
					"            while (lexer->lookahead == ' ' || lexer->lookahead == '\\t') {",
					"            has_content = true;\n            position_in_word = 0;",
					"                look_for_heredoc_end = true;",
					"            if (heredoc->allows_interpolation && lexer->lookahead == '\\\\') {",
					"                if (scan_short_interpolation(lexer, has_content, HEREDOC_CONTENT)) {"
				)
			)
		):
			scanner_src = source_dir / f"vendor/tree-sitter-{name}/src/scanner.c"
			scanner = scanner_src.read_text(encoding="UTF-8")
			reference: tuple[bytes, bytes]|None = None
			# LF を基準に入力の改行をバイト列で固定し，全形式で生成物の一致と変異の拒否を確認する
			for variant, newline in enumerate(("\n", "\r\n", "\r")):
				for idx, needle in enumerate(("", *needles, "duplicate")):
					fixture = base / f"{name}-scanner-{variant}-{idx}"
					fixture.mkdir()
					(fixture / "grammar.json").write_bytes((scanner_src.parent / "grammar.json").read_bytes())
					text = scanner + scanner if needle == "duplicate" else scanner.replace(needle, "changed_shape", 1) if needle else scanner
					(fixture / "scanner.c").write_bytes(text.replace("\n", newline).encode("UTF-8"))
					output = fixture / "output"
					failure = prepare_grammar(node, source_dir / f"tools/Prepare{name.capitalize()}.mjs", fixture / "grammar.json", output)
					if not needle:
						if failure or not (output / "grammar.json").is_file() or not (output / "scanner.c").is_file():
							raise RuntimeError(f"valid {name} scanner rejected ({variant}): " + failure)
						generated_files: tuple[bytes, bytes] = (output / "grammar.json").read_bytes(), (output / "scanner.c").read_bytes()
						if any(b"\r" in content for content in generated_files):
							raise RuntimeError(f"{name} scanner output is not LF ({variant})")
						if reference is None:
							reference = generated_files
						elif generated_files != reference:
							raise RuntimeError(f"{name} scanner output depends on input newlines ({variant})")
					elif f"{name.capitalize()} scanner shape mismatch" not in failure or output.exists():
						raise RuntimeError(f"changed {name} scanner accepted or written ({variant}): " + needle + ": " + failure)
					else:
						count += 1
	# 正常な生成と，不一致の拒否を確認した件数の返戻
	return count

def verify_native_extensions(original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""ポインター・代入の左辺・識別子・ディレクティブ・修飾子・マクロ・属性・型引数・パターン・文字列・添字の受理と，既存の正常な木の保存を照合する
	入力の総長 L・解析量 P・S 式の総長 S に対して O(L+P+S)
	引数：
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		照合した入力の件数と失敗の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗した場合
	"""
	# 入力は独立に記述し，間接参照と後置更新の結合も固定した木で照合する
	cases: tuple[tuple[str, str, str], ...] = (
		(
			"java",
			"class Box { int alpha(int beta) { return switch(beta) { default: { yield -1; } }; } }",
			"(yield_statement (unary_expression"
		),
		(
			"java",
			"class Box { int alpha(int beta) { return switch(beta) { default: { yield +beta; } }; } }",
			"(yield_statement (unary_expression"
		),
		(
			"java",
			"class Box { int alpha(int beta) { return switch(beta) { default: { yield (-1); } }; } }",
			"(yield_statement (parenthesized_expression (unary_expression"
		),
		(
			"java",
			"class Box { int alpha(int beta) { return switch(beta) { default: { yield -(beta / 2); } }; } }",
			"(yield_statement (unary_expression operand: (parenthesized_expression (binary_expression"
		),
		("php", "<?php function alpha() { yield  from beta(); }\n", "(yield_expression "),
		("php", "<?php function alpha() { yield\tfrom beta(); }\n", "(yield_expression "),
		("php", "<?php function alpha() { yield\nfrom beta(); }\n", "(yield_expression "),
		("php", "<?php function alpha() { yield /* note */ from beta(); }\n", "(yield_expression "),
		(
			"php",
			"<?php function alpha() { $beta = YIELD  FROM gamma(); }\n",
			"(assignment_expression left: (variable_name (name)) right: (yield_expression "
		),
		("swift", "var alpha = Box() { didSet { beta() } }\n", "(didset_clause"),
		("swift", "var alpha = Box() { willSet(count) { beta() } }\n", "(willset_clause"),
		("c", "typedef struct Box { int alpha; };\n", "(type_definition type: (struct_specifier"),
		("c", "typedef enum Box { ALPHA };\n", "(type_definition type: (enum_specifier"),
		("cpp", "typedef struct Box { int alpha; };\n", "(type_definition type: (struct_specifier"),
		("cpp", "typedef enum Box { ALPHA };\n", "(type_definition type: (enum_specifier"),
		("cpp", "typedef class Box { int alpha; };\n", "(type_definition type: (class_specifier"),
		("cpp", "extern \"C\" struct Box;\n", "body: (declaration type: (struct_specifier"),
		("cpp", "extern \"C\" struct Box { int alpha; };\n", "body: (declaration type: (struct_specifier"),
		("cpp", "extern \"C\" class Box;\n", "body: (declaration type: (class_specifier"),
		("cpp", "extern \"C\" enum Box { ALPHA };\n", "body: (declaration type: (enum_specifier"),
		("cpp", "extern \"C\" enum class Box { ALPHA };\n", "body: (declaration type: (enum_specifier"),
		("cpp", "extern \"C\" namespace Box { int alpha; }\n", "body: (namespace_definition"),
		("cpp", "extern \"C\" namespace Box = Alpha;\n", "body: (namespace_alias_definition"),
		("cpp", "extern \"C\" typedef int Box;\n", "body: (type_definition"),
		("cpp", "extern \"C\" using Box = int;\n", "body: (alias_declaration"),
		("cpp", "extern \"C\" using namespace Box;\n", "body: (using_declaration"),
		("cpp", "extern \"C\" extern \"C++\" int alpha();\n", "body: (linkage_specification"),
		("cpp", "__attribute__((packed)) class Box { int alpha; };\n", "(class_specifier"),
		("cpp", "template<class T> __attribute__((packed)) class Box { int alpha; };\n", "(class_specifier"),
		("c-sharp", "unsafe class Box { int Alpha(int* count) { return *(int*)count; } }", "(prefix_unary_expression (cast_expression"),
		("c-sharp", "unsafe class Box { int Alpha() { return *Beta(); } }", "(prefix_unary_expression (invocation_expression"),
		(
			"c-sharp",
			"unsafe class Box { int Alpha(int* count) { return *++count; } }",
			"(prefix_unary_expression (prefix_unary_expression"
		),
		(
			"c-sharp",
			"unsafe class Box { void Alpha(int* count) { *count++ = 1; } }",
			"(prefix_unary_expression (postfix_unary_expression"
		),
		(
			"c-sharp",
			"unsafe class Box { int Alpha(int* count) { return *count--; } }",
			"(prefix_unary_expression (postfix_unary_expression"
		),
		("c-sharp", "unsafe class Box { int Alpha() { return *Beta()[0]; } }", "(prefix_unary_expression (element_access_expression"),
		(
			"c-sharp",
			"unsafe class Box { int Alpha(int* count) { return *count + 1; } }",
			"(binary_expression left: (prefix_unary_expression"
		),
		(
			"c-sharp",
			"unsafe class Box { int Alpha(int* count) { return *(count + 1); } }",
			"(prefix_unary_expression (parenthesized_expression (binary_expression"
		),
		(
			"c-sharp",
			"unsafe class Box { int Alpha(int* count) { return *count.alpha; } }",
			"(prefix_unary_expression (member_access_expression"
		),
		(
			"c-sharp",
			"unsafe class Box { int Alpha(int** count) { return *count[0]; } }",
			"(prefix_unary_expression (element_access_expression"
		),
		("c-sharp", "#pragma checksum \"alpha\\path.cs\" \"{00000000-0000-0000-0000-000000000000}\" \"00\"\n", "(preproc_pragma"),
		("c-sharp", "#line 1 \"alpha\\path.cs\"\nclass Box {}", "(preproc_line"),
		("c-sharp", "#line (1, 1) - (1, 2) \"alpha\\path.cs\"\nclass Box {}", "(preproc_line"),
		(
			"c-sharp",
			"unsafe class Box { void Alpha() { *Beta() = 1; } }",
			"(assignment_expression left: (prefix_unary_expression (invocation_expression"
		),
		(
			"c-sharp",
			"class Box { void Alpha(int beta) { Beta(ref beta) = 1; } }",
			"(assignment_expression left: (invocation_expression"
		),
		(
			"c-sharp",
			"class Box { void Alpha(int beta) { Beta(ref beta) += 1; } }",
			"(assignment_expression left: (invocation_expression"
		),
		("c-sharp", "class Box { void Alpha() { var with = 1; } }", "(variable_declarator name: (identifier)"),
		("c-sharp", "class Box { void Alpha(int required) { required++; } }", "(postfix_unary_expression (identifier))"),
		(
			"c-sharp",
			"class Box { string Alpha(int[] beta) { return $\"{beta?[0]:N2}\"; } }",
			"(element_binding_expression (argument (integer_literal)))) (interpolation_format_clause)"
		),
		(
			"c-sharp",
			"class Box { string Alpha(int[] beta) { return $\"{beta?[0]:Gamma:Delta}\"; } }",
			"(element_binding_expression (argument (integer_literal)))) (interpolation_format_clause)"
		),
		(
			"c-sharp",
			"class Box { string Alpha(int[] beta) { return $\"{gamma = beta?[0]:Delta<Epsilon>}\"; } }",
			"(element_binding_expression (argument (integer_literal))))) (interpolation_format_clause)"
		),
		(
			"c-sharp",
			"class Box { string Alpha(int beta) { return $\"{beta::Gamma.Delta}\"; } }",
			"(interpolation_brace) (identifier) (interpolation_format_clause)"
		),
		(
			"c-sharp",
			"class Box { void Alpha(object count) { switch(count) { case (Box)beta: break; } } }",
			"(switch_section (constant_pattern (cast_expression type: (identifier) value: (identifier)))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count) { return count is (Box)beta.Gamma; } }",
			"pattern: (constant_pattern (cast_expression type: (identifier) value: (member_access_expression"
		),
		(
			"c-sharp",
			"class Box { void Alpha(object count) { switch(count) { case (Box) when (beta): break; } } }",
			"(switch_section (parenthesized_pattern (constant_pattern (identifier))) (when_clause (parenthesized_expression (identifier)))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count) { return count is (int); } }",
			"pattern: (parenthesized_pattern (type_pattern type: (predefined_type)))"
		),
		(
			"c-sharp",
			"class Box { void Alpha(object count) { switch(count) { case (Box<int>[]) and Beta: break; } } }",
			"(and_pattern left: (parenthesized_pattern (type_pattern type: (array_type"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count) { return count is ((Box beta)) gamma; } }",
			"(recursive_pattern (parenthesized_pattern (declaration_pattern type: (identifier) name: (identifier))) name: (identifier))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count) { return count is global::Beta.Gamma delta; } }",
			"pattern: (declaration_pattern type: (qualified_name qualifier: (alias_qualified_name"
		),
		(
			"c-sharp",
			"class Box { void Alpha(object count) { switch(count) { case global::Beta.Gamma + 1: break; } } }",
			"(switch_section (constant_pattern (binary_expression left: (member_access_expression expression: (alias_qualified_name"
		),
		(
			"c-sharp",
			"#define ALPHA // beta\n#undef ALPHA\n",
			"(compilation_unit (preproc_define (preproc_arg) (comment)) (preproc_undef (preproc_arg)))"
		),
		(
			"c-sharp",
			"namespace Alpha {}\n;\nclass Box {} /* beta */ ;\n",
			"(compilation_unit (namespace_declaration name: (identifier) body: (declaration_list)) " +
			"(class_declaration name: (identifier) body: (declaration_list) (comment)))"
		),
		(
			"c-sharp",
			"class Box { int Alpha(int count) { return count is > 1 ? 1 : 0; } }",
			"(conditional_expression condition: (is_pattern_expression expression: (identifier) pattern: (relational_pattern (integer_literal)))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(int count) { return count is > 1 is bool; } }",
			"(is_expression left: (is_pattern_expression expression: (identifier) pattern: (relational_pattern (integer_literal)))"
		),
		(
			"c-sharp",
			"class Box { object Alpha(int count) { return count is > 1 as object; } }",
			"(as_expression left: (is_pattern_expression expression: (identifier) pattern: (relational_pattern (integer_literal)))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(int count, bool beta) { return count is > 1 || beta; } }",
			"(binary_expression left: (is_pattern_expression expression: (identifier) pattern: (relational_pattern (integer_literal)))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count, bool beta) { return count is null || beta; } }",
			"(return_statement (binary_expression left: (is_pattern_expression expression: (identifier) pattern: (constant_pattern (null_literal))) right: (identifier)))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count, bool beta) { return count is not null == beta; } }",
			"(return_statement (binary_expression left: (is_pattern_expression expression: (identifier) pattern: (negated_pattern (constant_pattern (null_literal)))) right: (identifier)))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count, bool beta) { return count is A or B && beta; } }",
			"(return_statement (binary_expression left: (is_pattern_expression expression: (identifier) pattern: (or_pattern left: (constant_pattern (identifier)) right: (constant_pattern (identifier)))) right: (identifier)))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count, bool beta) { return count is 1 + 2 | beta; } }",
			"(return_statement (binary_expression left: (is_pattern_expression expression: (identifier) pattern: (constant_pattern (binary_expression left: (integer_literal) right: (integer_literal)))) right: (identifier)))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count, bool beta) { return count is [1, 2] && beta; } }",
			"(return_statement (binary_expression left: (is_pattern_expression expression: (identifier) pattern: (list_pattern (constant_pattern (integer_literal)) (constant_pattern (integer_literal)))) right: (identifier)))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count, bool beta) { return count is A.B ? beta : beta; } }",
			"(return_statement (conditional_expression condition: (is_expression left: (identifier) right: (qualified_name qualifier: (identifier) name: (identifier))) consequence: (identifier) alternative: (identifier)))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count, bool beta) { return count is (A::B.C<D>) && beta; } }",
			"(return_statement (binary_expression left: (is_pattern_expression expression: (identifier) pattern: (parenthesized_pattern (constant_pattern (member_access_expression expression: (alias_qualified_name alias: (identifier) name: (identifier)) name: (generic_name (identifier) (type_argument_list (identifier))))))) right: (identifier)))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count, bool beta) { switch(count) { case (A) | 1: break; } } }",
			"(switch_section (constant_pattern (binary_expression left: (parenthesized_expression (identifier)) right: (integer_literal)))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count) { return count is not A or B; } }",
			"(return_statement (is_pattern_expression expression: (identifier) pattern: (or_pattern left: (negated_pattern (constant_pattern (identifier))) right: (constant_pattern (identifier)))))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count) { return count is not A and B or C; } }",
			"(return_statement (is_pattern_expression expression: (identifier) pattern: (or_pattern left: (and_pattern left: (negated_pattern (constant_pattern (identifier))) right: (constant_pattern (identifier))) right: (constant_pattern (identifier)))))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(int count) { return count is 1 + 2 + 3; } }",
			"(return_statement (is_pattern_expression expression: (identifier) pattern: (constant_pattern (binary_expression left: (binary_expression left: (integer_literal) right: (integer_literal)) right: (integer_literal)))))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(int count) { return count is 1 * 2 + 3; } }",
			"(return_statement (is_pattern_expression expression: (identifier) pattern: (constant_pattern (binary_expression left: (binary_expression left: (integer_literal) right: (integer_literal)) right: (integer_literal)))))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(int count) { return count is (beta + 1) * 2; } }",
			"(return_statement (is_pattern_expression expression: (identifier) pattern: (constant_pattern (binary_expression left: (parenthesized_expression (binary_expression left: (identifier) right: (integer_literal))) right: (integer_literal)))))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(int count) { return count is (1 + 2) * 3; } }",
			"(return_statement (is_pattern_expression expression: (identifier) pattern: (constant_pattern (binary_expression left: (parenthesized_expression (binary_expression left: (integer_literal) right: (integer_literal))) right: (integer_literal)))))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(string text) { return text is \"a\" + \"b\" + \"c\"; } }",
			"(return_statement (is_pattern_expression expression: (identifier) pattern: (constant_pattern (binary_expression left: (binary_expression left: (string_literal (string_literal_content)) right: (string_literal (string_literal_content))) right: (string_literal (string_literal_content))))))"
		),
		(
			"c-sharp",
			"class Box { bool Alpha(object count) { return count is [.. > 1]; } }",
			"(return_statement (is_pattern_expression expression: (identifier) pattern: (list_pattern (slice_pattern (relational_pattern (integer_literal))))))"
		),
		(
			"c-sharp",
			"enum Box {\nAlpha,\n#if A\nBeta,\n#endif\n#if B\nGamma,\n#endif\nDelta\n}",
			"(enum_member_declaration_list (enum_member_declaration name: (identifier)) (preproc_if condition: (identifier) (enum_member_declaration name: (identifier))) (preproc_if condition: (identifier) (enum_member_declaration name: (identifier))) (enum_member_declaration name: (identifier)))"
		),
		(
			"c-sharp",
			"class Box { int count = Alpha(alpha: 1,\n#if A\nbeta: 2,\n#endif\ngamma: 3); }",
			"(argument_list (argument name: (identifier) (integer_literal)) (preproc_if condition: (identifier) (argument name: (identifier) (integer_literal))) (argument name: (identifier) (integer_literal)))"
		),
		(
			"c-sharp",
			"[Alpha(1,\n#if A\n2,\n#endif\n#if B\n3,\n#endif\n4)]\nclass Box {}",
			"(attribute_argument_list (attribute_argument (integer_literal)) (preproc_if condition: (identifier) (attribute_argument (integer_literal))) (preproc_if condition: (identifier) (attribute_argument (integer_literal))) (attribute_argument (integer_literal)))"
		),
		(
			"c-sharp",
			"class Box { int count = beta switch {\n1 => 1,\n#if A\nBeta.Gamma => 2,\n#endif\n_ => 0\n}; }",
			"(switch_expression (identifier) (switch_expression_arm (constant_pattern (integer_literal)) (integer_literal)) (preproc_if condition: (identifier) (switch_expression_arm (constant_pattern (member_access_expression expression: (identifier) name: (identifier))) (integer_literal))) (switch_expression_arm (discard) (integer_literal)))"
		),
		("java", "class Box { void alpha(String @Beta ... names) {} }", "(spread_parameter (type_identifier) (marker_annotation"),
		(
			"java",
			"class Box { void alpha(Object value) { if (value instanceof Outer.Box(int count)) {} } }",
			"(record_pattern (scoped_type_identifier"
		),
		(
			"java",
			"class Box { void alpha(Object value) { if (value instanceof Box(@Beta final Box count)) {} } }",
			"(record_pattern_component (modifiers (marker_annotation"
		),
		("java", "class Box { Box(int count) { check(count); this(count, 0); } }", "(constructor_body (expression_statement"),
		("rust", "fn alpha() { try!(beta()); }", "(macro_invocation macro: (identifier)"),
		("rust", "fn alpha(value: Box) { let Box { #[cfg(feature = \"alpha\")] count } = value; }", "(field_pattern (attribute_item"),
		("swift", "let € = Box₂(x₁)\n", "bound_identifier: (simple_identifier)) value: (call_expression (simple_identifier)"),
		(
			"swift",
			"let alpha = #\"\\#(beta)/* count */\\#(total)\"#\n",
			"interpolation: (interpolated_expression value: (simple_identifier))) text: (raw_str_part) interpolation:"
		),
		(
			"swift",
			"let alpha = #\"\\#(beta(#\"count\"#)) total\"#\n",
			"(value_argument value: (raw_string_literal text: (raw_str_end_part)))))))) text: (raw_str_end_part)"
		),
		(
			"swift",
			"let alpha = #\"\"\"\n\"#\\#(beta)\"#\n\\#\"\"\"#\n\"\"\"#\nlet count = #\"\"\" total\\#\"#\"#\n",
			"interpolation: (interpolated_expression value: (simple_identifier))) text: (raw_str_end_part))) " +
			"(property_declaration (value_binding_pattern) name: (pattern bound_identifier: (simple_identifier)) " +
			"value: (raw_string_literal text: (raw_str_end_part))))"
		),
		("rust", "macro_rules! alpha { ($($beta:expr), // count\n*) => {}; }\n", "(fragment_specifier)) (line_comment)))"),
		(
			"rust",
			"macro_rules! alpha { ($($beta:expr) \"a\nb\" // count\n*) => {}; }\n",
			"(fragment_specifier)) (string_literal (string_content)) (line_comment)))"
		),
		("rust", "macro_rules! alpha { ($($beta:expr) 'count *) => {}; }\n", "(fragment_specifier)) (lifetime (identifier))))"),
		("php", "<?php $alpha = // beta\nBeta\\count();\n", "(comment) right: (function_call_expression function: (qualified_name"),
		("php", "<?php $alpha = $beta{0};\n", "right: (subscript_expression (variable_name (name)) (integer))"),
		(
			"php",
			"<?php $alpha = $this->beta{$count + 1}[2];\n",
			"(subscript_expression (subscript_expression (member_access_expression object: (variable_name (name)) name: (name)) " +
			"(binary_expression"
		),
		("php", "<?php $beta{0} = $alpha;\n", "(assignment_expression left: (subscript_expression (variable_name (name)) (integer))"),
		("php", "<?php [yield $alpha => $beta or $count];\n", "(array_element_initializer (binary_expression left: (yield_expression"),
		(
			"php",
			"<?php class Box { function __construct(readonly private Alpha $alpha, private readonly public(set) int $beta, readonly $gamma) {} }\n",
			"(formal_parameters (property_promotion_parameter readonly: (readonly_modifier) visibility: (visibility_modifier) " +
			"type: (named_type (name)) name: (variable_name (name))) (property_promotion_parameter visibility: (visibility_modifier) " +
			"readonly: (readonly_modifier) visibility: (visibility_modifier (operation)) type: (primitive_type) " +
			"name: (variable_name (name))) (property_promotion_parameter readonly: (readonly_modifier) name: (variable_name (name))))"
		),
		("php", "<?php echo \"{$beta{0}}\";\n", "(encapsed_string (subscript_expression (variable_name (name)) (integer)))"),
		(
			"typescript",
			"const alpha = tag<Box>`x`;",
			"(call_expression function: (identifier) type_arguments: (type_arguments (type_identifier)) arguments: (template_string"
		),
		(
			"tsx",
			"const alpha = tag<Box>`x`;",
			"(call_expression function: (identifier) type_arguments: (type_arguments (type_identifier)) arguments: (template_string"
		),
		("javascript", "const alpha = <a href=\"x?b=1&c=2\" />;", "(string (string_fragment) (string_fragment) (string_fragment))"),
		("tsx", "const alpha = <a href='x?b=1&c=2' />;", "(string (string_fragment) (string_fragment) (string_fragment))"),
		(
			"c",
			"enum Alpha {\n\tBeta,\n#if A\n\tCount, Total\n#elif B\n\tBox, Kind\n#else\n\tOther, Last\n#endif\n};",
			"(preproc_if condition: (identifier) (enumerator name: (identifier)) (enumerator name: (identifier)) " +
			"alternative: (preproc_elif condition: (identifier) (enumerator name: (identifier)) (enumerator name: (identifier)) " +
			"alternative: (preproc_else (enumerator name: (identifier)) (enumerator name: (identifier)))))"
		),
		(
			"c",
			"enum Alpha {\n#if A\n\tBeta,\n#if B\n\tCount, Total\n#endif\n#endif\n};",
			"(preproc_if condition: (identifier) (enumerator name: (identifier)) " +
			"(preproc_if condition: (identifier) (enumerator name: (identifier)) (enumerator name: (identifier)))))"
		),
		(
			"c",
			"enum Alpha {\n#ifdef A\n\tBeta\n#endif\n#ifdef B\n\tCount, Total\n#endif\n};",
			"(enumerator_list (preproc_ifdef name: (identifier) (enumerator name: (identifier))) " +
			"(preproc_ifdef name: (identifier) (enumerator name: (identifier)) (enumerator name: (identifier)))))"
		),
		(
			"c",
			"alpha(int count) { return count; }",
			"(function_definition declarator: (function_declarator declarator: (identifier) parameters: (parameter_list " +
			"(parameter_declaration type: (primitive_type) declarator: (identifier)))) body: (compound_statement"
		),
		(
			"c",
			"int alpha __attribute__((aligned(4))) = 1, *beta __attribute__((unused));",
			"(init_declarator declarator: (identifier) " +
			"(attribute_specifier (argument_list (call_expression function: (identifier) arguments: (argument_list (number_literal))))) " +
			"value: (number_literal)) declarator: (pointer_declarator declarator: (identifier)) (attribute_specifier"
		),
		(
			"c",
			"void alpha(void) __attribute__((cold)) __attribute__((used));",
			"(attribute_specifier (argument_list (identifier))) (attribute_specifier (argument_list (identifier))))))"
		),
		(
			"cpp",
			"void alpha() __asm__(\"beta\") __attribute__((cold)) __attribute__((used));",
			"(attribute_specifier (argument_list (identifier))) (attribute_specifier (argument_list (identifier))))))"
		),
		(
			"cpp",
			"enum class Alpha {\n\tBeta,\n#if A\n\tCount, Total\n#endif\n};",
			"(preproc_if condition: (identifier) (enumerator name: (identifier)) (enumerator name: (identifier))))"
		),
		("cpp", "int alpha __attribute__((aligned(4))) = 1;", "(init_declarator declarator: (identifier) (attribute_specifier"),
		(
			"cpp",
			"struct Box { friend bool operator>= <>(const Box &alpha, const Box &beta); };",
			"(template_function name: (operator_name) arguments: (template_argument_list))"
		),
		("cpp", "void alpha() { delete[] (count); }", "(delete_expression (parenthesized_expression (identifier)))"),
		(
			"cpp",
			"void alpha(int count...);",
			"(parameter_list (parameter_declaration type: (primitive_type) declarator: (identifier))))))"
		),
		(
			"cpp",
			"int alpha = beta->operator int *();",
			"field: (operator_cast (type_descriptor type: (primitive_type) declarator: (abstract_pointer_declarator)))) arguments: (argument_list)"
		),
		(
			"cpp",
			"template<template<class> class Alpha = Beta::template Count> struct Box {};",
			"(optional_type_parameter_declaration name: (type_identifier) default_type: (qualified_identifier"
		),
		("go", "package alpha\n\nfunc beta() { ; count();; total() }\n", "(empty_statement) (expression_statement"),
		("rust", "fn alpha() { beta!(Box::default()); }", "(token_tree (identifier) (identifier) (token_tree))"),
		("rust", "fn alpha() { beta!(10px 1.5px); }", "(token_tree (integer_literal) (float_literal))"),
		(
			"rust",
			"fn alpha() { beta!(\"a\"x b\"\"_y r#\"b\"#z 'a'w '\\n'_v); }",
			"(token_tree (string_literal (string_content)) (string_literal) (raw_string_literal (string_content)) (char_literal) (char_literal))"
		),
		("php", "<?php", "(program (php_tag))"),
		(
			"php",
			"<?php alpha(); #? beta\ncount(); #?\n",
			"(comment) (expression_statement (function_call_expression function: (name) arguments: (arguments))) (comment))"
		),
		("php", "<?php alpha(); // beta??>count\n", "(comment) (text_interpolation (php_end_tag) (text))"),
		("php", "<? alpha(); # beta????>count\n", "(comment) (text_interpolation (php_end_tag) (text))"),
		("php", "// alpha??>\n<?php beta();\n", "(program (text) (php_tag) (expression_statement"),
		("php", "// alpha <b><?php beta(); ?>\n", "(program (text) (php_tag) (expression_statement"),
		("php", "/* <b> */<?php beta(); ?>\n", "(program (text) (php_tag) (expression_statement"),
		("php", "<?php alpha() ?>//<b><?= $beta ?>\n", "(text_interpolation (php_end_tag) (text) (php_tag)) (expression_statement"),
		("php", "<?php alpha() ?>/* <b> */<?= $beta ?>\n", "(text_interpolation (php_end_tag) (text) (php_tag)) (expression_statement"),
		("php", "<?php alpha() ?>?><b><?= $beta ?>\n", "(text_interpolation (php_end_tag) (text) (php_tag)) (expression_statement"),
		("php", "<?PHP\talpha();\n?>\n<?php\r\nbeta();\n", "(program (php_tag) (expression_statement"),
		(
			"php",
			"<p><?= $alpha, $beta ?></p><?= $count, $total; ?>\n",
			"(text_interpolation (php_end_tag) (text) (php_tag)) " +
			"(expression_statement (sequence_expression (variable_name (name)) (variable_name (name))))"
		),
		(
			"javascript",
			"class Box { accessor alpha = 1; static accessor beta; accessor; accessor() {} }",
			"(class_body member: (field_definition property: (property_identifier) value: (number)) " +
			"member: (field_definition property: (property_identifier)) member: (field_definition property: (property_identifier)) " +
			"member: (method_definition name: (property_identifier)"
		),
		(
			"javascript",
			"class Alpha { beta /*\n*/ = 1; }",
			"(class_body member: (field_definition property: (property_identifier) (comment) value: (number)))"
		),
		(
			"javascript",
			"let alpha /*\n*/ = 1;",
			"(lexical_declaration (variable_declarator name: (identifier) (comment) value: (number)))"
		),
		(
			"javascript",
			"export * from \"alpha\" /*\n*/ with { type: \"json\" };",
			"source: (string (string_fragment)) (comment) (import_attribute"
		),
		(
			"javascript",
			"function alpha() { return /*\n*/ (1); }",
			"(return_statement) (comment) (expression_statement (parenthesized_expression (number)))"
		),
		(
			"typescript",
			"export * from \"alpha\" /* beta */ with { type: \"json\" };",
			"source: (string (string_fragment)) (comment) (import_attribute"
		),
		("typescript", "alpha;\nwith (beta) count();", "(expression_statement (identifier)) (with_statement object:"),
		("typescript", "alpha\n/* beta */ ? count : total;", "condition: (identifier) (comment) consequence: (identifier)"),
		("typescript", "type Alpha = [...import(\"x\").Beta];", "(tuple_type (rest_type (member_expression object: (call_expression"),
		(
			"typescript",
			"type Alpha = (import(\"x\").Beta)[] | (import(\"x\")<Count>);",
			"(union_type (array_type (parenthesized_type (member_expression"
		),
		(
			"typescript",
			"new alpha < beta || count > (total);",
			"(binary_expression left: (binary_expression left: (new_expression constructor: (identifier)) right: (identifier)) " +
			"right: (binary_expression"
		),
		("typescript", "const alpha = new Box<Count>()", "value: (new_expression constructor: (identifier) type_arguments:"),
		(
			"tsx",
			"const alpha = new Box<Count>\nconst [beta, total] = count;",
			"type_arguments: (type_arguments (type_identifier))))) (lexical_declaration (variable_declarator name: (array_pattern"
		),
		(
			"tsx",
			"alpha = beta<Box<Count>\n| Item<Total>\n| Key>(count);",
			"right: (call_expression function: (identifier) type_arguments: (type_arguments (union_type"
		),
		(
			"typescript",
			"alpha = beta < (Box<Count>) > [total];",
			"right: (binary_expression left: (binary_expression left: (identifier) right: (parenthesized_expression (instantiation_expression"
		),
		(
			"tsx",
			"declare function alpha(beta: Box): asserts beta\nis Count;",
			"return_type: (asserts_annotation (asserts (type_predicate name: (identifier) type: (type_identifier))))"
		),
		(
			"typescript",
			"alpha = beta as Box\n(count);",
			"right: (as_expression (identifier) (type_identifier)))) (expression_statement (parenthesized_expression (identifier)))"
		),
		(
			"typescript",
			"interface Alpha<in Beta, out Count, in out Total> {}",
			"(type_parameters (type_parameter name: (type_identifier)) (type_parameter name: (type_identifier)) " +
			"(type_parameter name: (type_identifier)))"
		),
		(
			"typescript",
			"interface Alpha { beta: number\n(count: number): void\n<Total>(count: Total): void }",
			"(property_signature name: (property_identifier) type: (type_annotation (predefined_type))) (call_signature parameters:"
		),
		(
			"tsx",
			"interface Alpha { beta\n(count: number): void }",
			"(interface_body (method_signature name: (property_identifier) parameters: (formal_parameters"
		)
	)
	count: int = 0
	failures: int = 0
	for grammar, source, required in cases:
		after: str = sexpression(extended, source, grammar)
		count += 1
		if ERROR_NODE.search(after) or required not in after:
			failures += 1
			print("FAIL native grammar extension:", grammar, source, "\nafter:", after, "\nrequired:", required)
	# 拡張した並びの形の外で，公式の文法が受理しない並びは入力のエラーの儘にする
	for grammar, source in (
		("php", "<?php $alpha, $beta;\n"),
		("php", "<?= $alpha;\n$beta, $count; ?>\n"),
		("php", "<?phpnew Alpha();\n"),
		("php", "<?php1;\n"),
		("go", "package alpha\n\nfunc beta() { count() total() }\n")
	):
		after = sexpression(extended, source, grammar)
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL rejected sequence reading:", grammar, source, "\nafter:", after)
	# 開始タグ `<?php` に密着するコメントは，製品が入力のエラーとする形（タグの中のコメント）に読み，空白を挟むコメントはタグの外に置く
	for source, required in (
		("<?php// alpha\nbeta();\n", "(program (php_tag (comment)) (expression_statement "),
		("<?php# alpha\nbeta();\n", "(program (php_tag (comment)) (expression_statement "),
		("<?php/* alpha */ beta();\n", "(program (php_tag (comment)) (expression_statement "),
		("<?php // alpha\nbeta();\n", "(program (php_tag) (comment) (expression_statement ")
	):
		after = sexpression(extended, source, "php")
		count += 1
		if not after.startswith(required) or ERROR_NODE.search(after):
			failures += 1
			print("FAIL PHP comment after open tag:", source, "\nafter:", after, "\nrequired:", required)
	# 空白を挟まずに `\` で繋いだ名前の何れの語と，名前付の実引数の名前に在る PHP の予約語は，普通の名前と同じ木で読む
	for source in (
		"<?php use Alpha\\%; use %\\Alpha as Beta; use function %\\alpha; use const Alpha\\{%\\COUNT, ITEM};\n",
		"<?php namespace %\\Alpha; alpha();\n",
		"<?php %\\alpha(); Alpha\\%(); \\%\\alpha(); \\Alpha\\%::count(); namespace\\%(); namespace\\%\\alpha();\n",
		"<?php $alpha = %\\alpha(); $beta = -%\\COUNT; echo %\\alpha(), Alpha\\%; return %\\Box::ITEM;\n",
		"<?php $alpha = new %\\Box; $beta = new Alpha\\%($alpha instanceof Alpha\\%); if($alpha) beta(); else %\\alpha();\n",
		"<?php function alpha(%\\Box $alpha, ?Alpha\\% $beta): %\\Box|Alpha\\% {} $alpha = fn(%\\Box $beta): Alpha\\% => %\\alpha();\n",
		"<?php class Box extends %\\Item implements Alpha\\% { use %\\Count; public Alpha\\% $alpha = %\\Box::ITEM; }\n",
		"<?php #[%\\Alpha(%: 1)] class Box {} try { alpha(); } catch(%\\Alpha | Beta\\% $beta) {}\n",
		"<?php alpha(%: 1, beta: 2); new Box(% : %\\alpha()); $alpha->beta(1, %: $beta ? COUNT : Alpha\\%); echo \"{$alpha->beta(%: 1)}\";\n"
	):
		expected: str = sexpression(original, source.replace("%", "beta"), "php")
		for word in "array", "clone", "echo", "final", "fn", "function", "include", "list", "Match", "new", "print", "static", "yield":
			after = sexpression(extended, source.replace("%", word), "php")
			count += 1
			if after != expected or ERROR_NODE.search(after):
				failures += 1
				print("FAIL PHP reserved word as name:", word, source, "\nexpected:", expected, "\nafter:", after)
	# 空白を挟む `\` の前の予約語，現在の名前空間からの相対の名前，名前と `:` を並べる他の構文は，元の文法の木を保つ
	for source in (
		"<?php $alpha = new \\Box; echo \\alpha(); print \\alpha(); return \\alpha();\n",
		"<?php use function \\Alpha\\beta; use const Alpha\\{COUNT}; $alpha = $beta instanceof \\Box;\n",
		"<?php namespace\\alpha(); NameSpace\\Alpha\\beta(); alpha(namespace\\COUNT);\n",
		"<?php alpha($beta ? COUNT : 1, Box::COUNT, static::ITEM); alpha: beta(); switch($alpha) { case COUNT: default: beta(); }\n",
		"<?php é\\alpha(); Alpha\\名前(); \u3000\\\u2003alpha(); alpha(é: 1, 名前 : 2, \u3000: 3, \uFF11: 4);\n"
	):
		before = sexpression(original, source, "php")
		after = sexpression(extended, source, "php")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL PHP name boundary:", source, "\nbefore:", before, "\nafter:", after)
	# 値の無い脱出と本体の境界は，元の文法の木を全文で保存する
	for source in (
		"fn alpha() { if break {} }",
		"fn alpha() { while break {} }",
		"fn alpha() { match break { _ => 1 } }",
		"fn alpha() { loop { if break {} } }",
		"fn alpha() { 'outer: loop { match break 'outer { _ => 1 } } }",
		"fn alpha() { if break {} {} }",
		"fn alpha() { while break {} {} }",
		"fn alpha() { if return break {} }",
		"fn alpha() { loop { break; } }",
		"fn alpha() { 'outer: loop { break 'outer; } }",
		"fn alpha() { loop { break 1; } }",
		"fn alpha() { loop { break count + 1; } }",
		"fn alpha() { loop { break Box {}; } }",
		"fn alpha() { loop { break Box { count: 1 }; } }",
		"fn alpha() { loop { break alpha::Box {}; } }",
		"fn alpha() { loop { break alpha::Box { count: 1 }; } }",
		"fn alpha() { loop { break { 1 }; } }",
		"fn alpha() { loop { break if flag { 1 } else { 2 }; } }",
		"fn alpha() { loop { break count.alpha(); } }",
		"fn alpha() { loop { break count[0]; } }",
		"fn alpha() { loop { break alpha!() + 1; } }",
		"fn alpha() { loop { break count as i32; } }",
		"fn alpha() { loop { break count?; } }",
		"fn alpha() { loop { break move || 1; } }",
		"fn alpha() { loop { break async {}; } }",
		"fn alpha() { loop { break count..; } }",
		"fn alpha() { loop { break return 1; } }",
		"fn alpha() { loop { break break; } }",
		"fn alpha() { loop { break + 1; } }",
		"fn alpha() { loop { break.alpha(); } }",
		"fn alpha() { count || break; flag && break; count = break; beta(break); (break, 1); [break; 3]; }",
		"fn alpha() { loop { break |= 1; break &= 1; break <= 1; break <<= 1; break != 1; break -= 1; } }",
		"fn alpha() { return |= 1; return &= 1; return <= 1; return <<= 1; return != 1; return + 1; }",
		"fn alpha() { yield |= 1; yield <= 1; yield + 1; }"
	):
		before: str = sexpression(original, source, "rust")
		after = sexpression(extended, source, "rust")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL existing break reading:", source, "\nbefore:", before, "\nafter:", after)
	# 二項・前置の演算は，条件の本体を構造体リテラルへ取り込まない
	# 語の値は rustc の様にパスに続く波括弧を構造体リテラルと読み，本体が残らない条件は入力のエラーとする（rustc は `expected {` で拒む）
	for expression in (
		"count == Box",
		"-Box",
		"count == alpha::Box",
		"-alpha::Box",
		"break count",
		"break Box",
		"break alpha::Box",
		"return Box"
	):
		for statement in (
			"if {expression} {{}}",
			"if {expression} {{}} else {{}}",
			"if {expression} {{}} {{}}",
			"while {expression} {{}}",
			"match {expression} {{ _ => 1 }}",
			"if flag || {expression} {{}}",
			"if flag && {expression} {{}}"
		):
			is_jump: bool = expression.startswith(("break", "return"))
			if is_jump and statement == "if {expression} {{}} {{}}":
				continue
			source: str = "fn alpha() { loop { " + statement.format(expression=expression) + " } }"
			before = sexpression(original, source, "rust")
			after = sexpression(extended, source, "rust")
			count += 1
			if is_jump and (ERROR_NODE.search(before) or not ERROR_NODE.search(after)):
				failures += 1
				print("FAIL rejected condition value reading:", source, "\nbefore:", before, "\nafter:", after)
			elif not is_jump and (
				ERROR_NODE.search(before) or before != after or
				sexpression(original, source, "rust", True) != sexpression(extended, source, "rust", True)
			):
				failures += 1
				print("FAIL existing condition body reading:", source, "\nbefore:", before, "\nafter:", after)
	# 元の文法が脱出の外の演算・呼出・添字と誤読する値は，独立に記述した被演算子の木へ訂正する
	for source, required in (
		("fn alpha() { loop { break -(1); } }", "(break_expression (unary_expression (parenthesized_expression (integer_literal))))"),
		(
			"fn alpha() { loop { break -1 + 2; } }",
			"(break_expression (binary_expression left: (unary_expression (integer_literal)) right: (integer_literal)))"
		),
		("fn alpha() { loop { break *count; } }", "(break_expression (unary_expression (identifier)))"),
		("fn alpha() { loop { break &count; } }", "(break_expression (reference_expression value: (identifier)))"),
		("fn alpha() { loop { break [1, 2]; } }", "(break_expression (array_expression (integer_literal) (integer_literal)))"),
		("fn alpha() { loop { break (1, 2); } }", "(break_expression (tuple_expression (integer_literal) (integer_literal)))"),
		("fn alpha() { loop { break ..5; } }", "(break_expression (range_expression (integer_literal)))"),
		(
			"fn alpha() { loop { break count = 1; } }",
			"(break_expression (assignment_expression left: (identifier) right: (integer_literal)))"
		),
		(
			"fn alpha() { loop { break count += 1; } }",
			"(break_expression (compound_assignment_expr left: (identifier) right: (integer_literal)))"
		),
		("fn alpha() { loop { break <Box>::alpha(); } }", "(break_expression (call_expression"),
		("fn alpha() { loop { break |count| count; } }", "(break_expression (closure_expression"),
		(
			"fn alpha() { 'outer: loop { break 'outer (1, 2); } }",
			"(break_expression (label (identifier)) (tuple_expression (integer_literal) (integer_literal)))"
		),
		(
			"fn alpha() { 'outer: loop { if break 'outer {} } }",
			"condition: (break_expression (label (identifier))) consequence: (block)"
		),
		("fn alpha() { 'outer: loop { while break 'outer {} } }", "condition: (break_expression (label (identifier))) body: (block)"),
		(
			"fn alpha() { 'outer: loop { if break 'outer alpha::Box {} {} } }",
			"condition: (break_expression (label (identifier)) (struct_expression name: (scoped_type_identifier path: (identifier) " +
			"name: (type_identifier)) body: (field_initializer_list))) consequence: (block)"
		),
		(
			"fn alpha() { 'outer: loop { if break 'outer Box {} {} } }",
			"condition: (break_expression (label (identifier)) (struct_expression name: (type_identifier) body: (field_initializer_list))) " +
			"consequence: (block)"
		),
		(
			"fn alpha() { loop { break || 1; } }",
			"(break_expression (closure_expression parameters: (closure_parameters) body: (integer_literal)))"
		),
		(
			"fn alpha() { loop { break &&count; } }",
			"(break_expression (reference_expression value: (reference_expression value: (identifier))))"
		),
		(
			"fn alpha() { 'outer: loop { break 'outer &&count; } }",
			"(break_expression (label (identifier)) (reference_expression value: (reference_expression value: (identifier))))"
		),
		(
			"fn alpha() { return || 1; }",
			"(return_expression (closure_expression parameters: (closure_parameters) body: (integer_literal)))"
		),
		(
			"fn alpha() { return &&count; }",
			"(return_expression (reference_expression value: (reference_expression value: (identifier))))"
		),
		("fn alpha() { return count = 1; }", "(return_expression (assignment_expression left: (identifier) right: (integer_literal)))"),
		(
			"fn alpha() { yield || 1; }",
			"(yield_expression (closure_expression parameters: (closure_parameters) body: (integer_literal)))"
		)
	):
		before = sexpression(original, source, "rust")
		after = sexpression(extended, source, "rust")
		count += 1
		if before == after or ERROR_NODE.search(after) or required not in after:
			failures += 1
			print("FAIL break operand reading:", source, "\nbefore:", before, "\nafter:", after, "\nrequired:", required)
	# 元の文法が範囲の後の演算・添字と誤読する右辺，前置の `..=`，範囲で終わる値の後の演算子，本体が２つ続く語の値の構造体リテラルは，
	# rustc の読みに従って独立に記述した木へ訂正する
	for source, required in (
		("fn alpha() { let v = x..-1; }", "value: (range_expression (identifier) (unary_expression (integer_literal)))"),
		("fn alpha() { let v = x..[1]; }", "value: (range_expression (identifier) (array_expression (integer_literal)))"),
		("fn alpha() { let v = x..&y; }", "value: (range_expression (identifier) (reference_expression value: (identifier)))"),
		("fn alpha() { let v = x..*y; }", "value: (range_expression (identifier) (unary_expression (identifier)))"),
		(
			"fn alpha() { let v = x..&&y; }",
			"value: (range_expression (identifier) (reference_expression value: (reference_expression value: (identifier))))"
		),
		(
			"fn alpha() { let v = x..|| 1; }",
			"value: (range_expression (identifier) (closure_expression parameters: (closure_parameters) body: (integer_literal)))"
		),
		("fn alpha() { let v = x.. ..y; }", "value: (range_expression (identifier) (range_expression (identifier)))"),
		("fn alpha() { let v = ..-1; }", "value: (range_expression (unary_expression (integer_literal)))"),
		("fn alpha() { let v = ..[1]; }", "value: (range_expression (array_expression (integer_literal)))"),
		("fn alpha() { let v = ..=5; }", "value: (range_expression (integer_literal))"),
		(
			"fn alpha() { let v = x..#[cfg(y)] (1,); }",
			"value: (range_expression (identifier) (attribute_item (attribute (identifier) arguments: (token_tree (identifier)))) " +
			"(tuple_expression (integer_literal)))"
		),
		(
			"fn alpha() { loop { let v = break #[cfg(y)] (1,); } }",
			"value: (break_expression (attribute_item (attribute (identifier) arguments: (token_tree (identifier)))) (tuple_expression (integer_literal)))"
		),
		(
			"fn alpha() { return #[cfg(y)] (count,); }",
			"(return_expression (attribute_item (attribute (identifier) arguments: (token_tree (identifier)))) (tuple_expression (identifier)))"
		),
		(
			"fn alpha() { let v = x..#[cfg(y)] y + 1; }",
			"value: (range_expression (identifier) (attribute_item (attribute (identifier) arguments: (token_tree (identifier)))) " +
			"(binary_expression left: (identifier) right: (integer_literal)))"
		),
		(
			"fn alpha() { let v = count = x.. + 1; }",
			"value: (binary_expression left: (assignment_expression left: (identifier) right: (range_expression (identifier))) right: (integer_literal))"
		),
		(
			"fn alpha() { let v = return x..-1; }",
			"value: (return_expression (range_expression (identifier) (unary_expression (integer_literal))))"
		),
		(
			"fn alpha() { let v = return x.. * 2; }",
			"value: (return_expression (range_expression (identifier) (unary_expression (integer_literal))))"
		),
		(
			"fn alpha() { let v = return x.. & y; }",
			"value: (return_expression (range_expression (identifier) (reference_expression value: (identifier))))"
		),
		(
			"fn alpha() { let v = return x.. && y; }",
			"value: (return_expression (range_expression (identifier) (reference_expression value: (reference_expression value: (identifier)))))"
		),
		(
			"fn alpha() { let v = return x.. || y; }",
			"value: (return_expression (range_expression (identifier) (closure_expression parameters: (closure_parameters) body: (identifier))))"
		),
		(
			"fn alpha() { loop { let v = break x.. [1]; } }",
			"value: (break_expression (range_expression (identifier) (array_expression (integer_literal))))"
		),
		(
			"fn alpha() { let v = return x.. ..y; }",
			"value: (return_expression (range_expression (identifier) (range_expression (identifier))))"
		),
		(
			"fn alpha() { let v = x..<u8>::max(); }",
			"value: (range_expression (identifier) (call_expression function: (scoped_identifier path: (bracketed_type (primitive_type)) " +
			"name: (identifier)) arguments: (arguments)))"
		),
		(
			"fn alpha() { let v = return ..<u8>::B; }",
			"value: (return_expression (range_expression (scoped_identifier path: (bracketed_type (primitive_type)) name: (identifier))))"
		),
		(
			"fn alpha() { let v = 0..<T as Tr>::X; }",
			"value: (range_expression (integer_literal) (scoped_identifier path: (bracketed_type (qualified_type type: (type_identifier) " +
			"alias: (type_identifier))) name: (identifier)))"
		),
		(
			"fn alpha() { 'outer: loop { break 'outer x..-1; } }",
			"(break_expression (label (identifier)) (range_expression (identifier) (unary_expression (integer_literal))))"
		),
		(
			"fn alpha() { 'outer: loop { break 'outer ..(y); } }",
			"(break_expression (label (identifier)) (range_expression (parenthesized_expression (identifier))))"
		),
		("fn alpha() { return ..(y,); }", "(return_expression (range_expression (tuple_expression (identifier))))"),
		(
			"fn alpha() { count = x..(y,); }",
			"(assignment_expression left: (identifier) right: (range_expression (identifier) (tuple_expression (identifier))))"
		),
		(
			"fn alpha() { let v = || x..(y,); }",
			"(closure_expression parameters: (closure_parameters) body: (range_expression (identifier) (tuple_expression (identifier))))"
		),
		(
			"fn alpha() { if let x = .. && y {} }",
			"(let_condition pattern: (identifier) value: (range_expression (reference_expression value: (reference_expression value: (identifier)))))"
		),
		("fn alpha() { return x..?; }", "(try_expression (return_expression (range_expression (identifier))))"),
		(
			"fn alpha() { loop { break x.. as u8; } }",
			"(type_cast_expression value: (break_expression (range_expression (identifier))) type: (primitive_type))"
		),
		(
			"fn alpha() { return x.. .y(); }",
			"(call_expression function: (field_expression value: (return_expression (range_expression (identifier))) field: (field_identifier)) " +
			"arguments: (arguments))"
		),
		(
			"fn alpha() { let v = || x..?; }",
			"value: (try_expression (closure_expression parameters: (closure_parameters) body: (range_expression (identifier))))"
		),
		(
			"fn alpha() { loop { if break count {} {} } }",
			"condition: (break_expression (struct_expression name: (type_identifier) body: (field_initializer_list))) consequence: (block)"
		),
		(
			"fn alpha() { loop { if break alpha::Box {} {} } }",
			"condition: (break_expression (struct_expression name: (scoped_type_identifier path: (identifier) name: (type_identifier)) " +
			"body: (field_initializer_list))) consequence: (block)"
		),
		(
			"fn alpha() { if return alpha::Box {} {} }",
			"condition: (return_expression (struct_expression name: (scoped_type_identifier path: (identifier) name: (type_identifier)) " +
			"body: (field_initializer_list))) consequence: (block)"
		),
		(
			"fn alpha() { if return alpha::<u8> {} {} }",
			"condition: (return_expression (struct_expression name: (generic_type_with_turbofish type: (type_identifier) type_arguments: (type_arguments (primitive_type))) body: (field_initializer_list))) consequence: (block)"
		),
		(
			"fn alpha() { if return alpha::Box::<u8> {} {} }",
			"condition: (return_expression (struct_expression name: (generic_type_with_turbofish type: (scoped_identifier path: (identifier) " +
			"name: (identifier)) type_arguments: (type_arguments (primitive_type))) body: (field_initializer_list))) consequence: (block)"
		),
		(
			"fn alpha() { if return <u8>::Box {} {} }",
			"condition: (return_expression (struct_expression name: (scoped_type_identifier path: (bracketed_type (primitive_type)) name: (type_identifier)) body: (field_initializer_list))) consequence: (block)"
		),
		(
			"fn alpha() { 'outer: loop { if break 'outer <u8>::Box {} {} } }",
			"condition: (break_expression (label (identifier)) (struct_expression name: (scoped_type_identifier path: (bracketed_type (primitive_type)) name: (type_identifier)) body: (field_initializer_list))) consequence: (block)"
		),
		(
			"fn alpha() { if return alpha::<u8> {} + 1 {} }",
			"condition: (return_expression (binary_expression left: (struct_expression name: (generic_type_with_turbofish type: (type_identifier) type_arguments: (type_arguments (primitive_type))) body: (field_initializer_list)) right: (integer_literal))) consequence: (block)"
		),
		(
			"fn alpha() { if return alpha::Box {}.x {} }",
			"condition: (return_expression (field_expression value: (struct_expression name: (scoped_type_identifier path: (identifier) name: (type_identifier)) body: (field_initializer_list)) field: (field_identifier))) consequence: (block)"
		),
		(
			"fn alpha() { if return alpha::Box {}? {} }",
			"condition: (return_expression (try_expression (struct_expression name: (scoped_type_identifier path: (identifier) name: (type_identifier)) body: (field_initializer_list)))) consequence: (block)"
		),
		(
			"fn alpha() { if return alpha::Box {}.m() {} }",
			"condition: (return_expression (call_expression function: (field_expression value: (struct_expression name: (scoped_type_identifier path: (identifier) name: (type_identifier)) body: (field_initializer_list)) field: (field_identifier)) " +
			"arguments: (arguments))) consequence: (block)"
		),
		(
			"fn alpha() { if return alpha::Box {}[0] {} }",
			"condition: (return_expression (index_expression (struct_expression name: (scoped_type_identifier path: (identifier) name: (type_identifier)) body: (field_initializer_list)) (integer_literal))) consequence: (block)"
		),
		(
			"fn alpha() { while yield alpha::Box {}? {} }",
			"condition: (yield_expression (try_expression (struct_expression name: (scoped_type_identifier path: (identifier) name: (type_identifier)) body: (field_initializer_list)))) body: (block)"
		),
		(
			"fn alpha() { if return count + alpha::Box {} {} }",
			"condition: (return_expression (binary_expression left: (identifier) right: (struct_expression name: (scoped_type_identifier path: (identifier) name: (type_identifier)) body: (field_initializer_list)))) consequence: (block)"
		),
		(
			"fn alpha() { if return &alpha::Box {} {} }",
			"condition: (return_expression (reference_expression value: (struct_expression name: (scoped_type_identifier path: (identifier) name: (type_identifier)) body: (field_initializer_list)))) consequence: (block)"
		),
		(
			"fn alpha() { if return count + Box {} {} }",
			"condition: (return_expression (binary_expression left: (identifier) right: (struct_expression name: (type_identifier) " +
			"body: (field_initializer_list)))) consequence: (block)"
		),
		(
			"fn alpha() { loop { if break || count {} {} } }",
			"condition: (break_expression (closure_expression parameters: (closure_parameters) body: (struct_expression name: (type_identifier) " +
			"body: (field_initializer_list)))) consequence: (block)"
		),
		(
			"fn alpha() { let v = return x.. + 1; }",
			"value: (binary_expression left: (return_expression (range_expression (identifier))) right: (integer_literal))"
		),
		(
			"fn alpha() { let v = || x.. == 1; }",
			"value: (binary_expression left: (closure_expression parameters: (closure_parameters) body: (range_expression (identifier))) " +
			"right: (integer_literal))"
		),
		(
			"fn alpha() { let v = || x.. = 1; }",
			"value: (assignment_expression left: (closure_expression parameters: (closure_parameters) body: (range_expression (identifier))) " +
			"right: (integer_literal))"
		),
		(
			"fn alpha() { let v = || x.. += 1; }",
			"value: (compound_assignment_expr left: (closure_expression parameters: (closure_parameters) body: (range_expression (identifier))) " +
			"right: (integer_literal))"
		),
		(
			"fn alpha() { count += x..(y,); }",
			"(compound_assignment_expr left: (identifier) right: (range_expression (identifier) (tuple_expression (identifier))))"
		)
	):
		before = sexpression(original, source, "rust")
		after = sexpression(extended, source, "rust")
		count += 1
		if before == after or ERROR_NODE.search(after) or required not in after:
			failures += 1
			print("FAIL range operand reading:", source, "\nbefore:", before, "\nafter:", after, "\nrequired:", required)
	# rustc が `let` の式を左辺とする範囲と読み拒む，`let` の値の最上位の左辺の在る範囲は，元の文法が範囲の値と読む形も入力のエラーとする
	for source in (
		"fn alpha() { if let Some(_) = x..y {} }",
		"fn alpha() { while let Some(_) = x..=y {} }",
		"fn alpha() { if let Some(_) = x.. {} }"
	):
		before = sexpression(original, source, "rust")
		after = sexpression(extended, source, "rust")
		count += 1
		if ERROR_NODE.search(before) or not ERROR_NODE.search(after):
			failures += 1
			print("FAIL let range reading:", source, "\nbefore:", before, "\nafter:", after)
	# 範囲の右辺を取らない波括弧・演算子，左辺の無い `let` の値の範囲，括弧で囲んだ範囲の後の演算は，元の文法の木を全文で保存する
	for source in (
		"fn alpha() { for item in 0.. {} }",
		"fn alpha() { for item in 0..count {} }",
		"fn alpha() { match count.. { _ => 1 } }",
		"fn alpha() { let v = x..{ y }; }",
		"fn alpha() { let v = x..; }",
		"fn alpha() { let v = ..; }",
		"fn alpha() { let v = x..=y + 1; }",
		"fn alpha() { let v = -x..y; }",
		"fn alpha() { let v = x..(y); }",
		"fn alpha() { let v = x..!y; }",
		"fn alpha() { let v = (x..)?; }",
		"fn alpha() { let v = (x..y).len(); }",
		"fn alpha() { if let x = ..y {} }",
		"fn alpha() { if let x = y {} }",
		"fn alpha() { let v = x[1..]; }",
		"fn alpha() { let v = f(x.., ..y); }",
		"fn alpha() { return x..y; }",
		"fn alpha() { let v = || x..y; }",
		"fn alpha() { let v = x.. ; }",
		"fn alpha() { return .. = 1; }",
		"fn alpha() { return x.. += 1; }",
		"fn alpha() { (|| x)(y); }",
		"fn alpha() { (return)(x); }",
		"fn alpha() { count = f(x)(y); }",
		"fn alpha() { return f(x)(y); }",
		"fn alpha() { if let Some(_) = x && (y..z) {} }",
		"fn alpha() { if let Some(_) = x && y == z {} }",
		"fn alpha() { if x && let _ = y {} }",
		"fn alpha() { if let _ = x && let _ = ..z {} }",
		"fn alpha() { if a && b..c {} }",
		"fn alpha() { x = a..b = c; }",
		"fn alpha() { x += a..b = c; }"
	):
		before = sexpression(original, source, "rust")
		after = sexpression(extended, source, "rust")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL existing range reading:", source, "\nbefore:", before, "\nafter:", after)
	# rustc が拒む，範囲を範囲より強く結合する演算の左の被演算子とする形と連ねた範囲は，元の文法が受理する形も入力のエラーとする
	for source in (
		"fn alpha() { let v = x.. + 1; }",
		"fn alpha() { let v = x.. == 1; }",
		"fn alpha() { let v = x..?; }",
		"fn alpha() { let v = x..-y..-1; }",
		"fn alpha() { let v = x..y..z; }",
		"fn alpha() { if let Some(_) = x && y..z {} }"
	):
		before = sexpression(original, source, "rust")
		after = sexpression(extended, source, "rust")
		count += 1
		if ERROR_NODE.search(before) or not ERROR_NODE.search(after):
			failures += 1
			print("FAIL rejected range operand reading:", source, "\nbefore:", before, "\nafter:", after)
	# rustc は繰返の区切を１つのトークンに限る為，元の文法が受理する複数のトークンも入力のエラーとする
	for separator in "beta count", "beta, count", "\"beta\" count", ", ,", "- 1", "'beta count", "$ beta":
		for source in (
			f"macro_rules! alpha {{ ($($item:expr) {separator} *) => {{}}; }}",
			f"macro_rules! alpha {{ () => {{ $($item) {separator} * }}; }}"
		):
			before = sexpression(original, source, "rust")
			after = sexpression(extended, source, "rust")
			count += 1
			if ERROR_NODE.search(before) or not ERROR_NODE.search(after):
				failures += 1
				print("FAIL rejected repetition separator reading:", source, "\nbefore:", before, "\nafter:", after)
	# 範囲の右辺の属性の後の代入（rustc は範囲の後の `=` を拒む）は，元の文法と同じく構文エラーとして読む
	for source in "fn alpha() { let v = x..#[cfg(y)] y = 1; }", "fn alpha() { let v = x..#[cfg(y)] y += 1; }":
		before = sexpression(original, source, "rust")
		after = sexpression(extended, source, "rust")
		count += 1
		if not ERROR_NODE.search(before) or not ERROR_NODE.search(after):
			failures += 1
			print("FAIL rejected range attribute assignment:", source, "\nbefore:", before, "\nafter:", after)
	# 値の波括弧が本体を残さない条件は，元の文法と同じく構文エラーとして読む
	for source in (
		"fn alpha() { if return {} }",
		"fn alpha() { while return {} }",
		"fn alpha() { if yield {} }",
		"fn alpha() { 'outer: loop { if break 'outer count {} } }",
		"fn alpha() { 'outer: loop { while break 'outer count {} } }",
		"fn alpha() { 'outer: loop { for item in break 'outer count {} } }",
		"fn alpha() { 'outer: loop { if flag || break 'outer count {} } }",
		"fn alpha() { 'outer: loop { while flag && break 'outer count {} } }",
		"fn alpha() { 'outer: loop { if break 'outer alpha + count {} } }",
		"fn alpha() { 'outer: loop { if break 'outer -count {} } }",
		"fn alpha() { 'outer: loop { if break 'outer &count {} } }",
		"fn alpha() { 'outer: loop { if break 'outer alpha::Box {} } }"
	):
		before = sexpression(original, source, "rust")
		after = sexpression(extended, source, "rust")
		count += 1
		if not ERROR_NODE.search(before) or not ERROR_NODE.search(after):
			failures += 1
			print("FAIL rejected value reading:", source, "\nbefore:", before, "\nafter:", after)
	# 部分パターンの名前は識別子と其のメンバーアクセスだけの為 (C# 言語仕様 11.2.5，11.2.6)，元の文法が受理する式も入力のエラーとする
	for name in "Alpha + Beta", "1", "Alpha()", "Alpha[0]":
		for opening, closing in "{}", "()":
			source = f"class Box {{ bool Test(object count) {{ return count is {opening} {name}: 1 {closing}; }} }}"
			before = sexpression(original, source, "c-sharp")
			after = sexpression(extended, source, "c-sharp")
			count += 1
			if ERROR_NODE.search(before) or not ERROR_NODE.search(after):
				failures += 1
				print("FAIL rejected subpattern name reading:", source, "\nbefore:", before, "\nafter:", after)
	# 正常な間接参照と明示した括弧，部分パターンの名前は，元の文法の木を全文で保存する
	for source in (
		"class Box { bool Alpha(object count) { return count is { Beta: 1, Gamma.Delta: 2 }; } }",
		"class Box { bool Alpha(object count) { return count is (Beta: 1, Gamma.Delta: 2); } }",
		"unsafe class Box { int Alpha(int* count) { return *count; } }",
		"unsafe class Box { int Alpha(int** count) { return **count; } }",
		"unsafe class Box { int Alpha(int* count) { return ++*count; } }",
		"unsafe class Box { int Alpha(int* count) { return (*count)++; } }",
		"unsafe class Box { void Alpha(int* count) { *count = 1; } }",
		"unsafe class Box { void Alpha() { (*Beta)(); } }",
		"unsafe class Box { int Alpha(int alpha, int count) { return (alpha) * -count; } }",
		"unsafe class Box { int Alpha(int alpha) { return (alpha) * 1; } }",
		"unsafe class Box { int Alpha(Box alpha) { return (alpha) * new Box(); } }",
		"class Box { public required int Count { get; set; } }",
		"class Box { void Alpha(Box beta) { var gamma = beta with { Count = 1 }; } }"
	):
		before, after = compared_trees(original, extended, source, "c-sharp")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL existing pointer reading:", source, "\nbefore:", before, "\nafter:", after)
	# 括弧で囲んだ名前・式を受手とする null 条件のメンバーアクセス・要素アクセスは，元の文法の木を全文で保存する
	for source in (
		"class Box { void Alpha() { g((x)?.y); } }",
		"class Box { void Alpha() { g((x)?[0]); } }",
		"class Box { void Alpha() { g((x.y)?.z); } }",
		"class Box { void Alpha() { g((a + b)?.y); } }"
	):
		before, after = compared_trees(original, extended, source, "c-sharp")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL existing conditional access reading:", source, "\nbefore:", before, "\nafter:", after)
	# 波括弧を省いた制御文の本体にはラベル付の文を置けない
	source = "class Box { void Run(bool a) { if(a) L: F(); G(); } }"
	after = sexpression(extended, source, "c-sharp")
	count += 1
	if not ERROR_NODE.search(after):
		failures += 1
		print("FAIL C# labelled embedded statement:", source, after)
	# 関係演算子より弱い代入・複合代入・ラムダ・送出の式は，関係パターンの被演算子へ取り込まず，入力のエラーとする
	for source in (
		"class Box { void Alpha(int count, int beta) { var gamma = count is > beta = 1; } }",
		"class Box { void Alpha(int count, int beta) { var gamma = count is > beta += 1; } }",
		"class Box { void Alpha(int count, Box beta) { var gamma = count is > beta.Count = 1; } }",
		"class Box { void Alpha(int count) { var gamma = count is > beta => beta; } }",
		"class Box { void Alpha(int count) { var gamma = count is > (beta) => beta; } }",
		"class Box { void Alpha(int count, int beta) { var gamma = count is > throw beta; } }"
	):
		after = sexpression(extended, source, "c-sharp")
		count += 1
		if re.search(r"\(relational_pattern \((assignment|lambda|throw)_expression", after) or not ERROR_NODE.search(after):
			failures += 1
			print("FAIL C# weak relational operand absorbed:", source, "\nafter:", after)
	# 定数パターン・関係パターンの型検査より強い演算の連鎖・括弧・型引数と，パターンの組合せは，元の文法の木を全文で保存する
	for source in (
		"class Box { bool Alpha(int count) { return count is beta + 1; } }",
		"class Box { bool Alpha(int count) { return count is beta * gamma; } }",
		"class Box { bool Alpha(int count) { return count is beta[0].Gamma; } }",
		"class Box { bool Alpha(int count) { return count is beta?.Gamma(); } }",
		"class Box { bool Alpha(int count) { return count is beta!; } }",
		"class Box { bool Alpha(int count) { return count is ((beta + 1)); } }",
		"class Box { bool Alpha(int count) { return count is not (beta[0]) * 2; } }",
		"class Box { bool Alpha(int count) { return count is int.MaxValue; } }",
		"class Box { void Alpha(int count) { switch(count) { case (1 | 2): break; case ((beta + 1)): break; case (beta): break; } } }",
		"class Box { void Alpha(int count) { switch(count) { case 1 | 2 | 4: break; } } }",
		"class Box { void Alpha(int count) { switch(count) { case beta * (gamma * delta): break; case beta * (gamma * 2 + delta): break; } } }",
		"class Box { int Alpha(int count) { return count switch { beta * (gamma * delta) => 1, _ => 0 }; } }",
		"class Box { void Alpha(object count) { switch(count) { case int[] (> 1, 2): break; case Beta (1, 2) gamma: break; } } }",
		"class Box { bool Alpha(int count) { return count is (1 + 2, 3); } }",
		"class Box { bool Alpha(int count) { return count is Beta(1 + 2); } }",
		"class Box { bool Alpha(object count) { return count is Box<Alpha> beta; } }",
		"class Box { bool Alpha(int count) { return count is A.B; } }",
		"class Box { bool Alpha(int count) { return count is A.B or C.D; } }",
		"class Box { int Alpha(int count) { return count switch { 1 or 2 => 1, _ => 0 }; } }",
		"class Box { bool Alpha(int count) { return count is > 1 + 2 * 3; } }",
		"class Box { bool Alpha(int count) { return count is >= 1 and <= 2 or > 10; } }",
		"class Box { bool Alpha(int count) { return count is not < (1 + 2) << 3; } }",
		"class Box { bool Alpha(int count) { return count is > Beta(1 + 2); } }",
		"class Box { bool Alpha(System.Index count) { return count is > 1..2; } }",
		"class Box { bool Alpha(int count) { return count is > 1 switch { _ => 2 }; } }",
		"class Box { bool Alpha(int count, int[] beta) { return count is > beta[0] and < beta.Length; } }",
		"class Box { bool Alpha(int count, Box beta) { return count is > beta.Gamma(1)(2) or < beta?.Count; } }",
		"class Box { bool Alpha(int count, int beta) { return count is > beta++ * 2; } }",
		"class Box { void Alpha(object item, int beta) { Use(item is A<B, C>(beta), beta); Use(item is A.B<C, D>(beta)); } }"
	):
		before, after = compared_trees(original, extended, source, "c-sharp")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL existing constant pattern reading:", source, "\nbefore:", before, "\nafter:", after)
	# 型引数を持つ配列の型の後の括弧は，比較と集合式の呼出でなく，位置のパターンの節と読む（C# 言語仕様 6.2.5，11.2.5）
	source = "class Box { void Alpha(object count) { switch(count) { case Beta<Gamma>[] (var delta, _): break; } } }"
	after = sexpression(extended, source, "c-sharp")
	count += 1
	if (
		"(recursive_pattern type: (array_type type: (generic_name (identifier) (type_argument_list (identifier))) " +
		"rank: (array_rank_specifier)) (positional_pattern_clause (subpattern " +
		"(declaration_pattern type: (implicit_type) name: (identifier))) (subpattern (discard))))" not in after
	):
		failures += 1
		print("FAIL generic array positional pattern:", source, "\nafter:", after)
	# 解析の候補の順で決まる曖昧な入力（条件演算子の結果の集合式，括弧で囲む型検査のメンバー参照）は，元の文法の木を全文で保存する
	for source in (
		"class Box { int Alpha(object item) { return (item is Box.Empty) ? 1 : 0; } }",
		"class Box { int Alpha(object item) { return (item is A.B.C) ? 1 : 0; } }",
		"class Box { int[] Alpha(bool flag, int[] items) { return flag ? [1] : items; } }",
		"class Box { int[] Alpha(object item, int[] items) { return (item is int) ? [1, 2] : items; } }",
		"class Box { void Alpha(bool flag, int[] items) { Beta(flag ? [items[0]] : items); } }"
	):
		before, after = compared_trees(original, extended, source, "c-sharp")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL existing ambiguous reading:", source, "\nbefore:", before, "\nafter:", after)
	# 変数以外の値・定数の初期値に続く PHP 8.4 の `property_hook_list` は，元の文法の木を全文で保存する
	for source in (
		"<?php class Box { public string $alpha = \"a\" { get => 1; } public $beta = [1] { set {} } public $gamma = COUNT { get; } }\n",
		"<?php class Box { public $alpha = Box::COUNT { get; } public $beta = (1) { get; } public $gamma = $delta { get; } }\n",
		"<?php class Box { public function __construct(public $alpha = COUNT { get => 1; }, public $beta = $gamma { get; }) {} }\n"
	):
		before = sexpression(original, source, "php")
		after = sexpression(extended, source, "php")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL existing property hook reading:", source, "\nbefore:", before, "\nafter:", after)
	# 元の文法が識別子・値と誤読する Ruby の予約語（`end`, `when`, `END` 等）と，`rescue` の無い `else`・順の違う本体の節・`when` の無い `case`，メソッドの本体のクラス・モジュールの定義・`BEGIN`・定数への代入は入力のエラーとする
	for source in (
		"def t\n when 1\n x\nend\n",
		"x = 1\nend\n",
		"def t\n- end\nend\n",
		"x = 1 + ensure\n",
		"x = END\n",
		"x = BEGIN\n",
		"x = defined? = 1\n",
		"def t\n a\nelse\n b\nend\n",
		"begin\n a\nelse\n b\nensure\n c\nend\n",
		"f do\n a\nelse\n b\nend\n",
		"begin\n a\nensure\n b\nrescue\n c\nend\n",
		"begin\n a\nrescue\n b\nelse\n c\nelse\n d\nend\n",
		"case x\nend\n",
		"case x\nelse\n y\nend\n",
		"def f\n class A\n end\nend\n",
		"def f\n x = module M; end\nend\n",
		"def f\n BEGIN { a }\nend\n",
		"def f\n B = 1\nend\n",
		"def f = (A = 1)\n",
		"def f\n a, B = 1, 2\nend\n",
		"def f\n for A in [1]; end\nend\n",
		"def f\n *A = 1\nend\n",
		"def f\n (b, C), d = 1\nend\n",
		"def f\n X::A = 1\nend\n",
		"def f\n x::A = 1\nend\n",
		"def f\n ::A = 1\nend\n",
		"def f\n a, X::B = 1\nend\n",
		"def f\n foo { A = 1 }\nend\n",
		"def f\n x = (A = 1)\nend\n",
		"def f\n foo(class A; end)\nend\n",
		"def f\n def self.g\n A = 1\n end\nend\n",
		"def f\n \"#{class A; end}\"\nend\n",
		"def f(a = (B = 1))\nend\n",
		"def f(a: (B = 1))\nend\n",
		"def self.f a = (B = 1)\nend\n",
		"def f\n x = <<~E\n #{A = 1}\n E\nend\n",
		"def f\n g(<<~E, <<~F)\n #{x}\n E\n #{A = 1}\n F\nend\n",
		"def f = <<~E\n #{A = 1}\nE\n"
	):
		after = sexpression(extended, source, "ruby")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL Ruby reserved word misread:", source, "\nafter:", after)
	# 予約語を受理するメソッドの呼出・定義・別名・属性の設定の名前と，キーワード引数・パターンのキー，メソッドの本体で受理する定数の参照・特異クラス・演算代入・メソッドの本体の外の定義と代入は，元の文法の木を全文で保存する
	for source in (
		"a.end\nx&.then { }\nFoo::end\nobj.end = 3\n",
		"x.class.name\nself.class\nrange.begin\n",
		"def end; end\ndef self.class; end\ndef end=(v); end\n",
		"def Beta = a\ndef Beta() = a\ndef self.Beta =\n a\n",
		"alias begin_ end\nundef if\n",
		"def f(if:, end: 1); end\nf(if: 1)\n",
		"case x\nin { if: 1 } then 2\nend\n",
		"puts __FILE__, __LINE__, __ENCODING__\n",
		"case x\nwhen 1 then 2\nelse 3\nend\n",
		"BEGIN { a }\nEND { b }\nx.END\nA::END\nf(END: 1)\ndef BEGIN; end\nx = defined? a\ny = defined?(b)\n",
		"begin\n a\nrescue A => e\n b\nrescue\n c\nelse\n d\nensure\n f\nend\n",
		"def t\n a\nensure\n b\nend\nf do\n a\nrescue\n b\nelse\n c\nend\n",
		"def t\nrescue\nend\nbegin\nend\ncase x\nin 1 then 2\nelse 3\nend\n",
		"def f\n class << self\n A = 1\n def g; end\n end\n x.A = 1\n X::A ||= 1\n A ||= 1\n a, b.c = 1\n case 1\n in A then 2\n end\nend\n",
		"def f\n rescue => A\nend\nclass A\n B = 1\n def g = 1\nend\nmodule M\n for C in [1]; end\nend\n",
		"def f\n x::a = 1\n x&.A = 1\n X::A += 1\n X::A(1)\n X::A 1\n y = X::A\n z = x::A.b\nend\n",
		"def f(a = (b = 1), c: (d = 1))\nend\nX = <<~G\n #{A = 1}\nG\nclass K\n Y = <<~H\n #{B = 1}\n H\nend\n",
		"def g\n x = <<~E\n #{a = 1} #{\"#{b}\"}\n E\n class << self\n y = <<~F\n #{C = 1}\n F\n end\nend\n"
	):
		before = sexpression(original, source, "ruby")
		after = sexpression(extended, source, "ruby")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL existing Ruby reserved word reading:", source, "\nbefore:", before, "\nafter:", after)
	# 定数の綴りの属性の設定の名前は，元の文法が小文字の名前で読む木と，名前の種類だけが違う
	for source in "def Beta=(v)\n a\nend\n", "def self.Beta= v\n a\nend\n", "alias Beta= Gamma=\nundef Beta=, Gamma=\n":
		before = sexpression(original, source.lower(), "ruby")
		after = sexpression(extended, source, "ruby")
		count += 1
		if ERROR_NODE.search(before) or before.replace("(setter name: (identifier)", "(setter name: (constant)") != after:
			failures += 1
			print("FAIL Ruby constant setter misread:", source, "\nbefore:", before, "\nafter:", after)
	# 独立した受理条件と既存の木の照合結果の返戻
	return count, failures

def self_check() -> list[str]:
	"""BOM の読込・コーパスの取零し・許可表の拡大・新しい誤受理の判定違いを正誤対で検出する
	検査用の入力の総長 L に対して O(L)
	戻値：
		独立した期待と不一致に為った検査の説明
	送出例外：
		OSError: 検査用のファイルを扱えない場合
	"""
	# 検査結果の準備
	found: list[str] = []
	# BOM の有無・バイト順・不正な本文の読込の検査
	with tempfile.TemporaryDirectory(prefix="grammar-encoding-") as temporary:
		path: pathlib.Path = pathlib.Path(temporary) / "input.in"
		for data, expected in (
			(b"", ""),
			(b"int alpha;\r\n", "int alpha;\r\n"),
			(b"\xef\xbb\xbfint alpha;\n", "int alpha;\n"),
			(b"\xff\xfei\x00n\x00t\x00 \x00x\x00;\x00\n\x00", "int x;\n"),
			(b"\xfe\xff\x00i\x00n\x00t\x00 \x00x\x00;\x00\n", "int x;\n"),
			(b"\xff\xfe\x00\x00x\x00\x00\x00\n\x00\x00\x00", "x\n"),
			(b"\x00\x00\xfe\xff\x00\x00\x00x\x00\x00\x00\n", "x\n"),
			(b"int alpha\xe9;\n", "int alpha\u0469;\n")
		):
			path.write_bytes(data)
			if read_golden_text(path) != expected:
				found.append("golden の BOM・本文・改行の読込を誤った")
		for data in b"\xff\xfei", b"\xff\xfe\x00\x00x":
			path.write_bytes(data)
			try:
				read_golden_text(path)
				found.append("golden の不正なエンコーディングを受理した")
			except UnicodeDecodeError:
				pass
	# コーパスの欠落と許可表の範囲の検査
	if (
		list(corpus_cases("===\nFirst\n===\na\n---\n(root)\n===\nSecond\n===\nb\n---\n(root)\n")) !=
		[("First", "a\n"), ("Second", "b\n")]
	):
		found.append("corpus の連続するテストケースを取り落とした")
	if list(corpus_cases("===\nFirst\n:error\n===\na\n---\n")) != [("First\n:error", "a\n")]:
		found.append("エラーだけを期待する corpus のテストケースを取り落とした")
	for broken in "", "===\nFirst\n", "===\nFirst\n===\na\n", "===\nFirst\n===\na\n---\n", "===\nFirst :error\n===\na\n---\n":
		try:
			list(corpus_cases(broken))
			found.append("不完全な corpus を受理した")
		except ValueError:
			pass
	key: tuple[str, str, str] = "swift", "minimal.txt", "Intentional change"
	with patch.dict(ALLOWED_CHANGES, {key: ("(old)", "(new)")}, clear=True):
		for target, before, after, is_expected in (
			(key, "(same)", "(same)", True),
			(key, "(old)", "(new)", True),
			(key, "(other)", "(new)", False),
			(key, "(old)", "(other)", False),
			(("html", "minimal.txt", "Intentional change"), "(old)", "(new)", False)
		):
			if is_allowed_change(target, before, after) != is_expected:
				found.append("許可表の前後の木又は対象の一致を誤った")
	golden_key: tuple[str, str] = "typescript", "typescript/comment_declaration_anchors.in"
	old, new = ALLOWED_GOLDEN_PREFIXES[golden_key]
	for target, before, after, is_expected in (
		(golden_key, "(same)", "(same)", True),
		(golden_key, old + "(tail))", new + "(tail))", True),
		(golden_key, old + "(tail))", new + "(other))", False),
		(golden_key, "(other) (tail))", new + "(tail))", False),
		(golden_key, old + "(tail))", "(other) (tail))", False),
		(("tsx", golden_key[1]), old + "(tail))", new + "(tail))", False),
		((golden_key[0], "typescript/type_forms.in"), old + "(tail))", new + "(tail))", False)
	):
		if is_allowed_golden_change(target, before, after) != is_expected:
			found.append("golden の訂正の対象・先頭・後続の一致を誤った")
	chain_key: tuple[str, str] = "c-sharp", "csharp/pattern_constant_operator.in"
	chain_before: str = " ".join(old for old, _ in ALLOWED_GOLDEN_REPLACEMENTS[chain_key])
	chain_after: str = " ".join(new for _, new in ALLOWED_GOLDEN_REPLACEMENTS[chain_key])
	for target, before, after, is_expected in (
		(chain_key, chain_before, chain_after, True),
		(chain_key, chain_before + " (tail)", chain_after + " (other)", False),
		(chain_key, chain_before + chain_before, chain_after + chain_after, False),
		(chain_key, chain_before.replace(ALLOWED_GOLDEN_REPLACEMENTS[chain_key][0][0], ""), chain_after, False),
		(("c", chain_key[1]), chain_before, chain_after, False)
	):
		if is_allowed_golden_change(target, before, after) != is_expected:
			found.append("定数のパターンの訂正の対象・出現数・残りの木の一致を誤った")
	# `sizeof` の複合リテラルの宣言が，後置の演算の受手だけを許し，単項・二項の演算と他の被演算子の組替えを許さない事の検査
	postfix_key: tuple[str, str] = "c", "c/sizeof_operand_paren.in"
	postfix_before: str = " ".join(old for old, _ in ALLOWED_GOLDEN_REPLACEMENTS[postfix_key])
	postfix_after: str = " ".join(new for _, new in ALLOWED_GOLDEN_REPLACEMENTS[postfix_key])
	literal: str = (
		"(compound_literal_expression type: (type_descriptor type: (primitive_type)) value: (initializer_list (number_literal)))"
	)
	name: str = "(parenthesized_expression (identifier))"
	for before, after, is_expected in (
		("", "", True),
		(
			f"(unary_expression argument: (sizeof_expression value: {literal}))",
			f"(sizeof_expression value: (unary_expression argument: {literal}))",
			False
		),
		(
			f"(binary_expression left: (sizeof_expression value: {literal}) right: (number_literal))",
			f"(sizeof_expression value: (binary_expression left: {literal} right: (number_literal)))",
			False
		),
		(
			f"(sizeof_expression value: (field_expression argument: {name} field: (field_identifier)))",
			f"(field_expression argument: (sizeof_expression value: {name}) field: (field_identifier))",
			False
		)
	):
		if is_allowed_golden_change(postfix_key, postfix_before + before, postfix_after + after) != is_expected:
			found.append("`sizeof` の複合リテラルの後置の演算の宣言の範囲を誤った")
	# 既存の誤受理を退行へ数えず，エラーノードと欠落の消失を共に検出する
	for before, after, is_expected in (
		("(program (ERROR))", "(program (ERROR))", False),
		("(program (ERROR))", "(program (identifier))", True),
		("(program (MISSING identifier))", "(program (ERROR))", False),
		("(program (MISSING identifier))", "(program (identifier))", True),
		("(program (identifier))", "(program (ERROR))", False),
		("(program (identifier))", "(program (identifier))", False)
	):
		if is_newly_accepted(before, after) != is_expected:
			found.append("元の文法と拡張した文法の受理範囲の差を誤った")
	# C# の共通の形が，表し方の違いだけを同じ木とし，構文の違いを残す事の検査
	directive: str = "(preproc_if condition: (identifier)"
	for before, after, is_same in (
		(
			f"(compilation_unit {directive}) (class_declaration) (preproc_endif))",
			f"(compilation_unit {directive} (class_declaration) alternative: (preproc_else (enum_declaration))))",
			True
		),
		(
			f"(compilation_unit {directive}) (class_declaration) (preproc_endif))",
			f"(compilation_unit {directive} (enum_declaration) alternative: (preproc_else (class_declaration))))",
			False
		),
		("(block (comment) (comment) (return_statement))", "(block (documentation_comment) (return_statement))", True),
		("(block (comment) (return_statement))", "(block (return_statement) (comment))", False),
		(
			"(or_pattern left: (parenthesized_pattern (constant_pattern (identifier))) right: (discard))",
			"(or_pattern left: (constant_pattern (parenthesized_expression (identifier))) right: (discard))",
			True
		),
		(
			"(or_pattern left: (parenthesized_pattern (constant_pattern (identifier))) right: (discard))",
			"(or_pattern left: (constant_pattern (identifier)) right: (discard))",
			False
		),
		(
			"(compilation_unit (file_scoped_namespace_declaration name: (identifier) (class_declaration) (enum_declaration)))",
			"(compilation_unit (file_scoped_namespace_declaration name: (identifier)) (class_declaration) (enum_declaration))",
			True
		),
		(
			"(compilation_unit (file_scoped_namespace_declaration name: (identifier) (class_declaration) (enum_declaration)))",
			"(compilation_unit (file_scoped_namespace_declaration name: (identifier)) (class_declaration))",
			False
		),
		(
			"(return_statement (conditional_access_expression condition: (identifier) " +
			"(member_access_expression expression: (member_binding_expression name: (identifier)) name: (identifier))))",
			"(return_statement (member_access_expression expression: (conditional_access_expression condition: (identifier) " +
			"(member_binding_expression name: (identifier))) name: (identifier)))",
			True
		),
		("(a (string_literal (string_literal_content)))", "(a (string_literal))", False)
	):
		if (common_csharp_tree(before) == common_csharp_tree(after)) != is_same:
			found.append("C# の木の表し方の違いと構文の違いの区別を誤った")
	# コーパス・許可表・受理範囲・共通の形の正誤対の結果の返戻
	return found

def main() -> int:
	"""拡張前後の全文法のコーパスを比較し，不一致又は検査資産の欠落を失敗とする
	コーパスの総長 L・解析量 P・S 式の総長 S に対して O(L+P+S)
	戻値：
		検査が成功すれば０，不一致が有れば１
	送出例外：
		OSError: 検査の入力又はパーサーを扱えない場合
		ValueError: コーパスの構造が不正な場合
		RuntimeError: パーサー又は文法の形の検査が失敗した場合
	"""
	# 比較と形の検査の実行設定
	for problem in self_check():
		print("FAIL grammar extension checker:", problem)
		# チェッカーの正誤対の失敗の返戻
		return 1
	parser: argparse.ArgumentParser = argparse.ArgumentParser()
	parser.add_argument("--original", type=pathlib.Path)
	parser.add_argument("--extended", type=pathlib.Path)
	parser.add_argument("--shapes-only", action="store_true")
	parser.add_argument("--source-dir", type=pathlib.Path, required=True)
	parser.add_argument("--work-dir", type=pathlib.Path, required=True)
	args: argparse.Namespace = parser.parse_args()
	# 拡張のスクリプトの名前を `Grammars.cmake` と同じく文法名の `-` の区切を除いた `PascalCase` で作り，文法名と１対１に対応付ける
	scripts: dict[str, str] = {}
	for relative, prepare in GRAMMARS.values():
		grammar: str = relative.split("/")[0]
		if (
			prepare != "Prepare" + "".join(part[:1].upper() + part[1:] for part in grammar.split("-")) + ".mjs" or
			scripts.setdefault(prepare, grammar) != grammar
		):
			raise RuntimeError("grammar extension script name differs from Grammars.cmake: " + grammar + ": " + prepare)
	if (
		(prepared := {scripts.get(path.name, path.name) for path in (args.source_dir / "tools").glob("Prepare*.mjs")}) !=
		set(scripts.values())
	):
		raise RuntimeError("grammar extension coverage mismatch: " + ", ".join(sorted(prepared)))
	if args.shapes_only:
		shapes: int = verify_shapes(args.source_dir.resolve(), args.work_dir.resolve())
		print(f"grammar shapes: {shapes} rejected changes, 0 failed")
		# ホスト側での文法の形の検査の成功の返戻
		return 0
	if args.original is None or args.extended is None:
		parser.error("--original and --extended are required for corpus comparison")
	if args.original.resolve() == args.extended.resolve():
		raise ValueError("original and extended parsers must be separate executables")
	# `vendor` のコーパスの前後比較
	extras: frozenset[str] = php_extras(args.source_dir)
	count: int = 0
	failures: int = 0
	used: set[tuple[str, str, str]] = set()
	for grammar, (relative, _) in GRAMMARS.items():
		corpus: pathlib.Path = args.source_dir / "vendor" / ("tree-sitter-" + relative.split("/")[0]) / "test/corpus"
		files: list[pathlib.Path] = sorted(path for path in corpus.rglob("*") if path.is_file())
		if not files:
			raise RuntimeError("missing corpus: " + str(corpus))
		for path in files:
			for title, source in corpus_cases(path.read_bytes().decode("UTF-8")):
				if (languages := re.findall(r"^:language\((\w+)\)$", title, re.M)) and grammar not in languages:
					# 見出の属性で他の文法だけに限るテストケースを除く
					continue
				key: tuple[str, str, str] = grammar, path.relative_to(corpus).as_posix(), title
				before, after = compared_trees(args.original, args.extended, source, grammar, extras)
				count += 1
				if (
					before != after and
					(key in ALLOWED_CHANGES or key in ALLOWED_CORPUS_REPLACEMENTS or key in CORRECTED_CORPUS_SOURCES or key in REJECTED_INPUTS)
				):
					used.add(key)
				if key in CORRECTED_CORPUS_SOURCES:
					moved: str|None = replace_declared(CORRECTED_CORPUS_SOURCES[key], source)
					if moved is None:
						raise RuntimeError("corpus source differs from its declared replacement: " + ": ".join(key))
					before, after = compared_trees(args.original, args.extended, moved, grammar, extras)
					if ERROR_NODE.search(before):
						raise RuntimeError("replaced corpus source is unreadable: " + ": ".join(key))
				if (
					not is_allowed_change(key, before, after) and not (grammar in ("c-sharp", "rust") and is_newly_accepted(before, after)) and
					not (key in REJECTED_INPUTS and ERROR_NODE.search(after))
				):
					failures += 1
					print("FAIL grammar extension:", key, "\nbefore:", before, "\nafter:", after)
	for key in (
		ALLOWED_CHANGES.keys() | ALLOWED_CORPUS_REPLACEMENTS.keys() | CORRECTED_CORPUS_SOURCES.keys() |
		{key for key in REJECTED_INPUTS if len(key) == 3}
	) - used:
		failures += 1
		print("FAIL unused grammar extension allowance:", key)
	# 文法毎の入力とゴールデンテストの照合
	for inputs, problems in (
		verify_goldens(args.source_dir, args.original, args.extended),
		verify_native_extensions(args.original, args.extended),
		verify_c_family_inputs(args.original, args.extended),
		verify_enum_base_inputs(args.original, args.extended),
		verify_atomic_inputs(args.original, args.extended),
		verify_literal_extensions(args.extended),
		verify_scanner_letters(args.original, args.extended),
		verify_cpp_inputs(args.original, args.extended),
		verify_rust_inputs(args.original, args.extended),
		verify_kotlin_inputs(args.original, args.extended),
		verify_swift_inputs(args.source_dir, args.original, args.extended),
		verify_javascript_inputs(args.original, args.extended),
		verify_typescript_inputs(args.original, args.extended),
		verify_reading_inputs(args.source_dir, args.original, args.extended),
		verify_scss_inputs(args.original, args.extended)
	):
		count += inputs
		failures += problems
	print(f"grammar extensions: {count} inputs, {failures} failed")
	# 全比較の終了コードの返戻
	return 1 if failures else 0

if __name__ == "__main__":
	sys.exit(main())
