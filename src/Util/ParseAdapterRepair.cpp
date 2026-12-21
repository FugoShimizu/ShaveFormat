#include "ParseAdapter.hpp"
#include "CharClass.hpp"
#include "FormatLimitExceeded.hpp"
#include "ParsedTree.hpp"
#include "SyntaxParser.hpp"
#include "TextEdit.hpp"
#include "../Core/CommentRepository.hpp"
#include "../Profile/GrammarProfile.hpp"
#include "../Profile/ReadingRules.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
	/**
	 * 正規表現の本文から静的な名前付の捕捉を集める関数
	 * 本文長 B と捕捉名数 C に対し O(B + C)
	 * @param Rules 捕捉の開閉の記法
	 * @param Reading オプションとコメントの読取規則
	 * @param Pattern 区切記号を除いた本文
	 * @param IsExtended 本文全体の拡張モードの指定
	 * @param Names 捕捉名の追記先（本文を参照）
	 * @throws std::bad_alloc 捕捉名又はグループの作業列を確保出来ない場合
	 * @throws std::length_error 作業列が要素数の上限を超える場合
	 */
	void CollectRegexCaptureNames(
		const Core::SyntaxRules &Rules,
		const ReadingRules &Reading,
		const std::string_view Pattern,
		const bool IsExtended,
		std::vector<std::string_view> &Names
	) {
		// グループ毎の拡張モードと文字クラスの状態の準備
		std::vector<bool> ExtendedModes { IsExtended };
		enum class ClassHead : uint8_t { Empty, Content, Negated }; // 文字クラスの先頭の読取状態 // 開きの直後 // 内容の後 // 否定の直後
		std::vector<ClassHead> ClassHeads;
		for(size_t Pos = 0; Pos < Pattern.size(); ++Pos) {
			if(Pattern[Pos] == '\\') {
				if(!ClassHeads.empty()) ClassHeads.back() = ClassHead::Content;
				// 制御文字・メタ文字のエスケープは，対象の文字迄消費
				size_t EndEscape = Pos + 1;
				while(EndEscape < Pattern.size()) {
					if(Pattern[EndEscape] == 'c') ++EndEscape;
					else if(
						(Pattern[EndEscape] == 'C' || Pattern[EndEscape] == 'M') && EndEscape + 1 < Pattern.size() && Pattern[EndEscape + 1] == '-'
					) EndEscape += 2;
					else break;
					if(EndEscape == Pattern.size() || Pattern[EndEscape] != '\\') break;
					++EndEscape;
				}
				Pos = EndEscape;
				continue;
			}
			// 先頭の閉記号とネストを含む，文字クラスの消費
			if(!ClassHeads.empty()) {
				const ClassHead Head = ClassHeads.back();
				const bool IsFirst = Head != ClassHead::Content;
				ClassHeads.back() = Head == ClassHead::Empty && Pattern[Pos] == '^' ? ClassHead::Negated : ClassHead::Content;
				if(Pattern[Pos] == '[') ClassHeads.push_back(ClassHead::Empty);
				else if(Pattern[Pos] == ']' && !IsFirst) ClassHeads.pop_back();
				continue;
			}
			if(Pattern[Pos] == '[') {
				ClassHeads.push_back(ClassHead::Empty);
				continue;
			}
			if(ExtendedModes.back() && Pattern[Pos] == '#') {
				Pos = Pattern.find('\n', Pos + 1);
				if(Pos == std::string_view::npos) break;
				continue;
			}
			if(Pattern.substr(Pos).starts_with(Reading.RegexCommentOpen)) {
				Pos = Pattern.find(')', Pos + Reading.RegexCommentOpen.size());
				if(Pos == std::string_view::npos) break;
				continue;
			}
			// 正規表現内のオプションは，グループの範囲と其の後への適用を区別
			if(Pattern[Pos] == ')') {
				if(ExtendedModes.size() > 1) ExtendedModes.pop_back();
				continue;
			}
			if(Pattern[Pos] != '(') continue;
			bool IsMode = ExtendedModes.back(), IsNegative = false, HasOptions = false;
			size_t EndOptions = Pos + 1;
			if(EndOptions < Pattern.size() && Pattern[EndOptions] == '?') {
				++EndOptions;
				for(; EndOptions < Pattern.size(); ++EndOptions) {
					const char Byte = Pattern[EndOptions];
					if(Byte == '-') IsNegative = true;
					else if(Reading.RegexOptions.find(Byte) != std::string_view::npos) {
						HasOptions = true;
						if(Byte == Reading.RegexExtendedOption) IsMode = !IsNegative;
					} else break;
				}
			}
			if(HasOptions && EndOptions < Pattern.size() && (Pattern[EndOptions] == ')' || Pattern[EndOptions] == ':')) {
				if(Pattern[EndOptions] == ')') ExtendedModes.back() = IsMode;
				else ExtendedModes.push_back(IsMode);
				Pos = EndOptions;
				continue;
			}
			ExtendedModes.push_back(ExtendedModes.back());
			for(const Core::SyntaxRules::RegexCapture &Capture : Rules.RegexNamedCaptures) {
				if(!Pattern.substr(Pos).starts_with(Capture.Open)) continue;
				const size_t Start = Pos + Capture.Open.size();
				if(Start == Pattern.size() || !IsWordChar(Pattern[Start])) continue;
				const size_t End = Pattern.find(Capture.Close, Start);
				if(End == std::string_view::npos) {
					Pos = Pattern.size() - 1;
					break;
				}
				Names.push_back(Pattern.substr(Start, End - Start));
				Pos = End + Capture.Close.size() - 1;
				break;
			}
		}
		// 終了
		return;
	}
} // namespace

/**
 * 修復前の名前付ノードの領域の収集関数
 * ノード数 V と未収集の親子表の準備費用 Q に対し O(V + Q)
 * @param Src 修復前の解析済ソース
 * @return 隙間では親を使い，幅０のノードを除いた原文順の領域
 * @throws std::bad_alloc 領域又は走査の道筋を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 参照するノード・位置又は作業表の添字が範囲外の場合
 */
ParseAdapter::RepairNodeRanges ParseAdapter::CollectRepairNodeRanges(const ParsedTree &Src) {
	// 同じ世代の子列と名前付の祖先の走査
	struct Frame {
		uint32_t End; // 此の本体の終了位置
		TSNode Named; // 隙間を所有する名前付の祖先
		std::span<const ParsedChild> Children; // 記録済の直接子
		size_t Next = 0; // 次に訪ねる子の位置
	};
	const TSNode Root = Src.GetRoot();
	std::vector<Frame> Frames { { Src.GetEnd(Root), Root, Src.GetChildrenOf(Root) } };
	RepairNodeRanges Ranges { { 0, Root } };
	// 走査位置と祖先の事実の記録
	const auto Record = [&Ranges](const uint32_t Pos, const TSNode Named) -> void {
		// 対象の状態の更新
		if(Ranges.back().first == Pos) Ranges.back().second = Named;
		else if(!ts_node_eq(Ranges.back().second, Named)) Ranges.emplace_back(Pos, Named);
		// 終了
		return;
	};
	while(!Frames.empty()) {
		Frame &Parent = Frames.back();
		if(Parent.Next == Parent.Children.size()) {
			const uint32_t End = Parent.End;
			Frames.pop_back();
			if(!Frames.empty()) Record(End, Frames.back().Named);
			continue;
		}
		const ParsedChild &Child = Parent.Children[Parent.Next++];
		// 幅０のノードはバイトを所有せず，子孫へも降りない
		if(Child.GetStart() == Child.End) continue;
		const TSNode Named = Child.IsNamed ? Child.Node : Parent.Named;
		Record(Child.GetStart(), Named);
		Frames.push_back({ Child.End, Named, Src.GetChildrenAt(Child.Relation) });
	}
	// 原文順の領域の返戻
	return Ranges;
}

/**
 * 修復前の位置に属する最も内側の名前付ノードの取得関数
 * ノード数 V，領域数 R に対し初回 O(V)，以後 O(log(R + 1))
 * @param Src 修復前の解析済ソース
 * @param Pos 修復前の原文のバイト位置
 * @param Ranges 初回の照会で収集する原文順の領域
 * @return 位置を含む最も内側の名前付ノード
 * @throws std::bad_alloc 初回の領域収集のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 参照するノード・位置又は作業表の添字が範囲外の場合
 */
TSNode ParseAdapter::RepairNodeAt(const ParsedTree &Src, const uint32_t Pos, std::optional<RepairNodeRanges> &Ranges) {
	// 修復前の位置に属する最も内側の名前付ノードの取得
	if(!Ranges) Ranges = CollectRepairNodeRanges(Src);
	const RepairNodeRanges::const_iterator After = std::upper_bound(
		Ranges->begin(),
		Ranges->end(),
		Pos,
		[](const uint32_t Offset, const RepairNodeRange &Range) -> bool {
			// 位置が領域より前かの返戻
			return Offset < Range.first;
		}
	);
	// 位置を含む名前付ノードの返戻
	return std::prev(After)->second;
}

/**
 * Ruby の終端の無い範囲の次の行の結合の収集関数
 * 範囲演算子の後の改行をパーサーが文末と読む為，隙間を解析用の空白へ置き換え，１つの範囲へ読ませる
 * 間の通常コメントは退避し，解析用の空白を投影で本来のトークン間へデコードする
 * 後続の隙間の長さ L，コメント数 C，領域数 R，初回の領域収集の費用 Q に対し O(L + C log(R + 1) + Q)
 * @param Src ソースコード
 * @param Node 範囲の候補
 * @param Ranges 初回の位置照会で収集する原文順の名前付ノードの領域
 * @param Folds 解析用の空白への置換の格納先
 * @param Restorations 空白の保護を解く原文の位置とテキストの格納先
 * @throws std::bad_alloc 編集又は退避するコメントの確保に失敗した場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 参照するノード・位置又は作業表の添字が範囲外の場合
 */
void ParseAdapter::CollectRubyOpenRange(
	ParsedTree &Src,
	const TSNode Node,
	std::optional<RepairNodeRanges> &Ranges,
	std::vector<TextEdit> &Folds,
	std::vector<LexemeRestoration> &Restorations
) {
	// 範囲の後で節を開く語の取得
	const std::vector<std::string_view> &ClauseWords = Src.GetReading().ClauseWords;
	// 範囲でないノードの場合の終了
	if(!Src.Is(Node, Core::Role::Range)) return;
	// 式末尾の演算子ノード
	const TSNode Operator = ts_node_child(Node, ts_node_child_count(Node) - 1);
	// 末尾が範囲の演算子でない場合の終了
	if(ts_node_is_named(Operator) || !Src.Is(Operator, Core::Role::RangeOperator)) return;
	const uint32_t After = TextEdit::SkipSpaceRight(Src, Src.GetReading(), Src.GetEnd(Operator));
	// 演算子の後が改行でない場合の終了
	if(After >= Src.size() || Src[After] != '\n') return;
	// 次の実引数開始候補
	uint32_t Next = After;
	// 間に在る独立コメントの本文（畳むと行の残りが其の本文へ入る為，パーサーへ渡さずに退避する）
	std::vector<std::string_view> Between;
	// 空白と独立コメントを越えて実引数先頭へ移動
	while(Next < Src.size()) {
		// 空白と改行の読飛
		if(Src[Next] == '\n' || Src[Next] == ' ' || Src[Next] == '\t') {
			++Next;
			continue;
		}
		// `#` 以外に達した事の脱出
		if(Src[Next] != '#') break;
		// 其の位置で始まるノード（ヒアドキュメントの本文の `#` をコメントと取り違えない）
		// コメントでない事の脱出
		if(const TSNode At = RepairNodeAt(Src, Next, Ranges); ts_node_is_null(At) || !Src.Is(At, Core::Role::Comment)) break;
		// 其の行の終わり
		const uint32_t LineEnd = static_cast<uint32_t>(std::min(Src.find('\n', Next), Src.size()));
		Between.push_back(std::string_view(Src.data() + Next, LineEnd - Next));
		Next = LineEnd;
	}
	// 次の実引数が無いか閉括弧・区切の場合の終了
	if(Next >= Src.size() || std::string_view(")]};").find(Src[Next]) != std::string_view::npos) return;
	uint32_t WordEnd = Next;
	// 実引数先頭語の終端迄走査
	while(WordEnd < Src.size() && IsIdentifierChar(Src[WordEnd])) ++WordEnd;
	// 実引数の先頭語が節の語の場合の終了
	if(std::ranges::find(ClauseWords, std::string_view(Src.data() + Next, WordEnd - Next)) != ClauseWords.end()) return;
	// コメントを畳んだ空白へ取り込まず，パーサーへ１つの範囲を伝える
	const uint32_t Start = Src.GetEnd(Operator);
	TextEdit::Push(Start, Next, " ", Folds);
	// 次が `.` の時だけデコード後も空白を残し，範囲の演算子とのトークンの結合を避ける
	if(Src[Next] != '.') Restorations.push_back({ Start, Next, "", false });
	// 独立コメントの畳んだ位置への退避（種別を変えず，置けるかと配置はコメント経路が決める，整形仕様 8.5）
	for(const std::string_view Text : Between) {
		Src.EscapedComments.push_back({ Src.GetEnd(Operator), std::string(Text), CommentKind::OwnLine });
	}
	// 終了
	return;
}

