#include "SyntaxParser.hpp"
#include "CharClass.hpp"
#include "FormatLimitExceeded.hpp"
#include "HtmlTag.hpp"
#include "ParseAdapter.hpp"
#include "ParsedTree.hpp"
#include "ParserAllocator.hpp"
#include "TextEdit.hpp"
#include "../Profile/GrammarProfile.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

/**
 * コンストラクター（文法を設定しないパーサーの構築）
 * O(1)
 */
SyntaxParser::SyntaxParser() {
	// パーサーと外部スキャナーの生成前の確保器登録
	ParserAllocator::Install();
	Handle.reset(ts_parser_new());
	// 終了
	return;
}

/**
 * 文法の設定関数
 * O(1)
 * @param Grammar 設定する文法
 * @return 実行時ライブラリーと互換で設定出来れば `true`
 */
bool SyntaxParser::CanSetGrammar(const TSLanguage *const Grammar) {
	// 文法を設定出来たかの返戻
	return Handle && ts_parser_set_language(Handle.get(), Grammar);
}

/**
 * パーサーへ文面を渡す読出関数
 * O(1)
 * @param Payload 読ませる文面
 * @param ByteIdx 読み始める位置
 * @param Pos 読み始める行と桁（位置で決まる読出をしない為に使わない）
 * @param BytesRead 返した長さの格納先
 * @return 読み始めた位置からの残り全体（末尾では長さ０）
 */
static const char *ReadWholeSrc(
	void *const Payload,
	const uint32_t ByteIdx,
	[[maybe_unused]] const TSPoint Pos,
	uint32_t *const BytesRead
) {
	// 解析対象の文面
	const std::string_view &Text = *static_cast<const std::string_view *>(Payload);
	if(ByteIdx >= Text.size()) {
		// 末尾での読出量
		*BytesRead = 0;
		// 末尾に達し読む物が無い事の返戻
		return "";
	}
	// 返す残余の長さ
	*BytesRead = static_cast<uint32_t>(Text.size() - ByteIdx);
	// 残り全体の返戻
	return Text.data() + ByteIdx;
}

/**
 * 期限に依る打切の判定関数
 * O(1)
 * @param State パーサーの進捗と今回の期限
 * @return 期限を過ぎたか処理の中断を要求済なら `true`
 */
static bool HasReachedParseDeadline(TSParseState *const State) {
	// 此の解析の期限
	const std::chrono::steady_clock::time_point &Until =
	*static_cast<const std::chrono::steady_clock::time_point *>(State->payload);
	// 解析の中断の返戻
	return ParserAllocator::IsStopping() || std::chrono::steady_clock::now() > Until;
}

/**
 * 処理系が拒む最上位の空の文の連なりを１つの保護単位として渡す関数（整形仕様 5.4）
 * 同じ行で続く空の文・区切・其の間のコメントを１つの範囲とし，前の宣言を終える区切と，連なりの後の行末のコメントは含めない
 * 根の子の数 C と其の間隙の総長 L に対し O(C + L)
 * @param Src 親子表を記録した解析結果
 * @param Input 保護の位置と範囲の格納先
 * @throws std::bad_alloc 保護の位置と範囲の格納先を確保出来ない場合
 * @throws std::length_error 保護の位置と範囲の要素数が上限を超える場合
 */
static void ProtectRootEmptyStmtRuns(const ParsedTree &Src, ParseInput &Input) {
	const std::span<const ParsedChild> Children = Src.GetChildrenAt(0);
	const std::string_view Code = Src.GetCodeText();
	// 連なりを成す子（空の文・区切のトークン・コメント）かの判定関数
	const auto IsRunPart = [&Src](const ParsedChild &Child) -> bool {
		// 連なりの部品かの返戻
		return Src.Is(Child.Node, Core::Role::EmptyStmt) || Src.Is(Child.Node, Core::Role::Comment) ||
		!Child.IsNamed && Src.Is(Child.Node, Core::Role::StmtTerminatorToken);
	};
	// 隣り合う２つの子の間に改行が無いかの判定関数
	const auto IsSameLine = [&Children, Code](const size_t Before) -> bool {
		const uint32_t From = Children[Before].End, To = Children[Before + 1].GetStart();
		// 間隙の改行の有無の返戻
		return From >= To || Code.substr(From, To - From).find('\n') == std::string_view::npos;
	};
	for(size_t Idx = 0; Idx < Children.size(); ++Idx) {
		if(!Src.Is(Children[Idx].Node, Core::Role::EmptyStmt)) continue;
		// 連なりの範囲と，前の区切との間の同じ行のコメントの列の先頭（列は其の数に依らず含める）
		size_t First = Idx, Last = Idx, Lead = First;
		while(Lead > 1 && Src.Is(Children[Lead - 1].Node, Core::Role::Comment) && IsSameLine(Lead - 1)) --Lead;
		if(
			Lead < First && IsRunPart(Children[Lead - 1]) && !Src.Is(Children[Lead - 1].Node, Core::Role::Comment) && IsSameLine(Lead - 1)
		) First = Lead;
		while(Last + 1 < Children.size() && IsRunPart(Children[Last + 1]) && IsSameLine(Last)) ++Last;
		while(Src.Is(Children[Last].Node, Core::Role::Comment)) --Last;
		const uint32_t Start = Src.OffsetInInput(Children[First].GetStart());
		Input.UnreadableOffsets.push_back(Start);
		if(Last > First) Input.UnreadableSpans.push_back({Start, Src.OffsetInInput(Children[Last].End)});
		Idx = Last;
	}
	// 終了
	return;
}

/**
 * 開始行の文の境界を確定出来ないヒアドキュメントを１つの保護範囲として渡す関数（整形仕様 5.4，行分割仕様 1.3）
 * 本文を後の行に置く開始行は折れない為，境界を確定出来ない文を開始行に持つ時は，開始を含む文から本文の終わり迄を分けない
 * 括弧の閉じを欠く儘本文の後の空の文で終わる文は，其の空の文の区切迄を範囲とする
 * ノード数 N，ヒアドキュメントの数 K，木の深さ D に対し O(N + K D log N)
 * @param Src 親子表を記録した解析結果
 * @param Input 保護の位置と範囲の格納先
 * @throws std::bad_alloc 開始・本文の位置又は保護の範囲の格納先を確保出来ない場合
 * @throws std::length_error 開始・本文の位置又は保護の範囲の要素数が上限を超える場合
 */
void SyntaxParser::ProtectBrokenDeferredLines(const ParsedTree &Src, ParseInput &Input) {
	// 開始の位置と本文の範囲（何方も原文順で，同じ順の物が対を成す）
	std::vector<uint32_t> Starts;
	std::vector<std::pair<uint32_t, uint32_t>> Bodies;
	for(uint32_t Idx = 0; Idx < Src.GetRelationCount(); ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		if(Src.Is(Node.Node, Core::Role::DeferredLiteralStart)) Starts.push_back(Node.GetStart());
		if(Src.Is(Node.Node, Core::Role::DeferredLiteralBody)) Bodies.emplace_back(Node.GetStart(), Node.End);
	}
	// 位置を含む子の取得
	const auto FindChild = [](const std::span<const ParsedChild> Children, const uint32_t At) -> size_t {
		// 其の位置迄に始まる最後の子の返戻
		return static_cast<size_t>(std::ranges::upper_bound(Children, At, {}, &ParsedChild::GetStart) - Children.begin()) - 1;
	};
	// 文の終わりの境界を確定出来ないかの判定
	const auto IsOpenStmt = [&Src](const ParsedChild &Stmt) -> bool {
		const ParsedChild *Tail = &Stmt;
		while(!Src.GetChildrenAt(Tail->Relation).empty()) Tail = &Src.GetChildrenAt(Tail->Relation).back();
		// エラーの文か，欠落したトークンで終わる文かの返戻
		return Src.IsError(Stmt.Node) || Tail->IsMissing;
	};
	for(size_t Idx = 0; Idx < std::min(Starts.size(), Bodies.size()); ++Idx) {
		const auto [BodyStart, BodyEnd] = Bodies[Idx];
		if(Starts[Idx] >= BodyStart) continue;
		// 開始と本文を別の子に持つ最内の構文と，其の子の位置
		uint32_t Host = 0;
		size_t First = 0, Last = 0;
		while(true) {
			const std::span<const ParsedChild> Children = Src.GetChildrenAt(Host);
			First = FindChild(Children, Starts[Idx]);
			Last = FindChild(Children, BodyStart);
			if(First != Last) break;
			Host = Children[First].Relation;
		}
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Host);
		uint32_t End = BodyEnd;
		bool IsBroken = (!Host || Src.Is(Src.GetNodeAt(Host).Node, Core::Role::StmtHost)) &&
		std::ranges::any_of(Children.subspan(First, Last - First), IsOpenStmt);
		if(!IsBroken && Last + 1 < Children.size() && Children[Last + 1].IsMissing) {
			uint32_t Next = Children[Last + 1].Relation;
			while(Next < Src.GetRelationCount() && Src.GetNodeAt(Next).IsMissing) ++Next;
			if(Next < Src.GetRelationCount() && Src.Is(Src.GetNodeAt(Next).Node, Core::Role::EmptyStmt)) {
				IsBroken = true;
				End = Src.GetNodeAt(Next).End;
			}
		}
		if(!IsBroken) continue;
		const uint32_t Start = Src.OffsetInInput(Children[First].GetStart());
		Input.UnreadableOffsets.push_back(Start);
		Input.UnreadableSpans.push_back({Start, Src.OffsetInInput(End)});
	}
	// 終了
	return;
}

/**
 * 文の並びのエラーと読まれた文末区切を，文法が其の位置に置けるかの判定関数（整形仕様 5.4）
 * 文を挟まずに区切を重ねる記法の読取規則に従い，処理系が拒む区切の重なりと，対象の文を持たないアノテーションの後の区切を許容の対象から除く
 * 前後のコメントの兄弟の数 C と其の間隙の総長 L に対し平均 O(C + L)
 * @param Src 判定対象を含むソース
 * @param Node 文末区切又は其の位置の回復ノードであるエラー
 * @param Host Node の直接親の文の並び
 * @return 区切を其の位置に置けるなら `true`
 * @throws std::bad_alloc 木の世代毎の親子表を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
static bool CanPlaceStmtEnd(const ParsedTree &Src, const TSNode Node, const TSNode Host) {
	const StmtEndRun Run = Src.GetReading().RepeatedStmtEnd;
	const std::span<const ParsedChild> Siblings = Src.GetChildrenOf(Host);
	const ParsedChild *const Record = Src.FindRecordedNode(Node);
	const bool IsRecorded = Record && Record >= Siblings.data() && Record < Siblings.data() + Siblings.size(); // 同じ世代の直接子へ対応するか
	const size_t Idx = IsRecorded ? static_cast<size_t>(Record - Siblings.data()) : 0;
	// 前後のコメントの兄弟を越えた，前の文と次の文の位置
	size_t First = Idx, Last = Idx + 1;
	if(IsRecorded) {
		while(First && Src.Is(Siblings[First - 1].Node, Core::Role::Comment)) --First;
		while(Last < Siblings.size() && Src.Is(Siblings[Last].Node, Core::Role::Comment)) ++Last;
	}
	// 対象の文を持たないアノテーションの後の区切は文を終えない事の返戻
	if(IsRecorded && First && Src.Is(Siblings[First - 1].Node, Core::Role::Annotation)) return false;
	// 区切を重ねれる文法の返戻
	if(Run == StmtEndRun::Any) return true;
	const std::string_view Code = Src.GetCodeText(), Spelling = Src.GetRules().GetSpelling(Core::Word::StmtEnd);
	const size_t Start = Src.GetStart(Node), End = std::max<size_t>(Src.GetEnd(Node), Start + Spelling.size());
	// 密着した区切が別のトークンに為る文法で，前後に区切が密着しない事の返戻
	if(Run == StmtEndRun::Spaced) {
		return !(Start >= Spelling.size() && Code.substr(Start - Spelling.size(), Spelling.size()) == Spelling) &&
		Code.substr(End, Spelling.size()) != Spelling;
	}
	// 同じ世代の直接子へ対応しない区切，文の並びの先頭の区切，区切の子に接する区切と，区切を末尾に含む前の文（`switch` の節等）の後の区切の返戻
	if(
		!IsRecorded || !First || Src.GetView(Siblings[First - 1].Node).ends_with(Spelling) ||
		Last < Siblings.size() && Src.GetView(Siblings[Last].Node) == Spelling
	) return false;
	// 前の文から次の文迄の，コメントの兄弟を除く間隙とエラー自身に在る区切の数
	size_t Count = Src.GetView(Node) == Spelling;
	for(size_t Pos = First - 1; Pos < Last; ++Pos) {
		const size_t GapStart = Siblings[Pos].End, GapEnd = Pos + 1 < Siblings.size() ? Siblings[Pos + 1].GetStart() : Src.GetEnd(Host);
		// 兄弟の間に残った隠れたトークンの範囲
		const std::string_view Gap = GapStart < GapEnd ? Code.substr(GapStart, GapEnd - GapStart) : std::string_view();
		for(size_t Found = Gap.find(Spelling); Found != std::string_view::npos; Found = Gap.find(Spelling, Found + Spelling.size())) {
			++Count;
		}
	}
	// 前の文の後に区切が１つだけ在る事の返戻
	return Count == 1;
}

/**
 * 許容破損の判定関数（パーサーの未対応に由来し，書掛ではない `ERROR` / `MISSING`）
 * ノード数 N と節のテキスト・引数の前置空白の長さ B，宣言・空引数の判定の費用 Q に対し初回 O(N + B + Q)
 * @param Src 判定対象を含むソース
 * @param Node 判定対象のノード
 * @param Ancestors Node の祖先の並び（走査の道筋から渡す，末尾が親）
 * @return パーサーの追随遅に由来するなら `true`
 * @throws std::bad_alloc 木の世代毎の親と許容エラーの表を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
 */
bool SyntaxParser::IsToleratedBreak(const ParsedTree &Src, const TSNode Node, const std::span<const TSNode> Ancestors) {
	// 逐語の URL 内部の偽の欠落を許容する事の返戻
	if(Src.IsToleratedCssUrlVal(Node)) return true;
	// 型を持たないノードは許容対象でない事の返戻
	if(ts_node_is_null(Node)) return false;
	// 親の構文で確かめたパーサーの追随遅の許容
	// 直近の祖先ノード
	// セレクター・確認済のモジュールの節・空引数・仮置の名前の追随遅れだけを許容する事の返戻
	if(!Ancestors.empty()) if(
		const TSNode Parent = Ancestors.back(); Src.Is(Node, Core::Role::NestingSelector) && (
			Src.Is(Parent, Core::Role::CombinatorSelector) || Src.Is(Parent, Core::Role::BinaryOperation) && HasChildOf(
				Parent,
				[&Src](const TSNode Child) -> bool {
					// 確認済のモジュールの節を表すエラーかの返戻
					return Src.Is(Child, Core::Role::Error) && Src.IsToleratedModuleError(Child);
				}
			)
		) || ts_node_is_missing(Node) && Src.Is(Parent, Core::Role::Param) && !Src.GetLen(Parent) && Ancestors.size() > 2 &&
		Src.Is(Ancestors[Ancestors.size() - 3], Core::Role::ParamRule) || ParseAdapter::IsEmptyArgError(Src, Node, Parent) ||
		Src.Is(Node, Core::Role::Identifier) && Src.Is(Parent, Core::Role::PlaceholderNode)
	) return true;
	// 文末のセミコロンを省略出来る文列で，パーサーが区切だけをエラーとする形の許容
	if(
		Src.GetRules().CanOmitTrailingSemicolon && Src.Is(Node, Core::Role::Error) && !Ancestors.empty() &&
		Src.Is(Ancestors.back(), Core::Role::StmtHost)
	) {
		const std::string_view Text = Src.GetView(Node);
		// 実在する文末区切又は其の位置の回復ノードで，文法が其の位置に区切を置ける事の返戻
		if(
			(
				Src.GetProfile().IsSpelling(Text, Core::Word::StmtEnd) || Text.empty() && Src.GetStart(Node) < Src.GetCodeText().size() &&
				Src.GetProfile().IsSpelling(Src.GetCodeText().substr(Src.GetStart(Node), 1), Core::Word::StmtEnd)
			) && CanPlaceStmtEnd(Src, Node, Ancestors.back())
		) return true;
	}
	// 構文エラーの外と SCSS の文法の外の返戻
	if(!Src.Is(Node, Core::Role::LaggingGrammarError)) return false;
	// １度の走査で継いだモジュールの節への所属の返戻
	return Src.IsToleratedModuleError(Node);
}

/**
 * 期限と取消を設定した構文解析関数
 * パーサーの費用 Q に対し O(Q)
 * @param Parser パーサー
 * @param Input 入力の読出口
 * @param OldTree 本文の編集を反映済の旧木（初回は `nullptr`）
 * @param Until 今回の解析期限
 * @return 構文木（中断又は失敗では無）
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
TSTree *SyntaxParser::ParseUntil(
	TSParser *const Parser,
	const TSInput Input,
	const TSTree *const OldTree,
	const std::chrono::steady_clock::time_point &Until
) {
	// 打切の判定へ渡す期限
	std::chrono::steady_clock::time_point Deadline = Until;
	// 期限を監視した解析結果の取得
	TSTree *const Tree = ts_parser_parse_with_options(Parser, OldTree, Input, TSParseOptions{&Deadline, HasReachedParseDeadline});
	if(ParserAllocator::IsStopping()) {
		ts_tree_delete(Tree);
		ParserAllocator::CheckInterruption();
	}
	// 呼出側へ木の所有権を渡す返戻
	return Tree;
}

/**
 * アロー関数を被演算子に置いたエラーの有無の判定関数
 * アロー関数は括弧で包まない限り参照・添字・呼出の被演算子に為れず，行の終わりを挟まない `() => {}[0]` は言語処理系が拒む（JavaScript 等）
 * パーサーはエラーを立てずに受理する為，入力のエラーとして扱う（整形仕様 5.4）
 * ノード数 N と検査した本文の総長 L に対し O(N + L)
 * @param Src 走査対象のソース
 * @param IssueOffset 最初に検出した原文内の解析用バイト位置の格納先
 * @return 行の終わりを挟まないアロー関数の被演算子が在れば `true`
 * @throws std::bad_alloc 木の走査又はトークンの検査の領域を確保出来ない場合
 * @throws std::length_error 親子表又はトークンの列の要素数が上限を超える場合
 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
 */
bool SyntaxParser::HasArrowOperandMisuse(const ParsedTree &Src, std::optional<uint32_t> &IssueOffset) {
	// 同じ世代の親子表の訪問で確定した結果の取得
	Src.RecordNodeRelations();
	const std::optional<uint32_t> Pos = Src.Syntax.Relations->ArrowOperand;
	if(Pos) IssueOffset = Pos;
	// 受理しない構文の有無の返戻
	return Pos.has_value();
}

/**
 * 行継続の直後のコメントの有無の判定関数
 * パーサーは行継続の後のコメントをエラーを立てずに受理するが，処理系は継続する行へコメントを置けない（Python 等）
 * 整形すると継続のバックスラッシュを失い別の構文エラーへ書き換わる為，入力のエラーとして扱う（整形仕様 5.4）
 * ノード数 N と検査した本文の総長 L に対し O(N + L)
 * @param Src 走査対象のソース
 * @param IssueOffset 最初に検出した原文内の解析用バイト位置の格納先
 * @return 行継続の直後にコメントが在れば `true`
 * @throws std::bad_alloc 木の走査又はトークンの検査の領域を確保出来ない場合
 * @throws std::length_error 親子表又はトークンの列の要素数が上限を超える場合
 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
 */
bool SyntaxParser::HasContinuationComment(const ParsedTree &Src, std::optional<uint32_t> &IssueOffset) {
	// 同じ世代の親子表の訪問で確定した結果の取得
	Src.RecordNodeRelations();
	const std::optional<uint32_t> Pos = Src.Syntax.Relations->ContinuationComment;
	if(Pos) IssueOffset = Pos;
	// 受理しない構文の有無の返戻
	return Pos.has_value();
}

/**
 * 論理行の改行とインデントの成立条件の判定関数
 * 処理系は括弧の外のバックスラッシュで続けない改行で論理行を終える為，式又は見出の途中の改行を拒むが，パーサーは演算子の後等の改行を読み飛ばして受理する（Python 等）
 * パーサーはエラーを立てずに受理する為，入力のエラーとして扱う（整形仕様 5.4）
 * インデントは主列とタブを１字とする代替列で照合し，コメントだけの行・リテラル・継続行の深さを本体の所属へ数えない
 * 論理行の終わりと為れるのは，文のコンテナーの中の文の間，見出のコロンと本体の間，本体又は本体で終わる節と後続の節の間，修飾子と定義の間だけとする
 * ノード数 N，トークン間の文字数 B と共通祖先の探索で訪ねる祖先数 A に対し平均 O(N + B + A)
 * @param Src 走査対象のソース
 * @param IssueOffset 最初に検出した原文内の解析用バイト位置の格納先
 * @param Offsets 不正な論理行に属するトークンの修復前の位置の格納先
 * @return 論理行の途中の改行又は本体の所属が成立しないインデントが在れば `true`
 * @throws std::bad_alloc 木の走査又はトークンの検査の領域を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
 */
