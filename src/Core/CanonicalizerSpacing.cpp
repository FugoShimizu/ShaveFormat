#include "Canonicalizer.hpp"
#include "FormatIR.hpp"
#include "NodeId.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include "../Util/CharClass.hpp"
#include "../Util/FormatLimitExceeded.hpp"
#include <algorithm>
#include <bit>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory_resource>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Core {
	/**
	 * 構文の要素かの判定関数（整形仕様 5.3，トークン間空白仕様 4.1）
	 * 綴りが文法で１つに決まる葉（記号・予約語・区切）を除くノードを要素とする
	 * 綴りの固定した葉は，`GrammarProfile` が文法の定義から導く綴りの固定した名前付の葉 (`Role::FixedSpellingLeaf`) と，記号名が其の儘綴りに為る記号 (`Role::GrammarToken`) の内で綴りが記号名に一致する葉とする
	 * 綴りの照合では，文法が同じ記号と読む綴りの違い（予約語の ASCII の大小，ディレクティブの `#` の後の空白）を同じ綴りとする
	 * 葉の綴りの長さ B に対し O(B)
	 * @param Syntax 構文モデル
	 * @param Id ノード（無ければ偽）
	 * @return 名前・値・型・式・宣言等の要素なら `true`
	 */
	bool Canonicalizer::IsSyntaxElement(const SyntaxModel &Syntax, const NodeId Id) {
		// ノードの無い事の返戻
		if(Id >= Syntax.GetNodeCount()) return false;
		const SyntaxNode &Node = Syntax.GetNode(Id);
		// 子を持つノードと，綴りの固定した名前付の葉の返戻
		if(!Node.Children.empty() || Syntax.Is(Id, Role::FixedSpellingLeaf)) return !Node.Children.empty();
		// 記号名が綴りに為る記号でない葉の返戻
		if(!Syntax.Is(Id, Role::GrammarToken)) return true;
		const SyntaxRules &Rules = Syntax.GetRules();
		// 綴りが文法の記号の綴りに一致する葉の返戻
		if(Rules.GetTokenDef(Node.Lexeme)) return false;
		// 同じ記号と読む綴りの違いの無い文法の返戻
		if(!Rules.AreKeywordsCaseInsensitive && !Rules.SpaceableDirectiveMark) return true;
		// ディレクティブの `#` の後の空白を詰め，予約語の大小を揃えた綴り
		std::string Spelling;
		Spelling.reserve(Node.Lexeme.size());
		for(size_t Pos = 0; Pos < Node.Lexeme.size(); ++Pos) {
			const unsigned char Char = static_cast<unsigned char>(Node.Lexeme[Pos]);
			if(
				Rules.SpaceableDirectiveMark && Pos && static_cast<unsigned char>(Node.Lexeme.front()) == Rules.SpaceableDirectiveMark &&
				Spelling.size() == 1 && std::isblank(Char)
			) continue;
			Spelling.push_back(Rules.AreKeywordsCaseInsensitive ? static_cast<char>(std::tolower(Char)) : static_cast<char>(Char));
		}
		// 揃えた綴りが文法の記号の綴りに一致しない葉の返戻
		return !Rules.GetTokenDef(Spelling);
	}

	/**
	 * 最初の要素の子の取得関数（トークン間空白仕様 4.1）
	 * 要素の前の子の数 C に対し O(C)
	 * @param Syntax 構文モデル
	 * @param Id ノード
	 * @return 綴りの固定した葉を除く最初の子（無ければ無）
	 */
	NodeId Canonicalizer::GetFirstElement(const SyntaxModel &Syntax, const NodeId Id) {
		// 最初の要素の子の探索
		for(uint32_t Idx = 0; Idx < Syntax.GetChildCount(Id); ++Idx) {
			// 要素の子の返戻
			if(const NodeId Child = Syntax.GetChild(Id, Idx); IsSyntaxElement(Syntax, Child)) return Child;
		}
		// 要素の子の無い事の返戻
		return NoNode;
	}

	/**
	 * 子の番号の前の保持する境界の取得関数（整形仕様 5.4，5.6）
	 * 記録された境界の数 B に対し O(log(B + 1))
	 * @param Syntax 構文モデル
	 * @param Parent 親
	 * @param Idx 境界の後の子の番号（０は最初の子の前，子の数は最後の子の後）
	 * @return 投影が原文の間隙を保つと記録した境界（無ければ `nullptr`）
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	const SemanticBoundary *Canonicalizer::GetPreservedAt(const SyntaxModel &Syntax, const NodeId Parent, const uint32_t Idx) {
		// 子の番号の前の保持する境界の取得
		const SemanticBoundary *const Boundary = Syntax.GetNode(Parent).Facts.GetBoundaryBefore(Idx);
		// 保持する境界の返戻
		return Boundary && Boundary->Kind == BoundaryKind::Preserved ? Boundary : nullptr;
	}

	/**
	 * トークンの綴りの定義の取得関数
	 * 初回はトークン長 B に対し O(B)，以後 O(1)
	 * @param State トークンの定義を共有する構築状態
	 * @param Id トークン端を持つノード
	 * @return 綴全体の定義（テキストが無いか未知の綴りでは `nullptr`）
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	const KindDef *Canonicalizer::GetSpacingTokenOf(Builder &State, const NodeId Id) {
		// トークンの綴りの定義の取得
		NodeCtx &Ctx = State.Contexts[Id];
		if(!Ctx.HasSpacingTokenLookup) {
			Ctx.HasSpacingTokenLookup = true;
			if(const SyntaxNode &Node = State.Syntax.GetNode(Id); !Node.Lexeme.empty()) {
				if(Node.Facts.GetExtra().DelimiterDef) Ctx.SpacingToken = Node.Facts.GetExtra().DelimiterDef;
				else if(!Ctx.IsSpacingTokenKnown) Ctx.SpacingToken = State.Syntax.GetRules().GetTokenDef(Node.Lexeme);
			}
			Ctx.IsSpacingTokenKnown = true;
		}
		// １度照会したトークンの定義の返戻
		return Ctx.SpacingToken;
	}

	/**
	 * 役割毎の空白規則の固定インデックスの取得関数
	 * 同じ順位の相反する実装は `switch` の重複した `case` として翻訳時に検出する
	 * 固定の登録数 R に対し初回 O(R)，以後 O(1)
	 * @return 境界の照会元と役割で引く変更不能なインデックス
	 */
	const Canonicalizer::SpacingRoleIdx &Canonicalizer::GetSpacingRoles() {
		// 役割毎の空白規則の固定インデックスの取得
		static_assert(static_cast<size_t>(SpacingRule::Count) < 65); // 候補を６４ビットのマスクへ格納する
		// 空白規則の固定の役割インデックスの構築
		static constexpr SpacingRoleIdx Idx = [] -> SpacingRoleIdx {
			// 空の役割インデックスの準備
			SpacingRoleIdx Result {};
			// 照会元と役割に対応する規則の登録
			const auto Register =
			[&Result](const SpacingRule Rule, const SpacingSite Site, const std::initializer_list<Role> Roles) -> void {
				// 指定した役割への規則の登録
				for(const Role Wanted : Roles) {
					Result[static_cast<size_t>(Wanted)].Masks[static_cast<size_t>(Site)] |= uint64_t{ 1 } << static_cast<size_t>(Rule);
				}
				// 終了
				return;
			};
			Register(SpacingRule::AttachedPostfix, SpacingSite::Parent, { Role::AdjacencySensitiveInfix });
			Register(SpacingRule::TokenFusion, SpacingSite::Parent, { Role::Interpolation, Role::RangeLike });
			Register(SpacingRule::TokenFusion, SpacingSite::Following, { Role::AngleBracketList });
			Register(SpacingRule::TokenFusion, SpacingSite::FollowingToken, { Role::DotToken });
			Register(SpacingRule::Deconstruction, SpacingSite::Parent, { Role::DeconstructionType });
			Register(SpacingRule::Deconstruction, SpacingSite::Cur, { Role::DeconstructionType });
			Register(SpacingRule::AwaitOperand, SpacingSite::Cur, { Role::AwaitCallHead });
			Register(SpacingRule::CodeBoundary, SpacingSite::Cur, { Role::CodeBoundary });
			Register(SpacingRule::CodeBoundary, SpacingSite::Following, { Role::CodeBoundary });
			Register(SpacingRule::AlternateColon, SpacingSite::Following, { Role::AlternateBodyLayout });
			Register(
				SpacingRule::IndivisibleType,
				SpacingSite::Parent,
				{
					Role::AnnotationUnionOperator,
					Role::AttachedHashSplat,
					Role::AttachedNamespaceImport,
					Role::MarkupSyntax,
					Role::TypeAlias,
					Role::TypeCombination
				}
			);
			Register(
				SpacingRule::IndivisibleType,
				SpacingSite::Cur,
				{ Role::AttachedLowUnaryWord, Role::AttachedRefModifier, Role::Error }
			);
			Register(SpacingRule::IndivisibleType, SpacingSite::Following, { Role::Error });
			Register(SpacingRule::SelectorOperands, SpacingSite::Parent, { Role::CombinatorSelector });
			Register(SpacingRule::RenderedContent, SpacingSite::Parent, { Role::RenderedChildren });
			Register(SpacingRule::WordArrayElements, SpacingSite::Parent, { Role::WordArray });
			Register(SpacingRule::EmptyStmt, SpacingSite::FollowingEdge, { Role::StmtTerminatorLead });
			Register(SpacingRule::CaptureElements, SpacingSite::Parent, { Role::CaptureList });
			Register(SpacingRule::ControlBody, SpacingSite::Parent, { Role::LabeledPrefix });
			Register(SpacingRule::ControlBody, SpacingSite::Cur, { Role::Label });
			Register(SpacingRule::ControlBody, SpacingSite::Following, { Role::SpacedControlBody });
			Register(SpacingRule::GeneratorName, SpacingSite::Parent, { Role::GeneratorStarHost });
			Register(
				SpacingRule::IndivisibleSyntax,
				SpacingSite::Parent,
				{
					Role::AttachedColonPrefix,
					Role::AttachedKeywordBrackets,
					Role::AttachedMagnitudeSuffix,
					Role::AttachedNegationTest,
					Role::AttachedNumericUnit,
					Role::AttachedQualifier,
					Role::AttachedRangeOrUnary,
					Role::AttachedSelector,
					Role::BaseRef,
					Role::Indexer,
					Role::InferredArrayConstruction,
					Role::JumpExpr,
					Role::MethodDef,
					Role::NewParenCall,
					Role::PackExpansion,
					Role::PrefixSignHost,
					Role::RangeAssignment,
					Role::SelfRef,
					Role::SizeofExpr,
					Role::SpreadParam,
					Role::VariadicTypeParam
				}
			);
			Register(
				SpacingRule::IndivisibleSyntax,
				SpacingSite::Cur,
				{ Role::AttachedLabel, Role::AttachedPercent, Role::ExclamationMark, Role::PostfixAssertionMark }
			);
			Register(SpacingRule::IndivisibleSyntax, SpacingSite::Following, { Role::ExclamationMark, Role::PostfixAssertionMark });
			Register(SpacingRule::AttributesAndTypes, SpacingSite::Parent, { Role::SpacedAttributeTag });
			Register(SpacingRule::AttributesAndTypes, SpacingSite::FollowingEdge, { Role::OpeningParenLead });
			Register(SpacingRule::CastBoundary, SpacingSite::Parent, { Role::CastLikeExpr });
			Register(
				SpacingRule::LiteralInterior,
				SpacingSite::Parent,
				{
					Role::AttributeDecl,
					Role::AttributeSelector,
					Role::BlockArg,
					Role::ClassSelector,
					Role::IdSelector,
					Role::InterpolatedLiteral,
					Role::Interpolation,
					Role::InterpolationAlignment,
					Role::TemplateInterpolation,
					Role::TypedLambda,
					Role::WordArray
				}
			);
			Register(SpacingRule::WordInfixOperator, SpacingSite::Parent, { Role::ExprOperandPattern, Role::NamedInfix });
			Register(SpacingRule::CompositeBrace, SpacingSite::Parent, { Role::BraceAttach });
			Register(SpacingRule::MacroRuleBody, SpacingSite::Parent, { Role::MacroRuleDef });
			Register(
				SpacingRule::ElementAttachment,
				SpacingSite::Parent,
				{ Role::CallExpr, Role::LeadingTypeArgs, Role::MacroLike, Role::PostfixExpr, Role::PrefixUnary }
			);
			Register(SpacingRule::ElementAttachment, SpacingSite::Cur, { Role::OptionalChain });
			Register(
				SpacingRule::ElementAttachment,
				SpacingSite::Following,
				{
					Role::AttachBracket,
					Role::AttachColonOrDot,
					Role::AttachedColonPrefix,
					Role::CallSuffix,
					Role::ExclamationMark,
					Role::NormColon,
					Role::OptionalMarker,
					Role::SpaceSkip
				}
			);
			Register(SpacingRule::ElementAttachment, SpacingSite::FollowingEdge, { Role::CommaLead });
			Register(SpacingRule::AnnotationArgs, SpacingSite::Parent, { Role::AnnotationConstructor });
			Register(SpacingRule::LambdaParams, SpacingSite::Parent, { Role::TypedLambda });
			Register(SpacingRule::ListCall, SpacingSite::Following, { Role::AttachParen });
			Register(SpacingRule::GenericArgs, SpacingSite::Following, { Role::AngleBracketList });
			Register(SpacingRule::ListOpen, SpacingSite::FollowingEdge, { Role::OpeningParenLead, Role::OpeningSquareLead });
			Register(SpacingRule::ExceptionStar, SpacingSite::Parent, { Role::ExceptionClause });
			Register(SpacingRule::PostfixPtr, SpacingSite::Parent, { Role::PostfixPtrType });
			Register(SpacingRule::PtrDeclarator, SpacingSite::Parent, { Role::PtrDecl });
			Register(SpacingRule::PrefixOperator, SpacingSite::Parent, { Role::UnaryPreOrUpdate });
			Register(SpacingRule::PostfixOperator, SpacingSite::Parent, { Role::PostfixOrUpdateExpr });
			Register(SpacingRule::ConditionalColon, SpacingSite::Parent, { Role::ColonPairHost });
			Register(SpacingRule::OptionalAndRange, SpacingSite::Parent, { Role::OptionalMarker, Role::RangeLike });
			Register(SpacingRule::OptionalAndRange, SpacingSite::CurToken, { Role::OptionalAccessToken, Role::QuestionToken });
			Register(
				SpacingRule::OptionalAndRange,
				SpacingSite::FollowingToken,
				{ Role::CoalescingToken, Role::OptionalAccessToken, Role::QuestionToken }
			);
			Register(
				SpacingRule::BinaryOperands,
				SpacingSite::Parent,
				{ Role::CapturedPattern, Role::FoldExpr, Role::HardLineDirective, Role::InfixOperator }
			);
			Register(SpacingRule::TagInterior, SpacingSite::Parent, { Role::TagSyntax });
			Register(SpacingRule::TightAssignment, SpacingSite::Parent, { Role::EqualsTight, Role::MacroLike });
			Register(SpacingRule::DestructorName, SpacingSite::Parent, { Role::DestructorDecl });
			Register(SpacingRule::SpacedAssignment, SpacingSite::CurToken, { Role::AssignmentToken });
			Register(SpacingRule::SpacedAssignment, SpacingSite::FollowingToken, { Role::AssignmentToken });
			Register(
				SpacingRule::AttachedSeparator,
				SpacingSite::Parent,
				{
					Role::AngleBracketHost,
					Role::AngleBracketList,
					Role::BracketedType,
					Role::ChannelType,
					Role::Compact,
					Role::KeyPath,
					Role::Param,
					Role::RefAssignment
				}
			);
			Register(
				SpacingRule::AttachedSeparator,
				SpacingSite::CurToken,
				{
					Role::AmpersandToken,
					Role::AssignmentToken,
					Role::AtToken,
					Role::AttributeOpenToken,
					Role::BackslashToken,
					Role::ClosingSquareToken,
					Role::DoubleColonToken,
					Role::HashToken,
					Role::LessThanToken,
					Role::MarkupDeclOpenToken,
					Role::OpeningBracketToken,
					Role::OpeningParenToken
				}
			);
			Register(
				SpacingRule::AttachedSeparator,
				SpacingSite::FollowingToken,
				{
					Role::AssignmentToken,
					Role::ClosingParenToken,
					Role::ClosingSquareToken,
					Role::CommaToken,
					Role::DoubleColonToken,
					Role::GreaterThanToken,
					Role::SpreadToken,
					Role::StmtTerminatorToken
				}
			);
			Register(SpacingRule::AfterSeparator, SpacingSite::CurToken, { Role::ColonToken, Role::CommaToken, Role::StmtTerminatorToken });
			Register(SpacingRule::BraceInterior, SpacingSite::CurToken, { Role::OpeningBraceToken });
			Register(SpacingRule::BraceInterior, SpacingSite::FollowingToken, { Role::ClosingBraceToken });
			Register(SpacingRule::PipeDelimiter, SpacingSite::Parent, { Role::AttachedSelectorNamespace, Role::PipeParamList });
			Register(SpacingRule::BeforeColon, SpacingSite::FollowingToken, { Role::ColonToken });
			Register(SpacingRule::KeywordAndInt, SpacingSite::Cur, { Role::NamedKeyword });
			Register(SpacingRule::KeywordAndInt, SpacingSite::FollowingToken, { Role::DotToken });
			Register(SpacingRule::MemberAccess, SpacingSite::Parent, { Role::AttachedArrowLambda, Role::Member });
			Register(SpacingRule::MemberAccess, SpacingSite::Cur, { Role::OptionalChain });
			Register(SpacingRule::MemberAccess, SpacingSite::Following, { Role::OptionalChain });
			Register(
				SpacingRule::MemberAccess,
				SpacingSite::CurToken,
				{ Role::DotToken, Role::OptionalAccessToken, Role::SafeAccessToken }
			);
			Register(
				SpacingRule::MemberAccess,
				SpacingSite::FollowingToken,
				{ Role::DotToken, Role::OptionalAccessToken, Role::SafeAccessToken }
			);
			Register(
				SpacingRule::ArrowOperator,
				SpacingSite::CurToken,
				{ Role::FatArrowToken, Role::OptionalArrowToken, Role::RightArrowToken }
			);
			Register(
				SpacingRule::ArrowOperator,
				SpacingSite::FollowingToken,
				{ Role::FatArrowToken, Role::OptionalArrowToken, Role::RightArrowToken }
			);
			Register(SpacingRule::TypeBody, SpacingSite::Parent, { Role::BraceNoSpace });
			Register(SpacingRule::BodyBrace, SpacingSite::FollowingToken, { Role::OpeningBraceToken });
			Register(SpacingRule::ValCall, SpacingSite::FollowingToken, { Role::OpeningBracketToken, Role::OpeningParenToken });
			Register(SpacingRule::TypeQuery, SpacingSite::Parent, { Role::AttachedTypeQuery });
			Register(SpacingRule::TypeQuery, SpacingSite::Cur, { Role::AttachedTypeQuery });
			Register(SpacingRule::DeclParen, SpacingSite::Parent, { Role::GroupedDecl, Role::GroupedImport });
			Register(SpacingRule::KeywordParen, SpacingSite::FollowingEdge, { Role::OpeningParenLead, Role::OpeningSquareLead });
			// 固定の役割インデックスの返戻
			return Result;
		}();
		// 共有する固定インデックスの返戻
		return Idx;
	}

	/**
	 * 子の前の境界が原文で密着して居たかの判定関数（整形仕様 5.2，投影が記録した構文事実を読む）
	 * 記録された境界の数 B に対し O(log(B + 1))
	 * @param Syntax 構文モデル
	 * @param Parent 親
	 * @param Idx 境界の後に続く子の番号
	 * @return 密着と記録した境界なら `true`
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	bool Canonicalizer::IsGluedBefore(const SyntaxModel &Syntax, const NodeId Parent, const uint32_t Idx) {
		// 子の前の境界が原文で密着して居たかの判定
		const SemanticBoundary *const Boundary = Syntax.GetNode(Parent).Facts.GetBoundaryBefore(Idx);
		// 密着の記録の返戻
		return Boundary && (Boundary->Kind == BoundaryKind::Glued || Boundary->Kind == BoundaryKind::TokenGlued);
	}

	/**
	 * 原文の隣接で読みが決まる中置式の演算子かの判定関数（整形仕様 2.1，トークン間空白仕様 1.2）
	 * 左へ密着すると後置へ読める記号と，前だけを空白で区切ると中置と確定しない記号を，投影が記録した隣接から判定する
	 * 両側を空白で区切らないと中置と確定しない記号（CSS Values の数式と Sass の計算の `+`，`-`）は，其の規則が及ぶ位置で片側の密着も保つ
	 * 記録された境界の数 B，深さ D，実引数の条件を判定する呼出の実引数のノードの数 N に対し O(log(B + 1) + D + N)
	 * @param Syntax 構文モデル
	 * @param Parent 原文の隣接で読みが変わる中置式
	 * @param Operator 判定する子
	 * @param First 判定する子の最初の字
	 * @return 原文の隣接を保つ演算子なら `true`
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	bool Canonicalizer::IsAdjacencyBoundOperator(
		const SyntaxModel &Syntax,
		const NodeId Parent,
		const NodeId Operator,
		const unsigned char First
	) {
		const SyntaxRules &Rules = Syntax.GetRules();
		const uint32_t Idx = Syntax.GetNode(Operator).Idx;
		const bool IsLeadGlued = IsGluedBefore(Syntax, Parent, Idx), IsTrailGlued = IsGluedBefore(Syntax, Parent, Idx + 1);
		// 後置へ読める密着か，前だけの空白の区切か，両側の空白を要する記号の片側の密着かの返戻
		return Rules.AttachedOperatorPrefixChars.find(First) != std::string_view::npos && IsLeadGlued ||
		!IsLeadGlued && Rules.PrefixFormInfixChars.find(First) != std::string_view::npos && IsTrailGlued ||
		(IsLeadGlued || IsTrailGlued) && Rules.SpacedInfixChars.find(First) != std::string_view::npos &&
		Syntax.IsInSpacedInfixScope(Parent);
	}

	/**
	 * 子の前の保持する境界の取得関数（整形仕様 5.4）
	 * 親に記録された境界の数 B に対し O(log(B + 1))
	 * @param Syntax 構文モデル
	 * @param Child 子
	 * @return 投影が原文の間隙を保つと記録した境界（無ければ `nullptr`）
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	const SemanticBoundary *Canonicalizer::GetPreservedBefore(const SyntaxModel &Syntax, const NodeId Child) {
		// 親の中の子の前の保持する境界の返戻
		return GetPreservedAt(Syntax, Syntax.GetParentOf(Child), Syntax.GetNode(Child).Idx);
	}

	/**
	 * 部分木の端のトークンの定義の取得関数
	 * トークンの初回照会の長さ B に対し O(B)，以後 O(1)
	 * @param State トークンと端の字の照会を共有する構築状態
	 * @param Edge 部分木の端のトークン
	 * @param KnownToken 端のトークン全体の照会済の定義（未照会又は未知なら `nullptr`）
	 * @return トークン全体を優先した端の定義（端が無いか未知の字では `nullptr`）
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	const KindDef *Canonicalizer::GetSpacingEdgeOf(Builder &State, const LexicalEdge Edge, const KindDef *const KnownToken) {
		// 部分木の端のトークンの定義の取得
		// 端が無い場合の定義無の返戻
		if(Edge.Leaf == NoNode) return nullptr;
		// 同じ境界で照会済のトークン全体の役割の返戻
		if(KnownToken) return KnownToken;
		// 端の葉を今回初めて照会する場合のトークン全体の役割の返戻
		if(const KindDef *const Token = GetSpacingTokenOf(State, Edge.Leaf)) return Token;
		// 文法で共有する端の字の定義の返戻
		return State.Syntax.GetRules().SingleByteTokens[Edge.Char];
	}

	/**
	 * 所有範囲の前後のトークンの字の取得関数
	 * 兄弟のトークンは構築走査で対応付け，祖先から継ぐ字だけを必要時に１度確定する
	 * 初めて確定する祖先数 D に対し O(D)，確定済の範囲は O(1)
	 * @param State 所有範囲の境界を共有する構築状態
	 * @param Id ノード
	 * @param IsBefore 範囲の前の字を得るか
	 * @return 範囲の前又は後の字（無ければ零）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	unsigned char Canonicalizer::GetAdjacentChar(Builder &State, const NodeId Id, const bool IsBefore) {
		// 所有範囲の前後のトークンの字の取得
		std::vector<NodeId> Pending;
		unsigned char Char = '\0';
		for(NodeId Owner = Id; Owner != NoNode; Owner = State.Syntax.GetParentOf(Owner)) {
			if(const NodeCtx &Ctx = State.Contexts[Owner]; IsBefore ? Ctx.HasPreceding : Ctx.HasFollowing) {
				Char = IsBefore ? Ctx.Preceding : Ctx.Following;
				break;
			}
			Pending.push_back(Owner);
		}
		for(const NodeId Owner : Pending) {
			NodeCtx &Ctx = State.Contexts[Owner];
			if(IsBefore) {
				Ctx.Preceding = Char;
				Ctx.HasPreceding = true;
			} else {
				Ctx.Following = Char;
				Ctx.HasFollowing = true;
			}
		}
		// 所有範囲の前後の字の返戻
		return Char;
	}

	/**
	 * １つの定義が選ぶ空白規則の取得関数
	 * 初回は定義の役割数 R に対し O(R)，以後は期待値 O(1)
	 * @param State 定義毎の候補を共有する構築状態
	 * @param Kind 共通の種別（定義が無い場合は `nullptr`）
	 * @return 照会元毎の規則の順位の集合
	 * @throws std::bad_alloc 定義の控えのメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 */
	const Canonicalizer::SpacingCandidates &Canonicalizer::GetSpacingRulesOf(Builder &State, const KindDef *const Kind) {
		// 定義が無い場合の空の候補
		static constexpr SpacingCandidates Empty {};
		// 空の候補の返戻
		if(!Kind) return Empty;
		const std::pair<std::pmr::unordered_map<const KindDef *, SpacingCandidates>::iterator, bool> Entry =
		State.SpacingKinds.try_emplace(Kind);
		if(Entry.second) {
			if(State.SpacingPairs.empty()) State.SpacingPairs.emplace_back();
			Entry.first->second.PairIndex = State.SpacingPairs.size();
			State.SpacingPairs.emplace_back();
			const SpacingRoleIdx &Idx = GetSpacingRoles();
			for(const Role Wanted : Kind->RoleList) for(size_t SiteIdx = 0; SiteIdx < static_cast<size_t>(SpacingSite::Count); ++SiteIdx) {
				Entry.first->second.Masks[SiteIdx] |= Idx[static_cast<size_t>(Wanted)].Masks[SiteIdx];
			}
		}
		// 定義の該当する候補の返戻
		return Entry.first->second;
	}

	/**
	 * ノードに対応付けた変更不能な空白候補を取得する関数
	 * 対応付の後は定義表への再照会を省く
	 * 初回は定義の役割数 R に対し O(R)，以後 O(1)
	 * @param State 定義毎の候補を共有する構築状態
	 * @param Kind 共通の種別（定義が無い場合は `nullptr`）
	 * @param Cached 同じ種別の候補の参照の格納先
	 * @return 照会元毎の規則の順位の集合
	 * @throws std::bad_alloc 定義の控えのメモリーを確保出来ない場合
	 * @throws std::length_error 定義表の要素数が上限を超える場合
	 */
	const Canonicalizer::SpacingCandidates &Canonicalizer::GetNodeSpacingRules(
		Builder &State,
		const KindDef *const Kind,
		const SpacingCandidates *&Cached
	) {
		// ノードの空白候補の初回の取得
		if(!Cached) Cached = &GetSpacingRulesOf(State, Kind);
		// ノードに対応付けた候補の返戻
		return *Cached;
	}

	/**
	 * 記号の組の固定の候補と密着条件の取得関数
	 * 種別毎の表の番号で直接引き，実際に使用する組だけを１度合成する
	 * 初回の行の伸長時は使用済の定義数 K に対し O(K)，合成と再照会は O(1)
	 * @param State 定義と記号の組を共有する構築状態
	 * @param Cur 前のトークン全体の定義
	 * @param Following 後のトークン全体の定義
	 * @param CurRules 前のトークンの候補
	 * @param FollowingRules 後のトークンの候補
	 * @return 同じ記号の組で共有する固定の候補と密着条件
	 * @throws std::bad_alloc 記号の組の表を確保出来ない場合
	 * @throws std::length_error 記号の組の表が最大長を超える場合
	 */
	const Canonicalizer::SpacingPair &Canonicalizer::GetSpacingPairOf(
		Builder &State,
		const KindDef *const Cur,
		const KindDef *const Following,
		const SpacingCandidates &CurRules,
		const SpacingCandidates &FollowingRules
	) {
		// 定義無の組も含む候補表の準備
		if(State.SpacingPairs.empty()) State.SpacingPairs.emplace_back();
		SpacingPairRow &Row = State.SpacingPairs[CurRules.PairIndex];
		if(Row.size() <= FollowingRules.PairIndex) Row.resize(State.SpacingPairs.size());
		SpacingPair &Pair = Row[FollowingRules.PairIndex];
		if(!Pair.IsKnown) {
			Pair.Candidates = CurRules.Masks[static_cast<size_t>(SpacingSite::CurToken)] |
			FollowingRules.Masks[static_cast<size_t>(SpacingSite::FollowingToken)];
			Pair.IsCurAttached =
			IsRole(Cur, Role::DoubleColonToken) || IsRole(Cur, Role::OpeningBracketToken) || IsRole(Cur, Role::OpeningParenToken) ||
			IsRole(Cur, Role::MarkupDeclOpenToken) || IsRole(Cur, Role::AttributeOpenToken) || IsRole(Cur, Role::HashToken);
			Pair.IsFollowingAttached = IsRole(Following, Role::DoubleColonToken) || IsRole(Following, Role::ClosingParenToken) ||
			IsRole(Following, Role::ClosingSquareToken) || IsRole(Following, Role::CommaToken) ||
			IsRole(Following, Role::StmtTerminatorToken);
			Pair.IsKnown = true;
		}
		// 記号の組で共有する結果の返戻
		return Pair;
	}

	/**
	 * 開いた範囲演算子で終わるかの判定関数
	 * O(1)
	 * @param State 末端の経路を共有する構築状態
	 * @param Id ノード
	 * @return 最後の子の経路の末端が範囲演算子なら `true`
	 */
	bool Canonicalizer::HasTrailingOpenRange(const Builder &State, const NodeId Id) {
		// 開いた範囲の有無の返戻
		return Id != NoNode && State.Syntax.IsTokenRole(State.Contexts[Id].LastPathLeaf, Role::RangeOperator);
	}

	/**
	 * 括弧で始まる型かの判定関数
	 * O(1)
	 * @param State 先頭の経路を共有する構築状態
	 * @param Id ノード
	 * @return 名前付の先頭経路に括弧で始まる型を持つなら `true`
	 */
	bool Canonicalizer::HasLeadingParenType(const Builder &State, const NodeId Id) {
		// 括弧で始まる型の返戻
		return State.Contexts[Id].IsLeadingParenType;
	}

	/**
	 * Ruby の符号を密着させても読みが変わらない被演算子かの判定関数
	 * 数字で始まる被演算子へ符号を密着させると符号付の数値に為り，後置の受手の範囲が変わる
	 * 端の探索で訪問するノード数 N，子数 C と記録された境界数 B に対し O(N + C + log(B + 1))
	 * @param Syntax 構文モデル
	 * @param Operand 被演算子
	 * @return 密着させて良いなら `true`
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	bool Canonicalizer::CanAttachNumericSign(const SyntaxModel &Syntax, const NodeId Operand) {
		// 数字で始まらない被演算子の返戻
		if(Operand == NoNode || !std::isdigit(Syntax.GetFirstChar(Operand))) return true;
		// 後置の受手と読まれた離れた符号の返戻
		if(
			const NodeId Unary = Syntax.GetParentOf(Operand), Outer = Syntax.GetParentOf(Unary);
			Syntax.Is(Unary, Role::UnaryVal) && !IsGluedBefore(Syntax, Unary, Syntax.GetNode(Operand).Idx) &&
			Syntax.Is(Outer, Role::PostfixReceiverChain) && GetFirstElement(Syntax, Outer) == Unary
		) return false;
		// 符号直下の数値の底
		const NodeId Base = Syntax.Is(Operand, Role::Binary) &&
		Syntax.IsTokenRole(Syntax.GetFieldChild(Operand, ChildRole::Operator), Role::ExponentToken) ?
		GetFirstElement(Syntax, Operand) :
		Operand;
		// 数値だけか，数値を底とする冪かの返戻
		return Syntax.Is(Base, Role::NumLiteral) || Syntax.Is(Base, Role::NumericUnitSuffix);
	}

	/**
	 * 保持する境界の追加関数（整形仕様 5.4）
	 * 行の途中の境界では，構造化で落ちる前の子の末尾の `;` を戻して原文の間隙をコピーする
	 * 前の子と境界の間に並びの組立が飛ばした区切は，保持する境界の前の物を正規形で出し，其の後の物を境界と共に原文の儘コピーし，何れも元のノードのアンカーを保つ
	 * 親に記録された境界の数 R，飛ばした区切の数 S と保存する間隙のテキスト長 B に対し O(S log(R + 1) + B)
	 * @param State 構築中の状態
	 * @param Prev 境界の前の子
	 * @param Boundary 保持する境界
	 * @param Output 組立中の出力
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	void Canonicalizer::AppendPreservedGap(Builder &State, const NodeId Prev, const SemanticBoundary &Boundary, Emitter &Output) {
		const SyntaxModel &Syntax = State.Syntax;
		// マクロ・リテラルの間隙と JSX の原文の行端の保持
		if(
			Boundary.Src == PreservedSrc::LiteralContent || Boundary.Src == PreservedSrc::MacroTokens ||
			Boundary.Src == PreservedSrc::RenderedLineEdges
		) {
			Output.Gap(Boundary);
			// 指定した間隙をコピーした場合の返戻
			return;
		}
		// 前の子と境界の間に兄弟として在る区切（並びの組立が飛ばす無名のトークン）の出力
		bool HasPreservedToken = false;
		if(Prev != NoNode) {
			const NodeId Parent = Syntax.GetParentOf(Prev);
			for(
				NodeId Token = Syntax.GetNextSibling(Prev);
				Token != NoNode && Syntax.GetNode(Token).Idx < Boundary.Before && !Syntax.IsNamed(Token) &&
				Syntax.IsTokenRole(Token, Role::StmtTerminatorToken);
				Token = Syntax.GetNextSibling(Token)
			) {
				const SemanticBoundary *const Before = GetPreservedAt(Syntax, Parent, Syntax.GetNode(Token).Idx);
				// 保持する境界より前の区切は保護領域の外のトークンの為，正規形の区切として出す（前の子の組立が既に区切で終えた出力には足さない）
				if(!Before && !HasPreservedToken) {
					if(
						Token != Syntax.GetNextSibling(Prev) || !Output.IsTailRole(Syntax, Role::StmtTerminatorToken, GeneratedToken::StmtTerminator)
					) Output.Append(BuildLeaf(State, Token));
					continue;
				}
				if(Before) Output.Gap(SemanticBoundary(Before->Before, Boundary.Kind, Before->Gap, Boundary.Src));
				Output.Append(BuildLeaf(State, Token));
				HasPreservedToken = true;
			}
		}
		if(HasPreservedToken) {
			Output.Gap(Boundary);
			// 飛ばした区切と境界をコピーした場合の終了
			return;
		}
		// 行頭と，空白の後の改行も読み飛ばしたトークンも含まない間隙は足さない事の終了（空白で終わる保護本文の後の改行は其の空白で代えない）
		if(
			Output.IsEmpty() || Output.IsAtLineStart() ||
			Output.HasTrailingSpace() && Boundary.Gap.find_first_not_of(" \t\r\f\v") == std::string::npos
		) return;
		// エラー領域の中の区切は領域と共に原文の儘出した為，戻さない
		if(
			const NodeId Last = Prev == NoNode ? NoNode : State.Contexts[Prev].LastEdge.Leaf;
			Last != NoNode && Syntax.IsEdgeRole(State.Contexts[Prev].LastEdge, Role::StmtTerminatorTail) && !Syntax.IsErrorFragment(Last) &&
			!Syntax.IsErrorFragment(Syntax.GetParentOf(Last)) &&
			!Output.IsTailRole(Syntax, Role::StmtTerminatorToken, GeneratedToken::StmtTerminator)
		) Output.Append(BuildLeaf(State, Last));
		Output.Gap(Boundary);
		// 終了
		return;
	}

	/**
	 * 文の並びのエラー領域に接する保持する境界の取得関数（整形仕様 5.4）
	 * 文を行毎に置く並びでは，エラー領域に接する境界と，投影が境界を保つ区切だけの文の前だけ原文の間隙を保ち，プリプロセッサーディレクティブの境界は条件のブロックを保つ為に改行する
	 * 間の名前無の兄弟数 C に対し O(C) と保存する間隙の取得費用
	 * @param Syntax 構文モデル
	 * @param Prev 前の文
	 * @param Child 後の文
	 * @return 保持する境界（無ければ `nullptr`）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	const SemanticBoundary *Canonicalizer::GetErrorGapBefore(const SyntaxModel &Syntax, const NodeId Prev, const NodeId Child) {
		// 間の無名のトークン（文の区切の `;` 等）を越えた前の兄弟
		NodeId Adjacent = Syntax.GetPrevSibling(Child);
		while(Adjacent != Prev && Adjacent != NoNode && !IsSyntaxElement(Syntax, Adjacent)) Adjacent = Syntax.GetPrevSibling(Adjacent);
		// 隣接するエラー領域もエラーを含む単位の直後の区切だけの文も無い境界，又はプリプロセッサーディレクティブの境界を保持対象外とする事の返戻
		if(
			Prev == NoNode || Adjacent != Prev ||
			!Syntax.IsErrorFragment(Prev) && !Syntax.IsErrorFragment(Child) && !Syntax.Is(Child, Role::EmptyStmt) ||
			Syntax.GetRules().HasLineDirectives && (
				Syntax.Is(Prev, Role::Preproc) || Syntax.Is(Child, Role::Preproc) ||
				Syntax.GetNode(Child).Facts.Has(ConstraintKind::DirectiveZone) || Syntax.GetNode(Prev).Facts.Has(ConstraintKind::DirectiveZone)
			)
		) return nullptr;
		// 投影が記録した保持する境界の返戻
		return GetPreservedBefore(Syntax, Child);
	}

	/**
	 * 文の並びの末尾の保持する境界の追加関数（整形仕様 5.4）
	 * エラーを含む並びの最後の子の後にパーサーが読み飛ばしたトークン（文の区切等）の内，投影が保護領域に接すると記録した物を原文の間隙として出す
	 * 親に記録された境界の数 B と保存する間隙のテキスト長 L に対し O(log(B + 1) + L)
	 * @param State 構築中の状態
	 * @param Id 文の並び
	 * @param Prev 最後に置いた子
	 * @param Output 組立中の出力
	 * @throws FormatLimitExceeded 中間表現の要素の数が番号の範囲を超える場合（フォーマッターの不具合）
	 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	void Canonicalizer::AppendErrorGapAfter(Builder &State, const NodeId Id, const NodeId Prev, Emitter &Output) {
		const SyntaxModel &Syntax = State.Syntax;
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id); // 文の並びの子
		// 最後の子を置いて居ない場合の終了
		if(Prev == NoNode || Children.empty() || Prev != Children.back()) return;
		const SemanticBoundary *const Tail = GetPreservedAt(Syntax, Id, static_cast<uint32_t>(Children.size())); // 投影が記録した末尾の保持する境界
		// 末尾の境界の無い並びの終了
		if(!Tail) return;
		// 最後に読み飛ばしたトークンの後の空白は並びの外の配置が決める為，其の手前迄を保つ
		const size_t Last = Tail->Gap.find_last_not_of(AsciiWhitespaceAnd<'\v'>);
		// 読み飛ばしたトークンの無い境界の終了
		if(Last == std::string::npos) return;
		AppendPreservedGap(State, Prev, SemanticBoundary(Tail->Before, Tail->Kind, Tail->Gap.substr(0, Last + 1), Tail->Src), Output);
		// 終了
		return;
	}

	/**
	 * 兄弟のトークンの間の空白の要否の判定関数（トークン間空白仕様第２章）
	 * 前後の子の構文上の役割から密着か空白１個かを決め，原文の空白量は読まない（読みを決める隣接は投影の構文事実から引く）
	 * 初回照会する固定定義の役割数 R，該当する規則数 K と補助判定の総費用 Q に対し O(R + K + Q)
	 * @param State 構築中の状態
	 * @param Parent 親
	 * @param CurNode 前の子
	 * @param Next 前の子に続いて出力する子
	 * @param Boundary 取得済の子の前の意味を持つ境界（無ければ `nullptr`）
	 * @return 間に空白を置くなら `true`
	 * @throws std::bad_alloc 定義の候補を共有するメモリーを確保出来ない場合
	 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
	 * @throws std::out_of_range ノード・グループ又は共有範囲が参照先の表又はテキストに無い場合
	 */
	bool Canonicalizer::ShouldInsertSpace(
		Builder &State,
		const NodeId Parent,
		const NodeId CurNode,
		const NodeId Next,
		const SemanticBoundary *const Boundary
	) {
		// 兄弟のトークンの間の空白の要否の判定
		const SyntaxModel &Syntax = State.Syntax;
		const SyntaxNode &Cur = Syntax.GetNode(CurNode), &Following = Syntax.GetNode(Next), &Owner = Syntax.GetNode(Parent);
		const uint32_t CurIdx = Cur.Idx, NextIdx = Following.Idx;
		// 投影が記録した境界の種類（子の組毎に１度だけ引き，記録が無ければ以下の何れの判定にも当たらない種類とする）
		const BoundaryKind Recorded = Boundary ? Boundary->Kind : BoundaryKind::Spaced;
		// 投影した境界に依る空白の要否の返戻
		switch(Recorded) {
		case BoundaryKind::TokenGlued:
		case BoundaryKind::Separated:
		case BoundaryKind::NoInlineSpace:
			return false;
		case BoundaryKind::TokenSpaced:
		case BoundaryKind::RequiredSpace:
			return true;
		default:
			break;
		}
		const bool IsCurElement = IsSyntaxElement(Syntax, CurNode), IsNextElement = IsSyntaxElement(Syntax, Next);
		const LexicalEdge PrevEdge = State.Contexts[CurNode].LastEdge, FollowingEdge = State.Contexts[Next].FirstEdge;
		const unsigned char PrevChar = PrevEdge.Char, NextChar = FollowingEdge.Char;
		const SyntaxRules &Rules = Syntax.GetRules();
		// 此の照合中は構文を変更せず，同じ３ノードの定義を直接参照する
		const auto IsParent = [&Owner](const Role Wanted) -> bool {
			// 照会済のノードの役割の返戻
			return IsRole(Owner.Kind.Def, Wanted);
		};
		const auto IsCurNode = [&Cur](const Role Wanted) -> bool {
			// 照会済のノードの役割の返戻
			return IsRole(Cur.Kind.Def, Wanted);
		};
		const auto IsNextNode = [&Following](const Role Wanted) -> bool {
			// 照会済のノードの役割の返戻
			return IsRole(Following.Kind.Def, Wanted);
		};
		// メンバーの参照の記号の字
		const unsigned char MemberAccess = Rules.Operators.MemberAccess.front();
		const KindDef *const CurToken = Cur.Kind.Def && Cur.Children.empty() ? GetSpacingTokenOf(State, CurNode) : nullptr;
		const KindDef *const FollowingToken =
		Following.Kind.Def && Following.Children.empty() ? GetSpacingTokenOf(State, Next) : nullptr;
		const KindDef *const PrevToken = GetSpacingEdgeOf(State, PrevEdge, PrevEdge.Leaf == CurNode ? CurToken : nullptr);
		const KindDef *const NextToken = GetSpacingEdgeOf(State, FollowingEdge, FollowingEdge.Leaf == Next ? FollowingToken : nullptr);
		// 前の無名トークンの役割の照会
		const auto IsCurTokenRole = [CurToken](const Role Wanted) -> bool {
			// 前のトークン全体の役割の返戻
			return IsRole(CurToken, Wanted);
		};
		// 後の無名トークンの役割の照会
		const auto IsNextTokenRole = [FollowingToken](const Role Wanted) -> bool {
			// 後のトークン全体の役割の返戻
			return IsRole(FollowingToken, Wanted);
		};
		// 前の部分木の末尾の役割の照会
		const auto DoesPrevEndAs = [PrevToken](const Role Wanted) -> bool {
			// 前の子の最後のトークンの役割の返戻
			return IsRole(PrevToken, Wanted);
		};
		// 後の部分木の先頭の役割の照会
		const auto DoesNextStartAs = [NextToken](const Role Wanted) -> bool {
			// 後の子の最初のトークンの役割の返戻
			return IsRole(NextToken, Wanted);
		};
		// 原文で密着して居た境界か（投影が読みを決める隣接として記録した物）
		const bool IsGlued = Recorded == BoundaryKind::Glued;
		// 前の子がメンバー参照の点で終わるか（展開の記号と，取込の名前又は相対位置を表す点を除く）
		const bool DoesPrevEndAsAccess = PrevChar == MemberAccess && !DoesPrevEndAs(Role::SpreadToken) && !IsCurNode(Role::DotName);
		// 無名のトークンの種別が列挙した物かの判定
		const auto IsCur = [&IsCurTokenRole, IsCurElement](const std::initializer_list<Role> Roles) -> bool {
			// 前のトークンが無名で何れかの役割を持つかの返戻
			return !IsCurElement && std::ranges::any_of(
				Roles,
				// 前のトークンが列挙した役割を持つかの照合
				[&IsCurTokenRole](const Role Wanted) -> bool {
					// 役割を持つかの返戻
					return IsCurTokenRole(Wanted);
				}
			);
		};
		// 後の名前無トークンが候補の何れかの役割を持つかの判定
		const auto IsNext = [&IsNextTokenRole, IsNextElement](const std::initializer_list<Role> Roles) -> bool {
			// 後のトークンが無名で何れかの役割を持つかの返戻
			return !IsNextElement && std::ranges::any_of(
				Roles,
				// 後のトークンが列挙した役割を持つかの照合
				[&IsNextTokenRole](const Role Wanted) -> bool {
					// 役割を持つかの返戻
					return IsNextTokenRole(Wanted);
				}
			);
		};
		// 密着させる後の種別（コロン・ドット・三項・任意連鎖等）かの判定
		const auto CanNextAttachColonLike = [&] -> bool {
			// TS の後置の任意のマーカーの直前のトークンへの密着
			if(IsNextNode(Role::OptionalMarker)) {
				// 省略可能型の前に空白を置く事の返戻
				if(IsNextNode(Role::OptionalType)) return false;
				const NodeId FirstChild = Syntax.GetChild(Next, 0);
				// 後置形の任意のマーカーなら `true` の返戻
				return FirstChild == NoNode || !Syntax.IsTokenRole(FirstChild, Role::QuestionToken);
			}
			// 密着させる後の種別なら `true` の返戻
			return IsNextNode(Role::AttachColonOrDot) ||
			IsNextNode(Role::SpaceSkip) && (DoesNextStartAs(Role::ColonLead) || DoesNextStartAs(Role::QuestionLead)) ||
			IsNextNode(Role::NormColon) && DoesNextStartAs(Role::ColonLead);
		};
		// パーサーが単位と演算子を関数名と読んだ呼出（`.5rem*(x)` の `rem*(x)`・`2px-(3px)` の `px-(3px)`）で始まる値かの判定
		const auto DoesStartWithUnitCall = [&Syntax, Next] -> bool {
			// 左端の呼出の探索
			for(NodeId Head = Next; Head != NoNode; Head = GetFirstElement(Syntax, Head)) {
				// 左端の呼出の発見の返戻
				if(IsSyntaxElement(Syntax, Head) && Syntax.Is(Head, Role::CallExpr)) return true;
			}
			// 呼出で始まらない値の返戻
			return false;
		};
		// 密着させると前後の記号と融合して別のトークンに為る `=` か（`int>=0`，`x=~y`，前後の両側を同じ判定で区切る）
		const auto DoesFuseEquals = [&State, &Rules](const NodeId Equals) -> bool {
			// 記法の代入の融合条件の返戻
			return Rules.CanFuseAssignment(GetAdjacentChar(State, Equals, true), GetAdjacentChar(State, Equals, false));
		};
		// 名前付実引数・キーワードパターン・属性値・指示文の設定値の密着の判定
		const bool IsMacroLike = IsParent(Role::MacroLike), IsCurAssignment = !IsMacroLike && IsCur({ Role::AssignmentToken });
		const bool IsNextAssignment = !IsMacroLike && !IsCurAssignment && IsNext({ Role::AssignmentToken });
		// 前の子が綴りの定義其の物の語のトークン（予約語）か（語と後続の括弧はトークン間空白仕様 2.5 の規則で決める）
		const bool IsCurWord = CurToken && Cur.Kind.Def == CurToken && Rules.IsFusionLetter(PrevChar);
		// 後の子が前の要素を対象とする並びを開くか（トークン間空白仕様 2.4）
		const auto DoesNextOpenTargetedList = [&] -> bool {
			// 並びの開きか，親の実引数の子かの返戻
			return IsNextNode(Role::DeclaratorPart) &&
			(DoesNextStartAs(Role::OpeningParenLead) || DoesNextStartAs(Role::OpeningSquareLead)) &&
			Syntax.Is(Syntax.GetParentOf(FollowingEdge.Leaf), Role::TargetedList) || IsNextNode(Role::TargetedList) ||
			Next == Syntax.GetFieldChild(Parent, ChildRole::Args);
		};
		// ノード・無名のトークン・部分木の端を区別した空白規則の選択
		// ノードの固定の候補は変更不能な定義の控えを直接参照する
		const auto NodeRules =
		[&State, &Syntax](const NodeId Id, const SpacingSite Site, const KindDef *const KnownToken, const SpacingCandidates &KnownRules)
		-> uint64_t {
			NodeCtx &Ctx = State.Contexts[Id];
			if(!Ctx.SpacingKind) {
				// 既に引いた記号の候補を直接対応付ける
				if(KnownToken && Syntax.GetNode(Id).Kind.Def == KnownToken) Ctx.SpacingKind = &KnownRules;
				else Ctx.SpacingKind = &GetSpacingRulesOf(State, Syntax.GetNode(Id).Kind.Def);
			}
			// 照会元の候補の返戻
			return Ctx.SpacingKind->Masks[static_cast<size_t>(Site)];
		};
		const SpacingCandidates &NextRules = FollowingEdge.Leaf == NoNode ?
		GetSpacingRulesOf(State, NextToken) :
		GetNodeSpacingRules(State, NextToken, State.Contexts[FollowingEdge.Leaf].SpacingLeadingRules);
		const SpacingCandidates &CurRules = GetNodeSpacingRules(State, CurToken, State.Contexts[CurNode].SpacingTokenRules);
		const SpacingCandidates &FollowingRules =
		FollowingToken == NextToken ? NextRules : GetNodeSpacingRules(State, FollowingToken, State.Contexts[Next].SpacingTokenRules);
		uint64_t Candidates =
		NodeRules(Parent, SpacingSite::Parent, nullptr, CurRules) | NodeRules(CurNode, SpacingSite::Cur, CurToken, CurRules);
		Candidates |= NodeRules(Next, SpacingSite::Following, FollowingToken, FollowingRules);
		Candidates |= NextRules.Masks[static_cast<size_t>(SpacingSite::FollowingEdge)];
		const SpacingPair &Pair = GetSpacingPairOf(State, CurToken, FollowingToken, CurRules, FollowingRules);
		Candidates |= Pair.Candidates;
		if(!PrevChar || !NextChar) Candidates |= uint64_t{ 1 } << static_cast<size_t>(SpacingRule::IndivisibleType);
		if(Rules.HasNumericUnitAdjacency && IsGlued) Candidates |= uint64_t{ 1 } << static_cast<size_t>(SpacingRule::NumericUnit);
		if(PrevChar == MemberAccess || NextChar == MemberAccess) {
			Candidates |= uint64_t{ 1 } << static_cast<size_t>(SpacingRule::ElementAttachment) |
			uint64_t{ 1 } << static_cast<size_t>(SpacingRule::MemberAccess);
		}
		while(Candidates) {
			const SpacingRule Selected = static_cast<SpacingRule>(std::countr_zero(Candidates));
			Candidates &= Candidates - 1;
			switch(Selected) {
			case SpacingRule::AttachedPostfix:
				// 原文の隣接で読みが決まる演算子の前後の原文の隣接の返戻
				if(
					IsAdjacencyBoundOperator(Syntax, Parent, Next, Syntax.GetFirstChar(Next)) ||
					CurIdx && IsAdjacencyBoundOperator(Syntax, Parent, CurNode, Syntax.GetFirstChar(CurNode))
				) return !IsGlued;
				break;
			case SpacingRule::TokenFusion:
				// 密着させると前後のトークンが別のトークンへ融合して語・値・型の読みが変わる境界の分離の返戻（トークン間空白仕様 1.2 の第３段階，整形仕様 2.1）
				// 役割の規則より先に評価し，型仮引数の開きを密着させる規則が当たる演算子の名前の後 (`func == <T>`) でも融合を防ぐ
				// 原文で離れて居た境界の融合は投影が必須の空白として記録し（整形仕様 5.2），此処では生成時にも決まる融合を扱う
				// 範囲の区切同士 (Rust の `.. ..`)，小数部を省く数値を読む文法の整数とメンバー参照の点 (`1 .toString()`)，演算子の名前と型仮引数の開き，本文の `{{` を波括弧の重ねと読む文法の補間を開く単独の波括弧と波括弧で始まる式 (Python の `f"{ {1, 2}}"`)
				if(
					IsParent(Role::Interpolation) && Rules.DoesInterpolationBraceDouble && IsCur({ Role::OpeningBraceToken }) &&
					DoesNextStartAs(Role::OpeningBraceLead) || IsParent(Role::RangeLike) && Rules.CanFuseRangePair(PrevChar, NextChar) ||
					IsNext({ Role::DotToken }) && Rules.DoesIntFuseWithDot && IsCurNode(Role::NumLiteral) && std::ranges::all_of(
						Syntax.GetText(CurNode),
						// 数字又は桁区切の字の照合
						[&Rules](const unsigned char Char) -> bool {
							// １０進の数字か桁の区切かの返戻
							return std::isdigit(Char) || Char == Rules.DigitSeparator;
						}
					) || !IsCurElement && IsNextNode(Role::AngleBracketList) && IsParent(Role::OperatorFunctionDecl)
				) return true;
				break;
			case SpacingRule::Deconstruction:
				// C# の分解の宣言・照合 (`var (m, n) = t`) の `var` と組の形は，呼出でない為に空白で区切る事の返戻
				if(DoesNextStartAs(Role::OpeningParenLead)) return true;
				break;
			case SpacingRule::AwaitOperand:
				// 誤読した `await` の式を演算子の語の後として空白で区切る事の返戻
				if(
					!Cur.Facts.IsKeywordName && HasSingleTokenRole(State, CurNode, Role::AwaitKeyword) &&
					(DoesNextStartAs(Role::OpeningParenLead) || DoesNextStartAs(Role::OpeningSquareLead))
				) return true;
				break;
			case SpacingRule::CodeBoundary:
				// 後にコードを開かない境界（コメントタグの前の地の文）は，次の地の文へ密着させる（整形仕様 8.6）
				if(IsCurNode(Role::CodeBoundary) && !IsCurNode(Role::EmbeddedOpeningBoundary)) return false;
				// PHP の地の文とトークンの間の区切 (`<?= $x ?>` / `: ?>` / `<?php endforeach`) と本体の `:` の密着の返戻
				return !DoesNextStartAs(Role::ColonLead);
			case SpacingRule::AlternateColon:
				// 代替構文の本体を開くコロンの密着の返戻
				if(DoesNextStartAs(Role::ColonLead)) return false;
				break;
			case SpacingRule::IndivisibleType:
				// 型の組合せの `|` / `&` と，型注釈のフィールドへ二項式と括弧だけを介して属する `|` の密着
				// 型・名前空間・マークアップ等の不可分な記号の密着の返戻
				if(
					!IsCurElement && (
						IsParent(Role::AttachedHashSplat) || IsCurNode(Role::AttachedLowUnaryWord) && IsNextNode(Role::GroupingParen) ||
						HasSingleTokenRole(State, CurNode, Role::TypeDeclarationKeyword) && IsParent(Role::TypeAlias) &&
						DoesNextStartAs(Role::OpeningParenLead)
					) || !PrevChar || !NextChar || Syntax.IsErrorFragment(CurNode) || Syntax.IsErrorFragment(Next) ||
					IsParent(Role::MarkupSyntax) && (
						IsCur(
							{ Role::ClosingTagOpenToken, Role::GreaterThanToken, Role::LessThanToken, Role::SelfClosingTagToken, Role::SlashToken }
						) || IsNext({ Role::GreaterThanToken })
					) || IsCurNode(Role::AttachedRefModifier) ||
					IsParent(Role::AttachedNamespaceImport) && (IsCur({ Role::BackslashToken }) || IsNext({ Role::BackslashToken })) ||
					(IsCur({ Role::AmpersandToken, Role::PipeToken }) || IsNext({ Role::AmpersandToken, Role::PipeToken })) &&
					IsParent(Role::TypeCombination) || IsParent(Role::AnnotationUnionOperator) && State.Contexts[Parent].IsTypeUnion &&
					(IsCur({ Role::PipeToken }) || IsNext({ Role::PipeToken }))
				) return false;
				break;
			case SpacingRule::SelectorOperands:
				// CSS / SCSS の結合子のセレクターの被演算子の境界は常に空白で区切られる別要素の為，一律で空白を置く事の返戻
				return true;
			case SpacingRule::RenderedContent:
				// JSX の子の間で描画される空白は本文として現れる為に密着させる事の返戻
				return false;
			case SpacingRule::NumericUnit:
				// CSS / SCSS の単位断片と減算らしい値列，単位と演算子を関数名と読んだ呼出で始まる値は原文の隣接を保持
				// 重要指定の語に続く名前の断片 (`!importantly`) も，原文の１つのトークンを分断しない様に隣接を保持
				if(IsNextNode(Role::UnitText) || IsNextNode(Role::DimensionNum) || DoesStartWithUnitCall()) {
					// 重要指定と名前の断片の接続を保つ事の返戻
					if(IsCurNode(Role::AttachedRangeOrUnary)) return false;
					// 参照型の末尾のノード
					NodeId Tail = CurNode;
					while(!Syntax.Is(Tail, Role::DimensionNum)) {
						// 最後の要素の子
						NodeId Last = NoNode;
						for(uint32_t Idx = Syntax.GetChildCount(Tail); Idx && Last == NoNode; --Idx) {
							if(const NodeId Child = Syntax.GetChild(Tail, Idx - 1); IsSyntaxElement(Syntax, Child)) Last = Child;
						}
						if(Last == NoNode) break;
						Tail = Last;
					}
					// 数値と単位の接続を保つ事の返戻
					if(Syntax.Is(Tail, Role::DimensionNum)) return false;
				}
				break;
			case SpacingRule::WordArrayElements:
				// Ruby の単語の配列の要素を空白で区切る事（記号で始まる要素 `%w(a ,b)` の `,b` も密着すると前の要素と繋がる）の返戻
				if(
					IsCurElement && IsNextElement && IsParent(Role::WordArray) && !IsCurNode(Role::WordArrayOpen) &&
					!IsNextNode(Role::WordArrayClose)
				) return true;
				break;
			case SpacingRule::EmptyStmt:
				// 空文を直前のトークンへ密着させる事 (`if(c);` / `else;`) の返戻
				if(Syntax.IsEnumDeclsLeadToken(FollowingEdge.Leaf) && IsCur({ Role::OpeningBraceToken })) return true;
				if(IsNextElement && DoesNextStartAs(Role::StmtTerminatorLead)) return false;
				break;
			case SpacingRule::CaptureElements:
				// ラムダの捕捉の `[` と接頭辞 `&`，`*` (`*this`) の後，`]`，`,` の前は密着させ，其れ以外は空白を置く事の返戻
				return !IsCur({ Role::AmpersandToken, Role::AsteriskToken, Role::OpeningBracketToken }) &&
				!IsNext({ Role::ClosingSquareToken, Role::CommaToken });
			case SpacingRule::ControlBody:
				// Kotlin の制御本体・ラベル・アノテーションと後続式の空白区切
				// 本体・被修飾式との区切の返戻
				if(IsNextNode(Role::SpacedControlBody) || IsParent(Role::LabeledPrefix) && IsCurNode(Role::Label)) return true;
				break;
			case SpacingRule::GeneratorName:
				// ジェネレーターの星と語の密着及び後続の名前・委譲先の空白区切
				// ジェネレーターの名前・委譲先との区切の返戻
				if(!IsParent(Role::MethodDef) && (IsCurTokenRole(Role::AsteriskToken) || IsNextTokenRole(Role::AsteriskToken))) {
					return IsCurTokenRole(Role::AsteriskToken) && (IsNextNode(Role::FunctionNameIdentifier) || IsParent(Role::GeneratorMarker));
				}
				break;
			case SpacingRule::IndivisibleSyntax:
				// C++, C#, Java, Kotlin, Swift, JavaScript, TypeScript, CSS の不可分の複合トークンの密着の返戻
				// 不透明なトークン列のマクロの呼出の形（要素・感嘆符・囲み）の感嘆符の前後と，内側の属性を始める記号（`#`・感嘆符）と囲みも密着させる（トークン間空白仕様 2.5, 2.6, 2.7）
				if(
					Owner.Facts.TokenSpacing == TokenSpacingMode::Punctuation && IsCurElement && IsNextNode(Role::ExclamationMark) &&
					Syntax.Is(Syntax.GetNextSibling(Next), Role::PreservedTokenSeq) ||
					IsCurNode(Role::ExclamationMark) && DoesNextStartAs(Role::OpeningBracketLead) && (
						HasSingleTokenRole(State, Syntax.GetPrevSibling(CurNode), Role::HashToken) ||
						Owner.Facts.TokenSpacing == TokenSpacingMode::Punctuation && IsSyntaxElement(Syntax, Syntax.GetPrevSibling(CurNode))
					) || IsParent(Role::AttachedKeywordBrackets) && IsNextTokenRole(Role::OpeningBracketToken) ||
					IsParent(Role::AttachedNegationTest) && IsCurTokenRole(Role::ExclamationToken) && IsNextNode(Role::NegatableTestWord) ||
					IsParent(Role::AttachedMagnitudeSuffix) || IsParent(Role::AttachedNumericUnit) || IsParent(Role::AttachedRangeOrUnary) ||
					IsCurNode(Role::AttachedPercent) && IsNextElement || IsParent(Role::AttachedSelector) || IsNextElement && (
						IsParent(Role::VariadicTypeParam) && IsCurTokenRole(Role::SpreadToken) ||
						IsParent(Role::MethodDef) && IsCurTokenRole(Role::AsteriskToken)
					) || IsParent(Role::NewParenCall) && HasSingleTokenRole(State, CurNode, Role::ConstructionKeyword) &&
					DoesNextStartAs(Role::OpeningParenLead) || IsParent(Role::AttachedQualifier) &&
					(IsCur({ Role::ColonToken, Role::DotToken }) || IsNext({ Role::ColonToken, Role::DotToken })) ||
					IsParent(Role::AttachedColonPrefix) && IsCur({ Role::ColonToken }) ||
					IsParent(Role::PrefixSignHost) && IsCur({ Role::UnaryPrefixToken }) &&
					(!CurIdx || !IsSyntaxElement(Syntax, Syntax.GetPrevSibling(CurNode))) ||
					IsParent(Role::SpreadParam) && IsNextTokenRole(Role::SpreadToken) ||
					IsParent(Role::PackExpansion) && (IsNextTokenRole(Role::SpreadToken) || IsCurTokenRole(Role::SpreadToken) && IsNextElement) ||
					IsParent(Role::SizeofExpr) && (IsCurTokenRole(Role::SpreadToken) || IsNextTokenRole(Role::SpreadToken)) ||
					IsParent(Role::JumpExpr) && IsNextNode(Role::JumpLabel) ||
					IsParent(Role::SelfRef) && HasSingleTokenRole(State, CurNode, Role::LabeledReceiverKeyword) || IsParent(Role::BaseRef) && (
						!IsCurElement && (
							HasSingleTokenRole(State, CurNode, Role::BaseReceiverKeyword) ||
							HasSingleTokenRole(State, CurNode, Role::LabeledReceiverKeyword)
						) || IsCur({ Role::AtToken, Role::GreaterThanToken, Role::LessThanToken }) ||
						IsNext({ Role::AtToken, Role::GreaterThanToken, Role::LessThanToken })
					) ||
					IsParent(Role::Indexer) && HasSingleTokenRole(State, CurNode, Role::SelfReceiverKeyword) && IsNextNode(Role::IndexerParams) ||
					// C# の型を省いた配列の生成 `new[] { 1 }` は `new` と `[` を密着
					// 後置の `!` は前の名前付の要素と後続の型注釈へ密着
					// Rust のループのラベルの `:` は他の言語のラベルと同じくラベルへ密着させる (`'outer: loop`)
					IsParent(Role::InferredArrayConstruction) && HasSingleTokenRole(State, CurNode, Role::ConstructionKeyword) ||
					IsCurElement && IsNextNode(Role::PostfixAssertionMark) ||
					IsCurNode(Role::PostfixAssertionMark) && IsNextNode(Role::TypeAnnotation) || IsParent(Role::RangeAssignment) && (
						IsNext({ Role::AssignmentToken }) && HasTrailingOpenRange(State, CurNode) ||
						IsCur({ Role::AssignmentToken }) && HasTrailingOpenRange(State, GetFirstElement(Syntax, Parent))
					) || IsCurNode(Role::AttachedLabel) && IsNext({ Role::ColonToken })
				) return false;
				break;
			case SpacingRule::AttributesAndTypes:
				// HTML の属性間と型を始める括弧の前の空白区切の返戻
				if(
					IsParent(Role::SpacedAttributeTag) && IsNextNode(Role::Attribute) || DoesNextStartAs(Role::OpeningParenLead) && (
						IsParent(Role::SingletonMethod) && HasSingleTokenRole(State, CurNode, Role::DefinitionKeyword) ||
						(IsCurElement || Rules.IsFusionLetter(PrevChar)) && HasLeadingParenType(State, Next)
					)
				) return true;
				break;
			case SpacingRule::CastBoundary:
				// 型変換の語だけを括弧の外側で区切る事の返戻
				return !IsCurElement && HasSingleTokenRole(State, CurNode, Role::CastKeyword) ||
				!IsNextElement && HasSingleTokenRole(State, Next, Role::CastKeyword);
			case SpacingRule::LiteralInterior:
				// 括弧・引用等の内側を密着させる事の返戻
				if(
					IsParent(Role::AttributeDecl) && (IsCur({ Role::DoubleSquareOpenToken }) || IsNext({ Role::DoubleSquareCloseToken })) ||
					IsParent(Role::InterpolatedLiteral) ||
					IsParent(Role::TemplateInterpolation) && (IsCur({ Role::InterpolationOpenToken }) || IsNext({ Role::ClosingBraceToken })) ||
					IsParent(Role::Interpolation) || IsParent(Role::InterpolationAlignment) ||
					IsParent(Role::TypedLambda) && IsCur({ Role::OpeningParenToken }) ||
					IsParent(Role::BlockArg) && IsCur({ Role::AmpersandToken }) ||
					IsParent(Role::ClassSelector) && (IsCurNode(Role::NestingSelector) || IsNextNode(Role::SelectorName)) ||
					IsParent(Role::IdSelector) ||
					IsParent(Role::WordArray) && (IsCurNode(Role::WordArrayOpen) || IsNextNode(Role::WordArrayClose)) ||
					IsParent(Role::AttributeSelector) && !IsCurNode(Role::Error) && !IsNextNode(Role::Error)
				) return false;
				break;
			case SpacingRule::WordInfixOperator:
				// Kotlin の名前付の演算子と，左の被演算子を型検査の対象とする関係パターンの比較演算子は，被演算子との境界を呼出と誤認しない様に空白を置く事の返戻
				return true;
			case SpacingRule::CompositeBrace:
				// `{` を密着で開く親（複合リテラル等）は，型の名前・閉括弧の何方の後も密着で開く事の返戻
				if(DoesNextStartAs(Role::OpeningBraceLead)) return false;
				break;
			case SpacingRule::MacroRuleBody:
				// マクロ規則の定義名と本体を開く丸括弧・角括弧を密着させる事の返戻（波括弧の本体は区切る）
				if(CurNode == Syntax.GetFieldChild(Parent, ChildRole::Name) && IsNext({ Role::OpeningBracketToken, Role::OpeningParenToken })) {
					return false;
				}
				break;
			case SpacingRule::ElementAttachment:
				// 親と境界の密着規則に従う，末尾ラムダ以外の構文要素の密着の返戻
				if(
					IsMacroLike && !(Rules.IsFusionNameStart(PrevChar) && Rules.IsFusionNameStart(NextChar)) || IsCurNode(Role::OptionalChain) ||
					DoesPrevEndAs(Role::DotToken) && !IsCurNode(Role::DotName) && PrevEdge.Leaf != CurNode || DoesNextStartAs(Role::CommaLead) ||
					IsParent(Role::PrefixUnary) && IsCurNode(Role::ExclamationMark) ||
					IsParent(Role::PostfixExpr) && IsNextNode(Role::ExclamationMark) || IsNextNode(Role::AttachBracket) ||
					!IsCurWord && IsNextNode(Role::AttachedColonPrefix) && DoesNextStartAs(Role::ColonLead) || CanNextAttachColonLike() ||
					IsNextNode(Role::CallSuffix) && (DoesNextStartAs(Role::OpeningParenLead) || DoesNextStartAs(Role::OpeningAngleLead)) ||
					IsParent(Role::LeadingTypeArgs) && IsCurNode(Role::GenericArgs) ||
					IsParent(Role::CallExpr) && IsNextNode(Role::InterpolatedLiteral)
				) return false;
				break;
			case SpacingRule::AnnotationArgs:
				// アノテーションの実引数は名前へ密着させ，後続の型の括弧とは構文で区別する事の返戻
				return false;
			case SpacingRule::LambdaParams:
				// C# のラムダの仮引数の並びの前は名前でなく修飾・戻値の型・属性の為，空白で区切る事の返戻
				if(DoesNextStartAs(Role::OpeningParenLead) && !Pair.IsCurAttached) return true;
				break;
			case SpacingRule::ListCall:
				// 前の要素を対象とする並びでない括弧（括弧の式・組）と，語の後の括弧は此の規則で決めない
				if(IsCurWord || !DoesNextOpenTargetedList()) break;
				{
					const bool IsNextParen = DoesNextStartAs(Role::OpeningParenLead);
					// Ruby の括弧無の実引数列（名前に密着した `(` は Ruby が実引数の括弧と読み，パーサーの読違の為，原文で離れて居た物だけ）
					const bool IsBareCallArgs =
					IsNextNode(Role::BareCallArgs) && IsNextParen && IsSyntaxElement(Syntax, Syntax.GetChild(Next, 0)) && !IsGlued;
					// `(` 直前は密着，但しタプル返戻の `func()(...)` の続き `(` と Ruby の括弧無の実引数列のみ空白有の返戻
					return !IsNextParen || IsParent(Role::ReturnTuple) && DoesPrevEndAs(Role::ClosingParenTail) || IsBareCallArgs;
				}
			case SpacingRule::GenericArgs:
				// 型仮引数の並びの前は修飾子と，後の名前に属する型仮引数を取る語の後だけ空白を置く事の返戻
				return IsCurNode(Role::ModifierSeq) ||
				IsParent(Role::ArrowFunctionNode) && HasSingleTokenRole(State, CurNode, Role::AsyncKeyword) ||
				IsCurNode(Role::GenericFunctionHead);
			case SpacingRule::ListOpen:
				// トークン列の属性記号と角括弧（属性の形），不透明なトークン列の要素と後続の丸括弧・角括弧の囲み（呼出・添字の形）も密着させる（トークン間空白仕様 2.4，2.6）
				// 前の記号とトークンの読みを保つ密着で１つのトークンを成す要素（生存期間・ラベルの名前）は並びを取らず，後の囲みはトークン間空白仕様 2.5 の規則で決める
				if(
					Owner.Facts.TokenSpacing != TokenSpacingMode::None && IsCurTokenRole(Role::HashToken) &&
					DoesNextStartAs(Role::OpeningSquareLead) ||
					Owner.Facts.TokenSpacing == TokenSpacingMode::Punctuation && IsCurElement && [&] -> bool {
						const SemanticBoundary *const Lead = Owner.Facts.GetBoundaryBefore(CurIdx);
						// 前の記号へトークンの読みで密着して居ない要素かの返戻
						return !Lead || Lead->Kind != BoundaryKind::TokenGlued;
					}()
				) return false;
				// 開括弧の直後はトークン間空白仕様 2.4 の括弧の内側の規則で決める
				if(Pair.IsCurAttached) break;
				// 属性の囲みは添字の括弧と区別し，前の宣言要素から区切る
				// 文区切・カンマ・型・制御本体等の後の括弧前だけ空白を置き，条件に本体の括弧を密着させ，呼出も変えない事の返戻
				// 前置の記号で終わる要素の後は，型・宣言子の括弧も記号へ付ける（トークン間空白仕様 2.1，2.6）
				if(
					DoesNextStartAs(Role::DoubleSquareOpenToken) || DoesPrevEndAs(Role::StmtTerminatorTail) || DoesPrevEndAs(Role::CommaTail) ||
					DoesPrevEndAs(Role::ClosingParenTail) && (IsParent(Role::ReturnTuple) || IsParent(Role::Control)) ||
					DoesNextStartAs(Role::OpeningParenLead) && !IsCurNode(Role::OpenTailToken) &&
					Syntax.Is(Syntax.GetParentOf(FollowingEdge.Leaf), Role::CompoundDeclarator) ||
					DoesNextStartAs(Role::OpeningSquareLead) && Rules.IsFusionAlnum(PrevChar) &&
					(IsNextNode(Role::BracketType) || IsCurNode(Role::PlaceholderTypeSpecifier)) || IsNextNode(Role::SpacedValue) ||
					IsCurNode(Role::NamedKeyword) || IsNextNode(Role::AttachPrefix)
				) return true;
				// 前の名前・式・型・宣言子を対象とする並びの開きを密着させる事の返戻（語の後はトークン間空白仕様 2.5 の規則で決める）
				if(!IsCurWord && DoesNextOpenTargetedList()) return false;
				break;
			case SpacingRule::ExceptionStar:
				// Python の例外グループの `except*` の密着と，後続の型との空白区切の判定 (`except* TypeError`)
				// 節の語と `*` を密着させる事の返戻
				if(CurNode == Syntax.GetChild(Parent, 0) && IsNextTokenRole(Role::AsteriskToken)) return false;
				// `*` の後に空白を置く事の返戻
				if(IsCurTokenRole(Role::AsteriskToken)) return true;
				break;
			case SpacingRule::PostfixPtr:
				// C# の後置のポインターの記号と型名又は語 (`delegate*`) の密着
				// 型に付く後置の記号の密着の返戻
				if((IsCurElement || Rules.IsFusionLetter(PrevChar)) && IsNext({ Role::AmpersandToken, Role::AsteriskToken })) return false;
				break;
			case SpacingRule::PtrDeclarator:
				if(!IsCurElement) {
					// 読み違えた展開の原文の隣接の返戻
					if(IsParent(Role::ArgSpread) && !Syntax.Is(Syntax.GetParentOf(Parent), Role::ValArg)) return !IsGlued;
					// `*` / `&` / `...` の各記号の直後を密着させる事の返戻
					if(IsCurNode(Role::OpenTailToken)) return false;
					// 無名の `_` 等も含め，名前へ融合するトークンの間の空白要の返戻
					return Rules.IsFusionAlnum(PrevChar) && (Rules.IsFusionAlnum(NextChar) || Rules.IsFusionNameStart(NextChar));
				}
				break;
			case SpacingRule::PrefixOperator:
				// 前置の演算の先頭の記号又は語と，其の後の被演算子・修飾の境界
				if(!IsCurElement && !CurIdx) {
					// Ruby の符号を数値で始まる式へ密着させると符号付の数値に為る為，空白で分離する
					// 数値の符号の分離の返戻
					if(
						IsParent(Role::SignedOperandHost) && (PrevChar == Rules.Operators.Minus.back() || PrevChar == Rules.Operators.Plus.back()) &&
						!CanAttachNumericSign(Syntax, Next)
					) return true;
					// 演算子のトークンが英字（語）で始まるなら空白要の返戻
					return Rules.IsFusionLetter(Syntax.GetFirstChar(CurNode));
				}
				break;
			case SpacingRule::PostfixOperator:
				// 後置の演算子へ密着させる事の返戻
				if(IsCurElement && !IsNextElement) return false;
				break;
			case SpacingRule::ConditionalColon:
				// PHP のエルビス演算子の一体の記号 `?`，`:` の密着と，其の他の境界の空白区切の返戻
				if(IsCur({ Role::ColonToken, Role::QuestionToken }) || IsNext({ Role::ColonToken, Role::QuestionToken })) {
					return !(IsCur({ Role::QuestionToken }) && IsNext({ Role::ColonToken }));
				}
				break;
			case SpacingRule::OptionalAndRange:
				// Swift の二重の省略可能型を含む，省略可能の記号・範囲演算子の密着（後続の語・本体の波括弧・代入は区切る）の返戻
				// 範囲の中で隣り合う構文の要素（右辺の属性と其の被演算子）は，範囲演算子に接しない為，属性の規則で区切る
				if(
					IsParent(Role::OptionalMarker) && (IsCur({ Role::CoalescingToken }) || IsNext({ Role::CoalescingToken })) ||
					IsNext({ Role::OptionalAccessToken, Role::QuestionToken }) ||
					IsCur({ Role::OptionalAccessToken, Role::QuestionToken }) && !IsNext({ Role::AssignmentToken, Role::OpeningBraceToken }) &&
					(IsNextElement || !Rules.IsFusionLetter(NextChar)) || IsParent(Role::RangeLike) && !(IsCurElement && IsNextElement)
				) return false;
				break;
			case SpacingRule::BinaryOperands:
				{
					// 条件の演算が直接のトークンに為るディレクティブの，見出・論理演算・前置否定の区切
					if(IsParent(Role::HardLineDirective)) {
						// 見出と中置の論理演算子を空白で区切る事の返戻
						if(!CurIdx || IsCur({ Role::LazyLogicalOperator }) || IsNext({ Role::LazyLogicalOperator })) return true;
						// 前置否定を被演算子へ密着させる事の返戻
						if(IsCur({ Role::ExclamationToken })) return false;
						break; // 呼出・括弧・区切の境界は各役割の規則へ渡し，無名の子を中置演算子と見做さない
					}
					// 畳込の省略記号は被演算子として扱い，演算子との境界を空白で区切る
					if(IsParent(Role::FoldExpr) && (IsCurTokenRole(Role::SpreadToken) || IsNextTokenRole(Role::SpreadToken))) {
						return !IsCurTokenRole(Role::OpeningParenToken) && !IsNextTokenRole(Role::ClosingParenToken) &&
						!IsNextTokenRole(Role::CommaToken);
					}
					// 幅の無い左辺を持つ二項式の境界は，投影した意味上の空白を優先し，其の他は右被演算子の前置単項として密着
					if(IsParent(Role::BinaryOperation)) {
						if(const NodeId FirstChild = GetFirstElement(Syntax, Parent); FirstChild != NoNode) {
							if((FirstChild == CurNode ? PrevEdge : State.Contexts[FirstChild].LastEdge).Leaf == NoNode) {
								// 幅の無い左辺の式に記録した意味上の空白の返戻
								return Boundary && Recorded == BoundaryKind::Spaced;
							}
							if(Syntax.Is(FirstChild, Role::OpenRangeOperand)) {
								// 終端の無い範囲を密着させる事の返戻
								if(
									const uint32_t RangeChildren = Syntax.GetChildCount(FirstChild);
									RangeChildren && Syntax.IsTokenRole(Syntax.GetChild(FirstChild, RangeChildren - 1), Role::OpenRangeToken)
								) return false;
							}
						}
					}
					// 要素の子の最初と最後の位置
					const uint32_t ChildCount = Syntax.GetChildCount(Parent);
					uint32_t FirstElement = 0, LastElement = ChildCount;
					while(FirstElement < ChildCount && !IsSyntaxElement(Syntax, Syntax.GetChild(Parent, FirstElement))) ++FirstElement;
					while(LastElement && !IsSyntaxElement(Syntax, Syntax.GetChild(Parent, LastElement - 1))) --LastElement;
					LastElement = LastElement ? LastElement - 1 : 0;
					// 関数の語の直後の仮引数の並びと被演算子を囲む括弧の内側を除く，中置演算子の被演算子の空白区切の返戻
					if(
						(
							!IsCurElement && CurIdx > FirstElement && CurIdx < LastElement && !IsCurNode(Role::SeparatorToken) &&
							!IsCurTokenRole(Role::OpeningParenToken) ||
							!IsNextElement && NextIdx > FirstElement && NextIdx < LastElement && !IsNextNode(Role::SeparatorToken) &&
							!IsNextTokenRole(Role::ClosingParenToken)
						) && !(IsNextElement && IsNextNode(Role::ParamContainer))
					) return true;
					break;
				}
			case SpacingRule::TagInterior:
				// HTML のタグの開閉の記号の内側は空白を置かないが `/>` の直前は１空白へ揃える事の返戻
				return IsNext({ Role::SelfClosingTagToken }) ||
				!IsCur({ Role::ClosingTagOpenToken, Role::LessThanToken }) && !IsNext({ Role::GreaterThanToken });
			case SpacingRule::TightAssignment:
				if(
					IsMacroLike ||
					(IsCurAssignment || IsNextAssignment) && IsParent(Role::EqualsTight) && !DoesFuseEquals(IsCurAssignment ? CurNode : Next)
				) {
					// `operator new` / `operator delete` 等の語の演算子の区切の返戻
					return IsParent(Role::OperatorName) && PrevChar && NextChar && Rules.IsFusionNameStart(PrevChar) &&
					Rules.IsFusionNameStart(NextChar);
				}
				break;
			case SpacingRule::DestructorName:
				// C# のファイナライザーの `~` を名前へ密着させる事の返戻
				if(IsCur({ Role::TildeToken })) return false;
				break;
			case SpacingRule::SpacedAssignment:
				// 代入の `=` の前後に空白を置く事の返戻
				if(
					(IsCurAssignment || IsNextAssignment) && (
						IsParent(Role::EqualsSpaced) || IsCurNode(Role::SpacedParamEquals) ||
						Syntax.Is(Syntax.GetPrevSibling(CurNode), Role::SpacedParamEquals)
					)
				) return true;
				break;
			case SpacingRule::AttachedSeparator:
				// 区切の記号を密着させる事の返戻
				// アノテーション・デコレーター・属性を始める `#` と，構文の最初の子の `@` を後の要素へ付ける規則は，構文上の役割を持たない不透明なトークン列に当てない（トークン間空白仕様 1.2, 2.5, 3.4）
				if(
					IsParent(Role::Compact) && (IsCurAssignment || IsNextAssignment) || !IsCurElement && Pair.IsCurAttached &&
					!(Owner.Facts.TokenSpacing == TokenSpacingMode::Punctuation && IsCurTokenRole(Role::HashToken)) ||
					!IsNextElement && Pair.IsFollowingAttached || IsParent(Role::ChannelType) && !IsCurElement && !IsNextElement ||
					IsParent(Role::BracketedType) && IsCur({ Role::ClosingSquareToken }) ||
					IsParent(Role::AngleBracketList) && (IsCur({ Role::LessThanToken }) || IsNext({ Role::GreaterThanToken })) ||
					IsParent(Role::AngleBracketHost) &&
					(IsCur({ Role::LessThanToken }) || IsNext({ Role::GreaterThanToken, Role::LessThanToken })) ||
					Owner.Facts.TokenSpacing != TokenSpacingMode::Punctuation && IsNextElement && !CurIdx && IsCur({ Role::AtToken }) ||
					(IsParent(Role::Arg) || IsParent(Role::Param)) && IsNext({ Role::SpreadToken }) ||
					IsParent(Role::KeyPath) && IsCur({ Role::BackslashToken }) || IsParent(Role::RefAssignment) && IsCur({ Role::AmpersandToken })
				) return false;
				break;
			case SpacingRule::AfterSeparator:
				if(IsCur({ Role::ColonToken, Role::CommaToken, Role::StmtTerminatorToken })) {
					// 閉括弧・同じトークン以外が続く場合の空白要の返戻
					return !DoesNextStartAs(Role::ClosingParenLead) && !DoesNextStartAs(Role::ClosingSquareLead) && !(
						IsCurTokenRole(Role::ColonToken) ?
						DoesNextStartAs(Role::ClosingBraceLead) ||
						IsParent(Role::StyleLexeme) && IsParent(Role::TypedDecl) && DoesNextStartAs(Role::StmtTerminatorLead) :
						DoesNextStartAs(Role::StmtTerminatorLead)
					) && !(DoesNextStartAs(Role::PipeLead) && IsParent(Role::PipeParamList));
				}
				break;
			case SpacingRule::BraceInterior:
				// 前のトークンが `{` 又は後のトークンが `}` の共通の分岐
				if(
					const bool IsCurOpen = IsCur({ Role::OpeningBraceToken }), IsNextClose = IsNext({ Role::ClosingBraceToken });
					IsCurOpen || IsNextClose
				) {
					// 空白を置かない波括弧の返戻
					if(IsParent(Role::SpacelessBrace) || IsCurOpen && IsNextClose) return false;
					// `{ ... }` の内側に空白を置く波括弧の返戻
					if(
						IsParent(Role::AttachedNamespaceImport) || IsParent(Role::ObjectLike) || IsParent(Role::IndentContainer) ||
						IsParent(Role::SwitchBodyLayout) || IsParent(Role::LambdaLiteral) || IsParent(Role::MacroRuleDef) ||
						Owner.Facts.TokenSpacing != TokenSpacingMode::None
					) return true;
				}
				break;
			case SpacingRule::PipeDelimiter:
				// 仮引数を囲む `|` と CSS の名前空間の区切 `|` を密着させる事の返戻
				if(
					(IsParent(Role::PipeParamList) || IsParent(Role::AttachedSelectorNamespace)) &&
					(IsCur({ Role::PipeToken }) || IsNext({ Role::PipeToken }))
				) return false;
				break;
			case SpacingRule::BeforeColon:
				if(IsNext({ Role::ColonToken })) {
					// `:` の前は制御文用・中置演算子・通常のコロン・節の先頭の直後以外で空白を置く事の返戻
					return !(
						IsParent(Role::ColonControl) || IsParent(Role::InfixOperator) || IsParent(Role::NormColon) ||
						Owner.Facts.TokenSpacing == TokenSpacingMode::Punctuation || IsCurElement && IsCurNode(Role::SectionHeader)
					);
				}
				break;
			case SpacingRule::KeywordAndInt:
				if(
					!IsCurElement && HasSingleTokenRole(State, CurNode, Role::CaseKeyword) && IsNext({ Role::DotToken }) ||
					IsCurElement && IsCurNode(Role::NamedKeyword) && (IsNext({ Role::DotToken }) || DoesNextStartAs(Role::OpeningParenLead))
				) return true;
				break;
			case SpacingRule::MemberAccess:
				// メンバーの参照とラムダの仮引数の並びを密着させる事の返戻
				if(
					IsCur({ Role::DotToken, Role::OptionalAccessToken, Role::SafeAccessToken }) ||
					IsNext({ Role::DotToken, Role::OptionalAccessToken, Role::SafeAccessToken }) ||
					IsNextElement && (NextChar == MemberAccess && IsParent(Role::Member) || IsNextNode(Role::OptionalChain)) ||
					IsCurElement && (DoesPrevEndAsAccess || IsCurNode(Role::OptionalChain)) ||
					IsParent(Role::AttachedArrowLambda) && IsCur({ Role::RightArrowToken }) && DoesNextStartAs(Role::OpeningParenLead)
				) return false;
				break;
			case SpacingRule::ArrowOperator:
				// メンバー参照でない矢印の演算子の前後へ空白を置く事の返戻
				if(
					IsCur({ Role::FatArrowToken, Role::OptionalArrowToken, Role::RightArrowToken }) ||
					IsNext({ Role::FatArrowToken, Role::OptionalArrowToken, Role::RightArrowToken })
				) return !IsParent(Role::Member);
				break;
			case SpacingRule::TypeBody:
				// Go の型本体はメンバーの有無に依らず語と開きを空白で区切る事の返戻
				if(DoesNextStartAs(Role::OpeningBraceLead)) return true;
				break;
			case SpacingRule::BodyBrace:
				// 密着させる親は先に処理済の為，残る `{` の前に空白を置く事の返戻
				if(IsNext({ Role::OpeningBraceToken })) return true;
				break;
			case SpacingRule::ValCall:
				// 呼出の対象の要素と，記号で綴る宣言の名前（Swift の `func ==(`）は，続く括弧へ密着させる（トークン間空白仕様 2.4）
				if(
					(IsCurElement || CurNode == Syntax.GetFieldChild(Parent, ChildRole::Name)) &&
					IsNext({ Role::OpeningBracketToken, Role::OpeningParenToken })
				// 組の返戻に続く括弧の空白の返戻
				) return IsNextTokenRole(Role::OpeningParenToken) && IsParent(Role::ReturnTuple) && DoesPrevEndAs(Role::ClosingParenTail);
				break;
			case SpacingRule::TypeQuery:
				// C# の型演算子 `typeof` と，全言語の `sizeof` の開始の括弧への密着の返戻
				if(DoesNextStartAs(Role::OpeningParenLead)) return false;
				break;
			case SpacingRule::DeclParen:
				// Go の一括宣言の括弧 (`const (`) を語から空白で区切る事の返戻
				if(DoesNextStartAs(Role::OpeningParenLead)) return true;
				break;
			case SpacingRule::KeywordParen:
				// 語と後続の括弧の規則（トークン間空白仕様 2.5）は，不透明なトークン列の後続の囲みの境界に当てない（トークン間空白仕様 1.2，3.4）
				if(
					!IsCurElement && (DoesNextStartAs(Role::OpeningParenLead) || DoesNextStartAs(Role::OpeningSquareLead)) &&
					!(Owner.Facts.TokenSpacing == TokenSpacingMode::Punctuation && IsNextElement)
				) {
					// 記号の後の括弧は，構文を始める記号（前置の記号・属性を始める記号）と其の構文の開括弧，角括弧の閉じと同じ構文の次の角括弧（次元・添字の並び）だけを密着させ，他は第４段階で区切る（トークン間空白仕様 1.2, 2.1, 2.4, 2.5）
					if(!IsIdentifierChar(PrevChar)) {
						// 構文を始める記号と其の構文の開括弧，次元・添字の角括弧の並びの密着の返戻
						if(!IsNextElement && (!CurIdx || IsCurTokenRole(Role::ClosingSquareToken) && DoesNextStartAs(Role::OpeningSquareLead))) {
							return false;
						}
						break;
					}
					const bool IsControlKeyword = IsCurNode(Role::ControlKeyword) ||
					IsParent(Role::ConstantCondHost) && HasSingleTokenRole(State, CurNode, Role::ConstantConditionKeyword);
					// 語と後続の括弧の空白の返戻（後続の値は区切り，語の構文が語の直後に置く括弧は密着させる）
					return HasSingleTokenRole(State, CurNode, Role::FunctionKeyword) && IsParent(Role::MethodDecl) || IsParent(Role::ExportDecl) ||
					IsControlKeyword && (IsNextElement && IsNextNode(Role::PatternKind) || Rules.HasBareControlHeader) ||
					IsNextElement && IsNextNode(Role::ArgSeq) && DoesNextStartAs(Role::OpeningSquareLead) || !IsControlKeyword && !(
						IsParent(Role::ValJump) && !IsParent(Role::ValTakingJump) && IsNextElement && IsNextNode(Role::ArgSeq) &&
						!IsSyntaxElement(Syntax, Syntax.GetChild(Next, 0))
					) && (
						// 値・パターンを取る語と構築の語は括弧で始まる値と空白で区切る（条件を括弧で包む言語で本体を持つ文の先頭の語の括弧は見出として密着，トークン間空白仕様 2.5）
						IsCurNode(Role::SpaceKeyword) || IsCurNode(Role::ValTakingJump) ||
						HasSingleTokenRole(State, CurNode, Role::ConstructionKeyword) ||
						IsParent(Role::ArrowFunctionNode) && HasSingleTokenRole(State, CurNode, Role::AsyncKeyword) ||
						HasSingleTokenRole(State, CurNode, Role::ReadonlyKeyword) || HasSingleTokenRole(State, CurNode, Role::CaseKeyword) ||
						IsNextElement && (IsNextNode(Role::ValParens) || IsNextNode(Role::TupleVal)) &&
						(CurIdx || Rules.HasBareControlHeader || Syntax.GetFieldChild(Parent, ChildRole::Body) == NoNode) || IsNextElement && !(
							IsNextNode(Role::AttachParen) &&
							!(IsNextNode(Role::BareCallArgs) && IsSyntaxElement(Syntax, Syntax.GetChild(Next, 0)) && !IsGlued)
						) && !IsNextNode(Role::AttachBracket) && !IsParent(Role::BracketedType)
					);
				}
				break;
			case SpacingRule::Count:
				break;
			}
		}
		// 残る通常の境界の空白の返戻（トークン間空白仕様 1.2 の第４段階）
		return true;
	}
} // namespace Core
