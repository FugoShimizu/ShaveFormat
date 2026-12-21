#include "LintAnalyzer.hpp"
#include "../Core/CommentRepository.hpp"
#include "../Core/ControlFlow.hpp"
#include "../Core/DocCommentReader.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// 構文の役割と識別子
using Core::ChildRole;
using Core::NodeId;
using Core::NoNode;
using Core::Role;

/**
 * 正規化した構文・コメント・最終テキストの位置を読む静的解析のコンストラクター
 * O(1)
 * @param Syntax 正規化した構文
 * @param Code 確定したコード
 * @param Comments 同期・本文正規化済のコメント
 * @param Facts 最終位置と共通解析のデータ
 * @param Plan 最終テキストの行頭の位置表を持つ配置計画
 */
LintAnalyzer::LintAnalyzer(
	const Core::SyntaxModel &Syntax,
	const LaidOutCode &Code,
	const Core::CommentRepository &Comments,
	const StaticLint::OutputFacts &Facts,
	const CommentPlacementPlan &Plan
) : RequiredLines { { Syntax }, {}, Facts.BodyInline, Facts.DeclRows },
Syntax(Syntax),
Repository(Comments),
Facts(Facts),
Flow(*Facts.Flow),
Rules(Syntax.GetRules()),
Code(Code),
Plan(Plan) {}

/**
 * ノードの開始位置の取得関数
 * O(1)
 * @param Id 対象のノード
 * @return 最終テキストの開始バイト位置（空のノードは０）
 */
uint32_t LintAnalyzer::GetBeginOf(const NodeId Id) const {
	// ノードの開始バイト位置又は空のノードの原点の返戻
	return Id == NoNode ? 0 : Facts.Positions[Id].Start;
}

/**
 * ノードの終端位置の取得関数
 * O(1)
 * @param Id 対象のノード
 * @return 最終テキストの終端バイト位置（空のノードは０）
 */
uint32_t LintAnalyzer::GetEndOf(const NodeId Id) const {
	// ノードの終端バイト位置又は空のノードの原点の返戻
	return Id == NoNode ? 0 : Facts.Positions[Id].End;
}

/**
 * ノードの出力位置の取得関数
 * O(1)
 * @param Id 対象のノード
 * @return 最終テキストの０始まりの行・列（空のノードは原点）
 */
StaticLint::OutputPoint LintAnalyzer::GetPointOf(const NodeId Id) const {
	// ノードの出力位置又は空のノードの原点の返戻
	return Id == NoNode ? StaticLint::OutputPoint{} : Facts.Positions[Id].Point;
}

/**
 * 定義の名前のノードの取得関数
 * 名前を取得する迄に辿るシグネチャのノード数 V に対し O(V)
 * @param Function 対象の関数
 * @return 名前のノード（無名なら空）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
NodeId LintAnalyzer::GetFunctionNameOf(const NodeId Function) const {
	// 名前の場が有る場合の其のノードの返戻
	if(const NodeId Name = Syntax.GetFieldChild(Function, ChildRole::Name); Name != NoNode) return Name;
	NodeId Found = NoNode;
	WalkChildrenCursor(
		Function,
		[this, &Found](const NodeId Child) -> bool {
			// 名前を取得済又は本体に達した場合の探索打切の返戻
			if(Found != NoNode || Syntax.Is(Child, Role::FunctionBodyContainer)) return false;
			if(
				Syntax.Is(Child, Role::FunctionNameIdentifier) || Syntax.Is(Child, Role::OperatorName) ||
				Syntax.Is(Child, Role::UserDefinedOperator)
			) Found = Child;
			// 名前が見付からない場合の探索継続の返戻
			return Found == NoNode;
		}
	);
	// 探索した関数名のノードの返戻
	return Found;
}

/**
 * ドキュメントの説明対象の宣言名の取得関数
 * 名前の場を持たない宣言は，名前の場を持つ唯一の名前付の子（宣言の唯一の指定）の名前とする
 * 名前のテキスト長 B に対し O(B)
 * @param Target ドキュメントの説明対象
 * @return 宣言名（決まらなければ空）
 * @throws std::bad_alloc 名前のテキストのメモリーを確保出来ない場合
 * @throws std::length_error 名前のテキストが格納先の上限を超える場合
 * @throws std::out_of_range 照会する識別子が表に無い場合
 */