bool SyntaxParser::HasStmtLineBreak(
	const ParsedTree &Src,
	std::optional<uint32_t> &IssueOffset,
	std::vector<uint32_t> &Offsets
) {
	// 対象テキストの取得
	const std::string &Text = Src;
	// 同じ世代の記録番号で，各親の次の子を直接参照する
	Src.RecordNodeRelations();
	std::vector<uint32_t> ChildCursors;
	// 記録番号から子のノードを照会する処理
	const auto ChildAt = [&Src, &ChildCursors](const TSNode Parent, const uint32_t Pos) -> TSNode {
		// 記録済の子の照会
		const ParsedChild *const Record = Src.FindRecordedNode(Parent);
		// 此の世代に属さない親の空の子の返戻
		if(!Record) return TSNode{};
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Record->Relation);
		if(ChildCursors.empty()) ChildCursors.resize(Src.Syntax.Relations->Parents.Records.size(), 0);
		uint32_t &Next = ChildCursors[Record->Relation];
		while(Next < Children.size() && Children[Next].End <= Pos) ++Next;
		// 位置を含む子又は空のノードの返戻
		return Next < Children.size() && Children[Next].GetStart() <= Pos ? Children[Next].Node : TSNode{};
	};
	// 括弧の深さ，直前のトークンと，論理行の途中の改行の有無
	uint32_t Depth = 0;
	TSNode Prev{};
	const ReadingRules &Reading = Src.GetReading();
	const std::string_view Continuation = Src.GetRules().GetSpelling(Core::Word::LineContinuation);
	std::vector<std::pair<size_t, size_t>> Indents{{0, 0}};
	size_t Column = 0, AlternateColumn = 0, ContinuationColumn = 0;
	uint32_t GapStart = 0, LineEnd = 0;
	bool IsLineStart = true, HasBreak = false;
	// 記録済の親子表から引く次の直接兄弟（ネストの深さ毎に根から降り直さない）
	const auto GetNext = [&Src](const TSNode Node) -> TSNode {
		const ParsedChild *const Record = Src.FindRecordedNode(Node);
		// 此の世代に属さないノードの返戻
		if(!Record) return Src.GetNextSibling(Node);
		const std::vector<ParsedTree::NodeRelation> &Records = Src.Syntax.Relations->Parents.Records;
		const ParsedTree::NodeRelation &Own = Records[Record->Relation];
		// 根の兄弟の無い事の返戻
		if(Own.Parent == std::numeric_limits<uint32_t>::max()) return TSNode{};
		const ParsedTree::NodeRelation &Parent = Records[Own.Parent];
		// 親の子列の次の子又は空のノードの返戻
		return Own.Slot + 1 < Parent.Begin + Parent.Count ? Src.Syntax.Relations->Children[Own.Slot + 1].Node : TSNode{};
	};
	// 本体のインデントを開始出来る見出の判定
	const auto CanIndentAfter = [&Src, &GetNext](const TSNode Node) -> bool {
		// 見出のコロン以外では本体のインデントを始めない事の返戻
		if(ts_node_is_null(Node) || !Src.Is(Node, Core::Role::ColonToken)) return false;
		TSNode Body = GetNext(Node);
		while(Src.Is(Body, Core::Role::Comment) || Src.Is(Body, Core::Role::LineContinuation) || Src.Is(Body, Core::Role::Error)) {
			Body = GetNext(Body);
		}
		// 宣言又は制御の見出に属する本体が後続する事の返戻
		return !ts_node_is_null(Body) && Src.Is(Body, Core::Role::IndentedBody);
	};
	for(const size_t Slot : Src.Syntax.Relations->AdmissionLeaves) {
		const TSNode Node = Src.Syntax.Relations->Children[Slot].Node;
		// 幅の無い補完は検査せず，別の単位の成立条件は最後迄調べる
		if(!Src.GetLen(Node)) continue;
		std::optional<uint32_t> BrokenAt;
		const uint32_t Start = Src.GetStart(Node);
		// トークンの内部を読まず，隙間を原文順に１度だけ読む
		for(uint32_t At = GapStart; At < Start; ++At) {
			// 空白として呑まれた登録済の継続も，コメント・リテラルの外の隙間でだけ読む
			if(
				!Continuation.empty() && At + Continuation.size() < Start &&
				std::string_view(Text).substr(At, Continuation.size()) == Continuation && Text[At + Continuation.size()] == '\n'
			) {
				if(IsLineStart && !ContinuationColumn) ContinuationColumn = Column;
				At += static_cast<uint32_t>(Continuation.size());
				continue;
			}
			if(const char Char = Text[At]; Char == '\n') {
				IsLineStart = true;
				Column = AlternateColumn = ContinuationColumn = 0;
				LineEnd = At;
			} else if(IsLineStart && Reading.HasIndentBlocks) {
				if(Char == ' ') {
					++Column;
					++AlternateColumn;
				} else if(Char == '\t') {
					Column += Reading.SourceIndentTabWidth - Column % Reading.SourceIndentTabWidth;
					++AlternateColumn;
				} else if(Reading.IndentResetChars.find(Char) != std::string_view::npos) Column = AlternateColumn = 0;
			}
		}
		GapStart = Src.GetEnd(Node);
		// 継続の改行を論理行の終わりへ数えず，行頭の最初の非零の深さを保つ
		if(Src.Is(Node, Core::Role::LineContinuation)) {
			// 最後の物理行を継いだ儘の入力は，継続を除いて有効な文へ変えない
			if(GapStart == Text.size()) {
				if(!HasBreak) IssueOffset = Start;
				HasBreak = true;
				Offsets.push_back(Src.OffsetInInput(Start));
			}
			if(IsLineStart && !ContinuationColumn) ContinuationColumn = Column;
			continue;
		}
		// コメントだけの行は深さの列へ加えない
		if(Src.Is(Node, Core::Role::Comment)) continue;
		if(IsLineStart && !Depth && Reading.HasIndentBlocks) {
			const std::pair<size_t, size_t> Current = ContinuationColumn ?
			std::pair<size_t, size_t>{ContinuationColumn, ContinuationColumn} :
			std::pair<size_t, size_t>{Column, AlternateColumn};
			if(Current.first > Indents.back().first) {
				if(Current.second <= Indents.back().second || !CanIndentAfter(Prev)) BrokenAt = Start;
				else Indents.push_back(Current);
			} else {
				while(Current.first < Indents.back().first && Indents.size() > 1) Indents.pop_back();
				if(Current != Indents.back()) BrokenAt = Start;
			}
		}
		if(!BrokenAt && !ts_node_is_null(Prev) && !Depth && IsLineStart) {
			const uint32_t From = Src.GetEnd(Prev), To = Start;
			TSNode Common{};
			for(TSNode Owner = Src.GetParentOf(Node); !ts_node_is_null(Owner); Owner = Src.GetParentOf(Owner)) {
				if(Src.GetStart(Owner) < From && To < Src.GetEnd(Owner)) {
					Common = Owner;
					break;
				}
			}
			// エラーを含む範囲はエラー領域の判定へ委ね，文のコンテナーの中の文の間は論理行の終わりとする
			if(!ts_node_is_null(Common) && !ts_node_has_error(Common) && !Src.Is(Common, Core::Role::IndentContainer)) {
				const TSNode Left = ChildAt(Common, From - 1), Right = ChildAt(Common, To);
				const uint32_t LeftCount = ts_node_child_count(Left);
				// 本体又は本体で終わる節の後か
				const bool IsAfterBody = Src.Is(Left, Core::Role::IndentContainer) ||
				LeftCount && Src.Is(ts_node_child(Left, LeftCount - 1), Core::Role::IndentContainer);
				if(
					!(
						Src.Is(Left, Core::Role::ColonToken) && Src.Is(Right, Core::Role::IndentContainer) || IsAfterBody ||
						Src.Is(Left, Core::Role::AttachPrefix)
					)
				) BrokenAt = LineEnd;
			}
		}
		if(BrokenAt) {
			if(!HasBreak) IssueOffset = BrokenAt;
			HasBreak = true;
			Offsets.push_back(Src.OffsetInInput(Start));
		}
		if(
			Src.Is(Node, Core::Role::OpeningParenToken) || Src.Is(Node, Core::Role::OpeningBracketToken) ||
			Src.Is(Node, Core::Role::OpeningBraceToken)
		) ++Depth;
		else if(
			Depth && (
				Src.Is(Node, Core::Role::ClosingParenToken) || Src.Is(Node, Core::Role::ClosingSquareToken) ||
				Src.Is(Node, Core::Role::ClosingBraceToken)
			)
		) --Depth;
		IsLineStart = false;
		Prev = Node;
	}
	// 論理行又はインデントの成立条件に反する入力の有無の返戻
	return HasBreak;
}

/**
 * 自動の文終端が構文の内部へ入るか，文の間に終端の無い入力エラーの判定関数
 * 終端の無い文は，間に終端を補うと入力のエラーが消える為，前の文と共に１つの保護の範囲とする（整形仕様 5.4）
 * 同じ世代の親子表の準備費用 R と終端の無い文の並びの数 K に対し初回 O(R + K)，準備済なら O(K)
 * @param Src 解析済のテキストと登録した文終端の定義
 * @param IssueOffset 最初の不正な改行又は終端の無い文の位置の格納先
 * @param Input 終端の無い文の並びの修復前の範囲の格納先
 * @return 完結した文・宣言・メンバーの境界でない位置へ文終端が入るか，文の間に終端が無い場合は `true`
 * @throws std::bad_alloc 境界の作業列を確保出来ない場合
 * @throws std::length_error 作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
 */
bool SyntaxParser::HasImplicitTerminatorMisuse(const ParsedTree &Src, std::optional<uint32_t> &IssueOffset, ParseInput &Input) {
	// 共通走査で記録した最初の不正な文終端と，終端の無い文の並び
	Src.RecordNodeRelations();
	const std::optional<uint32_t> Pos = Src.Syntax.Relations->RejectedTerminator;
	const std::optional<uint32_t> Follower = Src.Syntax.Relations->UnterminatedFollower;
	for(const std::pair<uint32_t, uint32_t> &Run : Src.Syntax.Relations->UnterminatedRuns) {
		const uint32_t Start = Src.OffsetInInput(Run.first);
		Input.UnreadableOffsets.push_back(Start);
		Input.UnreadableSpans.push_back({Start, Src.OffsetInInput(Run.second)});
	}
	if(Pos) IssueOffset = Pos;
	else if(Follower) IssueOffset = Follower;
	// 不正な文終端又は終端の無い文の有無の返戻
	return Pos || Follower;
}

/**
 * 処理系が拒む値の数・トークン・構文の有無の判定関数
 * 同じ世代の親子表の準備費用 R に対し初回 O(R)，準備済なら O(1)
 * @param Src 解析済の本文
 * @param IssueOffset 最初に検出した原文内の解析用バイト位置の格納先
 * @return 読取規則が拒む最上位の並び・リテラル・構文が在れば `true`
 * @throws std::bad_alloc 木の走査又はトークンの検査の領域を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
 */
bool SyntaxParser::HasRejectedVal(const ParsedTree &Src, std::optional<uint32_t> &IssueOffset) {
	// 値・構文の受理事実の準備
	// 受理事実と親子関係を同じ世代の１度の走査で取得する
	Src.RecordNodeRelations();
	const ParsedTree::NodeRelations &Relations = *Src.Syntax.Relations;
	// 最上位の値の数は，リテラルの検査より先に判定する
	const std::optional<uint32_t> Pos = Relations.ExtraRootVal ? Relations.ExtraRootVal : Relations.RejectedVal;
	if(Pos) IssueOffset = Pos;
	// 処理系が拒む値又は構文の有無の返戻
	return Pos.has_value();
}

/**
 * 処理系が拒むトークンの間の空白の字の有無の判定関数
 * パーサーは垂直タブ・改ページを空白又は其の字だけのエラーと読むが，処理系は言語毎に拒む（Go の改ページ，Python の垂直タブ等）
 * 整形するとトークンの間の空白を生成し直して処理系が受理するテキストへ書き換わる為，入力のエラーとして扱う（整形仕様 5.4）
 * ノード数 N と本文の長さ L に対し O(N + L)
 * @param Src 走査対象のソース
 * @param IssueOffset 最初に検出した原文内の解析用バイト位置の格納先
 * @return 処理系が空白と読まない垂直タブ又は改ページがトークンの間に在れば `true`
 * @throws std::bad_alloc 木の走査又はトークンの検査の領域を確保出来ない場合
 * @throws std::length_error 親子表又はトークンの列の要素数が上限を超える場合
 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
 */
bool SyntaxParser::HasRejectedSpace(const ParsedTree &Src, std::optional<uint32_t> &IssueOffset) {
	// 同じ世代の親子表の訪問で確定した結果の取得
	Src.RecordNodeRelations();
	const std::optional<uint32_t> Pos = Src.Syntax.Relations->RejectedSpace;
	if(Pos) IssueOffset = Pos;
	// 受理しない構文の有無の返戻
	return Pos.has_value();
}

/**
 * 破損又は名前の無いトークンへ入った NUL の有無の判定関数
 * NUL の最小の所有範囲が破損又は文法名の無い自動終端である場合だけ入力エラーとし，受理した文字列・コメントの内容を拒否しない
 * 本文長 L，訪問ノード数 N，NUL 数 Z，木の深さ H に対し O(L + N log(Z + 1))，追加領域 O(Z + H)
 * @param Src 解析済の本文
 * @param IssueOffset 最初に検出した NUL の解析用バイト位置の格納先
 * @return 破損又は名前の無いトークンへ読まれた NUL が在れば `true`
 * @throws std::bad_alloc 木の走査の作業枠を確保出来ない場合
 * @throws std::length_error 木の走査の作業列の要素数上限を超える場合
 */
bool SyntaxParser::HasRejectedNul(const ParsedTree &Src, std::optional<uint32_t> &IssueOffset) {
	// 零バイトの位置の取得
	const std::string_view Text = Src.GetCodeText();
	const size_t First = Text.find('\0');
	// NUL を含まない本文の返戻
	if(First == std::string_view::npos) return false;
	// エラーの無い自動終端も含め，NUL を持つ部分木だけを辿る為の位置列
	std::vector<uint32_t> NulPositions;
	for(size_t Pos = First; Pos != std::string_view::npos; Pos = Text.find('\0', Pos + 1)) {
		NulPositions.push_back(static_cast<uint32_t>(Pos));
	}
	std::optional<uint32_t> Rejected;
	// エラーノードの子に属さない範囲から最初の NUL を記録する関数
	// NUL 数 Z に対し O(log(Z + 1))
	// @param Start 範囲の開始バイト
	// @param End 範囲の終端バイト
	const auto ReadGap = [&](const uint32_t Start, const uint32_t End) -> void {
		// 空又は重なった範囲の終了
		if(End <= Start) return;
		// 本文を再走査せず，受理した子の範囲を除いた位置列から照合する
		if(
			const std::vector<uint32_t>::const_iterator Position = std::ranges::lower_bound(NulPositions, Start);
			Position != NulPositions.end() && *Position < End && (!Rejected || *Position < *Rejected)
		) Rejected = *Position;
		// 終了
		return;
	};
	// エラーノードの未受理範囲を調べ，子の走査を要するかを返す関数
	// 直接の子数 C，NUL 数 Z に対し O((C + 1) log(Z + 1))
	// @param Node 判定対象のノード
	// @return 確定した位置より前の NUL を含む子を辿る場合は `true`
	const auto ShouldDescend = [&](const TSNode Node) -> bool {
		// NUL を含まない部分木と確定した位置以降の読飛し
		const uint32_t Begin = Src.GetStart(Node), End = Src.GetEnd(Node);
		// NUL を持つ未確定の部分木以外を除く事の返戻
		if(
			const std::vector<uint32_t>::const_iterator Position = std::ranges::lower_bound(NulPositions, Begin);
			Position == NulPositions.end() || *Position >= End || Rejected && Begin >= *Rejected
		) return false;
		// 文法の名前も本文の保持契約も無い自動終端へ取り込まれた NUL は，正常な文字列・コメントと区別する
		if(!ts_node_is_named(Node) && !ts_node_child_count(Node) && !*ts_node_type(Node)) {
			ReadGap(Begin, End);
			// 保持の条件が無いトークンを記録した後の返戻
			return false;
		}
		// 通常のノードに属する NUL の保持条件を子で調べる事の返戻
		if(!ts_node_has_error(Node) || !Src.Is(Node, Core::Role::Error)) return true;
		uint32_t Start = Src.GetStart(Node);
		ForEachChild(
			Node,
			[&](const TSNode Child) -> void {
				// 直接子の前の範囲の検査と子の範囲の除外
				ReadGap(Start, Src.GetStart(Child));
				Start = std::max(Start, Src.GetEnd(Child));
				// 終了
				return;
			}
		);
		// 最後の直接子の後の範囲の検査
		ReadGap(Start, Src.GetEnd(Node));
		// より前の NUL を含み得る子を辿る事の返戻
		return true;
	};
	// 根自身と，降下を要する子ノードの検査
	if(ShouldDescend(Src.GetRoot())) WalkChildrenCursor(Src.GetRoot(), ShouldDescend);
	if(Rejected) IssueOffset = Rejected;
	// パーサーが受理しなかった NUL の有無の返戻
	return Rejected.has_value();
}

/**
 * 構文破損ノードの判定関数（`ERROR` / `MISSING`, 但し文字列リテラルの内側は除く）
 * 子・祖先と照合テキストの総量 N に対し O(N)
 * @param Src 判定対象を含むソース
 * @param Node 判定対象のノード
 * @param Ancestors Node の祖先の並び（走査の道筋から渡す，末尾が親，根では空）
 * @return 構文の破損と見做すなら `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
 */
bool SyntaxParser::IsBrokenNode(const ParsedTree &Src, const TSNode Node, const std::span<const TSNode> Ancestors) {
	const bool IsMissing = Src.IsMissing(Node); // 欠落ノードか（幅０の名前の葉を含む）
	// `ERROR` でも `MISSING` でも読めない記号のトークンでもないノードとパーサーの追随遅を破損としない事の返戻
	if(!IsMissing && !Src.Is(Node, Core::Role::Error) && !Src.IsUnreadOperand(Node) || IsToleratedBreak(Src, Node, Ancestors)) {
		return false;
	}
	// 文字列直下の `ERROR` だけ許容し，`MISSING` 又は文字列外を破損とする事の返戻
	return IsMissing || Ancestors.empty() || !Src.Is(Ancestors.back(), Core::Role::StrLikeAll);
}

/**
 * JSON の末尾カンマを表す破損からカンマを得る関数
 * ノード数 N と直接の子数 C に対し初回 O(N + C)，以後 O(C)
 * @param Src 判定対象を含むソース
 * @param Node 判定対象の `ERROR` 又は `MISSING`
 * @return 配列又はオブジェクトの最後の要素に続くカンマのトークン（該当しなければ空）
 * @throws std::bad_alloc 直接親の表を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
TSNode SyntaxParser::JsonTrailingCommaToken(const ParsedTree &Src, const TSNode Node) {
	const bool IsMissing = ts_node_is_missing(Node); // 欠落として補われたカンマか
	if(
		!IsMissing && (!Src.Is(Node, Core::Role::Error) || !Src.GetProfile().IsSpelling(Src.GetView(Node), Core::Word::ListSeparator))
	// JSON の末尾カンマに対応して居ないパーサーが立てる形でない事の返戻
	) return TSNode{};
	// 破損を含む親ノード
	const TSNode Parent = Src.GetParentOf(Node);
	if(ts_node_is_null(Parent) || !Src.Is(Parent, Core::Role::ArrayLiteral) && !Src.Is(Parent, Core::Role::ObjectVal)) {
		// 親の無い破損又は JSON の配列とオブジェクト以外に現れたカンマを許容しない事の返戻
		return TSNode{};
	}
	// 対象通過済と後続値有無のフラグ
	bool IsAfter = false, HasValAfter = false;
	// 直前の値と其れに続くカンマ
	TSNode LastVal{}, Comma{};
	ForEachChild(
		Parent,
		[&](const TSNode Child) -> void {
			// 対象破損へ到達した場合
			if(ts_node_eq(Child, Node)) {
				// 対象破損通過済の記録
				IsAfter = true;
				// 対象破損へ到達した場合の終了
				return;
			}
			// 対象破損より後の子の場合
			if(IsAfter) {
				if(ts_node_is_named(Child) && !Src.Is(Child, Core::Role::Comment)) HasValAfter = true;
				// 対象破損より後の子の場合の終了
				return;
			}
			if(const bool IsNamed = ts_node_is_named(Child); IsNamed && !Src.Is(Child, Core::Role::Comment)) {
				// 対象破損より前の最後の値
				LastVal = Child;
				// 新しい値に対応するカンマの初期化
				Comma = {};
			} else if(!IsNamed && !ts_node_is_null(LastVal) && Src.Is(Child, Core::Role::CommaToken)) Comma = Child;
			// 終了
			return;
		}
	);
	if(!IsMissing && !ts_node_is_null(LastVal) && ts_node_child_count(Node) == 1) Comma = ts_node_child(Node, 0);
	// 空の列の `[,]` / `{,}` は末尾カンマでなく構文エラーで，後続に値が在るカンマも区切のエラーとして許容しない事の返戻
	return IsAfter && !ts_node_is_null(LastVal) && !HasValAfter ? Comma : TSNode{};
}

/**
 * 本体を失ったインデントのブロックの有無の判定関数
 * tree-sitter-python はインデントの無い本体（`def f():` の次の行のインデント無の文）を空のブロックと読み，エラーを立てない（Python は拒む）
 * ノード数 N に対し O(N)
 * @param Src 解析済のソース（インデントでブロックを成す言語）
 * @return 最初の幅０のブロックの位置（無ければ空）
 * @throws std::bad_alloc 親子表のメモリーを確保出来ない場合
 * @throws std::length_error 親子表の要素数が上限を超える場合
 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
 */
std::optional<uint32_t> SyntaxParser::EmptyBlockAt(const ParsedTree &Src) {
	// 未解析ソースの空の判定の返戻
	if(!Src.IsParsed()) return std::nullopt;
	Src.RecordNodeRelations();
	// 親子表の同じ訪問で確定した欠落本体の位置の返戻
	return Src.Syntax.Relations->EmptyBlock;
}

/**
 * 終端を持たないヒアドキュメントの取得関数（整形仕様 5.4，9.1）
 * パーサーは入力の終わりを終端と読むが，処理系は実在する終端の行を要する（空の引用名は空の行を終端とする）
 * ノード数 N に対し O(N)
 * @param Src 解析済のソース
 * @return 最初の終端を持たない本文の開始の記号の始まりと其の本文の始まり（無ければ空）
 * @throws std::bad_alloc 開始の記録のメモリーを確保出来ない場合
 * @throws std::length_error 開始の記録の要素数が上限を超える場合
 */
std::optional<std::pair<uint32_t, uint32_t>> SyntaxParser::MissingDeferredEndAt(const ParsedTree &Src) {
	// 開始の記号の始まりと，其の引用名が空か
	std::vector<std::pair<uint32_t, bool>> Beginnings;
	// 本文の始まり
	std::vector<uint32_t> Bodies;
	// 読んだ終端の数と，最初の終端を持たない本文
	size_t Ends = 0;
	std::optional<std::pair<uint32_t, uint32_t>> Missing;
	HasDescendantOf(
		Src.GetRoot(),
		[&](const TSNode Node) -> bool {
			// ヒアドキュメントの引用名の検査
			if(Src.Is(Node, Core::Role::HeredocBeginning)) {
				const std::string_view Header = Src.GetView(Node);
				const size_t Quote = Header.find_first_of("'\"`");
				Beginnings.push_back(
					{Src.GetStart(Node), Quote != std::string_view::npos && Quote + 2 == Header.size() && Header[Quote] == Header.back()}
				);
			}
			if(Src.Is(Node, Core::Role::DeferredLiteralBody)) Bodies.push_back(Src.GetStart(Node));
			// 終端以外は開始と本体の対応を記録して次へ進む返戻
			if(!Src.Is(Node, Core::Role::DeferredLiteralEnd)) return false;
			// 同じ順の開始との対応
			const uint32_t Start = Src.GetStart(Node);
			const bool IsEmptyName = Ends < Beginnings.size() && Beginnings[Ends].second;
			const uint32_t Opener = Ends < Beginnings.size() ? Beginnings[Ends].first : Start;
			++Ends;
			// 空の引用名の実在する行又は実在する終端の場合の未欠落の返戻
			if(
				Src.GetEnd(Node) != Start || IsEmptyName && Start < Src.size() &&
				(Src[Start] == '\n' || Src[Start] == '\r' && Start + 1 < Src.size() && Src[Start + 1] == '\n')
			) return false;
			Missing = {Opener, Src.GetStart(ts_node_parent(Node))};
			// 原文の終端を持たない本文を見付けた事の返戻
			return true;
		}
	);
	// 終端の無い開始（終端の数が開始より少ない）は其の本文（無ければ入力の終わり）を本文の始まりとする
	if(!Missing && Ends < Beginnings.size()) {
		Missing = {Beginnings[Ends].first, Ends < Bodies.size() ? Bodies[Ends] : static_cast<uint32_t>(Src.size())};
	}
	// 終端を持たない本文の返戻
	return Missing;
}

/**
 * 中身を持つトークンのノードかの判定関数（整形仕様 5.4）
 * パーサーが１つのトークンと読んだ名前付の葉（正規表現・数値・名前等）と，文字列・正規表現（区切の字を子に持つ物を含む）・リテラルの内部・コメントのノードは，其の中の記法の字をコードの開きと読まない
 * 利用者定義の演算子の葉は，名前付でも記号の並びで，其の字をコードの記号と読む
 * O(1)
 * @param Src 解析済のソース
 * @param Node 判定するノード
 * @return 中身を持つトークンのノードなら `true`
 */
bool SyntaxParser::IsContentLexeme(const ParsedTree &Src, const TSNode Node) {
	// 欠落でもエラーでも演算子でもない名前付の葉か，中身を持つ役割のノードかの返戻
	return ts_node_is_named(Node) && !ts_node_child_count(Node) && !Src.IsMissing(Node) && !Src.IsError(Node) &&
	!Src.Is(Node, Core::Role::UserDefinedOperator) || Src.Is(Node, Core::Role::StrLikeAll) || Src.Is(Node, Core::Role::Regex) ||
	Src.Is(Node, Core::Role::RegexLiteralNode) || Src.Is(Node, Core::Role::LiteralInterior) || Src.Is(Node, Core::Role::Comment);
}

/**
 * タグを持つドキュメントの閉じない属性値の開きの取得関数（整形仕様 5.4）
 * HTML の構文解析のトークン化の通り，開始タグは `<` の直後，終了タグは `</` の直後が ASCII の英字の時だけ始まり，引用符は属性の `=` の後だけで値を始め，値の中の `>` はタグを閉じない
 * コメント，内容を文字として読む要素の中身と，宣言等の英字で始まらない記法は読み飛ばし，サーバー側のタグは１つの字として読む
 * 原文長 B に対し O(B)
 * @param Src 解析済のソース
 * @return 原文の終わり迄閉じない属性値の開きの引用符の位置（無ければ空）
 */
