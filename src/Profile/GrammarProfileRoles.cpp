#include "GrammarProfile.hpp"
#include "GrammarNames.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <span>
#include <string_view>

/**
 * 文字列の開きの前の接頭辞の取得関数（整形仕様 5.2）
 * O(1)
 * @param Lang 対象言語
 * @return 引用符の前に置いて文字列の種類を定める接頭辞（無ければ空）
 */
std::span<const std::string_view> GrammarProfile::GetStrPrefixes(const ::Lang Lang) {
	// 文字列接頭辞の文法別の定義
	static constexpr std::string_view CFamily[] = {"L", "LR", "R", "U", "UR", "u", "u8", "u8R", "uR"};
	static constexpr std::string_view CSharp[] = {"$", "$$", "$@", "@", "@$"}, Rust[] = {"b", "br", "c", "cr", "r"};
	static constexpr std::string_view Python[] = {
		"B",
		"BR",
		"Br",
		"F",
		"FR",
		"Fr",
		"R",
		"RB",
		"RF",
		"RT",
		"Rb",
		"Rf",
		"Rt",
		"T",
		"TR",
		"Tr",
		"U",
		"b",
		"bR",
		"br",
		"f",
		"fR",
		"fr",
		"r",
		"rB",
		"rF",
		"rT",
		"rb",
		"rf",
		"rt",
		"t",
		"tR",
		"tr",
		"u"
	};
	// C 系の接頭辞の返戻
	if(Lang.IsCFamily()) return CFamily;
	// C# の接頭辞の返戻
	if(Lang == Lang::CSharp) return CSharp;
	// Rust の接頭辞の返戻
	if(Lang == Lang::Rust) return Rust;
	// Python の接頭辞と，接頭辞を持たない言語の返戻
	return Lang == Lang::Python ? std::span<const std::string_view>(Python) : std::span<const std::string_view>();
}

#if defined(SHAVEFMT_GENERATE_GRAMMAR_ROLES)

/**
 * ノード名の役割の取得関数（整形仕様 5.3，トークン間空白仕様 1.3）
 * 同じ役割を持つ複数のノード名を共通の役割へ投影し，同じノード名が文法毎に異なる構文を表す物は其の文法だけに役割を付ける
 * ノード名長 L と固定の定義数 K に対し O(K L)
 * @param Lang 対象言語
 * @param Name 文法のノード名
 * @param IsNamed 構文のノードか（偽はトークン）
 * @return 役割の集合
 * @throws std::bad_alloc 呼出先又は作業データのメモリーを確保出来ない場合
 * @throws std::length_error 作業データ又はテキストが格納先の要素数上限を超える場合
 */
