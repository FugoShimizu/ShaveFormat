#! /usr/bin/env python3
"""`vendor` のコーパスを元の文法と拡張した文法で解析し，意図しない構文木の変更を検出する"""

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

# 同じ入力の先行するメンバーの既定の定義と，比較演算子の仮引数
CPP_COMPARISON_PARAMETER: str = (
	"(parameter_declaration type: (type_identifier) (type_qualifier) declarator: (abstract_reference_declarator))"
)

CPP_COMPARISON_MEMBER: str = (
	"(translation_unit (struct_specifier name: (type_identifier) body: (field_declaration_list (function_definition " +
	"type: (placeholder_type_specifier (auto)) declarator: (function_declarator declarator: (operator_name) parameters: " +
	f"(parameter_list {CPP_COMPARISON_PARAMETER})) (default_method_clause)) (friend_declaration "
)

# Kotlin のアノテーション付の文の検査の，`if` の本体の代入より前の文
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
	"(variable_declaration (simple_identifier)) (range_expression (integer_literal) (integer_literal))) " +
	"(annotated_expression (annotation (user_type (type_identifier))) (assignment " +
	"(directly_assignable_expression (simple_identifier)) (call_expression (simple_identifier) " +
	"(call_suffix (value_arguments))))) "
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
	"(variable_declaration (simple_identifier)) (range_expression (integer_literal) (integer_literal))) " +
	"(annotated_expression (annotation (user_type (type_identifier))) (assignment " +
	"(directly_assignable_expression (simple_identifier)) (call_expression (simple_identifier) " +
	"(call_suffix (value_arguments))))) "
)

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

# 許可は入力の識別子と変更前後の S 式を完全一致で限定する
# 新しい拡張が既存のコーパスを直す場合だけ，仕様から定めた差を此処へ追加する
ALLOWED_CHANGES: dict[tuple[str, str, str], tuple[str, str]] = {
	# `if` の本体のアノテーション付の代入を，`if` を左辺とする代入でなく本体の代入の文へ訂正する
	("kotlin", "jetbrains/annotation/at/blockLevelExpressions.txt", "JetBrains PSI: annotation/at/blockLevelExpressions"):
	(KOTLIN_ANNOTATED_PREFIX + KOTLIN_ANNOTATED_IF_MISREAD, KOTLIN_ANNOTATED_PREFIX + KOTLIN_ANNOTATED_IF),
	(
		"kotlin",
		"jetbrains/annotation/at/blockLevelExpressionsNoNewLine.txt",
		"JetBrains PSI: annotation/at/blockLevelExpressionsNoNewLine"
	): (KOTLIN_ANNOTATED_NO_NEWLINE_PREFIX + KOTLIN_ANNOTATED_IF_MISREAD, KOTLIN_ANNOTATED_NO_NEWLINE_PREFIX + KOTLIN_ANNOTATED_IF),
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
	# Ruby が受理しない `rescue` の無い `else` を，`begin` の本体の節でなく入力のエラーへ訂正する
	("ruby", "control-flow.txt", "begin with else"):
	("(program (begin (identifier) (else (identifier))))", "(program (begin (ERROR (identifier)) (identifier)))"),
	# 括弧で囲むデコレーターの `super` を，名前でなく予約語として読む
	**{
		(grammar, "declarations.txt", "Decorator with parenthesized expression"):
		(TYPESCRIPT_SUPER_DECORATOR.format("identifier"), TYPESCRIPT_SUPER_DECORATOR.format("super")) for grammar in
		("tsx", "typescript")
	}
}