std::optional<uint32_t> SyntaxParser::UnclosedAttributeValAt(const ParsedTree &Src) {
	const ReadingRules &Rules = Src.GetReading();
	const Core::NotationRules &Notation = Src.GetRules().Notation;
	const std::string_view Text = Src.GetCodeText();
	const std::string_view CommentOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::HtmlBlock);
	const std::string_view CommentClose = Core::CommentRepository::GetCloserOf(CommentNotation::HtmlBlock);
	const auto IsNameStart = [Text](const size_t At) -> bool {
		// タグの名前を始める ASCII の英字かの返戻
		return At < Text.size() && (Text[At] >= 'A' && Text[At] <= 'Z' || Text[At] >= 'a' && Text[At] <= 'z');
	};
	bool CanCloseServerTag = true; // 後にサーバー側のタグの閉じが在り得るか
	// サーバー側のタグの全体又は１字の後への移動
	const auto Step = [&Rules, Text, &CanCloseServerTag](const size_t At) -> size_t {
		if(CanCloseServerTag && Text.substr(At).starts_with(Rules.ServerTagOpen)) {
			const size_t Close = Text.find(Rules.ServerTagClose, At + Rules.ServerTagOpen.size());
			// 閉じの後の位置の返戻
			if(Close != std::string_view::npos) return Close + Rules.ServerTagClose.size();
			CanCloseServerTag = false;
		}
		// 次の字の位置の返戻
		return At + 1;
	};
	HtmlNameBuf NameBuf;
	for(size_t Pos = 0; (Pos = Text.find('<', Pos)) != std::string_view::npos;) {
		if(Text.substr(Pos).starts_with(CommentOpen)) {
			const size_t OpenEnd = Pos + CommentOpen.size(), Close = Text.find(CommentClose, OpenEnd - Notation.MarkupCommentCloseOverlap);
			const size_t AltClose = Text.substr(0, Close).find(Notation.MarkupCommentAltClose, OpenEnd);
			// 閉じないコメントの後に属性値が無い事の返戻
			if(Close == std::string_view::npos && AltClose == std::string_view::npos) return std::nullopt;
			Pos = AltClose == std::string_view::npos ? Close + CommentClose.size() : AltClose + Notation.MarkupCommentAltClose.size();
			continue;
		}
		const bool IsEnd = Text.substr(Pos).starts_with(Rules.RawTextEndOpen);
		const size_t NameStart = Pos + (IsEnd ? Rules.RawTextEndOpen.size() : 1);
		if(!IsNameStart(NameStart)) {
			// 宣言・処理命令・名前の無い終了タグは次の `>` で終わり，其の他の `<` は本文の字
			if(IsEnd || Text.substr(Pos + 1).starts_with('!') || Text.substr(Pos + 1).starts_with('?')) Pos = Text.find('>', Pos);
			else Pos = Step(Pos);
			if(Pos == std::string_view::npos) break;
			continue;
		}
		size_t At = std::min(Text.find_first_of(Rules.RawTextNameTerminators, NameStart), Text.size());
		const std::string_view Name = HtmlLowerName(Text.substr(NameStart, At - NameStart), NameBuf);
		// 属性の並び
		while(At < Text.size() && Text[At] != '>') {
			if(IsCssWhitespace(Text[At]) || Text[At] == '/') {
				++At;
				continue;
			}
			// 名前の先頭の `=` は名前の字
			At = Step(At);
			while(At < Text.size() && !IsCssWhitespace(Text[At]) && Text[At] != '/' && Text[At] != '>' && Text[At] != '=') At = Step(At);
			while(At < Text.size() && IsCssWhitespace(Text[At])) ++At;
			if(At == Text.size() || Text[At] != '=') continue;
			++At;
			while(At < Text.size() && IsCssWhitespace(Text[At])) ++At;
			if(At < Text.size() && Rules.AttributeValQuotes.find(Text[At]) != std::string_view::npos) {
				const size_t Open = At++;
				while(At < Text.size() && Text[At] != Text[Open]) At = Step(At);
				// 閉じない属性値の開きの返戻
				if(At >= Text.size()) return static_cast<uint32_t>(Open);
				++At;
			} else while(At < Text.size() && !IsCssWhitespace(Text[At]) && Text[At] != '>') At = Step(At);
		}
		Pos = At;
		if(IsEnd || At >= Text.size()) continue;
		// 内容を文字として読む要素の中身の読飛し（終了タグは次の走査で読む）
		const bool IsEscapable = Name == Rules.RawTextEscapeElement;
		if(IsEscapable || Name == Rules.RawTextPlainElement || GrammarProfile::GetMarkupTraits(Name) & GrammarProfile::Raw) {
			const size_t Close = ParseAdapter::FindRawTextClose(Rules, Text.substr(At), Name).Pos;
			// 終わりの無い中身の後に属性値が無い事の返戻
			if(Close == std::string_view::npos) return std::nullopt;
			Pos = At + Close;
		}
	}
	// 閉じない属性値が無い事の返戻
	return std::nullopt;
}

/**
 * コードの中の閉じの無いコメントの開きの取得関数（整形仕様 5.4，9.1）
 * コードの中の開きは処理系が必ずコメントの始まりと読む為，パーサーが閉じの無いコメントと読んだ時と，コードの記号のトークンと読んだ時は構文を確定出来ない
 * 記法の登録で閉じを持つ全ての記法（囲み・埋込ドキュメント・コメントタグ・山括弧のコメント）を同じ規則で読み，行頭の語で開閉する記法は行頭の語の開きと閉じだけを数える
 * 閉じる別の記号と，閉じの記号が開きの記号の末尾と共有出来る字数は，記法の登録に従う
 * 開きの字を含む構文のノードの種別で決め，中身を持つトークンのノードの中の開き（閉じの記号の字で始まる物を含む）は数えない
 * - コメントのノードが開きで始まり，閉じで終わらず中に閉じが無いか原文の終わり迄続く（ネストした記法で閉じが足りない）
 * - 中身を持つトークンでない葉が開きで始まるか，開きの頭だけの葉の直後から開きの残りを含むノードが始まり，其の後の原文に閉じが無い
 * - エラーのノードの子の間の間隙でパーサーが読み飛ばし，行コメントの中に無く，其の間隙の中に閉じが無い開き（間隙の中で閉じる物は，外部の走査がトークンと共に読み飛ばしたコメント）
 * 開きの最初の字と最後の字を含む最も小さいノードは，前順の親子表を其の位置の昇順と並べて１度だけ走査し，覆い得るノードの積上の頂から決める（各ノードを積み降ろすのは１度だけ）
 * コメントのノードは祖先を辿る途中の各ノードへ答を控え，同じノードを２度辿らない
 * 親子表を記録した答は同じ世代の親子表に置き，以後の照会は其の答を返す（答は木の差替と本文の編集で親子表と共に失効する）
 * 初回は原文の長さ B，ノード数 N，開きの数 K，閉じを持つ記法の数 M に対し O(M(B + N) + K log K)，親子表に答を置いた後は O(1)
 * @param Src 解析済のソース
 * @return 最初の閉じの無い開きの位置（無ければ空）
 * @throws std::bad_alloc 直接親の表又は開きの位置の列を確保出来ない場合
 * @throws std::length_error 直接親の表又は開きの位置の列の要素数が上限を超える場合
 * @throws std::out_of_range 照会するノードの記録番号が親子表の範囲外の場合
 */
std::optional<uint32_t> SyntaxParser::UnclosedCommentAt(const ParsedTree &Src) {
	// 未解析ソースの返戻
	if(!Src.IsParsed()) return std::nullopt;
	// 同じ世代で求めた答の返戻
	if(Src.HasRecordedRelations() && Src.Syntax.Relations->UnclosedComment) return *Src.Syntax.Relations->UnclosedComment;
	// 閉じを持つコメントの記法の開きと閉じ
	struct ClosedNotation {
		std::string_view Open; // 開きの記号
		std::string_view Close; // 閉じの記号
		bool IsLineHead; // 開きと閉じが行頭の語か
		std::string_view AltClose{}; // 閉じる別の記号（無ければ空）
		uint8_t Overlap = 0; // 閉じの記号が開きの記号の末尾と共有出来る字数
	};
	const Core::NotationRules &Notation = Src.GetRules().Notation;
	std::vector<ClosedNotation> Registered, Notations;
	std::vector<std::string_view> LineOpeners; // 行の終わりで閉じる記法の開きの記号
	for(const Core::AvailableNotation &Available : Notation.AvailableNotations) {
		const std::string_view Open = Core::CommentRepository::GetOpenerOf(Available.Notation);
		if(const std::string_view Close = Core::CommentRepository::GetCloserOf(Available.Notation); !Close.empty()) {
			Registered.push_back(
				{
					Open,
					Close,
					Available.Notation == CommentNotation::RubyEmbeddedDocument,
					Notation.MarkupCommentAltClose,
					Notation.MarkupCommentCloseOverlap
				}
			);
		} else if(!Open.empty()) LineOpeners.push_back(Open);
	}
	// 同じ閉じで短い開きを頭に持つ記法の開きは，其の短い開きの位置で読む
	for(const ClosedNotation &Longer : Registered) if(
		std::ranges::none_of(
			Registered,
			[&Longer](const ClosedNotation &Shorter) -> bool {
				// 同じ閉じで短い開きが頭かの返戻
				return Shorter.Close == Longer.Close && Shorter.Open.size() < Longer.Open.size() && Longer.Open.starts_with(Shorter.Open);
			}
		)
	) Notations.push_back(Longer);
	// 閉じを持つ記法の無い文法の返戻
	if(Notations.empty()) return std::nullopt;
	const std::string_view Text = Src.GetCodeText();
	// 記法の記号が位置から始まるか（行頭の語の記法は行頭の語だけ）
	const auto IsWordAt = [&Text](const ClosedNotation &Pair, const std::string_view Word, const size_t At) -> bool {
		// 記号が位置から始まり，行頭の語の記法なら其の行頭の語かの返戻
		return Pair.IsLineHead ?
		(!At || Text[At - 1] == '\n') && Core::CommentRepository::IsLineHeadWord(Text.substr(At), Word) :
		Text.substr(At).starts_with(Word);
	};
	// 記法の閉じの記号と，其の記号が開きの記号の末尾と共有出来る字数（別の閉じの記号は共有しない）
	const auto ClosersOf = [](const ClosedNotation &Pair) -> std::array<std::pair<std::string_view, size_t>, 2> {
		// 閉じと別の閉じの返戻
		return {{{Pair.Close, Pair.Overlap}, {Pair.AltClose, 0}}};
	};
	// 開きの終わりから範囲の終わり迄の最初の閉じの位置（無ければ `npos`）
	const auto FindCloser =
	[&Text, &IsWordAt, &ClosersOf](const ClosedNotation &Pair, const size_t OpenEnd, const size_t To) -> size_t {
		const std::string_view Range = Text.substr(0, To);
		size_t First = std::string_view::npos;
		for(const auto &[Close, Shared] : ClosersOf(Pair)) {
			if(Close.empty()) continue;
			for(
				size_t At = Range.find(Close, OpenEnd - Shared);
				At != std::string_view::npos && At < First;
				At = Range.find(Close, At + 1)
			) {
				if(!IsWordAt(Pair, Close, At)) continue;
				First = At;
				break;
			}
		}
		// 範囲の中の最初の閉じの返戻
		return First;
	};
	// 開きの位置と其の記法の番号（開きの位置の昇順）と，記法毎に閉じが閉じれる開きの終わりの上限（其の値未満で終わる開きを閉じれ，閉じが無ければ０）
	std::vector<std::pair<uint32_t, uint32_t>> Openers;
	std::vector<size_t> LastReaches(Notations.size(), 0);
	for(uint32_t Kind = 0; Kind < Notations.size(); ++Kind) {
		const ClosedNotation &Pair = Notations[Kind];
		for(size_t At = Text.find(Pair.Open); At != std::string_view::npos; At = Text.find(Pair.Open, At + 1)) {
			if(IsWordAt(Pair, Pair.Open, At)) Openers.emplace_back(static_cast<uint32_t>(At), Kind);
		}
		for(const auto &[Close, Shared] : ClosersOf(Pair)) {
			if(Close.empty()) continue;
			for(size_t At = Text.find(Close); At != std::string_view::npos; At = Text.find(Close, At + 1)) if(IsWordAt(Pair, Close, At)) {
				LastReaches[Kind] = std::max(LastReaches[Kind], At + Shared + 1);
			}
		}
	}
	// 開きの無い原文の返戻
	if(Openers.empty()) return std::nullopt;
	std::ranges::sort(Openers);
	// 開きの最初の字と最後の字の位置と其の覆うノードの記録先（開き毎に２つずつ）を位置の昇順に並べた列
	std::vector<std::pair<uint32_t, uint32_t>> Positions;
	for(uint32_t Idx = 0; Idx < Openers.size(); ++Idx) {
		const auto [At, Kind] = Openers[Idx];
		Positions.emplace_back(At, Idx << 1);
		Positions.emplace_back(At + static_cast<uint32_t>(Notations[Kind].Open.size()) - 1, (Idx << 1) + 1);
	}
	std::ranges::sort(Positions);
	Src.RecordNodeRelations();
	const std::vector<ParsedTree::NodeRelation> &Records = Src.Syntax.Relations->Parents.Records;
	const uint32_t Count = static_cast<uint32_t>(Records.size());
	// 各位置の字を含む最も小さいノード（前順で最後に其の字を覆うノードで，覆うノードが無ければ根の０）と，前順で後のノードに終わりの遅く無いノードを除いた覆い得るノード（底から頂へ前順は進み，終わりは早まる）の記録番号
	std::vector<uint32_t> Covers(Positions.size(), 0), Open;
	for(size_t Relation = 0, Idx = 0; Idx < Positions.size(); ++Relation) {
		// 次のノードの始まり（全てのノードを積んだ後は番兵）
		const uint32_t Start = Relation < Count ? Src.GetNodeAt(Relation).GetStart() : std::numeric_limits<uint32_t>::max();
		for(; Idx < Positions.size() && Positions[Idx].first < Start; ++Idx) {
			// 位置の前で終わるノードは後の位置も覆わない
			while(!Open.empty() && Src.GetNodeAt(Open.back()).End <= Positions[Idx].first) Open.pop_back();
			if(!Open.empty()) Covers[Positions[Idx].second] = Open.back();
		}
		if(Relation < Count) {
			const uint32_t End = Src.GetNodeAt(Relation).End;
			while(!Open.empty() && Src.GetNodeAt(Open.back()).End <= End) Open.pop_back();
			Open.push_back(static_cast<uint32_t>(Relation));
		}
	}
	// 記録毎の自身又は最も近い祖先のコメントの記録番号（未決は最大値，無ければ記録の数）と，答の未決の祖先を辿った途中の記録番号
	std::vector<uint32_t> Comments(Count, std::numeric_limits<uint32_t>::max()), Path;
	// 祖先を未決のノードの間だけ辿り，通ったノードへ答を控えるコメントの取得
	const auto CommentOf = [&](const uint32_t Relation) -> uint32_t {
		Path.clear();
		uint32_t At = Relation;
		while(
			At < Count && Comments[At] == std::numeric_limits<uint32_t>::max() && !Src.Is(Src.GetNodeAt(At).Node, Core::Role::Comment)
		) {
			Path.push_back(At);
			At = Records[At].Parent;
		}
		const uint32_t Found = At >= Count ? Count : Comments[At] == std::numeric_limits<uint32_t>::max() ? At : Comments[At];
		if(At < Count) Comments[At] = Found;
		for(const uint32_t Passed : Path) Comments[Passed] = Found;
		// 最も近いコメントの記録番号の返戻
		return Found;
	};
	// エラーの子の間の間隙を頭から読んだ時の，最初の閉じの無い開きの位置（無ければ `npos`）
	const auto FindOpenInGap = [&Text, &Notations, &LineOpeners, &IsWordAt, &FindCloser](size_t At, const size_t To) -> size_t {
		while(At < To) {
			const std::string_view Rest = Text.substr(At, To - At);
			if(
				std::ranges::any_of(
					LineOpeners,
					[Rest](const std::string_view Opener) -> bool {
						// 行の終わりで閉じるコメントの始まりかの返戻
						return Rest.starts_with(Opener);
					}
				)
			) {
				At += std::min(Rest.find('\n'), Rest.size());
				continue;
			}
			const std::vector<ClosedNotation>::const_iterator Pair = std::ranges::find_if(
				Notations,
				[&IsWordAt, At](const ClosedNotation &Candidate) -> bool {
					// 閉じを持つ記法の開きの位置かの返戻
					return IsWordAt(Candidate, Candidate.Open, At);
				}
			);
			if(Pair == Notations.end()) {
				++At;
				continue;
			}
			const size_t Close = FindCloser(*Pair, At + Pair->Open.size(), To);
			// 間隙の中に閉じの無い開きの返戻
			if(Close == std::string_view::npos) return At;
			At = Close + Pair->Close.size();
		}
		// 閉じの無い開きの無い事の返戻
		return std::string_view::npos;
	};
	uint32_t ReadEnd = 0; // 頭から読み終えたエラーの間隙の終わり
	for(uint32_t Idx = 0; Idx < Openers.size(); ++Idx) {
		const auto [Start, Kind] = Openers[Idx];
		if(Start < ReadEnd) continue;
		const ClosedNotation &Pair = Notations[Kind];
		const TSNode Node = Src.GetNodeAt(Covers[Idx << 1]).Node;
		// 開きの字を含むノードの親（区切の記号を子のトークンに持つリテラルでは其のリテラル）と，開きの字を含むコメントのノード（記法の記号を子のトークンに持つ文法では其の祖先）の記録番号
		const uint32_t Owner = Records[Covers[Idx << 1]].Parent, CommentRelation = CommentOf(Covers[Idx << 1]);
		bool IsOpen = false;
		if(CommentRelation < Count) {
			const TSNode Comment = Src.GetNodeAt(CommentRelation).Node;
			const std::string_view Body = Src.GetView(Comment);
			const uint32_t End = Src.GetEnd(Comment);
			// 行頭の語の記法は中の閉じの行で，其の他は末尾の閉じで閉じたコメントとする
			const bool HasInside = FindCloser(Pair, Start + Pair.Open.size(), End) != std::string_view::npos;
			// 閉じの記号で終わり，閉じの記号が開きの記号と重ならないか
			const bool HasEnd = Pair.IsLineHead ? HasInside : std::ranges::any_of(
				ClosersOf(Pair),
				[&Body, &Pair](const std::pair<std::string_view, size_t> &Closer) -> bool {
					// 閉じの記号で閉じた本文かの返戻
					return !Closer.first.empty() && Body.size() >= Pair.Open.size() + Closer.first.size() && Body.ends_with(Closer.first);
				}
			);
			IsOpen =
			Src.GetStart(Comment) == Start && !HasEnd && (!HasInside || Text.find_first_not_of(" \t\r\n", End) == std::string_view::npos);
		} else if(ts_node_child_count(Node)) {
			if(!Src.IsError(Node)) continue;
			// 開きを含む間隙（前の子の終わり又はノードの始まりから，後の子の始まり又はノードの終わり迄）
			const std::span<const ParsedChild> Children = Src.GetChildrenAt(Covers[Idx << 1]);
			const std::span<const ParsedChild>::iterator After = std::ranges::upper_bound(Children, Start, {}, &ParsedChild::GetStart);
			ReadEnd = After == Children.end() ? Src.GetEnd(Node) : After->GetStart();
			const size_t GapOpener = FindOpenInGap(After == Children.begin() ? Src.GetStart(Node) : std::prev(After)->End, ReadEnd);
			// 同じ世代の親子表へ置いた，間隙の中の閉じの無い開きの位置の返戻
			if(GapOpener != std::string_view::npos) return Src.Syntax.Relations->UnclosedComment.emplace(static_cast<uint32_t>(GapOpener));
		} else if(
			!IsContentLexeme(Src, Node) && Src.GetStart(Node) == Start &&
			!(Owner < Count && Src.GetNodeAt(Owner).GetStart() < Start && IsContentLexeme(Src, Src.GetNodeAt(Owner).Node))
		) {
			// 中身を持つトークンでない記号のトークン又は子の無いエラーのノードで始まる開きの内，開きの頭と残りを別のノードへ分けた物は，其の後の原文に閉じが無い物だけを閉じの無い開きとする
			const std::string_view Leaf = Src.GetView(Node);
			IsOpen = Leaf.starts_with(Pair.Open) || Leaf.size() < Pair.Open.size() && Pair.Open.starts_with(Leaf) &&
			Src.GetNodeAt(Covers[(Idx << 1) + 1]).GetStart() == Start + Leaf.size() && LastReaches[Kind] <= Start + Pair.Open.size();
		}
		// 同じ世代の親子表へ置いた閉じの無い開きの位置の返戻
		if(IsOpen) return Src.Syntax.Relations->UnclosedComment.emplace(Start);
	}
	// 同じ世代の親子表へ置いた閉じの無い開きの無い事の返戻
	return Src.Syntax.Relations->UnclosedComment.emplace();
}

/**
 * 実在する宣言の区切で範囲を限定出来る初期値だけの欠落かの判定関数（整形仕様 5.4）
 * 宣言の直接子の数 C に対し O(C)
 * @param Src 解析結果
 * @param Node 判定する欠落のノード
 * @param Ancestors Node の祖先の並び（末尾が親）
 * @return 欠落値の後にカンマ又はセミコロンが実在する宣言の初期値なら `true`
 */
bool SyntaxParser::IsLocalMissingValue(const ParsedTree &Src, const TSNode Node, const std::span<const TSNode> Ancestors) {
	// 値の所属と宣言の境界を確定出来ない欠落の返戻
	if(!Src.GetReading().HasPreprocMacros || Ancestors.size() < 2) return false;
	const TSNode Parent = Ancestors.back(), Declaration = Ancestors[Ancestors.size() - 2];
	// 宣言の初期値以外の欠落の返戻
	if(
		!Src.Is(Parent, Core::Role::InitDeclarator) || !Src.Is(Declaration, Core::Role::TypedDecl) ||
		!ts_node_eq(Node, Src.GetFieldChild(Parent, Core::ChildRole::Val))
	) return false;
	const std::span<const ParsedChild> Siblings = Src.GetChildrenOf(Declaration);
	const ParsedChild *const Record = Src.FindRecordedNode(Parent);
	// 同じ世代の直接子へ対応しない場合の返戻
	if(!Record) return false;
	for(size_t Idx = static_cast<size_t>(Record - Siblings.data()) + 1; Idx < Siblings.size(); ++Idx) {
		const ParsedChild &Next = Siblings[Idx];
		if(Src.Is(Next.Node, Core::Role::Comment)) continue;
		// 欠落値の後にカンマ又はセミコロンが実在する事の返戻
		return !Next.IsMissing && (Src.Is(Next.Node, Core::Role::CommaToken) || Src.Is(Next.Node, Core::Role::StmtTerminatorToken));
	}
	// 宣言の区切を確認出来ない事の返戻
	return false;
}

/**
 * 回復で捨てた構文（コメントとエラーのラッパーを除く）を持つエラーかの判定関数
 * 直接子の数 C に対し O(C)
 * @param Src 親子表を記録済の解析結果
 * @param Relation 判定するエラーの記録番号
 * @return 名前付の構文を直接子に持てば `true`
 */
bool SyntaxParser::HasDiscardedSyntax(const ParsedTree &Src, const uint32_t Relation) {
	// 捨てた構文の子を持つかの返戻
	return std::ranges::any_of(
		Src.GetChildrenAt(Relation),
		[&Src](const ParsedChild &Child) -> bool {
			// 捨てた構文の子かの返戻
			return Child.IsNamed && !Src.Is(Child.Node, Core::Role::Comment) && !Src.IsError(Child.Node);
		}
	);
}

/**
 * 関数の見出の直下で構文を伴わずにトークンだけを捨てたエラーかの判定関数（整形仕様 5.4）
 * 記号でブロックを閉じる文法で，関数の見出の直下のエラーが構文を持たない場合は，其のトークンに続く型等を失い，見出と本体の境界を確定出来ない
 * エラーの直接子の数 C に対し O(C)
 * @param Src 親子表を記録済の解析結果
 * @param Relation 判定するノードの記録番号
 * @return 見出のトークンを失ったエラーなら `true`
 */
bool SyntaxParser::IsLostHeaderToken(const ParsedTree &Src, const uint32_t Relation) {
	const ReadingRules &Rules = Src.GetReading();
	const uint32_t Parent = Src.Syntax.Relations->Parents.Records[Relation].Parent;
	// インデント又は語でブロックを閉じる文法・エラーでないノード・関数の直下でないエラーの返戻
	if(
		Rules.HasIndentBlocks || Rules.HasKeywordClosedBlocks || !Src.IsError(Src.GetNodeAt(Relation).Node) ||
		Parent == std::numeric_limits<uint32_t>::max() || !Src.Is(Src.GetNodeAt(Parent).Node, Core::Role::NamedFunctionDef)
	) return false;
	// 構文を伴わずにトークンだけを捨てたかの返戻
	return !HasDiscardedSyntax(Src, Relation);
}

/**
 * コメントを除く次の兄弟の取得関数
 * ノードの直後に続くコメントの数 C に対し O(C + 1)
 * @param Src 親子表を記録済の解析結果
 * @param Relation ノードの記録番号
 * @return 後の兄弟の内でコメントでない最初の物（根と，後の兄弟の無いノードは `nullptr`）
 */