/**
 * Swift の字句解析の規則に依るコメントと文字列の範囲の収集関数
 * The Swift Programming Language の Lexical Structure に従い，本文を１度前へ走査して，コード（補間の中の式を含む）に在るコメントと文字列のリテラル（補間を含む全体）の範囲を求める
 * コメントの開きは演算子の一部に為らず，囲みのコメントはネストさせ，文字列・複数行の文字列・生文字列（開きと同じ数の `#` で閉じる）の本文と補間 `\(…)` の中の式を区別する
 * 原文の先頭の `#!` の行は，文法が其の記法を使用可能とする時，木と同じく行コメントとする（整形仕様 4.2.3）
 * 正規表現のリテラルは字句解析だけで決まらない為，コードの位置で木が正規表現と読んだ範囲は木に従い，其の中でコメントを求めず，範囲の終わりからコードとして走査を続ける（整形仕様 2.1）
 * 正規表現のリテラルは `/` 又は `#` で始まる為，木は其の字の位置を含むノードだけを辿る
 * 木の範囲と字句解析の境界の照合は `CollectCommentOperators` が行う
 * 本文長 N と，`/` 又は `#` の位置を含むノード数 V に対し O(N + V)
 * @param Src 解析済のソース
 * @return 木と本文を差し替える迄有効なコメントと文字列の範囲（コメントは原文順，文字列は閉じた順）
 * @throws std::bad_alloc 範囲又は作業列を確保出来ない場合
 * @throws std::length_error 範囲又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
const ParsedTree::LexemeRanges &ParseAdapter::CollectSwiftLexemes(const ParsedTree &Src) {
	// 未反映の編集を終えてから，同じ世代の結果を照会する
	const TSNode Root = Src.GetRoot();
	// 同じ本文と木で収集済の範囲の返戻
	if(Src.Syntax.Lexemes) return *Src.Syntax.Lexemes;
	ParsedTree::LexemeRanges Ranges;
	std::vector<std::pair<uint32_t, uint32_t>> &Comments = Ranges.Comments, &Strings = Ranges.Strings;
	const std::string_view Text = Src.GetCodeText();
	// 木が正規表現と読んだ範囲（先行順の走査の為原文順）
	std::vector<std::pair<uint32_t, uint32_t>> Regexes;
	// 正規表現のリテラルの始まりと為り得る `/` と `#` の位置（原文順）
	std::vector<uint32_t> Heads;
	for(size_t Pos = Text.find_first_of("/#"); Pos != std::string_view::npos; Pos = Text.find_first_of("/#", Pos + 1)) {
		Heads.push_back(static_cast<uint32_t>(Pos));
	}
	size_t NextHead = 0;
	const auto CollectRegex = [&Src, &Regexes, &Heads, &NextHead](const TSNode Node) -> bool {
		// ノードの始まり以後で最初のリテラルの始まりと為り得る位置（先行順の訪問は開始位置の昇順）
		const uint32_t Start = Src.GetStart(Node);
		while(NextHead < Heads.size() && Heads[NextHead] < Start) ++NextHead;
		// リテラルの始まりと為り得る位置を含まない部分木へ降りない事の返戻
		if(NextHead == Heads.size() || Heads[NextHead] >= Src.GetEnd(Node)) return false;
		if(Src.Is(Node, Core::Role::RegexLiteralNode)) Regexes.emplace_back(Start, Src.GetEnd(Node));
		// 子の走査を続ける事の返戻
		return true;
	};
	CollectRegex(Root);
	NextHead = 0;
	WalkRecordedChildren(Src, Root, CollectRegex);
	// 文字列と補間のネストの枠
	struct LexFrame {
		bool IsStr; // 文字列の本文か（偽なら補間の中の式）
		bool IsMulti; // 複数行の文字列か
		uint32_t Hashes; // 生文字列の `#` の数
		uint32_t Depth; // 補間の中の丸括弧の深さ
		uint32_t Start; // 文字列のリテラルの開始位置
	};
	std::vector<LexFrame> Frames;
	// 位置から続く `#` の数の取得
	const auto CountHashes = [Text](const size_t At) -> uint32_t {
		uint32_t Count = 0;
		while(At + Count < Text.size() && Text[At + Count] == '#') ++Count;
		// `#` の数の返戻
		return Count;
	};
	// 文字列の閉じの引用符と `#` の列かの判定
	const auto IsCloser = [Text](const size_t At, const LexFrame &Str) -> bool {
		const size_t Quotes = Str.IsMulti ? 3 : 1;
		// 本文に収まらない閉じの返戻
		if(At + Quotes + Str.Hashes > Text.size()) return false;
		// 引用符と `#` の並びでない事の返戻
		for(size_t Idx = 0; Idx < Quotes + Str.Hashes; ++Idx) if(Text[At + Idx] != (Idx < Quotes ? '"' : '#')) return false;
		// 閉じである事の返戻
		return true;
	};
	size_t NextRegex = 0, Head = 0;
	// 原文の先頭の `#!` の行の，木と同じ行コメントとしての読飛
	const std::string_view HashBang = Core::CommentRepository::GetOpenerOf(CommentNotation::HashBangLine);
	if(Src.GetRules().Notation.IsAvailable(CommentNotation::HashBangLine) && Text.starts_with(HashBang)) {
		Head = std::min(Text.find('\n', HashBang.size()), Text.size());
		Comments.emplace_back(0, static_cast<uint32_t>(Head));
	}
	for(size_t Pos = Head; Pos < Text.size();) {
		if(!Frames.empty() && Frames.back().IsStr) {
			LexFrame &Str = Frames.back();
			if(Text[Pos] == '\\' && CountHashes(Pos + 1) >= Str.Hashes) {
				// エスケープの次の字の読飛（`(` なら補間の式の開始）
				Pos += 1 + Str.Hashes;
				if(Pos < Text.size() && Text[Pos] == '(') Frames.push_back({ false, false, 0, 1, 0 });
				++Pos;
			} else if(IsCloser(Pos, Str)) {
				Pos += (Str.IsMulti ? 3 : 1) + Str.Hashes;
				Strings.emplace_back(Str.Start, static_cast<uint32_t>(Pos));
				Frames.pop_back();
			// 改行で終わる閉じない１行の文字列
			} else if(!Str.IsMulti && Text[Pos] == '\n') {
				Strings.emplace_back(Str.Start, static_cast<uint32_t>(Pos));
				Frames.pop_back();
			} else ++Pos;
			continue;
		}
		if(Text[Pos] == '/' && Pos + 1 < Text.size() && (Text[Pos + 1] == '/' || Text[Pos + 1] == '*')) {
			const size_t Start = Pos;
			if(Text[Pos + 1] == '/') Pos = std::min(Text.find('\n', Pos + 2), Text.size());
			// ネストした囲みのコメントの終端迄の読飛
			else {
				size_t Depth = 1;
				Pos += 2;
				while(Depth && Pos < Text.size()) {
					if(Pos + 1 < Text.size() && Text[Pos] == '/' && Text[Pos + 1] == '*') {
						++Depth;
						Pos += 2;
					} else if(Pos + 1 < Text.size() && Text[Pos] == '*' && Text[Pos + 1] == '/') {
						--Depth;
						Pos += 2;
					} else ++Pos;
				}
			}
			Comments.emplace_back(static_cast<uint32_t>(Start), static_cast<uint32_t>(Pos));
			continue;
		}
		while(NextRegex < Regexes.size() && Regexes[NextRegex].first < Pos) ++NextRegex;
		// 木が正規表現と読んだ範囲の読飛
		if(NextRegex < Regexes.size() && Regexes[NextRegex].first == Pos) {
			Pos = std::max<size_t>(Regexes[NextRegex].second, Pos + 1);
			continue;
		}
		const uint32_t Hashes = CountHashes(Pos);
		if(Pos + Hashes < Text.size() && Text[Pos + Hashes] == '"') {
			const bool IsMulti = !Text.compare(Pos + Hashes, 3, R"(""")");
			Frames.push_back({ true, IsMulti, Hashes, 0, static_cast<uint32_t>(Pos) });
			Pos += Hashes + (IsMulti ? 3 : 1);
			continue;
		}
		// 補間の中の丸括弧の対応と，補間の終わり
		if(!Frames.empty()) {
			if(Text[Pos] == '(') ++Frames.back().Depth;
			else if(Text[Pos] == ')' && !--Frames.back().Depth) Frames.pop_back();
		}
		Pos += Hashes ? Hashes : 1;
	}
	// 入力の終わり迄閉じない文字列
	for(const LexFrame &Frame : Frames) if(Frame.IsStr) Strings.emplace_back(Frame.Start, static_cast<uint32_t>(Text.size()));
	// 収集を完了した世代の範囲の返戻
	return Src.Syntax.Lexemes.emplace(std::move(Ranges));
}

/**
 * Swift の演算子に密着したコメントの編集の収集関数
 * コメントの範囲は木でなく Swift の字句解析の規則で求め（木はコメントの本文をコードと読み，其の中の引用符から文字列の範囲を誤る為），パーサーがコードと読んだコメントの開きの前へ空白を置く
 * ソース長 N，ノード数 V，コメント数 K に対し O(N + V + K log(V + 1))
 * @param Src 修復前の解析済ソース
 * @param OperatorChars Swift の演算子を成す字
 * @return コメントの開きを区切る空白の挿入列
 * @throws std::bad_alloc 領域・祖先の事実又は編集を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 参照するノード・位置又は作業表の添字が範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::vector<TextEdit> ParseAdapter::CollectSwiftCommentEdits(const ParsedTree &Src, const std::string_view OperatorChars) {
	const TSNode Root = Src.GetRoot();
	const std::string_view Text = Src.GetCodeText();
	const auto &[Comments, Strings] = CollectSwiftLexemes(Src);
	// 本文にコメントが無い場合の返戻
	if(Comments.empty()) return {};
	// 補間は祖先の事実を切り，其の内側だけのコメント・演算子を原文順の領域へ記録する
	struct CommentCtx {
		bool IsParsedComment; // パーサーのコメントの範囲内か
		std::optional<uint32_t> OperatorStart; // 外側の演算子の開始位置（無ければ未設定）
	};
	// Swift の密着コメントのトークン文脈を収集する走査枠
	struct Frame {
		TSNode Node; // 現在の祖先ノード
		CommentCtx Ctx; // 此のノード迄に確定した文脈
	};
	// ノードを包むトークンの文脈の取得
	const auto CtxOf = [&Src](CommentCtx Ctx, const TSNode Node) -> CommentCtx {
		// 補間自身と其の外側の事実を除いた領域の返戻
		if(Src.Is(Node, Core::Role::StrInterpolation)) return {};
		Ctx.IsParsedComment = Ctx.IsParsedComment || Src.Is(Node, Core::Role::Comment);
		// 内側から遡る元の判定が最後に選ぶ，補間より内側の最も外の演算子の保持
		if(!Ctx.OperatorStart && Src.Is(Node, Core::Role::UserDefinedOperator)) Ctx.OperatorStart = Src.GetStart(Node);
		// 祖先と対象自身の事実の返戻
		return Ctx;
	};
	const CommentCtx RootCtx = CtxOf({}, Root);
	std::vector<Frame> Frames = { { Root, RootCtx } };
	using CtxRange = std::pair<uint32_t, CommentCtx>;
	std::vector<CtxRange> CtxRanges = { { 0, RootCtx } };
	// 文脈が変わる位置だけを記録し，同じ状態の直接子と祖先の復帰で列を伸ばさない
	const auto RecordCtx = [&CtxRanges](const CommentCtx &Ctx, const uint32_t Pos) -> void {
		// 同じ位置又は文脈が変わる位置の記録
		if(const CtxRange &Prev = CtxRanges.back(); Prev.first == Pos) CtxRanges.back().second = Ctx;
		else if(
			Pos < Prev.first || Prev.second.IsParsedComment != Ctx.IsParsedComment || Prev.second.OperatorStart != Ctx.OperatorStart
		) CtxRanges.emplace_back(Pos, Ctx);
		// 終了
		return;
	};
	size_t NextComment = 0;
	WalkRecordedChildren(
		Src,
		Root,
		[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
			// 祖先から外れた文脈の復帰
			while(Frames.size() > Ancestors.size()) {
				const uint32_t End = Src.GetEnd(Frames.back().Node);
				Frames.pop_back();
				RecordCtx(Frames.back().Ctx, End);
			}
			// コメントの開きを含まない部分木は，開きの位置の文脈を変えない
			const uint32_t Start = Src.GetStart(Node), End = Src.GetEnd(Node);
			// カーソルは原文順の為，コメントの列も後退せずに１度だけ進める
			while(NextComment < Comments.size() && Comments[NextComment].first < Start) ++NextComment;
			// コメントの開きを所有しない部分木を辿らない事の返戻
			if(NextComment == Comments.size() || Comments[NextComment].first >= End) return false;
			const CommentCtx Ctx = CtxOf(Frames.back().Ctx, Node);
			Frames.push_back({ Node, Ctx });
			RecordCtx(Ctx, Start);
			// 子の領域も記録する事の返戻
			return true;
		}
	);
	while(Frames.size() > 1) {
		const uint32_t End = Src.GetEnd(Frames.back().Node);
		Frames.pop_back();
		RecordCtx(Frames.back().Ctx, End);
	}
	std::vector<TextEdit> Inserted;
	for(const auto &[Pos, CommentEnd] : Comments) {
		const std::vector<CtxRange>::const_iterator AfterCtx = std::upper_bound(
			CtxRanges.begin(),
			CtxRanges.end(),
			Pos,
			[](const uint32_t Offset, const CtxRange &Range) -> bool {
				// コメントの開きが領域より前かの返戻
				return Offset < Range.first;
			}
		);
		const CommentCtx &Ctx = std::prev(AfterCtx)->second;
		// パーサーがコメントと読んだ開きは区切らない
		if(Ctx.IsParsedComment) continue;
		const bool HasOperator = Ctx.OperatorStart.has_value();
		if(
			HasOperator && *Ctx.OperatorStart < Pos ||
			Pos && Text[Pos - 1] != '/' && OperatorChars.find(Text[Pos - 1]) != std::string_view::npos
		) Inserted.push_back({ Pos, Pos, " " });
		if(Text[Pos + 1] == '/' && HasOperator) {
			// コメントの開きの連続した斜線を演算子と読む形も同じ編集へ纏める
			uint32_t SlashEnd = Pos + 2;
			while(SlashEnd < CommentEnd && Text[SlashEnd] == '/') ++SlashEnd;
			if(SlashEnd < CommentEnd && Text[SlashEnd] == '*') Inserted.push_back({ SlashEnd, SlashEnd, " " });
		}
	}
	// １度の走査で集めた編集の返戻
	return Inserted;
}

/**
 * Ruby の曖昧な実引数の読みの統一関数
 * Ruby の空白で実引数に為る式を構文木へ反映する
 * tree-sitter-ruby は其の一部を二項式・添字・範囲・受信子と読み，整形で空白を揃えると読みが変わる為，他の編集より前に読みを Ruby へ揃える
 * 必須の括弧は実引数列全体へ移し，内側の整理を後段へ委ねる
 * ノード数 N，最大の祖先数 D，名前と隙間の総長 L，位置照会数 K に対し平均 O(N D + L + K log(N + 1))
 * 其れに，デコードデータと被演算子の囲み G の整列 O(G log(G + 1)) と編集１回分を加える
 * @param Src ソースコード
 * @throws FormatLimitExceeded 修復後の解析の期限を超えた場合
 * @throws std::length_error 修復後のテキストがパーサーの位置の範囲を超えた場合
 * @throws std::bad_alloc ローカルの宣言・編集又は本文の境界の確保に失敗した場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairRubyCommandArgs(ParsedTree &Src) {
	// 文字参照を含む空白の判定
	const auto IsBlank = [&Src](const uint32_t LocalPos) -> bool {
		// 指定位置が空白かの返戻
		return LocalPos < Src.size() && (Src[LocalPos] == ' ' || Src[LocalPos] == '\t' || Src[LocalPos] == '\n');
	};
	// 実引数の修復の文脈
	using LocalKind = RubyLocalBindings::Kind;
	struct ArgCtx {
		TSNode Top; // 実引数の終端を定める最上位のノード
		TSNode List; // 現在の実引数列
		TSNode Scope; // ローカル名を探索するスコープ
		LocalKind Kind = LocalKind::None; // 名前を導入する子の構造
		bool IsBinding = false; // 現在の子が名前の導入位置か
	};
	std::optional<RepairNodeRanges> Ranges;
	std::vector<ArgCtx> Contexts = { { Src.GetRoot(), {}, {} } };
	ArgCtx Cur {};
	// 実引数の終端の取得
	const auto ArgEnd = [&Src, &Cur] -> uint32_t {
		// 実引数列の終端の取得
		if(!ts_node_is_null(Cur.List) && Src.Is(Cur.List, Core::Role::ElementSeq)) {
			// 実引数列の最終引数終端の返戻
			return Src.GetEnd(ts_node_named_child(Cur.List, ts_node_named_child_count(Cur.List) - 1));
		}
		// 単独引数の終端の返戻
		return Src.GetEnd(Cur.Top);
	};
	// 修復する実引数の括弧の記録
	const auto Wrap = [](const uint32_t From, const uint32_t To, const uint32_t End, std::vector<TextEdit> &Into) -> void {
		// 実引数前への開括弧挿入
		TextEdit::Push(From, To, "(", Into);
		TextEdit::Push(End, End, ")", Into);
		// 終了
		return;
	};
	// 誤読された逐語本文を除き，補間コードと通常コードの実引数の境界を求める
	using LocalNames = std::unordered_map<std::string_view, uint32_t>;
	std::unordered_map<const void *, LocalNames> Locals;
	std::unordered_map<const void *, TSNode> OuterScopes;
	// ローカルの名前の導入の判定
	const auto IsLocalDefined = [&](const std::string_view Name, const uint32_t Start) -> bool {
		// 外側のスコープのローカル宣言の探索
		for(TSNode Owner = Cur.Scope; !ts_node_is_null(Owner); Owner = OuterScopes.at(Owner.id)) {
			if(const std::unordered_map<const void *, LocalNames>::const_iterator Scope = Locals.find(Owner.id); Scope != Locals.end()) {
				if(const LocalNames::const_iterator Found = Scope->second.find(Name); Found != Scope->second.end() && Found->second <= Start) {
					// 見える範囲で先に導入した名前かの返戻
					return true;
				}
			}
			// 外側を見ない範囲の探索の終了
			if(Src.Is(Owner, Core::Role::IsolatedScope)) break;
		}
		// 先に導入したローカル変数でない事の返戻
		return false;
	};
	std::vector<TextEdit> Edits;
	ExprGroups UnaryGroups;
	std::vector<LexemeRestoration> RangeRestorations;
	std::vector<std::pair<uint32_t, uint32_t>> MisreadBodies;
	// ヒアドキュメントの本文範囲の記録
	const auto RecordHeredocBody = [&](const TSNode Operator) -> void {
		// 前進する走査位置
		size_t Pos = Src.GetEnd(Operator);
		const bool DoesAllowIndent = Pos < Src.size() && (Src[Pos] == '-' || Src[Pos] == '~');
		if(DoesAllowIndent) ++Pos;
		const unsigned char Quote = Pos < Src.size() && (Src[Pos] == '\'' || Src[Pos] == '"' || Src[Pos] == '`') ? Src[Pos++] : '\0';
		const size_t NameStart = Pos;
		if(Quote) while(Pos < Src.size() && Src[Pos] != Quote && Src[Pos] != '\n') ++Pos;
		else while(Pos < Src.size() && IsIdentifierChar(Src[Pos])) ++Pos;
		const std::string_view Name = std::string_view(Src).substr(NameStart, Pos - NameStart);
		// ヒアドキュメントの開始を持たないシフト式の終了
		if(!Quote && Name.empty() || Quote && (Pos == Src.size() || Src[Pos] != Quote)) return;
		const size_t HeaderEnd = Src.find('\n', Pos);
		// 本文の無い開始の終了
		if(HeaderEnd == std::string::npos) return;
		const size_t BodyStart = std::max(HeaderEnd + 1, MisreadBodies.empty() ? size_t{ 0 } : size_t{ MisreadBodies.back().second });
		for(size_t LineStart = BodyStart; LineStart < Src.size();) {
			const size_t LineEnd = std::min(Src.find('\n', LineStart), Src.size());
			size_t Lead = LineStart;
			if(DoesAllowIndent) while(Lead < LineEnd && (Src[Lead] == ' ' || Src[Lead] == '\t')) ++Lead;
			if(std::string_view(Src).substr(Lead, LineEnd - Lead) == Name) {
				MisreadBodies.emplace_back(static_cast<uint32_t>(BodyStart), static_cast<uint32_t>(LineEnd));
				// 原文から本文の終わりを確定した後の終了
				return;
			}
			LineStart = LineEnd + 1;
		}
		// 閉じの無い本文は後段の入力受理判定へ委ねる
		// 終了
		return;
	};
	// 修復対象の部品の収集
	const auto Collect = [&](const TSNode Node) -> void {
		// 空白を挟む単項の語は，括弧で始まる式全体を被演算子として読む
		if(Src.Is(Node, Core::Role::UnaryVal)) {
			const TSNode Operator = ts_node_child(Node, 0), Operand = ts_node_named_child(Node, 0);
			if(
				Src.Is(Operator, Core::Role::LowPrecUnaryKeyword) && Src.Is(Operand, Core::Role::GroupingParen) &&
				Src.GetEnd(Operator) < Src.GetStart(Operand) && Src.GetEnd(Operand) < Src.GetEnd(Cur.Top)
			) UnaryGroups.emplace(Src.GetStart(Operand), Src.GetEnd(Cur.Top));
		}
		// 命令の実引数を持つノードでない場合の終了
		if(!Src.Is(Node, Core::Role::CommandArgHost)) return;
		// 括弧付実引数を持つ候補の場合
		if(Src.Is(Node, Core::Role::ArgListHost)) {
			const bool IsReceiverCall = Src.Is(Node, Core::Role::ReceiverCall);
			const TSNode Args = IsReceiverCall ? Src.GetFieldChild(Node, Core::ChildRole::Args) : ts_node_named_child(Node, 0);
			// 実引数を持たない場合の終了
			if(ts_node_is_null(Args) || !Src.Is(Args, Core::Role::ArgSeq) || !ts_node_named_child_count(Args)) return;
			// 実引数列の子数と範囲
			const uint32_t Count = ts_node_named_child_count(Args), Begin = Src.GetStart(Args), End = Src.GetEnd(Args);
			const TSNode First = ts_node_named_child(Args, 0);
			// 明示括弧を持つ実引数列の場合
			if(Src.GetStart(First) != Begin) {
				// `return` の単一の実引数でない物と改行付の括弧を保つ場合（此の後で最初の実引数の括弧を外し，曖昧な後続は共に包む）の終了
				if(!Src.Is(Node, Core::Role::ValTakingJump) || Count != 1 || std::memchr(Src.data() + Begin, '\n', End - Begin)) return;
				// 括弧除去後も先頭が曖昧でない場合
				if(!Src.HasAmbiguousRubyLead(First)) {
					TextEdit::Push(Begin, Begin + 1, " ", Edits);
					TextEdit::Push(End - 1, End, "", Edits);
				// 外側の呼出範囲を括弧で保護
				} else if(const TSNode Top = Cur.Top; !ts_node_eq(Top, Node)) Wrap(Begin, Begin, Src.GetEnd(Top), Edits);
				// 明示括弧を持つ実引数の修復の終了
				return;
			}
			const TSNode Block = IsReceiverCall ? Src.GetFieldChild(Node, Core::ChildRole::BlockField) : TSNode{};
			// 受手無の呼出名が先に導入したローカル変数かの判定（括弧で始まる実引数の場合だけ探索する）
			const auto IsLocalHead = [&] -> bool {
				// 受手無の呼出名の取得
				const TSNode Method = IsReceiverCall ? Src.GetFieldChild(Node, Core::ChildRole::MethodField) : TSNode{};
				// ローカル変数の呼出名かの返戻
				return !ts_node_is_null(Method) && ts_node_is_null(Src.GetFieldChild(Node, Core::ChildRole::ReceiverField)) &&
				Src.Is(Method, Core::Role::Identifier) && IsLocalDefined(Src.GetView(Method), Src.GetStart(Node));
			};
			// 親の子の１回走査に依る前兄弟の取得（根からの引直の２乗費用を回避）
			TSNode Name {}, Prev {};
			ForEachChild(
				Node,
				// 実引数直前の呼出名を探索
				[&](const TSNode Child) -> bool {
					// 実引数到達時の直前子記録と現在子への更新
					if(ts_node_eq(Child, Args)) Name = Prev;
					Prev = Child;
					// 実引数の並びへ届いたら走査を打ち切る事の返戻
					return !ts_node_eq(Child, Args);
				}
			);
			// 直前の子が無い場合に，空ノードの終端０からソースを潰さない為の終了
			if(ts_node_is_null(Name)) return;
			if(
				// 裸の実引数列を括弧で保護（値を取る語の複数の実引数は，語の括弧で囲めない）
				Src[Begin] == '(' &&
				(Src.HasAmbiguousRubyLead(First) && !(Count > 1 && Src.Is(Node, Core::Role::ValTakingJump)) || IsLocalHead()) ||
				!ts_node_is_null(Block) && Src[Src.GetStart(Block)] == '{' &&
				Src.Is(ts_node_named_child(Args, Count - 1), Core::Role::GroupingParen)
			) Wrap(Src.GetEnd(Name), Begin, End, Edits);
			// `return` 前置でのラベル誤認防止用空白の挿入
			else if(Src[Begin] == ':' && Src.GetEnd(Name) == Begin) TextEdit::Push(Begin, Begin, " ", Edits);
			// 裸の実引数の修復の終了
			return;
		}
		const TSNode Head = ts_node_named_child(Node, 0);
		const bool IsBinary = Src.Is(Node, Core::Role::Binary);
		TSNode Next {};
		// 二項式以外の後続子を探索
		if(!IsBinary && !ts_node_is_null(Head)) {
			// 先頭通過済のマーカー
			bool IsAfterHead = false;
			ForEachChild(
				Node,
				// 各子の先頭相対位置を確認
				[&](const TSNode Child) -> void {
					// 先頭通過状態と直後の子の記録
					if(IsAfterHead && ts_node_is_null(Next)) Next = Child;
					if(ts_node_eq(Child, Head)) IsAfterHead = true;
					// 終了
					return;
				}
			);
		}
		const TSNode Operator = IsBinary ? Src.GetFieldChild(Node, Core::ChildRole::OperatorField) : Next;
		// 先頭か演算子が無い場合の終了
		if(ts_node_is_null(Head) || ts_node_is_null(Operator)) return;
		// 先頭型と演算子のテキスト
		const std::string_view OperatorText = Src.GetView(Operator);
		// 演算子の直後の演算子の字と繋いだ綴りが文法の記号（`+=` 等）に為るかを，中核の融合の判定 (`CanFuseAdjacentTokens`) と同じ長さ迄で調べ，演算子の字の長い並びでも照会を定数回に抑える
		constexpr size_t FusionLimit = 8;
		const Core::SyntaxRules &Rules = Src.GetRules();
		std::string Joined(OperatorText);
		for(
			uint32_t Pos = Src.GetEnd(Operator);
			Pos < Src.size() && Joined.size() + 1 < FusionLimit && Rules.CanFuseOperatorChar(static_cast<unsigned char>(Src[Pos]));
			++Pos
		) {
			Joined.push_back(Src[Pos]);
			// 言語は繋いだ記号を１トークンと読む為，実引数の符号と読まない事の終了
			if(Rules.GetTokenDef(Joined)) return;
		}
		// 実引数開始キーワードの場合
		if(Src.Is(Head, Core::Role::ValTakingJump)) {
			// 実引数を解析済の場合と，後続の実引数を読めない場合（此の後で `return` 後の実引数を修復し，`+`・範囲・数値始りは括弧化し，他は符号を密着）の終了
			if(ts_node_named_child_count(Head) || ts_node_has_error(Node)) return;
			if(
				// 曖昧なキーワード引数を括弧で保護
				const TSNode Right = IsBinary ? Src.GetFieldChild(Node, Core::ChildRole::Right) : TSNode{};
				OperatorText == Src.GetRules().Operators.Plus || Src.Is(Node, Core::Role::Range) ||
				OperatorText == Src.GetRules().Operators.Minus && !Src.CanAttachRubySign(Right)
			) Wrap(Src.GetEnd(Head), Src.GetStart(Operator), ArgEnd(), Edits);
			// Ruby 実引数開始演算子の場合
			else if(Src.Is(Operator, Core::Role::ArgStartToken)) {
				// 呼出名と演算子の間を単一空白化
				TextEdit::Push(Src.GetEnd(Head), Src.GetStart(Operator), " ", Edits);
				// 演算子と右辺を密着
				if(!ts_node_is_null(Right)) TextEdit::Push(Src.GetEnd(Operator), Src.GetStart(Right), "", Edits);
			}
			// キーワード直後の実引数の修復の終了
			return;
		}
		// 名前の後に空白が有り演算子の直後に空白が無い形（添字の `[` は前の空白だけで実引数に為る）でない場合の終了
		// 実引数を取れない呼出先の場合（実引数を取るのはローカル変数でない名前か，実引数の無いメソッドの呼出 (`foo.bar +1`)・`yield`・`super`）の終了
		if(
			!Src.Is(Operator, Core::Role::ArgStartToken) || !IsBlank(Src.GetStart(Operator) - 1) ||
			IsBinary && IsBlank(Src.GetEnd(Operator)) || [&] -> bool {
				// 先頭の名前がローカル値でなく呼出を導くかの判定
				const bool IsMethod = Src.Is(Head, Core::Role::Identifier) ?
				!IsLocalDefined(Src.GetView(Head), Src.GetStart(Node)) :
				Src.Is(Head, Core::Role::ReceiverCall) ?
				ts_node_is_null(Src.GetFieldChild(Head, Core::ChildRole::Args)) &&
				ts_node_is_null(Src.GetFieldChild(Head, Core::ChildRole::BlockField)) :
				Src.Is(Head, Core::Role::SuperRef) || Src.Is(Head, Core::Role::YieldVal) && !ts_node_named_child_count(Head);
				return !IsMethod;
			}()
		) return;
		// シフト以外の曖昧な実引数を括弧で保護
		if(!Src.Is(Operator, Core::Role::HeredocAmbiguousShift)) Wrap(Src.GetEnd(Head), Src.GetStart(Operator), ArgEnd(), Edits);
		// ヒアドキュメントの開始だけを括弧で保護
		else {
			RecordHeredocBody(Operator);
			const uint32_t End = static_cast<uint32_t>(std::min(Src.find('\n', Src.GetEnd(Operator)), size_t{ Src.GetEnd(Cur.Top) }));
			Wrap(Src.GetEnd(Head), Src.GetStart(Operator), End, Edits);
		}
		// 終了
		return;
	};
	std::vector<std::string_view> CaptureNames;
	const auto CanDescendAfterRecording = [&](const TSNode Node, const TSNode Parent, const size_t Depth) -> bool {
		// 祖先の実引数文脈の復帰
		Contexts.resize(Depth);
		const ArgCtx Above = Contexts.back();
		const bool IsArgExtent = Src.Is(Parent, Core::Role::CommandArgExtent) && ts_node_eq(ts_node_named_child(Parent, 0), Node) &&
		!Src.Is(Src.GetFieldChild(Parent, Core::ChildRole::OperatorField), Core::Role::LowPrecBinaryKeyword);
		const std::vector<LocalKind> &Kinds = Src.GetReading().LocalBindingKinds;
		const TSSymbol Symbol = ts_node_symbol(Node);
		Cur = {
			IsArgExtent ? Above.Top : Node,
			IsArgExtent ? Above.List : Parent,
			Src.Is(Parent, Core::Role::LocalScope) ? Parent : Above.Scope,
			Symbol < Kinds.size() ? Kinds[Symbol] : LocalKind::None
		};
		// 既定値・受手・添字・既存値の参照を除く，子の導入位置の判定
		const LocalKind ParentKind = Above.Kind;
		if(ParentKind == LocalKind::Assignment) Cur.IsBinding = ts_node_eq(Node, Src.GetFieldChild(Parent, Core::ChildRole::Left));
		else if(ParentKind == LocalKind::Match) Cur.IsBinding = ts_node_eq(Node, Src.GetFieldChild(Parent, Core::ChildRole::Pattern));
		else if(ParentKind == LocalKind::Params) Cur.IsBinding = true;
		else if(Above.IsBinding) {
			if(ParentKind == LocalKind::Sequence) Cur.IsBinding = true;
			else if(ParentKind == LocalKind::Named) Cur.IsBinding = ts_node_eq(Node, Src.GetFieldChild(Parent, Core::ChildRole::Name));
			else if(ParentKind == LocalKind::Pair) {
				const TSNode Value = Src.GetFieldChild(Parent, Core::ChildRole::Val);
				Cur.IsBinding = ts_node_eq(Node, ts_node_is_null(Value) ? ts_node_named_child(Parent, 0) : Value);
			}
		}
		if(Src.Is(Parent, Core::Role::LocalScope)) OuterScopes.try_emplace(Parent.id, Above.Scope);
		Contexts.push_back(Cur);
		// 誤読された逐語本文の式と宣言を取り込まない事の返戻
		if(
			const uint32_t Start = Src.GetStart(Node);
			!MisreadBodies.empty() && MisreadBodies.back().first <= Start && Start < MisreadBodies.back().second
		) return false;
		const TSNode Scope = Cur.Scope;
		// パーサーが此の名前を読んだ時点で，現在のスコープへ導入
		if(!ts_node_is_null(Scope) && Cur.IsBinding) {
			if(Cur.Kind == LocalKind::Name) Locals[Scope.id].try_emplace(Src.GetView(Node), Src.GetEnd(Node));
			else if(
				ParentKind == LocalKind::Pair && Src.Is(Node, Core::Role::QuotedStr) &&
				ts_node_is_null(Src.GetFieldChild(Parent, Core::ChildRole::Val))
			) {
				// 引用した省略形のキーも，引用符の内側の有効なローカル名を導入
				const std::string_view Name = Src.GetView(Node);
				if(Name.size() > 1 && (Name.front() == '\'' || Name.front() == '"') && Name.front() == Name.back()) {
					Locals[Scope.id].try_emplace(Name.substr(1, Name.size() - 2), Src.GetEnd(Node));
				}
			}
		}
		// 左の静的な正規表現の照合だけが，名前付の捕捉をローカル変数へ導入
		if(
			!ts_node_is_null(Scope) && Src.Is(Node, Core::Role::Regex) && Src.Is(Parent, Core::Role::Binary) &&
			ts_node_eq(Node, Src.GetFieldChild(Parent, Core::ChildRole::Left)) &&
			Src.GetView(Src.GetFieldChild(Parent, Core::ChildRole::OperatorField)) == Src.GetReading().RegexMatchOperator
		) {
			bool IsStatic = true;
			ForEachNamedChild(
				Node,
				[&](const TSNode Child) -> void {
					// 静的な捕捉名の為の補間の有無の確認
					if(Src.Is(Child, Core::Role::Interpolation)) IsStatic = false;
					// 終了
					return;
				}
			);
			if(IsStatic) {
				// 任意の区切記号を除いた正規表現の本文の取得
				const TSNode Open = ts_node_child(Node, 0), Close = ts_node_child(Node, ts_node_child_count(Node) - 1);
				const uint32_t Start = Src.GetEnd(Open), End = Src.GetStart(Close);
				const std::string_view Pattern = Start < End ? std::string_view(Src).substr(Start, End - Start) : std::string_view();
				const bool IsExtended = Src.GetView(Close).find(Src.GetReading().RegexExtendedOption) != std::string_view::npos;
				CaptureNames.clear();
				CollectRegexCaptureNames(Src.GetRules(), Src.GetReading(), Pattern, IsExtended, CaptureNames);
				for(const std::string_view Name : CaptureNames) Locals[Scope.id].try_emplace(Name, Src.GetEnd(Node));
			}
		}
		CollectRubyOpenRange(Src, Node, Ranges, Edits, RangeRestorations);
		Collect(Node);
		// 正しく読まれた本文の補間内のコードも辿る事の返戻
		return true;
	};
	// 記録済の世代だけ子列を共有し，修復で捨てる未記録の世代へ表を追加しない
	if(Src.Syntax.HasParents) {
		// 記録済の親と未訪問の直接子
		struct Frame {
			TSNode Node; // 直接の親
			std::span<const ParsedChild> Children; // 未訪問の直接子
		};
		std::vector<Frame> Pending { { Src.GetRoot(), Src.GetChildrenAt(0) } };
		while(!Pending.empty()) {
			Frame &Parent = Pending.back();
			if(Parent.Children.empty()) {
				Pending.pop_back();
				continue;
			}
			const ParsedChild &Record = Parent.Children.front();
			Parent.Children = Parent.Children.subspan(1);
			if(!CanDescendAfterRecording(Record.Node, Parent.Node, Pending.size())) continue;
			if(const std::span<const ParsedChild> Children = Src.GetChildrenAt(Record.Relation); !Children.empty()) {
				Pending.push_back({ Record.Node, Children });
			}
		}
	} else {
		WalkChildrenCursor(
			Src.GetRoot(),
			[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
				// 現在のノードの親と祖先数を使った修復判定の返戻
				return CanDescendAfterRecording(Node, Ancestors.back(), Ancestors.size());
			}
		);
	}
	if(UnaryGroups.empty()) TextEdit::Apply(Src, Edits);
	else WrapExprs(Src, UnaryGroups, Edits);
	if(!RangeRestorations.empty()) {
		// 左の式に在る範囲も含め，受理済の編集の位置と１度だけ対応付ける
		std::ranges::sort(RangeRestorations, std::less<uint32_t>(), &LexemeRestoration::Start);
		// Ruby のデコードデータは此処で初めて記録し，編集後の位置の順に追記する
		size_t Idx = 0;
		for(const AppliedEdit &Edit : Src.EditBatches.back()) {
			while(Idx < RangeRestorations.size() && RangeRestorations[Idx].Start < Edit.Start) ++Idx;
			if(Idx == RangeRestorations.size()) break;
			if(LexemeRestoration &Restoration = RangeRestorations[Idx]; Restoration.Start == Edit.Start && Restoration.End == Edit.End) {
				Src.LexemeRestorations.push_back(
					{ Edit.NewStart, Edit.NewEnd, std::move(Restoration.Original), Restoration.HasKindRestoration }
				);
				++Idx;
			}
		}
	}
	// 終了
	return;
}

/**
 * ========== パーサーの読違に対する修復 ==========
 * 此処の関数は投影がコメントを分離する前に走る（整形仕様 4 の設計要件）
 * 其の時点でコメントは未だ原文の一部の為，コメントのテキストを読み書きして良い唯一の工程とする
 * 修復の範囲は言語処理系の読みをパーサーへ伝える事に限り，書式の好みでトークンを整えない（整形仕様 5.2）
 * JSX の要素の本文の意味付関数（整形仕様 5.2，トークン間空白仕様 3.2）
 * 本文と文字参照の並びを，式・要素の境界毎に正規化し，式の子は編集せず，本文の値と区別を保つ
 * 直接の子の数 C，本文の長さ L に対し O(C + L)
 * @param Src 解析済のソース
 * @param Node 先行順の走査で訪ねたノード（本文を描画する要素でなければ編集しない）
 * @param Edits 同じ世代の木から収集する編集の格納先
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
void ParseAdapter::CollectJsxText(const ParsedTree &Src, const TSNode Node, std::vector<TextEdit> &Edits) {
	// 配置保持対象の JSX 要素の選別
	// 行端の描画が処理系で異なる要素は配置を保持（ネストは個別判定）
	const bool IsRendered = Src.Is(Node, Core::Role::RenderedChildren), IsDisputed = IsRendered && Src.HasDisputedJsxText(Node);
	// 配置を保つ要素も，両処理系が除く改行の前の半角空白とタブは除き，出力の行末の空白の除去と読みを揃える（行分割仕様 1.3）
	if(IsDisputed) {
		ForEachNamedChild(
			Node,
			[&Src, &Edits](const TSNode Child) -> void {
				// 本文でない子の場合の終了
				if(!Src.Is(Child, Core::Role::RenderedText)) return;
				const std::string_view Text = Src.GetView(Child);
				for(size_t Newline = Text.find('\n'); Newline != std::string_view::npos; Newline = Text.find('\n', Newline + 1)) {
					if(const size_t Blank = Text.find_last_not_of(" \t", Newline - 1) + 1; Newline && Blank < Newline) {
						TextEdit::Push(Src.GetStart(Child) + Blank, Src.GetStart(Child) + Newline, "", Edits);
					}
				}
				// 終了
				return;
			}
		);
	}
	if(IsRendered && !IsDisputed) {
		// 式・要素の境界で区切る本文の並びの範囲
		uint32_t Begin = 0, End = 0, TextBegin = 0, TextEnd = 0;
		std::string Normalized;
		// UTF-8 のコードポイントの読取
		const auto ReadPoint = [](const std::string_view Val, const size_t Pos) -> std::pair<char32_t, size_t> {
			// 位置のコードポイントと其の次の位置（既定は置換文字）
			size_t Next = Pos;
			char32_t Point = 0XFFFD; // デコード出来ない UTF-8 を表す置換文字
			// デコード出来ないバイトは UTF-8 のデコード器が置換文字に換える為，空白に数えない
			if(!TextEdit::IsUtf8Decoded(Val, Next, Point)) Next = Pos + 1;
			// コードポイントとバイト幅の返戻
			return std::pair<char32_t, size_t>{ Point, Next - Pos };
		};
		// 式を挟まない本文１つの表示内容を追記（本文毎に行端の空白を落とす）
		const auto AppendText = [&] -> void {
			// 本文が無く追記を省く場合の終了
			if(TextBegin == TextEnd) return;
			// 今回の本文範囲
			const std::string_view Text(Src.data() + TextBegin, TextEnd - TextBegin);
			// 表示行毎の有効本文範囲の初期化
			size_t First = 0, Last = 0;
			bool HasText = false, HasLine = false;
			// 改行境界毎の端空白除去と本文連結
			for(size_t Pos = 0; Pos < Text.size();) {
				const std::pair<char32_t, size_t> Symbol = ReadPoint(Text, Pos);
				const char32_t Point = Symbol.first;
				const size_t Width = Symbol.second;
				if(const bool IsLineBreak = Point == '\n' || Point == '\r' || Point == 0X2028 || Point == 0X2029; IsLineBreak) {
					// 内容を持つ行の正規化本文への確定
					if(First != std::string_view::npos && HasText) {
						if(HasLine) Normalized += ' ';
						Normalized.append(Text.substr(First, Last - First));
						HasLine = true;
					}
					First = std::string_view::npos;
					HasText = false;
				} else if(!Src.GetReading().IsJsxSpace(Point)) {
					// 非空白符号を含む本文範囲の更新
					if(First == std::string_view::npos) First = Pos;
					Last = Pos + Width;
					HasText = true;
				}
				Pos += Width;
			}
			// 改行で終わらない最終行の確定
			if(First != std::string_view::npos) {
				if(HasLine) Normalized += ' ';
				Normalized.append(Text.substr(First));
			}
			// 確定済本文範囲の初期化
			TextBegin = TextEnd = 0;
			// 終了
			return;
		};
		// 本文の値を保つ文字参照のデコードと編集の確定
		const auto FlushText = [&] -> void {
			// 溜めた本文の追記
			AppendText();
			// 本文の並びが無く編集しない場合の終了
			if(Begin == End) return;
			if(!Normalized.empty()) {
				// 本文の端の文字参照を同じ値の空白へデコード
				if(const size_t Amp = Normalized.rfind('&'); Amp != std::string::npos) {
					if(
						const std::pair<size_t, unsigned char> Ref = ParsedTree::BlankRef(Normalized, Amp);
						Ref.first && Amp + Ref.first == Normalized.size()
					) Normalized.replace(Amp, Ref.first, std::string(1, Ref.second));
				}
				if(const std::pair<size_t, unsigned char> Ref = ParsedTree::BlankRef(Normalized, 0); Ref.first) {
					Normalized.replace(0, Ref.first, std::string(1, Ref.second));
				}
				// UTF-8 末尾符号の開始位置探索
				size_t Tail = Normalized.size() - 1;
				while(Tail && (static_cast<unsigned char>(Normalized[Tail]) & 0XC0) == 0X80) --Tail;
				// 先頭・末尾の空白符号の安定した表現への置換
				for(const size_t Pos : { Tail, size_t{ 0 } }) {
					const std::pair<char32_t, size_t> Symbol = ReadPoint(Normalized, Pos);
					const char32_t Point = Symbol.first;
					if(Point != ' ' && Point != '\t' && Src.GetReading().IsJsxSpace(Point)) {
						Normalized.replace(Pos, Symbol.second, "&#" + std::to_string(Point) + ";");
					}
				}
			}
			// 原文と異なる正規化範囲の編集登録
			if(Normalized != std::string_view(Src.data() + Begin, End - Begin)) TextEdit::Push(Begin, End, std::move(Normalized), Edits);
			// 次の本文並びに備えたバッファー初期化
			Normalized.clear();
			// 並び範囲の初期化
			Begin = End = 0;
			// 終了
			return;
		};
		// 隣接する本文と文字参照だけを同じ本文の並びとして扱う
		ForEachNamedChild(
			Node,
			[&](const TSNode Child) -> void {
				// 式・要素の境界に於ける本文の確定
				if(!Src.Is(Child, Core::Role::RenderedText)) {
					FlushText();
					// 本文以外の子の処理の終了
					return;
				}
				// 隣接本文の範囲の拡張
				if(Begin == End) Begin = Src.GetStart(Child);
				End = Src.GetEnd(Child);
				if(TextBegin == TextEnd) TextBegin = Begin;
				TextEnd = End;
				// 終了
				return;
			}
		);
		FlushText();
	}
	// 終了
	return;
}

/**
 * 非同期の関数を作る構文かの判定関数
 * 改行で別のフィールドへ分かれる非同期の語と，同じ名前のフィールド・通常の名前は非同期の関数を作らない
 * 直接子の数 C と語の後の間隙の長さ L に対し O(C + L)
 * @param Src 解析結果
 * @param Node 関数の有効範囲を作る構文
 * @return 非同期の語に関数の続きが同じ行で続くなら `true`
 */