# 先頭のクラスの誤読だけを訂正し，後続の木は全文を同一性の照合へ残す
ALLOWED_GOLDEN_PREFIXES: dict[tuple[str, str], tuple[str, str]] = {
	("typescript", "typescript/comment_declaration_member_anchors.in"): (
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
HTML_CLOSE_GOLDEN_TREES: dict[str, str] = {
	"comment_html_close_module":
	"(program (export_statement declaration: (lexical_declaration (variable_declarator name: (identifier) value: (number)))) " +
	"(variable_declaration (variable_declarator name: (identifier) " +
	"value: (parenthesized_expression (identifier) (html_comment)))) " +
	"(expression_statement (call_expression function: (identifier) arguments: (arguments (identifier) (html_comment)))) " +
	"(expression_statement (call_expression function: (identifier) arguments: (arguments (number)))))"
}

# 既存の括弧テスト中の誤読だけを，型引数と実引数を持つ呼出へ訂正する
IMPORT_CALL: str = "(call_expression function: (import) arguments: (arguments (string (string_fragment))))"
IMPORT_QUERY: str = f"(type_query {IMPORT_CALL})"
MISREAD_QUERY_LEFT: str = f"(binary_expression left: (identifier) right: (unary_expression argument: {IMPORT_CALL}))"

# 元の Kotlin の文法が `val` / `var` の無い要素で始まる括弧を分解宣言と読んだ木
KOTLIN_NAME_DESTRUCTURING: re.Pattern[str] = re.compile(
	r"\(destructuring_declaration (?:\(modifiers (?:\([^()]*\) ?)*\) )?\(multi_variable_declaration \(variable_declaration \(simple_identifier"
)

# 元の Kotlin の文法が `if` の式を代入の左辺と読んだ木
KOTLIN_IF_ASSIGNMENT_TARGET: re.Pattern[str] = re.compile(r"\(directly_assignable_expression \(if_expression ")
# HTML の既存のトークンの拡張を当てた本文のトークン（元の本文の規則と，本文の単独の `&`，`>`）
HTML_LEXICAL_TEXT: re.Pattern[str] = re.compile(r"[^<>&\s]([^<>&]*[^<>&\s])?|[&>]")

# HTML の既存のトークンの拡張を使う原文と，元の文法が同じ範囲を１つの本文又はコメントと読む同じ長さの置換
HTML_LEXICAL_PIECES: tuple[tuple[str, str], ...] = (
	("a & b > c ", "a x b x c "),
	("a & b", "a x b"),
	("<?xml version=\"1.0\"?>", "<!--" + "x" * 14 + "-->")
)

# HTML の構文木のエラーのノードの種類
HTML_ERROR_KINDS: tuple[str, ...] = "ERROR", "erroneous_end_tag", "MISSING"

TYPE_QUERY_REPLACEMENTS: tuple[tuple[str, str], ...] = (
	(
		f"(arguments {MISREAD_QUERY_LEFT} (binary_expression left: (identifier) right: (parenthesized_expression (identifier))))",
		"(arguments (call_expression function: (identifier) " +
		f"type_arguments: (type_arguments {IMPORT_QUERY} (type_identifier)) arguments: (arguments (identifier))))"
	),
	(
		f"(binary_expression left: {MISREAD_QUERY_LEFT} right: (parenthesized_expression (string (string_fragment))))",
		f"(call_expression function: (identifier) type_arguments: (type_arguments {IMPORT_QUERY}) " +
		"arguments: (arguments (string (string_fragment))))"
	),
	(
		f"(binary_expression left: {MISREAD_QUERY_LEFT} " +
		"right: (call_expression function: (parenthesized_expression (identifier)) arguments: (arguments (identifier))))",
		"(call_expression function: (call_expression function: (identifier) " +
		f"type_arguments: (type_arguments {IMPORT_QUERY}) arguments: (arguments (identifier))) arguments: (arguments (identifier)))"
	),
	(
		f"(binary_expression left: {MISREAD_QUERY_LEFT} right: (member_expression " +
		"object: (parenthesized_expression (string (string_fragment))) property: (property_identifier)))",
		"(member_expression object: (call_expression function: (identifier) " +
		f"type_arguments: (type_arguments {IMPORT_QUERY}) arguments: (arguments (string (string_fragment)))) " +
		"property: (property_identifier))"
	)
)

# TypeScript の式の優先順位の誤読の訂正に使う子の木
TYPESCRIPT_PAIR: str = "(binary_expression left: (identifier) right: (identifier))"

TYPESCRIPT_MISREAD_LIST: str = (
	"(binary_expression left: (instantiation_expression (identifier) " +
	"type_arguments: (type_arguments (type_identifier) (type_identifier))) right: (identifier))"
)

TYPESCRIPT_MEMBER: str = "(member_expression object: (identifier) property: (property_identifier))"

# 後置の `!` は直前の一次式に掛かり，`>=`，`>>=` を含む並びは型引数と為らない
TYPESCRIPT_OPERAND_REPLACEMENTS: tuple[tuple[str, str], ...] = TYPE_QUERY_REPLACEMENTS + ((
	f"(non_null_expression {TYPESCRIPT_PAIR})",
	"(binary_expression left: (identifier) right: (non_null_expression (identifier)))"
), (
	"(non_null_expression (unary_expression argument: (identifier)))",
	"(unary_expression argument: (non_null_expression (identifier)))"
), (f"(arguments {TYPESCRIPT_MISREAD_LIST})", f"(arguments {TYPESCRIPT_PAIR} {TYPESCRIPT_PAIR})"), (
	f"(array {TYPESCRIPT_MISREAD_LIST})",
	f"(array {TYPESCRIPT_PAIR} (augmented_assignment_expression left: (identifier) right: (identifier)))"
), (TYPESCRIPT_MISREAD_LIST, f"(sequence_expression {TYPESCRIPT_PAIR} {TYPESCRIPT_PAIR})"))

# `as`，`satisfies` は関係演算子と同じ優先順位で，等価・論理の演算子より先，`await` より後に結び付く
TYPESCRIPT_PRECEDENCE_REPLACEMENTS: tuple[tuple[str, str], ...] = (
	TYPESCRIPT_OPERAND_REPLACEMENTS + tuple(
		(
			before.format(f"(binary_expression left: {TYPESCRIPT_MEMBER} right: {operand})"),
			f"(binary_expression left: {TYPESCRIPT_MEMBER} right: {before.format(operand)})"
		) for before, operand, count in (
			("(binary_expression left: (as_expression {} (predefined_type)) right: (number))", TYPESCRIPT_MEMBER, 1),
			("(binary_expression left: (satisfies_expression {} (predefined_type)) right: (number))", TYPESCRIPT_MEMBER, 1),
			("(as_expression (as_expression {} (predefined_type)) (predefined_type))", TYPESCRIPT_MEMBER, 1),
			("(satisfies_expression (as_expression {} (predefined_type)) (predefined_type))", TYPESCRIPT_MEMBER, 1),
			("(as_expression {} (union_type (predefined_type) (literal_type (null))))", TYPESCRIPT_MEMBER, 1),
			("(as_expression {} (predefined_type))", TYPESCRIPT_MEMBER, 11),
			("(satisfies_expression {} (predefined_type))", TYPESCRIPT_MEMBER, 10),
			("(as_expression {} (array_type (predefined_type)))", "(array (number))", 4),
			("(satisfies_expression {} (array_type (predefined_type)))", "(array (number))", 4),
			*(
				(
					"(" + kind + " {} (generic_type name: (type_identifier) type_arguments: (type_arguments (predefined_type) (predefined_type))))",
					"(object (pair key: (property_identifier) value: (number)))",
					4
				) for kind in ("as_expression", "satisfies_expression")
			)
		) for _ in range(count)
	) + (
		(
			"(await_expression (as_expression (as_expression (identifier) (predefined_type)) (type_identifier)))",
			"(as_expression (as_expression (await_expression (identifier)) (predefined_type)) (type_identifier))"
		),
		*(
			(
				"(await_expression (as_expression (identifier) (type_identifier)))",
				"(as_expression (await_expression (identifier)) (type_identifier))"
			),
		) * 2,
		(
			"(await_expression (satisfies_expression (identifier) (type_identifier)))",
			"(satisfies_expression (await_expression (identifier)) (type_identifier))"
		)
	)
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

# 条件付アクセスの受手は一次式に限り，二項式の優先順位は通常の演算子に従う
CSHARP_BINDING_MEMBER: str = "(member_access_expression expression: (identifier) name: (identifier))"

CSHARP_BINDING_ACCESS: str = (
	f"(conditional_access_expression condition: {CSHARP_BINDING_MEMBER} (member_binding_expression name: (identifier)))"
)

CSHARP_BINDING_EQUAL: str = f"(binary_expression left: {CSHARP_BINDING_ACCESS} right: {CSHARP_BINDING_MEMBER})"

CSHARP_BINDING_NONNULL: str = (
	"(binary_expression left: (member_access_expression expression: " + CSHARP_BINDING_MEMBER +
	" name: (identifier)) right: (null_literal))"
)

CSHARP_BINDING_OLD_ACCESS: str = (
	"(conditional_access_expression condition: (binary_expression left: " + CSHARP_BINDING_EQUAL +
	f" right: {CSHARP_BINDING_MEMBER}) (member_binding_expression name: (identifier)))"
)

# Swift の宣言の文の共通の接頭部
SWIFT_DECLARATION: str = (
	"(property_declaration (value_binding_pattern) name: (pattern bound_identifier: (simple_identifier)) value: "
)

# 型引数を持つ型の値・修飾名を，比較の連鎖へ読んだ誤読から型と後続のメンバーへ訂正する
SWIFT_TYPE_ARGUMENT_REPLACEMENTS: tuple[tuple[str, str], ...] = (
	(
		SWIFT_DECLARATION + "(comparison_expression lhs: (simple_identifier) rhs: (comparison_expression lhs: " +
		"(simple_identifier) rhs: (prefix_expression target: (self_expression))))) " + SWIFT_DECLARATION +
		"(comparison_expression lhs: (navigation_expression target: (simple_identifier) suffix: " +
		"(navigation_suffix suffix: (simple_identifier))) rhs: (comparison_expression lhs: " +
		"(simple_identifier) rhs: (prefix_expression target: (simple_identifier))))) " + SWIFT_DECLARATION +
		"(comparison_expression lhs: (simple_identifier) rhs: (comparison_expression lhs: " +
		"(simple_identifier) rhs: (bitwise_operation lhs: (simple_identifier) rhs: " +
		"(prefix_expression target: (self_expression)))))) " + SWIFT_DECLARATION +
		"(comparison_expression lhs: (navigation_expression target: (user_type (type_identifier) " +
		"(type_arguments name: (user_type (type_identifier)))) suffix: (navigation_suffix suffix: " +
		"(simple_identifier))) rhs: (comparison_expression lhs: (simple_identifier) rhs: " +
		"(prefix_expression target: (self_expression))))) " + SWIFT_DECLARATION +
		"(comparison_expression lhs: (simple_identifier) rhs: (comparison_expression lhs: " +
		"(tuple_expression value: (simple_identifier) value: (simple_identifier)) rhs: " +
		"(prefix_expression target: (self_expression))))) " + SWIFT_DECLARATION +
		"(comparison_expression lhs: (simple_identifier) rhs: (comparison_expression lhs: " +
		"(simple_identifier) rhs: (call_expression (prefix_expression target: (simple_identifier)) " +
		"(call_suffix (value_arguments))))))",
		SWIFT_DECLARATION + "(navigation_expression target: (user_type (type_identifier) (type_arguments name: (user_type " +
		"(type_identifier)))) suffix: (navigation_suffix suffix: (simple_identifier)))) " + SWIFT_DECLARATION +
		"(navigation_expression target: (user_type (type_identifier) (type_identifier) " +
		"(type_arguments name: (user_type (type_identifier)))) suffix: (navigation_suffix suffix: " + "(simple_identifier)))) " +
		SWIFT_DECLARATION + "(navigation_expression target: (user_type (type_identifier) (type_arguments name: (user_type " +
		"(type_identifier) (type_arguments name: (user_type (type_identifier)))))) suffix: " +
		"(navigation_suffix suffix: (simple_identifier)))) " + SWIFT_DECLARATION +
		"(navigation_expression target: (user_type (type_identifier) (type_arguments name: (user_type " +
		"(type_identifier))) (type_identifier) (type_arguments name: (user_type " +
		"(type_identifier)))) suffix: (navigation_suffix suffix: (simple_identifier)))) " + SWIFT_DECLARATION +
		"(navigation_expression target: (user_type (type_identifier) (type_arguments name: " +
		"(tuple_type element: (tuple_type_item name: (user_type (type_identifier))) element: " +
		"(tuple_type_item name: (user_type (type_identifier)))))) suffix: (navigation_suffix suffix: " + "(simple_identifier)))) " +
		SWIFT_DECLARATION + "(call_expression (navigation_expression target: (user_type (type_identifier) " +
		"(type_arguments name: (user_type (type_identifier)))) suffix: (navigation_suffix suffix: " +
		"(simple_identifier))) (call_suffix (value_arguments))))"
	),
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

# 関係パターンの被演算子へ取り込んだ型検査以下の優先順位の後続の演算を，型検査の外で結合する訂正
CSHARP_RELATIONAL_PATTERN: str = "(is_pattern_expression expression: (identifier) pattern: (relational_pattern "

CSHARP_RELATIONAL_OPERANDS: tuple[tuple[str, str], ...] = (
	(
		"(argument " + CSHARP_RELATIONAL_PATTERN +
		"(conditional_expression condition: (identifier) consequence: (identifier) alternative: (identifier)))))",
		"(argument (conditional_expression condition: " + CSHARP_RELATIONAL_PATTERN +
		"(identifier))) consequence: (identifier) alternative: (identifier)))"
	),
	(
		"(argument " + CSHARP_RELATIONAL_PATTERN + "(is_expression left: (integer_literal) right: (predefined_type)))))",
		"(argument (is_expression left: " + CSHARP_RELATIONAL_PATTERN + "(integer_literal))) right: (predefined_type)))"
	),
	(
		"(argument " + CSHARP_RELATIONAL_PATTERN + "(as_expression left: (integer_literal) right: (predefined_type)))))",
		"(argument (as_expression left: " + CSHARP_RELATIONAL_PATTERN + "(integer_literal))) right: (predefined_type)))"
	),
	(
		"(argument (binary_expression left: (identifier) right: " + CSHARP_RELATIONAL_PATTERN +
		"(conditional_expression condition: (identifier) consequence: (identifier) alternative: (identifier))))))",
		"(argument (conditional_expression condition: (binary_expression left: (identifier) right: " + CSHARP_RELATIONAL_PATTERN +
		"(identifier)))) consequence: (identifier) alternative: (identifier)))"
	)
)

# 括弧を除いた関係パターンの型検査に続く演算の，返戻の値の訂正
CSHARP_RELATIONAL_RETURNS: tuple[tuple[str, str], ...] = (
	(
		"(return_statement " + CSHARP_RELATIONAL_PATTERN +
		"(conditional_expression condition: (integer_literal) consequence: (identifier) " +
		"alternative: (prefix_unary_expression (identifier))))))",
		"(return_statement (conditional_expression condition: " + CSHARP_RELATIONAL_PATTERN + "(integer_literal))) consequence: " +
		"(identifier) alternative: (prefix_unary_expression (identifier))))"
	),
	(
		"(return_statement " + CSHARP_RELATIONAL_PATTERN + "(is_expression left: (integer_literal) right: (predefined_type)))))",
		"(return_statement (is_expression left: " + CSHARP_RELATIONAL_PATTERN + "(integer_literal))) right: (predefined_type)))"
	),
	(
		"(return_statement " + CSHARP_RELATIONAL_PATTERN + "(as_expression left: (integer_literal) right: (predefined_type)))))",
		"(return_statement (as_expression left: " + CSHARP_RELATIONAL_PATTERN + "(integer_literal))) right: (predefined_type)))"
	),
	(
		"(return_statement (binary_expression left: (identifier) right: " + CSHARP_RELATIONAL_PATTERN +
		"(binary_expression left: (integer_literal) right: (prefix_unary_expression (identifier)))))))",
		"(return_statement (binary_expression left: (binary_expression left: (identifier) right: " + CSHARP_RELATIONAL_PATTERN +
		"(integer_literal)))) right: (prefix_unary_expression (identifier))))"
	)
)

# 括弧を除いた関係パターンの型検査に続く論理和の，返戻の値の訂正
CSHARP_RELATIONAL_DISJUNCTION: tuple[tuple[str, str], ...] = (
	(
		"(return_statement " + CSHARP_RELATIONAL_PATTERN + "(binary_expression left: (integer_literal) right: (identifier)))))",
		"(return_statement (binary_expression left: " + CSHARP_RELATIONAL_PATTERN + "(integer_literal))) right: (identifier)))"
	),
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

# 括弧を除いた関係パターンの論理積に続く等値比較の，返戻の値の訂正
CSHARP_RELATIONAL_CONJUNCTION: tuple[tuple[str, str], ...] = (
	(
		"(return_statement (is_pattern_expression expression: (identifier) pattern: (and_pattern left: (relational_pattern " +
		"(integer_literal)) right: (relational_pattern (binary_expression left: (integer_literal) right: (identifier))))))",
		"(return_statement (binary_expression left: (is_pattern_expression expression: (identifier) pattern: (and_pattern left: " +
		"(relational_pattern (integer_literal)) right: (relational_pattern (integer_literal)))) right: (identifier)))"
	),
)

# 式として読める括弧の後に `*` が続く並びを，間接参照の型変換でなく乗算へ訂正する（C# 言語仕様 12.9.8）
CSHARP_DEREFERENCE_CAST: str = "(cast_expression type: (identifier) value: (prefix_unary_expression (identifier)))"

CSHARP_PARENTHESIZED_PRODUCTS: tuple[tuple[str, str], ...] = (
	(
		"(integer_literal)))))) (expression_statement (invocation_expression function: (identifier) arguments: (argument_list (argument " +
		CSHARP_DEREFERENCE_CAST +
		")))) (expression_statement (invocation_expression function: (identifier) arguments: (argument_list (argument " +
		CSHARP_DEREFERENCE_CAST + "))))",
		"(integer_literal)))))) (expression_statement (invocation_expression function: (identifier) arguments: (argument_list (argument " +
		CSHARP_DEREFERENCE_CAST +
		")))) (expression_statement (invocation_expression function: (identifier) arguments: (argument_list " +
		"(argument (binary_expression left: (parenthesized_expression (identifier)) right: (identifier))))))"
	),
	(
		"(cast_expression type: (identifier) (comment) value: (prefix_unary_expression (identifier))))))))))) (class_declaration",
		"(binary_expression left: (parenthesized_expression (identifier)) (comment) right: (identifier)))))))))) (class_declaration"
	)
)

# 型引数を持つ名前の括弧の後の `*` も，型変換でなく乗算として読む訂正
CSHARP_GENERIC_PRODUCT: tuple[str, str] = (
	"(argument (cast_expression type: (generic_name (identifier) (type_argument_list (identifier))) value: " +
	"(prefix_unary_expression (identifier))))",
	"(argument (binary_expression left: (parenthesized_expression (generic_name (identifier) (type_argument_list (identifier)))) " +
	"right: (identifier)))"
)

# 関係パターンの被演算子へ取り込んだ関係演算子より弱い代入・ラムダを，被演算子から外して入力のエラーとする訂正
CSHARP_RELATIONAL_WEAK_OPERANDS: tuple[tuple[str, str], ...] = (
	(
		"(relational_pattern (assignment_expression left: (identifier) right: (integer_literal)))",
		"(relational_pattern (ERROR) (integer_literal))"
	),
	(
		"(relational_pattern (lambda_expression parameters: (implicit_parameter) body: (identifier)))))))))",
		"(relational_pattern (identifier))))) (ERROR))))"
	)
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
		"(expression_statement (if_expression condition: (call_expression function: (break_expression) arguments: (arguments (generic_function function: (scoped_identifier path: (crate) name: (identifier)) type_arguments: (type_arguments (primitive_type))))) consequence: (block)",
		"(expression_statement (if_expression condition: (break_expression (parenthesized_expression (generic_function function: (scoped_identifier path: (crate) name: (identifier)) type_arguments: (type_arguments (primitive_type))))) consequence: (block)"
	)
)

# 入力は括弧を外す対照（フィールド・括弧の後の演算）の訂正も含む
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

ALLOWED_GOLDEN_REPLACEMENTS: dict[tuple[str, str], tuple[tuple[str, str], ...]] = {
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
	("java", "java/error_class_body_statement.in"): JAVA_CLASS_BODY_STATEMENT,
	("java", "java/error_class_body_statement.out"): JAVA_CLASS_BODY_STATEMENT,
	("java", "java/error_reserved_identifier.in"): JAVA_RESERVED_NAMES,
	("java", "java/error_reserved_identifier.out"): JAVA_RESERVED_NAMES,
	("python", "python/annotation_wrapping.in"): PYTHON_TYPE_CALL_ASSIGNMENTS,
	("python", "python/annotation_wrapping.out"): PYTHON_TYPE_CALL_ASSIGNMENTS,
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
	("c", "c/stringize_macro_arguments.in"): C_FUNCTION_TYPE_MACRO_ARGUMENTS,
	("c", "c/stringize_macro_arguments.out"): C_FUNCTION_TYPE_MACRO_ARGUMENTS,
	("c", "c/paren.in"): (
		(
			"(cast_expression type: (type_descriptor type: (type_identifier) declarator: " +
			"(abstract_function_declarator parameters: (parameter_list))) value: (parenthesized_expression (number_literal)))",
			"(call_expression function: (parenthesized_expression (call_expression function: (identifier) " +
			"arguments: (argument_list))) arguments: (argument_list (number_literal)))"
		),
	),
	("c-sharp", "csharp/paren.in"): (
		(
			"(cast_expression type: (array_type type: (identifier) rank: (array_rank_specifier (binary_expression left: (identifier) " +
			"right: (identifier)))) value: (prefix_unary_expression (identifier)))",
			"(binary_expression left: (parenthesized_expression (element_access_expression expression: (identifier) subscript: " +
			"(bracketed_argument_list (argument (binary_expression left: (identifier) right: (identifier)))))) right: (identifier))"
		),
	),
	("c-sharp", "csharp/paren_type_and_receiver_roles.in"): (*CSHARP_PARENTHESIZED_PRODUCTS, CSHARP_GENERIC_PRODUCT),
	("c-sharp", "csharp/paren_type_and_receiver_roles.out"): (CSHARP_GENERIC_PRODUCT,),
	("c-sharp", "csharp/operator_binding.out"): (
		(
			"(binary_expression left: (binary_expression left: " + CSHARP_BINDING_OLD_ACCESS +
			f" right: {CSHARP_BINDING_MEMBER}) right: {CSHARP_BINDING_NONNULL})",
			f"(binary_expression left: {CSHARP_BINDING_EQUAL} right: " +
			f"(binary_expression left: {CSHARP_BINDING_EQUAL} right: {CSHARP_BINDING_NONNULL}))"
		),
	),
	("c-sharp", "csharp/pattern_misread_combinator.in"): CSHARP_RELATIONAL_OPERANDS,
	("c-sharp", "csharp/pattern_misread_combinator.out"): CSHARP_RELATIONAL_OPERANDS,
	("c-sharp", "csharp/pattern_paren_operand.out"): CSHARP_RELATIONAL_DISJUNCTION,
	("c-sharp", "csharp/pattern_redundant_parens.out"): CSHARP_RELATIONAL_CONJUNCTION,
	("c-sharp", "csharp/pattern_relational_parens.out"): CSHARP_RELATIONAL_RETURNS,
	("c-sharp", "csharp/pattern_relational_weak_operand.in"): CSHARP_RELATIONAL_WEAK_OPERANDS,
	("c-sharp", "csharp/pattern_relational_weak_operand.out"): CSHARP_RELATIONAL_WEAK_OPERANDS,
	# 三項演算子の偽の枝の右結合と，改行の後のブロックコメントに続く前置の演算子の誤読だけを訂正する
	("swift", "swift/ternary_nested_false_branch.in"): (
		(
			SWIFT_DECLARATION + "(ternary_expression condition: (ternary_expression condition: (simple_identifier) if_true: " +
			"(integer_literal) if_false: (simple_identifier)) if_true: (integer_literal) if_false: " + "(integer_literal)))",
			SWIFT_DECLARATION + "(ternary_expression condition: (simple_identifier) if_true: (integer_literal) if_false: " +
			"(ternary_expression condition: (simple_identifier) if_true: (integer_literal) if_false: " + "(integer_literal))))"
		),
	),
	("swift", "swift/ternary_nested_false_branch.out"): (
		(
			SWIFT_DECLARATION + "(call_expression (simple_identifier) (call_suffix (value_arguments (value_argument name: " +
			"(value_argument_label (simple_identifier)) value: (ternary_expression condition: " +
			"(ternary_expression condition: (simple_identifier) if_true: (line_string_literal text: " +
			"(line_str_text)) if_false: (simple_identifier)) if_true: (line_string_literal text: " +
			"(line_str_text)) if_false: (line_string_literal text: (line_str_text)))))))) " + SWIFT_DECLARATION +
			"(call_expression (simple_identifier) (call_suffix (value_arguments (value_argument name: " +
			"(value_argument_label (simple_identifier)) value: (ternary_expression condition: " +
			"(ternary_expression condition: (simple_identifier) if_true: (line_string_literal text: " +
			"(line_str_text)) if_false: (simple_identifier)) if_true: (line_string_literal text: " +
			"(line_str_text)) if_false: (line_string_literal text: (line_str_text)))))))) " + SWIFT_DECLARATION +
			"(ternary_expression condition: (ternary_expression condition: (simple_identifier) if_true: " +
			"(integer_literal) if_false: (simple_identifier)) if_true: (integer_literal) if_false: " + "(integer_literal)))",
			SWIFT_DECLARATION + "(call_expression (simple_identifier) (call_suffix (value_arguments (value_argument name: " +
			"(value_argument_label (simple_identifier)) value: (ternary_expression condition: " +
			"(simple_identifier) if_true: (line_string_literal text: (line_str_text)) if_false: " +
			"(ternary_expression condition: (simple_identifier) if_true: (line_string_literal text: " +
			"(line_str_text)) if_false: (line_string_literal text: (line_str_text))))))))) " + SWIFT_DECLARATION +
			"(call_expression (simple_identifier) (call_suffix (value_arguments (value_argument name: " +
			"(value_argument_label (simple_identifier)) value: (ternary_expression condition: " +
			"(simple_identifier) if_true: (line_string_literal text: (line_str_text)) if_false: " +
			"(ternary_expression condition: (simple_identifier) if_true: (line_string_literal text: " +
			"(line_str_text)) if_false: (line_string_literal text: (line_str_text))))))))) " + SWIFT_DECLARATION +
			"(ternary_expression condition: (simple_identifier) if_true: (integer_literal) if_false: " +
			"(ternary_expression condition: (simple_identifier) if_true: (integer_literal) if_false: " + "(integer_literal))))"
		),
	),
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
	("swift", "swift/operator_forms.in"): SWIFT_TYPE_ARGUMENT_REPLACEMENTS,
	("swift", "swift/operator_forms.out"): SWIFT_TYPE_ARGUMENT_REPLACEMENTS,
	("rust", "rust/error_keyword_statement_start.in"): RUST_LET_RANGE_LEFT,
	("rust", "rust/error_keyword_statement_start.out"): RUST_LET_RANGE_LEFT,
	("rust", "rust/paren_value_type_control_roles.in"): RUST_PREFIX_RANGES,
	("rust", "rust/paren_value_type_control_roles.out"): RUST_PREFIX_RANGES,
	("rust", "rust/jump_value_tail_paren.in"): RUST_JUMP_VALUE_PARENS_INPUT,
	("rust", "rust/jump_value_tail_paren.out"): RUST_JUMP_VALUE_PARENS,
	("rust", "rust/paren_open_range_operand.out"): RUST_OPEN_RANGE_PREFIX_OPERANDS,
	("typescript", "typescript/error_zone_repeat.out"): (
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
	("typescript", "typescript/paren.in"): TYPESCRIPT_OPERAND_REPLACEMENTS,
	("typescript", "typescript/paren.out"): TYPESCRIPT_PRECEDENCE_REPLACEMENTS,
	("ruby", "ruby/method_body_constant_error.in"): RUBY_METHOD_CONSTANT_ASSIGNMENTS,
	("ruby", "ruby/method_body_constant_error.out"): RUBY_METHOD_CONSTANT_ASSIGNMENTS,
	("ruby", "ruby/method_parameter_constant_error.in"): RUBY_METHOD_PARAMETER_ASSIGNMENTS,
	("ruby", "ruby/method_parameter_constant_error.out"): RUBY_METHOD_PARAMETER_ASSIGNMENTS,
	("ruby", "ruby/method_heredoc_constant_error.in"): RUBY_METHOD_HEREDOC_ASSIGNMENTS,
	("ruby", "ruby/method_heredoc_constant_error.out"): RUBY_METHOD_HEREDOC_ASSIGNMENTS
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
	result: subprocess.CompletedProcess[str] = subprocess.run(
		[
			str(binary),
			"--spans" if spans else "--sexp",
			"-",
			{ "c-sharp": "cs", "rust": "rs", "kotlin": "kt", "javascript": "js", "typescript": "ts", "python": "py", "ruby": "rb" }.get(
				grammar,
				grammar
			)
		],
		input=source,
		capture_output=True,
		text=True,
		encoding="utf-8",
		errors="surrogateescape",
		check=False
	)
	if result.returncode or result.stderr or not result.stdout.strip():
		raise RuntimeError(f"{binary}: parser failed ({result.returncode}): {result.stderr}")
	# 入力を加工しないパーサーの木の返戻
	return result.stdout.strip()

def html_lexical_reading(original: pathlib.Path, source: str) -> list[list]:
	"""元の文法に HTML の既存のトークンの拡張（本文の単独の `&`, `>` と XML 宣言）を当てた文法の全ノードの列を，元の文法の木から作る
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
		"utf-32" if
		data.startswith((b"\xff\xfe\x00\x00", b"\x00\x00\xfe\xff")) else
		"utf-16" if data.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig"
	)
	try:
		# 本文と改行を保持したテキストの返戻
		return data.decode(encoding)
	except UnicodeDecodeError:
		if encoding != "utf-8-sig":
			raise
	# 上位バイトを１文字ずつ識別子にも読める文字へ対応させたテキストの返戻
	return "".join(chr(0X400 + byte - 0X80) if byte > 0X7F else chr(byte) for byte in data)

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
	return before == after or ALLOWED_CHANGES.get(key) == (before, after)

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
	if key in ALLOWED_GOLDEN_REPLACEMENTS:
		# 同じ訂正を並べた数を，訂正する形の出現数とする
		for (old, new), count in collections.Counter(ALLOWED_GOLDEN_REPLACEMENTS[key]).items():
			if before.count(old) != count:
				# 訂正する形が宣言した出現数と異なる場合の返戻
				return False
			before = before.replace(old, new)
		# 訂正した部分以外を含む全文の同一性の返戻
		return before == after
	if key not in ALLOWED_GOLDEN_PREFIXES:
		# 宣言の無い変更の場合の返戻
		return False
	old, new = ALLOWED_GOLDEN_PREFIXES[key]
	# 先頭の訂正と，後続の全文の同一性の返戻
	return before.startswith(old) and after == new + before[len(old):]

def verify_c_family_inputs(source_dir: pathlib.Path, original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""無名の幅指定の役割と，C, C++ の既存の正常な入力の木を照合する
	ファイル数 F・パスの最大長 D・入力の総長 L・解析量 P・S 式の総長 S に対して O(F D log(F+1)+L+P+S)
	引数：
		source_dir: ゴールデンテストの入力と期待を持つ作業ツリー
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗，又はゴールデンテストの入力が欠ける場合
		UnicodeDecodeError: 入力の BOM が示すエンコーディングとして不正な場合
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
	used: set[tuple[str, str]] = set()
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
		# 同じコロンを持つ名前付フィールド・通常の宣言・ラベル・節・条件式の木の保存
		for source in (
			"struct Box { unsigned alpha : 3, beta : 1; int count, total; };\n",
			"struct Box { unsigned alpha [[maybe_unused]] : 3; };\n",
			"struct Box { unsigned alpha [[maybe_unused]] [[deprecated]] : 3; };\n",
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
		# 関数の宣言子でない宣言子・終端を欠く宣言の後の条件付前処理と，関数の宣言子の後に無い `try` ブロックは，元の文法の木（エラーの回復を含む）を全文で保存する
		for source in (
			"int alpha\n#if 1\n;\n#endif\n",
			"int alpha = 1 2\n#if A\n;\n#elif B\n;\n#else\n;\n#endif\nint beta;\n",
			"int alpha = 1 2\n#ifdef X\n#define Q 1\n;\n#endif\nint beta;\n",
			"int alpha = 1 2\n#if A\nint beta;\n#endif\n",
			"int alpha(void) {\n\tint beta = 1 2\n#if 1\n\t;\n#endif\n\treturn 0;\n}\n",
			"extern \"C\" try { g(); } catch(...) { h(); }\n",
			"struct S {\n\tint a;\n\ttry { g(); } catch(...) { h(); }\n};\n"
		):
			before = sexpression(original, source, grammar)
			after = sexpression(extended, source, grammar)
			count += 1
			if before != after:
				failures += 1
				print("FAIL declaration before conditional changed:", grammar, source.strip(), "\nbefore:", before, "\nafter:", after)
		# 指示の行の余分なトークンは指示に含め，同じ行のコメントと次の行の宣言は分ける
		item: str = "(declaration type: (primitive_type) declarator: (identifier))"
		for source, expected in (
			(
				"#ifdef A\nint alpha;\n#else A\nint count;\n#endif A // note\nint total;\n",
				"(translation_unit (preproc_ifdef name: (identifier) " + item + " alternative: (preproc_else " + item + ")) (comment) " + item +
				")"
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
		# マクロと標準の演算子の実引数の文字列は呼出の実引数とし，処理系の独自の演算子の実引数へは広げない
		strings: str = (
			"(translation_unit (preproc_if condition: (binary_expression left: (call_expression function: (identifier) arguments: " +
			"(argument_list (string_literal (string_content)))) right: (call_expression function: (identifier) arguments: " +
			"(argument_list (string_literal (string_content)) (number_literal))))))"
		)
		for source in (
			"#if __has_include(\"alpha.h\") && CHECK(\"beta\", 1)\n#endif\n",
			"#if __has_embed(\"alpha\") && CHECK(\"beta\", 1)\n#endif\n"
		):
			after = sexpression(extended, source, grammar)
			count += 1
			if after != strings:
				failures += 1
				print("FAIL directive string argument:", grammar, source.strip(), "\nexpected:", strings, "\nafter:", after)
		for source in (
			"#if __has_warning(\"-Walpha\") || __has_include_next(\"alpha.h\")\n#endif\n",
			"#if defined(__has_warning) && __has_warning(alpha) || defined __has_include_next || __has_include_next(beta) > 1\n#endif\n"
		):
			before = sexpression(original, source, grammar)
			after = sexpression(extended, source, grammar)
			count += 1
			if before != after:
				failures += 1
				print("FAIL vendor directive operator changed:", grammar, source.strip(), "\nbefore:", before, "\nafter:", after)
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
		# 元の文法が正常に読むゴールデンテストの入力と期待は，全テキストの木を保存する
		paths: list[pathlib.Path] = (
			sorted(path for path in (source_dir / "test_data/golden" / grammar).glob("*") if path.suffix in (".in", ".out"))
		)
		if not paths:
			raise RuntimeError("missing C family golden inputs: " + grammar)
		for path in paths:
			source = read_golden_text(path)
			before = sexpression(original, source, grammar)
			if ERROR_NODE.search(before):
				continue
			after = sexpression(extended, source, grammar)
			count += 1
			key: tuple[str, str] = grammar, path.relative_to(source_dir / "test_data/golden").as_posix()
			is_allowed: bool = is_allowed_golden_change(key, before, after)
			if is_allowed and before != after:
				used.add(key)
			if not is_allowed:
				failures += 1
				print("FAIL C family golden tree changed:", path, "\nbefore:", before, "\nafter:", after)
	for key in sorted((ALLOWED_GOLDEN_PREFIXES.keys() | ALLOWED_GOLDEN_REPLACEMENTS.keys()) - used):
		if key[0] in ("c", "cpp"):
			failures += 1
			print("FAIL unused C family golden allowance:", key)
	# 無名フィールドと，既存の木の照合結果の返戻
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
		"_Imaginary long double"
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
	# 型名でない括弧の中身，型を伴わない `_Thread_local` の括弧，浮動小数点の基本型を伴わない C の複素数の型を拡張の枝で受理しない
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
	# 規格の組合せに無い複素数の型（整数の基本型・幅の指定だけとの組）は，元の文法の木の儘とする
	for source in "int _Complex alpha;", "unsigned _Complex alpha;", "short _Imaginary alpha;":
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
	"""JSX の本文を，言語の構造から手で定めた木で照合する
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
	# 独立した期待との照合結果の返戻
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
		before = sexpression(original, source, "cpp")
		after = sexpression(extended, source, "cpp")
		count += 1
		if before != after or ERROR_NODE.search(after):
			failures += 1
			print("FAIL C++ existing expression changed:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# 受理範囲・役割・既存の木の照合結果の返戻
	return count, failures

def verify_kotlin_inputs(source_dir: pathlib.Path, original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""上位型のコンストラクターの改行を跨ぐ実引数，改行後の文境界，既存の正常な入力の全ノードを照合する
	ファイル数 F・パスの最大長 D・入力の総長 L・解析量 P・構文木の総長 S に対して O(F D log(F+1)+L+P+S)
	引数：
		source_dir: ゴールデンテストの入力と期待を持つ作業ツリー
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗，又は入力が欠ける場合
		UnicodeDecodeError: 入力のエンコーディングとして不正な場合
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
	# プライマリーコンストラクター・アノテーションの改行の読みは元の文法の儘とする
	for source in "class Box\n(count: Int)\n", "@Mark\n(1) class Box\n":
		before: str = sexpression(original, source, "kotlin", True)
		after = sexpression(extended, source, "kotlin", True)
		count += 1
		if before != after:
			failures += 1
			print("FAIL Kotlin constructor boundary:", source, "\nbefore:", before, "\nafter:", after)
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
		"a - x"
	):
		source = "fun f(){\n" + line + "\n}\n"
		before = sexpression(original, source, "kotlin", True)
		after = sexpression(extended, source, "kotlin", True)
		count += 1
		if before != after:
			failures += 1
			print("FAIL Kotlin assignment changed:", source, "\nbefore:", before, "\nafter:", after)
	# 既存の正常な木は，無名トークン・範囲・フィールドも含めて保持する
	paths: list[pathlib.Path] = sorted((source_dir / "test_data/golden/kotlin").glob("*.in"))
	if not paths:
		raise RuntimeError("missing Kotlin golden inputs")
	for path in paths:
		for suffix in ".in", ".out":
			source = read_golden_text(path.with_suffix(suffix))
			plain: str = sexpression(original, source, "kotlin")
			if ERROR_NODE.search(plain):
				continue
			# 元の文法が代入を名前で始まる分解宣言と読む入力は，拡張後に其の読みが無く為る事だけを確かめる
			if KOTLIN_NAME_DESTRUCTURING.search(plain):
				after = sexpression(extended, source, "kotlin")
				count += 1
				if KOTLIN_NAME_DESTRUCTURING.search(after) or ERROR_NODE.search(after):
					failures += 1
					print("FAIL Kotlin golden destructuring misread kept:", path.with_suffix(suffix), "\nafter:", after)
				continue
			# 元の文法が最後の本体がブロックでない `if` を代入の左辺と読む入力は，拡張後に其の読みが無く為る事だけを確かめる
			# 最後の本体がブロックの `if` の式の左辺 (`if(c) { a } += 1`) は正しい読みで，下の既存の木の保持で照らす
			if KOTLIN_IF_ASSIGNMENT_TARGET.search(plain) and has_open_if_assignment_target(sexpression(original, source, "kotlin", True)):
				after = sexpression(extended, source, "kotlin")
				count += 1
				if has_open_if_assignment_target(sexpression(extended, source, "kotlin", True)) or ERROR_NODE.search(after):
					failures += 1
					print("FAIL Kotlin golden assignment target misread kept:", path.with_suffix(suffix), "\nafter:", after)
				continue
			before = sexpression(original, source, "kotlin", True)
			after = sexpression(extended, source, "kotlin", True)
			count += 1
			if before != after:
				failures += 1
				print("FAIL Kotlin golden tree changed:", path.with_suffix(suffix), "\nbefore:", before, "\nafter:", after)
	# コンストラクター・文境界と既存の木を照合した結果の返戻
	return count, failures

def verify_swift_inputs(source_dir: pathlib.Path, original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""既存の正常な木を保存し，読めなかった構文だけを新しく受理する事を確認する
	ファイル数 F・パスの最大長 D・入力の総長 L・解析量 P・S 式の総長 S に対して O(F D log(F+1)+L+P+S)
	引数：
		source_dir: ゴールデンテストの入力と期待を持つ作業ツリー
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: 入力が無い，又はパーサーが失敗した場合
		UnicodeDecodeError: ゴールデンテストを UTF-8 として読み込めない場合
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
				"(value_argument value: (simple_identifier))))))))"
			)
		)
		expected: str = sexpression(original, prefix, "swift")[:-1] + " " + expected_tail + ")"
		after = sexpression(extended, source, "swift")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Swift golden tuple or lambda tree:", candidate, "\nexpected:", expected, "\nafter:", after)
	# 元の文法が正常に読む全てのゴールデンテストの入力と期待は，無名のトークンとフィールドも含む全文の木を保存し，宣言した誤読の訂正だけを許す
	paths: list[pathlib.Path] = sorted((source_dir / "test_data/golden/swift").glob("*.in"))
	if not paths:
		raise RuntimeError("missing Swift golden inputs")
	used: set[tuple[str, str]] = set()
	for path in paths:
		for suffix in ".in", ".out":
			candidate = path.with_suffix(suffix)
			if not candidate.is_file():
				continue
			source = read_golden_text(candidate)
			before = sexpression(original, source, "swift")
			if ERROR_NODE.search(before):
				continue
			after = sexpression(extended, source, "swift")
			count += 1
			key: tuple[str, str] = "swift", candidate.relative_to(source_dir / "test_data/golden").as_posix()
			if before != after:
				if is_allowed_golden_change(key, before, after):
					used.add(key)
				else:
					failures += 1
					print("FAIL Swift golden tree changed:", candidate, "\nbefore:", before, "\nafter:", after)
			elif sexpression(original, source, "swift", True) != sexpression(extended, source, "swift", True):
				failures += 1
				print("FAIL Swift golden token or range changed:", candidate)
	for key in sorted((ALLOWED_GOLDEN_PREFIXES.keys() | ALLOWED_GOLDEN_REPLACEMENTS.keys()) - used):
		if key[0] == "swift":
			failures += 1
			print("FAIL unused Swift golden allowance:", key)
	# 条件コンパイルの専用構文を，呼出又は中置の演算へ読み替えない
	for source, expected in (
		("#if hasFeature(Alpha)\n#endif\n", "(source_file (directive (simple_identifier)) (directive))"),
		("#if hasAttribute(Sendable)\n#endif\n", "(source_file (directive (simple_identifier)) (directive))"),
		("#if compiler(>=5.9)\n#endif\n", "(source_file (directive (integer_literal) (integer_literal)) (directive))"),
		("#if swift(<6)\n#endif\n", "(source_file (directive (integer_literal)) (directive))")
	):
		after = sexpression(extended, source, "swift")
		count += 1
		if after != expected:
			failures += 1
			print("FAIL Swift compilation condition:", source.strip(), "\nexpected:", expected, "\nafter:", after)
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
		"let alpha: () -> sending Box = make()\n",
		"let alpha: nonisolated(nonsending) () async -> Void = make()\n",
		"prefix operator /\nlet alpha = /Box.alpha\n",
		"let alpha = { (alpha: Int!, count: Int!) in alpha }\n",
		"let alpha = [()]\n",
		"guard case 0..<3 = count else { return }\n"
	):
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if not is_newly_accepted(before, after):
			failures += 1
			print("FAIL Swift syntax extension:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# 改行の後のコメントの後に改行又は演算子が続く文の境界は，元の文法の木を保つ
	body: str = "(source_file (function_declaration name: (simple_identifier) body: (function_body (statements "
	for source in (
		"func alpha() {\n\tcount\n\t/* note */\n}\n",
		"func alpha() {\n\tcount\n\t// note\n}\n",
		"func alpha() {\n\tlet count = 1\n\t/*\n\t// note\n\t*/\n}\n",
		"func alpha() {\n\tcount\n\t/* note */\n\t.beta()\n}\n",
		"func alpha() {\n\tcount\n\t/* note */ + 1\n}\n",
		"let alpha = [\n\t1\n\t/* note */\n]\n"
	):
		before = sexpression(original, source, "swift")
		after = sexpression(extended, source, "swift")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL Swift comment boundary changed:", repr(source), "\nbefore:", before, "\nafter:", after)
	# 改行の後のブロックコメントと同じ行に続く前置の演算子は，コメントの前の改行で前の文から区切る
	source = "func alpha() {\n\tcount\n\t/* note */ -1\n}\n"
	expected = body + "(simple_identifier) (multiline_comment) (prefix_expression target: (integer_literal))))))"
	after = sexpression(extended, source, "swift")
	count += 1
	if after != expected:
		failures += 1
		print("FAIL Swift block comment after newline:", repr(source), "\nexpected:", expected, "\nafter:", after)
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
	# 既存の木と新しい受理範囲の照合結果の返戻
	return count, failures

def verify_javascript_inputs(source_dir: pathlib.Path, original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""JSX の名前の予約語と，既存の正常な JavaScript の木を照合する
	ファイル数 F・パスの最大長 D・入力の総長 L・解析量 P・S 式の総長 S に対して O(F D log(F+1)+L+P+S)
	引数：
		source_dir: ゴールデンテストの入力と期待を持つ作業ツリー
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗，又はゴールデンテストの入力が欠ける場合
		UnicodeDecodeError: ゴールデンテストのエンコーディングとして不正な場合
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
	# タグ付テンプレートの不完全なエスケープ・括弧で囲むデコレーター・`in` で始まる名前の行・文字列の中の `<!--`，`-->` を読む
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
	# 同じ行の閉じの後置の `--` と比較，及び元の文法が文の位置で読む閉じは，元の木を保つ
	for source in "(alpha /* c */ --> beta);\n", "alpha-->beta;\n", "alpha\n/* c */ --> beta\n":
		before = sexpression(original, source, "javascript")
		after = sexpression(extended, source, "javascript")
		count += 1
		if before != after:
			failures += 1
			print("FAIL JavaScript same-line close changed:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# 両方の入口の全ケースで，元の正常な木を変更しない
	for directory in "javascript", "javascriptreact":
		paths: list[pathlib.Path] = sorted((source_dir / "test_data/golden" / directory).glob("*.in"))
		if not paths:
			raise RuntimeError("missing JavaScript golden inputs: " + directory)
		for path in paths:
			for suffix in ".in", ".out":
				source = read_golden_text(path.with_suffix(suffix))
				before: str = sexpression(original, source, "javascript")
				if ERROR_NODE.search(before):
					continue
				after = sexpression(extended, source, "javascript")
				count += 1
				if before != after and after != HTML_CLOSE_GOLDEN_TREES.get(path.stem):
					failures += 1
					print("FAIL JavaScript golden tree changed:", path.with_suffix(suffix), "\nbefore:", before, "\nafter:", after)
	# 独立した期待と既存の木を照合した件数の返戻
	return count, failures

def verify_typescript_inputs(source_dir: pathlib.Path, original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""束縛名・文境界・型問合せの型引数と，既存の正常な入力の木を照合する
	ファイル数 F・パスの最大長 D・入力の総長 L・解析量 P・S 式の総長 S に対して O(F D log(F+1)+L+P+S)
	引数：
		source_dir: ゴールデンテストの入力と期待を持つ作業ツリー
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗，又はゴールデンテストの入力が欠ける場合
		UnicodeDecodeError: ゴールデンテストのエンコーディングとして不正な場合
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
	used: set[tuple[str, str]] = set()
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
		# 後置の `!`・型引数は直前の一次式，`as`，`satisfies` は関係演算子の優先順位で読み，値の呼出を含む型問合せは比較と読む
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
			)
		):
			expected = f"(program (expression_statement {expected}))"
			after = sexpression(extended, source, grammar)
			count += 1
			if after != expected:
				failures += 1
				print("FAIL TypeScript precedence:", grammar, source.strip(), "\nexpected:", expected, "\nafter:", after)
		# 型の演算子の位置の論理演算子は入力のエラーとする
		for source in "type A = b || c;\n", "type A = b && c;\n":
			after = sexpression(extended, source, grammar)
			count += 1
			if not ERROR_NODE.search(after):
				failures += 1
				print("FAIL TypeScript logical operator read as a type:", grammar, source.strip(), "\nafter:", after)
		# `import` の型・修飾子の並び・`in` で始まる名前の宣言と，括弧で囲むデコレーターを読む
		imported: str = (
			"(member_expression object: (call_expression function: (import) " +
			"arguments: (arguments (string (string_fragment)))) property: (property_identifier))"
		)
		for source, expected in (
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
		# 影響する２文法のゴールデンテストの全文でも，元の正常な木の変更を検出する
		paths: list[pathlib.Path] = sorted((source_dir / "test_data/golden" / directory).glob("*.in"))
		if not paths:
			raise RuntimeError("missing TypeScript golden inputs: " + directory)
		for path in paths:
			for suffix in ".in", ".out":
				source = read_golden_text(path.with_suffix(suffix))
				before = sexpression(original, source, grammar)
				if ERROR_NODE.search(before):
					continue
				after = sexpression(extended, source, grammar)
				count += 1
				key: tuple[str, str] = grammar, path.with_suffix(suffix).relative_to(source_dir / "test_data/golden").as_posix()
				is_allowed: bool = is_allowed_golden_change(key, before, after)
				if is_allowed and before != after:
					used.add(key)
				if not is_allowed:
					failures += 1
					print("FAIL TypeScript golden tree changed:", path.with_suffix(suffix), "\nbefore:", before, "\nafter:", after)
	for key in sorted((ALLOWED_GOLDEN_PREFIXES.keys() | ALLOWED_GOLDEN_REPLACEMENTS.keys()) - used):
		if key[0] in ("tsx", "typescript"):
			failures += 1
			print("FAIL unused TypeScript golden allowance:", key)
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
			("var using = alpha;\n", "(program (variable_declaration (variable_declarator name: (identifier) value: (identifier))))")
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
		("typescript", "using alpha = beta;\n"),
		("tsx", "using alpha = beta;\n"),
		("python", "exec(alpha())\n"),
		("python", "exec + alpha\n"),
		("python", "exec[alpha]\n")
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
	# 名前を保つ深さの無関係な構文エラーと，実際に名前を失う深さを区別
	formatter: pathlib.Path = extended.with_name("shavefmt" + extended.suffix)
	for tag, child, depths, lost in ("svg", "g", (100, 260, 300, 330), 340), ("math", "mrow", (150, 160), 170):
		for depth in depths + (lost,):
			leaf: str = "<path/>" if tag == "svg" else "<mi>x</mi>"
			source = f"<{tag}>" + f"<{child}>" * depth + leaf + f"</{child}>" * depth + f"</{tag}>\n<p>a  b</p></bogus>\n"
			result: subprocess.CompletedProcess[str] = (
				subprocess.run([str(formatter), "--stdin", "--lang", "html"], input=source, capture_output=True, text=True, check=False)
			)
			after = sexpression(extended, source, "html")
			is_lost: bool = depth == lost
			count += 1
			if (
				result.returncode or ("nesting exceeds parser limit" in result.stderr) != is_lost or ("[skip]" in result.stderr) != is_lost or
				is_lost and result.stdout != source or
				not is_lost and ("parser recognition failed" not in result.stderr or after != sexpression(original, source, "html"))
			):
				failures += 1
				print("FAIL HTML serialized name limit:", tag, depth, result.stderr)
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
	for name, source, shallow in sweeps:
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
		result = subprocess.run(
			[str(formatter), "--stdin", "--lang", "html"],
			input=source,
			capture_output=True,
			text=True,
			check=False
		)
		count += 1
		if (
			result.returncode or ("nesting exceeds parser limit" in result.stderr) != is_misread or
			("[skip]" in result.stderr) != is_misread or is_misread and result.stdout != source
		):
			failures += 1
			print("FAIL HTML lost name skip:", name, is_misread, result.stderr)
	# 名前空間・XML の契約・文脈を開く要素や名前の要る終了タグ・葉が，元の文法の名前を失う深さの前後に在る形を流す
	# 自己終了の葉は，其の要素自身が名前を失う深さを含める
	# 外側の `html` を閉じない形は，内側を全て終了タグで閉じ，元の文法もエラー無く読む
	# 元の文法がエラー無く読む入力は，名前を失った位置のノードを除いた拡張後の木が元の木と一致して整形するか，其のノードとエラーを持ち原文の儘見送る
	# 元の文法がエラーを持つ入力も，マーカーの有る範囲では双方の木の一致又はマーカーとエラーを持つ見送を検査する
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
	# 本文の単独の `&`，`>` と XML 宣言（元の文法に当てた既存のトークンの拡張）を，名前の喪失・状態の溢れで元の読みへ切り替わる深さと組む
	# 閉じる形と入力の終わりで閉じる形の何方も，元の読みへ切り替えた文書はトークンの拡張を当てた元の文法の木と一致して整形するか，マーカーとエラーを持ち原文の儘見送る
	boundaries.extend(
		(prefix + opening, repeated, leaf, rest if is_closed else "", "", depths) for prefix in
		("a & b > c ", "<?xml version=\"1.0\"?>\n") for opening, repeated, rest, depths in (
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
		("", "<!DOCTYPE html>\n", "a & b > c ", "<?xml version=\"1.0\"?>\n") for opening, repeated, leaf, depths in (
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
		for depth in depths:
			source = opening + repeated * depth + leaf + closing * depth + rest
			before_nodes: list[list] = html_lexical_reading(original, source)
			after_nodes: list[list] = [json.loads(line) for line in sexpression(extended, source, "html", True).splitlines()]
			has_lost_marker: bool = any(node[2] == "lost_tag_names" for node in after_nodes)
			has_lost_error: bool = has_lost_marker and any(node[2] in HTML_ERROR_KINDS for node in after_nodes)
			result = subprocess.run(
				[str(formatter), "--stdin", "--lang", "html"],
				input=source,
				capture_output=True,
				text=True,
				check=False
			)
			is_skipped: bool = "nesting exceeds parser limit" in result.stderr and "[skip]" in result.stderr and result.stdout == source
			is_correct: bool = not any(node[2] in HTML_ERROR_KINDS for node in before_nodes)
			is_matched: bool = [node for node in after_nodes if node[2] != "lost_tag_names"] == before_nodes
			is_eof: bool = eof_cases.pop(source, None) is not None
			count += 1
			if (
				result.returncode or is_skipped != has_lost_error or
				(is_correct and is_kept or not has_lost_error and (is_correct or has_lost_marker)) and not is_matched or
				is_eof and not (has_lost_marker and is_matched)
			):
				failures += 1
				print("FAIL HTML lost name boundary:", opening, repeated, leaf, depth, has_lost_error, is_eof, result.stderr)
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
		"<script src=<%= a %>/b.js></script>\n",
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
	# 新たに拡張する言語も，`golden` 全体の正常な入力と期待の木を保つ
	for directory, grammar in ("python", "python"), ("css", "scss"), ("scss", "scss"), ("html", "html"):
		paths: list[pathlib.Path] = sorted((source_dir / "test_data/golden" / directory).glob("*.in"))
		if not paths:
			raise RuntimeError("missing golden inputs: " + directory)
		for path in paths:
			for suffix in ".in", ".out":
				if suffix == ".out" and not path.with_suffix(suffix).exists() and path.with_suffix(".fail").is_file():
					continue
				# エンコーディングと改行の検査用の入力も，元のバイト列でパーサーへ渡す
				source = path.with_suffix(suffix).read_bytes().decode("utf-8", "surrogateescape")
				before = sexpression(original, source, grammar)
				if ERROR_NODE.search(before):
					continue
				after = sexpression(extended, source, grammar)
				count += 1
				# 宣言した誤読の訂正だけを許し，宣言の使用は SCSS の入力の照合で確かめる
				if not is_allowed_golden_change((grammar, f"{directory}/{path.with_suffix(suffix).name}"), before, after):
					failures += 1
					print("FAIL existing golden reading:", path.with_suffix(suffix), "\nbefore:", before, "\nafter:", after)
	# 独立した期待と既存の木を照合した件数の返戻
	return count, failures

def verify_scss_inputs(source_dir: pathlib.Path, original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""CSS の値と SCSS の名前・文境界を確認し，既存の正常な木の変更を拒否する
	ファイル数 F・パスの最大長 D・入力の総長 L・解析量 P・S 式の総長 S に対して O(F D log(F+1)+L+P+S)
	引数：
		source_dir: ゴールデンテスト の入力と期待を持つ作業ツリー
		original: 元の文法をリンクした `dumpast`
		extended: 拡張した文法をリンクした `dumpast`
	戻値：
		検査した入力数と不一致の件数
	送出例外：
		OSError: 入力又はパーサーを扱えない場合
		RuntimeError: パーサーが失敗，又は ゴールデンテスト が欠ける場合
		UnicodeDecodeError: 入力を UTF-8 として読み込めない場合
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
		"(keyframes_statement (at_keyword) (keyframes_name (interpolation (variable))) (keyframe_block_list (at_rule (at_keyword)))) " +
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
	for source in "red !importantly", "red !important-alpha", "red !importantä":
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
	# 補間した名前を１つの関数へ読み，後続の宣言を同じ本体へ残す
	for name in "alpha-#{$alpha}", "#{$alpha}", "alpha-#{$alpha}-#{$beta}", r"\61 lpha-#{$alpha}-2x":
		source = f"a{{width:{name}(1);height:2px;}}\n"
		after = sexpression(extended, source, "scss")
		count += 1
		if ERROR_NODE.search(after) or after.count("(call_expression ") != 1 or after.count("(declaration ") != 2:
			failures += 1
			print("FAIL SCSS interpolated function boundary:", repr(source), "\nafter:", after)
	# 補間でない # と，名前のエスケープを持つ値の既存の読取は変えない
	for value in "alpha#", "alpha#beta", r"alpha\#beta":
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
		".a{{@include alpha($beta:{0});}}\n"
	):
		source = template.format("url(https://x.test/a.png)")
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
	for value in "url(a{b.png)", "url(a}b.png)", "URL( a{b.png )", "url(data:image/png;base64,AAAA)", "url(a/*b)", r"url(a\)b)":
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
	# 閉じの欠落と，`@include` の後の文境界の欠落を正常な木へ変えない
	for source in (
		"a{width:1px;\n",
		"a{width:alpha(1;}\n",
		"a{@include alpha width:1px;}\n",
		"<alpha type=\"beta\">a{width:1px;}</alpha>\n",
		"<alpha (beta)>a{width:1px;}</alpha>\n",
		"<alpha [beta]>a{width:1px;}</alpha>\n",
		"a{width:1px;} <!-- alpha -->\n"
	):
		after = sexpression(extended, source, "scss")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL SCSS invalid boundary accepted:", source.strip(), "\nafter:", after)
	# 単位の `%` に密着した演算子・数値も，元の文法の二項式・値の並びの木を保つ
	for value in "calc(100%/3 - 0.5rem)", "calc(100%*2)", "calc(50%/2)", "calc(100%-1px)", "calc(100%+1px)":
		source = f"a{{width:{value};}}\n"
		before = sexpression(original, source, "scss")
		after = sexpression(extended, source, "scss")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL SCSS percentage operand changed:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# Sass，CSS の文法が受理しない古いプロパティーの接頭記号とミックスイン名の補間を，正常な木へ変えない
	for source in (
		"a{*width:1px;}\n",
		"a{@include alpha-#{$beta};}\n",
		"a{@include alpha.beta-#{$gamma};}\n",
		"@mixin alpha-#{$beta}{}\n"
	):
		after = sexpression(extended, source, "scss")
		count += 1
		if not ERROR_NODE.search(after):
			failures += 1
			print("FAIL SCSS unsupported form accepted:", source.strip(), "\nafter:", after)
	# 回復する木も，適応が認識する数値・空値の構造を変えない
	# 本文を含む既存の `golden` と別に，最小の入力を全文で照合する
	for source in (
		"a{--alpha:;--beta: ;}\n",
		"a{--alpha:}\n",
		"a{alpha: - 1px;beta: + 1px;}\n",
		"a{alpha: -$alpha;beta: +$alpha;}\n"
	):
		before: str = sexpression(original, source, "scss")
		after: str = sexpression(extended, source, "scss")
		count += 1
		if before != after:
			failures += 1
			print("FAIL SCSS adaptation tree changed:", source.strip(), "\nbefore:", before, "\nafter:", after)
	# 元の木を正常に得れた入力は，修復対象へ混ぜず，宣言した誤読の訂正を除く全文の一致を要求する
	used: set[tuple[str, str]] = set()
	for directory in "css", "scss":
		paths: list[pathlib.Path] = sorted((source_dir / "test_data/golden" / directory).glob("*.in"))
		if not paths:
			raise RuntimeError("missing stylesheet golden inputs: " + directory)
		for path in paths:
			for suffix in ".in", ".out":
				source: str = read_golden_text(path.with_suffix(suffix))
				before: str = sexpression(original, source, "scss")
				if ERROR_NODE.search(before):
					continue
				after = sexpression(extended, source, "scss")
				count += 1
				key: tuple[str, str] = "scss", f"{directory}/{path.with_suffix(suffix).name}"
				is_allowed: bool = is_allowed_golden_change(key, before, after)
				if is_allowed and before != after:
					used.add(key)
				if not is_allowed:
					failures += 1
					print("FAIL SCSS golden tree changed:", path.with_suffix(suffix), "\nbefore:", before, "\nafter:", after)
	for key in sorted((ALLOWED_GOLDEN_PREFIXES.keys() | ALLOWED_GOLDEN_REPLACEMENTS.keys()) - used):
		if key[0] == "scss":
			failures += 1
			print("FAIL unused SCSS golden allowance:", key)
	# 値の受理と既存の木の保存の照合結果の返戻
	return count, failures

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
			("type_qualifier", "members", 6, "value")
		),
		"cpp": (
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
			("operator_cast_definition", "members", 2, "name"),
			("delete_method_clause", "members", 1, "value"),
			("constructor_or_destructor_definition", "members", 2, "members", 4, "name"),
			("_function_postfix", "type"),
			("_string", "type")
		),
		"c-sharp": (
			("_pointer_indirection_expression", "content", "members", 1, "members", 0, "name"),
			("_pointer_indirection_expression", "value"),
			("expression", "members", 0, "name"),
			("invocation_expression", "value"),
			("postfix_unary_expression", "value"),
			("preproc_line", "members", 1, "members", 2, "members", 1, "members", 0, "name"),
			("preproc_line", "members", 1, "members", 3, "members", 12, "name"),
			("preproc_pragma", "members", 1, "members", 1, "members", 0, "value"),
			("string_literal", "members", 1, "content", "members", 1, "name"),
			("_reserved_identifier", "type"),
			("assignment_expression", "members", 0, "content", "name"),
			("_attribute_list", "members", 1, "name"),
			("preproc_else_in_attribute_list", "content", "members", 1, "members", 0, "name"),
			("is_pattern_expression", "value"),
			("relational_pattern", "type")
		),
		"java": (
			("spread_parameter", "members", 2, "value"),
			("spread_parameter", "members", 3, "content", "name"),
			("record_pattern", "members", 0, "members", 2, "name"),
			("record_pattern_component", "members", 1, "members", 0, "name"),
			("constructor_body", "members", 1, "members", 0, "name")
		),
		"go": (
			("const_declaration", "members", 0, "value"),
			("const_declaration", "members", 1, "members", 1, "members", 1, "content", "members", 0, "name"),
			("var_spec_list", "members", 1, "content", "members", 0, "name"),
			("var_spec_list", "members", 2, "value")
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
			("struct_expression", "members", 1, "content", "name")
		),
		"kotlin": (
			("constructor_invocation", "type"),
			("constructor_invocation", "members", 0, "name"),
			("constructor_invocation", "members", 1, "name"),
			("destructuring_declaration", "content", "members", 1, "content", "name"),
			("_multi_variable_declaration_expr", "members", 1, "members", 1, "members", 0, "content", "name"),
			("_positional_destructuring_entry", "content", "members", 0, "type"),
			("_postfix_unary_expression", "members", 1, "content", "name"),
			("directly_assignable_expression", "content", "members", 0, "name"),
			("_primary_expression", "type"),
			("_primary_expression", "members", 11, "name"),
			("prefix_expression", "members", 0, "content", "members", 0, "name"),
			("assignment", "members", 0, "content", "members", 0, "name")
		),
		"swift": (
			("type_arguments", "type"),
			("type_arguments", "content", "members", 0, "value"),
			("array_literal", "members", 1, "members", 0, "members", 0, "name"),
			("array_literal", "members", 1, "members", 0, "members", 1, "content", "members", 1, "name"),
			("function_type", "members", 4, "name"),
			("type_modifiers", "content", "name"),
			("_multiplicative_operator", "members", 1, "content", "content", "value"),
			("_direct_or_indirect_binding", "members", 0, "members", 1, "members", 1, "name"),
			("lambda_parameter", "members", 0, "members", 2, "content", "members", 4, "content", "name"),
			("_possibly_implicitly_unwrapped_type", "members", 1, "members", 0, "type"),
			("bang", "members", 0, "name"),
			("precedence_group_attribute", "members", 2, "members", 0, "name"),
			("ternary_expression", "content", "members", 4, "content", "name"),
			("simple_identifier", "members", 0, "value"),
			("simple_identifier", "members", 3, "content", "members", 1, "value")
		),
		"php": (
			("_dereferencable_subscript_expression", "members", 0, "name"),
			("_dereferencable_subscript_expression", "members", 1, "members", 0, "value"),
			("_dereferencable_subscript_expression", "members", 1, "members", 1, "members", 0, "name"),
			("_dereferencable_subscript_expression", "members", 1, "members", 2, "value"),
			("_variable", "type")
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
			("template_string", "members", 1, "type")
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
			("class_body", "members", 1, "content", "members", 3, "members", 0, "members", 3, "name"),
			("call_expression", "members", 1, "content", "members", 1, "content", "name"),
			("export_statement", "members", 1, "members", 2, "name"),
			("template_string", "members", 1, "type"),
			("instantiation_expression", "value"),
			("type", "members", 5, "value"),
			("generic_type", "content", "members", 0, "name"),
			("public_field_definition", "members", 2, "type"),
			("decorator", "members", 1, "members", 3, "value"),
			("union_type", "content", "members", 1, "value"),
			("non_null_expression", "value"),
			("as_expression", "value"),
			("type_assertion", "value")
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
			("class_body", "members", 1, "content", "members", 3, "members", 1, "members", 0, "name"),
			("call_expression", "members", 0, "content", "members", 1, "content", "members", 0, "name"),
			("namespace_export", "members", 1, "value"),
			("call_expression", "members", 1, "content", "members", 0, "content", "members", 1, "name"),
			("instantiation_expression", "content", "members", 0, "name"),
			("type", "members", 6, "content", "value"),
			("decorator", "members", 1, "members", 3, "content", "name"),
			("intersection_type", "content", "members", 1, "value"),
			("non_null_expression", "content", "members", 1, "value"),
			("satisfies_expression", "type")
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
			("type_alias_statement", "content", "members", 1, "content", "name")
		),
		"html": (
			("_node", "type"),
			("text", "type"),
			("script_start_tag", "members", 3, "value"),
			("start_tag", "members", 3, "value"),
			("style_start_tag", "members", 3, "value"),
			("script_element", "members", 2, "name"),
			("style_element", "members", 2, "name")
		),
		"scss": (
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
			("selectors", "type")
		)
	}
	count: int = 0
	with tempfile.TemporaryDirectory(prefix="grammar-shapes-", dir=work_dir) as temporary:
		base: pathlib.Path = pathlib.Path(temporary)
		for name, (relative, prepare) in GRAMMARS.items():
			original: pathlib.Path = source_dir / "vendor" / ("tree-sitter-" + relative) / "grammar.json"
			script: pathlib.Path = source_dir / "tools" / prepare
			for idx, route in enumerate(((),) + mutations[name]):
				grammar: dict = json.loads(original.read_text(encoding="utf-8"))
				if route:
					node: dict|list = grammar["rules"]
					for part in route[:-1]:
						node = node[part]
					node[route[-1]] = "unexpected_shape"
				src: pathlib.Path = base / f"{name}-{idx}.json"
				output: pathlib.Path = base / f"{name}-{idx}"
				src.write_text(json.dumps(grammar), encoding="utf-8")
				result: subprocess.CompletedProcess[str] = (
					subprocess.run(["node", str(script), str(src), str(output)], capture_output=True, text=True, encoding="utf-8", check=False)
				)
				if not route:
					if result.returncode or not (output / "grammar.json").is_file():
						raise RuntimeError(f"valid grammar rejected: {name}: {result.stderr}")
				elif not result.returncode or "Grammar shape mismatch" not in result.stderr or output.exists():
					raise RuntimeError(f"changed grammar shape accepted or written: {name}: {route}: {result.stderr}")
				else:
					count += 1
		# 外部スキャナーも同じ入口で検査し，文法だけを書いて成功としない
		scanner_src: pathlib.Path = source_dir / "vendor/tree-sitter-scss/src/scanner.c"
		scanner: str = scanner_src.read_text(encoding="utf-8")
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
				(fixture / "scanner.c").write_bytes(text.encode("utf-8"))
				output = fixture / "output"
				result = subprocess.run(
					["node", str(source_dir / "tools/PrepareScss.mjs"), str(fixture / "grammar.json"), str(output)],
					capture_output=True,
					text=True,
					encoding="utf-8",
					check=False
				)
				if not needle:
					if result.returncode or not (output / "grammar.json").is_file() or not (output / "scanner.c").is_file():
						raise RuntimeError(f"valid SCSS scanner rejected ({variant}): " + result.stderr)
					generated: str = (output / "scanner.c").read_text(encoding="utf-8")
					if (
						generated.count("return IsSelectorBody(lexer, false);") != 1 or
						generated.count("if (IsCssSpace(lexer->lookahead) || !IsSelectorBody(lexer, true))") != 1
					):
						raise RuntimeError(f"SCSS scanner replacement missing ({variant})")
				elif not result.returncode or "SCSS scanner shape mismatch" not in result.stderr or output.exists():
					raise RuntimeError(f"changed SCSS scanner accepted or written ({variant}): " + needle + ": " + result.stderr)
				else:
					count += 1
		# Kotlin の文境界も元のスキャナーの全置換箇所を検査する
		scanner_src = source_dir / "vendor/tree-sitter-kotlin/src/scanner.c"
		scanner = scanner_src.read_text(encoding="utf-8")
		reference: tuple[bytes, bytes]|None = None
		# LF を基準に入力の改行をバイト列で固定し，全形式で生成物の一致と変異の拒否を確認する
		for variant, newline in enumerate(("\n", "\r\n", "\r")):
			for idx, needle in enumerate(
				(
					"",
					"  CALL_LAMBDA_HINT,",
					"      return brace_starts_statement(in_delegate, valid_symbols);",
					"    case '{': return !brace_starts_statement",
					"      case '+':",
					"duplicate"
				)
			):
				fixture = base / f"kotlin-scanner-{variant}-{idx}"
				fixture.mkdir()
				(fixture / "grammar.json").write_bytes((scanner_src.parent / "grammar.json").read_bytes())
				text = scanner + scanner if needle == "duplicate" else scanner.replace(needle, "changed_shape", 1) if needle else scanner
				(fixture / "scanner.c").write_bytes(text.replace("\n", newline).encode("utf-8"))
				output = fixture / "output"
				result = subprocess.run(
					["node", str(source_dir / "tools/PrepareKotlin.mjs"), str(fixture / "grammar.json"), str(output)],
					capture_output=True,
					text=True,
					encoding="utf-8",
					check=False
				)
				if not needle:
					if result.returncode or not (output / "grammar.json").is_file() or not (output / "scanner.c").is_file():
						raise RuntimeError(f"valid Kotlin scanner rejected ({variant}): " + result.stderr)
					generated_files: tuple[bytes, bytes] = (output / "grammar.json").read_bytes(), (output / "scanner.c").read_bytes()
					if any(b"\r" in content for content in generated_files):
						raise RuntimeError(f"Kotlin scanner output is not LF ({variant})")
					if reference is None:
						reference = generated_files
					elif generated_files != reference:
						raise RuntimeError(f"Kotlin scanner output depends on input newlines ({variant})")
				elif not result.returncode or "Kotlin scanner shape mismatch" not in result.stderr or output.exists():
					raise RuntimeError(f"changed Kotlin scanner accepted or written ({variant}): " + needle + ": " + result.stderr)
				else:
					count += 1
	# 正常な生成と，不一致の拒否を確認した件数の返戻
	return count

def verify_native_extensions(source_dir: pathlib.Path, original: pathlib.Path, extended: pathlib.Path) -> tuple[int, int]:
	"""ポインター・代入の左辺・識別子・ディレクティブ・修飾子・マクロ・属性・型引数・パターン・文字列・添字の受理と，既存の正常な木の保存を照合する
	入力の総長 L・解析量 P・S 式の総長 S に対して O(L+P+S)
	引数：
		source_dir: ゴールデンテストを持つ作業ツリー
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
		("php", "<?php $alpha = $beta{0};\n", "right: (subscript_expression (variable_name (name)) (integer))"),
		(
			"php",
			"<?php $alpha = $this->beta{$count + 1}[2];\n",
			"(subscript_expression (subscript_expression (member_access_expression object: (variable_name (name)) name: (name)) " +
			"(binary_expression"
		),
		("php", "<?php $beta{0} = $alpha;\n", "(assignment_expression left: (subscript_expression (variable_name (name)) (integer))"),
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
		("tsx", "const alpha = <a href='x?b=1&c=2' />;", "(string (string_fragment) (string_fragment) (string_fragment))")
	)
	count: int = 0
	failures: int = 0
	used: set[tuple[str, str]] = set()
	for grammar, source, required in cases:
		after: str = sexpression(extended, source, grammar)
		count += 1
		if ERROR_NODE.search(after) or required not in after:
			failures += 1
			print("FAIL native grammar extension:", grammar, source, "\nafter:", after, "\nrequired:", required)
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
	# 正常な間接参照と明示した括弧は，元の文法の木を全文で保存する
	for source in (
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
		before: str = sexpression(original, source, "c-sharp")
		after = sexpression(extended, source, "c-sharp")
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
		before = sexpression(original, source, "c-sharp")
		after = sexpression(extended, source, "c-sharp")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL existing conditional access reading:", source, "\nbefore:", before, "\nafter:", after)
	# 関係演算子より弱い代入・複合代入・ラムダ・送出の式は，関係パターンの被演算子へ取り込まない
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
		if re.search(r"\(relational_pattern \((assignment|lambda|throw)_expression", after) or "(relational_pattern (" not in after:
			failures += 1
			print("FAIL C# weak relational operand absorbed:", source, "\nafter:", after)
	# 定数パターン・関係パターンの型検査より強い演算の連鎖・括弧・型引数と，パターンの組合せは，元の文法の木を全文で保存する
	for source in (
		"class Box { bool Alpha(int count) { return count is 1 + 2 + 3; } }",
		"class Box { bool Alpha(int count) { return count is 1 * 2 + 3; } }",
		"class Box { bool Alpha(int count) { return count is 1 | 2 | 4; } }",
		"class Box { bool Alpha(int count) { return count is (1 + 2) * 3; } }",
		"class Box { bool Alpha(string text) { return text is \"a\" + \"b\" + \"c\"; } }",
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
		"class Box { bool Alpha(int count, int beta) { return count is > beta++ * 2; } }"
	):
		before = sexpression(original, source, "c-sharp")
		after = sexpression(extended, source, "c-sharp")
		count += 1
		if ERROR_NODE.search(before) or before != after:
			failures += 1
			print("FAIL existing constant pattern reading:", source, "\nbefore:", before, "\nafter:", after)
	# 解析の候補の順で決まる曖昧な入力（条件演算子の結果の集合式，括弧で囲む型検査のメンバー参照）は，元の文法の木を全文で保存する
	for source in (
		"class Box { int Alpha(object item) { return (item is Box.Empty) ? 1 : 0; } }",
		"class Box { int Alpha(object item) { return (item is A.B.C) ? 1 : 0; } }",
		"class Box { int[] Alpha(bool flag, int[] items) { return flag ? [1] : items; } }",
		"class Box { int[] Alpha(object item, int[] items) { return (item is int) ? [1, 2] : items; } }",
		"class Box { void Alpha(bool flag, int[] items) { Beta(flag ? [items[0]] : items); } }"
	):
		before = sexpression(original, source, "c-sharp")
		after = sexpression(extended, source, "c-sharp")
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
	# 元の文法が識別子・値と誤読する Ruby の予約語 (`end`, `when`, `END` 等) と，`rescue` の無い `else`・順の違う本体の節・`when` の無い `case`，メソッドの本体のクラス・モジュールの定義・`BEGIN`・定数への代入は入力のエラーとする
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
			print("FAIL ruby reserved word misread:", source, "\nafter:", after)
	# 予約語を受理するメソッドの呼出・定義・別名・属性の設定の名前と，キーワード引数・パターンのキー，メソッドの本体で受理する定数の参照・特異クラス・演算代入・メソッドの本体の外の定義と代入は，元の文法の木を全文で保存する
	for source in (
		"a.end\nx&.then { }\nFoo::end\nobj.end = 3\n",
		"x.class.name\nself.class\nrange.begin\n",
		"def end; end\ndef self.class; end\ndef end=(v); end\n",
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
			print("FAIL existing ruby reserved word reading:", source, "\nbefore:", before, "\nafter:", after)
	# 正常だった既存の入力と期待の木を，全文で比較する
	for grammar, language in ("c-sharp", "csharp"), ("java", "java"), ("rust", "rust"), ("php", "php"), ("ruby", "ruby"):
		for path in sorted((source_dir / "test_data/golden" / language).glob("*.in")):
			for suffix in ".in", ".out":
				candidate: pathlib.Path = path.with_suffix(suffix)
				if not candidate.is_file():
					continue
				source: str = candidate.read_text(encoding="utf-8", errors="surrogateescape")
				before: str = sexpression(original, source, grammar)
				if ERROR_NODE.search(before):
					continue
				after = sexpression(extended, source, grammar)
				count += 1
				key: tuple[str, str] = grammar, candidate.relative_to(source_dir / "test_data/golden").as_posix()
				is_allowed: bool = is_allowed_golden_change(key, before, after)
				if is_allowed and before != after:
					used.add(key)
				if not is_allowed:
					failures += 1
					print("FAIL existing native reading:", candidate, "\nbefore:", before, "\nafter:", after)
	for key in sorted((ALLOWED_GOLDEN_PREFIXES.keys() | ALLOWED_GOLDEN_REPLACEMENTS.keys()) - used):
		if key[0] in ("c-sharp", "java", "rust", "php", "ruby"):
			failures += 1
			print("FAIL unused native golden allowance:", key)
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
		list(corpus_cases(text := "===\nFirst\n===\na\n---\n(root)\n===\nSecond\n===\nb\n---\n(root)\n")) !=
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
	with patch.dict(ALLOWED_CHANGES, { key: ("(old)", "(new)") }, clear=True):
		for target, before, after, is_expected in (
			(key, "(same)", "(same)", True),
			(key, "(old)", "(new)", True),
			(key, "(other)", "(new)", False),
			(key, "(old)", "(other)", False),
			(("html", "minimal.txt", "Intentional change"), "(old)", "(new)", False)
		):
			if is_allowed_change(target, before, after) != is_expected:
				found.append("許可表の前後の木又は対象の一致を誤った")
	golden_key: tuple[str, str] = "typescript", "typescript/comment_declaration_member_anchors.in"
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
	query_key: tuple[str, str] = "typescript", "typescript/paren.in"
	query_before: str = " ".join(old for old, _ in ALLOWED_GOLDEN_REPLACEMENTS[query_key])
	query_after: str = " ".join(new for _, new in ALLOWED_GOLDEN_REPLACEMENTS[query_key])
	for target, before, after, is_expected in (
		(query_key, query_before, query_after, True),
		(query_key, query_before + " (tail)", query_after + " (other)", False),
		(query_key, query_before + query_before, query_after + query_after, False),
		(query_key, query_before.replace(ALLOWED_GOLDEN_REPLACEMENTS[query_key][0][0], ""), query_after, False),
		(("tsx", query_key[1]), query_before, query_after, False)
	):
		if is_allowed_golden_change(target, before, after) != is_expected:
			found.append("型問合せの訂正の対象・出現数・残りの木の一致を誤った")
	# 既存の誤受理を退行へ数えず，エラーノードと欠落の消失を共に検出する
	for before, after, is_expected in (
		("(program (ERROR))", "(program (ERROR))", False),
		("(program (ERROR))", "(program (MISSING identifier))", False),
		("(program (ERROR))", "(program (identifier))", True),
		("(program (MISSING identifier))", "(program (ERROR))", False),
		("(program (MISSING identifier))", "(program (MISSING identifier))", False),
		("(program (MISSING identifier))", "(program (identifier))", True),
		("(program (identifier))", "(program (ERROR))", False),
		("(program (identifier))", "(program (MISSING identifier))", False),
		("(program (identifier))", "(program (identifier))", False)
	):
		if is_newly_accepted(before, after) != is_expected:
			found.append("元の文法と拡張した文法の受理範囲の差を誤った")
	# 文法の登録名から `dumpast` の言語名への対応を，固定した呼出と照合する
	for (
		grammar,
		language
	) in ("c-sharp", "cs"), ("rust", "rs"), ("kotlin", "kt"), ("javascript", "js"), ("typescript", "ts"), ("python", "py"):
		with patch("subprocess.run", return_value=subprocess.CompletedProcess([], 0, "(root)\n", "")) as run:
			if sexpression(pathlib.Path("dumpast"), "alpha", grammar) != "(root)":
				found.append("パーサーの S 式の返戻を誤った")
			if run.call_args.args[0] != ["dumpast", "--sexp", "-", language]:
				found.append("文法の登録名とパーサーの言語名の対応を誤った")
	# コーパス・許可表・受理範囲の正誤対の結果の返戻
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
		(prepared := { scripts.get(path.name, path.name) for path in (args.source_dir / "tools").glob("Prepare*.mjs") }) !=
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
	count: int = 0
	failures: int = 0
	used: set[tuple[str, str, str]] = set()
	for grammar, (relative, _) in GRAMMARS.items():
		corpus: pathlib.Path = args.source_dir / "vendor" / ("tree-sitter-" + relative.split("/")[0]) / "test/corpus"
		files: list[pathlib.Path] = sorted(path for path in corpus.rglob("*") if path.is_file())
		if not files:
			raise RuntimeError("missing corpus: " + str(corpus))
		for path in files:
			for title, source in corpus_cases(path.read_text(encoding="utf-8")):
				if (languages := re.findall(r"^:language\((\w+)\)$", title, re.M)) and grammar not in languages:
					# 見出の属性で他の文法だけに限るテストケースを除く
					continue
				key: tuple[str, str, str] = grammar, path.relative_to(corpus).as_posix(), title
				before: str = sexpression(args.original, source, grammar)
				after: str = sexpression(args.extended, source, grammar)
				count += 1
				if before != after and key in ALLOWED_CHANGES:
					used.add(key)
				if not is_allowed_change(key, before, after) and not (grammar in ("c-sharp", "rust") and is_newly_accepted(before, after)):
					failures += 1
					print("FAIL grammar extension:", key, "\nbefore:", before, "\nafter:", after)
	for key in ALLOWED_CHANGES.keys() - used:
		failures += 1
		print("FAIL unused grammar extension allowance:", key)
	native_count: int
	native_failures: int
	native_count, native_failures = verify_native_extensions(args.source_dir, args.original, args.extended)
	count += native_count
	failures += native_failures
	cpp_count: int
	cpp_failures: int
	cpp_count, cpp_failures = verify_c_family_inputs(args.source_dir, args.original, args.extended)
	count += cpp_count
	failures += cpp_failures
	enum_count: int
	enum_failures: int
	enum_count, enum_failures = verify_enum_base_inputs(args.original, args.extended)
	count += enum_count
	failures += enum_failures
	atomic_count: int
	atomic_failures: int
	atomic_count, atomic_failures = verify_atomic_inputs(args.original, args.extended)
	count += atomic_count
	failures += atomic_failures
	literal_count: int
	literal_failures: int
	literal_count, literal_failures = verify_literal_extensions(args.extended)
	count += literal_count
	failures += literal_failures
	cpp_count, cpp_failures = verify_cpp_inputs(args.original, args.extended)
	count += cpp_count
	failures += cpp_failures
	kotlin_count: int
	kotlin_failures: int
	kotlin_count, kotlin_failures = verify_kotlin_inputs(args.source_dir, args.original, args.extended)
	count += kotlin_count
	failures += kotlin_failures
	swift_count: int
	swift_failures: int
	swift_count, swift_failures = verify_swift_inputs(args.source_dir, args.original, args.extended)
	count += swift_count
	failures += swift_failures
	javascript_count: int
	javascript_failures: int
	javascript_count, javascript_failures = verify_javascript_inputs(args.source_dir, args.original, args.extended)
	count += javascript_count
	failures += javascript_failures
	typescript_count: int
	typescript_failures: int
	typescript_count, typescript_failures = verify_typescript_inputs(args.source_dir, args.original, args.extended)
	count += typescript_count
	failures += typescript_failures
	reading_count: int
	reading_failures: int
	reading_count, reading_failures = verify_reading_inputs(args.source_dir, args.original, args.extended)
	count += reading_count
	failures += reading_failures
	scss_count: int
	scss_failures: int
	scss_count, scss_failures = verify_scss_inputs(args.source_dir, args.original, args.extended)
	count += scss_count
	failures += scss_failures
	print(f"grammar extensions: {count} inputs, {failures} failed")
	# 全比較の終了コードの返戻
	return 1 if failures else 0

if __name__ == "__main__":
	sys.exit(main())