const ParsedChild *SyntaxParser::GetNextCodeSibling(const ParsedTree &Src, const uint32_t Relation) {
	const std::vector<ParsedTree::NodeRelation> &Records = Src.Syntax.Relations->Parents.Records;
	const uint32_t Owner = Records[Relation].Parent;
	// 根の返戻
	if(Owner == std::numeric_limits<uint32_t>::max()) return nullptr;
	const std::span<const ParsedChild> Siblings = Src.GetChildrenAt(Owner);
	// 次の兄弟からコメントを飛ばして読む（兄弟の中のノードの位置は親子表の格納先から引く）
	for(size_t Next = Records[Relation].Slot - Records[Owner].Begin + 1; Next < Siblings.size(); ++Next) {
		// コメントでない兄弟の返戻
		if(!Src.Is(Siblings[Next].Node, Core::Role::Comment)) return &Siblings[Next];
	}
	// 後の兄弟の無い事の返戻
	return nullptr;
}

/**
 * エラーの直下で `=` の直後に開く波括弧かの判定関数（整形仕様 5.4）
 * `=` の直後の波括弧は値を囲み，エラーの外で閉じても，其の閉じ迄の構文は文・宣言の並びでない
 * 波括弧の直前に続くコメントの数 C に対し O(C + 1)
 * @param Src 親子表を記録済の解析結果
 * @param Relation 波括弧の開きの記録番号
 * @return エラーが開いた値の波括弧なら `true`
 */
bool SyntaxParser::IsErrorValBrace(const ParsedTree &Src, const uint32_t Relation) {
	const std::vector<ParsedTree::NodeRelation> &Records = Src.Syntax.Relations->Parents.Records;
	const uint32_t Owner = Records[Relation].Parent;
	// 波括弧の開きでないトークンと，エラーの直下でない開きの返戻
	if(
		!Src.Is(Src.GetNodeAt(Relation).Node, Core::Role::OpeningBraceToken) || Owner == std::numeric_limits<uint32_t>::max() ||
		!Src.IsError(Src.GetNodeAt(Owner).Node)
	) return false;
	const std::span<const ParsedChild> Siblings = Src.GetChildrenAt(Owner);
	size_t Prev = Records[Relation].Slot - Records[Owner].Begin;
	while(Prev && Src.Is(Siblings[Prev - 1].Node, Core::Role::Comment)) --Prev;
	// 直前のトークンが `=` かの返戻
	return Prev && Src.Is(Siblings[Prev - 1].Node, Core::Role::AssignmentToken);
}

/**
 * 前処理の指示の葉の名前の取得関数
 * 指示は，文法と回復の状態に依り，記号のトークンか子を持たない前処理の節に為る
 * 指示の綴りの長さ B に対し O(B)
 * @param Src 親子表を記録済の解析結果
 * @param Node 親子表のノード
 * @return 指示の名前（指示の葉でなければ空）
 */
std::string_view SyntaxParser::ReadDirective(const ParsedTree &Src, const ParsedChild &Node) {
	// 指示でないノードの返戻
	if(
		Node.IsMissing || !Src.GetChildrenAt(Node.Relation).empty() ||
		!Src.Is(Node.Node, Core::Role::PreprocDirectiveOpen) && !Src.Is(Node.Node, Core::Role::PreprocDirectiveClose) &&
		!Src.Is(Node.Node, Core::Role::PreprocNode)
	) return {};
	const std::string_view Text = Src.GetView(Node.Node);
	// 指示の記号で始まる葉の名前の返戻（マクロの本文等の葉は指示でない）
	return Text.starts_with('#') ? ParseAdapter::ReadDirectiveName(Text) : std::string_view();
}

/**
 * 関数の後の兄弟が其の関数の本体と同じ記号で始まるかの判定関数（整形仕様 5.4）
 * 見出のトークンを失った関数では，パーサーが本体と読んだノードと後の兄弟の何方が本体かを文法の記号から決めれない
 * 木の深さ D と関数の直後に続くコメントの数 C に対し O(D + C)
 * @param Src 親子表を記録済の解析結果
 * @param Function 関数の記録番号
 * @return 本体の最初のトークンと同じ記号のトークンで後の兄弟（コメントを除く）が始まれば `true`
 */
bool SyntaxParser::HasBodyLikeFollower(const ParsedTree &Src, const uint32_t Function) {
	// ノードの最初のトークンの記号
	const auto FirstSymbol = [&Src](uint32_t Relation) -> TSSymbol {
		while(!Src.GetChildrenAt(Relation).empty()) Relation = Src.GetChildrenAt(Relation).front().Relation;
		// 最初の葉の記号の返戻
		return Src.GetNodeAt(Relation).Symbol;
	};
	const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Function);
	// 本体の無い関数の返戻
	if(Parts.empty()) return false;
	const ParsedChild *const Next = GetNextCodeSibling(Src, Function);
	// 後の兄弟が本体と同じ記号で始まるかの返戻
	return Next && FirstSymbol(Next->Relation) == FirstSymbol(Parts.back().Relation);
}

/**
 * 境界を確定出来ないエラー領域の記録関数（整形仕様 5.4）
 * エラーの回復がドキュメントを組み直す文法では全ての領域を，其の他の文法でもドキュメントの中に閉じない括弧が在れば其の開き以降に及ぶ領域を信頼しない
 * インデント又は語でブロックを閉じる文法では，エラーを含む最も大きい１行の構文が其の行の全体を占め，領域が語のトークンを含まない時だけブロックの境界を確定出来る
 * 文の並びの直下で文の区切が続く１行の構文は，同じ行で終わる前の兄弟と合わせて１つの文とし，其の文が行頭又は前の区切の後から始まる時も境界を確定出来る（本体の改行と文の折返の有無で信頼を変えない）
 * 記号でブロックを閉じる文法でも，見出・宣言子の内側のエラー，関数の見出の直下でトークンだけを捨てた回復，演算・実引数・型引数の間で構文を捨てた回復，値の波括弧を開いて外で閉じるエラーと，文・宣言の並びの直下で予約語を含むエラーは境界を確定出来ない
 * 予約語を名前の葉と読んで閉じた構文（並びの外のエラー・欠落を補った構文・関数の宣言子を確認出来ない定義）は，其の構文の終わりも確定出来ない
 * ノード数 N，エラー領域数 E，境界の空白の総長 B に対し O(N + E log(N + 1) + B)
 * @param Src 解析済のソース
 * @param Wide 境界を確定出来ないエラーのノードのマーカーの格納先（親子表の番号毎）
 * @return 境界を確定出来ないエラー領域が在れば `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
 */
bool SyntaxParser::MarkUntrustedErrors(const ParsedTree &Src, std::vector<uint8_t> &Wide) {
	// 構文の境界の読取規則の取得
	const ReadingRules &Rules = Src.GetReading();
	// 同じ世代の親子表と，其の訪問で数えた根を除く括弧の開閉数の差
	Src.RecordNodeRelations();
	const size_t Count = Src.GetRelationCount();
	const int Depth = Src.Syntax.Relations->OpenDepth;
	Wide.resize(Count);
	bool HasUntrusted = false;
	// エラーの回復がドキュメントを組み直す文法では，全てのエラーの境界を確定出来ない
	if(Rules.CanRecoveryRestructureDoc) {
		for(size_t Idx = 0; Idx < Count; ++Idx) if(Src.IsError(Src.GetNodeAt(Idx).Node)) Wide[Idx] = 1;
		// 全てのエラーの領域を信頼しない事の返戻
		return true;
	}
	// 閉じない括弧の開き以降に及ぶエラーは，其の括弧の内側に在り得て境界を確定出来ない（開きより前で終わるエラーは其の開きの有無で読みが変わらない）
	if(Depth > 0) {
		std::vector<uint32_t> Open; // 閉じて居ない括弧の開きの位置
		for(size_t Idx = 1; Idx < Count; ++Idx) {
			const TSNode Node = Src.GetNodeAt(Idx).Node;
			if(
				Src.Is(Node, Core::Role::OpeningBraceToken) || Src.Is(Node, Core::Role::OpeningBracketToken) ||
				Src.Is(Node, Core::Role::OpeningParenToken)
			) Open.push_back(Src.GetNodeAt(Idx).GetStart());
			else if(
				!Open.empty() && (
					Src.Is(Node, Core::Role::ClosingBraceToken) || Src.Is(Node, Core::Role::ClosingParenToken) ||
					Src.Is(Node, Core::Role::ClosingSquareToken)
				)
			) Open.pop_back();
		}
		const uint32_t FirstOpen = Open.empty() ? 0 : Open.front();
		for(size_t Idx = 0; Idx < Count; ++Idx) if(Src.IsError(Src.GetNodeAt(Idx).Node) && Src.GetNodeAt(Idx).End > FirstOpen) {
			Wide[Idx] = HasUntrusted = true;
		}
	}
	// 記号で閉じる文法でも，宣言子の破損とエラーへ取り込まれたキーワードは，エラー自身の境界を文境界と確定出来ない
	if(!Rules.HasIndentBlocks && !Rules.HasKeywordClosedBlocks) {
		std::vector<bool> IsInHeader(Count);
		// 終端を未だ見ない条件コンパイルの開き
		struct CondOpen {
			uint32_t Error; // 開きを直下に持つエラー（エラーの外の開きは最大値）
			uint32_t Bracket; // 最も内側の開きの括弧（無ければ最大値）
			uint32_t Holder; // エラーを除く最も内側の構文
			uint32_t Start; // 開きの位置
		};
		std::vector<CondOpen> Opens;
		std::vector<uint32_t> Brackets; // 閉じて居ない括弧の開き
		const ParsedTree::NodeRelations &Relations = *Src.Syntax.Relations;
		const auto FindHolder = [&Src, &Relations](uint32_t Relation) -> uint32_t {
			while(
				Src.IsError(Src.GetNodeAt(Relation).Node) && Relations.Parents.Records[Relation].Parent != std::numeric_limits<uint32_t>::max()
			) Relation = Relations.Parents.Records[Relation].Parent;
			// エラーを除く最も内側の構文又は根の返戻
			return Relation;
		};
		// 枝の切替・終端が，開きと同じ括弧の中に在り，開きの後に始まる構文の途中に無いかの判定
		const auto IsPaired = [&Src, &Brackets](const CondOpen &Open, const uint32_t Holder) -> bool {
			// 開きと対を成すかの返戻
			return Open.Bracket == (Brackets.empty() ? std::numeric_limits<uint32_t>::max() : Brackets.back()) &&
			Src.GetNodeAt(Holder).GetStart() <= Open.Start;
		};
		// 対を成さない開きのエラーと，関数の見出の中で開いて外で閉じるエラー（関数の本体を条件の枝で選び，関数の終わりも確定出来ない）の記録
		const auto MarkOpen = [&Wide, &IsInHeader, &HasUntrusted](const CondOpen &Open) -> void {
			// エラーの外の開きの終了
			if(Open.Error == std::numeric_limits<uint32_t>::max()) return;
			Wide[Open.Error] = IsInHeader[Open.Error] ? 3 : 1;
			HasUntrusted = true;
			// 終了
			return;
		};
		// 予約語の子（回復が予約語を受理しない状態のトークンを名前の葉と読んだ物を含み，節見出の語を除く）の記録番号の取得（無ければ最大値）
		const auto FindKeywordChild = [&Src](const uint32_t Relation, const bool IsNamedOnly) -> uint32_t {
			for(const ParsedChild &Child : Src.GetChildrenAt(Relation)) {
				// 回復が名前の葉と読んだ予約語は，同じ綴りの文法のトークンの役割で判定
				const std::string_view Token = Src.GetView(Child.Node);
				const Core::RoleSet *const Roles =
				Child.IsNamed && Src.GetChildrenAt(Child.Relation).empty() ? Src.GetRules().GetTokenRoles(Token) : nullptr;
				if(
					Child.IsMissing || IsNamedOnly && !Child.IsNamed || (
						Child.IsNamed ?
						!Roles || Roles->test(static_cast<size_t>(Core::Role::SectionKeyword)) :
						Src.Is(Child.Node, Core::Role::SectionKeyword)
					)
				) continue;
				// 予約語の子の記録番号の返戻
				if(!Token.empty() && (std::isalpha(static_cast<unsigned char>(Token.front())) || Token.front() == '_')) return Child.Relation;
			}
			// 予約語の子の無い事の返戻
			return std::numeric_limits<uint32_t>::max();
		};
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			const ParsedChild &Node = Src.GetNodeAt(Idx);
			const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
			const TSNode ParentNode = Parent == std::numeric_limits<uint32_t>::max() ? TSNode{} : Src.GetNodeAt(Parent).Node;
			IsInHeader[Idx] = Parent != std::numeric_limits<uint32_t>::max() && (
				IsInHeader[Parent] || Src.Is(ParentNode, Core::Role::FunctionDef) &&
				(Src.IsHeaderField(ParentNode, Node.Node) || ts_node_eq(Src.GetFieldChild(ParentNode, Core::ChildRole::Declarator), Node.Node))
			);
			// 予約語を名前の葉と読んで閉じた構文（欠落を補った構文・関数の宣言子を確認出来ない定義）は，予約語の構文が後の兄弟へ続き得る為に終わりを確定出来ない
			if(
				Node.IsMissing && Parent != std::numeric_limits<uint32_t>::max() &&
				FindKeywordChild(Parent, true) != std::numeric_limits<uint32_t>::max()
			) {
				Wide[Idx] |= 2;
				HasUntrusted = true;
			} else if(
				const uint32_t Keyword = Relations.HasFunctionDefFacts && Src.Is(Node.Node, Core::Role::FunctionDef) && std::ranges::find(
					Relations.MalformedFunctionDefs,
					std::pair<uint32_t, uint32_t>(Src.GetStart(Node.Node), Src.GetEnd(Node.Node))
				) != Relations.MalformedFunctionDefs.end() ?
				FindKeywordChild(static_cast<uint32_t>(Idx), true) :
				std::numeric_limits<uint32_t>::max();
				Keyword != std::numeric_limits<uint32_t>::max()
			) {
				Wide[Keyword] |= 2;
				HasUntrusted = true;
			}
			if(!Src.IsError(Node.Node)) {
				if(
					Src.Is(Node.Node, Core::Role::OpeningBraceToken) || Src.Is(Node.Node, Core::Role::OpeningBracketToken) ||
					Src.Is(Node.Node, Core::Role::OpeningParenToken)
				) Brackets.push_back(static_cast<uint32_t>(Idx));
				else if(
					!Brackets.empty() && (
						Src.Is(Node.Node, Core::Role::ClosingBraceToken) || Src.Is(Node.Node, Core::Role::ClosingParenToken) ||
						Src.Is(Node.Node, Core::Role::ClosingSquareToken)
					)
				) {
					// 値の波括弧を開いたエラーは，其の対をエラーの外で閉じれば，其のエラー自身の範囲で値の境界を確定出来ない
					if(
						const uint32_t Holder = Relations.Parents.Records[Brackets.back()].Parent;
						Src.Is(Node.Node, Core::Role::ClosingBraceToken) && IsErrorValBrace(Src, Brackets.back()) &&
						Node.GetStart() >= Src.GetNodeAt(Holder).End
					) {
						Wide[Holder] |= 1;
						HasUntrusted = true;
					}
					Brackets.pop_back();
				}
				// 条件コンパイルの開きと終端は，構文の親に依らず入力の順に対を取る
				const std::string_view Name = Parent == std::numeric_limits<uint32_t>::max() ? std::string_view() : ReadDirective(Src, Node);
				if(Name.empty()) continue;
				const uint32_t Holder = FindHolder(Parent);
				if(std::ranges::find(Rules.CondDirectives, Name) != Rules.CondDirectives.end()) {
					Opens.push_back(
						{
							Src.IsError(ParentNode) ? Parent : std::numeric_limits<uint32_t>::max(),
							Brackets.empty() ? std::numeric_limits<uint32_t>::max() : Brackets.back(),
							Holder,
							Node.GetStart()
						}
					);
				} else if(Name == Rules.CondEndDirective && !Opens.empty()) {
					const CondOpen Open = Opens.back();
					Opens.pop_back();
					// 対を成さない開きと，見出の中のエラーの始まりで開いて別の構文の中で閉じる開きの記録
					if(
						!IsPaired(Open, Holder) ||
						Holder != Open.Holder && Open.Error != std::numeric_limits<uint32_t>::max() && IsInHeader[Open.Error] &&
						Src.GetNodeAt(Open.Error).GetStart() == Open.Start
					) MarkOpen(Open);
				}
				continue;
			}
			// 型・属性・仮引数を確定出来ない見出は，外側の構文単位で保護する
			bool IsUntrusted = IsInHeader[Idx];
			// 枝の切替・終端の行で始まるエラーは，開きと対を成す時と，入力に開きの無い時だけ，其のエラー自身の範囲に閉じる
			if(const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Idx); !Parts.empty() && !Opens.empty()) {
				const std::string_view Name =
				Parts.front().GetStart() == Node.GetStart() ? ReadDirective(Src, Parts.front()) : std::string_view();
				const bool IsSwitch = !Name.empty() && (
					Name == Rules.CondEndDirective ||
					std::ranges::find(Rules.CondAlternativeDirectives, Name) != Rules.CondAlternativeDirectives.end()
				);
				IsUntrusted = IsUntrusted || IsSwitch && !IsPaired(Opens.back(), FindHolder(static_cast<uint32_t>(Idx)));
			}
			// 回復で捨てた構文がコメントやエラーのラッパーでないか
			const bool HasDiscarded = Parent != std::numeric_limits<uint32_t>::max() && HasDiscardedSyntax(Src, static_cast<uint32_t>(Idx));
			const std::span<const ParsedChild> Children =
			Parent == std::numeric_limits<uint32_t>::max() ? std::span<const ParsedChild>() : Src.GetChildrenAt(Parent);
			const uint32_t Slot = Parent == std::numeric_limits<uint32_t>::max() ?
			0 :
			Src.Syntax.Relations->Parents.Records[Idx].Slot - Src.Syntax.Relations->Parents.Records[Parent].Begin;
			// 関数の見出の直下で構文を伴わずにトークンだけを捨てたエラーは，其のトークンに続く型等を失い，見出と本体の境界を確定出来ない
			// 関数の後の兄弟が本体と同じ記号で始まる時は，本体も確定出来ない（後の兄弟を本体と読める為，関数の終わりを確定出来ないマーカーを足す）
			const bool IsLost = IsLostHeaderToken(Src, static_cast<uint32_t>(Idx));
			IsUntrusted = IsUntrusted || IsLost;
			if(IsLost && HasBodyLikeFollower(Src, Parent)) Wide[Idx] |= 2;
			// 構文を捨てた回復の直後の子を親の型（複合リテラル・型変換の型等）と読んだ木は，エラーを越えて型の関係を決めた物の為，前後の読みも同じ単位で保護
			if(!IsUntrusted && HasDiscarded) {
				const ParsedChild *const Next = GetNextCodeSibling(Src, static_cast<uint32_t>(Idx));
				IsUntrusted = Next && ts_node_eq(Src.GetFieldChild(ParentNode, Core::ChildRole::Type), Next->Node);
			}
			// 被演算子・要素の間で回復が別の構文を捨てた場合は，前後の読みも同じ単位で保護
			if(
				!IsUntrusted && HasDiscarded && (
					Src.Is(ParentNode, Core::Role::ArgSeq) || Src.Is(ParentNode, Core::Role::AngleBracketList) ||
					Src.Is(ParentNode, Core::Role::BinaryOperation) || Src.Is(ParentNode, Core::Role::CommaExpr)
				)
			) {
				size_t Before = Slot, After = Slot + 1;
				while(Before && (!Children[Before - 1].IsNamed || Src.Is(Children[Before - 1].Node, Core::Role::Comment))) --Before;
				while(After < Children.size() && (!Children[After].IsNamed || Src.Is(Children[After].Node, Core::Role::Comment))) ++After;
				IsUntrusted =
				Before && After < Children.size() && !Src.IsError(Children[Before - 1].Node) && !Src.IsError(Children[After].Node);
			}
			// 文・宣言の並びの直下のエラーの予約語は前後の文へ作用し得る
			// 並びの外のエラーは既存の所有構文の内側に閉じるが，回復が名前の葉と読んだ予約語は其の構文が後の兄弟へ続き得る為，其のエラーを持つ構文の終わりも確定出来ない
			if(
				const bool IsInList = !Parent || Src.Is(ParentNode, Core::Role::DeclSeq) || Src.Is(ParentNode, Core::Role::StmtHost) ||
				Src.Is(ParentNode, Core::Role::PreprocBranch);
				!IsUntrusted && Parent != std::numeric_limits<uint32_t>::max() &&
				FindKeywordChild(static_cast<uint32_t>(Idx), !IsInList) != std::numeric_limits<uint32_t>::max()
			) {
				// 並びの直下の予約語を含むエラーは，前の完結した文との始まりの境界を確定出来，終わりの境界だけを確定出来ない（４のビット）
				Wide[Idx] |= IsInList ? 4 : 3;
				HasUntrusted = true;
				continue;
			}
			if(IsUntrusted) {
				Wide[Idx] |= 1;
				HasUntrusted = true;
			}
		}
		// 終端の無い条件コンパイルの開きのエラー
		for(const CondOpen &Open : Opens) MarkOpen(Open);
		// 既存の囲みで範囲を限定出来ないエラーの有無の返戻
		return HasUntrusted;
	}
	const std::string &Text = Src;
	// 破損ノードの論理行の範囲
	struct ErrorLine {
		TSNode Error; // 判定する破損のノード
		TSNode Line; // 同じ論理行を所有する構文のノード
	};
	std::vector<ErrorLine> Errors;
	std::vector<uint32_t> Words;
	std::vector<TSNode> DeferredStarts; // 後の行に本文を置くリテラルの開始（原文順）
	std::unordered_map<uint32_t, uint32_t> CommentEnds;
	// 同じ論理行の判定
	const auto IsSingleLine = [](const TSNode Node) -> bool {
		// 改行を含まない範囲の判定結果の返戻
		return ts_node_start_point(Node).row == ts_node_end_point(Node).row;
	};
	const TSNode Root = Src.GetRoot();
	std::vector<TSNode> LineOwners{IsSingleLine(Root) ? Root : TSNode{}};
	WalkChildrenCursor(
		Root,
		[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
			// 祖先毎の行の所有者の更新
			LineOwners.resize(Ancestors.size());
			const TSNode Parent = Ancestors.back(), Above = LineOwners.back();
			const TSNode Owner = !IsSingleLine(Parent) ? TSNode{} : ts_node_is_null(Above) ? Parent : Above;
			LineOwners.push_back(Owner);
			if(Src.Is(Node, Core::Role::Error)) Errors.push_back({Node, IsSingleLine(Node) && !ts_node_is_null(Owner) ? Owner : Node});
			if(Src.Is(Node, Core::Role::Comment)) CommentEnds.emplace(Src.GetStart(Node), Src.GetEnd(Node));
			if(Src.Is(Node, Core::Role::DeferredLiteralStart)) DeferredStarts.push_back(Node);
			if(!ts_node_is_named(Node) && !ts_node_child_count(Node)) {
				if(const std::string_view Word = Src.GetView(Node); !Word.empty() && std::isalpha(static_cast<unsigned char>(Word.front()))) {
					Words.push_back(Src.GetStart(Node));
				}
			}
			// 子を辿る事の返戻
			return true;
		}
	);
	// エラー領域自身が根である場合は祖先を持たない
	if(Src.Is(Root, Core::Role::Error)) Errors.insert(Errors.begin(), {Root, Root});
	const std::string_view Terminator = Src.GetRules().GetSpelling(Core::Word::StmtEnd);
	TSNode LastLine = {}; // 前に調べた構文
	bool IsLastBodyStmt = false; // 前に調べた構文が，区切で終わる文の終わりか
	// 構文が，文の並びの中で行頭又は文の区切の後から始まり，文の区切で終わる１行の文の終わりかの判定
	// パーサーは文の途中のエラーで，文の前の部分・エラー・区切を兄弟へ分け得る（区切の無い行の終わりでは，文が後の行へ続き得る為に終わりを確定しない）
	// @param Line 調べる構文
	// @param Deferred 構文より前で始まる，後の行に本文を置くリテラルの開始（原文順）
	// @return 文の終わりなら `true`
	const auto IsBodyStmtEnd =
	[&Src, &Text, &Rules, Terminator](const TSNode Line, const std::span<const TSNode> Deferred) -> bool {
		const ParsedChild *const Record = Src.FindRecordedNode(Line);
		// 区切で終わらない構文の返戻
		if(!Record || !std::string_view(Text).substr(TextEdit::SkipSpaceRight(Text, Rules, Record->End)).starts_with(Terminator)) {
			return false;
		}
		const uint32_t Parent = Src.Syntax.Relations->Parents.Records[Record->Relation].Parent;
		// 文の並びの外の構文の返戻
		if(
			Parent == std::numeric_limits<uint32_t>::max() ||
			!Src.Is(Src.GetNodeAt(Parent).Node, Core::Role::StmtHost) && !Src.Is(Src.GetNodeAt(Parent).Node, Core::Role::DelimitedStmtSeq)
		) return false;
		const std::span<const ParsedChild> Siblings = Src.GetChildrenAt(Parent);
		size_t First =
		Src.Syntax.Relations->Parents.Records[Record->Relation].Slot - Src.Syntax.Relations->Parents.Records[Parent].Begin;
		while(
			First && !Src.Is(Siblings[First - 1].Node, Core::Role::StmtTerminatorToken) &&
			ts_node_end_point(Siblings[First - 1].Node).row == ts_node_start_point(Siblings[First].Node).row
		) --First;
		const uint32_t Start = Siblings[First].GetStart();
		const std::string_view Before = std::string_view(Text).substr(0, TextEdit::SkipSpaceLeft(Text, Rules, Start));
		// 行頭又は区切の後から始まり，後の行に本文を置くリテラルを構文の前に持たない文かの返戻（其のリテラルと同じ行へ繋がると，其の行を折れない）
		return (Before.empty() || Before.back() == '\n' || Before.ends_with(Terminator)) &&
		(Deferred.empty() || Src.GetStart(Deferred.back()) < Start);
	};
	for(const ErrorLine &Error : Errors) {
		const uint32_t Lead = TextEdit::SkipSpaceLeft(Text, Rules, Src.GetStart(Error.Line));
		uint32_t Tail = TextEdit::SkipSpaceRight(Text, Rules, Src.GetEnd(Error.Line));
		// 行末のコメントは行の終わりへ含める
		if(
			const std::unordered_map<uint32_t, uint32_t>::const_iterator Comment = CommentEnds.find(Tail);
			Comment != CommentEnds.end()
		) Tail = TextEdit::SkipSpaceRight(Text, Rules, Comment->second);
		// 同じ行の前で始まるリテラルの本文を後の行に控えた構文か（其の行を折れず，１行の形へ補う語がエラーに接する，整形仕様 5.4，行分割仕様 1.3）
		const std::vector<TSNode>::const_iterator Next = std::ranges::lower_bound(
			DeferredStarts,
			Src.GetStart(Error.Line),
			{},
			[&Src](const TSNode Node) -> uint32_t {
				// 開始の位置の返戻
				return Src.GetStart(Node);
			}
		);
		const bool IsAfterDeferred =
		Next != DeferredStarts.begin() && ts_node_start_point(*std::prev(Next)).row == ts_node_start_point(Error.Line).row;
		// エラーを内側に持つ折れる構文は，文の区切で前後の文から分れても，行の両端と同じく境界を確定出来る
		const std::string_view StmtEnd = IsAfterDeferred || ts_node_eq(Error.Line, Error.Error) ? std::string_view() : Terminator;
		const std::string_view Before = std::string_view(Text).substr(0, Lead), After = std::string_view(Text).substr(Tail);
		const bool IsHead = Before.empty() || Before.back() == '\n' || !StmtEnd.empty() && Before.ends_with(StmtEnd);
		const bool IsEnd =
		After.empty() || After.front() == '\n' || After.front() == '\r' || !StmtEnd.empty() && After.starts_with(StmtEnd);
		if(!IsAfterDeferred && !Terminator.empty() && (ts_node_is_null(LastLine) || !ts_node_eq(LastLine, Error.Line))) {
			LastLine = Error.Line;
			IsLastBodyStmt = IsBodyStmtEnd(Error.Line, std::span<const TSNode>(DeferredStarts.cbegin(), Next));
		}
		const bool IsBodyStmt = !IsAfterDeferred && !Terminator.empty() && IsLastBodyStmt;
		const bool IsWholeLine = IsSingleLine(Error.Line) && (IsHead && IsEnd || IsBodyStmt);
		// 行の全体を占めない領域又はブロックを開閉し得る語のトークンを含む領域
		if(
			const std::vector<uint32_t>::const_iterator Word = std::lower_bound(Words.begin(), Words.end(), Src.GetStart(Error.Error));
			!IsWholeLine || Word != Words.end() && *Word < Src.GetEnd(Error.Error)
		) {
			if(const ParsedChild *const Record = Src.FindRecordedNode(Error.Error)) Wide[Record->Relation] = 1;
			HasUntrusted = true;
		}
	}
	// 境界を確定出来ないエラー領域の有無の返戻
	return HasUntrusted;
}