bool ParseAdapter::IsAsyncFunctionScope(const ParsedTree &Src, const TSNode Node) {
	// 非同期の語の子の有無の返戻
	return HasChildOf(
		Node,
		[&Src](const TSNode Child) -> bool {
			// 同名のフィールドや通常の名前は非同期の関数を作らない事の返戻
			if(ts_node_is_named(Child) || !Src.GetProfile().IsSpelling(Src.GetView(Child), Core::Word::AsyncModifier)) return false;
			TSNode Next = ts_node_next_sibling(Child);
			while(!ts_node_is_null(Next) && ts_node_is_extra(Next)) Next = ts_node_next_sibling(Next);
			// 続きの無い語の返戻
			if(ts_node_is_null(Next)) return false;
			const std::string_view Gap = std::string_view(Src).substr(Src.GetEnd(Child), Src.GetStart(Next) - Src.GetEnd(Child));
			// 間隙の行の区切はコメントの内外で同じ様に読み，改行で分離するフィールドを非同期の関数と読まない事の返戻
			return std::ranges::none_of(
				Src.GetReading().CommentLineBreaks,
				[Gap](const std::string_view Break) -> bool {
					// 登録した行の区切の有無の返戻
					return Gap.find(Break) != std::string_view::npos;
				}
			);
		}
	);
}