std::string LintAnalyzer::GetDeclaredNameOf(const NodeId Target) const {
	// 名前の場又は唯一の指定の名前の場
	NodeId Name = Syntax.GetFieldChild(Target, ChildRole::Name);
	if(Name == NoNode && Syntax.GetNamedChildCount(Target) == 1) {
		Name = Syntax.GetFieldChild(Syntax.GetNamedChild(Target, 0), ChildRole::Name);
	}
	// 宣言名のテキストの返戻
	return Name == NoNode ? std::string() : Syntax.GetText(Name);
}

/**
 * 所属する宣言子の後置戻値型の型部分の取得関数
 * 仮引数・初期値・本体へ探索を広げず，所有する宣言子のラッパーだけを辿る
 * 宣言子の深さ D と直接の子数 C の総和に対し O(D + C)
 * @param Declarator 後置戻値型を読む宣言子
 * @return 矢印と先行するコメントを除いた型部分（無ければ空）
 * @throws std::out_of_range ノードが表に無い場合
 */
NodeId LintAnalyzer::GetTrailingReturnTypeOf(NodeId Declarator) const {
	// 宣言子の後置戻値型の探索
	while(Declarator != NoNode) {
		if(const NodeId Type = Syntax.GetFirstNamedChildWithRole(Declarator, Role::TrailingReturnType); Type != NoNode) {
			// 矢印と先行するコメントを除いた型部分の返戻
			for(const NodeId Part : Syntax.GetChildrenOf(Type)) if(Syntax.IsNamed(Part) && !Syntax.Is(Part, Role::Comment)) return Part;
			// 型部分を確認出来ない場合の返戻
			return NoNode;
		}
		Declarator = Flow.GetNextDeclarator(Declarator);
	}
	// 後置戻値型の無い事の返戻
	return NoNode;
}

/**
 * 親の直下に在る名前無トークンの取得関数
 * 調べる子の数 V と比較するテキストの総長 B に対し O(V + B)
 * @param Parent 対象の構文
 * @param Spelling トークンの綴り
 * @return 一致するトークンのノード（無ければ空）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
NodeId LintAnalyzer::GetTokenChildOf(const NodeId Parent, const std::string_view Spelling) const {
	// 綴りが一致する名前無の子の返戻
	for(const NodeId Child : Syntax.GetChildrenOf(Parent)) if(!Syntax.IsNamed(Child) && Syntax.GetText(Child) == Spelling) {
		// 綴りが一致する子の返戻
		return Child;
	}
	// 一致する子が無い場合の返戻
	return NoNode;
}

/**
 * 仮引数又は束縛の型指定の有無の判定関数
 * 直接の子と分解の束縛の子数の総数 C に対し O(C)
 * @param Node 型指定を読む仮引数又は束縛
 * @return 共有の指定を含め型が明示されて居るか
 * @throws std::out_of_range ノードが表に無い場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列又は作業表の要素数上限を超える場合
 */
bool LintAnalyzer::HasExplicitTypeOf(const NodeId Node) const {
	// 型のフィールド・型注釈・コロンに続く型指定を持つ事の返戻
	if(
		Syntax.GetFieldChild(Node, ChildRole::Type) != NoNode ||
		Syntax.GetFirstNamedChildWithRole(Node, Role::TypeAnnotation) != NoNode ||
		Syntax.HasTokenRoleChild(Node, Role::ColonToken) && Syntax.GetFirstNamedChildWithRole(Node, Role::PostParamResultType) != NoNode
	) return true;
	if(Syntax.Is(Node, Role::TypeHintBindingGroup)) {
		bool HasBinding = false;
		for(const NodeId Child : Syntax.GetChildrenOf(Node)) if(Syntax.Is(Child, Role::VarDecl)) {
			HasBinding = true;
			// 分解した束縛の型指定の不足の返戻
			if(!HasExplicitTypeOf(Child)) return false;
		}
		// 各束縛へ型を指定済かの返戻
		return HasBinding;
	}
	// 型指定の無い事の返戻
	return false;
}