/**
 * 宣言子のラッパーと派生を名前迄辿り，名前に最も近い派生が関数であるかを確認する関数
 * `(*f(void))[3]` は関数（配列へのポインターを返す関数），`(*fp)(int)`，`(Scope::*fp)(int)` は関数でない（関数へのポインター）
 * 宣言子の深さ D とフィールドの初回の収集費用 Q に対し O(D + Q)
 * @param Src 解析済の木
 * @param Node 宣言子を持つ定義・宣言
 * @param Declarator 最内の宣言子の格納先
 * @return 名前に最も近い派生が関数宣言子又は変換演算子の関数形である場合は真
 * @throws std::bad_alloc 直接子又はフィールドの記録を確保出来ない場合
 * @throws std::length_error 記録の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
 */
bool SyntaxParser::IsFunctionDeclarator(const ParsedTree &Src, const TSNode Node, TSNode &Declarator) {
	// 関数宣言子の探索準備
	Declarator = Src.GetFieldChild(Node, Core::ChildRole::Declarator);
	bool IsConversion = false, IsFunction = false;
	while(
		!ts_node_is_null(Declarator) && (
			Src.Is(Declarator, Core::Role::FunctionDeclarator) || Src.Is(Declarator, Core::Role::ArrayDeclarator) ||
			Src.Is(Declarator, Core::Role::NestingDeclarator) || Src.Is(Declarator, Core::Role::PtrOrRefDeclarator) ||
			Src.Is(Declarator, Core::Role::PtrTypeDeclarator) || Src.Is(Declarator, Core::Role::DeclaratorWrapper) ||
			Src.Is(Declarator, Core::Role::OperatorCast) || Src.Is(Declarator, Core::Role::QualifiedIdentifier) || IsConversion && (
				Src.Is(Declarator, Core::Role::AbstractFunction) || Src.Is(Declarator, Core::Role::AbstractPtr) ||
				Src.Is(Declarator, Core::Role::RefDeclarator)
			)
		)
	) {
		// 派生の種類の記録（括弧・属性・修飾と，変換関数の型 (`operator const char*()`) のポインター・参照は関数の派生でない）
		if(Src.Is(Declarator, Core::Role::FunctionDeclarator) || IsConversion && Src.Is(Declarator, Core::Role::AbstractFunction)) {
			IsFunction = true;
		} else if(
			Src.Is(Declarator, Core::Role::ArrayDeclarator) || Src.Is(Declarator, Core::Role::PtrOrRefDeclarator) ||
			Src.Is(Declarator, Core::Role::PtrTypeDeclarator)
		) IsFunction = false;
		IsConversion |= Src.Is(Declarator, Core::Role::OperatorCast);
		TSNode Inner = Src.GetFieldChild(Declarator, Core::ChildRole::Declarator);
		if(ts_node_is_null(Inner)) Inner = Src.GetFieldChild(Declarator, Core::ChildRole::Name);
		if(ts_node_is_null(Inner)) {
			const uint32_t Count = ts_node_named_child_count(Declarator);
			const bool IsLast = Src.Is(Declarator, Core::Role::OperatorCast) || Src.Is(Declarator, Core::Role::QualifiedIdentifier);
			// 名前の無い派生（変換演算子の関数形）の後は辿らない
			if(Src.Is(Declarator, Core::Role::AbstractFunction)) break;
			Inner = ts_node_named_child(Declarator, IsLast && Count ? Count - 1 : 0);
			// 宣言子の前の呼出規約の語とコメントの読飛し
			if(Src.Is(Declarator, Core::Role::UnfieldedDeclarator)) {
				for(uint32_t Idx = 1; Idx < Count && !Src.Is(Inner, Core::Role::DeclaratorPart); ++Idx) {
					Inner = ts_node_named_child(Declarator, Idx);
				}
			}
		}
		Declarator = Inner;
	}
	// 名前に最も近い派生が関数であるかの返戻
	return IsFunction;
}

/**
 * 宣言子の成立を確認出来ない定義と宣言の共有計数関数
 * tree-sitter-c は C++ の `class A { ... };` を型 `class`・宣言子 `A` の関数定義と読み，破損を立てない
 * 終端の無いマクロの後の文の語・アクセス指定子も，宣言子の名前と読んで破損を立てない
 * 型を持たず後にディレクティブを越えて `;` が続き得る定義は，クラスの名前のコンストラクターと，型の本体に置けない文を本体の直下に持つ物を除き，型の見出を作るマクロと本体から成る型の定義と区別出来ない（整形仕様 5.4）
 * 定義と宣言子の成立を同じ世代の記録へ保存し，入力の判定で使う
 * 初回は親子表の収集費用 Q，候補の宣言子・祖先・本体と候補を置く並びの走査量 D，マクロと原文の位置の照会費用 M，置換列毎の試行解析の総費用 P に対し O(Q + D + M + P)，以後 O(1)
 * @param Src 確定した C / C++ の文法で解析したソース
 * @return 見出から関数と確認出来ない定義と，文の語・アクセス指定子を名前とする宣言の個数
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::runtime_error マクロの宣言子を確かめるパーサーを初期化出来ない場合
 * @throws std::bad_alloc 候補・マクロの記録又は解析のメモリーを確保出来ない場合
 * @throws std::length_error 記録又は本文の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
 */
uint32_t SyntaxParser::CountMalformedCDefs(const ParsedTree &Src) {
	// 関数定義の構文事実の準備
	// 同じ木の直接子と前処理の状態を共有する
	Src.RecordNodeRelations();
	ParsedTree::NodeRelations &Relations = *Src.Syntax.Relations;
	// 同じ世代で収集済の件数の返戻
	if(Relations.HasFunctionDefFacts) return static_cast<uint32_t>(Relations.MalformedFunctionDefs.size());
	if(Src.GetReading().HasPreprocMacros) Src.CollectMacroStates();
	// 名前だけの式と，名前の呼出で始まり宣言子の形で続く式の，メンバーを宣言するマクロとも読めるかの判定
	const auto CanMakeMember = [&Src](uint32_t Expr) -> bool {
		bool HasCall = false, HasAssignment = false;
		while(!Src.Is(Src.GetNodeAt(Expr).Node, Core::Role::DeclaratorCallee)) {
			const TSNode Node = Src.GetNodeAt(Expr).Node;
			const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Expr);
			const bool IsCall = Src.Is(Node, Core::Role::CallExpr), IsAssignment = Src.Is(Node, Core::Role::Assignment);
			const bool IsDeclaratorLike =
			Src.Is(Node, Core::Role::CommaExpr) || Src.Is(Node, Core::Role::SubscriptExprNode) || std::ranges::any_of(
				Parts,
				[&Src](const ParsedChild &Part) -> bool {
					// 宣言子の記号とも読める演算子かの返戻
					return Src.Is(Part.Node, Core::Role::DeclaratorOperator);
				}
			);
			// 宣言子の形で続かない式の返戻
			if(!IsCall && !IsAssignment && !IsDeclaratorLike) return false;
			HasCall = HasCall || IsCall;
			HasAssignment = HasAssignment || IsAssignment;
			Expr = Parts.front().Relation;
		}
		// 名前だけへの代入でないかの返戻
		return HasCall || !HasAssignment;
	};
	// 並びの構文かの判定（コメント，１行のディレクティブ，ラベルの名前と前処理の条件は，並びの構文でない）
	const auto IsListed = [&Src](const ParsedChild &Child) -> bool {
		// 並びの構文か，条件コンパイルの次の枝かの返戻
		return Child.IsNamed && !Src.Is(Child.Node, Core::Role::Comment) && !Src.Is(Child.Node, Core::Role::PreprocLine) &&
		(!Child.Field || Src.Is(Child.Node, Core::Role::PreprocBranch));
	};
	// 後の式・ブロックへ続く宣言の見出で終わり得る構文かの判定（原文の `;`・`}` で終わる構文は見出でない）
	const auto CanEndInHeader = [&Src](uint32_t Stmt) -> bool {
		// 最後のトークン迄の下降
		for(std::span<const ParsedChild> Parts = Src.GetChildrenAt(Stmt); !Parts.empty();) {
			if(Src.Is(Parts.back().Node, Core::Role::Comment)) Parts = Parts.first(Parts.size() - 1);
			else {
				Stmt = Parts.back().Relation;
				Parts = Src.GetChildrenAt(Stmt);
			}
		}
		const ParsedChild &Token = Src.GetNodeAt(Stmt);
		// 原文の終端でないトークンで終わる事の返戻
		return !Src.Is(Token.Node, Core::Role::StmtTerminatorToken) && !Src.Is(Token.Node, Core::Role::ClosingBraceToken) ||
		Src.OffsetInInput(Token.GetStart()) == Src.OffsetInInput(Token.End, true);
	};
	// 関数の本体だけに置ける文かの判定
	const auto IsFunctionOnly = [&Src](const TSNode Node) -> bool {
		// 制御文・返戻・飛越・脱出・送出の返戻
		return Src.Is(Node, Core::Role::Control) || Src.Is(Node, Core::Role::FlowReturn) || Src.Is(Node, Core::Role::GotoStmt) ||
		Src.Is(Node, Core::Role::LoopExitStmt) || Src.Is(Node, Core::Role::ThrowStmt);
	};
	// 波括弧の初期化子とも読める本体かの判定
	const auto CanBeInitializer = [&Src, &IsListed, &CanEndInHeader, &IsFunctionOnly](const uint32_t Body, bool &HasItems) -> bool {
		std::vector<uint32_t> Hosts{Body}; // 未だ調べて居ない並び
		while(!Hosts.empty()) {
			const uint32_t Host = Hosts.back();
			Hosts.pop_back();
			bool IsAfterBlock = false; // 前の構文がブロックか
			for(const ParsedChild &Child : Src.GetChildrenAt(Host)) if(IsListed(Child)) {
				const bool IsBlock = Src.Is(Child.Node, Core::Role::Block);
				HasItems = HasItems || !Src.Is(Child.Node, Core::Role::PreprocBranch);
				// カンマ無で並ぶブロックが在り，初期化子でない事の返戻
				if(IsBlock && IsAfterBlock) return false;
				if(IsBlock || Src.Is(Child.Node, Core::Role::PreprocBranch)) Hosts.push_back(Child.Relation);
				// 原文の終端で終わる文か関数の本体だけに置ける文が在り，初期化子でない事の返戻
				else if(!CanEndInHeader(Child.Relation) || IsFunctionOnly(Child.Node)) return false;
				IsAfterBlock = IsBlock;
			}
		}
		// 初期化子に置けない構文の無い事の返戻
		return true;
	};
	// 型の本体にも波括弧の初期化子にも置けない文を本体の直下に持ち，関数と確定出来る定義かの判定（整形仕様 5.4 の表の１行目）
	const auto HasFunctionStmt = [&Src, &CanMakeMember, &IsListed, &CanEndInHeader, &IsFunctionOnly, &CanBeInitializer](
		const uint32_t Def,
		bool &HasSharedItems
	) -> bool {
		constexpr uint32_t Continued = 1, Uncertain = 2; // 前の構文が，見出で終わり得る状態と，エラーを含む状態
		// 読取中の並び
		struct StmtHost {
			std::span<const ParsedChild> Rest; // 未だ調べて居ない構文
			uint32_t Before; // 並びの前の状態
			uint32_t After; // 並びの後で，最後の構文の状態へ合わせる状態
			bool IsLabeled; // ラベル付の文か
		};
		std::vector<StmtHost> Hosts; // 本体からの，ラベル付の文と条件コンパイルの枝のネスト
		for(const ParsedChild &Part : Src.GetChildrenAt(Def)) {
			if(!Src.Is(Part.Node, Core::Role::Block)) continue;
			// 初期化子の要素と文の境界を共有出来るのは，中に項目の無い時だけである
			bool HasItems = false;
			if(CanBeInitializer(Part.Relation, HasItems)) HasSharedItems = !HasItems;
			else Hosts.push_back({Src.GetChildrenAt(Part.Relation), 0, 0, false});
		}
		uint32_t State = 0; // 前の構文の状態
		while(!Hosts.empty()) {
			StmtHost &Host = Hosts.back();
			if(Host.Rest.empty()) {
				State |= Host.After;
				Hosts.pop_back();
				continue;
			}
			const ParsedChild &Child = Host.Rest.front();
			Host.Rest = Host.Rest.subspan(1);
			if(!IsListed(Child)) continue;
			const uint32_t Error = Child.HasError ? Uncertain : 0;
			const bool IsLabeled = Src.Is(Child.Node, Core::Role::LabeledStmt);
			// ラベルとビットフィールド，独立したブロックと直前の宣言の本体は，項目の境界が一致しない
			if(
				Src.Is(Child.Node, Core::Role::Block) || Src.Is(Child.Node, Core::Role::FunctionDef) ||
				IsLabeled && !Src.GetProfile().IsAccessWord(Src.GetView(ts_node_child(Child.Node, 0)))
			) HasSharedItems = false;
			if(IsLabeled || Src.Is(Child.Node, Core::Role::PreprocBranch)) {
				// 次の枝は，最初の枝と同じ構文から続く
				if(Child.Field) {
					Host.After |= State;
					State = Host.Before;
				}
				// 見出は，ラベルを越えて続かない
				if(IsLabeled) State &= Uncertain;
				// 条件コンパイルの後は，何の枝も選ばれない時に，其の前の構文から続く
				const bool CanSkip = !IsLabeled && !Src.Is(Child.Node, Core::Role::PreprocElse) &&
				ts_node_is_null(Src.GetFieldChild(Child.Node, Core::ChildRole::Alternative));
				Hosts.push_back({Src.GetChildrenAt(Child.Relation), State, Error | (CanSkip ? State : 0), IsLabeled});
				continue;
			}
			const bool IsMacroItem = Src.IsMacroItem(Child.Node);
			// 先頭の予約語で決まる，関数の本体だけに置ける文の返戻
			if(!IsMacroItem && IsFunctionOnly(Child.Node)) return true;
			const uint32_t Prev = std::exchange(State, Error | (CanEndInHeader(Child.Relation) ? Continued : 0));
			// エラーを含む文と其の直後の文は，読みを確定出来ず，マクロの項目は，メンバーを宣言するマクロとも読める
			if(Error || Prev & Uncertain || IsMacroItem) continue;
			const ParsedChild *const Expr = Src.Is(Child.Node, Core::Role::ExprStmt) ? &Src.GetChildrenAt(Child.Relation).front() : nullptr;
			// メンバーの宣言と読めない式文か，ブロックか
			// ラベルの直後の式は，名前の無いビットフィールドの幅と，アクセス指定子の後のデストラクターの宣言とも読める
			const bool IsOwn = Expr ?
			!Host.IsLabeled && !Src.Is(Expr->Node, Core::Role::StmtTerminatorToken) && !CanMakeMember(Expr->Relation) :
			Src.Is(Child.Node, Core::Role::Block);
			// 前の見出の続きと読めない，関数の本体の式文・ブロックの返戻
			if(IsOwn && !(Prev & Continued)) return true;
		}
		// 関数の本体だけに置ける文の無い事の返戻
		return false;
	};
	std::unordered_set<uint32_t> ReadLists, Ended; // 下の収集を終えた並びと，収集した構文の記録番号
	// 並びと其の中の条件コンパイルの枝に在り，後のコードが `;` で始まり得る構文の収集
	// ディレクティブはトークンの並びに加わらない為，後のコードは，ディレクティブを越えた，選ばれ得る枝の何れかの先頭である（整形仕様 6.2）
	const auto CollectEnded = [&Src, &IsListed, &Ended](const uint32_t List) -> void {
		// 後ろから読む並び
		struct Branch {
			std::span<const ParsedChild> Rest; // 未だ読んで居ない構文
			bool IsEndedAfter; // 並びの後のコードが `;` で始まり得るか
			bool IsEndedAside; // 並びの先頭と同じ位置から続く，後続の枝か枝の外のコードが `;` で始まり得るか
			bool IsAlternative; // 条件コンパイルの後続の枝か
		};
		std::vector<Branch> Branches{{Src.GetChildrenAt(List), false, false, false}};
		bool IsEnded = false; // 読んだ位置の後のコードが `;` で始まり得るか
		while(!Branches.empty()) {
			Branch &Host = Branches.back();
			if(Host.Rest.empty()) {
				IsEnded = IsEnded || Host.IsEndedAside;
				const bool IsAlternative = Host.IsAlternative;
				Branches.pop_back();
				if(IsAlternative) {
					// 前の枝の終わりは，後続の枝でなく条件コンパイルの後へ続く
					Branches.back().IsEndedAside = IsEnded;
					IsEnded = Branches.back().IsEndedAfter;
				}
				continue;
			}
			const ParsedChild *Head = &Host.Rest.back();
			Host.Rest = Host.Rest.first(Host.Rest.size() - 1);
			if(Src.Is(Head->Node, Core::Role::PreprocBranch)) {
				// 後続の枝を持たない条件は，何の枝も選ばれない時に，前の構文から後の構文へ続く
				const bool CanSkip =
				!Src.Is(Head->Node, Core::Role::PreprocElse) && ts_node_is_null(Src.GetFieldChild(Head->Node, Core::ChildRole::Alternative));
				Branches.push_back({Src.GetChildrenAt(Head->Relation), IsEnded, CanSkip && IsEnded, static_cast<bool>(Head->Field)});
				continue;
			}
			// 枝の中では，ディレクティブの見出の部品とトークンも除く
			if(
				Branches.size() > 1 ?
				!IsListed(*Head) && !Src.Is(Head->Node, Core::Role::StmtTerminatorToken) :
				Src.Is(Head->Node, Core::Role::Comment) || Src.Is(Head->Node, Core::Role::PreprocLine)
			) continue;
			if(IsEnded) Ended.insert(Head->Relation);
			while(!Src.GetChildrenAt(Head->Relation).empty()) Head = &Src.GetChildrenAt(Head->Relation).front();
			IsEnded = Src.Is(Head->Node, Core::Role::StmtTerminatorToken);
		}
		// 終了
		return;
	};
	// 名前と実引数の形の見出が，型の見出を作るマクロでもあり得る定義かの判定
	const auto HasUncertainHeader = [&Src, &Relations, &HasFunctionStmt, &ReadLists, &Ended, &CollectEnded](
		const uint32_t Def,
		const TSNode Name,
		bool &HasSharedItems
	) -> bool {
		const std::vector<ParsedTree::NodeRelation> &Records = Relations.Parents.Records;
		const TSNode Node = Src.GetNodeAt(Def).Node, Declarator = Src.GetFieldChild(Node, Core::ChildRole::Declarator);
		// 関数の定義でない宣言，型を持つ定義，文の並びのマクロの呼出と，単独の名前でない宣言子（修飾された名前・デストラクター・変換関数）の返戻
		if(
			!Src.Is(Node, Core::Role::FunctionDef) || !ts_node_is_null(Src.GetFieldChild(Node, Core::ChildRole::Type)) ||
			Src.IsMacroItem(Node) || !Src.Is(Name, Core::Role::Identifier) ||
			!ts_node_eq(Src.GetFieldChild(Declarator, Core::ChildRole::Declarator), Name)
		) return false;
		// 定義で終わる外側の構文と，其れを置く並び（条件コンパイルの枝は，枝を含む並びの一部）
		const auto IsBranch = [&Src](const uint32_t Host) -> bool {
			// 条件コンパイルの枝かの返戻
			return Host != std::numeric_limits<uint32_t>::max() && Src.Is(Src.GetNodeAt(Host).Node, Core::Role::PreprocBranch);
		};
		uint32_t Item = Def, List = Records[Def].Parent;
		for(
			;
			List != std::numeric_limits<uint32_t>::max() && !IsBranch(List) && !GetNextCodeSibling(Src, Item);
			List = Records[List].Parent
		) Item = List;
		while(IsBranch(List)) List = Records[List].Parent;
		if(List != std::numeric_limits<uint32_t>::max() && ReadLists.insert(List).second) CollectEnded(List);
		// 後に `;` の無い定義と，本体から関数と確定出来る定義の返戻
		if(!Ended.contains(Item) || HasFunctionStmt(Def, HasSharedItems)) return false;
		// 定義を囲むメンバーの並び（条件コンパイルの枝は，枝を含む並びの一部）
		uint32_t Members = Records[Def].Parent;
		while(
			Members != std::numeric_limits<uint32_t>::max() &&
			(!Src.Is(Src.GetNodeAt(Members).Node, Core::Role::DeclSeq) || Src.Is(Src.GetNodeAt(Members).Node, Core::Role::PreprocBranch))
		) Members = Records[Members].Parent;
		// 囲む型の名前と異なる名前の，コンストラクターでない定義かの返戻
		return Members == std::numeric_limits<uint32_t>::max() || Records[Members].Parent == std::numeric_limits<uint32_t>::max() ||
		Src.GetDefinedName(Src.GetNodeAt(Records[Members].Parent).Node) != Src.GetView(Name);
	};
	enum class HeaderKind : uint8_t {Unknown, Function, Type}; // 見出の構文 // 未確定 // 関数 // 型
	std::unordered_map<const ParsedTree::MacroBody *, HeaderKind> MacroDeclarators;
	for(const uint32_t Candidate : Relations.FunctionDefCandidates) {
		const TSNode Node = Relations.Children[Relations.Parents.Records[Candidate].Slot].Node;
		TSNode Declarator{};
		const bool IsFunction = IsFunctionDeclarator(Src, Node, Declarator);
		const std::string_view Spelling =
		ts_node_is_null(Declarator) || ts_node_child_count(Declarator) ? std::string_view() : Src.GetView(Declarator);
		const bool HasFalseName = Src.GetProfile().IsStmtWord(Spelling) || Src.GetProfile().IsAccessWord(Spelling);
		bool HasSharedItems = true;
		bool IsUncertain = !HasFalseName && IsFunction && HasUncertainHeader(Candidate, Declarator, HasSharedItems);
		bool HasMacroDeclarator = false;
		if(!HasFalseName && !IsUncertain && (IsFunction || !Src.Is(Node, Core::Role::FunctionDef))) continue;
		if(Src.GetReading().HasPreprocMacros && !ts_node_is_null(Declarator)) {
			const std::string_view Name = Src.GetView(Declarator);
			const uint32_t Use = Src.GetStart(Declarator);
			const ParsedTree::MacroFacts Facts = Src.GetMacroFacts(Name, Use);
			const bool IsHeader = IsUncertain;
			// 置換の見えない見出は破損と数えず，関数と型に共通するマクロの項目として投影する（整形仕様 5.4）
			if(
				IsHeader && HasSharedItems &&
				(Facts.State == ParsedTree::MacroState::Undefined || Facts.State == ParsedTree::MacroState::Unknown)
			) {
				Relations.MacroHeaders.push_back(Src.GetStart(Node));
				continue;
			}
			IsUncertain = IsUncertain || Facts.State == ParsedTree::MacroState::Unknown;
			if(Facts.State == ParsedTree::MacroState::Defined && Facts.IsFunctionLike == IsHeader && Facts.Body && !Facts.Body->Branches) {
				const auto [Found, IsNew] = MacroDeclarators.try_emplace(Facts.Body, HeaderKind::Unknown);
				if(IsNew) {
					// 見出全体を置換する呼出は置換列だけで読み，宣言子だけを置換する名前には試行用の戻値型を補う
					std::string Header;
					if(!IsHeader) Header.append(Src.GetRules().GetSpelling(Core::Word::VoidType)).push_back(' ');
					const std::string_view Tokens = Facts.Body->Signature;
					const size_t First = IsHeader ? Tokens.find(std::string_view("\0\0", 2)) + 2 : 1;
					for(size_t Pos = First; Pos < Tokens.size();) {
						const size_t End = Tokens.find('\0', Pos);
						if(End == std::string_view::npos) break;
						Header.append(Tokens.substr(Pos, End - Pos)).push_back(' ');
						Pos = End + 1;
					}
					Header += "{}";
					const ParsedTree Trial(Src.GetProfile(), std::move(Header));
					if(!Trial.IsParsed()) {
						if(Trial.HasExpiredParse()) throw FormatLimitExceeded("parsing exceeds the time limit", FailureReason::ParseTimeExceeded);
						throw std::runtime_error("a declarator probe could not initialise its parser");
					}
					{
						const TSNode Root = Trial.GetRoot();
						if(!ts_node_has_error(Root) && ts_node_named_child_count(Root) == 1) {
							const TSNode Definition = ts_node_named_child(Root, 0);
							TSNode Inner{};
							if(
								Trial.Is(Definition, Core::Role::FunctionDef) &&
								(!IsHeader || !ts_node_is_null(Trial.GetFieldChild(Definition, Core::ChildRole::Type))) &&
								IsFunctionDeclarator(Trial, Definition, Inner)
							) Found->second = HeaderKind::Function;
						}
						// 型の定義には本体の後の終端も必要である
						if(IsHeader && Found->second == HeaderKind::Unknown) {
							const ParsedTree Type(Src.GetProfile(), std::string(Trial.GetCodeText()) + ";");
							if(!Type.IsParsed()) {
								if(Type.HasExpiredParse()) throw FormatLimitExceeded("parsing exceeds the time limit", FailureReason::ParseTimeExceeded);
								throw std::runtime_error("a declarator probe could not initialise its parser");
							}
							const TSNode Unit = Type.GetRoot();
							if(
								!ts_node_has_error(Unit) && ts_node_named_child_count(Unit) == 1 && Type.Is(ts_node_named_child(Unit, 0), Core::Role::ClassLike)
							) Found->second = HeaderKind::Type;
						}
					}
				}
				if(Found->second == HeaderKind::Type && HasSharedItems) {
					Relations.MacroHeaders.push_back(Src.GetStart(Node));
					continue;
				}
				HasMacroDeclarator = Found->second == HeaderKind::Function;
			}
		}
		if(HasMacroDeclarator) continue;
		Relations.MalformedFunctionDefs.emplace_back(Src.GetStart(Node), Src.GetEnd(Node));
		std::optional<uint32_t> &Position = IsUncertain ? Relations.UncertainFunctionDef : Relations.MalformedFunctionDef;
		if(!Position) Position = Src.GetStart(Node);
	}
	Relations.HasFunctionDefFacts = true;
	// 宣言子の成立を確認出来ない定義と宣言の件数の返戻
	return static_cast<uint32_t>(Relations.MalformedFunctionDefs.size());
}