/**
 * モジュールの文法で読むソースかの判定関数（整形仕様 3.1）
 * 拡張子・要素の型が定めるモジュール，最上位のインポート・公開の文を持つソースと位置を問わず `import.meta` を持つソースをモジュールとする
 * 目標が定まらないソースは，関数の外の待機の語を古典スクリプトの名前とモジュールの単項の演算子へ置き換えた同じ長さの試行解析で，古典スクリプトとして読めずモジュールとして読めるかを決める
 * 結果は同じ木の後の照会が共有する
 * ノード数 N と試行解析の費用 P に対し O(N + P)
 * @param Src 解析結果
 * @return モジュールの文法で読むなら `true`（モジュールと古典スクリプトを分けない文法は偽）
 * @throws std::bad_alloc 走査又は試行解析のメモリーを確保出来ない場合
 * @throws std::length_error 作業列又は本文の長さが上限を超える場合
 * @throws std::out_of_range 記録済の子列が表の範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
bool ParseAdapter::IsModuleReading(const ParsedTree &Src) {
	// 確定済の読みの返戻
	if(Src.IsModuleReading) return *Src.IsModuleReading;
	const ReadingRules &Reading = Src.GetReading();
	bool IsModule = Reading.SrcGoal == Lang::SrcGoal::Module;
	if(!IsModule && !Reading.ScriptAwaitStandIn.empty()) {
		const std::string_view Await = Src.GetRules().GetSpelling(Core::Word::AwaitName);
		// 関数の外の待機の語の位置，関数の外の反復の見出の待機の語（古典スクリプトでは読めない）と，非同期でない関数の中の待機の語（モジュールでは読めない）の有無
		std::vector<uint32_t> Outside;
		bool HasAwaitLoop = false, HasPlainAwait = false;
		std::vector<std::optional<bool>> Scopes = { std::nullopt };
		Src.RecordNodeRelations();
		WalkRecordedChildren(
			Src,
			Src.GetRoot(),
			[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
				// 最も内側の関数が非同期かの復帰と，子へ渡す有効範囲の追加
				Scopes.resize(Ancestors.size());
				const std::optional<bool> Scope = Scopes.back();
				Scopes.push_back(Src.Is(Node, Core::Role::FunctionScope) ? std::optional<bool>(IsAsyncFunctionScope(Src, Node)) : Scope);
				// 最上位のインポート・公開の文と，位置を問わない `import.meta` の確定
				if(Ancestors.size() == 1 && Src.Is(Node, Core::Role::ModuleStmt) || Src.Is(Node, Core::Role::ModuleMetaWord)) IsModule = true;
				if(
					!ts_node_child_count(Node) && (Src.Is(Node, Core::Role::Identifier) || Src.Is(Node, Core::Role::AwaitVal)) &&
					Src.GetView(Node) == Await
				) {
					if(Scope) HasPlainAwait |= !*Scope;
					else if(Src.Is(Ancestors.back(), Core::Role::Iteration)) HasAwaitLoop = true;
					else Outside.push_back(Src.GetStart(Node));
				}
				// コメントの本文へ降りず，モジュールと確定する迄の走査の継続の返戻
				return !IsModule && !Src.Is(Node, Core::Role::Comment);
			}
		);
		// 目標が定まらないソースの関数の外の待機の語の読みの試行
		if(!IsModule && Reading.SrcGoal == Lang::SrcGoal::Undetermined && (HasAwaitLoop || !Outside.empty()) && !HasPlainAwait) {
			// 待機の語を同じ長さの語へ置き換えた試行の破損の開始位置（昇順，解析を終えれなければ無い）
			const auto GetErrorStarts = [&](const std::string_view StandIn) -> std::optional<std::vector<uint32_t>> {
				std::string Text = Src;
				for(const uint32_t Start : Outside) Text.replace(Start, StandIn.size(), StandIn);
				const ParsedTree Trial(Src.GetProfile(), std::move(Text));
				// 解析を終えれない試行の返戻
				if(GetTrialFailure(Trial) != FailureReason::None) return std::nullopt;
				std::vector<uint32_t> Starts;
				WalkChildrenCursor(
					Trial.GetRoot(),
					[&Starts](const TSNode Node, const TSNode) -> bool {
						if(ts_node_is_error(Node) || ts_node_is_missing(Node)) Starts.push_back(ts_node_start_byte(Node));
						// 破損を含む部分木だけへ降りる事の返戻
						return ts_node_has_error(Node);
					}
				);
				std::ranges::sort(Starts);
				// 破損の開始位置の返戻
				return Starts;
			};
			// 両方の試行に共通の破損（パーサーの制限等）は待機の語の読みに依らない為，一方の読みだけに生じた破損で読めるかを決める
			if(Outside.empty()) IsModule = true;
			else if(
				const std::optional<std::vector<uint32_t>> Script = GetErrorStarts(Reading.ScriptAwaitStandIn),
				Module = GetErrorStarts(Reading.ModuleAwaitStandIn);
				Script && Module
			) IsModule = (HasAwaitLoop || !std::ranges::includes(*Module, *Script)) && std::ranges::includes(*Script, *Module);
		}
	}
	Src.IsModuleReading = IsModule;
	// 確定した読みの返戻
	return IsModule;
}

/**
 * JS / TS の文境界と文脈依存の名前の読みと JSX の本文の統一関数
 * アロー関数は括弧で包まない限り参照・添字・呼出の被演算子に為れず，`() => {}[0]` は言語処理系が拒むが，パーサーは此れをエラーを立てずに１つの式と読む為，文の区切を補って読み直させる（整形仕様 5.2）
 * 区切を補った木では継目と JSX の本文を集め直し，其の他の継目と JSX の本文の編集は同じ世代の木から集めて１度に適用する
 * ノード数 N，直接子の最大数 C，祖先数 D，位置照会数 K，JSX の本文の長さ L，テキスト処理・編集の費用 Q に対し O(N (C + D) + K log(N + 1) + L + Q)
 * @param LocalSrc ソースコード
 * @param CanSplitArrowChains アロー関数を被演算子と読んだ式の後へ文の区切を補うか
 * @return 改行が文法に違反する場合の見送理由，又は修復の完了
 * @throws FormatLimitExceeded 未反映の編集の解析が時間の上限を超えた場合
 * @throws std::length_error 未反映の編集のテキストがパーサーの位置の範囲を超えた場合
 * @throws std::bad_alloc 走査の道筋・領域又は編集を確保出来ない場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
FailureReason ParseAdapter::RepairJavaScriptJoints(ParsedTree &LocalSrc, const bool CanSplitArrowChains) {
	// 全てのノードを訪ねる走査は，編集が無ければ以後の工程も読む此の世代の親子表で行う
	LocalSrc.RecordNodeRelations();
	// 対象トークンの有無と編集状態の準備
	const std::string &Src = LocalSrc;
	const Core::SyntaxRules &Rules = LocalSrc.GetRules();
	const std::string_view Let = Rules.GetSpelling(Core::Word::ReassignableBinding);
	const std::string_view Await = Rules.GetSpelling(Core::Word::AwaitName), Export = Rules.GetSpelling(Core::Word::ExportName);
	const std::string_view Yield = Rules.GetSpelling(Core::Word::YieldName);
	const bool HasLet = Src.find(Let) != std::string::npos, HasAwait = Src.find(Await) != std::string::npos;
	const bool HasYield = Src.find(Yield) != std::string::npos, HasExport = Src.find(Export) != std::string::npos;
	const ReadingRules &Reading = LocalSrc.GetReading();
	// 入力側で１度だけ確定するモジュールの読み（後の投影も同じ結果を読む）
	const bool IsModule = IsModuleReading(LocalSrc);
	// 対象自身を含めず，最も内側の関数の非同期のマーカーの子へ受渡
	std::vector<std::optional<bool>> AwaitScopes = { std::nullopt };
	std::optional<bool> IsAwaitInFunction;
	std::vector<bool> GeneratorScopes { false };
	bool IsGenerator = false;
	std::vector<LexemeRestoration> KeywordNames;
	std::optional<RepairNodeRanges> Ranges;
	// 未確定の最上位では，束縛の位置の名前が在る場合だけスクリプトと確定する
	std::optional<bool> HasAwaitBinding;
	// 未確定の最上位の待機名の判定
	const auto IsScriptAwaitName = [&] -> bool {
		// 指定済の読取目標の返戻
		if(Reading.SrcGoal != Lang::SrcGoal::Undetermined) return Reading.SrcGoal == Lang::SrcGoal::Script;
		if(!HasAwaitBinding) {
			HasAwaitBinding = false;
			std::vector<bool> BindingScopes { false };
			WalkRecordedChildren(
				LocalSrc,
				LocalSrc.GetRoot(),
				[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
					// 束縛スコープの復帰
					BindingScopes.resize(Ancestors.size());
					const TSNode Parent = Ancestors.back();
					// 初期化子・計算したプロパティー名を除く束縛の判定
					const auto IsBindingOf = [&](const Core::BindingSyntax Shape) -> bool {
						// 直接の宣言と仮引数の束縛の返戻
						switch(Shape) {
						case Core::BindingSyntax::ClassDecl:
						case Core::BindingSyntax::Declarator:
						case Core::BindingSyntax::FunctionDecl:
						case Core::BindingSyntax::NamedExpr:
							return ts_node_eq(Node, LocalSrc.GetFieldChild(Parent, Core::ChildRole::Name));
						case Core::BindingSyntax::Params:
							return true;
						default:
							break;
						}
						// 外側が束縛でない場合の返戻
						if(!BindingScopes.back()) return false;
						// 外側の束縛から継ぐパターンの判定の返戻
						switch(Shape) {
						case Core::BindingSyntax::Pattern:
						case Core::BindingSyntax::RestPattern:
							return true;
						case Core::BindingSyntax::PairPattern:
							return ts_node_eq(Node, LocalSrc.GetFieldChild(Parent, Core::ChildRole::Val));
						case Core::BindingSyntax::DefaultPattern:
							return ts_node_eq(Node, LocalSrc.GetFieldChild(Parent, Core::ChildRole::Left));
						case Core::BindingSyntax::Param:
							return ts_node_eq(Node, LocalSrc.GetFieldChild(Parent, Core::ChildRole::Pattern)) ||
							ts_node_eq(Node, LocalSrc.GetFieldChild(Parent, Core::ChildRole::Name));
						default:
							return false;
						}
					};
					const bool IsBinding = IsBindingOf(LocalSrc.GetProfile().GetKindOf(LocalSrc.GetSymbol(Parent)).Binding);
					BindingScopes.push_back(IsBinding);
					if(IsBinding && LocalSrc.GetView(Node) == Await) HasAwaitBinding = true;
					// 後続の宣言も１回の走査へ含める事の返戻事の返戻
					return true;
				}
			);
		}
		// 束縛の証拠が無い最上位の待機式の元の読取の返戻
		return *HasAwaitBinding;
	};
	// 待機の語を持つ演算子の判定
	const auto IsAwaitOperator = [&IsAwaitInFunction, IsModule] -> bool {
		// 最も内側の関数の非同期のマーカーの有無の返戻
		if(IsAwaitInFunction) return *IsAwaitInFunction;
		// 最上位の待機式を許す読取目標かの返戻
		return IsModule;
	};
	// JS の文境界と名前の修復の編集列
	std::vector<TextEdit> Edits;
	// 繋ぐ語と次のノードの間のコメント
	std::vector<TSNode> Comments;
	// 繋いだ行の行末へ置く行末コメント（本文・繋いだ次のノードの始まりと終わり・行コメントを含むか）と，繋いで改行の消える隙間
	struct JoinTail {
		std::string Text; // 繋いだ行の末尾へ移す本文
		uint32_t From; // 繋いだ次のノードの開始位置
		uint32_t To; // 繋いだ次のノードの終わり（同じ行で続く文の終端の記号を含む）
		bool IsLineComment; // 本文が行コメントを含むか
	};
	std::vector<JoinTail> Tails;
	std::vector<std::pair<uint32_t, uint32_t>> Gaps;
	// 語と次のノードの間を詰め，間のコメントを原文での種類の位置（独立は文の前の行・文中は繋いだ行内・行末は繋いだ行の行末）へ置く
	// パーサーはクラスのメンバーをブロックコメントの中の改行でも分ける為，メンバーの間 (`IsMemberGap`) の改行を含む文中コメントは隙間に置けず除く
	const auto Join = [&](const TSNode Head, const TSNode Word, const TSNode Next, const bool IsMemberGap) -> void {
		// 独立行・文中・行末のコメントの移動テキストの収集準備
		std::string Moved, InlineText = " ", Tail;
		bool IsTailLineComment = false;
		for(const TSNode Comment : Comments) {
			const std::string_view Text = LocalSrc.GetView(Comment);
			// 後に同じ行の次のノードが続く文中コメント・行にコメントだけが在る独立コメント・語の後で行が終わる行末コメント（行コメントの後へ積む改行を含む物は，行コメントの本文へ続けれず行末に置けない為に除く）
			if(const CommentKind Kind = LocalSrc.GetKindOf(Comment); Kind == CommentKind::Inline) {
				if(!IsMemberGap || Text.find('\n') == std::string_view::npos) InlineText.append(Text).push_back(' ');
			} else if(Kind == CommentKind::OwnLine) Moved.append(Text).push_back('\n');
			else if(!IsTailLineComment || Text.find('\n') == std::string_view::npos) {
				Tail.append(" ").append(Text);
				IsTailLineComment = IsTailLineComment || Text.starts_with(Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine));
			}
		}
		// 独立行コメントを見出前へ移動（見出の前に同じ行のコードが在れば改行を補い，其の行の行末コメントにしない）
		if(!Moved.empty()) {
			// 見出の前に同じ行で続くコメントの始まり（間へ入れると其のコメントが行末・独立へ変わる）
			uint32_t At = LocalSrc.GetStart(Head);
			for(
				uint32_t Before = TextEdit::SkipSpaceLeft(Src, Reading, At);
				Before > 1 && Src[Before - 1] == '/' && Src[Before - 2] == '*';
			) {
				// 位置で終わるコメントのノード
				const TSNode Prev = RepairNodeAt(LocalSrc, Before - 1, Ranges);
				if(ts_node_is_null(Prev) || !LocalSrc.Is(Prev, Core::Role::Comment) || LocalSrc.GetEnd(Prev) != Before) break;
				At = LocalSrc.GetStart(Prev);
				Before = TextEdit::SkipSpaceLeft(Src, Reading, At);
			}
			if(TextEdit::IsAfterCode(Src, Reading, At)) Moved.insert(0, 1, '\n');
			TextEdit::Push(At, At, std::move(Moved), Edits);
		}
		// 語と次ノードの間を行内本文へ置換
		TextEdit::Push(LocalSrc.GetEnd(Word), LocalSrc.GetStart(Next), std::move(InlineText), Edits);
		Gaps.emplace_back(LocalSrc.GetEnd(Word), LocalSrc.GetStart(Next));
		// 行末コメントは全ての繋ぎを集めた後に置く（繋いだ文の終わりは，同じ行で後に続く文の終端の記号迄）
		// 次のノードの左端から始まるカンマの並び（宣言子・値の並び）は，語が頭を成す最初の要素の区切の後を終わりとし，語に付く行末コメントを分割で別の要素へ移さない（整形仕様 6.7，8.5）
		uint32_t To = LocalSrc.GetEnd(Next);
		bool IsListHead = false;
		for(
			TSNode Node = Next;
			!ts_node_is_null(Node) && LocalSrc.GetStart(Node) == LocalSrc.GetStart(Next);
			Node = ts_node_named_child(Node, 0)
		) {
			if(!LocalSrc.Is(Node, Core::Role::CommaDecl) && !LocalSrc.Is(Node, Core::Role::CommaExpr)) continue;
			for(uint32_t Idx = 0, Count = ts_node_child_count(Node); Idx < Count && !IsListHead; ++Idx) {
				const TSNode Child = ts_node_child(Node, Idx);
				if(!LocalSrc.Is(Child, Core::Role::CommaToken)) continue;
				To = LocalSrc.GetEnd(Child);
				IsListHead = true;
			}
			break;
		}
		const std::string_view Terminator = Rules.GetSpelling(Core::Word::StmtEnd);
		uint32_t After = To;
		while(After < Src.size() && (Src[After] == ' ' || Src[After] == '\t')) ++After;
		if(!IsListHead && !Terminator.empty() && !Src.compare(After, Terminator.size(), Terminator)) {
			To = After + static_cast<uint32_t>(Terminator.size());
		}
		if(!Tail.empty()) Tails.push_back({ std::move(Tail), LocalSrc.GetStart(Next), To, IsTailLineComment });
		// 終了
		return;
	};
	// 登録された改行をコメントの内外で同じ様に読む
	const auto HasGapLineBreak = [&](const uint32_t Start, const uint32_t End) -> bool {
		// 間隙の取得
		const std::string_view Gap = std::string_view(Src).substr(Start, End - Start);
		// 間隙に改行が在るかの返戻
		return std::ranges::any_of(
			Reading.CommentLineBreaks,
			[Gap](const std::string_view Break) -> bool {
				// 登録した行の区切の有無の返戻
				return Gap.find(Break) != std::string_view::npos;
			}
		);
	};
	// JS ノード候補の処理
	const auto Collect = [&](const TSNode Node, const Core::RoleSet &Roles) -> void {
		// 前候補のコメントの初期化
		Comments.clear();
		// クラス・型の本体の場合
		if(Roles.test(static_cast<size_t>(Core::Role::ClassMembers)) || Roles.test(static_cast<size_t>(Core::Role::TypeMembers))) {
			ForEachNamedChild(
				Node,
				// メンバー候補の処理
				[&](const TSNode Member) -> void {
					// 注記等の余分な子の場合の終了
					if(ts_node_is_extra(Member)) return;
					// 改行前の修飾語を同名のフィールドへ分け，後続のメンバーへ掛けない
					const uint32_t Count = ts_node_child_count(Member);
					const TSNode Name = LocalSrc.GetFieldChild(Member, Core::ChildRole::Name);
					// メンバー末尾より前の子を走査
					for(uint32_t Idx = 0; Idx + 1 < Count; ++Idx) {
						const TSNode Modifier = ts_node_child(Member, Idx);
						const std::string_view Word = LocalSrc.GetView(Modifier);
						// 名前とコメントを除き，修飾語の後だけを辿る
						if(ts_node_eq(Modifier, Name) || std::ranges::find(Reading.SeparatingModifiers, Word) == Reading.SeparatingModifiers.end()) {
							continue;
						}
						uint32_t Following = Idx + 1;
						while(Following + 1 < Count && ts_node_is_extra(ts_node_child(Member, Following))) ++Following;
						if(const uint32_t Gap = LocalSrc.GetEnd(Modifier); HasGapLineBreak(Gap, LocalSrc.GetStart(ts_node_child(Member, Following)))) {
							TextEdit::Push(Gap, Gap, std::string(Rules.GetSpelling(Core::Word::StmtEnd)), Edits);
						}
					}
					// 後続のメンバーへ掛かる修飾語だけのフィールド (`static\nx = 1`) でない場合（此の後で後続へ接続する）の終了
					if(std::ranges::find(Reading.JoiningModifiers, LocalSrc.GetView(Member)) == Reading.JoiningModifiers.end()) return;
					TSNode Next = ts_node_next_sibling(Member);
					Comments.clear();
					// 間のコメントを回収しつつ次ノードへ移動
					for(; !ts_node_is_null(Next) && ts_node_is_extra(Next); Next = ts_node_next_sibling(Next)) Comments.push_back(Next);
					// 次の名前付ノードへ修飾子を接続
					if(!ts_node_is_null(Next) && ts_node_is_named(Next)) Join(Member, Member, Next, true);
					// 終了
					return;
				}
			);
			// クラス・型の本体の子の走査の終了
			return;
		}
		// 式文でない場合の終了
		if(!Roles.test(static_cast<size_t>(Core::Role::ExprStmt))) return;
		// 対象ノード先頭のキーワード
		const TSNode Word = ts_node_child(Node, 0);
		// 識別子でない語の場合の終了
		if(!LocalSrc.Is(Word, Core::Role::Identifier)) return;
		const bool IsLet = HasLet && LocalSrc.GetView(Word) == Let, IsExport = HasExport && LocalSrc.GetView(Word) == Export;
		// `let`，`export` と，演算子と読む所の `await`（パーサーは後の改行で文を終えると読むが，JS / TS は改行を越えて後の束縛・宣言・被演算子へ掛ける）以外の場合の終了
		if(!IsLet && !IsExport) return;
		bool IsClosed = false;
		// キーワード後の兄弟走査
		for(TSNode Child = ts_node_next_sibling(Word); !ts_node_is_null(Child); Child = ts_node_next_sibling(Child)) {
			// 間のコメントを回収
			if(ts_node_is_extra(Child)) Comments.push_back(Child);
			// コードトークン通過を記録
			else IsClosed = true;
		}
		// ノード後の兄弟候補
		TSNode Next = ts_node_next_sibling(Node);
		for(; !ts_node_is_null(Next) && ts_node_is_extra(Next); Next = ts_node_next_sibling(Next)) Comments.push_back(Next);
		// 閉じた文と後続の無い文を結合しない場合の終了
		if(IsClosed || ts_node_is_null(Next)) return;
		if(IsExport) {
			// 予約語の `export` は改行を越えて後の宣言・指定子を公開する
			Join(Node, Word, Next, false);
			// `export` と後続の文の接続の終了
			return;
		}
		TSNode Lead = Next;
		// 後続ノードの最左葉へ降下
		while(ts_node_child_count(Lead)) Lead = ts_node_child(Lead, 0);
		// 識別子（TS の型注釈の付く名前はラベルと誤読する）又はオブジェクトリテラル開始の場合
		if(IsNamedNode(Lead) ? LocalSrc.Is(Lead, Core::Role::SplitBindingHead) : LocalSrc.Is(Lead, Core::Role::OpeningBraceToken)) {
			Join(Node, Word, Next, false); // キーワードと後続ノードを接続
		}
		// 終了
		return;
	};
	// 語の表と文法の役割で，改行が区切る文の境界を同じ葉の走査に記録する
	TSNode Restricted {};
	TSNode PendingAwait {}, AwaitHead {};
	std::vector<TSNode> JointHeads { {} };
	bool IsRestrictedAsync = false, IsRestrictedThrow = false, IsRestrictedYield = false;
	FailureReason BoundaryFailure;
	std::optional<uint32_t> BoundaryAt; // 文法で禁じた改行の最初の語の位置
	// アロー関数を被演算子と読んだ式の後の区切の編集列
	std::vector<TextEdit> ArrowEdits;
	WalkRecordedChildren(
		LocalSrc,
		LocalSrc.GetRoot(),
		[&](const ParsedChild &Record, const std::span<const TSNode> Ancestors) -> bool {
			const TSNode Node = Record.Node;
			// 親子表が記号を記録した訪問の役割（ノード毎に記号を引き直さない）
			const Core::RoleSet &Roles = LocalSrc.GetProfile().GetKindOf(Record.Symbol).Roles;
			// 訪ねたノードの役割を判定する関数
			const auto Has = [&Roles](const Core::Role Wanted) -> bool {
				// 記録済の記号の役割の返戻
				return Roles.test(static_cast<size_t>(Wanted));
			};
			// 被演算子のアロー関数と次のトークンの間に改行を挟む式の，アロー関数の後で文を終わらせる区切（改行を挟まない物は自動セミコロン挿入が効かず，原文自体が言語処理系の拒む構文エラー）
			if(CanSplitArrowChains && Has(Core::Role::OperandHeadedAccess)) {
				if(
					const TSNode Object = ts_node_child(Node, 0), Next = ts_node_child(Node, 1);
					!ts_node_is_null(Object) && LocalSrc.Is(Object, Core::Role::ArrowFunctionNode) && !ts_node_is_null(Next)
				) {
					if(
						const uint32_t From = LocalSrc.GetEnd(Object);
						std::string_view(Src).substr(From, LocalSrc.GetStart(Next) - From).find('\n') != std::string_view::npos
					) TextEdit::Push(From, From, std::string(Rules.GetSpelling(Core::Word::StmtEnd)), ArrowEdits);
				}
			}
			// JSX の本文の正規化
			if(Reading.HasJsxText) CollectJsxText(LocalSrc, Node, Edits);
			// コメント移動時に値式の途中で文を分断しない為の，文・宣言の先頭の共有
			JointHeads.resize(Ancestors.size());
			TSNode JointHead = JointHeads.back();
			if(
				Has(Core::Role::ExprStmt) || Has(Core::Role::ReturnStmt) || Has(Core::Role::ThrowStmt) || Has(Core::Role::VarDecl) ||
				Has(Core::Role::Decl)
			) JointHead = Node;
			JointHeads.push_back(JointHead);
			// 待機式とジェネレーターのスコープの復帰
			if(HasAwait || HasYield) {
				AwaitScopes.resize(Ancestors.size());
				IsAwaitInFunction = AwaitScopes.back();
				AwaitScopes.push_back(Has(Core::Role::FunctionScope) ? IsAsyncFunctionScope(LocalSrc, Node) : IsAwaitInFunction);
				GeneratorScopes.resize(Ancestors.size());
				IsGenerator = GeneratorScopes.back();
				GeneratorScopes.push_back(
					Has(Core::Role::FunctionScope) ?
					HasChildOf(
						Node,
						[&LocalSrc](const TSNode Child) -> bool {
							// 実体を持つ無名のジェネレーターの記号かの返戻
							return !ts_node_is_named(Child) && LocalSrc.GetStart(Child) < LocalSrc.GetEnd(Child) &&
							LocalSrc.Is(Child, Core::Role::AsteriskToken);
						}
					) :
					IsGenerator
				);
			}
			// 語の役割は最内の関数で決まり，外側の非同期・ジェネレーターの状態を引き継がない
			if(!ts_node_child_count(Node) && (Has(Core::Role::Identifier) || Has(Core::Role::AwaitVal) || Has(Core::Role::YieldVal))) if(
				const std::string_view Text = LocalSrc.GetView(Node);
				(
					Text == Await && !IsAwaitOperator() && (IsAwaitInFunction.has_value() || IsScriptAwaitName()) || Text == Yield && !IsGenerator
				) && !IsModule
			) {
				// 位置で対応付ける識別子のエスケープは，他の名前を置換せず元の綴りへ戻す
				const uint32_t Start = LocalSrc.GetStart(Node), End = LocalSrc.GetEnd(Node);
				TextEdit::Push(
					Start,
					End,
					std::string(Rules.GetSpelling(Text == Await ? Core::Word::AwaitNameEscape : Core::Word::YieldNameEscape)),
					Edits
				);
				KeywordNames.push_back({ Start, End, std::string(Text) });
			}
			// コメントの本文をトークンとして読まない事の返戻
			if(Has(Core::Role::Comment)) {
				if(!ts_node_is_null(PendingAwait)) Comments.push_back(Node);
				// コメント内部へ降りない事の返戻
				return false;
			}
			if(!ts_node_child_count(Node) && LocalSrc.GetLen(Node)) {
				const uint32_t Start = LocalSrc.GetStart(Node);
				TSNode ConnectedHead {};
				// 演算子の待機語と次の被演算子の間の改行は，値式の所有構文に依らず接続する
				if(!ts_node_is_null(PendingAwait)) {
					if(
						HasGapLineBreak(LocalSrc.GetEnd(PendingAwait), Start) && !Has(Core::Role::StmtTerminatorToken) && !Has(Core::Role::CloserToken)
					) {
						Join(AwaitHead, PendingAwait, Node, false);
						ConnectedHead = AwaitHead;
					}
					PendingAwait = {};
				}
				if(!ts_node_is_null(Restricted)) {
					const uint32_t End = LocalSrc.GetEnd(Restricted);
					if(HasGapLineBreak(End, Start)) {
						if(IsRestrictedAsync || IsRestrictedThrow || IsRestrictedYield && Has(Core::Role::AsteriskToken)) {
							BoundaryFailure = FailureReason::ParserUnreadable;
							if(!BoundaryAt) BoundaryAt = LocalSrc.GetStart(Restricted);
						} else if(!Has(Core::Role::StmtTerminatorToken)) {
							TextEdit::Push(End, End, std::string(Rules.GetSpelling(Core::Word::StmtEnd)), Edits);
						}
					}
				}
				Restricted = {};
				// 走査の祖先の列が持つ直接親（親の表を引き直さない）
				const TSNode Parent = Ancestors.back();
				const std::string_view Text = LocalSrc.GetView(Node);
				const bool IsName = !KeywordNames.empty() && KeywordNames.back().Start == Start;
				if(HasAwait && Text == Await && Has(Core::Role::Identifier) && IsAwaitOperator() && !IsName) {
					PendingAwait = Node;
					AwaitHead = !ts_node_is_null(ConnectedHead) ? ConnectedHead : ts_node_is_null(JointHead) ? Node : JointHead;
					Comments.clear();
				}
				if(
					!ts_node_is_named(Node) && !IsName && (
						Has(Core::Role::RestrictedLineWord) && (
							!LocalSrc.GetProfile().IsSpelling(Text, Core::Word::AsyncModifier) || LocalSrc.Is(Parent, Core::Role::ArrowFunctionNode) ||
							LocalSrc.Is(Parent, Core::Role::MethodDef) && !LocalSrc.Is(Ancestors[Ancestors.size() - 2], Core::Role::ClassMembers)
						) || LocalSrc.Is(Parent, Core::Role::AccessOrderedClass) &&
						std::ranges::find(Reading.SeparatingModifiers, Text) != Reading.SeparatingModifiers.end()
					)
				) {
					Restricted = Node;
					IsRestrictedAsync = LocalSrc.GetProfile().IsSpelling(Text, Core::Word::AsyncModifier);
					IsRestrictedThrow = LocalSrc.Is(Parent, Core::Role::ThrowStmt) || LocalSrc.Is(Parent, Core::Role::ThrowVal);
					IsRestrictedYield = LocalSrc.GetProfile().IsSpelling(Text, Core::Word::YieldName);
				}
			}
			if(ts_node_is_null(PendingAwait)) Collect(Node, Roles);
			// 全ての子へ関数の事実を渡す事の返戻
			return true;
		}
	);
	if(!ArrowEdits.empty()) {
		TextEdit::Apply(LocalSrc, ArrowEdits);
		// 区切を補った木から継目と JSX の本文を集め直した結果の返戻
		return RepairJavaScriptJoints(LocalSrc, false);
	}
	if(BoundaryFailure.Val != FailureReason::None) {
		if(!LocalSrc.IssueOffset) LocalSrc.IssueOffset = BoundaryAt;
		// 文法で禁じた改行を含む原文の見送理由の返戻
		return BoundaryFailure;
	}
	// 繋いだ次のノードの行の最後のコードの後（行末の後続のコメントの前）への行末コメントの配置（隙間は二分探索の為に始まりの順へ並べる）
	// 繋いだ文の後に同じ行で別の文が続く時は，コメントの所属を其の文へ移さない様に繋いだ文の終わりへ置き，改行で行を終えて行末のコメントの儘にする（整形仕様 8.5）
	std::sort(Gaps.begin(), Gaps.end());
	std::vector<TSNode> Following;
	for(JoinTail &Pending : Tails) {
		const uint32_t At = LocalSrc.FindLineEndAfter(Pending.From, Gaps, Following);
		if(Pending.To < At) {
			TextEdit::Push(Pending.To, Pending.To, std::move(Pending.Text.append(1, '\n')), Edits);
			continue;
		}
		// 行コメントを積むと其の行に続く改行を含むコメントが行コメントの本文に為る為，其の時は移す方の行末コメントを除く（其の行に元から在るコメントは動かさない）
		if(
			!Pending.IsLineComment || std::none_of(
				Following.begin(),
				Following.end(),
				[&LocalSrc](const TSNode Comment) -> bool {
					// 改行を含むコメントかの返戻
					return LocalSrc.GetView(Comment).find('\n') != std::string_view::npos;
				}
			)
		) TextEdit::Push(At, At, std::move(Pending.Text), Edits);
	}
	// 収集した文境界と名前の編集の適用
	TextEdit::Apply(LocalSrc, Edits, true);
	if(!KeywordNames.empty()) {
		// 編集後の位置を１回のマージで対応付け，既存のデコードデータへ併合する
		size_t Next = 0;
		std::vector<LexemeRestoration> Restored;
		for(const AppliedEdit &Edit : LocalSrc.EditBatches.back()) {
			while(Next < KeywordNames.size() && KeywordNames[Next].Start < Edit.Start) ++Next;
			if(Next == KeywordNames.size()) break;
			if(Edit.Start == KeywordNames[Next].Start && Edit.End == KeywordNames[Next].End) {
				Restored.push_back({ Edit.NewStart, Edit.NewEnd, std::move(KeywordNames[Next++].Original), true, true });
			}
		}
		const size_t Existing = LocalSrc.LexemeRestorations.size();
		LocalSrc.LexemeRestorations.insert(
			LocalSrc.LexemeRestorations.end(),
			std::make_move_iterator(Restored.begin()),
			std::make_move_iterator(Restored.end())
		);
		std::inplace_merge(
			LocalSrc.LexemeRestorations.begin(),
			LocalSrc.LexemeRestorations.begin() + Existing,
			LocalSrc.LexemeRestorations.end(),
			[](const LexemeRestoration &Left, const LexemeRestoration &Right) -> bool {
				return Left.Start < Right.Start;
			}
		);
	}
	// 継目の修復を完了した事の返戻
	return {};
}

/**
 * 改行を含むブロックコメントの行の区切の修復関数（整形仕様 5.2）
 * JS，TS，Swift の処理系は改行を含むブロックコメントを行の区切と読むが，パーサーは読まない為，同じ行のコードが続くコメントの後へ改行を補う
 * JS / TS は文の並びの直下と，改行で読みの変わるトークンの間（`return` の後，後置の `++` の前等）だけに補い，他の位置の読みを変えない
 * 補った改行は解析用の文の区切として控え，コメントの種類と原文の間隙から除く
 * 未収集の木では，開始記号の位置を含むノードだけを辿る
 * 未収集なら本文長 B と開始記号の位置を含むノード数 N，収集済ならコメント数 C，修復数 E と編集・解析の費用 Q に対し O(B + N + E log(E + 1) + Q) 又は O(C + E log(E + 1) + Q)
 * @param Src 解析済のソース
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
void ParseAdapter::RepairCommentLineBreaks(ParsedTree &Src) {
	// ブロックコメントの開始記号が無い場合の終了
	if(Src.find(Core::CommentRepository::GetOpenerOf(CommentNotation::Block)) == std::string::npos) return;
	// 未反映編集を先に解析し，此の世代のコメント列だけを共有する
	const TSNode Root = Src.GetRoot();
	// 一括適用する編集列
	std::vector<TextEdit> Edits;
	// コメントの内部を辿らず編集を集める走査の判定
	const auto CanDescend = [&Src, &Edits](const TSNode Node, const TSNode Parent) -> bool {
		// コメントでないノードの子を辿る事の返戻
		if(!Src.Is(Node, Core::Role::Comment)) return true;
		const std::string_view Text = Src.GetView(Node);
		if(
			const bool HasLineBreak = Text.starts_with(Core::CommentRepository::GetOpenerOf(CommentNotation::Block)) && std::ranges::any_of(
				Src.GetReading().CommentLineBreaks,
				[&Text](const std::string_view Break) -> bool {
					// 行の区切のテキストを含むかの返戻
					return Text.find(Break) != std::string_view::npos;
				}
			); !HasLineBreak
		// 行区切を含むブロックコメントでない事の返戻
		) return false;
		const ReadingRules &Reading = Src.GetReading();
		const uint32_t After = TextEdit::SkipSpaceRight(Src, Reading, Src.GetEnd(Node));
		// 同じ行にコードが続き，改行で読みが変わる改行を含むブロックコメントの後への改行の追加
		if(
			const bool IsBreaking = !Reading.HasRestrictedLineWords || Src.Is(Parent, Core::Role::StmtOrMemberSeq) ||
			Src.CanChangeReadingAt(TextEdit::SkipSpaceLeft(Src, Reading, Src.GetStart(Node)), After);
			IsBreaking && After < Src.size() && Src[After] != '\n'
		) TextEdit::Push(Src.GetEnd(Node), Src.GetEnd(Node), "\n", Edits);
		// コメントの中へ降りない事の返戻
		return false;
	};
	// 既に集めたコメントでは，木全体を再走査しない
	if(Src.Syntax.HasCommentNodes) {
		for(const TSNode Node : Src.Syntax.Comments->Nodes) if(!ts_node_eq(Node, Root)) CanDescend(Node, Src.GetParentOf(Node));
	} else {
		// 開始記号の位置（原文順）
		const std::string_view Opener = Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
		std::vector<uint32_t> Openers;
		for(size_t At = Src.find(Opener); At != std::string::npos; At = Src.find(Opener, At + 1)) {
			Openers.push_back(static_cast<uint32_t>(At));
		}
		size_t NextOpener = 0;
		WalkChildrenCursor(
			Root,
			[&](const TSNode Node, const TSNode Parent) -> bool {
				// ノードの始まり以後で最初の開始記号の位置（先行順の訪問は開始位置の昇順）
				const uint32_t Start = Src.GetStart(Node);
				while(NextOpener < Openers.size() && Openers[NextOpener] < Start) ++NextOpener;
				// 開始記号の位置を含まない部分木へ降りない事の返戻
				if(NextOpener == Openers.size() || Openers[NextOpener] >= Src.GetEnd(Node)) return false;
				// コメントの判定と，コメントでないノードの子を辿るかの返戻
				return CanDescend(Node, Parent);
			}
		);
	}
	// 補った改行の一括適用
	if(!Edits.empty()) TextEdit::Apply(Src, Edits, true);
	// 終了
	return;
}

/**
 * C# のキャストと誤読した二項式・要素アクセスの読みの統一関数
 * ノード数 N と修復適用の総費用 Q に対し O(N + Q)
 * @param LocalSrc ソースコード
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 参照するノード・位置又は作業表の添字が範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairCSharpMisreadCasts(ParsedTree &LocalSrc) {
	// 同じ世代の親子表と記号を再使用し，パーサーのカーソルと記号を取得し直さない
	LocalSrc.RecordNodeRelations();
	const GrammarProfile &Profile = LocalSrc.GetProfile();
	const size_t Count = LocalSrc.Syntax.Relations->Parents.Records.size();
	std::vector<uint8_t> ExprNames;
	// キャストと誤読した値を指定する解析用の囲み
	std::vector<TextEdit> Edits;
	std::vector<std::pair<uint32_t, uint32_t>> Groups;
	for(size_t Relation = 0; Relation < Count; ++Relation) {
		const ParsedChild &Record = LocalSrc.GetNodeAt(Relation);
		// 記録済のノード毎のキャストの判定
		if(!Profile.GetKindOf(Record.Symbol).Roles.test(static_cast<size_t>(Core::Role::CastExpr))) continue;
		const TSNode Node = Record.Node;
		const TSNode Type = LocalSrc.GetFieldChild(Node, Core::ChildRole::Type);
		const TSNode Val = LocalSrc.GetFieldChild(Node, Core::ChildRole::Val);
		// 型又は値を欠く候補の場合の読飛
		if(ts_node_is_null(Type) || ts_node_is_null(Val)) continue;
		// 閉括弧の直後のトークンが演算子・区切の記号でなく，型変換を許す物（`~`・`!`・`(`・識別子・リテラル・キーワード）の場合の読飛
		TSNode First = Val;
		while(ts_node_child_count(First)) First = ts_node_child(First, 0);
		if(
			const std::string_view Follower = LocalSrc.GetView(First);
			ts_node_is_named(First) || Follower.empty() || Follower == "~" || Follower == "!" ||
			!IsOperatorChar(Follower.front()) && Follower.front() != '[' && Follower.front() != '.'
		) continue;
		if(ExprNames.empty()) {
			ExprNames.resize(Count);
			// 型と式の両方の文法に適う単独名・型引数付の名前と，ドットだけで限定した名前を１，メンバーアクセスの左辺にだけ置ける `::` の限定を２とする記録
			for(size_t NameRelation = Count; NameRelation;) {
				--NameRelation;
				const ParsedChild &Record = LocalSrc.GetNodeAt(NameRelation);
				if(LocalSrc.Is(Record.Node, Core::Role::Identifier) || LocalSrc.Is(Record.Node, Core::Role::GenericName)) {
					ExprNames[NameRelation] = 1;
					continue;
				}
				bool IsExpr = LocalSrc.Is(Record.Node, Core::Role::QualifiedNameNode), HasScope = false, IsName = true;
				for(const ParsedChild &Child : LocalSrc.GetChildrenAt(NameRelation)) {
					if(LocalSrc.Is(Child.Node, Core::Role::Comment)) continue;
					HasScope |= LocalSrc.Is(Child.Node, Core::Role::DoubleColonToken);
					IsExpr &= ExprNames[Child.Relation] || LocalSrc.Is(Child.Node, Core::Role::DotToken);
					IsName &= ExprNames[Child.Relation] == 1 || LocalSrc.Is(Child.Node, Core::Role::DoubleColonToken);
				}
				ExprNames[NameRelation] = IsExpr ? 1 : HasScope && IsName ? 2 : 0;
			}
		}
		// 配列の型に読まれた添字は，直接の階数指定子だけを照合し，式の子孫を辿り直さない
		TSNode Name = Type;
		bool HasIndex = false;
		while(LocalSrc.Is(Name, Core::Role::ArrayTypeSyntax)) {
			ForEachNamedChild(
				Name,
				[&](const TSNode Child) -> void {
					// 配列の階数の判定
					if(LocalSrc.Is(Child, Core::Role::ArrayRank) && ts_node_named_child_count(Child)) HasIndex = true;
					// 終了
					return;
				}
			);
			Name = LocalSrc.GetFieldChild(Name, Core::ChildRole::Type);
		}
		// 名前の無い２つ以上の要素の各型が式の名前の組の型 (`(a, b)`) は，組の式の文法にも適う
		const auto IsExprTuple = [&LocalSrc, &ExprNames](const ParsedChild &Part) -> bool {
			const std::span<const ParsedChild> Elements = LocalSrc.GetChildrenAt(Part.Relation);
			// 括弧で始まらない型の返戻
			if(Elements.empty() || !LocalSrc.Is(Elements.front().Node, Core::Role::OpeningParenToken)) return false;
			size_t Count = 0;
			for(const ParsedChild &Element : Elements) {
				if(!Element.IsNamed || LocalSrc.Is(Element.Node, Core::Role::Comment)) continue;
				size_t Names = 0;
				bool IsExpr = true;
				for(const ParsedChild &Inner : LocalSrc.GetChildrenAt(Element.Relation)) {
					if(!Inner.IsNamed || LocalSrc.Is(Inner.Node, Core::Role::Comment)) continue;
					IsExpr = IsExpr && ExprNames[Inner.Relation] == 1;
					++Names;
				}
				// 名前付又は式の名前でない要素の返戻
				if(Names != 1 || !IsExpr) return false;
				++Count;
			}
			// 組の式の要素の数の判定の返戻
			return Count > 1;
		};
		// 式の文法に適わない型（`::` の限定だけの名前，階数だけを持つ配列，名前付の要素を持つ組等）は，C# 言語仕様の型変換の曖昧さの解消規則で型変換の為に保持
		if(
			const ParsedChild *const Part = LocalSrc.FindRecordedNode(Name);
			!Part || ExprNames[Part->Relation] != 1 && !IsExprTuple(*Part) || !ts_node_eq(Name, Type) && !HasIndex
		) continue;
		TSNode Close = ts_node_next_sibling(Type);
		// 名前付子を越えて閉括弧へ移動
		while(!ts_node_is_null(Close) && ts_node_is_named(Close)) Close = ts_node_next_sibling(Close);
		// 閉括弧が無い場合の読飛
		if(ts_node_is_null(Close) || !LocalSrc.Is(Close, Core::Role::ClosingParenToken)) continue;
		// キャスト式の開括弧
		const TSNode Open = ts_node_child(Node, 0);
		// 原文の括弧を消さずに値の読みを伝え，追加した外側の囲みだけを投影時に外す
		const uint32_t Start = LocalSrc.GetStart(Open), End = LocalSrc.GetEnd(Close);
		TextEdit::Push(Start, Start, "(", Edits);
		TextEdit::Push(End, End, ")", Edits);
		Groups.emplace_back(Start, End);
	}
	TextEdit::Apply(LocalSrc, Edits, false, &Groups);
	// 終了
	return;
}

/**
 * 型の名前の括弧に続く演算子を，型変換の前置の記号と読む修復関数
 * 括弧の中の名前の最寄の束縛が同じ翻訳単位の型と確定する時だけ，前置専用の解析用トークンへ置き換え，投影で元の綴りへ戻す
 * 束縛の無い名前と値の名前の括弧は二項式又は後置更新の儘とする
 * ノード数 N，既存の復元記録数 R，束縛の収集・照会と修復適用の総費用 Q に対し O(N + R + Q)
 * @param Src ソースコード
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 参照するノード・位置又は作業表の添字が範囲外の場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairTypeNameCasts(ParsedTree &Src) {
	const GrammarProfile &Profile = Src.GetProfile();
	// 型変換と同じテキストに為り得る式を持たない文法の終了
	if(!Profile.FindSymbolWithRole(Core::Role::CastLookalikeOperator)) return;
	Src.RecordNodeRelations();
	const size_t Count = Src.Syntax.Relations->Parents.Records.size();
	std::vector<uint32_t> Parens(Count, UINT32_MAX), Followers(Count, UINT32_MAX);
	uint32_t NextToken = UINT32_MAX;
	// 各式の右端の括弧と，各トークンの後続を子から親へ１度だけ記録
	for(size_t Relation = Count; Relation;) {
		--Relation;
		const ParsedChild &Record = Src.GetNodeAt(Relation);
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Relation);
		// 親子表が記録した記号の役割（ノード毎に記号を引き直さない）
		const Core::RoleSet &Roles = Profile.GetKindOf(Record.Symbol).Roles;
		if(Roles.test(static_cast<size_t>(Core::Role::Comment))) continue;
		if(Children.empty()) {
			Followers[Relation] = NextToken;
			if(!Record.IsMissing && Record.GetStart() < Record.End) NextToken = static_cast<uint32_t>(Relation);
		} else if(Roles.test(static_cast<size_t>(Core::Role::ValParens))) Parens[Relation] = static_cast<uint32_t>(Relation);
		else if(
			Roles.test(static_cast<size_t>(Core::Role::CastLookalikeOperator)) ||
			Roles.test(static_cast<size_t>(Core::Role::UnaryOperation)) || Roles.test(static_cast<size_t>(Core::Role::AddressOperation)) ||
			Roles.test(static_cast<size_t>(Core::Role::CastExpr))
		) for(const ParsedChild &Child : Children | std::views::reverse) {
			if(Profile.GetKindOf(Child.Symbol).Roles.test(static_cast<size_t>(Core::Role::Comment))) continue;
			if(Child.IsNamed) Parens[Relation] = Parens[Child.Relation];
			break;
		}
	}
	std::vector<bool> Repairs(Count);
	for(size_t Relation = 0; Relation < Count; ++Relation) {
		const ParsedChild &Record = Src.GetNodeAt(Relation);
		const TSNode Node = Record.Node;
		const Core::RoleSet &Roles = Profile.GetKindOf(Record.Symbol).Roles;
		const bool IsBinary = Roles.test(static_cast<size_t>(Core::Role::CastLookalikeOperator));
		const bool IsUpdate = Roles.test(static_cast<size_t>(Core::Role::UpdateExpr));
		if(!IsBinary && !IsUpdate || Record.HasError) continue;
		const TSNode Operator = Src.GetFieldChild(Node, Core::ChildRole::OperatorField);
		if(ts_node_is_null(Operator)) continue;
		const std::string_view Spelling = Src.GetView(Operator);
		if(IsBinary ? Spelling != "&" && Spelling != "*" && Spelling != "+" && Spelling != "-" : Spelling != "++" && Spelling != "--") {
			continue;
		}
		const TSNode Operand = Src.GetFieldChild(Node, IsBinary ? Core::ChildRole::Left : Core::ChildRole::ArgField);
		if(ts_node_is_null(Operand) || Src.GetStart(Operand) >= Src.GetStart(Operator)) continue;
		uint32_t Paren = UINT32_MAX, OperatorRelation = UINT32_MAX;
		for(const ParsedChild &Child : Src.GetChildrenAt(Relation)) {
			if(ts_node_eq(Child.Node, Operand)) Paren = Parens[Child.Relation];
			if(ts_node_eq(Child.Node, Operator)) OperatorRelation = Child.Relation;
		}
		if(Paren == UINT32_MAX || OperatorRelation == UINT32_MAX) continue;
		// 後置更新だけの式は変えず，前置の被演算子が続く誤読だけを修復
		if(IsUpdate) {
			const uint32_t Follower = Followers[OperatorRelation];
			if(Follower == UINT32_MAX) continue;
			const std::string_view Following = Src.GetView(Src.GetNodeAt(Follower).Node);
			if(Following.empty() || std::string_view("!&(*+-~").find(Following.front()) == std::string_view::npos) continue;
		}
		TSNode Name {};
		uint32_t NamedCount = 0;
		for(const ParsedChild &Child : Src.GetChildrenAt(Paren)) {
			if(!Child.IsNamed || Src.Is(Child.Node, Core::Role::Comment)) continue;
			Name = Child.Node;
			++NamedCount;
		}
		if(NamedCount != 1 || !Src.Is(Name, Core::Role::Identifier) && !Src.Is(Name, Core::Role::QualifiedIdentifier)) continue;
		// 最初の候補で同じ世代の束縛を１度だけ収集
		Src.CollectDeclaredNames();
		if(Src.IsDeclaredTypeName(Src.GetView(Name), Src.GetStart(Name))) Repairs[OperatorRelation] = true;
	}
	std::vector<LexemeRestoration> Originals;
	std::vector<TextEdit> Edits;
	size_t RestorationIdx = 0;
	// トークンを原文順に編集し，既存の可逆な準備との重複を１度の走査で除外
	for(size_t Relation = 0; Relation < Count; ++Relation) {
		if(!Repairs[Relation]) continue;
		const ParsedChild &Record = Src.GetNodeAt(Relation);
		const uint32_t Start = Record.GetStart(), End = Record.End;
		while(RestorationIdx < Src.LexemeRestorations.size() && Src.LexemeRestorations[RestorationIdx].End <= Start) ++RestorationIdx;
		if(RestorationIdx < Src.LexemeRestorations.size() && Src.LexemeRestorations[RestorationIdx].Start < End) continue;
		const std::string_view Spelling = Src.GetView(Record.Node);
		Originals.push_back({ Start, End, std::string(Spelling) });
		// 加減は既存の単項式，間接参照・アドレス・更新は同じノード種別の前置専用トークン
		TextEdit::Push(Start, End, Spelling == "+" || Spelling == "-" ? "~" : "`" + std::string(Spelling), Edits);
	}
	// 読み直す記号の無い入力の終了
	if(Edits.empty()) return;
	TextEdit::Apply(Src, Edits);
	std::vector<LexemeRestoration> Added;
	size_t Idx = 0;
	for(const AppliedEdit &Edit : Src.EditBatches.back()) {
		Added.push_back({ Edit.NewStart, Edit.NewEnd, std::move(Originals[Idx++].Original) });
	}
	MergeLexemeRestorations(Src, Added);
	// 終了
	return;
}

/**
 * 順位の係数・符号・整数を算術式と読む誤りの修復関数
 * 特殊記法のトークンを通常の二項式へ分けない様，符号の周囲の空白・改行の間隙を解析入力で除く
 * 間隙のコメントは処理系が空白と同じく読み飛ばす為，間隙として扱い，解析入力で整数の後へ移す（整形仕様 2.2，5.3）
 * 対象の名前と引数の長さ B，コメント数 C，子の照会費用 Q に対し O(B log(C + 1) + Q)
 * @param Src 解析済の入力
 * @param Node セレクターの候補
 * @param Edits 同じ世代の木から収集する編集の格納先
 * @return 整数の後へ移したコメントを含む間隙の範囲（移した物が無ければ空の範囲）
 * @throws FormatLimitExceeded 修復後の解析が上限を超える場合
 * @throws std::bad_alloc 走査又は編集のメモリーを確保出来ない場合
 * @throws std::length_error 走査又は編集の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::pair<uint32_t, uint32_t> ParseAdapter::CollectOrdinalArgument(
	const ParsedTree &Src,
	const TSNode Node,
	std::vector<TextEdit> &Edits
) {
	// 文法が登録する特殊記法の探索
	const ReadingRules &Reading = Src.GetReading();
	// 特殊記法のセレクターでないノードの終了
	if(Reading.OrdinalSelectorNames.empty() || !Src.Is(Node, Core::Role::SelectorHost)) return {};
	const TSNode NameNode = Src.GetFirstNamedChild(Node, Core::Role::SelectorName);
	// 名前を持たないセレクターの終了
	if(ts_node_is_null(NameNode)) return {};
	std::string Name(Src.GetView(NameNode));
	for(char &Byte : Name) Byte = static_cast<char>(std::tolower(static_cast<unsigned char>(Byte)));
	// 通常のセレクターの引数を変えない事の終了
	if(std::ranges::find(Reading.OrdinalSelectorNames, std::string_view(Name)) == Reading.OrdinalSelectorNames.end()) return {};
	uint32_t Pos = TextEdit::SkipSpaceRight(Src, Reading, Src.GetEnd(NameNode));
	// 引数を持たない形の終了
	if(Pos >= Src.size() || Src[Pos] != '(') return {};
	const std::vector<ParsedTree::CommentSpan> &Comments = Src.GetCommentSpans();
	// 位置を含むコメントの取得
	const auto CommentAt = [&Comments](const size_t At) -> const ParsedTree::CommentSpan * {
		// 位置より後に始まる最初のコメント
		const std::vector<ParsedTree::CommentSpan>::const_iterator Next = std::upper_bound(
			Comments.begin(),
			Comments.end(),
			At,
			[](const size_t Target, const ParsedTree::CommentSpan &Span) -> bool {
				// コメントの始まりより前の位置かの返戻
				return Target < Span.Start;
			}
		);
		// 位置を含む直前のコメントの返戻
		return Next != Comments.begin() && At < std::prev(Next)->End ? &*std::prev(Next) : nullptr;
	};
	// 空白・改行とコメントを飛ばした位置の取得
	const auto SkipGap = [&CommentAt, &Reading, &Src](uint32_t At) -> uint32_t {
		while(true) {
			if(const size_t Width = TextEdit::IntertokenSpaceAt(Src, Reading, At)) At += static_cast<uint32_t>(Width);
			else if(const ParsedTree::CommentSpan *const Span = CommentAt(At)) At = Span->End;
			// 空白・改行とコメントの後の位置の返戻
			else return At;
		}
	};
	size_t End = Src.find(')', ++Pos);
	while(End != std::string::npos) {
		const ParsedTree::CommentSpan *const Span = CommentAt(End);
		// コメントの外の閉じの確定
		if(!Span) break;
		End = Src.find(')', Span->End);
	}
	// 閉境界を欠く形の終了
	if(End == std::string::npos) return {};
	Pos = SkipGap(Pos);
	if(Pos < End && (Src[Pos] == '+' || Src[Pos] == '-')) ++Pos;
	while(Pos < End && std::isdigit(static_cast<unsigned char>(Src[Pos]))) ++Pos;
	// 係数と順位の単位を持たない形の終了
	if(Pos >= End || Src[Pos] != 'n' && Src[Pos] != 'N') return {};
	const uint32_t CoefficientEnd = ++Pos;
	Pos = SkipGap(Pos);
	// 符号と整数を持たない形の終了
	if(Pos >= End || Src[Pos] != '+' && Src[Pos] != '-') return {};
	const uint32_t Sign = Pos++;
	Pos = SkipGap(Pos);
	const uint32_t IntegerStart = Pos;
	while(Pos < End && std::isdigit(static_cast<unsigned char>(Src[Pos]))) ++Pos;
	// 整数のトークンを読み切れない形の終了
	if(Pos == IntegerStart || Pos < End && !std::isspace(static_cast<unsigned char>(Src[Pos])) && !CommentAt(Pos)) return {};
	// 間隙の最初のコメント
	std::vector<ParsedTree::CommentSpan>::const_iterator Span = std::lower_bound(
		Comments.begin(),
		Comments.end(),
		CoefficientEnd,
		[](const ParsedTree::CommentSpan &Entry, const uint32_t At) -> bool {
			// 位置より前に始まるコメントかの返戻
			return Entry.Start < At;
		}
	);
	// 間隙のコメントの本文を原文順に整数の後へ移す編集（行末に在った物は，次の移す物が行頭に在ったなら改行を続けて其の種別を保つ）
	std::string Moved;
	size_t Break = std::string::npos; // 移す物の後に整数の後のトークンが同じ行へ続かない様に改行を置く位置（行末に在った最後の物の後）
	for(; Span != Comments.end() && Span->Start < IntegerStart; ++Span) {
		// 改行を含む物は，前の行末の物の後の改行を確定して後に置き，其の後の行を行コメントの後へ続けない
		if(Break != std::string::npos && Src.find_first_of("\r\n", Span->Start) < Span->End) {
			Moved.insert(Break, 1, '\n');
			Break = std::string::npos;
		}
		Moved.append(" ").append(Src, Span->Start, Span->End - Span->Start);
		// 行末に無かった物の後の改行無の継続
		if(
			const uint32_t After = TextEdit::SkipSpaceRight(Src, Reading, Span->End);
			After >= Src.size() || Src[After] != '\n' && Src[After] != '\r'
		) continue;
		const std::vector<ParsedTree::CommentSpan>::const_iterator Next = std::next(Span);
		if(Next != Comments.end() && Next->Start < IntegerStart && Next->IsLineHead) {
			Moved.push_back('\n');
			Break = std::string::npos;
		} else Break = Moved.size();
	}
	// 整数の後の行が改行を含まないコメントだけで行末に至らなければ，行末に在った最後の物の後へ改行を置き，行コメントが後のトークン・行を含まない様にする
	if(Break != std::string::npos) {
		const uint32_t From = TextEdit::SkipSpaceRight(Src, Reading, Pos);
		const ParsedTree::CommentSpan *const Run = CommentAt(From);
		const uint32_t Rest = Run ? Run->RunEnd : From;
		if(Rest < Src.size() && Src[Rest] != '\n' && Src[Rest] != '\r' || Src.find_first_of("\r\n", From) < Rest) {
			Moved.insert(Break, 1, '\n');
		}
	}
	// 係数・符号・整数のトークン境界の修復
	if(CoefficientEnd < Sign) TextEdit::Push(CoefficientEnd, Sign, "", Edits);
	if(Sign + 1 < IntegerStart) TextEdit::Push(Sign + 1, IntegerStart, "", Edits);
	const bool HasMoved = !Moved.empty();
	// 整数に密着した後のコメントは，詰めた記法の値へ本文ごと繋がらない様に空白で区切る
	if((CoefficientEnd < Sign || Sign + 1 < IntegerStart) && Pos < End && CommentAt(Pos)) Moved.push_back(' ');
	TextEdit::Push(Pos, Pos, std::move(Moved), Edits);
	// 移したコメントを含む間隙の返戻
	return HasMoved ? std::pair<uint32_t, uint32_t>{ CoefficientEnd, IntegerStart } : std::pair<uint32_t, uint32_t>{};
}

/**
 * CSS / SCSS のセレクターの引数とコメント境界の編集の収集関数
 * 処理系はコメントの前後の空白を子孫結合子と読み（Sass はセレクターの中のコメント其の物も空白と読む），パーサーはコメントに密着した後のセレクターを前のセレクターへ繋げる為，コメントの後へ空白を補う
 * ノード数 N，名前と引数の総長 B，子の照会費用 Q に対し O(N + B + Q)
 * @param Src 解析済のソース
 * @param Edits 同じ世代の木から収集する編集の格納先
 * @throws FormatLimitExceeded 未反映の編集の解析が時間の上限を超えた場合
 * @throws std::length_error 未反映の編集のテキストがパーサーの位置の範囲を超えた場合
 * @throws std::bad_alloc 祖先の事実又は編集を確保出来ない場合
 * @throws std::out_of_range 参照するノード・位置又は作業表の添字が範囲外の場合
 */