/**
 * 後置戻値型を導く先頭の auto かの判定関数
 * 所有する宣言子の深さ D と直接の子数 C の総和に対し O(D + C)
 * @param Node 推論指定の型のノード
 * @return 全ての宣言子の後置戻値型を導く必須の指定か
 * @throws std::out_of_range ノードが表に無い場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 構築する文字列又は作業表の要素数上限を超える場合
 */
bool LintAnalyzer::HasRequiredAuto(const NodeId Node) const {
	// 推論指定を所有する宣言子の確認
	const NodeId Owner = Syntax.GetParentOf(Node), OwnDeclarator = Syntax.GetFieldChild(Owner, ChildRole::Declarator);
	// decltype(auto) 又は後置戻値型の中の推論指定を先頭のプレースホルダーと区別した場合の返戻
	if(
		Syntax.GetFieldChild(Owner, ChildRole::Type) != Node || Syntax.GetNamedChildCount(Node) != 1 ||
		!Syntax.Is(Syntax.GetNamedChild(Node, 0), Role::DeducedTypeKeyword) || OwnDeclarator == NoNode
	) return false;
	bool HasDeclarator = false;
	for(const NodeId Child : Syntax.GetChildrenOf(Owner)) {
		if(Child != OwnDeclarator && !Syntax.Is(Child, Role::DeclInitDeclarator)) continue;
		HasDeclarator = true;
		// 推論を要する宣言子を含む場合の返戻
		if(GetTrailingReturnTypeOf(Child) == NoNode) return false;
	}
	// 全ての宣言子に後置戻値型が在るかの返戻
	return HasDeclarator;
}

