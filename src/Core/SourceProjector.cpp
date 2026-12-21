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
#include <memory>
#include <memory_resource>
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
#include <variant>
#include <vector>

namespace Core {
	namespace {
		struct MemberTextHash {
			uint64_t Hash = 0; // テキストの連結順を保つハッシュ
			uint64_t Factor = 1; // 後続のテキストを連結する乗数
		}; // 連結可能なメンバー名の候補

		/**
		 * テキストを連結可能なハッシュへ変える関数
		 * テキストのバイト数 B に対し O(B)
		 * @param Text メンバー名又は其の断片
		 * @return 連結順を保つハッシュと乗数
		 */
		MemberTextHash HashMemberText(const std::string_view Text) {
			// 符号無の剰余演算に依る候補の合成
			constexpr uint64_t Base = 1099511628211;
			MemberTextHash Result;
			for(const unsigned char Ch : Text) {
				Result.Hash = Result.Hash * Base + Ch;
				Result.Factor *= Base;
			}
			// 完全照合の候補を選ぶハッシュの返戻
			return Result;
		}

		/**
		 * 隣り合うトークンを空白無で繋ぐとトークンの区切が変わるかの判定関数（トークン間空白仕様 1.2 の第３段階）
		 * 点が前の整数又は後の数字へ吸収される組と，左の綴りと右の先頭の字が文法の演算子のトークンを成す組（最長一致）を融合とする
		 * 整数の後の点は，文法の数値の読方（小数部を省く数値を読むか）に従って融合を決める
		 * 文法が文脈で字毎に読む型引数の閉じの山括弧・省略可能の記号・仮引数を囲む縦線の組は融合としない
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
				) || Syntax.IsTokenRole(Before, Role::QuestionToken) && Syntax.IsTokenRole(After, Role::QuestionLead) ||
				Syntax.IsTokenRole(Before, Role::PipeToken) && Syntax.IsTokenRole(After, Role::PipeToken) &&
				Syntax.Is(Syntax.GetParentOf(Before), Role::PipeParamList)
			) return false;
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
			char Joined[8] {};
			// 演算子の字だけの綴りでない組の返戻
			if(Left.size() >= sizeof(Joined) || !std::ranges::all_of(Left, IsOperatorChar)) return false;
			std::ranges::copy(Left, Joined);
			for(size_t Size = 1; Size <= Right.size() && Left.size() + Size < sizeof(Joined) && IsOperatorChar(Right[Size - 1]); ++Size) {
				Joined[Left.size() + Size - 1] = Right[Size - 1];
				// 演算子のトークンに為る組の返戻
				if(Rules.GetTokenDef(std::string_view(Joined, Left.size() + Size))) return true;
			}
			// 融合しない事の返戻
			return false;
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
					const size_t End = Target.find(Syntax.GetRules().ImportPathSeparator);
					if(Prefix->second.empty() && End != std::string_view::npos) continue;
					const NodeId Alias = Syntax.GetFieldChild(Import, ChildRole::Name);
					if(Syntax.IsWord(Alias, Word::DiscardName)) continue;
					const bool IsWildcard = Syntax.IsWord(Alias, Word::WildcardImportAlias);
					const std::string Head =
					IsWildcard ? std::string(Target.substr(End + 1)) : Alias == NoNode ? std::string(Target.substr(0, End)) : Syntax.GetText(Alias);
					if(const uint32_t Idx = Syntax.FindCmpName(Head); Idx) {
						Names[Idx].push_back(
							{
								.Name = Alias == NoNode ? Src : Alias,
								.Member = End == std::string_view::npos || IsWildcard ? std::string() : std::string(Target.substr(End)),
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
		std::vector<ImportPath> Pending { { Path, {}, NoNode, !HasNamespaceImports } };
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
					Pending.push_back({ Child, Prefix, Root, IsFunction });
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
				if(!Syntax.IsAny(Name, { Role::NameToken, Role::NamespaceName, Role::TypeName })) continue;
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
		// インポートの供給元の収集
		for(NodeId Node = 0; Node < Syntax.GetNodeCount(); ++Node) {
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
						Projected.ProjectedImports[Node][Found].push_back({ .Name = Name, .IsScopeWide = true, .IsUncertain = true });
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
					Syntax.GetText(Alias == NoNode ? Item : Syntax.GetFieldChild(Item, ChildRole::Name));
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
				if(Provider == NoNode) {
					const NodeId Scope = GetScopeOf(Syntax.GetParentOf(Node));
					Site = ScopeName(Scope) == NoNode ? Syntax.GetParentOf(Scope) : Scope;
					Provider = ScopeName(Site);
				}
				if(Provider == NoNode || !Syntax.GetNode(Provider).Facts.NameIdx || GetCalleeSummary(Provider).TextSize > Limit) continue;
				if(Implicit->second == Syntax.GetText(Provider) + "." + Local) {
					Projected.ProjectedImports[Site][Syntax.GetCmpNameIdx(Provider)].push_back(
						{ .Name = Provider, .Member = "." + Local, .IsScopeWide = true, .IsUncertain = true }
					);
				}
			}
		}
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
		std::shared_ptr<ReferenceFacts> Facts = std::make_shared<ReferenceFacts>(
			ReferenceFacts{ std::string(ResolvedName), Profile.ReadWordMeanings(ResolvedName), IsUnknown }
		);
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
	 * 末尾テキストを複写せず断片の組へ繋ぐ関数
	 * 償却 O(1)
	 * @param First 前半の断片（無も可）
	 * @param Second 後半の断片（無も可）
	 * @return 連結したテキストの断片番号
	 * @throws std::bad_alloc 断片の列を確保出来ない場合
	 * @throws std::length_error テキスト又は断片の列の長さが上限を超える場合
	 * @throws std::out_of_range 断片の番号が列の範囲外の場合
	 */
	size_t ReferenceProjection::JoinMemberText(const size_t First, const size_t Second) const {
		// 空の断片を追加せず，既存の断片を使う場合の返戻
		if(First == SIZE_MAX) return Second;
		// 後半が空の場合の前半の返戻
		if(Second == SIZE_MAX) return First;
		const size_t FirstSize = MemberTexts.at(First).Size, SecondSize = MemberTexts.at(Second).Size;
		if(SecondSize > std::numeric_limits<size_t>::max() - FirstSize) throw std::length_error("member text too long");
		MemberTexts.push_back({ {}, First, Second, FirstSize + SecondSize });
		// 文字列を所有しない連結の返戻
		return MemberTexts.size() - 1;
	}

	/**
	 * メンバー代入の末尾名を保守的に収集する関数
	 * 非復帰への代入以外も残し，削除済の名前も残して候補の除外だけに使う
	 * 部分木のノード数 N，トークンの総長 B と分解した代入先数 T に対し期待値 O(N + B + T)
	 * @param Root 収集対象の根
	 * @throws std::bad_alloc 候補名又は走査列を確保出来ない場合
	 * @throws std::length_error テキスト又は走査列の長さが上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	void ReferenceProjection::CollectTerminalMemberNames(const NodeId Root) const {
		// 代入と削除の対象の収集
		std::unordered_set<NodeId> Targets;
		SyntaxModel::HasStoppedTraversal(
			Syntax,
			Root,
			[&](const NodeId Node) -> WalkStep {
				if(Syntax.Is(Node, Role::AssignmentOperation) || Syntax.Is(Node, Role::DeleteStmt)) {
					const NodeId Left = Syntax.Is(Node, Role::DeleteStmt) ? Node : Syntax.GetFieldChild(Node, ChildRole::Left);
					for(const NodeId Root : Syntax.Is(Node, Role::DeleteStmt) ? Syntax.GetChildrenOf(Node) : std::span<const NodeId>(&Left, 1)) {
						for(const NodeId Target : GetAssignedTargets(Root)) Targets.insert(Target);
					}
				}
				// 内側の関数も含む走査の返戻
				return WalkStep::Descend;
			}
		);
		// 重なる対象の末尾テキストを子から共有する走査
		struct MemberFrame {
			NodeId Node; // 訪問中のノード
			size_t NextChild = 0; // 次に読む子の位置
			MemberTextHash Text {}; // 最後のドットより後のテキスト
			size_t Part = SIZE_MAX; // 末尾テキストの共有する断片
			bool HasDot = false; // 部分木にドットを含むか
		};
		const auto Append = [&](const MemberFrame &Child, MemberFrame &Parent) -> void {
			// ドットを含む後続の末尾への置換又は断片の連結
			if(Child.HasDot) {
				Parent.Text = Child.Text;
				Parent.Part = Child.Part;
				Parent.HasDot = true;
			} else {
				Parent.Text.Hash = Parent.Text.Hash * Child.Text.Factor + Child.Text.Hash;
				Parent.Text.Factor *= Child.Text.Factor;
				Parent.Part = JoinMemberText(Parent.Part, Child.Part);
			}
			// 終了
			return;
		};
		std::unordered_map<NodeId, MemberFrame> Completed;
		std::vector<MemberFrame> Pending;
		for(const NodeId Target : Targets) {
			if(Completed.contains(Target)) continue;
			Pending.push_back({ Target });
			while(!Pending.empty()) {
				const NodeId Node = Pending.back().Node;
				if(!Pending.back().NextChild) {
					const std::string_view Text = Syntax.GetLexemeOf(Node);
					const size_t Dot = Text.rfind('.');
					Pending.back().HasDot = Dot != std::string_view::npos;
					const std::string_view Suffix = Dot == std::string_view::npos ? Text : Text.substr(Dot + 1);
					Pending.back().Text = HashMemberText(Suffix);
					if(!Suffix.empty()) {
						MemberTexts.push_back({ std::string(Suffix), SIZE_MAX, SIZE_MAX, Suffix.size() });
						Pending.back().Part = MemberTexts.size() - 1;
					}
				}
				const std::span<const NodeId> Children = Syntax.GetChildrenOf(Node);
				if(Pending.back().NextChild < Children.size()) {
					const NodeId Child = Children[Pending.back().NextChild++];
					if(const std::unordered_map<NodeId, MemberFrame>::const_iterator Known = Completed.find(Child); Known != Completed.end()) {
						Append(Known->second, Pending.back());
					} else Pending.push_back({ Child });
					continue;
				}
				const MemberFrame Done = Pending.back();
				Pending.pop_back();
				Completed.emplace(Node, Done);
				if(Done.HasDot && Targets.contains(Node)) TerminalMemberHashes[Done.Text.Hash].push_back(Done.Part);
				if(!Pending.empty()) Append(Done, Pending.back());
			}
		}
		// 終了
		return;
	}

	/**
	 * 候補の末尾テキストと名前を連結せず完全照合する関数
	 * 名前の長さ L，同じハッシュの候補数 D と照合する断片数 S に対し期待値 O(L + D L + S)
	 * @param Name 照会する完全な末尾名
	 * @return 記録済の末尾テキストと完全一致すれば真
	 * @throws std::bad_alloc 照合する断片の列を確保出来ない場合
	 * @throws std::length_error 照合する断片の列の長さが上限を超える場合
	 * @throws std::out_of_range 断片の番号が列の範囲外の場合
	 */
	bool ReferenceProjection::HasTerminalMemberName(const std::string_view Name) const {
		// ハッシュが異なる候補を読まない照合
		const std::unordered_map<uint64_t, std::vector<size_t>>::const_iterator Found =
		TerminalMemberHashes.find(HashMemberText(Name).Hash);
		// 同じハッシュの候補が無い事の返戻
		if(Found == TerminalMemberHashes.end()) return false;
		for(const size_t Root : Found->second) {
			if(Root == SIZE_MAX) {
				// 空の末尾名との一致の返戻
				if(Name.empty()) return true;
				continue;
			}
			if(MemberTexts.at(Root).Size != Name.size()) continue;
			std::string_view Remaining = Name;
			std::vector<size_t> Pending { Root };
			while(!Pending.empty()) {
				const MemberText &Part = MemberTexts.at(Pending.back());
				Pending.pop_back();
				if(Part.First != SIZE_MAX) {
					Pending.push_back(Part.Second);
					Pending.push_back(Part.First);
					continue;
				}
				if(!Remaining.starts_with(Part.Text)) break;
				Remaining.remove_prefix(Part.Text.size());
			}
			// 衝突で候補を増やさない完全一致の返戻
			if(Pending.empty() && Remaining.empty()) return true;
		}
		// 一致する末尾名が無い事の返戻
		return false;
	}