/**
 * 期限付の構文解析関数
 * 原文長 B とパーサーの実作業量 Q に対し O(B + Q)
 * @param Text 解析する文面
 * @param OldTree 編集位置を反映済の同じ文法の木（初回は `nullptr`）
 * @param IsExpired 期限の超過の格納先（超過した時だけ真を書く）
 * @return 解析した構文木（期限の超過と失敗では `nullptr`）
 * @throws std::bad_alloc 文字列の区切又は検査のメモリーの確保に失敗した場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
 */
TSTree *SyntaxParser::Parse(const std::string_view Text, const TSTree *const OldTree, bool &IsExpired) const {
	// 今回の解析期限
	const std::chrono::steady_clock::time_point Until =
	std::chrono::steady_clock::now() + std::chrono::microseconds(static_cast<int64_t>(Text.size()) + DeadlineBaseMicros);
	std::string_view WholeText = Text;
	const TSInput Input{.payload = &WholeText, .read = ReadWholeSrc, .encoding = TSInputEncodingUTF8, .decode = nullptr};
	TSTree *const Tree = ParseUntil(Handle.get(), Input, OldTree, Until);
	// 次の解析前に於ける打切後のパーサー状態の初期化
	if(!Tree) {
		// 中断した解析状態の初期化
		ts_parser_reset(Handle.get());
		// 期限超過の通知
		if(std::chrono::steady_clock::now() > Until) IsExpired = true;
	}
	// 解析した構文木の返戻
	return Tree;
}

/**
 * 旧木を持たない入力の解析関数
 * パーサーの解析費用 Q に対し O(Q)
 * @param Text 解析する本文
 * @param IsExpired 解析期限を超えた場合の格納先
 * @return 所有権を呼出側へ渡す構文木（解析失敗時は `nullptr`）
 * @throws std::bad_alloc 解析のメモリーを確保出来ない場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
TSTree *SyntaxParser::Parse(const std::string_view Text, bool &IsExpired) const {
	// 初回の独立した解析結果の返戻
	return Parse(Text, nullptr, IsExpired);
}

/**
 * 解析結果の受理の判定関数（整形仕様 4.4 の `Parse`，5.4）
 * 境界の定まらないエラーは外側の構文単位で保護し，入力全体を保護する場合だけ原文を返す
 * ソースの長さ L，引用符の候補数 Q，祖先数 D，構文解析・保護範囲とエラーノードの判定の費用 P，保護の位置数 U，後続の行へ及ぶ保護の範囲数 S に対し平均 O(Q L + D + P + U + S)
 * @param Profile 入力で確定した文法
 * @param Input 適応を済ませた入力（解析結果の所有権を引き取る）
 * @return 適応時の解析結果と受理の判定
 * @throws std::bad_alloc 文字列の区切又は検査のメモリーの確保に失敗した場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
 * @throws std::runtime_error 解析の初期化又は構文木の取得に失敗する場合
 */
