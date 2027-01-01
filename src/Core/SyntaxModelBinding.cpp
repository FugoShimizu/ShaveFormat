#include "SyntaxModel.hpp"
#include "ControlFlow.hpp"
#include "../Util/WorkSort.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Core {
	#if defined(ShaveFormatRefFacts)

	/**
	 * 構造を変えない１回の収集の束縛の読取の開始関数
	 * モデルの可変キャッシュを読まず，此の収集で必要な範囲だけを現在の構造から求める
	 * O(1)
	 * @param Syntax 収集中に移動・編集しない構文
	 */
	SyntaxModel::BindingRead::BindingRead(const SyntaxModel &Syntax) : Syntax(Syntax), Previous(Syntax.CurrentBindingRead) {
		Syntax.CurrentBindingRead = this;
		// 終了
		return;
	}

	/**
	 * 編集前の独立した読取の終了関数
	 * 外側の読取へ戻してから，此の収集だけが持つ表を破棄する
	 * 収集した事実の総数 F に対し O(F)
	 */
	SyntaxModel::BindingRead::~BindingRead() {
		Syntax.CurrentBindingRead = Previous;
		// 終了
		return;
	}

	#endif

	/**
	 * 固定の定義と現在の親・フィールドから束縛の分類を取得する関数
	 * 型名・メンバー名の分類は現在の親との関係に従って決める
	 * 親の最後の名前付の子を探す走査量 C に対し O(1 + C)
	 * @param Node ノード（無も可）
	 * @return `Profile` が投影した分類を現在の親・フィールドで解決した結果
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	BindingSyntax SyntaxModel::GetBindingSyntax(const NodeId Node) const {
		// 無又は範囲外の構造の返戻
		if(Node == NoNode || Node >= Nodes.size()) return BindingSyntax::None;
		const KindDef *const Kind = Nodes[Node].Kind.Def;
		// 種別を持たない構造の返戻
		if(!Kind) return BindingSyntax::None;
		// 自身の役割の判定（判定毎にノード表を引き直さない）
		const auto Has = [Kind](const Role Wanted) -> bool {
			// 種別が役割を持つかの返戻
			return Kind->Roles.test(static_cast<size_t>(Wanted));
		};
		if(GetRules().HasReassignableLexicalKeyword) {
			// 型の中の値の照会も，通常の束縛と同じ有効範囲を使う
			if(
				Has(Role::CallableType) ||
				Kind->Binding == BindingSyntax::None && Has(Role::ReturnHintRequired) && GetFieldChild(Node, ChildRole::Params) != NoNode ||
				Has(Role::TypeMember) && (
					GetFieldChild(Node, ChildRole::Params) != NoNode ||
					GetBindingSyntax(GetFieldChild(Node, ChildRole::Name)) == BindingSyntax::Name
				)
			// 型の仮引数だけを導入し，暗黙の実行時の名前を追加しない範囲の返戻
			) return BindingSyntax::Closure;
			// 内部の型照会の名前を通常の収集へ渡す構造の返戻
			if(Has(Role::TypeAnnotation) || Has(Role::TypeArgList) || Has(Role::TypeParamList)) return BindingSyntax::None;
		}
		switch(Kind->Binding) {
		case BindingSyntax::None:
			// 変数と関数で名前の記法が異なる文法の関数の導入名の返戻
			if(Has(Role::FunctionNameIdentifier) && HasField(Node, ChildRole::Name) && Is(GetParentOf(Node), Role::NamedFunctionDef)) {
				return BindingSyntax::Name;
			}
			break;
		case BindingSyntax::NamePattern:
			// 本体を持たないシグネチャの仮引数も，周囲へ漏れない導入の範囲を持つ
			if(Has(Role::FunctionDeclarator)) {
				NodeId Owner = GetParentOf(Node);
				while(
					!Is(Owner, Role::FunctionDeclarator) && (Is(Owner, Role::DeclaratorWrapper) || Is(Owner, Role::ParenthesizedDeclarator))
				) Owner = GetParentOf(Owner);
				// 外側の関数が仮引数を供給する定義の頭部の場合の範囲の返戻
				if(!Is(Owner, Role::FunctionScope)) return BindingSyntax::Closure;
			}
			break;
		case BindingSyntax::ClassBody:
			// 関数全体の束縛で文列だけの本体の場合の範囲無の返戻
			if(
				!Is(GetParentOf(Node), Role::MemberOwner) &&
				(GetRules().HasFunctionLocalBindings || Is(GetParentOf(Node), Role::FunctionBindingScope))
			) return BindingSyntax::None;
			break;
		case BindingSyntax::Name:
			{
				const NodeId Parent = GetParentOf(Node);
				const KindDef *const Owner = GetDefOf(Parent);
				// 複合した名前が所有する内側のトークンを別の利用名にしない返戻
				if(Owner && Owner->Binding == BindingSyntax::Name) return BindingSyntax::MemberPart;
				// ローカル変数の参照でないメンバー名の判定
				if(
					Owner && (
						Owner->Binding == BindingSyntax::NamedMember && (HasField(Node, ChildRole::Name) || GetLastNamedChild(Parent) == Node) ||
						Owner->Binding == BindingSyntax::MemberFunction && GetRules().HasBareBindingParams && HasField(Node, ChildRole::Name)
					)
				) {
					NodeId Object = GetFieldChild(Parent, ChildRole::ObjectField);
					if(Object == NoNode) Object = GetNamedChild(Parent, 0);
					// 同じ型の宣言の事実を読む明示的な受手のメンバーの場合の名前の返戻
					if(Owner->Binding == BindingSyntax::NamedMember && Is(Object, Role::ThisRef)) return BindingSyntax::Name;
					// 型・受手を確定出来ないメンバー名の返戻
					return BindingSyntax::MemberPart;
				}
			}
			break;
		case BindingSyntax::TypeName:
			{
				// 型のトークンから名前を導入するフィールドの確認（移動後も現在の親とフィールドで解決する）
				const NodeId Owner = GetParentOf(Node);
				// 文法が名前のフィールドを持たない型仮引数でも，最初の型の名前だけを導入とする返戻
				if(
					const KindDef *const Definition = GetDefOf(Owner);
					Definition && Definition->Binding == BindingSyntax::TypeParam && GetFirstNamedChildWithRole(Owner, Role::TypeName) == Node
				// 型の参照でなく導入名である事の返戻
				) return BindingSyntax::Name;
				if(Owner != NoNode && HasField(Node, ChildRole::Name)) {
					if(
						const KindDef *const Definition = GetDefOf(Owner);
						Definition && (Definition->Binding == BindingSyntax::ClassDecl || Definition->Binding == BindingSyntax::ClassExpr)
					// 型のトークンが導入名を供給する場合の返戻
					) return BindingSyntax::Name;
				}
			}
			// 型の参照位置の返戻
			return BindingSyntax::Ignore;
		}
		// 固定の構造の返戻
		return Kind->Binding;
	}

	/**
	 * 捕捉の境界を導入する分類かの判定関数
	 * @param Shape 投影済の束縛の分類
	 * @return 関数又はクロージャーなら `true`
	 */
	bool SyntaxModel::IsBindingFunction(const BindingSyntax Shape) {
		// 捕捉の境界の有無の返戻
		return Shape == BindingSyntax::Function || Shape == BindingSyntax::FunctionDecl || Shape == BindingSyntax::Closure ||
		Shape == BindingSyntax::NamedExpr || Shape == BindingSyntax::MemberFunction;
	}

	/**
	 * 捕捉の境界を導入するノードかの判定関数
	 * @param Node ノード
	 * @return 関数又はクロージャーなら `true`
	 */
	bool SyntaxModel::IsBindingFunction(const NodeId Node) const {
		// 取得した分類に依る捕捉の境界の判定の返戻
		return IsBindingFunction(GetBindingSyntax(Node));
	}

	/**
	 * 名前の有効範囲を導入する分類かの判定関数
	 * @param Shape 投影済の束縛の分類
	 * @return 本体・関数・反復・捕捉等なら `true`
	 */
	bool SyntaxModel::IsBindingScope(const BindingSyntax Shape) {
		// 名前を解決する範囲の有無の返戻
		return IsBindingFunction(Shape) || Shape == BindingSyntax::Block || Shape == BindingSyntax::Catch ||
		Shape == BindingSyntax::Loop || Shape == BindingSyntax::VarBlock || Shape == BindingSyntax::ClassBody ||
		Shape == BindingSyntax::ClassDecl || Shape == BindingSyntax::ClassExpr || Shape == BindingSyntax::ModuleDecl ||
		Shape == BindingSyntax::DynamicScope;
	}

	/**
	 * 名前の有効範囲を導入するノードかの判定関数
	 * @param Node ノード
	 * @return 根・本体・関数・反復・捕捉等なら `true`
	 */
	bool SyntaxModel::IsBindingScope(const NodeId Node) const {
		// 根又は取得した分類が名前を解決する範囲を導入するかの返戻
		return Node == Root || IsBindingScope(GetBindingSyntax(Node));
	}

	/**
	 * メンバー名を関数の外側で評価する位置かの判定関数
	 * 評価するノードの祖先深度 H と，関数・親の子の総探索量 C に対し O(H + C)
	 * @param Function メンバー関数の候補
	 * @param Node 評価する名前又は式
	 * @return 計算されたメンバー名の中なら `true`
	 * @throws std::out_of_range 照会するノード又は子の識別子がノード表に無い場合
	 * @throws std::bad_alloc 構文・名前又は作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 文字列又は作業列の長さが格納先の上限を超える場合
	 */
	bool SyntaxModel::IsOuterBindingHead(const NodeId Function, const NodeId Node) const {
		// 仮引数の導入前に外側の範囲で評価する位置かの返戻
		return GetBindingSyntax(Function) == BindingSyntax::MemberFunction &&
		HasNodeWithin(GetFieldChild(Function, ChildRole::Name), Node);
	}

	/**
	 * 固定契約と現在の本体から値のコンストラクターの導入を判定する関数
	 * 本体を探す直接の子の数 C に対し O(C)
	 * @param Node 型を導入するノード
	 * @return 本体無又は位置付のフィールドを持つ名目型のコンストラクターなら `true`
	 * @throws std::out_of_range 照会するノード又は子の識別子がノード表に無い場合
	 */
	bool SyntaxModel::HasValBindingConstructor(const NodeId Node) const {
		// 値のコンストラクターを供給しない固定契約の返戻
		if(Node == NoNode || GetNode(Node).Kind.Def->Bindings.Constructor != BindingConstructorForm::Nominal) return false;
		const NodeId Body = GetFieldChild(Node, ChildRole::Body);
		// 本体の形から確定するコンストラクターの有無の返戻
		return Body == NoNode || GetNode(Body).Kind.Def->Bindings.Constructor == BindingConstructorForm::PositionalFields;
	}

	/**
	 * 宣言から名前を導入する子の共通判定関数
	 * O(1)
	 * @param Node 宣言の直接の子
	 * @param Shape 取得済の束縛の分類
	 * @return 宣言子・名前・パターン又は関数の宣言子なら `true`
	 */
	bool SyntaxModel::IsBindingDeclarationPart(const NodeId Node, const BindingSyntax Shape) const {
		// 共通の導入形の有無の返戻
		return Shape == BindingSyntax::Declarator || Shape == BindingSyntax::Name || Shape == BindingSyntax::NamePattern ||
		Shape == BindingSyntax::Pattern || Is(Node, Role::FunctionDeclarator);
	}

	/**
	 * パターンの導入・代入名だけの取得関数
	 * 既定値の右辺，計算キー，型，フィールド・添字の受手を導入・再代入名にしない
	 * パターンの検査数 P と，分類・フィールド照会で子を辿る総量 C に対し O(P + C)
	 * @param Pattern パターンのノード
	 * @param Names 構文順の名前の格納先（以前の内容は除く）
	 * @param Pending 再使用するパターンの作業列（以前の内容は除く）
	 * @param IsUncertain 未解釈のパターンが在るかの格納先（不要なら無）
	 * @throws std::bad_alloc 名前又はパターンの作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 名前又はパターンの作業列の要素数上限を超える場合
	 * @throws std::out_of_range 走査するノードがノード表に無い場合（内部の不変条件の破壊）
	 */
	void SyntaxModel::CollectBindingNames(
		const NodeId Pattern,
		std::vector<NodeId> &Names,
		std::vector<NodeId> &Pending,
		bool *const IsUncertain
	) const {
		// パターンの導入・代入名だけの取得
		if(IsUncertain) *IsUncertain = false;
		Names.clear();
		Pending.clear();
		Pending.push_back(Pattern);
		while(!Pending.empty()) {
			const NodeId Node = Pending.back();
			Pending.pop_back();
			if(Node == NoNode) {
				if(IsUncertain) *IsUncertain = true;
				continue;
			}
			switch(GetBindingSyntax(Node)) {
			case BindingSyntax::Name:
				if(!GetNode(Node).Facts.DoesDiscardBinding) Names.push_back(Node);
				break;
			case BindingSyntax::PairPattern:
				Pending.push_back(GetFieldChild(Node, ChildRole::Val));
				break;
			case BindingSyntax::DefaultPattern:
				Pending.push_back(GetFieldChild(Node, ChildRole::Left));
				break;
			case BindingSyntax::Decl:
				{
					bool HasPattern = false;
					const std::span<const NodeId> Children = GetChildrenOf(Node);
					const NodeId Val = GetFieldChild(Node, ChildRole::Val), Type = GetFieldChild(Node, ChildRole::Type);
					for(std::span<const NodeId>::reverse_iterator Child = Children.rbegin(); Child != Children.rend(); ++Child) if(
						const BindingSyntax Shape = GetBindingSyntax(*Child);
						*Child != Val && *Child != Type && IsBindingDeclarationPart(*Child, Shape)
					) {
						HasPattern = true;
						Pending.push_back(*Child);
					}
					if(!HasPattern && IsUncertain) *IsUncertain = true;
				}
				break;
			case BindingSyntax::Closure:
				if(Is(Node, Role::FunctionDeclarator)) Pending.push_back(GetFieldChild(Node, ChildRole::Declarator));
				else if(IsUncertain) *IsUncertain = true;
				break;
			case BindingSyntax::Declarator:
				{
					NodeId Name = GetFieldChild(Node, ChildRole::Name);
					if(Name == NoNode) Name = GetFieldChild(Node, ChildRole::Declarator);
					if(Name == NoNode) Name = GetFieldChild(Node, ChildRole::Pattern);
					if(Name == NoNode) Name = GetFieldChild(Node, ChildRole::Left);
					Pending.push_back(Name);
				}
				break;
			case BindingSyntax::ImportSpecifier:
				{
					const NodeId Alias = GetFieldChild(Node, ChildRole::Alias);
					Pending.push_back(Alias == NoNode ? GetFieldChild(Node, ChildRole::Name) : Alias);
				}
				break;
			case BindingSyntax::Param:
			case BindingSyntax::ConstructorParam:
			case BindingSyntax::NamePattern:
				{
					NodeId Name = GetFieldChild(Node, ChildRole::Pattern);
					if(Name == NoNode) Name = GetFieldChild(Node, ChildRole::Name);
					if(Name == NoNode) Name = GetFieldChild(Node, ChildRole::Declarator);
					if(Name == NoNode) for(const NodeId Child : GetChildrenOf(Node)) if(
						const BindingSyntax Shape = GetBindingSyntax(Child);
						!HasField(Child, ChildRole::Type) && !HasField(Child, ChildRole::Val) && !HasField(Child, ChildRole::Length) && (
							Shape == BindingSyntax::Name || Shape == BindingSyntax::NamePattern || Shape == BindingSyntax::Pattern ||
							Shape == BindingSyntax::Declarator
						)
					) {
						Name = Child;
						break;
					}
					// 型だけを持つ仮引数は名前を導入しない
					if(Name != NoNode || GetFieldChild(Node, ChildRole::Type) == NoNode) Pending.push_back(Name);
				}
				break;
			case BindingSyntax::TypeParam:
				{
					NodeId Name = GetFieldChild(Node, ChildRole::Name);
					// フィールドの名前だけでは制約の型を導入名にせず，投影した導入の構造を確認する
					if(
						const BindingSyntax NamedPart = GetBindingSyntax(Name);
						NamedPart != BindingSyntax::Name && NamedPart != BindingSyntax::TypeParam
					) Name = NoNode;
					if(Name == NoNode) for(const NodeId Child : GetChildrenOf(Node)) {
						if(const BindingSyntax Part = GetBindingSyntax(Child); Part == BindingSyntax::Name || Part == BindingSyntax::TypeParam) {
							Name = Child;
							break;
						}
					}
					if(Name != NoNode) Pending.push_back(Name);
				}
				break;
			case BindingSyntax::RestPattern:
				if(GetNamedChildCount(Node) == 1) Pending.push_back(GetNamedChild(Node, 0));
				else if(IsUncertain) *IsUncertain = true;
				break;
			case BindingSyntax::Pattern:
			case BindingSyntax::Params:
				{
					const std::span<const NodeId> Children = GetChildrenOf(Node);
					const ChildRole Ref = GetNode(Node).Kind.Def->Bindings.PatternRef;
					for(std::span<const NodeId>::reverse_iterator Child = Children.rbegin(); Child != Children.rend(); ++Child) {
						if(HasField(*Child, ChildRole::Type) || Ref != ChildRole::None && HasField(*Child, Ref)) continue;
						Pending.push_back(*Child);
					}
				}
				break;
			case BindingSyntax::MemberPart:
				if(GetBindingSyntax(GetParentOf(Node)) == BindingSyntax::MemberFunction && HasField(Node, ChildRole::Name)) {
					Names.push_back(Node);
				}
				break;
			case BindingSyntax::Member:
			case BindingSyntax::NamedMember:
			case BindingSyntax::Ignore:
				break;
			default:
				if(IsUncertain && IsNamed(Node)) *IsUncertain = true;
				break;
			}
		}
		// 終了
		return;
	}

	/**
	 * パターンの導入・代入名だけを所有する列で取得する関数
	 * パターンの検査数 P と，分類・フィールド照会で子を辿る総量 C に対し O(P + C)
	 * @param Pattern パターンのノード
	 * @param IsUncertain 未解釈のパターンが在るかの格納先（不要なら無）
	 * @return 構文順の名前（未解釈の部分は `IsUncertain` に記録）
	 * @throws std::bad_alloc 名前又はパターンの作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 名前又はパターンの作業列の要素数上限を超える場合
	 * @throws std::out_of_range 走査するノードがノード表に無い場合（内部の不変条件の破壊）
	 */
	std::vector<NodeId> SyntaxModel::GetBindingNames(const NodeId Pattern, bool *const IsUncertain) const {
		// 単独の照会では返す列を所有し，同じ収集処理を通す
		std::vector<NodeId> Names, Pending;
		CollectBindingNames(Pattern, Names, Pending, IsUncertain);
		// 導入・再代入名の返戻
		return Names;
	}

	/**
	 * 現在の導入位置が使う名前空間の取得関数
	 * 型と値を同じ綴りでインデックスしても，各利用は対応する名前空間だけを探索する
	 * コンストラクターの本体を探す直接の子の数 C に対し O(1 + C)
	 * @param Name 名前のノード
	 * @return 普通の値の利用又は定義が供給する導入の名前空間
	 * @throws std::out_of_range 照会するノード又は子の識別子がノード表に無い場合
	 */
	BindingNamespace SyntaxModel::GetBindingNamespace(const NodeId Name) const {
		// 現在の導入位置が使う名前空間の取得
		if(
			const KindDef *const Definition = GetDefOf(GetParentOf(Name));
			Definition && Definition->Binding == BindingSyntax::TypeParam
		// 型仮引数の供給する名前空間の返戻
		) return Definition->Bindings.Namespace;
		if(const NodeId Parent = GetParentOf(Name); Parent != NoNode && HasField(Name, ChildRole::Name)) {
			if(
				const KindDef &Kind = *GetNode(Parent).Kind.Def;
				Kind.Binding == BindingSyntax::ClassDecl || Kind.Binding == BindingSyntax::ClassExpr ||
				Kind.Binding == BindingSyntax::ModuleDecl
			// 値も供給するコンストラクター又は固定の名前空間の返戻
			) return HasValBindingConstructor(Parent) ? BindingNamespace::Val : Kind.Bindings.Namespace;
		}
		// 式とローカル導入が使う値の名前空間の返戻
		return BindingNamespace::Val;
	}

	/**
	 * 固定の供給契約に従う現在の仮引数の取得関数
	 * 外側の型が供給する仮引数の導入名を同一性に使い，導入先の範囲は関数自身に限定する
	 * 祖先の段数 H と調べた子の総数 C に対し O(H + C)
	 * @param Scope 仮引数を導入する関数
	 * @param Owner 仮引数の供給元の型の格納先（直接の導入なら無）
	 * @return 現在の仮引数の並び又は無
	 * @throws std::out_of_range 照会するノード又は子の識別子がノード表に無い場合
	 */
	NodeId SyntaxModel::GetBindingParams(const NodeId Scope, NodeId &Owner) const {
		// 固定の供給契約に従う現在の仮引数の取得
		Owner = NoNode;
		NodeId Params = GetFieldChild(Scope, ChildRole::Params);
		if(Params == NoNode && Is(Scope, Role::TypeMember)) {
			if(const NodeId Name = GetFieldChild(Scope, ChildRole::Name); GetBindingSyntax(Name) == BindingSyntax::Name) Params = Name;
		}
		if(Params == NoNode) {
			for(
				NodeId Head = GetFieldChild(Scope, ChildRole::Declarator);
				Head != NoNode;
				Head = GetFieldChild(Head, ChildRole::Declarator)
			) if(const NodeId Inner = GetFieldChild(Head, ChildRole::Params); Inner != NoNode) Params = Inner;
		}
		if(Params == NoNode) for(const NodeId Child : GetChildrenOf(Scope)) if(GetBindingSyntax(Child) == BindingSyntax::Params) {
			Params = Child;
			break;
		}
		// 自身が持つ仮引数の返戻
		if(Params != NoNode || GetNode(Scope).Kind.Def->Bindings.Params == BindingParamSrc::Direct) return Params;
		for(NodeId Up = GetParentOf(Scope); Up != NoNode; Up = GetParentOf(Up)) {
			const BindingSyntax Shape = GetBindingSyntax(Up);
			if(Shape == BindingSyntax::ClassDecl || Shape == BindingSyntax::ClassExpr) {
				Owner = Up;
				// 外側の型が供給する現在の仮引数の返戻
				return GetFieldChild(Up, ChildRole::Params);
			}
			// 別の関数又は項目の範囲を越えた供給を証明しない事の返戻
			if(IsBindingFunction(Up) || Shape == BindingSyntax::ModuleDecl) return NoNode;
		}
		// 仮引数の供給元が無い事の返戻
		return NoNode;
	}

	/**
	 * 仮引数・捕捉・内包表記の外側で評価する子の範囲の取得関数
	 * 直接の子の照会量 C と未取得の所属の収集量 L に対し O(C + L)
	 * @param Parent 評価の境界を持つ親
	 * @param Child 親の直接の子
	 * @return 外側の有効範囲，通常の継承なら無
	 * @throws std::bad_alloc 所属のメモリーを確保出来ない場合
	 * @throws std::length_error 所属の列の上限を超える場合
	 * @throws std::out_of_range ノードが表に無い場合
	 */
	NodeId SyntaxModel::GetOuterBindingScope(const NodeId Parent, const NodeId Child) const {
		// 評価の境界を持たない親の返戻
		if(Parent == NoNode) return NoNode;
		if(
			Is(Parent, Role::CaptureInitializer) && (HasField(Child, ChildRole::Right) || HasField(Child, ChildRole::Val)) ||
			GetRules().HasFunctionLocalBindings && GetBindingSyntax(Parent) == BindingSyntax::Param && HasField(Child, ChildRole::Val)
		) {
			const NodeId Scope = GetBindingScope(Parent);
			// 導入前に評価する初期値・既定値の外側の返戻
			return GetBindingScope(GetParentOf(Scope));
		}
		if(Is(Parent, Role::ComprehensionIteration) && HasField(Child, ChildRole::Right)) {
			if(const NodeId Scope = GetParentOf(Parent); GetFirstNamedChildWithRole(Scope, Role::ComprehensionIteration) == Parent) {
				// 内包表記の最初の反復対象の場合の外側の範囲の返戻
				return GetBindingScope(GetParentOf(Scope));
			}
		}
		// 通常の親の範囲を継承する子の返戻
		return NoNode;
	}

	/**
	 * 名前を探し始める範囲の取得関数
	 * 親から所属を継承し，名前を外側で評価するメンバー頭部を除く
	 * 通常側の再利用は O(1)，初回は所属表の追加と未取得の祖先の探索量に比例する
	 * @param Node 名前又は構造のノード
	 * @return 最も近い範囲（無なら根）
	 * @throws std::bad_alloc 所属表又は祖先の列を確保出来ない場合
	 * @throws std::length_error 所属表又は祖先の列の上限を超える場合
	 * @throws std::out_of_range 照会するノード又は子の識別子がノード表に無い場合
	 */
	NodeId SyntaxModel::GetBindingScope(const NodeId Node) const {
		#if defined(ShaveFormatRefFacts)
		// 名前を探し始める範囲の取得
		for(NodeId Up = Node; Up != NoNode; Up = GetParentOf(Up)) {
			// 導入前の評価範囲が定まった場合の返戻
			if(const NodeId Outer = GetOuterBindingScope(GetParentOf(Up), Up); Outer != NoNode) return Outer;
			// 最内の有効範囲の返戻
			if(IsBindingScope(Up) && !IsOuterBindingHead(Up, Node)) return Up;
		}
		// 最外の有効範囲の返戻
		return Root;
		#else
		// 空の照会は根へ解決する
		return Node == NoNode ? Root : GetBindingLocation(Node).Scope;
		#endif
	}

	/**
	 * 親から共有する束縛の所属の取得関数
	 * 初回は表の追加量 N と未取得の祖先数 H に対し O(N + H)，再利用時は O(1)
	 * @param Node 所属を求めるノード
	 * @return 最内の範囲・領域の所有者と，最内の関数又はモジュールの所属
	 * @throws std::bad_alloc 未取得の祖先の列を確保出来ない場合
	 * @throws std::length_error 祖先の列の上限を超える場合
	 */
	const BindingLocation &SyntaxModel::GetBindingLocation(const NodeId Node) const {
		// 確定済の所属の返戻
		if(Node < BindingPlaces.size() && BindingPlaces[Node].Scope != NoNode) return BindingPlaces[Node];
		// 未取得の所属の確定準備
		// 確定済の祖先から未取得の所属だけを内側へ継承する
		if(BindingPlaces.size() < Nodes.size()) BindingPlaces.resize(Nodes.size());
		// 祖先の照会が同じ作業列をネストして使う為，此の呼出の分を末尾に積み，添字で読む
		const size_t Base = BindingPlaceWork.size();
		for(NodeId Up = Node; Up != NoNode && BindingPlaces[Up].Scope == NoNode; Up = Nodes[Up].Parent) BindingPlaceWork.push_back(Up);
		for(size_t Idx = BindingPlaceWork.size(); Idx > Base;) {
			const NodeId Cur = BindingPlaceWork[--Idx];
			const NodeId Parent = Nodes[Cur].Parent;
			BindingLocation Place = Parent == NoNode ? BindingLocation{Root, Root, Root} : BindingPlaces[Parent];
			if(
				Parent != NoNode && GetBindingSyntax(Parent) == BindingSyntax::MemberFunction && HasField(Cur, ChildRole::Name) &&
				GetFieldChild(Parent, ChildRole::Name) == Cur
			) {
				const NodeId Outer = Nodes[Parent].Parent;
				Place = Outer == NoNode ? BindingLocation{Root, Root, Root} : BindingPlaces[Outer];
			}
			if(const NodeId Outer = GetOuterBindingScope(Parent, Cur); Outer != NoNode) Place.Scope = Outer;
			const BindingSyntax Shape = GetBindingSyntax(Cur);
			if(Cur == Root || IsBindingScope(Shape)) Place.Scope = Cur;
			if(Shape == BindingSyntax::ModuleDecl) Place.Owner = Place.Module = Cur;
			else if(IsBindingFunction(Shape) && Place.Owner == Place.Module) Place.Owner = Cur;
			// 書換の失効範囲を引く関数の所属は，メンバーの名前でも実際の親から継承する
			if(IsBindingFunction(Shape) || Shape == BindingSyntax::ModuleDecl) {
				Place.Frame = Cur;
				Place.FrameChild = NoNode;
			} else {
				const BindingLocation Above = Parent == NoNode ? BindingLocation() : BindingPlaces[Parent];
				Place.Frame = Above.Frame;
				Place.FrameChild = Above.Frame != NoNode && Above.Frame == Parent ? Cur : Above.FrameChild;
			}
			HasBindingVarBlocks = HasBindingVarBlocks || Shape == BindingSyntax::VarBlock;
			BindingPlaces[Cur] = Place;
		}
		BindingPlaceWork.resize(Base);
		// 確定済の所属の返戻
		return BindingPlaces[Node];
	}

	/**
	 * 現在の範囲の名前と供給元の共有取得関数
	 * 未収集の範囲の構築費用 Q に対し O(Q + 1)，再照会は期待値 O(1)
	 * @param Scope 名前の有効範囲
	 * @return 宣言・可視性・呼出の供給元を共有する記録
	 * @throws std::bad_alloc 範囲の記録を確保出来ない場合
	 * @throws std::length_error 範囲の表の上限を超える場合
	 * @throws std::out_of_range ノードが表に無い場合
	 */
	const SyntaxModel::BindingScope &SyntaxModel::GetBindingScopeFacts(const NodeId Scope) const {
		// 束縛範囲の事実の照会
		#if defined(ShaveFormatRefFacts)
		if(CurrentBindingRead) {
			std::unordered_map<NodeId, BindingScope> &Scopes = CurrentBindingRead->Scopes;
			const std::unordered_map<NodeId, BindingScope>::const_iterator Found = Scopes.find(Scope);
			// 此の収集で既に求めた宣言の返戻
			if(Found != Scopes.end()) return Found->second;
			// 同じ収集中に必要な宣言を１度だけ直接求めた結果の返戻
			return Scopes.emplace(Scope, BuildBindingScope(Scope)).first->second;
		}
		const std::shared_ptr<const BindingScope> Result = std::make_shared<const BindingScope>(BuildBindingScope(Scope));
		RefFacts.push_back(Result);
		// 独立に収集した範囲の返戻
		return *Result;
		#else
		// 現在の範囲の共有記録の返戻
		if(const BindingScope *const Found = BindingScopes.Find(Scope)) return *Found;
		const BindingScope &Built = BindingScopes.Emplace(Scope, BuildBindingScope(Scope));
		MarkBindingScopeHolder(Scope);
		if(Built.ParamOwner != NoNode) ParamScopes.emplace(Built.ParamOwner, Scope);
		if(Built.SourceOwner != NoNode) SourceReaders[Built.SourceOwner].insert(Scope);
		// 同じ宣言収集の記録の返戻
		return Built;
		#endif
	}

	/**
	 * 束縛の収集と照会が共有する補助の照会の取得関数
	 * 制御の流れの控えを使わない照会（供給元・代入先・呼出の先頭名・導入位置の比較）だけに使い，呼出毎に作り直さない
	 * O(1)
	 * @return 此の構文を照会する制御の流れ
	 * @throws std::bad_alloc 照会の状態を確保出来ない場合
	 */
	const ControlFlow &SyntaxModel::GetBindingFlow() const {
		// 未作成又は別の構文からコピーした照会の作り直し
		if(!BindingFlow || &BindingFlow->Syntax != this) BindingFlow = std::make_shared<const ControlFlow>(*this);
		// 共有する照会の返戻
		return *BindingFlow;
	}

	/**
	 * 束縛に作用する書換迄保持する利用集合の取得関数
	 * 通常側は保持済の集合を再利用し，基準側は各呼出で再収集する
	 * 必要な領域の収集量 R に対し期待値 O(1 + R)
	 * @param Owner 利用集合の所有者
	 * @return 束縛に作用する書換迄有効な集合
	 * @throws std::bad_alloc 利用集合の再収集又は領域表の登録のメモリーを確保出来ない場合
	 * @throws std::length_error 再収集する名前の文字数又は走査・宣言・関数列の要素数上限を超える場合
	 * @throws std::out_of_range ノードがノード表に無い場合，又は所属範囲が収集済の対応表に無い場合
	 */
	const SyntaxModel::BindingRegion &SyntaxModel::GetBindingRegion(const NodeId Owner) const {
		// 束縛に作用する書換迄保持する利用集合の取得
		#if defined(ShaveFormatRefFacts)
		if(CurrentBindingRead) {
			std::unordered_map<NodeId, BindingRegion> &Regions = CurrentBindingRead->Regions;
			const std::unordered_map<NodeId, BindingRegion>::const_iterator Found = Regions.find(Owner);
			// 此の収集で既に求めた利用集合の返戻
			if(Found != Regions.end()) return Found->second;
			// １回の収集だけが使い，書換の前に破棄する利用集合の返戻
			return Regions.emplace(Owner, BuildBindingRegion(Owner)).first->second;
		}
		// 呼出中に取得済の参照を保つ基準側の利用集合（テスト専用の構築だけが持つ）
		const std::shared_ptr<const BindingRegion> Result = std::make_shared<const BindingRegion>(BuildBindingRegion(Owner));
		RefFacts.push_back(Result);
		// 取得済の参照を保つ照会結果の返戻
		return *Result;
		#else
		// 保持して居る利用集合の返戻
		if(const BindingRegion *const Found = BindingRegions.Find(Owner)) return *Found;
		// 現在構造から収集した利用集合の返戻
		const BindingRegion &Built = BindingRegions.Emplace(Owner, BuildBindingRegion(Owner));
		for(const NodeId Scope : Built.Dependencies) BindingReaders[Scope].insert(Owner);
		// 依存を登録した利用集合の返戻
		return Built;
		#endif
	}

	/**
	 * 最上位の束縛を捕捉する全関数の作用の集約関数
	 * 基準側は各照会が所有する新しい領域へ集約し，書換を跨いで利用しない
	 * 初回は関数数 F と作用数 U と領域収集量 Q に対し O(F + U + Q)，再利用時は O(1)
	 * @param Region 現在の最上位の領域
	 * @param KnownOwner 名前の照会で取得済の所有者
	 * @param KnownRegion 取得済の領域
	 * @return 各導入名への作用と未確定性を纏めた集合
	 * @throws std::bad_alloc 集合のメモリーを確保出来ない場合
	 * @throws std::length_error 集合の要素数上限を超える場合
	 * @throws std::out_of_range ノードがノード表に無い場合，又は所属範囲が収集済の対応表に無い場合
	 */
	const SyntaxModel::BindingUses &SyntaxModel::GetBindingCaptures(
		const BindingRegion &Region,
		const NodeId KnownOwner,
		const BindingRegion &KnownRegion
	) const {
		// 最上位の束縛を捕捉する全関数の作用の集約
		if(!Region.Captures) {
			BindingUses Captures(FactMemory.Get()); // 捕捉する全関数の作用を集める集合
			for(const NodeId Function : Region.Functions) {
				const BindingRegion &Uses = Function == KnownOwner ? KnownRegion : GetBindingRegion(Function);
				Captures.IsUncertain |= Uses.IsUncertain;
				for(const NodeId Write : Uses.Writes) Captures.Writes.insert(Write);
				for(const NodeId Ref : Uses.Refs) Captures.Refs.insert(Ref);
			}
			Region.Captures.emplace(std::move(Captures));
		}
		// 最上位の照会が共有する集合の返戻
		return *Region.Captures;
	}

	/**
	 * 使用する名前の可視位置のインデックスを共有する取得関数
	 * 位置を読まない遮蔽の候補には，インポート範囲と修飾毎の表を作らない
	 * 同名の導入数 D に対し初回期待値 O(D)，再照会は期待値 O(1)
	 * @param Index 有効範囲で共有する導入のインデックス
	 * @param NameIdx 比較用の名前の番号
	 * @return インポート範囲と修飾毎の宣言位置
	 * @throws std::bad_alloc 宣言位置の表又は列を確保出来ない場合
	 * @throws std::length_error 宣言位置の表又は列の要素数上限を超える場合
	 * @throws std::out_of_range 名前の番号が収集済の表に無い場合
	 */
	const CallableImports &SyntaxModel::GetBindingSourcePositions(const CallableIndex &Index, const uint32_t NameIdx) const {
		// 参照する構文の取得
		const SyntaxModel &Syntax = *this;
		// 収集済の名前の位置の返戻
		if(
			const std::unordered_map<uint32_t, CallableImports>::const_iterator Found = Index.Positions.find(NameIdx);
			Found != Index.Positions.end()
		) return Found->second;
		const std::vector<CallableIntroduction> &Decls = Index.Names.at(NameIdx);
		CallableImports Imports;
		for(size_t Pos = 0; Pos < Decls.size(); ++Pos) {
			const CallableIntroduction &Decl = Decls[Pos];
			const NodeId Import =
			Syntax.GetRules().HasNamespaceFunctionImports ? Syntax.GetNode(Decl.Name).Facts.GetExtra().ImportScope : NoNode;
			CallablePositions &Positions = Imports[Import][Decl.Member];
			if(Decl.IsOuterWrite) {
				std::vector<CallablePosition> &Outer = Positions.Outer[GetBindingFact(Decl.Name).Decl];
				Outer.push_back({Pos, (Outer.empty() ? 0 : Outer.back().CustomCount) + Decl.IsCustomDefinition});
				continue;
			}
			if(Decl.IsSequential) {
				Positions.Sequential.push_back(
					{Pos, (Positions.Sequential.empty() ? 0 : Positions.Sequential.back().CustomCount) + Decl.IsCustomDefinition}
				);
				continue;
			}
			// 同じ名前ノードの重複した登録は，元の先頭の導入を選ぶ
			if(!Positions.Ordered.empty() && Decls[Positions.Ordered.back().Decl].Name == Decl.Name) continue;
			Positions.Ordered.push_back(
				{Pos, (Positions.Ordered.empty() ? 0 : Positions.Ordered.back().CustomCount) + Decl.IsCustomDefinition}
			);
			if(Decl.IsScopeWide) {
				Positions.Wide.push_back({Pos, (Positions.Wide.empty() ? 0 : Positions.Wide.back().CustomCount) + Decl.IsCustomDefinition});
			}
		}
		// 途中の失敗では共有表を変更せず，完成した位置の表の返戻
		return Index.Positions.emplace(NameIdx, std::move(Imports)).first->second;
	}

	/**
	 * 移動・分類変更が影響する部分木の所属の失効関数
	 * 取得済の所属を持つ変更部分木のノード数 N に対し O(N)
	 * @param Node 変更する部分木
	 * @throws std::bad_alloc 走査の列を確保出来ない場合
	 * @throws std::length_error 走査の列の上限を超える場合
	 */
	void SyntaxModel::InvalidateBindingLocation(const NodeId Node) {
		// 所属を無効化する親の検査
		// 未取得の親の場合の終了
		if(Node == NoNode) return;
		++BindingChainSerial;
		// 部分木の取得済の所属の失効
		HasStoppedTraversal(
			*this,
			Node,
			[&](const NodeId Cur) -> WalkStep {
				// 取得済の所属と根の失効
				const bool HasPlace = Cur < BindingPlaces.size() && BindingPlaces[Cur].Scope != NoNode;
				const bool HasTree = Cur < TreeRoots.size() && TreeRoots[Cur] != NoNode;
				// 何れも未取得の部分木を辿らない事の返戻
				if(!HasPlace && !HasTree) return WalkStep::Skip;
				if(HasPlace) BindingPlaces[Cur] = BindingLocation();
				if(HasTree) TreeRoots[Cur] = NoNode;
				// 子の所属も失効する事の返戻
				return WalkStep::Descend;
			}
		);
		// 終了
		return;
	}

	/**
	 * 照合の対象を可変借用するパターンかの判定関数
	 * パターン内のノード数 P と，語の照合の総費用 L に対し O(P + L)
	 * @param Pattern 照合又は導入のパターン
	 * @return 参照を束縛する可変のパターンが在れば `true`
	 * @throws std::bad_alloc パターンを探索する作業列のメモリーを確保出来ない場合
	 * @throws std::length_error パターンを探索する作業列の要素数上限を超える場合
	 */
	bool SyntaxModel::HasMutableBindingBorrow(const NodeId Pattern) const {
		// 何れかの部分のパターンが可変借用するかの返戻
		return Core::SyntaxModel::HasNodeMatching(
			*this,
			Pattern,
			[&](const NodeId Sub) -> bool {
				// 参照を束縛するパターンの可変指定の有無の返戻
				return Is(Sub, Role::RefBindingPattern) && HasWordChild(Sub, Word::RefBinding) && (
					Is(Sub, Role::RefPattern) ?
					Is(GetNamedChild(Sub, 0), Role::MutablePattern) :
					GetFirstNamedChildWithRole(Sub, Role::MutableSpecifier) != NoNode
				);
			}
		);
	}

	/**
	 * 最外の関数・独立した項目又は根の取得関数
	 * クロージャーの捕捉先と利用集合を同じ領域で扱い，別の関数のローカル名を混同しない
	 * 通常側の再利用は O(1)，初回は所属表の追加と未取得の祖先の探索量に比例する
	 * @param Node 名前又は有効範囲
	 * @return 最外の関数又は独立した項目の範囲，何方も無なら根
	 * @throws std::bad_alloc 所属表又は祖先の列を確保出来ない場合
	 * @throws std::length_error 所属表又は祖先の列の上限を超える場合
	 * @throws std::out_of_range 照会するノード又は子の識別子がノード表に無い場合
	 */
	NodeId SyntaxModel::GetBindingRegionOwner(const NodeId Node) const {
		#if defined(ShaveFormatRefFacts)
		// 最外の関数・独立した項目又は根の取得
		NodeId Owner = Root;
		for(NodeId Up = Node; Up != NoNode; Up = GetParentOf(Up)) {
			if(IsBindingFunction(Up) && !IsOuterBindingHead(Up, Node)) Owner = Up;
			if(GetBindingSyntax(Up) == BindingSyntax::ModuleDecl) {
				if(Owner == Root) Owner = Up;
				break;
			}
		}
		// 利用集合の所有者の返戻
		return Owner;
		#else
		// 空の照会は根へ解決する
		return Node == NoNode ? Root : GetBindingLocation(Node).Owner;
		#endif
	}

	/**
	 * 現在の構造から名前を収集する関数
	 * 関数自身では仮引数と頭部の導入名を収集し，本体の宣言は本体の範囲で収集する
	 * 本体等の範囲では，関数の範囲へ属する宣言だけを内側のブロックからも収集する
	 * 製品側は同じ走査で出会う未収集のネストした範囲も収集して範囲の表へ登録し，各ノードを１度だけ辿る
	 * 範囲・パターン・綴りの総走査量 S，名前の数 K，祖先の総走査量 A に対し期待値 O(S + K + A)
	 * @param Scope 名前を導入する範囲
	 * @return 名前のインデックスと未確定な名前供給の有無
	 * @throws std::bad_alloc 名前インデックス・宣言列又は作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 宣言列又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range 走査するノードがノード表に無い場合（内部の不変条件の破壊）
	 */
	SyntaxModel::BindingScope SyntaxModel::BuildBindingScope(const NodeId Scope) const {
		// 現在の構造から名前を収集
		// １つの範囲の収集の状態
		struct Collection {
			NodeId Scope = NoNode; // 名前を導入する範囲
			BindingSyntax Shape = BindingSyntax::None; // 範囲の束縛の分類
			bool HasFunctionBindings = false; // 関数全体の束縛を本体の範囲へ導入するか
			bool ShouldCollectFunctionDecls = false; // ネストしたブロックからも関数の範囲の宣言を収集するか
			bool HasWalk = true; // 頭部の後に子を辿るか（本体を別に収集する関数は辿らない）
			std::shared_ptr<CallableIndex> Sources{}; // 同じ収集で確定する呼出の供給元
			BindingScope Result; // 範囲が導入する名前
			std::pmr::unordered_set<uint32_t> Seen; // 関数全体の束縛の最初の代入より前に現れた名前
			std::optional<std::unordered_set<uint32_t>> HeadNames{}; // 短縮宣言が代入し得る，範囲と一体の仮引数・型の分岐の別名（最初の照会で収集する）
			std::pmr::unordered_map<uint64_t, bool> Constants; // 最下位ビットが０なら導入時，１なら祖先として読む結果

			/**
			 * 束縛の事実のメモリーから確保する収集の状態の生成関数
			 * @param Memory 束縛の事実のメモリー
			 */
			explicit Collection(std::pmr::memory_resource *const Memory) : Result(Memory), Seen(Memory), Constants(Memory) {} // 各表のリソースの設定
		};
		std::pmr::memory_resource *const Memory = FactMemory.Get();
		const ControlFlow &Flow = GetBindingFlow();
		const bool HasConstantDecl = !GetRules().GetSpelling(Word::ConstantDecl).empty();
		std::pmr::unordered_map<NodeId, ControlFlow::SuppliedVals> Vals(Memory); // 宣言毎に共有する値
		std::pmr::vector<Collection> Collections(Memory); // 同じ走査で収集する範囲毎の状態
		std::pmr::vector<std::pair<NodeId, bool>> ConstantWork(Memory); // 導入名の祖先の定数指定を積む再使用の作業列
		std::vector<NodeId> Names, Patterns, NamedVals; // 同じ範囲の導入毎に再使用する名前・パターンと，内包表記の中の代入式を探す作業列
		// 名前の導入位置と可視範囲の登録
		const auto Add = [&](
			const size_t Idx,
			const NodeId Pattern,
			const NodeId Site,
			const bool IsOrdered,
			const bool IsFunctionScoped = false,
			const NodeId VisibleWithin = NoNode,
			const BindingVisibility Visibility = BindingVisibility::Lexical
		) -> void {
			// 束縛する名前と不確定状態の収集
			Collection &Cur = Collections[Idx];
			BindingScope &Result = Cur.Result;
			bool IsUncertain = false;
			CollectBindingNames(Pattern, Names, Patterns, &IsUncertain);
			Result.HasUncertainNames |= IsUncertain;
			for(const NodeId Name : Names) {
				if(!GetNode(Name).Facts.NameIdx) {
					Result.HasUncertainNames = true;
					continue;
				}
				const uint32_t NameIdx = GetCmpNameIdx(Name);
				// 関数全体の同じローカル名への代入は新しい束縛を導入しない
				if(
					IsFunctionScoped && Cur.HasFunctionBindings && (
						Result.Names.contains(NameIdx) ||
						!GetRules().HasFunctionLocalBindings && Is(Site, Role::FirstAssignmentBinding) && Cur.Seen.contains(NameIdx)
					)
				) continue;
				const auto [Constant, IsNew] = Cur.Constants.try_emplace(uint64_t{Site} << 1, false);
				bool &IsConstant = Constant->second;
				if(IsNew && HasConstantDecl && GetBindingSyntax(Site) != BindingSyntax::TypeParam) {
					const NodeId NameOwner = GetParentOf(Name);
					std::pmr::vector<std::pair<NodeId, bool>> &PendingConstants = ConstantWork;
					PendingConstants.clear();
					bool HasAncestorConstant = false;
					NodeId Below = NoNode; // 祖先の子の内，導入の構文を含む物（定数の指定は其の前に在る）
					// 文の並びに達すれば，其の前の兄弟は別の宣言である
					for(
						NodeId Owner = Site;
						Owner != NoNode && Owner != Cur.Scope && !IsBindingFunction(Owner) && !Is(Owner, Role::InnerFunctionStmts);
						Below = Owner, Owner = GetParentOf(Owner)
					) {
						if(Owner != Site && Owner != NameOwner) if(
							const std::pmr::unordered_map<uint64_t, bool>::const_iterator Known = Cur.Constants.find(uint64_t{Owner} << 1 | 1);
							Known != Cur.Constants.end()
						) {
							HasAncestorConstant = Known->second;
							break;
						}
						bool HasConstant = false;
						for(const NodeId Child : GetChildrenOf(Owner)) {
							if(
								Child == Name || Child == Below || HasField(Child, ChildRole::Val) || HasField(Child, ChildRole::Right) ||
								Is(Child, Role::VarDeclarator) || Is(Child, Role::VarDecl) || HasField(Child, ChildRole::Body)
							) break;
							HasConstant |= HasStoppedTraversal(
								*this,
								Child,
								[&](const NodeId Part) -> WalkStep {
									const BindingSyntax Shape = GetBindingSyntax(Part);
									// 別の宣言・範囲の中の指定は此の宣言に掛からず，降りない事の返戻
									if(IsBindingScope(Shape) || Shape == BindingSyntax::Decl || Shape == BindingSyntax::Declarator) return WalkStep::Skip;
									// 定数の指定で走査を止めるかの返戻
									return !GetChildCount(Part) && IsWord(Part, Word::ConstantDecl) ? WalkStep::Stop : WalkStep::Descend;
								}
							);
						}
						PendingConstants.emplace_back(Owner, HasConstant);
					}
					// 導入名で探索を止める結果と，外側の導入を祖先として読む結果を区別する
					for(const std::pair<NodeId, bool> &Part : PendingConstants | std::views::reverse) {
						HasAncestorConstant |= Part.second;
						if(Part.first != Site && Part.first != NameOwner) Cur.Constants.emplace(uint64_t{Part.first} << 1 | 1, HasAncestorConstant);
					}
					IsConstant = HasAncestorConstant;
				}
				Flow.CollectBindingSource(Cur.Scope, Name, Site, Cur.Sources->Names, Vals[Site]);
				const CallableNames::const_iterator Source = Cur.Sources->Names.find(NameIdx);
				const bool IsSequential = Source != Cur.Sources->Names.end() && !Source->second.empty() && Source->second.back().IsSequential;
				const BindingDecl Decl{Name, Site, IsOrdered || IsSequential, IsFunctionScoped, VisibleWithin, Visibility, IsConstant};
				if(GetBindingNamespace(Name) == BindingNamespace::Val) Result.Names[NameIdx].push_back(Decl);
				else Result.TypeNames[NameIdx].push_back(Decl);
				// 同じ項目の型の導入も保ち，値のコンストラクターと型の利用を別のインデックスへ入れる
				if(HasValBindingConstructor(Site)) Result.TypeNames[NameIdx].push_back(Decl);
			}
			// 終了
			return;
		};
		// 短縮宣言の名前の登録
		// 同じ範囲，其の関数の仮引数，又は其の節の型の分岐の別名に在る名前には代入し，残りの名前だけを導入する
		const auto AddShort = [&](const size_t Idx, const NodeId Pattern, const NodeId Site) -> void {
			// 左辺の名前の収集
			Collection &Cur = Collections[Idx];
			bool IsUncertain = false;
			CollectBindingNames(Pattern, Names, Patterns, &IsUncertain);
			Cur.Result.HasUncertainNames |= IsUncertain;
			const std::vector<NodeId> Targets = Names;
			if(!Cur.HeadNames) {
				Cur.HeadNames.emplace();
				const NodeId Head = GetParentOf(Cur.Scope);
				const bool IsFunction = Cur.Scope != Root && IsBindingFunction(GetBindingSyntax(Head));
				if(IsFunction || Is(Head, Role::TypeSwitch)) for(const NodeId Part : GetChildrenOf(Head)) {
					if(IsFunction ? GetBindingSyntax(Part) != BindingSyntax::Params : !HasField(Part, ChildRole::Alias)) continue;
					CollectBindingNames(Part, Names, Patterns, nullptr);
					for(const NodeId Name : Names) if(GetNode(Name).Facts.NameIdx) Cur.HeadNames->insert(GetCmpNameIdx(Name));
				}
			}
			for(const NodeId Name : Targets) {
				if(
					const uint32_t NameIdx = GetNode(Name).Facts.NameIdx ? GetCmpNameIdx(Name) : 0;
					NameIdx && (Cur.Result.Names.contains(NameIdx) || Cur.HeadNames->contains(NameIdx))
				) Flow.CollectBindingSource(Cur.Scope, Name, Site, Cur.Sources->Names, Vals[Site]);
				else Add(Idx, Name, Site, GetRules().HasOrderedBindings);
			}
			// 終了
			return;
		};
		// 範囲の頭部の名前の収集と，子を辿るかの確定
		const auto Begin = [&](const NodeId Node) -> void {
			// 範囲の分類と収集の準備
			const size_t Idx = Collections.size();
			Collection &Cur = Collections.emplace_back(Memory);
			BindingScope &Result = Cur.Result;
			const BindingSyntax Shape = GetBindingSyntax(Node);
			Cur.Scope = Node;
			Cur.Shape = Shape;
			Cur.HasFunctionBindings = GetRules().HasFunctionLocalBindings || Is(Node, Role::FunctionBindingScope);
			Cur.Sources = std::make_shared<CallableIndex>();
			Result.Sources = Cur.Sources;
			// 頭部の型仮引数は定義の可視範囲へ１度だけ導入し，本体の宣言の収集とは分ける
			for(const NodeId Child : GetChildrenOf(Node)) {
				if(Is(Child, Role::GenericParams)) for(const NodeId Param : GetChildrenOf(Child)) {
					if(GetBindingSyntax(Param) == BindingSyntax::TypeParam) Add(Idx, Param, Param, false);
				}
			}
			if(IsBindingFunction(Shape)) {
				const NodeId Params = GetBindingParams(Node, Result.ParamOwner);
				Result.HasUncertainNames = Params == NoNode && GetNode(Node).Kind.Def->Bindings.Params == BindingParamSrc::EnclosingType;
				if(
					const BindingSyntax ParamShape = GetBindingSyntax(Params);
					ParamShape == BindingSyntax::Name || ParamShape == BindingSyntax::Param
				) Add(Idx, Params, Node, false);
				else if(Params != NoNode) {
					for(const NodeId Param : GetChildrenOf(Params)) {
						if(!IsNamed(Param)) continue;
						// フィールドを持たない既定値は仮引数と兄弟に現れる為，導入する構造だけを読む
						if(
							const BindingSyntax ParamShape = GetBindingSyntax(Param);
							GetRules().HasOrderedBindings && ParamShape != BindingSyntax::Param && ParamShape != BindingSyntax::NamePattern &&
							ParamShape != BindingSyntax::Pattern && ParamShape != BindingSyntax::Params &&
							!(GetRules().HasBareBindingParams && ParamShape == BindingSyntax::Name)
						) continue;
						Add(Idx, Param, Node, false);
					}
				}
				// 受手と戻値の名前も，仮引数と同じ範囲へ導入する
				for(const ChildRole Field : {ChildRole::Object, ChildRole::Result}) {
					const NodeId Parts = GetFieldChild(Node, Field);
					if(Parts != Params && GetBindingSyntax(Parts) == BindingSyntax::Params) {
						for(const NodeId Param : GetChildrenOf(Parts)) if(IsNamed(Param)) Add(Idx, Param, Param, false);
					}
				}
				if(
					Shape != BindingSyntax::Closure && !GetRules().ImplicitFunctionBinding.empty() &&
					!Result.Names.contains(ImplicitFunctionNameIdx)
				) Result.Names[ImplicitFunctionNameIdx].push_back({Node, Node, false});
				if(Shape == BindingSyntax::NamedExpr) {
					if(
						const NodeId Name = GetFieldChild(Node, ChildRole::Name);
						Name != NoNode && (!GetNode(Name).Facts.NameIdx || !Result.Names.contains(GetCmpNameIdx(Name)))
					) Add(Idx, Name, Node, false);
				}
				Result.HasImplicitParam = Shape == BindingSyntax::Closure && !GetRules().ImplicitBindingParam.empty() && Params == NoNode &&
				!HasTokenRoleChild(Node, Role::RightArrowToken);
				Result.HasUnknownReceiver = Result.HasUnknownReceiver || Shape == BindingSyntax::Closure && GetRules().HasLocalBindingPriority;
				// 非単純な仮引数の既定値の環境と，本体の `var` の環境を区別する
				Result.HasSeparateParams = Params != NoNode && Core::SyntaxModel::HasNodeMatching(
					*this,
					Params,
					[&](const NodeId Part) -> bool {
						// 仮引数の束縛構造の照会
						const BindingSyntax ParamPart = GetBindingSyntax(Part);
						// 非単純な仮引数の有無の返戻
						return ParamPart == BindingSyntax::DefaultPattern || ParamPart == BindingSyntax::RestPattern ||
						ParamPart == BindingSyntax::Pattern || ParamPart == BindingSyntax::Param && GetFieldChild(Part, ChildRole::Val) != NoNode;
					}
				);
				// 捕捉の初期化名は関数の本体から共有する
				for(const NodeId Child : GetChildrenOf(Node)) {
					if(Is(Child, Role::CaptureList)) for(const NodeId Capture : GetChildrenOf(Child)) {
						if(Is(Capture, Role::CaptureInitializer)) Add(Idx, GetFieldChild(Capture, ChildRole::Left), Capture, false);
					}
				}
				// 本体も同じ範囲へ導入する関数以外の頭部の名前だけで終える
				if(!Cur.HasFunctionBindings) {
					Cur.HasWalk = false;
					// 終了
					return;
				}
			}
			if(Shape == BindingSyntax::ClassExpr) if(const NodeId Name = GetFieldChild(Node, ChildRole::Name); Name != NoNode) {
				Add(Idx, Name, Node, false);
			}
			if(Shape == BindingSyntax::ClassDecl || Shape == BindingSyntax::ClassExpr) {
				for(const NodeId Child : GetChildrenOf(Node)) if(GetBindingSyntax(Child) == BindingSyntax::Params) {
					for(const NodeId Param : GetChildrenOf(Child)) if(GetBindingSyntax(Param) == BindingSyntax::ConstructorParam) {
						const NodeId Marker = GetFirstNamedChildWithRole(Param, Role::BindingMarker);
						const bool IsProperty = IsWord(Marker, Word::ImmutableBinding) || IsWord(Marker, Word::ReassignableBinding);
						Add(Idx, Param, Param, false, false, NoNode, IsProperty ? BindingVisibility::ConstructorMember : BindingVisibility::Init);
					}
				}
			}
			Result.HasUnknownReceiver = Result.HasUnknownReceiver || Shape == BindingSyntax::DynamicScope ||
			Shape == BindingSyntax::ClassBody && GetRules().HasMemberBindingReceiver;
			if(Shape == BindingSyntax::Catch) {
				NodeId Param = GetFieldChild(Node, ChildRole::Params);
				if(Param == NoNode) Param = GetFieldChild(Node, ChildRole::Pattern);
				if(Param == NoNode) for(const NodeId Child : GetChildrenOf(Node)) {
					if(const BindingSyntax Part = GetBindingSyntax(Child); Part == BindingSyntax::Name || Part == BindingSyntax::Param) {
						Param = Child;
						break;
					}
				}
				if(Param != NoNode) Add(Idx, Param, Node, false);
			}
			if(Shape == BindingSyntax::Loop) {
				if(Is(Node, Role::ForRangeLoop)) {
					Add(Idx, GetFieldChild(Node, ChildRole::Declarator), Node, false, false, GetFieldChild(Node, ChildRole::Body));
				} else if(GetRules().HasOrderedBindings) {
					NodeId Body = GetFieldChild(Node, ChildRole::Body);
					if(Body == NoNode) for(const NodeId Child : GetChildrenOf(Node)) if(GetBindingSyntax(Child) == BindingSyntax::Block) {
						Body = Child;
					}
					NodeId Pattern = GetFieldChild(Node, ChildRole::Pattern);
					if(Pattern == NoNode) Pattern = GetFieldChild(Node, ChildRole::Name);
					if(Pattern != NoNode) Add(Idx, Pattern, Node, false, false, Body);
					else for(const NodeId Child : GetChildrenOf(Node)) {
						if(const BindingSyntax Part = GetBindingSyntax(Child); Part == BindingSyntax::NamePattern || Part == BindingSyntax::Pattern) {
							Add(Idx, Child, Node, false, false, Body);
						}
					}
				} else if(HasWordChild(Node, Word::ReassignableBinding) || HasWordChild(Node, Word::ImmutableBinding)) {
					Add(Idx, GetFieldChild(Node, ChildRole::Left), Node, false);
				}
			}
			if(Is(Node, Role::ComprehensionScope)) for(const NodeId Clause : GetChildrenOf(Node)) {
				if(Is(Clause, Role::ComprehensionIteration)) Add(Idx, GetFieldChild(Clause, ChildRole::Left), Clause, false);
			}
			Cur.ShouldCollectFunctionDecls = Node == Root || Shape == BindingSyntax::VarBlock;
			if(!Cur.ShouldCollectFunctionDecls) {
				const BindingSyntax ParentShape = GetBindingSyntax(GetParentOf(Node));
				Cur.ShouldCollectFunctionDecls = IsBindingFunction(ParentShape) || ParentShape == BindingSyntax::VarBlock;
			}
			// 終了
			return;
		};
		// 範囲毎の収集の訪問
		// 各ノードを１度だけ辿り，其のノードを訪れる範囲の収集の列（`Links` の連結）で各範囲の処理を行う
		std::pmr::vector<std::pair<uint32_t, uint32_t>> Links(Memory); // 範囲の収集の位置と，同じ列の次の要素の位置（末尾は最大値）
		std::pmr::vector<std::pair<NodeId, uint32_t>> Pending(Memory); // 訪問するノードと，其れを訪れる範囲の収集の列の先頭
		Begin(Scope);
		if(Collections.front().HasWalk) {
			Links.emplace_back(0, std::numeric_limits<uint32_t>::max());
			for(const NodeId Child : GetChildrenOf(Scope) | std::views::reverse) Pending.emplace_back(Child, 0);
		}
		while(!Pending.empty()) {
			const auto [Node, Head] = Pending.back();
			Pending.pop_back();
			const BindingSyntax Part = GetBindingSyntax(Node);
			const NodeId Direct = GetBindingScope(GetParentOf(Node));
			const bool IsUncertainNode =
			Is(Node, Role::Error) || GetNode(Node).Facts.HasUnreadNames || Is(Node, Role::UncertainLocalBindings) ||
			Is(Node, Role::TypeHintExternalBinding) || GetFirstNamedChildWithRole(Node, Role::ImportWildcard) != NoNode;
			for(uint32_t Link = Head; Link != std::numeric_limits<uint32_t>::max(); Link = Links[Link].second) {
				const uint32_t Idx = Links[Link].first;
				Collection &Cur = Collections[Idx];
				// インポートの導入と供給元も，同じ範囲の訪問で１度だけ登録する
				if(Direct == Cur.Scope) {
					CallableNames Imports;
					if(ProjectedImports.contains(Node)) {
						Flow.CollectImportedPaths(
							Node,
							[](const NodeId) -> bool {
								return false;
							},
							Imports
						);
					}
					for(auto &[Name, Introductions] : Imports) {
						std::pmr::vector<BindingDecl> &Decls = Cur.Result.Names[Name];
						for(const CallableIntroduction &Introduction : Introductions) {
							// 同じ導入が供給する複数の対象を別の宣言に数えない
							if(!Decls.empty() && Decls.back().Name == Introduction.Name) continue;
							Decls.push_back(
								{
									Introduction.Name,
									Node,
									Introduction.IsSequential ||
									GetRules().HasOrderedBindings && Cur.Scope != Root && Cur.Shape != BindingSyntax::ClassBody && !Introduction.IsScopeWide
								}
							);
						}
						std::vector<CallableIntroduction> &Target = Cur.Sources->Names[Name];
						Target.insert(Target.end(), std::make_move_iterator(Introductions.begin()), std::make_move_iterator(Introductions.end()));
					}
					Flow.CollectBindingChanges(Cur.Scope, Node, false, Cur.Sources->Names);
					if(Is(Node, Role::MacroRuleDef)) Add(Idx, GetFieldChild(Node, ChildRole::Name), Node, false);
					if(!Is(Node, Role::ImportedPathBinding) && GetNode(Node).Kind.Def->Bindings.ValueInput != ChildRole::Alias) {
						// 関数全体の束縛を共有する範囲では，別名も単純代入と同じ関数全体の導入にする
						if(const NodeId Alias = GetFieldChild(Node, ChildRole::Alias); Alias != NoNode && !Is(Node, Role::TypeSwitch)) {
							Add(Idx, Alias, Node, false, Cur.HasFunctionBindings);
						}
					}
				} else Flow.CollectBindingChanges(Cur.Scope, Node, true, Cur.Sources->Names);
				Cur.Result.HasUncertainNames |=
				IsUncertainNode || Cur.HasFunctionBindings && !GetChildCount(Node) && IsWord(Node, Word::DynamicScope);
			}
			if(
				Part == BindingSyntax::Ignore || Part == BindingSyntax::MemberPart || Part == BindingSyntax::TypeParam ||
				Is(Node, Role::ImportedPathBinding) || Is(Node, Role::ImportedMemberBinding) || Is(Node, Role::ImportedModuleBinding)
			) continue;
			// 関数の範囲の宣言の導入先は，何の範囲の収集でも同じ外側の範囲の連鎖から決まる
			NodeId DeclTarget = NoNode;
			const bool IsFunctionScopedDecl = Part == BindingSyntax::Decl && HasWordChild(Node, Word::FunctionScopedBinding);
			if(Part == BindingSyntax::Decl) {
				DeclTarget = Direct;
				while(IsFunctionScopedDecl && DeclTarget != Root) {
					if(
						const BindingSyntax ParentShape = GetBindingSyntax(GetParentOf(DeclTarget));
						IsBindingFunction(ParentShape) || GetBindingSyntax(DeclTarget) == BindingSyntax::VarBlock ||
						ParentShape == BindingSyntax::VarBlock
					) break;
					DeclTarget = GetBindingScope(GetParentOf(DeclTarget));
				}
			}
			const bool IsScope = IsBindingScope(Part);
			const bool IsOpaqueScope = IsScope && (
				IsBindingFunction(Part) || Part == BindingSyntax::ClassBody || Part == BindingSyntax::ClassDecl ||
				Part == BindingSyntax::ClassExpr || Part == BindingSyntax::ModuleDecl
			);
			uint32_t ChildHead = IsScope ? std::numeric_limits<uint32_t>::max() : Head;
			for(uint32_t Link = Head; Link != std::numeric_limits<uint32_t>::max(); Link = Links[Link].second) {
				const uint32_t Idx = Links[Link].first;
				Collection &Cur = Collections[Idx];
				if(
					Cur.HasFunctionBindings && !GetRules().HasFunctionLocalBindings && Part == BindingSyntax::Name && GetNode(Node).Facts.NameIdx &&
					GetBindingScope(Node) == Cur.Scope
				) Cur.Seen.insert(GetCmpNameIdx(Node));
				if(
					(
						Part == BindingSyntax::FunctionDecl || Part == BindingSyntax::MemberFunction || Part == BindingSyntax::ClassDecl ||
						Part == BindingSyntax::ModuleDecl
					) && Direct == Cur.Scope
				) {
					NodeId Name = GetFieldChild(Node, ChildRole::Name);
					if(Name == NoNode) for(const NodeId Child : GetChildrenOf(Node)) if(GetBindingSyntax(Child) == BindingSyntax::Name) {
						Name = Child;
						break;
					}
					if(Name == NoNode) Name = GetFieldChild(Node, ChildRole::Declarator);
					if(Name != NoNode) {
						Add(
							Idx,
							Name,
							Node,
							false,
							false,
							NoNode,
							GetRules().HasLocalBindingPriority && Cur.Shape == BindingSyntax::ClassBody ?
							BindingVisibility::Receiver :
							BindingVisibility::Lexical
						);
					}
				}
				if(Cur.HasFunctionBindings && Is(Node, Role::FirstAssignmentBinding) && Direct == Cur.Scope) {
					Add(Idx, GetFieldChild(Node, ChildRole::Left), Node, true, true);
				}
				// 代入式の名前は内包表記の範囲を越え，内包表記でない最も内側の範囲へ導入する
				if(Direct == Cur.Scope && !Is(Cur.Scope, Role::ComprehensionScope)) {
					if(Is(Node, Role::NamedVal)) {
						Add(Idx, GetFieldChild(Node, ChildRole::Name), Node, GetRules().HasOrderedBindings, Cur.HasFunctionBindings);
					} else if(Is(Node, Role::ComprehensionScope)) {
						NamedVals.assign(1, Node);
						while(!NamedVals.empty()) {
							const NodeId Part = NamedVals.back();
							NamedVals.pop_back();
							if(Is(Part, Role::NamedVal)) {
								Flow.CollectBindingChanges(Cur.Scope, Part, false, Cur.Sources->Names);
								Add(Idx, GetFieldChild(Part, ChildRole::Name), Part, GetRules().HasOrderedBindings, Cur.HasFunctionBindings);
							}
							// 内包表記でないネストした範囲の代入式は其の範囲の導入である
							if(Part != Node && IsBindingScope(Part) && !Is(Part, Role::ComprehensionScope)) continue;
							for(const NodeId Child : GetChildrenOf(Part) | std::views::reverse) NamedVals.push_back(Child);
						}
					}
				}
				if(GetRules().HasFunctionLocalBindings && Is(Node, Role::Loop) && Direct == Cur.Scope) {
					// 反復の対象を持たない条件の反復は名前を導入しない
					if(const NodeId Target = GetFieldChild(Node, ChildRole::Left); Target != NoNode) Add(Idx, Target, Node, false, true);
				}
				if(Part == BindingSyntax::Decl && DeclTarget == Cur.Scope) {
					const NodeId Val = GetFieldChild(Node, ChildRole::Val), Type = GetFieldChild(Node, ChildRole::Type);
					for(const NodeId Child : GetChildrenOf(Node)) {
						if(
							const BindingSyntax ChildShape = GetBindingSyntax(Child);
							Child != Val && Child != Type && IsBindingDeclarationPart(Child, ChildShape)
						) {
							Add(
								Idx,
								Child,
								ChildShape == BindingSyntax::Declarator ? Child : Node,
								GetRules().HasOrderedBindings && Cur.Shape != BindingSyntax::ClassBody,
								IsFunctionScopedDecl,
								NoNode,
								GetRules().HasLocalBindingPriority && Cur.Shape == BindingSyntax::ClassBody ?
								BindingVisibility::Receiver :
								BindingVisibility::Lexical
							);
						}
					}
				}
				if(Direct == Cur.Scope) {
					if(
						Is(Node, Role::ShortVarDecl) ||
						(Is(Node, Role::RangeClause) || Is(Node, Role::ReceiveStmt)) && HasTokenRoleChild(Node, Role::ShortAssignmentToken)
					) AddShort(Idx, GetFieldChild(Node, ChildRole::Left), Node);
					else if(HasField(Node, ChildRole::Alias) && Is(GetParentOf(Node), Role::TypeSwitch)) {
						// 別名は，選択の値の後の節だけで見える
						AddShort(Idx, Node, GetFieldChild(GetParentOf(Node), ChildRole::Val));
					} else if(Part == BindingSyntax::Declarator && GetBindingSyntax(GetParentOf(Node)) != BindingSyntax::Decl) {
						Add(Idx, Node, Node, GetRules().HasOrderedBindings, Cur.HasFunctionBindings);
					}
				}
				if(Part == BindingSyntax::Loop && HasWordChild(Node, Word::FunctionScopedBinding) && Cur.ShouldCollectFunctionDecls) {
					Add(Idx, GetFieldChild(Node, ChildRole::Left), Node, false, true);
				}
				if(Part == BindingSyntax::Import) for(const NodeId Child : GetChildrenOf(Node)) {
					if(GetBindingSyntax(Child) == BindingSyntax::Pattern) Add(Idx, Child, Node, false);
				}
				// ネストした範囲の中も辿る関数の範囲の収集だけを子へ引き継ぐ（列の順は訪問の結果に影響しない）
				if(IsScope && Cur.ShouldCollectFunctionDecls && !IsOpaqueScope) {
					Links.emplace_back(Idx, ChildHead);
					ChildHead = static_cast<uint32_t>(Links.size() - 1);
				}
			}
			#if !defined(ShaveFormatRefFacts)
			// 関数の範囲の収集が中も辿る未収集のネストした範囲は同じ走査で収集し，基準側は各範囲を独立に収集する
			if(ChildHead != std::numeric_limits<uint32_t>::max() && IsScope && !BindingScopes.Find(Node)) {
				Begin(Node);
				Links.emplace_back(static_cast<uint32_t>(Collections.size() - 1), ChildHead);
				ChildHead = static_cast<uint32_t>(Links.size() - 1);
			}
			#endif
			// 何れの範囲の収集も訪れない子を辿らない
			if(ChildHead == std::numeric_limits<uint32_t>::max()) continue;
			for(const NodeId Child : GetChildrenOf(Node) | std::views::reverse) Pending.emplace_back(Child, ChildHead);
		}
		// 宣言の順序と供給元の修飾は同じ収集の記録から確定する
		for(Collection &Cur : Collections) {
			// 頭部だけの関数の範囲は収集の記録を其の儘使う
			if(!Cur.HasWalk) continue;
			bool HasAliases = false;
			for(auto &[Name, Introductions] : Cur.Sources->Names) {
				// 導入の構文順を比較するソートの述語
				if(
					const auto IsBefore = [&](const CallableIntroduction &Left, const CallableIntroduction &Right) -> bool {
						return this->IsBefore(Left.Name, Right.Name);
					}; !WorkSort::IsSorted(std::span<const CallableIntroduction>(Introductions), IsBefore)
				) WorkSort::Stable(std::span(Introductions), IsBefore);
				for(size_t Position = 0; Position < Introductions.size(); ++Position) {
					const CallableIntroduction &Introduction = Introductions[Position];
					HasAliases = HasAliases || Introduction.AliasSrc != NoNode;
					if(!Introduction.Member.empty()) Cur.Sources->QualificationSizes[Name].insert(Introduction.Member.size());
					if(Introduction.Member.empty() || !Introduction.Target.empty()) continue;
					Cur.Sources->MemberSizes[Name].insert(Introduction.Member.size());
					Cur.Sources->MemberAssignments[Introduction.Member].emplace_back(Name, Position);
				}
			}
			// ハッシュ表の巡回順を，メンバー変更の短絡判定へ持ち込まない
			for(auto &[Member, Positions] : Cur.Sources->MemberAssignments) std::sort(Positions.begin(), Positions.end());
			if(HasAliases) Cur.Result.SourceOwner = GetBindingRegionOwner(Cur.Scope);
		}
		#if !defined(ShaveFormatRefFacts)
		// ネストした範囲の登録（収集中の照会が先に登録した範囲は其の結果を保つ）
		for(Collection &Cur : Collections | std::views::drop(1)) {
			if(BindingScopes.Find(Cur.Scope)) continue;
			const BindingScope &Built = BindingScopes.Emplace(Cur.Scope, std::move(Cur.Result));
			MarkBindingScopeHolder(Cur.Scope);
			if(Built.ParamOwner != NoNode) ParamScopes.emplace(Built.ParamOwner, Cur.Scope);
			if(Built.SourceOwner != NoNode) SourceReaders[Built.SourceOwner].insert(Cur.Scope);
		}
		#endif
		// 範囲が導入する名前の返戻
		return std::move(Collections.front().Result);
	}

	/**
	 * 束縛又は基底の可変性を必要とする対象の取得関数
	 * 直接の子の数 C，トークンの長さの和 L，借用パターンの走査量 P に対し O(C + L + P)
	 * @param Node 書込を構成するノード
	 * @param Shape 取得済の束縛の分類
	 * @return 更新対象のノード（導入又は対象外の演算なら無）
	 * @throws std::bad_alloc 借用パターンを探索する作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 借用パターンを探索する作業列の要素数上限を超える場合
	 * @throws std::out_of_range 走査するノードがノード表に無い場合（内部の不変条件の破壊）
	 */
	NodeId SyntaxModel::GetBindingWriteTarget(const NodeId Node, const BindingSyntax Shape) const {
		// 束縛又は基底の可変性を必要とする対象の取得
		switch(Shape) {
		case BindingSyntax::Declarator:
			// 関数全体で共有するローカル名への代入先の返戻
			// 短縮宣言の左辺の内，導入する名前は書込に数えない
			if(GetRules().HasFunctionLocalBindings || Is(Node, Role::ShortVarDecl)) return GetFieldChild(Node, ChildRole::Left);
			break;
		case BindingSyntax::Write:
			if(const NodeId Target = GetFieldChild(Node, ChildRole::Left); Target != NoNode) return Target;
			return GetNamedChild(Node, 0);
		case BindingSyntax::Update:
			return HasTokenChild(Node, GetRules().Operators.Increment) || HasTokenChild(Node, GetRules().Operators.Decrement) ?
			GetNamedChild(Node, 0) :
			NoNode;
		case BindingSyntax::Loop:
			return !GetRules().HasOrderedBindings && !HasWordChild(Node, Word::ReassignableBinding) &&
			!HasWordChild(Node, Word::ImmutableBinding) && !HasWordChild(Node, Word::FunctionScopedBinding) ?
			GetFieldChild(Node, ChildRole::Left) :
			NoNode;
		}
		// 受信と反復の頭部は，短縮宣言でなければ左辺の既存の名前へ代入する
		if((Is(Node, Role::RangeClause) || Is(Node, Role::ReceiveStmt)) && !HasTokenRoleChild(Node, Role::ShortAssignmentToken)) {
			// 左辺（無ければ対象無）の返戻
			return GetFieldChild(Node, ChildRole::Left);
		}
		// 基底の可変性を必要としない記法の返戻
		if(!GetRules().CanMutateBase) return NoNode;
		if(Is(Node, Role::BorrowExpr) && GetFirstNamedChildWithRole(Node, Role::MutableSpecifier) != NoNode) {
			// 可変借用の対象の返戻
			return GetFieldChild(Node, ChildRole::Val);
		}
		// 受手又は可変のクロージャーを呼ぶ対象の返戻
		if(Is(Node, Role::ReceiverMutationCall)) return GetNamedChild(Node, 0);
		// 照合の腕又は参照束縛が可変借用する対象の返戻
		if(
			const bool HasMutableValBorrow = Is(Node, Role::BorrowingMatch) && Core::SyntaxModel::HasChildMatching(
				*this,
				GetFieldChild(Node, ChildRole::Body),
				[&](const NodeId Arm) -> bool {
					// 可変借用する腕かの返戻
					return HasMutableBindingBorrow(GetFieldChild(Arm, ChildRole::Pattern));
				}
			) ||
			Is(Node, Role::MutablePatternBinding) && HasMutableBindingBorrow(GetFieldChild(Node, ChildRole::Pattern)); HasMutableValBorrow
		) return GetFieldChild(Node, ChildRole::Val);
		// 更新を構成しない普通のノードの返戻
		return NoNode;
	}

	/**
	 * 基底の変更を含む書込先の名前の取得関数
	 * フィールド・添字の受手を変更する記法では，分割した左辺の基底だけを取得する
	 * 同じ領域の前の左辺が子を辿り終えた部分木は辿らず，其の名前は前の左辺の結果として書込先に在る物とする
	 * 未収集の左辺の走査量 S と基底連鎖の未走査の段数 B に対し期待値 O(S + B)
	 * @param Target 更新対象のノード
	 * @param Names 現在の左辺が変更する名前の内，前の左辺で未収集の物の格納先（以前の内容は除く）
	 * @param Pending 再使用する左辺の作業列（以前の内容は除く）
	 * @param Collected 同じ領域で収集済の部分木と，其れが名前を持つかの控え
	 * @param IsUncertain 未解釈の左辺が在るかの格納先
	 * @throws std::bad_alloc 書込先の名前又は作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 書込先の名前又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range 走査するノードがノード表に無い場合（内部の不変条件の破壊）
	 */
	void SyntaxModel::CollectBindingWriteNames(
		const NodeId Target,
		std::vector<NodeId> &Names,
		std::vector<NodeId> &Pending,
		std::unordered_map<NodeId, bool> &Collected,
		bool &IsUncertain
	) const {
		// 束縛だけを更新する記法も同じ作業列を再使用する
		if(!GetRules().CanMutateBase) {
			CollectBindingNames(Target, Names, Pending, &IsUncertain);
			// 終了
			return;
		}
		IsUncertain = false;
		Names.clear();
		Pending.clear();
		Pending.push_back(Target);
		// 子を積んだノードと，其の時の作業列の長さ・名前の数・辿ったノードの数
		struct OpenNode {
			NodeId Node;
			size_t Depth;
			size_t Found;
			size_t Visited;
		};
		constexpr size_t SharedWriteSize = 32; // 控えを作る部分木の辿ったノードの数の下限（小さな部分木は辿り直す費用の方が小さい）
		std::vector<OpenNode> Opened;
		size_t Found = 0, Visited = 0; // 此の呼出の名前と収集済の部分木が持つ名前の数，辿ったノードの数
		NodeId FailedNext = NoNode, FailedBase = NoNode; // 基底を識別子へ辿れなかった経路の未処理の次のノードと，其の経路の終端
		// 子を全て処理したノードの収集結果の記録
		// 記録するノード数 K に対し期待値 O(K)
		// @param Remaining 現在の作業列の長さ
		// @throws std::bad_alloc 記録を確保出来ない場合
		const auto Close = [&](const size_t Remaining) -> void {
			// 作業列が其のノードの子を積む前の長さに戻った，大きな部分木の記録
			while(!Opened.empty() && Opened.back().Depth >= Remaining) {
				if(Visited - Opened.back().Visited >= SharedWriteSize) Collected.emplace(Opened.back().Node, Found > Opened.back().Found);
				Opened.pop_back();
			}
			// 終了
			return;
		};
		while(!Pending.empty()) {
			Close(Pending.size());
			const NodeId Node = Pending.back();
			Pending.pop_back();
			if(!IsNamed(Node)) continue;
			++Visited;
			// 識別子は其の儘書込先とし，部分木の控えを作らない
			if(Is(Node, Role::Identifier)) {
				Names.push_back(Node);
				++Found;
				continue;
			}
			// 同じ領域の前の左辺が子を辿り終えた部分木は，名前を書込先へ加えて居る為に辿らない
			if(!Collected.empty()) {
				if(const std::unordered_map<NodeId, bool>::const_iterator Known = Collected.find(Node); Known != Collected.end()) {
					Found += Known->second;
					continue;
				}
			}
			// 基底へ辿れなかった経路の途中のノードは，同じ終端で辿れない
			NodeId Base = Node == FailedNext ? FailedBase : Node;
			while(Base != NoNode && !Is(Base, Role::Identifier) && Is(Base, Role::MutationBaseTraversal)) Base = GetNamedChild(Base, 0);
			if(Is(Base, Role::Identifier)) {
				Names.push_back(Base);
				++Found;
				continue;
			}
			FailedBase = Base;
			FailedNext = Node == Base ? NoNode : GetNamedChild(Node, 0);
			if(FailedNext == Base) FailedNext = NoNode;
			if(const BindingSyntax Shape = GetBindingSyntax(Node); Shape == BindingSyntax::Ignore || Shape == BindingSyntax::MemberPart) {
				continue;
			}
			const std::span<const NodeId> Children = GetChildrenOf(Node);
			if(Children.empty()) IsUncertain = true;
			Opened.push_back({Node, Pending.size(), Found, Visited});
			Pending.insert(Pending.end(), Children.rbegin(), Children.rend());
		}
		Close(0);
		// 基底を解決出来ない左辺は作用無と断定しない
		IsUncertain |= !Found;
		// 終了
		return;
	}

	/**
	 * コンストラクターの初期化名が見える位置かの判定関数
	 * 基底の構築・委譲と既定値を頭部とし，本体の初期化子とは区別する
	 * 初期化式の中のクロージャーも同じ名前を捕捉し，メンバー関数・ゲッター・セッターの本体とは区別する
	 * 名前の祖先深度 H と，分類・フィールド照会で子を辿る総量 C に対し O(H + C)
	 * @param Scope 型の名前を導入する範囲
	 * @param Name 参照する名前
	 * @param ShouldIncludeBody 本体の初期化領域も照会するか
	 * @return 初期化領域とコンストラクター頭部の可視性
	 * @throws std::out_of_range 照会するノード又は子の識別子がノード表に無い場合
	 * @throws std::bad_alloc 構文・名前又は作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 文字列又は作業列の長さが格納先の上限を超える場合
	 */
	std::pair<bool, bool> SyntaxModel::GetBindingInitUse(
		const NodeId Scope,
		const NodeId Name,
		const bool ShouldIncludeBody
	) const {
		// コンストラクターの初期化名が見える位置かの判定
		NodeId Child = Name, Member = NoNode;
		for(NodeId Up = GetParentOf(Name); Up != NoNode; Child = Up, Up = GetParentOf(Up)) {
			if(Up == Scope) {
				const BindingSyntax Part = GetBindingSyntax(Child);
				// コンストラクター頭部の仮引数・基底の構築・委譲の位置の返戻
				if(Part == BindingSyntax::Params || Part == BindingSyntax::Initializer) return {true, true};
				// 型の初期化に属さない位置の返戻
				if(!ShouldIncludeBody || Part != BindingSyntax::ClassBody) return {false, false};
				const BindingSyntax Shape = GetBindingSyntax(Member);
				// 初期化領域か，メンバーの初期化式の中かの返戻
				return {
					Shape == BindingSyntax::Initializer ||
					Shape == BindingSyntax::Decl && HasNodeWithin(GetFieldChild(Member, ChildRole::Val), Name),
					false
				};
			}
			if(GetBindingSyntax(Up) == BindingSyntax::ClassBody) Member = Child;
		}
		// 対象の型の外側の返戻
		return {false, false};
	}

	/**
	 * 共有する宣言列から可視宣言と自己導入を解決する関数
	 * 初回の宣言数 D と順序の照会量 Q に対し期待値 O(D + Q)，再利用時は O(Q)
	 * @param Defs 現在の範囲の共有する宣言表
	 * @param Scope 宣言を導入する範囲
	 * @param Name 照会する名前
	 * @param Decls 同じ名前空間と綴りの宣言列
	 * @param NameIdx 比較名の番号
	 * @param Namespace 照会する名前空間
	 * @return 可視宣言と其の共有可否，自己導入の有無
	 * @throws std::bad_alloc 宣言のインデックスを確保出来ない場合
	 * @throws std::length_error 宣言のインデックスの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードが表に無い場合
	 */
	SyntaxModel::BindingSelection SyntaxModel::SelectBindingDecl(
		const BindingScope &Defs,
		const NodeId Scope,
		const NodeId Name,
		const BindingDecls &Decls,
		const uint32_t NameIdx,
		const BindingNamespace Namespace
	) const {
		// 束縛の導入の選択準備
		// 唯一の非順序付の自己導入は，可視区分の表を必要としない
		if(
			Decls.size() == 1 && Decls.front().Name == Name && !Decls.front().IsOrdered &&
			Decls.front().Visibility == BindingVisibility::Lexical
		// 同名の他の宣言が無い自己導入の返戻
		) return {&Decls.front(), nullptr, true, true, true};
		// 唯一の宣言は，順序と可視区分の表を作らず其の宣言だけで可視性を決める
		if(Decls.size() == 1) {
			const BindingDecl &Decl = Decls.front();
			BindingSelection Selected;
			Selected.IsDecl = Decl.Name == Name;
			if(Decl.IsOrdered) {
				Selected.Visible = Selected.IsDecl ? &Decl : nullptr;
				// 自己導入を優先する記法の返戻
				if(Selected.IsDecl && GetRules().HasOrderedBindingShadow) return Selected;
				// 自身の初期値を除き，使用位置より前に有効な導入か
				const bool IsVisible = (GetRules().HasBindingInInitializer || !HasNodeWithin(Decl.Site, Name)) &&
				IsBefore(GetRules().HasBindingInInitializer ? Decl.Name : Decl.Site, Name);
				if(IsVisible) Selected.Visible = &Decl;
				// 有効な導入と自己導入が重なる場合だけ共有せず，自己導入を優先する記法では共有する
				Selected.IsShared = !(IsVisible && Selected.IsDecl) || GetRules().HasOrderedBindingShadow;
				// 順序付の唯一の宣言の可視性の返戻
				return Selected;
			}
			if(Decl.Visibility == BindingVisibility::Lexical) {
				// 反復の本体の外の利用には反復名を見せない
				if(
					!(
						GetRules().HasOrderedBindings && GetBindingSyntax(Decl.Site) == BindingSyntax::Loop && !HasNodeWithin(Decl.VisibleWithin, Name)
					)
				) Selected.Visible = &Decl;
				// 範囲全体で可視の唯一の宣言の返戻
				return Selected;
			}
		}
		const uint64_t Key = static_cast<uint64_t>(NameIdx) << 1 | static_cast<uint64_t>(Namespace == BindingNamespace::Type);
		std::pmr::unordered_map<uint64_t, DeclIdx>::iterator Known = Defs.DeclIndexes.find(Key);
		if(Known == Defs.DeclIndexes.end()) {
			DeclIdx Built(FactMemory.Get()); // 同じ綴りの宣言列から作るインデックス
			for(size_t Pos = 0; Pos < Decls.size(); ++Pos) {
				const BindingDecl &Decl = Decls[Pos];
				Built.Sites.push_back(GetBindingSyntax(Decl.Site));
				Built.Introductions.emplace(Decl.Name, Pos);
				if(Decl.IsOrdered) {
					const size_t First =
					!Built.Ordered.empty() && Decls[Built.Ordered.back()].Site == Decl.Site ? Built.SiteFirst.back() : Built.Ordered.size();
					Built.Ordered.push_back(Pos);
					Built.SiteFirst.push_back(First);
				} else {
					Built.HasInit |= Decl.Visibility == BindingVisibility::Init;
					Built.HasConstructor |= Decl.Visibility == BindingVisibility::ConstructorMember;
					if(GetRules().HasOrderedBindings && Built.Sites.back() == BindingSyntax::Loop) {
						Built.HasLoop = true;
						Built.LoopBody = Decl.VisibleWithin;
					}
				}
			}
			Known = Defs.DeclIndexes.emplace(Key, std::move(Built)).first;
		}
		DeclIdx &Idx = Known->second;
		// 初期化・コンストラクター・反復本体の有限な可視区分
		const std::pair<bool, bool> InitUse =
		Idx.HasInit || Idx.HasConstructor ? GetBindingInitUse(Scope, Name, Idx.HasInit) : std::pair<bool, bool>(false, false);
		const bool IsInit = Idx.HasInit && InitUse.first, IsConstructor = Idx.HasConstructor && InitUse.second;
		const bool IsLoopBody = Idx.HasLoop && HasNodeWithin(Idx.LoopBody, Name);
		const size_t Ctx = static_cast<size_t>(IsInit) | static_cast<size_t>(IsConstructor) << 1 | static_cast<size_t>(IsLoopBody) << 2;
		if(!Idx.Contexts[Ctx]) {
			VisibleDecls Built(FactMemory.Get()); // 此の可視区分で見える宣言の位置
			for(size_t Pos = 0; Pos < Decls.size(); ++Pos) {
				const BindingDecl &Decl = Decls[Pos];
				if(
					Decl.IsOrdered || Decl.Visibility == BindingVisibility::Init && !IsInit ||
					GetRules().HasOrderedBindings && Idx.Sites[Pos] == BindingSyntax::Loop && !IsLoopBody
				) continue;
				if(
					Decl.Visibility == BindingVisibility::Receiver || Decl.Visibility == BindingVisibility::ConstructorMember && !IsConstructor
				) Built.Members.push_back(Pos);
				else {
					Built.Lexical.push_back(Pos);
					if(!Decl.IsFunctionScoped) Built.NonFunctionScoped.push_back(Pos);
					if(Idx.Sites[Pos] != BindingSyntax::FunctionDecl) Built.NonShadowItems.push_back(Pos);
				}
			}
			// 通常の１区分だけの照会では共有表の確保も行わない
			if(!Idx.FirstContext) {
				Idx.FirstContext = std::move(Built);
				Idx.Contexts[Ctx] = 1;
			} else {
				Defs.VisibleContexts.push_back(std::move(Built));
				Idx.Contexts[Ctx] = Defs.VisibleContexts.size() + 1;
			}
		}
		const VisibleDecls &Visible = Idx.Contexts[Ctx] == 1 ? *Idx.FirstContext : Defs.VisibleContexts[Idx.Contexts[Ctx] - 2];
		const std::pmr::unordered_map<NodeId, size_t>::const_iterator Introduction = Idx.Introductions.find(Name);
		const size_t Self = Introduction == Idx.Introductions.end() ? std::numeric_limits<size_t>::max() : Introduction->second;
		BindingSelection Selected;
		Selected.IsDecl = Self != std::numeric_limits<size_t>::max();
		// 宣言列の中の位置に達する要素数の取得
		const auto PrefixCount = [&](const std::pmr::vector<size_t> &Positions, const size_t Limit) -> size_t {
			// 二分探索での境界の返戻
			return WorkSort::LowerBound(
				std::span<const size_t>(Positions),
				Limit,
				[](const size_t Pos, const size_t Boundary) -> bool {
					// 境界より前の位置である事の返戻
					return Pos < Boundary;
				}
			);
		};
		if(Selected.IsDecl && GetRules().HasOrderedBindingShadow) {
			Selected.Visible = &Decls[Self];
			const size_t Members = PrefixCount(Visible.Members, Self);
			if(Members) Selected.Member = &Decls[Visible.Members.front()];
			Selected.IsSharedMember = Members < 2;
			// 自己導入の手前迄の受手と，自己導入の優先の返戻
			return Selected;
		}
		// 初期化中の可視性を含む，現在位置より前の順序付宣言の境界
		const size_t OrderedCount = WorkSort::LowerBound(
			std::span<const size_t>(Idx.Ordered),
			0,
			[&](const size_t Pos, const int) -> bool {
				// 候補位置の宣言の取得
				const BindingDecl &Decl = Decls[Pos];
				// 自身の初期値を除き，既に有効な導入である事の返戻
				return (GetRules().HasBindingInInitializer || !HasNodeWithin(Decl.Site, Name)) &&
				IsBefore(GetRules().HasBindingInInitializer ? Decl.Name : Decl.Site, Name);
			}
		);
		const size_t SelfPos = PrefixCount(Visible.Lexical, Self);
		const bool HasLexicalSelf = SelfPos < Visible.Lexical.size() && Visible.Lexical[SelfPos] == Self;
		const size_t MemberSelfPos = PrefixCount(Visible.Members, Self);
		const bool HasMemberSelf = MemberSelfPos < Visible.Members.size() && Visible.Members[MemberSelfPos] == Self;
		const size_t Count = Visible.Lexical.size() + OrderedCount + static_cast<size_t>(Selected.IsDecl && !HasLexicalSelf);
		size_t First = Visible.Lexical.empty() ? std::numeric_limits<size_t>::max() : Visible.Lexical.front();
		if(OrderedCount) First = std::min(First, Idx.Ordered.front());
		if(Selected.IsDecl) First = std::min(First, Self);
		if(Count) {
			Selected.Visible = &Decls[First];
			Selected.IsShared = Count < 2 ||
			Visible.NonFunctionScoped.empty() && !OrderedCount && (!Selected.IsDecl || HasLexicalSelf || Decls[Self].IsFunctionScoped);
			if(
				GetRules().HasOrderedBindingShadow && OrderedCount &&
				(Decls[First].IsOrdered || Idx.Sites[First] == BindingSyntax::FunctionDecl)
			) {
				const size_t FirstOrdered = Idx.Ordered.front();
				Selected.Visible = &Decls[Idx.Ordered[Idx.SiteFirst[OrderedCount - 1]]];
				Selected.IsShared = (PrefixCount(Visible.Lexical, FirstOrdered) < 2 || !PrefixCount(Visible.NonFunctionScoped, FirstOrdered)) &&
				(Visible.NonShadowItems.empty() || Visible.NonShadowItems.back() < FirstOrdered);
			}
		}
		const size_t MemberCount = Visible.Members.size() - static_cast<size_t>(HasMemberSelf);
		if(MemberCount) Selected.Member = &Decls[Visible.Members[static_cast<size_t>(HasMemberSelf && !MemberSelfPos)]];
		Selected.IsSharedMember = MemberCount < 2;
		// 同じ名前の可視宣言と共有可否の返戻
		return Selected;
	}

	/**
	 * 宣言探索の外側の範囲の取得関数
	 * モジュールの項目は外側のモジュールを起点とし，其の他は最内の有効範囲を使う
	 * モジュールの祖先の探索量 H と通常の所属の取得量 Q に対し O(H + Q)
	 * @param Scope 現在の有効範囲
	 * @return 外側の探索起点（根の外側は無）
	 * @throws std::bad_alloc 所属の作業列を確保出来ない場合
	 * @throws std::length_error 所属の作業列の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードが表に無い場合
	 */
	NodeId SyntaxModel::GetOuterDeclarationScope(const NodeId Scope) const {
		// 根の外側の返戻
		if(Scope == Root) return NoNode;
		// 通常の範囲が継承する外側の返戻
		if(GetBindingSyntax(Scope) != BindingSyntax::ModuleDecl) return GetBindingScope(GetParentOf(Scope));
		#if !defined(ShaveFormatRefFacts)
		// 所属表で共有する外側のモジュールの返戻
		return GetBindingLocation(GetParentOf(Scope)).Module;
		#else
		for(NodeId Up = GetParentOf(Scope); Up != NoNode; Up = GetParentOf(Up)) {
			// 最内のモジュール又は根の返戻
			if(Up == Root || GetBindingSyntax(Up) == BindingSyntax::ModuleDecl) return Up;
		}
		// 接続先が無い場合の返戻
		return NoNode;
		#endif
	}

	/**
	 * 自身の受手のメンバーとして型の本体だけで探す名前かの判定関数
	 * メンバーの参照の直接の子の数 C に対し O(C)
	 * @param Name 名前のノード
	 * @return 自身の受手のメンバーの名前なら `true`
	 * @throws std::out_of_range 照会するノードが表に無い場合
	 */
	bool SyntaxModel::IsBindingReceiverUse(const NodeId Name) const {
		// 受手の取得
		const NodeId Parent = GetParentOf(Name);
		// メンバーの参照でない名前の返戻
		if(GetBindingSyntax(Parent) != BindingSyntax::NamedMember) return false;
		NodeId Object = GetFieldChild(Parent, ChildRole::ObjectField);
		if(Object == NoNode) Object = GetNamedChild(Parent, 0);
		// 自身の受手のメンバーかの返戻
		return Object != Name && Is(Object, Role::ThisRef);
	}

	/**
	 * 利用集合を作らず名前の宣言だけを解決する関数
	 * 頭部の導入と可視性は，シグネチャと参照・書込の収集で同じ処理を使う
	 * 未収集の宣言表の構築量 S と有効範囲の探索量 Q に対し期待値 O(S + Q)
	 * @param Name 解決する名前
	 * @param Start 探索を始める範囲と，其の内側で飛ばした範囲の作用（受手の利用では作用を読まない）
	 * @param Scopes 独立した基準側の照会内の宣言表（通常側は無）
	 * @param UncertainInitializers 先行する未確定な初期化の導入名（利用集合を作らなければ無）
	 * @param IsHead 利用の判定を必要としない頭部の導入かの格納先
	 * @return 宣言の同一性・可視性・名前空間の解決結果
	 * @throws std::bad_alloc 宣言表又は作業列を確保出来ない場合
	 * @throws std::length_error 宣言表又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードが表に無い場合
	 */
	BindingFact SyntaxModel::ResolveBindingName(
		const NodeId Name,
		const BindingSearchStart &Start,
		std::unordered_map<NodeId, BindingScope> *const Scopes,
		std::unordered_set<NodeId> *const UncertainInitializers,
		bool &IsHead
	) const {
		// 先頭名の解決状態の初期化
		IsHead = false;
		const NodeId InitialScope = Start.Scope;
		// 照会の中で共有する宣言表の取得
		const auto ScopeOf = [&](const NodeId Scope) -> const BindingScope & {
			#if defined(ShaveFormatRefFacts)
			// 同じ収集中の宣言を，名前の解決と供給元の照会で共有する
			if(CurrentBindingRead) return GetBindingScopeFacts(Scope);
			if(const std::unordered_map<NodeId, BindingScope>::const_iterator Found = Scopes->find(Scope); Found != Scopes->end()) {
				// 同じ独立した照会内の宣言表の返戻
				return Found->second;
			}
			// 同じ独立した照会の宣言表の返戻
			return Scopes->emplace(Scope, BuildBindingScope(Scope)).first->second;
			#else
			static_cast<void>(Scopes);
			// モデルで共有する宣言表の返戻
			return GetBindingScopeFacts(Scope);
			#endif
		};
		BindingFact Fact;
		Fact.Namespace = GetBindingNamespace(Name);
		if(!GetNode(Name).Facts.NameIdx) {
			Fact.IsUncertain = true;
			// 比較名が無い候補の未確定な解決の返戻
			return Fact;
		}
		// 読みの分かれる範囲に在る名前は，何方かの読みだけで宣言・参照・書込をし得る
		Fact.IsUncertain = UnreadNames.contains(GetCmpNameIdx(Name));
		const NodeId Parent = GetParentOf(Name);
		const BindingSyntax ParentShape = GetBindingSyntax(Parent);
		const bool IsReceiverUse = IsBindingReceiverUse(Name);
		// 型の頭部で供給する導入名の同一性は保ち，メンバー本体へ仮引数を導入しない
		if(ParentShape == BindingSyntax::Param && GetFieldChild(Parent, ChildRole::Name) == Name) {
			const NodeId Scope = InitialScope;
			if(
				const BindingSyntax ScopeShape = GetBindingSyntax(Scope);
				(ScopeShape == BindingSyntax::ClassDecl || ScopeShape == BindingSyntax::ClassExpr) &&
				GetFieldChild(Scope, ChildRole::Params) == GetParentOf(Parent)
			) {
				Fact.Decl = Name;
				Fact.Scope = Scope;
				Fact.IsDecl = true;
				ScopeOf(Scope);
				IsHead = true;
				// 頭部の自己導入の返戻
				return Fact;
			}
		}
		// ファイル全体の根は名前の無い範囲の為，直下の名前を頭部と読まない
		if(
			Parent != Root && (
				ParentShape == BindingSyntax::FunctionDecl || ParentShape == BindingSyntax::NamedExpr ||
				ParentShape == BindingSyntax::ClassDecl || ParentShape == BindingSyntax::ClassExpr || ParentShape == BindingSyntax::ModuleDecl
			)
		) {
			NodeId Head = GetFieldChild(Parent, ChildRole::Name);
			if(Head == NoNode) for(const NodeId Child : GetChildrenOf(Parent)) if(GetBindingSyntax(Child) == BindingSyntax::Name) {
				Head = Child;
				break;
			}
			if(Head == Name) {
				Fact.Decl = Name;
				const bool IsLocalName = ParentShape == BindingSyntax::NamedExpr || ParentShape == BindingSyntax::ClassExpr;
				Fact.Scope = IsLocalName ? Parent : GetBindingScope(GetParentOf(Parent));
				ScopeOf(Fact.Scope);
				Fact.IsDecl = true;
				IsHead = true;
				// 頭部の自己導入の返戻
				return Fact;
			}
		}
		const uint32_t NameIdx = GetCmpNameIdx(Name);
		// 受手の候補を控え，外側のローカル名を最後迄先に探す
		// 受手の利用は型の本体以外の範囲を作用無く飛ばす為，飛ばした範囲の作用を読まない
		BindingFact Receiver;
		NodeId UnknownReceiver = IsReceiverUse ? NoNode : Start.UnknownReceiver;
		Fact.IsUncertain = Fact.IsUncertain || !IsReceiverUse && Start.IsUncertain;
		for(NodeId Scope = InitialScope; Scope != NoNode; Scope = GetOuterDeclarationScope(Scope)) {
			if(IsReceiverUse && GetBindingSyntax(Scope) != BindingSyntax::ClassBody) continue;
			const BindingScope &Defs = ScopeOf(Scope);
			const bool IsReceiverScope = GetRules().HasLocalBindingPriority && GetBindingSyntax(Scope) == BindingSyntax::ClassBody;
			if(!IsReceiverScope && (!GetRules().HasLocalBindingPriority || Scope != Root)) {
				Fact.IsUncertain = Fact.IsUncertain || Defs.HasUncertainNames;
			}
			const BindingNames &NamesInSpace = Fact.Namespace == BindingNamespace::Val ? Defs.Names : Defs.TypeNames;
			if(const BindingNames::const_iterator Found = NamesInSpace.find(NameIdx); Found != NamesInSpace.end()) {
				const BindingSelection Selection = SelectBindingDecl(Defs, Scope, Name, Found->second, NameIdx, Fact.Namespace);
				const BindingDecl *const Visible = Selection.Visible, *const Member = Selection.Member;
				Fact.IsDecl = Selection.IsDecl;
				if(!Visible && Fact.IsUncertain) for(const BindingDecl &Decl : Found->second) {
					if(UncertainInitializers && Decl.IsOrdered && HasNodeWithin(Decl.Site, Name)) UncertainInitializers->insert(Decl.Name);
				}
				if(Member && Receiver.Decl == NoNode) {
					Receiver.Decl = Member->Name;
					Receiver.IsDeclaredConstant = Member->IsConstant;
					Receiver.Scope = Scope;
					// 同じ型の本体の受手は，頭部が供給する既知のメンバーを曖昧にしない
					Receiver.IsUncertain = !Selection.IsSharedMember || Defs.HasUncertainNames || UnknownReceiver != NoNode &&
					(GetBindingSyntax(UnknownReceiver) != BindingSyntax::ClassBody || GetParentOf(UnknownReceiver) != Scope);
				}
				if(Visible) {
					// 最上位の名前はローカル名ではなく，暗黙の受手の探索より後の候補
					if(GetRules().HasLocalBindingPriority && Scope == Root && !Fact.IsDecl && Receiver.Decl != NoNode) break;
					Fact.Decl = Visible->Name;
					Fact.IsDeclaredConstant = Visible->IsConstant;
					Fact.Scope = Scope;
					Fact.IsUncertain = Fact.IsUncertain || !Selection.IsShared || Defs.HasUncertainNames ||
					GetRules().HasLocalBindingPriority && Scope == Root && !Fact.IsDecl && UnknownReceiver != NoNode;
					if(Visible->IsFunctionScoped && IsBindingFunction(GetParentOf(Scope))) {
						const NodeId Function = GetParentOf(Scope);
						const BindingScope &Params = ScopeOf(Function);
						if(
							const BindingNames::const_iterator Param = Params.Names.find(NameIdx);
							!Params.HasSeparateParams && Param != Params.Names.end() && Param->second.size() == 1
						) {
							Fact.Decl = Param->second.front().Name;
							Fact.Scope = Function;
						}
					}
					break;
				}
			}
			if(!GetRules().HasLocalBindingPriority) Fact.IsUncertain |= Defs.HasUnknownReceiver;
			else if(UnknownReceiver == NoNode && (Defs.HasUnknownReceiver || IsReceiverScope && Defs.HasUncertainNames)) {
				UnknownReceiver = Scope;
			}
			Fact.IsUncertain = Fact.IsUncertain || Defs.HasImplicitParam && GetCmpName(Name) == GetRules().ImplicitBindingParam;
			if(IsReceiverUse) break;
		}
		if(Fact.Decl == NoNode && Receiver.Decl != NoNode) {
			Fact.Decl = Receiver.Decl;
			Fact.Scope = Receiver.Scope;
			Fact.IsDeclaredConstant = Receiver.IsDeclaredConstant;
			Fact.IsUncertain |= Receiver.IsUncertain;
		}
		// 初期化中の未確定な同名の参照を持つ値は，後続の参照でも使用回数を確定しない
		Fact.IsUncertain =
		Fact.IsUncertain || Fact.Decl == NoNode || UncertainInitializers && UncertainInitializers->contains(Fact.Decl);
		// 利用集合から独立した宣言の解決の返戻
		return Fact;
	}

	/**
	 * 現在の構造から参照と書込を解決する関数
	 * 所属関数と最内範囲は収集時に引き継ぎ，外側の範囲との関係も共有する
	 * 名前の探索の起点も収集時に引き継ぎ，名前の導入も探索の状態の変更も無い範囲の連鎖を名前毎に辿り直さない
	 * 領域ノード数 N，範囲・パターン等の総走査量 S，有効範囲・祖先の総探索量 A，未収集の宣言列の総長 D，照会する最大宣言数 M，名前数 K に対し期待値 O(N + S + A + D + K log(1 + M))
	 * @param Owner 最外の関数・独立した項目又は根
	 * @return 名前毎の束縛と再代入集合
	 * @throws std::bad_alloc 範囲インデックス・依存・束縛事実・書込・参照又は走査のメモリーを確保出来ない場合
	 * @throws std::length_error 走査・宣言又は関数列の要素数上限を超える場合
	 * @throws std::out_of_range ノードがノード表に無い場合，又は所属範囲が収集済の対応表に無い場合
	 */
	SyntaxModel::BindingRegion SyntaxModel::BuildBindingRegion(const NodeId Owner) const {
		// 現在の構造から参照と書込を解決
		BindingRegion Result(FactMemory.Get()); // 名前毎の束縛と再代入集合
		std::unordered_map<NodeId, BindingScope> *ScopeCache = nullptr;
		#if defined(ShaveFormatRefFacts)
		std::unordered_map<NodeId, BindingScope> CurScopes;
		ScopeCache = &CurScopes;
		#endif
		// 利用名の所属の収集の準備
		// 収集の走査で所属する関数と範囲を引き継ぎ，名前毎の所属を記録する
		struct Context {
			NodeId Scope; // 利用名に継ぐ束縛範囲
			NodeId Function; // 値の利用を帰属させる関数
			NodeId PhysicalFunction; // 捕捉の判定に使う構文上の関数
			NodeId SearchScope; // 名前の探索を始める範囲（名前の導入も探索の状態の変更も無い範囲は外側の起点を継ぐ）
			uint32_t Depth; // 探索を始める範囲から外側の飛ばさない範囲の数（外側で評価する子は０）
		};
		// 利用名と所属する関数の対応
		struct NameUse {
			NodeId Node;
			NodeId Scope; // 探索を始める範囲
			NodeId Function;
			uint32_t Depth; // 探索を始める範囲から外側の飛ばさない範囲の数
		};
		// 所属の確定を待つノード
		struct PendingNode {
			NodeId Node;
			Context Parent;
		};
		// 範囲毎の捕捉を判定する所属関数は構造だけで決まる為，ネストした収集とも共有するノード番号の表へ記録する
		if(BindingScopeFunctions.size() < Nodes.size()) BindingScopeFunctions.resize(Nodes.size(), NoNode);
		// 捕捉の判定に使う物理的な所属関数の記録
		const auto Enter = [&](Context Parent, const NodeId Node, const BindingSyntax Shape) -> Context {
			// 関数と範囲の文脈の更新
			if(IsBindingFunction(Shape)) Parent.Function = Parent.PhysicalFunction = Node;
			if(Node == Root || IsBindingScope(Shape)) {
				BindingScopeFunctions[Node] = Parent.PhysicalFunction;
				Parent.Scope = Parent.SearchScope = Node;
				++Parent.Depth;
			}
			// 現在のノードを含む文脈の返戻
			return Parent;
		};
		// 計算されたメンバー名は，関数の仮引数の導入前の外側で評価する
		const auto ForChild = [&](const Context &Parent, Context Current, const NodeId Name, const NodeId Child) -> Context {
			// 名前の所属の子への継承
			if(Name != NoNode && Name == Child) {
				Current.Scope = Parent.Scope;
				Current.SearchScope = Parent.SearchScope;
				Current.Depth = Parent.Depth;
				Current.Function = Parent.Function;
			}
			if(const NodeId Outer = GetOuterBindingScope(GetParentOf(Child), Child); Outer != NoNode) {
				Current.Scope = Current.SearchScope = Outer;
				Current.Depth = 0;
				Current.Function = BindingScopeFunctions[Outer];
			}
			// 子へ引き継ぐ文脈の返戻
			return Current;
		};
		Context Initial{Root, NoNode, NoNode, Root, 0};
		// 所有者の祖先を根から辿って引き継ぐ文脈の算出
		// 祖先数 H に対し O(H)
		// @throws std::bad_alloc 祖先の列を確保出来ない場合
		// @throws std::out_of_range 照会するノードが表に無い場合
		const auto EnterAncestors = [&] -> void {
			// 根から所有者の親迄の祖先の文脈の継承
			std::vector<NodeId> Ancestors;
			for(NodeId Up = GetParentOf(Owner); Up != NoNode; Up = GetParentOf(Up)) Ancestors.push_back(Up);
			for(size_t Idx = Ancestors.size(); Idx; --Idx) {
				const NodeId Node = Ancestors[Idx - 1];
				const BindingSyntax Shape = GetBindingSyntax(Node);
				const NodeId Name = Shape == BindingSyntax::MemberFunction ? GetFieldChild(Node, ChildRole::Name) : NoNode;
				Initial = ForChild(Initial, Enter(Initial, Node, Shape), Name, Idx > 1 ? Ancestors[Idx - 2] : Owner);
			}
			// 終了
			return;
		};
		#if defined(ShaveFormatRefFacts)
		EnterAncestors();
		#else
		// 祖先に関数が無い所有者は，開始位置の範囲を所属表から引き，祖先を辿らない
		if(const NodeId Parent = GetParentOf(Owner); Parent != NoNode) {
			bool HasOuterFunction = false;
			for(NodeId Inner = Parent; Inner != NoNode;) {
				const NodeId Frame = GetBindingLocation(Inner).Frame;
				if(Frame == NoNode) break;
				// モジュールの外側は其の親から調べる
				HasOuterFunction = GetBindingSyntax(Frame) != BindingSyntax::ModuleDecl;
				Inner = HasOuterFunction ? NoNode : GetParentOf(Frame);
			}
			if(HasOuterFunction) EnterAncestors();
			// 依存は名前の探索が辿る外側の範囲の連鎖に限り，関数の無い祖先の範囲には所属関数が無い事を記録する
			uint32_t Depth = 0;
			for(NodeId Scope = GetBindingScope(Parent);; Scope = GetBindingScope(GetParentOf(Scope))) {
				Result.Dependencies.push_back(Scope);
				if(!HasOuterFunction) {
					BindingScopeFunctions[Scope] = NoNode;
					++Depth;
				}
				if(Scope == Root) break;
			}
			if(!HasOuterFunction) {
				const NodeId Outer = GetOuterBindingScope(Parent, Owner);
				Initial.Scope = Initial.SearchScope = Outer == NoNode ? GetBindingScope(Parent) : Outer;
				Initial.Depth = Outer == NoNode ? Depth : 0;
			}
		}
		Result.Dependencies.push_back(Owner);
		#endif
		std::pmr::memory_resource *const Memory = FactMemory.Get();
		std::pmr::vector<NameUse> Names(Memory); // 利用名と其の探索の起点
		std::vector<NodeId> Targets, WritePatterns; // 同じ領域の左辺毎に再使用する名前と探索の作業列
		std::pmr::vector<NodeId> Writes(Memory); // 書込先の名前（走査の後に整列して照会する）
		std::unordered_map<NodeId, bool> WrittenParts; // 同じ領域の左辺で収集済の部分木と，其れが名前を持つか
		for(std::pmr::vector<PendingNode> Pending({{Owner, Initial}}, Memory); !Pending.empty();) {
			const PendingNode Cur = Pending.back();
			const NodeId Node = Cur.Node;
			Pending.pop_back();
			const BindingSyntax Shape = GetBindingSyntax(Node);
			Context Current = Enter(Cur.Parent, Node, Shape);
			#if !defined(ShaveFormatRefFacts)
			// ネストした範囲の中も辿る範囲を外側から順に収集し，ネストした範囲を外側の範囲と同じ１回の走査で収集させる
			if(
				Current.Scope == Node && !IsBindingFunction(Shape) && Shape != BindingSyntax::ClassBody && Shape != BindingSyntax::ClassDecl &&
				Shape != BindingSyntax::ClassExpr && Shape != BindingSyntax::ModuleDecl
			) {
				const BindingScope &Defs = GetBindingScopeFacts(Node);
				// 名前を導入せず探索の状態も変えない範囲は解決に影響しない為，名前の探索は外側の範囲の起点から始める
				if(
					Node != Root && Defs.Names.empty() && Defs.TypeNames.empty() && !Defs.HasUncertainNames && !Defs.HasUnknownReceiver &&
					!Defs.HasImplicitParam && GetOuterDeclarationScope(Node) == Cur.Parent.Scope
				) {
					Current.SearchScope = Cur.Parent.SearchScope;
					Current.Depth = Cur.Parent.Depth;
				}
			}
			#endif
			const NodeId MemberName = Shape == BindingSyntax::MemberFunction ? GetFieldChild(Node, ChildRole::Name) : NoNode;
			Result.IsUncertain |= Is(Node, Role::Error) || GetNode(Node).Facts.HasUnreadNames;
			if(Shape == BindingSyntax::Ignore || Shape == BindingSyntax::MemberPart) continue;
			if(Owner == Root && Node != Root && IsBindingFunction(Shape)) {
				Result.Functions.push_back(Node);
				if(MemberName != NoNode) Pending.push_back({MemberName, ForChild(Cur.Parent, Current, MemberName, MemberName)});
				continue;
			}
			if(Shape == BindingSyntax::Name) Names.push_back({Node, Current.SearchScope, Current.Function, Current.Depth});
			if(NodeId Target = GetBindingWriteTarget(Node, Shape); Target != NoNode) {
				while(GetBindingSyntax(Target) == BindingSyntax::RestPattern && GetNamedChildCount(Target) == 1) {
					Target = GetNamedChild(Target, 0);
				}
				bool IsUncertain = false;
				CollectBindingWriteNames(Target, Targets, WritePatterns, WrittenParts, IsUncertain);
				Writes.insert(Writes.end(), Targets.begin(), Targets.end());
				Result.IsUncertain |= IsUncertain;
			}
			const std::span<const NodeId> Children = GetChildrenOf(Node);
			for(std::span<const NodeId>::reverse_iterator Child = Children.rbegin(); Child != Children.rend(); ++Child) {
				Pending.push_back({*Child, ForChild(Cur.Parent, Current, MemberName, *Child)});
			}
		}
		// 書込先の名前を二分探索で照会する為の整列
		std::sort(Writes.begin(), Writes.end());
		// 名前毎の解決結果の登録
		// 所有者の利用集合で照会する名前だけを位置の表へ載せ，同じ名前の２度目の結果は最初の結果を保つ
		const auto AddFact = [&](const NodeId Name, const BindingFact &Fact) -> void {
			// 所有者の利用集合が照会する名前の位置の登録
			if(GetBindingRegionOwner(Name) == Owner) {
				if(BindingFactPositions.size() <= Name) BindingFactPositions.resize(static_cast<size_t>(Name) + 1);
				uint32_t &Pos = BindingFactPositions[Name];
				// 此の利用集合へ登録済の名前の終了
				if(Pos < Result.FactNames.size() && Result.FactNames[Pos] == Name) return;
				Pos = static_cast<uint32_t>(Result.Facts.size());
			}
			Result.FactNames.push_back(Name);
			Result.Facts.push_back(Fact);
			// 終了
			return;
		};
		Result.FactNames.reserve(Names.size());
		Result.Facts.reserve(Names.size());
		std::unordered_set<NodeId> UncertainInitializers;
		#if !defined(ShaveFormatRefFacts)
		// 名前の導入の無い範囲も飛ばす深い連鎖は，範囲と名前番号の組毎の飛び先を連鎖に沿って共有し，各範囲を名前毎に１度だけ調べる
		// 浅い連鎖は表を作る費用の方が辿る費用より大きい為，飛び先を共有しない
		constexpr uint32_t SharedSearchDepth = 16; // 飛び先を共有する連鎖の長さの下限
		std::pmr::unordered_map<uint64_t, BindingSearchStart> SearchStarts(Memory); // 範囲と名前番号の組毎の，探索を始めて良い最も外側の範囲と途中の範囲の作用
		// 名前を導入しない範囲から続く同じ範囲の連鎖の外側と，連鎖が名前の探索に与える作用
		struct ScopeRun {
			NodeId Next; // 連鎖の外側の最初の範囲（名前を導入する範囲又は最外の範囲）
			NodeId UnknownReceiver; // 連鎖で最も内側の型に依存する受手を持つ範囲
			bool IsUncertain; // 名前に依らず解決を未確定にするか
			bool HasImplicitParam; // 暗黙の仮引数を確定出来ない範囲を含むか
		};
		std::pmr::unordered_map<NodeId, ScopeRun> EmptyRuns(Memory); // 名前を導入しない範囲毎の連鎖の記録
		std::pmr::vector<NodeId> RunScopes(Memory); // 連鎖の記録を未作成の範囲
		std::pmr::vector<std::pair<NodeId, bool>> SkippedScopes(Memory); // 飛び先を未記録の途中の範囲と，其れが名前を導入しない範囲の連鎖の先頭か
		// １つの範囲が名前の探索に与える名前に依らない作用の畳込
		// 期待値 O(1)
		// @param Skipped 名前を見付けずに通過する範囲
		// @param UnknownReceiver 最も内側の型に依存する受手を持つ範囲の格納先
		// @param IsUncertain 名前に依らず解決を未確定にするかの格納先
		// @param HasImplicitParam 暗黙の仮引数を確定出来ない範囲を含むかの格納先
		// @throws std::bad_alloc 範囲の記録を確保出来ない場合
		const auto AddSkippedScope =
		[&](const NodeId Skipped, NodeId &UnknownReceiver, bool &IsUncertain, bool &HasImplicitParam) -> void {
			// 通過する範囲の未確定・受手・暗黙の仮引数の作用の畳込
			const BindingScope &Defs = GetBindingScopeFacts(Skipped);
			const bool IsReceiverScope = GetRules().HasLocalBindingPriority && GetBindingSyntax(Skipped) == BindingSyntax::ClassBody;
			IsUncertain =
			IsUncertain || !IsReceiverScope && Defs.HasUncertainNames || !GetRules().HasLocalBindingPriority && Defs.HasUnknownReceiver;
			HasImplicitParam = HasImplicitParam || Defs.HasImplicitParam;
			if(Defs.HasUnknownReceiver && GetRules().HasLocalBindingPriority || IsReceiverScope && Defs.HasUncertainNames) {
				UnknownReceiver = Skipped;
			}
			// 終了
			return;
		};
		// 名前を導入しない範囲から続く連鎖の取得
		// 連鎖の記録を未作成の範囲の数 K に対し期待値 O(1 + K)
		// @param Scope 連鎖を始める範囲
		// @return 連鎖の外側の範囲と作用（自身が名前を導入する範囲又は最外の範囲なら自身を外側とする作用の無い記録）
		// @throws std::bad_alloc 範囲の記録又は作業列を確保出来ない場合
		const auto GetEmptyRun = [&](const NodeId Scope) -> ScopeRun {
			// 名前を導入しない範囲の連鎖の探索
			ScopeRun Run{NoNode, NoNode, false, false};
			RunScopes.clear();
			for(NodeId Cur = Scope;;) {
				if(const std::pmr::unordered_map<NodeId, ScopeRun>::const_iterator Found = EmptyRuns.find(Cur); Found != EmptyRuns.end()) {
					Run = Found->second;
					break;
				}
				const BindingScope &Defs = GetBindingScopeFacts(Cur);
				const NodeId Outer = GetOuterDeclarationScope(Cur);
				if(Outer == NoNode || !Defs.Names.empty() || !Defs.TypeNames.empty()) {
					Run.Next = Cur;
					break;
				}
				RunScopes.push_back(Cur);
				Cur = Outer;
			}
			// 外側から順に，連鎖の作用を畳み込んで記録する
			for(size_t Idx = RunScopes.size(); Idx--;) {
				AddSkippedScope(RunScopes[Idx], Run.UnknownReceiver, Run.IsUncertain, Run.HasImplicitParam);
				EmptyRuns.emplace(RunScopes[Idx], Run);
			}
			// 連鎖の外側と作用の返戻
			return Run;
		};
		// 深い連鎖の名前の探索を始める範囲と，飛ばした範囲の作用の取得
		const auto GetSearchStart = [&](const NodeId Name, const NodeId Scope) -> BindingSearchStart {
			// 比較名の無い名前，最内の範囲で頭部の導入を判定する仮引数の名前と，型の本体だけで探す受手のメンバーの起点の返戻
			if(!GetNode(Name).Facts.NameIdx || GetBindingSyntax(GetParentOf(Name)) == BindingSyntax::Param || IsBindingReceiverUse(Name)) {
				return {Scope};
			}
			const uint32_t NameIdx = GetCmpNameIdx(Name);
			const uint64_t NameKey = uint64_t{NameIdx} << 32;
			BindingSearchStart Tail;
			SkippedScopes.clear();
			for(NodeId Cur = Scope;;) {
				// 名前を導入し得る範囲で止める
				const BindingScope &Defs = GetBindingScopeFacts(Cur);
				if(Defs.Names.contains(NameIdx) || Defs.TypeNames.contains(NameIdx)) {
					Tail.Scope = Cur;
					break;
				}
				if(
					const std::pmr::unordered_map<uint64_t, BindingSearchStart>::const_iterator Found = SearchStarts.find(NameKey | Cur);
					Found != SearchStarts.end()
				) {
					Tail = Found->second;
					break;
				}
				// 名前を導入しない範囲の連鎖は名前に依らない記録で飛ばす
				if(Defs.Names.empty() && Defs.TypeNames.empty()) if(const NodeId Next = GetEmptyRun(Cur).Next; Next != Cur) {
					SkippedScopes.emplace_back(Cur, true);
					Cur = Next;
					continue;
				}
				// 最外の範囲で止める
				const NodeId Outer = GetOuterDeclarationScope(Cur);
				if(Outer == NoNode) {
					Tail.Scope = Cur;
					break;
				}
				SkippedScopes.emplace_back(Cur, false);
				Cur = Outer;
			}
			// 外側から順に，飛ばした範囲が名前の探索に与える作用（未確定と最も内側の受手）を畳み込んで記録する
			uint8_t ImplicitName = 2; // 比較名が暗黙の仮引数の名前か（２は未判定）
			for(size_t Idx = SkippedScopes.size(); Idx--;) {
				const auto [Skipped, IsRun] = SkippedScopes[Idx];
				bool HasImplicitParam = false;
				if(IsRun) {
					const ScopeRun &Run = EmptyRuns.at(Skipped);
					Tail.IsUncertain = Tail.IsUncertain || Run.IsUncertain;
					HasImplicitParam = Run.HasImplicitParam;
					if(Run.UnknownReceiver != NoNode) Tail.UnknownReceiver = Run.UnknownReceiver;
				} else AddSkippedScope(Skipped, Tail.UnknownReceiver, Tail.IsUncertain, HasImplicitParam);
				if(HasImplicitParam && !Tail.IsUncertain) {
					if(ImplicitName == 2) ImplicitName = GetCmpName(Name) == GetRules().ImplicitBindingParam;
					Tail.IsUncertain = ImplicitName;
				}
				SearchStarts.emplace(NameKey | Skipped, Tail);
			}
			// 飛ばした範囲の外側の起点の返戻
			return Tail;
		};
		#endif
		for(const NameUse &Use : Names) {
			const NodeId Name = Use.Node;
			bool IsHead = false;
			#if !defined(ShaveFormatRefFacts)
			const BindingSearchStart Start =
			Use.Depth < SharedSearchDepth ? BindingSearchStart{Use.Scope} : GetSearchStart(Name, Use.Scope);
			#else
			const BindingSearchStart Start{Use.Scope};
			#endif
			BindingFact Fact = ResolveBindingName(Name, Start, ScopeCache, &UncertainInitializers, IsHead);
			Fact.IsWrite = std::binary_search(Writes.begin(), Writes.end(), Name);
			if(IsHead || !GetNode(Name).Facts.NameIdx) {
				Result.IsUncertain |= Fact.IsUncertain;
				AddFact(Name, Fact);
				continue;
			}
			const NodeId DeclaringFunction = Fact.Scope == NoNode ? NoNode : BindingScopeFunctions[Fact.Scope];
			const NodeId Introduction = GetParentOf(Fact.Decl);
			const bool IsStaticItem = Introduction != NoNode && GetNode(Introduction).Kind.Def->Bindings.IsStaticItem;
			// 可変のクロージャーの呼出と，変更不能な項目・コンストラクターの呼出を区別する
			Fact.IsWrite = Fact.IsWrite && !Fact.IsDecl && !IsStaticItem;
			Fact.IsCapture = !IsStaticItem && !Fact.IsDecl && Fact.Decl != NoNode && Use.Function != DeclaringFunction;
			// 未解決の綴りは事実に残し，探索で区別した別のローカル名へ書込を帰属させない
			if(Fact.Namespace == BindingNamespace::Val) {
				if(Fact.IsWrite && Fact.Decl != NoNode) Result.Writes.insert(Fact.Decl);
				if(!Fact.IsDecl && Fact.Decl != NoNode) Result.Refs.insert(Fact.Decl);
			}
			AddFact(Name, Fact);
		}
		// 現在の参照・捕捉・書込の返戻
		return Result;
	}

	/**
	 * 名前を解決する領域と其の所有者の取得関数
	 * 所有者の取得費用 Q と領域の再収集量 R に対し期待値 O(Q + R)，通常側の再利用時は R = 0
	 * @param Name 名前のノード（無又は未存在も可）
	 * @return 名前を調べる所有者と領域，対象外では `NoNode` と `nullptr`
	 * @throws std::bad_alloc 範囲又は利用集合の取得のメモリーを確保出来ない場合
	 * @throws std::length_error 利用集合の再収集で名前又は作業列の上限を超える場合
	 * @throws std::out_of_range ノードがノード表に無い場合，又は所属範囲が収集済の対応表に無い場合
	 */
	std::pair<NodeId, const SyntaxModel::BindingRegion *> SyntaxModel::GetBindingRegionForName(const NodeId Name) const {
		// 名前を解決する領域と其の所有者の取得
		// 値の名前以外の領域の返戻
		if(Name == NoNode || Name >= Nodes.size() || KeptAfter[Name] || GetBindingSyntax(Name) != BindingSyntax::Name) {
			// 名前を解決しない空の領域の返戻
			return {NoNode, nullptr};
		}
		const NodeId Owner = GetBindingRegionOwner(Name);
		// 現在の名前を解決する領域の返戻
		return {Owner, &GetBindingRegion(Owner)};
	}

	/**
	 * 利用集合の名前の解決結果の取得関数
	 * 名前の位置の表を引き，其の位置の名前が一致する場合だけ結果とする
	 * 基準側は同じ所有者の利用集合を照会毎に別に持つ為，位置が一致しなければ利用集合の名前の列を探す
	 * 製品側は O(1)，基準側の不一致では利用集合の名前の数 K に対し O(K)
	 * @param Region 名前の所有者の利用集合
	 * @param Name 名前のノード
	 * @return 解決結果（記録が無ければ `nullptr`）
	 */
	const BindingFact *SyntaxModel::FindBindingFact(const BindingRegion &Region, const NodeId Name) const {
		// 位置の表が指す結果の照合
		if(Name < BindingFactPositions.size()) {
			// 位置の名前が一致する結果の返戻
			if(const uint32_t Pos = BindingFactPositions[Name]; Pos < Region.FactNames.size() && Region.FactNames[Pos] == Name) {
				return &Region.Facts[Pos];
			}
		}
		#if defined(ShaveFormatRefFacts)
		// 別の照会の利用集合が位置の表を更新した場合の名前の列の探索
		// 名前が一致する結果の返戻
		for(size_t Pos = 0; Pos < Region.FactNames.size(); ++Pos) if(Region.FactNames[Pos] == Name) return &Region.Facts[Pos];
		#endif
		// 記録の無い名前の返戻
		return nullptr;
	}

	/**
	 * 取得済の領域を共有して束縛への作用を判定する関数
	 * 所有者の取得の総費用 Q，必要な領域の再収集量 R と未集約の捕捉集合の収集量 C に対し期待値 O(Q + R + C)
	 * @param Name 導入名又は利用名のノード
	 * @param IsWrite 再代入を調べる場合は `true`，利用を調べる場合は `false`
	 * @return 指定した作用又は未確定な作用が在れば `true`
	 * @throws std::bad_alloc 範囲又は利用集合の取得のメモリーを確保出来ない場合
	 * @throws std::length_error 利用集合の再収集で名前又は作業列の上限を超える場合
	 * @throws std::out_of_range ノードがノード表に無い場合，又は所属範囲が収集済の対応表に無い場合
	 */
	bool SyntaxModel::HasBindingUse(const NodeId Name, const bool IsWrite) const {
		// 取得済の領域を共有して束縛への作用を判定
		const std::pair<NodeId, const BindingRegion *> Cur = GetBindingRegionForName(Name);
		// 束縛を確定出来ない場合の返戻
		if(!Cur.second) return true;
		const BindingFact *const Found = FindBindingFact(*Cur.second, Name);
		// 未確認の束縛の作用の返戻
		if(!Found || Found->Decl == NoNode || Found->IsUncertain) return true;
		const BindingFact &Binding = *Found;
		// 束縛の利用集合に対象を含むかの判定
		const auto HasUse = [&](const BindingRegion &Region) -> bool {
			// 指定した作用又は未確定な作用の有無の返戻
			return Region.IsUncertain || (IsWrite ? Region.Writes : Region.Refs).contains(Binding.Decl);
		};
		const NodeId Owner = GetBindingRegionOwner(Binding.Scope);
		const BindingRegion &Region = Owner == Cur.first ? *Cur.second : GetBindingRegion(Owner);
		// 宣言を所有する領域の作用の返戻
		if(HasUse(Region)) return true;
		if(Owner == Root) {
			const BindingUses &Captures = GetBindingCaptures(Region, Cur.first, *Cur.second);
			// 全関数から捕捉する作用の返戻
			return Captures.IsUncertain || (IsWrite ? Captures.Writes : Captures.Refs).contains(Binding.Decl);
		}
		// 作用が無い事の返戻
		return false;
	}

	/**
	 * 現在の束縛の導入位置から値の供給元を取得する関数
	 * `Binding` は同じ構文から直前に取得した事実とし，編集を挟んだ事実を渡さない
	 * 未確定の導入では初期値・仮引数・非定数性の何れも証明しない
	 * 祖先の総段数 H，調べた子の総数 C，修飾子の判定費用 M に対し O(H + C + M)
	 * @param Binding 現在の構造で解決した束縛（未解決又は未確定も可）
	 * @return 初期値のノード，仮引数かの判定，供給規則で確定する非定数性
	 * @throws std::out_of_range 束縛の範囲又は子の識別子が構文表に無い場合
	 * @throws std::bad_alloc 構文・名前又は作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 文字列又は作業列の長さが格納先の上限を超える場合
	 */
	BindingValSrc SyntaxModel::GetBindingValSrc(const BindingFact &Binding) const {
		// 値の供給を確定出来ない束縛の返戻
		if(Binding.Decl == NoNode || Binding.IsUncertain) return {};
		NodeId Child = Binding.Decl;
		for(NodeId Owner = GetParentOf(Child); Owner != NoNode; Owner = GetParentOf(Owner)) {
			const BindingSyntax Shape = GetBindingSyntax(Owner);
			switch(Shape) {
			case BindingSyntax::Param:
			case BindingSyntax::ConstructorParam:
				return {NoNode, true, true};
			case BindingSyntax::Declarator:
				{
					const NodeId Decl = GetParentOf(Owner), Val = GetFieldChild(Owner, ChildRole::Val);
					const KindDef *const Def = Decl == NoNode ? nullptr : GetNode(Decl).Kind.Def;
					const bool IsNonconstant = Def && Def->Bindings.ShouldRequireImmutableConstantSrc &&
					(Val == NoNode || !HasWordChild(GetFirstNamedChildWithRole(Decl, Role::ModifierSeq), Word::ImmutableBinding));
					return {Val, false, IsNonconstant};
				}
			case BindingSyntax::Params:
				if(Binding.Scope != NoNode) {
					// 関数の仮引数供給でない並びの返戻
					if(!IsBindingFunction(Binding.Scope)) return {};
					NodeId ParamOwner = NoNode;
					const bool IsParam = HasNodeWithin(GetBindingParams(Binding.Scope, ParamOwner), Binding.Decl);
					// 仮引数の供給元に含まれる導入名かの返戻
					return {NoNode, IsParam, IsParam};
				}
				break;
			}
			if(Owner == Binding.Scope && IsBindingFunction(Owner) && GetFieldChild(Owner, ChildRole::Params) == Child) {
				// ラッパーを除いた導入名も，現在の仮引数のフィールドに限って供給を認識する事の返戻
				return {NoNode, true, true};
			}
			// 名前のパターン以外の構造を仮引数の導入と推測しない事の返戻
			if(Shape != BindingSyntax::NamePattern) return {};
			Child = Owner;
		}
		// 初期値又は仮引数の供給を持たない導入の返戻
		return {};
	}

	/**
	 * 同じ名前の宣言位置から可視の最後の導入と独自定義を求める関数
	 * 同名宣言数 D に対し，同じ宣言間では各列で最大２回，区間が変われば O(log(D + 1)) 回の位置比較とテキスト照合の費用
	 * 使用位置を値に含む導入の数 K と，使用位置から其の導入迄の祖先の数 H に対し O(KH) を加える
	 * @param Index 有効範囲で共有する導入のインデックス
	 * @param Scope 照会する有効範囲
	 * @param Head 使用位置の先頭名
	 * @param NameIdx 比較用の名前の番号
	 * @param Member 先頭名の後の修飾
	 * @param HasCustomDefinition 可視の独自定義の有無の格納先
	 * @return 最後の可視の導入（無ければ空）
	 * @throws std::bad_alloc 比較する祖先の列又は導入のコピーを確保出来ない場合
	 * @throws std::length_error コピーするテキスト又は祖先の列の要素数上限を超える場合
	 * @throws std::out_of_range ノード又は収集済の名前の番号が表に無い場合
	 */
	const CallableIntroduction *SyntaxModel::FindBindingSource(
		const CallableIndex &Index,
		const NodeId Scope,
		const NodeId Head,
		const uint32_t NameIdx,
		const std::string &Member,
		bool &HasCustomDefinition
	) const {
		// 導入の使用位置の選択準備
		const SyntaxModel &Syntax = *this;
		const ControlFlow &Flow = GetBindingFlow();
		// 位置とメンバーに一致する可視の導入の照会
		const std::vector<CallableIntroduction> &Decls = Index.Names.at(NameIdx);
		const CallableImports &Imports = GetBindingSourcePositions(Index, NameIdx);
		const NodeId Import =
		Syntax.GetRules().HasNamespaceFunctionImports ? Syntax.GetNode(Head).Facts.GetExtra().ImportScope : NoNode;
		const CallableImports::const_iterator Found = Imports.find(Import);
		// 異なるインポート範囲の場合の返戻
		if(Found == Imports.end()) return nullptr;
		const bool IsEntire =
		Syntax.Is(Scope, Role::ClassBody) || Scope == Syntax.GetRoot() && !Syntax.GetRules().HasNamespaceFunctionImports &&
		(!Syntax.GetRules().HasFunctionLocalBindings || GetBindingScope(Head) != Scope);
		const CallableIntroduction *Result = nullptr;
		size_t Selected = Decls.size();
		bool HasOrder = false;
		// 使用位置で値の評価を終えて居ない導入かの判定
		const auto IsPending = [&](const CallableIntroduction &Decl) -> bool {
			// 使用位置を値に含まない導入の返戻
			if(!Syntax.HasNodeWithin(Decl.Pending, Head)) return false;
			// 宣言の後から見える名前は，値の中の関数からも見えない事の返戻
			if(Syntax.GetRules().HasOrderedBindings && GetBindingFact(Decl.Name).IsDecl) return true;
			// 代入する値の中の関数の本体は，代入の後に評価し得る事の返戻
			for(NodeId Up = Head; Up != Decl.Pending; Up = Syntax.GetParentOf(Up)) if(Flow.IsFlowBoundary(Up)) return false;
			// 代入の前に評価する値である事の返戻
			return true;
		};
		// 順序付の列を二分探索し，範囲全体の導入と累積した独自定義を合わせる
		const auto Select = [&](const std::vector<CallablePosition> &Positions, const bool IsEntireScope, size_t &CachedEnd) -> void {
			// 可視の導入の選択準備
			// 範囲全体で可視の唯一の導入は，自身との一致だけを調べ記述順を採番しない
			const bool IsOnly = IsEntireScope && Positions.size() == 1;
			// 要素数２以下の列では境界を再利用せず，同じ宣言間の照会は両端の比較で確定する
			const auto IsBeforeHead = [&](const size_t Pos) -> bool {
				// 現在の使用位置より前かの返戻
				return Flow.IsCallableBefore(Decls[Positions[Pos].Decl].Name, Head, HasOrder);
			};
			const bool CanReuse =
			Positions.size() > 2 && CachedEnd != std::numeric_limits<size_t>::max() && (!CachedEnd || IsBeforeHead(CachedEnd - 1)) &&
			(CachedEnd == Positions.size() || !IsBeforeHead(CachedEnd));
			const std::vector<CallablePosition>::const_iterator Before = Positions.begin() + (
				IsOnly ? 0 : CanReuse ? CachedEnd : WorkSort::LowerBound(
					std::span<const CallablePosition>(Positions),
					Head,
					[&](const CallablePosition &Position, const NodeId Name) -> bool {
						// 使用位置より前かの返戻
						return Flow.IsCallableBefore(Decls[Position.Decl].Name, Name, HasOrder);
					}
				)
			);
			if(Positions.size() > 2) CachedEnd = static_cast<size_t>(Before - Positions.begin());
			size_t Count = IsEntireScope ? Positions.size() : static_cast<size_t>(Before - Positions.begin());
			if(!IsEntireScope) while(Count && IsPending(Decls[Positions[Count - 1].Decl])) --Count;
			// 可視の導入が無い場合の終了
			if(!Count) return;
			size_t CustomCount = Positions[Count - 1].CustomCount;
			if(IsEntireScope && Before != Positions.end() && Decls[Before->Decl].Name == Head) {
				CustomCount -= Decls[Before->Decl].IsCustomDefinition;
				if(Before + 1 == Positions.end()) --Count;
			}
			HasCustomDefinition = HasCustomDefinition || CustomCount;
			// 自身を除く導入が無い場合の終了
			if(!Count) return;
			const size_t Position = Positions[Count - 1].Decl;
			// 宣言列は構文順で整列済なので，異なる名前ノードの順は列の位置で決まる
			if(
				const CallableIntroduction &Decl = Decls[Position];
				!Result || Result->Name != Decl.Name && Selected < Position || Result->Name == Decl.Name && Position < Selected
			) {
				Result = &Decl;
				Selected = Position;
			}
			// 終了
			return;
		};
		const std::string Empty;
		for(const std::string *const Suffix : {&Empty, &Member}) {
			if(const CallableMembers::const_iterator Positions = Found->second.find(*Suffix); Positions != Found->second.end()) {
				Select(Positions->second.Ordered, IsEntire, Positions->second.OrderedEnd);
				Select(Positions->second.Sequential, false, Positions->second.SequentialEnd);
				if(!IsEntire) Select(Positions->second.Wide, true, Positions->second.WideEnd);
				if(!Positions->second.Outer.empty()) if(
					const std::unordered_map<NodeId, std::vector<CallablePosition>>::const_iterator Outer =
					Positions->second.Outer.find(GetBindingFact(Head).Decl);
					Outer != Positions->second.Outer.end()
				) {
					size_t OuterEnd = std::numeric_limits<size_t>::max();
					Select(Outer->second, IsEntire, OuterEnd);
				}
			}
			if(Member.empty()) break; // 同じ修飾を２度照会しない
		}
		// 可視の最後の導入の返戻
		return Result;
	}

	/**
	 * 現在の構造の束縛の取得関数
	 * 通常側では束縛に作用する書換迄利用集合を保持する
	 * 所有者の取得費用 Q と領域の再収集量 R に対し期待値 O(Q + R)，通常側の再利用時は R = 0
	 * @param Name 名前のノード（無又は未存在も可）
	 * @return 導入名を同一性とする束縛と利用の事実
	 * @throws std::bad_alloc 範囲又は利用集合の取得のメモリーを確保出来ない場合
	 * @throws std::length_error 利用集合の再収集で名前又は作業列の上限を超える場合
	 * @throws std::out_of_range ノードがノード表に無い場合，又は所属範囲が収集済の対応表に無い場合
	 */
	BindingFact SyntaxModel::GetBindingFact(const NodeId Name) const {
		// 現在の構造の束縛の取得
		const std::pair<NodeId, const BindingRegion *> Cur = GetBindingRegionForName(Name);
		// 対象外の構造の返戻
		if(!Cur.second) return {};
		const BindingFact *const Found = FindBindingFact(*Cur.second, Name);
		// 利用集合に記録の無い名前も，未確認を作用無にしない事実の返戻
		return Found ? *Found : BindingFact{NoNode, NoNode, false, false, false, true};
	}

	/**
	 * 束縛と修飾した呼出の供給元の取得関数
	 * 束縛の取得費用 Q と供給値を探す範囲数 H，導入位置の照合費用 D に対し O(Q + H + D)
	 * @param Name 呼出先の先頭名
	 * @param Member 先頭名の後の修飾
	 * @param IsGlobal 根の名前空間から解決するか
	 * @return 現在の束縛と供給元（所有を保つ値で返戻する）
	 * @throws std::bad_alloc 範囲の事実又は修飾を確保出来ない場合
	 * @throws std::length_error 範囲又は修飾の上限を超える場合
	 * @throws std::out_of_range ノード又は事実のキーが範囲外の場合
	 */
	BindingFact SyntaxModel::GetBindingFact(const NodeId Name, const std::string_view Member, const bool IsGlobal) const {
		// 対象の無い束縛の返戻
		if(Name == NoNode || Name >= GetNodeCount()) return {};
		BindingFact Fact = GetBindingFact(Name);
		const ControlFlow &Flow = GetBindingFlow();
		const SyntaxNode &Node = GetNode(Name);
		const std::string Joined = Node.Children.empty() ? std::string() : GetText(Name);
		const uint32_t NameIdx =
		Flow.GetCallHeadNameIdx(Name, Node.Children.empty() ? std::string_view(Node.Lexeme) : std::string_view(Joined));
		// 導入名を持たない供給元の返戻
		if(!NameIdx) return Fact;
		const std::string Suffix(Member);
		// 根の外側には探索を続けず，空の照会が根へ戻る契約を保つ
		for(
			NodeId Scope = IsGlobal ? Root : GetBindingScope(Name);
			Scope != NoNode;
			Scope = Scope == Root ? NoNode : GetBindingScope(GetParentOf(Scope))
		) {
			#if !defined(ShaveFormatRefFacts)
			// 呼出の先頭名を供給しない範囲の連鎖の飛越
			Scope = GetBindingSourceScope(Scope, NameIdx);
			if(Scope == NoNode) break;
			#endif
			const BindingScope &Defs = GetBindingScopeFacts(Scope);
			if(!Defs.Sources->Names.contains(NameIdx)) continue;
			Fact.HasMemberChanges |= Defs.Sources->MemberSizes.contains(NameIdx);
			Fact.Sources = Defs.Sources;
			Fact.Source = FindBindingSource(*Defs.Sources, Scope, Name, NameIdx, Suffix, Fact.HasCustomDefinition);
			if(Fact.Source) break;
			// 関数全体の未初期化のローカル名を，外側の標準名へ戻さない
			if(GetRules().HasFunctionLocalBindings && IsBindingFunction(Scope) && Defs.Names.contains(NameIdx)) {
				const BindingDecl &Decl = Defs.Names.at(NameIdx).front();
				Fact.Decl = Decl.Name;
				Fact.Scope = Scope;
				Fact.IsDeclaredConstant = Decl.IsConstant;
				Fact.IsUncertain = true;
				break;
			}
		}
		// 同じ範囲の記録から解決した供給元の返戻
		return Fact;
	}

	/**
	 * 呼出の先頭名を供給元に持つ最内の範囲の取得関数
	 * 深い連鎖は，連鎖の番号が変わる迄（範囲の記録の解放又は所属の失効迄），供給元を持たない範囲には名前に依らない飛び先を，其の名前を供給しない範囲には名前毎の飛び先を共有する
	 * 飛び先を記録して居ない範囲の数 K と其の範囲の記録の収集量 Q に対し期待値 O(1 + K + Q)
	 * @param Scope 探索を始める範囲
	 * @param NameIdx 呼出の先頭名の番号
	 * @return 自身又は外側で最初に其の名前を供給元に持つ範囲（根迄無ければ `NoNode`）
	 * @throws std::bad_alloc 範囲の記録又は作業列を確保出来ない場合
	 * @throws std::length_error 範囲の表又は作業列の上限を超える場合
	 * @throws std::out_of_range ノードが表に無い場合
	 */
	NodeId SyntaxModel::GetBindingSourceScope(const NodeId Scope, const uint32_t NameIdx) const {
		// 名前毎の飛び先の失効
		if(BindingSourceStartSerial != BindingChainSerial) {
			BindingSourceStarts.clear();
			BindingSourceStartSerial = BindingChainSerial;
		}
		// 名前を供給元に持つ範囲迄の連鎖の探索
		// ネストした照会が同じ作業列を使う為，此の呼出の分を末尾に積み，添字で読む
		// 作業列は辿った範囲と，其れが供給元を持つか（飛び先の区切か）の組
		constexpr size_t SharedSourceDepth = 16; // 飛び先を記録する，辿った範囲の数の下限（浅い連鎖は記録の費用の方が辿る費用より大きい）
		const uint64_t NameKey = uint64_t{NameIdx} << 32;
		const size_t Base = BindingSourceWork.size();
		NodeId Cur = Scope;
		while(Cur != NoNode) {
			if(!BindingSourceStarts.empty()) if(
				const std::unordered_map<uint64_t, NodeId>::const_iterator Found = BindingSourceStarts.find(NameKey | Cur);
				Found != BindingSourceStarts.end()
			) {
				BindingSourceWork.emplace_back(Cur, true);
				Cur = Found->second;
				break;
			}
			const BindingScope &Defs = GetBindingScopeFacts(Cur);
			if(Defs.SourceSerial == BindingChainSerial) {
				BindingSourceWork.emplace_back(Cur, false);
				Cur = Defs.SourceScope;
				continue;
			}
			const bool HasSources = !Defs.Sources->Names.empty();
			if(HasSources && Defs.Sources->Names.contains(NameIdx)) break;
			BindingSourceWork.emplace_back(Cur, HasSources);
			Cur = Cur == Root ? NoNode : GetBindingScope(GetParentOf(Cur));
		}
		// 深い連鎖の飛び先の記録
		// 供給元を持たない範囲は名前に依らず外側で最初に供給元を持つ範囲へ，持つ範囲は名前毎に結果の範囲へ飛ぶ
		if(BindingSourceWork.size() - Base >= SharedSourceDepth) {
			NodeId Next = Cur;
			for(size_t Idx = BindingSourceWork.size(); Idx-- > Base;) {
				const auto [Visited, HasSources] = BindingSourceWork[Idx];
				if(HasSources) {
					BindingSourceStarts.emplace(NameKey | Visited, Cur);
					Next = Visited;
				} else if(const BindingScope *const Skipped = BindingScopes.Find(Visited)) {
					Skipped->SourceScope = Next;
					Skipped->SourceSerial = BindingChainSerial;
				}
			}
		}
		BindingSourceWork.resize(Base);
		// 名前を供給元に持つ範囲の返戻
		return Cur;
	}

	/**
	 * 名前の導入・名前空間・未確定性だけの取得関数
	 * 仮引数の導入は共有する宣言表で解決し，参照・書込・捕捉の利用集合を作らない
	 * 仮引数以外又は他の導入を参照する候補は，利用集合の初期化の判定を保つ
	 * 宣言表の初回の収集量 S と宣言の探索量 Q に対し期待値 O(S + Q)
	 * @param Name 名前の候補（無又は未存在も可）
	 * @return 導入・名前空間・未確定性の専用の事実
	 * @throws std::bad_alloc 宣言表又は作業列を確保出来ない場合
	 * @throws std::length_error 宣言表又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードが表に無い場合
	 */
	BindingIntroduction SyntaxModel::GetBindingIntroduction(const NodeId Name) const {
		// 束縛の名前以外の空の判定の返戻
		if(Name == NoNode || Name >= Nodes.size() || KeptAfter[Name] || GetBindingSyntax(Name) != BindingSyntax::Name) return {};
		const NodeId Scope = GetBindingScope(Name);
		NodeId Owner = NoNode;
		if(IsBindingFunction(Scope)) {
			if(const NodeId Params = GetBindingParams(Scope, Owner); Params != NoNode && HasNodeWithin(Params, Name)) {
				std::unordered_map<NodeId, BindingScope> *ScopeCache = nullptr;
				#if defined(ShaveFormatRefFacts)
				std::unordered_map<NodeId, BindingScope> Scopes;
				ScopeCache = &Scopes;
				#endif
				bool IsHead = false;
				const BindingFact Fact = ResolveBindingName(Name, {Scope}, ScopeCache, nullptr, IsHead);
				// 自己導入又は未解決の名前は，利用集合の影響を受けない判定の返戻
				if(Fact.IsDecl || Fact.Decl == NoNode) return {Fact.IsDecl, Fact.IsUncertain, Fact.Namespace};
			}
		}
		const BindingFact Fact = GetBindingFact(Name);
		// 仮引数以外又は既存の導入を参照する候補の判定の返戻
		return {Fact.IsDecl, Fact.IsUncertain, Fact.Namespace};
	}

	/**
	 * 束縛への再代入又は未確定な作用の有無の判定関数
	 * 束縛取得と領域取得の費用 Q，未集約の捕捉集合の収集量 C に対し O(Q + C)
	 * @param Name 導入名のノード
	 * @return 再代入又は未確定な作用が在れば `true`
	 * @throws std::bad_alloc 書込判定の範囲又は利用集合の取得のメモリーを確保出来ない場合
	 * @throws std::length_error 利用集合の再収集で名前又は作業列の上限を超える場合
	 * @throws std::out_of_range ノードがノード表に無い場合，又は所属範囲が収集済の対応表に無い場合
	 */
	bool SyntaxModel::HasBindingWrite(const NodeId Name) const {
		// 束縛への再代入又は未確定な作用の有無の返戻
		return HasBindingUse(Name, true);
	}

	/**
	 * 束縛の利用又は未確定な作用の有無の判定関数
	 * 束縛取得と領域取得の費用 Q，未集約の捕捉集合の収集量 C に対し O(Q + C)
	 * @param Name 導入名のノード
	 * @return 利用又は未確定な作用が在れば `true`
	 * @throws std::bad_alloc 参照判定の範囲又は利用集合の取得のメモリーを確保出来ない場合
	 * @throws std::length_error 利用集合の再収集で名前又は作業列の上限を超える場合
	 * @throws std::out_of_range ノードがノード表に無い場合，又は所属範囲が収集済の対応表に無い場合
	 */
	bool SyntaxModel::HasBindingRef(const NodeId Name) const {
		// 束縛への利用又は未確定な作用の有無の返戻
		return HasBindingUse(Name, false);
	}

	/**
	 * 同じ供給元と其れを読む別名の保持の終了関数
	 * 依存する範囲数 S と解放する記録数 F に対し O(S + F)
	 * @param Scope 供給値が変わる範囲
	 * @throws std::bad_alloc 構文・名前又は作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 文字列又は作業列の長さが格納先の上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	void SyntaxModel::InvalidateBindingSources(const NodeId Scope) const {
		// 依存する供給元の無効化の準備
		// 所有者毎の束縛と依存する供給元の解除
		const auto Clear = [&](const NodeId Owner) -> void {
			// 所有する束縛表と依存の無効化
			const BindingScope *const Found = BindingScopes.Find(Owner);
			// 未収集の供給元の終了
			if(!Found) return;
			const CallableIndex &Sources = *Found->Sources;
			Sources.Resolutions.clear();
			Sources.GuardPaths.clear();
			Sources.AliasSources.clear();
			Sources.EntireMemberReassignments.clear();
			// 終了
			return;
		};
		Clear(Scope);
		const NodeId Owner = GetBindingRegionOwner(Scope);
		// 領域と其の逆引の解除
		// 計画の適用中は供給値を再収集せず，同じ領域の逆引を１度だけ解除する
		// 同じ領域の逆引を解除済の場合の終了
		if(RewriteSourceOwners) if(!RewriteSourceOwners->insert(Owner).second) return;
		if(
			const std::unordered_map<NodeId, std::unordered_set<NodeId>>::const_iterator Readers = SourceReaders.find(Owner);
			Readers != SourceReaders.end()
		) for(const NodeId Reader : Readers->second) if(Reader != Scope) Clear(Reader);
		// 終了
		return;
	}

	/**
	 * 依存の逆引と共に利用集合を解放する関数
	 * 此の領域の依存数 D に対し期待値 O(D)
	 * @param Owner 解放する領域
	 * @throws std::bad_alloc 構文・名前又は作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 文字列又は作業列の長さが格納先の上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	void SyntaxModel::EraseBindingRegion(const NodeId Owner) {
		// 領域が登録した逆引の取得
		// 此の領域が登録した逆引だけを解除する
		const BindingRegion *const Found = BindingRegions.Find(Owner);
		InvalidateBindingSources(Owner);
		// 未取得の領域の場合の終了
		if(!Found) return;
		for(const NodeId Scope : Found->Dependencies) {
			const std::unordered_map<NodeId, std::unordered_set<NodeId>>::iterator Readers = BindingReaders.find(Scope);
			if(Readers == BindingReaders.end()) continue;
			Readers->second.erase(Owner);
			if(Readers->second.empty()) BindingReaders.erase(Readers);
		}
		BindingRegions.Erase(Owner);
		// 終了
		return;
	}

	/**
	 * 宣言と供給元の範囲を依存の逆引と共に解放する関数
	 * 供給値の失効費用 Q と自身の依存数 D に対し O(Q + D)
	 * @param Scope 解放する範囲
	 * @throws std::bad_alloc 構文・名前又は作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 文字列又は作業列の長さが格納先の上限を超える場合
	 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
	 */
	void SyntaxModel::EraseBindingScope(const NodeId Scope) const {
		// 束縛範囲の依存の無効化
		InvalidateBindingSources(Scope);
		const BindingScope *const Found = BindingScopes.Find(Scope);
		// 解放済の範囲の終了
		if(!Found) return;
		++BindingChainSerial;
		if(Found->SourceOwner != NoNode) if(
			const std::unordered_map<NodeId, std::unordered_set<NodeId>>::iterator Readers = SourceReaders.find(Found->SourceOwner);
			Readers != SourceReaders.end()
		) {
			Readers->second.erase(Scope);
			if(Readers->second.empty()) SourceReaders.erase(Readers);
		}
		BindingScopes.Erase(Scope);
		// 終了
		return;
	}

	/**
	 * 収集済の範囲を部分木に持ち得るノードと其の祖先の記録関数
	 * 子が持ち得れば親も持ち得る為，記録済の祖先で止める
	 * 新たに記録する祖先の数 H に対し償却 O(H + 1)
	 * @param Node 収集した範囲又は其れを含む部分木の根
	 * @throws std::bad_alloc 表を伸ばすメモリーを確保出来ない場合
	 * @throws std::length_error 表の要素数上限を超える場合
	 */
	void SyntaxModel::MarkBindingScopeHolder(const NodeId Node) const {
		// 表の作成前は作成時に全ての範囲から引く為の終了
		if(!HasBindingScopeHolders) return;
		if(IsBindingScopeHolder.size() < Nodes.size()) IsBindingScopeHolder.resize(Nodes.size());
		for(NodeId Up = Node; Up != NoNode && !IsBindingScopeHolder[Up]; Up = Nodes[Up].Parent) IsBindingScopeHolder[Up] = true;
		// 終了
		return;
	}

	/**
	 * 収集済の範囲を含む部分木の表の初回作成関数
	 * 初回はノード数 N と記録する祖先数 H に対し O(N + H)，以後は O(1)
	 * @throws std::bad_alloc 表を確保出来ない場合
	 * @throws std::length_error 表の要素数上限を超える場合
	 */
	void SyntaxModel::PrepareBindingScopeHolders() const {
		// 作成済の場合の終了
		if(HasBindingScopeHolders) return;
		HasBindingScopeHolders = true;
		IsBindingScopeHolder.assign(Nodes.size(), false);
		for(NodeId Scope = 0; Scope < Nodes.size(); ++Scope) if(BindingScopes.Contains(Scope)) MarkBindingScopeHolder(Scope);
		// 終了
		return;
	}

	/**
	 * 接続したノードが範囲を持ち得る事の祖先への記録関数
	 * 新たに記録する祖先の数 H に対し償却 O(H + 1)
	 * @param Node 親へ接続したノード
	 * @throws std::bad_alloc 表を伸ばすメモリーを確保出来ない場合
	 * @throws std::length_error 表の要素数上限を超える場合
	 */
	void SyntaxModel::InheritBindingScopeHolder(const NodeId Node) const {
		// 範囲を持ち得る部分木を接続した親と其の祖先の記録
		if(HasBindingScopeHolders && Node < IsBindingScopeHolder.size() && IsBindingScopeHolder[Node]) {
			MarkBindingScopeHolder(Nodes[Node].Parent);
		}
		if(Normalization.FlowFacts && Normalization.FlowFacts->MacroBindingScopes.contains(Node)) {
			Normalization.FlowFacts->MarkMacroScopeReader(Nodes[Node].Parent);
		}
		// 終了
		return;
	}

	/**
	 * 書換の前後で影響する範囲の記録関数
	 * 部分木・祖先・子の総探索量 S，破棄する表の総要素数 K，影響する依存の総数 D に対し期待値 O(S + K + D)
	 * @param Node 変更するノード又は接続済のノード
	 * @param ShouldShareWalk 構造を変えない一括の切離の呼出の間で，部分木を辿り終えたノードのマーカーを共有するか
	 * @throws std::bad_alloc 変更範囲又は構文分類の作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 構文分類の作業列の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード又は子の識別子がノード表に無い場合
	 */
	void SyntaxModel::MarkBindingChange(const NodeId Node, const bool ShouldShareWalk) {
		// 書換の前後で影響する範囲の記録
		// 利用集合を未だ収集して居ない構築中の木と，対象外の書換の終了
		if(BindingScopes.IsEmpty() && BindingRegions.IsEmpty() || Node == NoNode || Node >= Nodes.size()) return;
		// 値の束縛を読まない領域と，作用の無いトークンの除外
		const BindingSyntax Shape = GetBindingSyntax(Node);
		bool HasBindingEffect = false;
		switch(Shape) {
		case BindingSyntax::Ignore:
		case BindingSyntax::MemberPart:
			// 呼出の供給値も同じ範囲の記録が所有する
			HasBindingEffect = true;
			break;
		case BindingSyntax::None:
			{
				const NodeId Parent = Nodes[Node].Parent;
				const BindingSyntax ParentShape = GetBindingSyntax(Parent);
				// 束縛のマーカーの有無は仮引数をメンバーにするか等の可視性を変える
				HasBindingEffect =
				IsWord(Node, Word::FunctionScopedBinding) || IsWord(Node, Word::ConstantDecl) || IsTokenRole(Node, Role::RightArrowToken) ||
				Is(Node, Role::BindingMarker);
				if(Parent != NoNode) {
					// 演算子・借用指定・反復の導入語は書込又は有効範囲を変える
					HasBindingEffect = HasBindingEffect ||
					ParentShape == BindingSyntax::Update && (HasField(Node, ChildRole::Operator) || IsTokenRole(Node, Role::ChangeByOneToken)) ||
					ParentShape == BindingSyntax::Loop && (IsWord(Node, Word::ReassignableBinding) || IsWord(Node, Word::ImmutableBinding)) ||
					Is(Parent, Role::BorrowExpr) && Is(Node, Role::MutableSpecifier) || Is(Parent, Role::RefBindingPattern) ||
					Is(Parent, Role::MutablePattern) && Is(Nodes[Parent].Parent, Role::RefBindingPattern);
				}
				// 子孫は原文順に調べ，最初に見付けた作用で止める（後の子のネストを先に辿り尽くさない）
				if(!HasBindingEffect) for(
					std::vector<NodeId> Pending(Nodes[Node].Children.rbegin(), Nodes[Node].Children.rend());
					!HasBindingEffect && !Pending.empty();
				) {
					const NodeId Child = Pending.back();
					Pending.pop_back();
					switch(GetBindingSyntax(Child)) {
					case BindingSyntax::Ignore:
					case BindingSyntax::MemberPart:
						break;
					case BindingSyntax::None:
						Pending.insert(Pending.end(), Nodes[Child].Children.rbegin(), Nodes[Child].Children.rend());
						break;
					default:
						HasBindingEffect = true;
						break;
					}
				}
			}
			break;
		default:
			HasBindingEffect = true;
			break;
		}
		// 束縛に作用しない分類・トークンの書換の終了
		if(!HasBindingEffect) return;
		const NodeId Owner = GetBindingRegionOwner(Node);
		EraseBindingRegion(Owner);
		if(Owner != Root) if(const BindingRegion *const Outer = BindingRegions.Find(Root)) Outer->Captures.reset();
		// 参照・書込先のトークンだけの変更は導入名のインデックスを変えない
		if(Shape == BindingSyntax::Name) {
			NodeId Part = Node;
			for(NodeId Up = GetParentOf(Part); Up != NoNode; Up = GetParentOf(Part)) {
				bool IsIntroduction = false;
				switch(GetBindingSyntax(Up)) {
				case BindingSyntax::NamePattern:
				case BindingSyntax::Pattern:
				case BindingSyntax::RestPattern:
				case BindingSyntax::DefaultPattern:
					// 既定値の参照の変更の終了
					if(HasField(Part, ChildRole::Val) || HasField(Part, ChildRole::Right)) return;
					Part = Up;
					continue;
				case BindingSyntax::Params:
				case BindingSyntax::Param:
				case BindingSyntax::ConstructorParam:
				case BindingSyntax::Catch:
				case BindingSyntax::Decl:
					IsIntroduction = true;
					break;
				case BindingSyntax::Write:
					IsIntroduction = Is(Up, Role::FirstAssignmentBinding) && HasField(Part, ChildRole::Left);
					break;
				case BindingSyntax::Declarator:
					IsIntroduction =
					HasField(Part, ChildRole::Name) || HasField(Part, ChildRole::Declarator) || HasField(Part, ChildRole::Pattern) ||
					HasField(Part, ChildRole::Left);
					break;
				case BindingSyntax::Function:
				case BindingSyntax::FunctionDecl:
				case BindingSyntax::Closure:
				case BindingSyntax::NamedExpr:
				case BindingSyntax::MemberFunction:
				case BindingSyntax::ClassDecl:
				case BindingSyntax::ClassExpr:
				case BindingSyntax::ModuleDecl:
					IsIntroduction = HasField(Part, ChildRole::Name);
					break;
				case BindingSyntax::Loop:
					IsIntroduction = HasField(Part, ChildRole::Pattern) || HasField(Part, ChildRole::Left) || HasField(Part, ChildRole::Name);
					break;
				}
				if(IsIntroduction) break;
				// 同じ名前の供給値と比較名も変更する為，範囲の共有記録を失効する
				break;
			}
		}
		// 範囲を持ち得るノードの表は最初の書換で収集済の範囲から１度作り，以後は収集と接続毎に足す
		PrepareBindingScopeHolders();
		// 変更部分木の有効範囲と，導入を読む外側の範囲の解放
		std::vector<NodeId> ChangedScopes;
		HasStoppedTraversal(
			*this,
			Node,
			[&](const NodeId Cur) -> WalkStep {
				if(ShouldShareWalk) {
					uint8_t &Mark = GetInvalidationMark(Cur).Inputs;
					// 同じ切離で辿り終えた部分木を辿らない事の返戻
					if(Mark) return WalkStep::Skip;
					Mark = 1;
				}
				// 収集済の範囲を持たない部分木を辿らない事の返戻（辿った部分木の範囲は全て解放する）
				if(Cur >= IsBindingScopeHolder.size() || !IsBindingScopeHolder[Cur]) return WalkStep::Skip;
				IsBindingScopeHolder[Cur] = false;
				// 収集済の有効範囲の解放
				if(BindingScopes.Contains(Cur)) {
					EraseBindingScope(Cur);
					ChangedScopes.push_back(Cur);
				}
				// 子の範囲も辿る事の返戻
				return WalkStep::Descend;
			}
		);
		const NodeId Scope = GetBindingScope(Node), OuterScope = GetBindingScope(GetParentOf(Node));
		if(
			const bool IsFunctionBody =
			IsBindingFunction(Scope) && !GetRules().HasFunctionLocalBindings && !Is(Scope, Role::FunctionBindingScope) &&
			HasNodeWithin(GetFieldChild(Scope, ChildRole::Body), Node);
			!IsFunctionBody
		) {
			EraseBindingScope(Scope);
			ChangedScopes.push_back(Scope);
		}
		// `var` の供給元と，名前付の項目を導入する外側の範囲の失効
		// 最内の関数又はモジュール迄の祖先の内，条件を満たし得る外側の範囲・関数又はモジュールと其の直下の子・`var` を導入するブロックと其の直下の子だけを調べる
		if(const NodeId Parent = GetParentOf(Node); Parent != NoNode) {
			const BindingLocation Place = GetBindingLocation(Parent);
			// 祖先の範囲の失効の判定関数
			// O(1)
			// @param Up 変更ノードの祖先
			// @param Prev 祖先の直下で変更ノードを含む子
			// @throws std::out_of_range 照会するノード又は子の識別子がノード表に無い場合
			const auto EraseOuter = [&](const NodeId Up, const NodeId Prev) -> void {
				// 失効の条件を満たす祖先の範囲の解放
				if(
					const BindingSyntax UpShape = GetBindingSyntax(Up), ParentShape = GetBindingSyntax(GetParentOf(Up));
					(Up == Root || IsBindingScope(UpShape)) && !(
						IsBindingFunction(UpShape) && !GetRules().HasFunctionLocalBindings && !Is(Up, Role::FunctionBindingScope) &&
						GetFieldChild(Up, ChildRole::Body) == Prev
					) && (
						Up == OuterScope || UpShape == BindingSyntax::VarBlock || IsBindingFunction(ParentShape) ||
						ParentShape == BindingSyntax::VarBlock
					)
				) {
					EraseBindingScope(Up);
					ChangedScopes.push_back(Up);
				}
				// 終了
				return;
			};
			const NodeId FramePrev = Place.FrameChild == NoNode ? Node : Place.FrameChild;
			if(Place.Frame != NoNode) EraseOuter(Place.Frame, FramePrev);
			if(Place.FrameChild != NoNode) EraseOuter(Place.FrameChild, NoNode);
			// `var` を導入するブロックと其の直下の子は，其のブロックを所属に持つ構文でだけ祖先を確かめる
			if(HasBindingVarBlocks) {
				for(NodeId Prev = Node, Up = Parent; Up != NoNode && Up != Place.Frame; Prev = Up, Up = GetParentOf(Up)) {
					if(GetBindingSyntax(Up) != BindingSyntax::VarBlock) continue;
					EraseOuter(Up, Prev);
					if(Prev != Node) EraseOuter(Prev, NoNode);
				}
			}
			// 外側の範囲は，最内の関数又はモジュール迄の祖先の場合だけ失効する
			if(OuterScope != Place.Frame && OuterScope != Place.FrameChild && GetBindingLocation(OuterScope).Frame == Place.Frame) {
				EraseOuter(OuterScope, NoNode);
			}
		}
		// 変更された型頭部から仮引数を供給する範囲の解放
		const std::unordered_set<NodeId> Changed(ChangedScopes.begin(), ChangedScopes.end());
		for(const NodeId Owner : Changed) {
			const std::pair<ParamScopeIdx::const_iterator, ParamScopeIdx::const_iterator> Readers = ParamScopes.equal_range(Owner);
			for(ParamScopeIdx::const_iterator Reader = Readers.first; Reader != Readers.second; ++Reader) EraseBindingScope(Reader->second);
			ParamScopes.erase(Readers.first, Readers.second);
		}
		// 変更範囲から直接引いた領域だけを解放する
		std::unordered_set<NodeId> Affected;
		for(const NodeId Scope : Changed) {
			if(
				const std::unordered_map<NodeId, std::unordered_set<NodeId>>::iterator Readers = BindingReaders.find(Scope);
				Readers != BindingReaders.end()
			) Affected.insert(Readers->second.begin(), Readers->second.end());
		}
		for(const NodeId Region : Affected) EraseBindingRegion(Region);
		// 終了
		return;
	}
} // namespace Core