Core::RoleSet GrammarProfile::DeriveRoles(const ::Lang Lang, const std::string_view Name, const bool IsNamed) {
	// ノード名の役割の取得関数（整形仕様 5.3，トークン間空白仕様 1.3）
	using Core::Role;
	Core::RoleSet Roles;
	// ノードの役割の追加
	const auto Add = [&Roles](const Role Added) -> void {
		// 対象の状態の更新
		Roles.set(static_cast<size_t>(Added));
		// 終了
		return;
	};
	// 付与済の役割の照会
	const auto Has = [&Roles](const Role Wanted) -> bool {
		// 付与済の役割の返戻
		return Roles.test(static_cast<size_t>(Wanted));
	};
	// 正規化の規則・制御の流れ・シグネチャ・コメント
	if(Name == "color_value") Add(Role::ColorVal);
	if(Name == "arguments") Add(Role::CallArgs);
	if(Lang == Lang::Ruby && Name == "<<") Add(Role::HeredocAmbiguousShift);
	if(Name == "declaration") Add(Role::TypedDecl);
	if(Name == "string") Add(Role::QuotedStr);
	if(Name == "module") Add(Role::Module);
	if(Name == "block") Add(Role::LexicalBlock);
	if(Name == "jsx_attribute") Add(Role::UnescapedAttribute);
	if(Name == "for_statement") Add(Role::CountedLoop);
	if(Name == "identifier") Add(Role::Identifier);
	if(Names::NameToken.HasName(Name)) Add(Role::NameToken);
	if(Name == "binary_expression") Add(Role::BinaryOperation);
	if(Names::BinaryExpr.HasName(Name)) Add(Role::BinaryExpr);
	if(Name == "function_call_expression") Add(Role::FunctionCallExpr);
	if(Name == "attribute") Add(Role::Attribute);
	if(Lang == Lang::Python && Name == "attribute") Add(Role::Member);
	if(Lang.IsCFamily()) {
		// 宣言子の子を型・属性・配列長・仮引数列から分離し，フィールドの無いラッパーも同じ経路へ投影する
		static constexpr std::string_view DeclaratorParts[] = {
			"abstract_array_declarator",
			"abstract_function_declarator",
			"abstract_parenthesized_declarator",
			"abstract_pointer_declarator",
			"abstract_reference_declarator",
			"array_declarator",
			"attributed_declarator",
			"bitfield_clause",
			"destructor_name",
			"field_identifier",
			"function_declarator",
			"identifier",
			"init_declarator",
			"operator_name",
			"parenthesized_declarator",
			"pointer_declarator",
			"pointer_type_declarator",
			"primitive_type",
			"qualified_identifier",
			"reference_declarator",
			"structured_binding_declarator",
			"template_function",
			"template_method",
			"type_identifier",
			"variadic_declarator"
		};
		if(std::ranges::find(DeclaratorParts, Name) != std::end(DeclaratorParts)) Add(Role::DeclaratorPart);
		if(Name == "attribute") Add(Role::ContractAttribute);
	}
	static constexpr std::string_view UnfieldedDeclarators[] = {
		"abstract_parenthesized_declarator",
		"abstract_reference_declarator",
		"attributed_declarator",
		"parenthesized_declarator",
		"reference_declarator",
		"variadic_declarator"
	};
	if(std::ranges::find(UnfieldedDeclarators, Name) != std::end(UnfieldedDeclarators)) Add(Role::UnfieldedDeclarator);
	if(Name == "ms_declspec_modifier" || Lang == Lang::CSharp && Name == "attribute") Add(Role::ContractAttribute);
	if(Name == "attribute_declaration" || Lang == Lang::CSharp && Name == "attribute_list") Add(Role::ContractAttributeGroup);
	if(Name == "attribute_specifier") Add(Role::ContractAttributeList);
	if(Name == "object_creation_expression") Add(Role::ObjectCreationExpr);
	if(Name == "parenthesized_expression") Add(Role::ValParens);
	if(Name == "exit_statement") Add(Role::ExitStmt);
	if(Name == "lambda_expression") Add(Role::LambdaExpr);
	if(Name == "parameter_list") Add(Role::DeclaratorParams);
	if(Name == "requires_clause") Add(Role::DeclaratorConstraint);
	// C++ のパックの仮引数も，宣言子の名前を関数の仮引数の有効範囲へ導入する
	if(
		Name == "optional_parameter_declaration" || Name == "parameter_declaration" ||
		Lang.IsCFamily() && Name == "variadic_parameter_declaration"
	) Add(Role::ParamDecl);
	if(Name == "predefined_type" || Name == "primitive_type") Add(Role::PrimitiveType);
	if(
		Has(Role::PrimitiveType) || Lang.IsCFamily() && Names::CppTypeSpecifier.HasName(Name) || Name == "boolean_type" ||
		Name == "cast_type" || Name == "floating_point_type" || Name == "integral_type"
	) Add(Role::KeywordCastType);
	if(Name == "inferred_parameters") Add(Role::InferredParams);
	if(Name == "parameter") Add(Role::Param);
	if(Name == "modifier") Add(Role::Modifier);
	if(Name == "lambda_function_type") Add(Role::LambdaFunctionType);
	if(Name == "lambda_parameter") Add(Role::LambdaParam);
	if(Name == "simple_identifier") Add(Role::SimpleName);
	if(Name == "call_suffix") Add(Role::CallSuffix);
	if(Name == "value_arguments") Add(Role::ValArgs);
	if(Name == "call_expression") Add(Role::CallExpr);
	if(Name == "comma_expression" || Name == "sequence_expression") Add(Role::CommaExpr);
	if(Name == "lambda_literal") Add(Role::LambdaLiteral);
	if(Name == "annotation") Add(Role::Annotation);
	if(Name == "type_modifiers" || Lang == Lang::Swift && Name == "parameter_modifiers") Add(Role::TypeModifiers);
	if(Name == "enum_entry") Add(Role::EnumEntry);
	if(Name == "class_declaration") Add(Role::ClassDecl);
	if(Name == "namespace_definition") Add(Role::NamespaceDef);
	if(Name == "namespace_alias_definition") Add(Role::NamespaceAliasDef);
	if(Name == "alias_declaration") Add(Role::AliasDecl);
	if(Name == "enum_specifier") Add(Role::EnumSpecifier);
	if(Name == "type_definition") Add(Role::TypeDef);
	if(Name == "sized_type_specifier") Add(Role::SizedTypeSpecifier);
	if(Name == "type_identifier") Add(Role::TypeName);
	if(Name == "type_descriptor") Add(Role::TypeDescriptor);
	if(
		Lang.IsCFamily() && (
			Name == "alignof_expression" || Name == "cast_expression" || Name == "compound_literal_expression" ||
			Name == "sizeof_expression" || Name == "template_argument_list"
		)
	) Add(Role::TypeNameHost);
	if(Name == "qualified_identifier") Add(Role::QualifiedIdentifier);
	if(Name == "pointer_declarator") Add(Role::PtrDeclarator);
	if(Name == "array_declarator") Add(Role::ArrayDeclarator);
	if(Name == "bitfield_clause") {
		Add(Role::DeclaratorWrapper);
		Add(Role::NestingDeclarator);
		Add(Role::NormColon);
		Add(Role::SizedDeclarator);
	}
	if(Name == "function_declarator") Add(Role::FunctionDeclarator);
	if(Name == "compound_statement") Add(Role::CompoundBody);
	if(Name == "for_range_loop") Add(Role::ForRangeLoop);
	if(Name == "function_definition") Add(Role::FunctionDef);
	if(Name == "statements" || Name == "precedence_group_attributes") Add(Role::ValStmtSeq);
	if(Name == "postfix_unary_expression") Add(Role::PostfixUnaryExpr);
	if(Name == "postfix_expression") Add(Role::PostfixExpr);
	if(Name == "while_expression") Add(Role::WhileExpr);
	if(Name == "boolean_literal") Add(Role::BoolLiteral);
	if(Name == "empty_statement" && (Lang != Lang::CSS || Lang.IsScss)) Add(Role::EmptyStmt);
	if(Name == "attributed_statement") {
		Add(Role::RequiredStmtSeq);
		Add(Role::StmtFlowContainer);
		Add(Role::Transparent);
	} else if(Lang.IsCFamily() && Name == "case_statement") Add(Role::RequiredStmtSeq);
	if(Names::GetEmptyStmtContainers(Lang).HasName(Name) || Lang.IsScss && Name == "stylesheet") Add(Role::EmptyStmtContainer);
	if(Name == "true") Add(Role::TrueVal);
	if(Name == "field_identifier") Add(Role::FieldName);
	if(Name == "init_declarator") Add(Role::InitDeclarator);
	if(Name == "type_qualifier") Add(Role::TypeQualifier);
	if(Name == "range") Add(Role::Range);
	if(Name == "assignment") Add(Role::AssignmentExpr);
	if(Name == "in") Add(Role::PatternMembership);
	if(Name == "argument_list") Add(Role::ArgSeq);
	if(Name == "method_parameters") Add(Role::MethodParams);
	if(Name == "lambda_parameters") Add(Role::LambdaParams);
	if(Name == "call") Add(Role::ReceiverCall);
	if(Name == "constant") Add(Role::ConstantName);
	if(Name == "yield") Add(Role::YieldVal);
	if(Name == "subscript") Add(Role::Subscript);
	if(Name == "type_parameter") Add(Role::GenericParam);
	if(Name == "generic_type") Add(Role::AppliedGenericType);
	if(Name == "expression_list") Add(Role::ExprList);
	if(Name == "pattern_list") Add(Role::PatternList);
	if(Name == "tuple_expression") Add(Role::TupleExpr);
	if(Name == "enum_body_declarations") Add(Role::EnumBodyDecls);
	if(Name == "enum_body_declarations" || Lang == Lang::Kotlin && Name == "enum_class_body") Add(Role::EnumDeclsLeadHost);
	if(Name == "statement_list") Add(Role::PlainStmtSeq);
	if(Name == "expression_case") Add(Role::ExprCase);
	if(Names::DefaultCase.HasName(Name)) Add(Role::DefaultCase);
	if(Name == "type_case") Add(Role::TypeCase);
	if(Name == "communication_case") Add(Role::CommunicationCase);
	if(Name == "ambient_declaration") Add(Role::AmbientDecl);
	if(Name == "function_expression") Add(Role::FunctionExpr);
	if(Name == "class") Add(Role::Class);
	if(Name == "return") Add(Role::ReturnKeyword);
	if(Name == "binary") Add(Role::Binary);
	if(Name == "unary") Add(Role::UnaryVal);
	if(Name == "element_reference") Add(Role::ElementRef);
	if(Name == "begin") Add(Role::ExplicitKeywordBody);
	if(Name == "operator_assignment") Add(Role::CompoundAssignment);
	if(Name == "regex") Add(Role::Regex);
	if(Name == "heredoc_beginning" || Name == "heredoc_start") Add(Role::HeredocBeginning);
	if(Name == "heredoc_end") Add(Role::DeferredLiteralEnd);
	if(Name == "foreach_statement") Add(Role::ForeachStmt);
	if(Names::ScssMixinRule.HasName(Name)) Add(Role::MixinRule);
	if(Names::CssSelectorHost.HasName(Name)) Add(Role::SelectorHost);
	if(Names::PythonDocstringOwner.HasName(Name)) Add(Role::LeadingStrDocOwner);
	if(Names::StmtCtxParent.HasName(Name)) Add(Role::UnusedValHost);
	if(Lang == Lang::CSharp && Name == "parenthesized_pattern") Add(Role::GroupingPattern);
	if(Names::GroupingParen.HasName(Name) || Has(Role::GroupingPattern)) Add(Role::GroupingParen);
	if(Names::PostfixReceiverHost.HasName(Name)) Add(Role::PostfixExprHost);
	if(Names::ConstructionReceiverHost.HasName(Name)) Add(Role::ConstructionReceiverHost);
	if(Names::JavaEmptyArgHost.HasName(Name)) Add(Role::OptionalAnnotationArgs);
	if(Names::FunctionLikeAny.HasName(Name)) Add(Role::FunctionScope);
	if(Names::ClassBody.HasName(Name)) Add(Role::ClassBody);
	if(Names::JavaStmtHost.HasName(Name)) Add(Role::DiscardedBranchValHost);
	if(Names::NumLiteral.HasName(Name)) Add(Role::NumLiteral);
	if(Names::CppDeclTypeSpecifier.HasName(Name)) Add(Role::DeclTypeSpecifier);
	if(Names::TupleLike.HasName(Name)) Add(Role::TupleLike);
	if(Names::PhpAltCloser.HasName(Name)) Add(Role::AlternativeBodyCloser);
	if(Name == "anonymous_class") Add(Role::AnonymousClass);
	if(Name == "lambda_function_type_parameters") Add(Role::LambdaFunctionTypeParams);
	if(Name == "constructor_invocation") Add(Role::ConstructorInvocation);
	if(Name == "attribute_argument_list") Add(Role::AttributeArgList);
	if(Name == "initializer_expression" || Name == "initializer_list" || Name == "initializer_pair") Add(Role::InitializerExpr);
	if(Name == "array_initializer" || Name == "initializer_expression" || Name == "initializer_list") Add(Role::BracedValList);
	if(Name == "annotated_lambda") Add(Role::AnnotatedLambda);
	if(Name == "class_body") Add(Role::ClassMembers);
	if(Lang == Lang::TypeScript && Names::GetElementBodies(Lang).HasName(Name)) Add(Role::TypeMembers);
	if(Name == "secondary_constructor") Add(Role::SecondaryConstructor);
	if(Name == "primary_constructor") Add(Role::PrimaryConstructor);
	if(Name == "goto_statement") Add(Role::GotoStmt);
	if(Name == "switch_statement") Add(Role::SwitchStmt);
	if(Name == "labeled_statement") Add(Role::LabeledStmt);
	if(Name == "named_label_statement") Add(Role::NamedLabelStmt);
	if(Name == "boolean") Add(Role::Boolean);
	if(Name == "loop_expression") Add(Role::LoopExpr);
	if(Name == "macro_invocation") Add(Role::MacroCall);
	if(Name == "method_invocation") Add(Role::MethodInvocation);
	if(Name == "switch_label") Add(Role::SwitchLabel);
	if(Name == "fallthrough_statement") Add(Role::FallthroughStmt);
	if(Name == "else") Add(Role::Else);
	if(Name == "statement_label") Add(Role::StmtLabel);
	if(Name == "switch_entry") Add(Role::SwitchEntry);
	if(Name == "preproc_else") Add(Role::PreprocElse);
	if(Name == "ellipsis") Add(Role::Ellipsis);
	if(Name == "translation_unit") Add(Role::TranslationUnit);
	if(Name == "linkage_specification") Add(Role::LinkageSpec);
	if(Name == "declaration_list") Add(Role::DeclList);
	if(Name == "parenthesized_declarator") Add(Role::ParenthesizedDeclarator);
	if(Name == "operator_cast") Add(Role::OperatorCast);
	if(Name == "placeholder_type_specifier") Add(Role::PlaceholderTypeSpecifier);
	if(Name == "trailing_return_type") Add(Role::TrailingReturnType);
	if(Name == "destructor_declaration") Add(Role::DestructorDecl);
	if(Name == "destructor_name") Add(Role::MemberDestructorName);
	if(Names::ResultlessRoutine.HasName(Name)) Add(Role::ResultlessRoutine);
	if(Name == "getter" || Name == "computed_getter") Add(Role::ReaderRoutine);
	if(Name == "accessor_declaration") Add(Role::NamedAccessor);
	if(Name == "generic_name") Add(Role::GenericName);
	if(Name == "method_declaration") Add(Role::MethodDecl);
	if(Name == "function_value_parameters") Add(Role::FunctionValParams);
	if(Name == "function_body") Add(Role::FunctionBody);
	if(Name == "asserts_annotation") Add(Role::AssertsAnnotation);
	if(Name == "body_statement") {
		Add(Role::ImplicitResultBody);
		Add(Role::CatchableBody);
	}
	if(IsNamed && Name == "begin") Add(Role::CatchableBody);
	if(Name == "variable_declarator") Add(Role::VarDeclaratorItem);
	if(Name == "variable_declaration") Add(Role::VarDecl);
	if(Name == "callable_reference" || Name == "reference_expression") Add(Role::RefExpr);
	if(Name == "unary_expression") Add(Role::UnaryOperation);
	if(Name == "label") Add(Role::JumpLabel);
	if(Name == "if_expression") Add(Role::ConditionalVal);
	if(Name == "for_expression") Add(Role::IterationVal);
	if(Name == "match_block") Add(Role::MatchBlock);
	if(Names::ScopeBody.HasName(Name)) Add(Role::ScopeBody);
	if(IsNamed && Names::FlowReturn.HasName(Name)) Add(Role::FlowReturn);
	if(Names::KeywordJump.HasName(Name)) Add(Role::KeywordJump);
	if(Names::Comment.HasName(Name)) Add(Role::Comment);
	if(Names::LoopExitStmt.HasName(Name)) Add(Role::LoopExitStmt);
	if(Names::ContinueKeyword.HasName(Name)) Add(Role::ContinueKeyword);
	if(Names::BreakKeyword.HasName(Name)) Add(Role::BreakKeyword);
	if(Names::IntLiteralLike.HasName(Name)) Add(Role::IntLiteralCandidate);
	if(Names::CondParenWrap.HasName(Name)) Add(Role::CondParenWrap);
	if(Names::WhileLoop.HasName(Name)) Add(Role::WhileLoop);
	if(Names::CallNode.HasName(Name)) Add(Role::CallNode);
	if(Lang == Lang::Ruby && Name == "identifier") Add(Role::ImplicitCallName);
	if(Name == "simple_symbol") Add(Role::InternedTag);
	if(Name == "exceptions") Add(Role::TupleLike);
	if(Names::SwitchBody.HasName(Name)) Add(Role::SwitchBody);
	if(IsNamed && Names::CaseClause.HasName(Name)) Add(Role::CaseClause);
	if(Names::CaseBodyOpener.HasName(Name)) Add(Role::CaseBodyOpener);
	if(Name == "match_conditional_expression" || Name == "match_default_expression" || Name == "switch_expression_arm") {
		Add(Role::CaseExprArm);
	}
	if(Names::ConditionalBranchClause.HasName(Name)) Add(Role::ConditionalBranchClause);
	if(Names::ElseAny.HasName(Name)) Add(Role::ElseAny);
	if(Names::CatchClause.HasName(Name)) Add(Role::CatchClause);
	if(Names::FinallyClause.HasName(Name)) Add(Role::FinallyClause);
	if(IsNamed && Names::ReturnOrThrow.HasName(Name)) Add(Role::ReturnOrThrow);
	if(Names::StmtFlowContainer.HasName(Name)) Add(Role::StmtFlowContainer);
	if(Names::SingleBodyStmt.HasName(Name)) Add(Role::SingleBodyStmt);
	if(Name == "using_statement" || Name == "try_with_resources_statement" || Lang == Lang::Python && Name == "with_statement") {
		Add(Role::ResourceBody);
	}
	if(Name == "with_clause" || Name == "resource_specification") Add(Role::ResourceList);
	if(Lang == Lang::Python && Name == "with_statement") Add(Role::SuppressingBody);
	if(Names::TryStmt.HasName(Name)) Add(Role::TryStmt);
	if(Names::FunctionBodyContainer.HasName(Name)) Add(Role::FunctionBodyContainer);
	if(Names::PythonPlaceholder.HasName(Name)) Add(Role::PlaceholderStmt);
	if(Names::CDeclSpecifier.HasName(Name)) Add(Role::DeclSpecifier);
	if(Names::CFunctionOrFieldDeclarator.HasName(Name)) Add(Role::DeclaratorWrapper);
	if(Name == "reference_declarator" || Name == "abstract_reference_declarator") Add(Role::RefDeclarator);
	if(Name == "structured_binding_declarator") Add(Role::StructuredBindingDeclarator);
	if(Names::PtrOrRefDeclarator.HasName(Name)) Add(Role::PtrOrRefDeclarator);
	if(Names::KotlinReturnType.HasName(Name)) Add(Role::PostParamResultType);
	if(Names::VarDeclarator.HasName(Name)) Add(Role::VarDeclarator);
	if(Names::NonConstantExpr.HasName(Name)) Add(Role::NonConstantExpr);
	if(Names::QualifiedMember.HasName(Name)) Add(Role::QualifiedMember);
	if(Names::ThisRef.HasName(Name)) Add(Role::ThisRef);
	if(Lang.IsCFamily() && Names::CDeclStmt.HasName(Name) || Names::RustDeclStmt.HasName(Name)) Add(Role::NonValDecl);
	if(Names::RustPlaceProjection.HasName(Name)) Add(Role::PlaceProjection);
	if(Names::RustScrutineeHost.HasName(Name)) Add(Role::ScrutineeHost);
	if(Names::RustBorrowingOperator.HasName(Name)) Add(Role::BorrowingOperator);
	if(Names::RustBodyOnlyLoop.HasName(Name)) Add(Role::BodyTempScopeLoop);
	if(Names::RustLetCond.HasName(Name)) Add(Role::PatternCond);
	if(Names::LazyLogicalOperator.HasName(Name)) Add(Role::LazyLogicalOperator);
	if(Names::RustPlaceOrPlainVal.HasName(Name)) Add(Role::PlaceOrPlainVal);
	if(Name == "for_clause") Add(Role::ForClause);
	if(Name == "range_clause") Add(Role::RangeClause);
	if(Name == "method_definition") Add(Role::MethodDef);
	if(
		Name == "anonymous_object_creation_expression" || Name == "object" || Lang == Lang::Rust && Name == "field_initializer_list"
	) Add(Role::ObjectVal);
	if(Name == "initializer_pair" || Name == "with_initializer" || Lang == Lang::CSharp && Name == "assignment_expression") {
		Add(Role::MemberInitializer);
	}
	// 配列の初期化子に並べる代入は，要素の式として区別する
	if(
		Lang == Lang::CSharp &&
		(Name == "assignment_expression" || Name == "implicit_object_creation_expression" || Name == "object_creation_expression")
	) Add(Role::ObjectInitializerHost);
	if(Name == "self") {
		Add(Role::SelfVal);
		if(Lang == Lang::Ruby) Add(Role::ThisRef);
	}
	if(Name == "pointer_type_declarator") Add(Role::PtrTypeDeclarator);
	if(Names::GenericParamList.HasName(Name)) Add(Role::GenericParams);
	if(Names::DocWrapper.HasName(Name)) Add(Role::DocWrapper);
	if(Names::InitialValDecl.HasName(Name)) Add(Role::InitialValDecl);
	if(Names::AttachPrefix.HasName(Name)) Add(Role::AttachPrefix);
	if(Names::DocumentedDef.HasName(Name)) Add(Role::DocumentedDef);
	// CSS, SCSS の性質の宣言
	if(
		Names::DocumentableDecl.HasName(Name) && !(Lang == Lang::CSS && Name == "declaration") &&
		!(Lang == Lang::Python && Name == "module") || Lang == Lang::Ruby && (Name == "assignment" || Name == "call") ||
		Lang == Lang::TypeScript && Name == "property_identifier"
	) Add(Role::DocumentableDecl);
	if(
		Names::DocHostSeq.HasName(Name) || Lang == Lang::PHP && (Name == "case_statement" || Name == "default_statement") ||
		(Lang == Lang::Ruby && Name == "do" || Name == "begin" || Name == "begin_block" || Name == "block_body" || Name == "end_block")
	) Add(Role::DocHostSeq);
	if(Names::ParamContainerLike.HasName(Name)) Add(Role::ParamContainerLike);
	if(Names::DestructurePattern.HasName(Name) || Lang == Lang::Rust && Names::RustDestructurePattern.HasName(Name)) {
		Add(Role::DestructurePattern);
	}
	if(Names::DeclTypeChild.HasName(Name)) Add(Role::DeclTypeChild);
	if(Names::DefBody.HasName(Name) || Lang == Lang::Cpp && Name == "try_statement") Add(Role::DefBody);
	if(Names::SectionKeyword.HasName(Name)) Add(Role::SectionKeyword);
	if(Names::CloserToken.HasName(Name)) Add(Role::CloserToken);
	if(Names::StrLikeInnerPreserve.HasName(Name)) Add(Role::LiteralInterior);
	if(Names::LiteralContent.HasName(Name)) Add(Role::LiteralContent);
	if(Names::RubyArrayLiteral.HasName(Name)) Add(Role::ArrayVal);
	// 渡されたブロックを呼ぶ Ruby の語と，切替式の値を決める Java の文は，関数のジェネレーター宣言にしない
	if(
		Lang != Lang::Java && Lang != Lang::Ruby && Names::GeneratorMarker.HasName(Name) || Name == "computed_modify" ||
		Name == "computed_read"
	) Add(Role::GeneratorMarker);
	if(Names::ExitKeyword.HasName(Name)) Add(Role::ExitKeyword);
	if(Name == "body_statement") Add(Role::HoistedDocBody);
	if(Lang == Lang::Ruby && Has(Role::DocumentedDef) || Names::KotlinBraceBodyHost.HasName(Name)) Add(Role::InlineDefBody);
	if((Lang == Lang::Kotlin || Lang == Lang::Swift) && Has(Role::DocumentedDef)) Add(Role::SeparateParamParts);
	if(Lang.IsCFamily() && Has(Role::DocumentedDef)) Add(Role::DeclaratorSig);
	if(Lang == Lang::Swift && Has(Role::DocumentedDef)) Add(Role::DirectParamSig);
	if(Lang == Lang::Rust && Name == "parameter") Add(Role::PatternParam);
	if(
		Name == "simple_identifier" || Name == "variable_name" || Lang != Lang::Kotlin && Lang != Lang::Swift && Name == "identifier" ||
		Lang == Lang::Rust && Name == "self"
	) Add(Role::ParamName);
	// 静的解析
	if(Names::AccessOrderMember.HasName(Name)) Add(Role::AccessOrderMember);
	if(Names::AssignmentExpr.HasName(Name)) Add(Role::AssignmentOperation);
	if(Names::DeclInitDeclarator.HasName(Name)) Add(Role::DeclInitDeclarator);
	if(Names::FunctionLikeDef.HasName(Name)) Add(Role::NamedFunctionDef);
	if(Names::FunctionNameIdentifier.HasName(Name) || Lang == Lang::Cpp && Name == "field_identifier") {
		Add(Role::FunctionNameIdentifier);
	}
	if(Names::IdentifierLeafLike.HasName(Name)) Add(Role::IdentifierLeafLike);
	if(Names::IfNode.HasName(Name)) Add(Role::Conditional);
	if(Names::JsxElement.HasName(Name)) Add(Role::TagElement);
	if(Names::JumpWithLabel.HasName(Name)) Add(Role::JumpWithLabel);
	if(Names::KotlinAssignableWrapper.HasName(Name)) Add(Role::AssignableWrapper);
	if(Names::LabeledStmt.HasName(Name)) Add(Role::LabeledConstruct);
	if(Names::Loop.HasName(Name)) Add(Role::RepeatedControl);
	if(Names::MemberFieldRank.HasName(Name)) Add(Role::MemberFieldRank);
	if(Name == "friend_declaration") Add(Role::MemberRelation);
	if(Names::MemberMethodRank.HasName(Name)) Add(Role::MemberMethodRank);
	if(Name == "storage_class_specifier") Add(Role::MemberStorageSpecifier);
	// PHP の静的変数の宣言はメモリーの指定のラッパーを持たず，直下の `static` のトークン自身が静的なメモリーを指定する
	if(Lang == Lang::PHP && !IsNamed && Name == "static") {
		Add(Role::MemberStorageSpecifier);
		Add(Role::ModifierStatic);
	}
	if(Names::MemberTypeRank.HasName(Name)) Add(Role::MemberTypeRank);
	// 各文法のメンバー構造を宣言順の共通の役割へ対応付ける
	if(Names::ClassBody.HasName(Name) || Names::MemberOrderBody.HasName(Name) || Lang == Lang::Python && Name == "block") {
		Add(Role::MemberOrderBody);
	}
	if(Names::MemberTypeRank.HasName(Name) || Names::MemberOwner.HasName(Name)) Add(Role::MemberOwner);
	if(
		Name == "constructor_declaration" || Name == "compact_constructor_declaration" || Name == "secondary_constructor" ||
		Name == "primary_constructor" || Name == "init_declaration" || Name == "anonymous_initializer" ||
		Name == "static_initializer" || Name == "class_static_block"
	) Add(Role::MemberConstructor);
	if(Name == "private_property_identifier") Add(Role::MemberPrivateName);
	if(Name == "destructor_declaration" || Name == "deinit_declaration") Add(Role::MemberDestructor);
	if(Lang == Lang::PHP && Name == "use_declaration") Add(Role::MemberRelation);
	if(Lang == Lang::Ruby && Name == "call") Add(Role::MemberDeclCall);
	if(Lang == Lang::Go && Name == "field_declaration") Add(Role::MemberEmbeddedField);
	if(Name == "type_elem") Add(Role::MemberRelation);
	if(Lang == Lang::Java && Name == "object_creation_expression") Add(Role::MemberOwner);
	if(
		Name == "type_alias_declaration" || Name == "typealias_declaration" || Name == "type_alias" || Name == "type_item" ||
		Name == "associated_type" || Name == "associatedtype_declaration" || Name == "delegate_declaration" || Name == "struct_item" ||
		Name == "enum_item" || Name == "trait_item" || Name == "object_declaration" || Name == "class_definition" || Name == "class"
	) Add(Role::MemberTypeRank);
	if(
		Name == "const_item" || Name == "static_item" || Name == "const_declaration" || Name == "constant_declaration" ||
		Name == "class_variable" || Name == "companion_object" || Name == "constant" || Lang == Lang::Python && Name == "assignment"
	) Add(Role::MemberTypeState);
	if(
		Name == "field_definition" || Name == "public_field_definition" || Name == "field_declaration" ||
		Name == "property_declaration" || Name == "protocol_property_declaration" || Name == "property_signature" ||
		Name == "instance_variable"
	) Add(Role::MemberFieldRank);
	if(
		Name == "function_item" || Name == "function_signature_item" || Name == "function_declaration" || Name == "method" ||
		Name == "singleton_method" || Name == "method_signature" || Name == "abstract_method_signature" ||
		Name == "annotation_type_element_declaration" || Name == "method_elem"
	) Add(Role::MemberMethodRank);
	if(Name == "singleton_method") Add(Role::MemberTypeOperation);
	if(Name == "object_declaration" || Name == "companion_object") Add(Role::MemberStaticOwner);
	if(Lang == Lang::Java && Name == "interface_declaration" || Name == "annotation_type_declaration") Add(Role::MemberTypeFields);
	if(Name == "self_parameter") Add(Role::MemberReceiver);
	if(Lang == Lang::Ruby && Name == "identifier") Add(Role::MemberVisibilitySection);
	if(
		Name == "modifiers" || Name == "modifier" || Name == "static_modifier" || Name == "member_modifier" ||
		Name == "property_modifier" || Name == "function_modifier" || Name == "visibility_modifier" || Name == "decorator" ||
		Name == "annotation" || Name == "marker_annotation"
	) Add(Role::MemberModifier);
	if(Name == "decorated_definition" || Name == "expression_statement") Add(Role::MemberWrapper);
	if(Names::NamedParamKind.HasName(Name)) Add(Role::NamedParamKind);
	if(Names::OpaqueByteText.HasName(Name)) Add(Role::OpaqueByteHost);
	if(Names::OrdinaryFunction.HasName(Name)) Add(Role::OrdinaryFunctionDef);
	if(Names::StrLikeAll.HasName(Name)) {
		Add(Role::BreakableDelimiterInterior);
		Add(Role::OpaqueByteHost);
		Add(Role::StrLikeAll);
	}
	if(Names::TypeNameNode.HasName(Name) || Lang.IsCFamily() && Name == "template_type") Add(Role::TypeNameNode);
	if(Name == "template_argument_list") Add(Role::TypeArgList);
	if(
		Names::TypedDecl.HasName(Name) || Lang.IsCFamily() && Name == "field_declaration" ||
		Lang.IsJsTs() && Name == "variable_declarator" || Lang == Lang::TypeScript && Name == "optional_parameter" ||
		Lang == Lang::Python && Name == "assignment"
	) Add(Role::DeclWithType);
	if(Names::UnaryPre.HasName(Name)) Add(Role::PrefixUnary);
	if(Names::UnaryPrefixExpr.HasName(Name)) Add(Role::UnaryPrefixExpr);
	if(Names::VarDecl.HasName(Name)) Add(Role::VarDeclStmt);
	if(Name == "access_specifier") Add(Role::AccessSection);
	if(Name == "concatenated_string") Add(Role::ConcatenatedLiteral);
	if(Name == "custom_operator") Add(Role::UserDefinedOperator);
	if(Name == "else_clause") Add(Role::AlternativeClause);
	// Kotlin の列挙クラスの本体は Java の列挙の本体と同じく列挙子の並びを持つ（Swift の同名の本体は `case` の宣言を並べる）
	if(Name == "enum_body" || Lang == Lang::Kotlin && Name == "enum_class_body") Add(Role::EnumerationBody);
	if(Name == "field_declaration") Add(Role::FieldDef);
	if(Name == "join_clause" || Name == "expression_reference_pattern" || Lang == Lang::Cpp && Name == "field_initializer_list") {
		Add(Role::EvaluationEntry);
	}
	if(Name == "when_subject") Add(Role::EvaluationCondition);
	if(Name == "init_statement") Add(Role::CondInitializer);
	// 作成時の評価を呼出時の仮引数・本体から分ける
	if(
		Name == "lambda_capture_specifier" || Name == "capture_list" ||
		Lang == Lang::Python && (Name == "lambda_parameters" || Name == "parameters")
	) Add(Role::CreationInputs);
	if(
		Name == "lambda_capture_initializer" || Name == "capture_list_item" || Name == "default_parameter" ||
		Name == "typed_default_parameter"
	) Add(Role::CreationVal);
	if(Name == "subscript_argument_list") Add(Role::ArgSeq);
	if(
		Lang == Lang::Cpp && Name == "initializer_list" ||
		Lang == Lang::Python && (Name == "attribute" || Name == "decorator" || Name == "list" || Name == "pair" || Name == "set") ||
		Name == "decorated_definition" || Name == "dictionary" || Name == "tuple"
	) Add(Role::EagerEvaluation);
	if(Name == "jsx_expression") Add(Role::EmbeddedExpr);
	if(Name == "jump_expression") Add(Role::JumpExpr);
	if(Name == "modifiers") Add(Role::ModifierSeq);
	if(Name == "rescue_modifier") Add(Role::RescueExpr);
	if(Name == "return_statement") Add(Role::ReturnStmt);
	if(Name == "singleton_method") Add(Role::SingletonMethod);
	if(Name == "throw_expression" || Lang == Lang::Cpp && Name == "throw_statement") Add(Role::ThrowVal);
	if(Name == "throw_keyword") Add(Role::ThrowKeyword);
	if(Name == "throw_statement") Add(Role::ThrowStmt);
	if(Name == "user_type") Add(Role::UserType);
	if(
		Has(Role::FunctionScope) || Has(Role::OrdinaryFunctionDef) || Name == "lambda_literal" && Lang != Lang::Kotlin ||
		Has(Role::ClassBody) || Name == "async_block" || Name == "computed_property" || Name == "gen_block"
	) Add(Role::FlowBoundary);
	const bool IsSwitchStmtLike = Names::SwitchStmtLike.HasName(Name);
	if(IsSwitchStmtLike || Lang == Lang::Java && Name == "switch_expression") Add(Role::ArmSwitch);
	if(Lang == Lang::CSharp && Name == "goto_statement") Add(Role::CaseLabelJump);
	if(Lang == Lang::Ruby && Name == "return") Add(Role::ArgReturn);
	if(Lang == Lang::Rust && Has(Role::LoopExitStmt)) Add(Role::LabeledValExit);
	const bool IsLoopOrSwitch = Names::LoopOrSwitch.HasName(Name);
	if(IsLoopOrSwitch && !(Lang == Lang::Swift && Name == "do_statement") || Lang == Lang::Java && Name == "switch_expression") {
		Add(Role::BreakTarget);
	}
	if(Lang == Lang::PHP && Name == "switch_statement") Add(Role::ContinueExitsSwitch);
	if(Lang == Lang::Kotlin && Name == "annotation") Add(Role::TransparentLabelPrefix);
	if(Lang == Lang::Go && Name == "for_statement") Add(Role::ClauseOrCondLoop);
	if(
		(Lang.IsCFamily() || Lang.IsJsTs() || Lang == Lang::CSharp || Lang == Lang::Java || Lang == Lang::PHP) &&
		Name == "for_statement"
	) Add(Role::OmittableCondLoop);
	if(Lang != Lang::Swift && Name == "do_statement" || Name == "do_while_statement" || Name == "repeat_while_statement") {
		Add(Role::PostCondLoop);
	}
	if(Lang == Lang::Rust && Name == "macro_invocation") Add(Role::TerminatingMacroCall);
	if((Lang == Lang::Go || Lang == Lang::Kotlin || Lang == Lang::Swift) && IsSwitchStmtLike) Add(Role::DirectSwitchArms);
	if(Name == "select_statement" || Name == "match_expression" || Lang == Lang::Swift && Name == "switch_statement") {
		Add(Role::ExhaustiveSwitch);
	}
	if(Lang == Lang::Swift && Name == "fallthrough") Add(Role::BareFallthrough);
	if(Lang == Lang::Swift && (Name == "if_statement" || Name == "if_expression")) Add(Role::SiblingLabeledBranch);
	if(Lang == Lang::Swift && Name == "simple_identifier") Add(Role::FallthroughName);
	if(Lang == Lang::Python && IsLoopOrSwitch) Add(Role::LoopElse);
	if(Lang == Lang::Rust && Has(Role::StmtFlowContainer)) Add(Role::LabeledBlockExit);
	if(Lang == Lang::Swift && Name == "do_statement") Add(Role::CatchableBody);
	if(Lang != Lang::Ruby && Has(Role::OrdinaryFunctionDef)) Add(Role::ExplicitResultFunction);
	if(Lang.IsCFamily() && Has(Role::OrdinaryFunctionDef)) Add(Role::CompoundFunctionBody);
	if(Name == "statement_list" || Name == "statements") Add(Role::InnerFunctionStmts);
	if(Lang.IsJsTs() && (Has(Role::OrdinaryFunctionDef) || Has(Role::FunctionScope))) Add(Role::StarGeneratorFunction);
	if(Lang == Lang::Python && Name == "block") Add(Role::PlaceholderBody);
	if(Lang == Lang::Python && Has(Role::OrdinaryFunctionDef)) Add(Role::MayDeclarePlaceholderFunction);
	if(Lang == Lang::Swift && Has(Role::OrdinaryFunctionDef)) Add(Role::SingleExprResultFunction);
	if(Lang == Lang::Swift && Name == "function_declaration") Add(Role::ImplicitReturnCandidate);
	if(Lang == Lang::Swift && Name == "class_declaration") Add(Role::ImplicitReturnNominal);
	if(Name == "inheritance_specifier") Add(Role::ImplicitReturnConformance);
	if(Lang == Lang::Swift && Name == "extension") Add(Role::ImplicitReturnExtToken);
	if(Lang == Lang::Swift) {
		if(
			Name.ends_with("_expression") || Name.ends_with("_literal") || Name == "if_statement" || Name == "switch_statement" ||
			Name == "value_pack_expansion" || Name == "value_parameter_pack"
		) Add(Role::ImplicitReturnCandidateExpr);
		if(
			static constexpr std::string_view ImplicitReturnExprs[]{
				"additive_expression",
				"array_literal",
				"as_expression",
				"bitwise_operation",
				"boolean_literal",
				"comparison_expression",
				"conjunction_expression",
				"dictionary_literal",
				"disjunction_expression",
				"equality_expression",
				"infix_expression",
				"integer_literal",
				"line_string_literal",
				"multi_line_string_literal",
				"multiplicative_expression",
				"navigation_expression",
				"nil_coalescing_expression",
				"nil_literal",
				"postfix_expression",
				"postfix_if_config_expression",
				"prefix_expression",
				"range_expression",
				"real_literal",
				"simple_identifier",
				"ternary_expression",
				"tuple_expression"
			};
			std::ranges::find(ImplicitReturnExprs, Name) != std::end(ImplicitReturnExprs)
		) {
			Add(Role::ImplicitReturnCandidateExpr);
			Add(Role::ImplicitReturnExpr);
		}
	}
	if(Name == "parameters") Add(Role::MixinParams);
	if(Lang == Lang::Python && Name == "string") Add(Role::DocStr);
	if(Name == "class_definition") Add(Role::OptionalEmptySuperclass);
	if(
		Lang == Lang::PHP && (Name == "attribute" || Name == "object_creation_expression") || Name == "function_call_expression" ||
		Name == "exit_statement"
	) Add(Role::OptionalConstructionArgs);
	if(Lang == Lang::Cpp && Name == "lambda_expression") Add(Role::OptionalLambdaDeclarator);
	if(Lang.IsCFamily() && Name == "parameter_list") Add(Role::OptionalVoidParam);
	// Swift の `++` / `--` は標準に無い利用者定義の演算子で，前置と後置が別の関数の為，前置化の対象にしない（整形仕様 6.2）
	if(Lang != Lang::Go && Lang != Lang::Swift && Names::PostfixOrUpdateExpr.HasName(Name)) Add(Role::PrefixableIncrement);
	if(Lang == Lang::Cpp && Has(Role::PrefixableIncrement)) Add(Role::OverloadableIncrement);
	if(Name == "switch_rule") Add(Role::ValSwitchRule);
	if(Name == "while_expression") Add(Role::UnconditionalLoopKeyword);
	if((Lang.IsCFamily() || Lang == Lang::CSharp || Lang == Lang::Java || Lang.IsJsTs() || Lang == Lang::PHP) && IsLoopOrSwitch) {
		Add(Role::ParenthesizedLoopCond);
	}
	if(IsNamed && Names::TruthAssertHost.HasName(Name)) Add(Role::TruthAssertHost);
	if(IsNamed && Names::TruthCondHost.HasName(Name)) Add(Role::TruthCondHost);
	if(Lang.IsCFamily() && Names::BoolInitCtx.HasName(Name)) Add(Role::BoolInitializerDecl);
	if(Lang.IsCFamily() && Name == "declaration") Add(Role::LeadingConstDecl);
	if(Name == "macro_type_specifier") Add(Role::MacroTypeSpec);
	if(IsNamed && (Has(Role::NumLiteral) || Has(Role::IntLiteralCandidate))) Add(Role::NormalizedNum);
	if(Lang == Lang::CSS && (Has(Role::MixinRule) || Name == "declaration") || Name == "color_value") Add(Role::StyleLexeme);
	if(
		(Lang.IsJsTs() || Lang == Lang::PHP || Lang == Lang::Ruby || Lang == Lang::Python || Lang == Lang::CSS) && IsNamed &&
		Has(Role::StrLikeAll)
	) Add(Role::NormalizedQuote);
	if(
		Lang == Lang::Ruby && (Name == "while" || Name == "range" || Name == "argument_list" || Name == "lambda_parameters") ||
		Name == "method_parameters"
	) Add(Role::BareArgNotation);
	if(Lang == Lang::Python && (Name == "subscript" || Name == "type_parameter")) Add(Role::TupleTypeComma);
	if(
		Lang == Lang::Python && (Name == "expression_list" || Name == "lambda_parameters" || Name == "tuple_expression") ||
		Name == "pattern_list"
	) Add(Role::BareListTrailingComma);
	if(
		Name == "match_arm" || Name == "match_condition_list" || Name == "where_clause" ||
		Lang == Lang::Kotlin && Name == "lambda_parameters"
	) Add(Role::OwnedTrailingSeparator);
	// Ruby の分割代入の内側の `(a,)`，タグの開始と紛れる TSX の `<T,>` と，配列長と紛れる Go の `[P *T,]`
	if(
		Name == "destructured_left_assignment" || Lang.IsJsx && Name == "type_parameters" ||
		Lang == Lang::Go && Name == "type_parameter_list"
	) Add(Role::SingletonSeparatorHost);
	if(
		Lang == Lang::Go && Names::GoSemicolonHost.HasName(Name) || Lang == Lang::Python && (Name == "module" || Name == "block") ||
		Lang == Lang::Swift && Name == "enum_class_body"
	) Add(Role::OptionalSemicolonHost);
	if(Name == "statement_list") Add(Role::EmptySemicolonSeq);
	if(Lang == Lang::Rust && Has(Role::OrdinaryFunctionDef)) Add(Role::AttributedTailFunction);
	if(
		Lang == Lang::PHP && (IsLoopOrSwitch || Name == "if_statement" || Name == "switch_block") || Name == "declare_statement" ||
		Name == "colon_block"
	) Add(Role::OptionalLoopTerminator);
	// 中間表現の構築と配置
	if(Name == "text") Add(Core::Role::LiteralText);
	if(Name == "%w(" || Name == "%i(") Add(Core::Role::WordArrayOpen);
	if(Name == ")") Add(Core::Role::WordArrayClose);
	if(Lang.IsJsTs() && (Name == "if_statement" || Name == "else_clause")) Add(Core::Role::DependentBranchLayout);
	if(Names::BreakOpaque.HasName(Name)) Add(Core::Role::BreakOpaque);
	if(Names::CompactRecurse.HasName(Name)) Add(Core::Role::CompactRecurse);
	if(Names::Compact.HasName(Name)) Add(Core::Role::Compact);
	if(Names::StrSeqContainer.HasName(Name)) Add(Core::Role::StrSeqContainer);
	if(Names::RubyArrayLiteral.HasName(Name)) Add(Core::Role::WordArray);
	if(Names::JsxTag.HasName(Name)) Add(Core::Role::ExprTag);
	if(Names::OptionalTypeMember.HasName(Name)) Add(Core::Role::OptionalTypeMember);
	if(Names::InfixOperator.HasName(Name)) Add(Core::Role::InfixOperator);
	if(Names::InitHeader.HasName(Name)) Add(Core::Role::InitHeader);
	if(Names::PipeParamList.HasName(Name)) Add(Core::Role::PipeParamList);
	if(Name == "super_expression") Add(Core::Role::BaseRef);
	if(Name == "typed_parameter") Add(Core::Role::AnnotatedParam);
	if(Name == "type") Add(Core::Role::TypeSlot);
	if(Name == "optional_type") Add(Core::Role::OptionalType);
	if(Name == "lambda_capture_initializer") Add(Role::CaptureInitializer);
	if(Name == "lambda_capture_specifier") Add(Core::Role::CaptureList);
	if(Name == "type_arguments") Add(Core::Role::GenericArgs);
	if(Names::StrInterpolation.HasName(Name)) Add(Core::Role::StrInterpolation);
	if(Names::ElseLikeClause.HasName(Name)) Add(Core::Role::ElseLikeClause);
	if(Name == "guard_statement") Add(Core::Role::GuardStmt);
	if(Names::PreprocConditional.HasName(Name)) Add(Core::Role::PreprocConditional);
	if(Name == "php_tag") Add(Core::Role::CodeOpeningTag);
	if(Names::ExpandContainer.HasName(Name)) Add(Core::Role::ExpandContainer);
	if(Names::AngleBracketList.HasName(Name)) Add(Core::Role::AngleBracketList);
	if(Names::NamespaceLike.HasName(Name)) Add(Core::Role::NamespaceLike);
	if(Names::Transparent.HasName(Name)) Add(Core::Role::Transparent);
	if(Names::AmbiguousBodyContainer.HasName(Name)) Add(Core::Role::AmbiguousBodyContainer);
	if(Lang == Lang::Ruby && Name == "heredoc_body") Add(Core::Role::DeferredLiteralBody);
	if(Name == "import_spec_list") {
		Add(Core::Role::BreakableDelimiterInterior);
		Add(Core::Role::DelimitedMemberSeq);
		Add(Core::Role::ImportItems);
	}
	if(Name == "import_spec") Add(Core::Role::ImportItem);
	if(Name == "do") Add(Core::Role::IterationSection);
	// C# の `switch` 式は腕を並べる本体を直に持ち，他の言語の `match` / `when` の本体と同じく腕毎に展開する
	const bool IsArmBody = Lang == Lang::CSharp && Name == "switch_expression";
	if((Names::ObjectLike.HasName(Name) || Has(Role::EnumerationBody)) && !IsArmBody) Add(Core::Role::ObjectLike);
	if(Names::RubyClassDefLike.HasName(Name)) Add(Core::Role::InheritedClass);
	if(Names::IndentContainer.HasName(Name) || IsArmBody) Add(Core::Role::IndentContainer);
	if(Names::StmtList.HasName(Name)) Add(Core::Role::StmtList);
	if(Names::GoGroupedDecl.HasName(Name)) Add(Core::Role::GroupedDecl);
	if(Names::PhpAltHost.HasName(Name)) Add(Core::Role::ColonBodyHost);
	if(Names::JsxContainer.HasName(Name)) Add(Core::Role::RenderedChildren);
	if(Names::StmtsOnlyBreak.HasName(Name)) Add(Core::Role::StmtsOnlyBreak);
	if(Names::RubyMethodDef.HasName(Name)) Add(Core::Role::EndDelimitedMethod);
	if(Names::UnaryPreOrUpdate.HasName(Name)) Add(Core::Role::UnaryPreOrUpdate);
	if(Name == "dynamic_variable_name") Add(Role::UnaryPreOrUpdate);
	if(Names::JsxTextLike.HasName(Name)) Add(Core::Role::RenderedText);
	if(Name == "array") Add(Core::Role::ArrayLiteral);
	if(Name == "decorator") Add(Core::Role::DeclDecorator);
	if(Name == "undef") Add(Core::Role::UncertainLocalBindings);
	if(Lang == Lang::Python && Name == "decorator" || Lang == Lang::Kotlin && Name == "annotation") {
		Add(Core::Role::MemberBindingModifier);
	}
	if(Name == "text_interpolation") Add(Core::Role::CodeTextBoundary);
	if(Names::RangeOperator.HasName(Name)) Add(Core::Role::RangeOperator);
	if(Names::ParenLeadType.HasName(Name)) Add(Core::Role::ParenLeadType);
	if(Names::PostfixReceiverChain.HasName(Name)) Add(Core::Role::PostfixReceiverChain);
	if(Names::RubyNumericLiteralSuffix.HasName(Name)) Add(Core::Role::NumericUnitSuffix);
	if(Names::MisparsedTemplateHost.HasName(Name)) Add(Core::Role::MisparsedTemplateHost);
	if(Names::OptionalMarker.HasName(Name)) Add(Core::Role::OptionalMarker);
	if(Names::AttachColonOrDot.HasName(Name)) Add(Core::Role::AttachColonOrDot);
	if(Names::SpaceSkip.HasName(Name)) Add(Core::Role::SpaceSkip);
	// Swift の同名のノードは後置クロージャーのラベルと補間の実引数ラベルのコロンを直接持ち，Kotlin の同名のノードはコロンを持たない
	// CSS の関数の実引数と値の囲みは，条件・特性の名前と値を分けるコロンを直接持つ (`if(sass($a): 1; else: 2)`)
	if(
		Names::NormColon.HasName(Name) || Lang == Lang::Swift && (Name == "call_suffix" || Name == "interpolated_expression") ||
		Lang == Lang::CSS && (Name == "arguments" || Name == "parenthesized_value")
	) Add(Core::Role::NormColon);
	if(Names::TypeCombination.HasName(Name)) Add(Core::Role::TypeCombination);
	if(Names::CombinatorSelector.HasName(Name)) Add(Core::Role::CombinatorSelector);
	if(Names::CssNumericVal.HasName(Name)) Add(Core::Role::DimensionNum);
	if(Names::CssSpacedValue.HasName(Name)) Add(Core::Role::SpacedValue);
	if(Name == "consteval" || Names::KotlinNotIsIn.HasName(Name)) Add(Core::Role::NegatableTestWord);
	if(Names::GeneratorStarHost.HasName(Name)) Add(Core::Role::GeneratorStarHost);
	if(Names::NewParenCall.HasName(Name)) Add(Core::Role::NewParenCall);
	if(Names::CastLikeExpr.HasName(Name)) Add(Core::Role::CastLikeExpr);
	if(Names::MacroLike.HasName(Name)) Add(Core::Role::MacroLike);
	if(Names::AttachBracket.HasName(Name)) Add(Core::Role::AttachBracket);
	if(Names::LeadingTypeArgs.HasName(Name)) Add(Core::Role::LeadingTypeArgs);
	if(Names::AttachParen.HasName(Name)) Add(Core::Role::AttachParen);
	if(Names::ReturnTuple.HasName(Name)) Add(Core::Role::ReturnTuple);
	if(Names::Control.HasName(Name)) Add(Core::Role::Control);
	if(Names::CParenDeclarator.HasName(Name)) Add(Core::Role::CompoundDeclarator);
	if(Names::BracketType.HasName(Name)) Add(Core::Role::BracketType);
	if(Names::SwiftKeywordNode.HasName(Name)) Add(Core::Role::NamedKeyword);
	if(Names::BraceAttach.HasName(Name)) Add(Core::Role::BraceAttach);
	if(Names::PtrDecl.HasName(Name) || Lang == Lang::PHP && Name == "variadic_parameter") Add(Core::Role::PtrDecl);
	if(Names::OpenTailToken.HasName(Name)) Add(Core::Role::OpenTailToken);
	if(Has(Role::PrefixableIncrement) || (Lang == Lang::Go || Lang == Lang::Swift) && Names::PostfixOrUpdateExpr.HasName(Name)) {
		Add(Core::Role::PostfixOrUpdateExpr);
	}
	if(Names::ColonPairHost.HasName(Name)) Add(Core::Role::ColonPairHost);
	if(Names::RangeLike.HasName(Name)) Add(Core::Role::RangeLike);
	if(Names::UnaryPrefixToken.HasName(Name)) Add(Core::Role::UnaryPrefixToken);
	if(Names::SeparatorToken.HasName(Name)) Add(Core::Role::SeparatorToken);
	if(Names::ParamContainer.HasName(Name)) Add(Core::Role::ParamContainer);
	if(Names::TargetedList.HasName(Name) || Lang == Lang::Python && Name == "type_parameter") Add(Core::Role::TargetedList);
	// 継承元とデコレーターの対象は，左辺式だけを括弧無で置ける
	if(Lang.IsJsTs() && (Name == "class_heritage" || Name == "decorator" || Name == "extends_clause")) {
		Add(Core::Role::LeftHandSideSlot);
	}
	// 記号名が其の儘綴りに為る文法の記号と，綴りが文法で１つに決まる名前付の葉
	if(!IsNamed) Add(Core::Role::GrammarToken);
	if(IsNamed && Names::GetFixedSpellingLeaves(Lang).HasName(Name)) Add(Core::Role::FixedSpellingLeaf);
	if(Names::HtmlTag.HasName(Name)) Add(Core::Role::TagSyntax);
	if(Names::GoType.HasName(Name)) Add(Core::Role::BracketedType);
	if(Names::ColonControl.HasName(Name)) Add(Core::Role::ColonControl);
	if(Names::Member.HasName(Name)) Add(Core::Role::Member);
	if(Names::BraceNoSpace.HasName(Name)) Add(Core::Role::BraceNoSpace);
	if(Names::ControlKeyword.HasName(Name)) Add(Core::Role::ControlKeyword);
	if(Names::PatternKind.HasName(Name)) Add(Core::Role::PatternKind);
	if(Names::RubyFlowExpr.HasName(Name)) Add(Core::Role::ValJump);
	if(Name == "conditional") Add(Core::Role::ConditionalOperator);
	if(Name == "interpolation" || Name == "raw_str_interpolation" || Name == "template_substitution") {
		Add(Core::Role::BreakableDelimiterInterior);
		Add(Core::Role::Interpolation);
	}
	if(Name == "template_function") Add(Core::Role::GenericFunction);
	if(
		Name == "assignment_expression" || Name == "binary_operator" || Name == "compound_assignment_expr" ||
		Name == "protocol_composition_type"
	) Add(Core::Role::BinaryOperator);
	if(Name == "plain_value") Add(Core::Role::UnitText);
	// Sass の計算に安全な値（Sass の言語仕様の calculation-safe と Dart Sass の `IsCalculationSafeVisitor`）
	if(Lang.IsScss) {
		if(Name == "float_value" || Name == "integer_value" || Name == "interpolation" || Name == "variable") {
			Add(Core::Role::CalculationSafeVal);
		}
		if(Name == "identifier" || Name == "plain_value") Add(Core::Role::CalculationSafeText);
		if(Name == "parenthesized_value") Add(Core::Role::CalculationSafeGroup);
	}
	if(Name == "variadic_type_parameter_declaration") Add(Core::Role::VariadicTypeParam);
	if(Lang != Lang::Python && Names::NamedTypeParam.HasName(Name)) Add(Core::Role::TemplateTypeParam);
	if(Lang == Lang::Cpp) {
		if(Name == "type_parameter_declaration") Add(Core::Role::TemplateTypeParam);
		if(Name == "parameter_declaration" || Name == "variadic_parameter_declaration") Add(Core::Role::TemplateValParam);
	}
	if(
		Name == "optional_type_parameter_declaration" || Name == "template_template_parameter_declaration" ||
		Name == "variadic_type_parameter_declaration"
	) Add(Core::Role::TemplateTypeParam);
	if(Name == "optional_parameter_declaration") Add(Core::Role::TemplateValParam);
	if(Name == "base_class_clause" || Name == "base_list") Add(Core::Role::BindingBaseClause);
	if(Name == "module_partition" || Name == "private_module_fragment_declaration") Add(Core::Role::AttachedColonPrefix);
	if(Name == "function_type") Add(Core::Role::FunctionType);
	if(Name == "function_type" || Name == "jsx_namespace_name" || Lang == Lang::Kotlin && Name == "property_declaration") {
		Add(Core::Role::AttachedQualifier);
	}
	if(Name == "dot" || Name == "relative_import") Add(Core::Role::DotName);
	if(
		Name == "impl_item" || Name == "index_signature" || Lang == Lang::Go && Name == "field_declaration" ||
		Lang == Lang::Python && Name == "keyword_pattern" || Name == "case_pattern" || Name == "complex_pattern" ||
		Name == "dict_pattern" || Name == "lambda_capture_initializer" || Name == "union_pattern"
	) Add(Core::Role::PrefixSignHost);
	if(Name == "function_pointer_type" || Name == "for_lifetimes" || Name == "use_bounds") Add(Core::Role::AngleBracketHost);
	if(Name == "spread_parameter" || Name == "preproc_params") Add(Core::Role::SpreadParam);
	if(
		Name == "parameter_pack_expansion" || Name == "base_class_clause" || Name == "lambda_capture_initializer" ||
		Name == "structured_binding_declarator" || Name == "using_declaration" || Name == "variadic_argument"
	) Add(Core::Role::PackExpansion);
	if(Name == "sizeof_expression") Add(Core::Role::SizeofExpr);
	if(Name == "this_expression") Add(Core::Role::SelfRef);
	if(Name == "bracketed_parameter_list") Add(Core::Role::IndexerParams);
	if(Name == "implicit_array_creation_expression") Add(Core::Role::InferredArrayConstruction);
	if(Name == "delete_expression") Add(Core::Role::AttachedKeywordBrackets);
	if(Name == "type_annotation" || Lang == Lang::Python && Name == "type") Add(Core::Role::TypeAnnotation);
	if(Name == "attribute_declaration") Add(Core::Role::AttributeDecl);
	if(Name == "template_string" || Lang == Lang::PHP && Name == "heredoc_body" || Name == "encapsed_string" || Name == "heredoc") {
		if(Name == "heredoc_body") Add(Core::Role::BreakableDelimiterInterior);
		Add(Core::Role::InterpolatedLiteral);
	}
	if(Name == "template_substitution") Add(Core::Role::TemplateInterpolation);
	if(Name == "interpolation_alignment_clause") Add(Core::Role::InterpolationAlignment);
	if(Name == "block_argument") Add(Core::Role::BlockArg);
	if(Name == "class_selector") Add(Core::Role::ClassSelector);
	if(Name == "nesting_selector") Add(Core::Role::NestingSelector);
	if(Name == "id_selector") Add(Core::Role::IdSelector);
	if(Name == "attribute_selector") Add(Core::Role::AttributeSelector);
	if(Name == "optional_chain") Add(Core::Role::OptionalChain);
	if(Name == "bang") Add(Core::Role::ExclamationMark);
	if(Name == "except_clause") Add(Core::Role::ExceptionClause);
	if(Name == "pointer_type") Add(Core::Role::PtrType);
	if(Name == "value_argument") Add(Core::Role::ValArg);
	if(Name == "operator_name") Add(Core::Role::OperatorName);
	if(Name == "channel_type") Add(Core::Role::ChannelType);
	if(Name == "key_path_expression") Add(Core::Role::KeyPath);
	if(Name == "reference_assignment_expression") Add(Core::Role::RefAssignment);
	if(Name == "field_declaration_list") Add(Core::Role::FieldList);
	if(Name == "export_statement") Add(Core::Role::ExportDecl);
	if(Name == "jsx_text") Add(Core::Role::ElementText);
	if(Name == "when_entry") Add(Core::Role::ValArm);
	if(Name == "block_body") Add(Core::Role::ClosureBody);
	if(Name == "enumerator_list") Add(Core::Role::EnumeratorSeq);
	if(Name == "heredoc_beginning") Add(Core::Role::DeferredLiteralStart);
	if(Names::PhpAltLeadingColon.HasName(Name)) Add(Core::Role::LeadingColonBody);
	if(Name == "colon_block") Add(Core::Role::ColonBody);
	if(Names::PreprocDirectiveOpen.HasName(Name)) Add(Core::Role::PreprocDirectiveOpen);
	if(Names::PreprocDirectiveClose.HasName(Name)) Add(Core::Role::PreprocDirectiveClose);
	if(IsSwitchStmtLike) Add(Core::Role::SwitchStmtLike);
	if(Name == "switch_expression") Add(Core::Role::SwitchVal);
	if(Name == "in_clause") Add(Core::Role::PatternSection);
	if(Names::ClassBodyContainer.HasName(Name)) Add(Core::Role::ClassBodyContainer);
	if(Names::ClassLike.HasName(Name) || Lang == Lang::CSharp && Name == "record_declaration") Add(Core::Role::ClassLike);
	if(Lang.IsJsTs() && (Name == "identifier" || Name == "await")) Add(Core::Role::AwaitCallHead);
	if(Lang == Lang::PHP && Has(Role::AlternativeBodyCloser)) Add(Core::Role::ColonBodyEnd);
	if(Names::CloserWord.HasName(Name)) Add(Core::Role::CloserWord);
	if(Lang == Lang::Swift && Has(Role::InfixOperator) || Lang == Lang::CSS && Has(Role::BinaryOperation)) {
		Add(Core::Role::AdjacencySensitiveInfix);
	}
	if(Lang == Lang::Ruby && Names::RubyStmtSeq.HasName(Name) || Lang == Lang::Swift && Name == "statements") {
		Add(Core::Role::DelimitedStmtSeq);
	}
	if(Name == "diagnostic" || Name == "directive") Add(Core::Role::HardLineDirective);
	if(Name == "exception_variable") Add(Core::Role::UnbrokenExceptionBinding);
	if(Lang == Lang::Swift && Names::SwiftPostfixCall.HasName(Name)) Add(Core::Role::OptionalInvocation);
	if(Lang == Lang::PHP && Names::PhpUnsplittable.HasName(Name)) Add(Core::Role::UnbrokenParenSyntax);
	if(Lang == Lang::Swift && Name == "import_declaration") Add(Core::Role::UnbrokenImport);
	if(Lang == Lang::Swift && (Name == "import_declaration" || Name == "key_path_string_expression")) {
		Add(Core::Role::UnbrokenNameHost);
	}
	if(Lang == Lang::Kotlin && Name == "super_expression") Add(Core::Role::UnbrokenBaseRef);
	if(Name == "nullable_type" || Name == "optional_type") Add(Core::Role::UnbrokenOptionalType);
	if(Lang == Lang::Go && Names::GoMemberList.HasName(Name)) {
		Add(Core::Role::ClassBodyContainer);
		Add(Core::Role::DelimitedMemberSeq);
	}
	if(Lang == Lang::Ruby && Names::RubyCondHost.HasName(Name)) Add(Core::Role::EmptyCondBody);
	if(Lang == Lang::Go && !Names::MultilineCommaContainer.HasName(Name) && !Has(Role::ImportItems)) {
		Add(Core::Role::NoDelimiterBreak);
	}
	if(Lang == Lang::TypeScript && Name == "binary_expression") Add(Core::Role::GenericLookalikeOperator);
	if(Lang == Lang::Ruby && Name == "block") Add(Core::Role::ClosureBlock);
	if(Lang == Lang::Ruby && Name == "block" || Name == "do_block") Add(Core::Role::InvocationBody);
	if(Names::PhpOpenTagEnd.HasName(Name)) Add(Core::Role::EmbeddedOpeningBoundary);
	if(Name == "chained_string") Add(Core::Role::UnbrokenStrSeq);
	if(Lang == Lang::Ruby && Has(Role::ExpandContainer)) Add(Core::Role::KeywordExpandedContainer);
	if(Lang == Lang::Go && Has(Role::AngleBracketList)) Add(Core::Role::ExpandedTypeParams);
	if(Lang == Lang::Kotlin && Names::KotlinAccessor.HasName(Name)) Add(Core::Role::AttachedAccessor);
	if(
		Lang == Lang::Go && Name == "import_declaration" ||
		Lang == Lang::Python && (Name == "import_from_statement" || Name == "future_import_statement")
	) Add(Core::Role::GroupedImport);
	if(
		(Lang.IsCFamily() || Lang == Lang::CSharp) && Has(Role::PreprocConditional) || Name == "preproc_elif" ||
		Name == "preproc_elifdef" || Name == "preproc_else"
	) Add(Core::Role::DirectiveBlankBoundary);
	if(Lang == Lang::Swift && Name == "switch_statement") Add(Core::Role::SwitchBodyLayout);
	if(
		Lang == Lang::Kotlin && Has(Role::InlineDefBody) ||
		Lang == Lang::Swift && (Has(Role::OrdinaryFunctionDef) || Name == "defer_statement") || Name == "computed_modify" ||
		Name == "computed_read" || Name == "precedence_group_declaration"
	) Add(Core::Role::DirectBraceLayout);
	if(Lang == Lang::Swift && Names::SwiftBraceBodyHost.HasName(Name)) Add(Core::Role::DirectControlBraceLayout);
	if(Lang == Lang::PHP && Has(Role::ColonBodyHost)) Add(Core::Role::AlternateBodyLayout);
	if(Names::GoSwitch.HasName(Name)) Add(Core::Role::TypedSwitchLayout);
	if(Lang == Lang::Rust && Name == "empty_statement") Add(Core::Role::AttachedEmptyStmt);
	if(Lang != Lang::Ruby && Has(Role::InheritedClass)) Add(Core::Role::NonKeywordClass);
	if(Name == "declaration_pattern" || Name == "implicit_type") Add(Core::Role::DeconstructionType);
	if(Name == "binary_operator") Add(Core::Role::AnnotationUnionOperator);
	if(Name == "none") Add(Core::Role::TypeUnionAtom);
	if(Lang == Lang::Ruby && Has(Role::NumericUnitSuffix)) Add(Core::Role::AttachedNumericUnit);
	if(Lang == Lang::Swift && Names::RangeOrUnaryExpr.HasName(Name) || Name == "suppressed_constraint") {
		Add(Core::Role::AttachedRangeOrUnary);
	}
	if(Lang == Lang::Rust && Name == "assignment_expression") Add(Core::Role::RangeAssignment);
	if(Lang == Lang::Rust && Name == "label" || Name == "value_argument_label") Add(Core::Role::AttachedLabel);
	if(Name == "start_tag") Add(Core::Role::SpacedAttributeTag);
	if(Lang == Lang::CSharp && Name == "lambda_expression") Add(Core::Role::TypedLambda);
	if(Name == "constructor_invocation") Add(Core::Role::AnnotationConstructor);
	if(Lang == Lang::CSharp && Has(Role::PtrDecl) || Name == "function_pointer_type") Add(Core::Role::PostfixPtrType);
	if(Name == "spread_expression") Add(Core::Role::ArgSpread);
	if(Lang == Lang::Rust && Name == "range_expression") Add(Core::Role::OpenRangeOperand);
	if(Lang == Lang::CSS && Names::CssNamespacePrefix.HasName(Name)) Add(Core::Role::AttachedSelectorNamespace);
	if(Lang == Lang::Ruby && Name == "lambda") Add(Core::Role::AttachedArrowLambda);
	if(Lang == Lang::Cpp && Name == "if_statement") {
		Add(Core::Role::AttachedNegationTest);
		Add(Core::Role::ConstantCondHost);
	}
	if(Lang == Lang::Swift && Name == "function_declaration") Add(Core::Role::OperatorFunctionDecl);
	if(Lang.IsCFamily() && Name == "binary_expression") Add(Core::Role::CastLookalikeOperator);
	if(Name == "block_body" || Name == "requirement_seq") Add(Core::Role::ClosureStmts);
	if(Lang == Lang::Ruby && Names::RubyBlock.HasName(Name)) Add(Core::Role::KeywordControlLayout);
	if(Lang == Lang::Kotlin && Name == "if_expression") Add(Core::Role::BracedConditionalVal);
	if(Lang == Lang::Python && (Name == "union_type" || Name == "type") || Name == "binary_operator") {
		Add(Core::Role::AnnotationUnionHost);
	}
	if(Lang == Lang::Python && Name == "for_statement") Add(Core::Role::ContinuationHeader);
	if(Lang == Lang::Swift && Names::SwiftHeaderStmt.HasName(Name)) Add(Core::Role::TightHeaderEquals);
	if(Lang == Lang::Swift && IsNamed && Name == "parameter") Add(Core::Role::SpacedParamEquals);
	if(Names::RubyAnonymousForward.HasName(Name)) Add(Core::Role::TightAnonymousForward);
	if(
		Lang == Lang::HTML &&
		(Name == "document" || Has(Role::TagSyntax) || Name == "attribute" || Name == "attribute_name" || Name == "text") ||
		Name == "xml_declaration" || Name == "element" || Name == "script_element" || Name == "style_element" ||
		Name == "attribute_value" || Name == "quoted_attribute_value" || Name == "raw_text" || Name == "entity" || Name == "doctype" ||
		Name == "erroneous_end_tag"
	) Add(Core::Role::MarkupSyntax);
	if(Lang == Lang::Kotlin && Name == "label") Add(Core::Role::PrefixLabel);
	if(Name == "then") Add(Core::Role::ThenSection);
	if(Name == "ensure") Add(Core::Role::EnsureSection);
	if(Name == "rescue") Add(Core::Role::RescueSection);
	if(Lang == Lang::Ruby && Name == "assignment" || Name == "operator_assignment") Add(Core::Role::KeywordValAssignment);
	if((Lang.IsCFamily() || Lang == Lang::CSharp || Lang == Lang::TypeScript) && Has(Role::MisparsedTemplateHost)) {
		Add(Core::Role::RecoverableTemplate);
	}
	if(Names::HashSplat.HasName(Name)) Add(Core::Role::AttachedHashSplat);
	if(Lang == Lang::Ruby && Names::RubyLowUnary.HasName(Name)) Add(Core::Role::AttachedLowUnaryWord);
	if(Name == "reference_modifier") Add(Core::Role::AttachedRefModifier);
	if(Names::PhpNamespaceUse.HasName(Name)) Add(Core::Role::AttachedNamespaceImport);
	if(Name == "control_structure_body") Add(Core::Role::SpacedControlBody);
	if(Lang == Lang::Kotlin && Name == "prefix_expression") Add(Core::Role::LabeledPrefix);
	if(Lang == Lang::Kotlin && Names::KotlinNegatableTest.HasName(Name)) Add(Core::Role::AttachedNegationTest);
	if(Lang == Lang::Kotlin && Names::KotlinNumericLiteralSuffix.HasName(Name)) Add(Core::Role::AttachedMagnitudeSuffix);
	if(Lang == Lang::CSS && Name == "%") Add(Core::Role::AttachedPercent);
	if(Name == "at_rule" || Name == "postcss_statement") Add(Core::Role::ComponentPrelude);
	// 重要指定の感嘆符と語は，前置の演算子と同じく間を空けずに１つの指定とする
	if(Name == "important") Add(Core::Role::AttachedRangeOrUnary);
	// セレクターの接頭記号と名前は密着させ，実引数は其の子の役割で扱う
	if(Names::CssSelectorAtomic.HasName(Name)) Add(Core::Role::AttachedSelector);
	if(Lang == Lang::CSS && Names::CssUndividedName.HasName(Name)) Add(Core::Role::UndividedName);
	if((Lang == Lang::Swift || Lang == Lang::TypeScript) && Name == "!" || Name == "!!") Add(Core::Role::PostfixAssertionMark);
	if(Lang == Lang::Ruby && Has(Role::AttachParen)) Add(Core::Role::BareCallArgs);
	if(Lang == Lang::Ruby && Has(Role::UnaryPreOrUpdate)) Add(Core::Role::SignedOperandHost);
	if(Name == "sizeof" || Lang == Lang::CSharp && Name == "typeof" || Name == "throw_specifier") {
		Add(Core::Role::AttachedTypeQuery);
	}
	if(Name == "infix_expression") Add(Core::Role::NamedInfix);
	if(Lang == Lang::Ruby && Names::RubyBraceBlock.HasName(Name) || Name == "requirement_seq") Add(Core::Role::InlineBraceBody);
	if(Has(Role::RepeatedControl) && !(Lang == Lang::Swift && Name == "do_statement")) Add(Role::LabeledLoop);
	if(!(Lang == Lang::Swift && Name == "do_statement") && (IsLoopOrSwitch || Names::SwitchOrWithExpr.HasName(Name))) {
		Add(Role::NestedBreakTarget);
	}
	if(Names::ClassLikeStrict.HasName(Name)) {
		Add(Role::AccessOrderedClass);
		Add(Role::MemberOwner);
	}
	if((Lang == Lang::CSharp || Lang == Lang::Java) && Name == "interface_declaration" || Name == "annotation_type_declaration") {
		Add(Role::ImplicitPublicMembers);
	}
	if(Name == "class_specifier") Add(Role::ImplicitPrivateClass);
	if(
		Name == "declaration_list" ||
		(Lang == Lang::Java || Lang == Lang::Kotlin || Lang == Lang::Swift || Lang == Lang::TypeScript) && Name == "class_body" ||
		Lang == Lang::Java && Name == "interface_body" || Name == "annotation_type_body" || Name == "enum_class_body" ||
		Name == "enum_declaration_list"
	) Add(Role::AccessOrderedBody);
	if(Name == "modifier" || Name == "visibility_modifier" || Name == "accessibility_modifier") Add(Role::AccessModifier);
	if(Name == "goto_statement") Add(Role::GotoInspection);
	if(
		(Lang == Lang::Java || Lang.IsJsTs() || Lang == Lang::Go) && Name == "labeled_statement" || Name == "label" ||
		Name == "statement_label"
	) Add(Role::LabelInspection);
	if(
		Name == "placeholder_type_specifier" || Name == "implicit_type" ||
		(Lang == Lang::Java || Lang == Lang::Rust || Lang == Lang::Kotlin || Lang == Lang::Swift) && Name == "type_identifier" ||
		Lang == Lang::TypeScript && Name == "predefined_type"
	) Add(Role::TypeInferenceInspection);
	if(
		Lang == Lang::PHP && Name == "method_declaration" || Name == "abstract_method_signature" || Name == "method_definition" ||
		Name == "method_signature"
	) Add(Role::ReturnHintContext);
	// 型を記述出来る関数形だけを検査し，戻値型を書けないラムダは含めない
	if(
		(Lang == Lang::Cpp || Lang == Lang::CSharp) && Name == "lambda_expression" || Name == "closure_expression" ||
		Name == "function_item" || Lang == Lang::Kotlin && (Name == "anonymous_function" || Name == "function_declaration") ||
		Lang == Lang::Swift && (Name == "function_declaration" || Name == "lambda_literal") || Lang == Lang::PHP &&
		(Name == "anonymous_function" || Name == "arrow_function" || Name == "function_definition" || Name == "method_declaration") ||
		Lang == Lang::TypeScript && (
			Name == "arrow_function" || Name == "function_declaration" || Name == "function_expression" || Name == "generator_function" ||
			Name == "generator_function_declaration" || Name == "method_definition"
		) || Name == "abstract_method_signature" || Name == "call_signature" || Name == "construct_signature" ||
		Name == "function_signature" || Name == "method_signature" || Lang == Lang::Python && Name == "function_definition"
	) Add(Role::ReturnHintRequired);
	if(
		Lang == Lang::Go && Name == "const_declaration" || Name == "short_var_declaration" || Name == "var_spec" ||
		Name == "let_declaration" ||
		(Lang == Lang::Kotlin || Lang == Lang::Swift) && (Name == "for_statement" || Name == "property_declaration") ||
		Lang == Lang::PHP && Name == "property_declaration" ||
		Lang == Lang::TypeScript && (Name == "catch_clause" || Name == "variable_declarator") || Name == "property_signature" ||
		Name == "public_field_definition" || Lang == Lang::Python && Name == "assignment"
	) Add(Role::OptionalDeclType);
	if(Name == "multi_variable_declaration") Add(Role::TypeHintBindingGroup);
	if(Lang == Lang::Python && Name == "global_statement" || Name == "nonlocal_statement") Add(Role::TypeHintExternalBinding);
	if(
		Name == "inferred_parameters" || Name == "closure_parameters" || Lang == Lang::Kotlin && Name == "lambda_parameters" ||
		Name == "lambda_function_type_parameters"
	) Add(Role::TypeHintParamContainer);
	if(
		Lang == Lang::CSharp && Name == "parameter" || Name == "implicit_parameter" || Lang == Lang::Java && Name == "identifier" ||
		Lang == Lang::Rust && Names::RustParamPattern.HasName(Name) || Lang == Lang::Kotlin && Name == "variable_declaration" ||
		Name == "multi_variable_declaration" || Name == "lambda_parameter" || Lang == Lang::PHP && Name == "variadic_parameter" ||
		Name == "property_promotion_parameter" || Name == "simple_parameter" ||
		Lang == Lang::TypeScript && (Name == "identifier" || Name == "optional_parameter") || Name == "required_parameter" ||
		Lang == Lang::Python && Name == "identifier" || Name == "default_parameter" || Name == "dictionary_splat_pattern" ||
		Name == "list_splat_pattern"
	) Add(Role::OptionalParamType);
	if(
		Names::RustParamNameWrapper.HasName(Name) ||
		Lang == Lang::TypeScript && (Name == "optional_parameter" || Name == "rest_pattern") || Name == "required_parameter"
	) Add(Role::ParamNameWrapper);
	if(Name == "pointer_expression") Add(Role::AddressOperation);
	if(Name == "preproc_def") Add(Role::MacroConstantInspection);
	if(Lang.IsCFamily() && Name == "using_declaration") Add(Role::ScopeImport);
	if(Lang.IsJsTs() && Name == "binary_expression") Add(Role::StrictEqualityInspection);
	if(Lang == Lang::Cpp && Name == "cast_expression") Add(Role::CastInspection);
	if(
		Has(Role::Conditional) || Has(Role::ConditionalBranchClause) || Names::ConditionalAlternative.HasName(Name) ||
		Lang == Lang::Ruby && Name == "if" || Name == "elsif" || Name == "if_modifier"
	) Add(Role::CondMergeInspection);
	if(
		Has(Role::IdentifierLeafLike) || Name == "variable_name" || Name == "instance_variable" || Name == "class_variable" ||
		Name == "global_variable"
	) Add(Role::BoolFlipName);
	if(Has(Role::BoolFlipName) || Has(Role::FieldName)) Add(Role::NameToken);
	if(Has(Role::AssignmentOperation) || Name == "operator_assignment" || Name == "assignment_statement") {
		Add(Role::BoolFlipInspection);
		Add(Role::IncrementInspection);
	}
	if(Has(Role::PostfixOrUpdateExpr)) Add(Role::PostfixInspection);
	if(Name == "number" || Name == "number_literal" || Name == "integer") Add(Role::ZeroLiteral);
	// 括弧・波括弧・宣言の正規化
	if(Names::RubyLowUnary.HasName(Name)) Add(Role::LowPrecUnaryKeyword);
	if(Names::RubyPatternTest.HasName(Name)) Add(Role::LowPrecPatternTest);
	if(Names::TypeColonParent.HasName(Name)) Add(Role::TypeColonParent);
	// Ruby のラムダは自身の本体で閉じ，`yield` は呼出と同じく括弧無の実引数を取る時だけ右へ開く為，何れも呼出と同じ基準で括弧の要否を決める
	const bool IsRubyCallLike = Lang == Lang::Ruby && (Name == "lambda" || Name == "yield");
	if(!IsRubyCallLike && Names::OpenPrefixExpr.HasName(Name)) Add(Role::OpenPrefixExpr);
	// PHP の `print`，`yield` は語の論理演算より強く，`throw`，`include`，`require`，`fn` は弱い
	if(Lang == Lang::PHP && Has(Role::OpenPrefixExpr) && Name != "print_intrinsic" && Name != "yield_expression") {
		Add(Role::PrefixAbsorbsLogicalWord);
	}
	// 後に型引数を受けない事が文法から確かな種類の型（処理系と各文法の定義で確かめた種類）
	if(
		Lang.IsJsTs() && (
			Name == "array_type" || Name == "literal_type" || Name == "lookup_type" || Name == "object_type" || Name == "predefined_type" ||
			Name == "template_literal_type" || Name == "this_type" || Name == "tuple_type" || Name == "type_arguments"
		) || Lang.IsCFamily() && (
			Name == "decltype" || Name == "enum_specifier" || Name == "placeholder_type_specifier" || Name == "primitive_type" ||
			Name == "sized_type_specifier" || Name == "template_argument_list"
		) || Lang == Lang::Rust && (Name == "array_type" || Name == "never_type" || Name == "tuple_type" || Name == "unit_type") ||
		Lang == Lang::CSharp &&
		(Name == "array_type" || Name == "nullable_type" || Name == "predefined_type" || Name == "tuple_type") ||
		Lang == Lang::Kotlin && Name == "nullable_type" || Lang == Lang::Swift &&
		(Name == "array_type" || Name == "dictionary_type" || Name == "metatype" || Name == "optional_type" || Name == "tuple_type")
	) Add(Role::TypeArgsClosedType);
	// C / C++ の `sizeof`，`alignof` と C++ の `new` の式も単項式（キャスト式の被演算子に置ける）
	if(
		Names::KeywordUnary.HasName(Name) ||
		Lang.IsCFamily() && (Name == "alignof_expression" || Name == "new_expression" || Name == "sizeof_expression")
	) Add(Role::KeywordUnary);
	if(Names::SwitchOrWithExpr.HasName(Name)) Add(Role::SwitchOrWithExpr);
	if(Names::PythonPostfix.HasName(Name)) Add(Role::CallAttributeOrSubscript);
	if(Names::IterationHeader.HasName(Name)) Add(Role::IterationHeader);
	if(Names::PostfixReceiverLeaf.HasName(Name)) Add(Role::PostfixReceiverLeaf);
	if(Names::PostfixCallHost.HasName(Name)) Add(Role::PostfixCallHost);
	if(Names::GoTypeName.HasName(Name)) Add(Role::CompositeTypeName);
	if(!IsRubyCallLike && Names::ParenInnerNoUnwrap.HasName(Name)) Add(Role::ParenInnerNoUnwrap);
	if(Names::RubyStmtHost.HasName(Name)) Add(Role::CommandStmtHost);
	if(Names::TypeArgLookalikeSlot.HasName(Name)) Add(Role::TypeArgLookalikeSlot);
	if(Names::JsInRestoring.HasName(Name)) Add(Role::MembershipExprBoundary);
	if(Names::PythonNum.HasName(Name)) Add(Role::AttributeSensitiveNum);
	if(Names::ReturnValParent.HasName(Name)) Add(Role::ReturnValParent);
	if(Names::ReturnValHost.HasName(Name)) Add(Role::ReturnValHost);
	if(Names::ForEachHeader.HasName(Name)) Add(Role::ForEachHeader);
	if(Names::AwaitTryCastExpr.HasName(Name)) Add(Role::AwaitTryCastExpr);
	if(Names::CsPostfixChain.HasName(Name)) Add(Role::ConditionalAccessChain);
	if(Names::CCastInner.HasName(Name)) Add(Role::CastTypePart);
	// C# の三項の枝とコレクション式の展開は，任意の式を直接置ける
	if(
		Names::ParenValSlot.HasName(Name) || Lang == Lang::CSharp && (Name == "conditional_expression" || Name == "spread_element")
	) Add(Role::ParenValSlot);
	if(Lang == Lang::CSharp && (Name == "collection_expression" || Name == "list_pattern")) Add(Role::SpreadableList);
	if(Lang == Lang::CSharp && Name == "when_clause" || Lang == Lang::Java && Name == "guard") Add(Role::CaseGuard);
	if(Lang == Lang::CSharp && (Name == "throw_expression" || Name == "when_clause")) Add(Role::ConditionalFreeSlot);
	if(Lang == Lang::Cpp && Names::CppConstantExprSlot.HasName(Name)) Add(Role::ConstantExprSlot);
	if(Lang == Lang::Cpp && (Name == "alignas_qualifier" || Name == "sizeof_expression" || Name == "template_argument_list")) {
		Add(Role::TypeOrExprSlot);
	}
	if(Names::ExprStmtLiteral.HasName(Name)) Add(Role::ExprStmtLiteral);
	if(Names::GreedyTailExpr.HasName(Name)) Add(Role::GreedyTailExpr);
	if(Names::ParenInnerFirstChildNoUnwrap.HasName(Name)) Add(Role::ParenInnerFirstChildNoUnwrap);
	if(Names::RustBlockLike.HasName(Name)) Add(Role::StmtEndingBlock);
	if(Names::RustStmtHead.HasName(Name)) Add(Role::BlockExprStmtHost);
	if(Names::RustValJump.HasName(Name)) Add(Role::OptionalValJump);
	if(Lang == Lang::Rust && Names::RustStructLiteralPath.HasName(Name)) Add(Role::StructLiteralPath);
	if(Names::RangeOrUnaryExpr.HasName(Name)) Add(Role::RangeOrUnaryExpr);
	if(
		Names::TypeCastRight.HasName(Name) || Lang == Lang::CSharp && Name == "is_expression" ||
		Lang == Lang::Kotlin && Name == "check_expression"
	) Add(Role::TypeCastRight);
	if(Names::GroupingTypeParen.HasName(Name)) Add(Role::GroupingTypeParen);
	if(Names::TsGreedyType.HasName(Name)) Add(Role::GreedyType);
	if(Names::TsFunctionType.HasName(Name)) Add(Role::CallableType);
	if(Names::SwiftTypeOperatorHost.HasName(Name)) Add(Role::ComposedTypeOperandHost);
	if(Lang == Lang::Kotlin && Names::KotlinTypeOperatorHost.HasName(Name)) Add(Role::NullableTypeOperandHost);
	if(Lang == Lang::Rust && Names::RustTypeOperatorHost.HasName(Name)) Add(Role::BorrowedTypeOperandHost);
	if(Names::GoConversionType.HasName(Name)) Add(Role::UnambiguousConversionType);
	if(Names::TypeOperatorInner.HasName(Name)) Add(Role::TypeOperatorInner);
	if(Name == "tuple") Add(Role::TupleVal);
	if(Name == "tuple_pattern" || Lang == Lang::Ruby && Name == "parenthesized_pattern") Add(Role::TuplePattern);
	if(Name == "case_pattern" || Lang == Lang::Rust && Name == "match_pattern") Add(Role::CasePattern);
	if(Name == "as_pattern") Add(Role::AliasPattern);
	if(Name == "union_pattern") Add(Role::AlternativePattern);
	if(Name == "list_splat" || Name == "splat_argument") Add(Role::SeqExpansion);
	if(Name == "named_expression") Add(Role::NamedVal);
	if(Name == "generator_expression") Add(Role::GeneratorExpr);
	if(Lang == Lang::Python && (Name == "argument_list" || Name == "list" || Name == "set") || Name == "tuple") {
		Add(Role::UnparenthesizedBindingValSlot);
	}
	if(
		Lang.IsJsTs() && (Name == "class" || Has(Role::FixedSpellingLeaf)) || Name == "function_expression" ||
		Name == "generator_function"
	) Add(Role::PostfixReceiverLeaf);
	if(Name == "for_in_clause") Add(Role::ComprehensionIteration);
	if(
		Name == "dictionary_comprehension" || Name == "generator_expression" || Name == "list_comprehension" ||
		Name == "set_comprehension"
	) Add(Role::ComprehensionScope);
	if(Lang == Lang::PHP && Name == "assignment_expression" || Lang == Lang::Ruby && Name == "assignment") {
		Add(Role::FirstAssignmentBinding);
	}
	if((Lang == Lang::PHP || Lang == Lang::Ruby) && Has(Role::FunctionScope)) Add(Role::FunctionBindingScope);
	if(Lang == Lang::Ruby && Name == "argument_list") Add(Role::ReturnValList);
	if(
		Lang == Lang::Ruby && (Name == "block" || Name == "lambda") || Name == "do_block" || Name == "by_ref" ||
		Name == "dynamic_variable_name" || Name == "global_declaration" || Name == "include_expression" ||
		Name == "include_once_expression" || Name == "reference_assignment_expression" || Name == "require_expression" ||
		Name == "require_once_expression"
	) Add(Role::UncertainLocalBindings);
	if(Name == "delete_statement") Add(Role::DeleteStmt);
	if(Name == "member_expression") Add(Role::MemberExpr);
	if(Name == "prefix_expression") Add(Role::PrefixExpr);
	if(Name == "open_start_range_expression") Add(Role::RangeWithoutStart);
	if(Name == "update_expression") Add(Role::UpdateExpr);
	if(Name == "open_end_range_expression") Add(Role::RangeWithoutEnd);
	if(Name == "invocation_expression") Add(Role::InvocationExpr);
	if(Name == "await") Add(Role::AwaitVal);
	if(Name == "conditional_expression") Add(Role::ConditionalExpr);
	if(Name == "negated_pattern" || Name == "not_operator") Add(Role::LogicalNegation);
	if(Name == "field_expression") Add(Role::FieldExpr);
	if(Name == "dependent_name") Add(Role::DependentTemplateName);
	if(Name == "navigation_suffix") Add(Role::NavigationSuffix);
	if(Name == "type_cast_expression") Add(Role::TrailingTypeCast);
	if(Name == "cast_expression") Add(Role::CastExpr);
	if(Name == "abstract_pointer_declarator") Add(Role::AbstractPtr);
	if(Name == "abstract_function_declarator") Add(Role::AbstractFunction);
	if(Name == "abstract_array_declarator") Add(Role::AbstractArray);
	if(Name == "if_clause") Add(Role::ComprehensionFilter);
	if(Name == "for_in_statement") Add(Role::ForInStmt);
	if(Name == "decltype") Add(Role::ValCategoryType);
	if(Name == "type_switch_statement") Add(Role::TypeSwitch);
	if(Name == "conditional_access_expression") Add(Role::ConditionalAccessExpr);
	if(Name == "argument") Add(Role::Arg);
	if(Name == "auto") Add(Role::DeducedTypeKeyword);
	if(Name == "ternary_expression") Add(Role::TernaryExpr);
	if(Name == "fold_expression") Add(Role::FoldExpr);
	if(Name == "range_expression") Add(Role::RangeExpr);
	if(Name == "tuple_type_item") Add(Role::TupleTypeItem);
	if(Name == "type_pack_expansion") Add(Role::TypePackExpansion);
	if(Name == "conditional_type") Add(Role::ConditionalType);
	if(Name == "infer_type") Add(Role::InferredType);
	if(Name == "protocol_composition_type") Add(Role::ProtocolComposition);
	if(Name == "type_conversion_expression") Add(Role::TypeConversion);
	if(Name == "value_binding_pattern") Add(Role::ValBindingPattern);
	if(Name == "reference_modifier") Add(Role::RefModifier);
	if(Names::DeclaratorHead.HasName(Name)) Add(Role::DeclaratorHead);
	if(Names::JsBindingName.HasName(Name)) Add(Role::BindingName);
	if(Names::RustBaseTraversal.HasName(Name)) Add(Role::MutationBaseTraversal);
	if(Names::RustRefPattern.HasName(Name)) Add(Role::RefBindingPattern);
	if(Name == "attribute_item") Add(Role::OuterExpansionAttribute);
	if(Name == "inner_attribute_item") Add(Role::InnerExpansionAttribute);
	if(Name == "import_statement" || Name == "future_import_statement") Add(Role::ImportStmt);
	if(Name == "import_from_statement") Add(Role::ImportedMemberBinding);
	if(Lang == Lang::Python && Name == "import_statement") Add(Role::ImportedModuleBinding);
	if(
		Name == "preproc_include" || Lang == Lang::Cpp && Name == "using_declaration" || Name == "namespace_alias_definition" ||
		Name == "using_directive" || Lang == Lang::Java && Name == "import_declaration" || Name == "import_spec" ||
		Lang == Lang::Rust && Name == "use_declaration" || Name == "import_header" ||
		Lang == Lang::Swift && Name == "import_declaration" || Name == "namespace_use_declaration"
	) Add(Role::ImportedPathBinding);
	if(Lang == Lang::Rust && Name == "use_list" || Name == "scoped_use_list") Add(Role::ImportPathGroup);
	if(Lang == Lang::PHP) if(!IsNamed && Name == "function") Add(Role::ImportKindMarker);
	if(Name == "namespace_use_declaration" || Name == "namespace_use_group") Add(Role::ImportPathGroup);
	if(Name == "namespace_use_clause") Add(Role::ImportPathItem);
	if(Lang == Lang::Rust && Name == "self") Add(Role::ImportSelfName);
	if(Lang == Lang::Kotlin && Name == "import_alias") Add(Role::ImportAlias);
	if(Name == "using_directive") Add(Role::ImportAliasOnly);
	if(Name == "use_wildcard" || Name == "wildcard_import" || Name == "asterisk") Add(Role::ImportWildcard);
	if(Lang == Lang::Swift) {
		if(Name == "import_declaration") Add(Role::ImportRequiresKind);
		if(
			!IsNamed && (
				Name == "func" || Name == "class" || Name == "struct" || Name == "enum" || Name == "typealias" || Name == "let" || Name == "var"
			)
		) Add(Role::ImportKindMarker);
	}
	if(!IsNamed && Name == "protocol") Add(Role::ImportKindMarker);
	if(Lang == Lang::Cpp && !IsNamed && (Name == "namespace" || Name == "enum")) Add(Role::ImportAllNamesMarker);
	if(Name == "ref_pattern") Add(Role::RefPattern);
	if(Name == "mut_pattern") Add(Role::MutablePattern);
	if(Name == "captured_pattern") Add(Role::CapturedPattern);
	if(Name == "let_condition") Add(Role::BindingCond);
	if(Name == "closure_expression") Add(Role::ClosureExpr);
	if(Name == "global_statement") Add(Role::GlobalStmt);
	if(Name == "mutable_specifier") Add(Role::MutableSpecifier);
	if(Name == "binding_pattern_kind") Add(Role::BindingMarker);
	if(Lang == Lang::Swift && Name == "infix_expression") Add(Role::CmpInfix);
	if(Lang == Lang::Swift && Name == "prefix_expression") Add(Role::PrefixAbsorbsInfix);
	if(Name == "is_pattern_expression" || Name == "relational_pattern") Add(Role::PatternTest);
	if(Name == "constant_pattern" || Name == "relational_pattern") Add(Role::ExprOperandPattern);
	if(Lang == Lang::CSharp && Name == "constant_pattern") Add(Role::ConstantPattern);
	if(Lang == Lang::CSharp && Name == "discard") Add(Role::DiscardPattern);
	if(Lang == Lang::CSharp && (Name == "and_pattern" || Name == "negated_pattern" || Name == "or_pattern")) {
		Add(Role::PatternCombinator);
	}
	// 型検査以下の優先順位の式，後続を取り込む式，他のパターンも同じ記号で始まる式 (`[1, 2]`)，先頭の名前を型と読める式（`a?.B`, `a with { }`, `await x`）
	if(
		static constexpr std::string_view NonConstantPatternOperands[]{
			"as_expression",
			"assignment_expression",
			"await_expression",
			"collection_expression",
			"conditional_access_expression",
			"conditional_expression",
			"is_expression",
			"is_pattern_expression",
			"lambda_expression",
			"query_expression",
			"with_expression"
		};
		Lang == Lang::CSharp && std::ranges::find(NonConstantPatternOperands, Name) != std::end(NonConstantPatternOperands)
	) Add(Role::NonConstantPatternOperand);
	if(
		Lang == Lang::CSharp && (
			Has(Role::BinaryExpr) || Name == "as_expression" || Name == "conditional_expression" || Name == "is_expression" ||
			Name == "is_pattern_expression"
		)
	) Add(Role::PatternOperandOperator);
	if(Lang == Lang::Kotlin && Name == "infix_expression") Add(Role::NamedInfixCall);
	if(Lang == Lang::Swift && (Name == "as_expression" || Name == "check_expression")) Add(Role::ComposedTypeCast);
	if(Lang == Lang::Ruby && Name == "call") Add(Role::CommandCall);
	if((Lang == Lang::CSharp || Lang == Lang::Java) && Name == "object_creation_expression") Add(Role::AtomicConstruction);
	if((Lang == Lang::CSharp || Lang == Lang::Kotlin || Lang == Lang::Swift) && Has(Role::NormalizedNum)) Add(Role::AtomicNum);
	if(Lang == Lang::Rust && Name == "try_expression") Add(Role::PostfixTry);
	if(Lang == Lang::Swift && Name == "?") Add(Role::OptionalNavigationMark);
	if(Name == "type_cast_expression") Add(Role::UnaryReceiverCast);
	if(Lang == Lang::Rust && Has(Role::AwaitTryCastExpr)) Add(Role::PostfixValOperation);
	if(Lang == Lang::Rust && Name == "await_expression") Add(Role::PostfixAwait);
	if(Lang == Lang::CSharp && Name == "switch_expression") Add(Role::UnwrappedSwitchSubject);
	if(Lang == Lang::Go && Name == "unary_expression") Add(Role::ChannelReceive);
	if(Lang == Lang::Cpp && Names::DecltypeIdExpr.HasName(Name)) Add(Role::DeducedValCategoryName);
	if((Lang == Lang::CSharp || Lang == Lang::Python) && Name == "interpolation") Add(Role::ColonSensitiveInterpolation);
	if(Lang == Lang::Python && Name == "conditional_expression") Add(Role::ConditionalTailOnly);
	if(Name == "unary" || Lang == Lang::Ruby && Has(Role::LowPrecPatternTest)) Add(Role::LowKeywordPrec);
	if((Lang.IsJsTs() || Lang == Lang::CSharp) && Name == "await_expression") Add(Role::PrefixAwait);
	if(Lang.IsJsTs() && Has(Role::PostfixReceiverChain)) Add(Role::AwaitNameReceiver);
	if(Name == "invocation_expression" || Lang == Lang::CSharp && Has(Role::SwitchOrWithExpr)) Add(Role::SwitchWithPrec);
	if(
		Lang == Lang::Python && (Name == "await" || Has(Role::CallAttributeOrSubscript) || Name == "conditional_expression") ||
		Has(Role::LogicalNegation)
	) Add(Role::KeywordExprPrec);
	if(
		(Lang == Lang::Rust || Lang == Lang::Kotlin || Lang == Lang::PHP) && Names::FieldCallee.HasName(Name) ||
		Lang == Lang::Kotlin && Name == "simple_identifier" || Name == "name"
	) Add(Role::CalleeNeedsGrouping);
	if(Lang.IsJsTs() && Has(Role::GroupingParen)) Add(Role::ConstructionReceiverParen);
	if(Lang == Lang::Ruby && Has(Role::GroupingParen)) Add(Role::CommandArgParen);
	if(Lang == Lang::Python && (Name == "attribute" || Name == "await") || Name == "if_clause") Add(Role::RestrictedExprOperand);
	if(Lang == Lang::PHP && Has(Role::GroupingParen)) Add(Role::RefValParen);
	if(Lang == Lang::PHP && Has(Role::ForEachHeader)) Add(Role::DelimitedIterationTarget);
	if(
		(Lang == Lang::Go || Lang == Lang::Rust || Lang == Lang::Swift || Lang == Lang::Ruby || Lang == Lang::Python) &&
		Names::ParenOptionalHeader.HasName(Name)
	) Add(Role::OptionalCondParen);
	if(Lang.IsCFamily() && Name == "cast_expression") Add(Role::KeywordCastOperand);
	if(Lang == Lang::CSharp && Has(Role::GroupingParen)) Add(Role::ConditionalAccessParen);
	if(
		(Lang == Lang::Cpp || Lang == Lang::CSharp || Lang == Lang::Kotlin || Lang == Lang::Swift || Lang == Lang::TypeScript) &&
		Has(Role::GroupingParen)
	) Add(Role::TypeArgAmbiguousParen);
	if((Lang.IsCFamily() || Lang == Lang::CSharp) && Name == "cast_expression") Add(Role::CastBeforeUnary);
	if(Lang.IsCFamily() && Has(Role::GroupingParen)) Add(Role::CastAmbiguousParen);
	if(Lang != Lang::Swift || Names::SwiftHeaderExprHost.HasName(Name)) Add(Role::BodyAmbiguousHeader);
	if(Lang == Lang::Rust && Has(Role::GroupingParen)) Add(Role::BlockEndingParen);
	if(Lang == Lang::Swift && Has(Role::GroupingParen)) Add(Role::OperatorBoundaryParen);
	if(Name == "composite_literal") Add(Role::NamedCompositeBody);
	if(Name == "struct_expression" || Name == "annotated_lambda" || Lang == Lang::Swift && Name == "lambda_literal") {
		Add(Role::HeaderBodyLikeVal);
	}
	if(Lang == Lang::Swift && Name == "tuple_expression") Add(Role::TransparentTupleParen);
	if(
		Lang == Lang::Swift && (Has(Role::AtomicNum) || Has(Role::StrLikeAll) || Name == "array_literal" || Name == "tuple_expression")
	) Add(Role::ClosurelessReceiver);
	if((Lang.IsJsTs() || Lang == Lang::Swift) && Has(Role::TypeCastRight)) Add(Role::ReopenableTypeCast);
	if(Lang == Lang::Swift && Has(Role::GroupingTypeParen)) Add(Role::WrappedTypeItem);
	if(Lang.IsJsTs() && Has(Role::GroupingTypeParen)) Add(Role::AlgebraicTypeParen);
	if(Lang.IsJsTs() && Name == "type_alias_declaration") Add(Role::KeywordLeadAlias);
	if(
		(Lang.IsJsTs() || Lang == Lang::Go || Lang == Lang::Rust || Lang == Lang::Kotlin || Lang == Lang::Swift) &&
		Has(Role::GroupingTypeParen)
	) Add(Role::RemovableTypeParen);
	if(Lang == Lang::Swift && Name == "function_type") Add(Role::TupleParamFunctionType);
	if(Lang == Lang::Go && Has(Role::GroupingTypeParen)) Add(Role::ConversionTypeParen);
	if(Lang == Lang::Swift && (Name == "pattern" || Has(Role::TightHeaderEquals))) Add(Role::RemovablePatternParen);
	// Kotlin の上位型の委譲の式と TypeScript の継承元も，後続の `{` を宣言の本体と読む見出である
	if(
		(Lang == Lang::Go || Lang == Lang::Rust || Lang == Lang::Swift) && Has(Role::Control) ||
		Lang == Lang::Swift && Has(Role::CatchClause) || Name == "explicit_delegation" || Name == "extends_clause"
	) Add(Role::BodyAmbiguousControl);
	if(Name == "local_variable_declaration") Add(Role::FinalizableLocal);
	if(Lang == Lang::Kotlin && Name == "property_declaration") Add(Role::ReplaceableBindingKeyword);
	if(Name == "do_while_statement") Add(Role::NestedLoopBodyBraces);
	if(
		Name == "pattern" || Lang == Lang::Ruby && (Name == "array_pattern" || Name == "find_pattern" || Name == "keyword_pattern") ||
		Lang == Lang::Rust &&
		(Name == "field_pattern" || Name == "slice_pattern" || Name == "tuple_pattern" || Name == "tuple_struct_pattern")
	) Add(Role::Pattern);
	if(Lang == Lang::Rust && Name == "reference_pattern") Add(Role::RefPattern);
	if(Lang == Lang::Rust && Name == "identifier") Add(Role::NormalizedBindingName);
	if(Name == "reference_expression") Add(Role::BorrowExpr);
	if(Lang == Lang::Rust && Name == "call_expression") Add(Role::ReceiverMutationCall);
	if(Lang == Lang::Rust && Name == "match_expression") Add(Role::BorrowingMatch);
	if(Names::RustLetBinding.HasName(Name)) Add(Role::MutablePatternBinding);
	// 入力側の読取（整形仕様 5.3，入力側はノード名を照合せず此の役割を読む）
	if(Lang == Lang::Ruby) {
		if(Names::RubyBinding.HasName(Name)) Add(Role::BindingExpr);
		if(Names::RubyLocalScope.HasName(Name)) Add(Role::LocalScope);
		if(Names::RubyFreshScope.HasName(Name)) Add(Role::IsolatedScope);
		if(Names::RubyCommandArgHost.HasName(Name)) Add(Role::CommandArgHost);
		if(Names::RubyCommandCondHost.HasName(Name)) Add(Role::CommandCondHost);
		if(IsNamed && (Name == "in" || Name == "until" || Name == "while")) Add(Role::DoBodyHeader);
		if(Names::RubyArgExtent.HasName(Name)) Add(Role::CommandArgExtent);
		if(!IsNamed && Names::RubyLowBinary.HasName(Name)) Add(Role::LowPrecBinaryKeyword);
		if(Names::RubyArgSeq.HasName(Name)) Add(Role::ElementSeq);
		if(IsNamed && Names::RubyArgListHost.HasName(Name)) Add(Role::ArgListHost);
		if(Names::RubyArgKeyword.HasName(Name)) Add(Role::ValTakingJump);
		if(!IsNamed && Names::RubyArgStart.HasName(Name)) Add(Role::ArgStartToken);
	}
	if(!IsNamed && Names::ContinuingKeyword.HasName(Name)) Add(Role::ContinuingWord);
	if(!IsNamed && (Lang.IsJsTs() && Names::JsRestrictedKeyword.HasName(Name) || Lang == Lang::Swift && Name == "return")) {
		Add(Role::RestrictedLineWord);
	}
	if(
		Lang == Lang::Go && (
			Has(Role::Identifier) || Has(Role::NumLiteral) || Names::GoSemicolonLiteral.HasName(Name) ||
			Names::GoSemicolonNamedToken.HasName(Name) || !IsNamed && Names::GoSemicolonToken.HasName(Name)
		)
	) Add(Role::LineEndingToken);
	if(Names::MacroBody.HasName(Name)) Add(Role::MacroBody);
	if(Names::MacroDef.HasName(Name)) Add(Role::MacroDef);
	if(
		Lang.IsCFamily() && (Names::CNameDecl.HasName(Name) || Name == "variadic_parameter_declaration") ||
		Lang == Lang::CSharp && (Name == "parameter" || Name == "variable_declarator")
	) Add(Role::NameDecl);
	if(Lang == Lang::CSharp && Name == "parameter") Add(Role::ParamDecl);
	if(
		Lang == Lang::CSharp && (Has(Role::ClassLike) && Name != "namespace_declaration" || Name == "type_parameter") ||
		Name == "delegate_declaration" || Name == "using_directive"
	) Add(Role::BareTypeDecl);
	if(Name == "namespace_declaration") Add(Role::NamespaceDef);
	if(Name == "file_scoped_namespace_declaration") Add(Role::Namespace);
	if(Lang.IsCFamily() && Name == "declaration") Add(Role::PotentialExprDecl);
	// C の構造体・共用体・列挙の名前は `struct` 等を伴わないと型に為らない為，指定子が裸の型名を導入するのは C++ だけ
	if(Names::CTypeAliasDecl.HasName(Name) || Lang == Lang::Cpp && Names::CppTypeSpecifier.HasName(Name)) Add(Role::BareTypeDecl);
	if(Names::Leaf.HasName(Name)) Add(Role::SrcLeaf);
	if(Names::Preproc.HasName(Name)) Add(Role::PreprocNode);
	if(Names::MultilineCommaContainer.HasName(Name)) Add(Role::DelimitedList);
	if(Lang == Lang::CSS && Names::CssDelimitedList.HasName(Name)) Add(Role::BreakableDelimiterInterior);
	if(Lang == Lang::CSS) {
		// モジュールの節は語を区切り，別名と修飾したミックスイン名は１トークンとして扱う
		if(Names::ScssModuleClause.HasName(Name)) Add(Role::SpaceKeyword);
		if(Names::ScssNameAtom.HasName(Name)) Add(Role::NameToken);
	}
	if(Name == "at_keyword" || Name == "variable_flag") Add(Role::NamedKeyword);
	// 単一要素のカンマはリストの種類を決める為，組と同じ保持条件へ投影する
	if(Name == "list_value") Add(Role::TupleLike);
	if(Lang == Lang::CSS && IsNamed && Name == "map") Add(Role::KeyedList);
	if(Lang.IsScss && (Name == "declaration" || Name == "each_statement" || Name == "return_statement")) Add(Role::BareListStmt);
	if(Names::ScssParamHost.HasName(Name)) Add(Role::ParamRule);
	if(Names::ScssModuleRule.HasName(Name)) Add(Role::ModuleRule);
	if(Names::CDeclaratorWrapper.HasName(Name)) Add(Role::NestingDeclarator);
	if(Lang == Lang::Cpp && Names::CppScopeBoundary.HasName(Name)) Add(Role::TemplateScanBoundary);
	if(
		Name == "constructor_invocation" || Name == "spread_expression" || Name == "unary" ||
		Lang == Lang::Swift && Name == "range_expression"
	) Add(Role::AdjacencyRecordingHost);
	if(Lang == Lang::Ruby && Name == "argument_list") Add(Role::AdjacencyRecordingOperand);
	if(Names::ReturnStmt.HasName(Name)) Add(Role::ReturningStmt);
	if(Names::ClauseBody.HasName(Name)) Add(Role::BodyEndingClause);
	if(Names::BraceClause.HasName(Name)) Add(Role::FollowingBodyClause);
	if(Lang == Lang::PHP && Names::PhpIfBranch.HasName(Name)) Add(Role::IfFollowingBranch);
	if(Lang == Lang::Ruby && Names::RubyDelimitedLiteral.HasName(Name)) Add(Role::DelimitedLiteral);
	if(Names::SequentialStmtContainer.HasName(Name)) Add(Role::SequentialStmts);
	if(Names::TransparentWrap.HasName(Name)) Add(Role::TransparentWrapper);
	if(Names::ThenDo.HasName(Name)) Add(Role::BodyTriggerWord);
	if(Lang.IsJsTs() && Names::JsMemberHost.HasName(Name)) Add(Role::OperandHeadedAccess);
	if(Names::HtmlRawTextElement.HasName(Name)) Add(Role::EmbeddedCodeElement);
	if(Lang == Lang::Java && Names::JavaEscapeHost.HasName(Name)) Add(Role::UnicodeEscapeHost);
	if(Lang == Lang::Java && Names::JavaExhaustiveCaseLabel.HasName(Name)) Add(Role::ExhaustiveCaseLabel);
	if(Names::HtmlElementWrap.HasName(Name)) Add(Role::MarkupElementNode);
	if(Lang.IsJsTs() && Names::JsStatementSequence.HasName(Name)) Add(Role::StmtOrMemberSeq);
	if(Name == "mapped_type_clause") Add(Role::MappedTypeClause);
	if(Lang == Lang::Swift) {
		if(Names::SwiftLiteralText.HasName(Name)) Add(Role::OpaqueLiteral);
		if(Has(Role::CatchClause) || Has(Role::TightHeaderEquals)) Add(Role::BracedHeaderStmt);
		if(!IsNamed && Names::SwiftHeaderLead.HasName(Name)) Add(Role::HeaderExprLead);
	}
	if(Lang == Lang::CSharp && Names::CsNameType.HasName(Name)) Add(Role::ExprTypeName);
	if(Lang.IsJsTs() && Names::JsModuleStatement.HasName(Name)) Add(Role::ModuleStmt);
	if(Lang.IsJsTs() && !IsNamed && Name == "meta") Add(Role::ModuleMetaWord);
	if(Name == "html_comment") Add(Role::UnsupportedComment);
	if(Name == "line_continuation") Add(Role::LineContinuation);
	if(Name == "array_rank_specifier") Add(Role::ArrayRank);
	if(Name == "array_type") Add(Role::ArrayTypeSyntax);
	if(Name == "block_parameters") Add(Role::BlockParamList);
	if(Name == "comment") Add(Role::CommentNode);
	if(Name == "composite_literal") Add(Role::CompositeLiteral);
	if(Name == "const_declaration") Add(Role::ConstantDeclNode);
	if(Name == "const_spec") Add(Role::ConstantSpec);
	if(Name == "declaration_expression") Add(Role::DeclExpr);
	if(Name == "doctype" || Name == "xml_declaration") Add(Role::MarkupDeclaration);
	if(Name == "enumerator") Add(Role::EnumerationItem);
	if(Name == "erroneous_end_tag") Add(Role::ErroneousEndTag);
	if(Name == "func_literal") Add(Role::FunctionLiteral);
	if(Name == "function_declaration") Add(Role::FunctionDeclNode);
	if(Name == "heredoc_body") Add(Role::HeredocBody);
	if(Name == "if_statement") Add(Role::IfStmtNode);
	if(Name == "import_declaration") Add(Role::ImportDeclNode);
	if(Name == "include_statement") Add(Role::IncludeStmtNode);
	if(Name == "format_specifier" || Name == "interpolation_format_clause") Add(Role::InterpolationFormat);
	if(Name == "label_name") Add(Role::LabelName);
	if(Name == "left_assignment_list") Add(Role::LeftAssignmentList);
	if(Name == "line_comment") Add(Role::LineCommentNode);
	if(Name == "lost_tag_names") Add(Role::LostElementNames);
	if(Name == "placeholder") Add(Role::PlaceholderNode);
	if(Name == "preproc_call") Add(Role::PreprocCall);
	if(Name == "preproc_function_def") Add(Role::PreprocFunctionDef);
	if(Name == "preproc_include") Add(Role::PreprocInclude);
	if(Name == "qualified_name") Add(Role::QualifiedNameNode);
	if(Name == "raw_text") Add(Role::RawTextNode);
	if(Name == "receive_statement") Add(Role::ReceiveStmt);
	if(Name == "regex_literal") Add(Role::RegexLiteralNode);
	if(Name == "regex_pattern") Add(Role::RegexPattern);
	if(Name == "rule_set") Add(Role::SelectorRule);
	if(Name == "scoped_identifier") Add(Role::ScopedIdentifier);
	if(Name == "selector_query" || Name == "selectors") Add(Role::SelectorList);
	if(Name == "self_closing_tag") Add(Role::SelfClosingTag);
	if(Name == "short_var_declaration") Add(Role::ShortVarDecl);
	if(Name == "source_file") Add(Role::SrcFileNode);
	if(Name == "struct_expression") Add(Role::StructExpr);
	if(Name == "super") Add(Role::SuperRef);
	if(Name == "var_declaration") Add(Role::VarDeclNode);
	if(Name == "var_spec") Add(Role::VarSpec);
	if(Name == "variadic_parameter_declaration") Add(Role::VariadicParamDecl);
	if(Name == "where_clause") Add(Role::WhereClauseNode);
	if(Name == "(") Add(Role::OpeningParenToken);
	if(Name == "}") Add(Role::ClosingBraceToken);
	if(Name == ">") Add(Role::GreaterThanToken);
	if(Name == "<") Add(Role::LessThanToken);
	if(Name == "::") Add(Role::DoubleColonToken);
	if(Name == "=") Add(Role::AssignmentToken);
	if(Name == ":=") Add(Role::ShortAssignmentToken);
	if(Name == ".") Add(Role::DotToken);
	if(Name == ",") Add(Role::CommaToken);
	if(Name == "arrow_function") Add(Role::ArrowFunctionNode);
	if(Name == "tag_name") Add(Role::TagNameNode);
	if(Name == "php_end_tag") Add(Role::PhpEndTag);
	if(Name == "start_tag") Add(Role::StartTag);
	if(Name == "non_null_expression") Add(Role::NonNullExpr);
	if(Name == "subscript_expression") Add(Role::SubscriptExprNode);
	if(Name == "[") Add(Role::OpeningBracketToken);
	if(Name.starts_with('>')) Add(Role::AngleCloseToken);
	if(Lang == Lang::CSS && Name == "ERROR") Add(Role::LaggingGrammarError);
	if(Lang == Lang::Python && Name == "string") Add(Role::VerbatimQuotedStr);
	// 文字列の中の単純な補間 (`"$a->b"`, `"$a[0]"`) は空白も改行も文字列の本文に為る為，補間の儘保つ
	if(
		Lang == Lang::PHP && (Name == "member_access_expression" || Name == "subscript_expression") ||
		Name == "dynamic_variable_name" || Name == "nullsafe_member_access_expression"
	) Add(Role::VerbatimInterpolation);
	if(Lang.IsJsTs() && Name == "yield_expression") Add(Role::GeneratorStarHost);
	if(Lang == Lang::Python && Name == "interpolation") Add(Role::DebugInterpolation);
	if(Lang == Lang::Rust && Name == "macro_definition") Add(Role::MacroRuleDef);
	if(Lang.IsCFamily() && Name == "template_type") Add(Role::TemplateInstantiationType);
	if(Name == "template_declaration") Add(Role::TypeParamScope);
	if(Name == "namespace_identifier" || Name == "package_identifier") Add(Role::NamespaceName);
	if(Name == "short_var_declaration") Add(Role::ReassigningShortDecl);
	if(
		Lang == Lang::Cpp && (Name == "->*" || Name == ".*") || Lang == Lang::CSS && (Name == "and" || Name == "or") ||
		Lang == Lang::Go && Name == ":=" || Lang == Lang::Kotlin && Name == "?:"
	) Add(Role::TrailingOperatorToken);
	if(Name == "send_statement") {
		Add(Role::InfixOperator);
		Add(Role::UnfieldedOperator);
	}
	if(Lang == Lang::Swift && Name == "user_type" || Name == "metatype") Add(Role::SpacelessTypeName);
	if(Lang.IsCFamily() && Name == "parenthesized_expression") Add(Role::MacroGuardedParens);
	if(Lang == Lang::CSS && Name == "identifier") Add(Role::PlainValWord);
	if(Name == "uninterpreted") Add(Role::TrailingDataSection);
	if(Lang == Lang::Swift && Name == "range_expression") Add(Role::SpacingSensitiveRange);
	// 演算子のフィールドの無い二項の構文（後の改行で終端の無い範囲に変わる Swift の範囲を除く，行分割仕様 1.3）
	if(
		static constexpr std::string_view UnfieldedOperations[]{
			"as_expression",
			"check_expression",
			"infix_expression",
			"instanceof_expression",
			"is_expression",
			"is_pattern_expression",
			"named_expression",
			"range_expression",
			"range_pattern",
			"satisfies_expression",
			"type_cast_expression"
		};
		std::ranges::find(UnfieldedOperations, Name) != std::end(UnfieldedOperations) && !Has(Role::SpacingSensitiveRange)
	) Add(Role::UnfieldedOperator);
	if(Lang.IsJsTs() && IsNamed && Names::JsLetBindingHead.HasName(Name)) Add(Role::SplitBindingHead);
	// C# の文脈キーワードを包む識別子も，名前全体を１つのトークンとして投影する
	if(Names::VerbatimNode.HasName(Name) || Lang == Lang::CSharp && Has(Role::Identifier)) Add(Role::SrcCopiedNode);
	if(Names::Unformattable.HasName(Name)) Add(Role::VerbatimSubtree);
	if(Lang == Lang::Kotlin) {
		// 修飾名だけを逐語に保ち，インポートの宣言と項目は構文へ投影する
		if(Name == "identifier") Add(Role::ImportLeaf);
		if(Names::KotlinClassMember.HasName(Name)) Add(Role::ClassMember);
	}
	if(Name == "script_element") Add(Role::EmbeddedScriptElement);
	// トークンの折返位置と区切をノードの役割として記録する
	static constexpr std::array<std::string_view, 4> LeadingBreakTokens{")", "]", "]]", "}"};
	static constexpr std::array<std::string_view, 10> TrailingBreakTokens{"#[", "(", ",", "->", ":", ";", "=>", "[", "[[", "{"};
	static constexpr std::array<std::string_view, 41> TrailingOperatorTokens{
		"!=",
		"!==",
		"%",
		"%=",
		"&",
		"&&",
		"&&=",
		"&=",
		"*",
		"**",
		"**=",
		"*=",
		"+",
		"+=",
		"-",
		"-=",
		"/",
		"/=",
		"<",
		"<<",
		"<<=",
		"<=",
		"<=>",
		"=",
		"==",
		"===",
		">",
		">=",
		">>",
		">>=",
		">>>",
		">>>=",
		"?",
		"?\?",
		"?\?=",
		"^",
		"^=",
		"|",
		"|=",
		"||",
		"||="
	};
	if(std::ranges::find(LeadingBreakTokens, Name) != LeadingBreakTokens.end()) Add(Role::LeadingBreakToken);
	if(std::ranges::find(TrailingBreakTokens, Name) != TrailingBreakTokens.end()) Add(Role::TrailingBreakToken);
	if(std::ranges::find(TrailingOperatorTokens, Name) != TrailingOperatorTokens.end()) Add(Role::TrailingOperatorToken);
	if(Name == "->" || Name == "?->") Add(Role::MemberAccessArrow);
	if(Name == ";") Add(Role::StmtTerminatorToken);
	if(Name == "{") Add(Role::OpeningBraceToken);
	if(Name == ")") Add(Role::ClosingParenToken);
	if(Name == "]") Add(Role::ClosingSquareToken);
	if(Name == ":") Add(Role::ColonToken);
	if(Name == "?") Add(Role::QuestionToken);
	if(Name == "!") Add(Role::ExclamationToken);
	if(Name == "/>") Add(Role::SelfClosingTagToken);
	if(Name == "**") Add(Role::ExponentToken);
	if(Name == "...") Add(Role::SpreadToken);
	if(Name == ".." || Name == "...") Add(Role::OpenRangeToken);
	if(Name == "*") Add(Role::AsteriskToken);
	if(Name == "&") Add(Role::AmpersandToken);
	if(Name == "::") Add(Role::ScopeQualifierToken);
	if(Name == "|") Add(Role::PipeToken);
	if(Name == "??") Add(Role::CoalescingToken);
	// 省略可能な参照の記号は，文法に依り無名の記号か，綴りの固定した名前付の葉とする
	if(Name == "?." || Name == "optional_chain") Add(Role::OptionalAccessToken);
	if(Name == "&.") Add(Role::SafeAccessToken);
	// 参照の継続が許される側を，共通の折返の役割へ対応付ける
	if(Has(Role::ScopeQualifierToken)) {
		if(Lang == Lang::Kotlin || Lang == Lang::Ruby) Add(Role::TrailingOperatorToken);
		else Add(Role::LeadingBreakToken);
	}
	// 行末の名前の後へ文区切を補う Go は，`.` の直後でだけ改行出来る（行分割仕様 1.2）
	// CSS の `.` はクラスセレクターの開始と名前空間の区切で，何方の側も折れない（行分割仕様 1.1）
	if(Has(Role::DotToken) && Lang != Lang::CSS) Add(Lang == Lang::Go ? Role::TrailingBreakToken : Role::LeadingBreakToken);
	if(Has(Role::OptionalAccessToken) || Has(Role::SafeAccessToken)) Add(Role::LeadingBreakToken);
	if(Name == "->") Add(Role::RightArrowToken);
	if(Name == "=>") Add(Role::FatArrowToken);
	if(Name == "?->") Add(Role::OptionalArrowToken);
	if(Name == "/") Add(Role::SlashToken);
	if(Name == "</") Add(Role::ClosingTagOpenToken);
	if(Name == "@") Add(Role::AtToken);
	if(Name == "\\") Add(Role::BackslashToken);
	if(Name == "#") Add(Role::HashToken);
	if(Name == "#[") Add(Role::AttributeOpenToken);
	if(Name == "<!") Add(Role::MarkupDeclOpenToken);
	if(
		Name == "#{" || Name == "${" || Name == "\\(" || Name == "interpolation_expression_start" ||
		Name == "raw_str_interpolation_start"
	) Add(Role::InterpolationOpenToken);
	if(Name == "\\(" || Name == "raw_str_interpolation_start") Add(Role::OpeningParenToken);
	if(Name == "interpolation_expression_end") Add(Role::InterpolationCloseToken);
	if(Name == "[[") Add(Role::DoubleSquareOpenToken);
	if(Lang == Lang::Cpp && !IsNamed && (Name == "[" || Name == "delete")) Add(Role::SquareConflictToken);
	if(Name == "]]") Add(Role::DoubleSquareCloseToken);
	if(Name == "~") Add(Role::TildeToken);
	if(!IsNamed && Name == "_") Add(Role::WildcardToken);
	if(Name == "++" || Name == "--") Add(Role::ChangeByOneToken);
	if(Name == "+" || Name == "-") Add(Role::NumericSignToken);
	if(Name == "then") Add(Role::CondBodyDelimiterToken);
	if(Name == "do") Add(Role::IterationBodyDelimiterToken);
	// トークンの端の記号の形（配置の段が挿入位置の前後の繋がりを判ずる，整形仕様 8.5）
	if(!IsNamed && !Name.empty()) {
		const unsigned char First = Name.front(), Last = Name.back();
		if(First == '(' || First == '[' || First == '{') Add(Role::OpeningBracketLead);
		switch(First) {
		case '(':
			Add(Role::OpeningParenLead);
			break;
		case '[':
			Add(Role::OpeningSquareLead);
			break;
		case '{':
			Add(Role::OpeningBraceLead);
			break;
		}
		if(First == ')' || First == ']' || First == '}') Add(Role::ClosingBracketLead);
		// 並びを終えるトークン（ブロックの仮引数の `|a,|` のカンマは構文を決める為，`|` を含めない，規約 3.12）
		if(Has(Role::ClosingBracketLead) || Has(Role::FatArrowToken) || Has(Role::GreaterThanToken) || Has(Role::RightArrowToken)) {
			Add(Role::ListCloseToken);
		}
		switch(First) {
		case '<':
			Add(Role::OpeningAngleLead);
			break;
		case ';':
			Add(Role::StmtTerminatorLead);
			break;
		case ',':
			Add(Role::CommaLead);
			break;
		case '?':
			Add(Role::QuestionLead);
			break;
		case '|':
			Add(Role::PipeLead);
			break;
		case '}':
			Add(Role::ClosingBraceLead);
			break;
		}
		if(First == ',' || First == ';') Add(Role::SeparatorLead);
		if(Name.starts_with("()")) Add(Role::EmptyParensLead);
		if(Last == '(' || Last == '[' || Last == '{') Add(Role::OpeningBracketTail);
		switch(Last) {
		case ')':
			Add(Role::ClosingParenTail);
			break;
		case ';':
			Add(Role::StmtTerminatorTail);
			break;
		case ',':
			Add(Role::CommaTail);
			break;
		case '{':
			Add(Role::OpeningBraceTail);
			break;
		}
	}
	// 宣言へ読み替え得る演算子と，実引数を調べる構造の投影
	if(Lang.IsCFamily() && !IsNamed && (Name == "&" || Name == "&&" || Name == "*" || Name == "<" || Name == ">" || Name == ">>")) {
		Add(Role::DeclaratorOperator);
	}
	if(!IsNamed) {
		if(Names::StrDelimiter.HasName(Name)) Add(Role::QuoteToken);
		else if(Name.size() > 1 && Name.back() == '"') {
			if(
				const std::span<const std::string_view> Prefixes = GetStrPrefixes(Lang);
				std::ranges::find(Prefixes, Name.substr(0, Name.size() - 1)) != Prefixes.end()
			) Add(Role::QuoteToken);
		}
	}
	if(Lang == Lang::Swift) {
		static constexpr std::array<std::string_view, 10> BinaryOperations{
			"additive_expression",
			"bitwise_operation",
			"comparison_expression",
			"conjunction_expression",
			"disjunction_expression",
			"equality_expression",
			"infix_expression",
			"multiplicative_expression",
			"nil_coalescing_expression",
			"range_expression"
		};
		static constexpr std::array<std::string_view, 4> PostfixExprs{
			"call_expression",
			"navigation_expression",
			"postfix_expression",
			"postfix_if_config_expression"
		};
		static constexpr std::array<std::string_view, 9> PrecBoundaries{
			"as_expression",
			"assignment",
			"await_expression",
			"check_expression",
			"consume_expression",
			"open_end_range_expression",
			"open_start_range_expression",
			"try_expression",
			"unsafe_expression"
		};
		const bool IsBinary = std::ranges::find(BinaryOperations, Name) != BinaryOperations.end();
		if(IsBinary) Add(Role::BinaryPrecExpr);
		if(IsBinary || Name == "prefix_expression" || Name == "ternary_expression") Add(Role::PostfixBindingOperand);
		if(std::ranges::find(PostfixExprs, Name) != PostfixExprs.end()) Add(Role::PostfixBindingExpr);
		if(std::ranges::find(PrecBoundaries, Name) != PrecBoundaries.end()) Add(Role::OperatorPrecBoundary);
		if(Name == "ternary_expression") Add(Role::ConditionalOperatorExpr);
		if(Name == "consume_expression" || Name == "value_parameter_pack") Add(Role::WordPrefixedOperand);
	}
	if(Lang == Lang::Java && (Name == "character_literal" || Name == "string_literal")) Add(Role::EscapeLiteralHost);
	if(Lang == Lang::Java && Name == "block_comment") Add(Role::BlockCommentNode);
	if(Names::StructuralParenBoundary.HasName(Name)) Add(Role::StructuralParenBoundary);
	if(Names::MeaningfulParenGroup.HasName(Name)) Add(Role::MeaningfulParenGroup);
	if(Names::ReceiverParenHost.HasName(Name)) Add(Role::ReceiverParenHost);
	if(Name == "<-") Add(Role::ChannelReceiveToken);
	if(Name == "!!") Add(Role::NonNullAssertionToken);
	if(!IsNamed && !Name.empty()) {
		const unsigned char First = Name.front();
		if(Name.back() == '*') Add(Role::PtrMemberAccess);
		if(std::string_view("<>+-.[(`").find(First) != std::string_view::npos) Add(Role::InstantiationContinuationLead);
		// 名前の後と式の始まりの両方に置けるトークンと，TypeScript が同じ行の名前の `await`，`yield` の被演算子と読む語
		if(
			Lang.IsJsTs() && Name.size() == 1 && std::string_view("!([+-/<`").find(First) != std::string_view::npos ||
			Lang == Lang::Swift && (Has(Role::DotToken) || Has(Role::OpeningBracketToken) || Has(Role::OpeningParenToken))
		) Add(Role::AwaitOperandLead);
		if(Lang == Lang::TypeScript && First >= 'a' && First <= 'z') Add(Role::SameLineOperandWord);
		if(Name.find_first_of("<>") != std::string_view::npos) Add(Role::AngleConflictToken);
		if(std::string_view("-+*&^").find(First) != std::string_view::npos) Add(Role::CastOperandLead);
		if(
			std::string_view("*&-+").find(First) != std::string_view::npos && !(Name.size() > 1 && Name[1] == '=') &&
			!Name.starts_with("->")
		) Add(Role::CastContinuationToken);
		if(First == '*' || First == '(') Add(Role::CastUpdateFollowerLead);
		if(Name.find(':') != std::string_view::npos) Add(Role::InterpolationFormatSeparator);
		if(std::string_view("\"'@$").find(First) != std::string_view::npos) Add(Role::InterpolationOpaqueLead);
		if(Name == ":]") Add(Role::ClosedValTerminator);
		if(
			Lang == Lang::TypeScript && std::string_view("(`+-[/").find(First) != std::string_view::npos || Lang == Lang::Cpp &&
			(Name.size() == 1 && std::string_view("&(*+-").find(First) != std::string_view::npos || Name == "&&" || Name == "::") ||
			Lang == Lang::Swift && (Name == "(" || Name == "." || Name == "[" || Name == "{")
		) Add(Role::TypeArgOpeningLead);
		// 単独の `#` は，後置のクロージャーを取るマクロの呼出の始まりで，中を区切らない
		if(std::string_view("\"#'`([{").find(First) != std::string_view::npos && Name != "#") Add(Role::BodyDelimiterLead);
		if(First == '.') Add(Role::MemberAccessLead);
		if(Name.back() == '.' && Lang != Lang::CSS) Add(Role::MemberAccessTail);
	}
	if(
		Lang == Lang::Rust && !IsNamed && !Name.empty() && Name.find_first_not_of("!#$%&'*+,-./:;<=>?@^|~") == std::string_view::npos
	) Add(Role::JointPunctuationToken);
	if(Lang == Lang::Rust && !IsNamed && Name == "!") Add(Role::ExclamationMark);
	// 初期値の並びの評価順の判定で，読む値を子だけに委ねる構文（載せない構文は変わり得る値を読むと見做す）
	// 二項演算は除算・剰余・シフト・インタフェースの等価比較でパニックを起こし得る為，演算子と被演算子で判定する
	static constexpr std::array<std::string_view, 42> OrderFreeExprs{
		"&",
		"&&",
		"&^",
		"*",
		"+",
		"-",
		"<",
		"<=",
		">",
		">=",
		"^",
		"argument_list",
		"channel_type",
		"composite_literal",
		"escape_sequence",
		"expression_list",
		"false",
		"float_literal",
		"generic_type",
		"imaginary_literal",
		"int_literal",
		"interpreted_string_literal",
		"interpreted_string_literal_content",
		"iota",
		"keyed_element",
		"literal_element",
		"literal_value",
		"nil",
		"package_identifier",
		"parenthesized_expression",
		"parenthesized_type",
		"pointer_type",
		"qualified_type",
		"raw_string_literal",
		"raw_string_literal_content",
		"rune_literal",
		"true",
		"type_arguments",
		"type_elem",
		"unary_expression",
		"|",
		"||"
	};
	if(Lang == Lang::Go && std::ranges::binary_search(OrderFreeExprs, Name)) Add(Role::OrderFreeExpr);
	if(!IsNamed) {
		if(Name.size() == 1 && std::string_view(")]},;").find(Name) != std::string_view::npos) Add(Role::ExprTerminator);
		else if(Name == "else") Add(Role::ElseKeyword);
		// トークンの役割の返戻
		return Roles;
	}
	// 文と要素と型に固有の役割
	if(Lang.IsJsTs()) {
		static constexpr std::array<std::string_view, 17> Stmts{
			"ambient_declaration",
			"break_statement",
			"continue_statement",
			"debugger_statement",
			"do_statement",
			"export_statement",
			"expression_statement",
			"function_signature",
			"import_alias",
			"import_statement",
			"lexical_declaration",
			"module",
			"return_statement",
			"throw_statement",
			"type_alias_declaration",
			"using_declaration",
			"variable_declaration"
		};
		if(std::ranges::binary_search(Stmts, Name)) Add(Role::TerminatedStmt);
		if(Name == "type_parameters") Add(Role::TypeParamList);
		if(Name == "type_arguments") Add(Role::TypeArgList);
		if(Name == "class_body") Add(Role::MemberBody);
		if(Name == "binary_expression") Add(Role::TypeofCmp);
		if(Name == "arrow_function") Add(Role::ArrowFunction);
		if(Name == "new_expression") Add(Role::Construction);
		if(Name == "as_expression") Add(Role::TypeAssertion);
	}
	static constexpr std::array<std::string_view, 5> Members{
		"abstract_method_signature",
		"field_definition",
		"index_signature",
		"method_signature",
		"public_field_definition"
	};
	if(std::ranges::binary_search(Members, Name)) Add(Role::TerminatedMember);
	if(Name == "jsx_self_closing_element") {
		Add(Role::MarkupOpen);
		Add(Role::SelfClosingTag);
	}
	if(Name == "type_assertion" || Name == "satisfies_expression") Add(Role::TypeAssertion);
	if(Name == "jsx_text") Add(Role::CollapsibleText);
	if(Name == "jsx_element") Add(Role::MarkupElement);
	if(Name == "jsx_opening_element") Add(Role::MarkupOpen);
	if(Name == "jsx_closing_element") Add(Role::MarkupClose);
	if(Name == "jsx_expression") Add(Role::MarkupExpr);
	if(Name == "non_null_expression") Add(Role::NonNullAssertion);
	if(Name == "required_parameter") Add(Role::RequiredParam);
	if(Name == "named_imports") Add(Role::NamedImports);
	if(Name == "export_statement") Add(Role::Export);
	if(Name == "internal_module" || Lang.IsJsTs() && IsNamed && Name == "module") Add(Role::Namespace);
	if(Name == "for_in_statement") Add(Role::Iteration);
	if(Lang.IsJsTs() && (Name == "for_in_statement" || Name == "using_declaration")) Add(Role::AwaitMarked);
	if(Name == "instantiation_expression") Add(Role::Instantiation);
	static constexpr std::array<std::string_view, 5> TypeMembers{
		"call_signature",
		"construct_signature",
		"index_signature",
		"method_signature",
		"property_signature"
	};
	if(std::ranges::binary_search(TypeMembers, Name)) Add(Role::TypeMember);
	// 複数文法で共有する構文の集合
	const bool IsKotlin = Lang == Lang::Kotlin;
	static constexpr std::array<std::string_view, 11> CommaDecls{
		"const_declaration",
		"constant_declaration",
		"declaration",
		"field_declaration",
		"lexical_declaration",
		"local_declaration_statement",
		"local_variable_declaration",
		"property_declaration",
		"short_var_declaration",
		"var_declaration",
		"variable_declaration"
	};
	static constexpr std::array<std::string_view, 4> BracedBlocks{
		"block",
		"compound_statement",
		"control_structure_body",
		"statement_block"
	};
	static constexpr std::array<std::string_view, 17> BodyOwners{
		"declare_statement",
		"do_statement",
		"do_while_statement",
		"else_clause",
		"else_if_clause",
		"enhanced_for_statement",
		"fixed_statement",
		"for_in_statement",
		"for_range_loop",
		"for_statement",
		"foreach_statement",
		"if_expression",
		"if_statement",
		"labeled_statement",
		"lock_statement",
		"using_statement",
		"while_statement"
	};
	static constexpr std::array<std::string_view, 34> BodyDecls{
		"abstract_class_declaration",
		"alias_declaration",
		"class_declaration",
		"class_specifier",
		"declaration",
		"destructuring_declaration",
		"enum_declaration",
		"enum_specifier",
		"function_declaration",
		"function_definition",
		"function_static_declaration",
		"generator_function_declaration",
		"global_declaration",
		"interface_declaration",
		"lexical_declaration",
		"local_declaration_statement",
		"local_function_statement",
		"local_variable_declaration",
		"macro_declaration",
		"namespace_alias_definition",
		"object_declaration",
		"property_declaration",
		"protocol_declaration",
		"record_declaration",
		"static_assert_declaration",
		"struct_specifier",
		"trait_declaration",
		"type_alias",
		"type_alias_declaration",
		"type_definition",
		"typealias_declaration",
		"union_specifier",
		"using_declaration",
		"variable_declaration"
	};
	static constexpr std::array<std::string_view, 11> DefaultParams{
		"assignment_pattern",
		"class_parameter",
		"default_parameter",
		"function_value_parameters",
		"optional_parameter",
		"optional_parameter_declaration",
		"parameter",
		"property_promotion_parameter",
		"required_parameter",
		"simple_parameter",
		"typed_default_parameter"
	};
	static constexpr std::array<std::string_view, 8> TightEquals{
		"attribute",
		"attribute_argument",
		"declare_directive",
		"element_value_pair",
		"keyword_argument",
		"keyword_pattern",
		"setter",
		"value_argument"
	};
	static constexpr std::array<std::string_view, 12> Loops{
		"do_statement",
		"do_while_statement",
		"enhanced_for_statement",
		"for_expression",
		"for_in_statement",
		"for_range_loop",
		"for_statement",
		"foreach_statement",
		"loop_expression",
		"repeat_while_statement",
		"while_expression",
		"while_statement"
	};
	static constexpr std::array<std::string_view, 19> Preprocessors{
		"preproc_call",
		"preproc_def",
		"preproc_define",
		"preproc_elif",
		"preproc_elifdef",
		"preproc_else",
		"preproc_endregion",
		"preproc_error",
		"preproc_function_def",
		"preproc_if",
		"preproc_if_in_attribute_list",
		"preproc_ifdef",
		"preproc_include",
		"preproc_line",
		"preproc_nullable",
		"preproc_pragma",
		"preproc_region",
		"preproc_undef",
		"preproc_warning"
	};
	static constexpr std::array<std::string_view, 6> PreprocBranches{
		"preproc_elif",
		"preproc_elifdef",
		"preproc_else",
		"preproc_if",
		"preproc_if_in_attribute_list",
		"preproc_ifdef"
	};
	static constexpr std::array<std::string_view, 13> PreprocLines{
		"preproc_call",
		"preproc_def",
		"preproc_define",
		"preproc_endregion",
		"preproc_error",
		"preproc_function_def",
		"preproc_include",
		"preproc_line",
		"preproc_nullable",
		"preproc_pragma",
		"preproc_region",
		"preproc_undef",
		"preproc_warning"
	};
	static constexpr std::array<std::string_view, 22> SectionHeaders{
		"access_specifier",
		"case_statement",
		"communication_case",
		"default_case",
		"default_statement",
		"else",
		"elsif",
		"ensure",
		"expression_case",
		"in_clause",
		"labeled_statement",
		"named_label_statement",
		"rescue",
		"statement_label",
		"switch_block_statement_group",
		"switch_case",
		"switch_default",
		"switch_entry",
		"switch_label",
		"switch_section",
		"type_case",
		"when"
	};
	static constexpr std::array<std::string_view, 11> StmtHosts{
		"block",
		"block_body",
		"body_statement",
		"compound_statement",
		"control_structure_body",
		"program",
		"source_file",
		"statement_block",
		"statement_list",
		"statements",
		"translation_unit"
	};
	static constexpr std::array<std::string_view, 5> TrailingCommaHosts{
		"argument_list",
		"literal_value",
		"parameter_list",
		"type_arguments",
		"type_parameter_list"
	};
	if(Lang == Lang::Python) {
		if(Name == "type") Add(Role::TypeSyntax);
		if(Name == "generic_type") Add(Role::TypeApplication);
		if(Name == "call" || Name == "subscript") Add(Role::PostfixReceiverHost);
		if(Name == "assignment") Add(Role::Assignment);
		if(
			Name == "expression_list" || Name == "tuple_expression" || Name == "import_from_statement" || Name == "future_import_statement"
		) Add(Role::BareTuple);
		if(Names::PythonContinuationExpr.HasName(Name)) Add(Role::ContinuationExpr);
	}
	if(Name == "augmented_assignment") Add(Role::Assignment);
	if(Name == "pattern_list") Add(Role::BareTuple);
	if(Name == "type_alias_statement") Add(Role::TypeAlias);
	if(Name == "exec_statement" || Name == "print_statement") Add(Role::CallAmbiguousHead);
	if(Lang == Lang::Python && Name == "block") Add(Role::IndentedBody);
	if(
		Lang == Lang::Python && (Name == "finally_clause" || Name == "else_clause") ||
		(Name == "elif_clause" || Name == "except_clause")
	) Add(Role::Clause);
	if(Name == "static_variable_declaration") {
		Add(Role::DeclInitDeclarator);
		Add(Role::DeclaratorItem);
	}
	if(Lang == Lang::PHP && (Name == "const_element" || Name == "property_element")) Add(Role::DeclaratorItem);
	if(Name == "function_static_declaration") {
		Add(Role::CommaDecl);
		Add(Role::Decl);
	}
	if(Lang == Lang::PHP && Names::PhpSemicolonStmt.HasName(Name)) Add(Role::TerminatedStmt);
	if(Name == "php_tag") Add(Role::CodeOpener);
	if(Name == "text_interpolation") Add(Role::CodeBoundary);
	if(Name == "colon_block") Add(Role::DelimitedBody);
	if(Name == "ERROR" || Lang == Lang::CSS && !Lang.IsScss && Name == "interpolation") Add(Role::Error);
	if(Name == "annotation" || Name == "file_annotation" || Name == "use_site_target") Add(Role::AnnotationParts);
	if(Name == "assignment_expression") Add(Role::Assignment);
	if(Name == "await_expression") Add(Role::Await);
	if(Lang == Lang::Cpp && Name == "type_identifier" || Name == "placeholder_type_specifier") Add(Role::DeducedType);
	if(std::find(DefaultParams.begin(), DefaultParams.end(), Name) != DefaultParams.end()) {
		Add(Role::DefaultParam);
		Add(Role::EqualsSpaced);
	}
	if(Name == "public_field_definition") Add(Role::EqualsSpaced);
	if(std::find(TightEquals.begin(), TightEquals.end(), Name) != TightEquals.end()) Add(Role::EqualsTight);
	if(std::ranges::binary_search(BracedBlocks, Name)) Add(Role::Block);
	// CSS / SCSS の `block` は処理本体でなく宣言の並び
	if(Lang != Lang::CSS && Names::ProcessBody.HasName(Name)) Add(Role::ProcessBody);
	if(std::ranges::binary_search(BodyOwners, Name)) Add(Role::BodyOwner);
	if(Name == "control_structure_body") Add(Role::BodyWrapper);
	// 枝の値を結果にする本体・枝・ラムダ・`try` 式と値を持たない文は，其れらを式とする文法の物だけ
	if(IsKotlin && Name == "catch_block" || Name == "control_structure_body") Add(Role::BranchBody);
	if(Name == "when_entry") Add(Role::CaseArm);
	if(IsKotlin && Name == "lambda_literal") Add(Role::LastValLambda);
	if(IsKotlin && (Name == "assignment" || Name == "for_statement" || Name == "while_statement")) Add(Role::StmtOnly);
	if(IsKotlin && Name == "try_expression") Add(Role::ValTry);
	if(std::ranges::binary_search(BodyDecls, Name)) Add(Role::Decl);
	if(std::ranges::binary_search(CommaDecls, Name)) {
		Add(Role::CommaDecl);
		Add(Role::Decl);
	}
	if(Name == "do_statement" || Name == "do_while_statement") Add(Role::DoLoop);
	if(Name == "else_clause") Add(Role::ElseClause);
	if(Name == "else_if_clause") Add(Role::ElseIfClause);
	if(Name == "expression_statement") Add(Role::ExprStmt);
	if(Name == "if_expression" || Name == "if_statement") Add(Role::If);
	// スタイルシートの本体の前に置くメタデータ
	if(Name == "front_matter") Add(Role::OuterText);
	// 地の文は PHP の文法の物だけ（HTML の本文と区別する）
	if(Lang == Lang::PHP && Name == "text" || Name == "text_interpolation") Add(Role::InlineText);
	if(Name == "annotation" || Name == "label" || Name == "statement_label") Add(Role::Label);
	if(Name == "labeled_statement" || Name == "named_label_statement") Add(Role::Labeled);
	if(std::ranges::binary_search(Loops, Name)) Add(Role::Loop);
	if(Lang == Lang::CSS && Name == "tag_name" || Name == "property_name") Add(Role::NameParts);
	if(Name == "prefix_expression") Add(Role::PrefixOperation);
	if(std::ranges::binary_search(Preprocessors, Name)) Add(Role::Preproc);
	if(std::ranges::binary_search(PreprocBranches, Name)) Add(Role::PreprocBranch);
	if(std::ranges::binary_search(PreprocLines, Name)) Add(Role::PreprocLine);
	if(Name == "token_tree_pattern" || Name == "token_tree") Add(Role::PreservedTokenSeq);
	if(Name == "ignored_directive") Add(Role::OpaqueTokenSeq);
	if(std::ranges::binary_search(SectionHeaders, Name)) {
		Add(Role::SectionHeader);
		Add(Role::ClauseHeading);
	}
	if(std::ranges::binary_search(StmtHosts, Name)) Add(Role::StmtHost);
	// Kotlin の `if` は本体と `else` の間，`when` の節は末尾に，改行へ替えれる区切を取る
	if(
		(Lang == Lang::Kotlin || Lang == Lang::Swift) && Has(Role::StmtHost) ||
		IsKotlin && (Name == "if_expression" || Name == "when_entry")
	) Add(Role::OptionalSemicolonHost);
	if(Name == "statements") Add(Role::StmtSeq);
	if(Lang == Lang::Go && std::ranges::binary_search(TrailingCommaHosts, Name)) Add(Role::TrailingCommaHost);
	if(Name == "if_expression" || Name == "when_expression") Add(Role::ValBranching);
	if(Lang == Lang::HTML) {
		if(Name == "document") Add(Role::MarkupContainer);
		if(Name == "text") Add(Role::MarkupText);
	}
	if(Name == "element" || Name == "script_element" || Name == "style_element") Add(Role::MarkupContainer);
	if(Name == "entity" || Name == "raw_text") Add(Role::MarkupText);
	if(Name == "start_tag") Add(Role::MarkupOpen);
	if(Name == "end_tag") Add(Role::MarkupClose);
	// 属性の間と閉じの前を折返の候補にする開始タグ（行分割仕様 1.1 の JSX / HTML の属性）
	if(Name == "start_tag" || Name == "self_closing_tag") Add(Role::ExprTag);
	// 末尾の値と語で囲む本体の役割
	if(Name == "while_modifier" || Name == "until_modifier") Add(Role::PostfixLoop);
	if(Lang == Lang::Ruby) {
		if(IsNamed && (Name == "for" || Name == "while" || Has(Role::PostfixLoop))) {
			Add(Role::Loop);
			Add(Role::BreakTarget);
		}
		if(IsNamed && Name == "break") Add(Role::LoopExitStmt);
		Roles.reset(static_cast<size_t>(Role::SectionHeader));
		if(Name == "method") {
			Add(Role::OrdinaryFunctionDef);
			Add(Role::TailValFunction);
		}
		if(IsNamed && Name == "case") {
			Add(Role::ArmSwitch);
			Add(Role::DirectSwitchArms);
		}
		if(IsNamed && (Name == "else" || Name == "when")) Add(Role::CaseExprArm);
		if(
			static constexpr std::string_view Vals[] = {
				"array",
				"assignment",
				"binary",
				"call",
				"case",
				"case_match",
				"class_variable",
				"complex",
				"conditional",
				"constant",
				"element_reference",
				"false",
				"float",
				"for",
				"global_variable",
				"hash",
				"heredoc_beginning",
				"identifier",
				"if",
				"if_modifier",
				"instance_variable",
				"integer",
				"lambda",
				"nil",
				"operator_assignment",
				"parenthesized_statements",
				"range",
				"rational",
				"regex",
				"rescue_modifier",
				"scope_resolution",
				"self",
				"simple_symbol",
				"string",
				"string_array",
				"super",
				"symbol_array",
				"true",
				"unary",
				"unless",
				"unless_modifier",
				"until",
				"until_modifier",
				"while",
				"while_modifier",
				"yield"
			};
			std::ranges::find(Vals, Name) != std::end(Vals)
		) Add(Role::ReturnVal);
		if(IsNamed && (Name == "match_pattern" || Has(Role::ValJump) && !Has(Role::ReturnVal))) Add(Role::ValuelessExpr);
		static constexpr std::string_view Blocks[] = {
			"begin",
			"block",
			"case",
			"case_match",
			"class",
			"do_block",
			"for",
			"if",
			"lambda",
			"method",
			"module",
			"singleton_class",
			"singleton_method",
			"unless",
			"until",
			"while"
		};
		static constexpr std::string_view Sections[] = {"do", "else", "elsif", "ensure", "in_clause", "rescue", "then", "when"};
		if(std::ranges::find(Blocks, Name) != std::end(Blocks)) Add(Role::KeywordBlock);
		if(std::ranges::find(Sections, Name) != std::end(Sections)) Add(Role::KeywordSection);
		if(Name == "do") Add(Role::TransparentSection);
		if(Name == "class" || Name == "module" || Name == "method") Add(Role::ExpandedBody);
		if(Name == "if" || Name == "when") Add(Role::CondSection);
		if(Name == "do" || Name == "interpolation") Add(Role::StmtSeq);
	}
	if(IsNamed && Name == "until") {
		Add(Role::Loop);
		Add(Role::BreakTarget);
	}
	if(IsNamed && Name == "next") Add(Role::LoopExitStmt);
	if(Name == "singleton_method") {
		Add(Role::OrdinaryFunctionDef);
		Add(Role::TailValFunction);
	}
	if(IsNamed && Name == "case_match") {
		Add(Role::ArmSwitch);
		Add(Role::DirectSwitchArms);
	}
	if(IsNamed && Name == "in_clause") Add(Role::CaseExprArm);
	if(Name == "then") Add(Role::TransparentSection);
	if(Name == "begin" || Name == "do_block" || Name == "singleton_method" || Name == "singleton_class") Add(Role::ExpandedBody);
	if(Name == "unless" || Name == "elsif" || Name == "in_clause") Add(Role::CondSection);
	if(Name == "rescue") {
		Add(Role::CatchClause);
		Add(Role::ExceptionSection);
	}
	if(Name == "ensure") {
		Add(Role::FinalSection);
		Add(Role::FinallyClause);
	}
	if(Name == "body_statement" || Name == "block_body" || Name == "then") Add(Role::StmtSeq);
	if(!IsNamed && Name == "next") Add(Role::ContinueKeyword);
	if(Name == "case_match") Add(Role::PatternBranch);
	// 型の本体の分類と，カンマで区切るメンバー又は本体を持たないアクセサーの要素列の分類を分ける
	// PHP のトレイトの使用の本体は調整の文を並べる（Rust の同名のノードは名前の並び）
	if(Names::TypeMemberBody.HasName(Name) || Lang == Lang::PHP && Name == "use_list") Add(Role::TypeMemberBody);
	if(Has(Role::TypeMemberBody)) {
		if(Name == "accessor_list" || Name == "protocol_property_requirements" || Names::GetElementBodies(Lang).HasName(Name)) {
			Add(Role::ObjectLike);
		} else Add(Role::IndentContainer);
	}
	// 文・メンバー・最上位を並べる共通の文法分類から宣言のコンテナーを確定する
	if(
		Has(Role::DocHostSeq) || Has(Role::IndentContainer) || Has(Role::StmtFlowContainer) || Has(Role::CaseClause) ||
		Has(Role::Transparent)
	) Add(Role::DeclSeq);
	if(Lang.IsCFamily()) {
		if(Has(Role::Identifier) || Has(Role::QualifiedIdentifier) || Has(Role::GenericFunction) || Has(Role::PrimitiveType)) {
			Add(Role::DeclaratorCallee);
		}
		if(Has(Role::ArgSeq) || Has(Role::GroupingParen)) Add(Role::DeclaratorContainer);
		if(Has(Role::AddressOperation) || Has(Role::SubscriptExprNode)) Add(Role::DeclaratorFirstChild);
		if(Has(Role::BinaryOperation)) Add(Role::DeclaratorBinary);
		if(
			Has(Role::ExprStmtLiteral) || Has(Role::FieldExpr) || Has(Role::NumLiteral) || Has(Role::TernaryExpr) ||
			Has(Role::UnaryOperation) && !Has(Role::AddressOperation)
		) Add(Role::DeclaratorInvalid);
	}
	// 役割の返戻
	return Roles;
}

#endif