	/**
	 * 終端し得ない修飾呼出の名前解決の省略判定関数
	 * ローカル名の別名は修飾の末尾を保ち，メンバー代入だけが末尾を置き換え得る
	 * 単純名の呼出はインポートの別名・代入・非復帰の宣言の照会へ渡す
	 * 末尾名長 L，標準候補数 M，候補の収集費用 C と断片照合費用 Q に対し O(C + L log(M + 1) + Q)
	 * @param Function 呼出先の式
	 * @return 標準終端名にもメンバー代入名にも一致しなければ真
	 * @throws std::bad_alloc 名前又は作業列を確保出来ない場合
	 * @throws std::length_error 名前又は作業列の長さが上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	bool ReferenceProjection::CanSkipMemberResolution(const NodeId Function) const {
		// メンバーの解決の適用条件の検査
		// 関数全体のローカル束縛を持つ属性参照でない場合の返戻
		if(!Syntax.GetRules().HasFunctionLocalBindings || !Syntax.Is(Function, Role::Attribute)) return false;
		const uint32_t Count = Syntax.GetNamedChildCount(Function);
		const NodeId Member = Count ? Syntax.GetNamedChild(Function, Count - 1) : NoNode;
		// 計算したメンバー名又は不完全な参照の場合の返戻
		if(Member == NoNode || Syntax.GetChildCount(Member) || !Syntax.Is(Member, Role::Identifier)) return false;
		if(!HasTerminalMemberNames) {
			for(const std::string_view Name : Syntax.GetRules().Words[static_cast<size_t>(Word::TerminatingCall)]) {
				const size_t Dot = Name.rfind('.');
				TerminalMemberNames.emplace(Dot == std::string_view::npos ? Name : Name.substr(Dot + 1));
			}
			CollectTerminalMemberNames(Syntax.GetRoot());
			HasTerminalMemberNames = true;
		} else for(const NodeId Root : ChangedCallNames) CollectTerminalMemberNames(Root);
		ChangedCallNames.clear();
		const std::string_view Name = Syntax.GetLexemeOf(Member);
		// 候補集合に無い末尾名の返戻
		const bool CannotResolveMember = !TerminalMemberNames.contains(Name) && !HasTerminalMemberName(Name);
		Projected.Nodes[Function].Facts.CannotResolveTerminalMember = CannotResolveMember;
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
		if(Summary.TextSize <= Needed) return { Syntax.GetText(Node) + std::string(Suffix), NoNode, {} };
		// 先頭名と同じ仮引数を持つ式も，全文の候補とは区別する読取
		std::string Leading;
		std::vector<std::pair<NodeId, size_t>> Pending { { Node, 0 } };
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
		return { std::move(Leading), Node, std::string(Suffix) };
	}

	/**
	 * 別名の受手を同じ標準対象へ解決してメンバーの再代入を確認する関数
	 * 条件付又は対応を確定出来ない受手の変更も，標準登録への復帰を許さない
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
					// 受手の同一性を確定出来ない変更も，無関係と看做さない
					HasReassignment = IsUnknown || Receiver.empty() || Receiver + Binding.Member == Target;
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
		struct PendingResolution {
			// 解決結果を記録する供給元と取得位置
			CallableNameOwner Owner; // 解決結果を記録する供給元
			NodeId Src; // 解決結果を対応付ける名前のノード
			std::string Suffix; // 供給元の名前に続く修飾
			size_t ReferenceVersion; // 取得位置を確定した時の参照の更新回数
		}; // 未解決の供給値と其の取得位置の変更回数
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
			const CallableIntroduction *const Binding = Fact.Source;
			const CallableNameOwner BindingOwner = Fact.Sources;
			const bool HasCustomDefinition = Fact.HasCustomDefinition;
			// 未初期化のローカル束縛を外側の標準名にしない事の返戻
			if(!Binding && Fact.Decl != NoNode && Fact.IsUncertain) return Unresolved();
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
					Pending.push_back({ BindingOwner, Binding->Name, Suffix, ReferenceVersion });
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
				Pending.push_back({ BindingOwner, Binding->AliasSrc, Suffix, ReferenceVersion });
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
					if(Syntax.Is(Src, Role::GroupingParen) && Syntax.GetNamedChildCount(Src) == 1) {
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
			// 標準関数と同じ関数宣言は，標準登録を隠さない
			NodeId Owner = Syntax.GetParentOf(Binding->Name), Function = NoNode;
			bool HasPtr = false;
			while(Owner != NoNode && !Syntax.Is(Owner, Role::Decl) && !IsFlowBoundary(Owner)) {
				if(Syntax.Is(Owner, Role::FunctionDeclarator)) Function = Owner;
				HasPtr = HasPtr || Syntax.Is(Owner, Role::PtrOrRefDeclarator);
				Owner = Syntax.GetParentOf(Owner);
			}
			if(
				Function != NoNode && !HasPtr && !HasCustomDefinition && Syntax.Is(Owner, Role::Decl) &&
				Profile.IsSpelling(Name, Word::StandardTerminalDecl) && Syntax.IsWord(GetResultTypeOf(Owner), Word::VoidType)
			) {
				const NodeId Params = Syntax.GetFieldChild(Function, ChildRole::Params);
				const size_t Count = Syntax.GetNamedChildCount(Params);
				const NodeId Param = Syntax.GetNamedChild(Params, 0), Type = Syntax.GetFieldChild(Param, ChildRole::Type);
				// 標準と同じ返戻型・仮引数の再宣言の標準名の返戻
				if(
					const NodeId Decl = Syntax.GetFieldChild(Param, ChildRole::Declarator);
					Profile.IsSpelling(Name, Word::StandardTerminalNoArgs) ?
					!Count || Count == 1 && Syntax.IsWord(Type, Word::VoidType) && Decl == NoNode :
					Count == 1 && IsPlainIntType(Type) && (Decl == NoNode || Syntax.Is(Decl, Role::Identifier))
				) {
					// 先行する標準の導入迄に再宣言が循環した場合の未解決の返戻
					if(!Seen.insert(Binding->Name).second) return Finish(std::string());
					Pending.push_back({ BindingOwner, Binding->Name, Suffix, ReferenceVersion });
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
	 * 言語・標準ライブラリーの終端名に束縛される呼出かの判定関数
	 * 未収集の呼出先のノード数 N，限定名の長さ B と導入の照会費用 Q に対し期待値 O(N + B + Q)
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
			const NodeId Declaration = Syntax.GetParentOf(Binding.Decl);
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
		if(Syntax.Is(Node, Role::MethodInvocation) || Syntax.Is(Node, Role::ReceiverCall)) {
			const NodeId Object = Syntax.GetFieldChild(Node, ChildRole::Object);
			Method = Syntax.GetFieldChild(Node, Syntax.Is(Node, Role::ReceiverCall) ? ChildRole::Function : ChildRole::Name);
			// 呼出先の名前を持たない対象の返戻
			if(Method == NoNode) return 0;
			Function = Object == NoNode ? Method : Object;
			if(Object == NoNode) Method = NoNode;
		}
		// 末尾名が終端先へ解決され得ない属性呼出の返戻
		if(!IsMacro && Method == NoNode && CanSkipMemberResolution(Function)) return 0;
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
		const std::string Name = ResolveCallName(Head, CallName, Text.Source, Text.Suffix, HasContract, &IsUnknown);
		Projected.Nodes[Node].Facts.EditExtra().Reference = IsMacro ?
		MakeMacroReference(
			Head,
			Text.Source == NoNode ? std::string(CallName) : Syntax.GetText(Text.Source) + Text.Suffix,
			Name,
			IsUnknown
		) :
		std::make_shared<ReferenceFacts>(ReferenceFacts{ Name, Profile.ReadWordMeanings(Name), IsUnknown });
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
		std::vector<NodeId> Parts { Head };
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
			std::make_shared<ReferenceFacts>(ReferenceFacts{ Name, Profile.ReadWordMeanings(Name) });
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
	IsProduct(false),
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
				// 前置区切とコメントの読飛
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
		if(First->first >= From && std::prev(Last)->second <= To) return { First, Last };
		Gaps.Buffer.assign(First, Last);
		Gaps.Buffer.front().first = std::max(Gaps.Buffer.front().first, From);
		Gaps.Buffer.back().second = std::min(Gaps.Buffer.back().second, To);
		// 作業領域で端だけを切った範囲の返戻
		return Gaps.Buffer;
	}

	/**
	 * 文法が子に出さない語の種別の取得関数（整形仕様 5.2）
	 * 種別名のバイト数 B に対し平均 O(B)
	 * @param SrcTree コメントを分離した解析結果
	 * @param Host 語を子の間に持つノード
	 * @return ノードが子に出さない語の種別（其の様な語を持たないノードは無）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	const KindDef *SourceProjector::GetHiddenLexemeKind(const ::ParsedTree &SrcTree, const TSNode Host) {
		// 文法が子に出さない語の種別の取得
		const std::unordered_map<std::string_view, const KindDef *> &Kinds = SrcTree.GetReading().HiddenLexemeKinds;
		const std::unordered_map<std::string_view, const KindDef *>::const_iterator Found =
		Kinds.find(SrcTree.GetProfile().GetSymbolName(SrcTree.GetSymbol(Host)));
		// 語の種別の返戻
		return Found == Kinds.end() ? nullptr : Found->second;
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
			TSNode First {};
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
			) return true;
		}
		// 型引数を一覧の要素へ分割した形の先行する要素
		const TSNode Earlier = GetSlotNeighbor(SrcTree, Node, false);
		// 一覧へ分割した形でない場合と，先行する二項式が無い場合の返戻
		if(!SrcTree.Is(Earlier, Role::BinaryOperation)) return false;
		std::array<TSNode, 3> Prev;
		// 直前の要素が型引数の開きを持つ二項式である事の返戻
		return IsCodeTripleReadSuccessful(SrcTree, Earlier, Prev) && SrcTree.Is(Prev[1], Role::LessThanToken);
	}

	/**
	 * 片側だけ空白の有る Swift の利用者定義演算子を持つかの判定関数
	 * Swift は演算子の前後の空白の有無で前置・後置・中置を見分け（`a^^` の後に改行が続けば後置），両側に空白を置くと中置に変わる
	 * パーサーは宣言を知らず中置の式と読む為（`a^^↵print(b)` を `a ^^ print(b)`），片側だけ空白の有る利用者定義演算子の式は原文の儘コピーする
	 * 検査する子の数 C と解析結果の取得・判定の総費用 Q に対し O(C + Q)
	 * @param SrcTree 解析結果
	 * @param Children 中置の式の子と記号の共有列
	 * @return 片側だけ空白の有る利用者定義演算子を直接の子に持つ Swift の中置の式なら `true`
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	bool SourceProjector::HasLopsidedOperator(const ::ParsedTree &SrcTree, const std::span<const ParsedChild> Children) {
		// 左右の空白の差の検査
		// 兄弟を欠く両端を除き，共有した子列から左右の隣接を読む
		for(size_t Idx = 1; Idx + 1 < Children.size(); ++Idx) {
			const ParsedChild &Child = Children[Idx];
			if(!SrcTree.GetProfile().GetKindOf(Child.Symbol).Roles.test(static_cast<size_t>(Role::UserDefinedOperator))) continue;
			// 片側だけ空白の有る演算子かの返戻
			if(Children[Idx - 1].End == Child.GetStart() != (Child.End == Children[Idx + 1].GetStart())) return true;
		}
		// 片側だけ空白の有る演算子を持たない事の返戻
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
		// 文法が認めないコメントの形・エラー・列挙の内容・区切だけの空の文は文又は宣言と確定出来ず，隣接する境界も保つ
		if(
			Roles.test(static_cast<size_t>(Role::UnsupportedComment)) || Roles.test(static_cast<size_t>(Role::Error)) ||
			Roles.test(static_cast<size_t>(Role::EnumeratorSeq)) || Roles.test(static_cast<size_t>(Role::EmptyStmt))
		) return false;
		// 単一のルート値の文法では根に余分に続く値を独立させず，値の内側の数値と閉じた引用のトークンだけを外側の境界と分けて保持する
		return !SrcTree.GetReading().HasSingleRootVal ||
		(Roles.test(static_cast<size_t>(Role::NumLiteral)) || Roles.test(static_cast<size_t>(Role::QuotedStr))) &&
		!ts_node_eq(Parent, SrcTree.GetRoot());
	}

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
			return Slot == UINT32_MAX ? nullptr : &Relations.Children[Slot];
		};
		// 型引数の誤読条件の判定
		const auto IsMisparsed = [&](
			const ParsedChild &List,
			const ParsedChild &Template,
			const ParsedChild *const After,
			const ParsedChild *const Outer,
			const bool IsExpr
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
			// 初期化子側の二項式を誤解析とする事の返戻（宣言子側の実体化は正当なテンプレートとして除く）
			return HasRole(FirstNamedChild(List), Role::BinaryOperation) && IsExpr;
		};
		// 式の側の正当な型引数リストで，外すと最初の型引数が二項式に為り比較と読まれる括弧の記録（整形仕様 6.4）
		const auto KeepLeadParen = [&](const ParsedChild &List, const bool IsExpr) -> void {
			// 型引数の先頭の括弧の検査準備
			const ParsedChild *const Lead = FirstNamedChild(List);
			// 式以外の型引数の場合の終了
			if(!IsExpr) return;
			if(
				const std::unordered_map<const void *, uint8_t>::const_iterator Known = Memo.find(List.Node.id);
				(Known == Memo.end() || !Known->second) && HasRole(Lead, Role::GroupingParen) &&
				HasRole(FirstNamedChild(*Lead), Role::BinaryOperation)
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
		// 巡るノード・其の後に続くトークン・親の型・其の中が式の側か
		struct Frame {
			const ParsedChild *Node; // 対象ノードの記録
			const ParsedChild *After; // 直後のノードの記録
			const ParsedChild *Outer; // 対象を包むノードの記録
			bool IsExpr; // 式側の文脈か
		};
		// 深さ３乗を避ける構文木の単一先行順走査
		// 構文木の根ノード
		std::vector<Frame> Frames { { &SrcTree.GetNodeAt(0), nullptr, nullptr, true } };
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
			for(size_t Idx = 0; Idx < Kids.size(); ++Idx) {
				// 走査中の子ノード
				const ParsedChild *const Child = Kids[Idx], *const After = Idx + 1 < Kids.size() ? Kids[Idx + 1] : nullptr;
				const bool IsExpr = IsInitializedDeclarator ?
				ts_node_eq(Child->Node, Val) :
				!HasRole(Top.Node, Role::TypedDecl) && (Top.IsExpr || HasRole(Top.Node, Role::TemplateScanBoundary));
				if(HasRole(Child, Role::MisparsedTemplateHost)) {
					// 実体化のノードと其の型引数リストは同一判定
					if(const ParsedChild *const List = ListOf(*Child)) {
						// ノード別の判定控の確定
						if(IsMisparsed(*List, *Child, After, Top.Node, IsExpr)) Memo[Child->Node.id] = Memo[List->Node.id] = MisreadTemplate;
						else {
							Memo.erase(Child->Node.id);
							Memo.erase(List->Node.id);
						}
						KeepLeadParen(*List, IsExpr);
					}
				} else if(!IsHost && HasRole(Child, Role::AngleBracketList)) {
					if(IsMisparsed(*Child, *Top.Node, Top.After, Top.Outer, IsExpr)) Memo[Child->Node.id] = MisreadTemplate;
					else Memo.erase(Child->Node.id);
					KeepLeadParen(*Child, IsExpr);
				}
				if(!SrcTree.GetChildrenAt(Child->Relation).empty()) Frames.push_back({ Child, After, Top.Node, IsExpr });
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
		Children.push_back({ Ordinal, std::move(Syntax), std::move(Code), std::move(Comments) });
		// 終了
		return;
	}

	/**
	 * 文法が子に出さないテキストの扱いの分類関数（整形仕様 4.2.2, 5.3.1, 5.6）
	 * 未展開のマクロ等のトークン列は文を持たず，其の中の文末と同じ綴りの記号（Rust の繰返の `$($x);*` の区切等）は照合に使うトークンとする
	 * テキストのバイト数 B と文法の記法・語の種別の取得費用 Q に対し O(B + Q)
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
		// トークン列の外の文末の区切の返戻
		if(Spacing == TokenSpacingMode::None && Profile.IsSpelling(Text, Word::StmtEnd)) return HiddenTextKind::StmtEnd;
		// 行継続の記号の返戻
		if(Profile.IsSpelling(Text, Word::LineContinuation)) return HiddenTextKind::LineContinuation;
		// 文法のトークンか文法が子に出さない語と，其の他のテキストの返戻
		return Profile.GetTokenSymbol(Text) || GetHiddenLexemeKind(SrcTree, Host) ? HiddenTextKind::Token : HiddenTextKind::Opaque;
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
	 * @return 比較を型引数と誤読した実体化・型引数リストは `MisreadTemplate`，除くと比較に為る括弧は `KeptLeadParen`，其の他は０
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
		if(!Own || Own->Parent == UINT32_MAX || !SrcTree.Is(SrcTree.GetNodeAt(Own->Parent).Node, Role::TypeArgLookalikeSlot)) return {};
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
	 * C# の宣言式と誤読した乗算かの判定関数
	 * C# パーサーが実引数の乗算を宣言式と誤読したかを判定する
	 * 組の祖先の段数 H と構文木の取得・判定の総費用 Q に対し O(H + Q)
	 * @param SrcTree ソースコード
	 * @param PtrType 宣言式の型に読まれたポインター型
	 * @return 乗算と読む位置なら `true`
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	bool SourceProjector::IsCSharpProduct(const ::ParsedTree &SrcTree, const TSNode PtrType) {
		// 宣言式のノード
		const TSNode Decl = ts_node_parent(PtrType), Arg = ts_node_parent(Decl);
		// 実引数でない宣言式と `out` の宣言式を，乗算へ読み替えない事の返戻
		if(
			!SrcTree.Is(Decl, Role::DeclExpr) || !SrcTree.Is(Arg, Role::Arg) ||
			HasUnnamedTokenChild(SrcTree, Arg, SrcTree.GetRules().Words[static_cast<size_t>(Word::OutputArg)].front())
		) return false;
		// タプルのネストを外側へ遡り，分解代入の左辺と `foreach` の変数は宣言として保つ
		TSNode Tuple = ts_node_parent(Arg);
		while(SrcTree.Is(Tuple, Role::TupleExpr)) {
			// 対象を保持するノード
			const TSNode Host = ts_node_parent(Tuple);
			if(SrcTree.Is(Host, Role::Arg)) {
				// タプル候補のノードの確定
				Tuple = ts_node_parent(Host);
				continue;
			}
			// 分解代入の左辺又は `foreach` の変数でなければ，乗算とする事の返戻
			return !(
				SrcTree.Is(Host, Role::Assignment) && ts_node_eq(SrcTree.GetFieldChild(Host, ChildRole::Left), Tuple) ||
				SrcTree.Is(Host, Role::ForeachStmt)
			);
		}
		// 呼出の実引数は乗算の返戻
		return true;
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
		// 隣接が意味を持つ境界かの返戻
		return Syntax.GetRules().IsWhitespaceSemantic || Syntax.Is(Parent, Role::AdjacencySensitiveInfix) ||
		Syntax.Is(Parent, Role::AdjacencyRecordingHost) || Syntax.Is(Next, Role::AdjacencyRecordingOperand);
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
			{ 0XAC, 0XAE },
			{ 0X5FF, 0X606 },
			{ 0X61B, 0X61D },
			{ 0X6DC, 0X6DE },
			{ 0X70E, 0X710 },
			{ 0X88F, 0X892 },
			{ 0X8E1, 0X8E3 },
			{ 0X180D, 0X180F },
			{ 0X200A, 0X2010 },
			{ 0X2029, 0X202F },
			{ 0X205F, 0X2065 },
			{ 0X2065, 0X2070 },
			{ 0XFEFE, 0XFF00 },
			{ 0XFFF8, 0XFFFC },
			{ 0X110BC, 0X110BE },
			{ 0X110CC, 0X110CE },
			{ 0X1342F, 0X13440 },
			{ 0X1BC9F, 0X1BCA4 },
			{ 0X1D172, 0X1D17B },
			{ 0XE0000, 0XE0002 },
			{ 0XE001F, 0XE0080 }
		};
		// 範囲に入る事の返戻
		for(const char32_t (&Range)[2] : Ranges) if(Point > Range[0] && Point < Range[1]) return true;
		// `Cf` でない事の返戻
		return false;
	}

	/**
	 * 空の左辺として誤読された数値の符号と被演算子の取得関数（整形仕様 5.3，トークン間空白仕様 3.3）
	 * 直接の子の数 C とコメントの分離記録の照会費用 Q に対し O(C + Q)
	 * @param SrcTree 解析結果
	 * @param Separated 投影の間だけ持つコメントの分離の結果
	 * @param Node パーサーのノード
	 * @return 符号と符号無の数値，該当しない場合は空のノードの組
	 */
	std::pair<TSNode, TSNode> SourceProjector::SignedDimensionParts(
		const ::ParsedTree &SrcTree,
		const CommentSeparation &Separated,
		const TSNode Node
	) {
		// 符号を離せる数値の読取規則と，空の左辺を持つ読違の形の選択
		// 符号付数値でない事の返戻
		if(!SrcTree.GetRules().HasSpacedDimensionSigns || !SrcTree.Is(Node, Role::BinaryOperation)) return {};
		// コメントを除いた直接の部品の取得
		std::array<TSNode, 3> Parts {};
		size_t Count = 0;
		for(uint32_t Idx = 0; Idx < SrcTree.GetChildCount(Node); ++Idx) {
			const TSNode Child = SrcTree.GetChild(Node, Idx);
			if(Separated.IsSeparatedComment(SrcTree, Child)) continue;
			// 符号式より部品が多い事の返戻
			if(Count == Parts.size()) return {};
			Parts[Count++] = Child;
		}
		// 幅零の左辺と符号無の数値の照合
		if(
			Count != Parts.size() || !SrcTree.Is(Parts[0], Role::DimensionNum) || SrcTree.GetLen(Parts[0]) ||
			!SrcTree.Is(Parts[2], Role::DimensionNum)
		// 数値だけの符号式でない事の返戻
		) return {};
		const std::string_view Sign = SrcTree.GetView(Parts[1]), Num = SrcTree.GetView(Parts[2]);
		// 連鎖した符号を１つの数のテキストへ融合しない，単独の符号と数値の返戻
		return (Sign == "+" || Sign == "-") && !Num.empty() && Num.front() != '+' && Num.front() != '-' ?
		std::pair<TSNode, TSNode>(Parts[1], Parts[2]) :
		std::pair<TSNode, TSNode>();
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
				// コメントの本文の読飛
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
	 * エラー領域の不透明な本文として分離しなかったコメントを子に持つノードかの判定関数（整形仕様 5.4）
	 * 其のノードはコメントと其の間隙を原文の儘保ち，コメントを通常のアンカーへ移さない
	 * 直接の子の数 C と分離の照会費用 Q・祖先の深さ D に対し O(C Q + D)
	 * @param SrcTree コメントを分離した解析結果
	 * @param Separated 投影の間だけ持つコメントの分離の結果
	 * @param Node パーサーのノード
	 * @param Children カーソルで１度取得した子とフィールド
	 * @return エラー領域の内側で，分離しなかった幅の有るコメントを子に持つなら `true`
	 */
	bool SourceProjector::HasOpaqueComment(
		const ::ParsedTree &SrcTree,
		const CommentSeparation &Separated,
		const TSNode Node,
		const std::span<const ParsedChild> Children
	) {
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
	 * 原文の構造だけで子へ降りずテキストを保つかを決めるノードの判定関数（整形仕様 5.4，5.6）
	 * コメントの分離の前に決まる判定で，コメントの分離と投影が共有し，テキストを保つノードの中のコメントを通常のアンカーへ移さない
	 * 候補の子の数 C，文字列の直接の子の補間の部分木の大きさ S と照会の総費用 Q に対し O(C + S + Q)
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
		// 子を持つ無名のトークンと文字列固有の補間は，引用符・空白・区切を共に保つ事の返戻
		if(
			!SrcTree.IsNamed(Node) || Has(Role::VerbatimInterpolation) && SrcTree.Is(SrcTree.GetParentOf(Node), Role::InterpolatedLiteral)
		) return true;
		// ドキュメントの要素は本文とタグの境界を個別に投影し，マクロのトークン列は子へ投影して意味を持つ境界を保つ（整形仕様 5.3，5.6）
		// ドキュメントの要素又はマクロの構文を子へ投影する事の返戻
		if(Has(Role::MarkupContainer) || Has(Role::MacroRuleDef) || Has(Role::PreservedTokenSeq)) return false;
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
		const bool IsInterpolated = Has(Role::StrInterpolation) || Has(Role::InterpolatedLiteral) ||
		(Has(Role::SpaceSkip) || Has(Role::SrcLeaf) || Has(Role::VerbatimSubtree) || Has(Role::VerbatimQuotedStr)) && std::any_of(
			Children.begin(),
			Children.end(),
			[&SrcTree](const ParsedChild &Child) -> bool {
				// 埋込式の子かの返戻
				return SrcTree.GetProfile().GetKindOf(Child.Symbol).Roles.test(static_cast<size_t>(Role::StrInterpolation));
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
		// 未確定の演算子連鎖と，整形出来ない構文とテキストが値に為る領域の返戻
		if(
			std::binary_search(
				SrcTree.ProtectedOperatorChains.begin(),
				SrcTree.ProtectedOperatorChains.end(),
				std::pair{ SrcTree.GetStart(Node), SrcTree.GetEnd(Node) }
			) || Has(Role::VerbatimSubtree) && !Has(Role::TemplateInstantiationType) && !IsInterpolated ||
			Has(Role::SpacingSensitiveInfix) && HasLopsidedOperator(SrcTree, Children) ||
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
	 * 原文の構造だけで決まる判定はコメントの分離と共有し，残りは分離しなかったコメントと分離したコメントの位置で決める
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
		TSNode Only {};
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
		// 空白が意味を持つ文法の単位付の数値で子が複数の物と，エラー領域の不透明な本文として分離しなかったコメントを子に持つ物の返戻
		if(
			SrcTree.GetRules().IsWhitespaceSemantic && ChildCount > 1 && Has(Role::DimensionNum) ||
			HasOpaqueComment(SrcTree, Separated, Node, Children)
		) return true;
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
					else if(!Continuation.empty() && Text.starts_with(Continuation)) Text.remove_prefix(Continuation.size());
					// トークンのテキストを持つ事の返戻
					else return true;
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
	 * テキストを保つノードのテキストの取得関数（整形仕様 5.6）
	 * 解析の為にマーカーへ置き換えた連結指定は其のトークンだけ，CSS の `url()` は引数の参照先のテキストを保つ
	 * テキストのバイト数 B と分離・デコード・解析結果の取得の総費用 Q に対し O(B + Q)
	 * @param SrcTree コメントを分離した解析結果
	 * @param Separated 投影の間だけ持つコメントの分離の結果
	 * @param Node パーサーのノード
	 * @return 葉のテキスト
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	std::string SourceProjector::GetVerbatimText(
		const ::ParsedTree &SrcTree,
		const CommentSeparation &Separated,
		const TSNode Node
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
		if(SrcTree.GetRules().IsWhitespaceSemantic && SrcTree.GetChildCount(Node) && SrcTree.IsCssUrlArgs(Node)) {
			// URL の引数のテキストの返戻
			return ParseAdapter::DecodeLexeme(SrcTree, std::string(SrcTree.GetView(Node)), SrcTree.GetStart(Node));
		}
		// アンカーへ紐付けたコメントを除き，断片毎にデコードした原文のテキストの返戻
		return Separated.GetDecodedText(SrcTree, SrcTree.GetStart(Node), SrcTree.GetEnd(Node));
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
			Node.Kind = { &Profile.GetKindOf(Symbol) };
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
			Syntax.IsRemoved[Id] = 1;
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
		for(const TSNode Node : Input.ProtectedErrors) BrokenSubtrees.insert(Node.id);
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
			// 正当な型引数リスト自身の閉じは，型引数の後の比較演算子ではない
			if(!IsNextNamed && Reading.MisparsedCmpLeadChars.find(static_cast<unsigned char>(FirstChars[Next])) != std::string_view::npos) {
				const bool IsSplit = CurNode < Sources.size() && Next < Sources.size() && Sources[CurNode].End == Sources[Next].Start;
				NodeId Right = CurNode;
				while(Right != NoNode && !Syntax.Is(Right, Role::MisparsedTemplateHost)) {
					const uint32_t Count = Syntax.GetChildCount(Right);
					Right = Count ? Syntax.GetChild(Right, Count - 1) : NoNode;
				}
				const bool IsMisreadEnd = IsMisparsedTemplate(Syntax.Is(CurNode, Role::RecoverableTemplate) ? CurNode : Right);
				// 原文で離れて居た記号を誤読の閉じから離す事の返戻
				if(!IsSplit && IsMisreadEnd) return true;
				if(
					IsSplit &&
					(!Syntax.Is(Parent, Role::AngleBracketList) || IsMisparsedTemplate(Parent) || !IsNextTokenRole(Role::GreaterThanToken))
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
				Syntax.Is(Parent, Role::CallExpr) && Syntax.Is(CurNode, Role::GenericFunction) && Syntax.Is(Next, Role::ArgSeq) &&
				IsMisparsedTemplate(CurNode)
			) return !IsNextTokenRole(Role::CommaToken);
			if(
				Readings[Parent].IsProduct && IsCurNamed && !IsNextNamed &&
				(IsNextTokenRole(Role::AmpersandToken) || IsNextTokenRole(Role::AsteriskToken))
			// 乗算の前の空白の返戻
			) return true;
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
			if(At == Boundaries.end() || At->Before != Before) Boundaries.insert(At, { Before, BoundaryKind::NoBreak });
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
			if(
				Readings[Parent].IsComparison && Syntax.Is(Parent, Role::AngleBracketList) && SyntaxModel::HasChildMatching(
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
				else Boundaries.insert(At, { Idx, Kind });
			}
		}
		// 終了
		return;
	}

	/**
	 * 型引数の中の比較・シフトの括弧の保持条件の記録関数
	 * ノード数 N と子の総数 C に対し O(N + C)
	 * @param Syntax 投影した構文モデル
	 * @param Readings 入力側で確定した読取結果
	 * @throws std::bad_alloc 走査の順と事実の表のメモリーを確保出来ない場合
	 * @throws std::length_error 走査の順又は事実の表の要素数が上限を超える場合
	 */
	void SourceProjector::RecordAngleParens(SyntaxModel &Syntax, const std::vector<ReadingFact> &Readings) {
		// 山括弧の並びを持たない文法の終了
		if(!Syntax.GetRules().HasAngleListSyntax) return;
		std::vector<uint8_t> HasConflict(Syntax.GetNodeCount(), 0), IsInAngles(Syntax.GetNodeCount(), 0);
		// 構文順の走査列の準備
		// 投影中に加えた親も含め，番号でなく木の接続から親が先の順を作る
		std::vector<NodeId> Order { Syntax.GetRoot() };
		for(size_t Idx = 0; Idx < Order.size(); ++Idx) {
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Order[Idx]);
			Order.insert(Order.end(), Children.begin(), Children.end());
		}
		// 部分木の語と境界の後行集計
		// 同じ部分木のトークンを繰り返し読まず，子から親へ１度だけ集計する
		for(size_t Idx = Order.size(); Idx--;) {
			const NodeId Id = Order[Idx];
			HasConflict[Id] |= static_cast<uint8_t>(Syntax.IsTokenRole(Id, Role::AngleConflictToken));
			if(const NodeId Parent = Syntax.GetParentOf(Id); Parent != NoNode) HasConflict[Parent] |= HasConflict[Id];
		}
		for(const NodeId Id : Order) {
			const NodeId Parent = Syntax.GetParentOf(Id);
			if(Parent == NoNode) continue;
			const NodeId Head = Syntax.GetChild(Parent, 0);
			// 重なるラッパーは最外の文脈を共有し，実引数・添字・本体等の区切では探索範囲を閉じる
			IsInAngles[Id] =
			Syntax.Is(Parent, Role::AngleBracketList) && (Readings.empty() || !Readings[Parent].IsComparison) || IsInAngles[Parent] &&
			(Syntax.Is(Parent, Role::GroupingParen) || Syntax.IsNamed(Head) || !Syntax.IsTokenRole(Head, Role::OpeningBracketLead));
			Syntax.Nodes[Id].Facts.NeedsAngleParens =
			Syntax.Is(Id, Role::GroupingParen) && (IsInAngles[Id] && HasConflict[Id] || !Readings.empty() && Readings[Id].IsLeadArgParen);
		}
		// 終了
		return;
	}

	/**
	 * 構文事実の記録関数（整形仕様 4.2，5.2）
	 * 比較と型引数・ジェネリック呼出の誤読，又は乗算を型と読んだ記号の判定をノードへ記録する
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
	 * @param SeparatedBefore 投影したノード毎の，融合する境界のコメントの後の最初のトークンか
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
		const std::vector<uint8_t> &SeparatedBefore,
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
		Reading.CanMisreadTemplateArgs || Reading.CanMisreadGenericCalls || !Reading.MisparsedCmpLeadChars.empty() ||
		Profile.FindKindWithRole(Role::ProductAmbiguousPtrType);
		std::vector<ReadingFact> Readings(NeedsReadings ? Syntax.GetNodeCount() : 0);
		bool HasReadingSpaces = !Reading.MisparsedCmpLeadChars.empty(), HasReadingCalls = false; // 正当な型引数の後の比較演算子にも空白を要する
		const std::vector<std::pair<uint32_t, uint32_t>> &CommentRanges = Gaps.CommentRanges;
		// パーサーだけに見せた区切とアンカーへ紐付けたコメントは，原文からコピーする保持境界のトークンではない
		std::vector<uint32_t> Inserted;
		Inserted.reserve(SrcTree.GetInsertedBreaks().size() + Gaps.SyntheticPositions.size());
		std::set_union(
			SrcTree.GetInsertedBreaks().begin(),
			SrcTree.GetInsertedBreaks().end(),
			Gaps.SyntheticPositions.begin(),
			Gaps.SyntheticPositions.end(),
			std::back_inserter(Inserted)
		);
		// 生成した間隙だけで成る境界は，本文長に比例する共有表から定数時間で読む
		std::vector<uint32_t> InsertedCounts;
		if(!Inserted.empty()) {
			InsertedCounts.resize(SrcTree.size() + 1);
			for(const uint32_t Pos : Inserted) if(Pos < SrcTree.size()) InsertedCounts[Pos + 1] = 1;
			for(size_t Pos = 1; Pos < InsertedCounts.size(); ++Pos) InsertedCounts[Pos] += InsertedCounts[Pos - 1];
		}
		// 補った位置を除く範囲の断片を繋いだ間隙
		// 範囲の中の補った位置の数 I と断片のテキストの費用の総和 P に対し O(log(|Inserted| + 1) + I + P)
		// @param From 間隙の始まり
		// @param To 間隙の終わり
		// @param Piece 補った位置を含まない断片のテキストの取得関数
		// @return 補った位置を除いて繋いだ間隙
		const auto JoinUninserted =
		[&Inserted]<class Fragment>(const uint32_t From, const uint32_t To, const Fragment &Piece) -> std::string {
			// 重なるノードの間にはコピーするテキストが無い事の返戻
			if(To < From) return {};
			std::string Gap;
			Gap.reserve(To - From);
			uint32_t Cursor = From;
			for(
				std::vector<uint32_t>::const_iterator Pos = std::lower_bound(Inserted.begin(), Inserted.end(), From);
				Pos != Inserted.end() && *Pos < To;
				++Pos
			) {
				Gap.append(Piece(Cursor, *Pos));
				Cursor = *Pos + 1;
			}
			Gap.append(Piece(Cursor, To));
			// 原文に在ったトークンだけの返戻
			return Gap;
		};
		// 補った範囲と分離したコメントを除く原文の間隙の取得
		const auto OriginalGap =
		[&SrcTree, &Separated, &JoinUninserted](const uint32_t From, const uint32_t To, const bool ShouldExcludeInserted = true)
		-> std::string {
			// 挿入トークンを残す境界の場合のコメントだけを分離したテキストの返戻
			if(!ShouldExcludeInserted) return Separated.BuildSeparatedText(SrcTree, From, To);
			// 補った位置を除く断片を繋いだテキストの返戻
			return JoinUninserted(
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
		// 保護本文（原文の範囲を，其の終わりの前で準備が除いた字迄含めて本文とする逐語の葉）の終わりは，其の字を本文に持つ為，後の間隙で２度戻さない（整形仕様 5.4）
		for(NodeId Id = 0; Id < Sources.size(); ++Id) {
			const SyntaxNode &Leaf = Syntax.Nodes[Id];
			if(!Leaf.Children.empty() || !Leaf.Facts.Has(ConstraintKind::Verbatim)) continue;
			const uint32_t Before = SrcTree.OffsetInInput(Sources[Id].End, true), To = SrcTree.OffsetInInput(Sources[Id].End);
			if(Before >= To || To > InputText.size()) continue;
			if(
				const uint32_t From = SrcTree.OffsetInInput(Sources[Id].Start);
				From <= Before && std::string_view(Leaf.Lexeme) == InputText.substr(From, To - From)
			) RestoredSplices.insert(Sources[Id].End);
		}
		// 退避したコメントの原文のバイトのマーカー（置き換えた字の最初の照会で１度だけ作る）
		std::vector<bool> EscapedBytes;
		// エラー領域の間隙の原文のバイト（解析の準備が除いた字と置き換えた字を，分離したコメントを除いた断片毎に其の位置へ戻す，整形仕様 5.4）
		// 間隙の長さ L，位置の逆変換の費用 Q と置き換えた字の原文の長さの和 C に対し O(L Q + C)（退避したコメントのマーカーは初回の照会で作る）
		// @param From 間隙の始まり
		// @param To 間隙の終わり
		// @return 分離したコメントと補った範囲を除き，準備が除いた字と置き換えた字を戻した間隙
		const auto ErrorGap =
		[&SrcTree, &Separated, &JoinUninserted, InputText, &RestoredSplices, &EscapedBytes](const uint32_t From, const uint32_t To)
		-> std::string {
			// 補った位置を除く断片毎に準備の編集を戻して繋いだ間隙の返戻
			return JoinUninserted(
				From,
				To,
				[&SrcTree, &Separated, InputText, &RestoredSplices, &EscapedBytes](const uint32_t Begin, const uint32_t End) -> std::string {
					// 分離したコメントを除き準備の編集を戻した断片の返戻
					return Separated.BuildInputText(SrcTree, InputText, Begin, End, RestoredSplices, EscapedBytes);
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
			// 準備と修復が記録した編集で戻した葉の原文の範囲（置き換えた字は其の原文の範囲の全て，直後で除いた字は含めない）
			if(
				const uint32_t From = SrcTree.OffsetInInput(Start), To = SrcTree.OffsetInInput(End, true);
				From < To && To <= InputText.size()
			) Lexeme = InputText.substr(From, To - From);
			// 終了
			return;
		};
		const bool HasSynthetic = !SrcTree.GetSyntheticGroups().empty();
		// C 系の読めなかったプリプロセッサーディレクティブの物理行（行継続を含む，先行順の為に開始位置の昇順）
		std::vector<std::pair<uint32_t, uint32_t>> DirectiveLines;
		if(Rules.HasLineDirectives && SrcTree.HasError(SrcTree.GetRoot())) {
			for(NodeId Id = 0; Id < Sources.size(); ++Id) {
				if(!Syntax.Is(Id, Role::Error) || Sources[Id].Start >= SrcTree.size() || SrcTree[Sources[Id].Start] != '#') continue;
				// 行の所定位置（行頭の空白の後）の `#` だけがディレクティブを始め，行の途中の `#` は他のエラーと同じく構文の単位で保護する（整形仕様 5.2，5.4）
				if(
					const size_t Lead = Sources[Id].Start ? SrcTree.find_last_not_of(" \t\f\v", Sources[Id].Start - 1) : std::string::npos;
					Lead != std::string::npos && SrcTree[Lead] != '\n'
				) continue;
				// プリプロセッサーディレクティブで始まるエラー領域の記録
				if(IsPreprocDirectiveAt(SrcTree, Sources[Id].Start)) Syntax.Nodes[Id].Facts.Add(ConstraintKind::DirectiveZone);
				size_t LineEnd = Sources[Id].End;
				while((LineEnd = SrcTree.find('\n', LineEnd)) != std::string::npos && LineEnd && SrcTree[LineEnd - 1] == '\\') ++LineEnd;
				DirectiveLines.emplace_back(Sources[Id].Start, static_cast<uint32_t>(std::min(LineEnd, SrcTree.size())));
			}
		}
		// 読めなかったディレクティブの後に同じ物理行で始まるノードか（ディレクティブの残りのトークンは領域と共に原文の間隙を保つ）
		const auto IsDirectiveTail = [&DirectiveLines](const uint32_t Start) -> bool {
			// ディレクティブの末尾位置の照会
			const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After = std::lower_bound(
				DirectiveLines.begin(),
				DirectiveLines.end(),
				Start,
				[](const std::pair<uint32_t, uint32_t> &Line, const uint32_t Pos) -> bool {
					// ディレクティブが位置より前に始まるかの返戻
					return Line.first < Pos;
				}
			);
			// 直前に始まるディレクティブの行の中かの返戻
			return After != DirectiveLines.begin() && Start < std::prev(After)->second;
		};
		// エラーを含む祖先の集計
		// 投影後に残るエラーを祖先へ伝える
		const KindDef &NameDef = Profile.GetKindOf(Profile.FindSymbolWithRole(Role::Identifier));
		const bool HasBroken = !BrokenSubtrees.empty() || !BrokenMissingParents.empty();
		std::vector<uint8_t> HasError(HasBroken ? Sources.size() : 0, 0);
		if(HasBroken) for(NodeId Id = static_cast<NodeId>(Sources.size()); Id--;) {
			const TSNode Src = SrcNode(Sources[Id], RecordedNodes, ExtraNodes);
			// 隠れたトークンはエラーを持たない
			if(Sources[Id].NodeIdx == NoNode) continue;
			// 逐語保持と破損を区別し，破損の収集と同じ祖先経路で求めた分類だけを使う
			const bool IsOwn =
			BrokenSubtrees.contains(Src.id) && (SrcTree.Is(Src, Role::Error) || Syntax.Nodes[Id].Facts.Has(ConstraintKind::Verbatim)) ||
			BrokenMissingParents.contains(Src.id);
			HasError[Id] = HasError[Id] || IsOwn;
			if(HasError[Id] && Syntax.Nodes[Id].Parent != NoNode) HasError[Syntax.Nodes[Id].Parent] = 1;
		}
		// 破損の無い投影では，零だけのノード数分の表を作らない
		const auto HasErrorAt = [&HasError](const NodeId Id) -> bool {
			// 同じ投影の破損の有無の返戻
			return !HasError.empty() && HasError[Id];
		};
		// エラー領域・マクロ・引用文字列・名前・破損宣言の所属は，確定した親の状態から同じ前進走査で継承
		struct Context {
			bool IsInErrorZone: 1; // エラー又は保持するディレクティブの内側か
			bool IsInErrorNode: 1; // パーサーのエラー又は許容対象外の補完トークンを直接持つノードの内側か
			bool IsInMacroTokens: 1; // マクロのトークン列の内側か
			bool IsInQuotedText: 1; // 逐語の引用文字列の内側か
			bool HasObservedText: 1; // 観測される式のテキストの内側か
			bool DoesRequireInlineCode: 1; // 囲む引用の記法が補間の改行を許さないか
			bool IsInInterpolation: 1; // 補間のコード又は其の内部の引用か
			bool IsImportNamePart: 1; // 同行に保つインポート名の部品か
			bool IsInBrokenDecl: 1; // 境界を保持する破損宣言の内側か
			bool IsInClosedSyntax: 1; // 外側のエラーの行境界を持ち込まない完結した括弧内か
			bool IsInLoopCond: 1; // 制御フローが値を照会する反復条件のラッパーの内側か
			bool IsInCssValueCall: 1; // 実引数を CSS の値として読む特別な関数の中か
			bool IsInShiftAmbiguousType = false; // シフトとも読める未確定の限定型の内側か
			bool HasNonExprType = false; // 式として読めない型を含むか
			uint8_t TrailingAngleClosers = 0; // 末尾に連続する型引数の閉じの数（シフトの曖昧性を判定する長さ迄）
			uint8_t NestedAngleClosers = 0; // 子孫の末尾に連続する型引数の閉じの最大数
			bool IsInAmbiguousDeclarator = false; // 型の束縛を確定出来ない宣言子の内側か
			bool IsAccessTooLong = false; // 可視性の定義の最大長を超えるか
			bool IsWordTooLong = false; // 文法の語の最大長を超えるか
			bool HasWordStorage = false; // 語の連結用の領域を確保済か
			bool HasAccessStorage = false; // 可視性の連結用の領域を確保済か
			uint8_t ErrorBoundaryEdges = 0; // 頭尾の境界を走査済の方向
			uint8_t ErrorOperatorEdges = 0; // エラー領域に接する演算子の記号を外側の端に持つ方向（後にエラーが続く記号を頭に持てば１，前にエラーが在る記号を尾に持てば２）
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
			Target = { Buffer, Length + Text.size() };
			// 終了
			return;
		};
		size_t AccessLimit = 0;
		for(const std::string_view Access : Rules.AccessOrder) AccessLimit = std::max(AccessLimit, Access.size());
		// 同じ束縛の区間で真偽値名を共有し，遮蔽出来ない言語では固定値を使う
		const bool HasBoolBindings = SrcTree.GetBoolNameSource() != ::ParsedTree::BoolNameSource::Literal;
		std::optional<uint32_t> BoolUse;
		uint32_t BoolLimit = 0;
		bool HasFalseName = true, HasTrueName = true, HasTokenSpacing = false, HasErrorNodes = false;
		// 最外のマクロ使用位置の収集
		// 所属の走査で最外のマクロ使用位置も原文順に集める
		std::vector<uint32_t> ExprMacroUses, DeclaratorMacroUses;
		size_t MacroRestorationIdx = 0;
		::MacroPropsMemo MacroMemo; // 使用位置の展開の性質を，マクロの状態が変わらない区間毎に共有
		uint32_t MacroReadEnd = 0;
		for(NodeId Id = 0; Id < Sources.size(); ++Id) {
			// 真偽値名の照会も原文順で行い，各ノードの種別を所属判定の前に確定
			SyntaxNode &Node = Syntax.Nodes[Id];
			if(Node.Children.empty()) {
				// 記号の名前と同じ綴りの葉への，記号毎に１度求めた語の意味とトークンの役割の流用
				if(const SymbolTextFact *const Known = Id < Symbols.size() ? Profile.GetSymbolTextFact(Symbols[Id], Node.Lexeme) : nullptr) {
					Node.Facts.Meanings = Known->Meanings;
					Node.Facts.TokenDef = Known->TokenDef;
				} else {
					Node.Facts.Meanings = Profile.ReadWordMeanings(Node.Lexeme);
					Node.Facts.TokenDef = Profile.ReadTokenDef(Node.Lexeme);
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
			) Node.Kind = { &NameDef };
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
				) Node.Kind = { &NameDef };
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
			Contexts[Id].IsInInterpolation = Has(Role::StrInterpolation) || Parent != NoNode && Contexts[Parent].IsInInterpolation;
			Node.Facts.DoesPreserveQuoteForm =
			Reading.ShouldKeepInterpolationQuotes && Has(Role::QuotedStr) && Parent != NoNode && Contexts[Parent].IsInInterpolation;
			// カスタムプロパティーの値はトークンの綴りの儘観測される為，値の色・引用・数値の綴りを変えない（整形仕様 6.2）
			if(!Reading.CustomPropertyHead.empty() && Has(Role::TypedDecl)) for(const NodeId Child : Node.Children) {
				if(!Syntax.Is(Child, Role::PropertyNameNode)) continue;
				Node.Facts.DoesObserveValTokens = Syntax.GetText(Child).starts_with(Reading.CustomPropertyHead);
				break;
			}
			HasErrorNodes = HasErrorNodes || Has(Role::Error);
			Contexts[Id].IsInErrorNode = Has(Role::Error) ||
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
			// 中置の字の規則が及ぶ位置を呼出毎に１度求め，親から継ぐ（トークン間空白仕様 3.3）
			if(!Rules.SpacedInfixCallees.empty()) {
				const ::ParsedTree::SpacedInfixReach Inherited = Parent == NoNode ?
				::ParsedTree::SpacedInfixReach{} :
				::ParsedTree::SpacedInfixReach{ Syntax.Nodes[Parent].Facts.IsInSpacedInfixScope, Contexts[Parent].IsInCssValueCall };
				const ::ParsedTree::SpacedInfixReach Reach = Sources[Id].NodeIdx == NoNode ?
				Inherited :
				SrcTree.GetSpacedInfixReach(SrcNode(Sources[Id], RecordedNodes, ExtraNodes), Inherited);
				Node.Facts.IsInSpacedInfixScope = Reach.IsInScope;
				Contexts[Id].IsInCssValueCall = Reach.IsInCssValue;
			}
			// 条件以外の数値と，評価しない複合式の内部の値は生成しない
			Contexts[Id].IsInLoopCond = Parent != NoNode && Syntax.HasField(Id, ChildRole::Cond) &&
			Syntax.IsAny(Parent, { Role::CountedLoop, Role::ForClause, Role::PostCondLoop, Role::WhileLoop });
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
				const std::string_view Text = SrcTree.GetView(SrcNode(Sources[Id], RecordedNodes, ExtraNodes));
				const size_t Quote = Text.find_first_of(Reading.LineBoundInterpolationQuotes);
				if(Quote != std::string_view::npos) for(const LiteralReading &Literal : Reading.Literals) {
					// 長い開始記号から照合する登録順で，単一行と複数行の引用を区別する
					if(!Text.substr(Quote).starts_with(Literal.Open)) continue;
					const bool IsVerbatim =
					std::ranges::find(Reading.VerbatimStrPrefixes, Text.substr(0, Quote)) != Reading.VerbatimStrPrefixes.end();
					Contexts[Id].DoesRequireInlineCode = !Literal.CanCrossLine && !IsVerbatim;
					break;
				}
			}
			Node.Facts.DoesRequireInlineCode = Has(Role::StrInterpolation) && Contexts[Id].DoesRequireInlineCode;
			if(Has(Role::StrLikeAll) && Contexts[Id].DoesRequireInlineCode) Node.Facts.Add(ConstraintKind::NoOptionalBreak);
			Contexts[Id].IsImportNamePart = (Has(Role::Identifier) || Has(Role::ScopedIdentifier)) && Parent != NoNode &&
			(Syntax.Is(Parent, Role::UnbrokenImport) || Contexts[Parent].IsImportNamePart);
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
					Node.Children.empty() || Sources[Id].NodeIdx == NoNode || Contexts[Id].IsInErrorZone || HasErrorAt(Id) ||
					!(Parent != NoNode && Syntax.Is(Parent, Role::Decl)) && !Has(Role::MacroGuardedParens)
				) continue;
				const uint32_t Start = SrcTree.GetStart(Src), End = SrcTree.GetEnd(Src);
				if(Start < MacroReadEnd) continue;
				const uint8_t Mask =
				static_cast<uint8_t>(::ParsedTree::MacroProp::Declarator) | static_cast<uint8_t>(::ParsedTree::MacroProp::Expr);
				SrcTree.CollectMacroUses(Src, Mask, ExprMacroUses, DeclaratorMacroUses, MacroRestorationIdx, MacroMemo);
				MacroReadEnd = End;
			}
		}
		// 同じ行の境界を繰り返し探索せず，原文順の改行の位置を共有
		const std::string_view CodeText(SrcTree); // 改行と括弧を調べる解析用のテキスト
		std::vector<uint32_t> LineBreaks;
		std::vector<uint8_t> KeptLineBreaks, EndsWithTerminator;
		std::vector<std::pair<uint32_t, int8_t>> Brackets; // 括弧の葉の原文の位置と開閉
		size_t BeforeIdx = 0, AfterIdx = 0;
		for(NodeId Id = 0; Id < Sources.size(); ++Id) {
			const NodeId Parent = Syntax.Nodes[Id].Parent;
			const uint32_t Start = Sources[Id].Start, End = Sources[Id].End;
			if(
				!Contexts[Id].IsInErrorZone || Parent != NoNode && Contexts[Parent].IsInErrorZone ||
				Syntax.Nodes[Id].Facts.IsCompleteErrorUnit || Start >= End
			) continue;
			if(EndsWithTerminator.empty()) {
				for(size_t Pos = CodeText.find('\n'); Pos != std::string_view::npos; Pos = CodeText.find('\n', Pos + 1)) {
					LineBreaks.push_back(static_cast<uint32_t>(Pos));
				}
				KeptLineBreaks.resize(LineBreaks.size());
				EndsWithTerminator.resize(Sources.size());
				// 括弧の葉の原文の位置と開閉（開きは１，閉じは−１，位置順）
				for(NodeId At = 0; At < Sources.size(); ++At) {
					const std::string_view Lexeme = Syntax.Nodes[At].Lexeme;
					if(!Syntax.Nodes[At].Children.empty() || Lexeme.size() != 1) continue;
					if(IsOpenBracketChar(Lexeme.front())) Brackets.emplace_back(Sources[At].Start, 1);
					else if(IsCloseBracketChar(Lexeme.front())) Brackets.emplace_back(Sources[At].Start, -1);
				}
				std::sort(Brackets.begin(), Brackets.end());
				// 末尾の葉の役割を子から親へ渡し，ラッパーの深さに依る再走査を避ける
				for(NodeId At = static_cast<NodeId>(Sources.size()); At--;) {
					const std::span<const NodeId> Children = Syntax.GetChildrenOf(At);
					EndsWithTerminator[At] =
					Children.empty() ? Syntax.IsTokenRole(At, Role::StmtTerminatorToken) : EndsWithTerminator[Children.back()];
				}
			}
			// 最上位のエラー領域は原文順で重ならない為，両端のカーソルは前進だけで全ての境界を参照出来る
			while(BeforeIdx < LineBreaks.size() && LineBreaks[BeforeIdx] < Start) ++BeforeIdx;
			while(AfterIdx < LineBreaks.size() && LineBreaks[AfterIdx] < End) ++AfterIdx;
			const NodeId Previous = Syntax.GetPrevSibling(Id);
			if(BeforeIdx && (Previous == NoNode || Sources[Previous].End <= LineBreaks[BeforeIdx - 1] || !EndsWithTerminator[Previous])) {
				KeptLineBreaks[BeforeIdx - 1] = 1;
			}
			// 後の行を区切る改行は，エラー領域の後に開いた括弧の内側の改行を除く（同じ行で続く括弧の対の展開は其の改行を動かし，次の整形で別の改行を保つ事に為る為）
			int64_t Depth = 0;
			size_t Bracket = static_cast<size_t>(
				std::lower_bound(Brackets.begin(), Brackets.end(), std::pair<uint32_t, int8_t>{ End, INT8_MIN }) - Brackets.begin()
			);
			for(size_t Idx = AfterIdx; Idx < LineBreaks.size(); ++Idx) {
				for(; Bracket < Brackets.size() && Brackets[Bracket].first < LineBreaks[Idx]; ++Bracket) Depth += Brackets[Bracket].second;
				if(Depth < 1) {
					KeptLineBreaks[Idx] = 1;
					break;
				}
			}
		}
		// 境界の確定しないエラー領域の最初の行を始める改行と最後の行を終える改行の位置（昇順・重複無）
		std::vector<uint32_t> ErrorLineBreaks;
		for(size_t Idx = 0; Idx < KeptLineBreaks.size(); ++Idx) if(KeptLineBreaks[Idx]) ErrorLineBreaks.push_back(LineBreaks[Idx]);
		// 間隙がエラー領域の行を区切る改行を含むか（括弧の内側の端の改行は括弧対の展開が決める為に含めない，整形仕様 7.3）
		const auto HasErrorLineBreak = [&ErrorLineBreaks, CodeText](const uint32_t From, const uint32_t To) -> bool {
			// 括弧の内側の端の間隙の返戻
			if(From && IsOpenBracketChar(CodeText[From - 1]) || To < CodeText.size() && IsCloseBracketChar(CodeText[To])) return false;
			// 範囲の中の最初の改行の位置
			const std::vector<uint32_t>::const_iterator Break = std::lower_bound(ErrorLineBreaks.begin(), ErrorLineBreaks.end(), From);
			// 範囲の中に改行が在るかの返戻
			return Break != ErrorLineBreaks.end() && *Break < To;
		};
		std::vector<NodeId> ParenInner(Reading.HasPreprocMacros ? Sources.size() : 0, NoNode);
		std::vector<uint8_t> HasParenExprMacro(ParenInner.size(), 0);
		// 葉と保持する頭尾の境界の所有範囲の子から親への１度の継承
		// Go の文の並び等に含まれる配置用の改行は所有範囲を広げない
		std::vector<NodeId> LastLeaf(!ParenInner.empty() || HasTokenSpacing ? Sources.size() : 0, NoNode), FirstLeaf(Sources.size());
		std::vector<uint16_t> FirstChars(NeedsReadings ? Sources.size() : 0, 0);
		std::vector<std::pair<uint32_t, uint32_t>> OwnedEdges(Sources.size());
		std::vector<uint8_t> IsInterpolated(HasInterpolation ? Sources.size() : 0, 0);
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
				for(const Word Meaning : { Word::AsyncVoidType, Word::NeverType, Word::VoidType }) {
					if(TypeMeanings.test(static_cast<size_t>(Meaning))) Node.Facts.EditExtra().ResultMeanings.set(static_cast<size_t>(Meaning));
				}
			}
			if(
				!Node.Kind.IsNamed() ||
				Syntax.IsAny(Id, { Role::AccessModifier, Role::AccessSection, Role::MemberModifier, Role::MemberVisibilitySection })
			) {
				Node.Facts.SetAccess(
					Current.IsAccessTooLong ? AccessMeaning::Unknown : Profile.ReadAccessMeaning({ AccessText.data(), AccessText.size() })
				);
			}
			const RoleSet &Roles = Node.Kind.Def->Roles;
			// 読替後のノードの固定の役割の照会
			const auto Has = [&Roles](const Role Wanted) -> bool {
				// 境界を所有するノードの役割の返戻
				return Roles.test(static_cast<size_t>(Wanted));
			};
			if(Reading.CanMisreadTemplateDecls) {
				Current.HasNonExprType = Has(Role::PrimitiveType) || Has(Role::SizedTypeSpecifier) ||
				Sources[Id].NodeIdx == NoNode && Has(Role::TemplateInstantiationType);
				Current.TrailingAngleClosers = Node.Children.empty() && Has(Role::GreaterThanToken);
				for(const NodeId Child : Node.Children) {
					Current.HasNonExprType = Current.HasNonExprType || Contexts[Child].HasNonExprType;
					Current.NestedAngleClosers = std::max(Current.NestedAngleClosers, Contexts[Child].NestedAngleClosers);
				}
				for(const NodeId Child : Node.Children | std::views::reverse) {
					Current.TrailingAngleClosers =
					static_cast<uint8_t>(std::min<unsigned>(3, Current.TrailingAngleClosers + Contexts[Child].TrailingAngleClosers));
					if(!Syntax.IsTokenRole(Child, Role::GreaterThanToken)) break;
				}
				Current.NestedAngleClosers = std::max(Current.NestedAngleClosers, Current.TrailingAngleClosers);
			}
			const TSNode Src = SrcNode(Sources[Id], RecordedNodes, ExtraNodes);
			if(Has(Role::MacroGuardedParens)) {
				const NodeId Child = Syntax.GetNamedChild(Id, 0);
				const bool IsChain = Syntax.Is(Child, Role::MacroGuardedParens) && Syntax.GetNamedChildCount(Child) == 1;
				ParenInner[Id] = IsChain ? ParenInner[Child] : Child;
				// 子の一致を継承し，一致が無ければ共有した使用位置を此の括弧の範囲で照会する
				HasParenExprMacro[Id] = IsChain && HasParenExprMacro[Child];
				if(!HasParenExprMacro[Id] && Sources[Id].NodeIdx != NoNode) {
					const std::vector<uint32_t>::const_iterator Use =
					std::lower_bound(ExprMacroUses.begin(), ExprMacroUses.end(), SrcTree.GetStart(Src));
					HasParenExprMacro[Id] = Use != ExprMacroUses.end() && *Use < SrcTree.GetEnd(Src);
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
				IsInterpolated[Id] = !Node.Children.empty() && Has(Role::InterpolatedLiteral) || std::any_of(
					Node.Children.begin(),
					Node.Children.end(),
					[&Syntax](const NodeId Child) -> bool {
						// 補間の子かの返戻
						return Syntax.Is(Child, Role::StrInterpolation);
					}
				);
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
			// エラー領域の葉は原文のバイトとする（保護本文の節は既に原文のバイトを持つ）
			if(Node.Children.empty() && Contexts[Id].IsInErrorZone && !Node.Facts.Has(ConstraintKind::Verbatim)) {
				RestoreErrorLexeme(Sources[Id].Start, Sources[Id].End, Node.Lexeme);
			}
			// 葉は新しい頭尾の保持境界を持たない
			if(Node.Children.empty() || Sources[Id].NodeIdx == NoNode) continue;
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
				// エラーを含む領域で端の子の外に読み飛ばしたトークンを持つか
				const bool HasSkippedTokens = IsBroken && From < To && OriginalGap(From, To).find_first_not_of(" \t\r\n") != std::string::npos;
				// 末尾の子の後の間隙の終わりの改行は構文の行を終える境界で，外側の境界へ渡す
				uint32_t ZoneTo = To;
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
				std::string ZoneGap = IsBroken ? ErrorGap(From, ZoneTo) : std::string();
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
				const bool HasSplice = ZoneGap.size() > (From < ZoneTo ? ZoneTo - From : 0) &&
				(Contexts[Id].IsInErrorZone || CountBreaks(ZoneGap) > CountBreaks(OriginalGap(From, ZoneTo)));
				if(
					const bool IsByteHeadGap = Input.HasFilePreamble && !Edge && Node.Parent == NoNode && !Reading.EncodingBytePrefix.empty() &&
					Syntax.GetNode(Node.Children.front()).Lexeme.starts_with(Reading.EncodingBytePrefix);
					From < To && IsByteHeadGap
				) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back({ Edge, BoundaryKind::Preserved, " ", PreservedSrc::LiteralContent });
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
				// 文末の区切を省ける文の並びの末尾に読み飛ばした区切だけは，並びの最後の子又は並びの直後の兄弟がエラー領域の断片の時だけ保護領域に接する境界として保ち，其の他は通常の区切と同じく境界を置かず正規化に任せる（整形仕様 5.4，6.2）
				if(
					const NodeId Following = Edge ? Syntax.GetNextSibling(Id) : NoNode;
					Edge && HasSkippedTokens && !HasSplice && !IsLiteralEnd && !Contexts[Id].IsInErrorZone && Rules.CanOmitTrailingSemicolon &&
					Has(Role::StmtHost) && !Syntax.IsErrorFragment(Node.Children.back()) &&
					(Following == NoNode || !Syntax.IsErrorFragment(Following)) &&
					HasOnlyStmtEnds(OriginalGap(From, To), Rules.GetSpelling(Word::StmtEnd))
				) {
					OwnedEdges[Id].second = To;
					continue;
				}
				Node.Facts.EditExtra().Boundaries.Edit().push_back(
					{
						Edge,
						BoundaryKind::Preserved,
						Contexts[Id].IsInErrorZone || HasSplice || ContinuesLine ? ZoneGap : OriginalGap(From, To),
						IsLiteralEnd ?
						PreservedSrc::LiteralContent :
						HasSkippedTokens || HasSplice || ContinuesLine ? PreservedSrc::ErrorContent : GapSources[Id]
					}
				);
				if(!Edge) OwnedEdges[Id].first = From;
				else OwnedEdges[Id].second = Contexts[Id].IsInErrorZone || HasSplice || ContinuesLine ? ZoneTo : To;
			}
		}
		// ディレクティブの先でエラーに接する構文の収集（条件分岐は各枝の本体の端の子，其の他のディレクティブと枝を通らない読みは隣の兄弟）
		// 越える兄弟と分岐の子の数 S と分岐の深さ D に対し O(S + D)
		// @param Head 辿るディレクティブ
		// @param IsAfter エラーの後の方向か
		// @param Heads ディレクティブの先の構文の格納先
		const auto CrossDirective = [&Syntax](const NodeId Head, const bool IsAfter, std::vector<NodeId> &Heads) -> void {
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
			// 枝の本体を必ず通る分岐の終了
			if(!CanPass) return;
			// 隣の兄弟（条件分岐の中では，ディレクティブのトークン・見出の部品・後続の枝を除く）が無ければ，囲む条件分岐の外へ進む
			for(NodeId At = Head; At != NoNode && At != Syntax.GetRoot(); At = Syntax.GetParentOf(At)) {
				const bool IsInBranch = Syntax.Is(Syntax.GetParentOf(At), Role::PreprocBranch);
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
				// 条件分岐の外へ出ない事の終了
				if(!IsInBranch) return;
			}
			// 終了
			return;
		};
		std::vector<NodeId> Heads; // エラーに接する構文の端の経路を辿る起点
		// 断片のエラー領域に接する構文とトークンは，方向毎に同じ端の経路を１度だけ辿って境界を保持
		// 境界の演算子の記号の外側の間隙は祖先の子の並びに在る為，間隙を記録する走査の前に全ての境界を確定
		// エラー領域のノードが無ければ辿る端が無い為，子の並びを調べない
		for(NodeId Id = 0; HasErrorNodes && Id < Sources.size(); ++Id) {
			const SyntaxNode &Node = Syntax.Nodes[Id];
			if(Sources[Id].NodeIdx == NoNode) continue;
			for(uint32_t Idx = 1; Idx < Node.Children.size(); ++Idx) {
				const NodeId Prev = Node.Children[Idx - 1], Next = Node.Children[Idx];
				for(const bool IsAfter : { false, true }) {
					const NodeId Zone = IsAfter ? Prev : Next;
					// エラー領域でない隣，完全な単位のエラー領域，及び言語仕様で行の終わり迄と定まり後の行の構文と読みを共有しない記法に無いコメント（HTML 風コメント）の後は，境界として保たない
					if(
						!Syntax.IsErrorFragment(Zone) ||
						IsAfter && SrcTree.Is(SrcNode(Sources[Zone], RecordedNodes, ExtraNodes), Role::UnsupportedComment)
					) continue;
					const uint8_t Direction = IsAfter ? 2 : 1;
					// プリプロセッサーディレクティブはトークンの並びに加わらず，エラーと其の先のトークンを隔てない為，ディレクティブを越えた構文の端の経路も辿る（整形仕様 5.4）
					Heads.assign(1, IsAfter ? Next : Prev);
					while(!Heads.empty()) {
						const NodeId Head = Heads.back();
						Heads.pop_back();
						// 既に辿った構文は其の先も辿り終えて居る
						if(Contexts[Head].ErrorBoundaryEdges & Direction) continue;
						CrossDirective(Head, IsAfter, Heads);
						NodeId Edge = Head;
						while(!(Contexts[Edge].ErrorBoundaryEdges & Direction)) {
							Contexts[Edge].ErrorBoundaryEdges |= Direction;
							Syntax.Nodes[Edge].Facts.IsErrorBoundaryToken = true;
							if(Syntax.Nodes[Edge].Children.empty()) break;
							Edge = IsAfter ? Syntax.Nodes[Edge].Children.front() : Syntax.Nodes[Edge].Children.back();
						}
						// 端の葉が演算子の記号なら，記号の前置・後置・中置の結合はエラーを越えないと決まらず，其の式は保護領域の為，記号の外側の間隙も原文の儘保つ（整形仕様 5.4）
						const std::string_view Lexeme = Syntax.Nodes[Edge].Lexeme;
						if(
							!Syntax.Nodes[Edge].Children.empty() || Lexeme.empty() || !std::ranges::all_of(
								Lexeme,
								[&Rules](const char Char) -> bool {
									// 演算子の融合に関わる字かの返戻
									return Rules.CanFuseOperatorChar(static_cast<unsigned char>(Char));
								}
							)
						) continue;
						// 記号を外側の端に持つ最も上の子（其の子と外側の兄弟の間隙が記号の外側の間隙）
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
		// 拡張子・要素の型で目標が定まらない古典スクリプトの関数の外の待機式（古典スクリプトの文法では `await` の名前の呼出・除算等と読む，整形仕様 3.1）
		const bool HasSplitAwaits = !Reading.ScriptAwaitStandIn.empty() && Reading.SrcGoal == Lang::SrcGoal::Undetermined &&
		!SrcTree.IsModuleReading.value_or(false);
		const auto IsSplitAwait = [&Syntax](const NodeId Expr) -> bool {
			// 待機式でない場合の返戻
			if(Expr == NoNode || !Syntax.Is(Expr, Role::PrefixAwait)) return false;
			// 関数の中の待機式の返戻
			for(NodeId Up = Syntax.Nodes[Expr].Parent; Up != NoNode; Up = Syntax.Nodes[Up].Parent) if(Syntax.Is(Up, Role::FunctionScope)) {
				return false;
			}
			// 関数の外の待機式の返戻
			return true;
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
		// ノード毎の構文事実の記録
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
			// フィールドを持たない中置演算の中央の子を，共通の演算子の役割へ投影する（行分割の候補は此の役割から作る）
			if((Has(Role::NamedInfix) || Has(Role::UnfieldedOperator)) && !HasErrorAt(Id) && Node.Children.size() == 3) {
				Syntax.Nodes[Node.Children[1]].Fields |= Syntax.GetFieldBit(ChildRole::Operator);
			}
			// 限定型の宣言で，式にも為る型引数の閉じがシフトへ吸収される範囲だけを継承
			Contexts[Id].IsInShiftAmbiguousType = Reading.CanMisreadTemplateDecls && (
				Node.Parent != NoNode && Contexts[Node.Parent].IsInShiftAmbiguousType ||
				Has(Role::QualifiedIdentifier) && Syntax.HasField(Id, ChildRole::Type) && Syntax.Is(Node.Parent, Role::PotentialExprDecl) &&
				Contexts[Id].NestedAngleClosers > 2 && !Contexts[Id].HasNonExprType
			);
			const bool IsAmbiguousDecl = SrcRoles.test(static_cast<size_t>(Role::PotentialExprDecl)) && SrcTree.IsAmbiguousDecl(Src);
			Contexts[Id].IsInAmbiguousDeclarator =
			IsAmbiguousDecl || Node.Parent != NoNode && Contexts[Node.Parent].IsInAmbiguousDeclarator && (
				Syntax.HasField(Id, ChildRole::Declarator) || Has(Role::ParenthesizedDeclarator) || Has(Role::PtrDeclarator) ||
				Has(Role::RefDeclarator) || Has(Role::FunctionDeclarator) || Has(Role::OptionalVoidParam)
			);
			if(IsAmbiguousDecl || Has(Role::OptionalVoidParam) && Contexts[Id].IsInAmbiguousDeclarator) {
				Node.Facts.Add(ConstraintKind::AmbiguousDecl);
			}
			if(Contexts[Id].IsImportNamePart || Has(Role::SpacelessTypeName)) Node.Facts.Add(ConstraintKind::NoOptionalBreak);
			// 文へ展開するマクロの呼出の文
			if(Reading.HasPreprocMacros && SrcRoles.test(static_cast<size_t>(Role::ExprStmt)) && SrcTree.IsStmtMacroCall(Src)) {
				Node.Facts.Add(ConstraintKind::StmtMacro);
			}
			// 宣言の型の宣言子の記号へ展開するマクロ
			if(Reading.HasPreprocMacros && Node.Parent != NoNode && Syntax.Is(Node.Parent, Role::Decl)) {
				if(
					const std::vector<uint32_t>::const_iterator Use =
					std::lower_bound(DeclaratorMacroUses.begin(), DeclaratorMacroUses.end(), SrcTree.GetStart(Src));
					Use != DeclaratorMacroUses.end() && *Use < SrcTree.GetEnd(Src)
				) Node.Facts.Add(ConstraintKind::DeclaratorMacro);
			}
			// 後の原文をデータとして読む PHP の `__halt_compiler` の文（関数名の大小を区別しない，入力側の判定と同じ関数で決める）
			if(Reading.HasHaltedData && ParseAdapter::IsHaltCall(SrcTree, Src)) Node.Facts.Add(ConstraintKind::EndsCode);
			// 前処理の条件のブロックを挟んで型名又はエラー領域と読まれた `else`（処理系は前の `if` へ繋げる，C# の前処理も同じ）
			if(
				(Has(Role::Decl) || Has(Role::Error)) && !Node.Children.empty() &&
				(Syntax.IsWord(Node.Children.front(), Word::AlternateBranch) || Syntax.Is(Node.Children.front(), Role::ElseKeyword))
			) {
				// `else` の前の文（条件のブロックは越え，ブロックの最初の文からはブロックの前の文へ遡る）
				NodeId Anchor = Id, Before = NoNode;
				while(Before == NoNode && Anchor != NoNode) {
					const NodeId Up = Syntax.Nodes[Anchor].Parent;
					Before = Syntax.GetPrevNamedSibling(Anchor);
					while(
						Before != NoNode && (
							Syntax.Is(Before, Role::PreprocBranch) || Syntax.Is(Up, Role::PreprocBranch) &&
							(Syntax.GetFieldChild(Up, ChildRole::Cond) == Before || Syntax.GetFieldChild(Up, ChildRole::Name) == Before)
						)
					) Before = Syntax.GetPrevNamedSibling(Before);
					Anchor = Syntax.Is(Up, Role::PreprocBranch) ? Up : NoNode;
				}
				// `else` の結付が波括弧の増減で変わる右端の文の並び
				if(Syntax.Is(Before, Role::If)) for(NodeId Edge = Before; Edge != NoNode; Edge = Syntax.GetLastNamedChild(Edge)) {
					Syntax.Nodes[Edge].Facts.Add(ConstraintKind::DetachedElse);
				}
			}
			// 制御構文の本体の前処理の条件のブロックで，何れかの枝（既定の枝が無ければ空の枝を含む）が１つの文でない物は，処理系が構成に依って条件の外の後続の文を本体と読む為，波括弧の増減で本体の結付が変わる（整形仕様 2.1，6.5）
			if(
				const NodeId Owner = Node.Parent;
				Has(Role::PreprocBranch) && Owner != NoNode && !Syntax.Is(Owner, Role::PreprocBranch) &&
				(Syntax.Is(Owner, Role::If) || Syntax.Is(Owner, Role::BodyOwner) || Syntax.Is(Owner, Role::ElseClause)) &&
				Syntax.GetFieldChild(Owner, ChildRole::Cond) != Id
			) {
				bool IsUniform = true;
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
							Stmt = Child;
							++Stmts;
						}
						IsUniform = Stmts == 1 && (Next != NoNode || Syntax.Is(Branch, Role::PreprocElse));
						if(IsUniform && Syntax.Is(Stmt, Role::PreprocBranch)) Branches.push_back(Stmt);
						Branch = Next;
					}
				}
				if(!IsUniform) Syntax.Nodes[Owner].Facts.Add(ConstraintKind::DetachedElse);
			}
			if(NeedsReadings) {
				const ProjectionChecks &Checks = Profile.GetProjectionChecks(Symbols[Id]);
				if(Checks.HasTemplateContext) {
					const uint8_t TemplateReading = GetTemplateReading(TemplateMisreads, Src);
					Readings[Id].IsComparison = TemplateReading == MisreadTemplate;
					Readings[Id].IsLeadArgParen = TemplateReading == KeptLeadParen;
				}
				if(Checks.CanReadGenericCall) if(IsMisparsedGenericCall(SrcTree, Src) || IsMisparsedGenericOpener(SrcTree, Src)) {
					Readings[Id].IsCall = true;
				}
				if(Has(Role::ProductAmbiguousPtrType) && IsCSharpProduct(SrcTree, Src)) Readings[Id].IsProduct = true;
				HasReadingSpaces = HasReadingSpaces || Readings[Id].IsCall || Readings[Id].IsComparison || Readings[Id].IsProduct;
				HasReadingCalls = HasReadingCalls || Readings[Id].IsCall;
			}
			if(
				Reading.HasPreprocMacros && (
					Has(Role::Identifier) || Has(Role::FieldName) || Has(Role::TypeName) || Has(Role::PrimitiveType) || Has(Role::BoolLiteral) ||
					!Node.Kind.IsNamed() && Syntax.IsWord(Id, Word::EntryResultType)
				) && SrcTree.HasMacroBinding(SrcTree.GetView(Src), Sources[Id].Start)
			) Node.Facts.Add(ConstraintKind::MacroBinding);
			// 呼出先の契約と，未読の定義が実引数の評価を変え得る事実を分離
			if(
				Reading.HasPreprocMacros && Has(Role::Identifier) && Syntax.Is(Node.Parent, Role::CallNode) &&
				Syntax.HasField(Id, ChildRole::Function) && SrcTree.IsMacroUncertain(SrcTree.GetView(Src), Sources[Id].Start)
			) Node.Facts.Add(ConstraintKind::UncertainMacroArguments);
			// 古典スクリプトの読みの分かれる待機式を包む括弧と其の被演算子の括弧は，モジュールの読みで外せても古典スクリプトの読みで外せない為に保つ（整形仕様 2.1，3.1）
			if(HasSplitAwaits && Has(Role::ValParens)) {
				NodeId Inner = Syntax.GetNamedChild(Id, 0);
				while(Syntax.Is(Inner, Role::ValParens)) Inner = Syntax.GetNamedChild(Inner, 0);
				if(IsSplitAwait(Inner) || IsSplitAwait(Node.Parent)) Node.Facts.Add(ConstraintKind::ReadingSensitiveParen);
			}
			if(Has(Role::MacroGuardedParens)) {
				const NodeId Parent = Node.Parent, Inner = ParenInner[Id];
				const std::string_view Name =
				Syntax.Is(Inner, Role::Identifier) ? SrcTree.GetView(SrcNode(Sources[Inner], RecordedNodes, ExtraNodes)) : std::string_view();
				// 型の名前を呼出先と誤読した場合も，型変換の区切の括弧を保持
				const bool IsTypeCallee = Syntax.Is(Parent, Role::CallExpr) && Syntax.HasField(Id, ChildRole::Function) &&
				(Syntax.Is(Inner, Role::Identifier) || Syntax.Is(Inner, Role::QualifiedIdentifier)) &&
				SrcTree.IsDeclaredTypeName(SrcTree.GetView(SrcNode(Sources[Inner], RecordedNodes, ExtraNodes)), Sources[Inner].Start);
				// 修飾付の呼出先も，末尾の名前の使用位置で関数形式マクロの展開を抑える括弧だけを保つ
				const bool IsGroupedReceiver =
				Inner != NoNode && Name.empty() && Syntax.Is(Parent, Role::CallExpr) && Syntax.HasField(Id, ChildRole::Function);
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
				// 関数形式又は未確定のマクロの呼出先では，実引数の端だけを保つ
				if(
					const bool IsMacroArgEdge = !CalleeName.empty() && (
						SrcTree.IsFunctionMacro(CalleeName, Sources[CalleeNameNode].Start) ||
						SrcTree.IsMacroUncertain(CalleeName, Sources[CalleeNameNode].Start)
					);
					IsTypeCallee || IsMacroArgEdge || !Name.empty() && !SrcTree.IsNonMacroName(Name, Sources[Inner].Start) ||
					!SuppressedName.empty() && (
						SrcTree.IsFunctionMacro(SuppressedName, Sources[ReceiverName].Start) ||
						SrcTree.IsMacroUncertain(SuppressedName, Sources[ReceiverName].Start)
					) || !Syntax.Is(Parent, Role::ReturningStmt) && HasParenExprMacro[Id]
				) Node.Facts.Add(ConstraintKind::ReadingSensitiveParen);
			}
			// 制御構文の中でエラー領域の後に続くか，本文の境界を保つリテラルか
			bool IsAfterControlError = false;
			// マクロの本体と行のプリプロセッサーディレクティブか
			const bool IsMacroBody = Has(Role::MacroBody), IsDirectiveLine = Has(Role::PreprocLine);
			const bool HasDisputedText = Has(Role::RenderedChildren) && SrcTree.HasDisputedJsxText(Src);
			// 補間を持つ本文でも，本体のブロックを持つ構文（SCSS の `@if` 等）はコードとし，補間に接する境界だけを本文として保つ
			const bool IsInterpolatedCode = HasInterpolation && IsInterpolated[Id] && std::ranges::any_of(
				Node.Children,
				[&Syntax](const NodeId Child) -> bool {
					// 本体のブロックの子かの返戻
					return Syntax.Is(Child, Role::Block);
				}
			);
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
				// ディレクティブの語の後・マクロの本体の前・本体のトークンの間は空白１個，関数形式のマクロの名前と仮引数の並びは密着（トークン間空白仕様 3.4）
				if(IsMacroBody || IsDirectiveLine) {
					if(IsDirectiveLine && Syntax.GetFieldChild(Id, ChildRole::Params) == Next) {
						Node.Facts.EditExtra().Boundaries.Edit().push_back({ Idx, BoundaryKind::NoInlineSpace });
						continue;
					}
					// ディレクティブの行にトークンとして残す行末コメント（解析用のマーカーで覆った物を除く）の前置区切は，原文のタブの数だけのタブか半角スペース１つ（整形仕様 8.1，8.5）
					if(
						const std::string_view Raw = std::string_view(SrcTree).substr(Sources[Next].Start, Sources[Next].End - Sources[Next].Start);
						(
							Raw.starts_with(CommentRepository::GetOpenerOf(CommentNotation::SlashLine)) ||
							Raw.starts_with(CommentRepository::GetOpenerOf(CommentNotation::Block))
						) && SrcTree.ClassifyComment(SrcTree.GetCommentSpans(), Sources[Next].Start, Sources[Next].End) == CommentKind::Trailing
					) {
						const size_t Tabs = TextEdit::SeparatorBefore(SrcTree, Reading, Sources[Next].Start).second;
						Node.Facts.EditExtra().Boundaries.Edit().push_back(
							{ Idx, BoundaryKind::Preserved, Tabs ? std::string(Tabs, '\t') : " ", PreservedSrc::MacroTokens }
						);
						continue;
					}
					if(IsMacroBody || Idx == 1 || Sources[Next].NodeIdx != NoNode && HasNextRole(Role::MacroBody)) {
						Node.Facts.EditExtra().Boundaries.Edit().push_back({ Idx, BoundaryKind::RequiredSpace });
						continue;
					}
				}
				// 条件コンパイルのバージョン制約の比較記号は，左辺を持たない前置の演算子
				if(Has(Role::HardLineDirective) && Rules.CmpOperators.contains(Syntax.GetLexemeOf(Prev))) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back({ Idx, BoundaryKind::NoInlineSpace });
					continue;
				}
				const uint32_t GapStart = OwnedEdges[Prev].second, GapEnd = OwnedEdges[Next].first;
				IsAfterControlError = IsAfterControlError || HasPrevRole(Role::Error) && Has(Role::Control);
				if(Reading.HasKeywordClosedBlocks && (HasPrevRole(Role::CommentNode) || HasNextRole(Role::CommentNode))) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back(
						{ Idx, BoundaryKind::Preserved, OriginalGap(GapStart, GapEnd, HasSynthetic), PreservedSrc::LiteralContent }
					);
					continue;
				}
				// エラー領域・読めなかったディレクティブの行の中と其れに接する境界，エラー領域に接する演算子の記号の外側の境界，エラーを含むノードの読み飛ばしたトークンを挟む境界，Go のエラーを含む子の後のトークンの前は原文の間隙を保つ
				// 文を終える隠れた `;` は，エラーを含むノードでも読み飛ばしたトークンでなく意味を持つ文境界（整形仕様 4.2.2，5.3.1）で，エラー領域に接する物だけが領域の保持に必要な境界と為る（整形仕様 5.4）
				// 文・宣言の並びの外でエラー領域の行を区切る改行も，領域の前後の境界として保つ（整形仕様 5.4）
				// エラーを含み `;` で終わらない構文の直後の区切だけの文は，其の構文が要する終端かを確定出来ない為，其の前の境界も保つ（整形仕様 5.4）
				if(
					Contexts[Id].IsInErrorZone || Contexts[Prev].IsInErrorZone && !Syntax.Nodes[Prev].Facts.IsCompleteErrorUnit ||
					Contexts[Id].IsInBrokenDecl && !Has(Role::StmtHost) ||
					!Rules.IsWhitespaceSemantic && !Contexts[Id].IsInClosedSyntax && !Has(Role::StmtHost) && !Has(Role::DeclSeq) &&
					!Contexts[Id].IsInQuotedText && !HasNextRole(Role::IndentedBody) && !(
						Has(Role::Control) && (
							Syntax.HasField(Next, ChildRole::Alternative) || Syntax.HasField(Next, ChildRole::Body) ||
							Syntax.HasField(Next, ChildRole::Consequence)
						)
					) && HasErrorLineBreak(GapStart, GapEnd) || Syntax.IsErrorFragment(Prev) || Syntax.IsErrorFragment(Next) ||
					HasErrorAt(Prev) && HasNextRole(Role::EmptyStmt) && Syntax.GetLastEdge(Prev).Char != ';' || IsAfterControlError ||
					Contexts[Prev].ErrorOperatorEdges & 2U || Contexts[Next].ErrorOperatorEdges & 1U || HasErrorAt(Id) && std::ranges::any_of(
						HiddenTokens(SrcTree, GapStart, GapEnd, Gaps),
						[&](const std::pair<uint32_t, uint32_t> &Range) -> bool {
							// 文を終える区切でない隠れたトークンか，エラー領域に接する文境界かの返戻
							return ClassifyHiddenText(SrcTree, Src, Node.Facts.TokenSpacing, Range) != HiddenTextKind::StmtEnd || IsErrorEdge(Prev, true) ||
							IsErrorEdge(Next, false);
						}
					) || Rules.HasAutomaticLineTerminator && HasErrorAt(Prev) && !Syntax.Nodes[Next].Kind.IsNamed()
				) {
					// 文・宣言を並べる親の外（１つの構文単位の内側）でエラー領域の後から文の並びでない子へ行を跨ぐ境界は，次の行の行頭の空白も原文の儘保つ（整形仕様 5.4）
					// 構文を閉じる括弧は保護領域の外のコードの為，行頭の空白を配置で付け直す
					// 準備が除いた行継続も其の位置へ戻す（整形仕様 5.4）
					std::string Gap = ErrorGap(GapStart, GapEnd);
					const bool IsContent = Contexts[Id].IsInErrorNode ||
					Node.Parent != NoNode && !Has(Role::StmtHost) && !Has(Role::DeclSeq) && !Syntax.Is(Next, Role::StmtHost) &&
					!HasNextRole(Role::ClosingBracketLead) && Syntax.IsErrorFragment(Prev) && Gap.find('\n') != std::string::npos;
					Node.Facts.EditExtra().Boundaries.Edit().push_back(
						{ Idx, BoundaryKind::Preserved, std::move(Gap), IsContent ? PreservedSrc::ErrorContent : PreservedSrc::ErrorBoundary }
					);
					continue;
				}
				// トークン列は空白の有無又は記号同士の密着だけを記録し，コメントもソース側では空白の区切として扱う
				// 解析用に補っただけの間隙は原文で密着した境界
				// リテラルの開きと同じ綴りの記号（Rust の生存期間・ラベルの `'`）は，後のトークンと離すとトークンの読みが変わる為に隣接を保つ（トークン間空白仕様 3.4）
				const bool IsGlued =
				GapEnd <= GapStart || !InsertedCounts.empty() && InsertedCounts[GapEnd] - InsertedCounts[GapStart] == GapEnd - GapStart;
				if(
					!Contexts[Id].IsInQuotedText && (
						Node.Facts.TokenSpacing == TokenSpacingMode::Whitespace || Node.Facts.TokenSpacing == TokenSpacingMode::Tokens &&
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
					Node.Facts.EditExtra().Boundaries.Edit().push_back({ Idx, IsGlued ? BoundaryKind::TokenGlued : BoundaryKind::TokenSpaced });
					continue;
				}
				// 原文で離れて居たトークンが，空白無で繋ぐと別のトークンへ融合する境界は必須の空白（トークン間空白仕様 1.2 の第３段階，整形仕様 2.1）
				// 後の子の次の兄弟が後の子へ原文で密着して居るか（整数の後の点の融合は其の後の字で決まる）
				const bool IsFollowerGlued =
				Idx + 1 < Node.Children.size() && OwnedEdges[Next].second >= OwnedEdges[Node.Children[Idx + 1]].first;
				if(!IsGlued && !Contexts[Id].IsInQuotedText && CanFuseAdjacentTokens(Syntax, Prev, Next, IsFollowerGlued)) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back({ Idx, BoundaryKind::RequiredSpace });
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
				// 埋込式を持つ文字列の本文の境界と C# の書式の後の境界（間隙が文字列の値）と，文法のトークンに無いテキストを挟む境界は，コメントを除いた原文の間隙を保つ
				// 宣言の終端との空の間隙は値の本文でない為，補間の本文の境界に含めない
				if(
					Contexts[Id].IsInQuotedText ||
					HasInterpolation && IsInterpolated[Id] && !(GapStart == GapEnd && Has(Role::TypedDecl) && Syntax.IsWord(Next, Word::StmtEnd)) &&
					(
						!IsInterpolatedCode ||
						(HasPrevRole(Role::StrInterpolation) || HasNextRole(Role::StrInterpolation)) && !HasPrevRole(Role::Block) &&
						!HasNextRole(Role::Block)
					) || HasPrevRole(Role::InterpolationFormat) || HasOpaqueHidden(SrcTree, Src, Node.Facts.TokenSpacing, GapStart, GapEnd, Gaps)
				) {
					std::string Gap = OriginalGap(GapStart, GapEnd, HasSynthetic);
					std::optional<std::string> Stripped = CommentFreeGap(SrcTree, Separated, GapStart, GapEnd, CommentRanges);
					std::string Preserved;
					if(Stripped && *Stripped != Gap) Preserved = std::move(*Stripped);
					else if(HasSynthetic && !Stripped) {
						// 合成グループの境界では，挿入したトークンを除く前の間隙と比較する既存の契約
						Preserved = Separated.BuildSeparatedText(SrcTree, GapStart, GapEnd);
						if(Preserved == Gap) Preserved = std::move(Gap);
					// 取得済の間隙を再使用し，解析用に挿入したトークンが未除去の時だけ原文へ戻す
					} else Preserved = HasSynthetic || Inserted.empty() ? std::move(Gap) : OriginalGap(GapStart, GapEnd);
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
				// ネストした型引数の閉じをシフトとして読ませない為の境界（原文で密着した閉じはパーサーが其の儘型引数と読んで居る）
				if(
					Contexts[Id].IsInShiftAmbiguousType && Has(Role::AngleBracketList) && HasNextRole(Role::GreaterThanToken) &&
					Syntax.IsTokenRole(LastLeaf[Prev], Role::GreaterThanToken) && GapStart < GapEnd
				) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back({ Idx, BoundaryKind::RequiredSpace });
					continue;
				}
				// 値の無い宣言は，コロンと終端の間の原文の空白を値として残す
				if(Has(Role::TypedDecl) && Has(Role::StyleLexeme) && HasPrevRole(Role::ColonToken) && HasNextRole(Role::StmtTerminatorToken)) {
					if(std::ranges::any_of(std::string_view(SrcTree).substr(GapStart, GapEnd - GapStart), IsCssWhitespace)) {
						Node.Facts.EditExtra().Boundaries.Edit().push_back({ Idx, BoundaryKind::RequiredSpace });
					}
					continue;
				}
				if(Has(Role::NameParts) || Has(Role::AnnotationParts) && !(HasPrevRole(Role::UserType) && HasNextRole(Role::UserType))) {
					// 名前とアノテーションの部品を同行で密着させる境界の記録
					Node.Facts.EditExtra().Boundaries.Edit().push_back({ Idx, BoundaryKind::NoInlineSpace });
					continue;
				}
				// マクロ規則の外側は通常の空白規則に委ね，内部のトークン列だけを保つ
				if(Has(Role::MacroRuleDef) || !ShouldPreserveAdjacency(Syntax, Id, Next)) continue;
				const bool IsGapEmpty = OriginalGap(GapStart, GapEnd, HasSynthetic).empty();
				// コメントを空白無で挟む境界（融合する境界と，演算子に接するコメントだけの隙間で其のコメントの端が演算子の読みに関わる物，整形仕様 5.3.3）と，空白無で接する境界と，其の他の境界の記録
				const BoundaryKind Kind = SeparatedBefore[FirstLeaf[Next]] || IsGapEmpty && !IsGlued && Syntax.IsSpacedInfixSeparator(Id, Idx) ?
				BoundaryKind::Separated :
				IsGapEmpty ? BoundaryKind::Glued : BoundaryKind::Spaced;
				Node.Facts.EditExtra().Boundaries.Edit().push_back({ Idx, Kind });
			}
			// 終端を後で補う値の無い宣言も，コロンの後の原文の空白を値として末尾の境界へ残す
			if(
				Has(Role::TypedDecl) && Has(Role::StyleLexeme) && !Node.Children.empty() &&
				Syntax.IsTokenRole(Node.Children.back(), Role::ColonToken)
			) {
				const std::string_view Text = SrcTree;
				if(const uint32_t After = OwnedEdges[Node.Children.back()].second; After < Text.size() && IsCssWhitespace(Text[After])) {
					Node.Facts.EditExtra().Boundaries.Edit().push_back(
						{ static_cast<uint32_t>(Node.Children.size()), BoundaryKind::RequiredSpace }
					);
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
	 * ドキュメントの表示境界の投影関数
	 * ノード数 V，子の総数 E，読むトークンの長さ B に対し O(V + E + B)
	 * @param SrcTree 解析済のドキュメント
	 * @param Syntax 表示の空白と逐語内容を記録する構文
	 * @param Sources ノードの原文の出所
	 * @param HasFilePreamble ファイル先頭のバイト列として読むか
	 * @return 後続の宣言を先頭の読取範囲へ入れない為に原文の儘保つ範囲の終わり（保つ範囲が無ければ０）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::invalid_argument 呼出先へ渡す投影の引数が契約を満たさない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	size_t SourceProjector::RecordMarkupFacts(
		const ::ParsedTree &SrcTree,
		SyntaxModel &Syntax,
		const std::vector<Origin> &Sources,
		const bool HasFilePreamble
	) {
		// 親から継承する空白保持・名前空間・XML の契約の文脈
		std::vector<uint8_t> Traits(Syntax.GetNodeCount()), Preserved(Syntax.GetNodeCount()), Xml(Syntax.GetNodeCount());
		std::vector<GrammarProfile::MarkupContext> Contexts(Syntax.GetNodeCount(), GrammarProfile::MarkupContext::Html);
		std::vector<NodeId> Parents(Syntax.GetNodeCount(), NoNode);
		std::vector<uint32_t> Rebuilds(Syntax.GetNodeCount(), UINT32_MAX);
		RewritePlan Plan;
		const GrammarProfile &Profile = SrcTree.GetProfile();
		const ReadingRules &Reading = Profile.GetReading();
		const KindDef *const OpenTag = Profile.FindKindWithRole(Role::StartTag);
		const KindDef *const CloseToken = Profile.FindKindWithRole(Role::GreaterThanToken);
		const std::string_view CloseSpelling = Profile.GetSymbolName(Profile.FindSymbolWithRole(Role::GreaterThanToken)); // トークンのノード名は其のテキスト
		bool HasUnresolvedDisplay = false; // 内容境界へ作用する表示規則を確定出来ないか
		size_t EncodingPrefixEnd = 0; // 後続の宣言を先頭の読取範囲へ入れない為に保持する境界
		std::vector<NodeId> SelfClosingVoids; // 閉じの記法を正規化する空要素の自己終了のタグ
		// 要素の特性と空白保持の継承
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			if(const NodeId OriginalParent = Syntax.GetParentOf(Id); OriginalParent != NoNode) {
				// 空要素が取り込んだ本文は，開始タグの後の兄弟として本来の親の文脈を継承する
				const NodeId Parent =
				Traits[OriginalParent] & GrammarProfile::Void && !Xml[OriginalParent] && Syntax.GetChild(OriginalParent, 0) != Id ?
				Parents[OriginalParent] :
				OriginalParent;
				Parents[Id] = Parent;
				Preserved[Id] = Preserved[Parent];
				Xml[Id] = Xml[Parent];
				Contexts[Id] = Contexts[Parent];
				if(Parent != OriginalParent) for(const NodeId Host : { OriginalParent, Parent }) if(Rebuilds[Host] == UINT32_MAX) {
					Rebuilds[Host] = static_cast<uint32_t>(Plan.Steps.size());
					Plan.Steps.push_back({ RewriteKind::RebuildChildren, Host });
				}
			}
			if(!Syntax.Is(Id, Role::MarkupContainer) || !Syntax.GetChildCount(Id)) continue;
			const NodeId Tag = Syntax.GetChild(Id, 0), Name = Syntax.GetNamedChild(Tag, 0);
			std::string Lower = Name == NoNode ? std::string() : Syntax.GetText(Name);
			ToLowerAscii(Lower);
			const GrammarProfile::MarkupContext Context = GrammarProfile::GetMarkupContext(Contexts[Id], Lower);
			Traits[Id] = GrammarProfile::GetMarkupTraits(Context, Lower);
			std::string Encoding;
			bool HasEncoding = false, HasCharset = false, HasContent = false, HasContentType = false, HasUnquotedTail = false;
			// 開始タグの後から終了タグの前迄の本文（終了タグを持たない要素は要素の終わり迄）
			const NodeId Last = Syntax.GetChild(Id, Syntax.GetChildCount(Id) - 1);
			const uint32_t ContentEnd = Last != Tag && Syntax.Is(Last, Role::MarkupClose) ? Sources[Last].Start : Sources[Id].End;
			HasUnresolvedDisplay = HasUnresolvedDisplay || GrammarProfile::HasMarkupDisplayRules(
				Context,
				Lower,
				std::string_view(SrcTree).substr(Sources[Tag].End, ContentEnd - Sources[Tag].End)
			);
			for(const NodeId Attribute : Syntax.GetChildrenOf(Tag)) {
				const NodeId AttributeName = Syntax.GetNamedChild(Attribute, 0);
				std::string Val = Syntax.GetText(Syntax.GetNamedChild(Attribute, 1));
				if(Syntax.IsTokenRole(Syntax.GetNextSibling(Attribute), Role::SelfClosingTagToken)) {
					HasUnquotedTail = !Val.empty() && Val.front() != '\'' && Val.front() != '"';
				}
				if(Val.size() > 1 && (Val.front() == '\'' || Val.front() == '"')) Val = Val.substr(1, Val.size() - 2);
				std::string NameText = Syntax.GetText(AttributeName);
				ToLowerAscii(NameText);
				HasCharset = HasCharset || NameText == Reading.EncodingCharsetAttribute;
				HasContent = HasContent || NameText == Reading.EncodingContentAttribute;
				HasContentType =
				HasContentType || NameText == Reading.EncodingPragmaAttribute && IsHtmlNameEqual(Val, Reading.EncodingPragmaVal);
				if(!HasEncoding && NameText == Reading.MarkupEncodingAttribute) {
					HasEncoding = true;
					if(const std::optional<std::string> Decoded = GrammarProfile::DecodeMarkupAttribute(Val)) Encoding = *Decoded;
				}
				if(Profile.ShouldPreserveMarkupWhitespace(NameText, Val)) Traits[Id] |= GrammarProfile::Preserve;
				HasUnresolvedDisplay = HasUnresolvedDisplay || Profile.HasMarkupDisplayOverride(Context, Lower, NameText, Val);
				HasUnresolvedDisplay = HasUnresolvedDisplay || GrammarProfile::HasMarkupDisplayRef(Context, Lower, NameText, Val);
				if(Syntax.IsWord(AttributeName, Word::NamespaceAttribute) && Val == Reading.NativeNamespaceVal) Xml[Id] = true; // HTML 表示の儘
			}
			// `content` 属性だけのメタデータはエンコーディングを宣言せず，先頭のバイト位置を固定する理由に為らない
			if(
				HasFilePreamble && Reading.HasMarkupEncodingPrescan && Lower == Reading.EncodingElementName &&
				Sources[Tag].End > Reading.EncodingPrescanBytes && (HasCharset || HasContent && HasContentType)
			) EncodingPrefixEnd = Reading.EncodingPrescanBytes;
			Contexts[Id] = GrammarProfile::GetMarkupChildContext(Context, Lower, Encoding);
			Preserved[Id] = Preserved[Id] || Traits[Id] & GrammarProfile::Preserve;
			// 空要素のタグの正規化の候補（原文の儘保つ先頭の範囲は要素の走査を終えて確定する）
			if(
				Context == GrammarProfile::MarkupContext::Html && !Xml[Id] &&
				Syntax.IsTokenRole(Syntax.GetChild(Tag, Syntax.GetChildCount(Tag) - 1), Role::SelfClosingTagToken)
			) {
				if(Traits[Id] & GrammarProfile::Void) SelfClosingVoids.push_back(Tag);
				// 通常の非空要素の自己終端の斜線は意味を持たず，引用符の無い属性値を終える区切が要る場合だけ空白を保持
				else {
					Syntax.Nodes[Tag].Facts.EditExtra().Boundaries.Edit().push_back(
						{ Syntax.GetChildCount(Tag) - 1, HasUnquotedTail ? BoundaryKind::RequiredSpace : BoundaryKind::NoInlineSpace }
					);
				}
			}
		}
		// 原文の儘保つ先頭の範囲の外の空要素のタグの正規化
		for(const NodeId Tag : SelfClosingVoids) {
			if(Sources[Tag].Start < EncodingPrefixEnd) continue;
			Syntax.Nodes[Tag].Kind = { OpenTag };
			SyntaxNode &Close = Syntax.Nodes[Syntax.GetChild(Tag, Syntax.GetChildCount(Tag) - 1)];
			Close.Kind = { CloseToken };
			Close.Lexeme = CloseSpelling;
		}
		// 移動元と移動先の子列の再構築
		// 原文順の１走査で移動元と移動先の子列を組み，全ての結付を同じ書換で復元する
		if(!Plan.Steps.empty()) {
			std::vector<NodeId> Pending { Syntax.GetRoot() };
			while(!Pending.empty()) {
				const NodeId Id = Pending.back();
				Pending.pop_back();
				if(const NodeId Parent = Parents[Id]; Parent != NoNode && Rebuilds[Parent] != UINT32_MAX) {
					Plan.Steps[Rebuilds[Parent]].EditInserted().Children.Add(
						{ {}, false, {}, Parent == Syntax.GetParentOf(Id) ? Syntax.GetNode(Id).Fields : 0, Id }
					);
				}
				const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
				Pending.insert(Pending.end(), Children.rbegin(), Children.rend());
			}
			Syntax.Apply(Plan);
		}
		// 未確定の表示規則の下では内容の間隙を値として保持し，タグ・属性・独立した所有領域は通常の工程で整形
		if(HasUnresolvedDisplay) for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) if(!Syntax.Is(Id, Role::EmbeddedCodeElement)) {
			Preserved[Id] = 1;
		}
		// 暗黙に閉じるブロックの要素と空要素が末尾に取り込んだ空白を親の表示境界へ帰属し，空要素は元の閉トークンの終わりを使う
		// 暗黙に閉じる行内の要素の末尾の空白は其の要素の本文に属し，後に行内の内容が続く場合だけ表示され得る為，要素の端の境界とする
		// 親の終端から継ぐ行内の続きと，後続の描画される兄弟を同じ走査で確定
		std::vector<uint8_t> HasInlineFollowing(Syntax.GetNodeCount());
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			bool HasFollowing = HasInlineFollowing[Id] && !(Traits[Id] & GrammarProfile::Block);
			for(const NodeId Child : Syntax.GetChildrenOf(Id) | std::views::reverse) {
				HasInlineFollowing[Child] = HasFollowing;
				if(
					Syntax.Is(Child, Role::MarkupOpen) || Syntax.Is(Child, Role::MarkupClose) || Syntax.Is(Child, Role::CommentNode) ||
					Traits[Child] & GrammarProfile::Hidden
				) continue;
				HasFollowing = !(Traits[Child] & GrammarProfile::Block);
			}
		}
		std::vector<uint32_t> Ends(Syntax.GetNodeCount());
		std::vector<uint8_t> HasInlineTail(Syntax.GetNodeCount()); // 暗黙に閉じる行内の要素で，末尾の空白を要素の端の境界とするか
		for(NodeId Id = Syntax.GetNodeCount(); Id--;) {
			const SyntaxNode &Node = Syntax.GetNode(Id);
			Ends[Id] = Sources[Id].End;
			if(!Syntax.Is(Id, Role::MarkupContainer) || Node.Children.empty()) continue;
			HasInlineTail[Id] = !Preserved[Id] && HasInlineFollowing[Id] && Node.Parent != NoNode &&
			!(Traits[Id] & (GrammarProfile::Void | GrammarProfile::Block)) && !Syntax.Is(Node.Children.back(), Role::MarkupClose);
			if((!Preserved[Id] || Traits[Id] & GrammarProfile::Void) && !HasInlineTail[Id]) Ends[Id] = Ends[Node.Children.back()];
		}
		// 子の境界を表示上の空白と構造上の区切へ変換
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			SyntaxNode &Node = Syntax.Nodes[Id];
			if(EncodingPrefixEnd && Sources[Id].Start < EncodingPrefixEnd) {
				// 先頭のバイト数を構成するトークンと内部の間隙を入力の事実として保つ
				Node.Facts.DoesPreserveQuoteForm = true;
				if(!Syntax.Is(Id, Role::MarkupContainer)) Node.Facts.Add(ConstraintKind::NoOptionalBreak);
				if(!Syntax.Is(Id, Role::MarkupContainer) && !Node.Children.empty()) {
					Node.Facts.EditExtra().Boundaries.Edit().clear();
					for(uint32_t Idx = 0; Idx <= Node.Children.size(); ++Idx) {
						const uint32_t From = Idx ? Sources[Node.Children[Idx - 1]].End : Sources[Id].Start;
						if(From >= EncodingPrefixEnd) break;
						const uint32_t To = Idx < Node.Children.size() ? Sources[Node.Children[Idx]].Start : Sources[Id].End;
						const std::string_view Gap =
						From < To ? std::string_view(SrcTree).substr(From, std::min<size_t>(To - From, EncodingPrefixEnd - From)) : std::string_view();
						Node.Facts.EditExtra().Boundaries.Edit().push_back(
							{ Idx, BoundaryKind::Preserved, std::string(Gap), PreservedSrc::LiteralContent }
						);
					}
				}
			}
			if(!Syntax.Is(Id, Role::MarkupContainer)) continue;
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
			std::optional<bool> IsHead;
			for(uint32_t Idx = (HasUnresolvedDisplay || EncodingPrefixEnd) && IsRoot ? 0 : 1; Idx <= Node.Children.size(); ++Idx) {
				while(NextErrorGap < ErrorGapCount && Node.Facts.GetExtra().Boundaries.GetView()[NextErrorGap].Before < Idx) ++NextErrorGap;
				const bool HasErrorGap = NextErrorGap < ErrorGapCount && Node.Facts.GetExtra().Boundaries.GetView()[NextErrorGap].Before == Idx;
				const NodeId Left = Idx ? Node.Children[Idx - 1] : NoNode, Right = Idx < Node.Children.size() ? Node.Children[Idx] : NoNode;
				const uint32_t From = Left != NoNode ? Ends[Left] : IsRoot && EncodingPrefixEnd ? 0 : Sources[Id].Start;
				const uint32_t To = Right == NoNode ? Ends[Id] : Sources[Right].Start;
				const std::string_view Gap = From < To ? std::string_view(SrcTree).substr(From, To - From) : std::string_view();
				if(
					Right == NoNode && From >= EncodingPrefixEnd && !HasInlineTail[Id] &&
					(!Preserved[Id] || Traits[Id] & GrammarProfile::Void || !HasUnresolvedDisplay && IsRoot || Syntax.Is(Left, Role::MarkupClose))
				) continue;
				if(
					const bool IsVerbatimGap = Preserved[Id] || Gap.find_first_of("\v\f") != std::string_view::npos;
					From < EncodingPrefixEnd || IsVerbatimGap
				) {
					const std::string_view KeptGap = From < EncodingPrefixEnd && !IsVerbatimGap ? Gap.substr(0, EncodingPrefixEnd - From) : Gap;
					SemanticBoundary Literal { Idx, BoundaryKind::Preserved, std::string(KeptGap), PreservedSrc::LiteralContent };
					// 値として保つ間隙はエラー領域の境界より優先し，同じ位置の保った境界を置き換える
					if(HasErrorGap) Node.Facts.EditExtra().Boundaries.Edit()[NextErrorGap] = std::move(Literal);
					else Node.Facts.EditExtra().Boundaries.Edit().push_back(std::move(Literal));
					continue;
				}
				if(HasErrorGap) continue;
				const bool IsEdge = Syntax.Is(Left, Role::MarkupOpen) || Syntax.Is(Right, Role::MarkupClose);
				const bool HasText = Syntax.Is(Left, Role::MarkupText) || Syntax.Is(Right, Role::MarkupText);
				const bool IsBlock = Traits[Left] & GrammarProfile::Block || Right != NoNode && Traits[Right] & GrammarProfile::Block;
				const bool IsHidden = Syntax.Is(Left, Role::CommentNode) || Syntax.Is(Right, Role::CommentNode);
				// 同じ要素の見出は境界毎に本文を作り直さず，最初の必要時だけ照会する
				if(!IsHead) IsHead = Syntax.IsWord(Syntax.GetNamedChild(Syntax.GetChild(Id, 0), 0), Word::MetadataElement);
				BoundaryKind Boundary = BoundaryKind::NoBreak;
				if(
					IsRoot && (IsBlock || IsHidden || Syntax.Is(Left, Role::MarkupDeclaration)) || !HasText && (IsBlock || *IsHead) && !IsEdge ||
					IsEdge && !(Traits[Id] & GrammarProfile::Void) && Traits[Id] & GrammarProfile::Block
				) Boundary = BoundaryKind::Separated;
				else if(IsEdge && !HasText && !Gap.empty() && Syntax.Is(Left, Role::MarkupOpen) && Syntax.Is(Right, Role::MarkupClose)) {
					Boundary = BoundaryKind::RequiredSpace;
				} else if(HasText || IsEdge && Traits[Id] & GrammarProfile::Void || Right == NoNode) {
					Boundary = Gap.empty() ? BoundaryKind::NoBreak : BoundaryKind::RequiredSpace;
				} else if(IsEdge) {
					// 描画される行内のコンテナーの端の空白は外の行内の内容との間に表示され得る為，内側の子がブロックでなければ有無を保つ（トークン間空白仕様 3.2）
					const NodeId Inner = Syntax.Is(Left, Role::MarkupOpen) ? Right : Left;
					Boundary = *IsHead || Traits[Id] & GrammarProfile::Hidden || Traits[Inner] & GrammarProfile::Block ?
					BoundaryKind::Separated :
					Gap.empty() ? BoundaryKind::NoBreak : BoundaryKind::Spaced;
				} else if(!IsHidden && !Gap.empty()) Boundary = BoundaryKind::Spaced;
				else if(IsHidden) {
					// コメントを越えた最寄の子（コメントだけが続く端はコンテナーの端）
					uint32_t Prev = Idx - 1, Next = Idx;
					while(Prev && Syntax.Is(Node.Children[Prev], Role::CommentNode)) --Prev;
					while(Next + 1 < Node.Children.size() && Syntax.Is(Node.Children[Next], Role::CommentNode)) ++Next;
					// 行内の内容に接するか（ブロックでないコンテナーの端は外の行内の内容へ続き得る）
					// 両側が行内の内容なら表示される空白の有無を保ち，ブロックの端・行を区切る要素に接する境界は空白に依らず表示されない区切とする（トークン間空白仕様 3.2）
					if(
						const auto IsInlineSide = [&](const NodeId Side) -> bool {
							// コンテナーの端はコンテナーがブロックでない事，其の他は行を区切る要素とコメントでない事の返戻
							return Syntax.Is(Side, Role::CommentNode) || Syntax.Is(Side, Role::MarkupOpen) || Syntax.Is(Side, Role::MarkupClose) ?
							!(Traits[Id] & GrammarProfile::Block) :
							!(Traits[Side] & GrammarProfile::Block);
						}; !IsInlineSide(Node.Children[Prev]) || !IsInlineSide(Node.Children[Next])
					) Boundary = BoundaryKind::Separated;
					else if(!Gap.empty()) Boundary = BoundaryKind::Spaced;
				}
				Node.Facts.EditExtra().Boundaries.Edit().push_back({ Idx, Boundary });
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
		// 原文の儘保つ先頭の範囲の終わりの返戻
		return EncodingPrefixEnd;
	}

	/**
	 * 子の所有領域と３経路の投影関数
	 * 所有領域を持つ原文ノードと投影済のアンカーとの対応は此の段だけで決める
	 * 投影元のノード数 V，所有領域数 C に対し O(V + C)，所有領域と経路が共に空なら O(1)
	 * @param SrcTree 解析済のドキュメント（子のコードだけの領域を持つ）
	 * @param Sources ノードの原文の出所
	 * @param RecordedNodes 投影の記録順のパーサーノード
	 * @param ExtraNodes 記録と異なる投影ノード
	 * @param Owned 子が渡したコードとコメントの所有経路
	 * @param PrefixEnd 原文の儘保つ先頭の範囲の終わり（此の範囲で始まる埋込は子の出力を使わず原文の儘保つ）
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
		const size_t PrefixEnd,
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
			// 原文の儘保つ先頭の範囲で始まる中身は，子の出力へ置き換えずに原文のテキストを保つ
			if(Sources[Id].Start < PrefixEnd) {
				Children.erase(Found);
				continue;
			}
			const OwnedInputRoutes::Child &Child = *Found->second;
			// 子のコードの共有と零幅の所有境界の保持（コードの無い領域も境界を保持）
			Syntax.Nodes[Id].Lexeme.clear();
			Syntax.Regions.push_back(std::move(Region));
			Syntax.RegionSyntaxes.push_back(Child.Syntax);
			Syntax.Nodes[Id].Facts.EditExtra().RegionIdx = static_cast<uint32_t>(Syntax.Regions.size());
			Result.Comments.OwnedChildren.emplace(Id, CommentRepository::OwnedComments{ Child.Ordinal, Child.Comments });
			Children.erase(Found);
		}
		if(!Children.empty()) throw FormatLimitExceeded("embedded input has no projected owner", FailureReason::FormatterDefect);
		// 終了
		return;
	}

	/**
	 * 閉括弧の内側へ読まれた逐語本文の結付の復元関数
	 * 本文から最初の閉トークン迄に別のトークンが無ければ，閉じの後にトークンが続いても開始を含む文（語で閉じるブロックの見出の中の物は其の見出の部品）の後へ移す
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
			bool IsMovable; // 此の逐語本文が，閉じ迄のトークンの条件を満たすか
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
		// 括弧を持つ親毎の，部分木の中の最初の開始の位置（括弧を持たない親は値無）を親毎に１度だけ求める（整形仕様 10.2）
		constexpr uint32_t NoStart = std::numeric_limits<uint32_t>::max();
		std::unordered_map<NodeId, std::optional<uint32_t>> FirstStarts;
		// 親毎の，各子から本文を飛ばした最初の子の位置（子の数なら無い）を親毎に１度だけ求める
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
				std::vector<NodeId> Pending { Brackets };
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
				// 文の並びの中の文の後，又は語で閉じるブロックの見出の部品の後（閉括弧を同じ行に書いた時にパーサーが置く所）
				if(Syntax.Is(Parent, Role::StmtSeq) || Syntax.Is(Parent, Role::StmtHost) || Syntax.Is(Parent, Role::KeywordBlock)) {
					Stmt = Within;
					Sequence = Parent;
					break;
				}
				// 最初の閉じ迄に別のトークンが無いかを確かめ，閉じより後の式のトークンは許す（本文を飛ばした最初の子が閉じか）
				if(HasClearCloser && !HasCloser) {
					const std::span<const NodeId> Children = Syntax.GetChildrenOf(Parent);
					const std::pair<std::unordered_map<NodeId, std::vector<uint32_t>>::iterator, bool> Skips = FirstNonBodies.try_emplace(Parent);
					std::vector<uint32_t> &Next = Skips.first->second;
					if(Skips.second) {
						Next.resize(Children.size() + 1);
						Next[Children.size()] = static_cast<uint32_t>(Children.size());
						for(size_t Idx = Children.size(); Idx--;) {
							Next[Idx] = Syntax.Is(Children[Idx], Role::DeferredLiteralBody) ? Next[Idx + 1] : static_cast<uint32_t>(Idx);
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
			Candidates.push_back({ Body, Stmt, Sequence, HasClearCloser && HasCloser });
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
			RewriteStep Assemble { RewriteKind::RebuildChildren, Sequence };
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
				for(const NodeId Body : *Pending) Rebuilt.Children.Add({ {}, false, {}, 0, Body });
				Pending = nullptr;
				// 終了
				return;
			};
			for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
				const NodeId Child = Children[Idx];
				if(Pending && !Syntax.Is(Child, Role::DeferredLiteralBody)) Flush();
				CopyBoundaries(Idx);
				Rebuilt.Children.Add({ {}, false, {}, Syntax.GetNode(Child).Fields, Child });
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
	 * 閉タグが終える空の本体を明示し，後続の地の文と文を外へ戻す
	 * 開いた条件分岐に続く枝は最も近い未完の分岐へ結ぶ
	 * ノードの訪問数 N，子と祖先の総走査量 A，書換の総費用 R に対し O(N + A + R)
	 * @param Syntax 投影した構文
	 * @param Reading 入力の読取規則
	 * @throws FormatLimitExceeded 枝・本体の書換の生成形式・前提が不正な場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SourceProjector::RebindEmbeddedBranches(SyntaxModel &Syntax, const ReadingRules &Reading) {
		// 閉タグで終わる本体の明示
		constexpr uint64_t BodyField = uint64_t{ 1 } << static_cast<uint8_t>(ChildRole::Body);
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			if(
				!Syntax.Is(Id, Role::BodyOwner) && !Syntax.Is(Id, Role::If) && !Syntax.Is(Id, Role::ElseIfClause) ||
				Syntax.HasTokenRoleChild(Id, Role::ColonToken)
			) continue;
			// フィールドを持たない単一文本体は，後に終端のトークンが無い最後の文から補完
			NodeId Body = Syntax.GetFieldChild(Id, ChildRole::Body);
			if(Body == NoNode) {
				Body = Syntax.GetLastNamedChild(Id);
				if(Body == NoNode || Syntax.GetChild(Id, Syntax.GetChildCount(Id) - 1) != Body) continue;
				Syntax.Nodes[Body].Fields |= BodyField;
			}
			NodeId Boundary = NoNode;
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
				if(Child == Body) break;
				if(Syntax.Is(Child, Role::CodeBoundary)) {
					Boundary = Child;
					break;
				}
			}
			if(Boundary == NoNode || Body == NoNode) continue;
			NodeId Owner = Id;
			while(Syntax.Is(Owner, Role::ElseClause) || Syntax.Is(Owner, Role::ElseIfClause) || Syntax.HasField(Owner, ChildRole::Body)) {
				Owner = Syntax.GetParentOf(Owner);
			}
			const NodeId Parent = Syntax.GetParentOf(Owner);
			if(Parent == NoNode) continue;
			// 本体の移動と空の文の挿入
			RewritePlan Plan;
			for(const NodeId Child : { Boundary, Body }) {
				RewriteStep Move { RewriteKind::Move, Child };
				Move.Dst = Parent;
				Move.Idx = Syntax.GetNode(Owner).Idx + (Child == Boundary ? 1 : 2);
				Move.EditExtra().DstFields = 0;
				Plan.Steps.push_back(std::move(Move));
			}
			RewriteStep Empty { RewriteKind::Insert, Id };
			Empty.Dst = Id;
			Empty.Idx = Syntax.GetNode(Boundary).Idx;
			Empty.EditInserted() =
			{ {}, true, { { std::string(Syntax.GetRules().GetSpelling(Word::StmtEnd)) } }, BodyField, NoNode, {}, Reading.EmptyStmtDef };
			Plan.Steps.push_back(std::move(Empty));
			Syntax.Apply(Plan);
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
		for(std::vector<std::pair<NodeId, bool>> Pending { { Syntax.GetRoot(), false } }; !Pending.empty();) {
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
				RewriteStep Move { RewriteKind::Move, Branch };
				Move.Dst = Target;
				Move.Idx = Syntax.GetChildCount(Target);
				RewritePlan Plan;
				Plan.Steps.push_back(std::move(Move));
				Syntax.Apply(Plan);
			}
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
		struct Part {
			// 組替前の二項式の部品
			NodeId Id; // 元のノード
			int Prec; // 演算子の優先順位（被演算子は０）
			uint64_t LeftFields; // 左の被演算子へ渡すフィールド
			uint64_t RightFields; // 右の被演算子へ渡すフィールド
		}; // 連鎖の演算子又は分割しない被演算子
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
				if(!Prec) Parts.push_back({ Id, 0, 0, 0 });
				else if(IsOperator) Parts.push_back({ Id, Prec, Syntax.Nodes[Node.Children[0]].Fields, Syntax.Nodes[Node.Children[2]].Fields });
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
	 * tree-sitter-swift は，式の後の呼出・添字・後置の演算子を，加減・乗除・前置の式全体へ結び付ける
	 * `a + g()` を `(a + g)()` と読む誤りを，後置の式を最も右の被演算子へ結び直して正す
	 * トークンの順は保ち，ノードの親子関係とフィールドだけを組み替える
	 * ノード数 N と組替の回数 K に対し O(N + K)
	 * @param Syntax 構文事実を記録した構文モデル
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	void SourceProjector::RebindSwiftPostfix(SyntaxModel &Syntax) {
		// 子を親より先に並べたノードの順（内側の組替の後に外側を組み替える）
		std::vector<NodeId> Order, Stack { Syntax.Root };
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
				// 誤読の形でない後置の式の終了
				if(
					!Syntax.Is(Left, Role::PostfixBindingOperand) || Syntax.Nodes[Left].Children.size() < 2 ||
					Syntax.Nodes[*Post].Facts.Has(ConstraintKind::ContainsError)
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
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
				const BindingSyntax Part = Syntax.GetBindingSyntax(Child);
				if(Part == BindingSyntax::Block) Syntax.Nodes[Child].Fields |= Syntax.GetFieldBit(ChildRole::Body);
				if(Syntax.IsBindingFunction(Id) && (Part == BindingSyntax::Params || Part == BindingSyntax::Param)) {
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
		// 比較する名前の役割だけを収集し，名前の場に在る複合式・型の接尾部分木は対象にしない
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
		struct MemberContext {
			// 訪問する構文と継承する捕捉・受手の文脈
			NodeId Node = NoNode; // 訪問する構文
			NodeId Owner = NoNode; // メンバーを所有する型
			bool IsInHandler = false; // 捕捉条件の内側か
			bool IsInTypeBody = false; // 型の受手を確認出来る本体か
		};
		std::vector<MemberContext> Pending { { .Node = Syntax.GetRoot() } };
		while(!Pending.empty()) {
			const MemberContext Entry = Pending.back();
			const NodeId Node = Entry.Node;
			Pending.pop_back();
			const bool IsInHandler = Entry.IsInHandler || Syntax.IsAny(Node, { Role::CatchClause, Role::RescueSection });
			// 呼出効果は入力の段階で事実へ投影する
			if(Mode == MemberFactMode::Input) Flow.RecordFacts(Node, IsInHandler);
			bool HasReceiver = Entry.IsInTypeBody;
			NodeId Owner = Syntax.Is(Node, Role::MemberOwner) ? Node : Entry.Owner;
			if(Syntax.HasField(Node, ChildRole::Body) && Syntax.Is(Syntax.GetParentOf(Node), Role::FunctionScope)) Owner = NoNode;
			if(Syntax.IsAny(Node, { Role::FunctionScope, Role::MemberOwner })) HasReceiver = false;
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
			for(const Role Item : { Role::DeclSeq, Role::DocHostSeq, Role::StmtHost, Role::StmtSeq }) {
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
		ProjectionResult Result { SyntaxModel(Profile.GetRules(), Profile.GetChildRoleMask()), CommentRepository(), {} };
		// モジュールと古典スクリプトを分ける文法では，入力側で確定したモジュールの読みと CommonJS の入力から最上位の束縛の共有を確定する（整形仕様 3.1）
		if(!Rules.ScriptAwaitStandIn.empty()) {
			Result.Syntax.HasPrivateTopBindings =
			SrcTree.IsModuleReading.value_or(Rules.SrcGoal == Lang::SrcGoal::Module) || Rules.IsCommonJs;
		}
		SyntaxModel &Syntax = Result.Syntax;
		// 投影するノードと其の親・子の役割
		struct Frame {
			TSNode Node; // パーサーのノード（隠れたトークンは空）
			NodeId Parent; // 投影済の親
			uint64_t Fields; // 親の中の子の役割の集合
			std::pair<uint32_t, uint32_t> Hidden {}; // 隠れたトークンの原文の範囲
			TSNode ParentNode {}; // パーサーの親のノード（深さに比例する親の探索を避ける）
			std::vector<TSNode> Groups {}; // 投影せずに内側の子へ紐付を渡す解析用の括弧のラッパー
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
		struct ArgScope {
			// 文字列化する実引数と反復の位置
			const ::ParsedTree::StringizingArgs *Args; // 此の呼出で文字列化される仮引数（閉じの処理で参照を終える）
			uint32_t Argument = 0; // プリプロセッサーが読む実引数の番号
			size_t Param = 0; // 昇順の仮引数の位置
			uint32_t Depth = 0; // 丸括弧の深さ（角括弧・波括弧・山括弧は区切を隠さない）
			bool ShouldInheritWhitespace = false; // 外側の実引数の空白も観測されるか
		};
		std::vector<ArgScope> Arguments;
		// 原文順の投影と同じ向きに進む，宣言のマクロの復元位置
		const std::vector<LexemeRestoration> &LexemeRestorations = SrcTree.GetLexemeRestorations();
		size_t MacroRestorationIdx = 0;
		// 昇順の対象を現在の実引数迄進め，外側から引き継いだ観測も含める
		const auto IsSelectedArgument = [&](ArgScope &Scope, const bool IsComma) -> bool {
			// 選択する実引数の位置の更新
			while(Scope.Param < Scope.Args->Params.size() && Scope.Args->Params[Scope.Param] < Scope.Argument) ++Scope.Param;
			// 固定の実引数の区切は其の実引数の内容に含めない事の返戻
			return Scope.ShouldInheritWhitespace || Scope.Argument >= Scope.Args->VariadicFrom ||
			!IsComma && Scope.Param < Scope.Args->Params.size() && Scope.Args->Params[Scope.Param] == Scope.Argument;
		};
		// 実引数のトークンを投影する同じ前順の走査で区切を読み，構文木の要素数で実引数を数えない
		const auto ReadArgument = [&](const KindDef &Kind) -> TokenSpacingMode {
			// 実引数の空白の観測状態の取得
			ArgScope &Scope = Arguments.back();
			const bool IsOpen = !Kind.IsNamed && Kind.Roles.test(static_cast<size_t>(Role::OpeningParenToken));
			const bool IsClose = !Kind.IsNamed && Kind.Roles.test(static_cast<size_t>(Role::ClosingParenToken));
			const bool IsComma = !Kind.IsNamed && Kind.Roles.test(static_cast<size_t>(Role::CommaToken)) && Scope.Depth == 1;
			const bool IsEdge = IsOpen && !Scope.Depth || IsClose && Scope.Depth == 1;
			const bool ShouldKeepWhitespace = Scope.ShouldInheritWhitespace || !IsEdge && IsSelectedArgument(Scope, IsComma);
			if(IsOpen) {
				if(Scope.Depth == UINT32_MAX) throw std::length_error("macro argument nesting exceeds its range");
				++Scope.Depth;
			} else if(IsClose && Scope.Depth) --Scope.Depth;
			else if(IsComma) {
				if(Scope.Argument == UINT32_MAX) throw std::length_error("macro argument count exceeds its range");
				++Scope.Argument;
			}
			if(IsClose && !Scope.Depth) Arguments.pop_back();
			// 外側の括弧と固定の実引数の区切を保持範囲に含めないモードの返戻
			return ShouldKeepWhitespace ? TokenSpacingMode::Whitespace : TokenSpacingMode::Tokens;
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
		[&Separated, &Result](const TSNode Node, const NodeId Parent, const NodeId Owner, const NodeId Prev, const bool IsSubtree)
		-> void {
			// 部分木の投影位置の移譲
			const auto Transfer = [&](const TSNode Sub) -> void {
				// 部分木に属するコメントの移管
				for(const std::vector<CommentRecord> *const Attached : { &Separated.GetLeading(Sub), &Separated.GetTrailing(Sub) }) {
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
		GapExclusions Gaps { SrcTree.CollectCommentRanges(BodyEnd), {} };
		std::vector<uint8_t> SyntheticAt(SrcTree.size() + 1);
		for(const std::pair<uint32_t, uint32_t> &Group : SrcTree.GetSyntheticGroups()) {
			SyntheticAt[Group.first] = true;
			SyntheticAt[Group.second] = true;
		}
		for(const LexemeRestoration &Restoration : SrcTree.GetLexemeRestorations()) {
			if(!Restoration.HasKindRestoration || !Restoration.Original.empty()) continue;
			std::fill(SyntheticAt.begin() + Restoration.Start, SyntheticAt.begin() + Restoration.End, true);
		}
		for(size_t Pos = 0; Pos < SyntheticAt.size(); ++Pos) if(SyntheticAt[Pos]) {
			Gaps.SyntheticPositions.push_back(static_cast<uint32_t>(Pos));
		}
		const std::vector<std::pair<uint32_t, uint32_t>> &CommentRanges = Gaps.CommentRanges;
		const std::vector<std::pair<uint32_t, uint32_t>> EmptyComments;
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
		// テキストを保つ領域のテキストの中のコメントの範囲から，本文の物理改行とコードの改行・行数を分ける
		const auto RecordKept = [&SrcTree, &Separated, &CommentRanges, &InputComments, &Result, &ReadCode, &Input](
			const uint32_t Start,
			const uint32_t End,
			const NodeId Id
		) -> void {
			// 逐語領域のテキストの取得
			const std::string_view Lexeme = Result.Syntax.Nodes[Id].Lexeme;
			if(Result.Syntax.Is(Id, Role::Error)) {
				const uint32_t From = SrcTree.OffsetInInput(Start), To = SrcTree.OffsetInInput(End);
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
				// アンカーへ紐付けてテキストから除いたコメントの読飛
				if(Separated.IsSeparatedAt(It->first)) continue;
				std::string Decoded;
				std::string_view Body = std::string_view(SrcTree).substr(It->first, It->second - It->first);
				if(SrcTree.HasCodeTextDecoding()) {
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
		std::vector<uint8_t> SeparatedBefore;
		// 投影するノードの数はパーサーのノードの数に概ね等しい為，伸長の度の再確保を避ける（ノード表は `deque` の為に予約を持たない）
		const TSNode RootNode = SrcTree.GetRoot();
		const bool HasTreeError = SrcTree.HasError(RootNode);
		const uint32_t DescendantCount = ts_node_descendant_count(RootNode);
		Syntax.IsRemoved.reserve(DescendantCount);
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
		SeparatedBefore.reserve(Sources.capacity());
		bool IsSeparatorPending = false;
		std::vector<Frame> Stack { { RootNode, NoNode, 0 } }, Children;
		SrcTree.RecordNodeRelations();
		Stack.front().Relation = 0;
		Stack.front().IsInVerbatim = TreeReading.HasCommentDocContent || SrcTree.Syntax.Comments->Nodes.empty();
		std::span<const ParsedChild> ParsedChildren;
		std::vector<uint8_t> ConsumedGroups(SrcTree.GetSyntheticGroups().size());
		// 原文で保護する領域の解析用の囲みは，原文への復元で処理し通常の投影へ渡さない
		size_t ProtectedRange = 0;
		if(!Input.ProtectedRanges.empty()) for(size_t Idx = 0; Idx < ConsumedGroups.size(); ++Idx) {
			const std::pair<uint32_t, uint32_t> &Group = SrcTree.GetSyntheticGroups()[Idx];
			while(ProtectedRange < Input.ProtectedRanges.size() && Input.ProtectedRanges[ProtectedRange].second <= Group.first) {
				++ProtectedRange;
			}
			ConsumedGroups[Idx] =
			ProtectedRange < Input.ProtectedRanges.size() && Input.ProtectedRanges[ProtectedRange].first <= Group.first &&
			Group.second < Input.ProtectedRanges[ProtectedRange].second;
		}
		const size_t HaltedStart = SrcTree.GetHaltedDataStart();
		bool HasProjectedData = false;
		const uint32_t CodeEnd = static_cast<uint32_t>(HaltedStart == std::string::npos ? SrcTree.size() : HaltedStart);
		const bool HasOuterTail = BodyEnd < CodeEnd;
		// CSS の宣言の値の語の記号
		// 名前付実引数と共有するキー値の要素の定義
		const TSSymbol PlainVal = Profile.FindSymbolWithRole(Role::UnitText), ColonPair = Profile.FindSymbolWithRole(Role::Arg);
		// 解析用の配列の宣言子から戻す，幅を指定する宣言子の定義
		const TSSymbol SizedDeclarator = Profile.FindSymbolWithRole(Role::SizedDeclarator);
		// 値の補間の解析用の囲みを本来の構文種別へ戻す定義
		const TSSymbol Interpolation =
		TreeReading.ValueInterpolationOpen.empty() ? 0 : Profile.FindSymbolWithRole(Role::StrInterpolation);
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
			Roles.test(static_cast<size_t>(Role::PreprocNode)) || HasUrlArgs && SrcTree.IsCssUrlArgs(Node) ||
			SrcTree.IsProtectedError(Node) || ts_node_child_count(Node) &&
			GetStructuralVerbatim(SrcTree, Node, Roles, SrcTree.GetChildrenOf(Node), Input.HasFilePreamble).value_or(false);
		};
		// 投影の記録順のノードの記録と，同じ訪問での分離検査
		const auto RecordNode =
		[&](const TSNode Node, const ParsedChild &Record, const TSSymbol Symbol, const bool IsInVerbatim) -> void {
			// 投影するノードと分離した範囲の記録
			const bool IsComment =
			!ts_node_is_null(Node) && SrcTree.GetProfile().GetKindOf(Symbol).Roles.test(static_cast<size_t>(Role::Comment));
			if(!IsInVerbatim && IsComment && !Separated.IsSeparatedComment(SrcTree, Node) && SrcTree.GetStart(Node) < BodyEnd) {
				throw FormatLimitExceeded("comment nodes reach the core passes", FailureReason::FormatterDefect);
			}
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
			Descendants.push_back({ Direct, 0, IsInVerbatim || IsVerbatimCommentHost(Record.Node, Record.Symbol) });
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
					Descendants.push_back({ Nested, 0, IsExcluded });
				}
			}
			// 終了
			return;
		};
		// 外側へ広げた保護ノードの識別
		std::unordered_map<const void *, std::pair<uint32_t, uint32_t>> ProtectedErrors;
		for(size_t Idx = 0; Idx < Input.ProtectedErrors.size(); ++Idx) {
			ProtectedErrors.emplace(Input.ProtectedErrors[Idx].id, Input.ProtectedRanges[Idx]);
		}
		std::vector<size_t> UnitPending; // 部分木の未訪問のノードの作業列（呼出毎に使い回す）
		// 保護する単位の右端を確定出来ないか（最後の葉がパーサーの補ったトークンか，条件分岐に属さない条件コンパイルの指示のトークンを含み，後の枝・構文が其の単位の続きを担い得る，整形仕様 5.4）
		// 単位の部分木のノード数 V に対し O(V)
		const auto IsUnsettledUnit = [&SrcTree, &UnitPending](const size_t Unit) -> bool {
			// 最後の葉の探索（親子表の子列を辿る）
			size_t Leaf = Unit;
			for(std::span<const ParsedChild> Parts = SrcTree.GetChildrenAt(Leaf); !Parts.empty(); Parts = SrcTree.GetChildrenAt(Leaf)) {
				Leaf = Parts.back().Relation;
			}
			// 最後の葉が欠落した単位の返戻
			if(SrcTree.GetNodeAt(Leaf).IsMissing) return true;
			// 条件分岐の外の条件コンパイルの指示のトークンの探索
			UnitPending.assign(1, Unit);
			while(!UnitPending.empty()) {
				const size_t Node = UnitPending.back();
				UnitPending.pop_back();
				const bool IsBranch = SrcTree.Is(SrcTree.GetNodeAt(Node).Node, Role::PreprocBranch);
				for(const ParsedChild &Part : SrcTree.GetChildrenAt(Node)) {
					// 条件分岐の外の指示のトークンを含む単位の返戻
					if(!IsBranch && (SrcTree.Is(Part.Node, Role::PreprocDirectiveOpen) || SrcTree.Is(Part.Node, Role::PreprocDirectiveClose))) {
						return true;
					}
					UnitPending.push_back(Part.Relation);
				}
			}
			// 右端を確定出来る事の返戻
			return false;
		};
		// 投影しない最上位の子と開いた包みの各ノードを，其のコメントを移す保護本文の開始位置毎に控える
		std::unordered_map<uint32_t, std::vector<TSNode>> GapCommentHosts;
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
				// 本体の外の地の文の中のトークンの読飛
				if(HasOuterTail && Start >= BodyEnd && ts_node_eq(Top.ParentNode, RootNode)) continue;
				const std::string_view Text = std::string_view(SrcTree).substr(Start, End - Start);
				const TSSymbol Symbol = Profile.GetTokenSymbol(Text);
				SyntaxNode Hidden(&Syntax.Nodes.get_allocator().Storage->Ranges);
				Hidden.Kind = {
					Top.IsProtectedGap ?
					&Profile.GetKindOf(std::numeric_limits<TSSymbol>::max()) :
					Symbol ? &Profile.GetKindOf(Symbol) : GetHiddenLexemeKind(SrcTree, Top.ParentNode)
				};
				if(Top.IsProtectedGap) {
					Hidden.Facts.IsCompleteErrorUnit = HasCompleteErrorUnit(SrcTree, Top.Symbol, Top.ParentNode) &&
					(Top.GapTail == std::string::npos || !IsUnsettledUnit(Top.GapTail));
					Hidden.Facts.Add(ConstraintKind::ContainsError);
					Hidden.Facts.Add(ConstraintKind::Verbatim);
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
				RecordOrigin({ NoNode, Start, End });
				SeparatedBefore.push_back(IsSeparatorPending);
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
				if(!Top.IsUnprojectedShell) RecordDescendants(TopRecord);
				continue;
			}
			// 最上位の確定した構文単位の間を，不透明な本文として投影する
			if(Top.Parent == NoNode && !Input.IndependentUnits.empty()) {
				SyntaxNode Root(&Syntax.Nodes.get_allocator().Storage->Ranges);
				Root.Kind = { SrcTree.IsError(Top.Node) ? &GetProtectionRootKind() : &Profile.GetKindOf(Top.Symbol) };
				Root.Facts.Add(ConstraintKind::ContainsError);
				const NodeId Id = Syntax.AddNode(std::move(Root));
				Syntax.Root = Id;
				RecordOrigin({ static_cast<uint32_t>(RecordedIdx), 0, static_cast<uint32_t>(SrcTree.GetCodeText().size()) });
				SeparatedBefore.push_back(false);
				MoveAttached(Top.Node, Id, NoNode, NoNode, false);
				Children.clear();
				size_t Unit = 0, Range = 0, TailRange = 0;
				std::vector<uint32_t> GapTailEnds(Input.ProtectedRanges.size(), 0); // 保護本文毎の最後に終わる子の終わり
				std::vector<size_t> GapTails(Input.ProtectedRanges.size(), std::string::npos); // 保護本文毎の最後に終わる子の親子表の記録番号
				for(size_t Idx = 0; Idx < Input.ProtectionSequence.size(); ++Idx) {
					const ParsedChild &Child = SrcTree.GetNodeAt(Input.ProtectionSequence[Idx]);
					const bool IsIndependent = Unit < Input.IndependentUnits.size() && Child.Node.id == Input.IndependentUnits[Unit].id;
					if(IsIndependent) {
						while(Range < Input.ProtectedRanges.size() && Input.ProtectedRanges[Range].second <= Child.GetStart()) {
							Children.push_back({ TSNode{}, Id, 0, Input.ProtectedRanges[Range], Top.Node });
							Children.back().TrailSymbol = Input.ProtectedTrailSymbols[Range];
							Children.back().GapTail = GapTails[Range];
							Children.back().Symbol = Input.ProtectedSymbols[Range++];
							Children.back().IsProtectedGap = true;
						}
						++Unit;
					} else if(!Input.ProtectionShells[Idx]) {
						// 子を別に並べた包みは其の子で判定し，部分木を重ねて辿らない
						while(TailRange < Input.ProtectedRanges.size() && Input.ProtectedRanges[TailRange].second <= Child.GetStart()) ++TailRange;
						if(TailRange < Input.ProtectedRanges.size() && Child.End >= GapTailEnds[TailRange]) {
							GapTailEnds[TailRange] = Child.End;
							GapTails[TailRange] = Child.Relation;
						}
					}
					// 開いたラッパーの子は最上位へ並べ，元の親の場を引き継がない
					const bool IsRootChild = !SrcTree.Syntax.Relations->Parents.Records[Child.Relation].Parent;
					Children.push_back({ Child.Node, Id, IsRootChild ? Child.Fields : 0, {}, Top.Node });
					Children.back().Relation = Child.Relation;
					Children.back().IsUnprojected = !IsIndependent;
					Children.back().IsUnprojectedShell = static_cast<bool>(Input.ProtectionShells[Idx]);
					Children.back().IsInVerbatim = Top.IsInVerbatim || !IsIndependent;
				}
				while(Range < Input.ProtectedRanges.size()) {
					Children.push_back({ TSNode{}, Id, 0, Input.ProtectedRanges[Range], Top.Node });
					Children.back().TrailSymbol = Input.ProtectedTrailSymbols[Range];
					Children.back().GapTail = GapTails[Range];
					Children.back().Symbol = Input.ProtectedSymbols[Range++];
					Children.back().IsProtectedGap = true;
				}
				// 投影しない子と開いた包みのコメントは，其の開始以後で最初に終わる保護本文（無ければ最後の物）へ移す
				if(!Input.ProtectedRanges.empty()) {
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
							std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Gap = std::upper_bound(
								Input.ProtectedRanges.begin(),
								Input.ProtectedRanges.end(),
								Pos,
								[](const uint32_t Value, const std::pair<uint32_t, uint32_t> &Item) -> bool {
									// 範囲の終わりとの比較の返戻
									return Value < Item.second;
								}
							);
							if(Gap == Input.ProtectedRanges.end()) --Gap;
							GapCommentHosts[Gap->first].push_back(Node);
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
						if(!IsIndependent) AddHost(Node, !Input.ProtectionShells[Idx]);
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
				Branch.Kind = { &Profile.GetKindOf(Top.Symbol) };
				Branch.Parent = Top.Parent;
				Branch.Fields = Top.Fields;
				Branch.Facts.Add(ConstraintKind::ContainsError);
				Branch.Facts.BlankKey = Profile.GetBlankKeyOf(Top.Symbol);
				const NodeId Id = Syntax.AddNode(std::move(Branch));
				RecordOrigin({ static_cast<uint32_t>(RecordedIdx), TopRecord.GetStart(), TopRecord.End }, Top.Symbol);
				SeparatedBefore.push_back(false);
				if(Top.Parent == NoNode) Syntax.Root = Id;
				else {
					Syntax.Nodes[Id].Idx = static_cast<uint32_t>(Syntax.Nodes[Top.Parent].Children.size());
					Syntax.Nodes[Top.Parent].Children.push_back(Id);
				}
				MoveAttached(Top.Node, Id, NoNode, NoNode, false);
				Children.clear();
				Children.push_back({ TSNode{}, Id, 0, { TopRecord.GetStart(), End }, Top.Node });
				Children.back().IsProtectedGap = true;
				for(const ParsedChild &Child : SrcTree.GetChildrenAt(Top.Relation)) {
					Children.push_back({ Child.Node, Id, Child.Fields, {}, Top.Node });
					Children.back().Relation = Child.Relation;
					Children.back().IsUnprojected = Child.GetStart() < End;
					Children.back().IsInVerbatim = Top.IsInVerbatim || Child.GetStart() < End;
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
				Protected.Kind = { &Profile.GetKindOf(std::numeric_limits<TSSymbol>::max()) };
				Protected.Parent = Top.Parent;
				Protected.Fields = Top.Fields;
				// 読取がコメントと認めず単独で保護した不正な規則・宣言は，コードとして空行の比較に加える
				const bool IsMisreadCode = TreeReading.CanMisreadCssLineComments && SrcTree.Is(Top.Node, Role::Comment);
				// 単独で保護したコメントの構造種別は，保護の範囲と同じく本文の中で始まる最初のコメントでない兄弟から決める（保護したコメントは親の内側に在る）
				const TSSymbol BlankSymbol = !IsMisreadCode && SrcTree.Is(Top.Node, Role::Comment) ?
				SrcTree.GetProtectedLeadSymbol(Top.Node, ProtectedEnd, true) :
				Top.Symbol;
				Protected.Facts.BlankKey = IsMisreadCode || HasCodeText(SrcTree, ProtectedStart, ProtectedEnd, Input.UnclosedTail) ?
				Profile.GetBlankKeyOf(BlankSymbol) :
				0;
				Protected.Lexeme = Input.GetProtectedText(SrcTree, ProtectedStart, ProtectedEnd);
				// 単独で保護したコメント（文法が拒んだ形）を文又は宣言と確定せず，隣接する境界も保つ事の記録（読取がコメントと認めない不正な規則・宣言は境界を確定した単位）
				Protected.Facts.IsCompleteErrorUnit =
				(IsMisreadCode || !SrcTree.Is(Top.Node, Role::Comment)) && HasCompleteErrorUnit(SrcTree, Top.Symbol, Top.ParentNode) &&
				!IsUnsettledUnit(Top.Relation);
				Protected.Facts.Add(ConstraintKind::Verbatim);
				Protected.Facts.Add(ConstraintKind::ContainsError);
				const NodeId Id = Syntax.AddNode(std::move(Protected));
				RecordOrigin({ static_cast<uint32_t>(RecordedIdx), ProtectedStart, ProtectedEnd });
				SeparatedBefore.push_back(false);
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
					Projected.Kind = { &Profile.GetKindOf(Part.Symbol) };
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
					RecordOrigin({ Idx ? NoNode : static_cast<NodeId>(RecordedIdx), Part.Start, Part.End }, Part.Symbol);
					SeparatedBefore.push_back(!Idx && IsSeparatorPending);
					if(HasComments) {
						Anchors.try_emplace(uint64_t{ Part.Start } << 32 | Part.End, Id);
						if(Part.IsLeaf) CommentTokens.emplace_back(SrcTree.OffsetInInput(Part.Start), Id);
					}
				}
				IsSeparatorPending = false;
				// 外側のアンカーは同じ範囲へ移し，文中のコメントは分割後の実在するトークンとの順を保つ
				if(HasComments) for(size_t Idx = RecordedIdx; Idx < RecordedNodes.size(); ++Idx) {
					const TSNode Original = *RecordedNodes[Idx];
					const uint64_t Key = uint64_t{ SrcTree.GetStart(Original) } << 32 | SrcTree.GetEnd(Original);
					const std::unordered_map<uint64_t, NodeId>::const_iterator Found = Anchors.find(Key);
					for(const std::vector<CommentRecord> *const Attached : { &Separated.GetLeading(Original), &Separated.GetTrailing(Original) }) {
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
			const std::pair<uint32_t, uint32_t> Span { TopRecord.GetStart(), TopRecord.End - 1 };
			if(
				const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Group =
				std::ranges::lower_bound(SrcTree.GetSyntheticGroups(), Span);
				Group != SrcTree.GetSyntheticGroups().end() && *Group == Span && SrcTree.GetChildCount(Top.Node) > 2 &&
				SrcTree.Is(SrcTree.GetChild(Top.Node, 0), Role::OpeningParenToken) &&
				SrcTree.Is(SrcTree.GetChild(Top.Node, SrcTree.GetChildCount(Top.Node) - 1), Role::ClosingParenToken)
			) {
				ConsumedGroups[static_cast<size_t>(std::distance(SrcTree.GetSyntheticGroups().begin(), Group))] = 1;
				Children.clear();
				size_t InnerIdx = std::string::npos;
				for(const ParsedChild &Part : SrcTree.GetChildrenAt(Top.Relation)) {
					const TSNode Child = Part.Node;
					Frame Next { Child, Top.Parent, Top.Fields };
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
			// 末尾カンマに対応しないパーサーが破損として包んだ JSON のカンマは，通常の区切のトークンとしてコピー，包みに紐付いたコメントも其のカンマへ移す（整形仕様 5.2）
			const TSNode Wrapper = Top.Node;
			// 包みの役割は親子表の記録の記号（其のノードのパーサーの記号）から引き，ノード毎に記号を読み直さない
			const TSNode Misread = Rules.CanTolerateTrailingCommaError &&
			SrcTree.GetProfile().GetKindOf(TopRecord.Symbol).Roles.test(static_cast<size_t>(Role::Error)) ?
			SyntaxParser::JsonTrailingCommaToken(SrcTree, Wrapper) :
			TSNode{};
			const TSNode Comma = !ts_node_is_null(Misread) && ts_node_eq(ts_node_parent(Misread), Wrapper) ? Misread : TSNode{};
			const TSNode Node = ts_node_is_null(Comma) ? Wrapper : Comma;
			const ParsedChild &NodeRecord = ts_node_is_null(Comma) ? TopRecord : *SrcTree.FindRecordedNode(Node);
			const uint32_t NodeStart = NodeRecord.GetStart();
			TSSymbol NodeSymbol = Top.ReboundSymbol ? Top.ReboundSymbol : NodeRecord.Symbol;
			const size_t Relation = NodeRecord.Relation;
			ParsedChildren = SrcTree.GetChildrenAt(Relation);
			const uint32_t NodeChildCount = static_cast<uint32_t>(ParsedChildren.size());
			// 関数型の宣言子に直接続く波括弧は，メンバーの初期値でなく関数本体
			TSNode ReboundBody {};
			if(Profile.GetProjectionChecks(NodeSymbol).CanReadFunctionBody) {
				TSNode Declarator {}, Body {};
				size_t Declarators = 0;
				bool HasAssignment = false;
				for(const ParsedChild &Child : ParsedChildren) {
					const ChildRole Field = Profile.GetChildRoleOf(Child.Field);
					if(Field == ChildRole::Declarator) {
						Declarator = Child.Node;
						++Declarators;
					} else if(Field == ChildRole::Val && SrcTree.Is(Child.Node, Role::InitializerExpr)) Body = Child.Node;
					HasAssignment = HasAssignment || SrcTree.Is(Child.Node, Role::AssignmentToken);
				}
				if(Declarators == 1 && !HasAssignment && !ts_node_is_null(Body)) {
					bool IsFunction = false;
					while(!ts_node_is_null(Declarator)) {
						if(SrcTree.Is(Declarator, Role::FunctionDeclarator)) IsFunction = true;
						else if(SrcTree.Is(Declarator, Role::PtrOrRefDeclarator) || SrcTree.Is(Declarator, Role::ArrayDeclarator)) IsFunction = false;
						TSNode Next = SrcTree.GetFieldChild(Declarator, ChildRole::Declarator);
						if(ts_node_is_null(Next) && SrcTree.Is(Declarator, Role::ParenthesizedDeclarator)) {
							for(const ParsedChild &Part : SrcTree.GetChildrenOf(Declarator)) {
								if(!Part.IsNamed || SrcTree.Is(Part.Node, Role::Comment)) continue;
								Next = Part.Node;
								break;
							}
						}
						Declarator = Next;
					}
					if(IsFunction) {
						ReboundBody = Body;
						NodeSymbol = FunctionDefinition;
					}
				}
			}
			const KindDef &NodeKind = Profile.GetKindOf(NodeSymbol);
			const RoleSet &NodeRoles = NodeKind.Roles;
			const ProjectionChecks &Checks = Profile.GetProjectionChecks(NodeSymbol);
			bool HasEmptyDeclBody = Checks.HasEmptyDeclBody || Top.IsEmptyDeclScope;
			if(!HasEmptyDeclBody && Checks.CanReadEmptyDeclBody && !ParsedChildren.empty()) {
				HasEmptyDeclBody = Profile.IsEmptyDeclBodyKeyword(SrcTree.GetView(ParsedChildren.front().Node));
			}
			if(!ts_node_is_null(Comma)) RecordDescendants(TopRecord);
			// 本体の外の地の文の中の子（閉タグの後をパーサーがコメント等と読んだ物）の読飛
			if(HasOuterTail && NodeStart >= BodyEnd && ts_node_eq(Top.ParentNode, RootNode)) {
				RecordDescendants(NodeRecord);
				continue;
			}
			// アンカーへ紐付けたコメントはノードにせず，除いた跡でトークンが融合する CSS の境界は後のトークンとの間を空白無で分ける（整形仕様 5.3.3，8.1）
			if(NodeRoles.test(static_cast<size_t>(Role::Comment)) && Separated.IsSeparatedComment(SrcTree, Node)) {
				RecordDescendants(NodeRecord);
				IsSeparatorPending = IsSeparatorPending || Separated.IsJointSeparated(Node);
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
			const bool IsOptionalSeparator =
			SrcTree.GetRules().CanOmitTrailingSemicolon && NodeRoles.test(static_cast<size_t>(Role::Error)) &&
			!SyntaxParser::IsBrokenNode(SrcTree, Node, std::span<const TSNode>(&Top.ParentNode, 1)) && Top.Parent != NoNode &&
			Syntax.Is(Top.Parent, Role::StmtHost);
			// 区切の位置へ置かれた幅０の回復ノードは，実在する区切のトークンと分ける
			if(IsOptionalSeparator && NodeRecord.GetStart() == NodeRecord.End) {
				RecordDescendants(NodeRecord);
				TSNode Following = SrcTree.GetNextSibling(Node);
				while(!ts_node_is_null(Following) && (SrcTree.IsMissing(Following) || SrcTree.Is(Following, Role::Comment))) {
					Following = SrcTree.GetNextSibling(Following);
				}
				if(!ts_node_is_null(Following)) for(
					std::unordered_map<const void *, std::vector<CommentRecord>> *const AttachedByNode :
					{ &Separated.LeadingByNode, &Separated.TrailingByNode }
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
			// 空のカスタムプロパティー値を整数と読む偽のノード
			// パーサーが補ったトークンと，CSS の空値の偽ノードは投影しない
			if(const bool IsEmptyCustomVal = ParseAdapter::IsEmptyCssCustomVal(SrcTree, Node); NodeRecord.IsMissing || IsEmptyCustomVal) {
				RecordDescendants(NodeRecord);
				// 許容した欠落は既存の末尾カンマを指す為，カンマを足さず後続境界へ紐付だけを渡す
				if(
					NodeRecord.IsMissing && Rules.CanTolerateTrailingCommaError &&
					!ts_node_is_null(SyntaxParser::JsonTrailingCommaToken(SrcTree, Node))
				) {
					TSNode Following = SrcTree.GetNextSibling(Node);
					while(!ts_node_is_null(Following) && (SrcTree.IsMissing(Following) || SrcTree.Is(Following, Role::Comment))) {
						Following = SrcTree.GetNextSibling(Following);
					}
					for(
						std::unordered_map<const void *, std::vector<CommentRecord>> *const AttachedByNode :
						{ &Separated.LeadingByNode, &Separated.TrailingByNode }
					) {
						std::unordered_map<const void *, std::vector<CommentRecord>>::node_type Attached = AttachedByNode->extract(Node.id);
						if(Attached.empty()) continue;
						for(CommentRecord &Record : Attached.mapped()) {
							Record.Placement.TokensBefore = 0;
							if(!ts_node_is_null(Following) && SrcTree.Is(Following, Role::CloserToken)) {
								Record.Placement.Side = CommentPlacement::Before;
								Separated.Attach(SrcTree, Following, true, std::move(Record));
							} else {
								// 実在する閉じが無い場合は，既に投影した所有領域の終端
								Record.Anchor = Top.Parent;
								Record.Placement.Side = CommentPlacement::After;
								Result.Comments.Add(std::move(Record));
							}
						}
					}
				}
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
			// 符号が数のトークンへ吸収された形と，空の左辺へ分かれた形の投影の統一
			const std::string_view NumText = NumericUnary && (
				!NodeChildCount && NodeRoles.test(static_cast<size_t>(Role::NumLiteral)) ||
				NodeRoles.test(static_cast<size_t>(Role::SrcLeaf)) && SrcTree.Is(ts_node_named_child(Node, 0), Role::NumLiteral)
			) ? SrcTree.GetView(Node) : std::string_view();
			const bool IsSignedNum = !NumText.empty() && (NumText.front() == '+' || NumText.front() == '-');
			const std::pair<TSNode, TSNode> Dimension = SignedDimensionParts(SrcTree, Separated, Node);
			const bool IsSignedDimension = !ts_node_is_null(Dimension.first);
			const TSNode Literal = IsSignedDimension ? Dimension.second : Node;
			while(MacroRestorationIdx < LexemeRestorations.size() && LexemeRestorations[MacroRestorationIdx].Start < NodeStart) {
				++MacroRestorationIdx;
			}
			const LexemeRestoration *const MacroRestoration =
			MacroRestorationIdx < LexemeRestorations.size() && LexemeRestorations[MacroRestorationIdx].Start == NodeStart &&
			LexemeRestorations[MacroRestorationIdx].End == NodeRecord.End ? &LexemeRestorations[MacroRestorationIdx] : nullptr;
			const bool IsMacroAttribute = MacroRestoration && MacroRestoration->IsMacroAttribute;
			const bool HasChildren = !IsMacroAttribute && (IsSignedNum || !IsSignedDimension && NodeChildCount);
			bool HasMacroBody = false;
			if(IsSignedDimension) ParsedChildren = SrcTree.GetChildrenOf(Literal);
			if(NodeRoles.test(static_cast<size_t>(Role::MacroDef))) for(const ParsedChild &Child : ParsedChildren) {
				HasMacroBody |= Profile.GetKindOf(Child.Symbol).Roles.test(static_cast<size_t>(Role::MacroBody));
			}
			const TSSymbol LiteralSymbol = IsOptionalSeparator ?
			Profile.GetTokenSymbol(SrcTree.GetView(Node)) :
			IsSignedDimension ? SrcTree.GetSymbol(Literal) : NodeSymbol;
			const KindDef &LiteralKind = IsOptionalSeparator || IsSignedDimension ? Profile.GetKindOf(LiteralSymbol) : NodeKind;
			TokenSpacingMode TokenSpacing = Top.Parent == NoNode ? TokenSpacingMode::None : Syntax.Nodes[Top.Parent].Facts.TokenSpacing;
			if(!Arguments.empty()) TokenSpacing = TokenSpacingMode::Tokens;
			if(NodeRoles.test(static_cast<size_t>(Role::PreservedTokenSeq))) TokenSpacing = TokenSpacingMode::Punctuation;
			else if(NodeRoles.test(static_cast<size_t>(Role::OpaqueTokenSeq))) TokenSpacing = TokenSpacingMode::Whitespace;
			else if(
				TreeReading.HasPreprocMacros &&
				(NodeRoles.test(static_cast<size_t>(Role::DelimitedList)) || NodeRoles.test(static_cast<size_t>(Role::ParamContainer)))
			) {
				if(const ::ParsedTree::StringizingArgs *const Stringizing = SrcTree.GetStringizingArgs(Node); Stringizing) {
					TokenSpacing = TokenSpacingMode::Tokens;
					const bool ShouldInheritWhitespace = !Arguments.empty() && IsSelectedArgument(Arguments.back(), false);
					Arguments.push_back({ Stringizing, 0, 0, 0, ShouldInheritWhitespace });
				} else for(const ParsedChild &Child : ParsedChildren) {
					if(Profile.GetKindOf(Child.Symbol).Roles.test(static_cast<size_t>(Role::CompoundBody))) {
						TokenSpacing = TokenSpacingMode::Tokens;
						break;
					}
				}
			}
			// トークン列の中でも，文字・数値・文字列・真偽値のリテラルは１つのトークンであり，内部の記号の間へ空白を置かない
			const bool IsVerbatimLiteral = !ParsedChildren.empty() && (
				TokenSpacing == TokenSpacingMode::None || LiteralKind.Roles.test(static_cast<size_t>(Role::StrLikeAll)) ||
				!LiteralKind.IsNamed || LiteralKind.Roles.test(static_cast<size_t>(Role::ExprStmtLiteral))
			) && IsVerbatimNode(SrcTree, Separated, Literal, LiteralKind.Roles, ParsedChildren, Input.HasFilePreamble);
			const bool IsVerbatim = !IsSignedNum && !IsMacroAttribute && IsVerbatimLiteral;
			// 子の外に接尾辞を持つ数値（Kotlin の `1U`，`0XFFL`）は，文法の数値の定義で読める綴りなら逐語領域でない１つのトークンの葉
			const bool IsNumericToken = IsVerbatim && LiteralKind.Roles.test(static_cast<size_t>(Role::NormalizedNum)) &&
			Profile.ReadNumericLiteral(SrcTree.GetView(Literal)) != NumericLiteralKind::Other;
			// エラー領域の不透明なコメントを持つノードは，保護範囲と同じく解析用の置換を戻した原文を本文とする（整形仕様 5.2，5.4）
			const bool IsOpaqueVerbatim = IsVerbatim && HasOpaqueComment(SrcTree, Separated, Literal, ParsedChildren);
			if(IsOpaqueVerbatim) for(size_t Idx = 0; Idx < ConsumedGroups.size(); ++Idx) {
				const std::pair<uint32_t, uint32_t> &Group = SrcTree.GetSyntheticGroups()[Idx];
				ConsumedGroups[Idx] = ConsumedGroups[Idx] || NodeStart <= Group.first && Group.second < NodeRecord.End;
			}
			if(!Arguments.empty() && (!HasChildren || IsVerbatim)) TokenSpacing = ReadArgument(LiteralKind);
			SyntaxNode Projected(&Syntax.Nodes.get_allocator().Storage->Ranges);
			Projected.Facts.TokenSpacing = TokenSpacing;
			// 投影前の子の役割から，空・欠損を含むマクロ本体の有無を１度記録する
			if(HasMacroBody) Projected.Facts.Add(ConstraintKind::ValuedMacro);
			// CSS の宣言の値の語は，密着したコメントの有無でパーサーが名前と値の語に読み分ける為，値の語へ揃える（整形仕様 5.2）
			const bool IsGluedValName =
			NodeRoles.test(static_cast<size_t>(Role::PlainValWord)) && Top.Parent != NoNode && Syntax.Is(Top.Parent, Role::TypedDecl);
			// 解析用の二項式は，復元する区切がコロンなら算術でなくキー値の要素へ戻す
			bool IsColonPair = false;
			if(NodeRoles.test(static_cast<size_t>(Role::BinaryOperation))) {
				for(const ParsedChild &Child : ParsedChildren) {
					if(
						const LexemeRestoration *const Original = SrcTree.GetRestorationAt(Child.GetStart(), Child.End);
						!Child.IsNamed && Original && Original->Original == ":"
					) IsColonPair = true;
				}
			}
			if(IsColonPair && !ColonPair) {
				throw FormatLimitExceeded("a restored colon pair has no definition", FailureReason::FormatterDefect);
			}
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
			const bool IsRestoredInterpolation = Interpolation && SrcTree.IsRestoredInterpolation(Literal);
			const TSSymbol ProjectedSymbol = IsSizedDeclarator ? SizedDeclarator : IsRestoredInterpolation ?
			Interpolation :
			IsSignedNum ? NumericUnary : IsGluedValName ? PlainVal : IsColonPair ? ColonPair : LiteralSymbol;
			Projected.Kind = { ProjectedSymbol == LiteralSymbol ? &LiteralKind : &Profile.GetKindOf(ProjectedSymbol) };
			Projected.Facts.SetForms(Profile.GetFormsOf(ProjectedSymbol));
			Projected.Facts.BlankKey = Profile.GetBlankKeyOf(ProjectedSymbol);
			// コードのテキストを持たないエラー領域は構文単位でなく，空行比較の値を持たない（整形仕様 4.2，7.3）
			if(NodeRoles.test(static_cast<size_t>(Role::Error)) && !HasCodeText(SrcTree, NodeStart, NodeRecord.End, Input.UnclosedTail)) {
				Projected.Facts.BlankKey = 0;
			}
			if(NodeRoles.test(static_cast<size_t>(Role::ReturnHintContext))) {
				const TSNode Name = SrcTree.GetFieldChild(Node, ChildRole::Name);
				const std::string_view Text = ts_node_is_null(Name) ? std::string_view() : SrcTree.GetView(Name);
				Projected.Kind = { &Profile.GetDeclarationKindOf(Node, Text) };
			}
			Projected.Parent = Top.Parent;
			Projected.Fields = Top.Fields;
			// 解析用の属性の効果を与えず，元のマクロの語と所属だけを投影する
			if(IsMacroAttribute) {
				if(!TreeReading.MacroAttributeKind) {
					throw FormatLimitExceeded("a declaration macro has no definition", FailureReason::FormatterDefect);
				}
				Projected.Kind = { TreeReading.MacroAttributeKind };
				Projected.Facts.SetForms({});
				Projected.Facts.BlankKey = 0;
			}
			// 本文を１つのテキストとするエラー領域が末尾に取り込んだ空白は，保護範囲と同じく本文から除き後続の境界へ渡す（修復が字を動かした領域は原文の字と対応しない為に除かない，整形仕様 5.4）
			const uint32_t NodeEnd = (!HasChildren || IsVerbatim) && NodeRoles.test(static_cast<size_t>(Role::Error)) &&
			SrcTree.OffsetBeforeEdits(NodeRecord.End) - SrcTree.OffsetBeforeEdits(NodeStart) == NodeRecord.End - NodeStart ?
			ParseAdapter::GetProtectedEnd(SrcTree.GetCodeText(), NodeStart, NodeRecord.End, false) :
			NodeRecord.End;
			// 解析用のマーカーを本来のトークンへデコードしたテキスト（整形仕様 5.2）
			if(IsMacroAttribute) Projected.Lexeme = MacroRestoration->Original;
			else if(IsOpaqueVerbatim) Projected.Lexeme = Input.GetProtectedText(SrcTree, NodeStart, NodeEnd);
			else if(!HasChildren || IsVerbatim) {
				Projected.Lexeme = GetVerbatimText(SrcTree, Separated, Literal);
				Projected.Lexeme.resize(Projected.Lexeme.size() - std::min<size_t>(NodeRecord.End - NodeEnd, Projected.Lexeme.size()));
				// パーサーが補間の区切のトークンの前へ取り込んだ空白（C# の補間の閉じの前の改行等）は，捨てて良い空白とする（文字列の本文の葉は補間の子でない，整形仕様 5.3，5.6）
				if(
					const size_t First = Projected.Lexeme.find_first_not_of(" \t\r\n");
					!HasChildren && !IsVerbatim && First && First != std::string::npos && Top.Parent != NoNode &&
					Syntax.Is(Top.Parent, Role::StrInterpolation) &&
					SrcTree.GetRules().GetTokenDef(std::string_view(Projected.Lexeme).substr(First))
				) Projected.Lexeme.erase(0, First);
			}
			if(IsSignedDimension) Projected.Lexeme.insert(0, SrcTree.GetView(Dimension.first));
			const LexemeRestoration *const Original = HasChildren && !IsVerbatim ?
			nullptr :
			IsMacroAttribute ? MacroRestoration : SrcTree.GetRestorationAt(NodeStart, NodeRecord.End, true);
			const LexemeRestoration *const Restoration = HasChildren || !Original || !Original->HasKindRestoration ? nullptr : Original;
			if(Original && Original->HasMacroBinding) Projected.Facts.Add(ConstraintKind::MacroBinding);
			// 解析用に補った閉区切は記録だけを行い，コメントを直前の幅へ渡す（空の地の文の境界は位置を持つ境界として戻す）
			if(Restoration && Restoration->Original.empty() && !Restoration->IsTemplateBoundary) {
				MoveAttached(Top.Node, Top.Parent, NoNode, LastProjected(Top.Parent, NoNode), false);
				continue;
			}
			// テンプレートの地の文と区切を表す解析用の語は，本来の本文を持つ境界の葉へ戻す（整形仕様 5.2）
			if(Original && Original->IsTemplateBoundary) {
				const Core::KindDef *const BoundaryKind =
				Original->IsTemplateOpenless ? TreeReading.OpenlessTemplateBoundaryKind : !Original->IsTemplateLineFixed ?
				TreeReading.TemplateBoundaryKind :
				Original->HasBrokenTemplateCode ? TreeReading.BrokenTemplateBoundaryKind : TreeReading.FlatTemplateBoundaryKind;
				if(!BoundaryKind) throw FormatLimitExceeded("a template boundary has no definition", FailureReason::FormatterDefect);
				Projected.Kind = { BoundaryKind };
				Projected.Facts.SetForms({});
				Projected.Facts.BlankKey = 0;
				// コメントタグで分けた地の文は，続く地の文と共に１つの境界の子とし，文の数と配置をコメントタグの有無で変えない（整形仕様 8.6，12.1）
				if(
					const NodeId Run =
					Top.Parent == NoNode || Syntax.GetChildrenOf(Top.Parent).empty() ? NoNode : Syntax.GetChildrenOf(Top.Parent).back();
					Run != NoNode && Syntax.Is(Run, Role::CodeBoundary) && Syntax.GetChildCount(Run) &&
					Syntax.Is(Syntax.GetChild(Run, Syntax.GetChildCount(Run) - 1), Role::CodeBoundary) &&
					!Syntax.Is(Syntax.GetChild(Run, Syntax.GetChildCount(Run) - 1), Role::EmbeddedOpeningBoundary)
				) {
					// 前の地の文の境界へ続ける後の地の文（境界の種類は後の地の文が開くタグに従う）
					Syntax.Nodes[Run].Kind = { BoundaryKind };
					Sources[Run].End = NodeEnd;
					Top.Parent = Run;
					Projected.Parent = Run;
					Projected.Fields = 0;
				} else if(Original->IsTemplateOpenless) {
					// コメントタグの前の地の文から始まる境界
					SyntaxNode Joined(&Syntax.Nodes.get_allocator().Storage->Ranges);
					Joined.Kind = { BoundaryKind };
					Joined.Parent = Projected.Parent;
					Joined.Fields = Projected.Fields;
					const NodeId JoinedId = Syntax.AddNode(std::move(Joined));
					RecordOrigin({ NoNode, NodeStart, NodeEnd });
					SeparatedBefore.push_back(false);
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
			Projected.Facts.IsKeywordName = IsMacroAttribute || Restoration && Restoration->IsIdentifier;
			if(Restoration && !Projected.Facts.IsKeywordName) {
				const KindDef *const RestoredKind = SrcTree.GetRules().GetTokenDef(Projected.Lexeme);
				if(!RestoredKind) throw FormatLimitExceeded("a restored token has no definition", FailureReason::FormatterDefect);
				Projected.Kind = { RestoredKind };
				const TSSymbol Restored = Profile.GetTokenSymbol(Projected.Lexeme);
				if(!Restored) throw FormatLimitExceeded("a restored token has no grammar symbol", FailureReason::FormatterDefect);
				Projected.Facts.SetForms(Profile.GetFormsOf(Restored));
				Projected.Facts.BlankKey = Profile.GetBlankKeyOf(Restored);
			}
			// 本体の場又は文・宣言列の独立したセミコロンを空文へ投影し，見出と宣言の区切を混同しない
			static constexpr uint64_t BodyFields =
			uint64_t{ 1 } << static_cast<uint8_t>(ChildRole::Alternative) | uint64_t{ 1 } << static_cast<uint8_t>(ChildRole::Body) |
			uint64_t{ 1 } << static_cast<uint8_t>(ChildRole::Consequence);
			const std::span<const NodeId> ProjectedSiblings = Syntax.GetChildrenOf(Top.Parent);
			if(
				const NodeId Previous = ProjectedSiblings.empty() ? NoNode : ProjectedSiblings.back();
				Projected.Kind.Def->Roles.test(static_cast<size_t>(Role::StmtTerminatorToken)) && Top.Parent != NoNode &&
				!(Syntax.Is(Previous, Role::TerminatedMember) && !Syntax.HasLastTokenRole(Previous, Role::StmtTerminatorToken)) && (
					Top.IsEmptyDeclaration || Top.Fields & BodyFields ||
					Profile.GetProjectionChecks(SrcTree.GetSymbol(Top.ParentNode)).HasOptionalTypeTerminator &&
					Syntax.HasLastTokenRole(Previous, Role::ClosingBraceToken) ||
					(Syntax.Is(Top.Parent, Role::EmptyStmtContainer) || Top.IsEmptyStmtBranch) &&
					!(Syntax.Is(Top.Parent, Role::EnumBodyDecls) && Syntax.GetChildrenOf(Top.Parent).empty())
				)
			) Projected.Kind = { &Profile.GetEmptyStmtKind() };
			// セレクターの前置トークンと，宣言の並びの空のメンバーを区別する
			if(Checks.CanReadEmptyMember && Top.IsEmptyDeclScope) Projected.Kind = { &Profile.GetEmptyStmtKind() };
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
				if(IsEmpty) Projected.Kind = { TreeReading.EmptyStmtDef.Def };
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
			if(
				Top.Parent != NoNode && Syntax.Is(Top.Parent, Role::Preproc) && Projected.Lexeme.size() > 1 &&
				Projected.Lexeme.front() == '#' && (Projected.Lexeme[1] == ' ' || Projected.Lexeme[1] == '\t')
			) Projected.Lexeme.erase(1, Projected.Lexeme.find_first_not_of(" \t", 1) - 1);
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
				Element.Kind = { &Profile.GetKindOf(MarkupElement) };
				Element.Parent = Projected.Parent;
				Element.Fields = Projected.Fields;
				Element.Facts.SetForms(Profile.GetFormsOf(MarkupElement));
				Element.Facts.BlankKey = Profile.GetBlankKeyOf(MarkupElement);
				const NodeId ElementId = Syntax.AddNode(std::move(Element));
				RecordOrigin({ NoNode, NodeStart, NodeRecord.End }, MarkupElement);
				SeparatedBefore.push_back(false);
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
			if(!Projected.Lexeme.empty()) Projected.Kind = { &Profile.GetLexemeKindOf(*Projected.Kind.Def, Projected.Lexeme) };
			const NodeId Id = Syntax.AddNode(std::move(Projected));
			uint32_t SrcIdx = static_cast<uint32_t>(RecordedIdx);
			if(!ts_node_eq(Node, Top.Node)) {
				SrcIdx = ExtraNodeBit | static_cast<uint32_t>(ExtraNodes.size());
				ExtraNodes.push_back(Node);
			}
			RecordOrigin({ SrcIdx, NodeStart, NodeEnd }, NodeSymbol);
			if(IsSignedDimension) Sources.back().Start = SrcTree.GetStart(Dimension.first);
			// 末尾のデータ領域は領域を開くマーカーの行から始まる（パーサーはマーカーをノードに含めない）
			if(NodeRoles.test(static_cast<size_t>(Role::TrailingDataSection))) {
				const std::string_view Code = SrcTree.GetCodeText();
				const uint32_t Start = Sources.back().Start;
				const size_t MarkEnd = !Start ? std::string_view::npos : Code.rfind('\n', Start - 1);
				const uint32_t LineStart = MarkEnd == std::string_view::npos ? 0 : static_cast<uint32_t>(MarkEnd + 1);
				Syntax.Nodes[Id].Lexeme.insert(0, Code.substr(LineStart, Start - LineStart));
				Sources.back().Start = LineStart;
				if(HaltedStart != std::string::npos) {
					// 文法の境界ノードの種別・空行キー・コメントのアンカーを保ち，解析から外したデータだけを共有境界からコピーする
					Syntax.Nodes[Id].Lexeme.append(SrcTree, HaltedStart);
					Sources.back().End = static_cast<uint32_t>(SrcTree.size());
					HasProjectedData = true;
				}
			}
			// マクロの本体は空白で区切られたトークンの並び（トークンの間は投影する境界が表す，トークン間空白仕様 3.4）
			if(NodeRoles.test(static_cast<size_t>(Role::MacroBody))) {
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
					RecordOrigin({ NoNode, Sources[Id].Start + From, Sources[Id].Start + To });
					SeparatedBefore.push_back(false);
					Syntax.Nodes[TokenIdentifier].Idx = static_cast<uint32_t>(Syntax.Nodes[Id].Children.size());
					Syntax.Nodes[Id].Children.push_back(TokenIdentifier);
					// テキストを持つ子のトークンで，保持コメントの範囲からコードの改行を確定する
					RecordKept(Sources[TokenIdentifier].Start, Sources[TokenIdentifier].End, TokenIdentifier);
				}
			}
			SeparatedBefore.push_back(IsSeparatorPending && (!HasChildren || IsVerbatim));
			if(!HasChildren || IsVerbatim) IsSeparatorPending = false;
			if(Top.Parent == NoNode) Syntax.Root = Id;
			else {
				Syntax.Nodes[Id].Idx = static_cast<uint32_t>(Syntax.Nodes[Top.Parent].Children.size());
				Syntax.Nodes[Top.Parent].Children.push_back(Id);
			}
			// Ruby の `do` の本体へ紐付いたコメントは，名前付の子が無ければ所有者の物とする
			// 此の本体は独立した出力位置を持たず，開始・終端の語は所有者が出力する
			if(
				TreeReading.HasKeywordClosedBlocks && NodeKind.IsNamed && NodeRoles.test(static_cast<size_t>(Role::IterationSection)) &&
				!HasNamedCodeChild(SrcTree, Separated, Node) && Top.Parent != NoNode
			) MoveAttached(Node, Top.Parent, Top.Parent, LastProjected(Top.Parent, Id), false);
			// アンカーのノードを此のノードへコピーしたコメントの記録
			else for(const ParsedChild *const Src : { &TopRecord, ts_node_is_null(Comma) ? nullptr : &NodeRecord }) {
				if(!Src) continue;
				for(const std::vector<CommentRecord> *const Attached : { &Separated.GetLeading(*Src), &Separated.GetTrailing(*Src) }) {
					for(CommentRecord Record : *Attached) {
						Record.Anchor = Id;
						Result.Comments.Add(std::move(Record));
					}
				}
			}
			for(const TSNode GroupNode : Top.Groups) {
				for(
					const std::vector<CommentRecord> *const Attached :
					{ &Separated.GetLeading(GroupNode), &Separated.GetTrailing(GroupNode) }
				) for(CommentRecord Record : *Attached) {
					Record.Anchor = Id;
					Result.Comments.Add(std::move(Record));
				}
			}
			// C 系の数値に含まれる符号と被演算子の直接の投影（元のノードの記録は１度だけ共有）
			if(IsSignedNum) {
				for(const bool IsSign : { true, false }) {
					const uint32_t Start = NodeStart + !IsSign;
					const std::string_view Text = NumText.substr(IsSign ? 0 : 1, IsSign ? 1 : std::string_view::npos);
					const TSSymbol Symbol = IsSign ? Profile.GetTokenSymbol(Text) : NodeSymbol;
					SyntaxNode Part(&Syntax.Nodes.get_allocator().Storage->Ranges);
					Part.Kind = { &Profile.GetKindOf(Symbol) };
					Part.Facts.SetForms(Profile.GetFormsOf(Symbol));
					Part.Facts.BlankKey = Profile.GetBlankKeyOf(Symbol);
					if(!IsSign && IsVerbatimLiteral) Part.Facts.Add(ConstraintKind::Verbatim);
					Part.Parent = Id;
					Part.Fields = Syntax.GetFieldBit(IsSign ? ChildRole::Operator : ChildRole::Other);
					Part.Idx = !IsSign;
					Part.Lexeme = Text;
					const NodeId PartIdentifier = Syntax.AddNode(std::move(Part));
					RecordOrigin({ IsSign ? NoNode : SrcIdx, Start, IsSign ? Start + 1 : NodeRecord.End }, NodeSymbol);
					SeparatedBefore.push_back(IsSign && IsSeparatorPending);
					Syntax.Nodes[Id].Children.push_back(PartIdentifier);
				}
				IsSeparatorPending = false;
			}
			// 数値のテキストへ集約した部品の記録とコメントのアンカーの移譲
			if(IsSignedNum || IsSignedDimension) {
				RecordDescendants(NodeRecord);
				const NodeId Anchor = IsSignedNum ? Syntax.Nodes[Id].Children.back() : Id;
				for(const ParsedChild &Child : SrcTree.GetChildrenAt(Relation)) MoveAttached(Child.Node, Anchor, NoNode, Anchor, true);
				continue;
			}
			// テキストを持つ葉と逐語領域で，保持コメントの範囲を確定する
			if(IsVerbatim || NodeRoles.test(static_cast<size_t>(Role::Comment))) RecordKept(NodeStart, NodeRecord.End, Id);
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
					Children.push_back({ TSNode{}, Id, 0, Range, Node });
				}
				// 終了
				return;
			};
			SrcTree.PrepareChildFields(Node, Relation);
			uint32_t CoveredEnd = 0; // 前の保護ノードが本文に含む後続の兄弟の終わり
			for(const ParsedChild &Part : ParsedChildren) {
				const TSNode Child = Part.Node;
				// 前の保護ノードの本文に含む兄弟の，投影しない記録と分離検査
				if(Part.GetStart() < CoveredEnd) {
					Frame Covered { Child, Id, 0, {}, Node };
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
				if(!Profile.GetKindOf(Part.Symbol).Roles.test(static_cast<size_t>(Role::LineContinuation))) {
					Children.push_back({ Child, Id, Part.Fields, {}, Node });
					// 無名の幅指定も，名前付の宣言子と同じ寸法の場へ揃える
					if(NodeRoles.test(static_cast<size_t>(Role::SizedDeclarator)) && Part.IsNamed) {
						Children.back().Fields = Syntax.GetFieldBit(ChildRole::Length);
					}
					if(!ts_node_is_null(ReboundBody)) {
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
					Frame Unprojected { Child, Id, 0, {}, Node };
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
			IsInVerbatim = IsInVerbatim || IsVerbatimCommentHost(Node, NodeSymbol);
			for(Frame &Child : Children) Child.IsInVerbatim = Child.IsInVerbatim || IsInVerbatim;
			Stack.insert(Stack.end(), std::make_move_iterator(Children.rbegin()), std::make_move_iterator(Children.rend()));
		}
		// 解析用括弧の照合と走査領域の解放
		if(std::ranges::find(ConsumedGroups, uint8_t{ 0 }) != ConsumedGroups.end()) {
			throw FormatLimitExceeded("a synthetic group has no parser wrapper", FailureReason::FormatterDefect);
		}
		std::vector<Frame>().swap(Stack);
		std::vector<Frame>().swap(Children);
		std::vector<uint8_t>().swap(ConsumedGroups);
		// PHP の本体の外の地の文（先頭の空白と閉タグの後の地の文）の根の逐語の子としての保持（整形仕様 5.6）
		if(BodyStart || HasOuterTail) {
			// 外側の本文の領域の記録
			const auto AddOuterText = [&](const uint32_t Start, const uint32_t End, const bool IsFirst) -> void {
				// 地の文の逐語ノードの追加
				SyntaxNode Outer(&Syntax.Nodes.get_allocator().Storage->Ranges);
				Outer.Kind = { &Profile.GetOuterTextKind() };
				Outer.Parent = Syntax.Root;
				Outer.Lexeme = ParseAdapter::DecodeLexeme(SrcTree, std::string(SrcTree, Start, End - Start), Start);
				Outer.Facts.Add(ConstraintKind::Verbatim);
				const NodeId Id = Syntax.AddNode(std::move(Outer));
				RecordOrigin({ NoNode, Start, End });
				SeparatedBefore.push_back(false);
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
			Data.Kind = { IsOpenTail ? &Profile.GetKindOf(std::numeric_limits<TSSymbol>::max()) : &Profile.GetTrailingDataKind() };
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
			RecordOrigin({ NoNode, CodeEnd, static_cast<uint32_t>(SrcTree.size()) });
			SeparatedBefore.push_back(false);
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
			SeparatedBefore,
			Gaps
		);
		const size_t PrefixEnd =
		TreeReading.HasEmbeddedScripts ? RecordMarkupFacts(SrcTree, Syntax, Sources, Input.HasFilePreamble) : 0;
		RecordOwnedRegions(SrcTree, Sources, RecordedNodes, ExtraNodes, Input.Owned, PrefixEnd, Result);
		if(TreeReading.HasEmbeddedScripts) RecordEmbeddedElements(Syntax, Input, Sources, RecordedNodes, ExtraNodes);
		const std::span<const NodeId> RootChildren = Syntax.GetChildrenOf(Syntax.Root);
		const NodeId LastRootChild = RootChildren.empty() ? NoNode : RootChildren.back();
		// 入力の末尾を所有する保護本文は，其の本文で終える
		if(
			(
				!Input.ProtectedRanges.empty() && Input.ProtectedRanges.back().second == SrcTree.size() ||
				LastRootChild != NoNode && Syntax.GetNode(LastRootChild).Facts.Has(ConstraintKind::ContainsError) &&
				Sources[LastRootChild].End == SrcTree.size()
			) && (Input.UnclosedTail || !Input.GetSrcText().empty() && !Input.GetSrcText().ends_with('\n'))
		) {
			SyntaxNode &Root = Syntax.Nodes[Syntax.Root];
			const uint32_t Last = static_cast<uint32_t>(Root.Children.size());
			const PreservedSrc Src = Input.UnclosedTail ? PreservedSrc::LiteralContent : PreservedSrc::ErrorContent;
			std::pmr::vector<SemanticBoundary> &Boundaries = Root.Facts.EditExtra().Boundaries.Edit();
			if(!Boundaries.empty() && Boundaries.back().Before == Last) {
				Boundaries.back().Kind = BoundaryKind::Preserved;
				Boundaries.back().Src = Src;
			} else Boundaries.push_back({ Last, BoundaryKind::Preserved, std::string(), Src });
		}
		if(Profile.GetRules().HasDeferredLiteralBodies) RebindDeferredLiteralBodies(Syntax, Sources);
		std::vector<uint8_t>().swap(SeparatedBefore);
		// 文法の定義するパーサーの読違の結付の復元（整形仕様 5.3，意味の異なる構文を同じ表現へ投影しない）
		Syntax.ImplicitFunctionNameIdx = Syntax.InternCmpName(std::string(Syntax.GetRules().ImplicitFunctionBinding), true);
		if(Rules.DoesMisbindEmbeddedBranches) RebindEmbeddedBranches(Syntax, Rules);
		RebindBinaryOperators(Syntax, Rules, Sources);
		if(Rules.DoesMisbindPostfixOperand) RebindSwiftPostfix(Syntax);
		RecordImportFields(Syntax);
		RecordNames(Syntax, Rules);
		ReferenceProjection(Profile, Syntax).RecordImports();
		RecordMemberRoles(Profile, Syntax, MemberFactMode::Input);
		std::vector<const TSNode *>().swap(RecordedNodes);
		std::deque<TSNode>().swap(ContextNodes);
		std::vector<TSNode>().swap(ExtraNodes);
		// 部分整形で警告する最初の破損の位置と入力の診断
		if(SrcTree.HasOriginalInputError()) Result.Issues = CollectIssues(SrcTree, Syntax, Input, Sources);
		// 長い走査の前の中断の確認
		ParserAllocator::CheckInterruption();
		// 同期が使うドキュメント化対象の登録
		for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) if(SignatureExtractor::GetDocumentationFact(Syntax, Id).IsDocumentable) {
			Result.Comments.AddDocSite({ Id, &Profile.GetRules().Notation });
		}
		Result.Comments.Reindex();
		// 静的解析だけが読む事実の記録（整形の工程が読むドキュメント化対象を定めた後に足す）
		if(Input.ShouldLint) RecordLintFacts(Profile, Syntax);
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
		// 保護した範囲（処理系で読みが分かれる継続等）が破損より前に在れば，其の範囲が最初のエラー領域（整形仕様 11.3）
		for(const uint32_t Offset : Input.UnreadableOffsets) if(!Broken || Offset < *Broken) Broken = Offset;
		// 付加診断は最初のエラー領域の物とし，其の領域が処理系で読みが分かれる継続なら，別の領域の付加診断を借りない（整形仕様 11.3）
		if(Broken) for(const ::UnreadableSpan &Span : Input.UnreadableSpans) if(Span.IsSplitReading && Span.Start == *Broken) {
			Issues.Diagnostic = ::ParseIssue::SplitReading;
			break;
		}
		// 位置を得れない破損の返戻
		if(!Broken) return Issues;
		NodeId Following = NoNode;
		uint32_t FollowingStart = UINT32_MAX;
		std::optional<ErrorZone> Preceding;
		for(NodeId Id = 0; Id < Sources.size(); ++Id) {
			if(!Syntax.GetNode(Id).Children.empty() || Syntax.IsRemovedNode(Id)) continue;
			const uint32_t Start = SrcTree.OffsetInInput(Sources[Id].Start), End = SrcTree.OffsetInInput(Sources[Id].End, true);
			if(Start <= *Broken && *Broken < End) {
				Issues.FirstError = ErrorZone{ Id, *Broken - Start };
				// 破損を含む葉の位置の返戻
				return Issues;
			}
			if(Start < End && End == *Broken) Preceding = ErrorZone{ Id, End - Start };
			if(*Broken <= Start && Start < FollowingStart) {
				Following = Id;
				FollowingStart = Start;
			}
		}
		// 破損を含む葉が無い時は，直前に接する葉の終わり，其の他は続く葉の始まりとする
		if(Preceding) Issues.FirstError = Preceding;
		else if(Following != NoNode) Issues.FirstError = ErrorZone{ Following, 0 };
		// 破損に接する葉の位置の返戻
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