void ParseAdapter::CollectCssSelectorEdits(const ParsedTree &Src, std::vector<TextEdit> &Edits) {
	// 文法の読違の対応の取得
	const ReadingRules &Reading = Src.GetReading();
	// 特殊記法又はコメント境界の修復を持たない文法の終了
	if(Reading.OrdinalSelectorNames.empty() && !Reading.CanMisreadSelectorCommentBoundary) return;
	// セレクターの編集列と祖先の文脈の準備
	std::vector<bool> SelectorContexts = { false };
	std::pair<uint32_t, uint32_t> MovedGap {};
	WalkRecordedChildren(
		Src,
		Src.GetRoot(),
		[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
			// 同じ走査で得たセレクターの引数とコメントの境界の収集
			if(const std::pair<uint32_t, uint32_t> Gap = CollectOrdinalArgument(Src, Node, Edits); Gap.first < Gap.second) MovedGap = Gap;
			// コメントの境界を修復しない文法でも子のセレクターへ降りる事の返戻
			if(!Reading.CanMisreadSelectorCommentBoundary) return true;
			// 祖先のセレクター文脈の復帰
			SelectorContexts.resize(Ancestors.size());
			const TSNode Parent = Ancestors.back();
			// 本体の祖先で打ち切り，其の内側で最初のセレクターを認める
			const bool IsInSelectors =
			!Src.Is(Parent, Core::Role::ScopeBody) && (Src.Is(Parent, Core::Role::SelectorList) || SelectorContexts.back());
			SelectorContexts.push_back(IsInSelectors);
			// コメントでないノードの子を辿る事の返戻
			if(!Src.Is(Node, Core::Role::Comment)) return true;
			const uint32_t Start = Src.GetStart(Node), End = Src.GetEnd(Node);
			// 解析入力で整数の後へ移すコメントは，原文の位置の境界を持たない事の返戻
			if(Start >= MovedGap.first && Start < MovedGap.second) return false;
			// 空白と読む境界のコメントに密着した後のセレクターの前への空白の追加
			if(
				const bool IsSpaceBefore = Start && std::isspace(static_cast<unsigned char>(Src[Start - 1])),
				IsGluedAfter = End < Src.size() && !std::isspace(static_cast<unsigned char>(Src[End])) && Src[End] != ',' && Src[End] != '{';
				IsInSelectors && IsGluedAfter && (IsSpaceBefore || Reading.CanSelectorCommentActAsSpace)
			) TextEdit::Push(End, End, " ", Edits);
			// コメントの中へ降りない事の返戻
			return false;
		}
	);
	// 終了
	return;
}

