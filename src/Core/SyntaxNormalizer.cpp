#include "SyntaxNormalizer.hpp"
#include "BodyStructure.hpp"
#include "ControlFlow.hpp"
#include "SyntaxGeneration.hpp"
#include "../Profile/UnicodeCaseFolding.hpp"
#include "../Util/CharClass.hpp"
#include "../Util/FormatLimitExceeded.hpp"
#include "../Util/ParserAllocator.hpp"
#include "../Util/TextEdit.hpp"
#include "../Util/WorkSort.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace Core {
	/**
	 * 親の結果を継承する正規化障壁の取得関数
	 * 通常側は親の結果を共有し，基準側は各照会で祖先を全て調べる
	 * 通常側は未収集又は失効した祖先数 A に対し期待値 O(A + 1)，基準側は祖先深度 H に対し O(H + 1)
	 * @param Syntax 現在の収集が読む構文
	 * @param Id 自身を含む障壁を調べるノード
	 * @return 対象自身を含む祖先のエラー・保護領域の有無
	 * @throws std::bad_alloc 障壁又は祖先列のメモリーを確保出来ない場合
	 * @throws std::length_error 祖先列又は障壁の要素数上限を超える場合
	 * @throws std::out_of_range 対象又は継承先がノード表に無い場合
	 */
	const SyntaxNormalizer::NormalizationBarrier &SyntaxNormalizer::GetNormalizationBarrierOf(
		const SyntaxModel &Syntax,
		const NodeId Id
	) {
		// 親の結果を継承する正規化障壁の取得
		#if defined(ShaveFormatRefFacts)
		NormalizationBarrier Barrier;
		bool HasInterpolationBoundary = false;
		for(NodeId Up = Id; Up != NoNode; Up = Syntax.GetParentOf(Up)) {
			Barrier.HasError |= Syntax.Is(Up, Role::Error);
			Barrier.HasTextBarrier |=
			Syntax.GetNode(Up).Facts.TokenSpacing != TokenSpacingMode::None || Syntax.GetNode(Up).Facts.DoesObserveText ||
			Syntax.GetNode(Up).Facts.DoesObserveValTokens;
			Barrier.DoesRequireInlineCode |= Syntax.GetNode(Up).Facts.DoesRequireInlineCode;
			Barrier.IsQuoted |= !HasInterpolationBoundary && Syntax.Is(Up, Role::VerbatimQuotedStr);
			HasInterpolationBoundary |= Syntax.Is(Up, Role::StrInterpolation);
		}
		Barrier.IsProtected = Barrier.HasError || Barrier.HasTextBarrier || Barrier.IsQuoted;
		// 取得済の参照を保つ基準側の障壁（テスト専用の構築だけが持つ）
		const std::shared_ptr<const NormalizationBarrier> Result = std::make_shared<const NormalizationBarrier>(Barrier);
		Syntax.EditNormalizationFacts().RefFacts.push_back(Result);
		// 取得済の参照を保つ照会結果の返戻
		return *Result;
		#else
		NormalizationFacts &Facts = Syntax.EditNormalizationFacts();
		std::vector<NodeId> &Missing = Facts.BarrierPath;
		Missing.clear();
		NormalizationBarrier Added;
		const NormalizationBarrier *Result = nullptr;
		for(NodeId Up = Id; Up != NoNode; Up = Syntax.GetParentOf(Up)) {
			if(const NormalizationBarrier *const Found = Facts.NormalizationBarriers.Find(Up)) {
				Result = Found;
				Added = *Result;
				break;
			}
			Missing.push_back(Up);
		}
		for(std::vector<NodeId>::const_reverse_iterator Item = Missing.rbegin(); Item != Missing.rend(); ++Item) {
			Added.HasError |= Syntax.Is(*Item, Role::Error);
			Added.HasTextBarrier |=
			Syntax.GetNode(*Item).Facts.TokenSpacing != TokenSpacingMode::None || Syntax.GetNode(*Item).Facts.DoesObserveText ||
			Syntax.GetNode(*Item).Facts.DoesObserveValTokens;
			Added.DoesRequireInlineCode |= Syntax.GetNode(*Item).Facts.DoesRequireInlineCode;
			Added.IsQuoted = Syntax.Is(*Item, Role::VerbatimQuotedStr) || !Syntax.Is(*Item, Role::StrInterpolation) && Added.IsQuoted;
			Added.IsProtected = Added.HasError || Added.HasTextBarrier || Added.IsQuoted;
			Result = &Facts.NormalizationBarriers.Emplace(*Item, NormalizationBarrier(Added));
		}
		// 対象が不在の場合の送出
		if(!Result) throw std::out_of_range("the normalisation barrier of an absent node was requested");
		// 親から継承した障壁の返戻
		return *Result;
		#endif
	}

	/**
	 * 保つトークン列を変える書換かの判定関数（整形仕様 2.1，5.6）
	 * 規則の対象が列の外に在っても，列の中のノードへの操作は列を変える
	 * 親と共に除くノードは，列を持つ構文が残らない為に数えない
	 * 操作の総数 S に対し期待値 O(S)
	 * @param Syntax 書換の前の構文
	 * @param Steps １つの対象の書換の操作
	 * @return 残るトークン列を変える操作を持つなら `true`
	 * @throws std::bad_alloc 除くノードの集合のメモリーを確保出来ない場合
	 * @throws std::out_of_range 操作の対象がノード表に無い場合
	 */
	bool SyntaxNormalizer::DoesChangeTokenSeq(const SyntaxModel &Syntax, const std::span<const RewriteStep> Steps) {
		// 除くノードの収集
		std::unordered_set<NodeId> Removed;
		for(const RewriteStep &Step : Steps) if(Step.Kind == RewriteKind::Remove) Removed.insert(Step.Target);
		// 親を残してトークン列の中を変える操作の有無の返戻
		return std::ranges::any_of(
			Steps,
			[&](const RewriteStep &Step) -> bool {
				// 残る列の中のノードへの操作かの返戻
				return Syntax.GetNode(Step.Target).Facts.TokenSpacing != TokenSpacingMode::None &&
				!Removed.contains(Syntax.GetParentOf(Step.Target));
			}
		);
	}

	/**
	 * ノードの構文順の整列関数（整形仕様 6.1）
	 * 候補の祖先だけを根から辿り，木から外れたノードを除いて現在の子の位置で並べる
	 * 祖先の接続と走査の作業列を共有し，順序番号の採番と編集の追跡を起動しない
	 * 候補数 K，今回と前回の祖先数 P，追加ノード数 A と順を復元する親の直接子数 C に対し O(K + P + A + C)，C は構文のノード数以下
	 * @param Syntax 構文モデル
	 * @param Found 候補（重複を含み得る）
	 * @return 構文順の重複の無い候補
	 * @throws std::bad_alloc 候補又は経路のメモリーを確保出来ない場合
	 * @throws std::length_error 候補又は位置の要素数上限を超える場合
	 * @throws std::out_of_range 候補又は祖先がノード表に無い場合
	 */
	std::vector<NodeId> SyntaxNormalizer::SortInDocOrder(const SyntaxModel &Syntax, const std::vector<NodeId> &Found) const {
		// 空の候補の返戻
		if(Found.empty()) return {};
		// 前の整列で使った枠だけを消し，ノードの追加分だけ表を伸ばす
		std::vector<DocOrderPath> &Paths = DocOrder.Paths;
		for(const NodeId Id : DocOrder.Visited) Paths[Id] = {};
		DocOrder.Visited.clear();
		if(Paths.size() < Syntax.GetNodeCount()) Paths.resize(Syntax.GetNodeCount());
		const NodeId Root = Syntax.GetRoot();
		DocOrder.Visited.push_back(Root);
		Paths[Root].IsKnown = true;
		std::vector<NodeId> &Missing = DocOrder.Missing, Ordered;
		Ordered.reserve(Found.size());
		for(const NodeId Node : Found) {
			if(Node == NoNode || Syntax.IsRemovedNode(Node)) continue;
			Missing.clear();
			NodeId Up = Node;
			while(Up != NoNode && !Paths[Up].IsKnown) {
				Missing.push_back(Up);
				Up = Syntax.GetParentOf(Up);
			}
			if(Up == NoNode) continue;
			NodeId Parent = Up;
			for(std::vector<NodeId>::const_reverse_iterator Child = Missing.crbegin(); Child != Missing.crend(); ++Child) {
				DocOrder.Visited.push_back(*Child);
				Paths[*Child].IsKnown = true;
				Paths[*Child].Next = Paths[Parent].First;
				Paths[Parent].First = *Child;
				Parent = *Child;
			}
			Paths[Node].IsSelected = true;
		}
		// 祖先の経路だけを辿り，葉から根の探索と同じ作業列を再使用する
		Missing.clear();
		Missing.push_back(Root);
		while(!Missing.empty()) {
			const NodeId Id = Missing.back();
			const DocOrderPath &Path = Paths[Id];
			Missing.pop_back();
			if(Path.IsSelected) Ordered.push_back(Id);
			const size_t Begin = Missing.size();
			for(NodeId Child = Path.First; Child != NoNode; Child = Paths[Child].Next) Missing.push_back(Child);
			const std::span<NodeId> Children = std::span<NodeId>(Missing).subspan(Begin);
			// スタックから構文順に取り出せる兄弟列は，其の儘使う
			if(
				const auto IsLater = [&Syntax](const NodeId Left, const NodeId Right) -> bool {
					// 同じ親の現在の子位置が後かの返戻
					return Syntax.GetNode(Left).Idx > Syntax.GetNode(Right).Idx;
				}; !WorkSort::IsSorted(std::span<const NodeId>(Children), IsLater)
			) {
				// 候補の登録順が混在する親だけ，現在の子列から選択済の経路を逆順に取り出す
				// 各親の子列を高々１度読み，比較整列の対数の費用を加えない
				size_t Next = 0;
				for(const NodeId Child : Syntax.GetChildrenOf(Id) | std::views::reverse) if(Paths[Child].IsKnown) Children[Next++] = Child;
			}
		}
		// 構文順の候補の返戻
		return Ordered;
	}

	/**
	 * 対象の祖先が正規化を許さない領域かの判定関数
	 * 対象の親から祖先の保護判定を読む
	 * 祖先深度 D に対し O(D + 1)，通常側で変更の無い祖先を共有する照会は期待値 O(1)
	 * @param Syntax 構文モデル
	 * @param Id 正規化の対象
	 * @return エラー又は保存するトークン列の祖先が在れば `true`
	 * @throws std::bad_alloc 障壁又は祖先列のメモリーを確保出来ない場合
	 * @throws std::length_error 祖先列又は障壁の要素数上限を超える場合
	 * @throws std::out_of_range 対象又は継承先がノード表に無い場合
	 */
	bool SyntaxNormalizer::HasProtectedNormalizationAncestor(const SyntaxModel &Syntax, const NodeId Id) const {
		// 対象の祖先が正規化を許さない領域かの判定
		const NodeId Parent = Syntax.GetParentOf(Id);
		// 祖先の障壁の返戻
		return Parent != NoNode && GetNormalizationBarrierOf(Syntax, Parent).IsProtected;
	}

	/**
	 * 対象自身が保護領域であるか，保護領域を含むかの判定関数
	 * 並替・移動で保護領域と前後のトークンの対応を変えない為に，対象の祖先・自身の障壁と部分木のエラーの事実を読む
	 * 祖先深度 D に対し O(D + 1)，通常側で変更の無い祖先を共有する照会は期待値 O(1)
	 * @param Syntax 構文モデル
	 * @param Id 並替・移動の対象
	 * @return 対象が保護領域か，保護領域を部分木に含めば `true`
	 * @throws std::bad_alloc 障壁又は祖先列のメモリーを確保出来ない場合
	 * @throws std::length_error 祖先列又は障壁の要素数上限を超える場合
	 * @throws std::out_of_range 対象又は継承先がノード表に無い場合
	 */
	bool SyntaxNormalizer::HasProtectedRegionIn(const SyntaxModel &Syntax, const NodeId Id) const {
		// 自身を含む障壁と部分木のエラーの返戻
		return GetNormalizationBarrierOf(Syntax, Id).IsProtected || Syntax.GetNode(Id).Facts.Has(ConstraintKind::ContainsError);
	}

	/**
	 * 投影済のマクロ束縛を部分木で共有する判定関数
	 * マクロを含む候補を書き換えず，含まない候補の書換は新しい束縛を作らない
	 * 同じ規則内で訪問するノード数 V とノード表の長さ N に対し O(N + V)，マクロ束縛の事実が無ければ O(1)
	 * @param Syntax 構文モデル
	 * @param Id 判定する部分木
	 * @return 展開に依って構造・型・値が変わり得る場合は `true`
	 * @throws std::bad_alloc 記録又は作業列を確保出来ない場合
	 * @throws std::length_error 記録又は作業列の要素数上限を超える場合
	 * @throws std::out_of_range ノードの番号が表に無い場合
	 */
	bool SyntaxNormalizer::HasMacroBindingIn(const SyntaxModel &Syntax, const NodeId Id) const {
		// 空の部分木又はマクロ束縛の無いモデルの判定の返戻
		if(Id == NoNode || !HasMacroFacts) return false;
		if(MacroBindings.size() < Syntax.GetNodeCount()) MacroBindings.resize(Syntax.GetNodeCount(), 0);
		// 同じ部分木の判定済のマクロ束縛の返戻
		if(MacroBindings.at(Id)) return MacroBindings[Id] == 2;
		std::vector<std::pair<NodeId, bool>> &Pending = MacroBindingWork;
		Pending.clear();
		Pending.emplace_back(Id, false);
		while(!Pending.empty()) {
			const auto [Node, IsExit] = Pending.back();
			Pending.pop_back();
			if(MacroBindings.at(Node)) continue;
			if(Syntax.GetNode(Node).Facts.Has(ConstraintKind::MacroBinding)) {
				MacroBindingNodes.push_back(Node);
				MacroBindings[Node] = 2;
				continue;
			}
			if(IsExit) {
				const bool HasBinding = Core::SyntaxModel::HasChildMatching(
					Syntax,
					Node,
					[&](const NodeId Child) -> bool {
						// 確定した子のマクロ束縛の返戻
						return MacroBindings.at(Child) == 2;
					}
				);
				MacroBindingNodes.push_back(Node);
				MacroBindings[Node] = HasBinding ? 2 : 1;
			} else {
				Pending.emplace_back(Node, true);
				for(const NodeId Child : Syntax.GetChildrenOf(Node)) Pending.emplace_back(Child, false);
			}
		}
		// 部分木の共有した判定の返戻
		return MacroBindings.at(Id) == 2;
	}

	/**
	 * 整数のリテラルの型の選択関数（整形仕様 6.2）
	 * 接尾辞に対応する候補の内で最初に値を表せる型を選ぶ
	 * 文法の型の候補数 T に対し O(T)
	 * @param Rules 文法の型と値域の事実
	 * @param Value 整数の値
	 * @param Suffix 正規化した接尾辞（無ければ空）
	 * @param IsNegated 単項の負の演算子の直後の特例の上限で読むか
	 * @return 型番号（型の事実が無ければ０）
	 */
	uint8_t SyntaxNormalizer::SelectIntegerType(
		const SyntaxRules &Rules,
		const uint64_t Value,
		const std::string_view Suffix,
		const bool IsNegated
	) {
		for(const IntegerTypeCandidate &Candidate : Rules.IntegerLiteralTypes) {
			// 接尾辞の同じ候補で値を表せる最初の型の返戻
			if(Candidate.Suffix == Suffix && Value <= (IsNegated ? Candidate.NegatedMaximum : Candidate.Maximum)) return Candidate.Type;
		}
		// 型の事実が無い事の返戻
		return 0;
	}

	/**
	 * 括弧の中の数値のリテラルが，単項の負の演算子の直後へ移すと型・値を変え得るかの判定関数（整形仕様 6.2，6.4）
	 * 負のリテラルの無い文法では，負の演算子の直後の特例の基数の綴りだけを読み，括弧の中（通常の読み）と直後（特例の読み）で選ぶ型を比べる
	 * テキストの長さ L と文法の型の候補数 T に対し O(L + T)
	 * @param Rules 文法の型と値域の事実
	 * @param Text 数値のリテラルの綴り
	 * @return 型・値を変え得る又は値を読めない場合 `true`
	 */
	bool SyntaxNormalizer::ChangesTypeAfterNegation(const SyntaxRules &Rules, const std::string_view Text) {
		// 負の記号の直後の数値が負のリテラルに為る文法の返戻
		if(Rules.HasNegativeNumLiteral) return true;
		// 特例の無い文法と特例の基数でない綴りの返戻
		if(Rules.NegatedIntegerBase != 10 || Rules.IntegerLiteralTypes.empty()) return false;
		uint64_t Value = 0;
		size_t Pos = 0;
		for(; Pos < Text.size(); ++Pos) {
			const unsigned char Char = Text[Pos];
			if(Rules.DigitSeparator && Char == Rules.DigitSeparator) continue;
			if(!std::isdigit(Char)) break;
			// 何の型の上限も超える数の返戻
			if(Value > (std::numeric_limits<uint64_t>::max() - (Char - '0')) / 10) return true;
			Value = 10 * Value + Char - '0';
		}
		// 桁で始まらない綴りと，小数点等の字の続く綴り（接頭辞・指数の字は型の無い接尾辞に為り型を選ばない）の返戻
		if(!Pos || Pos < Text.size() && !std::isalpha(static_cast<unsigned char>(Text[Pos]))) return false;
		// 符号の無さを表す字を先にして大文字へ揃えた接尾辞
		std::string Suffix;
		for(const char Char : Text.substr(Pos)) Suffix.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(Char))));
		if(const size_t Unsigned = Suffix.find('U'); Unsigned != std::string::npos && Unsigned) {
			Suffix.erase(Unsigned, 1);
			Suffix.insert(Suffix.begin(), 'U');
		}
		// 通常の読みと特例の読みで型が異なる事の返戻
		return SelectIntegerType(Rules, Value, Suffix, false) != SelectIntegerType(Rules, Value, Suffix, true);
	}

	/**
	 * 数値リテラルの綴りを保つ接尾辞の開始位置の取得関数
	 * テキストの長さ L に対し O(L)
	 * @param Rules 文法の構文・意味の固定の定義
	 * @param Text 数値リテラルのテキスト（符号を含まない）
	 * @return 接尾辞（Rust の `u8` / `f64` 等と，マクロが読む任意の名前）の開始位置（接尾辞の綴りを保たない言語ではテキストの長さ）
	 */
	size_t SyntaxNormalizer::GetNumericSuffixStart(const SyntaxRules &Rules, const std::string_view Text) {
		// 桁と指数の後の位置の返戻
		return Rules.NumericTypeSuffixes.empty() ? Text.size() : ReadNumericTail(Text, ReadNumericHead(Text));
	}

	/**
	 * 数値リテラルの正規化関数
	 * 揺れの有る接頭辞・接尾辞・指数記号・１６進桁の英字を大文字へ揃え，求める言語では小数点の前後の `0` を補う
	 * テキストの長さ L と登録した型接尾辞の総長 S に対し O(L + S)
	 * @param Rules 文法の構文・意味の固定の定義
	 * @param Text 数値リテラルのテキスト
	 * @param ShouldPad 小数点の前後の `0` を補うか
	 * @return 正規化したテキスト
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	std::string SyntaxNormalizer::NormalizeNumericLiteral(
		const SyntaxRules &Rules,
		const std::string_view Text,
		const bool ShouldPad
	) {
		// 数値の頭の符号の長さ
		const size_t Sign = !Text.empty() && (Text[0] == '+' || Text[0] == '-') ? 1 : 0;
		const bool IsZeroLed = Text.size() > Sign + 1 && Text[Sign] == '0';
		const bool IsHex = IsZeroLed && (Text[Sign + 1] == 'x' || Text[Sign + 1] == 'X');
		// １６進の仮数部は接頭辞の後から２進指数の前迄
		const size_t MantissaStart = Sign + (IsHex ? 2 : 0);
		const size_t MantissaEnd = ShouldPad && IsHex ? Text.find_first_of("pP", MantissaStart) : Text.size();
		const bool CanPad = ShouldPad && !(IsZeroLed && (Text[Sign + 1] == 'b' || Text[Sign + 1] == 'B')) &&
		(!IsHex || MantissaEnd != std::string_view::npos);
		const bool ShouldKeepBasePrefix = IsZeroLed && Rules.BasePrefixLetters.find(Text[Sign + 1]) != std::string_view::npos;
		const size_t SuffixStart = Sign + GetNumericSuffixStart(Rules, Text.substr(Sign));
		std::string Fixed;
		Fixed.reserve(Text.size() + 1);
		for(size_t Idx = 0; Idx < Text.size(); ++Idx) {
			const unsigned char Char = Text[Idx];
			// 空の整数部の `0` の補完（１６進の桁を１０進の桁と区別する）
			if(
				CanPad && Idx == MantissaStart && Char == '.' &&
				(!IsHex || Idx + 1 < MantissaEnd && std::isxdigit(static_cast<unsigned char>(Text[Idx + 1])))
			) Fixed.push_back('0');
			// 小文字だけが有効な接頭辞・接尾辞を除く英字の大文字化
			Fixed.push_back(
				Idx >= SuffixStart || ShouldKeepBasePrefix && Idx == Sign + 1 ||
				Idx + 1 == Text.size() && Rules.ImaginaryLiteralSuffixes.find(Char) != std::string_view::npos &&
				Rules.ImaginaryLiteralSuffixes.find(static_cast<char>(std::toupper(Char))) == std::string_view::npos ?
				Char :
				static_cast<char>(std::toupper(Char))
			);
			// 小数点の後の `0` の補完
			if(
				CanPad && Char == '.' && (
					IsHex ?
					Idx > MantissaStart && Idx + 1 == MantissaEnd && std::isxdigit(static_cast<unsigned char>(Text[Idx - 1])) :
					Idx + 1 == Text.size() || !std::isdigit(static_cast<unsigned char>(Text[Idx + 1]))
				)
			) Fixed.push_back('0');
		}
		// 正規化したテキストの返戻
		return Fixed;
	}

	/**
	 * Python の三重単引用符の本文を三重二重引用符の本文へ再表現する関数
	 * ３個以上連続する二重引用符と，本文末尾の二重引用符をエスケープする
	 * エスケープを解かない生文字列では，閉じのエスケープが必要な本文を変換しない
	 * 本文の長さ N と接頭辞の長さ P に対し O(N + P)
	 * @param Rules 文法の構文・意味の固定の定義
	 * @param Body 引用符の内側の原文
	 * @param Prefix 引用符の前の接頭辞
	 * @return 三重二重引用符の内側の本文（再表現出来ない場合は `std::nullopt`）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	std::optional<std::string> SyntaxNormalizer::TripleDoubleQuotedBody(
		const SyntaxRules &Rules,
		const std::string_view Body,
		const std::string_view Prefix
	) {
		// エスケープを解かない接頭辞の有無
		bool IsVerbatim = false;
		for(const unsigned char Char : Prefix) {
			const unsigned char Lower = static_cast<char>(Char | 0X20); // ASCII の大文字を小文字へ対応付けるビット
			// エスケープの規則を確かめれない接頭辞の返戻
			if(Rules.QuotePrefixes.find(Lower) == std::string_view::npos) return std::nullopt;
			IsVerbatim = IsVerbatim || Rules.RawQuotePrefixes.find(Lower) != std::string_view::npos;
		}
		std::string Output;
		Output.reserve(Body.size() + 8); // 区切とエスケープの為の初期の余裕
		for(size_t Pos = 0; Pos < Body.size();) {
			// エスケープとエスケープした字の組のコピー
			if(Body[Pos] == '\\') {
				Output.append(Body.substr(Pos, 2));
				Pos += 2;
				continue;
			}
			if(Body[Pos] != '"') {
				Output += Body[Pos++];
				continue;
			}
			const size_t Run = std::min(Body.find_first_not_of('"', Pos), Body.size()) - Pos;
			// 閉じに読まれない連なりのコピー
			if(Run < 3 && Pos + Run < Body.size()) Output.append(Run, '"');
			// エスケープを解かない本文で閉じに読まれる連なりは再表現出来ない事の返戻
			else if(IsVerbatim) return std::nullopt;
			else for(size_t Count = 0; Count < Run; ++Count) Output += "\\\"";
			Pos += Run;
		}
		// 再表現した本文の返戻
		return Output;
	}

	/**
	 * 単引用符の文字列の本文を二重引用符の本文へ再表現する関数
	 * 単引用符のエスケープを解いた値を，二重引用符のエスケープ・補間の規則で表し直す（同じ値を表せない形は変換しない）
	 * 本文の長さ L と接頭辞の長さ P に対し O(L + P)
	 * @param Rules 文法の構文・意味の固定の定義
	 * @param Body 引用符の内側の原文
	 * @param Prefix 引用符の前の接頭辞（Python の `r` / `f` 等，PHP の `b`）
	 * @param IsJsxAttribute エスケープを持たない JSX の属性値か
	 * @return 二重引用符の内側の本文（再表現出来ない場合は `std::nullopt`）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	std::optional<std::string> SyntaxNormalizer::DoubleQuotedBody(
		const SyntaxRules &Rules,
		const std::string_view Body,
		const std::string_view Prefix,
		const bool IsJsxAttribute
	) {
		// Python の接頭辞の区分（生文字列と `f` 文字列はエスケープを解かない）
		bool IsRaw = false, IsFormat = false;
		for(const unsigned char Char : Prefix) {
			const unsigned char Lower = static_cast<char>(Char | 0X20); // ASCII の大文字を小文字へ対応付けるビット
			// 再表現出来ない接頭辞の拒否の返戻
			if(Rules.QuotePrefixes.find(Lower) == std::string_view::npos) return std::nullopt;
			// エスケープを解かない接頭辞の判定（Ruby の `%q` 等は再表現の対象外）
			IsRaw = IsRaw || Rules.RawQuotePrefixes.find(Lower) != std::string_view::npos;
			IsFormat = IsFormat || Rules.FormatQuotePrefixes.find(Lower) != std::string_view::npos;
		}
		// エスケープを解かない本文（JSX の属性値・生文字列・`f` 文字列）
		if(IsJsxAttribute || IsRaw || IsFormat) {
			// 二重引用符を含む本文，又は `f` 文字列でバックスラッシュを含む本文は再表現出来ない事の返戻
			if(Body.find('"') != std::string_view::npos || IsFormat && Body.find('\\') != std::string_view::npos) return std::nullopt;
			// 其の儘使える本文の返戻
			return std::string(Body);
		}
		// Ruby / PHP の単引用符内で，引用符・バックスラッシュ以外のエスケープを解かない規則の取得
		const bool IsLiteralBackslash = Rules.IsSingleQuoteBackslashLiteral;
		std::string Output;
		Output.reserve(Body.size() + 8); // 区切とエスケープの為の初期の余裕
		std::vector<size_t> Unclosed; // 閉じの無い波括弧と引用符の位置（昇順）
		size_t UnclosedIdx = 0;
		for(size_t Pos = 0; Pos < Body.size(); ++Pos) {
			// 引用符の種類に依らない補間は，中の文字列も含めて閉じ迄をコピーする
			if(!Rules.QuotedInterpolationOpen.empty() && Body.substr(Pos).starts_with(Rules.QuotedInterpolationOpen)) {
				size_t End = Pos + Rules.QuotedInterpolationOpen.size();
				// 本文の終わり迄の１回の走査で，後に続く全ての補間の閉じの有無が決まる
				while(UnclosedIdx < Unclosed.size() && Unclosed[UnclosedIdx] < End - 1) ++UnclosedIdx;
				if(UnclosedIdx == Unclosed.size() || Unclosed[UnclosedIdx] != End - 1) {
					std::vector<size_t> Open{End - 1}; // 閉じて居ない波括弧と引用符の位置
					for(; End < Body.size() && !Open.empty(); ++End) {
						const char Char = Body[End], Opener = Body[Open.back()];
						if(Char == '\\') ++End;
						else if(Opener != '{') {
							if(Char == Opener) Open.pop_back();
							else if(Body.substr(End).starts_with(Rules.QuotedInterpolationOpen)) {
								End += Rules.QuotedInterpolationOpen.size() - 1;
								Open.push_back(End);
							}
						} else if(Char == '}') Open.pop_back();
						else if(Char == '{' || Char == '"' || Char == '\'') Open.push_back(End);
					}
					if(Open.empty()) {
						Output.append(Body.substr(Pos, End - Pos));
						Pos = End - 1;
						continue;
					}
					Unclosed = std::move(Open);
					UnclosedIdx = 0;
				}
			}
			// 単引用符のエスケープと二重引用符側のエスケープへの再表現
			if(const unsigned char Char = Body[Pos]; Char == '\\') {
				// 閉じの無いエスケープは再表現出来ない事の返戻（字の儘の `\` は，途中に後送の本文が挟まる文字列の字の末尾にも在る）
				if(Pos + 1 == Body.size() && !IsLiteralBackslash) return std::nullopt;
				if(const unsigned char Next = ++Pos < Body.size() ? Body[Pos] : '\0'; Next == '\'') Output += '\'';
				else if(IsLiteralBackslash) {
					// エスケープの `\\` と字の儘の `\` は，二重引用符では何れも `\\` と書く
					Output += "\\\\";
					if(Next != '\\') --Pos;
				} else {
					// 引用符に依らず同じ意味のエスケープの保持
					Output += '\\';
					Output += Next;
				}
			} else if(Char == '"') Output += "\\\"";
			else if(Rules.DoesInterpolateDollar && Char == '$') Output += "\\$";
			// 補間を始めない様にエスケープした `#`
			else if(Char == '#' && Pos + 1 < Body.size() && Rules.HashInterpolationHeads.find(Body[Pos + 1]) != std::string_view::npos) {
				Output += "\\#";
			} else Output += Char;
		}
		// 再表現した本文の返戻
		return Output;
	}

	/**
	 * 文法に共通の生成形式の取得関数
	 * 文法の生成形式の数 F に対し O(F)
	 * @param Syntax 構文モデル
	 * @param Operation 生成する操作
	 * @return 対応する形式（無ければ無）
	 */
	const CanonicalForm *SyntaxNormalizer::GetGeneratedFormOf(const SyntaxModel &Syntax, const FormOperation Operation) {
		// 文法に共通の生成形式の取得
		const std::vector<CanonicalForm> &Forms = Syntax.GetRules().GeneratedForms;
		const std::vector<CanonicalForm>::const_iterator Found = std::ranges::find_if(
			Forms,
			[Operation](const CanonicalForm &Form) -> bool {
				// 操作の一致の返戻
				return Form.Operation == Operation;
			}
		);
		// 対応する形式か，無い事の返戻
		return Found == Forms.end() ? nullptr : &*Found;
	}

	/**
	 * 生成形式の部品からノードを組み立てる関数
	 * 移す既存のノードの在る部品は，其のノードの識別子・テキスト・子を保つ
	 * 生成形式の部品数 P，移す既存のノードの数 K と生成するテキストの総長 B に対し O(P(P + K) + B)
	 * @param Syntax 構文モデル
	 * @param Form 文法の生成形式
	 * @param Role 組み立てる部品の役割
	 * @param Kept 部品の役割と，其の部品として移す既存のノードの対
	 * @param HasTrueName 真偽値の名前を使えるか
	 * @return 部品と其の子を組み立てたノード
	 * @throws FormatLimitExceeded 生成形式が役割の部品を持たない場合（文法の定義の不具合）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	GeneratedNode SyntaxNormalizer::GeneratedPart(
		const SyntaxModel &Syntax,
		const CanonicalForm &Form,
		const FormPartRole Role,
		const std::span<const std::pair<FormPartRole, NodeId>> Kept,
		const bool HasTrueName
	) {
		// 生成形式の部品からのノードの組立
		const FormPart *const Part = Form.GetPartOf(Role);
		if(!Part) throw FormatLimitExceeded("a generated form has no part for the role", FailureReason::FormatterDefect);
		GeneratedNode Result;
		Result.IsNamed = Part->IsNamed;
		Result.Def = *Part;
		if(Part->IsNamed) Result.Lexeme = Part->FixedLexeme;
		else Result.Kind = Part->FixedLexeme;
		if(Part->Field != ChildRole::None) Result.Fields = Syntax.GetFieldBit(Part->Field);
		for(const std::pair<FormPartRole, NodeId> &Existing : Kept) if(Existing.first == Role) Result.Existing = Existing.second;
		// 子を保つ既存のノードの返戻
		if(Result.Existing != NoNode) return Result;
		for(const FormPart &Child : Form.Parts) {
			if(
				Child.Role == Role || Child.Parent != Role || Form.Operation == FormOperation::UnconditionalLoop &&
				(Child.Role == FormPartRole::IntVal && HasTrueName || Child.Role == FormPartRole::TrueVal && !HasTrueName)
			) continue;
			Result.Children.Add(GeneratedPart(Syntax, Form, Child.Role, Kept, HasTrueName));
		}
		// 部品から構築したノードの返戻
		return Result;
	}

	/**
	 * 候補より前の同じ範囲の束縛の判定関数
	 * 此の名前の導入・終了の総数 L と名前の長さ B に対し期待値 O(B + log(L + 1))
	 * @param Idx 現在の規則の評価で収集したインデックス
	 * @param Target 見出のノード
	 * @param Name 本体が書き条件が読む名前
	 * @return 同じ有効範囲で既に束縛済なら `true`
	 * @throws std::out_of_range 束縛の履歴の番号が履歴表に無い場合
	 */
	bool SyntaxNormalizer::IsBoundBefore(const StmtBindingIdx &Idx, const NodeId Target, const std::string &Name) {
		// 候補より前の同じ範囲の束縛の判定
		const std::unordered_map<NodeId, BindingPoint>::const_iterator Point = Idx.Points.find(Target);
		// 見出が無い場合の返戻
		if(Point == Idx.Points.end()) return false;
		const std::unordered_map<std::string, std::vector<BindingEvent>>::const_iterator Found = Idx.Names.find(Name);
		// 此の名前が１度も導入されて居ない場合の返戻
		if(Found == Idx.Names.end()) return false;
		const std::vector<BindingEvent> &Events = Found->second;
		// 候補に入る直前迄の変化の数
		const size_t Begin = static_cast<size_t>(
			std::ranges::upper_bound(Events, Point->second.Event, std::ranges::less(), &BindingEvent::Event) - Events.begin()
		);
		// 此の候補より前の可視束縛が無い場合の返戻
		if(!Begin || Events[Begin - 1].Version == std::numeric_limits<size_t>::max()) return false;
		// 同じ関数の範囲内に在る前置束縛の返戻
		return Idx.Versions.at(Events[Begin - 1].Version).Depth >= Point->second.ScopeStart;
	}

	/**
	 * 生成形式の部品からノードを作る関数
	 * 固定の文法の部品又は規則の表に対し O(1)
	 * @param Form 文法が与えた生成形式
	 * @param Part 生成する部品
	 * @return 種別と固定トークンを与えたノード
	 * @throws FormatLimitExceeded 部品が無い場合
	 * @throws std::bad_alloc 固定トークンのコピーのメモリーを確保出来ない場合
	 * @throws std::length_error 固定トークンが文字列の長さの上限を超える場合
	 */
	GeneratedNode SyntaxNormalizer::FormNode(const CanonicalForm &Form, const FormPartRole Part) {
		// 生成形式の部品からのノードの生成
		GeneratedNode Result;
		const FormPart *const Selected = Form.GetPartOf(Part);
		if(!Selected) throw FormatLimitExceeded("a generated node has no grammar form part", FailureReason::FormatterDefect);
		Result.Def = *Selected;
		Result.Lexeme = Selected->FixedLexeme;
		// 部品のノードの返戻
		return Result;
	}

	/**
	 * 対象自身と境界を含むエラー障壁の判定関数
	 * 祖先深度 D に対し O(D + 1)，通常側で変更の無い祖先を共有する照会は期待値 O(1)
	 * @param Syntax 現在の収集が読む構文
	 * @param Id 対象
	 * @return 対象がエラー領域の境界，又は対象・祖先がエラー領域なら `true`
	 * @throws std::bad_alloc 障壁又は祖先列のメモリーを確保出来ない場合
	 * @throws std::length_error 祖先列又は障壁の要素数上限を超える場合
	 * @throws std::out_of_range 対象又は継承先がノード表に無い場合
	 */
	bool SyntaxNormalizer::HasErrorNormalizationAncestor(const SyntaxModel &Syntax, const NodeId Id) const {
		// 対象を含む障壁の返戻
		return Id != NoNode && (Syntax.GetNode(Id).Facts.IsErrorBoundaryToken || GetNormalizationBarrierOf(Syntax, Id).HasError);
	}

	/**
	 * 単一文本体の後置形式の収集関数
	 * 収集済の読取・書込名と束縛を使い，対象ノードの条件を単一文の後ろへ移せるかを判定する
	 * 形式・子・祖先の総探索量 Q，名前と生成テキストの総処理量 B，束縛照会の総費用 I に対し期待値 O(Q + B + I)
	 * @param Syntax 構文モデル
	 * @param Id 現在の規則が評価する１ノード又は１所有者
	 * @param Bindings 確定した後置形式を反映した前置束縛インデックス
	 * @param PostfixStmts 同じ走査で後置形式へ書き換えると決めた文（其の束縛は外側のインデックスへ出さない）
	 * @param Summaries 直接の子毎に確定した読取・書込名と構文の制約
	 * @param Plan 構造を書き換える計画
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectStmtNode(
		const SyntaxModel &Syntax,
		const NodeId Id,
		const StmtBindingIdx &Bindings,
		const std::unordered_map<NodeId, NodeId> &PostfixStmts,
		const std::span<const std::pair<NodeId, StmtFacts>> Summaries,
		RewritePlan &Plan
	) const {
		// 直接の子の要約の取得（子の要約が無ければ範囲外）
		const auto SummaryOf = [Summaries](const NodeId Child) -> const StmtFacts & {
			const std::span<const std::pair<NodeId, StmtFacts>>::iterator Found = std::find_if(
				Summaries.begin(),
				Summaries.end(),
				[Child](const std::pair<NodeId, StmtFacts> &Entry) -> bool {
					// 照会する子の要約かの返戻
					return Entry.first == Child;
				}
			);
			if(Found == Summaries.end()) throw std::out_of_range("statement summary is missing");
			// 子の要約の返戻
			return Found->second;
		};
		// 候補の判定（束縛の有効範囲の始まりの順を受け取る）
		for(const CanonicalForm &Form : Syntax.GetNode(Id).Facts.GetExtra().Forms.GetView()) {
			// 後置へ移せる単一の文の本体の判定
			if(Form.Operation != FormOperation::PostfixCond) continue;
			const NodeId Parent = Syntax.GetParentOf(Id), Cond = Syntax.GetFieldChild(Id, ChildRole::Cond);
			NodeId Body = Syntax.GetFieldChild(Id, ChildRole::Body);
			if(Body == NoNode) Body = Syntax.GetFieldChild(Id, ChildRole::Consequence);
			// 単一値のグループの外側で，値を取る語の実引数又は文である事を確認する
			NodeId OuterParen = Parent;
			while(
				Syntax.Is(OuterParen, Role::GroupingParen) && Syntax.GetChildCount(OuterParen) == 3 && // 開括弧・内容・閉括弧の３子
				Syntax.GetNamedChildCount(OuterParen) == 1 && Syntax.Is(Syntax.GetParentOf(OuterParen), Role::GroupingParen)
			) OuterParen = Syntax.GetParentOf(OuterParen);
			if(
				Syntax.GetFieldChild(Id, ChildRole::Alternative) != NoNode || !(
					Syntax.Is(Parent, Role::StmtSeq) || Syntax.GetParentOf(Parent) == NoNode || Syntax.Is(Parent, Role::ExplicitKeywordBody) ||
					Syntax.Is(OuterParen, Role::GroupingParen) && Syntax.GetChildCount(OuterParen) == 3 && // 開括弧・内容・閉括弧の３子
					Syntax.GetNamedChildCount(OuterParen) == 1 &&
					(GetControlValParenOwner(Syntax, OuterParen, Id) != NoNode || GetBareSlot(Syntax, OuterParen) & BareForm::Stmt)
				)
			) continue;
			NodeId Stmt = NoNode;
			uint32_t StmtCount = 0;
			Core::SyntaxModel::ForEachStmtOf(
				Syntax,
				Body,
				[&](const NodeId Child) -> bool {
					// 本体の文の計数
					Stmt = Child;
					return ++StmtCount < 2;
				}
			);
			// 条件の読取と構文の制約の検査
			// 地の文は本体の文として条件の前へ移すと出力の順が変わる為，修飾子形にしない（整形仕様 5.6）
			if(
				StmtCount != 1 || Syntax.Is(Stmt, Role::InlineText) || !(
					(!Syntax.Is(Stmt, Role::KeywordBlock) || PostfixStmts.contains(Stmt)) && !Syntax.HasLastTokenRole(Stmt, Role::OpenRangeToken) &&
					!Syntax.HasLastTokenRole(Cond, Role::OpenRangeToken) && !Syntax.HasLastTokenRole(Stmt, Role::ColonToken)
				)
			) continue;
			const StmtFacts &CondFacts = SummaryOf(Cond), &BodyFacts = SummaryOf(Body);
			if(!CondFacts.IsCondSafe || !BodyFacts.IsBindingSafe) continue;
			// 本体で書き換える条件の名前が先に束縛されて居るかの検査
			if(CondFacts.Reads && BodyFacts.Writes) if(
				const StmtNames &Reads = *CondFacts.Reads, &Writes = *BodyFacts.Writes; std::ranges::any_of(
					Reads.size() < Writes.size() ? Reads : Writes,
					// 条件を移せない名前を探す述語
					[&](const std::string &Name) -> bool {
						// 条件を移せない書換が在る事の返戻
						return Reads.contains(Name) && Writes.contains(Name) && !IsBoundBefore(Bindings, Id, Name);
					}
				)
			) continue;
			// 遅延した本体（本体の中の物と，本体の文の区切の後で構文の直下に読まれた物）の移動と後置形式への組直
			for(const NodeId Holder : {Body, Id}) for(const NodeId Child : Syntax.GetChildrenOf(Holder)) {
				if(!Syntax.Is(Child, Role::DeferredLiteralBody)) continue;
				RewriteStep Move{RewriteKind::Move, Child};
				Move.EditExtra().DstFields = 0;
				Plan.Steps.push_back(std::move(Move));
			}
			// 本体ラッパーの前後・内部のアンカーの単一文への移譲
			Plan.Steps.push_back(RewriteStep{RewriteKind::Unwrap, Body});
			// 本体より前で除くトークンのアンカーは単一文の前へ移譲
			// 除く閉じの先行・末尾アンカーは後置条件の後へ移譲
			// 除く閉じの内部アンカーは条件の末尾トークンへ移譲
			const NodeId Keyword = Syntax.GetChild(Id, 0);
			const AnchorTarget Before{Syntax.GetFirstEdge(Stmt).Leaf, false}, After{Id, true};
			const AnchorTarget Inner{Syntax.GetLastEdge(Cond).Leaf, true};
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
				if(Child == Keyword || Child == Cond || Child == Body || Syntax.Is(Child, Role::DeferredLiteralBody)) continue;
				const bool IsBeforeBody = Syntax.GetNode(Child).Idx < Syntax.GetNode(Body).Idx;
				Plan.Steps.push_back(
					RewriteStep{
						RewriteKind::Remove,
						Child,
						{},
						{Child, IsBeforeBody ? Before : After, IsBeforeBody ? Before : After, IsBeforeBody ? Before : Inner}
					}
				);
			}
			GeneratedNode Result = FormNode(Form, FormPartRole::Result);
			Result.Fields = Syntax.GetNode(Id).Fields;
			Result.Children = {
				{{}, false, {}, uint64_t{1} << static_cast<uint8_t>(ChildRole::Body), Stmt},
				{{}, false, {}, 0, Keyword},
				{{}, false, {}, uint64_t{1} << static_cast<uint8_t>(ChildRole::Cond), Cond}
			};
			RewriteStep Step{RewriteKind::Reshape, Id};
			Step.EditInserted() = std::move(Result);
			Plan.Steps.push_back(std::move(Step));
		}
		// 終了
		return;
	}

	/**
	 * 引数の無い返戻文の生成関数
	 * 固定の文法の部品又は規則の表に対し O(1)
	 * @param Syntax 構文モデル
	 * @return 言語の文法の返戻文のノード
	 * @throws FormatLimitExceeded 返戻文の生成形式又は必要な部品が無い場合（文法の定義の不具合）
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 */
	GeneratedNode SyntaxNormalizer::ArglessReturn(const SyntaxModel &Syntax) {
		// 引数の無い返戻文の生成
		const CanonicalForm *const Form = GetGeneratedFormOf(Syntax, FormOperation::ArglessReturn);
		if(!Form) throw FormatLimitExceeded("missing generated argless return form", FailureReason::FormatterDefect);
		// 返戻文の返戻
		return GeneratedPart(Syntax, *Form, FormPartRole::Result, {}, true);
	}

	/**
	 * 値を使わない位置の後置の増減の前置化の収集関数（整形仕様 6.2）
	 * 値が使われない文又は `for` の更新の位置で，後置の増減の演算子を前へ移す
	 * 多重定義が可能な演算子は，組込の算術型又はポインター型と確認した名前だけを対象とする
	 * 対象の始まりを確定出来ない式は，前に在るマクロの展開又は先頭の待機の演算子と結び付き得る為，対象にしない
	 * 子・ラッパーの探索費用 Q と被演算子のテキスト長 B に対し O(Q + B)（カンマで並べた式から囲む文迄は，同じ式の増減の全てで各構文を１度だけ辿る）
	 * @param Syntax 構文モデル
	 * @param Id ノード
	 * @param Find 名前のノードを其の位置で可視な束縛へ解決する関数
	 * @param ScopeStart 可視な宣言の開始の深さ
	 * @param OpenStarts カンマで並べた式と括弧毎の，囲む文の始まりを確定出来ないかの記録（同じ木の増減で共有する）
	 * @param Plan 書換の計画の格納先
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectIncrementStep(
		const SyntaxModel &Syntax,
		const NodeId Id,
		const std::function<std::optional<ScalarBinding>(NodeId)> &Find,
		const size_t ScopeStart,
		std::unordered_map<NodeId, bool> &OpenStarts,
		RewritePlan &Plan
	) const {
		// 値を使わない位置の後置の増減の前置化の収集
		const uint32_t Count = Syntax.GetChildCount(Id);
		const NodeId Operator = Syntax.GetChild(Id, Count - 1);
		// 増減の後置の演算子で終わらない場合の終了
		if(
			Count < 2 || Syntax.IsNamed(Operator) || !Syntax.IsTokenRole(Operator, Role::ChangeByOneToken) || HasMacroBindingIn(Syntax, Id)
		) return;
		// 対象の先頭の，関数と確定しない呼出先の探索
		NodeId Lead = Syntax.GetChild(Id, 0);
		while(Lead != NoNode && !Syntax.GetNode(Lead).Facts.Has(ConstraintKind::UncertainMacroArguments)) {
			Lead = Syntax.GetChild(Lead, 0);
		}
		// エラーを含むか，関数と確定しない呼出先又は待機の演算子とも読める語で始まる為，対象の始まりを確定出来ない場合の終了（整形仕様 2.1，6.2）
		if(Syntax.GetNode(Id).Facts.Has(ConstraintKind::ContainsError) || Lead != NoNode || Syntax.HasAwaitLead(Id)) return;
		if(Syntax.Is(Id, Role::OverloadableIncrement)) {
			NodeId Operand = Syntax.GetNamedChild(Id, 0);
			while(Syntax.Is(Operand, Role::GroupingParen) && Syntax.GetNamedChildCount(Operand) == 1) {
				Operand = Syntax.GetNamedChild(Operand, 0);
			}
			// 型を確認出来ない被演算子の場合の終了
			if(!Syntax.Is(Operand, Role::Identifier)) return;
			// 多重定義の有り得る型の場合の終了
			if(const std::optional<ScalarBinding> Found = Find(Operand); !Found || Found->Depth < ScopeStart || !Found->IsBuiltin) return;
		}
		// 値を使わない括弧・前置のアノテーションを外側へ辿った式と其の親
		NodeId Expr = Id;
		for(
			NodeId Up = Syntax.GetParentOf(Id);
			Syntax.Is(Up, Role::GroupingParen) && Syntax.GetNamedChildCount(Up) == 1 && Syntax.GetChildCount(Up) == 3 ||
			Syntax.Is(Up, Role::LabeledPrefix) && Syntax.Is(Syntax.GetPrevSibling(Expr), Role::Annotation);
			Up = Syntax.GetParentOf(Up)
		) Expr = Up;
		// 枝・文・切替の規則で値を使う位置の終了
		if(const NodeId Host = Syntax.GetParentOf(Expr); !Syntax.IsValUnusedCtx(Expr, Host)) return;
		// 文の式の全体を持つ構文（カンマで並べた式と，其れを囲む括弧の外側）か，既に照会した構文迄の探索
		std::vector<NodeId> Crossed;
		NodeId Stmt = Syntax.GetParentOf(Expr);
		std::unordered_map<NodeId, bool>::const_iterator Known = OpenStarts.find(Stmt);
		while(Known == OpenStarts.end() && Syntax.IsAny(Stmt, {Role::CommaExpr, Role::GroupingParen})) {
			Crossed.push_back(Stmt);
			Stmt = Syntax.GetParentOf(Stmt);
			Known = OpenStarts.find(Stmt);
		}
		const bool IsOpen = Known == OpenStarts.end() ? Syntax.Is(Stmt, Role::ExprStmt) && Syntax.HasOpenStart(Stmt) : Known->second;
		for(const NodeId Part : Crossed) OpenStarts.emplace(Part, IsOpen);
		// 前の展開が続いて値を使い得る為に，値を使わない文と確定しない場合の終了（整形仕様 6.2）
		if(IsOpen) return;
		// 後置と前置の種別を分ける文法の前置の種別
		if(
			const FormPart *const PrefixDef = Syntax.Is(Id, Role::PostfixUnaryExpr) ?
			&Syntax.GetRules().PrefixUnaryDef :
			Syntax.Is(Id, Role::PostfixExpr) ? &Syntax.GetRules().PrefixDef : nullptr;
			PrefixDef && PrefixDef->Def
		) {
			// 前置の式への組直
			RewriteStep Prefix{RewriteKind::Reshape, Id};
			Prefix.EditInserted() = {{}, true, {{{}, false, {}, {}, Operator}}, 0, NoNode, {}, *PrefixDef};
			for(uint32_t Idx = 0; Idx + 1 < Count; ++Idx) {
				const NodeId Operand = Syntax.GetChild(Id, Idx);
				Prefix.EditInserted().Children.Add({{}, false, {}, Syntax.GetNode(Operand).Fields, Operand});
			}
			Plan.Steps.push_back(std::move(Prefix));
			// 前置の増減式へ組み直した場合の終了
			return;
		}
		RewriteStep Move{RewriteKind::Move, Operator};
		Move.Dst = Id;
		Move.Idx = 0;
		Plan.Steps.push_back(std::move(Move));
		// 終了
		return;
	}

	/**
	 * 役割から選んだ構文順の対象の取得関数
	 * 候補数 C と構文のノード数 V に対し O(C + V)
	 * @param Syntax 構文モデル
	 * @param Roles 対象の役割
	 * @return 構文順の対象
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	std::vector<NodeId> SyntaxNormalizer::GetCandidates(const SyntaxModel &Syntax, const std::initializer_list<Role> Roles) const {
		// 役割から選んだ構文順の対象の取得
		std::vector<NodeId> Found;
		for(const Role Wanted : Roles) {
			const std::span<const NodeId> Indexed = Syntax.GetNodesWith(Wanted);
			Found.insert(Found.end(), Indexed.begin(), Indexed.end());
		}
		// 役割インデックスから選んだ構文順の対象の返戻
		return SortInDocOrder(Syntax, Found);
	}

	/**
	 * 有効範囲の前置束縛インデックスの取得関数
	 * 導入と範囲終了を名前毎に１度記録する
	 * 書換計画を集める時は，子の読取・書込名の集合を大きい側へ統合し，子の要約の参照を解放する
	 * ノード数 V とトークン長 B に対し O(V + B log(V + 1))，ネストした単一文本体は O(V + B)
	 * @param Syntax 現在の構文
	 * @param Scope 最内の関数又は根
	 * @param Plan 同じ走査で後置形式への書換を集める計画（照会だけの場合は無）
	 * @return 各見出の直前の束縛と，名前毎の導入・範囲終了の履歴
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	SyntaxNormalizer::StmtBindingIdx SyntaxNormalizer::BuildStmtBindingIdx(
		const SyntaxModel &Syntax,
		const NodeId Scope,
		RewritePlan *const Plan
	) const {
		// 有効範囲の前置束縛インデックスの取得
		StmtBindingIdx Idx;
		// 走査を終えたノードの要約（子の要約は親を離れる時に親へ統合して除く為，末尾は離れる直前のノードの直接の子の要約）
		std::vector<std::pair<NodeId, StmtFacts>> Summaries;
		// 文が読む又は書く名前の集合の統合
		const auto MergeNames = [&](const std::shared_ptr<StmtNames> &Input, std::shared_ptr<StmtNames> &Target) -> void {
			// 名前を持たない部分木の場合の終了
			if(!Input) return;
			if(!Target) Target = Input;
			else if(Target != Input) {
				std::shared_ptr<StmtNames> Smaller = Input;
				if(Target->size() < Input->size()) {
					Smaller = Target;
					Target = Input;
				}
				for(const std::string &Name : *Smaller) Target->insert(Name);
			}
			// 終了
			return;
		};
		std::unordered_map<NodeId, NodeId> PostfixStmts;
		const size_t FirstStep = Plan ? Plan->Steps.size() : 0;
		// 束縛のインデックスの時点を登録する走査の状態
		struct Frame {
			NodeId Node;
			bool IsExit; // 有効範囲を離れる枠か
			size_t Size; // 範囲を離れる時に復元する可視束縛の積上数
			size_t ScopeStart; // 現在の関数の束縛の開始位置
			size_t FirstSummary = 0; // 離れる枠では子の要約の始まり
		};
		std::vector<size_t> Active;
		std::unordered_map<std::string, size_t> Visible;
		size_t Event = 0;
		// 束縛のインデックスの時点の更新
		const auto Advance = [&] -> void {
			// 束縛の時点の更新
			if(Event == std::numeric_limits<size_t>::max()) {
				throw FormatLimitExceeded("binding events exhausted", FailureReason::FormatterDefect);
			}
			++Event;
			// 終了
			return;
		};
		// 現在可視な名前の束縛と其の時点のインデックスへの登録
		const auto Bind = [&](std::string Name) -> void {
			// 現在の名前の束縛の登録
			Advance();
			const std::unordered_map<std::string, size_t>::const_iterator Prev = Visible.find(Name);
			const size_t Version = Idx.Versions.size();
			Idx.Versions.push_back({Name, Prev == Visible.end() ? std::numeric_limits<size_t>::max() : Prev->second, Active.size()});
			Visible.insert_or_assign(Name, Version);
			Idx.Names[std::move(Name)].push_back({Event, Version});
			Active.push_back(Version);
			// 終了
			return;
		};
		std::vector<Frame> Frames{{Scope, false, 0, 0}};
		while(!Frames.empty()) {
			const Frame Top = Frames.back();
			Frames.pop_back();
			if(Top.IsExit) {
				StmtFacts Summary;
				const std::span<const std::pair<NodeId, StmtFacts>> ChildSummaries =
				std::span<const std::pair<NodeId, StmtFacts>>(Summaries).subspan(Top.FirstSummary);
				if(Plan) {
					Summary.IsCondSafe = !Syntax.Is(Top.Node, Role::AssignmentExpr) && !Syntax.Is(Top.Node, Role::CompoundAssignment) &&
					!Syntax.Is(Top.Node, Role::Regex) && !Syntax.Is(Top.Node, Role::HeredocBeginning);
					if(Syntax.Is(Top.Node, Role::Identifier)) {
						Summary.Reads = std::make_shared<StmtNames>();
						Summary.Reads->insert(Syntax.GetText(Top.Node));
					}
					// 本体が束縛する名前（代入の左辺・多重代入の名前，照合のパターンの名前，正規表現の名前付の捕捉）
					const auto AddBoundNames = [&](const NodeId Binding) -> void {
						// 本体の束縛名の収集
						if(Syntax.Is(Binding, Role::Regex)) {
							// 名前付の捕捉の名前（名前は語の字で始まり非 ASCII の字も含む，先読・後読の `(?<=` / `(?<!` は名前を持たない）
							const std::string Pattern = Syntax.GetText(Binding);
							for(const SyntaxRules::RegexCapture &Capture : Syntax.GetRules().RegexNamedCaptures) for(
								size_t At = Pattern.find(Capture.Open);
								At != std::string::npos;
								At = Pattern.find(Capture.Open, At + Capture.Open.size())
							) {
								const size_t Start = At + Capture.Open.size();
								if(Start == Pattern.size() || !IsWordChar(Pattern[Start])) continue;
								// 名前の閉じの無い捕捉は束縛を判別出来ない為に書き換えない
								if(const size_t End = Pattern.find(Capture.Close, Start); End == std::string::npos) Summary.IsBindingSafe = false;
								else Summary.Writes->insert(Pattern.substr(Start, End - Start));
							}
							// 正規表現の捕捉名を収集した場合の終了
							return;
						}
						// 代入は左辺，照合はパターンの全体の名前（受手・添字の中の名前は束縛しない）
						const NodeId Left = Syntax.GetFieldChild(Binding, ChildRole::Left);
						std::vector<NodeId> Names{Left == NoNode ? Binding : Left};
						while(!Names.empty()) {
							const NodeId Part = Names.back();
							Names.pop_back();
							if(Syntax.Is(Part, Role::Identifier)) Summary.Writes->insert(Syntax.GetText(Part));
							if(Syntax.Is(Part, Role::ElementRef) || Syntax.Is(Part, Role::ReceiverCall)) continue;
							for(const NodeId Next : Syntax.GetChildrenOf(Part)) Names.push_back(Next);
						}
						// 終了
						return;
					};
					if(Syntax.Is(Top.Node, Role::BindingExpr)) {
						Summary.Writes = std::make_shared<StmtNames>();
						AddBoundNames(Top.Node);
					}
				}
				// 本体・条件がエラーを含む構文は，値と評価をエラーを越えて読む為，修飾子形へ並べ替えない（整形仕様 5.4）
				if(
					Plan && Syntax.Is(Top.Node, Role::KeywordBlock) && !HasErrorNormalizationAncestor(Syntax, Top.Node) &&
					!HasProtectedRegionIn(Syntax, Top.Node)
				) {
					const size_t First = Plan->Steps.size();
					CollectStmtNode(Syntax, Top.Node, Idx, PostfixStmts, ChildSummaries, *Plan);
					if(First != Plan->Steps.size()) PostfixStmts.emplace(Top.Node, Top.Node);
				}
				if(Plan) {
					// 子の要約は子の順に積まれる為，子の並びと同じ順に照合する
					size_t Pos = 0;
					for(const NodeId Child : Syntax.GetChildrenOf(Top.Node)) {
						if(Pos == ChildSummaries.size() || ChildSummaries[Pos].first != Child) continue;
						const StmtFacts &Inner = ChildSummaries[Pos++].second;
						Summary.IsCondSafe &= Inner.IsCondSafe;
						Summary.IsBindingSafe &= Inner.IsBindingSafe;
						MergeNames(Inner.Reads, Summary.Reads);
						MergeNames(Inner.Writes, Summary.Writes);
					}
					Summaries.resize(Top.FirstSummary);
					Summaries.emplace_back(Top.Node, std::move(Summary));
				}
				if(Syntax.Is(Top.Node, Role::KeywordBlock) && !PostfixStmts.contains(Top.Node)) while(Active.size() > Top.Size) {
					Advance();
					const BoundVersion &Version = Idx.Versions.at(Active.back());
					Active.pop_back();
					if(Version.Prev == std::numeric_limits<size_t>::max()) Visible.erase(Version.Name);
					else Visible.insert_or_assign(Version.Name, Version.Prev);
					Idx.Names[Version.Name].push_back({Event, Version.Prev});
				} else if(Syntax.Is(Top.Node, Role::AssignmentExpr) || Syntax.Is(Top.Node, Role::CompoundAssignment)) {
					Bind(Syntax.GetText(Syntax.GetFieldChild(Top.Node, ChildRole::Left)));
				} else if(Syntax.Is(Top.Node, Role::MethodParams)) for(const NodeId Param : Syntax.GetChildrenOf(Top.Node)) {
					Bind(Syntax.GetText(Param));
				}
				continue;
			}
			if(Top.Node != Scope && (Syntax.Is(Top.Node, Role::TailValFunction) || Syntax.Is(Top.Node, Role::ExplicitResultFunction))) {
				continue;
			}
			const size_t ScopeStart = Syntax.Is(Syntax.GetParentOf(Top.Node), Role::TailValFunction) ? Top.Size : Top.ScopeStart;
			if(Syntax.Is(Top.Node, Role::KeywordBlock)) Idx.Points.emplace(Top.Node, BindingPoint{Event, ScopeStart});
			Frames.push_back({Top.Node, true, Active.size(), ScopeStart, Summaries.size()});
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Top.Node);
			for(size_t Child = Children.size(); Child--;) Frames.push_back({Children[Child], false, Active.size(), ScopeStart});
		}
		// 後送本文は，除く本体へ途中で入れず，値のラッパーも越えて文の並びへ直接移す
		if(Plan) {
			std::unordered_map<NodeId, uint32_t> Insertions;
			std::vector<NodeId> Path;
			for(size_t Pos = FirstStep; Pos < Plan->Steps.size(); ++Pos) {
				RewriteStep &Step = Plan->Steps[Pos];
				if(Step.Kind != RewriteKind::Move || !Syntax.Is(Step.Target, Role::DeferredLiteralBody)) continue;
				Path.clear();
				// 本文を持つ後置形式の文（本体の中の物は本体の親，構文の直下の物は其の構文）
				NodeId Owner = Syntax.GetParentOf(Step.Target);
				if(!PostfixStmts.contains(Owner)) Owner = Syntax.GetParentOf(Owner);
				while(true) {
					if(
						const std::unordered_map<NodeId, NodeId>::const_iterator Found = PostfixStmts.find(Owner);
						Found != PostfixStmts.end() && Found->second != Owner
					) {
						Owner = Found->second;
						break;
					}
					Path.push_back(Owner);
					const NodeId Parent = Syntax.GetParentOf(Owner), Above = Syntax.GetParentOf(Parent);
					if(PostfixStmts.contains(Above)) Owner = Above;
					else if(
						Parent == NoNode || Syntax.Is(Parent, Role::StmtHost) || Syntax.Is(Parent, Role::StmtSeq) ||
						Syntax.Is(Parent, Role::ExplicitKeywordBody) || Syntax.Is(Parent, Role::KeywordBlock)
					) break;
					else Owner = Parent;
				}
				Step.Dst = Syntax.GetParentOf(Owner);
				Step.Idx = Syntax.GetNode(Owner).Idx + 1;
				for(const NodeId Part : Path) PostfixStmts.insert_or_assign(Part, Owner);
				// 先行する本文の挿入が，同じ並びの後続の文の位置をずらす分も計画へ含める
				Step.Idx += Insertions[Step.Dst]++;
			}
		}
		// 現在の規則の評価の前置束縛インデックスの返戻
		return Idx;
	}

	/**
	 * 数値リテラル１ノードの正規化の収集関数
	 * 規則が選ぶ対象だけを読み，異なるテキストの書換を収集する
	 * 障壁取得の費用 A と数値トークンの長さ B に対し O(A + B)，同じ規則の評価の A はノード当り期待値償却 O(1)
	 * @param Syntax 規則が読む構文モデル
	 * @param Id 役割インデックスから選んだ対象
	 * @param Plan 現在の収集の書換計画
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectNumStep(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 個別適用と同じく，トークン列のモードを持つ自身も含めた保護領域の場合の終了
		if(GetNormalizationBarrierOf(Syntax, Id).IsProtected) return;
		const SyntaxNode &Node = Syntax.GetNode(Id);
		// 自身が逐語領域又はエラー領域の境界のトークンの場合の終了
		if(Node.Facts.Has(ConstraintKind::Verbatim) || Node.Facts.IsErrorBoundaryToken) return;
		if(
			std::string Fixed = NormalizeNumericLiteral(Syntax.GetRules(), Node.Lexeme, Syntax.GetRules().ShouldPadDecPoint);
			Fixed != Node.Lexeme
		) Plan.Steps.push_back({RewriteKind::SetLexeme, Id, std::move(Fixed)});
		// 終了
		return;
	}

	/**
	 * CSS の色と宣言末尾の正規化の収集関数（整形仕様 6.2）
	 * １６進色の桁を大文字へ揃え（セレクターの ID と参照は除く），ブロックの最後の宣言にも `;` を付ける（空のカスタムプロパティーの空白の値を保つ）
	 * 本体で終わるネストしたプロパティーには `;` を付けない
	 * 参照するノードと祖先の総数 N，テキストの総長 L に対し O(N + L)
	 * @param Syntax 構文モデル
	 * @param Id ノード
	 * @param Plan 書換の計画の格納先
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectCssStep(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) {
		// CSS の色と宣言末尾の正規化の収集
		const SyntaxNode &Node = Syntax.GetNode(Id);
		const NodeId Parent = Node.Parent;
		// 空の並びと，幅０の仮引数を補う解析結果の括弧の除去
		if(Syntax.Is(Id, Role::MixinRule)) {
			for(const NodeId Child : Node.Children) {
				if(
					!Syntax.IsAny(Child, {Role::CallArgs, Role::MixinParams}) ||
					!Syntax.IsEdgeCharRole(Syntax.GetFirstEdge(Child), Role::OpeningParenLead)
				) continue;
				const uint32_t NamedChildCount = Syntax.GetNamedChildCount(Child);
				if(
					const bool IsEmpty = !NamedChildCount || NamedChildCount == 1 && Syntax.GetText(Syntax.GetNamedChild(Child, 0)).empty();
					IsEmpty
				) {
					const AnchorTarget Prev{Syntax.GetPrevSibling(Child), true};
					Plan.Steps.push_back(RewriteStep{RewriteKind::Remove, Child, {}, {Child, Prev, Prev, Prev}});
				}
				// 最初の括弧の並びだけを見る事の終了
				return;
			}
			// 空のミックスイン仮引数又は実引数の省略条件を確認した場合の終了
			return;
		}
		if(Syntax.Is(Id, Role::ColorVal) && Node.Children.empty()) {
			// セレクターの中の色の場合の終了
			if(
				const NodeId Host = Syntax.Is(Parent, Role::CallArgs) ? Syntax.GetParentOf(Parent) : Parent;
				Syntax.Is(Host, Role::SelectorHost)
			) return;
			std::string Upper(Node.Lexeme);
			for(char &Char : Upper) if(Char >= 'a' && Char <= 'f') Char = static_cast<char>(Char + 'A' - 'a');
			if(Upper != Node.Lexeme) Plan.Steps.push_back({RewriteKind::SetLexeme, Id, std::move(Upper)});
			// 色のテキストを正規化した場合の終了
			return;
		}
		// 型付の宣言でない場合の終了
		if(!Syntax.Is(Id, Role::TypedDecl)) return;
		const NodeId Last = Node.Children.empty() ? NoNode : Node.Children.back();
		const bool HasTerminator = Last != NoNode && Syntax.IsWord(Last, Word::StmtEnd);
		// ネストしたプロパティーは本体で終わる為，値が区切迄続くカスタムプロパティーと区別して区切を除く
		if(
			const NodeId Body = HasTerminator ? Syntax.GetPrevSibling(Last) : Last;
			!Node.Facts.DoesObserveValTokens && Body != NoNode && Syntax.Is(Body, Role::Block)
		) {
			const AnchorTarget Prev{Body, true};
			if(HasTerminator) Plan.Steps.push_back({RewriteKind::Remove, Last, {}, {Last, Prev, Prev, Prev}});
			// 本体で終わる宣言の終了
			return;
		}
		// ブロックの最後の宣言でない場合の終了
		if(
			const NodeId Next = Syntax.GetNextSibling(Id);
			Next != NoNode && (Syntax.IsNamed(Next) || !Syntax.IsTokenRole(Next, Role::ClosingBraceToken))
		) return;
		if(Node.Children.empty()) {
			// テキストを保つ宣言の末尾への区切の追加
			if(
				const std::string Terminator = Generation::GetGeneratedFixed(Syntax, FormOperation::GeneratedLexemes, FormPartRole::Terminator);
				!Node.Lexeme.ends_with(Terminator)
			) Plan.Steps.push_back({RewriteKind::SetLexeme, Id, Node.Lexeme + Terminator});
			// テキストだけの宣言へ区切を補った場合の終了
			return;
		}
		// 既に文の終端の語で終わる場合の終了
		if(HasTerminator) return;
		RewriteStep Step{RewriteKind::Insert, Id};
		Step.Idx = static_cast<uint32_t>(Node.Children.size());
		Step.Boundary = BoundaryKind::Glued;
		Step.EditInserted() = {Generation::GetGeneratedFixed(Syntax, FormOperation::GeneratedLexemes, FormPartRole::Terminator)};
		Plan.Steps.push_back(std::move(Step));
		// 終了
		return;
	}

	/**
	 * 文字列の二重引用符への正規化の収集関数（整形仕様 6.2）
	 * 単引用符の文字列を，値を保つ二重引用符の文字列へ揃える
	 * Python のドキュメンテーション文字列は三重二重引用符へ揃え，其の他の複数行の文字列と生文字列の区切は変えない（規約 7.6）
	 * 参照するノードと祖先の総数 N，テキストの総長 L に対し O(N + L)
	 * @param Syntax 構文モデル
	 * @param Id 文字列のノード（テキストを保つ葉）
	 * @param Plan 書換の計画の格納先
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectQuoteStep(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 文字列の二重引用符への正規化の収集
		const SyntaxNode &Node = Syntax.GetNode(Id);
		const std::string Expanded = Node.Children.empty() ? std::string() : Syntax.GetText(Id);
		const std::string_view Text = Node.Children.empty() ? std::string_view(Node.Lexeme) : std::string_view(Expanded);
		// 接頭辞の後の引用符
		const size_t QuotePos = std::min(Text.find_first_of("'\""), Text.size());
		const unsigned char Quote = QuotePos < Text.size() ? Text[QuotePos] : '\0';
		// 同じ引用符が３個並ぶ開始記号を持つ文字列か
		const bool IsTriple =
		Syntax.GetRules().HasTripleQuote && Text.size() > QuotePos + 5 && Text[QuotePos + 1] == Quote && Text[QuotePos + 2] == Quote; // 開始と終端の各３個の引用符を含む最小長
		// 引用符で閉じないテキストの終了
		if(Text.size() < QuotePos + 2 || !Quote || Text.back() != Quote) return;
		const std::string_view Prefix = Text.substr(0, QuotePos);
		const size_t Delimiter = IsTriple ? 3 : 1; // 引用符の区切の長さ
		const std::string_view Body = Text.substr(QuotePos + Delimiter, Text.size() - QuotePos - (Delimiter << 1));
		// エスケープを解かない生文字列か
		const bool IsRaw = std::ranges::any_of(
			Prefix,
			[&Syntax](const unsigned char Char) -> bool {
				// ASCII の大文字を小文字へ揃えた字が，生文字列の接頭辞かの返戻
				return Syntax.GetRules().RawQuotePrefixes.find(static_cast<char>(Char | 0X20)) != std::string_view::npos;
			}
		);
		// 関数・クラス・モジュールの本体の最初の文に為る，`f` 文字列・バイト列でない文字列（Python のドキュメンテーション文字列）の先頭の部品
		const NodeId Docstring = ControlFlow::GetDocstring(Syntax, Id, DocstringValues);
		// ドキュメンテーション文字列に用いない複数行の文字列と生文字列の終了（整形仕様 6.2）
		if(Docstring == NoNode && (IsTriple || IsRaw)) return;
		const bool IsDocstring = !IsTriple && Docstring == Id;
		// 途中に挟まる後送の本文は文字列の字でない為，文字列の字の子だけを再表現して区切と共に変更する
		if(Syntax.GetFirstNamedChildWithRole(Id, Role::DeferredLiteralBody) != NoNode) {
			// 二重引用符の文字列の終了
			if(Quote == '"') return;
			std::vector<RewriteStep> Steps;
			for(const NodeId Child : Node.Children) {
				if(Syntax.Is(Child, Role::DeferredLiteralBody)) continue;
				const bool IsDelimiter = Child == Node.Children.front() || Child == Node.Children.back();
				std::optional<std::string> Part =
				IsDelimiter ? std::optional<std::string>("\"") : DoubleQuotedBody(Syntax.GetRules(), Syntax.GetLexemeOf(Child), Prefix, false);
				// 二重引用符の字で表せない子を持つ文字列の終了
				if(!Part) return;
				Steps.push_back({RewriteKind::SetLexeme, Child, std::move(*Part)});
			}
			for(RewriteStep &Step : Steps) Plan.Steps.push_back(std::move(Step));
			// 本文の前後の字と区切の変更を加えた場合の終了
			return;
		}
		// 値を保つ二重引用符の本文の取得
		// 二重引用符のドキュメンテーション文字列の本文は其の儘使う
		// JSX の属性値はエスケープを持たない規則で再表現する
		const std::optional<std::string> Double =
		Quote == '"' ? IsDocstring ? std::optional<std::string>(Body) : std::nullopt : IsTriple ?
		TripleDoubleQuotedBody(Syntax.GetRules(), Body, Prefix) :
		DoubleQuotedBody(Syntax.GetRules(), Body, Prefix, Syntax.Is(Node.Parent, Role::UnescapedAttribute));
		// 二重引用符の本文を持たないテキストの終了
		if(!Double) return;
		// 引用符を揃えたテキストとノードの組直
		const std::string_view Quotes = IsTriple || IsDocstring ? "\"\"\"" : "\"";
		if(!Node.Children.empty()) {
			// 補間の構造と内部の引用符を保ち，本文を再表現しない時だけ外側の区切を変更する
			if(*Double == Body) {
				Plan.Steps.push_back({RewriteKind::SetLexeme, Node.Children.front(), std::string(Prefix).append(Quotes)});
				Plan.Steps.push_back({RewriteKind::SetLexeme, Node.Children.back(), std::string(Quotes)});
			}
			// 補間を葉へ潰さず終了
			return;
		}
		const std::string Quoted = std::string(Prefix).append(Quotes).append(*Double).append(Quotes);
		if(Syntax.GetRules().DoubleQuotedDef.Def) {
			RewriteStep Str{RewriteKind::Reshape, Id};
			Str.EditInserted() = {{}, true, {}, Node.Fields, NoNode, Quoted, Syntax.GetRules().DoubleQuotedDef};
			Str.EditInserted().Facts = Node.Facts;
			Plan.Steps.push_back(std::move(Str));
		} else Plan.Steps.push_back({RewriteKind::SetLexeme, Id, Quoted});
		// 終了
		return;
	}

	/**
	 * 現在の役割インデックスからの規則対象の取得関数
	 * 通常側は役割インデックスを使い，基準側だけが全ノードを走査する
	 * 候補数 T，構文のノード数 V と基準側の走査量 R に対し O(R + T + V)
	 * @param Syntax 現在の構文
	 * @param Rule 対象の役割と所有関係
	 * @return 重複の無い構文順の対象
	 * @throws std::bad_alloc 候補又は構文経路のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	std::vector<NodeId> SyntaxNormalizer::GetRuleTargets(const SyntaxModel &Syntax, const RuleDescriptor &Rule) const {
		// 現在の役割インデックスからの規則対象の取得
		std::vector<NodeId> Found;
		#if defined(ShaveFormatRefFacts)
		const bool HasRootOwner = std::holds_alternative<RootCollectEntry>(Rule.Collect);
		std::vector<NodeId> Pending{Syntax.GetRoot()};
		while(!Pending.empty()) {
			const NodeId Node = Pending.back();
			Pending.pop_back();
			for(const Role Wanted : Rule.TargetRoles) if(Syntax.Is(Node, Wanted)) {
				Found.push_back(HasRootOwner ? Syntax.GetRoot() : Node);
				break;
			}
			for(const Role Wanted : Rule.ChildRoles) if(Syntax.Is(Node, Wanted)) {
				if(const NodeId Parent = Syntax.GetParentOf(Node); HasRootOwner || Parent != NoNode) {
					Found.push_back(HasRootOwner ? Syntax.GetRoot() : Parent);
				}
				break;
			}
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Node);
			Pending.insert(Pending.end(), Children.rbegin(), Children.rend());
		}
		#else
		if(std::holds_alternative<RootCollectEntry>(Rule.Collect)) {
			// 根の候補は１つだけであり，役割が見付かった後の照会と整列を要しない
			// 根を所有する規則の対象の返戻
			for(const Role Wanted : Rule.TargetRoles) if(!Syntax.GetNodesWith(Wanted).empty()) return {Syntax.GetRoot()};
			// 子の役割から選ぶ根の返戻
			for(const Role Wanted : Rule.ChildRoles) if(!Syntax.GetNodesWith(Wanted).empty()) return {Syntax.GetRoot()};
		} else {
			for(const Role Wanted : Rule.TargetRoles) {
				const std::span<const NodeId> Indexed = Syntax.GetNodesWith(Wanted);
				Found.insert(Found.end(), Indexed.begin(), Indexed.end());
			}
			for(const Role Wanted : Rule.ChildRoles) for(const NodeId Child : Syntax.GetNodesWith(Wanted)) {
				const NodeId Parent = Syntax.GetParentOf(Child);
				if(Parent == NoNode) continue;
				Found.push_back(Parent);
			}
		}
		#endif
		// 内側の最終形に依存する規則は，子を先に１度だけ評価する
		Found = SortInDocOrder(Syntax, Found);
		if(Rule.IsInnerFirst) std::reverse(Found.begin(), Found.end());
		// 規則の依存順の対象の返戻
		return Found;
	}

	/**
	 * 通常関数の末尾の返戻の明示の収集関数（整形仕様 6.6）
	 * 値を返さない通常関数の到達可能な末尾へ言語の返戻文を補う（ジェネレーター・式本体・戻らない関数は除く）
	 * 暗黙返戻は一時値・借用・属性・リザルトビルダーの影響を確かめた関数だけ明示する
	 * 到達可能性・返戻補完の判定費用 F，障壁取得費用 A と生成・計画費用 G に対し O(F + A + G)
	 * @param Syntax 構文モデル
	 * @param Id 現在の規則が評価する１ノード又は１所有者
	 * @param Plan 書換の計画の格納先
	 * @throws FormatLimitExceeded 必要な返戻文の生成形式が無い場合
	 * @throws std::bad_alloc 計画又は本体の接続の控えのメモリーを確保出来ない場合
	 * @throws std::length_error 計画又は接続の控えの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectExplicitReturnNode(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// エラーの祖先の内側の場合の終了（エラーに接する関数の端の境界は，補う文と包む値が端のトークンを変える場合だけ下で避ける，整形仕様 5.4）
		if(GetNormalizationBarrierOf(Syntax, Id).HasError) return;
		// 必要な対象だけで，書換迄の制御の流れの事実を生成する
		if(!Syntax.EditNormalizationFacts().FlowFacts) {
			Syntax.EditNormalizationFacts().FlowFacts = std::make_shared<ControlFlow>(Syntax);
		}
		const ControlFlow &Flow = *Syntax.EditNormalizationFacts().FlowFacts;
		// Rust の展開前の属性の範囲の判定の控え
		#if defined(ShaveFormatRefFacts)
		std::unordered_map<NodeId, bool> AttributeProtection;
		#else
		std::unordered_map<NodeId, bool> &AttributeProtection = Syntax.EditNormalizationFacts().ReturnAttributeProtection;
		#endif
		const std::optional<FunctionEnd> End = Flow.ClassifyFunction(Id, std::nullopt, true);
		// 通常関数でないノードと，末尾の返戻が既に明示された関数・戻らない関数・末尾へ到達しない関数の終了
		// 末尾式の変換も暗黙返戻の明示化も無い値返戻の関数の場合の終了
		if(
			!End || End->Kind == ReturnKind::Never ||
			End->Kind == ReturnKind::Val && !Syntax.GetRules().IsTailExprVal && !Syntax.Is(Id, Role::ImplicitReturnCandidate) ||
			Flow.EndReach(Id, *End) != EndReachability::Reachable
		) return;
		const bool HasSingleImplicitResult = Flow.IsSingleImplicitReturnBody(Id, *End);
		const bool CanMakeExplicit = Flow.CanMakeImplicitReturnExplicit(Id, *End, HasSingleImplicitResult);
		// 同じ明示化の判断で補完の前提を確かめれない関数の終了
		if(Flow.IsReturnCompletionUncertain(Id, *End, HasSingleImplicitResult, CanMakeExplicit, AttributeProtection)) return;
		// 文の並びの閉じ（閉じを持たない並びは最後の文が関数の端）
		const uint32_t StmtCount = Syntax.GetChildCount(End->Stmts);
		const NodeId LastChild = StmtCount ? Syntax.GetChild(End->Stmts, StmtCount - 1) : NoNode;
		const bool HasCloser =
		LastChild != NoNode && !Syntax.IsNamed(LastChild) && Syntax.IsTokenRole(LastChild, Role::ClosingBraceToken);
		// 補う文又は包む末尾の値がエラーに接する端のトークンを変える関数と，末尾の文がエラーを含み値と到達をエラーを越えて読む関数の終了（閉じの内側への補完は端を変えない）
		if(
			End->Last != NoNode &&
			(Syntax.GetNode(End->Last).Facts.IsErrorBoundaryToken || Syntax.GetNode(End->Last).Facts.Has(ConstraintKind::ContainsError)) ||
			!HasCloser && Syntax.GetNode(End->Stmts).Facts.IsErrorBoundaryToken
		) return;
		// 補完の計画で使う返戻の語
		const std::string ReturnWord(Syntax.GetRules().GetSpelling(Word::Return));
		if(CanMakeExplicit) {
			const CanonicalForm *const Form = GetGeneratedFormOf(Syntax, FormOperation::ArglessReturn);
			const FormPart *const Result = Form ? Form->GetPartOf(FormPartRole::Result) : nullptr;
			if(!Result || !Result->Def) throw FormatLimitExceeded("missing generated value return form", FailureReason::FormatterDefect);
			// 返戻の語と，文法の返戻の値のフィールドに置く単一式
			RewriteStep Wrap{RewriteKind::Wrap, End->Last};
			Wrap.Transfer.From = End->Last;
			Wrap.EditInserted() = {
				{},
				true,
				{{ReturnWord}, {{}, false, {}, uint64_t{1} << static_cast<uint8_t>(ChildRole::Result), End->Last}},
				0,
				NoNode,
				{},
				*Result
			};
			Wrap.Boundary = BoundaryKind::Spaced;
			Plan.Steps.push_back(std::move(Wrap));
			// 単一式の返戻のラッパーの終了
			return;
		}
		const std::string TerminatorLexeme =
		Generation::GetGeneratedFixed(Syntax, FormOperation::GeneratedLexemes, FormPartRole::Terminator);
		// 文の並びの閉じの前（閉じを持たない並びは最後）への返戻文の追加
		const uint32_t Count = Syntax.GetChildCount(End->Stmts);
		const NodeId Closer = Syntax.GetChild(End->Stmts, Count - 1);
		RewriteStep Return{RewriteKind::Insert, End->Stmts};
		Return.Idx = Count - (Count && !Syntax.IsNamed(Closer) && Syntax.IsTokenRole(Closer, Role::ClosingBraceToken));
		Return.Boundary = BoundaryKind::Spaced;
		Return.EditInserted() = End->Kind == ReturnKind::Void ? ArglessReturn(Syntax) : GeneratedNode{};
		if(End->Kind == ReturnKind::Main) {
			const CanonicalForm *const Form = GetGeneratedFormOf(Syntax, FormOperation::ReturnWithZero);
			if(!Form) throw FormatLimitExceeded("missing generated return with zero form", FailureReason::FormatterDefect);
			Return.EditInserted() = GeneratedPart(Syntax, *Form, FormPartRole::Result, {}, true);
		}
		// Rust のブロックの値を与える末尾式（破棄の順を変え得る一時値を作る物は補完の前提を確かめれない物として上で除いた）
		const NodeId Val = Syntax.GetRules().IsTailExprVal ? Flow.GetTailExpr(End->Last) : NoNode;
		// 式の文で包まない末尾式か
		const bool IsBare = Val == End->Last;
		if(Val != NoNode && End->Kind == ReturnKind::Val) {
			// 値の末尾式の返戻の文への変換（ブロックで終わる式の文は `;` を加える）
			RewriteStep Wrap{RewriteKind::Wrap, Val};
			Wrap.Transfer.From = Val;
			GeneratedNode Returned{{}, true, {{ReturnWord}, {{}, false, {}, {}, Val}}, 0, NoNode, {}, Syntax.GetRules().ReturnExprDef};
			if(IsBare) {
				Wrap.EditInserted() = {{}, true, {std::move(Returned), {TerminatorLexeme}}, 0, NoNode, {}, Syntax.GetRules().ExprStmtDef};
			} else Wrap.EditInserted() = std::move(Returned);
			Wrap.Boundary = BoundaryKind::Spaced;
			Plan.Steps.push_back(std::move(Wrap));
			if(!IsBare) {
				RewriteStep Terminator{RewriteKind::Insert, End->Last};
				Terminator.Idx = Syntax.GetChildCount(End->Last);
				Terminator.EditInserted() = {TerminatorLexeme};
				Plan.Steps.push_back(std::move(Terminator));
			}
		} else if(Val != NoNode && IsBare) {
			// 値を返さない関数の末尾式の文への変換
			RewriteStep Wrap{RewriteKind::Wrap, Val};
			Wrap.Transfer.From = Val;
			Wrap.EditInserted() = {{}, true, {{{}, false, {}, {}, Val}, {TerminatorLexeme}}, 0, NoNode, {}, Syntax.GetRules().ExprStmtDef};
			Wrap.Boundary = BoundaryKind::Spaced;
			Plan.Steps.push_back(std::move(Wrap));
		}
		if(End->Kind == ReturnKind::Void || End->Kind == ReturnKind::Main) Plan.Steps.push_back(std::move(Return));
		// 終了
		return;
	}

	/**
	 * 返戻の値に置ける式かの判定関数
	 * 処理系は，値を返す経路が１つも無い式を返戻の値と認めない
	 * 分岐・囲みの末尾の文の子の総数 C に対し O(C)
	 * @param Syntax 構文モデル
	 * @param Expr 判定する式
	 * @return 値を返す経路が１つでも有れば `true`
	 * @throws std::bad_alloc 経路のメモリーを確保出来ない場合
	 * @throws std::length_error 経路の要素数上限を超える場合
	 * @throws std::out_of_range ノード又はフィールドが範囲外の場合
	 */
	bool SyntaxNormalizer::CanReturnVal(const SyntaxModel &Syntax, const NodeId Expr) {
		// 分岐の両側と囲みの末尾の文を辿る，値を返す経路の探索
		std::vector<NodeId> Paths{Expr};
		while(!Paths.empty()) {
			const NodeId Node = Paths.back();
			Paths.pop_back();
			if(Syntax.Is(Node, Role::ValuelessExpr)) continue;
			const NodeId Alternative = Syntax.GetFieldChild(Node, ChildRole::Alternative);
			NodeId Last = Alternative == NoNode ? NoNode : Syntax.GetFieldChild(Node, ChildRole::Consequence);
			if(Alternative != NoNode) Paths.push_back(Alternative);
			else if(Syntax.IsAny(Node, {Role::Else, Role::ExplicitKeywordBody, Role::GroupingParen, Role::ThenSection})) {
				Core::SyntaxModel::ForEachStmtOf(
					Syntax,
					Node,
					[&](const NodeId Child) -> void {
						// 救済節の経路の追加と，最終節を除く末尾の文の記録
						if(Syntax.Is(Child, Role::ExceptionSection)) Paths.push_back(Syntax.GetFieldChild(Child, ChildRole::Body));
						else if(!Syntax.Is(Child, Role::FinalSection)) Last = Child;
						// 終了
						return;
					}
				);
			}
			// 値を返す経路の発見の返戻（空の並びは `nil` を返す）
			if(Last == NoNode) return true;
			Paths.push_back(Last);
		}
		// 値を返す経路が無い事の返戻
		return false;
	}

	/**
	 * 末尾の値を返す関数の返戻を明示する関数
	 * 関数の末尾の通常経路と救済経路を調べ，最終節・別関数・通常のブロックへ降りない
	 * 関数本体のノード数 N と表記を確認する末尾式の総量 Q に対し O(N + Q)
	 * @param Syntax 構文モデル
	 * @param Id 現在の規則が評価する１ノード又は１所有者
	 * @param Plan 返戻で包む計画
	 * @throws FormatLimitExceeded 必要な生成部品が無い場合
	 * @throws std::bad_alloc 経路又は生成部品のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectTailReturnNode(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// エラーの祖先の内側の場合と，エラーを含み末尾への到達を確定出来ない関数の終了（整形仕様 5.4，6.6.1）
		if(GetNormalizationBarrierOf(Syntax, Id).HasError || Syntax.GetNode(Id).Facts.Has(ConstraintKind::ContainsError)) return;
		// 生成形式を持つ関数の値を決める経路の処理
		const NodeId Body = Syntax.GetFieldChild(Id, ChildRole::Body);
		// 文の並びの本体を持たない関数の終了
		if(!Syntax.Is(Body, Role::StmtSeq)) return;
		// 専用の末尾値の経路も，共有した束縛と呼出効果で到達可能性を判定する
		if(!Syntax.EditNormalizationFacts().FlowFacts) {
			Syntax.EditNormalizationFacts().FlowFacts = std::make_shared<ControlFlow>(Syntax);
		}
		const ControlFlow &Flow = *Syntax.EditNormalizationFacts().FlowFacts;
		for(const CanonicalForm &Form : Syntax.GetNode(Id).Facts.GetExtra().Forms.GetView()) {
			if(Form.Operation != FormOperation::ExplicitTailReturn) continue;
			std::vector<NodeId> Bodies{Body};
			while(!Bodies.empty()) {
				const NodeId Sequence = Bodies.back();
				Bodies.pop_back();
				NodeId Else = NoNode;
				for(const NodeId Child : Syntax.GetChildrenOf(Sequence)) {
					if(Syntax.Is(Child, Role::ExceptionSection)) Bodies.push_back(Syntax.GetFieldChild(Child, ChildRole::Body));
					else if(Syntax.IsNamed(Child) && Syntax.Is(Child, Role::Else)) Else = Child;
				}
				// 返戻を補う末尾式の選択
				NodeId Last = NoNode;
				bool HasReturn = false;
				Core::SyntaxModel::ForEachStmtOf(
					Syntax,
					Sequence,
					[&](const NodeId Child) -> void {
						// 救済節と最終節を末尾の文としない事の終了
						if(Syntax.Is(Child, Role::ExceptionSection) || Syntax.Is(Child, Role::FinalSection) || Child == Else) return;
						HasReturn = HasReturn || Syntax.Is(Child, Role::ReturnKeyword);
						Last = Child;
						// 終了
						return;
					}
				);
				// 明示済の末尾と，値も後続の経路も持たない末尾では終端の事実を生成しない
				if(
					HasReturn || Else == NoNode && !Syntax.Is(Last, Role::ExplicitKeywordBody) &&
					!(Syntax.Is(Last, Role::ReturnVal) && CanReturnVal(Syntax, Last))
				) continue;
				const FunctionEnd End{Sequence, Last, ReturnKind::Val};
				if(Flow.EndReach(Id, End, true) != EndReachability::Reachable) continue;
				// 通常経路が復帰してから代替節又は末尾の本体へ進む
				if(Else != NoNode) {
					Bodies.push_back(Else);
					continue;
				}
				if(Syntax.Is(Last, Role::ExplicitKeywordBody)) {
					Bodies.push_back(Last);
					continue;
				}
				// 単一値の括弧を透過して，返戻の実引数の読みを決める構造の取得
				NodeId Val = Last;
				while(Syntax.Is(Val, Role::GroupingParen) && Syntax.GetChildCount(Val) == 3 && Syntax.GetNamedChildCount(Val) == 1) { // 開括弧・内容・閉括弧の３子
					Val = Syntax.GetNamedChild(Val, 0);
				}
				NodeId Head = Last;
				while(Syntax.IsNamed(Syntax.GetChild(Head, 0))) Head = Syntax.GetChild(Head, 0);
				const bool HasControlVal = IsControlValArg(Syntax, Val) || Head != Val && IsControlValArg(Syntax, Head);
				const bool HasLogicalWord = Syntax.Is(Val, Role::Binary) && Core::SyntaxModel::HasChildMatching(
					Syntax,
					Val,
					[&](const NodeId Child) -> bool {
						// 語の低位論理演算子かの返戻
						return Syntax.IsWord(Child, Word::LogicalWord);
					}
				);
				// 大きな制御本体又はラムダを複写せず，括弧の層を透過した先頭のトークンだけを読む
				NodeId HeadLead = Syntax.GetFirstEdge(Head).Leaf;
				while(Syntax.IsTokenRole(HeadLead, Role::OpeningParenToken)) {
					HeadLead = Syntax.GetFirstEdge(Syntax.GetNextSibling(HeadLead)).Leaf;
				}
				// 必要な括弧を伴う返戻文の生成
				GeneratedNode Args = FormNode(Form, FormPartRole::Args);
				// 始端の無い範囲の括弧は実引数の区切で生成し，元のラッパーは後続の括弧正規化で外す
				const bool ShouldWrap = Syntax.Is(Val, Role::Range) && !Syntax.IsNamed(Syntax.GetChild(Val, 0));
				// 返戻の語の後で二項の演算子と紛れる符号は，内側の括弧の要否と共に後続の括弧正規化で決める為，外せる括弧で包む
				if(
					Syntax.GetLexemeOf(HeadLead).starts_with(Syntax.GetRules().Operators.Plus) || IsSeparatedSign(Syntax, HeadLead) ||
					Val == Last && (HasControlVal || HasLogicalWord) || ShouldWrapArg(Syntax, Head, false) ||
					Syntax.Is(Last, Role::AssignmentOperation) || Syntax.Is(Last, Role::CompoundAssignment)
				) {
					GeneratedNode Parens{
						{},
						true,
						{FormNode(Form, FormPartRole::Open), {{}, false, {}, 0, Last}, FormNode(Form, FormPartRole::Close)},
						0,
						NoNode,
						{},
						Syntax.GetRules().ParenthesizedStmtsDef
					};
					Args.Children.Add(std::move(Parens));
				} else {
					if(ShouldWrap) Args.Children.Add(FormNode(Form, FormPartRole::Open));
					Args.Children.Add({{}, false, {}, 0, Last});
					if(ShouldWrap) Args.Children.Add(FormNode(Form, FormPartRole::Close));
				}
				GeneratedNode Returned = FormNode(Form, FormPartRole::Result);
				Returned.Children.Reserve(2);
				Returned.Children.Add(FormNode(Form, FormPartRole::Keyword));
				Returned.Children.Add(std::move(Args));
				// 制御式のグループを実引数の区切へ読み替えさせない境界の記録
				if(HasControlVal) Returned.Facts.EditExtra().Boundaries.Edit().push_back({1, BoundaryKind::RequiredSpace});
				RewriteStep Step{RewriteKind::Wrap, Last};
				Step.Transfer.From = Last;
				Step.EditInserted() = std::move(Returned);
				Plan.Steps.push_back(std::move(Step));
			}
		}
		// 終了
		return;
	}

	/**
	 * 値を使わない位置の後置の増減の前置化の一括収集関数（整形仕様 6.2）
	 * 括弧の要否を前置化した後の木で判ずる為に，他のノード毎の正規化より先の計画として集める（構文エラーと Rust のマクロのトークン列の中は書き換えない）
	 * 名前の束縛は，被演算子の型を確かめる増減が在る時だけ記録する
	 * 走査ノード数 N，宣言型の照会量 Q，マクロの定義のテキストの総長 D と名前の総テキスト長 B に対し期待値 O(N + Q + D + B)
	 * @param Syntax 構文モデル
	 * @param Plan 書換の計画の格納先
	 * @throws std::bad_alloc 可視名又は走査列のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectIncrementBatch(const SyntaxModel &Syntax, RewritePlan &Plan) const {
		std::unordered_map<NodeId, bool> OpenStarts; // カンマで並べた式と括弧毎の，囲む文の始まりを確定出来ないかの記録
		// 前置化し得る増減毎の収集
		const auto Collect = [&](
			const NodeId Node,
			const std::function<std::optional<ScalarBinding>(NodeId)> &Find,
			const size_t ScopeStart,
			const size_t
		) -> void {
			// 前置化し得る増減の収集
			if(Syntax.Is(Node, Role::PrefixableIncrement)) CollectIncrementStep(Syntax, Node, Find, ScopeStart, OpenStarts, Plan);
			// 終了
			return;
		};
		if(Syntax.GetNodesWith(Role::OverloadableIncrement).empty()) {
			WalkNormalizableNodes(
				Syntax,
				[&Collect](const NodeId Node) -> void {
					// 束縛を照会しない増減の収集
					Collect(Node, {}, 0, 0);
					// 終了
					return;
				}
			);
		} else WalkScalarScopes(Syntax, Collect);
		// 終了
		return;
	}

	/**
	 * 正規化を許す位置のノードの走査関数
	 * 保護された祖先を持たない各ノードを，`WalkScalarScopes` と同じく構文順に１度ずつ訪れる（保護された部分木の中の補間へも降りない）
	 * 走査ノード数 N と訪問の費用 Q に対し期待値 O(N + Q)
	 * @param Syntax 構文モデル
	 * @param Visit 各ノードを受ける関数（構文を変えない）
	 * @throws std::bad_alloc 障壁又は走査列のメモリーを確保出来ない場合
	 * @throws std::length_error 障壁又は走査列の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードがノード表に無い場合
	 */
	void SyntaxNormalizer::WalkNormalizableNodes(const SyntaxModel &Syntax, const std::function<void(NodeId)> &Visit) const {
		// 構文順に取り出す作業列
		std::vector<NodeId> Pending{Syntax.GetRoot()};
		while(!Pending.empty()) {
			const NodeId Node = Pending.back();
			Pending.pop_back();
			Visit(Node);
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Node);
			if(Children.empty() || GetNormalizationBarrierOf(Syntax, Node).IsProtected) continue;
			Pending.insert(Pending.end(), Children.rbegin(), Children.rend());
		}
		// 終了
		return;
	}

	/**
	 * 名前の束縛の有効範囲を辿る走査関数
	 * 保護された祖先を持たない各ノードを構文順に１度ずつ訪れ，其の位置で可視な名前の束縛の照会関数と共に渡す（宣言子の導入名は初期化子より先に登録する）
	 * 名前は宣言・仮引数・型の別名と，型を確定しない導入（`using` の宣言・列挙子・初期値を持つ捕捉・型の指定子・関数の定義・名前空間と其の別名・テンプレートの型の仮引数・名前の無い共用体のメンバー）で束縛し，クラスのメンバーは本体へ入る時に纏めて登録する
	 * 宣言の型は，有効範囲を作る構文との間に，有効範囲を作らない宣言・条件の括弧・初期化の文・切替の枝・ラベルだけを挟む位置で確定し，其の外の位置では有効範囲を正確に表せない為，囲む範囲の終わり迄導入名を型を確定しない束縛とする
	 * 仮引数は，関数の定義の名前を直に持つ関数の宣言子・ラムダ・有効範囲を作る構文の物を其の範囲へ，定義の外の関数の宣言子の物を其の宣言子の中へ束縛し，其の外の物を型を確定しない束縛とする
	 * 修飾した名前は大域・名前空間・メンバーを全て入力で確かめたクラスの直の宣言の記録から解決し，`using` の宣言は其の解決した束縛を導入する
	 * 修飾した名前の定義の中は，所属がメンバーを全て入力で確かめたクラスの連なりなら其のメンバーを外の名前より先に探し，其の外の所属なら外の束縛を不透明とする
	 * 名前空間の本体と，基底を持つか所属を修飾したか構文エラー又は展開の未確定なマクロ又は列挙を取り込む `using` の宣言をメンバーの位置に持つクラスの本体の中と，列挙を取り込む `using` の宣言・構文エラー・展開の未確定なマクロの名前の後では，入力に無い宣言が外の名前を隠し得る為，其れより外の束縛を不透明とする
	 * 前処理の条件の枝の部分の中の名前は，其の部分の中では通常の宣言とし，部分を離れた位置以降は其の範囲で型を確定しない束縛とし，メンバーの並びの枝の名前は其のメンバーが入る範囲で型を確定しない束縛とする（枝の条件と１行のディレクティブの中は除く）
	 * マクロの置換列の仮引数でない名前は，入力に見えない宣言が導入し得る為，使用済のマクロの置換列に在る名前が，置換列に名前を持つマクロの使用より前の束縛に通常の探索で当たる場合は，其の使用の範囲の中で型を確定しない（照会を定数時間とする為，使ったマクロと名前を持つマクロを区別しない）
	 * 構文エラーの中の名前とマクロの呼出の実引数の名前は型を確定しない束縛とし，宣言に依らない信頼の開始位置は，置換列が他のマクロの名前・トークンの結合を含むか，定義の見えないか，実引数の位置を確かめれないマクロの名前の出現と，入力に無い宣言を作り得る其の外の時点だけで進める（列挙子は宣言を作らない）
	 * 走査ノード数 N，宣言型の照会量 Q，マクロの定義のテキストの総長 D と名前の総テキスト長 B に対し期待値 O(N + Q + D + B)
	 * @param Syntax 構文モデル
	 * @param Visit 各ノードと，其の位置の名前のノードを可視な束縛へ解決する関数・現在の関数と宣言に依らない信頼の開始位置の大きい方・不透明でない束縛の開始位置を受ける関数
	 * @throws std::bad_alloc 可視名又は走査列のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::WalkScalarScopes(
		const SyntaxModel &Syntax,
		const std::function<void(NodeId, const std::function<std::optional<ScalarBinding>(NodeId)> &, size_t, size_t)> &Visit
	) const {
		// 有効範囲を離れる時の束縛の復元記録
		struct BindingUndo {
			std::string_view Name;
			std::optional<ScalarBinding> Prev; // 上書する前の可視束縛（無ければ無）
			bool IsMark = false; // マクロの使用の記録か
			size_t Next = 0; // 此の位置から始まる枝の部分の記録を型を確定しない束縛とした後の位置（無ければ 0）
		};
		// 外の名前より先に探すクラスのメンバーの記録
		struct MemberLayer {
			NodeId Scope; // メンバーを記録したクラスの本体
			size_t Depth; // 探し始めた時点の束縛の復元記録の要素数
		};
		// 束縛の有効範囲の走査の状態
		struct Frame {
			NodeId Node;
			bool IsExit = false; // 此の有効範囲を離れて束縛を復元する時点か
			bool IsExact = false; // 有効範囲を作る構文との間に有効範囲を作らない構文だけを挟む位置か
			bool IsHostExact = false; // 親が有効範囲を作る構文との間に有効範囲を作らない構文だけを挟む位置か
			size_t Start = 0; // 範囲に入る前の束縛の復元記録の要素数
			size_t ScopeStart = 0; // 現在の関数の束縛の開始位置
			size_t OpaqueStart = 0; // 入力に無い宣言に隠されない束縛の開始位置
			size_t DeclStart = 0; // 入力に無い宣言を作り得る時点より後の束縛の開始位置
			NodeId Record = NoNode; // 直の宣言を記録する大域・名前空間（無ければ無）
			size_t LayerCount = 0; // 外の名前より先に探すクラスの数
			bool IsBranchEnd = false; // 前処理の条件の枝の部分を離れる時点か（`Start` は部分へ入る前の束縛の復元記録の要素数）
			bool IsInDirective = false; // １行のディレクティブ又は条件のディレクティブの見出の中か
		};
		// 走査で共有する束縛の記録と現在の範囲
		const NodeId Root = Syntax.GetRoot();
		std::unordered_map<std::string_view, ScalarBinding> Scalars;
		std::unordered_map<NodeId, std::unordered_map<std::string_view, ScalarBinding>> Members; // 大域・名前空間・クラスの直の宣言の記録
		std::unordered_map<NodeId, NodeId> NamespaceIds; // 名前空間の定義毎の，開き直しを纏めた記録のキー
		std::unordered_set<NodeId> DefChain, Tainted; // 関数の定義の名前へ至る宣言子と，メンバーを入力で確かめれないクラスの本体
		std::unordered_set<std::string_view> MacroWords, Indexed; // 使用済のマクロの置換列の名前と，其れを集めたマクロ
		size_t LastMark = 0; // 可視な範囲で置換列に名前を持つマクロを最後に使った位置（無ければ 0）
		std::vector<BindingUndo> Undo;
		std::vector<MemberLayer> Layers;
		size_t ScopeStart = 0, OpaqueStart = 0, DeclStart = 0, ObscureCount = 0; // 現在の関数・不透明・宣言に依らない信頼の開始位置と，不透明にした回数
		NodeId Record = Root;
		// 入力に無い宣言が外の名前を隠し得る時点の記録（宣言を作れないなら，宣言に依らない信頼の開始位置は進めない）
		const auto Obscure = [&](const bool CanDeclare) -> void {
			++ObscureCount;
			OpaqueStart = Undo.size() + 1;
			if(CanDeclare) DeclStart = OpaqueStart;
			// 終了
			return;
		};
		// 現在可視な名前の束縛の登録
		const auto Bind =
		[&](const std::string_view Name, const bool IsBuiltin, const ScalarKind Kind, const bool IsType, const NodeId Scope) -> void {
			// 可視な名前の束縛の登録
			const std::unordered_map<std::string_view, ScalarBinding>::const_iterator Prev = Scalars.find(Name);
			Undo.push_back({Name, Prev == Scalars.end() ? std::nullopt : std::optional<ScalarBinding>(Prev->second)});
			const ScalarBinding Binding{IsBuiltin, Kind, IsType, Undo.size(), Scope};
			Scalars.insert_or_assign(Name, Binding);
			if(Record != NoNode) Members[Record].insert_or_assign(Name, Binding);
			// 終了
			return;
		};
		// 型を確定しない導入名の束縛の登録（修飾は最後の名前を導入し，名前が無ければ登録しない）
		const auto BindUnknown = [&](NodeId Name) -> void {
			while(Syntax.Is(Name, Role::QualifiedIdentifier)) Name = Syntax.GetFieldChild(Name, ChildRole::Name);
			if(
				Syntax.Is(Name, Role::Identifier) || Syntax.Is(Name, Role::FieldName) || Syntax.Is(Name, Role::TypeName) ||
				Syntax.Is(Name, Role::NamespaceName)
			) Bind(Syntax.GetNode(Name).Lexeme, false, ScalarKind::Unknown, false, NoNode);
			// 終了
			return;
		};
		// 現在の位置で修飾の無い名前が表す束縛（先に探すクラスのメンバーは探し始めた位置を積上位置とし，無ければ無）
		const auto FindVisible = [&](const std::string_view Name) -> std::optional<ScalarBinding> {
			const std::unordered_map<std::string_view, ScalarBinding>::const_iterator Found = Scalars.find(Name);
			std::optional<ScalarBinding> Visible = Found == Scalars.end() ? std::nullopt : std::optional<ScalarBinding>(Found->second);
			for(size_t Idx = Layers.size(); Idx--;) {
				if(Found != Scalars.end() && Found->second.Depth > Layers[Idx].Depth) break;
				const std::unordered_map<std::string_view, ScalarBinding> &Table = Members.at(Layers[Idx].Scope); // 先に探すクラスは本体へ入る時に記録を持つ
				if(const std::unordered_map<std::string_view, ScalarBinding>::const_iterator Member = Table.find(Name); Member != Table.end()) {
					Visible = Member->second;
					Visible->Depth = Layers[Idx].Depth;
					break;
				}
			}
			// 使用済のマクロの置換列に在る名前は，束縛より後に置換列に名前を持つマクロを使えば，展開が宣言し得る為，型を確定しない
			const size_t Mark = LastMark && MacroWords.contains(Name) ? LastMark : 0;
			// 束縛の返戻
			return Mark && (!Visible || Mark > Visible->Depth) ?
			std::optional<ScalarBinding>(ScalarBinding{false, ScalarKind::Unknown, false, Mark, NoNode}) :
			Visible;
		};
		// 現在の位置で修飾の無い名前が表す不透明でない束縛（無ければ無）
		const auto Lookup = [&](const std::string_view Name) -> std::optional<ScalarBinding> {
			const std::optional<ScalarBinding> Found = FindVisible(Name);
			// 不透明でない束縛の返戻
			return Found && Found->Depth >= OpaqueStart ? Found : std::nullopt;
		};
		// 修飾の部品と為る単独の名前か
		const auto IsSimpleName = [&Syntax](const NodeId Name) -> bool {
			// 名前の種別の返戻
			return Syntax.Is(Name, Role::Identifier) || Syntax.Is(Name, Role::TypeName) || Syntax.Is(Name, Role::NamespaceName) ||
			Syntax.Is(Name, Role::FieldName);
		};
		// 部分木の名前を型を確定しない束縛とする（各ノードを高々１度辿る）
		std::unordered_set<NodeId> Scanned;
		std::vector<NodeId> Names;
		const auto BindNamesIn = [&](const NodeId Top) -> void {
			Names.assign(1, Top);
			while(!Names.empty()) {
				const NodeId Cur = Names.back();
				Names.pop_back();
				if(Cur == NoNode || !Scanned.insert(Cur).second) continue;
				if(IsSimpleName(Cur)) BindUnknown(Cur);
				for(const NodeId Child : Syntax.GetChildrenOf(Cur)) Names.push_back(Child);
			}
			// 終了
			return;
		};
		// マクロの名前毎の，入力の全ての定義の置換列の仮引数でない名前（置換列が他のマクロの名前・トークンの結合を含めば，宣言する名前を確かめれない）
		struct MacroNames {
			std::vector<std::string_view> Names{};
			bool IsOpen = false;
			bool IsFunctionLike = false; // 実引数を取る定義が在るか
		};
		std::optional<std::unordered_map<std::string_view, MacroNames>> Macros;
		const auto ReadMacros = [&] -> const std::unordered_map<std::string_view, MacroNames> & {
			// 読込済の記録の返戻
			if(Macros) return *Macros;
			Macros.emplace();
			const std::vector<std::string_view> &Pastes = Syntax.GetRules().Words[static_cast<size_t>(Word::MacroConcatenation)];
			for(const NodeId Def : GetCandidates(Syntax, {Role::MacroDef})) {
				const NodeId Name = Syntax.GetFieldChild(Def, ChildRole::Name), Body = Syntax.GetFieldChild(Def, ChildRole::Val);
				if(Name == NoNode) continue;
				MacroNames &Entry = (*Macros)[Syntax.GetLexemeOf(Name)];
				// 仮引数は実引数に置き換わる為，置換列の名前から除く
				std::unordered_set<std::string_view> Params;
				for(const NodeId Child : Syntax.GetChildrenOf(Def)) {
					if(Child == Name || Child == Body || !Syntax.IsNamed(Child)) continue;
					Entry.IsFunctionLike = true;
					for(const NodeId Param : Syntax.GetChildrenOf(Child)) if(Syntax.IsNamed(Param)) Params.insert(Syntax.GetLexemeOf(Param));
				}
				// 置換列はトークンの葉へ分かれ得る為，部分木の葉のテキストを読む
				Names.assign(1, Body);
				while(!Names.empty()) {
					const NodeId Cur = Names.back();
					Names.pop_back();
					if(Cur == NoNode) continue;
					const std::span<const NodeId> Children = Syntax.GetChildrenOf(Cur);
					Names.insert(Names.end(), Children.rbegin(), Children.rend());
					if(!Children.empty()) continue;
					const std::string_view Text = Syntax.GetLexemeOf(Cur);
					for(const std::string_view Paste : Pastes) Entry.IsOpen = Entry.IsOpen || Text.find(Paste) != std::string_view::npos;
					for(size_t Pos = 0; Pos < Text.size();) {
						if(!IsWordChar(static_cast<unsigned char>(Text[Pos]))) {
							++Pos;
							continue;
						}
						const size_t Start = Pos;
						while(Pos < Text.size() && IsWordChar(static_cast<unsigned char>(Text[Pos]))) ++Pos;
						if(!std::isdigit(static_cast<unsigned char>(Text[Start])) && !Params.contains(Text.substr(Start, Pos - Start))) {
							Entry.Names.push_back(Text.substr(Start, Pos - Start));
						}
					}
				}
			}
			for(auto &[Key, Entry] : *Macros) {
				Entry.IsOpen = Entry.IsOpen || std::ranges::any_of(
					Entry.Names,
					[&](const std::string_view Name) -> bool {
						// 他のマクロの名前かの返戻
						return Macros->contains(Name);
					}
				);
			}
			// 記録の返戻
			return *Macros;
		};
		// マクロの名前の出現は，呼出の実引数の名前を型を確定しない束縛とし，定義が見えないか，置換列が他のマクロの名前・トークンの結合を含むか，実引数を取る定義の実引数の位置を確かめれなければ外の束縛を信頼しない
		const auto CheckExpansion = [&](const NodeId Name) -> void {
			const std::unordered_map<std::string_view, MacroNames> &Table = ReadMacros();
			const std::unordered_map<std::string_view, MacroNames>::const_iterator Found = Table.find(Syntax.GetLexemeOf(Name));
			const NodeId Call = Syntax.GetParentOf(Name);
			const bool IsCallee = Syntax.GetFieldChild(Call, ChildRole::Function) == Name;
			if(IsCallee) BindNamesIn(Syntax.GetFieldChild(Call, ChildRole::Args));
			if(Found == Table.end() || Found->second.IsOpen || Found->second.IsFunctionLike && !IsCallee) Obscure(true);
			// 定義の見えないか置換列に名前の無いマクロの終了
			if(Found == Table.end() || Found->second.Names.empty()) return;
			// 置換列の名前は，其の範囲の此の位置以降で型を確定しない（名前の集合は各マクロの最初の使用で１度だけ加える）
			if(Indexed.insert(Found->first).second) MacroWords.insert(Found->second.Names.begin(), Found->second.Names.end());
			Undo.push_back({Found->first, ScalarBinding{false, ScalarKind::Unknown, false, LastMark, NoNode}, true});
			LastMark = Undo.size();
			// 終了
			return;
		};
		// 辿らない保護された部分木の中の名前を型を確定しない束縛とし，中のマクロの名前の出現を確かめる（各ノードを高々１度辿る）
		std::vector<NodeId> Expanded;
		std::vector<std::string_view> Rebinding; // 枝の部分を離れる時に型を確定しない束縛とする名前
		const auto BindMacrosIn = [&](const NodeId Top) -> void {
			Expanded.clear();
			Names.assign(1, Top);
			while(!Names.empty()) {
				const NodeId Cur = Names.back();
				Names.pop_back();
				if(Syntax.GetNode(Cur).Facts.Has(ConstraintKind::MacroBinding)) Expanded.push_back(Cur);
				for(const NodeId Child : Syntax.GetChildrenOf(Cur)) Names.push_back(Child);
			}
			// マクロの名前自体は展開され，名前を束縛しない
			for(const NodeId Name : Expanded) Scanned.insert(Name);
			BindNamesIn(Top);
			for(const NodeId Name : Expanded) CheckExpansion(Name);
			// 終了
			return;
		};
		// メンバーの並びの子と其れが枝の中かを，前処理の条件の枝の部分を展開して原文の順に並べる（枝の条件と１行のディレクティブは除く）
		std::vector<std::pair<NodeId, bool>> Listed, Stacked;
		const auto ListMembers = [&](const NodeId Body) -> const std::vector<std::pair<NodeId, bool>> & {
			Listed.clear();
			Stacked.clear();
			const std::span<const NodeId> Top = Syntax.GetChildrenOf(Body);
			for(size_t Idx = Top.size(); Idx--;) Stacked.emplace_back(Top[Idx], false);
			while(!Stacked.empty()) {
				const auto [Member, IsHidden] = Stacked.back();
				Stacked.pop_back();
				if(!Syntax.Is(Member, Role::PreprocBranch)) {
					Listed.emplace_back(Member, IsHidden);
					continue;
				}
				const NodeId Cond = Syntax.GetFieldChild(Member, ChildRole::Cond), Tested = Syntax.GetFieldChild(Member, ChildRole::Name);
				const std::span<const NodeId> Parts = Syntax.GetChildrenOf(Member);
				for(size_t Idx = Parts.size(); Idx--;) {
					if(Parts[Idx] != Cond && Parts[Idx] != Tested && !Syntax.Is(Parts[Idx], Role::PreprocLine)) {
						Stacked.emplace_back(Parts[Idx], true);
					}
				}
			}
			// 並べた子の返戻
			return Listed;
		};
		// 記録した範囲の直の宣言の束縛（メンバーを入力で確かめれない範囲か，無ければ無）
		const auto FindMember = [&](const NodeId Scope, const NodeId Name) -> std::optional<ScalarBinding> {
			const std::unordered_map<NodeId, std::unordered_map<std::string_view, ScalarBinding>>::const_iterator Table =
			Members.find(Scope);
			// 記録の無い範囲の返戻
			if(Table == Members.end() || Tainted.contains(Scope) || !IsSimpleName(Name)) return std::nullopt;
			const std::unordered_map<std::string_view, ScalarBinding>::const_iterator Found =
			Table->second.find(Syntax.GetNode(Name).Lexeme);
			// 直の宣言の返戻
			return Found == Table->second.end() ? std::nullopt : std::optional<ScalarBinding>(Found->second);
		};
		// 修飾した名前の所属の名前（大域の修飾か無ければ無）
		const auto GetQualifier = [&Syntax](const NodeId Qualified) -> NodeId {
			// 名前の前の所属の返戻
			return Syntax.GetNamedChildCount(Qualified) > 1 ? Syntax.GetNamedChild(Qualified, 0) : NoNode;
		};
		// 修飾した名前の所属の範囲の連なり（外側から，解決出来なければ無）
		const auto ResolveScopes = [&](const NodeId Qualified, std::vector<NodeId> &Scopes) -> NodeId {
			Scopes.clear();
			NodeId Scope = GetQualifier(Qualified), Name = Syntax.GetFieldChild(Qualified, ChildRole::Name);
			// 展開の未確定なマクロを含む名前の返戻
			if(HasMacroBindingIn(Syntax, Qualified)) return NoNode;
			if(Scope == NoNode) Scopes.push_back(Root);
			else {
				const std::optional<ScalarBinding> Found = IsSimpleName(Scope) ? Lookup(Syntax.GetNode(Scope).Lexeme) : std::nullopt;
				// 解決出来ないか記録の無い所属の返戻
				if(!Found || Found->Scope == NoNode) return NoNode;
				Scopes.push_back(Found->Scope);
			}
			while(Syntax.Is(Name, Role::QualifiedIdentifier)) {
				const std::optional<ScalarBinding> Found = FindMember(Scopes.back(), GetQualifier(Name));
				// 記録の無い所属の返戻
				if(!Found || Found->Scope == NoNode) return NoNode;
				Scopes.push_back(Found->Scope);
				Name = Syntax.GetFieldChild(Name, ChildRole::Name);
			}
			// 最後の名前の返戻
			return Name;
		};
		std::vector<NodeId> Scopes;
		// 修飾した名前の束縛（解決出来なければ無）
		const auto ResolveQualified = [&](const NodeId Qualified) -> std::optional<ScalarBinding> {
			const NodeId Name = ResolveScopes(Qualified, Scopes);
			// 最後の所属の直の宣言の返戻
			return Name == NoNode ? std::nullopt : FindMember(Scopes.back(), Name);
		};
		// 型の指定が表す型の分類（現在可視な型の別名を辿る）
		const auto ReadTypeKind = [&](const NodeId Type) -> ScalarKind {
			// 展開の未確定なマクロを含む型の返戻
			if(Type == NoNode || HasMacroBindingIn(Syntax, Type)) return ScalarKind::Unknown;
			// 真偽値型の返戻
			if((Syntax.Is(Type, Role::PrimitiveType) || Syntax.Is(Type, Role::TypeName)) && Syntax.IsWord(Type, Word::Boolean)) {
				return ScalarKind::Builtin;
			}
			// 組込の算術型の返戻
			if(Syntax.IsBuiltinArithmeticType(Type)) return ScalarKind::Arithmetic;
			const std::optional<ScalarBinding> Found = Syntax.Is(Type, Role::TypeName) ? Lookup(Syntax.GetNode(Type).Lexeme) : std::nullopt;
			// 不透明でない型の別名が表す分類の返戻
			return Found && Found->IsType ? Found->Kind : ScalarKind::Unknown;
		};
		// 宣言の各宣言子の導入名の束縛の登録（有効範囲を正確に表せない位置なら型を確定しない）
		const auto AddDecl = [&](const NodeId Decl, const NodeId Selected, const bool IsMember, const bool IsExact) -> void {
			// 宣言の型の確認
			const NodeId Type = Syntax.GetFieldChild(Decl, ChildRole::Type);
			const bool IsArithmetic = !HasMacroBindingIn(Syntax, Type) && Syntax.IsBuiltinArithmeticType(Type);
			const bool IsType = Syntax.Is(Decl, Role::TypeDef);
			const ScalarKind TypeKind = ReadTypeKind(Type);
			const std::span<const NodeId> Children =
			Selected == NoNode ? Syntax.GetChildrenOf(Decl) : std::span<const NodeId>(&Selected, 1);
			for(const NodeId Child : Children) {
				if(!Syntax.HasField(Child, ChildRole::Declarator)) continue;
				NodeId Declarator = Child;
				bool IsPtr = false, IsAggregate = false, IsFunctionPtr = false, IsArray = false, HasReference = false;
				while(
					Declarator != NoNode && !Syntax.Is(Declarator, Role::Identifier) && !(IsMember && Syntax.Is(Declarator, Role::FieldName)) &&
					!(IsType && Syntax.Is(Declarator, Role::TypeName))
				) {
					if(Syntax.Is(Declarator, Role::StructuredBindingDeclarator)) {
						for(const NodeId Name : Syntax.GetChildrenOf(Declarator)) if(Syntax.Is(Name, Role::Identifier)) BindUnknown(Name);
						Declarator = NoNode;
						break;
					}
					// 名前へ近い宣言子から実効型を定め，関数への直接のポインターを区別する
					if(Syntax.Is(Declarator, Role::PtrDeclarator)) {
						IsFunctionPtr = IsAggregate && !IsArray;
						IsPtr = true;
						IsAggregate = false;
						IsArray = false;
						HasReference = false;
					} else if(Syntax.Is(Declarator, Role::ArrayDeclarator)) {
						IsPtr = false;
						IsAggregate = true;
						IsArray = true;
						IsFunctionPtr = false;
						HasReference = false;
					} else if(Syntax.Is(Declarator, Role::FunctionDeclarator)) {
						IsPtr = false;
						IsAggregate = true;
						IsFunctionPtr = true;
						IsArray = false;
						HasReference = false;
					} else if(Syntax.Is(Declarator, Role::RefDeclarator)) HasReference = true;
					const NodeId Inner = Syntax.GetFieldChild(Declarator, ChildRole::Declarator);
					Declarator = Inner == NoNode ? Syntax.GetNamedChild(Declarator, 0) : Inner;
				}
				if(Declarator == NoNode) continue;
				// 配列形の仮引数だけをポインターへ調整し，配列への参照は配列の儘にする
				if(IsArray && !HasReference && Syntax.Is(Decl, Role::ParamDecl)) {
					IsPtr = true;
					IsAggregate = false;
				}
				const bool HasMacro = HasMacroBindingIn(Syntax, Type) || HasMacroBindingIn(Syntax, Child);
				// 配列は先頭の要素へのポインターへ変換され，関数の名前は多重定義を確定出来ない
				const ScalarKind Kind = !IsExact || HasMacro ?
				ScalarKind::Unknown :
				IsPtr || IsArray ? ScalarKind::Builtin : IsAggregate ? ScalarKind::Unknown : TypeKind;
				Bind(
					Syntax.GetNode(Declarator).Lexeme,
					IsExact && !IsMember && !IsType && !IsAggregate && !IsFunctionPtr && !HasMacro && (IsPtr || IsArithmetic),
					Kind,
					IsType,
					NoNode
				);
			}
			// 終了
			return;
		};
		// 列挙子の束縛の登録（有効範囲を持つ列挙の列挙子は囲む範囲へ入らない）
		const auto AddEnumerators = [&](const NodeId Spec) -> void {
			// 有効範囲を持たない列挙の指定子の各列挙子の登録
			if(Syntax.Is(Spec, Role::EnumSpecifier) && !Syntax.HasWordChild(Spec, Word::ScopedEnumModifier)) {
				for(const NodeId Item : Syntax.GetChildrenOf(Syntax.GetFieldChild(Spec, ChildRole::Body))) {
					if(Syntax.Is(Item, Role::EnumerationItem)) BindUnknown(Syntax.GetFieldChild(Item, ChildRole::Name));
				}
			}
			// 終了
			return;
		};
		// 宣言子の最も内側の名前（無ければ無）
		const auto GetDeclaredName = [&Syntax](NodeId Declarator) -> NodeId {
			while(
				Declarator != NoNode && !Syntax.Is(Declarator, Role::Identifier) && !Syntax.Is(Declarator, Role::FieldName) &&
				!Syntax.Is(Declarator, Role::QualifiedIdentifier)
			) {
				const NodeId Inner = Syntax.GetFieldChild(Declarator, ChildRole::Declarator);
				Declarator = Inner == NoNode ? Syntax.GetNamedChild(Declarator, 0) : Inner;
			}
			// 名前の返戻
			return Declarator;
		};
		// テンプレートの宣言が囲む宣言（テンプレートでなければ其の儘）
		const auto GetTemplateTarget = [&Syntax](NodeId Node) -> NodeId {
			while(Syntax.Is(Node, Role::TypeParamScope) && Syntax.GetNamedChildCount(Node)) Node = Syntax.GetLastNamedChild(Node);
			// 囲まれた宣言の返戻
			return Node;
		};
		// 宣言子を持たない導入の名前の束縛の登録（有効範囲を正確に表せない位置なら型とメンバーを確定しない）
		const auto Introduce = [&](NodeId Node, const bool IsExact) -> void {
			// テンプレートの宣言の名前は，テンプレートを囲む範囲へ導入する
			Node = GetTemplateTarget(Node);
			if(Syntax.Is(Node, Role::ScopeImport)) {
				// 列挙の全ての名前を取り込む宣言は，其の範囲で外の束縛を不透明にし（列挙子は変更出来ない値で，宣言を作らない），名前空間を取り込むディレクティブは入力の束縛を隠さない
				if(Syntax.HasWordChild(Node, Word::EnumImport)) Obscure(false);
				else if(
					const uint32_t Count = Syntax.GetNamedChildCount(Node); Count && !Core::SyntaxModel::HasChildMatching(
						Syntax,
						Node,
						[&Syntax](const NodeId Child) -> bool {
							// 範囲全体の名前を取り込む語かの返戻
							return Syntax.Is(Child, Role::ImportAllNamesMarker);
						}
					)
				) {
					const NodeId Name = Syntax.GetNamedChild(Node, Count - 1);
					NodeId Last = Name;
					while(Syntax.Is(Last, Role::QualifiedIdentifier)) Last = Syntax.GetFieldChild(Last, ChildRole::Name);
					// 修飾した名前を解決出来れば其の束縛を導入する
					if(
						const std::optional<ScalarBinding> Found = IsExact && Last != Name && IsSimpleName(Last) ? ResolveQualified(Name) : std::nullopt
					) Bind(Syntax.GetNode(Last).Lexeme, Found->IsBuiltin, Found->Kind, Found->IsType, Found->Scope);
					else BindUnknown(Name);
				}
			} else if(Syntax.Is(Node, Role::EnumerationItem)) BindUnknown(Syntax.GetFieldChild(Node, ChildRole::Name));
			else if(Syntax.Is(Node, Role::CaptureInitializer)) BindUnknown(Syntax.GetFieldChild(Node, ChildRole::Left));
			else if(Syntax.Is(Node, Role::NamespaceAliasDef)) BindUnknown(Syntax.GetFieldChild(Node, ChildRole::Name));
			else if(Syntax.Is(Node, Role::NamespaceDef)) {
				// 名前空間は，開き直しを同じ記録へ纏め，直の宣言を記録する範囲の中だけで記録する
				if(const NodeId Name = Syntax.GetFieldChild(Node, ChildRole::Name); IsExact && Record != NoNode && IsSimpleName(Name)) {
					const std::optional<ScalarBinding> Prev = FindMember(Record, Name);
					const NodeId Id = Prev && Syntax.Is(Prev->Scope, Role::NamespaceDef) ? Prev->Scope : Node;
					NamespaceIds.insert_or_assign(Node, Id);
					Bind(Syntax.GetNode(Name).Lexeme, false, ScalarKind::Unknown, false, Id);
				} else BindUnknown(Name);
			} else if(Syntax.Is(Node, Role::AliasDecl)) {
				const NodeId Name = Syntax.GetFieldChild(Node, ChildRole::Name), Descriptor = Syntax.GetFieldChild(Node, ChildRole::Type);
				const NodeId Abstract = Syntax.GetFieldChild(Descriptor, ChildRole::Declarator);
				// 型の別名は，宣言子の無い型の分類か，ポインターの宣言子なら組込型を表す
				if(Syntax.Is(Name, Role::TypeName)) {
					Bind(
						Syntax.GetNode(Name).Lexeme,
						false,
						!IsExact ? ScalarKind::Unknown : Abstract == NoNode ?
						ReadTypeKind(Syntax.GetFieldChild(Descriptor, ChildRole::Type)) :
						Syntax.Is(Abstract, Role::AbstractPtr) && !HasMacroBindingIn(Syntax, Descriptor) ? ScalarKind::Builtin : ScalarKind::Unknown,
						true,
						NoNode
					);
				}
			} else if(Syntax.Is(Node, Role::BareTypeDecl) && !Syntax.Is(Node, Role::TypeDef)) {
				// 本体を持つクラスは，メンバーを本体へ入る時に記録する
				if(
					const NodeId Name = Syntax.GetFieldChild(Node, ChildRole::Name), Body = Syntax.GetFieldChild(Node, ChildRole::Body);
					IsExact && Body != NoNode && Syntax.Is(Name, Role::TypeName)
				) Bind(Syntax.GetNode(Name).Lexeme, false, ScalarKind::Unknown, false, Body);
				else BindUnknown(Name);
				// 名前も宣言子も無い共用体・構造体のメンバーは，囲む範囲の名前として導入する
				for(std::vector<std::pair<NodeId, bool>> Specs{{Node, IsExact}}; !Specs.empty();) {
					const auto [Spec, IsSpecExact] = Specs.back();
					Specs.pop_back();
					if(
						Syntax.GetFieldChild(Spec, ChildRole::Name) != NoNode || Core::SyntaxModel::HasChildMatching(
							Syntax,
							Syntax.GetParentOf(Spec),
							[&Syntax](const NodeId Child) -> bool {
								// 宣言子かの返戻
								return Syntax.HasField(Child, ChildRole::Declarator);
							}
						)
					) continue;
					// 枝の中のメンバーは何れの部分か確かめれない為，型を確定しない
					for(const auto &[Member, IsHidden] : std::vector(ListMembers(Syntax.GetFieldChild(Spec, ChildRole::Body)))) {
						if(Syntax.Is(Member, Role::FieldDef)) {
							AddDecl(Member, NoNode, true, IsSpecExact && !IsHidden);
							if(const NodeId Inner = Syntax.GetFieldChild(Member, ChildRole::Type); Syntax.Is(Inner, Role::BareTypeDecl)) {
								Specs.emplace_back(Inner, IsSpecExact && !IsHidden);
							}
						}
					}
				}
			} else if(Syntax.Is(Node, Role::FunctionDef)) {
				if(
					const NodeId Name = GetDeclaredName(Syntax.GetFieldChild(Node, ChildRole::Declarator));
					!Syntax.Is(Name, Role::QualifiedIdentifier)
				) BindUnknown(Name);
			}
			// 終了
			return;
		};
		// 関数の宣言子・名前の無い関数の宣言子か
		const auto IsFunctionDeclarator = [&Syntax](const NodeId Node) -> bool {
			// 宣言子の種別の返戻
			return Syntax.Is(Node, Role::FunctionDeclarator) || Syntax.Is(Node, Role::AbstractFunction);
		};
		// 修飾した名前を宣言する宣言子か
		const auto IsQualifiedDeclarator = [&](const NodeId Node) -> bool {
			// 宣言の宣言子の最も内側の名前の種別の返戻
			return Syntax.HasField(Node, ChildRole::Declarator) && Syntax.Is(Syntax.GetParentOf(Node), Role::TypedDecl) &&
			Syntax.Is(GetDeclaredName(Node), Role::QualifiedIdentifier);
		};
		// 有効範囲を作る構文か（関数の定義の名前へ至る関数の宣言子は，仮引数を定義の範囲へ導入する為に除く）
		const auto IsScopeNode = [&](const NodeId Node) -> bool {
			// 有効範囲の種別の返戻
			return Syntax.Is(Node, Role::FunctionScope) || Syntax.Is(Node, Role::FunctionDef) || Syntax.Is(Node, Role::ClassBody) ||
			Syntax.Is(Node, Role::CompoundBody) || Syntax.Is(Node, Role::CountedLoop) || Syntax.Is(Node, Role::ForRangeLoop) ||
			Syntax.Is(Node, Role::Conditional) || Syntax.Is(Node, Role::WhileLoop) || Syntax.Is(Node, Role::SwitchStmt) ||
			Syntax.Is(Node, Role::CatchClause) || Syntax.Is(Node, Role::TypeParamScope) ||
			IsFunctionDeclarator(Node) && !DefChain.contains(Node) ||
			Syntax.Is(Node, Role::EnumSpecifier) && Syntax.HasWordChild(Node, Word::ScopedEnumModifier) || IsQualifiedDeclarator(Node);
		};
		// 仮引数の導入名の型を確定出来るか（偽なら囲む範囲で型を確定しない）
		const auto IsExactParam = [&](const NodeId Param) -> bool {
			const NodeId Owner = Syntax.GetParentOf(Syntax.GetParentOf(Param));
			if(IsFunctionDeclarator(Owner)) {
				NodeId Inner = Syntax.GetFieldChild(Owner, ChildRole::Declarator);
				while(Syntax.Is(Inner, Role::NestingDeclarator)) Inner = Syntax.GetNamedChild(Inner, 0);
				// 関数の宣言子の仮引数は，定義の外か，関数の定義の名前を直に持つ場合の返戻
				return !DefChain.contains(Owner) ||
				!IsFunctionDeclarator(Inner) && !Syntax.Is(Inner, Role::PtrDeclarator) && !Syntax.Is(Inner, Role::RefDeclarator) &&
				!Syntax.Is(Inner, Role::ArrayDeclarator);
			}
			// 有効範囲を作る構文とラムダの仮引数かの返戻
			return IsScopeNode(Owner) || Syntax.Is(Syntax.GetParentOf(Owner), Role::FunctionScope);
		};
		// 名前のノードが表す束縛（修飾した名前は解決した位置を積上位置とし，修飾した名前の部品と名前でないノードは無）
		const std::function<std::optional<ScalarBinding>(NodeId)> Find = [&](const NodeId Name) -> std::optional<ScalarBinding> {
			// 修飾した名前の部品の返戻
			if(Syntax.Is(Syntax.GetParentOf(Name), Role::QualifiedIdentifier)) return std::nullopt;
			if(Syntax.Is(Name, Role::QualifiedIdentifier)) {
				std::optional<ScalarBinding> Found = ResolveQualified(Name);
				if(Found) Found->Depth = Undo.size();
				// 修飾した名前の返戻
				return Found;
			}
			// 修飾の無い名前の返戻
			return Syntax.Is(Name, Role::Identifier) ? FindVisible(Syntax.GetNode(Name).Lexeme) : std::nullopt;
		};
		std::vector<Frame> Pending{{Root, false, true, true}};
		while(!Pending.empty()) {
			const Frame Cur = Pending.back();
			Pending.pop_back();
			// 枝の部分の宣言は其の部分の中だけで確かで，部分を離れた後は型を確定しない
			if(Cur.IsBranchEnd) {
				// 部分の中で此の範囲へ束縛した名前だけを型を確定しない束縛とする（内側の部分が済ませた記録は飛ばす）
				const size_t End = Undo.size();
				for(size_t Idx = Cur.Start; Idx < End;) {
					if(const BindingUndo &Entry = Undo[Idx]; Entry.Next) Idx = Entry.Next;
					else {
						if(!Entry.IsMark) Rebinding.push_back(Entry.Name);
						++Idx;
					}
				}
				for(const std::string_view Name : Rebinding) Bind(Name, false, ScalarKind::Unknown, false, NoNode);
				Rebinding.clear();
				if(Cur.Start < End) Undo[Cur.Start].Next = Undo.size();
				continue;
			}
			if(Cur.IsExit) {
				while(Undo.size() > Cur.Start) {
					const BindingUndo &Prev = Undo.back();
					if(Prev.IsMark) LastMark = Prev.Prev->Depth;
					else if(Prev.Prev) Scalars.insert_or_assign(Prev.Name, *Prev.Prev);
					else Scalars.erase(Prev.Name);
					Undo.pop_back();
				}
				ScopeStart = Cur.ScopeStart;
				OpaqueStart = Cur.OpaqueStart;
				DeclStart = Cur.DeclStart;
				Record = Cur.Record;
				Layers.resize(Cur.LayerCount);
				continue;
			}
			const NodeId Node = Cur.Node;
			// 構文エラーは入力に見えない宣言を含み得る為，其の範囲の残りで外の束縛を不透明にし，中の名前を型を確定しない束縛とする
			// マクロの名前の出現は，位置を問わず，展開を確かめれない場合だけ外の束縛を不透明にする（置換列の名前は其の位置以降で型を確定しない）
			// マクロを含む保護された部分木は辿らない為，中の名前を束縛する（ディレクティブの中のマクロの名前は，プログラムの宣言を作れない）
			if(Syntax.Is(Node, Role::Error)) {
				Obscure(false);
				BindNamesIn(Node);
			} else if(!Cur.IsInDirective && !Syntax.Is(Node, Role::PreprocLine)) {
				if(Syntax.GetNode(Node).Facts.Has(ConstraintKind::MacroBinding)) CheckExpansion(Node);
				else if(HasProtectedNormalizationAncestor(Syntax, Node) && HasMacroBindingIn(Syntax, Node)) BindMacrosIn(Node);
			}
			if(HasProtectedNormalizationAncestor(Syntax, Node)) continue;
			const NodeId Parent = Syntax.GetParentOf(Node);
			// 関数の定義の名前へ至る宣言子の記録
			if(Syntax.Is(Node, Role::FunctionDef) || DefChain.contains(Node)) {
				const NodeId Inner = Syntax.GetFieldChild(Node, ChildRole::Declarator);
				if(Inner != NoNode) DefChain.insert(Inner);
				else if(Syntax.GetNamedChildCount(Node)) DefChain.insert(Syntax.GetNamedChild(Node, 0));
			}
			// 関数・型の名前は其の定義を含む範囲へ導入する
			Introduce(Node, Cur.IsExact);
			// 各宣言子の初期化子へ入る前の導入名の登録
			// 範囲反復の導入名は反復対象の評価後，本体へ入る時に登録
			if(Syntax.HasField(Node, ChildRole::Declarator) && (Syntax.Is(Parent, Role::TypedDecl) || Syntax.Is(Parent, Role::TypeDef))) {
				AddDecl(Parent, Node, false, Cur.IsHostExact);
			} else if(Syntax.HasField(Node, ChildRole::Declarator) && Syntax.Is(Parent, Role::ParamDecl)) {
				AddDecl(Parent, Node, false, IsExactParam(Parent));
			} else if(Syntax.HasField(Node, ChildRole::Body) && Syntax.Is(Parent, Role::ForRangeLoop)) AddDecl(Parent, NoNode, false, true);
			const bool IsFunction = Syntax.Is(Node, Role::FunctionScope) || Syntax.Is(Node, Role::FunctionDef), IsScope = IsScopeNode(Node);
			if(IsScope) {
				Pending.push_back({Node, true, false, false, Undo.size(), ScopeStart, OpaqueStart, DeclStart, Record, Layers.size()});
				if(IsFunction || Syntax.Is(Node, Role::ClassBody)) ScopeStart = Undo.size() + 1;
				Record = NoNode;
			}
			// 修飾した名前の定義は，所属のメンバーを全て入力で確かめれれば其のメンバーを先に探し，其の外は所属の範囲の名前が外の名前を隠し得る
			if(
				const NodeId Declared = Syntax.Is(Node, Role::FunctionDef) ?
				GetDeclaredName(Syntax.GetFieldChild(Node, ChildRole::Declarator)) :
				IsQualifiedDeclarator(Node) ? GetDeclaredName(Node) : NoNode;
				Syntax.Is(Declared, Role::QualifiedIdentifier)
			) {
				if(
					const NodeId Name = ResolveScopes(Declared, Scopes); Name != NoNode && std::ranges::all_of(
						Scopes,
						[&](const NodeId Scope) -> bool {
							// メンバーを全て入力で確かめたクラスの本体かの返戻
							return Syntax.Is(Scope, Role::ClassBody) && Members.contains(Scope) && !Tainted.contains(Scope);
						}
					)
				) for(const NodeId Scope : Scopes) Layers.push_back({Scope, Undo.size()});
				else Obscure(true);
			}
			// テンプレートの型の仮引数の名前の登録（値の仮引数は宣言子として登録する）
			if(Syntax.Is(Node, Role::TypeParamScope)) {
				for(const NodeId Param : Syntax.GetChildrenOf(Syntax.GetFieldChild(Node, ChildRole::Params))) {
					if(!Syntax.Is(Param, Role::ParamDecl)) {
						NodeId Name = Syntax.GetFieldChild(Param, ChildRole::Name);
						for(const NodeId Child : Syntax.GetChildrenOf(Param)) if(Name == NoNode && Syntax.Is(Child, Role::TypeName)) Name = Child;
						BindUnknown(Name);
					}
				}
			}
			// 名前空間の本体は，入力の外の同じ名前空間の宣言が外の名前を隠し得る為，外の束縛を不透明にし，直の宣言を記録する
			if(Syntax.Is(Node, Role::ClassBody) && Syntax.Is(Parent, Role::NamespaceDef)) {
				Obscure(true);
				const std::unordered_map<NodeId, NodeId>::const_iterator Id = NamespaceIds.find(Parent);
				Record = Id == NamespaceIds.end() ? NoNode : Id->second;
			}
			// クラスの本体のメンバーは，宣言の位置に依らず本体の全体で可視とし，基底・所属の修飾・メンバーの位置の構文エラーか展開の未確定なマクロを持つクラスのメンバーは外の名前を隠し得る
			if(Syntax.Is(Node, Role::ClassBody) && Syntax.Is(Parent, Role::BareTypeDecl)) {
				if(
					Syntax.Is(Syntax.GetFieldChild(Parent, ChildRole::Name), Role::QualifiedIdentifier) || Core::SyntaxModel::HasChildMatching(
						Syntax,
						Parent,
						[&Syntax](const NodeId Child) -> bool {
							// 基底の列かの返戻
							return Syntax.Is(Child, Role::BindingBaseClause);
						}
					) || Core::SyntaxModel::HasChildMatching(
						Syntax,
						Node,
						[&](const NodeId Member) -> bool {
							// 関数の定義の外のメンバーの位置の構文エラーか展開の未確定なマクロかの返戻
							return !Syntax.Is(GetTemplateTarget(Member), Role::FunctionDef) && (
								Syntax.Is(Member, Role::Error) || Syntax.GetNode(Member).Facts.Has(ConstraintKind::ContainsError) ||
								HasMacroBindingIn(Syntax, Member)
							);
						}
					)
				) {
					Obscure(true);
					Tainted.insert(Node);
				}
				Members.try_emplace(Node);
				Record = Node;
				const size_t Seen = ObscureCount;
				// 枝の中のメンバーは何れの部分か確かめれない為，型を確定しない
				for(const auto &[Member, IsHidden] : std::vector(ListMembers(Node))) {
					const NodeId Decl = GetTemplateTarget(Member);
					if(Syntax.Is(Decl, Role::FieldDef) || Syntax.Is(Decl, Role::TypedDecl) || Syntax.Is(Decl, Role::TypeDef)) {
						AddDecl(Decl, NoNode, true, !IsHidden);
					}
					const NodeId Spec = Syntax.Is(Decl, Role::FieldDef) ? Syntax.GetFieldChild(Decl, ChildRole::Type) : Decl;
					Introduce(Spec, !IsHidden);
					AddEnumerators(Spec);
				}
				// メンバーの導入が外の束縛を不透明にしたクラスは，メンバーを入力で確かめれない
				if(ObscureCount != Seen) Tainted.insert(Node);
				Record = NoNode;
			}
			Visit(Node, Find, std::max(ScopeStart, DeclStart), OpaqueStart);
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Node);
			const bool IsBranch = Syntax.Is(Node, Role::PreprocBranch);
			const bool IsChildExact = IsScope || Node == Root || Cur.IsExact && (
				Syntax.Is(Node, Role::CondParenWrap) || Syntax.Is(Node, Role::CondInitializer) || Syntax.Is(Node, Role::CaseClause) ||
				Syntax.Is(Node, Role::LabeledConstruct) || Syntax.Is(Node, Role::TypedDecl) || Syntax.Is(Node, Role::TypeDef) ||
				Syntax.Is(Node, Role::FieldDef) || IsBranch
			);
			// 枝の部分は，別の部分（最後の子）へ入る前に離れる
			Frame End{Node};
			End.IsBranchEnd = true;
			End.Start = Undo.size();
			const NodeId Alternative = IsBranch ? Syntax.GetFieldChild(Node, ChildRole::Alternative) : NoNode;
			if(IsBranch && Alternative == NoNode) Pending.push_back(End);
			const bool IsDirective = Cur.IsInDirective || Syntax.Is(Node, Role::PreprocLine);
			for(size_t Idx = Children.size(); Idx--;) {
				Pending.push_back({Children[Idx], false, IsChildExact, Cur.IsExact});
				Pending.back().IsInDirective = IsDirective || IsBranch && BodyStructure::IsHeaderField(Syntax, Children[Idx]);
				if(Children[Idx] == Alternative) Pending.push_back(End);
			}
		}
		// 終了
		return;
	}

	/**
	 * 真偽の判定だけに用いる整数の数値リテラルの正規化の一括収集関数（整形仕様 6.2）
	 * 値が `0`，`1` の整数の数値リテラルの内，其の値が格納・受渡を経ずに真偽の判定にだけ届く物を，同じ真偽を表す真偽値リテラルへ揃える
	 * 判定の位置は制御構文・アサーション・例外と変換の指定子・仮定の属性・前処理の条件，値を選ぶ三項の条件，内包表記の絞込，論理否定と，真偽値を返す論理積・論理和の被演算子とし，各位置から１つの式を包む括弧と，三項・被演算子の値を返す論理演算の結果に為り得る被演算子を下へ辿り，判定される値に為り得る式を纏める
	 * 纏まりは，其の式が全て対象か真偽値リテラルで，処理系の制御フローの解析が各対象で整数と真偽値リテラルの何方の値も用いるか何方も用いず，処理系の診断と，型を合わせる三項の真偽値リテラルの変換と受理を変えない場合だけ全ての対象を換える
	 * 直の被演算子だけを読む処理系では，正規化で除く冗長な括弧を越えて位置を判ずる
	 * 多重定義し得る論理否定・論理演算は，被演算子の型が入力の可視な宣言から組込型と確定するか，前処理の条件の中に在る場合だけ判定の位置とする
	 * 辿る式の直の被演算子に括弧の無い代入式が在る纏まりは，言語が其の形を許さず構文木が値の経路を表さない為に換えず，同じ位置の構文エラーを持つ纏まりも換えない
	 * 真偽は言語の意味で入力から確定した値に従い，換える対象は構文順に計画へ加える
	 * 各ノードを判定の位置の探索・纏まりの収集・型の照会で高々１度ずつ辿り，走査ノード数 N，宣言型の照会量 Q，マクロの定義のテキストの総長 D と名前の総テキスト長 B に対し期待値 O(N + Q + D + B)
	 * @param Syntax 構文モデル
	 * @param Plan 書換の計画の格納先
	 * @throws std::bad_alloc 可視名・走査列・型の記録又は計画のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectCondLiteralBatch(const SyntaxModel &Syntax, RewritePlan &Plan) const {
		// 換える対象の判定で共有する記録と作業列
		const SyntaxRules &Rules = Syntax.GetRules();
		std::unordered_map<NodeId, ScalarKind> Kinds;
		std::unordered_set<NodeId> PreprocExprs;
		std::unordered_map<NodeId, bool> Accepted; // 換える対象と其の真偽
		std::vector<NodeId> Pending, Members, Outsides;
		// 真偽値リテラルへ換える値が `0`，`1` の整数の数値リテラルの真偽（換えれなければ未確定）
		const auto ReadUnitTruth = [&Syntax](const NodeId Node) -> ConstantTruth {
			const SyntaxFacts &Facts = Syntax.GetNode(Node).Facts;
			const bool IsTrue = Facts.Truth == ConstantTruth::NumericTrue || Facts.Truth == ConstantTruth::True;
			// リテラルで始まる最も外側の構文（始まりを確定出来なければ，前の演算子の被演算子でもあり得る，整形仕様 5.4）
			NodeId Head = Node;
			while(Syntax.GetPrevSibling(Head) == NoNode && Syntax.GetParentOf(Head) != NoNode) Head = Syntax.GetParentOf(Head);
			// 真偽を確定した値が `0`，`1` の整数の数値リテラルの内，生成先の名前へ解決出来る物の真偽の返戻
			return Syntax.Is(Node, Role::NumLiteral) && Facts.NumericLiteral == NumericLiteralKind::Integer && Facts.HasUnitIntVal &&
			(IsTrue || Facts.Truth == ConstantTruth::NumericFalse || Facts.Truth == ConstantTruth::False) &&
			(IsTrue ? Facts.HasTrueName : Facts.HasFalseName) && !Syntax.HasOpenStart(Head) ?
			IsTrue ? ConstantTruth::True : ConstantTruth::False :
			ConstantTruth::Unknown;
		};
		// 換え得るリテラルの無い構文の終了
		if(
			std::ranges::none_of(
				Syntax.GetNodesWith(Role::NumLiteral),
				[&ReadUnitTruth](const NodeId Node) -> bool {
					// 真偽値リテラルへ換え得るリテラルかの返戻
					return ReadUnitTruth(Node) != ConstantTruth::Unknown;
				}
			)
		) return;
		// 三項の判定
		const auto IsTernary = [&Syntax](const NodeId Node) -> bool {
			// 三項の種別の返戻
			return Syntax.Is(Node, Role::ConditionalExpr) || Syntax.Is(Node, Role::TernaryExpr) ||
			Syntax.Is(Node, Role::ConditionalOperator);
		};
		// 値を選ぶ三項の条件（条件の値を結果に使う省略形と三項以外は無）
		const auto GetTernaryCond = [&Syntax, &IsTernary](const NodeId Node) -> NodeId {
			// 三項でないか省略形の場合の返戻
			if(!IsTernary(Node) || Syntax.GetNamedChildCount(Node) < 3) return NoNode;
			// 条件のフィールドの返戻
			if(const NodeId Cond = Syntax.GetFieldChild(Node, ChildRole::Cond); Cond != NoNode) return Cond;
			for(const NodeId Child : Syntax.GetChildrenOf(Node)) {
				// `else` の前の位置の条件の返戻
				if(Syntax.IsNamed(Child) && Syntax.IsTokenRole(Syntax.GetNextSibling(Child), Role::ElseKeyword)) return Child;
			}
			// 条件を特定出来ない場合の返戻
			return NoNode;
		};
		// 論理積・論理和の判定
		const auto IsLogical = [&Syntax, &Rules](const NodeId Node) -> bool {
			const NodeId Operator = Syntax.GetFieldChild(Node, ChildRole::Operator);
			const std::string_view Spelling = Syntax.GetLexemeOf(Operator);
			// 左右の被演算子を持つ論理積・論理和の演算子かの返戻
			return Operator != NoNode && Syntax.GetFieldChild(Node, ChildRole::Left) != NoNode &&
			Syntax.GetFieldChild(Node, ChildRole::Right) != NoNode &&
			(Spelling == Rules.Operators.LogicalAnd || Spelling == Rules.Operators.LogicalOr || Syntax.IsWord(Operator, Word::LogicalWord));
		};
		// 論理否定の被演算子（論理否定でなければ無）
		const auto GetNegated = [&Syntax, &Rules](const NodeId Node) -> NodeId {
			const NodeId Lead = Syntax.GetChild(Node, 0);
			// 前置の論理否定の唯一の被演算子の返戻
			return Syntax.GetNamedChildCount(Node) == 1 && Lead != NoNode && !Syntax.IsNamed(Lead) &&
			(Syntax.GetLexemeOf(Lead) == Rules.Operators.LogicalNot || Syntax.IsWord(Lead, Word::Negation)) ?
			Syntax.GetNamedChild(Node, 0) :
			NoNode;
		};
		// 括弧の中身の値（括弧でなければ自身，中身が値１つでなければ無）
		const auto GetParenInner = [&Syntax](const NodeId Node) -> NodeId {
			// 括弧以外の返戻
			if(!Syntax.Is(Node, Role::CondParenWrap) && !Syntax.Is(Node, Role::GroupingParen)) return Node;
			// 初期化を伴う条件の値の返戻
			if(const NodeId Val = Syntax.GetFieldChild(Node, ChildRole::Val); Val != NoNode) return Val;
			// 唯一の中身の返戻
			return Syntax.GetNamedChildCount(Node) == 1 ? Syntax.GetNamedChild(Node, 0) : NoNode;
		};
		// 演算子の優先順位（不明なら０）
		const auto GetPrec = [&Rules](const std::string_view Spelling) -> int {
			const std::unordered_map<std::string_view, int>::const_iterator Found = Rules.OperatorPrec.find(Spelling);
			// 優先順位の返戻
			return Found == Rules.OperatorPrec.end() ? 0 : Found->second;
		};
		// 単項の正号・負号の式か
		const auto IsSign = [&Syntax, &Rules](const NodeId Node) -> bool {
			const std::string_view Spelling = Syntax.GetLexemeOf(Syntax.GetFieldChild(Node, ChildRole::Operator));
			// 唯一の被演算子を持つ正号・負号の演算子かの返戻
			return Syntax.GetNamedChildCount(Node) == 1 && (Spelling == Rules.Operators.Plus || Spelling == Rules.Operators.Minus);
		};
		// 被演算子の型の分類の照会（部分木の各ノードを１度だけ求めて記録する）
		const auto ReadKind = [&](const NodeId Root) -> ScalarKind {
			// 結果の型を被演算子から定める式の被演算子の列挙
			const auto GetOperands = [&](const NodeId Node, std::vector<NodeId> &Out) -> void {
				Out.clear();
				if(const NodeId Inner = GetParenInner(Node); Inner != Node) {
					if(Inner != NoNode) Out.push_back(Inner);
				} else if(const NodeId Negated = GetNegated(Node); Negated != NoNode) Out.push_back(Negated);
				else if(const NodeId Cond = GetTernaryCond(Node); Cond != NoNode) {
					for(const NodeId Child : Syntax.GetChildrenOf(Node)) if(Child != Cond && Syntax.IsNamed(Child)) Out.push_back(Child);
				} else if(Syntax.Is(Node, Role::CommaExpr)) {
					for(const NodeId Child : Syntax.GetChildrenOf(Node)) if(Syntax.IsNamed(Child)) Out.push_back(Child);
				} else if(IsSign(Node)) Out.push_back(Syntax.GetNamedChild(Node, 0));
				else if(Syntax.GetFieldChild(Node, ChildRole::Operator) != NoNode) {
					const NodeId Left = Syntax.GetFieldChild(Node, ChildRole::Left), Right = Syntax.GetFieldChild(Node, ChildRole::Right);
					if(Left != NoNode && Right != NoNode) Out.insert(Out.end(), {Left, Right});
				}
				// 終了
				return;
			};
			// 子を先に処理する作業列と被演算子
			std::vector<std::pair<NodeId, bool>> Stack{{Root, false}};
			std::vector<NodeId> Operands;
			while(!Stack.empty()) {
				const auto [Node, IsReady] = Stack.back();
				Stack.pop_back();
				if(Kinds.contains(Node)) continue;
				// 名前の型は走査が其の名前に至った位置で可視な宣言から先に記録し，記録の無い名前は確定しない
				if(Syntax.Is(Node, Role::Identifier) || Syntax.Is(Node, Role::QualifiedIdentifier)) {
					Kinds.emplace(Node, ScalarKind::Unknown);
					continue;
				}
				ScalarKind Kind = ScalarKind::Unknown;
				if(Syntax.Is(Node, Role::NumLiteral)) Kind = ScalarKind::Arithmetic;
				else if(Syntax.IsWord(Node, Word::True) || Syntax.IsWord(Node, Word::False)) Kind = ScalarKind::Builtin;
				else {
					GetOperands(Node, Operands);
					if(!IsReady && !Operands.empty()) {
						Stack.push_back({Node, true});
						for(const NodeId Operand : Operands) if(!Kinds.contains(Operand)) Stack.push_back({Operand, false});
						continue;
					}
					const std::string_view Spelling = Syntax.GetLexemeOf(Syntax.GetFieldChild(Node, ChildRole::Operator));
					const int Prec = GetPrec(Spelling);
					// 被演算子が全て組込型の式の分類
					if(
						Operands.empty() || std::ranges::any_of(
							Operands,
							[&Kinds](const NodeId Operand) -> bool {
								// 型を確定出来ない被演算子かの返戻
								return Kinds.at(Operand) == ScalarKind::Unknown;
							}
						)
					) Kind = ScalarKind::Unknown;
					else if(GetNegated(Node) != NoNode || IsLogical(Node)) Kind = ScalarKind::Builtin;
					else if(IsSign(Node)) {
						Kind = Kinds.at(Operands.front()) == ScalarKind::Arithmetic ? ScalarKind::Arithmetic : ScalarKind::Unknown;
					} else if(Syntax.Is(Node, Role::CommaExpr)) Kind = Kinds.at(Operands.back());
					else if(GetParenInner(Node) != Node || GetTernaryCond(Node) != NoNode) {
						Kind = Kinds.at(Operands.front());
						for(const NodeId Operand : Operands) if(Kinds.at(Operand) != Kind) Kind = ScalarKind::Builtin;
					} else if(
						Prec &&
						(Prec == GetPrec(Rules.Operators.Equal) || Prec == GetPrec(Rules.Operators.Less) || Rules.CmpOperators.contains(Spelling))
					) {
						// 比較の格の演算子は，真偽値を返す等価・大小の比較の外の結果の型を確定しない
						Kind = Spelling == Rules.Operators.Equal || Spelling == Rules.Operators.NotEqual || Spelling == Rules.Operators.Less ||
						Spelling == Rules.Operators.Greater || Spelling == Rules.Operators.LessEqual || Spelling == Rules.Operators.GreaterEqual ?
						ScalarKind::Builtin :
						ScalarKind::Unknown;
					} else {
						// 算術型同士の演算は算術型と為る
						Kind = Kinds.at(Operands.front()) == ScalarKind::Arithmetic && Kinds.at(Operands.back()) == ScalarKind::Arithmetic ?
						ScalarKind::Arithmetic :
						ScalarKind::Builtin;
					}
				}
				Kinds.emplace(Node, Kind);
			}
			// 記録した分類の返戻
			return Kinds.at(Root);
		};
		// 処理系の制御フローの解析が直に置いたリテラルの値だけを用いる位置かの判定
		const auto IsDirectOperand = [&](NodeId Node) -> bool {
			NodeId Up = Syntax.GetParentOf(Node);
			while(Syntax.Is(Up, Role::CondParenWrap) || Syntax.Is(Up, Role::GroupingParen)) {
				Node = Up;
				Up = Syntax.GetParentOf(Up);
			}
			// 文の条件・アサーション・三項の条件・論理積と論理和の被演算子かの返戻
			return Syntax.Is(Up, Role::TruthCondHost) && Syntax.GetFieldChild(Up, ChildRole::Cond) == Node ||
			Syntax.Is(Up, Role::TruthAssertHost) && Syntax.GetNamedChild(Up, 0) == Node || GetTernaryCond(Up) == Node || IsLogical(Up);
		};
		// 多重定義し得る演算の被演算子が組込型と確定するかの判定
		const auto IsBuiltinOperand = [&](const NodeId Operand, const bool IsPreproc) -> bool {
			// 多重定義の無い文法・前処理の条件か，型を確認出来た被演算子かの返戻
			return !Rules.CanOverloadOperators || IsPreproc || ReadKind(Operand) != ScalarKind::Unknown;
		};
		// 判定の位置に届く値の纏まりの収集と，換えれる場合の記録
		const auto CollectGroup = [&](const NodeId Slot, const bool IsPreproc) -> void {
			const NodeId Owner = Syntax.GetParentOf(Slot);
			// ディレクティブの条件は其の行で終わる為，枝の本体の構文エラーを数えず，条件に接する物だけを調べる
			const bool IsDirectiveCond = Syntax.Is(Owner, Role::PreprocNode);
			// 同じ位置に構文エラーを持つ場合の終了
			if(
				IsDirectiveCond && HasErrorNormalizationAncestor(Syntax, Slot) || !IsDirectiveCond && Core::SyntaxModel::HasChildMatching(
					Syntax,
					Owner,
					[&Syntax](const NodeId Child) -> bool {
						// 構文エラーかの返戻
						return Syntax.Is(Child, Role::Error);
					}
				)
			) return;
			Members.clear();
			Outsides.clear();
			Pending.assign(1, Slot);
			while(!Pending.empty()) {
				const NodeId Node = Pending.back();
				Pending.pop_back();
				if(ReadUnitTruth(Node) != ConstantTruth::Unknown) {
					Members.push_back(Node);
					continue;
				}
				const NodeId Inner = GetParenInner(Node);
				const bool IsPath = Inner != Node || IsTernary(Node) || Rules.DoesLogicalReturnOperand && IsLogical(Node);
				// 辿る式の直の被演算子に括弧の無い代入式が在る場合の終了
				if(
					IsPath && Inner == Node && Core::SyntaxModel::HasChildMatching(
						Syntax,
						Node,
						[&Syntax](const NodeId Child) -> bool {
							// 代入式かの返戻
							return Syntax.Is(Child, Role::NamedVal);
						}
					)
				) return;
				// 値が結果と為る括弧の中身・三項の枝・被演算子の値を返す論理演算の被演算子を辿る
				if(Inner != Node) {
					if(Inner != NoNode) Pending.push_back(Inner);
					else Outsides.push_back(Node);
				} else if(IsTernary(Node)) {
					const NodeId Cond = GetTernaryCond(Node);
					const std::span<const NodeId> Children = Syntax.GetChildrenOf(Node);
					for(size_t Idx = Children.size(); Idx--;) if(Children[Idx] != Cond && Syntax.IsNamed(Children[Idx])) {
						Pending.push_back(Children[Idx]);
					}
				} else if(IsPath) {
					Pending.insert(Pending.end(), {Syntax.GetFieldChild(Node, ChildRole::Right), Syntax.GetFieldChild(Node, ChildRole::Left)});
				} else Outsides.push_back(Node);
			}
			// 対象を含まないか，判定される値に為り得る式に対象と真偽値リテラルの外の式を含む場合の終了
			if(
				Members.empty() || std::ranges::any_of(
					Outsides,
					[&](const NodeId Outside) -> bool {
						// 展開の未確定なマクロでない真偽値リテラルの外の式かの返戻
						return !Syntax.IsWord(Outside, Word::True) && !Syntax.IsWord(Outside, Word::False) || HasMacroBindingIn(Syntax, Outside);
					}
				)
			) return;
			// 比較の並びとも読める型引数の端の対象は，比較の被演算子でも在り得る為に換えない
			bool IsLeftEdge = true, IsRightEdge = true;
			for(NodeId At = Slot, Up = Syntax.GetParentOf(Slot); Up != NoNode && (IsLeftEdge || IsRightEdge); Up = Syntax.GetParentOf(Up)) {
				// 確定出来ない並びに達した場合の終了
				if(Syntax.GetNode(Up).Facts.IsAngleAmbiguous) return;
				if(!IsLogical(Up)) break;
				IsLeftEdge = IsLeftEdge && Syntax.GetFieldChild(Up, ChildRole::Left) == At;
				IsRightEdge = IsRightEdge && Syntax.GetFieldChild(Up, ChildRole::Right) == At;
				At = Up;
			}
			bool HasSuffix = false;
			for(const NodeId Member : Members) {
				const NodeId Parent = Syntax.GetParentOf(Member);
				// 未展開のトークン列・引用本文・保護領域の中と，処理系の解析が一方の値だけを用いる対象を含む場合の終了
				if(
					Syntax.GetNode(Member).Facts.TokenSpacing != TokenSpacingMode::None ||
					Parent != NoNode && GetNormalizationBarrierOf(Syntax, Parent).IsQuoted || HasProtectedNormalizationAncestor(Syntax, Member) ||
					Rules.DoesFlowAnalysisUseIntLiteral != Rules.DoesFlowAnalysisUseBoolLiteral &&
					(!Rules.DoesFlowAnalysisReadDirectOperandOnly || IsDirectOperand(Member))
				) return;
				const std::string_view Text = Syntax.GetNode(Member).Lexeme;
				HasSuffix = HasSuffix || std::ranges::any_of(
					Rules.IntegerLiteralSuffixes,
					[Text](const std::string_view Suffix) -> bool {
						// 整数の型接尾辞で終わるかの返戻
						return Text.ends_with(Suffix);
					}
				);
			}
			// 処理系が型接尾辞付の対象だけを診断するか，型を合わせる三項の真偽値リテラルの変換又は受理を変える場合の終了
			// 真偽値リテラルを整数の定数と同じく昇格する文法では，型接尾辞の無い対象と同じ型に為り，真偽値リテラルの変換は変わらない
			if(
				HasSuffix && Rules.DoesDiagnoseSuffixedIntTruth ||
				Rules.DoesConditionalUnifyOperandTypes && !IsPreproc && !Outsides.empty() && (HasSuffix || !Rules.DoesConditionalTreatBoolAsInt)
			) return;
			for(const NodeId Member : Members) Accepted.emplace(Member, ReadUnitTruth(Member) == ConstantTruth::True);
			// 終了
			return;
		};
		// 各名前の型の，其の名前の位置で可視な宣言からの記録（型は，演算子を多重定義し得る文法の判定だけが読む）
		if(Rules.CanOverloadOperators) {
			WalkScalarScopes(
				Syntax,
				[&](
					const NodeId Node,
					const std::function<std::optional<ScalarBinding>(NodeId)> &Find,
					const size_t,
					const size_t OpaqueStart
				) -> void {
					// 展開の未確定なマクロの名前の場合の終了
					if(HasMacroBindingIn(Syntax, Node)) return;
					// 不透明でない値の宣言へ解決し，型を確定出来る名前の記録
					if(
						const std::optional<ScalarBinding> Found = Find(Node);
						Found && Found->Depth >= OpaqueStart && !Found->IsType && Found->Kind != ScalarKind::Unknown
					) Kinds.emplace(Node, Found->Kind);
					// 終了
					return;
				}
			);
		}
		// 判定の位置の値の纏まりの収集と，換える対象の構文順の計画
		WalkNormalizableNodes(
			Syntax,
			[&](const NodeId Node) -> void {
				if(PreprocExprs.contains(Syntax.GetParentOf(Node))) PreprocExprs.insert(Node);
				const bool IsPreproc = PreprocExprs.contains(Node);
				if(Syntax.Is(Node, Role::TruthCondHost)) {
					if(const NodeId Cond = Syntax.GetFieldChild(Node, ChildRole::Cond); Cond != NoNode) {
						const bool IsDirective = Syntax.Is(Node, Role::PreprocNode);
						if(IsDirective) PreprocExprs.insert(Cond);
						CollectGroup(Cond, IsDirective);
					}
				} else if(Syntax.Is(Node, Role::TruthAssertHost) && Syntax.GetNamedChildCount(Node)) {
					CollectGroup(Syntax.GetNamedChild(Node, 0), false);
				} else if(Syntax.Is(Node, Role::ComprehensionFilter)) {
					for(const NodeId Child : Syntax.GetChildrenOf(Node)) if(Syntax.IsNamed(Child)) CollectGroup(Child, IsPreproc);
				} else if(const NodeId Cond = GetTernaryCond(Node); Cond != NoNode) CollectGroup(Cond, IsPreproc);
				else if(const NodeId Negated = GetNegated(Node); Negated != NoNode) {
					if(IsBuiltinOperand(Negated, IsPreproc)) CollectGroup(Negated, IsPreproc);
				} else if(!Rules.DoesLogicalReturnOperand && IsLogical(Node)) {
					const NodeId Left = Syntax.GetFieldChild(Node, ChildRole::Left), Right = Syntax.GetFieldChild(Node, ChildRole::Right);
					if(IsBuiltinOperand(Left, IsPreproc) && IsBuiltinOperand(Right, IsPreproc)) {
						CollectGroup(Left, IsPreproc);
						CollectGroup(Right, IsPreproc);
					}
				} else if(
					const NodeId Callee = Syntax.GetFieldChild(Node, ChildRole::Function), Args = Syntax.GetFieldChild(Node, ChildRole::Args);
					Syntax.Is(Node, Role::CallExpr) && Syntax.IsWord(Callee, Word::StaticAssertion) && !HasMacroBindingIn(Syntax, Callee) &&
					Syntax.GetNamedChildCount(Args)
				) CollectGroup(Syntax.GetNamedChild(Args, 0), false);
				else if(Syntax.Is(Node, Role::Attribute) && Syntax.IsWord(Syntax.GetFieldChild(Node, ChildRole::Name), Word::Assumption)) {
					const NodeId Name = Syntax.GetFieldChild(Node, ChildRole::Name), Args = Syntax.GetNextNamedSibling(Name);
					if(
						!HasMacroBindingIn(Syntax, Name) && Syntax.GetFieldChild(Node, ChildRole::Qualifier) == NoNode &&
						Syntax.GetNamedChildCount(Args)
					) CollectGroup(Syntax.GetNamedChild(Args, 0), false);
				}
				const std::unordered_map<NodeId, bool>::const_iterator Found = Accepted.find(Node);
				// 換える対象でない場合の終了
				if(Found == Accepted.end()) return;
				RewriteStep Literal{RewriteKind::Reshape, Node};
				Literal.EditInserted() = {
					{},
					true,
					{},
					0,
					NoNode,
					std::string(Rules.GetSpelling(Found->second ? Word::True : Word::False)),
					Found->second ? Rules.TrueDef : Rules.FalseDef
				};
				Plan.Steps.push_back(std::move(Literal));
				// 終了
				return;
			}
		);
		// 終了
		return;
	}

	/**
	 * 無条件の反復の正規化の収集関数（整形仕様 6.2）
	 * 節の無い `for(;;)` と，真の条件だけを持つ `for(;true;)` を `while(true)` へ揃える（マクロで真偽値の名前の値を確かめれない位置は `for(;;)` を `while(1)` へ揃える）
	 * Go では真の条件又は空の節を省き，Rust では真の条件の `while` を `loop` へ揃える
	 * 反復の語・丸括弧・真の条件・本体は識別子を保ち，其の間の除くトークンのアンカーは後に残る最初の子の前へ，閉括弧の前の文中のコメントは真の値の後へ移す（整形仕様 8.2）
	 * 本体の後の除くトークンのアンカーは本体の後へ移す（整形仕様 8.2）
	 * 参照するノードと祖先の総数 N，テキストの総長 L に対し O(N + L)
	 * @param Syntax 構文モデル
	 * @param Id ノード
	 * @param Plan 書換の計画の格納先
	 * @throws FormatLimitExceeded 必要な生成部品が無い場合
	 * @throws std::bad_alloc 障壁・生成ノード又は計画のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード又は祖先の番号がノード表に無い場合
	 */
	void SyntaxNormalizer::CollectLoopStep(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 保護された祖先の内側の場合の終了
		if(HasProtectedNormalizationAncestor(Syntax, Id)) return;
		const NodeId Body = Syntax.GetFieldChild(Id, ChildRole::Body);
		const bool HasTrueName = Syntax.GetNode(Id).Facts.HasTrueName;
		const bool HasParenthesizedCond = Syntax.Is(Id, Role::ParenthesizedLoopCond);
		// １つの式を包む括弧の中が真の値の条件か（処理系の制御フローの解析が直に置いたリテラルだけを読む文法では括弧を透過しない）
		const auto IsTrueCond = [&Syntax](NodeId Cond) -> bool {
			if(!Syntax.GetRules().DoesFlowAnalysisReadDirectOperandOnly) while(Syntax.Is(Cond, Role::GroupingParen)) {
				Cond = Syntax.GetNamedChild(Cond, 0);
			}
			// 真偽値の名前が真を表す値かの返戻
			return Cond != NoNode && Syntax.IsWord(Cond, Word::True) && Syntax.GetNode(Cond).Facts.HasTrueName;
		};
		if(Syntax.Is(Id, Role::UnconditionalLoopKeyword)) {
			const NodeId Cond = Syntax.GetFieldChild(Id, ChildRole::Cond);
			NodeId LocalCond = Cond;
			while(Syntax.Is(LocalCond, Role::GroupingParen)) LocalCond = Syntax.GetNamedChild(LocalCond, 0);
			// 真の条件の `while` 以外の終了
			if(
				!Syntax.Is(Id, Role::WhileExpr) || !Syntax.Is(LocalCond, Role::BoolLiteral) || !Syntax.IsWord(LocalCond, Word::True) ||
				Body == NoNode
			) return;
			// ラベルと反復の語と本体を保った `loop` への組直
			RewriteStep Loop{RewriteKind::Reshape, Id};
			Loop.EditInserted() = {{}, true, {}, 0, NoNode, {}, Syntax.GetRules().LoopExprDef};
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
				if(Child == Cond) {
					const AnchorTarget Next{Body, false};
					Plan.Steps.push_back({RewriteKind::Remove, Cond, {}, {Cond, Next, Next, Next}});
					continue;
				}
				if(Syntax.Is(Child, Role::KeywordWhile)) {
					RewriteStep Keyword{RewriteKind::Reshape, Child};
					Keyword.EditInserted() = {std::string(Syntax.GetRules().GetSpelling(Word::Loop))};
					Plan.Steps.push_back(std::move(Keyword));
				}
				Loop.EditInserted().Children.Add({{}, false, {}, Syntax.GetNode(Child).Fields, Child});
			}
			Plan.Steps.push_back(std::move(Loop));
			// 無条件の反復を `loop` へ組み直した場合の終了
			return;
		}
		// `for` 以外の終了
		if(!Syntax.Is(Id, Role::CountedLoop)) return;
		if(HasParenthesizedCond) {
			const NodeId Cond = Syntax.GetFieldChild(Id, ChildRole::Cond), TrueCond = IsTrueCond(Cond) ? Cond : NoNode;
			NodeId Open = NoNode, Close = NoNode;
			const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
			// 見出の丸括弧の範囲を定める
			for(const NodeId Child : Children) {
				if(Syntax.IsTokenRole(Child, Role::OpeningParenToken)) Open = Child;
				if(Syntax.IsTokenRole(Child, Role::ClosingParenToken)) {
					Close = Child;
					break;
				}
				// 初期化・更新又は真以外の条件を持つ `for` の終了
				if(Open != NoNode && Child != TrueCond && Syntax.IsNamed(Child) && !Syntax.Is(Child, Role::EmptyStmt)) return;
			}
			// 見出又は本体の範囲が確定しない場合の終了
			if(Body == NoNode || Open == NoNode || Close == NoNode || Syntax.GetNode(Close).Idx >= Syntax.GetNode(Body).Idx) return;
			const size_t AfterClose = Syntax.GetNode(Close).Idx + 1, BodyIdx = Syntax.GetNode(Body).Idx;
			const std::span<const NodeId> Gap = Children.subspan(AfterClose, BodyIdx - AfterClose);
			// 見出と本体の間にエラー領域を持つ `for` の終了（整形仕様 5.4）
			if(
				std::ranges::any_of(
					Gap,
					[&Syntax](const NodeId Child) -> bool {
						return Syntax.Is(Child, Role::Error);
					}
				)
			) return;
			// コロンで始まる本体の後の子の内，終端語より前の物は本体の続きである
			const std::span<const NodeId> Rest = Children.subspan(BodyIdx + 1);
			const std::span<const NodeId> Tail = Rest.first(
				static_cast<size_t>(
					std::ranges::find_if(
						Rest,
						[&Syntax](const NodeId Child) -> bool {
							return !Syntax.IsNamed(Child);
						}
					) - Rest.begin()
				)
			);
			// 本体の範囲の外に内容を持つ `for` の終了
			if(!Tail.empty() && !Syntax.Is(Body, Role::ColonBody)) return;
			RewriteStep Loop{RewriteKind::Reshape, Id};
			const CanonicalForm *const Form = GetGeneratedFormOf(Syntax, FormOperation::UnconditionalLoop);
			// 無条件の繰返の生成形式を持たない文法の場合の終了
			if(!Form) return;
			// 本体の外の終端語を除く為，コロンで始まる文の並びはブロックとして移す
			if(Syntax.Is(Body, Role::ColonBody)) {
				const CanonicalForm *const Braces = Syntax.GetFormOf(Id, FormOperation::BraceBody);
				if(!Braces) throw FormatLimitExceeded("missing loop body form", FailureReason::FormatterDefect);
				const std::span<const NodeId> Parts = Syntax.GetChildrenOf(Body);
				RewriteStep OpenBrace{RewriteKind::Reshape, Parts.front()}, Block{RewriteKind::Reshape, Body};
				OpenBrace.EditInserted() = FormNode(*Braces, FormPartRole::Open);
				Plan.Steps.push_back(std::move(OpenBrace));
				GeneratedNode &Result = Block.EditInserted();
				Result = FormNode(*Braces, FormPartRole::Block);
				Result.IsNamed = true;
				for(const std::span<const NodeId> Members : {Parts, Tail}) for(const NodeId Part : Members) {
					Result.Children.Add({{}, false, {}, Syntax.GetNode(Part).Fields, Part});
				}
				Result.Children.Add(FormNode(*Braces, FormPartRole::Close));
				Plan.Steps.push_back(std::move(Block));
				// 続きの前のコメントは，元の本体の最後の文に結ぶ（整形仕様 8.5.3）
				if(!Tail.empty() && Parts.size() > 1) {
					const AnchorTarget Before{Body, false}, Last{Parts.back(), true};
					Plan.Steps.push_back({RewriteKind::Retarget, Body, {}, {Body, Before, Last, Last}});
				}
			}
			// 真の条件が無ければ，開括弧の後の区切を真の値へ組み直し，見出のコメントの行先とする
			const NodeId Val = TrueCond == NoNode ? Syntax.GetNextSibling(Open) : TrueCond;
			// 真の条件は其の位置で既に真偽値の名前を使う
			const bool ShouldUseName = HasTrueName || TrueCond != NoNode;
			const FormPartRole ValRole = !Form->GetPartOf(FormPartRole::TrueVal)->IsNamed ?
			FormPartRole::Cond :
			ShouldUseName ? FormPartRole::TrueVal : FormPartRole::IntVal;
			// 残る子（真の値は，真偽値のノードを表す部品として移す）
			const std::array<std::pair<FormPartRole, NodeId>, 5> Kept{
				{
					{FormPartRole::Keyword, Children.front()},
					{FormPartRole::Open, Open},
					{ValRole, Val},
					{FormPartRole::Close, Close},
					{FormPartRole::Body, Body}
				}
			};
			// 閉括弧の前の文中のコメントは，始めから真の条件を持つ反復と同じく真の値の後へ結ぶ（整形仕様 8.2）
			const AnchorTarget After{Tail.empty() ? Body : Tail.back(), true}, AfterVal{Val, true}, BeforeClose{Close, false};
			const AnchorTransfer Closing{Close, BeforeClose, BeforeClose, BeforeClose, AfterVal, AfterVal};
			Plan.Steps.push_back({RewriteKind::Retarget, Close, {}, Closing});
			// 閉括弧と本体の間の子を元の順で本体の直前へ移す
			GeneratedChildren Prefix;
			for(const NodeId Child : Gap) Prefix.Add({{}, false, {}, Syntax.GetNode(Child).Fields, Child});
			// 残らない子の除去
			AnchorTransfer Transfer{NoNode, After, After, After};
			for(size_t Idx = Children.size(); Idx--;) {
				const NodeId Child = Children[Idx];
				if(AfterClose <= Idx && Idx < BodyIdx || BodyIdx < Idx && Idx <= BodyIdx + Tail.size()) continue;
				const AnchorTarget Next{Child, false};
				Transfer.From = Child;
				if(Child == Val && TrueCond == NoNode) {
					RewriteStep Cond{RewriteKind::Reshape, Val};
					Cond.EditInserted() = GeneratedPart(Syntax, *Form, ValRole, {}, ShouldUseName);
					Plan.Steps.push_back(std::move(Cond));
					Plan.Steps.push_back({RewriteKind::Retarget, Val, {}, Transfer});
				} else if(std::ranges::find(Kept, Child, &std::pair<FormPartRole, NodeId>::second) != Kept.end()) {
					Transfer = Child == Close ? Closing : AnchorTransfer{NoNode, Next, Next, Next};
				} else Plan.Steps.push_back({RewriteKind::Remove, Child, {}, Transfer});
			}
			RewriteStep Keyword{RewriteKind::Reshape, Kept.front().second};
			Keyword.EditInserted() = GeneratedPart(Syntax, *Form, FormPartRole::Keyword, {}, ShouldUseName);
			Plan.Steps.push_back(std::move(Keyword));
			Loop.EditInserted() = GeneratedPart(Syntax, *Form, FormPartRole::Result, Kept, ShouldUseName);
			GeneratedChildren &Parts = Loop.EditInserted().Children;
			if(!Prefix.IsEmpty()) Parts.Insert(Parts.GetSize() - 1, std::move(Prefix));
			// `for` と `while` は同じ単一文の本体を持ち，ラッパーの生成形式を引き継ぐ
			Loop.EditInserted().Facts.SetForms(Syntax.GetNode(Id).Facts.GetExtra().Forms);
			// 波括弧を本体の境界とする事実も，同じ本体と共に引き継ぐ
			if(Syntax.GetNode(Id).Facts.Has(ConstraintKind::DetachedElse)) Loop.EditInserted().Facts.Add(ConstraintKind::DetachedElse);
			Plan.Steps.push_back(std::move(Loop));
			// 節を持たない `for` を無条件の反復へ組み直した場合の終了
			return;
		}
		// Go 以外の終了
		if(!Syntax.Is(Id, Role::ClauseOrCondLoop)) return;
		const NodeId Cond = Syntax.GetNamedChild(Id, 0);
		// 節の条件
		const NodeId ClauseCond = Syntax.GetFieldChild(Cond, ChildRole::Cond);
		// 節も条件も持たない `for` と，初期化・更新を持たず条件が無いか真の値の節，又は真の条件以外の終了
		if(
			Cond == Body || !(
				Syntax.Is(Cond, Role::ForClause) && (ClauseCond == NoNode || IsTrueCond(ClauseCond)) &&
				Syntax.GetNamedChildCount(Cond) == (ClauseCond == NoNode ? 0 : 1)
			) && !IsTrueCond(Cond)
		) return;
		const AnchorTarget Keyword{Syntax.GetPrevSibling(Cond), true};
		Plan.Steps.push_back({RewriteKind::Remove, Cond, {}, {Cond, Keyword, Keyword, Keyword}});
		// 終了
		return;
	}

	/**
	 * 後置条件の一括収集関数
	 * 対象選択量 S，共有インデックスの構築量 I と個別判定の総量 Q に対し O(S + I + Q)
	 * @param Syntax 編集前の同じ構文
	 * @param Plan 規則順位・構文順・元の操作順を保つ計画
	 * @throws FormatLimitExceeded 取得・共通前提の確認が失敗した場合
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectStmtBatch(const SyntaxModel &Syntax, RewritePlan &Plan) const {
		// 後置条件の一括収集
		const NodeId Root = Syntax.GetRoot();
		std::unordered_set<NodeId> Selected;
		std::unordered_map<NodeId, NodeId> Scopes;
		for(const NodeId Target : GetCandidates(Syntax, {Role::KeywordBlock})) {
			std::vector<NodeId> Path;
			NodeId Up = Syntax.GetParentOf(Target);
			while(Up != NoNode && !Scopes.contains(Up) && !Syntax.Is(Up, Role::TailValFunction)) {
				Path.push_back(Up);
				Up = Syntax.GetParentOf(Up);
			}
			const NodeId Scope = Up == NoNode ? Root : Scopes.contains(Up) ? Scopes.at(Up) : Up;
			for(const NodeId Ancestor : Path) Scopes.emplace(Ancestor, Scope);
			if(!Selected.insert(Scope).second) continue;
			BuildStmtBindingIdx(Syntax, Scope, &Plan);
		}
		// 終了
		return;
	}

	/**
	 * 終了タグの後へ，文を本体に含む構文の節が続くかの判定関数
	 * 終了タグは文を終える為，其の前に終端を補うと，終了タグの空文が後の節を構文から切り離す
	 * 祖先の数 A に対し O(A)
	 * @param Syntax 構文モデル
	 * @param Id 終了タグの前の文
	 * @return 文の並びの外の構文に，終了タグと後の節が続けば `true`
	 * @throws std::out_of_range 照会するノードの位置が範囲外の場合
	 */
	bool SyntaxNormalizer::HasClauseAfterTag(const SyntaxModel &Syntax, const NodeId Id) {
		// 文で終わる構文の，内側からの探索
		for(NodeId Child = Id; Syntax.GetParentOf(Child) != NoNode; Child = Syntax.GetParentOf(Child)) {
			// 文の並びの要素の返戻
			if(Syntax.IsAny(Syntax.GetParentOf(Child), {Role::AlternateBodyLayout, Role::CaseClause, Role::StmtHost})) return false;
			// 終了タグの後の節の有無の返戻
			if(const NodeId Next = Syntax.GetNextSibling(Child); Next != NoNode) {
				return Syntax.Is(Next, Role::CodeBoundary) && Syntax.GetNextSibling(Next) != NoNode;
			}
		}
		// 後の節の無い文の返戻
		return false;
	}

	/**
	 * 省く並びの除去の手順の生成関数（整形仕様 8.2）
	 * 並びと其の中のトークンに付く行末コメントと文中コメントは，前に残る兄弟の末尾へ，前に兄弟が無ければ独立コメントと同じ行先へ移す
	 * O(1)
	 * @param Syntax 構文モデル
	 * @param Root 除くノード
	 * @param Target 独立コメントの行先
	 * @return 除去の手順
	 * @throws std::out_of_range 照会するノードの位置が範囲外の場合
	 */
	RewriteStep SyntaxNormalizer::RemovalOf(const SyntaxModel &Syntax, const NodeId Root, const AnchorTarget Target) {
		const NodeId Prev = Syntax.GetPrevSibling(Root);
		const AnchorTarget Kept = Prev == NoNode ? Target : AnchorTarget{Prev, true};
		// 独立コメントだけを指定の行先へ移す手順の返戻
		return {RewriteKind::Remove, Root, {}, {Root, Target, Kept, Target, Kept, Kept}};
	}

	/**
	 * 文・メンバーの終端と型本体の区切の収集関数
	 * 子の数 C，境界の数 B，障壁取得・生成・境界移譲の総費用 Q に対し O(C + B + Q)
	 * @param Syntax 構文モデル
	 * @param Id 現在の規則が評価する１ノード又は１所有者
	 * @param Plan 書換の計画の格納先
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectTerminatorNode(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 保護された祖先の内側の場合の終了
		if(HasProtectedNormalizationAncestor(Syntax, Id)) return;
		const std::string Terminator = Generation::GetGeneratedFixed(Syntax, FormOperation::GeneratedLexemes, FormPartRole::Terminator);
		const std::string Separator = Generation::GetGeneratedFixed(Syntax, FormOperation::GeneratedLexemes, FormPartRole::Separator);
		// 区切の挿入と置換の共通操作
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
		std::vector<std::string> Insertions;
		NodeId Removed = NoNode;
		// トークンの挿入の計画の追加
		const auto Insert = [&](const uint32_t Idx, const std::string &Token) -> void {
			// 挿入するトークンの登録
			if(Insertions.empty()) Insertions.resize(Children.size() + 1);
			Insertions[Idx] = Token;
			// 終了
			return;
		};
		// トークンの置換の計画の追加
		const auto Replace = [&](const NodeId Token, const std::string &Text) -> void {
			// トークンの置換計画の追加
			RewriteStep Step{RewriteKind::Reshape, Token};
			Step.EditInserted() = {Text};
			Plan.Steps.push_back(std::move(Step));
			// 終了
			return;
		};
		// 文の終端を欠く文への区切の追加（エラー領域に接する端の経路の文は除き，本体の中のメンバーの区切は端の経路でも調整する）
		if(
			Syntax.Is(Id, Role::TerminatedStmt) && !Syntax.GetNode(Id).Facts.IsErrorBoundaryToken &&
			!Syntax.GetNode(Id).Facts.Has(ConstraintKind::EndsCode) && !Children.empty()
		) {
			const NodeId Last = Syntax.GetLastEdge(Id).Leaf;
			if(!Syntax.IsWord(Last, Word::StmtEnd) && !Syntax.GetNode(Last).Facts.IsErrorBoundaryToken) {
				// 終端の明示後の終了タグの空文が，同じ構文の続きを切る場合の終了
				if(HasClauseAfterTag(Syntax, Id)) return;
				const NodeId Inner = Syntax.GetLastNamedChild(Id);
				// 外部宣言のラッパーでは，区切を所有する内側の宣言を照合する
				const NodeId Stmt = Syntax.Is(Inner, Role::AmbientDecl) ? Syntax.GetLastNamedChild(Inner) : Inner;
				if(
					const bool IsCompleteExport = Syntax.Is(Id, Role::Export) && (
						Syntax.Is(Stmt, Role::TerminatedStmt) || Syntax.IsTokenRole(Last, Role::ClosingBraceToken) && (
							Syntax.Is(Inner, Role::Decl) || Syntax.Is(Inner, Role::AmbientDecl) ||
							Syntax.GetFieldChild(Id, ChildRole::Val) != NoNode && (Syntax.Is(Inner, Role::FunctionExpr) || Syntax.Is(Inner, Role::Class))
						)
					);
					// 名前空間を包む式文は宣言自身に終端を委ね，外部宣言は本体も終端を補う子も無い形だけ終端を補う
					(
						Syntax.Is(Id, Role::AmbientDecl) ?
						!Syntax.Is(Inner, Role::TerminatedStmt) && !Syntax.IsTokenRole(Last, Role::ClosingBraceToken) &&
						!Syntax.Is(Syntax.GetParentOf(Id), Role::Export) :
						!IsCompleteExport && !(Syntax.Is(Inner, Role::Namespace) && Syntax.Is(Id, Role::ExprStmt)) &&
						!((Syntax.Is(Id, Role::Namespace) || Syntax.Is(Inner, Role::Namespace)) && Syntax.IsTokenRole(Last, Role::ClosingBraceToken))
					) && !Syntax.GetNode(Id).Facts.Has(ConstraintKind::ContainsError)
				) {
					RewriteStep End{RewriteKind::Insert, Id};
					End.Idx = static_cast<uint32_t>(Children.size());
					End.EditInserted() = {Terminator};
					Plan.Steps.push_back(std::move(End));
				}
			}
		}
		// 型本体とメンバー本体の区切の調整
		if(Syntax.Is(Id, Role::MemberBody) || Syntax.Is(Id, Role::TypeMemberBody)) {
			const bool IsType = Syntax.Is(Id, Role::TypeMemberBody) && !Syntax.Is(Id, Role::MemberBody);
			const std::span<const SemanticBoundary> Boundaries = Syntax.GetNode(Id).Facts.GetExtra().Boundaries.GetView();
			size_t BoundaryIdx = Boundaries.size();
			bool IsProtectedAfter = false;
			for(uint32_t Idx = static_cast<uint32_t>(Children.size()); Idx--;) {
				const NodeId Child = Children[Idx], Next = Idx + 1 < Children.size() ? Children[Idx + 1] : NoNode;
				const bool HasError = Syntax.Is(Child, Role::Error) || Syntax.Is(Next, Role::Error);
				// 子と境界を逆順に辿り，子の前の保持境界を次の子の後の判定へ渡す
				bool IsProtected = IsProtectedAfter;
				IsProtectedAfter = false;
				while(BoundaryIdx) {
					const SemanticBoundary &Boundary = Boundaries[BoundaryIdx - 1];
					if(Boundary.Before < Idx) break;
					--BoundaryIdx;
					IsProtected |= Boundary.Kind == BoundaryKind::Preserved && (Boundary.Before == Idx || Boundary.Before == Idx + 1);
					IsProtectedAfter |= Boundary.Kind == BoundaryKind::Preserved && Boundary.Before == Idx;
				}
				if(HasError || IsProtected) continue;
				if(IsType) {
					if(Syntax.IsWord(Child, Word::StmtEnd) || Syntax.IsTokenRole(Child, Role::CommaToken)) {
						if(!Idx || !Syntax.Is(Children[Idx - 1], Role::TypeMember)) continue;
						if(Syntax.IsTokenRole(Next, Role::ClosingBraceToken)) {
							const AnchorTarget Prev{Children[Idx - 1], true};
							Removed = Child;
							Plan.Steps.push_back({RewriteKind::Remove, Child, {}, {Child, Prev, Prev, Prev}});
						} else if(Syntax.Is(Next, Role::TypeMember) && Syntax.IsWord(Child, Word::StmtEnd)) Replace(Child, Separator);
					} else if(Syntax.Is(Child, Role::TypeMember) && Syntax.Is(Next, Role::TypeMember)) Insert(Idx + 1, Separator);
				} else if(Syntax.Is(Child, Role::TerminatedMember)) {
					if(Syntax.IsTokenRole(Next, Role::CommaToken)) Replace(Next, Terminator);
					// 読みの分かれる範囲で終わるメンバーは，終わりのトークンが両方の読みで一致しない為に補わない（整形仕様 3.1）
					else if(!Syntax.IsWord(Next, Word::StmtEnd) && !Syntax.DoesEndWithLineComment(Child)) Insert(Idx + 1, Terminator);
				}
			}
		}
		if(!Insertions.empty()) {
			RewriteStep Combined{RewriteKind::RebuildChildren, Id};
			for(size_t Idx = 0; Idx < Insertions.size(); ++Idx) {
				if(!Insertions[Idx].empty()) Combined.EditInserted().Children.Add({Insertions[Idx]});
				if(Idx < Children.size() && Children[Idx] != Removed) {
					const NodeId Child = Children[Idx];
					Combined.EditInserted().Children.Add({{}, false, {}, Syntax.GetNode(Child).Fields, Child});
				}
			}
			Combined.EditInserted().Src = Id;
			Syntax.RemapGeneratedBoundaries(Combined.EditInserted());
			Plan.Steps.push_back(std::move(Combined));
		}
		// 終了
		return;
	}

	/**
	 * 単なる区切の末尾カンマの除去の収集関数（整形仕様 6.2）
	 * 括弧の無い並び・最後の枝の末尾と，閉じ・矢印・文の終端・本体の直前のカンマは要素を区切らない為に除く
	 * 列挙子の並びを終えるトークンの前のカンマも除き，除いたカンマのアンカーは前の要素の後へ移す
	 * 単一要素の組・分割代入・型仮引数を決めるカンマと並びの空の要素のカンマ，CSS の空の代替値のカンマは構文又は値を表す為に保つ（Go の折返に要るカンマは中間表現が出す）
	 * エラー領域に接するカンマは，エラーの前後の境界として保つ（整形仕様 5.4）
	 * 前置の単項の式の実引数の並びは，カンマの無い形が被演算子の括弧と読まれる為，其の括弧へ組み直して括弧の要否の判定へ渡す（整形仕様 6.4.1）
	 * 参照するノードと祖先の総数 N，テキストの総長 L に対し O(N + L)
	 * @param Syntax 構文モデル
	 * @param Id 現在の規則が評価する１ノード
	 * @param Plan 書換の計画の格納先
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectTrailingCommaNode(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// マクロの末尾のカンマも空の実引数を区切る
		if(
			GetNormalizationBarrierOf(Syntax, Id).IsProtected ||
			Syntax.IsAny(Id, {Role::ArgSeq, Role::DeclaratorParams}) && HasMacroBindingIn(Syntax, Syntax.GetPrevSibling(Id)) ||
			Syntax.GetRules().HasTrailingCommaEmptyVal &&
			!Syntax.IsAny(Id, {Role::BareListStmt, Role::KeyedList, Role::MixinParams, Role::TupleLike}) &&
			!Syntax.Is(Syntax.GetParentOf(Id), Role::IncludeStmtNode)
		) return;
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
		// 括弧の無い並びを終端・本体の前迄持つ文か（値のトークンが観測される宣言を除く）
		const bool IsListStmt = Syntax.Is(Id, Role::BareListStmt) && !Syntax.GetNode(Id).Facts.DoesObserveValTokens;
		// 組の型を決める唯一のカンマか
		uint32_t TupleCommas = 0;
		if(
			IsListStmt || Syntax.Is(Id, Role::TupleLike) || Syntax.Is(Id, Role::TupleTypeComma) && (
				Syntax.Is(Id, Role::Subscript) ||
				Syntax.Is(Id, Role::GenericParam) && Syntax.Is(Syntax.GetParentOf(Id), Role::AppliedGenericType) &&
				!Syntax.HasField(Syntax.GetParentOf(Syntax.GetParentOf(Id)), ChildRole::Left)
			)
		) for(const NodeId Child : Children) TupleCommas += Syntax.IsTokenRole(Child, Role::CommaToken);
		// 括弧の無い並びの末尾のカンマの除去
		if(
			Syntax.Is(Id, Role::BareListTrailingComma) && !Children.empty() && Syntax.IsTokenRole(Children.back(), Role::CommaToken) &&
			!Syntax.GetNode(Children.back()).Facts.IsErrorBoundaryToken && (
				Syntax.Is(Id, Role::ExprList) || Syntax.Is(Id, Role::PatternList) || Syntax.Is(Id, Role::LambdaParams) ||
				Syntax.Is(Id, Role::TupleExpr)
			) && (Syntax.GetNamedChildCount(Id) > 1 || Syntax.Is(Id, Role::LambdaParams))
		) {
			const NodeId Comma = Children.back();
			const AnchorTarget Target{Children[Children.size() - 2], true};
			Plan.Steps.push_back({RewriteKind::Remove, Comma, {}, {Comma, Target, Target, Target}});
		}
		// 自身の末尾のカンマの後に，同じ並びの枝が続かないか
		const bool EndsList = Syntax.Is(Id, Role::OwnedTrailingSeparator) && !Syntax.Is(Syntax.GetNextSibling(Id), Role::CaseClause);
		// 型の宣言の単一の型仮引数が，カンマが無ければ乗算の配列長とも読めるか（全ての選択肢が名前で始まる型のポインターの制約）
		const auto CanReadAsLength = [&Syntax, Id] -> bool {
			const NodeId Param = Syntax.GetNamedChild(Id, 0), Constraint = Syntax.GetNamedChild(Param, 1);
			bool HasPointer = false;
			// 型の宣言の１つの名前でない型仮引数の返戻
			if(Syntax.GetFieldChild(Syntax.GetParentOf(Id), ChildRole::Params) != NoNode || Syntax.GetNamedChildCount(Param) != 2) {
				return false;
			}
			for(NodeId Type : Syntax.GetChildrenOf(Constraint)) {
				if(!Syntax.IsNamed(Type)) continue;
				const bool IsFirst = Type == Syntax.GetNamedChild(Constraint, 0);
				for(unsigned char Lead = Syntax.GetFirstChar(Type); Lead == '*' || Lead == '('; Lead = Syntax.GetFirstChar(Type)) {
					HasPointer = HasPointer || IsFirst && Lead == '*';
					Type = Syntax.GetNamedChild(Type, 0);
				}
				// 配列長の式に置けない型の返戻
				if(!Syntax.IsNamed(Syntax.GetFirstEdge(Type).Leaf)) return false;
			}
			// 名前とポインターの型を乗算と読めるかの返戻
			return HasPointer;
		};
		// 単一の要素の後のカンマが構文を決めるか（制約・既定型を持つ型仮引数は，カンマが無くてもタグの開始と紛れない）
		const bool IsSingletonMark = Syntax.Is(Id, Role::SingletonSeparatorHost) && Syntax.GetNamedChildCount(Id) == 1 &&
		(!Syntax.Is(Id, Role::GenericParams) || Syntax.GetNamedChildCount(Syntax.GetNamedChild(Id, 0)) == 1 || CanReadAsLength());
		// 閉じ又は列挙子の並びの終端の前の区切だけのカンマの除去（単一要素の組と並びの空の要素を表すカンマは保持）
		for(uint32_t Idx = 1; Idx + !(IsListStmt || EndsList) < Children.size(); ++Idx) {
			const NodeId Comma = Children[Idx], Next = Idx + 1 < Children.size() ? Children[Idx + 1] : NoNode;
			if(Syntax.IsNamed(Comma) || !Syntax.IsTokenRole(Comma, Role::CommaToken) || Syntax.GetNode(Comma).Facts.IsErrorBoundaryToken) {
				continue;
			}
			const NodeId NextLead = Next == NoNode ? NoNode : Syntax.GetFirstEdge(Next).Leaf;
			if(
				const bool IsClosing = IsListStmt ?
				Next == NoNode || Syntax.IsWord(Next, Word::StmtEnd) || Syntax.Is(Next, Role::Block) :
				Next == NoNode || !Syntax.IsNamed(Next) && Syntax.IsTokenRole(NextLead, Role::ListCloseToken);
				!IsClosing && !Syntax.IsEnumDeclsLeadToken(NextLead) || IsSingletonMark || TupleCommas == 1 && (
					!Syntax.GetRules().DoesSingletonCommaDetermineTuple || Syntax.GetNamedChildCount(Id) == (Syntax.Is(Id, Role::Subscript) ? 2 : 1)
				) || Syntax.IsTokenRole(Children[Idx - 1], Role::CommaToken) ||
				Syntax.IsTokenRole(Children[Idx - 1], Role::OpeningBracketToken) ||
				Syntax.IsTokenRole(Children[Idx - 1], Role::OpeningAngleLead)
			) continue;
			const AnchorTarget Prev{Children[Idx - 1], true};
			Plan.Steps.push_back({RewriteKind::Remove, Comma, {}, {Comma, Prev, Prev, Prev}});
		}
		// 前置の単項の式の実引数の並びに，名前も展開も付かない実引数１つだけが残るか（開括弧・実引数・除くカンマ・閉括弧の４部品）
		const NodeId Arg = Children.size() == 4 ? Children[1] : NoNode;
		if(
			Syntax.Is(Syntax.GetParentOf(Id), Role::KeywordUnary) && Syntax.Is(Arg, Role::Arg) && Syntax.GetChildCount(Arg) == 1 &&
			!Syntax.IsTokenRole(Syntax.GetFirstEdge(Arg).Leaf, Role::SpreadToken)
		) {
			// 実引数のラッパーを除いた値を中身とする括弧への組直
			const NodeId Val = Syntax.GetChild(Arg, 0);
			const AnchorTarget Before{Val, false}, After{Val, true};
			RewriteStep Paren{RewriteKind::Reshape, Id, {}, {NoNode, Before, After, Before}};
			Paren.EditInserted() = {{}, true};
			Paren.EditInserted().Def = Syntax.GetRules().ExprParenDef;
			for(const NodeId Part : {Children.front(), Val, Children.back()}) Paren.EditInserted().Children.Add({{}, false, {}, {}, Part});
			Plan.Steps.push_back(std::move(Paren));
		}
		// 終了
		return;
	}

	/**
	 * 省けない反復末尾の区切１ノードの収集関数
	 * 対象の役割とエラー障壁を此の収集関数で確認する
	 * 対象の子の数 C と障壁取得の費用 A に対し O(C + A)，通常側で変更の無い障壁を共有する照会は期待値 O(1)
	 * @param Syntax 構文モデル
	 * @param Id 役割インデックスから選んだ反復の対象
	 * @param Plan 現在の収集の書換計画
	 * @throws FormatLimitExceeded 固定生成形式が不足した場合
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectLoopTerminatorStep(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 対象外又はエラー障壁が在る場合の終了
		if(HasErrorNormalizationAncestor(Syntax, Id)) return;
		const bool IsEmptyLoop =
		(Syntax.Is(Id, Role::CountedLoop) || Syntax.Is(Id, Role::ForeachStmt)) && Syntax.GetFieldChild(Id, ChildRole::Body) == NoNode;
		bool HasAlternativeEnd = false;
		for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
			HasAlternativeEnd = HasAlternativeEnd || Syntax.Is(Child, Role::AlternativeBodyCloser);
		}
		if(
			(IsEmptyLoop || HasAlternativeEnd) && !Syntax.IsWord(Syntax.GetChild(Id, Syntax.GetChildCount(Id) - 1), Word::StmtEnd) &&
			!HasClauseAfterTag(Syntax, Id)
		) {
			RewriteStep End{RewriteKind::Insert, Id};
			End.Dst = Id;
			End.Idx = Syntax.GetChildCount(Id);
			End.EditInserted() = {Generation::GetGeneratedFixed(Syntax, FormOperation::GeneratedLexemes, FormPartRole::Terminator)};
			Plan.Steps.push_back(std::move(End));
		}
		// 終了
		return;
	}

	/**
	 * 独立した数値トークンの正規化の一括収集関数
	 * 候補選択費用 Q，数値の総トークン長 B と障壁取得費用 A に対し O(Q + B + A)
	 * @param Syntax 現在の構文
	 * @param Plan 独立した数値の書換の格納先
	 * @throws std::bad_alloc 候補・障壁・書換のメモリーを確保出来ない場合
	 * @throws std::length_error 候補・障壁・書換の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectNumBatch(const SyntaxModel &Syntax, RewritePlan &Plan) const {
		// 独立した数値の一括正規化
		// 数値は互いのトークンを読まず，書換で接続・役割・障壁を変えない
		for(const NodeId Num : GetCandidates(Syntax, {Role::NormalizedNum})) CollectNumStep(Syntax, Num, Plan);
		// 終了
		return;
	}

	/**
	 * スタイルのトークン・区切の正規化の収集関数
	 * トークン長 B，子数 C と障壁取得量 A に対し O(B + C + A)
	 * @param Syntax 現在の構文
	 * @param Id 選別済のスタイルの対象
	 * @param Plan 書換の格納先
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectStyleNodeStep(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 保護障壁の内側又はエラー領域の境界のトークンの場合の終了
		if(Syntax.GetNode(Id).Facts.IsErrorBoundaryToken || HasProtectedNormalizationAncestor(Syntax, Id)) return;
		CollectCssStep(Syntax, Id, Plan);
		// 終了
		return;
	}

	/**
	 * 引用文字列１ノードの収集関数
	 * トークンの長さ B と障壁取得の費用 A に対し O(B + A)，通常側で変更の無い障壁を共有する照会は期待値 O(1)
	 * @param Syntax 現在の収集が読む構文
	 * @param Id 対象
	 * @param Plan 現在の計画
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectQuotedNodeStep(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 対象外・エラー領域の境界のトークン又は保護祖先の場合の終了
		if(
			Syntax.GetNode(Id).Facts.DoesPreserveQuoteForm || Syntax.GetNode(Id).Facts.IsErrorBoundaryToken ||
			!Syntax.GetNode(Id).Children.empty() && !Syntax.Is(Id, Role::VerbatimQuotedStr) &&
			Syntax.GetFirstNamedChildWithRole(Id, Role::DeferredLiteralBody) == NoNode || HasProtectedNormalizationAncestor(Syntax, Id)
		) return;
		CollectQuoteStep(Syntax, Id, Plan);
		// 終了
		return;
	}

	/**
	 * 文末のトークンの読違を防ぐラッパーと引数の調整関数（整形仕様 6.2）
	 * 対象の探索・判定・計画の総量 Q に対し O(Q)
	 * @param Syntax 現在の構文
	 * @param Id 選別済の対象
	 * @param Plan 書換の格納先
	 * @throws FormatLimitExceeded 生成形式の確認が失敗する場合
	 * @throws std::bad_alloc 判定又は計画のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectBareNotationNode(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 保護された祖先の内側の場合の終了
		if(HasProtectedNormalizationAncestor(Syntax, Id)) return;
		const NodeId Parent = Syntax.GetParentOf(Id);
		// 文末の読みを使う候補だけ，既存の祖先の共有表から所属を取得する
		// 未取得の祖先数 H に対し O(H)，同じ所属の照会は O(1)
		// @return 同じ本体に後続の文が在る場合 `true`
		// @throws std::bad_alloc 祖先の共有表又は作業列を確保出来ない場合
		// @throws std::length_error 祖先の共有表又は作業列の要素数上限を超える場合
		// @throws std::out_of_range 祖先のノードが表に無い場合
		const auto HasFollowing = [&] -> bool {
			// 後続する文の照会
			const NodeId Stmt = GetParenAncestorOf(Syntax, Id, ParenAncestorKind::BareStatement).Child;
			const NodeId Next = Syntax.GetNextNamedSibling(Stmt);
			// 共有した文の後続（読めない領域は文と見做さない）の有無の返戻
			return Next != NoNode && !Syntax.Is(Next, Role::Error);
		};
		// 範囲が，同じ本体に後続の文が在る文の末尾を占めるかの判定
		const auto EndsFollowedStmt = [&] -> bool {
			// 語の見出の末尾を除き，範囲で終わる文かの返戻
			const ParenAncestorBoundary Stmt = GetParenAncestorOf(Syntax, Id, ParenAncestorKind::BareStatement);
			return HasFollowing() && (Syntax.Is(Stmt.Parent, Role::DelimitedStmtSeq) || !Syntax.Is(Stmt.Parent, Role::KeywordBlock)) &&
			Syntax.GetLastEdge(Stmt.Child).Leaf == Syntax.GetLastEdge(Id).Leaf;
		};
		if(
			Syntax.Is(Id, Role::Range) && !Syntax.IsNamed(Syntax.GetChild(Id, Syntax.GetChildCount(Id) - 1)) &&
			(Syntax.Is(Parent, Role::AssignmentExpr) && HasFollowing() || Syntax.Is(Parent, Role::PatternMembership) || EndsFollowedStmt())
		) {
			RewriteStep Wrap{RewriteKind::Wrap, Id};
			Wrap.EditInserted() = {
				{},
				true,
				{
					{Generation::GetGeneratedFixed(Syntax, FormOperation::GeneratedLexemes, FormPartRole::CallOpen)},
					{{}, false, {}, 0, Id},
					{Generation::GetGeneratedFixed(Syntax, FormOperation::GeneratedLexemes, FormPartRole::CallClose)}
				},
				0,
				NoNode,
				{},
				Syntax.GetRules().ParenthesizedStmtsDef
			};
			// 包んだ範囲の外のアンカーの括弧の外への移動
			Wrap.Transfer.From = Id;
			Plan.Steps.push_back(std::move(Wrap));
		}
		if(Syntax.Is(Id, Role::ArgSeq) && !Syntax.IsTokenRole(Syntax.GetChild(Id, 0), Role::OpeningParenToken)) if(
			const NodeId Last = Syntax.GetNamedChild(Id, Syntax.GetNamedChildCount(Id) - 1);
			HasFollowing() && (
				Syntax.IsWord(Last, Word::BareCapture) || Syntax.GetText(Last).ends_with(
					Generation::GetGeneratedFixed(Syntax, FormOperation::GeneratedLexemes, FormPartRole::ValDelimiter)
				)
			)
		) {
			RewriteStep Close{RewriteKind::Insert, Id};
			Close.Idx = Syntax.GetChildCount(Id);
			Close.EditInserted() = {Generation::GetGeneratedFixed(Syntax, FormOperation::GeneratedLexemes, FormPartRole::CallClose)};
			Plan.Steps.push_back(std::move(Close));
			RewriteStep Open{RewriteKind::Insert, Id};
			Open.Idx = 0;
			Open.EditInserted() = {Generation::GetGeneratedFixed(Syntax, FormOperation::GeneratedLexemes, FormPartRole::CallOpen)};
			Plan.Steps.push_back(std::move(Open));
		}
		const bool IsParams = Syntax.Is(Id, Role::MethodParams) || Syntax.Is(Id, Role::LambdaParams);
		// 受手を持つ呼出かの判定
		if(
			// 被呼出側が受手を持つ呼出かの判定関数
			const auto IsReceiverCall = [&Syntax, Parent] -> bool {
				// 受手の呼出でない事の返戻
				if(!Syntax.Is(Parent, Role::ReceiverCall) || Syntax.GetFieldChild(Parent, ChildRole::Object) == NoNode) return false;
				const NodeId Function = Syntax.GetFieldChild(Parent, ChildRole::Function);
				// 被呼出側が定数名でない事の返戻
				return Function != NoNode && !Syntax.Is(Function, Role::ConstantName);
			}; !Syntax.GetNamedChildCount(Id) &&
			(IsParams || Syntax.Is(Id, Role::ArgSeq) && (Syntax.Is(Parent, Role::YieldVal) || IsReceiverCall()))
		) Plan.Steps.push_back(RemovalOf(Syntax, Id, {Parent, false}));
		else if(IsParams) {
			const bool HasParens = Syntax.IsTokenRole(Syntax.GetChild(Id, 0), Role::OpeningParenToken);
			bool IsSimple = true, HasBareCapture = false;
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) if(Syntax.IsNamed(Child)) {
				IsSimple = IsSimple && Syntax.Is(Child, Role::Identifier);
				HasBareCapture = HasBareCapture || Syntax.IsWord(Child, Word::BareCapture);
			}
			if(Syntax.Is(Id, Role::LambdaParams) && HasParens && IsSimple) {
				const NodeId Open = Syntax.GetChild(Id, 0), Close = Syntax.GetChild(Id, Syntax.GetChildCount(Id) - 1);
				const AnchorTarget Before{Syntax.GetFirstEdge(Syntax.GetNamedChild(Id, 0)).Leaf, false};
				const AnchorTarget After{Syntax.GetLastEdge(Syntax.GetLastNamedChild(Id)).Leaf, true};
				Plan.Steps.push_back({RewriteKind::Remove, Open, {}, {Open, Before, Before, Before}});
				Plan.Steps.push_back({RewriteKind::Remove, Close, {}, {Close, After, After, After}});
			} else if(Syntax.Is(Id, Role::MethodParams) && !HasParens && HasBareCapture) {
				RewriteStep Close{RewriteKind::Insert, Id};
				Close.Idx = Syntax.GetChildCount(Id);
				Close.EditInserted() = {Generation::GetGeneratedFixed(Syntax, FormOperation::GeneratedLexemes, FormPartRole::CallClose)};
				Plan.Steps.push_back(std::move(Close));
				RewriteStep Open{RewriteKind::Insert, Id};
				Open.Idx = 0;
				Open.EditInserted() = {Generation::GetGeneratedFixed(Syntax, FormOperation::GeneratedLexemes, FormPartRole::CallOpen)};
				Plan.Steps.push_back(std::move(Open));
			}
		}
		// 終了
		return;
	}

	/**
	 * 所属を保つ裸の引数の書換の一括収集関数
	 * 空の実引数・仮引数とラッパーの編集は，文の並び・語の本体・後続の文を変えない
	 * 候補の採否は所属と自身の実引数から決まり，別の候補の編集を読む必要が無い
	 * 候補選択費用 Q，候補の子数 C と共有する祖先数 A に対し O(Q + C + A)
	 * @param Syntax 現在の構文
	 * @param Plan 所属を保つ書換の格納先
	 * @throws std::bad_alloc 候補・祖先・計画のメモリーを確保出来ない場合
	 * @throws std::length_error 候補・祖先・計画の要素数上限を超える場合
	 * @throws std::out_of_range 候補又は祖先のノードが表に無い場合
	 */
	void SyntaxNormalizer::CollectBareNotationBatch(const SyntaxModel &Syntax, RewritePlan &Plan) const {
		// 祖先の事実を共有した対象の収集
		// 共通の祖先の障壁・所属と，一括適用の失効走査を共有する
		for(const NodeId Id : GetCandidates(Syntax, {Role::BareArgNotation})) {
			// 個別適用と同じ引用・トークン列の障壁を守る
			if(!Syntax.IsRemovedNode(Id) && Syntax.GetNode(Id).Facts.TokenSpacing == TokenSpacingMode::None) {
				CollectBareNotationNode(Syntax, Id, Plan);
			}
		}
		// 終了
		return;
	}

	/**
	 * 型照会の比較演算子の厳密な形の収集関数（整形仕様 6.2）
	 * 対象の探索・判定・計画の総量 Q に対し O(Q)
	 * @param Syntax 現在の構文
	 * @param Id 選別済の対象
	 * @param Plan 書換の格納先
	 * @throws std::bad_alloc 判定又は計画のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectTypeQueryNode(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 保護された祖先の内側の場合の終了
		if(HasProtectedNormalizationAncestor(Syntax, Id)) return;
		NodeId Left = Syntax.GetFieldChild(Id, ChildRole::Left), Right = Syntax.GetFieldChild(Id, ChildRole::Right);
		while(Syntax.Is(Left, Role::GroupingParen)) Left = Syntax.GetNamedChild(Left, 0);
		while(Syntax.Is(Right, Role::GroupingParen)) Right = Syntax.GetNamedChild(Right, 0);
		const bool IsRightTypeof = Syntax.HasWordChild(Right, Word::TypeQuery);
		const NodeId Operator = Syntax.GetFieldChild(Id, ChildRole::Operator);
		const std::string OperatorText = Syntax.GetText(Operator);
		if(
			const SyntaxRules::OperatorNotation &Operators = Syntax.GetRules().Operators;
			(OperatorText == Operators.Equal || OperatorText == Operators.NotEqual) && (
				Syntax.HasWordChild(Left, Word::TypeQuery) && (IsRightTypeof || Syntax.Is(Right, Role::QuotedStr)) ||
				IsRightTypeof && Syntax.Is(Left, Role::QuotedStr)
			)
		) {
			const std::string Strict(OperatorText == Operators.Equal ? Operators.StrictEqual : Operators.StrictNotEqual);
			RewriteStep Step{RewriteKind::Reshape, Operator};
			Step.EditInserted() = {Strict};
			Plan.Steps.push_back(std::move(Step));
		}
		// 終了
		return;
	}

	/**
	 * １つのインポートの中の名前付の指定子の辞書順の収集関数（整形仕様 6.7）
	 * 波括弧で囲んだ指定子の並びを，言語に依らず大文字・小文字を区別しない名前の昇順に並べ，保護領域を含む並びは並べない
	 * 指定子の数 K と名前の総長 L に対し O(L log K + L)
	 * @param Syntax 現在の構文
	 * @param Id 選別済の対象
	 * @param Plan 書換の格納先
	 * @throws std::bad_alloc 判定又は計画のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectImportOrderNode(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 指定子を波括弧で囲んだ並びでない導入（供給元のパスを持つ組・宣言全体）と，保護された祖先の内側の終了
		if(
			!Syntax.IsTokenRole(Syntax.GetFirstEdge(Id).Leaf, Role::OpeningBraceToken) || HasProtectedNormalizationAncestor(Syntax, Id)
		) return;
		const SyntaxNode &Node = Syntax.GetNode(Id);
		std::vector<NodeId> Names;
		for(const NodeId Child : Node.Children) if(Syntax.IsNamed(Child)) Names.push_back(Child);
		// 並べ替えるインポート名と比較用の綴り
		struct ImportName {
			NodeId Node;
			std::string Name; // 読み込む名前の実際の綴り
			std::string Folded; // 大文字・小文字を区別しない比較用の読み込む名前の綴り
			std::string Whole; // 名前の綴りが同じ場合に比べる指定子全体（種別の語・別名を含む）のトークンの綴り
		};
		std::vector<ImportName> Keys;
		// 比較名を投影した名前は其の綴り，其の他はトークンの綴り
		const auto SpellingOf = [&Syntax](const NodeId Part) -> std::string {
			// 名前の綴りの返戻
			return Syntax.GetNode(Part).Facts.NameIdx ? Syntax.GetCmpName(Part) : Syntax.GetText(Part);
		};
		for(const NodeId Child : Names) {
			// 保護領域であるか保護領域を含む指定子を持つ並びの終了
			if(HasProtectedRegionIn(Syntax, Child)) return;
			const NodeId Alias = Syntax.GetFieldChild(Child, ChildRole::Alias);
			// 読み込む名前（種別の語と別名を除き，最初から最後の名前付の子迄のトークンの綴りを区切無で繋いだパス，子を持たない指定子は其の綴り）
			std::string Spelling, Pending;
			NodeId Last = NoNode;
			for(const NodeId Part : Syntax.GetChildrenOf(Child)) {
				if(Part == Alias) break;
				if(!Syntax.IsNamed(Part)) {
					if(Last != NoNode) Pending += Syntax.GetText(Part);
					continue;
				}
				Spelling += Pending;
				Spelling += SpellingOf(Part);
				Pending.clear();
				Last = Part;
			}
			if(Last == NoNode) Spelling = SpellingOf(Child);
			// ASCII の外の字は Unicode の単純な畳込の対応で，ASCII の字は小文字へ揃える（不正な UTF-8 のバイトは其の儘比べる）
			std::string Folded;
			for(size_t Pos = 0; Pos < Spelling.size();) {
				size_t Next = Pos;
				char32_t Point = 0;
				if(!TextEdit::IsUtf8Decoded(Spelling, Next, Point)) {
					Folded += Spelling[Pos++];
					continue;
				}
				if(Point > 0X7F) { // ASCII の上限は U+007F
					const decltype(UnicodeCaseFolding::Mappings)::const_iterator Found = std::ranges::lower_bound(
						UnicodeCaseFolding::Mappings,
						static_cast<uint64_t>(Point),
						{},
						[](const uint64_t Entry) -> uint64_t {
							// 畳込の対応のキーの返戻
							return Entry >> 21; // 下位２１ビットの畳み込んだコードポイントを除く
						}
					);
					if(Found != UnicodeCaseFolding::Mappings.end() && *Found >> 21 == Point) Point = static_cast<char32_t>(*Found & 0X1FFFFF); // 畳み込んだコードポイントの２１ビットの抽出
				}
				TextEdit::EncodeUtf8(Point, Folded);
				Pos = Next;
			}
			ToLowerAscii(Folded);
			Keys.push_back({Child, std::move(Spelling), std::move(Folded), Syntax.GetText(Child)});
		}
		WorkSort::Stable(
			std::span(Keys),
			[](const ImportName &Left, const ImportName &Right) -> bool {
				// 大文字・小文字を区別しない名前，名前の実際の綴り，指定子全体の綴りの順の返戻
				return std::tie(Left.Folded, Left.Name, Left.Whole) < std::tie(Right.Folded, Right.Name, Right.Whole);
			}
		);
		for(size_t Pos = 0; Pos < Keys.size(); ++Pos) Names[Pos] = Keys[Pos].Node;
		size_t Idx = 0;
		bool IsOrdered = true;
		for(const NodeId Child : Node.Children) if(Syntax.IsNamed(Child)) IsOrdered = IsOrdered && Child == Names[Idx++];
		if(!IsOrdered) {
			RewriteStep Sort{RewriteKind::Reshape, Id};
			Sort.EditInserted() = {{}, true, {}, 0, NoNode, {}, Syntax.GetGenerationPartOf(Id)};
			Sort.EditInserted().Facts = Node.Facts;
			Idx = 0;
			for(const NodeId Child : Node.Children) {
				Sort.EditInserted().Children.Add({{}, false, {}, Syntax.GetNode(Child).Fields, Syntax.IsNamed(Child) ? Names[Idx++] : Child});
			}
			Plan.Steps.push_back(std::move(Sort));
		}
		// 終了
		return;
	}

	/**
	 * 真偽値型の初期値の真偽値の名前への正規化の収集関数（整形仕様 6.2）
	 * C 系の `bool`（C の `_Bool`）の宣言で，素の名前の宣言子の初期値で，投影で値を０又は１と確定した整数（基数に依らない）を `false` / `true` へ揃える
	 * 使用位置で真偽値の名前を解決出来る場合だけ書き換える
	 * 参照するノードと祖先の総数 N，テキストの総長 L に対し O(N + L)
	 * @param Syntax 構文モデル
	 * @param Id ノード
	 * @param Plan 書換の計画の格納先
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectBoolLiteralStep(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 保護された祖先の内側の終了
		if(HasProtectedNormalizationAncestor(Syntax, Id)) return;
		// `bool` 型でない宣言と，束縛を確定出来ない宣言の終了
		if(
			const NodeId Type = Syntax.GetFieldChild(Id, ChildRole::Type);
			!((Syntax.Is(Type, Role::PrimitiveType) || Syntax.Is(Type, Role::TypeName)) && Syntax.IsWord(Type, Word::Boolean)) ||
			HasMacroBindingIn(Syntax, Id)
		) return;
		// 宣言子の実効型と，其の初期値の役割を１度確認する
		std::vector<NodeId> Pending;
		// 宣言子と初期値から値の書換を収集する関数
		const auto Rewrite = [&Syntax, Id, &Pending, &Plan](NodeId Name, const NodeId Val) -> void {
			// 宣言子と初期値の走査
			bool IsArray = false;
			while(Syntax.IsAny(Name, {Role::ArrayDeclarator, Role::ParenthesizedDeclarator})) {
				IsArray |= Syntax.Is(Name, Role::ArrayDeclarator);
				Name = Syntax.GetNamedChild(Name, 0);
			}
			// 間接型又は仮引数でポインターへ調整する配列の場合の終了
			if(
				!Syntax.IsAny(Name, {Role::FieldName, Role::Identifier, Role::QualifiedIdentifier}) &&
				!(Name == NoNode && Syntax.Is(Id, Role::DefaultParam)) || IsArray && Syntax.Is(Id, Role::DefaultParam)
			) return;
			Pending.push_back(Val);
			while(!Pending.empty()) {
				const NodeId Cur = Pending.back();
				Pending.pop_back();
				// パーサーが値を読めなかった初期化子の読飛し
				if(Cur == NoNode) continue;
				if(Syntax.Is(Cur, Role::GroupingParen)) Pending.push_back(Syntax.GetNamedChild(Cur, 0));
				else if(Syntax.Is(Cur, Role::InitializerExpr) || Cur == Val && Syntax.Is(Cur, Role::ArgSeq)) {
					// 子の確認・値の選択・要素数の計数を同じ走査で行う
					const size_t Start = Pending.size();
					NodeId Value = NoNode;
					// スタックへ逆順に積み，書換を構文順に収集する
					for(const NodeId Child : std::views::reverse(Syntax.GetChildrenOf(Cur))) {
						if(!Syntax.IsNamed(Child)) continue;
						if(Syntax.GetNode(Child).Fields & Syntax.GetFieldBit(ChildRole::Val)) {
							// 指示付初期化は値だけを読み，インデックスを初期値へ含めない
							Value = Child;
							Pending.resize(Start);
						}
						if(Value == NoNode || Child == Value) Pending.push_back(Child);
					}
					// スカラーの初期化子列は単一要素だけを受理する
					if(Value == NoNode && !IsArray && Pending.size() - Start != 1) Pending.resize(Start);
				} else {
					const SyntaxFacts &Facts = Syntax.GetNode(Cur).Facts;
					const bool IsTrue = Facts.Truth == ConstantTruth::NumericTrue;
					// 入力で値を０又は１と確定した整数以外と，生成先の名前へ解決出来ない値の除外
					if(
						!Syntax.Is(Cur, Role::NumLiteral) || Facts.NumericLiteral != NumericLiteralKind::Integer || !Facts.HasUnitIntVal ||
						!IsTrue && Facts.Truth != ConstantTruth::NumericFalse || (IsTrue ? !Facts.HasTrueName : !Facts.HasFalseName)
					) continue;
					RewriteStep Literal{RewriteKind::Reshape, Cur};
					Literal.EditInserted() = {
						{},
						true,
						{},
						0,
						NoNode,
						std::string(Syntax.GetRules().GetSpelling(IsTrue ? Word::True : Word::False)),
						IsTrue ? Syntax.GetRules().TrueDef : Syntax.GetRules().FalseDef
					};
					Plan.Steps.push_back(std::move(Literal));
				}
			}
			// 終了
			return;
		};
		// 仮引数の既定値は宣言子の外側で評価する
		if(Syntax.Is(Id, Role::DefaultParam)) {
			NodeId Name = NoNode, Val = NoNode;
			Core::SyntaxModel::ForEachNamedChildOf(
				Syntax,
				Id,
				[&](const NodeId Child) -> void {
					// 名前と初期値のフィールドの収集
					if(Name == NoNode && Syntax.GetNode(Child).Fields & Syntax.GetFieldBit(ChildRole::Declarator)) Name = Child;
					Val = Child;
					// 終了
					return;
				}
			);
			Rewrite(Name, Val);
		} else {
			// メンバーの宣言は宣言子で包まずに初期値を名前の後の子に持つ
			NodeId Prev = NoNode;
			Core::SyntaxModel::ForEachNamedChildOf(
				Syntax,
				Id,
				[&](const NodeId Child) -> void {
					// 初期値付の宣言子の確認
					if(Syntax.Is(Child, Role::InitDeclarator)) {
						NodeId Name = NoNode, Val = NoNode;
						Core::SyntaxModel::ForEachNamedChildOf(
							Syntax,
							Child,
							[&](const NodeId Part) -> void {
								// 宣言子と初期値の識別
								const uint64_t Fields = Syntax.GetNode(Part).Fields;
								if(Name == NoNode && Fields & Syntax.GetFieldBit(ChildRole::Declarator)) Name = Part;
								if(Val == NoNode && Fields & Syntax.GetFieldBit(ChildRole::Val)) Val = Part;
								// 終了
								return;
							}
						);
						Rewrite(Name, Val);
					} else if(Prev != NoNode && Syntax.GetNode(Prev).Fields & Syntax.GetFieldBit(ChildRole::Declarator)) Rewrite(Prev, Child);
					Prev = Child;
					// 終了
					return;
				}
			);
		}
		// 終了
		return;
	}

	/**
	 * 型の後の `const` の型の前への移動の収集関数（整形仕様 6.2）
	 * C 系の宣言で最初の型指定子の後に在る最初の `const` を，其の型指定子の直前へ移す
	 * 型の前の属性・修飾子は動かさず，宣言子の記号へ展開するマクロか指定子・属性と確定しない名前を含む型と，読めない部品を含む宣言は保つ
	 * 参照するノードと祖先の総数 N，テキストの総長 L に対し O(N + L)
	 * @param Syntax 構文モデル
	 * @param Id ノード
	 * @param Plan 書換の計画の格納先
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectConstPosStep(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 保護された祖先の内側と，C 系の宣言以外の終了
		if(HasProtectedNormalizationAncestor(Syntax, Id) || Syntax.GetNode(Id).Facts.Has(ConstraintKind::AmbiguousDecl)) return;
		NodeId Type = NoNode, Qualifier = NoNode, Before = NoNode, After = NoNode, Prev = NoNode;
		bool HasUnreadPart = false; // 宣言の部品にエラー領域が在るか
		Core::SyntaxModel::ForEachNamedChildOf(
			Syntax,
			Id,
			[&](const NodeId Child) -> void {
				// 宣言子の分離で変わらない共有の指定子だけをマクロの束縛の照会対象とする
				HasUnreadPart = HasUnreadPart || Syntax.Is(Child, Role::Error) || (
					Syntax.HasField(Child, ChildRole::Declarator) ?
					Syntax.GetNode(Child).Facts.Has(ConstraintKind::ContainsError) :
					HasMacroBindingIn(Syntax, Child)
				);
				// 移動で隣接するトークンが変わる型指定の直前と `const` の直後の子も控える
				if(Qualifier != NoNode && After == NoNode) After = Child;
				// 型指定の位置の取得
				if(const bool IsTypeSpecifier = Syntax.Is(Child, Role::DeclTypeSpecifier); IsTypeSpecifier && Type == NoNode) {
					Type = Child;
					Before = Prev;
				} else if(
					!IsTypeSpecifier && Syntax.Is(Child, Role::TypeQualifier) && Type != NoNode && Qualifier == NoNode &&
					Syntax.IsWord(Child, Word::ConstQualifier)
				) Qualifier = Child;
				Prev = Child;
				// 終了
				return;
			}
		);
		// 型の後の `const` が無い宣言と，エラーを越えないと型を確定出来ない宣言（整形仕様 5.4）と，前への移動で `const` の適用先が変わる型の終了
		if(Qualifier == NoNode || HasUnreadPart || Syntax.GetNode(Type).Facts.Has(ConstraintKind::DeclaratorMacro)) return;
		// 移動で前後のトークンが変わる位置にエラー領域が在れば，保護境界を保つ為に動かさない（整形仕様 5.4）
		for(NodeId Child = Before == NoNode ? Type : Before; Child != NoNode; Child = Syntax.GetNextNamedSibling(Child)) {
			// 保護領域の境界を変える移動を止める場合の終了
			if(HasProtectedRegionIn(Syntax, Child)) return;
			if(Child == After || After == NoNode && Child == Qualifier) break;
		}
		RewriteStep Move{RewriteKind::Move, Qualifier};
		Move.Dst = Id;
		Move.Idx = Syntax.GetNode(Type).Idx;
		Move.Boundary = BoundaryKind::Spaced;
		Plan.Steps.push_back(std::move(Move));
		// 終了
		return;
	}

	/**
	 * 言語が省略を許す括弧の除去の収集関数（整形仕様 6.2）
	 * 名前１つのラムダの仮引数の括弧（`(x) -> x` → `x -> x`）と，文法が省略を許す空の実引数・仮引数の並びを外す
	 * アノテーション・属性・列挙の定数では，空の実引数を省く（`@A()` → `@A`）
	 * 初期化子を伴う生成では，空の実引数を省く（`new A() { X = 1 }` → `new A { X = 1 }`）
	 * 後置のラムダ・クロージャーだけを渡す呼出では，空の実引数を省く（`f() { }` → `f { }`）
	 * 副のコンストラクターの無い型では，空の主のコンストラクターを省く（`class A()` → `class A`）
	 * C++ のラムダでは，空の仮引数を省く（`[]() { }` → `[] { }`，`[x]() mutable { }` → `[x] mutable { }`）
	 * C / C++ では，空の仮引数の `void` を省く（`f(void)` → `f()`）
	 * 参照するノードと祖先の総数 N，テキストの総長 L に対し O(N + L)
	 * @param Syntax 構文モデル
	 * @param Id ノード
	 * @param Plan 書換の計画の格納先
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectOptionalParenStep(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		// 保護された祖先の内側の場合の終了
		if(HasProtectedNormalizationAncestor(Syntax, Id) || HasMacroBindingIn(Syntax, Id)) return;
		// ノードと其の子孫の除去（子孫を含むアンカーは指定の行先へ移す）
		// エラー領域に接するノードは，エラーの前後の境界として保つ（整形仕様 5.4）
		const auto RemoveSubtree = [&Syntax, &Plan](const NodeId Root, const AnchorTarget Target) -> void {
			// 部分木の除去計画の追加
			if(!Syntax.GetNode(Root).Facts.IsErrorBoundaryToken) Plan.Steps.push_back(RemovalOf(Syntax, Root, Target));
			// 終了
			return;
		};
		// 単一の無名の戻値は型だけを残す（整形仕様 6.4.6）
		if(Syntax.Is(Id, Role::DeclaratorParams) && Syntax.HasField(Id, ChildRole::Result)) {
			const NodeId Param = Syntax.GetNamedChild(Id, 0);
			if(Syntax.GetNamedChildCount(Id) == 1 && Syntax.Is(Param, Role::ParamDecl) && Syntax.GetChildCount(Param) == 1) {
				if(const NodeId Type = Syntax.GetFieldChild(Param, ChildRole::Type); Type != NoNode && !NeedsResultParen(Syntax, Id, Type)) {
					Plan.Steps.push_back({RewriteKind::Unwrap, Id});
					Plan.Steps.push_back({RewriteKind::Unwrap, Param});
				}
			}
			// 終了
			return;
		}
		// インポートの名前の並びは折返時に継続括弧で包む（整形仕様 6.4.1）
		if(Syntax.Is(Id, Role::GroupedImport) && Syntax.Is(Id, Role::BareTuple)) {
			const NodeId First = Syntax.GetFieldChild(Id, ChildRole::Name), Open = Syntax.GetPrevSibling(First);
			const NodeId Close = Syntax.GetChildrenOf(Id).back(), Last = Syntax.GetPrevSibling(Close);
			if(Syntax.Is(Open, Role::OpeningParenToken) && Syntax.Is(Close, Role::ClosingParenToken)) {
				const AnchorTarget Before{First, false};
				RemoveSubtree(Open, Before);
				if(Syntax.Is(Last, Role::CommaToken)) RemoveSubtree(Last, Before);
				RemoveSubtree(Close, Before);
			}
			// 終了
			return;
		}
		// 単一の名前だけの仮引数の括弧の除去
		if(Syntax.Is(Id, Role::ArrowFunction)) {
			const NodeId Params = Syntax.GetFieldChild(Id, ChildRole::Params);
			NodeId Param = Syntax.GetNamedChild(Params, 0);
			if(Syntax.Is(Param, Role::RequiredParam) && Syntax.GetChildCount(Param) == 1) Param = Syntax.GetChild(Param, 0);
			if(
				Syntax.GetChildCount(Params) == 3 && Syntax.Is(Param, Role::Identifier) && // 開括弧・仮引数・閉括弧の３子
				Syntax.GetFieldChild(Id, ChildRole::ReturnType) == NoNode && !Core::SyntaxModel::HasChildMatching(
					Syntax,
					Id,
					[&](const NodeId Child) -> bool {
						return Syntax.Is(Child, Role::TypeParamList);
					}
				)
			) {
				if(Param != Syntax.GetNamedChild(Params, 0)) Plan.Steps.push_back({RewriteKind::Unwrap, Syntax.GetNamedChild(Params, 0)});
				Plan.Steps.push_back({RewriteKind::Unwrap, Params});
			}
			// ラムダの仮引数の省略条件を確認した場合の終了
			return;
		}
		if(
			Syntax.Is(Id, Role::ArgSeq) && Syntax.Is(Id, Role::UnparenthesizedBindingValSlot) &&
			Syntax.Is(Syntax.GetParentOf(Id), Role::CallNode) && Syntax.GetNamedChildCount(Id) == 1
		) {
			NodeId Val = Syntax.GetNamedChild(Id, 0);
			std::vector<NodeId> Wrappers;
			while(Syntax.Is(Val, Role::GroupingParen) && Syntax.GetChildCount(Val) == 3 && Syntax.GetNamedChildCount(Val) == 1) { // 開括弧・内容・閉括弧の３子
				Wrappers.push_back(Val);
				Val = Syntax.GetNamedChild(Val, 0);
			}
			if(Syntax.Is(Val, Role::GeneratorExpr)) {
				Plan.Steps.push_back({RewriteKind::Unwrap, Id});
				for(const NodeId Wrapper : Wrappers) Plan.Steps.push_back({RewriteKind::Unwrap, Wrapper});
				// 生成式の括弧を唯一の実引数の区切として使う場合の終了
				return;
			}
		}
		// 後置の受手と型の解釈を保てる構築式の空の実引数の除去
		if(Syntax.Is(Id, Role::Construction)) {
			const NodeId Args = Syntax.GetFieldChild(Id, ChildRole::Args);
			NodeId Subject = Id, Parent = Syntax.GetParentOf(Id);
			while(Syntax.Is(Parent, Role::GroupingParen)) {
				Subject = Parent;
				Parent = Syntax.GetParentOf(Parent);
			}
			const bool IsReceiver = Syntax.GetNamedChild(Parent, 0) == Subject && (
				Syntax.Is(Parent, Role::PostfixExprHost) || Syntax.Is(Parent, Role::Construction) || Syntax.Is(Parent, Role::NonNullAssertion)
			);
			// 後置のアサーションで終わる被構築の式（外すとアサーションが構築の結果へ掛かる）
			if(
				const bool IsCmp = Syntax.GetFieldChild(Parent, ChildRole::Left) == Subject && Syntax.Is(Parent, Role::BinaryOperation) &&
				Syntax.IsTokenRole(Syntax.GetFieldChild(Parent, ChildRole::Operator), Role::LessThanToken),
				IsAssertedCallee = Syntax.Is(Syntax.GetNamedChild(Id, 0), Role::NonNullAssertion); Syntax.GetChildCount(Args) == 2 &&
				!IsReceiver && !IsCmp && !IsAssertedCallee && !Core::SyntaxModel::HasChildMatching(
					Syntax,
					Id,
					[&](const NodeId Child) -> bool {
						return Syntax.Is(Child, Role::TypeArgList);
					}
				)
			) RemoveSubtree(Args, {Id, true});
			// 構築式の実引数の省略条件を確認した場合の終了
			return;
		}
		// 空の基底型と呼出・生成の実引数の除去
		if(Syntax.Is(Id, Role::OptionalEmptySuperclass)) {
			if(
				const NodeId Args = Syntax.GetFirstNamedChildWithRole(Id, Role::ArgSeq);
				Args != NoNode && !Syntax.GetNamedChildCount(Args)
			) RemoveSubtree(Args, {Id, false});
		}
		if(Syntax.Is(Id, Role::OptionalConstructionArgs)) {
			// 呼出と生成の空の実引数の探索
			NodeId Args = NoNode;
			if(Syntax.Is(Id, Role::FunctionCallExpr) && Syntax.IsWord(Syntax.GetFieldChild(Id, ChildRole::Function), Word::BareCall)) if(
				const NodeId LocalArgs = Syntax.GetFieldChild(Id, ChildRole::Args);
				LocalArgs != NoNode && !Syntax.GetNamedChildCount(LocalArgs) && !Syntax.GetNode(LocalArgs).Facts.IsErrorBoundaryToken
			) {
				// 呼出のラッパーも外す為，独立コメントの行先は残る名前とする
				RemoveSubtree(LocalArgs, {Syntax.GetPrevSibling(LocalArgs), false});
				Plan.Steps.push_back({RewriteKind::Unwrap, Id});
			}
			if(Syntax.Is(Id, Role::Attribute)) Args = Syntax.GetFirstNamedChildWithRole(Id, Role::CallArgs);
			if(Syntax.Is(Id, Role::ObjectCreationExpr)) {
				NodeId Owner = Syntax.GetParentOf(Id), Val = Id;
				while(Syntax.Is(Owner, Role::ValParens)) {
					Val = Owner;
					Owner = Syntax.GetParentOf(Owner);
				}
				if(!Syntax.Is(Owner, Role::ConstructionReceiverHost) || Syntax.GetNamedChild(Owner, 0) != Val) {
					const NodeId Anonymous = Syntax.GetFirstNamedChildWithRole(Id, Role::AnonymousClass);
					Args = Syntax.GetFirstNamedChildWithRole(Anonymous == NoNode ? Id : Anonymous, Role::CallArgs);
				}
			}
			if(Args != NoNode && !Syntax.GetNamedChildCount(Args)) RemoveSubtree(Args, {Id, false});
			if(
				Syntax.Is(Id, Role::ExitStmt) && Syntax.GetChildCount(Id) > 2 &&
				Syntax.IsTokenRole(Syntax.GetChild(Id, 1), Role::OpeningParenToken) &&
				Syntax.IsTokenRole(Syntax.GetChild(Id, 2), Role::ClosingParenToken) &&
				!Syntax.GetNode(Syntax.GetChild(Id, 1)).Facts.IsErrorBoundaryToken &&
				!Syntax.GetNode(Syntax.GetChild(Id, 2)).Facts.IsErrorBoundaryToken
			) {
				// 閉じの行末のコメントも開きを経て前に残る語へ移る様に，後のトークンから除く
				RemoveSubtree(Syntax.GetChild(Id, 2), {Id, false});
				RemoveSubtree(Syntax.GetChild(Id, 1), {Id, false});
			}
		}
		if(Syntax.Is(Id, Role::OptionalLambdaDeclarator)) {
			// 宣言子の空の並びの除去（後置の制約節は並びを要し，並びの直後の属性は除くと並びの前の属性と読まれる為に保つ）
			const NodeId Declarator = Syntax.GetFieldChild(Id, ChildRole::Declarator);
			const NodeId Params = Declarator == NoNode ? NoNode : Syntax.GetFirstNamedChildWithRole(Declarator, Role::DeclaratorParams);
			if(
				Params != NoNode && Syntax.GetChildCount(Params) == 2 &&
				Syntax.IsTokenRole(Syntax.GetChild(Params, 0), Role::OpeningParenToken) &&
				!Syntax.Is(Syntax.GetNextSibling(Params), Role::AttributeDecl) && !Core::SyntaxModel::HasChildMatching(
					Syntax,
					Declarator,
					[&Syntax](const NodeId Child) -> bool {
						// 後置の制約節かの返戻
						return Syntax.Is(Child, Role::DeclaratorConstraint);
					}
				)
			) {
				const NodeId Before = Syntax.GetPrevSibling(Params);
				if(Syntax.GetChildCount(Declarator) == 1) RemoveSubtree(Declarator, {Syntax.GetPrevSibling(Declarator), true});
				else RemoveSubtree(Params, {Before == NoNode ? Syntax.GetPrevSibling(Declarator) : Before, true});
			}
			// ラムダ宣言子の省略条件を確認した場合の終了
			return;
		}
		// C / C++ の空の仮引数の `void`
		if(Syntax.Is(Id, Role::OptionalVoidParam) && Syntax.GetChildCount(Id) == 3) { // 開括弧・`void`・閉括弧の３子
			// 型を確定出来ない宣言子を呼出と同じトークン列へ変えず，並びの後にマクロ置換が介在し得る宣言子は除いた後の読みを確かめれない為に変えない（整形仕様 3.3）
			if(
				Syntax.GetNode(Id).Facts.Has(ConstraintKind::AmbiguousDecl) || Core::SyntaxModel::HasChildMatching(
					Syntax,
					Syntax.GetParentOf(Id),
					[&](const NodeId Child) -> bool {
						// 並びの後のマクロ置換が介在し得る子かの返戻
						return Syntax.IsBefore(Id, Child) && HasMacroBindingIn(Syntax, Child);
					}
				)
			) return;
			if(
				const NodeId Param = Syntax.GetChild(Id, 1);
				Syntax.Is(Param, Role::ParamDecl) && Syntax.GetChildCount(Param) == 1 &&
				Syntax.Is(Syntax.GetChild(Param, 0), Role::PrimitiveType) && Syntax.IsWord(Param, Word::VoidType)
			) RemoveSubtree(Param, {Syntax.GetChild(Id, 0), true});
			// 空の仮引数の `void` の省略条件を確認した場合の終了
			return;
		}
		if(Syntax.Is(Id, Role::LambdaExpr)) {
			// 推論の仮引数と型の無い仮引数の括弧の判定
			const NodeId Params = Syntax.GetFieldChild(Id, ChildRole::Params), Param = Syntax.GetNamedChild(Params, 0);
			if(Syntax.Is(Params, Role::InferredParams)) {
				// 名前１つの推論の仮引数の括弧の除去（子は開括弧・仮引数・閉括弧の３つ）
				if(Syntax.GetChildCount(Params) == 3 && Syntax.Is(Param, Role::Identifier)) Plan.Steps.push_back({RewriteKind::Unwrap, Params});
			} else if(
				Syntax.Is(Params, Role::DeclaratorParams) && Syntax.GetChildCount(Params) == 3 && Syntax.Is(Param, Role::Param) && // 開括弧・仮引数・閉括弧の３子
				Syntax.GetChildCount(Param) == 1 && Syntax.Is(Syntax.GetChild(Param, 0), Role::Identifier) &&
				!Core::SyntaxModel::HasChildMatching(
					Syntax,
					Id,
					[&](const NodeId Child) -> bool {
						// 仮引数の前の修飾以外の名前付の子（属性・戻値の型は括弧の仮引数だけに付く）かの返戻
						return Syntax.IsNamed(Child) && Syntax.IsBefore(Child, Params) && !Syntax.Is(Child, Role::Modifier);
					}
				)
			) {
				// 型・修飾の無い仮引数１つの括弧の除去（名前は暗黙の仮引数に為る）
				Plan.Steps.push_back({RewriteKind::Unwrap, Params});
				Plan.Steps.push_back({RewriteKind::Unwrap, Param});
				const NodeId Name = Syntax.GetChild(Param, 0);
				RewriteStep Implicit{RewriteKind::Reshape, Name};
				Implicit.EditInserted() = {{}, true, {}, 0, NoNode, {}, Syntax.GetRules().ImplicitParamDef};
				// 名前のテキストを子のトークンが持つ形は，其の子も移す
				for(const NodeId Child : Syntax.GetChildrenOf(Name)) {
					Implicit.EditInserted().Children.Add({{}, false, {}, Syntax.GetNode(Child).Fields, Child});
				}
				Plan.Steps.push_back(std::move(Implicit));
			}
			// ラムダの仮引数の括弧の省略条件を確認した場合の終了
			return;
		}
		if(Syntax.Is(Id, Role::LambdaFunctionType)) {
			const NodeId Params = Syntax.GetFirstNamedChildWithRole(Id, Role::LambdaFunctionTypeParams);
			// 名前だけの仮引数の並びか
			bool IsBare =
			Params != NoNode && !Syntax.GetNode(Id).Facts.Has(ConstraintKind::ContainsError) && Syntax.GetChildCount(Id) > 2 &&
			Syntax.IsTokenRole(Syntax.GetChild(Id, 0), Role::OpeningParenToken);
			Core::SyntaxModel::ForEachNamedChildOf(
				Syntax,
				Params,
				[&](const NodeId Param) -> void {
					// 単純な仮引数の確認
					IsBare = IsBare && Syntax.Is(Param, Role::LambdaParam) && Syntax.GetChildCount(Param) == 1 &&
					Syntax.Is(Syntax.GetChild(Param, 0), Role::SimpleName);
					// 終了
					return;
				}
			);
			// 型の無い名前だけのクロージャーの仮引数の括弧の除去（アンカーは仮引数の並びの前後へ，閉じの前の独立コメントは後に続くトークンの前へ移す）
			if(IsBare) {
				const AnchorTarget Before{Params, false}, After{Params, true};
				const NodeId Open = Syntax.GetChild(Id, 0), Close = Syntax.GetNextSibling(Params);
				Plan.Steps.push_back({RewriteKind::Remove, Open, {}, {Open, Before, Before, Before}});
				Plan.Steps.push_back(
					{RewriteKind::Remove, Close, {}, {Close, Syntax.GetBoundaryAfter(Close, After), After, After, After, After}}
				);
			}
			// 裸のクロージャー仮引数の括弧の省略条件を確認した場合の終了
			return;
		}
		// 実引数の括弧の無い呼出は，後に続く別のクロージャーを受け取れない為，結果へクロージャーを渡す呼出かの判定
		const auto HasNextClosure = [&](const NodeId Call) -> bool {
			const NodeId Next = Syntax.GetNextSibling(Call);
			// 結果を呼び，クロージャーだけを渡す接尾辞が続くかの返戻
			return Syntax.Is(Syntax.GetParentOf(Call), Role::CallExpr) && Syntax.Is(Next, Role::CallSuffix) &&
			Syntax.Is(Syntax.GetNamedChild(Next, 0), Role::LambdaLiteral);
		};
		// 末尾のクロージャーを別の接尾辞で渡す呼出の空の実引数（被呼出側が呼出なら結付を保ち，クロージャーの前に後置の `?` を挟めば呼出の結果の呼出である）
		if(Syntax.Is(Id, Role::CallSuffix) && Syntax.GetNamedChildCount(Id) == 1) if(
			const NodeId Args = Syntax.GetNamedChild(Id, 0),
			Call = Syntax.GetParentOf(Id),
			Outer = Syntax.GetParentOf(Call),
			Trailing = Syntax.GetLastNamedChild(Outer);
			Syntax.Is(Args, Role::ValArgs) && Syntax.GetChildCount(Args) == 2 && Syntax.Is(Call, Role::CallExpr) &&
			Syntax.Is(Outer, Role::CallExpr) && Syntax.GetNextSibling(Call) == Trailing && Syntax.Is(Trailing, Role::CallSuffix) &&
			Syntax.Is(Syntax.GetNamedChild(Trailing, 0), Role::LambdaLiteral) &&
			!Syntax.Is(Syntax.GetNamedChild(Call, 0), Role::CallExpr) && Syntax.GetChildCount(Call) == 2 && !HasNextClosure(Outer) &&
			!Syntax.GetNode(Outer).Facts.Has(ConstraintKind::ContainsError)
		) {
			// 空の実引数の接尾辞の除去と，被呼出側だけに為る呼出ラッパーの除去
			const AnchorTarget Target{Syntax.GetNamedChild(Call, 0), true};
			for(const NodeId Removed : {Id, Args, Syntax.GetChild(Args, 0), Syntax.GetChild(Args, 1)}) {
				Plan.Steps.push_back({RewriteKind::Remove, Removed, {}, {Removed, Target, Target, Target}});
			}
			Plan.Steps.push_back({RewriteKind::Unwrap, Call});
			// 後置クロージャーの空の実引数を除いた場合の終了
			return;
		}
		// アノテーション・列挙の定数の実引数のフィールドから，省略候補の並びを選ぶ
		// アノテーションでは，コンストラクター呼出の実引数も候補とする
		NodeId List = Syntax.Is(Id, Role::OptionalAnnotationArgs) ? Syntax.GetFieldChild(Id, ChildRole::Args) : NoNode;
		const bool IsInvocation = Syntax.Is(Id, Role::ConstructorInvocation);
		if(IsInvocation) {
			const NodeId Host = Syntax.GetParentOf(Id);
			// アノテーション以外の呼出の終了
			if(!Syntax.Is(Host, Role::Annotation)) return;
			NodeId Part = Id;
			while(Part != NoNode && Syntax.GetNextSibling(Part) == NoNode) Part = Syntax.GetParentOf(Part);
			const NodeId After = Syntax.GetFirstEdge(Syntax.GetNextSibling(Part)).Leaf;
			const NodeId Inside = Syntax.GetFirstEdge(Syntax.GetNextSibling(After)).Leaf;
			// 省くと，処理系が後の括弧（束縛の語で始まる分解の宣言の物を除く）を実引数，後の感嘆符を型の一部と読む並びの保持
			if(
				Syntax.IsTokenRole(After, Role::OpeningParenToken) && !Syntax.Is(Syntax.GetParentOf(Host), Role::TypeModifiers) &&
				!Syntax.IsWord(Inside, Word::ImmutableBinding) && !Syntax.IsWord(Inside, Word::ReassignableBinding) ||
				Syntax.IsTokenRole(After, Role::ExclamationToken)
			) return;
			List = Syntax.GetFirstNamedChildWithRole(Id, Role::ValArgs);
		} else if(Syntax.Is(Id, Role::Attribute)) List = Syntax.GetFirstNamedChildWithRole(Id, Role::AttributeArgList);
		// 初期化子を伴う生成
		else if(Syntax.Is(Id, Role::ObjectCreationExpr) && Syntax.GetFirstNamedChildWithRole(Id, Role::InitializerExpr) != NoNode) {
			List = Syntax.GetFirstNamedChildWithRole(Id, Role::ArgSeq);
		// 列挙の項目又は後置のラムダ・クロージャーを持つ呼出の接尾辞の実引数の選択
		// 被呼出側が呼出の場合は結付の保持
		} else if(
			Syntax.Is(Id, Role::CallSuffix) && (
				Syntax.GetFirstNamedChildWithRole(Id, Role::AnnotatedLambda) != NoNode ||
				Syntax.GetFirstNamedChildWithRole(Id, Role::LambdaLiteral) != NoNode
			) && !Syntax.Is(Syntax.GetNamedChild(Syntax.GetParentOf(Id), 0), Role::CallExpr) && !HasNextClosure(Syntax.GetParentOf(Id)) ||
			Syntax.Is(Id, Role::EnumEntry)
		) List = Syntax.GetFirstNamedChildWithRole(Id, Role::ValArgs);
		// 副のコンストラクターの無い型の主のコンストラクター
		else if(Syntax.Is(Id, Role::ClassDecl)) {
			NodeId Body = Syntax.GetFirstNamedChildWithRole(Id, Role::ClassMembers);
			if(Body == NoNode) Body = Syntax.GetFirstNamedChildWithRole(Id, Role::EnumerationBody);
			if(Syntax.GetFirstNamedChildWithRole(Body, Role::SecondaryConstructor) == NoNode) {
				List = Syntax.GetFirstNamedChildWithRole(Id, Role::PrimaryConstructor);
			}
		}
		// 並びを持つ構文（接尾辞とコンストラクター呼出は其の親）
		const NodeId Owner = IsInvocation || Syntax.Is(Id, Role::CallSuffix) ? Syntax.GetParentOf(Id) : Id;
		// 開閉の括弧だけの並び以外と，並びを持つ構文が読めない入力を含み構造を確定出来ない物，並びがエラー領域に接する物の終了（整形仕様 5.4）
		if(
			Syntax.GetChildCount(List) != 2 || !Syntax.IsTokenRole(Syntax.GetChild(List, 0), Role::OpeningParenToken) ||
			Syntax.GetNode(Owner).Facts.Has(ConstraintKind::ContainsError) || Syntax.GetNode(List).Facts.IsErrorBoundaryToken
		) return;
		// 空の並びの除去（アンカーは前の兄弟の後，前の兄弟が無ければ後の兄弟の前へ，独立コメントは後に続くトークンの前へ移す）
		const NodeId Prev = Syntax.GetPrevSibling(List);
		const AnchorTarget Target = Prev != NoNode ? AnchorTarget{Prev, true} : AnchorTarget{Syntax.GetNextSibling(List), false};
		const AnchorTarget Boundary = Syntax.GetBoundaryAfter(Syntax.GetLastEdge(List).Leaf, Target);
		// 空の実引数の省略に依って文法上の種別も変わる形式
		if(const CanonicalForm *const Form = Syntax.GetFormOf(Id, FormOperation::OmitEmptyArgs); Form && Form->CanOmitEmptyArgs(true)) {
			RewriteStep Step{RewriteKind::Reshape, Id};
			Step.Transfer = {List, Boundary, Target, Target, Target, Target};
			Step.EditInserted().Def = *Form->GetPartOf(FormPartRole::Result);
			Step.EditInserted().IsNamed = Step.EditInserted().Def.IsNamed;
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) if(Child != List) {
				Step.EditInserted().Children.Add({{}, false, {}, Syntax.IsNamed(Child) ? Syntax.GetFieldBit(ChildRole::Name) : 0, Child});
			}
			Plan.Steps.push_back(std::move(Step));
			// 空の実引数を省いて組み直した場合の終了
			return;
		}
		Plan.Steps.push_back({RewriteKind::Remove, List, {}, {List, Boundary, Target, Target, Target, Target}});
		for(const NodeId Token : Syntax.GetChildrenOf(List)) {
			Plan.Steps.push_back({RewriteKind::Remove, Token, {}, {Token, Boundary, Target, Target, Target, Target}});
		}
		// 空の実引数を除いたコンストラクター呼出は型だけを残す為，余分なラッパーも除く
		if(IsInvocation) Plan.Steps.push_back({RewriteKind::Unwrap, Id});
		// 終了
		return;
	}

	/**
	 * 空の文・宣言と改行が代替するセミコロンの除去の収集関数
	 * 参照するノードと祖先の総数 N，テキストの総長 L に対し O(N + L)
	 * @param Syntax 構文モデル
	 * @param Id 現在の規則が評価する１ノード又は１所有者
	 * @param Plan 書換の計画の格納先
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 */
	void SyntaxNormalizer::CollectSeparatorNode(const SyntaxModel &Syntax, const NodeId Id, RewritePlan &Plan) const {
		const NormalizationBarrier &Barrier = GetNormalizationBarrierOf(Syntax, Id);
		// 空文と改行で代える区切は，同じ所有者の子列から１度で除く
		// エラーの祖先の内側の場合の終了（エラーに接する端のトークンは，下で子毎に保つ，整形仕様 5.4）
		if(Barrier.HasError) return;
		const bool CanReplaceTerminators = Syntax.Is(Id, Role::OptionalSemicolonHost);
		// 本体のフィールドを並びの文毎に持つ構文（`switch` の節と，終端語で閉じる代替の本体記法）か
		const bool IsBodySeq = Syntax.Is(Id, Role::CaseClause) || Syntax.HasTokenRoleChild(Id, Role::AlternativeBodyCloser);
		const bool CanRemoveEmpty = (IsBodySeq || !Syntax.Is(Id, Role::BodyOwner)) && !Syntax.Is(Id, Role::EmptyStmt) && (
			IsBodySeq || Syntax.Is(Id, Role::DeclSeq) || Syntax.Is(Id, Role::StmtHost) || Syntax.Is(Id, Role::EmptyStmtContainer) ||
			Syntax.Is(Id, Role::RequiredStmtSeq) || Syntax.Is(Id, Role::DelimitedStmtSeq)
		);
		// 必須の本体・見出だけを持つ所有者の場合の終了
		if(!CanReplaceTerminators && !CanRemoveEmpty) return;
		const bool IsInlineCode = Barrier.DoesRequireInlineCode;
		const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
		// 原文を保つ境界と除ける区切の判定
		std::vector<bool> IsRemoved(Children.size()), IsPreserved(Children.size() + 1);
		for(const SemanticBoundary &Boundary : Syntax.GetNode(Id).Facts.GetExtra().Boundaries.GetView()) {
			if(Boundary.Kind == BoundaryKind::Preserved && Boundary.Before < IsPreserved.size()) IsPreserved[Boundary.Before] = true;
		}
		const NodeId Parent = Syntax.GetParentOf(Id);
		const CanonicalForm *const BodyForm = Syntax.GetFormOf(Parent, FormOperation::BraceBody);
		// 波括弧を外せる制御本体では，最終形の本体に為る空文を１個残す（`;` が文でなく文の区切の文法では，空の波括弧が最終形の為に残さない）
		const bool IsControlBody =
		!Syntax.GetRules().CanOmitTrailingSemicolon && Syntax.IsBracedBody(Id) && BodyForm && BodyForm->CanWrapBody(false) && (
			Syntax.HasField(Id, ChildRole::Alternative) || Syntax.HasField(Id, ChildRole::Body) ||
			Syntax.HasField(Id, ChildRole::Consequence) || Syntax.Is(Parent, Role::ElseClause) || Syntax.Is(Parent, Role::Labeled)
		);
		// 文の式では，末尾の空文が直前の式の値を捨てる
		size_t ValueDiscardingEmpty = std::numeric_limits<size_t>::max();
		if(Syntax.Is(Id, Role::CompoundBody) && Syntax.Is(Parent, Role::ValParens)) for(size_t Idx = Children.size(); Idx--;) {
			const NodeId Child = Children[Idx];
			if(!Syntax.IsNamed(Child) || Syntax.Is(Child, Role::Comment)) continue;
			if(Syntax.Is(Child, Role::EmptyStmt)) ValueDiscardingEmpty = Idx;
			else {
				NodeId Statement = Child;
				while(Syntax.Is(Statement, Role::Labeled) || Syntax.Is(Statement, Role::RequiredStmtSeq)) {
					Statement = Syntax.GetLastNamedChild(Statement);
				}
				if(!Syntax.Is(Statement, Role::ExprStmt)) ValueDiscardingEmpty = std::numeric_limits<size_t>::max();
				break;
			}
		}
		const bool RequiresStmt = Syntax.Is(Id, Role::RequiredStmtSeq) || IsControlBody;
		bool HasRequiredStmt = false;
		size_t RequiredEmpty = std::numeric_limits<size_t>::max();
		// 文字列だけの式の文を指示文と読む並びの先頭か（指示文でない子に達する迄）
		bool IsInPrologue = Syntax.GetRules().HasDirectivePrologue && (
			Parent == NoNode ||
			Syntax.HasField(Id, ChildRole::Body) && (Syntax.Is(Parent, Role::FunctionScope) || Syntax.Is(Parent, Role::NamespaceLike))
		);
		// 文字列だけの式の文かの判定
		const auto IsStrStmt = [&Syntax](const NodeId Stmt) -> bool {
			// 式の文の最初の子が文字列かの返戻
			return Syntax.Is(Stmt, Role::ExprStmt) && Syntax.Is(Syntax.GetChild(Stmt, 0), Role::QuotedStr);
		};
		for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
			const NodeId Child = Children[Idx];
			const bool IsEmpty = Syntax.Is(Child, Role::EmptyStmt);
			// 後の文字列だけの式の文を指示文と読ませない空文か
			const bool IsPrologueEnd = IsInPrologue && IsEmpty && Idx + 1 < Children.size() && IsStrStmt(Children[Idx + 1]);
			IsInPrologue =
			IsInPrologue && !IsPrologueEnd && (IsEmpty || !Syntax.IsNamed(Child) || Syntax.Is(Child, Role::Comment) || IsStrStmt(Child));
			// 除くと後の文の読みが変わる空文（制御構文・`else`・ラベルの本体と，指示文の並びを終える物）か（整形仕様 2.1，6.2）
			// 語で閉じる節では，`else` の後の `;` も文の区切で，本体に為らない
			const bool IsRequired =
			Syntax.HasField(Child, ChildRole::Alternative) || !IsBodySeq && Syntax.HasField(Child, ChildRole::Body) ||
			Syntax.HasField(Child, ChildRole::Consequence) || Syntax.HasField(Child, ChildRole::Cond) ||
			Syntax.HasField(Child, ChildRole::Initializer) || IsPrologueEnd || Idx && (
				!Syntax.Is(Id, Role::KeywordSection) && Syntax.Is(Children[Idx - 1], Role::ElseKeyword) ||
				Syntax.Is(Children[Idx - 1], Role::NamedLabelStmt)
			);
			// 本体の所有者の `;` は，本体と `else` の間の物だけが区切で，見出・`else` に続く物は空の本体である
			const bool IsSeparator = IsEmpty ?
			CanRemoveEmpty && !IsRequired && Idx != ValueDiscardingEmpty :
			CanReplaceTerminators && Syntax.IsTokenRole(Child, Role::StmtTerminatorToken) && !Syntax.IsNamed(Child) &&
			(!Syntax.Is(Id, Role::BodyOwner) || Idx && Syntax.HasField(Children[Idx - 1], ChildRole::Consequence));
			const bool IsProtected = Syntax.GetNode(Child).Facts.IsErrorBoundaryToken || IsPreserved[Idx] || IsPreserved[Idx + 1] ||
			Idx && Syntax.IsErrorFragment(Children[Idx - 1]) || Idx + 1 < Children.size() && Syntax.IsErrorFragment(Children[Idx + 1]) ||
			IsEmpty && Idx && Syntax.Is(Child, Role::AttachedEmptyStmt) &&
			(Syntax.Is(Children[Idx - 1], Role::ExprStmt) || Syntax.Is(Children[Idx - 1], Role::MacroCall)) &&
			!Syntax.HasLastTokenRole(Children[Idx - 1], Role::StmtTerminatorToken);
			IsRemoved[Idx] = IsSeparator && !IsProtected;
			if(RequiresStmt) {
				if(IsEmpty && IsRemoved[Idx]) RequiredEmpty = Idx;
				else if(Syntax.IsNamed(Child) && !Syntax.Is(Child, Role::AttributeDecl) && !Syntax.HasField(Child, ChildRole::Val)) {
					HasRequiredStmt = true;
				}
			}
		}
		// 他に対象の文が無いラベル・属性では，空文を１個だけ残す
		if(RequiresStmt && !HasRequiredStmt && RequiredEmpty != std::numeric_limits<size_t>::max()) IsRemoved[RequiredEmpty] = false;
		// 字を持たない空の文かの判定（区切の字を投影しない文法の物は，保つ境界に接して残っても出力の位置を持たない）
		const auto IsTextless = [&Syntax](const NodeId Child) -> bool {
			// 子も字も無い空の文かの返戻
			return Syntax.Is(Child, Role::EmptyStmt) && !Syntax.GetChildCount(Child) && Syntax.GetNode(Child).Lexeme.empty();
		};
		// 除去後に続く，出力の位置を持つ子と空の文の並びの判定
		std::vector<NodeId> Following(Children.size(), NoNode);
		NodeId NextKept = NoNode, NextPlaced = NoNode;
		for(size_t Idx = Children.size(); Idx--;) {
			Following[Idx] = NextPlaced;
			if(IsRemoved[Idx]) continue;
			NextKept = Children[Idx];
			if(!IsTextless(NextKept)) NextPlaced = NextKept;
		}
		const bool IsOptionalList = Parent != NoNode && (
			Syntax.Is(Parent, Role::LexicalBlock) || Syntax.Is(Parent, Role::ExprCase) || Syntax.Is(Parent, Role::DefaultCase) ||
			Syntax.Is(Parent, Role::TypeCase) || Syntax.Is(Parent, Role::CommunicationCase)
		);
		const bool ShouldRemoveWholeList =
		Syntax.Is(Id, Role::PlainStmtSeq) && !Children.empty() && NextKept == NoNode && IsOptionalList;
		// 並びの全体を除く時の行先は，節では見出を終える区切の後，ブロックでは空に畳む本体の中とする（整形仕様 8.2）
		const AnchorTarget EmptyList = ShouldRemoveWholeList && !Syntax.Is(Parent, Role::LexicalBlock) ?
		AnchorTarget{Syntax.GetPrevSibling(Id), true} :
		AnchorTarget{Parent, false, true};
		// 子が全て除かれる並びは出力を持たない為，並びも除き，並びと子のアンカーを並びの後に続く境界（並びが最後の子なら祖先の後の兄弟）へ移す（整形仕様 8.2）
		// 規則の適用中は構文の順の後続のインデックスが無い為，祖先を遡って求める
		const auto GetNextOutside = [&] -> NodeId {
			// 後に字の有る兄弟を持つ最も内側の祖先迄の遡行（欠けた終端は出力位置を持たない）
			NodeId Next = NoNode;
			for(NodeId Up = Id; Up != NoNode && Next == NoNode; Up = Syntax.GetParentOf(Up)) {
				Next = Syntax.GetNextSibling(Up);
				while(Next != NoNode && !Syntax.GetChildCount(Next) && Syntax.GetNode(Next).Lexeme.empty()) Next = Syntax.GetNextSibling(Next);
			}
			// 並びの後に続く境界の返戻
			return Next;
		};
		const NodeId After = NextKept == NoNode ? GetNextOutside() : NoNode;
		const AnchorTarget Outside = After == NoNode ? AnchorTarget{Id, false} : AnchorTarget{After, false};
		// 残る子を行先とする区切の除去
		RewriteStep Step{RewriteKind::RemoveSiblings, Id};
		// 内容の無い条件付前処理の枝とコロンで始まる本体の終端（最後の空文の後に，並びの中のトークンが無い物の行先，整形仕様 8.1.1，8.2）
		const bool HasOutsideEnd =
		!IsRemoved.empty() && IsRemoved.back() && (Syntax.Is(Id, Role::PreprocBranch) || Syntax.Is(Id, Role::ColonBody));
		const NodeId BranchEnd = HasOutsideEnd ? GetNextOutside() : NoNode;
		// 残る直前・最初の子と，前で終わる最後の文（文の区切は前の文に含め，開き・見出・地の文の後は無い）と，名前付の子が残るか
		NodeId PrevKept = NoNode, FirstKept = NoNode, PrevStmt = NoNode;
		bool HasNamedKept = false;
		for(uint32_t Idx = 0; Idx < Children.size(); ++Idx) {
			const NodeId Child = Children[Idx];
			if(
				!IsRemoved[Idx] && !IsTextless(Child) ||
				!Syntax.Is(Child, Role::EmptyStmt) && IsInlineCode && PrevKept != NoNode && !Syntax.IsWord(PrevKept, Word::StmtEnd) &&
				Following[Idx] != NoNode && !Syntax.IsTokenRole(Following[Idx], Role::ClosingBracketLead)
			) {
				// ディレクティブの行を終える改行は，コメントを結ぶ出力の位置を持たない
				if(Syntax.GetNode(Child).Lexeme == "\n") continue;
				if(FirstKept == NoNode) FirstKept = Child;
				HasNamedKept = HasNamedKept || Syntax.IsNamed(Child);
				PrevKept = Child;
				if(!Syntax.IsTokenRole(Child, Role::StmtTerminatorToken)) {
					const bool IsStmt = Syntax.IsNamed(Child) && !Syntax.Is(Child, Role::CodeBoundary) && !Syntax.Is(Child, Role::CodeOpener) &&
					!BodyStructure::IsHeaderField(Syntax, Child);
					PrevStmt = IsStmt ? Child : NoNode;
				}
				continue;
			}
			// 終端語は文の並びの外に在り，並びの最後の空文の境界は残る最後の文の後へ移す（整形仕様 8.1.1，8.2）
			const bool IsAfterLastStmt = Syntax.IsTokenRole(Following[Idx], Role::AlternativeBodyCloser) && Syntax.IsNamed(PrevKept);
			const AnchorTarget Dst =
			ShouldRemoveWholeList ? EmptyList : Syntax.Is(Child, Role::EmptyStmt) && Following[Idx] != NoNode && !IsAfterLastStmt ?
			AnchorTarget{Following[Idx], false} :
			PrevKept != NoNode ? AnchorTarget{PrevKept, true} : Following[Idx] != NoNode ? AnchorTarget{Following[Idx], false} : Outside;
			// 残る前の子が在れば，行末のコメントは其の末尾へ，後に閉じ又は地の文だけが残る文中のコメントは前の文の末尾へ移し，其の他の文中のコメントは後続の側へ移す（整形仕様 8.1.1，8.2）
			const bool IsAtEnd =
			PrevStmt != NoNode && (Syntax.IsTokenRole(Following[Idx], Role::CloserToken) || Syntax.Is(Following[Idx], Role::CodeBoundary));
			const bool IsBranchOnly = PrevStmt == NoNode && Following[Idx] == NoNode && BranchEnd != NoNode;
			const AnchorTarget Boundary = IsBranchOnly ? AnchorTarget{BranchEnd, false} : Dst;
			const AnchorTarget Inline = IsAtEnd ? AnchorTarget{PrevStmt, true} : Boundary;
			const AnchorTransfer Transfer{
				Child,
				Boundary,
				Syntax.IsNamed(PrevKept) ? AnchorTarget{PrevKept, true} : Dst,
				Dst,
				Inline,
				Inline
			};
			// 残す字の無い空の文も，コメントは除く空の文と同じ行先へ移す（整形仕様 5.4，8.2）
			if(IsRemoved[Idx]) Step.EditExtra().RemovedSiblings.push_back(Transfer);
			else Plan.Steps.push_back({RewriteKind::Retarget, Child, {}, Transfer});
		}
		if(!Step.GetExtra().RemovedSiblings.empty()) {
			Plan.Steps.push_back(std::move(Step));
			if(After != NoNode && !ShouldRemoveWholeList) {
				Plan.Steps.push_back({RewriteKind::Remove, Id, {}, {Id, Outside, Outside, Outside}});
			} else if(!HasNamedKept && FirstKept != NoNode && FirstKept != Children.front() && !ShouldRemoveWholeList) {
				// 先頭から内容を除き閉じの語等のトークンだけが残る並びは，並びの前の境界を残る最初のトークンの前へ移す（整形仕様 8.1.1，8.2）
				const AnchorTarget Head{FirstKept, false};
				Plan.Steps.push_back({RewriteKind::Retarget, Id, {}, {Id, Head, {Id, true}, Head}});
			}
		}
		if(ShouldRemoveWholeList) Plan.Steps.push_back({RewriteKind::Remove, Id, {}, {Id, EmptyList, EmptyList, EmptyList}});
		// 終了
		return;
	}

	/**
	 * 正規化と比較テストで共有する変更不能な規則表の取得関数
	 * 固定の文法の部品又は規則の表に対し O(1)
	 * @return 名前・対象の役割・収集処理を実行順に並べた固定の規則表
	 * @throws std::bad_alloc 規則表の初期化でメモリーを確保出来ない場合
	 * @throws std::length_error 規則表の初期化で要素数上限を超える場合
	 */
	const std::vector<SyntaxNormalizer::RuleDescriptor> &SyntaxNormalizer::GetRules() {
		// 正規化と比較テストで共有する変更不能な規則表の取得
		static const std::vector<RuleDescriptor> Rules{
			{"Separator", {Role::OptionalSemicolonHost}, {Role::EmptyStmt}, NodeCollectEntry(&SyntaxNormalizer::CollectSeparatorNode)},
			{"ExplicitReturn", {Role::ExplicitResultFunction}, {}, NodeCollectEntry(&SyntaxNormalizer::CollectExplicitReturnNode), true},
			{"TailReturn", {Role::TailValFunction}, {}, NodeCollectEntry(&SyntaxNormalizer::CollectTailReturnNode)},
			{"Increment", {Role::PrefixableIncrement}, {}, RootCollectEntry(&SyntaxNormalizer::CollectIncrementBatch)},
			{"CondLiteral", {Role::NumLiteral}, {}, RootCollectEntry(&SyntaxNormalizer::CollectCondLiteralBatch)},
			{
				"Loop",
				{Role::ClauseOrCondLoop, Role::CountedLoop, Role::UnconditionalLoopKeyword},
				{},
				NodeCollectEntry(&SyntaxNormalizer::CollectLoopStep)
			},
			// 文を条件の前へ移せるかは，終端の無い範囲を括弧で閉じた後のトークンで決まる
			{"BareNotation", {Role::BareArgNotation}, {}, RootCollectEntry(&SyntaxNormalizer::CollectBareNotationBatch)},
			{"StatementForms", {Role::KeywordBlock}, {}, RootCollectEntry(&SyntaxNormalizer::CollectStmtBatch)},
			{
				"Terminator",
				{Role::MemberBody, Role::TerminatedStmt, Role::TypeMemberBody},
				{},
				NodeCollectEntry(&SyntaxNormalizer::CollectTerminatorNode)
			},
			{
				"TrailingComma",
				{Role::BareListTrailingComma},
				{Role::CommaToken},
				NodeCollectEntry(&SyntaxNormalizer::CollectTrailingCommaNode)
			},
			{"LoopTerminator", {Role::OptionalLoopTerminator}, {}, NodeCollectEntry(&SyntaxNormalizer::CollectLoopTerminatorStep)},
			{"Number", {Role::NormalizedNum}, {}, RootCollectEntry(&SyntaxNormalizer::CollectNumBatch)},
			{"Style", {Role::StyleLexeme}, {}, NodeCollectEntry(&SyntaxNormalizer::CollectStyleNodeStep)},
			{"Quote", {Role::NormalizedQuote}, {}, NodeCollectEntry(&SyntaxNormalizer::CollectQuotedNodeStep)},
			{"TypeQuery", {Role::TypeofCmp}, {}, NodeCollectEntry(&SyntaxNormalizer::CollectTypeQueryNode)},
			{"ImportOrder", {Role::ImportPathGroup, Role::NamedImports}, {}, NodeCollectEntry(&SyntaxNormalizer::CollectImportOrderNode)},
			{"BooleanInitializer", {Role::BoolInitializerDecl}, {}, NodeCollectEntry(&SyntaxNormalizer::CollectBoolLiteralStep)},
			{"ConstPosition", {Role::LeadingConstDecl}, {}, NodeCollectEntry(&SyntaxNormalizer::CollectConstPosStep)},
			{
				"OptionalParentheses",
				{
					Role::ArgSeq,
					Role::ArrowFunction,
					Role::Attribute,
					Role::CallSuffix,
					Role::ClassDecl,
					Role::Construction,
					Role::DeclaratorParams,
					Role::EnumEntry,
					Role::GroupedImport,
					Role::LambdaExpr,
					Role::LambdaFunctionType,
					Role::LambdaParams,
					Role::MethodParams,
					Role::ObjectCreationExpr,
					Role::OptionalAnnotationArgs,
					Role::OptionalConstructionArgs,
					Role::OptionalEmptySuperclass,
					Role::OptionalLambdaDeclarator,
					Role::OptionalVoidParam
				},
				{},
				NodeCollectEntry(&SyntaxNormalizer::CollectOptionalParenStep)
			},
			{
				"Parentheses",
				{Role::GroupingParen, Role::GroupingTypeParen, Role::RemovablePatternParen},
				{},
				NodeCollectEntry(&SyntaxNormalizer::CollectParenNode),
				false,
				true
			},
			// 空の実引数を省けるかは，後ろの括弧を外した後のトークンで決まる
			{"AnnotationArguments", {Role::ConstructorInvocation}, {}, NodeCollectEntry(&SyntaxNormalizer::CollectOptionalParenStep)},
			{
				"PrefixOperand",
				{Role::ReopenableTypeCast, Role::SizeofExpr, Role::UnaryPreOrUpdate},
				{},
				NodeCollectEntry(&SyntaxNormalizer::CollectPrefixOperandNodeStep)
			},
			{"TypeAssociation", {Role::TypeCombination}, {}, NodeCollectEntry(&SyntaxNormalizer::CollectTypeAssociationNodeStep)},
			{"Tuple", {Role::TuplePattern, Role::TupleVal}, {}, NodeCollectEntry(&SyntaxNormalizer::CollectTupleNode)},
			{
				"Braces",
				{Role::BodyOwner, Role::ElseClause, Role::If},
				{Role::ValBranching},
				RootCollectEntry(&SyntaxNormalizer::CollectBraceBatch)
			},
			{
				"InnerDeclarations",
				{Role::CommaDecl},
				{},
				RootCollectEntry(
					[](const SyntaxNormalizer &Normalizer, const SyntaxModel &Syntax, RewritePlan &Plan) -> void {
						// 関数の中の宣言の統合が読む，型の本体の宣言の分離
						Normalizer.CollectDeclBatch(Syntax, true, Plan);
						// 終了
						return;
					}
				)
			},
			{
				"Declarations",
				{Role::CommaDecl, Role::FinalizableLocal, Role::Iteration, Role::MutablePatternBinding, Role::ReplaceableBindingKeyword},
				{},
				RootCollectEntry(
					[](const SyntaxNormalizer &Normalizer, const SyntaxModel &Syntax, RewritePlan &Plan) -> void {
						// 不変指定と全ての宣言グループの収集
						Normalizer.CollectDeclBatch(Syntax, false, Plan);
						// 終了
						return;
					}
				)
			}
		};
		// 参照先の寿命を呼出後も保つ固定の共通規則表の返戻
		return Rules;
	}

	/**
	 * 固定の規則の対象選択・収集・適用関数
	 * 対象選択と判定・書換の総量 Q に対し O(Q)
	 * @param Syntax 現在の構文
	 * @param Rule 固定の規則
	 * @param HasFollowingRule 後続の規則が役割インデックスを読むか
	 * @param Trace アンカーの移譲の格納先
	 * @param HasMacroBindings マクロ束縛の事実を含み得るか（単独の規則では `true`）
	 * @throws std::bad_alloc 対象・計画又はアンカーのメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 * @throws ProcessingInterrupted 処理の中断を要求された場合
	 */
	void SyntaxNormalizer::RunRule(
		SyntaxModel &Syntax,
		const RuleDescriptor &Rule,
		const bool HasFollowingRule,
		RewriteTrace &Trace,
		const bool HasMacroBindings
	) const {
		// 工程の入口での中断の確認
		ParserAllocator::CheckInterruption();
		// 前の規則のマクロ束縛の照会状態の初期化
		for(const NodeId Node : MacroBindingNodes) MacroBindings[Node] = 0;
		MacroBindingNodes.clear();
		HasMacroFacts = HasMacroBindings;
		DocstringValues.clear();
		// 固定の規則の対象選択・収集・適用
		const std::vector<NodeId> Targets = GetRuleTargets(Syntax, Rule);
		if(!HasFollowingRule && Targets.empty()) Syntax.ReleaseRoleIdx();
		const RootCollectEntry *const RootCollect = std::get_if<RootCollectEntry>(&Rule.Collect);
		const NodeCollectEntry *const NodeCollect = std::get_if<NodeCollectEntry>(&Rule.Collect);
		// 名前付関数内の返戻の明示化は，別の関数の束縛・返戻区分・終端を変えない
		const bool IsBatch = Rule.CanBatchReturnCompletion && std::none_of(
			Targets.begin(),
			Targets.end(),
			[&](const NodeId Target) -> bool {
				// 暗黙返戻の明示化を持ち得る対象かの返戻
				return Syntax.Is(Target, Role::ImplicitReturnCandidate);
			}
		);
		RewritePlan Plan;
		for(const NodeId Target : Targets) {
			if(!IsBatch) Plan.Steps.clear();
			// 未展開のトークン列は正規化せず，引用本文は外側の引用符だけを正規化する
			if(
				const NodeId Parent = Syntax.GetParentOf(Target);
				!Syntax.IsRemovedNode(Target) && Syntax.GetNode(Target).Facts.TokenSpacing == TokenSpacingMode::None &&
				(Parent == NoNode || !GetNormalizationBarrierOf(Syntax, Parent).IsQuoted)
			) {
				const size_t First = Plan.Steps.size();
				if(RootCollect) {
					#if defined(ShaveFormatRefFacts)
					// 全体を読む１回の判断の収集内だけ共有し，計画の適用前に破棄する
					SyntaxModel::BindingRead Reading(Syntax);
					#endif
					(*RootCollect)(*this, Syntax, Plan);
				} else (*NodeCollect)(*this, Syntax, Target, Plan);
				// 対象の外のノードも変え得る為，保つトークン列を変えないかは全ての規則の書換を此処で判定する
				if(First < Plan.Steps.size() && DoesChangeTokenSeq(Syntax, std::span<const RewriteStep>(Plan.Steps).subspan(First))) {
					Plan.Steps.erase(Plan.Steps.begin() + static_cast<std::ptrdiff_t>(First), Plan.Steps.end());
				}
			}
			// 最後の読取を終えたインデックスの，次の読取の無い更新の前の解放
			if(!HasFollowingRule && Target == Targets.back()) Syntax.ReleaseRoleIdx();
			// 独立した返戻の判定中に書き換えず，構文順の採番と範囲の表を共有する
			if(Plan.Steps.empty() || IsBatch && Target != Targets.back()) continue;
			// 全対象の判定を終えた返戻の計画では，後続で読まない制御の要約を失効走査の前に解放する
			if(IsBatch) Syntax.EditNormalizationFacts().FlowFacts.reset();
			const RewriteTrace Part = Syntax.Apply(Plan);
			Trace.Transfers.insert(Trace.Transfers.end(), Part.Transfers.begin(), Part.Transfers.end());
		}
		// 規則内で共有した制御の流れと括弧の事実の解放
		Syntax.EditNormalizationFacts().FlowFacts.reset();
		Syntax.EditNormalizationFacts().ReturnAttributeProtection.clear();
		Syntax.EditNormalizationFacts().Parens.reset();
		// 終了
		return;
	}

	/**
	 * 構文の正規化関数（整形仕様 4.4，第６章）
	 * 投影済のノード表だけを書き換え，再解析しない
	 * 固定の規則順に各対象を１度だけ評価し，独立した返戻の追加だけは構文順に纏めて適用する
	 * 対象選択・意味判定・書換・アンカー合成の総費用 Q に対し O(Q)
	 * @param Syntax 構文モデル
	 * @return アンカーの移譲の記録
	 * @throws FormatLimitExceeded 必要な生成形式が欠ける場合
	 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード・テキストの位置又は事実のキーが範囲外の場合
	 * @throws ProcessingInterrupted 処理の中断を要求された場合
	 */
	RewriteTrace SyntaxNormalizer::Normalize(SyntaxModel &Syntax) {
		// 工程の入口での中断の確認
		ParserAllocator::CheckInterruption();
		// 固定の規則表と意味前提からの役割集合の初期化関数
		// 規則表の役割数 R に対し O(R)
		// @return 正規化が照会する役割の集合
		// @throws std::bad_alloc 規則表のメモリーを確保出来ない場合
		// @throws std::length_error 規則表の要素数上限を超える場合
		static const RoleSet WantedRoles = [] -> RoleSet {
			// 規則が使う役割の収集
			RoleSet Selected;
			for(const RuleDescriptor &Rule : GetRules()) {
				for(const Role Wanted : Rule.TargetRoles) Selected.set(static_cast<size_t>(Wanted));
				for(const Role Wanted : Rule.ChildRoles) Selected.set(static_cast<size_t>(Wanted));
			}
			for(
				const Role Wanted :
				{
					Role::ArgReturn,
					Role::BindingName,
					Role::BodyAmbiguousControl,
					Role::CallExpr,
					Role::Export,
					Role::FlowReturn,
					Role::GeneratorMarker,
					Role::GotoStmt,
					Role::Identifier,
					Role::ImportStmt,
					Role::InnerFunctionStmts,
					Role::Labeled,
					Role::MacroDef,
					Role::OverloadableIncrement,
					Role::StmtSeq
				}
			) Selected.set(static_cast<size_t>(Wanted));
			// 正規化が照会する役割の集合の返戻
			return Selected;
		}();
		const std::vector<RuleDescriptor> &Rules = GetRules();
		// 束縛の無い候補の書換はマクロ束縛を新設せず，元の事実の有無を全規則で共有出来る
		const bool HasMacroBindings = std::any_of(
			Syntax.Nodes.begin(),
			Syntax.Nodes.end(),
			[](const SyntaxNode &Node) -> bool {
				// 投影済のマクロ束縛の有無の返戻
				return Node.Facts.Has(ConstraintKind::MacroBinding);
			}
		);
		Syntax.ProjectedNodeCount = static_cast<NodeId>(Syntax.GetNodeCount());
		Syntax.BuildRoleIdx(WantedRoles);
		RewriteTrace Trace;
		for(size_t Idx = 0; Idx < Rules.size(); ++Idx) RunRule(Syntax, Rules[Idx], Idx + 1 < Rules.size(), Trace, HasMacroBindings);
		Syntax.ReleaseFacts();
		Syntax.BuildFollowingIdx();
		Trace.Compose();
		// 確定したアンカーの移譲の返戻
		return Trace;
	}
} // namespace Core