ParsedTree SyntaxParser::Parse(const GrammarProfile &Profile, ParseInput &Input) {
	// 適応段階で止めた入力の受理区分の引継
	ParsedTree Src(std::move(*Input.Src));
	Input.Src.reset();
	if(Input.Decision != ParseDecision::Continue) {
		const ParseDecision Decision = Input.Decision == ParseDecision::Skip ? ParseDecision::Skip : ParseDecision::Fail;
		Src.SetParseDecision(Decision, Input.Failure, false);
		// 適応が既に止めた結果の返戻
		return Src;
	}
	const ReadingRules &Rules = Profile.GetReading();
	// 解析から除いた閉じない本文の開始は，修復の編集を経た解析用の本文の終わりから読む
	if(Input.IsTailHalted) Input.UnclosedTail = static_cast<uint32_t>(Src.GetCodeText().size());
	// 閉じない末尾の始まりの，前に在る方への更新
	const auto MarkUnclosedTail = [&Input](const uint32_t Start) -> void {
		// 前に在る始まりの記録
		if(!Input.UnclosedTail || Start < *Input.UnclosedTail) Input.UnclosedTail = Start;
		// 終了
		return;
	};
	// 受理検査が早期に保護へ進む入力も，閉じないコメントの終端を内容として共有する
	const std::optional<uint32_t> OpenComment = UnclosedCommentAt(Src);
	if(OpenComment) MarkUnclosedTail(*OpenComment);
	for(const LexemeRestoration &Restoration : Src.GetLexemeRestorations()) if(Restoration.IsUnclosedTail) {
		MarkUnclosedTail(Restoration.Start);
	}
	// 宣言値と規則の前置部の保護対象の収集
	const bool ShouldProtectValues = Profile.GetRules().IsWhitespaceSemantic;
	std::vector<bool> IsInDeclaration;
	if(ShouldProtectValues) {
		Src.RecordNodeRelations();
		const ParsedTree::NodeRelations &Relations = *Src.Syntax.Relations;
		IsInDeclaration.resize(Relations.Parents.Records.size());
		for(uint32_t Idx = 0; Idx < IsInDeclaration.size(); ++Idx) {
			const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
			const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
			IsInDeclaration[Idx] = Src.Is(Src.GetNodeAt(Idx).Node, Core::Role::TypedDecl) ||
			ts_node_has_error(Src.GetNodeAt(Idx).Node) && !Children.empty() && Src.Is(Children.front().Node, Core::Role::NamedKeyword) ||
			Parent != std::numeric_limits<uint32_t>::max() && IsInDeclaration[Parent];
		}
	}
	// 其のエラー自身の範囲で境界を確定出来ないエラーの記録（受理検査と保護単位の選択で１度だけ求める）
	bool HasMarkedUntrusted = false;
	const auto HasUntrustedErrors = [&Src, &Input, &HasMarkedUntrusted] -> bool {
		HasMarkedUntrusted = true;
		// 境界を確定出来ないエラー領域の有無の返戻
		return MarkUntrustedErrors(Src, Input.WideErrors);
	};
	const auto Protect =
	[&Src, &Input, &IsInDeclaration, &HasMarkedUntrusted, &HasUntrustedErrors](const FailureReason Reason) -> void {
		// 宣言値のエラーも，其のエラー自身の範囲では値の境界を確定出来ない
		if(!HasMarkedUntrusted) HasUntrustedErrors();
		for(size_t Idx = 0; Idx < IsInDeclaration.size(); ++Idx) Input.WideErrors[Idx] |= IsInDeclaration[Idx];
		// 修復前に読取不能と確定した位置を，現在の木の境界へ対応させる
		if(!Src.IssueOffset && !Input.UnreadableOffsets.empty()) {
			uint32_t Begin = 0, End = static_cast<uint32_t>(Src.GetCodeText().size());
			while(Begin < End) {
				const uint32_t Middle = Begin + (End - Begin) / 2;
				if(Src.OffsetInInput(Middle) < Input.UnreadableOffsets.front()) Begin = Middle + 1;
				else End = Middle;
			}
			Src.IssueOffset = Begin;
		}
		const bool IsPartial = ParseAdapter::ProtectErrors(Src, Input);
		Src.SetParseDecision(
			IsPartial ? ParseDecision::Continue : ParseDecision::Skip,
			IsPartial ? FailureReason::None : Reason,
			true,
			true
		);
		// 確定した保護範囲に従う受理判定の終了
		return;
	};
	// 閉じたリテラルへ換えて読んだ閉じないリテラルの行の，保護する位置としての記録（整形仕様 5.4）
	for(const LexemeRestoration &Restoration : Src.GetLexemeRestorations()) if(Restoration.IsUnclosedLine) {
		Input.UnclosedLines.emplace_back(Restoration.Start, Restoration.End);
		Input.UnreadableOffsets.push_back(Src.OffsetInInput(Restoration.Start));
		Src.Issue = ParseIssue::InputSyntax;
	}
	const bool HasUnclosedLine = !Input.UnclosedLines.empty();
	// 早期の保護でも，本体欠落の事実を確定する
	const std::optional<uint32_t> EmptyAt = Rules.HasIndentBlocks ? EmptyBlockAt(Src) : std::nullopt;
	Src.HasMissingBody = EmptyAt.has_value();
	// 遅延した本文の終端を，エラーフラグに依らず実在する原文と対応させる
	if(Rules.CanAbsorbVerbatimOnError) if(const std::optional<std::pair<uint32_t, uint32_t>> Missing = MissingDeferredEndAt(Src)) {
		// 終端を持たない本文は其の開始から入力のエラーとし，開始の文と離れた本文の何れも保護する（開始の行と本文を整形しない，整形仕様 5.4）
		// 本文は入力の末尾迄を所有する閉じない複数行のリテラルで，末尾の改行も本文の内容とする（整形仕様 5.6）
		MarkUnclosedTail(Missing->first);
		Src.IssueOffset = Missing->first;
		Input.UnreadableOffsets.push_back(Src.OffsetInInput(Missing->first));
		Input.UnreadableSpans.push_back({Src.OffsetInInput(Missing->first), Src.OffsetInInput(static_cast<uint32_t>(Src.size()))});
		Src.Issue = ParseIssue::InputSyntax;
		Protect(FailureReason::InputSyntaxError);
		// 実在する終端を持たない逐語本文を原文で保持する返戻
		return Src;
	}
	if(Rules.CanAbsorbVerbatimOnError && ts_node_has_error(Src.GetRoot())) {
		Src.RecordNodeRelations();
		ProtectBrokenDeferredLines(Src, Input);
	}
	// 処理系は行の全体がデータのマーカーである行でコードを終える為，パーサーが前の行の続きの名前と読んだマーカーは，前の行の式が終わらない入力のエラーとする（整形仕様 5.4）
	if(const size_t DataStart = Src.GetHaltedDataStart(); !Rules.TrailingDataMarker.empty() && DataStart != std::string::npos) {
		const uint32_t End = static_cast<uint32_t>(DataStart);
		if(
			const TSNode Name = ts_node_descendant_for_byte_range(Src.GetRoot(), End - std::min<uint32_t>(End, 1), End);
			Src.Is(Name, Core::Role::Identifier) && Src.GetView(Name) == Rules.TrailingDataMarker
		) {
			Input.UnreadableOffsets.push_back(Src.OffsetInInput(Src.GetStart(Name)));
			// 被演算子を待つ語・記号の後のマーカーは，其の語・記号を持つ構文の始まりからマーカー迄を１つの保護範囲とする
			TSNode Part = Name;
			for(
				TSNode Outer = ts_node_parent(Part);
				!ts_node_is_null(Outer) && Src.GetStart(Outer) == Src.GetStart(Name);
				Outer = ts_node_parent(Outer)
			) Part = Outer;
			if(const TSNode Prev = ts_node_prev_sibling(Part); !ts_node_is_null(Prev) && !ts_node_is_named(Prev)) {
				const uint32_t Start = Src.OffsetInInput(Src.GetStart(ts_node_parent(Part)));
				Input.UnreadableOffsets.push_back(Start);
				Input.UnreadableSpans.push_back({Start, Src.OffsetInInput(End)});
			}
			Src.Issue = ParseIssue::InputSyntax;
		}
	}
	// パーサーが回復して受理した定義も，登録した宣言子の成立条件で確かめる
	if(Rules.ShouldRequireFunctionDeclarator && CountMalformedCDefs(Src)) {
		const ParsedTree::NodeRelations &Relations = *Src.Syntax.Relations;
		const bool IsInputError = Relations.MalformedFunctionDef.has_value();
		Src.IssueOffset = IsInputError ? Relations.MalformedFunctionDef : Relations.UncertainFunctionDef;
		Src.Issue = IsInputError ? ParseIssue::InputSyntax : ParseIssue::UnrecognizedSyntax;
		// 最初の定義だけでなく，関数としての成立を確認出来ない全ての定義を保護する
		for(const std::pair<uint32_t, uint32_t> &Def : Relations.MalformedFunctionDefs) {
			Input.UnreadableOffsets.push_back(Src.OffsetInInput(Def.first));
		}
		Protect(IsInputError ? FailureReason::InputSyntaxError : FailureReason::UnrecognizedSyntax);
		// 関数としての成立を確認出来ない定義を原文で保持する返戻
		return Src;
	}
	// 全ての不正な値を，同じ受理走査で確定した範囲として保護へ渡す
	if(!Rules.RejectedIdentifiers.empty() || Rules.HasStrictStrEscapes || Rules.ShouldHaveFractionDigits) {
		Src.RecordNodeRelations();
		for(const uint32_t Start : Src.Syntax.Relations->RejectedVals) Input.UnreadableOffsets.push_back(Src.OffsetInInput(Start));
		// 値の綴りを検査する文法では，拒む空白も同じ走査で確定した範囲として渡す
		if((Rules.HasStrictStrEscapes || Rules.ShouldHaveFractionDigits) && Src.Syntax.Relations->RejectedSpace) {
			Input.UnreadableOffsets.push_back(Src.OffsetInInput(*Src.Syntax.Relations->RejectedSpace));
		}
	}
	if(Rules.CanAcceptRootEmptyStmt) {
		Src.RecordNodeRelations();
		ProtectRootEmptyStmtRuns(Src, Input);
	}
	// 対象を持たない前置属性と空の文は，間のコメントを含む同じ保護範囲へ渡す
	Src.RecordNodeRelations();
	const bool HasUnboundPrefix = !Src.Syntax.Relations->UnboundPrefixes.empty();
	for(const std::pair<uint32_t, uint32_t> &Prefix : Src.Syntax.Relations->UnboundPrefixes) {
		const uint32_t Start = Src.OffsetInInput(Prefix.first);
		Input.UnreadableOffsets.push_back(Start);
		Input.UnreadableSpans.push_back({Start, Src.OffsetInInput(Prefix.second)});
	}
	// パーサーが読めないテキストと処理系が拒む構文の検査
	if(
		HasRejectedNul(Src, Src.IssueOffset) || Rules.CanAcceptArrowOperand && HasArrowOperandMisuse(Src, Src.IssueOffset) ||
		Rules.CanAcceptContinuationComment && HasContinuationComment(Src, Src.IssueOffset) ||
		Rules.CanAcceptStmtLineBreak && HasStmtLineBreak(Src, Src.IssueOffset, Input.UnreadableOffsets) ||
		!Rules.AutomaticTerminators.empty() && HasImplicitTerminatorMisuse(Src, Src.IssueOffset, Input) ||
		(!Rules.RejectedIdentifiers.empty() || Rules.HasSingleRootVal || Rules.HasStrictStrEscapes || Rules.ShouldHaveFractionDigits) &&
		HasRejectedVal(Src, Src.IssueOffset) ||
		(Rules.CanAcceptVerticalTabSpace || Rules.CanAcceptFormFeedSpace) && HasRejectedSpace(Src, Src.IssueOffset) ||
		Rules.CanAcceptRootEmptyStmt && HasRejectedVal(Src, Src.IssueOffset) || HasUnboundPrefix
	) {
		Src.Issue = ParseIssue::InputSyntax;
		Protect(FailureReason::InputSyntaxError);
		// パーサーが NUL で読めないソースと，パーサーは受理するが処理系が拒むソースの返戻
		return Src;
	}
	// 入力破損の種類別のフラグ
	bool HasInputMissing = false, HasJsxError = false, HasOpenStr = false, HasInputError = false, HasValueError = false;
	// 投影が保護する破損の原文順の範囲と，処理系で読みが分かれる継続の範囲の，原文の開始順の始まりと其処迄の終わりの最大
	std::vector<std::pair<uint32_t, uint32_t>> BrokenRanges, SplitReaches;
	for(const UnreadableSpan &Span : Input.UnreadableSpans) if(Span.IsSplitReading) SplitReaches.emplace_back(Span.Start, Span.End);
	std::ranges::sort(SplitReaches);
	for(size_t Idx = 1; Idx < SplitReaches.size(); ++Idx) {
		SplitReaches[Idx].second = std::max(SplitReaches[Idx].second, SplitReaches[Idx - 1].second);
	}
	// ノードが処理系で読みが分かれる継続の範囲の中に在るか（其の範囲の破損は継続の読みの差で生じ，識別出来ない構文に数えない，整形仕様 11.3）
	const auto IsInSplitReading = [&Src, &SplitReaches](const TSNode Node) -> bool {
		const uint32_t Start = Src.OffsetInInput(Src.GetStart(Node)), End = Src.OffsetInInput(Src.GetEnd(Node));
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After =
		std::ranges::upper_bound(SplitReaches, Start, {}, &std::pair<uint32_t, uint32_t>::first);
		// ノードの始まり迄に始まる範囲の何れかがノードの終わり迄及ぶかの返戻
		return After != SplitReaches.begin() && std::prev(After)->second >= End;
	};
	// 閉じ迄読んだ文字列の開始・終端の記号の位置（回復が記号を分けても再び開きとして読まない）
	std::unordered_set<size_t> ReadDelimiters;
	uint32_t ErrorEnd = std::numeric_limits<uint32_t>::max(); // 開きを読んで居るエラー領域の終わり
	// エラー領域の引用符の閉じの探索
	// エラーノードで得た開引用符から，エスケープを区別して同じ行の閉じを探す
	const auto IsUnclosed =
	[&Src, &Input, &MarkUnclosedTail, &ReadDelimiters, &ErrorEnd, &Rules](const uint32_t Start, const std::string_view Quote) ->
	bool {
		// 一致する通常引用の改行とエスケープの事実
		const std::vector<LiteralReading>::const_iterator Literal = std::ranges::find_if(
			Rules.Literals,
			[Quote](const LiteralReading &Candidate) -> bool {
				// 同じ引用の開きかの返戻
				return Candidate.Open == Quote && Candidate.Delimiter == LiteralDelimiter::Fixed;
			}
		);
		const bool IsKnown = Literal != Rules.Literals.end();
		// 登録の無いエラーノードでは，バックスラッシュのエスケープを持つ行内の引用と読む
		const auto [End, IsClosed] =
		ParseAdapter::FindLiteralEnd(Src, Start, IsKnown ? *Literal : LiteralReading{.Open = Quote, .Close = Quote});
		if(IsClosed) {
			ReadDelimiters.insert(End);
			// エラーの後の原文で閉じるリテラルは，パーサーが別の構文と読んだ後続のトークンを内容に含む為，閉じ迄を保護する（整形仕様 5.4）
			if(IsKnown && End >= ErrorEnd) {
				const uint32_t Offset = Src.OffsetInInput(Start);
				Input.UnreadableOffsets.push_back(Offset);
				Input.UnreadableSpans.push_back({Offset, Src.OffsetInInput(End + static_cast<uint32_t>(Literal->Close.size()))});
			}
		} else if(IsKnown && Literal->CanCrossLine) MarkUnclosedTail(Start);
		// 行の残りが内容と定まるのは，言語が登録するリテラルだけ
		else if(IsKnown) Input.UnclosedLines.emplace_back(Start, End);
		// 閉じない引用かの返戻
		return !IsClosed;
	};
	// 接頭辞後の未閉判定（生・三重・逐語文字列は残り全体で閉じを探索）
	// 行を跨げる文字列の引用符の長さ（其の引用符で始まらなければ０）
	const auto MultilineQuoteLen = [&Rules](const std::string_view Text) -> size_t {
		// 行を跨げる引用符の照合
		for(const LiteralReading &Literal : Rules.Literals) {
			if(
				Literal.CanCrossLine && Literal.Open.size() > 1 &&
				(Literal.Delimiter == LiteralDelimiter::Fixed || Literal.Delimiter == LiteralDelimiter::Repeated) &&
				Text.starts_with(Literal.Open)
			// 一致した引用符の長さの返戻
			) return Literal.Open.size();
		}
		// 行を跨げる引用符で始まらない事の返戻
		return 0;
	};
	// 閉じて居ない開きの判定
	// パーサーが引用符と読んだ位置の外では，言語が登録する開きだけをリテラルの開きと読む（Python のバッククォート，Swift の `'` 等は開きでない）
	const auto IsUnclosedOpening = [&Src, &Input, &MarkUnclosedTail, &ReadDelimiters, &IsUnclosed, &MultilineQuoteLen, &Rules](
		const uint32_t Start,
		const bool IsReadAsQuote
	) -> bool {
		// 閉じない複数行のリテラルへ取り込まれた後続部分の返戻
		if(Input.UnclosedTail && Start >= *Input.UnclosedTail) return true;
		// 先に読んだ文字列の開始・終端の記号の返戻
		if(ReadDelimiters.contains(Start)) return false;
		// 文字列接頭辞に対応する閉引用符の探索
		const std::string &Whole = Src;
		const std::string_view Text = std::string_view(Whole).substr(Start);
		size_t Prefix = 0;
		for(size_t Len = std::min<size_t>(Text.size(), 3); Len; --Len) {
			if(std::ranges::find(Rules.StrPrefixes, Text.substr(0, Len)) != Rules.StrPrefixes.end()) {
				// 一致した接頭辞長の記録
				Prefix = Len;
				break;
			}
		}
		const std::string_view Rest = Text.substr(Prefix), Head = Text.substr(0, Prefix);
		// 接頭辞が文字列の形の一覧に在るか
		const auto IsHeadIn = [&Head](const std::vector<std::string_view> &Heads) -> bool {
			// 一覧の接頭辞かの返戻
			return std::ranges::find(Heads, Head) != Heads.end();
		};
		// 接頭辞の後にトークンが無ければ文字列の開きではない事の返戻
		if(Rest.empty()) return false;
		if(!Prefix && !Rules.LabelPrefix.empty() && Rest.starts_with(Rules.LabelPrefix)) {
			const size_t NameStart = Rules.LabelPrefix.size();
			size_t NameEnd = NameStart;
			while(NameEnd < Rest.size() && IsWordChar(static_cast<unsigned char>(Rest[NameEnd]))) ++NameEnd;
			// 記号の後の名前に閉じが続かないラベル・ライフタイム（Rust の `'a`）は文字列の開きではない事の返戻
			if(NameStart < NameEnd && !Rest.substr(NameEnd).starts_with(Rules.LabelPrefix)) return false;
		}
		const bool DoesDoubleClose = IsHeadIn(Rules.VerbatimStrPrefixes);
		std::string Close, Escape;
		size_t OpenLen = 1;
		// 開きの引用符の読取規則の登録が物理行を跨げるか（登録の無い引用符は跨げない）
		const auto CanQuoteCross = [&Rules](const std::string_view Quote) -> bool {
			// 同じ開きの登録が行を跨げるかの返戻
			return std::ranges::any_of(
				Rules.Literals,
				[Quote](const LiteralReading &Literal) -> bool {
					// 同じ開きで行を跨げる登録かの返戻
					return Literal.Open == Quote && Literal.CanCrossLine;
				}
			);
		};
		// 閉じを探す範囲が入力の末尾迄か（跨げない物は開きの行の終わり迄）
		bool CanCross = true;
		if(Rest.front() == '#' && IsHeadIn(Rules.HashQuotePrefixes)) {
			// 連続した区切の途中を新たな開きとして読まない事の返戻
			if(!Prefix && Start && Whole[Start - 1] == '#') return false;
			const size_t Hashes = Rest.find_first_not_of('#');
			// `#` の並びの後が引用符でなければ文字列の開きではない事の返戻
			if(Hashes == std::string_view::npos || Rest[Hashes] != '"') return false;
			const size_t Quotes = std::max<size_t>(MultilineQuoteLen(Rest.substr(Hashes)), 1);
			Close.assign(Quotes, '"').append(Hashes, '#');
			OpenLen = Hashes + Quotes;
			CanCross = Quotes > 1 || CanQuoteCross(Rest.substr(Hashes, Quotes));
			if(!Prefix) {
				const std::vector<LiteralReading>::const_iterator Literal = std::ranges::find_if(
					Rules.Literals,
					[&Rest, Hashes](const LiteralReading &Candidate) -> bool {
						// `#` の並びの後の引用符で始まる登録かの返戻
						return Rest.substr(Hashes).starts_with(Candidate.Open);
					}
				);
				if(Literal != Rules.Literals.end() && !Literal->Escape.empty()) Escape = std::string(Literal->Escape).append(Hashes, '#');
			}
		} else if(
			const std::vector<LiteralReading>::const_iterator Paired = std::ranges::find_if(
				Rules.Literals,
				[Text](const LiteralReading &Candidate) -> bool {
					// 対応１文字の区切の開きに区切の記号が続くかの返戻
					return Candidate.Delimiter == LiteralDelimiter::Paired && Text.size() > Candidate.Open.size() &&
					Text.starts_with(Candidate.Open) && std::ispunct(static_cast<unsigned char>(Text[Candidate.Open.size()]));
				}
			); Paired != Rules.Literals.end()
		) {
			// 開きの記号は文字列の接頭辞と同じ字を含み得る為，接頭辞を除く前の原文で照らした開きの区切が，登録の対の開きならネストを数えて其の対の閉じで閉じ，其の外の記号なら同じ字で閉じる
			const char Opener = Text[Paired->Open.size()];
			const size_t Pair = Paired->Close.find(Opener);
			const char Closer = Pair != std::string_view::npos && !(Pair % 2) ? Paired->Close[Pair + 1] : Opener;
			size_t Depth = 1;
			for(size_t Pos = Start + Paired->Open.size() + 1; Pos < Whole.size(); ++Pos) {
				if(!Paired->Escape.empty() && std::string_view(Whole).substr(Pos).starts_with(Paired->Escape)) Pos += Paired->Escape.size();
				else if(Whole[Pos] == Closer && !--Depth) {
					for(size_t At = Start; At < Start + Paired->Open.size() + 1; ++At) ReadDelimiters.insert(At);
					ReadDelimiters.insert(Pos);
					// 区切の閉じに達した事の返戻
					return false;
				} else if(Whole[Pos] == Opener && Closer != Opener) ++Depth;
			}
			MarkUnclosedTail(Start);
			// 区切の閉じがファイルの残りに無い事の返戻
			return true;
		// 引用符無の返戻
		} else if(
			Rest.front() != '"' && Rest.front() != '\'' && Rest.front() != '`' || !IsReadAsQuote && std::ranges::none_of(
				Rules.Literals,
				[Rest](const LiteralReading &Literal) -> bool {
					// 引用符で始まる登録かの返戻
					return Rest.starts_with(Literal.Open);
				}
			)
		) return false;
		else if(IsHeadIn(Rules.RawStrPrefixes) && Rest.front() == '"') {
			const size_t Paren = Rest.substr(0, 18).find('('); // 引用符と最大１６文字の区切に続く開括弧迄
			// 区切の `(` が無ければ生文字列の開きではない事の返戻
			if(Paren == std::string_view::npos) return false;
			Close.assign(1, ')').append(Rest.substr(1, Paren - 1)).push_back('"');
			OpenLen = Paren + 1;
		} else if(const size_t Len = MultilineQuoteLen(Rest)) {
			const std::vector<LiteralReading>::const_iterator Literal = std::ranges::find_if(
				Rules.Literals,
				[Rest](const LiteralReading &Candidate) -> bool {
					// 複数引用符の開きかの返戻
					return Rest.starts_with(Candidate.Open) && Candidate.CanCrossLine;
				}
			);
			OpenLen = Literal->Delimiter == LiteralDelimiter::Repeated ? std::min(Rest.find_first_not_of(Rest.front()), Rest.size()) : Len;
			Close.assign(OpenLen, Rest.front());
			Escape = Literal->Escape;
		} else if(DoesDoubleClose || Rest.front() == '"' && IsHeadIn(Rules.HashQuotePrefixes) && CanQuoteCross("\"")) Close = "\"";
		// 通常の引用符が閉じて居ないかの返戻
		else return IsUnclosed(Start + static_cast<uint32_t>(Prefix), Rest.substr(0, 1));
		size_t Found = Whole.find(Close, Start + Prefix + OpenLen);
		// エスケープした引用符と，逐語文字列の２重の引用符を閉じと取り違えない
		while(Found != std::string::npos) {
			if(DoesDoubleClose && std::string_view(Whole).substr(Found + Close.size()).starts_with(Close)) {
				Found = Whole.find(Close, Found + (Close.size() << 1));
				continue;
			}
			size_t Before = Found;
			if(!Escape.empty()) {
				while(Escape.size() < Before + 1 && std::string_view(Whole).substr(Before - Escape.size(), Escape.size()) == Escape) {
					Before -= Escape.size();
				}
			}
			if(Escape.empty() || !((Found - Before) / Escape.size() & 1)) break;
			Found = Whole.find(Close, Found + 1);
		}
		// 行を跨げない文字列は，開きの行の後の閉じを其の閉じとしない
		const bool IsClosed = Found != std::string::npos && (CanCross || Found < Whole.find('\n', Start));
		if(IsClosed) {
			for(size_t Pos = Start; Pos < Start + Prefix + OpenLen; ++Pos) ReadDelimiters.insert(Pos);
			for(size_t Pos = Found; Pos < Found + Close.size(); ++Pos) ReadDelimiters.insert(Pos);
		} else if(!CanCross) {
			Input.UnclosedLines.emplace_back(Start, static_cast<uint32_t>(std::min(Whole.find('\n', Start), Whole.size())));
		} else MarkUnclosedTail(Start);
		// 文字列の閉じの区切が其の読める範囲に無いかの返戻
		return !IsClosed;
	};
	// 引用符の字を地の文も含む文法では，閉じない属性値の開きだけをリテラルの閉じない開きと読む（エラーが在る時だけ求める，整形仕様 5.4）
	const bool HasAttributeVals = !Rules.AttributeValQuotes.empty();
	const std::optional<uint32_t> OpenVal =
	HasAttributeVals && Src.IsParsed() && Src.HasError(Src.GetRoot()) ? UnclosedAttributeValAt(Src) : std::nullopt;
	// JSX は最外コンテナーを１度だけ調べ，`ERROR` 毎の祖先探索の２乗化を回避
	uint32_t JsxCheckedEnd = 0;
	// 其のエラー自身の範囲では境界を確定出来ないエラーのマーカー
	// 丸括弧・角括弧のトークンの原文順の対の相手の記録番号（エラーが在る時だけ１度求める，対の無い物は最大値）
	std::vector<uint32_t> BracketPartners;
	std::vector<bool> HasMissingCloser; // パーサーが閉括弧を補った構文のマーカー（同じ走査で求める）
	std::vector<uint32_t> HeaderBlocks; // 各ノードの後に続く最も内側の本体の記録番号
	// 対の両方をエラーが捨てた括弧で，両方が同じ構文の見出に在る物か（後に続く実在の波括弧の本体の境界は，其の対に依らずに確定する，整形仕様 5.4）
	const auto IsHeaderPair = [&Src, &HeaderBlocks](const uint32_t Left, const uint32_t Right) -> bool {
		const std::vector<ParsedTree::NodeRelation> &Records = Src.Syntax.Relations->Parents.Records;
		const uint32_t Open = std::min(Left, Right), Close = std::max(Left, Right);
		// 対の片方を構文が持つ場合の返戻
		if(!Src.IsError(Src.GetNodeAt(Records[Open].Parent).Node) || !Src.IsError(Src.GetNodeAt(Records[Close].Parent).Node)) {
			return false;
		}
		constexpr uint32_t None = std::numeric_limits<uint32_t>::max();
		if(HeaderBlocks.empty()) {
			HeaderBlocks.resize(Records.size(), None);
			// 親から子へ本体を引き継ぎ，後続の兄弟に本体が在れば其れを優先
			for(uint32_t Owner = 0; Owner < Records.size(); ++Owner) {
				if(Src.Is(Src.GetNodeAt(Owner).Node, Core::Role::StmtHost)) continue;
				uint32_t Next = HeaderBlocks[Owner];
				const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Owner);
				for(size_t Idx = Parts.size(); Idx--;) {
					const ParsedChild &Part = Parts[Idx];
					HeaderBlocks[Part.Relation] = Next;
					if(Src.Is(Part.Node, Core::Role::Block)) Next = Part.Relation;
				}
			}
		}
		const uint32_t Body = HeaderBlocks[Open];
		// 本体を持つ構文の見出の外に在る事の返戻
		if(Body == None) return false;
		const std::span<const ParsedChild> Braces = Src.GetChildrenAt(Body);
		// 対の後に，両端の波括弧が実在する本体が続くかの返戻
		return Src.GetNodeAt(Close).End <= Src.GetNodeAt(Body).GetStart() && Braces.size() > 1 && !Braces.front().IsMissing &&
		Src.Is(Braces.front().Node, Core::Role::OpeningBraceToken) && !Braces.back().IsMissing &&
		Src.Is(Braces.back().Node, Core::Role::ClosingBraceToken);
	};
	std::optional<std::unordered_set<uint32_t>> KnownOffsets; // エラーの始まりより前に記録した読取不能な位置
	// エラーの始まりの記録（読取不能なコメントの位置は，エラーの始まりだけを表す物に数えない）
	const auto RecordErrorStart = [&Src, &Input, &KnownOffsets](const TSNode Node) -> void {
		const uint32_t Offset = Src.OffsetInInput(Src.GetStart(Node));
		if(!KnownOffsets) KnownOffsets.emplace(Input.UnreadableOffsets.begin(), Input.UnreadableOffsets.end());
		if(!KnownOffsets->contains(Offset)) Input.ErrorOffsets.push_back(Offset);
		Input.UnreadableOffsets.push_back(Offset);
		// 終了
		return;
	};
	const auto MarkWide = [&Src, &Input](const TSNode Node) -> void {
		if(const ParsedChild *const Record = Src.FindRecordedNode(Node)) {
			if(Input.WideErrors.size() <= Record->Relation) Input.WideErrors.resize(Src.GetRelationCount());
			Input.WideErrors[Record->Relation] = 1;
		}
		// 終了
		return;
	};
	// 同じ綴りの開きのトークンを調べ終えた範囲
	struct OpenerScan {
		size_t Next = 0; // 次に調べる位置
		size_t Stray = std::string_view::npos; // 中身を持つトークンの節の外に在る最初の位置
		size_t Record = 0; // 次に読む節の記録番号
		uint32_t LexemeEnd = 0; // 読み終えた節の内，中身を持つトークンの節の終わりの最大
	};
	std::unordered_map<std::string_view, OpenerScan> OpenerScans;
	// リテラルの開きのトークンと同じトークンが，其の前の原文で中身を持つトークンの節の外に在るか（綴り毎に前の呼出の続きから原文順に調べ，原文長 B，節の数 N に対し，同じ綴りの呼出の全体で平均 O(B + N)）
	const auto HasStrayOpener = [&Src, &OpenerScans](const TSNode Literal) -> bool {
		// 開きのトークンを持たないリテラルは判ずる物が無い事の返戻
		if(!ts_node_child_count(Literal)) return false;
		const std::string_view Opener = Src.GetView(ts_node_child(Literal, 0)), Text = Src.GetCodeText();
		// 空の開きは判ずる物が無い事の返戻
		if(Opener.empty()) return false;
		const uint32_t Start = Src.GetStart(Literal);
		OpenerScan &Scan = OpenerScans[Opener];
		while(Scan.Stray == std::string_view::npos) {
			Scan.Next = Text.find(Opener, Scan.Next);
			if(Scan.Next >= Start) break;
			// 節は互いに素か入れ子の為，此の位置迄に始まる節の終わりの最大で，トークンの全体を含む節の有無が決まる
			for(; Scan.Record < Src.GetRelationCount() && Src.GetNodeAt(Scan.Record).GetStart() <= Scan.Next; ++Scan.Record) {
				const ParsedChild &Record = Src.GetNodeAt(Scan.Record);
				if(Scan.LexemeEnd < Record.End && IsContentLexeme(Src, Record.Node)) Scan.LexemeEnd = Record.End;
			}
			if(Scan.LexemeEnd < Scan.Next + Opener.size()) Scan.Stray = Scan.Next;
			++Scan.Next;
		}
		// 中身を持つトークンの節の外に，同じトークンが在るかの返戻
		return Scan.Stray < Start;
	};
	// 文の間の区切をパーサーが補った構文の，補いの前後の文の範囲の記録
	// 補ったトークンは節に現れず，補いを直下に持つ構文だけがエラーのフラグを持つ
	// 前後の文の間に実在の改行が在る補い（行末の空白・行継続等を読めない物）は，原文の境界を失わない
	const auto RecordLostBoundaries = [&Src, &Input, &Rules](const ParsedChild &Host) -> void {
		const std::vector<ParsedTree::NodeRelation> &Records = Src.Syntax.Relations->Parents.Records;
		const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Host.Relation);
		// 改行も区切も挟まずに続く２つの構文を１つの範囲として記録したか
		const auto Record = [&Src, &Input](const ParsedChild &Left, const ParsedChild &Right) -> bool {
			// 区切のトークンと，自身を保護するエラーと，実在の改行で分れる構文の返戻
			if(
				!Left.IsNamed || !Right.IsNamed || Src.IsError(Left.Node) || Src.IsError(Right.Node) ||
				Src.GetCodeText().substr(Left.End, Right.GetStart() - Left.End).find('\n') != std::string_view::npos
			) return false;
			const uint32_t Start = Src.OffsetInInput(Left.GetStart());
			Input.UnreadableOffsets.push_back(Start);
			Input.UnreadableSpans.push_back({Start, Src.OffsetInInput(Right.End), false});
			if(!Src.IssueOffset) Src.IssueOffset = Left.GetStart();
			// 範囲を記録した事の返戻
			return true;
		};
		const bool HasVisibleError = std::ranges::any_of(
			Parts,
			[](const ParsedChild &Part) -> bool {
				// 子自身がエラーを持つかの返戻
				return ts_node_has_error(Part.Node);
			}
		);
		bool HasRecorded = false;
		const bool IsRoot = Records[Host.Relation].Parent == std::numeric_limits<uint32_t>::max(); // 最上位の並びか
		// 文を改行か区切だけで終える文法では，並びの他の子のエラーに依らず，区切の無い文の境界を補いと定めれる
		if((!HasVisibleError || Rules.HasIndentBlocks) && (IsRoot || Src.Is(Host.Node, Core::Role::StmtHost))) {
			const ParsedChild *Prev = nullptr;
			for(const ParsedChild &Part : Parts) {
				if(Src.Is(Part.Node, Core::Role::Comment)) continue;
				// 後に区切を求めないアノテーションと，変数以外の宣言は，其の終わりで境界が定まる
				const bool IsClosed = Prev && IsRoot && Src.GetReading().CanAdjoinRootDefs && (
					Src.Is(Prev->Node, Core::Role::AnnotationParts) ||
					Src.Is(Prev->Node, Core::Role::DocumentableDecl) && !Src.Is(Prev->Node, Core::Role::MemberFieldRank)
				);
				if(Prev && !IsClosed) HasRecorded = Record(*Prev, Part) || HasRecorded;
				Prev = &Part;
			}
		}
		// 並びの中に補いの無い構文は，其の終わりを補った物とし，外側の次の構文との間を照合する
		if(HasVisibleError || HasRecorded) return;
		const ParsedChild *Next = nullptr;
		for(uint32_t At = Host.Relation; !Next && At != std::numeric_limits<uint32_t>::max(); At = Records[At].Parent) {
			Next = GetNextCodeSibling(Src, At);
		}
		if(Next) Record(Host, *Next);
		// 終了
		return;
	};
	bool HasLostOpener = false; // コードの始まりを読めない位置を記録したか
	// 既存 `ERROR` は部分整形で許容し新規分だけ破壊判定（O(1) のフラグで健全なら全木走査を省略）
	// 親子表の記録で確定する読めない葉（幅０の名前・被演算子のフィールドと文の位置の記号のトークン）も破損の判定へ含める為，判定の前に記録する
	if(Src.IsParsed()) Src.RecordNodeRelations();
	if(Src.IsParsed() && (Src.HasError(Src.GetRoot()) || Src.HasUnreadLeaves())) {
		HasDescendantWithAncestorsOf(
			Src.GetRoot(),
			[&](const TSNode Cur, const std::span<const TSNode> Ancestors) -> bool {
				// 型を持たないノードの内側は調べない事の返戻
				if(ts_node_is_null(Cur)) return false;
				if(Src.GetStart(Cur) >= JsxCheckedEnd && ts_node_has_error(Cur) && Src.Is(Cur, Core::Role::RenderedChildren)) {
					// 検査済 JSX コンテナー範囲の更新
					JsxCheckedEnd = Src.GetEnd(Cur);
					HasDescendantWithAncestorsOf(
						Cur,
						[&Src, &MarkWide, &HasJsxError](const TSNode Inner, const std::span<const TSNode> InnerAncestors) -> bool {
							// JSX のコンテナーの中の破損した `ERROR` は，地の文と式の境界を確定出来ない
							if(Src.Is(Inner, Core::Role::Error) && IsBrokenNode(Src, Inner, InnerAncestors)) {
								MarkWide(Inner);
								HasJsxError = true;
							}
							// 全ての破損にマーカーを付ける迄続ける事の返戻
							return false;
						}
					);
				}
				// 破損の判定は `IsBrokenNode` に集約する（文字列リテラル直下の `ERROR` は中身のテキストで構文は壊れて居ない）
				const bool IsTreeBroken = IsBrokenNode(Src, Cur, Ancestors) &&
				!(Rules.CanTolerateTrailingCommaError && !ts_node_is_null(JsonTrailingCommaToken(Src, Cur)));
				// 綴りの終わりをパーサーが補った葉（補ったトークンは節に現れず，全体を補った幅０の葉は始まりを持たない）と，コードの終了タグの後の開始タグを読めないエラーは，後の原文がコードかを確定出来ない為，原文の終わり迄を保護する（整形仕様 5.4）
				if(!HasLostOpener) {
					bool IsLost =
					!ts_node_child_count(Cur) && ts_node_has_error(Cur) && !ts_node_is_missing(Cur) && !Src.IsError(Cur) && Src.GetLen(Cur);
					if(Src.GetReading().HasOuterText && Src.IsError(Cur)) for(const ParsedChild &Child : Src.GetChildrenOf(Cur)) {
						IsLost = Src.Is(Child.Node, Core::Role::PhpEndTag) || IsLost && !Src.Is(Child.Node, Core::Role::CodeOpeningTag);
					}
					if(IsLost) {
						HasLostOpener = true;
						const uint32_t Start = Src.OffsetInInput(Src.GetStart(Cur));
						Input.UnreadableOffsets.push_back(Start);
						Input.UnreadableSpans.push_back({Start, Src.OffsetInInput(static_cast<uint32_t>(Src.GetCodeText().size())), false});
						if(!Src.IssueOffset) Src.IssueOffset = Src.GetStart(Cur);
					}
				}
				// パーサーが補った文の区切の前後は，文の境界を確定出来ない為，両方の文を含む範囲を保護する（整形仕様 5.4）
				if(ts_node_child_count(Cur) && ts_node_has_error(Cur) && !Src.IsError(Cur)) {
					if(const ParsedChild *const Host = Src.FindRecordedNode(Cur)) RecordLostBoundaries(*Host);
				}
				// 読めない記号のトークンはエラーのノードを持たない為，其の位置を読取不能な位置として保護の範囲を入力側で確定する（整形仕様 5.4）
				if(IsTreeBroken && Src.IsUnreadOperand(Cur)) Input.UnreadableOffsets.push_back(Src.OffsetInInput(Src.GetStart(Cur)));
				if(IsTreeBroken && Src.Is(Cur, Core::Role::Error)) {
					// 原文の対を外側に持つ丸括弧・角括弧のトークンを含むエラーは，其の領域で外側の構文の境界を閉じれない為，外側の構文単位へ保護境界を広げる位置として記録（整形仕様 5.4 の表の３行目，エラーの中のエラーは外側のエラーで判ずる）
					// パーサーが閉じを補った構文は，其の欠落を含む単位が別に保護し，余った閉じのエラーの前後の境界を変えない
					// 両方をエラーが捨てた見出の中の対も，後の本体の境界を変えない
					if(
						const ParsedChild *const Record = Src.FindRecordedNode(Cur); Record && std::ranges::none_of(
							Ancestors,
							[&Src](const TSNode Ancestor) -> bool {
								// エラーの祖先かの返戻
								return Src.Is(Ancestor, Core::Role::Error);
							}
						)
					) {
						if(BracketPartners.empty()) BracketPartners = ParseAdapter::MatchBrackets(Src, HasMissingCloser);
						for(uint32_t Idx = Record->Relation + 1; Idx < BracketPartners.size() && Src.GetNodeAt(Idx).GetStart() < Record->End; ++Idx) {
							if(BracketPartners[Idx] == std::numeric_limits<uint32_t>::max()) continue;
							const ParsedChild &Partner = Src.GetNodeAt(BracketPartners[Idx]);
							if(
								Partner.GetStart() >= Record->GetStart() && Partner.End <= Record->End ||
								HasMissingCloser[Src.Syntax.Relations->Parents.Records[Partner.Relation].Parent] || IsHeaderPair(Idx, Partner.Relation)
							) continue;
							RecordErrorStart(Cur);
							break;
						}
					}
					// 式のトークンを前処理へ取り込んだエラーは，外側の構文単位へ保護境界を広げる位置として記録
					if(Profile.GetRules().HasLineDirectives) {
						const std::span<const ParsedChild> Children = Src.GetChildrenOf(Cur);
						const auto IsDirective = [&Src](const TSNode Node) -> bool {
							// 前処理の構文又は其の開始・終了のトークンかの返戻
							return Src.Is(Node, Core::Role::PreprocDirectiveOpen) || Src.Is(Node, Core::Role::PreprocDirectiveClose) ||
							Src.Is(Node, Core::Role::PreprocNode);
						};
						const TSNode First = Children.empty() ? TSNode{} : Children.front().Node;
						// 開始・終了とディレクティブ本体，又は置換本文でない前処理の葉だけを見出の開始とする
						const bool IsDirectiveHead = Src.GetStart(First) == Src.GetStart(Cur) && (
							Src.Is(First, Core::Role::PreprocDirectiveOpen) || Src.Is(First, Core::Role::PreprocDirectiveClose) ||
							Src.Is(First, Core::Role::Preproc) ||
							Src.Is(First, Core::Role::PreprocNode) && !Src.Is(First, Core::Role::MacroBody) && !ts_node_child_count(First)
						);
						if(!IsDirectiveHead) for(const ParsedChild &Child : Children) if(IsDirective(Child.Node)) {
							RecordErrorStart(Cur);
							break;
						}
					}
					// JSX の子の並びの直下のエラーは地の文の位置に在り，引用符の字はリテラルの開きでない
					const bool IsInText = !Ancestors.empty() && Src.Is(Ancestors.back(), Core::Role::RenderedChildren);
					ErrorEnd = Src.GetEnd(Cur);
					// 属性値の開きは，エラーの子の分方に依らずエラーの範囲に在るかで決める
					bool IsOpen = HasAttributeVals ?
					OpenVal && Src.GetStart(Cur) <= *OpenVal && *OpenVal < Src.GetEnd(Cur) :
					!IsInText && IsUnclosedOpening(Src.GetStart(Cur), false);
					if(IsOpen && HasAttributeVals) MarkUnclosedTail(*OpenVal);
					if(!IsOpen && !HasAttributeVals && !IsInText) {
						// エラーの内側の開きが，其の後の原文との境界を失わせるか
						// 行を跨げないリテラルの範囲は其の行で終わる為，行で文を終え，インデントで本体を区切る文法では，後の行の文の境界を確定出来る（整形仕様 5.4 の表の２行目，行の残りは投影がエラー領域とする）
						const auto HasOpeningAt = [&Input, &IsUnclosedOpening, &Rules](const uint32_t Pos, const bool IsReadAsQuote) -> bool {
							const size_t Lines = Input.UnclosedLines.size();
							// 後の原文との境界を失わせる閉じない開きかの返戻
							return IsUnclosedOpening(Pos, IsReadAsQuote) && (!Rules.HasIndentBlocks || Input.UnclosedLines.size() == Lines);
						};
						uint32_t From = Src.GetStart(Cur);
						TSNode Prev{}; // 直前の子
						ForEachChild(
							Cur,
							[&](const TSNode Child) -> bool {
								// パーサーが読み飛ばした接頭辞・引用符も，子の間の未読範囲で読む
								const uint32_t Start = Src.GetStart(Child);
								for(; From < Start && !IsOpen; ++From) IsOpen = HasOpeningAt(From, false);
								// ２重の引用符を閉じと余分な引用符へ分けた回復では，直前のリテラルの実在する開きから読む
								if(!IsOpen && Start && Src.Is(Child, Core::Role::QuoteToken)) {
									if(!ts_node_is_null(Prev) && Src.GetEnd(Prev) == Start) {
										if(
											const TSNode Literal = ts_node_named_descendant_for_byte_range(Prev, Start - 1, Start - 1);
											Src.Is(Literal, Core::Role::StrLikeAll) || Src.Is(Literal, Core::Role::LiteralInterior)
										) IsOpen = HasOpeningAt(Src.GetStart(Literal), true);
									}
								}
								// 名前付の開始トークンと，接頭辞だけをエラーへ分けた開始も同じ規則で読む（引用符の後も読んだ構文（Rust のラベルの `'a` 等）は開きでない）
								if(!IsOpen && !ts_node_child_count(Child)) IsOpen = HasOpeningAt(Start, Src.Is(Child, Core::Role::QuoteToken));
								From = Src.GetEnd(Child);
								Prev = Child;
								// 閉じない文字列を見付ける迄次の子へ進む事の返戻
								return !IsOpen;
							}
						);
						for(; From < Src.GetEnd(Cur) && !IsOpen; ++From) IsOpen = HasOpeningAt(From, false);
					}
					ErrorEnd = std::numeric_limits<uint32_t>::max();
					// 閉じない文字列の開きを含むエラーは，其の後の原文との境界を確定出来ない
					if(IsOpen) MarkWide(Cur);
					HasOpenStr = HasOpenStr || IsOpen;
				}
				// 閉引用符だけを補完したリテラルも，実在する開きから末尾の所有範囲を確定する
				// 前の原文に中身を持つトークンのノードに属さない同じ開きのトークンが在れば，パーサーが其の開きを他のトークンへ取り込み，此の開きは其の閉じの読違であり得る為，閉じない開きと定めない
				if(Src.IsMissing(Cur) && IsTreeBroken && !Ancestors.empty()) {
					if(const TSNode Parent = Ancestors.back(); IsContentLexeme(Src, Parent) && !HasStrayOpener(Parent)) {
						HasOpenStr = IsUnclosedOpening(Src.GetStart(Parent), true) || HasOpenStr;
					}
				}
				// 範囲を限定出来る初期値の欠落と，境界を確定出来ない括弧等の欠落を区別する
				if(Src.IsMissing(Cur) && IsTreeBroken && !IsLocalMissingValue(Src, Cur, Ancestors)) HasInputMissing = true;
				if(IsTreeBroken) {
					HasInputError = true;
					BrokenRanges.emplace_back(Src.GetStart(Cur), Src.GetEnd(Cur));
					if(ShouldProtectValues) {
						const ParsedChild *const Record = Src.FindRecordedNode(Cur);
						HasValueError = HasValueError || Record && IsInDeclaration[Record->Relation];
					}
					// 処理系で読みが分かれる継続の範囲の中の破損は，其の範囲の保護の区分に任せる
					if(!IsInSplitReading(Cur)) {
						if(!Src.IssueOffset) Src.IssueOffset = Src.GetStart(Cur);
						// 最上位に値を１つだけ置く記法は読みの文法が入力の構文の全てを定める為，許容した末尾カンマ以外の破損を入力の文法違反とする（整形仕様 11.3）
						Src.Issue = HasOpenStr || HasUnclosedLine || Rules.HasSingleRootVal ? ParseIssue::InputSyntax : ParseIssue::UnrecognizedSyntax;
					}
				}
				// 閉じない本文の開きから後は全て其の内容の為の打切の返戻（他の破損の後は，後の行の閉じない開きも記録する為に続ける）
				return HasOpenStr && Input.UnclosedTail;
			},
			Rules.RejectedSyntax.empty() && !Src.HasUnreadLeaves()
		);
	}
	std::ranges::sort(Input.UnclosedLines);
	// CSS / SCSS の宣言値の後の行コメントをパーサーがトークンへ呑み，行末をエラー領域の外へ置いた場合は，境界を確定出来る外側の構文単位を保護する（整形仕様 5.4）
	// 行末空白を整えると後続の波括弧がコメント内へ入る為，エラー領域だけでは境界を確定出来ない
	std::vector<std::pair<uint32_t, uint32_t>> ErrorRanges;
	if(Rules.CanAbsorbRulesIntoValComments && HasInputError) {
		if(Src.Is(Src.GetRoot(), Core::Role::Error)) ErrorRanges.emplace_back(Src.GetStart(Src.GetRoot()), Src.GetEnd(Src.GetRoot()));
		else {
			WalkChildrenCursor(
				Src.GetRoot(),
				[&](const TSNode Node) -> bool {
					// エラー領域でないノードの子を辿る事の返戻
					if(!Src.Is(Node, Core::Role::Error)) return true;
					ErrorRanges.emplace_back(Src.GetStart(Node), Src.GetEnd(Node));
					// 内側のエラー領域を重ねて記録しない事の返戻
					return false;
				}
			);
		}
	}
	// 逐語領域内の位置の判定
	if(
		const auto IsProtectedAt = [&ErrorRanges](const uint32_t Pos) -> bool {
			// 位置を含み得るエラー領域の探索
			const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After = std::upper_bound(
				ErrorRanges.begin(),
				ErrorRanges.end(),
				Pos,
				[](const uint32_t Val, const std::pair<uint32_t, uint32_t> &Range) -> bool {
					// 領域の始まりとの比較の返戻
					return Val < Range.first;
				}
			);
			// 外側のエラー領域の中に在る位置かの返戻
			return After != ErrorRanges.begin() && Pos < std::prev(After)->second;
		}; Rules.CanAbsorbRulesIntoValComments && HasInputError && HasDescendantOf(
			Src.GetRoot(),
			[&Src, &IsProtectedAt](const TSNode Node) -> bool {
				// 宣言値のエラーの検査
				// 宣言値に属するエラーでない場合の未該当の返戻
				if(!Src.Is(Node, Core::Role::Error)) return false;
				const TSNode Declaration = Src.GetParentOf(Node);
				// 宣言の直接子でないエラーの返戻
				if(!Src.Is(Declaration, Core::Role::TypedDecl)) return false;
				// 宣言値の始まりより前のエラーの返戻
				if(
					const TSNode Separator = Src.GetChild(Declaration, 1);
					!Src.Is(Separator, Core::Role::ColonToken) || Src.GetStart(Node) < Src.GetEnd(Separator)
				) return false;
				// 直前の区切トークンの追跡準備
				TSNode Prev{};
				// 隣り合う２つの `/` のトークンを子に持ち，其の行の終わりがエラー領域の外に在るエラー領域かの返戻
				return HasChildOf(
					Node,
					[&Src, &Prev, &IsProtectedAt](const TSNode Child) -> bool {
						// 隣り合う２つの斜線トークンの接続の判定
						const bool IsJoined =
						!ts_node_is_null(Prev) && !ts_node_is_missing(Prev) && !ts_node_is_missing(Child) && Src.Is(Prev, Core::Role::SlashToken) &&
						Src.Is(Child, Core::Role::SlashToken) && Src.GetView(Prev) == "/" && Src.GetView(Child) == "/" &&
						Src.GetEnd(Prev) == Src.GetStart(Child);
						Prev = Child;
						const size_t LineEnd = IsJoined ? Src.GetCodeText().find('\n', Src.GetEnd(Child)) : std::string_view::npos;
						// 行コメントの開きのトークンの並びで，行の終わりを整え得るかの返戻
						return LineEnd != std::string_view::npos && !IsProtectedAt(static_cast<uint32_t>(LineEnd));
					}
				);
			}
		)
	) {
		Protect(Src.Issue == ParseIssue::InputSyntax ? FailureReason::InputSyntaxError : FailureReason::UnrecognizedSyntax);
		// 確定した保護範囲の外を整形する受理結果の返戻
		return Src;
	}
	// 本体の閉じを内側の開きから借りた構文は境界を確定出来ない為，其の構文を含む最小の外側の単位だけを読取不能として保護する（整形仕様 5.4）
	if(HasInputError && !Rules.CanRecoveryRestructureDoc) {
		for(const auto &[Start, End] : ParseAdapter::GetBorrowedCloserRanges(Src)) {
			Input.UnreadableOffsets.push_back(Src.OffsetInInput(Start));
			if(Start < End) Input.UnreadableSpans.push_back({Src.OffsetInInput(Start), Src.OffsetInInput(End)});
		}
		std::ranges::sort(Input.UnreadableOffsets);
		Input.UnreadableOffsets.erase(std::ranges::unique(Input.UnreadableOffsets).begin(), Input.UnreadableOffsets.end());
	}
	if(EmptyAt) {
		Src.Issue = ParseIssue::InputSyntax;
		Src.IssueOffset = EmptyAt;
	}
	// 閉じの無いブロックコメントの開きは，処理系が其の後の原文を全てコメントと読む為，開きを含む最小の外側の単位から原文の終わり迄を保護し，其の前の確定した単位を整形する（整形仕様 5.4，9.1）
	if(OpenComment) {
		Src.Issue = ParseIssue::InputSyntax;
		Src.IssueOffset = *OpenComment;
		const uint32_t Start = Src.OffsetInInput(*OpenComment);
		Input.UnreadableOffsets.push_back(Start);
		Input.UnreadableSpans.push_back({Start, Src.OffsetInInput(static_cast<uint32_t>(Src.GetCodeText().size())), false});
		Protect(FailureReason::InputSyntaxError);
		// 確定した保護範囲の外を整形する受理結果の返戻
		return Src;
	}
	// 本文・インデントを保てない破損だけ見送，パーサー未対応の正当な構文は許容
	if(
		HasInputMissing || HasJsxError || HasOpenStr || Src.HasMissingBody || HasInputError && (
			HasUntrustedErrors() || Rules.CanMisreadCustomProperties && (
				Src.Is(Src.GetRoot(), Core::Role::Error) || HasDescendantOf(
					Src.GetRoot(),
					[&Src, &Rules](const TSNode Node) -> bool {
						// URL の引数列でエラーと兄弟に分かれたコメントの誤読の照合
						if(Src.IsCssUrlArgs(Node) && ts_node_has_error(Node)) {
							// 直接子でコメントの誤読を見付けたかの返戻
							return HasChildOf(
								Node,
								[&Src](const TSNode Child) -> bool {
									// URL の本文をコメントと読んだ子かの返戻
									return Src.Is(Child, Core::Role::Comment);
								}
							);
						}
						// URL の呼出自体をエラーと読んだ範囲の照合
						if(Src.Is(Node, Core::Role::Error)) {
							// CSS 関数名の照合テキスト
							const std::string_view Url = Rules.UrlFunctionHead;
							// 関数名を値と誤読した `url` の直前３字からの探索
							const uint32_t From = Src.GetStart(Node) - std::min<uint32_t>(Src.GetStart(Node), 3);
							// `url` 誤読の探索範囲
							const std::string_view Text(Src.data() + From, Src.GetEnd(Node) - From);
							// 大小を問わず `url` 内のコメント誤読を検出した結果の返戻（コメント無なら逐語保持可能）
							return std::search(
								Text.begin(),
								Text.end(),
								Url.begin(),
								Url.end(),
								[](const unsigned char Actual, const unsigned char Expected) -> bool {
									// 英字の大小を揃えた字の一致の返戻
									return std::tolower(Actual) == Expected;
								}
							) != Text.end() && HasDescendantOf(
								Node,
								[&Src](const TSNode Inner) -> bool {
									// コメントかの返戻
									return Src.Is(Inner, Core::Role::Comment);
								}
							);
						}
						// 要素の足りない規則は誤読の形でない事の返戻
						if(!Src.Is(Node, Core::Role::SelectorRule) || ts_node_named_child_count(Node) < 3) return false;
						const std::string_view Selector = Src.GetView(ts_node_named_child(Node, 0));
						const TSNode Colon = ts_node_named_child(Node, 1);
						// `--x` だけのセレクター・`:` の `ERROR`・値の波括弧が並ぶ規則（カスタムプロパティーの誤読）かの返戻
						return Selector.starts_with(Rules.CustomPropertyHead) && Selector.find_first_of(" \t\n") == std::string_view::npos &&
						Selector.find(Rules.PropertySeparator) == std::string_view::npos && Src.Is(Colon, Core::Role::Error) &&
						Src.GetView(Colon) == Rules.PropertySeparator;
					}
				)
			) || Rules.CanDropTokensOnRecovery && HasDescendantOf(
				Src.GetRoot(),
				[&Src](const TSNode Node) -> bool {
					// Kotlin が回復時に落としたトークンを子の間隙から検出し，`else` 脱落等に因る文の誤結合を防止
					uint32_t PrevEnd = std::numeric_limits<uint32_t>::max();
					// 子の間に落としたトークンが在るかの返戻
					return HasChildOf(
						Node,
						[&](const TSNode Child) -> bool {
							// 現在の子の開始と直前の終端
							const uint32_t Start = Src.GetStart(Child), Prev = std::exchange(PrevEnd, Src.GetEnd(Child));
							// 前の子との間に落としたトークンが在るかの返戻
							return Prev < Start &&
							std::string_view(Src.data() + Prev, Start - Prev).find_first_not_of(" \t\r\n;") != std::string_view::npos;
						}
					);
				}
			) || Rules.CanAbsorbVerbatimOnError && (
				!Rules.VerbatimStart.empty() && Src.GetCodeText().find(Rules.VerbatimStart) != std::string_view::npos ||
				HasDescendantWithAncestorsOf(
					Src.GetRoot(),
					[&Src](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
						// 曖昧なヒアドキュメントの開始の検査
						// 開始とも読めるシフトの場合の直接の親にエラーが在るかの返戻
						if(Src.Is(Node, Core::Role::HeredocAmbiguousShift)) return !Ancestors.empty() && Src.Is(Ancestors.back(), Core::Role::Error);
						// 逐語本文の境界に関わらないノードの返戻
						if(!Src.Is(Node, Core::Role::HeredocBeginning) && !Src.Is(Node, Core::Role::HeredocBody)) return false;
						// 境界がエラー領域へ取り込まれたかの返戻（外側の閉じた本文は拒否しない）
						return std::ranges::any_of(
							Ancestors,
							[&Src](const TSNode Ancestor) -> bool {
								// 境界を取り込んだエラーかの返戻
								return Src.Is(Ancestor, Core::Role::Error);
							}
						);
					}
				) || HasChildOf(
					Src.GetRoot(),
					[&Src](const TSNode Child) -> bool {
						// 地の文の子かの返戻
						return Src.Is(Child, Core::Role::InlineText);
					}
				)
			)
		)
	) {
		Protect(Src.Issue == ParseIssue::InputSyntax ? FailureReason::InputSyntaxError : FailureReason::UnrecognizedSyntax);
		// 確定した保護範囲の外を整形する受理結果の返戻
		return Src;
	}
	// 最外のエラー領域の後に読めない字が続くか
	const auto HasUnreadTail = [&Src] -> bool {
		Src.RecordNodeRelations();
		for(uint32_t Idx = 0, Reach = 0; Idx < Src.GetRelationCount(); ++Idx) {
			const ParsedChild &Node = Src.GetNodeAt(Idx);
			if(Node.GetStart() < Reach || !Src.IsError(Node.Node)) continue;
			Reach = Node.End;
			// 領域の後に続く事の返戻
			if(ParseAdapter::GetErrorEnd(Src, Idx) > Reach) return true;
		}
		// 続く領域の無い事の返戻
		return false;
	};
	if(!Input.UnreadableOffsets.empty() || HasValueError) {
		// 保護を全て集め終えた所で，保護の位置が在り其の全てが処理系で読みが分かれる継続の範囲の開始なら，入力のエラーでも未識別の構文でもない区分とする（整形仕様 11.3）
		if(Src.Issue == ParseIssue::None) {
			std::unordered_set<uint32_t> SplitStarts;
			for(const UnreadableSpan &Span : Input.UnreadableSpans) if(Span.IsSplitReading) SplitStarts.insert(Span.Start);
			const bool IsSplitOnly = !Input.UnreadableOffsets.empty() && std::ranges::all_of(
				Input.UnreadableOffsets,
				[&SplitStarts](const uint32_t Offset) -> bool {
					// 読みが分かれる継続の範囲の開始かの返戻
					return SplitStarts.contains(Offset);
				}
			);
			Src.Issue = IsSplitOnly ? ParseIssue::SplitReading : ParseIssue::UnrecognizedSyntax;
		}
		Protect(Src.Issue == ParseIssue::InputSyntax ? FailureReason::InputSyntaxError : FailureReason::ParserUnreadable);
	} else if(HasInputError && (!ParseAdapter::HasCodeOutside(Src, BrokenRanges) || HasUnreadTail())) {
		// 破損の領域の外にコードが残らない入力は，確定出来る最上位の構文単位の間を保護領域とし，其れが入力全体に及ぶ場合だけ見送る（整形仕様 5.4 の表の３行目・４行目，9.1）
		// 後に読めない字が続くエラーは，其の字迄を保護の単位とする（整形仕様 5.4）
		Protect(Src.Issue == ParseIssue::InputSyntax ? FailureReason::InputSyntaxError : FailureReason::UnrecognizedSyntax);
	} else {
		// 準備が逐語として保護した構文のエラーは，解析用の本文の外の入力のエラーとする（整形仕様 5.4）
		// 閉じの無いコメントの開きから後を逐語の末尾とした入力は，其の開きを入力の構文のエラーの位置とする
		if(
			const uint32_t CodeSize = static_cast<uint32_t>(Src.GetCodeText().size());
			Input.UnclosedTail && CodeSize < Src.size() && *Input.UnclosedTail == CodeSize && Src.Issue == ParseIssue::None
		) {
			Src.Issue = ParseIssue::InputSyntax;
			Src.IssueOffset = CodeSize;
		}
		if(Input.HasPreparedError && Src.Issue == ParseIssue::None) Src.Issue = ParseIssue::UnrecognizedSyntax;
		Src.SetParseDecision(ParseDecision::Continue, FailureReason::None, HasInputError || Input.HasPreparedError);
	}
	// 整形続行を呼出側に通知の返戻
	return Src;
}

/**
 * 壊れたノード (`ERROR` / `MISSING`) の計数関数
 * 部分木のノード数 N と破損の照会費用 Q に対し O(N + Q)
 * @param Src 走査対象を含むソース
 * @param Node 走査対象のルートノード
 * @param Starts 破損の解析用の位置の，先行順の追記先（無ければ記録しない）
 * @return 壊れたノードの個数
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
 */
uint32_t SyntaxParser::CountBrokenNodes(const ParsedTree &Src, const TSNode Node, std::vector<uint32_t> *const Starts) {
	// 破損ノードの計数値
	uint32_t Count = 0;
	HasDescendantWithAncestorsOf(
		Node,
		[&Src, &Count, Starts](const TSNode Cur, const std::span<const TSNode> Ancestors) -> bool {
			// 破損ノードの計数
			if(IsBrokenNode(Src, Cur, Ancestors)) {
				if(Starts) Starts->push_back(ts_node_start_byte(Cur));
				++Count;
			}
			// 全ての破損候補を数える迄走査を続ける事の返戻
			return false;
		},
		Src.GetReading().RejectedSyntax.empty() && !Src.HasUnreadLeaves()
	);
	// 壊れたノードの個数の返戻
	return Count;
}