/**
 * Swift のパーサーの読違の補正関数
 * ソース長 N，ノード数 V，候補数 K，編集・再解析・見出式補正の費用 Q に対し O(N + V log(K + 1) + K log(V + 1) + Q)
 * @param Src ソースコード
 * @return 修復後の再解析が期限を超えたか構文木を作れなかった見送理由，又は初期化失敗（直し切れれば理由無）
 * @throws std::bad_alloc 編集・解析又は照会のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 参照するノード・位置又は作業表の添字が範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
FailureReason ParseAdapter::RepairSwiftMisreads(ParsedTree &Src) {
	// 演算子を成す字
	static constexpr std::string_view OperatorChars = "/=-+!*%<>&|^~?";
	// 演算子の終端の取得
	const auto OperatorEnd = [](const std::string_view Text, const uint32_t Start) -> uint32_t {
		// 行コメントの開きの記法の取得
		const std::string_view LineOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
		const std::string_view BlockOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
		// 演算子終端の初期化と連続記号走査
		uint32_t End = Start + 1;
		while(
			End < Text.size() && (OperatorChars.find(Text[End]) != std::string_view::npos || Text[End] == '.' && Text[Start] == '.') &&
			Text.compare(End, LineOpen.size(), LineOpen) && Text.compare(End, BlockOpen.size(), BlockOpen)
		) ++End;
		// 演算子の字の並びの終わりの返戻
		return End;
	};
	if(std::vector<TextEdit> Inserted = CollectSwiftCommentEdits(Src, OperatorChars); !Inserted.empty()) {
		// 同じ位置の再探索と再試行をせず，纏めた編集の後を１度だけ解析する
		TextEdit::Apply(Src, Inserted);
		bool IsExpired = false;
		TSTree *const Tree = Src.Syntax.Parser->Parse(Src.GetCodeText(), Src.Syntax.Tree.get(), IsExpired);
		Src.Syntax.IsParseExpired = IsExpired;
		Src.ReplaceTree(Tree);
		// 解析１回の期限の超過の返戻
		if(IsExpired) return FailureReason::ParseTimeExceeded;
		// パーサーが構文木を作れない事の返戻
		if(!Tree) return FailureReason::ParserUnreadable;
	}
	// 見出式補正編集列の準備
	std::vector<TextEdit> Edits;
	// 見出式の括弧に依るラッパー
	const auto Wrap = [&Edits](const uint32_t Start, const uint32_t End) -> void {
		// 式を包む丸括弧の登録
		TextEdit::Push(Start, Start, "(", Edits);
		TextEdit::Push(End, End, ")", Edits);
		// 終了
		return;
	};
	// 不透明なトークンの外の位置の判定
	const auto IsExposed = [&Src](const TSNode Expr) -> bool {
		// 要素１つの括弧でなく，紛れる式を持つかの返戻
		return (!Src.Is(Expr, Core::Role::TupleExpr) || ts_node_named_child_count(Expr) != 1) && Src.HasBodyLikeExpr(Expr);
	};
	// 実トークンで閉じた本体の終端と，本文を読まないコメントの範囲
	std::vector<uint32_t> BodyEnds;
	std::vector<std::pair<uint32_t, uint32_t>> Comments;
	// 祖先の列から受けた親の子を位置で引く次の名前付の兄弟（`ts_node_next_named_sibling` は根から親を引き直す）
	const auto GetNextNamedSibling = [](const TSNode Owner, const TSNode Child) -> TSNode {
		// 根の兄弟は無い事の返戻
		if(ts_node_is_null(Owner)) return {};
		HeldCursor Cursor(Owner);
		// 幅０の子は位置で引けない為，パーサーの兄弟の探索の返戻
		if(
			ts_tree_cursor_goto_first_child_for_byte(&Cursor, ts_node_start_byte(Child)) < 0 ||
			!ts_node_eq(ts_tree_cursor_current_node(&Cursor), Child)
		) return ts_node_next_named_sibling(Child);
		while(ts_tree_cursor_goto_next_sibling(&Cursor)) {
			// 後に続く最初の名前付の兄弟の返戻
			if(const TSNode Next = ts_tree_cursor_current_node(&Cursor); ts_node_is_named(Next)) return Next;
		}
		// 後に名前付の兄弟が無い事の返戻
		return {};
	};
	// ノード毎の補正（祖先は走査の道筋から受け，`ts_node_parent` で根から降り直さない）
	const auto Visit = [&](const TSNode Node, const std::span<const TSNode> Ancestors) -> void {
		// コメント以外の境界の判定
		const bool IsComment = Src.Is(Node, Core::Role::Comment);
		if(!ts_node_is_missing(Node) && Src.Is(Node, Core::Role::ClosingBraceToken) && Src.GetLen(Node)) {
			BodyEnds.push_back(Src.GetEnd(Node));
		}
		if(IsComment) Comments.emplace_back(Src.GetStart(Node), Src.GetEnd(Node));
		// 空白の無い中置の演算子を名前の一部と読んだエラー (`a*b`) は，名前の内側の演算子の字の並びの前後へ空白を置き，前後とも空白を持つ同じ中置にする
		if(Src.Is(Node, Core::Role::SimpleName)) {
			const std::string_view Name = Src.GetView(Node), Quote = Src.GetReading().IdentifierQuote;
			// 引用した識別子の内部は演算子でなく綴りの一部
			if(!Quote.empty() && Name.starts_with(Quote) && Name.ends_with(Quote)) return;
			const uint32_t End = Src.GetEnd(Node);
			for(uint32_t At = Src.GetStart(Node) + 1; At < End; ++At) {
				if(OperatorChars.find(Src[At]) == std::string_view::npos) continue;
				const uint32_t RunEnd = OperatorEnd(Src, At);
				// 名前の終わり迄続く後置の形の終了
				if(RunEnd >= End) return;
				TextEdit::Push(At, At, " ", Edits);
				TextEdit::Push(RunEnd, RunEnd, " ", Edits);
				At = RunEnd;
			}
			// 名前のノードの終了
			return;
		}
		// ノード型に依る演算子又は見出文の振分
		if(Src.Is(Node, Core::Role::UserDefinedOperator)) {
			// 演算子の開始位置取得
			const uint32_t Start = Src.GetStart(Node);
			// 密着した `!` / `?` の後置への分離（参照と２字以上の記号列は誤読を防いで保持）
			// 切り離さない演算子の終了
			// 中置の式の左の被演算子へ密着しない演算子の終了
			if(
				Src.GetLen(Node) < 2 || Src[Start] != '!' && Src[Start] != '?' || Src[Start + 1] == '!' || Src[Start + 1] == '?' || !Start ||
				std::isspace(static_cast<unsigned char>(Src[Start - 1])) || [&] -> bool {
					// 現在のノードの親の取得
					const TSNode Parent = Ancestors.empty() ? TSNode{} : Ancestors.back();
					return ts_node_is_null(Parent) || !Src.Is(Parent, Core::Role::NamedInfix) || !ts_node_is_named(ts_node_child(Parent, 0)) ||
					Src.GetEnd(ts_node_child(Parent, 0)) != Start;
				}()
			) return;
			// 演算子前後の空白分離編集
			const uint32_t End = std::max(OperatorEnd(Src, Start), Src.GetEnd(Node));
			TextEdit::Push(Start + 1, Start + 1, " ", Edits);
			if(End > Start + 1 && End < Src.size() && !std::isspace(static_cast<unsigned char>(Src[End]))) {
				TextEdit::Push(End, End, " ", Edits);
			}
			// 利用者定義の演算子の終了
			return;
		}
		// 波括弧の見出文でない場合の終了
		if(!Src.Is(Node, Core::Role::BracedHeaderStmt)) return;
		// 見出文の誤読範囲検出状態の初期化
		uint32_t MisreadEnd = 0;
		if(!Src.Is(ts_node_child(Node, ts_node_child_count(Node) - 1), Core::Role::IfStmtNode)) {
			// 親の祖先列を辿る見出文範囲の拡張
			size_t ParentNext = Ancestors.size();
			TSNode Child = Node, Parent = ParentNext ? Ancestors[ParentNext - 1] : TSNode{};
			// ネストの `if` 末尾から外側の見出への遡及
			while(
				!ts_node_is_null(Parent) && Src.Is(Parent, Core::Role::IfStmtNode) &&
				ts_node_eq(ts_node_child(Parent, ts_node_child_count(Parent) - 1), Child)
			) {
				Child = Parent;
				Parent = --ParentNext ? Ancestors[ParentNext - 1] : TSNode{};
			}
			// 後続クロージャ又は呼出接尾辞に依る誤読終端の検出
			if(
				!ts_node_is_null(Parent) && Src.Is(Parent, Core::Role::Error) && Src.GetEnd(Child) == Src.GetEnd(Parent) &&
				Src.Is(GetNextNamedSibling(ParentNext > 1 ? Ancestors[ParentNext - 2] : TSNode{}, Parent), Core::Role::LambdaLiteral)
			) MisreadEnd = Src.GetEnd(Parent);
			else if(
				const TSNode Follower = GetNextNamedSibling(Parent, Child);
				!ts_node_is_null(Follower) && Src.Is(Follower, Core::Role::StrayBlock) && Src[Src.GetStart(Follower)] == '{' &&
				!std::memchr(Src.data() + Src.GetEnd(Child), '\n', Src.GetStart(Follower) - Src.GetEnd(Child))
			) MisreadEnd = Src.GetEnd(Child);
			// 呼出の先頭側に連なる祖先から後続クロージャを探索
			else {
				while(!ts_node_is_null(Parent) && ts_node_eq(ts_node_child(Parent, 0), Child)) {
					if(
						const TSNode Suffix = ts_node_child(Parent, ts_node_child_count(Parent) - 1);
						Src.Is(Parent, Core::Role::CallExpr) && Src.Is(Suffix, Core::Role::CallSuffix) && ts_node_named_child_count(Suffix) == 1 &&
						Src.Is(ts_node_named_child(Suffix, 0), Core::Role::LambdaLiteral)
					) MisreadEnd = Src.GetEnd(Child);
					Child = Parent;
					Parent = --ParentNext ? Ancestors[ParentNext - 1] : TSNode{};
				}
			}
		}
		// 見出部の式候補走査
		TSNode Prev = {}, Last = {};
		ForEachChild(
			Node,
			[&](const TSNode Child) -> bool {
				// 本体に達した所で走査を打ち切る事の返戻
				if(IsNamedNode(Child) ? Src.Is(Child, Core::Role::Else) : Src.Is(Child, Core::Role::OpeningBraceToken)) return false;
				// 見出語の後に続く式候補の抽出
				if(
					const TSNode Expr = Src.Is(Child, Core::Role::WhereClauseNode) ?
					ts_node_named_child(Child, 1) :
					ts_node_is_named(Child) && !ts_node_is_null(Prev) && !ts_node_is_named(Prev) && Src.Is(Prev, Core::Role::HeaderExprLead) ?
					Child :
					TSNode{};
					!ts_node_is_null(Expr)
				) {
					if(!ts_node_is_null(Last) && IsExposed(Last)) Wrap(Src.GetStart(Last), Src.GetEnd(Last));
					Last = Expr;
				}
				// 次回用の直前子更新
				Prev = Child;
				// 走査を続ける事の返戻
				return true;
			}
		);
		// 最終見出の誤読本体範囲を含む終端設定
		if(MisreadEnd && !ts_node_is_null(Last)) Wrap(Src.GetStart(Last), MisreadEnd);
		else if(!ts_node_is_null(Last) && IsExposed(Last)) Wrap(Src.GetStart(Last), Src.GetEnd(Last));
		// 終了
		return;
	};
	HasDescendantWithAncestorsOf(
		Src.GetRoot(),
		[&Visit](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
			// 現在のノードと祖先の境界の記録
			Visit(Node, Ancestors);
			// 全てのノードを訪ねる迄走査を続ける事の返戻
			return false;
		}
	);
	// 閉じた本体の後の隙間だけを原文順に読み，実在する文区切を本体へ密着させて読ませる
	size_t CommentIdx = 0;
	for(const uint32_t End : BodyEnds) {
		uint32_t Pos = End;
		while(Pos < Src.size()) {
			if(std::isspace(static_cast<unsigned char>(Src[Pos]))) ++Pos;
			else {
				while(CommentIdx < Comments.size() && Comments[CommentIdx].second <= Pos) ++CommentIdx;
				if(CommentIdx == Comments.size() || Comments[CommentIdx].first != Pos) break;
				Pos = Comments[CommentIdx++].second;
			}
		}
		if(Pos > End && Pos < Src.size() && Src[Pos] == ';') {
			TextEdit::Push(End, End, ";", Edits);
			TextEdit::Push(Pos, Pos + 1, "\n", Edits);
		}
	}
	// 見出式と文境界の補正の一括適用
	TextEdit::Apply(Src, Edits);
	// 補正し切った事の返戻
	return {};
}

/**
 * 論理行を越えた前処理の見出の終端の取得関数
 * 準備時の論理トークン走査で確定した範囲を共有し，コメント・リテラル内の改行で終端を作らない
 * 条件分岐の本体は調べず，修復で位置が変わる前に見出のフィールドだけを照合する
 * 未収集ならノード数 N，収集済なら意味判定の候補数 C，見出数 P に対し O(N + P + 1) 又は O(C + P + 1)
 * @param Src 解析済のソース
 * @param Offsets 読違えた全見出の修復前の開始位置の格納先
 * @return 見出が確定済の論理行を越えた場合の最初の終端の位置，其の他は無
 * @throws std::bad_alloc ノードの走査のメモリーを確保出来ない場合
 * @throws std::length_error 走査列の要素数が上限を超える場合
 * @throws std::out_of_range ノード又は範囲の識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::optional<uint32_t> ParseAdapter::GetMisreadDirectiveEnd(const ParsedTree &Src, std::vector<uint32_t> &Offsets) {
	// 準備時に前処理の指示が無いソースの返戻
	if(Src.DirectiveLines.empty()) return std::nullopt;
	std::optional<uint32_t> LostAt;
	size_t LineIdx = 0;
	const TSNode Root = Src.GetRoot();
	// 前処理の見出の欠落位置の収集
	const auto Visit = [&](const TSNode Node) -> void {
		// 原文順の見出と論理行を同じ向きに走査する
		// 前処理の見出以外の場合の終了
		if(!Src.Is(Node, Core::Role::PreprocNode)) return;
		const uint32_t Start = Src.GetStart(Node);
		while(LineIdx < Src.DirectiveLines.size() && Src.DirectiveLines[LineIdx].first < Start) ++LineIdx;
		// 準備時に前処理の指示と読んで居ないノードの終了
		if(LineIdx == Src.DirectiveLines.size() || Src.DirectiveLines[LineIdx].first != Start) return;
		const auto [Begin, End] = Src.DirectiveLines[LineIdx];
		for(
			const Core::ChildRole Field :
			{
				Core::ChildRole::ArgField,
				Core::ChildRole::Cond,
				Core::ChildRole::Name,
				Core::ChildRole::Params,
				Core::ChildRole::ParamsField,
				Core::ChildRole::Path,
				Core::ChildRole::Val
			}
		) if(const TSNode Header = Src.GetFieldChild(Node, Field); !ts_node_is_null(Header) && Src.GetEnd(Header) > End) {
			if(!LostAt || End < *LostAt) LostAt = End;
			Offsets.push_back(Src.OffsetInInput(Begin));
			break;
		}
		// 終了
		return;
	};
	// 同じ世代の共通走査が選んだ見出を使い，条件分岐の本体を辿り直さない
	if(Src.Syntax.HasParents) {
		for(const ParsedTree::SemanticNode &Candidate : Src.Syntax.Relations->SemanticNodes) if(Candidate.IsHeader) {
			Visit(Src.GetNodeAt(Candidate.Relation).Node);
		}
	} else WalkAst(Root, Visit);
	// 最初の読違の位置の返戻
	return LostAt;
}

/**
 * 値の補間を初回解析の前に囲み又は密着した語として可逆に保護する関数
 * 宣言の終端で確定した値だけを対象とし，セレクター・コメントの本文を変更しない
 * 入力長 B，編集数 E と適用の費用 Q に対し O(B + E log(E + 1) + Q)
 * @param Profile 対象の文法
 * @param Text 解析用のテキスト
 * @param Batches 準備前へ戻す位置の対応の格納先
 * @param Restorations 本来の本文と種類の格納先
 * @return 準備したテキスト（変更が無ければ空）
 * @throws FormatLimitExceeded 修復後の解析が上限を超える場合
 * @throws std::bad_alloc 編集又はデコードデータを確保出来ない場合
 * @throws std::length_error 本文又は編集の要素数上限を超える場合
 */
std::string ParseAdapter::PrepareValueInterpolations(
	const GrammarProfile &Profile,
	const std::string &Text,
	std::vector<AppliedEdit> &Batches,
	std::vector<LexemeRestoration> &Restorations
) {
	// 補間の読取規則の取得
	const ReadingRules &Reading = Profile.GetReading();
	if(Reading.ValueInterpolationOpen.empty() || Text.find(Reading.ValueInterpolationOpen) == std::string::npos) {
		// 値の補間の保護を要しない入力の返戻
		return std::string();
	}
	const std::string_view Open = Reading.ValueInterpolationOpen, Close = Reading.ValueInterpolationClose;
	const std::string_view BlockOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
	const std::string_view BlockClose = Core::CommentRepository::GetCloserOf(CommentNotation::Block);
	const std::string_view LineOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
	// 補間の保護候補の範囲と所属
	struct Span {
		uint32_t Start; // 保護する範囲の始まり
		uint32_t End; // 保護する範囲の終わり
		bool IsContained; // 引用文字列又は引用符の無い値の本文内の補間か
		bool IsJoined; // 語又は単位と密着した列全体を保護するか
	};
	std::vector<Span> Pending, Selected;
	std::string PendingProbe, ProbeText;
	// 密着した列は言語の名前の字と単位・符号の登録定義で読む
	const auto IsJoinChar = [&Reading](const unsigned char Byte) -> bool {
		// 語の内側で補間と密着する字かの返戻
		return IsIdentifierChar(Byte) || Reading.ValueInterpolationJoinChars.find(Byte) != std::string_view::npos;
	};
	// 保護する式は独立した値として１度の試行解析へ纏める
	const auto AddProbe = [&Text, Open, Close, &PendingProbe](const size_t Start, const size_t End) -> void {
		// 補間の検査用の原文の追加
		PendingProbe += "x { y: (";
		PendingProbe.append(Text, Start + Open.size(), End - Start - Open.size() - Close.size());
		PendingProbe += "\n); }\n";
		// 終了
		return;
	};
	size_t ParenDepth = 0;
	bool IsValue = false, CanProperty = true, HasProperty = false, HasNameEnd = false;
	std::vector<std::pair<size_t, size_t>> UrlInterpolations;
	// 引用文字列と引用符の無い値の本文の補間を同じ範囲として収集する
	// @param Start 補間の始まり
	// @param End 補間の閉じの後
	const auto AddContainedInterpolation = [&](const size_t Start, const size_t End) -> void {
		// 値の補間の保護範囲と検査用の原文の登録
		if(IsValue) {
			Pending.push_back({ static_cast<uint32_t>(Start), static_cast<uint32_t>(End), true, false });
			AddProbe(Start, End);
		}
		// 終了
		return;
	};
	// 候補は宣言の終端で確定し，セレクターの本体の開きでは破棄する
	for(size_t Pos = 0; Pos < Text.size();) {
		const char Byte = Text[Pos];
		// 引用符の無い値の本文は斜線をコメントと読まずに保つ
		if(const std::optional<size_t> End = FindUnquotedUrlEnd(Reading, Text, Pos, IsValue ? &UrlInterpolations : nullptr)) {
			for(const auto &[Start, Next] : UrlInterpolations) {
				// 閉じて居ない補間を含む入力を変更しない事の返戻
				if(Next == std::string_view::npos) return std::string();
				AddContainedInterpolation(Start, Next);
			}
			UrlInterpolations.clear();
			Pos = *End;
			continue;
		}
		if(std::string_view(Text).substr(Pos).starts_with(BlockOpen)) {
			const size_t End = Text.find(BlockClose, Pos + BlockOpen.size());
			const size_t Next = End == std::string_view::npos ? Text.size() : End + BlockClose.size();
			Pos = Next;
			continue;
		}
		if(std::string_view(Text).substr(Pos).starts_with(LineOpen)) {
			Pos = std::min(Text.find('\n', Pos + LineOpen.size()), Text.size());
			continue;
		}
		if(Byte == '\\') {
			if(!IsValue) CanProperty = false;
			Pos = std::min(Pos + 2, Text.size());
			continue;
		}
		if(std::string_view(Text).substr(Pos).starts_with(Open)) {
			const size_t FirstEnd = FindValueInterpolationEnd(Reading, Text, Pos);
			// 閉じを欠く補間を推測して保護しない事の返戻
			if(FirstEnd == std::string_view::npos) return std::string();
			if(IsValue) {
				size_t Start = Pos, End = FirstEnd;
				while(Start && IsJoinChar(Text[Start - 1])) --Start;
				const bool IsJoined =
				Start < Pos || End < Text.size() && (IsJoinChar(Text[End]) || std::string_view(Text).substr(End).starts_with(Open));
				if(IsJoined) {
					AddProbe(Pos, FirstEnd);
					while(End < Text.size()) {
						if(std::string_view(Text).substr(End).starts_with(Open)) {
							const size_t Next = FindValueInterpolationEnd(Reading, Text, End);
							// 閉じを欠く密着した列を保護しない事の返戻
							if(Next == std::string_view::npos) return std::string();
							AddProbe(End, Next);
							End = Next;
						} else if(IsJoinChar(Text[End])) ++End;
						else break;
					}
				}
				Pending.push_back({ static_cast<uint32_t>(Start), static_cast<uint32_t>(End), false, IsJoined });
				Pos = End;
			} else {
				CanProperty = CanProperty && !HasNameEnd;
				HasProperty = true;
				Pos = FirstEnd;
			}
			continue;
		}
		if(Byte == '\'' || Byte == '"') {
			if(!IsValue) CanProperty = false;
			++Pos;
			while(Pos < Text.size() && Text[Pos] != Byte) {
				if(Text[Pos] == '\\') Pos = std::min(Pos + 2, Text.size());
				else if(std::string_view(Text).substr(Pos).starts_with(Open)) {
					const size_t End = FindValueInterpolationEnd(Reading, Text, Pos);
					// 閉じて居ない補間を含む入力を変更しない事の返戻
					if(End == std::string_view::npos) return std::string();
					AddContainedInterpolation(Pos, End);
					Pos = End;
				} else ++Pos;
			}
			// 引用を閉じれない入力で変更しない事の返戻
			if(Pos == Text.size()) return std::string();
			++Pos;
			continue;
		}
		if(Byte == '(' || Byte == '[') ++ParenDepth;
		else if((Byte == ')' || Byte == ']') && ParenDepth) --ParenDepth;
		else if(Byte == ':' && !ParenDepth && !IsValue) IsValue = CanProperty && HasProperty;
		else if(!ParenDepth && (Byte == ';' || Byte == '{' || Byte == '}')) {
			if((Byte == ';' || Byte == '}') && IsValue) {
				Selected.insert(Selected.end(), Pending.begin(), Pending.end());
				ProbeText += PendingProbe;
			}
			PendingProbe.clear();
			Pending.clear();
			IsValue = false;
			CanProperty = true;
			HasProperty = HasNameEnd = false;
		} else if(!IsValue) {
			if(std::isspace(static_cast<unsigned char>(Byte))) HasNameEnd = HasProperty;
			else {
				CanProperty = CanProperty && !HasNameEnd && (
					std::isalpha(static_cast<unsigned char>(Byte)) || static_cast<unsigned char>(Byte) > 0X7F ||
					HasProperty && std::isdigit(static_cast<unsigned char>(Byte)) || Byte == '_' || Byte == '-' || Byte == '$'
				);
				HasProperty = true;
			}
		}
		++Pos;
	}
	// 逐語に保護する式を１度の試行解析で確かめ，誤った式を隠さない
	if(!ProbeText.empty()) {
		const ParsedTree Probe(Profile, std::move(ProbeText));
		if(!Probe.IsParsed()) throw FormatLimitExceeded("value interpolation probe did not complete", GetTrialFailure(Probe).Val);
		// 誤読の修復を要する式又は不正な式を保護しない事の返戻
		if(ts_node_has_error(Probe.GetRoot())) return std::string();
	}
	std::vector<TextEdit> Edits;
	for(const Span &Range : Selected) {
		if(Range.IsContained || Range.IsJoined) {
			// 本文内の補間又は密着した列全体を保護し，本文を１つのトークンへ戻す
			TextEdit::Push(Range.Start, Range.End, "x", Edits);
			Restorations.push_back(
				{ Range.Start, Range.End, std::string(Text.substr(Range.Start, Range.End - Range.Start)), Range.IsJoined, Range.IsJoined }
			);
		} else {
			TextEdit::Push(Range.Start, Range.Start + Open.size(), "(", Edits);
			TextEdit::Push(Range.End - Close.size(), Range.End, ")", Edits);
			Restorations.push_back({ Range.Start, Range.Start + static_cast<uint32_t>(Open.size()), std::string(Open) });
			Restorations.push_back({ Range.End - static_cast<uint32_t>(Close.size()), Range.End, std::string(Close) });
		}
	}
	// 値の補間を持たない入力の返戻
	if(Edits.empty()) return std::string();
	std::string Output;
	size_t Copied = 0, Next = Restorations.size() - Edits.size();
	for(const TextEdit &Edit : Edits) {
		Output.append(Text, Copied, Edit.StartPos - Copied);
		const uint32_t Start = static_cast<uint32_t>(Output.size());
		Output += Edit.NewText;
		RecordPreparationEdit(Start, Start + Edit.EndPos - Edit.StartPos, Edit.NewText.size(), Batches);
		LexemeRestoration &Restoration = Restorations[Next++];
		Restoration.Start = Start;
		Restoration.End = static_cast<uint32_t>(Output.size());
		Copied = Edit.EndPos;
	}
	Output.append(Text, Copied);
	// 準備したテキストの返戻
	return Output;
}

