#include "SourceProjector.hpp"
#include "BodyStructure.hpp"
#include "ControlFlow.hpp"
#include "DocCommentReader.hpp"
#include "SignatureExtractor.hpp"
#include "SyntaxGeneration.hpp"
#include "../Profile/GrammarProfile.hpp"
#include "../Profile/ReadingRules.hpp"
#include "../Profile/ReferenceProjection.hpp"
#include "../Util/CharClass.hpp"
#include "../Util/CommentNormalizer.hpp"
#include "../Util/FormatLimitExceeded.hpp"
#include "../Util/HtmlTag.hpp"
#include "../Util/LayoutTypes.hpp"
#include "../Util/LineSplice.hpp"
#include "../Util/MarkupReferences.hpp"
#include "../Util/ParseAdapter.hpp"
#include "../Util/ParserAllocator.hpp"
#include "../Util/SyntaxParser.hpp"
#include "../Util/TextEdit.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <memory_resource>
#include <numeric>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Core {
	/**
	 * 投影と正規化で追加したドキュメント化対象の登録関数
	 * 追加したノード数 N と定義の判定費用の合計 Q に対し償却 O(N + Q)
	 * @throws std::bad_alloc 登録に必要なメモリーを確保出来ない場合
	 * @throws std::length_error 定義の数が格納先の上限を超える場合
	 */
	void ProjectionResult::RegisterDocSites() {
		// 原文の定義のアンカーは移譲済の為，正規化の後は生成した定義だけを追加する
		for(; RegisteredCount < Syntax.GetNodeCount(); ++RegisteredCount) {
			const NodeId Id = static_cast<NodeId>(RegisteredCount);
			if(!Syntax.IsRemovedNode(Id) && SignatureExtractor::GetDocumentationFact(Syntax, Id).IsDocumentable) {
				Comments.AddDocSite({Id, &Syntax.GetRules().Notation});
			}
		}
		// 終了
		return;
	}

	namespace {
		/**
		 * 隣り合うトークンを空白無で繋ぐとトークンの区切が変わるかの判定関数（トークン間空白仕様 1.2 の第３段階）
		 * 点が前の整数又は後の数字へ吸収される組と，左の綴りと右の先頭の字が文法の演算子のトークンを成す組（最長一致）と，前置の記号と後の字がコメントの開始記号を成す組を融合とする
		 * 連続する演算子の字を１つの演算子として読む文法では，点の並びも融合とする
		 * 整数の後の点は，文法の数値の読方（小数部を省く数値を読むか）に従って融合を決める
		 * 文法が文脈で字毎に読む型引数の閉じの山括弧・省略可能の記号・省略可能の記号に続く参照の `::`・型注釈のコロン・タグの記号・仮引数を囲む縦線・参照の重なりの組は融合としない
		 * 前後の部分木の端迄の深さ D と演算子のトークンの最大長 K に対し O(D + K)
		 * @param Syntax 構文モデル
		 * @param Before 前の子（最後の葉を照合する）
		 * @param After 後の子（最初の葉を照合する）
		 * @param IsFollowerGlued 後の子の次の兄弟が後の子へ原文で密着して居るか
		 * @return 融合するなら `true`
		 */
		bool CanFuseAdjacentTokens(const SyntaxModel &Syntax, NodeId Before, NodeId After, const bool IsFollowerGlued) {
			// 前の部分木の最後の葉と後の部分木の最初の葉
			while(Before < Syntax.GetNodeCount() && !Syntax.GetNode(Before).Children.empty()) {
				Before = Syntax.GetNode(Before).Children.back();
			}
			const NodeId Head = After;
			while(After < Syntax.GetNodeCount() && !Syntax.GetNode(After).Children.empty()) After = Syntax.GetNode(After).Children.front();
			const SyntaxRules &Rules = Syntax.GetRules();
			const std::string_view Left = Syntax.GetLexemeOf(Before), Right = Syntax.GetLexemeOf(After);
			// 綴りの無い葉と，文脈で字毎に読む記号の組の返戻
			if(
				Left.empty() || Right.empty() || Syntax.IsTokenRole(After, Role::GreaterThanToken) && (
					Syntax.Is(Syntax.GetParentOf(After), Role::AngleBracketList) || Syntax.Is(Syntax.GetParentOf(After), Role::AngleBracketHost)
				) || (Syntax.IsTokenRole(Before, Role::QuestionToken) || Syntax.Is(Before, Role::OptionalMarker)) && (
					Syntax.IsTokenRole(After, Role::DoubleColonToken) || Syntax.IsTokenRole(After, Role::QuestionLead) ||
					Syntax.Is(Syntax.GetParentOf(After), Role::TypeAnnotation)
				) || Syntax.GetParentOf(Before) == Syntax.GetParentOf(After) && Syntax.Is(Syntax.GetParentOf(After), Role::TagSyntax) ||
				Syntax.IsTokenRole(Before, Role::PipeToken) && Syntax.IsTokenRole(After, Role::PipeToken) &&
				Syntax.Is(Syntax.GetParentOf(Before), Role::PipeParamList)
			) return false;
			// 前置の `&` の重なりの融合（`&&` を参照の重なりへ分けて読む文法は融合しない）の返戻
			if(
				Syntax.IsTokenRole(Before, Role::AmpersandToken) && Syntax.IsTokenRole(After, Role::AmpersandToken) &&
				Syntax.GetPrevSibling(Before) == NoNode && Syntax.GetParentOf(Head) == Syntax.GetParentOf(Before)
			) return Rules.FusedPrefixPairs.contains("&&");
			// 前置の記号と後の字がコメントを開く融合の返戻（二項の演算子は両側を規則で区切る）
			if(
				const char Pair[]{Left.back(), Right.front()};
				Syntax.GetPrevSibling(Before) == NoNode && Syntax.GetParentOf(Head) == Syntax.GetParentOf(Before) &&
				Rules.Notation.IsAvailable(CommentNotation::SlashLine) &&
				CommentRepository::GetOpenerOf(CommentNotation::SlashLine) == std::string_view(Pair, 2)
			) return true;
			// 後置の利用者定義・範囲の演算子と開き括弧の融合（前後の空白で前置・中置・後置を読み分ける文法は，間の空白を除くと中置の演算子と読む）の返戻
			if(
				Syntax.GetPrevSibling(Before) != NoNode && Syntax.GetNextSibling(Before) == NoNode &&
				(Syntax.Is(Before, Role::UserDefinedOperator) || Syntax.IsTokenRole(Before, Role::OpenRangeToken)) &&
				(Syntax.IsTokenRole(After, Role::OpeningParenToken) || Syntax.IsTokenRole(After, Role::OpeningBracketToken))
			) return Rules.DoesInfixFuseWithPrefix;
			// 点と数字の融合（整数部を省く数値を読む文法）の返戻
			if(Syntax.IsTokenRole(Before, Role::DotToken) && std::isdigit(static_cast<unsigned char>(Right.front()))) {
				return Rules.HasLeadingDotNumber;
			}
			// 整数と点の融合の返戻
			if(
				Syntax.IsTokenRole(After, Role::DotToken) && std::ranges::all_of(
					Left,
					// 数字又は桁区切の字の照合
					[&Rules](const unsigned char Char) -> bool {
						// １０進の数字か桁の区切かの返戻
						return std::isdigit(Char) || Char == Rules.DigitSeparator;
					}
				)
			) {
				const NodeId Following = Head == After ? Syntax.GetNextSibling(After) : NoNode;
				const unsigned char Next = Following == NoNode ? '\0' : Syntax.GetFirstChar(Following);
				// 小数部を省く数値を読む文法，点の後の名前・点・下線を除いて小数部を省く数値を読む文法，数字が続く場合の融合の返戻
				return Rules.DoesIntFuseWithDot || Rules.DoesIntDotFuseUnlessNameFollows &&
				!(IsFollowerGlued && (Rules.IsFusionNameStart(Next) || Syntax.IsTokenRole(Following, Role::DotToken))) ||
				IsFollowerGlued && std::isdigit(Next);
			}
			// 演算子の字かの判定
			const auto IsOperatorChar = [&Rules](const char Char) -> bool {
				// 演算子の融合に関わる字かメンバー参照の点の返戻
				return Rules.Operators.MemberAccess.find(Char) != std::string_view::npos ||
				Rules.CanFuseOperatorChar(static_cast<unsigned char>(Char));
			};
			char Joined[8]{};
			// 演算子の字だけの綴りでない組の返戻
			if(Left.size() >= sizeof(Joined) || !std::ranges::all_of(Left, IsOperatorChar)) return false;
			std::ranges::copy(Left, Joined);
			for(size_t Size = 1; Size <= Right.size() && Left.size() + Size < sizeof(Joined) && IsOperatorChar(Right[Size - 1]); ++Size) {
				Joined[Left.size() + Size - 1] = Right[Size - 1];
				// 演算子のトークンに為る組の返戻
				if(Rules.GetTokenDef(std::string_view(Joined, Left.size() + Size))) return true;
			}
			// 連続する演算子の字を１つの演算子として読む文法の，点の並びの融合の返戻
			return Rules.DoesInfixFuseWithPrefix && Rules.CanFuseRangePair(Left.back(), Right.front());
		}
	} // namespace

	/**
	 * 入力の参照先を解決するコンストラクター
	 * @param Profile 標準対象と語の入力定義
	 * @param Syntax 投影結果の格納先
	 */
	ReferenceProjection::ReferenceProjection(const GrammarProfile &Profile, SyntaxModel &Syntax) : ControlFlow(Syntax),
	Profile(Profile),
	Projected(Syntax) {}

	/**
	 * 明示的なインポートの末尾名又は別名の収集関数
	 * 同じ名前を供給する既知のインポートと，別の供給元の導入を区別する
	 * インポート項目数 N，修飾名の総トークン長 B と接頭辞のコピー量 P，未訪問の祖先の延探索量 D に対し O(N + B + P + D)
	 * @param Import インポートの宣言
	 * @param IsCustom 走査中の祖先の事実から独自定義を判定する関数
	 * @param Names 同じ範囲の呼出先を隠す導入名の表
	 * @throws std::bad_alloc 作業列又は名前の表のメモリーを確保出来ない場合
	 * @throws std::length_error 修飾名又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void ReferenceProjection::CollectImportedPaths(
		const NodeId Import,
		const std::function<bool(NodeId)> &IsCustom,
		CallableNames &Names
	) const {
		// インポート項目と，外側のグループが共有する修飾名の収集
		if(const NodeId Src = Syntax.GetFieldChild(Import, ChildRole::Path); Src != NoNode) {
			const std::unordered_map<std::string_view, std::string_view> &Prefixes = Syntax.GetRules().StandardImportPrefixes;
			const std::string Path = Syntax.GetText(Src);
			// 確認した標準の供給元だけから，既存の登録名を導入する
			if(
				const std::unordered_map<std::string_view, std::string_view>::const_iterator Prefix = Prefixes.find(Path);
				Prefix != Prefixes.end()
			) {
				for(const std::string_view Target : Syntax.GetRules().Words[static_cast<size_t>(Word::TerminatingCall)]) {
					if(!Target.starts_with(Prefix->second)) continue;
					const std::unordered_map<std::string_view, std::string_view> &Headers = Syntax.GetRules().StandardCallHeaders;
					if(
						const std::unordered_map<std::string_view, std::string_view>::const_iterator Header = Headers.find(Target);
						Header != Headers.end() && Header->second != Path
					) continue;
					const NodeId Alias = Syntax.GetFieldChild(Import, ChildRole::Name);
					if(Syntax.IsWord(Alias, Word::DiscardName)) continue;
					const bool IsWildcard = Syntax.IsWord(Alias, Word::WildcardImportAlias);
					// 範囲へ直に導入する名前は，供給元の修飾を除いて読む
					const std::string_view Local = IsWildcard ? Target.substr(Prefix->second.size()) : Target;
					const size_t End = Local.find(Syntax.GetRules().ImportPathSeparator);
					if(Prefix->second.empty() && End != std::string_view::npos) continue;
					const std::string Head = Alias == NoNode || IsWildcard ? std::string(Local.substr(0, End)) : Syntax.GetText(Alias);
					if(const uint32_t Idx = Syntax.FindCmpName(Head); Idx) {
						Names[Idx].push_back(
							{
								.Name = Alias == NoNode ? Src : Alias,
								.Member = End == std::string_view::npos ? std::string() : std::string(Local.substr(End)),
								.Target = std::string(Target),
								.IsTerminatingImport = true,
								.IsSequential = true
							}
						);
					}
				}
			}
			// 供給元のパスをローカルの導入名にしない事の返戻
			return;
		}
		const bool HasNamespaceImports = Syntax.GetRules().HasNamespaceFunctionImports;
		const std::string_view ScopeDelimiter = Syntax.GetRules().ImportPathSeparator; // グループの供給元と項目を繋ぐ区切
		const std::string_view NameDelimiters = HasNamespaceImports ? ".:\\" : ".:";
		NodeId Path = Syntax.GetFieldChild(Import, ChildRole::ArgField), Alias = Syntax.GetFieldChild(Import, ChildRole::Name);
		const NodeId Wildcard = Syntax.GetFirstNamedChildWithRole(Import, Role::ImportWildcard);
		if(Alias == NoNode && (Syntax.Is(Import, Role::ImportAliasOnly) || Wildcard != NoNode)) {
			// 静的インポートはメソッド名を，通常のインポートは供給元の型名を導入する
			const std::vector<std::string_view> &Modifiers = Syntax.GetRules().MemberTypeModifiers;
			const bool IsStatic = Core::SyntaxModel::HasChildMatching(
				Syntax,
				Import,
				[&](const NodeId Child) -> bool {
					// 静的な導入の指定かの返戻
					return !Syntax.IsNamed(Child) && std::ranges::find(Modifiers, std::string_view(Syntax.GetText(Child))) != Modifiers.end();
				}
			);
			// 対象を解決出来ない範囲全体のインポートの終了
			if(Wildcard != NoNode && !IsStatic) return;
			const NodeId Src =
			Path != NoNode ? Path : Wildcard != NoNode ? Syntax.GetPrevNamedSibling(Wildcard) : Syntax.GetLastNamedChild(Import);
			const std::string Prefix = Syntax.GetText(Src) + ".";
			for(
				const std::string_view Target :
				Syntax.GetRules().Words[static_cast<size_t>(IsStatic ? Word::TerminatingCall : Word::TerminatingImport)]
			) {
				if(!Target.starts_with(Prefix)) continue;
				if(const uint32_t Idx = Syntax.FindCmpName(Target.substr(Prefix.size())); Idx) {
					Names[Idx].push_back(
						{
							.Name = Src,
							.Target = std::string(Target),
							.IsTerminatingImport = true,
							.IsScopeWide = true,
							.SrcRoot = Syntax.GetFirstEdge(Src).Leaf,
							.IsCustomDefinition = IsCustom(Src)
						}
					);
				}
			}
			// 通常の単独名の導入へ重ねない事の返戻
			return;
		}
		// 単独の名前を導入しない範囲全体のインポートの終了
		if(
			Syntax.Is(Import, Role::ImportRequiresKind) && !Syntax.Is(Import, Role::ImportPathGroup) &&
			!Core::SyntaxModel::HasChildMatching(
				Syntax,
				Import,
				[&](const NodeId Child) -> bool {
					// 単独の名前の種別を指定する語かの返戻
					return Syntax.Is(Child, Role::ImportKindMarker);
				}
			) || Syntax.Is(Import, Role::ScopeImport) && Core::SyntaxModel::HasChildMatching(
				Syntax,
				Import,
				[&](const NodeId Child) -> bool {
					// 範囲全体の名前を取り込む語かの返戻
					return Syntax.Is(Child, Role::ImportAllNamesMarker);
				}
			)
		) return;
		if(const NodeId Wrapper = Syntax.GetFirstNamedChildWithRole(Import, Role::ImportAlias); Wrapper != NoNode) {
			Alias = Syntax.GetNamedChild(Wrapper, 0);
			Path = Syntax.GetPrevNamedSibling(Wrapper);
		}
		if(Syntax.Is(Import, Role::ImportPathGroup)) Path = Import;
		else if(Path == NoNode) Path = Syntax.GetLastNamedChild(Import);
		// 全項目の指定は明示的な単独の導入名を持たない
		// 明示名の無いインポートの終了
		if(Wildcard != NoNode) return;
		// インポートの修飾名を辿る経路
		struct ImportPath {
			NodeId Node; // インポートの項目
			std::string Prefix; // グループが共有する修飾の接頭辞
			NodeId Root; // 最外の供給元の修飾名
			bool IsFunction; // 関数を導入する項目か
		};
		std::vector<ImportPath> Pending{{Path, {}, NoNode, !HasNamespaceImports}};
		while(!Pending.empty()) {
			const ImportPath Cur = std::move(Pending.back());
			Pending.pop_back();
			if(Syntax.Is(Cur.Node, Role::ImportWildcard)) continue;
			NodeId Kind = HasNamespaceImports ? Syntax.GetFieldChild(Cur.Node, ChildRole::Type) : NoNode;
			if(HasNamespaceImports && Kind == NoNode && Syntax.Is(Cur.Node, Role::ImportedPathBinding)) {
				// カンマ形式の共有種別は最初の項目に属し，グループ内の個別指定は共有しない
				if(const NodeId First = Syntax.GetFirstNamedChildWithRole(Cur.Node, Role::ImportPathItem); First != NoNode) {
					Kind = Syntax.GetFieldChild(First, ChildRole::Type);
				}
			}
			const bool IsFunction = Kind == NoNode ? Cur.IsFunction : Syntax.Is(Kind, Role::ImportKindMarker);
			if(Syntax.Is(Cur.Node, Role::ImportPathGroup)) {
				std::string Prefix = Cur.Prefix;
				NodeId Root = Cur.Root;
				if(const NodeId Shared = Syntax.GetFieldChild(Cur.Node, ChildRole::Path); Shared != NoNode) {
					Prefix += Syntax.GetText(Shared);
					Prefix += ScopeDelimiter;
					if(Root == NoNode) Root = Shared;
				}
				for(const NodeId Child : Syntax.GetChildrenOf(Cur.Node)) {
					if(!Syntax.IsNamed(Child) || Syntax.HasField(Child, ChildRole::Path)) continue;
					Pending.push_back({Child, Prefix, Root, IsFunction});
				}
				continue;
			}
			if(!IsFunction) continue;
			const NodeId LocalAlias = Syntax.GetFieldChild(Cur.Node, ChildRole::Alias);
			const NodeId ItemPath = Syntax.GetFieldChild(Cur.Node, ChildRole::Path);
			const NodeId Target = Syntax.Is(Cur.Node, Role::ImportPathItem) ? ItemPath : LocalAlias == NoNode ? Cur.Node : ItemPath;
			const NodeId Name = LocalAlias != NoNode ? LocalAlias : Alias != NoNode ? Alias : Syntax.GetLastEdge(Target).Leaf;
			const bool IsSelfImport = Syntax.Is(Target, Role::ImportSelfName) && !Cur.Prefix.empty();
			std::string Qualified =
			IsSelfImport ? Cur.Prefix.substr(0, Cur.Prefix.size() - ScopeDelimiter.size()) : Cur.Prefix + Syntax.GetText(Target);
			if(HasNamespaceImports && !Qualified.starts_with(ScopeDelimiter)) Qualified.insert(0, ScopeDelimiter);
			// 逐語に保持した修飾名の葉の，投影済の比較名からの末尾の導入名の読取
			std::string Spelling;
			if(IsSelfImport && LocalAlias == NoNode) Spelling = Qualified;
			else {
				if(!Syntax.IsAny(Name, {Role::NameToken, Role::NamespaceName, Role::TypeName})) continue;
				Spelling = Syntax.GetCmpName(Name);
			}
			if(Syntax.GetRules().AreFunctionNamesCaseInsensitive) ToLowerAscii(Spelling);
			std::string_view Introduced = Spelling;
			if(const size_t Separator = Introduced.find_last_of(NameDelimiters); Separator != std::string_view::npos) {
				Introduced.remove_prefix(Separator + 1);
			}
			if(
				const std::string_view Quote = Syntax.GetRules().BindingNameQuote;
				!Quote.empty() && Introduced.starts_with(Quote) && Introduced.ends_with(Quote)
			) Introduced = Introduced.substr(Quote.size(), Introduced.size() - (Quote.size() << 1));
			const uint32_t Idx = Syntax.FindCmpName(Introduced);
			if(!Idx) continue;
			const size_t Separator = Qualified.find_last_of(NameDelimiters);
			const bool IsSameName = Introduced == std::string_view(Qualified).substr(Separator == std::string::npos ? 0 : Separator + 1);
			const bool IsTerminatingImport = (IsSameName || HasNamespaceImports) && Profile.IsSpelling(Qualified, Word::TerminatingImport);
			const std::optional<Word> ImportedType = IsSameName ? StandardResultType(Profile.ReadResultMeanings(Qualified)) : std::nullopt;
			const CalleeSummary Source = GetCalleeSummary(Cur.Root == NoNode ? Target : Cur.Root);
			Names[Idx].push_back(
				{
					.Name = Name,
					.Target = Qualified,
					.IsTerminatingImport = IsTerminatingImport,
					.IsScopeWide = Syntax.GetNode(Import).Kind.Def->Bindings.IsStaticItem,
					.SrcRoot = !HasNamespaceImports && (IsTerminatingImport || ImportedType || !Syntax.GetRules().StandardImportPrefixes.empty()) ?
					Source.Head :
					NoNode,
					.ImportedResultType = ImportedType,
					.IsCustomDefinition = IsCustom(Name),
					.IsUncertain = Source.HasMacroBinding,
					.IsSequential = !Syntax.GetRules().StandardImportPrefixes.empty()
				}
			);
		}
		// 終了
		return;
	}

	/**
	 * インポートの供給元と戻値型を確定する関数
	 * ノード数 N とインポートの読取費用 B に対し O(N + B)
	 * @throws std::bad_alloc インポートの事実を確保出来ない場合
	 * @throws std::length_error 文字列又は作業列の長さが格納先の上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	void ReferenceProjection::RecordImports() {
		// 名前の無い場合も含む，有効範囲毎の名前の共有
		std::unordered_map<NodeId, NodeId> ScopeNames;
		const auto ScopeName = [&](const NodeId Scope) -> NodeId {
			// 未収集の有効範囲からの名前の取得
			const auto [Found, IsNew] = ScopeNames.try_emplace(Scope, NoNode);
			if(IsNew) Found->second = Syntax.GetFieldChild(Scope, ChildRole::Name);
			// 共有した名前の返戻
			return Found->second;
		};
		CallableIndex Guards; // 再定義を囲む条件付の実行範囲の控え
		const bool HasAttributeTypes = !Syntax.GetRules().GetSpelling(Word::AttributeTypeSuffix).empty();
		std::vector<NodeId> Attributes; // 名前が型を指す属性
		// インポートの供給元の収集
		for(NodeId Node = 0; Node < Syntax.GetNodeCount(); ++Node) {
			if(HasAttributeTypes) {
				if(Syntax.Is(Node, Role::ContractAttribute)) Attributes.push_back(Node);
				else if(Syntax.Is(Node, Role::Namespace)) UnitNamespace = Node;
				else if(Syntax.Is(Node, Role::ImportAliasOnly) && Syntax.GetFieldChild(Node, ChildRole::Name) == NoNode) {
					TypeImports[GetScopeOf(Node)].push_back(Node);
				}
			}
			if(Syntax.Is(Node, Role::ImportedPathBinding)) {
				CollectImportedPaths(
					Node,
					[](const NodeId) -> bool {
						return false;
					},
					Projected.ProjectedImports[Node]
				);
			} else if(Syntax.Is(Node, Role::CallNode) && Syntax.IsWord(GetCallTarget(Node), Word::MethodDefinitionCall)) {
				// 動的なメソッドの導入は，静的に読める名前だけを未確定な供給元として残す
				const NodeId Args = Syntax.GetFieldChild(Node, ChildRole::Args);
				const NodeId Name = Syntax.GetNamedChild(Args, 0);
				if(Name == NoNode) continue;
				std::string Text = Syntax.GetText(Name);
				const bool IsStatic = Syntax.Is(Name, Role::InternedTag);
				if(Text.starts_with(":")) Text.erase(0, 1);
				if(Text.size() > 1 && (Text.front() == '\'' || Text.front() == '"') && Text.front() == Text.back()) {
					Text = Text.substr(1, Text.size() - 2);
				}
				// 計算した名前の定義は，影響し得る全ての標準名を未確定にする
				for(const auto &[Local, Target] : Syntax.GetRules().ImplicitBindingTargets) {
					if(IsStatic && Local != Text) continue;
					if(const uint32_t Found = Syntax.FindCmpName(Local); Found) {
						Projected.ProjectedImports[Node][Found].push_back({.Name = Name, .IsScopeWide = true, .IsUncertain = true});
					}
				}
			} else if(Syntax.Is(Node, Role::ImportedMemberBinding) || Syntax.Is(Node, Role::ImportedModuleBinding)) {
				CallableNames &Imports = Projected.ProjectedImports[Node];
				const bool IsMember = Syntax.Is(Node, Role::ImportedMemberBinding);
				const std::string Prefix = IsMember ? Syntax.GetText(Syntax.GetNamedChild(Node, 0)) : std::string();
				for(const NodeId Item : Syntax.GetChildrenOf(Node)) {
					if(!Syntax.HasField(Item, ChildRole::Name)) continue;
					const NodeId Alias = Syntax.GetFieldChild(Item, ChildRole::Alias);
					const NodeId Original = Syntax.GetFirstEdge(Alias == NoNode ? Item : Syntax.GetFieldChild(Item, ChildRole::Name)).Leaf;
					const NodeId Name = Alias == NoNode ? Original : Alias;
					const std::string Target = IsMember ?
					Prefix + "." + Syntax.GetText(Original) :
					Syntax.GetText(Alias == NoNode ? Original : Syntax.GetFieldChild(Item, ChildRole::Name));
					const bool IsSame = Syntax.GetCmpNameIdx(Name) == Syntax.GetCmpNameIdx(Original);
					const std::optional<Word> Type = IsMember && IsSame ? StandardResultType(Profile.ReadResultMeanings(Target)) : std::nullopt;
					Imports[Syntax.GetCmpNameIdx(Name)].push_back(
						{
							.Name = Name,
							.Target = Target,
							.IsModuleImport = !IsMember && IsSame,
							.IsTerminatingImport = IsMember && IsSame && Profile.IsSpelling(Target, Word::TerminatingImport),
							.SrcRoot = Type ? Syntax.GetFirstEdge(Syntax.GetNamedChild(Node, 0)).Leaf : NoNode,
							.ImportedResultType = Type,
							.IsValueImport = IsMember
						}
					);
				}
			}
			// 標準の供給元を開き直す定義も，暗黙名と修飾名が共有するメンバーの変更へ投影する
			if(
				const KindDef *const Def = Syntax.GetDefOf(Node);
				!Syntax.GetRules().ImplicitBindingTargets.empty() &&
				(Syntax.Is(Node, Role::FunctionScope) || Def && Def->Bindings.ValueInput == ChildRole::Alias)
			) {
				const NodeId Name = Syntax.GetFieldChild(Node, ChildRole::Name);
				const size_t Limit = Syntax.GetRules().WordMaxLengths[static_cast<size_t>(Word::TerminatingCall)];
				if(Name == NoNode || GetCalleeSummary(Name).TextSize > Limit) continue;
				std::string Local = Syntax.GetText(Name);
				if(Local.starts_with(":")) Local.erase(0, 1);
				const std::unordered_map<std::string_view, std::string_view>::const_iterator Implicit =
				Syntax.GetRules().ImplicitBindingTargets.find(Local);
				if(Implicit == Syntax.GetRules().ImplicitBindingTargets.end()) continue;
				NodeId Provider = Syntax.GetFieldChild(Node, ChildRole::Object), Site = Node;
				bool IsSingleton = Provider != NoNode; // 供給元を受手とする呼出だけを置き換える定義か
				// 別名の供給値と，条件付の定義の有無は一意に追えない
				bool IsUncertain =
				!Syntax.Is(Node, Role::FunctionScope) || GetCallableGuard(Guards, {.Name = Name, .Function = Node}) != NoNode;
				// 受手を省いた定義と自身への定義は，囲む型の名前又は特異クラスの対象を供給元とする
				while(Provider == NoNode || Syntax.IsWord(Provider, Word::Self)) {
					const NodeId Scope = GetScopeOf(Syntax.GetParentOf(Site));
					Site = ScopeName(Scope) == NoNode ? Syntax.GetParentOf(Scope) : Scope;
					Provider = ScopeName(Site);
					if(Provider == NoNode) {
						Provider = Syntax.GetFieldChild(Site, ChildRole::Val);
						if(Provider == NoNode) break;
						IsSingleton = true;
					}
					IsUncertain = IsUncertain || GetCallableGuard(Guards, {.Name = Provider, .Function = Site}) != NoNode;
				}
				if(Provider == NoNode || GetCalleeSummary(Provider).TextSize > Limit) continue;
				const std::string Src = Syntax.GetText(Provider), Target = Src + "." + Local;
				if(Implicit->second == Target || Profile.IsSpelling(Target, Word::TerminatingCall)) {
					// 受手の定数は宣言の名前でなく比較名を持たない為，綴りから共有の番号を得る
					Projected.ProjectedImports[Site][Projected.InternCmpName(Src, false)].push_back(
						{.Name = Provider, .Member = "." + Local, .IsScopeWide = true, .IsUncertain = IsUncertain || !IsSingleton}
					);
				}
				// 暗黙に取り込むモジュールの定義は，受手を省いた呼出の対象を置き換える
				if(Implicit->second == Target && !IsUncertain && !IsSingleton && GetScopeOf(Syntax.GetParentOf(Site)) == Syntax.GetRoot()) {
					Projected.ProjectedImports[Site][Syntax.GetCmpNameIdx(Name)].push_back({.Name = Name, .IsScopeWide = true});
				}
			}
		}
		#if defined(ShaveFormatRefFacts)
		// 属性の型の解決は束縛の構造を変えず，独立した１回の収集として宣言を共有する
		SyntaxModel::BindingRead Reading(Syntax);
		#endif
		// 全ての供給元を記録した後の，属性の型の束縛の確定
		for(const NodeId Attribute : Attributes) RecordAttributeContract(Attribute);
		// 終了
		return;
	}

	/**
	 * マクロの未束縛時の役割と，解決に使った束縛の記録関数
	 * 名前長 B と束縛の照会費用 Q に対し O(B + Q)
	 * @param Head 束縛を照会した先頭の名前
	 * @param OriginalName 入力の修飾名
	 * @param ResolvedName 束縛を確認した供給元
	 * @param IsUnknown 供給元を確認出来ないか
	 * @return 束縛の変更後も役割だけで照会出来る事実
	 * @throws std::bad_alloc 事実を確保出来ない場合
	 * @throws std::length_error 文字列又は作業列の長さが格納先の上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	std::shared_ptr<const ReferenceFacts> ReferenceProjection::MakeMacroReference(
		const NodeId Head,
		const std::string_view OriginalName,
		const std::string_view ResolvedName,
		const bool IsUnknown
	) const {
		// 参照先の役割と束縛の記録
		std::shared_ptr<ReferenceFacts> Facts =
		std::make_shared<ReferenceFacts>(ReferenceFacts{std::string(ResolvedName), Profile.ReadWordMeanings(ResolvedName), IsUnknown});
		Facts->UnboundMeanings = Profile.ReadWordMeanings(OriginalName);
		Facts->BindingHead = Head;
		if(Head != NoNode) {
			const std::string HeadName = Syntax.GetText(Head);
			const std::string_view AbsolutePrefix = Syntax.GetRules().GetSpelling(Word::AbsoluteNamePrefix);
			Facts->IsGlobal = !AbsolutePrefix.empty() && OriginalName.starts_with(AbsolutePrefix);
			if(
				const std::string_view LocalName = OriginalName.substr(Facts->IsGlobal ? AbsolutePrefix.size() : 0);
				LocalName.starts_with(HeadName)
			) Facts->BindingMember = LocalName.substr(HeadName.size());
			const BindingFact Fact = Syntax.GetBindingFact(Head, Facts->BindingMember, Facts->IsGlobal);
			Facts->BindingDecl = Fact.Source ? Fact.Source->Name : Fact.Decl;
		}
		// 供給元と未束縛時の役割を持つ事実の返戻
		return Facts;
	}

	/**
	 * メンバー代入の末尾名と，非復帰の契約を宣言した名前を保守的に収集する関数
	 * 非復帰への代入以外も残し，削除済の名前も残して候補の除外だけに使う
	 * 部分木のノード数 N，分解した代入先と宣言の数 T と其の名前の総長 B，収集済の名前の数 A，宣言の戻値の区分の判定費用 Q に対し O(N + B + Q + T log(A + 1))
	 * @param Root 収集対象の根
	 * @throws std::bad_alloc 候補名又は走査列を確保出来ない場合
	 * @throws std::length_error テキスト又は走査列の長さが上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	void ReferenceProjection::CollectTerminalMemberNames(const NodeId Root) const {
		// 代入と削除の対象，及び非復帰の契約の宣言の収集
		const auto IsFunction = [this](const NodeId Node) -> bool {
			// 関数・メンバーの宣言又は関数の型かの返戻
			return Syntax.Is(Node, Role::FunctionScope) || Syntax.Is(Node, Role::MemberMethodRank) || Syntax.Is(Node, Role::FieldDef) ||
			Syntax.Is(Node, Role::FunctionType);
		};
		const auto AddNoReturnName = [this](const NodeId Function, const NodeId Part) -> void {
			// 宣言子の中の名前の取得と追加
			NodeId Name = Part;
			for(NodeId Next = Part; Next != NoNode; Next = GetNextDeclarator(Next)) Name = Next;
			if(
				Name != NoNode && !Syntax.GetChildCount(Name) && GetBodyReturnShapeOf(Function, false, true, Name).Kind == ReturnKind::Never
			) NoReturnMemberNames.emplace(Syntax.GetLexemeOf(Name));
			// 終了
			return;
		};
		SyntaxModel::HasStoppedTraversal(
			Syntax,
			Root,
			[&](const NodeId Node) -> WalkStep {
				if(Syntax.Is(Node, Role::AssignmentOperation) || Syntax.Is(Node, Role::DeleteStmt)) {
					const NodeId Left = Syntax.Is(Node, Role::DeleteStmt) ? Node : Syntax.GetFieldChild(Node, ChildRole::Left);
					for(const NodeId Root : Syntax.Is(Node, Role::DeleteStmt) ? Syntax.GetChildrenOf(Node) : std::span<const NodeId>(&Left, 1)) {
						for(const NodeId Target : GetAssignedTargets(Root)) {
							// 計算した名前を除く末尾の名前の追加
							const NodeId Name = Syntax.GetLastNamedChild(Target);
							if(Name != NoNode && !Syntax.GetChildCount(Name)) AssignedMemberNames.emplace(Syntax.GetLexemeOf(Name));
						}
					}
				}
				// 本体の有無に依らず，非復帰の契約を宣言した名前の追加
				if(IsFunction(Node)) {
					NodeId Owner = Node;
					if(Syntax.GetFieldChild(Node, ChildRole::Name) == NoNode && Syntax.GetFieldChild(Node, ChildRole::Declarator) == NoNode) {
						// 自身の名前を持たない関数と関数の型は，其れを値又は型に持つメンバーの名前で呼ばれる
						do Owner = Syntax.GetParentOf(Owner);
						while(Syntax.Is(Owner, Role::TypeAnnotation) || Syntax.Is(Owner, Role::GroupingParen));
					}
					if(Owner == Node) {
						for(const NodeId Child : Syntax.GetChildrenOf(Node)) {
							if(Syntax.HasField(Child, ChildRole::Name) || Syntax.HasField(Child, ChildRole::Declarator)) AddNoReturnName(Node, Child);
						}
					} else if(!IsFunction(Owner)) {
						const bool IsKey = Syntax.IsTokenRole(Syntax.GetChild(Owner, 1), Role::ColonToken);
						AddNoReturnName(Node, IsKey ? Syntax.GetChild(Owner, 0) : Syntax.GetFieldChild(Owner, ChildRole::Name));
					}
				}
				// 内側の関数も含む走査の返戻
				return WalkStep::Descend;
			}
		);
		// 終了
		return;
	}

	/**
	 * 受手の値に依らず終端し得ない，メンバーの呼出かの判定関数
	 * ローカル名の別名は修飾の末尾を保ち，メンバー代入だけが末尾を置き換え得る
	 * 単純名の呼出はインポートの別名・代入・非復帰の宣言の照会へ渡す
	 * 末尾名長 L，標準候補数 M，代入したメンバー名と非復帰の契約を持つ名前の数 A と候補の収集費用 C に対し O(C + L log(M + A + 1))
	 * @param Function 呼出先の式
	 * @param Method 呼出先の式の外に在るメンバーの名前（無も可）
	 * @return 標準終端名，メンバー代入名，非復帰の契約を持つ名前の何れにも一致しなければ真
	 * @throws std::bad_alloc 名前又は作業列を確保出来ない場合
	 * @throws std::length_error 名前又は作業列の長さが上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	bool ReferenceProjection::CanSkipMemberResolution(const NodeId Function, const NodeId Method) const {
		// メンバーの解決の適用条件の検査
		const BindingSyntax Shape = Syntax.GetBindingSyntax(Function);
		const bool IsMember =
		Syntax.Is(Function, Role::Member) || Shape == BindingSyntax::Member || Shape == BindingSyntax::NamedMember;
		const NodeId Member = Method != NoNode ? Method : IsMember ? Syntax.GetLastNamedChild(Function) : NoNode;
		// メンバーの呼出でない場合又は不完全な参照の場合の返戻
		if(Member == NoNode) return false;
		if(!HasTerminalMemberNames) {
			for(const std::string_view Name : Syntax.GetRules().Words[static_cast<size_t>(Word::TerminatingCall)]) {
				const size_t Dot = Name.rfind('.');
				const std::string_view Owner = Name.substr(0, Dot == std::string_view::npos ? 0 : Dot);
				const size_t OwnerDot = Owner.rfind('.');
				// 型の名前を持たない入力では，其の型に属するメンバーへ解決し得ない
				if(OwnerDot != std::string_view::npos && !Syntax.FindCmpName(Owner.substr(OwnerDot + 1))) continue;
				TerminalMemberNames.emplace(Dot == std::string_view::npos ? Name : Name.substr(Dot + 1));
			}
			CollectTerminalMemberNames(Syntax.GetRoot());
			HasTerminalMemberNames = true;
		} else for(const NodeId Root : ChangedCallNames) CollectTerminalMemberNames(Root);
		ChangedCallNames.clear();
		const std::string_view Name = Syntax.GetLexemeOf(Member);
		// 計算した名前は，登録した名前，代入したメンバーの名前，非復帰の契約を持つ名前の何れにも対応しない
		const bool CannotResolveMember = Syntax.GetChildCount(Member) ||
		!TerminalMemberNames.contains(Name) && !AssignedMemberNames.contains(Name) && !NoReturnMemberNames.contains(Name);
		if(Method == NoNode) Projected.Nodes[Function].Facts.CannotResolveTerminalMember = CannotResolveMember;
		// 投影した候補の返戻
		return CannotResolveMember;
	}

	/**
	 * 呼出先・別名の供給値を全文の必要性と共に読む関数
	 * 語の最長を超える式は先頭だけを読み，導入の追跡と未遮蔽の結果に必要な全文は解決側で読む
	 * 先頭として読むトークンの総長 B と訪問する構造 S に対し O(B + S)
	 * @param Node 呼出先又は別名の供給値の式
	 * @param Summary 対象の呼出先の要約
	 * @param Suffix 式に続く完全な修飾
	 * @return 完全なテキスト又は先頭と未読の式
	 * @throws std::bad_alloc テキスト又は作業列を確保出来ない場合
	 * @throws std::length_error テキスト又は作業列の長さが上限を超える場合
	 */
	ReferenceProjection::CalleeText ReferenceProjection::GetCalleeText(
		const NodeId Node,
		const CalleeSummary &Summary,
		const std::string_view Suffix
	) const {
		// 語の照会と先頭名・区切の照合に必要な長さの確定
		const SyntaxRules &Rules = Syntax.GetRules();
		const std::string_view AbsolutePrefix = Rules.GetSpelling(Word::AbsoluteNamePrefix);
		const std::string_view HeadName = Syntax.GetLexemeOf(Summary.Head);
		const size_t Limit = std::max(
			{
				Profile.GetWordTextLimit(),
				AbsolutePrefix.size() + HeadName.size(),
				Rules.HasNamespaceFunctionImports ? Rules.ImportPathSeparator.size() : 0
			}
		);
		if(Limit == std::numeric_limits<size_t>::max()) throw std::length_error("call prefix too long");
		const size_t Needed = Limit + 1;
		// 語又は先頭の照会に全文が必要な対象の返戻
		if(Summary.TextSize <= Needed) return {Syntax.GetText(Node) + std::string(Suffix), NoNode, {}};
		// 先頭名と同じ仮引数を持つ式も，全文の候補とは区別する読取
		std::string Leading;
		std::vector<std::pair<NodeId, size_t>> Pending{{Node, 0}};
		while(!Pending.empty() && Leading.size() < Needed) {
			const NodeId Part = Pending.back().first;
			if(!Pending.back().second) {
				const std::string_view Lexeme = Syntax.GetLexemeOf(Part);
				Leading += Lexeme;
			}
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Part);
			if(Pending.back().second == Children.size()) Pending.pop_back();
			else {
				const NodeId Child = Children[Pending.back().second++];
				Pending.emplace_back(Child, 0);
			}
		}
		// 先頭だけを完全な修飾として照会させない表現の返戻
		return {std::move(Leading), Node, std::string(Suffix)};
	}

	/**
	 * 別名の受手を同じ標準対象へ解決してメンバーの再代入を確認する関数
	 * 変数が型・モジュールを指し得る言語では，条件付又は対応を確定出来ない受手の変更も，標準登録への復帰を許さない
	 * 初回のインデックス構築費用 B，可視範囲数 S，対象名長 L，一致する導入数 D と受手の解決費用 Q に対し期待値 O(B + S L² + D + Q)，外側の同じ対象の再照会は期待値 O(S L)
	 * @param Reference メンバーを取得する位置
	 * @param Target 解決した標準対象の完全名
	 * @return 同一又は未確定の受手への再代入が在れば真
	 * @throws std::bad_alloc 導入表又は名前を確保出来ない場合
	 * @throws std::length_error 導入表又は名前の長さが上限を超える場合
	 * @throws std::out_of_range 導入又はノードが表に無い場合
	 */
	bool ReferenceProjection::HasMemberReassignment(const NodeId Reference, const std::string &Target) const {
		// 参照先と順序の検査準備
		const NodeId LocalScope = GetScopeOf(Reference);
		bool HasOrder = false;
		for(NodeId Scope = LocalScope; Scope != NoNode; Scope = GetScopeOf(Syntax.GetParentOf(Scope))) {
			const CallableNameOwner Names = GetCallableNamesOf(Scope);
			const bool IsEntire = Syntax.Is(Scope, Role::ClassBody) || Scope == Syntax.GetRoot() && LocalScope != Scope;
			// 別の関数から読む根の範囲は，可視位置に依らない同じ要約を使う
			const bool CanShare = Scope == Syntax.GetRoot() && LocalScope != Scope;
			if(CanShare) if(
				const std::unordered_map<std::string, bool>::const_iterator Known = Names->EntireMemberReassignments.find(Target);
				Known != Names->EntireMemberReassignments.end()
			) {
				// 再代入を持つ共有要約の返戻
				if(Known->second) return true;
				continue;
			}
			bool HasReassignment = false;
			// 対象の修飾に一致する導入だけを引き，無関係なメンバー代入を再走査しない
			for(size_t Start = 0; Start < Target.size() && !HasReassignment; ++Start) {
				const std::unordered_map<std::string, CallableIndex::MemberPositions>::const_iterator Found =
				Names->MemberAssignments.find(Target.substr(Start));
				if(Found == Names->MemberAssignments.end()) continue;
				for(const std::pair<uint32_t, size_t> &Position : Found->second) {
					const CallableIntroduction &Binding = Names->Names.at(Position.first).at(Position.second);
					if(Binding.Name == Reference || !IsEntire && !IsCallableBefore(Binding.Name, Reference, HasOrder)) continue;
					bool HasContract = false, IsUnknown = false;
					const std::string Receiver = ResolveCallName(Binding.Name, Syntax.GetText(Binding.Name), HasContract, &IsUnknown, false);
					// 変数が型・モジュールを指し得る言語では，受手の同一性を確定出来ない変更も，無関係と看做さない
					HasReassignment = !Syntax.GetRules().HasFixedVarTypes && (IsUnknown || Receiver.empty()) || Receiver + Binding.Member == Target;
					if(HasReassignment) break;
				}
			}
			if(CanShare) Names->EntireMemberReassignments.emplace(Target, HasReassignment);
			// 同じ標準対象への変更が在る事の返戻
			if(HasReassignment) return true;
		}
		// 同じ対象への変更が無い事の返戻
		return false;
	}

	/**
	 * 関数の宣言が型又は名前空間に属する対象を導入するかの判定関数
	 * ブロックの中の宣言と `friend` の宣言は，囲む型でなく最も近い名前空間の関数を宣言する
	 * 結合方式を指定した関数は，名前空間に依らず同じ対象を表す
	 * 祖先の深さ H に対し O(H)
	 * @param Decl 本体を持たない関数の宣言
	 * @return 型のメンバー又は名前空間の関数を導入すれば `true`
	 * @throws std::out_of_range 照会するノードがノード表に無い場合
	 */
	bool ReferenceProjection::HasOwnedTarget(const NodeId Decl) const {
		// 宣言を囲む構文の走査
		bool CanBeMember = true, HasNamespace = false;
		for(NodeId Up = Syntax.GetParentOf(Decl); Up != NoNode; Up = Syntax.GetParentOf(Up)) {
			// 型のメンバーの返戻
			if(CanBeMember && Syntax.Is(Up, Role::MemberOwner)) return true;
			// 結合方式を指定した関数の返戻
			if(Syntax.Is(Up, Role::LinkageSpec)) return false;
			CanBeMember = CanBeMember && !Syntax.Is(Up, Role::CompoundBody) && !Syntax.Is(Up, Role::MemberRelation);
			HasNamespace = HasNamespace || Syntax.Is(Up, Role::NamespaceDef);
		}
		// 名前空間の関数かの返戻
		return HasNamespace;
	}

	/**
	 * 型の実引数を除く名前のテキストの取得関数
	 * 名前の構造 P と名前の長さ L に対し O(P + L)
	 * @param Name 型・名前空間・関数の名前（無なら空）
	 * @return 修飾を含む名前
	 * @throws std::bad_alloc 名前又は走査列を確保出来ない場合
	 * @throws std::length_error 名前又は走査列の上限を超える場合
	 * @throws std::out_of_range ノードが表に無い場合
	 */
	std::string ReferenceProjection::GetOwnerName(const NodeId Name) const {
		// 名前のトークンの連結
		std::string Text;
		if(Name != NoNode) {
			SyntaxModel::HasStoppedTraversal(
				Syntax,
				Name,
				[&](const NodeId Part) -> WalkStep {
					// 型の実引数を読み飛ばす事の返戻
					if(Syntax.Is(Part, Role::TypeArgList)) return WalkStep::Skip;
					if(!Syntax.GetChildCount(Part)) Text += Syntax.GetLexemeOf(Part);
					// 後続の走査の返戻
					return WalkStep::Descend;
				}
			);
		}
		// 連結した名前の返戻
		return Text;
	}

	/**
	 * 囲む完全名に続く名前の番号の取得関数
	 * 修飾毎に外側の番号と名前で共有し，初めての名前には番号を割り当てる
	 * 名前の長さ L，修飾の数 P，同じ修飾の中の名前の数 M に対し O(L + P L log(M + 1))
	 * @param Outer 囲む完全名の番号
	 * @param Name 区切で修飾した名前
	 * @return 名前の最後の修飾の番号
	 * @throws std::bad_alloc 修飾の表を確保出来ない場合
	 * @throws std::length_error 修飾の表の上限を超える場合
	 */
	uint32_t ReferenceProjection::AddOwner(uint32_t Outer, std::string_view Name) const {
		// 外側の修飾から順の番号の取得
		const std::string_view Separator = Syntax.GetRules().ImportPathSeparator;
		while(true) {
			const size_t End = Name.find(Separator);
			const uint32_t Added = static_cast<uint32_t>(Owners.size());
			const auto [Entry, IsNew] = Owners[Outer].Inner.try_emplace(std::string(Name.substr(0, End)), Added);
			const uint32_t Owner = Entry->second;
			if(IsNew) Owners.push_back({.Outer = Outer});
			Outer = Owner;
			// 最後の修飾の番号の返戻
			if(End == std::string_view::npos) return Outer;
			Name.remove_prefix(End + Separator.size());
		}
	}

	/**
	 * 位置を囲む型・名前空間の完全名の番号の取得関数
	 * 関数の中の型は，関数のノードの番号を１つの修飾として他の関数の型と区別する
	 * 辿ったノードの番号を共有する為，初めて辿る祖先の数 H，外側の修飾の中の名前の数 M に対し期待値 O(1 + H log(M + 1))
	 * @param Node 最初に照会するノード
	 * @return 型・名前空間の本体なら自身の番号，他のノードは囲む型・名前空間・関数の番号（無ければ根の０）
	 * @throws std::bad_alloc 祖先の列又は番号の表を確保出来ない場合
	 * @throws std::length_error 祖先の列又は番号の表の上限を超える場合
	 * @throws std::out_of_range ノードが表に無い場合
	 */
	uint32_t ReferenceProjection::GetOwner(NodeId Node) const {
		// 番号を記録したノード迄の祖先の収集
		std::vector<NodeId> Path;
		uint32_t Owner = 0;
		for(; Node != NoNode; Node = Syntax.GetParentOf(Node)) {
			if(const std::unordered_map<NodeId, uint32_t>::const_iterator Found = NodeOwners.find(Node); Found != NodeOwners.end()) {
				Owner = Found->second;
				break;
			}
			Path.push_back(Node);
		}
		// 外側から順の番号の記録
		for(; !Path.empty(); Path.pop_back()) {
			if(Syntax.Is(Path.back(), Role::FunctionScope)) Owner = AddOwner(Owner, "#" + std::to_string(Path.back()));
			NodeOwners.emplace(Path.back(), Owner);
		}
		// 最も内側の番号の返戻
		return Owner;
	}

	/**
	 * 型・名前空間の本体の完全名毎の収集関数
	 * 名前の無い名前空間と `inline` の名前空間のメンバーは，囲む名前空間のメンバーとして扱う
	 * ノード数 N，本体の名前の構造と長さの総和 L，同じ修飾の中の名前の数 M に対し期待値 O((N + L) log(M + 1))
	 * @throws std::bad_alloc 完全名又は表を確保出来ない場合
	 * @throws std::length_error 完全名又は表の上限を超える場合
	 * @throws std::out_of_range ノードが表に無い場合
	 */
	void ReferenceProjection::CollectOwnerBodies() const {
		// 外側から順の本体の記録
		Owners.emplace_back();
		SyntaxModel::HasStoppedTraversal(
			Syntax,
			Syntax.GetRoot(),
			[this](const NodeId Node) -> WalkStep {
				const bool IsNamespace = Syntax.Is(Node, Role::NamespaceDef);
				if(
					const NodeId Body = IsNamespace || Syntax.Is(Node, Role::MemberOwner) ? Syntax.GetFieldChild(Node, ChildRole::Body) : NoNode;
					Body != NoNode
				) {
					uint32_t Owner = GetOwner(Syntax.GetParentOf(Node));
					if(
						const NodeId Name = Syntax.GetFieldChild(Node, ChildRole::Name);
						Name != NoNode && !Syntax.HasWordChild(Node, Word::InlineNamespace)
					) Owner = AddOwner(Owner, GetOwnerName(Name));
					Owners[Owner].Bodies.push_back(Body);
					NodeOwners.emplace(Body, Owner);
				}
				// 本体の中も含む走査の返戻
				return WalkStep::Descend;
			}
		);
		// 終了
		return;
	}

	/**
	 * 囲む型・名前空間から見える型・名前空間の番号の取得関数
	 * 囲む修飾の数 P，名前の修飾の数 Q，名前の長さ L，同じ修飾の中の名前の数 M に対し O(P(L + Q L log(M + 1)))
	 * @param Outer 名前を照会する位置を囲む完全名の番号
	 * @param Name 照会する名前
	 * @return 内側から順に照会して最初に見付かる，本体を持つ番号と，其れを含む外側の番号（入力に本体が無ければ何れも根の０）
	 */
	std::pair<uint32_t, uint32_t> ReferenceProjection::FindOwner(uint32_t Outer, std::string_view Name) const {
		// 根から修飾した名前の照会の準備
		const std::string_view Prefix = Syntax.GetRules().GetSpelling(Word::AbsoluteNamePrefix);
		const std::string_view Separator = Syntax.GetRules().ImportPathSeparator;
		if(Name.starts_with(Prefix)) {
			Name.remove_prefix(Prefix.size());
			Outer = 0;
		}
		// 内側の修飾から順の照会
		while(true) {
			uint32_t Owner = Outer;
			for(std::string_view Rest = Name;;) {
				const size_t End = Rest.find(Separator);
				const std::map<std::string, uint32_t, std::less<>>::const_iterator Found = Owners[Owner].Inner.find(Rest.substr(0, End));
				Owner = Found == Owners[Owner].Inner.end() ? 0 : Found->second;
				if(!Owner || End == std::string_view::npos) break;
				Rest.remove_prefix(End + Separator.size());
			}
			// 最初に見付かる番号の返戻
			if(Owner && !Owners[Owner].Bodies.empty()) return {Owner, Outer};
			// 入力に無い名前の返戻
			if(!Outer) return {};
			Outer = Owners[Outer].Outer;
		}
	}

	/**
	 * 名前を導入する本体の順番に依る有無の判定関数
	 * 同じ完全名と名前の照会で共有する記録に，指定した順番の本体が見付かる迄，本体と其の型の基底を後の物から順に加える
	 * 初めて照会する本体と基底の数 B，基底の番号の照会費用 Q に対し期待値 O(1 + B(Q + 1))
	 * @param Bodies 共有する照会の状態
	 * @param Idx 名前を導入する本体の順番
	 * @param NameIdx 比較用の名前の番号
	 * @return 指定した順番の本体が在れば `true`
	 * @throws std::bad_alloc 本体の列又は記録を確保出来ない場合
	 * @throws std::length_error 本体の列又は記録の上限を超える場合
	 * @throws std::out_of_range ノードが表に無い場合
	 */
	bool ReferenceProjection::HasOwnedBody(OwnedBodies &Bodies, const size_t Idx, const uint32_t NameIdx) const {
		// 指定した順番迄の本体の収集
		while(Bodies.Found.size() <= Idx && !Bodies.Pending.empty()) {
			const NodeId Body = Bodies.Pending.back();
			Bodies.Pending.pop_back();
			if(Bodies.Seen.insert(Body).second) {
				if(GetCallableNamesOf(Body)->Names.contains(NameIdx)) Bodies.Found.push_back(Body);
				const NodeId Type = Syntax.GetParentOf(Body);
				for(const NodeId Clause : Syntax.GetChildrenOf(Type)) {
					if(Syntax.Is(Clause, Role::BindingBaseClause)) for(const NodeId Base : Syntax.GetChildrenOf(Clause)) {
						if(const uint32_t Target = FindOwner(GetOwner(Syntax.GetParentOf(Type)), GetOwnerName(Base)).first) {
							const std::vector<NodeId> &Added = Owners[Target].Bodies;
							Bodies.Pending.insert(Bodies.Pending.end(), Added.begin(), Added.end());
						}
					}
				}
			}
			if(Bodies.Pending.empty()) Bodies.Seen = {};
		}
		// 指定した順番の本体の有無の返戻
		return Idx < Bodies.Found.size();
	}

	/**
	 * 囲む本体の外に在る，同じ型・名前空間の供給元の照会関数
	 * 無修飾の名前は，型の基底，本体の外の定義が属する型・名前空間，再び開いた名前空間の他の本体のメンバーを，外側の範囲の名前より先に指す（整形仕様 5.7.1）
	 * 初回の本体の収集費用 C，囲む範囲と修飾の数 H，初めて照会する本体と基底の数 B，名前を導入する本体の数 K，完全名と束縛の照会費用 Q に対し期待値 O(C + H Q + B Q + K Q)
	 * @param Head 無修飾の名前
	 * @param NameIdx 比較用の名前の番号
	 * @param Fact 囲む範囲から求めた束縛の事実（より内側の供給元が在れば置き換える）
	 * @throws std::bad_alloc 番号の表又は範囲の記録を確保出来ない場合
	 * @throws std::length_error 番号の表又は範囲の記録の上限を超える場合
	 * @throws std::out_of_range ノード又は名前の番号が表に無い場合
	 */
	void ReferenceProjection::FindOwnedSource(const NodeId Head, const uint32_t NameIdx, BindingFact &Fact) const {
		// 照会する本体の準備
		const std::string_view Separator = Syntax.GetRules().GetSpelling(Word::AbsoluteNamePrefix);
		// 修飾した定義を持たない言語の終了
		if(Separator.empty()) return;
		if(Owners.empty()) CollectOwnerBodies();
		// 内側の範囲から順の照会
		for(NodeId Scope = GetScopeOf(Head); Scope != NoNode;) {
			// 同じ範囲の名前を先に指す事の終了
			if(Fact.Source && GetCallableNamesOf(Scope) == Fact.Sources) return;
			std::pair<uint32_t, uint32_t> Owner; // 範囲が属する完全名と，外側の範囲で照会する完全名の番号
			if(Syntax.Is(Scope, Role::FunctionScope)) {
				NodeId Name = Syntax.GetFieldChild(Scope, ChildRole::Declarator);
				while(Name != NoNode && !Syntax.Is(Name, Role::QualifiedIdentifier)) Name = GetNextDeclarator(Name);
				if(const std::string Text = GetOwnerName(Name); !Text.empty()) {
					Owner = FindOwner(GetOwner(Syntax.GetParentOf(Scope)), std::string_view(Text).substr(0, Text.rfind(Separator)));
				}
			} else if(
				const std::unordered_map<NodeId, uint32_t>::const_iterator Found = NodeOwners.find(Scope);
				Found != NodeOwners.end()
			) {
				Owner.first = Found->second;
				Owner.second = GetOwner(Syntax.GetParentOf(Scope));
			}
			for(; Owner.first != Owner.second; Owner.first = Owners[Owner.first].Outer) {
				const auto [Entry, IsNew] = OwnedSources.try_emplace(uint64_t{NameIdx} << 32 | Owner.first);
				OwnedBodies &Bodies = Entry->second;
				if(IsNew) Bodies.Pending = Owners[Owner.first].Bodies;
				for(size_t Idx = 0; HasOwnedBody(Bodies, Idx, NameIdx); ++Idx) {
					const NodeId Body = Bodies.Found[Idx];
					const CallableNameOwner Names = GetCallableNamesOf(Body);
					bool HasCustomDefinition = false;
					if(
						const CallableIntroduction *const Source =
						Syntax.FindBindingSource(*Names, Body, Head, NameIdx, std::string(), HasCustomDefinition)
					) {
						Fact.Source = Source;
						Fact.Sources = Names;
						Fact.HasCustomDefinition = HasCustomDefinition;
						// 最初に見付かる供給元を採った終了
						return;
					}
				}
			}
			Scope = Scope == Syntax.GetRoot() ? NoNode : GetScopeOf(Syntax.GetParentOf(Scope));
		}
		// 終了
		return;
	}

	/**
	 * 型の名前を導入する，入力の型又は型の別名の取得関数
	 * 型でない同名のメンバーは除き，近い範囲が取り込む型は，外側の範囲の型より先に指す
	 * 囲む範囲の数 H，同じ名前を初めて照会する範囲が取り込む型・名前空間の数 I，名前と本体の照会費用 Q に対し期待値 O(H + I Q)
	 * @param Position 名前の使用位置
	 * @param Name 照会する無修飾の名前
	 * @param HasOtherBodies 囲む範囲の外の本体も照会するか
	 * @return 型又は別名の供給元を持つ束縛の事実（入力に無いか，標準の型を先に指すなら供給元は空）
	 * @throws std::bad_alloc 番号の表又は範囲の記録を確保出来ない場合
	 * @throws std::length_error 番号の表又は範囲の記録の上限を超える場合
	 * @throws std::out_of_range ノード又は名前の番号が表に無い場合
	 */
	BindingFact ReferenceProjection::FindTypeSource(
		const NodeId Position,
		const std::string_view Name,
		const bool HasOtherBodies
	) const {
		// 比較用の名前の番号の取得
		const uint32_t NameIdx = Syntax.FindCmpName(Name);
		// 入力に無い名前の返戻
		if(!NameIdx) return {};
		// 範囲が直に導入する型の照会の準備
		const auto IsType = [this](const CallableIntroduction &Decl) -> bool {
			// 型の宣言又は別名かの返戻
			return !Decl.Target.empty() || Syntax.Is(Syntax.GetParentOf(Decl.Name), Role::MemberOwner);
		};
		BindingFact Fact;
		const auto CanFindIn = [&](const NodeId Scope) -> bool {
			// 名前の導入の内，最初の型の選択
			const CallableNameOwner Names = GetCallableNamesOf(Scope);
			const CallableNames::const_iterator Found = Names->Names.find(NameIdx);
			// 名前を導入しない範囲の返戻
			if(Found == Names->Names.end()) return false;
			const std::vector<CallableIntroduction>::const_iterator Decl = std::ranges::find_if(Found->second, IsType);
			// 型を導入しない範囲の返戻
			if(Decl == Found->second.end()) return false;
			Fact.Source = &*Decl;
			Fact.Sources = Names;
			// 型を導入する範囲の返戻
			return true;
		};
		// 囲む範囲の照会
		for(
			NodeId Scope = GetScopeOf(Position);
			Scope != NoNode;
			Scope = Scope == Syntax.GetRoot() ? NoNode : GetScopeOf(Syntax.GetParentOf(Scope))
		) {
			#if !defined(ShaveFormatRefFacts)
			Scope = Syntax.GetBindingSourceScope(Scope, NameIdx);
			if(Scope == NoNode) break;
			#endif
			if(CanFindIn(Scope)) break;
		}
		// 囲む範囲の導入の返戻
		if(!HasOtherBodies) return Fact;
		BindingFact Owned = Fact;
		FindOwnedSource(Position, NameIdx, Owned);
		// 同じ型・名前空間の他の本体又は基底の型の返戻
		if(Owned.Source != Fact.Source && IsType(*Owned.Source)) return Owned;
		// 見付けた型より近い範囲が取り込む型・名前空間の照会
		const std::string Member = std::string(Syntax.GetRules().ImportPathSeparator) + std::string(Name);
		for(NodeId Scope = GetScopeOf(Position); Scope != NoNode && (!Fact.Source || GetCallableNamesOf(Scope) != Fact.Sources);) {
			if(
				const std::unordered_map<NodeId, std::vector<NodeId>>::const_iterator Imports = TypeImports.find(Scope);
				Imports != TypeImports.end()
			) {
				const auto [Entry, IsNew] = ImportedTypes.try_emplace(uint64_t{NameIdx} << 32 | Scope);
				std::optional<BindingFact> &Type = Entry->second;
				if(IsNew) for(const NodeId Import : Imports->second) {
					const std::string Imported = GetOwnerName(Syntax.GetLastNamedChild(Import));
					if(IsNoReturnType(Imported + Member)) Type.emplace();
					else if(std::ranges::any_of(Owners[FindOwner(GetOwner(Import), Imported).first].Bodies, CanFindIn)) Type = Fact;
					if(Type) break;
				}
				// 型を取り込む範囲の返戻
				if(Type) return *Type;
			}
			Scope = Scope == Syntax.GetRoot() ? NoNode : GetScopeOf(Syntax.GetParentOf(Scope));
		}
		// 囲む範囲の導入の返戻
		return Fact;
	}

	/**
	 * 完全名が，非復帰の契約を持つ標準の型を指すかの判定関数
	 * 名前の長さ L に対し O(L)
	 * @param Name 型の完全名（根の名前空間を指す接頭辞は省ける）
	 * @return 名前空間に属する標準の型の名前なら `true`
	 */
	bool ReferenceProjection::IsNoReturnType(std::string_view Name) const {
		// 根の名前空間を指す接頭辞の除去
		if(const std::string_view Prefix = Syntax.GetRules().GetSpelling(Word::AbsoluteNamePrefix); Name.starts_with(Prefix)) {
			Name.remove_prefix(Prefix.size());
		}
		// 名前空間に属する標準の型の名前かの返戻
		return Name.find(Syntax.GetRules().ImportPathSeparator) != std::string_view::npos &&
		Profile.IsSpelling(Name, Word::NoReturnAttributeName);
	}

	/**
	 * 属性の名前が指す型から，非復帰の契約の語を確定する関数（整形仕様 5.7.1）
	 * 属性の名前は，其の儘の名前と，言語が接尾辞を補った名前の何れかで型を指す
	 * 入力の型と別名は，完全名が標準の型に一致する場合だけ契約を引き継ぎ，入力に無い名前は語の表と照合する
	 * 名前の長さ L，型を囲む型・名前空間の名前の長さの和 B，型の照会費用 Q に対し O(L + B + Q)
	 * @param Attribute 名前が型を指す属性
	 * @throws std::bad_alloc 名前又は範囲の記録を確保出来ない場合
	 * @throws std::length_error 名前又は範囲の記録の上限を超える場合
	 * @throws std::out_of_range ノード又は名前の番号が表に無い場合
	 */
	void ReferenceProjection::RecordAttributeContract(const NodeId Attribute) const {
		// 属性の名前の取得
		const NodeId Name = Syntax.GetFieldChild(Attribute, ChildRole::Name);
		// 名前の無い属性の終了
		if(Name == NoNode) return;
		// 入力の型を除く，標準の型の名前の照合
		constexpr Word Contract = Word::NoReturnAttributeName;
		const std::string_view Separator = Syntax.GetRules().ImportPathSeparator;
		const std::string Text = GetOwnerName(Name);
		const std::string Suffixed = Text + std::string(Syntax.GetRules().GetSpelling(Word::AttributeTypeSuffix));
		const bool HasStandardName = Profile.IsSpelling(Text, Contract) || Profile.IsSpelling(Suffixed, Contract);
		bool IsNoReturn = HasStandardName || IsNoReturnType(Text) || IsNoReturnType(Suffixed);
		// 根の名前空間から修飾した名前は，入力の型・別名に隠れない
		if(!Text.starts_with(Syntax.GetRules().GetSpelling(Word::AbsoluteNamePrefix))) {
			for(const std::string_view Full : {std::string_view(Text), std::string_view(Suffixed)}) {
				const size_t HeadSize = std::min(Full.find(Separator), Full.size());
				const BindingFact Fact = FindTypeSource(Name, Full.substr(0, HeadSize), HasStandardName);
				if(!Fact.Source) continue;
				// 入力で確認した型の完全名を，名前の一致より先に使う
				std::string Resolved = Fact.Source->Target;
				if(Resolved.empty()) {
					Resolved = Full.substr(0, HeadSize);
					const auto Qualify = [&](const NodeId Owner) -> void {
						// 囲む型・名前空間の名前に依る修飾
						Resolved = GetOwnerName(Syntax.GetFieldChild(Owner, ChildRole::Name)) + std::string(Separator) + Resolved;
						// 終了
						return;
					};
					for(NodeId Up = Syntax.GetParentOf(Syntax.GetParentOf(Fact.Source->Name)); Up != NoNode; Up = Syntax.GetParentOf(Up)) {
						if(Syntax.Is(Up, Role::NamespaceDef) || Syntax.Is(Up, Role::MemberOwner)) Qualify(Up);
					}
					if(UnitNamespace != NoNode) Qualify(UnitNamespace);
				}
				IsNoReturn = IsNoReturnType(Resolved + std::string(Full.substr(HeadSize)));
				if(IsNoReturn) break;
			}
		}
		Projected.Nodes[Name].Facts.Meanings.set(static_cast<size_t>(Contract), IsNoReturn);
		// 終了
		return;
	}

	/**
	 * 範囲の全ての名前を取り込む導入の収集関数
	 * 標準の終端対象を供給する導入だけを，修飾を除く名前毎に記述順で控える
	 * ノード数 N，導入の数 I，標準の終端対象の数 T と導入のテキスト長 L に対し期待値 O(N + I T + L)
	 * @throws std::bad_alloc 導入の表又はテキストを確保出来ない場合
	 * @throws std::length_error テキスト又は表の要素数上限を超える場合
	 * @throws std::out_of_range ノードが表に無い場合
	 */
	void ReferenceProjection::CollectWideImports() const {
		// 供給元の修飾に一致する標準対象の収集
		const std::string_view Separator = Syntax.GetRules().ImportPathSeparator;
		for(NodeId Node = 0; Node < Syntax.GetNodeCount(); ++Node) {
			NodeId Import = Node, Src = NoNode;
			if(Syntax.Is(Node, Role::ImportWildcard)) {
				while(Import != NoNode && !Syntax.Is(Import, Role::ImportedPathBinding) && !Syntax.Is(Import, Role::ImportedMemberBinding)) {
					Import = Syntax.GetParentOf(Import);
				}
				Src = Syntax.GetNamedChild(Node, 0);
				if(Src == NoNode && Syntax.GetParentOf(Node) == Import) Src = Syntax.GetPrevNamedSibling(Node);
			} else if(
				Syntax.Is(Node, Role::ScopeImport) && Core::SyntaxModel::HasChildMatching(
					Syntax,
					Node,
					[&](const NodeId Child) -> bool {
						// 範囲全体の名前を取り込む語かの返戻
						return Syntax.Is(Child, Role::ImportAllNamesMarker);
					}
				)
			) Src = Syntax.GetLastNamedChild(Node);
			else continue;
			if(Import == NoNode) continue;
			// グループが共有する供給元を外側へ辿る修飾の組立
			std::string Prefix = Src == NoNode ? std::string() : Syntax.GetText(Src) + std::string(Separator);
			for(NodeId Group = Syntax.GetParentOf(Node); Group != NoNode && Group != Import; Group = Syntax.GetParentOf(Group)) {
				const NodeId Shared = Syntax.Is(Group, Role::ImportPathGroup) ? Syntax.GetFieldChild(Group, ChildRole::Path) : NoNode;
				if(Shared == NoNode) continue;
				Prefix = Syntax.GetText(Shared) + std::string(Separator) + Prefix;
				Src = Shared;
			}
			if(Src == NoNode) continue;
			// 供給元をファイルで定める導入は，入力の束縛を参照しない
			const NodeId Root = Syntax.Is(Import, Role::ImportedMemberBinding) ? NoNode : Syntax.GetFirstEdge(Src).Leaf;
			for(const std::string_view Target : Syntax.GetRules().Words[static_cast<size_t>(Word::TerminatingCall)]) {
				if(Target.starts_with(Prefix)) WideImports[Target.substr(Prefix.size())].push_back({Import, Root, Target});
			}
		}
		// 終了
		return;
	}

	/**
	 * 名前を供給する，範囲の全ての名前を取り込む導入の取得関数
	 * 同じ名前を供給する導入の数 I，有効範囲の深さ H と祖先の探索費用 A に対し期待値 O(I (H + A))，初回は導入の収集費用を加える
	 * @param Head 使用位置の先頭名
	 * @param Name 修飾を含む名前
	 * @param IsUncertain 使用位置を含まない条件の成立時にだけ見える導入かの格納先
	 * @return 使用位置から見える導入（条件に依らない導入を優先し，無ければ空）
	 * @throws std::bad_alloc 導入の表又は祖先の列を確保出来ない場合
	 * @throws std::length_error テキスト又は表の要素数上限を超える場合
	 * @throws std::out_of_range ノードが表に無い場合
	 */
	const ReferenceProjection::WideImport *ReferenceProjection::FindWideImport(
		const NodeId Head,
		const std::string_view Name,
		bool &IsUncertain
	) const {
		// 初回の照会での導入の収集
		if(!HasWideImports) {
			CollectWideImports();
			HasWideImports = true;
		}
		const std::unordered_map<std::string_view, std::vector<WideImport>>::const_iterator Found = WideImports.find(Name);
		// 名前を供給する導入の無い場合の返戻
		if(Found == WideImports.end()) return nullptr;
		const CallableIndex Guards; // 導入を囲む条件付の実行範囲の控え
		const WideImport *Result = nullptr;
		bool HasOrder = false;
		for(const WideImport &Import : Found->second) {
			// 使用位置を囲まない範囲の導入と，供給元の宣言を順に読む言語での使用位置より後の導入の除外
			if(
				!Syntax.HasNodeWithin(GetScopeOf(Syntax.GetParentOf(Import.Import)), Head) ||
				!Syntax.GetRules().StandardImportPrefixes.empty() && !IsCallableBefore(Import.Import, Head, HasOrder)
			) continue;
			const NodeId Guard = GetCallableGuard(Guards, {.Name = Import.Import, .Function = Import.Import});
			Result = &Import;
			IsUncertain = Guard != NoNode && !Syntax.HasNodeWithin(Guard, Head);
			if(!IsUncertain) break;
		}
		// 使用位置から見える導入の返戻
		return Result;
	}

	/**
	 * 可視の導入と，追跡出来るインポート・代入から呼出先を解決する関数
	 * 名前表・供給元・宣言契約の照会費用 Q，別名の数 A，範囲の深さ H，同名宣言数 D と処理するテキスト長 L に対し O(Q + A H² log D + L)
	 * @param Head 呼出先の先頭名
	 * @param Name 修飾を含む呼出先
	 * @param TextSource 先頭だけを読んだ式（完全なテキストなら無）
	 * @param TextSuffix 式の後に続く完全な修飾
	 * @param HasContract 非復帰の宣言契約の格納先
	 * @param IsUnknown 入力の束縛を確定出来ない場合の格納先（省略時は記録しない）
	 * @param ShouldCheckMembers 別名経由のメンバー再代入を調べるか（受手だけの解決時は偽）
	 * @return 標準名又は未遮蔽の名前（別対象・未確定なら空）
	 * @throws std::bad_alloc 名前表・探索列・テキストを確保出来ない場合
	 * @throws std::length_error 名前表又はテキストの要素数上限を超える場合
	 * @throws std::out_of_range ノード又は比較用の名前の番号が表に無い場合
	 */
	std::string ReferenceProjection::ResolveCallName(
		NodeId Head,
		std::string_view Name,
		NodeId TextSource,
		std::string_view TextSuffix,
		bool &HasContract,
		bool *IsUnknown,
		const bool ShouldCheckMembers
	) const {
		// 未解決の供給値と解決状態の準備
		NodeId Reference = Head; // モジュールの別名は使用位置，関数の別名は取得位置でメンバーを読む
		// 未解決の供給値と，解決結果を記録する供給元・取得位置
		struct PendingResolution {
			CallableNameOwner Owner; // 解決結果を記録する供給元
			NodeId Src; // 解決結果を対応付ける名前のノード
			std::string Suffix; // 供給元の名前に続く修飾
			size_t ReferenceVersion; // 取得位置を確定した時の参照の更新回数
		};
		std::vector<PendingResolution> Pending;
		size_t ReferenceVersion = 0;
		bool HasResolvedContract = false, IsResolvedUnknown = false, ShouldCheckResolvedMembers = false;
		bool ShouldCheckImportedValue = false;
		// 解決結果を控えへ記録して返す完了処理
		const auto Finish = [&](const std::string_view Resolved, const bool IsComplete = true) -> std::string {
			// 名前の解決結果の記録
			std::string Result(Resolved);
			if(IsComplete) for(const PendingResolution &Entry : Pending) {
				Entry.Owner->Resolutions[Entry.Src].insert_or_assign(
					Entry.Suffix,
					CallableResolution{
						Result,
						ReferenceVersion == Entry.ReferenceVersion ? NoNode : Reference,
						HasResolvedContract,
						IsResolvedUnknown,
						ShouldCheckResolvedMembers
					}
				);
			}
			if(ShouldCheckResolvedMembers && ShouldCheckMembers && HasMemberReassignment(Reference, Result)) {
				IsResolvedUnknown = true;
				Result.clear();
			}
			HasContract |= HasResolvedContract;
			if(IsUnknown && IsResolvedUnknown) *IsUnknown = true;
			// 使用位置に依るメンバーの変更を含む解決結果の返戻
			return Result;
		};
		const auto Unresolved = [&] -> std::string {
			// 名前の未確定状態の記録
			IsResolvedUnknown = true;
			// 未確定の名前の返戻
			return Finish(std::string());
		};
		// 完全修飾の関数名にはローカルのインポートを適用しない事の返戻
		if(Syntax.GetRules().HasNamespaceFunctionImports && Name.starts_with(Syntax.GetRules().ImportPathSeparator)) {
			// 修飾の照会を省略する対象の全文の返戻
			if(TextSource != NoNode) return Finish(Syntax.GetText(TextSource) + std::string(TextSuffix));
			// 完全修飾の名前の返戻
			return Finish(Name);
		}
		std::string AliasName, AliasSuffix; // 別名を辿る場合だけ所有し，参照の寿命を此の呼出内に保つ // 別名の式の後に続く未連結の修飾
		std::unordered_set<NodeId> Seen;
		while(Head != NoNode) {
			const SyntaxNode &HeadNode = Syntax.GetNode(Head);
			// 解決出来ない対象の返戻
			if(HeadNode.Facts.Has(ConstraintKind::MacroBinding)) return Unresolved();
			// 葉の所有テキストと投影済の比較名を使い，名前の複写と同じ綴りの再検索を避ける
			const std::string JoinedHead = HeadNode.Children.empty() ? std::string() : Syntax.GetText(Head);
			const std::string_view HeadName = HeadNode.Children.empty() ? std::string_view(HeadNode.Lexeme) : std::string_view(JoinedHead);
			const std::string_view AbsolutePrefix = Syntax.GetRules().GetSpelling(Word::AbsoluteNamePrefix);
			const size_t Prefix = !AbsolutePrefix.empty() && Name.starts_with(AbsolutePrefix) ? AbsolutePrefix.size() : 0;
			const bool HasHeadName = Name.substr(Prefix).starts_with(HeadName);
			const std::string_view Member =
			TextSource == NoNode && HasHeadName ? Name.substr(Prefix + HeadName.size()) : std::string_view();
			BindingFact Fact = Syntax.GetBindingFact(Head, Member, static_cast<bool>(Prefix));
			// 未読の修飾と同じ長さの候補だけに，全文一致の照会を適用する
			if(TextSource != NoNode && HasHeadName) {
				const size_t SourceSize = GetCalleeSummary(TextSource).TextSize - Prefix - HeadName.size();
				if(TextSuffix.size() > std::numeric_limits<size_t>::max() - SourceSize) throw std::length_error("call qualification too long");
				const size_t MemberSize = SourceSize + TextSuffix.size();
				const uint32_t NameIdx = GetCallHeadNameIdx(Head, HeadName);
				for(
					NodeId Scope = Prefix ? Syntax.GetRoot() : GetScopeOf(Head);
					Scope != NoNode && NameIdx;
					Scope = Scope == Syntax.GetRoot() ? NoNode : GetScopeOf(Syntax.GetParentOf(Scope))
				) {
					#if !defined(ShaveFormatRefFacts)
					Scope = Syntax.GetBindingSourceScope(Scope, NameIdx);
					if(Scope == NoNode) break;
					#endif
					const CallableNameOwner Names = GetCallableNamesOf(Scope);
					if(
						const std::unordered_map<uint32_t, std::unordered_set<size_t>>::const_iterator Sizes = Names->QualificationSizes.find(NameIdx);
						Sizes != Names->QualificationSizes.end() && Sizes->second.contains(MemberSize)
					) {
						AliasName = Syntax.GetText(TextSource) + std::string(TextSuffix);
						Name = AliasName;
						TextSource = NoNode;
						Fact = Syntax.GetBindingFact(Head, Name.substr(Prefix + HeadName.size()), static_cast<bool>(Prefix));
						break;
					}
					if(Names == Fact.Sources) break;
				}
			}
			// 名前を個別に導入する宣言の無い呼出は，範囲の全ての名前を取り込む導入の供給元で読む
			bool IsUncertain = false;
			const WideImport *const Import =
			!Fact.Source && Fact.Decl == NoNode && !Prefix && TextSource == NoNode ? FindWideImport(Head, Name, IsUncertain) : nullptr;
			if(!Prefix && Member.empty() && (Import || Profile.IsSpelling(Name, Word::TerminatingCall))) {
				FindOwnedSource(Head, GetCallHeadNameIdx(Head, HeadName), Fact);
			}
			const CallableIntroduction *const Binding = Fact.Source;
			const CallableNameOwner BindingOwner = Fact.Sources;
			const bool HasCustomDefinition = Fact.HasCustomDefinition;
			// 未初期化のローカル束縛を外側の標準名にしない事の返戻
			if(!Binding && Fact.Decl != NoNode && Fact.IsUncertain) return Unresolved();
			// 全ての名前を取り込む導入が供給する名前
			if(!Binding && Import) {
				// 条件付で導入された名前の未確定の返戻
				if(IsUncertain) return Unresolved();
				// 宣言の導入を確認する言語は，供給元の名前の導入迄辿る
				if(!Syntax.GetRules().StandardImportPrefixes.empty()) {
					Name = Import->Target;
					Head = Import->Root;
					continue;
				}
				// 入力の宣言に隠された供給元の返戻
				if(Import->Root != NoNode && HasShadowingDecl(Import->Root, false, true)) return Finish(std::string());
				ShouldCheckResolvedMembers = true;
				// 使用位置の検査へ渡す標準対象の返戻
				return Finish(Import->Target);
			}
			// 導入を要する標準対象なら未解決，其の他は未遮蔽の名前の返戻
			if(!Binding) {
				// 語にも修飾にも一致しない式は，照会に渡さず従来の未遮蔽のテキストとして返す
				if(TextSource != NoNode) {
					// 先頭名で始まる対象の全文又は不一致を確定した先頭の返戻
					return Finish((HasHeadName ? Syntax.GetText(TextSource) : std::string(Name)) + std::string(TextSuffix), HasHeadName);
				}
				if(!Syntax.GetRules().ImplicitBindingTargets.empty()) if(
					const std::unordered_map<std::string_view, std::string_view>::const_iterator Implicit =
					Syntax.GetRules().ImplicitBindingTargets.find(Name);
					Implicit != Syntax.GetRules().ImplicitBindingTargets.end()
				) {
					ShouldCheckResolvedMembers = true;
					// 未遮蔽の暗黙の標準対象の返戻
					return Finish(Implicit->second);
				}
				// 導入条件に従う対象の返戻
				return Finish(Profile.IsSpelling(Name, Word::ImportedTarget) ? std::string_view() : Name);
			}
			// 分解又は複合代入の対応が未確定な名前の返戻
			if(Binding->IsUncertain) return Unresolved();
			// 条件付で導入された名前の未確定の返戻
			if(const NodeId Guard = GetCallableGuard(*BindingOwner, *Binding); Guard != NoNode && !Syntax.HasNodeWithin(Guard, Head)) {
				// 別の実行範囲に属する供給値の未確定の返戻
				return Unresolved();
			}
			// 名前の参照以外の式を別名として追わない事の返戻
			if(!HasHeadName) return Finish(std::string());
			if(TextSource != NoNode) {
				// 非空の修飾を持ち，追跡する供給値も無い式の返戻
				if(Binding->Target.empty() && Binding->AliasSrc == NoNode) return Finish(std::string_view());
				AliasName = Syntax.GetText(TextSource) + std::string(TextSuffix);
				Name = AliasName;
				TextSource = NoNode;
			}
			const std::string Suffix(Binding->Member.empty() ? Name.substr(Prefix + HeadName.size()) : std::string_view());
			// インポートが参照する可変の値を，取得位置の固定した標準対象にしない事の返戻
			if(ShouldCheckImportedValue && Binding->AliasSrc != NoNode && !Fact.IsDeclaredConstant) return Finish(std::string());
			#if !defined(ShaveFormatRefFacts)
			if(
				const std::unordered_map<NodeId, std::unordered_map<std::string, CallableResolution>>::const_iterator Known =
				BindingOwner->Resolutions.find(Binding->AliasSrc == NoNode ? Binding->Name : Binding->AliasSrc);
				Known != BindingOwner->Resolutions.end()
			) if(
				const std::unordered_map<std::string, CallableResolution>::const_iterator Resolved = Known->second.find(Suffix);
				Resolved != Known->second.end()
			) {
				const CallableResolution &Result = Resolved->second;
				HasResolvedContract = Result.HasContract;
				IsResolvedUnknown = Result.IsUnknown;
				ShouldCheckResolvedMembers = Result.ShouldCheckMembers;
				if(Result.Reference != NoNode) {
					Reference = Result.Reference;
					++ReferenceVersion;
				}
				// 導入時に確定した供給値を再び辿らない事の返戻
				return Finish(Result.Name);
			}
			#endif
			// 判定結果の返戻
			if(!Binding->Target.empty()) {
				// 宣言の導入を確認するインポートは，修飾の別名も供給元へ解決する
				if(Binding->SrcRoot != NoNode && !Syntax.GetRules().StandardImportPrefixes.empty()) {
					// 循環した供給元の未確定な解決の返戻
					if(!Seen.insert(Binding->Name).second) return Unresolved();
					Pending.push_back({BindingOwner, Binding->Name, Suffix, ReferenceVersion});
					ShouldCheckImportedValue = true;
					AliasName = Binding->Target + Suffix;
					Name = AliasName;
					Head = Binding->SrcRoot;
					continue;
				}
				// 入力の独自定義又は供給元の遮蔽を標準の導入で覆わない事の返戻
				if(
					Binding->IsTerminatingImport && HasCustomDefinition ||
					Binding->SrcRoot != NoNode && HasShadowingDecl(Binding->SrcRoot, false, true)
				) return Finish(std::string());
				// インポート元の修飾名の返戻
				const std::string Target = Binding->Target + Suffix;
				if(Binding->IsValueImport && Suffix.empty()) {
					Reference = Binding->Name;
					++ReferenceVersion;
				}
				ShouldCheckResolvedMembers = true;
				// 使用位置の検査へ渡す標準対象の返戻
				return Finish(Target);
			}
			if(
				Binding->Function != NoNode && Suffix.empty() &&
				GetBodyReturnShapeOf(Binding->Function, false, true, Binding->Name).Kind == ReturnKind::Never
			) {
				HasResolvedContract = true;
				// 解決出来ない対象の返戻
				return Finish(std::string());
			}
			if(Binding->AliasSrc != NoNode) {
				Pending.push_back({BindingOwner, Binding->AliasSrc, Suffix, ReferenceVersion});
				NodeId Src = Binding->AliasSrc;
				std::vector<NodeId> SourcePath;
				while(Src != NoNode) {
					if(
						const std::unordered_map<NodeId, NodeId>::const_iterator Found = BindingOwner->AliasSources.find(Src);
						Found != BindingOwner->AliasSources.end()
					) {
						Src = Found->second;
						break;
					}
					SourcePath.push_back(Src);
					// 値を囲む括弧と受手の無い関数参照は，内側の名前の束縛を辿る
					if(
						(
							Syntax.Is(Src, Role::GroupingParen) ||
							Syntax.Is(Src, Role::RefExpr) && Syntax.IsTokenRole(Syntax.GetChild(Src, 0), Role::DoubleColonToken)
						) && Syntax.GetNamedChildCount(Src) == 1
					) {
						Src = Syntax.GetNamedChild(Src, 0);
						continue;
					}
					if(!Syntax.Is(Src, Role::AssignmentOperation)) break;
					if(Syntax.Is(Src, Role::CompoundAssignment)) {
						Src = NoNode;
						break;
					}
					Src = Syntax.GetFieldChild(Src, ChildRole::Right);
				}
				for(const NodeId Source : SourcePath) BindingOwner->AliasSources.emplace(Source, Src);
				// 複合代入又は供給値の欠落を確定した別名にしない事の返戻
				if(Src == NoNode) return Unresolved();
				const CalleeSummary Summary = GetCalleeSummary(Src);
				// 別名の取得時に置換される修飾名を標準対象にしない事の返戻
				if(Summary.HasMacroBinding) return Unresolved();
				// 明示的な代入の無い呼出結果のメンバーの場合の未解決の返戻
				if(Summary.HasCall && !HasCallableMember(Summary)) return Finish(std::string());
				// 別名を辿る呼出だけに循環検出の集合を用意する
				if(Seen.empty()) Seen.insert(Head);
				CalleeText SourceText = GetCalleeText(Src, Summary, Suffix);
				AliasName = std::move(SourceText.Text);
				AliasSuffix = std::move(SourceText.Suffix);
				Name = AliasName;
				TextSource = SourceText.Source;
				TextSuffix = AliasSuffix;
				Head = Summary.Head;
				if(Suffix.empty()) {
					Reference = Head;
					++ReferenceVersion;
				}
				// 既に解決を始めた先頭名へ戻った場合の未解決の返戻
				if(Head != NoNode && !Seen.insert(Head).second) return Finish(std::string());
				continue;
			}
			// 標準関数と同じ対象の関数宣言は，標準登録を隠さない
			NodeId Owner = Syntax.GetParentOf(Binding->Name), Function = NoNode;
			bool HasPtr = false;
			while(Owner != NoNode && !Syntax.Is(Owner, Role::Decl) && !IsFlowBoundary(Owner)) {
				if(Syntax.Is(Owner, Role::FunctionDeclarator)) Function = Owner;
				HasPtr = HasPtr || Syntax.Is(Owner, Role::PtrOrRefDeclarator);
				Owner = Syntax.GetParentOf(Owner);
			}
			if(
				Function != NoNode && !HasPtr && !HasCustomDefinition && Syntax.Is(Owner, Role::Decl) &&
				Profile.IsSpelling(Name, Word::StandardTerminalDecl) && Syntax.IsWord(GetResultTypeOf(Owner), Word::VoidType) &&
				!HasOwnedTarget(Owner)
			) {
				const NodeId Params = Syntax.GetFieldChild(Function, ChildRole::Params);
				const size_t Count = Syntax.GetNamedChildCount(Params);
				const bool IsJump = Profile.IsSpelling(Name, Word::StandardTerminalJump); // 整数の前に飛び先の仮引数を持つか
				const NodeId Param = Syntax.GetNamedChild(Params, IsJump), Type = Syntax.GetFieldChild(Param, ChildRole::Type);
				// 標準と同じ返戻型・仮引数の再宣言の標準名の返戻
				if(
					const NodeId Decl = Syntax.GetFieldChild(Param, ChildRole::Declarator);
					Profile.IsSpelling(Name, Word::StandardTerminalNoArgs) ?
					!Count || Count == 1 && Syntax.IsWord(Type, Word::VoidType) && Decl == NoNode :
					Count == (IsJump ? 2 : 1) && IsPlainIntType(Type) && (Decl == NoNode || Syntax.Is(Decl, Role::Identifier)) &&
					(!IsJump || Syntax.IsWord(Syntax.GetFieldChild(Syntax.GetNamedChild(Params, 0), ChildRole::Type), Word::JumpBufferType))
				) {
					// 先行する標準の導入迄に再宣言が循環した場合の未解決の返戻
					if(!Seen.insert(Binding->Name).second) return Finish(std::string());
					Pending.push_back({BindingOwner, Binding->Name, Suffix, ReferenceVersion});
					Head = Binding->Name;
					continue;
				}
			}
			// 解決出来ない対象の返戻
			return Finish(std::string());
		}
		// 解決出来ない対象の返戻
		return Finish(std::string());
	}

	/**
	 * 完全な呼出先の名前を解決する関数
	 * 供給元と宣言契約の解決費用 Q に対し O(Q)
	 * @param Head 呼出先の先頭名
	 * @param Name 修飾を含む完全な呼出先
	 * @param HasContract 非復帰の宣言契約の格納先
	 * @param IsUnknown 入力の束縛を確定出来ない場合の格納先
	 * @param ShouldCheckMembers 別名経由のメンバー再代入を調べるか
	 * @return 標準名又は未遮蔽の名前（別対象・未確定なら空）
	 * @throws std::bad_alloc 名前又は探索列を確保出来ない場合
	 * @throws std::length_error 名前又は探索列の長さが上限を超える場合
	 * @throws std::out_of_range ノード又は名前の番号が表に無い場合
	 */
	std::string ReferenceProjection::ResolveCallName(
		const NodeId Head,
		const std::string_view Name,
		bool &HasContract,
		bool *IsUnknown,
		const bool ShouldCheckMembers
	) const {
		// 全文である事を明示した解決結果の返戻
		return ResolveCallName(Head, Name, NoNode, std::string_view(), HasContract, IsUnknown, ShouldCheckMembers);
	}

	/**
	 * 同じメンバーを供給し得る別の型の結果の合成関数
	 * 未確定の束縛と入力の定義は何れの型の物も残し，標準登録の名前は先の型の物を採る
	 * 名前の長さ L に対し O(L)
	 * @param Other 後の型の結果
	 * @throws std::bad_alloc 名前のメモリーを確保出来ない場合
	 */
	void ReferenceProjection::MemberResolution::Merge(const MemberResolution &Other) {
		// 解決結果の合成
		IsUnknown = IsUnknown || Other.IsUnknown;
		IsCustom = IsCustom || Other.IsCustom;
		IsFixed = IsFixed || Other.IsFixed;
		if(Name.empty()) Name = Other.Name;
		// 終了
		return;
	}

	/**
	 * 型の名前が表す入力のクラスの取得関数
	 * 束縛の照会費用 Q に対し O(Q)
	 * @param Type 型の名前
	 * @return 名前を導入したクラスの定義（修飾名と，クラス以外が導入した名前は無）
	 * @throws std::bad_alloc 束縛の事実を確保出来ない場合
	 * @throws std::length_error 束縛の範囲の上限を超える場合
	 * @throws std::out_of_range ノード又は名前の番号が表に無い場合
	 */
	NodeId ReferenceProjection::GetClassOf(const NodeId Type) const {
		// 名前の供給元の照会
		// 修飾名の返戻
		if(Syntax.GetChildCount(Type)) return NoNode;
		const BindingFact Fact = Syntax.GetBindingFact(Type, std::string_view());
		// 供給元の無い名前の返戻
		if(!Fact.Source) return NoNode;
		const NodeId Class = Syntax.GetParentOf(Fact.Source->Name);
		// 名前を導入したクラスの返戻
		return Syntax.Is(Class, Role::MemberOwner) && Syntax.GetFieldChild(Class, ChildRole::Name) == Fact.Source->Name ?
		Class :
		NoNode;
	}

	/**
	 * 仮引数がメソッドの受手として表すクラスの取得関数
	 * 型に属する操作とするデコレーターは，標準対象の登録と束縛で確認する
	 * 初回はデコレーターの数 D と其の束縛の解決費用 Q に対し O(1 + D Q)，再照会は期待値 O(1)
	 * @param Param 仮引数の名前
	 * @return クラスの本体に直に置いたメソッドの最初の仮引数なら其のクラス，其の他は無
	 * @throws std::bad_alloc 名前又は結果のメモリーを確保出来ない場合
	 * @throws std::length_error 名前又は結果の表の上限を超える場合
	 * @throws std::out_of_range ノード又は名前の番号が表に無い場合
	 */
	NodeId ReferenceProjection::GetReceiverClass(const NodeId Param) const {
		// 所属するメソッドの照合
		const NodeId Params = Syntax.GetParentOf(Param), Method = Syntax.GetParentOf(Params);
		// 最初の仮引数を受手とするメソッドの物でない仮引数の返戻
		if(
			!Syntax.GetRules().HasFunctionLocalBindings || Syntax.GetNamedChild(Params, 0) != Param ||
			!Syntax.Is(Method, Role::FunctionScope)
		) return NoNode;
		const auto [Entry, IsNew] = ReceiverClasses.try_emplace(Param, NoNode);
		// 確認済のクラスの返戻
		if(!IsNew) return Entry->second;
		NodeId Body = Syntax.GetParentOf(Method);
		for(; Syntax.Is(Body, Role::MemberWrapper); Body = Syntax.GetParentOf(Body)) {
			for(const NodeId Decorator : Syntax.GetChildrenOf(Body)) if(Syntax.Is(Decorator, Role::DeclDecorator)) {
				const std::string Target = ResolveReference(Syntax.GetNamedChild(Decorator, 0));
				// 型に属する操作の仮引数の返戻
				if(Profile.GetBindingKindOf(*Syntax.GetDefOf(Decorator), Target).Roles.test(static_cast<size_t>(Role::MemberTypeOperation))) {
					return NoNode;
				}
			}
		}
		if(
			const NodeId Class = Syntax.GetParentOf(Body);
			Syntax.Is(Body, Role::MemberOrderBody) && Syntax.Is(Class, Role::MemberOwner)
		) Entry->second = Class;
		// 受手のクラスの返戻
		return Entry->second;
	}

	/**
	 * 型の名前に続くメンバーの標準登録の解決関数
	 * 関数の呼出と同じ束縛の解決を，型の名前とメンバーの修飾名へ適用する
	 * 型の構造 S と束縛・別名の解決費用 Q に対し O(S + Q)
	 * @param Type 型の名前
	 * @param Suffix 型の名前に続くメンバーの修飾
	 * @return 標準登録の名前と未確定性（登録の無い対象は空）
	 * @throws std::bad_alloc 名前又は探索列を確保出来ない場合
	 * @throws std::length_error 名前又は探索列の長さが上限を超える場合
	 * @throws std::out_of_range ノード又は名前の番号が表に無い場合
	 */
	ReferenceProjection::MemberResolution ReferenceProjection::ResolveTypeMember(
		const NodeId Type,
		const std::string &Suffix
	) const {
		// 型の修飾名の照会
		MemberResolution Result;
		const CalleeSummary Summary = GetCalleeSummary(Type);
		// 名前だけでは表さない型と，初期値から推論する型の返戻
		if(
			Summary.Head == NoNode || Summary.HasCall || Summary.HasMacroBinding || Syntax.Is(Type, Role::PlaceholderTypeSpecifier) ||
			Syntax.IsWord(Type, Word::InferredType)
		) return Result;
		Result.IsFixed = true;
		bool HasContract = false;
		const CalleeText Text = GetCalleeText(Type, Summary, Suffix);
		std::string Name = ResolveCallName(Summary.Head, Text.Text, Text.Source, Text.Suffix, HasContract, &Result.IsUnknown);
		if(Profile.IsSpelling(Name, Word::TerminatingCall)) Result.Name = std::move(Name);
		// 型の修飾名の解決結果の返戻
		return Result;
	}

	/**
	 * 入力のクラスが基底から継ぐメンバーの標準登録の解決関数
	 * 同じ名前のメンバーを入力の何れかのクラスが定義する場合は，標準登録を使わない
	 * 初めて訪問するクラスの数 C，基底の数 B と束縛の解決費用 Q に対し期待値 O(C + B Q)，再照会は O(1)
	 * @param Class クラスの定義
	 * @param Suffix 型の名前に続くメンバーの修飾
	 * @return 標準登録の名前と未確定性
	 * @throws std::bad_alloc 名前・結果・作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 名前・結果・作業列の上限を超える場合
	 * @throws std::out_of_range ノード又は名前の番号が表に無い場合
	 */
	ReferenceProjection::MemberResolution ReferenceProjection::ResolveClassMember(
		const NodeId Class,
		const std::string &Suffix
	) const {
		// 基底を先に解決する走査の準備
		const std::string_view Member = std::string_view(Suffix).substr(Syntax.GetRules().ImportPathSeparator.size());
		const auto GetBases = [this](const NodeId Owner) -> std::vector<NodeId> {
			// 名前の無いトークンとキーワード実引数を除く基底の収集
			std::vector<NodeId> Bases;
			for(const NodeId Base : Syntax.GetChildrenOf(Syntax.GetFirstNamedChildWithRole(Owner, Role::ArgSeq))) {
				if(Syntax.IsNamed(Base) && Syntax.GetFieldChild(Base, ChildRole::Name) == NoNode) Bases.push_back(Base);
			}
			// 記述順の基底の返戻
			return Bases;
		};
		std::vector<std::pair<NodeId, bool>> Pending{{Class, false}};
		while(!Pending.empty()) {
			const auto [Cur, HasBases] = Pending.back();
			Pending.pop_back();
			if(!HasBases) {
				const auto [Entry, IsNew] = ClassMembers[Cur].try_emplace(Suffix);
				// 解決済のクラスと循環した基底は読み直さない
				if(!IsNew) continue;
				const NodeId Body = Syntax.GetFirstNamedChildWithRole(Cur, Role::MemberOrderBody);
				if(
					AssignedMemberNames.contains(Member) || Body != NoNode && GetCallableNamesOf(Body)->Names.contains(Syntax.FindCmpName(Member))
				) {
					Entry->second.IsCustom = true;
					continue;
				}
				Pending.emplace_back(Cur, true);
				for(const NodeId Base : GetBases(Cur)) if(const NodeId Parent = GetClassOf(Base); Parent != NoNode) {
					Pending.emplace_back(Parent, false);
				}
				continue;
			}
			MemberResolution Result;
			for(const NodeId Base : GetBases(Cur)) {
				Result.Merge(ResolveTypeMember(Base, Suffix));
				if(const NodeId Parent = GetClassOf(Base); Parent != NoNode) Result.Merge(ClassMembers.at(Parent).at(Suffix));
			}
			ClassMembers.at(Cur).at(Suffix) = std::move(Result);
		}
		// 共有した解決結果の返戻
		return ClassMembers.at(Class).at(Suffix);
	}

	/**
	 * 型に属するメンバーの登録名の末尾の名前かの判定関数
	 * 登録名の数 M と名前の長さ L に対し O(M L)
	 * @param Name メンバーの名前
	 * @return 区切とメンバーの名前で終わる登録名が在れば `true`
	 */
	bool ReferenceProjection::IsRegisteredMember(const std::string_view Name) const {
		// 型に属するメンバーの登録の照合
		// 同じ名前のメンバーの登録の有無の返戻
		return std::ranges::any_of(
			Syntax.GetRules().Words[static_cast<size_t>(Word::TerminatingCall)],
			[Name, Separator = Syntax.GetRules().ImportPathSeparator](const std::string_view Target) -> bool {
				// 区切とメンバーの名前で終わる登録名かの返戻
				return Target.ends_with(Name) && Target.substr(0, Target.size() - Name.size()).ends_with(Separator);
			}
		);
	}

	/**
	 * 呼出先と同じ修飾への明示的な代入の有無の判定関数
	 * 同じ長さの修飾を導入する範囲だけで全文を読む
	 * 先頭名を導入する範囲の数 S，呼出先の長さ B と範囲の照会費用 Q に対し期待値 O(S + B + Q)
	 * @param Function 呼出先の式
	 * @param Summary 呼出先の要約
	 * @param Suffix 式に続く完全な修飾
	 * @return 呼出位置を囲む範囲の何れかで，先頭名の同じ修飾へ代入すれば `true`
	 * @throws std::bad_alloc テキスト又は範囲の記録を確保出来ない場合
	 * @throws std::length_error テキスト又は範囲の表の上限を超える場合
	 * @throws std::out_of_range ノード又は名前の番号が表に無い場合
	 */
	bool ReferenceProjection::HasMemberAssignment(
		const NodeId Function,
		const CalleeSummary &Summary,
		const std::string &Suffix
	) const {
		// 先頭名を導入する範囲の照会
		const std::string_view HeadName = Syntax.GetLexemeOf(Summary.Head);
		const uint32_t NameIdx = GetCallHeadNameIdx(Summary.Head, HeadName);
		const size_t MemberSize = Summary.TextSize - HeadName.size() + Suffix.size();
		std::string Member;
		for(
			NodeId Scope = GetScopeOf(Summary.Head);
			Scope != NoNode && NameIdx;
			Scope = Scope == Syntax.GetRoot() ? NoNode : GetScopeOf(Syntax.GetParentOf(Scope))
		) {
			#if !defined(ShaveFormatRefFacts)
			Scope = Syntax.GetBindingSourceScope(Scope, NameIdx);
			if(Scope == NoNode) break;
			#endif
			const CallableNameOwner Names = GetCallableNamesOf(Scope);
			const std::unordered_map<uint32_t, std::unordered_set<size_t>>::const_iterator Sizes = Names->MemberSizes.find(NameIdx);
			if(Sizes == Names->MemberSizes.end() || !Sizes->second.contains(MemberSize)) continue;
			if(Member.empty()) Member = (Syntax.GetText(Function) + Suffix).substr(HeadName.size());
			// 同じ修飾への代入が在る事の返戻
			if(Names->MemberAssignments.contains(Member)) return true;
		}
		// 同じ修飾への代入が無い事の返戻
		return false;
	}

	/**
	 * 受手の型に属するメンバーの標準登録の解決関数
	 * 受手の型は，メソッドの受手・宣言の型・初期値の構築から読み，其の他の供給値からは推測しない（整形仕様 5.7.1）
	 * 宣言子と初期値の構造 S，束縛とクラスの解決費用 Q に対し O(S + Q)
	 * @param Head 受手の名前
	 * @param Access 受手とメンバーを繋ぐ綴り
	 * @param Member メンバーの名前
	 * @param HasVal 受手の現在の値を確定出来るか
	 * @return 標準登録の名前と未確定性
	 * @throws std::bad_alloc 名前・結果・作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 名前・結果・作業列の上限を超える場合
	 * @throws std::out_of_range ノード又は名前の番号が表に無い場合
	 */
	ReferenceProjection::MemberResolution ReferenceProjection::ResolveReceiverMember(
		const NodeId Head,
		const std::string_view Access,
		const NodeId Member,
		const bool HasVal
	) const {
		// 受手の導入の照会
		const std::string_view Name = Syntax.GetLexemeOf(Member);
		const std::string Suffix = std::string(Syntax.GetRules().ImportPathSeparator) + std::string(Name);
		const BindingFact Fact = Syntax.GetBindingFact(Head, std::string(Access) + std::string(Name));
		// 導入の無い受手と，メンバーの再代入又はインポートが供給する受手の返戻
		if(!Fact.Source || !Fact.Source->Member.empty() || !Fact.Source->Target.empty()) return {};
		// メソッドの受手のクラスから解決した結果の返戻
		if(const NodeId Class = GetReceiverClass(Fact.Source->Name); Class != NoNode) return ResolveClassMember(Class, Suffix);
		// 受手の名前を宣言子で包む宣言の型と，現在の値が構築又は変換する型の取得
		// 変数の型が代入で変わらない言語では，宣言の型を値の供給元でなく名前の導入から読む
		NodeId Site = Syntax.GetParentOf(Syntax.GetRules().HasFixedVarTypes && Fact.Decl != NoNode ? Fact.Decl : Fact.Source->Name);
		NodeId Val = HasVal ? Fact.Source->AliasSrc : NoNode;
		while(
			Syntax.GetFieldChild(Site, ChildRole::Type) == NoNode &&
			(Syntax.GetBindingSyntax(Site) == BindingSyntax::Declarator || Syntax.GetBindingSyntax(Site) == BindingSyntax::NamePattern)
		) Site = Syntax.GetParentOf(Site);
		while(
			Syntax.GetNamedChildCount(Val) == 1 && (
				Syntax.Is(Val, Role::ExprList) || Syntax.Is(Val, Role::GroupingParen) ||
				Syntax.Is(Val, Role::UnaryOperation) && Syntax.IsTokenRole(Syntax.GetChild(Val, 0), Role::AmpersandToken)
			)
		) Val = Syntax.GetNamedChild(Val, 0);
		const NodeId Declared = Syntax.IsBindingFunction(Site) ? NoNode : Syntax.GetFieldChild(Site, ChildRole::Type);
		NodeId Constructed = Syntax.GetFieldChild(Val, ChildRole::Type);
		if(Constructed == NoNode && Syntax.GetFieldChild(Val, ChildRole::Object) == NoNode) {
			Constructed = Syntax.GetFieldChild(Val, ChildRole::Function);
		}
		MemberResolution Result;
		for(NodeId Type : {Declared, Constructed}) {
			// ポインターと型の注記は，指す型の名前を読む
			while(Syntax.GetNamedChildCount(Type) == 1 && (Syntax.Is(Type, Role::PtrType) || Syntax.Is(Type, Role::TypeAnnotation))) {
				Type = Syntax.GetNamedChild(Type, 0);
			}
			// 宣言の型から解決した場合は，初期値を読まない
			if(Type == NoNode || !Result.Name.empty()) continue;
			Result.Merge(ResolveTypeMember(Type, Suffix));
			if(const NodeId Class = GetClassOf(Type); Class != NoNode) Result.Merge(ResolveClassMember(Class, Suffix));
		}
		// 受手の型から解決した結果の返戻
		return Result;
	}

	/**
	 * 言語・標準ライブラリーの終端名に束縛される呼出かの判定関数
	 * 未収集の呼出先のノード数 N，実引数の数 A と其の名前の長さの和 L，限定名の長さ B と導入の照会費用 Q に対し期待値 O(N + A + L + B + Q)
	 * @param Node 判定対象ノード
	 * @param IsRegisteredMacro 登録済のマクロかの格納先
	 * @return 非復帰の呼出の効果（通常復帰し得る場合は０）
	 * @throws std::bad_alloc 名前表又はテキストを確保出来ない場合
	 * @throws std::length_error 名前表又はテキストの長さが上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	uint8_t ReferenceProjection::GetCallEffects(const NodeId Node, bool &IsRegisteredMacro) const {
		// 呼出の構造と束縛の照合
		IsRegisteredMacro = false;
		const bool IsMacro = Syntax.Is(Node, Role::MacroCall);
		// 呼出の括弧を省略した語（PHP の `die`）は，括弧を持つ呼出と同じ引数無の呼出として読む（整形仕様 5.7）
		const bool IsImplicit = Syntax.Is(Node, Role::ImplicitCallName) ||
		Syntax.IsWord(Node, Word::BareCall) && !Syntax.Is(Syntax.GetParentOf(Node), Role::QualifiedNameNode);
		// 判定結果の返戻
		if(!IsMacro && !Syntax.Is(Node, Role::CallNode) && !IsImplicit) return 0;
		if(IsImplicit) {
			const NodeId Parent = Syntax.GetParentOf(Node);
			const KindDef *const Def = Syntax.GetDefOf(Parent);
			// 宣言・別名の参照元・明示した呼出の名前を実行にしない事の返戻
			// 呼出の受手に在る識別子は，引数無の呼出として評価され得る
			if(
				Syntax.HasField(Node, ChildRole::Name) || Def && Def->Bindings.ValueInput == ChildRole::Alias ||
				Syntax.Is(Parent, Role::CallNode) && !Syntax.HasField(Node, ChildRole::Object)
			) return 0;
			const BindingFact Binding = Syntax.GetBindingFact(Node);
			NodeId Introduced = Binding.Decl;
			if(Introduced == NoNode) {
				// ブロックの中で導入した名前と，仮引数又は呼出として先に現れた名前は，宣言でなく，使用位置と其れを囲むブロックの前の代入から導入を読む
				const BindingFact Supplied = Syntax.GetBindingFact(Node, std::string_view());
				const NodeId Source = Supplied.Source ? Supplied.Source->Name : NoNode, Owner = GetScopeOf(Source);
				NodeId Scope = GetScopeOf(Node);
				while(Scope != Owner && Syntax.Is(Syntax.GetParentOf(Scope), Role::InvocationBody)) {
					Scope = GetScopeOf(Syntax.GetParentOf(Scope));
				}
				if(Scope == Owner) Introduced = Source;
			}
			const NodeId Declaration = Syntax.GetParentOf(Introduced);
			const BindingSyntax Shape = Syntax.GetBindingSyntax(Declaration);
			const KindDef *const DeclarationDef = Syntax.GetDefOf(Declaration);
			// 代入先・導入名・ローカル変数の読取を引数無の呼出として解決しない事の返戻
			if(
				Binding.IsDecl || Binding.IsWrite ||
				Shape == BindingSyntax::Declarator && DeclarationDef && DeclarationDef->Bindings.ValueInput != ChildRole::Alias ||
				Shape == BindingSyntax::NamePattern || Shape == BindingSyntax::Param || Shape == BindingSyntax::Params ||
				Shape == BindingSyntax::Pattern || Shape == BindingSyntax::RestPattern || Shape == BindingSyntax::Write
			) return 0;
		}
		NodeId Function = IsImplicit ? Node : GetCallTarget(Node), Method = NoNode;
		if(Profile.GetReading().HasPreprocMacros) {
			// 文を始める語は式の名前に為らず，其れを呼出先・実引数に持つ物は，展開の先で制御を移し得る未展開マクロ呼出である（整形仕様 5.7.1）
			const auto IsStmtWord = [this](const NodeId Part) -> bool {
				// 名前として読んだ，文を始める語かの返戻
				return Syntax.Is(Part, Role::Identifier) && !Syntax.GetChildCount(Part) && Profile.IsStmtWord(Syntax.GetLexemeOf(Part));
			};
			// 未展開マクロ呼出の未確定な効果の返戻
			if(IsStmtWord(Function) || std::ranges::any_of(Syntax.GetChildrenOf(Syntax.GetFieldChild(Node, ChildRole::Args)), IsStmtWord)) {
				return UnknownCallEffect;
			}
		}
		if(Syntax.Is(Node, Role::MethodInvocation) || Syntax.Is(Node, Role::ReceiverCall)) {
			const NodeId Object = Syntax.GetFieldChild(Node, ChildRole::Object);
			Method = Syntax.GetFieldChild(Node, Syntax.Is(Node, Role::ReceiverCall) ? ChildRole::Function : ChildRole::Name);
			// 呼出先の名前を持たない対象の返戻
			if(Method == NoNode) return 0;
			Function = UnwrapCallTarget(Object == NoNode ? Method : Object);
			if(Object == NoNode) Method = NoNode;
		}
		// 末尾名が終端先へ解決され得ない属性呼出の返戻
		if(
			!IsMacro && Syntax.GetRules().HasFunctionLocalBindings && Syntax.Is(Function, Role::Attribute) &&
			CanSkipMemberResolution(Function, Method)
		) return 0;
		const CalleeSummary Summary = GetCalleeSummary(Function);
		if(Summary.HasMacroBinding || Method != NoNode && Syntax.GetNode(Method).Facts.Has(ConstraintKind::MacroBinding)) {
			// 修飾名の末尾を含むマクロ置換の未確定な効果の返戻
			return UnknownCallEffect;
		}
		const std::string Suffix = Method == NoNode ? std::string() : "." + Syntax.GetText(Method);
		// 明示的なメンバー代入の無い呼出結果の場合の効果無の返戻
		if(Summary.HasCall && !HasCallableMember(Summary)) return 0;
		const NodeId Head = Summary.Head;
		const bool IsLeaf = Function != NoNode && Syntax.GetNode(Function).Children.empty();
		const CalleeText Text = IsLeaf && Suffix.empty() ? CalleeText{} : GetCalleeText(Function, Summary, Suffix);
		const std::string_view CallName =
		IsLeaf && Suffix.empty() ? std::string_view(Syntax.GetNode(Function).Lexeme) : std::string_view(Text.Text);
		bool HasContract = false, IsUnknown = false;
		std::string Name = ResolveCallName(Head, CallName, Text.Source, Text.Suffix, HasContract, &IsUnknown);
		// 変数が別の型の値も指し得る言語では，受手の値が一意に定まらなくても，メンバーの名前だけで終端し得ない事が定まる
		if(IsUnknown && !IsMacro && !HasContract && !Syntax.GetRules().HasFixedVarTypes) {
			IsUnknown = !CanSkipMemberResolution(Function, Method);
		}
		// メソッドの標準登録は，受手の名前でなく受手の型の名前から照会する
		if(
			!IsMacro && !HasContract && (!IsUnknown || Syntax.GetRules().HasFixedVarTypes) &&
			!Profile.IsSpelling(Name, Word::TerminatingCall)
		) {
			const NodeId Operator = Method == NoNode ? Syntax.GetChild(Function, 1) : NoNode;
			const bool IsAccess = Syntax.GetChildCount(Function) == 3 &&
			(Syntax.IsTokenRole(Operator, Role::DotToken) || Syntax.IsTokenRole(Operator, Role::MemberAccessArrow));
			const NodeId Member = IsAccess ? Syntax.GetChild(Function, 2) : Method;
			if(Member != NoNode && !Syntax.GetChildCount(Member)) {
				MemberResolution Resolved;
				Resolved.IsFixed = !IsRegisteredMember(Syntax.GetLexemeOf(Member));
				if(!Resolved.IsFixed && Head == (IsAccess ? Syntax.GetChild(Function, 0) : Function)) {
					Resolved = ResolveReceiverMember(Head, IsAccess ? Syntax.GetLexemeOf(Operator) : std::string_view("."), Member, !IsUnknown);
				}
				// 代入で受手の値が一意に定まらなくても，メンバーの対象は受手の型だけで定まる
				// 非復帰の契約を宣言した名前のメンバーは，受手の型の宣言を確定する迄，通常復帰の対象にしない
				if(
					!IsUnknown || Resolved.IsFixed && !HasMemberAssignment(Function, Summary, Suffix) &&
					(CanSkipMemberResolution(Function, Member) || !NoReturnMemberNames.contains(Syntax.GetLexemeOf(Member)))
				) {
					IsUnknown = Resolved.IsUnknown;
					if(!Resolved.IsCustom && !Resolved.Name.empty()) Name = std::move(Resolved.Name);
				}
			}
		}
		Projected.Nodes[Node].Facts.EditExtra().Reference = IsMacro ?
		MakeMacroReference(
			Head,
			Text.Source == NoNode ? std::string(CallName) : Syntax.GetText(Text.Source) + Text.Suffix,
			Name,
			IsUnknown
		) :
		std::make_shared<ReferenceFacts>(ReferenceFacts{Name, Profile.ReadWordMeanings(Name), IsUnknown});
		// 未確定の呼出を通常復帰の既定値へ戻さない事の返戻
		if(IsUnknown) return UnknownCallEffect;
		IsRegisteredMacro =
		IsMacro && (Profile.IsSpelling(Name, Word::OrdinaryMacro) || Profile.IsSpelling(Name, Word::TerminatingMacro));
		// 判定結果の返戻
		if(!HasContract && !Profile.IsSpelling(Name, IsMacro ? Word::TerminatingMacro : Word::TerminatingCall)) return 0;
		// プロセス終了の効果の返戻
		if(Profile.IsSpelling(Name, Word::ProcessExitCall)) return ProcessExitEffect;
		// 標準の終了例外の効果の返戻
		if(Profile.IsSpelling(Name, Word::SystemExitCall)) return SystemExitEffect;
		// タグに対応する脱出は例外の捕捉へ渡さない
		if(Profile.IsSpelling(Name, Word::NonExceptionExitCall)) return TransferEffect;
		// 対応するタグが無い場合は例外として伝播し得る脱出の返戻
		if(Profile.IsSpelling(Name, Word::TaggedThrowCall)) return TransferEffect | ThrowEffect;
		// 非復帰の契約に依る未確定又は送出の効果の返戻
		return HasContract ? UnknownExitEffect : ThrowEffect;
	}

	/**
	 * トークン列の修飾されたマクロ名の解決関数
	 * 修飾の深さ D，名前長 L と束縛の照会量 Q に対し O(D + L + Q)
	 * @param Head マクロ名の最後の識別子
	 * @return 解決した役割と，変更を照会する束縛の事実
	 * @throws std::bad_alloc 名前又は作業列を確保出来ない場合
	 * @throws std::length_error 名前又は作業列が長さの上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	std::shared_ptr<const ReferenceFacts> ReferenceProjection::ResolveTokenMacro(NodeId Head) const {
		// 修飾名の組立の準備
		// 修飾を遡り，記述順に名前を組み立てる
		std::vector<NodeId> Parts{Head};
		while(Syntax.Is(Syntax.GetPrevSibling(Head), Role::ScopeQualifierToken)) {
			const NodeId Separator = Syntax.GetPrevSibling(Head), Prev = Syntax.GetPrevSibling(Separator);
			if(!Syntax.Is(Prev, Role::Identifier)) break;
			Parts.push_back(Separator);
			Parts.push_back(Prev);
			Head = Prev;
		}
		std::string Name;
		for(std::vector<NodeId>::const_reverse_iterator It = Parts.crbegin(); It != Parts.crend(); ++It) Name += Syntax.GetText(*It);
		bool HasContract = false;
		// 束縛を照合した名前の返戻
		return MakeMacroReference(Head, Name, ResolveCallName(Head, Name, HasContract));
	}

	/**
	 * 呼出効果と捕捉条件を確定する関数
	 * 対象の参照先の解決費用 Q に対し O(Q)
	 * @param Node 既存の走査が訪問したノード
	 * @param IsInHandler 捕捉条件の内側か
	 * @throws std::bad_alloc 参照先の事実を確保出来ない場合
	 * @throws std::length_error 文字列又は作業列の長さが格納先の上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	void ReferenceProjection::RecordFacts(const NodeId Node, const bool IsInHandler) const {
		// 呼出の効果と捕捉条件の記録
		if(
			Syntax.Is(Node, Role::CallNode) || Syntax.Is(Node, Role::ImplicitCallName) || Syntax.Is(Node, Role::MacroCall) ||
			Syntax.IsWord(Node, Word::BareCall)
		) {
			bool IsRegisteredMacro = false;
			Projected.Nodes[Node].Facts.CallEffects = GetCallEffects(Node, IsRegisteredMacro);
			Projected.Nodes[Node].Facts.IsRegisteredMacro = IsRegisteredMacro;
		}
		if(IsInHandler && Syntax.IsNamed(Node) && !Syntax.GetChildCount(Node)) {
			bool HasContract = false;
			const std::string Name = ResolveCallName(Node, Syntax.GetText(Node), HasContract);
			Projected.Nodes[Node].Facts.EditExtra().Reference =
			std::make_shared<ReferenceFacts>(ReferenceFacts{Name, Profile.ReadWordMeanings(Name)});
		}
		if(
			Syntax.Is(Node, Role::ExclamationToken) && Syntax.Is(Syntax.GetParentOf(Node), Role::PreservedTokenSeq) &&
			Syntax.Is(Syntax.GetNextSibling(Node), Role::PreservedTokenSeq) && Syntax.Is(Syntax.GetPrevSibling(Node), Role::Identifier)
		) {
			const NodeId Head = Syntax.GetPrevSibling(Node);
			Projected.Nodes[Head].Facts.EditExtra().Reference = ResolveTokenMacro(Head);
		}
		if(Syntax.Is(Node, Role::MacroCall)) {
			if(
				const NodeId Macro = Syntax.GetFieldChild(Node, ChildRole::Macro);
				Macro != NoNode && Projected.Nodes[Node].Facts.GetExtra().Reference
			) Projected.Nodes[Macro].Facts.EditExtra().Reference = Projected.Nodes[Node].Facts.GetExtra().Reference;
			else if(Macro != NoNode) {
				NodeId Head = Macro;
				while(Syntax.GetChildCount(Head)) Head = Syntax.GetNamedChild(Head, 0);
				bool HasContract = false;
				const std::string Name = ResolveCallName(Head, Syntax.GetText(Macro), HasContract);
				Projected.Nodes[Macro].Facts.EditExtra().Reference = MakeMacroReference(Head, Syntax.GetText(Macro), Name);
			}
		}
		// 終了
		return;
	}

	/**
	 * 参照先の名前を既存の束縛解決で確認する関数
	 * 参照の構造 S と束縛・別名の解決費用 Q に対し O(S + Q)
	 * @param Node デコレーター又はアノテーションの対象，宣言呼出の操作名
	 * @param CanInvokeConstructor アノテーションのコンストラクター参照を許すか
	 * @return 確認した対象名（値を求める呼出又は未確定の対象は空）
	 * @throws std::bad_alloc 構造・束縛・テキストのメモリーを確保出来ない場合
	 * @throws std::length_error 名前又は作業列の上限を超える場合
	 * @throws std::out_of_range ノード又は名前の番号が表に無い場合
	 */
	std::string ReferenceProjection::ResolveReference(const NodeId Node, const bool CanInvokeConstructor) const {
		// 修飾の対象の解決
		NodeId Target = UnwrapCallTarget(Node);
		if(CanInvokeConstructor && Syntax.Is(Target, Role::CallNode)) Target = GetCallTarget(Target);
		const CalleeSummary Summary = GetCalleeSummary(Target);
		// 参照先の値を確定出来ない事の返戻
		if(Summary.Head == NoNode || Summary.HasCall) return {};
		bool HasContract = false;
		const CalleeText Text = GetCalleeText(Target, Summary);
		// 同じ束縛解決の結果の返戻
		return ResolveCallName(Summary.Head, Text.Text, Text.Source, Text.Suffix, HasContract);
	}

	/**
	 * 読違と祖先の所属を未取得にする生成関数
	 * O(1)
	 */
	SourceProjector::ReadingFact::ReadingFact() noexcept : IsCall(false),
	IsComparison(false),
	IsLeadArgParen(false),
	HasCallContext(false),
	IsInCallArguments(false) {} // 判定と所属の初期化

	/**
	 * ノード数の取得関数
	 * O(1)
	 * @return 参照する列のノード数
	 */
	size_t SourceProjector::ParsedNodes::GetSize() const {
		// 参照する列の長さの返戻
		return References.empty() ? Nodes.size() : References.size();
	}

	/**
	 * 元の解析文脈を保つノードの取得関数
	 * O(1)
	 * @param Idx 列内の位置
	 * @return 所有者が保持するノードの値
	 */
	TSNode SourceProjector::ParsedNodes::operator[](const size_t Idx) const {
		// 記録の所有者からの値の返戻
		return References.empty() ? Nodes[Idx] : *References[Idx];
	}

	/**
	 * 外部の値の列を参照する生成関数
	 * O(1)
	 * @param Nodes 呼出の間は生存する値の列
	 */
	SourceProjector::ParsedNodes::ParsedNodes(const std::span<const TSNode> Nodes) : Nodes(Nodes) {} // 値の列の参照
	/**
	 * 構文木の記録の参照列からの生成関数
	 * O(1)
	 * @param References 呼出の間は生存する参照列とノードの所有者
	 */
	SourceProjector::ParsedNodes::ParsedNodes(const std::vector<const TSNode *> &References) : References(References) {} // 記録の参照

	/**
	 * コメント以外の３つの子を取得する関数
	 * ４番目のコードの子迄の子数 C と親子表の準備費用 R に対し平均 O(C + R)
	 * @param SrcTree 解析結果
	 * @param Node ノード
	 * @param Children 子の格納先（`true` の場合だけ全要素が有効）
	 * @return コメント以外の子が丁度３つなら `true`
	 * @throws std::bad_alloc 未構築の親子表のメモリーを確保出来ない場合
	 * @throws std::length_error 未構築の親子表の要素数が上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	bool SourceProjector::IsCodeTripleReadSuccessful(
		const ::ParsedTree &SrcTree,
		const TSNode Node,
		std::array<TSNode, 3> &Children
	) {
		// 子の３つ組の収集
		// 子の記録を読み，３つ組でない事が確定した時点で打ち切る
		size_t Count = 0;
		for(const ParsedChild &Child : SrcTree.GetChildrenOf(Node)) {
			if(SrcTree.GetProfile().GetKindOf(Child.Symbol).Roles.test(static_cast<size_t>(Role::Comment))) continue;
			// ４番目のコードの子を持つ事の返戻
			if(Count == Children.size()) return false;
			Children[Count++] = Child.Node;
		}
		// ３つの子を持つ事の返戻
		return Count == Children.size();
	}

	/**
	 * 空白・コメント・解析用の括弧を除くトークンの範囲の収集関数（整形仕様 5.6）
	 * 文法が子に出さず子の間の原文にだけ残るトークン（C# の修飾子付の暗黙型のラムダの仮引数 `(ref x) => x` の `(` 等）を，空白とコメントを除いて切り出す
	 * コメントの前置区切（全角スペースを含む）はコメントの配置が扱う為，トークンに含めない（整形仕様 8.5）
	 * 間隙のバイト数 B，コメント数 C，解析用の位置数 P，前置区切の走査と入力取得の総費用 Q に対し O(B log(2 + P) + C + log(2 + C) + Q)
	 * @param SrcTree コメントを分離した解析結果
	 * @param From 間隙の開始位置
	 * @param To 間隙の終了位置
	 * @param Gaps 間隙から除くコメントの範囲と解析用の括弧の位置
	 * @param Tokens トークンの範囲の格納先（領域を再使用する）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	void SourceProjector::CollectHiddenTokens(
		const ::ParsedTree &SrcTree,
		const uint32_t From,
		const uint32_t To,
		const GapExclusions &Gaps,
		std::vector<std::pair<uint32_t, uint32_t>> &Tokens
	) {
		// 間隙から除くコメントと読取規則の準備
		Tokens.clear();
		// 空の間隙はトークン・コメント・挿入位置を持たない事の返戻
		if(From >= To) return;
		const std::vector<std::pair<uint32_t, uint32_t>> &CommentRanges = Gaps.CommentRanges;
		const ReadingRules &Reading = SrcTree.GetReading();
		std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Comment =
		std::lower_bound(CommentRanges.begin(), CommentRanges.end(), std::pair<uint32_t, uint32_t>(From, 0));
		// 補った範囲の内側かの判定
		const auto IsSynthetic = [&Gaps](const uint32_t Pos) -> bool {
			// 解析用の括弧の位置かの返戻
			return std::binary_search(Gaps.SyntheticPositions.begin(), Gaps.SyntheticPositions.end(), Pos);
		};
		// 次のコメントの前置区切の始まり
		uint32_t Lead = Comment == CommentRanges.end() ? To : TextEdit::SeparatorBefore(SrcTree, Reading, Comment->first).first;
		for(uint32_t Cursor = From; Cursor < To;) {
			if(Comment != CommentRanges.end() && Lead <= Cursor) {
				// 前置区切とコメントの読飛し
				Cursor = std::max(Cursor, Comment->second);
				Lead = ++Comment == CommentRanges.end() ? To : TextEdit::SeparatorBefore(SrcTree, Reading, Comment->first).first;
				continue;
			}
			if(IsSynthetic(Cursor)) {
				++Cursor;
				continue;
			}
			if(const size_t Width = TextEdit::IntertokenSpaceAt(SrcTree, Reading, Cursor)) {
				Cursor += static_cast<uint32_t>(Width);
				continue;
			}
			// 空白かコメントの前置区切の前迄のトークン
			const uint32_t Start = Cursor, Stop = std::min(To, Lead);
			while(Cursor < Stop && !IsSynthetic(Cursor) && !TextEdit::IntertokenSpaceAt(SrcTree, Reading, Cursor)) ++Cursor;
			Tokens.emplace_back(Start, Cursor);
		}
		// 終了
		return;
	}

	/**
	 * １度分割した本文から間隙のトークンを取得する関数
	 * コメント内から始まる範囲は，開始位置以後のコメントだけを除く収集の契約を保つ
	 * 本文長 B，トークン数 T，コメント数 C，照会のトークン数 K に対し初回の表の構築は O(B)，各照会は O(log(T + 1) + log(C + 1) + K)，コメント内から始まる場合は其の範囲の分割費用 Q を加える
	 * @param SrcTree コメントを分離した解析結果
	 * @param From 間隙の開始位置
	 * @param To 間隙の終了位置
	 * @param Gaps １度分割した本文と端の切出の作業領域
	 * @return 次の照会迄有効なトークンの範囲
	 * @throws std::bad_alloc 端を切る作業領域を確保出来ない場合
	 * @throws std::length_error 作業領域の要素数が上限を超える場合
	 */
	std::span<const std::pair<uint32_t, uint32_t>> SourceProjector::HiddenTokens(
		const ::ParsedTree &SrcTree,
		const uint32_t From,
		const uint32_t To,
		GapExclusions &Gaps
	) {
		// 空の間隙の返戻
		if(From >= To) return {};
		// 短い空白だけの間隙は，共有トークン表を検索せずに確定出来る
		// 読む長さを制限し，重なる長い間隙を各祖先で再走査しない
		if(To - From < 17) { // １６バイト迄は共有表を引かず直接走査
			uint32_t Cursor = From;
			while(Cursor < To) {
				const size_t Width = TextEdit::IntertokenSpaceAt(SrcTree, SrcTree.GetReading(), Cursor);
				if(!Width || Width > To - Cursor) break;
				Cursor += static_cast<uint32_t>(Width);
			}
			// 分割で全て除かれる空白の範囲の返戻
			if(Cursor == To) return {};
		}
		if(
			const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Comment =
			std::lower_bound(Gaps.CommentRanges.begin(), Gaps.CommentRanges.end(), std::pair<uint32_t, uint32_t>(From, 0));
			Comment != Gaps.CommentRanges.begin() && std::prev(Comment)->second > From
		) {
			CollectHiddenTokens(SrcTree, From, To, Gaps, Gaps.Buffer);
			// コメントの途中から開始する範囲を分割した結果の返戻
			return Gaps.Buffer;
		}
		// 短い空白だけでは確定出来ない最初の照会での本文の分割（同じ投影の以後の照会で共有）
		if(!Gaps.HasTokens) {
			CollectHiddenTokens(SrcTree, 0, static_cast<uint32_t>(SrcTree.size()), Gaps, Gaps.Tokens);
			Gaps.HasTokens = true;
		}
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator First = std::partition_point(
			Gaps.Tokens.begin(),
			Gaps.Tokens.end(),
			[From](const std::pair<uint32_t, uint32_t> &Range) -> bool {
				// 開始位置より前に終わる範囲かの返戻
				return Range.second <= From;
			}
		);
		// トークンの無い間隙の返戻
		if(First == Gaps.Tokens.end() || First->first >= To) return {};
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Last = First->second >= To ?
		std::next(First) :
		std::lower_bound(std::next(First), Gaps.Tokens.cend(), std::pair<uint32_t, uint32_t>(To, 0));
		// 端を切らずに共有する範囲の返戻
		if(First->first >= From && std::prev(Last)->second <= To) return {First, Last};
		Gaps.Buffer.assign(First, Last);
		Gaps.Buffer.front().first = std::max(Gaps.Buffer.front().first, From);
		Gaps.Buffer.back().second = std::min(Gaps.Buffer.back().second, To);
		// 作業領域で端だけを切った範囲の返戻
		return Gaps.Buffer;
	}

	/**
	 * 隠れたトークンの開きの括弧の数から閉じの括弧の数を引いた数の取得関数（整形仕様 2.2，5.4）
	 * 読み飛ばしたトークンの後に在り，構文木がコメントとして持たないコメントと，引用で囲むリテラルの本文は数えない
	 * 間隙のバイト数 B，コメントの記法と引用の登録数 W，隠れたトークンの照会の費用 Q に対し O(B W + Q)
	 * @param SrcTree コメントを分離した解析結果
	 * @param From 間隙の開始位置
	 * @param To 間隙の終了位置
	 * @param Gaps １度分割した本文と端の切出の作業領域
	 * @return 開きの括弧の数から閉じの括弧の数を引いた数
	 * @throws std::bad_alloc 端を切る作業領域を確保出来ない場合
	 * @throws std::length_error 作業領域の要素数が上限を超える場合
	 */
	int SourceProjector::GetHiddenBracketBalance(
		const ::ParsedTree &SrcTree,
		const uint32_t From,
		const uint32_t To,
		GapExclusions &Gaps
	) {
		const std::string_view Text = std::string_view(SrcTree).substr(0, To);
		int Balance = 0;
		uint32_t Pos = From;
		for(const auto &[Start, End] : HiddenTokens(SrcTree, From, To, Gaps)) for(Pos = std::max(Pos, Start); Pos < End;) {
			if(const size_t Size = CommentRepository::GetLeadingSize(SrcTree.GetRules().Notation, Text.substr(Pos))) {
				Pos += static_cast<uint32_t>(Size);
				continue;
			}
			const std::vector<LiteralReading>::const_iterator Literal = std::ranges::find_if(
				SrcTree.GetReading().Literals,
				[Rest = Text.substr(Pos)](const LiteralReading &Candidate) -> bool {
					// 固定の閉じを持つ引用の開きかの返戻
					return Candidate.Delimiter == LiteralDelimiter::Fixed && Rest.starts_with(Candidate.Open);
				}
			);
			if(Literal != SrcTree.GetReading().Literals.end()) {
				if(const auto [Close, IsClosed] = ParseAdapter::FindLiteralEnd(Text, Pos, *Literal); IsClosed) {
					Pos = Close + static_cast<uint32_t>(Literal->Close.size());
					continue;
				}
			}
			Balance += IsOpenBracketChar(Text[Pos]) ? 1 : IsCloseBracketChar(Text[Pos]) ? -1 : 0;
			++Pos;
		}
		// 括弧の過不足の返戻
		return Balance;
	}

	/**
	 * 比較と誤読したジェネリック呼出の判定関数
	 * `<`，`>` を演算子とする二項式で，`>` の後の部分が `(` から始まる形を判定する
	 * 二項式のネストと，一覧の隣接する要素へ分かれた形を調べる（整形仕様 5.2）
	 * 子はコメントを除いて数え，文中のコメントの有無で判定を変えない（整形仕様 2.2）
	 * 取得する子の総数 C と構文木の取得・判定の総費用 Q に対し O(C + Q)
	 * @param SrcTree 解析結果
	 * @param Node 判定するノード
	 * @return 誤読したジェネリック呼出の外側の二項式なら `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	bool SourceProjector::IsMisparsedGenericCall(const ::ParsedTree &SrcTree, const TSNode Node) {
		// 型引数を持たない言語と二項式でないノードの返戻
		if(ts_node_is_null(Node) || !SrcTree.GetProfile().GetProjectionChecks(SrcTree.GetSymbol(Node)).CanReadGenericCall) return false;
		std::array<TSNode, 3> Parts;
		// 閉じの山括弧の３つ組でないノードの返戻
		if(!IsCodeTripleReadSuccessful(SrcTree, Node, Parts) || !SrcTree.Is(Parts[1], Role::GreaterThanToken)) return false;
		// 閉じの後に続く部分の最左のトークン（呼出・メンバー参照へ続く形もジェネリック呼出の確定条件を満たす）
		TSNode Leftmost = Parts[2];
		while(SrcTree.GetChildCount(Leftmost)) {
			TSNode First{};
			ForEachChild(
				Leftmost,
				[&SrcTree, &First](const TSNode Child) -> bool {
					// 先頭のコードの子の探索
					// コメントの子の場合の走査継続の返戻
					if(SrcTree.Is(Child, Role::Comment)) return true;
					First = Child;
					// 発見した事の返戻
					return false;
				}
			);
			if(ts_node_is_null(First)) break;
			Leftmost = First;
		}
		// 閉じの後が実引数の括弧で始まらない場合の返戻
		if(!SrcTree.Is(Leftmost, Role::OpeningParenToken)) return false;
		// 左の子の３つ組を調べる有効範囲
		{
			// 左が `<` を演算子とする二項式である事の返戻
			if(
				std::array<TSNode, 3> Left;
				SrcTree.Is(Parts[0], Role::BinaryOperation) && IsCodeTripleReadSuccessful(SrcTree, Parts[0], Left) &&
				SrcTree.Is(Left[1], Role::LessThanToken)
			// 型の末尾で閉じた変換には，呼出の型引数を続けれない
			) return !SrcTree.Is(Left[0], Role::ReopenableTypeCast);
		}
		// 型引数を一覧の要素へ分割した形の先行する要素
		const TSNode Earlier = GetSlotNeighbor(SrcTree, Node, false);
		// 一覧へ分割した形でない場合と，先行する二項式が無い場合の返戻
		if(!SrcTree.Is(Earlier, Role::BinaryOperation)) return false;
		std::array<TSNode, 3> Prev;
		// 直前の要素が型引数の開きを持つ二項式である事の返戻
		return IsCodeTripleReadSuccessful(SrcTree, Earlier, Prev) && SrcTree.Is(Prev[1], Role::LessThanToken) &&
		!SrcTree.Is(Prev[0], Role::ReopenableTypeCast);
	}

	/**
	 * 数と単位の直後に除算の記号が続くかの判定関数
	 * 離れた符号を数へ密着させると，除算が符号付の数と区切の `/` に変わる（整形仕様 2.1，5.3.3）
	 * 単位の長さ L に対し O(L)
	 * @param Text 解析用のテキスト
	 * @param End 数の終端
	 * @return コメントを始めない斜線が密着すれば `true`
	 */
	bool SourceProjector::IsDividend(const std::string_view Text, size_t End) {
		while(End < Text.size() && std::isalpha(static_cast<unsigned char>(Text[End]))) ++End;
		// 除算の記号の有無の返戻
		return End + 1 < Text.size() && Text[End] == '/' && Text[End + 1] != '*' && Text[End + 1] != '/';
	}

	/**
	 * 片側だけ空白の有る演算子を持つ Swift の二項の式かの判定関数
	 * Swift は演算子の前後の空白の有無で前置・後置・中置を見分け（`a^^` の後に改行が続けば後置，接するコメントも空白に当たる），両側に空白を置くと中置に変わる
	 * パーサーは宣言を知らず中置の式と読む為（`a^^↵print(b)` を `a ^^ print(b)`），片側だけ空白の有る演算子の式は原文の儘コピーする
	 * 検査する子の数 C と解析結果の取得・判定の総費用 Q に対し O(C + Q)
	 * @param SrcTree 解析結果
	 * @param Children 二項の式の子と記号の共有列
	 * @return 片側だけ空白の有る演算子を直接の子に持てば `true`
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	bool SourceProjector::HasLopsidedOperator(const ::ParsedTree &SrcTree, const std::span<const ParsedChild> Children) {
		// 子がコメントかの判定
		const auto IsComment = [&SrcTree](const ParsedChild &Child) -> bool {
			// 文法の定義が持つコメントの役割の返戻
			return SrcTree.GetProfile().GetKindOf(Child.Symbol).Roles.test(static_cast<size_t>(Role::Comment));
		};
		// 右辺の直前のトークン（二項演算子）の探索
		// 兄弟を欠く両端を除き，共有した子列から左右の隣接を読む
		for(size_t Idx = Children.size(); Idx-- > 2;) {
			const ParsedChild &Child = Children[Idx - 1], &Left = Children[Idx - 2], &Right = Children[Idx];
			if(IsComment(Child)) continue;
			// 片側だけ空白の有る演算子かの返戻
			return (Left.End == Child.GetStart() && !IsComment(Left)) != (Child.End == Right.GetStart() && !IsComment(Right));
		}
		// 演算子を持たない事の返戻
		return false;
	}

	/**
	 * 二重引用符か単引用符のエスケープを含むサーバー側のタグを持つ文字列かの判定関数（整形仕様 6.2）
	 * 引用符を揃える時に加除するエスケープは，タグを綴りの儘読む別の処理系では字である
	 * タグの種類の数 T と文字列の長さ L に対し O(TL)
	 * @param Literal 区切の引用符を含む文字列
	 * @param Tags サーバー側のタグの開きと閉じの並び
	 * @return 閉じ迄の間に二重引用符か単引用符のエスケープを含むタグが在れば `true`
	 */
	bool SourceProjector::HasQuotedServerTag(
		const std::string_view Literal,
		const std::span<const std::pair<std::string_view, std::string_view>> Tags
	) {
		for(const auto &[Open, Close] : Tags) for(size_t Start = Literal.find(Open); Start != std::string_view::npos;) {
			const size_t End = Literal.find(Close, Start + Open.size());
			if(End == std::string_view::npos) break;
			const std::string_view Tag = Literal.substr(Start, End - Start);
			// 引用符を揃えると綴りの変わるタグの発見の返戻
			if(Tag.find('"') != std::string_view::npos || Tag.find("\\'") != std::string_view::npos) return true;
			Start = Literal.find(Open, End + Close.size());
		}
		// 引用符を揃えると綴りの変わるタグの無い事の返戻
		return false;
	}

	/**
	 * アンカーへ紐付けたコメントを除いた名前付の子の有無の判定関数（整形仕様 8.1）
	 * 分離したコメントは原文の木の子に残る為，其の子を除く
	 * 子の数 C と分離記録・解析結果の取得と判定の総費用 Q に対し O(C + Q)
	 * @param SrcTree 解析結果
	 * @param Separated 投影の間だけ持つコメントの分離の結果
	 * @param Node パーサーのノード
	 * @return 名前付の子が有れば `true`
	 * @throws std::bad_alloc 未構築の親子表を確保出来ない場合
	 * @throws std::length_error 親子表の要素数上限を超える場合
	 */
	bool SourceProjector::HasNamedCodeChild(const ::ParsedTree &SrcTree, const CommentSeparation &Separated, const TSNode Node) {
		for(const ParsedChild &Part : SrcTree.GetChildrenOf(Node)) {
			// 分離したコメントでない名前付の子が在る事の返戻
			if(Part.IsNamed && !Separated.IsSeparatedComment(SrcTree, Part.Node)) return true;
		}
		// 名前付の子が無い事の返戻
		return false;
	}

	/**
	 * 出所のパーサーノードの取得関数
	 * O(1)
	 * @param Src 投影したノードの出所
	 * @param RecordedNodes 投影の記録順のパーサーノード
	 * @param ExtraNodes 記録と異なる投影ノード
	 * @return 出所のパーサーノード（隠れたトークンでは空）
	 */
	TSNode SourceProjector::SrcNode(const Origin &Src, const ParsedNodes RecordedNodes, const std::span<const TSNode> ExtraNodes) {
		// 隠れたトークンの空のノードの返戻
		if(Src.NodeIdx == NoNode) return {};
		// 記録と異なる投影ノードの返戻
		if(Src.NodeIdx & ExtraNodeBit) return ExtraNodes[Src.NodeIdx & ~ExtraNodeBit];
		// 記録したノードの返戻
		return RecordedNodes[Src.NodeIdx];
	}

	/**
	 * 保護本文を独立した外側の構文単位として置けるかの判定関数
	 * O(1)
	 * @param SrcTree 入力の文法を持つ解析結果
	 * @param Symbol 確定した外側の構文種別（未確定なら０）
	 * @param Parent 保護本文を直接持つパーサーのノード（最上位の単位の間は根）
	 * @return 外側の境界と種別が確定した完全な単位の場合 `true`
	 */
	bool SourceProjector::HasCompleteErrorUnit(const ::ParsedTree &SrcTree, const TSSymbol Symbol, const TSNode Parent) {
		// 種別を失った範囲は隣接する境界も保つ
		if(!Symbol) return false;
		const RoleSet &Roles = SrcTree.GetProfile().GetKindOf(Symbol).Roles;
		// 文法が認めないコメントの形・エラー・列挙の内容・区切だけの空の文・要素の本文・本体の外の地の文は文又は宣言と確定出来ず，隣接する境界も保つ
		if(
			Roles.test(static_cast<size_t>(Role::UnsupportedComment)) || Roles.test(static_cast<size_t>(Role::Error)) ||
			Roles.test(static_cast<size_t>(Role::EnumeratorSeq)) || Roles.test(static_cast<size_t>(Role::EmptyStmt)) ||
			Roles.test(static_cast<size_t>(Role::ElementText)) || Roles.test(static_cast<size_t>(Role::OuterText))
		) return false;
		// 単一のルート値の文法では根に余分に続く値を独立させず，値の内側の数値と閉じた引用のトークンだけを外側の境界と分けて保持する
		return !SrcTree.GetReading().HasSingleRootVal ||
		(Roles.test(static_cast<size_t>(Role::NumLiteral)) || Roles.test(static_cast<size_t>(Role::QuotedStr))) &&
		!ts_node_eq(Parent, SrcTree.GetRoot());
	}

	/**
	 * 型引数を受けない値の名前を `<` の直前に置く比較かの判定関数
	 * 左の被演算子の右端の深さ D と名前の束縛の解決費用 Q に対し O(D + Q)
	 * @param SrcTree 入力の文法を持つ解析結果
	 * @param Node 二項式のノード
	 * @return 括弧の有無に依らず比較と読む式なら `true`
	 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
	 * @throws std::bad_alloc 名前の束縛の記録のメモリーを確保出来ない場合
	 * @throws std::length_error 名前の束縛の記録の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード又は名前の位置が範囲外の場合
	 * @throws ProcessingInterrupted 処理の中断を要求された場合
	 */
	bool SourceProjector::IsValComparison(const ::ParsedTree &SrcTree, const TSNode Node) {
		// 比較の `<` でない式の返戻
		if(!SrcTree.IsTokenSpelling(SrcTree.GetFieldChild(Node, ChildRole::OperatorField), Role::LessThanToken)) return false;
		// `<` の直前の被演算子（解析用に補った括弧も透過する）
		TSNode Name = SrcTree.GetFieldChild(Node, ChildRole::Left);
		while(SrcTree.Is(Name, Role::BinaryOperation) || SrcTree.Is(Name, Role::GroupingParen)) {
			Name = SrcTree.Is(Name, Role::GroupingParen) ? ts_node_named_child(Name, 0) : SrcTree.GetFieldChild(Name, ChildRole::Right);
		}
		// 型引数を受けない値と確定した名前かの返戻
		return SrcTree.Is(Name, Role::Identifier) && !SrcTree.CanTakeTypeArgs(SrcTree.GetView(Name), SrcTree.GetStart(Name));
	}

	static constexpr uint8_t AmbiguousTemplate = 3; // 名前の束縛に依って比較とも読める型引数の並び

	/**
	 * 山括弧の誤解析の一括判定関数
	 * C++ の `b < c && d > e`, C#, TypeScript の `a < b, c >> d` 等を型引数リストと誤読した形を構造で見分ける
	 * 入力のバイト数 B，訪問ノード数 N，構文木の取得・判定の総費用 Q に対し O(B + N + Q)
	 * @param SrcTree ソースコード
	 * @return 実体化のノードと型引数リスト毎の誤解析の判定（投影の間だけ持つ）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	std::unordered_map<const void *, uint8_t> SourceProjector::PrepareTemplateContexts(const ::ParsedTree &SrcTree) {
		// ノード別の判定控
		std::unordered_map<const void *, uint8_t> Memo;
		// 型引数を誤読し得ない言語と，型引数リストを持ち得ない（`<` の無い）ソースの空の判定の返戻
		if(!SrcTree.GetReading().CanMisreadTemplateArgs || SrcTree.GetCodeText().find('<') == std::string_view::npos) return Memo;
		SrcTree.RecordNodeRelations();
		// 同じ世代の記号と子列を，記録番号から直接読む
		const auto HasRole = [&SrcTree](const ParsedChild *const Record, const Role Wanted) -> bool {
			// 空のノードは役割を持たない事の返戻
			return Record && SrcTree.GetProfile().GetKindOf(Record->Symbol).Roles.test(static_cast<size_t>(Wanted));
		};
		const auto FirstNamedChild = [&SrcTree](const ParsedChild &Record) -> const ParsedChild * {
			const ::ParsedTree::NodeRelations &Relations = *SrcTree.Syntax.Relations;
			const uint32_t Slot = Relations.Parents.Records[Record.Relation].FirstNamedSlot;
			// 共通カーソルが記録した最初の名前付の子，又は名前付の子の無い事の返戻
			return Slot == std::numeric_limits<uint32_t>::max() ? nullptr : &Relations.Children[Slot];
		};
		// `<` 以上に強い演算子は `<` と `>` を其々の比較へ分けず，区切の無い所では比較の結果を更に比べる連鎖にしか為らない為，型引数の値とする
		const auto IsWeakerThanLess = [&SrcTree](const ParsedChild &Operation) -> bool {
			// 二項式の演算子の優先順位の照会
			const std::unordered_map<std::string_view, int> &Precs = SrcTree.GetRules().OperatorPrec;
			const TSNode Sign = SrcTree.GetFieldChild(Operation.Node, ChildRole::OperatorField);
			const std::unordered_map<std::string_view, int>::const_iterator Found =
			Precs.find(ts_node_is_null(Sign) ? std::string_view() : SrcTree.GetView(Sign));
			// 比較へ分ける弱い演算子（優先順位の不明な物を含む）かの返戻
			return Found == Precs.end() || Found->second < Precs.at(SrcTree.GetRules().Operators.Less);
		};
		// 並びの要素を区切るカンマと読めるカンマを型引数の間に持つ，テンプレートと確定しない名前か（`f(a < b - 1, c > (d))`）
		const auto IsSplitByComma = [&](const ParsedChild &List, const ParsedChild &Template, const ParsedChild *const After) -> bool {
			// 閉じの `>` の右の被演算子を始めれない物が続く型引数を，比較へ分けない事の返戻
			if(
				!HasRole(&Template, Role::GenericFunction) ||
				!HasRole(After, Role::ArgSeq) && !HasRole(After, Role::UnaryPrefixToken) && !HasRole(After, Role::AmpersandToken) &&
				!HasRole(After, Role::AsteriskToken)
			) return false;
			const ParsedChild *const Name = FirstNamedChild(Template);
			// カンマを持ち，名前の束縛からテンプレートと確定しないかの返戻
			return std::ranges::any_of(
				SrcTree.GetChildrenAt(List.Relation),
				[&HasRole](const ParsedChild &Child) -> bool {
					// 型引数を区切るカンマかの返戻
					return HasRole(&Child, Role::CommaToken);
				}
			) && !SrcTree.HasTemplateBinding(SrcTree.GetView(Name->Node), Name->GetStart());
		};
		// 型引数の誤読条件の判定
		const auto IsMisparsed = [&](
			const ParsedChild &List,
			const ParsedChild &Template,
			const ParsedChild *const After,
			const ParsedChild *const Outer,
			const bool IsExpr,
			const bool IsSplit
		) -> bool {
			// 閉じの後に無名のトークンが続く型引数の判定
			if(After && !After->IsNamed) {
				// 型引数の閉じへ割った `>>`，`>=` 等は元のトークンを保つ（正当なネストの `>>` は二項式の外の為に除く）
				// トークンを割った誤解析である事の返戻
				if(
					Template.End == After->GetStart() && (HasRole(After, Role::AngleCloseToken) || HasRole(After, Role::AssignmentToken)) &&
					(HasRole(Outer, Role::BinaryOperation) || HasRole(Outer, Role::AssignmentOperation))
				) return true;
				// 閉じの後に `::` が続く型引数は，比較の被演算子に為れないトークンが続く為に正当なテンプレートである事の返戻
				if(HasRole(After, Role::DoubleColonToken)) return false;
			}
			// 空の実引数が閉じの後に続く型引数を正当とする事の返戻
			if(HasRole(After, Role::ArgSeq) && !FirstNamedChild(*After)) return false;
			// 初期化子側の二項式だけを誤解析とする（宣言子側の実体化は正当なテンプレートとして除く）
			const ParsedChild *const Lead = FirstNamedChild(List);
			// 式の側で，並びのカンマ又は弱い演算子が比較へ分ける二項式で始まるかの返戻
			return IsExpr && HasRole(Lead, Role::BinaryOperation) && (IsSplit || IsWeakerThanLess(*Lead));
		};
		// 式の側の正当な型引数リストで，外すと最初の型引数が二項式に為り比較と読まれる括弧の記録（整形仕様 6.4）
		const auto KeepLeadParen = [&](const ParsedChild &List, const bool IsExpr, const bool IsSplit) -> void {
			// 型引数の先頭の括弧の検査準備
			const ParsedChild *const Lead = FirstNamedChild(List);
			// 式以外の型引数と，括弧で始まらない型引数の場合の終了
			if(!IsExpr || !HasRole(Lead, Role::GroupingParen)) return;
			const ParsedChild *const Inner = FirstNamedChild(*Lead);
			if(
				const std::unordered_map<const void *, uint8_t>::const_iterator Known = Memo.find(List.Node.id);
				(Known == Memo.end() || Known->second != MisreadTemplate) && HasRole(Inner, Role::BinaryOperation) &&
				(IsSplit || IsWeakerThanLess(*Inner))
			) Memo[Lead->Node.id] = KeptLeadParen;
			// 終了
			return;
		};
		// 実体化のノードの最初の型引数リスト（無ければ空）
		const auto ListOf = [&](const ParsedChild &Template) -> const ParsedChild * {
			for(const ParsedChild &Child : SrcTree.GetChildrenAt(Template.Relation)) {
				// 最初の名前付の型引数リストの返戻
				if(Child.IsNamed && HasRole(&Child, Role::AngleBracketList)) return &Child;
			}
			// 型引数リストの無い事の返戻
			return nullptr;
		};
		// 型引数の並びを，式を被演算子とする比較の連なりとも読めるか
		const auto CanBeComparison = [&](const ParsedChild &List) -> bool {
			// 型引数を持ち，全ての型引数を被演算子とも読めるかの返戻
			return FirstNamedChild(List) && std::ranges::all_of(
				SrcTree.GetChildrenAt(List.Relation),
				[&SrcTree](const ParsedChild &Arg) -> bool {
					// 型引数を被演算子とも読めるかの返戻
					return SrcTree.CanBeOperand(Arg);
				}
			);
		};
		// 巡るノード・其の後に続くトークン・親の型・其の中が式の側か・並びの要素の中か
		struct Frame {
			const ParsedChild *Node; // 対象ノードの記録
			const ParsedChild *After; // 直後のノードの記録
			const ParsedChild *Outer; // 対象を包むノードの記録
			bool IsExpr; // 式側の文脈か
			bool IsListed; // 実引数・初期化子の並びの要素の，囲みに入らない部分か
		};
		// 深さ３乗を避ける構文木の単一先行順走査
		// 構文木の根ノード
		std::vector<Frame> Frames{{&SrcTree.GetNodeAt(0), nullptr, nullptr, true, false}};
		std::vector<const ParsedChild *> Kids;
		while(!Frames.empty()) {
			// 現在処理する走査枠
			const Frame Top = Frames.back();
			// 構文木走査の作業列からの末尾要素取出
			Frames.pop_back();
			// 走査用のコメントでない子ノード列（直後のトークンの判定を文中のコメントの有無で変えない，整形仕様 2.2）
			Kids.clear();
			for(const ParsedChild &Child : SrcTree.GetChildrenAt(Top.Node->Relation)) if(!HasRole(&Child, Role::Comment)) {
				Kids.push_back(&Child);
			}
			// 子の文脈：初期化子を持つ宣言子の初期化子は式の側
			const bool IsInitializedDeclarator = HasRole(Top.Node, Role::InitDeclarator);
			const TSNode Val = IsInitializedDeclarator ? SrcTree.GetFieldChild(Top.Node->Node, ChildRole::Val) : TSNode{};
			const bool IsHost = HasRole(Top.Node, Role::MisparsedTemplateHost);
			// 並びの要素の中のカンマは，囲みに入る迄は要素の区切とも読める
			const bool IsListed = HasRole(Top.Node, Role::ArgSeq) || HasRole(Top.Node, Role::InitializerExpr) ||
			Top.IsListed && !HasRole(Top.Node, Role::GroupingParen) && !HasRole(Top.Node, Role::TemplateScanBoundary) &&
			!HasRole(Top.Node, Role::AngleBracketList);
			for(size_t Idx = 0; Idx < Kids.size(); ++Idx) {
				// 走査中の子ノード
				const ParsedChild *const Child = Kids[Idx], *const After = Idx + 1 < Kids.size() ? Kids[Idx + 1] : nullptr;
				const bool IsExpr = IsInitializedDeclarator ?
				ts_node_eq(Child->Node, Val) :
				!HasRole(Top.Node, Role::TypedDecl) && !HasRole(Top.Node, Role::AliasDecl) && !HasRole(Top.Node, Role::TemplateTypeParam) &&
				(Top.IsExpr || HasRole(Top.Node, Role::TemplateScanBoundary));
				if(HasRole(Child, Role::MisparsedTemplateHost)) {
					// 実体化のノードと其の型引数リストは同一判定
					if(const ParsedChild *const List = ListOf(*Child)) {
						// テンプレートの値の仮引数の型は，式を置けない位置に在る
						const bool IsParamType = HasRole(Top.Node, Role::TemplateValParam) && HasRole(Top.Outer, Role::AngleBracketList) &&
						HasRole(Child, Role::TemplateInstantiationType);
						const bool IsSplit = IsListed && IsSplitByComma(*List, *Child, After);
						// ノード別の判定控の確定
						if(IsMisparsed(*List, *Child, After, Top.Node, IsExpr && !IsParamType, IsSplit)) {
							Memo[Child->Node.id] = Memo[List->Node.id] = MisreadTemplate;
						} else {
							Memo.erase(Child->Node.id);
							Memo.erase(List->Node.id);
						}
						// 比較とも読める呼出では，括弧の深さに依らず型引数の並びに比較の優先順位を持たせる
						const bool IsMember = HasRole(Top.Node, Role::FieldExpr);
						const ParsedChild *const Args = IsMember ? Top.After : After;
						if(
							SrcTree.GetReading().CanMisreadTemplateDecls && (IsMember || HasRole(Child, Role::GenericFunction)) &&
							HasRole(Args, Role::ArgSeq) && FirstNamedChild(*Args) && CanBeComparison(*List)
						) {
							const ParsedChild *const Name = FirstNamedChild(*Child);
							// 型変換の語と，テンプレートと確定した名前は比較に為らない
							if(
								Name && !SrcTree.GetProfile().IsSpelling(SrcTree.GetView(Name->Node), Word::Cast) &&
								(IsMember || !SrcTree.HasTemplateBinding(SrcTree.GetView(Name->Node), Name->GetStart()))
							) {
								Memo.try_emplace(List->Node.id, AmbiguousTemplate);
								// 比較の間のカンマが外の並びを区切る事を防ぐ
								if(HasRole(Top.Outer, Role::GroupingParen) && IsSplitByComma(*List, *Child, Args)) Memo[Top.Outer->Node.id] = KeptLeadParen;
							}
						}
						KeepLeadParen(*List, IsExpr, IsSplit);
					}
				} else if(!IsHost && HasRole(Child, Role::AngleBracketList)) {
					if(IsMisparsed(*Child, *Top.Node, Top.After, Top.Outer, IsExpr, false)) Memo[Child->Node.id] = MisreadTemplate;
					else Memo.erase(Child->Node.id);
					KeepLeadParen(*Child, IsExpr, false);
				}
				if(!SrcTree.GetChildrenAt(Child->Relation).empty()) Frames.push_back({Child, After, Top.Node, IsExpr, IsListed});
			}
		}
		// 誤解析の判定の返戻
		return Memo;
	}

	/**
	 * プリプロセッサーディレクティブ判定関数
	 * 判定位置以後のバイト数 L に対し O(L)
	 * @param Raw 判定対象テキスト
	 * @param Pos 判定開始位置
	 * @return `#` の直後（空白を挟んでも良い）にディレクティブ名が有れば `true`
	 */
	bool SourceProjector::IsPreprocDirectiveAt(const std::string_view Raw, const size_t Pos) {
		// `#` で始まらない事の返戻
		if(Pos >= Raw.size() || Raw[Pos] != '#') return false;
		// 対象範囲の開始位置
		size_t Start = Pos + 1;
		while(Start < Raw.size() && (Raw[Start] == ' ' || Raw[Start] == '\t')) ++Start;
		// ディレクティブ名は処理系の拡張（`#import` / `#include_next` / `#ident` 等）も有る為，名前の種類を限らない事の返戻
		return Start < Raw.size() && std::isalpha(static_cast<unsigned char>(Raw[Start]));
	}

	/**
	 * 子の所有経路の受渡関数
	 * 償却 O(1)
	 * @param Syntax 子の正規化後の構文（親の静的解析と観測だけが読む）
	 * @param Code 子のコードだけの配置
	 * @param Comments 子の同期・正規化済の所有記録
	 * @param Ordinal 親ドキュメントの埋込の順
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	void OwnedInputRoutes::Add(
		std::shared_ptr<const SyntaxModel> Syntax,
		std::shared_ptr<const LaidOutCode> Code,
		std::shared_ptr<const CommentRepository> Comments,
		const size_t Ordinal
	) {
		// 構文・コード・コメントの所有経路の受取
		Children.push_back({Ordinal, std::move(Syntax), std::move(Code), std::move(Comments)});
		// 終了
		return;
	}

	/**
	 * 文法が子に出さないテキストの扱いの分類関数（整形仕様 4.2.2, 5.3.1, 5.6）
	 * 未展開のマクロ等のトークン列は文を持たず，其の中の文末と同じ綴りの記号（Rust の繰返の `$($x);*` の区切等）は照合に使うトークンとする
	 * テキストのバイト数 B，行継続の記号の後の行内空白のバイト数 W と文法の記法・語の種別の取得費用 Q に対し O(B + W + Q)
	 * @param SrcTree コメントを分離した解析結果
	 * @param Host テキストを子の間に持つノード
	 * @param Spacing テキストを子の間に持つノードのトークン列の境界の意味
	 * @param Range 隠れたテキストの範囲
	 * @return 文を終える区切，行継続の記号，トークンのノードにする文法のトークン又は語，原文の間隙として保つテキスト（文字列の引用符等）の何れか
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	SourceProjector::HiddenTextKind SourceProjector::ClassifyHiddenText(
		const ::ParsedTree &SrcTree,
		const TSNode Host,
		const TokenSpacingMode Spacing,
		const std::pair<uint32_t, uint32_t> &Range
	) {
		// 指定範囲のテキストの取得
		const GrammarProfile &Profile = SrcTree.GetProfile();
		const std::string_view Text = std::string_view(SrcTree).substr(Range.first, Range.second - Range.first);
		// 語の配列の中で語の１つに為る記号の返戻（`%w[alpha \⏎ beta]` の `\` と改行は，改行だけの語を表す）
		if(SrcTree.Is(Host, Role::WordArray)) return HiddenTextKind::Opaque;
		// トークン列の外の文末の区切の返戻
		if(Spacing == TokenSpacingMode::None && Profile.IsSpelling(Text, Word::StmtEnd)) return HiddenTextKind::StmtEnd;
		if(Profile.IsSpelling(Text, Word::LineContinuation)) {
			// 出力は行末の空白を除いて末尾に改行を置く為，後に行内空白だけを持つ記号も，テキストの終端の記号も，行末の記号とする
			const std::string_view Rest = std::string_view(SrcTree.GetCodeText()).substr(Range.second);
			const size_t Next = Rest.find_first_not_of(" \t\v\f\r");
			// 改行を越えて文を続ける行継続の記号の返戻（行末でない物は処理系の拒む字で，原文の間隙として保つ）
			if(Next == std::string_view::npos || Rest[Next] == '\n') return HiddenTextKind::LineContinuation;
		}
		// 文法のトークンか文法が子に出さない語と，其の他のテキストの返戻
		return Profile.GetTokenSymbol(Text) || Profile.GetProjectionChecks(SrcTree.GetSymbol(Host)).HiddenLexemeKind ?
		HiddenTextKind::Token :
		HiddenTextKind::Opaque;
	}

	/**
	 * トークンにしない隠れたテキストを持つ間隙かの判定関数（整形仕様 5.6）
	 * 間隙の分割費用 T，トークンの総バイト数 B，文法の記法・語の判定の総費用 Q に対し O(T + B + Q)
	 * @param SrcTree コメントを分離した解析結果
	 * @param Host 間隙を子の間に持つノード
	 * @param Spacing 間隙を子の間に持つノードのトークン列の境界の意味
	 * @param From 間隙の開始位置
	 * @param To 間隙の終了位置
	 * @param Gaps 間隙から除くコメントの範囲と解析用の括弧の位置
	 * @return 原文の間隙として保つテキストを持てば `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	bool SourceProjector::HasOpaqueHidden(
		const ::ParsedTree &SrcTree,
		const TSNode Host,
		const TokenSpacingMode Spacing,
		const uint32_t From,
		const uint32_t To,
		GapExclusions &Gaps
	) {
		// 原文の間隙として保つテキストの有無の返戻
		return std::ranges::any_of(
			HiddenTokens(SrcTree, From, To, Gaps),
			[&SrcTree, Host, Spacing](const std::pair<uint32_t, uint32_t> &Range) -> bool {
				// 原文の間隙として保つテキストかの返戻
				return ClassifyHiddenText(SrcTree, Host, Spacing, Range) == HiddenTextKind::Opaque;
			}
		);
	}

	/**
	 * 山括弧の読みの控えの取得関数
	 * 平均 O(1)
	 * @param Misreads `PrepareTemplateContexts` が控えた判定
	 * @param Node 実体化のノード，型引数リスト又は最初の型引数の括弧
	 * @return 比較を型引数と誤読した実体化・型引数リストは `MisreadTemplate`，比較とも読める並びは `AmbiguousTemplate`，除くと比較に為る括弧は `KeptLeadParen`，其の他は０
	 */
	uint8_t SourceProjector::GetTemplateReading(const std::unordered_map<const void *, uint8_t> &Misreads, const TSNode Node) {
		// 記録済の読取結果の照会
		const std::unordered_map<const void *, uint8_t>::const_iterator Hit = Misreads.find(Node.id);
		// 控えた読み（控えの無いノードは０）の返戻
		return Hit != Misreads.end() ? Hit->second : 0;
	}

	/**
	 * 一覧の要素へ分けて誤読したジェネリック呼出の型引数の開きの判定関数
	 * パーサーは型引数に値と読める型（`typeof import("x")` 等）を含む呼出を，`f < 型` と `型 > (実引数)` の二項式の要素へ分ける
	 * 子はコメントを除いて数え，文中のコメントの有無で判定を変えない（整形仕様 2.2）
	 * 取得する子の総数 C と構文木の取得・判定の総費用 Q に対し O(C + Q)
	 * @param SrcTree 解析結果
	 * @param Node 判定するノード
	 * @return 後続の要素が誤読したジェネリック呼出の閉じである `<` の二項式なら `true`
	 * @throws std::bad_alloc 子の並びの確保に失敗した場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	bool SourceProjector::IsMisparsedGenericOpener(const ::ParsedTree &SrcTree, const TSNode Node) {
		// 型引数を持たない言語と二項式でないノードの返戻
		if(ts_node_is_null(Node) || !SrcTree.GetProfile().GetProjectionChecks(SrcTree.GetSymbol(Node)).CanReadGenericCall) return false;
		std::array<TSNode, 3> Parts;
		// 一覧の要素の二項式の後続の要素（一覧の要素でなければ空）
		const TSNode Later = GetSlotNeighbor(SrcTree, Node, true);
		// 開きの山括弧の３つ組で，後続の要素が一覧へ分けた形（左に開きを持たない閉じ）の誤読のジェネリック呼出である事の返戻
		return IsCodeTripleReadSuccessful(SrcTree, Node, Parts) && SrcTree.Is(Parts[1], Role::LessThanToken) &&
		IsMisparsedGenericCall(SrcTree, Later) && !SrcTree.Is(ts_node_named_child(Later, 0), Role::BinaryOperation);
	}

	/**
	 * メンバーの初期値と誤読した関数の本体の取得関数
	 * 関数型の宣言子に直接続く波括弧を本体とし，間に `=` 又は読めない語が在れば初期値とも読める為，読みを替えない
	 * 子の数 C，宣言子の深さ D とフィールドの初回の収集費用 Q に対し O(C + D + Q)
	 * @param SrcTree 解析結果
	 * @param Decl 判定するノードの記録
	 * @return 関数の本体（無ければ空）
	 * @throws std::bad_alloc 直接子又はフィールドの記録を確保出来ない場合
	 * @throws std::length_error 記録の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	TSNode SourceProjector::GetMisreadFunctionBody(const ::ParsedTree &SrcTree, const ParsedChild &Decl) {
		const GrammarProfile &Profile = SrcTree.GetProfile();
		// メンバーの宣言でないノードの返戻
		if(!Profile.GetProjectionChecks(Decl.Symbol).CanReadFunctionBody) return {};
		TSNode Body{}, Name{};
		size_t Declarators = 0;
		bool IsSeparated = false;
		for(const ParsedChild &Child : SrcTree.GetChildrenAt(Decl.Relation)) {
			const ChildRole Field = Profile.GetChildRoleOf(Child.Field);
			if(Field == ChildRole::Declarator) ++Declarators;
			else if(Field == ChildRole::Val && SrcTree.Is(Child.Node, Role::InitializerExpr)) Body = Child.Node;
			IsSeparated = IsSeparated || SrcTree.Is(Child.Node, Role::AssignmentToken) || Declarators && SrcTree.IsError(Child.Node);
		}
		// 唯一の関数型の宣言子に直接続く波括弧の返戻
		return Declarators == 1 && !IsSeparated && !ts_node_is_null(Body) &&
		SyntaxParser::IsFunctionDeclarator(SrcTree, Decl.Node, Name) ? Body : TSNode{};
	}

	/**
	 * 型引数列に見え得る一覧の要素の隣の要素の取得関数
	 * 親と兄弟は親子表から引き，根からの降下を繰り返さない
	 * 子はコメントを除いて数え，文中のコメントの有無で判定を変えない（整形仕様 2.2）
	 * 飛ばす兄弟の数 K に対し平均 O(1 + K)
	 * @param SrcTree 解析結果
	 * @param Node 一覧の要素
	 * @param IsLater 後続の要素を探すなら `true`，先行の要素を探すなら `false`
	 * @return 親が型引数列に見え得る一覧の要素の位置なら，隣の名前付でコメントでない兄弟（無ければ空）
	 * @throws std::bad_alloc 親子表を確保出来ない場合
	 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range 照会する識別子又は位置が参照先の表の範囲外の場合
	 */
	TSNode SourceProjector::GetSlotNeighbor(const ::ParsedTree &SrcTree, const TSNode Node, const bool IsLater) {
		// 空のノードの返戻
		if(ts_node_is_null(Node)) return {};
		SrcTree.RecordNodeRelations();
		const ::ParsedTree::NodeRelations &Relations = *SrcTree.Syntax.Relations;
		const ::ParsedTree::NodeRelation *const Own = Relations.Parents.Find(Node.id);
		// 未記録のノード・根と，親が一覧の要素の位置でないノードの返戻
		if(
			!Own || Own->Parent == std::numeric_limits<uint32_t>::max() ||
			!SrcTree.Is(SrcTree.GetNodeAt(Own->Parent).Node, Role::TypeArgLookalikeSlot)
		) return {};
		const ::ParsedTree::NodeRelation &Parent = Relations.Parents.Records[Own->Parent];
		const std::span<const ParsedChild> Siblings =
		std::span<const ParsedChild>(Relations.Children).subspan(Parent.Begin, Parent.Count);
		for(size_t Idx = Own->Slot - Parent.Begin; IsLater ? ++Idx < Siblings.size() : static_cast<bool>(Idx--);) {
			// 名前付でコメントでない兄弟の返戻
			if(SrcTree.IsNamed(Siblings[Idx].Node) && !SrcTree.Is(Siblings[Idx].Node, Role::Comment)) return Siblings[Idx].Node;
		}
		// 隣の要素の無い事の返戻
		return {};
	}

	/**
	 * コメントを除いた間隙の取得関数（整形仕様 5.6）
	 * 間隙からコメントを除き，空白の区間毎に改行を数える（コメント前後に改行が在れば１つを重複分として除く）
	 * 改行が無い場合は，最後のコメントの後にテキストが在れば空白１つ，無ければ空文字列を返戻する
	 * 間隙のバイト数 B，コメント数 C，分離記録の判定とテキストの取得の総費用 Q に対し O(B + C + log(2 + C) + Q)
	 * @param SrcTree コメントを分離した解析結果
	 * @param Separated 投影の間だけ持つコメントの分離の結果
	 * @param From 間隙の開始位置
	 * @param To 間隙の終了位置
	 * @param CommentRanges 原文のコメントの範囲（原文順）
	 * @return コメントを除いて畳んだ間隙（未分離のコメントを含まなければ `std::nullopt`）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	std::optional<std::string> SourceProjector::CommentFreeGap(
		const ::ParsedTree &SrcTree,
		const CommentSeparation &Separated,
		const uint32_t From,
		const uint32_t To,
		const std::vector<std::pair<uint32_t, uint32_t>> &CommentRanges
	) {
		// 未分離のコメントの最初の位置
		std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Comment =
		std::lower_bound(CommentRanges.begin(), CommentRanges.end(), std::pair<uint32_t, uint32_t>(From, 0));
		while(Comment != CommentRanges.end() && Comment->first < To && Separated.IsSeparatedAt(Comment->first)) ++Comment;
		// コメントを除く必要の無い間隙の返戻
		if(!(From < To) || Comment == CommentRanges.end() || !(Comment->first < To)) return std::nullopt;
		// コメントで分けた空白の区間毎の改行の数と，最後の区間が空でないか
		uint32_t Newlines = 0, Prev = 0;
		bool HasSpace = false;
		uint32_t Cursor = From;
		while(Cursor < To) {
			const uint32_t End = Comment != CommentRanges.end() && Comment->first < To ? Comment->first : To;
			const std::string Space = Separated.BuildSeparatedText(SrcTree, Cursor, End);
			const uint32_t Count = static_cast<uint32_t>(std::count(Space.begin(), Space.end(), '\n'));
			// 独立コメントの前後の改行は１つと数える
			Newlines += Count - (Prev && Count ? 1 : 0);
			Prev = Count;
			HasSpace = !Space.empty();
			if(End == To) break;
			Cursor = std::min(To, Comment->second);
			++Comment;
			// アンカーへ紐付けたコメントは分離の記録で除き，テキストを保つ領域に残るコメントだけで区切る
			while(Comment != CommentRanges.end() && Comment->first < To && Separated.IsSeparatedAt(Comment->first)) ++Comment;
		}
		// 改行か最後のコメントの後の空白へ畳んだ間隙の返戻
		return Newlines ? std::string(Newlines, '\n') : HasSpace ? std::string(" ") : std::string();
	}

	/**
	 * 原文の隣接が読みを決める境界かの判定関数（整形仕様 5.2，トークン間空白仕様 2.7）
	 * 空白の有無で演算子の役割・実引数の読み・アノテーションの適用先・値のトークンが変わる境界だけを記録し，其の他の原文の空白は捨てる
	 * 空白の追加が意味を変える記法はトークンの間の空白の有無が値の区切・子孫結合子を成す為，全ての子の境界を記録する（区切トークンの周りの空白はトークン間空白の規則が決める）
	 * @param Syntax 構文モデル
	 * @param Parent 親のノード
	 * @param Next 境界の後の子
	 * @return 原文の隣接を構文事実として記録するなら `true`
	 */
	bool SourceProjector::ShouldPreserveAdjacency(const SyntaxModel &Syntax, const NodeId Parent, const NodeId Next) {
		// 隣接が意味を持つ境界かの返戻（セレクターの `An+B` の符号は，空白の有無で読みが変わらない）
		return !Syntax.IsSelectorFormula(Parent) && (
			Syntax.GetRules().IsWhitespaceSemantic || Syntax.Is(Parent, Role::AdjacencySensitiveInfix) ||
			Syntax.Is(Parent, Role::AdjacencyRecordingHost) || Syntax.Is(Next, Role::AdjacencyRecordingOperand)
		);
	}

	/**
	 * Go の短い宣言が同じ有効範囲の既存変数へ代入するかの記録関数
	 * 文の並びに導入済の名前と関数本体の仮引数を追い，確認出来ない位置は再代入の可能性を残す
	 * ノード表の大きさ N，仮引数・宣言の総訪問数 V，名前のインデックス・コピーの総バイト数 B に対し平均 O(N + V + B)
	 * @param Syntax 投影済の構文モデル
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SourceProjector::RecordGoBindingFacts(SyntaxModel &Syntax) {
		// 文の並び毎の束縛追跡
		for(NodeId List = 0; List < Syntax.Nodes.size(); ++List) {
			if(!Syntax.Is(List, Role::PlainStmtSeq)) continue;
			std::unordered_set<std::string_view> BoundNames;
			// パターンが導入する名前の登録
			const auto AddNames = [&Syntax, &BoundNames](const NodeId Parent) -> void {
				// 親に属する束縛名の収集
				for(const NodeId Name : Syntax.GetChildrenOf(Parent)) {
					if(!Syntax.Is(Name, Role::Identifier)) continue;
					if(const SyntaxNode &Named = Syntax.GetNode(Name); !Named.Facts.DoesDiscardBinding) BoundNames.insert(Named.Lexeme);
				}
				// 終了
				return;
			};
			// 関数の仮引数の束縛
			if(
				const NodeId Block = Syntax.GetParentOf(List), Function = Syntax.GetParentOf(Block);
				Syntax.Is(Block, Role::LexicalBlock) && (
					Syntax.Is(Function, Role::FunctionDeclNode) || Syntax.Is(Function, Role::MethodDecl) ||
					Syntax.Is(Function, Role::FunctionLiteral)
				)
			) for(const NodeId Child : Syntax.GetChildrenOf(Function)) {
				if(!Syntax.Is(Child, Role::DeclaratorParams)) continue;
				Core::SyntaxModel::HasStoppedTraversal(
					Syntax,
					Child,
					[&Syntax, &AddNames](const NodeId Param) -> WalkStep {
						// 通常と可変長の仮引数の収集
						// 仮引数でないノードは更に辿る事の返戻
						if(!Syntax.Is(Param, Role::ParamDecl) && !Syntax.Is(Param, Role::VariadicParamDecl)) return WalkStep::Descend;
						AddNames(Param);
						// 仮引数の型の中へ降りない事の返戻
						return WalkStep::Skip;
					}
				);
			}
			// `case` 節の受信名と別名の束縛
			if(const NodeId Case = Syntax.GetParentOf(List); Syntax.Is(Case, Role::CommunicationCase)) {
				if(
					const NodeId Communication = Syntax.GetFieldChild(Case, ChildRole::Communication); Syntax.Is(
						Communication,
						Role::ReceiveStmt
					) && std::ranges::any_of(
						Syntax.GetChildrenOf(Communication),
						[&Syntax](const NodeId Child) -> bool {
							// 短い宣言の記号かの返戻
							return Syntax.Is(Child, Role::ShortAssignmentToken);
						}
					)
				) AddNames(Syntax.GetFieldChild(Communication, ChildRole::Left));
			} else if(
				(Syntax.Is(Case, Role::TypeCase) || Syntax.Is(Case, Role::DefaultCase)) && Syntax.Is(Syntax.GetParentOf(Case), Role::TypeSwitch)
			) AddNames(Syntax.GetFieldChild(Syntax.GetParentOf(Case), ChildRole::Alias));
			// 文を順に読んだ再代入の判定
			for(const NodeId Child : Syntax.GetChildrenOf(List)) {
				NodeId Stmt = Child;
				while(Syntax.Is(Stmt, Role::LabeledStmt)) {
					NodeId Following = NoNode;
					for(const NodeId Part : Syntax.GetChildrenOf(Stmt)) if(Syntax.IsNamed(Part) && !Syntax.Is(Part, Role::LabelName)) {
						Following = Part;
					}
					Stmt = Following;
				}
				if(Syntax.Is(Stmt, Role::ShortVarDecl)) {
					const NodeId Left = Syntax.GetFieldChild(Stmt, ChildRole::Left);
					bool HasName = false, IsKnown = Left != NoNode, HasReassignment = false;
					for(const NodeId Name : Syntax.GetChildrenOf(Left)) {
						if(!Syntax.IsNamed(Name)) continue;
						if(!Syntax.Is(Name, Role::Identifier)) {
							IsKnown = false;
							continue;
						}
						const SyntaxNode &Named = Syntax.GetNode(Name);
						if(Named.Facts.DoesDiscardBinding) continue;
						HasName = true;
						HasReassignment = HasReassignment || BoundNames.contains(Named.Lexeme);
					}
					Syntax.Nodes[Stmt].Facts.CanReassignExistingBinding = !IsKnown || !HasName || HasReassignment;
					AddNames(Left);
				} else if(Syntax.Is(Stmt, Role::VarDeclNode) || Syntax.Is(Stmt, Role::ConstantDeclNode)) {
					Core::SyntaxModel::HasStoppedTraversal(
						Syntax,
						Stmt,
						[&Syntax, &AddNames](const NodeId Spec) -> WalkStep {
							// 宣言子以外のノードは更に辿る事の返戻
							if(!Syntax.Is(Spec, Role::VarSpec) && !Syntax.Is(Spec, Role::ConstantSpec)) return WalkStep::Descend;
							AddNames(Spec);
							// 初期化子の中へ降りない事の返戻
							return WalkStep::Skip;
						}
					);
				}
			}
		}
		// 終了
		return;
	}

	/**
	 * 識別子の中の Unicode のエスケープのデコード関数
	 * `\u` と４桁（`u` の繰返を含む），`\u{…}`，`\U` と８桁を読む
	 * エスケープの位置以後の名前のバイト数 L に対し O(L)
	 * @param Reading 入力の読取規則
	 * @param Name 名前のテキスト
	 * @param Pos エスケープの始まり（成功時はエスケープの後へ進む）
	 * @param Point デコードしたコードポイントの格納先
	 * @return 識別子の字として解釈出来るエスケープなら `true`
	 */
	bool SourceProjector::HasDecodedIdentifierEscape(
		const ReadingRules &Reading,
		const std::string_view Name,
		size_t &Pos,
		char32_t &Point
	) {
		// エスケープの記法と桁数の判定
		size_t At = Pos + 1;
		const bool IsShort = At < Name.size() && Name[At] == 'u';
		// エスケープのマーカーでない事の返戻
		if(!IsShort && (At >= Name.size() || Name[At] != 'U')) return false;
		while(At < Name.size() && Name[At] == Name[Pos + 1]) ++At;
		const bool IsBraced = IsShort && At < Name.size() && Name[At] == '{';
		const size_t First = At + IsBraced, Last = IsBraced ? Name.find('}', First) : First + (IsShort ? 4 : 8);
		// 桁数が確定したエスケープのデコードとコードポイントの検査
		// デコード出来ないエスケープ又は文法が指せない基本文字（`$`, `@`, `` ` `` を除く `U+00A0` 未満）の返戻
		if(
			// 数値のエスケープがデコード出来ないかの判定
			const auto HasInvalidDigits = [&] -> bool {
				// 整数の読取先を要求する数字列のデコード
				uint32_t Digits = static_cast<uint32_t>(Point);
				const std::from_chars_result Parsed = std::from_chars(Name.data() + First, Name.data() + Last, Digits, 16);
				Point = static_cast<char32_t>(Digits);
				// デコードの失敗又は Unicode のスカラー値でない事の返戻
				return Parsed.ec != std::errc{} || Parsed.ptr != Name.data() + Last || Point > 0X10FFFF || Point > 0XD7FF && Point < 0XE000;
			}; Last == std::string_view::npos || Last > Name.size() || Last == First || HasInvalidDigits() ||
			Reading.ShouldRestrictBasicIdentifierEscapes && Point < 0XA0 && Point != '$' && Point != '@' && Point != '`'
		) return false;
		Pos = Last + IsBraced;
		// デコード出来た事の返戻
		return true;
	}

	/**
	 * 識別子の書式文字の判定関数
	 * 固定の Unicode の範囲表の探索は O(1)
	 * @param Point コードポイント
	 * @return Unicode 17.0.0 の一般カテゴリー `Cf` なら `true`
	 */
	bool SourceProjector::IsFormatChar(const char32_t Point) {
		// 一般カテゴリー `Cf` の範囲（両端を含まない境界）
		static constexpr char32_t Ranges[][2] = {
			{0XAC, 0XAE},
			{0X5FF, 0X606},
			{0X61B, 0X61D},
			{0X6DC, 0X6DE},
			{0X70E, 0X710},
			{0X88F, 0X892},
			{0X8E1, 0X8E3},
			{0X180D, 0X180F},
			{0X200A, 0X2010},
			{0X2029, 0X202F},
			{0X205F, 0X2065},
			{0X2065, 0X2070},
			{0XFEFE, 0XFF00},
			{0XFFF8, 0XFFFC},
			{0X110BC, 0X110BE},
			{0X110CC, 0X110CE},
			{0X1342F, 0X13440},
			{0X1BC9F, 0X1BCA4},
			{0X1D172, 0X1D17B},
			{0XE0000, 0XE0002},
			{0XE001F, 0XE0080}
		};
		// 範囲に入る事の返戻
		for(const char32_t (&Range)[2] : Ranges) if(Point > Range[0] && Point < Range[1]) return true;
		// `Cf` でない事の返戻
		return false;
	}

	/**
	 * エラー領域が閉じないリテラルの内容で終わるかの判定関数（整形仕様 5.4，8.6）
	 * 閉じないリテラルの行の残りと，閉じの区切の無い正規表現の本文は，同じ行の後に続く字を内容に取り込む
	 * ノード数 N と閉じないリテラルの行の数 L に対し O(log(N + 1) + log(L + 1))
	 * @param SrcTree 解析結果
	 * @param Input 閉じないリテラルの行を記録した入力
	 * @param End エラー領域の終わり（空でない領域）
	 * @return 閉じないリテラルの内容で終わるなら `true`
	 */
	bool SourceProjector::DoesEndInLiteral(const ::ParsedTree &SrcTree, const ParseInput &Input, const uint32_t End) {
		const ParsedChild &Last = SrcTree.GetInnermostAt(End - 1);
		// 行の残りを内容とするリテラル又は閉じない正規表現の返戻
		return Input.IsInUnclosedLine(End - 1) || SrcTree.Is(Last.Node, Role::RegexPattern) && Last.End == End;
	}

	/**
	 * エラー領域がコードの終了タグで始まるかの判定関数（整形仕様 5.4，7.2.2）
	 * ノード数 N に対し O(log(N + 1))
	 * @param SrcTree 解析結果
	 * @param Start エラー領域の始まり（空でない領域）
	 * @return 終了タグで始まるなら `true`
	 */
	bool SourceProjector::DoesStartWithCodeCloser(const ::ParsedTree &SrcTree, const uint32_t Start) {
		// 終了タグの返戻
		return SrcTree.Is(SrcTree.GetInnermostAt(Start).Node, Role::PhpEndTag);
	}

	/**
	 * 開始の区切の後のタグが，コードを持たずに改行を持つかの判定関数（整形仕様 7.2.2，8.6）
	 * コメントを除いた入力と同じ判定とする為，コメントの本文の改行を数えず，整形で除く空の文の終端をコードに数えない
	 * ノード数 N，コードの前の長さ B，コメントの範囲の数 R に対し O(log(N + 1) + B + log(R + 1))
	 * @param SrcTree 解析結果
	 * @param Start 開始の区切の終わり
	 * @return 終了タグの前が空白・空の文の終端・コメントだけで，コメントの外に改行を持つなら `true`
	 */
	bool SourceProjector::DoesOpenBrokenBlankTag(const ::ParsedTree &SrcTree, const uint32_t Start) {
		const std::string_view Text = SrcTree;
		const std::vector<::ParsedTree::CommentSpan> &Comments = SrcTree.GetCommentSpans();
		std::vector<::ParsedTree::CommentSpan>::const_iterator Comment =
		std::ranges::lower_bound(Comments, Start, std::less<uint32_t>(), &::ParsedTree::CommentSpan::Start);
		bool HasNewline = false;
		uint32_t Pos = Start;
		while(Pos < Text.size()) {
			// コメントの本文の読飛し
			if(Comment != Comments.end() && Comment->Start <= Pos) {
				Pos = std::max(Pos, Comment++->End);
				continue;
			}
			// コードの始まり又は終了の区切での終了
			if(Text[Pos] != ';' && !std::isspace(static_cast<unsigned char>(Text[Pos]))) break;
			HasNewline = HasNewline || Text[Pos] == '\n';
			++Pos;
		}
		// 改行を持ち終了タグ迄にコードの無い事の返戻
		return HasNewline && Pos < Text.size() && DoesStartWithCodeCloser(SrcTree, Pos);
	}

	/**
	 * エラー領域が見出を終える語・区切で始まるかの判定関数（整形仕様 5.4，6.5.2）
	 * ノード数 N に対し O(log(N + 1))
	 * @param SrcTree 解析結果
	 * @param Start エラー領域の始まり（空でない領域）
	 * @return `;`, `then`, `do` の何れかで始まるなら `true`
	 */
	bool SourceProjector::DoesStartWithHeaderEnd(const ::ParsedTree &SrcTree, const uint32_t Start) {
		const TSNode First = SrcTree.GetInnermostAt(Start).Node;
		// 見出を終える語・区切の返戻
		return SrcTree.Is(First, Role::StmtTerminatorToken) || SrcTree.Is(First, Role::CondBodyDelimiterToken) ||
		SrcTree.Is(First, Role::IterationBodyDelimiterToken);
	}

	/**
	 * 範囲がコメント以外にコードのテキストを持つかの判定関数（整形仕様 5.4，7.3）
	 * ASCII の空白と Unicode の Zs（文法が空白と読まない垂直タブ・改ページ・全角空白を含む）とコメントの本文だけの範囲はコードを持たない
	 * 入力の末尾迄の閉じない本文の始まりから後のコメントの形は，処理系がコメントと読まない入力のエラーの内容で，コードのテキストとする
	 * 範囲の長さ B とコメントの範囲の数 R に対し O(B + log(R + 1))
	 * @param SrcTree 解析結果
	 * @param Start 範囲の始まり
	 * @param End 範囲の終わり（含まず）
	 * @param OpenFrom 入力の末尾迄の閉じない本文の始まり（無ければ空）
	 * @return 空白とコメント以外の字（不正なバイト列と閉じない本文を含む）を持つなら `true`
	 */
	bool SourceProjector::HasCodeText(
		const ::ParsedTree &SrcTree,
		const uint32_t Start,
		const uint32_t End,
		const std::optional<uint32_t> OpenFrom
	) {
		const std::string_view Text = SrcTree;
		const std::vector<::ParsedTree::CommentSpan> &Comments = SrcTree.GetCommentSpans();
		std::vector<::ParsedTree::CommentSpan>::const_iterator Comment = std::lower_bound(
			Comments.begin(),
			Comments.end(),
			Start,
			[](const ::ParsedTree::CommentSpan &Span, const uint32_t Pos) -> bool {
				// 位置より前で終わるコメントかの返戻
				return Span.End <= Pos;
			}
		);
		for(size_t Pos = Start; Pos < std::min<size_t>(End, Text.size());) {
			char32_t Point = 0;
			if(Comment != Comments.end() && Comment->Start <= Pos) {
				// 閉じない本文の中のコメントの形を持つ事の返戻
				if(OpenFrom && Comment->Start >= *OpenFrom) return true;
				// コメントの本文の読飛し
				Pos = Comment++->End;
			} else if(const unsigned char Byte = static_cast<unsigned char>(Text[Pos]); Byte < 0X80) {
				// ASCII の空白でない字を持つ事の返戻
				if(!std::isspace(Byte)) return true;
				++Pos;
			// Unicode の空白でない字又は不正なバイト列を持つ事の返戻
			} else if(!TextEdit::IsUtf8Decoded(Text, Pos, Point) || !IsUnicodeSpace(Point)) return true;
		}
		// 空白とコメントだけの範囲の返戻
		return false;
	}

	/**
	 * エラー領域の不透明な本文として分離しなかったコメントを直に囲むノードかの判定関数（整形仕様 5.4）
	 * 其のノードはコメントと其の間隙を原文の儘保ち，コメントを通常のアンカーへ移さない
	 * 直接の子の数 C と分離の照会費用 Q・祖先の深さ D に対し O(C Q + D)
	 * @param SrcTree コメントを分離した解析結果
	 * @param Separated 投影の間だけ持つコメントの分離の結果
	 * @param Node パーサーのノード
	 * @param Children カーソルで１度取得した子とフィールド
	 * @return エラー領域の内側で，分離しなかった幅の有るコメントを子又は子の間の間隙に持つなら `true`
	 */
	bool SourceProjector::HasOpaqueComment(
		const ::ParsedTree &SrcTree,
		const CommentSeparation &Separated,
		const TSNode Node,
		const std::span<const ParsedChild> Children
	) {
		// 子の間の間隙にコメントを持つ事の返戻
		if(Separated.GapHosts.contains(Node.id)) return true;
		// 分離しなかった幅の有るコメントの子の探索
		if(
			std::none_of(
				Children.begin(),
				Children.end(),
				[&SrcTree, &Separated](const ParsedChild &Child) -> bool {
					// 分離しなかった幅の有るコメントかの返戻
					return SrcTree.GetProfile().GetKindOf(Child.Symbol).Roles.test(static_cast<size_t>(Role::Comment)) &&
					!Separated.IsSeparatedComment(SrcTree, Child.Node) && SrcTree.GetStart(Child.Node) < SrcTree.GetEnd(Child.Node);
				}
			)
		// 不透明なコメントを子に持たない事の返戻
		) return false;
		// エラー領域の内側である事の返戻
		for(TSNode Up = Node; !ts_node_is_null(Up); Up = SrcTree.GetParentOf(Up)) if(SrcTree.Is(Up, Role::Error)) return true;
		// エラー領域の外である事の返戻
		return false;
	}

	/**
	 * 範囲の先頭の行の後に，読めなかったディレクティブの行だけが続くかの判定関数（空行を除く，トークン間空白仕様 3.4）
	 * 範囲の長さ L，其の行の数 K，ディレクティブの行の数 P と入力の位置へ戻す費用 Q に対し O(L + K (log(P + 1) + Q))
	 * @param SrcTree 解析結果
	 * @param Input 解析用の入力
	 * @param From 範囲の始まり
	 * @param To 範囲の終わり
	 * @return 後の行を持ち，相対位置を保つコードの行を持たない範囲なら `true`
	 * @throws std::out_of_range 照会する位置が対応する表の範囲外の場合
	 */
	bool SourceProjector::HasOnlyDirectiveLines(
		const ::ParsedTree &SrcTree,
		const ParseInput &Input,
		const uint32_t From,
		const uint32_t To
	) {
		const std::string_view Text = std::string_view(SrcTree).substr(0, To);
		bool HasLine = false;
		for(size_t At = Text.find('\n', From); At < To; At = Text.find('\n', At)) {
			At = Text.find_first_not_of(AsciiWhitespaceAnd<'\v'>, At);
			if(At >= To) break;
			const uint32_t Start = SrcTree.OffsetInInput(static_cast<uint32_t>(At));
			// コードの行が在る事の返戻
			if(!std::ranges::binary_search(Input.DirectiveLines, Start, {}, &std::pair<uint32_t, uint32_t>::first)) return false;
			HasLine = true;
		}
		// ディレクティブの行だけが続く事の返戻
		return HasLine;
	}

	/**
	 * 閉じの前のインデントを，補間を含む全ての行へ要求する引用かの判定関数（整形仕様 5.6）
	 * O(1)
	 * @param SrcTree 解析結果
	 * @param Node 引用のノード
	 * @return 閉じの行にインデントが在り，其れを他の行へ要求する文法なら `true`
	 */
	bool SourceProjector::DoesCloseBindIndent(const ::ParsedTree &SrcTree, const TSNode Node) {
		// 閉じのインデントを要求しない文法の返戻
		if(!SrcTree.GetReading().DoesCloseIndentBindInterpolation) return false;
		// 終端の列番号は最終行のバイト数
		const uint32_t Column = ts_node_end_point(Node).column;
		const std::string_view Text = SrcTree.GetView(Node);
		// 引用内に改行が在り，最終行がインデントで始まるかの返戻
		return Column && Column < Text.size() && (Text[Text.size() - Column] == ' ' || Text[Text.size() - Column] == '\t');
	}

	/**
	 * 原文の構造だけで子へ降りずテキストを保つかを決めるノードの判定関数（整形仕様 5.4，5.6）
	 * コメントの分離の前に決まる判定で，コメントの分離と投影が共有し，テキストを保つノードの中のコメントを通常のアンカーへ移さない
	 * 候補の子の数 C，文字列の補間の部分木の大きさ S，文字列の長さ N と照会の総費用 Q に対し O(C + S + N + Q)
	 * @param SrcTree 解析結果
	 * @param Node パーサーのノード（子を持つ物）
	 * @param Roles 記号の表から取得した役割
	 * @param Children 直接の子とフィールド
	 * @param HasFilePreamble ファイル先頭のバイト列として読むか
	 * @return テキストを保つなら `true`，子へ降りるなら `false`，コメントの分離の結果に依るなら無
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 * @throws ProcessingInterrupted 処理の中断を要求済の場合
	 */
	std::optional<bool> SourceProjector::GetStructuralVerbatim(
		const ::ParsedTree &SrcTree,
		const TSNode Node,
		const RoleSet &Roles,
		const std::span<const ParsedChild> Children,
		const bool HasFilePreamble
	) {
		// 読替後のノードの固定の役割の照会
		const auto Has = [&Roles](const Role Wanted) -> bool {
			// 役割の有無の返戻
			return Roles.test(static_cast<size_t>(Wanted));
		};
		// 厳密な先頭記法に当たらない宣言は，引用符・区切の変更で有効化しない
		if(
			const ReadingRules &Reading = SrcTree.GetReading();
			HasFilePreamble && !Reading.EncodingBytePrefix.empty() && !Children.empty()
		) {
			if(
				const std::string_view Head = Reading.EncodingBytePrefix.substr(0, Reading.EncodingBytePrefix.find_first_of(" \t"));
				SrcTree.GetView(Children.front().Node) == Head
			) {
				if(
					const std::string_view Text = SrcTree.GetView(Node);
					SrcTree.GetStart(Node) || Text.size() > Reading.EncodingPrescanBytes || !Text.starts_with(Reading.EncodingBytePrefix) ||
					!Text.ends_with(Reading.EncodingByteSuffix)
				// 宣言の不成立を表すテキストを保つ事の返戻
				) return true;
			}
		}
		// 複数の語から成る二項演算子は，語の間の空白とコメントを分けて投影する事の返戻
		if(!SrcTree.IsNamed(Node)) return !SrcTree.Is(SrcTree.GetParentOf(Node), Role::BinaryExpr);
		if(Has(Role::VerbatimInterpolation) && SrcTree.Is(SrcTree.GetParentOf(Node), Role::InterpolatedLiteral)) {
			const ::ParsedTree::NodeRelations &Relations = *SrcTree.Syntax.Relations;
			const ::ParsedTree::NodeRelation *const Own = Relations.Parents.Find(Node.id);
			// 波括弧の内側の式は通常の式として投影する
			if(Own) {
				const uint32_t Begin = Relations.Parents.Records[Own->Parent].Begin;
				for(uint32_t Slot = Own->Slot; Slot > Begin;) {
					const TSNode Prev = Relations.Children[--Slot].Node;
					// 直前の構文が開き波括弧でない単純な補間を保つ事の返戻
					if(!ts_node_is_extra(Prev)) return !SrcTree.Is(Prev, Role::OpeningBraceToken);
				}
			}
			// 先頭の単純な補間を保つ事の返戻
			return true;
		}
		// ドキュメントの要素は本文とタグの境界を個別に投影し，マクロのトークン列は子へ投影して意味を持つ境界を保つ（整形仕様 5.3，5.6）
		// ドキュメントの要素又はマクロの構文を子へ投影する事の返戻
		if(Has(Role::MarkupContainer) || Has(Role::MacroRuleDef) || Has(Role::PreservedTokenSeq)) return false;
		// 閉じのインデントを要求する引用の，改行を除けない構文を含む補間は，生成するタブで要求を満たせない為，引用を原文の儘保つ
		if(Has(Role::StrLikeAll) && DoesCloseBindIndent(SrcTree, Node)) {
			std::vector<ParsedChild> Parts(Children.begin(), Children.end());
			while(!Parts.empty()) {
				const ParsedChild Part = Parts.back();
				Parts.pop_back();
				if(
					SrcTree.Is(Part.Node, Role::HardLineDirective) ||
					SrcTree.Is(Part.Node, Role::Comment) && SrcTree.GetView(Part.Node).find('\n') != std::string_view::npos
				// 改行を除けない構文を含む事の返戻
				) return true;
				// 内側の引用は，自身の閉じで別に判定する
				if(SrcTree.Is(Part.Node, Role::StrLikeAll)) continue;
				const std::span<const ParsedChild> Nested = SrcTree.GetChildrenOf(Part.Node);
				Parts.insert(Parts.end(), Nested.begin(), Nested.end());
			}
		}
		// 補間の無いリテラルは，引用の変更前後で同じトークンの葉として投影する
		if(Has(Role::InterpolatedLiteral)) {
			std::vector<ParsedChild> Parts(Children.begin(), Children.end());
			bool HasCode = false;
			while(!Parts.empty()) {
				const ParsedChild Part = Parts.back();
				Parts.pop_back();
				if(const ProjectionChecks &Checks = SrcTree.GetProfile().GetProjectionChecks(Part.Symbol); Checks.IsLiteralBody) {
					const std::span<const ParsedChild> Nested = SrcTree.GetChildrenOf(Part.Node);
					Parts.insert(Parts.end(), Nested.begin(), Nested.end());
				} else if(Part.IsNamed && !Checks.IsLiteralText) {
					HasCode = true;
					break;
				}
			}
			// 本文だけの引用を単独のトークンとして保つ事の返戻
			if(!HasCode) return true;
		}
		// 埋込式と埋込式を持つ文字列は，葉の集合に在るが埋込式を正規化する為に降りる（整形仕様 5.6）
		// 途中の行の終わりから後送の本文が挟まる文字列も，本文を文字列の字から分ける為に降りる
		const bool IsInterpolated = Has(Role::StrInterpolation) || Has(Role::InterpolatedLiteral) ||
		(Has(Role::SpaceSkip) || Has(Role::SrcLeaf) || Has(Role::VerbatimSubtree) || Has(Role::VerbatimQuotedStr)) && std::any_of(
			Children.begin(),
			Children.end(),
			[&SrcTree](const ParsedChild &Child) -> bool {
				const RoleSet &ChildRoles = SrcTree.GetProfile().GetKindOf(Child.Symbol).Roles;
				// 埋込式又は後送の本文の子かの返戻
				return ChildRoles.test(static_cast<size_t>(Role::StrInterpolation)) ||
				ChildRoles.test(static_cast<size_t>(Role::DeferredLiteralBody));
			}
		);
		// エラー領域は子のトークンと其の間隙を保つ境界として投影する為に降りる（整形仕様 5.4）
		// 補間を持たない引用文字列とテキストをコピーする種別の返戻
		if(
			(Has(Role::LiteralContent) || Has(Role::VerbatimQuotedStr)) && !IsInterpolated ||
			Has(Role::SrcCopiedNode) && !Has(Role::Error) || Has(Role::MarkupDeclaration) || Has(Role::ImportLeaf) ||
			Has(Role::ElementText) ||
			Has(Role::SpaceSkip) && !Has(Role::EqualsTight) && !Has(Role::EqualsSpaced) && !Has(Role::NormColon) && !IsInterpolated ||
			Has(Role::SrcLeaf) && (SrcTree.GetReading().HasOuterText || !Has(Role::QualifiedNameNode)) && !Has(Role::AngleBracketList) &&
			!IsInterpolated
		) return true;
		// プリプロセッサーディレクティブはディレクティブの語・名前・仮引数・本体のトークンを構文として投影し，解析の為にマーカーへ置き換えた連結指定は１つの葉としてデコードする事（整形仕様 5.2，トークン間空白仕様 3.4）の返戻
		if(Has(Role::Preproc)) return ParseAdapter::IsLinkageGuard(SrcTree, Node);
		// 未確定の演算子連鎖の範囲が文の並び等と重なっても，RepairOperatorBindings が連鎖に含めた式だけを保護（読みの分かれる範囲は構文の種類を問わない）
		const uint32_t Start = SrcTree.GetStart(Node), End = SrcTree.GetEnd(Node);
		const bool IsUnsettled =
		std::binary_search(SrcTree.ProtectedOperatorChains.begin(), SrcTree.ProtectedOperatorChains.end(), std::pair{Start, End}) && (
			Has(Role::BinaryPrecExpr) || Has(Role::ConditionalOperatorExpr) || Has(Role::OperatorPrecBoundary) ||
			Has(Role::PostfixBindingExpr) || Has(Role::PrefixExpr) || SrcTree.HasSplitReadingIn(Start, End)
		);
		// 未確定の演算子連鎖と，整形出来ない構文とテキストが値に為る領域の返戻
		if(
			IsUnsettled || Has(Role::VerbatimSubtree) && !Has(Role::TemplateInstantiationType) && !IsInterpolated ||
			Has(Role::BinaryPrecExpr) && HasLopsidedOperator(SrcTree, Children) ||
			SrcTree.GetRules().IsWhitespaceSemantic && SrcTree.IsCssUrlArgs(Node)
		) return true;
		// コメントの分離の結果に依る判定へ委ねる事の返戻
		return std::nullopt;
	}

	/**
	 * テンプレートの地の文と区切を表す解析用のトークンかの判定関数（整形仕様 5.2）
	 * デコードデータの数 R に対し O(log R)
	 * @param SrcTree 解析結果
	 * @param Start 解析用の本文に於けるトークンの始まり
	 * @param End 解析用の本文に於けるトークンの終わり
	 * @return 地の文と区切を表す語又は文の区切なら `true`
	 */
	bool SourceProjector::IsTemplateBoundaryToken(const ::ParsedTree &SrcTree, const uint32_t Start, const uint32_t End) {
		// 同じ範囲の復元の記録の取得
		const LexemeRestoration *const Restoration = SrcTree.GetRestorationAt(Start, End, true);
		// 地の文と区切を表す記録かの返戻
		return Restoration && Restoration->IsTemplateBoundary;
	}

	/**
	 * 子へ降りずテキストを保つノードかの判定関数（整形仕様 5.4，5.6）
	 * 値の内容・読めなかった領域・処理系で読みの分かれる本文等は，トークンへ分けずに１つの葉として保つ
	 * 原文の構造だけで決まる判定はコメントの分離と共有し，残りは分離したコメントの位置で決める
	 * 候補の子の数 C，文字列の直接の子の補間の部分木の大きさ S と分離・マクロ・トークンの判定の総費用 Q に対し O(C + S + Q)
	 * @param SrcTree コメントを分離した解析結果
	 * @param Separated 投影の間だけ持つコメントの分離の結果
	 * @param Node パーサーのノード（子を持つ物）
	 * @param Roles 記号の表から取得した役割
	 * @param Children カーソルで１度取得した子とフィールド
	 * @param HasFilePreamble ファイル先頭のバイト列として読むか
	 * @return 子へ降りないノードなら `true`
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	bool SourceProjector::IsVerbatimNode(
		const ::ParsedTree &SrcTree,
		const CommentSeparation &Separated,
		const TSNode Node,
		const RoleSet &Roles,
		const std::span<const ParsedChild> Children,
		const bool HasFilePreamble
	) {
		// 原文の構造だけで決まる判定の返戻
		if(const std::optional<bool> Structural = GetStructuralVerbatim(SrcTree, Node, Roles, Children, HasFilePreamble)) {
			return *Structural;
		}
		// 読替後のノードの固定の役割の照会
		const auto Has = [&Roles](const Role Wanted) -> bool {
			// 役割の有無の返戻
			return Roles.test(static_cast<size_t>(Wanted));
		};
		TSNode Only{};
		uint32_t ChildCount = 0;
		bool HasSeparatedComment = false;
		for(const ParsedChild &Child : Children) {
			if(
				SrcTree.GetProfile().GetKindOf(Child.Symbol).Roles.test(static_cast<size_t>(Role::Comment)) &&
				Separated.IsSeparatedComment(SrcTree, Child.Node)
			) {
				HasSeparatedComment = true;
				continue;
			}
			if(!ChildCount) Only = Child.Node;
			++ChildCount;
		}
		// 空白が意味を持つ文法の単位付の数値で子が複数の物の返戻
		if(SrcTree.GetRules().IsWhitespaceSemantic && ChildCount > 1 && Has(Role::DimensionNum)) return true;
		// 子の外に空白以外のテキストを持つ唯一の子（パーサーがトークンをノードへ出さなかった形）の返戻（根は子の並びを組む為に除く）
		// 分離したコメントを子に持つノードは，テキストを保つと其のコメントのアンカーを失う為に子へ降りる
		if(ChildCount == 1 && !HasSeparatedComment && !IsTreeRoot(Node)) {
			const std::string Before = Separated.BuildSeparatedText(SrcTree, SrcTree.GetStart(Node), SrcTree.GetStart(Only));
			const std::string After = Separated.BuildSeparatedText(SrcTree, SrcTree.GetEnd(Only), SrcTree.GetEnd(Node));
			// 空白・文を終える隠れた区切記号（文境界でトークンにしない）・行継続の記号以外のテキストを持つか
			const auto HasToken = [&SrcTree](std::string_view Text) -> bool {
				// トークンの境界と継続記法の取得
				const std::string_view Terminator = SrcTree.GetRules().GetSpelling(Word::StmtEnd);
				const std::string_view Continuation = SrcTree.GetRules().GetSpelling(Word::LineContinuation);
				while(!Text.empty()) {
					if(std::string_view(" \t\r\n").find(Text.front()) != std::string_view::npos) Text.remove_prefix(1);
					else if(!Terminator.empty() && Text.starts_with(Terminator)) Text.remove_prefix(Terminator.size());
					else if(!Continuation.empty() && Text.starts_with(Continuation) && Text.substr(Continuation.size()).starts_with('\n')) {
						Text.remove_prefix(Continuation.size());
					// トークンのテキストを持つ事の返戻
					} else return true;
				}
				// トークンのテキストを持たない事の返戻
				return false;
			};
			// 子の外に文境界以外のトークンを持つ唯一の子かの返戻
			return !Has(Role::MarkupElementNode) && (HasToken(Before) || HasToken(After));
		}
		// 子へ降りるノードの返戻
		return false;
	}

	/**
	 * 解析用に補った位置を除く範囲の断片を繋いだテキストの合成関数（整形仕様 5.2）
	 * 範囲の中の補った位置の数 I と断片のテキストの費用の総和 P に対し O(log(|Inserted| + 1) + I + P)
	 * @param Inserted 補った１字の位置（昇順）
	 * @param From 範囲の始まり
	 * @param To 範囲の終わり
	 * @param Piece 補った位置を含まない断片のテキストの取得関数
	 * @return 補った位置を除いて繋いだテキスト
	 * @throws std::bad_alloc 合成するテキストのメモリーを確保出来ない場合
	 * @throws std::length_error 合成するテキストが格納先の上限を超える場合
	 */
	template<class Fragment> std::string SourceProjector::JoinUninserted(
		const std::vector<uint32_t> &Inserted,
		const uint32_t From,
		const uint32_t To,
		const Fragment &Piece
	) {
		// 重なるノードの間にはコピーするテキストが無い事の返戻
		if(To < From) return {};
		std::vector<uint32_t>::const_iterator Pos = std::lower_bound(Inserted.begin(), Inserted.end(), From);
		// 補った位置を含まない範囲の断片の返戻
		if(Pos == Inserted.end() || *Pos >= To) return Piece(From, To);
		std::string Text;
		Text.reserve(To - From);
		uint32_t Cursor = From;
		for(; Pos != Inserted.end() && *Pos < To; ++Pos) {
			Text.append(Piece(Cursor, *Pos));
			Cursor = *Pos + 1;
		}
		Text.append(Piece(Cursor, To));
		// 原文に在ったテキストだけの返戻
		return Text;
	}

	/**
	 * テキストを保つノードのテキストの取得関数（整形仕様 5.6）
	 * 解析の為にマーカーへ置き換えた連結指定は其のトークンだけ，CSS の `url()` は引数の参照先のテキストを保つ
	 * 子を持つノードの中に在る，解析用に補った文の区切・括弧・トークンは，原文に無い為に除く（整形仕様 5.2）
	 * テキストのバイト数 B と分離・デコード・解析結果の取得の総費用 Q に対し O(B + Q)
	 * @param SrcTree コメントを分離した解析結果
	 * @param Separated 投影の間だけ持つコメントの分離の結果
	 * @param Inserted 解析用に補った位置（昇順）
	 * @param Node パーサーのノード
	 * @param End ノードの内のテキストの終わり
	 * @return 葉のテキスト
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	std::string SourceProjector::GetVerbatimText(
		const ::ParsedTree &SrcTree,
		const CommentSeparation &Separated,
		const std::vector<uint32_t> &Inserted,
		const TSNode Node,
		const uint32_t End
	) {
		// テキストを保つノードのテキストの取得
		if(ParseAdapter::IsLinkageGuard(SrcTree, Node)) {
			// 解析の為にマーカーへ置き換えた連結指定のトークン（ディレクティブを終える改行を含めない）の返戻
			return Separated.GetDecodedText(
				SrcTree,
				SrcTree.GetStart(Node),
				SrcTree.GetEnd(SrcTree.GetChild(Node, SrcTree.GetChildCount(Node) - 1))
			);
		}
		const uint32_t Start = SrcTree.GetStart(Node);
		if(SrcTree.GetRules().IsWhitespaceSemantic && SrcTree.GetChildCount(Node) && SrcTree.IsCssUrlArgs(Node)) {
			// URL の引数のテキストの返戻
			return ParseAdapter::DecodeLexeme(SrcTree, SrcTree.substr(Start, End - Start), Start);
		}
		// アンカーへ紐付けたコメントを除き，断片毎にデコードした葉のテキストの返戻（補った文の区切其の物の葉は，文を終えるトークンとして保つ）
		if(!SrcTree.GetChildCount(Node)) return Separated.GetDecodedText(SrcTree, Start, End);
		// 更に，解析用に補った位置を除いた原文のテキストの返戻
		return JoinUninserted(
			Inserted,
			Start,
			End,
			[&SrcTree, &Separated](const uint32_t Begin, const uint32_t Limit) -> std::string {
				// 分離したコメントを除きデコードした断片の返戻
				return Separated.GetDecodedText(SrcTree, Begin, Limit);
			}
		);
	}

	/**
	 * 呼出又は其れへの代入と読まれた括弧付宣言子の投影の修復関数
	 * 基本型又は宣言済の型を用い，文全体が宣言子と任意の初期化子だけに為る形を確定する
	 * 文法の記号数 G，ノード数 N，修復する宣言子の総ノード数 D，コメント数 C，名前の照合・有効範囲の照会の総費用 Q に対し期待値 O(G + N + D + C + Q)
	 * @param SrcTree 型名と値の宣言をインデックス化した解析結果
	 * @param Profile 入力で確定した文法
	 * @param RecordedNodes 入力の解析ノード
	 * @param ExtraNodes 補った解析ノード
	 * @param Sources 各ノードの原文の出所
	 * @param Result 投影した構文とコメント
	 * @throws std::bad_alloc 宣言子列又はアンカーの移譲先の確保に失敗した場合
	 * @throws std::out_of_range 確定した宣言のノードが投影に無い場合（内部の不変条件の破壊）
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	void SourceProjector::RebindParenthesizedDecls(
		const ::ParsedTree &SrcTree,
		const GrammarProfile &Profile,
		const ParsedNodes RecordedNodes,
		const std::span<const TSNode> ExtraNodes,
		std::vector<Origin> &Sources,
		ProjectionResult &Result
	) {
		// 修復を要する宣言を持たない入力の終了
		if(SrcTree.ReboundDecls.empty()) return;
		SyntaxModel &Syntax = Result.Syntax;
		std::unordered_map<const void *, NodeId> Projected;
		for(NodeId Id = 0; Id < Sources.size(); ++Id) {
			if(const TSNode Src = SrcNode(Sources[Id], RecordedNodes, ExtraNodes); !ts_node_is_null(Src)) Projected.emplace(Src.id, Id);
		}
		std::unordered_map<NodeId, NodeId> Anchors;
		// 原文のノードに対応する識別子の取得
		const auto NodeIdentifierOf = [&](const TSNode Node) -> NodeId {
			// 投影したノードの識別子の返戻
			return Projected.at(Node.id);
		};
		// 投影したノードの構造種別の変更
		const auto Retype = [&](const NodeId Id, const Role Shape) -> void {
			// ノードの役割と記号の更新
			const TSSymbol Symbol = Profile.FindSymbolWithRole(Shape);
			SyntaxNode &Node = Syntax.Nodes[Id];
			Node.Kind = {&Profile.GetKindOf(Symbol)};
			Node.Facts.SetForms(Profile.GetFormsOf(Symbol));
			Node.Facts.BlankKey = Profile.GetBlankKeyOf(Symbol);
			// 終了
			return;
		};
		// ノードの切離と移譲先の記録
		const auto Detach = [&](const NodeId Id, const NodeId Dst) -> void {
			// 元の親からのノードの分離
			Syntax.Nodes[Id].Children.clear();
			Syntax.Nodes[Id].Parent = NoNode;
			Syntax.KeptAfter[Id] = Syntax.GetKeptFrom(Id + 1);
			Anchors.emplace(Id, Dst);
			// 終了
			return;
		};
		const uint64_t DimensionField = Profile.GetFieldBits(ChildRole::SizeField);
		for(const ::ParsedTree::ParenthesizedDecl &Original : SrcTree.ReboundDecls) {
			const std::unordered_map<const void *, NodeId>::const_iterator Found = Projected.find(Original.Stmt.id);
			if(Found == Projected.end() || !Syntax.Is(Found->second, Role::ExprStmt)) continue;
			const NodeId Stmt = Found->second, Type = NodeIdentifierOf(Original.Type);
			NodeId Call = NoNode, Args = NoNode;
			uint32_t DeclaratorStart;
			Retype(Stmt, Role::LeadingConstDecl);
			if(Syntax.Is(Type, Role::IdentifierLeafLike)) Retype(Type, Role::TypeName);
			Syntax.Nodes[Type].Fields = Syntax.GetFieldBit(ChildRole::Type);
			if(ts_node_is_null(Original.Call)) {
				// 型を二項式から外し，残る演算子と右辺を宣言子へ投影
				const NodeId Root = NodeIdentifierOf(Original.Items.front().Root);
				Syntax.Nodes[Root].Children.erase(Syntax.Nodes[Root].Children.begin());
				DeclaratorStart = Sources[Syntax.Nodes[Root].Children.front()].Start;
			} else {
				// 型の呼出だけを外し，外側の関数・配列の宣言子へ括弧付宣言子を結ぶ
				Call = NodeIdentifierOf(Original.Call);
				Args = NodeIdentifierOf(Original.Args);
				Syntax.Nodes[Syntax.Nodes[Call].Parent].Children[Syntax.Nodes[Call].Idx] = Args;
				Syntax.Nodes[Args].Parent = Syntax.Nodes[Call].Parent;
				Syntax.Nodes[Args].Idx = Syntax.Nodes[Call].Idx;
				DeclaratorStart = Sources[Args].Start;
			}
			NodeBuffer<NodeId> Children(&Syntax.Nodes.get_allocator().Storage->Ranges);
			Children.push_back(Type);
			for(size_t Idx = 0; Idx < Original.Items.size(); ++Idx) {
				const ::ParsedTree::DeclaratorItem &Item = Original.Items[Idx];
				const NodeId Root = NodeIdentifierOf(Item.Root);
				for(const ::ParsedTree::DeclaratorPart &Part : Item.Parts) {
					const NodeId Id = NodeIdentifierOf(Part.Node);
					Retype(Id, Part.Shape);
					if(!Idx && Sources[Id].Start < DeclaratorStart) Sources[Id].Start = DeclaratorStart;
					SyntaxNode &Node = Syntax.Nodes[Id];
					if(
						const NodeId Indices = Part.Shape == Role::ArrayDeclarator ? Syntax.GetNamedChild(Id, 1) : NoNode;
						Syntax.Is(Indices, Role::ArgSeq)
					) {
						Node.Children.pop_back();
						const std::span<const NodeId> Brackets = Syntax.Nodes[Indices].Children;
						Node.Children.insert(Node.Children.end(), Brackets.begin(), Brackets.end());
						Detach(Indices, Id);
					}
					NodeId First = NoNode;
					for(uint32_t ChildIdx = 0; ChildIdx < Node.Children.size(); ++ChildIdx) {
						const NodeId Child = Node.Children[ChildIdx];
						SyntaxNode &Val = Syntax.Nodes[Child];
						Val.Parent = Id;
						Val.Idx = ChildIdx;
						Val.Fields = 0;
						if(Syntax.IsNamed(Child)) {
							if(First == NoNode) First = Child;
							else if(Part.Shape == Role::FunctionDeclarator) Val.Fields = Syntax.GetFieldBit(ChildRole::Params);
							else if(Part.Shape == Role::ArrayDeclarator) Val.Fields = DimensionField;
						}
					}
					// 括弧付・参照の宣言子には宣言子のフィールドが無い（ポインター・関数・配列の宣言子には在る）
					if(Part.Shape == Role::PtrDeclarator || Part.Shape == Role::FunctionDeclarator || Part.Shape == Role::ArrayDeclarator) {
						Syntax.Nodes[First].Fields = Syntax.GetFieldBit(ChildRole::Declarator);
					}
				}
				Syntax.Nodes[Root].Fields = Syntax.GetFieldBit(ChildRole::Declarator);
				if(!ts_node_is_null(Item.Val)) {
					const NodeId Initializer = NodeIdentifierOf(Item.Expr), Val = NodeIdentifierOf(Item.Val);
					Retype(Initializer, Role::InitDeclarator);
					Syntax.Nodes[Initializer].Fields = Syntax.GetFieldBit(ChildRole::Declarator);
					for(const NodeId Child : Syntax.GetChildrenOf(Initializer)) {
						Syntax.Nodes[Child].Fields =
						Child == Root ? Syntax.GetFieldBit(ChildRole::Declarator) : Child == Val ? Syntax.GetFieldBit(ChildRole::Val) : 0;
					}
					Sources[Initializer].Start = Sources[Root].Start;
					Children.push_back(Initializer);
				} else Children.push_back(Root);
				if(Idx < Original.Commas.size()) {
					const NodeId Comma = NodeIdentifierOf(Original.Commas[Idx]);
					Syntax.Nodes[Comma].Fields = 0;
					Children.push_back(Comma);
				}
			}
			for(const NodeId Child : Syntax.GetChildrenOf(Stmt)) if(!Syntax.IsNamed(Child)) Children.push_back(Child);
			Syntax.Nodes[Stmt].Children = std::move(Children);
			for(uint32_t Idx = 0; Idx < Syntax.Nodes[Stmt].Children.size(); ++Idx) {
				SyntaxNode &Child = Syntax.Nodes[Syntax.Nodes[Stmt].Children[Idx]];
				Child.Parent = Stmt;
				Child.Idx = Idx;
			}
			if(Call != NoNode) Detach(Call, Args);
			for(const TSNode Wrapper : Original.Wrappers) Detach(NodeIdentifierOf(Wrapper), Stmt);
		}
		for(CommentRecord &Comment : Result.Comments.EditRecords()) {
			if(const std::unordered_map<NodeId, NodeId>::const_iterator Dst = Anchors.find(Comment.Anchor); Dst != Anchors.end()) {
				Comment.Anchor = Dst->second;
			}
		}
		// 終了
		return;
	}

	/**
	 * 許容対象外の破損を含むノードと，補完トークンを直接持つノードの収集関数（整形仕様 5.3，5.4）
	 * 記録したノード数 V と修復した宣言の範囲数 R に対し O(V log(R + 1))
	 * @param SrcTree 受理した解析結果
	 * @param Input 適応済の入力
	 * @param Nodes 投影中に記録したノードの原文順の並び
	 * @param TemplateDecls 束縛と文全体の構文から修復した宣言の範囲（位置順）
	 * @param BrokenMissingParents 許容対象外の補完トークンを直接持つパーサーノードの格納先（空で渡す）
	 * @param BrokenSubtrees 許容対象外の破損を含むパーサーノードの格納先（空で渡す）
	 * @throws std::bad_alloc 照会・生成で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	void SourceProjector::CollectBrokenNodes(
		const ::ParsedTree &SrcTree,
		const ParseInput &Input,
		const ParsedNodes Nodes,
		const std::span<const std::pair<uint32_t, uint32_t>> TemplateDecls,
		std::unordered_set<const void *> &BrokenMissingParents,
		std::unordered_set<const void *> &BrokenSubtrees
	) {
		// 破損の有無を調べる根
		const TSNode Root = SrcTree.GetRoot();
		// 破損の無い木の終了
		if(!SrcTree.HasError(Root) && Input.ProtectedRanges.empty()) return;
		for(const ProtectedError &Error : Input.ProtectedErrors) BrokenSubtrees.insert(Error.Node.id);
		const ReadingRules &Reading = SrcTree.GetReading();
		std::vector<TSNode> Path;
		for(size_t NodeIdx = 0; NodeIdx < Nodes.GetSize(); ++NodeIdx) {
			const TSNode Node = Nodes[NodeIdx];
			const TSNode Parent = SrcTree.GetParentOf(Node);
			while(!Path.empty() && !ts_node_eq(Path.back(), Parent)) {
				// 既存の祖先経路を閉じる時の分類済の破損の親への集約
				if(Path.size() > 1 && BrokenSubtrees.contains(Path.back().id)) BrokenSubtrees.insert(Path[Path.size() - 2].id);
				Path.pop_back();
			}
			if(!ts_node_is_null(Parent) && Path.empty()) {
				std::vector<TSNode> Missing;
				for(TSNode Up = Parent; !ts_node_is_null(Up); Up = SrcTree.GetParentOf(Up)) Missing.push_back(Up);
				Path.assign(Missing.rbegin(), Missing.rend());
			}
			const uint32_t Start = SrcTree.GetStart(Node), End = SrcTree.GetEnd(Node);
			const std::span<const std::pair<uint32_t, uint32_t>>::iterator After = std::upper_bound(
				TemplateDecls.begin(),
				TemplateDecls.end(),
				Start,
				[](const uint32_t Pos, const std::pair<uint32_t, uint32_t> &Range) -> bool {
					return Pos < Range.first;
				}
			);
			const bool IsRepaired = After != TemplateDecls.begin() && Start < std::prev(After)->second && End <= std::prev(After)->second;
			const bool IsBroken = !IsRepaired && SyntaxParser::IsBrokenNode(SrcTree, Node, std::span<const TSNode>(Path));
			if(IsBroken) BrokenSubtrees.insert(Node.id);
			// 既存の末尾カンマの除外を保つ，許容対象外の欠落の構文事実への投影（最上位の単位の間を保護した根の直下の欠落は保護本文に属する）
			if(
				IsBroken && SrcTree.IsMissing(Node) && !ts_node_is_null(Parent) &&
				(Input.IndependentUnits.empty() || !ts_node_eq(Parent, Root)) &&
				(!Reading.CanTolerateTrailingCommaError || ts_node_is_null(SyntaxParser::JsonTrailingCommaToken(SrcTree, Node)))
			) BrokenMissingParents.insert(Parent.id);
			Path.push_back(Node);
		}
		// 最後に開いた儘の祖先経路への分類の集約
		while(Path.size() > 1) {
			if(BrokenSubtrees.contains(Path.back().id)) BrokenSubtrees.insert(Path[Path.size() - 2].id);
			Path.pop_back();
		}
		// 終了
		return;
	}

	/**
	 * パーサーの読違を，実引数・値の並びと意味を保つ境界へ変換する関数
	 * ノード数 N，子の総数 C，ノード毎の境界の数 B に対し O(N + C B)
	 * @param Syntax 投影中の構文
	 * @param Reading 入力側の読取規則
	 * @param Sources ノード毎の原文の範囲
	 * @param FirstChars ノード毎に継承済の最初のトークンの字
	 * @param HasReadingCalls ジェネリック呼出の読違が在るか
	 * @param Readings 入力側で確定した読取結果と此の投影だけで使う所属の格納先
	 * @throws std::bad_alloc 境界・括弧の内側の控えのメモリーを確保出来ない場合
	 * @throws std::length_error 境界・括弧の内側の控えの要素数が上限を超える場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	void SourceProjector::ProjectReadings(
		SyntaxModel &Syntax,
		const ReadingRules &Reading,
		const std::span<const Origin> Sources,
		const std::span<const uint16_t> FirstChars,
		const bool HasReadingCalls,
		std::vector<ReadingFact> &Readings
	) {
		// 祖先の所属と，括弧の内側の共有に使う作業列の準備
		// 同じ経路を候補毎に辿らず，未取得の部分だけを確定した参照先から継ぐ
		std::vector<NodeId> Path, ComparisonNodes;
		if(Reading.CanMisreadGenericCalls) ComparisonNodes.assign(Syntax.GetNodeCount(), NoNode);
		// 外す括弧の内側を共有し，深い括弧の列を比較の候補毎に辿らない
		const auto GetComparison = [&](const NodeId Node) -> NodeId {
			// 左辺を持たない回復中の式の返戻
			if(Node == NoNode) return NoNode;
			Path.clear();
			NodeId Inner = Node;
			while(ComparisonNodes[Inner] == NoNode && Syntax.Is(Inner, Role::GroupingParen) && Syntax.GetNamedChildCount(Inner) == 1) {
				Path.push_back(Inner);
				Inner = Syntax.GetNamedChild(Inner, 0);
			}
			if(ComparisonNodes[Inner] != NoNode) Inner = ComparisonNodes[Inner];
			for(const NodeId Wrapper : Path) ComparisonNodes[Wrapper] = Inner;
			// 括弧の内側の返戻
			return Inner;
		};
		// 祖先の所属を共有した呼出内の判定
		const auto IsInCall = [&](const NodeId Node) -> bool {
			// 呼出の所属の照会準備
			Path.clear();
			for(NodeId Id = Node; Id != NoNode && !Readings[Id].HasCallContext; Id = Syntax.GetParentOf(Id)) {
				Path.push_back(Id);
				if(
					const NodeId Parent = Syntax.GetParentOf(Id);
					Parent == NoNode || Readings[Parent].IsCall || Syntax.GetChild(Parent, 0) != Id
				) break;
			}
			for(size_t Idx = Path.size(); Idx--;) {
				const NodeId Id = Path[Idx], Parent = Syntax.GetParentOf(Id);
				ReadingFact &Fact = Readings[Id];
				Fact.IsInCallArguments =
				Parent != NoNode && (Readings[Parent].IsCall || Syntax.GetChild(Parent, 0) == Id && Readings[Parent].IsInCallArguments);
				Fact.HasCallContext = true;
			}
			// 確定した所属の返戻
			return Readings[Node].IsInCallArguments;
		};
		const auto SpaceBefore = [&](const NodeId Parent, const NodeId CurNode, const NodeId Next) -> std::optional<bool> {
			// 隣接するトークンの空白候補の取得
			const bool IsCurNamed = Syntax.IsNamed(CurNode), IsNextNamed = Syntax.IsNamed(Next);
			// 現在のトークンの役割の判定
			const auto IsCurTokenRole = [&](const Role Wanted) -> bool {
				return !Syntax.GetChildCount(CurNode) && Syntax.IsTokenRole(CurNode, Wanted);
			};
			const auto IsNextTokenRole = [&](const Role Wanted) -> bool {
				return !Syntax.GetChildCount(Next) && Syntax.IsTokenRole(Next, Wanted);
			};
			// 型引数の読違（投影が構文事実として記録した物）に対する原文空白へ依存しない出力
			const auto IsMisparsedGenericCall = [&Readings](const NodeId Node) -> bool {
				// ジェネリック呼出を比較と誤読した二項式かの返戻
				return Node != NoNode && Readings[Node].IsCall;
			};
			// 型引数と誤読した比較式の判定
			const auto IsMisparsedTemplate = [&Readings](const NodeId Node) -> bool {
				// 比較を型引数と誤読した山括弧かの返戻
				return Node != NoNode && Readings[Node].IsComparison;
			};
			const auto DoesEndWithMisparsedTemplate = [&](NodeId Right) -> bool {
				// 右端の実体化を，メンバーの参照と修飾名の中迄辿る
				while(Right != NoNode && !Syntax.Is(Right, Role::MisparsedTemplateHost)) {
					const uint32_t Count = Syntax.GetChildCount(Right);
					Right = Count ? Syntax.GetChild(Right, Count - 1) : NoNode;
				}
				// 右端が比較を型引数と誤読した実体化かの返戻
				return IsMisparsedTemplate(Right);
			};
			// ジェネリック呼出の型引数のトークンを密着させる事の返戻
			if(!IsCurNamed && IsCurTokenRole(Role::LessThanToken) || !IsNextNamed && IsNextTokenRole(Role::LessThanToken)) {
				if(const NodeId Owner = Syntax.GetParentOf(Parent); IsMisparsedGenericCall(Owner) || IsMisparsedGenericCall(Parent)) {
					// 誤読したジェネリック呼出（一覧の要素へ分けた開きを含む）の型引数を密着させる事の返戻
					return false;
				}
			} else if(
				(!IsCurNamed && IsCurTokenRole(Role::GreaterThanToken) || !IsNextNamed && IsNextTokenRole(Role::GreaterThanToken)) &&
				IsMisparsedGenericCall(Parent)
			// 誤読したジェネリック呼出の型引数を密着させる事の返戻
			) return false;
			// 誤解析で割れた比較演算子は元は１トークンの為に密着
			// 原文で離れて居た記号は別のトークンであり，誤読の閉じへ密着させると１つのトークン（`>=`, `>>` 等）へ繋がる為に離す
			// 正当な型引数の並び（関数ポインターの型の山括弧を含む）自身の閉じは，型引数の後の比較演算子ではない
			if(!IsNextNamed && Reading.MisparsedCmpLeadChars.find(static_cast<unsigned char>(FirstChars[Next])) != std::string_view::npos) {
				const bool IsSplit = CurNode < Sources.size() && Next < Sources.size() && Sources[CurNode].End == Sources[Next].Start;
				const bool IsMisreadEnd = DoesEndWithMisparsedTemplate(CurNode);
				// 原文で離れて居た記号を誤読の閉じから離す事の返戻
				if(!IsSplit && IsMisreadEnd) return true;
				if(
					IsSplit && (
						!Syntax.IsAny(Parent, {Role::AngleBracketHost, Role::AngleBracketList}) || IsMisparsedTemplate(Parent) ||
						!IsNextTokenRole(Role::GreaterThanToken)
					)
				) {
					// 正当な型引数の後だけ空白を許す事の返戻
					if(Syntax.Is(CurNode, Role::RecoverableTemplate)) return !IsMisparsedTemplate(CurNode);
					// 右端に包んだ誤読の型引数の後の割れた演算子を密着させる事の返戻
					if(IsMisreadEnd) return false;
				}
			}
			// 同じ誤解析の左側に在る本来の比較演算子の空白区切と，カンマの密着の返戻
			if(
				(
					Syntax.Is(Parent, Role::MisparsedTemplateHost) && Syntax.Is(Next, Role::AngleBracketList) ||
					Syntax.Is(Parent, Role::AngleBracketList)
				) && IsMisparsedTemplate(Parent) ||
				Syntax.Is(Parent, Role::CallExpr) && Syntax.Is(Next, Role::ArgSeq) && DoesEndWithMisparsedTemplate(CurNode)
			) return !IsNextTokenRole(Role::CommaToken);
			// 誤読の閉じの直後の記号は，比較の右辺を始める前置の演算子である（同じ字は別のトークンへ繋がる為に密着させない）
			if(
				(IsCurTokenRole(Role::UnaryPrefixToken) || IsCurTokenRole(Role::AmpersandToken) || IsCurTokenRole(Role::AsteriskToken)) &&
				IsMisparsedTemplate(Syntax.GetPrevSibling(CurNode)) && FirstChars[CurNode] != FirstChars[Next]
			// 前置の演算子を被演算子へ密着させる事の返戻
			) return false;
			// 境界を追加しない事の返戻
			return std::nullopt;
		};
		// 型引数の閉じへ読み替わる比較の右辺は，演算子と同じ行に保つ
		const auto KeepComparisonOperand = [&](const NodeId Compare) -> void {
			const NodeId Right = Syntax.GetFieldChild(Compare, ChildRole::Right);
			// 右辺を持たない回復中の式の終了
			if(Right == NoNode) return;
			const uint32_t Before = Syntax.GetNode(Right).Idx;
			std::pmr::vector<SemanticBoundary> &Boundaries = Syntax.Nodes[Compare].Facts.EditExtra().Boundaries.Edit();
			const std::pmr::vector<SemanticBoundary>::iterator At = std::lower_bound(
				Boundaries.begin(),
				Boundaries.end(),
				Before,
				[](const SemanticBoundary &Boundary, const uint32_t Index) -> bool {
					// 子の番号の大小の返戻
					return Boundary.Before < Index;
				}
			);
			if(At == Boundaries.end() || At->Before != Before) Boundaries.insert(At, {Before, BoundaryKind::NoBreak});
			else if(At->Kind == BoundaryKind::Glued || At->Kind == BoundaryKind::Spaced || At->Kind == BoundaryKind::RequiredSpace) {
				At->Kind = BoundaryKind::NoBreak;
			}
			// 終了
			return;
		};
		// 長い走査の前の中断の確認
		ParserAllocator::CheckInterruption();
		for(NodeId Parent = 0; Parent < Syntax.GetNodeCount(); ++Parent) {
			SyntaxNode &Entry = Syntax.Nodes[Parent];
			if(HasReadingCalls && Syntax.Is(Parent, Role::GroupingParen) && IsInCall(Parent)) {
				Entry.Facts.Add(ConstraintKind::CallArguments);
			}
			Entry.Facts.IsAngleAmbiguous =
			Entry.Facts.IsAngleAmbiguous || Readings[Parent].IsComparison && Syntax.Is(Parent, Role::AngleBracketList);
			if(
				Entry.Facts.IsAngleAmbiguous && SyntaxModel::HasChildMatching(
					Syntax,
					Parent,
					[&](const NodeId Child) -> bool {
						return Syntax.IsTokenRole(Child, Role::CommaToken);
					}
				)
			) Entry.Facts.Add(ConstraintKind::ValueSequence);
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Parent);
			bool HasOpeningComparison = false;
			if(Reading.CanMisreadGenericCalls) {
				// ネストした比較と，カンマで並ぶ比較の開きから閉じへの継続を１度の兄弟走査で確定する
				if(Syntax.Is(Parent, Role::BinaryOperation)) {
					const NodeId Operator = Syntax.GetFieldChild(Parent, ChildRole::Operator);
					const NodeId Left = GetComparison(Syntax.GetFieldChild(Parent, ChildRole::Left));
					if(
						Syntax.IsTokenRole(Operator, Role::GreaterThanToken) && Syntax.Is(Left, Role::BinaryOperation) &&
						Syntax.IsTokenRole(Syntax.GetFieldChild(Left, ChildRole::Operator), Role::LessThanToken)
					) KeepComparisonOperand(Parent);
				}
				if(!Children.empty()) {
					const NodeId First = GetComparison(Children.front());
					HasOpeningComparison = Syntax.Is(First, Role::BinaryOperation) &&
					Syntax.IsTokenRole(Syntax.GetFieldChild(First, ChildRole::Operator), Role::LessThanToken);
				}
			}
			for(uint32_t Idx = 1; Idx < Children.size(); ++Idx) {
				if(Reading.CanMisreadGenericCalls) {
					const NodeId Child = Children[Idx];
					const NodeId Comparison = GetComparison(Child);
					if(Syntax.Is(Comparison, Role::BinaryOperation)) {
						const NodeId Sign = Syntax.GetFieldChild(Comparison, ChildRole::Operator);
						if(Syntax.IsTokenRole(Sign, Role::LessThanToken)) HasOpeningComparison = true;
						else if(HasOpeningComparison && Syntax.IsTokenRole(Sign, Role::GreaterThanToken)) KeepComparisonOperand(Comparison);
					} else if(!Syntax.IsNamed(Child) && !Syntax.IsTokenRole(Child, Role::CommaToken)) HasOpeningComparison = false;
				}
				if(
					const SemanticBoundary *const Existing = Entry.Facts.GetBoundaryBefore(Idx);
					Existing && Existing->Kind != BoundaryKind::Glued && Existing->Kind != BoundaryKind::Spaced
				) continue;
				const std::optional<bool> Space = SpaceBefore(Parent, Children[Idx - 1], Children[Idx]);
				if(!Space) continue;
				std::pmr::vector<SemanticBoundary> &Boundaries = Entry.Facts.EditExtra().Boundaries.Edit();
				const std::pmr::vector<SemanticBoundary>::iterator At = std::lower_bound(
					Boundaries.begin(),
					Boundaries.end(),
					Idx,
					[](const SemanticBoundary &Boundary, const uint32_t Before) -> bool {
						return Boundary.Before < Before;
					}
				);
				const BoundaryKind Kind = *Space ? BoundaryKind::RequiredSpace : BoundaryKind::NoInlineSpace;
				if(At != Boundaries.end() && At->Before == Idx) At->Kind = Kind;
				else Boundaries.insert(At, {Idx, Kind});
			}
		}
		// 終了
		return;
	}

	/**
	 * 型引数の中の比較・シフトの括弧の保持条件の記録関数
	 * 比較の並びとも読める型引数は何方の読みかを確定出来ない為，其の中の括弧も保持する（整形仕様 6.4.1）
	 * ノード数 N と子の総数 C に対し O(N + C)
	 * @param Syntax 投影した構文モデル
	 * @param Readings 入力側で確定した読取結果
	 * @throws std::bad_alloc 走査の順と事実の表のメモリーを確保出来ない場合
	 * @throws std::length_error 走査の順又は事実の表の要素数が上限を超える場合
	 */
	void SourceProjector::RecordAngleParens(SyntaxModel &Syntax, const std::vector<ReadingFact> &Readings) {
		// 山括弧の並びを持たない文法の終了
		if(!Syntax.GetRules().HasAngleListSyntax) return;
		std::vector<bool> HasConflict(Syntax.GetNodeCount()), IsInAngles(Syntax.GetNodeCount());
		// 構文順の走査列の準備
		// 投影中に加えた親も含め，番号でなく木の接続から親が先の順を作る
		std::vector<NodeId> Order{Syntax.GetRoot()};
		for(size_t Idx = 0; Idx < Order.size(); ++Idx) {
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Order[Idx]);
			Order.insert(Order.end(), Children.begin(), Children.end());
		}
		// 部分木の語と境界の後行集計
		// 同じ部分木のトークンを繰り返し読まず，子から親へ１度だけ集計する
		for(size_t Idx = Order.size(); Idx--;) {
			const NodeId Id = Order[Idx];
			if(Syntax.IsTokenRole(Id, Role::AngleConflictToken)) HasConflict[Id] = true;
			// 比較とも読める型引数の演算子は，実際の区切迄，左右の何方の被演算子からも外へ現れる
			const SyntaxFacts &Facts = Syntax.GetNode(Id).Facts;
			if(Facts.IsAngleAmbiguous) {
				const SyntaxRules &Rules = Syntax.GetRules();
				int Prec = Rules.OperatorPrec.at(Rules.Operators.Less);
				for(const NodeId Arg : Syntax.GetChildrenOf(Id)) {
					if(Syntax.Is(Arg, Role::ConditionalExpr)) Prec = std::min(Prec, Rules.ConditionalPrec);
					else if(Syntax.Is(Arg, Role::BinaryOperation)) {
						const NodeId Operator = Syntax.GetFieldChild(Arg, ChildRole::Operator);
						const std::unordered_map<std::string_view, int>::const_iterator Found = Rules.OperatorPrec.find(Syntax.GetLexemeOf(Operator));
						Prec = Found == Rules.OperatorPrec.end() ? 0 : std::min(Prec, Found->second);
					}
				}
				int8_t &Exposed = Syntax.Nodes[Id].Facts.EditExtra().ExposedPrec;
				Exposed = std::min(Exposed, static_cast<int8_t>(Prec));
			}
			if(const int8_t Prec = Facts.GetExtra().ExposedPrec; Prec < RareSyntaxFacts::AtomPrec) {
				const NodeId Parent = Syntax.GetParentOf(Id);
				if(
					Parent != NoNode && (
						Syntax.Is(Parent, Role::GroupingParen) && Syntax.GetNamedChildCount(Parent) == 1 || !Syntax.Is(Id, Role::GroupingParen) && (
							Syntax.Is(Parent, Role::BinaryOperation) || Syntax.Is(Parent, Role::FieldExpr) ||
							Syntax.Is(Parent, Role::MisparsedTemplateHost) || Syntax.Is(Parent, Role::QualifiedIdentifier) ||
							Syntax.Is(Parent, Role::CallExpr) && Syntax.HasField(Id, ChildRole::Function) ||
							(Syntax.Is(Parent, Role::SubscriptExprNode) || Syntax.Is(Parent, Role::UpdateExpr)) && Syntax.GetChild(Parent, 0) == Id ||
							Syntax.Is(Parent, Role::PrefixUnary)
						)
					)
				) {
					int8_t &Exposed = Syntax.Nodes[Parent].Facts.EditExtra().ExposedPrec;
					Exposed = std::min(Exposed, Prec);
				}
			}
			// 型変換の型を囲む山括弧は，外側の型引数を閉じる演算子に為らない
			if(Syntax.Is(Id, Role::AngleBracketList) && Syntax.IsWord(Syntax.GetPrevSibling(Id), Word::Cast)) continue;
			if(const NodeId Parent = Syntax.GetParentOf(Id); Parent != NoNode && HasConflict[Id]) HasConflict[Parent] = true;
		}
		for(const NodeId Id : Order) {
			const NodeId Parent = Syntax.GetParentOf(Id);
			if(Parent == NoNode) continue;
			const NodeId Head = Syntax.GetChild(Parent, 0);
			// 重なるラッパーは最外の文脈を共有し，実引数・添字・本体等の区切では探索範囲を閉じる
			IsInAngles[Id] = Syntax.Is(Parent, Role::AngleBracketList) || IsInAngles[Parent] &&
			(Syntax.Is(Parent, Role::GroupingParen) || Syntax.IsNamed(Head) || !Syntax.IsTokenRole(Head, Role::OpeningBracketLead));
			Syntax.Nodes[Id].Facts.NeedsAngleParens =
			Syntax.Is(Id, Role::GroupingParen) && (IsInAngles[Id] && HasConflict[Id] || !Readings.empty() && Readings[Id].IsLeadArgParen);
		}
		// 終了
		return;
	}

	/**
	 * 構文事実の記録関数（整形仕様 4.2，5.2）
	 * 比較と型引数・ジェネリック呼出の誤読の判定をノードへ記録する
	 * 原文の隣接が読みを決める境界と，数値の分類・リテラルの確定した真偽も記録する
	 * ノード数 V，保持するテキスト長 B，数値の部分木の総ノード数 T と意味判定・間隙取得・位置の逆変換の費用 Q に対し O(V log(V + 1) + B + T + Q)
	 * @param Profile 入力で確定した文法
	 * @param SrcTree コメントを分離した解析結果
	 * @param Input 準備・修復と保護の記録を持つ入力
	 * @param Syntax 構文事実を記録するノード表
	 * @param Separated 投影の間だけ持つコメントの分離の結果
	 * @param Sources 投影したノード毎の原文の出所
	 * @param Symbols 投影時に取得したノード毎の記号
	 * @param RecordedNodes 投影の記録順のパーサーノード
	 * @param ExtraNodes 記録と異なる投影ノード
	 * @param BrokenMissingParents 許容対象外の補完トークンを直接持つパーサーノード
	 * @param BrokenSubtrees 許容対象外の破損を含むパーサーノード
	 * @param IsSeparatedBefore 投影したノード毎の，コメントが空白無で接する境界（融合する境界と，マクロの本体の括弧の内側）の後の最初のトークンか
	 * @param Gaps 分割済の本文と間隙の切出の作業領域
	 * @throws FormatLimitExceeded 意味判定・事実取得が前提を満たさない場合
	 * @throws std::bad_alloc 事実・所有範囲又は保持するテキストのメモリーを確保出来ない場合
	 * @throws std::length_error 事実・所有範囲又は保持するテキストの上限を超える場合
	 * @throws std::out_of_range 事実を照合するノードが構文表に無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	void SourceProjector::RecordFacts(
		const GrammarProfile &Profile,
		const ::ParsedTree &SrcTree,
		const ParseInput &Input,
		SyntaxModel &Syntax,
		const CommentSeparation &Separated,
		const std::vector<Origin> &Sources,
		const std::span<const TSSymbol> Symbols,
		const ParsedNodes RecordedNodes,
		const std::span<const TSNode> ExtraNodes,
		const std::unordered_set<const void *> &BrokenMissingParents,
		const std::unordered_set<const void *> &BrokenSubtrees,
		const std::vector<bool> &IsSeparatedBefore,
		GapExclusions &Gaps
	) {
		// 読違判定と読取規則の取得
		const std::unordered_map<const void *, uint8_t> TemplateMisreads = PrepareTemplateContexts(SrcTree);
		const SyntaxRules &Rules = SrcTree.GetRules();
		const ReadingRules &Reading = SrcTree.GetReading();
		const std::string_view InputText = Input.GetSrcText(); // 準備と修復の前の正規化した入力（エラー領域の間隙の原文のバイト）
		const bool HasInterpolation =
		Profile.FindKindWithRole(Role::StrInterpolation) != nullptr || Profile.FindKindWithRole(Role::InterpolatedLiteral) != nullptr;
		// 生成トークンの括弧の意味の取得
		// 括弧の意味は生成形式の固定トークンの定義から１度だけ取得する
		const auto GetDelimiterDef = [&](const FormPartRole Part) -> const KindDef * {
			const std::string Token = SyntaxGeneration::GetGeneratedFixed(Syntax, FormOperation::GeneratedLexemes, Part);
			const std::unordered_map<std::string_view, FormPart>::const_iterator Found = Rules.TokenDefs.find(Token);
			if(Found == Rules.TokenDefs.end()) {
				throw FormatLimitExceeded("an interpolation delimiter has no grammar token", FailureReason::FormatterDefect);
			}
			// 文法が所有する固定トークンの定義の返戻
			return Found->second.Def;
		};
		const KindDef *const BraceOpen = HasInterpolation ? GetDelimiterDef(FormPartRole::BlockOpen) : nullptr;
		const KindDef *const BraceClose = HasInterpolation ? GetDelimiterDef(FormPartRole::BlockClose) : nullptr;
		const KindDef *const ParenOpen = HasInterpolation ? GetDelimiterDef(FormPartRole::CallOpen) : nullptr;
		const KindDef *const ParenClose = HasInterpolation ? GetDelimiterDef(FormPartRole::CallClose) : nullptr;
		const bool NeedsReadings =
		Reading.CanMisreadTemplateArgs || Reading.CanMisreadGenericCalls || !Reading.MisparsedCmpLeadChars.empty();
		std::vector<ReadingFact> Readings(NeedsReadings ? Syntax.GetNodeCount() : 0);
		bool HasReadingSpaces = !Reading.MisparsedCmpLeadChars.empty(), HasReadingCalls = false; // 正当な型引数の後の比較演算子にも空白を要する
		const std::vector<std::pair<uint32_t, uint32_t>> &CommentRanges = Gaps.CommentRanges;
		// パーサーだけに見せた区切とアンカーへ紐付けたコメントは，原文からコピーする保持境界のトークンではない
		const std::vector<uint32_t> &Inserted = Gaps.Inserted;
		// 生成した間隙だけで成る境界は，本文長に比例する共有表から定数時間で読む
		std::vector<uint32_t> InsertedCounts;
		if(!Inserted.empty()) {
			InsertedCounts.resize(SrcTree.size() + 1);
			for(const uint32_t Pos : Inserted) if(Pos < SrcTree.size()) InsertedCounts[Pos + 1] = 1;
			for(size_t Pos = 1; Pos < InsertedCounts.size(); ++Pos) InsertedCounts[Pos] += InsertedCounts[Pos - 1];
		}
		// 補った範囲と分離したコメントを除く原文の間隙の取得
		const auto OriginalGap =
		[&SrcTree, &Separated, &Inserted](const uint32_t From, const uint32_t To, const bool ShouldExcludeInserted = true) ->
		std::string {
			// 挿入トークンを残す境界の場合のコメントだけを分離したテキストの返戻
			if(!ShouldExcludeInserted) return Separated.BuildSeparatedText(SrcTree, From, To);
			// 補った位置を除く断片を繋いだテキストの返戻
			return JoinUninserted(
				Inserted,
				From,
				To,
				[&SrcTree, &Separated](const uint32_t Begin, const uint32_t End) -> std::string {
					// 分離したコメントを除いた断片の返戻
					return Separated.BuildSeparatedText(SrcTree, Begin, End);
				}
			);
		};
		// 準備が字を除いた位置の，エラー領域の間隙へ戻す原文の字の記録済の位置
		std::unordered_set<uint32_t> RestoredSplices;
		// 文・メンバーの間に在るコメントの後の空白迄に準備が除いた行継続は，コメントと共に１つの空白を成し，コメントを移した跡へ戻すとコードの後に孤立する為，後の間隙へ戻さない（整形仕様 5.4）
		// エラー領域の中と，文の途中でエラー領域に接する境界の行継続は，保護する原文の一部とする
		if(!Rules.Notation.LineSplices.empty()) for(const CommentSeparation::Range &Range : Separated.Separations) {
			const size_t Edge = std::min(SrcTree.find_first_not_of(" \t", Range.End), SrcTree.size());
			for(uint32_t Pos = Range.End; Pos <= Edge; ++Pos) {
				const uint32_t Before = SrcTree.OffsetInInput(Pos, true), To = SrcTree.OffsetInInput(Pos);
				if(Before >= To || To > InputText.size()) continue;
				size_t At = Before;
				for(bool IsSplit = false; At < To;) {
					At = FindLineSpliceBreak(InputText, At, Rules.Notation.LineSplices, Rules.Notation.CanSpliceAfterSpaces, IsSplit);
					if(At < To) At += 1 + static_cast<size_t>(InputText.substr(At, 2) == "\r\n");
				}
				if(At < To) continue;
				TSNode Host = ts_node_descendant_for_byte_range(SrcTree.GetRoot(), Range.Begin, Range.End);
				if(SrcTree.Is(Host, Role::Comment)) Host = SrcTree.GetParentOf(Host);
				if(!SrcTree.IsError(Host) && SrcTree.Is(Host, Role::DocHostSeq)) RestoredSplices.insert(Pos);
			}
		}
		// 処理系も空白と読む垂直タブ・改ページか（処理系が拒む物は読めない字として保つ，整形仕様 5.4）
		const auto IsBlankControl = [&Reading](const char Char) -> bool {
			// 処理系が受理する字かの返戻
			return Char == '\v' && !Reading.CanAcceptVerticalTabSpace || Char == '\f' && !Reading.CanAcceptFormFeedSpace;
		};
		// エラー領域の間隙の原文のバイト（解析の準備が除いた字と置き換えた字を，分離したコメントを除いた断片毎に其の位置へ戻す，整形仕様 5.4）
		// 間隙の長さ L，位置の逆変換と退避したコメントの照会の費用 Q と置き換えた字の原文の長さの和 C に対し O(L Q + C)
		// @param From 間隙の始まり
		// @param To 間隙の終わり
		// @param IsInError エラーのノードの内側の間隙か
		// @return 分離したコメントと補った範囲を除き，準備が除いた字と置き換えた字を戻した間隙
		const auto ErrorGap =
		[&SrcTree, &Separated, &Inserted, InputText, &RestoredSplices](const uint32_t From, const uint32_t To, const bool IsInError) ->
		std::string {
			// 補った位置を除く断片毎に準備の編集を戻して繋いだ間隙の返戻
			return JoinUninserted(
				Inserted,
				From,
				To,
				[&SrcTree, &Separated, InputText, IsInError, &RestoredSplices](const uint32_t Begin, const uint32_t End) -> std::string {
					// 分離したコメントを除き準備の編集を戻した断片の返戻
					return Separated.BuildInputText(SrcTree, InputText, Begin, End, IsInError, RestoredSplices);
				}
			);
		};
		// エラー領域の葉の原文のバイト（準備が記録した置換の範囲で置き換えた字を戻し，直後で準備が除いた行継続は後の間隙へ残す，整形仕様 5.4）
		// 位置の逆変換の費用 Q と葉の長さ L に対し O(Q + L)
		// @param Start 葉の始まり
		// @param End 葉の終わり
		// @param Lexeme 原文のバイトへ置き換える葉のテキスト
		const auto RestoreErrorLexeme = [&SrcTree, InputText](const uint32_t Start, const uint32_t End, NodeText &Lexeme) -> void {
			// 空の葉の終了
			if(End <= Start) return;
			// 準備と修復が記録した葉の原文の範囲（置き換えた字は原文の範囲の全て，補った字は幅０，直後で除いた字は含めない）
			if(
				const uint32_t From = SrcTree.OffsetInInput(Start), To = SrcTree.OffsetInInput(End, true);
				From <= To && To <= InputText.size()
			) Lexeme = InputText.substr(From, To - From);
			// 終了
			return;
		};
		const bool HasSynthetic = !SrcTree.GetSyntheticGroups().empty();
		// エラー領域の中で始まる，読めなかったプリプロセッサーディレクティブの論理行の入力の範囲（原文順）
		std::vector<std::pair<uint32_t, uint32_t>> DirectiveLines;
		if(SrcTree.HasError(SrcTree.GetRoot()) || !Input.ProtectedRanges.empty()) {
			size_t Line = 0;
			for(NodeId Id = 0; Id < Sources.size() && Line < Input.DirectiveLines.size(); ++Id) {
				if(!Syntax.Is(Id, Role::Error)) continue;
				const uint32_t Start = SrcTree.OffsetInInput(Sources[Id].Start), End = SrcTree.OffsetInInput(Sources[Id].End, true);
				while(Line < Input.DirectiveLines.size() && Input.DirectiveLines[Line].first < Start) ++Line;
				// プリプロセッサーディレクティブで始まるエラー領域の記録
				if(
					Line < Input.DirectiveLines.size() && Input.DirectiveLines[Line].first == Start &&
					IsPreprocDirectiveAt(SrcTree, Sources[Id].Start)
				) Syntax.Nodes[Id].Facts.Add(ConstraintKind::DirectiveZone);
				for(; Line < Input.DirectiveLines.size() && Input.DirectiveLines[Line].first < End; ++Line) {
					DirectiveLines.push_back(Input.DirectiveLines[Line]);
				}
			}
		}
		// 行の中の位置が読みを決める綴りを換えた範囲の，始まりと終わり
		std::unordered_set<uint32_t> LineBoundStarts, LineBoundEnds;
		for(const LexemeRestoration &Restoration : SrcTree.GetLexemeRestorations()) if(Restoration.IsLineBound) {
			LineBoundStarts.insert(Restoration.Start);
			LineBoundEnds.insert(Restoration.End);
		}
		// 読めなかったディレクティブの行の，先頭より後の位置か（ディレクティブの残りのトークンは領域と共に原文の間隙を保つ）
		// 行の数 P と入力の位置へ戻す費用 Q に対し O(log(P + 1) + Q)
		// @param Pos 解析用の本文の位置
		// @return 直前に始まるディレクティブの行の中なら `true`
		const auto IsDirectiveTail = [&SrcTree, &DirectiveLines](const uint32_t Pos) -> bool {
			// 直前に始まるディレクティブの照会
			const uint32_t At = SrcTree.OffsetInInput(Pos);
			const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After =
			std::ranges::lower_bound(DirectiveLines, At, {}, &std::pair<uint32_t, uint32_t>::first);
			// 直前に始まるディレクティブの行の中かの返戻
			return After != DirectiveLines.begin() && At < std::prev(After)->second;
		};
		// 読めなかったディレクティブの行を始める葉と終える葉の記録（ディレクティブの境界は必須改行，トークン間空白仕様 3.4）
		if(!DirectiveLines.empty()) {
			NodeId Last = NoNode; // ディレクティブの行の中で終わった直前の葉
			size_t Line = 0; // 直前の葉の終わりより前に始まった行の数
			for(NodeId Id = 0; Id < Sources.size(); ++Id) {
				if(!Syntax.Nodes[Id].Children.empty() || Sources[Id].Start >= Sources[Id].End) continue;
				SyntaxFacts &Facts = Syntax.Nodes[Id].Facts;
				const uint32_t Start = SrcTree.OffsetInInput(Sources[Id].Start), End = SrcTree.OffsetInInput(Sources[Id].End, true);
				if(Last != NoNode) Syntax.Nodes[Last].Facts.DoesEndDirectiveLine = DirectiveLines[Line - 1].second <= Start;
				for(; Line < DirectiveLines.size() && DirectiveLines[Line].first < End; ++Line) {
					Facts.DoesStartDirectiveLine = Facts.DoesStartDirectiveLine || DirectiveLines[Line].first == Start;
				}
				Last = Line && End <= DirectiveLines[Line - 1].second ? Id : NoNode;
			}
			if(Last != NoNode) Syntax.Nodes[Last].Facts.DoesEndDirectiveLine = true;
		}
		// エラーを含む祖先の集計
		// 投影後に残るエラーを祖先へ伝える
		const KindDef &NameDef = Profile.GetKindOf(Profile.FindSymbolWithRole(Role::Identifier));
		const bool HasBroken = !BrokenSubtrees.empty() || !BrokenMissingParents.empty();
		std::vector<bool> HasError(HasBroken ? Sources.size() : 0);
		if(HasBroken) for(NodeId Id = static_cast<NodeId>(Sources.size()); Id--;) {
			const TSNode Src = SrcNode(Sources[Id], RecordedNodes, ExtraNodes);
			// 隠れたトークンはエラーを持たない
			if(Sources[Id].NodeIdx == NoNode) continue;
			// 逐語保持と破損を区別し，破損の収集と同じ祖先経路で求めた分類だけを使う
			const bool IsOwn =
			BrokenSubtrees.contains(Src.id) && (SrcTree.Is(Src, Role::Error) || Syntax.Nodes[Id].Facts.Has(ConstraintKind::Verbatim)) ||
			BrokenMissingParents.contains(Src.id);
			HasError[Id] = HasError[Id] || IsOwn;
			if(HasError[Id] && Syntax.Nodes[Id].Parent != NoNode) HasError[Syntax.Nodes[Id].Parent] = true;
		}
		// 破損の無い投影では，零だけのノード数分の表を作らない
		const auto HasErrorAt = [&HasError](const NodeId Id) -> bool {
			// 同じ投影の破損の有無の返戻
			return !HasError.empty() && HasError[Id];
		};
		// エラー領域・マクロ・引用文字列・名前・破損宣言の所属は，確定した親の状態から同じ前進走査で継承
		struct Context {
			bool IsInErrorZone: 1; // エラー又は保持するディレクティブの内側か
			bool IsInError: 1; // パーサーのエラーの内側か
			bool IsInErrorNode: 1; // パーサーのエラー又は許容対象外の補完トークンを直接持つノードの内側か
			bool IsInMacroTokens: 1; // マクロのトークン列の内側か
			bool IsInQuotedText: 1; // 逐語の引用文字列の内側か
			bool HasObservedText: 1; // 観測される式のテキストの内側か
			bool DoesRequireInlineCode: 1; // 囲む引用の記法が補間の改行を許さないか
			bool IsInFunction: 1; // 関数の有効範囲の内側か
			bool IsInInterpolation: 1; // 補間のコード又は其の内部の引用か
			bool IsUnbrokenNamePart: 1; // 同じ行に保つ名前の並びの部品か
			bool IsInBrokenDecl: 1; // 境界を保持する破損宣言の内側か
			bool IsInClosedSyntax: 1; // 外側のエラーの行境界を持ち込まない完結した括弧内か
			bool HasOuterRegion: 1; // 括弧の外に，境界の確定しないエラー領域を含む宣言か
			bool IsAfterHeadLine: 1; // 項目とも宣言の一部とも読める，先頭の名前だけの行の直後の子か
			bool IsInLoopCond: 1; // 制御フローが値を照会する反復条件のラッパーの内側か
			bool IsInImportCond: 1; // CSS の取込の条件の内側（関数の引数を除く）か
			::ParsedTree::SpacedInfixReach InfixReach; // 中置の字の規則と評価が及ぶ位置の事実
			bool IsInAmbiguousDeclarator = false; // 型の束縛を確定出来ない宣言子の内側か
			bool HasAmbiguousParams = false; // 直接の初期化の実引数とも読める仮引数の並びの内側か
			bool IsInParenOperation = false; // 括弧の中身又は一覧の要素を成す二項式の連なりの内側か
			bool IsAccessTooLong = false; // 可視性の定義の最大長を超えるか
			bool IsWordTooLong = false; // 文法の語の最大長を超えるか
			bool HasWordStorage = false; // 語の連結用の領域を確保済か
			bool HasAccessStorage = false; // 可視性の連結用の領域を確保済か
			uint8_t ErrorBoundaryEdges = 0; // 頭尾の境界を走査済の方向（終端を欠き得る構文の後として越えたなら４を加え，走査毎の値の８倍で，外へ出た条件分岐を表す）
			uint8_t ErrorOperatorEdges = 0; // エラー領域に接する演算子を外側の端に持つ方向（後にエラーが続く演算子を頭に持てば１，前にエラーが在る演算子を尾に持てば２）
			char *WordData = nullptr; // 親へ渡す語のテキスト
			char *AccessData = nullptr; // 可視性の読取に使うテキスト
			uint32_t WordLength = 0; // 文法の最大語長以内の語の長さ
			uint32_t AccessLength = 0; // 文法の可視性の最大長以内の長さ
		};
		std::pmr::monotonic_buffer_resource SummaryMemory;
		std::vector<Context> Contexts(Sources.size());
		// 葉と単一の子のテキストは共有し，連結する要約だけを同じ投影の領域へコピーする
		// 初回にコピーする既存の長さ P と追加長 L に対し O(P + L)
		// @param Text 追加する子のテキスト
		// @param Limit 連結後も超えない最大長
		// @param NeedsSpace 語の間に空白を挟むか
		// @param Target 連結する要約
		// @param HasStorage 此の要約の連結領域を確保済か
		// @throws std::bad_alloc 連結領域を確保出来ない場合
		const auto AppendSummary = [&SummaryMemory](
			const std::span<const char> Text,
			const size_t Limit,
			const bool NeedsSpace,
			std::span<char> &Target,
			bool &HasStorage
		) -> void {
			// 空の追加の終了
			if(Text.empty()) return;
			char *Buffer = Target.data();
			if(!HasStorage) {
				Buffer = static_cast<char *>(SummaryMemory.allocate(Limit, alignof(char)));
				std::copy(Target.begin(), Target.end(), Buffer);
				HasStorage = true;
			}
			size_t Length = Target.size();
			if(NeedsSpace) Buffer[Length++] = ' ';
			std::copy(Text.begin(), Text.end(), Buffer + Length);
			Target = {Buffer, Length + Text.size()};
			// 終了
			return;
		};
		size_t AccessLimit = 0;
		for(const std::string_view Access : Rules.AccessOrder) AccessLimit = std::max(AccessLimit, Access.size());
		// 拡張子・要素の型で目標が定まらない古典スクリプトの関数の外の待機式（古典スクリプトの文法では `await` の名前の呼出・除算等と読む，整形仕様 3.1）
		const bool HasSplitAwaits =
		!Reading.ScriptAwaitStandIn.empty() && SrcTree.DecidedGoal.value_or(Reading.SrcGoal) == Lang::SrcGoal::Undetermined;
		// 同じ束縛の区間で真偽値名を共有し，遮蔽出来ない言語では固定値を使う
		const bool HasBoolBindings = SrcTree.GetBoolNameSource() != ::ParsedTree::BoolNameSource::Literal;
		std::optional<uint32_t> BoolUse;
		uint32_t BoolLimit = 0;
		bool HasFalseName = true, HasTrueName = true, HasTokenSpacing = false, HasErrorNodes = false;
		// 最外のマクロ使用位置の収集
		// 所属の走査で最外のマクロ使用位置も原文順に集める
		std::vector<std::pair<uint32_t, int8_t>> MacroParenPrecs; // 丸括弧の開きの位置毎の，中でマクロの展開が現す演算子の最も弱い優先順位（位置順）
		std::vector<uint32_t> DeclaratorMacroUses;
		size_t MacroRestorationIdx = 0;
		uint32_t MacroReadEnd = 0;
		for(NodeId Id = 0; Id < Sources.size(); ++Id) {
			// 真偽値名の照会も原文順で行い，各ノードの種別を所属判定の前に確定
			SyntaxNode &Node = Syntax.Nodes[Id];
			if(Node.Children.empty()) {
				// 保護本文（原文の範囲を，其の終わりの前で準備が除いた字迄含めて本文とする逐語の葉）の終わりは，其の字を本文に持つ為，後の間隙で２度戻さない（整形仕様 5.4）
				if(Node.Facts.Has(ConstraintKind::Verbatim)) {
					const uint32_t Before = SrcTree.OffsetInInput(Sources[Id].End, true), To = SrcTree.OffsetInInput(Sources[Id].End);
					if(Before < To && To <= InputText.size()) {
						if(
							const uint32_t From = SrcTree.OffsetInInput(Sources[Id].Start);
							From <= Before && std::string_view(Node.Lexeme) == InputText.substr(From, To - From)
						) RestoredSplices.insert(Sources[Id].End);
					}
				}
				// 記号の名前と同じ綴りの葉への，記号毎に１度求めた語の意味とトークンの役割の流用
				if(const SymbolTextFact *const Known = Id < Symbols.size() ? Profile.GetSymbolTextFact(Symbols[Id], Node.Lexeme) : nullptr) {
					Node.Facts.Meanings = Known->Meanings;
					Node.Facts.TokenDef = Known->TokenDef;
				} else {
					Node.Facts.Meanings = Profile.ReadWordMeanings(Node.Lexeme);
					// リテラルの本文は，綴りが括弧等と同じでもトークンの役割を持たない（補間の間の本文 `(` を括弧と数えない）
					if(!Syntax.Is(Id, Role::LiteralContent)) Node.Facts.TokenDef = Profile.ReadTokenDef(Node.Lexeme);
					// パーサーが原文の綴りを読んだ名前の無い葉の意味は記号の名前が定め，同じ綴りの別のトークン（Ruby の `%w.a.` の閉じの `.`）の意味を読まない
					if(
						Node.Facts.TokenDef && !Node.Facts.GetExtra().DelimiterDef && !Node.Kind.IsNamed() && Sources[Id].NodeIdx != NoNode &&
						!SrcTree.GetRestorationAt(Sources[Id].Start, Sources[Id].End, true)
					) Node.Facts.EditExtra().DelimiterDef = Profile.ReadTokenDef(Profile.GetSymbolName(Symbols[Id]));
				}
			}
			if(HasBoolBindings && (!BoolUse || Sources[Id].Start < *BoolUse || Sources[Id].Start >= BoolLimit)) {
				BoolUse = Sources[Id].Start;
				HasFalseName = SrcTree.HasBoolNameAt(Syntax.GetRules().GetSpelling(Word::False), *BoolUse);
				HasTrueName = SrcTree.HasBoolNameAt(Syntax.GetRules().GetSpelling(Word::True), *BoolUse);
				BoolLimit = SrcTree.GetBoolNameLimit(*BoolUse);
			}
			Node.Facts.HasFalseName = HasFalseName;
			Node.Facts.HasTrueName = HasTrueName;
			if(
				Node.Children.empty() && Syntax.Is(Id, Role::ExprStmtLiteral) &&
				(Syntax.IsWord(Id, Word::True) && !Node.Facts.HasTrueName || Syntax.IsWord(Id, Word::False) && !Node.Facts.HasFalseName)
			) Node.Kind = {&NameDef};
			if(
				Profile.GetReading().CanReadContextualTypes && Sources[Id].NodeIdx != NoNode &&
				Profile.GetProjectionChecks(SrcTree.GetSymbol(SrcNode(Sources[Id], RecordedNodes, ExtraNodes))).CanReadContextualType
			) {
				const TSNode Raw = SrcNode(Sources[Id], RecordedNodes, ExtraNodes), Owner = SrcTree.GetParentOf(Raw);
				const ::ParsedTree::NameBinding *const Binding = SrcTree.GetNameBinding(SrcTree.GetView(Raw), Sources[Id].Start);
				bool IsDeconstruction = false;
				for(const ParsedChild &Entry : SrcTree.GetChildrenOf(Owner)) {
					if(!Entry.IsNamed) continue;
					const TSNode Name = SrcTree.GetFieldChild(Entry.Node, ChildRole::Name);
					IsDeconstruction |= SrcTree.Is(Entry.Node, Role::TuplePattern) || SrcTree.Is(Name, Role::TuplePattern);
				}
				// 型の名前を推論の指定や分解の指定へ読み替えない
				if(
					!IsDeconstruction &&
					(!SrcTree.Is(Owner, Role::VarDecl) && !SrcTree.Is(Owner, Role::ForeachStmt) || Binding && Binding->IsKnown && Binding->IsType)
				) Node.Kind = {&NameDef};
			}
			const NodeId Parent = Node.Parent;
			const RoleSet &Roles = Node.Kind.Def->Roles;
			// 読替後のノードの固定の役割の照会
			const auto Has = [&Roles](const Role Wanted) -> bool {
				// 真偽値名の読替後の役割の返戻
				return Roles.test(static_cast<size_t>(Wanted));
			};
			if((Has(Role::Interpolation) || Has(Role::TemplateInterpolation)) && Node.Children.size() > 1) {
				const NodeId Open = Node.Children.front();
				const bool IsParen = Syntax.Is(Open, Role::OpeningParenToken);
				Syntax.Nodes[Open].Facts.EditExtra().DelimiterDef = IsParen ? ParenOpen : BraceOpen;
				Syntax.Nodes[Node.Children.back()].Facts.EditExtra().DelimiterDef = IsParen ? ParenClose : BraceClose;
			}
			if(Has(Role::InterpolationOpenToken)) {
				Node.Facts.EditExtra().DelimiterDef = Has(Role::OpeningParenToken) ? ParenOpen : BraceOpen;
			} else if(Has(Role::InterpolationCloseToken)) Node.Facts.EditExtra().DelimiterDef = BraceClose;
			if(HasSplitAwaits) {
				Contexts[Id].IsInFunction = Parent != NoNode && (Contexts[Parent].IsInFunction || Syntax.Is(Parent, Role::FunctionScope));
			}
			Contexts[Id].IsInInterpolation = Has(Role::StrInterpolation) || Parent != NoNode && Contexts[Parent].IsInInterpolation;
			Node.Facts.DoesPreserveQuoteForm =
			Reading.ShouldKeepInterpolationQuotes && Has(Role::QuotedStr) && Parent != NoNode && Contexts[Parent].IsInInterpolation;
			// 中置の字の規則と評価が及ぶ位置を，解析済の木の定義から１度求め，親から継ぐ（トークン間空白仕様 3.3，整形仕様 6.2）
			if(Rules.IsWhitespaceSemantic) {
				::ParsedTree::SpacedInfixReach &Reach = Contexts[Id].InfixReach;
				if(Parent != NoNode) Reach = Contexts[Parent].InfixReach;
				if(Sources[Id].NodeIdx != NoNode) {
					Reach = SrcTree.GetSpacedInfixReach(SrcNode(Sources[Id], RecordedNodes, ExtraNodes), Reach);
					Node.Facts.DoesObserveValTokens = Reach.DoesObserveVal;
				}
				Node.Facts.IsInSpacedInfixScope = Reach.IsInScope;
			}
			HasErrorNodes = HasErrorNodes || Has(Role::Error);
			Contexts[Id].IsInError = Has(Role::Error) || Parent != NoNode && Contexts[Parent].IsInError;
			Contexts[Id].IsInErrorNode = Contexts[Id].IsInError ||
			!BrokenMissingParents.empty() && BrokenMissingParents.contains(SrcNode(Sources[Id], RecordedNodes, ExtraNodes).id) ||
			Parent != NoNode && Contexts[Parent].IsInErrorNode;
			// インデントで本体を区切る文法は，閉じないリテラルの保護を外側へ広げない為，行の残りをエラー領域とする（整形仕様 5.4 の表の２行目）
			Contexts[Id].IsInErrorZone = Contexts[Id].IsInErrorNode || Parent != NoNode && Contexts[Parent].IsInErrorZone ||
			!DirectiveLines.empty() && IsDirectiveTail(Sources[Id].Start) ||
			Reading.HasIndentBlocks && Input.IsInUnclosedLine(Sources[Id].Start);
			Contexts[Id].IsInClosedSyntax =
			Parent != NoNode && Contexts[Parent].IsInClosedSyntax || !HasErrorAt(Id) && Node.Children.size() > 1 && (
				Has(Role::AngleBracketList) ||
				Syntax.Is(Node.Children.front(), Role::OpeningBracketLead) && Syntax.Is(Node.Children.back(), Role::ClosingBracketLead) &&
				MatchingBracketChar(Syntax.GetFirstChar(Node.Children.front())) == Syntax.GetFirstChar(Node.Children.back())
			);
			if(Node.Facts.TokenSpacing == TokenSpacingMode::None && Parent != NoNode) {
				Node.Facts.TokenSpacing = Syntax.Nodes[Parent].Facts.TokenSpacing;
			}
			Contexts[Id].IsInMacroTokens = Node.Facts.TokenSpacing != TokenSpacingMode::None;
			HasTokenSpacing = HasTokenSpacing || Contexts[Id].IsInMacroTokens;
			// 親が XML として読む文字列は，何方の読みでも同じ値を保つ様に，文字参照が引用符の読みを変える物の引用符を変えない（整形仕様 2.1, 5.6, 6.2）
			// 別の処理系が先に綴りの儘読むサーバー側のタグは，引用符のエスケープを加除すると其の処理系の読みが変わる為，其れを含む文字列の引用符も変えない
			if((Input.HasSharedReferences || !Input.ServerTags.empty()) && Has(Role::NormalizedQuote)) {
				const std::string_view Literal = std::string_view(SrcTree).substr(Sources[Id].Start, Sources[Id].End - Sources[Id].Start);
				Node.Facts.DoesPreserveQuoteForm =
				Input.HasSharedReferences && MarkupReferences::CanChangeQuoteReading(Literal) || HasQuotedServerTag(Literal, Input.ServerTags);
			}
			// 条件以外の数値と，評価しない複合式の内部の値は生成しない
			Contexts[Id].IsInLoopCond = Parent != NoNode && Syntax.HasField(Id, ChildRole::Cond) &&
			Syntax.IsAny(Parent, {Role::CountedLoop, Role::ForClause, Role::PostCondLoop, Role::WhileLoop});
			if(Parent != NoNode && Contexts[Parent].IsInLoopCond) {
				if(Syntax.Is(Parent, Role::CondParenWrap)) Contexts[Id].IsInLoopCond = true;
				else if(Syntax.Is(Parent, Role::UnaryPrefixExpr)) {
					const std::string_view Operator = Syntax.GetLexemeOf(Syntax.GetChild(Parent, 0));
					Contexts[Id].IsInLoopCond = Operator == "+" || Operator == "-";
				}
			}
			if(Has(Role::DebugInterpolation)) {
				// 子のトークンの定義は前順の走査で後から記録する為，子の綴りから読む
				Node.Facts.DoesObserveText = std::any_of(
					Node.Children.begin(),
					Node.Children.end(),
					[&Syntax, &Profile](const NodeId Child) -> bool {
						// トークンの定義と役割の照会
						const SyntaxNode &Part = Syntax.Nodes[Child];
						const KindDef *const Token = Part.Children.empty() ? Profile.ReadTokenDef(Part.Lexeme) : nullptr;
						// 等号で表示を要求する補間かの返戻
						return Token && Token->Roles.test(static_cast<size_t>(Role::AssignmentToken));
					}
				);
			}
			Contexts[Id].HasObservedText = Node.Facts.DoesObserveText || Parent != NoNode && Contexts[Parent].HasObservedText;
			// 本文の保護は補間のコードへ継承せず，表示される式のテキストは内部も保つ
			Contexts[Id].IsInQuotedText = Contexts[Id].HasObservedText || Has(Role::VerbatimQuotedStr) ||
			!Has(Role::StrInterpolation) && Parent != NoNode && Contexts[Parent].IsInQuotedText;
			Contexts[Id].DoesRequireInlineCode = Parent != NoNode && Contexts[Parent].DoesRequireInlineCode;
			if(!Reading.LineBoundInterpolationQuotes.empty() && Has(Role::StrLikeAll)) {
				const TSNode LiteralNode = SrcNode(Sources[Id], RecordedNodes, ExtraNodes);
				const std::string_view Text = SrcTree.GetView(LiteralNode);
				const size_t Quote = Text.find_first_of(Reading.LineBoundInterpolationQuotes);
				if(Quote != std::string_view::npos) for(const LiteralReading &Literal : Reading.Literals) {
					// 長い開始記号から照合する登録順で，単一行と複数行の引用を区別する
					if(!Text.substr(Quote).starts_with(Literal.Open)) continue;
					const bool IsVerbatim =
					std::ranges::find(Reading.VerbatimStrPrefixes, Text.substr(0, Quote)) != Reading.VerbatimStrPrefixes.end();
					Contexts[Id].DoesRequireInlineCode =
					Contexts[Id].DoesRequireInlineCode || !Literal.CanCrossLine && !IsVerbatim || DoesCloseBindIndent(SrcTree, LiteralNode);
					break;
				}
			}
			Node.Facts.DoesRequireInlineCode = Has(Role::StrInterpolation) && Contexts[Id].DoesRequireInlineCode;
			if(Has(Role::StrLikeAll) && Contexts[Id].DoesRequireInlineCode) Node.Facts.Add(ConstraintKind::NoOptionalBreak);
			Contexts[Id].IsUnbrokenNamePart = Parent != NoNode &&
			(Has(Role::Identifier) || Has(Role::ScopedIdentifier) || Has(Role::Member) || Has(Role::NavigationSuffix)) &&
			(Syntax.Is(Parent, Role::UnbrokenNameHost) || Contexts[Parent].IsUnbrokenNamePart);
			Contexts[Id].IsInImportCond = Parent != NoNode && (
				Contexts[Parent].IsInImportCond && !Syntax.Is(Parent, Role::CallExpr) ||
				Has(Role::CallArgs) && Syntax.Is(Parent, Role::CallExpr) && Syntax.Is(Syntax.GetNode(Parent).Parent, Role::ImportStmt)
			);
			if(
				Rules.HasLineDirectives && Parent != NoNode && HasErrorAt(Id) && Syntax.Is(Parent, Role::Preproc) &&
				Syntax.GetFieldChild(Parent, ChildRole::Cond) == Id
			) Contexts[Id].IsInErrorZone = true;
			Node.Facts.IsInErrorZone = Contexts[Id].IsInErrorZone;
			// 読めなかったセレクターの並びは子孫の境界も保ち，回復した名前を通常の密着規則へ渡さない
			Contexts[Id].IsInBrokenDecl =
			HasErrorAt(Id) && Has(Role::SelectorList) || Rules.ShouldProtectBrokenDeclBoundaries && HasErrorAt(Id) &&
			(Has(Role::Decl) || Has(Role::TypeMemberBody) && !Has(Role::MemberBody) || Has(Role::FunctionDeclNode)) && std::any_of(
				Syntax.GetChildrenOf(Id).begin(),
				Syntax.GetChildrenOf(Id).end(),
				[&](const NodeId Child) -> bool {
					// エラーのノードかの返戻
					return Syntax.Is(Child, Role::Error);
				}
			) || Parent != NoNode && Contexts[Parent].IsInBrokenDecl;
			if(Reading.HasPreprocMacros) {
				const TSNode Src = SrcNode(Sources[Id], RecordedNodes, ExtraNodes);
				if(
					Node.Children.empty() && !Node.Kind.IsNamed() || Sources[Id].NodeIdx == NoNode || Contexts[Id].IsInErrorZone ||
					HasErrorAt(Id) || !(Parent != NoNode && Syntax.Is(Parent, Role::Decl)) && !Has(Role::MacroGuardedParens)
				) continue;
				const uint32_t Start = SrcTree.GetStart(Src), End = SrcTree.GetEnd(Src);
				if(Start < MacroReadEnd) continue;
				SrcTree.CollectMacroUses(Src, MacroParenPrecs, DeclaratorMacroUses, MacroRestorationIdx);
				MacroReadEnd = End;
			}
		}
		const std::string_view CodeText(SrcTree); // 改行と括弧を調べる解析用のテキスト
		std::vector<NodeId> Leaves, Regions, Decls; // 葉（位置順） // 各ノードを含む最も外側の，境界の確定しないエラー領域 // 各ノードを括弧の外に含む，マクロの在る言語の宣言
		std::vector<size_t> Partners; // 対を成す括弧の葉の番号（対を持たない葉は自身）
		std::vector<uint8_t> Visited; // 辿った葉のマーカー（向き毎に１ビット）
		std::vector<std::pair<uint32_t, bool>> ErrorLineBreaks; // 境界の確定しないエラー領域の最初の行を始める改行・最後の行を終える改行・領域を含む宣言の先頭の名前だけの行を終える改行の位置と，領域に接しない前の改行か（昇順）
		// 葉が開き又は閉じの括弧かの判定（型引数の並びは山括弧で囲む）
		const auto IsBracket = [&Syntax](const NodeId Id, const bool IsClose) -> bool {
			const SyntaxNode &Node = Syntax.Nodes[Id];
			// 括弧でない綴りの返戻
			if(Node.Lexeme.size() != 1) return false;
			const char Char = Node.Lexeme.front();
			// 向きの合う括弧かの返戻
			return (IsClose ? IsCloseBracketChar(Char) : IsOpenBracketChar(Char)) ||
			Char == (IsClose ? '>' : '<') && Syntax.Is(Node.Parent, Role::AngleBracketList);
		};
		// 葉が領域の側の端に在る要素の有無の判定（同じ端を持つ祖先の数に比例し，全ての葉を合わせてノードの数に比例）
		const auto IsMarkupEdge = [&Sources, &Syntax](const NodeId Id, const bool IsAfter) -> bool {
			for(
				NodeId Up = Syntax.Nodes[Id].Parent;
				Up != NoNode && (IsAfter ? Sources[Up].Start == Sources[Id].Start : Sources[Up].End == Sources[Id].End);
				Up = Syntax.Nodes[Up].Parent
			// 端に要素の在る事の返戻
			) if(Syntax.Is(Up, Role::MarkupContainer)) return true;
			// 端に要素の無い事の返戻
			return false;
		};
		// 葉の前の境界が，隣り合う文字列の間かの判定（同じ始まりを持つ祖先の数に比例し，全ての葉を合わせてノードの数に比例）
		const auto IsStringJoint = [&Sources, &Syntax](const NodeId Id) -> bool {
			NodeId Up = Syntax.Nodes[Id].Parent;
			while(Up != NoNode && Sources[Up].Start == Sources[Id].Start) Up = Syntax.Nodes[Up].Parent;
			// 境界を含む最も内側のノードが文字列の並びかの返戻
			return Up != NoNode && Syntax.Is(Up, Role::StrSeqContainer);
		};
		// 領域の端の葉から外へ，領域の行を区切る改行迄を辿る
		// 整形が展開・折返で増減させる改行に選択が依ると，次の整形で別の改行を選ぶ事に為る（整形仕様 2.3，5.4）
		// 其の為，隣の括弧の対は中を見ずに越え，領域を囲む括弧，並びとトークン列の区切，文の終わり，前後の改行を自身の表示の規則で決める要素で終える
		// 括弧の端と，並びの区切の後の改行は，並びの折返が有無を決める為，後者の内で領域に接する物だけを読む（行分割仕様 1.1，2.3）
		// 辿った葉の先は同じ結果に為る為，全ての領域を合わせて葉の数 N，原文の長さ L，コメントの数 C に対し O(N log(C + 1) + L)
		// @param At 領域の端の葉の番号
		// @param IsAfter 領域の後へ辿るか
		const auto CollectErrorLineBreak = [&](size_t At, const bool IsAfter) -> void {
			while(IsAfter ? At + 1 < Leaves.size() : At) {
				const uint8_t Mark = IsAfter ? 2 : 1;
				// 辿った葉に達した終了
				if(Visited[At] & Mark) return;
				Visited[At] |= Mark;
				if(!IsAfter) --At;
				const NodeId Before = Leaves[At], After = Leaves[At + 1];
				if(IsAfter) ++At;
				// 領域を囲む括弧に達した終了
				if(IsBracket(Leaves[At], IsAfter)) return;
				const bool IsInTokens = Contexts[IsAfter ? Before : After].IsInMacroTokens;
				const uint32_t From = Sources[Before].End;
				const std::optional<uint32_t> Break = SrcTree.FindLineBreak(From, Sources[After].Start);
				const bool IsAdjacent = Regions[IsAfter ? Before : After] != NoNode, DoesStartLine = !IsAfter && !IsAdjacent; // 間隙が領域に接するか // 改行が，間隙に接しない領域の最初の行を始めるか
				// 間隙が区切に続くか（入力の始まりの幅の無い葉の前には字が無い）
				const bool IsSeparated = From && IsListSeparatorChar(CodeText[From - 1]);
				// 領域に接しない区切（括弧の外の宣言子のカンマと，見出のセミコロンを含む）の後と，隣り合う文字列の間の改行は，折返が有無を決める（行分割仕様 1.1）
				// 後の宣言の一部と確定するマクロの名前の後の改行は，行を区切らない（整形仕様 2.1）
				if(
					Break && (IsAdjacent || !IsSeparated) && !IsStringJoint(After) &&
					!(Reading.HasPreprocMacros && SrcTree.IsStmtPart(Syntax.Nodes[Before].Lexeme, Sources[Before].Start))
				) {
					// トークン列の区切の後の改行は，並びの折返が有無を決める（行分割仕様 1.1）
					if(!IsSeparated || !IsInTokens) ErrorLineBreaks.push_back({*Break, DoesStartLine});
					// 改行に達した終了
					return;
				}
				// 並びとトークン列の区切，文の終わり，要素に達した終了
				if(IsSeparated || IsMarkupEdge(Leaves[At], IsAfter)) return;
				At = Partners[At];
			}
			// 原文の端に達した終了
			return;
		};
		// マクロを前に置き得る宣言かの判定
		const auto IsMacroDecl = [&Reading, &Syntax](const NodeId Id) -> bool {
			// マクロの在る言語の，関数・変数・メンバーの宣言かの返戻
			return Reading.HasPreprocMacros && Syntax.IsAny(Id, {Role::FieldDef, Role::FunctionDef, Role::PotentialExprDecl});
		};
		const bool HasErrorZone = std::ranges::any_of(
			Contexts,
			[](const Context &Item) -> bool {
				// エラー領域の中のノードかの返戻
				return Item.IsInErrorZone;
			}
		);
		if(HasErrorZone) {
			Regions.resize(Sources.size(), NoNode);
			Decls.resize(Sources.size(), NoNode);
			std::vector<NodeId> Closers(Sources.size(), NoNode); // 開きの括弧と対を成す閉じの括弧
			std::vector<NodeId> Pending{Syntax.Root};
			// 子は原文の順に並ぶ為，木を前から辿って葉も原文の順に並べる
			while(!Pending.empty()) {
				const NodeId Id = Pending.back(), Parent = Syntax.Nodes[Id].Parent;
				Pending.pop_back();
				if(IsMacroDecl(Id)) Decls[Id] = Id;
				if(Contexts[Id].IsInErrorZone) {
					if(Parent != NoNode && Contexts[Parent].IsInErrorZone) Regions[Id] = Regions[Parent];
					else if(!Syntax.Nodes[Id].Facts.IsCompleteErrorUnit) {
						Regions[Id] = Id;
						if(Decls[Id] != NoNode) Contexts[Decls[Id]].HasOuterRegion = true;
					}
				}
				const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
				if(Children.empty()) Leaves.push_back(Id);
				Pending.insert(Pending.end(), Children.rbegin(), Children.rend());
				// 閉じない括弧が外側の対を崩さない様に，対は同じ親の中で決める
				std::vector<NodeId> Waiting; // 閉じを待つ開きの括弧
				for(const NodeId Child : Children) {
					if(Waiting.empty()) Decls[Child] = Decls[Id];
					if(IsBracket(Child, false)) Waiting.push_back(Child);
					else if(!Waiting.empty() && IsBracket(Child, true)) {
						Closers[Waiting.back()] = Child;
						Waiting.pop_back();
					}
				}
			}
			Visited.resize(Leaves.size());
			std::vector<size_t> Opens; // 閉じを待つ開きの括弧の葉の番号
			for(size_t At = 0; At < Leaves.size(); ++At) {
				Partners.push_back(At);
				if(!Opens.empty() && Closers[Leaves[Opens.back()]] == Leaves[At]) {
					Partners[At] = Opens.back();
					Partners[Opens.back()] = At;
					Opens.pop_back();
				}
				if(Closers[Leaves[At]] != NoNode) Opens.push_back(At);
			}
			// 隣の葉と領域が違う葉を，領域の端とする
			for(size_t At = 0; At < Leaves.size(); ++At) {
				const NodeId Region = Regions[Leaves[At]];
				if(Region == NoNode) continue;
				if(!At || Regions[Leaves[At - 1]] != Region) CollectErrorLineBreak(At, false);
				if(At + 1 == Leaves.size() || Regions[Leaves[At + 1]] != Region) CollectErrorLineBreak(At, true);
			}
		}
		// 宣言の先頭の名前だけの行は，名前が宣言の型とも宣言の前に置くマクロとも確定しなければ，名前だけで完結する項目とも読める為，行を終える改行を保つ（整形仕様 2.1，5.4）
		// 各宣言の先頭を１度だけ読む為，全ての宣言を合わせてノードの数 N，原文の長さ L，マクロの記録の数 M，コメントの数 C に対し平均 O(N log(M + C + 1) + L)
		for(NodeId Id = 0; Reading.HasPreprocMacros && Id < Sources.size(); ++Id) {
			if(!IsMacroDecl(Id)) continue;
			NodeId Head = NoNode, Next = Id;
			do {
				Head = Next;
				for(std::span<const NodeId> Parts = Syntax.GetChildrenOf(Head); !Parts.empty(); Parts = Syntax.GetChildrenOf(Head)) {
					Head = Parts.front();
				}
				Next = Head;
				while(Next != Id && Syntax.GetNextSibling(Next) == NoNode) Next = Syntax.Nodes[Next].Parent;
				Next = Next == Id ? NoNode : Syntax.GetNextSibling(Next);
			// 入力の定義から宣言の一部と確定する名前は，先頭に数えない
			} while(Next != NoNode && SrcTree.IsStmtPart(Syntax.Nodes[Head].Lexeme, Sources[Head].Start));
			if(Next == NoNode) continue;
			const std::optional<uint32_t> Break = SrcTree.FindLineBreak(Sources[Head].End, Sources[Next].Start);
			if(!Break) continue;
			// 括弧の外に領域を含む宣言は，先頭の名前の働きを確定せず，間隙を領域の境界と同じく保つ（整形仕様 5.4）
			const bool IsTypeName = Syntax.Is(Head, Role::TypeName);
			if(IsTypeName && Contexts[Id].HasOuterRegion) {
				ErrorLineBreaks.push_back({*Break, true});
				continue;
			}
			// 宣言を要する構文の中の名前は，宣言の一部と確定する
			const NodeId Host = Syntax.Nodes[Id].Parent;
			if(Host == NoNode || !Syntax.IsAny(Host, {Role::DeclSeq, Role::StmtHost})) continue;
			// 型を成す予約語が後に在れば，先頭の名前は宣言の型でない
			const NodeId Type = Syntax.GetFieldChild(Id, ChildRole::Type);
			const std::span<const NodeId> Parts = Syntax.GetChildrenOf(Id);
			Contexts[Next].IsAfterHeadLine = IsTypeName ?
			Syntax.Is(Syntax.Nodes[Head].Parent, Role::SizedTypeSpecifier) :
			Type != NoNode && Syntax.Nodes[Head].Kind.Def == Reading.MacroAttributeKind && (
				!Syntax.Is(Type, Role::TypeName) || std::any_of(
					Parts.begin(),
					std::ranges::find(Parts, Type),
					[&Profile, &Syntax](const NodeId Part) -> bool {
						// マクロの名前と同じ形で読んだ予約語かの返戻
						return Profile.ReadTokenDef(Syntax.Nodes[Part].Lexeme);
					}
				)
			);
		}
		std::ranges::sort(ErrorLineBreaks);
		// 間隙に在る，エラー領域の行を区切る改行の検索（無ければ `nullptr`，前の領域の行も終える改行は，領域の行を始めるだけの改行としない）
		const auto FindErrorLineBreak =
		[&ErrorLineBreaks](const uint32_t From, const uint32_t To) -> const std::pair<uint32_t, bool> * {
			// 範囲の中の最初の改行
			const std::vector<std::pair<uint32_t, bool>>::const_iterator Break =
			std::ranges::lower_bound(ErrorLineBreaks, From, {}, &std::pair<uint32_t, bool>::first);
			// 範囲の中の改行の返戻
			return Break != ErrorLineBreaks.end() && Break->first < To ? &*Break : nullptr;
		};
		std::vector<NodeId> ParenInner(Reading.HasPreprocMacros ? Sources.size() : 0, NoNode);
		std::vector<int8_t> ExposedPrecs(ParenInner.size(), ::ParsedTree::AtomPrec); // 括弧毎の，中でマクロの展開が現す演算子の最も弱い優先順位
		// 葉と保持する頭尾の境界の所有範囲の子から親への１度の継承
		// Go の文の並び等に含まれる配置用の改行は所有範囲を広げない
		std::vector<NodeId> LastLeaf(!ParenInner.empty() || HasTokenSpacing || Rules.IsWhitespaceSemantic ? Sources.size() : 0, NoNode),
		FirstLeaf(Sources.size());
		std::vector<uint16_t> FirstChars(NeedsReadings ? Sources.size() : 0, 0);
		std::vector<std::pair<uint32_t, uint32_t>> OwnedEdges(Sources.size());
		std::unordered_map<uint32_t, uint32_t> RemovedEnds; // 文の並びの末尾から整形が除く文末の区切の，終わりの位置毎の始まりの位置（エラーを含む入力だけ）
		std::vector<bool> IsInterpolated(HasInterpolation ? Sources.size() : 0);
		std::vector<PreservedSrc> GapSources(Sources.size(), PreservedSrc::HiddenContent);
		// 原文の先頭からのテキストが行継続の改行（次の物理行を同じ論理行へ繋ぐ改行）で終わるかの判定（整形仕様 5.2）
		// 最後の行の長さ L と継続記法の数 S・総長 P に対し O(L + S P)
		// @param Text 原文の先頭からのテキスト
		// @return 行継続の改行で終われば `true`
		const auto EndsWithSplice = [&Rules](const std::string_view Text) -> bool {
			// 改行で終わり，其の改行が論理行を終えない事の返戻
			return Text.ends_with('\n') && !EndsLogicalLine(Text, Rules.Notation.LineSplices, Rules.Notation.CanSpliceAfterSpaces);
		};
		// 複数のトークンから成る数値の連結の作業領域
		std::string NumericText;
		std::vector<NodeId> NumericParts;
		for(NodeId Id = static_cast<NodeId>(Sources.size()); Id--;) {
			SyntaxNode &Node = Syntax.Nodes[Id];
			// 語と可視性の後行集計
			// 語の要約と可視性は，境界と同じ後行順の訪問で子から親へ渡す
			Context &Current = Contexts[Id];
			std::span<char> WordText, AccessText;
			const size_t WordLimit = Profile.GetWordTextLimit();
			Current.IsWordTooLong = Node.Lexeme.size() > WordLimit;
			if(!Current.IsWordTooLong) WordText = std::span<char>(Node.Lexeme);
			Current.IsAccessTooLong = Node.Lexeme.size() > AccessLimit;
			if(!Current.IsAccessTooLong) AccessText = std::span<char>(Node.Lexeme);
			for(const NodeId Child : Node.Children) {
				const Context &Part = Contexts[Child];
				if(!Current.IsWordTooLong) {
					Current.IsWordTooLong = Part.IsWordTooLong || Part.WordLength > WordLimit - WordText.size();
					if(!Current.IsWordTooLong) {
						const std::span<char> Text(Part.WordData, Part.WordLength);
						if(WordText.empty()) WordText = Text;
						else AppendSummary(Text, WordLimit, false, WordText, Current.HasWordStorage);
					}
				}
				if(!Current.IsAccessTooLong && !(Syntax.Is(Id, Role::AccessSection) && Syntax.Is(Child, Role::ColonToken))) {
					Current.IsAccessTooLong = Part.IsAccessTooLong;
					if(Current.IsAccessTooLong) continue;
					if(const std::span<char> Text(Part.AccessData, Part.AccessLength); !Text.empty()) {
						const bool NeedsSpace = !AccessText.empty() && IsWordChar(static_cast<unsigned char>(AccessText.back())) &&
						IsWordChar(static_cast<unsigned char>(Text.front()));
						const size_t Remaining = AccessLimit - AccessText.size();
						Current.IsAccessTooLong = Text.size() > Remaining || NeedsSpace && Text.size() == Remaining;
						if(!Current.IsAccessTooLong) {
							if(AccessText.empty()) AccessText = Text;
							else AppendSummary(Text, AccessLimit, NeedsSpace, AccessText, Current.HasAccessStorage);
						}
					}
				}
			}
			if(!Current.IsWordTooLong) {
				Current.WordData = WordText.data();
				Current.WordLength = static_cast<uint32_t>(WordText.size());
			}
			if(!Current.IsAccessTooLong) {
				Current.AccessData = AccessText.data();
				Current.AccessLength = static_cast<uint32_t>(AccessText.size());
			}
			if(!Current.IsWordTooLong) {
				const std::string_view Text(WordText.data(), WordText.size());
				if(!Node.Children.empty()) Node.Facts.Meanings = Profile.ReadWordMeanings(Text);
				const WordSet TypeMeanings = Node.Facts.Meanings.test(static_cast<size_t>(Word::QualifiedResultType)) ?
				Profile.ReadWordMeanings(Text.substr(Text.rfind('.') + 1)) :
				Node.Facts.Meanings;
				for(const Word Meaning : {Word::AsyncVoidType, Word::NeverType, Word::VoidType}) {
					if(TypeMeanings.test(static_cast<size_t>(Meaning))) Node.Facts.EditExtra().ResultMeanings.set(static_cast<size_t>(Meaning));
				}
			}
			if(
				!Node.Kind.IsNamed() ||
				Syntax.IsAny(Id, {Role::AccessModifier, Role::AccessSection, Role::MemberModifier, Role::MemberVisibilitySection})
			) {
				Node.Facts.SetAccess(
					Current.IsAccessTooLong ? AccessMeaning::Unknown : Profile.ReadAccessMeaning({AccessText.data(), AccessText.size()})
				);
			}
			const RoleSet &Roles = Node.Kind.Def->Roles;
			// 読替後のノードの固定の役割の照会
			const auto Has = [&Roles](const Role Wanted) -> bool {
				// 境界を所有するノードの役割の返戻
				return Roles.test(static_cast<size_t>(Wanted));
			};
			const TSNode Src = SrcNode(Sources[Id], RecordedNodes, ExtraNodes);
			if(Has(Role::MacroGuardedParens)) {
				const NodeId Child = Syntax.GetNamedChild(Id, 0);
				const bool IsChain = Syntax.Is(Child, Role::MacroGuardedParens) && Syntax.GetNamedChildCount(Child) == 1;
				ParenInner[Id] = IsChain ? ParenInner[Child] : Child;
				// 重なる括弧は中の括弧の値を継承し，其の他は共有した値を開きの位置で照会する
				if(IsChain) ExposedPrecs[Id] = ExposedPrecs[Child];
				else if(Sources[Id].NodeIdx != NoNode) {
					const uint32_t Start = SrcTree.GetStart(Src);
					const std::vector<std::pair<uint32_t, int8_t>>::const_iterator Found =
					std::ranges::lower_bound(std::as_const(MacroParenPrecs), Start, {}, &std::pair<uint32_t, int8_t>::first);
					if(Found != MacroParenPrecs.end() && Found->first == Start) ExposedPrecs[Id] = Found->second;
				}
			}
			// 自身又は最初の非空の子のトークンの字を同じ後進走査で継承
			if(NeedsReadings) {
				uint16_t FirstChar = Node.Lexeme.empty() ? 0 : static_cast<uint16_t>(0X100U | static_cast<unsigned char>(Node.Lexeme.front())); // 上位ビットは値０の字とテキスト無を区別する
				if(!FirstChar) for(const NodeId Child : Node.Children) if(FirstChars[Child]) {
					FirstChar = FirstChars[Child];
					break;
				}
				FirstChars[Id] = FirstChar;
			}
			FirstLeaf[Id] = Node.Children.empty() ? Id : FirstLeaf[Node.Children.front()];
			if(!LastLeaf.empty()) {
				LastLeaf[Id] = Node.Lexeme.empty() ? NoNode : Id;
				if(LastLeaf[Id] == NoNode) {
					for(NodeBuffer<NodeId>::const_reverse_iterator Child = Node.Children.crbegin(); Child != Node.Children.crend(); ++Child) {
						if(LastLeaf[*Child] == NoNode) continue;
						LastLeaf[Id] = LastLeaf[*Child];
						break;
					}
				}
			}
			OwnedEdges[Id] = Node.Children.empty() ?
			std::pair<uint32_t, uint32_t>(Sources[Id].Start, Sources[Id].End) :
			std::pair<uint32_t, uint32_t>(OwnedEdges[Node.Children.front()].first, OwnedEdges[Node.Children.back()].second);
			if(HasInterpolation) {
				const bool IsLiteral = Has(Role::SrcLeaf);
				IsInterpolated[Id] = !Node.Children.empty() && Has(Role::InterpolatedLiteral) || std::any_of(
					Node.Children.begin(),
					Node.Children.end(),
					[&Syntax, IsLiteral](const NodeId Child) -> bool {
						// 補間の子又はリテラルに挟まる後送の本文の子かの返戻
						return Syntax.Is(Child, Role::StrInterpolation) || IsLiteral && Syntax.Is(Child, Role::DeferredLiteralBody);
					}
				);
				if(
					(Has(Role::BinaryOperation) || Has(Role::UnaryOperation)) && !Node.Children.empty() &&
					(IsInterpolated[Id] || Syntax.Nodes[Node.Children.front()].Facts.GetExtra().HasInterpolatedOperand)
				) Node.Facts.EditExtra().HasInterpolatedOperand = true;
			}
			// 数値の分類の確定
			// 数値の分類は静的解析の有無に依らず入力の同じ走査で１度だけ確定し，正規化と静的解析の両方へ渡す
			if(Has(Role::NumLiteral) || Has(Role::IntLiteralCandidate)) {
				std::string_view Text = Syntax.GetLexemeOf(Id);
				// 複数のトークンから成る数値は部分木の葉の綴りを区切らずに構文順に連結する
				if(Text.empty()) {
					NumericText.clear();
					NumericParts.assign(1, Id);
					while(!NumericParts.empty()) {
						const NodeId Part = NumericParts.back();
						NumericParts.pop_back();
						const std::span<const NodeId> Children = Syntax.GetChildrenOf(Part);
						NumericParts.insert(NumericParts.end(), Children.rbegin(), Children.rend());
						if(Children.empty()) NumericText.append(Syntax.GetLexemeOf(Part));
					}
					Text = NumericText;
				}
				if(!Text.empty()) Node.Facts.NumericLiteral = Profile.ReadNumericLiteral(Text);
			}
			// 葉の値の確定
			// 葉の値は入力の同じ走査で１度だけ確定し，制御フローの照会と真偽値の正規化へ渡す（文字列は反復条件だけ）
			if(
				Node.Children.empty() && !Contexts[Id].IsInErrorZone && !Contexts[Id].IsInMacroTokens && !HasErrorAt(Id) &&
				!(HasInterpolation && IsInterpolated[Id]) && (Has(Role::NumLiteral) || Contexts[Id].IsInLoopCond && Has(Role::StrLikeAll))
			) {
				Node.Facts.Truth = Profile.GetLiteralTruth(Node.Lexeme, Roles);
				// 真偽を確定した整数の値が０又は１か（基数・桁区切に依らない）
				if(Node.Facts.NumericLiteral == NumericLiteralKind::Integer && Node.Facts.Truth != ConstantTruth::Unknown) {
					Node.Facts.HasUnitIntVal = Profile.ReadUnitInt(Node.Lexeme).has_value();
				}
			}
			const bool IsLiteralContent = Contexts[Id].IsInQuotedText || HasInterpolation && IsInterpolated[Id] || Has(Role::StrLikeAll) ||
			Has(Role::InterpolationFormat);
			GapSources[Id] = IsLiteralContent ? PreservedSrc::LiteralContent : PreservedSrc::HiddenContent;
			// エラー領域の葉は原文のバイトとする（保護本文のノードは既に原文のバイトを持つ）
			if(Node.Children.empty() && Contexts[Id].IsInErrorZone && !Node.Facts.Has(ConstraintKind::Verbatim)) {
				uint32_t &End = OwnedEdges[Id].second;
				// 地の文の末尾の空白は，後の構文境界へ渡す
				if(Has(Role::CollapsibleText)) End = ParseAdapter::GetProtectedEnd(SrcTree, Input, Sources[Id].Start, End);
				if(End > Sources[Id].Start) RestoreErrorLexeme(Sources[Id].Start, End, Node.Lexeme);
				else Node.Lexeme = std::string_view();
			}
			// 葉は新しい頭尾の保持境界を持たない
			if(Node.Children.empty() || Sources[Id].NodeIdx == NoNode) continue;
			if(
				const NodeId Last = Node.Children.back();
				(HasBroken || HasErrorNodes) && Has(Role::StmtHost) && !Contexts[Id].IsInErrorZone && !Syntax.IsNamed(Last) &&
				!Syntax.Is(Last, Role::EmptyStmt) && Syntax.IsTokenRole(Last, Role::StmtTerminatorToken)
			) RemovedEnds.emplace(Sources[Last].End, Sources[Last].Start);
			// 地の文の後にコードが戻らない場合は，空の間隙にも逐語の終端条件を持たせる
			bool HasLiteralTail = false;
			if(Node.Parent == NoNode && (Reading.HasOuterText || Reading.HasTemplateTags)) {
				const NodeId Last = Node.Children.back();
				HasLiteralTail = Syntax.Is(Last, Role::OuterText) || Syntax.Is(Last, Role::LiteralText);
				if(!HasLiteralTail && Syntax.Is(Last, Role::CodeBoundary)) {
					const TSNode LastSrc = SrcNode(Sources[Last], RecordedNodes, ExtraNodes);
					const uint32_t Count = SrcTree.GetChildCount(LastSrc);
					HasLiteralTail = Count && SrcTree.Is(SrcTree.GetChild(LastSrc, Count - 1), Role::LiteralText);
				}
			}
			const bool IsBroken = Contexts[Id].IsInErrorZone || HasErrorAt(Id);
			for(
				const std::tuple<uint32_t, uint32_t, uint32_t> &Gap :
				{
					std::tuple<uint32_t, uint32_t, uint32_t>(
						0,
						Input.HasFilePreamble && Node.Parent == NoNode && !Reading.EncodingBytePrefix.empty() ? 0 : Sources[Id].Start,
						OwnedEdges[Id].first
					),
					std::tuple<uint32_t, uint32_t, uint32_t>(static_cast<uint32_t>(Node.Children.size()), OwnedEdges[Id].second, Sources[Id].End)
				}
			) {
				const uint32_t Edge = std::get<0>(Gap), From = std::get<1>(Gap), To = std::get<2>(Gap);
				const bool IsLiteralEnd = HasLiteralTail && Edge == Node.Children.size();
				// 修復がノードの直後で除いた空白は，ノードの内側の字でなく外側の境界に属し，其の境界を記録する祖先が戻す（整形仕様 5.4）
				if(IsBroken && Edge && From == To && !IsLiteralEnd && !Contexts[Id].IsInErrorZone) {
					const uint32_t Before = SrcTree.OffsetInInput(To, true), After = SrcTree.OffsetInInput(To);
					if(
						Before < After && After <= InputText.size() &&
						InputText.substr(Before, After - Before).find_first_not_of(" \t\r\n\v\f") == std::string_view::npos
					) continue;
				}
				// エラーを含む領域で端の子の外に読み飛ばしたトークンを持つか
				const bool HasSkippedTokens = IsBroken && From < To && std::ranges::any_of(
					OriginalGap(From, To),
					[&IsBlankControl](const char Char) -> bool {
						// 空白でない字かの返戻
						return std::string_view(" \t\r\n").find(Char) == std::string_view::npos && !IsBlankControl(Char);
					}
				);
				// 末尾の子の後の間隙の終わりの改行と，読み飛ばしたトークンの後の空白は構文の行を終える境界で，外側の境界へ渡す
				uint32_t ZoneTo = Edge && HasSkippedTokens ? ParseAdapter::GetProtectedEnd(SrcTree, Input, From, To) : To;
				if(Edge) while(ZoneTo > From && (SrcTree[ZoneTo - 1] == '\n' || SrcTree[ZoneTo - 1] == '\r')) --ZoneTo;
				// 入力の末尾で，原文の行継続の改行が繋いだ物理行と其れを終える改行は，構文の行でなく保護した論理行の本文に属する（翻訳段階２，整形仕様 5.2，5.4，7.4）
				// 間隙の改行の数 K と最後の行の長さ L に対し O(K L)
				uint32_t LineTo = ZoneTo;
				if(Edge && To == SrcTree.size()) while(LineTo < To) {
					// 改行 (LF, CRLF) の長さ（正規化した入力に残る単独の CR は改行でない，整形仕様 5.1）
					const uint32_t Width =
					SrcTree[LineTo] == '\n' ? 1 : SrcTree[LineTo] == '\r' && LineTo + 1 < To && SrcTree[LineTo + 1] == '\n' ? 2 : 0;
					if(!Width) break;
					const size_t At = std::min<size_t>(SrcTree.OffsetInInput(LineTo), InputText.size());
					// 此の改行自身が行継続の改行か，此の改行の前（準備が除いた行継続を含む）が行継続の改行で終わる時だけ，此の改行は論理行に属する
					const bool IsSplice = EndsWithSplice(InputText.substr(0, At + Width));
					if(!IsSplice && !EndsWithSplice(InputText.substr(0, At))) break;
					LineTo += Width;
					// 論理行を終える改行で終了
					if(!IsSplice) break;
				}
				// 行継続を本文に持つ末尾の保護本文は，継いだ物理行を終える改行迄を其の本文とする
				NodeId Tail = LineTo > ZoneTo && ZoneTo == From ? Node.Children.back() : NoNode;
				while(Tail != NoNode && !Syntax.Nodes[Tail].Children.empty()) Tail = Syntax.Nodes[Tail].Children.back();
				if(Tail != NoNode && Sources[Tail].End == From && Syntax.Nodes[Tail].Facts.Has(ConstraintKind::Verbatim)) {
					SyntaxNode &Leaf = Syntax.Nodes[Tail];
					// 論理行を終えた改行の後で準備が除いた字は，保護領域の外の物として戻さない
					const uint32_t LeafEnd = SrcTree.OffsetInInput(From);
					Leaf.Lexeme = std::string(Leaf.Lexeme) + std::string(InputText.substr(LeafEnd, SrcTree.OffsetInInput(LineTo, true) - LeafEnd));
					OwnedEdges[Id].second = LineTo;
					continue;
				}
				// エラー領域の其の他の本文は，継いだ物理行を終える改行迄を末尾の間隙として保つ
				const bool ContinuesLine = IsBroken && LineTo > ZoneTo;
				if(ContinuesLine) ZoneTo = LineTo;
				// エラーを含む領域の端の間隙（準備が除いた字を戻した原文のバイト）と，其れを保つか（エラー領域は戻した字の全て，エラー領域の外は論理行に属する行継続，即ち改行を含む戻した字だけを保つ）
				std::string ZoneGap = IsBroken ? ErrorGap(From, ZoneTo, false) : std::string();
				// 論理行を終えた改行の後で準備が除いた字は，保護領域の外の物として戻さない
				if(ContinuesLine) {
					if(
						const uint32_t Removed = SrcTree.OffsetInInput(ZoneTo, true), Kept = SrcTree.OffsetInInput(ZoneTo);
						Removed < Kept && Kept <= InputText.size() && ZoneGap.ends_with(InputText.substr(Removed, Kept - Removed))
					) ZoneGap.resize(ZoneGap.size() - (Kept - Removed));
				}
				const auto CountBreaks = [](const std::string_view Text) -> std::ptrdiff_t {
					// 改行の字の数の返戻
					return std::ranges::count_if(
						Text,
						[](const char Char) -> bool {
							// 改行の字かの返戻
							return Char == '\n' || Char == '\r';
						}
					);
				};
				const bool HasSplice = IsBroken && ZoneGap.size() > OriginalGap(From, ZoneTo).size() &&
				(Contexts[Id].IsInErrorZone || CountBreaks(ZoneGap) > CountBreaks(OriginalGap(From, ZoneTo)));
				if(
					const bool IsByteHeadGap = Input.HasFilePreamble && !Edge && Node.Parent == NoNode && !Reading.EncodingBytePrefix.empty() &&
					Syntax.GetNode(Node.Children.front()).Lexeme.starts_with(Reading.EncodingBytePrefix);
					From < To && IsByteHeadGap
				) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back({Edge, BoundaryKind::Preserved, " ", PreservedSrc::LiteralContent});
					OwnedEdges[Id].first = From;
					continue;
				}
				// エラーを含む領域の新しい境界は，読み飛ばしたトークン・行継続と独立した末尾の地の文の終端だけに限る
				if(
					!IsLiteralEnd && !HasSkippedTokens && !HasSplice && !ContinuesLine &&
					(IsBroken || From >= To || !HasOpaqueHidden(SrcTree, Src, Node.Facts.TokenSpacing, From, To, Gaps))
				) continue;
				// 空白と文末の区切の綴りだけから成る間隙か
				// 間隙の長さ L に対し O(L)
				// @param Text 間隙
				// @param Spelling 文末の区切の綴り
				// @return 其の他の字を含まなければ `true`
				const auto HasOnlyStmtEnds = [](std::string_view Text, const std::string_view Spelling) -> bool {
					while(!Text.empty()) {
						Text.remove_prefix(std::min(Text.find_first_not_of(" \t\r\n\f\v"), Text.size()));
						// 区切でない字を含む事の返戻
						if(!Text.empty() && (Spelling.empty() || !Text.starts_with(Spelling))) return false;
						if(!Text.empty()) Text.remove_prefix(Spelling.size());
					}
					// 空白と区切だけである事の返戻
					return true;
				};
				// 文末の区切を省ける文の並びの末尾に読み飛ばした区切だけは，並びの最後の子又は並びの直後の兄弟がエラー領域の断片の時だけ保護領域に接する境界として保ち，其の他は通常の区切と同じく境界を置かず正規化に任せる（修復が除いた空白だけを戻した間隙は，行継続を含まない，整形仕様 5.4，6.2）
				if(
					const NodeId Following = Edge ? Syntax.GetNextSibling(Id) : NoNode;
					Edge && HasSkippedTokens && (!HasSplice || HasOnlyStmtEnds(ZoneGap, Rules.GetSpelling(Word::StmtEnd))) && !IsLiteralEnd &&
					!Contexts[Id].IsInErrorZone && (Rules.CanOmitTrailingSemicolon || Reading.HasKeywordClosedBlocks) && Has(Role::StmtHost) &&
					!Syntax.IsErrorFragment(Node.Children.back()) && (Following == NoNode || !Syntax.IsErrorFragment(Following)) &&
					HasOnlyStmtEnds(OriginalGap(From, To), Rules.GetSpelling(Word::StmtEnd))
				) {
					OwnedEdges[Id].second = To;
					RemovedEnds.emplace(To, From);
					continue;
				}
				// 反復の本体を始める語・区切だけの先頭の間隙は，最初の子がエラー領域の断片でなければ保護領域に接しない為，境界を置かず正規化に任せる（整形仕様 5.4，7.2.1）
				if(
					const TSNode Opener = Edge ? TSNode{} : SrcTree.GetChild(Src, 0);
					!Edge && HasSkippedTokens && !HasSplice && !Contexts[Id].IsInErrorZone && Reading.HasKeywordClosedBlocks &&
					Has(Role::IterationSection) && !Syntax.IsErrorFragment(Node.Children.front()) &&
					(SrcTree.Is(Opener, Role::IterationBodyDelimiterToken) || SrcTree.Is(Opener, Role::StmtTerminatorToken)) &&
					HasOnlyStmtEnds(OriginalGap(SrcTree.GetEnd(Opener), To), Rules.GetSpelling(Word::StmtEnd))
				) {
					OwnedEdges[Id].first = From;
					continue;
				}
				std::string Kept = Input.GetOriginalSpelling(
					SrcTree,
					From,
					Contexts[Id].IsInErrorZone || HasSplice || ContinuesLine ? ZoneGap : OriginalGap(From, To)
				);
				// 分離したコメントが入力の末尾を所有する時は，読み飛ばしたトークンは入力を終えず，其の行をコメントの後の改行で終える（整形仕様 7.4，8.5.3）
				if(
					Edge && Node.Parent == NoNode && To == SrcTree.size() && HasSkippedTokens && !IsLiteralEnd && !Kept.empty() &&
					!std::isspace(static_cast<unsigned char>(Kept.back())) && DoesCommentOwnEnd(SrcTree, Separated)
				) Kept += '\n';
				SemanticBoundary Outer(
					Edge,
					BoundaryKind::Preserved,
					std::move(Kept),
					IsLiteralEnd ?
					PreservedSrc::LiteralContent :
					HasSkippedTokens || HasSplice || ContinuesLine ? PreservedSrc::ErrorContent : GapSources[Id]
				);
				if(HasSkippedTokens) Outer.BracketBalance = GetHiddenBracketBalance(SrcTree, From, To, Gaps);
				Node.Facts.EditExtra().Boundaries.Edit().push_back(std::move(Outer));
				if(!Edge) OwnedEdges[Id].first = From;
				else OwnedEdges[Id].second = Contexts[Id].IsInErrorZone || HasSplice || ContinuesLine ? ZoneTo : To;
			}
		}
		// 隣の構文の収集（隣の兄弟が，条件分岐の中ではディレクティブのトークン・見出の部品・後続の枝を除いて無ければ，囲む条件分岐の外へ進む）
		// 越える兄弟の数 S と，同じ走査で未だ外へ出て居ない分岐の深さ D に対し O(S + D)
		// @param From 隣を求める構文
		// @param IsAfter 後の方向か
		// @param Pass 走査を表す値（同じ走査で同じ条件分岐の外へは１度だけ出る）
		// @param Heads 隣の構文の格納先
		const auto AddNeighbor =
		[&Syntax, &Contexts](const NodeId From, const bool IsAfter, const uint8_t Pass, std::vector<NodeId> &Heads) -> void {
			for(NodeId At = From; At != NoNode && At != Syntax.GetRoot(); At = Syntax.GetParentOf(At)) {
				const NodeId Parent = Syntax.GetParentOf(At);
				const bool IsInBranch = Syntax.Is(Parent, Role::PreprocBranch);
				NodeId Sibling = NoNode;
				// 後続の枝の外の兄弟は其の枝と同時に通らない
				if(!IsInBranch || !Syntax.HasField(At, ChildRole::Alternative)) {
					Sibling = IsAfter ? Syntax.GetNextSibling(At) : Syntax.GetPrevSibling(At);
					while(IsInBranch && Sibling != NoNode && !Syntax.IsNamed(Sibling)) {
						Sibling = IsAfter ? Syntax.GetNextSibling(Sibling) : Syntax.GetPrevSibling(Sibling);
					}
					if(
						IsInBranch && Sibling != NoNode &&
						(Syntax.HasField(Sibling, ChildRole::Alternative) || BodyStructure::IsHeaderField(Syntax, Sibling))
					) Sibling = NoNode;
				}
				if(Sibling != NoNode) {
					Heads.push_back(Sibling);
					// 隣の兄弟を加えた終了
					return;
				}
				// 条件分岐の外へ出ないか，既に出た事の終了
				if(!IsInBranch || Contexts[Parent].ErrorBoundaryEdges & Pass << 3) return;
				Contexts[Parent].ErrorBoundaryEdges |= static_cast<uint8_t>(Pass << 3);
			}
			// 終了
			return;
		};
		// ディレクティブの先の構文の収集（条件分岐は各枝の本体の端の子，其の他のディレクティブと枝を通らない読みは隣の構文）
		// 分岐の子の数 C と隣の構文の収集の費用 Q に対し O(C + Q)
		// @param Head 辿るディレクティブ
		// @param IsAfter 後の方向か
		// @param Pass 走査を表す値
		// @param Heads ディレクティブの先の構文の格納先
		const auto CrossDirective =
		[&Syntax, &AddNeighbor](const NodeId Head, const bool IsAfter, const uint8_t Pass, std::vector<NodeId> &Heads) -> void {
			// ディレクティブでない構文の終了
			if(!BodyStructure::IsDirective(Syntax, Head)) return;
			// 枝の本体を通らずに先へ進む読みが在るか
			bool CanPass = true;
			if(Syntax.Is(Head, Role::PreprocBranch)) {
				const std::span<const NodeId> Children = Syntax.GetChildrenOf(Head);
				NodeId Body = NoNode, Alternative = NoNode;
				bool HasCond = false;
				for(size_t Idx = 0; Idx < Children.size(); ++Idx) {
					const NodeId Child = Children[IsAfter ? Idx : Children.size() - 1 - Idx];
					if(!Syntax.IsNamed(Child)) continue;
					if(BodyStructure::IsHeaderField(Syntax, Child)) HasCond = true;
					else if(Syntax.HasField(Child, ChildRole::Alternative)) Alternative = Child;
					else if(Body == NoNode) Body = Child;
				}
				if(Body != NoNode) Heads.push_back(Body);
				if(Alternative != NoNode) Heads.push_back(Alternative);
				// 本体の無い枝と，条件を持ち後続の枝の無い枝は，分岐の外の隣へ進む読みを持つ
				CanPass = Body == NoNode || HasCond && Alternative == NoNode;
			}
			// 枝の本体を必ず通る分岐を除く，隣の構文の収集
			if(CanPass) AddNeighbor(Head, IsAfter, Pass, Heads);
			// 終了
			return;
		};
		std::vector<NodeId> Heads; // エラーに接する構文の端の経路を辿る起点
		const std::string_view LineOpen = CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
		// 断片のエラー領域に接する構文とトークンは，方向毎に同じ端の経路を１度だけ辿って境界を保持
		// 境界の演算子の記号の外側の間隙は祖先の子の並びに在る為，間隙を記録する走査の前に全ての境界を確定
		// エラー領域のノードが無ければ辿る端が無い為，子の並びを調べない
		for(NodeId Id = 0; HasErrorNodes && Id < Sources.size(); ++Id) {
			const SyntaxNode &Node = Syntax.Nodes[Id];
			if(Sources[Id].NodeIdx == NoNode) continue;
			for(uint32_t Idx = 1; Idx < Node.Children.size(); ++Idx) {
				const NodeId Prev = Node.Children[Idx - 1], Next = Node.Children[Idx];
				for(const bool IsAfter : {false, true}) {
					const NodeId Zone = IsAfter ? Prev : Next;
					// エラー領域でない隣と，完全な単位のエラー領域は，境界として保たない
					if(!Syntax.IsErrorFragment(Zone)) continue;
					// 行の終わり迄と定まり後の行の構文と読みを共有しない物（記法に無い HTML 風コメントと，マークアップとして読む親のコメント・先頭でない `#!` の行の様に，行コメントでない字を行コメントへ換えて読んだ物）の後も，境界として保たない
					if(
						const TSNode ZoneNode = SrcNode(Sources[Zone], RecordedNodes, ExtraNodes);
						IsAfter && (
							SrcTree.Is(ZoneNode, Role::UnsupportedComment) ||
							SrcTree.Is(ZoneNode, Role::Comment) && SrcTree.GetView(ZoneNode).starts_with(LineOpen) &&
							!Syntax.Nodes[Zone].Lexeme.starts_with(LineOpen)
						)
					) continue;
					const uint8_t Direction = IsAfter ? 2 : 1;
					// プリプロセッサーディレクティブはトークンの並びに加わらず，エラーと其の先のトークンを隔てない為，ディレクティブを越えた構文の端の経路も辿る（整形仕様 5.4）
					Heads.assign(1, IsAfter ? Next : Prev);
					while(!Heads.empty()) {
						const NodeId Head = Heads.back();
						Heads.pop_back();
						// 既に辿った構文は其の先も辿り終えて居る
						if(Contexts[Head].ErrorBoundaryEdges & Direction) continue;
						CrossDirective(Head, IsAfter, Direction, Heads);
						NodeId Edge = Head;
						while(!(Contexts[Edge].ErrorBoundaryEdges & Direction)) {
							Contexts[Edge].ErrorBoundaryEdges |= Direction;
							Syntax.Nodes[Edge].Facts.IsErrorBoundaryToken = true;
							if(Syntax.Nodes[Edge].Children.empty()) break;
							Edge = IsAfter ? Syntax.Nodes[Edge].Children.front() : Syntax.Nodes[Edge].Children.back();
						}
						// 端の葉が演算子の記号か中置の演算子の名前なら，前置・後置・中置の結合はエラーを越えないと決まらず，其の式は保護領域の為，演算子の外側の間隙も原文の儘保つ（整形仕様 5.4）
						const std::string_view Lexeme = Syntax.Nodes[Edge].Lexeme;
						const NodeId Operation = Syntax.Nodes[Edge].Parent;
						const bool IsNamedOperator =
						Operation != NoNode && Syntax.Is(Operation, Role::NamedInfix) && Syntax.Nodes[Operation].Children.front() != Edge &&
						Syntax.Nodes[Operation].Children.back() != Edge;
						if(
							!Syntax.Nodes[Edge].Children.empty() || Lexeme.empty() || !IsNamedOperator && !std::ranges::all_of(
								Lexeme,
								[&Rules](const char Char) -> bool {
									// 演算子の融合に関わる字か，両側の空白で前置・後置・中置が決まる範囲の記号の点かの返戻
									return Rules.CanFuseOperatorChar(static_cast<unsigned char>(Char)) ||
									Rules.DoesInfixFuseWithPrefix && Rules.Operators.MemberAccess.find(Char) != std::string_view::npos;
								}
							)
						) continue;
						// 演算子を外側の端に持つ最も上の子（其の子と外側の兄弟の間隙が演算子の外側の間隙）
						// 各ノードの頭と尾の葉は１つずつの為，祖先を辿る長さの総和はノード数以下
						NodeId Outer = Edge;
						while(
							Syntax.Nodes[Outer].Parent != NoNode && (
								IsAfter ? Syntax.Nodes[Syntax.Nodes[Outer].Parent].Children.back() : Syntax.Nodes[Syntax.Nodes[Outer].Parent].Children.front()
							) == Outer
						) Outer = Syntax.Nodes[Outer].Parent;
						Contexts[Outer].ErrorOperatorEdges |= Direction;
					}
				}
			}
		}
		// パーサーが終端を補った位置
		std::vector<uint32_t> AddedEnds;
		if(HasBroken) for(uint32_t Idx = 1; Idx < SrcTree.GetRelationCount(); ++Idx) {
			const ParsedChild &Token = SrcTree.GetNodeAt(Idx);
			if(Token.IsMissing && Profile.GetKindOf(Token.Symbol).Roles.test(static_cast<size_t>(Role::StmtTerminatorToken))) {
				AddedEnds.push_back(Token.GetStart());
			}
		}
		std::ranges::sort(AddedEnds);
		// 終端を欠き得る構文（エラーを含む物，最上位の単位の間の保護本文，パーサーが終端を補った物，未展開のマクロの呼出の項目）かの判定
		const auto CanLackEnd = [&](const NodeId Id) -> bool {
			// 終端の有無を確定出来ない構文かの返戻
			return HasErrorAt(Id) || Syntax.Is(Id, Role::Error) || Syntax.Nodes[Id].Kind.Def == Reading.MacroItemKind ||
			std::ranges::binary_search(AddedEnds, Sources[Id].End);
		};
		// 終端を欠き得る構文の内 `;` で終わらない物の後の区切だけの文は，ディレクティブと，其の構文の本体と読み得るブロックを越えても，其の構文が要する終端かを確定出来ない為に除かない（整形仕様 5.4，6.2）
		// 直後の区切だけの文は，エラーを含む構文では後で前の境界と共に保ち，マクロの項目では其の項目へ付けて残す
		// 投影のノード数 N と補った終端の数 M に対し O(N log(M + 1))
		const bool HasOpenEnds = !Rules.CanOmitTrailingSemicolon && (HasBroken || Reading.MacroItemKind);
		for(NodeId Id = 0; HasOpenEnds && Id < Sources.size(); ++Id) {
			if(!CanLackEnd(Id)) continue;
			// 其の構文で終わる外側の構文（自身が起点に為る物を除く）迄進む
			NodeId Last = Id;
			for(
				NodeId Outer = Syntax.GetParentOf(Last);
				Outer != NoNode && Syntax.GetNextSibling(Last) == NoNode && !Syntax.Is(Outer, Role::PreprocBranch) && !CanLackEnd(Outer);
				Outer = Syntax.GetParentOf(Outer)
			) Last = Outer;
			// 起点に為る外側の構文と共に終わる構文は，其の外側の構文から辿る
			if(
				Syntax.GetNextSibling(Last) == NoNode && !Syntax.Is(Syntax.GetParentOf(Last), Role::PreprocBranch) ||
				Syntax.GetLastEdge(Id).Char == ';'
			) continue;
			const NodeId Adjacent = Syntax.GetNextSibling(Id);
			Heads.clear();
			AddNeighbor(Last, true, 4, Heads);
			while(!Heads.empty()) {
				const NodeId Head = Heads.back();
				Heads.pop_back();
				const bool IsEnd = Syntax.Is(Head, Role::EmptyStmt) || Syntax.IsTokenRole(Head, Role::StmtTerminatorToken);
				if(Head != Adjacent && Syntax.Is(Head, Role::EmptyStmt)) Syntax.Nodes[Head].Facts.IsErrorBoundaryToken = true;
				if(Contexts[Head].ErrorBoundaryEdges & 4) continue;
				Contexts[Head].ErrorBoundaryEdges |= 4;
				if(Syntax.IsBracedBody(Head)) AddNeighbor(Head, true, 4, Heads);
				else if(!IsEnd) CrossDirective(Head, true, 4, Heads);
				// 枝の終端の後の，条件分岐の対を成さないディレクティブ（`#else` 等）の先は，同じ構文の後続の枝である
				else if(
					const NodeId Next = Syntax.GetNextSibling(Head);
					BodyStructure::IsDirective(Syntax, Next) && !Syntax.Is(Next, Role::PreprocBranch)
				) Heads.push_back(Next);
			}
		}
		// 開きと閉じが別の構文に分れた括弧の対の直下の区切だけの文は，括弧の中のコードの区切で，文法が必要としない空の文と確定出来ない為に除かない（整形仕様 5.4，6.2）
		// 開きは原文の儘保つ構文に含まれ得る為，対と区切は投影前のパーサーの木から読む
		// パーサーの木のノード数 T，投影のノード数 N と区切の数 D に対し O(T + (N + D) log(D + 1))
		if(HasBroken) {
			std::vector<std::pair<uint32_t, size_t>> Opens; // 閉じを待つ開括弧の記録番号と，其の前に控えた区切の数
			std::vector<uint32_t> Held, Separators; // 閉じを待つ丸括弧・角括弧の直下の区切と，分れた対の直下の区切の位置
			const auto IsAt = [&](const uint32_t Idx, const Role Wanted) -> bool {
				// 記録の役割の有無の返戻
				return Profile.GetKindOf(SrcTree.GetNodeAt(Idx).Symbol).Roles.test(static_cast<size_t>(Wanted));
			};
			for(uint32_t Idx = 1; Idx < SrcTree.GetRelationCount(); ++Idx) {
				if(SrcTree.GetNodeAt(Idx).IsMissing) continue;
				const bool IsInGroup = !Opens.empty() && !IsAt(Opens.back().first, Role::OpeningBraceToken);
				if(IsAt(Idx, Role::StmtTerminatorToken)) {
					if(IsInGroup) Held.push_back(SrcTree.GetNodeAt(Idx).GetStart());
				} else if(IsAt(Idx, Role::OpeningParenToken) || IsAt(Idx, Role::OpeningBracketToken) || IsAt(Idx, Role::OpeningBraceToken)) {
					Opens.emplace_back(Idx, Held.size());
				} else if(IsAt(Idx, Role::ClosingBraceToken)) {
					// 本体を閉じる迄に閉じない括弧の控えの破棄
					bool IsClosed = false;
					while(!IsClosed && !Opens.empty()) {
						IsClosed = IsAt(Opens.back().first, Role::OpeningBraceToken);
						Held.resize(Opens.back().second);
						Opens.pop_back();
					}
				} else if(IsInGroup && (IsAt(Idx, Role::ClosingParenToken) || IsAt(Idx, Role::ClosingSquareToken))) {
					const auto [Open, First] = Opens.back();
					Opens.pop_back();
					const std::vector<::ParsedTree::NodeRelation> &Records = SrcTree.Syntax.Relations->Parents.Records;
					if(Records[Open].Parent != Records[Idx].Parent) {
						Separators.insert(Separators.end(), Held.begin() + static_cast<std::ptrdiff_t>(First), Held.end());
					}
					Held.resize(First);
				}
			}
			std::ranges::sort(Separators);
			for(NodeId Id = 0; !Separators.empty() && Id < Sources.size(); ++Id) {
				if(Syntax.Is(Id, Role::EmptyStmt) && std::ranges::binary_search(Separators, Sources[Id].Start)) {
					Syntax.Nodes[Id].Facts.IsErrorBoundaryToken = true;
				}
			}
		}
		const auto IsSplitAwait = [&Syntax, &Contexts](const NodeId Expr) -> bool {
			// 関数の外の待機式かの返戻
			return Expr != NoNode && Syntax.Is(Expr, Role::PrefixAwait) && !Contexts[Expr].IsInFunction;
		};
		// 構文の端のトークンがエラー領域に在るか
		// 構文の深さ D に対し O(D)
		// @param Unit 構文
		// @param IsTail 末尾の側の端か
		// @return 端のトークンがエラー領域に在れば `true`
		const auto IsErrorEdge = [&Syntax, &Contexts](NodeId Unit, const bool IsTail) -> bool {
			// 端のトークンへの降下
			while(!Syntax.Nodes[Unit].Children.empty()) {
				Unit = IsTail ? Syntax.Nodes[Unit].Children.back() : Syntax.Nodes[Unit].Children.front();
			}
			// 端のトークンがエラー領域に在るかの返戻
			return Contexts[Unit].IsInErrorZone;
		};
		// 直下のエラーが文末の区切を取り込み，終わりを確定出来ない構文かの判定
		// 直下の子とエラーの子の数 C，デコードデータの数 R に対し O(C + log(R + 1))
		// @param Unit 判定する構文
		// @return 直下のエラーが文末の区切を持つか，其の宣言を読み直した物なら `true`
		const auto HasAbsorbedStmtEnd = [&SrcTree](const TSNode Unit) -> bool {
			const LexemeRestoration *const Masked = SrcTree.GetRestorationAt(SrcTree.GetStart(Unit), SrcTree.GetEnd(Unit), true);
			// 読み直した宣言か，文末の区切を持つエラーの有無の返戻
			return Masked && Masked->HasMisreadEnd || std::ranges::any_of(
				SrcTree.GetChildrenOf(Unit),
				[&SrcTree](const ParsedChild &Part) -> bool {
					// 文末の区切を取り込んだエラーかの返戻
					return SrcTree.IsError(Part.Node) && std::ranges::any_of(
						SrcTree.GetChildrenAt(Part.Relation),
						[&SrcTree](const ParsedChild &Token) -> bool {
							// 文末の区切かの返戻
							return SrcTree.Is(Token.Node, Role::StmtTerminatorToken);
						}
					);
				}
			);
		};
		// 兄弟の間に，何方の構文にも含まない文の区切が在るかの判定
		// 間隙の長さ G，隠れたトークンの照会の費用 Q に対し O(G + Q)
		// @param Host 兄弟の親
		// @param Prev 前の兄弟
		// @param Next 次の兄弟
		// @return 文を終える隠れた区切が在れば `true`
		const auto HasStmtEndBetween = [&](const NodeId Host, const NodeId Prev, const NodeId Next) -> bool {
			const uint32_t From = Sources[Prev].End, To = Sources[Next].Start;
			// 区切の字の無い間隙の返戻
			if(From >= To || CodeText.substr(From, To - From).find(Rules.GetSpelling(Word::StmtEnd)) == std::string_view::npos) {
				return false;
			}
			const TSNode Owner = SrcNode(Sources[Host], RecordedNodes, ExtraNodes);
			// 文を終える区切の有無の返戻
			return std::ranges::any_of(
				HiddenTokens(SrcTree, From, To, Gaps),
				[&](const std::pair<uint32_t, uint32_t> &Range) -> bool {
					// 文を終える区切かの返戻
					return ClassifyHiddenText(SrcTree, Owner, Syntax.Nodes[Host].Facts.TokenSpacing, Range) == HiddenTextKind::StmtEnd;
				}
			);
		};
		// 兄弟の間に，空白だけの行が在るかの判定（コメントの行と区別する）
		// 間隙の長さ G に対し O(G)
		// @param Start 間隙の始点
		// @param End 間隙の終点
		// @return 空白だけの行が在れば `true`
		const auto HasBlankLine = [&SrcTree, &CodeText](const uint32_t Start, const uint32_t End) -> bool {
			std::optional<uint32_t> Break = SrcTree.FindLineBreak(Start, End);
			while(Break) {
				const uint32_t LineStart = *Break + 1;
				Break = SrcTree.FindLineBreak(LineStart, End);
				// 空白だけの行が在る事の返戻
				if(Break && CodeText.substr(LineStart, *Break - LineStart).find_first_not_of(" \t\r\f\v") == std::string_view::npos) {
					return true;
				}
			}
			// 空白だけの行が無い事の返戻
			return false;
		};
		// 宣言の修飾の語だけの文かの判定
		// 前に置いたアノテーションと正規化で除く値の括弧を除き，語又は語の並び（Kotlin の中置の呼出）と，語に続く実引数の並び（Swift）の全ての葉を先頭から確かめる
		// アノテーションと葉の数 N に対し O(N)
		// @param Stmt 文
		// @return 全ての語が後の宣言の修飾子に為り得るなら `true`
		const auto IsModifierRun = [&Syntax](const NodeId Stmt) -> bool {
			std::vector<NodeId> Pending{Stmt};
			while(!Pending.empty()) {
				const NodeId Cur = Pending.back();
				Pending.pop_back();
				if(Syntax.Is(Cur, Role::ValArgs)) {
					const NodeId Arg = Syntax.GetFirstEdge(Syntax.GetNamedChild(Cur, 0)).Leaf;
					// 修飾の語の唯一の実引数でない並びの返戻
					if(
						Syntax.GetNamedChildCount(Cur) != 1 || Arg != Syntax.GetLastEdge(Syntax.GetNamedChild(Cur, 0)).Leaf ||
						!Syntax.GetRules().DeclModifierArgs.contains(Syntax.GetLexemeOf(Arg))
					) return false;
					continue;
				}
				const size_t Count = Pending.size();
				for(const NodeId Child : Syntax.Nodes[Cur].Children | std::views::reverse) if(!Syntax.Is(Child, Role::Annotation)) {
					Pending.push_back(Child);
				}
				// 修飾の語でない語を持つ文の返戻
				if(
					Pending.size() == Count && !Syntax.Is(Cur, Role::OpeningParenToken) && !Syntax.Is(Cur, Role::ClosingParenToken) &&
					!Syntax.IsWord(Cur, Word::DeclModifier)
				) return false;
			}
			// 修飾の語だけの文の返戻
			return true;
		};
		// テキストの先頭の語の取得（先頭の語の長さ L に対し O(L)）
		const auto GetLeadWord = [](const std::string_view Text) -> std::string_view {
			return Text.substr(0, static_cast<size_t>(std::ranges::find_if_not(Text, IsWordChar) - Text.begin()));
		};
		// 保護本文が，先頭か条件のブロックの枝の先頭に `else` を持つかの判定（本文の長さ N に対し O(N)）
		const auto HasElseLead = [&Profile, &GetLeadWord](std::string_view Text) -> bool {
			for(bool IsBranchHead = true; !Text.empty();) {
				const std::string_view Line = Text.substr(0, Text.find('\n'));
				const size_t Start = Line.find_first_not_of(" \t\v\f\r");
				Text.remove_prefix(std::min(Line.size() + 1, Text.size()));
				if(Start == std::string_view::npos) continue;
				// 枝の先頭の `else` の返戻
				if(IsBranchHead && Profile.IsSpelling(GetLeadWord(Line.substr(Start)), Word::AlternateBranch)) return true;
				// ディレクティブの後のコメントの行は，枝の先頭の判定を変えない
				IsBranchHead = Line[Start] == '#' || IsBranchHead && (Line[Start] == '/' || Line[Start] == '*');
			}
			// 枝の先頭に無い事の返戻
			return false;
		};
		// 文の始まりと確定しない記号・語で始まり，前の文へ続き得る構文かの判定（整形仕様 2.1，5.4）
		// 前置の演算子と読めた記号と，記号で始まるリテラルは，文の始まりと確定する
		// 前後の空白で演算子の役割を決める言語では，後のトークンへ密着する記号も，改行の後では前置の演算子だけに読まれる（型引数を開き得る `<` を除く）
		// 始点の無い範囲の記号は，後の記号との融合を防ぐ空白を置くと，前の文の後では中置の演算子と読まれる為，確定しない
		// 先頭の語の長さ L と範囲の終点の先頭の深さ D に対し平均 O(L + D)
		// @param Prev 前の文
		// @param Unit 判定する構文
		// @return 前の文へ続き得れば `true`
		const auto CanContinuePrev =
		[&Sources, &Syntax, &Rules, &FirstLeaf, &GetLeadWord](const NodeId Prev, const NodeId Unit) -> bool {
			// 宣言の修飾語にも読める文脈依存の名前と，宣言に先立つ条件コンパイルの間の区切を保つ
			if(
				Syntax.Is(Unit, Role::HardLineDirective) && Syntax.Is(Prev, Role::SimpleName) && Syntax.Is(FirstLeaf[Prev], Role::Modifier)
			) return true;
			const SyntaxNode &Leaf = Syntax.Nodes[FirstLeaf[Unit]];
			const std::string_view Text = Leaf.Lexeme;
			const std::string_view Word = GetLeadWord(Text);
			// 中置の演算子の語かの返戻
			if(!Word.empty()) return Rules.OperatorPrec.contains(Word) && Rules.GetTokenDef(Word);
			// 始点の無い範囲の記号が，後の記号と融合するかの返戻
			if(Syntax.Is(Leaf.Parent, Role::RangeWithoutStart)) {
				return CanFuseAdjacentTokens(Syntax, FirstLeaf[Unit], Syntax.GetNextSibling(FirstLeaf[Unit]), false);
			}
			const NodeId After = Syntax.GetNextSibling(FirstLeaf[Unit]);
			// 前置の演算子と確定するか
			const bool IsPrefix = Syntax.Is(Leaf.Parent, Role::PrefixOperation) ||
			Rules.HasTightOperators && !Syntax.Is(FirstLeaf[Unit], Role::LessThanToken) && After != NoNode &&
			Sources[FirstLeaf[Unit]].End == Sources[After].Start;
			// 演算子の記号で始まる，保護本文か，前置の演算子と確定しないトークンかの返戻
			return !Text.empty() && Rules.CanFuseOperatorChar(static_cast<unsigned char>(Text.front())) && (
				Leaf.Facts.Has(ConstraintKind::Verbatim) && Leaf.Facts.Has(ConstraintKind::ContainsError) ||
				Rules.GetTokenDef(Text) && (!IsPrefix || Leaf.Facts.IsErrorBoundaryToken)
			);
		};
		// ノード毎の構文事実の記録
		// 参照の宣言子と，変数の名前の後の丸括弧に依る直接の初期化を持つ文法か
		const bool HasRefDeclarator = Reading.HasPreprocMacros && Profile.FindSymbolWithRole(Role::RefDeclarator);
		// `T (*name)` の宣言子とも読める，型の変換の呼出かの判定
		const auto IsPointerCast = [&Syntax](const NodeId Call) -> bool {
			const NodeId Args = Syntax.Is(Call, Role::CallExpr) ? Syntax.GetFieldChild(Call, ChildRole::Args) : NoNode;
			// 間接参照又は参照の演算１つだけを実引数とするかの返戻
			return Syntax.GetNamedChildCount(Args) == 1 && Syntax.Is(Syntax.GetNamedChild(Args, 0), Role::AddressOperation);
		};
		// 直接の初期化の実引数の並び毎の，括弧を外すと全ての実引数を関数の宣言の仮引数と読めるか（整形仕様 6.4.1 の型と式の曖昧さ）
		// 仮引数は，値と確定しない名前（型）と，型の後に `*`，`&`，`&&` と宣言子の形の式を続ける物，其れ等の添字・呼出・代入（配列，関数，既定値）とする
		// 宣言子の位置の括弧は仮引数の並びとも読み（名前の無い関数），其の他の位置に残る括弧（マクロでないと確定しない名前，カンマで並べる式を囲む物）は仮引数と読まない
		// 並びのノード数 N と名前の照会の費用 Q に対し最初の照会で O(N Q)，再照会は期待値 O(1)
		std::unordered_map<NodeId, bool> ParamLists;
		const auto CanBeParams = [&Syntax, &SrcTree, &Sources, &ParamLists, &IsPointerCast](const NodeId List) -> bool {
			const auto [Found, IsAdded] = ParamLists.try_emplace(List, true);
			// 判定済の並びの結果の返戻
			if(!IsAdded) return Found->second;
			// 照合する式と，宣言子の位置に在るか
			std::vector<std::pair<NodeId, bool>> Pending{
				{List, !Syntax.Is(List, Role::ArgSeq) && !Syntax.Is(List, Role::DeclaratorBinary)}
			};
			while(Found->second && !Pending.empty()) {
				const auto [Part, IsDeclarator] = Pending.back();
				Pending.pop_back();
				if(Syntax.Is(Part, Role::ArgSeq) || Syntax.Is(Part, Role::CommaExpr)) {
					for(const NodeId Item : Syntax.Nodes[Part].Children) if(Syntax.IsNamed(Item) && !Syntax.Is(Item, Role::Comment)) {
						Pending.emplace_back(Item, false);
					}
				} else if(Syntax.Is(Part, Role::CallExpr)) {
					Pending.emplace_back(Syntax.GetFieldChild(Part, ChildRole::Function), IsDeclarator);
					// 型の変換の実引数は，宣言子の位置として照合する
					const NodeId Args = Syntax.GetFieldChild(Part, ChildRole::Args);
					const bool IsPointer = !IsDeclarator && IsPointerCast(Part);
					Pending.emplace_back(IsPointer ? Syntax.GetNamedChild(Args, 0) : Args, IsPointer);
				} else if(Syntax.Is(Part, Role::MacroGuardedParens)) {
					const NodeId Inner = Syntax.GetNamedChild(Part, 0);
					Found->second = IsDeclarator || !Syntax.Is(Inner, Role::CommaExpr) &&
					(!Syntax.Is(Inner, Role::Identifier) || SrcTree.IsNonMacroName(Syntax.Nodes[Inner].Lexeme, Sources[Inner].Start));
					Pending.emplace_back(
						Inner,
						IsDeclarator && !Syntax.Is(Inner, Role::DeclaratorBinary) && !Syntax.Is(Inner, Role::AssignmentOperation) &&
						!Syntax.Is(Inner, Role::CommaExpr)
					);
				} else if(Syntax.Is(Part, Role::SubscriptExprNode) || IsDeclarator && Syntax.Is(Part, Role::AddressOperation)) {
					Pending.emplace_back(Syntax.GetNamedChild(Part, 0), IsDeclarator);
				} else if(IsDeclarator) Found->second = Syntax.Is(Part, Role::Identifier);
				else if(Syntax.Is(Part, Role::AssignmentOperation)) {
					// 既定値は単純代入の記号に限る
					Found->second = Syntax.IsTokenRole(Syntax.GetFieldChild(Part, ChildRole::Operator), Role::AssignmentToken);
					Pending.emplace_back(Syntax.GetFieldChild(Part, ChildRole::Left), false);
				} else if(Syntax.Is(Part, Role::DeclaratorBinary)) {
					NodeId Type = Syntax.GetFieldChild(Part, ChildRole::Left);
					while(Syntax.Is(Type, Role::MacroGuardedParens)) Type = Syntax.GetNamedChild(Type, 0);
					const NodeId Operator = Syntax.GetFieldChild(Part, ChildRole::Operator);
					Found->second = Syntax.Is(Type, Role::DeclaratorCallee) && Syntax.IsTokenRole(Operator, Role::DeclaratorOperator) &&
					!Syntax.IsTokenRole(Operator, Role::AngleConflictToken);
					Pending.emplace_back(Syntax.GetFieldChild(Part, ChildRole::Left), false);
					Pending.emplace_back(Syntax.GetFieldChild(Part, ChildRole::Right), true);
				} else {
					Found->second = Syntax.Is(Part, Role::DeclaratorCallee) &&
					!(Syntax.Is(Part, Role::Identifier) && SrcTree.IsDeclaredName(Syntax.Nodes[Part].Lexeme, Sources[Part].Start));
				}
			}
			// 仮引数の並びと読めるかの返戻
			return Found->second;
		};
		// 式が，本体を従えるマクロの呼出の最初の実引数かの判定関数
		// 呼出だけを包む構文の深さ D に対し O(D)
		const auto IsMacroHeadArg = [&Syntax](const NodeId Arg) -> bool {
			const NodeId Args = Syntax.GetParentOf(Arg);
			// 実引数の並びの先頭に無い式の返戻
			if(!Syntax.Is(Args, Role::ArgSeq) || Syntax.GetNamedChild(Args, 0) != Arg) return false;
			NodeId Head = Syntax.GetParentOf(Args), Item = Syntax.GetParentOf(Head);
			while(Item != NoNode && !Syntax.Is(Item, Role::MacroCall) && Syntax.GetNamedChildCount(Item) == 1) {
				Head = Item;
				Item = Syntax.GetParentOf(Head);
			}
			// 後に本体の続く見出かの返戻
			return Syntax.Is(Item, Role::MacroCall) && Syntax.GetNextSibling(Head) != NoNode;
		};
		std::unordered_set<NodeId> ClimbedBranches, MarkedBlocks; // 離れた `else` から前の文を遡った枝と，各枝の最後の文を記録した条件のブロック
		std::unordered_set<NodeId> ClimbedLoops, ClimbedBodies; // 見出を枝で選ぶ構文から，末尾の本体を探して辿ったループと，枝で選ぶ本体から辿った外側の構文
		std::unordered_map<NodeId, bool> ElseLeads; // 文の先頭から並ぶマクロの名前毎の，展開が `else` で始まるか
		for(NodeId Id = 0; Id < Sources.size(); ++Id) {
			SyntaxNode &Node = Syntax.Nodes[Id];
			const TSNode Src = SrcNode(Sources[Id], RecordedNodes, ExtraNodes);
			// 隠れたトークンは読違も子の境界も持たない
			if(Sources[Id].NodeIdx == NoNode) continue;
			const RoleSet &SrcRoles = SrcTree.GetProfile().GetKindOf(Symbols[Id]).Roles, &Roles = Node.Kind.Def->Roles;
			const auto Has = [&Roles](const Role Wanted) -> bool {
				// 此のノードの確定済の役割の返戻
				return Roles.test(static_cast<size_t>(Wanted));
			};
			// 連続する枝の最外の親だけを構文の照会に使用
			if(Has(Role::PreprocBranch)) {
				Node.Facts.EditExtra().BranchRoot =
				Syntax.Is(Node.Parent, Role::PreprocBranch) ? Syntax.GetNode(Node.Parent).Facts.GetExtra().BranchRoot : Id;
			}
			Node.Facts.DoesDiscardBinding =
			Syntax.IsWord(Id, Word::DiscardName) && (Has(Role::Identifier) || Syntax.GetBindingSyntax(Id) == BindingSyntax::Name);
			Node.Facts.CanReassignExistingBinding = Has(Role::ReassigningShortDecl);
			// 区切の無い実引数で除算と紛れる正規表現の開始トークンの記録
			if(Has(Role::Regex)) {
				if(
					const std::string_view Text = SrcTree.GetView(Src);
					Text.size() > 1 && Profile.IsSpelling(Text.substr(0, 1), Word::RegexDelimiter) &&
					std::isspace(static_cast<unsigned char>(Text[1]))
				) Syntax.Nodes[FirstLeaf[Id]].Facts.Add(ConstraintKind::NeedsArgParens);
			}
			if(HasErrorAt(Id)) Node.Facts.Add(ConstraintKind::ContainsError);
			// フィールドを持たない中置演算の左の項に続く子（否定の `!` と語に分かれる `!is` / `!in` は語）を，共通の演算子の役割へ投影する（行分割の候補は此の役割から作る）
			if((Has(Role::NamedInfix) || Has(Role::UnfieldedOperator)) && !HasErrorAt(Id) && Node.Children.size() > 2) {
				Syntax.Nodes[Node.Children[Syntax.Is(Node.Children[1], Role::ExclamationToken) ? 2 : 1]].Fields |=
				Syntax.GetFieldBit(ChildRole::Operator);
			}
			const bool IsAmbiguousDecl = SrcRoles.test(static_cast<size_t>(Role::PotentialExprDecl)) && SrcTree.IsAmbiguousDecl(Src);
			const bool IsInAmbiguousPart = Node.Parent != NoNode && Contexts[Node.Parent].IsInAmbiguousDeclarator && (
				Syntax.HasField(Id, ChildRole::Declarator) || Has(Role::ParenthesizedDeclarator) || Has(Role::PtrDeclarator) ||
				Has(Role::RefDeclarator) || Has(Role::FunctionDeclarator) || Has(Role::OptionalVoidParam) ||
				Has(Role::ParamDecl) && Contexts[Node.Parent].HasAmbiguousParams
			);
			// 名前を直に宣言する関数の仮引数の並びは，変数の直接の初期化の実引数とも読める（`void` の変数は無い）
			const NodeId Function = HasRefDeclarator && Has(Role::OptionalVoidParam) ? Node.Parent : NoNode;
			const NodeId Declared = Function == NoNode ? NoNode : Syntax.Nodes[Function].Parent;
			const NodeId ResultType = Syntax.Is(Declared, Role::PotentialExprDecl) && Syntax.GetChildCount(Function) == 2 &&
			Syntax.Is(Syntax.GetChild(Function, 0), Role::Identifier) ? Syntax.GetFieldChild(Declared, ChildRole::Type) : NoNode; // 名前と並びの２子
			Contexts[Id].HasAmbiguousParams = IsInAmbiguousPart && Contexts[Node.Parent].HasAmbiguousParams ||
			Has(Role::OptionalVoidParam) && (IsInAmbiguousPart || ResultType != NoNode && !Syntax.IsWord(ResultType, Word::VoidType)) &&
			SrcTree.CanReadParamsAsArgs(Src);
			Contexts[Id].IsInAmbiguousDeclarator =
			IsAmbiguousDecl || IsInAmbiguousPart || Contexts[Id].HasAmbiguousParams || Has(Role::MacroCall);
			if(IsAmbiguousDecl || Has(Role::OptionalVoidParam) && Contexts[Id].IsInAmbiguousDeclarator) {
				Node.Facts.Add(ConstraintKind::AmbiguousDecl);
			}
			// 型の名前だけを前に置くと，呼出又は関数の宣言子と読まれる括弧で始まる宣言子（整形仕様 6.7）
			if(Reading.HasPreprocMacros && Has(Role::ParenthesizedDeclarator)) {
				NodeId Declarator = Id;
				while(
					Syntax.IsAny(Syntax.GetParentOf(Declarator), {Role::ArrayDeclarator, Role::FunctionDeclarator, Role::InitDeclarator}) &&
					!Syntax.GetNode(Declarator).Idx
				) Declarator = Syntax.GetParentOf(Declarator);
				const NodeId Decl = Syntax.GetParentOf(Declarator), Type = Syntax.GetFieldChild(Decl, ChildRole::Type);
				if(Syntax.IsAny(Type, {Role::TypeName, Role::QualifiedIdentifier, Role::TemplateInstantiationType})) {
					// メンバーでは名前だけを囲む括弧が仮引数の並びと読まれ，他の宣言では指定子も入力の型の宣言も無い時に呼出と読まれる
					const bool IsMisreadMember = Syntax.Is(Decl, Role::FieldDef) && Syntax.Is(Syntax.GetNamedChild(Id, 0), Role::FieldName) &&
					(Declarator == Id || Syntax.Is(Node.Parent, Role::FunctionDeclarator));
					// 実引数と読めない仮引数を持つ物と，全ての仮引数が型と確定した名前で始まる関数へのポインターは，単独でも宣言と読まれる
					const NodeId Params = Syntax.Is(Node.Parent, Role::FunctionDeclarator) ?
					Syntax.GetFirstNamedChildWithRole(Node.Parent, Role::DeclaratorParams) :
					NoNode;
					bool HasCertainParam = false;
					bool AreTypesKnown = Syntax.GetNamedChild(Params, 0) != NoNode && !Syntax.Is(Syntax.GetNamedChild(Id, 0), Role::Identifier);
					for(const NodeId Param : Syntax.GetChildrenOf(Params)) {
						if(!Syntax.IsNamed(Param)) continue;
						const NodeId ParamType = Syntax.GetFieldChild(Param, ChildRole::Type);
						NodeId Name = Syntax.GetFieldChild(Param, ChildRole::Declarator);
						while(Syntax.Is(Name, Role::ArrayDeclarator)) Name = Syntax.GetFieldChild(Name, ChildRole::Declarator);
						// 型の前の指定子，型の直後の名前と名前の無いポインター，名前でない型は式の構文に無い（組込型の語だけの仮引数は，C の文法が名前と読む）
						const bool IsName = Syntax.IsAny(ParamType, {Role::TypeName, Role::QualifiedIdentifier});
						HasCertainParam = HasCertainParam || ParamType != NoNode && !Syntax.Is(ParamType, Role::TemplateInstantiationType) && (
							Syntax.GetChild(Param, 0) != ParamType || Syntax.IsAny(Name, {Role::Identifier, Role::AbstractPtr}) ||
							!IsName && (Name != NoNode || !Syntax.Is(ParamType, Role::PrimitiveType))
						);
						while(Syntax.Is(Name, Role::PtrDeclarator)) Name = Syntax.GetFieldChild(Name, ChildRole::Declarator);
						AreTypesKnown = AreTypesKnown && IsName && Syntax.GetChildCount(Param) < 3 &&
						(Syntax.GetChildCount(Param) == 1 || Syntax.Is(Name, Role::Identifier)) &&
						SrcTree.IsKnownTypeName(SrcNode(Sources[ParamType], RecordedNodes, ExtraNodes));
					}
					const bool IsMisreadCall =
					!HasCertainParam && !AreTypesKnown && Syntax.Is(Decl, Role::PotentialExprDecl) && Syntax.GetChild(Decl, 0) == Type &&
					Syntax.HasField(Syntax.GetChild(Decl, 1), ChildRole::Declarator) && !(
						Syntax.Is(Type, Role::TypeName) &&
						SrcTree.IsDeclaredTypeName(SrcTree.GetView(SrcNode(Sources[Type], RecordedNodes, ExtraNodes)), Sources[Type].Start)
					);
					if(IsMisreadMember || IsMisreadCall) Syntax.Nodes[Declarator].Facts.Add(ConstraintKind::AmbiguousDecl);
				}
			}
			if(Contexts[Id].IsUnbrokenNamePart || Has(Role::SpacelessTypeName)) Node.Facts.Add(ConstraintKind::NoOptionalBreak);
			// 取込の条件は，全体を成す関数・セレクターの問合せの後と，括弧で囲む否定の後へ改行を挟めない（行分割仕様 1.3）
			if(
				Contexts[Id].IsInImportCond &&
				(Has(Role::UnaryOperation) || (Has(Role::CallExpr) || Has(Role::SelectorList)) && Syntax.Is(Node.Parent, Role::CallArgs)) &&
				Syntax.GetPrevNamedSibling(Id) == NoNode && Syntax.GetNextNamedSibling(Id) == NoNode
			) Syntax.Nodes[Node.Parent].Facts.Add(ConstraintKind::NoOptionalBreak);
			// 文へ展開するマクロの呼出の文
			if(Reading.HasPreprocMacros && SrcRoles.test(static_cast<size_t>(Role::ExprStmt)) && SrcTree.IsStmtMacroCall(Src)) {
				Node.Facts.Add(ConstraintKind::StmtMacro);
			}
			// 宣言の型の宣言子の記号又は文へ展開するマクロと，展開の見えないマクロの型指定
			if(Reading.HasPreprocMacros && Node.Parent != NoNode && Syntax.Is(Node.Parent, Role::Decl)) {
				const std::vector<uint32_t>::const_iterator Use =
				std::lower_bound(DeclaratorMacroUses.begin(), DeclaratorMacroUses.end(), SrcTree.GetStart(Src));
				const NodeId Name = Has(Role::MacroTypeSpec) ? Syntax.GetFieldChild(Id, ChildRole::Name) : NoNode;
				if(
					Use != DeclaratorMacroUses.end() && *Use < SrcTree.GetEnd(Src) || Name != NoNode && !Syntax.IsWord(Name, Word::TypeOperator) &&
					!SrcTree.HasMacroBinding(SrcTree.GetView(SrcNode(Sources[Name], RecordedNodes, ExtraNodes)), Sources[Name].Start)
				) Node.Facts.Add(ConstraintKind::DeclaratorMacro);
			}
			// 後の原文をデータとして読む PHP の `__halt_compiler` の文（関数名の大文字小文字を区別しない）
			if(Reading.HasHaltedData && ParseAdapter::IsHaltCall(SrcTree, Src)) Node.Facts.Add(ConstraintKind::EndsCode);
			// 前処理の条件のブロックを挟み，パーサーが前の `if` へ繋げなかった `else`（枝の先頭又はブロックの後の節・名前と，宣言・式の文・エラー領域の先頭と読まれた物，処理系は前の `if` へ繋げる，C# の前処理も同じ）
			// 展開が `else` で始まるマクロの使用と，枝の先頭に `else` を持つ保護本文も，前の `if` へ繋がる
			const bool IsStmtUnit = Has(Role::Decl) || Has(Role::ExprStmt) || Has(Role::Error) || Has(Role::MacroCall) ||
			Reading.HasPreprocMacros && Has(Role::FunctionScope);
			// 先頭から並ぶマクロの名前と呼出の何れかが，`else` で始まるかの判定（文の途中で終わる展開は，後の文へ続く）
			const auto HasElseMacro = [&](NodeId Leaf) -> bool {
				std::string Text;
				std::vector<NodeId> Passed;
				size_t Depth = 0;
				bool IsFound = false;
				while(Leaf != NoNode) {
					// 保護した本文と，実引数を其の儘保つ呼出の先頭も，通常のトークンと同じ位置の呼出として調べる
					const std::string_view Lexeme = Syntax.Nodes[Leaf].Lexeme, Name = GetLeadWord(Lexeme);
					const uint32_t Use = Sources[Leaf].Start;
					if(!Depth && !Name.empty()) {
						// 前の文から既に調べた名前
						if(const std::unordered_map<NodeId, bool>::const_iterator Known = ElseLeads.find(Leaf); Known != ElseLeads.end()) {
							IsFound = Known->second;
							break;
						}
						// 定義又は実引数から先頭へ届いた `else`
						if(SrcTree.HasMacroProp(Name, Use, ::ParsedTree::MacroProp::Else)) {
							IsFound = true;
							break;
						}
					}
					Text.append(Lexeme).push_back(' ');
					if(Lexeme == "(" && !Passed.empty()) ++Depth;
					else if(Lexeme == ")" && Depth) --Depth;
					else if(!Depth && !Lexeme.empty()) {
						// 先頭の語とマクロの名前でないトークンで，調べる並びを終える（補った空のトークンは越える）
						if(Name.empty() || !Passed.empty() && !SrcTree.HasMacroBinding(Name, Use)) break;
						Passed.push_back(Leaf);
					}
					NodeId Next = Leaf;
					while(Next != NoNode && Syntax.GetNextSibling(Next) == NoNode) Next = Syntax.Nodes[Next].Parent;
					Leaf = Next == NoNode ? NoNode : FirstLeaf[Syntax.GetNextSibling(Next)];
				}
				IsFound = IsFound || !Passed.empty() && SrcTree.HasElseLead(Text, Sources[Passed.front()].Start);
				for(const NodeId Name : Passed) ElseLeads.emplace(Name, IsFound);
				// `else` で始まるかの返戻
				return IsFound;
			};
			const bool IsProtectedError = Node.Facts.Has(ConstraintKind::Verbatim) && Node.Facts.Has(ConstraintKind::ContainsError);
			// 節とディレクティブの間の空のマクロの使用を除いた前の兄弟がディレクティブかの判定
			const auto IsAfterDirective = [&Syntax, Id] -> bool {
				NodeId Prev = Syntax.GetPrevNamedSibling(Id);
				while(Syntax.Is(Prev, Role::Modifier)) Prev = Syntax.GetPrevNamedSibling(Prev);
				// ディレクティブに続く節かの返戻
				return Syntax.Is(Prev, Role::Preproc);
			};
			if(
				(Syntax.IsWord(FirstLeaf[Id], Word::AlternateBranch) || Syntax.Is(FirstLeaf[Id], Role::ElseKeyword)) &&
				(IsStmtUnit || Syntax.Is(Node.Parent, Role::PreprocBranch) || Syntax.Is(Node.Parent, Role::MacroCall) || IsAfterDirective()) ||
				Reading.HasPreprocMacros && (IsStmtUnit || IsProtectedError) && HasElseMacro(FirstLeaf[Id]) ||
				IsProtectedError && HasElseLead(Node.Lexeme)
			) {
				// 前の `if` の節である宣言は，隣の宣言と１つの文に纏めない（整形仕様 2.1）
				Node.Facts.Add(ConstraintKind::AmbiguousDecl);
				std::vector<NodeId> Befores; // `else` の前の文と条件のブロックの内，未だ記録して居ない物
				// 見出を条件のブロックで選ぶ文の，何れかの枝の見出が，後の `else` の所属し得る `if` で終わるかの判定
				const auto HasOpenHead = [&Syntax](const NodeId Stmt) -> bool {
					NodeId Branch = Syntax.GetFirstContentChild(Stmt);
					// 見出を選ばない文の返戻
					if(!Syntax.Is(Branch, Role::PreprocBranch)) return false;
					while(Branch != NoNode) {
						const NodeId Next = Syntax.GetFieldChild(Branch, ChildRole::Alternative);
						NodeId Part = Next == NoNode ? Syntax.GetLastNamedChild(Branch) : Syntax.GetPrevNamedSibling(Next);
						while(Part != NoNode && !Syntax.IsBracedBody(Part)) {
							// `else` の無い `if` で終わる見出の返戻
							if(Syntax.Is(Part, Role::If) && Syntax.GetFieldChild(Part, ChildRole::Alternative) == NoNode) return true;
							Part = Syntax.GetLastNamedChild(Part);
						}
						Branch = Next;
					}
					// `else` の所属しない見出の返戻
					return false;
				};
				// 後に `else` が続く文の，`else` の所属する分岐（波括弧の無い末尾の本体に在る最も内側の `else` の無い `if`）と，其れを末尾の本体に持つ構文の記録
				const auto MarkHost = [&Syntax, &Befores, &HasOpenHead, &ClimbedBodies](const NodeId Stmt) -> void {
					// 分岐の真枝の後のブロックと，真枝を持つ枝を分岐の中に読む文法では，其の分岐から辿る
					const NodeId Up = Syntax.GetConstructOf(Syntax.GetParentOf(Stmt));
					std::vector<NodeId> Tails;
					if(Syntax.Is(Up, Role::If) && Syntax.IsIfConsequence(Stmt)) Tails.push_back(Up);
					// 所属する分岐迄の構文の数（既に `else` を持つ分岐は所属しない）
					size_t Host = !Tails.empty() && Syntax.GetFieldChild(Up, ChildRole::Alternative) == NoNode;
					for(NodeId Tail = Stmt; Tail != NoNode;) {
						Tails.push_back(Tail);
						// 本体を従えるマクロの見出は，開いた `if` で終わり得る
						if(
							Syntax.Is(Tail, Role::If) && Syntax.GetFieldChild(Tail, ChildRole::Alternative) == NoNode ||
							Syntax.Is(Tail, Role::MacroCall) && Syntax.GetNamedChildCount(Tail) > 1 || HasOpenHead(Tail)
						) Host = Tails.size();
						// 波括弧で終わる本体は，中の開いた `if` を `else` から隔てる
						if(Syntax.IsBracedBody(Tail)) {
							Syntax.Nodes[Tail].Facts.EditExtra().HasDetachedElse = true;
							break;
						}
						const std::span<const NodeId> Children = Syntax.GetChildrenOf(Tail);
						Tail = Children.empty() ? NoNode : Children.back();
						// 末尾の条件のブロックは，枝の最後の文を別に記録し，前の文へ越える
						for(; Syntax.Is(Tail, Role::PreprocBranch); Tail = Syntax.GetPrevNamedSibling(Tail)) Befores.push_back(Tail);
					}
					// 所属する分岐の無い文の終了
					if(!Host) return;
					Syntax.Nodes[Tails[Host - 1]].Facts.EditExtra().HasDetachedElse = true;
					for(size_t Idx = 0; Idx + 1 < Host; ++Idx) {
						const NodeId Outer = Tails[Idx], Next = Tails[Idx + 1];
						// 波括弧を付けない `else if` の連鎖の読飛し
						if(
							Syntax.Is(Next, Role::ElseClause) ||
							Syntax.Is(Next, Role::If) && (Syntax.Is(Outer, Role::ElseClause) || Syntax.GetFieldChild(Outer, ChildRole::Alternative) == Next)
						) continue;
						Syntax.Nodes[Outer].Facts.Add(ConstraintKind::DetachedElse);
					}
					// 本体を選ぶ枝の中の分岐から，波括弧の無い本体を外側へ辿る
					NodeId Body = Stmt;
					while(Syntax.Is(Syntax.Nodes[Body].Parent, Role::PreprocBranch)) Body = Syntax.Nodes[Body].Parent;
					if(Body != Stmt) {
						for(NodeId Outer = Syntax.Nodes[Body].Parent; Outer != NoNode; Body = Outer, Outer = Syntax.Nodes[Outer].Parent) {
							if(Syntax.GetIfConsequence(Outer) != Body && Syntax.GetFieldChild(Outer, ChildRole::Alternative) != Body) break;
							if(!ClimbedBodies.insert(Outer).second) break;
							if(!Syntax.Is(Body, Role::ElseClause)) Syntax.Nodes[Outer].Facts.Add(ConstraintKind::DetachedElse);
						}
					}
					// 終了
					return;
				};
				// 枝の条件・名前でない文かの判定
				const auto IsBranchStmt = [&Syntax](const NodeId Branch, const NodeId Child) -> bool {
					// 枝の見出の外の子かの返戻
					return Child != NoNode && Syntax.GetFieldChild(Branch, ChildRole::Cond) != Child &&
					Syntax.GetFieldChild(Branch, ChildRole::Name) != Child;
				};
				// 前の文の取得（枝の最初の文と後続の枝からは，前の枝の文でなく条件のブロックの前へ遡り，遡った枝は再び遡らない）
				const auto GetBefore = [&](NodeId Anchor) -> NodeId {
					while(Anchor != NoNode) {
						const NodeId Up = Syntax.Nodes[Anchor].Parent, Prev = Syntax.GetPrevNamedSibling(Anchor);
						// 空のマクロの使用で始まる文は，其の使用でなく文の前へ遡る
						if(
							Prev != NoNode && FirstLeaf[Up] == Prev && !Syntax.Is(Up, Role::StmtHost) && !Syntax.Is(Up, Role::PreprocBranch) &&
							SrcTree.HasMacroBinding(GetLeadWord(Syntax.Nodes[Prev].Lexeme), Sources[Prev].Start)
						) {
							Anchor = Up;
							continue;
						}
						// 枝の外の前の文と，同じ枝の前の文の返戻
						// 条件のブロックで始まる文は，其の文の前へ遡る
						if(
							!Syntax.Is(Up, Role::PreprocBranch) ?
							Prev != NoNode || Up == NoNode || FirstLeaf[Up] != FirstLeaf[Anchor] :
							Syntax.GetFieldChild(Up, ChildRole::Alternative) != Anchor && IsBranchStmt(Up, Prev)
						) return Prev;
						Anchor = ClimbedBranches.insert(Up).second ? Up : NoNode;
					}
					// 前の文の無い事と，前の文を記録済の事の返戻
					return NoNode;
				};
				// `else` の前の文の記録（ディレクティブと空のマクロの使用の前へ遡り，条件のブロックでは各枝の最後の文も記録する）
				for(Befores.push_back(GetBefore(Id)); !Befores.empty();) {
					const NodeId Before = Befores.back();
					Befores.pop_back();
					if(!Syntax.Is(Before, Role::Preproc) && !Syntax.Is(Before, Role::Modifier)) {
						MarkHost(Before);
						continue;
					}
					if(!MarkedBlocks.insert(Before).second) continue;
					Befores.push_back(GetBefore(Before));
					for(NodeId Branch = Before; Syntax.Is(Branch, Role::PreprocBranch);) {
						const NodeId Next = Syntax.GetFieldChild(Branch, ChildRole::Alternative);
						const NodeId Last = Next == NoNode ? Syntax.GetLastNamedChild(Branch) : Syntax.GetPrevNamedSibling(Next);
						if(IsBranchStmt(Branch, Last)) Befores.push_back(Last);
						Branch = Next;
					}
				}
			}
			// 枝毎に文の終わりが異なり得る本体を包む構文の記録（整形仕様 6.5.1）
			const auto ProtectOuter = [&Syntax](NodeId Body) -> void {
				for(NodeId Up = Syntax.GetParentOf(Body); Up != NoNode; Body = Up, Up = Syntax.GetParentOf(Up)) {
					if(Syntax.IsBracedBody(Up) && Syntax.GetContentChildCount(Up) == 1) continue;
					if(Syntax.GetIfConsequence(Up) != Body && Syntax.GetFieldChild(Up, ChildRole::Alternative) != Body) break;
					// 他方の枝の本体に及ばない様に，構文でなく本体へ記録する
					SyntaxFacts &Facts = Syntax.Nodes[Body].Facts;
					if(Syntax.IsBracedBody(Body) ? Facts.Has(ConstraintKind::DetachedElse) : Facts.GetExtra().IsDetachedBody) break;
					if(Syntax.IsBracedBody(Body)) Facts.Add(ConstraintKind::DetachedElse);
					else Facts.EditExtra().IsDetachedBody = true;
				}
				// 終了
				return;
			};
			// 真枝の直後の条件区間が選ぶ `else` は，真枝の末尾の開いた `if` へ結び得る
			if(
				const NodeId Owner = Node.Parent;
				Has(Role::PreprocBranch) && Syntax.Is(Owner, Role::If) && Syntax.GetIfConsequence(Owner) != NoNode &&
				Syntax.GetPrevSibling(Id) == Syntax.GetIfConsequence(Owner)
			) {
				Syntax.Nodes[Owner].Facts.EditExtra().HasDetachedElse = true;
				// 条件区間の後の偽枝と，`else` の節に含まれない枝の文は，構成に依って分岐の外の文に為る
				bool HasOuterStmt = Syntax.GetFieldChild(Owner, ChildRole::Alternative) != NoNode;
				for(NodeId Branch = Id; !HasOuterStmt && Branch != NoNode;) {
					const NodeId Next = Syntax.GetFieldChild(Branch, ChildRole::Alternative);
					size_t Stmts = 0, Clauses = 0;
					for(const NodeId Child : Syntax.Nodes[Branch].Children) {
						if(Syntax.Is(Child, Role::ElseKeyword)) ++Clauses;
						else if(
							Syntax.IsNamed(Child) && Child != Next && Syntax.GetFieldChild(Branch, ChildRole::Cond) != Child &&
							Syntax.GetFieldChild(Branch, ChildRole::Name) != Child
						) ++Stmts;
					}
					HasOuterStmt = Stmts > Clauses;
					Branch = Next;
				}
				if(HasOuterStmt) ProtectOuter(Owner);
			}
			// 並びの条件区間は，選んだ枝のトークンを前後の要素と１つの式に繋げ得る為，境界に接する括弧を保つ（整形仕様 2.1）
			if(
				Has(Role::PreprocBranch) && Node.Parent != NoNode && !Syntax.Is(Node.Parent, Role::PreprocBranch) &&
				!Syntax.Is(Node.Parent, Role::StmtHost)
			) {
				// 式の途中に為り得る，要素の並びの端でも区切でもない部品かの判定
				const auto IsOpenPart = [&Syntax](const NodeId Part) -> bool {
					// 部品の種類に依る判定結果の返戻
					return Part != NoNode && !Syntax.IsTokenRole(Part, Role::CommaToken) && !Syntax.IsTokenRole(Part, Role::OpeningBracketLead) &&
					!Syntax.IsTokenRole(Part, Role::ClosingBracketLead);
				};
				// 部品の端に接する最も外側の括弧の保護
				const auto ProtectEdge = [&Syntax](NodeId Part, const bool IsEnd) -> void {
					while(Part != NoNode && !Syntax.Is(Part, Role::ValParens)) {
						const std::span<const NodeId> Parts = Syntax.Nodes[Part].Children;
						Part = Parts.empty() ? NoNode : IsEnd ? Parts.back() : Parts.front();
					}
					if(Part != NoNode) Syntax.Nodes[Part].Facts.Add(ConstraintKind::ReadingSensitiveParen);
					// 終了
					return;
				};
				const NodeId Before = Syntax.GetPrevSibling(Id), After = Syntax.GetNextSibling(Id);
				const bool IsOpenBefore = IsOpenPart(Before), IsOpenAfter = IsOpenPart(After);
				bool HasLead = false, HasTail = false;
				if(IsOpenBefore || IsOpenAfter) {
					std::vector<NodeId> Branches(1, Id);
					while(!Branches.empty()) {
						const NodeId Branch = Branches.back();
						Branches.pop_back();
						const NodeId Next = Syntax.GetFieldChild(Branch, ChildRole::Alternative);
						// 枝の見出と終端を除いた最初と最後の部品
						NodeId First = NoNode, Last = NoNode;
						for(const NodeId Child : Syntax.Nodes[Branch].Children) {
							if(
								Child == Next || !Syntax.Nodes[Child].Idx || Syntax.HasField(Child, ChildRole::Cond) ||
								Syntax.HasField(Child, ChildRole::Name) || !Syntax.IsNamed(Child) && !Syntax.IsTokenRole(Child, Role::CommaToken)
							) continue;
							if(First == NoNode) First = Child;
							Last = Child;
						}
						if(Next != NoNode) Branches.push_back(Next);
						if(Syntax.Is(First, Role::PreprocBranch)) Branches.push_back(First);
						if(Last != First && Syntax.Is(Last, Role::PreprocBranch)) Branches.push_back(Last);
						if(IsOpenBefore && IsOpenPart(First)) {
							HasLead = true;
							ProtectEdge(First, false);
						}
						if(IsOpenAfter && IsOpenPart(Last)) {
							HasTail = true;
							ProtectEdge(Last, true);
						}
					}
				}
				if(HasLead) ProtectEdge(Before, true);
				if(HasTail) ProtectEdge(After, false);
			}
			// 本体又は見出を選ぶ枝の文数と，後続の `else` を受け取れる末尾の照合（整形仕様 2.1，6.5.1）
			if(
				const NodeId Owner = Node.Parent;
				Has(Role::PreprocBranch) && Owner != NoNode && !Syntax.Is(Owner, Role::PreprocBranch) && (
					// 分岐の真枝の後に続くブロックは，本体でなく `else` の節を持つ
					Syntax.Is(Owner, Role::If) ?
					Syntax.GetIfConsequence(Owner) == Id || Syntax.GetFieldChild(Owner, ChildRole::Alternative) == Id ||
					Syntax.GetIfConsequence(Owner) != NoNode && Syntax.GetFirstContentChild(Owner) == Id :
					(Syntax.Is(Owner, Role::BodyOwner) || Syntax.Is(Owner, Role::ElseClause)) && Syntax.GetFieldChild(Owner, ChildRole::Cond) != Id
				)
			) {
				const bool IsHeader =
				Syntax.GetFirstContentChild(Owner) == Id && Syntax.GetIfConsequence(Owner) != NoNode && Syntax.GetIfConsequence(Owner) != Id;
				bool IsUniform = true, HasOpenIf = false, HasOtherHeader = false, HasMissingHeader = false;
				std::vector<NodeId> Branches(1, Id);
				while(IsUniform && !Branches.empty()) {
					NodeId Branch = Branches.back();
					Branches.pop_back();
					// 枝の連鎖の各枝の文の数（条件と後続の枝を除く名前付の子）と，既定の枝で終わるかの照合
					while(IsUniform && Branch != NoNode) {
						const NodeId Next = Syntax.GetFieldChild(Branch, ChildRole::Alternative), Cond = Syntax.GetFieldChild(Branch, ChildRole::Cond);
						const NodeId Name = Syntax.GetFieldChild(Branch, ChildRole::Name);
						NodeId Stmt = NoNode;
						size_t Stmts = 0;
						for(const NodeId Child : Syntax.Nodes[Branch].Children) {
							if(!Syntax.IsNamed(Child) || Child == Next || Child == Cond || Child == Name) continue;
							// ループの見出より前の `if` も，共有する本体の後の節を受け取れる
							if(IsHeader && Syntax.Is(Child, Role::CondParenWrap)) HasOpenIf = true;
							Stmt = Child;
							++Stmts;
						}
						const bool HasDefault = Next != NoNode || Syntax.Is(Branch, Role::PreprocElse);
						if(IsHeader) HasMissingHeader |= !HasDefault || !Stmts;
						else IsUniform = Stmts == 1 && HasDefault;
						if(Syntax.Is(Stmt, Role::PreprocBranch)) Branches.push_back(Stmt);
						else if(IsHeader) {
							// 条件を包む括弧を持つ分岐の見出と，其の他の文の見出
							if(!Syntax.Is(Stmt, Role::CondParenWrap)) HasOtherHeader = true;
						} else for(NodeId Tail = Stmt; Tail != NoNode && !Syntax.IsBracedBody(Tail);) {
							if(Syntax.Is(Tail, Role::If) && Syntax.GetFieldChild(Tail, ChildRole::Alternative) == NoNode) {
								HasOpenIf = true;
								break;
							}
							const std::span<const NodeId> Children = Syntax.GetChildrenOf(Tail);
							Tail = Children.empty() ? NoNode : Children.back();
						}
						Branch = Next;
					}
				}
				if(!IsUniform) Syntax.Nodes[Owner].Facts.Add(ConstraintKind::DetachedElse);
				// 見出の選択で開いた `if` の位置が変わる場合は，共有する本体の末尾のループも結付を保つ
				if(IsHeader && (HasMissingHeader || HasOpenIf && (HasOtherHeader || !Syntax.Is(Owner, Role::If)))) {
					ProtectOuter(Owner);
					for(const ChildRole Field : {ChildRole::Alternative, ChildRole::Body, ChildRole::Consequence}) {
						NodeId Part = Owner, Body = Syntax.GetFieldChild(Owner, Field);
						// 末尾迄を辿ったループは，再び辿らない
						while(Syntax.Is(Body, Role::Loop) && ClimbedLoops.insert(Body).second) {
							Part = Body;
							Body = Syntax.GetIfConsequence(Part);
						}
						if(Syntax.IsBracedBody(Body)) Syntax.Nodes[Part].Facts.EditExtra().HasDetachedElse = true;
					}
				}
				// 枝の中で受け取れる節を遮らない様に，波括弧の無い本体を外側の分岐迄辿る
				if(HasOpenIf && !IsHeader) for(NodeId Body = Id, Up = Owner; Up != NoNode; Body = Up, Up = Syntax.Nodes[Up].Parent) {
					if(Syntax.GetIfConsequence(Up) != Body && Syntax.GetFieldChild(Up, ChildRole::Alternative) != Body) break;
					if(
						Syntax.Is(Up, Role::If) && Syntax.GetIfConsequence(Up) == Body &&
						(Syntax.GetFieldChild(Up, ChildRole::Alternative) != NoNode || Syntax.Is(Syntax.GetNextSibling(Body), Role::PreprocBranch))
					) {
						for(NodeId Part = Id; Part != Up; Part = Syntax.Nodes[Part].Parent) {
							Syntax.Nodes[Syntax.Nodes[Part].Parent].Facts.Add(ConstraintKind::DetachedElse);
						}
						break;
					}
				}
			}
			if(NeedsReadings) {
				const ProjectionChecks &Checks = Profile.GetProjectionChecks(Symbols[Id]);
				if(Checks.HasTemplateContext) {
					const uint8_t TemplateReading = GetTemplateReading(TemplateMisreads, Src);
					Node.Facts.IsAngleAmbiguous = TemplateReading == AmbiguousTemplate;
					Readings[Id].IsComparison = TemplateReading == MisreadTemplate;
					Readings[Id].IsLeadArgParen = TemplateReading == KeptLeadParen;
				}
				if(Checks.CanReadGenericCall) if(IsMisparsedGenericCall(SrcTree, Src) || IsMisparsedGenericOpener(SrcTree, Src)) {
					Readings[Id].IsCall = true;
				}
				HasReadingSpaces = HasReadingSpaces || Node.Facts.IsAngleAmbiguous || Readings[Id].IsCall || Readings[Id].IsComparison;
				HasReadingCalls = HasReadingCalls || Readings[Id].IsCall;
			}
			// 型引数を受けない値と確定した名前の後の `<` は比較に限る（名前の束縛で読みを決める文法で，型引数と紛れる括弧の中と一覧の要素の比較だけを照会する）
			Contexts[Id].IsInParenOperation = Has(Role::BinaryOperation) && (
				Syntax.Is(Node.Parent, Role::GroupingParen) || Syntax.Is(Node.Parent, Role::TypeArgLookalikeSlot) ||
				Syntax.Is(Node.Parent, Role::BinaryOperation) && Contexts[Node.Parent].IsInParenOperation
			);
			if(Reading.CanMisreadTemplateDecls && Contexts[Id].IsInParenOperation && IsValComparison(SrcTree, Src)) {
				Node.Facts.Add(ConstraintKind::ValueSequence);
			}
			if(
				Reading.HasPreprocMacros && (
					Has(Role::Identifier) || Has(Role::FieldName) || Has(Role::TypeName) || Has(Role::PrimitiveType) || Has(Role::BoolLiteral) ||
					!Node.Kind.IsNamed() && (
						Syntax.IsWord(Id, Word::EntryResultType) || Syntax.Is(Node.Parent, Role::SizeofExpr) ||
						Syntax.Is(Node.Parent, Role::UnaryPreOrUpdate)
					)
				) && SrcTree.HasMacroBinding(SrcTree.GetView(Src), Sources[Id].Start)
			) {
				Node.Facts.Add(ConstraintKind::MacroBinding);
				// 展開が名前を与えない識別子は，宣言の名前の位置に在っても束縛を導入しない（整形仕様 5.7.2，8.4.2）
				if(
					Has(Role::Identifier) && (Syntax.HasField(Id, ChildRole::Declarator) || Syntax.Is(Node.Parent, Role::UnfieldedDeclarator)) &&
					SrcTree.IsNamelessMacro(SrcTree.GetView(Src), Sources[Id].Start)
				) Node.Facts.DoesDiscardBinding = true;
			}
			// 型指定子の名前は，型と決まる位置でも未読のヘッダーからの置換を除けない（整形仕様 5.7.2）
			if(Has(Role::TypeName) && Syntax.Is(Node.Parent, Role::KeywordCastType) && Syntax.HasField(Id, ChildRole::Name)) {
				if(!Node.Facts.Has(ConstraintKind::MacroBinding) && !SrcTree.IsMacroUncertain(SrcTree.GetView(Src), Sources[Id].Start)) {
					Node.Facts.EditExtra().HasSettledMeaning = true;
				}
			} else if((Has(Role::DeducedType) || Has(Role::TypeName)) && Node.Children.empty()) {
				NodeId Type = Id;
				while(Syntax.Is(Syntax.GetParentOf(Type), Role::QualifiedIdentifier)) Type = Syntax.GetParentOf(Type);
				if(
					(
						Syntax.Is(Syntax.GetNextNamedSibling(Type), Role::InitDeclarator) ||
						Syntax.Is(Syntax.GetParentOf(Syntax.GetParentOf(Type)), Role::CastExpr) &&
						!SrcTree.IsMacroUncertain(SrcTree.GetView(Src), Sources[Id].Start)
					) && SrcTree.IsSettledName(SrcTree.GetView(SrcNode(Sources[Type], RecordedNodes, ExtraNodes)), Sources[Type].Start, true)
				) Node.Facts.EditExtra().HasSettledMeaning = true;
			}
			// 型を成す予約語が後に在る名前は型でなく，入力の定義から指定子・属性と確定しなければ，名前だけで完結する項目とも読める為，宣言子の間で共有させない（整形仕様 2.1，5.7.2）
			if(
				Reading.HasPreprocMacros && Has(Role::TypeName) && Syntax.Is(Node.Parent, Role::SizedTypeSpecifier) &&
				Syntax.GetNextSibling(Id) != NoNode && (
					!SrcTree.IsNamelessMacro(SrcTree.GetView(Src), Sources[Id].Start) ||
					SrcTree.HasMacroProp(SrcTree.GetView(Src), Sources[Id].Start, ::ParsedTree::MacroProp::Symbol)
				)
			) Syntax.Nodes[Node.Parent].Facts.Add(ConstraintKind::DeclaratorMacro);
			// 呼出先の契約と，未読の定義が実引数の評価を変え得る事実を分離
			if(
				Reading.HasPreprocMacros && Has(Role::Identifier) && Syntax.Is(Node.Parent, Role::CallNode) &&
				Syntax.HasField(Id, ChildRole::Function)
			) {
				// 増減の対象の先頭の呼出は，関数と確定しなければ，対象の前に在るマクロと対象を囲む括弧とも読める（整形仕様 6.2）
				NodeId Lead = Node.Parent;
				while(!Syntax.Is(Lead, Role::UpdateExpr) && Syntax.GetChild(Syntax.GetParentOf(Lead), 0) == Lead) {
					Lead = Syntax.GetParentOf(Lead);
				}
				const std::string_view Callee = SrcTree.GetView(Src);
				if(
					SrcTree.IsMacroUncertain(Callee, Sources[Id].Start) ||
					Syntax.Is(Lead, Role::UpdateExpr) && !SrcTree.IsNonMacroName(Callee, Sources[Id].Start)
				) Node.Facts.Add(ConstraintKind::UncertainMacroArguments);
			}
			// 古典スクリプトの読みの分かれる待機式を包む括弧と其の被演算子の括弧は，モジュールの読みで外せても古典スクリプトの読みで外せない為に保つ（整形仕様 2.1，3.1）
			if(HasSplitAwaits && Has(Role::ValParens)) {
				NodeId Inner = Syntax.GetNamedChild(Id, 0);
				while(Syntax.Is(Inner, Role::ValParens)) Inner = Syntax.GetNamedChild(Inner, 0);
				// 被演算子の先頭の括弧は，後置演算等が続いても古典スクリプトでは呼出の区切に為る
				NodeId Owner = Node.Parent;
				while(Owner != NoNode && FirstLeaf[Owner] == FirstLeaf[Id]) Owner = Syntax.Nodes[Owner].Parent;
				if(IsSplitAwait(Inner) || IsSplitAwait(Owner)) Node.Facts.Add(ConstraintKind::ReadingSensitiveParen);
			}
			// 古典スクリプトとモジュールで読みの分かれる範囲の隣の括弧と波括弧は，一方の読みで冗長でも他方の読みで結合を変える為に保つ（整形仕様 2.1，3.1）
			// 範囲の後に続きの行を持つ為に全体を保つ構文も，中の文の数と終わりが読みに依って異なる
			if(
				const bool IsRangeEnd = Node.Facts.DoesEndWithLineComment, IsSplitWord = Has(Role::AwaitVal);
				IsRangeEnd || (Node.Facts.HasUnreadNames || IsSplitWord) && SrcTree.HasSplitReadingIn(Sources[Id].Start, Sources[Id].End)
			) {
				// 範囲を含む式を直接に囲む括弧（範囲の中の演算子の結合を区切る）
				NodeId Outer = Node.Parent;
				while(
					Outer != NoNode && !Syntax.Is(Outer, Role::ValParens) &&
					!Syntax.Is(Syntax.Nodes[Outer].Children.back(), Role::ClosingBracketLead)
				) Outer = Syntax.Nodes[Outer].Parent;
				if(Outer != NoNode && Syntax.Is(Outer, Role::ValParens)) Syntax.Nodes[Outer].Facts.Add(ConstraintKind::ReadingSensitiveParen);
				// 範囲の前の式の末尾で演算を囲む括弧（範囲の後の演算子の結合を区切る）
				NodeId First = Id;
				while(!Syntax.Nodes[First].Idx && Syntax.Nodes[First].Parent != NoNode) First = Syntax.Nodes[First].Parent;
				for(
					NodeId Edge = Syntax.GetPrevSibling(First);
					IsRangeEnd && Edge != NoNode && !Syntax.Nodes[Edge].Children.empty();
					Edge = Syntax.Nodes[Edge].Children.back()
				) if(Syntax.Is(Edge, Role::ValParens)) {
					// 重ねた括弧は，最も内側の値が演算かで判定する
					NodeId Inner = Syntax.GetNamedChild(Edge, 0);
					while(Syntax.Is(Inner, Role::ValParens)) Inner = Syntax.GetNamedChild(Inner, 0);
					if(Syntax.GetChildCount(Inner)) Syntax.Nodes[Edge].Facts.Add(ConstraintKind::ReadingSensitiveParen);
				}
				// 範囲を持つ文を本体に持つ制御構文（終端を補えず，文の数も読みに依って異なる為，波括弧が後の文との境界に為る）
				// 一方の読みで文を終える待機の語は，他方の読みで続く文の終わり迄を辿る
				NodeId Stmt = Id;
				for(
					NodeId Up = Node.Parent;
					Up != NoNode && (Syntax.Nodes[Up].Children.back() == Stmt || IsSplitWord && !Syntax.Is(Stmt, Role::TerminatedStmt));
					Up = Syntax.Nodes[Up].Parent
				) {
					// 後に続く宣言子は，一方の読みで別の文の式に為る為，別の宣言へ分けない
					if(Syntax.Is(Up, Role::CommaDecl) && Syntax.GetNextNamedSibling(Stmt) != NoNode) {
						Syntax.Nodes[Stmt].Facts.Add(ConstraintKind::AmbiguousDecl);
					}
					Syntax.Nodes[Up].Facts.Add(ConstraintKind::DetachedElse);
					Stmt = Up;
				}
				// 重ねたブロックは１つの本体に纏まる為，其れを本体に持つ制御構文迄を辿る
				for(
					NodeId Host = Syntax.Nodes[Stmt].Parent;
					Host != NoNode && Syntax.Nodes[Host].Parent != NoNode;
					Host = Syntax.Nodes[Host].Parent
				) {
					// 正規化で除く空の文は，文の後に続く内容に数えない
					NodeId Next = Syntax.GetNextNamedSibling(Stmt);
					while(Syntax.Is(Next, Role::EmptyStmt)) Next = Syntax.GetNextNamedSibling(Next);
					if(Next != NoNode) break;
					Syntax.Nodes[Syntax.Nodes[Host].Parent].Facts.Add(ConstraintKind::DetachedElse);
					if(!Syntax.IsBracedBody(Syntax.Nodes[Host].Parent)) break;
					Stmt = Host;
				}
			}
			if(Has(Role::MacroGuardedParens)) {
				const NodeId Parent = Node.Parent, Inner = ParenInner[Id];
				const std::string_view Name =
				Syntax.Is(Inner, Role::Identifier) ? SrcTree.GetView(SrcNode(Sources[Inner], RecordedNodes, ExtraNodes)) : std::string_view();
				// 値と確定した名前の括弧は，後の符号に依らず型の変換と読めない（整形仕様 6.4.1）
				if(!Name.empty() && SrcTree.IsSettledName(Name, Sources[Inner].Start, false)) {
					Syntax.Nodes[Inner].Facts.EditExtra().HasSettledMeaning = true;
				}
				// 型の名前を呼出先と誤読した場合も，型変換の区切の括弧を保持
				const bool IsTypeCallee = Syntax.Is(Parent, Role::CallExpr) && Syntax.HasField(Id, ChildRole::Function) &&
				(Syntax.Is(Inner, Role::Identifier) || Syntax.Is(Inner, Role::QualifiedIdentifier)) &&
				SrcTree.IsDeclaredTypeName(SrcTree.GetView(SrcNode(Sources[Inner], RecordedNodes, ExtraNodes)), Sources[Inner].Start);
				// 型と確定した呼出先の後の単一の式は，実引数の並びでなく型変換の対象として投影
				if(
					IsTypeCallee &&
					!SrcTree.IsMacroUncertain(SrcTree.GetView(SrcNode(Sources[Inner], RecordedNodes, ExtraNodes)), Sources[Inner].Start) &&
					SrcTree.IsSettledName(SrcTree.GetView(SrcNode(Sources[Inner], RecordedNodes, ExtraNodes)), Sources[Inner].Start, true)
				) {
					const NodeId Args = Syntax.GetFieldChild(Parent, ChildRole::Args);
					if(Args != NoNode && Syntax.GetChildCount(Args) == 3 && Syntax.GetNamedChildCount(Args) == 1) { // 開括弧・対象・閉括弧の３部品
						for(const auto &[Target, Shape] : {std::pair{Parent, Role::CastExpr}, std::pair{Args, Role::MacroGuardedParens}}) {
							const TSSymbol Symbol = Profile.FindSymbolWithRole(Shape);
							SyntaxNode &Part = Syntax.Nodes[Target];
							Part.Kind = {&Profile.GetKindOf(Symbol)};
							Part.Facts.SetForms(Profile.GetFormsOf(Symbol));
							Part.Facts.BlankKey = Profile.GetBlankKeyOf(Symbol);
						}
						Node.Fields = Syntax.GetFieldBit(ChildRole::Type);
						Node.Facts.EditExtra().HasSettledMeaning = true;
						Syntax.Nodes[Args].Fields = Syntax.GetFieldBit(ChildRole::Val);
						ParenInner[Args] = Syntax.GetNamedChild(Args, 0);
					}
				}
				// 修飾付の呼出先も，末尾の名前の使用位置で関数形式マクロの展開を抑える括弧だけを保つ
				// 型変換の対象の括弧は，型変換に実引数の並びが続く時，対象の呼出先を包む
				const NodeId Callable = Syntax.Is(Parent, Role::CastExpr) && Syntax.HasField(Id, ChildRole::Val) ? Parent : Id;
				const bool IsGroupedReceiver = Inner != NoNode && Name.empty() && Syntax.HasField(Callable, ChildRole::Function) &&
				Syntax.Is(Syntax.Nodes[Callable].Parent, Role::CallExpr);
				const NodeId ReceiverName = IsGroupedReceiver ? LastLeaf[Inner] : NoNode;
				const std::string_view SuppressedName = Syntax.Is(ReceiverName, Role::Identifier) || Syntax.Is(ReceiverName, Role::FieldName) ?
				Syntax.Nodes[ReceiverName].Lexeme :
				std::string_view();
				// 実引数の端に在る括弧の最も内の実引数の並び（端を離れれば無）
				NodeId Args = NoNode;
				for(NodeId Host = Parent; Host != NoNode && Args == NoNode; Host = Syntax.Nodes[Host].Parent) {
					if(Syntax.Is(Host, Role::ArgSeq)) Args = Host;
					else if(Sources[Host].Start != Sources[Id].Start && Sources[Host].End != Sources[Id].End) break;
				}
				const NodeId Call = Args == NoNode ? NoNode : Syntax.Nodes[Args].Parent;
				const NodeId Callee = Syntax.Is(Call, Role::CallExpr) ? Syntax.GetNamedChild(Call, 0) : NoNode;
				const NodeId CalleeNameNode = Callee == NoNode ? NoNode : LastLeaf[Callee];
				// メンバーの呼出先の末尾の名前も，前処理は関数形式マクロとして展開し得る
				const std::string_view CalleeName = Syntax.Is(CalleeNameNode, Role::Identifier) || Syntax.Is(CalleeNameNode, Role::FieldName) ?
				Syntax.Nodes[CalleeNameNode].Lexeme :
				std::string_view();
				// 括弧が囲む式の，既定値を除いた部分
				const NodeId Val = Syntax.Is(Inner, Role::AssignmentOperation) ? Syntax.GetFieldChild(Inner, ChildRole::Left) : Inner;
				// `T (*name)()`，`T (*name)[N]` の宣言子とも読める，型の変換の結果の呼出・添字か
				const bool IsDeclaratorCall =
				(Syntax.Is(Val, Role::CallExpr) || Syntax.Is(Val, Role::SubscriptExprNode)) && IsPointerCast(Syntax.GetNamedChild(Val, 0));
				// 直接の初期化の実引数の並びが仮引数の並びと読める時は，型と宣言子を結ぶ式又は其の被演算子の括弧を外すと関数の宣言に為る
				// 型の位置の名前を囲む括弧が残る式は仮引数と読めない為，其の式の他の括弧は外せる
				const NodeId Arg = Syntax.Is(Parent, Role::DeclaratorBinary) ? Parent : Val;
				const NodeId ArgRoot = Arg == Parent ? Parent : Id, Type = Syntax.GetFieldChild(Arg, ChildRole::Left);
				// 既定値と読まれる代入は，左辺から，代入を囲む外せる括弧を越えて実引数の並びへ上がる
				NodeId ArgHost = Syntax.Nodes[ArgRoot].Parent;
				if(Syntax.Is(ArgHost, Role::AssignmentOperation) && Syntax.GetFieldChild(ArgHost, ChildRole::Left) == ArgRoot) {
					do ArgHost = Syntax.Nodes[ArgHost].Parent;
					while(Syntax.Is(ArgHost, Role::MacroGuardedParens));
				}
				const bool IsParamForm = (Syntax.Is(Arg, Role::DeclaratorBinary) || IsDeclaratorCall) && Syntax.Is(ArgHost, Role::ArgSeq) &&
				Syntax.Is(Syntax.Nodes[ArgHost].Parent, Role::InitDeclarator) && (Type == Id || !Syntax.Is(Type, Role::MacroGuardedParens)) &&
				CanBeParams(ArgHost);
				// 文頭の型名に続く宣言子の括弧は，初期化の代入が右辺に入る読みでも保持（整形仕様 6.4.1）
				const NodeId Operand = Syntax.Is(Parent, Role::AssignmentOperation) && Syntax.HasField(Id, ChildRole::Left) &&
				Syntax.IsTokenRole(Syntax.GetFieldChild(Parent, ChildRole::Operator), Role::AssignmentToken) ? Parent : Id;
				const NodeId Product = Syntax.GetParentOf(Operand);
				bool IsDeclOperand = false;
				if(
					(Syntax.Is(Inner, Role::AddressOperation) || Syntax.Is(Inner, Role::SubscriptExprNode) || Syntax.Is(Inner, Role::Identifier)) &&
					Syntax.Is(Product, Role::DeclaratorBinary) && Syntax.HasField(Operand, ChildRole::Right)
				) {
					NodeId Head = Product;
					while(Syntax.Is(Syntax.GetParentOf(Head), Role::CommaExpr) && !Syntax.Nodes[Head].Idx) Head = Syntax.GetParentOf(Head);
					const NodeId Host = Syntax.GetParentOf(Head), Left = Syntax.GetFieldChild(Product, ChildRole::Left);
					const NodeId Operator = Syntax.GetFieldChild(Product, ChildRole::Operator);
					IsDeclOperand =
					(Syntax.Is(Host, Role::ExprStmt) || Syntax.Is(Host, Role::CountedLoop) && Syntax.HasField(Head, ChildRole::Initializer)) &&
					Syntax.Is(Left, Role::DeclaratorCallee) && Syntax.IsTokenRole(Operator, Role::DeclaratorOperator) &&
					!Syntax.IsTokenRole(Operator, Role::AngleConflictToken) && (
						HasRefDeclarator || Syntax.IsTokenRole(Operator, Role::AsteriskToken) &&
						(!Syntax.Is(Inner, Role::AddressOperation) || Syntax.IsTokenRole(Syntax.GetChild(Inner, 0), Role::AsteriskToken))
					) && CanBeParams(Inner) &&
					!SrcTree.IsSettledName(SrcTree.GetView(SrcNode(Sources[Left], RecordedNodes, ExtraNodes)), Sources[Left].Start, false);
				}
				// 関数形式又は未確定のマクロの呼出先では，実引数の端だけを保つ
				// 返戻文の値と条件付前処理の条件は全体を囲む括弧の外に演算子が無く，展開の結合に依らず外せる
				if(
					const bool IsMacroArgEdge = !CalleeName.empty() && (
						SrcTree.IsFunctionMacro(CalleeName, Sources[CalleeNameNode].Start) ||
						SrcTree.IsMacroUncertain(CalleeName, Sources[CalleeNameNode].Start)
					);
					IsTypeCallee || IsMacroArgEdge || IsParamForm || IsDeclOperand ||
					!Name.empty() && !SrcTree.IsNonMacroName(Name, Sources[Inner].Start) || !SuppressedName.empty() && (
						SrcTree.IsFunctionMacro(SuppressedName, Sources[ReceiverName].Start) ||
						SrcTree.IsMacroUncertain(SuppressedName, Sources[ReceiverName].Start)
					) || !Syntax.Is(Parent, Role::ReturningStmt) && !Syntax.Is(Parent, Role::PreprocBranch) &&
					ExposedPrecs[Id] == ::ParsedTree::UnsettledPrec
				) Node.Facts.Add(ConstraintKind::ReadingSensitiveParen);
				// 値と確定しない名前の呼出は型の変換とも読める為，後置の演算子の対象に為る時は，其れを囲む括弧も保つ（整形仕様 6.4.1）
				if(
					Syntax.Is(Parent, Role::CallExpr) && Syntax.HasField(Id, ChildRole::Function) &&
					Syntax.GetNamedChildCount(Syntax.GetFieldChild(Parent, ChildRole::Args)) && (
						Syntax.Is(Inner, Role::Identifier) || Syntax.Is(Inner, Role::QualifiedIdentifier) || Syntax.Is(Inner, Role::GenericFunction)
					) && !SrcTree.IsSettledName(SrcTree.GetView(SrcNode(Sources[Inner], RecordedNodes, ExtraNodes)), Sources[Inner].Start, false)
				) {
					NodeId Target = Parent;
					while(!Syntax.Nodes[Target].Idx && Syntax.Is(Syntax.Nodes[Target].Parent, Role::PostfixReceiverChain)) {
						Target = Syntax.Nodes[Target].Parent;
					}
					// 増減の前置化と括弧の統合を経た後で，連鎖が後置の受手かを判定する
					if(Syntax.Is(Syntax.Nodes[Target].Parent, Role::MacroGuardedParens)) {
						Syntax.Nodes[Target].Facts.Add(ConstraintKind::ReadingSensitiveParen);
					}
				}
				if(ExposedPrecs[Id] != ::ParsedTree::AtomPrec) Node.Facts.EditExtra().ExposedPrec = ExposedPrecs[Id];
			}
			// 制御構文の中でエラー領域の後に続くか，本文の境界を保つリテラルか
			bool IsAfterControlError = false;
			// マクロの本体と行のプリプロセッサーディレクティブか
			const bool IsMacroBody = Has(Role::MacroBody), IsDirectiveLine = Has(Role::PreprocLine);
			// 関数と型の読みで空行の規則が異なる本体（整形仕様 5.4）
			const bool IsDisputedBody = Has(Role::Block) && Syntax.Is(Node.Parent, Role::MacroCall) &&
			std::ranges::binary_search(SrcTree.Syntax.Relations->MacroHeaders, Sources[Node.Parent].Start);
			// 先頭の行の後がディレクティブの行だけの，最も外側のエラー領域か
			const bool IsDirectiveZone =
			!DirectiveLines.empty() && Has(Role::Error) && (Node.Parent == NoNode || !Contexts[Node.Parent].IsInErrorNode) &&
			HasOnlyDirectiveLines(SrcTree, Input, Sources[Id].Start, Sources[Id].End);
			const bool HasDisputedText = Has(Role::RenderedChildren) && SrcTree.HasDisputedJsxText(Src);
			// 補間を持つ本文でも，本体のブロックを持つ構文（SCSS の `@if` 等）はコードとし，補間に接する境界だけを本文として保つ
			const bool IsInterpolatedCode = HasInterpolation && IsInterpolated[Id] && std::ranges::any_of(
				Node.Children,
				[&Syntax](const NodeId Child) -> bool {
					// 本体のブロックの子かの返戻
					return Syntax.Is(Child, Role::Block);
				}
			);
			// 本体を従えるマクロの最初の実引数で，乗算・論理積とも変数の宣言とも読める式か（マクロが変数を宣言し得る，整形仕様 5.7.2）
			const bool IsDisputedArg = Reading.HasPreprocMacros && Has(Role::DeclaratorBinary) && IsMacroHeadArg(Id) && CanBeParams(Id);
			// 左の被演算子が型と確定し，宣言としか読めない式か
			const bool IsDeclaratorArg = IsDisputedArg && [&] -> bool {
				const NodeId Type = Syntax.GetFieldChild(Id, ChildRole::Left);
				// 型の名前かの返戻
				return Syntax.Is(Type, Role::Identifier) && SrcTree.IsDeclaredTypeName(Syntax.Nodes[Type].Lexeme, Sources[Type].Start);
			}();
			uint32_t OpenConds = 0; // 値の並びの中で，対応する `:` を未だ見ない三項の `?` の数
			for(uint32_t Idx = 1; Idx < Node.Children.size(); ++Idx) {
				const NodeId Prev = Node.Children[Idx - 1], Next = Node.Children[Idx];
				const RoleSet &PrevRoles = Syntax.Nodes[Prev].Kind.Def->Roles, &NextRoles = Syntax.Nodes[Next].Kind.Def->Roles;
				// 前の子の固定の役割の照会
				const auto HasPrevRole = [&PrevRoles](const Role Wanted) -> bool {
					// 前の子の確定済の役割の返戻
					return PrevRoles.test(static_cast<size_t>(Wanted));
				};
				const auto HasNextRole = [&NextRoles](const Role Wanted) -> bool {
					// 次の子の確定済の役割の返戻
					return NextRoles.test(static_cast<size_t>(Wanted));
				};
				// ディレクティブの語の後・マクロの本体の前・本体のトークンの間は空白１個，関数形式のマクロの名前と仮引数の並びと，本体の括弧の内側へ空白無で接するコメントの境界は密着（トークン間空白仕様 3.4）
				// 条件コンパイルの枝の見出の行の残りも本体のトークンと同じ並びで，空白を挟まない部品の間は１つのトークンの中として密着
				const bool IsBodyNext = Sources[Next].NodeIdx != NoNode && HasNextRole(Role::MacroBody);
				if(IsMacroBody || IsDirectiveLine || IsBodyNext) {
					if(IsDirectiveLine && Syntax.GetFieldChild(Id, ChildRole::Params) == Next) {
						Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, BoundaryKind::NoInlineSpace});
						continue;
					}
					if(IsMacroBody || Idx == 1 || IsBodyNext) {
						const bool IsJoined = IsMacroBody ? IsSeparatedBefore[Next] : !IsDirectiveLine && Sources[Prev].End == Sources[Next].Start;
						Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, IsJoined ? BoundaryKind::NoInlineSpace : BoundaryKind::RequiredSpace});
						continue;
					}
				}
				// 条件コンパイルのバージョン制約の比較記号は，左辺を持たない前置の演算子
				if(Has(Role::HardLineDirective) && Rules.CmpOperators.contains(Syntax.GetLexemeOf(Prev))) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, BoundaryKind::NoInlineSpace});
					continue;
				}
				// 次の文との間に本文の外の区切を持たない保護本文は，本文の末尾と原文の改行で次の文と分かれて居る（整形仕様 5.4）
				// 値の無い返戻と次の文の間も，原文に無い区切を足すと，Swift が値に取り込む式を別の文に分ける（整形仕様 2.1）
				if(
					(
						Syntax.Nodes[Prev].Facts.Has(ConstraintKind::Verbatim) && Syntax.Nodes[Prev].Facts.Has(ConstraintKind::ContainsError) ||
						Syntax.Is(Syntax.GetChild(Prev, Syntax.GetChildCount(Prev) - 1), Role::RestrictedLineWord)
					) && !Syntax.Is(Next, Role::EmptyStmt) && !Syntax.IsTokenRole(Next, Role::StmtTerminatorToken) &&
					!HasStmtEndBetween(Id, Prev, Next)
				) Syntax.Nodes[Prev].Facts.EditExtra().IsUnterminated = true;
				// 前の文へ続き得る文は，原文の区切か，正規化で除く値の括弧だけが前の文と分けて居る（整形仕様 2.1，5.4）
				if(
					Rules.CanContinueWithBrace && (
						(Syntax.Is(Next, Role::Decl) || Syntax.Is(Next, Role::ImportDeclNode)) && IsModifierRun(Prev) ||
						HasStmtEndBetween(Id, Prev, Next) && (
							CanContinuePrev(Prev, Next) || Syntax.Is(Next, Role::Decl) && Syntax.Nodes[Prev].Facts.Has(ConstraintKind::Verbatim) &&
							Syntax.Nodes[Prev].Facts.Has(ConstraintKind::ContainsError)
						)
					)
				) Syntax.Nodes[Next].Facts.EditExtra().NeedsPrevEnd = true;
				// 古典スクリプトとモジュールの一方の読みだけで前の文が終わる範囲の後は，他方の読みでは式の途中の為，文を分ける改行だけを保つ（整形仕様 3.1）
				if(
					const LexemeRestoration *const Range = SrcTree.GetSplitReadingBefore(OwnedEdges[Prev].second);
					Range && Range->IsSplitStmtEnd
				) {
					Syntax.Nodes[Prev].Facts.EditExtra().IsUnterminated = true;
					Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, BoundaryKind::Preserved, "\n", PreservedSrc::HiddenContent});
					continue;
				}
				const uint32_t GapStart = OwnedEdges[Prev].second, GapEnd = OwnedEdges[Next].first;
				// 終端の前のメンバーの本体（空なら，初期化子とも定義の本体とも読める）
				const NodeId ClosedBody = Has(Role::ClassBodyContainer) && HasPrevRole(Role::AttachedEmptyStmt) ?
				Syntax.GetFieldChild(Syntax.GetPrevSibling(Prev), ChildRole::Body) :
				NoNode;
				const bool IsAfterSplitUse = HasPrevRole(Role::MacroCall) && Syntax.Nodes[Prev].Facts.GetExtra().IsUnterminated;
				// 独立した文とも，後の文を本体とする制御の見出とも読める使用の後は，改行の要否だけが定まらない（整形仕様 5.4）
				if(IsAfterSplitUse && Has(Role::CompoundBody) && !Syntax.Is(Next, Role::Decl)) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back(
						{Idx, BoundaryKind::Preserved, SrcTree.FindLineBreak(GapStart, GapEnd) ? "\n" : " ", PreservedSrc::HiddenContent}
					);
					continue;
				}
				// 独立した宣言と指定子の両方に読める項目の両側と，文かメンバーか定まらない項目の間では，構造種別を比較出来ない
				if(
					IsDisputedBody && (Node.Children.size() == 2 || Idx > 1 && Idx + 1 < Node.Children.size()) ||
					ClosedBody != NoNode && !Syntax.GetNamedChildCount(ClosedBody) || IsAfterSplitUse
				) if(SrcTree.FindLineBreak(GapStart, GapEnd)) {
					if(HasPrevRole(Role::MacroCall)) Syntax.Nodes[Next].Facts.Add(ConstraintKind::AmbiguousDecl);
					Node.Facts.EditExtra().Boundaries.Edit().push_back(
						{Idx, BoundaryKind::Preserved, HasBlankLine(GapStart, GapEnd) ? "\n\n" : "\n", PreservedSrc::HiddenContent}
					);
					continue;
				}
				// 宣言の一部とも読めるマクロの前と其の宣言の後は，独立した項目の読みで空行が不要でも，他方の読みでは宣言が複数行に亘る（整形仕様 5.4）
				if(
					(
						HasNextRole(Role::MacroCall) && Syntax.Nodes[Next].Facts.GetExtra().IsUnterminated ||
						SignatureExtractor::GetSplitItemOf(Syntax, Prev) != NoNode
					) && HasBlankLine(GapStart, GapEnd)
				) Syntax.Nodes[Next].Facts.EditExtra().HasSplitBlank = true;
				// 前の綴りのエスケープを終える空白の後（トークンの間の空白は此処から始まる）
				const uint32_t TokenEnd = GapStart + (GapStart < GapEnd && Rules.SkipEscapeSpace(SrcTree, GapStart + 1) == GapStart);
				// 空白の追加が意味を変える記法で，前後の部分木の端の葉が補間の開き・閉じか
				const auto IsInterpolationEdge = [&Syntax](const NodeId Leaf, const bool IsOpen) -> bool {
					const NodeId Owner = Leaf == NoNode ? NoNode : Syntax.Nodes[Leaf].Parent;
					// 補間の端の葉かの返戻
					return Syntax.Is(Owner, Role::StrInterpolation) &&
					(IsOpen ? Syntax.Nodes[Owner].Children.front() : Syntax.Nodes[Owner].Children.back()) == Leaf;
				};
				// 原文の儘保つ間隙の始まり（密着するトークンの間隙は，前の綴りのエスケープを終える空白を含まない，整形仕様 2.1）
				// 引用符・エラー領域の中と補間の前の空白は，値の本文，保護するバイト，展開した綴りの読みを決める物の為に保つ（整形仕様 5.4）
				const uint32_t KeptStart =
				TokenEnd > GapStart && !Contexts[Id].IsInQuotedText && !Contexts[Id].IsInErrorNode && !Syntax.IsErrorFragment(Prev) &&
				!IsInterpolationEdge(FirstLeaf[Next], true) && OriginalGap(TokenEnd, GapEnd).empty() ? TokenEnd : GapStart;
				IsAfterControlError = IsAfterControlError || HasPrevRole(Role::Error) && Has(Role::Control);
				if(Reading.HasKeywordClosedBlocks && (HasPrevRole(Role::CommentNode) || HasNextRole(Role::CommentNode))) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back(
						{Idx, BoundaryKind::Preserved, OriginalGap(GapStart, GapEnd, HasSynthetic), PreservedSrc::LiteralContent}
					);
					continue;
				}
				// エラー領域・読めなかったディレクティブの行の中と其れに接する境界，エラー領域に接する演算子の外側の境界，エラーを含むノードの読み飛ばしたトークンを挟む境界，Go のエラーを含む子の後のトークンの前は原文の間隙を保つ
				// 種別を失った見出の部品は，本体との境界だけを本体の規則で決め，其の他の前後の境界は原文の間隙を保つ（整形仕様 5.4）
				// 文を終える隠れた `;` は，エラーを含むノードでも読み飛ばしたトークンでなく意味を持つ文境界（整形仕様 4.2.2，5.3.1）で，エラー領域に接する物だけが領域の保持に必要な境界と為る（整形仕様 5.4）
				// 文・宣言の並びの外でエラー領域の行を区切る改行も，領域の前後の境界として保つ（整形仕様 5.4）
				// 行の中の位置が読みを決める綴りを換えた範囲に接する間隙も，領域の前後の境界として保つ（整形仕様 5.4）
				// 空白が意味を持つ記法で，直下のトークンを失った構文（１つの保護本文とした物は，直下のエラーが文末の区切を取り込んだ物）の直前の区切だけの文は，構文の範囲を確定出来ない為，間の境界を保って除かない（整形仕様 2.3，5.4）
				// `;` で終わらない保護本文と，エラーを含み `;` で終わらない構文の直後か，終端を欠き得る構文の本体と読み得るブロックの直後の区切だけの文は，前の構文が要する終端かを確定出来ない為，其の前の境界も保つ（`;` が文の区切だけの文法では，構文が要する終端は無い，整形仕様 5.4）
				// 終端を要する文と，コメントの中の改行（解析用に補った改行）だけが分ける次の子の間も，前の構文が其処で終わると確定出来ない為に保つ（整形仕様 5.4）
				const std::vector<uint32_t>::const_iterator InsertedBreak = std::ranges::lower_bound(SrcTree.GetInsertedBreaks(), GapStart);
				const bool HasCommentBreak =
				InsertedBreak != SrcTree.GetInsertedBreaks().end() && *InsertedBreak < GapEnd && HasErrorAt(Prev) &&
				Syntax.GetLastEdge(Prev).Char != ';' && !SrcTree.FindLineBreak(GapStart, GapEnd);
				// 終わりを決めるのは，前の構文と共に終わる，終端を要する最も内側の文で，其れがエラーを含まずエラー領域に接しなければ，終端を補う為に確定する
				NodeId Ending = HasCommentBreak ? Syntax.GetLastEdge(Prev).Leaf : NoNode;
				while(Ending != NoNode && !Syntax.Is(Ending, Role::TerminatedStmt)) {
					Ending = Ending == Prev ? NoNode : Syntax.Nodes[Ending].Parent;
				}
				const bool IsSplitByComment = Ending != NoNode && (HasErrorAt(Ending) || Syntax.Nodes[Ending].Facts.IsErrorBoundaryToken);
				if(IsSplitByComment) Syntax.Nodes[Prev].Facts.EditExtra().IsUnterminated = true;
				const bool IsRegionEdge = Contexts[Id].IsInErrorZone || !DirectiveLines.empty() && IsDirectiveTail(Sources[Next].Start) ||
				LineBoundStarts.contains(GapEnd) || LineBoundEnds.contains(GapStart) ||
				Contexts[Prev].IsInErrorZone && !Syntax.Nodes[Prev].Facts.IsCompleteErrorUnit ||
				Contexts[Id].IsInBrokenDecl && !Has(Role::StmtHost) || Syntax.IsErrorFragment(Prev) || Syntax.IsErrorFragment(Next) ||
				Syntax.Nodes[Next].Facts.GetExtra().IsHeaderPart ||
				Syntax.Nodes[Prev].Facts.GetExtra().IsHeaderPart && !HasNextRole(Role::Block) && !HasNextRole(Role::DeclSeq) ||
				Rules.IsWhitespaceSemantic && HasErrorAt(Next) && (
					HasPrevRole(Role::EmptyStmt) && std::ranges::any_of(
						Syntax.Nodes[Next].Children,
						[&Syntax](const NodeId Child) -> bool {
							// 失ったトークンの領域かの返戻
							return Syntax.Is(Child, Role::Error);
						}
					) || (HasPrevRole(Role::EmptyStmt) || Syntax.IsTokenRole(Syntax.GetChild(Prev, 0), Role::StmtTerminatorToken)) &&
					Sources[Next].NodeIdx != NoNode && HasAbsorbedStmtEnd(SrcNode(Sources[Next], RecordedNodes, ExtraNodes))
				) || !Rules.CanOmitTrailingSemicolon && HasNextRole(Role::EmptyStmt) && (
					(HasErrorAt(Prev) || HasPrevRole(Role::Error)) && Syntax.GetLastEdge(Prev).Char != ';' ||
					Syntax.Nodes[Next].Facts.IsErrorBoundaryToken && Syntax.IsBracedBody(Prev)
				) || IsSplitByComment || IsAfterControlError || Contexts[Prev].ErrorOperatorEdges & 2U ||
				Contexts[Next].ErrorOperatorEdges & 1U || HasErrorAt(Id) && std::ranges::any_of(
					HiddenTokens(SrcTree, GapStart, GapEnd, Gaps),
					[&](const std::pair<uint32_t, uint32_t> &Range) -> bool {
						// 文を終える区切でない隠れたトークンか，エラー領域に接する文境界かの返戻
						return ClassifyHiddenText(SrcTree, Src, Node.Facts.TokenSpacing, Range) != HiddenTextKind::StmtEnd || IsErrorEdge(Prev, true) ||
						IsErrorEdge(Next, false);
					}
				) || Rules.HasAutomaticLineTerminator && HasErrorAt(Prev) && !Syntax.Nodes[Next].Kind.IsNamed();
				const bool CanHoldErrorLine =
				!ErrorLineBreaks.empty() && !Rules.IsWhitespaceSemantic && !Contexts[Id].IsInClosedSyntax && !Has(Role::StmtHost) &&
				!Has(Role::DeclSeq) && !Contexts[Id].IsInQuotedText && !HasNextRole(Role::StmtTerminatorToken) &&
				!HasNextRole(Role::IndentedBody) && !(
					Has(Role::Control) && (
						Syntax.HasField(Next, ChildRole::Alternative) || Syntax.HasField(Next, ChildRole::Body) ||
						Syntax.HasField(Next, ChildRole::Consequence)
					)
				);
				const std::pair<uint32_t, bool> *const LineBreak = CanHoldErrorLine ? FindErrorLineBreak(GapStart, GapEnd) : nullptr;
				if(IsRegionEdge || LineBreak) {
					// 文・宣言を並べる親の外（１つの構文単位の内側）でエラー領域の後から，文の並びでない子か原文のテキストを保つ子へ行を跨ぐ境界は，次の行の行頭の空白も原文の儘保つ（整形仕様 5.4）
					// 構文を閉じる括弧は保護領域の外のコードの為，行頭の空白を配置で付け直す
					// 準備が除いた行継続も其の位置へ戻す（整形仕様 5.4）
					std::string Gap = Input.GetOriginalSpelling(SrcTree, KeptStart, ErrorGap(KeptStart, GapEnd, Contexts[Id].IsInError));
					// １つの綴りで読んだ空の使用の間は解析用のテキストに無い為，分れて居た事だけを空白で戻す（整形仕様 2.1）
					if(IsSeparatedBefore[FirstLeaf[Next]] && Sources[FirstLeaf[Next]].Start == Sources[LastLeaf[Prev]].Start) Gap = ' ';
					// 前の並びの末尾から除く文末の区切は，次の構文が同じ行に続く時は，２つの構文を分ける字として間隙に残す（エラー領域に接する区切は並びが自身で出す）
					if(
						const std::unordered_map<uint32_t, uint32_t>::const_iterator Removed = RemovedEnds.find(KeptStart); Removed !=
						RemovedEnds.end() && Gap.find('\n') == std::string::npos && [&Syntax, &Sources, Prev, Start = Removed->second] -> bool {
							const NodeId Last = Syntax.GetLastEdge(Prev).Leaf;
							// 末尾の葉が並びに残る区切でない事の返戻
							return Last == NoNode || Sources[Last].Start != Start || !Syntax.Nodes[Last].Facts.IsErrorBoundaryToken;
						}()
					) Gap = Input.GetOriginalSpelling(SrcTree, Removed->second, ErrorGap(Removed->second, GapEnd, Contexts[Id].IsInError));
					// ディレクティブの行の前後の必須改行は領域の内容でない為，行頭の空白を配置で付け直す（整形仕様 7.3，トークン間空白仕様 3.4）
					// 複数行の領域の中は，行の相対位置を原文の儘保つ
					const NodeId ZoneEnd = Syntax.Nodes[Prev].Facts.Has(ConstraintKind::DirectiveZone) ? Syntax.GetLastEdge(Prev).Leaf : NoNode;
					const bool DoesStartDirective =
					HasNextRole(Role::Preproc) || HasNextRole(Role::PreprocLine) || Syntax.Nodes[FirstLeaf[Next]].Facts.DoesStartDirectiveLine;
					// 先頭の行の後がディレクティブの行だけの領域の，ディレクティブの行の前の境界か
					const bool IsZoneTail =
					DoesStartDirective && IsDirectiveZone && Gap.find_first_not_of(AsciiWhitespaceAnd<'\v'>) == std::string::npos;
					// 領域の外で，ディレクティブの行の前か後の境界か
					const bool IsDirectiveEdge =
					!Contexts[Id].IsInErrorNode && (DoesStartDirective || ZoneEnd != NoNode && Syntax.Nodes[ZoneEnd].Facts.DoesEndDirectiveLine);
					const bool IsContent = !IsZoneTail && !IsDirectiveEdge && (
						Contexts[Id].IsInErrorNode || Node.Parent != NoNode && !Has(Role::StmtHost) && !Has(Role::DeclSeq) &&
						(Syntax.Nodes[Next].Children.empty() || !Syntax.Is(Next, Role::StmtHost)) && !HasNextRole(Role::ClosingBracketLead) &&
						Syntax.IsErrorFragment(Prev) && Gap.find('\n') != std::string::npos
					);
					// 領域の外側の境界の，処理系も空白と読む垂直タブ・改ページは，他の行内空白と同じく行の内容に数えず，其れだけが分けるトークンの間はスペースにする
					if(!IsContent && std::erase_if(Gap, IsBlankControl) && Gap.empty()) Gap = ' ';
					// 前の文を終える１つの区切は領域の外のトークンの為，其の前の空白を境界に含めない（繰り返した区切と，改行の後の区切は，空白と共に領域の一部とする，整形仕様 2.1，5.4）
					if(
						const std::string_view StmtEnd = Rules.GetSpelling(Word::StmtEnd);
						!StmtEnd.empty() && !Contexts[Id].IsInErrorZone && !IsErrorEdge(Prev, true) && Syntax.IsErrorFragment(Next) &&
						Syntax.GetFirstChar(Next) != StmtEnd.front()
					) {
						const size_t Lead = Gap.find_first_not_of(AsciiWhitespaceAnd<'\v'>);
						if(Lead != std::string::npos && Gap.rfind(StmtEnd) == Lead && Gap.find('\n') > Lead) Gap.erase(0, Lead);
					}
					SemanticBoundary Kept(
						Idx,
						BoundaryKind::Preserved,
						std::move(Gap),
						IsContent ? PreservedSrc::ErrorContent : PreservedSrc::ErrorBoundary
					);
					Kept.IsErrorLineEdge = !IsRegionEdge;
					Kept.DoesStartErrorLine = !IsRegionEdge && LineBreak->second;
					Kept.BracketBalance = GetHiddenBracketBalance(SrcTree, GapStart, GapEnd, Gaps);
					Node.Facts.EditExtra().Boundaries.Edit().push_back(std::move(Kept));
					continue;
				}
				// 名前だけで完結する項目と宣言の一部の読みを分ける改行だけを保ち，空行と行の端の空白は除く（整形仕様 2.1，5.4）
				if(Contexts[Next].IsAfterHeadLine) {
					SemanticBoundary Kept(Idx, BoundaryKind::Preserved, "\n");
					Kept.IsErrorLineEdge = true;
					Kept.DoesStartErrorLine = true;
					Node.Facts.EditExtra().Boundaries.Edit().push_back(std::move(Kept));
					continue;
				}
				// 改行を挟んで語の演算子の前に在る語
				const NodeId BrokenWord =
				Reading.CanReadNameAsOperator && Syntax.HasField(Next, ChildRole::Operator) && IsWordChar(Syntax.GetFirstChar(Next)) &&
				SrcTree.FindLineBreak(GapStart, GapEnd) ? Syntax.GetLastEdge(Prev).Leaf : NoNode;
				// 文の先頭のアノテーションの連なりの後の改行が，連なりを後の文の全体へ付けるか（改行が無ければ，最も左の前置・後置の式だけに付く）
				const bool CoversStmt = HasPrevRole(Role::Annotation) && SrcTree.FindLineBreak(GapStart, GapEnd) && [&] -> bool {
					// 前置のラベル又はアノテーションかの判定
					const auto IsPrefix = [&Syntax](const NodeId Part) -> bool {
						// 前置の部品かの返戻
						return Syntax.Is(Part, Role::PrefixLabel) || Syntax.Is(Part, Role::Annotation);
					};
					NodeId Head = Next;
					while(!Syntax.Is(Head, Role::Annotation) && Syntax.GetChildCount(Head)) Head = Syntax.GetChild(Head, 0);
					// 後にアノテーションの続く，連なりの途中の返戻
					if(Syntax.Is(Head, Role::Annotation)) return false;
					for(NodeId Part = Prev, Host = Id;; Part = Host, Host = Syntax.Nodes[Host].Parent) {
						NodeId Before = Syntax.GetPrevSibling(Part);
						while(Syntax.Is(Before, Role::Annotation)) Before = Syntax.GetPrevSibling(Before);
						const bool IsHost = Host == NoNode || Syntax.Is(Host, Role::StmtHost);
						// 文の先頭でない連なりの返戻
						if(IsHost ? Syntax.Is(Before, Role::PrefixLabel) : Before != NoNode) return false;
						if(IsHost) break;
					}
					NodeId Stmt = Next;
					while(IsPrefix(Stmt) || IsPrefix(Syntax.GetChild(Stmt, 0))) {
						Stmt = IsPrefix(Stmt) ? Syntax.GetNextNamedSibling(Stmt) : Syntax.GetChild(Stmt, 0);
					}
					// 宣言の修飾と紛れる式，前置より弱い二項の式又は代入かの返戻
					return Syntax.IsWord(Head, Word::StmtDeclHead) || Syntax.Is(Stmt, Role::BinaryExpr) ||
					Syntax.Is(Stmt, Role::UnfieldedOperator) || Syntax.Is(Stmt, Role::AssignmentOperation);
				}();
				// 添字の前の改行が型引数と比較の読みを分ける境界，語の演算子の前の改行が名前と演算子の読みを分ける境界と，改行がアノテーションの付く範囲を決める境界（整形仕様 2.1）
				if(
					CoversStmt || Has(Role::OperandHeadedAccess) && HasNextRole(Role::OpeningBracketToken) &&
					Syntax.Is(Syntax.GetLastNamedChild(Prev), Role::TypeArgList) && GapStart < GapEnd &&
					CodeText.substr(GapStart, GapEnd - GapStart).find('\n') != std::string_view::npos ||
					BrokenWord != NoNode && Syntax.Nodes[BrokenWord].Facts.IsKeywordName
				) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, BoundaryKind::Preserved, "\n", PreservedSrc::HiddenContent});
					continue;
				}
				// 両方の文法で読みの分かれる範囲の前は，何方の読みでもトークンの区切である（整形仕様 3.1）
				// 行を改めて始まり行コメントで終わる範囲は，古典スクリプトの読みで独立コメントの為，前の改行を保つ（整形仕様 8.1）
				// 待機の語は，何方の読みでも語で始まる為に含めない
				if(
					const LexemeRestoration *const Range =
					Syntax.Nodes[FirstLeaf[Next]].Facts.DoesEndWithLineComment && !Syntax.Is(FirstLeaf[Next], Role::AwaitVal) ?
					SrcTree.GetRestorationAt(Sources[FirstLeaf[Next]].Start, Sources[FirstLeaf[Next]].End, true) :
					nullptr;
					Range
				) {
					const std::string Gap = OriginalGap(GapStart, GapEnd, HasSynthetic);
					const bool IsOwnLine = !Range->IsSplitStmtEnd && std::ranges::any_of(
						Reading.CommentLineBreaks,
						[&Gap](const std::string_view Break) -> bool {
							// 行の終端の有無の返戻
							return Gap.find(Break) != std::string::npos;
						}
					);
					if(IsOwnLine) {
						Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, BoundaryKind::Preserved, "\n", PreservedSrc::ErrorBoundary});
					} else Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, BoundaryKind::RequiredSpace});
					continue;
				}
				// トークン列は空白の有無又は記号同士の密着だけを記録し，コメントもソース側では空白の区切として扱う
				// 解析用に補っただけの間隙は原文で密着した境界
				// リテラルの開きと同じ綴りの記号（Rust の生存期間・ラベルの `'`）は，後のトークンと離すとトークンの読みが変わる為に隣接を保つ（トークン間空白仕様 3.4）
				// 評価しない値の前置の記号は，後の値へ密着すると符号付の数・名前と別のトークンに為る為，隣接だけを記録する（整形仕様 2.1，トークン間空白仕様 1.2）
				// コメントだけを挟む物は，コメントが記号と値を分ける為，下でコメントを挟む境界と記録する（整形仕様 5.3.3）
				const bool IsGlued =
				GapEnd <= TokenEnd || !InsertedCounts.empty() && InsertedCounts[GapEnd] - InsertedCounts[TokenEnd] == GapEnd - TokenEnd;
				// 呼出とも読める宣言子の開きは，型との境界か実引数との境界かで空白が異なる（整形仕様 5.4）
				const bool IsDisputedCall = HasPrevRole(Role::TypeName) && HasNextRole(Role::FunctionDeclarator) &&
				Syntax.Is(Syntax.GetChild(Next, 0), Role::ParenthesizedDeclarator) &&
				Syntax.Is(Syntax.GetParentOf(Node.Parent), Role::MacroCall);
				if(
					!Contexts[Id].IsInQuotedText && (
						IsDisputedCall || Node.Facts.TokenSpacing == TokenSpacingMode::Whitespace ||
						Contexts[Id].InfixReach.IsInRawVal && Has(Role::UnaryOperation) &&
						(IsGlued || !OriginalGap(TokenEnd, GapEnd, HasSynthetic).empty()) || Node.Facts.TokenSpacing == TokenSpacingMode::Tokens &&
						Syntax.Nodes[LastLeaf[Prev]].Facts.TokenSpacing == TokenSpacingMode::Whitespace &&
						Syntax.Nodes[FirstLeaf[Next]].Facts.TokenSpacing == TokenSpacingMode::Whitespace ||
						Node.Facts.TokenSpacing == TokenSpacingMode::Punctuation && Syntax.Is(LastLeaf[Prev], Role::JointPunctuationToken) && (
							Syntax.Is(FirstLeaf[Next], Role::JointPunctuationToken) || std::ranges::any_of(
								Reading.Literals,
								// 前の記号がリテラルの開きと同じ綴りかの照合
								[&Syntax, &LastLeaf, Prev](const LiteralReading &Literal) -> bool {
									// 開きの綴りとの一致の返戻
									return Literal.Open == Syntax.Nodes[LastLeaf[Prev]].Lexeme;
								}
							)
						)
					)
				) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, IsGlued ? BoundaryKind::TokenGlued : BoundaryKind::TokenSpaced});
					continue;
				}
				// 宣言としか読めない式の記号は後の名前へ付け，読みを確定出来ない式の記号の前後は原文の空白の有無を保つ（トークン間空白仕様 1.2，2.6）
				if(IsDisputedArg) {
					const bool ShouldGlue = IsDeclaratorArg ? !Syntax.HasField(Next, ChildRole::Operator) : IsGlued;
					Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, ShouldGlue ? BoundaryKind::TokenGlued : BoundaryKind::TokenSpaced});
					continue;
				}
				// 原文で離れて居たトークンが，空白無で繋ぐと別のトークンへ融合する境界は必須の空白（トークン間空白仕様 1.2 の第３段階，整形仕様 2.1）
				// 後の子の次の兄弟が後の子へ原文で密着して居るか（整数の後の点の融合は其の後の字で決まる）
				const bool IsFollowerGlued =
				Idx + 1 < Node.Children.size() && OwnedEdges[Next].second >= OwnedEdges[Node.Children[Idx + 1]].first;
				// 単項の符号を被除数から離す境界（整形仕様 2.1）
				const auto IsSpacedDividendSign = [&] -> bool {
					// 被除数と其の前に離れた符号の判定結果の返戻
					return !IsGlued && Idx == 1 && Rules.HasSpacedDimensionSigns && Has(Role::UnaryOperation) &&
					Rules.CanFuseOperatorChar(Syntax.GetFirstChar(Prev)) &&
					(std::isdigit(Syntax.GetFirstChar(Next)) || Syntax.GetFirstChar(Next) == '.') && IsDividend(SrcTree, OwnedEdges[Id].second);
				};
				// 記号其の物を受手とする参照は，記号の後の空白を除くと，記号を前置の演算子とする式に読みが変わる（整形仕様 2.1）
				const bool IsOperatorReceiver = Has(Role::Member) && Idx == 1 && Rules.GetTokenDef(Syntax.GetLexemeOf(Prev)) &&
				Rules.CanFuseOperatorChar(Syntax.GetFirstChar(Prev)) &&
				Rules.Operators.MemberAccess.find(static_cast<char>(Syntax.GetFirstChar(Next))) != std::string_view::npos;
				// 前後へ密着の儘置き直すコメントは，其れ自体がトークンを分ける為，空白を要しない（整形仕様 5.3.3）
				if(
					!IsGlued && !Contexts[Id].IsInQuotedText &&
					(IsOperatorReceiver || CanFuseAdjacentTokens(Syntax, Prev, Next, IsFollowerGlued)) && !Separated.IsJointSeparatedAt(TokenEnd) ||
					IsSpacedDividendSign()
				) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, BoundaryKind::RequiredSpace});
					continue;
				}
				// 文字列の直接の子に為る補間の区切の内側は，値の本文でなくコードの空白として扱う
				if(
					HasInterpolation && IsInterpolated[Id] && !Contexts[Id].IsInQuotedText && (
						HasPrevRole(Role::InterpolationOpenToken) || HasNextRole(Role::InterpolationCloseToken) ||
						HasPrevRole(Role::OpeningBraceToken) || HasNextRole(Role::ClosingBraceToken) || HasNextRole(Role::ClosingParenToken)
					)
				) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back(
						{
							Idx,
							Reading.ShouldKeepInterpolationHead && HasPrevRole(Role::OpeningBraceToken) ?
							BoundaryKind::NoBreak :
							BoundaryKind::NoInlineSpace
						}
					);
					continue;
				}
				// 原文で密着し，補間を含んで１つの値・名前を成す断片の境界かの判定（トークン間空白仕様 3.1）
				// 演算の被演算子等の内側に在る補間は，境界を持つ親の直接の子に為らない為，端の葉で確かめる
				const auto IsGluedFragment = [&] -> bool {
					// 名前を持つ部分木同士の密着でない境界の返戻
					if(!IsGlued || !Syntax.IsNamed(Prev) || !Syntax.IsNamed(Next)) return false;
					const NodeId Open = FirstLeaf[Next], Close = LastLeaf[Prev];
					// 語の末尾に取り込まれた演算子は結合が未確定の為，後の文字列との密着を保つ（トークン間空白仕様 3.3）
					// 評価しない値の，規則の先頭の名前でない語へ密着する丸括弧（離すと，関数の開きのトークンが名前と括弧に分かれる）の返戻
					if(
						HasNextRole(Role::StrLikeAll) && Syntax.Is(Close, Role::UnitText) && Rules.CanFuseOperatorChar(Syntax.GetLastChar(Close)) ||
						Contexts[Id].InfixReach.IsInRawVal && !Has(Role::CallExpr) && (Idx > 1 || !HasPrevRole(Role::NamedKeyword)) &&
						Close != NoNode && Syntax.IsNamed(Close) && Syntax.IsTokenRole(Open, Role::OpeningParenToken)
					) return true;
					const std::string_view Word = Syntax.GetLexemeOf(Open), Before = Syntax.GetLexemeOf(Close);
					// 色の綴りの後へ名前の続くハッシュのトークン (`#121px`) と，点の後の名前 (`2.c`) の，文法が分けた途中の返戻
					if((Before.starts_with('#') || Before.ends_with('.')) && SyntaxRules::CanFuseDimensionTokens('#', Word)) return true;
					// 前の値へ密着する，数でないメンバー参照の照合 (`(b).c`)
					if(HasNextRole(Role::UnitText)) {
						// メンバー参照で始まる語の返戻
						if(Word.size() > 1 && Word.front() == '.' && !std::isdigit(static_cast<unsigned char>(Word[1]))) return true;
					}
					// 補間を持たない入力の返戻
					if(!HasInterpolation) return false;
					const bool IsBeforeInterpolation = IsInterpolationEdge(Open, true);
					// 本体の開きの前と，本体で終わる部品の後の境界の返戻
					if(
						!IsBeforeInterpolation && Syntax.IsTokenRole(Open, Role::OpeningBraceToken) ||
						Close != NoNode && Syntax.Is(Syntax.GetParentOf(Close), Role::Block)
					) return false;
					// 補間を子に持つ値の内側と，補間の閉じの後の境界の返戻
					if(IsInterpolated[Id] || IsInterpolationEdge(Close, false)) return true;
					// 前の文・規則が終わる境界を除く，補間の開きの前かの返戻
					return IsBeforeInterpolation && Close != NoNode && !Syntax.IsTokenRole(Close, Role::StmtTerminatorToken) &&
					!Syntax.IsTokenRole(Close, Role::ClosingBraceToken);
				};
				// 関数の実引数の中で，原文で密着する，カンマでない記号の間かの判定（離すと別のトークン・値に為る，トークン間空白仕様 1.2）
				const auto IsGluedDelimiter = [&] -> bool {
					// 開き・閉じの内側に接しない，名前を持たないトークン同士の返戻
					return IsGlued && Has(Role::CallArgs) && Idx > 1 && Idx + 1 < Node.Children.size() && !Syntax.IsNamed(Prev) &&
					!Syntax.IsNamed(Next) && !HasPrevRole(Role::CommaToken) && !HasNextRole(Role::CommaToken);
				};
				// 評価しない値の中で，離すと符号付の数・名前と別のトークンに為る加減算の記号の前後かの判定（整形仕様 2.1，6.2）
				const auto IsObservedSign = [&] -> bool {
					// 評価しない値の二項演算の，密着する境界でない物の返戻
					if(!IsGlued || !Contexts[Id].InfixReach.IsInRawVal || !Has(Role::BinaryOperation)) return false;
					// 境界に接する演算子の子の番号
					const uint32_t Operator = Syntax.IsNamed(Next) ? Idx - 1 : Idx;
					// 両側に被演算子を持つ演算子に接しない境界の返戻
					if(!Operator || Operator + 1 >= Node.Children.size() || Syntax.IsNamed(Node.Children[Operator])) return false;
					const char Sign = static_cast<char>(Syntax.GetFirstChar(Node.Children[Operator]));
					const NodeId Right = Node.Children[Operator + 1];
					const std::string_view Text = SrcTree;
					const uint32_t Start = OwnedEdges[Right].first;
					// 加減算の記号へ右の被演算子が密着しない境界の返戻
					if(
						Rules.PrefixFormInfixChars.find(Sign) == std::string_view::npos || Start >= Text.size() ||
						OwnedEdges[Node.Children[Operator]].second != Start
					) return false;
					const unsigned char Lead = static_cast<unsigned char>(Text[Start]);
					// 数・補間と，負号で始まる名前に為る字の返戻
					return std::isdigit(Lead) || Lead == '.' || HasInterpolation && IsInterpolationEdge(FirstLeaf[Right], true) ||
					Sign == '-' && (Rules.IsFusionNameStart(Lead) || Lead == '-' || Lead == '\\' || Lead > 0X7F);
				};
				// 三項の `?` に対応する `:` は，名前と値を分ける `:` でなく，前後へ空白を置く中置の記号である（トークン間空白仕様 2.1）
				if(Rules.IsWhitespaceSemantic && Has(Role::NormColon)) {
					if(HasPrevRole(Role::CommaToken) || HasPrevRole(Role::StmtTerminatorToken)) OpenConds = 0;
					else if(HasPrevRole(Role::UnitText) && Syntax.GetFirstChar(Prev) == '?') ++OpenConds;
					if(OpenConds && HasNextRole(Role::ColonToken)) {
						--OpenConds;
						Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, BoundaryKind::RequiredSpace});
						continue;
					}
				}
				// 綴りの儘観測される値の中で，波括弧の囲みの内側へ密着する境界かの判定（整形仕様 6.2）
				const auto IsObservedBrace = [&] -> bool {
					// 規則の本体でない囲みの，開きの後と閉じの前の返戻
					return IsGlued && Contexts[Id].InfixReach.IsInObservedVal && !Has(Role::Block) &&
					(HasPrevRole(Role::OpeningBraceToken) || HasNextRole(Role::ClosingBraceToken));
				};
				// 埋込式を持つ文字列の本文の境界と C# の書式の後の境界（間隙が文字列の値）と，文法のトークンに無いテキストを挟む境界は，コメントを除いた原文の間隙を保つ
				// 宣言の終端との空の間隙は値の本文でない為，補間の本文の境界に含めない
				// 文字列又は補間の直接の子に為る実引数の並びのカンマの前後は，値の本文でなくコードの空白として扱う
				// 空白の追加が意味を変える記法の値・セレクターは，原文で密着する名前・値の断片だけを保ち，本体の開きと記号の前後は通常の規則で決める
				if(
					Contexts[Id].IsInQuotedText || (
						Rules.IsWhitespaceSemantic ?
						IsGluedFragment() || IsGluedDelimiter() || IsObservedSign() || IsObservedBrace() :
						HasInterpolation && IsInterpolated[Id] && !HasPrevRole(Role::CommaToken) && !HasNextRole(Role::CommaToken) &&
						!(GapStart == GapEnd && Has(Role::TypedDecl) && Syntax.IsWord(Next, Word::StmtEnd)) && (
							!IsInterpolatedCode ||
							(HasPrevRole(Role::StrInterpolation) || HasNextRole(Role::StrInterpolation)) && !HasPrevRole(Role::Block) &&
							!HasNextRole(Role::Block)
						)
					) || HasPrevRole(Role::InterpolationFormat) || HasOpaqueHidden(SrcTree, Src, Node.Facts.TokenSpacing, GapStart, GapEnd, Gaps)
				) {
					std::string Gap = OriginalGap(KeptStart, GapEnd, HasSynthetic);
					std::optional<std::string> Stripped = CommentFreeGap(SrcTree, Separated, KeptStart, GapEnd, CommentRanges);
					std::string Preserved;
					if(Stripped && *Stripped != Gap) Preserved = std::move(*Stripped);
					else if(HasSynthetic && !Stripped) {
						// 合成グループの境界では，挿入したトークンを除く前の間隙と比較する既存の契約
						Preserved = Separated.BuildSeparatedText(SrcTree, KeptStart, GapEnd);
						if(Preserved == Gap) Preserved = std::move(Gap);
					// 取得済の間隙を再使用し，解析用に挿入したトークンが未除去の時だけ原文へ戻す
					} else Preserved = HasSynthetic || Inserted.empty() ? std::move(Gap) : OriginalGap(KeptStart, GapEnd);
					Node.Facts.EditExtra().Boundaries.Edit().push_back(
						{
							Idx,
							BoundaryKind::Preserved,
							std::move(Preserved),
							GapSources[Id] == PreservedSrc::HiddenContent && HasPrevRole(Role::InterpolationFormat) ?
							PreservedSrc::LiteralContent :
							GapSources[Id]
						}
					);
					continue;
				}
				// 処理系で行端の読みが分かれる本文は，原文の子の境界だけを改行する
				if(HasDisputedText) {
					const std::string Gap = OriginalGap(GapStart, GapEnd, HasSynthetic);
					Node.Facts.EditExtra().Boundaries.Edit().push_back(
						{
							Idx,
							BoundaryKind::Preserved,
							std::string(static_cast<size_t>(std::count(Gap.begin(), Gap.end(), '\n')), '\n'),
							PreservedSrc::RenderedLineEdges
						}
					);
					continue;
				}
				// 値の無いカスタムプロパティーは，コロンと終端の間の原文の空白を値として残す（整形仕様 6.2）
				// 文の終端の前のコメントは終端の先行として空白の後へ置く為，コメントだけの間隙にも同じ空白を置く
				// 括弧の中の組は，組の末尾のコロンと，親が持つ閉括弧の間が其の値の位置に当たる
				// 閉括弧の前のコメントはコロンの後へ空白と共に置く為，空白だけの間隙にだけ空白を置く
				if(
					(
						Node.Facts.DoesObserveValTokens && HasPrevRole(Role::ColonToken) ||
						Syntax.Nodes[Prev].Facts.DoesObserveValTokens && Syntax.IsTokenRole(Syntax.Nodes[Prev].Children.back(), Role::ColonToken)
					) && (HasNextRole(Role::StmtTerminatorToken) || HasNextRole(Role::ClosingParenToken))
				) {
					if(
						GapStart < GapEnd && (
							HasNextRole(Role::StmtTerminatorToken) ||
							std::ranges::all_of(std::string_view(SrcTree).substr(GapStart, GapEnd - GapStart), IsCssWhitespace)
						)
					) Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, BoundaryKind::RequiredSpace});
					continue;
				}
				if(
					Has(Role::NameParts) || Has(Role::AnnotationParts) && !(
						Syntax.IsAny(Prev, {Role::ConstructorInvocation, Role::UserType}) &&
						Syntax.IsAny(Next, {Role::ConstructorInvocation, Role::UserType})
					)
				) {
					// 名前とアノテーションの部品を同行で密着させる境界の記録
					Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, BoundaryKind::NoInlineSpace});
					continue;
				}
				// マクロ規則の外側は通常の空白規則に委ね，内部のトークン列だけを保つ
				if(Has(Role::MacroRuleDef) || !ShouldPreserveAdjacency(Syntax, Id, Next)) continue;
				const bool IsGapEmpty = OriginalGap(TokenEnd, GapEnd, HasSynthetic).empty();
				// コメントの端に接し，後に数が続く加減算の演算子の前後かの判定
				// 処理系は其の演算子を符号と読まず，隣接に依らず演算と確定する（整形仕様 2.1，トークン間空白仕様 3.3，評価しない値の物を除く）
				const auto IsNumInfixBesideComment = [&] -> bool {
					// 隣接で読みの決まる中置の演算でない場合の返戻
					if(
						!Rules.IsWhitespaceSemantic || !Has(Role::AdjacencySensitiveInfix) || Contexts[Id].InfixReach.IsInRawVal ||
						Syntax.IsInSpacedInfixScope(Id)
					) return false;
					// 境界に接する演算子の子の番号
					const uint32_t Operator = Syntax.IsNamed(Next) ? Idx - 1 : Idx;
					// 両側に被演算子を持つ加減算の演算子でない場合の返戻
					if(
						!Operator || Operator + 1 >= Node.Children.size() || Syntax.IsNamed(Node.Children[Operator]) ||
						Rules.PrefixFormInfixChars.find(Syntax.GetFirstChar(Node.Children[Operator])) == std::string_view::npos
					) return false;
					const std::string_view Text = SrcTree;
					const uint32_t Left = OwnedEdges[Node.Children[Operator - 1]].second, Right = OwnedEdges[Node.Children[Operator + 1]].first;
					const std::pair<uint32_t, uint32_t> Edge = OwnedEdges[Node.Children[Operator]];
					// 演算子の密着する補間・単位でない左辺と，数で始まる右辺を持ち，演算子の何れかの端がコメントに接する事の返戻
					return Left && (Edge.first > Left || Text[Left - 1] != '}') && !SyntaxRules::IsUnitSign(Text, Edge.first) &&
					Right < Text.size() && (std::isdigit(static_cast<unsigned char>(Text[Right])) || Text[Right] == '.') && (
						Edge.first > Left && Text[Edge.first - 1] == '/' && Separated.IsSeparatedAt(Edge.first - 1) ||
						Edge.second < Right && Separated.IsSeparatedAt(Edge.second) && Text[Edge.second] == '/'
					);
				};
				// 空白の追加が意味を変える記法の，構文の語のトークン（値・セレクターの断片に為らない）かの判定
				const auto IsKeyword = [&](const NodeId Token) -> bool {
					// 名前の無い葉の先頭の字の判定結果の返戻
					return !Syntax.IsNamed(Token) && Syntax.Nodes[Token].Children.empty() && Rules.IsKeywordLead(Syntax.GetFirstChar(Token));
				};
				// 補間を含む演算で，記号と被演算子の実際の隣接で読みが決まる境界
				const bool IsInterpolationSeparator = Node.Facts.GetExtra().HasInterpolatedOperand &&
				Rules.InterpolationSeparatorChars.find(Syntax.GetFirstChar(Syntax.IsNamed(Next) ? Prev : Next)) != std::string_view::npos;
				// コメントを空白無で挟む境界（融合する境界と，演算子に接するコメントだけの隙間で其のコメントの端が演算子の読みに関わる物，整形仕様 5.3.3）と，空白無で接する境界と，其の他の境界の記録
				// 構文の語とコメントだけを挟む隣のトークンは，別のトークンと確定して居る為，通常の空白で区切る
				const BoundaryKind Kind =
				IsNumInfixBesideComment() || Rules.IsWhitespaceSemantic && !Contexts[Id].InfixReach.IsInRawVal && IsGapEmpty && !IsGlued &&
				(IsKeyword(Prev) || IsKeyword(Next)) ?
				BoundaryKind::Spaced :
				IsSeparatedBefore[FirstLeaf[Next]] || IsGapEmpty && !IsGlued && Syntax.IsSpacedInfixSeparator(Id, Idx) ?
				BoundaryKind::Separated :
				IsGapEmpty && (IsGlued || !IsInterpolationSeparator) ? BoundaryKind::Glued : BoundaryKind::Spaced;
				Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, Kind});
			}
			// 終端を後で補う値の無いカスタムプロパティーも，コロンの後の原文の空白を値として末尾の境界へ残す
			if(Node.Facts.DoesObserveValTokens && Syntax.IsTokenRole(Node.Children.back(), Role::ColonToken)) {
				const std::string_view Text = SrcTree;
				if(
					const uint32_t After = OwnedEdges[Node.Children.back()].second;
					After < Text.size() && (IsCssWhitespace(Text[After]) || Text[After] == '/')
				) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back({static_cast<uint32_t>(Node.Children.size()), BoundaryKind::RequiredSpace});
				}
			}
			// 子の番号順への両端と内部の境界の整列（組立時は二分探索）
			if(!Node.Facts.GetExtra().Boundaries.GetView().empty()) {
				std::pmr::vector<SemanticBoundary> &Boundaries = Node.Facts.EditExtra().Boundaries.Edit();
				std::sort(
					Boundaries.begin(),
					Boundaries.end(),
					[](const SemanticBoundary &Left, const SemanticBoundary &Right) -> bool {
						// 子の番号の大小の返戻
						return Left.Before < Right.Before;
					}
				);
			}
		}
		// 生成する空白・括弧と宣言の統合の条件は入力側で求める
		// 空白又は実引数の読替を持たない入力では，空の判定結果で子の境界を走査し直さない
		if(HasReadingSpaces) ProjectReadings(Syntax, Reading, Sources, FirstChars, HasReadingCalls, Readings);
		RecordAngleParens(Syntax, Readings);
		if(Reading.HasShortVarDecls) RecordGoBindingFacts(Syntax);
		// 終了
		return;
	}

	/**
	 * ファイルの先頭のメタデータの終わりの取得関数
	 * `---` か `+++` だけの行で始まり，同じ区切（`---` は `...` も可）だけの行で終わる範囲を読む
	 * 範囲の長さ B に対し O(B)
	 * @param Text ファイルのテキスト
	 * @return 終端の区切の終わり（範囲が無ければ０）
	 */
	size_t SourceProjector::GetFrontMatterEnd(const std::string_view Text) {
		std::string_view Mark;
		for(size_t Start = Text.starts_with("\xEF\xBB\xBF") ? 3 : 0; Start < Text.size();) {
			const size_t End = std::min(Text.find('\n', Start), Text.size());
			const std::string_view Line = Text.substr(Start, End - Start);
			const std::string_view Word = Line.substr(0, Line.find_last_not_of(" \t\r") + 1);
			if(Mark.empty()) {
				// 区切で始まらないテキストの返戻
				if(Word != "---" && Word != "+++") return 0;
				Mark = Word;
			// 終端の区切の終わりの返戻
			} else if(Word == Mark || Mark == "---" && Word == "...") return Start + Word.size();
			Start = End + 1;
		}
		// 終端の無い事の返戻
		return 0;
	}

	/**
	 * 位置を含む原文の儘保つ範囲の終わりの取得関数
	 * 範囲の数 R に対し O(log(R + 1))
	 * @param Kept 始まりの昇順に並び，終わりを前の範囲の終わり以上に揃えた範囲
	 * @param Pos 照会する位置
	 * @return 範囲の終わり（位置を含む範囲が無ければ０）
	 */
	size_t SourceProjector::GetKeptEnd(const std::span<const std::pair<size_t, size_t>> Kept, const size_t Pos) {
		const std::span<const std::pair<size_t, size_t>>::iterator Next =
		std::ranges::upper_bound(Kept, Pos, {}, &std::pair<size_t, size_t>::first);
		// 直前の範囲が位置を含む場合の其の終わりの返戻
		return Next == Kept.begin() || std::prev(Next)->second <= Pos ? 0 : std::prev(Next)->second;
	}

	/**
	 * ドキュメントの表示境界の投影関数
	 * パーサーの木と投影のノード数 V，子の総数 E，読むトークンの長さ B と原文の儘保つ範囲の数 R に対し平均 O(B + (V + E) log(R + 1))
	 * @param SrcTree 解析済のドキュメント
	 * @param Syntax 表示の空白と逐語内容を記録する構文
	 * @param Sources ノードの原文の出所
	 * @param RecordedNodes 投影の記録順のパーサーノード
	 * @param ExtraNodes 記録と異なる投影ノード
	 * @param HasFilePreamble ファイル先頭のバイト列として読むか
	 * @return 原文の儘保つ範囲（始まりの昇順に並び，終わりを前の範囲の終わり以上に揃える）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::invalid_argument 呼出先へ渡す投影の引数が契約を満たさない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	std::vector<std::pair<size_t, size_t>> SourceProjector::RecordMarkupFacts(
		const ::ParsedTree &SrcTree,
		SyntaxModel &Syntax,
		const std::vector<Origin> &Sources,
		const ParsedNodes RecordedNodes,
		const std::span<const TSNode> ExtraNodes,
		const bool HasFilePreamble
	) {
		// パーサーの木の要素の表示の事実
		struct ElementFacts {
			GrammarProfile::MarkupContext ChildContext = GrammarProfile::MarkupContext::Html; // 子を読む文脈
			uint8_t Traits = 0; // 表示と内容の性質
			bool IsHtml = false; // HTML の名前空間の要素か
			bool IsXml = false; // XML の契約の文脈に在るか
			bool HasUnquotedTail = false; // 自己終端の斜線の前の属性値が引用符を持たないか
			bool IsInOpenTag = false; // 開始タグが，`>` で閉じない前のタグの続きに在る要素か，其の中の要素か
			uint32_t ForeignRoot = 0; // 属する外来内容の最も外の要素（HTML の要素は０）
		};
		// 親から継承する空白保持・XML の契約の文脈
		std::vector<uint8_t> Traits(Syntax.GetNodeCount());
		std::vector<bool> IsPreserved(Syntax.GetNodeCount()), IsXml(Syntax.GetNodeCount());
		std::vector<NodeId> Parents(Syntax.GetNodeCount(), NoNode);
		std::vector<uint32_t> Rebuilds(Syntax.GetNodeCount(), std::numeric_limits<uint32_t>::max());
		RewritePlan Plan;
		const GrammarProfile &Profile = SrcTree.GetProfile();
		const ReadingRules &Reading = Profile.GetReading();
		const KindDef *const OpenTag = Profile.FindKindWithRole(Role::StartTag);
		const KindDef *const StrayCloseTag = Profile.FindKindWithRole(Role::ErroneousEndTag);
		const KindDef *const CloseToken = Profile.FindKindWithRole(Role::GreaterThanToken);
		const std::string_view CloseSpelling = Profile.GetSymbolName(Profile.FindSymbolWithRole(Role::GreaterThanToken)); // トークンのノード名は其のテキスト
		// ドキュメントの規則が既定の表示を変え得て空白の現れ方が未確定か，規則が要素を流し込みの外へ置き得るか，空白保持の規則の対象を決めれず全てを保つか
		bool HasUnresolvedDisplay = false, HasFlowRule = false, IsWhollyPreserved = false;
		std::vector<std::string> RuleTargets; // ドキュメント内の空白保持の規則が対象とする要素名・クラス・ID
		size_t EncodingPrefixEnd = 0; // 後続の宣言を先頭の読取範囲へ入れない為に保持する境界
		std::vector<NodeId> SelfClosingVoids; // 閉じの記法を正規化する空要素の自己終了のタグ
		// 記録した記号の文法の定義の役割の判定
		const auto IsAt = [&Profile](const ParsedChild &Node, const Role Wanted) -> bool {
			// 役割の有無の返戻
			return Profile.GetKindOf(Node.Symbol).Roles.test(static_cast<size_t>(Wanted));
		};
		// 名前付の子のテキストの取得
		const auto GetNamedText = [&SrcTree](const std::span<const ParsedChild> Parts, size_t Skipped) -> std::string {
			// 指定した順番の名前付の子のテキストの返戻
			for(const ParsedChild &Part : Parts) if(Part.IsNamed && !Skipped--) return std::string(SrcTree.GetView(Part.Node));
			// 該当する子の無い事の返戻
			return {};
		};
		// 属性値の引用符の除去
		const auto Unquote = [](std::string &Val) -> void {
			if(Val.size() > 1 && (Val.front() == '\'' || Val.front() == '"')) Val = Val.substr(1, Val.size() - 2);
			// 終了
			return;
		};
		// 要素の表示の事実の収集
		// 保護した要素の表示と其の中身の表示規則も外側の空白の扱いを決める為，投影した要素だけでなくパーサーの木の全ての要素から読む（整形仕様 5.4，5.6）
		std::vector<ElementFacts> Elements(SrcTree.GetRelationCount());
		std::unordered_set<uint32_t> MixedRoots; // HTML の内容として読まれ得る要素を中に持つ，外来内容の最も外の要素
		std::optional<uint32_t> OpenTagEnd; // 直前の `>` で閉じないタグの，パーサーが閉じを補った位置
		for(uint32_t Idx = 1; Idx < Elements.size(); ++Idx) {
			ElementFacts &Element = Elements[Idx];
			const ElementFacts &Outer = Elements[SrcTree.Syntax.Relations->Parents.Records[Idx].Parent];
			Element.ChildContext = Outer.ChildContext;
			Element.IsXml = Outer.IsXml;
			Element.IsInOpenTag = Outer.IsInOpenTag;
			Element.ForeignRoot = Outer.ForeignRoot;
			const ParsedChild &Node = SrcTree.GetNodeAt(Idx);
			const std::span<const ParsedChild> Parts = SrcTree.GetChildrenAt(Idx);
			if(Node.IsMissing && IsAt(Node, Role::GreaterThanToken)) OpenTagEnd = Node.GetStart();
			if(!IsAt(Node, Role::MarkupContainer) || Parts.empty()) continue;
			const ParsedChild &Tag = Parts.front(), &Last = Parts.back();
			Element.IsInOpenTag = Element.IsInOpenTag || OpenTagEnd && *OpenTagEnd <= Tag.GetStart() &&
			std::string_view(SrcTree).substr(*OpenTagEnd, Tag.GetStart() - *OpenTagEnd).find(CloseSpelling) == std::string_view::npos;
			const std::span<const ParsedChild> Attributes = SrcTree.GetChildrenAt(Tag.Relation);
			std::string Lower = GetNamedText(Attributes, 0);
			ToLowerAscii(Lower);
			const GrammarProfile::MarkupContext Context = GrammarProfile::GetMarkupContext(Outer.ChildContext, Lower);
			Element.IsHtml = Context == GrammarProfile::MarkupContext::Html;
			const uint8_t HtmlTraits = GrammarProfile::GetMarkupTraits(Lower);
			if(Element.IsHtml) {
				Element.Traits = HtmlTraits;
				Element.ForeignRoot = 0;
			} else {
				Element.Traits = HtmlTraits & GrammarProfile::Block ? HtmlTraits & GrammarProfile::Preserve : GrammarProfile::Inline;
				if(!Element.ForeignRoot) Element.ForeignRoot = Idx;
			}
			std::string Encoding;
			bool HasEncoding = false, HasCharset = false, HasContent = false, HasContentType = false, HasDisplayOverride = false;
			// 開始タグの後から終了タグの前迄の本文（終了タグを持たない要素は要素の終わり迄）
			const uint32_t ContentEnd = Parts.size() > 1 && IsAt(Last, Role::MarkupClose) ? Last.GetStart() : Node.End;
			const StyleFacts Rules =
			GrammarProfile::ReadMarkupRules(Context, Lower, std::string_view(SrcTree).substr(Tag.End, ContentEnd - Tag.End), RuleTargets);
			HasUnresolvedDisplay = HasUnresolvedDisplay || Rules.HasDisplayOverride;
			HasFlowRule = HasFlowRule || Rules.HasFlowOverride;
			IsWhollyPreserved = IsWhollyPreserved || Rules.ShouldPreserveWhitespace;
			for(size_t Attribute = 0; Attribute < Attributes.size(); ++Attribute) {
				const std::span<const ParsedChild> Pair = SrcTree.GetChildrenAt(Attributes[Attribute].Relation);
				if(Pair.empty()) continue;
				std::string NameText = GetNamedText(Pair, 0), Val = GetNamedText(Pair, 1);
				if(Attribute + 1 < Attributes.size() && IsAt(Attributes[Attribute + 1], Role::SelfClosingTagToken)) {
					Element.HasUnquotedTail = !Val.empty() && Val.front() != '\'' && Val.front() != '"';
				}
				Unquote(Val);
				// HTML の表示の儘とする XML の契約の記録
				if(Profile.IsSpelling(NameText, Word::NamespaceAttribute) && Val == Reading.NativeNamespaceVal) Element.IsXml = true;
				ToLowerAscii(NameText);
				HasCharset = HasCharset || NameText == Reading.EncodingCharsetAttribute;
				HasContent = HasContent || NameText == Reading.EncodingContentAttribute;
				HasContentType =
				HasContentType || NameText == Reading.EncodingPragmaAttribute && IsHtmlNameEqual(Val, Reading.EncodingPragmaVal);
				if(!HasEncoding && NameText == Reading.MarkupEncodingAttribute) {
					HasEncoding = true;
					if(const std::optional<std::string> Decoded = GrammarProfile::DecodeMarkupAttribute(Val)) Encoding = *Decoded;
				}
				const StyleFacts Facts = Profile.ReadMarkupAttributeFacts(Lower, NameText, Val);
				if(Facts.ShouldPreserveWhitespace) Element.Traits |= GrammarProfile::Preserve;
				if(Facts.HasFlowOverride) Element.Traits |= GrammarProfile::OutOfFlow;
				HasDisplayOverride = HasDisplayOverride || Facts.HasDisplayOverride;
				HasUnresolvedDisplay = HasUnresolvedDisplay || GrammarProfile::HasMarkupDisplayRef(Context, Lower, NameText, Val);
			}
			// 属性で表示が変わり得る要素は，前後の内容を分ける事も表示されない事も確定出来ない為，端と前後の空白の有無を保つ行内の要素と扱う（トークン間空白仕様 3.2.3）
			if(HasDisplayOverride) Element.Traits &= static_cast<uint8_t>(~(GrammarProfile::Block | GrammarProfile::Hidden));
			// `content` 属性だけのメタデータはエンコーディングを宣言せず，先頭のバイト位置を固定する理由に為らない
			if(
				HasFilePreamble && Reading.HasMarkupEncodingPrescan && Lower == Reading.EncodingElementName &&
				Tag.End > Reading.EncodingPrescanBytes && (HasCharset || HasContent && HasContentType)
			) EncodingPrefixEnd = Reading.EncodingPrescanBytes;
			// 空要素が取り込んだ本文は，開始タグの後の兄弟として本来の親の文脈で読む
			if(!(Element.Traits & GrammarProfile::Void) || Element.IsXml) {
				Element.ChildContext = GrammarProfile::GetMarkupChildContext(Context, Lower, Encoding);
			}
			// 外来内容の中のブロックの要素・空要素と，本文を直に持つ図形・式の要素は，HTML の構文解析で外来内容を抜けて表示され得る為，其の外来内容の空白の有無を保つ
			// 別の言語のコードを中身に持つ要素は，外来内容を抜けず，中身を図形・式の並びとも表示する本文とも読まない
			if(!Element.IsHtml && !IsAt(Node, Role::EmbeddedCodeElement)) {
				Element.Traits |= GrammarProfile::GetForeignTraits(Element.ChildContext);
				if(
					Element.Traits & GrammarProfile::Unspaced && (
						HtmlTraits & (GrammarProfile::Block | GrammarProfile::Void) || std::ranges::any_of(
							Parts,
							[&](const ParsedChild &Part) -> bool {
								// 本文かの返戻
								return IsAt(Part, Role::MarkupText);
							}
						)
					)
				) MixedRoots.insert(Element.ForeignRoot);
			}
		}
		// 式の並びの空白を表示しない事は既定の表示に基付く為，要素より後の規則も含めて表示を確定出来ない時は保ち，図形の並びは規則に依らない（トークン間空白仕様 3.2.3）
		if(HasUnresolvedDisplay || !MixedRoots.empty()) {
			for(ElementFacts &Element : Elements) {
				if(
					HasUnresolvedDisplay && Element.ChildContext != GrammarProfile::MarkupContext::Svg || MixedRoots.contains(Element.ForeignRoot)
				) Element.Traits &= static_cast<uint8_t>(~GrammarProfile::Unspaced);
			}
		}
		// 空白保持の規則が対象とし得る要素の空白保持（規則は要素より後にも在る為，全ての規則を読んでから照合する，整形仕様 5.6）
		// 開始タグを省いた要素は木に無い為，其の内容を成す要素かドキュメントの全体で保つ
		if(!RuleTargets.empty()) {
			const std::unordered_set<std::string> Targets(RuleTargets.begin(), RuleTargets.end());
			std::vector<std::string> Names(Elements.size()); // 記録毎の小文字の要素名（要素でなければ空）
			for(uint32_t Idx = 1; Idx < Elements.size(); ++Idx) {
				const std::span<const ParsedChild> Parts = SrcTree.GetChildrenAt(Idx);
				if(!IsAt(SrcTree.GetNodeAt(Idx), Role::MarkupContainer) || Parts.empty()) continue;
				const std::span<const ParsedChild> Attributes = SrcTree.GetChildrenAt(Parts.front().Relation);
				std::string &Lower = Names[Idx];
				Lower = GetNamedText(Attributes, 0);
				ToLowerAscii(Lower);
				if(
					Targets.contains(Lower) ||
					GrammarProfile::IsImpliedStyleTarget(Targets, Lower, Names[SrcTree.Syntax.Relations->Parents.Records[Idx].Parent]) ||
					std::ranges::any_of(
						Attributes,
						[&](const ParsedChild &Attribute) -> bool {
							const std::span<const ParsedChild> Pair = SrcTree.GetChildrenAt(Attribute.Relation);
							// 名前と値を持たない部品の返戻
							if(Pair.empty()) return false;
							std::string NameText = GetNamedText(Pair, 0), Val = GetNamedText(Pair, 1);
							ToLowerAscii(NameText);
							Unquote(Val);
							// 規則の対象のクラス・ID を持つかの返戻
							return GrammarProfile::IsStyleTarget(Targets, NameText, Val);
						}
					)
				) Elements[Idx].Traits |= GrammarProfile::Preserve;
			}
			IsWhollyPreserved = IsWhollyPreserved || GrammarProfile::HasImpliedRootTarget(Targets, Names);
		}
		// 要素の特性と空白保持の継承
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			if(const NodeId OriginalParent = Syntax.GetParentOf(Id); OriginalParent != NoNode) {
				// 空要素が取り込んだ本文は，開始タグの後の兄弟として本来の親の文脈を継承する
				const NodeId Parent =
				Traits[OriginalParent] & GrammarProfile::Void && !IsXml[OriginalParent] && Syntax.GetChild(OriginalParent, 0) != Id ?
				Parents[OriginalParent] :
				OriginalParent;
				Parents[Id] = Parent;
				IsPreserved[Id] = IsPreserved[Parent];
				if(Parent != OriginalParent) {
					// 空要素は終了タグを持たない為，移す終了タグは本来の親を閉じず，対応する開始タグの無い終了タグとして親の内容に置く（整形仕様 7.3）
					if(Syntax.Is(Id, Role::MarkupClose)) Syntax.Nodes[Id].Kind = {StrayCloseTag};
					for(const NodeId Host : {OriginalParent, Parent}) if(Rebuilds[Host] == std::numeric_limits<uint32_t>::max()) {
						Rebuilds[Host] = static_cast<uint32_t>(Plan.Steps.size());
						Plan.Steps.push_back({RewriteKind::RebuildChildren, Host});
					}
				}
			}
			if(!Syntax.Is(Id, Role::MarkupContainer)) continue;
			const ParsedChild *const Record = SrcTree.FindRecordedNode(SrcNode(Sources[Id], RecordedNodes, ExtraNodes));
			if(!Record) continue;
			const ElementFacts &Element = Elements[Record->Relation];
			// 流し込みの外へ置く規則が対象とする要素は照合せず，全ての要素を流し込みの外へ置き得る物とする
			Traits[Id] = Element.Traits | (HasFlowRule ? GrammarProfile::OutOfFlow : GrammarProfile::Inline);
			IsXml[Id] = Element.IsXml;
			IsPreserved[Id] = IsPreserved[Id] || Traits[Id] & GrammarProfile::Preserve;
			// 全体を保護した要素と開始タグは，正規化するタグを持たない
			if(!Syntax.GetChildCount(Id)) continue;
			const NodeId Tag = Syntax.GetChild(Id, 0);
			if(!Syntax.GetChildCount(Tag)) continue;
			// 空要素のタグの正規化の候補（原文の儘保つ先頭の範囲は要素の走査を終えて確定する）
			// 閉じない前のタグの続きの要素と其の中の記法は，前のタグの読みを決める為，正規化しない（整形仕様 5.4）
			if(
				Element.IsHtml && !IsXml[Id] && !Element.IsInOpenTag &&
				Syntax.IsTokenRole(Syntax.GetChild(Tag, Syntax.GetChildCount(Tag) - 1), Role::SelfClosingTagToken)
			) {
				if(Traits[Id] & GrammarProfile::Void) SelfClosingVoids.push_back(Tag);
				// 通常の非空要素の自己終端の斜線は意味を持たず，引用符の無い属性値を終える区切が要る場合だけ空白を保持
				else {
					Syntax.Nodes[Tag].Facts.EditExtra().Boundaries.Edit().push_back(
						{Syntax.GetChildCount(Tag) - 1, Element.HasUnquotedTail ? BoundaryKind::RequiredSpace : BoundaryKind::NoInlineSpace}
					);
				}
			}
		}
		// 原文の儘保つ，エンコーディングの宣言の前の範囲と，サーバー側のタグの中の範囲の収集（整形仕様 2.1，5.6）
		std::vector<std::pair<size_t, size_t>> Kept = ParseAdapter::GetServerTagRanges(SrcTree);
		if(EncodingPrefixEnd) Kept.insert(Kept.begin(), {0, EncodingPrefixEnd});
		for(size_t Idx = 1; Idx < Kept.size(); ++Idx) Kept[Idx].second = std::max(Kept[Idx].second, Kept[Idx - 1].second);
		// 原文の儘保つ範囲の外の空要素のタグの正規化
		for(const NodeId Tag : SelfClosingVoids) {
			if(GetKeptEnd(Kept, Sources[Tag].Start)) continue;
			Syntax.Nodes[Tag].Kind = {OpenTag};
			SyntaxNode &Close = Syntax.Nodes[Syntax.GetChild(Tag, Syntax.GetChildCount(Tag) - 1)];
			Close.Kind = {CloseToken};
			Close.Lexeme = CloseSpelling;
		}
		// 移動元と移動先の子列の再構築
		// 原文順の１走査で移動元と移動先の子列を組み，全ての結付を同じ書換で復元する
		if(!Plan.Steps.empty()) {
			std::vector<NodeId> Pending{Syntax.GetRoot()};
			while(!Pending.empty()) {
				const NodeId Id = Pending.back();
				Pending.pop_back();
				if(const NodeId Parent = Parents[Id]; Parent != NoNode && Rebuilds[Parent] != std::numeric_limits<uint32_t>::max()) {
					GeneratedNode &Target = Plan.Steps[Rebuilds[Parent]].EditInserted();
					const NodeId Original = Syntax.GetParentOf(Id);
					// 原文順を保つ子の移動に伴う，直前の保護境界の引継（整形仕様 5.4）
					if(const SemanticBoundary *const Gap = Syntax.GetNode(Original).Facts.GetBoundaryBefore(Syntax.GetNode(Id).Idx)) {
						SemanticBoundary &Boundary = Target.Facts.EditExtra().Boundaries.Edit().emplace_back(*Gap);
						Boundary.Before = static_cast<uint32_t>(Target.Children.GetSize());
					}
					Target.Children.Add({{}, false, {}, Parent == Original ? Syntax.GetNode(Id).Fields : 0, Id});
				}
				const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
				Pending.insert(Pending.end(), Children.rbegin(), Children.rend());
			}
			Syntax.Apply(Plan);
		}
		// 対象を決めれない空白保持の規則の下では内容の間隙を値として保持し，タグ・属性・独立した所有領域は通常の工程で整形
		if(IsWhollyPreserved) for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) if(!Syntax.Is(Id, Role::EmbeddedCodeElement)) {
			IsPreserved[Id] = true;
		}
		// 暗黙に閉じるブロックの要素と空要素が末尾に取り込んだ空白を親の表示境界へ帰属し，空要素は元の閉トークンの終わりを使う
		// 暗黙に閉じる行内の要素の末尾の空白は其の要素の本文に属し，後に行内の内容が続く場合だけ表示され得る為，要素の端の境界とする
		// 親の終端から継ぐ行内の続きと，後続の描画される兄弟を同じ走査で確定
		// 流し込みの外へ置き得るブロックの要素は，前後の行内の内容を分けるか確定出来ない為，越えて調べる
		const auto CanLeaveFlow = [&Traits](const NodeId Id) -> bool {
			// 流し込みの外へ置き得るブロックの要素かの返戻
			return Traits[Id] & GrammarProfile::Block && Traits[Id] & GrammarProfile::OutOfFlow;
		};
		std::vector<bool> HasInlineFollowing(Syntax.GetNodeCount());
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			bool HasFollowing = HasInlineFollowing[Id] && !(Traits[Id] & (GrammarProfile::Block | GrammarProfile::Unspaced));
			for(const NodeId Child : Syntax.GetChildrenOf(Id) | std::views::reverse) {
				HasInlineFollowing[Child] = HasFollowing;
				if(
					Syntax.Is(Child, Role::MarkupOpen) || Syntax.Is(Child, Role::MarkupClose) || Syntax.Is(Child, Role::CommentNode) ||
					Syntax.Is(Child, Role::MarkupDeclaration) || Traits[Child] & GrammarProfile::Hidden || CanLeaveFlow(Child)
				) continue;
				HasFollowing = !(Traits[Child] & GrammarProfile::Block);
			}
		}
		std::vector<uint32_t> Ends(Syntax.GetNodeCount());
		std::vector<bool> HasInlineTail(Syntax.GetNodeCount()), HasOpenTail(Syntax.GetNodeCount()); // 暗黙に閉じる行内の要素で，末尾の空白を要素の端の境界とするか // 終了タグの無い空白保持の要素で終わり，直後に置く空白が其の本文に為るか
		for(NodeId Id = Syntax.GetNodeCount(); Id--;) {
			const SyntaxNode &Node = Syntax.GetNode(Id);
			Ends[Id] = Sources[Id].End;
			if(!Syntax.Is(Id, Role::MarkupContainer) || Node.Children.empty()) continue;
			HasInlineTail[Id] = !IsPreserved[Id] && HasInlineFollowing[Id] && Node.Parent != NoNode &&
			!(Traits[Id] & (GrammarProfile::Void | GrammarProfile::Block | GrammarProfile::Unspaced)) &&
			!Syntax.Is(Node.Children.back(), Role::MarkupClose);
			if((!IsPreserved[Id] || Traits[Id] & GrammarProfile::Void) && !HasInlineTail[Id]) Ends[Id] = Ends[Node.Children.back()];
			HasOpenTail[Id] = !(Traits[Id] & GrammarProfile::Void) && Syntax.Is(Node.Children.front(), Role::StartTag) &&
			!Syntax.Is(Node.Children.back(), Role::MarkupClose) && (IsPreserved[Id] || HasOpenTail[Node.Children.back()]);
		}
		// 流し込みの外へ置き得るブロックの要素の並びの内，前後に行内の内容を持つ物の境界の空白は，其の内容の間に表示され得る（トークン間空白仕様 3.2.3）
		// 前後の何れかに行内の内容が無い並びの空白は行の端で，既に空白を持つ並びの別の境界の空白は続く空白の１つとして，何れも表示に現れない
		std::vector<bool> HasInlineLeading(Syntax.GetNodeCount()), IsBetweenInline(Syntax.GetNodeCount()); // 前に行内の内容を持つか // 前後に行内の内容を持つか
		std::vector<bool> IsGluedRun(Syntax.GetNodeCount()); // 前後に行内の内容を持つ並びが空白を持たないか
		std::vector<NodeId> Run;
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			bool HasLeading = HasInlineLeading[Id] && !(Traits[Id] & (GrammarProfile::Block | GrammarProfile::Unspaced)), HasGap = false;
			NodeId Prev = NoNode;
			Run.clear();
			// 並びの終わりの記録
			const auto EndRun = [&] -> void {
				if(!HasGap) for(const NodeId Member : Run) IsGluedRun[Member] = true;
				Run.clear();
				HasGap = false;
				// 終了
				return;
			};
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
				HasInlineLeading[Child] = HasLeading;
				if(Prev != NoNode && Ends[Prev] < Sources[Child].Start) {
					HasGap = HasGap || std::ranges::any_of(
						std::string_view(SrcTree).substr(Ends[Prev], Sources[Child].Start - Ends[Prev]),
						[](const char Char) -> bool {
							// 表示で畳む空白の字かの返戻
							return IsCssWhitespace(Char);
						}
					);
				}
				Prev = Child;
				if(
					Syntax.Is(Child, Role::MarkupOpen) || Syntax.Is(Child, Role::MarkupClose) || Syntax.Is(Child, Role::CommentNode) ||
					Syntax.Is(Child, Role::MarkupDeclaration) || Traits[Child] & GrammarProfile::Hidden
				) continue;
				if(CanLeaveFlow(Child)) {
					if(HasLeading && HasInlineFollowing[Child]) {
						IsBetweenInline[Child] = true;
						Run.push_back(Child);
					}
					continue;
				}
				EndRun();
				HasLeading = !(Traits[Child] & GrammarProfile::Block);
			}
			EndRun();
		}
		// 兄弟との間を空白に依らず区切れるブロックの要素かの判定
		const auto IsSeparator = [&](const NodeId Id) -> bool {
			// 空白を持たない並びの物以外のブロックの要素かの返戻
			return Traits[Id] & GrammarProfile::Block && !IsGluedRun[Id];
		};
		const size_t FrontMatterEnd = HasFilePreamble ? GetFrontMatterEnd(SrcTree) : 0; // 終端の行だけで終わる事を読取の条件とするメタデータの終わり（無ければ０）
		// 原文の儘保つ範囲の中で始まる間隙の取得
		const auto GetKeptGap = [&](const uint32_t From, const uint32_t To) -> std::string {
			// 宣言の前の範囲は其の終わり迄，タグの中は全ての間隙の返戻
			return From < To ?
			std::string(SrcTree, From, From < EncodingPrefixEnd ? std::min<size_t>(To, GetKeptEnd(Kept, From)) - From : To - From) :
			std::string();
		};
		// 子の境界を表示上の空白と構造上の区切へ変換
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			SyntaxNode &Node = Syntax.Nodes[Id];
			// 範囲の中のトークンと間隙を入力の事実として保つ
			if(GetKeptEnd(Kept, Sources[Id].Start)) {
				Node.Facts.DoesPreserveQuoteForm = true;
				if(!Syntax.Is(Id, Role::MarkupContainer)) Node.Facts.Add(ConstraintKind::NoOptionalBreak);
			}
			if(!Syntax.Is(Id, Role::MarkupContainer)) {
				if(Kept.empty() || Node.Children.empty()) continue;
				std::vector<SemanticBoundary> KeptGaps; // 範囲の中で始まる間隙
				for(uint32_t Idx = 0; Idx <= Node.Children.size(); ++Idx) {
					const uint32_t From = Idx ? Sources[Node.Children[Idx - 1]].End : Sources[Id].Start;
					if(!GetKeptEnd(Kept, From)) continue;
					const uint32_t To = Idx < Node.Children.size() ? Sources[Node.Children[Idx]].Start : Sources[Id].End;
					KeptGaps.push_back({Idx, BoundaryKind::Preserved, GetKeptGap(From, To), PreservedSrc::LiteralContent});
				}
				if(KeptGaps.empty()) continue;
				// 同じ位置の境界の置換
				std::pmr::vector<SemanticBoundary> &Boundaries = Node.Facts.EditExtra().Boundaries.Edit();
				std::erase_if(
					Boundaries,
					[&KeptGaps](const SemanticBoundary &Boundary) -> bool {
						// 原文の儘保つ間隙の位置の境界かの返戻
						return std::ranges::binary_search(KeptGaps, Boundary.Before, {}, &SemanticBoundary::Before);
					}
				);
				Boundaries.insert(Boundaries.end(), KeptGaps.begin(), KeptGaps.end());
				std::ranges::sort(Boundaries, {}, &SemanticBoundary::Before);
				continue;
			}
			// エラー領域に接する境界として原文の間隙を保った物は，保護領域の前後の境界の儘とし，表示境界へ置き換えない（整形仕様 5.4）
			size_t ErrorGapCount = 0, NextErrorGap = 0;
			if(!Node.Facts.GetExtra().Boundaries.GetView().empty()) {
				std::erase_if(
					Node.Facts.EditExtra().Boundaries.Edit(),
					[](const SemanticBoundary &Boundary) -> bool {
						// エラー領域の境界として保った物以外かの返戻
						return Boundary.Kind != BoundaryKind::Preserved ||
						Boundary.Src != PreservedSrc::ErrorBoundary && Boundary.Src != PreservedSrc::ErrorContent;
					}
				);
				ErrorGapCount = Node.Facts.GetExtra().Boundaries.GetView().size();
			}
			const bool IsRoot = Node.Parent == NoNode;
			// 端の空白が表示に現れない要素か（開始タグを読めない要素は表示を確定出来ない為，端の空白の有無を保つ，トークン間空白仕様 3.2.3）
			const bool HasBlockEdge =
			Traits[Id] & GrammarProfile::Block && !(!Node.Children.empty() && Syntax.Is(Node.Children.front(), Role::Error));
			std::optional<bool> IsHead;
			uint32_t Prev = 0, Next = 0; // コメントを越えた最寄の前の子の位置（コメントだけが続く端は端のコメント） // 同じく最寄の後の子の位置
			bool HasSpace = false; // 最寄の前後の子の間の，コメントの並びの何れかの間隙に空白が在るか
			for(uint32_t Idx = (IsWhollyPreserved || EncodingPrefixEnd) && IsRoot ? 0 : 1; Idx <= Node.Children.size(); ++Idx) {
				if(Idx && !Syntax.Is(Node.Children[Idx - 1], Role::CommentNode)) Prev = Idx - 1;
				while(NextErrorGap < ErrorGapCount && Node.Facts.GetExtra().Boundaries.GetView()[NextErrorGap].Before < Idx) ++NextErrorGap;
				const bool HasErrorGap = NextErrorGap < ErrorGapCount && Node.Facts.GetExtra().Boundaries.GetView()[NextErrorGap].Before == Idx;
				const NodeId Left = Idx ? Node.Children[Idx - 1] : NoNode, Right = Idx < Node.Children.size() ? Node.Children[Idx] : NoNode;
				const uint32_t From = Left != NoNode ? Ends[Left] : IsRoot && EncodingPrefixEnd ? 0 : Sources[Id].Start;
				const uint32_t To = Right == NoNode ? Ends[Id] : Sources[Right].Start;
				const std::string_view Gap = From < To ? std::string_view(SrcTree).substr(From, To - From) : std::string_view();
				const bool IsKept = GetKeptEnd(Kept, From); // 原文の儘保つ範囲の中で始まる間隙か
				if(
					Right == NoNode && !IsKept && !HasInlineTail[Id] && !(IsRoot && Left != NoNode && HasOpenTail[Left]) &&
					(!IsPreserved[Id] || Traits[Id] & GrammarProfile::Void || !IsWhollyPreserved && IsRoot || Syntax.Is(Left, Role::MarkupClose))
				) continue;
				const bool IsPreformatted = IsPreserved[Id] || Left != NoNode && HasOpenTail[Left]; // 空白保持要素の本文の間隙か
				if(const bool IsVerbatimGap = IsPreformatted || Gap.find_first_of("\v\f") != std::string_view::npos; IsKept || IsVerbatimGap) {
					std::string KeptGap = IsVerbatimGap ? std::string(Gap) : GetKeptGap(From, To);
					SemanticBoundary Literal{Idx, BoundaryKind::Preserved, std::move(KeptGap), PreservedSrc::LiteralContent};
					Literal.IsPreformatted = IsPreformatted;
					// 値として保つ間隙はエラー領域の境界より優先し，同じ位置の保った境界を置き換える
					if(HasErrorGap) Node.Facts.EditExtra().Boundaries.Edit()[NextErrorGap] = std::move(Literal);
					else Node.Facts.EditExtra().Boundaries.Edit().push_back(std::move(Literal));
					continue;
				}
				if(HasErrorGap) continue;
				const bool IsEdge = Syntax.Is(Left, Role::MarkupOpen) || Syntax.Is(Right, Role::MarkupClose);
				const bool HasText = Syntax.Is(Left, Role::MarkupText) || Syntax.Is(Right, Role::MarkupText);
				// 外来内容の図形・式の並びと，図形の並びに置いた文字の並びの端は空白を表示しない為に区切り，文字の並びの中は改行を足さずに空白の有無を保つ（トークン間空白仕様 3.2.3）
				if(Traits[Id] & (GrammarProfile::Unspaced | GrammarProfile::SingleLine)) {
					const bool IsUnspaced =
					Traits[Id] & GrammarProfile::Unspaced || IsEdge && !HasUnresolvedDisplay && Traits[Node.Parent] & GrammarProfile::Unspaced;
					const BoundaryKind Kind =
					IsUnspaced ? BoundaryKind::Separated : Gap.empty() ? BoundaryKind::NoBreak : BoundaryKind::RequiredSpace;
					Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, Kind});
					continue;
				}
				const bool IsBlock = IsSeparator(Left) || Right != NoNode && IsSeparator(Right);
				const bool IsHidden = Syntax.Is(Left, Role::CommentNode) || Syntax.Is(Right, Role::CommentNode);
				// 同じ要素の見出は境界毎に本文を作り直さず，最初の必要時だけ照会する
				if(!IsHead) IsHead = Syntax.IsWord(Syntax.GetNamedChild(Syntax.GetChild(Id, 0), 0), Word::MetadataElement);
				// コメントに接する境界の両側が行内の内容か（ブロックでないコンテナーの端は外の行内の内容へ続き得る）
				// 両側が行内の内容なら表示される空白の有無を保ち，ブロックの端・行を区切る要素に接する境界は空白に依らず表示されない区切とする（トークン間空白仕様 3.2）
				bool IsInline = false, IsInRun = false; // 両側が行内の内容か // 流し込みの外へ置き得る要素の，前後に行内の内容を持つ並びの中か
				if(IsHidden && Right != NoNode) {
					// コメントの並び毎に１度だけ，最寄の後の子迄の間隙を調べる
					if(Next < Idx) {
						HasSpace = !Gap.empty();
						for(Next = Idx; Next + 1 < Node.Children.size() && Syntax.Is(Node.Children[Next], Role::CommentNode); ++Next) {
							HasSpace = HasSpace || Ends[Node.Children[Next]] < Sources[Node.Children[Next + 1]].Start;
						}
					}
					const auto IsInlineSide = [&](const NodeId Side) -> bool {
						const bool IsEnd =
						Syntax.Is(Side, Role::CommentNode) || Syntax.Is(Side, Role::MarkupOpen) || Syntax.Is(Side, Role::MarkupClose);
						// コンテナーの端はブロックでない事，其の他は行を区切る要素でない事の返戻
						return IsEnd ? !HasBlockEdge : !IsSeparator(Side);
					};
					// 最上位では描画されない要素も越え，コメントの並び全体で表示の有無を揃える（整形仕様 5.3.2）
					IsInline = IsRoot ?
					HasInlineLeading[Right] && HasInlineFollowing[Left] :
					IsInlineSide(Node.Children[Prev]) && IsInlineSide(Node.Children[Next]);
					IsInRun = IsBetweenInline[Node.Children[Prev]] || IsBetweenInline[Node.Children[Next]];
				}
				BoundaryKind Boundary = BoundaryKind::NoBreak;
				// 最上位のコメントは独立した行へ置き，行内の内容の間に空白の無い並びだけは，表示される空白を作らない様に密着を保つ（整形仕様 2.1，トークン間空白仕様 3.2）
				if(
					IsRoot && (
						IsBlock || IsHidden && (!IsInline || HasSpace) || Syntax.Is(Left, Role::MarkupDeclaration) ||
						Syntax.Is(Right, Role::MarkupDeclaration)
					) || !HasText && (IsBlock || *IsHead) && !IsEdge || IsEdge && !(Traits[Id] & GrammarProfile::Void) && HasBlockEdge
				) Boundary = BoundaryKind::Separated;
				else if(
					HasText || IsEdge && Traits[Id] & GrammarProfile::Void || Right == NoNode ||
					Syntax.Is(Left, Role::MarkupOpen) && Syntax.Is(Right, Role::MarkupClose)
				) {
					// 本文と他の子の間の空白は，子の境界として折返の候補とし，文字参照等で分かれた本文の内部と子の無い要素のタグの間は，空白の有無を保って候補にしない（行分割仕様 1.1，整形仕様 2.3）
					Boundary = Gap.empty() ?
					BoundaryKind::NoBreak :
					Syntax.Is(Left, Role::MarkupText) != Syntax.Is(Right, Role::MarkupText) && !IsHidden && Right != NoNode ?
					BoundaryKind::Spaced :
					BoundaryKind::RequiredSpace;
				} else if(IsEdge) {
					// 描画される行内のコンテナーの端の空白は外の行内の内容との間に表示され得る為，内側の子が前後の行内の内容を分けるブロックでなければ有無を保つ（トークン間空白仕様 3.2）
					const NodeId Inner = Syntax.Is(Left, Role::MarkupOpen) ? Right : Left;
					Boundary = *IsHead || Traits[Id] & GrammarProfile::Hidden || Traits[Inner] & GrammarProfile::Block && !IsBetweenInline[Inner] ?
					BoundaryKind::Separated :
					Gap.empty() ? BoundaryKind::NoBreak : BoundaryKind::Spaced;
				} else if(IsHidden && !IsInline) Boundary = BoundaryKind::Separated;
				else if(!Gap.empty()) Boundary = BoundaryKind::Spaced;
				// 最上位で描画されない要素に接する空白は，行内の内容の間に現れると確定しない為，文・宣言の境界とする（整形仕様 7.2.1）
				// 空白の無い境界も，前後の何れかに行内の内容が無ければ足した改行が表示へ現れない為，同じ境界とする（トークン間空白仕様 3.2.3）
				// メタデータの終端の行は，後の内容を同じ行へ置くと終端と読まれない為，行の境界とする（整形仕様 2.1）
				if(
					IsRoot && Right != NoNode && (
						Boundary == BoundaryKind::Spaced && FrontMatterEnd && From == FrontMatterEnd ||
						(Traits[Left] | Traits[Right]) & GrammarProfile::Hidden &&
						(Boundary == BoundaryKind::Spaced || !(HasInlineLeading[Right] && HasInlineFollowing[Left]))
					)
				) Boundary = BoundaryKind::Separated;
				// 並びの空白は前後の行内の内容の間に表示され得る為，区切を行の境界としない時も其の位置に残す（トークン間空白仕様 3.2.3）
				if(!IsRoot && IsInRun && Boundary == BoundaryKind::Separated && !Gap.empty()) Boundary = BoundaryKind::Spaced;
				// 要素の表示を確定出来ない時は，行を区切る要素に接する境界の空白も表示され得る為，文書型宣言に接する物を除き，空白の有無を保つ（トークン間空白仕様 3.2.3）
				if(HasUnresolvedDisplay && !Syntax.Is(Left, Role::MarkupDeclaration) && !Syntax.Is(Right, Role::MarkupDeclaration)) {
					if(Gap.empty()) Boundary = BoundaryKind::NoBreak;
					else if(!IsRoot && Boundary == BoundaryKind::Separated) Boundary = BoundaryKind::Spaced;
				}
				Node.Facts.EditExtra().Boundaries.Edit().push_back({Idx, Boundary});
			}
			// 保った境界と表示境界を子の番号順へ併合する
			if(ErrorGapCount) {
				std::pmr::vector<SemanticBoundary> &Boundaries = Node.Facts.EditExtra().Boundaries.Edit();
				std::inplace_merge(
					Boundaries.begin(),
					Boundaries.begin() + static_cast<std::ptrdiff_t>(ErrorGapCount),
					Boundaries.end(),
					[](const SemanticBoundary &Left, const SemanticBoundary &Right) -> bool {
						// 子の番号の大小の返戻
						return Left.Before < Right.Before;
					}
				);
			}
		}
		// 原文の儘保つ範囲の返戻
		return Kept;
	}

	/**
	 * 子の所有領域と３経路の投影関数
	 * 所有領域を持つ原文ノードと投影済のアンカーとの対応は此の段だけで決める
	 * 投影元のノード数 V，所有領域数 C，原文の儘保つ範囲の数 R に対し O(V + C log(R + 1))，所有領域と経路が共に空なら O(1)
	 * @param SrcTree 解析済のドキュメント（子のコードだけの領域を持つ）
	 * @param Sources ノードの原文の出所
	 * @param RecordedNodes 投影の記録順のパーサーノード
	 * @param ExtraNodes 記録と異なる投影ノード
	 * @param Owned 子が渡したコードとコメントの所有経路
	 * @param Kept 原文の儘保つ範囲（此の範囲で始まる埋込は子の出力を使わず原文の儘保つ）
	 * @param Result 構文とコメントを別々に所有する投影先
	 * @throws FormatLimitExceeded 所有経路が不完全，又は原文領域との対応が重複・欠落する場合
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	void SourceProjector::RecordOwnedRegions(
		const ::ParsedTree &SrcTree,
		const std::vector<Origin> &Sources,
		const ParsedNodes RecordedNodes,
		const std::span<const TSNode> ExtraNodes,
		const OwnedInputRoutes &Owned,
		const std::span<const std::pair<size_t, size_t>> Kept,
		ProjectionResult &Result
	) {
		// 埋込の所有領域と入力経路の検査
		// 埋込の所有領域と入力経路が共に無い場合の終了
		if(SrcTree.OwnedRegions.empty() && Owned.Children.empty()) return;
		// 所有コードを引く入力経路のインデックスと，ドキュメント順の一意性の確認
		std::unordered_map<const LaidOutCode *, const OwnedInputRoutes::Child *> Children;
		std::unordered_set<size_t> Ordinals;
		for(const OwnedInputRoutes::Child &Child : Owned.Children) {
			if(
				!Child.Code || !Child.Comments || !Children.emplace(Child.Code.get(), &Child).second || !Ordinals.insert(Child.Ordinal).second
			) throw FormatLimitExceeded("embedded input ownership is incomplete", FailureReason::FormatterDefect);
		}
		// 独立したコードとして整形した埋込の所有領域と，配置だけの経路の対応
		SyntaxModel &Syntax = Result.Syntax;
		const NodeId Count = static_cast<NodeId>(Sources.size());
		for(NodeId Id = 0; Id < Count; ++Id) {
			std::shared_ptr<const OwnedRegion> Region =
			Syntax.Is(Id, Role::RawTextNode) ? SrcTree.GetOwnedRegionOf(SrcNode(Sources[Id], RecordedNodes, ExtraNodes)) : nullptr;
			if(!Region) continue;
			const std::unordered_map<const LaidOutCode *, const OwnedInputRoutes::Child *>::iterator Found =
			Children.find(Region->Code.get());
			if(Found == Children.end()) throw FormatLimitExceeded("embedded code has no ownership route", FailureReason::FormatterDefect);
			// 原文の儘保つ範囲で始まる中身は，子の出力へ置き換えずに原文のテキストを保つ
			if(GetKeptEnd(Kept, Sources[Id].Start)) {
				Children.erase(Found);
				continue;
			}
			const OwnedInputRoutes::Child &Child = *Found->second;
			// 子のコードの共有と零幅の所有境界の保持（コードの無い領域も境界を保持）
			Syntax.Nodes[Id].Lexeme.clear();
			Syntax.Regions.push_back(std::move(Region));
			Syntax.RegionSyntaxes.push_back(Child.Syntax);
			Syntax.Nodes[Id].Facts.EditExtra().RegionIdx = static_cast<uint32_t>(Syntax.Regions.size());
			Result.Comments.OwnedChildren.emplace(Id, CommentRepository::OwnedComments{Child.Ordinal, Child.Comments});
			Children.erase(Found);
		}
		if(!Children.empty()) throw FormatLimitExceeded("embedded input has no projected owner", FailureReason::FormatterDefect);
		// 終了
		return;
	}

	/**
	 * 閉括弧の内側へ読まれた逐語本文の結付の復元関数
	 * 本文から最初の閉トークン迄に，出力に残らない空文・文の区切以外のトークンが無ければ，閉じの後にトークンが続いても開始を含む文（語で閉じるブロックの見出の中の物は其の見出の部品）の後へ移す
	 * 同じ文の中に移せない本文が在れば，其の本文が括弧の中を複数行にする為に，其の文の本文は移さない
	 * 移す本文を持つ文の並びは其の子を１度だけ組み直す
	 * ノード数 V，本文数 B，本文の親毎に１度調べる部分木と子の並び及び本文から文迄の経路の大きさの和 A，組み直す並びの子数の和 C に対し O(V + B log B + A + C)
	 * @param Syntax 投影した構文
	 * @param Sources ノードの原文の出所
	 * @throws FormatLimitExceeded 本文の移動の書換の生成形式・前提が不正な場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SourceProjector::RebindDeferredLiteralBodies(SyntaxModel &Syntax, const std::vector<Origin> &Sources) {
		// ヒアドキュメントの移設候補の準備
		// 括弧の中の本文と，其の開始を含む文と文の並び，文の後へ移せるか
		struct Candidate {
			NodeId Body; // 後送する本文のノード
			NodeId Stmt; // 本文の開始を含む文
			NodeId Sequence; // 文を並べる親のノード
			bool IsMovable; // 此の逐語本文が，閉じ迄のトークンと文の後の境界の条件を満たすか
		};
		// 逐語本文の原文順の収集
		std::vector<NodeId> Bodies;
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) if(Syntax.Is(Id, Role::DeferredLiteralBody)) Bodies.push_back(Id);
		std::ranges::sort(
			Bodies,
			[&Sources](const NodeId Left, const NodeId Right) -> bool {
				// 本文の原文上の順の返戻
				return Sources[Left].Start < Sources[Right].Start;
			}
		);
		// 本文毎の移動可否と移動先の判定
		std::vector<Candidate> Candidates;
		std::unordered_set<NodeId> Blocked;
		// 括弧を持つ親の部分木の中の最初の開始の位置（括弧を持たない親は値無）を親毎に１度だけ求める（整形仕様 10.2）
		constexpr uint32_t NoStart = std::numeric_limits<uint32_t>::max();
		std::unordered_map<NodeId, std::optional<uint32_t>> FirstStarts;
		// 親の各子から本文・空文・文の区切を飛ばした最初の子の位置（子の数なら無い）を親毎に１度だけ求める
		std::unordered_map<NodeId, std::vector<uint32_t>> FirstNonBodies;
		for(const NodeId Body : Bodies) {
			const NodeId Brackets = Syntax.GetParentOf(Body);
			if(Brackets == NoNode || Syntax.Is(Brackets, Role::StmtSeq) || Syntax.Is(Brackets, Role::StmtHost)) continue;
			const std::pair<std::unordered_map<NodeId, std::optional<uint32_t>>::iterator, bool> Bracket =
			FirstStarts.try_emplace(Brackets);
			if(
				Bracket.second && (
					Syntax.HasTokenRoleChild(Brackets, Role::OpeningParenToken) || Syntax.HasTokenRoleChild(Brackets, Role::OpeningBracketToken) ||
					Syntax.HasTokenRoleChild(Brackets, Role::OpeningBraceToken)
				)
			) {
				uint32_t First = NoStart;
				std::vector<NodeId> Pending{Brackets};
				while(!Pending.empty()) {
					const NodeId Part = Pending.back();
					Pending.pop_back();
					if(Syntax.Is(Part, Role::DeferredLiteralStart)) First = std::min(First, Sources[Part].Start);
					for(const NodeId Child : Syntax.GetChildrenOf(Part)) Pending.push_back(Child);
				}
				Bracket.first->second = First;
			}
			if(!Bracket.first->second) continue;
			NodeId Within = Body, Stmt = NoNode, Sequence = NoNode;
			bool HasClearCloser = *Bracket.first->second < Sources[Body].Start, HasCloser = false;
			for(NodeId Parent = Brackets; Parent != NoNode; Parent = Syntax.GetParentOf(Parent)) {
				// 文の並びの中の文の後，又は語で閉じるブロックの見出の部品の後（閉括弧を同じ行に書いた時にパーサーが置く所，仮引数と本体の間で改行出来ないラムダは除く）
				if(
					Syntax.Is(Parent, Role::StmtSeq) || Syntax.Is(Parent, Role::StmtHost) ||
					Syntax.Is(Parent, Role::KeywordBlock) && !Syntax.Is(Parent, Role::AttachedArrowLambda)
				) {
					Stmt = Within;
					Sequence = Parent;
					break;
				}
				// 最初の閉じ迄に別のトークンが無いかを確かめ，閉じより後の式のトークンは許す（本文・空文・文の区切を飛ばした最初の子が閉じか）
				if(HasClearCloser && !HasCloser) {
					const std::span<const NodeId> Children = Syntax.GetChildrenOf(Parent);
					const std::pair<std::unordered_map<NodeId, std::vector<uint32_t>>::iterator, bool> Skips = FirstNonBodies.try_emplace(Parent);
					std::vector<uint32_t> &Next = Skips.first->second;
					if(Skips.second) {
						Next.resize(Children.size() + 1);
						Next[Children.size()] = static_cast<uint32_t>(Children.size());
						for(size_t Idx = Children.size(); Idx--;) {
							const NodeId Child = Children[Idx];
							const bool IsSkipped = Syntax.Is(Child, Role::DeferredLiteralBody) || Syntax.Is(Child, Role::EmptyStmt) ||
							Syntax.IsTokenRole(Child, Role::StmtTerminatorToken);
							Next[Idx] = IsSkipped ? Next[Idx + 1] : static_cast<uint32_t>(Idx);
						}
					}
					if(const uint32_t At = Next[Syntax.GetNode(Within).Idx + 1]; At < Children.size()) {
						const NodeId After = Children[At];
						HasCloser =
						!Syntax.IsNamed(After) && Syntax.IsTokenRole(After, Role::ClosingBracketLead) && Syntax.IsTokenRole(After, Role::CloserToken);
						HasClearCloser = HasCloser;
					}
				}
				Within = Parent;
			}
			if(Sequence == NoNode) continue;
			// 文の後に同じ行で続くエラー領域との間隙は原文の儘保つ為，本文を其の間へ挟まない（整形仕様 5.4）
			const SemanticBoundary *const After = Syntax.GetNode(Sequence).Facts.GetBoundaryBefore(Syntax.GetNode(Stmt).Idx + 1);
			const bool IsErrorNext = After && After->Kind == BoundaryKind::Preserved && After->Gap.find('\n') == std::string::npos;
			Candidates.push_back({Body, Stmt, Sequence, HasClearCloser && HasCloser && !IsErrorNext});
			if(!Candidates.back().IsMovable) Blocked.insert(Stmt);
		}
		// 移動可能な本文の文毎の収集（文の並びは初めて見た順に控え，並び毎に子を１度だけ組み直す，整形仕様 10.2）
		std::unordered_map<NodeId, std::vector<NodeId>> Moved;
		std::vector<NodeId> Sequences;
		std::unordered_set<NodeId> SeenSequences;
		for(const Candidate &Item : Candidates) {
			if(!Item.IsMovable || Blocked.contains(Item.Stmt)) continue;
			Moved[Item.Stmt].push_back(Item.Body);
			if(SeenSequences.insert(Item.Sequence).second) Sequences.push_back(Item.Sequence);
		}
		// 文の並び毎の子の組直（本文は其の文と直後の本文の後へ原文順に置き，記録した境界は元の子の前と並びの末尾に保つ）
		for(const NodeId Sequence : Sequences) {
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Sequence);
			const std::span<const SemanticBoundary> Recorded = Syntax.GetNode(Sequence).Facts.GetExtra().Boundaries.GetView();
			RewriteStep Assemble{RewriteKind::RebuildChildren, Sequence};
			GeneratedNode &Rebuilt = Assemble.EditInserted();
			std::vector<SemanticBoundary> Boundaries;
			size_t NextBoundary = 0;
			const std::vector<NodeId> *Pending = nullptr;
			// 元の子の前の境界のコピー
			const auto CopyBoundaries = [&](const size_t Before) -> void {
				// 指定の子迄の境界を組み直した位置へコピーする
				for(; NextBoundary < Recorded.size() && Recorded[NextBoundary].Before <= Before; ++NextBoundary) {
					SemanticBoundary Copy = Recorded[NextBoundary];
					Copy.Before = static_cast<uint32_t>(Rebuilt.Children.GetSize());
					Boundaries.push_back(std::move(Copy));
				}
				// 終了
				return;
			};
			// 控えた本文の配置（本文は此の並びの原文に間隙を持たない為，前の境界を持たない，整形仕様 4.2）
			const auto Flush = [&] -> void {
				// 本文の追加
				for(const NodeId Body : *Pending) Rebuilt.Children.Add({{}, false, {}, 0, Body});
				Pending = nullptr;
				// 終了
				return;
			};
			for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
				const NodeId Child = Children[Idx];
				if(Pending && !Syntax.Is(Child, Role::DeferredLiteralBody)) Flush();
				CopyBoundaries(Idx);
				Rebuilt.Children.Add({{}, false, {}, Syntax.GetNode(Child).Fields, Child});
				if(const std::unordered_map<NodeId, std::vector<NodeId>>::const_iterator Found = Moved.find(Child); Found != Moved.end()) {
					Pending = &Found->second;
				}
			}
			if(Pending) Flush();
			CopyBoundaries(Children.size());
			Rebuilt.Facts.EditExtra().Boundaries = SemanticBoundaryList(std::move(Boundaries));
			RewritePlan Plan;
			Plan.Steps.push_back(std::move(Assemble));
			Syntax.Apply(Plan);
		}
		// 終了
		return;
	}

	/**
	 * 閉タグと枝の所属に関するパーサーの修復関数
	 * 開いた条件分岐に続く枝は，前の地の文との境界と共に最も近い未完の分岐へ結ぶ
	 * 閉タグの後へ同じ構文の節が続く本体は，波括弧・終端を補うと閉タグが其の後で構文を終える為，波括弧を付けない事を記録し，終端を補わない
	 * 閉タグが終える其の他の空の本体は，終端を明示する
	 * ノードの訪問数 N，子と祖先の総走査量 A，書換の総費用 R，コメントの数 C に対し O(N + A + R + C)
	 * @param Syntax 投影した構文
	 * @param Comments 投影したコメント（終端を補わない空の本体の物を，見出の後へ移す）
	 * @throws FormatLimitExceeded 枝・本体の書換の生成形式・前提が不正な場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SourceProjector::RebindEmbeddedBranches(SyntaxModel &Syntax, CommentRepository &Comments) {
		// フィールドを持たない単一文本体の，後に終端のトークンが無い最後の文からの補完
		constexpr uint64_t BodyField = uint64_t{1} << static_cast<uint8_t>(ChildRole::Body);
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			if(
				!Syntax.Is(Id, Role::BodyOwner) || Syntax.HasTokenRoleChild(Id, Role::ColonToken) ||
				Syntax.GetFieldChild(Id, ChildRole::Body) != NoNode
			) continue;
			const NodeId Body = Syntax.GetLastNamedChild(Id);
			if(Body != NoNode && Syntax.GetChild(Id, Syntax.GetChildCount(Id) - 1) == Body) Syntax.Nodes[Body].Fields |= BodyField;
		}
		// 最も内側の開いた枝（明示したブロックと終端を持つ構文を境界とし，単一文本体の連鎖を内へ辿る，整形仕様 6.5）
		const auto FindOpen = [&Syntax](NodeId Id) -> NodeId {
			// 開始を持つ本体の探索
			NodeId Open = NoNode;
			while(Syntax.Is(Id, Role::BodyOwner) || Syntax.Is(Id, Role::ElseIfClause)) {
				// 後判定の終端と代替構文の終端を越えない為の中断
				if(
					Syntax.Is(Id, Role::DoLoop) || Syntax.HasTokenRoleChild(Id, Role::ColonToken) ||
					Syntax.HasTokenRoleChild(Id, Role::AlternativeBodyCloser) ||
					Syntax.Is(Syntax.GetFieldChild(Id, ChildRole::Body), Role::DelimitedBody)
				) break;
				NodeId LastBranch = NoNode;
				if(Syntax.Is(Id, Role::If) || Syntax.Is(Id, Role::ElseIfClause)) {
					for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
						if(Syntax.Is(Child, Role::ElseClause) || Syntax.Is(Child, Role::ElseIfClause)) LastBranch = Child;
					}
					// 最後の `else` を持たない分岐
					if(!Syntax.Is(LastBranch, Role::ElseClause)) Open = Id;
				}
				Id = Syntax.GetFieldChild(LastBranch == NoNode ? Id : LastBranch, ChildRole::Body);
			}
			// 最も内側の開いた分岐の返戻
			return Open;
		};
		// 埋込の分岐の後行確定
		// 分岐を後行順に並べ，内側の枝を先に確定する
		// 外側の枝は確定済の内側の構造から結付先を求める為，各分岐を１度だけ処理する
		std::vector<NodeId> Ifs;
		for(std::vector<std::pair<NodeId, bool>> Pending{{Syntax.GetRoot(), false}}; !Pending.empty();) {
			const std::pair<NodeId, bool> Cur = Pending.back();
			Pending.pop_back();
			if(Cur.second) {
				if(Syntax.Is(Cur.first, Role::If)) Ifs.push_back(Cur.first);
				continue;
			}
			Pending.emplace_back(Cur.first, true);
			for(const NodeId Child : Syntax.GetChildrenOf(Cur.first)) Pending.emplace_back(Child, false);
		}
		// 後続枝の未完の分岐への結付
		for(const NodeId Id : Ifs) {
			std::vector<NodeId> Branches;
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
				if(Syntax.Is(Child, Role::ElseClause) || Syntax.Is(Child, Role::ElseIfClause)) Branches.push_back(Child);
			}
			for(const NodeId Branch : Branches) {
				const NodeId Target = FindOpen(Syntax.GetFieldChild(Id, ChildRole::Body));
				if(Target == NoNode) break;
				// タグの境界を越えて枝の語を動かさない為，枝の前の境界も共に移す
				std::vector<NodeId> Moved{Branch};
				if(const NodeId Boundary = Syntax.GetPrevSibling(Branch); Syntax.Is(Boundary, Role::CodeBoundary)) {
					Moved.insert(Moved.begin(), Boundary);
				}
				RewritePlan Plan;
				for(uint32_t Idx = 0; Idx < Moved.size(); ++Idx) {
					RewriteStep Move{RewriteKind::Move, Moved[Idx]};
					Move.Dst = Target;
					Move.Idx = Syntax.GetChildCount(Target) + Idx;
					Plan.Steps.push_back(std::move(Move));
				}
				Syntax.Apply(Plan);
			}
		}
		// 閉タグの後へ同じ構文の節が続く本体の記録
		std::unordered_set<NodeId> Continued; // 終端を補わない空の本体
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			if(!Syntax.Is(Id, Role::BodyOwner)) continue;
			for(const NodeId Boundary : Syntax.GetChildrenOf(Id)) {
				if(!Syntax.Is(Boundary, Role::CodeBoundary) || Syntax.GetNextSibling(Boundary) == NoNode) continue;
				// 境界の前の文の右端（最後の子が本体の構文は，其の本体の文を閉タグが終える）
				NodeId Owner = Id, Edge = Syntax.GetPrevSibling(Boundary);
				std::vector<NodeId> Owners; // 閉タグが終える本体を持つ構文
				while(Edge != NoNode) {
					if(Syntax.GetFieldChild(Owner, ChildRole::Body) == Edge) Owners.push_back(Owner);
					if(!Syntax.Is(Edge, Role::BodyOwner)) break;
					Owner = Edge;
					Edge = Syntax.GetChild(Owner, Syntax.GetChildCount(Owner) - 1);
				}
				// 本体の囲み又は文の終端で終わり，閉タグが終えない文の除外
				if(
					Edge == NoNode || Syntax.IsBracedBody(Edge) || Syntax.Is(Edge, Role::AlternateBodyLayout) ||
					Syntax.IsWord(Syntax.GetLastEdge(Edge).Leaf, Word::StmtEnd)
				) continue;
				for(const NodeId Holder : Owners) Syntax.Nodes[Holder].Facts.Add(ConstraintKind::DetachedElse);
				if(Syntax.Is(Edge, Role::EmptyStmt)) Continued.insert(Edge);
			}
		}
		// 閉タグが終える空の本体の終端の明示
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			if(
				!Syntax.Is(Id, Role::EmptyStmt) || Syntax.GetChildCount(Id) || !Syntax.GetNode(Id).Lexeme.empty() || Continued.contains(Id)
			) continue;
			RewriteStep End{RewriteKind::Insert, Id};
			End.Dst = Id;
			End.EditInserted() = {std::string(Syntax.GetRules().GetSpelling(Word::StmtEnd))};
			RewritePlan Plan;
			Plan.Steps.push_back(std::move(End));
			Syntax.Apply(Plan);
		}
		// 終端を補わない空の本体のコメントの，見出の後への移譲（出力の位置を持たない本体の為）
		if(!Continued.empty()) for(CommentRecord &Record : Comments.EditRecords()) if(Continued.contains(Record.Anchor)) {
			Record.Anchor = Syntax.GetPrevSibling(Record.Anchor);
			Record.Placement.Side = CommentPlacement::After;
			Record.Placement.TokensBefore = 0;
		}
		// 終了
		return;
	}

	/**
	 * 二項演算子の読違を文法の優先順位で修復する関数
	 * 明示した括弧や登録外の式を越えず，トークンの順を保って親子関係と位置を結び直す
	 * ノード数 N と登録した連鎖の長さの和 L に対し O(N + L)
	 * @param Syntax 投影した構文モデル
	 * @param Reading 読違を修復する演算子の登録
	 * @param Sources ノードの出所と修復後の範囲の格納先
	 * @throws std::bad_alloc 連鎖の作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	void SourceProjector::RebindBinaryOperators(SyntaxModel &Syntax, const ReadingRules &Reading, std::vector<Origin> &Sources) {
		// 登録の無い文法の終了
		if(Reading.MisboundBinaryOperators.empty()) return;
		const SyntaxRules &Rules = Syntax.GetRules();
		// エラーの無い登録済の二項式の優先順位の取得
		// @param Id 調べるノード
		// @return 登録した演算子の優先順位，対象外なら０
		const auto GetPrec = [&](const NodeId Id) -> int {
			// 根の外側の場合の優先順位無の返戻
			if(Id == NoNode) return 0;
			const SyntaxNode &Node = Syntax.Nodes[Id];
			// 正常な二項式でない場合の優先順位無の返戻
			if(!Syntax.Is(Id, Role::BinaryOperator) || Node.Children.size() != 3 || Node.Facts.Has(ConstraintKind::ContainsError)) return 0;
			const std::string_view Operator = Syntax.GetLexemeOf(Node.Children[1]);
			// 読違の登録が無い演算子の場合の優先順位無の返戻
			if(!Reading.MisboundBinaryOperators.contains(Operator)) return 0;
			const std::unordered_map<std::string_view, int>::const_iterator Found = Rules.OperatorPrec.find(Operator);
			// 登録済の優先順位又は未登録を表す０の返戻
			return Found == Rules.OperatorPrec.end() ? 0 : Found->second;
		};
		// 演算子の連鎖の根の収集
		// 組替前に連鎖の根を確定し，組替後の親を辿って同じ連鎖を集め直さない
		std::vector<NodeId> Roots;
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) if(GetPrec(Id) && !GetPrec(Syntax.Nodes[Id].Parent)) Roots.push_back(Id);
		// 組替前の二項式の連鎖の演算子又は分割しない被演算子
		struct Part {
			NodeId Id; // 元のノード
			int Prec; // 演算子の優先順位（被演算子は０）
			uint64_t LeftFields; // 左の被演算子へ渡すフィールド
			uint64_t RightFields; // 右の被演算子へ渡すフィールド
		};
		std::vector<Part> Parts, Operators;
		std::vector<NodeId> Values;
		std::vector<std::pair<NodeId, bool>> Stack;
		for(const NodeId Root : Roots) {
			const NodeId Parent = Syntax.Nodes[Root].Parent;
			const uint32_t Idx = Syntax.Nodes[Root].Idx;
			const uint64_t Fields = Syntax.Nodes[Root].Fields;
			Parts.clear();
			Operators.clear();
			Values.clear();
			Stack.emplace_back(Root, false);
			// 元の二項式の部品の収集
			// 元の子列を全て読み終えてから書き換え，作業列への参照を追加の間に保持しない
			while(!Stack.empty()) {
				const auto [Id, IsOperator] = Stack.back();
				Stack.pop_back();
				const int Prec = GetPrec(Id);
				const SyntaxNode &Node = Syntax.Nodes[Id];
				if(!Prec) Parts.push_back({Id, 0, 0, 0});
				else if(IsOperator) Parts.push_back({Id, Prec, Syntax.Nodes[Node.Children[0]].Fields, Syntax.Nodes[Node.Children[2]].Fields});
				else {
					Stack.emplace_back(Node.Children[2], false);
					Stack.emplace_back(Id, true);
					Stack.emplace_back(Node.Children[0], false);
				}
			}
			// 優先順位の確定した演算子へ左右を接続し，部分式を次の被演算子とする処理
			const auto Reduce = [&] -> void {
				// 演算子の優先順位に従う部分木の結合
				const Part Operation = Operators.back();
				Operators.pop_back();
				const NodeId Right = Values.back();
				Values.pop_back();
				const NodeId Left = Values.back();
				SyntaxNode &Node = Syntax.Nodes[Operation.Id];
				Node.Children[0] = Left;
				Node.Children[2] = Right;
				Syntax.Nodes[Left].Parent = Syntax.Nodes[Right].Parent = Operation.Id;
				Syntax.Nodes[Left].Idx = 0;
				Syntax.Nodes[Right].Idx = 2;
				Syntax.Nodes[Left].Fields = Operation.LeftFields;
				Syntax.Nodes[Right].Fields = Operation.RightFields;
				Sources[Operation.Id].Start = Sources[Left].Start;
				Sources[Operation.Id].End = Sources[Right].End;
				Values.back() = Operation.Id;
				// 終了
				return;
			};
			for(const Part &Current : Parts) {
				if(!Current.Prec) {
					Values.push_back(Current.Id);
					continue;
				}
				while(!Operators.empty()) {
					if(
						const int Prec = Operators.back().Prec;
						Prec < Current.Prec || Prec == Current.Prec && Rules.RightAssocPrecs.contains(Prec)
					) break;
					Reduce();
				}
				Operators.push_back(Current);
			}
			while(!Operators.empty()) Reduce();
			// 連鎖の外側の所属を新しい根へ移し，元のノード識別子と演算子トークンを再使用する
			const NodeId Rebound = Values.back();
			Syntax.Nodes[Rebound].Parent = Parent;
			Syntax.Nodes[Rebound].Idx = Idx;
			Syntax.Nodes[Rebound].Fields = Fields;
			if(Parent == NoNode) Syntax.Root = Rebound;
			else Syntax.Nodes[Parent].Children[Idx] = Rebound;
		}
		// 終了
		return;
	}

	/**
	 * Swift の後置の式の結付の修復関数（整形仕様 5.2，5.3）
	 * tree-sitter-swift は，式の後の呼出・添字・後置の演算子を，中置・前置・三項の式全体へ結び付ける
	 * `a + g { x }` を `(a + g) { x }` と読む誤りを，後置の式を最も右の被演算子へ結び直して正す
	 * トークンの順は保ち，ノードの種別・親子関係とフィールドだけを組み替える
	 * ノード数 N と組替の回数 K に対し O(N + K)
	 * @param Syntax 構文事実を記録した構文モデル
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	void SourceProjector::RebindSwiftPostfix(SyntaxModel &Syntax) {
		// 子を親より先に並べたノードの順（内側の組替の後に外側を組み替える）
		std::vector<NodeId> Order, Stack{Syntax.Root};
		while(!Stack.empty()) {
			const NodeId Id = Stack.back();
			Stack.pop_back();
			Order.push_back(Id);
			Stack.insert(Stack.end(), Syntax.Nodes[Id].Children.begin(), Syntax.Nodes[Id].Children.end());
		}
		// 後置の式を最も右の被演算子へ結び直す処理
		for(std::vector<NodeId>::reverse_iterator Post = Order.rbegin(); Post != Order.rend(); ++Post) {
			while(Syntax.Is(*Post, Role::PostfixBindingExpr) && !Syntax.Nodes[*Post].Children.empty()) {
				const NodeId Left = Syntax.Nodes[*Post].Children.front();
				// 誤読の形でない後置の式・点から始まるメンバーの式と，エラーを越えないと最も右の被演算子を確定出来ない式の終了（整形仕様 5.4）
				if(
					!Syntax.Is(Left, Role::PostfixBindingOperand) || Syntax.Nodes[Left].Children.size() < 2 ||
					Syntax.Is(Syntax.Nodes[Left].Children.front(), Role::DotToken) || Syntax.Nodes[Left].Facts.Has(ConstraintKind::ContainsError)
				) break;
				const NodeId Right = Syntax.Nodes[Left].Children.back();
				SyntaxNode &Postfix = Syntax.Nodes[*Post], &Operand = Syntax.Nodes[Left], &Last = Syntax.Nodes[Right];
				const uint64_t PostfixFields = Postfix.Fields, OperandFields = Operand.Fields, LastFields = Last.Fields;
				const NodeId Parent = Postfix.Parent;
				const uint32_t Idx = Postfix.Idx, LastIdx = Last.Idx;
				// 被演算子の式の後置の式の位置への移動
				Operand.Parent = Parent;
				Operand.Idx = Idx;
				Operand.Fields = PostfixFields;
				if(Postfix.Facts.Has(ConstraintKind::ContainsError)) Operand.Facts.Add(ConstraintKind::ContainsError);
				if(Parent == NoNode) Syntax.Root = Left;
				else Syntax.Nodes[Parent].Children[Idx] = Left;
				// 後置の式の最も右の被演算子の位置への移動
				Operand.Children[LastIdx] = *Post;
				Postfix.Parent = Left;
				Postfix.Idx = LastIdx;
				Postfix.Fields = LastFields;
				// 最も右の被演算子の後置の式の先頭への接続
				Postfix.Children.front() = Right;
				Last.Parent = *Post;
				Last.Idx = 0;
				Last.Fields = OperandFields;
			}
		}
		// 終了
		return;
	}

	/**
	 * 関数インポートの対象と名前空間の領域の投影関数
	 * ノード数 N に対し O(N)
	 * @param Syntax 投影と構造修復を終えた構文
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード又は事実のキーが範囲外の場合
	 */
	void SourceProjector::RecordImportFields(SyntaxModel &Syntax) {
		// 名前空間を分けない文法の終了
		if(!Syntax.GetRules().HasNamespaceFunctionImports) return;
		// 名前空間のインポートの所属の記録
		// セミコロン形式の名前空間は後続の兄弟を，ブロック形式は自身の子だけを所有する
		NodeId Scope = Syntax.GetRoot();
		std::vector<std::pair<NodeId, NodeId>> Pending;
		for(const NodeId Child : Syntax.GetChildrenOf(Syntax.GetRoot())) {
			const bool IsNamespace = Syntax.Is(Child, Role::NamespaceDef);
			if(const NodeId Body = IsNamespace ? Syntax.GetFieldChild(Child, ChildRole::Body) : NoNode; IsNamespace && Body == NoNode) {
				Scope = Child;
			}
			Pending.emplace_back(Child, IsNamespace ? Child : Scope);
		}
		while(!Pending.empty()) {
			const std::pair<NodeId, NodeId> Cur = Pending.back();
			Pending.pop_back();
			Syntax.Nodes[Cur.first].Facts.EditExtra().ImportScope = Cur.second;
			const bool IsItem = Syntax.Is(Cur.first, Role::ImportPathItem), IsGroup = Syntax.Is(Cur.first, Role::ImportPathGroup);
			bool HasPath = false;
			for(const NodeId Child : Syntax.GetChildrenOf(Cur.first)) {
				if(
					!HasPath && (IsItem || IsGroup) && Syntax.IsNamed(Child) && !Syntax.HasField(Child, ChildRole::Alias) &&
					!Syntax.Is(Child, Role::ImportPathItem) && !Syntax.Is(Child, Role::ImportPathGroup)
				) {
					Syntax.Nodes[Child].Fields |= Syntax.GetFieldBit(ChildRole::Path);
					HasPath = true;
				}
				Pending.emplace_back(Child, Cur.second);
			}
		}
		// 終了
		return;
	}

	/**
	 * 固定の束縛構造から意味上の子のフィールドを補う関数
	 * 文法のフィールドが無い仮引数・本体にも，ラッパーの除去・移動後の束縛構造からフィールドを補う
	 * 直接子数 C に対し O(C)
	 * @param Syntax 投影と構造修復を終えた構文
	 * @param Id フィールドを補う親ノード
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SourceProjector::RecordBindingFields(SyntaxModel &Syntax, const NodeId Id) {
		// 固定の束縛フィールドの適用条件の検査
		// 固定の束縛構造の無い文法の場合の終了
		if(!Syntax.GetRules().HasBindingIdentity) return;
		const BindingSyntax Shape = Syntax.GetBindingSyntax(Id);
		// 宣言の初期化式のフィールドの補完（ゲッター・セッターの本体とは区別する）
		if(Syntax.GetRules().HasOrderedBindings && Shape == BindingSyntax::Decl) {
			bool IsValNext = false;
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
				if(IsValNext && Syntax.IsNamed(Child) || Syntax.GetBindingSyntax(Child) == BindingSyntax::Initializer) {
					Syntax.Nodes[Child].Fields |= Syntax.GetFieldBit(ChildRole::Val);
					IsValNext = false;
				}
				IsValNext |= Syntax.IsTokenRole(Child, Role::AssignmentToken);
			}
		}
		// 型名のトークンへ，導入名のフィールドを補完
		if(
			(Shape == BindingSyntax::ClassDecl || Shape == BindingSyntax::ClassExpr || Shape == BindingSyntax::ModuleDecl) &&
			Syntax.GetFieldChild(Id, ChildRole::Name) == NoNode
		) for(const NodeId Child : Syntax.GetChildrenOf(Id)) if(Syntax.GetNode(Child).Kind.Def->Binding == BindingSyntax::TypeName) {
			Syntax.Nodes[Child].Fields |= Syntax.GetFieldBit(ChildRole::Name);
			break;
		}
		if(Syntax.IsBindingFunction(Id) || Shape == BindingSyntax::Loop || Shape == BindingSyntax::Catch) {
			// 文法が仮引数のフィールドを持つ関数では，受手と戻値の並びを仮引数としない
			const bool LacksParams = Syntax.IsBindingFunction(Id) && Syntax.GetFieldChild(Id, ChildRole::Params) == NoNode;
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
				const BindingSyntax Part = Syntax.GetBindingSyntax(Child);
				if(Part == BindingSyntax::Block) Syntax.Nodes[Child].Fields |= Syntax.GetFieldBit(ChildRole::Body);
				if(LacksParams && (Part == BindingSyntax::Params || Part == BindingSyntax::Param)) {
					Syntax.Nodes[Child].Fields |= Syntax.GetFieldBit(ChildRole::Params);
				}
			}
		}
		// 終了
		return;
	}

	/**
	 * 識別子の比較用の名前の取得関数
	 * 生の接頭辞・引用記号・ラベルの定義の記号を除き，エスケープをデコードし，比較で無視する字を除く（解釈出来ない名前はテキストの儘）
	 * 名前の長さ L に対し O(L)
	 * @param Reading 入力の読取規則
	 * @param Name 名前のテキスト
	 * @param IsLabel ラベルのトークンか
	 * @return 比較用の名前
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	std::string SourceProjector::GetCmpNameOf(const ReadingRules &Reading, std::string_view Name, const bool IsLabel) {
		// 比較用の名前から外形の記号を除去
		const std::string_view Raw = Name;
		if(IsLabel && !Reading.LabelPrefix.empty() && Name.starts_with(Reading.LabelPrefix)) {
			Name.remove_prefix(Reading.LabelPrefix.size());
		}
		if(IsLabel && !Reading.LabelDefSuffix.empty() && Name.ends_with(Reading.LabelDefSuffix)) {
			Name.remove_suffix(Reading.LabelDefSuffix.size());
		}
		if(!Reading.IdentifierRawPrefix.empty() && Name.starts_with(Reading.IdentifierRawPrefix)) {
			Name.remove_prefix(Reading.IdentifierRawPrefix.size());
		}
		if(
			const std::string_view Quote = Reading.IdentifierQuote;
			!Quote.empty() && Name.size() > Quote.size() && Name.starts_with(Quote) && Name.ends_with(Quote)
		) Name = Name.substr(Quote.size(), Name.size() - (Quote.size() << 1));
		// エスケープのデコードと書式文字の除去
		std::string Result;
		Result.reserve(Name.size());
		for(size_t Pos = 0; Pos < Name.size();) {
			const size_t Start = Pos;
			char32_t Point = 0;
			const bool IsEscape = Reading.ShouldDecodeIdentifierEscapes && Name[Pos] == '\\';
			if(IsEscape ? !HasDecodedIdentifierEscape(Reading, Name, Pos, Point) : !TextEdit::IsUtf8Decoded(Name, Pos, Point)) {
				// 解釈出来ないエスケープと不正な UTF-8 を持つ名前のテキストの返戻
				return std::string(Raw);
			}
			if(Reading.ShouldIgnoreIdentifierFormatChars && IsFormatChar(Point)) {
				// 書式文字で始まる名前（識別子に為れない）のテキストの返戻
				if(!Start) return std::string(Raw);
				continue;
			}
			if(IsEscape) TextEdit::EncodeUtf8(Point, Result);
			else Result.append(Name.substr(Start, Pos - Start));
		}
		// 比較用の名前の返戻
		return Result;
	}

	/**
	 * 比較名と必要な綴りの事実の記録関数
	 * ノード数 N，名前の総バイト数 B，NFKC の展開後のコードポイント数 M に対し O(N + B + M log M)
	 * @param Syntax 投影済の構文
	 * @param Reading 名前の読取規則
	 * @throws std::bad_alloc 名前のメモリーを確保出来ない場合
	 * @throws std::length_error 名前の表の上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	void SourceProjector::RecordNames(SyntaxModel &Syntax, const ReadingRules &Reading) {
		// 束縛の全フィールドと，追加された親が既存の名前へ与える役割の記録
		if(Syntax.GetRules().HasBindingIdentity) for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) RecordBindingFields(Syntax, Id);
		// 比較する名前の役割だけを収集し，名前のフィールドに在る複合式・型の接尾部分木は対象にしない
		// 宣言・インポートの完全名は，導入名と並替の照会が直接読む位置だけで１度記録する
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			const bool IsLeaf = Syntax.Nodes[Id].Children.empty();
			if(!Syntax.IsComparisonName(Id)) continue;
			// 葉のテキストは既に所有して居る為，名前を変換する前の全体コピーを作らない
			const std::string Joined = IsLeaf ? std::string() : Syntax.GetText(Id);
			const std::string_view Spelling = IsLeaf ? std::string_view(Syntax.Nodes[Id].Lexeme) : std::string_view(Joined);
			if(IsLeaf) Syntax.Nodes[Id].Facts.Spelling = Syntax.ReadNameSpelling(Spelling);
			std::string Name = GetCmpNameOf(Reading, Spelling, Syntax.Is(Id, Role::Label));
			if(
				const NodeId Parent = Syntax.GetParentOf(Id);
				Syntax.GetRules().AreFunctionNamesCaseInsensitive && Syntax.Is(Id, Role::FunctionNameIdentifier) && (
					Syntax.Is(Parent, Role::FunctionScope) && Syntax.HasField(Id, ChildRole::Name) ||
					Syntax.Is(Parent, Role::CallNode) && (Syntax.HasField(Id, ChildRole::Function) || Syntax.GetNamedChild(Parent, 0) == Id)
				)
			) ToLowerAscii(Name);
			if(Name.empty()) continue;
			Syntax.Nodes[Id].Facts.NameIdx = Syntax.InternCmpName(std::move(Name), IsLeaf && Syntax.Is(Id, Role::IdentifierLeafLike));
		}
		// 終了
		return;
	}

	/**
	 * 読みの分かれる範囲が影響し得る名前の記録関数（整形仕様 3.1，6.1）
	 * 範囲が何方の読みで宣言・参照・書込をする名前も範囲のテキストの語に限る為，其の語の名前だけを未確定とする
	 * 範囲が区切を含む時は，其の後が何方かの読みだけで初期化子の無い宣言子と為り得る為，範囲を含む宣言の導入名も含める
	 * 名前の解決を変え得る語，エスケープを持つ名前又は非公開の名前を含む範囲は，影響する名前を限れない為に変えない
	 * ノード数 N，範囲の総バイト数 B，範囲を含む祖先の総数 D と宣言のパターンの検査数 P に対し O(N + B + D + P)
	 * @param Profile 入力の語の意味の定義
	 * @param Syntax 比較名と束縛フィールドを持つ投影済の構文
	 * @throws FormatLimitExceeded 名前番号を使い切った場合
	 * @throws std::bad_alloc 名前のメモリーを確保出来ない場合
	 * @throws std::length_error 名前の表の上限を超える場合
	 * @throws std::out_of_range 照会するノードが表の範囲外の場合
	 */
	void SourceProjector::RecordUnreadNames(const GrammarProfile &Profile, SyntaxModel &Syntax) {
		// 範囲毎の語の収集
		std::vector<std::string_view> Names;
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			SyntaxNode &Node = Syntax.Nodes[Id];
			if(!Node.Facts.HasUnreadNames || !Node.Facts.DoesEndWithLineComment) continue;
			const std::string_view Text = Node.Lexeme;
			Names.clear();
			for(size_t Pos = 0; Pos < Text.size(); ++Pos) if(IsWordChar(static_cast<unsigned char>(Text[Pos]))) {
				const size_t Start = Pos;
				while(Pos < Text.size() && IsWordChar(static_cast<unsigned char>(Text[Pos]))) ++Pos;
				Names.push_back(Text.substr(Start, Pos - Start));
			}
			if(
				Text.find_first_of("\\#") != std::string_view::npos || std::ranges::any_of(
					Names,
					[&Profile, &Syntax](const std::string_view Name) -> bool {
						// 名前の解決を変え得る語かの返戻
						return Name == Syntax.GetRules().ImplicitFunctionBinding || Profile.IsSpelling(Name, Word::DynamicScope);
					}
				)
			) continue;
			for(const std::string_view Name : Names) Syntax.UnreadNames.insert(Syntax.InternCmpName(std::string(Name), true));
			Node.Facts.HasUnreadNames = false;
			if(Text.find(Syntax.GetRules().GetSpelling(Word::ListSeparator)) == std::string_view::npos) continue;
			NodeId Decl = Syntax.GetParentOf(Id);
			while(
				Decl != NoNode && Syntax.GetBindingSyntax(Decl) != BindingSyntax::Decl && Syntax.GetBindingSyntax(Decl) != BindingSyntax::Block
			) Decl = Syntax.GetParentOf(Decl);
			if(Decl == NoNode || Syntax.GetBindingSyntax(Decl) != BindingSyntax::Decl) continue;
			for(const NodeId Declarator : Syntax.GetChildrenOf(Decl)) {
				if(Syntax.GetBindingSyntax(Declarator) != BindingSyntax::Declarator) continue;
				for(const NodeId Name : Syntax.GetBindingNames(Declarator)) Syntax.UnreadNames.insert(Syntax.GetCmpNameIdx(Name));
			}
		}
		// 終了
		return;
	}

	/**
	 * 利用段階に必要な参照事実とメンバーの効果を投影する関数
	 * 未確認の呼出・デコレーターから宣言の役割を作らず，解決の事実を後段で共有する
	 * 対象の無い段階は O(1)，其の他は構文数 N，対象の参照構造 S と束縛の解決費用 Q に対し O(N + S + Q)
	 * @param Profile 標準対象と効果の文法の定義
	 * @param Syntax 比較名と束縛フィールドを持つ投影済の構文
	 * @param Mode 入力又は静的解析で必要な事実の区分
	 * @throws std::bad_alloc 走査列又は束縛のメモリーを確保出来ない場合
	 * @throws std::length_error 走査列又は名前の上限を超える場合
	 * @throws std::out_of_range ノード又は名前の番号が表に無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	void SourceProjector::RecordMemberRoles(const GrammarProfile &Profile, SyntaxModel &Syntax, const MemberFactMode Mode) {
		// 対象の無い投影の終了
		if(Mode == MemberFactMode::Modifiers && !Syntax.GetRules().HasBoundMemberModifiers) return;
		// 入力の段階の事実は呼出・捕捉条件・マクロ・宣言呼出の構文だけが作る為，其の何れも無い投影では木を辿らない
		if(Mode == MemberFactMode::Input) {
			RoleSet Targets;
			for(
				const Role Wanted :
				{
					Role::CallNode,
					Role::CatchClause,
					Role::ExclamationToken,
					Role::ImplicitCallName,
					Role::MacroCall,
					Role::MemberDeclCall,
					Role::RescueSection
				}
			) Targets.set(static_cast<size_t>(Wanted));
			// 入力の段階の事実を作る構文の有無
			const bool HasTarget = std::any_of(
				Syntax.Nodes.begin(),
				Syntax.Nodes.end(),
				[&Targets](const SyntaxNode &Node) -> bool {
					// 対象の役割又は裸の呼出の語を持つかの返戻
					return Node.Kind.Def && (Node.Kind.Def->Roles & Targets).any() || Node.Facts.Meanings.test(static_cast<size_t>(Word::BareCall));
				}
			);
			// 事実を作る構文の無い投影の終了
			if(!HasTarget) return;
		}
		#if defined(ShaveFormatRefFacts)
		// 参照の投影は束縛の構造を変えず，独立した１回の収集として宣言と利用を共有する
		SyntaxModel::BindingRead Reading(Syntax);
		#endif
		const ReferenceProjection Flow(Profile, Syntax);
		// 訪問する構文と継承する捕捉・受手の文脈
		struct MemberContext {
			NodeId Node = NoNode; // 訪問する構文
			NodeId Owner = NoNode; // メンバーを所有する型
			bool IsInHandler = false; // 捕捉条件の内側か
			bool IsInTypeBody = false; // 型の受手を確認出来る本体か
		};
		std::vector<MemberContext> Pending{{.Node = Syntax.GetRoot()}};
		while(!Pending.empty()) {
			const MemberContext Entry = Pending.back();
			const NodeId Node = Entry.Node;
			Pending.pop_back();
			const bool IsInHandler = Entry.IsInHandler || Syntax.IsAny(Node, {Role::CatchClause, Role::RescueSection});
			// 呼出効果は入力の段階で事実へ投影する
			if(Mode == MemberFactMode::Input) Flow.RecordFacts(Node, IsInHandler);
			bool HasReceiver = Entry.IsInTypeBody;
			NodeId Owner = Syntax.Is(Node, Role::MemberOwner) ? Node : Entry.Owner;
			if(Syntax.HasField(Node, ChildRole::Body) && Syntax.Is(Syntax.GetParentOf(Node), Role::FunctionScope)) Owner = NoNode;
			if(Syntax.IsAny(Node, {Role::FunctionScope, Role::MemberOwner})) HasReceiver = false;
			if(Syntax.Is(Node, Role::MemberOrderBody) && Syntax.Is(Syntax.GetParentOf(Node), Role::MemberOwner)) HasReceiver = true;
			if(Mode == MemberFactMode::Modifiers && Syntax.Is(Node, Role::MemberBindingModifier)) {
				const bool IsDecorator = Syntax.Is(Node, Role::DeclDecorator);
				const KindDef &Base = *Syntax.Nodes[Node].Kind.Def;
				for(const NodeId Target : Syntax.GetChildrenOf(Node)) {
					if(Syntax.IsNamed(Target)) {
						const std::string Resolved = Flow.ResolveReference(Target, !IsDecorator);
						if(
							const KindDef &Kind = Profile.GetBindingKindOf(Base, Resolved, Owner == NoNode ? nullptr : Syntax.Nodes[Owner].Kind.Def);
							&Kind != &Base
						) Syntax.Nodes[Node].Kind.Def = &Kind;
					}
				}
			} else if(Mode == MemberFactMode::Input && HasReceiver && Syntax.Is(Node, Role::MemberDeclCall)) if(
				const NodeId Object = Flow.UnwrapCallTarget(Syntax.GetFieldChild(Node, ChildRole::Object));
				Object == NoNode || Syntax.Is(Object, Role::ThisRef)
			) {
				const NodeId Target = Syntax.GetFieldChild(Node, ChildRole::Function);
				const std::string Resolved = Flow.ResolveReference(Target);
				Syntax.Nodes[Node].Kind.Def = &Profile.GetBindingKindOf(*Syntax.Nodes[Node].Kind.Def, Resolved);
			}
			for(const NodeId Child : Syntax.GetChildrenOf(Node)) {
				Pending.push_back(
					{
						.Node = Child,
						.Owner = Owner,
						.IsInHandler = IsInHandler && !Syntax.HasField(Child, ChildRole::Body),
						.IsInTypeBody = HasReceiver
					}
				);
			}
		}
		// 終了
		return;
	}

	/**
	 * 回復した最上位の単位を並べる固定種別の取得関数
	 * @return 原文又はパーサーへの参照を持たない共通の種別
	 * @throws std::bad_alloc 役割の一覧を確保出来ない場合
	 */
	const KindDef &SourceProjector::GetProtectionRootKind() {
		static const KindDef Kind = [] -> KindDef {
			KindDef Result;
			Result.IsNamed = true;
			for(const Role Item : {Role::DeclSeq, Role::DocHostSeq, Role::StmtHost, Role::StmtSeq}) {
				Result.Roles.set(static_cast<size_t>(Item));
			}
			Result.InitRoleList();
			// 独立した構文単位を並べる根の役割の返戻
			return Result;
		}();
		// 固定の種別の返戻
		return Kind;
	}

	/**
	 * コメントを分離した解析結果のノード表への投影関数（整形仕様 4.4，5.3）
	 * コメントをアンカーへ紐付けた構文木を，独自のノード表とアンカーのノード毎のコメントへコピーする（アンカーへ紐付けたコメントのノードはコピーしない）
	 * パーサーが補ったトークン (`MISSING`) は原文に無い為にノードを作らず，文法が子に出さない隠れたトークンは無名のトークンのノードにする
	 * 入力のバイト数 N，ノード数 V，コメント数 K，エラー領域数 Z，所有対応数 E と呼出先の費用 Q に対し O(N + V log(2 + Z) + K + E + Q)
	 * @param Profile 入力で確定した文法
	 * @param SrcTree 解析結果（書き換えない）
	 * @param Input 適応済の入力，修復前のテキスト，子のコードとコメントの所有経路及び静的解析の事実を記録するか
	 * @param Separated 投影の間だけ持つコメントの分離の結果
	 * @return ノード表・コメント・入力の問題
	 * @throws FormatLimitExceeded 分離の対象のコメントが残る場合，テキストを保つ領域へコメントが紐付く場合，自己終了のタグの要素又はテンプレートの境界の定義が無い場合，又は子の所有経路が不完全・重複・欠落する場合（投影の不具合）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::invalid_argument 呼出先へ渡す投影の引数が契約を満たさない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	ProjectionResult SourceProjector::ProjectNodes(
		const GrammarProfile &Profile,
		const ::ParsedTree &SrcTree,
		const ParseInput &Input,
		CommentSeparation &Separated
	) {
		// 投影先のノード表と入力の問題の準備
		const ReadingRules &TreeReading = SrcTree.GetReading(), &Rules = Profile.GetReading();
		ProjectionResult Result{SyntaxModel(Profile.GetRules(), Profile.GetChildRoleMask()), CommentRepository(), {}};
		// モジュールと古典スクリプトを分ける文法では，入力側で確定したモジュールの読みと CommonJS の入力から最上位の束縛の共有を確定する（整形仕様 3.1）
		if(!Rules.ScriptAwaitStandIn.empty()) {
			Result.Syntax.HasPrivateTopBindings = SrcTree.DecidedGoal.value_or(Rules.SrcGoal) == Lang::SrcGoal::Module || Rules.IsCommonJs;
		}
		SyntaxModel &Syntax = Result.Syntax;
		// 投影するノードと其の親・子の役割
		struct Frame {
			TSNode Node; // パーサーのノード（隠れたトークンは空）
			NodeId Parent; // 投影済の親
			uint64_t Fields; // 親の中の子の役割の集合
			std::pair<uint32_t, uint32_t> Hidden{}; // 隠れたトークンの原文の範囲
			TSNode ParentNode{}; // パーサーの親のノード（深さに比例する親の探索を避ける）
			std::vector<TSNode> Groups{}; // 投影せずに内側の子へ紐付を渡す解析用の括弧のラッパー
			bool IsInVerbatim = false; // 分離検査で逐語領域の内部を除くか
			bool IsUnprojected = false; // 投影せず，記録と分離検査だけを行う子か
			bool IsUnprojectedShell = false; // 別に並べた子孫を重ねて記録しないラッパーか
			bool IsCovered = false; // 前の保護ノードの本文に含む兄弟か（紐付いたコメントを其の保護ノードへ移す）
			bool IsProtectedGap = false; // 最上位の確定した単位の間を保護するか
			size_t GapTail = std::string::npos; // 最上位の保護本文の最後に終わる子の親子表の記録番号（無ければ番兵）
			TSSymbol Symbol = 0; // 親子表から引き継ぐ記号（根は其の記録から読む）
			TSSymbol TrailSymbol = 0; // 最上位の保護本文の末尾の宣言の記号（不明なら０）
			TSSymbol ReboundSymbol = 0; // 初期値と誤読した本体の投影先の記号
			bool IsEmptyDeclaration = false; // 関数本体の後に独立する空の宣言か
			bool IsEmptyDeclScope = false; // 空の宣言を無視する本体に直接属するか
			bool IsEmptyStmtBranch = false; // 無名の空文・空宣言を直接並べるコンテナーの中の条件コンパイルの枝に直接属するか
			size_t Relation = std::string::npos; // 同じ木の親子表の記録番号（隠れたトークンは番号を持たない）
		};
		// 文字列化・連結する実引数と反復の位置
		struct ArgScope {
			const ::ParsedTree::MacroCall *Call; // 前処理の読む実引数の区切と観測（閉じの処理で参照を終える）
			uint32_t Open; // 開括弧の位置
			uint32_t Argument = 0; // プリプロセッサーが読む実引数の番号
			bool ShouldInheritWhitespace = false; // 外側の実引数の空白も観測されるか
		};
		std::vector<ArgScope> Arguments;
		// 原文順の投影と同じ向きに進む，宣言のマクロの復元位置
		const std::vector<LexemeRestoration> &LexemeRestorations = SrcTree.GetLexemeRestorations();
		size_t MacroRestorationIdx = 0;
		std::vector<std::pair<NodeId, size_t>> EmptyCalls; // 空の呼出と，其の前に在るコメントの数
		// 呼出の実引数が観測されるかの判定
		const auto IsObservedArgument =
		[](const ::ParsedTree::MacroCall &Call, const size_t Argument, const ::ParsedTree::MacroUse Use) -> bool {
			// 実引数の観測のビットの有無の返戻
			return Argument < Call.Args.size() && Call.Args[Argument] & static_cast<uint8_t>(Use);
		};
		// 名前の無い開丸括弧のトークンかの判定
		const auto IsOpeningParen = [](const KindDef &Kind) -> bool {
			// 開丸括弧のトークンかの返戻
			return !Kind.IsNamed && Kind.Roles.test(static_cast<size_t>(Role::OpeningParenToken));
		};
		// 文字・数値・文字列・真偽値のリテラルかの判定
		const auto IsLiteralToken = [](const KindDef &Kind) -> bool {
			// 値を直接綴るリテラルかの返戻
			return Kind.Roles.test(static_cast<size_t>(Role::ExprStmtLiteral)) || Kind.Roles.test(static_cast<size_t>(Role::NumLiteral)) ||
			Kind.Roles.test(static_cast<size_t>(Role::StrLikeAll));
		};
		// 投影と同じ前順で，閉じた呼出を終え，現在の実引数を原文の区切の位置迄進める
		const auto EnterArgument = [&Arguments](const uint32_t Start) -> void {
			// 位置を過ぎた呼出の終了
			while(!Arguments.empty() && Arguments.back().Call->Close < Start) Arguments.pop_back();
			if(!Arguments.empty()) {
				ArgScope &Scope = Arguments.back();
				while(Scope.Argument < Scope.Call->Commas.size() && Scope.Call->Commas[Scope.Argument] < Start) ++Scope.Argument;
			}
			// 終了
			return;
		};
		// 外側の括弧と固定の実引数の区切を含めない，空白を観測される実引数のトークンかの判定
		const auto IsWhitespaceObserved = [&](const uint32_t Start) -> bool {
			// 現在の実引数の位置の更新
			EnterArgument(Start);
			// 呼出の外のトークンの返戻
			if(Arguments.empty()) return false;
			const ArgScope &Scope = Arguments.back();
			const bool IsComma = Scope.Argument < Scope.Call->Commas.size() && Scope.Call->Commas[Scope.Argument] == Start;
			// 外側から引き継ぐ観測又は現在の実引数と区切の観測の有無の返戻
			return Scope.ShouldInheritWhitespace || Start != Scope.Open && Start != Scope.Call->Close && (
				IsComma ?
				IsObservedArgument(*Scope.Call, Scope.Argument + 1, ::ParsedTree::MacroUse::Comma) :
				IsObservedArgument(*Scope.Call, Scope.Argument, ::ParsedTree::MacroUse::Stringized)
			);
		};
		// 語と被演算子の間の改行が，ブロックコメントの外に在るかの判定（中に在る改行は，文中コメントが其の儘保つ）
		// 間の空白とコメントの長さ G に対し O(G)
		// @param Word 被演算子の前の語
		// @return ブロックコメントの外に改行が在れば `true`
		const auto HasOuterLineBreakAfter = [&Input, &Rules, &SrcTree](const TSNode Word) -> bool {
			std::string_view Text = Input.GetSrcText();
			for(const ParsedChild &Child : SrcTree.GetChildrenOf(SrcTree.GetParentOf(Word))) {
				if(SrcTree.GetStart(Child.Node) < SrcTree.GetEnd(Word) || SrcTree.Is(Child.Node, Role::Comment)) continue;
				Text = Text.substr(0, SrcTree.OffsetInInput(SrcTree.GetStart(Child.Node)));
				break;
			}
			const std::string_view Opener = CommentRepository::GetOpenerOf(CommentNotation::Block);
			const std::string_view Closer = CommentRepository::GetCloserOf(CommentNotation::Block);
			uint32_t At = TextEdit::SkipSpaceRight(Text, Rules, SrcTree.OffsetInInput(SrcTree.GetEnd(Word), true));
			while(Text.substr(At).starts_with(Opener)) {
				const size_t Close = Text.find(Closer, At + Opener.size());
				// 閉じないコメントの後に改行の無い事の返戻
				if(Close == std::string_view::npos) return false;
				At = TextEdit::SkipSpaceRight(Text, Rules, static_cast<uint32_t>(Close + Closer.size()));
			}
			// 被演算子の前に，行の区切か，行の終わり迄続くコメントが在るかの返戻
			return At < Text.size();
		};
		// ノードの子孫に紐付いたコメントの有無（ノードを作らない部分木へ紐付いた物は置場を失う）
		const auto HasAttached = [&SrcTree, &Separated](const TSNode Node) -> bool {
			// 部分木の範囲に紐付の有るかの返戻
			return Separated.HasAttachedCommentInRange(SrcTree.GetStart(Node), SrcTree.GetEnd(Node) + 1) && (
				!Separated.GetLeading(Node).empty() || !Separated.GetTrailing(Node).empty() || HasDescendantOf(
					Node,
					[&Separated](const TSNode Sub) -> bool {
						// 子孫の紐付の有無の返戻
						return !Separated.GetLeading(Sub).empty() || !Separated.GetTrailing(Sub).empty();
					}
				)
			);
		};
		// 親の中で既に投影した最後のノード（親に無ければ祖先の中で親より前のノード，除くノードは数えない）
		const auto LastProjected = [&Result](NodeId Parent, const NodeId Excluded) -> NodeId {
			// 直前に投影した兄弟の探索
			for(NodeId Up = Parent; Up != NoNode; Up = Result.Syntax.Nodes[Up].Parent) {
				const std::span<const NodeId> Siblings = Result.Syntax.Nodes[Up].Children;
				for(std::span<const NodeId>::reverse_iterator Found = Siblings.rbegin(); Found != Siblings.rend(); ++Found) {
					// 除くノードでも其の祖先でもない最後の子の返戻
					if(*Found != Excluded && *Found != Parent) return *Found;
				}
				Parent = Up;
			}
			// 前に投影したノードの無い事の返戻
			return NoNode;
		};
		// ノードを作らない又は出力の位置を持たない部分木へ紐付いたコメントの移譲
		// 空の本体の中の独立した物は本体の所有者の空の本体の物とし，其の他は既に投影した直前のノードの後（無ければ部分木を置き換えた親の同じ側）の物とする
		const auto MoveAttached =
		[&Separated, &Result](const TSNode Node, const NodeId Parent, const NodeId Owner, const NodeId Prev, const bool IsSubtree) ->
		void {
			// 部分木の投影位置の移譲
			const auto Transfer = [&](const TSNode Sub) -> void {
				// 部分木に属するコメントの移管
				for(const std::vector<CommentRecord> *const Attached : {&Separated.GetLeading(Sub), &Separated.GetTrailing(Sub)}) {
					for(CommentRecord Record : *Attached) {
						if(Owner != NoNode && Record.Kind == CommentKind::OwnLine) {
							Record.Anchor = Owner;
							Record.Placement.Side = CommentPlacement::Before;
							Record.Placement.IsEmptyBody = true;
						} else if(Prev != NoNode) {
							Record.Anchor = Prev;
							Record.Placement.Side = CommentPlacement::After;
							Record.Placement.TokensBefore = 0;
						} else {
							Record.Anchor = Parent;
							// 子孫の後に続くトークンの数は，部分木を置き換えたノードの外では数えない
							if(!ts_node_eq(Sub, Node)) Record.Placement.TokensBefore = 0;
						}
						Result.Comments.Add(std::move(Record));
					}
				}
				// 終了
				return;
			};
			Transfer(Node);
			if(IsSubtree) {
				WalkChildrenCursor(
					Node,
					[&Transfer](const TSNode Sub) -> bool {
						// 子孫のコメントの移管
						Transfer(Sub);
						// 子孫の走査を続ける事の返戻
						return true;
					}
				);
			}
			// 終了
			return;
		};
		// PHP の本体の範囲（其の外の地の文は走査の後に逐語の子として加え，閉タグの後の子とコメントは投影しない，整形仕様 5.6）
		const std::pair<uint32_t, uint32_t> BodyBounds = ParseAdapter::GetOuterTextBounds(SrcTree);
		const uint32_t BodyStart = BodyBounds.first, BodyEnd = BodyBounds.second;
		// テキストを保つ領域に残るコメントの範囲（原文順）と，解析用の括弧と原文に無い解析用のトークンの位置（昇順）
		GapExclusions Gaps{SrcTree.CollectCommentRanges(BodyEnd), {}};
		std::vector<bool> IsSynthetic(SrcTree.size() + 1);
		for(const std::pair<uint32_t, uint32_t> &Group : SrcTree.GetSyntheticGroups()) {
			IsSynthetic[Group.first] = true;
			IsSynthetic[Group.second] = true;
		}
		for(const LexemeRestoration &Restoration : SrcTree.GetLexemeRestorations()) {
			if(!Restoration.HasKindRestoration || !Restoration.Original.empty()) continue;
			std::fill(IsSynthetic.begin() + Restoration.Start, IsSynthetic.begin() + Restoration.End, true);
		}
		for(size_t Pos = 0; Pos < IsSynthetic.size(); ++Pos) if(IsSynthetic[Pos]) {
			Gaps.SyntheticPositions.push_back(static_cast<uint32_t>(Pos));
		}
		Gaps.Inserted.reserve(SrcTree.GetInsertedBreaks().size() + Gaps.SyntheticPositions.size());
		std::ranges::set_union(SrcTree.GetInsertedBreaks(), Gaps.SyntheticPositions, std::back_inserter(Gaps.Inserted));
		const std::vector<std::pair<uint32_t, uint32_t>> &CommentRanges = Gaps.CommentRanges, EmptyComments;
		const std::vector<std::pair<uint32_t, uint32_t>> &InputComments =
		SrcTree.HasError(SrcTree.GetRoot()) || !Input.ProtectedRanges.empty() ? Input.GetInputComments(SrcTree) : EmptyComments;
		// コメントの間のコードの断片から順に集める改行の事実
		struct CodeLines {
			bool HasNewline = false; // コードの断片に改行を含むか
			bool HasContent = false; // 空白でないコードを読んだか
			bool IsAfterBreak = false; // 空白でないコードの後に改行を読んだか
			bool IsMultiline = false; // 空白でないコードが２行以上に在るか
		};
		// コードの断片の改行と空白でない字の読込
		const auto ReadCode = [](CodeLines &Lines, const std::string_view Piece) -> void {
			for(const char Char : Piece) {
				if(Char == '\n') {
					Lines.HasNewline = true;
					Lines.IsAfterBreak = Lines.HasContent;
				} else if(std::string_view(" \t\v\f\r").find(Char) == std::string_view::npos) {
					Lines.IsMultiline = Lines.IsMultiline || Lines.IsAfterBreak;
					Lines.HasContent = true;
				}
			}
			// 終了
			return;
		};
		// 解析用の本文に残したコメントの，其の位置毎の記録
		const std::unordered_map<uint32_t, const EscapedComment *> PlacedComments = SrcTree.CollectPlacedComments();
		// テキストを保つ領域のテキストの中のコメントの範囲から，本文の物理改行とコードの改行・行数を分ける
		const auto RecordKept = [&SrcTree, &Separated, &CommentRanges, &InputComments, &PlacedComments, &Result, &ReadCode, &Input](
			const uint32_t Start,
			const uint32_t End,
			const NodeId Id
		) -> void {
			// 逐語領域のテキストの取得
			const std::string_view Lexeme = Result.Syntax.Nodes[Id].Lexeme;
			if(Result.Syntax.Is(Id, Role::Error)) {
				const uint32_t From = SrcTree.OffsetInInput(Start);
				// 直後のコメントを間隙又は記録が持つ構文は，其のコメントの前迄を本文とする
				const size_t To = std::min<size_t>(Input.GetProtectedInputEnd(SrcTree, End), From + Lexeme.size());
				size_t Cursor = 0;
				CodeLines Lines;
				for(
					std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Comment =
					std::lower_bound(InputComments.begin(), InputComments.end(), std::pair<uint32_t, uint32_t>(From, 0));
					Comment != InputComments.end() && Comment->second <= To;
					++Comment
				) {
					const uint32_t Begin = Comment->first - From, Limit = Comment->second - From;
					ReadCode(Lines, Lexeme.substr(Cursor, Begin - Cursor));
					Cursor = Limit;
				}
				ReadCode(Lines, Lexeme.substr(Cursor));
				// 入力の末尾迄の閉じない複数行の本文は，後ろに物理行が続く改行を持てば，空行だけの行も本文の行として其の構文を複数行とする（整形仕様 5.4）
				const bool HasOpenBodyBreak = Input.UnclosedTail && Start <= *Input.UnclosedTail && *Input.UnclosedTail + 1 < End &&
				std::string_view(SrcTree).substr(*Input.UnclosedTail, End - 1 - *Input.UnclosedTail).find('\n') != std::string_view::npos;
				Result.Syntax.Nodes[Id].Facts.HasCodeNewline = Lines.HasNewline;
				Result.Syntax.Nodes[Id].Facts.HasMultilineCode = Lines.IsMultiline || HasOpenBodyBreak;
				// エラー内部のコメントは原文の一部とし，通常の記録へ分離しない
				return;
			}
			std::vector<std::pair<uint32_t, uint32_t>> Comments;
			size_t Cursor = 0;
			for(
				std::vector<std::pair<uint32_t, uint32_t>>::const_iterator It =
				std::lower_bound(CommentRanges.begin(), CommentRanges.end(), std::pair<uint32_t, uint32_t>(Start, 0));
				It != CommentRanges.end() && It->second <= End;
				++It
			) {
				// アンカーへ紐付けてテキストから除いたコメントの読飛し
				if(Separated.IsSeparatedAt(It->first)) continue;
				std::string Decoded;
				std::string_view Body = std::string_view(SrcTree).substr(It->first, It->second - It->first);
				// 解析用の本文に残したコメントは，記録に控えた復元済のテキスト
				if(
					const std::unordered_map<uint32_t, const EscapedComment *>::const_iterator Placed = PlacedComments.find(It->first);
					Placed != PlacedComments.end()
				) Body = Placed->second->Text;
				else if(SrcTree.HasCodeTextDecoding()) {
					Decoded = ParseAdapter::DecodeLexeme(SrcTree, std::string(Body), It->first);
					Body = Decoded;
				}
				const size_t At = Lexeme.find(Body, Cursor);
				if(At == std::string::npos) {
					throw FormatLimitExceeded("a comment kept in a verbatim region is lost", FailureReason::FormatterDefect);
				}
				Comments.emplace_back(static_cast<uint32_t>(At), static_cast<uint32_t>(At + Body.size()));
				Cursor = At + Body.size();
			}
			// 確定したコメント範囲の間だけを調べ，本文の物理改行とコードの改行を分ける
			if(!Comments.empty()) {
				const std::string_view Text = Lexeme;
				size_t From = 0;
				CodeLines Lines;
				// 位置順の原文保持の範囲の間のコードの読込
				for(const std::pair<uint32_t, uint32_t> &Range : Comments) {
					if(From < Range.first) ReadCode(Lines, Text.substr(From, Range.first - From));
					From = std::max(From, static_cast<size_t>(Range.second));
				}
				ReadCode(Lines, Text.substr(From));
				Result.Syntax.Nodes[Id].Facts.HasCodeNewline = Lines.HasNewline;
				Result.Syntax.Nodes[Id].Facts.HasMultilineCode = Lines.IsMultiline;
			}
			// 終了
			return;
		};
		// 投影したノード毎の原文の出所（構文事実の記録に使い，中核へは渡さない）と，融合する境界のコメントの後の最初のトークンか
		std::vector<Origin> Sources;
		std::vector<TSSymbol> Symbols;
		std::vector<bool> IsSeparatedBefore;
		// 投影するノードの数はパーサーのノードの数に概ね等しい為，伸長の度の再確保を避ける（ノード表は `deque` の為に予約を持たない）
		const TSNode RootNode = SrcTree.GetRoot();
		const bool HasTreeError = SrcTree.HasError(RootNode);
		const uint32_t DescendantCount = ts_node_descendant_count(RootNode);
		Syntax.KeptAfter.reserve(DescendantCount);
		Sources.reserve(DescendantCount);
		Symbols.reserve(DescendantCount);
		// 記号は出所へ重ねて持たず，此の列を構文事実の記録で読む
		const auto RecordOrigin = [&](const Origin Src, const TSSymbol Symbol = 0) -> void {
			// 原文の位置と記号の記録
			Sources.push_back(Src);
			Symbols.push_back(Symbol);
			// 終了
			return;
		};
		IsSeparatedBefore.reserve(Sources.capacity());
		// 名前が，関数の本体の外に在るマクロの呼出の項目を始めるかの判定関数
		const auto DoesStartMacroItem = [&](const NodeId Name) -> bool {
			// 名前と同じ位置で始まる祖先の項目
			NodeId Item = Name;
			while(
				Item != NoNode && Sources[Item].Start == Sources[Name].Start && Syntax.Nodes[Item].Kind.Def != TreeReading.MacroItemKind
			) Item = Syntax.Nodes[Item].Parent;
			// 項目を始めない名前の返戻
			if(Item == NoNode || Sources[Item].Start != Sources[Name].Start) return false;
			while(Item != NoNode && !Syntax.Is(Item, Role::CompoundBody)) Item = Syntax.Nodes[Item].Parent;
			// 囲む関数の本体の無い事の返戻
			return Item == NoNode;
		};
		// 開括弧が始める，文字列化・連結する実引数を持つマクロの呼出の取得関数
		// 前処理は構文の種類を見ず，名前の直後の開括弧から対の閉括弧迄を実引数として読む
		const auto GetMacroCall = [&](const uint32_t Open, const TSNode Args) -> const ::ParsedTree::MacroCall * {
			// 直前に投影したトークンの探索
			NodeId Name = static_cast<NodeId>(Syntax.Nodes.size());
			while(Name && Syntax.Nodes[Name - 1].Lexeme.empty()) --Name;
			// 前にトークンの無い開括弧の返戻
			if(!Name--) return nullptr;
			NodeId Owner = Name;
			while(Owner != NoNode && Sources[Owner].End <= Open && !Syntax.Is(Owner, Role::Preproc)) Owner = Syntax.Nodes[Owner].Parent;
			// 定義の見出の名前と，前の行のディレクティブの中の名前の返戻
			if(Syntax.Is(Owner, Role::Preproc)) return nullptr;
			// 文字列化・連結する実引数を持つ呼出の返戻
			return SrcTree.GetMacroCall(Open, Sources[Name].End, DoesStartMacroItem(Name) ? Args : TSNode{});
		};
		bool IsSeparatorPending = false;
		std::vector<Frame> Stack{{RootNode, NoNode, 0}}, Children;
		SrcTree.RecordNodeRelations();
		Stack.front().Relation = 0;
		// 分離するコメントの無い入力では，全体の分離検査とコメントの移管を省く（解析用の本文から退避したコメントもノードへ紐付いて居る）
		Stack.front().IsInVerbatim =
		TreeReading.HasCommentDocContent || SrcTree.Syntax.Comments->Nodes.empty() && SrcTree.EscapedComments.empty();
		std::span<const ParsedChild> ParsedChildren;
		std::vector<bool> IsGroupConsumed(SrcTree.GetSyntheticGroups().size());
		// 原文で保護する領域の解析用の囲みは，原文への復元で処理し通常の投影へ渡さない
		size_t ProtectedRange = 0;
		if(!Input.ProtectedRanges.empty()) for(size_t Idx = 0; Idx < IsGroupConsumed.size(); ++Idx) {
			const std::pair<uint32_t, uint32_t> &Group = SrcTree.GetSyntheticGroups()[Idx];
			while(ProtectedRange < Input.ProtectedRanges.size() && Input.ProtectedRanges[ProtectedRange].second <= Group.first) {
				++ProtectedRange;
			}
			IsGroupConsumed[Idx] =
			ProtectedRange < Input.ProtectedRanges.size() && Input.ProtectedRanges[ProtectedRange].first <= Group.first &&
			Group.second < Input.ProtectedRanges[ProtectedRange].second;
		}
		const size_t HaltedStart = SrcTree.GetHaltedDataStart();
		bool HasProjectedData = false;
		const uint32_t CodeEnd = static_cast<uint32_t>(HaltedStart == std::string::npos ? SrcTree.size() : HaltedStart);
		const bool HasOuterTail = BodyEnd < CodeEnd;
		// CSS の宣言の値の語の記号
		const TSSymbol PlainVal = Profile.FindSymbolWithRole(Role::UnitText);
		// 解析用の配列の宣言子から戻す，幅を指定する宣言子の定義
		const TSSymbol SizedDeclarator = Profile.FindSymbolWithRole(Role::SizedDeclarator);
		// 解析用の初期化子の並びから戻す，直接の初期化の実引数の並びの定義
		const TSSymbol DirectInitArgs = Profile.FindSymbolWithRole(Role::ArgSeq);
		// 型引数付宣言の読違を持たない文法では，ノード毎の束縛照会を行わない
		const bool CanReadTemplateDecl = Rules.CanMisreadTemplateDecls, HasUrlArgs = !Rules.UrlFunctionHead.empty();
		// 数値トークンへ吸収された符号を分ける，文法が持つ単項式の生成定義
		const TSSymbol NumericUnary = Profile.FindSymbolWithRole(Role::UnaryOperation);
		// メンバーの初期値と誤読した関数本体を投影する固定の記号
		const TSSymbol FunctionDefinition = Profile.FindSymbolWithRole(Role::FunctionDef);
		const TSSymbol CompoundBody = Profile.FindSymbolWithRole(Role::CompoundBody);
		// 自己終了のタグを包む要素は，開始・終了タグを持つ要素と同じ定義を使う
		const TSSymbol MarkupElement = Profile.FindSymbolWithRole(Role::MarkupElement);
		// 投影の記録順のパーサーノード（原文順，各ノードを１度だけ記録する）
		std::vector<const TSNode *> RecordedNodes;
		std::vector<TSNode> ExtraNodes;
		std::deque<TSNode> ContextNodes;
		std::vector<std::pair<uint32_t, uint32_t>> TemplateDecls;
		RecordedNodes.reserve(DescendantCount);
		// 分離検査で子孫を数えない逐語領域の判定（原文の構造だけでテキストを保つノードはコメントの分離と同じ判定で選ぶ）
		const auto IsVerbatimCommentHost = [&](const TSNode Node, const TSSymbol Symbol) -> bool {
			// 逐語領域のコメントの所属判定
			const RoleSet &Roles = SrcTree.GetProfile().GetKindOf(Symbol).Roles;
			// 逐語の所属の返戻
			return Roles.test(static_cast<size_t>(Role::SrcLeaf)) || Roles.test(static_cast<size_t>(Role::SpaceSkip)) ||
			HasUrlArgs && SrcTree.IsCssUrlArgs(Node) || SrcTree.IsProtectedError(Node) || ts_node_child_count(Node) &&
			GetStructuralVerbatim(SrcTree, Node, Roles, SrcTree.GetChildrenOf(Node), Input.HasFilePreamble).value_or(false);
		};
		// 投影の記録順のノードの記録と，同じ訪問での分離検査
		const auto RecordNode =
		[&](const TSNode Node, const ParsedChild &Record, const TSSymbol Symbol, const bool IsInVerbatim) -> void {
			// 投影するノードと分離した範囲の記録
			const bool IsComment =
			!ts_node_is_null(Node) && SrcTree.GetProfile().GetKindOf(Symbol).Roles.test(static_cast<size_t>(Role::Comment));
			if(
				!IsInVerbatim && IsComment && !Separated.IsSeparatedComment(SrcTree, Node) && SrcTree.GetStart(Node) < BodyEnd &&
				IsDetached(SrcTree, Node)
			) throw FormatLimitExceeded("comment nodes reach the core passes", FailureReason::FormatterDefect);
			if(!ts_node_is_null(Node)) {
				if(Node.id == Record.Node.id && Node.tree == Record.Node.tree && std::ranges::equal(Node.context, Record.Node.context)) {
					RecordedNodes.push_back(&Record.Node);
				} else {
					ContextNodes.push_back(Node);
					RecordedNodes.push_back(&ContextNodes.back());
				}
			}
			// 終了
			return;
		};
		bool IsInVerbatim = false;
		// 子孫の訪問は同じ世代の子列を読み，作業列の容量を逐語領域間で再使用する
		struct DescendantFrame {
			std::span<const ParsedChild> Children; // 既に記録した直接子
			size_t Next; // 次に訪ねる子の位置
			bool IsExcluded; // 此の親迄の逐語の所属
		};
		std::vector<DescendantFrame> Descendants;
		// 投影しない子孫にも逐語の所属を継ぎ，分離検査と記録を同じ順に行う
		const auto RecordDescendants = [&](const ParsedChild &Record) -> void {
			// 子孫の逐語の所属と分離範囲の記録
			const std::span<const ParsedChild> Direct = SrcTree.GetChildrenAt(Record.Relation);
			// 子を持たないノードの終了
			if(Direct.empty()) return;
			Descendants.clear();
			Descendants.push_back({Direct, 0, IsInVerbatim || IsVerbatimCommentHost(Record.Node, Record.Symbol)});
			while(!Descendants.empty()) {
				DescendantFrame &Parent = Descendants.back();
				if(Parent.Next == Parent.Children.size()) {
					Descendants.pop_back();
					continue;
				}
				const ParsedChild &Part = Parent.Children[Parent.Next++];
				RecordNode(Part.Node, Part, Part.Symbol, Parent.IsExcluded);
				const bool IsExcluded = Parent.IsExcluded || IsVerbatimCommentHost(Part.Node, Part.Symbol);
				if(const std::span<const ParsedChild> Nested = SrcTree.GetChildrenAt(Part.Relation); !Nested.empty()) {
					Descendants.push_back({Nested, 0, IsExcluded});
				}
			}
			// 終了
			return;
		};
		// 外側へ広げた保護ノードの識別
		std::unordered_map<const void *, std::pair<uint32_t, uint32_t>> ProtectedErrors;
		std::unordered_set<const void *> HeaderParts; // 保護ノードの内，後の本体の見出の部品
		for(const ProtectedError &Error : Input.ProtectedErrors) {
			ProtectedErrors.emplace(Error.Node.id, Error.Range);
			if(Error.IsHeaderPart) HeaderParts.insert(Error.Node.id);
		}
		std::vector<size_t> UnitPending; // 部分木の未訪問のノードの作業列（呼出毎に使い回す）
		// 保護する単位の右端を確定出来ないか（最後の葉か単位の直後の兄弟がパーサーの補ったトークンか，条件分岐に属さない条件コンパイルの指示のトークンを含み，後の枝・構文が其の単位の続きを担い得る，整形仕様 5.4）
		// 見出の部品は，後の本体の開きが右端を定める為，指示の行が部品の最初の行か最後の行を成す物だけを確定出来ない物とする
		// 単位の部分木のノード数 V と，指示の行の長さの合計 L に対し O(V + L)
		const auto IsUnsettledUnit = [&SrcTree, &UnitPending, &HeaderParts](const size_t Unit) -> bool {
			// 最後の葉の探索（親子表の子列を辿る）
			size_t Leaf = Unit;
			for(std::span<const ParsedChild> Parts = SrcTree.GetChildrenAt(Leaf); !Parts.empty(); Parts = SrcTree.GetChildrenAt(Leaf)) {
				Leaf = Parts.back().Relation;
			}
			const uint32_t Parent = SrcTree.Syntax.Relations->Parents.Records[Unit].Parent;
			const uint32_t Next = Parent == std::numeric_limits<uint32_t>::max() ?
			0 :
			SrcTree.Syntax.Relations->Parents.Records[Unit].Slot - SrcTree.Syntax.Relations->Parents.Records[Parent].Begin + 1;
			// 最後の葉か，単位の直後の区切が欠落した単位の返戻
			if(
				SrcTree.GetNodeAt(Leaf).IsMissing ||
				Next && Next < SrcTree.GetChildrenAt(Parent).size() && SrcTree.GetChildrenAt(Parent)[Next].IsMissing
			) return true;
			// 条件分岐の外の条件コンパイルの指示のトークンの探索
			UnitPending.assign(1, Unit);
			while(!UnitPending.empty()) {
				const size_t Node = UnitPending.back();
				UnitPending.pop_back();
				const bool IsBranch = SrcTree.Is(SrcTree.GetNodeAt(Node).Node, Role::PreprocBranch);
				for(const ParsedChild &Part : SrcTree.GetChildrenAt(Node)) {
					if(!IsBranch && (SrcTree.Is(Part.Node, Role::PreprocDirectiveOpen) || SrcTree.Is(Part.Node, Role::PreprocDirectiveClose))) {
						const ParsedChild &Record = SrcTree.GetNodeAt(Unit);
						const std::string_view Text = std::string_view(SrcTree).substr(0, Record.End);
						const size_t Before = Text.find_last_of('\n', Part.GetStart());
						// 条件分岐の外の指示のトークンを含む単位の返戻
						if(
							!HeaderParts.contains(Record.Node.id) || Before == std::string_view::npos || Before < Record.GetStart() ||
							Text.find('\n', Part.End) == std::string_view::npos
						) return true;
					}
					UnitPending.push_back(Part.Relation);
				}
			}
			// 右端を確定出来る事の返戻
			return false;
		};
		// 文の並びの読めない記号のトークンが，改行も文の区切も挟まずに前の兄弟へ続くか（前の構文の続きでない事を確定出来ず，前の境界を保つ，整形仕様 2.1，5.4）
		// 前の兄弟との間隙の長さ G に対し O(G)
		// @param Unit 保護する単位の親子表の記録番号
		// @return 前の兄弟へ続く記号のトークンなら `true`
		const auto IsJoinedToken = [&SrcTree](const size_t Unit) -> bool {
			const ParsedChild &Record = SrcTree.GetNodeAt(Unit);
			const uint32_t Parent = SrcTree.Syntax.Relations->Parents.Records[Unit].Parent;
			// 記号のトークンでない単位の返戻
			if(Parent == std::numeric_limits<uint32_t>::max() || !SrcTree.IsUnreadOperand(Record.Node)) return false;
			const std::span<const ParsedChild> Siblings = SrcTree.GetChildrenAt(Parent);
			const uint32_t Slot =
			SrcTree.Syntax.Relations->Parents.Records[Unit].Slot - SrcTree.Syntax.Relations->Parents.Records[Parent].Begin;
			const uint32_t PrevEnd = Slot ? Siblings[Slot - 1].End : 0;
			// 前の兄弟との間隙に改行も文の区切も無いかの返戻
			return Slot &&
			SrcTree.GetCodeText().substr(PrevEnd, Record.GetStart() - PrevEnd).find_first_of(";\n") == std::string_view::npos;
		};
		// 投影しない最上位の子と開いた包みの各ノードを，其のコメントを移す保護本文の開始位置毎に控える
		std::unordered_map<uint32_t, std::vector<TSNode>> GapCommentHosts;
		uint32_t ErrorEnd = 0, DirectiveEnd = 0; // 直前の最外のエラー領域の終わり // 其の中で始まり其の後へ続くディレクティブの行の，入力での終わり（無ければ０）
		// 構文木からノード表への投影
		while(!Stack.empty()) {
			Frame Top = std::move(Stack.back());
			Stack.pop_back();
			IsInVerbatim = Top.IsInVerbatim;
			// パーサーが開いた要素の名前を失った位置の幅の無いノードは原文に字を持たない為，整形の構文へ加えない
			if(!ts_node_is_null(Top.Node) && SrcTree.Is(Top.Node, Role::LostElementNames)) continue;
			if(ts_node_is_null(Top.Node)) {
				// 隠れたトークンの無名のトークンのノード
				const uint32_t Start = Top.Hidden.first, End = Top.Hidden.second;
				// 本体の外の地の文の中のトークンの読飛し
				if(HasOuterTail && Start >= BodyEnd && ts_node_eq(Top.ParentNode, RootNode)) continue;
				const std::string_view Text = std::string_view(SrcTree).substr(Start, End - Start);
				const TSSymbol Symbol = Profile.GetTokenSymbol(Text);
				SyntaxNode Hidden(&Syntax.Nodes.get_allocator().Storage->Ranges);
				Hidden.Kind = {
					Top.IsProtectedGap ?
					&Profile.GetKindOf(std::numeric_limits<TSSymbol>::max()) :
					Symbol ? &Profile.GetKindOf(Symbol) : Profile.GetProjectionChecks(SrcTree.GetSymbol(Top.ParentNode)).HiddenLexemeKind
				};
				if(Top.IsProtectedGap) {
					Hidden.Facts.IsCompleteErrorUnit = HasCompleteErrorUnit(SrcTree, Top.Symbol, Top.ParentNode) &&
					(Top.GapTail == std::string::npos || !IsUnsettledUnit(Top.GapTail));
					Hidden.Facts.Add(ConstraintKind::ContainsError);
					Hidden.Facts.Add(ConstraintKind::Verbatim);
					if(Start < End && DoesEndInLiteral(SrcTree, Input, End)) Hidden.Facts.EditExtra().DoesEndInLiteral = true;
					if(Start < End && DoesStartWithHeaderEnd(SrcTree, Start)) Hidden.Facts.EditExtra().DoesStartWithHeaderEnd = true;
					// 終了タグから始まる領域は前の文と同じタグの続きで，独立した構文単位としない（整形仕様 7.2.2）
					if(Start < End && DoesStartWithCodeCloser(SrcTree, Start)) {
						Hidden.Facts.IsCompleteErrorUnit = false;
						Hidden.Facts.EditExtra().DoesStartWithCodeCloser = true;
					}
				}
				// 外側の構造種別を確定出来ない保護本文はエラー領域の空行比較の値，コードを持たない保護本文は値を持たない（整形仕様 4.2，7.3）
				const TSSymbol BlankSymbol = !Top.IsProtectedGap ? Symbol : Top.Symbol ? Top.Symbol : std::numeric_limits<TSSymbol>::max();
				Hidden.Facts.BlankKey = BlankSymbol && (!Top.IsProtectedGap || HasCodeText(SrcTree, Start, End, Input.UnclosedTail)) ?
				Profile.GetBlankKeyOf(BlankSymbol) :
				0;
				// 保護本文の末尾の宣言の構造種別が先頭と異なる場合は，後の単位との空行を末尾の宣言と比べる
				if(Top.IsProtectedGap && Hidden.Facts.BlankKey) {
					if(
						const uint32_t TrailKey = Profile.GetBlankKeyOf(Top.TrailSymbol ? Top.TrailSymbol : std::numeric_limits<TSSymbol>::max());
						TrailKey != Hidden.Facts.BlankKey
					) Hidden.Facts.EditExtra().TrailBlankKey = TrailKey;
				}
				Hidden.Parent = Top.Parent;
				Hidden.Lexeme = Top.IsProtectedGap ?
				std::string(Input.GetProtectedText(SrcTree, Start, End)) :
				ParseAdapter::DecodeLexeme(SrcTree, std::string(Text), Start);
				const NodeId Id = Syntax.AddNode(std::move(Hidden));
				RecordOrigin({NoNode, Start, End});
				IsSeparatedBefore.push_back(IsSeparatorPending);
				IsSeparatorPending = false;
				Syntax.Nodes[Id].Idx = static_cast<uint32_t>(Syntax.Nodes[Top.Parent].Children.size());
				Syntax.Nodes[Top.Parent].Children.push_back(Id);
				if(Top.IsProtectedGap) {
					RecordKept(Start, End, Id);
					// 保護本文の前後に在る，投影しないノードのコメントを其の保護本文の前後へ移す
					if(
						const std::unordered_map<uint32_t, std::vector<TSNode>>::const_iterator Hosts = GapCommentHosts.find(Start);
						Hosts != GapCommentHosts.end()
					) for(const TSNode Host : Hosts->second) MoveAttached(Host, Id, NoNode, NoNode, false);
				}
				continue;
			}
			const size_t RecordedIdx = RecordedNodes.size();
			const ParsedChild &TopRecord = SrcTree.GetNodeAt(Top.Relation);
			if(!Top.Symbol) Top.Symbol = TopRecord.Symbol;
			const bool IsProtectedError = TopRecord.IsProtectedError || ProtectedErrors.contains(Top.Node.id);
			IsInVerbatim = IsInVerbatim || IsProtectedError;
			RecordNode(Top.Node, TopRecord, Top.Symbol, IsInVerbatim);
			if(Top.IsUnprojected) {
				// 前の保護ノードの本文に含む兄弟の部分木に紐付いたコメントは，直前に投影した其の保護ノードへ移す（兄弟はノードを作らない）
				if(Top.IsCovered) MoveAttached(Top.Node, Syntax.Nodes[Top.Parent].Children.back(), NoNode, NoNode, true);
				// エラー領域に接する間隙に保つ空の文のコメントは，投影する `;` と同じく直前に投影したノードの後へ移す（保護本文の中の物は其の本文へ移す）
				else if(!IsInVerbatim && SrcTree.Is(Top.Node, Role::EmptyStmt)) {
					MoveAttached(Top.Node, Top.Parent, NoNode, LastProjected(Top.Parent, NoNode), true);
				}
				if(!Top.IsUnprojectedShell) RecordDescendants(TopRecord);
				continue;
			}
			// 最上位の確定した構文単位の間を，不透明な本文として投影する
			if(Top.Parent == NoNode && !Input.IndependentUnits.empty()) {
				SyntaxNode Root(&Syntax.Nodes.get_allocator().Storage->Ranges);
				Root.Kind = {SrcTree.IsError(Top.Node) ? &GetProtectionRootKind() : &Profile.GetKindOf(Top.Symbol)};
				Root.Facts.Add(ConstraintKind::ContainsError);
				const NodeId Id = Syntax.AddNode(std::move(Root));
				Syntax.Root = Id;
				RecordOrigin({static_cast<uint32_t>(RecordedIdx), 0, static_cast<uint32_t>(SrcTree.GetCodeText().size())});
				IsSeparatedBefore.push_back(false);
				MoveAttached(Top.Node, Id, NoNode, NoNode, false);
				Children.clear();
				size_t Unit = 0, Gap = 0, TailGap = 0;
				std::vector<uint32_t> GapTailEnds(Input.ProtectedGaps.size(), 0); // 保護本文毎の最後に終わる子の終わり
				std::vector<size_t> GapTails(Input.ProtectedGaps.size(), std::string::npos); // 保護本文毎の最後に終わる子の親子表の記録番号
				const auto AddGap = [&Input, &Children, &GapTails, &Top, Id](const size_t Idx) -> void {
					// 独立した単位の間の保護本文の追加
					const ProtectedGap &Item = Input.ProtectedGaps[Idx];
					Children.push_back({TSNode{}, Id, 0, Item.Range, Top.Node});
					Children.back().TrailSymbol = Item.TrailSymbol;
					Children.back().GapTail = GapTails[Idx];
					Children.back().Symbol = Item.Symbol;
					Children.back().IsProtectedGap = true;
					// 終了
					return;
				};
				for(size_t Idx = 0; Idx < Input.ProtectionSequence.size(); ++Idx) {
					const ParsedChild &Child = SrcTree.GetNodeAt(Input.ProtectionSequence[Idx]);
					const bool IsIndependent = Unit < Input.IndependentUnits.size() && Child.Node.id == Input.IndependentUnits[Unit].id;
					if(IsIndependent) {
						for(; Gap < Input.ProtectedGaps.size() && Input.ProtectedGaps[Gap].Range.second <= Child.GetStart(); ++Gap) AddGap(Gap);
						++Unit;
					} else if(!Input.IsProtectionShell[Idx]) {
						// 子を別に並べた包みは其の子で判定し，部分木を重ねて辿らない
						while(TailGap < Input.ProtectedGaps.size() && Input.ProtectedGaps[TailGap].Range.second <= Child.GetStart()) ++TailGap;
						if(TailGap < Input.ProtectedGaps.size() && Child.End >= GapTailEnds[TailGap]) {
							GapTailEnds[TailGap] = Child.End;
							GapTails[TailGap] = Child.Relation;
						}
					}
					// 開いたラッパーの子は最上位へ並べ，元の親のフィールドを引き継がない
					const bool IsRootChild = !SrcTree.Syntax.Relations->Parents.Records[Child.Relation].Parent;
					Children.push_back({Child.Node, Id, IsRootChild ? Child.Fields : 0, {}, Top.Node});
					Children.back().Relation = Child.Relation;
					// 語で閉じる文法は区切の字を投影しない為，字を持たない空の文も投影せず，保護本文との間隙を空の文の後迄の１つの境界とする（整形仕様 5.4）
					Children.back().IsUnprojected = !IsIndependent || TreeReading.HasKeywordClosedBlocks && SrcTree.Is(Child.Node, Role::EmptyStmt);
					Children.back().IsUnprojectedShell = Input.IsProtectionShell[Idx];
					Children.back().IsInVerbatim = Top.IsInVerbatim || !IsIndependent;
				}
				for(; Gap < Input.ProtectedGaps.size(); ++Gap) AddGap(Gap);
				// 投影しない子と開いた包みのコメントは，其の開始以後で最初に終わる保護本文（無ければ最後の物）へ移す
				if(!Input.ProtectedGaps.empty()) {
					std::unordered_set<const void *> Hosts; // 登録済のノード（独立した単位は通常の投影がコメントを移す為に予め含める）
					for(const TSNode Unit : Input.IndependentUnits) Hosts.insert(Unit.id);
					std::vector<TSNode> Pending; // 部分木の未登録のノードの作業列
					const auto AddHost = [&](const TSNode Host, const bool IsSubtree) -> void {
						// 部分木の各ノードを１度だけ，其の開始位置を含む保護本文へ登録する
						Pending.assign(1, Host);
						while(!Pending.empty()) {
							const TSNode Node = Pending.back();
							Pending.pop_back();
							if(!Hosts.insert(Node.id).second) continue;
							const uint32_t Pos = ts_node_start_byte(Node);
							std::vector<ProtectedGap>::const_iterator Owner = std::upper_bound(
								Input.ProtectedGaps.begin(),
								Input.ProtectedGaps.end(),
								Pos,
								[](const uint32_t Value, const ProtectedGap &Item) -> bool {
									// 範囲の終わりとの比較の返戻
									return Value < Item.Range.second;
								}
							);
							if(Owner == Input.ProtectedGaps.end()) --Owner;
							GapCommentHosts[Owner->Range.first].push_back(Node);
							if(IsSubtree) {
								// 子を１本のカーソルで原文順に積み，原文順に取り出せる様に逆順に並べる（添字で子を引くと引く毎に先頭から辿り直す）
								const size_t First = Pending.size();
								ForEachChild(
									Node,
									[&Pending](const TSNode Child) -> void {
										// 子の追加
										Pending.push_back(Child);
										// 終了
										return;
									}
								);
								std::reverse(Pending.begin() + static_cast<std::ptrdiff_t>(First), Pending.end());
							}
						}
						// 終了
						return;
					};
					for(size_t Idx = 0, Unit = 0; Idx < Input.ProtectionSequence.size(); ++Idx) {
						const uint32_t Relation = Input.ProtectionSequence[Idx];
						const TSNode Node = SrcTree.GetNodeAt(Relation).Node;
						const bool IsIndependent = Unit < Input.IndependentUnits.size() && Node.id == Input.IndependentUnits[Unit].id;
						Unit += IsIndependent;
						if(!IsIndependent) AddHost(Node, !Input.IsProtectionShell[Idx]);
						for(
							uint32_t Up = SrcTree.Syntax.Relations->Parents.Records[Relation].Parent;
							Up && !Hosts.contains(SrcTree.GetNodeAt(Up).Node.id);
							Up = SrcTree.Syntax.Relations->Parents.Records[Up].Parent
						) AddHost(SrcTree.GetNodeAt(Up).Node, false);
					}
				}
				Stack.insert(Stack.end(), std::make_move_iterator(Children.rbegin()), std::make_move_iterator(Children.rend()));
				continue;
			}
			// 前処理の誤読した見出だけを保護し，確定済の後続の文を通常の投影へ渡す
			if(
				ProtectedErrors.contains(Top.Node.id) && ProtectedErrors.at(Top.Node.id).second < TopRecord.End &&
				std::string_view(SrcTree).substr(ProtectedErrors.at(Top.Node.id).second, TopRecord.End - ProtectedErrors.at(Top.Node.id).second)
				.find_first_not_of(" \t\r\n") != std::string_view::npos
			) {
				const uint32_t End = ProtectedErrors.at(Top.Node.id).second;
				SyntaxNode Branch(&Syntax.Nodes.get_allocator().Storage->Ranges);
				Branch.Kind = {&Profile.GetKindOf(Top.Symbol)};
				Branch.Parent = Top.Parent;
				Branch.Fields = Top.Fields;
				Branch.Facts.Add(ConstraintKind::ContainsError);
				Branch.Facts.BlankKey = Profile.GetBlankKeyOf(Top.Symbol);
				const NodeId Id = Syntax.AddNode(std::move(Branch));
				RecordOrigin({static_cast<uint32_t>(RecordedIdx), TopRecord.GetStart(), TopRecord.End}, Top.Symbol);
				IsSeparatedBefore.push_back(false);
				if(Top.Parent == NoNode) Syntax.Root = Id;
				else {
					Syntax.Nodes[Id].Idx = static_cast<uint32_t>(Syntax.Nodes[Top.Parent].Children.size());
					Syntax.Nodes[Top.Parent].Children.push_back(Id);
				}
				MoveAttached(Top.Node, Id, NoNode, NoNode, false);
				Children.clear();
				Children.push_back({TSNode{}, Id, 0, {TopRecord.GetStart(), End}, Top.Node});
				Children.back().IsProtectedGap = true;
				uint32_t CoveredEnd = End; // 見出又は前の保護ノードが本文に含む兄弟の終わり
				for(const ParsedChild &Child : SrcTree.GetChildrenAt(Top.Relation)) {
					const bool IsCovered = Child.GetStart() < CoveredEnd;
					Children.push_back({Child.Node, Id, Child.Fields, {}, Top.Node});
					Children.back().Relation = Child.Relation;
					Children.back().IsUnprojected = Children.back().IsCovered = IsCovered;
					Children.back().IsInVerbatim = Top.IsInVerbatim || IsCovered;
					if(
						const std::unordered_map<const void *, std::pair<uint32_t, uint32_t>>::const_iterator Range =
						ProtectedErrors.find(Child.Node.id);
						!IsCovered && Range != ProtectedErrors.end()
					) CoveredEnd = Range->second.second;
				}
				Stack.insert(Stack.end(), std::make_move_iterator(Children.rbegin()), std::make_move_iterator(Children.rend()));
				continue;
			}
			// 外側の構文単位を１つの不透明なエラー本文へ投影する（末尾に取り込んだ空白は保護範囲と同じく後続の境界へ渡す）
			if(IsProtectedError) {
				const std::unordered_map<const void *, std::pair<uint32_t, uint32_t>>::const_iterator Range = ProtectedErrors.find(Top.Node.id);
				// 保護範囲と同じく，始まりの空白と末尾に取り込んだ空白は前後の境界へ渡す
				const uint32_t ProtectedStart = Range == ProtectedErrors.end() ? TopRecord.GetStart() : Range->second.first;
				const uint32_t ProtectedEnd = Range == ProtectedErrors.end() ? TopRecord.End : Range->second.second;
				SyntaxNode Protected(&Syntax.Nodes.get_allocator().Storage->Ranges);
				Protected.Kind = {&Profile.GetProtectedKindOf(Top.Symbol)};
				Protected.Parent = Top.Parent;
				Protected.Fields = Top.Fields;
				// 読取がコメントと認めず単独で保護した不正な規則・宣言（コメントへ置き換えて読んだ物を含む）は，コードとして空行の比較に加える
				const bool IsMisreadCode = SrcTree.IsMisreadCode(TopRecord);
				const LexemeRestoration *const Masked =
				IsMisreadCode ? SrcTree.GetRestorationAt(TopRecord.GetStart(), TopRecord.End, true) : nullptr;
				// 単独で保護したコメントの構造種別は，保護の範囲と同じく本文の中で始まる最初のコメントでない兄弟から決める（保護したコメントは親の内側に在る）
				const TSSymbol BlankSymbol = !IsMisreadCode && SrcTree.Is(Top.Node, Role::Comment) ?
				SrcTree.GetProtectedLeadSymbol(Top.Node, ProtectedEnd, true) :
				Top.Symbol;
				// 本体の外の地の文はコードのテキストを持たず，宣言の間の空行の比較に加えない
				const bool HasCode =
				!SrcTree.Is(Top.Node, Role::OuterText) && HasCodeText(SrcTree, ProtectedStart, ProtectedEnd, Input.UnclosedTail);
				Protected.Facts.BlankKey = IsMisreadCode || HasCode ? Profile.GetBlankKeyOf(BlankSymbol) : 0;
				Protected.Lexeme = Input.GetProtectedText(SrcTree, ProtectedStart, ProtectedEnd);
				// 単独で保護したコメントと，終わりを誤読した構文は，完全な文又は宣言と確定せず，隣接する境界も保つ（整形仕様 5.4）
				Protected.Facts.IsCompleteErrorUnit =
				(IsMisreadCode && !(Masked && Masked->HasMisreadEnd) || !SrcTree.Is(Top.Node, Role::Comment)) &&
				HasCompleteErrorUnit(SrcTree, Top.Symbol, Top.ParentNode) && !IsUnsettledUnit(Top.Relation) && !IsJoinedToken(Top.Relation);
				Protected.Facts.Add(ConstraintKind::Verbatim);
				Protected.Facts.Add(ConstraintKind::ContainsError);
				// 要素・開始タグ・条件付前処理の役割を残す物は，其の役割の規則で前後の境界を決める
				if(
					HeaderParts.contains(Top.Node.id) &&
					&Profile.GetProtectedKindOf(Top.Symbol) == &Profile.GetKindOf(std::numeric_limits<TSSymbol>::max())
				) Protected.Facts.EditExtra().IsHeaderPart = true;
				if(ProtectedStart < ProtectedEnd && DoesEndInLiteral(SrcTree, Input, ProtectedEnd)) {
					Protected.Facts.EditExtra().DoesEndInLiteral = true;
				}
				if(ProtectedStart < ProtectedEnd && DoesStartWithHeaderEnd(SrcTree, ProtectedStart)) {
					Protected.Facts.EditExtra().DoesStartWithHeaderEnd = true;
				}
				// 終了タグから始まる領域は前の文と同じタグの続きで，独立した構文単位としない（整形仕様 7.2.2）
				if(ProtectedStart < ProtectedEnd && DoesStartWithCodeCloser(SrcTree, ProtectedStart)) {
					Protected.Facts.IsCompleteErrorUnit = false;
					Protected.Facts.EditExtra().DoesStartWithCodeCloser = true;
				}
				const NodeId Id = Syntax.AddNode(std::move(Protected));
				RecordOrigin({static_cast<uint32_t>(RecordedIdx), ProtectedStart, ProtectedEnd});
				IsSeparatedBefore.push_back(false);
				if(Top.Parent == NoNode) Syntax.Root = Id;
				else {
					Syntax.Nodes[Id].Idx = static_cast<uint32_t>(Syntax.Nodes[Top.Parent].Children.size());
					Syntax.Nodes[Top.Parent].Children.push_back(Id);
				}
				RecordDescendants(TopRecord);
				RecordKept(TopRecord.GetStart(), ProtectedEnd, Id);
				MoveAttached(Top.Node, Id, NoNode, NoNode, true);
				continue;
			}
			// 読違の修復は，空白の補正より前に型の役割へ揃える
			if(
				const std::span<const ::ParsedTree::TemplatePart> Parts = CanReadTemplateDecl ?
				std::span<const ::ParsedTree::TemplatePart>(SrcTree.GetTemplateDecl(Top.Node)) :
				std::span<const ::ParsedTree::TemplatePart>();
				!Parts.empty()
			) {
				TemplateDecls.emplace_back(SrcTree.GetStart(Top.Node), SrcTree.GetEnd(Top.Node));
				RecordDescendants(TopRecord);
				const NodeId First = static_cast<NodeId>(Syntax.GetNodeCount());
				const bool HasComments = Separated.HasAttachedCommentInRange(Parts.front().Start, Parts.front().End + 1);
				std::unordered_map<uint64_t, NodeId> Anchors;
				std::vector<std::pair<uint32_t, NodeId>> CommentTokens;
				for(NodeId Idx = 0; Idx < Parts.size(); ++Idx) {
					const ::ParsedTree::TemplatePart &Part = Parts[Idx];
					SyntaxNode Projected(&Syntax.Nodes.get_allocator().Storage->Ranges);
					Projected.Kind = {&Profile.GetKindOf(Part.Symbol)};
					Projected.Parent = Idx ? First + Part.Parent : Top.Parent;
					Projected.Fields = Idx ? Part.Fields : Top.Fields;
					if(Part.IsLeaf) {
						Projected.Lexeme = ParseAdapter::DecodeLexeme(SrcTree, std::string(SrcTree, Part.Start, Part.End - Part.Start), Part.Start);
					}
					Projected.Facts.SetForms(Profile.GetFormsOf(Part.Symbol));
					Projected.Facts.BlankKey = Profile.GetBlankKeyOf(Part.Symbol);
					if(Projected.Kind.Def->Roles.test(static_cast<size_t>(Role::SpacelessTypeName))) {
						Projected.Facts.Add(ConstraintKind::NoOptionalBreak);
					}
					const NodeId Id = Syntax.AddNode(std::move(Projected)), Parent = Syntax.Nodes[Id].Parent;
					Syntax.Nodes[Id].Idx = static_cast<uint32_t>(Syntax.Nodes[Parent].Children.size());
					Syntax.Nodes[Parent].Children.push_back(Id);
					RecordOrigin({Idx ? NoNode : static_cast<NodeId>(RecordedIdx), Part.Start, Part.End}, Part.Symbol);
					IsSeparatedBefore.push_back(!Idx && IsSeparatorPending);
					if(HasComments) {
						Anchors.try_emplace(uint64_t{Part.Start} << 32 | Part.End, Id);
						if(Part.IsLeaf) CommentTokens.emplace_back(SrcTree.OffsetInInput(Part.Start), Id);
					}
				}
				IsSeparatorPending = false;
				// 外側のアンカーは同じ範囲へ移し，文中のコメントは分割後の実在するトークンとの順を保つ
				if(HasComments) for(size_t Idx = RecordedIdx; Idx < RecordedNodes.size(); ++Idx) {
					const TSNode Original = *RecordedNodes[Idx];
					const uint64_t Key = uint64_t{SrcTree.GetStart(Original)} << 32 | SrcTree.GetEnd(Original);
					const std::unordered_map<uint64_t, NodeId>::const_iterator Found = Anchors.find(Key);
					for(const std::vector<CommentRecord> *const Attached : {&Separated.GetLeading(Original), &Separated.GetTrailing(Original)}) {
						for(CommentRecord Record : *Attached) {
							Record.Anchor = Found == Anchors.end() ? First : Found->second;
							if(
								const std::pair<uint32_t, uint32_t> &Range = Separated.RecordRanges[Record.OriginalOrder];
								Range.first >= SrcTree.OffsetInInput(Parts.front().Start) && Range.second <= SrcTree.OffsetInInput(Parts.front().End)
							) {
								const std::vector<std::pair<uint32_t, NodeId>>::const_iterator Next = std::lower_bound(
									CommentTokens.begin(),
									CommentTokens.end(),
									Range.second,
									[](const std::pair<uint32_t, NodeId> &Token, const uint32_t Pos) -> bool {
										// コメントより前のトークンかの返戻
										return Token.first < Pos;
									}
								);
								if(Record.Placement.Side == CommentPlacement::Before && Next != CommentTokens.end()) Record.Anchor = Next->second;
								else if(Next != CommentTokens.begin()) {
									Record.Anchor = std::prev(Next)->second;
									Record.Placement.Side = CommentPlacement::After;
								}
								Record.Placement.TokensBefore = 0;
							}
							Result.Comments.Add(std::move(Record));
						}
					}
				}
				continue;
			}
			// 両側が解析用の囲みであるラッパーは，名前付の子を元の親とフィールドへ直接投影する
			const std::pair<uint32_t, uint32_t> Span{TopRecord.GetStart(), TopRecord.End - 1};
			if(
				const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Group =
				std::ranges::lower_bound(SrcTree.GetSyntheticGroups(), Span);
				Group != SrcTree.GetSyntheticGroups().end() && *Group == Span && SrcTree.GetChildCount(Top.Node) > 2 &&
				SrcTree.Is(SrcTree.GetChild(Top.Node, 0), Role::OpeningParenToken) &&
				SrcTree.Is(SrcTree.GetChild(Top.Node, SrcTree.GetChildCount(Top.Node) - 1), Role::ClosingParenToken)
			) {
				IsGroupConsumed[static_cast<size_t>(std::distance(SrcTree.GetSyntheticGroups().begin(), Group))] = true;
				Children.clear();
				size_t InnerIdx = std::string::npos;
				for(const ParsedChild &Part : SrcTree.GetChildrenAt(Top.Relation)) {
					const TSNode Child = Part.Node;
					Frame Next{Child, Top.Parent, Top.Fields};
					Next.Relation = Part.Relation;
					Next.Symbol = Part.Symbol;
					Next.IsInVerbatim = IsInVerbatim || IsVerbatimCommentHost(Top.Node, Top.Symbol);
					Next.IsUnprojected = !Part.IsNamed || SrcTree.Is(Child, Role::Comment);
					if(!Next.IsUnprojected) {
						if(InnerIdx != std::string::npos) {
							throw FormatLimitExceeded("a synthetic group has multiple expressions", FailureReason::FormatterDefect);
						}
						InnerIdx = Children.size();
						Next.ParentNode = Top.ParentNode;
						Next.Groups = std::move(Top.Groups);
					}
					Children.push_back(std::move(Next));
				}
				if(InnerIdx == std::string::npos) {
					throw FormatLimitExceeded("a synthetic group has no expression", FailureReason::FormatterDefect);
				}
				Frame &Inner = Children[InnerIdx];
				Inner.Groups.push_back(Top.Node);
				Inner.Groups.push_back(Children.front().Node);
				Inner.Groups.push_back(Children.back().Node);
				// 同じ前進走査の順でのラッパー・開き・コメント・内側の式・閉じの記録
				Stack.insert(Stack.end(), std::make_move_iterator(Children.rbegin()), std::make_move_iterator(Children.rend()));
				continue;
			}
			// パーサーが破損として包んだ区切（末尾カンマに対応しないパーサーの JSON のカンマと，区切を省ける文の並びの文末区切）は，通常の区切のトークンとしてコピーし，包みに紐付いたコメントも其の区切へ移す（整形仕様 5.2）
			const TSNode Wrapper = Top.Node;
			// 包みの役割は親子表の記録の記号（其のノードのパーサーの記号）から引き，ノード毎に記号を読み直さない
			const bool IsWrapped = SrcTree.GetProfile().GetKindOf(TopRecord.Symbol).Roles.test(static_cast<size_t>(Role::Error));
			const bool IsOptionalSeparator = SrcTree.GetRules().CanOmitTrailingSemicolon && IsWrapped &&
			!SyntaxParser::IsBrokenNode(SrcTree, Wrapper, std::span<const TSNode>(&Top.ParentNode, 1)) && Top.Parent != NoNode &&
			Syntax.Is(Top.Parent, Role::StmtHost);
			const TSNode Misread = IsWrapped && Rules.CanTolerateTrailingCommaError ?
			SyntaxParser::JsonTrailingCommaToken(SrcTree, Wrapper) :
			IsOptionalSeparator && TopRecord.GetStart() < TopRecord.End ? ts_node_child(Wrapper, 0) : TSNode{};
			const bool HasSeparator = !ts_node_is_null(Misread) && ts_node_eq(ts_node_parent(Misread), Wrapper);
			const TSNode Node = HasSeparator ? Misread : Wrapper;
			const ParsedChild &NodeRecord = HasSeparator ? *SrcTree.FindRecordedNode(Node) : TopRecord;
			const uint32_t NodeStart = NodeRecord.GetStart();
			TSSymbol NodeSymbol = Top.ReboundSymbol ? Top.ReboundSymbol : NodeRecord.Symbol;
			const size_t Relation = NodeRecord.Relation;
			ParsedChildren = SrcTree.GetChildrenAt(Relation);
			const uint32_t NodeChildCount = static_cast<uint32_t>(ParsedChildren.size());
			// 本体をメンバーの初期値と誤読した宣言の，関数の定義への読替
			const TSNode ReboundBody = GetMisreadFunctionBody(SrcTree, NodeRecord);
			const bool HasReboundBody = !ts_node_is_null(ReboundBody);
			if(HasReboundBody) NodeSymbol = FunctionDefinition;
			const KindDef &NodeKind = Profile.GetKindOf(NodeSymbol);
			const RoleSet &NodeRoles = NodeKind.Roles;
			const ProjectionChecks &Checks = Profile.GetProjectionChecks(NodeSymbol);
			bool HasEmptyDeclBody = Checks.HasEmptyDeclBody || Top.IsEmptyDeclScope;
			if(!HasEmptyDeclBody && Checks.CanReadEmptyDeclBody && !ParsedChildren.empty()) {
				HasEmptyDeclBody = Profile.IsEmptyDeclBodyKeyword(SrcTree.GetView(ParsedChildren.front().Node));
			}
			if(HasSeparator) RecordDescendants(TopRecord);
			// 本体の外の地の文の中の子（閉タグの後をパーサーがコメント等と読んだ物）の読飛し
			if(HasOuterTail && NodeStart >= BodyEnd && ts_node_eq(Top.ParentNode, RootNode)) {
				RecordDescendants(NodeRecord);
				continue;
			}
			// アンカーへ紐付けたコメントはノードにせず，除いた跡でトークンが融合する CSS の境界は後のトークンとの間を空白無で分ける（整形仕様 5.3.3，8.1）
			if(NodeRoles.test(static_cast<size_t>(Role::Comment)) && Separated.IsSeparatedComment(SrcTree, Node)) {
				RecordDescendants(NodeRecord);
				IsSeparatorPending = IsSeparatorPending || Separated.IsJointSeparatedAt(ts_node_start_byte(Node));
				continue;
			}
			// 根の末尾の自動終端は，改行の場合と同じく直前の構文の終端で表し，独立したトークンを作らない
			if(
				ts_node_eq(Top.ParentNode, RootNode) && Profile.IsEofTerminator(Node, static_cast<uint32_t>(std::string_view(SrcTree).size()))
			) {
				RecordDescendants(NodeRecord);
				MoveAttached(Node, Top.Parent, NoNode, LastProjected(Top.Parent, NoNode), false);
				continue;
			}
			// 区切の位置へ置かれた幅０の回復ノードは，実在する区切のトークンと分ける
			if(IsOptionalSeparator && NodeRecord.GetStart() == NodeRecord.End) {
				RecordDescendants(NodeRecord);
				TSNode Following = SrcTree.GetNextSibling(Node);
				while(!ts_node_is_null(Following) && (SrcTree.IsMissing(Following) || SrcTree.Is(Following, Role::Comment))) {
					Following = SrcTree.GetNextSibling(Following);
				}
				if(!ts_node_is_null(Following)) for(
					std::unordered_map<const void *, std::vector<CommentRecord>> *const AttachedByNode :
					{&Separated.LeadingByNode, &Separated.TrailingByNode}
				) {
					std::unordered_map<const void *, std::vector<CommentRecord>>::node_type Attached = AttachedByNode->extract(Node.id);
					if(Attached.empty()) continue;
					std::vector<CommentRecord> Remaining;
					for(CommentRecord &Record : Attached.mapped()) {
						if(Record.Kind != CommentKind::OwnLine) {
							Remaining.push_back(std::move(Record));
							continue;
						}
						Record.Placement.Side = CommentPlacement::Before;
						Record.Placement.TokensBefore = 0;
						Separated.Attach(SrcTree, Following, true, std::move(Record));
					}
					if(!Remaining.empty()) {
						Attached.mapped() = std::move(Remaining);
						AttachedByNode->insert(std::move(Attached));
					}
				}
				MoveAttached(Node, Top.Parent, NoNode, LastProjected(Top.Parent, NoNode), false);
				continue;
			}
			// パーサーが補ったトークンは投影しない
			if(NodeRecord.IsMissing) {
				RecordDescendants(NodeRecord);
				if(HasAttached(Node)) {
					throw FormatLimitExceeded("a comment is attached to an unprojected token", FailureReason::FormatterDefect);
				}
				continue;
			}
			if(
				TreeReading.HasKeywordClosedBlocks && NodeRoles.test(static_cast<size_t>(Role::ThenSection)) &&
				!HasNamedCodeChild(SrcTree, Separated, Node)
			) {
				RecordDescendants(NodeRecord);
				// 空の `then` の本体の所有者は其の親
				MoveAttached(Node, Top.Parent, Top.Parent, LastProjected(Top.Parent, NoNode), true);
				continue;
			}
			if(
				TreeReading.HasKeywordClosedBlocks && !NodeKind.IsNamed && (
					(
						NodeRoles.test(static_cast<size_t>(Role::CondBodyDelimiterToken)) ||
						NodeRoles.test(static_cast<size_t>(Role::IterationBodyDelimiterToken))
					) && (SrcTree.Is(Top.ParentNode, Role::ThenSection) || SrcTree.Is(Top.ParentNode, Role::IterationSection)) ||
					NodeRoles.test(static_cast<size_t>(Role::StmtTerminatorToken)) && !SrcTree.Is(Top.ParentNode, Role::BlockParamList)
				) && !IsTemplateBoundaryToken(SrcTree, NodeStart, NodeRecord.End)
			) {
				RecordDescendants(NodeRecord);
				// 名前付の子を持たない `then`，`do` の本体の語へ紐付いたコメントは，所有者の空の本体の物
				const bool IsEmptyBody =
				!NodeRoles.test(static_cast<size_t>(Role::StmtTerminatorToken)) && !HasNamedCodeChild(SrcTree, Separated, Top.ParentNode);
				MoveAttached(Node, Top.Parent, IsEmptyBody ? Syntax.Nodes[Top.Parent].Parent : NoNode, LastProjected(Top.Parent, NoNode), true);
				continue;
			}
			// 符号が数のトークンへ吸収された形の投影
			const std::string_view NumText = NumericUnary && (
				!NodeChildCount && NodeRoles.test(static_cast<size_t>(Role::NumLiteral)) ||
				NodeRoles.test(static_cast<size_t>(Role::SrcLeaf)) && SrcTree.Is(ts_node_named_child(Node, 0), Role::NumLiteral)
			) ? SrcTree.GetView(Node) : std::string_view();
			const bool IsSignedNum = !NumText.empty() && (NumText.front() == '+' || NumText.front() == '-');
			while(MacroRestorationIdx < LexemeRestorations.size() && LexemeRestorations[MacroRestorationIdx].Start < NodeStart) {
				++MacroRestorationIdx;
			}
			const LexemeRestoration *const MacroRestoration =
			MacroRestorationIdx < LexemeRestorations.size() && LexemeRestorations[MacroRestorationIdx].Start == NodeStart &&
			LexemeRestorations[MacroRestorationIdx].End == NodeRecord.End ? &LexemeRestorations[MacroRestorationIdx] : nullptr;
			const bool IsMacroAttribute = MacroRestoration && MacroRestoration->IsMacroAttribute;
			const bool HasChildren = !IsMacroAttribute && (IsSignedNum || NodeChildCount);
			bool HasMacroBody = false;
			if(NodeRoles.test(static_cast<size_t>(Role::MacroDef))) for(const ParsedChild &Child : ParsedChildren) {
				HasMacroBody |= Profile.GetKindOf(Child.Symbol).Roles.test(static_cast<size_t>(Role::MacroBody));
			}
			const TSSymbol LiteralSymbol = IsOptionalSeparator ? Profile.GetTokenSymbol(SrcTree.GetView(Node)) : NodeSymbol;
			const KindDef &LiteralKind = IsOptionalSeparator ? Profile.GetKindOf(LiteralSymbol) : NodeKind;
			TokenSpacingMode TokenSpacing = Top.Parent == NoNode ? TokenSpacingMode::None : Syntax.Nodes[Top.Parent].Facts.TokenSpacing;
			// 文字列化する呼出の実引数列の内側と，連結される実引数はトークン列とする（構文の規則で整える本体の在る呼出では，文字列化される実引数だけ）
			EnterArgument(NodeStart);
			if(!Arguments.empty()) {
				const ArgScope &Scope = Arguments.back();
				if(
					!Scope.Call->HasBodies && Scope.Call->Uses & static_cast<uint8_t>(::ParsedTree::MacroUse::Stringized) ||
					IsObservedArgument(*Scope.Call, Scope.Argument, ::ParsedTree::MacroUse::Stringized) ||
					IsObservedArgument(*Scope.Call, Scope.Argument, ::ParsedTree::MacroUse::Pasted)
				) TokenSpacing = TokenSpacingMode::Tokens;
			}
			if(NodeRoles.test(static_cast<size_t>(Role::PreservedTokenSeq))) TokenSpacing = TokenSpacingMode::Punctuation;
			else if(NodeRoles.test(static_cast<size_t>(Role::OpaqueTokenSeq))) TokenSpacing = TokenSpacingMode::Whitespace;
			else if(
				TreeReading.HasPreprocMacros &&
				(NodeRoles.test(static_cast<size_t>(Role::DelimitedList)) || NodeRoles.test(static_cast<size_t>(Role::ParamContainer)))
			) {
				// 文字列化する呼出の実引数列はトークン列とする
				if(
					const ::ParsedTree::MacroCall *const Call = GetMacroCall(NodeStart, Node);
					Call && !Call->HasBodies && Call->Uses & static_cast<uint8_t>(::ParsedTree::MacroUse::Stringized)
				) TokenSpacing = TokenSpacingMode::Tokens;
				else for(const ParsedChild &Child : ParsedChildren) {
					if(Profile.GetKindOf(Child.Symbol).Roles.test(static_cast<size_t>(Role::CompoundBody))) {
						TokenSpacing = TokenSpacingMode::Tokens;
						break;
					}
				}
			}
			const bool HasOpaque = HasOpaqueComment(SrcTree, Separated, Node, ParsedChildren);
			// 先頭の行の後がディレクティブの行だけのエラー領域は，行の前の必須改行を配置する為，コメントも領域の葉として子へ降りる（整形仕様 5.4，トークン間空白仕様 3.4）
			const bool IsDirectiveZone =
			HasOpaque && NodeRoles.test(static_cast<size_t>(Role::Error)) && !Separated.GapHosts.contains(Node.id) &&
			HasOnlyDirectiveLines(SrcTree, Input, NodeStart, NodeRecord.End);
			if(!Input.DirectiveLines.empty() && NodeRoles.test(static_cast<size_t>(Role::Error)) && NodeRecord.End > ErrorEnd) {
				ErrorEnd = NodeRecord.End;
				const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After = std::ranges::lower_bound(
					Input.DirectiveLines,
					SrcTree.OffsetInInput(ErrorEnd, true),
					{},
					&std::pair<uint32_t, uint32_t>::first
				);
				const bool HasDirective = After != Input.DirectiveLines.begin() && std::prev(After)->first >= SrcTree.OffsetInInput(NodeStart);
				DirectiveEnd = HasDirective ? std::prev(After)->second : 0;
			}
			// エラー領域の後へ続くディレクティブの行の残りの構文は，論理行を途中で終えない様に，領域と同じく原文のテキストを保つ（整形仕様 5.2，5.4）
			const bool IsDirectiveRest =
			DirectiveEnd && !ParsedChildren.empty() && NodeStart >= ErrorEnd && SrcTree.OffsetInInput(NodeRecord.End, true) <= DirectiveEnd;
			// エラー領域の不透明なコメントを子に持つ他のノードは，トークン列の中でもテキストを保つ（整形仕様 5.4）
			const bool IsOpaqueNode = HasOpaque && !IsDirectiveZone || IsDirectiveRest;
			// トークン列の中でも，文字・数値・文字列・真偽値のリテラルと，其の直後に接尾辞を綴るリテラルは１つのトークンであり，内部の記号の間へ空白を置かない
			const bool IsVerbatimLiteral = IsOpaqueNode || !ParsedChildren.empty() && (
				TokenSpacing == TokenSpacingMode::None || !LiteralKind.IsNamed || IsLiteralToken(LiteralKind) ||
				IsLiteralToken(Profile.GetKindOf(ParsedChildren.front().Symbol))
			) && IsVerbatimNode(SrcTree, Separated, Node, LiteralKind.Roles, ParsedChildren, Input.HasFilePreamble);
			// 複数の語を１つのトークンとして読む文法では，コメントを分離した後に文法の綴りを使う
			const bool IsCompoundToken = !LiteralKind.IsNamed && !ParsedChildren.empty() && !IsVerbatimLiteral;
			const bool IsVerbatim = !IsSignedNum && !IsMacroAttribute && (IsVerbatimLiteral || IsCompoundToken);
			// 子の外に接尾辞を持つ数値（Kotlin の `1U`，`0XFFL`）は，文法の数値の定義で読める綴りなら逐語領域でない１つのトークンの葉
			const bool IsNumericToken = IsVerbatim && LiteralKind.Roles.test(static_cast<size_t>(Role::NormalizedNum)) &&
			Profile.ReadNumericLiteral(SrcTree.GetView(Node)) != NumericLiteralKind::Other;
			const bool HasErrorText =
			NodeRoles.test(static_cast<size_t>(Role::Error)) && HasCodeText(SrcTree, NodeStart, NodeRecord.End, Input.UnclosedTail);
			// エラー領域の不透明なコメントを持つノードと，子へ降りないエラーのノードと，ディレクティブの行の残りの構文は，保護範囲と同じく解析用の置換を戻した原文を本文とする（整形仕様 5.2，5.4）
			const bool IsOpaqueVerbatim = IsVerbatim && IsOpaqueNode || (IsVerbatim || !HasChildren) && HasErrorText;
			// 子へ降りずに原文をコピーするノードの中の解析用の括弧は，本文から除いて処理を終える（整形仕様 5.2）
			if(IsVerbatim || IsOpaqueVerbatim) {
				const std::vector<std::pair<uint32_t, uint32_t>> &Groups = SrcTree.GetSyntheticGroups();
				for(
					size_t Idx = static_cast<size_t>(std::ranges::lower_bound(Groups, std::pair{NodeStart, uint32_t{0}}) - Groups.begin());
					Idx < Groups.size() && Groups[Idx].first < NodeRecord.End;
					++Idx
				) if(Groups[Idx].second < NodeRecord.End) IsGroupConsumed[Idx] = true;
			}
			// 観測の範囲を呼出の開括弧から始め，外側の実引数の空白の観測を引き継ぐ
			if(
				const ::ParsedTree::MacroCall *const Call =
				TreeReading.HasPreprocMacros && IsOpeningParen(NodeKind) ? GetMacroCall(NodeStart, Top.ParentNode) : nullptr;
				Call
			) {
				const bool ShouldInheritWhitespace = !Arguments.empty() && (
					Arguments.back().ShouldInheritWhitespace ||
					IsObservedArgument(*Arguments.back().Call, Arguments.back().Argument, ::ParsedTree::MacroUse::Stringized)
				);
				Arguments.push_back({Call, NodeStart, 0, ShouldInheritWhitespace});
			}
			// 前処理は構文を見ない為，不透明なコメントと共に保つテキストの中の区切も実引数を分ける
			if(!Arguments.empty() && IsOpaqueVerbatim) {
				HasDescendantOf(
					Node,
					[&](const TSNode Sub) -> bool {
						// 本文のトークンの読取
						if(!ts_node_child_count(Sub) && IsWhitespaceObserved(SrcTree.GetStart(Sub))) TokenSpacing = TokenSpacingMode::Whitespace;
						// 本文の中で呼出が閉じた事の返戻
						return Arguments.empty();
					}
				);
			} else if(!Arguments.empty() && (!HasChildren || IsSignedNum || IsVerbatim) && IsWhitespaceObserved(NodeStart)) {
				TokenSpacing = TokenSpacingMode::Whitespace;
			}
			SyntaxNode Projected(&Syntax.Nodes.get_allocator().Storage->Ranges);
			Projected.Facts.TokenSpacing = TokenSpacing;
			// 投影前の子の役割から，空・欠損を含むマクロ本体の有無を１度記録する
			if(HasMacroBody) Projected.Facts.Add(ConstraintKind::ValuedMacro);
			// CSS の宣言の値の語は，密着したコメントの有無でパーサーが名前と値の語に読み分ける為，値の語へ揃える（整形仕様 5.2）
			const bool IsGluedValName =
			NodeRoles.test(static_cast<size_t>(Role::PlainValWord)) && Top.Parent != NoNode && Syntax.Is(Top.Parent, Role::TypedDecl);
			// コロンから解析用に変えた開区切を持つ配列だけを，名前と幅の宣言子へ投影する
			bool IsSizedDeclarator = false;
			if(SizedDeclarator && NodeRoles.test(static_cast<size_t>(Role::ArrayDeclarator))) {
				for(const ParsedChild &Child : ParsedChildren) {
					if(
						const LexemeRestoration *const Original = SrcTree.GetRestorationAt(Child.GetStart(), Child.End);
						!Child.IsNamed && Original && Original->Original == ":"
					) IsSizedDeclarator = true;
				}
			}
			// 丸括弧から解析用に変えた開区切を持つ初期化子の並びは，元の直接の初期化の実引数の並びへ投影する
			const LexemeRestoration *const Opening = NodeRoles.test(static_cast<size_t>(Role::InitializerExpr)) && !ParsedChildren.empty() ?
			SrcTree.GetRestorationAt(ParsedChildren.front().GetStart(), ParsedChildren.front().End) :
			nullptr;
			const bool IsDirectInit = Opening && Opening->Original == "(";
			const TSSymbol ProjectedSymbol = IsSizedDeclarator ?
			SizedDeclarator :
			IsDirectInit ? DirectInitArgs : IsSignedNum ? NumericUnary : IsGluedValName ? PlainVal : LiteralSymbol;
			Projected.Kind = {ProjectedSymbol == LiteralSymbol ? &LiteralKind : &Profile.GetKindOf(ProjectedSymbol)};
			Projected.Facts.SetForms(Profile.GetFormsOf(ProjectedSymbol));
			// 指定子を伴うタグだけの宣言も，単独のタグと同じ構造種別で比べる（規約 3.4）
			TSSymbol BlankSymbol = ProjectedSymbol;
			if(
				NodeRoles.test(static_cast<size_t>(Role::PotentialExprDecl)) &&
				ts_node_is_null(SrcTree.GetFieldChild(Node, ChildRole::Declarator))
			) {
				const TSNode Type = SrcTree.GetFieldChild(Node, ChildRole::Type);
				if(SrcTree.Is(Type, Role::MemberTypeRank)) BlankSymbol = SrcTree.GetSymbol(Type);
			}
			Projected.Facts.BlankKey = Profile.GetBlankKeyOf(BlankSymbol);
			// 名前空間の宣言を包む式文も，宣言自身の構造種別で空行を比較する（規約 3.4）
			if(NodeRoles.test(static_cast<size_t>(Role::Namespace)) && Syntax.Is(Top.Parent, Role::ExprStmt)) {
				Syntax.Nodes[Top.Parent].Facts.BlankKey = Projected.Facts.BlankKey;
			}
			// コードのテキストを持たないエラー領域は構文単位でなく，空行比較の値を持たない（整形仕様 4.2，7.3）
			if(NodeRoles.test(static_cast<size_t>(Role::Error)) && !HasErrorText) Projected.Facts.BlankKey = 0;
			if(NodeRoles.test(static_cast<size_t>(Role::ReturnHintContext))) {
				const TSNode Name = SrcTree.GetFieldChild(Node, ChildRole::Name);
				const std::string_view Text = ts_node_is_null(Name) ? std::string_view() : SrcTree.GetView(Name);
				Projected.Kind = {&Profile.GetDeclarationKindOf(Node, Text)};
			}
			// 未展開のマクロの呼出の項目には，関数と宣言の規則を適用しない（整形仕様 5.7）
			const bool IsMacroItem =
			(NodeRoles.test(static_cast<size_t>(Role::FunctionDef)) || !LexemeRestorations.empty()) && SrcTree.IsMacroItem(Node);
			if(IsMacroItem) {
				Projected.Kind = {TreeReading.MacroItemKind};
				Projected.Facts.SetForms({});
				// 実引数の綴りに依り異なる構文と読まれても，同じ構造種別とする（整形仕様 7.3）
				Projected.Facts.BlankKey = Profile.GetBlankKeyOf(Profile.FindSymbolWithRole(Role::ExprStmt));
			}
			Projected.Parent = Top.Parent;
			Projected.Fields = Top.Fields;
			// 解析用の属性の効果を与えず，元のマクロの語と所属だけを投影する
			if(IsMacroAttribute) {
				if(!TreeReading.MacroAttributeKind) {
					throw FormatLimitExceeded("a declaration macro has no definition", FailureReason::FormatterDefect);
				}
				// 文に付く属性は，後続の文と１つの構文を成す前置の役割を保つ
				if(!NodeRoles.test(static_cast<size_t>(Role::AttributeDecl)) || !Syntax.Is(Top.Parent, Role::Transparent)) {
					Projected.Kind = {TreeReading.MacroAttributeKind};
				}
				Projected.Facts.SetForms({});
				Projected.Facts.BlankKey = 0;
			}
			// 本文を１つのテキストとするエラー領域と，其の中でテキストを保つノードが末尾に取り込んだ空白（ディレクティブを終える改行等）は，保護範囲と同じく本文から除き後続の境界へ渡す（修復が字を動かした領域は原文の字と対応しない為に除かない，整形仕様 5.4）
			const uint32_t TextEnd =
			(IsOpaqueVerbatim || (!HasChildren || IsVerbatim) && NodeRoles.test(static_cast<size_t>(Role::Error))) &&
			SrcTree.OffsetBeforeEdits(NodeRecord.End) - SrcTree.OffsetBeforeEdits(NodeStart) == NodeRecord.End - NodeStart ?
			ParseAdapter::GetProtectedEnd(SrcTree, Input, NodeStart, NodeRecord.End) :
			NodeRecord.End;
			// 綴りの末尾のエスケープを終える空白も，綴りに含めず後続の境界へ渡す（整形仕様 2.1）
			const uint32_t NodeEnd =
			NodeStart < TextEnd ? static_cast<uint32_t>(SrcTree.GetRules().SkipEscapeSpace(SrcTree, TextEnd)) : TextEnd;
			if(NodeRoles.test(static_cast<size_t>(Role::Error)) && NodeStart < NodeEnd && DoesEndInLiteral(SrcTree, Input, NodeEnd)) {
				Projected.Facts.EditExtra().DoesEndInLiteral = true;
			}
			// 解析用のマーカーを本来のトークンへデコードしたテキスト（整形仕様 5.2）
			if(IsMacroAttribute) Projected.Lexeme = MacroRestoration->Original;
			else if(IsOpaqueVerbatim) {
				// ディレクティブの行の残りの構文と，間隙にコメントを持つ構文の直後で退避したコメントは，間隙か記録が持つ為，本文に含めない
				const uint32_t InputStart = SrcTree.OffsetInInput(NodeStart);
				Projected.Lexeme = IsDirectiveRest || Separated.GapHosts.contains(Node.id) ?
				Input.GetSrcText().substr(InputStart, SrcTree.OffsetInInput(NodeEnd, true) - InputStart) :
				Input.GetProtectedText(SrcTree, NodeStart, NodeEnd);
			} else if(IsCompoundToken) Projected.Lexeme = Profile.GetSymbolName(ProjectedSymbol);
			else if(!HasChildren || IsVerbatim) {
				Projected.Lexeme = GetVerbatimText(SrcTree, Separated, Gaps.Inserted, Node, NodeEnd);
				// パーサーが直前の行コメントに含めた CR も後送する本文の先頭の LF と１つの改行を成す（整形仕様 5.6）
				if(
					NodeStart && SrcTree[NodeStart - 1] == '\r' && std::string_view(Projected.Lexeme).starts_with('\n') && (
						SrcTree.Is(Node, Role::DeferredLiteralBody) ||
						SrcTree.Is(Top.ParentNode, Role::DeferredLiteralBody) && NodeStart == SrcTree.GetStart(Top.ParentNode)
					)
				) Projected.Lexeme = "\r" + std::string(Projected.Lexeme);
				// 補間のコードの葉に取り込まれた先頭の空白は，区切の綴りの長さに依らず除く（本文と書式は値として保持，整形仕様 5.3，5.6）
				if(
					const size_t First = Projected.Lexeme.find_first_not_of(" \t\r\n");
					!HasChildren && !IsVerbatim && First && First != std::string::npos && Top.Parent != NoNode &&
					Syntax.Is(Top.Parent, Role::StrInterpolation) && !NodeRoles.test(static_cast<size_t>(Role::LiteralContent)) &&
					!NodeRoles.test(static_cast<size_t>(Role::InterpolationFormat))
				) Projected.Lexeme.erase(0, First);
			}
			const LexemeRestoration *const Original = HasChildren && !IsVerbatim ?
			nullptr :
			IsMacroAttribute ? MacroRestoration : SrcTree.GetRestorationAt(NodeStart, NodeRecord.End, true);
			const LexemeRestoration *Restoration = HasChildren || !Original || !Original->HasKindRestoration ? nullptr : Original;
			// 解析用に補った型の限定子と仮引数は，語だけでなく構文毎除く（語を除いた構文が残ると，同じ型の宣言の型が違って見え，コメントの所属が出力に現れない）
			if(
				HasChildren &&
				(NodeRoles.test(static_cast<size_t>(Role::TypeQualifier)) || NodeRoles.test(static_cast<size_t>(Role::ParamDecl)))
			) {
				const LexemeRestoration *const Added = SrcTree.GetRestorationAt(NodeStart, NodeRecord.End, true);
				if(Added && Added->HasKindRestoration && Added->Original.empty()) Restoration = Added;
			}
			if(Original && Original->HasMacroBinding) Projected.Facts.Add(ConstraintKind::MacroBinding);
			// 両方の文法で読みの分かれる範囲と，其の範囲で終わるテキストの儘保つ構文は，何方かの読みだけの文末で終わる為に終端を補わず，行コメントで終わる為に後を改行する（整形仕様 3.1）
			// 一方の読みだけで後の改行が文を終える語も，後の改行を保つ
			const bool IsSplitWord = Original && Original->IsSplitReading && NodeRoles.test(static_cast<size_t>(Role::AwaitVal));
			if(
				IsSplitWord ?
				HasOuterLineBreakAfter(Node) :
				Original && Original->IsSplitReading || HasChildren && IsVerbatim && SrcTree.GetSplitReadingBefore(NodeRecord.End)
			) {
				Projected.Facts.IsErrorBoundaryToken = true;
				Projected.Facts.DoesEndWithLineComment = true;
			}
			// 読みの分かれる範囲，結合又は構造を確定出来ずテキストの儘保つ式と文，及びマクロの呼出の項目は，中の名前の利用を構文から読めない（整形仕様 6.1）
			Projected.Facts.HasUnreadNames = IsMacroItem || Original && Original->IsSplitReading && !IsSplitWord ||
			HasChildren && IsVerbatim && std::ranges::binary_search(SrcTree.ProtectedOperatorChains, std::pair{NodeStart, NodeRecord.End});
			// 解析用に補った閉区切は記録だけを行い，コメントを直前の幅へ渡す（空の地の文の境界は位置を持つ境界として戻し，空の文の終端のコメントは其の文の物とする）
			if(Restoration && Restoration->Original.empty() && !Restoration->IsTemplateBoundary) {
				const NodeId Prev = Syntax.Is(Top.Parent, Role::EmptyStmt) ? NoNode : LastProjected(Top.Parent, NoNode);
				MoveAttached(Top.Node, Top.Parent, NoNode, Prev, false);
				if(Restoration->IsSettledEnd) Syntax.Nodes[Top.Parent].Facts.EditExtra().HasSettledEnd = true;
				if(Restoration->IsSplitStmtEnd) Syntax.Nodes[Top.Parent].Facts.EditExtra().IsUnterminated = true;
				continue;
			}
			// 中の改行を保つタグ（改行の有無が出力本文を変えるタグと，行の終わりを要するコメントを内容の行へ置く為にコードの無いタグ）を開く境界（コメントの有無で配置を変えない，整形仕様 7.2.2，8.1.1，8.6）
			const bool IsTemplate = Original && Original->IsTemplateBoundary;
			const bool HasBrokenCode = IsTemplate ?
			Original->IsTemplateLineFixed && Original->HasBrokenTemplateCode :
			NodeRoles.test(static_cast<size_t>(Role::EmbeddedOpeningBoundary)) && DoesOpenBrokenBlankTag(SrcTree, NodeRecord.End);
			if(HasBrokenCode) Projected.Facts.EditExtra().HasBrokenCode = true;
			// テンプレートの地の文と区切を表す解析用の語は，本来の本文を持つ境界の葉へ戻す（整形仕様 5.2）
			if(IsTemplate) {
				const Core::KindDef *const BoundaryKind = Original->IsTemplateOpenless ?
				TreeReading.OpenlessTemplateBoundaryKind :
				Original->IsTemplateLineFixed && !HasBrokenCode ? TreeReading.FlatTemplateBoundaryKind : TreeReading.TemplateBoundaryKind;
				if(!BoundaryKind) throw FormatLimitExceeded("a template boundary has no definition", FailureReason::FormatterDefect);
				Projected.Kind = {BoundaryKind};
				Projected.Facts.SetForms({});
				Projected.Facts.BlankKey = 0;
				if(Original->IsTemplateLineTail) Projected.Facts.EditExtra().IsLineTailBoundary = true;
				if(Original->IsTemplateSilent) Projected.Facts.EditExtra().IsSilentBoundary = true;
				// コメントタグで分けた地の文は，続く地の文と共に１つの境界の子とし，文の数と配置をコメントタグの有無で変えない（整形仕様 8.6，12.1）
				if(
					const NodeId Run =
					Top.Parent == NoNode || Syntax.GetChildrenOf(Top.Parent).empty() ? NoNode : Syntax.GetChildrenOf(Top.Parent).back();
					Run != NoNode && Syntax.Is(Run, Role::CodeBoundary) && Syntax.GetChildCount(Run) &&
					Syntax.Is(Syntax.GetChild(Run, Syntax.GetChildCount(Run) - 1), Role::CodeBoundary) &&
					!Syntax.Is(Syntax.GetChild(Run, Syntax.GetChildCount(Run) - 1), Role::EmbeddedOpeningBoundary)
				) {
					// 前の地の文の境界へ続ける後の地の文（境界の種類は後の地の文が開くタグに従う）
					Syntax.Nodes[Run].Kind = {BoundaryKind};
					if(HasBrokenCode) Syntax.Nodes[Run].Facts.EditExtra().HasBrokenCode = true;
					Sources[Run].End = NodeEnd;
					Top.Parent = Run;
					Projected.Parent = Run;
					Projected.Fields = 0;
				} else if(Original->IsTemplateOpenless) {
					// コメントタグの前の地の文から始まる境界
					SyntaxNode Joined(&Syntax.Nodes.get_allocator().Storage->Ranges);
					Joined.Kind = {BoundaryKind};
					if(Original->IsTemplateLineTail) Joined.Facts.EditExtra().IsLineTailBoundary = true;
					if(Original->IsTemplateSilent) Joined.Facts.EditExtra().IsSilentBoundary = true;
					Joined.Parent = Projected.Parent;
					Joined.Fields = Projected.Fields;
					const NodeId JoinedId = Syntax.AddNode(std::move(Joined));
					RecordOrigin({NoNode, NodeStart, NodeEnd});
					IsSeparatedBefore.push_back(false);
					if(Top.Parent == NoNode) Syntax.Root = JoinedId;
					else {
						Syntax.Nodes[JoinedId].Idx = static_cast<uint32_t>(Syntax.Nodes[Top.Parent].Children.size());
						Syntax.Nodes[Top.Parent].Children.push_back(JoinedId);
					}
					Top.Parent = JoinedId;
					Projected.Parent = JoinedId;
					Projected.Fields = 0;
				}
			}
			// 識別子として読み直した語は，復元した綴りに依って演算子へ戻さない
			const bool IsTypeName = Restoration && Restoration->IsIdentifier && NodeRoles.test(static_cast<size_t>(Role::PrimitiveType));
			Projected.Facts.IsKeywordName = IsMacroAttribute || Restoration && Restoration->IsIdentifier && !IsTypeName;
			if(Restoration && !Projected.Facts.IsKeywordName) {
				// 型の予約語で読み直した識別子は型名の構造とし，元から型名と読めた宣言と同じ共有指定にする
				const TSSymbol Restored = IsTypeName ? Profile.FindSymbolWithRole(Role::TypeName) : Profile.GetTokenSymbol(Projected.Lexeme);
				const KindDef *const RestoredKind =
				IsTypeName ? &Profile.GetKindOf(Restored) : SrcTree.GetRules().GetTokenDef(Projected.Lexeme);
				if(!RestoredKind) throw FormatLimitExceeded("a restored token has no definition", FailureReason::FormatterDefect);
				Projected.Kind = {RestoredKind};
				if(!Restored) throw FormatLimitExceeded("a restored token has no grammar symbol", FailureReason::FormatterDefect);
				Projected.Facts.SetForms(Profile.GetFormsOf(Restored));
				Projected.Facts.BlankKey = Profile.GetBlankKeyOf(Restored);
			}
			// 本体のフィールド又は文・宣言列の独立したセミコロンを空文へ投影し，見出と宣言の区切を混同しない
			static constexpr uint64_t BodyFields =
			uint64_t{1} << static_cast<uint8_t>(ChildRole::Alternative) | uint64_t{1} << static_cast<uint8_t>(ChildRole::Body) |
			uint64_t{1} << static_cast<uint8_t>(ChildRole::Consequence);
			const std::span<const NodeId> ProjectedSiblings = Syntax.GetChildrenOf(Top.Parent);
			const NodeId Previous = ProjectedSiblings.empty() ? NoNode : ProjectedSiblings.back();
			const bool IsMacroEnd = TreeReading.MacroItemEndKind && Syntax.Is(Previous, Role::MacroCall);
			if(
				Projected.Kind.Def->Roles.test(static_cast<size_t>(Role::StmtTerminatorToken)) && Top.Parent != NoNode &&
				!(Syntax.Is(Previous, Role::TerminatedMember) && !Syntax.HasLastTokenRole(Previous, Role::StmtTerminatorToken)) && (
					// 区切を省ける文は改行でも終わる為，同じ行の終わって居ない文に続く区切だけを，其の文の終端とする
					IsOptionalSeparator && (
						!Syntax.IsNamed(Previous) || Syntax.HasLastTokenRole(Previous, Role::StmtTerminatorToken) ||
						SrcTree.GetCodeText().substr(Sources[Previous].End, NodeStart - Sources[Previous].End).find('\n') != std::string_view::npos
					) || IsMacroEnd || Top.IsEmptyDeclaration || Top.Fields & BodyFields ||
					Profile.GetProjectionChecks(SrcTree.GetSymbol(Top.ParentNode)).HasOptionalTypeTerminator &&
					Syntax.HasLastTokenRole(Previous, Role::ClosingBraceToken) ||
					(Syntax.Is(Top.Parent, Role::EmptyStmtContainer) || Top.IsEmptyStmtBranch) &&
					!(Syntax.Is(Top.Parent, Role::EnumBodyDecls) && Syntax.GetChildrenOf(Top.Parent).empty())
				)
			) Projected.Kind = {&Profile.GetEmptyStmtKind()};
			// セレクターの前置トークンと，宣言の並びの空のメンバーを区別する
			if(Checks.CanReadEmptyMember && Top.IsEmptyDeclScope) Projected.Kind = {&Profile.GetEmptyStmtKind()};
			// コメント以外に終端だけを持つ式文も，独立した空の文へ投影する
			const bool IsEmptyWrapper = NodeRoles.test(static_cast<size_t>(Role::GlobalStmt));
			if(
				(NodeRoles.test(static_cast<size_t>(Role::ExprStmt)) || IsEmptyWrapper) && TreeReading.EmptyStmtDef.Def &&
				!ParsedChildren.empty()
			) {
				const bool IsEmpty = std::ranges::all_of(
					ParsedChildren,
					[&](const ParsedChild &Child) -> bool {
						// 子の役割の取得
						const RoleSet &Roles = Profile.GetKindOf(Child.Symbol).Roles;
						// 式を構成する子が無い事の返戻
						return Roles.test(static_cast<size_t>(IsEmptyWrapper ? Role::EmptyStmt : Role::StmtTerminatorToken)) ||
						Roles.test(static_cast<size_t>(Role::Comment));
					}
				);
				if(IsEmpty) Projected.Kind = {TreeReading.EmptyStmtDef.Def};
			}
			// 展開後に要し得る終端は，単独のトークンでも式文でも，直前のマクロの呼出へ付ける（整形仕様 6.1）
			if(IsMacroEnd && Projected.Kind.Def->Roles.test(static_cast<size_t>(Role::EmptyStmt))) {
				Projected.Kind = {TreeReading.MacroItemEndKind};
			}
			// 本文の ASCII インデントの正規化
			if(Projected.Kind.Def->Roles.test(static_cast<size_t>(Role::CollapsibleText))) {
				if(Projected.Lexeme.find('\n') != std::string::npos) {
					std::string Normalized;
					for(size_t Start = 0; Start <= Projected.Lexeme.size();) {
						const size_t End = Projected.Lexeme.find('\n', Start);
						std::string_view Line = std::string_view(Projected.Lexeme).substr(Start, End - Start);
						if(Start) while(!Line.empty() && (Line.front() == ' ' || Line.front() == '\t')) Line.remove_prefix(1);
						if(End != std::string::npos) while(!Line.empty() && (Line.back() == ' ' || Line.back() == '\t')) Line.remove_suffix(1);
						Normalized += Line;
						if(End == std::string::npos) break;
						Normalized += '\n';
						Start = End + 1;
					}
					Projected.Lexeme = std::move(Normalized);
				}
			}
			// プリプロセッサーディレクティブの語は `#` と名前の間の空白を詰めた綴り（トークン間空白仕様 3.4）
			// 本体は `#` で始まっても語でなく，トークンの間の区切を下の本体の分割が表す
			// `#` の原文の綴りは代替トークンの場合が在る為，語の形は解析用の本文で読む
			if(
				Top.Parent != NoNode && Syntax.Is(Top.Parent, Role::Preproc) && !NodeRoles.test(static_cast<size_t>(Role::MacroBody)) &&
				!Projected.Lexeme.empty()
			) if(const std::string_view Word = SrcTree.GetView(Node); Word.starts_with("# ") || Word.starts_with("#\t")) {
				const size_t Gap = std::string_view(Projected.Lexeme).find_first_of(" \t");
				Projected.Lexeme.erase(Gap, Projected.Lexeme.find_first_not_of(" \t", Gap) - Gap);
			}
			// 改行だけから成るトークン（プリプロセッサーディレクティブを終える改行）は後続の空行を含み得る為，テキストを１つの改行にして空行を配置へ委ねる
			// テンプレートの地の文の改行は出力本文の為に保つ（整形仕様 5.6）
			if(
				!HasChildren && !IsVerbatimLiteral && !NodeRoles.test(static_cast<size_t>(Role::LiteralContent)) &&
				!(Original && Original->IsTemplateBoundary) && !Projected.Lexeme.empty() &&
				Projected.Lexeme.find_first_not_of("\r\n") == std::string::npos
			) Projected.Lexeme = "\n";
			if(IsVerbatim && !IsNumericToken) Projected.Facts.Add(ConstraintKind::Verbatim);
			// 自己終了の JSX も要素の子に開始タグを置き，タグの中の既存の深さの範囲を保つ
			if(
				NodeRoles.test(static_cast<size_t>(Role::ExprTag)) && NodeRoles.test(static_cast<size_t>(Role::MarkupOpen)) &&
				NodeRoles.test(static_cast<size_t>(Role::SelfClosingTag))
			) {
				if(!MarkupElement) throw FormatLimitExceeded("a self-closing tag has no element definition", FailureReason::FormatterDefect);
				SyntaxNode Element(&Syntax.Nodes.get_allocator().Storage->Ranges);
				Element.Kind = {&Profile.GetKindOf(MarkupElement)};
				Element.Parent = Projected.Parent;
				Element.Fields = Projected.Fields;
				Element.Facts.SetForms(Profile.GetFormsOf(MarkupElement));
				Element.Facts.BlankKey = Profile.GetBlankKeyOf(MarkupElement);
				const NodeId ElementId = Syntax.AddNode(std::move(Element));
				RecordOrigin({NoNode, NodeStart, NodeRecord.End}, MarkupElement);
				IsSeparatedBefore.push_back(false);
				if(Top.Parent == NoNode) Syntax.Root = ElementId;
				else {
					Syntax.Nodes[ElementId].Idx = static_cast<uint32_t>(Syntax.Nodes[Top.Parent].Children.size());
					Syntax.Nodes[Top.Parent].Children.push_back(ElementId);
				}
				Top.Parent = ElementId;
				Projected.Parent = ElementId;
				Projected.Fields = 0;
			}
			// 名前付の葉の語も，デコードした綴りに対応する固定の役割を投影時に確定する
			if(!Projected.Lexeme.empty()) Projected.Kind = {&Profile.GetLexemeKindOf(*Projected.Kind.Def, Projected.Lexeme)};
			const NodeId Id = Syntax.AddNode(std::move(Projected));
			uint32_t SrcIdx = static_cast<uint32_t>(RecordedIdx);
			if(!ts_node_eq(Node, Top.Node)) {
				SrcIdx = ExtraNodeBit | static_cast<uint32_t>(ExtraNodes.size());
				ExtraNodes.push_back(Node);
			}
			RecordOrigin({SrcIdx, NodeStart, NodeEnd}, NodeSymbol);
			// 末尾のデータ領域は領域を開くマーカーの行から始まる（パーサーはマーカーをノードに含めない）
			if(NodeRoles.test(static_cast<size_t>(Role::TrailingDataSection))) {
				const uint32_t Start = Sources.back().Start;
				if(const uint32_t LineStart = ParseAdapter::GetTrailingDataStart(SrcTree, Node); LineStart < Start) {
					Syntax.Nodes[Id].Lexeme.insert(0, SrcTree.GetCodeText().substr(LineStart, Start - LineStart));
					Sources.back().Start = LineStart;
				// 行の全体を占めないマーカーの後は処理系のデータでなく，マーカー迄を前の保護本文が持つ為，準備の括弧を除いた原文の残りだけを持つ
				} else Syntax.Nodes[Id].Lexeme = Input.GetProtectedText(SrcTree, NodeStart, NodeEnd);
				if(HaltedStart != std::string::npos) {
					// 文法の境界ノードの種別・空行キー・コメントのアンカーを保ち，解析から外したデータだけを共有境界からコピーする
					Syntax.Nodes[Id].Lexeme.append(SrcTree, HaltedStart);
					Sources.back().End = static_cast<uint32_t>(SrcTree.size());
					HasProjectedData = true;
				}
			}
			IsSeparatedBefore.push_back(IsSeparatorPending && (!HasChildren || IsVerbatim));
			if(!HasChildren || IsVerbatim) IsSeparatorPending = false;
			// マクロの本体は，不透明な本文を除き，空白で区切られたトークンの並び（トークンの間は投影する境界が表す，トークン間空白仕様 3.4）
			if(NodeRoles.test(static_cast<size_t>(Role::MacroBody)) && !IsOpaqueVerbatim) {
				// 空にした範囲も共有メモリーが保つ為，子の作成中は本文を参照出来る
				const std::string_view Body = Syntax.Nodes[Id].Lexeme;
				Syntax.Nodes[Id].Lexeme.clear();
				// ヘッダー名を引数に取るディレクティブの引数か
				std::string_view Directive = SrcTree.GetView(SrcTree.GetChild(Top.ParentNode, 0));
				Directive.remove_prefix(std::min(Directive.find_first_not_of("# \t"), Directive.size()));
				const std::vector<std::string_view> &HeaderNameDirectives = TreeReading.HeaderNameDirectives;
				const bool IsHeaderName = std::ranges::find(HeaderNameDirectives, Directive) != HeaderNameDirectives.end();
				for(const std::pair<uint32_t, uint32_t> &Range : ParseAdapter::MacroBodyTokens(Body, IsHeaderName)) {
					const uint32_t From = Range.first, To = Range.second;
					SyntaxNode Token(&Syntax.Nodes.get_allocator().Storage->Ranges);
					Token.Kind = Syntax.Nodes[Id].Kind;
					Token.Parent = Id;
					Token.Lexeme = Body.substr(From, To - From);
					const NodeId TokenIdentifier = Syntax.AddNode(std::move(Token));
					RecordOrigin({NoNode, Sources[Id].Start + From, Sources[Id].Start + To});
					IsSeparatedBefore.push_back(false);
					Syntax.Nodes[TokenIdentifier].Idx = static_cast<uint32_t>(Syntax.Nodes[Id].Children.size());
					Syntax.Nodes[Id].Children.push_back(TokenIdentifier);
					// テキストを持つ子のトークンで，保持コメントの範囲からコードの改行を確定する
					RecordKept(Sources[TokenIdentifier].Start, Sources[TokenIdentifier].End, TokenIdentifier);
				}
			}
			if(Top.Parent == NoNode) Syntax.Root = Id;
			else {
				Syntax.Nodes[Id].Idx = static_cast<uint32_t>(Syntax.Nodes[Top.Parent].Children.size());
				Syntax.Nodes[Top.Parent].Children.push_back(Id);
			}
			// １つのコメントで読んだ空の使用を，元の順の兄弟のトークンへ戻す
			uint32_t PrevEnd = 0;
			if(IsMacroAttribute) for(const auto &[From, To] : MacroRestoration->MacroUses) {
				NodeId Token = Id;
				if(From) {
					SyntaxNode Use(&Syntax.Nodes.get_allocator().Storage->Ranges);
					Use.Kind = Syntax.Nodes[Id].Kind;
					Use.Parent = Top.Parent;
					Use.Idx = static_cast<uint32_t>(Syntax.Nodes[Top.Parent].Children.size());
					Use.Facts.IsKeywordName = true;
					Use.Facts.Add(ConstraintKind::MacroBinding);
					Token = Syntax.AddNode(std::move(Use));
					RecordOrigin({NoNode, NodeStart, NodeEnd}, NodeSymbol);
					IsSeparatedBefore.push_back(PrevEnd < From);
					Syntax.Nodes[Top.Parent].Children.push_back(Token);
				}
				PrevEnd = To;
				Syntax.Nodes[Token].Lexeme = std::string_view(MacroRestoration->Original).substr(From, To - From);
				if(MacroRestoration->Original[To - 1] != ')') continue;
				const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Following = std::ranges::lower_bound(
					Separated.RecordRanges,
					SrcTree.OffsetInInput(NodeStart) + From,
					{},
					&std::pair<uint32_t, uint32_t>::first
				);
				EmptyCalls.emplace_back(Token, static_cast<size_t>(Following - Separated.RecordRanges.begin()));
			}
			// Ruby の `do` の本体へ紐付いたコメントは，名前付の子が無ければ所有者の物とする
			// 此の本体は独立した出力位置を持たず，開始・終端の語は所有者が出力する
			if(
				TreeReading.HasKeywordClosedBlocks && NodeKind.IsNamed && NodeRoles.test(static_cast<size_t>(Role::IterationSection)) &&
				!HasNamedCodeChild(SrcTree, Separated, Node) && Top.Parent != NoNode
			) MoveAttached(Node, Top.Parent, Top.Parent, LastProjected(Top.Parent, Id), false);
			// アンカーのノードを此のノードへコピーしたコメントの記録（マクロの本体の中の物は，直後の本体のトークンへ結び付ける，整形仕様 8.1.1）
			else {
				for(const ParsedChild *const Src : {&TopRecord, HasSeparator ? &NodeRecord : nullptr}) {
					if(!Src) continue;
					for(const std::vector<CommentRecord> *const Attached : {&Separated.GetLeading(*Src), &Separated.GetTrailing(*Src)}) {
						for(CommentRecord Record : *Attached) {
							Record.Anchor = Id;
							if(Record.Kind == CommentKind::Inline && NodeRoles.test(static_cast<size_t>(Role::MacroBody))) {
								const std::span<const NodeId> Tokens = Syntax.GetChildrenOf(Id);
								const uint32_t Start = Separated.RecordRanges[Record.OriginalOrder].first;
								const std::span<const NodeId>::iterator Following = std::ranges::upper_bound(
									Tokens,
									Start,
									std::less<uint32_t>(),
									[&Sources, &SrcTree](const NodeId Token) -> uint32_t {
										// トークンの原文の位置の返戻
										return SrcTree.OffsetInInput(Sources[Token].Start);
									}
								);
								if(Following != Tokens.end()) {
									Record.Anchor = *Following;
									// 括弧の内側で接するコメントの両側の空白は，コメントの区切でコードの空白でない為，括弧と密着させる（トークン間空白仕様 3.4）
									const std::string_view Before = Following == Tokens.begin() ? std::string_view() : Syntax.GetLexemeOf(*std::prev(Following));
									if(
										!Record.Text.empty() && (
											!Before.empty() && SrcTree.GetRules().HasTokenRole(Before.substr(Before.size() - 1), Role::OpeningBracketTail) ||
											SrcTree.GetRules().HasTokenRole(Syntax.GetLexemeOf(Record.Anchor).substr(0, 1), Role::ClosingBracketLead)
										)
									) IsSeparatedBefore[Record.Anchor] = true;
								}
							}
							Result.Comments.Add(std::move(Record));
						}
					}
				}
			}
			for(const TSNode GroupNode : Top.Groups) {
				for(const std::vector<CommentRecord> *const Attached : {&Separated.GetLeading(GroupNode), &Separated.GetTrailing(GroupNode)}) {
					for(CommentRecord Record : *Attached) {
						Record.Anchor = Id;
						Result.Comments.Add(std::move(Record));
					}
				}
			}
			// C 系の数値に含まれる符号と被演算子の直接の投影（元のノードの記録は１度だけ共有）
			if(IsSignedNum) {
				for(const bool IsSign : {true, false}) {
					const uint32_t Start = NodeStart + !IsSign;
					const std::string_view Text = NumText.substr(IsSign ? 0 : 1, IsSign ? 1 : std::string_view::npos);
					const TSSymbol Symbol = IsSign ? Profile.GetTokenSymbol(Text) : NodeSymbol;
					SyntaxNode Part(&Syntax.Nodes.get_allocator().Storage->Ranges);
					Part.Kind = {&Profile.GetKindOf(Symbol)};
					Part.Facts.SetForms(Profile.GetFormsOf(Symbol));
					Part.Facts.BlankKey = Profile.GetBlankKeyOf(Symbol);
					if(!IsSign && IsVerbatimLiteral) Part.Facts.Add(ConstraintKind::Verbatim);
					Part.Parent = Id;
					Part.Fields = Syntax.GetFieldBit(IsSign ? ChildRole::Operator : ChildRole::Other);
					Part.Idx = !IsSign;
					Part.Lexeme = Text;
					const NodeId PartIdentifier = Syntax.AddNode(std::move(Part));
					RecordOrigin({IsSign ? NoNode : SrcIdx, Start, IsSign ? Start + 1 : NodeRecord.End}, NodeSymbol);
					IsSeparatedBefore.push_back(IsSign && IsSeparatorPending);
					Syntax.Nodes[Id].Children.push_back(PartIdentifier);
				}
				IsSeparatorPending = false;
			}
			// 符号と被演算子へ分けた部品の記録とコメントのアンカーの移譲
			if(IsSignedNum) {
				RecordDescendants(NodeRecord);
				const NodeId Anchor = Syntax.Nodes[Id].Children.back();
				for(const ParsedChild &Child : SrcTree.GetChildrenAt(Relation)) MoveAttached(Child.Node, Anchor, NoNode, Anchor, true);
				continue;
			}
			// テキストを持つ葉と逐語領域で，保持コメントの範囲を確定する
			if(IsVerbatim || Syntax.Is(Id, Role::Comment)) RecordKept(NodeStart, NodeRecord.End, Id);
			// 子の無いトークンの終了
			if(!HasChildren) {
				if(IsMacroAttribute) RecordDescendants(NodeRecord);
				continue;
			}
			if(IsVerbatim) {
				// エラー領域の不透明なコメントは，テキストを保つノードの本文として記録する
				IsInVerbatim = IsInVerbatim || IsOpaqueVerbatim;
				RecordDescendants(NodeRecord);
				// テキストを保つ領域の中へ紐付いたコメントは置場を失う
				for(const ParsedChild &Child : ParsedChildren) if(HasAttached(Child.Node)) {
					throw FormatLimitExceeded("a comment is attached inside a verbatim region", FailureReason::FormatterDefect);
				}
				continue;
			}
			// 子を原文順に訪ねる為の逆順の積上（エラーを含まないノードは子の間の隠れたトークンも子にし，エラーを含むノードの読み飛ばしたトークンは保つ境界がコピーする）
			Children.clear();
			const bool HasHiddenText = !HasTreeError || !NodeRecord.HasError;
			uint32_t From = NodeStart;
			// パーサーが読み飛ばしたトークンの追加
			const auto AddHidden = [&](const uint32_t To) -> void {
				// 隠れたトークンを探さないエラーを含むノードの場合の終了
				if(!HasHiddenText) return;
				for(const std::pair<uint32_t, uint32_t> &Range : HiddenTokens(SrcTree, From, To, Gaps)) {
					// 文を終える隠れた `;` は文境界でトークンにせず（文の並びは文を改行で区切，改行で繋がる文にだけ `;` を置く），文法のトークンに無いテキスト（文字列の引用符等）は構文事実の保つ間隙としてコピーする
					if(ClassifyHiddenText(SrcTree, Node, TokenSpacing, Range) != HiddenTextKind::Token) continue;
					Children.push_back({TSNode{}, Id, 0, Range, Node});
				}
				// 終了
				return;
			};
			SrcTree.PrepareChildFields(Node, Relation);
			// 語で閉じる文法は区切の字を投影しない為，エラー領域と連なる空の文を投影せず，其の字をエラー領域に接する間隙に保つ（整形仕様 5.4）
			std::vector<bool> IsErrorRun(TreeReading.HasKeywordClosedBlocks && NodeRecord.HasError ? ParsedChildren.size() : 0);
			if(!IsErrorRun.empty()) {
				// 子の役割の照会
				const auto HasPartRole = [&Profile, &ParsedChildren](const size_t Idx, const Role Wanted) -> bool {
					// 子の固定の役割の返戻
					return Profile.GetKindOf(ParsedChildren[Idx].Symbol).Roles.test(static_cast<size_t>(Wanted));
				};
				// 空の文・文の区切・コメントだけを挟んでエラー領域に接する空の文のマーカー付（前後の２方向の走査）
				for(const bool IsForward : {true, false}) {
					bool IsBesideError = false;
					for(size_t Step = 0; Step < ParsedChildren.size(); ++Step) {
						const size_t Idx = IsForward ? Step : ParsedChildren.size() - 1 - Step;
						if(HasPartRole(Idx, Role::EmptyStmt) && IsBesideError) IsErrorRun[Idx] = true;
						else if(!HasPartRole(Idx, Role::StmtTerminatorToken) && !HasPartRole(Idx, Role::Comment)) {
							IsBesideError = HasPartRole(Idx, Role::Error);
						}
					}
				}
			}
			uint32_t CoveredEnd = 0; // 前の保護ノードが本文に含む後続の兄弟の終わり
			for(const ParsedChild &Part : ParsedChildren) {
				const TSNode Child = Part.Node;
				// 前の保護ノードの本文に含む兄弟の，投影しない記録と分離検査
				if(Part.GetStart() < CoveredEnd) {
					Frame Covered{Child, Id, 0, {}, Node};
					Covered.IsInVerbatim = true;
					Covered.IsUnprojected = true;
					Covered.IsCovered = true;
					Covered.Relation = Part.Relation;
					Covered.Symbol = Part.Symbol;
					Children.push_back(std::move(Covered));
					From = std::max(From, Part.End);
					continue;
				}
				if(
					const std::unordered_map<const void *, std::pair<uint32_t, uint32_t>>::const_iterator Range = ProtectedErrors.find(Child.id);
					Range != ProtectedErrors.end()
				) CoveredEnd = Range->second.second;
				AddHidden(Part.GetStart());
				const RoleSet &PartRoles = Profile.GetKindOf(Part.Symbol).Roles;
				// 字を持たないエラー領域は出力を持たない為，幅が無いか，前に読み飛ばしたトークンが在れば投影せず，前後の間隙を１つの境界とする（整形仕様 5.4）
				const bool IsBlankError = PartRoles.test(static_cast<size_t>(Role::Error)) && !HasAttached(Child) &&
				!HasCodeText(SrcTree, Part.GetStart(), Part.End, Input.UnclosedTail) &&
				(Part.GetStart() == Part.End || !HiddenTokens(SrcTree, From, Part.GetStart(), Gaps).empty());
				// エラー領域の中の空白だけのトークン（ディレクティブを終える改行）も出力を持たず，後の部品の前の間隙に含める（整形仕様 5.4，7.3）
				const bool IsBlankToken = HasErrorText && !Part.IsNamed && Part.GetStart() < Part.End &&
				!HasCodeText(SrcTree, Part.GetStart(), Part.End, Input.UnclosedTail);
				const size_t PartIdx = static_cast<size_t>(&Part - ParsedChildren.data());
				const bool IsErrorSeparator = !IsErrorRun.empty() && IsErrorRun[PartIdx];
				if(!IsBlankError && !IsBlankToken && !IsErrorSeparator && !PartRoles.test(static_cast<size_t>(Role::LineContinuation))) {
					Children.push_back({Child, Id, Part.Fields, {}, Node});
					// 見出を終える語・区切で始まる本体の節の直前のエラー領域は，エラー回復がフィールドの外へ出した見出の部品の為，前の部品と同じフィールドへ置く（整形仕様 5.2，5.4）
					if(
						const ParsedChild *const Section = PartIdx && PartIdx + 1 < ParsedChildren.size() ? &ParsedChildren[PartIdx + 1] : nullptr;
						Section && !Part.Fields && PartRoles.test(static_cast<size_t>(Role::Error)) &&
						(SrcTree.Is(Section->Node, Role::ThenSection) || SrcTree.Is(Section->Node, Role::IterationSection))
					) {
						if(
							const std::span<const ParsedChild> Inside = SrcTree.GetChildrenAt(Section->Relation);
							!Inside.empty() && !Inside.front().IsNamed
						) Children.back().Fields = ParsedChildren[PartIdx - 1].Fields;
					}
					// 無名の幅指定も，名前付の宣言子と同じ寸法のフィールドへ揃える
					if(NodeRoles.test(static_cast<size_t>(Role::SizedDeclarator)) && Part.IsNamed) {
						Children.back().Fields = Syntax.GetFieldBit(ChildRole::Length);
					}
					if(HasReboundBody) {
						if(Child.id == ReboundBody.id) {
							Children.back().Fields = Syntax.GetFieldBit(ChildRole::Body);
							Children.back().ReboundSymbol = CompoundBody;
						} else if(SrcTree.Is(Child, Role::StmtTerminatorToken)) {
							// 関数を閉じた後の空宣言は，外側のメンバー列に所属する
							Children.back().Parent = Top.Parent;
							Children.back().ParentNode = Top.ParentNode;
							Children.back().Fields = 0;
							Children.back().IsEmptyDeclaration = true;
						}
					}
					Children.back().IsEmptyDeclScope =
					HasEmptyDeclBody && (NodeRoles.test(static_cast<size_t>(Role::LexicalBlock)) || SrcTree.Is(Child, Role::LexicalBlock));
					// 条件コンパイルの枝は，其の枝を置くコンテナーの並びの一部として空文の場を継ぐ
					Children.back().IsEmptyStmtBranch = NodeRoles.test(static_cast<size_t>(Role::PreprocBranch)) &&
					(Syntax.Is(Top.Parent, Role::EmptyStmtContainer) || Top.IsEmptyStmtBranch);
					Children.back().Symbol = Part.Symbol;
					Children.back().Relation = Part.Relation;
				} else {
					Frame Unprojected{Child, Id, 0, {}, Node};
					Unprojected.IsUnprojected = true;
					Unprojected.Relation = Part.Relation;
					Unprojected.Symbol = Part.Symbol;
					Children.push_back(std::move(Unprojected));
				}
				From = std::max(From, Part.End);
			}
			AddHidden(NodeRecord.End);
			Syntax.Nodes[Id].Children.reserve(Children.size());
			// 分離検査の逐語所属だけを継ぎ，投影の子・フィールドの選択を保つ
			IsInVerbatim = IsInVerbatim || IsDirectiveZone || IsVerbatimCommentHost(Node, NodeSymbol);
			for(Frame &Child : Children) Child.IsInVerbatim = Child.IsInVerbatim || IsInVerbatim;
			Stack.insert(Stack.end(), std::make_move_iterator(Children.rbegin()), std::make_move_iterator(Children.rend()));
		}
		// 解析用括弧の照合と走査領域の解放
		if(std::ranges::find(IsGroupConsumed, false) != IsGroupConsumed.end()) {
			throw FormatLimitExceeded("a synthetic group has no parser wrapper", FailureReason::FormatterDefect);
		}
		std::vector<Frame>().swap(Stack);
		std::vector<Frame>().swap(Children);
		std::vector<bool>().swap(IsGroupConsumed);
		// PHP の本体の外の地の文（先頭の空白と閉タグの後の地の文）の根の逐語の子としての保持（整形仕様 5.6）
		if(BodyStart || HasOuterTail) {
			// 外側の本文の領域の記録
			const auto AddOuterText = [&](const uint32_t Start, const uint32_t End, const bool IsFirst) -> void {
				// 地の文の逐語ノードの追加
				SyntaxNode Outer(&Syntax.Nodes.get_allocator().Storage->Ranges);
				Outer.Kind = {&Profile.GetOuterTextKind()};
				Outer.Parent = Syntax.Root;
				Outer.Lexeme = ParseAdapter::DecodeLexeme(SrcTree, std::string(SrcTree, Start, End - Start), Start);
				Outer.Facts.Add(ConstraintKind::Verbatim);
				const NodeId Id = Syntax.AddNode(std::move(Outer));
				RecordOrigin({NoNode, Start, End});
				IsSeparatedBefore.push_back(false);
				NodeBuffer<NodeId> &Children = Syntax.Nodes[Syntax.Root].Children;
				Children.insert(IsFirst ? Children.begin() : Children.end(), Id);
				for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) Syntax.Nodes[Children[Idx]].Idx = Idx;
				// 終了
				return;
			};
			if(BodyStart) AddOuterText(0, BodyStart, true);
			if(HasOuterTail) AddOuterText(BodyEnd, CodeEnd, false);
		}
		// 文法が境界ノードを持たない実行停止後のデータだけを，根の末尾の逐語領域へコピーする
		if(HaltedStart != std::string::npos && !HasProjectedData) {
			SyntaxNode Data(&Syntax.Nodes.get_allocator().Storage->Ranges);
			// 閉じの無いコメントの開きから後は実行停止後のデータでなく，入力の末尾迄の閉じない本文の保護本文（整形仕様 5.4）
			const bool IsOpenTail = Input.UnclosedTail && *Input.UnclosedTail == CodeEnd;
			Data.Kind = {IsOpenTail ? &Profile.GetKindOf(std::numeric_limits<TSSymbol>::max()) : &Profile.GetTrailingDataKind()};
			Data.Parent = Syntax.Root;
			Data.Lexeme.assign(SrcTree, HaltedStart);
			if(IsOpenTail) {
				const std::string_view Body = std::string_view(SrcTree).substr(HaltedStart);
				Data.Facts.Add(ConstraintKind::ContainsError);
				Data.Facts.BlankKey = Profile.GetBlankKeyOf(std::numeric_limits<TSSymbol>::max());
				Data.Facts.HasCodeNewline = Body.find('\n') != std::string_view::npos;
				Data.Facts.HasMultilineCode = Body.size() > 1 && Body.substr(0, Body.size() - 1).find('\n') != std::string_view::npos;
			}
			Data.Facts.Add(ConstraintKind::Verbatim);
			const NodeId Id = Syntax.AddNode(std::move(Data));
			RecordOrigin({NoNode, CodeEnd, static_cast<uint32_t>(SrcTree.size())});
			IsSeparatedBefore.push_back(false);
			NodeBuffer<NodeId> &RootChildren = Syntax.Nodes[Syntax.Root].Children;
			Syntax.Nodes[Id].Idx = static_cast<uint32_t>(RootChildren.size());
			RootChildren.push_back(Id);
		}
		// 入力の末尾迄の閉じない本文の単位の外のコメントは全て其の単位より前に在り，後続の構文を持たない為に根の後へ紐付いた物は，其の単位を後続の単位とする（コメントのアンカーは後続の単位，整形仕様 8.1）
		if(Input.UnclosedTail && !Syntax.GetChildrenOf(Syntax.Root).empty()) {
			if(
				const NodeId Tail = Syntax.GetChildrenOf(Syntax.Root).back();
				Sources[Tail].Start <= *Input.UnclosedTail && *Input.UnclosedTail < Sources[Tail].End
			) for(CommentRecord &Comment : Result.Comments.EditRecords()) {
				if(Comment.Anchor != Syntax.Root || Comment.Placement.Side != CommentPlacement::After) continue;
				Comment.Anchor = Tail;
				Comment.Placement.Side = CommentPlacement::Before;
			}
		}
		// 長い走査の前の中断の確認
		ParserAllocator::CheckInterruption();
		// 省略可能な節の区切語に依り本体へ取り込まれたヒアドキュメントの見出直後への移動
		if(TreeReading.HasKeywordClosedBlocks) for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			if(!Syntax.Is(Id, Role::KeywordBlock)) continue;
			NodeBuffer<NodeId> &Children = Syntax.Nodes[Id].Children;
			for(size_t Idx = 0; Idx < Children.size(); ++Idx) {
				const NodeId Body = Children[Idx];
				if(!Syntax.Is(Body, Role::StmtSeq)) continue;
				NodeBuffer<NodeId> &Parts = Syntax.Nodes[Body].Children;
				size_t Count = 0;
				while(Count < Parts.size() && Syntax.Is(Parts[Count], Role::HeredocBody)) ++Count;
				if(!Count) continue;
				for(size_t Part = 0; Part < Count; ++Part) Syntax.Nodes[Parts[Part]].Parent = Id;
				Children.insert(Children.begin() + Idx, Parts.begin(), Parts.begin() + Count);
				Parts.erase(Parts.begin(), Parts.begin() + Count);
				Sources[Body].Start = Parts.empty() ? Sources[Body].End : Sources[Parts.front()].Start;
				for(uint32_t Part = 0; Part < Parts.size(); ++Part) Syntax.Nodes[Parts[Part]].Idx = Part;
				for(uint32_t Part = 0; Part < Children.size(); ++Part) Syntax.Nodes[Children[Part]].Idx = Part;
				Idx += Count;
			}
		}
		RebindParenthesizedDecls(SrcTree, Profile, RecordedNodes, ExtraNodes, Sources, Result);
		// 許容対象外の破損を含むノードと，補完トークンを直接持つノードの収集
		std::unordered_set<const void *> BrokenMissingParents, BrokenSubtrees;
		CollectBrokenNodes(SrcTree, Input, RecordedNodes, TemplateDecls, BrokenMissingParents, BrokenSubtrees);
		RecordFacts(
			Profile,
			SrcTree,
			Input,
			Syntax,
			Separated,
			Sources,
			Symbols,
			RecordedNodes,
			ExtraNodes,
			BrokenMissingParents,
			BrokenSubtrees,
			IsSeparatedBefore,
			Gaps
		);
		const std::vector<std::pair<size_t, size_t>> Kept = TreeReading.HasEmbeddedScripts ?
		RecordMarkupFacts(SrcTree, Syntax, Sources, RecordedNodes, ExtraNodes, Input.HasFilePreamble) :
		std::vector<std::pair<size_t, size_t>>();
		RecordOwnedRegions(SrcTree, Sources, RecordedNodes, ExtraNodes, Input.Owned, Kept, Result);
		if(TreeReading.HasEmbeddedScripts) RecordEmbeddedElements(Syntax, Input, Sources, RecordedNodes, ExtraNodes);
		const std::span<const NodeId> RootChildren = Syntax.GetChildrenOf(Syntax.Root);
		const NodeId LastRootChild = RootChildren.empty() ? NoNode : RootChildren.back();
		// 入力の末尾の葉
		NodeId Tail = LastRootChild;
		while(Tail != NoNode && Syntax.GetChildCount(Tail)) Tail = Syntax.GetChildrenOf(Tail).back();
		// 入力の末尾を所有する保護本文は，其の本文で終える（末尾のコメントを本文から分離した入力の末尾は，本文でなくコメントが所有する）
		// 末尾の構文がエラー領域を含むだけで，入力の末尾の葉が領域に接しない物は，通常のコードとして終える（整形仕様 5.4，7.4）
		if(
			!DoesCommentOwnEnd(SrcTree, Separated) && (
				!Input.ProtectedRanges.empty() && Input.ProtectedRanges.back().second == SrcTree.size() ||
				LastRootChild != NoNode && Syntax.GetNode(LastRootChild).Facts.Has(ConstraintKind::ContainsError) &&
				Sources[LastRootChild].End == SrcTree.size() && (
					Sources[Tail].End != SrcTree.size() || Syntax.GetNode(Tail).Facts.IsInErrorZone ||
					Syntax.GetNode(Tail).Facts.IsErrorBoundaryToken || Syntax.GetNode(Tail).Facts.Has(ConstraintKind::ContainsError)
				)
			) && (Input.UnclosedTail || !Input.GetSrcText().empty() && !Input.GetSrcText().ends_with('\n'))
		) {
			SyntaxNode &Root = Syntax.Nodes[Syntax.Root];
			const uint32_t Last = static_cast<uint32_t>(Root.Children.size());
			const PreservedSrc Src = Input.UnclosedTail ? PreservedSrc::LiteralContent : PreservedSrc::ErrorContent;
			std::pmr::vector<SemanticBoundary> &Boundaries = Root.Facts.EditExtra().Boundaries.Edit();
			if(!Boundaries.empty() && Boundaries.back().Before == Last) {
				Boundaries.back().Kind = BoundaryKind::Preserved;
				Boundaries.back().Src = Src;
			} else Boundaries.push_back({Last, BoundaryKind::Preserved, std::string(), Src});
		}
		if(Profile.GetRules().HasDeferredLiteralBodies) RebindDeferredLiteralBodies(Syntax, Sources);
		std::vector<bool>().swap(IsSeparatedBefore);
		// 文法の定義するパーサーの読違の結付の復元（整形仕様 5.3，意味の異なる構文を同じ表現へ投影しない）
		Syntax.ImplicitFunctionNameIdx = Syntax.InternCmpName(std::string(Syntax.GetRules().ImplicitFunctionBinding), true);
		if(Rules.DoesMisbindEmbeddedBranches) RebindEmbeddedBranches(Syntax, Result.Comments);
		RebindBinaryOperators(Syntax, Rules, Sources);
		if(Rules.DoesMisbindPostfixOperand) RebindSwiftPostfix(Syntax);
		// 空の呼出を式の文として読み，使用の役割を残して呼出の構文とコメントを戻す（整形仕様 2.1，8.5）
		// 解析用の綴りを持たない木を使う為，投影の中で再び空の使用を復元する事は無い
		CommentGroupId NextGroup = 0; // 呼出の中のコメントの単位の番号の始まり
		std::vector<size_t> Shifts; // 其の番号以降のコメントの前へ加えた，呼出の中のコメントの数
		std::vector<CommentRecord> Inserted;
		// 記録の持つ単位の番号の取得関数
		const auto GetGroups = [](CommentRecord &Record) -> std::array<CommentGroupId *, 3> {
			// 本文・ドキュメント・対応の単位の返戻
			return {&Record.Format.Group, &Record.Format.InputGroup, &Record.Format.PairingGroup};
		};
		for(const auto &[Use, Before] : EmptyCalls) {
			ParseInput Local;
			Local.Profile = &Profile;
			Local.HasFilePreamble = false;
			const ::ParsedTree &Tree = Local.Src.emplace(Profile, std::string(Syntax.GetLexemeOf(Use)) + ";");
			Local.SrcText = Tree;
			if(Tree.HasError(Tree.GetRoot())) continue;
			ProjectionResult Parsed = Project(Profile, Tree, Local);
			const SyntaxModel &Expr = Parsed.Syntax;
			const NodeId Stmt = Expr.GetFirstContentChild(Expr.GetRoot());
			if(!Expr.Is(Stmt, Role::ExprStmt)) continue;
			const NodeId Call = Expr.GetFirstContentChild(Stmt);
			if(!Expr.Is(Call, Role::CallExpr)) continue;
			// 元の呼出全体を表す葉の下へ，親から子の順に接続する
			Syntax.Nodes[Use].Lexeme.clear();
			std::vector<NodeId> Mapped(Expr.GetNodeCount(), NoNode), Pending{Call};
			while(!Pending.empty()) {
				const NodeId Part = Pending.back();
				Pending.pop_back();
				const SyntaxNode &Src = Expr.GetNode(Part);
				const NodeId Parent = Part == Call ? Use : Mapped[Src.Parent];
				SyntaxNode Copy(&Syntax.Nodes.get_allocator().Storage->Ranges, Src);
				Copy.Parent = Parent;
				Copy.Idx = static_cast<uint32_t>(Syntax.Nodes[Parent].Children.size());
				Copy.Children.clear();
				Copy.OrderFirst = Copy.OrderLast = 0;
				Copy.Facts.NameIdx = 0;
				if(Copy.Facts.GetExtra().Reference) Copy.Facts.EditExtra().Reference.reset();
				Mapped[Part] = Syntax.AddNode(std::move(Copy));
				Syntax.Nodes[Parent].Children.push_back(Mapped[Part]);
				const std::span<const NodeId> Parts = Expr.GetChildrenOf(Part);
				Pending.insert(Pending.end(), Parts.rbegin(), Parts.rend());
			}
			// 呼出だけを読んだ木には定義が無い為，通常のマクロと同じく実引数の端の括弧を保つ（整形仕様 6.4.1）
			const NodeId Args = Expr.GetFieldChild(Call, ChildRole::Args);
			if(Args != NoNode) for(const NodeId Arg : Expr.GetChildrenOf(Args)) for(const bool IsLast : {false, true}) {
				NodeId Edge = Arg;
				while(Expr.GetChildCount(Edge) && !Expr.Is(Edge, Role::ArgSeq)) {
					if(Expr.Is(Edge, Role::MacroGuardedParens)) Syntax.Nodes[Mapped[Edge]].Facts.Add(ConstraintKind::ReadingSensitiveParen);
					const std::span<const NodeId> Parts = Expr.GetChildrenOf(Edge);
					Edge = IsLast ? Parts.back() : Parts.front();
				}
			}
			// 呼出の中のコメントは原文の順の位置へ加え，外の物と別の単位にする（整形仕様 8.2，8.3.3）
			const std::span<CommentRecord> Records = Parsed.Comments.EditRecords();
			if(Records.empty()) continue;
			if(Shifts.empty()) {
				Shifts.resize(Before + 1);
				for(CommentRecord &Record : Result.Comments.EditRecords()) {
					Shifts.resize(std::max(Shifts.size(), Record.OriginalOrder + 1));
					for(const CommentGroupId *const Group : GetGroups(Record)) if(*Group != NoCommentGroup) {
						NextGroup = std::max(NextGroup, *Group + 1);
					}
				}
			}
			CommentGroupId Limit = NextGroup;
			for(CommentRecord &Record : Records) {
				if(Record.Anchor != NoNode) Record.Anchor = Mapped[Record.Anchor];
				if(Record.Anchor == NoNode) Record.Anchor = Use;
				Record.OriginalOrder += Before + Inserted.size();
				for(CommentGroupId *const Group : GetGroups(Record)) if(*Group != NoCommentGroup) {
					*Group += NextGroup;
					Limit = std::max(Limit, *Group + 1);
				}
			}
			NextGroup = Limit;
			Shifts.resize(std::max(Shifts.size(), Before + 1));
			Shifts[Before] += Records.size();
			Inserted.insert(Inserted.end(), std::make_move_iterator(Records.begin()), std::make_move_iterator(Records.end()));
		}
		if(!Inserted.empty()) {
			std::partial_sum(Shifts.begin(), Shifts.end(), Shifts.begin());
			for(CommentRecord &Record : Result.Comments.EditRecords()) Record.OriginalOrder += Shifts[Record.OriginalOrder];
			for(CommentRecord &Record : Inserted) Result.Comments.Add(std::move(Record));
		}
		RecordImportFields(Syntax);
		RecordNames(Syntax, Rules);
		RecordUnreadNames(Profile, Syntax);
		ReferenceProjection(Profile, Syntax).RecordImports();
		RecordMemberRoles(Profile, Syntax, MemberFactMode::Input);
		std::vector<const TSNode *>().swap(RecordedNodes);
		std::deque<TSNode>().swap(ContextNodes);
		std::vector<TSNode>().swap(ExtraNodes);
		// 部分整形で警告する最初の破損の位置と入力の診断
		if(SrcTree.HasOriginalInputError()) Result.Issues = CollectIssues(SrcTree, Syntax, Input, Sources);
		// 後の行の宣言・文の一部とも読めるマクロの使用は，行の境界を確定出来ない保護領域とする（整形仕様 5.4）
		if(Rules.HasPreprocMacros) for(NodeId Id = 0; Id < Sources.size(); ++Id) {
			const SyntaxNode &Node = Syntax.GetNode(Id);
			if(!Syntax.Is(Id, Role::MacroCall) || !Node.Facts.GetExtra().IsUnterminated || Node.Parent == NoNode) continue;
			const SemanticBoundary *const Kept = Syntax.GetNode(Node.Parent).Facts.GetBoundaryBefore(Node.Idx + 1);
			if(!Kept || Kept->Kind != BoundaryKind::Preserved || !Kept->Gap.starts_with('\n')) continue;
			std::optional<ErrorZone> &First = Result.Issues.FirstError;
			if(First && Sources[First->Owner].Start <= Sources[Id].Start) continue;
			First = ErrorZone{Id, 0};
			Result.Issues.Diagnostic = ::ParseIssue::UnrecognizedSyntax;
		}
		// 長い走査の前の中断の確認
		ParserAllocator::CheckInterruption();
		// 同期が使うドキュメント化対象の登録
		Result.RegisterDocSites();
		Result.Comments.Reindex();
		// 静的解析だけが読む事実の記録（整形の工程が読むドキュメント化対象を定めた後に足す）
		if(Input.ShouldLint) RecordLintFacts(Profile, Syntax);
		// 保護領域の本文と其の境界のトークンは，字へ換えた親の文字参照も元の綴りの儘とする（整形仕様 5.4，5.6）
		if(Input.References) {
			for(NodeId Id = 0; Id < Sources.size(); ++Id) {
				SyntaxNode &Leaf = Syntax.Nodes[Id];
				if(
					Leaf.Children.empty() && (
						Leaf.Facts.IsInErrorZone || Leaf.Facts.IsErrorBoundaryToken ||
						Leaf.Facts.Has(ConstraintKind::Verbatim) && Leaf.Facts.Has(ConstraintKind::ContainsError)
					)
				) Leaf.Lexeme = Input.GetOriginalSpelling(SrcTree, Sources[Id].Start, std::string(Leaf.Lexeme));
			}
		}
		// 投影中の構造の計数を終了し，完成した子列だけを後段で共有する
		Syntax.NamedChildCounts.clear();
		// 投影の結果の返戻
		return Result;
	}

	/**
	 * 部分整形で警告する入力の問題の収集関数（整形仕様 4.2，5.4）
	 * 修復前の最初の破損（無ければ受理判定が得た問題の位置）を含む葉，直前に接する葉又は其の後に続く葉と，其のテキストの中の位置を求める
	 * 投影したノード数 N に対し O(N)
	 * @param SrcTree 解析済の入力
	 * @param Syntax 投影した構文
	 * @param Input 適応済の入力
	 * @param Sources ノード毎の原文の出所
	 * @return 最初の破損の位置と入力の診断
	 * @throws std::out_of_range 照会するノードが表の範囲外の場合
	 */
	InputIssues SourceProjector::CollectIssues(
		const ::ParsedTree &SrcTree,
		const SyntaxModel &Syntax,
		const ParseInput &Input,
		const std::vector<Origin> &Sources
	) {
		// 入力の診断と最初の破損の正規化した原文の位置
		InputIssues Issues;
		Issues.Diagnostic = SrcTree.GetParseIssue();
		std::optional<uint32_t> Broken = Input.FirstBroken ? Input.FirstBroken : SrcTree.GetIssueOffset();
		// 整形した結果で終わりが変わる事だけに依る保護は破損でない為，破損が他に在れば其の位置と区分を使う（整形仕様 11.3）
		std::unordered_set<uint32_t> ChangedEnds;
		for(const ::UnreadableSpan &Span : Input.UnreadableSpans) if(Span.IsChangedEnd) ChangedEnds.insert(Span.Start);
		std::optional<uint32_t> Kept;
		if(Broken && ChangedEnds.contains(*Broken)) Kept = std::exchange(Broken, std::nullopt);
		// 保護した範囲（処理系で読みが分かれる継続等）が破損より前に在れば，其の範囲が最初のエラー領域（整形仕様 11.3）
		for(const uint32_t Offset : Input.UnreadableOffsets) {
			std::optional<uint32_t> &First = ChangedEnds.contains(Offset) ? Kept : Broken;
			if(!First || Offset < *First) First = Offset;
		}
		if(!Broken) Broken = Kept;
		// 付加診断は最初のエラー領域の物とし，其の領域が処理系で読みが分かれる継続なら，別の領域の付加診断を借りない（整形仕様 11.3）
		if(Broken) for(const ::UnreadableSpan &Span : Input.UnreadableSpans) {
			if(!Span.IsSplitReading || Span.Start != *Broken || Span.IsChangedEnd && Issues.Diagnostic != ::ParseIssue::None) continue;
			Issues.Diagnostic = ::ParseIssue::SplitReading;
			break;
		}
		// 位置を得れない破損の返戻
		if(!Broken) return Issues;
		// 原文の儘保護した葉かの判定関数
		const auto IsProtected = [&Syntax](const NodeId Id) -> bool {
			const SyntaxFacts &Facts = Syntax.GetNode(Id).Facts;
			// エラー領域・其の境界・エラーを含む逐語の本文に属するかの返戻
			return Facts.IsInErrorZone || Facts.IsErrorBoundaryToken ||
			Facts.Has(ConstraintKind::Verbatim) && Facts.Has(ConstraintKind::ContainsError);
		};
		NodeId Following = NoNode, Protected = NoNode;
		uint32_t FollowingStart = std::numeric_limits<uint32_t>::max(), ProtectedStart = FollowingStart;
		std::optional<ErrorZone> Containing, Preceding;
		for(NodeId Id = 0; Id < Sources.size(); ++Id) {
			if(!Syntax.GetNode(Id).Children.empty() || Syntax.IsRemovedNode(Id)) continue;
			const uint32_t Start = SrcTree.OffsetInInput(Sources[Id].Start), End = SrcTree.OffsetInInput(Sources[Id].End, true);
			if(Start <= *Broken && *Broken < End) Containing = ErrorZone{Id, *Broken - Start};
			if(Start < End && End == *Broken) Preceding = ErrorZone{Id, End - Start};
			if(Start < *Broken) continue;
			if(Start < FollowingStart) {
				Following = Id;
				FollowingStart = Start;
			}
			if(Start < ProtectedStart && !Syntax.GetNode(Id).Facts.IsErrorBoundaryToken && IsProtected(Id)) {
				Protected = Id;
				ProtectedStart = Start;
			}
		}
		// 破損を含む葉，直前に接する葉の終わり，続く葉の始まりの順に選ぶ
		Issues.FirstError = Containing ? Containing : Preceding;
		if(!Issues.FirstError && Following != NoNode) Issues.FirstError = ErrorZone{Following, 0};
		// 選んだ葉を整形した時は，其の後で最初に保護した，境界でない葉をエラー領域の始まりとする（入力全体を覆うエラーは，読めた構文から始まる）
		if(Protected != NoNode && !IsProtected(Issues.FirstError->Owner)) Issues.FirstError = ErrorZone{Protected, 0};
		// 最初の破損の位置の返戻
		return Issues;
	}

	/**
	 * 埋込内容を所有する要素の順の記録関数（整形仕様 5.6，親子の所有関係を構文モデルへ保持し，埋込の通知を所有要素へ対応付ける）
	 * 投影したノード数 N と埋込数 E に対し O(N + E)
	 * @param Syntax 所有要素の順を記録する投影した構文
	 * @param Input 入力側で列挙したドキュメント順の埋込の中身
	 * @param Sources ノードの原文の出所
	 * @param RecordedNodes 投影の記録順のパーサーノード
	 * @param ExtraNodes 記録と異なる投影ノード
	 * @throws std::bad_alloc 対応表のメモリーを確保出来ない場合
	 * @throws std::length_error 対応表の上限を超える場合
	 */
	void SourceProjector::RecordEmbeddedElements(
		SyntaxModel &Syntax,
		const ParseInput &Input,
		const std::vector<Origin> &Sources,
		const ParsedNodes RecordedNodes,
		const std::span<const TSNode> ExtraNodes
	) {
		// 埋込の要素の順のインデックス
		const std::vector<ParseAdapter::EmbeddedContent> &Contents = Input.Embeds;
		std::unordered_map<const void *, uint32_t> Ordinals;
		for(uint32_t Idx = 0; Idx < Contents.size(); ++Idx) Ordinals.emplace(Contents[Idx].Element.id, Idx);
		// 同じ要素を投影した最初のノードだけに順を記録する
		for(NodeId Id = 0; Id < Sources.size(); ++Id) {
			const std::unordered_map<const void *, uint32_t>::iterator Found =
			Ordinals.find(SrcNode(Sources[Id], RecordedNodes, ExtraNodes).id);
			if(Found == Ordinals.end()) continue;
			Syntax.Nodes[Id].Facts.EditExtra().EmbedIdx = Found->second + 1;
			Ordinals.erase(Found);
		}
		// 終了
		return;
	}

	/**
	 * 静的解析だけが読む事実の記録関数（整形仕様 4.2，9.2）
	 * 修飾子の効果に依るメンバーの役割，値の無い状態を示す名前の種別，型変換の分類を，投影した構文へ記録する
	 * ノード数 N，名前の総バイト数 B，参照の解決費用 Q，変換先の型の部分木の総ノード数 T に対し O(N + B + Q + T)
	 * @param Profile 入力で確定した文法
	 * @param Syntax 投影した構文
	 * @throws std::bad_alloc 走査列，束縛又は連結したテキストのメモリーを確保出来ない場合
	 * @throws std::length_error 走査列，名前又は連結したテキストの上限を超える場合
	 * @throws std::out_of_range ノード又は名前の番号が表に無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
	 */
	void SourceProjector::RecordLintFacts(const GrammarProfile &Profile, SyntaxModel &Syntax) {
		// 静的解析だけが使うメンバーの修飾の記録
		RecordMemberRoles(Profile, Syntax, MemberFactMode::Modifiers);
		std::string Joined;
		std::vector<NodeId> Pending;
		// 長い走査の前の中断の確認
		ParserAllocator::CheckInterruption();
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			SyntaxNode &Node = Syntax.Nodes[Id];
			// 識別子のエスケープを解いた比較名で読む欠如値も，入力側で同じ意味へ対応付ける
			if(Node.Facts.NameIdx && Syntax.Is(Id, Role::IdentifierLeafLike)) {
				if(const std::string_view Name = Syntax.GetCmpNameView(Id); Profile.IsSpelling(Name, Word::NullishVal)) {
					Node.Kind.Def = &Profile.GetLexemeKindOf(*Node.Kind.Def, Name);
				}
			}
			// 数値の分類は静的解析の有無に依らず入力の事実として記録済
			if(!Syntax.Is(Id, Role::CastInspection)) continue;
			const NodeId Target = Syntax.GetFieldChild(Id, ChildRole::Type);
			if(Target == NoNode) continue;
			std::string_view Text = Syntax.GetLexemeOf(Target);
			// 複数のトークンから成る型は部分木の葉の綴りを構文順に，語の間を空白で区切って連結する
			if(Text.empty()) {
				Joined.clear();
				Pending.assign(1, Target);
				while(!Pending.empty()) {
					const NodeId Part = Pending.back();
					Pending.pop_back();
					const std::span<const NodeId> Children = Syntax.GetChildrenOf(Part);
					Pending.insert(Pending.end(), Children.rbegin(), Children.rend());
					if(!Children.empty() || Syntax.GetLexemeOf(Part).empty()) continue;
					if(!Joined.empty()) Joined.push_back(' ');
					Joined.append(Syntax.GetLexemeOf(Part));
				}
				Text = Joined;
			}
			if(!Text.empty()) Node.Facts.HasBuiltinCastType = Profile.IsBuiltinCastType(Text);
		}
		// 終了
		return;
	}

	/**
	 * 構文・コメント・入力の問題への投影関数（整形仕様 4.4, 5.3, 8.1）
	 * 原文のコメントをアンカーへ紐付けて分離し，構文を独自のノード表へコピーする
	 * 入力の UTF-8 バイト数 B と各投影工程の総費用 Q に対し O(B + Q)
	 * @param Profile 入力で確定した文法
	 * @param SrcTree 解析済のソース（書き換えない）
	 * @param Input 適応済の入力，修復前のテキスト，子の所有経路及び静的解析の事実を記録するか
	 * @return ノード表・コメント・入力の問題
	 * @throws FormatLimitExceeded 分離の対象のコメントのノードが残る場合，子の所有経路が不完全・重複・欠落する場合，比較用の名前の番号が範囲を超える場合，解析が時間の上限を超える場合，又は書換の生成形式・前提が不正な場合
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::exception 呼出先の領域の整形が失敗し，其の例外が伝わる場合
	 * @throws std::invalid_argument 呼出先へ渡す投影の引数が契約を満たさない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
	 */
	ProjectionResult SourceProjector::Project(const GrammarProfile &Profile, const ::ParsedTree &SrcTree, const ParseInput &Input) {
		// 工程の入口での中断の確認
		ParserAllocator::CheckInterruption();
		// 原文のコメントの分離
		CommentSeparation Separated = SeparateComments(SrcTree, Input);
		// 構文と同じ解析結果から組み立てた投影の返戻
		return ProjectNodes(Profile, SrcTree, Input, Separated);
	}
} // namespace Core