/**
 * 関数の明示された戻値型のノードの取得関数
 * シグネチャ・所有する宣言子・結果のコンテナーの子数の総数 C に対し O(C)
 * @param Function 戻値型を読む関数のノード
 * @return 戻値型のノード（明示無なら空）
 * @throws std::bad_alloc 収集中の読取記録の追加に失敗した場合
 * @throws std::out_of_range 子の識別子が構文表に無い場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
NodeId LintAnalyzer::GetExplicitReturnTypeOf(const NodeId Function) const {
	// 戻値型の場・型注釈・仮引数の後の結果型・後置の戻値型の順の探索
	NodeId Type = Syntax.GetFieldChild(Function, ChildRole::ReturnType);
	if(Type == NoNode) Type = Syntax.GetFirstNamedChildWithRole(Function, Role::TypeAnnotation);
	if(Type == NoNode) {
		bool HasParams = false;
		for(const NodeId Child : Syntax.GetChildrenOf(Function)) {
			HasParams |= Syntax.Is(Child, Role::ParamContainer);
			if(HasParams && Syntax.Is(Child, Role::PostParamResultType)) {
				Type = Child;
				break;
			}
		}
	}
	if(Type == NoNode) {
		const NodeId Declarator = Syntax.GetFieldChild(Function, ChildRole::Declarator);
		Type = GetTrailingReturnTypeOf(Declarator == NoNode ? Function : Declarator);
	}
	// 名前の前に戻値型を書く文法の型の場（推論の指定は明示された型でない）
	if(
		const NodeId Leading = Syntax.GetFieldChild(Function, ChildRole::Type);
		Type == NoNode && !Syntax.Is(Leading, Role::PlaceholderTypeSpecifier) && !Syntax.Is(Leading, Role::LambdaFunctionType)
	) Type = Leading;
	// クロージャのヘッダーの矢印に続く明示型だけを取得する
	if(
		const NodeId Header = Syntax.GetFieldChild(Function, ChildRole::Type);
		Type == NoNode && Syntax.Is(Header, Role::LambdaFunctionType) && Syntax.HasTokenRoleChild(Header, Role::RightArrowToken)
	) Type = Syntax.GetFirstNamedChildWithRole(Header, Role::PostParamResultType);
	// 関数の結果型の場だけを取得し，別の所有者の式を結果型と混同しない
	if(Type == NoNode && Syntax.Is(Function, Role::FunctionScope)) Type = Syntax.GetFieldChild(Function, ChildRole::Result);
	if(Syntax.Is(Type, Role::TypeAnnotation) && Syntax.GetNamedChildCount(Type)) Type = Syntax.GetNamedChild(Type, 0);
	// １つの結果宣言の型だけを取得し，複数名又は複数結果を真偽値１つと扱わない
	if(Syntax.Is(Type, Role::ParamContainer) && Syntax.GetNamedChildCount(Type) == 1) {
		if(const NodeId Entry = Syntax.GetNamedChild(Type, 0); Syntax.Is(Entry, Role::ParamDecl)) {
			if(
				const NodeId ValType = Syntax.GetFieldChild(Entry, ChildRole::Type), Name = Syntax.GetFieldChild(Entry, ChildRole::Name);
				ValType != NoNode && (Name == NoNode || Syntax.Is(Name, Role::Identifier)) &&
				Syntax.GetNamedChildCount(Entry) == (Name != NoNode) + 1U
			) Type = ValType;
		}
	}
	// 明示された戻値型のノードの返戻
	return Type;
}

/**
 * コメント本文の位置を最終テキストへコピーする関数
 * 本文の論理行を，配置計画が描画した同じ行の物理行の中から探す
 * 初回は本文長 B に対し O(B)，本文行数 L と初めて照合する行の長さ S に対し平均 O(log(L + 1) + S²)
 * @param Idx 最終テキストのコメントの番号
 * @param Body 記法を除いた本文
 * @param Offset 本文内のバイト位置
 * @return 最終テキストの行と UTF-8 バイト列
 * @throws std::bad_alloc 本文の行インデックスのメモリーを確保出来ない場合
 * @throws std::length_error 本文の行インデックスの要素数上限を超える場合
 */
StaticLint::OutputPoint LintAnalyzer::GetPointInComment(
	const size_t Idx,
	const std::string_view Body,
	const size_t Offset
) const {
	// 対象コメントの位置と描画した物理行の取得
	const StaticLint::CommentFacts &Comment = Facts.Comments[Idx];
	const std::span<const std::string> Rows = Plan.GetInsertions()[Comment.Placed->Insertion].GetComment().GetLines();
	// 本文の外を指す位置の場合の元の位置の返戻
	if(Offset >= Body.size()) return Comment.Range.Point;
	// 同じ本文の行頭を１度だけインデックス化する
	const std::pair<std::unordered_map<const char *, std::vector<CommentLine>>::iterator, bool> Entry =
	CommentLines.try_emplace(Body.data());
	std::vector<CommentLine> &Lines = Entry.first->second;
	if(Entry.second) {
		Lines.push_back({ 0, std::nullopt });
		for(size_t Pos = 0; Pos < Body.size(); ++Pos) if(Body[Pos] == '\n') Lines.push_back({ Pos + 1, std::nullopt });
	}
	const std::vector<CommentLine>::iterator Line = std::upper_bound(
		Lines.begin(),
		Lines.end(),
		Offset + 1,
		// 本文の位置に対する行頭の大小比較
		[](const size_t Pos, const CommentLine &Candidate) -> bool {
			// 対象位置より後の行頭かの返戻
			return Pos < Candidate.Begin;
		}
	) - 1;
	// 開始記号を独立の行に置く囲みは，本文の行を其の次の物理行から数える（行記法で置いた物は開始記号の行を持たない）
	const size_t OpenerRows = Comment.Form && Comment.Form->Format.ShouldSeparateOpener &&
	Core::CommentRepository::IsBlockNotation(Core::CommentRepository::GetOutputNotationOf(*Comment.Form)) ? 1 : 0;
	const size_t LineIdx = static_cast<size_t>(Line - Lines.begin()), RowIdx = LineIdx + OpenerRows;
	// 物理行の中の範囲の始まり（最初の行はコメントの始まり）
	const size_t SrcRow = Comment.Range.Point.Row + RowIdx, RowStart = RowIdx ? 0 : Comment.Range.Start - Comment.Placed->FirstLine;
	if(!Line->Match) {
		Line->Match = std::string_view::npos;
		if(RowIdx < Rows.size()) {
			std::string_view Row = Rows[RowIdx];
			// 最後の物理行はコメントの終わり迄
			const uint32_t LineStart = RowIdx ? Facts.LineStarts[SrcRow] : Comment.Placed->FirstLine;
			if(RowIdx + 1 == Rows.size()) Row = Row.substr(0, Comment.Range.End - LineStart);
			if(RowStart < Row.size()) {
				Line->Match = Row.substr(RowStart).find(
					Body.substr(Line->Begin, (Line + 1 == Lines.end() ? Body.size() : (Line + 1)->Begin - 1) - Line->Begin)
				);
			}
		}
	}
	// テキストが一致しない場合の元の位置の返戻
	if(*Line->Match == std::string_view::npos) return Comment.Range.Point;
	// 本文内の位置に対応する最終テキストの位置の返戻
	return {
		static_cast<uint32_t>(SrcRow),
		static_cast<uint32_t>((RowIdx ? 0 : Comment.Range.Point.Column) + *Line->Match + Offset - Line->Begin)
	};
}

