#include "CoreObservation.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Core {
	/**
	 * テキストの１６進表現の取得関数
	 * バイト数 B に対し O(B)
	 * @param Text 観測するテキスト
	 * @return 制御文字を含まない１６進のテキスト
	 * @throws std::bad_alloc テキストのメモリーを確保出来ない場合
	 * @throws std::length_error テキストの長さが上限を超える場合
	 */
	std::string CoreObservation::Hex(const std::string_view Text) {
		// テキストの１６進表現の取得
		std::string Result;
		for(const unsigned char Byte : Text) {
			Result.push_back("0123456789ABCDEF"[Byte >> 4]);
			Result.push_back("0123456789ABCDEF"[Byte & 0XF]);
		}
		// テキストの１６進表現の返戻
		return Result;
	}

	/**
	 * 数値フィールドの追記関数
	 * 数値の桁数 D に対し O(D)
	 * @param Val フィールドの値
	 * @throws std::bad_alloc 観測のメモリーを確保出来ない場合
	 * @throws std::length_error 観測の長さが上限を超える場合
	 */
	void CoreObservation::Append(const size_t Val) {
		// 数値フィールドの追記
		Records.push_back(' ');
		Records.append(std::to_string(Val));
		// 終了
		return;
	}

	/**
	 * テキストフィールドの追記関数
	 * テキストのバイト数 B に対し O(B)
	 * @param Text フィールドのテキスト
	 * @throws std::bad_alloc 観測のメモリーを確保出来ない場合
	 * @throws std::length_error 観測の長さが上限を超える場合
	 */
	void CoreObservation::AppendText(const std::string_view Text) {
		// テキストフィールドの追記
		Records.push_back(' ');
		Records.append(Hex(Text));
		// 終了
		return;
	}

	/**
	 * 固定の種別定義の記録と番号の取得関数
	 * 固定の役割数 R，評価位置数 E とトークン長 B に対し期待値 O(R + E + B)
	 * @param Def 記録する種別（`nullptr` なら番号０を返戻）
	 * @return 初出順の種別の番号
	 * @throws std::bad_alloc 観測又は対応表のメモリーを確保出来ない場合
	 * @throws std::length_error 観測の長さが上限を超える場合
	 */
	size_t CoreObservation::ObserveKind(const KindDef *const Def) {
		// 種別の無い事の返戻
		if(!Def) return 0;
		const std::pair<std::unordered_map<const KindDef *, size_t>::iterator, bool> Entry = Kinds.try_emplace(Def, Kinds.size() + 1);
		if(Entry.second) {
			Records.append("[kind]");
			Append(Entry.first->second);
			Append(Def->IsNamed);
			Append(static_cast<size_t>(Def->Binding));
			AppendText(Def->Roles.to_string());
			Append(static_cast<size_t>(Def->Bindings.Namespace));
			Append(static_cast<size_t>(Def->Bindings.Params));
			Append(static_cast<size_t>(Def->Bindings.PatternRef));
			Append(static_cast<size_t>(Def->Bindings.Constructor));
			Append(Def->Bindings.IsStaticItem);
			Append(Def->Bindings.ShouldRequireImmutableConstantSrc);
			const EvaluationDef &Evaluation = Def->Evaluation;
			Append(static_cast<size_t>(Evaluation.Rule));
			Append(static_cast<size_t>(Evaluation.Children));
			Append(static_cast<size_t>(Evaluation.Invocation));
			Append(static_cast<size_t>(Evaluation.FirstInput));
			Append(static_cast<size_t>(Evaluation.CatchInput));
			Append(static_cast<size_t>(Evaluation.ConditionField));
			Append(Evaluation.ConditionIndex.has_value());
			if(Evaluation.ConditionIndex) Append(*Evaluation.ConditionIndex);
			AppendText(Evaluation.UnevaluatedHead);
			AppendText(Evaluation.UnknownHead);
			Append(Evaluation.HasDeferredArguments);
			Append(Evaluation.DoesEvaluateChildInputs);
			Append(Evaluation.HasEntry);
			Append(Evaluation.IsContainer);
			Append(Evaluation.IsOrdered);
			Append(Evaluation.MaySkipInputs);
			Append(Evaluation.IsRequiredFirst);
			Append(static_cast<size_t>(Evaluation.ThrowBeforeField));
			Append(Evaluation.ConditionalOperators.size());
			for(const std::string_view Operator : Evaluation.ConditionalOperators) AppendText(Operator);
			Append(Evaluation.Inputs.size());
			Records.push_back('\n');
			for(const EvaluationInput &Input : Evaluation.Inputs) {
				Records.append("[evaluation-input]");
				Append(static_cast<size_t>(Input.Field));
				Append(Input.NamedIndex);
				Append(static_cast<size_t>(Input.Class));
				Append(static_cast<size_t>(Input.WhenPresent));
				Append(Input.ChildKind.has_value());
				if(Input.ChildKind) Append(static_cast<size_t>(*Input.ChildKind));
				AppendText(Input.WhenToken);
				AppendText(Input.AfterToken);
				Append(Input.UnlessKind.has_value());
				if(Input.UnlessKind) Append(static_cast<size_t>(*Input.UnlessKind));
				Append(Input.WhenSiblingKind.has_value());
				if(Input.WhenSiblingKind) Append(static_cast<size_t>(*Input.WhenSiblingKind));
				Records.push_back('\n');
			}
		}
		// 初出順の種別の番号の返戻
		return Entry.first->second;
	}

	/**
	 * 生成形式列の記録と番号の取得関数
	 * 新たな形式数 F，部品数 P と固定トークン長 B に対し期待値 O(F + P + B)
	 * @param List 事実が参照する生成形式列
	 * @return 初出順の形式列の番号（空は０）
	 * @throws std::bad_alloc 観測又は対応表のメモリーを確保出来ない場合
	 * @throws std::length_error 観測の長さが上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	size_t CoreObservation::ObserveForms(const CanonicalFormList &List) {
		// 空の形式列の返戻
		if(List.GetView().empty()) return 0;
		std::vector<CanonicalFormList> Pending;
		// 共有する生成形式の照合用の番号の取得
		const auto GetNum = [&](const CanonicalFormList &Input) -> size_t {
			// 空の形式列の返戻
			if(Input.GetView().empty()) return 0;
			const std::pair<std::unordered_map<const CanonicalForm *, size_t>::iterator, bool> Entry =
			Forms.try_emplace(Input.GetView().data(), Forms.size() + 1);
			if(Entry.second) Pending.push_back(Input);
			// 形式列の番号の返戻
			return Entry.first->second;
		};
		const size_t Result = GetNum(List);
		for(size_t Idx = 0; Idx < Pending.size(); ++Idx) {
			const CanonicalFormList Cur = Pending[Idx];
			Records.append("[forms]");
			Append(Forms.at(Cur.GetView().data()));
			Append(Cur.GetView().size());
			Records.push_back('\n');
			for(const CanonicalForm &Form : Cur.GetView()) {
				Records.append("[form]");
				Append(static_cast<size_t>(Form.Operation));
				Append(static_cast<size_t>(Form.Cond));
				AppendText(Form.FixedLexeme);
				AppendText(Form.ClosingLexemes);
				AppendText(Form.ApplicableRoles.to_string());
				Append(Form.Parts.size());
				Records.push_back('\n');
				for(const FormPart &Part : Form.Parts) {
					const size_t Kind = ObserveKind(Part.Def), TokenKind = ObserveKind(Part.TokenDef);
					Records.append("[part]");
					Append(static_cast<size_t>(Part.Role));
					Append(Kind);
					Append(TokenKind);
					Append(static_cast<size_t>(Part.Parent));
					Append(static_cast<size_t>(Part.Field));
					Append(Part.IsNamed);
					Append(Part.BlankKey);
					Append(GetNum(Part.Forms));
					AppendText(Part.FixedLexeme);
					AppendText(Part.Meanings.to_string());
					Records.push_back('\n');
				}
			}
		}
		// 形式列の番号の返戻
		return Result;
	}

	/**
	 * 正規化後の前順番号の取得関数
	 * 期待値 O(1)
	 * @param Node アンカー又はノード（無も可）
	 * @return 前順番号，対応が無ければ０
	 */
	size_t CoreObservation::GetPos(const NodeId Node) const {
		// 正規化後の前順番号の取得
		const std::unordered_map<NodeId, size_t>::const_iterator Found = Positions.find(Node);
		// 前順番号の返戻
		return Found == Positions.end() ? 0 : Found->second;
	}

	/**
	 * ノードの構文事実の記録関数
	 * 新たな生成形式の記録量 F，境界数 C とテキスト長 B に対し O(F + C + B)
	 * @param Syntax ノードの比較用の名前を持つ構文
	 * @param Id 現存するノードの識別子
	 * @throws std::bad_alloc 観測のメモリーを確保出来ない場合
	 * @throws std::length_error 観測の長さが上限を超える場合
	 * @throws FormatLimitExceeded 比較用の名前が未投影の場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void CoreObservation::ObserveFacts(const SyntaxModel &Syntax, const NodeId Id) {
		// ノードの構文事実の記録
		const SyntaxFacts &Facts = Syntax.GetNode(Id).Facts;
		const size_t FormNum = ObserveForms(Facts.GetExtra().Forms), DelimiterNum = ObserveKind(Facts.GetExtra().DelimiterDef);
		const size_t TokenNum = ObserveKind(Facts.TokenDef);
		Records.append("[facts]");
		AppendText(Facts.Meanings.to_string());
		AppendText(Facts.GetExtra().ResultMeanings.to_string());
		Append(Facts.CallEffects);
		Append(static_cast<size_t>(Facts.GetExtra().ExposedPrec + 1));
		Append(Facts.IsRegisteredMacro);
		Append(Facts.CannotResolveTerminalMember);
		Append(Facts.GetExtra().Reference != nullptr);
		if(Facts.GetExtra().Reference) {
			AppendText(Facts.GetExtra().Reference->Name);
			AppendText(Facts.GetExtra().Reference->Meanings.to_string());
			Append(Facts.GetExtra().Reference->IsUnknown);
			AppendText(Facts.GetExtra().Reference->UnboundMeanings.to_string());
			Append(GetPos(Facts.GetExtra().Reference->BindingHead));
			Append(GetPos(Facts.GetExtra().Reference->BindingDecl));
			AppendText(Facts.GetExtra().Reference->BindingMember);
			Append(Facts.GetExtra().Reference->IsGlobal);
		}
		Append(Facts.GetAccess().Mask);
		Append(Facts.GetAccess().Length);
		Append(static_cast<size_t>(Facts.GetAccess().ExactRank + 1));
		Append(Facts.HasBuiltinCastType);
		Append(static_cast<size_t>(Facts.NumericLiteral));
		Append(static_cast<size_t>(Facts.Truth));
		Append(Facts.HasUnitIntVal);
		Append(Facts.GetExtra().HasSettledMeaning);
		Append(Facts.BlankKey);
		Append(Facts.Constraints);
		Append(Facts.DoesDiscardBinding);
		Append(Facts.CanReassignExistingBinding);
		Append(Facts.HasFalseName);
		Append(Facts.HasTrueName);
		Append(Facts.NeedsAngleParens);
		Append(Facts.IsAngleAmbiguous);
		Append(Facts.DoesObserveText);
		Append(Facts.DoesObserveValTokens);
		Append(Facts.DoesRequireInlineCode);
		Append(Facts.DoesPreserveQuoteForm);
		Append(TokenNum);
		Append(DelimiterNum);
		Append(Facts.GetExtra().ImportScope != NoNode);
		Append(GetPos(Facts.GetExtra().ImportScope));
		Append(Facts.Spelling.has_value());
		if(Facts.Spelling) {
			Append(Facts.Spelling->HasNonAscii);
			Append(Facts.Spelling->HasEscape);
		}
		AppendText(Facts.NameIdx ? Syntax.GetCmpNameView(Id) : std::string_view());
		Append(static_cast<bool>(Facts.GetExtra().RegionIdx));
		Append(FormNum);
		Append(Facts.GetExtra().Boundaries.GetView().size());
		Records.push_back('\n');
		for(const SemanticBoundary &Boundary : Facts.GetExtra().Boundaries.GetView()) {
			Records.append("[boundary]");
			Append(Boundary.Before);
			Append(static_cast<size_t>(Boundary.Kind));
			Append(static_cast<size_t>(Boundary.Src));
			AppendText(Boundary.Gap);
			Records.push_back('\n');
		}
		// 終了
		return;
	}

	/**
	 * 投影時の前順を記録するコンストラクター
	 * 投影時のノード数 N に対し O(N)
	 * @param Syntax 書換前の投影した構文
	 * @throws std::bad_alloc 前順列又は走査列のメモリーを確保出来ない場合
	 * @throws std::length_error 前順列又は走査列の長さが上限を超える場合
	 * @throws std::out_of_range 読み取るノードがノード表に無い場合
	 */
	CoreObservation::CoreObservation(const SyntaxModel &Syntax) {
		// 投影時の前順を記録するコンストラクター
		for(std::vector<NodeId> Pending{Syntax.GetRoot()}; !Pending.empty();) {
			const NodeId Node = Pending.back();
			Pending.pop_back();
			Projected.push_back(Node);
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Node);
			Pending.insert(Pending.end(), Children.rbegin(), Children.rend());
		}
		// 終了
		return;
	}

	/**
	 * 正規化した構文とアンカーの対応の記録関数
	 * ノード数 N，テキストの総バイト数 B に対し期待値 O(N + B)
	 * @param Syntax 正規化後の構文
	 * @param Trace 合成済のアンカーの移譲
	 * @throws std::bad_alloc 観測又は走査列のメモリーを確保出来ない場合
	 * @throws std::length_error 観測又は走査列の長さが上限を超える場合
	 * @throws std::out_of_range 読み取るノードがノード表に無い場合
	 */
	void CoreObservation::ObserveSyntax(const SyntaxModel &Syntax, const RewriteTrace &Trace) {
		// 正規化した構文とアンカーの対応の記録
		std::vector<std::pair<NodeId, size_t>> Pending{{Syntax.GetRoot(), 0}}, Order;
		// 後方を参照する導入先も生の番号に依存せず記録する為に，構造上の対応を先に確定する
		while(!Pending.empty()) {
			const std::pair<NodeId, size_t> Cur = Pending.back();
			Pending.pop_back();
			const SyntaxNode &Node = Syntax.GetNode(Cur.first);
			Positions.emplace(Cur.first, Positions.size() + 1);
			Normalized.push_back(Cur.first);
			Order.push_back(Cur);
			for(size_t Idx = Node.Children.size(); Idx--;) Pending.emplace_back(Node.Children[Idx], Cur.second + 1);
		}
		for(const std::pair<NodeId, size_t> &Cur : Order) {
			const SyntaxNode &Node = Syntax.GetNode(Cur.first);
			// 初めて現れた種別の定義（以後のノードは番号で参照する）
			const size_t Kind = ObserveKind(Node.Kind.Def);
			// コメント配置が使う生成由来のマーカーは，中核の構造と構文事実の比較に含めない
			Records.append("[syntax]");
			Append(Cur.second);
			Append(Kind);
			Append(Node.Fields);
			AppendText(Node.Children.empty() ? std::string_view(Node.Lexeme) : std::string_view());
			Records.push_back('\n');
			ObserveFacts(Syntax, Cur.first);
		}
		// コメントの有無と独立して，投影したアンカーの内，移した物とノードを失った物の各置方を記録する（其の他は同じノードの同じ置方）
		for(size_t Idx = 0; Idx < Projected.size(); ++Idx) {
			for(const AnchorSide Side : {AnchorSide::Before, AnchorSide::After, AnchorSide::Inside}) {
				for(const bool IsInline : {false, true}) {
					const std::unordered_map<uint64_t, AnchorMove>::const_iterator Found =
					Trace.Moves.find(RewriteTrace::GetMoveKey(Projected[Idx], Side, IsInline));
					if(Found == Trace.Moves.end() && GetPos(Projected[Idx])) continue;
					const AnchorMove Move = Found == Trace.Moves.end() ? AnchorMove{Projected[Idx], Side} : Found->second;
					Records.append("[anchors]");
					Append(Idx + 1);
					Append(static_cast<size_t>(Side));
					Append(IsInline);
					Append(GetPos(Move.Node));
					Append(static_cast<size_t>(Move.Side));
					Append(Move.IsEmptyBody);
					Append(static_cast<size_t>(Move.Reset));
					Records.push_back('\n');
				}
			}
		}
		// 終了
		return;
	}

	/**
	 * 観測の所有権の受渡関数
	 * O(1)
	 * @return 記録した観測の行
	 */
	std::string CoreObservation::Take() {
		// 観測の所有権の返戻
		return std::move(Records);
	}

	/**
	 * 幅非依存の中間表現の記録関数
	 * 要素数 I とテキストのバイト数 B に対し O(I + B)
	 * @param IR 行分割前の中間表現
	 * @throws std::bad_alloc 観測のメモリーを確保出来ない場合
	 * @throws std::length_error 観測の長さが上限を超える場合
	 * @throws std::out_of_range 属性又はテキストの範囲が不正な場合
	 */
	void CoreObservation::ObserveFormat(const FormatIR &IR) {
		// ドキュメント順の要素と決定単位の属性の記録
		Records.append("[format-root]");
		Append(IR.GroupCount);
		Records.push_back('\n');
		for(uint32_t Pos = 0; Pos < IR.GetSize(); ++Pos) {
			const FormatItem &Element = IR.At(Pos);
			Records.append("[format]");
			Append(static_cast<size_t>(Element.Kind));
			Append(static_cast<size_t>(Element.Generated));
			Append(Element.Form);
			Append(Element.Traits);
			Append(Element.Group);
			Append(GetPos(Element.Node));
			AppendText(IR.GetTextOf(Element));
			Append(Element.Match);
			if(Element.Detail != NoDetail) {
				const FormatItemDetail &Detail = IR.GetDetailOf(Element);
				Append(Detail.UnitOwner);
				Append(Detail.Prefix);
				Append(Detail.Annotation);
				Append(Detail.ExpansionDependency);
				Append(Detail.Provider);
				Append(GetPos(Detail.Before));
				Append(GetPos(Detail.After));
				Append(Detail.IsForced);
			}
			Records.push_back('\n');
		}
		// 終了
		return;
	}

	/**
	 * 選択状態と解決済の出力順の記録関数
	 * 出力順の位置の数 N とテキストのバイト数 B に対し O(N + B)
	 * @param IR 行分割後の中間表現
	 * @throws std::bad_alloc 観測のメモリーを確保出来ない場合
	 * @throws std::length_error 観測の長さが上限を超える場合
	 * @throws std::out_of_range テキストの範囲が不正な場合
	 */
	void CoreObservation::ObserveBroken(const BrokenIR &IR) {
		// グループ毎の選択と所属するノード（元の要素とは別の宣言で再び出す共有部分は別の選択の為に除く）
		const size_t Count = IR.Order.empty() ? IR.GetSize() : IR.Order.size();
		std::vector<std::pair<bool, std::vector<NodeId>>> Selections;
		for(size_t Place = 0; Place < Count; ++Place) {
			if(!IR.Order.empty() && (IR.Order[Place].Element == NoItem || IR.Order[Place].IsRepeated)) continue;
			const FormatItem &Element = IR.At(IR.Order.empty() ? static_cast<uint32_t>(Place) : IR.Order[Place].Element);
			if(Element.Kind != FormatItemKind::GroupBegin) continue;
			if(Selections.size() <= Element.Group) Selections.resize(static_cast<size_t>(Element.Group) + 1);
			const uint8_t Resolution = IR.Order.empty() ? Element.Resolution : IR.OrderResolution[Place];
			std::pair<bool, std::vector<NodeId>> &Selection = Selections[Element.Group];
			Selection.first = Resolution & IsBrokenResolution;
			if(
				Element.Node != NoNode && std::find(Selection.second.begin(), Selection.second.end(), Element.Node) == Selection.second.end()
			) Selection.second.push_back(Element.Node);
		}
		for(size_t Rank = 0; Rank < Selections.size(); ++Rank) {
			Records.append("[selection]");
			Append(Rank);
			Append(Selections[Rank].first);
			Append(Selections[Rank].second.size());
			for(const NodeId Node : Selections[Rank].second) Append(GetPos(Node));
			Records.push_back('\n');
		}
		// 統合宣言毎の区分の先頭の宣言子
		for(uint32_t Pos = 0; Pos < IR.GetSize(); ++Pos) {
			const FormatItem &Element = IR.At(Pos);
			if(Element.Kind != FormatItemKind::DeclBegin) continue;
			Records.append("[partition]");
			Append(GetPos(Element.Node));
			if(const std::span<const uint32_t> Rows = IR.DeclRows.GetRowsOf(Element.Node); !Rows.empty()) for(const uint32_t Row : Rows) {
				Append(Row);
			} else Append(0);
			Records.push_back('\n');
		}
		// 出す要素の採否とテキスト
		for(size_t Place = 0; Place < Count; ++Place) {
			const uint32_t Index = IR.Order.empty() ? static_cast<uint32_t>(Place) : IR.Order[Place].Element;
			Records.append("[broken]");
			if(Index == NoItem) {
				Records.push_back('\n');
				continue;
			}
			const FormatItem &Element = IR.At(Index);
			const uint8_t Resolution = IR.Order.empty() ? Element.Resolution : IR.OrderResolution[Place];
			if(Resolution & IsHiddenResolution || Element.Kind == FormatItemKind::GroupBegin || Element.Kind == FormatItemKind::GroupEnd) {
				Records.resize(Records.size() - std::string_view("[broken]").size());
				continue;
			}
			Append(static_cast<size_t>(Element.Kind));
			Append(Resolution);
			Append(IR.Order.empty() || !IR.Order[Place].IsRepeated ? GetPos(Element.Node) : 0);
			Append(static_cast<size_t>(Element.Generated));
			AppendText(IR.GetTextOf(Element));
			Records.push_back('\n');
		}
		// 終了
		return;
	}

	/**
	 * 確定したコードの配置計画の記録関数
	 * 所有領域を含む断片数 F，テキストのバイト数 B，アンカー・トークン片・区切数 N に対し期待値 O(F + B + N)
	 * @param Syntax 正規化後の構文（所有領域の子の構文を引く）
	 * @param Code コメントを配置する前の変更不能なコード
	 * @throws std::bad_alloc 観測のメモリーを確保出来ない場合
	 * @throws std::length_error 観測の長さが上限を超える場合
	 * @throws std::out_of_range 照会するノードがノード表に無い場合と，所有領域のノードが子の構文を持たない場合
	 */
	void CoreObservation::ObserveLayout(const SyntaxModel &Syntax, const LaidOutCode &Code) {
		// 確定したコードの配置計画の記録
		for(const CodeFragment &Fragment : Code.GetFragments()) {
			Records.append("[laidout]");
			Append(Fragment.Start);
			Append(Fragment.End);
			Append(Fragment.IsBlank);
			Records.push_back(' ');
			for(uint32_t Idx = 0; Idx < Fragment.PrefixTabs; ++Idx) Records.append("09");
			Records.append(Hex(Fragment.Text));
			Records.push_back('\n');
		}
		const AnchorPositionMap &Anchors = Code.GetAnchors();
		for(const NodeId Node : Normalized) {
			if(Node >= Anchors.Nodes.size()) continue;
			const NodeSpan &Span = Anchors.Nodes[Node];
			Records.append("[placement]");
			Append(GetPos(Node));
			Append(Span.StartFragment);
			Append(Span.Start);
			Append(Span.EndFragment);
			Append(Span.End);
			Append(Span.IsPlaced);
			Records.push_back('\n');
		}
		for(size_t Idx = 0; Idx < Anchors.FragmentTabs.size(); ++Idx) {
			Records.append("[fragment]");
			Append(Idx);
			Append(Anchors.FragmentTabs[Idx]);
			Append(Idx < Anchors.VerbatimBreaks.size() ? Anchors.VerbatimBreaks[Idx] : 0);
			Records.push_back('\n');
		}
		for(const CodePiece &Piece : Anchors.Pieces) {
			Records.append("[piece]");
			Append(Piece.Start);
			Append(Piece.End);
			Append(Piece.Shapes);
			Records.push_back('\n');
		}
		for(const OwnedRegionSpan &Owned : Anchors.OwnedRegions) {
			Records.append("[owned]");
			Append(GetPos(Owned.Node));
			Append(Owned.FirstFragment);
			Append(Owned.EndFragment);
			Append(Owned.Terminal.has_value());
			if(Owned.Terminal) {
				Append(static_cast<size_t>(Owned.Terminal->Kind));
				Append(Owned.Terminal->Fragment);
				Append(Owned.Terminal->Offset);
			}
			Records.push_back('\n');
			const SyntaxModel &ChildSyntax = *Syntax.GetRegionSyntaxOf(Owned.Node);
			CoreObservation Child(ChildSyntax);
			Child.ObserveSyntax(ChildSyntax, RewriteTrace());
			Child.ObserveLayout(ChildSyntax, *Owned.Placement);
			Records.append(Child.Take());
			Records.append("[owned-end]\n");
		}
		const std::optional<uint32_t> TailTabs = Code.GetTailTabs();
		Records.append("[following]");
		Append(TailTabs.has_value());
		Append(TailTabs.value_or(0));
		Records.push_back('\n');
		Records.append("[ending]");
		Append(Code.GetEnding().DoesEndWithNewline);
		Records.push_back('\n');
		// 終了
		return;
	}
} // namespace Core