/**
 * セレクターの引数・コメントと，値のコロンの読違の一括修復関数
 * 解析用の演算子と仮括弧でキー・値を別の子へ分け，投影がコロンとキー値の役割へ戻す
 * 再解析で仮括弧を唯一の式の丸括弧のノードと読めない対（エラー領域の中の対，空白で並べた値の様に複数の式を囲む対）は原文へ戻す
 * ノード数 N，入力長 B，編集数 E と適用の費用 Q に対し O(N log(N + 1) + B log(N + 2) + E log(E + 1) + Q)
 * @param Src 解析済の入力
 * @throws FormatLimitExceeded 修復後の解析が上限を超える場合，又は適用した編集を対へ対応付けれない場合（フォーマッターの不具合）
 * @throws std::bad_alloc 走査又は編集のメモリーを確保出来ない場合
 * @throws std::length_error 走査又は編集の要素数上限を超える場合
 * @throws std::out_of_range 参照するノード・位置又は作業表の添字が範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairCssReading(ParsedTree &Src) {
	// 文法の読違の対応と，逐語に保つ URL の引数の収集
	const ReadingRules &Reading = Src.GetReading();
	// セレクターの引数・コメントと値のキーは同じ世代の木から確定する
	std::vector<TextEdit> Edits;
	CollectCssSelectorEdits(Src, Edits);
	if(Reading.ColonPairStandIn.empty()) {
		TextEdit::Apply(Src, Edits);
		// キー値を読み替えない文法の修復を完了した事の返戻
		return;
	}
	std::vector<std::pair<uint32_t, uint32_t>> Excluded;
	std::vector<uint32_t> ParsedOpenings;
	WalkRecordedChildren(
		Src,
		Src.GetRoot(),
		[&](const TSNode Node) -> bool {
			// URL の実引数の選別
			const bool IsArgs = Src.Is(Node, Core::Role::CallArgs);
			if(IsArgs && Src.IsCssUrlArgs(Node)) {
				Excluded.emplace_back(Src.GetStart(Node), Src.GetEnd(Node));
				// URL の本文へ降りない事の返戻
				return false;
			}
			// コロンを既に読めた構文と仮引数の括弧を，マップとして修復しない
			if(
				(Src.Is(Node, Core::Role::NormColon) || Src.Is(Node, Core::Role::MixinParams)) &&
				Src.Is(Src.GetChild(Node, 0), Core::Role::OpeningParenToken)
			) ParsedOpenings.push_back(Src.GetStart(Node));
			// 実引数の並びと，区切を関数名へ吸収した値の並びを区別する
			if(IsArgs) {
				const TSNode Parent = Src.GetParentOf(Node), Head = Src.GetChild(Parent, 0);
				if(!Src.Is(Parent, Core::Role::CallExpr) || !Src.GetView(Head).ends_with(":")) ParsedOpenings.push_back(Src.GetStart(Node));
			}
			// 次の子を読む事の返戻
			return true;
		}
	);
	for(const ParsedTree::CommentSpan &Comment : Src.GetCommentSpans()) Excluded.emplace_back(Comment.Start, Comment.End);
	std::sort(Excluded.begin(), Excluded.end());
	std::sort(ParsedOpenings.begin(), ParsedOpenings.end());
	// １つのマップの全ての要素がキー値である事を，閉境界で確定する
	struct Pair {
		uint32_t KeyStart; // キーの始まり
		uint32_t KeyEnd; // キーの終わり
		uint32_t Colon; // キー値の区切
		uint32_t ValStart; // 値の始まり
		uint32_t ValEnd; // 値の終わり
	};
	// キーと値の対を読む並びの状態
	struct Frame {
		uint32_t Item = 0; // 現在の要素の始まり
		uint32_t Colon = std::numeric_limits<uint32_t>::max(); // 区切の位置（無ければ最大値）
		char Close = '\0'; // 対応する閉記号
		bool CanPair = false; // 丸括弧の値の並びか
		bool HasOther = false; // キー値でない要素を含むか
		std::vector<Pair> Pairs; // 此の並びの要素
	};
	std::vector<Frame> Stack;
	std::vector<Pair> Pairs;
	// 並びの要素の終端でのキーと値の登録
	const auto FinishItem = [&Src](const uint32_t End, Frame &Current) -> void {
		// 要素の外の空白を除き，区切の左右に値が在る事の確認
		// キー値を取らない本体の終了
		if(!Current.CanPair) return;
		uint32_t Start = Current.Item, Stop = End;
		while(Start < Stop && std::isspace(static_cast<unsigned char>(Src[Start]))) ++Start;
		while(Stop > Start && std::isspace(static_cast<unsigned char>(Src[Stop - 1]))) --Stop;
		// 空の並び又は末尾のカンマの後の終了
		if(Start == Stop) return;
		if(Current.Colon <= Start || Current.Colon >= Stop) {
			Current.HasOther = true;
			// キー値でない要素の終了
			return;
		}
		uint32_t KeyEnd = Current.Colon, ValStart = Current.Colon + 1;
		while(KeyEnd > Start && std::isspace(static_cast<unsigned char>(Src[KeyEnd - 1]))) --KeyEnd;
		while(ValStart < Stop && std::isspace(static_cast<unsigned char>(Src[ValStart]))) ++ValStart;
		if(KeyEnd == Start || ValStart == Stop) Current.HasOther = true;
		else Current.Pairs.push_back({ Start, KeyEnd, Current.Colon, ValStart, Stop });
		// 終了
		return;
	};
	// 引用本文・コメント・URL の外の括弧と，同じ深さの区切だけを読む
	const std::string_view Text = Src.GetCodeText(), BlockOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
	const std::string_view BlockClose = Core::CommentRepository::GetCloserOf(CommentNotation::Block);
	const std::string_view LineOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
	const bool HasLineComments = Src.GetRules().Notation.IsAvailable(CommentNotation::SlashLine);
	size_t NextExcluded = 0;
	bool IsStatementStart = true, IsQuery = false;
	for(uint32_t Pos = 0; Pos < Src.size(); ++Pos) {
		while(NextExcluded < Excluded.size() && Excluded[NextExcluded].second <= Pos) ++NextExcluded;
		if(NextExcluded < Excluded.size() && Excluded[NextExcluded].first <= Pos) {
			Pos = Excluded[NextExcluded].second - 1;
			continue;
		}
		// 補間の波括弧を，条件の終端又は宣言本体の開始と読まない
		if(!Reading.ValueInterpolationOpen.empty() && Text.substr(Pos).starts_with(Reading.ValueInterpolationOpen)) {
			const size_t End = FindValueInterpolationEnd(Reading, Text, Pos);
			if(End == std::string_view::npos) break;
			IsStatementStart = false;
			Pos = static_cast<uint32_t>(End - 1);
			continue;
		}
		// 回復でコメントのノードを失っても，本文を構文の区切として読まない
		if(Text.substr(Pos).starts_with(BlockOpen)) {
			const size_t End = Text.find(BlockClose, Pos + BlockOpen.size());
			if(End == std::string_view::npos) break;
			Pos = static_cast<uint32_t>(End + BlockClose.size() - 1);
			continue;
		}
		if(HasLineComments && Text.substr(Pos).starts_with(LineOpen)) {
			const size_t End = Text.find('\n', Pos + LineOpen.size());
			if(End == std::string_view::npos) break;
			Pos = static_cast<uint32_t>(End);
			continue;
		}
		// 引用符の無い URL の斜線を，コメントの開きへ読み替えない
		if(const std::optional<size_t> End = FindUnquotedUrlEnd(Reading, Text, Pos)) {
			IsStatementStart = false;
			Pos = static_cast<uint32_t>(*End - 1);
			continue;
		}
		const char Byte = Src[Pos];
		if(std::isspace(static_cast<unsigned char>(Byte))) continue;
		// 回復途中の木が条件のノードを失っても，条件のコロンをマップへ変えない
		if(Byte == '@' && IsStatementStart) {
			uint32_t End = Pos + 1;
			while(End < Src.size() && (IsIdentifierChar(static_cast<unsigned char>(Src[End])) || Src[End] == '-')) ++End;
			IsQuery = std::ranges::find(Reading.ColonPairValueHeads, std::string_view(Src).substr(Pos, End - Pos)) ==
			Reading.ColonPairValueHeads.end();
			IsStatementStart = false;
			Pos = End - 1;
			continue;
		}
		IsStatementStart = Byte == ';' || Byte == '{' || Byte == '}';
		if(IsStatementStart) IsQuery = false;
		if(Byte == '\\') {
			if(Pos + 1 < Src.size()) ++Pos;
			continue;
		}
		if(Byte == '\'' || Byte == '"') {
			const char Quote = Byte;
			while(++Pos < Src.size()) {
				if(Src[Pos] == '\\' && Pos + 1 < Src.size()) ++Pos;
				else if(Src[Pos] == Quote) break;
			}
			continue;
		}
		if(Byte == '(' || Byte == '[' || Byte == '{') {
			const unsigned char Before = Pos ? static_cast<unsigned char>(Src[Pos - 1]) : 0;
			Stack.emplace_back();
			Frame &Current = Stack.back();
			Current.Item = Pos + 1;
			// 開記号に対応する閉記号の取得
			static constexpr auto GetCloser = [](const char Opening) -> char {
				// 開記号毎の閉記号の返戻
				switch(Opening) {
				case '(':
					return ')';
				case '[':
					return ']';
				default:
					return '}';
				}
			};
			Current.Close = GetCloser(Byte);
			Current.CanPair = Byte == '(' && !IsQuery && !std::binary_search(ParsedOpenings.begin(), ParsedOpenings.end(), Pos) && !(
				std::isalnum(Before) || Before > 0X7F || Before == '_' || Before == '-' || Before == '$' || Before == '.' || Before == ')' ||
				Before == ']' || Before == '}'
			);
			continue;
		}
		if(Stack.empty()) continue;
		if(Frame &Current = Stack.back(); Byte == ':' && Current.Colon == std::numeric_limits<uint32_t>::max()) Current.Colon = Pos;
		else if(Byte == ',' || Byte == Current.Close) {
			FinishItem(Pos, Current);
			if(Byte == Current.Close) {
				if(Current.CanPair && !Current.HasOther) Pairs.insert(Pairs.end(), Current.Pairs.begin(), Current.Pairs.end());
				Stack.pop_back();
			} else {
				Current.Item = Pos + 1;
				Current.Colon = std::numeric_limits<uint32_t>::max();
			}
		}
	}
	// キー・値の結合を解析用の囲みで保ち，コロンの読替を１度に適用
	std::vector<std::pair<uint32_t, uint32_t>> Groups;
	std::sort(
		Pairs.begin(),
		Pairs.end(),
		[](const Pair &Left, const Pair &Right) -> bool {
			// 原文の区切の順の返戻
			return Left.Colon < Right.Colon;
		}
	);
	std::vector<TextEdit> PairEdits;
	for(const Pair &Entry : Pairs) {
		TextEdit::Push(Entry.KeyStart, Entry.KeyStart, "(", PairEdits);
		TextEdit::Push(Entry.KeyEnd, Entry.KeyEnd, ")", PairEdits);
		TextEdit::Push(Entry.Colon, Entry.Colon + 1, " " + std::string(Reading.ColonPairStandIn) + " ", PairEdits);
		TextEdit::Push(Entry.ValStart, Entry.ValStart, "(", PairEdits);
		TextEdit::Push(Entry.ValEnd, Entry.ValEnd, ")", PairEdits);
		Groups.emplace_back(Entry.KeyStart, Entry.KeyEnd);
		Groups.emplace_back(Entry.ValStart, Entry.ValEnd);
	}
	TextEdit::Merge(std::move(PairEdits), Edits);
	// 修復する編集の無い入力の終了
	if(Edits.empty()) return;
	std::sort(Groups.begin(), Groups.end());
	TextEdit::Apply(Src, Edits, false, Groups.empty() ? nullptr : &Groups);
	// 対を持たない場合も，共有するセレクターの編集を確定した事の返戻
	if(Pairs.empty()) return;
	// 修復後もエラー領域に含まれる範囲（エラーの中へ降りない為に原文順で重ならない）
	const std::vector<std::pair<uint32_t, uint32_t>> ErrorRanges = CollectErrorRanges(Src);
	// 対の解析用の編集を，修復前の範囲と挿入した字で引く
	const std::vector<AppliedEdit> &Batch = Src.EditBatches.back();
	const auto FindApplied = [&Batch, &Src](const uint32_t Start, const uint32_t End, const char Byte) -> AppliedEdit {
		for(
			std::vector<AppliedEdit>::const_iterator Edit =
			std::ranges::lower_bound(Batch, Start, std::less<uint32_t>(), &AppliedEdit::Start);
			Edit != Batch.end() && Edit->Start == Start;
			++Edit
		// 同じ範囲で同じ字を挿入した編集の返戻
		) if(Edit->End == End && (Start < End || Src[Edit->NewStart] == Byte)) return *Edit;
		throw FormatLimitExceeded("a colon pair edit was not applied", FailureReason::FormatterDefect);
	};
	// 対の囲みの修復後の位置（キーと値の順）
	std::vector<std::pair<uint32_t, uint32_t>> Placed;
	Placed.reserve(Pairs.size() << 1);
	for(const Pair &Entry : Pairs) {
		Placed.emplace_back(
			FindApplied(Entry.KeyStart, Entry.KeyStart, '(').NewStart,
			FindApplied(Entry.KeyEnd, Entry.KeyEnd, ')').NewStart
		);
		Placed.emplace_back(
			FindApplied(Entry.ValStart, Entry.ValStart, '(').NewStart,
			FindApplied(Entry.ValEnd, Entry.ValEnd, ')').NewStart
		);
	}
	const std::unordered_map<uint64_t, TSNode> ParenNodes = CollectParenNodes(Src, Placed);
	// 囲みを読めた対だけコロンの復元を記録し，読めなかった対は原文へ戻す（整形仕様 5.4 のエラー領域は原文を保つ）
	std::vector<TextEdit> Reverts;
	for(const Pair &Entry : Pairs) {
		const AppliedEdit KeyOpen = FindApplied(Entry.KeyStart, Entry.KeyStart, '(');
		const AppliedEdit KeyClose = FindApplied(Entry.KeyEnd, Entry.KeyEnd, ')');
		const AppliedEdit Colon = FindApplied(Entry.Colon, Entry.Colon + 1, ':');
		const AppliedEdit ValOpen = FindApplied(Entry.ValStart, Entry.ValStart, '(');
		const AppliedEdit ValClose = FindApplied(Entry.ValEnd, Entry.ValEnd, ')');
		if(
			IsSyntheticWrapper(Src, ErrorRanges, ParenNodes, KeyOpen.NewStart, KeyClose.NewStart) &&
			IsSyntheticWrapper(Src, ErrorRanges, ParenNodes, ValOpen.NewStart, ValClose.NewStart)
		) {
			Src.AddLexemeRestoration(Colon.NewStart + 1, Colon.NewEnd - 1, ":");
			continue;
		}
		for(const AppliedEdit &Inserted : { KeyOpen, KeyClose, ValOpen, ValClose }) {
			TextEdit::Push(Inserted.NewStart, Inserted.NewEnd, "", Reverts);
		}
		TextEdit::Push(Colon.NewStart, Colon.NewEnd, ":", Reverts);
	}
	TextEdit::Apply(Src, Reverts);
	// 終了
	return;
}

/**
 * 幅の定数式へ初期化子を取り込むメンバー宣言の読違の修復関数
 * 解析用には配列の宣言子で幅と初期化子を分け，投影時に名前・コロン・幅の構造へ戻す
 * ノード数 N，編集数 E と適用の費用 Q に対し O(N + E + Q)
 * @param Src 解析済のソース
 * @throws std::bad_alloc 編集又は復元データのメモリーを確保出来ない場合
 * @throws std::length_error 本文又は編集の要素数上限を超える場合
 * @throws std::out_of_range 参照するノード・位置又は作業表の添字が範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairSizedMemberInitializers(ParsedTree &Src) {
	// 此の読違を持つ宣言子の文法の記号と編集列
	const TSSymbol Clause = Src.GetProfile().FindSymbolWithRole(Core::Role::SizedDeclarator);
	// 対象の宣言子を持たない文法の終了
	if(!Clause) return;
	std::vector<TextEdit> Edits;
	WalkRecordedChildren(
		Src,
		Src.GetRoot(),
		[&](const TSNode Node) -> bool {
			// メンバーの幅を包む種別をエラー回復が落とした場合も，同じ構造の候補とする
			const bool IsBrokenClause = Src.Is(Node, Core::Role::Error) && Src.Is(Src.GetParentOf(Node), Core::Role::FieldDef);
			// 幅を指定しない構文の子へ降りる事の返戻
			if(Src.GetSymbol(Node) != Clause && !IsBrokenClause) return true;
			TSNode Width {}, Colon {};
			uint32_t Parts = 0;
			for(const ParsedChild &Child : Src.GetChildrenOf(Node)) {
				if(Src.Is(Child.Node, Core::Role::Comment)) continue;
				++Parts;
				if(!Child.IsNamed && Src.Is(Child.Node, Core::Role::ColonToken)) Colon = Child.Node;
				else if(Child.IsNamed && ts_node_is_null(Width)) Width = Child.Node;
			}
			// コロンと幅以外の部品，又は幅の欠落を修復しない事の返戻
			if(Parts != 2 || ts_node_is_null(Colon) || ts_node_is_null(Width) || Src.IsMissing(Width)) return true;
			uint32_t WidthEnd = Src.GetEnd(Width);
			// 定数式の右端だけを辿り，括弧の内部又は条件式の枝に在る代入を初期化子へ移さない
			TSNode Edge = Width;
			while(!ts_node_is_null(Edge)) {
				if(Src.Is(Edge, Core::Role::Assignment)) {
					// 右端で誤読した単純代入だけを，幅の後の初期化子へ分ける
					if(
						const TSNode Left = Src.GetFieldChild(Edge, Core::ChildRole::Left);
						!ts_node_is_null(Left) &&
						Src.GetView(Src.GetFieldChild(Edge, Core::ChildRole::OperatorField)) == Src.GetRules().Operators.Assignment
					) WidthEnd = Src.GetEnd(Left);
					break;
				}
				if(Src.Is(Edge, Core::Role::BinaryOperation)) Edge = Src.GetFieldChild(Edge, Core::ChildRole::Right);
				else if(Src.Is(Edge, Core::Role::SizeofExpr)) {
					const TSNode Operand = Src.GetFieldChild(Edge, Core::ChildRole::Val), Type = Src.GetFieldChild(Operand, Core::ChildRole::Type);
					uint32_t Close = 0;
					bool HasInitializer = Src.Is(Src.GetFieldChild(Operand, Core::ChildRole::Val), Core::Role::InitializerExpr);
					// 型の測定の閉括弧の後の初期化を，キャスト又は複合リテラルの値と読んだ境界の確認
					if(!ts_node_is_null(Type) && !Src.HasError(Type)) for(const ParsedChild &Child : Src.GetChildrenOf(Operand)) {
						if(Src.Is(Child.Node, Core::Role::ClosingParenToken)) Close = Child.End;
						if(Src.Is(Child.Node, Core::Role::Error) && Src.GetView(Child.Node) == Src.GetRules().Operators.Assignment) {
							HasInitializer = true;
						}
					}
					if(Close && HasInitializer) {
						WidthEnd = Close;
						break;
					}
					Edge = Operand;
				} else if(Src.Is(Edge, Core::Role::UnaryOperation) || Src.Is(Edge, Core::Role::CastExpr)) {
					TSNode Operand = Src.GetFieldChild(Edge, Core::ChildRole::Val);
					if(ts_node_is_null(Operand)) Operand = Src.GetFieldChild(Edge, Core::ChildRole::ArgField);
					Edge = Operand;
				} else break;
			}
			// 測定対象の後で誤読した初期化子と異なる幅の内部のエラーの返戻
			if(Src.HasError(Width) && WidthEnd == Src.GetEnd(Width)) return true;
			// エラー回復の包みの外で，直前の名前付宣言子を確かめる
			TSNode Host = Node;
			if(Src.Is(Src.GetParentOf(Host), Core::Role::Error)) Host = Src.GetParentOf(Host);
			TSNode Name = ts_node_prev_sibling(Host);
			while(!ts_node_is_null(Name) && Src.Is(Name, Core::Role::Comment)) Name = ts_node_prev_sibling(Name);
			// 無名の幅指定は初期化子を持たず，配列の宣言子へ読み替えない事の返戻
			if(ts_node_is_null(Name) || Src.IsMissing(Name) || !Src.Is(Name, Core::Role::FieldName)) return true;
			TextEdit::Push(Src.GetStart(Colon), Src.GetEnd(Colon), "[", Edits);
			TextEdit::Push(WidthEnd, WidthEnd, "]", Edits);
			// ネストした宣言も修復する為，子へ降りる事の返戻
			return true;
		}
	);
	// 修復する宣言子の無い入力の終了
	if(Edits.empty()) return;
	TextEdit::Apply(Src, Edits);
	std::vector<LexemeRestoration> Added;
	for(const AppliedEdit &Edit : Src.EditBatches.back()) {
		Added.push_back({ Edit.NewStart, Edit.NewEnd, Edit.Start == Edit.End ? "" : ":" });
	}
	MergeLexemeRestorations(Src, Added);
	// 終了
	return;
}

/**
 * 既存の復元データと今回の編集の復元データの合流関数
 * 其々の原文順を保って１度だけ合流する
 * 既存の復元データ数 R，今回の復元データ数 A に対し O(R + A)
 * @param Src 解析用の本文
 * @param Added 今回の編集の適用後の位置で始まりの順に並べた復元データ（合流で中身を移す）
 * @throws std::bad_alloc 合流先のメモリーを確保出来ない場合
 * @throws std::length_error 合流先の要素数上限を超える場合
 */
void ParseAdapter::MergeLexemeRestorations(ParsedTree &Src, std::vector<LexemeRestoration> &Added) {
	std::vector<LexemeRestoration> Previous;
	Previous.swap(Src.LexemeRestorations);
	Src.LexemeRestorations.reserve(Previous.size() + Added.size());
	std::ranges::merge(
		std::make_move_iterator(Previous.begin()),
		std::make_move_iterator(Previous.end()),
		std::make_move_iterator(Added.begin()),
		std::make_move_iterator(Added.end()),
		std::back_inserter(Src.LexemeRestorations),
		std::less<uint32_t>(),
		&LexemeRestoration::Start,
		&LexemeRestoration::Start
	);
	// 終了
	return;
}