/**
 * 投影した構文の破損の判定関数
 * 部分木のノード数 N に対し O(N)
 * @param Id 対象のノード
 * @return 未修復の構文破損を含むか
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
bool LintAnalyzer::HasError(const NodeId Id) const {
	// 未修復の構文破損の有無の返戻
	return Id != NoNode && Syntax.GetNode(Id).Facts.Has(Core::ConstraintKind::ContainsError);
}

/**
 * 単一式の最外の括弧の取得関数
 * 探索するノード又はテキストの長さ N に対し O(N)
 * @param Id 内側の式
 * @return 同じ値を表す最外の括弧又は元の式
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
NodeId LintAnalyzer::GetOutermostGroup(NodeId Id) const {
	// 対象範囲の走査
	for(
		NodeId Parent = Syntax.GetParentOf(Id);
		Parent != NoNode && Syntax.Is(Parent, Role::GroupingParen) && Syntax.GetNamedChildCount(Parent) == 1 &&
		Syntax.GetChildCount(Parent) == 3; // 開括弧・内容・閉括弧の３子
		Parent = Syntax.GetParentOf(Id)
	) Id = Parent;
	// 値を変えずに包む最外の括弧の返戻
	return Id;
}

/**
 * ドキュメントコメントの装飾を除いた論理行の追加関数
 * 最終テキストを投影した記録（記法・役割・本文の分解済）の論理行を読む
 * 本文の長さ N に対し O(N)
 * @param Record 最終テキストを投影したコメントの記録
 * @param Lines 本文の論理行の追加先
 * @return 最初に追加した論理行が始まる記録内の位置（行内の装飾を含む）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::logic_error 呼出先で構文・所有関係の内部契約が成立しない場合
 */
size_t LintAnalyzer::AppendSrcLogicalLines(const CommentRecord &Record, std::vector<std::string> &Lines) const {
	// 分解済の本文の論理行の直接追加
	Core::DocCommentReader::AppendLogicalLines(Record, Lines);
	const std::string_view Text = Core::CommentRepository::GetOutputTextOf(Record);
	// 先頭の空行だけを除いた論理行の開始位置の返戻
	return Core::CommentRepository::IsBlockNotation(Core::CommentRepository::GetOutputNotationOf(Record)) ?
	std::min(Text.find_first_not_of('\n'), Text.size()) :
	0;
}