/**
 * 宣言の修飾語を可逆な属性として読み，非マクロの事実と食い違う結合を保護する関数
 * 型の前・関数の後・括弧付ポインターの前だけを対象にする
 * ノード数 N，本文長 B，復元データ数 R，解析費用 P，前処理の状態の収集の費用 M，宣言の収集の費用 D，非マクロの事実を照会する名前と位置の組の数 K，組毎の名前の解決と宣言の祖先の辿りの費用 Q に対し O(N + B + R + P + M + D + K(Q + log(K + 1)))
 * @param Src 宣言の構造と束縛を照会する解析済のソース
 * @param UnreadableOffsets 非マクロの事実と食い違う結合の原文の位置の格納先
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::bad_alloc 編集，復元データ又は事実の控えを確保出来ない場合
 * @throws std::length_error 編集後の本文又は作業列が上限を超える場合
 * @throws std::out_of_range 参照するノード又は記号が表に無い場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
void ParseAdapter::RepairDeclarationMacros(ParsedTree &Src, std::vector<uint32_t> &UnreadableOffsets) {
	// 宣言の直接の文脈から得る，原文順の修飾語の候補
	std::vector<TextEdit> Edits;
	std::vector<std::string> Originals;
	std::vector<TSNode> Words, PendingSuffixes;
	size_t RestorationIdx = 0;
	const auto NameOf = [&Src](const TSNode Node) -> std::string_view {
		// 文法の記号名の返戻
		return ts_node_is_null(Node) ? std::string_view() : Src.GetProfile().GetSymbolName(Src.GetSymbol(Node));
	};
	const auto IsModifier = [&](const TSNode Node) -> bool {
		// 修飾語の名前又は，識別子を呼出先とする完全なマクロの呼出かの返戻
		return !ts_node_is_null(Node) && !Src.HasError(Node) && (
			NameOf(Node) == "identifier" || NameOf(Node) == "type_identifier" ||
			NameOf(Node) == "call_expression" && NameOf(Src.GetFieldChild(Node, Core::ChildRole::FunctionField)) == "identifier"
		);
	};
	const auto DeclarationOf = [&](const uint32_t Pos) -> std::pair<uint32_t, bool> {
		// 宣言の位置を含む最寄の宣言（関数の定義は宣言子）の開始位置と，其れが構文エラーを含むかの取得
		for(
			TSNode Node = ts_node_descendant_for_byte_range(Src.GetRoot(), Pos, Pos);
			!ts_node_is_null(Node);
			Node = Src.GetParentOf(Node)
		) {
			const std::string_view Name = NameOf(Node);
			// 宣言を包む回復の構文の返戻
			if(Src.IsError(Node)) return { Src.GetStart(Node), true };
			// 本体を除く関数の宣言子の返戻
			if(Name == "function_definition") {
				return { Src.GetStart(Node), Src.HasError(Src.GetFieldChild(Node, Core::ChildRole::Declarator)) };
			}
			// 宣言の構文の返戻
			if(Name == "declaration" || Name == "field_declaration" || Name == "type_definition") {
				return { Src.GetStart(Node), Src.HasError(Node) };
			}
		}
		// 宣言の構文に属さない位置の返戻
		return { Pos, false };
	};
	ParsedTree::NonMacroFacts FactsBefore;
	const auto HasNonMacroFact = [&](const TSNode Node) -> bool {
		// 呼出・初期化の形の候補は呼出先・宣言子の名前で，使用位置の非マクロの事実を照会する
		TSNode Name = Node;
		if(NameOf(Node) == "call_expression") Name = Src.GetFieldChild(Node, Core::ChildRole::FunctionField);
		else if(NameOf(Node) == "init_declarator") Name = Src.GetFieldChild(Node, Core::ChildRole::Declarator);
		// 名前の無い候補の返戻
		if(ts_node_is_null(Name)) return false;
		const uint32_t Use = Src.GetStart(Name);
		// 候補自身と構文エラーを含む宣言の束縛を飛ばし，其の宣言の前で見える束縛を辿り，通常の値・型・関数へ解決した名前の候補か（セミコロン忘れの読みが成り立つか）の返戻
		return Src.IsNonMacroName(
			Src.GetView(Name),
			Use,
			[&](const ParsedTree::NameBinding &Binding) -> std::optional<uint32_t> {
				const std::pair<uint32_t, bool> Declaration = DeclarationOf(Binding.Origin);
				// 構文エラーを含まない宣言の束縛は其の儘使い，其の他は宣言の前の位置を辿る事の返戻
				return Binding.Origin != Use && !Declaration.second ? std::nullopt : std::optional<uint32_t>(Declaration.first);
			},
			&FactsBefore
		);
	};
	const auto Push = [&](const TSNode Node, const bool IsCallingConvention) -> void {
		// 非マクロの事実を照会済の候補の内，予約語と既存の復元範囲を，未知のマクロへ読み替えない
		const uint32_t Start = Src.GetStart(Node), End = Src.GetEnd(Node);
		const std::string_view Text = Src.GetView(Node);
		// 重複する候補又は解析用の既存トークンを除く場合の返戻
		if(Text.empty() || Src.GetProfile().GetTokenSymbol(Text) || !Edits.empty() && Start < Edits.back().EndPos) return;
		while(RestorationIdx < Src.LexemeRestorations.size() && Src.LexemeRestorations[RestorationIdx].End <= Start) ++RestorationIdx;
		// 既存の可逆な準備と重なる名前を変更しない事の返戻
		if(RestorationIdx < Src.LexemeRestorations.size() && Src.LexemeRestorations[RestorationIdx].Start < End) return;
		Originals.emplace_back(Text);
		TextEdit::Push(Start, End, IsCallingConvention ? "__cdecl" : "__attribute__((" + std::string(Text) + "))", Edits);
		// 終了
		return;
	};
	const auto Add = [&](const TSNode Node, const bool IsCallingConvention) -> void {
		// 非マクロの事実を持つ名前は，セミコロン忘れの読みが成り立つので読み替えない
		if(!HasNonMacroFact(Node)) Push(Node, IsCallingConvention);
		// 終了
		return;
	};
	const auto FlushSuffixes = [&](const uint32_t Before) -> void {
		// 外側の後置語は，内側の宣言子の修復候補を訪問した後に原文順で取り込む
		while(!PendingSuffixes.empty() && Src.GetStart(PendingSuffixes.back()) <= Before) {
			Add(PendingSuffixes.back(), false);
			PendingSuffixes.pop_back();
		}
		// 終了
		return;
	};
	const auto OnlyNamedChild = [&](const TSNode Node) -> TSNode {
		// コメントを除く名前付の直接子が１個の場合だけ取得する
		TSNode Found {};
		for(const ParsedChild &Child : Src.GetChildrenOf(Node)) {
			if(!Child.IsNamed || Src.Is(Child.Node, Core::Role::Comment)) continue;
			// 複数の構文を単独の名前へ読み替えない事の返戻
			if(!ts_node_is_null(Found)) return {};
			Found = Child.Node;
		}
		// 唯一の子又は空の返戻
		return Found;
	};
	const auto InnerDeclaratorOf = [&](TSNode Declarator) -> TSNode {
		// ポインター・参照と，前置語の後の型名を有効範囲と読んだ修飾名が包む宣言子を辿る
		std::string_view Name = NameOf(Declarator);
		while(
			Name == "pointer_declarator" || Name == "reference_declarator" || Name == "pointer_type_declarator" ||
			Name == "qualified_identifier" && Src.HasError(Declarator)
		) {
			TSNode Inner {};
			for(const ParsedChild &Child : Src.GetChildrenOf(Declarator)) if(
				Child.Fields & Src.GetProfile().GetFieldBits(Core::ChildRole::Declarator) ||
				Name == "reference_declarator" && Child.IsNamed && !Src.Is(Child.Node, Core::Role::Comment) ||
				Name == "qualified_identifier" && Child.Fields & Src.GetProfile().GetFieldBits(Core::ChildRole::Name)
			) {
				Inner = Child.Node;
				break;
			}
			Declarator = Inner;
			Name = NameOf(Inner);
		}
		// 包みを除いた宣言子の返戻
		return Declarator;
	};
	const auto CallingConventionOf = [&](const TSNode Node) -> TSNode {
		// 基本型への変換結果は呼出不能なので，ネストした呼出へ回復したポインター宣言を調べる
		const TSNode Call = OnlyNamedChild(Node);
		// ネストした呼出以外の空の返戻
		if(NameOf(Call) != "call_expression") return {};
		const TSNode Inner = Src.GetFieldChild(Call, Core::ChildRole::FunctionField);
		// 内側が正常な呼出でない場合の空の返戻
		if(NameOf(Inner) != "call_expression" || Src.HasError(Inner)) return {};
		const TSNode Type = Src.GetFieldChild(Inner, Core::ChildRole::FunctionField);
		const TSNode Args = Src.GetFieldChild(Inner, Core::ChildRole::Args);
		const TSNode Product = OnlyNamedChild(Args);
		// 未知の型の呼出や通常の式を宣言へ読み替えない事の返戻
		if(NameOf(Type) != "primitive_type" || NameOf(Product) != "binary_expression") return {};
		const TSNode Word = Src.GetFieldChild(Product, Core::ChildRole::Left);
		const TSNode Operator = Src.GetFieldChild(Product, Core::ChildRole::OperatorField);
		TSNode Name = Src.GetFieldChild(Product, Core::ChildRole::Right);
		while(NameOf(Name) == "pointer_expression") {
			const TSNode Pointer = Src.GetFieldChild(Name, Core::ChildRole::OperatorField);
			if(Src.GetView(Pointer) != "*") break;
			Name = Src.GetFieldChild(Name, Core::ChildRole::ArgField);
		}
		// 呼出規約・ポインター・名前の並びでない構文の空の返戻
		if(NameOf(Word) != "identifier" || Src.GetView(Operator) != "*" || NameOf(Name) != "identifier") return {};
		// 型と名前の対だけを持つ仮引数から，壊れた演算や通常の実引数を除く
		const TSNode Params = Src.GetFieldChild(Call, Core::ChildRole::Args);
		bool NeedsName = false, HasParameter = false;
		for(const ParsedChild &Child : Src.GetChildrenOf(Params)) {
			if(Src.Is(Child.Node, Core::Role::Comment)) continue;
			if(!Child.IsNamed) {
				// 名前又は区切が欠落した仮引数の空の返戻
				if(Child.IsMissing || NeedsName) return {};
				continue;
			}
			// 型と名前の何方をエラーへ包む回復でも，同じ仮引数の対として読む
			const TSNode Part = Src.IsError(Child.Node) ? OnlyNamedChild(Child.Node) : Child.Node;
			// 余る演算子や欠落を含むエラーを名前へ読み替えない事の返戻
			if(
				ts_node_is_null(Part) || Src.HasError(Part) || Src.GetStart(Part) != Src.GetStart(Child.Node) ||
				Src.GetEnd(Part) != Src.GetEnd(Child.Node)
			) return {};
			if(NeedsName) {
				// 型の後が正常な名前でない場合の空の返戻
				if(NameOf(Part) != "identifier") return {};
				NeedsName = false;
				HasParameter = true;
			} else {
				// 型以外の構文を含む仮引数の空の返戻
				if(NameOf(Part) != "identifier" && NameOf(Part) != "primitive_type") return {};
				NeedsName = true;
			}
		}
		// 仮引数の型・名前が揃う宣言の呼出規約の返戻
		return HasParameter && !NeedsName ? Word : TSNode{};
	};
	// 文法が関数の宣言子の後置語と読んだ名前も，同じ非マクロの事実で確定する（エラーの中の宣言子は下の回復の対応付が扱う）
	Src.RecordNodeRelations();
	const uint64_t ParamsBits = Src.GetProfile().GetFieldBits(Core::ChildRole::ParamsField);
	const auto IsOutsideError = [&Src](TSNode Node) -> bool {
		// 回復の構文の中に在る事の返戻
		for(; !ts_node_is_null(Node); Node = Src.GetParentOf(Node)) if(Src.IsError(Node)) return false;
		// 回復の構文の外に在る事の返戻
		return true;
	};
	for(const uint32_t Relation : Src.Syntax.Relations->FunctionDeclarators) {
		const ParsedChild &Declarator = Src.GetNodeAt(Relation);
		if(Declarator.HasError) continue;
		bool HasParameters = false;
		for(const ParsedChild &Part : Src.GetChildrenAt(Relation)) {
			if(!HasParameters) {
				HasParameters = Part.Fields & ParamsBits;
				continue;
			}
			if(!Part.Fields && Part.IsNamed && IsModifier(Part.Node) && IsOutsideError(Declarator.Node) && HasNonMacroFact(Part.Node)) {
				// セミコロン忘れの読みが成り立つ結合の保護
				UnreadableOffsets.push_back(Src.OffsetInInput(Declarator.GetStart()));
				Src.Issue = ParseIssue::InputSyntax;
				break;
			}
		}
	}
	// 元の文法でエラーを含まない木は，回復の対応付の候補を持たない事の終了
	if(!ts_node_has_error(Src.GetRoot())) return;
	WalkRecordedChildren(
		Src,
		Src.GetRoot(),
		[&](const TSNode Node) -> bool {
			// エラーの無い部分木は候補を持たない
			FlushSuffixes(Src.GetStart(Node));
			// 正常な部分木の探索を終える事の返戻
			if(!Src.HasError(Node)) return false;
			const std::string_view NodeName = NameOf(Node);
			if(Src.IsMissing(Node) && NodeName == "::") {
				// 前置語の後の型名を，区切の欠落した修飾名の有効範囲と読んだ回復の対応付
				TSNode Inner = Src.GetParentOf(Node);
				// 名前空間の名前を有効範囲とする修飾名以外の欠落から降下しない事の返戻
				if(
					NameOf(Inner) != "qualified_identifier" ||
					NameOf(Src.GetFieldChild(Inner, Core::ChildRole::ScopeField)) != "namespace_identifier"
				) return false;
				TSNode Outer = Src.GetParentOf(Inner);
				while(
					!ts_node_is_null(Outer) && NameOf(Outer) != "declaration" && NameOf(Outer) != "function_definition" &&
					ts_node_eq(Src.GetFieldChild(Outer, Core::ChildRole::Declarator), Inner)
				) {
					Inner = Outer;
					Outer = Src.GetParentOf(Outer);
				}
				const TSNode Type = Src.GetFieldChild(Outer, Core::ChildRole::Type);
				if(
					(NameOf(Outer) == "declaration" || NameOf(Outer) == "function_definition") &&
					ts_node_eq(Src.GetFieldChild(Outer, Core::ChildRole::Declarator), Inner) && NameOf(Type) == "type_identifier" &&
					!Src.HasError(Type)
				) Add(Type, false);
				// 幅０の欠落には子が無い事の返戻
				return false;
			}
			if(Src.IsMissing(Node) && NodeName == ";") {
				// 後置語の直前へセミコロンを補い，宣言と式文へ分けた回復の対応付
				const TSNode Declaration = Src.GetParentOf(Node);
				// 宣言以外のセミコロン欠落から降下しない事の返戻
				if(NameOf(Declaration) != "declaration") return false;
				const TSNode Declarator = Src.GetFieldChild(Declaration, Core::ChildRole::Declarator);
				const TSNode Function = InnerDeclaratorOf(Declarator);
				const std::span<const ParsedChild> Siblings = Src.GetChildrenOf(Src.GetParentOf(Declaration));
				const ParsedChild *const Record = Src.FindRecordedNode(Declaration);
				// 同じ世代の兄弟に対応しない欠落から降下しない事の返戻
				if(!Record) return false;
				Words.clear();
				for(size_t Idx = static_cast<size_t>(Record - Siblings.data()) + 1; Idx < Siblings.size(); ++Idx) {
					const TSNode Next = Siblings[Idx].Node;
					if(Src.Is(Next, Core::Role::Comment)) continue;
					if(NameOf(Function) == "function_declarator" && !Src.HasError(Function) && NameOf(Next) == "expression_statement") {
						const TSNode Word = OnlyNamedChild(Next);
						if(!IsModifier(Word)) break;
						Words.push_back(Word);
						if(Src.HasError(Next)) continue;
						PendingSuffixes.insert(PendingSuffixes.end(), Words.rbegin(), Words.rend());
					} else if(NameOf(Declarator) == "identifier" && !Src.HasError(Declarator)) {
						// 前置語２個を別の未完の宣言へ分けた回復では，後続の宣言の型が元の型に為る
						const TSNode Type = Src.GetFieldChild(Declaration, Core::ChildRole::Type);
						bool HasNextType = false;
						for(const ParsedChild &Part : Src.GetChildrenOf(Next)) {
							HasNextType = HasNextType || Part.Fields & Src.GetProfile().GetFieldBits(Core::ChildRole::Type);
						}
						// 何方かの語が非マクロの事実を持てば，セミコロン忘れの読みが成り立つので両方とも読み替えない
						if(
							NameOf(Type) == "type_identifier" && HasNextType && (NameOf(Next) == "declaration" || Src.IsError(Next)) &&
							!HasNonMacroFact(Type) && !HasNonMacroFact(Declarator)
						) {
							Push(Type, false);
							Push(Declarator, false);
						}
					}
					break;
				}
				// 幅０の欠落には子が無い事の返戻
				return false;
			}
			if(NodeName == "expression_statement") if(const TSNode Word = CallingConventionOf(Node); !ts_node_is_null(Word)) {
				Add(Word, true);
			}
			// エラーを持つ外側の構文から探索を続ける事の返戻
			if(!Src.IsError(Node)) return true;
			// 宣言全体をエラーへ包んだ場合も，型と仮引数の後の名前から後置修飾語を読む
			bool HasType = false, CanHaveSuffix = false;
			size_t SuffixBegin = 0;
			Words.clear();
			for(const ParsedChild &Child : Src.GetChildrenOf(Node)) {
				// 回復ノードのフィールド照会では失われる，カーソルで記録した型の所属を使う
				HasType = HasType || Child.Fields & Src.GetProfile().GetFieldBits(Core::ChildRole::Type);
				if(Src.Is(Child.Node, Core::Role::Comment)) continue;
				if(CanHaveSuffix) {
					if(IsModifier(Child.Node)) Words.push_back(Child.Node);
					else {
						Words.resize(SuffixBegin);
						CanHaveSuffix = false;
					}
				}
				if(!HasType || NameOf(Child.Node) != "function_declarator") continue;
				const size_t Begin = Words.size();
				bool HasParameters = false, IsSuffix = true;
				for(const ParsedChild &Part : Src.GetChildrenOf(Child.Node)) {
					if(Src.Is(Part.Node, Core::Role::Comment)) continue;
					if(!HasParameters) {
						HasParameters = NameOf(Part.Node) == "parameter_list" && !Src.HasError(Part.Node);
						continue;
					}
					if(!IsModifier(Part.Node)) {
						IsSuffix = false;
						break;
					}
					Words.push_back(Part.Node);
				}
				if(!IsSuffix) Words.resize(Begin);
				// C の未指定仮引数の後等で，後置語が関数宣言子の外へ出る回復も同じ列へ集める
				CanHaveSuffix = HasParameters && IsSuffix;
				SuffixBegin = Begin;
			}
			PendingSuffixes.insert(PendingSuffixes.end(), Words.rbegin(), Words.rend());
			const TSNode Parent = Src.GetParentOf(Node);
			const std::string_view ParentName = NameOf(Parent);
			// 宣言の直接子以外のエラーを修飾語と見做さない
			const bool IsPointer = ParentName == "abstract_parenthesized_declarator" || ParentName == "parenthesized_declarator";
			const bool IsDeclarator = ParentName == "pointer_declarator" || ParentName == "reference_declarator";
			if(
				!IsPointer && !IsDeclarator && ParentName != "declaration" && ParentName != "field_declaration" &&
				ParentName != "function_definition"
			// 式・仮引数の型・前処理本文を変更しない事の返戻
			) return true;
			Words.clear();
			TSNode Function {};
			for(const ParsedChild &Child : Src.GetChildrenOf(Node)) {
				if(Src.Is(Child.Node, Core::Role::Comment)) continue;
				// 関数宣言子（前置語と型の語を伴う物を含む）がエラーへ移り，後置語が兄弟の宣言子に為る回復も同じ候補へ戻す
				if(ts_node_is_null(Function) && NameOf(Child.Node) == "function_declarator") {
					const TSNode Params = Src.GetFieldChild(Child.Node, Core::ChildRole::ParamsField);
					// 仮引数が壊れた構文を宣言マクロで修復しない事の返戻
					if(ts_node_is_null(Params) || Src.HasError(Params)) return true;
					Function = Child.Node;
					continue;
				}
				// 関数宣言子に別の構文が混じるエラー，又は名前以外のエラーを対象外とする
				if(
					!ts_node_is_null(Function) || NameOf(Child.Node) != "identifier" && !(IsPointer && NameOf(Child.Node) == "field_identifier") ||
					Src.HasError(Child.Node)
				// 名前以外を含むエラーの子へ探索を続ける事の返戻
				) return true;
				Words.push_back(Child.Node);
			}
			// トークンの無いエラーを対象外とする事の返戻
			if(Words.empty() && ts_node_is_null(Function)) return false;
			const ParsedChild *const Record = Src.FindRecordedNode(Node);
			// 同じ世代の直接子に対応しないノードを対象外とする事の返戻
			if(!Record) return true;
			const std::span<const ParsedChild> Siblings = Src.GetChildrenOf(Parent);
			size_t Left = static_cast<size_t>(Record - Siblings.data()), Right = Left + 1;
			TSNode Previous {}, Next {};
			while(Left) {
				const TSNode Child = Siblings[--Left].Node;
				if(!Src.Is(Child, Core::Role::Comment)) {
					Previous = Child;
					break;
				}
			}
			while(Right < Siblings.size()) {
				const TSNode Child = Siblings[Right++].Node;
				if(!Src.Is(Child, Core::Role::Comment)) {
					Next = Child;
					break;
				}
			}
			const std::string_view PreviousName = NameOf(Previous), NextName = NameOf(Next);
			if(!ts_node_is_null(Function)) {
				if(!Words.empty()) {
					// 先頭の未知の型に続く前置語でない語と，非マクロの事実を持つ前置語を修飾語と見做さない事の返戻
					if(
						IsPointer || PreviousName != "type_identifier" || !ts_node_eq(Src.GetFieldChild(Parent, Core::ChildRole::Type), Previous) ||
						HasNonMacroFact(Previous) || std::ranges::any_of(Words.begin(), Words.end() - 1, HasNonMacroFact)
					) return true;
					// 先頭の未知の型と，型の語の前の前置語を前置属性として読む
					Push(Previous, false);
					for(size_t Idx = 0; Idx + 1 < Words.size(); ++Idx) Push(Words[Idx], false);
				}
				// 内側の修復を先に集め，直後の名前又はマクロの呼出の形の宣言子だけを原文順の後置候補へ加える
				if(
					!IsPointer && !Src.HasError(Next) && (
						NextName == "field_identifier" || NextName == "identifier" ||
						NextName == "init_declarator" && NameOf(Src.GetFieldChild(Next, Core::ChildRole::Declarator)) == "identifier" &&
						NameOf(Src.GetFieldChild(Next, Core::ChildRole::Val)) == "argument_list"
					)
				) PendingSuffixes.push_back(Next);
				// 関数宣言子の内側も同じ走査で修復する事の返戻
				return true;
			}
			// 宣言子の内側では，関数宣言子と後置語の回復だけを扱う事の返戻
			if(IsDeclarator) return true;
			// ポインター・参照が包む関数の後置語も，同じ宣言の修飾語として読む
			const std::string_view FunctionName = NameOf(InnerDeclaratorOf(Previous));
			if(IsPointer) {
				// ポインター宣言子が直後に在る場合だけ，括弧内の呼出規約を読む
				if(NextName == "abstract_pointer_declarator" || NextName == "pointer_declarator") for(const TSNode Word : Words) {
					Add(Word, true);
				}
			} else if(FunctionName == "function_declarator") for(const TSNode Word : Words) Add(Word, false);
			else if(PreviousName == "type_identifier" && !ts_node_is_null(Next)) {
				// 先頭の未知の型の直後に型の語が余る宣言だけ，先頭を前置属性として読む
				const TSNode Type = Src.GetFieldChild(Parent, Core::ChildRole::Type);
				// 何れかの語が非マクロの事実を持てば，セミコロン忘れの読みが成り立つので読み替えない
				if(
					ts_node_eq(Type, Previous) && !HasNonMacroFact(Previous) &&
					std::ranges::none_of(Words.begin(), Words.end() - (Words.empty() ? 0 : 1), HasNonMacroFact)
				) {
					Push(Previous, false);
					for(size_t Idx = 0; Idx + 1 < Words.size(); ++Idx) Push(Words[Idx], false);
				}
			} else if(!ts_node_is_null(Previous) && !ts_node_is_null(Next)) {
				// 確定した型と宣言子の間に余る語も，同じ宣言の属性位置で読む
				const TSNode Type = Src.GetFieldChild(Parent, Core::ChildRole::Type);
				const TSNode Declarator = Src.GetFieldChild(Parent, Core::ChildRole::Declarator);
				if(ts_node_eq(Type, Previous) && ts_node_eq(Declarator, Next)) for(const TSNode Word : Words) Add(Word, false);
			}
			// 対象のエラーの子を再探索しない事の返戻
			return false;
		}
	);
	FlushSuffixes(static_cast<uint32_t>(Src.size()));
	// 修飾語の候補の無い入力の終了
	if(Edits.empty()) return;
	// 解析用の語と元の識別子を，同じ編集の位置対応へ記録する
	TextEdit::Apply(Src, Edits);
	std::vector<LexemeRestoration> Added;
	size_t Idx = 0;
	for(const AppliedEdit &Edit : Src.EditBatches.back()) {
		Added.push_back({ Edit.NewStart, Edit.NewEnd, std::move(Originals[Idx++]), false, true, true, true });
	}
	MergeLexemeRestorations(Src, Added);
	// 終了
	return;
}

/**
 * コメント分離前にパーサーの読違を修復する共通の関数
 * 投影の前に文法上の修復を用いる
 * 各修復の費用の和 Q に対し O(Q)
 * @param Src 解析済のソース
 * @return 修復出来ない入力の見送理由，修復出来た場合は理由無
 * @throws FormatLimitExceeded 既知の読違を修復しても正しい木を得れない場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
FailureReason ParseAdapter::RepairBeforeProjection(ParsedTree &Src) {
	// 文法の読取規則に応じた読違の修復
	const ReadingRules &Rules = Src.GetReading();
	RepairCssReading(Src);
	RepairSizedMemberInitializers(Src);
	if(Rules.CanMisreadCommandArgBoundary) RepairRubyCommandArgs(Src);
	if(Rules.HasArrowChainMisreads) {
		// 禁止された文境界を修復せず見送る理由の返戻
		if(const FailureReason Reason = RepairJavaScriptJoints(Src, true); Reason.Val != FailureReason::None) return Reason;
	}
	if(!Rules.CommentLineBreaks.empty()) RepairCommentLineBreaks(Src);
	if(Rules.CanMisreadCasts) RepairCSharpMisreadCasts(Src);
	RepairTypeNameCasts(Src);
	if(Rules.CanMisassociateOperators) {
		// コメントに密着した演算子の修復後の再解析を完了出来ない場合の返戻
		if(const FailureReason Reason = RepairSwiftMisreads(Src); Reason.Val != FailureReason::None) return Reason;
		RepairOperatorBindings(Src);
	}
	if(Rules.CanMisbindConstructionCallee) RepairConstructionBindings(Src);
	if(Rules.CanMisreadSoftKeywordCalls) RepairSoftKeywordCalls(Src);
	// 修復を完了した事の返戻
	return {};
}

/**
 * CSS の宣言の空値を偽の値ノードと読む誤りの判定関数
 * パーサーは空値に幅０の整数値を作り，`;` が無い場合は値の候補の欠落ノードを補う
 * ノード数 N と直接の子数 C に対し初回 O(N + C)，以後 O(C)
 * @param Src 解析済のソース
 * @param Node 判定対象のノード
 * @return 宣言の空値を表す偽のノードなら `true`
 * @throws std::bad_alloc 直接親の表を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
bool ParseAdapter::IsEmptyCssVal(const ParsedTree &Src, const TSNode Node) {
	// 幅０の整数値又は欠落した値の候補でないノードの返戻
	if(
		Src.GetLen(Node) ||
		!(Src.Is(Node, Core::Role::IntLiteralVal) || ts_node_is_missing(Node) && Src.Is(Node, Core::Role::NestingSelector))
	) return false;
	const TSNode Decl = Src.GetParentOf(Node);
	// 宣言の値かの返戻
	return !ts_node_is_null(Decl) && Src.Is(Decl, Core::Role::TypedDecl);
}

/**
 * CSS の空のカスタムプロパティー値を偽の値ノードと読む誤りの判定関数
 * ノード数 N と直接の子数 C に対し初回 O(N + C)，以後 O(C)
 * @param Src 解析済のソース
 * @param Node 判定対象のノード
 * @return 空のカスタムプロパティー値を表す偽のノードなら `true`
 * @throws std::bad_alloc 直接親の表を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
bool ParseAdapter::IsEmptyCssCustomVal(const ParsedTree &Src, const TSNode Node) {
	// カスタムプロパティーの名前の頭（持たない文法は空）
	const std::string_view Head = Src.GetReading().CustomPropertyHead;
	// カスタムプロパティーを持たない文法のノードと，宣言の空値の偽のノードでないノードの返戻
	if(Head.empty() || !IsEmptyCssVal(Src, Node)) return false;
	const TSNode Property = ts_node_named_child(Src.GetParentOf(Node), 0);
	const std::string_view Name = ts_node_is_null(Property) ? std::string_view() : Src.GetView(Property);
	// カスタムプロパティーの空値だけをパーサーの偽の値から区別する事の返戻
	return Src.Is(Property, Core::Role::PropertyNameNode) && Name.size() > Head.size() && Name.starts_with(Head);
}
